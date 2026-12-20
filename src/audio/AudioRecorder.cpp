#include "AudioRecorder.h"
#include "AudioUtils.h"
#include <QDebug>
#include <algorithm>
#include <cmath>

AudioRecorder::AudioRecorder(QObject *parent)
    : QObject(parent) {
    connect(&m_timer, &QTimer::timeout, this, &AudioRecorder::onTimerTick);
    m_timer.setInterval(50);
}

AudioRecorder::~AudioRecorder() {
    stopRecording();
}

QList<QAudioDevice> AudioRecorder::availableDevices() const {
    return QMediaDevices::audioInputs();
}

QAudioDevice AudioRecorder::defaultDevice() const {
    return QMediaDevices::defaultAudioInput();
}

void AudioRecorder::setPcmSamples(const std::vector<float> &samples) {
    m_recordedPcm16k = samples;
    m_basePcmSamples = samples;
    m_baseDurationMs = static_cast<qint64>((samples.size() * 1000) / 16000);
    m_accumulatedMs = m_baseDurationMs;
}

void AudioRecorder::clearAudio() {
    m_recordedPcm16k.clear();
    m_basePcmSamples.clear();
    m_baseDurationMs = 0;
    m_accumulatedMs = 0;
}

qint64 AudioRecorder::durationMs() const {
    if (m_state == State::Recording) {
        return m_baseDurationMs + m_accumulatedMs + m_elapsedTimer.elapsed();
    }
    return m_baseDurationMs + m_accumulatedMs;
}

OratoV2::AudioFormatSpec AudioRecorder::currentFormatSpec() const {
    if (m_usingOverride && m_overrideFmt.isValid()) {
        return m_overrideFmt;
    }
    OratoV2::AudioFormatSpec spec;
    spec.sampleRateHz = m_audioFormat.sampleRate() > 0 ? m_audioFormat.sampleRate() : 48000;
    spec.channels = m_audioFormat.channelCount() > 0 ? m_audioFormat.channelCount() : 1;
    if (m_audioFormat.sampleFormat() == QAudioFormat::Float) {
        spec.sampleFormat = QStringLiteral("f32le");
        spec.bytesPerSample = 4;
    } else {
        spec.sampleFormat = QStringLiteral("pcm_s16le");
        spec.bytesPerSample = 2;
    }
    return spec;
}

void AudioRecorder::setCaptureBackendOverride(StartOverrideFn startFn, StopOverrideFn stopFn) {
    m_startOverride = std::move(startFn);
    m_stopOverride = std::move(stopFn);
}

void AudioRecorder::injectRawBlockForTest(const QByteArray &pcmBytes, const OratoV2::AudioFormatSpec &format, qint64 monoUs) {
    if (m_state != State::Recording) return;
    handleIncomingPcmBlock(pcmBytes, format, monoUs >= 0 ? monoUs : durationMs() * 1000LL);
}

bool AudioRecorder::startRecording(const QAudioDevice &device,
                                   bool appendMode,
                                   CaptureMode mode,
                                   const QString &takeId,
                                   int audioRevision) {
    if (m_state == State::Recording) {
        return true;
    }

    // Preserve legacy setConversationMode(true) callers if mode was defaulted
    if (m_conversationMode && mode == CaptureMode::LegacyRecord) {
        mode = CaptureMode::Conversation;
    }
    m_captureMode = mode;
    m_conversationMode = (mode == CaptureMode::Conversation);
    m_captureTakeId = takeId;
    m_captureAudioRevision = audioRevision;
    m_appendMode = appendMode;
    m_usingOverride = false;

    m_rawPcmBuffer.clear();
    m_accumulatedMs = 0;

    if (!appendMode) {
        m_recordedPcm16k.clear();
        m_basePcmSamples.clear();
        m_baseDurationMs = 0;
    } else {
        m_basePcmSamples = m_recordedPcm16k;
        m_baseDurationMs = static_cast<qint64>((m_basePcmSamples.size() * 1000) / 16000);
    }

    if (m_startOverride) {
        OratoV2::AudioFormatSpec fmt;
        QString err;
        if (!m_startOverride(device, fmt, &err)) {
            emit errorOccurred(err.isEmpty() ? tr("Failed to start audio input device.") : err);
            return false;
        }
        m_usingOverride = true;
        m_overrideFmt = fmt.isValid() ? fmt : OratoV2::AudioFormatSpec{m_conversationMode ? 48000 : 16000, 1, QStringLiteral("pcm_s16le"), 2};
        m_audioFormat.setSampleRate(m_overrideFmt.sampleRateHz);
        m_audioFormat.setChannelCount(m_overrideFmt.channels);
        m_audioFormat.setSampleFormat(m_overrideFmt.bytesPerSample == 4 ? QAudioFormat::Float : QAudioFormat::Int16);
        m_state = State::Recording;
        m_elapsedTimer.start();
        m_timer.start();
        emit stateChanged(m_state);
        return true;
    }

    m_currentDevice = device.isNull() ? defaultDevice() : device;
    if (m_currentDevice.isNull()) {
        emit errorOccurred(tr("No audio input device found."));
        return false;
    }

    QAudioFormat desiredFormat;
    desiredFormat.setSampleRate(m_conversationMode ? 48000 : 16000);
    desiredFormat.setChannelCount(1);
    desiredFormat.setSampleFormat(QAudioFormat::Int16);

    if (m_currentDevice.isFormatSupported(desiredFormat)) {
        m_audioFormat = desiredFormat;
    } else {
        m_audioFormat = m_currentDevice.preferredFormat();
    }

    if (m_audioSource) {
        m_audioSource->stop();
        delete m_audioSource;
        m_audioSource = nullptr;
    }

    m_audioSource = new QAudioSource(m_currentDevice, m_audioFormat, this);
    m_ioDevice = m_audioSource->start();

    if (!m_ioDevice || m_audioSource->error() != QAudio::NoError) {
        emit errorOccurred(tr("Failed to start audio recording source."));
        delete m_audioSource;
        m_audioSource = nullptr;
        m_ioDevice = nullptr;
        return false;
    }

    connect(m_ioDevice, &QIODevice::readyRead, this, &AudioRecorder::onReadyRead);

    m_state = State::Recording;
    m_elapsedTimer.start();
    m_timer.start();

    emit stateChanged(m_state);
    return true;
}

void AudioRecorder::pauseRecording() {
    if (m_state != State::Recording) return;

    if (m_audioSource) {
        m_audioSource->suspend();
    }
    m_accumulatedMs += m_elapsedTimer.elapsed();
    m_state = State::Paused;
    emit stateChanged(m_state);
}

void AudioRecorder::resumeRecording() {
    if (m_state != State::Paused) return;

    if (m_audioSource) {
        m_audioSource->resume();
    }
    m_elapsedTimer.restart();
    m_state = State::Recording;
    emit stateChanged(m_state);
}

void AudioRecorder::stopRecording(const QString &saveWavPath) {
    if (m_state == State::Stopped) return;

    m_timer.stop();
    if (m_state == State::Recording) {
        m_accumulatedMs += m_elapsedTimer.elapsed();
    }

    if (m_usingOverride) {
        if (m_stopOverride) m_stopOverride();
        m_usingOverride = false;
    }

    if (m_audioSource) {
        m_audioSource->stop();
        delete m_audioSource;
        m_audioSource = nullptr;
        m_ioDevice = nullptr;
    }

    const CaptureMode mode = m_captureMode;
    const QString takeId = m_captureTakeId;
    const int audioRev = m_captureAudioRevision;

    m_state = State::Stopped;
    emit stateChanged(m_state);
    emit levelChanged(0.0f, 0.0f);

    if (mode == CaptureMode::Conversation) {
        // Conversation mode audio was streamed block-by-block into TrackWriter;
        // NEVER emit legacy recordingFinished with an empty path!
        m_rawPcmBuffer.clear();
        m_baseDurationMs = m_accumulatedMs;
        emit conversationRecordingFinished(takeId, m_baseDurationMs);
        return;
    }

    std::vector<float> newlyRecorded = processRawBufferTo16k();

    if (m_appendMode && !m_basePcmSamples.empty()) {
        m_recordedPcm16k = m_basePcmSamples;
        m_recordedPcm16k.insert(m_recordedPcm16k.end(), newlyRecorded.begin(), newlyRecorded.end());
    } else {
        m_recordedPcm16k = std::move(newlyRecorded);
    }
    m_basePcmSamples = m_recordedPcm16k;
    m_baseDurationMs = static_cast<qint64>((m_recordedPcm16k.size() * 1000) / 16000);

    if (!saveWavPath.isEmpty() && !m_recordedPcm16k.empty()) {
        m_savePath = saveWavPath;
        AudioUtils::writeWavFile(saveWavPath, m_recordedPcm16k, 16000, 1);
    }

    emit legacyRecordingFinished(takeId, audioRev, saveWavPath, m_baseDurationMs);
    emit recordingFinished(saveWavPath, m_baseDurationMs);
}

void AudioRecorder::onReadyRead() {
    if (!m_ioDevice) return;

    QByteArray chunk = m_ioDevice->readAll();
    if (chunk.isEmpty()) return;

    qint64 monoUs = (m_baseDurationMs + m_accumulatedMs + m_elapsedTimer.elapsed()) * 1000LL;
    handleIncomingPcmBlock(chunk, currentFormatSpec(), monoUs);
}

void AudioRecorder::handleIncomingPcmBlock(const QByteArray &chunk, const OratoV2::AudioFormatSpec &spec, qint64 monoUs) {
    if (chunk.isEmpty() || !spec.isValid()) return;

    // Calculate level metrics for VU meter & real speech-activity detection (ignores silence!)
    float rawPeak = 0.0f;
    float rawRms = 0.0f;
    if (spec.sampleFormat == "f32le" || spec.bytesPerSample == 4) {
        const float *samples = reinterpret_cast<const float*>(chunk.constData());
        size_t count = chunk.size() / sizeof(float);
        double sumSq = 0.0;
        for (size_t i = 0; i < count; ++i) {
            float a = std::abs(samples[i]);
            if (a > rawPeak) rawPeak = a;
            sumSq += a * a;
        }
        rawRms = static_cast<float>(std::sqrt(sumSq / std::max<size_t>(count, 1)));
    } else {
        const int16_t *samples = reinterpret_cast<const int16_t*>(chunk.constData());
        size_t count = chunk.size() / sizeof(int16_t);
        AudioUtils::calculateLevels(samples, count, rawPeak, rawRms);
    }
    const bool hasSignal = (rawRms > 0.004f || rawPeak > 0.02f);

    // Emit EACH new raw pre-gain block ONCE in BOTH Record & Conversation modes (Phase 4)!
    emit rawBlockCaptured(chunk, spec, monoUs, hasSignal);

    if (!m_conversationMode) {
        m_rawPcmBuffer.append(chunk);
    }

    float peak = std::min(1.0f, rawPeak * m_inputGain);
    float rms = std::min(1.0f, rawRms * m_inputGain);
    emit levelChanged(peak, rms);
}

void AudioRecorder::onTimerTick() {
    qint64 d = durationMs();
    emit durationChanged(d);

    if (m_state == State::Recording && !m_conversationMode) {
        std::vector<float> currentChunk = processRawBufferTo16k();
        std::vector<float> liveSamples = m_basePcmSamples;
        liveSamples.insert(liveSamples.end(), currentChunk.begin(), currentChunk.end());
        emit liveAudioUpdated(liveSamples, d);
    }
}

std::vector<float> AudioRecorder::processRawBufferTo16k() {
    std::vector<float> result;
    if (m_rawPcmBuffer.isEmpty()) return result;

    int channels = m_audioFormat.channelCount();
    int sampleRate = m_audioFormat.sampleRate();
    if (channels <= 0 || sampleRate <= 0) return result;

    std::vector<float> monoSamples;

    if (m_audioFormat.sampleFormat() == QAudioFormat::Int16) {
        const int16_t *s16 = reinterpret_cast<const int16_t*>(m_rawPcmBuffer.constData());
        size_t totalSamples = m_rawPcmBuffer.size() / sizeof(int16_t);
        size_t frameCount = totalSamples / channels;
        monoSamples.resize(frameCount);

        for (size_t f = 0; f < frameCount; ++f) {
            float sum = 0.0f;
            for (int c = 0; c < channels; ++c) {
                sum += static_cast<float>(s16[f * channels + c]) / 32768.0f;
            }
            monoSamples[f] = sum / channels;
        }
    } else if (m_audioFormat.sampleFormat() == QAudioFormat::Float) {
        const float *sf = reinterpret_cast<const float*>(m_rawPcmBuffer.constData());
        size_t totalSamples = m_rawPcmBuffer.size() / sizeof(float);
        size_t frameCount = totalSamples / channels;
        monoSamples.resize(frameCount);

        for (size_t f = 0; f < frameCount; ++f) {
            float sum = 0.0f;
            for (int c = 0; c < channels; ++c) {
                sum += sf[f * channels + c];
            }
            monoSamples[f] = sum / channels;
        }
    }

    if (sampleRate == 16000) {
        result = std::move(monoSamples);
    } else {
        result = AudioUtils::resample(monoSamples, sampleRate, 16000);
    }

    if (m_inputGain != 1.0f) {
        for (auto &s : result) {
            s *= m_inputGain;
            if (s > 1.0f) s = 1.0f;
            else if (s < -1.0f) s = -1.0f;
        }
    }

    return result;
}
