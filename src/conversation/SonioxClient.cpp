#include "SonioxClient.h"
#include "SecurityUtils.h"
#include <QJsonDocument>
#include <QJsonArray>
#include <QNetworkRequest>
#include <QSslConfiguration>
#include <QUrl>
#include <algorithm>

#if ORATO_HAS_CLOUD
#include <QWebSocket>
#endif

namespace OratoV2 {

SonioxClient::SonioxClient(TrackWriter *writer, QObject *parent)
    : QObject(parent), m_writer(writer) {
    m_pumpTimer.setInterval(25);
    connect(&m_pumpTimer, &QTimer::timeout, this, &SonioxClient::onPumpTick);
}

SonioxClient::~SonioxClient() {
    disconnectImmediately(QStringLiteral("destructor"));
}

bool SonioxClient::isCompiledIn() {
#if ORATO_HAS_CLOUD
    return true;
#else
    return false;
#endif
}

qint64 SonioxClient::mapProviderMsToTakeUs(qint64 providerMs) const {
    return m_epochStartTakeUs + std::max<qint64>(0, providerMs) * 1000LL;
}

bool SonioxClient::connectSession(quint64 runGeneration,
                                  const QString &epochId,
                                  const SonioxConfig &config,
                                  const QString &runtimeApiKey,
                                  bool attemptReconnectFromPrevious) {
    const bool doReconnect = attemptReconnectFromPrevious &&
                             config.enableReconnect &&
                             !m_reconnectTokenInMemory.isEmpty() &&
                             !m_reconnectUrlInMemory.isEmpty();
    if (!doReconnect) {
        const bool keepExplicitOrigin = m_explicitEpochOrigin;
        const qint64 explicitOriginUs = m_epochStartTakeUs;
        disconnectImmediately(QStringLiteral("new_session"));
        m_lastSeq = 0;
        m_highestFinalizedSeq = 0;
        m_clientRequestSeq = 0;
        m_resendWindow.clear();
        m_reconnectTokenInMemory.clear();
        m_reconnectUrlInMemory.clear();
        if (keepExplicitOrigin) {
            m_epochStartTakeUs = explicitOriginUs;
            m_explicitEpochOrigin = false; // consumed for this fresh connection
        } else {
            m_epochStartTakeUs = 0;
            m_explicitEpochOrigin = false;
        }
    } else {
#if ORATO_HAS_CLOUD
        if (m_socket) {
            m_socket->disconnect(this);
            m_socket->abort();
            m_socket->deleteLater();
            m_socket = nullptr;
        }
#endif
    }

#if !ORATO_HAS_CLOUD
    Q_UNUSED(runGeneration); Q_UNUSED(epochId); Q_UNUSED(runtimeApiKey);
    emit errorOccurred(runGeneration, tr("Soniox WebSocket support is disabled in this build (missing Qt6WebSockets)."));
    return false;
#else
    if (runtimeApiKey.trimmed().isEmpty()) {
        emit errorOccurred(runGeneration, tr("No Soniox API key configured. Set SONIOX_API_KEY or configure desktop keyring."));
        return false;
    }

    QUrl url(doReconnect ? m_reconnectUrlInMemory : config.endpoint);
    const bool isLocalhost = (url.host() == "127.0.0.1" || url.host() == "localhost" || url.host() == "::1");
    if (!url.isValid() || (url.scheme() == "ws" && !isLocalhost) || (url.scheme() != "wss" && url.scheme() != "ws")) {
        emit errorOccurred(runGeneration, tr("Invalid or insecure Soniox endpoint URL."));
        return false;
    }

    m_runGeneration = runGeneration;
    m_epochId = epochId;
    m_config = config;
    m_runtimeApiKey = runtimeApiKey.trimmed();
    m_isReconnecting = doReconnect;
    if (!doReconnect) {
        m_currentCueId = newId("me");
        m_finalBuffer.clear();
        m_finalWords.clear();
        m_currentCueStartUs = -1;
        m_currentCueEndUs = -1;
        m_confSum = 0.0;
        m_confCount = 0;
        m_lastError.clear();
    }

    m_socket = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    if (url.scheme() == "wss") {
        QSslConfiguration sslCfg = QSslConfiguration::defaultConfiguration();
        sslCfg.setPeerVerifyMode(QSslSocket::VerifyPeer);
        m_socket->setSslConfiguration(sslCfg);
    }

    connect(m_socket, &QWebSocket::connected, this, [this]() {
        m_connected.store(true);
        if (m_isReconnecting) sendReconnectRequest();
        else sendStartConfig();
        m_pumpTimer.start();
        emit connected(m_runGeneration, m_epochId);
    });

    connect(m_socket, &QWebSocket::disconnected, this, [this]() {
        bool was = m_connected.exchange(false);
        m_pumpTimer.stop();
        if (was) {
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
            handleServerMessageJson(doc.object(), m_epochStartTakeUs);
        }
    });

    connect(m_socket, &QWebSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        QString errMsg = m_socket ? m_socket->errorString() : QStringLiteral("Unknown socket error");
        m_lastError = SecurityUtils::redactSecrets(errMsg);
        emit errorOccurred(m_runGeneration, m_lastError);
    });

    QNetworkRequest req(url);
    req.setRawHeader("Authorization", ("Bearer " + m_runtimeApiKey).toUtf8());
    m_socket->open(req);
    return true;
#endif
}

void SonioxClient::sendStartConfig() {
#if ORATO_HAS_CLOUD
    if (!m_socket || !m_connected.load()) return;
    QJsonArray hints;
    for (const auto &h : m_config.languageHints) hints.append(h);

    QJsonObject cfg{
        {"model", m_config.model},
        {"audio_format", "pcm_s16le"},
        {"sample_rate", m_config.sampleRateHz},
        {"num_channels", 1},
        {"language_hints", hints},
        {"enable_language_identification", m_config.enableLanguageIdentification},
        {"enable_endpoint_detection", m_config.enableEndpointDetection},
        {"enable_reconnect", m_config.enableReconnect},
        {"idle_timeout_ms", std::clamp(m_config.idleTimeoutMs, 3000, 20000)}
    };
    if (!m_config.clientReferenceId.isEmpty()) {
        cfg["client_reference_id"] = m_config.clientReferenceId.left(256);
    }
    if (!m_config.vocabulary.isEmpty()) {
        QJsonArray terms;
        for (const auto &t : m_config.vocabulary) {
            if (!t.trimmed().isEmpty()) terms.append(t.trimmed());
        }
        if (!terms.isEmpty()) cfg["context"] = QJsonObject{{"terms", terms}};
    }

    QByteArray raw = QJsonDocument(cfg).toJson(QJsonDocument::Compact);
    m_socket->sendTextMessage(QString::fromUtf8(raw));
    m_bytesSent.fetch_add(raw.size());
    emit networkBytesTransferred(raw.size(), 0);
    logSanitized(QStringLiteral("client"), cfg);
#endif
}

void SonioxClient::sendReconnectRequest() {
#if ORATO_HAS_CLOUD
    if (!m_socket || !m_connected.load()) return;
    QJsonObject req{
        {"type", "reconnect"},
        {"reconnect_token", m_reconnectTokenInMemory},
        {"last_seq", m_lastSeq}
    };
    QByteArray raw = QJsonDocument(req).toJson(QJsonDocument::Compact);
    m_socket->sendTextMessage(QString::fromUtf8(raw));
    m_bytesSent.fetch_add(raw.size());
    emit networkBytesTransferred(raw.size(), 0);
    // Log strictly redacted (token & url stripped!)
    logSanitized(QStringLiteral("client"), QJsonObject{{"type", "reconnect"}, {"last_seq", m_lastSeq}});
#endif
}

void SonioxClient::finishGracefully() {
#if ORATO_HAS_CLOUD
    if (m_socket && m_connected.load()) {
        // Drain pending queued blocks FIRST so trailing spoken words reach Soniox before EOF!
        if (m_queue) {
            SentAudioBlock block;
            while (m_queue->pop(block)) {
                if (block.runGeneration == 0 || block.runGeneration == m_runGeneration) {
                    sendBinaryAudio(block);
                }
            }
        }
        // Soniox spec: empty TEXT frame ends audio stream gracefully
        m_socket->sendTextMessage(QString());
        logSanitized(QStringLiteral("client"), QJsonObject{{"type", "end_of_audio_empty_text_frame"}});
    }
#endif
}

void SonioxClient::disconnectImmediately(const QString &reason) {
    m_pumpTimer.stop();
    const bool was = m_connected.exchange(false);
    const quint64 gen = m_runGeneration;
    const QString ep = m_epochId;
    m_runtimeApiKey.clear();
#if ORATO_HAS_CLOUD
    if (m_socket) {
        QWebSocket *old = m_socket;
        m_socket = nullptr;
        old->disconnect(this);
        old->abort();
        old->deleteLater();
    }
#endif
    if (reason != "reconnect_replaced") {
        // Explicit stop clears reconnect secret so it can NEVER auto-reconnect!
        m_reconnectTokenInMemory.clear();
        m_reconnectUrlInMemory.clear();
        m_resendWindow.clear();
    }
    if (was) {
        logSanitized(QStringLiteral("client"), QJsonObject{{"event", "disconnect"}, {"reason", reason}});
        emit disconnected(gen, ep, reason);
    }
}

bool SonioxClient::sendBinaryAudio(const SentAudioBlock &block) {
#if !ORATO_HAS_CLOUD
    Q_UNUSED(block);
    return false;
#else
    if (!m_socket || !m_connected.load()) return false;
    if (block.runGeneration != 0 && block.runGeneration != m_runGeneration) return false;
    if (m_epochStartTakeUs == 0 && !m_explicitEpochOrigin && block.startUs > 0 && m_clientRequestSeq == 0) {
        m_epochStartTakeUs = block.startUs;
    }

    qint64 reqIdx = ++m_clientRequestSeq;
    m_resendWindow.push_back({reqIdx, block.pcm16le});
    while (m_resendWindow.size() > 200) m_resendWindow.pop_front();

    m_socket->sendBinaryMessage(block.pcm16le);
    m_bytesSent.fetch_add(block.pcm16le.size());
    emit networkBytesTransferred(block.pcm16le.size(), 0);
    return true;
#endif
}

void SonioxClient::onPumpTick() {
    if (!m_connected.load() || !m_queue) return;
    SentAudioBlock block;
    int sent = 0;
    while (sent < 8 && m_queue->pop(block)) {
        if (block.runGeneration != m_runGeneration) continue;
        sendBinaryAudio(block);
        sent++;
    }
}

void SonioxClient::handleServerMessageJson(const QJsonObject &msg, qint64) {
    const QString type = msg["type"].toString();

    // Handle reconnect / reconnected control messages (secrets kept in memory ONLY!)
    if (type == "reconnect") {
        m_reconnectTokenInMemory = msg["reconnect_token"].toString();
        m_reconnectUrlInMemory = msg["reconnect_url"].toString();
        logSanitized(QStringLiteral("server"), msg); // automatically redacts token & URL!
        return;
    }
    if (type == "reconnected") {
        if (msg.contains("reconnect_token")) {
            m_reconnectTokenInMemory = msg["reconnect_token"].toString();
        }
        qint64 lastAck = msg["last_request"].toInteger(0);
        m_isReconnecting = false;
        logSanitized(QStringLiteral("server"), msg);
        // Resend ONLY client frames after server's last_request!
#if ORATO_HAS_CLOUD
        if (m_socket && m_connected.load()) {
            for (const auto &rf : m_resendWindow) {
                if (rf.requestIndex > lastAck) {
                    m_socket->sendBinaryMessage(rf.pcmBytes);
                    m_bytesSent.fetch_add(rf.pcmBytes.size());
                    emit networkBytesTransferred(rf.pcmBytes.size(), 0);
                }
            }
        }
#endif
        emit reconnected(m_runGeneration, m_epochId, lastAck);
        return;
    }

    logSanitized(QStringLiteral("server"), msg);

    qint64 msgSeq = 0;
    if (msg.contains("seq")) {
        msgSeq = msg["seq"].toInteger(0);
        // Ignore duplicate finalized sequence numbers so repeated provider seq never duplicates text (Phase 4)
        if (msgSeq > 0 && msgSeq <= m_highestFinalizedSeq) {
            return;
        }
        if (msgSeq > 0) m_lastSeq = std::max(m_lastSeq, msgSeq);
    }

    if (msg["error_code"].toInt(0) != 0 || msg.contains("error_message")) {
        m_lastError = SecurityUtils::redactSecrets(msg["error_message"].toString("Soniox error"));
        emit errorOccurred(m_runGeneration, m_lastError);
        return;
    }

    // Parse tokens: append final tokens ONCE, replace entire interim suffix in place,
    // and handle multiple <end>/<fin> endpoints inside ONE message!
    QJsonArray tokens = msg["tokens"].toArray();
    QString interimSuffix;
    bool committedFinalInMsg = false;

    auto commitCurrentUtterance = [&](const QString &trailingInterim) {
        QString committed = (m_finalBuffer + trailingInterim).trimmed();
        if (!committed.isEmpty()) {
            if (m_currentCueId.isEmpty()) m_currentCueId = newId("me");
            double avgConf = m_confCount > 0 ? (m_confSum / m_confCount) : -1.0;
            emit finalCaptionCommitted(m_runGeneration, m_currentCueId,
                                       std::max<qint64>(0, m_currentCueStartUs),
                                       std::max<qint64>(0, m_currentCueEndUs),
                                       committed, avgConf, m_lastLanguage,
                                       m_finalWords, m_epochId);
            committedFinalInMsg = true;
        }
        m_currentCueId = newId("me");
        m_finalBuffer.clear();
        m_finalWords.clear();
        m_currentCueStartUs = -1;
        m_currentCueEndUs = -1;
        m_confSum = 0.0;
        m_confCount = 0;
    };

    for (const auto &tv : tokens) {
        QJsonObject tok = tv.toObject();
        QString text = tok["text"].toString();
        if (text == "<end>" || text == "<fin>") {
            commitCurrentUtterance(interimSuffix);
            interimSuffix.clear();
            continue;
        }
        bool isFinal = tok["is_final"].toBool(false);
        qint64 startMs = tok.contains("start_ms") ? tok["start_ms"].toInteger(-1) : -1;
        qint64 endMs = tok.contains("end_ms") ? tok["end_ms"].toInteger(-1) : -1;
        double conf = tok.contains("confidence") ? tok["confidence"].toDouble(-1.0) : -1.0;
        QString lang = tok["language"].toString();
        if (!lang.isEmpty()) m_lastLanguage = lang;

        qint64 mappedStart = (startMs >= 0) ? mapProviderMsToTakeUs(startMs) : m_epochStartTakeUs;
        qint64 mappedEnd = (endMs >= 0) ? mapProviderMsToTakeUs(endMs) : mappedStart;

        if (isFinal) {
            if (m_currentCueStartUs < 0) m_currentCueStartUs = mappedStart;
            m_currentCueEndUs = std::max(m_currentCueEndUs, mappedEnd);
            m_finalBuffer.append(text);
            m_finalWords.append({text, startMs >= 0 ? mappedStart : -1, endMs >= 0 ? mappedEnd : -1, conf});
            if (conf >= 0.0) { m_confSum += conf; m_confCount++; }
        } else {
            if (m_currentCueStartUs < 0) m_currentCueStartUs = mappedStart;
            m_currentCueEndUs = std::max(m_currentCueEndUs, mappedEnd);
            interimSuffix.append(text);
        }
    }

    if (committedFinalInMsg && msgSeq > 0) {
        m_highestFinalizedSeq = std::max(m_highestFinalizedSeq, msgSeq);
    }

    if (msg["finished"].toBool(false)) {
        commitCurrentUtterance(interimSuffix);
        if (msgSeq > 0) m_highestFinalizedSeq = std::max(m_highestFinalizedSeq, msgSeq);
        emit streamFinished(m_runGeneration, m_epochId);
    } else {
        if (m_currentCueId.isEmpty()) m_currentCueId = newId("me");
        QString combined = m_finalBuffer + interimSuffix;
        if (!combined.isEmpty()) {
            emit draftCaptionUpdated(m_runGeneration, m_currentCueId,
                                     std::max<qint64>(0, m_currentCueStartUs),
                                     std::max<qint64>(0, m_currentCueEndUs),
                                     combined, m_lastLanguage, m_epochId);
        }
        if (msgSeq > 0 && interimSuffix.isEmpty() && !m_finalBuffer.isEmpty()) {
            m_highestFinalizedSeq = std::max(m_highestFinalizedSeq, msgSeq);
        }
    }
}

void SonioxClient::logSanitized(const QString &dir, const QJsonObject &obj) {
    if (!m_writer) return;
    QJsonObject entry = SecurityUtils::sanitizeJson(obj);
    entry["direction"] = dir;
    entry["epochId"] = m_epochId;
    m_writer->appendProviderLog(QStringLiteral("soniox"), m_epochId, entry);
}

} // namespace OratoV2
