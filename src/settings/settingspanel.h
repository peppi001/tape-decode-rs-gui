// The Decode Settings dock, generated from the SettingsModel schema: a
// pinned filter row (filter text, Changed Only, copy, Reset All), one scroll
// area with the header widgets (Preset row, Source, Audio Tracks) and the
// settings groups, and a help box that follows the pointer and the keyboard
// focus. Machine-level settings are not shown (Preferences), nor the export
// settings (Export Video / Export Audio: edited in the Export window).
#pragma once

#include <QHash>
#include <QSet>
#include <QWidget>

#include "settings/rowlayout.h"
#include "settings/settingsmodel.h"

class QComboBox;
class QGridLayout;
class QLabel;
class QMenu;
class QLineEdit;
class QHBoxLayout;
class QScrollArea;
class QToolButton;
class QAction;
class QVBoxLayout;

class SettingsPanel : public QWidget
{
    Q_OBJECT
public:
    explicit SettingsPanel(SettingsModel *model, QWidget *parent = nullptr);
    // Widgets above the settings groups, in the same scroll area (Preset row,
    // Source, Audio Tracks). Hidden while the filter narrows the list.
    void setHeader(QWidget *w);
    // An icon button at the end of the filter row (e.g. Reset All to Defaults).
    void addFilterAction(QAction *action);
    void rebuild();
    void setProfileMakerMode(bool enabled);
    bool profileMakerMode() const { return m_profileMakerMode; }
    void setProfileMakerActions(QWidget *actions);
    static bool isProfileMakerKey(const QString &key);
    static QStringList profileMakerKeys();

signals:
    void profileMakerModeChanged(bool enabled);

public:
    // Expand a settings group and scroll to it (e.g. "framing"); clears the filter.
    void revealGroup(const QString &group);
    // Whether a capture is open (the Source section says what applies when not).
    void setHasCapture(bool open);
    // What "Copy as Command Line" writes besides the changed options: the tape
    // profile (built-in name or a profile file path), input format name, RF
    // rate in MHz (<= 0: unknown) and the input path. Empty values become
    // <placeholders>.
    void setCommandContext(const QString &profile, const QString &inputFormat, double rfMHz, const QString &inputPath = QString());
    // The changed settings as "Group / Label: value" lines, and as a
    // tape-decode command line (options without a CLI equivalent trail as
    // comment lines).
    QString changedSettingsText() const;
    QString commandLineText() const;
    int changedCount() const;

private:
    struct Row
    {
        QLabel *label = nullptr;
        QWidget *editor = nullptr;
        QToolButton *reset = nullptr;
        QString group;
    };
    QWidget *makeEditor(const SettingDef &d);
    void refreshValue(const QString &key);
    void refreshState();
    void applyFilter(const QString &text);
    void refreshAutoDisplay(const QString &key);
    void showHelp(const QString &key);
    void realign(); // rowlayout::align() for the current width
    void refreshReset(const QString &key);
    void refreshChangedStyle(const QString &key);
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;
    void updateChanged();
    QList<const SettingDef *> changedDefs() const;
    QMenu *makeCopyMenu(QWidget *parent) const;
    void setRowVisible(const Row &row, bool visible);

    SettingsModel *m_model;
    QComboBox *m_mode = nullptr;
    QWidget *m_profileActions = nullptr;
    QList<QWidget *> m_allModeActions;
    bool m_profileMakerMode = false;
    QWidget *m_inner = nullptr;
    QVBoxLayout *m_groupsLayout = nullptr;
    QVBoxLayout *m_headerLayout = nullptr;
    QList<QWidget *> m_headers;
    QHBoxLayout *m_filterRow = nullptr;
    QScrollArea *m_scroll = nullptr;
    QLineEdit *m_filter = nullptr;
    QLabel *m_help = nullptr;
    QString m_helpKey;
    QSet<QString> m_shownForced; // rows currently showing a forced (effective) value
    QHash<QString, Row> m_rows;
    QHash<QString, rowlayout::Section> m_groups;
    QLabel *m_noMatch = nullptr;
    QToolButton *m_changedOnly = nullptr;
    QToolButton *m_copy = nullptr;
    bool m_hasCapture = false;
    QString m_cmdProfile, m_cmdFormat, m_cmdInput;
    double m_cmdRateMHz = 0;
    bool m_updating = false;
};
