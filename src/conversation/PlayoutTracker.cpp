#include "PlayoutTracker.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace OratoV2 {

PlayoutTracker::PlayoutTracker(TrackWriter *writer, QObject *parent)
    : QObject(parent), m_writer(writer) {}

QByteArray PlayoutTracker::applyGain(const QByteArray &pcmBytes, const AudioFormatSpec &fmt, float gain) const {
    if (std::abs(gain - 1.0f) < 0.0001f || pcmBytes.isEmpty()) return pcmBytes;
    QByteArray out = pcmBytes;
    if (fmt.sampleFormat == "f32le" || fmt.bytesPerSample == 4) {
        float *s = reinterpret_cast<float*>(out.data());
        int n = out.size() / static_cast<int>(sizeof(float));
        for (int i = 0; i < n; ++i) s[i] = std::clamp(s[i] * gain, -1.0f, 1.0f);
    } else {
        int16_t *s = reinterpret_cast<int16_t*>(out.data());
        int n = out.size() / static_cast<int>(sizeof(int16_t));
        for (int i = 0; i < n; ++i) {
            float v = std::clamp(static_cast<float>(s[i]) * gain, -32768.0f, 32767.0f);
            s[i] = static_cast<int16_t>(std::lrint(v));
        }
    }
    return out;
}

bool PlayoutTracker::recordReceivedChunk(const QString &responseId,
                                         const QString &epochId,
                                         const QByteArray &pcmBytes,
                                         const AudioFormatSpec &format,
                                         qint64 receivedAtUs,
                                         int seq) {
    if (responseId.isEmpty() || pcmBytes.isEmpty() || !format.isValid()) return false;

    bool shouldPlay = false;
    qint64 startFrame = 0;
    int chunkSeq = seq;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ResponseBuffer &rb = m_responses[responseId];
        if (rb.responseId.isEmpty()) {
            rb.responseId = responseId;
            rb.epochId = epochId;
            rb.format = format;
            rb.firstReceivedUs = receivedAtUs;
        }
        startFrame = rb.receivedFrames;
        qint64 frames = pcmBytes.size() / format.frameBytes();
        rb.receivedFrames += frames;
        rb.receivedPcm.append(pcmBytes);
        if (chunkSeq <= 0) chunkSeq = ++rb.nextSeq;
        else if (chunkSeq >= rb.nextSeq) rb.nextSeq = chunkSeq + 1;
        shouldPlay = !rb.fenced && !rb.finalized;
    }

    // Always persist received audio (including late/cancelled tails!)
    if (m_writer) {
        m_writer->appendAudioBlock(TrackKind::Received, pcmBytes, format,
                                   startFrame, receivedAtUs, responseId, epochId, chunkSeq);
    }

    return shouldPlay;
}

void PlayoutTracker::markPlaybackStarted(const QString &responseId, qint64 startedAtUs, qint64 sinkLatencyUs) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.find(responseId);
    if (it != m_responses.end()) {
        if (it->playStartUs < 0) {
            it->playStartUs = startedAtUs;
            it->sinkLatencyUs = sinkLatencyUs;
        }
    }
}

void PlayoutTracker::commitProgress(const QString &responseId,
                                    qint64 sinkFramesConsumedAtNativeRate,
                                    qint64 renderedStartUs) {
    QByteArray toRender;
    AudioFormatSpec fmt;
    QString epochId;
    qint64 startFrame = 0;
    qint64 writeStartUs = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_responses.find(responseId);
        if (it == m_responses.end() || it->finalized || it->fenced) return;
        ResponseBuffer &rb = it.value();
        fmt = rb.format;
        epochId = rb.epochId;
        if (rb.playStartUs < 0 && renderedStartUs >= 0) rb.playStartUs = renderedStartUs;
        writeStartUs = (rb.playStartUs >= 0) ? rb.playStartUs : std::max<qint64>(0, renderedStartUs);

        qint64 clamped = std::clamp<qint64>(sinkFramesConsumedAtNativeRate, 0, rb.receivedFrames);
        if (clamped > rb.renderedFrames) {
            qint64 deltaFrames = clamped - rb.renderedFrames;
            qint64 byteStart = rb.renderedFrames * fmt.frameBytes();
            qint64 byteLen = deltaFrames * fmt.frameBytes();
            if (byteStart + byteLen <= rb.receivedPcm.size()) {
                QByteArray rawSlice = rb.receivedPcm.mid(static_cast<int>(byteStart), static_cast<int>(byteLen));
                toRender = applyGain(rawSlice, fmt, m_gain);
                rb.renderedPcm.append(toRender);
                rb.renderedFrames = clamped;
                startFrame = m_renderedTimelineFrameCursor;
                m_renderedTimelineFrameCursor += deltaFrames;
            }
        }
    }
    if (m_writer && !toRender.isEmpty()) {
        m_writer->appendAudioBlock(TrackKind::Rendered, toRender, fmt,
                                   startFrame, writeStartUs,
                                   responseId, epochId, 0);
    }
}

PlayoutInterval PlayoutTracker::finalizePlayback(const QString &responseId,
                                                 qint64 sinkFramesConsumedAtNativeRate,
                                                 qint64 renderedStartUs,
                                                 bool uncertain,
                                                 const QString &reason) {
    PlayoutInterval interval;
    QByteArray toRender;
    AudioFormatSpec fmt;
    QString epochId;
    qint64 startFrame = 0;
    qint64 playedFrames = 0;
    qint64 discardedFrames = 0;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_responses.find(responseId);
        if (it == m_responses.end()) return interval;
        ResponseBuffer &rb = it.value();
        // Idempotent finalize: repeated completions never double-write Rendered audio!
        if (rb.finalized) return rb.finalInterval;

        fmt = rb.format;
        epochId = rb.epochId;

        if (rb.playStartUs < 0) rb.playStartUs = std::max<qint64>(0, renderedStartUs);
        qint64 useStartUs = (renderedStartUs >= 0) ? renderedStartUs : rb.playStartUs;

        qint64 maxAllowed = rb.receivedFrames;
        qint64 clampedConsumed = std::clamp<qint64>(sinkFramesConsumedAtNativeRate, 0, maxAllowed);
        if (clampedConsumed > rb.renderedFrames) {
            qint64 deltaFrames = clampedConsumed - rb.renderedFrames;
            qint64 byteStart = rb.renderedFrames * fmt.frameBytes();
            qint64 byteLen = deltaFrames * fmt.frameBytes();
            if (byteStart + byteLen <= rb.receivedPcm.size()) {
                QByteArray rawSlice = rb.receivedPcm.mid(static_cast<int>(byteStart), static_cast<int>(byteLen));
                toRender = applyGain(rawSlice, fmt, m_gain);
                rb.renderedPcm.append(toRender);
                rb.renderedFrames = clampedConsumed;
                startFrame = m_renderedTimelineFrameCursor;
                m_renderedTimelineFrameCursor += deltaFrames;
            }
        }

        playedFrames = rb.renderedFrames;
        discardedFrames = std::max<qint64>(0, rb.receivedFrames - rb.renderedFrames);
        qint64 durUs = (playedFrames * 1'000'000LL) / std::max(1, fmt.sampleRateHz);

        interval.responseId = responseId;
        interval.epochId = epochId;
        interval.sourceStartFrame = 0;
        interval.sourceFrameCount = rb.receivedFrames;
        interval.playedFrameCount = playedFrames;
        interval.discardedFrameCount = discardedFrames;
        interval.renderedStartUs = useStartUs;
        interval.renderedEndUs = useStartUs + durUs;
        interval.sampleRateHz = fmt.sampleRateHz;
        interval.gainApplied = m_gain;
        interval.sinkLatencyUs = rb.sinkLatencyUs;
        interval.uncertain = uncertain;
        interval.deviceId = m_deviceId;
        interval.reason = reason;
        rb.finalInterval = interval;
        rb.finalized = true;
    }

    if (m_writer && !toRender.isEmpty()) {
        m_writer->appendAudioBlock(TrackKind::Rendered, toRender, fmt,
                                   startFrame, interval.renderedStartUs,
                                   responseId, epochId, 0);
    }
    emit playoutCommitted(interval);
    return interval;
}

void PlayoutTracker::releaseResponseBuffers(const QString &responseId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.find(responseId);
    if (it != m_responses.end() && it->finalized) {
        it->receivedPcm.clear();
        it->receivedPcm.squeeze();
        it->renderedPcm.clear();
        it->renderedPcm.squeeze();
    }
}

PlayoutInterval PlayoutTracker::cancelResponse(const QString &responseId,
                                               qint64 sinkFramesConsumedAtNativeRate,
                                               bool uncertain,
                                               const QString &reason) {
    qint64 startUs = -1;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_responses.find(responseId);
        if (it == m_responses.end()) return PlayoutInterval();
        it->fenced = true;
        startUs = it->playStartUs;
    }
    PlayoutInterval interval = finalizePlayback(responseId, sinkFramesConsumedAtNativeRate,
                                                startUs, uncertain, reason);
    emit responseFenced(responseId, interval.playedFrameCount, interval.discardedFrameCount);
    return interval;
}

QList<PlayoutInterval> PlayoutTracker::cancelAllActive(const QString &reason) {
    QStringList activeIds;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto it = m_responses.begin(); it != m_responses.end(); ++it) {
            if (!it->fenced && !it->finalized) {
                it->fenced = true;
                activeIds.append(it.key());
            }
        }
    }
    QList<PlayoutInterval> out;
    for (const auto &id : activeIds) {
        qint64 curRendered = renderedFrameCount(id);
        out.append(finalizePlayback(id, curRendered, playbackStartUs(id), true, reason));
    }
    return out;
}

bool PlayoutTracker::isResponseFenced(const QString &responseId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() && it->fenced;
}

QByteArray PlayoutTracker::receivedPcmForResponse(const QString &responseId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->receivedPcm : QByteArray();
}

QByteArray PlayoutTracker::renderedPcmForResponse(const QString &responseId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->renderedPcm : QByteArray();
}

AudioFormatSpec PlayoutTracker::formatForResponse(const QString &responseId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->format : AudioFormatSpec();
}

qint64 PlayoutTracker::receivedFrameCount(const QString &responseId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->receivedFrames : 0;
}

qint64 PlayoutTracker::renderedFrameCount(const QString &responseId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->renderedFrames : 0;
}

qint64 PlayoutTracker::playbackStartUs(const QString &responseId) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.constFind(responseId);
    return it != m_responses.constEnd() ? it->playStartUs : -1;
}

QStringList PlayoutTracker::knownResponseIds() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_responses.keys();
}

void PlayoutTracker::clearPendingPlayback(const QString &responseId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_responses.find(responseId);
    if (it != m_responses.end()) it->fenced = true;
}

void PlayoutTracker::clearAll() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_responses.clear();
    m_renderedTimelineFrameCursor = 0;
}

} // namespace OratoV2
