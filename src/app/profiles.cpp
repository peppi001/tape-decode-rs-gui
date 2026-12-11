#include "app/profiles.h"

#include <QAction>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMenu>
#include <QMessageBox>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include "app/portable.h"
#include <QUrl>

#include <algorithm>

#include "settings/settingsmodel.h"

namespace profiles {

// --- Tape profiles ---

namespace {
struct SystemDef
{
    const char *prefix;
    const char *label;
};
// Display order.
const SystemDef kSystems[] = {
    {"PAL", "PAL"},           {"NTSC", "NTSC"},        {"SECAM", "SECAM"},       {"MESECAM", "MESECAM"},
    {"MPAL", "PAL-M"},        {"NLINHA", "PAL-N"},     {"405", "405-line"},      {"819", "819-line"},
};

struct FormatDef
{
    const char *token;
    const char *label;
};
const FormatDef kFormats[] = {
    {"VHS", "VHS"},           {"SVHS", "S-VHS"},       {"VIDEO8", "Video8"},     {"HI8", "Hi8"},
    {"BETAMAX", "Betamax"},   {"SUPERBETA", "SuperBeta"}, {"UMATIC", "U-matic"}, {"VIDEO2000", "Video 2000"},
    {"VCR", "VCR"},           {"EIAJ", "EIAJ"},        {"VHD", "VHD"},           {"TYPEB", "1\" Type B"},
    {"TYPEC", "1\" Type C"},  {"QUADRUPLEX", "Quadruplex"},
};

// Variants after the format token, in list order.
struct VariantDef
{
    const char *token;
    const char *suffix;
};
const VariantDef kVariants[] = {
    {"HIFI", " HiFi"}, {"ET", " ET"}, {"SP", " SP"}, {"HI", " (High Band)"}, {"LP", " (LP)"}, {"EP", " (EP)"}, {"VP", " (VP)"},
};

QString titleCase(const QString &token)
{
    QString s = token.toLower();
    if (!s.isEmpty())
        s[0] = s[0].toUpper();
    return s;
}
} // namespace

bool isProfileFile(const QString &key)
{
    return key.contains(QLatin1Char('/')) || key.contains(QLatin1Char('\\')) || key.endsWith(QLatin1String(".json"), Qt::CaseInsensitive);
}

TapeInfo describe(const QString &id)
{
    TapeInfo t;
    t.id = id;
    const QStringList parts = id.split(QLatin1Char('_'), Qt::SkipEmptyParts);
    if (parts.size() < 2) {
        t.system = QObject::tr("Other");
        t.systemRank = 1000;
        t.format = t.family = id;
        t.formatRank = 1000;
        return t;
    }
    bool sysKnown = false;
    t.systemRank = 100;
    t.system = parts[0];
    for (int i = 0; i < int(std::size(kSystems)); ++i)
        if (parts[0].compare(QLatin1String(kSystems[i].prefix), Qt::CaseInsensitive) == 0) {
            t.system = QString::fromUtf8(kSystems[i].label);
            t.systemRank = i;
            sysKnown = true;
        }
    bool fmtKnown = false;
    t.family = titleCase(parts[1]);
    t.formatRank = 100 * 100;
    for (int i = 0; i < int(std::size(kFormats)); ++i)
        if (parts[1].compare(QLatin1String(kFormats[i].token), Qt::CaseInsensitive) == 0) {
            t.family = QString::fromUtf8(kFormats[i].label);
            t.formatRank = i * 100;
            fmtKnown = true;
        }
    t.format = t.family;
    for (int p = 2; p < parts.size(); ++p) {
        bool found = false;
        for (int v = 0; v < int(std::size(kVariants)); ++v)
            if (parts[p].compare(QLatin1String(kVariants[v].token), Qt::CaseInsensitive) == 0) {
                t.format += QString::fromUtf8(kVariants[v].suffix);
                t.formatRank += v + 1;
                found = true;
            }
        if (!found) {
            t.format += QLatin1Char(' ') + parts[p];
            t.formatRank += 50;
            fmtKnown = false;
        }
    }
    t.known = sysKnown && fmtKnown;
    return t;
}

QString tapeDisplayName(const QString &key)
{
    if (key.isEmpty())
        return QString();
    if (isProfileFile(key))
        return QFileInfo(key).fileName();
    const TapeInfo t = describe(key);
    return t.system == QObject::tr("Other") ? t.format : QStringLiteral("%1 %2").arg(t.system, t.format);
}

QStringList systems(const QStringList &ids)
{
    QVector<TapeInfo> all;
    for (const QString &id : ids)
        all << describe(id);
    std::stable_sort(all.begin(), all.end(), [](const TapeInfo &a, const TapeInfo &b) {
        return a.systemRank != b.systemRank ? a.systemRank < b.systemRank : a.system < b.system;
    });
    QStringList out;
    for (const TapeInfo &t : all)
        if (!out.contains(t.system))
            out << t.system;
    return out;
}

QVector<TapeInfo> formats(const QString &system, const QStringList &ids)
{
    QVector<TapeInfo> out;
    for (const QString &id : ids) {
        const TapeInfo t = describe(id);
        if (t.system == system)
            out << t;
    }
    std::stable_sort(out.begin(), out.end(), [](const TapeInfo &a, const TapeInfo &b) {
        return a.formatRank != b.formatRank ? a.formatRank < b.formatRank : a.format < b.format;
    });
    return out;
}

QString pickForSystem(const QString &system, const QString &currentId, const QStringList &ids, QString *note)
{
    if (note)
        note->clear();
    const QVector<TapeInfo> list = formats(system, ids);
    if (list.isEmpty())
        return QString();
    const TapeInfo cur = describe(currentId);
    const bool hasCurrent = !currentId.isEmpty() && !isProfileFile(currentId);
    auto found = [&](const TapeInfo &t) {
        if (note && hasCurrent && t.format != cur.format)
            *note = QObject::tr("%1 does not exist for %2: %3 instead.").arg(cur.format, system, t.format);
        return t.id;
    };
    if (hasCurrent) {
        for (const TapeInfo &t : list)
            if (t.format == cur.format)
                return t.id;
        for (const TapeInfo &t : list)
            if (t.family == cur.family)
                return found(t);
    }
    for (const TapeInfo &t : list)
        if (t.format == QLatin1String("VHS"))
            return found(t);
    return found(list.first());
}

// --- Presets ---

QString presetDir()
{
    return portable::presetDir();
}

QString presetPath(const QString &name)
{
    QString safe = name;
    safe.replace(QRegularExpression(QStringLiteral(R"([\\/:*?"<>|])")), QStringLiteral("_"));
    return presetDir() + QLatin1Char('/') + safe + QStringLiteral(".tdpreset");
}

bool loadPresetFile(const QString &path, Preset *out, QString *error)
{
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        if (error)
            *error = in.errorString();
        return false;
    }
    const QJsonObject o = QJsonDocument::fromJson(in.readAll()).object();
    if (o.value("tdpreset").toInt() != 1) {
        if (error)
            *error = QObject::tr("%1 is not a preset file.").arg(QDir::toNativeSeparators(path));
        return false;
    }
    out->name = QFileInfo(path).completeBaseName();
    out->base = o.value("profile").toString();
    out->settings = o.value("settings").toObject();
    out->path = path;
    return true;
}

bool savePresetFile(const QString &path, const Preset &p, QString *error)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    const QJsonObject o{{"tdpreset", 1}, {"profile", p.base}, {"settings", p.settings}};
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(QJsonDocument(o).toJson()) < 0 || !out.commit()) {
        if (error)
            *error = out.errorString();
        return false;
    }
    return true;
}

QVector<Preset> presets()
{
    QVector<Preset> out;
    const QDir dir(presetDir());
    for (const QFileInfo &fi : dir.entryInfoList({QStringLiteral("*.tdpreset")}, QDir::Files, QDir::Name | QDir::IgnoreCase)) {
        Preset p;
        if (loadPresetFile(fi.absoluteFilePath(), &p, nullptr))
            out << p;
    }
    return out;
}

bool findPreset(const QString &name, Preset *out)
{
    if (name.isEmpty())
        return false;
    for (const Preset &p : presets())
        if (p.name == name) {
            *out = p;
            return true;
        }
    return false;
}

QString legacyPresetName(const QString &key)
{
    return key.startsWith(QLatin1String("user:")) ? key.mid(5) : QString();
}

// --- PresetController ---

bool vhsDecodeParamsToSettings(const QJsonObject &file, const SettingsModel &model, QJsonObject *settings,
                               QStringList *ignored, QString *error)
{
    const bool wrapped = file.contains(QStringLiteral("rf_params")) || file.contains(QStringLiteral("sys_params"));
    QJsonObject sections[2];
    const QString names[2] = {QStringLiteral("rf_params"), QStringLiteral("sys_params")};
    for (int i = 0; i < 2; ++i) {
        const QJsonValue v = wrapped ? file.value(names[i]) : (i == 0 ? QJsonValue(file) : QJsonValue());
        if (!v.isObject() && !v.isUndefined() && !v.isNull()) {
            if (error)
                *error = QObject::tr("\"%1\" is not an object.").arg(names[i]);
            return false;
        }
        sections[i] = v.toObject();
    }
    QJsonObject out;
    // Every profile setting not in the file: the tape profile's value.
    for (const SettingDef &d : model.defs())
        if (d.profileParam)
            out.insert(d.key, QJsonValue());
    // vhs-decode's null ("not used") as the value that does the same here.
    static const QSet<QString> nullIsOne{QStringLiteral("nonlinear_scaling_1"), QStringLiteral("nonlinear_scaling_2")};
    static const QSet<QString> nullIsZero{
        QStringLiteral("nonlinear_static_factor"), QStringLiteral("nonlinear_bandpass_upper"),
        QStringLiteral("nonlinear_logistic_rate"), QStringLiteral("nonlinear_deviation"),
        QStringLiteral("burst_abs_ref"),           QStringLiteral("chroma_conversion_lo"),
        QStringLiteral("chroma_carrier_mult"),     QStringLiteral("video_bpf_high"),
        QStringLiteral("video_rf_peak_gain"),      QStringLiteral("boost_bpf_high"),
        QStringLiteral("fm_audio_channel_0_freq"), QStringLiteral("video_eq_loband_corner"),
    };
    QStringList skipped;
    for (int i = 0; i < 2; ++i) {
        const QString prefix = i == 0 ? QString() : QStringLiteral("sys_params.");
        for (auto it = sections[i].begin(); it != sections[i].end(); ++it) {
            const QString key = it.key();
            const QJsonValue v = it.value();
            if (key == QLatin1String("video_eq")) {
                // {"loband": {"corner", "transition", "order_limit"}} or null.
                if (v.isNull()) {
                    out.insert(QStringLiteral("video_eq_loband_corner"), 0.0);
                    continue;
                }
                const QJsonObject lo = v.toObject().value(QStringLiteral("loband")).toObject();
                if (lo.isEmpty()) {
                    skipped << prefix + key;
                    continue;
                }
                for (auto l = lo.begin(); l != lo.end(); ++l) {
                    const QString k = QStringLiteral("video_eq_loband_") + l.key();
                    if (model.def(k) && l.value().isDouble())
                        out.insert(k, l.value());
                    else
                        skipped << prefix + key + QLatin1Char('.') + l.key();
                }
                continue;
            }
            const SettingDef *d = model.def(key);
            if (!d || !d->profileParam) {
                skipped << prefix + key;
                continue;
            }
            if (key == QLatin1String("video_custom_luma_filters")) {
                if (v.isArray())
                    out.insert(key, QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact)));
                else if (v.isNull())
                    out.insert(key, QStringLiteral("[]"));
                else
                    skipped << prefix + key;
                continue;
            }
            if (key == QLatin1String("chroma_rotation")) {
                const QJsonArray a = v.toArray();
                if (v.isNull())
                    out.insert(key, QStringLiteral("none"));
                else if (a.size() == 2 && a[0].isDouble() && a[1].isDouble())
                    out.insert(key, QStringLiteral("%1, %2").arg(a[0].toInteger()).arg(a[1].toInteger()));
                else
                    skipped << prefix + key;
                continue;
            }
            if (v.isNull()) {
                if (nullIsOne.contains(key))
                    out.insert(key, 1.0);
                else if (nullIsZero.contains(key))
                    out.insert(key, d->type == QLatin1String("int") ? QJsonValue(0) : QJsonValue(0.0));
                else
                    skipped << prefix + key;
                continue;
            }
            if (d->type == QLatin1String("bool") ? !v.isBool() : !v.isDouble()) {
                skipped << prefix + key;
                continue;
            }
            out.insert(key, d->type == QLatin1String("int") ? QJsonValue(v.toInteger()) : v);
        }
    }
    if (settings)
        *settings = out;
    if (ignored)
        *ignored = skipped;
    return true;
}

namespace {
constexpr int kNameRole = Qt::UserRole;
constexpr int kKindRole = Qt::UserRole + 1;
enum Kind { KindDefault = 1, KindPreset, KindLoad };
} // namespace

PresetController::PresetController(SettingsModel *model, QWidget *window) : QObject(window), m_model(model), m_window(window)
{
    m_combo = new QComboBox;
    m_combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_combo->setMinimumContentsLength(6);
    m_combo->setMaxVisibleItems(25);
    m_combo->setToolTip(tr("Preset: a tape profile and changed settings saved under a name. Default = no changed settings. "
                           "Save, export and manage presets in the Preset menu."));
    m_combo->setAccessibleName(tr("Preset"));
    connect(m_combo, qOverload<int>(&QComboBox::activated), this, [this](int i) {
        const int kind = m_combo->itemData(i, kKindRole).toInt();
        const QString name = m_combo->itemData(i, kNameRole).toString();
        if (kind == KindLoad) {
            updateState(); // back to the current entry
            loadFromFile();
        } else if (kind == KindDefault || kind == KindPreset) {
            selectPreset(name);
        }
    });

    auto add = [this](const QString &text, auto slot) {
        auto *a = new QAction(text, this);
        connect(a, &QAction::triggered, this, slot);
        return a;
    };
    m_save = add(tr("Save Preset"), &PresetController::savePreset);
    m_save->setToolTip(tr("Save the current settings and tape profile into the selected preset (Default: as a new preset)"));
    m_saveAs = add(tr("Save Preset As…"), &PresetController::savePresetAs);
    m_delete = add(tr("Delete Preset…"), &PresetController::deletePreset);
    m_revert = add(tr("Revert to Saved"), &PresetController::revertToSaved);
    m_resetAll = add(tr("Reset All to Defaults"), &PresetController::resetAllToDefaults);
    m_resetAll->setToolTip(tr("Reset every decode, preview and export setting to its default (tape profile, source, audio "
                              "tracks and Preferences are kept)"));
    m_load = add(tr("Load Preset from File…"), &PresetController::loadFromFile);
    m_export = add(tr("Export Preset to File…"), &PresetController::exportToFile);
    m_importVhs = add(tr("Import vhs-decode Parameters…"), &PresetController::importVhsDecodeParams);
    m_importVhs->setToolTip(tr("Set the Profile settings from a vhs-decode parameters file (its rf_params and "
                               "sys_params); the tape profile is kept"));
    m_folder = add(tr("Show Presets Folder"), &PresetController::showFolder);

    connect(m_model, &SettingsModel::valueChanged, this, [this](const QString &key) {
        if (!m_model->isMachine(key))
            updateState();
    });
    refill();
}

void PresetController::populateMenu(QMenu *menu) const
{
    menu->addAction(m_save);
    menu->addAction(m_saveAs);
    menu->addAction(m_delete);
    menu->addSeparator();
    menu->addAction(m_revert);
    menu->addAction(m_resetAll);
    menu->addSeparator();
    menu->addAction(m_load);
    menu->addAction(m_export);
    menu->addAction(m_importVhs);
    menu->addAction(m_folder);
}

QString PresetController::displayName() const
{
    const QString n = m_name.isEmpty() ? tr("Default") : m_name;
    return m_modified ? tr("%1 (Modified)").arg(n) : n;
}

bool PresetController::isModified() const
{
    return m_modified;
}

void PresetController::setTapeProfile(const QString &key)
{
    if (m_tape == key)
        return;
    m_tape = key;
    updateState();
}

void PresetController::restore(const QString &legacyProfileKey)
{
    QSettings s;
    QString name = s.value(QStringLiteral("preset/last")).toString();
    if (!s.contains(QStringLiteral("preset/last")))
        name = legacyPresetName(legacyProfileKey);
    Preset p;
    setCurrent(findPreset(name, &p) ? name : QString());
}

QJsonObject PresetController::normalized(const QJsonObject &settings) const
{
    QJsonObject out;
    const QJsonObject current = SettingsModel::migratedValues(settings); // as setValues() applies them
    for (auto it = current.begin(); it != current.end(); ++it) {
        const SettingDef *d = m_model->def(it.key());
        if (d && !d->machine && it.value() != d->def)
            out.insert(it.key(), it.value());
    }
    return out;
}

void PresetController::setCurrent(const QString &name)
{
    m_name = name;
    m_saved = Preset();
    if (!name.isEmpty() && !findPreset(name, &m_saved))
        m_name.clear();
    QSettings().setValue(QStringLiteral("preset/last"), m_name);
    refill();
}

void PresetController::refill()
{
    QSignalBlocker b(m_combo);
    m_combo->clear();
    m_combo->addItem(tr("Default"));
    m_combo->setItemData(0, QString(), kNameRole);
    m_combo->setItemData(0, KindDefault, kKindRole);
    m_combo->setItemData(0, tr("No changed settings"), Qt::ToolTipRole);
    const QVector<Preset> list = presets();
    if (!list.isEmpty())
        m_combo->insertSeparator(m_combo->count());
    for (const Preset &p : list) {
        m_combo->addItem(p.name);
        const int i = m_combo->count() - 1;
        m_combo->setItemData(i, p.name, kNameRole);
        m_combo->setItemData(i, KindPreset, kKindRole);
        m_combo->setItemData(i,
                             tr("%1\nTape profile: %2\n%n changed setting(s)", nullptr, int(normalized(p.settings).size()))
                                 .arg(QDir::toNativeSeparators(p.path), p.base.isEmpty() ? tr("Not set") : p.base),
                             Qt::ToolTipRole);
    }
    m_combo->insertSeparator(m_combo->count());
    m_combo->addItem(tr("Load Preset from File…"));
    m_combo->setItemData(m_combo->count() - 1, KindLoad, kKindRole);
    updateState();
}

void PresetController::updateState()
{
    const QJsonObject current = m_model->presetValues();
    bool modified;
    if (m_name.isEmpty())
        modified = !current.isEmpty();
    else
        modified = normalized(m_saved.settings) != current || (!m_saved.base.isEmpty() && m_saved.base != m_tape);
    const bool changed = modified != m_modified;
    m_modified = modified;
    QSignalBlocker b(m_combo);
    int sel = 0;
    for (int i = 0; i < m_combo->count(); ++i) {
        const int kind = m_combo->itemData(i, kKindRole).toInt();
        const QString name = m_combo->itemData(i, kNameRole).toString();
        if (kind == KindDefault || kind == KindPreset) {
            const bool isCurrent = name == m_name;
            const QString base = kind == KindDefault ? tr("Default") : name;
            m_combo->setItemText(i, isCurrent && m_modified ? tr("%1 (Modified)").arg(base) : base);
            if (isCurrent)
                sel = i;
        }
    }
    m_combo->setCurrentIndex(sel);
    m_save->setEnabled(!m_name.isEmpty() ? m_modified : true);
    m_delete->setEnabled(!m_name.isEmpty());
    m_revert->setEnabled(m_modified);
    m_resetAll->setEnabled(!current.isEmpty());
    m_save->setText(m_name.isEmpty() ? tr("Save Preset…") : tr("Save Preset “%1”").arg(m_name));
    m_delete->setText(m_name.isEmpty() ? tr("Delete Preset…") : tr("Delete Preset “%1”…").arg(m_name));
    if (changed)
        emit stateChanged();
}

void PresetController::selectPreset(const QString &name)
{
    if (name.isEmpty()) {
        setCurrent(QString());
        m_model->resetAll();
        emit message(tr("Preset: Default (all settings at their defaults)"));
        emit stateChanged();
        return;
    }
    Preset p;
    if (!findPreset(name, &p)) {
        refill();
        emit message(tr("Preset “%1” not found").arg(name));
        return;
    }
    m_model->resetAll();
    m_model->setValues(normalized(p.settings));
    setCurrent(name);
    if (!p.base.isEmpty() && p.base != m_tape)
        emit tapeProfileRequested(p.base);
    const int n = int(normalized(p.settings).size());
    emit message(tr("Preset “%1” applied: %n changed setting(s)", nullptr, n).arg(name));
    emit stateChanged();
}

bool PresetController::writeCurrent(const QString &path, const QString &name, QString *error)
{
    Preset p;
    p.name = name;
    p.base = m_tape;
    p.settings = m_model->presetValues();
    return savePresetFile(path, p, error);
}

void PresetController::savePreset()
{
    if (m_name.isEmpty()) {
        savePresetAs();
        return;
    }
    QString err;
    if (!writeCurrent(presetPath(m_name), m_name, &err)) {
        QMessageBox::warning(m_window, tr("Save Preset"), err);
        return;
    }
    setCurrent(m_name);
    emit message(tr("Saved preset “%1”").arg(m_name));
    emit stateChanged();
}

void PresetController::savePresetAs()
{
    bool ok = false;
    const QString suggestion = m_name.isEmpty() ? tapeDisplayName(m_tape) : m_name;
    const QString name = QInputDialog::getText(m_window, tr("Save Preset As"),
                                               tr("Save the tape profile (%1) and the %n changed setting(s) as a preset named:",
                                                  nullptr, int(m_model->presetValues().size()))
                                                   .arg(tapeDisplayName(m_tape)),
                                               QLineEdit::Normal, suggestion, &ok)
                             .trimmed();
    if (!ok || name.isEmpty())
        return;
    if (QFileInfo::exists(presetPath(name))
        && QMessageBox::question(m_window, tr("Save Preset As"), tr("Replace the preset “%1”?").arg(name)) != QMessageBox::Yes)
        return;
    QString err;
    if (!writeCurrent(presetPath(name), name, &err)) {
        QMessageBox::warning(m_window, tr("Save Preset As"), err);
        return;
    }
    setCurrent(QFileInfo(presetPath(name)).completeBaseName());
    emit message(tr("Saved preset “%1”").arg(m_name));
    emit stateChanged();
}

void PresetController::deletePreset()
{
    if (m_name.isEmpty())
        return;
    if (QMessageBox::question(m_window, tr("Delete Preset"),
                              tr("Delete the preset “%1”?\nThe current settings stay as they are.").arg(m_name))
        != QMessageBox::Yes)
        return;
    QFile::remove(m_saved.path.isEmpty() ? presetPath(m_name) : m_saved.path);
    const QString old = m_name;
    setCurrent(QString());
    emit message(tr("Deleted preset “%1”").arg(old));
    emit stateChanged();
}

void PresetController::revertToSaved()
{
    selectPreset(m_name);
}

void PresetController::resetAllToDefaults()
{
    const int n = int(m_model->presetValues().size());
    if (n == 0)
        return;
    if (QMessageBox::question(m_window, tr("Reset All to Defaults"),
                              tr("Reset %n changed setting(s) to the defaults?\nThe tape profile, source, audio tracks and "
                                 "Preferences are kept.", nullptr, n),
                              QMessageBox::Reset | QMessageBox::Cancel, QMessageBox::Reset)
        != QMessageBox::Reset)
        return;
    m_model->resetAll();
    emit message(tr("Reset %n setting(s) to the defaults", nullptr, n));
}

void PresetController::loadFromFile()
{
    QDir().mkpath(presetDir());
    const QString f = QFileDialog::getOpenFileName(m_window, tr("Load Preset from File"), presetDir(), tr("Presets (*.tdpreset)"));
    if (f.isEmpty())
        return;
    Preset p;
    QString err;
    if (!loadPresetFile(f, &p, &err)) {
        QMessageBox::warning(m_window, tr("Load Preset from File"), err);
        return;
    }
    // A file from elsewhere joins the presets (under a free name).
    if (QFileInfo(f).absoluteDir() != QDir(presetDir())) {
        QString name = p.name;
        for (int n = 2; QFileInfo::exists(presetPath(name)); ++n) {
            Preset existing;
            if (loadPresetFile(presetPath(name), &existing, nullptr) && existing.base == p.base
                && normalized(existing.settings) == normalized(p.settings))
                break; // the same preset is already there
            name = QStringLiteral("%1 %2").arg(p.name).arg(n);
        }
        p.name = name;
        if (!QFileInfo::exists(presetPath(name)) && !savePresetFile(presetPath(name), p, &err)) {
            QMessageBox::warning(m_window, tr("Load Preset from File"), err);
            return;
        }
        p.name = QFileInfo(presetPath(name)).completeBaseName();
    }
    refill();
    selectPreset(p.name);
}

void PresetController::importVhsDecodeParams()
{
    const QString title = tr("Import vhs-decode Parameters");
    const QString dir = QSettings().value(QStringLiteral("preset/vhsParamsDir"), QDir::homePath()).toString();
    const QString f = QFileDialog::getOpenFileName(m_window, title, dir, tr("JSON files (*.json);;All files (*)"));
    if (f.isEmpty())
        return;
    QSettings().setValue(QStringLiteral("preset/vhsParamsDir"), QFileInfo(f).absolutePath());
    QFile file(f);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(m_window, title, tr("Cannot open %1: %2").arg(QDir::toNativeSeparators(f), file.errorString()));
        return;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &pe);
    QJsonObject settings;
    QStringList ignored;
    QString err = doc.isObject() ? QString() : tr("Not a JSON object: %1").arg(pe.errorString());
    if (!doc.isObject() || !vhsDecodeParamsToSettings(doc.object(), *m_model, &settings, &ignored, &err)) {
        QMessageBox::warning(m_window, title, err);
        return;
    }
    m_model->setValues(settings);
    int n = 0;
    for (auto it = settings.begin(); it != settings.end(); ++it)
        n += !it.value().isNull();
    emit message(tr("Imported %n setting(s) from %1", nullptr, n).arg(QFileInfo(f).fileName()));
    if (!ignored.isEmpty())
        QMessageBox::information(m_window, title,
                                 tr("These parameters have no setting here and were left out:\n\n%1").arg(ignored.join(QStringLiteral(", "))));
}

void PresetController::exportToFile()
{
    const QString dir = QSettings().value(QStringLiteral("preset/exportDir"), QDir::homePath()).toString();
    const QString base = m_name.isEmpty() ? tapeDisplayName(m_tape) : m_name;
    QString f = QFileDialog::getSaveFileName(m_window, tr("Export Preset to File"), QDir(dir).filePath(base + QStringLiteral(".tdpreset")),
                                             tr("Presets (*.tdpreset)"));
    if (f.isEmpty())
        return;
    if (!f.endsWith(QLatin1String(".tdpreset")))
        f += QStringLiteral(".tdpreset");
    QSettings().setValue(QStringLiteral("preset/exportDir"), QFileInfo(f).absolutePath());
    QString err;
    if (!writeCurrent(f, QFileInfo(f).completeBaseName(), &err)) {
        QMessageBox::warning(m_window, tr("Export Preset to File"), err);
        return;
    }
    emit message(tr("Exported the preset to %1").arg(QDir::toNativeSeparators(f)));
}

void PresetController::showFolder()
{
    QDir().mkpath(presetDir());
    QDesktopServices::openUrl(QUrl::fromLocalFile(presetDir()));
}

} // namespace profiles
