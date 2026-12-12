#pragma once

#include <QMainWindow>
#include <QPointer>
#include <QSet>
#include <QElapsedTimer>
#include <QFutureWatcher>
#include <QTimer>
#include <QJsonObject>
#include <QHash>

#include "engine/frame.h"
#include "audio/hifisource.h"
#include "engine/tdcore.h"

#include "app/updatecheck.h"

class PreviewEngine;
class AudioEngine;
class PlaybackController;
class AudioWaveform;
class QComboBox;
class SettingsModel;
class ExportDialog;
class JobsWindow;
class SettingsPanel;
class SourcePanel;
class BusySpinner;
class ElidedLabel;
class QDoubleSpinBox;
class VideoView;
class Timeline;
class QLabel;
class QActionGroup;
class QAction;
class QToolBar;
class QToolButton;
class QPushButton;
class QSlider;
class QSpinBox;
class QPlainTextEdit;
class QCheckBox;
class QMenu;
class QDockWidget;
class QTabWidget;
class ScopesPanel;

struct Project;
namespace profiles {
class PresetController;
}

struct OpenRequest
{
    QString path;
    td::InputFormat format = td::InputFormat::Flac;
    double rfHz = 40e6;
    QString profile = QStringLiteral("PAL_VHS");
    QByteArray optionsJson = "{}";
    QString sidecar;
    struct HiFi
    {
        QString path;
        HiFiParams params; // format, rate (must be > 0) and options
    };
    QVector<HiFi> hifi;    // optional HiFi RF captures (audio tracks)
};

class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    // resumeAutoSave: restore the auto-saved project beside the capture (its
    // in/out, markers, tracks, settings), as opening a file does.
    bool openCapture(const OpenRequest &request, QString *error = nullptr, bool resumeAutoSave = true);
    bool openProject(const QString &path, QString *error = nullptr);
    bool saveProject(const QString &path, QString *error = nullptr);
    // withIndex = false leaves fieldIndex empty (serialising it is slow).
    Project currentProject(bool withIndex = true) const;
    ExportDialog *exportDialog();
    // chooseFile = true: Quick Export (ask for the file, then run it with a
    // progress dialog); false: Export (the full export window; scripts use it).
    void showExport(bool chooseFile = true);
    JobsWindow *showJobs();
    QString projectPath() const { return m_projectPath; }
    PreviewEngine *engine() const { return m_engine; }
    AudioEngine *audio() const { return m_audio; }
    PlaybackController *playback() const { return m_playback; }
    bool addAudioTrack(const QString &path, QString *error = nullptr);
    // A HiFi RF capture as an audio track (params.rfHz must be set).
    bool addHiFiTrack(const QString &path, const HiFiParams &params, QString *error = nullptr);
    VideoView *view() const { return m_view; }
    Timeline *timeline() const { return m_timeline; }
    QDockWidget *settingsDock() const { return m_settingsDock; }
    SourcePanel *sourcePanel() const { return m_sourcePanel; }
    SettingsModel *settings() const { return m_settings; }
    ScopesPanel *scopes() const { return m_scopes; }
    profiles::PresetController *presets() const { return m_presets; }
    // Preferences… (machine-level settings), window-modal.
    void showPreferences();
    // Seek by RF sample and keep the timeline in sync.
    void seekTo(quint64 sample);

    // Open `path` (file chooser already done: menu, Source panel, drag and
    // drop, recent list, click in the empty picture): a project, or an RF
    // capture with the format and rate guessed from its name (Source panel)
    // and its guessed sidecar / HiFi RF audio (or `sidecar` / `hifi`).
    void openFile(const QString &path, const QString &sidecar = QString(), const QString &hifi = QString());
    void checkForUpdatesAtStart(); // weekly, if the "check_for_updates" preference is on

protected:
    void closeEvent(QCloseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;
    void changeEvent(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void buildUi();
    void buildMenus();
    // File ▸ Open: choose an RF capture or project, then openFile().
    void openFileDialog();
    // The Source panel's format or rate changed: (re)open the capture with them.
    void applySourceInput();
    // The Source panel's sidecar / HiFi field: replace or remove that track.
    void setSidecarTrack(const QString &path);
    void setHiFiTrack(const QString &path);
    void updateAudioFields();
    // Reports (once per file) audio tracks whose length differs from the RF
    // capture's, and HiFi FLACs whose header or tags disagree with the stream.
    void checkTracks();
    void onFrame(const FramePtr &frame, const QImage &image);
    void onNoSignal(quint64 from, quint64 to, bool searching);
    void onSearchGaveUp(quint64 from, quint64 to);
    // Drops the shown frame (the capture stays open): the next decoded frame,
    // or the "No valid fields" message, takes its place.
    void clearPicture();
    void resetComparison();
    void applyManualFir(bool remove = false);
    void resetManualFir();
    void setManualFirValues(double delay,double even,double odd);
    void refreshFirControls();
    QWidget *buildCrosshatchPanel();
    QWidget *buildEdgeCorrectionPanel(bool chroma);
    void refreshEdgeCorrections();
    void refreshCrosshatchControls();
    void refreshCrosshatchBand();
    void applyCrosshatchControls();
    void selectCrosshatchPreset(const QString &preset);
    void setFirEnabled(bool enabled);
    void selectPhaseQuiet(bool enabled);
    void exportFirProfile();
    void updateComparison();
    void revertComparison();
    void clearBeforeCache();
    void updateComparisonControls();
    bool comparisonCandidateReady() const;
    bool comparisonChanged() const;
    void updateTimeLabel();
    void requestSeek(quint64 sample);
    void updateScopes();
    // Builds the decoder spec for the current settings on a worker thread
    // (td::Spec::create takes ~50 ms) and applies it when done; a rebuild
    // requested meanwhile supersedes the running one (its result is dropped).
    void rebuildSpec();
    void applySpec(const td::SpecPtr &spec, const QByteArray &options);
    void updateRenderer();
    VideoParams previewParams() const;
    void updateSourceModes(const VideoParams &p);
    void applyPreviewThreads();
    // Preferences ▸ Decoded Frame Cache -> the preview engine (applies at once).
    void applyFrameCache();
    void applyPreviewLook(); // 16:9 and black level of the preview
    void scheduleAutoSave();
    bool autoSaveEnabled() const; // the "autosave_project" preference (off by default)
    void applyProjectState(const Project &p);
    void onSettingChanged(const QString &key, const QString &consumer);
    // The tape profile (built-in name or profile file) from the Source panel or a preset.
    void selectProfile(const QString &key);
    void updateProfileDefaults();
    void updateExportChoices();
    void addAudioTrackDialog();
    void addHiFiTrackDialog();
    void updatePlayRate();
    // After a change that re-renders the shown frame without a decode (no
    // busyChanged): show "Decoding…" if it takes a moment.
    void watchPendingFrame();
    void rememberSettings();
    void fillRecentMenu();
    void addRecent(const QString &path);
    // Recent files that still exist (QSettings "recent/files"), newest first.
    QStringList recentFiles() const;
    // A capture with an auto-saved project reopens as it was; otherwise it
    // opens with guessed options (a .tdproj opens as a project).
    void openRecent(const QString &path);
    void closeCapture();
    // Quick Export (Ctrl+E): the file, then straight to a progress dialog.
    void runExport();
    void setExporting(bool running);
    void seekFrames(int frames);
    void goToTimeDialog();
    void showShortcuts();
    void checkForUpdates(bool interactive);
    void showUpdate(const update::Info &info, bool interactive);
    // Enable what needs an open capture.
    void updateSourceState();
    // "<project or capture> — <profile>"; Qt appends the display name
    // ("Jonas's Tape Decode") on Linux and Windows, macOS shows it in the menu bar.
    void updateWindowTitle();
    QString profileDisplayName() const;
    // A transient message in the transport bar; its tooltip is the full text
    // and `tip` (e.g. the full path).
    void showStatus(const QString &text, int ms, const QString &tip = QString());
    // An error: a transient message, and kept behind the transport bar's warning button.
    void reportError(const QString &message);
    void showErrors();
    // Play/Pause: icon, text and tooltip for the playback state.
    void updatePlayAction();
    // The in/out readout under the timeline and the loop range.
    void updateInOut();
    void setFullScreenMode(bool on);
    void saveFrameDialog();
    void copyFrame();

    PreviewEngine *m_engine = nullptr;
    PreviewEngine *m_beforeEngine = nullptr;
    td::SourcePtr m_beforeSource;
    td::SpecPtr m_beforeSpec;
    FramePtr m_beforeFrame;
    QImage m_beforeImage;
    FramePtr m_beforeRequestedFor;
    QPushButton *m_revertComparison = nullptr;
    QLabel *m_comparisonInfo = nullptr;
    QPlainTextEdit *m_firQuality = nullptr;
    QLabel *m_firState = nullptr;
    QCheckBox *m_firEnabled = nullptr;
    QCheckBox *m_phaseQuiet = nullptr;
    QCheckBox *m_legacyAgc = nullptr;
    QWidget *m_manualBox = nullptr;
    QDoubleSpinBox *m_manualDelay = nullptr;
    QDoubleSpinBox *m_manualEven = nullptr;
    QDoubleSpinBox *m_manualOdd = nullptr;
    QSlider *m_evenSlider = nullptr;
    QSlider *m_oddSlider = nullptr;
    QByteArray m_manualBase;
    bool m_manualApplying = false;
    QWidget *m_crosshatchBox = nullptr;
    QComboBox *m_crosshatchPreset = nullptr;
    QWidget *m_crosshatchPal = nullptr;
    QWidget *m_crosshatchExtreme = nullptr;
    QWidget *m_crosshatchNtsc = nullptr;
    QComboBox *m_crosshatchBand = nullptr;
    QCheckBox *m_crosshatchBandEnabled = nullptr;
    QComboBox *m_crosshatchOrder = nullptr;
    QHash<QString,QDoubleSpinBox *> m_crosshatchGlobalControls;
    QHash<QString,QDoubleSpinBox *> m_crosshatchBandControls;
    QJsonObject m_crosshatchDraft;
    bool m_crosshatchLoading = false;
    struct EdgeControls {
        QWidget *box = nullptr;
        QCheckBox *enabled = nullptr;
        QHash<QString,QCheckBox *> flags;
        QHash<QString,QDoubleSpinBox *> numbers;
        QJsonObject defaults;
    };
    EdgeControls m_chromaCorrection, m_lumaCorrection;
    void refreshEdgeCorrection(EdgeControls &controls, const QString &key);
    void applyEdgeCorrection(EdgeControls &controls, const QString &key);
    bool m_showTooltips = false;
    QTimer m_manualTimer;
    bool m_comparisonRebase = true;
    AudioEngine *m_audio = nullptr;
    PlaybackController *m_playback = nullptr;
    AudioWaveform *m_wave = nullptr;
    QAction *m_playAction = nullptr;
    QAction *m_muteAction = nullptr;
    QMenu *m_editMenu = nullptr;         // Edit; Preferences… goes at its bottom on Linux/Windows
    QDoubleSpinBox *m_offsetMs = nullptr; // in the Source panel's Audio section
    ElidedLabel *m_playState = nullptr; // the single status text (frame info / playing / buffering)
    BusySpinner *m_spinner = nullptr;   // next to it while buffering
    SourcePanel *m_sourcePanel = nullptr;
    ElidedLabel *m_messageLabel = nullptr; // transient messages (showStatus)
    QTimer m_messageTimer;
    SettingsModel *m_settings = nullptr;
    SettingsPanel *m_settingsPanel = nullptr;
    profiles::PresetController *m_presets = nullptr; // the Preset combo and menu
    QTimer m_respecTimer;
    struct SpecJob
    {
        td::SourcePtr source;
        td::SpecPtr spec;
        QString profile;
        QByteArray options;
        QString error;
    };
    QFutureWatcher<SpecJob> m_specWatcher;
    bool m_specPending = false;   // rebuildSpec() called while one was running
    QTimer m_rememberTimer;       // coalesces "settings/last" writes
    QTimer m_scopeTimer;          // limits scope updates during playback
    QElapsedTimer m_scopeClock;
    QFutureWatcher<bool> m_autoSaveWatcher;
    QTimer m_autoSaveTimer;
    QActionGroup *m_sourceGroup = nullptr;
    JobsWindow *m_jobs = nullptr;
    ExportDialog *m_exportDialog = nullptr;
    QString m_projectPath;
    bool m_restoring = false;
    VideoView *m_view = nullptr;
    Timeline *m_timeline = nullptr;
    QDockWidget *m_settingsDock = nullptr;
    QDockWidget *m_scopesDock = nullptr;
    QDockWidget *m_timelineDock = nullptr;
    ScopesPanel *m_scopes = nullptr;
    QImage m_image;
    QToolBar *m_transport = nullptr;
    QToolBar *m_timelineBar = nullptr;
    QToolButton *m_timeLabel = nullptr; // the timecode; click: Go to
    QAction *m_timeAction = nullptr;    // its place in the transport bar (hidden without a capture)
    QLabel *m_offsetLabel = nullptr;
    QLabel *m_inOutLabel = nullptr;
    QToolButton *m_errorButton = nullptr;
    QStringList m_errors;               // "hh:mm:ss  message", newest first
    QSet<QString> m_trackWarned;        // track paths checkTracks() reported for this capture
    QAction *m_preferencesAction = nullptr;
    QAction *m_loopAction = nullptr;
    QAction *m_fullScreenAction = nullptr;
    QAction *m_exitFullScreenAction = nullptr;
    QList<QAction *> m_frameActions;    // disabled without a decoded frame
    QByteArray m_preFullScreenState;
    QRect m_preFullScreenRect;
    bool m_preFullScreenMaximized = false;
    QString m_frameText;     // frame number, sync, bPSNR of the shown frame
    QString m_bufferText;    // "Buffer N frames · decoding X fps"
    QString m_bufferingText; // "Buffering …"
    QTimer m_seekTimer;
    quint64 m_pendingSeek = 0;
    bool m_seekPending = false;
    OpenRequest m_open;
    FramePtr m_frame;
    QVector<qint64> m_playFrameTimes; // ms of recent frames shown while playing
    QElapsedTimer m_playClock;
    QString m_playText;
    QMenu *m_recentMenu = nullptr;
    QList<QAction *> m_sourceActions;  // disabled without a capture
    QList<QWidget *> m_sourceWidgets;
};
