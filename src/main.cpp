#include <QApplication>
#include <QIcon>
#include <QCommandLineParser>
#include <QCommandLineOption>
#include <QSettings>
#include <QTimer>
#include <QWidget>

#include "app/mainwindow.h"
#include "app/portable.h"
#include <QMessageBox>
#include "app/script.h"
#include "jobs/jobrunner.h"

#include <QElapsedTimer>
#include <cstdio>

namespace {
// TDGUI_DEBUG_UI_STALL=<ms> (default 40): report each event the UI thread
// takes longer than that to handle (event type, receiver), innermost first.
// TDGUI_DEBUG_WINDOWS=1: report each top-level window as it is shown (class,
// object name, title, size), e.g. to find a stray window flashing at start.
class App : public QApplication
{
public:
    using QApplication::QApplication;
    bool notify(QObject *receiver, QEvent *event) override
    {
        if (m_logWindows && event->type() == QEvent::Show && receiver->isWidgetType()) {
            const auto *w = static_cast<QWidget *>(receiver);
            if (w->isWindow())
                fprintf(stderr, "window shown: %s \"%s\" \"%s\" %dx%d parent %s\n", w->metaObject()->className(),
                        qPrintable(w->objectName()), qPrintable(w->windowTitle()), w->width(), w->height(),
                        w->parentWidget() ? w->parentWidget()->metaObject()->className() : "none");        }
        if (m_stallMs < 0)
            return QApplication::notify(receiver, event);
        QElapsedTimer t;
        t.start();
        const int type = int(event->type());
        const QByteArray cls = receiver->metaObject()->className();
        ++m_depth;
        const bool ok = QApplication::notify(receiver, event);
        --m_depth;
        if (t.elapsed() >= m_stallMs)
            fprintf(stderr, "ui stall: %lld ms in event %d to %s (nesting %d)\n", t.elapsed(), type, cls.constData(), m_depth);
        return ok;
    }

private:
    const int m_stallMs = qEnvironmentVariableIsSet("TDGUI_DEBUG_UI_STALL")
        ? (qEnvironmentVariableIntValue("TDGUI_DEBUG_UI_STALL") > 0 ? qEnvironmentVariableIntValue("TDGUI_DEBUG_UI_STALL") : 40)
        : -1;
    int m_depth = 0;
    const bool m_logWindows = qEnvironmentVariableIsSet("TDGUI_DEBUG_WINDOWS");
};
} // namespace

int main(int argc, char *argv[])
{
    // --help / --version must work without a display: answer them before
    // creating the GUI application.
    // Headless queue runner (no display needed).
    for (int i = 1; i < argc; ++i) {
        if (QByteArray(argv[i]) == "--run-queue") {
            QCoreApplication core(argc, argv);
            QCoreApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
            QCoreApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
            QCoreApplication::setOrganizationName(QStringLiteral("tape-decode-gui"));
            if (!portable::configure()) {
                fprintf(stderr, "Portable mode requires a writable application folder.\n");
                return 1;
            }
            QCommandLineParser p;
            p.setApplicationDescription(QStringLiteral("Run the export jobs of a .tdjobs queue file."));
            p.addHelpOption();
            p.addOptions({{"run-queue", "Queue file (.tdjobs).", "file"},
                          {"workers", "Jobs to run at the same time in this process (default 1).", "n"},
                          {"watch", "Keep waiting for new jobs when the queue is empty (stop with Ctrl+C)."}});
            p.process(core);
            RunnerOptions o;
            o.queuePath = p.value("run-queue");
            o.workers = p.isSet("workers") ? std::max(1, p.value("workers").toInt()) : 1;
            o.watch = p.isSet("watch");
            return runJobQueue(o);
        }
    }
    for (int i = 1; i < argc; ++i) {
        const QByteArray a(argv[i]);
        if (a == "--help" || a == "-h" || a == "--version" || a == "-v" || a == "--help-all") {
            QCoreApplication core(argc, argv);
            QCoreApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
            QCoreApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
            QCommandLineParser parser;
            parser.setApplicationDescription(QStringLiteral("Decode, preview and export analog tape RF captures."));
            parser.addHelpOption();
            parser.addVersionOption();
            script::addOptions(parser);
            parser.addPositionalArgument(QStringLiteral("file"), QStringLiteral("RF capture or .tdproj to open."), QStringLiteral("[file]"));
            parser.process(core); // prints and exits
            return 0;
        }
    }
    App app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("tape-decode-gui"));
    QApplication::setOrganizationName(QStringLiteral("tape-decode-gui"));
    const bool portableSmokeTest = app.arguments().contains(QStringLiteral("--portable-smoke-test"));
    if (portableSmokeTest && !portable::enabled()) {
        fprintf(stderr, "Portable smoke test requires portable.mode beside the executable.\n");
        return 2;
    }
    if (!portable::configure()) {
        if (portableSmokeTest) {
            fprintf(stderr, "Portable configuration failed in %s\n", qPrintable(portable::root()));
            return 3;
        }
        QMessageBox::critical(nullptr, QStringLiteral("Portable mode"),
                              QStringLiteral("Extract the portable package to a writable folder."));
        return 1;
    }
    // Short name for window titles and the macOS application menu (QSettings
    // use the organization and application names above, which stay as they are).
    QApplication::setApplicationDisplayName(QStringLiteral("Jonas's Tape Decode"));
    QApplication::setApplicationVersion(QStringLiteral(TDGUI_VERSION));
    // Title bars, taskbar, About box: PNGs from resources/icons/make_icons.py; 16-32 px are the
    // simplified small design, QIcon picks the closest size for the device pixels it needs. On
    // macOS the window icon is also the Dock icon, so it is the macOS one (on its cream tile, like
    // the bundle's .icns) instead of the transparent drawing the other systems get.
    QIcon appIcon;
#ifdef Q_OS_MACOS
    for (int px : {64, 128, 256, 512})
        appIcon.addFile(QStringLiteral(":/icons/png/macos-%1.png").arg(px), QSize(px, px));
#else
    for (int px : {16, 24, 32, 48, 64, 128, 256})
        appIcon.addFile(QStringLiteral(":/icons/png/%1.png").arg(px), QSize(px, px));
#endif
    QApplication::setWindowIcon(appIcon);

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Decode, preview and export analog tape RF captures."));
    parser.addHelpOption();
    parser.addVersionOption();
    script::addOptions(parser);
    parser.addOption(QCommandLineOption(QStringLiteral("portable-smoke-test"), QStringLiteral("Verify portable GUI startup and settings, then exit.")));
    parser.addPositionalArgument(QStringLiteral("file"), QStringLiteral("RF capture to open."), QStringLiteral("[file]"));
    parser.process(app);

    MainWindow window;
    window.resize(1600, 950);
    window.show();

    if (portableSmokeTest) {
        // Only succeed after the actual main window has been constructed and
        // the GUI event loop is running. Write through ordinary QSettings.
        QTimer::singleShot(0, &window, [&window] {
            QSettings settings;
            settings.setValue(QStringLiteral("portable/smokeTest"), true);
            settings.sync();
            fprintf(stderr, "Portable smoke test settings: %s\n", qPrintable(settings.fileName()));
            const bool ok = window.isVisible() && settings.status() == QSettings::NoError
                            && settings.format() == QSettings::IniFormat;
            fprintf(stderr, "Portable smoke test: %s\n", ok ? "passed" : "failed");
            fflush(stderr);
            QApplication::exit(ok ? 0 : 4);
        });
        return app.exec();
    }

    if (script::wanted(parser)) {
        int code = -1;
        QTimer::singleShot(0, &window, [&] {
            code = script::run(&window, parser);
            if (code >= 0)
                QApplication::exit(code);
        });
        const int rc = app.exec();
        return code >= 0 ? code : rc;
    }
    if (!parser.positionalArguments().isEmpty()) {
        // As if chosen in the GUI: a project, or a capture with the format, rate
        // and audio guessed (Source panel).
        const QString file = parser.positionalArguments().first();
        QTimer::singleShot(0, &window, [&window, file] { window.openFile(file); });
    }
    if (!portable::enabled())
        QTimer::singleShot(1500, &window, [&window] { window.checkForUpdatesAtStart(); });
    return app.exec();
}
