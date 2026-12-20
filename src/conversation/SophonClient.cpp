#include "SophonClient.h"
#include "SecurityUtils.h"
#include <QJsonDocument>
#include <QNetworkRequest>
#include <QUrl>
#include <QSslConfiguration>
#include <QDateTime>
#include <algorithm>

#if ORATO_HAS_CLOUD
#include <QWebSocket>
#endif

namespace OratoV2 {

SophonClient::SophonClient(BudgetController *budget, TrackWriter *writer, QObject *parent)
    : QObject(parent)
    , m_budget(budget)
    , m_writer(writer)
    , m_clock(&m_defaultClock) {
    m_pumpTimer.setInterval(25);
    connect(&m_pumpTimer, &QTimer::timeout, this, &SophonClient::onPumpTick);
}

SophonClient::~SophonClient() {
    disconnectImmediately(QStringLiteral("destructor"));
}

bool SophonClient::isCompiledIn() {
#if ORATO_HAS_CLOUD
    return true;
#else
    return false;
#endif
}

int SophonClient::remainingSessionSeconds() const {
    if (!m_connected.load() || m_connectedAtMs <= 0) return m_config.maxSessionSeconds;
    qint64 elapsedSec = (QDateTime::currentMSecsSinceEpoch() - m_connectedAtMs) / 1000;
    return std::max(0, static_cast<int>(m_config.maxSessionSeconds - elapsedSec));
}

bool SophonClient::connectSession(quint64 runGeneration,
                                  const QString &epochId,
                                  const QString &takeId,
                                  const SophonConfig &config,
                                  const QString &runtimeApiKey,
                                  const QString &reservationId) {
    disconnectImmediately(QStringLiteral("reconnect_replaced"));

#if !ORATO_HAS_CLOUD
    Q_UNUSED(runGeneration); Q_UNUSED(epochId); Q_UNUSED(takeId);
    Q_UNUSED(config); Q_UNUSED(runtimeApiKey); Q_UNUSED(reservationId);
    emit errorOccurred(runGeneration, tr("Sophon WebSocket support is disabled in this build (missing Qt6WebSockets)."));
    return false;
#else
    if (runtimeApiKey.trimmed().isEmpty()) {
        emit errorOccurred(runGeneration, tr("No Sophon API key configured. Set SOPHON_API_KEY or configure desktop keyring."));
        return false;
    }

    QUrl url(config.endpoint);
    if (!url.isValid() || (url.scheme() != "wss" && url.scheme() != "ws")) {
        emit errorOccurred(runGeneration, tr("Invalid Sophon endpoint URL."));
        return false;
    }
    // Enforce verified TLS for wss:// (ws:// allowed only for localhost/127.0.0.1 tests)
    const bool isLocalhost = (url.host() == "127.0.0.1" || url.host() == "localhost" || url.host() == "::1");
    if (url.scheme() == "ws" && !isLocalhost) {
        emit errorOccurred(runGeneration, tr("Refusing insecure ws:// connection to non-local host."));
        return false;
    }

    m_runGeneration = runGeneration;
    m_epochId = epochId;
    m_takeId = takeId;
    m_config = config;
    m_reservationId = reservationId;
    m_activeResponseId.clear();
    m_transcriptAccum.clear();
    m_audioSeq = 0;
    m_expiryWarned = false;

    m_socket = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    if (url.scheme() == "wss") {
        QSslConfiguration sslCfg = QSslConfiguration::defaultConfiguration();
        sslCfg.setPeerVerifyMode(QSslSocket::VerifyPeer);
        m_socket->setSslConfiguration(sslCfg);
    }

    connect(m_socket, &QWebSocket::connected, this, [this]() {
        m_connected.store(true);
        m_connectedAtMs = QDateTime::currentMSecsSinceEpoch();
        sendSessionUpdate();
        m_pumpTimer.start();
        emit connected(m_runGeneration, m_epochId);
    });

    connect(m_socket, &QWebSocket::disconnected, this, [this]() {
        bool wasConnected = m_connected.exchange(false);
        m_pumpTimer.stop();
        if (wasConnected) {
            emit disconnected(m_runGeneration, m_epochId, QStringLiteral("socket_closed"));
        }
    });

    connect(m_socket, &QWebSocket::textMessageReceived, this, [this](const QString &msg) {
        qint64 bytes = msg.toUtf8().size();
        m_bytesReceived.fetch_add(bytes);
        emit networkBytesTransferred(0, bytes);
        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(msg.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            handleServerEventJson(doc.object(), m_clock->monotonicUs());
        }
    });

    connect(m_socket, &QWebSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        QString errMsg = m_socket ? m_socket->errorString() : QStringLiteral("Unknown socket error");
        emit errorOccurred(m_runGeneration, SecurityUtils::redactSecrets(errMsg));
    });

    QNetworkRequest req(url);
    req.setRawHeader("Authorization", ("Bearer " + runtimeApiKey.trimmed()).toUtf8());
    m_socket->open(req);
    return true;
#endif
}

void SophonClient::disconnectImmediately(const QString &reason) {
    m_pumpTimer.stop();
    const bool was = m_connected.exchange(false);
    const quint64 gen = m_runGeneration;
    const QString ep = m_epochId;
    m_activeResponseId.clear();
#if ORATO_HAS_CLOUD
    if (m_socket) {
        QWebSocket *old = m_socket;
        m_socket = nullptr;
        old->disconnect(this);
        old->abort();
        old->deleteLater();
    }
#endif
    if (was) {
        logSanitized(QStringLiteral("client"), QJsonObject{{"event", "disconnect"}, {"reason", reason}});
        emit disconnected(gen, ep, reason);
    }
}

void SophonClient::sendSessionUpdate() {
#if ORATO_HAS_CLOUD
    if (!m_socket || !m_connected.load()) return;
    QString instr = m_config.instructions;
    if (!m_config.continuitySummary.trimmed().isEmpty()) {
        instr += QStringLiteral("\n\nContinuity context:\n") + m_config.continuitySummary.trimmed();
    }
    QJsonObject session{
        {"instructions", instr},
        {"voice", m_config.voice},
        {"input_audio_format", "pcm16"},
        {"output_audio_format", "pcm16"},
        {"turn_detection", QJsonObject{{"type", "server_vad"}, {"interrupt_response", false}}}
    };
    QJsonObject payload{{"type", "session.update"}, {"session", session}};
    QByteArray raw = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_socket->sendTextMessage(QString::fromUtf8(raw));
    m_bytesSent.fetch_add(raw.size());
    emit networkBytesTransferred(raw.size(), 0);
    logSanitized(QStringLiteral("client"), payload);
#endif
}

void SophonClient::cancelActiveResponse(const QString &responseId) {
#if ORATO_HAS_CLOUD
    if (!m_socket || !m_connected.load()) return;
    QString rid = responseId.isEmpty() ? m_activeResponseId : responseId;
    QJsonObject payload{{"type", "response.cancel"}};
    if (!rid.isEmpty()) payload["response_id"] = rid;
    QByteArray raw = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_socket->sendTextMessage(QString::fromUtf8(raw));
    m_bytesSent.fetch_add(raw.size());
    emit networkBytesTransferred(raw.size(), 0);
    logSanitized(QStringLiteral("client"), payload);
#else
    Q_UNUSED(responseId);
#endif
    m_activeResponseId.clear();
}

bool SophonClient::sendAudioAppend(const SentAudioBlock &block) {
#if !ORATO_HAS_CLOUD
    Q_UNUSED(block);
    return false;
#else
    if (!m_socket || !m_connected.load()) return false;
    if (block.runGeneration != 0 && block.runGeneration != m_runGeneration) return false;

    QByteArray b64 = block.pcm16le.toBase64();
    QJsonObject payload{
        {"type", "input_audio_buffer.append"},
        {"audio", QString::fromLatin1(b64)}
    };
    QByteArray raw = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    m_socket->sendTextMessage(QString::fromUtf8(raw));
    m_bytesSent.fetch_add(raw.size());
    emit networkBytesTransferred(raw.size(), 0);
    // Log metadata only — NEVER copy Base64 audio into JSONL logs!
    logSanitized(QStringLiteral("client"), QJsonObject{
        {"type", "input_audio_buffer.append"},
        {"seq", block.seq},
        {"sentStartFrame", block.sentStartFrame},
        {"sentFrameCount", block.sentFrameCount},
        {"isSilenceForMute", block.isSilenceForMute}
    });
    return true;
#endif
}

void SophonClient::onPumpTick() {
    if (!m_connected.load()) return;

    // Drain queued 100ms audio blocks independently of Soniox/OpenRouter
    if (m_queue) {
        SentAudioBlock block;
        int sent = 0;
        while (sent < 8 && m_queue->pop(block)) {
            if (block.runGeneration != m_runGeneration) continue; // fenced stale block!
            sendAudioAppend(block);
            sent++;
        }
    }

    int rem = remainingSessionSeconds();
    if (!m_expiryWarned && rem <= 120) {
        m_expiryWarned = true;
        emit sessionExpiringSoon(rem);
    }
    if (rem <= 0) {
        if (m_config.allowAutoRenewal && m_activeResponseId.isEmpty()) {
            emit renewalRequested(m_runGeneration, m_epochId);
        } else {
            disconnectImmediately(QStringLiteral("session_time_limit_reached"));
        }
    }
}

void SophonClient::handleServerEventJson(const QJsonObject &msg, qint64 nowUs) {
    const QString type = msg["type"].toString();
    logSanitized(QStringLiteral("server"), msg);

    if (type == "response.created") {
        QJsonObject respObj = msg["response"].toObject();
        QString rid = respObj["id"].toString(msg["response_id"].toString(newId("resp")));
        m_activeResponseId = rid;
        m_transcriptAccum.clear();
        m_audioSeq = 0;
        emit responseCreated(m_runGeneration, rid);
    } else if (type == "response.output_audio.delta" || type == "response.audio.delta") {
        QString rid = msg["response_id"].toString(m_activeResponseId);
        if (rid.isEmpty()) rid = newId("resp");
        QByteArray b64 = msg["delta"].toString(msg["audio"].toString()).toLatin1();
        QByteArray pcm = QByteArray::fromBase64(b64);
        int sr = msg["sample_rate_hz"].toInt(m_config.outputSampleRateHz);
        if (!pcm.isEmpty()) {
            AudioFormatSpec fmt{sr, 1, QStringLiteral("pcm_s16le"), 2};
            emit assistantAudioDelta(m_runGeneration, rid, m_epochId, pcm, fmt, nowUs, ++m_audioSeq);
        }
    } else if (type == "response.output_audio_transcript.delta" || type == "response.audio_transcript.delta") {
        QString rid = msg["response_id"].toString(m_activeResponseId);
        QString delta = msg["delta"].toString();
        m_transcriptAccum.append(delta);
        emit assistantTranscriptDelta(m_runGeneration, rid, delta, false);
    } else if (type == "response.output_audio_transcript.done" || type == "response.audio_transcript.done") {
        QString rid = msg["response_id"].toString(m_activeResponseId);
        QString text = msg["transcript"].toString(m_transcriptAccum);
        emit assistantTranscriptDelta(m_runGeneration, rid, text, true);
    } else if (type == "audio.cancelled") {
        QString rid = msg["response_id"].toString(m_activeResponseId);
        qint64 consumed = msg["sink_frames_consumed_at_native_rate"].toInteger(0);
        if (rid == m_activeResponseId) m_activeResponseId.clear();
        emit assistantCancelled(m_runGeneration, rid, consumed);
    } else if (type == "response.done") {
        QString rid = msg["response"].toObject()["id"].toString(msg["response_id"].toString(m_activeResponseId));
        if (rid == m_activeResponseId) m_activeResponseId.clear();
        emit responseCompleted(m_runGeneration, rid);
    } else if (type == "error") {
        QString errMsg = msg["error"].toObject()["message"].toString(msg["message"].toString("Sophon error"));
        emit errorOccurred(m_runGeneration, SecurityUtils::redactSecrets(errMsg));
    }
}

void SophonClient::logSanitized(const QString &dir, const QJsonObject &obj) {
    if (!m_writer) return;
    QJsonObject entry = SecurityUtils::sanitizeJson(obj);
    entry["direction"] = dir;
    entry["epochId"] = m_epochId;
    m_writer->appendProviderLog(QStringLiteral("sophon"), m_epochId, entry);
}

} // namespace OratoV2
