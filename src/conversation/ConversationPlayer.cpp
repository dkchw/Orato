#include "ConversationPlayer.h"
#include "SecurityUtils.h"
#include <QFile>
#include <QFileInfo>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace OratoV2 {

namespace {

// Mix one chunk onto target mono int32 accumulator buffer using exact half-open frame math.
void mixChunkIntoBuffer(const QString &takeDir,
                        const AudioChunkRef &chunk,
                        qint64 winStartFrame,
                        qint64 winFrameCount,
                        int targetRateHz,
                        std::vector<int32_t> &accum) {
    if (chunk.frameCount <= 0 || chunk.sampleRateHz <= 0 || winFrameCount <= 0) return;

    const qint64 chunkStartOut = static_cast<qint64>(
        std::llround(static_cast<double>(chunk.startUs) * targetRateHz / 1'000'000.0));
    const qint64 chunkOutFrames = (chunk.sampleRateHz == targetRateHz)
        ? chunk.frameCount
        : static_cast<qint64>(std::llround(static_cast<double>(chunk.frameCount) * targetRateHz / chunk.sampleRateHz));
    const qint64 chunkEndOut = chunkStartOut + chunkOutFrames;

    const qint64 winEndFrame = winStartFrame + winFrameCount;
    if (chunkStartOut >= winEndFrame || chunkEndOut <= winStartFrame) return;

    if (!SecurityUtils::isSafeRelativePath(takeDir, chunk.relativePath)) return;
    QString fullPath = takeDir + "/" + chunk.relativePath;
    if (!QFileInfo::exists(fullPath)) return;

    const qint64 overlapStartOut = std::max(winStartFrame, chunkStartOut);
    const qint64 overlapEndOut = std::min(winEndFrame, chunkEndOut);
    const qint64 outLen = overlapEndOut - overlapStartOut;
    if (outLen <= 0) return;

    const qint64 localOutBegin = overlapStartOut - chunkStartOut;
    const double ratio = static_cast<double>(chunk.sampleRateHz) / static_cast<double>(targetRateHz);

    // Read only needed source frames + 2 frames margin for linear interpolation
    const qint64 srcBegin = std::max<qint64>(0, static_cast<qint64>(std::floor(localOutBegin * ratio)));
    const qint64 srcEnd = std::min<qint64>(chunk.frameCount,
        static_cast<qint64>(std::ceil((localOutBegin + outLen) * ratio)) + 2);
    const qint64 srcNeed = srcEnd - srcBegin;
    if (srcNeed <= 0) return;

    AudioFormatSpec fmt;
    QByteArray raw = readWavFrames(fullPath, srcBegin, srcNeed, &fmt);
    if (raw.isEmpty() || !fmt.isValid()) return;
    const qint64 actualSrcFrames = raw.size() / fmt.frameBytes();
    if (actualSrcFrames <= 0) return;

    auto sampleAt = [&](qint64 idx) -> float {
        idx = std::clamp<qint64>(idx, 0, actualSrcFrames - 1);
        float sum = 0.0f;
        if (fmt.sampleFormat == "f32le" || fmt.bytesPerSample == 4) {
            const float *p = reinterpret_cast<const float*>(raw.constData());
            for (int c = 0; c < fmt.channels; ++c) sum += p[idx * fmt.channels + c];
            return (sum / fmt.channels) * 32767.0f;
        }
        const int16_t *p = reinterpret_cast<const int16_t*>(raw.constData());
        for (int c = 0; c < fmt.channels; ++c) sum += static_cast<float>(p[idx * fmt.channels + c]);
        return sum / fmt.channels;
    };

    const qint64 destOffset = overlapStartOut - winStartFrame;
    if (fmt.sampleRateHz == targetRateHz) {
        for (qint64 i = 0; i < outLen; ++i) {
            qint64 srcIdx = (localOutBegin + i) - srcBegin;
            accum[static_cast<size_t>(destOffset + i)] += static_cast<int32_t>(std::lrint(sampleAt(srcIdx)));
        }
    } else {
        for (qint64 i = 0; i < outLen; ++i) {
            double pos = (localOutBegin + i) * ratio - static_cast<double>(srcBegin);
            qint64 idx0 = static_cast<qint64>(std::floor(pos));
            qint64 idx1 = idx0 + 1;
            double frac = pos - static_cast<double>(idx0);
            float v0 = sampleAt(idx0);
            float v1 = sampleAt(idx1);
            float val = static_cast<float>((1.0 - frac) * v0 + frac * v1);
            accum[static_cast<size_t>(destOffset + i)] += static_cast<int32_t>(std::lrint(val));
        }
    }
}

} // namespace

ConversationPlayer::ConversationPlayer(QObject *parent)
    : QObject(parent) {
    m_feedTimer.setInterval(20);
    connect(&m_feedTimer, &QTimer::timeout, this, &ConversationPlayer::onFeedTick);
}

ConversationPlayer::~ConversationPlayer() {
    stop();
    destroyAudioSink();
}

bool ConversationPlayer::loadTake(const QString &takeDir, const TakeManifest &manifest) {
    stop();
    m_takeDir = takeDir;
    m_manifest = manifest;
    m_loaded = true;
    m_positionUs = 0;
    m_cursorFrame = 0.0;
    m_durationUs = manifest.durationUs;

    // Pick native mic sample rate if available (prefer 48 kHz standard)
    if (manifest.tracks.contains(TrackKind::Mic)) {
        m_outputRateHz = std::max(16000, manifest.tracks[TrackKind::Mic].sampleRateHz);
    } else if (manifest.tracks.contains(TrackKind::Rendered)) {
        m_outputRateHz = std::max(16000, manifest.tracks[TrackKind::Rendered].sampleRateHz);
    } else {
        m_outputRateHz = 48000;
    }

    for (const auto &c : manifest.chunks) {
        if (c.track != TrackKind::Received && c.endUs > m_durationUs) {
            m_durationUs = c.endUs;
        }
    }
    emit durationChangedUs(m_durationUs);
    emit positionChangedUs(0);
    return true;
}

void ConversationPlayer::unload() {
    stop();
    m_loaded = false;
    m_takeDir.clear();
    m_manifest = TakeManifest();
    m_durationUs = 0;
    m_positionUs = 0;
    m_cursorFrame = 0.0;
    emit durationChangedUs(0);
    emit positionChangedUs(0);
}

QByteArray ConversationPlayer::renderMixedWindowPcm16(const QString &takeDir,
                                                      const TakeManifest &manifest,
                                                      qint64 startFrame,
                                                      qint64 frameCount,
                                                      int targetRateHz,
                                                      ListenMode mode,
                                                      bool useSentMicInsteadOfRaw,
                                                      float volume) {
    if (frameCount <= 0 || targetRateHz <= 0) return {};
    std::vector<int32_t> accum(static_cast<size_t>(frameCount), 0);

    const bool includeMe = (mode == ListenMode::Both || mode == ListenMode::MeOnly);
    const bool includeAssistant = (mode == ListenMode::Both || mode == ListenMode::AssistantOnly);
    const TrackKind micTrack = useSentMicInsteadOfRaw ? TrackKind::Sent : TrackKind::Mic;

    for (const auto &chunk : manifest.chunks) {
        if (includeMe && chunk.track == micTrack) {
            mixChunkIntoBuffer(takeDir, chunk, startFrame, frameCount, targetRateHz, accum);
        } else if (includeAssistant && chunk.track == TrackKind::Rendered) {
            // IMPORTANT: Only Rendered enters the normal mix; Received tails are NEVER mixed!
            mixChunkIntoBuffer(takeDir, chunk, startFrame, frameCount, targetRateHz, accum);
        }
    }

    QByteArray out(static_cast<int>(frameCount * sizeof(int16_t)), 0);
    int16_t *dst = reinterpret_cast<int16_t*>(out.data());
    const bool applyVol = (std::abs(volume - 1.0f) > 0.0001f);
    for (qint64 i = 0; i < frameCount; ++i) {
        int32_t v = accum[static_cast<size_t>(i)];
        if (applyVol) v = static_cast<int32_t>(std::lrint(static_cast<float>(v) * volume));
        dst[i] = static_cast<int16_t>(std::clamp(v, -32768, 32767));
    }
    return out;
}

QByteArray ConversationPlayer::reconstructReceivedReplyPcm(const QString &takeDir,
                                                           const TakeManifest &manifest,
                                                           const QString &responseId,
                                                           AudioFormatSpec *outFmt) {
    QList<AudioChunkRef> matching;
    for (const auto &c : manifest.chunks) {
        if (c.track == TrackKind::Received && c.responseId == responseId) {
            matching.append(c);
        }
    }
    std::sort(matching.begin(), matching.end(), [](const AudioChunkRef &a, const AudioChunkRef &b) {
        if (a.startFrame != b.startFrame) return a.startFrame < b.startFrame;
        return a.seq < b.seq;
    });

    QByteArray out;
    bool fmtSet = false;
    for (const auto &c : matching) {
        if (!SecurityUtils::isSafeRelativePath(takeDir, c.relativePath)) continue;
        AudioFormatSpec fmt;
        QByteArray pcm = readWavFrames(takeDir + "/" + c.relativePath, 0, c.frameCount > 0 ? c.frameCount : (1LL << 30), &fmt);
        if (!pcm.isEmpty()) {
            if (!fmtSet && outFmt) {
                *outFmt = fmt;
                fmtSet = true;
            }
            out.append(pcm);
        }
    }
    return out;
}

QVector<PeakPair> ConversationPlayer::loadLanePeaks(TrackKind track, int maxBuckets) const {
    if (!m_loaded || m_durationUs <= 0 || maxBuckets <= 0) return {};
    QVector<PeakPair> out(maxBuckets, {0.0f, 0.0f});

    // Try fast peak cache first for Mic/Sent when duration aligns
    QVector<PeakPair> cached = TrackWriter::loadPeaks(m_takeDir, track);
    if (!cached.isEmpty() && (track == TrackKind::Mic || track == TrackKind::Sent)) {
        for (int b = 0; b < maxBuckets; ++b) {
            int i0 = static_cast<int>((static_cast<qint64>(b) * cached.size()) / maxBuckets);
            int i1 = static_cast<int>((static_cast<qint64>(b + 1) * cached.size()) / maxBuckets);
            i1 = std::max(i0 + 1, std::min(i1, static_cast<int>(cached.size())));
            float pMin = 0.0f, pMax = 0.0f;
            for (int i = i0; i < i1; ++i) {
                pMin = std::min(pMin, cached[i].minVal);
                pMax = std::max(pMax, cached[i].maxVal);
            }
            out[b] = {pMin, pMax};
        }
        return out;
    }

    // Windowed chunk scan (memory-bounded: reads 0.5s slices per chunk)
    for (const auto &c : m_manifest.chunks) {
        if (c.track != track) continue;
        if (!SecurityUtils::isSafeRelativePath(m_takeDir, c.relativePath)) continue;
        QString full = m_takeDir + "/" + c.relativePath;
        WavChunkHeaderInfo info = inspectWavFile(full);
        if (!info.valid || info.frameCount <= 0) continue;

        const qint64 stepFrames = std::max<qint64>(1, info.format.sampleRateHz / 2);
        for (qint64 f = 0; f < info.frameCount; f += stepFrames) {
            qint64 count = std::min(stepFrames, info.frameCount - f);
            QByteArray raw = readWavFrames(full, f, count);
            if (raw.isEmpty()) break;
            qint64 blockUs = c.startUs + (f * 1'000'000LL) / info.format.sampleRateHz;
            qint64 blockEndUs = c.startUs + ((f + count) * 1'000'000LL) / info.format.sampleRateHz;
            int b0 = std::clamp<int>(static_cast<int>((blockUs * maxBuckets) / m_durationUs), 0, maxBuckets - 1);
            int b1 = std::clamp<int>(static_cast<int>((blockEndUs * maxBuckets) / m_durationUs), 0, maxBuckets - 1);
            qint64 framesRead = raw.size() / info.format.frameBytes();
            int spanBuckets = std::max(1, b1 - b0 + 1);
            qint64 fpb = std::max<qint64>(1, framesRead / spanBuckets);
            for (int b = b0; b <= b1; ++b) {
                qint64 s0 = (b - b0) * fpb;
                qint64 s1 = std::min(framesRead, s0 + fpb);
                float pMin = out[b].minVal, pMax = out[b].maxVal;
                if (info.format.sampleFormat == "f32le" || info.format.bytesPerSample == 4) {
                    const float *p = reinterpret_cast<const float*>(raw.constData());
                    for (qint64 i = s0; i < s1; ++i) {
                        float v = p[i * info.format.channels];
                        if (v < pMin) pMin = v;
                        if (v > pMax) pMax = v;
                    }
                } else {
                    const int16_t *p = reinterpret_cast<const int16_t*>(raw.constData());
                    for (qint64 i = s0; i < s1; ++i) {
                        float v = static_cast<float>(p[i * info.format.channels]) / 32768.0f;
                        if (v < pMin) pMin = v;
                        if (v > pMax) pMax = v;
                    }
                }
                out[b] = {pMin, pMax};
            }
        }
    }
    return out;
}

void ConversationPlayer::ensureAudioSink() {
    if (m_audioSink && m_sinkIo) return;
    QAudioFormat fmt;
    fmt.setSampleRate(m_auditionMode ? m_auditionRateHz : m_outputRateHz);
    fmt.setChannelCount(1);
    fmt.setSampleFormat(QAudioFormat::Int16);
    QAudioDevice dev = QMediaDevices::defaultAudioOutput();
    if (dev.isNull()) {
        // Headless / offscreen environment — keep clock advancing silently
        return;
    }
    if (!dev.isFormatSupported(fmt)) {
        fmt.setSampleRate(dev.preferredFormat().sampleRate());
        if (!m_auditionMode) m_outputRateHz = fmt.sampleRate();
    }
    m_audioSink = new QAudioSink(dev, fmt, this);
    m_audioSink->setBufferSize(fmt.sampleRate() * 2 / 5); // ~200 ms buffer
    m_sinkIo = m_audioSink->start();
}

void ConversationPlayer::destroyAudioSink() {
    if (m_audioSink) {
        m_audioSink->reset();
        m_audioSink->stop();
        delete m_audioSink;
        m_audioSink = nullptr;
        m_sinkIo = nullptr;
    }
}

void ConversationPlayer::play() {
    if (!m_loaded && !m_auditionMode) return;
    if (m_playing) return;
    m_playing = true;
    m_paused = false;
    ensureAudioSink();
    if (m_audioSink) m_audioSink->resume();
    m_feedTimer.start();
    emit playbackStateChanged(true, false);
}

void ConversationPlayer::pause() {
    if (!m_playing) return;
    m_playing = false;
    m_paused = true;
    m_feedTimer.stop();
    if (m_audioSink) m_audioSink->suspend();
    emit playbackStateChanged(false, true);
}

void ConversationPlayer::togglePlayPause() {
    if (m_playing) pause();
    else play();
}

void ConversationPlayer::stop() {
    m_playing = false;
    m_paused = false;
    m_rangeActive = false;
    m_auditionMode = false;
    m_auditionPcm.clear();
    m_auditionBytePos = 0;
    m_feedTimer.stop();
    destroyAudioSink();
    m_positionUs = 0;
    m_cursorFrame = 0.0;
    emit playbackStateChanged(false, false);
    emit positionChangedUs(0);
}

void ConversationPlayer::seekUs(qint64 posUs) {
    m_auditionMode = false;
    m_positionUs = std::clamp<qint64>(posUs, 0, m_durationUs);
    m_cursorFrame = static_cast<double>(m_positionUs) * m_outputRateHz / 1'000'000.0;
    if (m_audioSink) {
        m_audioSink->reset();
        m_sinkIo = m_audioSink->start();
    }
    emit positionChangedUs(m_positionUs);
}

void ConversationPlayer::playRangeUs(qint64 startUs, qint64 endUs, bool loop) {
    if (!m_loaded || endUs <= startUs) return;
    m_auditionMode = false;
    m_rangeStartUs = std::clamp<qint64>(startUs, 0, m_durationUs);
    m_rangeEndUs = std::clamp<qint64>(endUs, m_rangeStartUs + 1000, m_durationUs);
    m_loopRange = loop;
    m_rangeActive = true;
    seekUs(m_rangeStartUs);
    play();
}

void ConversationPlayer::playInContextUs(qint64 startUs, qint64 endUs, bool loop) {
    playRangeUs(startUs - m_contextLeadInUs, endUs + m_contextTailUs, loop);
}

void ConversationPlayer::stopRange() {
    m_rangeActive = false;
    m_loopRange = false;
}

void ConversationPlayer::setListenMode(ListenMode mode) {
    if (m_listenMode != mode) {
        m_listenMode = mode;
        emit listenModeChanged(mode);
    }
}

void ConversationPlayer::setUseSentMic(bool useSent) {
    m_useSentMic = useSent;
}

void ConversationPlayer::setPlaybackRate(qreal rate) {
    qreal clamped = std::clamp<qreal>(rate, 0.25, 4.0);
    if (std::abs(m_playbackRate - clamped) > 0.001) {
        m_playbackRate = clamped;
        emit playbackRateChanged(m_playbackRate);
    }
}

void ConversationPlayer::setVolume(float vol) {
    m_volume = std::clamp(vol, 0.0f, 1.0f);
}

void ConversationPlayer::setMuted(bool muted) {
    m_muted = muted;
}

void ConversationPlayer::setContextPaddingMs(qint64 leadInMs, qint64 tailMs) {
    m_contextLeadInUs = std::max<qint64>(0, leadInMs) * 1000LL;
    m_contextTailUs = std::max<qint64>(0, tailMs) * 1000LL;
}

void ConversationPlayer::playReceivedReply(const QString &responseId) {
    AudioFormatSpec fmt;
    QByteArray pcm = reconstructReceivedReplyPcm(m_takeDir, m_manifest, responseId, &fmt);
    if (pcm.isEmpty()) {
        emit errorOccurred(QStringLiteral("No received audio found for reply %1").arg(responseId));
        return;
    }
    stop();
    m_auditionMode = true;
    m_auditionPcm = pcm;
    m_auditionRateHz = fmt.sampleRateHz;
    m_auditionBytePos = 0;
    play();
}

void ConversationPlayer::onFeedTick() {
    if (!m_playing) return;
    feedAudioBuffer();
}

void ConversationPlayer::feedAudioBuffer() {
    if (m_auditionMode) {
        const qint64 chunkBytes = (m_auditionRateHz / 25) * 2; // 40ms
        if (m_sinkIo && m_audioSink) {
            if (m_audioSink->bytesFree() < chunkBytes) return;
        }
        QByteArray slice = m_auditionPcm.mid(static_cast<int>(m_auditionBytePos), static_cast<int>(chunkBytes));
        if (slice.isEmpty()) {
            stop();
            return;
        }
        if (m_sinkIo) m_sinkIo->write(slice);
        m_auditionBytePos += slice.size();
        return;
    }

    const qint64 outFrames = m_outputRateHz / 25; // 40 ms slice
    const qint64 outBytes = outFrames * static_cast<qint64>(sizeof(int16_t));
    if (m_sinkIo && m_audioSink) {
        if (m_audioSink->bytesFree() < outBytes) return;
    }

    const qint64 srcStart = static_cast<qint64>(std::floor(m_cursorFrame));
    const qint64 srcSpan = std::max<qint64>(1, static_cast<qint64>(std::ceil(outFrames * m_playbackRate)) + 1);
    const float effectiveVol = m_muted ? 0.0f : m_volume;

    QByteArray srcPcm = renderMixedWindowPcm16(m_takeDir, m_manifest, srcStart, srcSpan,
                                               m_outputRateHz, m_listenMode, m_useSentMic, effectiveVol);

    // Variable speed resampling (single clock, preserves exact position)
    QByteArray outPcm;
    if (std::abs(m_playbackRate - 1.0) < 0.001) {
        outPcm = srcPcm.left(static_cast<int>(outBytes));
    } else {
        outPcm.resize(static_cast<int>(outBytes));
        const int16_t *src = reinterpret_cast<const int16_t*>(srcPcm.constData());
        int srcCount = srcPcm.size() / 2;
        int16_t *dst = reinterpret_cast<int16_t*>(outPcm.data());
        for (qint64 i = 0; i < outFrames; ++i) {
            double pos = i * m_playbackRate;
            int idx0 = std::clamp(static_cast<int>(std::floor(pos)), 0, std::max(0, srcCount - 1));
            int idx1 = std::min(idx0 + 1, std::max(0, srcCount - 1));
            double frac = pos - idx0;
            double v = (1.0 - frac) * src[idx0] + frac * src[idx1];
            dst[i] = static_cast<int16_t>(std::clamp(std::lrint(v), -32768L, 32767L));
        }
    }

    if (m_sinkIo && !outPcm.isEmpty()) {
        m_sinkIo->write(outPcm);
    }

    m_cursorFrame += outFrames * m_playbackRate;
    m_positionUs = static_cast<qint64>(std::llround(m_cursorFrame * 1'000'000.0 / m_outputRateHz));

    if (m_rangeActive && m_positionUs >= m_rangeEndUs) {
        if (m_loopRange) {
            seekUs(m_rangeStartUs);
            return;
        } else {
            qint64 rs = m_rangeStartUs, re = m_rangeEndUs;
            pause();
            seekUs(rs);
            m_rangeActive = false;
            emit rangeFinished(rs, re);
            return;
        }
    }

    if (m_positionUs >= m_durationUs) {
        m_positionUs = m_durationUs;
        pause();
        emit positionChangedUs(m_positionUs);
        return;
    }

    emit positionChangedUs(m_positionUs);
}

} // namespace OratoV2
