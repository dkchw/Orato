#include "AudioFanout.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace OratoV2 {

ContinuousResampler::ContinuousResampler(int targetRateHz)
    : m_targetRateHz(std::max(8000, targetRateHz)) {}

void ContinuousResampler::reset() {
    m_lastInRateHz = 0;
    m_phase = 0.0;
    m_prevSample = 0.0f;
    m_hasPrev = false;
    m_totalOutFrames = 0;
}

QByteArray ContinuousResampler::process(const QByteArray &inPcm, const AudioFormatSpec &inFmt, float gain) {
    if (inPcm.isEmpty() || !inFmt.isValid()) return {};

    const int channels = inFmt.channels;
    const int inRate = inFmt.sampleRateHz;
    const qint64 inFrames = inPcm.size() / inFmt.frameBytes();
    if (inFrames <= 0) return {};

    // Convert input block to mono float in [-1, 1]
    std::vector<float> mono(static_cast<size_t>(inFrames));
    if (inFmt.sampleFormat == "f32le" || inFmt.bytesPerSample == 4) {
        const float *src = reinterpret_cast<const float*>(inPcm.constData());
        for (qint64 f = 0; f < inFrames; ++f) {
            float sum = 0.0f;
            for (int c = 0; c < channels; ++c) sum += src[f * channels + c];
            mono[static_cast<size_t>(f)] = sum / channels;
        }
    } else {
        const int16_t *src = reinterpret_cast<const int16_t*>(inPcm.constData());
        for (qint64 f = 0; f < inFrames; ++f) {
            float sum = 0.0f;
            for (int c = 0; c < channels; ++c) sum += static_cast<float>(src[f * channels + c]) / 32768.0f;
            mono[static_cast<size_t>(f)] = sum / channels;
        }
    }

    if (m_lastInRateHz != inRate) {
        m_lastInRateHz = inRate;
        m_phase = 0.0;
        m_prevSample = mono[0];
        m_hasPrev = true;
    }

    std::vector<int16_t> out;
    if (inRate == m_targetRateHz) {
        out.resize(static_cast<size_t>(inFrames));
        for (qint64 f = 0; f < inFrames; ++f) {
            float s = std::clamp(mono[static_cast<size_t>(f)] * gain, -1.0f, 1.0f);
            out[static_cast<size_t>(f)] = static_cast<int16_t>(std::lrint(s * 32767.0f));
        }
        m_prevSample = mono.back();
        m_hasPrev = true;
    } else {
        const double step = static_cast<double>(inRate) / static_cast<double>(m_targetRateHz);
        out.reserve(static_cast<size_t>(std::ceil(static_cast<double>(inFrames) / step)) + 2);
        while (m_phase < static_cast<double>(inFrames)) {
            float s0 = 0.0f;
            float s1 = 0.0f;
            double frac = 0.0;
            if (m_phase < 0.0) {
                s0 = m_hasPrev ? m_prevSample : mono[0];
                s1 = mono[0];
                frac = m_phase + 1.0;
            } else {
                size_t idx0 = static_cast<size_t>(std::floor(m_phase));
                size_t idx1 = std::min(idx0 + 1, mono.size() - 1);
                s0 = mono[idx0];
                s1 = mono[idx1];
                frac = m_phase - static_cast<double>(idx0);
            }
            float val = static_cast<float>((1.0 - frac) * s0 + frac * s1);
            val = std::clamp(val * gain, -1.0f, 1.0f);
            out.push_back(static_cast<int16_t>(std::lrint(val * 32767.0f)));
            m_phase += step;
        }
        m_phase -= static_cast<double>(inFrames);
        m_prevSample = mono.back();
        m_hasPrev = true;
    }

    m_totalOutFrames += static_cast<qint64>(out.size());
    return QByteArray(reinterpret_cast<const char*>(out.data()),
                      static_cast<int>(out.size() * sizeof(int16_t)));
}

// -----------------------------------------------------------------------------
// BoundedAudioQueue
// -----------------------------------------------------------------------------
BoundedAudioQueue::BoundedAudioQueue(const QString &name, int maxBlocks)
    : m_name(name), m_maxBlocks(std::max(1, maxBlocks)) {}

bool BoundedAudioQueue::push(const SentAudioBlock &block) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (static_cast<int>(m_queue.size()) >= m_maxBlocks) {
        m_dropped.fetch_add(1);
        return false;
    }
    m_queue.push_back(block);
    return true;
}

bool BoundedAudioQueue::pop(SentAudioBlock &out) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_queue.empty()) return false;
    out = std::move(m_queue.front());
    m_queue.pop_front();
    return true;
}

void BoundedAudioQueue::clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_queue.clear();
}

int BoundedAudioQueue::size() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return static_cast<int>(m_queue.size());
}

// -----------------------------------------------------------------------------
// AudioFanout
// -----------------------------------------------------------------------------
AudioFanout::AudioFanout(TrackWriter *writer, QObject *parent)
    : QObject(parent)
    , m_writer(writer)
    , m_resampler(16000)
    , m_sophonQueue(QStringLiteral("sophon"), 150) // ~15s max buffer
    , m_sonioxQueue(QStringLiteral("soniox"), 200) // ~20s max buffer
{}

void AudioFanout::resetForNewEpoch(quint64 runGeneration, const QString &epochId) {
    m_runGeneration.store(runGeneration);
    m_currentEpochId = epochId;
    m_packetAccum.clear();
    m_packetSourceFrameCount = 0;
    m_resampler.reset();
}

void AudioFanout::setTargetSendRate(int rateHz) {
    m_sendRateHz = std::max(8000, rateHz);
    m_resampler = ContinuousResampler(m_sendRateHz);
}

void AudioFanout::setSophonQueueEnabled(bool enabled) {
    m_sophonEnabled.store(enabled);
    if (!enabled) m_sophonQueue.clear();
}

void AudioFanout::setSonioxQueueEnabled(bool enabled) {
    m_sonioxEnabled.store(enabled);
    if (!enabled) m_sonioxQueue.clear();
}

void AudioFanout::purgeAllProviderQueues() {
    m_sophonQueue.clear();
    m_sonioxQueue.clear();
    m_packetAccum.clear();
    m_packetSourceFrameCount = 0;
}

void AudioFanout::purgeSophonQueue() {
    m_sophonQueue.clear();
}

void AudioFanout::purgeSonioxQueue() {
    m_sonioxQueue.clear();
}

void AudioFanout::pushMicBlock(const QByteArray &rawPcm,
                               const AudioFormatSpec &format,
                               qint64 startUs,
                               const QString &epochId) {
    if (rawPcm.isEmpty() || !format.isValid()) return;
    const qint64 inFrames = rawPcm.size() / format.frameBytes();
    if (inFrames <= 0) return;

    const QString useEpoch = epochId.isEmpty() ? m_currentEpochId : epochId;
    const qint64 srcStartFrame = m_micFrameOffset;
    m_micFrameOffset += inFrames;
    const qint64 seq = ++m_blockSeq;

    const bool muted = m_muted.load();

    // 1. Original microphone samples saved BEFORE app gain, resampling, or mute replacement
    // (When muted, caller should not pass real mic audio; if called with silence while muted, record gap separately.)
    if (m_writer && !muted) {
        m_writer->appendAudioBlock(TrackKind::Mic, rawPcm, format, srcStartFrame, startUs, QString(), useEpoch, static_cast<int>(seq));
    }

    // 2. Compute lightweight incremental peak buckets (~10ms each) — O(block_size)
    QVector<PeakPair> newPeaks;
    const int bucketFrames = std::max(1, format.sampleRateHz / 100);
    if (!muted) {
        for (qint64 f = 0; f < inFrames; f += bucketFrames) {
            qint64 end = std::min(inFrames, f + bucketFrames);
            float pMin = 0.0f, pMax = 0.0f;
            if (format.sampleFormat == "f32le" || format.bytesPerSample == 4) {
                const float *s = reinterpret_cast<const float*>(rawPcm.constData());
                for (qint64 i = f; i < end; ++i) {
                    float v = s[i * format.channels];
                    if (v < pMin) pMin = v;
                    if (v > pMax) pMax = v;
                }
            } else {
                const int16_t *s = reinterpret_cast<const int16_t*>(rawPcm.constData());
                for (qint64 i = f; i < end; ++i) {
                    float v = static_cast<float>(s[i * format.channels]) / 32768.0f;
                    if (v < pMin) pMin = v;
                    if (v > pMax) pMax = v;
                }
            }
            newPeaks.append({pMin, pMax});
        }
        m_peakCount += newPeaks.size();
        qint64 endUs = startUs + (inFrames * 1'000'000LL) / format.sampleRateHz;
        emit micPeaksAppended(newPeaks, endUs);
    }

    // 3. Sent microphone stream (mono pcm_s16le at m_sendRateHz)
    QByteArray sentPcm;
    if (muted) {
        if (!m_sendSilenceWhenMuted.load()) {
            return;
        }
        // Generate exact-duration zero silence only when continuity silence is required
        qint64 silFrames = (inFrames * m_sendRateHz) / format.sampleRateHz;
        sentPcm.fill(0, static_cast<int>(silFrames * sizeof(int16_t)));
    } else {
        sentPcm = m_resampler.process(rawPcm, format, m_inputGain);
    }

    if (!sentPcm.isEmpty()) {
        emitChunkedSentBlocks(sentPcm, startUs, srcStartFrame, inFrames, useEpoch);
    }
}

void AudioFanout::emitChunkedSentBlocks(const QByteArray &pcm16k,
                                        qint64 startUs,
                                        qint64 sourceStartFrame,
                                        qint64 sourceFrameCount,
                                        const QString &epochId) {
    // 100 ms packet size = m_sendRateHz / 10 frames * 2 bytes (1600 samples = 3200 bytes @ 16kHz)
    const int targetBytes = (m_sendRateHz / 10) * static_cast<int>(sizeof(int16_t));
    if (m_packetAccum.isEmpty()) {
        m_packetStartUs = startUs;
        m_packetSourceStartFrame = sourceStartFrame;
        m_packetSourceFrameCount = 0;
    }
    m_packetAccum.append(pcm16k);
    m_packetSourceFrameCount += sourceFrameCount;

    while (m_packetAccum.size() >= targetBytes) {
        QByteArray packet = m_packetAccum.left(targetBytes);
        m_packetAccum.remove(0, targetBytes);

        qint64 sentFrames = targetBytes / static_cast<int>(sizeof(int16_t));
        qint64 durUs = (sentFrames * 1'000'000LL) / m_sendRateHz;

        AudioFormatSpec sentFmt;
        sentFmt.sampleRateHz = m_sendRateHz;
        sentFmt.channels = 1;
        sentFmt.sampleFormat = QStringLiteral("pcm_s16le");
        sentFmt.bytesPerSample = 2;

        // Only write sent track when cloud transmission is active or packetized
        if (m_writer && (m_sophonEnabled.load() || m_sonioxEnabled.load())) {
            m_writer->appendAudioBlock(TrackKind::Sent, packet, sentFmt,
                                       m_sentFrameOffset, m_packetStartUs,
                                       QString(), epochId, static_cast<int>(m_blockSeq));
        }

        SentAudioBlock block;
        block.runGeneration = m_runGeneration.load();
        block.seq = m_blockSeq;
        block.sourceStartFrame = m_packetSourceStartFrame;
        block.sourceFrameCount = m_packetSourceFrameCount;
        block.sentStartFrame = m_sentFrameOffset;
        block.sentFrameCount = sentFrames;
        block.startUs = m_packetStartUs;
        block.endUs = m_packetStartUs + durUs;
        block.sampleRateHz = m_sendRateHz;
        block.pcm16le = packet;
        block.isSilenceForMute = m_muted.load();

        m_sentFrameOffset += sentFrames;
        m_packetStartUs += durUs;
        m_packetSourceStartFrame = sourceStartFrame + sourceFrameCount;
        m_packetSourceFrameCount = 0;

        if (m_sophonEnabled.load()) m_sophonQueue.push(block);
        if (m_sonioxEnabled.load()) m_sonioxQueue.push(block);
        emit sentBlockReady(block);
    }
}

void AudioFanout::flushPendingChunk(const QString &epochId) {
    if (m_packetAccum.isEmpty()) return;
    QByteArray packet = m_packetAccum;
    m_packetAccum.clear();

    qint64 sentFrames = packet.size() / static_cast<int>(sizeof(int16_t));
    if (sentFrames <= 0) return;
    qint64 durUs = (sentFrames * 1'000'000LL) / m_sendRateHz;

    AudioFormatSpec sentFmt{m_sendRateHz, 1, QStringLiteral("pcm_s16le"), 2};
    if (m_writer && (m_sophonEnabled.load() || m_sonioxEnabled.load())) {
        m_writer->appendAudioBlock(TrackKind::Sent, packet, sentFmt,
                                   m_sentFrameOffset, m_packetStartUs,
                                   QString(), epochId.isEmpty() ? m_currentEpochId : epochId,
                                   static_cast<int>(m_blockSeq));
    }
    SentAudioBlock block;
    block.runGeneration = m_runGeneration.load();
    block.seq = m_blockSeq;
    block.sourceStartFrame = m_packetSourceStartFrame;
    block.sourceFrameCount = m_packetSourceFrameCount;
    block.sentStartFrame = m_sentFrameOffset;
    block.sentFrameCount = sentFrames;
    block.startUs = m_packetStartUs;
    block.endUs = m_packetStartUs + durUs;
    block.sampleRateHz = m_sendRateHz;
    block.pcm16le = packet;
    block.isSilenceForMute = m_muted.load();
    m_sentFrameOffset += sentFrames;
    m_packetSourceFrameCount = 0;

    if (m_sophonEnabled.load()) m_sophonQueue.push(block);
    if (m_sonioxEnabled.load()) m_sonioxQueue.push(block);
    emit sentBlockReady(block);
}

} // namespace OratoV2
