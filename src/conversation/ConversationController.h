#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QDateTime>
#include <atomic>
#include <memory>
#include "ConversationTypes.h"
#include "TrackWriter.h"
#include "AudioFanout.h"
#include "TimelineIndex.h"
#include "PlayoutTracker.h"
#include "BudgetController.h"
#include "ResourceMonitor.h"
#include "ConversationPlayer.h"

namespace OratoV2 {

class SophonClient;
class SonioxClient;
class OpenRouterClient;

struct ResumeSelection {
    bool localRecording = false;
    bool sophonVoice = false;
    bool sonioxCaptions = false;
    bool openRouterTextOnly = false;
    bool allowAutoRenewalForRun = false;
    bool sendContinuitySummary = false;
    QString continuitySummaryText;
    int timeLimitMinutes = 0;         // 0 = no minute timer (unless stopTime set)
    QDateTime stopTimeUtc;            // invalid = unset
    int idleTimeoutSeconds = 120;     // 0 = disabled
    bool keepRecordingOnBudgetCutoff = false;
    bool allowReconnectThisRun = false;
};

struct ConversationSettings {
    QString sophonEndpoint = QStringLiteral("wss://api.adventists.ai/sophon/v1/realtime?model=sophon-realtime-v2");
    QString sophonModel = QStringLiteral("sophon-realtime-v2");
    QString sophonVoice = QStringLiteral("default");
    QString sophonInstructions = QStringLiteral("You are a friendly, patient language conversation partner.");
    QString sonioxEndpoint = QStringLiteral("wss://stt-rt.soniox.com/transcribe-websocket");
    QString sonioxModel = QStringLiteral("stt-rt-v6");
    QStringList sonioxLanguageHints = {QStringLiteral("de"), QStringLiteral("en"), QStringLiteral("vi")};
    QStringList sonioxVocabulary;
    QString openRouterEndpoint = QStringLiteral("https://openrouter.ai/api/v1/chat/completions");
    QString openRouterModel = QStringLiteral("deepseek/deepseek-v4.1-flash-1214");
    bool openRouterRequireZdr = true;
    bool openRouterDenyDataCollection = true;
    int openRouterMaxOutputTokens = 600;
    QString defaultLanguage = QStringLiteral("de");
    bool pauseOnLockOrSuspend = true;
};

enum class SessionRunState {
    IdleReview,     // Mic off, cloud off, $0/h
    Live,           // Active local recording and/or cloud services
    Closing,        // Stop initiated; awaiting remote close acknowledgements
    Paused,         // Manually or timer/budget paused; take & thread open
    Sealed          // End & save complete; read/replay only
};

QString toString(SessionRunState st);

// Central owner of a Conversation take, its monotonic clock, run-generation fencing,
// all 7 stop/resume actions, budget/timer cutoffs, and local/cloud fanout.
// Tests and UI drive the EXACT same controller!
class ConversationController : public QObject {
    Q_OBJECT

public:
    explicit ConversationController(BudgetController *budget,
                                    ResourceMonitor *resources,
                                    IClock *clock = nullptr,
                                    QObject *parent = nullptr);
    ~ConversationController() override;

    // Open or create a conversation take directory (does NOT start mic or cloud!)
    bool openTake(const QString &sessionDir,
                  const QString &takeDir,
                  const QString &sessionId,
                  const QString &takeId,
                  const QString &threadId,
                  const QString &title = QString(),
                  bool recoverIfNeeded = true);
    void closeTake();

    bool isTakeOpen() const { return m_takeOpen; }
    QString sessionDirectory() const { return m_sessionDir; }
    QString takeDirectory() const { return m_takeDir; }
    QString sessionId() const { return m_sessionId; }
    QString takeId() const { return m_takeId; }
    QString threadId() const { return m_threadId; }
    QString title() const { return m_title; }

    // Subsystems (owned by controller)
    TrackWriter* writer() const { return m_writer.get(); }
    AudioFanout* fanout() const { return m_fanout.get(); }
    TimelineIndex* timeline() const { return m_timeline.get(); }
    PlayoutTracker* playout() const { return m_playout.get(); }
    ThreadJournal* journal() const { return m_journal.get(); }
    ConversationPlayer* player() const { return m_player.get(); }
    BudgetController* budget() const { return m_budget; }
    ResourceMonitor* resources() const { return m_resources; }
    IClock* clock() const { return m_clock; }

    // Settings
    void setSettings(const ConversationSettings &settings) { m_settings = settings; }
    ConversationSettings settings() const { return m_settings; }

    // State getters (watched by SessionControlBar across ALL views!)
    SessionRunState runState() const { return m_runState; }
    quint64 runGeneration() const { return m_runGeneration.load(); }
    bool isMicActive() const { return m_micActive; }
    bool isMicMuted() const { return m_micMuted; }
    bool isMutedStillBillable() const { return m_micMuted && m_voiceConnected; }
    bool isRecordingLocally() const { return m_localRecordingActive; }
    bool isVoiceConnected() const { return m_voiceConnected; }
    bool isCaptionsConnected() const { return m_captionsConnected; }
    bool isTextStreaming() const { return m_textStreaming; }
    bool captionsVisible() const { return m_captionsVisible; }
    void setCaptionsVisible(bool visible); // UI display only — ZERO billing effect!

    bool hasPendingCharges() const { return m_hasPendingCharges; }
    qint64 activeRunElapsedSeconds() const;
    qint64 remainingTimerSeconds() const; // -1 if no timer active
    QList<ServiceKind> activeServices() const;
    QString statusSummaryText() const;

    // Explicit user actions (§3.2 — all safe to call repeatedly, STOP always wins!)
    bool startWithSelection(const ResumeSelection &selection, QString *errorOut = nullptr);
    void stopReply();
    void setMicMuted(bool muted);
    void turnVoiceOff(const QString &reason = QStringLiteral("user_voice_off"));
    void turnCaptionsOff(const QString &reason = QStringLiteral("user_captions_off"));
    void stopCloud(const QString &reason = QStringLiteral("user_stop_cloud"));
    void pauseAll(const QString &reason = QStringLiteral("user_pause_all"));
    void endAndSave();
    void onSystemLockOrSuspend();

    // Thread / Chat actions
    ThreadMessage addLocalNote(const QString &text, qint64 linkedAtUs = -1, const QString &linkedCueId = QString());
    void toggleMessageBookmark(const QString &messageId);
    bool editCueText(const QString &cueId, const QString &newText);
    bool canPlaySavedAudioIntoLiveMic() const { return !m_voiceConnected && !m_micActive; }

    // Audio ingress (from AudioRecorder or synthetic test injection)
    void onRawMicBlock(const QByteArray &pcmBytes, const AudioFormatSpec &format, qint64 monoUs = -1);

    // Provider callback hooks (fenced strictly by runGeneration!)
    bool onAssistantAudioChunk(quint64 callbackRunGen,
                               const QString &responseId,
                               const QString &epochId,
                               const QByteArray &pcmBytes,
                               const AudioFormatSpec &format,
                               qint64 receivedAtUs,
                               int seq = 0);
    void onAssistantCancel(quint64 callbackRunGen,
                           const QString &responseId,
                           qint64 sinkConsumedFramesAtNativeRate,
                           bool uncertain = false);
    void onDraftCaption(quint64 callbackRunGen,
                        const QString &cueId,
                        SpeakerRole role,
                        qint64 startUs,
                        qint64 endUs,
                        const QString &text,
                        const QString &source,
                        const QString &language = QString(),
                        const QString &epochId = QString(),
                        const QString &responseId = QString());
    void onFinalCaption(quint64 callbackRunGen,
                        const QString &cueId,
                        SpeakerRole role,
                        qint64 startUs,
                        qint64 endUs,
                        const QString &text,
                        const QString &source,
                        double confidence = -1.0,
                        const QString &language = QString(),
                        TimingQuality tq = TimingQuality::AsrEstimate,
                        const QList<WordTiming> &words = {},
                        const QString &epochId = QString(),
                        const QString &responseId = QString());
    void onTextStreamStarted(quint64 callbackRunGen, const QString &messageId, const QString &model, const QStringList &contextIds);
    void onTextStreamDelta(quint64 callbackRunGen, const QString &messageId, const QString &delta);
    void onTextStreamFinished(quint64 callbackRunGen, const QString &messageId, bool interrupted, const QString &error = QString());

    // Simulate remote close acks (transitions Closing -> Paused)
    void notifyRemoteServiceClosed(ServiceKind service);
    void notifyQueuedRetryReceived(quint64 retryRunGen, ServiceKind service);

    // Tick method (callable deterministically by tests using FakeClock!)
    void tickWatchdog();

    // Load deterministic 60s overlap/interruption fixture through the REAL production pipeline!
    bool loadSyntheticOverlapFixture(const QString &micWavPath,
                                     const QString &receivedWavPath,
                                     const QString &scenarioJsonPath,
                                     QString *errorOut = nullptr);

    // Attach optional cloud adapters (behind ORATO_ENABLE_CLOUD)
    void setVoiceAdapter(SophonClient *voice) { m_voiceAdapter = voice; }
    void setCaptionsAdapter(SonioxClient *captions) { m_captionsAdapter = captions; }
    void setTextAdapter(OpenRouterClient *text) { m_textAdapter = text; }

signals:
    void stateChanged();
    void messageAddedOrUpdated(const ThreadMessage &msg);
    void cuesUpdated();
    void warningBanner(const QString &text);
    void stopAllAdaptersRequested(const QString &reason);
    void stopVoiceAdapterRequested(const QString &reason);
    void stopCaptionsAdapterRequested(const QString &reason);
    void cancelReplyAdapterRequested(const QString &responseId);
    void cancelTextAdapterRequested();
    void diskErrorStopped(const QString &message);
    void lateCallbackFenced(quint64 callbackRunGen, const QString &kind);

private:
    void recordEvent(const QString &type, const QJsonObject &payload = {}, const QString &cueId = QString(), const QString &responseId = QString(), const QString &epochId = QString());
    void syncCueToJournal(const TranscriptCue &cue);
    void closeGapIfOpen(const QString &gapId, qint64 endUs);
    void checkClosingComplete();
    qint64 currentTakeUs() const;

    BudgetController *m_budget = nullptr;
    ResourceMonitor *m_resources = nullptr;
    IClock *m_clock = nullptr;
    SystemClock m_defaultClock;

    std::unique_ptr<TrackWriter> m_writer;
    std::unique_ptr<AudioFanout> m_fanout;
    std::unique_ptr<TimelineIndex> m_timeline;
    std::unique_ptr<PlayoutTracker> m_playout;
    std::unique_ptr<ThreadJournal> m_journal;
    std::unique_ptr<ConversationPlayer> m_player;

    SophonClient *m_voiceAdapter = nullptr;
    SonioxClient *m_captionsAdapter = nullptr;
    OpenRouterClient *m_textAdapter = nullptr;

    ConversationSettings m_settings;
    bool m_takeOpen = false;
    QString m_sessionDir;
    QString m_takeDir;
    QString m_sessionId;
    QString m_takeId;
    QString m_threadId;
    QString m_title;

    SessionRunState m_runState = SessionRunState::IdleReview;
    std::atomic<quint64> m_runGeneration{1};
    bool m_micActive = false;
    bool m_micMuted = false;
    bool m_localRecordingActive = false;
    bool m_voiceConnected = false;
    bool m_captionsConnected = false;
    bool m_textStreaming = false;
    bool m_captionsVisible = true;
    bool m_hasPendingCharges = false;
    bool m_allowAutoRenewal = false;
    bool m_allowReconnect = false;
    bool m_keepLocalOnBudgetCutoff = false;

    bool m_waitingVoiceClose = false;
    bool m_waitingCaptionsClose = false;
    bool m_waitingTextClose = false;

    QString m_activeVoiceEpochId;
    QString m_activeCaptionsEpochId;
    QString m_activeVoiceReservationId;
    QString m_activeCaptionsReservationId;
    QString m_activeResponseId;
    QString m_activeTextMessageId;
    QString m_openPauseGapId;
    QString m_openMuteGapId;

    qint64 m_takeOriginMonoUs = 0;
    qint64 m_runStartMonoUs = 0;
    qint64 m_accumulatedLiveSec = 0;
    qint64 m_timeLimitSec = 0;
    QDateTime m_stopTimeUtc;
    qint64 m_lastActivityMonoUs = 0;
    int m_idleTimeoutSec = 0;

    QTimer m_watchdogTimer;
};

} // namespace OratoV2
