#pragma once

#include <QString>
#include <QStringList>
#include <QList>
#include <QJsonObject>
#include <atomic>
#include <functional>
#include "ConversationTypes.h"

namespace OratoV2 {

enum class ExportLevel {
    Listen,      // conversation.wav normal mix
    Study,       // Listen + aligned me.wav, assistant-played.wav, speaker WebVTTs, chat.md, note.md, feedback.json, bookmarks.json, manifest
    FullArchive, // Study + all 4 records, response history, timing events, sanitized provider logs, usage snapshot, checksums, README
    ThreadOnly   // Markdown + JSONL thread export (for typed conversations)
};

struct ExportOptions {
    ExportLevel level = ExportLevel::Study;
    int exportRateHz = 48000;
    qint64 exactFrameCount = -1; // -1 = derive from manifest.durationUs
    bool asZip64 = false;
    bool useSentMicForMix = false;
    bool includePrivateLocalNotes = false; // default excluded when sharing
    bool includeSessionMarkdown = false;   // default excluded when sharing (matches preview inventory!)
    QStringList selectedTakeIds; // empty = current take only
    QStringList redactLiterals;  // optional user redaction list (text-only; leaves speech audible)
    std::atomic<bool> *cancelFlag = nullptr;
    std::function<void(int percent, const QString &stage)> progressCb;
};

struct ExportInventory {
    QStringList files;
    qint64 estimatedBytes = 0;
    QString summary;
};

struct ExportResult {
    bool ok = false;
    QString outputPath;
    QStringList writtenFiles;
    QMap<QString, QString> sha256ByRelPath;
    QString errorMessage;
};

struct ImportResult {
    bool ok = false;
    QString importedSessionId;
    QString importedSessionDir;
    QMap<QString, QString> takeIdRemap; // old takeId -> new local takeId
    QStringList verifiedFiles;
    QString errorMessage;
};

class SessionExporter {
public:
    static ExportInventory previewExport(const QString &sessionDir,
                                         const QString &takeDir,
                                         const ExportOptions &options);

    static ExportResult exportTake(const QString &sessionDir,
                                   const QString &takeDir,
                                   const QString &sessionNoteMarkdown,
                                   const QString &destPath,
                                   const ExportOptions &options);

    static ExportResult exportThreadOnly(const QString &sessionDir,
                                         const QString &destDir,
                                         const QString &sessionTitle,
                                         bool includeLocalNotes = true,
                                         const QStringList &redactLiterals = {});

    // Pure C++ ZIP64 writer (uncompressed STORE mode — fast, lossless for audio, supports >4 GB archives)
    static bool createZip64FromDirectory(const QString &srcDir, const QString &zipPath, QString *errorOut = nullptr);

    // Safe ZIP64 extractor — rejects absolute paths, '..', backslashes, symlinks, drive prefixes!
    static bool extractZip64Safely(const QString &zipPath, const QString &destDir, QString *errorOut = nullptr);
};

class SessionImporter {
public:
    // Offline reimport of a FullArchive or Study directory/ZIP64 under NEW local IDs.
    // Validates safe paths & SHA-256 checksums. NEVER alters the app spending ledger!
    static ImportResult importArchive(const QString &archivePath,
                                      const QString &sessionsRootDir,
                                      const QString &newTitlePrefix = QString());
};

} // namespace OratoV2
