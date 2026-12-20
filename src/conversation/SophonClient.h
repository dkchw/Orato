#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <atomic>
#include "ConversationTypes.h"
#include "AudioFanout.h"
#include "BudgetController.h"
#include "TrackWriter.h"

#if ORATO_HAS_CLOUD
class QWebSocket;
#endif

namespace OratoV2 {

struct SophonConfig {
    QString endpoint = QStringLiteral("wss://api.adventists.ai/sophon/v1/realtime");
    QString model = QStringLiteral("sophon-realtime-v2");
    QString voice; // empty = omit voice field so server chooses its built-in default
    QString instructions = QStringLiteral("You are a friendly, patient language conversation partner.");
    QString continuitySummary;
    int maxSessionSeconds = 1800; // Documented 30-min paid session limit
    int idleCutoffSeconds = 120;  // Documented 120s idle cutoff
    bool allowAutoRenewal = false;
    int outputSampleRateHz = 24000;
};

// Real Sophon Realtime v2 WebSocket client (full-duplex speech-to-speech).
// - Sends 100ms Base64 PCM16 16kHz mono frames (including silence).
// - Never cancels playback on learner backchannel alone ("mhm") — only explicit
//   Stop reply or server `audio.cancelled` event fences playback!
// - Fences every callback by runGeneration and archives protocol frames secret-free.
class SophonClient : public QObject {
    Q_OBJECT

public:
    explicit SophonClient(BudgetController *budget = nullptr,
                          TrackWriter *writer = nullptr,
                          QObject *parent = nullptr);
    ~SophonClient() override;

    static bool isCompiledIn();

    void setBudgetController(BudgetController *b) { m_budget = b; }
    void setTrackWriter(TrackWriter *w) { m_writer = w; }
    void setAudioQueue(BoundedAudioQueue *q) { m_queue = q; }
    void setClock(IClock *clock) { m_clock = clock ? clock : &m_defaultClock; }

    QString lastDiagnosticsSummary() const;
    QString lastError() const { return m_lastError; }

    bool connectSession(quint64 runGeneration,
                        const QString &epochId,
                        const QString &takeId,
                        const SophonConfig &config,
                        const QString &runtimeApiKey,
                        const QString &reservationId = QString());

    void disconnectImmediately(const QString &reason = QStringLiteral("user_stop"));
    void cancelActiveResponse(const QString &responseId = QString());

    // Push a single 100ms block immediately (also used by deterministic protocol tests)
    bool sendAudioAppend(const SentAudioBlock &block);

    bool isConnected() const { return m_connected.load(); }
    QString activeEpochId() const { return m_epochId; }
    QString activeResponseId() const { return m_activeResponseId; }
    int remainingSessionSeconds() const;
    qint64 bytesSent() const { return m_bytesSent.load(); }
    qint64 bytesReceived() const { return m_bytesReceived.load(); }

    // Parse incoming server JSON event (public for direct unit testing without live socket)
    void handleServerEventJson(const QJsonObject &msg, qint64 nowUs);

signals:
    void connected(quint64 runGen, const QString &epochId);
    void sessionUpdated(quint64 runGen, const QString &epochId);
    void disconnected(quint64 runGen, const QString &epochId, const QString &reason);
    void responseCreated(quint64 runGen, const QString &responseId);
    void assistantAudioDelta(quint64 runGen, const QString &responseId, const QString &epochId,
                             const QByteArray &pcmBytes, const AudioFormatSpec &fmt, qint64 receivedAtUs, int seq);
    void assistantAudioCompleted(quint64 runGen, const QString &responseId);
    void assistantTranscriptDelta(quint64 runGen, const QString &responseId, const QString &accumulatedOrFinalText, bool isFinal);
    void assistantCancelled(quint64 runGen, const QString &responseId, qint64 sinkConsumedFrames);
    void responseCompleted(quint64 runGen, const QString &responseId);
    void sessionExpiringSoon(int remainingSeconds);
    void renewalRequested(quint64 runGen, const QString &oldEpochId);
    void errorOccurred(quint64 runGen, const QString &message);
    void networkBytesTransferred(qint64 sentDelta, qint64 recvDelta);

private slots:
    void onPumpTick();

private:
    void sendSessionUpdate();
    void logSanitized(const QString &dir, const QJsonObject &obj);

    BudgetController *m_budget = nullptr;
    TrackWriter *m_writer = nullptr;
    BoundedAudioQueue *m_queue = nullptr;

    SophonConfig m_config;
    quint64 m_runGeneration = 0;
    QString m_epochId;
    QString m_takeId;
    QString m_reservationId;
    QString m_activeResponseId;
    QString m_transcriptAccum;
    QMap<QString, QString> m_transcriptByResponse;
    QSet<QString> m_finalizedTranscriptResponses;
    QSet<QString> m_completedResponses;
    bool m_diagSocketOpen = false;
    bool m_diagSessionAck = false;
    bool m_diagFirstMicSent = false;
    bool m_diagFirstReply = false;
    bool m_diagFirstAudio = false;
    QString m_lastStatus = QStringLiteral("off");
    QString m_lastError;
    int m_audioSeq = 0;
    qint64 m_connectedAtMs = 0;
    bool m_expiryWarned = false;
    std::atomic<bool> m_connected{false};
    std::atomic<qint64> m_bytesSent{0};
    std::atomic<qint64> m_bytesReceived{0};
    QTimer m_pumpTimer;
    IClock *m_clock = nullptr;
    SystemClock m_defaultClock;

#if ORATO_HAS_CLOUD
    QWebSocket *m_socket = nullptr;
#endif
};

} // namespace OratoV2
