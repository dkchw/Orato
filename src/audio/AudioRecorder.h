#pragma once

#include <QObject>
#include <QAudioSource>
#include <QAudioDevice>
#include <QMediaDevices>
#include <QByteArray>
#include <QTimer>
#include <QElapsedTimer>
#include <vector>
#include <cstdint>
#include <functional>
#include "../conversation/ConversationTypes.h"

class AudioRecorder : public QObject {
    Q_OBJECT

public:
    enum class State {
        Stopped,
        Recording,
        Paused
    };
    Q_ENUM(State)

    enum class CaptureMode {
        LegacyRecord,
        Conversation
    };
    Q_ENUM(CaptureMode)

    explicit AudioRecorder(QObject *parent = nullptr);
    ~AudioRecorder() override;

    QList<QAudioDevice> availableDevices() const;
    QAudioDevice defaultDevice() const;

    State state() const { return m_state; }
    qint64 durationMs() const;
    const std::vector<float>& pcmSamples() const { return m_recordedPcm16k; }
    void setPcmSamples(const std::vector<float> &samples);
    void clearAudio();

    bool isAppendMode() const { return m_appendMode; }

    float inputGain() const { return m_inputGain; }
    void setInputGain(float gain) { m_inputGain = std::max(0.2f, std::min(gain, 10.0f)); }

    // V2 Conversation streaming mode: bypasses growing m_rawPcmBuffer and 50ms whole-take
    // conversion; emits each captured block ONCE via rawBlockCaptured before app gain!
    void setConversationMode(bool enabled) { m_conversationMode = enabled; m_captureMode = enabled ? CaptureMode::Conversation : CaptureMode::LegacyRecord; }
    bool isConversationMode() const { return m_conversationMode; }
    CaptureMode captureMode() const { return m_captureMode; }
    QString captureTakeId() const { return m_captureTakeId; }
    int captureAudioRevision() const { return m_captureAudioRevision; }
    OratoV2::AudioFormatSpec currentFormatSpec() const;

    // Injectable test hooks for deterministic window/integration tests (never touches real mic!)
    using StartOverrideFn = std::function<bool(const QAudioDevice &dev, OratoV2::AudioFormatSpec &outFmt, QString *errOut)>;
    using StopOverrideFn = std::function<void()>;
    void setCaptureBackendOverride(StartOverrideFn startFn, StopOverrideFn stopFn = nullptr);
    void injectRawBlockForTest(const QByteArray &pcmBytes, const OratoV2::AudioFormatSpec &format, qint64 monoUs = -1);

public slots:
    bool startRecording(const QAudioDevice &device = QAudioDevice(),
                        bool appendMode = false,
                        CaptureMode mode = CaptureMode::LegacyRecord,
                        const QString &takeId = QString(),
                        int audioRevision = 0);
    void pauseRecording();
    void resumeRecording();
    void stopRecording(const QString &saveWavPath = QString());

signals:
    void stateChanged(AudioRecorder::State state);
    void durationChanged(qint64 ms);
    void liveAudioUpdated(const std::vector<float> &liveSamples, qint64 durationMs);
    void rawBlockCaptured(const QByteArray &pcmBytes, const OratoV2::AudioFormatSpec &format, qint64 monoUs, bool hasSignal);
    void levelChanged(float peak, float rms);
    void recordingFinished(const QString &savedPath, qint64 durationMs);
    void legacyRecordingFinished(const QString &takeId, int audioRevision, const QString &savedPath, qint64 durationMs);
    void conversationRecordingFinished(const QString &takeId, qint64 durationMs);
    void errorOccurred(const QString &message);

private slots:
    void onReadyRead();
    void onTimerTick();

private:
    std::vector<float> processRawBufferTo16k();
    void handleIncomingPcmBlock(const QByteArray &chunk, const OratoV2::AudioFormatSpec &spec, qint64 monoUs);

    State m_state = State::Stopped;
    CaptureMode m_captureMode = CaptureMode::LegacyRecord;
    bool m_appendMode = false;
    bool m_conversationMode = false;
    QString m_captureTakeId;
    int m_captureAudioRevision = 0;
    bool m_usingOverride = false;
    OratoV2::AudioFormatSpec m_overrideFmt;
    StartOverrideFn m_startOverride;
    StopOverrideFn m_stopOverride;
    QAudioDevice m_currentDevice;
    QAudioFormat m_audioFormat;
    QAudioSource *m_audioSource = nullptr;
    QIODevice *m_ioDevice = nullptr;

    QByteArray m_rawPcmBuffer;
    std::vector<float> m_recordedPcm16k;
    std::vector<float> m_basePcmSamples;
    QString m_savePath;

    QTimer m_timer;
    QElapsedTimer m_elapsedTimer;
    qint64 m_accumulatedMs = 0;
    qint64 m_baseDurationMs = 0;
    float m_inputGain = 1.8f;
};
