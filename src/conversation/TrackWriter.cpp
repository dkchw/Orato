#include "TrackWriter.h"
#include "SecurityUtils.h"
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QJsonDocument>
#include <QStorageInfo>
#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <QDebug>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unistd.h>
#include <sys/stat.h>

namespace OratoV2 {

namespace {

#pragma pack(push, 1)
struct ExtendedWavHeader {
    char riffTag[4] = {'R', 'I', 'F', 'F'};
    uint32_t riffSize = 0;
    char waveTag[4] = {'W', 'A', 'V', 'E'};
    char fmtTag[4] = {'f', 'm', 't', ' '};
    uint32_t fmtSize = 16;
    uint16_t audioFormat = 1; // 1 = PCM int16, 3 = IEEE float32
    uint16_t numChannels = 1;
    uint32_t sampleRate = 48000;
    uint32_t byteRate = 96000;
    uint16_t blockAlign = 2;
    uint16_t bitsPerSample = 16;
    char dataTag[4] = {'d', 'a', 't', 'a'};
    uint32_t dataSize = 0;
};
#pragma pack(pop)

ExtendedWavHeader makeWavHeader(const AudioFormatSpec &fmt, uint32_t dataBytes) {
    ExtendedWavHeader h;
    bool isFloat = (fmt.sampleFormat == "f32le" || fmt.bytesPerSample == 4);
    h.audioFormat = isFloat ? 3 : 1;
    h.numChannels = static_cast<uint16_t>(fmt.channels);
    h.sampleRate = static_cast<uint32_t>(fmt.sampleRateHz);
    h.bitsPerSample = isFloat ? 32 : 16;
    h.blockAlign = static_cast<uint16_t>(fmt.channels * (h.bitsPerSample / 8));
    h.byteRate = h.sampleRate * h.blockAlign;
    h.dataSize = dataBytes;
    h.riffSize = 36u + dataBytes;
    return h;
}

bool patchWavHeader(QFile &f, const AudioFormatSpec &fmt, qint64 dataBytes, bool fsyncNow) {
    if (!f.isOpen()) return false;
    qint64 savedPos = f.pos();
    uint32_t clamped = static_cast<uint32_t>(std::min<qint64>(dataBytes, 0xFFFF0000LL));
    ExtendedWavHeader h = makeWavHeader(fmt, clamped);
    if (!f.seek(0)) return false;
    if (f.write(reinterpret_cast<const char*>(&h), sizeof(h)) != sizeof(h)) return false;
    f.flush();
    if (fsyncNow && f.handle() >= 0) {
        ::fsync(f.handle());
    }
    f.seek(savedPos);
    return true;
}

void writeJsonlFileAtomic(const QString &path, const QJsonArray &items) {
    QByteArray out;
    for (const auto &v : items) {
        out.append(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
        out.append('\n');
    }
    SecurityUtils::writeFileAtomic(path, out, true);
}

QJsonArray readJsonlFile(const QString &path) {
    QJsonArray arr;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return arr;
    while (!f.atEnd()) {
        QByteArray line = f.readLine().trimmed();
        if (line.isEmpty()) continue;
        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            arr.append(doc.object());
        }
        // Tolerate a truncated trailing line during crash recovery
    }
    return arr;
}

} // namespace

WavChunkHeaderInfo inspectWavFile(const QString &path) {
    WavChunkHeaderInfo info;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return info;
    const qint64 fileSize = f.size();
    if (fileSize < 44) return info;

    QByteArray hdr = f.read(44);
    if (std::memcmp(hdr.constData(), "RIFF", 4) != 0 ||
        std::memcmp(hdr.constData() + 8, "WAVE", 4) != 0) {
        return info;
    }

    qint64 offset = 12;
    uint16_t audioFormat = 1;
    uint16_t channels = 1;
    uint32_t sampleRate = 48000;
    uint16_t bitsPerSample = 16;
    qint64 dataOffset = -1;
    qint64 dataBytes = 0;

    while (offset + 8 <= fileSize) {
        if (!f.seek(offset)) break;
        QByteArray ch = f.read(8);
        if (ch.size() < 8) break;
        char id[4];
        std::memcpy(id, ch.constData(), 4);
        uint32_t sz = 0;
        std::memcpy(&sz, ch.constData() + 4, 4);
        offset += 8;

        if (std::memcmp(id, "fmt ", 4) == 0 && sz >= 16) {
            QByteArray fmtBytes = f.read(16);
            if (fmtBytes.size() < 16) break;
            std::memcpy(&audioFormat, fmtBytes.constData(), 2);
            std::memcpy(&channels, fmtBytes.constData() + 2, 2);
            std::memcpy(&sampleRate, fmtBytes.constData() + 4, 4);
            std::memcpy(&bitsPerSample, fmtBytes.constData() + 14, 2);
        } else if (std::memcmp(id, "data", 4) == 0) {
            dataOffset = offset;
            dataBytes = std::min<qint64>(sz, fileSize - offset);
            break;
        }
        offset += sz + (sz & 1);
    }

    if (dataOffset < 0 || channels == 0 || sampleRate == 0 || (bitsPerSample != 16 && bitsPerSample != 32)) {
        return info;
    }

    info.valid = true;
    info.format.sampleRateHz = static_cast<int>(sampleRate);
    info.format.channels = static_cast<int>(channels);
    info.format.bytesPerSample = bitsPerSample / 8;
    info.format.sampleFormat = (audioFormat == 3 && bitsPerSample == 32)
        ? QStringLiteral("f32le") : QStringLiteral("pcm_s16le");
    info.dataOffset = dataOffset;
    qint64 actualBytes = fileSize - dataOffset;
    info.dataBytes = std::max<qint64>(0, actualBytes - (actualBytes % info.format.frameBytes()));
    info.frameCount = info.dataBytes / info.format.frameBytes();
    // Respect declared dataBytes when smaller than file (standard padding), unless truncated
    if (dataBytes > 0 && dataBytes < info.dataBytes) {
        qint64 declaredAligned = dataBytes - (dataBytes % info.format.frameBytes());
        info.dataBytes = declaredAligned;
        info.frameCount = declaredAligned / info.format.frameBytes();
    }
    return info;
}

bool writeLosslessWavFile(const QString &path, const QByteArray &pcmBytes, const AudioFormatSpec &fmt, QString *errorOut) {
    if (!fmt.isValid()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid audio format");
        return false;
    }
    ExtendedWavHeader h = makeWavHeader(fmt, static_cast<uint32_t>(pcmBytes.size()));
    QByteArray full;
    full.reserve(static_cast<int>(sizeof(h)) + pcmBytes.size());
    full.append(reinterpret_cast<const char*>(&h), sizeof(h));
    full.append(pcmBytes);
    return SecurityUtils::writeFileAtomic(path, full, true, errorOut);
}

QByteArray readWavFrames(const QString &path, qint64 startFrame, qint64 maxFrames, AudioFormatSpec *outFmt) {
    WavChunkHeaderInfo info = inspectWavFile(path);
    if (!info.valid) return {};
    if (outFmt) *outFmt = info.format;
    if (startFrame < 0 || startFrame >= info.frameCount || maxFrames <= 0) return {};

    qint64 count = std::min(maxFrames, info.frameCount - startFrame);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    qint64 bytePos = info.dataOffset + startFrame * info.format.frameBytes();
    if (!f.seek(bytePos)) return {};
    return f.read(count * info.format.frameBytes());
}

// -----------------------------------------------------------------------------
// TrackWriter
// -----------------------------------------------------------------------------
TrackWriter::TrackWriter(const QString &takeDir,
                         const TakeManifest &initialManifest,
                         const Options &options,
                         QObject *parent)
    : QObject(parent)
    , m_takeDir(takeDir)
    , m_options(options)
    , m_manifest(initialManifest) {
    SecurityUtils::ensurePrivateDir(m_takeDir);
    SecurityUtils::ensurePrivateDir(m_takeDir + "/audio/mic");
    SecurityUtils::ensurePrivateDir(m_takeDir + "/audio/sent");
    SecurityUtils::ensurePrivateDir(m_takeDir + "/audio/received");
    SecurityUtils::ensurePrivateDir(m_takeDir + "/audio/rendered");
    SecurityUtils::ensurePrivateDir(m_takeDir + "/timeline");
    SecurityUtils::ensurePrivateDir(m_takeDir + "/providers");
    SecurityUtils::ensurePrivateDir(m_takeDir + "/review");
    SecurityUtils::ensurePrivateDir(m_takeDir + "/cache");

    // Seed counters from existing chunks if reopening an existing take
    for (const auto &c : m_manifest.chunks) {
        m_trackChunkCounters[c.track] = m_trackChunkCounters.value(c.track, 0) + 1;
    }
    QList<TimelineEvent> existingEvents = loadEvents(m_takeDir);
    for (const auto &ev : existingEvents) {
        if (ev.seq > m_lastEventSeq) m_lastEventSeq = ev.seq;
    }
}

TrackWriter::~TrackWriter() {
    stopAndFlush(false);
}

void TrackWriter::start() {
    if (m_running.exchange(true)) return;
    m_stopRequested.store(false);
    m_workerThread = QThread::create([this]() { runWorkerLoop(); });
    m_workerThread->setObjectName("OratoTrackWriter");
    m_workerThread->start();
}

void TrackWriter::stopAndFlush(bool sealTake) {
    if (!m_running.load()) {
        if (sealTake) {
            std::lock_guard<std::mutex> lock(m_manifestMutex);
            performCheckpointLocked(true);
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_stopRequested.store(true);
        if (sealTake) {
            WriteJob cp;
            cp.kind = WriteJob::Kind::Checkpoint;
            cp.seal = true;
            m_queue.push_back(std::move(cp));
        }
        m_queueCond.notify_all();
    }

    if (m_workerThread) {
        m_workerThread->wait();
        delete m_workerThread;
        m_workerThread = nullptr;
    }
    m_running.store(false);
}

bool TrackWriter::appendAudioBlock(TrackKind track,
                                   const QByteArray &pcmBytes,
                                   const AudioFormatSpec &format,
                                   qint64 startFrame,
                                   qint64 startUs,
                                   const QString &responseId,
                                   const QString &epochId,
                                   int seq) {
    if (pcmBytes.isEmpty() || !format.isValid()) return false;
    if (m_fatalDiskError.load()) {
        m_droppedBlocks.fetch_add(1);
        emit blockDropped(track, m_droppedBlocks.load());
        return false;
    }

    if (m_queuedBytes.load() + pcmBytes.size() > m_options.maxQueuedBytes) {
        qint64 total = m_droppedBlocks.fetch_add(1) + 1;
        {
            std::lock_guard<std::mutex> lock(m_manifestMutex);
            m_manifest.droppedBlocks = total;
        }
        emit blockDropped(track, total);
        return false;
    }

    WriteJob job;
    job.kind = WriteJob::Kind::Audio;
    job.track = track;
    job.bytes = pcmBytes;
    job.format = format;
    job.startFrame = startFrame;
    job.startUs = startUs;
    job.responseId = responseId;
    job.epochId = epochId;
    job.seq = seq;

    m_queuedBytes.fetch_add(pcmBytes.size());
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_queue.push_back(std::move(job));
        m_queueCond.notify_one();
    }
    return true;
}

void TrackWriter::appendEvent(const TimelineEvent &ev) {
    WriteJob job;
    job.kind = WriteJob::Kind::Event;
    TimelineEvent copy = ev;
    {
        std::lock_guard<std::mutex> lock(m_manifestMutex);
        if (copy.seq <= 0) copy.seq = ++m_lastEventSeq;
        else if (copy.seq > m_lastEventSeq) m_lastEventSeq = copy.seq;
    }
    job.json = copy.toJson();

    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_queue.push_back(std::move(job));
    m_queueCond.notify_one();
}

void TrackWriter::appendProviderLog(const QString &provider, const QString &epochId, const QJsonObject &entry) {
    WriteJob job;
    job.kind = WriteJob::Kind::ProviderLog;
    job.provider = provider.isEmpty() ? QStringLiteral("unknown") : provider;
    job.epochId = epochId.isEmpty() ? QStringLiteral("epoch_0") : epochId;
    job.json = SecurityUtils::sanitizeJson(entry);

    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_queue.push_back(std::move(job));
    m_queueCond.notify_one();
}

void TrackWriter::saveCues(const QList<TranscriptCue> &cues) {
    if (!m_running.load()) {
        QJsonArray arr;
        for (const auto &c : cues) arr.append(c.toJson());
        writeJsonlFileAtomic(m_takeDir + "/review/cues.jsonl", arr);
        return;
    }
    WriteJob job;
    job.kind = WriteJob::Kind::SaveCues;
    job.cues = cues;
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_queue.push_back(std::move(job));
    m_queueCond.notify_one();
}

void TrackWriter::saveFeedbackRuns(const QList<FeedbackRun> &runs) {
    if (!m_running.load()) {
        QJsonArray arr;
        for (const auto &r : runs) arr.append(r.toJson());
        writeJsonlFileAtomic(m_takeDir + "/review/feedback.jsonl", arr);
        return;
    }
    WriteJob job;
    job.kind = WriteJob::Kind::SaveFeedback;
    job.feedbackRuns = runs;
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_queue.push_back(std::move(job));
    m_queueCond.notify_one();
}

void TrackWriter::saveUsageSnapshot(const QList<UsageRecord> &records) {
    QJsonArray arr;
    for (const auto &r : records) arr.append(r.toJson());
    QJsonObject root{{"schema", kManifestSchemaVersion}, {"records", arr}};
    QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (!m_running.load()) {
        SecurityUtils::writeFileAtomic(m_takeDir + "/usage.json", bytes, true);
        return;
    }
    WriteJob job;
    job.kind = WriteJob::Kind::SaveUsage;
    job.bytes = bytes;
    std::lock_guard<std::mutex> lock(m_queueMutex);
    m_queue.push_back(std::move(job));
    m_queueCond.notify_one();
}

void TrackWriter::updateManifestMetadata(const std::function<void(TakeManifest&)> &mutator) {
    std::lock_guard<std::mutex> lock(m_manifestMutex);
    mutator(m_manifest);
}

TakeManifest TrackWriter::manifest() const {
    std::lock_guard<std::mutex> lock(m_manifestMutex);
    return m_manifest;
}

QString TrackWriter::lastError() const {
    std::lock_guard<std::mutex> lock(m_errorMutex);
    return m_lastError;
}

bool TrackWriter::checkpoint(bool waitForCompletion) {
    if (!m_running.load()) {
        std::lock_guard<std::mutex> lock(m_manifestMutex);
        return performCheckpointLocked(false);
    }

    quint64 targetSeq = 0;
    {
        std::unique_lock<std::mutex> lock(m_queueMutex);
        targetSeq = m_completedCheckpoints + 1;
        WriteJob cp;
        cp.kind = WriteJob::Kind::Checkpoint;
        cp.seal = false;
        m_queue.push_back(std::move(cp));
        m_queueCond.notify_one();

        if (waitForCompletion) {
            m_doneCond.wait(lock, [this, targetSeq]() {
                return m_completedCheckpoints >= targetSeq || !m_running.load();
            });
        }
    }
    return !m_fatalDiskError.load();
}

void TrackWriter::runWorkerLoop() {
    m_lastCheckpointMonoMs = QDateTime::currentMSecsSinceEpoch();

    while (true) {
        std::deque<WriteJob> batch;
        {
            std::unique_lock<std::mutex> lock(m_queueMutex);
            if (m_queue.empty() && !m_stopRequested.load()) {
                m_queueCond.wait_for(lock, std::chrono::milliseconds(500));
            }
            if (m_queue.empty() && m_stopRequested.load()) {
                break;
            }
            batch.swap(m_queue);
        }

        for (const auto &job : batch) {
            processJob(job);
            if (job.kind == WriteJob::Kind::Audio) {
                m_queuedBytes.fetch_sub(job.bytes.size());
            }
        }

        qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (nowMs - m_lastCheckpointMonoMs >= m_options.checkpointIntervalMs) {
            std::lock_guard<std::mutex> lock(m_manifestMutex);
            performCheckpointLocked(false);
            m_lastCheckpointMonoMs = nowMs;
        }
    }

    // Close and finalize all open chunks cleanly
    {
        std::lock_guard<std::mutex> lock(m_manifestMutex);
        for (auto it = m_openChunks.begin(); it != m_openChunks.end(); ++it) {
            OpenChunk *c = it.value();
            if (c) {
                flushChunkHeader(*c, true);
                flushPeaks(it.key(), *c);
                c->ref.sha256 = SecurityUtils::sha256File(m_takeDir + "/" + c->ref.relativePath);
                m_manifest.chunks.append(c->ref);
                delete c;
            }
        }
        m_openChunks.clear();
        performCheckpointLocked(false);
    }

    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_completedCheckpoints++;
        m_doneCond.notify_all();
    }
}

void TrackWriter::processJob(const WriteJob &job) {
    switch (job.kind) {
        case WriteJob::Kind::Audio:
            handleAudioWrite(job);
            break;
        case WriteJob::Kind::Event: {
            QByteArray line = QJsonDocument(job.json).toJson(QJsonDocument::Compact);
            QString err;
            if (!SecurityUtils::appendLineDurable(m_takeDir + "/timeline/events.jsonl", line, true, false, &err)) {
                m_fatalDiskError.store(true);
                { std::lock_guard<std::mutex> l(m_errorMutex); m_lastError = err; }
                emit diskErrorOccurred(err);
            }
            break;
        }
        case WriteJob::Kind::ProviderLog: {
            QString safeProv = job.provider;
            safeProv.replace(QRegularExpression("[^A-Za-z0-9_\\-]"), "_");
            QString safeEpoch = job.epochId;
            safeEpoch.replace(QRegularExpression("[^A-Za-z0-9_\\-]"), "_");
            QString path = QString("%1/providers/%2/%3.jsonl").arg(m_takeDir, safeProv, safeEpoch);
            QByteArray line = QJsonDocument(job.json).toJson(QJsonDocument::Compact);
            SecurityUtils::appendLineDurable(path, line, true, false);
            break;
        }
        case WriteJob::Kind::SaveCues: {
            QJsonArray arr;
            for (const auto &c : job.cues) arr.append(c.toJson());
            writeJsonlFileAtomic(m_takeDir + "/review/cues.jsonl", arr);
            break;
        }
        case WriteJob::Kind::SaveFeedback: {
            QJsonArray arr;
            for (const auto &r : job.feedbackRuns) arr.append(r.toJson());
            writeJsonlFileAtomic(m_takeDir + "/review/feedback.jsonl", arr);
            break;
        }
        case WriteJob::Kind::SaveUsage:
            SecurityUtils::writeFileAtomic(m_takeDir + "/usage.json", job.bytes, true);
            break;
        case WriteJob::Kind::Checkpoint: {
            {
                std::lock_guard<std::mutex> lock(m_manifestMutex);
                performCheckpointLocked(job.seal);
            }
            m_lastCheckpointMonoMs = QDateTime::currentMSecsSinceEpoch();
            std::lock_guard<std::mutex> qLock(m_queueMutex);
            m_completedCheckpoints++;
            m_doneCond.notify_all();
            break;
        }
    }
}

bool TrackWriter::checkDiskFloor() {
    if (m_simulateDiskFull.load()) {
        QString err = QStringLiteral("Simulated disk full condition — capture stopped safely.");
        m_fatalDiskError.store(true);
        { std::lock_guard<std::mutex> l(m_errorMutex); m_lastError = err; }
        { std::lock_guard<std::mutex> l(m_manifestMutex); m_manifest.status = "error"; m_manifest.lastError = err; }
        emit diskErrorOccurred(err);
        return false;
    }
    if (!m_options.checkDiskSpace) return true;
    QStorageInfo storage(m_takeDir);
    if (storage.isValid() && storage.isReady()) {
        qint64 freeBytes = storage.bytesAvailable();
        if (freeBytes < m_options.minFreeDiskBytes) {
            QString err = QStringLiteral("Free disk space (%1 MB) reached safety floor (%2 MB). Stopping safely to preserve archive.")
                              .arg(freeBytes / (1024 * 1024))
                              .arg(m_options.minFreeDiskBytes / (1024 * 1024));
            emit lowDiskWarning(freeBytes, m_options.minFreeDiskBytes);
            m_fatalDiskError.store(true);
            { std::lock_guard<std::mutex> l(m_errorMutex); m_lastError = err; }
            { std::lock_guard<std::mutex> l(m_manifestMutex); m_manifest.status = "error"; m_manifest.lastError = err; }
            emit diskErrorOccurred(err);
            return false;
        } else if (freeBytes < m_options.minFreeDiskBytes * 2) {
            emit lowDiskWarning(freeBytes, m_options.minFreeDiskBytes);
        }
    }
    return true;
}

QString TrackWriter::makeRelativeChunkPath(TrackKind track, int index, const QString &responseId, int seq) const {
    QString dir = QStringLiteral("audio/") + toString(track);
    if (track == TrackKind::Received && !responseId.isEmpty()) {
        QString safeResp = responseId;
        safeResp.replace(QRegularExpression("[^A-Za-z0-9_\\-]"), "_");
        return QString("%1/%2_%3.wav").arg(dir, safeResp).arg(seq > 0 ? seq : index, 4, 10, QChar('0'));
    }
    return QString("%1/chunk_%2.wav").arg(dir).arg(index, 5, 10, QChar('0'));
}

void TrackWriter::accumulatePeaks(OpenChunk &chunk, const QByteArray &pcmBytes, const AudioFormatSpec &fmt) {
    const int bucketFrames = std::max(1, fmt.sampleRateHz / 100); // 10ms resolution peak cache
    const int channels = fmt.channels;
    if (fmt.sampleFormat == "f32le" || fmt.bytesPerSample == 4) {
        const float *samples = reinterpret_cast<const float*>(pcmBytes.constData());
        qint64 frames = pcmBytes.size() / fmt.frameBytes();
        for (qint64 f = 0; f < frames; ++f) {
            float v = 0.0f;
            for (int c = 0; c < channels; ++c) v += samples[f * channels + c];
            v /= channels;
            if (v < chunk.peakMin) chunk.peakMin = v;
            if (v > chunk.peakMax) chunk.peakMax = v;
            chunk.peakAccFrames++;
            if (chunk.peakAccFrames >= bucketFrames) {
                chunk.pendingPeaks.append({chunk.peakMin, chunk.peakMax});
                chunk.peakAccFrames = 0;
                chunk.peakMin = 0.0f;
                chunk.peakMax = 0.0f;
            }
        }
    } else {
        const int16_t *samples = reinterpret_cast<const int16_t*>(pcmBytes.constData());
        qint64 frames = pcmBytes.size() / fmt.frameBytes();
        for (qint64 f = 0; f < frames; ++f) {
            float v = 0.0f;
            for (int c = 0; c < channels; ++c) v += static_cast<float>(samples[f * channels + c]) / 32768.0f;
            v /= channels;
            if (v < chunk.peakMin) chunk.peakMin = v;
            if (v > chunk.peakMax) chunk.peakMax = v;
            chunk.peakAccFrames++;
            if (chunk.peakAccFrames >= bucketFrames) {
                chunk.pendingPeaks.append({chunk.peakMin, chunk.peakMax});
                chunk.peakAccFrames = 0;
                chunk.peakMin = 0.0f;
                chunk.peakMax = 0.0f;
            }
        }
    }
}

void TrackWriter::flushPeaks(TrackKind track, OpenChunk &chunk) {
    if (chunk.peakAccFrames > 0) {
        chunk.pendingPeaks.append({chunk.peakMin, chunk.peakMax});
        chunk.peakAccFrames = 0;
        chunk.peakMin = 0.0f;
        chunk.peakMax = 0.0f;
    }
    if (chunk.pendingPeaks.isEmpty()) return;
    QString peakPath = QString("%1/cache/peaks_%2.bin").arg(m_takeDir, toString(track));
    QFile pf(peakPath);
    if (pf.open(QIODevice::WriteOnly | QIODevice::Append)) {
        pf.write(reinterpret_cast<const char*>(chunk.pendingPeaks.constData()),
                 chunk.pendingPeaks.size() * static_cast<qint64>(sizeof(PeakPair)));
        pf.close();
        ::chmod(QFile::encodeName(peakPath).constData(), 0600);
    }
    chunk.pendingPeaks.clear();
}

void TrackWriter::flushChunkHeader(OpenChunk &chunk, bool fsyncNow) {
    if (!chunk.file.isOpen()) return;
    patchWavHeader(chunk.file, chunk.format, chunk.bytesWritten, fsyncNow);
    chunk.dirtyHeader = false;
}

void TrackWriter::rotateTrackChunk(TrackKind track, bool finalizeHash) {
    OpenChunk *c = m_openChunks.value(track, nullptr);
    if (!c) return;
    flushChunkHeader(*c, true);
    flushPeaks(track, *c);
    c->file.close();
    if (finalizeHash) {
        c->ref.sha256 = SecurityUtils::sha256File(m_takeDir + "/" + c->ref.relativePath);
    }
    m_manifest.chunks.append(c->ref);
    delete c;
    m_openChunks.remove(track);
}

void TrackWriter::handleAudioWrite(const WriteJob &job) {
    if (!checkDiskFloor()) return;

    std::lock_guard<std::mutex> lock(m_manifestMutex);
    OpenChunk *c = m_openChunks.value(job.track, nullptr);

    bool needRotate = false;
    if (c) {
        if (c->format != job.format) needRotate = true;
        if (job.track == TrackKind::Received && c->ref.responseId != job.responseId) needRotate = true;
        qint64 maxChunkUs = m_options.chunkDurationSec * 1'000'000LL;
        if (job.track != TrackKind::Received && (job.startUs - c->openedAtUs) >= maxChunkUs) needRotate = true;
    }

    if (needRotate) {
        rotateTrackChunk(job.track, true);
        c = nullptr;
    }

    if (!c) {
        int idx = m_trackChunkCounters.value(job.track, 0) + 1;
        m_trackChunkCounters[job.track] = idx;
        QString relPath = makeRelativeChunkPath(job.track, idx, job.responseId, job.seq);
        QString fullPath = m_takeDir + "/" + relPath;
        SecurityUtils::ensurePrivateDir(QFileInfo(fullPath).absolutePath());

        c = new OpenChunk();
        c->file.setFileName(fullPath);
        if (!c->file.open(QIODevice::ReadWrite | QIODevice::Truncate)) {
            QString err = QStringLiteral("Failed to open audio chunk for writing: %1").arg(fullPath);
            delete c;
            m_fatalDiskError.store(true);
            { std::lock_guard<std::mutex> l(m_errorMutex); m_lastError = err; }
            emit diskErrorOccurred(err);
            return;
        }
        ::chmod(QFile::encodeName(fullPath).constData(), 0600);
        ExtendedWavHeader h = makeWavHeader(job.format, 0);
        c->file.write(reinterpret_cast<const char*>(&h), sizeof(h));
        c->file.flush();
        c->format = job.format;
        c->openedAtUs = job.startUs;
        c->ref.relativePath = relPath;
        c->ref.track = job.track;
        c->ref.startFrame = job.startFrame;
        c->ref.frameCount = 0;
        c->ref.startUs = job.startUs;
        c->ref.endUs = job.startUs;
        c->ref.sampleRateHz = job.format.sampleRateHz;
        c->ref.channels = job.format.channels;
        c->ref.sampleFormat = job.format.sampleFormat;
        c->ref.responseId = job.responseId;
        c->ref.epochId = job.epochId;
        c->ref.seq = job.seq;
        c->ref.byteOffset = sizeof(ExtendedWavHeader);
        c->ref.byteLength = 0;

        if (!m_manifest.tracks.contains(job.track)) {
            m_manifest.tracks[job.track] = job.format;
        }
        m_openChunks[job.track] = c;
    }

    qint64 written = c->file.write(job.bytes);
    if (written != job.bytes.size()) {
        QString err = QStringLiteral("Short write to chunk %1 — disk may be full.").arg(c->ref.relativePath);
        m_fatalDiskError.store(true);
        { std::lock_guard<std::mutex> l(m_errorMutex); m_lastError = err; }
        m_manifest.status = "error";
        m_manifest.lastError = err;
        emit diskErrorOccurred(err);
        return;
    }

    qint64 frames = job.bytes.size() / job.format.frameBytes();
    c->bytesWritten += written;
    c->ref.frameCount += frames;
    c->ref.byteLength = c->bytesWritten;
    qint64 blockDurUs = (frames * 1'000'000LL) / job.format.sampleRateHz;
    c->ref.endUs = std::max(c->ref.endUs, job.startUs + blockDurUs);
    c->dirtyHeader = true;

    m_writtenBytes.fetch_add(written);
    if (job.track != TrackKind::Received && c->ref.endUs > m_manifest.durationUs) {
        m_manifest.durationUs = c->ref.endUs;
    }

    accumulatePeaks(*c, job.bytes, job.format);
}

bool TrackWriter::performCheckpointLocked(bool sealTake) {
    // Flush open chunk headers + peak caches
    TakeManifest snapshot = m_manifest;
    for (auto it = m_openChunks.begin(); it != m_openChunks.end(); ++it) {
        OpenChunk *c = it.value();
        if (!c) continue;
        if (sealTake) {
            flushChunkHeader(*c, true);
            flushPeaks(it.key(), *c);
            c->file.close();
            c->ref.sha256 = SecurityUtils::sha256File(m_takeDir + "/" + c->ref.relativePath);
            m_manifest.chunks.append(c->ref);
            snapshot.chunks.append(c->ref);
            delete c;
            it.value() = nullptr;
        } else {
            if (c->dirtyHeader) flushChunkHeader(*c, true);
            flushPeaks(it.key(), *c);
            AudioChunkRef liveRef = c->ref;
            snapshot.chunks.append(liveRef);
        }
    }
    if (sealTake) {
        m_openChunks.clear();
        if (!m_fatalDiskError.load() && m_manifest.status != "recovered") {
            m_manifest.status = QStringLiteral("sealed");
        }
        snapshot.status = m_manifest.status;
    }

    QString nowUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    m_manifest.updatedUtc = nowUtc;
    snapshot.updatedUtc = nowUtc;
    snapshot.droppedBlocks = m_droppedBlocks.load();

    QByteArray data = QJsonDocument(snapshot.toJson()).toJson(QJsonDocument::Indented);
    QString err;
    bool ok = SecurityUtils::writeFileAtomic(m_takeDir + "/manifest.json", data, true, &err);
    if (!ok) {
        m_fatalDiskError.store(true);
        { std::lock_guard<std::mutex> l(m_errorMutex); m_lastError = err; }
        emit diskErrorOccurred(err);
        return false;
    }
    emit checkpointCompleted(snapshot.takeId, snapshot.durationUs);
    return true;
}

bool TrackWriter::loadManifest(const QString &takeDir, TakeManifest &outManifest, QString *errorOut) {
    QString path = takeDir + "/manifest.json";
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open manifest: %1").arg(path);
        return false;
    }
    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Corrupt manifest JSON: %1").arg(err.errorString());
        return false;
    }
    outManifest = TakeManifest::fromJson(doc.object());
    return true;
}

TakeManifest TrackWriter::recoverTakeDirectory(const QString &takeDir, bool *wasRecovered) {
    bool recovered = false;
    TakeManifest manifest;
    if (!loadManifest(takeDir, manifest)) {
        manifest.schema = kManifestSchemaVersion;
        manifest.status = QStringLiteral("recovered");
        manifest.recovered = true;
        manifest.startUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        recovered = true;
    }

    QSet<QString> referenced;
    for (auto &c : manifest.chunks) {
        referenced.insert(c.relativePath);
        QString full = takeDir + "/" + c.relativePath;
        if (!QFileInfo::exists(full)) {
            recovered = true;
            TakeGap g;
            g.id = newId("gap");
            g.startUs = c.startUs;
            g.endUs = c.endUs;
            g.reason = QStringLiteral("recovered");
            g.detail = QStringLiteral("Missing chunk file: %1").arg(c.relativePath);
            manifest.gaps.append(g);
            continue;
        }
        WavChunkHeaderInfo info = inspectWavFile(full);
        if (!info.valid) {
            recovered = true;
            continue;
        }
        QFile f(full);
        qint64 expectedEnd = info.dataOffset + info.dataBytes;
        bool needRepair = (f.size() != expectedEnd) || (info.frameCount != c.frameCount);
        if (needRepair) {
            if (f.open(QIODevice::ReadWrite)) {
                if (f.size() > expectedEnd) f.resize(expectedEnd);
                patchWavHeader(f, info.format, info.dataBytes, true);
                f.close();
            }
            if (info.frameCount < c.frameCount) {
                qint64 validDurUs = (info.frameCount * 1'000'000LL) / info.format.sampleRateHz;
                TakeGap g;
                g.id = newId("gap");
                g.startUs = c.startUs + validDurUs;
                g.endUs = c.endUs;
                g.reason = QStringLiteral("recovered");
                g.detail = QStringLiteral("Truncated chunk %1 repaired to %2 frames").arg(c.relativePath).arg(info.frameCount);
                manifest.gaps.append(g);
            }
            c.frameCount = info.frameCount;
            c.byteLength = info.dataBytes;
            c.endUs = c.startUs + (info.frameCount * 1'000'000LL) / info.format.sampleRateHz;
            c.sha256 = SecurityUtils::sha256File(full);
            recovered = true;
        }
    }

    // Detect unreferenced valid chunks (e.g., crash before manifest atomic rename)
    QDir root(takeDir);
    for (TrackKind tk : {TrackKind::Mic, TrackKind::Sent, TrackKind::Received, TrackKind::Rendered}) {
        QString sub = takeDir + "/audio/" + toString(tk);
        if (!QDir(sub).exists()) continue;
        QDirIterator it(sub, {"*.wav"}, QDir::Files);
        while (it.hasNext()) {
            QString full = it.next();
            QString rel = root.relativeFilePath(full);
            if (!referenced.contains(rel)) {
                WavChunkHeaderInfo info = inspectWavFile(full);
                if (info.valid && info.frameCount > 0) {
                    QFile f(full);
                    qint64 expectedEnd = info.dataOffset + info.dataBytes;
                    if (f.open(QIODevice::ReadWrite)) {
                        if (f.size() > expectedEnd) f.resize(expectedEnd);
                        patchWavHeader(f, info.format, info.dataBytes, true);
                        f.close();
                    }
                    if (!manifest.unreferencedValidChunks.contains(rel)) {
                        manifest.unreferencedValidChunks.append(rel);
                    }
                    // Also attach into chunks if we can place it cleanly
                    AudioChunkRef ref;
                    ref.relativePath = rel;
                    ref.track = tk;
                    ref.startFrame = 0;
                    ref.frameCount = info.frameCount;
                    ref.startUs = manifest.durationUs;
                    ref.endUs = manifest.durationUs + (info.frameCount * 1'000'000LL) / info.format.sampleRateHz;
                    ref.sampleRateHz = info.format.sampleRateHz;
                    ref.channels = info.format.channels;
                    ref.sampleFormat = info.format.sampleFormat;
                    ref.byteOffset = info.dataOffset;
                    ref.byteLength = info.dataBytes;
                    ref.sha256 = SecurityUtils::sha256File(full);
                    manifest.chunks.append(ref);
                    if (tk != TrackKind::Received && ref.endUs > manifest.durationUs) {
                        manifest.durationUs = ref.endUs;
                    }
                    recovered = true;
                }
            }
        }
    }

    if (recovered || manifest.status == "open") {
        manifest.recovered = true;
        manifest.status = QStringLiteral("recovered");
        manifest.updatedUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        SecurityUtils::writeFileAtomic(takeDir + "/manifest.json",
                                       QJsonDocument(manifest.toJson()).toJson(QJsonDocument::Indented),
                                       true);
        recovered = true;
    }

    if (wasRecovered) *wasRecovered = recovered;
    return manifest;
}

QList<TimelineEvent> TrackWriter::loadEvents(const QString &takeDir) {
    QList<TimelineEvent> out;
    QJsonArray arr = readJsonlFile(takeDir + "/timeline/events.jsonl");
    for (const auto &v : arr) out.append(TimelineEvent::fromJson(v.toObject()));
    return out;
}

QList<TranscriptCue> TrackWriter::loadCues(const QString &takeDir) {
    QList<TranscriptCue> out;
    QJsonArray arr = readJsonlFile(takeDir + "/review/cues.jsonl");
    for (const auto &v : arr) out.append(TranscriptCue::fromJson(v.toObject()));
    return out;
}

QList<FeedbackRun> TrackWriter::loadFeedbackRuns(const QString &takeDir) {
    QList<FeedbackRun> out;
    QJsonArray arr = readJsonlFile(takeDir + "/review/feedback.jsonl");
    for (const auto &v : arr) out.append(FeedbackRun::fromJson(v.toObject()));
    return out;
}

QList<UsageRecord> TrackWriter::loadUsageSnapshot(const QString &takeDir) {
    QList<UsageRecord> out;
    QFile f(takeDir + "/usage.json");
    if (!f.open(QIODevice::ReadOnly)) return out;
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return out;
    for (const auto &v : doc.object()["records"].toArray()) {
        out.append(UsageRecord::fromJson(v.toObject()));
    }
    return out;
}

QVector<PeakPair> TrackWriter::loadPeaks(const QString &takeDir, TrackKind track) {
    QVector<PeakPair> out;
    QString path = QString("%1/cache/peaks_%2.bin").arg(takeDir, toString(track));
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return out;
    QByteArray raw = f.readAll();
    int count = raw.size() / static_cast<int>(sizeof(PeakPair));
    if (count <= 0) return out;
    out.resize(count);
    std::memcpy(out.data(), raw.constData(), static_cast<size_t>(count) * sizeof(PeakPair));
    return out;
}

} // namespace OratoV2
