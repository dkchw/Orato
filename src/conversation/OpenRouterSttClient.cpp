#include "OpenRouterSttClient.h"
#include "SecurityUtils.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkRequest>
#include <QUrl>
#include <QDebug>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace OratoV2 {

namespace {

inline bool isAllowedSttEndpoint(const QUrl &url) {
    if (!url.isValid()) return false;
    if (url.scheme() == QStringLiteral("https")) return true;
    const QString h = url.host();
    return url.scheme() == QStringLiteral("http") &&
           (h == QStringLiteral("127.0.0.1") || h == QStringLiteral("localhost") || h == QStringLiteral("::1"));
}

} // namespace

OpenRouterSttClient::OpenRouterSttClient(BudgetController *budget, QObject *parent)
    : QObject(parent)
    , m_budget(budget)
    , m_nam(new QNetworkAccessManager(this)) {}

OpenRouterSttClient::~OpenRouterSttClient() {
    cancel();
    if (m_modelsReply) {
        m_modelsReply->disconnect(this);
        m_modelsReply->abort();
        m_modelsReply->deleteLater();
        m_modelsReply = nullptr;
    }
}

QStringList OpenRouterSttClient::presetModels() {
    return {
        QStringLiteral("openai/whisper-large-v3-turbo"),
        QStringLiteral("qwen/qwen3-asr-1.7b"),
        QStringLiteral("openai/whisper-large-v3"),
        QStringLiteral("openai/whisper-1"),
    };
}

QString OpenRouterSttClient::deriveModelsEndpoint(const QString &transcriptionsEndpoint) {
    QString trimmed = transcriptionsEndpoint.trimmed();
    while (trimmed.endsWith(QLatin1Char('/'))) trimmed.chop(1);
    if (trimmed.isEmpty()) {
        return QStringLiteral("https://openrouter.ai/api/v1/audio/transcriptions/models");
    }
    if (trimmed.endsWith(QStringLiteral("/models"))) return trimmed;
    return trimmed + QStringLiteral("/models");
}

QByteArray OpenRouterSttClient::encodeWavPcm16Mono(const std::vector<float> &samples,
                                                   size_t offset,
                                                   size_t count,
                                                   int sampleRateHz) {
    if (offset >= samples.size() || count == 0 || sampleRateHz <= 0) return {};
    const size_t n = std::min(count, samples.size() - offset);
    const uint32_t dataBytes = static_cast<uint32_t>(n * sizeof(int16_t));
    const uint32_t riffSize = 36u + dataBytes;
    const uint32_t sr = static_cast<uint32_t>(sampleRateHz);
    const uint32_t byteRate = sr * 2u;
    const uint16_t audioFmt = 1u;
    const uint16_t channels = 1u;
    const uint16_t blockAlign = 2u;
    const uint16_t bitsPerSample = 16u;
    const uint32_t fmtSize = 16u;

    QByteArray out;
    out.resize(static_cast<int>(44 + dataBytes));
    char *p = out.data();
    std::memcpy(p + 0, "RIFF", 4);
    std::memcpy(p + 4, &riffSize, 4);
    std::memcpy(p + 8, "WAVE", 4);
    std::memcpy(p + 12, "fmt ", 4);
    std::memcpy(p + 16, &fmtSize, 4);
    std::memcpy(p + 20, &audioFmt, 2);
    std::memcpy(p + 22, &channels, 2);
    std::memcpy(p + 24, &sr, 4);
    std::memcpy(p + 28, &byteRate, 4);
    std::memcpy(p + 32, &blockAlign, 2);
    std::memcpy(p + 34, &bitsPerSample, 2);
    std::memcpy(p + 36, "data", 4);
    std::memcpy(p + 40, &dataBytes, 4);

    int16_t *pcm = reinterpret_cast<int16_t*>(p + 44);
    for (size_t i = 0; i < n; ++i) {
        const float v = std::clamp(samples[offset + i], -1.0f, 1.0f);
        pcm[i] = static_cast<int16_t>(std::lrint(v * 32767.0f));
    }
    return out;
}

QJsonObject OpenRouterSttClient::buildRequestPayload(const OpenRouterSttConfig &cfg,
                                                     const QByteArray &wavBytes,
                                                     bool useVerboseJson) {
    QJsonObject body{
        {QStringLiteral("model"), cfg.model.trimmed()},
        {QStringLiteral("input_audio"), QJsonObject{
            {QStringLiteral("data"), QString::fromLatin1(wavBytes.toBase64())},
            {QStringLiteral("format"), QStringLiteral("wav")}
        }},
        {QStringLiteral("response_format"), useVerboseJson ? QStringLiteral("verbose_json") : QStringLiteral("json")}
    };
    if (useVerboseJson) {
        body.insert(QStringLiteral("timestamp_granularities"), QJsonArray{QStringLiteral("segment")});
    }
    const QString lang = cfg.language.trimmed().toLower();
    if (!lang.isEmpty() && lang != QStringLiteral("auto")) {
        body.insert(QStringLiteral("language"), lang);
    }
    if (!cfg.prompt.trimmed().isEmpty()) {
        body.insert(QStringLiteral("prompt"), cfg.prompt.trimmed());
    }
    QJsonObject provider{
        {QStringLiteral("zdr"), cfg.requireZdr},
        {QStringLiteral("data_collection"), cfg.denyDataCollection ? QStringLiteral("deny") : QStringLiteral("allow")},
        {QStringLiteral("allow_fallbacks"), false}
    };
    body.insert(QStringLiteral("provider"), provider);
    return body;
}

QList<AudioSegment> OpenRouterSttClient::parseResponseSegments(const QJsonObject &responseJson,
                                                               qint64 chunkOffsetMs,
                                                               qint64 chunkDurationMs,
                                                               int startSegmentId) {
    QList<AudioSegment> out;
    int nextId = startSegmentId;
    const QJsonArray segs = responseJson.value(QStringLiteral("segments")).toArray();
    for (const auto &v : segs) {
        const QJsonObject s = v.toObject();
        const QString text = s.value(QStringLiteral("text")).toString().trimmed();
        if (text.isEmpty()) continue;
        AudioSegment seg;
        seg.id = nextId++;
        seg.startMs = chunkOffsetMs + std::max<qint64>(0, static_cast<qint64>(std::llround(s.value(QStringLiteral("start")).toDouble(0.0) * 1000.0)));
        qint64 endMs = chunkOffsetMs + std::max<qint64>(0, static_cast<qint64>(std::llround(s.value(QStringLiteral("end")).toDouble(0.0) * 1000.0)));
        if (endMs <= seg.startMs) endMs = seg.startMs + std::max<qint64>(500, chunkDurationMs);
        seg.endMs = endMs;
        if (s.contains(QStringLiteral("speaker"))) {
            seg.text = QStringLiteral("[S%1] %2").arg(s.value(QStringLiteral("speaker")).toInt()).arg(text);
        } else {
            seg.text = text;
        }
        out.append(seg);
    }
    if (out.isEmpty()) {
        const QString fullText = responseJson.value(QStringLiteral("text")).toString().trimmed();
        if (!fullText.isEmpty()) {
            AudioSegment seg;
            seg.id = nextId++;
            seg.startMs = chunkOffsetMs;
            seg.endMs = chunkOffsetMs + std::max<qint64>(100, chunkDurationMs);
            seg.text = fullText;
            out.append(seg);
        }
    }
    return out;
}

QList<SttModelInfo> OpenRouterSttClient::parseModelsResponse(const QByteArray &jsonBytes) {
    QList<SttModelInfo> out;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &err);
    if (err.error != QJsonParseError::NoError) return out;

    QJsonArray arr;
    if (doc.isArray()) {
        arr = doc.array();
    } else if (doc.isObject()) {
        arr = doc.object().value(QStringLiteral("data")).toArray();
        if (arr.isEmpty()) arr = doc.object().value(QStringLiteral("models")).toArray();
    }

    for (const auto &v : arr) {
        const QJsonObject o = v.toObject();
        const QString id = o.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty()) continue;
        SttModelInfo info;
        info.id = id;
        info.name = o.value(QStringLiteral("name")).toString(id);
        for (const auto &om : o.value(QStringLiteral("output_modalities")).toArray()) {
            const QJsonObject mo = om.toObject();
            if (mo.value(QStringLiteral("type")).toString() != QStringLiteral("transcription")) continue;
            const QJsonObject sp = mo.value(QStringLiteral("supported_parameters")).toObject();
            const QJsonArray fmts = sp.value(QStringLiteral("response_format")).toObject().value(QStringLiteral("values")).toArray();
            for (const auto &fv : fmts) {
                if (fv.toString() == QStringLiteral("verbose_json")) info.supportsVerboseJson = true;
            }
            const QJsonArray grans = sp.value(QStringLiteral("timestamp_granularities")).toObject().value(QStringLiteral("items")).toObject().value(QStringLiteral("values")).toArray();
            for (const auto &gv : grans) {
                if (gv.toString() == QStringLiteral("word")) info.supportsWordTimestamps = true;
            }
        }
        out.append(info);
    }
    return out;
}

bool OpenRouterSttClient::transcribe(const std::vector<float> &pcmSamples16k,
                                     const QString &takeId,
                                     int audioRevision,
                                     const OpenRouterSttConfig &config,
                                     const QString &runtimeApiKey,
                                     QString *errorOut) {
    if (m_running) {
        const QString msg = tr("An OpenRouter transcription request is already running.");
        if (errorOut) *errorOut = msg;
        return false;
    }
    if (pcmSamples16k.empty()) {
        const QString msg = tr("No audio available to transcribe.");
        if (errorOut) *errorOut = msg;
        return false;
    }
    if (runtimeApiKey.trimmed().isEmpty()) {
        const QString msg = tr("No OpenRouter API key configured. Enter it in Settings → Cloud & Privacy or set OPENROUTER_API_KEY.");
        if (errorOut) *errorOut = msg;
        return false;
    }
    if (config.model.trimmed().isEmpty()) {
        const QString msg = tr("Select or enter an OpenRouter STT model slug (e.g. openai/whisper-large-v3-turbo).");
        if (errorOut) *errorOut = msg;
        return false;
    }
    const QUrl url(config.endpoint.trimmed());
    if (!isAllowedSttEndpoint(url)) {
        const QString msg = tr("Invalid or insecure OpenRouter STT endpoint URL (HTTPS required).");
        if (errorOut) *errorOut = msg;
        return false;
    }

    const qint64 durationSec = std::max<qint64>(1, static_cast<qint64>((pcmSamples16k.size() + 15999) / 16000));
    m_reservationId.clear();
    if (m_budget) {
        const ReservationResult res = m_budget->reserveSttRequest(takeId, config.model.trimmed(), durationSec);
        if (!res.allowed) {
            if (errorOut) *errorOut = res.denyReason;
            return false;
        }
        m_reservationId = res.reservationId;
    }

    m_pcm16k = pcmSamples16k;
    m_takeId = takeId;
    m_audioRevision = audioRevision;
    m_config = config;
    m_runtimeApiKey = runtimeApiKey.trimmed();
    m_chunks.clear();
    m_accumSegments.clear();
    m_chunkIndex = 0;
    m_cancelled = false;
    m_reportedCostTotalMicroUsd = 0;
    m_sawReportedCost = false;
    m_lastGenerationId.clear();

    const size_t chunkSamples = static_cast<size_t>(kDefaultChunkSeconds) * 16000u;
    for (size_t off = 0; off < m_pcm16k.size(); off += chunkSamples) {
        const size_t cnt = std::min(chunkSamples, m_pcm16k.size() - off);
        ChunkJob job;
        job.offsetSamples = off;
        job.sampleCount = cnt;
        job.offsetMs = static_cast<qint64>((off * 1000ULL) / 16000ULL);
        job.durationMs = static_cast<qint64>((cnt * 1000ULL) / 16000ULL);
        m_chunks.append(job);
    }

    m_running = true;
    emit transcriptionStarted();
    emit progress(5);
    qInfo() << "[OpenRouterSTT] started model=" << m_config.model << "chunks=" << m_chunks.size() << "durSec=" << durationSec;
    sendNextChunk();
    return true;
}

void OpenRouterSttClient::sendNextChunk() {
    if (m_cancelled || !m_running) return;
    if (m_chunkIndex >= m_chunks.size()) {
        if (m_budget && !m_reservationId.isEmpty()) {
            if (m_sawReportedCost) {
                m_budget->reconcileReportedCharge(m_reservationId, m_reportedCostTotalMicroUsd,
                                                  m_lastGenerationId, -1, -1, -1, QStringLiteral("provider_reported"));
            } else {
                m_budget->markPending(m_reservationId, 0, static_cast<double>(m_pcm16k.size()) / 16000.0);
            }
            m_reservationId.clear();
        }
        const QString tid = m_takeId;
        const int rev = m_audioRevision;
        const QList<AudioSegment> finalSegs = m_accumSegments;
        m_running = false;
        m_runtimeApiKey.clear();
        m_pcm16k.clear();
        emit progress(100);
        emit transcriptionCompletedForTake(tid, rev, finalSegs);
        return;
    }

    ChunkJob &job = m_chunks[m_chunkIndex];
    const QByteArray wav = encodeWavPcm16Mono(m_pcm16k, job.offsetSamples, job.sampleCount, 16000);
    const bool useVerbose = m_config.requestVerboseJson && !job.triedJsonFallback;
    const QJsonObject payload = buildRequestPayload(m_config, wav, useVerbose);
    const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);

    QNetworkRequest req(QUrl(m_config.endpoint.trimmed()));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req.setRawHeader("Authorization", ("Bearer " + m_runtimeApiKey).toUtf8());
    req.setTransferTimeout(65000);

    emit networkBytesTransferred(body.size(), 0);
    QNetworkReply *reply = m_nam->post(req, body);
    m_activeReply = reply;

    connect(reply, &QNetworkReply::finished, this, [this, reply, useVerbose]() {
        if (m_activeReply == reply) m_activeReply = nullptr;
        const QByteArray raw = reply->readAll();
        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString genId = QString::fromUtf8(reply->rawHeader("X-Generation-Id"));
        if (!genId.isEmpty()) m_lastGenerationId = genId;
        const QString netErr = reply->errorString();
        const bool hadNetErr = (reply->error() != QNetworkReply::NoError);
        reply->deleteLater();
        emit networkBytesTransferred(0, raw.size());

        if (m_cancelled || !m_running) return;

        // Some STT models/providers reject verbose_json with HTTP 400 -> retry once with plain json
        if (statusCode == 400 && useVerbose && m_chunkIndex < m_chunks.size() && !m_chunks[m_chunkIndex].triedJsonFallback) {
            m_chunks[m_chunkIndex].triedJsonFallback = true;
            qInfo() << "[OpenRouterSTT] model rejected verbose_json (400); retrying chunk with json";
            sendNextChunk();
            return;
        }

        if (hadNetErr || statusCode < 200 || statusCode >= 300) {
            QString detail;
            QJsonDocument ed = QJsonDocument::fromJson(raw);
            if (ed.isObject()) {
                detail = ed.object().value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
                if (detail.isEmpty()) detail = ed.object().value(QStringLiteral("message")).toString();
            }
            if (detail.isEmpty()) detail = netErr;
            detail = SecurityUtils::redactSecrets(detail);
            finishWithError(tr("OpenRouter STT failed (HTTP %1): %2").arg(statusCode).arg(detail));
            return;
        }

        QJsonParseError perr;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
            finishWithError(tr("OpenRouter STT returned invalid JSON."));
            return;
        }

        const QJsonObject obj = doc.object();
        const QJsonObject usage = obj.value(QStringLiteral("usage")).toObject();
        if (usage.contains(QStringLiteral("cost"))) {
            m_sawReportedCost = true;
            m_reportedCostTotalMicroUsd += std::max<qint64>(0, static_cast<qint64>(std::llround(usage.value(QStringLiteral("cost")).toDouble(0.0) * 1'000'000.0)));
        }

        const ChunkJob &cur = m_chunks[m_chunkIndex];
        const QList<AudioSegment> chunkSegs = parseResponseSegments(obj, cur.offsetMs, cur.durationMs, m_accumSegments.size() + 1);
        m_accumSegments.append(chunkSegs);

        ++m_chunkIndex;
        const int pct = 5 + (90 * m_chunkIndex) / std::max(1, static_cast<int>(m_chunks.size()));
        emit progress(pct);
        sendNextChunk();
    });
}

void OpenRouterSttClient::finishWithError(const QString &message) {
    if (m_budget && !m_reservationId.isEmpty()) {
        if (m_chunkIndex == 0) {
            m_budget->releaseReservation(m_reservationId, QStringLiteral("stt_failed_before_success"));
        } else if (m_sawReportedCost) {
            m_budget->reconcileReportedCharge(m_reservationId, m_reportedCostTotalMicroUsd,
                                              m_lastGenerationId, -1, -1, -1, QStringLiteral("provider_reported"));
        } else {
            m_budget->markPending(m_reservationId, 0, 0.0);
        }
        m_reservationId.clear();
    }
    const QString tid = m_takeId;
    const int rev = m_audioRevision;
    m_running = false;
    m_runtimeApiKey.clear();
    m_pcm16k.clear();
    qWarning() << "[OpenRouterSTT] failed:" << message;
    emit transcriptionFailedForTake(tid, rev, message);
}

void OpenRouterSttClient::releaseCurrentReservation(const QString &reason) {
    if (m_budget && !m_reservationId.isEmpty()) {
        if (m_sawReportedCost) {
            m_budget->reconcileReportedCharge(m_reservationId, m_reportedCostTotalMicroUsd,
                                              m_lastGenerationId, -1, -1, -1, QStringLiteral("provider_reported"));
        } else {
            m_budget->releaseReservation(m_reservationId, reason);
        }
        m_reservationId.clear();
    }
}

void OpenRouterSttClient::cancel() {
    m_cancelled = true;
    const bool wasRunning = m_running;
    m_running = false;
    m_runtimeApiKey.clear();
    if (m_activeReply) {
        QNetworkReply *old = m_activeReply;
        m_activeReply = nullptr;
        old->disconnect(this);
        old->abort();
        old->deleteLater();
    }
    if (wasRunning) {
        releaseCurrentReservation(QStringLiteral("user_cancelled"));
        m_pcm16k.clear();
    }
}

void OpenRouterSttClient::fetchAvailableModels(const QString &modelsEndpoint) {
    const QUrl url(modelsEndpoint.trimmed().isEmpty()
        ? QStringLiteral("https://openrouter.ai/api/v1/audio/transcriptions/models")
        : modelsEndpoint.trimmed());
    if (!isAllowedSttEndpoint(url)) {
        emit modelsFetchFailed(tr("Invalid or insecure OpenRouter STT models URL."));
        return;
    }
    if (m_modelsReply) {
        m_modelsReply->disconnect(this);
        m_modelsReply->abort();
        m_modelsReply->deleteLater();
        m_modelsReply = nullptr;
    }
    QNetworkRequest req(url);
    req.setTransferTimeout(15000);
    QNetworkReply *reply = m_nam->get(req);
    m_modelsReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (m_modelsReply == reply) m_modelsReply = nullptr;
        const QByteArray raw = reply->readAll();
        const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = (reply->error() == QNetworkReply::NoError && code >= 200 && code < 300);
        const QString err = SecurityUtils::redactSecrets(reply->errorString());
        reply->deleteLater();
        if (!ok) {
            emit modelsFetchFailed(tr("Could not fetch OpenRouter STT models (HTTP %1): %2").arg(code).arg(err));
            return;
        }
        emit modelsDiscovered(parseModelsResponse(raw));
    });
}

} // namespace OratoV2
