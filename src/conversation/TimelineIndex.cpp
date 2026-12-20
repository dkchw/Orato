#include "TimelineIndex.h"
#include "SecurityUtils.h"
#include "../models/SessionData.h"
#include <QFile>
#include <QJsonDocument>
#include <QDateTime>
#include <algorithm>

namespace OratoV2 {

// -----------------------------------------------------------------------------
// ThreadJournal
// -----------------------------------------------------------------------------
ThreadJournal::ThreadJournal(const QString &sessionDir)
    : m_sessionDir(sessionDir)
    , m_journalPath(sessionDir + "/thread/messages.jsonl") {
    SecurityUtils::ensurePrivateDir(sessionDir + "/thread");
}

bool ThreadJournal::load() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_messages.clear();
    m_maxSeq = 0;
    QFile f(m_journalPath);
    if (!f.exists()) return true;
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return false;

    QMap<QString, int> indexById;
    while (!f.atEnd()) {
        QByteArray line = f.readLine().trimmed();
        if (line.isEmpty()) continue;
        QJsonParseError err;
        QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject()) continue;
        ThreadMessage msg = ThreadMessage::fromJson(doc.object());
        if (msg.id.isEmpty()) continue;
        if (m_threadId.isEmpty() && !msg.threadId.isEmpty()) m_threadId = msg.threadId;
        if (msg.sequence > m_maxSeq) m_maxSeq = msg.sequence;
        auto it = indexById.constFind(msg.id);
        if (it != indexById.constEnd()) {
            // Replay-latest-state semantics in append-only journal
            m_messages[it.value()] = msg;
        } else {
            indexById[msg.id] = m_messages.size();
            m_messages.append(msg);
        }
    }
    std::sort(m_messages.begin(), m_messages.end(), [](const ThreadMessage &a, const ThreadMessage &b) {
        return a.sequence < b.sequence;
    });
    return true;
}

bool ThreadJournal::appendOrUpdate(const ThreadMessage &msg) {
    ThreadMessage copy = msg;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (copy.id.isEmpty()) copy.id = newId("msg");
        if (copy.threadId.isEmpty()) {
            if (m_threadId.isEmpty()) m_threadId = newId("thread");
            copy.threadId = m_threadId;
        }
        if (copy.createdAtUtc.isEmpty()) {
            copy.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        }
        bool found = false;
        for (auto &existing : m_messages) {
            if (existing.id == copy.id) {
                if (copy.sequence <= 0) copy.sequence = existing.sequence;
                existing = copy;
                found = true;
                break;
            }
        }
        if (!found) {
            if (copy.sequence <= 0) copy.sequence = ++m_maxSeq;
            else if (copy.sequence > m_maxSeq) m_maxSeq = copy.sequence;
            m_messages.append(copy);
        }
    }
    QByteArray line = QJsonDocument(copy.toJson()).toJson(QJsonDocument::Compact);
    return SecurityUtils::appendLineDurable(m_journalPath, line, true, false);
}

bool ThreadJournal::saveAll() {
    QByteArray out;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto &m : m_messages) {
            out.append(QJsonDocument(m.toJson()).toJson(QJsonDocument::Compact));
            out.append('\n');
        }
    }
    return SecurityUtils::writeFileAtomic(m_journalPath, out, true);
}

QList<ThreadMessage> ThreadJournal::messages() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_messages;
}

bool ThreadJournal::messageById(const QString &id, ThreadMessage &out) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto &m : m_messages) {
        if (m.id == id) {
            out = m;
            return true;
        }
    }
    return false;
}

qint64 ThreadJournal::nextSequence() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_maxSeq + 1;
}

QList<ThreadMessage> ThreadJournal::search(const QString &query,
                                           bool bookmarksOnly,
                                           const QString &languageFilter,
                                           const QString &tagFilter) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<ThreadMessage> res;
    const QString q = query.trimmed().toLower();
    const QString lf = languageFilter.trimmed().toLower();
    const QString tf = tagFilter.trimmed().toUpper();
    for (const auto &m : m_messages) {
        if (bookmarksOnly && !m.bookmarked) continue;
        if (!lf.isEmpty() && lf != "all" && m.language.toLower() != lf) continue;
        if (!tf.isEmpty() && tf != "ALL" && !m.tags.contains(tf)) continue;
        if (!q.isEmpty() && !m.text.toLower().contains(q) && !m.source.toLower().contains(q)) continue;
        res.append(m);
    }
    return res;
}

// -----------------------------------------------------------------------------
// TimelineIndex
// -----------------------------------------------------------------------------
TimelineIndex::TimelineIndex(QObject *parent)
    : QObject(parent) {}

void TimelineIndex::clear() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_manifest = TakeManifest();
    m_cues.clear();
    m_feedbackRuns.clear();
    m_providerMappings.clear();
    m_takeId.clear();
    emit indexChanged();
}

void TimelineIndex::loadFromDirectory(const QString &takeDir) {
    TakeManifest mf;
    TrackWriter::loadManifest(takeDir, mf);
    auto cues = TrackWriter::loadCues(takeDir);
    auto runs = TrackWriter::loadFeedbackRuns(takeDir);

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_manifest = mf;
        m_takeId = mf.takeId;
        m_cues = cues;
        m_feedbackRuns = runs;
    }
    emit indexChanged();
}

void TimelineIndex::setManifest(const TakeManifest &manifest) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_manifest = manifest;
        m_takeId = manifest.takeId;
    }
    emit indexChanged();
}

void TimelineIndex::upsertCue(const TranscriptCue &cue) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        bool found = false;
        for (auto &c : m_cues) {
            if (c.cueId == cue.cueId) {
                c = cue;
                found = true;
                break;
            }
        }
        if (!found) {
            m_cues.append(cue);
            std::sort(m_cues.begin(), m_cues.end(), [](const TranscriptCue &a, const TranscriptCue &b) {
                return a.startUs < b.startUs;
            });
        }
    }
    emit cueUpdated(cue);
    emit indexChanged();
}

void TimelineIndex::updateDraftCue(const QString &cueId, SpeakerRole role, TrackKind track,
                                   qint64 startUs, qint64 endUs, const QString &draftText,
                                   const QString &source, const QString &language,
                                   const QString &epochId, const QString &responseId) {
    TranscriptCue snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        TranscriptCue *target = nullptr;
        for (auto &c : m_cues) {
            if (c.cueId == cueId) {
                target = &c;
                break;
            }
        }
        if (!target) {
            TranscriptCue nc;
            nc.cueId = cueId;
            nc.takeId = m_takeId;
            nc.role = role;
            nc.track = track;
            nc.startUs = startUs;
            nc.endUs = std::max(startUs, endUs);
            nc.isFinal = false;
            nc.language = language;
            nc.epochId = epochId;
            nc.responseId = responseId;
            nc.currentRevision = 0;
            CueRevision rev;
            rev.revision = 0;
            rev.text = draftText;
            rev.source = source;
            rev.language = language;
            rev.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            nc.revisions.append(rev);
            m_cues.append(nc);
            snapshot = nc;
        } else {
            // Update provisional draft in place without losing finalized revisions
            target->startUs = std::min(target->startUs, startUs);
            target->endUs = std::max(target->endUs, endUs);
            if (!target->isFinal) {
                if (target->revisions.isEmpty()) {
                    CueRevision rev;
                    rev.revision = 0;
                    target->revisions.append(rev);
                }
                target->revisions[0].revision = 0;
                target->revisions[0].text = draftText;
                target->revisions[0].source = source;
                if (!language.isEmpty()) target->revisions[0].language = language;
                target->revisions[0].createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            }
            snapshot = *target;
        }
    }
    emit cueUpdated(snapshot);
    emit indexChanged();
}

void TimelineIndex::commitFinalCue(const QString &cueId, SpeakerRole role, TrackKind track,
                                   qint64 startUs, qint64 endUs, const QString &finalText,
                                   const QString &source, double confidence,
                                   const QString &language, TimingQuality tq,
                                   const QList<WordTiming> &words,
                                   const QString &epochId, const QString &responseId) {
    TranscriptCue snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        TranscriptCue *target = nullptr;
        for (auto &c : m_cues) {
            if (c.cueId == cueId) {
                target = &c;
                break;
            }
        }
        if (!target) {
            TranscriptCue nc;
            nc.cueId = cueId;
            nc.takeId = m_takeId;
            nc.role = role;
            nc.track = track;
            nc.startUs = startUs;
            nc.endUs = std::max(startUs, endUs);
            nc.timingQuality = tq;
            nc.language = language;
            nc.epochId = epochId;
            nc.responseId = responseId;
            nc.isFinal = true;
            nc.isMissingCaption = finalText.trimmed().isEmpty();
            nc.currentRevision = 1;
            CueRevision rev;
            rev.revision = 1;
            rev.text = finalText;
            rev.source = source;
            rev.confidence = confidence;
            rev.language = language;
            rev.timingQuality = tq;
            rev.words = words;
            rev.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
            nc.revisions.append(rev);
            m_cues.append(nc);
            std::sort(m_cues.begin(), m_cues.end(), [](const TranscriptCue &a, const TranscriptCue &b) {
                return a.startUs < b.startUs;
            });
            snapshot = nc;
        } else {
            // Do not duplicate if identical final text already committed
            if (target->isFinal && target->currentText() == finalText) {
                snapshot = *target;
            } else {
                const bool wasFinal = target->isFinal;
                target->startUs = startUs;
                target->endUs = std::max(startUs, endUs);
                target->timingQuality = tq;
                target->isFinal = true;
                target->isMissingCaption = finalText.trimmed().isEmpty();
                if (!language.isEmpty()) target->language = language;
                // Keep provisional draft (rev 0) intact in history; commit first finalized text as rev 1!
                if (target->revisions.size() == 1 && !target->revisions[0].text.isEmpty() && target->revisions[0].text != finalText) {
                    CueRevision rev;
                    rev.revision = wasFinal ? (target->revisions.last().revision + 1) : 1;
                    rev.text = finalText;
                    rev.source = source;
                    rev.confidence = confidence;
                    rev.language = language;
                    rev.timingQuality = tq;
                    rev.words = words;
                    rev.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
                    target->revisions.append(rev);
                    target->currentRevision = rev.revision;
                } else {
                    CueRevision rev;
                    rev.revision = 1;
                    rev.text = finalText;
                    rev.source = source;
                    rev.confidence = confidence;
                    rev.language = language;
                    rev.timingQuality = tq;
                    rev.words = words;
                    rev.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
                    target->revisions = {rev};
                    target->currentRevision = 1;
                }
                snapshot = *target;
            }
        }
    }
    emit cueUpdated(snapshot);
    emit indexChanged();
}

bool TimelineIndex::addUserEditRevision(const QString &cueId, const QString &newText, int *outRevision) {
    TranscriptCue snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        TranscriptCue *target = nullptr;
        for (auto &c : m_cues) {
            if (c.cueId == cueId) {
                target = &c;
                break;
            }
        }
        if (!target) return false;
        int nextRev = 1;
        for (const auto &r : target->revisions) {
            if (r.revision >= nextRev) nextRev = r.revision + 1;
        }
        CueRevision rev;
        rev.revision = nextRev;
        rev.text = newText;
        rev.source = QStringLiteral("user_edit");
        rev.language = target->language;
        rev.timingQuality = target->timingQuality;
        rev.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        target->revisions.append(rev);
        target->currentRevision = nextRev;
        target->isMissingCaption = newText.trimmed().isEmpty();
        if (outRevision) *outRevision = nextRev;
        snapshot = *target;
    }
    emit cueUpdated(snapshot);
    emit indexChanged();
    return true;
}

void TimelineIndex::markCueInterrupted(const QString &cueId, qint64 playedEndUs, qint64 receivedEndUs,
                                       qint64 playedFrames, qint64 receivedFrames) {
    TranscriptCue snapshot;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto &c : m_cues) {
            if (c.cueId == cueId) {
                c.interrupted = true;
                c.playedEndUs = playedEndUs;
                c.receivedEndUs = receivedEndUs;
                c.playedFrames = playedFrames;
                c.receivedFrames = receivedFrames;
                c.endUs = playedEndUs; // Rendered timeline ends at playedEndUs!
                snapshot = c;
                found = true;
                break;
            }
        }
    }
    if (found) {
        emit cueUpdated(snapshot);
        emit indexChanged();
    }
}

void TimelineIndex::setCueBookmark(const QString &cueId, bool bookmarked) {
    TranscriptCue snapshot;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto &c : m_cues) {
            if (c.cueId == cueId) {
                c.bookmarked = bookmarked;
                snapshot = c;
                found = true;
                break;
            }
        }
    }
    if (found) {
        emit cueUpdated(snapshot);
        emit indexChanged();
    }
}

QList<TranscriptCue> TimelineIndex::cues() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cues;
}

bool TimelineIndex::cueById(const QString &cueId, TranscriptCue &out) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto &c : m_cues) {
        if (c.cueId == cueId) {
            out = c;
            return true;
        }
    }
    return false;
}

QList<TranscriptCue> TimelineIndex::cuesOverlapping(qint64 startUs, qint64 endUs) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<TranscriptCue> out;
    for (const auto &c : m_cues) {
        if (intervalsOverlap(c.startUs, c.endUs, startUs, endUs)) {
            out.append(c);
        }
    }
    return out;
}

QList<TranscriptCue> TimelineIndex::cuesAtTime(qint64 atUs) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<TranscriptCue> out;
    for (const auto &c : m_cues) {
        if (atUs >= c.startUs && atUs < c.endUs) {
            out.append(c);
        }
    }
    return out;
}

FeedbackItem TimelineIndex::validateFeedbackItem(const FeedbackItem &item, const TranscriptCue &cue) {
    FeedbackItem out = item;
    if (out.cueId != cue.cueId) {
        out.validated = false;
        out.validationError = QStringLiteral("Mismatched cueId: expected %1, got %2").arg(cue.cueId, out.cueId);
        return out;
    }
    const CueRevision *rev = cue.revisionByNumber(out.revision);
    if (!rev) {
        out.validated = false;
        out.validationError = QStringLiteral("Revision %1 not found on cue %2").arg(out.revision).arg(cue.cueId);
        return out;
    }
    if (out.quote.isEmpty() || !rev->text.contains(out.quote)) {
        out.validated = false;
        out.validationError = QStringLiteral("Quote '%1' does not appear verbatim in revision %2").arg(out.quote).arg(out.revision);
        return out;
    }
    // Low-confidence recognition becomes CheckRecording, not a counted grammar mistake
    if (rev->confidence >= 0.0 && rev->confidence < 0.55) {
        out.category = FeedbackCategory::CheckRecording;
        out.mandatory = false;
    }
    // Never grade pronunciation from text alone
    const QString lowerReason = out.reason.toLower();
    if (lowerReason.contains("pronunciation score") || lowerReason.contains("mispronounced phoneme") ||
        lowerReason.contains("intonation score")) {
        out.validated = false;
        out.validationError = QStringLiteral("Text-only feedback cannot grade pronunciation, stress, or intonation.");
        return out;
    }
    out.validated = true;
    out.validationError.clear();
    return out;
}

void TimelineIndex::addFeedbackRun(const FeedbackRun &run) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        FeedbackRun validatedRun = run;
        // Deduplicate by runId
        for (const auto &existing : m_feedbackRuns) {
            if (existing.runId == run.runId) return;
        }
        // Validate every item against exact stored cue & revision
        for (auto &item : validatedRun.items) {
            bool matchedCue = false;
            for (const auto &cue : m_cues) {
                if (cue.cueId == item.cueId && (item.takeId.isEmpty() || item.takeId == cue.takeId)) {
                    item = validateFeedbackItem(item, cue);
                    matchedCue = true;
                    break;
                }
            }
            if (!matchedCue) {
                item.validated = false;
                item.validationError = QStringLiteral("Unknown cueId %1").arg(item.cueId);
            }
        }
        m_feedbackRuns.append(validatedRun);
    }
    emit feedbackAdded(run);
    emit indexChanged();
}

QList<FeedbackRun> TimelineIndex::feedbackRuns() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_feedbackRuns;
}

QList<FeedbackItem> TimelineIndex::feedbackForCue(const QString &cueId, int revision) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<FeedbackItem> out;
    for (const auto &run : m_feedbackRuns) {
        for (const auto &item : run.items) {
            if (item.cueId == cueId && (revision < 0 || item.revision == revision)) {
                out.append(item);
            }
        }
    }
    return out;
}

void TimelineIndex::setFeedbackRetryTake(const QString &feedbackId, const QString &retryTakeId) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto &run : m_feedbackRuns) {
        for (auto &item : run.items) {
            if (item.id == feedbackId) {
                item.retryTakeId = retryTakeId;
                return;
            }
        }
    }
}

void TimelineIndex::setFeedbackSyntheticTts(const QString &feedbackId, const QString &ttsPath) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto &run : m_feedbackRuns) {
        for (auto &item : run.items) {
            if (item.id == feedbackId) {
                item.syntheticTtsPath = ttsPath;
                return;
            }
        }
    }
}

void TimelineIndex::addGap(const TakeGap &gap) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_manifest.gaps.append(gap);
    emit indexChanged();
}

QList<TakeGap> TimelineIndex::gaps() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_manifest.gaps;
}

void TimelineIndex::addOrUpdateEpoch(const ProviderEpoch &epoch) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto &e : m_manifest.epochs) {
        if (e.epochId == epoch.epochId) {
            e = epoch;
            return;
        }
    }
    m_manifest.epochs.append(epoch);
}

QList<ProviderEpoch> TimelineIndex::epochs() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_manifest.epochs;
}

void TimelineIndex::addPlayoutInterval(const PlayoutInterval &interval) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_manifest.playoutIntervals.append(interval);
}

QList<PlayoutInterval> TimelineIndex::playoutIntervals() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_manifest.playoutIntervals;
}

void TimelineIndex::registerProviderMapping(const QString &epochId, qint64 providerOffsetMs, qint64 localStartUs, qint64 localEndUs) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_providerMappings[epochId].append({providerOffsetMs, localStartUs, localEndUs});
}

qint64 TimelineIndex::mapProviderTimeToTakeUs(const QString &epochId, qint64 providerMs) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_providerMappings.constFind(epochId);
    if (it == m_providerMappings.constEnd() || it.value().isEmpty()) {
        return providerMs * 1000LL;
    }
    const auto &list = it.value();
    // Use latest mapping whose providerStartMs <= providerMs
    const MappingRange *best = &list.first();
    for (const auto &m : list) {
        if (m.providerStartMs <= providerMs) best = &m;
        else break;
    }
    return best->localStartUs + (providerMs - best->providerStartMs) * 1000LL;
}

QList<AudioSegment> TimelineIndex::toLegacySegments() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    QList<AudioSegment> out;
    int idx = 1;
    for (const auto &c : m_cues) {
        AudioSegment seg;
        seg.id = idx++;
        seg.startMs = c.startUs / 1000;
        seg.endMs = c.endUs / 1000;
        seg.text = c.isMissingCaption ? QStringLiteral("(No caption — audio available)") : c.currentText();
        seg.cueId = c.cueId;
        seg.track = toString(c.track);
        seg.role = toString(c.role);
        seg.timingQuality = toString(c.timingQuality);
        seg.revision = c.currentRevision;
        out.append(seg);
    }
    return out;
}

qint64 TimelineIndex::durationUs() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    qint64 d = m_manifest.durationUs;
    for (const auto &c : m_cues) {
        if (c.endUs > d) d = c.endUs;
    }
    return d;
}

void TimelineIndex::persistToWriter(TrackWriter *writer) const {
    if (!writer) return;
    QList<TranscriptCue> cuesCopy;
    QList<FeedbackRun> runsCopy;
    QList<TakeGap> gapsCopy;
    QList<ProviderEpoch> epochsCopy;
    QList<PlayoutInterval> playoutCopy;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        cuesCopy = m_cues;
        runsCopy = m_feedbackRuns;
        gapsCopy = m_manifest.gaps;
        epochsCopy = m_manifest.epochs;
        playoutCopy = m_manifest.playoutIntervals;
    }
    writer->updateManifestMetadata([&](TakeManifest &m) {
        m.gaps = gapsCopy;
        m.epochs = epochsCopy;
        m.playoutIntervals = playoutCopy;
    });
    writer->saveCues(cuesCopy);
    writer->saveFeedbackRuns(runsCopy);
}

} // namespace OratoV2
