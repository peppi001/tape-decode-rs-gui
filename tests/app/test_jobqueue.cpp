// JobQueue: concurrent add/claim, stale-owner reset, abort requests, postponed jobs.
#include <QtTest>

#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>

#include "jobs/jobqueue.h"

class TestJobQueue : public QObject
{
    Q_OBJECT
private slots:
    void concurrentAddAndClaimIsExclusive()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("q.tdjobs");
        // Four threads add 25 jobs each, concurrently.
        QList<QThread *> adders;
        for (int t = 0; t < 4; ++t)
            adders << QThread::create([path, t] {
                JobQueue q(path);
                for (int i = 0; i < 25; ++i) {
                    QueueJob j;
                    j.name = QStringLiteral("t%1-%2").arg(t).arg(i);
                    QString error;
                    const QString id = q.add(j, &error);
                    QVERIFY2(!id.isEmpty(), qPrintable(error));
                }
            });
        for (QThread *t : adders)
            t->start();
        for (QThread *t : adders) {
            t->wait();
            delete t;
        }
        QVector<QueueJob> jobs;
        QString readError;
        QVERIFY2(JobQueue(path).read(&jobs, &readError), qPrintable(readError));
        QCOMPARE(jobs.size(), 100);
        // Four "workers" claim until empty: every job exactly once.
        std::atomic<int> claimed{0};
        QMutex m;
        QSet<QString> ids;
        QList<QThread *> workers;
        for (int w = 0; w < 4; ++w)
            workers << QThread::create([&, w] {
                JobQueue q(path);
                QueueJob j;
                QString error;
                while (q.claim(w, &j, &error)) {
                    QMutexLocker l(&m);
                    QVERIFY(!ids.contains(j.id));
                    ids.insert(j.id);
                    ++claimed;
                }
                QVERIFY2(error.isEmpty(), qPrintable(error));
            });
        for (QThread *t : workers)
            t->start();
        for (QThread *t : workers) {
            t->wait();
            delete t;
        }
        QCOMPARE(claimed.load(), 100);
        QVERIFY(JobQueue(path).read(&jobs));
        for (const QueueJob &j : jobs)
            QCOMPARE(j.state, QStringLiteral("running"));
    }
    void deadOwnerIsReset()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("q.tdjobs");
        JobQueue q(path);
        QueueJob j;
        j.name = "x";
        q.add(j);
        // Pretend a process that no longer exists owns it.
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "running";
            jobs[0].host = JobQueue::hostName();
            jobs[0].pid = 0x3fffffff;
            jobs[0].heartbeat = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            return true;
        });
        QueueJob c;
        QVERIFY(q.claim(0, &c)); // reset to waiting, then claimed by us
        QCOMPARE(c.pid, QCoreApplication::applicationPid());
    }
    void oldHeartbeatOnOtherHostIsReset()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        q.add(QueueJob());
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "running";
            jobs[0].host = "some-other-host";
            jobs[0].pid = 1;
            jobs[0].heartbeat = QDateTime::currentDateTimeUtc().addSecs(-600).toString(Qt::ISODateWithMs);
            return true;
        });
        QueueJob c;
        QVERIFY(q.claim(0, &c));
    }
    void freshForeignJobIsKept()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        q.add(QueueJob());
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "running";
            jobs[0].host = "some-other-host";
            jobs[0].pid = 1;
            jobs[0].heartbeat = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            return true;
        });
        QueueJob c;
        QVERIFY(!q.claim(0, &c));
    }
    void postponedJobIsSkipped()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        const QString first = q.add(QueueJob());
        const QString second = q.add(QueueJob());
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "postponed";
            return true;
        });
        QueueJob c;
        QVERIFY(q.claim(0, &c));
        QCOMPARE(c.id, second); // the postponed first job is passed over
        QVERIFY(!q.claim(0, &c));
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].state = "waiting"; // resumed
            return true;
        });
        QVERIFY(q.claim(0, &c));
        QCOMPARE(c.id, first);
    }
    void abortRequestStopsHeartbeat()
    {
        QTemporaryDir dir;
        JobQueue q(dir.filePath("q.tdjobs"));
        q.add(QueueJob());
        QueueJob c;
        QVERIFY(q.claim(0, &c));
        QVERIFY(q.heartbeat(c.id, 0.5, 10, 5));
        q.modify([](QVector<QueueJob> &jobs) {
            jobs[0].abortRequested = true;
            return true;
        });
        QVERIFY(!q.heartbeat(c.id, 0.6, 12, 5));
        QVERIFY(q.finish(c.id, "aborted", "aborted"));
        QVector<QueueJob> jobs;
        q.read(&jobs);
        QCOMPARE(jobs[0].state, QStringLiteral("aborted"));
        QVERIFY(!jobs[0].abortRequested);
    }
};

QTEST_GUILESS_MAIN(TestJobQueue)
#include "test_jobqueue.moc"
