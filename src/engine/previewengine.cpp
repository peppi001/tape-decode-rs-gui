#include "engine/previewengine.h"

#include "engine/framestore.h"
#include "engine/playback.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QThread>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <vector>

namespace {
// Fields of RF decoded before the wanted sample so the decoder has locked on.
constexpr double kWarmupFields = 3.0;
// Fields before the target the first (fast) seek pass starts at: a fresh
// decoder emits from the first first-field after it locks on (0.15-1.9
// fields after its start), so 2 fields usually catch the frame at the target.
constexpr double kFastWarmupFields = 2.0;
// A seek within this many fields of the end decodes from that far before the end.
constexpr double kEndFields = 4.0;
// Fields before a seek point the converge pass also decodes (step back).
constexpr double kBackFields = 8.0;
// Fields' worth of RF without output before reporting "no valid fields".
constexpr double kNoSignalFields = 8.0;
// Fields the main run decodes after a seek before segment helpers take over,
// and the length of one helper segment.
constexpr double kMainFields = 12.0;
constexpr double kSegmentFields = 40.0;
// The read-ahead (the buffer) is at least this long, when the buffer is, so
// stepping and scrubbing find frames decoded on a machine fast enough to need
// only a short buffer for playback; and frames on top of what playback needs.
constexpr double kSteppingSeconds = 2.0;
constexpr int kReadAheadSlack = 10;
// Sequential read-ahead: input samples held in memory at most (16-bit codes
// for integer captures and FLAC: 1 GiB = 512 M samples, 12.8 s of a 40 MHz
// capture), and how far past the tap's frontier a new job may start and
// still reuse it (reading through is cheaper than a seek).
constexpr quint64 kTapBudgetBytes = quint64(1) << 30;
constexpr double kTapContiguousFields = 4.0;
// A seek's decode waits at most this long for the audio it reads first (seek()).
constexpr qint64 kReadFirstWaitMs = 1500;
bool debugEngine()
{
    static const bool debug = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
    return debug;
}
} // namespace

PreviewEngine::PreviewEngine(QObject *parent) : QObject(parent)
{
    m_renderer = std::make_shared<RawRenderer>();
    m_settings.liveVersion = m_liveVersion;
    qRegisterMetaType<FramePtr>("FramePtr");
    std::lock_guard<std::mutex> lock(m_mutex);
    updateReadAheadLocked(true);
}

PreviewEngine::~PreviewEngine()
{
    stopWorker();
}

void PreviewEngine::stopHelpers()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_helpersStop = true;
        newSegGenLocked();
    }
    m_cv.notify_all();
    for (auto &t : m_helpers)
        if (t.joinable())
            t.join();
    m_helpers.clear();
    m_helperDone.clear();
    for (Retired &r : m_retired)
        if (r.thread.joinable())
            r.thread.join();
    m_retired.clear();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_helpersStop = false;
}

void PreviewEngine::startHelpers()
{
    quint64 gen;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        gen = m_poolGen;
    }
    for (int i = 1; i < m_threads; ++i) {
        for (int kind = 0; kind < 2; ++kind) {
            auto done = std::make_shared<std::atomic<bool>>(false);
            m_helpers.emplace_back([this, gen, kind, done] {
                if (kind == 0)
                    helperLoop(gen);
                else
                    renderLoop(gen);
                done->store(true);
            });
            m_helperDone.push_back(done);
        }
    }
}

void PreviewEngine::retireHelpers()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_poolGen;
    }
    m_cv.notify_all();
    for (size_t i = 0; i < m_helpers.size(); ++i)
        m_retired.push_back({std::move(m_helpers[i]), m_helperDone[i]});
    m_helpers.clear();
    m_helperDone.clear();
    // Join the retired threads that have exited already (never blocks long:
    // a done thread is past its loop).
    for (auto it = m_retired.begin(); it != m_retired.end();) {
        if (it->done->load()) {
            it->thread.join();
            it = m_retired.erase(it);
        } else {
            ++it;
        }
    }
}

void PreviewEngine::setDecodeThreads(int threads)
{
    threads = std::clamp(threads, 1, 64);
    if (threads == m_threads)
        return;
    // The old helpers are retired without waiting for them (they abandon
    // their unfinished segments via m_segGen), and the main run may have
    // handed over to them already: restart decoding right after the frames
    // already buffered, so the new thread count takes effect now and no gap
    // is left behind.
    retireHelpers();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_threads = threads;
        updateMaxCacheLocked();
        if (m_source && m_spec && (m_current || m_runActive || m_jobPending)) {
            quint64 resume = m_want; // a seek not shown yet: decode it again
            if (m_current && m_deliveredSerial == m_wantSerial) {
                FramePtr last = m_current;
                for (FramePtr n = nextContiguousLocked(last); n; n = nextContiguousLocked(last))
                    last = n;
                resume = last->begin;
            }
            if (!(m_atEnd && m_current && !m_runActive))
                startJobLocked(resume);
        }
    }
    m_cv.notify_all();
    if (m_source && m_spec && m_thread.joinable())
        startHelpers();
}

void PreviewEngine::stopWorker()
{
    stopHelpers();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
        if (m_cancel)
            m_cancel->trigger();
    }
    m_cv.notify_all();
    if (m_thread.joinable())
        m_thread.join();
    if (m_convThread.joinable())
        m_convThread.join();
    m_convPending = false;
    m_stop = false;
}

void PreviewEngine::startWorker()
{
    m_thread = std::thread([this] { workerLoop(); });
    m_convThread = std::thread([this] { convergeLoop(); });
    startHelpers();
}

void PreviewEngine::setSequentialRead(SequentialRead mode)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_seqMode = mode;
    m_seqRead = mode == SequentialRead::On || (mode == SequentialRead::Auto && m_storage == StorageKind::Rotational);
    if (!m_seqRead)
        m_tap.reset(); // sessions still reading from it keep it until they end
}

PreviewEngine::SequentialRead PreviewEngine::sequentialRead() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_seqMode;
}

bool PreviewEngine::sequentialReadActive() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_seqRead;
}

StorageKind PreviewEngine::inputStorage() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_storage;
}

bool PreviewEngine::tapCoversLocked(quint64 start) const
{
    if (!m_tap)
        return false;
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    const td::Tap::Info i = m_tap->info();
    return start >= i.start + td::Tap::leadSamples() && start <= i.frontier + quint64(kTapContiguousFields * spf);
}

td::TapPtr PreviewEngine::acquireTapLocked(quint64 start)
{
    if (!m_seqRead || !m_source)
        return nullptr;
    if (m_tap) {
        if (tapCoversLocked(start)) {
            const td::Tap::Info i = m_tap->info();
            if (debugEngine())
                qDebug("tap: job at %llu reuses the tap [%llu, %llu) (%llu MB)", start, i.start, i.frontier, i.bufferedBytes >> 20);
            updateTapReserveLocked();
            updateTapHorizonLocked();
            return m_tap;
        }
        m_tap->stop(); // its sessions are cancelled with their job
        m_tap.reset();
    }
    m_tap = td::Tap::open(m_source, start, kTapBudgetBytes);
    if (debugEngine())
        qDebug("tap: new at %llu", start);
    updateTapReserveLocked();
    updateTapHorizonLocked();
    return m_tap;
}

void PreviewEngine::updateTapReserveLocked()
{
    if (!m_tap)
        return;
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    quint64 r = std::numeric_limits<quint64>::max();
    if (m_tapHoldSet)
        r = m_tapHold;
    if (!m_tapPending.empty())
        r = std::min(r, *m_tapPending.begin());
    if (m_threads > 1) {
        // The next segment a helper takes (it starts its decoder a few fields earlier).
        const quint64 warm = quint64(kWarmupFields * spf);
        r = std::min(r, m_segNext > warm ? m_segNext - warm : 0);
    }
    if (r == std::numeric_limits<quint64>::max())
        m_tap->clearReserve();
    else
        m_tap->setReserve(r);
}

void PreviewEngine::updateTapHorizonLocked()
{
    if (!m_tap)
        return;
    // As far as the decoders go for the buffer: the read-ahead's fields after
    // the shown frame (or the seek target), the segment a helper decodes past
    // it, and its warm-up.
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    const bool delivered = m_current && m_deliveredSerial == m_wantSerial;
    const quint64 base = delivered ? m_current->end : m_want;
    m_tap->setHorizon(base + quint64((2.0 * m_readAhead + kSegmentFields + kWarmupFields + 4) * spf));
}

void PreviewEngine::setConvergeFields(int fields)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_convergeFields = std::clamp(fields, 0, 200);
}

void PreviewEngine::setInput(td::SourcePtr source, td::SpecPtr spec)
{
    stopWorker();
    const StorageKind storage = source ? storageKind(source->path()) : StorageKind::Unknown;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (source != m_source || storage != m_storage) {
            m_tap.reset();
            m_tapPending.clear();
            m_tapHoldSet = false;
        }
        m_storage = storage;
        m_seqRead = m_seqMode == SequentialRead::On || (m_seqMode == SequentialRead::Auto && storage == StorageKind::Rotational);
        if (!m_seqRead)
            m_tap.reset();
        if (debugEngine() && source)
            qDebug("input on %s storage: sequential read-ahead %s", qPrintable(storageKindName(storage)), m_seqRead ? "on" : "off");
        m_source = std::move(source);
        m_spec = std::move(spec);
        ++m_decodeGen;
        m_decodeGenNow = m_decodeGen;
        decodeGenChangedLocked();
        m_lumaDecode = m_renderer && m_spec && m_spec->videoParams().hasChroma && !m_renderer->needsChroma(m_settings);
        m_cache.clear();
        m_current.reset();
        m_currentImage = QImage();
        m_jobPending = false;
        m_runActive = false;
        m_want = 0;
        m_wantExact = false;
        m_wantSerial = m_deliveredSerial = 0;
        m_atEnd = false;
        updateReadAheadLocked(true); // the frame rate of this capture
    }
    const VideoParams p = videoParams();
    m_index.clear(m_source ? m_source->lengthSamples() : 0, p.rfSamplesPerField);
    if (m_source && m_spec)
        startWorker();
}

void PreviewEngine::setSpec(td::SpecPtr spec)
{
    if (!m_thread.joinable()) {
        // Nothing decoding yet (no input or no spec before).
        quint64 pos;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            pos = m_current ? m_current->begin : m_want;
        }
        setInput(m_source, std::move(spec));
        seek(pos);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_spec = std::move(spec);
        m_lumaDecode = m_spec && m_spec->videoParams().hasChroma && m_renderer && !m_renderer->needsChroma(m_settings);
        updateReadAheadLocked(true);
        restartDecodeLocked();
    }
    // Field positions may differ with the new settings.
    const VideoParams p = videoParams();
    m_index.clear(m_source ? m_source->lengthSamples() : 0, p.rfSamplesPerField);
    m_cv.notify_all();
}

void PreviewEngine::restartDecodeLocked()
{
    ++m_decodeGen;
    m_decodeGenNow = m_decodeGen;
    decodeGenChangedLocked();
    // Show the same frame again once decoded with the new settings (until
    // then the old picture of it stays). A seek not shown yet keeps its
    // target (the shown frame is the old position).
    rewantCurrentLocked();
    const quint64 pos = m_want;
    m_cache.clear();
    m_convPending = false;
    m_atEnd = false;
    bumpVersionLocked(); // renders of the old decode are of no use
    if (m_source && m_spec)
        startJobLocked(pos);
}

void PreviewEngine::bumpVersionLocked()
{
    ++m_settings.version;
    m_settings.liveVersion = m_liveVersion;
    m_liveVersion->store(m_settings.version);
    rewantCurrentLocked(); // re-render and re-deliver the current frame
}

void PreviewEngine::rewantCurrentLocked()
{
    // Re-deliveries in a row keep the first one's position: after a re-decode
    // that pairs the fields the other way the shown frame starts a field off
    // it, and taking that as the next position would creep a field per change.
    if (!m_wantExact && m_current && m_deliveredSerial == m_wantSerial) {
        m_want = m_current->begin;
        m_wantExact = true;
    }
    ++m_wantSerial;
}

FramePtr PreviewEngine::wantedFrameLocked() const
{
    if (!m_wantExact)
        return findFrameLocked(m_want, true);
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    const quint64 tol = quint64(spf / 4);
    // Frames before the wanted one (a re-decode starts a little before it)
    // are never shown for it, whatever their (estimated) end.
    auto it = m_cache.lower_bound(m_want > tol ? m_want - tol : 0);
    if (it != m_cache.end()) {
        if (it->first <= m_want + tol)
            return it->second.frame; // the same frame (its start may move a little)
        // The re-decode pairs the fields the other way (a fresh decoder may
        // disagree on the field order): the frame starting with the wanted
        // frame's second field. Frames are inserted in order, so the one
        // starting at the wanted frame will not come any more.
        if (it->first <= m_want + quint64(spf) + tol)
            return it->second.frame;
    }
    // Nothing decoded there (no signal, end of the capture): once the decoder
    // is past it, show what a seek there would.
    const bool passed = !m_jobPending && (!m_runActive || m_runPos > m_want + quint64(4 * spf));
    return passed ? findFrameLocked(m_want, true) : nullptr;
}

void PreviewEngine::updateDecodeModeLocked()
{
    const bool luma = m_spec && m_spec->videoParams().hasChroma && m_renderer && !m_renderer->needsChroma(m_settings);
    if (luma == m_lumaDecode)
        return;
    m_lumaDecode = luma;
    // Frames decoded without chroma must not be rendered in colour (and the
    // other way round there is nothing to gain from keeping them): decode
    // again with the other spec.
    if (m_thread.joinable())
        restartDecodeLocked();
}

bool PreviewEngine::decodingLumaOnly() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_lumaDecode;
}

td::SpecPtr PreviewEngine::sessionSpec(const td::SpecPtr &spec, bool lumaOnly)
{
    if (!lumaOnly || !spec)
        return spec;
    std::lock_guard<std::mutex> lock(m_lumaSpecMutex);
    if (m_lumaSpecFor != spec) {
        QJsonObject o = QJsonDocument::fromJson(spec->optionsJson()).object();
        // Crosshatch needs the chroma TBC even for a luma-only display.
        const auto cross=QJsonDocument::fromJson(o.value(QStringLiteral("crosshatch_settings")).toString().toUtf8()).object();
        if (!cross.isEmpty() && cross.value(QStringLiteral("preset")).toString()!=QLatin1String("off")
            && cross.value(QStringLiteral("mix")).toDouble(1.0)>0.0) return spec;
        // Keep the native color spec for optional post-TBC corrections.
        // Luma-only display must not silently disable the configured stage.
        for (const QString &key : {QStringLiteral("chroma_alignment_settings"),QStringLiteral("luma_deringing_settings")}) {
            const auto correction=QJsonDocument::fromJson(o.value(key).toString().toUtf8()).object();
            if(correction.value(QStringLiteral("enabled")).toBool()) return spec;
        }
        o.insert(QStringLiteral("skip_chroma"), true);
        QString err;
        m_lumaSpec = td::Spec::create(m_source, spec->profile(), QJsonDocument(o).toJson(QJsonDocument::Compact), &err);
        m_lumaSpecFor = spec;
        if (!m_lumaSpec)
            qWarning("preview: no luma-only decoder spec (%s); decoding chroma too", qPrintable(err));
    }
    return m_lumaSpec ? m_lumaSpec : spec;
}

void PreviewEngine::setRenderer(std::shared_ptr<FrameRenderer> renderer)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_renderer = std::move(renderer);
        bumpVersionLocked();
        m_deliveredSerial = 0; // force re-delivery of the current frame
        updateDecodeModeLocked();
    }
    m_cv.notify_all();
}

void PreviewEngine::setRenderSettings(const RenderSettings &settings)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const int version = m_settings.version;
        m_settings = settings;
        m_settings.version = version;
        bumpVersionLocked();
        updateDecodeModeLocked();
    }
    m_cv.notify_all();
}

RenderSettings PreviewEngine::renderSettings() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_settings;
}

VideoParams PreviewEngine::videoParams() const
{
    return m_spec ? m_spec->videoParams() : VideoParams{};
}

void PreviewEngine::setPaused(bool paused)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_paused = paused;
    }
    m_cv.notify_all();
}

int PreviewEngine::bufferFrames(double seconds, double R, double r)
{
    if (seconds <= 0 || R <= 0)
        return 0;
    return std::min(PlaybackController::preRollFrames(seconds, R, r), std::max(1, int(std::ceil(seconds * R))));
}

void PreviewEngine::setBufferSeconds(double seconds)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_bufferSeconds = std::max(0.0, seconds);
        updateReadAheadLocked(true);
        evictLocked();
    }
    m_cv.notify_all();
}

double PreviewEngine::bufferSeconds() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_bufferSeconds;
}

int PreviewEngine::readAheadFrames() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_readAhead;
}

double PreviewEngine::readyFpsNow() const
{
    const double decode = m_fps.load(), render = m_renderFps.load();
    if (decode <= 0)
        return 0; // unknown
    return render > 0 ? std::min(decode, render) : decode;
}

void PreviewEngine::updateReadAheadLocked(bool exact)
{
    const double fieldRate = videoParams().fieldRate;
    const double R = fieldRate > 0 ? fieldRate / 2 : 25;
    // What Play needs to start at once (PlaybackController::neededFrames()
    // without a loop, at the same measured speed), at least kSteppingSeconds
    // for stepping and scrubbing, and some slack: playback keeps the decoders
    // going while it plays (they top the buffer up to this).
    const int needed = bufferFrames(m_bufferSeconds, R, readyFpsNow());
    const int stepping = int(std::ceil(std::min(m_bufferSeconds, kSteppingSeconds) * R));
    const int want = std::max(needed, stepping) + kReadAheadSlack;
    // Raised at once; lowered only by a margin (the speed estimate jitters,
    // and a lower read-ahead may trim the buffer: evictLocked() step 4).
    const bool change = exact ? want != m_readAhead : (want > m_readAhead || want < m_readAhead - std::max(5, m_readAhead / 5));
    if (!change)
        return;
    m_readAhead = want;
    updateMaxCacheLocked();
}

void PreviewEngine::updateMaxCacheLocked()
{
    // Follows the read-ahead (the buffer): the read-ahead, what the segment
    // helpers may decode past it (a segment each), at most 100 frames of
    // history (a frame takes several MB) and some slack.
    const int helpersAhead = std::max(0, m_threads - 1) * int(kSegmentFields / 2);
    m_maxCache = std::max(160, m_readAhead + helpersAhead + std::min(m_readAhead, 100) + 20);
    updateTapHorizonLocked();
}

void PreviewEngine::setCacheConfig(const CacheConfig &config)
{
    CacheConfig c = config;
    c.ramLimitBytes = std::max<qint64>(0, c.ramLimitBytes);
    c.diskLimitBytes = std::max<qint64>(0, c.diskLimitBytes);
    c.diskDir = c.diskDir.trimmed();
    std::shared_ptr<DiskFrameStore> store, old;
    bool newStore = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        store = m_diskStore;
        newStore = c.disk && (!store || m_cacheConfig.diskDir != c.diskDir);
    }
    if (newStore) {
        // Creating it touches the file system (and removes crashed sessions'
        // directories): not under the lock.
        store = std::make_shared<DiskFrameStore>(c.diskDir, c.diskLimitBytes);
        if (!store->isValid())
            store.reset(); // could not create the directory: memory only
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_cacheConfig = c;
        if (!c.disk) {
            old = std::move(m_diskStore);
        } else if (newStore) {
            old = std::move(m_diskStore);
            m_diskStore = store;
            if (m_diskStore)
                m_diskStore->clear(m_decodeGen);
        } else if (m_diskStore) {
            m_diskStore->setLimit(c.diskLimitBytes);
        }
        evictLocked();
    }
    m_cv.notify_all();
    // `old` (its session directory) goes here, outside the lock, unless a
    // restore in progress still holds it.
}

PreviewEngine::CacheConfig PreviewEngine::cacheConfig() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cacheConfig;
}

qint64 PreviewEngine::memoryCacheBytes() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    qint64 bytes = 0;
    for (const auto &kv : m_cache)
        bytes += entryBytes(kv.second);
    return bytes;
}

qint64 PreviewEngine::diskCacheBytes() const
{
    std::shared_ptr<DiskFrameStore> store;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        store = m_diskStore;
    }
    return store ? store->bytesUsed() : 0;
}

QString PreviewEngine::diskCacheDirectory() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_diskStore ? m_diskStore->directory() : QString();
}

void PreviewEngine::decodeGenChangedLocked()
{
    // Frames of another spec / decode mode (or another capture): drop them.
    if (m_diskStore)
        m_diskStore->clear(m_decodeGen);
}

void PreviewEngine::newSegGenLocked()
{
    ++m_segGen;
    for (td::Cancel *c : m_segCancels)
        c->trigger();
}

quint64 PreviewEngine::restoreFromDisk(quint64 target, quint64 jobGen)
{
    std::shared_ptr<DiskFrameStore> store;
    quint64 decodeGen;
    int maxFrames;
    double spf;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_diskStore || jobGen != m_jobGen || m_stop)
            return target;
        store = m_diskStore;
        decodeGen = m_decodeGen;
        maxFrames = m_readAhead;
        spf = std::max(1000.0, videoParams().rfSamplesPerField);
    }
    const quint64 tol = quint64(std::max(1.0, spf / 4));
    quint64 pos = target;
    quint64 resume = target;
    int restored = 0;
    for (int n = 0; n < maxFrames + 1; ++n) {
        {
            // Already in memory: follow it.
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_stop || jobGen != m_jobGen || decodeGen != m_decodeGen)
                return target; // superseded: runDecode() returns at once
            if (FramePtr f = findFrameLocked(pos, false)) {
                resume = f->begin;
                pos = f->end;
                continue;
            }
        }
        FramePtr f = store->load(pos, n == 0 ? 0 : tol, decodeGen);
        if (!f)
            break;
        std::unique_lock<std::mutex> lock(m_mutex);
        if (m_stop || jobGen != m_jobGen || decodeGen != m_decodeGen)
            return target;
        if (m_cache.find(f->begin) == m_cache.end())
            insertFrameLocked(f, false);
        ++restored;
        resume = f->begin;
        pos = f->end;
        serviceWant(lock); // show the seek target at once
    }
    if (restored == 0)
        return target;
    static const bool debug = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
    if (debug)
        qDebug("restored %d frames from the disk cache at %llu; decoding on from %llu", restored, target, resume);
    std::lock_guard<std::mutex> lock(m_mutex);
    if (jobGen == m_jobGen && resume != target) {
        // The segment helpers take over after the main run's first fields
        // from where decoding goes on, not inside the restored frames.
        newSegGenLocked();
        m_segBoundary = resume + quint64(kMainFields * spf);
        m_segNext = m_segBoundary;
        updateTapReserveLocked();
        m_cv.notify_all();
    }
    return resume;
}

FramePtr PreviewEngine::currentFrame() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_current;
}

QImage PreviewEngine::currentImage() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_currentImage;
}

quint64 PreviewEngine::wantedSample() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_want;
}

int PreviewEngine::framesBufferedAhead() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return readyAheadLocked();
}

bool PreviewEngine::seekPending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_deliveredSerial != m_wantSerial;
}

double PreviewEngine::readyFramesPerSecond() const
{
    return readyFpsNow();
}

bool PreviewEngine::decodeFinished() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_atEnd && !m_jobPending && !m_runActive && m_segActive == 0 && !(m_threads > 1 && helperWorkLocked());
}

bool PreviewEngine::atLastFrame() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_current || m_deliveredSerial != m_wantSerial || nextContiguousLocked(m_current))
        return false;
    if (!m_atEnd || m_jobPending || m_runActive || m_segActive > 0 || (m_threads > 1 && helperWorkLocked()))
        return false;
    // Frames after a gap are not the end (skipGap() goes on there).
    return m_cache.upper_bound(m_current->begin) == m_cache.end();
}

void PreviewEngine::restartDecodeAhead()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_source || !m_spec || !m_current || m_deliveredSerial != m_wantSerial)
            return;
        const FramePtr last = stretchEndLocked(m_current);
        static const bool debug = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
        if (debug)
            qDebug("playback stalled: decoding again from %llu", last->begin);
        startJobLocked(last->begin);
    }
    m_cv.notify_all();
}

bool PreviewEngine::skipGap()
{
    quint64 target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_current || m_deliveredSerial != m_wantSerial || nextContiguousLocked(m_current))
            return false;
        auto it = m_cache.upper_bound(m_current->begin);
        if (it == m_cache.end())
            return false;
        target = it->first;
    }
    seek(target);
    return true;
}

int PreviewEngine::readyAheadLocked() const
{
    int n = 0;
    FramePtr f = m_current;
    while (n < 10000) {
        f = nextContiguousLocked(f);
        if (!f)
            break;
        auto it = m_cache.find(f->begin);
        if (it == m_cache.end() || it->second.renderVersion != m_settings.version || it->second.image.isNull())
            break;
        ++n;
    }
    return n;
}

FramePtr PreviewEngine::nextToRenderLocked() const
{
    if (!m_current)
        return nullptr;
    const int lookAhead = m_renderer ? m_renderer->lookAheadFrames() : 0;
    FramePtr f = m_current;
    for (int index = 0; index < m_readAhead; ++index) {
        f = nextContiguousLocked(f);
        if (!f)
            break;
        auto it = m_cache.find(f->begin);
        if (it == m_cache.end())
            break;
        const Entry &e = it->second;
        if (e.renderVersion == m_settings.version && !e.image.isNull())
            continue;
        if (e.renderToken != 0 && e.renderingVersion == m_settings.version)
            continue; // another thread renders it
        // A 3D decoder needs its look-ahead frames decoded first (unless at the end).
        FramePtr probe = f;
        bool haveAhead = true;
        for (int i = 0; i < lookAhead && haveAhead; ++i) {
            probe = nextContiguousLocked(probe);
            haveAhead = probe != nullptr;
        }
        if (!haveAhead && m_runActive)
            break;
        return f;
    }
    return nullptr;
}

bool PreviewEngine::renderAheadLocked(std::unique_lock<std::mutex> &lock, int maxCount)
{
    // The frames after the old current one are probably not wanted any more:
    // the wanted frame first (serviceWant()), as the render threads do.
    if (m_deliveredSerial != m_wantSerial)
        return false;
    int rendered = 0;
    while (rendered < maxCount) {
        const FramePtr f = nextToRenderLocked();
        if (!f)
            break;
        const quint64 serial = m_wantSerial;
        RenderJob job;
        prepareRenderLocked(f, job);
        runRenderLocked(lock, job);
        ++rendered;
        if (serial != m_wantSerial || m_jobPending)
            break; // the user moved: serve that first
    }
    if (rendered > 0) {
        const int ahead = readyAheadLocked();
        QMetaObject::invokeMethod(this, [this, ahead] { emit bufferChanged(ahead); }, Qt::QueuedConnection);
    }
    return rendered > 0;
}

// --- cache helpers (m_mutex held) ------------------------------------------

FramePtr PreviewEngine::findFrameLocked(quint64 sample, bool allowAfter) const
{
    auto it = m_cache.upper_bound(sample);
    if (it != m_cache.begin()) {
        auto prev = std::prev(it);
        if (prev->second.frame->end > sample)
            return prev->second.frame;
    }
    if (allowAfter && it != m_cache.end() && m_runActive && it->second.frame->runId == m_runId
        && m_runFrom <= sample)
        return it->second.frame;
    return nullptr;
}

FramePtr PreviewEngine::nextContiguousLocked(const FramePtr &frame) const
{
    if (!frame)
        return nullptr;
    auto it = m_cache.find(frame->end);
    if (it != m_cache.end())
        return it->second.frame;
    // Tolerate frames from another run that start within a quarter field.
    const double spf = videoParams().rfSamplesPerField;
    const quint64 tol = quint64(std::max(1.0, spf / 4));
    it = m_cache.lower_bound(frame->end > tol ? frame->end - tol : 0);
    if (it != m_cache.end() && it->first <= frame->end + tol && it->first > frame->begin)
        return it->second.frame;
    // Another run (a segment helper) may pair the fields the other way round
    // when its fresh decoder disagrees on the field order: its frames then
    // start one field later. Continue there (one field skipped) rather than
    // stall the read-ahead and playback at the segment boundary.
    if (it != m_cache.end() && it->second.frame->runId != frame->runId) {
        const quint64 skip = frame->end + quint64(spf);
        if (it->first + tol >= skip && it->first <= skip + tol)
            return it->second.frame;
    }
    return nullptr;
}

FramePtr PreviewEngine::prevContiguousLocked(const FramePtr &frame) const
{
    if (!frame)
        return nullptr;
    auto it = m_cache.lower_bound(frame->begin);
    if (it == m_cache.begin())
        return nullptr;
    --it;
    const double spf = videoParams().rfSamplesPerField;
    const quint64 tol = quint64(std::max(1.0, spf / 4));
    const FramePtr &prev = it->second.frame;
    if (prev->end + tol >= frame->begin && prev->end <= frame->begin + tol)
        return prev;
    // One field apart across runs with opposite field pairing (see nextContiguousLocked()).
    const quint64 prevEnd = prev->end + quint64(spf);
    if (prev->runId != frame->runId && prevEnd + tol >= frame->begin && prevEnd <= frame->begin + tol)
        return prev;
    return nullptr;
}

int PreviewEngine::aheadLocked() const
{
    int n = 0;
    FramePtr f = m_current;
    while (n < 10000) {
        f = nextContiguousLocked(f);
        if (!f)
            break;
        ++n;
    }
    return n;
}

FramePtr PreviewEngine::stretchEndLocked(const FramePtr &frame, int *count) const
{
    FramePtr last = frame;
    int n = 0;
    for (FramePtr f = nextContiguousLocked(last); f && n < 100000; f = nextContiguousLocked(last)) {
        last = f;
        ++n;
    }
    if (count)
        *count = n;
    return last;
}

bool PreviewEngine::decodeContinuesLocked(const FramePtr &last) const
{
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    const quint64 slack = quint64(6 * spf);
    const quint64 seg = quint64(kSegmentFields * spf);
    const quint64 end = last->end;
    if (m_jobPending)
        return m_jobTarget + slack >= last->begin && m_jobTarget <= end + slack;
    // The main run decodes on from about here.
    if (m_runActive && m_runFrom <= end + slack && end + slack >= m_runPos)
        return true;
    // Segment helpers of this job: a segment covering `end` is in flight, or
    // the next one handed out starts about there.
    if (m_threads > 1 && m_segBoundary <= end + slack && end <= m_segNext + seg
        && m_segNext <= end + quint64(m_threads) * seg + slack)
        return true;
    return false;
}

void PreviewEngine::RateMeter::add(qint64 now)
{
    if (!times.empty() && now - times.back() > kIdleMs)
        times.clear(); // was idle: measure the work from here
    times.push_back(now);
    while (times.size() > 2 && times.front() < now - 3000)
        times.pop_front();
    const qint64 span = now - times.front();
    if (times.size() >= 4 && span >= 200)
        rate = double(times.size() - 1) * 1000.0 / double(span);
}

void PreviewEngine::insertFrameLocked(const FramePtr &frame, bool countRate)
{
    static const bool debug = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
    if (debug)
        qDebug("frame run %llu #%d [%llu, %llu) first=%d second=%d", frame->runId, frame->indexInRun, frame->begin,
               frame->end, frame->first ? int(frame->first->isFirstField) : -1, frame->second ? int(frame->second->isFirstField) : -1);
    // Throughput, all decoders together (main run + helpers).
    if (!m_clock.isValid())
        m_clock.start();
    if (countRate) {
        m_decodeMeter.add(m_clock.elapsed());
        m_fps = m_decodeMeter.rate;
        updateReadAheadLocked(false); // the buffer follows the speed
    }
    Entry &e = m_cache[frame->begin];
    const bool samePictures = e.frame && e.frame->first == frame->first && e.frame->second == frame->second;
    if (samePictures && m_current == e.frame)
        m_current = frame; // the same frame with a refined end
    e.frame = frame;
    e.lastUse = ++m_useTick;
    if (!samePictures) {
        e.image = QImage();
        e.renderVersion = -1;
        e.renderToken = 0; // a render of the old pictures is discarded on completion
        e.renderingVersion = -1;
    }
    evictLocked();
    m_cv.notify_all(); // render threads pick it up
}

qint64 PreviewEngine::entryBytes(const Entry &e)
{
    qint64 bytes = e.image.sizeInBytes();
    for (const FieldPtr &f : {e.frame->first, e.frame->second})
        if (f)
            bytes += qint64(f->luma.size() + f->chroma.size()) * qint64(sizeof(quint16));
    return bytes;
}

void PreviewEngine::evictLocked()
{
    // The working set (m_maxCache frames, sized for the read-ahead and the
    // helpers' segments) is always kept. Beyond it: RAM mode keeps frames up
    // to the memory limit; Disk mode moves them to the disk store.
    if (int(m_cache.size()) <= m_maxCache)
        return;
    qint64 bytes = 0;
    if (!m_diskStore) {
        for (const auto &kv : m_cache)
            bytes += entryBytes(kv.second);
        if (bytes <= m_cacheConfig.ramLimitBytes)
            return;
    }
    auto over = [&] { return int(m_cache.size()) > m_maxCache && (m_diskStore || bytes > m_cacheConfig.ramLimitBytes); };
    using It = std::map<quint64, Entry>::iterator;
    auto evict = [&](It it) {
        bytes -= entryBytes(it->second);
        if (m_diskStore)
            m_diskStore->put(it->second.frame, m_decodeGen);
        return m_cache.erase(it);
    };
    // Least recently used first; of those, the farthest from `cur` first.
    auto evictLru = [&](std::vector<It> &candidates, quint64 cur) {
        std::sort(candidates.begin(), candidates.end(), [cur](const It &a, const It &b) {
            if (a->second.lastUse != b->second.lastUse)
                return a->second.lastUse < b->second.lastUse;
            const quint64 da = a->first > cur ? a->first - cur : cur - a->first;
            const quint64 db = b->first > cur ? b->first - cur : cur - b->first;
            return da > db;
        });
        for (It it : candidates) {
            if (!over())
                break;
            evict(it);
        }
    };
    if (m_current) {
        // Never evict the current frame or the frames decoded contiguously
        // after it (what playback shows next): the decoders have moved past
        // them, so a hole there would not be decoded again and playback would
        // stall at it for good.
        std::vector<quint64> stretch{m_current->begin};
        for (FramePtr f = nextContiguousLocked(m_current); f && stretch.size() < 100000; f = nextContiguousLocked(f))
            stretch.push_back(f->begin); // ascending
        const quint64 cur = m_current->begin;
        // 1. History behind the current frame (keep the nearest few for
        //    stepping back), least recently shown first.
        constexpr int kMinHistory = 10;
        {
            std::vector<It> history;
            for (It it = m_cache.begin(); it != m_cache.end() && it->first < cur; ++it)
                history.push_back(it);
            history.resize(history.size() > size_t(kMinHistory) ? history.size() - kMinHistory : 0);
            evictLru(history, cur);
        }
        // 2. Frames ahead that are not in the stretch (another position's, or
        //    past a gap), least recently used / farthest first.
        if (over()) {
            std::vector<It> ahead;
            for (It it = m_cache.upper_bound(cur); it != m_cache.end(); ++it)
                if (!std::binary_search(stretch.begin(), stretch.end(), it->first))
                    ahead.push_back(it);
            evictLru(ahead, cur);
        }
        // 3. The rest of the history.
        while (over() && m_cache.begin()->first < cur)
            evict(m_cache.begin());
        // 4. The stretch past the read-ahead (it was lowered: a shorter
        //    buffer, or decoding got faster): trim it, and decode on from
        //    its new end.
        const size_t keep = size_t(m_readAhead) + size_t(std::max(0, m_threads - 1)) * size_t(kSegmentFields / 2) + 1;
        if (over() && stretch.size() > keep) {
            while (over() && stretch.size() > keep) {
                auto it = m_cache.find(stretch.back());
                if (it != m_cache.end())
                    evict(it);
                stretch.pop_back();
            }
            if (m_source && m_spec)
                startJobLocked(stretch.back());
        }
        return;
    }
    while (over()) {
        const quint64 cur = m_want;
        // Evict whichever end is farthest from the current position, but keep
        // a little history behind the current frame for stepping back.
        auto first = m_cache.begin();
        auto last = std::prev(m_cache.end());
        const quint64 dFirst = cur > first->first ? cur - first->first : first->first - cur;
        const quint64 dLast = last->first > cur ? last->first - cur : cur - last->first;
        evict(dFirst >= dLast / 3 ? first : last);
    }
}

static bool samePictures(const FramePtr &a, const FramePtr &b)
{
    return a && b && a->first == b->first && a->second == b->second;
}

QImage PreviewEngine::renderLocked(std::unique_lock<std::mutex> &lock, const FramePtr &frame)
{
    for (;;) {
        auto it = m_cache.find(frame->begin);
        if (it == m_cache.end())
            break;
        const Entry &e = it->second;
        if (e.renderVersion == m_settings.version && !e.image.isNull())
            return e.image;
        // Another thread is rendering these pictures with the current
        // settings: wait for it (renders always finish; render threads clear
        // the token and notify before they can exit).
        if (e.renderToken == 0 || e.renderingVersion != m_settings.version || !samePictures(e.frame, frame))
            break;
        m_cv.wait(lock);
    }
    RenderJob job;
    prepareRenderLocked(frame, job);
    return runRenderLocked(lock, job);
}

void PreviewEngine::prepareRenderLocked(const FramePtr &frame, RenderJob &job)
{
    job.frame = frame;
    job.renderer = m_renderer;
    job.settings = m_settings;
    job.params = videoParams();
    const int behind = job.renderer->lookBehindFrames();
    const int ahead = job.renderer->lookAheadFrames();
    QVector<FramePtr> before;
    FramePtr f = frame;
    for (int i = 0; i < behind; ++i) {
        f = prevContiguousLocked(f);
        before.prepend(f);
        if (!f)
            break;
    }
    while (before.size() < behind)
        before.prepend(nullptr);
    job.window = before;
    job.window.append(frame);
    f = frame;
    for (int i = 0; i < ahead; ++i) {
        f = f ? nextContiguousLocked(f) : nullptr;
        job.window.append(f);
    }
    job.target = behind;
    auto it = m_cache.find(frame->begin);
    if (it != m_cache.end() && samePictures(it->second.frame, frame)) {
        job.token = ++m_renderTokenNext;
        it->second.renderToken = job.token;
        it->second.renderingVersion = job.settings.version;
    }
}

QImage PreviewEngine::runRenderLocked(std::unique_lock<std::mutex> &lock, const RenderJob &job)
{
    lock.unlock();
    QElapsedTimer rt;
    rt.start();
    QImage img = job.renderer->render(job.window, job.target, job.params, job.settings);
    static const bool debugTiming = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
    if (debugTiming)
        qDebug("render %llu: %lld ms", job.frame->begin, rt.elapsed());
    lock.lock();
    auto it = m_cache.find(job.frame->begin);
    if (it != m_cache.end() && samePictures(it->second.frame, job.frame)) {
        if (job.settings.version == m_settings.version) {
            it->second.image = img;
            it->second.renderVersion = job.settings.version;
            if (job.token != 0) {
                if (!m_clock.isValid())
                    m_clock.start();
                m_renderMeter.add(m_clock.elapsed());
                m_renderFps = m_renderMeter.rate;
                updateReadAheadLocked(false);
            }
        }
        if (job.token != 0 && it->second.renderToken == job.token) {
            it->second.renderToken = 0;
            it->second.renderingVersion = -1;
        }
    }
    m_cv.notify_all(); // a thread may wait for this render
    return img;
}

void PreviewEngine::deliverLocked(const FramePtr &frame, const QImage &image)
{
    m_current = frame;
    m_currentImage = image;
    m_deliveredSerial = m_wantSerial;
    auto it = m_cache.find(frame->begin);
    if (it != m_cache.end())
        it->second.lastUse = ++m_useTick;
    updateTapHorizonLocked();
    m_cv.notify_all(); // helpers decode relative to the current frame
    QMetaObject::invokeMethod(
        this, [this, frame, image] { emit frameChanged(frame, image); }, Qt::QueuedConnection);
}

void PreviewEngine::startJobLocked(quint64 target)
{
    ++m_jobGen;
    m_jobTarget = target;
    m_jobExtraFields = 0;
    m_jobReadFirst = {};
    m_jobPending = true;
    // Set again when this job's decoders reach the end of the capture (an
    // older job's end must not end playback while this one decodes on).
    m_atEnd = false;
    // Measure this job's throughput afresh (the last estimate stays until
    // there is a new one): a window that still holds the throttled read-ahead
    // before a seek would underestimate it for seconds, and with it the
    // playback buffer's start (PlaybackController::neededFrames()).
    m_decodeMeter.times.clear();
    m_renderMeter.times.clear();
    newSegGenLocked();
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    m_segBoundary = target + quint64(kMainFields * spf);
    m_segNext = m_segBoundary;
    // Keep what the tap holds for this job's main run (it starts before the
    // target: the warm-up, and a field more for a retry).
    const quint64 hold = quint64((kFastWarmupFields + 1) * spf);
    m_tapHold = target > hold ? target - hold : 0;
    m_tapHoldSet = true;
    updateTapReserveLocked();
    if (m_cancel)
        m_cancel->trigger();
    // The converge pass of the old job reads on its own: stop it before it
    // competes with the new job for the disk (the cancel also stops a read
    // in progress, at its next block).
    if (m_convCancel)
        m_convCancel->trigger();
    // An input tap this job cannot use stops reading now, not when the old
    // run has wound down and the new one opens its own (acquireTapLocked()).
    const quint64 warm = quint64(kFastWarmupFields * spf);
    const quint64 runStart = target > warm ? target - warm : 0;
    if (m_tap && !tapCoversLocked(runStart)) {
        if (debugEngine())
            qDebug("tap: stopped (a job at %llu)", target);
        m_tap->stop();
        m_tap.reset();
    }
}

// --- UI-thread API ---------------------------------------------------------

void PreviewEngine::seek(quint64 sample, std::function<bool()> readFirst)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_source || !m_spec)
            return;
        const quint64 len = m_source->lengthSamples();
        if (len && sample >= len)
            sample = len - 1;
        m_want = sample;
        m_wantExact = false;
        ++m_wantSerial;
        m_atEnd = false;
        FramePtr hit = findFrameLocked(sample, false);
        if (hit) {
            // Cached: the worker only has to render/deliver it. Decoding must
            // go on right after the frames cached contiguously from `hit`
            // (not from the frame shown before the seek, as this used to
            // check): keep a decoder that does, else restart decoding at the
            // end of that stretch, or playing from here would run dry at its
            // end with nothing decoding there.
            const FramePtr last = stretchEndLocked(hit);
            if (!decodeContinuesLocked(last))
                startJobLocked(last->begin);
        } else {
            const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
            const bool runWillReach = m_runActive && m_runFrom <= sample && sample <= m_runPos + quint64(4 * spf);
            if (!runWillReach) {
                // Near the end of the capture, decode from a few fields before
                // it: the warm-up alone (2 fields) yields no field before EOF,
                // and the end-of-capture fallback then showed whatever frame
                // was cached (often far from the end). The last frame decoded
                // at or before the wanted sample is shown at EOF.
                const quint64 tail = quint64(kEndFields * spf);
                const quint64 jobTarget = len && sample + tail > len ? (len > tail ? len - tail : 0) : sample;
                startJobLocked(jobTarget);
                m_jobReadFirst = std::move(readFirst);
            }
        }
        updateTapHorizonLocked();
    }
    m_cv.notify_all();
}

void PreviewEngine::stepForward()
{
    quint64 target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_current)
            return;
        // At the last frame of the capture: nothing after it to show (a seek
        // would only decode the end again).
        if (m_atEnd && !nextContiguousLocked(m_current) && m_cache.upper_bound(m_current->begin) == m_cache.end())
            return;
        target = m_current->end;
    }
    seek(target);
}

void PreviewEngine::stepBack()
{
    quint64 target;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_current)
            return;
        FramePtr prev = prevContiguousLocked(m_current);
        if (prev)
            target = prev->begin;
        else {
            const double spf = videoParams().rfSamplesPerField;
            target = m_current->begin > quint64(spf) ? m_current->begin - quint64(spf) : 0;
        }
    }
    seek(target);
}

bool PreviewEngine::advanceIfReady()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    // A pending seek wins: advancing from the old frame would override it
    // (m_want) and leave the decoders working at the seek target while
    // playback waits for frames after the old position that nobody decodes.
    if (!m_current || m_deliveredSerial != m_wantSerial)
        return false;
    FramePtr next = nextContiguousLocked(m_current);
    if (!next)
        return false;
    auto it = m_cache.find(next->begin);
    if (it == m_cache.end() || it->second.renderVersion != m_settings.version || it->second.image.isNull())
        return false;
    m_want = next->begin;
    m_wantExact = false;
    ++m_wantSerial;
    m_current = next;
    m_currentImage = it->second.image;
    m_deliveredSerial = m_wantSerial;
    it->second.lastUse = ++m_useTick;
    updateTapHorizonLocked();
    const QImage img = m_currentImage;
    lock.unlock();
    m_cv.notify_all();
    emit frameChanged(next, img);
    return true;
}

bool PreviewEngine::waitForFrame(int timeoutMs)
{
    QElapsedTimer t;
    t.start();
    for (;;) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_deliveredSerial == m_wantSerial && m_current)
                return true;
        }
        if (t.elapsed() >= timeoutMs)
            return false;
        QThread::msleep(10);
    }
}

// --- worker ------------------------------------------------------------------

bool PreviewEngine::serviceWant(std::unique_lock<std::mutex> &lock)
{
    if (m_deliveredSerial == m_wantSerial)
        return false;
    const quint64 serial = m_wantSerial;
    FramePtr frame = wantedFrameLocked();
    if (!frame)
        return false;
    QImage img = renderLocked(lock, frame);
    if (serial != m_wantSerial)
        return true; // superseded while rendering; caller loops again
    deliverLocked(frame, img);
    return true;
}

void PreviewEngine::workerLoop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    while (!m_stop) {
        if (m_jobPending) {
            m_jobPending = false;
            quint64 target = m_jobTarget;
            const quint64 gen = m_jobGen;
            const int extraFields = m_jobExtraFields;
            const std::function<bool()> readFirst = std::exchange(m_jobReadFirst, {});
            lock.unlock();
            if (readFirst) {
                // The audio first (see seek()), unless the user moves on.
                QElapsedTimer waited;
                waited.start();
                while (waited.elapsed() < kReadFirstWaitMs && !readFirst()) {
                    {
                        std::lock_guard<std::mutex> l(m_mutex);
                        if (m_stop || gen != m_jobGen)
                            break;
                    }
                    QThread::msleep(5);
                }
                if (debugEngine())
                    qDebug("job at %llu: waited %lld ms for the audio to be read first", target, waited.elapsed());
            }
            target = restoreFromDisk(target, gen);
            runDecode(target, gen, extraFields);
            lock.lock();
            continue;
        }
        if (serviceWant(lock))
            continue;
        if (!m_paused && renderAheadLocked(lock, 1))
            continue;
        m_cv.wait(lock);
    }
}

void PreviewEngine::runDecode(quint64 target, quint64 jobGen, int extraFields)
{
    td::SourcePtr source;
    td::SpecPtr spec;
    td::CancelPtr cancel = std::make_shared<td::Cancel>();
    quint64 runId;
    quint64 decodeGen;
    bool lumaOnly;
    td::TapPtr tap;
    double spf = 1000;
    quint64 start = 0;
    quint64 giveUpSamples = 0; // no field this far after `start`: stop searching
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (jobGen != m_jobGen || m_stop)
            return;
        source = m_source;
        spec = m_spec;
        decodeGen = m_decodeGen;
        lumaOnly = m_lumaDecode;
        m_cancel = cancel;
        runId = ++m_runId;
        m_runActive = true;
        m_runFrom = target;
        m_runPos = target;
        spf = std::max(1000.0, spec->videoParams().rfSamplesPerField);
        const quint64 warmup = quint64((kFastWarmupFields + extraFields) * spf);
        start = target > warmup ? target - warmup : 0;
        // A run that finds no field within the playback buffer (at least one
        // second) gives up, as with the wrong input format or tape profile:
        // searching on to the end of a large capture shows nothing anyway.
        const double fieldRate = spec->videoParams().fieldRate > 0 ? spec->videoParams().fieldRate : 50.0;
        giveUpSamples = quint64(std::max(1.0, m_bufferSeconds) * fieldRate * spf) + warmup;
        tap = acquireTapLocked(start);
    }
    m_busy = true;
    QMetaObject::invokeMethod(this, [this] { emit busyChanged(true); }, Qt::QueuedConnection);

    // An error of a run superseded meanwhile (its input tap stopped) is not reported.
    auto superseded = [&] {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_stop || jobGen != m_jobGen || cancel->isTriggered();
    };
    QString error;
    QElapsedTimer openTimer;
    openTimer.start();
    std::unique_ptr<td::Session> session = td::Session::open(source, sessionSpec(spec, lumaOnly), start, &error, tap, cancel.get());
    const qint64 openMs = openTimer.elapsed();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (jobGen == m_jobGen) {
            m_tapHoldSet = false; // registered with the tap (or not using it)
            updateTapReserveLocked();
        }
    }
    static const bool debugTiming = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
    if (debugTiming)
        qDebug("run %llu: open at %llu (target %llu)%s took %lld ms", runId, start, target, tap ? " on the tap" : "", openMs);
    if (!session && !superseded()) {
        QMetaObject::invokeMethod(this, [this, error] { emit errorOccurred(error); }, Qt::QueuedConnection);
    }

    FieldPtr pendingFirst;   // first field waiting for its second
    std::shared_ptr<Frame> openFrame; // complete fields, waiting for `end`
    int frameIndex = 0;
    bool firstFrameSeen = false;
    bool reachedBoundary = false;
    quint64 lastProgress = start;  // RF position of the last field (for no-signal)
    bool reportedNoSignal = false;
    quint64 noSignalFrom = 0;
    QElapsedTimer clock;
    clock.start();
    int framesSinceClock = 0;

    auto finalize = [&](quint64 end) {
        if (!openFrame)
            return;
        openFrame->end = std::max(end, openFrame->begin + 1);
        openFrame->runId = runId;
        openFrame->indexInRun = frameIndex++;
        FramePtr done = openFrame;
        openFrame.reset();
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_decodeGen != decodeGen)
            return; // decoded with an older spec / decode mode
        if (!firstFrameSeen && m_jobGen == jobGen) {
            // No signal before the first frame: hand over to the helpers only
            // a few fields after the first frame actually found.
            const quint64 b = done->begin + quint64(kMainFields * spf);
            if (b > m_segBoundary) {
                m_segBoundary = b;
                m_segNext = std::max(m_segNext, b);
                updateTapReserveLocked();
            }
        }
        if (m_threads > 1 && m_jobGen == jobGen && done->begin >= m_segBoundary) {
            reachedBoundary = true; // segment helpers decode from here on
            return;
        }
        insertFrameLocked(done);
        if (!firstFrameSeen) {
            firstFrameSeen = true;
            m_runFrom = std::min(m_runFrom, done->begin);
            if (m_jobGen == jobGen) {
                // Frames decoded before this run had m_convergeFields fields of
                // history get a second, converged decode; the same pass also
                // fills a few frames before the seek point so stepping back is
                // instant.
                const quint64 back = quint64((m_convergeFields + kBackFields) * spf);
                m_convFrom = start > back ? start - back : 0;
                m_convTo = std::max(start + quint64((m_convergeFields + 1) * spf), done->begin + quint64(2 * spf));
                m_convGen = jobGen;
                m_convPending = true;
                m_cv.notify_all();
            }
        }
        ++framesSinceClock;
    };
    auto makeFrame = [&](const FieldPtr &a, const FieldPtr &b) {
        auto f = std::make_shared<Frame>();
        f->first = a;
        f->second = b;
        f->begin = a->fileLoc;
        return f;
    };

    bool eof = false;
    while (session) {
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_stop || m_jobGen != jobGen)
                break;
            serviceWant(lock);
            // Without render threads (1 decode thread) render at least as
            // many frames per pass as a chunk decodes (4 fields = 2 frames):
            // rendering 1 let the ready (rendered) frames grow at half the
            // decode rate, so playback ran dry although decoding was faster
            // than real time.
            renderAheadLocked(lock, m_threads > 1 ? 1 : 4);
            // Read-ahead limit: wait while enough is buffered after the current frame.
            while (!m_stop && m_jobGen == jobGen && m_current && m_deliveredSerial == m_wantSerial
                   && (aheadLocked() >= m_readAhead || m_paused)) {
                if (serviceWant(lock) || (!m_paused && renderAheadLocked(lock, 1)))
                    continue;
                m_busy = false;
                QMetaObject::invokeMethod(this, [this] { emit busyChanged(false); }, Qt::QueuedConnection);
                m_cv.wait(lock);
                serviceWant(lock);
                clock.restart();
                framesSinceClock = 0;
            }
            if (m_stop || m_jobGen != jobGen)
                break;
            if (!m_busy.exchange(true))
                QMetaObject::invokeMethod(this, [this] { emit busyChanged(true); }, Qt::QueuedConnection);
        }

        QElapsedTimer chunkTimer;
        chunkTimer.start();
        bool delivered;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            delivered = m_deliveredSerial == m_wantSerial;
        }
        td::DecodeChunk chunk = session->next(delivered ? 4 : 1, quint64(kNoSignalFields * spf), cancel.get());
        if (debugTiming)
            qDebug("run %llu: next -> %d fields in %lld ms (first %llu)", runId, int(chunk.fields.size()), chunkTimer.elapsed(),
                   chunk.fields.isEmpty() ? 0ull : chunk.fields.first()->fileLoc);
        if (chunk.error) {
            const QString msg = chunk.errorText;
            if (!superseded())
                QMetaObject::invokeMethod(this, [this, msg] { emit errorOccurred(msg); }, Qt::QueuedConnection);
            break;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_runPos = chunk.position;
        }
        if (chunk.fields.isEmpty()) {
            if (chunk.position >= lastProgress + quint64(kNoSignalFields * spf) || (chunk.eof && !firstFrameSeen)) {
                if (!reportedNoSignal) {
                    reportedNoSignal = true;
                    noSignalFrom = firstFrameSeen || openFrame || pendingFirst ? lastProgress + quint64(spf) : start;
                    // Close the frame before the gap; it must not span it.
                    if (pendingFirst) {
                        finalize(pendingFirst->fileLoc);
                        openFrame = makeFrame(pendingFirst, nullptr);
                        pendingFirst.reset();
                    }
                    finalize(noSignalFrom);
                }
                m_index.addNoSignal(noSignalFrom, chunk.position);
                const quint64 from = noSignalFrom, to = chunk.position;
                QMetaObject::invokeMethod(
                    this, [this, from, to] { emit noSignal(from, to, true); }, Qt::QueuedConnection);
                // If the wanted sample lies in this stretch, nothing can be shown yet.
                if (!firstFrameSeen && !openFrame && !pendingFirst && !chunk.eof && chunk.position >= start + giveUpSamples) {
                    if (!superseded())
                        QMetaObject::invokeMethod(
                            this, [this, from, to] { emit searchGaveUp(from, to); }, Qt::QueuedConnection);
                    break;
                }
            }
        }
        for (const FieldPtr &field : chunk.fields) {
            if (reportedNoSignal) {
                reportedNoSignal = false;
                m_index.addNoSignal(noSignalFrom, field->fileLoc);
                const quint64 from = noSignalFrom, to = field->fileLoc;
                QMetaObject::invokeMethod(
                    this, [this, from, to] { emit noSignal(from, to, false); }, Qt::QueuedConnection);
            }
            lastProgress = field->fileLoc;
            if (m_decodeGenNow != decodeGen)
                break; // an older spec's output: dropped (the loop ends at the next check)
            FieldSummary s;
            s.fileLoc = field->fileLoc;
            s.isFirstField = field->isFirstField;
            s.syncConf = field->syncConf;
            s.decodeFaults = field->decodeFaults;
            s.dropoutCount = field->dropouts.size();
            s.bPsnr = float(field->bPsnr);
            m_index.addField(s);

            // Pair fields into frames: a first field and the second after it.
            if (pendingFirst) {
                if (!field->isFirstField) {
                    finalize(pendingFirst->fileLoc);
                    openFrame = makeFrame(pendingFirst, field);
                    pendingFirst.reset();
                    // Show a seek result as soon as its two fields exist: insert
                    // it now with an estimated end (refined by finalize()).
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_deliveredSerial != m_wantSerial && m_jobGen == jobGen && m_decodeGen == decodeGen && !reachedBoundary
                        && extraFields == 0 && m_wantExact && m_want == target
                        && (field->fileLoc > target ? field->fileLoc - target : target - field->fileLoc) <= quint64(spf / 4)) {
                        // The shown frame is decoded again (settings change) and
                        // this decoder pairs its first field as a second one
                        // (a fresh decoder may disagree on the field order):
                        // none of its frames is that frame. Decode once more
                        // from a field earlier, which usually locks on with
                        // the other pairing; this run's frames are dropped.
                        static const bool debug = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
                        if (debug)
                            qDebug("run %llu: pairs the fields the other way at %llu: decoding again a field earlier", runId, target);
                        for (auto it = m_cache.begin(); it != m_cache.end();)
                            it = it->second.frame->runId == runId ? m_cache.erase(it) : std::next(it);
                        openFrame.reset();
                        startJobLocked(target);
                        m_jobExtraFields = 1;
                        m_cv.notify_all();
                        break;
                    }
                    if (m_deliveredSerial != m_wantSerial && m_jobGen == jobGen && m_decodeGen == decodeGen && !reachedBoundary) {
                        auto early = std::make_shared<Frame>(*openFrame);
                        early->end = field->fileLoc + (field->fileLoc - early->begin);
                        early->runId = runId;
                        insertFrameLocked(early, false);
                        m_cv.notify_all();
                    }
                    continue;
                }
                finalize(pendingFirst->fileLoc);
                openFrame = makeFrame(pendingFirst, nullptr); // lone first field
                pendingFirst.reset();
            }
            if (field->isFirstField) {
                finalize(field->fileLoc);
                pendingFirst = field;
            } else if (openFrame || firstFrameSeen) {
                finalize(field->fileLoc);
                openFrame = makeFrame(field, nullptr); // lone second field mid-run
            } // a second field at the very start of a run is dropped
        }
        if (framesSinceClock > 0 && clock.elapsed() > 250) {
            clock.restart();
            framesSinceClock = 0;
            std::lock_guard<std::mutex> lock(m_mutex);
            const int ahead = readyAheadLocked();
            QMetaObject::invokeMethod(this, [this, ahead] { emit bufferChanged(ahead); }, Qt::QueuedConnection);
        }
        if (reachedBoundary)
            break;
        if (chunk.eof) {
            eof = true;
            if (pendingFirst) {
                finalize(pendingFirst->fileLoc);
                openFrame = makeFrame(pendingFirst, nullptr);
                pendingFirst.reset();
            }
            if (openFrame) {
                const quint64 last = openFrame->second ? openFrame->second->fileLoc : openFrame->first->fileLoc;
                finalize(last + quint64(spf));
            }
            break;
        }
    }

    std::unique_lock<std::mutex> lock(m_mutex);
    if (m_runId == runId) {
        m_runActive = false;
        if (m_cancel == cancel)
            m_cancel.reset();
    }
    if (eof && m_jobGen == jobGen) {
        m_atEnd = true;
        // Wanted sample past the last frame: show the last frame we have.
        if (m_deliveredSerial != m_wantSerial && !m_cache.empty()) {
            FramePtr frame = findFrameLocked(m_want, false);
            if (!frame) {
                auto it = m_cache.upper_bound(m_want);
                frame = it == m_cache.begin() ? m_cache.begin()->second.frame : std::prev(it)->second.frame;
            }
            QImage img = renderLocked(lock, frame);
            deliverLocked(frame, img);
        }
        QMetaObject::invokeMethod(this, [this] { emit endReached(); }, Qt::QueuedConnection);
    }
    m_busy = false;
    QMetaObject::invokeMethod(this, [this] { emit busyChanged(false); }, Qt::QueuedConnection);
}

// --- segment helpers ----------------------------------------------------------

bool PreviewEngine::helperWorkLocked() const
{
    if (m_stop || m_helpersStop || m_paused || !m_source || !m_spec || !m_current)
        return false;
    // A seek (or the shown frame with new settings) not delivered yet: the
    // main run decodes it, and the helpers wait. They would read and decode
    // after the seek target at the same time, and with many of them, on a
    // spinning disk above all, delay the frame asked for by seconds.
    if (m_deliveredSerial != m_wantSerial)
        return false;
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    const quint64 len = m_source->lengthSamples();
    if (len && m_segNext >= len)
        return false;
    // Keep segments within the read-ahead window after the current frame.
    const quint64 horizon = m_current->end + quint64(double(m_readAhead) * 2.0 * spf);
    return m_segNext < horizon && aheadLocked() < m_readAhead;
}

void PreviewEngine::helperLoop(quint64 poolGen)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        m_cv.wait(lock, [this, poolGen] { return m_helpersStop || m_stop || m_poolGen != poolGen || helperWorkLocked(); });
        if (m_helpersStop || m_stop || m_poolGen != poolGen)
            return;
        const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
        const quint64 segStart = m_segNext;
        const quint64 segEnd = segStart + quint64(kSegmentFields * spf);
        m_segNext = segEnd;
        const quint64 gen = m_segGen;
        ++m_segActive;
        // The tap keeps the segment's input until its session is open.
        const quint64 warm = quint64(kWarmupFields * spf);
        m_tapPending.insert(segStart > warm ? segStart - warm : 0);
        updateTapReserveLocked();
        lock.unlock();
        decodeSegment(segStart, segEnd, gen);
        lock.lock();
        --m_segActive;
        m_cv.notify_all();
    }
}

void PreviewEngine::renderLoop(quint64 poolGen)
{
    // Renders frames ahead of the playhead in parallel with the worker. Waits
    // while a seek/settings change is not delivered yet: the worker renders
    // the wanted frame first (serviceWant), and frames after the old current
    // one are probably not wanted any more.
    std::unique_lock<std::mutex> lock(m_mutex);
    while (!m_stop && !m_helpersStop && m_poolGen == poolGen) {
        if (!m_paused && m_deliveredSerial == m_wantSerial && renderAheadLocked(lock, 1))
            continue;
        m_cv.wait(lock);
    }
}

void PreviewEngine::decodeSegment(quint64 segStart, quint64 segEnd, quint64 segGen)
{
    td::SourcePtr source;
    td::SpecPtr spec;
    quint64 runId;
    bool lumaOnly;
    td::TapPtr tap;
    // The tap keeps this segment's input (helperLoop()) until the session is open.
    struct PendingOpen
    {
        PreviewEngine *e;
        quint64 key;
        bool active = true;
        void release()
        {
            if (!active)
                return;
            active = false;
            std::lock_guard<std::mutex> lock(e->m_mutex);
            auto it = e->m_tapPending.find(key);
            if (it != e->m_tapPending.end())
                e->m_tapPending.erase(it);
            e->updateTapReserveLocked();
        }
        ~PendingOpen() { release(); }
    };
    double spf = 1000;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        spf = std::max(1000.0, videoParams().rfSamplesPerField);
    }
    const quint64 start = segStart > quint64(kWarmupFields * spf) ? segStart - quint64(kWarmupFields * spf) : 0;
    PendingOpen pending{this, start};
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (segGen != m_segGen)
            return;
        source = m_source;
        spec = m_spec;
        lumaOnly = m_lumaDecode;
        runId = ++m_segRunId;
        if (m_seqRead)
            tap = m_tap;
    }
    if (!source || !spec)
        return;
    td::Cancel cancel; // before the session: it may wait for the tap with it
    QString error;
    std::unique_ptr<td::Session> session = td::Session::open(source, sessionSpec(spec, lumaOnly), start, &error, tap, &cancel);
    pending.release();
    if (!session)
        return;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (segGen != m_segGen)
            return; // superseded while opening
        m_segCancels.push_back(&cancel);
    }
    struct Unregister {
        PreviewEngine *e;
        td::Cancel *c;
        ~Unregister()
        {
            std::lock_guard<std::mutex> lock(e->m_mutex);
            auto &v = e->m_segCancels;
            v.erase(std::remove(v.begin(), v.end(), c), v.end());
        }
    } unregister{this, &cancel};
    FieldPtr pendingFirst;
    std::shared_ptr<Frame> openFrame;
    int index = 0;
    bool done = false;
    auto finalize = [&](quint64 end) {
        if (!openFrame)
            return;
        openFrame->end = std::max(end, openFrame->begin + 1);
        openFrame->runId = runId;
        openFrame->indexInRun = index++;
        FramePtr f = openFrame;
        openFrame.reset();
        if (f->begin < segStart)
            return; // warm-up
        if (f->begin >= segEnd) {
            done = true; // belongs to the next segment
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (segGen == m_segGen)
                insertFrameLocked(f);
        }
        m_cv.notify_all(); // render threads render it, waiting players re-check
    };
    auto makeFrame = [](const FieldPtr &a, const FieldPtr &b) {
        auto f = std::make_shared<Frame>();
        f->first = a;
        f->second = b;
        f->begin = a->fileLoc;
        return f;
    };
    bool seenFirst = false;
    while (!done) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (segGen != m_segGen || m_stop || m_helpersStop)
                return;
        }
        td::DecodeChunk chunk = session->next(4, quint64(kNoSignalFields * spf), &cancel);
        if (chunk.error)
            return;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (segGen != m_segGen)
                return; // superseded (seek, spec change): drop the chunk
        }
        for (const FieldPtr &field : chunk.fields) {
            FieldSummary s;
            s.fileLoc = field->fileLoc;
            s.isFirstField = field->isFirstField;
            s.syncConf = field->syncConf;
            s.decodeFaults = field->decodeFaults;
            s.dropoutCount = field->dropouts.size();
            s.bPsnr = float(field->bPsnr);
            m_index.addField(s);
            if (pendingFirst) {
                if (!field->isFirstField) {
                    finalize(pendingFirst->fileLoc);
                    openFrame = makeFrame(pendingFirst, field);
                    pendingFirst.reset();
                    continue;
                }
                finalize(pendingFirst->fileLoc);
                openFrame = makeFrame(pendingFirst, nullptr);
                pendingFirst.reset();
            }
            if (field->isFirstField) {
                finalize(field->fileLoc);
                pendingFirst = field;
                seenFirst = true;
            } else if (seenFirst) {
                finalize(field->fileLoc);
                openFrame = makeFrame(field, nullptr);
            }
        }
        if (chunk.eof) {
            if (pendingFirst) {
                finalize(pendingFirst->fileLoc);
                openFrame = makeFrame(pendingFirst, nullptr);
            }
            if (openFrame)
                finalize((openFrame->second ? openFrame->second->fileLoc : openFrame->first->fileLoc) + quint64(spf));
            // The end of the capture (the main run, which sets this too,
            // stops at the segment boundary when helpers decode on).
            std::lock_guard<std::mutex> lock(m_mutex);
            if (segGen == m_segGen)
                m_atEnd = true;
            break;
        }
        if (chunk.fields.isEmpty() && chunk.position >= segEnd)
            break; // no signal through the rest of the segment
    }
    m_cv.notify_all();
}

// --- converge pass (two-stage seek) -------------------------------------------

static bool samePlanes(const FieldPtr &a, const FieldPtr &b)
{
    if (!a || !b)
        return a == b;
    return a->luma == b->luma && a->chroma == b->chroma;
}

void PreviewEngine::mergeConvergedLocked(const FramePtr &frame)
{
    const double spf = std::max(1000.0, videoParams().rfSamplesPerField);
    const quint64 tol = quint64(spf / 4);
    auto it = m_cache.lower_bound(frame->begin > tol ? frame->begin - tol : 0);
    if (it != m_cache.end() && it->first <= frame->begin + tol) {
        const FramePtr old = it->second.frame;
        if (samePlanes(old->first, frame->first) && samePlanes(old->second, frame->second))
            return; // the fast pass was already exact
        const bool wasCurrent = m_current == old;
        m_cache.erase(it);
        insertFrameLocked(frame, false);
        if (wasCurrent) {
            // Re-render and re-deliver the converged picture (this frame
            // only, not the one "containing" a sample of it).
            const bool delivered = m_deliveredSerial == m_wantSerial;
            m_current = frame;
            if (delivered && !m_wantExact) {
                m_want = frame->begin;
                m_wantExact = true;
            }
            ++m_wantSerial;
        }
        static const bool debug = qEnvironmentVariableIsSet("TDGUI_DEBUG_ENGINE");
        if (debug)
            qDebug("converge: replaced frame %llu%s", frame->begin, wasCurrent ? " (current)" : "");
        QMetaObject::invokeMethod(this, [this] { emit converged(1); }, Qt::QueuedConnection);
        return;
    }
    insertFrameLocked(frame, false); // new frame before the fast pass's start (step back)
}

void PreviewEngine::convergeLoop()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (;;) {
        m_cv.wait(lock, [this] { return m_stop || m_convPending; });
        if (m_stop)
            return;
        m_convPending = false;
        const quint64 from = m_convFrom, to = m_convTo, gen = m_convGen;
        lock.unlock();
        convergeRange(from, to, gen);
        lock.lock();
        m_cv.notify_all();
    }
}

void PreviewEngine::convergeRange(quint64 from, quint64 to, quint64 gen)
{
    td::SourcePtr source;
    td::SpecPtr spec;
    quint64 runId;
    bool lumaOnly;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen != m_jobGen || m_stop)
            return;
        source = m_source;
        spec = m_spec;
        lumaOnly = m_lumaDecode;
        runId = ++m_segRunId;
    }
    if (!source || !spec)
        return;
    const double spf = std::max(1000.0, spec->videoParams().rfSamplesPerField);
    td::Cancel cancel;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen != m_jobGen || m_stop)
            return;
        m_convCancel = &cancel; // a new job triggers it (startJobLocked())
    }
    struct Unregister
    {
        PreviewEngine *e;
        ~Unregister()
        {
            std::lock_guard<std::mutex> lock(e->m_mutex);
            e->m_convCancel = nullptr;
        }
    } unregister{this};
    QString error;
    // The cancel also stops its reads from the disk: a seek meanwhile has the disk to itself.
    std::unique_ptr<td::Session> session = td::Session::open(source, sessionSpec(spec, lumaOnly), from, &error, nullptr, &cancel);
    if (!session)
        return;
    FieldPtr pendingFirst;
    std::shared_ptr<Frame> openFrame;
    bool done = false;
    // Its own first fields lack history too: keep frames from
    // max(2, converge) fields in.
    int convergeFields;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        convergeFields = m_convergeFields;
    }
    const quint64 keepFrom = from + quint64(std::max(2, convergeFields) * spf);
    auto finalize = [&](quint64 end) {
        if (!openFrame)
            return;
        openFrame->end = std::max(end, openFrame->begin + 1);
        openFrame->runId = runId;
        FramePtr f = openFrame;
        openFrame.reset();
        if (f->begin >= to) {
            done = true;
            return;
        }
        if (f->begin < keepFrom)
            return;
        std::lock_guard<std::mutex> lock(m_mutex);
        if (gen == m_jobGen)
            mergeConvergedLocked(f);
        m_cv.notify_all();
    };
    while (!done) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (gen != m_jobGen || m_stop)
                return; // cancelled by a newer seek
        }
        td::DecodeChunk chunk = session->next(2, quint64(kNoSignalFields * spf), &cancel);
        if (cancel.isTriggered())
            return;
        if (chunk.error || (chunk.fields.isEmpty() && (chunk.eof || chunk.position >= to)))
            break;
        for (const FieldPtr &field : chunk.fields) {
            if (pendingFirst) {
                finalize(pendingFirst->fileLoc);
                auto f = std::make_shared<Frame>();
                f->first = pendingFirst;
                f->begin = pendingFirst->fileLoc;
                if (!field->isFirstField) {
                    f->second = field;
                    openFrame = f;
                    pendingFirst.reset();
                    continue;
                }
                openFrame = f;
                pendingFirst.reset();
            }
            if (field->isFirstField) {
                finalize(field->fileLoc);
                pendingFirst = field;
            }
        }
        if (chunk.eof)
            break;
    }
}
