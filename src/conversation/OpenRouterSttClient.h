#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QList>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <vector>
#include "../models/SessionData.h"
#include "BudgetController.h"

namespace OratoV2 {

struct OpenRouterSttConfig {
    QString endpoint = QStringLiteral("https://openrouter.ai/api/v1/audio/transcriptions");
    QString modelsEndpoint = QStringLiteral("https://openrouter.ai/api/v1/audio/transcriptions/models");
    QString model = QStringLiteral("openai/whisper-large-v3-turbo");
    QString language; // ISO-639-1 ("de", "en", etc.); empty or "auto" = auto-detect
    QString prompt;   // optional vocabulary/context prompt
    bool requireZdr = true;
    bool denyDataCollection = true;
    bool requestVerboseJson = true;
};

struct SttModelInfo {
    QString id;
    QString name;
    bool supportsVerboseJson = false;
    bool supportsWordTimestamps = false;
};

// OpenRouter Speech-to-Text client (POST /api/v1/audio/transcriptions).
// - Splits long mono 16kHz recordings into <=45s WAV chunks to stay well under
//   the 25 MB upload cap and 60s upstream provider timeout.
// - Falls back once per chunk from verbose_json -> json when a model returns 400.
// - Checks & reserves budget via BudgetController before sending and reconciles
//   provider-reported usage.cost immediately.
// - Never logs API keys or base64 audio payloads.
class OpenRouterSttClient : public QObject {
    Q_OBJECT

public:
    static constexpr int kDefaultChunkSeconds = 45;

    explicit OpenRouterSttClient(BudgetController *budget = nullptr, QObject *parent = nullptr);
    ~OpenRouterSttClient() override;

    void setBudgetController(BudgetController *b) { m_budget = b; }

    static QStringList presetModels();
    static QString deriveModelsEndpoint(const QString &transcriptionsEndpoint);
    static QByteArray encodeWavPcm16Mono(const std::vector<float> &samples,
                                         size_t offset,
                                         size_t count,
                                         int sampleRateHz = 16000);
    static QJsonObject buildRequestPayload(const OpenRouterSttConfig &cfg,
                                           const QByteArray &wavBytes,
                                           bool useVerboseJson);
    static QList<AudioSegment> parseResponseSegments(const QJsonObject &responseJson,
                                                     qint64 chunkOffsetMs,
                                                     qint64 chunkDurationMs,
                                                     int startSegmentId);
    static QList<SttModelInfo> parseModelsResponse(const QByteArray &jsonBytes);

    bool isRunning() const { return m_running; }

    bool transcribe(const std::vector<float> &pcmSamples16k,
                    const QString &takeId,
                    int audioRevision,
                    const OpenRouterSttConfig &config,
                    const QString &runtimeApiKey,
                    QString *errorOut = nullptr);

    void fetchAvailableModels(const QString &modelsEndpoint = QString());
    void cancel();

signals:
    void transcriptionStarted();
    void progress(int percent);
    void transcriptionCompletedForTake(const QString &takeId, int audioRevision, const QList<AudioSegment> &segments);
    void transcriptionFailedForTake(const QString &takeId, int audioRevision, const QString &errorMessage);
    void modelsDiscovered(const QList<SttModelInfo> &models);
    void modelsFetchFailed(const QString &errorMessage);
    void networkBytesTransferred(qint64 sentDelta, qint64 recvDelta);

private:
    struct ChunkJob {
        size_t offsetSamples = 0;
        size_t sampleCount = 0;
        qint64 offsetMs = 0;
        qint64 durationMs = 0;
        bool triedJsonFallback = false;
    };

    void sendNextChunk();
    void finishWithError(const QString &message);
    void releaseCurrentReservation(const QString &reason);

    BudgetController *m_budget = nullptr;
    QNetworkAccessManager *m_nam = nullptr;
    QNetworkReply *m_activeReply = nullptr;
    QNetworkReply *m_modelsReply = nullptr;

    bool m_running = false;
    bool m_cancelled = false;
    std::vector<float> m_pcm16k;
    QList<ChunkJob> m_chunks;
    int m_chunkIndex = 0;
    QList<AudioSegment> m_accumSegments;
    QString m_takeId;
    int m_audioRevision = 0;
    OpenRouterSttConfig m_config;
    QString m_runtimeApiKey; // memory only
    QString m_reservationId;
    qint64 m_reportedCostTotalMicroUsd = 0;
    bool m_sawReportedCost = false;
    QString m_lastGenerationId;
};

} // namespace OratoV2
