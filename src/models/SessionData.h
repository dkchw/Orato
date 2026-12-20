#pragma once

#include <QString>
#include <QList>
#include <QDateTime>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QFile>
#include <QDir>
#include <QSet>
#include <QUuid>

struct AudioSegment {
    int id = 0;
    qint64 startMs = 0;
    qint64 endMs = 0;
    QString text;
    QString ttsAudioPath;

    // Optional v2 conversation cue metadata (omitted in legacy JSON when empty)
    QString cueId;
    QString track;
    QString role;
    QString timingQuality;
    int revision = 0;

    double durationSec() const {
        return (endMs - startMs) / 1000.0;
    }

    QString formatTimeRange() const {
        auto formatMs = [](qint64 ms) -> QString {
            int totalSeconds = static_cast<int>(ms / 1000);
            int minutes = totalSeconds / 60;
            int seconds = totalSeconds % 60;
            int tenths = static_cast<int>((ms % 1000) / 100);
            return QString("%1:%2.%3")
                .arg(minutes, 2, 10, QChar('0'))
                .arg(seconds, 2, 10, QChar('0'))
                .arg(tenths);
        };
        return QString("%1 - %2").arg(formatMs(startMs), formatMs(endMs));
    }

    QJsonObject toJson() const {
        QJsonObject obj;
        obj["id"] = id;
        obj["startMs"] = startMs;
        obj["endMs"] = endMs;
        obj["text"] = text;
        obj["ttsAudioPath"] = ttsAudioPath;
        if (!cueId.isEmpty()) obj["cueId"] = cueId;
        if (!track.isEmpty()) obj["track"] = track;
        if (!role.isEmpty()) obj["role"] = role;
        if (!timingQuality.isEmpty()) obj["timingQuality"] = timingQuality;
        if (revision > 0) obj["revision"] = revision;
        return obj;
    }

    static AudioSegment fromJson(const QJsonObject &obj) {
        AudioSegment seg;
        seg.id = obj["id"].toInt();
        seg.startMs = obj["startMs"].toInteger();
        seg.endMs = obj["endMs"].toInteger();
        seg.text = obj["text"].toString();
        seg.ttsAudioPath = obj["ttsAudioPath"].toString();
        seg.cueId = obj["cueId"].toString();
        seg.track = obj["track"].toString();
        seg.role = obj["role"].toString();
        seg.timingQuality = obj["timingQuality"].toString();
        seg.revision = obj["revision"].toInt(0);
        return seg;
    }
};

struct SessionTake {
    QString id;            // e.g. "take_1"
    QString name;          // e.g. "Take 1"
    QDateTime createdAt;
    qint64 durationMs = 0;
    QString audioFileName; // e.g. "take_1.wav"
    QList<AudioSegment> segments;

    // Optional v2 conversation metadata (preserves legacy takes unchanged)
    bool isConversation = false;
    QString takeUuid;
    QString parentTakeId;
    QString conversationRef; // relative e.g. "conversations/<take-uuid>"
    QString threadId;
    int audioRevision = 0;   // incremented whenever ordinary take audio changes

    QJsonObject toJson() const {
        QJsonObject obj;
        obj["id"] = id;
        obj["name"] = name;
        obj["createdAt"] = createdAt.toString(Qt::ISODate);
        obj["durationMs"] = durationMs;
        obj["audioFileName"] = audioFileName;
        QJsonArray segArray;
        for (const auto &seg : segments) {
            segArray.append(seg.toJson());
        }
        obj["segments"] = segArray;
        if (isConversation || !conversationRef.isEmpty()) {
            obj["kind"] = QStringLiteral("conversation");
            if (!takeUuid.isEmpty()) obj["takeUuid"] = takeUuid;
            if (!parentTakeId.isEmpty()) obj["parentTakeId"] = parentTakeId;
            if (!conversationRef.isEmpty()) obj["conversationRef"] = conversationRef;
            if (!threadId.isEmpty()) obj["threadId"] = threadId;
        }
        if (audioRevision > 0) obj["audioRevision"] = audioRevision;
        return obj;
    }

    static SessionTake fromJson(const QJsonObject &obj) {
        SessionTake take;
        take.id = obj["id"].toString();
        take.name = obj["name"].toString();
        take.createdAt = QDateTime::fromString(obj["createdAt"].toString(), Qt::ISODate);
        take.durationMs = obj["durationMs"].toInteger();
        take.audioFileName = obj["audioFileName"].toString();
        QJsonArray segArray = obj["segments"].toArray();
        for (const auto &val : segArray) {
            take.segments.append(AudioSegment::fromJson(val.toObject()));
        }
        take.conversationRef = obj["conversationRef"].toString();
        take.takeUuid = obj["takeUuid"].toString();
        take.parentTakeId = obj["parentTakeId"].toString();
        take.threadId = obj["threadId"].toString();
        take.isConversation = (obj["kind"].toString() == "conversation") || !take.conversationRef.isEmpty();
        take.audioRevision = obj["audioRevision"].toInt(0);
        return take;
    }
};

struct SessionData {
    QString id;
    QString title;
    QDateTime createdAt;
    QDateTime updatedAt;
    qint64 durationMs = 0;
    QString audioFileName = "audio.wav"; // Relative to session directory
    QString noteMarkdown;
    QString whisperModel;
    QString language = "de";
    QList<AudioSegment> segments;
    QList<SessionTake> takes;
    int currentTakeIndex = 0;

    // Optional v2 session-level thread reference
    QString threadId;
    QString threadJournalPath; // relative e.g. "thread/messages.jsonl"

    // Optional v4 workspace memory (omitted when empty)
    QString lastRecordTakeId;
    QString lastConversationTakeId;

    int indexOfTakeId(const QString &takeId) const {
        if (takeId.isEmpty()) return -1;
        for (int i = 0; i < takes.size(); ++i) {
            if (takes[i].id == takeId || (!takes[i].takeUuid.isEmpty() && takes[i].takeUuid == takeId)) {
                return i;
            }
        }
        return -1;
    }

    SessionTake* findTakeById(const QString &takeId) {
        int idx = indexOfTakeId(takeId);
        return (idx >= 0) ? &takes[idx] : nullptr;
    }

    const SessionTake* findTakeById(const QString &takeId) const {
        int idx = indexOfTakeId(takeId);
        return (idx >= 0) ? &takes[idx] : nullptr;
    }

    QStringList duplicateAudioFileWarnings() const {
        QStringList warnings;
        QMap<QString, QStringList> usersByFile;
        for (const auto &t : takes) {
            if (t.isConversation || t.audioFileName.isEmpty()) continue;
            usersByFile[t.audioFileName].append(t.name.isEmpty() ? t.id : t.name);
        }
        for (auto it = usersByFile.constBegin(); it != usersByFile.constEnd(); ++it) {
            if (it.value().size() > 1) {
                warnings.append(QStringLiteral("Duplicate audio file reference '%1' shared by: %2")
                                    .arg(it.key(), it.value().join(QStringLiteral(", "))));
            }
        }
        return warnings;
    }

    SessionTake* currentTake() {
        if (currentTakeIndex >= 0 && currentTakeIndex < takes.size()) {
            return &takes[currentTakeIndex];
        }
        return nullptr;
    }

    const SessionTake* currentTake() const {
        if (currentTakeIndex >= 0 && currentTakeIndex < takes.size()) {
            return &takes[currentTakeIndex];
        }
        return nullptr;
    }

    SessionTake& addNewTake(const QString &name = QString()) {
        SessionTake take;
        // Generate permanent UUID-backed storage ID & filename to prevent overwrites after deletions (R1)
        QSet<QString> existingIds;
        QSet<QString> existingFiles;
        QSet<QString> existingNames;
        for (const auto &t : takes) {
            existingIds.insert(t.id);
            existingFiles.insert(t.audioFileName);
            existingNames.insert(t.name);
        }

        QString uuidPart;
        do {
            uuidPart = QUuid::createUuid().toString(QUuid::WithoutBraces).remove('-').left(12);
            take.id = QStringLiteral("take_") + uuidPart;
            take.audioFileName = take.id + QStringLiteral(".wav");
        } while (existingIds.contains(take.id) || existingFiles.contains(take.audioFileName));

        if (!name.isEmpty()) {
            take.name = name;
        } else {
            int displayNum = 1;
            while (existingNames.contains(QStringLiteral("Take %1").arg(displayNum))) {
                ++displayNum;
            }
            take.name = QStringLiteral("Take %1").arg(displayNum);
        }
        take.createdAt = QDateTime::currentDateTime();
        take.durationMs = 0;
        takes.append(take);
        currentTakeIndex = takes.size() - 1;
        return takes.last();
    }

    bool removeTake(int index) {
        if (index < 0 || index >= takes.size() || takes.size() <= 1) {
            return false;
        }
        takes.removeAt(index);
        if (currentTakeIndex >= takes.size()) {
            currentTakeIndex = takes.size() - 1;
        }
        return true;
    }

    QJsonObject toJson() const {
        QJsonObject obj;
        obj["id"] = id;
        obj["title"] = title;
        obj["createdAt"] = createdAt.toString(Qt::ISODate);
        obj["updatedAt"] = updatedAt.toString(Qt::ISODate);
        obj["durationMs"] = durationMs;
        obj["audioFileName"] = audioFileName;
        obj["noteMarkdown"] = noteMarkdown;
        obj["whisperModel"] = whisperModel;
        obj["language"] = language;
        obj["currentTakeIndex"] = currentTakeIndex;

        QJsonArray segArray;
        for (const auto &seg : segments) {
            segArray.append(seg.toJson());
        }
        obj["segments"] = segArray;

        QJsonArray takesArray;
        for (const auto &t : takes) {
            takesArray.append(t.toJson());
        }
        obj["takes"] = takesArray;

        if (!threadId.isEmpty()) obj["threadId"] = threadId;
        if (!threadJournalPath.isEmpty()) obj["threadJournalPath"] = threadJournalPath;
        if (!lastRecordTakeId.isEmpty()) obj["lastRecordTakeId"] = lastRecordTakeId;
        if (!lastConversationTakeId.isEmpty()) obj["lastConversationTakeId"] = lastConversationTakeId;

        return obj;
    }

    static SessionData fromJson(const QJsonObject &obj) {
        SessionData data;
        data.id = obj["id"].toString();
        data.title = obj["title"].toString();
        data.createdAt = QDateTime::fromString(obj["createdAt"].toString(), Qt::ISODate);
        data.updatedAt = QDateTime::fromString(obj["updatedAt"].toString(), Qt::ISODate);
        data.durationMs = obj["durationMs"].toInteger();
        data.audioFileName = obj["audioFileName"].toString("audio.wav");
        data.noteMarkdown = obj["noteMarkdown"].toString();
        data.whisperModel = obj["whisperModel"].toString();
        data.language = obj["language"].toString("de");
        data.currentTakeIndex = obj["currentTakeIndex"].toInt(0);
        data.threadId = obj["threadId"].toString();
        data.threadJournalPath = obj["threadJournalPath"].toString();
        data.lastRecordTakeId = obj["lastRecordTakeId"].toString();
        data.lastConversationTakeId = obj["lastConversationTakeId"].toString();

        QJsonArray segArray = obj["segments"].toArray();
        for (const auto &val : segArray) {
            data.segments.append(AudioSegment::fromJson(val.toObject()));
        }

        QJsonArray takesArray = obj["takes"].toArray();
        for (const auto &val : takesArray) {
            data.takes.append(SessionTake::fromJson(val.toObject()));
        }

        // Migration: If no takes exist yet, create Take 1 from session audio
        if (data.takes.isEmpty()) {
            SessionTake t1;
            t1.id = "take_1";
            t1.name = "Take 1";
            t1.createdAt = data.createdAt;
            t1.durationMs = data.durationMs;
            t1.audioFileName = data.audioFileName;
            t1.segments = data.segments;
            data.takes.append(t1);
            data.currentTakeIndex = 0;
        }

        return data;
    }
};
