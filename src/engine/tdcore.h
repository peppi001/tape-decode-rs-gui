// Thin C++ RAII layer over the tdgui-core C ABI (rust/tdgui-core/include/tdgui_core.h).
// All other C++ code talks to the Rust core only through this header.
#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <memory>

#include "engine/fielddata.h"

struct td_source;
struct td_spec;
struct td_session;
struct td_export;
struct td_cancel;
struct td_hifi;
struct td_tap;

namespace td {

enum class InputFormat { U8 = 0, S8, S16LE, U16LE, F32LE, Flac };

QString formatName(InputFormat fmt);              // "u8", "s16le", ..., "flac"
bool formatFromName(const QString &name, InputFormat *fmt);
// Guess format/rate from a file name (MISRC / cxadc conventions). Returns false
// when nothing could be guessed; outputs are left untouched for unknown parts.
bool guessFormat(const QString &path, InputFormat *fmt, double *rfHz);
// Like guessFormat, but the rate is only taken when the name states one
// (td_format_guess falls back to 40 MHz for FLAC, which is wrong for a HiFi
// capture); *rfHz is set to 0 otherwise. Returns false when the format is unknown.
bool guessStatedFormat(const QString &path, InputFormat *fmt, double *rfHz);

// What a FLAC capture states and whether it opens at a given RF rate
// (td_flac_probe). Its length is the real sample count in the stream; a
// header or tags that disagree with it or with the rate only warn.
struct FlacInfo {
    quint32 headerRate = 0;   // STREAMINFO rate, Hz
    quint64 headerTotal = 0;  // STREAMINFO total (0 = unknown)
    int bitsPerSample = 0;
    int channels = 0;
    quint64 streamTotal = 0;  // samples in the stream (last frame)
    double statedRfHz = 0;    // RF_SAMPLE_RATE tag, else header rate x 1000 if an RF rate; 0 = none
    bool misrcTags = false;   // MISRC-GUI RF_* tags present
    bool misrc = false;       // header rate = RF rate / 1000 (MISRC-GUI convention)
    quint64 lenSamples = 0;   // accepted: RF length
};
enum class FlacCheck { Unreadable = -1, Rejected = 0, Ok = 1 };
// rfHz 0 = check at the rate the file states. *error gets the reason unless
// Ok; when Ok, the warnings (one per line), empty if none.
FlacCheck probeFlac(const QString &path, double rfHz, FlacInfo *info, QString *error);

QString coreVersion();
QStringList profileNames();
// Resolved option defaults of a profile, as a JSON object string (may be "{}").
QByteArray profileDefaultsJson(const QString &profile);

// Thread-safe cancellation flag shared with the Rust core.
class Cancel
{
public:
    Cancel();
    ~Cancel();
    Cancel(const Cancel &) = delete;
    Cancel &operator=(const Cancel &) = delete;
    void trigger();
    void reset();
    bool isTriggered() const;
    td_cancel *handle() const { return m_handle; }

private:
    td_cancel *m_handle;
};
using CancelPtr = std::shared_ptr<Cancel>;

// Describes an RF input. Each session opens its own reader from it.
class Source
{
public:
    static std::shared_ptr<Source> open(const QString &path, InputFormat fmt, double rfHz, QString *error);
    ~Source();
    quint64 lengthSamples() const; // 0 = unknown
    // What the file states that does not match it (a FLAC's header or tags),
    // one warning per line; empty when nothing.
    QString warnings() const;
    const QString &path() const { return m_path; }
    InputFormat format() const { return m_format; }
    double rfHz() const { return m_rfHz; }
    td_source *handle() const { return m_handle; }

private:
    Source() = default;
    td_source *m_handle = nullptr;
    QString m_path;
    InputFormat m_format = InputFormat::S16LE;
    double m_rfHz = 0;
};
using SourcePtr = std::shared_ptr<Source>;

// A decoder spec built from a profile + options JSON. Immutable and shared
// between concurrently running sessions.
class Spec
{
public:
    static std::shared_ptr<Spec> create(const SourcePtr &source, const QString &profile,
                                        const QByteArray &optionsJson, QString *error);
    ~Spec();
    const VideoParams &videoParams() const { return m_params; }
    td_spec *handle() const { return m_handle; }
    const QString &profile() const { return m_profile; }
    const QByteArray &optionsJson() const { return m_options; }
    // Complete .tbc.json for the given per-field JSON entries.
    QByteArray tbcJson(const QVector<QByteArray> &fieldInfoJson) const;

private:
    Spec() = default;
    td_spec *m_handle = nullptr;
    VideoParams m_params;
    QString m_profile;
    QByteArray m_options;
};
using SpecPtr = std::shared_ptr<Spec>;

QByteArray resolvedProfileJson(const QString &profile, const QByteArray &options, QString *error);
QByteArray optimizeFir(const SourcePtr &source, const QString &profile, const QByteArray &options,
                       quint64 center, double seconds, const CancelPtr &cancel, QString *error);
QByteArray firProgress(const CancelPtr &cancel);
QByteArray adjustFir(const SourcePtr &source, const QString &profile, const QByteArray &options,
                     double delay, double even, double odd, bool remove, QString *error);

// An input tap (td_tap_*): one strictly sequential reader of a source,
// started at a sample, that reads forward into memory (up to the horizon or
// what its sessions ask for, at most budgetBytes buffered) and is shared by
// the preview sessions opened on it, which then do not seek or read the file
// themselves. For spinning disks. Thread-safe; destroying it stops it.
class Tap
{
public:
    // Reads from `startSample` minus leadSamples() (where a session opened at
    // startSample starts reading); setReserve() likewise.
    static std::shared_ptr<Tap> open(const SourcePtr &source, quint64 startSample, quint64 budgetBytes);
    static quint64 leadSamples();
    ~Tap();
    Tap(const Tap &) = delete;
    Tap &operator=(const Tap &) = delete;
    // Read ahead without a session asking up to this sample.
    void setHorizon(quint64 sample);
    // Keep the samples from `sample` on for sessions still to be opened.
    void setReserve(quint64 sample);
    void clearReserve();
    // Stop reading now (between blocks); sessions waiting for samples fail.
    void stop();
    struct Info
    {
        quint64 start = 0, frontier = 0; // [start, frontier) is buffered
        quint64 bufferedBytes = 0;
        bool ended = false; // end of input, or stopped
    };
    Info info() const;
    td_tap *handle() const { return m_handle; }

private:
    Tap() = default;
    td_tap *m_handle = nullptr;
    SourcePtr m_source;
};
using TapPtr = std::shared_ptr<Tap>;

struct DecodeChunk
{
    QVector<FieldPtr> fields;
    quint64 position = 0; // RF sample consumed up to after this call
    bool eof = false;
    bool error = false;
    QString errorText;
};

// A serial decode session started at an arbitrary RF sample (preview).
class Session
{
public:
    // With `tap`, the session reads from it (unless it no longer holds the
    // start; then from a reader of its own); `cancel` (the flag later passed
    // to next()) then also interrupts a wait for the tap.
    static std::unique_ptr<Session> open(const SourcePtr &source, const SpecPtr &spec,
                                         quint64 startSample, QString *error,
                                         const std::shared_ptr<Tap> &tap = {}, const Cancel *cancel = nullptr);
    ~Session();
    // Decode until maxFields are produced, maxSamples RF samples have been consumed
    // in this call, cancel is triggered, or EOF.
    DecodeChunk next(int maxFields, quint64 maxSamples, const Cancel *cancel);
    quint64 position() const;

private:
    Session() = default;
    td_session *m_handle = nullptr;
    SourcePtr m_source;
    SpecPtr m_spec;
    std::shared_ptr<Tap> m_tap; // outlives the session's reads
};

// Deterministic (multithreaded, stitched) decode of an RF range (export).
class ExportDecode
{
public:
    static std::unique_ptr<ExportDecode> open(const SourcePtr &source, const SpecPtr &spec,
                                              quint64 inSample, quint64 outSample, int threads,
                                              int distance, QString *error);
    ~ExportDecode();
    DecodeChunk next(int maxFields, const Cancel *cancel);
    quint64 position() const;

private:
    ExportDecode() = default;
    td_export *m_handle = nullptr;
    SourcePtr m_source;
    SpecPtr m_spec;
};

// HiFi RF decoder (td_hifi_*): stereo audio with random access, on the RF
// clock (output frame n = RF time n / sampleRate()). Thread-safe.
QByteArray hifiDefaultsJson(); // all options with their defaults

class HiFi
{
public:
    static std::unique_ptr<HiFi> open(const QString &path, InputFormat fmt, double rfHz,
                                      const QByteArray &optionsJson, QString *error);
    ~HiFi();
    HiFi(const HiFi &) = delete;
    HiFi &operator=(const HiFi &) = delete;
    double sampleRate() const;
    int channels() const;
    qint64 frames() const;
    // Blocking: decodes as needed.
    bool read(qint64 frame, int count, float *out) const;
    // Non-blocking: false (and silence) when not decoded yet; schedules the decode.
    bool tryRead(qint64 frame, int count, float *out) const;
    bool isReady(qint64 frame, qint64 count) const;
    void prefetch(qint64 frame, qint64 count) const;
    // td_hifi_peaks: bins × [min L, max L, min R, max R], NaN = not decoded yet.
    bool peaks(qint64 frame, qint64 count, int bins, float *out) const;
    QByteArray infoJson() const;

private:
    HiFi() = default;
    td_hifi *m_handle = nullptr;
};

} // namespace td
