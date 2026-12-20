#include "LiveVoiceOutput.h"
#include <QMediaDevices>
#include <algorithm>
#include <cmath>

namespace OratoV2 {

// -----------------------------------------------------------------------------
// QtAudioOutputSink
// -----------------------------------------------------------------------------
QtAudioOutputSink::~QtAudioOutputSink() {
    close();
}

bool QtAudioOutputSink::open(const AudioFormatSpec &desiredFmt, const QString &deviceId, AudioFormatSpec &negotiatedFmt, QString *errorOut) {
    close();

    QAudioDevice chosen = QMediaDevices::defaultAudioOutput();
    if (!deviceId.isEmpty()) {
        for (const auto &d : QMediaDevices::audioOutputs()) {
            if (QString::fromUtf8(d.id()) == deviceId || d.description() == deviceId) {
                chosen = d;
                break;
            }
        }
    }
    if (chosen.isNull()) {
        m_lastError = QStringLiteral("No audio output device available.");
        if (errorOut) *errorOut = m_lastError;
        return false;
    }

    QAudioFormat qfmt;
    qfmt.setSampleRate(desiredFmt.sampleRateHz > 0 ? desiredFmt.sampleRateHz : 24000);
    qfmt.setChannelCount(1);
    qfmt.setSampleFormat(QAudioFormat::Int16);

    if (!chosen.isFormatSupported(qfmt)) {
        qfmt = chosen.preferredFormat();
        qfmt.setSampleFormat(QAudioFormat::Int16);
        if (!chosen.isFormatSupported(qfmt)) {
            qfmt = chosen.preferredFormat();
        }
    }

    negotiatedFmt.sampleRateHz = qfmt.sampleRate() > 0 ? qfmt.sampleRate() : 48000;
    negotiatedFmt.channels = qfmt.channelCount() > 0 ? qfmt.channelCount() : 1;
    if (qfmt.sampleFormat() == QAudioFormat::Float) {
        negotiatedFmt.sampleFormat = QStringLiteral("f32le");
        negotiatedFmt.bytesPerSample = 4;
    } else {
        negotiatedFmt.sampleFormat = QStringLiteral("pcm_s16le");
        negotiatedFmt.bytesPerSample = 2;
    }

    m_sink = new QAudioSink(chosen, qfmt);
    m_sink->setBufferSize(std::max(16384, negotiatedFmt.sampleRateHz * negotiatedFmt.frameBytes() / 5)); // ~200ms
    m_io = m_sink->start();
    if (!m_io || m_sink->error() != QAudio::NoError) {
        m_lastError = QStringLiteral("Failed to open audio output device: %1").arg(chosen.description());
        if (errorOut) *errorOut = m_lastError;
        close();
        return false;
    }
    m_fmt = negotiatedFmt;
    m_exactProgress = true;
    m_lastError.clear();
    return true;
}

qint64 QtAudioOutputSink::writeBytes(const char *data, qint64 maxLen) {
    if (!m_io || !m_sink || maxLen <= 0) return 0;
    if (m_sink->error() == QAudio::FatalError || m_sink->error() == QAudio::IOError || m_sink->error() == QAudio::OpenError) {
        m_lastError = QStringLiteral("Audio output device error or unplugged.");
        return -1;
    }
    return m_io->write(data, maxLen);
}

qint64 QtAudioOutputSink::bytesFree() const {
    return m_sink ? m_sink->bytesFree() : 0;
}

qint64 QtAudioOutputSink::processedFrames() const {
    if (!m_sink || m_fmt.sampleRateHz <= 0) return 0;
    qint64 usecs = m_sink->processedUSecs();
    if (usecs < 0) return 0;
    return (usecs * m_fmt.sampleRateHz) / 1'000'000LL;
}

qint64 QtAudioOutputSink::latencyUs() const {
    if (!m_sink || m_fmt.sampleRateHz <= 0 || m_fmt.frameBytes() <= 0) return 0;
    qint64 frames = m_sink->bufferSize() / m_fmt.frameBytes();
    return (frames * 1'000'000LL) / m_fmt.sampleRateHz;
}

void QtAudioOutputSink::reset() {
    if (m_sink) m_sink->reset();
}

void QtAudioOutputSink::close() {
    if (m_sink) {
        m_sink->stop();
        delete m_sink;
        m_sink = nullptr;
        m_io = nullptr;
    }
}

// -----------------------------------------------------------------------------
// FakeAudioOutputSink
// -----------------------------------------------------------------------------
FakeAudioOutputSink::FakeAudioOutputSink(int sampleRateHz, bool exactProgress)
    : m_exactProgress(exactProgress) {
    m_fmt = {sampleRateHz, 1, QStringLiteral("pcm_s16le"), 2};
}

bool FakeAudioOutputSink::open(const AudioFormatSpec &desiredFmt, const QString &, AudioFormatSpec &negotiatedFmt, QString *errorOut) {
    if (!m_failOpenErr.isEmpty()) {
        m_lastError = m_failOpenErr;
        if (errorOut) *errorOut = m_failOpenErr;
        return false;
    }
    m_fmt = {desiredFmt.sampleRateHz > 0 ? desiredFmt.sampleRateHz : m_fmt.sampleRateHz, 1, QStringLiteral("pcm_s16le"), 2};
    negotiatedFmt = m_fmt;
    m_open = true;
    m_lastError.clear();
    return true;
}

qint64 FakeAudioOutputSink::writeBytes(const char *data, qint64 maxLen) {
    if (!m_open) return -1;
    if (!m_lastError.isEmpty()) return -1;
    qint64 toTake = std::min(maxLen, m_bytesFree);
    if (toTake <= 0) return 0;
    m_received.append(data, static_cast<int>(toTake));
    if (m_autoConsume) {
        m_consumedFrames = totalWrittenFrames();
    }
    return toTake;
}

qint64 FakeAudioOutputSink::bytesFree() const {
    return m_open ? m_bytesFree : 0;
}

qint64 FakeAudioOutputSink::processedFrames() const {
    return m_consumedFrames;
}

void FakeAudioOutputSink::consumeFrames(qint64 frames) {
    m_consumedFrames = std::clamp<qint64>(m_consumedFrames + frames, 0, totalWrittenFrames());
}

void FakeAudioOutputSink::reset() {
    ++m_resetCount;
}

void FakeAudioOutputSink::close() {
    m_open = false;
}

qint64 FakeAudioOutputSink::totalWrittenFrames() const {
    return m_fmt.frameBytes() > 0 ? (m_received.size() / m_fmt.frameBytes()) : 0;
}

// -----------------------------------------------------------------------------
// LiveVoiceOutput
// -----------------------------------------------------------------------------
LiveVoiceOutput::LiveVoiceOutput(IClock *clock, QObject *parent)
    : QObject(parent)
    , m_clock(clock ? clock : &m_defaultClock)
    , m_sink(std::make_shared<QtAudioOutputSink>())
    , m_resampler(24000) {
    m_pumpTimer.setInterval(15);
    connect(&m_pumpTimer, &QTimer::timeout, this, &LiveVoiceOutput::pumpNow);
}

LiveVoiceOutput::~LiveVoiceOutput() {
    flushAll();
    closeSink();
}

void LiveVoiceOutput::setSink(std::shared_ptr<IAudioOutputSink> sink) {
    flushAll();
    closeSink();
    m_sink = sink ? std::move(sink) : std::make_shared<QtAudioOutputSink>();
}

bool LiveVoiceOutput::ensureSinkOpen(const AudioFormatSpec &sourceFmt, QString *errorOut) {
    if (m_sinkOpen) return true;
    AudioFormatSpec negotiated;
    QString err;
    if (!m_sink->open(sourceFmt, m_deviceId, negotiated, &err)) {
        if (errorOut) *errorOut = err;
        return false;
    }
    m_sinkFmt = negotiated;
    m_resampler = ContinuousResampler(m_sinkFmt.sampleRateHz);
    m_sinkOpen = true;
    return true;
}

void LiveVoiceOutput::closeSink() {
    if (m_sinkOpen && m_sink) {
        m_sink->close();
    }
    m_sinkOpen = false;
}

qint64 LiveVoiceOutput::sinkFramesToNative(qint64 sinkFrames, int nativeRate) const {
    if (m_sinkFmt.sampleRateHz <= 0 || nativeRate <= 0) return sinkFrames;
    if (m_sinkFmt.sampleRateHz == nativeRate) return sinkFrames;
    return static_cast<qint64>(std::llround(
        static_cast<double>(sinkFrames) * nativeRate / static_cast<double>(m_sinkFmt.sampleRateHz)));
}

bool LiveVoiceOutput::enqueueAudio(const QString &responseId,
                                   const QByteArray &pcmBytes,
                                   const AudioFormatSpec &sourceFmt,
                                   qint64 takeNowUs) {
    if (responseId.isEmpty() || pcmBytes.isEmpty() || !sourceFmt.isValid()) return false;

    QString openErr;
    if (!ensureSinkOpen(sourceFmt, &openErr)) {
        emit outputError(responseId, openErr);
        return false;
    }

    ResponseState &rs = m_responses[responseId];
    if (rs.drainedOrCancelled) return false;
    if (rs.responseId.isEmpty()) {
        rs.responseId = responseId;
        rs.sourceFmt = sourceFmt;
        rs.startedAtTakeUs = takeNowUs;
        rs.sinkFramesBaseline = m_sink->processedFrames();
        rs.uncertain = !m_sink->isExactProgressAvailable();
    }

    const qint64 inFrames = pcmBytes.size() / sourceFmt.frameBytes();
    rs.receivedNativeFrames += inFrames;

    // Resample to negotiated sink mono PCM16, apply volume/mute gain
    const float gain = m_muted ? 0.0f : m_volume;
    QByteArray monoPcm16 = m_resampler.process(pcmBytes, sourceFmt, gain);
    QByteArray sinkBytes = monoPcm16;

    // Adapt mono int16 to negotiated channels/float if hardware rejected mono int16
    if (m_sinkFmt.channels > 1 || m_sinkFmt.sampleFormat == "f32le") {
        const int16_t *src = reinterpret_cast<const int16_t*>(monoPcm16.constData());
        const qint64 frames = monoPcm16.size() / 2;
        sinkBytes.resize(static_cast<int>(frames * m_sinkFmt.frameBytes()));
        if (m_sinkFmt.sampleFormat == "f32le") {
            float *dst = reinterpret_cast<float*>(sinkBytes.data());
            for (qint64 f = 0; f < frames; ++f) {
                float v = static_cast<float>(src[f]) / 32768.0f;
                for (int c = 0; c < m_sinkFmt.channels; ++c) dst[f * m_sinkFmt.channels + c] = v;
            }
        } else {
            int16_t *dst = reinterpret_cast<int16_t*>(sinkBytes.data());
            for (qint64 f = 0; f < frames; ++f) {
                for (int c = 0; c < m_sinkFmt.channels; ++c) dst[f * m_sinkFmt.channels + c] = src[f];
            }
        }
    }

    // Enforce bounded queue size — shed oldest silence/excess only on extreme overflow
    if (m_queuedBytes + sinkBytes.size() > kMaxQueuedBytes) {
        emit outputError(responseId, tr("Live voice output queue saturated; dropping excess buffer."));
        return false;
    }

    rs.queue.push_back({sinkBytes, 0});
    m_queuedBytes += sinkBytes.size();
    // Preserve FIFO order if a new reply starts before the previous reply finishes draining
    if (m_activeResponseId.isEmpty()) {
        m_activeResponseId = responseId;
    } else if (m_activeResponseId != responseId &&
               std::find(m_responseOrder.begin(), m_responseOrder.end(), responseId) == m_responseOrder.end()) {
        m_responseOrder.push_back(responseId);
    }

    if (!m_pumpTimer.isActive()) m_pumpTimer.start();
    pumpNow();
    return true;
}

void LiveVoiceOutput::markEndOfStream(const QString &responseId) {
    auto it = m_responses.find(responseId);
    if (it == m_responses.end() || it->drainedOrCancelled) return;
    it->endOfStream = true;
    pumpNow();
}

qint64 LiveVoiceOutput::cancelResponse(const QString &responseId, bool *outUncertain) {
    auto it = m_responses.find(responseId);
    if (it == m_responses.end()) {
        if (outUncertain) *outUncertain = true;
        return 0;
    }
    ResponseState &rs = it.value();
    if (rs.drainedOrCancelled) {
        if (outUncertain) *outUncertain = rs.uncertain;
        return rs.consumedNativeFrames;
    }

    const bool wasActive = (m_activeResponseId == responseId);
    if (m_sinkOpen && m_sink) {
        qint64 consumedSink = std::max<qint64>(0, m_sink->processedFrames() - rs.sinkFramesBaseline);
        qint64 clampedSink = std::min(consumedSink, rs.writtenSinkFrames);
        rs.consumedNativeFrames = std::min(rs.receivedNativeFrames,
                                           sinkFramesToNative(clampedSink, rs.sourceFmt.sampleRateHz));
        if (wasActive) {
            m_sink->reset();
            // Close after reset so PulseAudio/PipeWire QAudioSink reopens cleanly on next reply
            closeSink();
        }
    }
    while (!rs.queue.empty()) {
        m_queuedBytes = std::max<qint64>(0, m_queuedBytes - (rs.queue.front().sinkPcm.size() - rs.queue.front().offset));
        rs.queue.pop_front();
    }
    rs.drainedOrCancelled = true;
    m_responseOrder.erase(std::remove(m_responseOrder.begin(), m_responseOrder.end(), responseId), m_responseOrder.end());
    if (wasActive) {
        m_activeResponseId.clear();
        while (!m_responseOrder.empty() && m_activeResponseId.isEmpty()) {
            const QString nextId = m_responseOrder.front();
            m_responseOrder.pop_front();
            auto nit = m_responses.constFind(nextId);
            if (nit != m_responses.constEnd() && !nit->drainedOrCancelled) {
                m_activeResponseId = nextId;
            }
        }
    }
    if (m_activeResponseId.isEmpty()) m_pumpTimer.stop();
    if (outUncertain) *outUncertain = rs.uncertain;
    return rs.consumedNativeFrames;
}

void LiveVoiceOutput::flushAll() {
    QStringList ids = m_responses.keys();
    for (const auto &id : ids) {
        cancelResponse(id);
    }
    m_responses.clear();
    m_responseOrder.clear();
    m_activeResponseId.clear();
    m_queuedBytes = 0;
    m_pumpTimer.stop();
    if (m_sinkOpen && m_sink) {
        m_sink->reset();
        closeSink();
    }
}

void LiveVoiceOutput::pumpNow() {
    if (m_activeResponseId.isEmpty() || !m_sinkOpen || !m_sink) return;
    auto it = m_responses.find(m_activeResponseId);
    if (it == m_responses.end() || it->drainedOrCancelled) {
        m_activeResponseId.clear();
        m_pumpTimer.stop();
        return;
    }

    ResponseState &rs = it.value();
    const qint64 frameBytes = std::max(1, m_sinkFmt.frameBytes());
    qint64 freeBytes = m_sink->bytesFree();

    while (!rs.queue.empty() && freeBytes > 0) {
        PendingChunk &front = rs.queue.front();
        qint64 rem = front.sinkPcm.size() - front.offset;
        qint64 toWrite = std::min(rem, freeBytes);
        // Write whole frames only
        toWrite -= (toWrite % frameBytes);
        if (toWrite <= 0) break;

        qint64 written = m_sink->writeBytes(front.sinkPcm.constData() + front.offset, toWrite);
        if (written < 0) {
            QString err = m_sink->lastError();
            QString rid = rs.responseId;
            cancelResponse(rid);
            closeSink();
            emit outputError(rid, err.isEmpty() ? tr("Audio output device error.") : err);
            return;
        }
        if (written == 0) break;

        if (!rs.startedEmitted) {
            rs.startedEmitted = true;
            emit playbackStarted(rs.responseId, rs.startedAtTakeUs, m_sink->latencyUs(), rs.uncertain);
        }

        front.offset += written;
        freeBytes -= written;
        m_queuedBytes = std::max<qint64>(0, m_queuedBytes - written);
        rs.writtenSinkFrames += written / frameBytes;

        if (front.offset >= front.sinkPcm.size()) {
            rs.queue.pop_front();
        }
    }

    // Read confirmed sink progress back into native source frames
    qint64 consumedSink = std::max<qint64>(0, m_sink->processedFrames() - rs.sinkFramesBaseline);
    qint64 clampedSink = std::min(consumedSink, rs.writtenSinkFrames);
    qint64 nativeConsumed = std::min(rs.receivedNativeFrames,
                                     sinkFramesToNative(clampedSink, rs.sourceFmt.sampleRateHz));
    if (nativeConsumed > rs.consumedNativeFrames) {
        rs.consumedNativeFrames = nativeConsumed;
        emit playbackProgress(rs.responseId, rs.consumedNativeFrames, rs.uncertain);
    }

    // Check normal completion drain
    if (rs.endOfStream && rs.queue.empty() && clampedSink >= rs.writtenSinkFrames) {
        const QString rid = rs.responseId;
        const qint64 finalFrames = rs.consumedNativeFrames;
        const qint64 startUs = rs.startedAtTakeUs;
        const bool unc = rs.uncertain;
        rs.drainedOrCancelled = true;
        // Advance cleanly to next queued response if one arrived while draining (FIFO)
        m_activeResponseId.clear();
        while (!m_responseOrder.empty() && m_activeResponseId.isEmpty()) {
            const QString nextId = m_responseOrder.front();
            m_responseOrder.pop_front();
            auto nit = m_responses.find(nextId);
            if (nit != m_responses.end() && !nit->drainedOrCancelled) {
                nit->sinkFramesBaseline = m_sink->processedFrames();
                m_activeResponseId = nextId;
            }
        }
        if (m_activeResponseId.isEmpty()) m_pumpTimer.stop();
        emit playbackDrained(rid, finalFrames, startUs, unc);
        if (!m_activeResponseId.isEmpty()) pumpNow();
    }
}

bool LiveVoiceOutput::playLocalTestTone(QString *errorOut, int durationMs, int freqHz) {
    AudioFormatSpec fmt{24000, 1, QStringLiteral("pcm_s16le"), 2};
    const int frames = fmt.sampleRateHz * std::max(50, durationMs) / 1000;
    QByteArray pcm(frames * 2, 0);
    int16_t *dst = reinterpret_cast<int16_t*>(pcm.data());
    constexpr double tau = 6.28318530717958647692;
    for (int i = 0; i < frames; ++i) {
        double env = std::min(1.0, std::min(i, frames - 1 - i) / 240.0);
        dst[i] = static_cast<int16_t>(std::llround(6000.0 * env * std::sin(tau * freqHz * i / fmt.sampleRateHz)));
    }
    const QString tid = QStringLiteral("__local_speaker_test__");
    cancelResponse(tid);
    if (!ensureSinkOpen(fmt, errorOut)) return false;
    bool ok = enqueueAudio(tid, pcm, fmt, 0);
    if (ok) markEndOfStream(tid);
    return ok;
}

qint64 LiveVoiceOutput::consumedNativeFrames(const QString &responseId) const {
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->consumedNativeFrames : 0;
}

qint64 LiveVoiceOutput::receivedNativeFrames(const QString &responseId) const {
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->receivedNativeFrames : 0;
}

qint64 LiveVoiceOutput::firstOutputFrameTakeUs(const QString &responseId) const {
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->startedAtTakeUs : -1;
}

} // namespace OratoV2
