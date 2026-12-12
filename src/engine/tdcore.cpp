#include "engine/tdcore.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <cmath>

#include "tdgui_core.h"

namespace td {

namespace {

QString takeString(char *s)
{
    if (!s)
        return {};
    QString out = QString::fromUtf8(s);
    td_string_free(s);
    return out;
}

QByteArray takeBytes(char *s)
{
    if (!s)
        return {};
    QByteArray out(s);
    td_string_free(s);
    return out;
}

FieldPtr convertField(td_field *f)
{
    auto d = std::make_shared<FieldData>();
    const td_field_meta info = td_field_info(f);
    d->fileLoc = info.file_loc;
    d->seqNo = int(info.seq_no);
    d->isFirstField = info.is_first_field;
    d->isDuplicateField = info.is_duplicate_field;
    d->syncConf = int(info.sync_conf);
    d->fieldPhaseId = int(info.field_phase_id);
    d->burstStartLine = int(info.burst_start_line);
    d->decodeFaults = info.decode_faults;
    d->bPsnr = info.b_psnr;
    d->wSnr = info.w_snr;
    size_t len = 0;
    const uint16_t *luma = td_field_luma(f, &len);
    if (luma && len) {
        d->luma.resize(int(len));
        memcpy(d->luma.data(), luma, len * sizeof(uint16_t));
    }
    const uint16_t *chroma = td_field_chroma(f, &len);
    if (chroma && len) {
        d->chroma.resize(int(len));
        memcpy(d->chroma.data(), chroma, len * sizeof(uint16_t));
    }
    d->dropouts.reserve(int(info.dropout_count));
    for (size_t i = 0; i < info.dropout_count; ++i) {
        uint32_t line = 0, sx = 0, ex = 0;
        if (td_field_dropouts(f, i, &line, &sx, &ex))
            d->dropouts.push_back({int(line), int(sx), int(ex)});
    }
    d->infoJson = takeBytes(td_field_info_json(f));
    td_field_free(f);
    return d;
}

td_input_format toC(InputFormat f)
{
    switch (f) {
    case InputFormat::U8: return TD_FORMAT_U8;
    case InputFormat::S8: return TD_FORMAT_S8;
    case InputFormat::S16LE: return TD_FORMAT_S16LE;
    case InputFormat::U16LE: return TD_FORMAT_U16LE;
    case InputFormat::F32LE: return TD_FORMAT_F32LE;
    case InputFormat::Flac: return TD_FORMAT_FLAC;
    }
    return TD_FORMAT_S16LE;
}

InputFormat fromC(td_input_format f)
{
    switch (f) {
    case TD_FORMAT_U8: return InputFormat::U8;
    case TD_FORMAT_S8: return InputFormat::S8;
    case TD_FORMAT_S16LE: return InputFormat::S16LE;
    case TD_FORMAT_U16LE: return InputFormat::U16LE;
    case TD_FORMAT_F32LE: return InputFormat::F32LE;
    case TD_FORMAT_FLAC: return InputFormat::Flac;
    }
    return InputFormat::S16LE;
}

} // namespace

QString formatName(InputFormat fmt)
{
    switch (fmt) {
    case InputFormat::U8: return QStringLiteral("u8");
    case InputFormat::S8: return QStringLiteral("s8");
    case InputFormat::S16LE: return QStringLiteral("s16le");
    case InputFormat::U16LE: return QStringLiteral("u16le");
    case InputFormat::F32LE: return QStringLiteral("f32le");
    case InputFormat::Flac: return QStringLiteral("flac");
    }
    return {};
}

bool formatFromName(const QString &name, InputFormat *fmt)
{
    for (auto f : {InputFormat::U8, InputFormat::S8, InputFormat::S16LE, InputFormat::U16LE, InputFormat::F32LE, InputFormat::Flac})
        if (formatName(f).compare(name, Qt::CaseInsensitive) == 0) {
            *fmt = f;
            return true;
        }
    return false;
}

bool guessFormat(const QString &path, InputFormat *fmt, double *rfHz)
{
    td_input_format f = toC(*fmt);
    double hz = *rfHz;
    if (!td_format_guess(path.toUtf8().constData(), &f, &hz))
        return false;
    *fmt = fromC(f);
    if (hz > 0)
        *rfHz = hz;
    return true;
}

bool guessStatedFormat(const QString &path, InputFormat *fmt, double *rfHz)
{
    double hz = 0;
    if (!guessFormat(path, fmt, &hz))
        return false;
    // The same "number + rate unit" tokens td_format_guess accepts
    // ("5msps", "28.636mhz", "20_msps", "10m"), in the name without extension.
    static const QRegularExpression stated(
        QStringLiteral("(^|[^a-z0-9.])\\d+(\\.\\d+)?(msps|mhz|ksps|khz|ms|m|[_ -](msps|mhz))([^a-z0-9.]|$)"));
    const QString stem = QFileInfo(path).completeBaseName().toLower();
    *rfHz = stated.match(stem).hasMatch() ? hz : 0;
    return true;
}

FlacCheck probeFlac(const QString &path, double rfHz, FlacInfo *info, QString *error)
{
    td_flac_info c{};
    char *err = nullptr;
    const int r = td_flac_probe(path.toUtf8().constData(), rfHz, &c, &err);
    const QString e = takeString(err);
    if (error)
        *error = e;
    if (info && r >= 0) {
        info->headerRate = c.header_rate;
        info->headerTotal = c.header_total;
        info->bitsPerSample = int(c.bits_per_sample);
        info->channels = int(c.channels);
        info->streamTotal = c.stream_total;
        info->statedRfHz = c.stated_rf_hz;
        info->misrcTags = c.has_misrc_tags;
        info->misrc = c.misrc;
        info->lenSamples = c.len_samples;
    }
    return r > 0 ? FlacCheck::Ok : r == 0 ? FlacCheck::Rejected : FlacCheck::Unreadable;
}

QString coreVersion()
{
    return QString::fromUtf8(td_core_version());
}

QStringList profileNames()
{
    const QJsonArray a = QJsonDocument::fromJson(takeBytes(td_profile_names())).array();
    QStringList out;
    for (const auto &v : a)
        out << v.toString();
    return out;
}

QByteArray profileDefaultsJson(const QString &profile)
{
    QByteArray out = takeBytes(td_profile_defaults_json(profile.toUtf8().constData(), nullptr));
    return out.isEmpty() ? QByteArray("{}") : out;
}

// --- Cancel ---

Cancel::Cancel() : m_handle(td_cancel_new()) {}
Cancel::~Cancel() { td_cancel_free(m_handle); }
void Cancel::trigger() { td_cancel_trigger(m_handle); }
void Cancel::reset() { td_cancel_reset(m_handle); }
bool Cancel::isTriggered() const { return td_cancel_is_triggered(m_handle); }

// --- Source ---

std::shared_ptr<Source> Source::open(const QString &path, InputFormat fmt, double rfHz, QString *error)
{
    char *err = nullptr;
    td_source *h = td_source_open(path.toUtf8().constData(), toC(fmt), rfHz, &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e;
        return nullptr;
    }
    std::shared_ptr<Source> s(new Source);
    s->m_handle = h;
    s->m_path = path;
    s->m_format = fmt;
    s->m_rfHz = rfHz;
    return s;
}

Source::~Source()
{
    if (m_handle)
        td_source_free(m_handle);
}

quint64 Source::lengthSamples() const
{
    return td_source_len_samples(m_handle);
}

QString Source::warnings() const
{
    return takeString(td_source_warnings(m_handle));
}

QByteArray resolvedProfileJson(const QString &profile, const QByteArray &options, QString *error)
{
    char *err = nullptr;
    auto out = takeBytes(td_resolved_profile_json(profile.toUtf8().constData(), options.constData(), &err));
    const QString message = takeString(err);
    if (error) *error = message;
    return out;
}

QByteArray optimizeFir(const SourcePtr &source, const QString &profile, const QByteArray &options,
                       quint64 center, double seconds, const CancelPtr &cancel, QString *error)
{
    char *err = nullptr;
    auto out = takeBytes(td_fir_optimize(source->handle(), profile.toUtf8().constData(), options.constData(),
                                         center, seconds, cancel ? cancel->handle() : nullptr, &err));
    const QString message = takeString(err);
    if (error) *error = message;
    return out;
}

QByteArray firProgress(const CancelPtr &cancel)
{
    return cancel ? takeBytes(td_fir_progress(cancel->handle())) : QByteArray();
}

QByteArray adjustFir(const SourcePtr &source, const QString &profile, const QByteArray &options,
                     double delay, double even, double odd, bool remove, QString *error)
{
    char *err = nullptr;
    auto out = takeBytes(td_fir_adjust(source->handle(), profile.toUtf8().constData(), options.constData(),
                                      delay, even, odd, remove, &err));
    const QString message = takeString(err);
    if (error) *error = message;
    return out;
}

// --- Spec ---

std::shared_ptr<Spec> Spec::create(const SourcePtr &source, const QString &profile, const QByteArray &optionsJson,
                                   QString *error)
{
    char *err = nullptr;
    const QByteArray opts = optionsJson.isEmpty() ? QByteArray("{}") : optionsJson;
    td_spec *h = td_spec_new(source->handle(), profile.toUtf8().constData(), opts.constData(), &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e;
        return nullptr;
    }
    std::shared_ptr<Spec> s(new Spec);
    s->m_handle = h;
    s->m_profile = profile;
    s->m_options = opts;
    const td_video_params v = td_spec_video_params(h);
    VideoParams &p = s->m_params;
    p.system = QString::fromUtf8(v.system);
    p.colorSystem = QString::fromUtf8(v.color_system);
    p.is525 = v.is_525;
    p.chromaPhaseContinuous = v.chroma_phase_continuous;
    p.fieldWidth = int(v.field_width);
    p.fieldHeight = int(v.field_height);
    p.sampleRate = v.sample_rate;
    p.black16bIre = v.black_16b_ire;
    p.white16bIre = v.white_16b_ire;
    p.blanking16bIre = v.blanking_16b_ire;
    p.colourBurstStart = int(v.colour_burst_start);
    p.colourBurstEnd = int(v.colour_burst_end);
    p.activeVideoStart = int(v.active_video_start);
    p.activeVideoEnd = int(v.active_video_end);
    p.rfSampleRate = v.rf_sample_rate;
    p.fieldRate = v.field_rate;
    p.rfSamplesPerField = double(v.rf_samples_per_field);
    p.hasChroma = v.has_chroma;
    // .tbc.json members td_video_params does not carry (tapeFormat drives the
    // dropout corrector's overcorrect default, as in tbc-video-export).
    const QJsonObject jp = QJsonDocument::fromJson(s->tbcJson({})).object().value(QLatin1String("videoParameters")).toObject();
    p.tapeFormat = jp.value(QLatin1String("tapeFormat")).toString();
    p.isWidescreen = jp.value(QLatin1String("isWidescreen")).toBool();
    p.isSubcarrierLocked = jp.value(QLatin1String("isSubcarrierLocked")).toBool();
    return s;
}

Spec::~Spec()
{
    if (m_handle)
        td_spec_free(m_handle);
}

QByteArray Spec::tbcJson(const QVector<QByteArray> &fieldInfoJson) const
{
    QByteArray arr = "[";
    for (int i = 0; i < fieldInfoJson.size(); ++i) {
        if (i)
            arr += ',';
        arr += fieldInfoJson[i];
    }
    arr += ']';
    return takeBytes(td_tbc_json(m_handle, arr.constData(), nullptr));
}

// --- Session ---

// --- Tap ---

TapPtr Tap::open(const SourcePtr &source, quint64 startSample, quint64 budgetBytes)
{
    td_tap *h = source ? td_tap_new(source->handle(), startSample, budgetBytes) : nullptr;
    if (!h)
        return nullptr;
    TapPtr t(new Tap);
    t->m_handle = h;
    t->m_source = source;
    return t;
}

quint64 Tap::leadSamples()
{
    return TD_TAP_LEAD_SAMPLES;
}

Tap::~Tap()
{
    td_tap_free(m_handle);
}

void Tap::setHorizon(quint64 sample) { td_tap_set_horizon(m_handle, sample); }
void Tap::setReserve(quint64 sample) { td_tap_set_reserve(m_handle, sample, true); }
void Tap::clearReserve() { td_tap_set_reserve(m_handle, 0, false); }
void Tap::stop() { td_tap_stop(m_handle); }

Tap::Info Tap::info() const
{
    // quint64 is unsigned long long; uint64_t is unsigned long on LP64 Linux
    uint64_t start = 0, frontier = 0, bytes = 0;
    Info i;
    i.ended = td_tap_info(m_handle, &start, &frontier, &bytes);
    i.start = start;
    i.frontier = frontier;
    i.bufferedBytes = bytes;
    return i;
}

// --- Session ---

std::unique_ptr<Session> Session::open(const SourcePtr &source, const SpecPtr &spec, quint64 startSample, QString *error,
                                       const TapPtr &tap, const Cancel *cancel)
{
    char *err = nullptr;
    // With a cancel, the session's own reads from the disk stop too once it is raised.
    td_session *h = tap || cancel ? td_session_open_tap(source->handle(), spec->handle(), tap ? tap->handle() : nullptr,
                                                        startSample, cancel ? cancel->handle() : nullptr, &err)
                                  : td_session_open(source->handle(), spec->handle(), startSample, &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e;
        return nullptr;
    }
    std::unique_ptr<Session> s(new Session);
    s->m_handle = h;
    s->m_source = source;
    s->m_spec = spec;
    s->m_tap = tap;
    return s;
}

Session::~Session()
{
    if (m_handle)
        td_session_free(m_handle);
}

DecodeChunk Session::next(int maxFields, quint64 maxSamples, const Cancel *cancel)
{
    DecodeChunk out;
    std::vector<td_field *> buf(size_t(std::max(1, maxFields)), nullptr);
    char *err = nullptr;
    const int n = td_session_next(m_handle, buf.data(), maxFields, maxSamples, cancel ? cancel->handle() : nullptr, &err);
    if (n < 0) {
        out.error = true;
        out.errorText = takeString(err);
    }
    for (int i = 0; i < n; ++i)
        out.fields.push_back(convertField(buf[size_t(i)]));
    out.position = td_session_position(m_handle);
    out.eof = td_session_eof(m_handle);
    return out;
}

quint64 Session::position() const
{
    return td_session_position(m_handle);
}

// --- Export ---

std::unique_ptr<ExportDecode> ExportDecode::open(const SourcePtr &source, const SpecPtr &spec, quint64 inSample,
                                                 quint64 outSample, int threads, int distance, QString *error)
{
    char *err = nullptr;
    td_export *h = td_export_open(source->handle(), spec->handle(), inSample, outSample, threads, distance, &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e;
        return nullptr;
    }
    std::unique_ptr<ExportDecode> s(new ExportDecode);
    s->m_handle = h;
    s->m_source = source;
    s->m_spec = spec;
    return s;
}

ExportDecode::~ExportDecode()
{
    if (m_handle)
        td_export_free(m_handle);
}

DecodeChunk ExportDecode::next(int maxFields, const Cancel *cancel)
{
    DecodeChunk out;
    std::vector<td_field *> buf(size_t(std::max(1, maxFields)), nullptr);
    char *err = nullptr;
    const int n = td_export_next(m_handle, buf.data(), maxFields, cancel ? cancel->handle() : nullptr, &err);
    if (n < 0) {
        out.error = true;
        out.errorText = takeString(err);
    }
    for (int i = 0; i < n; ++i)
        out.fields.push_back(convertField(buf[size_t(i)]));
    out.position = td_export_position(m_handle);
    out.eof = td_export_eof(m_handle);
    return out;
}

quint64 ExportDecode::position() const
{
    return td_export_position(m_handle);
}

// --- HiFi ---

QByteArray hifiDefaultsJson()
{
    QByteArray out = takeBytes(td_hifi_defaults_json());
    return out.isEmpty() ? QByteArray("{}") : out;
}

std::unique_ptr<HiFi> HiFi::open(const QString &path, InputFormat fmt, double rfHz, const QByteArray &optionsJson,
                                 QString *error)
{
    char *err = nullptr;
    td_hifi *h = td_hifi_open(path.toUtf8().constData(), toC(fmt), rfHz,
                              optionsJson.isEmpty() ? nullptr : optionsJson.constData(), &err);
    if (!h) {
        const QString e = takeString(err);
        if (error)
            *error = e.isEmpty() ? QStringLiteral("cannot open HiFi RF") : e;
        return nullptr;
    }
    std::unique_ptr<HiFi> d(new HiFi);
    d->m_handle = h;
    return d;
}

HiFi::~HiFi()
{
    if (m_handle)
        td_hifi_free(m_handle);
}

double HiFi::sampleRate() const { return td_hifi_sample_rate(m_handle); }
int HiFi::channels() const { return int(td_hifi_channels(m_handle)); }
qint64 HiFi::frames() const { return td_hifi_frames(m_handle); }
bool HiFi::read(qint64 frame, int count, float *out) const { return td_hifi_read(m_handle, frame, count, out); }
bool HiFi::tryRead(qint64 frame, int count, float *out) const { return td_hifi_try_read(m_handle, frame, count, out); }
bool HiFi::isReady(qint64 frame, qint64 count) const { return td_hifi_is_ready(m_handle, frame, count); }
void HiFi::prefetch(qint64 frame, qint64 count) const { td_hifi_prefetch(m_handle, frame, count); }
bool HiFi::peaks(qint64 frame, qint64 count, int bins, float *out) const { return td_hifi_peaks(m_handle, frame, count, bins, out); }
QByteArray HiFi::infoJson() const { return takeBytes(td_hifi_info_json(m_handle)); }

} // namespace td
