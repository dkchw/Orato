#include "SessionExporter.h"
#include "ConversationPlayer.h"
#include "SecurityUtils.h"
#include "TimelineIndex.h"
#include "TrackWriter.h"
#include "../models/SessionData.h"
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QDateTime>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <memory>
#include <cstring>
#include <algorithm>
#include <cmath>

namespace OratoV2 {

namespace {

QString formatVttTime(qint64 us) {
    if (us < 0) us = 0;
    qint64 totalMs = us / 1000;
    qint64 h = totalMs / 3600000;
    qint64 m = (totalMs % 3600000) / 60000;
    qint64 s = (totalMs % 60000) / 1000;
    qint64 ms = totalMs % 1000;
    return QString("%1:%2:%3.%4")
        .arg(h, 2, 10, QChar('0'))
        .arg(m, 2, 10, QChar('0'))
        .arg(s, 2, 10, QChar('0'))
        .arg(ms, 3, 10, QChar('0'));
}

QByteArray generateVtt(const QList<TranscriptCue> &cues, SpeakerRole filterRole, bool filterAll) {
    QByteArray out = "WEBVTT\n\n";
    int idx = 1;
    for (const auto &c : cues) {
        if (!filterAll && c.role != filterRole) continue;
        QString text = c.isMissingCaption ? QStringLiteral("(no caption)") : c.currentText();
        out.append(QString("%1\n%2 --> %3\n[%4] %5\n\n")
            .arg(idx++)
            .arg(formatVttTime(c.startUs),
                 formatVttTime(c.interrupted && c.playedEndUs >= 0 ? c.playedEndUs : c.endUs),
                 toString(c.role).toUpper(),
                 text)
            .toUtf8());
    }
    return out;
}

QByteArray generateChatMarkdown(const QString &title,
                                const QList<ThreadMessage> &messages,
                                const QList<FeedbackRun> &runs,
                                bool includeLocalNotes) {
    QString md;
    md += QString("# %1 — Conversation Transcript\n\n").arg(title);
    for (const auto &m : messages) {
        if (m.origin == TurnOrigin::TypedLocalNote && !includeLocalNotes) continue;
        QString roleBadge = toString(m.role).toUpper();
        QString originBadge = toString(m.origin).toUpper();
        QString ts = (m.startUs >= 0) ? QString(" @ %1").arg(formatDurationUs(m.startUs)) : QString();
        QString state = (m.state == DeliveryState::Interrupted) ? QStringLiteral(" · INTERRUPTED")
                      : (m.state == DeliveryState::Draft) ? QStringLiteral(" · DRAFT")
                      : (m.state == DeliveryState::LocalOnly) ? QStringLiteral(" · LOCAL NOTE")
                      : QString();
        QString bm = m.bookmarked ? QStringLiteral(" ★") : QString();
        md += QString("### %1 / %2%3%4%5\n\n").arg(roleBadge, originBadge, ts, state, bm);
        md += m.text + "\n\n";
        if (!m.syntheticTtsPath.isEmpty()) {
            md += QString("*[Synthetic example: %1]*\n\n").arg(m.syntheticTtsPath);
        }
    }
    if (!runs.isEmpty()) {
        md += "## Feedback & Corrections\n\n";
        for (const auto &r : runs) {
            for (const auto &it : r.items) {
                md += QString("- **[%1] %2** (`%3` rev %4): \"%5\" → **%6** — %7\n")
                    .arg(shortCode(it.category), toString(it.category), it.cueId)
                    .arg(it.revision)
                    .arg(it.quote, it.suggestion, it.reason);
            }
        }
        md += "\n";
    }
    return md.toUtf8();
}

QByteArray redactBytesIfNeeded(const QByteArray &in, const QStringList &extraLiterals) {
    QString s = SecurityUtils::redactSecrets(QString::fromUtf8(in));
    for (const auto &lit : extraLiterals) {
        if (!lit.isEmpty()) s.replace(lit, QStringLiteral("[REDACTED]"));
    }
    return s.toUtf8();
}

bool writeLe16(QFile &f, uint16_t v);
bool writeLe32(QFile &f, uint32_t v);
bool writeLe64(QFile &f, uint64_t v);

// Streamed fixed-window WAV writer (Phase 7): handles 3-hour takes in < 1 MB RAM!
bool writeStreamedMixWav(const QString &outPath,
                         const QString &takeDir,
                         const TakeManifest &mf,
                         qint64 totalFrames,
                         int targetRateHz,
                         ListenMode mode,
                         bool useSentMic,
                         std::atomic<bool> *cancelFlag,
                         QString *errorOut) {
    QFile f(outPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open WAV for export: %1").arg(outPath);
        return false;
    }

    const qint64 dataBytes = std::max<qint64>(0, totalFrames) * 2;
    const uint32_t clampedData = static_cast<uint32_t>(std::min<qint64>(dataBytes, 0xFFFF0000LL));
    f.write("RIFF", 4);
    writeLe32(f, 36U + clampedData);
    f.write("WAVEfmt ", 8);
    writeLe32(f, 16U);
    writeLe16(f, 1U); // PCM16
    writeLe16(f, 1U); // mono
    writeLe32(f, static_cast<uint32_t>(targetRateHz));
    writeLe32(f, static_cast<uint32_t>(targetRateHz * 2));
    writeLe16(f, 2U);
    writeLe16(f, 16U);
    f.write("data", 4);
    writeLe32(f, clampedData);

    const qint64 windowFrames = std::max<qint64>(targetRateHz * 2, 16000); // 2-second fixed window
    qint64 cursor = 0;
    while (cursor < totalFrames) {
        if (cancelFlag && cancelFlag->load()) {
            f.close();
            QFile::remove(outPath);
            if (errorOut) *errorOut = QStringLiteral("Export cancelled.");
            return false;
        }
        const qint64 count = std::min(windowFrames, totalFrames - cursor);
        QByteArray chunk = ConversationPlayer::renderMixedWindowPcm16(
            takeDir, mf, cursor, count, targetRateHz, mode, useSentMic, 1.0f);
        if (chunk.size() != count * 2) {
            chunk.resize(static_cast<int>(count * 2));
        }
        if (f.write(chunk) != chunk.size()) {
            f.close();
            QFile::remove(outPath);
            if (errorOut) *errorOut = QStringLiteral("Write failed during WAV export: %1").arg(outPath);
            return false;
        }
        cursor += count;
    }
    f.flush();
    f.close();
    return true;
}

bool writeLe16(QFile &f, uint16_t v) {
    uint8_t b[2] = {uint8_t(v & 0xFF), uint8_t((v >> 8) & 0xFF)};
    return f.write(reinterpret_cast<const char*>(b), 2) == 2;
}
bool writeLe32(QFile &f, uint32_t v) {
    uint8_t b[4] = {uint8_t(v & 0xFF), uint8_t((v >> 8) & 0xFF), uint8_t((v >> 16) & 0xFF), uint8_t((v >> 24) & 0xFF)};
    return f.write(reinterpret_cast<const char*>(b), 4) == 4;
}
bool writeLe64(QFile &f, uint64_t v) {
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = uint8_t((v >> (8 * i)) & 0xFF);
    return f.write(reinterpret_cast<const char*>(b), 8) == 8;
}
uint16_t readLe16(const uint8_t *p) { return uint16_t(p[0]) | (uint16_t(p[1]) << 8); }
uint32_t readLe32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint64_t readLe64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= uint64_t(p[i]) << (8 * i);
    return v;
}

} // namespace

ExportInventory SessionExporter::previewExport(const QString &sessionDir,
                                               const QString &takeDir,
                                               const ExportOptions &options) {
    ExportInventory inv;
    TakeManifest mf;
    TrackWriter::loadManifest(takeDir, mf);
    qint64 frames = (options.exactFrameCount > 0)
        ? options.exactFrameCount
        : static_cast<qint64>(std::llround(static_cast<double>(mf.durationUs) * options.exportRateHz / 1'000'000.0));
    qint64 wavBytes = frames * 2 + 44;

    inv.files.append("conversation.wav");
    inv.estimatedBytes += wavBytes;

    if (options.level == ExportLevel::Study || options.level == ExportLevel::FullArchive) {
        inv.files << "me.wav" << "assistant-played.wav" << "captions-me.vtt"
                  << "captions-assistant.vtt" << "captions-all.vtt"
                  << "chat.md";
        if (options.includeSessionMarkdown) {
            inv.files << "note.md";
        }
        inv.files << "feedback.json" << "bookmarks.json"
                  << "export-manifest.json";
        inv.estimatedBytes += wavBytes * 2 + 16384;
    }
    if (options.level == ExportLevel::FullArchive) {
        QDirIterator it(takeDir, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            inv.files.append("archive/" + QDir(takeDir).relativeFilePath(it.filePath()));
            inv.estimatedBytes += it.fileInfo().size();
        }
        inv.files << "checksums.sha256" << "README.txt" << "settings-sanitized.json";
        if (QFile::exists(sessionDir + "/thread/messages.jsonl")) {
            inv.files.append("thread/messages.jsonl");
        }
    }
    inv.summary = QString("%1 file(s), ~%2 MB")
                      .arg(inv.files.size())
                      .arg(static_cast<double>(inv.estimatedBytes) / (1024.0 * 1024.0), 0, 'f', 2);
    return inv;
}

ExportResult SessionExporter::exportTake(const QString &sessionDir,
                                         const QString &takeDir,
                                         const QString &sessionNoteMarkdown,
                                         const QString &destPath,
                                         const ExportOptions &options) {
    ExportResult res;
    TakeManifest mf;
    QString err;
    if (!TrackWriter::loadManifest(takeDir, mf, &err)) {
        res.errorMessage = err;
        return res;
    }

    // Never delete a pre-existing user folder for ZIP64 staging — use an isolated temp dir (Phase 7)!
    std::unique_ptr<QTemporaryDir> stagingTemp;
    QString outDir = destPath;
    if (options.asZip64) {
        stagingTemp = std::make_unique<QTemporaryDir>(QFileInfo(destPath).absolutePath() + "/.orato-export-XXXXXX");
        if (!stagingTemp->isValid()) {
            res.errorMessage = QStringLiteral("Failed to create temporary ZIP64 staging directory.");
            return res;
        }
        outDir = stagingTemp->path();
    } else if (!SecurityUtils::ensurePrivateDir(outDir)) {
        res.errorMessage = QStringLiteral("Failed to create export directory: %1").arg(outDir);
        return res;
    }

    const qint64 frames = (options.exactFrameCount > 0)
        ? options.exactFrameCount
        : static_cast<qint64>(std::llround(static_cast<double>(mf.durationUs) * options.exportRateHz / 1'000'000.0));

    auto recordFile = [&](const QString &relPath, const QByteArray &data) -> bool {
        if (options.cancelFlag && options.cancelFlag->load()) {
            res.errorMessage = QStringLiteral("Export cancelled.");
            return false;
        }
        if (!SecurityUtils::isSafeArchiveEntryName(relPath)) return false;
        QString full = outDir + "/" + relPath;
        QString werr;
        if (!SecurityUtils::writeFileAtomic(full, data, true, &werr)) {
            res.errorMessage = werr;
            return false;
        }
        res.writtenFiles.append(relPath);
        res.sha256ByRelPath[relPath] = SecurityUtils::sha256Bytes(data);
        return true;
    };

    if (options.progressCb) options.progressCb(10, QStringLiteral("Rendering conversation mix…"));

    // 1. Always export Listen mix: conversation.wav (Mic + Rendered only; NEVER Received tails!)
    if (!writeStreamedMixWav(outDir + "/conversation.wav", takeDir, mf, frames, options.exportRateHz,
                             ListenMode::Both, options.useSentMicForMix, options.cancelFlag, &err)) {
        res.errorMessage = err;
        return res;
    }
    res.writtenFiles.append("conversation.wav");
    res.sha256ByRelPath["conversation.wav"] = SecurityUtils::sha256File(outDir + "/conversation.wav");

    auto cues = TrackWriter::loadCues(takeDir);
    auto feedbackRuns = TrackWriter::loadFeedbackRuns(takeDir);
    ThreadJournal journal(sessionDir);
    journal.load();
    QList<ThreadMessage> takeMsgs;
    for (const auto &m : journal.messages()) {
        if (m.takeId.isEmpty() || m.takeId == mf.takeId || options.selectedTakeIds.contains(m.takeId)) {
            takeMsgs.append(m);
        }
    }

    // 2. Study files (all text formats pass through redactBytesIfNeeded!)
    if (options.level == ExportLevel::Study || options.level == ExportLevel::FullArchive) {
        if (options.progressCb) options.progressCb(35, QStringLiteral("Rendering aligned speaker stems…"));
        if (!writeStreamedMixWav(outDir + "/me.wav", takeDir, mf, frames, options.exportRateHz,
                                 ListenMode::MeOnly, options.useSentMicForMix, options.cancelFlag, &err)) {
            res.errorMessage = err;
            return res;
        }
        res.writtenFiles.append("me.wav");
        res.sha256ByRelPath["me.wav"] = SecurityUtils::sha256File(outDir + "/me.wav");

        if (!writeStreamedMixWav(outDir + "/assistant-played.wav", takeDir, mf, frames, options.exportRateHz,
                                 ListenMode::AssistantOnly, false, options.cancelFlag, &err)) {
            res.errorMessage = err;
            return res;
        }
        res.writtenFiles.append("assistant-played.wav");
        res.sha256ByRelPath["assistant-played.wav"] = SecurityUtils::sha256File(outDir + "/assistant-played.wav");

        if (!recordFile("captions-me.vtt", redactBytesIfNeeded(generateVtt(cues, SpeakerRole::Me, false), options.redactLiterals))) return res;
        if (!recordFile("captions-assistant.vtt", redactBytesIfNeeded(generateVtt(cues, SpeakerRole::Assistant, false), options.redactLiterals))) return res;
        if (!recordFile("captions-all.vtt", redactBytesIfNeeded(generateVtt(cues, SpeakerRole::Me, true), options.redactLiterals))) return res;
        if (!recordFile("chat.md", redactBytesIfNeeded(generateChatMarkdown(mf.title, takeMsgs, feedbackRuns, options.includePrivateLocalNotes), options.redactLiterals))) return res;
        if (options.includeSessionMarkdown) {
            if (!recordFile("note.md", redactBytesIfNeeded(sessionNoteMarkdown.toUtf8(), options.redactLiterals))) return res;
        }

        QJsonArray fbArr;
        for (const auto &r : feedbackRuns) fbArr.append(SecurityUtils::sanitizeJson(r.toJson()));
        if (!recordFile("feedback.json", redactBytesIfNeeded(QJsonDocument(fbArr).toJson(QJsonDocument::Indented), options.redactLiterals))) return res;

        QJsonArray bmArr;
        for (const auto &c : cues) {
            if (c.bookmarked) bmArr.append(SecurityUtils::sanitizeJson(c.toJson()));
        }
        if (!recordFile("bookmarks.json", redactBytesIfNeeded(QJsonDocument(bmArr).toJson(QJsonDocument::Indented), options.redactLiterals))) return res;

        QJsonObject exportMf{
            {"schema", kManifestSchemaVersion},
            {"exportLevel", options.level == ExportLevel::FullArchive ? "full_archive" : "study"},
            {"exportedUtc", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"sessionId", mf.sessionId},
            {"takeId", mf.takeId},
            {"threadId", mf.threadId},
            {"title", mf.title},
            {"durationUs", mf.durationUs},
            {"exportRateHz", options.exportRateHz},
            {"framesPerFile", frames},
            {"textRedactionApplied", !options.redactLiterals.isEmpty()},
            {"redactionNote", "Text redaction does NOT remove spoken words from WAV audio."},
            {"gaps", mf.toJson()["gaps"]}
        };
        if (!recordFile("export-manifest.json", redactBytesIfNeeded(QJsonDocument(exportMf).toJson(QJsonDocument::Indented), options.redactLiterals))) return res;
    }

    // 3. Full Archive: include all 4 records, raw events, sanitized provider logs, revisions, usage, settings (NO secrets!), README, checksums
    if (options.level == ExportLevel::FullArchive) {
        QDir srcRoot(takeDir);
        QDirIterator it(takeDir, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            QString rel = srcRoot.relativeFilePath(it.filePath());
            if (rel.startsWith("cache/")) continue; // rebuildable cache omitted
            QString targetRel = "archive/" + rel;
            if (!SecurityUtils::isSafeArchiveEntryName(targetRel)) continue;

            QFile sf(it.filePath());
            if (!sf.open(QIODevice::ReadOnly)) continue;
            QByteArray raw = sf.readAll();
            sf.close();

            if (rel.endsWith(".json") || rel.endsWith(".jsonl") || rel.endsWith(".md") || rel.endsWith(".txt")) {
                // Re-sanitize text/JSON files to guarantee zero secrets leak into archives!
                raw = redactBytesIfNeeded(raw, options.redactLiterals);
                if (rel.endsWith(".json")) {
                    QJsonDocument d = QJsonDocument::fromJson(raw);
                    if (d.isObject()) raw = QJsonDocument(SecurityUtils::sanitizeJson(d.object())).toJson(QJsonDocument::Indented);
                } else if (rel.endsWith(".jsonl")) {
                    QByteArray sanitizedLines;
                    for (const auto &line : raw.split('\n')) {
                        QByteArray t = line.trimmed();
                        if (t.isEmpty()) continue;
                        QJsonDocument d = QJsonDocument::fromJson(t);
                        if (d.isObject()) {
                            sanitizedLines.append(QJsonDocument(SecurityUtils::sanitizeJson(d.object())).toJson(QJsonDocument::Compact));
                            sanitizedLines.append('\n');
                        }
                    }
                    raw = sanitizedLines;
                }
            }
            if (!recordFile(targetRel, raw)) return res;
        }

        // Thread journal
        QByteArray threadLines;
        for (const auto &m : takeMsgs) {
            if (m.origin == TurnOrigin::TypedLocalNote && !options.includePrivateLocalNotes) continue;
            threadLines.append(QJsonDocument(SecurityUtils::sanitizeJson(m.toJson())).toJson(QJsonDocument::Compact));
            threadLines.append('\n');
        }
        if (!recordFile("thread/messages.jsonl", redactBytesIfNeeded(threadLines, options.redactLiterals))) return res;

        // Sanitized settings (no secrets, no keys, no tokens)
        QJsonObject safeSettings{
            {"exportRateHz", options.exportRateHz},
            {"useSentMicForMix", options.useSentMicForMix},
            {"includePrivateLocalNotes", options.includePrivateLocalNotes},
            {"credentialsIncluded", false}
        };
        if (!recordFile("settings-sanitized.json", QJsonDocument(safeSettings).toJson(QJsonDocument::Indented))) return res;

        QByteArray readme = QString(
            "# Orato v2 Offline Archive\n\n"
            "Take: %1 (%2)\n"
            "Duration: %3\n"
            "Status: %4\n\n"
            "## Files\n"
            "- conversation.wav: normal mix (Mic + Rendered Assistant only; cancelled tails excluded)\n"
            "- me.wav: aligned microphone track (%5 Hz mono PCM16, %6 frames)\n"
            "- assistant-played.wav: aligned rendered assistant track (%5 Hz mono PCM16, %6 frames)\n"
            "- archive/audio/{mic,sent,received,rendered}/: lossless original chunk files\n"
            "- archive/timeline/events.jsonl: monotonic event timeline\n"
            "- archive/review/{cues,feedback}.jsonl: transcript revision history & feedback runs\n"
            "- archive/providers/: sanitized protocol journals (secrets & raw base64 audio stripped)\n"
            "- archive/usage.json: read-only usage snapshot (does not affect spending ledger on import)\n"
            "- thread/messages.jsonl: linked chat messages\n"
            "- checksums.sha256: integrity hashes for all exported files\n"
        ).arg(mf.title, mf.takeId, formatDurationUs(mf.durationUs), mf.status)
         .arg(options.exportRateHz).arg(frames).toUtf8();
        if (!recordFile("README.txt", redactBytesIfNeeded(readme, options.redactLiterals))) return res;

        // Checksums file (excludes checksums.sha256 itself)
        QByteArray checksumLines;
        for (auto it = res.sha256ByRelPath.constBegin(); it != res.sha256ByRelPath.constEnd(); ++it) {
            checksumLines.append(QString("%1  %2\n").arg(it.value(), it.key()).toUtf8());
        }
        if (!recordFile("checksums.sha256", checksumLines)) return res;
    }

    if (options.asZip64) {
        if (options.progressCb) options.progressCb(85, QStringLiteral("Packaging ZIP64 archive…"));
        QString zerr;
        if (!createZip64FromDirectory(outDir, destPath, &zerr)) {
            res.errorMessage = zerr;
            return res;
        }
    }
    if (options.progressCb) options.progressCb(100, QStringLiteral("Export complete."));

    res.ok = true;
    res.outputPath = destPath;
    return res;
}

ExportResult SessionExporter::exportThreadOnly(const QString &sessionDir,
                                               const QString &destDir,
                                               const QString &sessionTitle,
                                               bool includeLocalNotes,
                                               const QStringList &redactLiterals) {
    ExportResult res;
    if (!SecurityUtils::ensurePrivateDir(destDir)) {
        res.errorMessage = QStringLiteral("Failed to create thread export dir.");
        return res;
    }
    ThreadJournal journal(sessionDir);
    journal.load();
    auto msgs = journal.messages();

    QByteArray md = redactBytesIfNeeded(generateChatMarkdown(sessionTitle, msgs, {}, includeLocalNotes), redactLiterals);
    QString err;
    if (!SecurityUtils::writeFileAtomic(destDir + "/chat.md", md, true, &err)) {
        res.errorMessage = err;
        return res;
    }
    res.writtenFiles.append("chat.md");

    QByteArray jsonl;
    for (const auto &m : msgs) {
        if (m.origin == TurnOrigin::TypedLocalNote && !includeLocalNotes) continue;
        jsonl.append(QJsonDocument(SecurityUtils::sanitizeJson(m.toJson())).toJson(QJsonDocument::Compact));
        jsonl.append('\n');
    }
    if (!SecurityUtils::writeFileAtomic(destDir + "/messages.jsonl", redactBytesIfNeeded(jsonl, redactLiterals), true, &err)) {
        res.errorMessage = err;
        return res;
    }
    res.writtenFiles.append("messages.jsonl");
    res.ok = true;
    res.outputPath = destDir;
    return res;
}

// -----------------------------------------------------------------------------
// Minimal pure-C++ ZIP64 STORE writer & safe reader (handles >4 GB cleanly)
// -----------------------------------------------------------------------------
bool SessionExporter::createZip64FromDirectory(const QString &srcDir, const QString &zipPath, QString *errorOut) {
    QFile out(zipPath);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open zip for writing: %1").arg(zipPath);
        return false;
    }

    struct EntryMeta {
        QByteArray name;
        uint32_t crc = 0;
        uint64_t size = 0;
        uint64_t localOffset = 0;
    };
    QList<EntryMeta> entries;
    QDir root(srcDir);
    QDirIterator it(srcDir, QDir::Files, QDirIterator::Subdirectories);

    while (it.hasNext()) {
        QString full = it.next();
        QString rel = root.relativeFilePath(full);
        if (!SecurityUtils::isSafeArchiveEntryName(rel)) continue;
        QFile sf(full);
        if (!sf.open(QIODevice::ReadOnly)) continue;
        QByteArray nameBytes = rel.toUtf8();
        uint64_t size = static_cast<uint64_t>(sf.size());
        uint64_t localOff = static_cast<uint64_t>(out.pos());

        // Compute CRC32 streamingly (memory-bounded!)
        uint32_t crc = 0;
        while (!sf.atEnd()) {
            QByteArray chunk = sf.read(65536);
            crc = SecurityUtils::crc32Update(crc, reinterpret_cast<const uint8_t*>(chunk.constData()), static_cast<size_t>(chunk.size()));
        }
        sf.seek(0);

        // Local file header with ZIP64 extra field
        QByteArray extra;
        extra.resize(20);
        auto *ep = reinterpret_cast<uint8_t*>(extra.data());
        ep[0] = 0x01; ep[1] = 0x00; // ZIP64 tag
        ep[2] = 16;   ep[3] = 0;    // size
        for (int i = 0; i < 8; ++i) {
            ep[4 + i] = uint8_t((size >> (8 * i)) & 0xFF);
            ep[12 + i] = uint8_t((size >> (8 * i)) & 0xFF);
        }

        writeLe32(out, 0x04034b50U);
        writeLe16(out, 45); // version needed 4.5 (ZIP64)
        writeLe16(out, 0);  // flags
        writeLe16(out, 0);  // STORE
        writeLe16(out, 0);  // mod time
        writeLe16(out, 0);  // mod date
        writeLe32(out, crc);
        writeLe32(out, 0xFFFFFFFFU); // ZIP64 sentinel
        writeLe32(out, 0xFFFFFFFFU);
        writeLe16(out, static_cast<uint16_t>(nameBytes.size()));
        writeLe16(out, static_cast<uint16_t>(extra.size()));
        out.write(nameBytes);
        out.write(extra);

        while (!sf.atEnd()) {
            QByteArray chunk = sf.read(65536);
            if (out.write(chunk) != chunk.size()) {
                if (errorOut) *errorOut = QStringLiteral("Write failed while creating ZIP64.");
                return false;
            }
        }
        sf.close();
        entries.append({nameBytes, crc, size, localOff});
    }

    uint64_t cdOffset = static_cast<uint64_t>(out.pos());
    for (const auto &e : entries) {
        QByteArray extra;
        extra.resize(28);
        auto *ep = reinterpret_cast<uint8_t*>(extra.data());
        ep[0] = 0x01; ep[1] = 0x00;
        ep[2] = 24;   ep[3] = 0;
        for (int i = 0; i < 8; ++i) {
            ep[4 + i] = uint8_t((e.size >> (8 * i)) & 0xFF);
            ep[12 + i] = uint8_t((e.size >> (8 * i)) & 0xFF);
            ep[20 + i] = uint8_t((e.localOffset >> (8 * i)) & 0xFF);
        }
        writeLe32(out, 0x02014b50U);
        writeLe16(out, 45);
        writeLe16(out, 45);
        writeLe16(out, 0);
        writeLe16(out, 0);
        writeLe16(out, 0);
        writeLe16(out, 0);
        writeLe32(out, e.crc);
        writeLe32(out, 0xFFFFFFFFU);
        writeLe32(out, 0xFFFFFFFFU);
        writeLe16(out, static_cast<uint16_t>(e.name.size()));
        writeLe16(out, static_cast<uint16_t>(extra.size()));
        writeLe16(out, 0);
        writeLe16(out, 0);
        writeLe16(out, 0);
        writeLe32(out, 0);
        writeLe32(out, 0xFFFFFFFFU);
        out.write(e.name);
        out.write(extra);
    }

    uint64_t cdSize = static_cast<uint64_t>(out.pos()) - cdOffset;
    uint64_t zip64EocdOffset = static_cast<uint64_t>(out.pos());
    // ZIP64 EOCD
    writeLe32(out, 0x06064b50U);
    writeLe64(out, 44);
    writeLe16(out, 45);
    writeLe16(out, 45);
    writeLe32(out, 0);
    writeLe32(out, 0);
    writeLe64(out, static_cast<uint64_t>(entries.size()));
    writeLe64(out, static_cast<uint64_t>(entries.size()));
    writeLe64(out, cdSize);
    writeLe64(out, cdOffset);

    // ZIP64 EOCD Locator
    writeLe32(out, 0x07064b50U);
    writeLe32(out, 0);
    writeLe64(out, zip64EocdOffset);
    writeLe32(out, 1);

    // Standard EOCD
    writeLe32(out, 0x06054b50U);
    writeLe16(out, 0);
    writeLe16(out, 0);
    writeLe16(out, static_cast<uint16_t>(std::min<qsizetype>(entries.size(), 0xFFFF)));
    writeLe16(out, static_cast<uint16_t>(std::min<qsizetype>(entries.size(), 0xFFFF)));
    writeLe32(out, static_cast<uint32_t>(std::min<uint64_t>(cdSize, 0xFFFFFFFFULL)));
    writeLe32(out, static_cast<uint32_t>(std::min<uint64_t>(cdOffset, 0xFFFFFFFFULL)));
    writeLe16(out, 0);
    out.close();
    return true;
}

bool SessionExporter::extractZip64Safely(const QString &zipPath, const QString &destDir, QString *errorOut) {
    QFile f(zipPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open zip: %1").arg(zipPath);
        return false;
    }
    if (!SecurityUtils::ensurePrivateDir(destDir)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create dest dir: %1").arg(destDir);
        return false;
    }

    // Iterate local file headers safely
    while (!f.atEnd()) {
        QByteArray sigBytes = f.read(4);
        if (sigBytes.size() < 4) break;
        uint32_t sig = readLe32(reinterpret_cast<const uint8_t*>(sigBytes.constData()));
        if (sig != 0x04034b50U) break; // reached central directory

        QByteArray hdr = f.read(26);
        if (hdr.size() < 26) {
            if (errorOut) *errorOut = QStringLiteral("Truncated ZIP local header.");
            return false;
        }
        const uint8_t *hp = reinterpret_cast<const uint8_t*>(hdr.constData());
        uint16_t method = readLe16(hp + 4);
        uint32_t expectedCrc = readLe32(hp + 10);
        uint64_t compSize = readLe32(hp + 14);
        uint64_t uncompSize = readLe32(hp + 18);
        uint16_t nameLen = readLe16(hp + 22);
        uint16_t extraLen = readLe16(hp + 24);

        QByteArray nameBytes = f.read(nameLen);
        QByteArray extraBytes = f.read(extraLen);
        QString entryName = QString::fromUtf8(nameBytes);

        // Parse ZIP64 extra field if sentinels present
        int epos = 0;
        while (epos + 4 <= extraBytes.size()) {
            const uint8_t *ep = reinterpret_cast<const uint8_t*>(extraBytes.constData() + epos);
            uint16_t tag = readLe16(ep);
            uint16_t sz = readLe16(ep + 2);
            epos += 4;
            if (tag == 0x0001 && epos + sz <= extraBytes.size()) {
                int p = epos;
                if (uncompSize == 0xFFFFFFFFU && p + 8 <= epos + sz) {
                    uncompSize = readLe64(reinterpret_cast<const uint8_t*>(extraBytes.constData() + p));
                    p += 8;
                }
                if (compSize == 0xFFFFFFFFU && p + 8 <= epos + sz) {
                    compSize = readLe64(reinterpret_cast<const uint8_t*>(extraBytes.constData() + p));
                }
            }
            epos += sz;
        }

        if (!SecurityUtils::isSafeArchiveEntryName(entryName)) {
            if (errorOut) *errorOut = QStringLiteral("Rejected unsafe archive entry path: %1").arg(entryName);
            return false;
        }
        if (method != 0) {
            if (errorOut) *errorOut = QStringLiteral("Unsupported compression method (%1) for %2").arg(method).arg(entryName);
            return false;
        }

        QString outPath = destDir + "/" + entryName;
        if (!SecurityUtils::isSafeRelativePath(destDir, entryName)) {
            if (errorOut) *errorOut = QStringLiteral("Rejected escaping path: %1").arg(entryName);
            return false;
        }
        SecurityUtils::ensurePrivateDir(QFileInfo(outPath).absolutePath());
        QFile out(outPath);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write extracted file: %1").arg(outPath);
            return false;
        }

        uint64_t remaining = compSize;
        uint32_t crc = 0;
        while (remaining > 0) {
            qint64 toRead = static_cast<qint64>(std::min<uint64_t>(remaining, 65536));
            QByteArray chunk = f.read(toRead);
            if (chunk.isEmpty()) {
                if (errorOut) *errorOut = QStringLiteral("Truncated ZIP payload for %1").arg(entryName);
                return false;
            }
            crc = SecurityUtils::crc32Update(crc, reinterpret_cast<const uint8_t*>(chunk.constData()), static_cast<size_t>(chunk.size()));
            out.write(chunk);
            remaining -= static_cast<uint64_t>(chunk.size());
        }
        out.close();
        if (crc != expectedCrc) {
            if (errorOut) *errorOut = QStringLiteral("CRC32 mismatch on extracted file %1").arg(entryName);
            return false;
        }
    }
    return true;
}

// -----------------------------------------------------------------------------
// SessionImporter (Offline reimport under new local IDs; never touches ledger!)
// -----------------------------------------------------------------------------
ImportResult SessionImporter::importArchive(const QString &archivePath,
                                            const QString &sessionsRootDir,
                                            const QString &newTitlePrefix) {
    ImportResult res;
    QString workDir = archivePath;
    bool tempExtract = false;

    if (QFileInfo(archivePath).isFile() && archivePath.endsWith(".zip", Qt::CaseInsensitive)) {
        workDir = sessionsRootDir + "/.import_tmp_" + newId();
        QString zerr;
        if (!SessionExporter::extractZip64Safely(archivePath, workDir, &zerr)) {
            res.errorMessage = zerr;
            QDir(workDir).removeRecursively();
            return res;
        }
        tempExtract = true;
    }

    auto cleanup = [&]() {
        if (tempExtract) QDir(workDir).removeRecursively();
    };

    if (!QDir(workDir).exists()) {
        res.errorMessage = QStringLiteral("Archive directory does not exist: %1").arg(archivePath);
        return res;
    }

    // 1. Validate checksums.sha256 if present & reject ANY escaping paths
    QString checksumPath = workDir + "/checksums.sha256";
    if (QFile::exists(checksumPath)) {
        QFile cf(checksumPath);
        if (cf.open(QIODevice::ReadOnly | QIODevice::Text)) {
            while (!cf.atEnd()) {
                QString line = QString::fromUtf8(cf.readLine()).trimmed();
                if (line.isEmpty()) continue;
                int sep = line.indexOf("  ");
                if (sep < 0) continue;
                QString expectedHash = line.left(sep).trimmed().toLower();
                QString relPath = line.mid(sep + 2).trimmed();
                if (!SecurityUtils::isSafeRelativePath(workDir, relPath)) {
                    res.errorMessage = QStringLiteral("Rejected unsafe path in checksums.sha256: %1").arg(relPath);
                    cleanup();
                    return res;
                }
                QString full = workDir + "/" + relPath;
                if (!QFileInfo::exists(full)) {
                    res.errorMessage = QStringLiteral("Missing file listed in checksums: %1").arg(relPath);
                    cleanup();
                    return res;
                }
                QString actualHash = SecurityUtils::sha256File(full).toLower();
                if (actualHash != expectedHash) {
                    res.errorMessage = QStringLiteral("Checksum mismatch for %1 (expected %2, got %3)")
                                           .arg(relPath, expectedHash, actualHash);
                    cleanup();
                    return res;
                }
                res.verifiedFiles.append(relPath);
            }
        }
    }

    // 2. Scan all files for unsafe symlinks or paths
    QDir root(workDir);
    QDirIterator scanIt(workDir, QDir::Files | QDir::System, QDirIterator::Subdirectories);
    while (scanIt.hasNext()) {
        scanIt.next();
        QString rel = root.relativeFilePath(scanIt.filePath());
        if (!SecurityUtils::isSafeRelativePath(workDir, rel)) {
            res.errorMessage = QStringLiteral("Rejected out-of-folder archive entry: %1").arg(rel);
            cleanup();
            return res;
        }
    }

    // 3. Allocate fresh local session ID, thread ID, and take UUID
    QString newSessionId = "session_imp_" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd_hhmmss") + "_" + newId().left(6);
    QString newTakeUuid = newId("take");
    QString newThreadId = newId("thread");
    QString newSessionDir = sessionsRootDir + "/" + newSessionId;
    QString newTakeDir = newSessionDir + "/conversations/" + newTakeUuid;
    SecurityUtils::ensurePrivateDir(newSessionDir);
    SecurityUtils::ensurePrivateDir(newSessionDir + "/thread");
    SecurityUtils::ensurePrivateDir(newSessionDir + "/tts");
    SecurityUtils::ensurePrivateDir(newSessionDir + "/takes");
    SecurityUtils::ensurePrivateDir(newTakeDir);

    // 4. Copy archive/ subdirectory if FullArchive, else Study files
    QString srcTakeDir = QDir(workDir + "/archive").exists() ? (workDir + "/archive") : workDir;
    QDir srcTakeRoot(srcTakeDir);
    QDirIterator copyIt(srcTakeDir, QDir::Files, QDirIterator::Subdirectories);
    while (copyIt.hasNext()) {
        copyIt.next();
        QString rel = srcTakeRoot.relativeFilePath(copyIt.filePath());
        if (!SecurityUtils::isSafeArchiveEntryName(rel)) continue;
        QString destFile = newTakeDir + "/" + rel;
        SecurityUtils::ensurePrivateDir(QFileInfo(destFile).absolutePath());
        QFile::copy(copyIt.filePath(), destFile);
    }

    // Load manifest and remap IDs
    TakeManifest mf;
    TrackWriter::loadManifest(newTakeDir, mf);
    QString oldTakeId = mf.takeId;
    mf.sessionId = newSessionId;
    mf.takeId = newTakeUuid;
    mf.threadId = newThreadId;
    if (!oldTakeId.isEmpty()) res.takeIdRemap[oldTakeId] = newTakeUuid;

    // Remap cue takeIds preserving all revisions & feedback links
    auto cues = TrackWriter::loadCues(newTakeDir);
    for (auto &c : cues) c.takeId = newTakeUuid;
    auto runs = TrackWriter::loadFeedbackRuns(newTakeDir);
    for (auto &r : runs) {
        r.takeId = newTakeUuid;
        for (auto &it : r.items) it.takeId = newTakeUuid;
    }

    // Save remapped manifest/cues/feedback
    SecurityUtils::writeFileAtomic(newTakeDir + "/manifest.json",
                                   QJsonDocument(mf.toJson()).toJson(QJsonDocument::Indented), true);
    QByteArray cuesOut;
    for (const auto &c : cues) { cuesOut.append(QJsonDocument(c.toJson()).toJson(QJsonDocument::Compact)); cuesOut.append('\n'); }
    if (!cuesOut.isEmpty()) SecurityUtils::writeFileAtomic(newTakeDir + "/review/cues.jsonl", cuesOut, true);
    QByteArray fbOut;
    for (const auto &r : runs) { fbOut.append(QJsonDocument(r.toJson()).toJson(QJsonDocument::Compact)); fbOut.append('\n'); }
    if (!fbOut.isEmpty()) SecurityUtils::writeFileAtomic(newTakeDir + "/review/feedback.jsonl", fbOut, true);

    // Copy & remap thread messages
    QString srcThread = workDir + "/thread/messages.jsonl";
    if (QFile::exists(srcThread)) {
        QFile tf(srcThread);
        if (tf.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QByteArray remapped;
            while (!tf.atEnd()) {
                QByteArray line = tf.readLine().trimmed();
                if (line.isEmpty()) continue;
                QJsonDocument d = QJsonDocument::fromJson(line);
                if (!d.isObject()) continue;
                ThreadMessage m = ThreadMessage::fromJson(d.object());
                m.threadId = newThreadId;
                if (!m.takeId.isEmpty() && m.takeId == oldTakeId) m.takeId = newTakeUuid;
                remapped.append(QJsonDocument(m.toJson()).toJson(QJsonDocument::Compact));
                remapped.append('\n');
            }
            SecurityUtils::writeFileAtomic(newSessionDir + "/thread/messages.jsonl", remapped, true);
        }
    }

    // Copy note.md
    QString noteMd;
    if (QFile::exists(workDir + "/note.md")) {
        QFile nf(workDir + "/note.md");
        if (nf.open(QIODevice::ReadOnly | QIODevice::Text)) noteMd = QString::fromUtf8(nf.readAll());
        SecurityUtils::writeFileAtomic(newSessionDir + "/note.md", noteMd.toUtf8(), true);
    }

    // Build session.json pointing to the new conversation take (no migration of legacy files!)
    SessionData sd;
    sd.id = newSessionId;
    sd.title = (newTitlePrefix.isEmpty() ? QString() : (newTitlePrefix + " ")) +
               (mf.title.isEmpty() ? QStringLiteral("Imported Conversation") : mf.title);
    sd.createdAt = QDateTime::currentDateTime();
    sd.updatedAt = sd.createdAt;
    sd.durationMs = mf.durationUs / 1000;
    sd.noteMarkdown = noteMd;
    sd.threadId = newThreadId;
    sd.threadJournalPath = QStringLiteral("thread/messages.jsonl");

    SessionTake t;
    t.id = newTakeUuid;
    t.name = mf.title.isEmpty() ? QStringLiteral("Conversation Take 1") : mf.title;
    t.createdAt = sd.createdAt;
    t.durationMs = mf.durationUs / 1000;
    t.isConversation = true;
    t.takeUuid = newTakeUuid;
    t.conversationRef = QStringLiteral("conversations/") + newTakeUuid;
    t.threadId = newThreadId;
    TimelineIndex idx;
    idx.loadFromDirectory(newTakeDir);
    t.segments = idx.toLegacySegments();
    sd.takes.append(t);
    sd.segments = t.segments;
    sd.currentTakeIndex = 0;

    SecurityUtils::writeFileAtomic(newSessionDir + "/session.json",
                                   QJsonDocument(sd.toJson()).toJson(QJsonDocument::Indented), true);

    cleanup();
    res.ok = true;
    res.importedSessionId = newSessionId;
    res.importedSessionDir = newSessionDir;
    return res;
}

} // namespace OratoV2
