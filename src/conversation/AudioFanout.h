#pragma once

#include <QObject>
#include <QByteArray>
#include <QVector>
#include <QMap>
#include <QMutex>
#include <deque>
#include <vector>
#include <atomic>
#include "ConversationTypes.h"
#include "TrackWriter.h"

namespace OratoV2 {

// Stateful continuous resampler preserving phase across block boundaries and sample rate changes.
// Outputs mono pcm_s16le at targetRate (default 16000 Hz) with zero cumulative buffering.
class ContinuousResampler {
public:
    explicit ContinuousResampler(int targetRateHz = 16000);

    void reset();
    int targetRateHz() const { return m_targetRateHz; }

    // Resample one block of input PCM (pcm_s16le or f32le, any channel count) to mono pcm_s16le.
    // Preserves fractional phase across blocks and rate changes.
    QByteArray process(const QByteArray &inPcm, const AudioFormatSpec &inFmt, float gain = 1.0f);

    qint64 totalOutputFrames() const { return m_totalOutFrames; }

private:
    int m_targetRateHz = 16000;
    int m_lastInRateHz = 0;
    double m_phase = 0.0; // fractional position in input samples
    float m_prevSample = 0.0f;
    bool m_hasPrev = false;
    qint64 m_totalOutFrames = 0;
};

struct SentAudioBlock {
    quint64 runGeneration = 0;
    qint64 seq = 0;
    qint64 sourceStartFrame = 0;
    qint64 sourceFrameCount = 0;
    qint64 sentStartFrame = 0;
    qint64 sentFrameCount = 0;
    qint64 startUs = 0;
    qint64 endUs = 0;
    int sampleRateHz = 16000;
    QByteArray pcm16le;
    bool isSilenceForMute = false;
};

// Bounded lock-protected queue for one independent provider stream (Sophon, Soniox, etc.)
// Never blocks capture; drops oldest or rejects when full, tracking drop count.
class BoundedAudioQueue {
public:
    explicit BoundedAudioQueue(const QString &name, int maxBlocks = 200); // ~20s at 100ms blocks

    bool push(const SentAudioBlock &block);
    bool pop(SentAudioBlock &out);
    void clear(); // Immediate purge on Stop/Pause!
    int size() const;
    qint64 droppedCount() const { return m_dropped.load(); }
    QString name() const { return m_name; }

private:
    QString m_name;
    int m_maxBlocks = 200;
    mutable std::mutex m_mutex;
    std::deque<SentAudioBlock> m_queue;
    std::atomic<qint64> m_dropped{0};
};

// Single-pass fanout from capture thread to TrackWriter (mic + sent),
// independent bounded provider queues (Sophon & Soniox), and incremental peak summary.
// Never copies cumulative session audio!
class AudioFanout : public QObject {
    Q_OBJECT

public:
    explicit AudioFanout(TrackWriter *writer, QObject *parent = nullptr);

    void resetForNewEpoch(quint64 runGeneration, const QString &epochId);
    void setMuted(bool muted) { m_muted.store(muted); }
    bool isMuted() const { return m_muted.load(); }
    void setSendSilenceWhenMuted(bool sendSilence) { m_sendSilenceWhenMuted.store(sendSilence); }
    void setInputGain(float gain) { m_inputGain = std::clamp(gain, 0.2f, 10.0f); }
    void setTargetSendRate(int rateHz);

    void setSophonQueueEnabled(bool enabled);
    void setSonioxQueueEnabled(bool enabled);

    BoundedAudioQueue* sophonQueue() { return &m_sophonQueue; }
    BoundedAudioQueue* sonioxQueue() { return &m_sonioxQueue; }

    // Called ONCE per newly captured PCM block on capture boundary
    void pushMicBlock(const QByteArray &rawPcm,
                      const AudioFormatSpec &format,
                      qint64 startUs,
                      const QString &epochId = QString());

    // Immediately drop all queued provider sends (called on Stop / Pause all)
    void purgeAllProviderQueues();
    void purgeSophonQueue();
    void purgeSonioxQueue();

    // Flush any remaining sub-100ms accumulator frame (e.g. end of epoch)
    void flushPendingChunk(const QString &epochId = QString());

    qint64 totalMicFrames() const { return m_micFrameOffset; }
    qint64 totalSentFrames() const { return m_sentFrameOffset; }
    qint64 lastBlockSeq() const { return m_blockSeq; }
    qint64 totalPeakCount() const { return m_peakCount; }

signals:
    void micPeaksAppended(const QVector<PeakPair> &newPeaks, qint64 durationUs);
    void sentBlockReady(const SentAudioBlock &block);

private:
    void emitChunkedSentBlocks(const QByteArray &pcm16k, qint64 startUs, qint64 sourceStartFrame, qint64 sourceFrameCount, const QString &epochId);

    TrackWriter *m_writer = nullptr;
    ContinuousResampler m_resampler;
    BoundedAudioQueue m_sophonQueue;
    BoundedAudioQueue m_sonioxQueue;

    std::atomic<bool> m_muted{false};
    std::atomic<bool> m_sendSilenceWhenMuted{false};
    std::atomic<bool> m_sophonEnabled{false};
    std::atomic<bool> m_sonioxEnabled{false};
    std::atomic<quint64> m_runGeneration{0};
    float m_inputGain = 1.0f;
    int m_sendRateHz = 16000;
    QString m_currentEpochId;

    qint64 m_micFrameOffset = 0;
    qint64 m_sentFrameOffset = 0;
    qint64 m_blockSeq = 0;
    qint64 m_peakCount = 0;

    // 100 ms packetizer for providers (1600 samples = 3200 bytes at 16 kHz mono pcm_s16le)
    QByteArray m_packetAccum;
    qint64 m_packetStartUs = 0;
    qint64 m_packetSourceStartFrame = 0;
    qint64 m_packetSourceFrameCount = 0;
};

} // namespace OratoV2
