#pragma once

#include <QObject>
#include <QString>
#include <QList>
#include <QJsonObject>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include "ConversationTypes.h"
#include "BudgetController.h"
#include "TrackWriter.h"

namespace OratoV2 {

struct OpenRouterConfig {
    QString endpoint = QStringLiteral("https://openrouter.ai/api/v1/chat/completions");
    QString model = QStringLiteral("deepseek/deepseek-v4.1-flash-1214");
    bool requireZdr = true;
    bool denyDataCollection = true;
    int maxOutputTokens = 600;
};

struct TextChatRequest {
    QString messageId;
    QString takeId;
    QList<QPair<QString, QString>> contextMessages; // (role, content) — explicitly approved context only!
    QString userText;
    QStringList contextIds;
    OpenRouterConfig config;
};

struct FeedbackRequest {
    QString takeId;
    TranscriptCue cue;
    int revision = 1;
    QString neighbouringContext;
    QString targetLanguage = QStringLiteral("de");
    OpenRouterConfig config;
};

// Real OpenRouter HTTPS client for typed Ask AI streaming chat & structured feedback.
// - Checks & reserves budget BEFORE sending.
// - Enforces ZDR & data_collection: "deny" when requested; fails closed if denied.
// - Aborts active HTTP stream immediately on Stop reply / Pause all.
// - Validates returned structured feedback against exact cueId, quote & revision.
// - Reconciles usage.cost & generation ID directly with BudgetController.
class OpenRouterClient : public QObject {
    Q_OBJECT

public:
    explicit OpenRouterClient(BudgetController *budget = nullptr,
                              TrackWriter *writer = nullptr,
                              QObject *parent = nullptr);
    ~OpenRouterClient() override;

    void setBudgetController(BudgetController *b) { m_budget = b; }
    void setTrackWriter(TrackWriter *w) { m_writer = w; }

    // Build sanitized request JSON (public for unit testing)
    static QJsonObject buildChatPayload(const TextChatRequest &req, bool stream);
    static QJsonObject buildFeedbackPayload(const FeedbackRequest &req);
    static FeedbackRun parseAndValidateFeedbackResponse(const QJsonObject &responseJson,
                                                        const FeedbackRequest &req,
                                                        const QString &usageId);

    // Send streaming typed Ask AI request (authorizes ONE text request only — never opens mic!)
    bool sendStreamingChat(quint64 runGeneration,
                           const TextChatRequest &req,
                           const QString &runtimeApiKey,
                           QString *errorOut = nullptr);

    // Send structured feedback request on an explicitly selected cue & revision
    bool sendFeedbackReview(quint64 runGeneration,
                            const FeedbackRequest &req,
                            const QString &runtimeApiKey,
                            QString *errorOut = nullptr);

    void abortActive();
    bool isStreaming() const { return m_activeReply != nullptr; }
    bool isFeedbackActive() const { return m_activeFeedbackReply != nullptr; }
    bool isAnyRequestActive() const { return m_activeReply != nullptr || m_activeFeedbackReply != nullptr; }

signals:
    void chatStreamStarted(quint64 runGen, const QString &messageId, const QString &model, const QStringList &contextIds);
    void chatStreamDelta(quint64 runGen, const QString &messageId, const QString &delta);
    void chatStreamFinished(quint64 runGen, const QString &messageId, bool interrupted, const QString &error);
    void feedbackReady(quint64 runGen, const FeedbackRun &run);
    void feedbackFailed(quint64 runGen, const QString &error);
    void networkBytesTransferred(qint64 sentDelta, qint64 recvDelta);

private:
    void parseSseChunk(const QByteArray &data);
    void reconcileUsageFromJson(const QString &reservationId, const QJsonObject &obj);

    BudgetController *m_budget = nullptr;
    TrackWriter *m_writer = nullptr;
    QNetworkAccessManager *m_nam = nullptr;
    QNetworkReply *m_activeReply = nullptr;
    QNetworkReply *m_activeFeedbackReply = nullptr;

    quint64 m_activeRunGen = 0;
    QString m_activeMessageId;
    QString m_activeReservationId;
    quint64 m_activeFeedbackRunGen = 0;
    QString m_activeFeedbackReservationId;
    bool m_feedbackAbortedByUser = false;
    QByteArray m_sseBuffer;
    bool m_abortedByUser = false;
    QString m_lastGenerationId;
};

} // namespace OratoV2
