#include "app/mainwindow.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QDockWidget>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QMenuBar>
#include <QMessageBox>
#include <QCheckBox>
#include <QDesktopServices>
#include <QUrl>
#include "app/updatecheck.h"
#include <QSet>
#include <QSettings>
#include <QStyle>
#include <QTabWidget>
#include <QToolBar>
#include <QVBoxLayout>

#include "app/captureguess.h"
#include "app/sourcepanel.h"
#include "app/audiotracksdialog.h"
#include <QStandardPaths>
#include <QDir>
#include <QThread>
#include "app/project.h"
#include "export/exportdialog.h"
#include "jobs/jobqueue.h"
#include "jobs/jobspec.h"
#include "jobs/jobswindow.h"
#include "audio/audioengine.h"
#include "engine/playback.h"
#include "engine/chromarenderer.h"
#include "settings/stageoptions.h"
#include "settings/settingsmodel.h"
#include "settings/settingspanel.h"
#include <QFile>
#include <QJsonDocument>
#include "widgets/audiowaveform.h"
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QToolButton>
#include "engine/previewengine.h"
#include "widgets/scopes.h"
#include "widgets/timeline.h"
#include "widgets/videoview.h"
#include "widgets/busyspinner.h"
#include "widgets/elidedlabel.h"
#include "widgets/icons.h"
#include "export/ffmpegargs.h"
#include "export/exportplan.h"
#include "export/quickexport.h"
#include <QInputDialog>
#include <QDialogButtonBox>
#include <QDialog>
#include <QPlainTextEdit>
#include <QSlider>
#include <QButtonGroup>
#include <QSpinBox>
#include <QStandardItemModel>
namespace {
QString crosshatchPresetOf(const QByteArray &options);
constexpr double kDefaultFirDelayUs=0.25;
constexpr double kDefaultFirEvenPercent=-10.0;
constexpr double kDefaultFirOddPercent=10.0;
}
#include <QGroupBox>
#include <QFormLayout>
#include <QSignalBlocker>
#include <QToolTip>
#include <QEvent>
#include <QPainter>
#include <QPixmap>
#include <QSaveFile>
#include <QJsonArray>
#include <algorithm>
#include <complex>
#include <QTextBrowser>
#include <cmath>
#include <functional>
#include "app/profiles.h"
#include "settings/preferencesdialog.h"
#include "settings/rowlayout.h"
#include <QCompleter>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QJsonObject>
#include <QClipboard>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHeaderView>
#include <QLocale>
#include <QPushButton>
#include <QTime>
#include <QTreeWidget>
#include <QWidgetAction>
#include <QtConcurrent/QtConcurrentRun>

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent)
{
    setWindowTitle(QGuiApplication::applicationDisplayName());
    setUnifiedTitleAndToolBarOnMac(true);
    m_engine = new PreviewEngine(this);
    m_audio = new AudioEngine(this);
    m_playback = new PlaybackController(m_engine, m_audio, this);
    buildUi();
    buildMenus();
    qApp->installEventFilter(this);
    applyPreviewThreads();

    m_seekTimer.setSingleShot(true);
    m_seekTimer.setInterval(40);
    connect(&m_seekTimer, &QTimer::timeout, this, [this] {
        if (m_seekPending) {
            m_seekPending = false;
            m_engine->seek(m_pendingSeek, m_audio->prefetch(m_pendingSeek));
        }
    });

    connect(m_engine, &PreviewEngine::frameChanged, this, &MainWindow::onFrame);
    // A seek or a settings change decoding while paused: "Decoding…" in the status.
    connect(m_engine, &PreviewEngine::busyChanged, this, [this] { updatePlayRate(); });
    connect(m_engine, &PreviewEngine::noSignal, this, &MainWindow::onNoSignal);
    connect(m_engine, &PreviewEngine::searchGaveUp, this, &MainWindow::onSearchGaveUp);
    connect(m_engine, &PreviewEngine::errorOccurred, this,
            [this](const QString &msg) { reportError(tr("Decode error: %1").arg(msg)); });
    connect(m_engine, &PreviewEngine::bufferChanged, this, [this](int ahead) {
        m_bufferText = (ahead == 1 ? tr("Buffer 1 frame · decoding %2 fps") : tr("Buffer %1 frames · decoding %2 fps").arg(ahead))
                           .arg(m_engine->framesPerSecond(), 0, 'f', 1);
        // Only shown while playing: when paused, the read-ahead is of no interest.
        updatePlayRate();
    });
    connect(m_timeline, &Timeline::seekRequested, this, &MainWindow::requestSeek);

    m_autoSaveTimer.setSingleShot(true);
    m_autoSaveTimer.setInterval(2000);
    connect(&m_autoSaveTimer, &QTimer::timeout, this, [this] {
        if (!autoSaveEnabled() || m_projectPath.isEmpty() || !m_engine->source())
            return;
        if (m_autoSaveWatcher.isRunning()) {
            m_autoSaveTimer.start(); // try again after the save in progress
            return;
        }
        // The field index (JSON of every decoded field) is serialised and the
        // file written on a worker thread: the UI does not stall on it.
        Project p = currentProject(false);
        FieldIndex *index = m_engine->index();
        const QString path = m_projectPath;
        m_autoSaveWatcher.setFuture(QtConcurrent::run([p, index, path]() mutable {
            p.fieldIndex = index->toJson();
            return p.save(path, nullptr);
        }));
    });
    connect(m_settings, &SettingsModel::valueChanged, this, &MainWindow::scheduleAutoSave);
    connect(m_timeline, &Timeline::inOutChanged, this, &MainWindow::scheduleAutoSave);
    connect(m_timeline, &Timeline::markersChanged, this, &MainWindow::scheduleAutoSave);
    connect(m_audio, &AudioEngine::tracksChanged, this, &MainWindow::scheduleAutoSave);
    auto *indexSave = new QTimer(this);
    indexSave->setInterval(15000);
    connect(indexSave, &QTimer::timeout, this, &MainWindow::scheduleAutoSave);
    indexSave->start();

    setAcceptDrops(true);
    connect(m_view, &VideoView::emptyClicked, this, &MainWindow::openFileDialog);
    connect(m_view, &VideoView::recentFileClicked, this, &MainWindow::openRecent);
    connect(m_view, &VideoView::messageActionClicked, this, [this] {
        m_settingsDock->show();
        m_settingsDock->raise();
        m_sourcePanel->reveal();
    });
    connect(m_audio, &AudioEngine::tracksChanged, this, &MainWindow::updateSourceState);
    connect(m_audio, &AudioEngine::tracksChanged, this, &MainWindow::updateAudioFields);
    connect(m_timeline, &Timeline::inOutChanged, this, &MainWindow::updateInOut);
    connect(m_timeline, &Timeline::inOutDragged, this, &MainWindow::updateInOut);
    updateSourceState();
    connect(m_timeline, &Timeline::markersChanged, this, &MainWindow::updateExportChoices);

    QSettings s;
    // Remember everything: the last tape profile and settings (the scope view: ScopesPanel).
    m_restoring = true;
    // Machine-level settings (Preferences) come from "preferences/machine"
    // only (once migrated from "settings/last"); projects and presets do not
    // change them.
    m_settings->setMachineValuesLocked(true);
    const QJsonObject last = QJsonDocument::fromJson(s.value(QStringLiteral("settings/last")).toByteArray()).object();
    QJsonObject machine = QJsonDocument::fromJson(s.value(QStringLiteral("preferences/machine")).toByteArray()).object();
    if (!s.contains(QStringLiteral("preferences/machine")))
        for (auto it = last.begin(); it != last.end(); ++it)
            if (m_settings->isMachine(it.key()) || it.key() == QLatin1String("preview_cache_frames"))
                machine.insert(it.key(), it.value());
    // "Frames decoded ahead" (preview_cache_frames) is now the same buffer as
    // "Buffer before playing" (playback_buffer_seconds): a raised frame count
    // becomes seconds (at 25 frames/s) where the buffer was left at its
    // default, never lowering it below that default.
    if (machine.contains(QStringLiteral("preview_cache_frames"))) {
        const QString bufferKey = QStringLiteral("playback_buffer_seconds");
        if (!machine.contains(bufferKey)) {
            const int seconds = int(std::ceil(machine.value(QStringLiteral("preview_cache_frames")).toDouble() / 25.0));
            if (seconds > m_settings->value(bufferKey).toInt())
                machine.insert(bufferKey, seconds);
        }
        machine.remove(QStringLiteral("preview_cache_frames"));
    }
    for (auto it = machine.begin(); it != machine.end(); ++it)
        if (m_settings->isMachine(it.key()))
            m_settings->setValue(it.key(), it.value());
    m_settings->setValues(last);
    m_restoring = false;
    m_playback->setBufferSeconds(m_settings->value(QStringLiteral("playback_buffer_seconds")).toDouble());
    applyFrameCache();
    applyPreviewLook();
    // The tape profile ("profile/tape"; formerly "profile/last", which could
    // name a user profile, now a preset) and the preset.
    const QString legacyProfile = s.value(QStringLiteral("profile/last")).toString();
    QString tape = s.value(QStringLiteral("profile/tape")).toString();
    if (tape.isEmpty()) {
        profiles::Preset legacyPreset;
        if (profiles::findPreset(profiles::legacyPresetName(legacyProfile), &legacyPreset))
            tape = legacyPreset.base;
        else if (profiles::legacyPresetName(legacyProfile).isEmpty())
            tape = legacyProfile;
    }
    if (tape.isEmpty())
        tape = s.value(QStringLiteral("open/profile"), QStringLiteral("PAL_VHS")).toString();
    m_open.profile = tape;
    m_sourcePanel->setTapeProfile(tape);
    m_presets->setTapeProfile(tape);
    m_presets->restore(legacyProfile);
    updateProfileDefaults();
    updateExportChoices();
    m_rememberTimer.setSingleShot(true);
    m_rememberTimer.setInterval(300);
    connect(&m_rememberTimer, &QTimer::timeout, this, &MainWindow::rememberSettings);
    connect(m_settings, &SettingsModel::valueChanged, this, [this](const QString &key) {
        m_rememberTimer.start(); // a spin box held down: one write, not one per step
        if (key == QLatin1String("export_profile"))
            updateExportChoices();
    });
    m_view->setFocus(); // not the settings filter: keys are commands
    if (!restoreState(s.value(QStringLiteral("window/state")).toByteArray())) {
        resize(1500, 950);
        resizeDocks({m_settingsDock, m_scopesDock}, {370, 360}, Qt::Horizontal);
    }
    // The panels cannot float any more (no title bars): put back any that a
    // saved layout from an older version had floating.
    for (QDockWidget *d : {m_settingsDock, m_scopesDock, m_timelineDock})
        if (d->isFloating())
            d->setFloating(false);
    updateWindowTitle();
    // The full decoder remains available in the original dock.
    m_settingsPanel->setProfileMakerMode(true);
}

MainWindow::~MainWindow()
{
    qApp->removeEventFilter(this);
    m_manualTimer.stop();
    m_autoSaveWatcher.waitForFinished(); // it reads the engine's field index
    delete m_jobs; // a top-level window of its own (showJobs)
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (!m_showTooltips && event->type() == QEvent::ToolTip) {
        QToolTip::hideText();
        event->accept();
        return true;
    }
    return QMainWindow::eventFilter(watched,event);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (isFullScreen())
        setFullScreenMode(false); // save the normal layout
    QSettings s;
    s.setValue(QStringLiteral("window/state"), saveState());
    if (m_rememberTimer.isActive()) {
        m_rememberTimer.stop();
        rememberSettings();
    }
    m_autoSaveWatcher.waitForFinished();
    if (autoSaveEnabled() && !m_projectPath.isEmpty() && m_engine->source())
        saveProject(m_projectPath);
    m_playback->stop();
    QMainWindow::closeEvent(event);
}

void MainWindow::buildUi()
{
    m_view = new VideoView;
    auto *central = new QWidget;
    auto *centralLayout = new QVBoxLayout(central);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);
    centralLayout->addWidget(m_view, 1);
    setCentralWidget(central);

    m_settingsDock = new QDockWidget(tr("Decode Settings"), this);
    m_settingsDock->setObjectName(QStringLiteral("settingsDock"));
    m_settings = new SettingsModel(this);
    m_settings->loadBuiltinSchemas();
    m_settingsPanel = new SettingsPanel(m_settings);
    m_beforeEngine = new PreviewEngine(this);
    m_beforeEngine->setDecodeThreads(1);
    m_beforeEngine->setBufferSeconds(0);
    PreviewEngine::CacheConfig beforeCache;
    beforeCache.ramLimitBytes = qint64(128) << 20;
    m_beforeEngine->setCacheConfig(beforeCache);
    auto *abActions = new QWidget;
    auto *abLayout = new QVBoxLayout(abActions);
    abLayout->setContentsMargins(6, 4, 6, 4);
    m_comparisonInfo = new QLabel(tr("A/B: open an RF capture"));
    m_comparisonInfo->setWordWrap(true);
    abLayout->addWidget(m_comparisonInfo);
    auto *abRow = new QHBoxLayout;
    auto *viewA = new QPushButton(tr("A Original"));
    auto *viewSplit = new QPushButton(tr("Split"));
    auto *viewB = new QPushButton(tr("B Modified"));
    viewA->setObjectName(QStringLiteral("showOriginal"));
    viewSplit->setObjectName(QStringLiteral("showSplit"));
    viewB->setObjectName(QStringLiteral("showModified"));
    auto *views=new QButtonGroup(this);
    views->setExclusive(true);
    for (auto *button : {viewA,viewSplit,viewB}) {
        button->setCheckable(true);
        views->addButton(button);
        abRow->addWidget(button);
    }
    // The checked button always describes the actual visible image.
    // Keep the requested split internally and restore it once A is ready.
    auto syncViews=[this,viewA,viewSplit,viewB]{
        const bool available=m_view->hasComparisonFrame();
        viewA->setEnabled(available);
        viewSplit->setEnabled(available);
        const double value=m_view->comparisonSplit();
        (!available||value<=0.0?viewB:value>=1.0?viewA:viewSplit)->setChecked(true);
    };
    connect(viewA,&QPushButton::clicked,this,[this]{m_view->setComparisonSplit(1.0);});
    connect(viewSplit,&QPushButton::clicked,this,[this]{m_view->setComparisonSplit(0.5);});
    connect(viewB,&QPushButton::clicked,this,[this]{m_view->setComparisonSplit(0.0);});
    connect(m_view,&VideoView::comparisonSplitChanged,this,[syncViews](double){syncViews();});
    connect(m_view,&VideoView::comparisonAvailabilityChanged,this,[syncViews](bool){syncViews();});
    syncViews();
    m_revertComparison = new QPushButton(tr("Reset B to original"));
    m_revertComparison->setObjectName(QStringLiteral("revertComparison"));
    m_revertComparison->setEnabled(false);
    abLayout->addLayout(abRow);
    abLayout->addWidget(m_revertComparison);
    auto *saveProfile = new QPushButton(tr("Save Preset As..."));
    connect(saveProfile, &QPushButton::clicked, this, [this] { m_presets->savePresetAs(); });
    auto *filters = new QGroupBox(tr("FIR and chroma"));
    auto *filtersLayout = new QVBoxLayout(filters);
    m_firEnabled = new QCheckBox(tr("Enable FIR"));
    m_legacyAgc = new QCheckBox(tr("Legacy Chroma AGC"));
    m_phaseQuiet = new QCheckBox(tr("Phase Quiet (PAL VHS LP)"));
    m_phaseQuiet->setObjectName(QStringLiteral("phaseQuietProfile"));
    filtersLayout->addWidget(m_phaseQuiet);
    filtersLayout->addWidget(m_firEnabled);
    connect(m_phaseQuiet,&QCheckBox::toggled,this,&MainWindow::selectPhaseQuiet);
    filtersLayout->addWidget(m_legacyAgc);
    m_firState = new QLabel(tr("FIR: no coefficients"));
    m_firState->setWordWrap(true);
    filtersLayout->addWidget(m_firState);
    abLayout->addWidget(filters);
    connect(m_firEnabled,&QCheckBox::toggled,this,&MainWindow::setFirEnabled);
    connect(m_legacyAgc,&QCheckBox::toggled,this,[this](bool on) {m_settings->setValue(QStringLiteral("legacy_chroma_agc"),on);});

    auto *manual = new QGroupBox(tr("Manual FIR correction"));
    m_manualBox = manual;
    auto *manualLayout = new QVBoxLayout(manual);
    auto *form = new QFormLayout;
    auto spin = [&](const QString &label, const QString &name, double lo, double hi, double step, double value, const QString &suffix) {
        auto *s = new QDoubleSpinBox;
        s->setObjectName(name);
        s->setRange(lo,hi);s->setDecimals(3);s->setSingleStep(step);s->setValue(value);s->setSuffix(suffix);
        s->setKeyboardTracking(false);
        form->addRow(label,s);
        return s;
    };
    m_manualDelay=spin(tr("Delay"),QStringLiteral("firDelay"),0.025,2.0,0.025,kDefaultFirDelayUs,tr(" us"));
    m_manualEven=spin(tr("Amplitude (even)"),QStringLiteral("firEven"),-25,25,0.25,kDefaultFirEvenPercent,tr(" %"));
    m_manualOdd=spin(tr("Phase (odd)"),QStringLiteral("firOdd"),-25,25,0.25,kDefaultFirOddPercent,tr(" %"));
    auto slider = [&](QDoubleSpinBox *s, const QString &name) {
        auto *bar=new QSlider(Qt::Horizontal);
        bar->setObjectName(name);
        bar->setRange(-100,100);
        bar->setValue(qRound(s->value()*4));
        bar->setTracking(true);
        bar->setAccessibleName(s->objectName());
        connect(bar,&QSlider::valueChanged,s,[s](int v){s->setValue(v*0.25);});
        connect(s,&QDoubleSpinBox::valueChanged,bar,[bar](double v){
            const QSignalBlocker block(bar);
            bar->setValue(qRound(v*4));
        });
        return bar;
    };
    m_evenSlider=slider(m_manualEven,QStringLiteral("firEvenSlider"));
    m_oddSlider=slider(m_manualOdd,QStringLiteral("firOddSlider"));
    // Place each slider immediately under its numeric control.
    form->insertRow(2,m_evenSlider);
    form->addRow(m_oddSlider);
    manualLayout->addLayout(form);
    auto *manualHint = new QLabel(tr("Adjust B live. Default: 0.250 us, -10% even, +10% odd. Use B as adjustment base for another correction. A never changes."));
    manualHint->setWordWrap(true);
    manualLayout->addWidget(manualHint);
    auto *rebase = new QPushButton(tr("Use B as adjustment base"));
    auto *clear = new QPushButton(tr("Remove FIR"));
    auto *manualRow = new QHBoxLayout;
    manualRow->addWidget(rebase,1);
    manualRow->addWidget(clear);
    manualLayout->addLayout(manualRow);
    auto *defaults=new QPushButton(tr("Apply default FIR correction"));
    defaults->setObjectName(QStringLiteral("applyDefaultFir"));
    manualLayout->addWidget(defaults);
    connect(defaults,&QPushButton::clicked,this,[this]{
        if(!m_engine->source())return;
        setManualFirValues(kDefaultFirDelayUs,kDefaultFirEvenPercent,kDefaultFirOddPercent);
        // Keep the frozen seed: clicking again must not accumulate the same correction.
        applyManualFir();
    });
    m_manualTimer.setSingleShot(true);
    m_manualTimer.setInterval(250);
    connect(&m_manualTimer,&QTimer::timeout,this,[this]{applyManualFir();});
    for (auto *s : {m_manualDelay,m_manualEven,m_manualOdd})
        connect(s,&QDoubleSpinBox::valueChanged,this,[this](double){m_manualTimer.start();});
    connect(rebase,&QPushButton::clicked,this,[this]{
        if (m_manualTimer.isActive()) {m_manualTimer.stop();applyManualFir();}
        resetManualFir();
        refreshFirControls();
        m_firQuality->setPlainText(tr("Current B is the new manual adjustment base. A is unchanged."));
    });
    connect(clear,&QPushButton::clicked,this,[this]{applyManualFir(true);});
    auto *exportProfile = new QPushButton(tr("Export Profile JSON..."));
    m_firQuality = new QPlainTextEdit(tr("Manual settings affect B only."));
    m_firQuality->setReadOnly(true);
    m_firQuality->setAccessibleName(tr("Manual FIR status"));
    m_firQuality->setFixedHeight(m_firQuality->fontMetrics().lineSpacing()*3+16);
    abLayout->addWidget(m_firQuality);
    abLayout->addWidget(manual);
    abLayout->addWidget(buildCrosshatchPanel());
    abLayout->addWidget(buildEdgeCorrectionPanel(true));
    abLayout->addWidget(buildEdgeCorrectionPanel(false));
    abLayout->addWidget(exportProfile);
    abLayout->addWidget(saveProfile);
    connect(exportProfile, &QPushButton::clicked, this, &MainWindow::exportFirProfile);
    m_settingsPanel->setProfileMakerActions(abActions);
    refreshFirControls();
    connect(m_revertComparison, &QPushButton::clicked, this, &MainWindow::revertComparison);
    connect(m_settingsPanel, &SettingsPanel::profileMakerModeChanged, this, [this](bool on) {
        m_view->setComparisonEnabled(on);
        resetManualFir();
        refreshFirControls();
        if (!on) clearBeforeCache(); // retain the immutable original specification
        updateComparison();
    });
    connect(m_beforeEngine, &PreviewEngine::frameChanged, this, [this](const FramePtr &frame, const QImage &image) {
        if (!m_settingsPanel->profileMakerMode() || m_beforeEngine->seekPending()
            || m_beforeEngine->source() != m_beforeSource || m_beforeEngine->spec() != m_beforeSpec
            || frame != m_beforeEngine->currentFrame() || image.cacheKey() != m_beforeEngine->currentImage().cacheKey()
            || !m_beforeRequestedFor || !comparisonCandidateReady())
            return;
        m_beforeFrame = frame;
        m_beforeImage = image;
        updateComparison();
    });
    connect(m_beforeEngine, &PreviewEngine::errorOccurred, this, [this](const QString &error) {
        if (m_settingsPanel->profileMakerMode() && m_beforeRequestedFor) {
            m_view->setComparisonStatus(tr("Original A decode failed"));
            m_comparisonInfo->setText(tr("A/B: %1").arg(error));
        }
    });
    connect(m_beforeEngine, &PreviewEngine::searchGaveUp, this, [this](quint64, quint64) {
        if (m_settingsPanel->profileMakerMode() && m_beforeRequestedFor) {
            m_view->setComparisonStatus(tr("Original A has no matching frame"));
        }
    });
    // The Source panel (capture file, format, rate, tape profile; audio) above the settings.
    m_sourcePanel = new SourcePanel;
    m_offsetMs = m_sourcePanel->offsetBox();
    m_offsetLabel = m_sourcePanel->offsetLabel();
    connect(m_sourcePanel, &SourcePanel::browseRequested, this, &MainWindow::openFileDialog);
    connect(m_sourcePanel, &SourcePanel::pathEntered, this, [this](const QString &path) {
        if (m_engine->source() && QFileInfo(path) == QFileInfo(m_open.path))
            return; // already open (its format and rate are as shown)
        if (!QFileInfo(path).isFile()) {
            reportError(tr("No such file: %1").arg(path));
            return;
        }
        openFile(path);
    });
    connect(m_sourcePanel, &SourcePanel::inputChanged, this, &MainWindow::applySourceInput);
    connect(m_sourcePanel, &SourcePanel::sidecarChosen, this, &MainWindow::setSidecarTrack);
    connect(m_sourcePanel, &SourcePanel::hifiChosen, this, &MainWindow::setHiFiTrack);
    connect(m_offsetMs, &QDoubleSpinBox::valueChanged, this, [this](double ms) {
        const int t = m_audio->monitorTrack();
        if (t >= 0)
            m_audio->setOffset(t, ms / 1000.0);
    });
    // The Preset row (combo + ▾ menu), the Source panel's System/Format and Preferences.
    m_presets = new profiles::PresetController(m_settings, this);
    auto *presetMenuButton = rowlayout::accessoryButton();
    presetMenuButton->setArrowType(Qt::DownArrow);
    presetMenuButton->setToolTip(tr("Save, delete, revert, load and export presets"));
    presetMenuButton->setAccessibleName(tr("Preset actions"));
    presetMenuButton->setPopupMode(QToolButton::InstantPopup);
    presetMenuButton->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0; }"));
    auto *presetMenu = new QMenu(presetMenuButton);
    m_presets->populateMenu(presetMenu);
    presetMenuButton->setMenu(presetMenu);
    m_sourcePanel->setPresetWidgets(m_presets->combo(), presetMenuButton);
    m_settingsPanel->setHeader(m_sourcePanel);
    // Reset All in the filter row: the Preset menu's action, as an icon.
    auto *resetAll = new QAction(icons::revert(), tr("Reset All to Defaults…"), this);
    resetAll->setToolTip(m_presets->resetAllAction()->toolTip());
    resetAll->setEnabled(m_presets->resetAllAction()->isEnabled());
    connect(resetAll, &QAction::triggered, m_presets, &profiles::PresetController::resetAllToDefaults);
    connect(m_presets->resetAllAction(), &QAction::enabledChanged, resetAll, &QAction::setEnabled);
    m_settingsPanel->addFilterAction(resetAll);
    m_settingsDock->setWidget(m_settingsPanel);
    connect(m_sourcePanel, &SourcePanel::tapeProfileChosen, this, &MainWindow::selectProfile);
    connect(m_presets, &profiles::PresetController::tapeProfileRequested, this, &MainWindow::selectProfile);
    connect(m_presets, &profiles::PresetController::message, this, [this](const QString &text) { showStatus(text, 5000); });
    connect(m_presets, &profiles::PresetController::stateChanged, this, &MainWindow::updateWindowTitle);
    m_preferencesAction = new QAction(tr("Preferences…"), this);
    m_preferencesAction->setMenuRole(QAction::PreferencesRole);
    QList<QKeySequence> prefKeys = QKeySequence::keyBindings(QKeySequence::Preferences);
    if (prefKeys.isEmpty())
        prefKeys << QKeySequence(Qt::CTRL | Qt::Key_Comma);
    m_preferencesAction->setShortcuts(prefKeys);
    m_preferencesAction->setToolTip(tr("Settings of this computer: threads, buffers, the ffmpeg executable"));
    connect(m_preferencesAction, &QAction::triggered, this, &MainWindow::showPreferences);
    connect(m_settings, &SettingsModel::valueChanged, this, &MainWindow::onSettingChanged);
    m_respecTimer.setSingleShot(true);
    m_respecTimer.setInterval(350);
    connect(&m_respecTimer, &QTimer::timeout, this, &MainWindow::rebuildSpec);
    connect(&m_specWatcher, &QFutureWatcher<SpecJob>::finished, this, [this] {
        const SpecJob job = m_specWatcher.result();
        if (m_specPending) {
            // Settings changed while building: this spec is outdated.
            m_specPending = false;
            rebuildSpec();
            return;
        }
        if (job.source != m_engine->source() || job.profile != m_open.profile)
            return; // another capture or profile meanwhile
        if (!job.spec) {
            m_view->setComparisonStatus(tr("A/B: invalid settings - revert to A"));
            updateComparisonControls();
            reportError(tr("Invalid decoder settings: %1").arg(job.error));
            if (m_engine->spec() && m_engine->spec()->profile() != job.profile) {
                // No decoder for the new tape profile: stop decoding with the
                // old one (the panels show the new one) and show nothing, as
                // when the capture is opened with this profile.
                m_engine->setInput(m_engine->source(), nullptr);
                clearPicture();
                m_view->setMessage(tr("Invalid decoder settings: %1\nCheck the input format, sample rate and tape profile.").arg(job.error),
                                   tr("Show the source options"));
            }
            return;
        }
        applySpec(job.spec, job.options);
    });
    addDockWidget(Qt::LeftDockWidgetArea, m_settingsDock);

    m_scopesDock = new QDockWidget(tr("Scopes"), this);
    m_scopesDock->setObjectName(QStringLiteral("scopesDock"));
    m_scopes = new ScopesPanel; // feeds the scopes of its view as they are shown
    m_scopesDock->setWidget(m_scopes);
    connect(m_view, &VideoView::frameLineClicked, m_scopes, &ScopesPanel::showLine);
    // The picture's marker follows the line scope's field/line spin boxes
    // (setMarkedLine emits nothing, so a click does not loop back).
    connect(m_scopes->lineScope()->scope(), &LineScope::lineChanged, m_view, &VideoView::setMarkedLine);
    m_scopeTimer.setSingleShot(true);
    connect(&m_scopeTimer, &QTimer::timeout, this, &MainWindow::updateScopes);
    // No line marker on the picture while the scopes are hidden.
    connect(m_scopesDock, &QDockWidget::visibilityChanged, m_view, &VideoView::setLineMarkerVisible);
    addDockWidget(Qt::RightDockWidgetArea, m_scopesDock);

    m_timelineDock = new QDockWidget(tr("Timeline"), this);
    m_timelineDock->setObjectName(QStringLiteral("timelineDock"));
    auto *tl = new QWidget;
    auto *tlLayout = new QVBoxLayout(tl);
    tlLayout->setContentsMargins(4, 2, 4, 4);
    m_wave = new AudioWaveform(m_audio);
    m_wave->setTopDb(QSettings().value(QStringLiteral("view/audioTopDb"), 0.0).toDouble());
    connect(m_wave, &AudioWaveform::topDbChanged, this,
            [](double db) { QSettings().setValue(QStringLiteral("view/audioTopDb"), db); });
    m_wave->setMinimumHeight(64);
    m_wave->setMaximumHeight(110);
    tlLayout->addWidget(m_wave);
    m_timeline = new Timeline;
    m_timeline->setIndex(m_engine->index());
    tlLayout->addWidget(m_timeline, 1);
    // In/out/marker buttons under the timeline (the actions are created in buildMenus()).
    m_timelineBar = new QToolBar;
    m_timelineBar->setIconSize(QSize(16, 16));
    m_timelineBar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_timelineBar->setStyleSheet(QStringLiteral("QToolBar { border: 0; padding: 0; }"));
    tlLayout->addWidget(m_timelineBar);
    connect(m_wave, &AudioWaveform::seekRequested, this, &MainWindow::seekTo);
    connect(m_wave, &AudioWaveform::addTrackRequested, this, [this](const QPoint &at) {
        QMenu menu(this);
        menu.addAction(tr("Add Sidecar Audio…"), this, &MainWindow::addAudioTrackDialog);
        menu.addAction(tr("Add HiFi RF Capture…"), this, &MainWindow::addHiFiTrackDialog);
        menu.exec(at);
    });
    m_timelineDock->setWidget(tl);
    addDockWidget(Qt::BottomDockWidgetArea, m_timelineDock);

    m_transport = addToolBar(tr("Transport"));
    m_transport->setObjectName(QStringLiteral("transport"));
    // A fixed bar (no grip, cannot be dragged off or hidden from a context menu).
    m_transport->setMovable(false);
    m_transport->setFloatable(false);
    m_transport->setContextMenuPolicy(Qt::PreventContextMenu);
    m_transport->toggleViewAction()->setVisible(false);
    m_transport->setIconSize(QSize(16, 16));
    // The timecode: a framed button (click: Go to Time or Frame), fixed-pitch digits.
    m_timeLabel = new QToolButton;
    m_timeLabel->setObjectName(QStringLiteral("timecode"));
    m_timeLabel->setText(QStringLiteral("--:--:--.---"));
    QFont tc = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    tc.setPointSizeF(m_timeLabel->font().pointSizeF() * 1.25);
    tc.setBold(true);
    m_timeLabel->setFont(tc);
    m_timeLabel->setFixedWidth(QFontMetrics(tc).horizontalAdvance(QStringLiteral("00:00:00.000")) + 22);
    m_timeLabel->setCursor(Qt::PointingHandCursor);
    m_timeLabel->setAccessibleName(tr("Timecode"));
    m_timeLabel->setAccessibleDescription(tr("Go to a time or frame"));
    m_timeLabel->setStyleSheet(QStringLiteral(
        "QToolButton#timecode { border: 1px solid palette(mid); border-radius: 4px; background: palette(base);"
        "  padding: 1px 6px; }"
        "QToolButton#timecode:hover { border-color: palette(highlight); }"
        "QToolButton#timecode:pressed { background: palette(alternate-base); }"));
    // The status line lives in the transport bar (there is no status bar):
    // transient messages, then the error button and the play state on the
    // right. Text that changes all the time gets a fixed width so nothing jumps.
    m_messageLabel = new ElidedLabel;
    m_messageLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_messageTimer.setSingleShot(true);
    connect(&m_messageTimer, &QTimer::timeout, this, [this] {
        m_messageLabel->setText(QString());
        m_messageLabel->setToolTip(QString());
    });
    // One place for the playback/frame state: the frame's number, sync
    // confidence and bPSNR when paused; the play rate and read-ahead while
    // playing; "Buffering" with a spinner while filling the buffer. A fixed
    // width (the longest text) so the toolbar does not jump; elided if short.
    m_playState = new ElidedLabel;
    m_playState->setAlignment(Qt::AlignRight);
    m_playState->setMinimumTextWidth(0);
    {
        const QFontMetrics fm(m_playState->font());
        const int w = std::max({fm.horizontalAdvance(tr("Playing · 99.9 fps · Buffer 999 frames · decoding 999.9 fps")),
                                fm.horizontalAdvance(tr("Frame ≈9999999  ·  Sync confidence 100  ·  bPSNR 99.9 dB")),
                                fm.horizontalAdvance(tr("Buffering 99.9 of 120 s"))});
        m_playState->setFixedWidth(w + 16);
    }
    m_playState->setForegroundRole(QPalette::PlaceholderText);
    m_spinner = new BusySpinner;
    {
        QSizePolicy sp = m_spinner->sizePolicy();
        sp.setRetainSizeWhenHidden(true); // the status text does not move when it shows
        m_spinner->setSizePolicy(sp);
    }
    m_spinner->hide();
    // The last errors stay reachable here after their message is gone.
    m_errorButton = new QToolButton;
    m_errorButton->setIcon(icons::warning());
    m_errorButton->setAutoRaise(true);
    m_errorButton->setAccessibleName(tr("Recent Errors"));
    m_errorButton->hide();
    connect(m_errorButton, &QToolButton::clicked, this, &MainWindow::showErrors);
}

void MainWindow::buildMenus()
{
    // Actions with a shortcut in their tooltip; `needsSource`: disabled until a capture is open.
    auto act = [this](const QIcon &icon, const QString &text, const QList<QKeySequence> &keys, const QString &tipText,
                      bool needsSource, auto slot) {
        auto *a = new QAction(icon, text, this);
        a->setShortcuts(keys);
        const QString k = keys.isEmpty() ? QString() : keys.first().toString(QKeySequence::NativeText);
        a->setToolTip(k.isEmpty() ? tipText : QStringLiteral("%1 (%2)").arg(tipText, k));
        connect(a, &QAction::triggered, this, slot);
        addAction(a); // shortcuts work even when the action is in no visible menu or toolbar
        if (needsSource)
            m_sourceActions << a;
        return a;
    };
    const QIcon none;

    // --- File ---
    QMenu *file = menuBar()->addMenu(tr("&File"));
    file->addAction(act(none, tr("&Open RF Capture…"), {QKeySequence::Open}, tr("Open an RF capture (or a project): it opens at once, the Source section shows its options"), false, [this] { openFileDialog(); }));
    file->addAction(act(none, tr("Open &Project…"), {Qt::CTRL | Qt::SHIFT | Qt::Key_O}, tr("Open a project"), false, [this] {
        QSettings st;
        const QString dir = m_projectPath.isEmpty() ? st.value(QStringLiteral("project/dir"), st.value(QStringLiteral("open/dir"))).toString()
                                                    : QFileInfo(m_projectPath).absolutePath();
        const QString f = QFileDialog::getOpenFileName(this, tr("Open Project"), dir, tr("Tape-decode GUI projects (*.tdproj)"));
        if (f.isEmpty())
            return;
        st.setValue(QStringLiteral("project/dir"), QFileInfo(f).absolutePath());
        QString err;
        if (!openProject(f, &err))
            QMessageBox::critical(this, tr("Open Project"), err);
    }));
    m_recentMenu = file->addMenu(tr("Open &Recent"));
    connect(m_recentMenu, &QMenu::aboutToShow, this, &MainWindow::fillRecentMenu);
    file->addSeparator();
    file->addAction(act(none, tr("&Save Project"), {QKeySequence::Save}, tr("Save the project (next to the capture unless saved under another name; Preferences can save it automatically)"), true,
                        [this] {
                            QString err;
                            if (m_projectPath.isEmpty())
                                return;
                            if (saveProject(m_projectPath, &err))
                                showStatus(tr("Saved %1").arg(QFileInfo(m_projectPath).fileName()), 4000, m_projectPath);
                            else
                                QMessageBox::critical(this, tr("Save Project"), err);
                        }));
    file->addAction(act(none, tr("Save Project &As…"), {Qt::CTRL | Qt::SHIFT | Qt::Key_S}, tr("Save the project under a new name"), true, [this] {
        const QString f = QFileDialog::getSaveFileName(this, tr("Save Project As"), m_projectPath, tr("Tape-decode GUI projects (*.tdproj)"));
        QString err;
        if (f.isEmpty())
            return;
        if (saveProject(f, &err)) {
            m_projectPath = f;
            addRecent(f);
            updateWindowTitle();
        } else {
            QMessageBox::critical(this, tr("Save Project As"), err);
        }
    }));
    file->addAction(act(none, tr("&Close Capture"), {QKeySequence::Close}, tr("Close the RF capture"), true,
                        [this] { closeCapture(); }));
    file->addSeparator();
    QAction *exportAct = act(none, tr("&Quick Export…"), {Qt::CTRL | Qt::Key_E},
                             tr("Export the in/out range (or everything) with the current settings: choose the file, then it runs"), true,
                             [this] { runExport(); });
    QAction *queueExportAct = act(none, tr("&Export…"), {Qt::CTRL | Qt::SHIFT | Qt::Key_E},
                                  tr("The export window: options, ffmpeg command, several exports, the job queue"), true,
                                  [this] { showExport(false); });
    file->addActions({exportAct, queueExportAct});
    file->addSeparator();
    QAction *quit = file->addAction(tr("Quit"), qApp, &QApplication::closeAllWindows);
    quit->setShortcut(QKeySequence::Quit);
    quit->setMenuRole(QAction::QuitRole); // macOS: moves to the application menu

    // --- Edit ---
    // The displayed frame at full resolution (as laid out: picture and range options, no scaling).
    m_editMenu = menuBar()->addMenu(tr("&Edit"));
    QAction *copyFrameAct = act(none, tr("&Copy Frame"), {QKeySequence::Copy}, tr("Copy the displayed frame to the clipboard"), false,
                                [this] { copyFrame(); });
    QAction *saveFrameAct = act(none, tr("Save Frame as &PNG…"), {Qt::CTRL | Qt::SHIFT | Qt::Key_F},
                                tr("Save the displayed frame at full resolution as a PNG image"), false, [this] { saveFrameDialog(); });
    m_frameActions << copyFrameAct << saveFrameAct;
    m_editMenu->addActions({copyFrameAct, saveFrameAct});
    m_editMenu->addSeparator();
    m_editMenu->addAction(m_preferencesAction); // macOS: moves to the application menu (PreferencesRole)

    // --- Playback and navigation (keys as in DaVinci Resolve / VirtualDub where they exist) ---
    auto here = [this] { return m_frame ? m_frame->begin : m_timeline->playhead(); };
    // Space: Play, or Pause (the position stays where it is).
    m_playAction = act(icons::play(), tr("&Play"), {Qt::Key_Space}, tr("Play"), true, [this] { m_playback->toggle(); });
    // J-K-L style keys (in the shortcuts list, not in the menu: Space does both).
    act(none, tr("Play"), {Qt::Key_L}, tr("Play"), true, [this] {
        if (m_playback->state() == PlaybackController::State::Stopped)
            m_playback->play();
    });
    act(none, tr("Pause"), {Qt::Key_K}, tr("Pause"), true, [this] { m_playback->stop(); });
    QAction *home = act(icons::goToStart(), tr("Go to &Start"), {Qt::Key_Home, Qt::CTRL | Qt::Key_Left}, tr("Go to the start of the capture"),
                        true, [this] { seekTo(0); });
    QAction *end = act(icons::goToEnd(), tr("Go to &End"), {Qt::Key_End, Qt::CTRL | Qt::Key_Right}, tr("Go to the end of the capture"), true,
                       [this] { seekTo(m_timeline->length() ? m_timeline->length() - 1 : 0); });
    QAction *back = act(icons::stepBack(), tr("Pre&vious Frame"), {Qt::Key_Left}, tr("Previous frame"), true, [this] { m_engine->stepBack(); });
    QAction *fwd = act(icons::stepForward(), tr("&Next Frame"), {Qt::Key_Right}, tr("Next frame"), true, [this] { m_engine->stepForward(); });
    QAction *back50 = act(none, tr("Back 50 Frames"), {Qt::ALT | Qt::Key_Left}, tr("Back 50 frames (approximately)"), true,
                          [this] { seekFrames(-50); });
    QAction *fwd50 = act(none, tr("Forward 50 Frames"), {Qt::ALT | Qt::Key_Right}, tr("Forward 50 frames (approximately)"), true,
                         [this] { seekFrames(50); });
    QAction *back1s = act(none, tr("&Back 1 Second"), {Qt::SHIFT | Qt::Key_Left}, tr("Back 1 second"), true, [this, here] {
        const quint64 s = quint64(m_open.rfHz), p = here();
        seekTo(p > s ? p - s : 0);
    });
    QAction *fwd1s = act(none, tr("&Forward 1 Second"), {Qt::SHIFT | Qt::Key_Right}, tr("Forward 1 second"), true,
                         [this, here] { seekTo(std::min(here() + quint64(m_open.rfHz), m_timeline->length() ? m_timeline->length() - 1 : 0)); });
    QAction *goIn = act(none, tr("Go to &In Point"), {Qt::Key_BracketLeft, Qt::SHIFT | Qt::Key_I}, tr("Go to the in point (or the start)"), true,
                        [this] { seekTo(m_timeline->hasIn() ? m_timeline->inPoint() : 0); });
    QAction *goOut = act(none, tr("Go to &Out Point"), {Qt::Key_BracketRight, Qt::SHIFT | Qt::Key_O}, tr("Go to the out point (or the end)"),
                         true, [this] {
                             const quint64 last = m_timeline->length() ? m_timeline->length() - 1 : 0;
                             // The out point is the end of the last frame: show that frame.
                             const double spf = m_engine->videoParams().rfSamplesPerField;
                             seekTo(m_timeline->hasOut() ? (m_timeline->outPoint() > quint64(spf) ? m_timeline->outPoint() - quint64(spf) : 0) : last);
                         });
    QAction *goTo = act(none, tr("&Go to Time or Frame…"), {Qt::CTRL | Qt::Key_G}, tr("Go to a time (h:mm:ss.ms, seconds) or a frame (#123)"),
                        true, [this] { goToTimeDialog(); });
    m_loopAction = act(icons::loop(), tr("&Loop In/Out"), {Qt::CTRL | Qt::Key_L},
                       tr("Loop: Play jumps back to the in point (or the start) at the out point (or the end)"), true, [this](bool on) {
                           QSettings().setValue(QStringLiteral("playback/loop"), on);
                           m_playback->setLoop(on);
                       });
    m_loopAction->setCheckable(true);
    m_loopAction->setChecked(QSettings().value(QStringLiteral("playback/loop"), false).toBool());
    m_playback->setLoop(m_loopAction->isChecked());
    // Mute (no volume control: the system's volume is for that). Remembered.
    m_muteAction = act(icons::volume(), tr("&Mute"), {Qt::CTRL | Qt::SHIFT | Qt::Key_M}, tr("Mute"), true, [this](bool on) {
        QSettings().setValue(QStringLiteral("audio/muted"), on);
        m_audio->setUserMuted(on);
    });
    m_muteAction->setCheckable(true);
    connect(m_muteAction, &QAction::toggled, this, [this](bool on) {
        m_muteAction->setIcon(on ? icons::muted() : icons::volume());
        const QString k = m_muteAction->shortcut().toString(QKeySequence::NativeText);
        m_muteAction->setToolTip(on ? tr("Unmute (%1)").arg(k) : tr("Mute (%1)").arg(k));
    });
    m_muteAction->setChecked(QSettings().value(QStringLiteral("audio/muted"), false).toBool());
    m_audio->setUserMuted(m_muteAction->isChecked());

    // --- Marks ---
    QAction *setIn = act(icons::inPoint(), tr("Set &In Point"), {Qt::Key_I}, tr("Set the in point at the current frame"), true,
                         [this, here] { m_timeline->setInPoint(here()); });
    QAction *setOut = act(icons::outPoint(), tr("Set &Out Point"), {Qt::Key_O}, tr("Set the out point at the end of the current frame"), true,
                          [this] { m_timeline->setOutPoint(m_frame ? m_frame->end : m_timeline->playhead()); });
    QAction *clearIn = act(none, tr("&Clear In Point"), {Qt::ALT | Qt::Key_I}, tr("Clear the in point"), true, [this] { m_timeline->clearIn(); });
    QAction *clearOut = act(none, tr("C&lear Out Point"), {Qt::ALT | Qt::Key_O}, tr("Clear the out point"), true, [this] { m_timeline->clearOut(); });
    QAction *clearIo = act(icons::clearInOut(), tr("Clear In &and Out"), {Qt::ALT | Qt::Key_X}, tr("Clear the in and out points"), true,
                           [this] { m_timeline->clearInOut(); });
    // Markers are hidden for now (menus, buttons, context menu, chapters on export).
    // QAction *marker = act(icons::addMarker(), tr("Add Ma&rker"), {Qt::Key_M}, tr("Add a marker at the current frame (exported as a chapter)"),
    //                       true, [this, here] { m_timeline->addMarker(here()); });
    // QAction *removeMarker = act(icons::removeMarker(), tr("Remo&ve Nearest Marker"), {Qt::SHIFT | Qt::Key_M},
    //                             tr("Remove the marker nearest to the playhead"), true, [this, here] { m_timeline->removeMarkerNear(here()); });
    // QAction *prevMarker = act(icons::previousMarker(), tr("Previous &Marker"), {Qt::SHIFT | Qt::Key_Up}, tr("Go to the previous marker"), true,
    //                           [this, here] {
    //                               quint64 m;
    //                               if (m_timeline->previousMarker(here(), &m))
    //                                   seekTo(m);
    //                           });
    // QAction *nextMarker = act(icons::nextMarker(), tr("Next Mar&ker"), {Qt::SHIFT | Qt::Key_Down}, tr("Go to the next marker"), true,
    //                           [this, here] {
    //                               quint64 m;
    //                               if (m_timeline->nextMarker(here(), &m))
    //                                   seekTo(m);
    //                           });

    // The panels: no title bars (their content says what they are), shown and
    // hidden from View/Window and the buttons at the right end of the transport bar.
    auto panelToggle = [this](QDockWidget *dock, const QString &text, const QIcon &icon, int key) {
        dock->setTitleBarWidget(new QWidget(dock));
        // Closable only (no float/move): QDockWidget disables the toggle action without it.
        dock->setFeatures(QDockWidget::DockWidgetClosable);
        QAction *a = dock->toggleViewAction();
        a->setText(text);
        a->setIcon(icon);
        a->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | key));
        a->setToolTip(tr("%1 (%2)").arg(QString(text).remove(QLatin1Char('&')), a->shortcut().toString(QKeySequence::NativeText)));
        addAction(a);
        return a;
    };
    QAction *showSettings = panelToggle(m_settingsDock, tr("Show Decode &Settings"), icons::sidebarLeft(), Qt::Key_1);
    QAction *showScopes = panelToggle(m_scopesDock, tr("Show Sco&pes"), icons::sidebarRight(), Qt::Key_2);
    QAction *showTimeline = panelToggle(m_timelineDock, tr("Show &Timeline"), icons::panelBottom(), Qt::Key_3);

    // Transport bar: [transport][mute][timecode] | message ... errors, play state, buffer | panels.
    for (QAction *a : {home, back, m_playAction, fwd, end, m_loopAction, m_muteAction})
        m_transport->addAction(a);
    m_transport->addSeparator();
    m_timeAction = m_transport->addWidget(m_timeLabel);
    m_timeLabel->setToolTip(tr("Click to go to a time or frame (%1)").arg(goTo->shortcut().toString(QKeySequence::NativeText)));
    connect(m_timeLabel, &QToolButton::clicked, goTo, &QAction::trigger);
    // One box (widgets inside a toolbar cannot be hidden one by one): the
    // message expands, the rest sits on the right.
    auto *statusBox = new QWidget;
    statusBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *sb = new QHBoxLayout(statusBox);
    sb->setContentsMargins(10, 0, 6, 0);
    sb->setSpacing(10);
    sb->addWidget(m_messageLabel, 1);
    sb->addWidget(m_errorButton);
    sb->addWidget(m_playState);
    sb->addWidget(m_spinner); // right of the status text; its room kept while hidden

    m_transport->addWidget(statusBox);
    m_transport->addSeparator();
    // Quick Export (the same action as File > Quick Export: enabled state, shortcut, tooltip), then the panels.
    exportAct->setIcon(icons::exportOut());
    exportAct->setIconVisibleInMenu(false);   // icon in the toolbar only; File menu items have none
    m_transport->addAction(exportAct);
    m_transport->addSeparator();
    m_transport->addActions({showSettings, showTimeline, showScopes});
    for (QAction *a : m_transport->actions())
        if (QWidget *w = m_transport->widgetForAction(a); w && !a->isSeparator() && !a->text().isEmpty())
            w->setAccessibleName(QString(a->text()).remove(QLatin1Char('&')));

    // Under the timeline: [in][out][clear] in/out readout | marker buttons ... legend.
    for (QAction *a : {setIn, setOut, clearIo})
        m_timelineBar->addAction(a);
    m_inOutLabel = new QLabel;
    m_inOutLabel->setTextFormat(Qt::RichText);
    m_inOutLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_inOutLabel->setContentsMargins(6, 0, 6, 0);
    m_timelineBar->addWidget(m_inOutLabel);
    // m_timelineBar->addSeparator();
    // for (QAction *a : {prevMarker, marker, removeMarker, nextMarker})
    //     m_timelineBar->addAction(a);
    auto *spacer = new QWidget;
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    m_timelineBar->addWidget(spacer);
    auto *legendButton = new QToolButton;
    legendButton->setIcon(icons::legend());
    legendButton->setAutoRaise(true);
    legendButton->setToolTip(tr("What the timeline colours mean"));
    legendButton->setAccessibleName(tr("Timeline Legend"));
    legendButton->setPopupMode(QToolButton::InstantPopup);
    auto *legendMenu = new QMenu(legendButton);
    auto *legend = new QWidgetAction(legendMenu);
    legend->setDefaultWidget(Timeline::createLegend());
    legendMenu->addAction(legend);
    legendButton->setMenu(legendMenu);
    legendButton->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0; }"));
    m_timelineBar->addWidget(legendButton);
    for (QAction *a : m_timelineBar->actions())
        if (QWidget *w = m_timelineBar->widgetForAction(a); w && !a->isSeparator() && !a->text().isEmpty())
            w->setAccessibleName(QString(a->text()).remove(QLatin1Char('&')));
    updateInOut();
    m_timeline->setExtraContextActions({goIn, goOut, nullptr, exportAct, queueExportAct});
    connect(m_timeline, &Timeline::setInRequested, m_timeline, &Timeline::setInPoint);
    connect(m_timeline, &Timeline::setOutRequested, m_timeline, &Timeline::setOutPoint);
    // connect(m_timeline, &Timeline::addMarkerRequested, m_timeline, &Timeline::addMarker);

    QMenu *playback = menuBar()->addMenu(tr("&Playback"));
    playback->addAction(m_playAction);
    playback->addSeparator();
    playback->addActions({back, fwd, back50, fwd50, back1s, fwd1s});
    playback->addSeparator();
    playback->addActions({home, end, goIn, goOut, goTo});
    playback->addSeparator();
    playback->addAction(m_loopAction);

    QMenu *mark = menuBar()->addMenu(tr("&Mark"));
    mark->addActions({setIn, setOut, clearIn, clearOut, clearIo});
    // mark->addSeparator();
    // mark->addActions({marker, removeMarker, prevMarker, nextMarker});

    // --- Audio (the nouns of the Source panel's Audio Tracks rows) ---
    QMenu *audioMenu = menuBar()->addMenu(tr("&Audio"));
    audioMenu->addAction(act(none, tr("Add &Sidecar Audio…"), {}, tr("Add a same-clock sidecar audio file (WAV, FLAC, …)"), true,
                             [this] { addAudioTrackDialog(); }));
    audioMenu->addAction(act(none, tr("Add &HiFi RF Capture…"), {}, tr("Add a same-clock HiFi RF capture, decoded on the fly"), true,
                             [this] { addHiFiTrackDialog(); }));
    audioMenu->addAction(act(none, tr("Audio &Tracks…"), {}, tr("Audio tracks: offsets, titles, the monitored track"), true, [this] {
        AudioTracksDialog d(m_audio, this);
        d.exec();
        if (m_audio->monitorTrack() >= 0)
            m_offsetMs->setValue(m_audio->tracks()[m_audio->monitorTrack()].offsetSeconds * 1000);
        m_wave->update();
    }));
    audioMenu->addSeparator();
    audioMenu->addAction(m_muteAction);

    connect(m_playback, &PlaybackController::stateChanged, this, [this](PlaybackController::State st) {
        updatePlayAction();
        m_playFrameTimes.clear();
        m_playClock.restart();
        m_playText = st == PlaybackController::State::Playing ? tr("Playing") : QString();
        m_bufferingText = st == PlaybackController::State::Buffering ? tr("Buffering") : QString();
        updateComparison();
        m_playState->setToolTip(QString());
        updateTimeLabel(); // (refreshes the frame text and the status)
        updatePlayRate();
    });
    connect(m_playback, &PlaybackController::bufferingProgress, this, [this](double seconds, double target, int buffered, int needed) {
        m_bufferingText = tr("Buffering %1 of %2 s").arg(seconds, 0, 'f', 1).arg(target, 0, 'f', 0);
        m_playState->setToolTip(tr("Decoding ahead before playing: %1 of %2 frames (fewer than the full buffer when decoding is "
                                   "fast enough to fill the rest while playing)").arg(buffered).arg(needed));
        updatePlayRate();
    });
    connect(m_playback, &PlaybackController::underrun, this, [this] {
        showStatus(tr("Decoding fell behind real time: buffering"), 3000,
                   tr("Playback resumes by itself once enough frames are decoded ahead to play on without running dry"));
    });
    updatePlayAction();

    QMenu *view = menuBar()->addMenu(tr("&View"));
    m_showTooltips = QSettings().value(QStringLiteral("view/showTooltips"),false).toBool();
    auto *tips = view->addAction(tr("Show pop-up tooltips"));
    tips->setCheckable(true);
    tips->setChecked(m_showTooltips);
    connect(tips,&QAction::toggled,this,[this](bool on) {
        m_showTooltips=on;
        QSettings().setValue(QStringLiteral("view/showTooltips"),on);
        if (!on) QToolTip::hideText();
    });

    QMenu *presetMenu = menuBar()->addMenu(tr("P&reset"));
    m_presets->populateMenu(presetMenu);

    // View options are remembered (QSettings "view/<key>").
    auto group = [this, view](const QString &key, const QString &title, const QStringList &names, int current, auto apply) {
        QMenu *m = view->addMenu(title);
        auto *g = new QActionGroup(this);
        const QString skey = QStringLiteral("view/") + key;
        current = std::clamp(QSettings().value(skey, current).toInt(), 0, int(names.size()) - 1);
        for (int i = 0; i < names.size(); ++i) {
            QAction *a = m->addAction(names[i]);
            a->setCheckable(true);
            a->setChecked(i == current);
            g->addAction(a);
            connect(a, &QAction::triggered, this, [apply, i, skey] {
                QSettings().setValue(skey, i);
                apply(i);
            });
        }
        if (current != 0)
            apply(current);
        return g;
    };
    // The picture's fields, colour and area (what the picture shows, not what is exported).
    group(QStringLiteral("picture"), tr("&Fields"),
          {tr("Woven Frame"), tr("Split Fields"), tr("First Field Only"), tr("Second Field Only"), tr("First Field Stretched")}, 0,
          [this](int i) { m_view->setPicture(VideoView::Picture(i)); });
    m_sourceGroup = group(QStringLiteral("source"), tr("&Colour"), {tr("Decoded"), tr("Luma Only"), tr("Chroma Only")}, 0, [this](int i) {
        RenderSettings s = m_engine->renderSettings();
        s.source = RenderSettings::Source(i);
        m_engine->setRenderSettings(s);
        clearBeforeCache();
        updateComparison();
        watchPendingFrame();
    });
    m_sourceGroup->actions()[1]->setToolTip(tr("The luma plane only (composite formats: the composite signal)"));
    group(QStringLiteral("range"), tr("&Area"), {tr("Active Picture"), tr("Full Frame with Blanking")}, 0,
          [this](int i) { m_view->setRange(VideoView::Range(i)); });
    view->addSeparator();
    auto toggle = [this, view](const QString &key, const QString &title, bool on, auto apply) {
        QAction *a = view->addAction(title);
        a->setCheckable(true);
        const QString skey = QStringLiteral("view/") + key;
        on = QSettings().value(skey, on).toBool();
        a->setChecked(on);
        apply(on);
        connect(a, &QAction::toggled, this, [apply, skey](bool v) {
            QSettings().setValue(skey, v);
            apply(v);
        });
        return a;
    };
    toggle(QStringLiteral("aspect"), tr("Aspect &Ratio Correction"), true, [this](bool on) { m_view->setAspectCorrection(on); });
    toggle(QStringLiteral("dropouts"), tr("&Dropout Overlay"), true, [this](bool on) { m_view->setShowDropouts(on); });
    toggle(QStringLiteral("guides"), tr("Active Area &Guides"), false, [this](bool on) { m_view->setShowGuides(on); });
    toggle(QStringLiteral("qualityGraph"), tr("&Quality Graph on Timeline"), false, [this](bool on) { m_timeline->setShowQuality(on); });
    view->addSeparator();
    view->addAction(act(none, tr("&Zoom to Fit"), {Qt::CTRL | Qt::Key_0}, tr("Fit the picture to the window"), false,
                        [this] { m_view->setZoom(0); }));
    view->addAction(act(none, tr("Zoom &1:1"), {Qt::CTRL | Qt::Key_1}, tr("One picture pixel per screen pixel"), false,
                        [this] { m_view->setZoom(1); }));
    m_timeline->setCommandActions({setIn, setOut, clearIo /*, marker, removeMarker*/});
    view->addSeparator();
    view->addActions({showSettings, showScopes, showTimeline});
    view->addSeparator();
    // Picture-only full screen; the keys keep working (every menu action is also on the window, below).
    QList<QKeySequence> fullKeys{Qt::Key_F11};
#ifdef Q_OS_MACOS
    fullKeys << QKeySequence(Qt::CTRL | Qt::META | Qt::Key_F);
#endif
    m_fullScreenAction = act(none, tr("F&ull Screen"), fullKeys, tr("Show only the picture, full screen (Esc or F11 leaves)"), false,
                             [this](bool on) { setFullScreenMode(on); });
    m_fullScreenAction->setCheckable(true);
    view->addAction(m_fullScreenAction);
    m_exitFullScreenAction = act(none, tr("Leave Full Screen"), {Qt::Key_Escape}, tr("Leave full screen"), false,
                                 [this] { setFullScreenMode(false); });
    m_exitFullScreenAction->setEnabled(false); // only in full screen: Esc means other things elsewhere

    // --- Window ---
    QMenu *window = menuBar()->addMenu(tr("&Window"));
    QList<QKeySequence> minimizeKeys;
#ifdef Q_OS_MACOS
    minimizeKeys << QKeySequence(Qt::CTRL | Qt::Key_M);
    const QString zoomText = tr("&Zoom");
#else
    const QString zoomText = tr("Ma&ximize");
#endif
    window->addAction(act(none, tr("&Minimize"), minimizeKeys, tr("Minimize the window"), false, [this] { showMinimized(); }));
    window->addAction(act(none, zoomText, {}, tr("Switch between the maximized and the previous window size"), false, [this] {
        if (isFullScreen())
            return;
        if (isMaximized())
            showNormal();
        else
            showMaximized();
    }));
    window->addSeparator();
    window->addAction(act(none, tr("&Jobs…"), {Qt::CTRL | Qt::Key_J}, tr("The export job queue"), false, [this] { showJobs(); }));
    window->addSeparator();
    window->addActions({showSettings, showScopes, showTimeline});

    QMenu *help = menuBar()->addMenu(tr("&Help"));
    help->addAction(act(none, tr("&Keyboard Shortcuts"), {QKeySequence::HelpContents, Qt::CTRL | Qt::Key_Slash}, tr("List the keyboard shortcuts"),
                        false, [this] { showShortcuts(); }));
    help->addSeparator();
    help->addAction(tr("Check for &Updates…"), this, [this] { checkForUpdates(true); });
    help->addAction(tr("&About Jonas's Tape-decode GUI"), this, [this] {
        QMessageBox::about(this, tr("About Jonas's Tape-decode GUI"),
            tr("<h3>Jonas's Tape-decode GUI %1</h3>"
               "<p>Preview, align and export analog tape RF captures.</p>"
               "<p>Built on <a href='https://github.com/namazso/tape-decode-rs'>tape-decode-rs</a> (tdgui-core %2) and "
               "<a href='https://github.com/harrypm/tbc-tools'>tbc-tools</a>; export through ffmpeg.</p>"
               "<p>License: GPL-3.0-or-later. Source: "
               "<a href='https://github.com/JonasCz/tape-decode-rs-gui'>github.com/JonasCz/tape-decode-rs-gui</a></p>")
                .arg(QStringLiteral(TDGUI_VERSION), td::coreVersion()));
    })->setMenuRole(QAction::AboutRole);
    help->addAction(tr("About &Qt"), qApp, &QApplication::aboutQt)->setMenuRole(QAction::AboutQtRole);

    // Every menu action also on the window: its shortcut works while the menu
    // bar is hidden (full screen).
    std::function<void(QMenu *)> attach = [&](QMenu *menu) {
        for (QAction *a : menu->actions()) {
            if (a->menu())
                attach(a->menu());
            else if (!a->isSeparator())
                addAction(a);
        }
    };
    for (QAction *a : menuBar()->actions())
        if (a->menu())
            attach(a->menu());
}

namespace {
// The same capture reopened with another format or rate. Positions are RF
// sample numbers: places in the file for raw captures of the same sample
// size (a new rate keeps them), rescaled between raw sample sizes, dropped to
// and from FLAC. The field index (decode results) is dropped.
void adaptProjectToInput(Project *p, td::InputFormat fmt, double rfHz)
{
    td::InputFormat old = fmt;
    td::formatFromName(p->format, &old);
    if (old == fmt && p->rfHz == rfHz)
        return;
    p->fieldIndex.clear();
    if (old != fmt) {
        const int ob = captureguess::bytesPerSample(old), nb = captureguess::bytesPerSample(fmt);
        if (ob > 0 && nb > 0) {
            auto scale = [ob, nb](quint64 &v) { v = quint64(double(v) * ob / nb); };
            scale(p->in);
            scale(p->out);
            scale(p->playhead);
            for (quint64 &m : p->markers)
                scale(m);
        } else {
            p->hasIn = p->hasOut = false;
            p->markers.clear();
            p->playhead = 0;
        }
    }
    p->format = td::formatName(fmt);
    p->rfHz = rfHz;
}
} // namespace

void MainWindow::openFileDialog()
{
    QSettings s;
    const QString dir = m_open.path.isEmpty() ? s.value(QStringLiteral("open/dir"), QDir::homePath()).toString()
                                              : QFileInfo(m_open.path).absolutePath();
    const QString f = QFileDialog::getOpenFileName(this, tr("Open RF capture"), dir, captureguess::rfFileFilter(true));
    if (f.isEmpty())
        return;
    s.setValue(QStringLiteral("open/dir"), QFileInfo(f).absolutePath());
    openFile(f);
}

void MainWindow::openFile(const QString &path, const QString &sidecar, const QString &hifi)
{
    if (path.endsWith(QLatin1String(".tdproj"), Qt::CaseInsensitive)) {
        QString err;
        if (!openProject(path, &err))
            QMessageBox::critical(this, tr("Open project"), err);
        return;
    }
    // The format and rate from the name (a FLAC's own rate first), else the
    // last ones; shown in the Source panel, where they can be corrected.
    const captureguess::InputGuess g = captureguess::guessInput(path, m_sourcePanel->format(), m_sourcePanel->rfHz());
    m_sourcePanel->setInput(path, g.format, g.rfHz);
    const QString hint = captureguess::hintText(g, path);
    m_sourcePanel->setHint(hint);
    OpenRequest r;
    r.path = path;
    r.format = g.format;
    r.rfHz = g.rfHz;
    r.profile = m_open.profile;
    r.sidecar = sidecar.isEmpty() ? captureguess::guessSidecar(path) : sidecar;
    OpenRequest::HiFi h;
    h.path = hifi.isEmpty() ? captureguess::guessHiFi(path) : hifi;
    if (!h.path.isEmpty() && AudioTracksDialog::resolveHiFi(this, h.path, &h.params))
        r.hifi << h; // (no rate given: open without the HiFi track)
    QSettings().setValue(QStringLiteral("open/dir"), QFileInfo(path).absolutePath());
    QString error;
    if (!openCapture(r, &error)) {
        closeCapture();
        m_sourcePanel->setInput(path, g.format, g.rfHz); // (closeCapture cleared it) correct and retry from there
        m_sourcePanel->setHint(hint);
        reportError(error);
        m_view->setMessage(tr("%1\nCheck the input format, sample rate and tape profile in the Source panel.").arg(error),
                           tr("Show the source options"));
        return;
    }
    m_sourcePanel->setHint(hint);
    m_sourcePanel->rememberInput();
}

void MainWindow::applySourceInput()
{
    const td::InputFormat fmt = m_sourcePanel->format();
    const double hz = m_sourcePanel->rfHz();
    const QString path = m_sourcePanel->path();
    if (!m_engine->source()) {
        // Nothing open (or the last try failed): try this file with the new values.
        if (!path.isEmpty() && QFileInfo(path).isFile()) {
            OpenRequest r;
            r.path = path;
            r.format = fmt;
            r.rfHz = hz;
            r.profile = m_open.profile;
            r.sidecar = captureguess::guessSidecar(path);
            QString error;
            if (openCapture(r, &error)) {
                m_sourcePanel->rememberInput();
            } else {
                reportError(error);
                m_view->setMessage(tr("%1\nCheck the input format, sample rate and tape profile in the Source panel.").arg(error),
                                   tr("Show the source options"));
            }
        }
        return;
    }
    if (fmt == m_open.format && hz == m_open.rfHz)
        return;
    // Reopen the same capture with the new format or rate; the project state
    // (settings, tracks, in/out, markers, playhead) carries over.
    Project p = currentProject();
    const QString projectPath = m_projectPath;
    if (autoSaveEnabled() && !projectPath.isEmpty())
        saveProject(projectPath);
    OpenRequest r = m_open;
    r.format = fmt;
    r.rfHz = hz;
    r.optionsJson = "{}";
    r.sidecar.clear();
    r.hifi.clear();
    QString error;
    if (!openCapture(r, &error, false)) {
        reportError(error);
        m_sourcePanel->setInput(m_open.path, m_open.format, m_open.rfHz); // still open as it was
        return;
    }
    adaptProjectToInput(&p, fmt, hz);
    applyProjectState(p);
    m_projectPath = projectPath;
    if (autoSaveEnabled() && !m_projectPath.isEmpty())
        saveProject(m_projectPath);
    updateWindowTitle();
    updateInOut();
    m_sourcePanel->setHint(QString());
    m_sourcePanel->rememberInput();
    showStatus(tr("Reopened as %1, %2 MHz").arg(td::formatName(fmt)).arg(hz / 1e6, 0, 'g', 6), 5000);
}

void MainWindow::setSidecarTrack(const QString &path)
{
    if (!m_engine->source())
        return;
    const QVector<AudioTrack> tracks = m_audio->tracks();
    for (int i = 0; i < tracks.size(); ++i)
        if (!tracks[i].isHiFi()) {
            m_audio->removeTrack(i); // the field shows the first one: replace it
            break;
        }
    QString err;
    if (!path.isEmpty() && !addAudioTrack(path, &err))
        reportError(tr("Cannot open sidecar audio: %1").arg(err));
    updateAudioFields();
}

void MainWindow::setHiFiTrack(const QString &path)
{
    if (!m_engine->source())
        return;
    HiFiParams hp;
    if (!path.isEmpty() && !AudioTracksDialog::resolveHiFi(this, path, &hp)) {
        updateAudioFields();
        return;
    }
    const QVector<AudioTrack> tracks = m_audio->tracks();
    for (int i = 0; i < tracks.size(); ++i)
        if (tracks[i].isHiFi()) {
            m_audio->removeTrack(i);
            break;
        }
    QString err;
    if (!path.isEmpty() && !addHiFiTrack(path, hp, &err))
        reportError(tr("Cannot open HiFi RF %1: %2").arg(path, err));
    updateAudioFields();
}

void MainWindow::checkTracks()
{
    const td::SourcePtr &source = m_engine->source();
    if (!source || !(m_open.rfHz > 0))
        return;
    // Audio from the same capture covers the same time; more than this
    // apart is more than rounding at the ends.
    constexpr double kToleranceSeconds = 0.1;
    const double rfSeconds = double(source->lengthSamples()) / m_open.rfHz;
    for (const AudioTrack &t : m_audio->tracks()) {
        if (!t.source || m_trackWarned.contains(t.path))
            continue;
        const QString name = QFileInfo(t.path).fileName();
        QStringList problems;
        if (t.isHiFi() && t.hifi.format == td::InputFormat::Flac) {
            td::FlacInfo info;
            QString warnings;
            if (td::probeFlac(t.path, t.hifi.rfHz, &info, &warnings) == td::FlacCheck::Ok && !warnings.isEmpty())
                problems << warnings.split(QLatin1Char('\n'));
        }
        if (t.source->sampleRate() > 0) {
            const double seconds = double(t.source->frames()) / t.source->sampleRate();
            if (std::abs(seconds - rfSeconds) > kToleranceSeconds)
                problems << tr("it is %1 s long but the RF capture is %2 s (%3 s %4): it may not be from the same capture. "
                                   "This may lead to A/V sync issues, make sure your capture is sample-aligned and same length")
                                .arg(seconds, 0, 'f', 3)
                                .arg(rfSeconds, 0, 'f', 3)
                                .arg(std::abs(seconds - rfSeconds), 0, 'f', 3)
                                .arg(seconds > rfSeconds ? tr("longer") : tr("shorter"));
        }
        if (problems.isEmpty())
            continue;
        m_trackWarned.insert(t.path);
        reportError(tr("%1: %2").arg(name, problems.join(QStringLiteral("; "))));
    }
}

void MainWindow::updateAudioFields()
{
    checkTracks();
    // The Source panel's audio fields show the first track of each kind.
    QString sidecar, hifi;
    for (const AudioTrack &t : m_audio->tracks()) {
        if (t.isHiFi() && hifi.isEmpty())
            hifi = t.path;
        else if (!t.isHiFi() && sidecar.isEmpty())
            sidecar = t.path;
    }
    m_sourcePanel->setSidecarPath(sidecar);
    m_sourcePanel->setHiFiPath(hifi);
    const int mt = m_audio->monitorTrack();
    QSignalBlocker b(m_offsetMs);
    m_offsetMs->setValue(mt >= 0 ? m_audio->tracks()[mt].offsetSeconds * 1000 : 0);
}

void MainWindow::selectProfile(const QString &key)
{
    // A built-in profile or an existing profile file.
    if (key.isEmpty() || (!td::profileNames().contains(key) && !QFileInfo(key).isFile())) {
        m_sourcePanel->setTapeProfile(m_open.profile);
        if (!key.isEmpty())
            reportError(tr("No such tape profile: %1").arg(key));
        return;
    }
    m_open.profile = key;
    resetComparison();
    QSettings().setValue(QStringLiteral("profile/tape"), key);
    m_sourcePanel->setTapeProfile(key);
    m_presets->setTapeProfile(key);
    updateProfileDefaults();
    updateWindowTitle();
    updateSourceState(); // the settings panel's command line names the profile
    rebuildSpec();
    m_respecTimer.stop(); // already applied
}

void MainWindow::showPreferences()
{
    if (auto *open = findChild<PreferencesDialog *>()) {
        open->raise();
        open->activateWindow();
        return;
    }
    auto *d = new PreferencesDialog(m_settings, this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->open();
}

void MainWindow::updateProfileDefaults()
{
    const QString profile = m_open.profile==QLatin1String("PAL_VHS_LP")
        && m_settings->flag(QStringLiteral("phase_quiet_profile"))
        ? QStringLiteral("PAL_VHS_LP_phase_quiet_fir") : m_open.profile;
    m_settings->setProfileDefaults(QJsonDocument::fromJson(td::profileDefaultsJson(profile)).object());
}

void MainWindow::updateExportChoices()
{
    // Hardware encoders: only those the export profile has, on this platform.
#if defined(Q_OS_MACOS)
    const QStringList platform{QStringLiteral("videotoolbox")};
#elif defined(Q_OS_WIN)
    const QStringList platform{QStringLiteral("nvenc"), QStringLiteral("quicksync"), QStringLiteral("amf")};
#else
    const QStringList platform{QStringLiteral("vaapi"), QStringLiteral("nvenc"), QStringLiteral("quicksync")};
#endif
    const QString profile = m_settings->value(QStringLiteral("export_profile")).toString();
    QStringList allowed{QStringLiteral("none")};
    for (const QString &hw : ffmpegargs::hardwareEncoders(exportProfilesJson(), profile))
        if (platform.contains(hw))
            allowed << hw;
    m_settings->setAllowedChoices(QStringLiteral("export_hwaccel"), allowed);
    m_settings->setExternalDisabled(QStringLiteral("export_hwaccel"),
                                    allowed.size() > 1 ? QString() : tr("The %1 profile has no hardware encoder on this platform").arg(profile));
    if (!allowed.contains(m_settings->value(QStringLiteral("export_hwaccel")).toString()))
        m_settings->setValue(QStringLiteral("export_hwaccel"), QStringLiteral("none"));
    // Chapters come from markers (hidden for now).
    // m_settings->setExternalDisabled(QStringLiteral("export_chapters"),
    //     m_timeline->markers().isEmpty()
    //         ? tr("No markers on the timeline: add them with M, the marker button under the timeline or its right-click menu")
    //         : QString(),
    //     false);
}

void MainWindow::rememberSettings()
{
    QSettings s;
    s.setValue(QStringLiteral("settings/last"), QJsonDocument(m_settings->presetValues()).toJson(QJsonDocument::Compact));
    s.setValue(QStringLiteral("preferences/machine"), QJsonDocument(m_settings->machineValues()).toJson(QJsonDocument::Compact));
}

void MainWindow::addAudioTrackDialog()
{
    QSettings s;
    const QString dir = s.value(QStringLiteral("audio/dir"), QFileInfo(m_open.path).absolutePath()).toString();
    const QString f = QFileDialog::getOpenFileName(this, tr("Sidecar audio"), dir,
                                                   tr("Audio (*.wav *.flac *.w64 *.aiff *.rf64);;All files (*)"));
    if (f.isEmpty())
        return;
    s.setValue(QStringLiteral("audio/dir"), QFileInfo(f).absolutePath());
    QString err;
    if (!addAudioTrack(f, &err))
        QMessageBox::warning(this, tr("Add audio track"), err);
}

void MainWindow::addHiFiTrackDialog()
{
    HiFiParams hp;
    const QString f = AudioTracksDialog::chooseHiFi(this, QFileInfo(m_open.path).absolutePath(), &hp);
    QString err;
    if (!f.isEmpty() && !addHiFiTrack(f, hp, &err))
        QMessageBox::warning(this, tr("Add HiFi RF track"), err);
}

void MainWindow::addRecent(const QString &path)
{
    QSettings s;
    QStringList list = s.value(QStringLiteral("recent/files")).toStringList();
    const QString abs = QFileInfo(path).absoluteFilePath();
    list.removeAll(abs);
    list.prepend(abs);
    while (list.size() > 12)
        list.removeLast();
    s.setValue(QStringLiteral("recent/files"), list);
}

QStringList MainWindow::recentFiles() const
{
    // Files that no longer exist are dropped from the stored list too.
    QSettings s;
    const QStringList stored = s.value(QStringLiteral("recent/files")).toStringList();
    QStringList out;
    for (const QString &f : stored)
        if (QFileInfo::exists(f))
            out << f;
    if (out.size() != stored.size()) {
        if (out.isEmpty())
            s.remove(QStringLiteral("recent/files"));
        else
            s.setValue(QStringLiteral("recent/files"), out);
    }
    return out;
}

void MainWindow::openRecent(const QString &f)
{
    const QString project = f.endsWith(QLatin1String(".tdproj"), Qt::CaseInsensitive) ? f : Project::autoSavePath(f);
    if (QFileInfo::exists(project)) {
        QString err;
        if (!openProject(project, &err))
            QMessageBox::critical(this, tr("Open Recent"), err);
    } else {
        openFile(f);
    }
}

void MainWindow::fillRecentMenu()
{
    m_recentMenu->clear();
    int n = 0;
    for (const QString &f : recentFiles()) {
        const QString text = QStringLiteral("&%1  %2").arg(++n % 10).arg(QFileInfo(f).fileName());
        QAction *a = m_recentMenu->addAction(text, this, [this, f] { openRecent(f); });
        a->setToolTip(f);
        a->setStatusTip(f);
    }
    if (n == 0)
        m_recentMenu->addAction(tr("No Recent Files"))->setEnabled(false);
    m_recentMenu->addSeparator();
    m_recentMenu->addAction(tr("Clear Menu"), this, [this] {
        QSettings().remove(QStringLiteral("recent/files"));
        if (!m_engine->source())
            m_view->setRecentFiles({});
    });
}

void MainWindow::closeCapture()
{
    if (!m_engine->source())
        return;
    if (autoSaveEnabled() && !m_projectPath.isEmpty())
        saveProject(m_projectPath);
    m_playback->stop();
    resetComparison();
    m_engine->setInput(nullptr, nullptr);
    m_audio->clearTracks();
    m_frame.reset();
    m_image = QImage();
    m_view->clearFrame();
    m_view->setMessage(QString());
    updateComparisonControls();
    m_timeline->setLength(0, m_open.rfHz);
    m_timeline->setFrameSpan(0, 0);
    m_projectPath.clear();
    const QString profile = m_open.profile;
    m_open = OpenRequest();
    m_open.profile = profile;
    m_bufferText.clear();
    m_sourcePanel->setInput(QString(), m_sourcePanel->format(), m_sourcePanel->rfHz());
    m_sourcePanel->setHint(QString());
    updateWindowTitle();
    updateTimeLabel();
    m_wave->update();
    updateSourceState();
    updateInOut();
    updateScopes();
}

void MainWindow::updateSourceState()
{
    const bool open = m_engine->source() != nullptr;
    refreshFirControls();
    for (QAction *a : std::as_const(m_sourceActions))
        a->setEnabled(open);
    for (QWidget *w : std::as_const(m_sourceWidgets))
        w->setEnabled(open);
    // Nothing to show without a capture: no timecode, no frame line; the
    // picture offers to open one (and the recent files).
    if (m_timeAction)
        m_timeAction->setVisible(open);
    m_view->setEmptyState(!open);
    if (!open)
        m_view->setRecentFiles(recentFiles().mid(0, 8));
    for (QAction *a : std::as_const(m_frameActions))
        a->setEnabled(open && !m_image.isNull());
    // Empty state: no in/out/marker row until there is something to mark.
    m_timelineBar->setVisible(open);
    // The A/V offset nudges the monitored audio track: only with one.
    const bool audio = open && m_audio->monitorTrack() >= 0;
    m_offsetMs->setEnabled(audio);
    m_offsetLabel->setEnabled(audio);
    const QString offsetTip = audio ? tr("Manual audio nudge: positive = audio starts later in the sidecar file")
                                    : tr("No audio track: add one with the Sidecar or HiFi RF field above, Audio ▸ Add Sidecar Audio or by clicking the audio strip");
    m_offsetMs->setToolTip(offsetTip);
    m_offsetLabel->setToolTip(offsetTip);
    m_sourcePanel->setCaptureOpen(open);
    m_wave->setHasVideo(open);
    if (m_settingsPanel) {
        m_settingsPanel->setHasCapture(open);
        m_settingsPanel->setCommandContext(m_open.profile, open ? td::formatName(m_open.format) : QString(), open ? m_open.rfHz / 1e6 : 0,
                                           open ? m_open.path : QString());
    }
}

QString MainWindow::profileDisplayName() const
{
    // "PAL VHS (LP)", with the preset when one is selected.
    const QString tape = profiles::tapeDisplayName(m_open.profile);
    if (m_presets && !m_presets->currentName().isEmpty())
        return QStringLiteral("%1 · %2").arg(tape, m_presets->displayName());
    return tape;
}

void MainWindow::updateWindowTitle()
{
    // Qt adds the application display name ("Jonas's Tape Decode") itself on Linux and
    // Windows ("name — profile — Jonas's Tape Decode"); macOS shows it in the menu bar,
    // so its title is the document alone. "[*]": setWindowModified() marks
    // unsaved changes (projects are saved automatically, so none so far).
    if (!m_engine->source()) {
        setWindowFilePath(QString());
        setWindowTitle(QGuiApplication::applicationDisplayName());
        return;
    }
    // A project saved under its own name shows that name; the auto-saved
    // project beside the capture shows the capture.
    const bool namedProject = !m_projectPath.isEmpty() && QFileInfo(m_projectPath) != QFileInfo(Project::autoSavePath(m_open.path));
    const QString path = namedProject ? m_projectPath : m_open.path;
    const QString name = namedProject ? QFileInfo(m_projectPath).completeBaseName() : QFileInfo(m_open.path).fileName();
    setWindowFilePath(path); // macOS: the proxy icon
    setWindowTitle(QStringLiteral("%1 — %2[*]").arg(name, profileDisplayName()));
}

void MainWindow::showStatus(const QString &text, int ms, const QString &tip)
{
    m_messageLabel->setText(text);
    m_messageLabel->setToolTip(tip.isEmpty() || tip == text ? text : QStringLiteral("%1\n%2").arg(text, tip));
    m_messageTimer.start(std::max(ms, 1000));
}

void MainWindow::reportError(const QString &message)
{
    const QString stamped = QStringLiteral("%1  %2").arg(QTime::currentTime().toString(QStringLiteral("HH:mm:ss")), message);
    m_errors.prepend(stamped);
    while (m_errors.size() > 20)
        m_errors.removeLast();
    showStatus(message, 10000);
    m_errorButton->setToolTip(tr("Last error (%1 in all): %2\nClick for details").arg(m_errors.size()).arg(stamped));
    m_errorButton->show();
}

void MainWindow::showErrors()
{
    if (m_errors.isEmpty())
        return;
    QMessageBox box(QMessageBox::Warning, tr("Recent errors"), m_errors.first(), QMessageBox::Close, this);
    if (m_errors.size() > 1) {
        box.setInformativeText(tr("%n earlier error(s) under Show Details.", nullptr, int(m_errors.size() - 1)));
        box.setDetailedText(m_errors.mid(1).join(QLatin1Char('\n')));
    }
    QPushButton *clear = box.addButton(tr("Clear"), QMessageBox::DestructiveRole);
    box.setDefaultButton(QMessageBox::Close);
    box.exec();
    if (box.clickedButton() == clear) {
        m_errors.clear();
        m_errorButton->hide();
    }
}

void MainWindow::updateInOut()
{
    if (!m_inOutLabel)
        return;
    const bool hasIn = m_timeline->hasIn(), hasOut = m_timeline->hasOut();
    const quint64 len = m_timeline->length();
    const quint64 in = hasIn ? m_timeline->inPoint() : 0;
    const quint64 out = hasOut ? m_timeline->outPoint() : len;
    m_playback->setLoopRange(in, hasOut ? out : 0);
    // Captions in the placeholder colour, values in fixed-pitch digits.
    const QString dim = palette().color(QPalette::PlaceholderText).name();
    const QString mono = QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    auto caption = [&dim](const QString &t) { return QStringLiteral("<span style='color:%1'>%2</span>").arg(dim, t.toHtmlEscaped()); };
    auto value = [&mono](const QString &t) { return QStringLiteral("<span style='font-family:\"%1\"'>%2</span>").arg(mono, t.toHtmlEscaped()); };
    if (!hasIn && !hasOut) {
        m_inOutLabel->setText(caption(tr("No in or out point (I, O)")));
        m_inOutLabel->setToolTip(tr("Set the in point with I and the out point with O: export and loop use that range"));
        return;
    }
    m_inOutLabel->setToolTip(QString());
    const double rf = m_open.rfHz > 0 ? m_open.rfHz : 40e6;
    const quint64 dur = out > in ? out - in : 0;
    const qint64 ms = qint64(std::floor(double(dur) / rf * 1000.0 + 1e-6));
    const QString d = ms >= 3600000
        ? QStringLiteral("%1:%2:%3.%4").arg(ms / 3600000).arg((ms / 60000) % 60, 2, 10, QLatin1Char('0'))
              .arg((ms / 1000) % 60, 2, 10, QLatin1Char('0')).arg(ms % 1000, 3, 10, QLatin1Char('0'))
        : QStringLiteral("%1:%2.%3").arg(ms / 60000, 2, 10, QLatin1Char('0')).arg((ms / 1000) % 60, 2, 10, QLatin1Char('0'))
              .arg(ms % 1000, 3, 10, QLatin1Char('0'));
    const QString gap = QStringLiteral("&nbsp;&nbsp;&nbsp;");
    QString text = caption(tr("In")) + QStringLiteral("&nbsp;") + (hasIn ? value(Timeline::formatTime(in, rf)) : tr("Start")) + gap
        + caption(tr("Out")) + QStringLiteral("&nbsp;") + (hasOut ? value(Timeline::formatTime(out, rf)) : tr("End")) + gap
        + caption(tr("Duration")) + QStringLiteral("&nbsp;") + value(d);
    const VideoParams vp = m_engine->videoParams();
    if (vp.fieldRate > 0)
        text += QStringLiteral("&nbsp;") + caption(tr("(%1 frames)").arg(QLocale().toString(qRound64(double(dur) / rf * vp.fieldRate / 2))));
    m_inOutLabel->setText(text);
}

void MainWindow::setFullScreenMode(bool on)
{
    if (on == isFullScreen()) {
        QSignalBlocker b(m_fullScreenAction);
        m_fullScreenAction->setChecked(on);
        return;
    }
    // Only the main window's own bars and docks (not the toolbar inside the timeline dock).
    QList<QWidget *> bars;
    for (QToolBar *t : findChildren<QToolBar *>(QString(), Qt::FindDirectChildrenOnly))
        bars << t;
    for (QDockWidget *d : findChildren<QDockWidget *>(QString(), Qt::FindDirectChildrenOnly))
        bars << d;
    if (on) {
        m_preFullScreenState = saveState();
        m_preFullScreenRect = geometry();
        m_preFullScreenMaximized = isMaximized();
        for (QWidget *w : bars)
            w->hide();
        menuBar()->hide();
        showFullScreen();
    } else {
        m_exitFullScreenAction->setEnabled(false); // (changeEvent: this is not a window-manager exit)
        menuBar()->show();
        if (m_preFullScreenMaximized) {
            showMaximized();
        } else {
            showNormal();
            setGeometry(m_preFullScreenRect);
        }
        restoreState(m_preFullScreenState); // docks and toolbars exactly as they were
    }
    QSignalBlocker b(m_fullScreenAction);
    m_fullScreenAction->setChecked(on);
    m_exitFullScreenAction->setEnabled(on);
}

void MainWindow::changeEvent(QEvent *event)
{
    QMainWindow::changeEvent(event);
    // Left full screen some other way (window manager): bring the bars back.
    if (event->type() == QEvent::WindowStateChange && !isFullScreen() && m_exitFullScreenAction
        && m_exitFullScreenAction->isEnabled()) {
        m_exitFullScreenAction->setEnabled(false);
        menuBar()->show();
        restoreState(m_preFullScreenState);
        QSignalBlocker b(m_fullScreenAction);
        m_fullScreenAction->setChecked(false);
    }
}

void MainWindow::copyFrame()
{
    const QImage img = m_view->composedImage();
    if (img.isNull())
        return;
    QGuiApplication::clipboard()->setImage(img);
    showStatus(tr("Copied the frame (%1×%2)").arg(img.width()).arg(img.height()), 3000);
}

void MainWindow::saveFrameDialog()
{
    const QImage img = m_view->composedImage();
    if (img.isNull() || !m_frame)
        return;
    QSettings s;
    const QFileInfo capture(m_open.path);
    QString dir = s.value(QStringLiteral("frame/dir")).toString();
    if (dir.isEmpty() || !QFileInfo(dir).isDir())
        dir = capture.absolutePath();
    // <capture>_<hh-mm-ss.mmm>.png (no colons: not allowed in Windows file names)
    const QString name = QStringLiteral("%1_%2.png")
                             .arg(capture.completeBaseName(), Timeline::formatTime(m_frame->begin, m_open.rfHz).replace(QLatin1Char(':'), QLatin1Char('-')));
    QString f = QFileDialog::getSaveFileName(this, tr("Save frame as PNG"), QDir(dir).filePath(name), tr("PNG images (*.png)"));
    if (f.isEmpty())
        return;
    if (QFileInfo(f).suffix().isEmpty())
        f += QStringLiteral(".png");
    s.setValue(QStringLiteral("frame/dir"), QFileInfo(f).absolutePath());
    if (!img.save(f, "PNG")) {
        QMessageBox::warning(this, tr("Save frame"), tr("Cannot write %1").arg(f));
        return;
    }
    showStatus(tr("Saved the frame to %1").arg(QFileInfo(f).fileName()), 5000, f);
}

void MainWindow::seekFrames(int frames)
{
    const double spf = m_engine->videoParams().rfSamplesPerField;
    if (spf <= 0)
        return;
    const double here = double(m_frame ? m_frame->begin : m_timeline->playhead());
    const double last = m_timeline->length() ? double(m_timeline->length() - 1) : 0;
    seekTo(quint64(std::clamp(here + frames * 2 * spf, 0.0, last)));
}

void MainWindow::goToTimeDialog()
{
    const double spf = m_engine->videoParams().rfSamplesPerField;
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("Go to"),
        tr("Time (h:mm:ss.ms, m:ss or seconds) or frame number (#1234):"), QLineEdit::Normal,
        Timeline::formatTime(m_frame ? m_frame->begin : m_timeline->playhead(), m_open.rfHz), &ok).trimmed();
    if (!ok || text.isEmpty())
        return;
    double target = -1;
    if (text.startsWith(QLatin1Char('#')) || text.startsWith(QLatin1Char('f'), Qt::CaseInsensitive)) {
        bool n = false;
        const double frame = text.mid(1).trimmed().toDouble(&n);
        if (n && spf > 0)
            target = frame * 2 * spf;
    } else {
        double secs = 0;
        bool good = true;
        for (const QString &part : text.split(QLatin1Char(':'))) {
            bool n = false;
            const double v = part.toDouble(&n);
            good &= n;
            secs = secs * 60 + v;
        }
        if (good)
            target = secs * m_open.rfHz;
    }
    if (target < 0) {
        QMessageBox::warning(this, tr("Go to"), tr("Cannot read “%1” as a time or frame number.").arg(text));
        return;
    }
    const double last = m_timeline->length() ? double(m_timeline->length() - 1) : 0;
    seekTo(quint64(std::min(target, last)));
}

void MainWindow::checkForUpdatesAtStart()
{
    if (!m_settings->value(QStringLiteral("check_for_updates")).toBool())
        return;
    const qint64 last = QSettings().value(QStringLiteral("update/lastCheck"), 0).toLongLong();
    if (update::intervalElapsed(last, QDateTime::currentSecsSinceEpoch()))
        checkForUpdates(false);
}

void MainWindow::checkForUpdates(bool interactive)
{
    auto *checker = new UpdateChecker(this);
    connect(checker, &UpdateChecker::finished, this, [this, checker, interactive](bool ok, const update::Info &info) {
        checker->deleteLater();
        if (ok)
            QSettings().setValue(QStringLiteral("update/lastCheck"), QDateTime::currentSecsSinceEpoch());
        if (!ok) {
            if (interactive)
                QMessageBox::warning(this, tr("Check for Updates"), tr("Could not check for updates. Check your internet connection."));
            return;
        }
        if (info.available || interactive)
            showUpdate(info, interactive);
    });
    checker->start();
}

void MainWindow::showUpdate(const update::Info &info, bool interactive)
{
    if (!info.available) {
        QMessageBox::information(this, tr("Check for Updates"),
                                 tr("You have the latest version (%1).").arg(QStringLiteral(TDGUI_VERSION)));
        return;
    }
    QMessageBox box(QMessageBox::Information, tr("Update available"),
                    tr("<b>Version %1 is available</b> (you have %2).").arg(info.latest.toHtmlEscaped(), QStringLiteral(TDGUI_VERSION)),
                    QMessageBox::NoButton, this);
    if (!info.notes.isEmpty())
        box.setInformativeText(info.notes);
    QPushButton *download = box.addButton(tr("Download"), QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(download);
    QCheckBox *never = nullptr;
    if (!interactive) {
        never = new QCheckBox(tr("Don't ask again"));
        box.setCheckBox(never);
    }
    box.exec();
    if (never && never->isChecked()) {
        m_settings->setValue(QStringLiteral("check_for_updates"), false);
        rememberSettings();
    }
    if (box.clickedButton() == download)
        QDesktopServices::openUrl(QUrl(info.downloadUrl));
}

void MainWindow::showShortcuts()
{
    // Generated from the menus' actions (so it stays in sync), plus the mouse.
    QDialog d(this);
    d.setWindowTitle(tr("Keyboard Shortcuts"));
    d.setSizeGripEnabled(true);
    auto *l = new QVBoxLayout(&d);
    auto *filter = new QLineEdit;
    filter->setPlaceholderText(tr("Filter by command or key…"));
    filter->setClearButtonEnabled(true);
    l->addWidget(filter);
    auto *tree = new QTreeWidget;
    tree->setColumnCount(2);
    tree->setHeaderLabels({tr("Command"), tr("Key or mouse")});
    tree->setRootIsDecorated(false);
    tree->setUniformRowHeights(true);
    tree->setSelectionMode(QAbstractItemView::NoSelection);
    tree->setFocusPolicy(Qt::NoFocus);
    auto section = [tree](const QString &title) {
        auto *item = new QTreeWidgetItem(tree, {title});
        QFont f = item->font(0);
        f.setBold(true);
        item->setFont(0, f);
        item->setFirstColumnSpanned(true);
        item->setFlags(Qt::ItemIsEnabled);
        return item;
    };
    // Rows without an icon get a blank one, so the command names line up.
    QPixmap blankPm(16, 16);
    blankPm.fill(Qt::transparent);
    const QIcon blank(blankPm);
    tree->setIconSize(QSize(16, 16));
    auto row = [tree, blank](QTreeWidgetItem *parent, const QIcon &icon, const QString &what, const QString &keys) {
        auto *item = new QTreeWidgetItem(parent, {what, keys});
        item->setIcon(0, icon.isNull() ? blank : icon);
        QFont f = item->font(1);
        f.setBold(true);
        item->setFont(1, f);
        return item;
    };
    QSet<QAction *> listed; // an action in two menus (e.g. the panel toggles) is listed once
    std::function<void(QMenu *, const QString &)> walk = [&](QMenu *menu, const QString &title) {
        QTreeWidgetItem *sec = nullptr;
        for (QAction *a : menu->actions()) {
            if (listed.contains(a))
                continue;
            listed.insert(a);
            if (a->menu()) {
                walk(a->menu(), title + QStringLiteral(" ▸ ") + a->text().remove(QLatin1Char('&')));
                continue;
            }
            const QList<QKeySequence> keys = a->shortcuts();
            if (keys.isEmpty())
                continue;
            QStringList k;
            for (const QKeySequence &ks : keys)
                k << ks.toString(QKeySequence::NativeText);
            if (!sec)
                sec = section(title);
            row(sec, a->icon(), a->text().remove(QLatin1Char('&')).remove(QStringLiteral("…")), k.join(QStringLiteral(", ")));
        }
    };
    for (QAction *a : menuBar()->actions())
        if (a->menu())
            walk(a->menu(), a->text().remove(QLatin1Char('&')));
    {
        QTreeWidgetItem *jkl = section(tr("Playback: J-K-L keys"));
        row(jkl, icons::play(), tr("Play"), QKeySequence(Qt::Key_L).toString(QKeySequence::NativeText));
        row(jkl, icons::pause(), tr("Pause"), QKeySequence(Qt::Key_K).toString(QKeySequence::NativeText));
    }
    if (m_exitFullScreenAction)
        row(section(tr("Full Screen")), QIcon(), m_exitFullScreenAction->text(),
            m_exitFullScreenAction->shortcut().toString(QKeySequence::NativeText) + QStringLiteral(", ")
                + m_fullScreenAction->shortcut().toString(QKeySequence::NativeText));
    const QString ctrl = QKeySequence(Qt::CTRL).toString(QKeySequence::NativeText);
    QTreeWidgetItem *tl = section(tr("Mouse: timeline"));
    row(tl, QIcon(), tr("Seek (scrub while dragging)"), tr("Click or drag"));
    row(tl, QIcon(), tr("Move the in or out point"), tr("Drag its handle in the ruler"));
    row(tl, QIcon(), tr("In/out, markers, export here"), tr("Right-click"));
    row(tl, QIcon(), tr("Time, coverage and quality of the nearest field"), tr("Hover"));
    row(tl, QIcon(), tr("Seek in the audio strip"), tr("Click the audio strip"));
    QTreeWidgetItem *pic = section(tr("Mouse: picture"));
    row(pic, QIcon(), tr("Zoom the picture"), tr("%1wheel").arg(ctrl));
    row(pic, QIcon(), tr("Show a line in the Line scope"), tr("Click or drag on the picture"));
    row(pic, QIcon(), tr("Open a capture (none open)"), tr("Click the picture"));
    row(pic, QIcon(), tr("Open a capture or project, add audio tracks"), tr("Drop files on the window"));
    row(pic, QIcon(), tr("Go to a time or frame"), tr("Click the timecode"));
    QTreeWidgetItem *notes = section(tr("Not supported"));
    row(notes, QIcon(), tr("J (play backwards): K pauses, L plays forward"), QStringLiteral("—"));
    tree->expandAll();
    tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree->header()->setStretchLastSection(false);
    l->addWidget(tree, 1);
    connect(filter, &QLineEdit::textChanged, tree, [tree](const QString &text) {
        for (int i = 0; i < tree->topLevelItemCount(); ++i) {
            QTreeWidgetItem *sec = tree->topLevelItem(i);
            const bool secMatch = sec->text(0).contains(text, Qt::CaseInsensitive);
            int shown = 0;
            for (int j = 0; j < sec->childCount(); ++j) {
                QTreeWidgetItem *it = sec->child(j);
                const bool match = text.isEmpty() || secMatch || it->text(0).contains(text, Qt::CaseInsensitive)
                    || it->text(1).contains(text, Qt::CaseInsensitive);
                it->setHidden(!match);
                shown += match;
            }
            sec->setHidden(shown == 0);
        }
    });
    auto *bb = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    l->addWidget(bb);
    d.resize(640, 760);
    filter->setFocus();
    d.exec();
}

void MainWindow::setExporting(bool running)
{
    // Give the export the CPU: pause background decoding of the preview.
    if (running)
        m_playback->stop();
    m_engine->setPaused(running);
    showStatus(running ? tr("Exporting — preview decoding paused") : tr("Export finished"), 5000);
}

void MainWindow::runExport()
{
    showExport(true);
}

void MainWindow::updatePlayAction()
{
    const bool playing = m_playback->state() != PlaybackController::State::Stopped;
    const QString key = m_playAction->shortcut().toString(QKeySequence::NativeText);
    m_playAction->setIcon(playing ? icons::pause() : icons::play());
    m_playAction->setText(playing ? tr("&Pause") : tr("&Play"));
    m_playAction->setToolTip(playing ? tr("Pause (%1)").arg(key) : tr("Play (%1)").arg(key));
}

// The one status text (m_playState): buffering, playing or the shown frame.
void MainWindow::updatePlayRate()
{
    QString text;
    const auto st = m_playback->state();
    if (st == PlaybackController::State::Buffering) {
        text = m_bufferingText;
    } else if (st == PlaybackController::State::Playing) {
        text = m_playText;
        if (m_playFrameTimes.size() >= 3) {
            const double secs = (m_playFrameTimes.last() - m_playFrameTimes.first()) / 1000.0;
            const double fps = secs > 0 ? (m_playFrameTimes.size() - 1) / secs : 0;
            // Capped at the format's frame rate (PlaybackController::tick()).
            text = tr("%1 · %2 fps").arg(m_playText).arg(std::min(fps, m_playback->frameRate()), 0, 'f', 1);
        }
        if (!m_bufferText.isEmpty()) {
            text += QStringLiteral(" · ") + m_bufferText;
            m_playState->setToolTip(tr("Play rate · frames decoded ahead of the shown one · the preview's decode speed"));
        }
    }
    // Paused: the shown frame's number, sync confidence and bPSNR; while a
    // seek or the shown frame with new settings is decoded / rendered (the
    // old picture stays until then), "Decoding…" with the spinner.
    const bool decoding = st == PlaybackController::State::Stopped && m_engine->seekPending();
    if (st == PlaybackController::State::Stopped) {
        text = decoding ? tr("Decoding…") : m_frameText;
        m_playState->setToolTip(decoding ? tr("Decoding the frame to show; the picture updates when it is ready") : QString());
    }
    const bool open = m_engine->source() != nullptr;
    m_playState->setText(open ? text : QString());
    m_spinner->setVisible(open && (st == PlaybackController::State::Buffering || decoding));
}

void MainWindow::watchPendingFrame()
{
    // Not at once: most re-renders are done before it would be read.
    QTimer::singleShot(150, this, [this] { updatePlayRate(); });
}

namespace {
bool isAudioFile(const QString &path)
{
    static const QStringList exts{QStringLiteral("wav"), QStringLiteral("w64"), QStringLiteral("aiff"), QStringLiteral("aif"),
                                  QStringLiteral("rf64")};
    return exts.contains(QFileInfo(path).suffix().toLower());
}
bool looksHiFi(const QString &path)
{
    return QFileInfo(path).fileName().contains(QLatin1String("hifi"), Qt::CaseInsensitive);
}
} // namespace

void MainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    for (const QUrl &u : event->mimeData()->urls())
        if (u.isLocalFile()) {
            event->acceptProposedAction();
            return;
        }
}

void MainWindow::dropEvent(QDropEvent *event)
{
    QStringList files;
    for (const QUrl &u : event->mimeData()->urls())
        if (u.isLocalFile())
            files << u.toLocalFile();
    if (files.isEmpty())
        return;
    event->acceptProposedAction();
    for (const QString &f : files)
        if (f.endsWith(QLatin1String(".tdproj"), Qt::CaseInsensitive)) {
            openFile(f);
            return;
        }
    // Onto the timeline/audio area of an open capture, or only audio files: audio tracks.
    const QPoint pos = event->position().toPoint();
    const bool onAudioArea = m_timelineDock->isVisible() && !m_timelineDock->isFloating()
        && m_timelineDock->geometry().contains(pos);
    bool allAudio = true;
    for (const QString &f : files)
        allAudio &= isAudioFile(f);
    if (m_engine->source() && (onAudioArea || allAudio)) {
        for (const QString &f : files) {
            QString err;
            bool ok;
            if (looksHiFi(f) && !isAudioFile(f)) {
                HiFiParams hp;
                ok = !AudioTracksDialog::resolveHiFi(this, f, &hp) || addHiFiTrack(f, hp, &err);
            } else {
                ok = addAudioTrack(f, &err);
            }
            if (!ok)
                QMessageBox::warning(this, tr("Add audio track"), err);
        }
        return;
    }
    // Otherwise: the RF capture (the first non-audio, non-HiFi file), with the others as its audio.
    QString rf, sidecar, hifi;
    for (const QString &f : files) {
        if (isAudioFile(f))
            sidecar = sidecar.isEmpty() ? f : sidecar;
        else if (looksHiFi(f) && files.size() > 1)
            hifi = hifi.isEmpty() ? f : hifi;
        else if (rf.isEmpty())
            rf = f;
    }
    if (rf.isEmpty()) {
        if (!sidecar.isEmpty() || !hifi.isEmpty())
            showStatus(tr("Open an RF capture first, then drop audio onto it"), 8000);
        return;
    }
    openFile(rf, sidecar, hifi);
}

bool MainWindow::openCapture(const OpenRequest &request, QString *error, bool resumeAutoSave)
{
    QString err;
    td::SourcePtr source = td::Source::open(request.path, request.format, request.rfHz, &err);
    if (!source) {
        if (error)
            *error = tr("Cannot open %1: %2").arg(request.path, err);
        return false;
    }
    if (request.optionsJson.size() > 2)
        m_settings->setValues(QJsonDocument::fromJson(request.optionsJson).object());
    const QByteArray options = QJsonDocument(m_settings->changedValues(QStringLiteral("decoder"))).toJson(QJsonDocument::Compact);
    td::SpecPtr spec = td::Spec::create(source, request.profile, options, &err);
    if (!spec) {
        if (error)
            *error = tr("Cannot build decoder for profile %1: %2").arg(request.profile, err);
        return false;
    }
    const QString sourceWarnings = source->warnings();
    if (!sourceWarnings.isEmpty())
        reportError(tr("%1: %2").arg(QFileInfo(request.path).fileName(),
                                     sourceWarnings.split(QLatin1Char('\n')).join(QStringLiteral("; "))));
    m_trackWarned.clear();
    m_open = request;
    m_open.optionsJson = options; // what the spec was built with ("Applied: …" compares against it)
    m_sourcePanel->setTapeProfile(request.profile);
    m_presets->setTapeProfile(request.profile);
    updateProfileDefaults();
    m_frame.reset();
    m_view->clearFrame();
    m_view->setMessage(QString());
    resetComparison();
    if(crosshatchPresetOf(spec->optionsJson())==QLatin1String("pal_extreme"))
        m_engine->setDecodeThreads(1);
    m_engine->setInput(source, spec);
    applyPreviewThreads();
    refreshCrosshatchControls();
    m_beforeSource = source;
    m_beforeSpec = spec;
    m_comparisonRebase = false;
    updateRenderer();
    m_timeline->setLength(source->lengthSamples(), request.rfHz);
    const VideoParams p = spec->videoParams();
    m_settings->setContext(p.colorSystem, p.colorSystem.toUpper() != QLatin1String("MONOCHROME"));
    updateSourceModes(p);
    m_sourcePanel->setInput(request.path, request.format, request.rfHz);
    m_sourcePanel->setHint(QString());
    addRecent(request.path);
    m_playback->stop();
    m_playback->setFrameRate(p.fieldRate > 0 ? p.fieldRate / 2 : 25);
    m_audio->clearTracks();
    m_audio->setVideo(request.rfHz, p.fieldRate, p.rfSamplesPerField, p.is525);
    if (!request.sidecar.isEmpty()) {
        QString aerr;
        if (!addAudioTrack(request.sidecar, &aerr))
            reportError(tr("Cannot open sidecar audio: %1").arg(aerr));
    }
    for (const OpenRequest::HiFi &h : request.hifi) {
        QString aerr;
        if (!addHiFiTrack(h.path, h.params, &aerr))
            reportError(tr("Cannot open HiFi RF %1: %2").arg(h.path, aerr));
    }
    checkTracks();
    updateSourceState();
    // Resume an existing (auto-saved) project for this capture.
    m_projectPath = Project::autoSavePath(request.path);
    Project saved;
    if (!resumeAutoSave) {
        seekTo(0);
    } else if (QFileInfo::exists(m_projectPath) && Project::load(m_projectPath, &saved, nullptr)
        && QFileInfo(saved.rfPath) == QFileInfo(request.path) && saved.profile == request.profile) {
        adaptProjectToInput(&saved, request.format, request.rfHz); // opened with other options than last time
        applyProjectState(saved);
        showStatus(tr("Restored the project %1").arg(QFileInfo(m_projectPath).fileName()), 8000, m_projectPath);
    } else {
        if (QFileInfo::exists(m_projectPath) && saved.profile != request.profile)
            showStatus(tr("Project %1 uses profile %2; not restored").arg(QFileInfo(m_projectPath).fileName(), saved.profile),
                       15000, m_projectPath);
        seekTo(0);
    }
    updateWindowTitle();
    updateInOut();
    m_view->setFocus();
    return true;
}

void MainWindow::scheduleAutoSave()
{
    if (autoSaveEnabled() && !m_restoring && m_engine->source())
        m_autoSaveTimer.start();
}

bool MainWindow::autoSaveEnabled() const
{
    return m_settings->value(QStringLiteral("autosave_project")).toBool();
}

Project MainWindow::currentProject(bool withIndex) const
{
    Project p;
    p.rfPath = m_open.path;
    p.format = td::formatName(m_open.format);
    p.rfHz = m_open.rfHz;
    p.profile = m_open.profile;
    p.settings = m_settings->allValues();
    for (const AudioTrack &t : m_audio->tracks())
        p.tracks.push_back(ProjectTrack::fromAudioTrack(t));
    p.hasIn = m_timeline->hasIn();
    p.hasOut = m_timeline->hasOut();
    p.in = m_timeline->inPoint();
    p.out = m_timeline->outPoint();
    p.markers = m_timeline->markers();
    p.playhead = m_frame ? m_frame->begin : m_timeline->playhead();
    if (withIndex)
        p.fieldIndex = m_engine->index()->toJson();
    return p;
}

bool MainWindow::saveProject(const QString &path, QString *error)
{
    return currentProject().save(path, error);
}

bool MainWindow::openProject(const QString &path, QString *error)
{
    Project p;
    if (!Project::load(path, &p, error))
        return false;
    OpenRequest r;
    r.path = p.rfPath;
    if (!td::formatFromName(p.format, &r.format)) {
        if (error)
            *error = tr("Unknown input format %1").arg(p.format);
        return false;
    }
    r.rfHz = p.rfHz;
    r.profile = p.profile;
    m_restoring = true;
    m_settings->resetAll();
    m_settings->setValues(p.settings);
    m_restoring = false;
    if (!openCapture(r, error))
        return false;
    m_projectPath = path;
    applyProjectState(p);
    addRecent(path);
    updateWindowTitle();
    return true;
}

void MainWindow::applyProjectState(const Project &p)
{
    resetComparison();
    m_restoring = true;
    if (m_settings->allValues() != p.settings) {
        m_settings->resetAll();
        m_settings->setValues(p.settings);
        m_respecTimer.stop();
        rebuildSpec();
    }
    m_audio->clearTracks();
    for (const ProjectTrack &t : p.tracks) {
        QString err;
        AudioTrack at;
        if (!t.toAudioTrack(&at, &err) || !m_audio->addTrack(at, &err)) {
            reportError(tr("Cannot open audio track %1: %2").arg(t.path, err));
        }
    }
    checkTracks();
    if (m_audio->monitorTrack() >= 0)
        m_offsetMs->setValue(m_audio->tracks()[m_audio->monitorTrack()].offsetSeconds * 1000);
    m_timeline->clearInOut();
    if (p.hasIn)
        m_timeline->setInPoint(p.in);
    if (p.hasOut)
        m_timeline->setOutPoint(p.out);
    m_timeline->setMarkers(p.markers);
    if (!p.fieldIndex.isEmpty())
        m_engine->index()->fromJson(p.fieldIndex);
    m_wave->update();
    m_restoring = false;
    seekTo(p.playhead);
}

bool MainWindow::addAudioTrack(const QString &path, QString *error)
{
    if (!m_audio->addTrack(path, error))
        return false;
    m_wave->update();
    return true;
}

bool MainWindow::addHiFiTrack(const QString &path, const HiFiParams &params, QString *error)
{
    AudioTrack t;
    t.kind = AudioTrackKind::HiFi;
    t.path = path;
    t.hifi = params;
    if (!m_audio->addTrack(t, error))
        return false;
    m_audio->prefetch(m_frame ? m_frame->begin : m_timeline->playhead());
    m_wave->update();
    return true;
}

void MainWindow::seekTo(quint64 sample)
{
    m_timeline->setPlayhead(sample);
    // The audio around the position is read before the RF (one reader at a
    // time on a disk they share).
    m_engine->seek(sample, m_audio->prefetch(sample));
}

void MainWindow::requestSeek(quint64 sample)
{
    // Coalesce scrubbing: at most one seek per timer interval, latest wins.
    m_pendingSeek = sample;
    m_seekPending = true;
    if (!m_seekTimer.isActive()) {
        m_seekPending = false;
        m_engine->seek(sample, m_audio->prefetch(sample));
        m_seekTimer.start();
    }
}

void MainWindow::onFrame(const FramePtr &frame, const QImage &image)
{
    m_frame = frame;
    m_view->setFrame(frame, image, previewParams());
    m_image = image;
    updateComparison();
    for (QAction *a : std::as_const(m_frameActions))
        a->setEnabled(!image.isNull());
    // Scopes follow playback at up to ~15 Hz (the last frame always shows).
    constexpr int kScopeIntervalMs = 66;
    const bool playing = m_playback->state() == PlaybackController::State::Playing;
    const qint64 sinceScopes = m_scopeClock.isValid() ? m_scopeClock.elapsed() : kScopeIntervalMs;
    if (!playing || sinceScopes >= kScopeIntervalMs)
        updateScopes();
    else if (!m_scopeTimer.isActive())
        m_scopeTimer.start(int(kScopeIntervalMs - sinceScopes));
    SampleRange ns;
    if (m_engine->index()->isNoSignal(m_engine->wantedSample(), &ns) && frame && frame->begin > m_engine->wantedSample()) {
        m_view->setMessage(tr("No valid fields found from %1 until %2 in %3")
                               .arg(Timeline::formatTime(ns.begin, m_open.rfHz), Timeline::formatTime(frame->begin, m_open.rfHz),
                                    QFileInfo(m_open.path).fileName()));
    } else {
        m_view->setMessage(QString());
    }
    if (frame) {
        // Follow the shown frame (playback, stepping) unless the user is
        // scrubbing; a click inside the frame keeps the clicked position.
        const quint64 ph = m_timeline->playhead();
        if (!m_timeline->isScrubbing() && (ph < frame->begin || ph >= frame->end))
            m_timeline->setPlayhead(frame->begin);
        m_timeline->setFrameSpan(frame->begin, frame->end);
        m_wave->setPosition(frame->begin, frame->begin, frame->end);
    }
    updateTimeLabel();
    if (frame && m_playback->state() == PlaybackController::State::Playing) {
        // Shown frame rate while playing.
        const qint64 now = m_playClock.isValid() ? m_playClock.elapsed() : 0;
        m_playFrameTimes << now;
        while (m_playFrameTimes.size() > 2 && now - m_playFrameTimes.first() > 2000)
            m_playFrameTimes.removeFirst();
        static qint64 lastLabel = -1000;
        if (now - lastLabel >= 250 || now < lastLabel) {
            lastLabel = now;
            updatePlayRate();
        }
    }
}

void MainWindow::onNoSignal(quint64 from, quint64 to, bool searching)
{
    const quint64 want = m_engine->wantedSample();
    if (searching && want >= from && (!m_frame || m_frame->end <= want || m_frame->begin > want)) {
        // With the next step: most often the capture was opened with the wrong options.
        m_view->setMessage(tr("No valid fields found at %1 in %2 — searching… (%3)\nCheck the input format, sample rate and tape profile.")
                               .arg(Timeline::formatTime(from, m_open.rfHz), QFileInfo(m_open.path).fileName(),
                                    Timeline::formatTime(to, m_open.rfHz)),
                           tr("Show the source options"));
    }
}

void MainWindow::onSearchGaveUp(quint64 from, quint64 to)
{
    const quint64 want = m_engine->wantedSample();
    if (want < from || (m_frame && m_frame->begin <= want && want < m_frame->end))
        return; // not about the shown position
    m_playback->stop();
    m_view->setMessage(tr("No valid fields found from %1 until %2 in %3\nCheck the input format, sample rate and tape profile.")
                           .arg(Timeline::formatTime(from, m_open.rfHz), Timeline::formatTime(to, m_open.rfHz),
                                QFileInfo(m_open.path).fileName()),
                       tr("Show the source options"));
}

void MainWindow::clearPicture()
{
    m_frame.reset();
    m_image = QImage();
    m_view->clearFrame();
    m_view->setMessage(QString());
    for (QAction *a : std::as_const(m_frameActions))
        a->setEnabled(false);
    updateScopes();
}

namespace {
QJsonObject crosshatchFactory(const QString &preset)
{
    QJsonArray bands;
    const double frequencies[]={0.627,1.254,1.881,2.508,3.135,3.762};
    for(int i=0;i<6;++i) {
        const double phase=(i+1)/8.0;
        bands.append(QJsonObject{
            {QStringLiteral("enabled"),i==1},
            {QStringLiteral("center_mhz"),frequencies[i]},
            {QStringLiteral("horizontal_width_mhz"),0.14},
            {QStringLiteral("vertical_center"),std::min(phase,1.0-phase)},
            {QStringLiteral("vertical_width"),0.035},
            {QStringLiteral("strength"),0.99},
            {QStringLiteral("order"),4},
            {QStringLiteral("chroma_threshold"),300.0},
            {QStringLiteral("chroma_ramp"),1500.0}});
    }
    return QJsonObject{{QStringLiteral("preset"),preset},{QStringLiteral("mix"),1.0},
        {QStringLiteral("pal"),QJsonObject{{QStringLiteral("bands"),bands}}},
        {QStringLiteral("notch"),1.0},{QStringLiteral("spatial"),1.0},{QStringLiteral("temporal"),1.0},
        {QStringLiteral("fundamental"),1.0},{QStringLiteral("second"),1.0}};
}

QString crosshatchPresetOf(const QByteArray &options)
{
    const auto o=QJsonDocument::fromJson(options).object();
    const auto c=QJsonDocument::fromJson(o.value(QStringLiteral("crosshatch_settings")).toString().toUtf8()).object();
    return c.value(QStringLiteral("preset")).toString(QStringLiteral("off"));
}
}

QWidget *MainWindow::buildCrosshatchPanel()
{
    auto *group=new QGroupBox(tr("Crosshatch Remover"));
    m_crosshatchBox=group;
    auto *layout=new QVBoxLayout(group);
    m_crosshatchPreset=new QComboBox;
    m_crosshatchPreset->setObjectName(QStringLiteral("crosshatchPreset"));
    m_crosshatchPreset->addItem(tr("Off"),QStringLiteral("off"));
    m_crosshatchPreset->addItem(tr("PAL Default"),QStringLiteral("pal_default"));
    m_crosshatchPreset->addItem(tr("PAL Extreme"),QStringLiteral("pal_extreme"));
    m_crosshatchPreset->addItem(tr("NTSC Default"),QStringLiteral("ntsc_default"));
    layout->addWidget(m_crosshatchPreset);
    auto *reset=new QPushButton(tr("Reset preset parameters"));
    layout->addWidget(reset);
    auto makeSpin=[this](QFormLayout *form,QHash<QString,QDoubleSpinBox *> &map,
                         const QString &key,const QString &label,double lo,double hi,double step,int decimals,const QString &suffix) {
        auto *spin=new QDoubleSpinBox;
        spin->setObjectName(QStringLiteral("crosshatch_")+key);
        spin->setRange(lo,hi);spin->setSingleStep(step);spin->setDecimals(decimals);
        spin->setSuffix(suffix);spin->setKeyboardTracking(false);
        form->addRow(label,spin);
        map.insert(key,spin);
        connect(spin,&QDoubleSpinBox::valueChanged,this,[this](double){applyCrosshatchControls();});
        return spin;
    };
    auto *global=new QFormLayout;
    auto *mix=makeSpin(global,m_crosshatchGlobalControls,QStringLiteral("mix"),tr("Overall strength"),0,100,1,1,tr(" %"));
    auto *mixSlider=new QSlider(Qt::Horizontal);
    mixSlider->setRange(0,100);
    mixSlider->setValue(100);
    global->addRow(mixSlider);
    connect(mixSlider,&QSlider::valueChanged,mix,[mix](int v){mix->setValue(v);});
    connect(mix,&QDoubleSpinBox::valueChanged,mixSlider,[mixSlider](double v){const QSignalBlocker b(mixSlider);mixSlider->setValue(qRound(v));});
    layout->addLayout(global);
    m_crosshatchPal=new QWidget;
    auto *palLayout=new QVBoxLayout(m_crosshatchPal);
    palLayout->setContentsMargins(0,0,0,0);
    m_crosshatchBand=new QComboBox;
    m_crosshatchBand->setObjectName(QStringLiteral("crosshatchBand"));
    const QStringList names={QStringLiteral("H1 - 0.627 MHz"),QStringLiteral("H2 - 1.254 MHz"),
        QStringLiteral("H3 - 1.881 MHz"),QStringLiteral("H4 - 2.508 MHz"),
        QStringLiteral("H5 - 3.135 MHz"),QStringLiteral("H6 - 3.762 MHz")};
    m_crosshatchBand->addItems(names);
    m_crosshatchBand->setCurrentIndex(1);
    palLayout->addWidget(m_crosshatchBand);
    m_crosshatchBandEnabled=new QCheckBox(tr("Enable this band"));
    palLayout->addWidget(m_crosshatchBandEnabled);
    auto *pf=new QFormLayout;
    auto &b=m_crosshatchBandControls;
    makeSpin(pf,b,QStringLiteral("center_mhz"),tr("Center frequency"),0.2,4.5,0.001,3,tr(" MHz"));
    makeSpin(pf,b,QStringLiteral("horizontal_width_mhz"),tr("Horizontal width"),0.01,0.5,0.005,3,tr(" MHz"));
    makeSpin(pf,b,QStringLiteral("vertical_center"),tr("Vertical center"),0,0.5,0.005,3,QString());
    makeSpin(pf,b,QStringLiteral("vertical_width"),tr("Vertical width"),0.005,0.2,0.005,3,QString());
    makeSpin(pf,b,QStringLiteral("strength"),tr("Band strength"),0,99,1,1,tr(" %"));
    m_crosshatchOrder=new QComboBox;
    for(int order:{2,4,6,8}) m_crosshatchOrder->addItem(QString::number(order),order);
    pf->addRow(tr("Filter order"),m_crosshatchOrder);
    makeSpin(pf,b,QStringLiteral("chroma_threshold"),tr("Chroma threshold"),0,15000,100,0,QString());
    makeSpin(pf,b,QStringLiteral("chroma_ramp"),tr("Chroma ramp"),1,15000,100,0,QString());
    palLayout->addLayout(pf);
    layout->addWidget(m_crosshatchPal);
    m_crosshatchExtreme=new QWidget;
    auto *ef=new QFormLayout(m_crosshatchExtreme);
    ef->setContentsMargins(0,0,0,0);
    makeSpin(ef,m_crosshatchGlobalControls,QStringLiteral("notch"),tr("Notch strength"),0,100,1,1,tr(" %"));
    makeSpin(ef,m_crosshatchGlobalControls,QStringLiteral("spatial"),tr("Spatial strength"),0,100,1,1,tr(" %"));
    makeSpin(ef,m_crosshatchGlobalControls,QStringLiteral("temporal"),tr("Temporal strength"),0,100,1,1,tr(" %"));
    layout->addWidget(m_crosshatchExtreme);
    m_crosshatchNtsc=new QWidget;
    auto *nf=new QFormLayout(m_crosshatchNtsc);
    nf->setContentsMargins(0,0,0,0);
    makeSpin(nf,m_crosshatchGlobalControls,QStringLiteral("fundamental"),tr("Fundamental strength"),0,100,1,1,tr(" %"));
    makeSpin(nf,m_crosshatchGlobalControls,QStringLiteral("second"),tr("Second harmonic"),0,100,1,1,tr(" %"));
    layout->addWidget(m_crosshatchNtsc);
    auto *hint=new QLabel(tr("Only B is modified. PAL Extreme uses adjacent fields and is slower. All factory values match the standalone remover; 100% keeps the original correction."));
    hint->setWordWrap(true);
    layout->addWidget(hint);
    connect(m_crosshatchPreset,&QComboBox::currentIndexChanged,this,[this](int){
        if(!m_crosshatchLoading) selectCrosshatchPreset(m_crosshatchPreset->currentData().toString());
    });
    connect(reset,&QPushButton::clicked,this,[this]{selectCrosshatchPreset(m_crosshatchPreset->currentData().toString());});
    connect(m_crosshatchBand,&QComboBox::currentIndexChanged,this,[this](int){refreshCrosshatchBand();});
    connect(m_crosshatchBandEnabled,&QCheckBox::toggled,this,[this](bool){applyCrosshatchControls();});
    connect(m_crosshatchOrder,&QComboBox::currentIndexChanged,this,[this](int){applyCrosshatchControls();});
    refreshCrosshatchControls();
    return group;
}

void MainWindow::selectCrosshatchPreset(const QString &preset)
{
    m_crosshatchDraft=crosshatchFactory(preset);
    if(preset==QLatin1String("off"))
        m_settings->reset(QStringLiteral("crosshatch_settings"));
    else
        m_settings->setValue(QStringLiteral("crosshatch_settings"),
            QString::fromUtf8(QJsonDocument(m_crosshatchDraft).toJson(QJsonDocument::Compact)));
    refreshCrosshatchControls();
}

void MainWindow::refreshCrosshatchBand()
{
    if(!m_crosshatchBandEnabled || m_crosshatchLoading) return;
    const auto bands=m_crosshatchDraft.value(QStringLiteral("pal")).toObject().value(QStringLiteral("bands")).toArray();
    const int idx=m_crosshatchBand->currentIndex();
    if(idx<0||idx>=bands.size()) return;
    const auto band=bands[idx].toObject();
    m_crosshatchLoading=true;
    m_crosshatchBandEnabled->setChecked(band.value(QStringLiteral("enabled")).toBool());
    m_crosshatchOrder->setCurrentIndex(m_crosshatchOrder->findData(band.value(QStringLiteral("order")).toInt()));
    for(auto i=m_crosshatchBandControls.cbegin();i!=m_crosshatchBandControls.cend();++i)
        i.value()->setValue(band.value(i.key()).toDouble()*(i.key()==QLatin1String("strength")?100.0:1.0));
    m_crosshatchLoading=false;
}

void MainWindow::refreshCrosshatchControls()
{
    if(!m_crosshatchPreset||m_crosshatchLoading) return;
    const QString raw=m_settings->value(QStringLiteral("crosshatch_settings")).toString();
    const auto loaded=QJsonDocument::fromJson(raw.toUtf8()).object();
    const QString preset=loaded.value(QStringLiteral("preset")).toString(QStringLiteral("off"));
    m_crosshatchDraft=crosshatchFactory(preset);
    for(auto i=loaded.begin();i!=loaded.end();++i) m_crosshatchDraft.insert(i.key(),i.value());
    m_crosshatchLoading=true;
    const int idx=m_crosshatchPreset->findData(preset);
    m_crosshatchPreset->setCurrentIndex(std::max(0,idx));
    for(auto i=m_crosshatchGlobalControls.cbegin();i!=m_crosshatchGlobalControls.cend();++i)
        i.value()->setValue(m_crosshatchDraft.value(i.key()).toDouble(1.0)*100.0);
    m_crosshatchPal->setVisible(preset==QLatin1String("pal_default"));
    m_crosshatchExtreme->setVisible(preset==QLatin1String("pal_extreme"));
    m_crosshatchNtsc->setVisible(preset==QLatin1String("ntsc_default"));
    const auto vp=m_engine->videoParams();
    if(auto *model=qobject_cast<QStandardItemModel *>(m_crosshatchPreset->model())) {
        const bool pal=vp.system==QLatin1String("PAL")&&vp.colorSystem==QLatin1String("PAL")&&vp.hasChroma;
        const bool ntsc=vp.system==QLatin1String("NTSC")&&vp.colorSystem==QLatin1String("NTSC")&&vp.hasChroma;
        model->item(1)->setEnabled(pal);
        model->item(2)->setEnabled(pal);
        model->item(3)->setEnabled(ntsc);
    }
    // Off must remain selectable even when opening a capture with a saved
    // incompatible preset failed before a source/spec could be installed.
    for(auto i=m_crosshatchGlobalControls.cbegin();i!=m_crosshatchGlobalControls.cend();++i)
        i.value()->setEnabled(preset!=QLatin1String("off") && bool(m_engine->source()));
    m_crosshatchPal->setEnabled(bool(m_engine->source()));
    m_crosshatchExtreme->setEnabled(bool(m_engine->source()));
    m_crosshatchNtsc->setEnabled(bool(m_engine->source()));
    m_crosshatchLoading=false;
    refreshCrosshatchBand();
}

void MainWindow::applyCrosshatchControls()
{
    if(m_crosshatchLoading||!m_crosshatchPreset||!m_crosshatchBandEnabled) return;
    if(m_crosshatchPreset->currentData().toString()==QLatin1String("off"))return;
    for(auto i=m_crosshatchGlobalControls.cbegin();i!=m_crosshatchGlobalControls.cend();++i)
        m_crosshatchDraft.insert(i.key(),i.value()->value()/100.0);
    if(m_crosshatchPreset->currentData().toString()==QLatin1String("pal_default")){
        auto pal=m_crosshatchDraft.value(QStringLiteral("pal")).toObject();
        auto bands=pal.value(QStringLiteral("bands")).toArray();
        const int idx=m_crosshatchBand->currentIndex();
        if(idx>=0&&idx<bands.size()){
            auto band=bands[idx].toObject();
            band.insert(QStringLiteral("enabled"),m_crosshatchBandEnabled->isChecked());
            band.insert(QStringLiteral("order"),m_crosshatchOrder->currentData().toInt());
            for(auto i=m_crosshatchBandControls.cbegin();i!=m_crosshatchBandControls.cend();++i)
                band.insert(i.key(),i.value()->value()/(i.key()==QLatin1String("strength")?100.0:1.0));
            bands[idx]=band;
            pal.insert(QStringLiteral("bands"),bands);
            m_crosshatchDraft.insert(QStringLiteral("pal"),pal);
        }
    }
    m_settings->setValue(QStringLiteral("crosshatch_settings"),
        QString::fromUtf8(QJsonDocument(m_crosshatchDraft).toJson(QJsonDocument::Compact)));
}

QWidget *MainWindow::buildEdgeCorrectionPanel(bool chroma)
{
    auto &controls=chroma?m_chromaCorrection:m_lumaCorrection;
    // The member object outlives every connected widget.
    auto *c=&controls;
    const QString key=chroma?QStringLiteral("chroma_alignment_settings"):QStringLiteral("luma_deringing_settings");
    auto *group=new QGroupBox(chroma?tr("Chroma Alignment"):tr("Luma Deringing"));
    controls.box=group;
    group->setObjectName(chroma?QStringLiteral("chromaAlignment"):QStringLiteral("lumaDeringing"));
    auto *layout=new QVBoxLayout(group);
    controls.enabled=new QCheckBox(chroma?tr("Enable chroma alignment"):tr("Enable luma deringing"));
    controls.enabled->setObjectName(key+QStringLiteral("_enabled"));
    controls.defaults.insert(QStringLiteral("enabled"),false);
    layout->addWidget(controls.enabled);
    auto *body=new QWidget;
    auto *form=new QFormLayout(body);
    form->setContentsMargins(0,0,0,0);
    layout->addWidget(body);
    auto number=[&](const QString &name,const QString &label,double value,double low,double high,double step,int decimals,const QString &suffix=QString()){
        auto *spin=new QDoubleSpinBox;
        spin->setObjectName(key+QLatin1Char('_')+name);
        spin->setDecimals(decimals);
        spin->setRange(low,high);spin->setSingleStep(step);spin->setValue(value);
        spin->setSuffix(suffix);spin->setKeyboardTracking(false);
        form->addRow(label,spin);
        controls.numbers.insert(name,spin);
        controls.defaults.insert(name,value);
        connect(spin,&QDoubleSpinBox::valueChanged,this,[this,c,key](double){applyEdgeCorrection(*c,key);});
        return spin;
    };
    auto flag=[&](const QString &name,const QString &label,bool value){
        auto *check=new QCheckBox(label);
        check->setObjectName(key+QLatin1Char('_')+name);
        check->setChecked(value);form->addRow(check);
        controls.flags.insert(name,check);controls.defaults.insert(name,value);
        connect(check,&QCheckBox::toggled,this,[this,c,key](bool){applyEdgeCorrection(*c,key);});
        return check;
    };
    if(chroma){
        number(QStringLiteral("horizontal_shift"),tr("Horizontal shift"),-2.75,-64,64,0.25,2,tr(" samples"));
        number(QStringLiteral("edge_strength"),tr("Color edge strength"),0,0,1,0.01,2);
        number(QStringLiteral("edge_radius_us"),tr("Edge radius"),0.6,0.2,2,0.05,2,tr(" us"));
        auto *hint=new QLabel(tr("Negative = left, positive = right. -2.75 TBC samples is the starting value from the earlier PAL measurement; adjust for each recording."));
        hint->setWordWrap(true);
        layout->addWidget(hint);
        auto *neutral=new QPushButton(tr("Zero horizontal shift"));
        form->addRow(neutral);
        connect(neutral,&QPushButton::clicked,this,[c]{c->numbers.value(QStringLiteral("horizontal_shift"))->setValue(0);});
    }else{
        number(QStringLiteral("strength"),tr("Deringing strength"),0.85,0,1,0.01,2);
        number(QStringLiteral("radius"),tr("Ringing radius"),20,12,40,1,0,tr(" PAL samples"));
        number(QStringLiteral("edge_threshold"),tr("Edge threshold"),4000,1000,20000,100,0);
        number(QStringLiteral("detail_protection"),tr("Detail protection"),0.5,0,1,0.01,2);
        flag(QStringLiteral("auto_amplitude"),tr("Automatic rebound amplitude"),true);
        number(QStringLiteral("rebound_fraction"),tr("Rebound / edge amplitude"),0.16,0.01,0.30,0.01,2);
        flag(QStringLiteral("fine_text"),tr("Fine text / long rebound"),false);
        number(QStringLiteral("positive_strength"),tr("Positive rebound strength"),0.35,0,1,0.01,2);
        number(QStringLiteral("negative_strength"),tr("Negative rebound strength"),0.85,0,1,0.01,2);
        number(QStringLiteral("rebound_delay"),tr("Rebound delay"),13,8,24,0.25,2,tr(" PAL samples"));
        number(QStringLiteral("decay_length"),tr("Decay length"),28,16,48,1,0,tr(" PAL samples"));
        flag(QStringLiteral("pre_ringing"),tr("Pre-ringing correction"),false);
        flag(QStringLiteral("overlap"),tr("Overlapping edge correction"),false);
        number(QStringLiteral("pre_strength"),tr("Pre-ringing strength"),0.70,0,1,0.01,2);
        number(QStringLiteral("pre_delay"),tr("Pre-ringing delay"),12,7,22,0.25,2,tr(" PAL samples"));
        number(QStringLiteral("pre_radius"),tr("Pre-ringing radius"),24,16,40,1,0,tr(" PAL samples"));
        auto *presets=new QComboBox;
        presets->setObjectName(QStringLiteral("deringingPreset"));
        presets->addItems({tr("Choose factory preset..."),tr("Default"),tr("Text shadow"),tr("Two-sided text")});
        layout->addWidget(presets);
        connect(presets,&QComboBox::activated,this,[this,c,key,presets](int index){
            if(index==0)return;
            auto p=c->defaults;
            p.insert(QStringLiteral("enabled"),true);
            p.insert(QStringLiteral("fine_text"),index>=2);
            p.insert(QStringLiteral("pre_ringing"),index==3);
            p.insert(QStringLiteral("overlap"),index==3);
            m_settings->setValue(key,QString::fromUtf8(QJsonDocument(p).toJson(QJsonDocument::Compact)));
            refreshEdgeCorrection(*c,key);
            presets->setCurrentIndex(0);
        });
    }
    auto *reset=new QPushButton(tr("Reset parameters"));
    layout->addWidget(reset);
    connect(reset,&QPushButton::clicked,this,[this,c,key]{
        auto p=c->defaults;
        p.insert(QStringLiteral("enabled"),c->enabled->isChecked());
        m_settings->setValue(key,QString::fromUtf8(QJsonDocument(p).toJson(QJsonDocument::Compact)));
        refreshEdgeCorrection(*c,key);
    });
    connect(controls.enabled,&QCheckBox::toggled,this,[this,c,key](bool){applyEdgeCorrection(*c,key);});
    refreshEdgeCorrection(controls,key);
    return group;
}

void MainWindow::refreshEdgeCorrection(EdgeControls &c,const QString &key)
{
    if(!c.enabled)return;
    const auto loaded=QJsonDocument::fromJson(m_settings->value(key).toString().toUtf8()).object();
    auto values=c.defaults;
    for(auto i=loaded.begin();i!=loaded.end();++i)values.insert(i.key(),i.value());
    const bool enabled=values.value(QStringLiteral("enabled")).toBool();
    {
        const QSignalBlocker block(c.enabled);
        c.enabled->setChecked(enabled);
    }
    for(auto i=c.flags.cbegin();i!=c.flags.cend();++i){
        const QSignalBlocker block(i.value());
        i.value()->setChecked(values.value(i.key()).toBool());
        i.value()->setEnabled(enabled);
    }
    for(auto i=c.numbers.cbegin();i!=c.numbers.cend();++i){
        const QSignalBlocker block(i.value());
        i.value()->setValue(values.value(i.key()).toDouble());
        bool active=enabled;
        if(i.key()==QLatin1String("rebound_fraction"))
            active=active&&!values.value(QStringLiteral("auto_amplitude")).toBool();
        if(i.key()==QLatin1String("positive_strength")||i.key()==QLatin1String("negative_strength")||
           i.key()==QLatin1String("rebound_delay")||i.key()==QLatin1String("decay_length"))
            active=active&&(values.value(QStringLiteral("fine_text")).toBool()||values.value(QStringLiteral("overlap")).toBool());
        if(i.key().startsWith(QLatin1String("pre_")))
            active=active&&(values.value(QStringLiteral("pre_ringing")).toBool()||values.value(QStringLiteral("overlap")).toBool());
        i.value()->setEnabled(active);
    }
}

void MainWindow::refreshEdgeCorrections()
{
    refreshEdgeCorrection(m_chromaCorrection,QStringLiteral("chroma_alignment_settings"));
    refreshEdgeCorrection(m_lumaCorrection,QStringLiteral("luma_deringing_settings"));
}

void MainWindow::applyEdgeCorrection(EdgeControls &c,const QString &key)
{
    QJsonObject p;
    p.insert(QStringLiteral("enabled"),c.enabled->isChecked());
    for(auto i=c.flags.cbegin();i!=c.flags.cend();++i)p.insert(i.key(),i.value()->isChecked());
    for(auto i=c.numbers.cbegin();i!=c.numbers.cend();++i){
        // Rust usize fields must serialize as integers, not decimal values.
        if(i.value()->decimals()==0)p.insert(i.key(),qRound(i.value()->value()));
        else p.insert(i.key(),i.value()->value());
    }
    m_settings->setValue(key,QString::fromUtf8(QJsonDocument(p).toJson(QJsonDocument::Compact)));
    refreshEdgeCorrection(c,key);
}

void MainWindow::refreshFirControls()
{
    if (!m_firEnabled) return;
    refreshCrosshatchControls();
    refreshEdgeCorrections();
    const QSignalBlocker a(m_firEnabled), b(m_legacyAgc), c(m_phaseQuiet);
    const bool phaseAvailable=m_open.profile==QLatin1String("PAL_VHS_LP");
    m_phaseQuiet->setEnabled(phaseAvailable && bool(m_engine->source()));
    m_phaseQuiet->setChecked(phaseAvailable && m_settings->flag(QStringLiteral("phase_quiet_profile")));
    m_firEnabled->setChecked(m_settings->flag(QStringLiteral("luma_fir_eq")));
    m_legacyAgc->setChecked(m_settings->flag(QStringLiteral("legacy_chroma_agc")));
    QString raw=m_settings->value(QStringLiteral("video_custom_luma_filters")).toString();
    if (raw.isEmpty()) raw=m_settings->profileDefault(QStringLiteral("video_custom_luma_filters")).toString();
    const auto filters=QJsonDocument::fromJson(raw.toUtf8()).array();
    int count=0;
    double rate=0;
    for (const auto &v:filters) {
        const auto f=v.toObject();
        if (f.value(QStringLiteral("kind")).toString()==QStringLiteral("Fir") || f.value(QStringLiteral("type")).toString()==QStringLiteral("fir")) {
            count+=int(f.value(QStringLiteral("taps")).toArray().size());
            rate=f.value(QStringLiteral("sample_rate_hz")).toDouble();
        }
    }
    const QString prefix=m_phaseQuiet->isChecked()?tr("Phase Quiet base | "):QString();
    m_firState->setText(prefix + (count==0 ? tr("FIR: no coefficients (default ready to apply)") :
        tr("FIR: %1 taps, %2 MHz, %3").arg(count).arg(rate/1e6,0,'f',3).arg(m_firEnabled->isChecked()?tr("enabled"):tr("disabled"))));
    if (m_manualBox) m_manualBox->setEnabled(bool(m_engine->source()));
    m_firEnabled->setEnabled(bool(m_engine->source()));
    if (m_manualDelay && m_engine->source()) {
        const double refMHz=(rate>0?rate:m_engine->source()->rfHz())/1e6;
        if (refMHz>0) {
            // The basis uses integer delays of 1..64 reference samples.
            const QSignalBlocker block(m_manualDelay);
            m_manualDelay->setRange(std::max(0.025,1.0/refMHz),std::min(2.0,64.0/refMHz));
        }
    }
    // A fresh capture without coefficients displays the preferred starting
    // values. A saved FIR or an active manual seed must not be overwritten.
    if(count==0 && !m_manualApplying && m_manualBase.isEmpty())
        setManualFirValues(kDefaultFirDelayUs,kDefaultFirEvenPercent,kDefaultFirOddPercent);
}

void MainWindow::selectPhaseQuiet(bool enabled)
{
    if(!m_engine->source() || m_open.profile!=QLatin1String("PAL_VHS_LP")) {
        refreshFirControls();
        return;
    }
    // Explicit preset selection replaces the profile-level overrides. Keep
    // unrelated decoder switches and all post-TBC / audio / export settings.
    auto options=m_settings->changedValues(QStringLiteral("decoder"));
    for(const auto &def:m_settings->defs()) {
        if(def.profileParam) options.remove(def.key);
    }
    options.insert(QStringLiteral("phase_quiet_profile"),enabled);
    options.insert(QStringLiteral("luma_fir_eq"),enabled);
    QString error;
    if(!td::Spec::create(m_engine->source(),m_open.profile,QJsonDocument(options).toJson(QJsonDocument::Compact),&error)) {
        refreshFirControls();
        m_firQuality->setPlainText(error);
        return;
    }
    resetManualFir();
    m_manualApplying=true;
    for(const auto &def:m_settings->defs())
        if(def.profileParam) m_settings->reset(def.key);
    m_settings->setValue(QStringLiteral("phase_quiet_profile"),enabled);
    m_settings->setValue(QStringLiteral("luma_fir_eq"),enabled);
    m_manualApplying=false;
    updateProfileDefaults();
    refreshFirControls();
    m_firQuality->setPlainText(enabled
        ? tr("Original Phase Quiet profile loaded into B (49 taps). Manual controls add corrections to this base.")
        : tr("Standard PAL VHS LP profile restored in B. A is unchanged."));
    m_respecTimer.stop();
    rebuildSpec();
}

void MainWindow::setFirEnabled(bool enabled)
{
    const auto source=m_engine->source();
    if(!source) {refreshFirControls();return;}
    const QString key=QStringLiteral("video_custom_luma_filters");
    QString raw=m_settings->value(key).toString();
    if(raw.isEmpty()) raw=m_settings->profileDefault(key).toString();
    const auto doc=QJsonDocument::fromJson(raw.toUtf8());
    if(!raw.isEmpty()&&!doc.isArray()) {
        m_firQuality->setPlainText(tr("Existing filter list is invalid."));
        refreshFirControls();return;
    }
    QJsonArray list=doc.array();
    int firCount=0;
    for(const auto &v:list) {
        const auto f=v.toObject();
        if(f.value(QStringLiteral("kind")).toString()==QStringLiteral("Fir") ||
            f.value(QStringLiteral("type")).toString()==QStringLiteral("fir")) ++firCount;
    }
    if(enabled) {
        // First enable creates the preferred correction, not an identity FIR.
        // Leave imported or previously saved coefficients intact.
        if(firCount==0) {
            m_manualBase.clear();
            setManualFirValues(kDefaultFirDelayUs,kDefaultFirEvenPercent,kDefaultFirOddPercent);
            applyManualFir();
            refreshFirControls();
            return;
        }
        const QString value=QString::fromUtf8(QJsonDocument(list).toJson(QJsonDocument::Compact));
        auto options=m_settings->changedValues(QStringLiteral("decoder"));
        options.insert(key,value);
        options.insert(QStringLiteral("luma_fir_eq"),true);
        QString error;
        if(!td::Spec::create(source,m_open.profile,QJsonDocument(options).toJson(QJsonDocument::Compact),&error)) {
            m_firQuality->setPlainText(error);refreshFirControls();return;
        }
    }
    m_settings->setValue(QStringLiteral("luma_fir_eq"),enabled);
}

void MainWindow::setManualFirValues(double delay,double even,double odd)
{
    if(!m_manualEven||!m_evenSlider||!m_oddSlider)return;
    const QSignalBlocker a(m_manualEven),b(m_manualOdd),c(m_evenSlider),d(m_oddSlider),e(m_manualDelay);
    m_manualDelay->setValue(delay);
    m_manualEven->setValue(even);
    m_manualOdd->setValue(odd);
    m_evenSlider->setValue(qRound(m_manualEven->value()*4));
    m_oddSlider->setValue(qRound(m_manualOdd->value()*4));
}

void MainWindow::resetManualFir()
{
    m_manualTimer.stop();
    m_manualBase.clear();
    // Rebasing makes the current filter the seed. Zero *additional*
    // correction is the only truthful value until a new adjustment is made.
    setManualFirValues(kDefaultFirDelayUs,0.0,0.0);
}

void MainWindow::applyManualFir(bool remove)
{
    m_manualTimer.stop();
    if (!m_settingsPanel->profileMakerMode() || !m_engine->source()) return;
    const auto current=QJsonDocument(m_settings->changedValues(QStringLiteral("decoder"))).toJson(QJsonDocument::Compact);
    if (remove) m_manualBase=current;
    else if (m_manualBase.isEmpty()) m_manualBase=current;
    const double even=m_manualEven->value()/100.0, odd=m_manualOdd->value()/100.0;
    QJsonObject result;
    if (!remove && even==0.0 && odd==0.0) {
        // Exactly restore the adjustment seed instead of inserting a unity FIR.
        result=QJsonDocument::fromJson(m_manualBase).object();
    } else {
        QString error;
        const QByteArray data=td::adjustFir(m_engine->source(),m_open.profile,m_manualBase,m_manualDelay->value(),even,odd,remove,&error);
        if (data.isEmpty()) {
            refreshFirControls();
            m_firQuality->setPlainText(tr("Manual FIR rejected: %1").arg(error));
            return;
        }
        result=QJsonDocument::fromJson(data).object();
    }
    m_manualApplying=true;
    for (const QString &key : {QStringLiteral("video_custom_luma_filters"),QStringLiteral("luma_fir_eq")}) {
        if (result.contains(key)) m_settings->setValue(key,result.value(key));
        else m_settings->reset(key);
    }
    m_manualApplying=false;
    if (remove) resetManualFir();
    refreshFirControls();
    m_firQuality->setPlainText(remove ? tr("FIR removed from B. A is unchanged.") :
        tr("Manual correction applied to B. Inspect the modified picture."));
    m_respecTimer.stop();
    rebuildSpec();
}

void MainWindow::exportFirProfile()
{
    QString error;
    const auto options=QJsonDocument(m_settings->changedValues(QStringLiteral("decoder"))).toJson(QJsonDocument::Compact);
    const QByteArray data=td::resolvedProfileJson(m_open.profile,options,&error);
    if (data.isEmpty()) { QMessageBox::warning(this,tr("Export Profile"),error);return; }
    const QString file=QFileDialog::getSaveFileName(this,tr("Export Profile JSON"),QString(),tr("Tape profiles (*.json)"));
    if (file.isEmpty()) return;
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly) || out.write(data)!=data.size() || !out.commit()) {
        QMessageBox::warning(this,tr("Export Profile"),out.errorString());return;
    }
    QMessageBox::information(this,tr("Export Profile"),tr("Profile saved. For CLI decoding, use --profile-file and enable --luma-fir-eq and --legacy-chroma-agc as appropriate. Crosshatch, Chroma Alignment and Luma Deringing are GUI-native post-TBC stages; save a GUI preset for the complete settings."));
}

void MainWindow::clearBeforeCache()
{
    m_beforeFrame.reset();
    m_beforeImage = QImage();
    m_beforeRequestedFor.reset();
    if (m_beforeEngine && m_beforeEngine->source())
        m_beforeEngine->setInput(nullptr, nullptr);
    if (m_view)
        m_view->setComparisonStatus(tr("A/B: waiting for aligned pictures"));
}

void MainWindow::resetComparison()
{
    resetManualFir();
    if (m_view) m_view->setComparisonSplit(0.5);
    m_comparisonRebase = true;
    m_beforeSpec.reset();
    m_beforeSource.reset();
    clearBeforeCache();
    updateComparisonControls();
}

bool MainWindow::comparisonCandidateReady() const
{
    return m_settingsPanel->profileMakerMode() && m_engine->source() && m_engine->spec()
        && m_engine->spec()->profile() == m_open.profile
        && QJsonDocument::fromJson(m_engine->spec()->optionsJson()).object()
               == m_settings->changedValues(QStringLiteral("decoder"))
        && !m_engine->seekPending() && m_frame && m_frame == m_engine->currentFrame()
        && !m_image.isNull() && m_image.cacheKey() == m_engine->currentImage().cacheKey();
}

bool MainWindow::comparisonChanged() const
{
    if (!m_beforeSpec || m_beforeSource != m_engine->source())
        return false;
    return QJsonDocument::fromJson(m_beforeSpec->optionsJson()).object()
        != m_settings->changedValues(QStringLiteral("decoder"));
}

void MainWindow::updateComparisonControls()
{
    if (!m_comparisonInfo)
        return;
    const bool open = m_settingsPanel->profileMakerMode() && bool(m_engine->source());
    const bool changed = open && comparisonChanged();
    const bool ready = comparisonCandidateReady() && m_view->hasComparisonFrame()
        && m_playback->state() == PlaybackController::State::Stopped;
    m_revertComparison->setEnabled(changed);
    if (!open)
        m_comparisonInfo->setText(tr("Open an RF capture. A = Original | B = Modified"));
    else if (!m_beforeSpec)
        m_comparisonInfo->setText(tr("A: preparing original settings. B: current settings."));
    else if (!changed)
        m_comparisonInfo->setText(tr("A = B: no decoder changes. Edits always affect B."));
    else if (ready)
        m_comparisonInfo->setText(tr("A: Original (fixed) | B: Modified (current controls)"));
    else if (m_playback->state()!=PlaybackController::State::Stopped)
        m_comparisonInfo->setText(tr("Playing B. Pause for A/B."));
    else
        m_comparisonInfo->setText(tr("B: Modified. Waiting for matching original frame."));
}

void MainWindow::updateComparison()
{
    if (!m_settingsPanel->profileMakerMode())
        return;
    if (!comparisonCandidateReady()) {
        m_view->setComparisonStatus(tr("Updating B (last decoded picture shown)"));
        updateComparisonControls();
        return;
    }
    if (m_comparisonRebase || !m_beforeSpec || m_beforeSource != m_engine->source()) {
        clearBeforeCache();
        m_beforeSource = m_engine->source();
        m_beforeSpec = m_engine->spec();
        m_comparisonRebase = false;
    }
    if (m_playback->state() != PlaybackController::State::Stopped) {
        // Keep the original asynchronous scaling/playback path while playing.
        m_view->setComparisonStatus(tr("Playing B; pause for A/B"));
        updateComparisonControls();
        return;
    }
    if (!comparisonChanged()) {
        // A and B have identical settings, so do not decode a second copy.
        m_beforeFrame = m_frame;
        m_beforeImage = m_image;
        m_view->setComparisonFrame(m_frame, m_image, m_beforeSource->rfHz());
        updateComparisonControls();
        return;
    }
    const double rfHz = m_beforeSource->rfHz();
    // A may finish while B is still being rebuilt and the queued signal is
    // ignored. Re-read the completed original rather than waiting forever.
    if (m_beforeEngine->source()==m_beforeSource && m_beforeEngine->spec()==m_beforeSpec
        && !m_beforeEngine->seekPending()) {
        const auto frame=m_beforeEngine->currentFrame();
        const auto image=m_beforeEngine->currentImage();
        if (VideoView::framesMatch(frame,m_frame,rfHz) && image.size()==m_image.size()) {
            m_beforeFrame=frame;
            m_beforeImage=image;
        }
    }
    if ((m_beforeFrame == m_frame || VideoView::framesMatch(m_beforeFrame, m_frame, rfHz)) && m_beforeImage.size() == m_image.size()) {
        m_view->setComparisonFrame(m_beforeFrame, m_beforeImage, rfHz);
        updateComparisonControls();
        return;
    }
    m_view->setComparisonStatus(tr("Decoding original A..."));
    if (m_beforeEngine->source() != m_beforeSource || m_beforeEngine->spec() != m_beforeSpec) {
        const VideoParams vp = m_beforeSpec->videoParams();
        const QString corrector = m_settings->flag(QStringLiteral("dropout_in_preview"))
            ? stageoptions::correctorName(*m_settings) : QStringLiteral("none");
        m_beforeEngine->setRenderer(std::make_shared<ChromaRenderer>(
            stageoptions::chroma(*m_settings, vp, true), corrector, stageoptions::dropout(*m_settings)));
        m_beforeEngine->setRenderSettings(m_engine->renderSettings());
        m_beforeEngine->setConvergeFields(m_engine->convergeFields());
        m_beforeEngine->setInput(m_beforeSource, m_beforeSpec);
        m_beforeRequestedFor.reset();
    }
    if (!VideoView::framesMatch(m_beforeRequestedFor, m_frame, rfHz) && m_beforeRequestedFor != m_frame) {
        m_beforeRequestedFor = m_frame;
        // Seek inside the first field so a shifted field boundary cannot choose its successor.
        m_beforeEngine->seek(m_frame->begin + (m_frame->end - m_frame->begin) / 4);
    } else if (!m_beforeEngine->seekPending() && m_beforeFrame) {
        m_view->setComparisonStatus(tr("Original A has no matching frame"));
        updateComparisonControls();
        m_comparisonInfo->setText(tr("A/B: fields do not align; try another position."));
        return;
    }
    updateComparisonControls();
}

void MainWindow::revertComparison()
{
    if (!comparisonChanged())
        return;
    resetManualFir();
    const QJsonObject original = QJsonDocument::fromJson(m_beforeSpec->optionsJson()).object();
    const auto defs=m_settings->defs();
    for (const auto &def : defs) {
        if (def.consumer!=QLatin1String("decoder")) continue;
        if (original.contains(def.key))
            m_settings->setValue(def.key,original.value(def.key));
        else
            m_settings->reset(def.key);
    }
    m_view->setComparisonSplit(0.5);
    refreshFirControls();
    m_firQuality->setPlainText(tr("B reset to the original decoder settings."));
    m_respecTimer.stop();
    rebuildSpec();
    updateComparison();
}

void MainWindow::updateTimeLabel()
{
    const QString goTo = tr("Click to go to a time or frame (%1)").arg(QKeySequence(Qt::CTRL | Qt::Key_G).toString(QKeySequence::NativeText));
    if (!m_frame) {
        m_timeLabel->setText(QStringLiteral("--:--:--.---"));
        m_timeLabel->setToolTip(goTo);
        m_frameText.clear();
        updatePlayRate();
        return;
    }
    m_timeLabel->setText(Timeline::formatTime(m_frame->begin, m_open.rfHz));
    m_timeLabel->setToolTip(tr("RF sample %1\n%2").arg(m_frame->begin).arg(goTo));
    QString frameText;
    const double spf = m_engine->videoParams().rfSamplesPerField;
    if (m_timeline->hasIn() && spf > 0) {
        const double rel = (double(m_frame->begin) - double(m_timeline->inPoint())) / (2 * spf);
        frameText = tr("Frame %1 from in").arg(qRound64(rel));
    } else if (spf > 0) {
        frameText = tr("Frame ≈%1").arg(qRound64(double(m_frame->begin) / (2 * spf)));
    }
    if (m_frame->first)
        frameText += tr("  ·  Sync confidence %1").arg(m_frame->first->syncConf);
    if (m_frame->first && !std::isnan(m_frame->first->bPsnr))
        frameText += tr("  ·  bPSNR %1 dB").arg(m_frame->first->bPsnr, 0, 'f', 1);
    m_frameText = frameText;
    updatePlayRate();
}


void MainWindow::updateScopes()
{
    m_scopeTimer.stop();
    m_scopeClock.start();
    ScopeInput in;
    in.frame = m_frame;
    in.rgb = m_image;
    in.params = previewParams();
    m_scopes->setInput(in); // only the shown scopes compute; the others catch up when shown
}

void MainWindow::onSettingChanged(const QString &key, const QString &consumer)
{
    if (consumer == QLatin1String("decoder") && !m_manualApplying
        && key != QLatin1String("legacy_chroma_agc")
        && key != QLatin1String("crosshatch_settings")
        && key != QLatin1String("chroma_alignment_settings")
        && key != QLatin1String("luma_deringing_settings")) resetManualFir();
    if(key==QLatin1String("chroma_alignment_settings")||key==QLatin1String("luma_deringing_settings")) refreshEdgeCorrections();
    if (key==QLatin1String("crosshatch_settings")) refreshCrosshatchControls();
    if(key==QLatin1String("phase_quiet_profile")) updateProfileDefaults();
    if (SettingsPanel::isProfileMakerKey(key)) {
        refreshFirControls();
        if (!m_manualApplying && m_firQuality)
            m_firQuality->setPlainText(tr("B settings changed; A is unchanged."));
    }
    if (m_settingsPanel->profileMakerMode() && consumer == QLatin1String("decoder")) {
        // A-only is for inspection. Edits always affect B, so return to
        // the split when changing a decoder parameter from the A-only view.
        if (m_view->comparisonSplit()>=1.0) m_view->setComparisonSplit(0.5);
        // The original specification is immutable until opening a new source,
        // project or explicitly selecting another tape format/profile.
        m_view->setComparisonStatus(tr("Updating B (last decoded picture shown)"));
        updateComparisonControls();
    }
    // The preview's luma-only, 16:9 and black level also set the export's
    // (the default there; it can still be changed in the Export window).
    // Not when a project, the last session or a preset restores values: they
    // carry their own export settings.
    static const QHash<QString, QString> exportOf{
        {QStringLiteral("preview_luma_only"), QStringLiteral("export_luma_only")},
        {QStringLiteral("preview_anamorphic"), QStringLiteral("export_anamorphic")},
        {QStringLiteral("preview_black_level"), QStringLiteral("export_black_level")},
    };
    if (exportOf.contains(key) && !m_restoring && !m_settings->isApplyingMany())
        m_settings->setValue(exportOf.value(key), m_settings->value(key));
    if (key == QLatin1String("preview_anamorphic") || key == QLatin1String("preview_black_level")) {
        applyPreviewLook();
        return;
    }
    if (consumer == QLatin1String("decoder"))
        m_respecTimer.start(); // debounce: a spec rebuild re-seeks (~0.2-0.5 s)
    else if (consumer == QLatin1String("chroma") || consumer == QLatin1String("dropout")
             || key == QLatin1String("preview_luma_only") || key == QLatin1String("preview_chroma_2d")) {
        clearBeforeCache();
        updateRenderer(); // only the chroma stage re-runs on cached fields
        updateComparison();
    }
    else if (key == QLatin1String("playback_buffer_seconds"))
        m_playback->setBufferSeconds(m_settings->value(key).toDouble());
    else if (key == QLatin1String("preview_threads"))
        applyPreviewThreads();
    else if (key == QLatin1String("preview_converge_fields"))
        m_engine->setConvergeFields(m_settings->value(key).toInt());
    else if (key == QLatin1String("preview_sequential_read"))
        applyPreviewThreads();
    else if (key.startsWith(QLatin1String("frame_cache_")) && !m_restoring)
        applyFrameCache(); // at startup: once, after all are restored
}

void MainWindow::applyPreviewLook()
{
    m_view->setWidescreen(m_settings->flag(QStringLiteral("preview_anamorphic")));
    const QString black = m_settings->value(QStringLiteral("preview_black_level")).toString();
    m_view->setBlackLevel(black == QLatin1String("auto") ? 0 : black.toInt());
}

void MainWindow::applyFrameCache()
{
    PreviewEngine::CacheConfig c;
    c.disk = m_settings->value(QStringLiteral("frame_cache_mode")).toString() == QLatin1String("disk");
    c.diskDir = m_settings->value(QStringLiteral("frame_cache_dir")).toString();
    c.ramLimitBytes = qint64(m_settings->value(QStringLiteral("frame_cache_ram_mb")).toInt()) << 20;
    c.diskLimitBytes = qint64(m_settings->value(QStringLiteral("frame_cache_disk_mb")).toInt()) << 20;
    m_engine->setCacheConfig(c);
}

void MainWindow::rebuildSpec()
{
    td::SourcePtr source = m_engine->source();
    if (!source)
        return;
    if (m_specWatcher.isRunning()) {
        m_specPending = true; // rebuilt with the newest settings when it ends
        return;
    }
    SpecJob job;
    job.source = source;
    job.profile = m_open.profile;
    job.options = QJsonDocument(m_settings->changedValues(QStringLiteral("decoder"))).toJson(QJsonDocument::Compact);
    m_specWatcher.setFuture(QtConcurrent::run([job]() mutable {
        job.spec = td::Spec::create(job.source, job.profile, job.options, &job.error);
        return job;
    }));
}

void MainWindow::applySpec(const td::SpecPtr &spec, const QByteArray &options)
{
    const VideoParams p = spec->videoParams();
    m_settings->setContext(p.colorSystem, p.colorSystem.toUpper() != QLatin1String("MONOCHROME"));
    updateProfileDefaults();
    refreshFirControls();
    updateSourceModes(p);
    m_playback->stop();
    m_playback->setFrameRate(p.fieldRate > 0 ? p.fieldRate / 2 : 25);
    m_audio->setVideo(m_open.rfHz, p.fieldRate, p.rfSamplesPerField, p.is525);
    // "Applied: Sharpness = 10, Chroma AFC = Off" (what changed), or the tape profile.
    const QJsonObject before = QJsonDocument::fromJson(m_open.optionsJson).object();
    const bool profileChanged = m_engine->spec() && m_engine->spec()->profile() != spec->profile();
    // Decoding stopped (no decoder for the last profile): start again at the playhead.
    const bool restart = !m_engine->spec() && m_engine->source();
    if(crosshatchPresetOf(spec->optionsJson())==QLatin1String("pal_extreme"))
        m_engine->setDecodeThreads(1);
    m_engine->setSpec(spec);
    applyPreviewThreads();
    refreshCrosshatchControls();
    if (m_comparisonRebase || !m_beforeSpec || m_beforeSource!=m_engine->source()) {
        clearBeforeCache();
        m_beforeSource=m_engine->source();
        m_beforeSpec=spec;
        m_comparisonRebase=false;
    }
    updateRenderer();
    if (restart)
        seekTo(m_timeline->playhead());
    if (profileChanged) {
        // Another tape profile (e.g. NTSC instead of PAL) decodes other
        // fields: drop the picture of the old one, so that the frame decoded
        // with the new profile, or the "No valid fields" message when nothing
        // decodes with it, shows instead of a stale picture.
        clearPicture();
    }
    QStringList applied;
    if (profileChanged)
        applied << tr("Tape profile = %1").arg(profiles::tapeDisplayName(m_open.profile));
    const QString changes = m_settings->changeSummary(before, QJsonDocument::fromJson(options).object());
    if (!changes.isEmpty())
        applied << changes;
    const QString status = applied.isEmpty() ? tr("Decoder settings applied") : tr("Applied: %1").arg(applied.join(QStringLiteral(", ")));
    showStatus(status, 5000, QString::fromUtf8(options));
    m_open.optionsJson = options;
    updateComparison();
}

void MainWindow::applyPreviewThreads()
{
    int n = m_settings->value(QStringLiteral("preview_threads")).toInt();
    if (n <= 0)
        n = std::max(1, QThread::idealThreadCount() - 1);
    if(m_engine->spec() && crosshatchPresetOf(m_engine->spec()->optionsJson())==QLatin1String("pal_extreme"))
        n=1;
    m_engine->setDecodeThreads(n);
    m_engine->setConvergeFields(m_settings->value(QStringLiteral("preview_converge_fields")).toInt());
    const QString seq = m_settings->value(QStringLiteral("preview_sequential_read")).toString();
    m_engine->setSequentialRead(seq == QLatin1String("on") ? PreviewEngine::SequentialRead::On
                                : seq == QLatin1String("off") ? PreviewEngine::SequentialRead::Off
                                                               : PreviewEngine::SequentialRead::Auto);
}

// The capture's video parameters as the preview shows them: the active area
// moved by the Framing setting, as the chroma stage moves it, so the view's
// active-area crop and guides and the scopes follow it.
VideoParams MainWindow::previewParams() const
{
    const VideoParams vp = m_engine->videoParams();
    if (!vp.isValid() || m_settings->flag(QStringLiteral("full_frame")))
        return vp;
    return ChromaStage::withActiveAreaShift(vp, m_settings->value(QStringLiteral("active_area_shift")).toInt());
}

void MainWindow::updateRenderer()
{
    const VideoParams vp = m_engine->videoParams();
    if (!vp.isValid())
        return;
    const ChromaOptions chroma = stageoptions::chroma(*m_settings, vp, true);
    const QString corrector = m_settings->flag(QStringLiteral("dropout_in_preview")) ? stageoptions::correctorName(*m_settings)
                                                                                     : QStringLiteral("none");
    m_engine->setRenderer(std::make_shared<ChromaRenderer>(chroma, corrector, stageoptions::dropout(*m_settings)));
    watchPendingFrame();
}

ExportDialog *MainWindow::exportDialog()
{
    if (!m_exportDialog) {
        m_exportDialog = new ExportDialog(this);
        connect(m_exportDialog, &ExportDialog::viewQueueRequested, this, [this] { showJobs(); });
        connect(m_exportDialog, &ExportDialog::enqueueRequested, this, [this](ExportRange range, QString output) {
            JobsWindow *w = showJobs();
            QueueJob job;
            job.name = QFileInfo(output).fileName();
            job.output = output;
            job.spec = makeJobSpec(currentProject(), range, output);
            JobQueue queue(w->queuePath());
            QString err;
            if (queue.add(job, &err).isEmpty())
                QMessageBox::warning(this, tr("Add to job queue"), err);
            w->refresh();
        });
        connect(m_exportDialog, &ExportDialog::runningChanged, this, &MainWindow::setExporting);
    }
    return m_exportDialog;
}

void MainWindow::showExport(bool chooseFile)
{
    if (!m_engine->source() || !m_engine->spec()) {
        QMessageBox::information(this, tr("Export"), tr("Open an RF capture first."));
        return;
    }
    ExportDialog::Context ctx;
    ctx.source = m_engine->source();
    ctx.spec = m_engine->spec();
    ctx.settings = m_settings;
    ctx.tracks = m_audio->tracks();
    ctx.markers = m_timeline->markers();
    ctx.range.in = m_timeline->hasIn() ? m_timeline->inPoint() : 0;
    ctx.range.out = m_timeline->hasOut() ? m_timeline->outPoint() : 0;
    ctx.timeline = m_timeline; // the Queue export window follows in/out live
    const QFileInfo fi(m_open.path);
    ctx.suggestedBase = fi.absolutePath() + QLatin1Char('/') + fi.completeBaseName();
    QSettings s;
    const QString dir = s.value(QStringLiteral("export/dir")).toString();
    ExportDialog *d = exportDialog();
    if (!chooseFile) {
        // Queue export: the full window, output suggested in the last export folder.
        if (!d->isRunning()) {
            d->setContext(ctx);
            if (!dir.isEmpty() && QFileInfo(dir).isDir())
                d->setOutputPath(QDir(dir).filePath(QFileInfo(d->outputPath()).fileName()));
        }
        d->show();
        d->raise();
        return;
    }
    // Export: the file, then it just runs (progress dialog).
    if (d->isRunning()) {
        QMessageBox::information(this, tr("Export"), tr("An export is already running in the Queue export window."));
        d->show();
        d->raise();
        return;
    }
    const QString ext = ffmpegargs::containerFor(exportProfilesJson(), m_settings->value(QStringLiteral("export_profile")).toString(),
                                                 ctx.spec->videoParams(), m_settings->value(QStringLiteral("export_hwaccel")).toString());
    QString suggested = ctx.suggestedBase + QLatin1Char('.') + (ext.isEmpty() ? QStringLiteral("mkv") : ext);
    if (!dir.isEmpty() && QFileInfo(dir).isDir())
        suggested = QDir(dir).filePath(QFileInfo(suggested).fileName());
    const QString sext = QFileInfo(suggested).suffix();
    const QString f = QFileDialog::getSaveFileName(this, tr("Export to"), suggested,
        sext.isEmpty() ? QString() : tr("%1 files (*.%2);;All files (*)").arg(sext.toUpper(), sext));
    if (f.isEmpty())
        return;
    s.setValue(QStringLiteral("export/dir"), QFileInfo(f).absolutePath());
    quickexport::run(this, ctx, f, [this](bool running) { setExporting(running); });
}

void MainWindow::updateSourceModes(const VideoParams &p)
{
    // Link rule (plan §4.7): without a chroma TBC the "Chroma only" view has
    // nothing to show. Composite formats carry colour in the luma plane.
    if (!m_sourceGroup)
        return;
    const QList<QAction *> acts = m_sourceGroup->actions();
    if (acts.size() < 3)
        return;
    const bool chroma = p.hasChroma;
    acts[2]->setEnabled(chroma);
    acts[2]->setToolTip(chroma ? QString() : tr("This decode has no separate chroma (luma only or composite)"));
    if (!chroma && acts[2]->isChecked())
        acts[0]->trigger();
}

JobsWindow *MainWindow::showJobs()
{
    // No parent: an owned window has no taskbar button on Windows, and
    // minimizing it leaves a title-bar stub on the desktop. Deleted with the
    // main window (~MainWindow); closing the main window still quits.
    if (!m_jobs) {
        m_jobs = new JobsWindow;
        m_jobs->setAttribute(Qt::WA_QuitOnClose, false);
    }
    if (m_jobs->isMinimized())
        m_jobs->showNormal();
    else
        m_jobs->show();
    m_jobs->raise();
    m_jobs->activateWindow();
    return m_jobs;
}
