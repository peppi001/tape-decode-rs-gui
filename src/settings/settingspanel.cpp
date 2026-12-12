#include "settings/settingspanel.h"

#include "settings/spinboxes.h"
#include "widgets/icons.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QEvent>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMenu>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSettings>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

namespace {
constexpr int kAutoIndex = 0; // nullable combos: "Auto" first

QString suffixFor(const QString &unit)
{
    if (unit.isEmpty())
        return QString();
    if (unit == QStringLiteral("%") || unit == QStringLiteral("°"))
        return unit;
    return QLatin1Char(' ') + unit;
}

QAbstractSpinBox *spinOf(QWidget *editor)
{
    return qobject_cast<QAbstractSpinBox *>(editor->property("tdgui_spin").value<QObject *>());
}

QCheckBox *autoOf(QWidget *editor)
{
    return qobject_cast<QCheckBox *>(editor->property("tdgui_auto").value<QObject *>());
}

// Not shown in the panel: hidden and machine-level settings (Preferences), and
// the export settings (groups Export Video / Export Audio), which are edited
// in the Export window.
bool shownInPanel(const SettingDef &d)
{
    return !d.hidden && !d.machine && d.group != QLatin1String("export") && d.group != QLatin1String("audio");
}
} // namespace

QStringList SettingsPanel::profileMakerKeys()
{
    return {QStringLiteral("luma_fir_eq"), QStringLiteral("legacy_chroma_agc"),
            QStringLiteral("video_custom_luma_filters"), QStringLiteral("phase_quiet_profile")};
}

bool SettingsPanel::isProfileMakerKey(const QString &key)
{
    return profileMakerKeys().contains(key);
}

SettingsPanel::SettingsPanel(SettingsModel *model, QWidget *parent) : QWidget(parent), m_model(model)
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    m_mode = new QComboBox;
    m_mode->setObjectName(QStringLiteral("profileMakerMode"));
    m_mode->addItem(tr("Profile Maker"), true);
    m_mode->addItem(tr("All Settings"), false);
    m_mode->setCurrentIndex(1);
    auto *modeRow = new QHBoxLayout;
    modeRow->setContentsMargins(6, 6, 6, 0);
    modeRow->addWidget(m_mode, 1);
    auto *helpToggle = new QToolButton;
    helpToggle->setText(tr("Help"));
    helpToggle->setCheckable(true);
    helpToggle->setChecked(QSettings().value(QStringLiteral("settingsPanel/showHelp"), false).toBool());
    modeRow->addWidget(helpToggle);
    outer->addLayout(modeRow);
    connect(m_mode, &QComboBox::currentIndexChanged, this, [this](int) {
        setProfileMakerMode(m_mode->currentData().toBool());
    });

    // --- Filter row (pinned) ---
    m_filter = new QLineEdit;
    m_filter->setPlaceholderText(tr("Filter settings…"));
    m_filter->setClearButtonEnabled(true);
    m_filter->setAccessibleName(tr("Filter settings"));
    m_filterRow = new QHBoxLayout;
    m_filterRow->setContentsMargins(6, 6, 6, 4);
    m_filterRow->setSpacing(4);
    m_filterRow->addWidget(m_filter, 1);
    m_changedOnly = new QToolButton;
    m_changedOnly->setCheckable(true);
    m_changedOnly->setChecked(QSettings().value(QStringLiteral("settingsPanel/changedOnly"), false).toBool());
    m_changedOnly->setToolTip(tr("Show only the settings that differ from their defaults (combines with the filter text)"));
    m_filterRow->addWidget(m_changedOnly);
    m_copy = new QToolButton;
    m_copy->setIcon(icons::copy());
    m_copy->setAutoRaise(true);
    m_copy->setToolTip(tr("Copy the changed settings as text or as a tape-decode command line"));
    m_copy->setAccessibleName(tr("Copy changed settings"));
    m_copy->setPopupMode(QToolButton::InstantPopup);
    m_copy->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0; }"));
    m_copy->setMenu(makeCopyMenu(m_copy));
    m_filterRow->addWidget(m_copy);
    outer->addLayout(m_filterRow);

    // --- Header widgets and groups: one scroll area ---
    m_scroll = new QScrollArea;
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    // Rows never wrap and the dock does not widen: no horizontal scrolling.
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_inner = new QWidget;
    auto *innerLayout = new QVBoxLayout(m_inner);
    // Overlay (transient) scroll bars, as on macOS, are drawn over the content:
    // keep a strip free at the right so they do not cover the spin box buttons.
    int overlayMargin = 0;
    if (m_scroll->style()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, m_scroll->verticalScrollBar()))
        overlayMargin = std::max(14, m_scroll->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, m_scroll->verticalScrollBar())) + 2;
    innerLayout->setContentsMargins(6, 0, 6 + overlayMargin, 6);
    innerLayout->setSpacing(2);
    m_headerLayout = new QVBoxLayout;
    m_headerLayout->setContentsMargins(0, 0, 0, 0);
    m_headerLayout->setSpacing(2);
    innerLayout->addLayout(m_headerLayout);
    m_groupsLayout = new QVBoxLayout;
    m_groupsLayout->setContentsMargins(0, 0, 0, 0);
    m_groupsLayout->setSpacing(2);
    innerLayout->addLayout(m_groupsLayout);
    innerLayout->addStretch(1);
    m_scroll->setWidget(m_inner);
    m_scroll->viewport()->installEventFilter(this); // resize: realign()
    outer->addWidget(m_scroll, 1);

    // --- Help box: as tall as its text (up to a cap) ---
    m_help = new QLabel;
    m_help->setWordWrap(true);
    m_help->setTextFormat(Qt::RichText);
    m_help->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_help->setMargin(6);
    m_help->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_help->setAccessibleName(tr("Setting help"));
    // The layout gives the label the height its text needs (height for width),
    // up to a cap.
    m_help->setFrameShape(QFrame::StyledPanel);
    m_help->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_help->setMaximumHeight(m_help->fontMetrics().lineSpacing() * 14 + 14);
    auto *hl = new QHBoxLayout;
    hl->setContentsMargins(6, 4, 6, 6);
    hl->addWidget(m_help);
    outer->addLayout(hl);
    // Optional fixed-height scrollable help, never a popup or resizing label.
    hl->removeWidget(m_help);
    auto *helpScroll = new QScrollArea;
    helpScroll->setWidgetResizable(true);
    helpScroll->setWidget(m_help);
    helpScroll->setFixedHeight(m_help->fontMetrics().lineSpacing()*5+20);
    m_help->setMaximumHeight(16777215); // QWidget's maximum size
    m_help->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Minimum);
    hl->addWidget(helpScroll);
    helpScroll->setVisible(helpToggle->isChecked());
    connect(helpToggle,&QToolButton::toggled,this,[helpScroll](bool on) {
        helpScroll->setVisible(on);
        QSettings().setValue(QStringLiteral("settingsPanel/showHelp"),on);
    });
    showHelp(QString());

    connect(m_filter, &QLineEdit::textChanged, this, &SettingsPanel::applyFilter);
    connect(m_changedOnly, &QToolButton::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("settingsPanel/changedOnly"), on);
        applyFilter(m_filter->text());
    });
    // Unlike refreshValue(), this also runs for edits made in the panel itself.
    connect(m_model, &SettingsModel::valueChanged, this, [this](const QString &key) {
        refreshChangedStyle(key);
        refreshReset(key);
        updateChanged();
        if (m_changedOnly->isChecked())
            applyFilter(m_filter->text());
        if (key == m_helpKey)
            showHelp(key);
    });
    connect(m_model, &SettingsModel::valueChanged, this, [this](const QString &key) {
        if (!m_updating)
            refreshValue(key);
    });
    connect(m_model, &SettingsModel::stateChanged, this, &SettingsPanel::refreshState);
    setMinimumWidth(240);
    rebuild();
}

void SettingsPanel::setHeader(QWidget *w)
{
    m_headerLayout->addWidget(w);
    m_headers << w;
    realign();
    // Help for the header rows too (their tooltips say the same; the box is
    // where the eye is).
    applyFilter(m_filter->text());
}

void SettingsPanel::addFilterAction(QAction *action)
{
    auto *b = new QToolButton;
    b->setDefaultAction(action);
    b->setAutoRaise(true);
    b->setToolButtonStyle(Qt::ToolButtonIconOnly);
    b->setAccessibleName(action->text().remove(QLatin1Char('&')));
    if (action->icon().isNull())
        b->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_filterRow->addWidget(b);
    m_allModeActions << b;
    b->setVisible(!m_profileMakerMode);
}

void SettingsPanel::setProfileMakerActions(QWidget *actions)
{
    m_profileActions = actions;
    static_cast<QVBoxLayout *>(m_inner->layout())->insertWidget(0, actions);
    actions->setVisible(m_profileMakerMode);
}

void SettingsPanel::setProfileMakerMode(bool enabled)
{
    if (m_profileMakerMode == enabled)
        return;
    m_profileMakerMode = enabled;
    m_mode->setCurrentIndex(enabled ? 0 : 1);
    m_filter->clear();
    m_filter->setVisible(!enabled);
    m_changedOnly->setChecked(false);
    for (QWidget *w : m_allModeActions)
        w->setVisible(!enabled);
    m_copy->setVisible(!enabled);
    m_changedOnly->setVisible(!enabled);
    if (m_profileActions)
        m_profileActions->setVisible(enabled);
    applyFilter(m_filter->text());
    emit profileMakerModeChanged(enabled);
}

void SettingsPanel::rebuild()
{
    while (QLayoutItem *it = m_groupsLayout->takeAt(0)) {
        delete it->widget();
        delete it;
    }
    m_rows.clear();
    m_groups.clear();
    for (const QString &group : m_model->groups()) {
        bool any = false;
        for (const auto &d : m_model->defs())
            any |= d.group == group && shownInPanel(d);
        if (!any)
            continue;
        const bool expanded = !group.startsWith(QLatin1String("profile_"));
        rowlayout::Section sec = rowlayout::makeSection(SettingsModel::groupLabel(group),
                                                        QStringLiteral("settingsPanel/expanded/") + group, expanded);
        for (const auto &d : m_model->defs()) {
            if (d.group != group || !shownInPanel(d))
                continue;
            QWidget *editor = makeEditor(d);
            // The description goes to the help box (no tooltip repeating it over the rows below).
            QWidget *focusTarget = spinOf(editor) ? static_cast<QWidget *>(spinOf(editor)) : editor;
            QLabel *label = rowlayout::makeLabel(d.label, focusTarget);
            // Always present (rows keep their layout), enabled only for a changed
            // value; reachable with Tab when enabled.
            QToolButton *reset = rowlayout::accessoryButton();
            reset->setIcon(icons::revert());
            reset->setEnabled(false);
            QSizePolicy rp = reset->sizePolicy();
            rp.setRetainSizeWhenHidden(true);
            reset->setSizePolicy(rp);
            reset->setAccessibleName(tr("Reset %1").arg(d.label));
            connect(reset, &QToolButton::clicked, this, [this, key = d.key] { m_model->reset(key); });
            for (QWidget *w : QList<QWidget *>{label, editor, reset}) {
                w->setProperty("tdgui_key", d.key);
                w->installEventFilter(this);
                for (QWidget *c : w->findChildren<QWidget *>()) {
                    c->setProperty("tdgui_key", d.key);
                    c->installEventFilter(this);
                }
            }
            rowlayout::addRow(sec.grid, label, editor, reset);
            m_rows.insert(d.key, Row{label, editor, reset, group});
            refreshValue(d.key);
        }
        m_groupsLayout->addWidget(sec.box);
        m_groups.insert(group, sec);
    }
    m_noMatch = new QLabel;
    m_noMatch->setForegroundRole(QPalette::PlaceholderText);
    m_noMatch->setMargin(8);
    m_noMatch->setWordWrap(true);
    m_noMatch->hide();
    m_groupsLayout->addWidget(m_noMatch);
    realign();
    refreshState();
    updateChanged();
}

QWidget *SettingsPanel::makeEditor(const SettingDef &d)
{
    const QString key = d.key;
    if (d.type == QLatin1String("bool") && !d.nullable) {
        auto *cb = new QCheckBox;
        const bool invert = d.invert;
        connect(cb, &QCheckBox::toggled, this, [this, key, invert](bool on) {
            if (m_updating)
                return;
            m_updating = true;
            m_model->setValue(key, on != invert);
            m_updating = false;
        });
        return cb;
    }
    if (d.type == QLatin1String("enum") || (d.type == QLatin1String("bool") && d.nullable)) {
        auto *combo = new QComboBox;
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        combo->setMinimumContentsLength(6);
        QStringList choices = d.choices, labels = d.choiceLabels;
        if (d.type == QLatin1String("bool")) {
            choices = {QStringLiteral("true"), QStringLiteral("false")};
            labels = {tr("On"), tr("Off")};
        }
        if (d.nullable)
            combo->addItem(tr("Auto"), QString());
        for (int i = 0; i < choices.size(); ++i)
            combo->addItem(labels.value(i, choices[i]), choices[i]);
        const bool isBool = d.type == QLatin1String("bool");
        connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, key, combo, isBool](int) {
            if (m_updating)
                return;
            const QString v = combo->currentData().toString();
            m_updating = true;
            if (v.isEmpty())
                m_model->setValue(key, QJsonValue());
            else if (isBool)
                m_model->setValue(key, v == QLatin1String("true"));
            else
                m_model->setValue(key, v);
            m_updating = false;
        });
        return combo;
    }
    if (d.type == QLatin1String("int") || d.type == QLatin1String("float")) {
        auto *w = new QWidget;
        auto *h = new QHBoxLayout(w);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(4);
        QCheckBox *autoBox = nullptr;
        const bool off = SettingsModel::nullMeansOff(d.key);
        if (d.nullable) {
            // "Auto": ticked = the tape profile's value (shown greyed in the
            // spin box). For options whose null means "not applied" the box
            // reads "On" instead: ticked = applied.
            autoBox = new QCheckBox(off ? tr("On") : tr("Auto"));
            autoBox->setProperty("tdgui_inverted", off);
            autoBox->setAccessibleName(off ? tr("%1 on").arg(d.label) : tr("%1 automatic").arg(d.label));
            h->addWidget(autoBox);
        }
        QAbstractSpinBox *spin;
        const bool isInt = d.type == QLatin1String("int");
        if (isInt) {
            auto *s = new QSpinBox;
            s->setRange(d.hasRange ? int(d.min) : -1000000, d.hasRange ? int(d.max) : 1000000);
            if (d.step > 0)
                s->setSingleStep(int(d.step));
            s->setSuffix(suffixFor(d.unit));
            spin = s;
        } else {
            auto *s = new TrimmedDoubleSpinBox;
            s->setDecimals(TrimmedDoubleSpinBox::decimalsFor(d.step > 0 ? d.step : 0.001, 4));
            s->setRange(d.hasRange ? d.min : -1e9, d.hasRange ? d.max : 1e9);
            s->setSingleStep(d.step > 0 ? d.step : 0.01);
            s->setSuffix(suffixFor(d.unit));
            spin = s;
        }
        spin->setKeyboardTracking(false);
        spin->setMinimumWidth(fontMetrics().averageCharWidth() * 9);
        spin->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        spin->setAccessibleName(d.label);
        h->addWidget(spin, 1);
        QToolButton *presets = nullptr;
        if (d.key == QLatin1String("notch")) {
            // Typical notch frequencies: the tape profile's HiFi audio carriers.
            presets = new QToolButton;
            presets->setArrowType(Qt::DownArrow);
            presets->setAutoRaise(true);
            presets->setToolTip(tr("Pick a frequency: the HiFi audio carriers of the tape profile"));
            presets->setAccessibleName(tr("RF notch frequencies"));
            presets->setPopupMode(QToolButton::InstantPopup);
            presets->setStyleSheet(QStringLiteral("QToolButton::menu-indicator { image: none; width: 0; }"));
            presets->setFocusPolicy(Qt::TabFocus);
            presets->setMenu(new QMenu(presets));
            h->addWidget(presets);
        }
        auto commit = [this, key, spin, autoBox, isInt] {
            if (m_updating)
                return;
            m_updating = true;
            if (autoBox && autoBox->isChecked() != autoBox->property("tdgui_inverted").toBool()) {
                m_model->setValue(key, QJsonValue());
            } else {
                if (!spin->specialValueText().isEmpty()) {
                    // It showed "Auto" (no profile value): start from 0 within the range.
                    spin->setSpecialValueText(QString());
                    if (auto *s = qobject_cast<QSpinBox *>(spin))
                        s->setValue(std::clamp(0, s->minimum(), s->maximum()));
                    else if (auto *ds = qobject_cast<QDoubleSpinBox *>(spin))
                        ds->setValue(std::clamp(0.0, ds->minimum(), ds->maximum()));
                }
                if (isInt)
                    m_model->setValue(key, static_cast<QSpinBox *>(spin)->value());
                else
                    m_model->setValue(key, static_cast<QDoubleSpinBox *>(spin)->value());
            }
            m_updating = false;
            refreshValue(key);
        };
        if (isInt)
            connect(static_cast<QSpinBox *>(spin), qOverload<int>(&QSpinBox::valueChanged), this, commit);
        else
            connect(static_cast<QDoubleSpinBox *>(spin), qOverload<double>(&QDoubleSpinBox::valueChanged), this, commit);
        if (autoBox)
            connect(autoBox, &QCheckBox::toggled, this, commit);
        if (presets) {
            QMenu *menu = presets->menu();
            connect(menu, &QMenu::aboutToShow, this, [this, menu, key] {
                menu->clear();
                const QJsonArray carriers = m_model->profileDefault(QStringLiteral("fm_audio_carriers_mhz")).toArray();
                const QStringList names{tr("HiFi audio left carrier"), tr("HiFi audio right carrier")};
                for (int i = 0; i < carriers.size(); ++i) {
                    const double mhz = carriers[i].toDouble();
                    menu->addAction(tr("%1 — %2 MHz").arg(names.value(i, tr("HiFi audio carrier"))).arg(mhz, 0, 'g', 6), this,
                                    [this, key, mhz] { m_model->setValue(key, mhz); });
                }
                if (carriers.isEmpty())
                    menu->addAction(tr("The tape profile has no HiFi audio carriers"))->setEnabled(false);
                menu->addSeparator();
                menu->addAction(tr("Off (No Notch)"), this, [this, key] { m_model->setValue(key, QJsonValue()); });
            });
        }
        w->setProperty("tdgui_spin", QVariant::fromValue<QObject *>(spin));
        w->setProperty("tdgui_auto", QVariant::fromValue<QObject *>(autoBox));
        w->setFocusProxy(autoBox ? static_cast<QWidget *>(autoBox) : spin);
        return w;
    }
    auto *le = new QLineEdit;
    le->setMinimumWidth(fontMetrics().averageCharWidth() * 8);
    le->setClearButtonEnabled(d.nullable);
    const bool nullable = d.nullable;
    connect(le, &QLineEdit::editingFinished, this, [this, key, le, nullable] {
        if (m_updating)
            return;
        m_updating = true;
        // A nullable text: empty = Auto (the profile's value, shown as the placeholder).
        if (nullable && le->text().trimmed().isEmpty())
            m_model->setValue(key, QJsonValue());
        else
            m_model->setValue(key, le->text());
        m_updating = false;
    });
    return le;
}

void SettingsPanel::refreshValue(const QString &key)
{
    auto it = m_rows.find(key);
    if (it == m_rows.end())
        return;
    const SettingDef *d = m_model->def(key);
    const QJsonValue v = m_model->effectiveValue(key);
    const bool wasUpdating = m_updating;
    m_updating = true;
    QWidget *e = it->editor;
    if (auto *cb = qobject_cast<QCheckBox *>(e)) {
        cb->setChecked(v.toBool() != (d && d->invert));
    } else if (auto *combo = qobject_cast<QComboBox *>(e)) {
        QString s;
        if (v.isBool())
            s = v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        else if (!v.isNull() && !v.isUndefined())
            s = v.toVariant().toString();
        const int idx = combo->findData(s);
        combo->setCurrentIndex(idx >= 0 ? idx : kAutoIndex);
    } else if (auto *le = qobject_cast<QLineEdit *>(e)) {
        le->setText(v.toVariant().toString());
    } else if (QAbstractSpinBox *spin = spinOf(e)) {
        QCheckBox *autoBox = autoOf(e);
        const bool isAuto = v.isNull() || v.isUndefined();
        if (autoBox) {
            autoBox->setChecked(isAuto != autoBox->property("tdgui_inverted").toBool());
            spin->setEnabled(!isAuto);
        }
        if (!isAuto) {
            spin->setSpecialValueText(QString());
            if (auto *s = qobject_cast<QSpinBox *>(spin))
                s->setValue(v.toInt());
            else if (auto *ds = qobject_cast<QDoubleSpinBox *>(spin))
                ds->setValue(v.toDouble());
        }
    }
    refreshAutoDisplay(key);
    refreshChangedStyle(key);
    refreshReset(key);
    if (key == m_helpKey)
        showHelp(key);
    m_updating = wasUpdating;
}

void SettingsPanel::refreshChangedStyle(const QString &key)
{
    auto it = m_rows.find(key);
    if (it == m_rows.end())
        return;
    // Changed from the default: a bold label in the accent colour.
    const bool changed = !m_model->isDefault(key);
    QFont f = it->label->font();
    f.setBold(changed);
    it->label->setFont(f);
    QPalette pal = palette();
    if (changed)
        pal.setColor(QPalette::WindowText, palette().color(QPalette::Highlight));
    it->label->setPalette(pal);
}

void SettingsPanel::setRowVisible(const Row &row, bool visible)
{
    row.label->setVisible(visible);
    row.editor->setVisible(visible);
    // The reset button shows only for a changed value (its place is kept
    // while the row shows; a hidden row takes no room).
    QSizePolicy rp = row.reset->sizePolicy();
    rp.setRetainSizeWhenHidden(visible);
    row.reset->setSizePolicy(rp);
    row.reset->setVisible(visible && row.reset->isEnabled());
}

void SettingsPanel::refreshState()
{
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        const bool enabled = m_model->isEnabled(it.key());
        it->editor->setEnabled(enabled);
        it->label->setEnabled(enabled);
        const QString reason = m_model->disabledReason(it.key());
        it->label->setToolTip(!enabled ? reason : QString());
        if (auto *combo = qobject_cast<QComboBox *>(it->editor)) {
            const QStringList allowed = m_model->allowedChoices(it.key());
            auto *model = qobject_cast<QStandardItemModel *>(combo->model());
            auto *view = qobject_cast<QListView *>(combo->view());
            for (int i = 0; i < combo->count(); ++i) {
                const QString v = combo->itemData(i).toString();
                const bool ok = allowed.isEmpty() || v.isEmpty() || allowed.contains(v);
                if (model && model->item(i))
                    model->item(i)->setEnabled(ok);
                if (view)
                    view->setRowHidden(i, !ok);
            }
        }
        // Disabling the row re-enabled an "Auto" spin box: keep it greyed.
        if (QAbstractSpinBox *spin = spinOf(it->editor))
            if (QCheckBox *autoBox = autoOf(it->editor))
                spin->setEnabled(enabled && autoBox->isChecked() == autoBox->property("tdgui_inverted").toBool());
        refreshAutoDisplay(it.key());
    }
    // Forced settings show the effective value; ones no longer forced return to the user's.
    QSet<QString> forcedNow;
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it)
        if (m_model->isForced(it.key()))
            forcedNow.insert(it.key());
    const QSet<QString> changed = forcedNow | m_shownForced;
    m_shownForced = forcedNow;
    for (const QString &k : changed)
        refreshValue(k);
    applyFilter(m_filter->text());
    if (!m_helpKey.isEmpty())
        showHelp(m_helpKey);
}

void SettingsPanel::applyFilter(const QString &text)
{
    // Match label, key and group title first; the help text only when nothing else matches.
    auto matches = [&](const QString &key, const Row &row, bool useHelp) {
        const SettingDef *d = m_model->def(key);
        if (m_profileMakerMode && (!isProfileMakerKey(key) || m_profileActions))
            return false;
        if (m_changedOnly->isChecked() && m_model->isDefault(key))
            return false;
        if (text.isEmpty())
            return true;
        if (d->label.contains(text, Qt::CaseInsensitive) || d->key.contains(text, Qt::CaseInsensitive)
            || SettingsModel::groupLabel(row.group).contains(text, Qt::CaseInsensitive))
            return true;
        return useHelp && d->help.contains(text, Qt::CaseInsensitive);
    };
    bool any = false;
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it)
        any |= m_model->isVisible(it.key()) && matches(it.key(), *it, false);
    const bool useHelp = !any;
    const bool narrowed = !text.isEmpty() || m_changedOnly->isChecked();
    QSet<QString> groupsWithMatches;
    int shown = 0;
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        const bool visible = matches(it.key(), *it, useHelp) && m_model->isVisible(it.key());
        setRowVisible(*it, visible);
        if (visible) {
            groupsWithMatches.insert(it->group);
            ++shown;
        }
    }
    for (auto it = m_groups.begin(); it != m_groups.end(); ++it) {
        if (!narrowed && !m_profileMakerMode) {
            // Back to the user's expanded/collapsed state.
            it->box->setVisible(true);
            it->body->setVisible(it->header->isChecked());
            it->header->setArrowType(it->header->isChecked() ? Qt::DownArrow : Qt::RightArrow);
        } else {
            const bool has = groupsWithMatches.contains(it.key());
            it->box->setVisible(has);
            it->body->setVisible(has);
            it->header->setArrowType(has ? Qt::DownArrow : Qt::RightArrow);
        }
    }
    // The Preset row, Source and Audio Tracks are not settings to filter.
    for (QWidget *h : std::as_const(m_headers))
        h->setVisible(!narrowed);
    m_noMatch->setText(m_changedOnly->isChecked() && text.isEmpty() ? tr("No settings differ from their defaults.")
                                                                     : tr("No settings match."));
    m_noMatch->setVisible(!m_profileMakerMode && narrowed && shown == 0);
}

QList<const SettingDef *> SettingsPanel::changedDefs() const
{
    QList<const SettingDef *> out;
    for (const SettingDef &d : m_model->defs())
        if (shownInPanel(d) && !m_model->isDefault(d.key))
            out << &d;
    return out;
}

int SettingsPanel::changedCount() const
{
    return int(changedDefs().size());
}

void SettingsPanel::updateChanged()
{
    const QList<const SettingDef *> changed = changedDefs();
    m_changedOnly->setText(tr("Changed Only (%1)").arg(changed.size()));
    m_changedOnly->setAccessibleName(tr("Show changed settings only, %n changed", nullptr, int(changed.size())));
    // Group headers count their changed settings: "Sync & Time Base (2)".
    QHash<QString, int> perGroup;
    for (const SettingDef *d : changed)
        ++perGroup[d->group];
    for (auto it = m_groups.begin(); it != m_groups.end(); ++it) {
        const int n = perGroup.value(it.key());
        const QString title = SettingsModel::groupLabel(it.key());
        QString text = n > 0 ? QStringLiteral("%1 (%2)").arg(title).arg(n) : title;
        it->header->setText(text.replace(QLatin1Char('&'), QStringLiteral("&&"))); // not a mnemonic
        it->header->setAccessibleName(n > 0 ? tr("%1, %n changed", nullptr, n).arg(title) : title);
    }
}

QString SettingsPanel::changedSettingsText() const
{
    QStringList lines;
    for (const SettingDef *d : changedDefs())
        lines << QStringLiteral("%1 / %2: %3").arg(SettingsModel::groupLabel(d->group), d->label,
                                                   SettingsModel::valueText(*d, m_model->value(d->key)));
    return lines.join(QLatin1Char('\n'));
}

void SettingsPanel::setCommandContext(const QString &profile, const QString &inputFormat, double rfMHz, const QString &inputPath)
{
    m_cmdProfile = profile;
    m_cmdFormat = inputFormat;
    m_cmdRateMHz = rfMHz;
    m_cmdInput = inputPath;
}

QString SettingsPanel::commandLineText() const
{
    auto quote = [](const QString &s) {
        static const QRegularExpression safe(QStringLiteral("^[A-Za-z0-9_./:=,+@%-]+$"));
        if (safe.match(s).hasMatch())
            return s;
        QString q = s;
        q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        return QLatin1Char('\'') + q + QLatin1Char('\'');
    };
    QStringList args{QStringLiteral("tape-decode decode")};
    // Profile: a built-in name or a file path.
    QStringList comments;
    if (m_cmdProfile.isEmpty())
        args << QStringLiteral("--profile <profile>");
    else if (m_cmdProfile.contains(QLatin1Char('/')) || m_cmdProfile.contains(QLatin1Char('\\')))
        args << QStringLiteral("--profile-file ") + quote(m_cmdProfile);
    else
        args << QStringLiteral("--profile ") + quote(m_cmdProfile);
    const SettingDef *fmtDef = m_model->def(QStringLiteral("input_format"));
    const SettingDef *freqDef = m_model->def(QStringLiteral("frequency"));
    QString fmt = m_cmdFormat;
    if (fmt.isEmpty() && fmtDef && !m_model->isDefault(fmtDef->key))
        fmt = m_model->value(fmtDef->key).toString();
    args << QStringLiteral("--input-format ") + (fmt.isEmpty() ? QStringLiteral("<format>") : fmt);
    double mhz = m_cmdRateMHz;
    if (mhz <= 0 && freqDef && !m_model->isDefault(freqDef->key))
        mhz = m_model->value(freqDef->key).toDouble();
    args << QStringLiteral("--frequency ") + (mhz > 0 ? QString::number(mhz, 'g', 10) : QStringLiteral("<MHz>"));
    for (const SettingDef &d : m_model->defs()) {
        if (m_model->isDefault(d.key) || d.key == QLatin1String("input_format") || d.key == QLatin1String("frequency"))
            continue;
        const QJsonValue v = m_model->value(d.key);
        if (d.consumer == QLatin1String("source") || d.machine)
            continue;
        if (d.profileParam) {
            comments << tr("%1 / %2 = %3: a tape profile parameter, no tape-decode option (set it in a --profile-file)")
                            .arg(SettingsModel::groupLabel(d.group), d.label, SettingsModel::valueText(d, v));
            continue;
        }
        if (d.consumer != QLatin1String("decoder")) {
            if (!d.hidden)
                comments << tr("%1 / %2 = %3: GUI setting, no tape-decode option")
                                .arg(SettingsModel::groupLabel(d.group), d.label, SettingsModel::valueText(d, v));
            continue;
        }
        if (d.key == QLatin1String("skip_chroma")) {
            comments << tr("%1: tape-decode skips chroma when --chroma-out is left out").arg(d.label);
            continue;
        }
        if (d.key==QLatin1String("phase_quiet_profile")) {
            comments << tr("Phase Quiet: export the resolved tape profile JSON and use --profile-file");
            continue;
        }
        if (d.key==QLatin1String("crosshatch_settings") || d.key==QLatin1String("chroma_alignment_settings") || d.key==QLatin1String("luma_deringing_settings")) {
            comments << tr("%1: GUI-native post-TBC correction; save a GUI preset").arg(d.label);
            continue;
        }
        const QString flag = !d.cliFlag.isEmpty() ? d.cliFlag : QStringLiteral("--") + QString(d.key).replace(QLatin1Char('_'), QLatin1Char('-'));
        if (v.isNull() || v.isUndefined())
            continue; // "Auto" is the CLI default
        if (v.isBool()) {
            if (d.nullable)
                args << flag + (v.toBool() ? QStringLiteral("=true") : QStringLiteral("=false")); // require_equals
            else if (v.toBool())
                args << flag;
            else
                comments << tr("%1 / %2 = %3: no way to set this on the command line")
                                .arg(SettingsModel::groupLabel(d.group), d.label, SettingsModel::valueText(d, v));
            continue;
        }
        if (v.isArray()) {
            QStringList parts;
            for (const QJsonValue &e : v.toArray())
                parts << e.toVariant().toString();
            args << flag + QLatin1Char(' ') + quote(parts.join(QLatin1Char(',')));
            continue;
        }
        const QString val = v.isDouble() ? QString::number(v.toDouble(), 'g', 10) : v.toVariant().toString();
        args << (val.startsWith(QLatin1Char('-')) ? flag + QLatin1Char('=') + val : flag + QLatin1Char(' ') + quote(val));
    }
    args << QStringLiteral("--luma-out <luma.tbc> --chroma-out <chroma.tbc> --metadata-out <metadata.db>");
    args << (m_cmdInput.isEmpty() ? QStringLiteral("<input>") : quote(m_cmdInput));
    QString out = args.join(QStringLiteral(" \\\n  "));
    for (const QString &c : comments)
        out += QStringLiteral("\n# ") + c;
    return out;
}

QMenu *SettingsPanel::makeCopyMenu(QWidget *parent) const
{
    auto *menu = new QMenu(parent);
    auto *self = const_cast<SettingsPanel *>(this);
    QAction *text = menu->addAction(tr("Copy Changed Settings"), self,
                                    [self] { QApplication::clipboard()->setText(self->changedSettingsText()); });
    QAction *cmd = menu->addAction(tr("Copy as Command Line"), self,
                                   [self] { QApplication::clipboard()->setText(self->commandLineText()); });
    connect(menu, &QMenu::aboutToShow, menu, [self, text] { text->setEnabled(self->changedCount() > 0); });
    Q_UNUSED(cmd);
    return menu;
}

void SettingsPanel::setHasCapture(bool open)
{
    m_hasCapture = open;
}

void SettingsPanel::changeEvent(QEvent *event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && m_help) {
        showHelp(m_helpKey);
        for (auto it = m_rows.begin(); it != m_rows.end(); ++it)
            refreshChangedStyle(it.key());
    }
}

void SettingsPanel::refreshReset(const QString &key)
{
    auto it = m_rows.find(key);
    const SettingDef *d = m_model->def(key);
    if (it == m_rows.end() || !it->reset || !d)
        return;
    const bool isDefault = m_model->isDefault(key);
    it->reset->setEnabled(!isDefault);
    it->reset->setVisible(!isDefault && !it->label->isHidden());
    it->reset->setToolTip(isDefault ? tr("At the default")
                                    : tr("Reset to the default (%1)").arg(SettingsModel::valueText(*d, d->def)));
}

void SettingsPanel::revealGroup(const QString &group)
{
    setProfileMakerMode(false);
    m_filter->clear();
    m_changedOnly->setChecked(false);
    auto it = m_groups.find(group);
    if (it == m_groups.end())
        return;
    it->header->setChecked(true);
    m_scroll->ensureWidgetVisible(it->box, 0, 0);
}

// What "Auto" stands for: the profile's value, greyed, in the disabled spin
// box (so unticking "Auto" starts from it), or in the "Auto (…)" combo entry.
void SettingsPanel::refreshAutoDisplay(const QString &key)
{
    auto it = m_rows.find(key);
    const SettingDef *d = m_model->def(key);
    if (it == m_rows.end() || !d || !d->nullable)
        return;
    const QJsonValue v = m_model->value(key);
    const bool isAuto = v.isNull() || v.isUndefined();
    QJsonValue shown = m_model->profileDefault(key);
    if (key == QLatin1String("notch") && !shown.isDouble()) {
        const QJsonArray carriers = m_model->profileDefault(QStringLiteral("fm_audio_carriers_mhz")).toArray();
        if (!carriers.isEmpty())
            shown = carriers.first();
    } else if (key == QLatin1String("frequency")) {
        shown = 40.0;
    }
    const bool known = !shown.isNull() && !shown.isUndefined();
    const bool wasUpdating = m_updating;
    m_updating = true;
    if (auto *combo = qobject_cast<QComboBox *>(it->editor)) {
        combo->setItemText(kAutoIndex, known ? tr("Auto (%1)").arg(SettingsModel::valueText(*d, shown)) : tr("Auto"));
        combo->setItemData(kAutoIndex, known ? tr("The tape profile's value: %1").arg(SettingsModel::valueText(*d, shown))
                                             : tr("The tape profile's value"),
                           Qt::ToolTipRole);
    } else if (auto *le = qobject_cast<QLineEdit *>(it->editor)) {
        le->setPlaceholderText(known ? tr("Auto: %1").arg(shown.toVariant().toString()) : tr("Auto"));
        le->setToolTip(known ? tr("The tape profile's value: %1").arg(shown.toVariant().toString()) : QString());
    } else if (QAbstractSpinBox *spin = spinOf(it->editor)) {
        if (isAuto) {
            // Greyed: the value "Auto" stands for, or the word when the profile has none.
            if (shown.isDouble()) {
                spin->setSpecialValueText(QString());
                if (auto *s = qobject_cast<QSpinBox *>(spin))
                    s->setValue(int(std::lround(shown.toDouble())));
                else if (auto *ds = qobject_cast<QDoubleSpinBox *>(spin))
                    ds->setValue(shown.toDouble());
            } else {
                // Nothing to show: the "Auto" box says it all.
                spin->setSpecialValueText(SettingsModel::nullMeansOff(key) ? tr("Off") : tr("Auto"));
                if (auto *s = qobject_cast<QSpinBox *>(spin))
                    s->setValue(s->minimum());
                else if (auto *ds = qobject_cast<QDoubleSpinBox *>(spin))
                    ds->setValue(ds->minimum());
            }
        }
        spin->setVisible(!(isAuto && !shown.isDouble()));
        if (QCheckBox *box = autoOf(it->editor))
            box->setToolTip(SettingsModel::nullMeansOff(key) ? tr("Apply this filter")
                            : known ? tr("Use the tape profile's value (%1)").arg(SettingsModel::valueText(*d, shown))
                                    : tr("Use the tape profile's value"));
    }
    m_updating = wasUpdating;
}

void SettingsPanel::showHelp(const QString &key)
{
    m_helpKey = key;
    const SettingDef *d = key.isEmpty() ? nullptr : m_model->def(key);
    const QString dim = m_help->palette().color(QPalette::PlaceholderText).name();
    if (!d) {
        m_help->setText(QStringLiteral("<span style='color: %1'>%2</span>")
                            .arg(dim, tr("Point at a setting, or move to it with Tab, to see what it does.")));
        return;
    }
    QString text = QStringLiteral("<b>%1</b> <span style='color: %4'>%2</span><br>%3")
                       .arg(d->label.toHtmlEscaped(), d->key, d->help.toHtmlEscaped(), dim);
    if (!m_model->isDefault(key))
        text += QStringLiteral("<br><span style='color: %1'>%2</span>")
                    .arg(dim, tr("Changed. Default: %1.").arg(SettingsModel::valueText(*d, d->def).toHtmlEscaped()));
    if (!m_model->isEnabled(key) && !m_model->disabledReason(key).isEmpty())
        text += QStringLiteral("<br><i>%1</i>").arg(tr("Unavailable: %1").arg(m_model->disabledReason(key).toHtmlEscaped()));
    m_help->setText(text);
}

void SettingsPanel::realign()
{
    const QMargins m = m_inner->layout()->contentsMargins();
    rowlayout::align(m_inner, m_scroll->viewport()->width() - m.left() - m.right());
}

bool SettingsPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_scroll->viewport()) {
        if (event->type() == QEvent::Resize)
            realign();
        return QWidget::eventFilter(watched, event);
    }
    if (event->type() == QEvent::Enter || event->type() == QEvent::FocusIn) {
        const QString key = watched->property("tdgui_key").toString();
        if (!key.isEmpty())
            showHelp(key);
    } else if (event->type() == QEvent::Leave) {
        // Back to the setting that has the keyboard focus, if any.
        if (QWidget *f = QApplication::focusWidget(); f && isAncestorOf(f)) {
            const QString key = f->property("tdgui_key").toString();
            if (!key.isEmpty() && key != m_helpKey)
                showHelp(key);
        }
    }
    return QWidget::eventFilter(watched, event);
}
