#include "SessionManager.h"
#include "../audio/AudioUtils.h"
#include "../conversation/SecurityUtils.h"
#include "../conversation/TrackWriter.h"
#include "../conversation/TimelineIndex.h"
#include <QStandardPaths>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>
#include <QDebug>

SessionManager::SessionManager(QObject *parent)
    : QObject(parent) {
    QDir().mkpath(sessionsRootDirectory());
}

QString SessionManager::sessionsRootDirectory() const {
    QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (dataDir.isEmpty() || !QDir(dataDir).exists()) {
        // Fallback to standard XDG data directory
        QString oratoDir = QDir::homePath() + "/.local/share/orato";
        QString recorderDir = QDir::homePath() + "/.local/share/recorder";
        if (QDir(oratoDir).exists()) {
            dataDir = oratoDir;
        } else if (QDir(recorderDir).exists()) {
            dataDir = recorderDir;
        } else {
            dataDir = oratoDir;
        }
    }
    return dataDir + "/sessions";
}

QString SessionManager::sessionDirectory(const QString &sessionId) const {
    return sessionsRootDirectory() + "/" + sessionId;
}

QString SessionManager::getAudioPath(const QString &sessionId) const {
    return sessionDirectory(sessionId) + "/audio.wav";
}

QString SessionManager::getNotePath(const QString &sessionId) const {
    return sessionDirectory(sessionId) + "/note.md";
}

QString SessionManager::getTtsDirectory(const QString &sessionId) const {
    return sessionDirectory(sessionId) + "/tts";
}

QString SessionManager::getTakesDirectory(const QString &sessionId) const {
    return sessionDirectory(sessionId) + "/takes";
}

QString SessionManager::getConversationsRoot(const QString &sessionId) const {
    return sessionDirectory(sessionId) + "/conversations";
}

QString SessionManager::getConversationDirectory(const QString &sessionId, const QString &conversationRef) const {
    QString base = sessionDirectory(sessionId);
    if (conversationRef.isEmpty() || !OratoV2::SecurityUtils::isSafeRelativePath(base, conversationRef)) {
        return {};
    }
    return base + "/" + conversationRef;
}

QString SessionManager::getAppLedgerPath() const {
    QDir sessionsDir(sessionsRootDirectory());
    sessionsDir.cdUp();
    return sessionsDir.absolutePath() + "/budget_ledger.json";
}

bool SessionManager::isConversationTake(const SessionTake &take) const {
    return take.isConversation || !take.conversationRef.isEmpty();
}

SessionTake SessionManager::createConversationTake(SessionData &session, const QString &name, const QString &parentTakeId) {
    QDateTime now = QDateTime::currentDateTimeUtc();
    if (session.threadId.isEmpty()) {
        session.threadId = OratoV2::newId("thread");
        session.threadJournalPath = QStringLiteral("thread/messages.jsonl");
    }
    QString takeUuid = OratoV2::newId("take");
    QString relRef = QStringLiteral("conversations/") + takeUuid;
    QString takeDir = sessionDirectory(session.id) + "/" + relRef;
    OratoV2::SecurityUtils::ensurePrivateDir(takeDir);
    OratoV2::SecurityUtils::ensurePrivateDir(sessionDirectory(session.id) + "/thread");

    SessionTake t;
    t.id = takeUuid;
    t.takeUuid = takeUuid;
    t.parentTakeId = parentTakeId;
    t.name = name.isEmpty() ? QString("Conversation Take %1").arg(session.takes.size() + 1) : name;
    t.createdAt = now.toLocalTime();
    t.durationMs = 0;
    t.isConversation = true;
    t.conversationRef = relRef;
    t.threadId = session.threadId;

    OratoV2::TakeManifest mf;
    mf.schema = OratoV2::kManifestSchemaVersion;
    mf.sessionId = session.id;
    mf.takeId = takeUuid;
    mf.threadId = session.threadId;
    mf.parentTakeId = parentTakeId;
    mf.title = t.name;
    mf.startUtc = now.toString(Qt::ISODateWithMs);
    mf.updatedUtc = mf.startUtc;
    mf.status = QStringLiteral("paused");

    OratoV2::SecurityUtils::writeFileAtomic(
        takeDir + "/manifest.json",
        QJsonDocument(mf.toJson()).toJson(QJsonDocument::Indented),
        true);

    session.takes.append(t);
    session.currentTakeIndex = session.takes.size() - 1;
    saveSession(session);
    return t;
}

QString SessionManager::getTakeAudioPath(const QString &sessionId, const QString &audioFileName) const {
    if (audioFileName.isEmpty()) {
        return getAudioPath(sessionId);
    }
    if (audioFileName.startsWith("/")) {
        return audioFileName;
    }
    QString takesPath = getTakesDirectory(sessionId) + "/" + audioFileName;
    if (QFile::exists(takesPath)) {
        return takesPath;
    }
    QString rootPath = sessionDirectory(sessionId) + "/" + audioFileName;
    if (QFile::exists(rootPath)) {
        return rootPath;
    }
    return takesPath;
}

QList<SessionData> SessionManager::listSessions() const {
    QList<SessionData> list;
    QDir rootDir(sessionsRootDirectory());
    QStringList subDirs = rootDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);

    for (const auto &dirName : subDirs) {
        QString jsonPath = rootDir.absoluteFilePath(dirName + "/session.json");
        if (QFile::exists(jsonPath)) {
            QFile file(jsonPath);
            if (file.open(QIODevice::ReadOnly)) {
                QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
                if (doc.isObject()) {
                    SessionData data = SessionData::fromJson(doc.object());
                    list.append(data);
                }
            }
        }
    }
    return list;
}

SessionData SessionManager::createNewSession(const QString &title, const QString &language) {
    SessionData session;
    QDateTime now = QDateTime::currentDateTime();
    session.id = "session_" + now.toString("yyyyMMdd_hhmmss");
    session.title = title.isEmpty() ? tr("Training Session %1").arg(now.toString("yyyy-MM-dd hh:mm")) : title;
    session.createdAt = now;
    session.updatedAt = now;
    session.language = language;
    session.audioFileName = "audio.wav";
    session.noteMarkdown = QString(
        "# %1\n\n"
        "**Date:** %2  \n"
        "**Language:** %3  \n\n"
        "## Session Notes\n\n"
        "- Record audio using the Record button above.\n"
        "- Whisper.cpp will transcribe the sentences with timestamps.\n"
        "- Click any sentence to replay or compare with Pocket TTS!\n"
    ).arg(session.title, now.toString("yyyy-MM-dd hh:mm:ss"), language);

    SessionTake t1;
    t1.id = "take_1";
    t1.name = "Take 1";
    t1.createdAt = now;
    t1.durationMs = 0;
    t1.audioFileName = "take_1.wav";
    session.takes.append(t1);
    session.currentTakeIndex = 0;

    QDir().mkpath(sessionDirectory(session.id));
    QDir().mkpath(getTtsDirectory(session.id));
    QDir().mkpath(getTakesDirectory(session.id));

    saveSession(session);
    emit sessionsListChanged();
    return session;
}

bool SessionManager::loadSession(const QString &sessionId, SessionData &outSession, std::vector<float> &outPcm) {
    QString dir = sessionDirectory(sessionId);
    QString jsonPath = dir + "/session.json";

    if (!QFile::exists(jsonPath)) {
        emit errorOccurred(tr("Session not found: %1").arg(sessionId));
        return false;
    }

    QFile file(jsonPath);
    if (!file.open(QIODevice::ReadOnly)) {
        emit errorOccurred(tr("Failed to read session file: %1").arg(jsonPath));
        return false;
    }

    QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    file.close();

    if (!doc.isObject()) {
        emit errorOccurred(tr("Invalid session data in %1").arg(jsonPath));
        return false;
    }

    outSession = SessionData::fromJson(doc.object());

    // Load note.md if exists
    QString notePath = getNotePath(sessionId);
    if (QFile::exists(notePath)) {
        QFile noteFile(notePath);
        if (noteFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QTextStream in(&noteFile);
            outSession.noteMarkdown = in.readAll();
            noteFile.close();
        }
    }

    // Load audio for active take if available, fallback to audio.wav
    // For V2 Conversation takes, open manifest instead of loading entire WAV into outPcm!
    QString takeAudioPath;
    if (auto *take = outSession.currentTake()) {
        if (isConversationTake(*take)) {
            QString convDir = getConversationDirectory(sessionId, take->conversationRef);
            if (!convDir.isEmpty() && QDir(convDir).exists()) {
                OratoV2::TakeManifest mf;
                if (OratoV2::TrackWriter::loadManifest(convDir, mf)) {
                    outSession.durationMs = mf.durationUs / 1000;
                    take->durationMs = mf.durationUs / 1000;
                }
                OratoV2::TimelineIndex idx;
                idx.loadFromDirectory(convDir);
                outSession.segments = idx.toLegacySegments();
                take->segments = outSession.segments;
            }
            outPcm.clear();
            emit sessionLoaded(sessionId);
            return true;
        }
        if (!take->audioFileName.isEmpty()) {
            takeAudioPath = getTakeAudioPath(sessionId, take->audioFileName);
        }
        if (!take->segments.isEmpty()) {
            outSession.segments = take->segments;
        }
    }
    if (takeAudioPath.isEmpty() || !QFile::exists(takeAudioPath)) {
        takeAudioPath = getAudioPath(sessionId);
    }

    if (QFile::exists(takeAudioPath)) {
        uint32_t dur = 0;
        AudioUtils::loadWavToMono16k(takeAudioPath, outPcm, dur);
        outSession.durationMs = dur;
        if (auto *take = outSession.currentTake()) {
            take->durationMs = dur;
        }
    } else {
        outPcm.clear();
    }

    emit sessionLoaded(sessionId);
    return true;
}

bool SessionManager::saveSession(SessionData &session, const std::vector<float> &pcmSamples) {
    if (session.id.isEmpty()) return false;

    QString dir = sessionDirectory(session.id);
    QDir().mkpath(dir);
    QDir().mkpath(getTtsDirectory(session.id));
    QString takesDir = getTakesDirectory(session.id);
    QDir().mkpath(takesDir);

    session.updatedAt = QDateTime::currentDateTime();

    // Save audio ONLY for legacy non-conversation takes (never rewrite multi-GB conversation audio!)
    const bool activeIsConversation = session.currentTake() && isConversationTake(*session.currentTake());
    if (!pcmSamples.empty() && !activeIsConversation) {
        qint64 durMs = static_cast<qint64>((pcmSamples.size() * 1000) / 16000);
        session.durationMs = durMs;

        // Ensure at least one take exists
        if (session.takes.isEmpty()) {
            SessionTake t1;
            t1.id = "take_1";
            t1.name = "Take 1";
            t1.createdAt = session.createdAt;
            t1.durationMs = durMs;
            t1.audioFileName = "take_1.wav";
            t1.segments = session.segments;
            session.takes.append(t1);
            session.currentTakeIndex = 0;
        }

        auto *curTake = session.currentTake();
        if (curTake) {
            curTake->durationMs = durMs;
            curTake->segments = session.segments;
            if (curTake->audioFileName.isEmpty()) {
                curTake->audioFileName = curTake->id + ".wav";
            }
            QString takePath = takesDir + "/" + curTake->audioFileName;
            AudioUtils::writeWavFile(takePath, pcmSamples, 16000, 1);
        }

        // Also save audio.wav at session root for backwards compatibility
        QString audioPath = getAudioPath(session.id);
        AudioUtils::writeWavFile(audioPath, pcmSamples, 16000, 1);
        session.audioFileName = "audio.wav";
    }

    // Save note.md
    QString notePath = getNotePath(session.id);
    QFile noteFile(notePath);
    if (noteFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
        QTextStream out(&noteFile);
        out << session.noteMarkdown;
        noteFile.close();
    }

    // Save session.json
    QString jsonPath = dir + "/session.json";
    QFile jsonFile(jsonPath);
    if (jsonFile.open(QIODevice::WriteOnly)) {
        QJsonDocument doc(session.toJson());
        jsonFile.write(doc.toJson(QJsonDocument::Indented));
        jsonFile.close();
    }

    emit sessionSaved(session.id);
    emit sessionsListChanged();
    return true;
}

bool SessionManager::deleteSession(const QString &sessionId) {
    QString dir = sessionDirectory(sessionId);
    QDir sessionDir(dir);
    if (sessionDir.exists()) {
        bool ok = sessionDir.removeRecursively();
        if (ok) {
            emit sessionDeleted(sessionId);
            emit sessionsListChanged();
            return true;
        }
    }
    return false;
}
