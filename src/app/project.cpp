#include "app/project.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include "app/portable.h"

#include "audio/audioengine.h"

static QString relOrAbs(const QString &path, const QString &baseDir)
{
    if (path.isEmpty() || baseDir.isEmpty())
        return path;
    const QString rel = QDir(baseDir).relativeFilePath(path);
    return rel.startsWith(QLatin1String("..")) ? QFileInfo(path).absoluteFilePath() : rel;
}

static QString resolve(const QString &path, const QString &baseDir)
{
    if (path.isEmpty() || QFileInfo(path).isAbsolute())
        return path;
    return QDir(baseDir).absoluteFilePath(path);
}

QJsonObject Project::toJson() const
{
    QJsonObject o;
    o["tdproj"] = 1;
    o["rf"] = QJsonObject{{"path", rfPath}, {"format", format}, {"rate_hz", rfHz}};
    o["profile"] = profile;
    o["settings"] = settings;
    QJsonArray t;
    for (const auto &tr : tracks) {
        QJsonObject j{{"kind", tr.isHiFi() ? QStringLiteral("hifi") : QStringLiteral("sidecar")},
                      {"path", tr.path}, {"title", tr.title}, {"language", tr.language}, {"enabled", tr.enabled},
                      {"offset_seconds", tr.offsetSeconds}};
        if (tr.isHiFi())
            j["hifi"] = QJsonObject{{"format", tr.hifiFormat}, {"rate_hz", tr.hifiRateHz}, {"options", tr.hifiOptions}};
        t.append(j);
    }
    o["audio_tracks"] = t;
    QJsonObject io;
    if (hasIn)
        io["in"] = double(in);
    if (hasOut)
        io["out"] = double(out);
    o["range"] = io;
    QJsonArray m;
    for (quint64 v : markers)
        m.append(double(v));
    o["markers"] = m;
    o["playhead"] = double(playhead);
    if (!fieldIndex.isEmpty())
        o["field_index"] = QJsonDocument::fromJson(fieldIndex).object();
    return o;
}

Project Project::fromJson(const QJsonObject &o, const QString &baseDir)
{
    Project p;
    const QJsonObject rf = o["rf"].toObject();
    p.rfPath = resolve(rf["path"].toString(), baseDir);
    p.format = rf["format"].toString();
    p.rfHz = rf["rate_hz"].toDouble(40e6);
    p.profile = o["profile"].toString();
    p.settings = o["settings"].toObject();
    for (const auto &v : o["audio_tracks"].toArray()) {
        const QJsonObject t = v.toObject();
        ProjectTrack tr;
        tr.kind = t["kind"].toString(QStringLiteral("sidecar")) == QLatin1String("hifi") ? QStringLiteral("hifi") : QStringLiteral("sidecar");
        if (tr.isHiFi()) {
            const QJsonObject h = t["hifi"].toObject();
            tr.hifiFormat = h["format"].toString();
            tr.hifiRateHz = h["rate_hz"].toDouble();
            tr.hifiOptions = h["options"].toObject();
        }
        tr.path = resolve(t["path"].toString(), baseDir);
        tr.title = t["title"].toString();
        tr.language = t["language"].toString();
        tr.enabled = t["enabled"].toBool(true);
        tr.offsetSeconds = t["offset_seconds"].toDouble();
        p.tracks.push_back(tr);
    }
    const QJsonObject io = o["range"].toObject();
    p.hasIn = io.contains("in");
    p.hasOut = io.contains("out");
    p.in = quint64(io["in"].toDouble());
    p.out = quint64(io["out"].toDouble());
    for (const auto &v : o["markers"].toArray())
        p.markers.push_back(quint64(v.toDouble()));
    p.playhead = quint64(o["playhead"].toDouble());
    if (o.contains("field_index"))
        p.fieldIndex = QJsonDocument(o["field_index"].toObject()).toJson(QJsonDocument::Compact);
    return p;
}

ProjectTrack ProjectTrack::fromAudioTrack(const AudioTrack &t)
{
    ProjectTrack p;
    p.kind = t.isHiFi() ? QStringLiteral("hifi") : QStringLiteral("sidecar");
    p.path = t.path;
    p.title = t.title;
    p.language = t.language;
    p.enabled = t.enabled;
    p.offsetSeconds = t.offsetSeconds;
    if (t.isHiFi()) {
        p.hifiFormat = td::formatName(t.hifi.format);
        p.hifiRateHz = t.hifi.rfHz;
        p.hifiOptions = t.hifi.options;
    }
    return p;
}

bool ProjectTrack::toAudioTrack(AudioTrack *out, QString *error) const
{
    AudioTrack t;
    t.kind = isHiFi() ? AudioTrackKind::HiFi : AudioTrackKind::Sidecar;
    t.path = path;
    t.title = title;
    t.language = language;
    t.enabled = enabled;
    t.offsetSeconds = offsetSeconds;
    if (isHiFi()) {
        if (!td::formatFromName(hifiFormat, &t.hifi.format)) {
            if (error)
                *error = QStringLiteral("unknown HiFi RF format \"%1\"").arg(hifiFormat);
            return false;
        }
        t.hifi.rfHz = hifiRateHz;
        t.hifi.options = hifiOptions;
    }
    *out = t;
    return true;
}

bool Project::save(const QString &path, QString *error) const
{
    Project copy = *this;
    const QString base = QFileInfo(path).absolutePath();
    copy.rfPath = relOrAbs(rfPath, base);
    for (auto &t : copy.tracks)
        t.path = relOrAbs(t.path, base);
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        if (error)
            *error = f.errorString();
        return false;
    }
    f.write(QJsonDocument(copy.toJson()).toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        if (error)
            *error = f.errorString();
        return false;
    }
    return true;
}

bool Project::load(const QString &path, Project *out, QString *error)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = f.errorString();
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!doc.isObject() || doc.object()["tdproj"].toInt() != 1) {
        if (error)
            *error = pe.error != QJsonParseError::NoError ? pe.errorString() : QStringLiteral("not a .tdproj file");
        return false;
    }
    *out = fromJson(doc.object(), QFileInfo(path).absolutePath());
    return true;
}

QString Project::autoSavePath(const QString &rfPath)
{
    const QFileInfo fi(rfPath);
    const QString beside = fi.absolutePath() + QLatin1Char('/') + fi.completeBaseName() + QStringLiteral(".tdproj");
    if (QFileInfo(fi.absolutePath()).isWritable())
        return beside;
    const QString dir = portable::dataDir() + QStringLiteral("/projects");
    QDir().mkpath(dir);
    const QByteArray h = QCryptographicHash::hash(fi.absoluteFilePath().toUtf8(), QCryptographicHash::Sha1).toHex().left(12);
    return dir + QLatin1Char('/') + fi.completeBaseName() + QLatin1Char('-') + QString::fromLatin1(h) + QStringLiteral(".tdproj");
}
