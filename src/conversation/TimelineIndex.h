#pragma once

#include <QObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QVector>
#include <mutex>
#include "ConversationTypes.h"
#include "TrackWriter.h"
#include "../models/SessionData.h"

namespace OratoV2 {

// Thread-safe session-level thread journal (thread/messages.jsonl)
class ThreadJournal {
public:
    explicit ThreadJournal(const QString &sessionDir);

    bool load();
    bool appendOrUpdate(const ThreadMessage &msg);
    bool saveAll();

    QList<ThreadMessage> messages() const;
    ThreadMessage* findById(const QString &id); // note: returns copy via messageById for thread safety
    bool messageById(const QString &id, ThreadMessage &out) const;
    qint64 nextSequence() const;
    void setThreadId(const QString &threadId) { m_threadId = threadId; }
    QString threadId() const { return m_threadId; }
    QString journalPath() const { return m_journalPath; }

    // Search/filter across messages
    QList<ThreadMessage> search(const QString &query,
                                bool bookmarksOnly = false,
                                const QString &languageFilter = QString(),
                                const QString &tagFilter = QString()) const;

private:
    QString m_sessionDir;
    QString m_journalPath;
    QString m_threadId;
    mutable std::mutex m_mutex;
    QList<ThreadMessage> m_messages;
    qint64 m_maxSeq = 0;
};

// Projects cues, revisions, gaps, epochs, playout intervals, and feedback into unified queries
// and legacy AudioSegment views for WaveformWidget / SentenceListView.
class TimelineIndex : public QObject {
    Q_OBJECT

public:
    explicit TimelineIndex(QObject *parent = nullptr);

    void clear();
    void loadFromDirectory(const QString &takeDir);
    void setManifest(const TakeManifest &manifest);

    // Cue management (revisions never overwrite prior versions!)
    void upsertCue(const TranscriptCue &cue);
    void updateDraftCue(const QString &cueId, SpeakerRole role, TrackKind track,
                        qint64 startUs, qint64 endUs, const QString &draftText,
                        const QString &source, const QString &language = QString(),
                        const QString &epochId = QString(), const QString &responseId = QString());
    void commitFinalCue(const QString &cueId, SpeakerRole role, TrackKind track,
                        qint64 startUs, qint64 endUs, const QString &finalText,
                        const QString &source, double confidence = -1.0,
                        const QString &language = QString(),
                        TimingQuality tq = TimingQuality::AsrEstimate,
                        const QList<WordTiming> &words = {},
                        const QString &epochId = QString(),
                        const QString &responseId = QString());
    // Learner manual edit creates a new revision without erasing recognized wording or audio
    bool addUserEditRevision(const QString &cueId, const QString &newText, int *outRevision = nullptr);
    void markCueInterrupted(const QString &cueId, qint64 playedEndUs, qint64 receivedEndUs,
                            qint64 playedFrames, qint64 receivedFrames);
    void setCueBookmark(const QString &cueId, bool bookmarked);

    QList<TranscriptCue> cues() const;
    bool cueById(const QString &cueId, TranscriptCue &out) const;
    QList<TranscriptCue> cuesOverlapping(qint64 startUs, qint64 endUs) const;
    QList<TranscriptCue> cuesAtTime(qint64 atUs) const;

    // Feedback runs (stored separately; validated strictly against exact quote & revision!)
    static FeedbackItem validateFeedbackItem(const FeedbackItem &item, const TranscriptCue &cue);
    void addFeedbackRun(const FeedbackRun &run);
    QList<FeedbackRun> feedbackRuns() const;
    QList<FeedbackItem> feedbackForCue(const QString &cueId, int revision = -1) const;
    void setFeedbackRetryTake(const QString &feedbackId, const QString &retryTakeId);
    void setFeedbackSyntheticTts(const QString &feedbackId, const QString &ttsPath);

    // Gaps & epochs
    void addGap(const TakeGap &gap);
    QList<TakeGap> gaps() const;
    void addOrUpdateEpoch(const ProviderEpoch &epoch);
    QList<ProviderEpoch> epochs() const;
    void addPlayoutInterval(const PlayoutInterval &interval);
    QList<PlayoutInterval> playoutIntervals() const;

    // Provider offset mapping (provider sent ms -> local monotonic take us)
    void registerProviderMapping(const QString &epochId, qint64 providerOffsetMs, qint64 localStartUs, qint64 localEndUs);
    qint64 mapProviderTimeToTakeUs(const QString &epochId, qint64 providerMs) const;

    // Legacy projection for existing UI widgets
    QList<AudioSegment> toLegacySegments() const;
    qint64 durationUs() const;

    // Persistence helpers
    void persistToWriter(TrackWriter *writer) const;

signals:
    void cueUpdated(const TranscriptCue &cue);
    void feedbackAdded(const FeedbackRun &run);
    void indexChanged();

private:
    struct MappingRange {
        qint64 providerStartMs = 0;
        qint64 localStartUs = 0;
        qint64 localEndUs = 0;
    };

    mutable std::mutex m_mutex;
    TakeManifest m_manifest;
    QList<TranscriptCue> m_cues;
    QList<FeedbackRun> m_feedbackRuns;
    QMap<QString, QList<MappingRange>> m_providerMappings;
    QString m_takeId;
};

} // namespace OratoV2
