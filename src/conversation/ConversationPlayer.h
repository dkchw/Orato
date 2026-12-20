#pragma once

#include <QObject>
#include <QAudioSink>
#include <QAudioFormat>
#include <QMediaDevices>
#include <QIODevice>
#include <QTimer>
#include <QVector>
#include <QString>
#include <mutex>
#include <vector>
#include "ConversationTypes.h"
#include "TrackWriter.h"

namespace OratoV2 {

// Shared windowed dual-track mixer & playback engine for Conversation takes.
// - Uses ONE playback clock and ONE output sink (QAudioSink) for both lanes.
// - Reads ONLY the requested window from chunked WAV storage (handles 3h takes in low RAM).
// - Supports Both, MeOnly, AssistantOnly at the exact same playhead.
// - Never mixes TrackKind::Received into the normal mix (only Mic + Rendered!).
// - Optional SentMic fallback flag if speaker bleed is present.
class ConversationPlayer : public QObject {
    Q_OBJECT

public:
    explicit ConversationPlayer(QObject *parent = nullptr);
    ~ConversationPlayer() override;

    bool loadTake(const QString &takeDir, const TakeManifest &manifest);
    void unload();
    bool isLoaded() const { return m_loaded; }
    QString takeDirectory() const { return m_takeDir; }
    TakeManifest manifest() const { return m_manifest; }

    // Render any time window [startFrame, startFrame + frameCount) at targetRateHz into mono int16 PCM.
    // Shared production path used by BOTH live playback AND SessionExporter!
    static QByteArray renderMixedWindowPcm16(const QString &takeDir,
                                             const TakeManifest &manifest,
                                             qint64 startFrame,
                                             qint64 frameCount,
                                             int targetRateHz,
                                             ListenMode mode,
                                             bool useSentMicInsteadOfRaw = false,
                                             float volume = 1.0f);

    // Reconstruct a single received assistant reply at its native rate, byte-for-byte losslessly.
    static QByteArray reconstructReceivedReplyPcm(const QString &takeDir,
                                                  const TakeManifest &manifest,
                                                  const QString &responseId,
                                                  AudioFormatSpec *outFmt = nullptr);

    // Load downsampled visual waveform peaks for a lane (reads cache if available, else windowed scan)
    QVector<PeakPair> loadLanePeaks(TrackKind track, int maxBuckets = 2400) const;

    // Transport properties
    qint64 durationUs() const { return m_durationUs; }
    qint64 positionUs() const { return m_positionUs; }
    bool isPlaying() const { return m_playing; }
    bool isPaused() const { return m_paused; }
    ListenMode listenMode() const { return m_listenMode; }
    qreal playbackRate() const { return m_playbackRate; }
    float volume() const { return m_volume; }
    bool isMuted() const { return m_muted; }
    bool useSentMic() const { return m_useSentMic; }
    qint64 contextLeadInUs() const { return m_contextLeadInUs; }
    qint64 contextTailUs() const { return m_contextTailUs; }
    bool isLoopingRange() const { return m_loopRange; }
    int outputSampleRateHz() const { return m_outputRateHz; }

public slots:
    void play();
    void pause();
    void togglePlayPause();
    void stop();
    void seekUs(qint64 posUs);
    void seekMs(qint64 posMs) { seekUs(posMs * 1000LL); }
    void skipBackwardMs(qint64 ms = 5000) { seekUs(m_positionUs - ms * 1000LL); }
    void skipForwardMs(qint64 ms = 5000) { seekUs(m_positionUs + ms * 1000LL); }

    void playRangeUs(qint64 startUs, qint64 endUs, bool loop = false);
    void playInContextUs(qint64 startUs, qint64 endUs, bool loop = false);
    void stopRange();
    void setLoopRange(bool loop) { m_loopRange = loop; }

    void setListenMode(ListenMode mode);
    void setUseSentMic(bool useSent);
    void setPlaybackRate(qreal rate);
    void setVolume(float vol);
    void setMuted(bool muted);
    void setContextPaddingMs(qint64 leadInMs, qint64 tailMs);

    // Audition a single received reply (including unplayed tail) cleanly via a separate one-shot buffer
    void playReceivedReply(const QString &responseId);

signals:
    void positionChangedUs(qint64 posUs);
    void durationChangedUs(qint64 durUs);
    void playbackStateChanged(bool playing, bool paused);
    void listenModeChanged(ListenMode mode);
    void playbackRateChanged(qreal rate);
    void rangeFinished(qint64 startUs, qint64 endUs);
    void errorOccurred(const QString &msg);

private slots:
    void onFeedTick();

private:
    void ensureAudioSink();
    void destroyAudioSink();
    void feedAudioBuffer();

    QString m_takeDir;
    TakeManifest m_manifest;
    bool m_loaded = false;
    qint64 m_durationUs = 0;
    qint64 m_positionUs = 0;
    int m_outputRateHz = 48000;

    ListenMode m_listenMode = ListenMode::Both;
    bool m_useSentMic = false;
    qreal m_playbackRate = 1.0;
    float m_volume = 1.0f;
    bool m_muted = false;
    qint64 m_contextLeadInUs = 2'000'000; // 2s default
    qint64 m_contextTailUs = 2'000'000;   // 2s default

    bool m_playing = false;
    bool m_paused = false;
    bool m_rangeActive = false;
    bool m_loopRange = false;
    qint64 m_rangeStartUs = 0;
    qint64 m_rangeEndUs = 0;

    // One-shot received reply audition buffer
    bool m_auditionMode = false;
    QByteArray m_auditionPcm;
    int m_auditionRateHz = 24000;
    qint64 m_auditionBytePos = 0;

    QAudioSink *m_audioSink = nullptr;
    QIODevice *m_sinkIo = nullptr;
    QTimer m_feedTimer;

    // Fractional cursor for variable-speed playback on single output clock
    double m_cursorFrame = 0.0;
    qint64 m_lastRenderedSourceFrame = 0;
    double m_resamplePhase = 0.0;
};

} // namespace OratoV2
