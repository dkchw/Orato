#pragma once

#include <QObject>
#include <QByteArray>
#include <QMap>
#include <QString>
#include <mutex>
#include "ConversationTypes.h"
#include "TrackWriter.h"

namespace OratoV2 {

// Tracks received vs rendered assistant audio for each response ID.
// Guarantees that:
//  - Every received chunk is archived BEFORE playback (including cancelled/late tails)
//  - Only frames confirmed consumed by the output sink enter TrackKind::Rendered
//  - Unplayed tails remain strictly in TrackKind::Received
//  - Late chunks arriving for a fenced/cancelled response are archived only, NEVER played!
class PlayoutTracker : public QObject {
    Q_OBJECT

public:
    explicit PlayoutTracker(TrackWriter *writer = nullptr, QObject *parent = nullptr);

    void setWriter(TrackWriter *writer) { m_writer = writer; }
    void setOutputGain(float gain) { m_gain = std::clamp(gain, 0.0f, 4.0f); }
    void setDeviceId(const QString &deviceId) { m_deviceId = deviceId; }

    // Record received PCM chunk from assistant (persisted immediately to TrackKind::Received)
    // Returns true if the response is allowed to queue for playback, false if fenced/cancelled.
    bool recordReceivedChunk(const QString &responseId,
                             const QString &epochId,
                             const QByteArray &pcmBytes,
                             const AudioFormatSpec &format,
                             qint64 receivedAtUs,
                             int seq = 0);

    // Mark the moment playback of a response starts on the take timeline clock
    void markPlaybackStarted(const QString &responseId, qint64 startedAtUs, qint64 sinkLatencyUs = 0);

    // Update confirmed playback progress mid-stream without finalizing the response yet
    void commitProgress(const QString &responseId, qint64 sinkFramesConsumedAtNativeRate, qint64 renderedStartUs = -1);

    // Commit exact frames confirmed played/consumed by the output sink (persisted to TrackKind::Rendered)
    PlayoutInterval finalizePlayback(const QString &responseId,
                                     qint64 sinkFramesConsumedAtNativeRate,
                                     qint64 renderedStartUs,
                                     bool uncertain = false,
                                     const QString &reason = QStringLiteral("completed"));

    // Release in-memory PCM buffers once safely archived to disk & finalized (Phase 7 bounded memory!)
    void releaseResponseBuffers(const QString &responseId);

    // Fence off a response immediately (Stop reply / server audio.cancelled / Pause all).
    // Purges pending unplayed audio, records exact played vs discarded frames.
    PlayoutInterval cancelResponse(const QString &responseId,
                                   qint64 sinkFramesConsumedAtNativeRate,
                                   bool uncertain = false,
                                   const QString &reason = QStringLiteral("cancelled"));

    // Fence ALL active responses immediately (Pause all / Stop cloud)
    QList<PlayoutInterval> cancelAllActive(const QString &reason = QStringLiteral("paused"));

    bool isResponseFenced(const QString &responseId) const;
    QByteArray receivedPcmForResponse(const QString &responseId) const;
    QByteArray renderedPcmForResponse(const QString &responseId) const;
    AudioFormatSpec formatForResponse(const QString &responseId) const;
    qint64 receivedFrameCount(const QString &responseId) const;
    qint64 renderedFrameCount(const QString &responseId) const;
    qint64 playbackStartUs(const QString &responseId) const;
    QStringList knownResponseIds() const;

    // Pop next chunk of PCM queued for playback (empty if fenced or none left)
    void clearPendingPlayback(const QString &responseId);
    void clearAll();

signals:
    void responseFenced(const QString &responseId, qint64 playedFrames, qint64 discardedFrames);
    void playoutCommitted(const PlayoutInterval &interval);

private:
    struct ResponseBuffer {
        QString responseId;
        QString epochId;
        AudioFormatSpec format;
        QByteArray receivedPcm; // bounded per-response buffer (freed/evicted on seal if huge; tests verify exact bytes)
        QByteArray renderedPcm;
        qint64 receivedFrames = 0;
        qint64 renderedFrames = 0;
        qint64 firstReceivedUs = -1;
        qint64 playStartUs = -1;
        qint64 sinkLatencyUs = 0;
        int nextSeq = 0;
        bool fenced = false;
        bool finalized = false;
        PlayoutInterval finalInterval;
    };

    QByteArray applyGain(const QByteArray &pcmBytes, const AudioFormatSpec &fmt, float gain) const;

    TrackWriter *m_writer = nullptr;
    float m_gain = 1.0f;
    QString m_deviceId;
    qint64 m_renderedTimelineFrameCursor = 0;
    mutable std::mutex m_mutex;
    QMap<QString, ResponseBuffer> m_responses;
};

} // namespace OratoV2
