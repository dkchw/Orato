#pragma once

#include <QObject>
#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QIODevice>
#include <QByteArray>
#include <QTimer>
#include <QString>
#include <QMap>
#include <atomic>
#include <deque>
#include <memory>
#include "../conversation/ConversationTypes.h"
#include "../conversation/AudioFanout.h"

namespace OratoV2 {

// Injectable audio output sink interface so real playback (QtAudioOutputSink)
// and deterministic unit/window tests (FakeAudioOutputSink) share the exact same
// LiveVoiceOutput queue, resampler, framing, progress, drain, and cancel logic.
class IAudioOutputSink {
public:
    virtual ~IAudioOutputSink() = default;
    virtual bool open(const AudioFormatSpec &desiredFmt, const QString &deviceId, AudioFormatSpec &negotiatedFmt, QString *errorOut) = 0;
    virtual qint64 writeBytes(const char *data, qint64 maxLen) = 0;
    virtual qint64 bytesFree() const = 0;
    virtual qint64 processedFrames() const = 0;
    virtual qint64 latencyUs() const = 0;
    virtual void reset() = 0;
    virtual void close() = 0;
    virtual QString lastError() const = 0;
    virtual bool isExactProgressAvailable() const = 0;
};

class QtAudioOutputSink : public IAudioOutputSink {
public:
    QtAudioOutputSink() = default;
    ~QtAudioOutputSink() override;

    bool open(const AudioFormatSpec &desiredFmt, const QString &deviceId, AudioFormatSpec &negotiatedFmt, QString *errorOut) override;
    qint64 writeBytes(const char *data, qint64 maxLen) override;
    qint64 bytesFree() const override;
    qint64 processedFrames() const override;
    qint64 latencyUs() const override;
    void reset() override;
    void close() override;
    QString lastError() const override { return m_lastError; }
    bool isExactProgressAvailable() const override { return m_exactProgress; }

private:
    QAudioSink *m_sink = nullptr;
    QIODevice *m_io = nullptr;
    AudioFormatSpec m_fmt;
    QString m_lastError;
    bool m_exactProgress = true;
};

// Deterministic fake sink for automated tests (never opens real speakers!).
class FakeAudioOutputSink : public IAudioOutputSink {
public:
    explicit FakeAudioOutputSink(int sampleRateHz = 24000, bool exactProgress = true);

    bool open(const AudioFormatSpec &desiredFmt, const QString &deviceId, AudioFormatSpec &negotiatedFmt, QString *errorOut) override;
    qint64 writeBytes(const char *data, qint64 maxLen) override;
    qint64 bytesFree() const override;
    qint64 processedFrames() const override;
    qint64 latencyUs() const override { return m_latencyUs; }
    void reset() override;
    void close() override;
    QString lastError() const override { return m_lastError; }
    bool isExactProgressAvailable() const override { return m_exactProgress; }

    // Test controls
    void setFailOnOpen(const QString &err) { m_failOpenErr = err; }
    void setSimulatedLatencyUs(qint64 us) { m_latencyUs = us; }
    void setAutoConsume(bool enabled) { m_autoConsume = enabled; }
    void setMaxBytesFree(qint64 bytes) { m_bytesFree = bytes; }
    void consumeFrames(qint64 frames);
    void simulateDeviceError(const QString &err) { m_lastError = err; }

    QByteArray receivedBytes() const { return m_received; }
    qint64 totalWrittenFrames() const;
    qint64 totalConsumedFrames() const { return m_consumedFrames; }
    int resetCount() const { return m_resetCount; }
    bool isOpen() const { return m_open; }

private:
    AudioFormatSpec m_fmt;
    bool m_open = false;
    bool m_exactProgress = true;
    bool m_autoConsume = true;
    qint64 m_bytesFree = 65536;
    qint64 m_latencyUs = 0;
    qint64 m_consumedFrames = 0;
    int m_resetCount = 0;
    QByteArray m_received;
    QString m_failOpenErr;
    QString m_lastError;
};

// Bounded live assistant voice output (Phase 3).
// - Keeps ConversationPlayer strictly for saved replay.
// - Resamples incoming provider PCM continuously to the negotiated sink rate.
// - Tracks native source frames received, queued, and consumed per response ID.
// - On normal end-of-stream drains queued PCM before emitting playbackDrained().
// - On cancel/interrupt calls sink->reset() immediately and discards unplayed tail.
class LiveVoiceOutput : public QObject {
    Q_OBJECT

public:
    explicit LiveVoiceOutput(IClock *clock = nullptr, QObject *parent = nullptr);
    ~LiveVoiceOutput() override;

    void setSink(std::shared_ptr<IAudioOutputSink> sink);
    void setOutputDeviceId(const QString &deviceId) { m_deviceId = deviceId; }
    void setVolume(float vol) { m_volume = std::clamp(vol, 0.0f, 2.0f); }
    void setMuted(bool muted) { m_muted = muted; }
    void setClock(IClock *clock) { m_clock = clock ? clock : &m_defaultClock; }

    // Enqueue PCM belonging to an accepted active assistant response.
    bool enqueueAudio(const QString &responseId,
                      const QByteArray &pcmBytes,
                      const AudioFormatSpec &sourceFmt,
                      qint64 takeNowUs);

    // Mark network end-of-audio for responseId (queued audio continues draining cleanly!).
    void markEndOfStream(const QString &responseId);

    // Immediate cancellation (Stop reply / audio.cancelled / Pause all / Voice off).
    // Returns native source frames confirmed consumed before flush.
    qint64 cancelResponse(const QString &responseId, bool *outUncertain = nullptr);
    void flushAll();

    // Advance draining synchronously (useful in deterministic tests without waiting on timers).
    void pumpNow();

    // Play a short local test tone ($0, never hits cloud or takes).
    bool playLocalTestTone(QString *errorOut = nullptr, int durationMs = 250, int freqHz = 440);

    bool isPlaying() const { return !m_activeResponseId.isEmpty(); }
    QString activeResponseId() const { return m_activeResponseId; }
    qint64 consumedNativeFrames(const QString &responseId) const;
    qint64 receivedNativeFrames(const QString &responseId) const;
    qint64 queuedBytes() const { return m_queuedBytes; }
    qint64 firstOutputFrameTakeUs(const QString &responseId) const;

signals:
    void playbackStarted(const QString &responseId, qint64 startedAtTakeUs, qint64 sinkLatencyUs, bool uncertain);
    void playbackProgress(const QString &responseId, qint64 nativeFramesConsumed, bool uncertain);
    void playbackDrained(const QString &responseId, qint64 nativeFramesConsumed, qint64 startedAtTakeUs, bool uncertain);
    void outputError(const QString &responseId, const QString &message);

private:
    struct PendingChunk {
        QByteArray sinkPcm;
        qint64 offset = 0;
    };

    struct ResponseState {
        QString responseId;
        AudioFormatSpec sourceFmt;
        qint64 receivedNativeFrames = 0;
        qint64 writtenSinkFrames = 0;
        qint64 consumedNativeFrames = 0;
        qint64 sinkFramesBaseline = 0;
        qint64 startedAtTakeUs = -1;
        bool startedEmitted = false;
        bool endOfStream = false;
        bool drainedOrCancelled = false;
        bool uncertain = false;
        std::deque<PendingChunk> queue;
    };

    bool ensureSinkOpen(const AudioFormatSpec &sourceFmt, QString *errorOut);
    qint64 sinkFramesToNative(qint64 sinkFrames, int nativeRate) const;
    void closeSink();

    IClock *m_clock = nullptr;
    SystemClock m_defaultClock;
    std::shared_ptr<IAudioOutputSink> m_sink;
    bool m_sinkOpen = false;
    AudioFormatSpec m_sinkFmt;
    QString m_deviceId;
    float m_volume = 1.0f;
    bool m_muted = false;

    ContinuousResampler m_resampler;
    QString m_activeResponseId;
    std::deque<QString> m_responseOrder;
    QMap<QString, ResponseState> m_responses;
    qint64 m_queuedBytes = 0;
    static constexpr qint64 kMaxQueuedBytes = 4 * 1024 * 1024; // 4 MB bounded live output queue

    QTimer m_pumpTimer;
};

} // namespace OratoV2
