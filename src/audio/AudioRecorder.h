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
    void setConversationMode(bool enabled) { m_conversationMode = enabled; }
    bool isConversationMode() const { return m_conversationMode; }
    OratoV2::AudioFormatSpec currentFormatSpec() const;

public slots:
    bool startRecording(const QAudioDevice &device = QAudioDevice(), bool appendMode = false);
    void pauseRecording();
    void resumeRecording();
    void stopRecording(const QString &saveWavPath = QString());

signals:
    void stateChanged(AudioRecorder::State state);
    void durationChanged(qint64 ms);
    void liveAudioUpdated(const std::vector<float> &liveSamples, qint64 durationMs);
    void rawBlockCaptured(const QByteArray &pcmBytes, const OratoV2::AudioFormatSpec &format, qint64 monoUs);
    void levelChanged(float peak, float rms);
    void recordingFinished(const QString &savedPath, qint64 durationMs);
    void errorOccurred(const QString &message);

private slots:
    void onReadyRead();
    void onTimerTick();

private:
    std::vector<float> processRawBufferTo16k();

    State m_state = State::Stopped;
    bool m_appendMode = false;
    bool m_conversationMode = false;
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
