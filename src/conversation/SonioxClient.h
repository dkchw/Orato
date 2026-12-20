#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QJsonObject>
#include <deque>
#include <atomic>
#include "ConversationTypes.h"
#include "AudioFanout.h"
#include "TrackWriter.h"

#if ORATO_HAS_CLOUD
class QWebSocket;
#endif

namespace OratoV2 {

struct SonioxConfig {
    QString endpoint = QStringLiteral("wss://stt-rt.soniox.com/transcribe-websocket");
    QString model = QStringLiteral("stt-rt-v6");
    int sampleRateHz = 16000;
    QStringList languageHints = {QStringLiteral("de"), QStringLiteral("en"), QStringLiteral("vi")};
    QStringList vocabulary; // optional lesson terms (never patient data!)
    bool enableLanguageIdentification = true;
    bool enableEndpointDetection = true;
    bool enableReconnect = true;
    int idleTimeoutMs = 20000;
    QString clientReferenceId;
    int maxSessionSeconds = 5 * 3600; // Documented 5h limit accommodates 3h session
};

// Real Soniox stt-rt-v6 WebSocket client (independent learner captions stream).
// - Sends initial JSON config frame, then binary pcm_s16le 16kHz mono frames.
// - Replaces interim suffix in place, commits final tokens EXACTLY ONCE.
// - Tracks seq/last_seq and holds reconnect_token IN MEMORY ONLY (never written to disk/logs!).
// - Bounded resend window on authorized reconnect using last_request.
// - Graceful finish sends empty TEXT frame; Stop/budget cutoff disconnects immediately.
class SonioxClient : public QObject {
    Q_OBJECT

public:
    explicit SonioxClient(TrackWriter *writer = nullptr, QObject *parent = nullptr);
    ~SonioxClient() override;

    static bool isCompiledIn();

    void setTrackWriter(TrackWriter *w) { m_writer = w; }
    void setAudioQueue(BoundedAudioQueue *q) { m_queue = q; }

    bool connectSession(quint64 runGeneration,
                        const QString &epochId,
                        const SonioxConfig &config,
                        const QString &runtimeApiKey,
                        bool attemptReconnectFromPrevious = false);

    // Set explicit take-clock origin (e.g. 30s on Append in Record mode)
    void setEpochStartTakeUs(qint64 startUs) { m_epochStartTakeUs = std::max<qint64>(0, startUs); m_explicitEpochOrigin = true; }
    qint64 epochStartTakeUs() const { return m_epochStartTakeUs; }

    // Graceful finish: flushes queued audio blocks first (never called on privacy stop!), then sends empty TEXT frame
    void finishGracefully();
    QString lastError() const { return m_lastError; }

    // Immediate abort (manual Stop / Pause all / budget cutoff)
    void disconnectImmediately(const QString &reason = QStringLiteral("user_stop"));

    // Send one binary audio block (also callable in protocol tests)
    bool sendBinaryAudio(const SentAudioBlock &block);

    // Parse incoming server JSON message (public for direct unit testing)
    void handleServerMessageJson(const QJsonObject &msg, qint64 nowUs);

    bool isConnected() const { return m_connected.load(); }
    QString activeEpochId() const { return m_epochId; }
    qint64 lastSeqReceived() const { return m_lastSeq; }
    bool hasReconnectTokenInMemory() const { return !m_reconnectTokenInMemory.isEmpty(); }
    qint64 bytesSent() const { return m_bytesSent.load(); }
    qint64 bytesReceived() const { return m_bytesReceived.load(); }

    // Map provider offset ms to monotonic take us anchored at epoch start
    qint64 mapProviderMsToTakeUs(qint64 providerMs) const;

signals:
    void connected(quint64 runGen, const QString &epochId);
    void reconnected(quint64 runGen, const QString &epochId, qint64 lastRequestAcked);
    void disconnected(quint64 runGen, const QString &epochId, const QString &reason);
    void draftCaptionUpdated(quint64 runGen, const QString &cueId, qint64 startUs, qint64 endUs,
                             const QString &text, const QString &language, const QString &epochId);
    void finalCaptionCommitted(quint64 runGen, const QString &cueId, qint64 startUs, qint64 endUs,
                               const QString &text, double confidence, const QString &language,
                               const QList<WordTiming> &words, const QString &epochId);
    void streamFinished(quint64 runGen, const QString &epochId);
    void errorOccurred(quint64 runGen, const QString &message);
    void networkBytesTransferred(qint64 sentDelta, qint64 recvDelta);

private slots:
    void onPumpTick();

private:
    struct ResendFrame {
        qint64 requestIndex = 0;
        QByteArray pcmBytes;
    };

    void sendStartConfig();
    void sendReconnectRequest();
    void logSanitized(const QString &dir, const QJsonObject &obj);

    TrackWriter *m_writer = nullptr;
    BoundedAudioQueue *m_queue = nullptr;
    SonioxConfig m_config;

    quint64 m_runGeneration = 0;
    QString m_epochId;
    QString m_runtimeApiKey; // memory only
    // Reconnect secrets held strictly in RAM — NEVER persisted or logged!
    QString m_reconnectTokenInMemory;
    QString m_reconnectUrlInMemory;

    qint64 m_lastSeq = 0;
    qint64 m_highestFinalizedSeq = 0;
    qint64 m_clientRequestSeq = 0;
    qint64 m_epochStartTakeUs = 0;
    bool m_explicitEpochOrigin = false;
    QString m_lastError;
    qint64 m_currentCueStartUs = -1;
    qint64 m_currentCueEndUs = -1;
    QString m_currentCueId;
    QString m_finalBuffer;
    QString m_lastLanguage;
    QList<WordTiming> m_finalWords;
    double m_confSum = 0.0;
    int m_confCount = 0;

    std::deque<ResendFrame> m_resendWindow; // bounded to 200 frames (~20s)
    std::atomic<bool> m_connected{false};
    std::atomic<qint64> m_bytesSent{0};
    std::atomic<qint64> m_bytesReceived{0};
    QTimer m_pumpTimer;
    bool m_isReconnecting = false;

#if ORATO_HAS_CLOUD
    QWebSocket *m_socket = nullptr;
#endif
};

} // namespace OratoV2
