#pragma once

#include <QObject>
#include <QString>
#include <QByteArray>
#include <QFile>
#include <QMap>
#include <QList>
#include <QVector>
#include <QMutex>
#include <QThread>
#include <condition_variable>
#include <deque>
#include <atomic>
#include <functional>
#include "ConversationTypes.h"

namespace OratoV2 {

// Helpers for lossless WAV chunk I/O (supports pcm_s16le and f32le)
struct WavChunkHeaderInfo {
    bool valid = false;
    AudioFormatSpec format;
    qint64 dataOffset = 44;
    qint64 dataBytes = 0;
    qint64 frameCount = 0;
};

WavChunkHeaderInfo inspectWavFile(const QString &path);
bool writeLosslessWavFile(const QString &path, const QByteArray &pcmBytes, const AudioFormatSpec &fmt, QString *errorOut = nullptr);
QByteArray readWavFrames(const QString &path, qint64 startFrame, qint64 maxFrames, AudioFormatSpec *outFmt = nullptr);

// Incremental peak pyramid bucket stored in cache/peaks_<track>.bin
struct PeakPair {
    float minVal = 0.0f;
    float maxVal = 0.0f;
};

struct TrackWriterOptions {
    qint64 chunkDurationSec = 60;          // Rotate chunk files every 60s
    qint64 checkpointIntervalMs = 2000;    // Checkpoint <= 2s on healthy storage
    qint64 maxQueuedBytes = 16 * 1024 * 1024; // 16 MB bounded queue
    qint64 minFreeDiskBytes = 256 * 1024 * 1024; // 256 MB safety floor (overridable)
    bool checkDiskSpace = true;
};

class TrackWriter : public QObject {
    Q_OBJECT

public:
    using Options = TrackWriterOptions;

    explicit TrackWriter(const QString &takeDir,
                         const TakeManifest &initialManifest,
                         const Options &options = Options(),
                         QObject *parent = nullptr);
    ~TrackWriter() override;

    QString takeDirectory() const { return m_takeDir; }

    // Starts the dedicated background writer thread.
    void start();

    // Stops the worker thread cleanly, flushing all queued blocks and sealing/saving manifest.
    void stopAndFlush(bool sealTake = false);

    // Enqueue a block of raw PCM samples (non-blocking; returns false if bounded queue is full or disk error occurred).
    bool appendAudioBlock(TrackKind track,
                          const QByteArray &pcmBytes,
                          const AudioFormatSpec &format,
                          qint64 startFrame,
                          qint64 startUs,
                          const QString &responseId = QString(),
                          const QString &epochId = QString(),
                          int seq = 0);

    // Append an ordered timeline event (written to timeline/events.jsonl)
    void appendEvent(const TimelineEvent &ev);

    // Append a sanitized provider protocol log entry (written to providers/<provider>/<epoch>.jsonl)
    void appendProviderLog(const QString &provider, const QString &epochId, const QJsonObject &entry);

    // Append a cue or feedback record
    void saveCues(const QList<TranscriptCue> &cues);
    void saveFeedbackRuns(const QList<FeedbackRun> &runs);
    void saveUsageSnapshot(const QList<UsageRecord> &records);

    // Update manifest metadata (gaps, epochs, playout intervals, duration, status)
    void updateManifestMetadata(const std::function<void(TakeManifest&)> &mutator);
    TakeManifest manifest() const;

    // Request an immediate durable checkpoint (headers + events + atomic manifest.json).
    // If waitForCompletion is true, blocks until queued writes up to this point are durable.
    bool checkpoint(bool waitForCompletion = false);

    // Counters
    qint64 queuedBytes() const { return m_queuedBytes.load(); }
    qint64 droppedBlocks() const { return m_droppedBlocks.load(); }
    qint64 writtenBytes() const { return m_writtenBytes.load(); }
    bool hasFatalDiskError() const { return m_fatalDiskError.load(); }
    QString lastError() const;

    // Test hook: simulate disk full failure on next write
    void setSimulateDiskFullForTest(bool enabled) { m_simulateDiskFull.store(enabled); }

    // Crash recovery: repair incomplete/truncated WAV chunks and mark manifest Recovered.
    static TakeManifest recoverTakeDirectory(const QString &takeDir, bool *wasRecovered = nullptr);

    // Load manifest from a take directory (without modifying it)
    static bool loadManifest(const QString &takeDir, TakeManifest &outManifest, QString *errorOut = nullptr);

    // Load events, cues, feedback runs, and usage snapshot from a take directory
    static QList<TimelineEvent> loadEvents(const QString &takeDir);
    static QList<TranscriptCue> loadCues(const QString &takeDir);
    static QList<FeedbackRun> loadFeedbackRuns(const QString &takeDir);
    static QList<UsageRecord> loadUsageSnapshot(const QString &takeDir);

    // Load incremental peak cache for a track
    static QVector<PeakPair> loadPeaks(const QString &takeDir, TrackKind track);

signals:
    void checkpointCompleted(const QString &takeId, qint64 durationUs);
    void blockDropped(TrackKind track, qint64 totalDropped);
    void diskErrorOccurred(const QString &message);
    void lowDiskWarning(qint64 freeBytes, qint64 floorBytes);

private:
    struct WriteJob {
        enum class Kind { Audio, Event, ProviderLog, SaveCues, SaveFeedback, SaveUsage, Checkpoint };
        Kind kind = Kind::Audio;
        TrackKind track = TrackKind::Mic;
        QByteArray bytes;
        AudioFormatSpec format;
        qint64 startFrame = 0;
        qint64 startUs = 0;
        QString responseId;
        QString epochId;
        int seq = 0;
        QString provider;
        QJsonObject json;
        QList<TranscriptCue> cues;
        QList<FeedbackRun> feedbackRuns;
        QList<UsageRecord> usageRecords;
        bool seal = false;
    };

    struct OpenChunk {
        QFile file;
        AudioChunkRef ref;
        AudioFormatSpec format;
        qint64 bytesWritten = 0;
        qint64 openedAtUs = 0;
        bool dirtyHeader = false;
        // For lightweight peak accumulation (one bucket per 10ms)
        qint64 peakAccFrames = 0;
        float peakMin = 0.0f;
        float peakMax = 0.0f;
        QVector<PeakPair> pendingPeaks;
    };

    void runWorkerLoop();
    void processJob(const WriteJob &job);
    void handleAudioWrite(const WriteJob &job);
    void rotateTrackChunk(TrackKind track, bool finalizeHash);
    void flushChunkHeader(OpenChunk &chunk, bool fsyncNow);
    void flushPeaks(TrackKind track, OpenChunk &chunk);
    bool performCheckpointLocked(bool sealTake);
    bool checkDiskFloor();
    void accumulatePeaks(OpenChunk &chunk, const QByteArray &pcmBytes, const AudioFormatSpec &fmt);
    QString makeRelativeChunkPath(TrackKind track, int index, const QString &responseId, int seq) const;

    QString m_takeDir;
    Options m_options;

    mutable std::mutex m_manifestMutex;
    TakeManifest m_manifest;
    QMap<TrackKind, int> m_trackChunkCounters;
    QMap<TrackKind, OpenChunk*> m_openChunks;
    qint64 m_lastEventSeq = 0;
    qint64 m_lastCheckpointMonoMs = 0;

    mutable std::mutex m_queueMutex;
    std::condition_variable m_queueCond;
    std::condition_variable m_doneCond;
    std::deque<WriteJob> m_queue;
    std::atomic<qint64> m_queuedBytes{0};
    std::atomic<qint64> m_droppedBlocks{0};
    std::atomic<qint64> m_writtenBytes{0};
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};
    std::atomic<bool> m_fatalDiskError{false};
    std::atomic<bool> m_simulateDiskFull{false};
    quint64 m_completedCheckpoints = 0;

    mutable std::mutex m_errorMutex;
    QString m_lastError;

    QThread *m_workerThread = nullptr;
};

} // namespace OratoV2
