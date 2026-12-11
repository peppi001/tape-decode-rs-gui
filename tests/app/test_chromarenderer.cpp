// ChromaRenderer::render() is called concurrently by the preview's render
// threads: concurrent renders must equal serial ones (synthetic PAL fields).
#include <QTest>

#include <QElapsedTimer>
#include <QRandomGenerator>

#include <cstdio>
#include <thread>
#include <vector>

#include "engine/chromarenderer.h"

namespace {

// CTest verbose mode relays flushed lines, including when a worker hangs.
void trace(const QString &message)
{
    const QByteArray line = message.toUtf8();
    std::fprintf(stderr, "[chroma-test] %s\n", line.constData());
    std::fflush(stderr);
}

VideoParams palParams()
{
    VideoParams vp;
    vp.system = QStringLiteral("PAL");
    vp.colorSystem = QStringLiteral("PAL");
    vp.fieldWidth = 1135;
    vp.fieldHeight = 313;
    vp.sampleRate = 17734475;
    vp.black16bIre = 16384;
    vp.white16bIre = 54016;
    vp.blanking16bIre = 16384;
    vp.colourBurstStart = 98;
    vp.colourBurstEnd = 138;
    vp.activeVideoStart = 185;
    vp.activeVideoEnd = 1107;
    vp.rfSamplesPerField = 800000;
    return vp;
}

QVector<FramePtr> makeFrames(const VideoParams &vp, int count)
{
    QRandomGenerator rng(1234);
    QVector<FramePtr> frames;
    int seq = 1;
    for (int i = 0; i < count; ++i) {
        auto frame = std::make_shared<Frame>();
        FieldPtr fields[2];
        for (int k = 0; k < 2; ++k) {
            auto f = std::make_shared<FieldData>();
            f->seqNo = seq++;
            f->isFirstField = k == 0;
            f->fieldPhaseId = ((i * 2 + k) % 8) + 1;
            f->syncConf = 100;
            f->fileLoc = quint64(f->seqNo) * 800000;
            f->luma.resize(vp.fieldWidth * vp.fieldHeight);
            for (auto &s : f->luma)
                s = quint16(20000 + rng.bounded(20000));
            if (k == 0 && i % 2 == 0)
                f->dropouts.append(DropoutSpan { 100, 300, 340 });
            fields[k] = f;
        }
        frame->first = fields[0];
        frame->second = fields[1];
        frame->begin = fields[0]->fileLoc;
        frame->end = fields[1]->fileLoc + 800000;
        frames << frame;
    }
    return frames;
}

QVector<FramePtr> windowFor(const QVector<FramePtr> &frames, int target, int behind, int ahead)
{
    QVector<FramePtr> w;
    for (int i = target - behind; i <= target + ahead; ++i)
        w << ((i >= 0 && i < frames.size()) ? frames[i] : nullptr);
    return w;
}

} // namespace

class TestChromaRenderer : public QObject
{
    Q_OBJECT
private slots:
    void concurrentMatchesSerial_data()
    {
        QTest::addColumn<QString>("decoder");
        QTest::addColumn<QString>("corrector");
        QTest::newRow("pal2d") << QStringLiteral("pal2d") << QStringLiteral("none");
        QTest::newRow("transform3d+tbc") << QStringLiteral("transform3d") << QStringLiteral("tbc");
    }

    void concurrentMatchesSerial()
    {
        QFETCH(QString, decoder);
        QFETCH(QString, corrector);
        const VideoParams vp = palParams();
        trace(decoder + QStringLiteral(": preparing 12 frames"));
        const QVector<FramePtr> frames = makeFrames(vp, 12);
        ChromaOptions opts;
        opts.decoder = decoder;
        RenderSettings rs;

        ChromaRenderer serial(opts, corrector, DropoutCorrectorOptions {});
        // First render configures; look-behind/ahead are known afterwards.
        trace(decoder + QStringLiteral(": initial serial render / configure"));
        serial.render(windowFor(frames, 0, 1, 1), 1, vp, rs);
        trace(decoder + QStringLiteral(": initial render completed"));
        QVERIFY2(serial.lastError().isEmpty(), qPrintable(serial.lastError()));
        const int behind = serial.lookBehindFrames(), ahead = serial.lookAheadFrames();
        QVector<QImage> expected;
        for (int i = 0; i < frames.size(); ++i) {
            trace(QStringLiteral("%1: serial frame %2 started").arg(decoder).arg(i));
            expected << serial.render(windowFor(frames, i, behind, ahead), behind, vp, rs);
        }
        trace(decoder + QStringLiteral(": serial reference completed"));
        QVERIFY(!expected[0].isNull());

        ChromaRenderer shared(opts, corrector, DropoutCorrectorOptions {});
        constexpr int kThreads = 4, kRounds = 3;
        std::vector<QVector<QImage>> got(kThreads, QVector<QImage>(frames.size() * kRounds));
        std::vector<std::thread> threads;
        trace(decoder + QStringLiteral(": starting concurrent renders"));
        for (int t = 0; t < kThreads; ++t)
            threads.emplace_back([&, t] {
                for (int r = 0; r < kRounds; ++r) {
                    trace(QStringLiteral("%1: worker %2 round %3 started").arg(decoder).arg(t).arg(r));
                    for (int j = 0; j < frames.size(); ++j) {
                        const int i = (j * 5 + t * 3 + r) % frames.size(); // different orders
                        got[t][r * frames.size() + i] =
                            shared.render(windowFor(frames, i, behind, ahead), behind, vp, rs);
                    }
                    trace(QStringLiteral("%1: worker %2 round %3 completed").arg(decoder).arg(t).arg(r));
                }
            });
        for (auto &th : threads)
            th.join();
        trace(decoder + QStringLiteral(": all workers joined; comparing images"));
        QVERIFY2(shared.lastError().isEmpty(), qPrintable(shared.lastError()));
        for (int t = 0; t < kThreads; ++t)
            for (int r = 0; r < kRounds; ++r)
                for (int i = 0; i < frames.size(); ++i)
                    QVERIFY2(got[t][r * frames.size() + i] == expected[i],
                             qPrintable(QStringLiteral("thread %1 round %2 frame %3").arg(t).arg(r).arg(i)));
        trace(decoder + QStringLiteral(": comparison completed; destroying renderers"));
    }

    // A render whose settings version is no longer the live one stops early
    // and returns no picture (the preview's latest-wins coalescing).
    void supersededRenderIsAbandoned()
    {
        const VideoParams vp = palParams();
        const QVector<FramePtr> frames = makeFrames(vp, 5);
        ChromaOptions opts;
        opts.decoder = QStringLiteral("transform3d");
        ChromaRenderer r(opts, QStringLiteral("none"), DropoutCorrectorOptions {});
        auto live = std::make_shared<std::atomic<int>>(1);
        RenderSettings rs;
        rs.version = 1;
        rs.liveVersion = live;
        QVERIFY(!rs.superseded());
        trace(QStringLiteral("superseded render: initial transform3d render"));
        QVERIFY(!r.render(frames, 2, vp, rs).isNull());
        trace(QStringLiteral("superseded render: initial render completed"));
        live->store(2);
        QVERIFY(rs.superseded());
        QElapsedTimer t;
        t.start();
        QVERIFY(r.render(frames, 2, vp, rs).isNull());
        QVERIFY(t.elapsed() < 50);
        // Luma / chroma needs of the views.
        QVERIFY(r.needsChroma(rs));
        rs.source = RenderSettings::Source::LumaOnly;
        QVERIFY(!r.needsChroma(rs));
        rs.source = RenderSettings::Source::ChromaOnly;
        QVERIFY(r.needsChroma(rs));
        ChromaOptions bw = opts;
        bw.blackAndWhite = true;
        rs.source = RenderSettings::Source::Decoded;
        QVERIFY(!ChromaRenderer(bw, QStringLiteral("none"), DropoutCorrectorOptions {}).needsChroma(rs));
        trace(QStringLiteral("superseded render: checks completed"));
    }
};

QTEST_GUILESS_MAIN(TestChromaRenderer)
#include "test_chromarenderer.moc"
