#pragma once

#include <QString>
#include <QStringList>
#include <QList>
#include <QMap>
#include <QJsonObject>
#include <QJsonArray>
#include <QDateTime>
#include <QDate>
#include <QTime>
#include <QTimeZone>
#include <QUuid>
#include <cstdint>
#include <atomic>
#include <mutex>

namespace OratoV2 {

constexpr int kManifestSchemaVersion = 1;
constexpr int kThreadSchemaVersion = 1;
constexpr int kEventSchemaVersion = 1;
constexpr int kLedgerSchemaVersion = 1;

// Generate stable UUID string without braces
inline QString newId(const QString &prefix = QString()) {
    QString u = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return prefix.isEmpty() ? u : (prefix + "-" + u);
}

// Half-open interval [startUs, endUs) helper
inline bool intervalsOverlap(qint64 aStart, qint64 aEnd, qint64 bStart, qint64 bEnd) {
    return aStart < bEnd && bStart < aEnd;
}

inline QString formatDurationUs(qint64 us, bool showMillis = true) {
    if (us < 0) us = 0;
    qint64 totalMs = us / 1000;
    qint64 hours = totalMs / 3600000;
    qint64 mins = (totalMs % 3600000) / 60000;
    qint64 secs = (totalMs % 60000) / 1000;
    qint64 ms = totalMs % 1000;
    if (hours > 0) {
        if (showMillis) {
            return QString("%1:%2:%3.%4")
                .arg(hours, 2, 10, QChar('0'))
                .arg(mins, 2, 10, QChar('0'))
                .arg(secs, 2, 10, QChar('0'))
                .arg(ms, 3, 10, QChar('0'));
        }
        return QString("%1:%2:%3")
            .arg(hours, 2, 10, QChar('0'))
            .arg(mins, 2, 10, QChar('0'))
            .arg(secs, 2, 10, QChar('0'));
    }
    if (showMillis) {
        return QString("%1:%2.%3")
            .arg(mins, 2, 10, QChar('0'))
            .arg(secs, 2, 10, QChar('0'))
            .arg(ms, 3, 10, QChar('0'));
    }
    return QString("%1:%2")
        .arg(mins, 2, 10, QChar('0'))
        .arg(secs, 2, 10, QChar('0'));
}

inline QString formatMicroUsd(qint64 microUsd, int decimals = 2) {
    bool neg = microUsd < 0;
    qint64 absVal = neg ? -microUsd : microUsd;
    double dollars = static_cast<double>(absVal) / 1'000'000.0;
    return QString("%1$%2").arg(neg ? "-" : "").arg(dollars, 0, 'f', decimals);
}

// -----------------------------------------------------------------------------
// Injected Monotonic Clock (for real runs, deterministic tests, 3h simulations)
// -----------------------------------------------------------------------------
class IClock {
public:
    virtual ~IClock() = default;
    virtual qint64 monotonicUs() const = 0;
    virtual QDateTime utcNow() const = 0;
};

class SystemClock : public IClock {
public:
    SystemClock();
    qint64 monotonicUs() const override;
    QDateTime utcNow() const override;
private:
    qint64 m_originNs = 0;
};

class FakeClock : public IClock {
public:
    FakeClock(qint64 startUs = 0, const QDateTime &startUtc = QDateTime(QDate(2026, 12, 20), QTime(10, 0, 0), QTimeZone::UTC));
    qint64 monotonicUs() const override;
    QDateTime utcNow() const override;
    void advanceUs(qint64 deltaUs);
    void advanceMs(qint64 deltaMs) { advanceUs(deltaMs * 1000); }
    void advanceSec(qint64 deltaSec) { advanceUs(deltaSec * 1'000'000); }
    void setMonotonicUs(qint64 us);
    void setUtc(const QDateTime &utc);
private:
    mutable std::mutex m_mutex;
    qint64 m_monoUs = 0;
    QDateTime m_startUtc;
    qint64 m_startMonoUs = 0;
};

// -----------------------------------------------------------------------------
// Core Enums
// -----------------------------------------------------------------------------
enum class SpeakerRole { Me, Assistant, System };
enum class TurnOrigin { Spoken, TypedLocalNote, TypedAskAi, Feedback, SyntheticTts, SystemEvent };
enum class DeliveryState { Draft, Streaming, Final, Interrupted, Failed, LocalOnly, Recovered };
enum class TrackKind { Mic, Sent, Received, Rendered };
enum class ListenMode { Both, MeOnly, AssistantOnly };
enum class TimingQuality { ExactFrame, MonotonicAnchored, AsrEstimate, PlayheadEstimated, Uncertain, Unknown };
enum class FeedbackCategory { Grammar, Naturalness, Precision, Register, ValidUnusual, CheckRecording };
enum class ServiceKind { LocalRecording, SophonVoice, SonioxCaptions, OpenRouterText };
enum class StopScope { StopReply, MuteMic, VoiceOff, CaptionsOff, StopCloud, PauseAll, EndAndSave };
enum class BudgetCutoffAction { PauseAll, KeepRecordingLocally };

QString toString(SpeakerRole r);
SpeakerRole speakerRoleFromString(const QString &s);
QString toString(TurnOrigin o);
TurnOrigin turnOriginFromString(const QString &s);
QString toString(DeliveryState s);
DeliveryState deliveryStateFromString(const QString &s);
QString toString(TrackKind t);
TrackKind trackKindFromString(const QString &s);
QString toString(TimingQuality q);
TimingQuality timingQualityFromString(const QString &s);
QString toString(FeedbackCategory c);
QString shortCode(FeedbackCategory c);
FeedbackCategory feedbackCategoryFromString(const QString &s);
QString toString(ServiceKind s);
ServiceKind serviceKindFromString(const QString &s);

// -----------------------------------------------------------------------------
// Storage & Timeline Structs
// -----------------------------------------------------------------------------
struct AudioFormatSpec {
    int sampleRateHz = 48000;
    int channels = 1;
    QString sampleFormat = QStringLiteral("pcm_s16le"); // "pcm_s16le" or "f32le"
    int bytesPerSample = 2;

    int frameBytes() const { return channels * bytesPerSample; }
    bool isValid() const { return sampleRateHz > 0 && channels > 0 && bytesPerSample > 0; }
    bool operator==(const AudioFormatSpec &o) const {
        return sampleRateHz == o.sampleRateHz && channels == o.channels &&
               sampleFormat == o.sampleFormat && bytesPerSample == o.bytesPerSample;
    }
    bool operator!=(const AudioFormatSpec &o) const { return !(*this == o); }

    QJsonObject toJson() const;
    static AudioFormatSpec fromJson(const QJsonObject &obj);
};

struct AudioChunkRef {
    QString relativePath;
    TrackKind track = TrackKind::Mic;
    qint64 startFrame = 0;
    qint64 frameCount = 0;
    qint64 startUs = 0;
    qint64 endUs = 0;
    int sampleRateHz = 48000;
    int channels = 1;
    QString sampleFormat = QStringLiteral("pcm_s16le");
    QString sha256;
    QString responseId;
    QString epochId;
    int seq = 0;
    qint64 byteOffset = 0;
    qint64 byteLength = 0;

    QJsonObject toJson() const;
    static AudioChunkRef fromJson(const QJsonObject &obj);
};

struct TakeGap {
    QString id;
    qint64 startUs = 0;
    qint64 endUs = 0;
    QString reason; // paused | muted | dropped | reconnecting | disk_error | recovered | device_change | cloud_stopped
    QString detail;

    QJsonObject toJson() const;
    static TakeGap fromJson(const QJsonObject &obj);
};

struct PlayoutInterval {
    QString responseId;
    QString epochId;
    qint64 sourceStartFrame = 0;
    qint64 sourceFrameCount = 0;
    qint64 playedFrameCount = 0;
    qint64 discardedFrameCount = 0;
    qint64 renderedStartUs = 0;
    qint64 renderedEndUs = 0;
    int sampleRateHz = 24000;
    double gainApplied = 1.0;
    qint64 sinkLatencyUs = 0;
    bool uncertain = false;
    QString deviceId;
    QString reason; // completed | cancelled | paused | underrun | device_change

    QJsonObject toJson() const;
    static PlayoutInterval fromJson(const QJsonObject &obj);
};

struct ProviderEpoch {
    QString epochId;
    ServiceKind service = ServiceKind::SophonVoice;
    QString model;
    QString region;
    qint64 startedAtUs = 0;
    qint64 endedAtUs = -1;
    QString startUtc;
    QString endUtc;
    QString status; // active | closed | failed | rotated | cancelled
    QString disconnectReason;
    int reconnectCount = 0;
    bool contextReset = false;
    bool continuitySummarySent = false;
    QString continuitySummaryText;

    QJsonObject toJson() const;
    static ProviderEpoch fromJson(const QJsonObject &obj);
};

struct WordTiming {
    QString text;
    qint64 startUs = -1; // -1 = unknown
    qint64 endUs = -1;
    double confidence = -1.0;

    QJsonObject toJson() const;
    static WordTiming fromJson(const QJsonObject &obj);
};

struct CueRevision {
    int revision = 1;
    QString text;
    QString source; // soniox | sophon | whisper | user_edit | synthetic | fixture
    double confidence = -1.0; // -1 = unknown
    QString language;
    QString createdAtUtc;
    TimingQuality timingQuality = TimingQuality::AsrEstimate;
    QList<WordTiming> words;

    QJsonObject toJson() const;
    static CueRevision fromJson(const QJsonObject &obj);
};

struct TranscriptCue {
    QString cueId;
    QString takeId;
    SpeakerRole role = SpeakerRole::Me;
    TrackKind track = TrackKind::Mic;
    qint64 startUs = 0;
    qint64 endUs = 0;
    TimingQuality timingQuality = TimingQuality::AsrEstimate;
    int currentRevision = 1;
    bool isFinal = false;
    bool isMissingCaption = false;
    bool interrupted = false;
    qint64 playedEndUs = -1;     // For interrupted assistant replies
    qint64 receivedEndUs = -1;   // Total received end time on clock
    qint64 playedFrames = -1;
    qint64 receivedFrames = -1;
    QString language;
    QString responseId;
    QString epochId;
    QString generatedAheadText;  // Text generated ahead of confirmed playback
    QList<CueRevision> revisions;
    bool bookmarked = false;
    QString note;

    QString currentText() const;
    double currentConfidence() const;
    QString currentSource() const;
    CueRevision* revisionByNumber(int rev);
    const CueRevision* revisionByNumber(int rev) const;

    QJsonObject toJson() const;
    static TranscriptCue fromJson(const QJsonObject &obj);
};

struct FeedbackItem {
    QString id;
    QString runId;
    QString takeId;
    QString cueId;
    int revision = 1;
    FeedbackCategory category = FeedbackCategory::Grammar;
    bool mandatory = true;
    QString quote;
    QString suggestion;
    QString reason;
    QStringList replyCueIds;
    QString syntheticTtsPath;
    QString model;
    QString createdAtUtc;
    bool validated = false;
    QString validationError;
    QString retryTakeId;

    QJsonObject toJson() const;
    static FeedbackItem fromJson(const QJsonObject &obj);
};

struct FeedbackRun {
    QString runId;
    QString takeId;
    QString cueId;
    int revision = 1;
    QString model;
    QString provider;
    QString privacyPolicy;
    QString promptExcerpt;
    QString createdAtUtc;
    QString usageId;
    QList<FeedbackItem> items;

    QJsonObject toJson() const;
    static FeedbackRun fromJson(const QJsonObject &obj);
};

struct ThreadMessage {
    QString id;
    QString threadId;
    qint64 sequence = 0;
    SpeakerRole role = SpeakerRole::Me;
    TurnOrigin origin = TurnOrigin::TypedLocalNote;
    QString createdAtUtc;
    int revision = 1;
    DeliveryState state = DeliveryState::LocalOnly;
    QString text;
    QString generatedAheadLabel;
    QString takeId;
    QString cueId;
    QString replyToMessageId;
    qint64 startUs = -1;
    qint64 endUs = -1;
    qint64 playedEndUs = -1;
    qint64 receivedEndUs = -1;
    QString responseId;
    QString usageId;
    QString language;
    QString syntheticTtsPath;
    bool bookmarked = false;
    QString errorMessage;
    QStringList contextIds;
    QString source; // soniox | sophon | openrouter | local | whisper | fixture
    QStringList tags; // e.g. G, N, P, S, V

    QJsonObject toJson() const;
    static ThreadMessage fromJson(const QJsonObject &obj);
};

struct TimelineEvent {
    qint64 seq = 0;
    qint64 atUs = 0;
    QString utc;
    QString type;
    QString takeId;
    QString epochId;
    QString responseId;
    QString cueId;
    quint64 runGeneration = 0;
    QJsonObject payload;

    QJsonObject toJson() const;
    static TimelineEvent fromJson(const QJsonObject &obj);
};

struct UsageRecord {
    QString id;
    QString clientRefId;
    ServiceKind service = ServiceKind::OpenRouterText;
    QString provider;
    QString model;
    QString startedAtUtc;
    QString endedAtUtc;
    QString billingPeriodDay;   // yyyy-MM-dd in configured TZ
    QString billingPeriodMonth; // yyyy-MM in configured TZ
    double connectedSeconds = 0.0;
    qint64 inputTokens = 0;
    qint64 outputTokens = 0;
    qint64 cachedTokens = 0;
    qint64 submittedAudioMs = 0;
    qint64 returnedAudioMs = 0;
    qint64 droppedChunks = 0;
    qint64 estimatedMicroUsd = 0;
    qint64 reportedMicroUsd = -1; // -1 = unknown / not yet reported
    qint64 reservedMicroUsd = 0;
    QString state = QStringLiteral("reserved"); // reserved | pending | reported | released | unknown
    QString pricingVersion;
    QString currency = QStringLiteral("USD");
    bool isEstimated = true;
    QString source = QStringLiteral("local_estimate"); // local_estimate | provider_reported | manual
    QString providerRequestId;
    QString takeId;

    QJsonObject toJson() const;
    static UsageRecord fromJson(const QJsonObject &obj);
};

struct TakeManifest {
    int schema = kManifestSchemaVersion;
    QString sessionId;
    QString takeId;
    QString threadId;
    QString parentTakeId;
    QString title;
    QString startUtc;
    QString updatedUtc;
    qint64 durationUs = 0;
    QString status = QStringLiteral("open"); // open | paused | sealed | recovered | error
    bool recovered = false;
    QMap<TrackKind, AudioFormatSpec> tracks;
    QList<AudioChunkRef> chunks;
    QList<TakeGap> gaps;
    QList<ProviderEpoch> epochs;
    QList<PlayoutInterval> playoutIntervals;
    qint64 droppedBlocks = 0;
    QString micDeviceDesc;
    QString deviceProcessingNote;
    QString lastError;
    QStringList unreferencedValidChunks;

    QJsonObject toJson() const;
    static TakeManifest fromJson(const QJsonObject &obj);
};

} // namespace OratoV2
