#include <QtTest>
#include <QLabel>
#include <QScrollArea>
#include "settings/settingspanel.h"
#include "widgets/videoview.h"

namespace {
FramePtr makeFrame(quint64 begin, bool first = true)
{
    auto a = std::make_shared<FieldData>();
    auto b = std::make_shared<FieldData>();
    a->fileLoc = begin;
    a->isFirstField = first;
    b->fileLoc = begin + 800000;
    b->isFirstField = !first;
    auto f = std::make_shared<Frame>();
    f->first = a;
    f->second = b;
    f->begin = begin;
    f->end = begin + 1600000;
    return f;
}
}

class ProfileComparisonTest : public QObject
{
    Q_OBJECT
private slots:
    void frameAlignment()
    {
        const FramePtr a = makeFrame(4000000);
        QVERIFY(VideoView::framesMatch(a, makeFrame(4000200), 40e6));
        QVERIFY(!VideoView::framesMatch(a, makeFrame(5600000), 40e6));
        QVERIFY(!VideoView::framesMatch(a, makeFrame(4000000, false), 40e6));
        QVERIFY(!VideoView::framesMatch(a, {}, 40e6));
        auto lone=std::make_shared<Frame>(*a);
        lone->second.reset();
        auto lone2=std::make_shared<Frame>(*lone);
        QVERIFY(VideoView::framesMatch(lone,lone2,40e6));
        QVERIFY(!VideoView::framesMatch(a,lone,40e6));
    }

    void comparisonView()
    {
        VideoView view;
        view.resize(320, 200);
        view.setAspectCorrection(false);
        view.setShowDropouts(false);
        view.setComparisonEnabled(true);
        QSignalSpy availability(&view,&VideoView::comparisonAvailabilityChanged);
        view.show();
        QImage a(320, 200, QImage::Format_RGB32), b(320, 200, QImage::Format_RGB32);
        a.fill(Qt::red);
        b.fill(Qt::blue);
        auto frame = makeFrame(4000000);
        view.setFrame(frame, b, VideoParams{});
        view.setComparisonFrame(makeFrame(5600000), a, 40e6);
        QVERIFY(!view.hasComparisonFrame());
        view.setComparisonFrame(frame, a, 40e6);
        QVERIFY(view.hasComparisonFrame());
        QCOMPARE(availability.size(),1);
        QCOMPARE(availability.last().at(0).toBool(),true);
        QImage shown = view.grab().toImage();
        QCOMPARE(shown.pixelColor(shown.width()/4, shown.height()*3/4), QColor(Qt::red));
        QCOMPARE(shown.pixelColor(shown.width()*3/4, shown.height()*3/4), QColor(Qt::blue));
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, QPoint(160, 100));
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, QPoint(240, 100));
        QVERIFY(view.comparisonSplit() > 0.7);
        view.setComparisonSplit(1.0);
        shown=view.grab().toImage();
        QCOMPARE(shown.pixelColor(shown.width()*3/4,shown.height()*3/4),QColor(Qt::red));
        view.setComparisonSplit(0.0);
        shown=view.grab().toImage();
        QCOMPARE(shown.pixelColor(shown.width()/4,shown.height()*3/4),QColor(Qt::blue));
        view.setComparisonSplit(0.5);
        view.setFrame(makeFrame(5600000), b, VideoParams{});
        QVERIFY(!view.hasComparisonFrame());
        QCOMPARE(availability.size(),2);
        QCOMPARE(availability.last().at(0).toBool(),false);
        view.setComparisonSplit(1.0);
        shown=view.grab().toImage();
        QCOMPARE(shown.pixelColor(shown.width()/4,shown.height()*3/4),QColor(Qt::blue));
        view.setComparisonEnabled(false);
    }

    void focusedControlsRemainInScrollArea()
    {
        SettingsModel model;
        model.loadBuiltinSchemas();
        SettingsPanel panel(&model);
        auto *controls=new QWidget;
        controls->setObjectName(QStringLiteral("focusedControls"));
        panel.setProfileMakerActions(controls);
        panel.setProfileMakerMode(true);
        QVERIFY(!controls->isHidden());
        QVERIFY(controls->parentWidget()!=&panel);
        QWidget *p=controls->parentWidget();
        bool scroll=false;
        while(p) {
            if(qobject_cast<QScrollArea *>(p)) {scroll=true;break;}
            p=p->parentWidget();
        }
        QVERIFY(scroll);
        panel.setProfileMakerMode(false);
        QVERIFY(controls->isHidden());
    }
    void filterPanel()
    {
        SettingsModel model;
        model.loadBuiltinSchemas();
        SettingsPanel panel(&model);
        model.setValue(QStringLiteral("sharpness"), 20);
        panel.setProfileMakerMode(true);
        QVERIFY(panel.profileMakerMode());
        for (auto *label : panel.findChildren<QLabel *>()) {
            const QString key = label->property("tdgui_key").toString();
            if (!key.isEmpty() && !SettingsPanel::isProfileMakerKey(key))
                QVERIFY(label->isHidden());
        }
        QCOMPARE(model.value(QStringLiteral("sharpness")).toInt(), 20);
        panel.setProfileMakerMode(false);
        QVERIFY(!panel.profileMakerMode());
        QCOMPARE(model.value(QStringLiteral("sharpness")).toInt(), 20);
    }
};
QTEST_MAIN(ProfileComparisonTest)
#include "test_profilecomparison.moc"
