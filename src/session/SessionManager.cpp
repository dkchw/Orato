#include "SessionManager.h"
#include "../audio/AudioUtils.h"
#include "../conversation/SecurityUtils.h"
#include "../conversation/TrackWriter.h"
#include "../conversation/TimelineIndex.h"
#include <QStandardPaths>
#include <QCoreApplication>
#include <QUuid>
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
    if (QStandardPaths::isTestModeEnabled() && !dataDir.isEmpty()) {
        QDir().mkpath(dataDir);
        return dataDir + "/sessions";
    }
    if (dataDir.isEmpty() || !QDir(dataDir).exists()) {
        // Fallback to standard XDG data directory if legacy data already exists
        QString oratoDir = QDir::homePath() + "/.local/share/orato";
        QString recorderDir = QDir::homePath() + "/.local/share/recorder";
        if (QDir(oratoDir).exists()) {
            dataDir = oratoDir;
        } else if (QDir(recorderDir).exists()) {
            dataDir = recorderDir;
        } else if (dataDir.isEmpty()) {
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

SessionTake SessionManager::createConversationTake(SessionData &session, const QString &name, const QString &parentTakeId, bool *savedOk) {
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

    int convNum = 1;
    for (const auto &existing : session.takes) {
        if (isConversationTake(existing)) ++convNum;
    }

    SessionTake t;
    t.id = takeUuid;
    t.takeUuid = takeUuid;
    t.parentTakeId = parentTakeId;
    t.name = name.isEmpty() ? QString("Conversation Take %1").arg(convNum) : name;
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
    mf.status = QStringLiteral("idle");

    bool okMf = OratoV2::SecurityUtils::writeFileAtomic(
        takeDir + "/manifest.json",
        QJsonDocument(mf.toJson()).toJson(QJsonDocument::Indented),
        true);

    session.takes.append(t);
    session.currentTakeIndex = session.takes.size() - 1;
    session.lastConversationTakeId = takeUuid;
    bool okSave = saveSessionMetadataAndNote(session);
    if (savedOk) *savedOk = okMf && okSave;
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

bool SessionManager::isLegacySingleTakeSession(const SessionData &session) const {
    int ordinaryCount = 0;
    for (const auto &t : session.takes) {
        if (!isConversationTake(t)) ++ordinaryCount;
    }
    if (ordinaryCount != 1) return false;
    for (const auto &t : session.takes) {
        if (isConversationTake(t)) continue;
        if (t.audioFileName.isEmpty() || t.audioFileName == QStringLiteral("audio.wav")) return true;
        QString takePath = getTakesDirectory(session.id) + "/" + t.audioFileName;
        if (!QFile::exists(takePath) && QFile::exists(getAudioPath(session.id))) return true;
    }
    return false;
}

bool SessionManager::loadTakeAudio(const QString &sessionId, const SessionTake &take, std::vector<float> &outPcm, qint64 &outDurationMs, QString *resolvedPathOut) const {
    outPcm.clear();
    outDurationMs = 0;
    if (isConversationTake(take)) {
        if (resolvedPathOut) resolvedPathOut->clear();
        return false;
    }
    QString takeAudioPath;
    if (!take.audioFileName.isEmpty()) {
        QString candidate = take.audioFileName.startsWith("/")
            ? take.audioFileName
            : (getTakesDirectory(sessionId) + "/" + take.audioFileName);
        if (QFile::exists(candidate)) {
            takeAudioPath = candidate;
        } else if (take.audioFileName == QStringLiteral("audio.wav")) {
            QString rootWav = getAudioPath(sessionId);
            if (QFile::exists(rootWav)) takeAudioPath = rootWav;
        }
    }
    if (takeAudioPath.isEmpty()) {
        if (resolvedPathOut) resolvedPathOut->clear();
        return false;
    }
    uint32_t dur = 0;
    if (!AudioUtils::loadWavToMono16k(takeAudioPath, outPcm, dur)) {
        outPcm.clear();
        return false;
    }
    outDurationMs = dur;
    if (resolvedPathOut) *resolvedPathOut = takeAudioPath;
    return true;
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
    // Append UUID suffix so two sessions created within the same second cannot collide (Phase 1)
    const QString suffix = QUuid::createUuid().toString(QUuid::WithoutBraces).remove('-').left(8);
    session.id = QStringLiteral("session_%1_%2").arg(now.toString("yyyyMMdd_hhmmss"), suffix);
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
        "- Choose Whisper (local) or Soniox (live cloud) for transcription.\n"
        "- Click any sentence to replay or compare with Pocket TTS!\n"
    ).arg(session.title, now.toString("yyyy-MM-dd hh:mm:ss"), language);

    SessionTake &t1 = session.addNewTake(tr("Take 1"));
    session.lastRecordTakeId = t1.id;
    session.currentTakeIndex = 0;

    OratoV2::SecurityUtils::ensurePrivateDir(sessionDirectory(session.id));
    OratoV2::SecurityUtils::ensurePrivateDir(getTtsDirectory(session.id));
    OratoV2::SecurityUtils::ensurePrivateDir(getTakesDirectory(session.id));

    saveSessionMetadataAndNote(session);
    emit sessionsListChanged();
    return session;
}

bool SessionManager::loadSession(const QString &sessionId, SessionData &outSession, std::vector<float> &outPcm, QStringList *warningsOut) {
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
    if (warningsOut) {
        *warningsOut = outSession.duplicateAudioFileWarnings();
    }

    // Load note.md if exists (never modifies source files!)
    QString notePath = getNotePath(sessionId);
    if (QFile::exists(notePath)) {
        QFile noteFile(notePath);
        if (noteFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QTextStream in(&noteFile);
            outSession.noteMarkdown = in.readAll();
            noteFile.close();
        }
    }

    // Load audio for active take if available; only fall back to root audio.wav for legacy single-take projects!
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
        outSession.segments = take->segments;
        qint64 dur = 0;
        if (loadTakeAudio(sessionId, *take, outPcm, dur)) {
            outSession.durationMs = dur;
            take->durationMs = dur;
        } else if (isLegacySingleTakeSession(outSession) && QFile::exists(getAudioPath(sessionId))) {
            uint32_t legacyDur = 0;
            AudioUtils::loadWavToMono16k(getAudioPath(sessionId), outPcm, legacyDur);
            outSession.durationMs = legacyDur;
            take->durationMs = legacyDur;
        } else {
            outPcm.clear();
            outSession.durationMs = take->durationMs;
        }
    } else {
        outPcm.clear();
    }

    emit sessionLoaded(sessionId);
    return true;
}

bool SessionManager::saveSessionMetadataAndNote(SessionData &session, QString *errorOut) {
    if (session.id.isEmpty()) {
        if (errorOut) *errorOut = tr("Session ID is empty.");
        return false;
    }

    QString dir = sessionDirectory(session.id);
    if (!OratoV2::SecurityUtils::ensurePrivateDir(dir) ||
        !OratoV2::SecurityUtils::ensurePrivateDir(getTtsDirectory(session.id)) ||
        !OratoV2::SecurityUtils::ensurePrivateDir(getTakesDirectory(session.id))) {
        QString msg = tr("Failed to create session directories for %1").arg(session.id);
        if (errorOut) *errorOut = msg;
        emit errorOccurred(msg);
        return false;
    }

    session.updatedAt = QDateTime::currentDateTime();

    QString werr;
    if (!OratoV2::SecurityUtils::writeFileAtomic(getNotePath(session.id), session.noteMarkdown.toUtf8(), true, &werr)) {
        if (errorOut) *errorOut = werr;
        emit errorOccurred(werr);
        return false;
    }

    QByteArray jsonBytes = QJsonDocument(session.toJson()).toJson(QJsonDocument::Indented);
    if (!OratoV2::SecurityUtils::writeFileAtomic(dir + "/session.json", jsonBytes, true, &werr)) {
        if (errorOut) *errorOut = werr;
        emit errorOccurred(werr);
        return false;
    }

    emit sessionSaved(session.id);
    emit sessionsListChanged();
    return true;
}

bool SessionManager::saveSession(SessionData &session, const std::vector<float> &pcmSamples, QString *errorOut) {
    if (session.id.isEmpty()) {
        if (errorOut) *errorOut = tr("Session ID is empty.");
        return false;
    }

    QString dir = sessionDirectory(session.id);
    QString takesDir = getTakesDirectory(session.id);
    if (!OratoV2::SecurityUtils::ensurePrivateDir(dir) ||
        !OratoV2::SecurityUtils::ensurePrivateDir(getTtsDirectory(session.id)) ||
        !OratoV2::SecurityUtils::ensurePrivateDir(takesDir)) {
        QString msg = tr("Failed to create session directories for %1").arg(session.id);
        if (errorOut) *errorOut = msg;
        emit errorOccurred(msg);
        return false;
    }

    // Save audio ONLY for legacy non-conversation takes (never rewrite multi-GB conversation audio!)
    const bool activeIsConversation = session.currentTake() && isConversationTake(*session.currentTake());
    if (!pcmSamples.empty() && !activeIsConversation) {
        qint64 durMs = static_cast<qint64>((pcmSamples.size() * 1000) / 16000);
        session.durationMs = durMs;

        if (session.takes.isEmpty()) {
            SessionTake &t1 = session.addNewTake(tr("Take 1"));
            t1.durationMs = durMs;
            t1.segments = session.segments;
        }

        auto *curTake = session.currentTake();
        if (curTake) {
            curTake->durationMs = durMs;
            curTake->segments = session.segments;
            if (curTake->audioFileName.isEmpty()) {
                curTake->audioFileName = curTake->id + ".wav";
            }
            // Refuse overwriting another take's WAV file if legacy duplicate reference exists!
            for (const auto &other : session.takes) {
                if (&other != curTake && !isConversationTake(other) &&
                    !other.audioFileName.isEmpty() && other.audioFileName == curTake->audioFileName) {
                    QString msg = tr("Refusing to overwrite shared audio filename '%1' referenced by multiple takes. Create a new take instead.").arg(curTake->audioFileName);
                    if (errorOut) *errorOut = msg;
                    emit errorOccurred(msg);
                    return false;
                }
            }
            QString takePath = takesDir + "/" + curTake->audioFileName;
            QString tmpTakePath = takePath + QStringLiteral(".tmp.%1").arg(QCoreApplication::applicationPid());
            if (!AudioUtils::writeWavFile(tmpTakePath, pcmSamples, 16000, 1)) {
                QFile::remove(tmpTakePath);
                QString msg = tr("Failed to write take audio file: %1").arg(takePath);
                if (errorOut) *errorOut = msg;
                emit errorOccurred(msg);
                return false;
            }
            QFile::remove(takePath);
            if (!QFile::rename(tmpTakePath, takePath)) {
                QFile::remove(tmpTakePath);
                QString msg = tr("Failed to finalize take audio file: %1").arg(takePath);
                if (errorOut) *errorOut = msg;
                emit errorOccurred(msg);
                return false;
            }
            session.lastRecordTakeId = curTake->id;
        }

        // Only update legacy root audio.wav for legacy single-take sessions!
        if (isLegacySingleTakeSession(session)) {
            QString audioPath = getAudioPath(session.id);
            AudioUtils::writeWavFile(audioPath, pcmSamples, 16000, 1);
            session.audioFileName = "audio.wav";
        }
    }

    return saveSessionMetadataAndNote(session, errorOut);
}

bool SessionManager::deleteSession(const QString &sessionId) {
    if (sessionId.isEmpty() || !OratoV2::SecurityUtils::isSafeArchiveEntryName(sessionId)) {
        emit errorOccurred(tr("Refusing to delete invalid session ID: %1").arg(sessionId));
        return false;
    }
    QString dir = sessionDirectory(sessionId);
    if (!OratoV2::SecurityUtils::isSafeRelativePath(sessionsRootDirectory(), sessionId)) {
        emit errorOccurred(tr("Refusing to delete path outside sessions directory."));
        return false;
    }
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
