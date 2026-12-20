#pragma once

#include <QObject>
#include <QString>
#include <QList>
#include <QDir>
#include <vector>
#include "../models/SessionData.h"

class SessionManager : public QObject {
    Q_OBJECT

public:
    explicit SessionManager(QObject *parent = nullptr);
    ~SessionManager() override = default;

    QString sessionsRootDirectory() const;
    QString sessionDirectory(const QString &sessionId) const;

    QList<SessionData> listSessions() const;
    SessionData createNewSession(const QString &title = QString(), const QString &language = "de");
    bool loadSession(const QString &sessionId, SessionData &outSession, std::vector<float> &outPcm, QStringList *warningsOut = nullptr);
    bool loadTakeAudio(const QString &sessionId, const SessionTake &take, std::vector<float> &outPcm, qint64 &outDurationMs, QString *resolvedPathOut = nullptr) const;
    bool saveSession(SessionData &session, const std::vector<float> &pcmSamples = {}, QString *errorOut = nullptr);
    bool saveSessionMetadataAndNote(SessionData &session, QString *errorOut = nullptr);
    bool deleteSession(const QString &sessionId);
    bool isLegacySingleTakeSession(const SessionData &session) const;

    QString getAudioPath(const QString &sessionId) const;
    QString getNotePath(const QString &sessionId) const;
    QString getTtsDirectory(const QString &sessionId) const;
    QString getTakesDirectory(const QString &sessionId) const;
    QString getTakeAudioPath(const QString &sessionId, const QString &audioFileName) const;
    QString getConversationDirectory(const QString &sessionId, const QString &conversationRef) const;
    QString getConversationsRoot(const QString &sessionId) const;
    QString getAppLedgerPath() const;
    bool isConversationTake(const SessionTake &take) const;
    SessionTake createConversationTake(SessionData &session, const QString &name = QString(), const QString &parentTakeId = QString(), bool *savedOk = nullptr);

signals:
    void sessionsListChanged();
    void sessionSaved(const QString &sessionId);
    void sessionLoaded(const QString &sessionId);
    void sessionDeleted(const QString &sessionId);
    void errorOccurred(const QString &message);
};
