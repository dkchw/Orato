#include "ConversationTypes.h"
#include "SecurityUtils.h"
#include <QTimeZone>
#include <chrono>

namespace OratoV2 {

// -----------------------------------------------------------------------------
// Clocks
// -----------------------------------------------------------------------------
SystemClock::SystemClock() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    m_originNs = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
}

qint64 SystemClock::monotonicUs() const {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    qint64 ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    return (ns - m_originNs) / 1000;
}

QDateTime SystemClock::utcNow() const {
    return QDateTime::currentDateTimeUtc();
}

FakeClock::FakeClock(qint64 startUs, const QDateTime &startUtc)
    : m_monoUs(startUs)
    , m_startUtc(startUtc.toUTC())
    , m_startMonoUs(startUs) {}

qint64 FakeClock::monotonicUs() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_monoUs;
}

QDateTime FakeClock::utcNow() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    qint64 deltaMs = (m_monoUs - m_startMonoUs) / 1000;
    return m_startUtc.addMSecs(deltaMs);
}

void FakeClock::advanceUs(qint64 deltaUs) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_monoUs += deltaUs;
}

void FakeClock::setMonotonicUs(qint64 us) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_monoUs = us;
}

void FakeClock::setUtc(const QDateTime &utc) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_startUtc = utc.toUTC();
    m_startMonoUs = m_monoUs;
}

// -----------------------------------------------------------------------------
// Enum conversions
// -----------------------------------------------------------------------------
QString toString(SpeakerRole r) {
    switch (r) {
        case SpeakerRole::Me: return QStringLiteral("me");
        case SpeakerRole::Assistant: return QStringLiteral("assistant");
        case SpeakerRole::System: return QStringLiteral("system");
    }
    return QStringLiteral("system");
}

SpeakerRole speakerRoleFromString(const QString &s) {
    if (s == "me") return SpeakerRole::Me;
    if (s == "assistant") return SpeakerRole::Assistant;
    return SpeakerRole::System;
}

QString toString(TurnOrigin o) {
    switch (o) {
        case TurnOrigin::Spoken: return QStringLiteral("spoken");
        case TurnOrigin::TypedLocalNote: return QStringLiteral("local_note");
        case TurnOrigin::TypedAskAi: return QStringLiteral("ask_ai");
        case TurnOrigin::Feedback: return QStringLiteral("feedback");
        case TurnOrigin::SyntheticTts: return QStringLiteral("synthetic_tts");
        case TurnOrigin::SystemEvent: return QStringLiteral("system_event");
    }
    return QStringLiteral("local_note");
}

TurnOrigin turnOriginFromString(const QString &s) {
    if (s == "spoken") return TurnOrigin::Spoken;
    if (s == "ask_ai") return TurnOrigin::TypedAskAi;
    if (s == "feedback") return TurnOrigin::Feedback;
    if (s == "synthetic_tts") return TurnOrigin::SyntheticTts;
    if (s == "system_event") return TurnOrigin::SystemEvent;
    return TurnOrigin::TypedLocalNote;
}

QString toString(DeliveryState s) {
    switch (s) {
        case DeliveryState::Draft: return QStringLiteral("draft");
        case DeliveryState::Streaming: return QStringLiteral("streaming");
        case DeliveryState::Final: return QStringLiteral("final");
        case DeliveryState::Interrupted: return QStringLiteral("interrupted");
        case DeliveryState::Failed: return QStringLiteral("failed");
        case DeliveryState::LocalOnly: return QStringLiteral("local_only");
        case DeliveryState::Recovered: return QStringLiteral("recovered");
    }
    return QStringLiteral("local_only");
}

DeliveryState deliveryStateFromString(const QString &s) {
    if (s == "draft") return DeliveryState::Draft;
    if (s == "streaming") return DeliveryState::Streaming;
    if (s == "final") return DeliveryState::Final;
    if (s == "interrupted") return DeliveryState::Interrupted;
    if (s == "failed") return DeliveryState::Failed;
    if (s == "recovered") return DeliveryState::Recovered;
    return DeliveryState::LocalOnly;
}

QString toString(TrackKind t) {
    switch (t) {
        case TrackKind::Mic: return QStringLiteral("mic");
        case TrackKind::Sent: return QStringLiteral("sent");
        case TrackKind::Received: return QStringLiteral("received");
        case TrackKind::Rendered: return QStringLiteral("rendered");
    }
    return QStringLiteral("mic");
}

TrackKind trackKindFromString(const QString &s) {
    if (s == "sent") return TrackKind::Sent;
    if (s == "received") return TrackKind::Received;
    if (s == "rendered") return TrackKind::Rendered;
    return TrackKind::Mic;
}

QString toString(TimingQuality q) {
    switch (q) {
        case TimingQuality::ExactFrame: return QStringLiteral("exact_frame");
        case TimingQuality::MonotonicAnchored: return QStringLiteral("monotonic_anchored");
        case TimingQuality::AsrEstimate: return QStringLiteral("asr_estimate");
        case TimingQuality::PlayheadEstimated: return QStringLiteral("playhead_estimated");
        case TimingQuality::Uncertain: return QStringLiteral("uncertain");
        case TimingQuality::Unknown: return QStringLiteral("unknown");
    }
    return QStringLiteral("unknown");
}

TimingQuality timingQualityFromString(const QString &s) {
    if (s == "exact_frame") return TimingQuality::ExactFrame;
    if (s == "monotonic_anchored") return TimingQuality::MonotonicAnchored;
    if (s == "asr_estimate") return TimingQuality::AsrEstimate;
    if (s == "playhead_estimated") return TimingQuality::PlayheadEstimated;
    if (s == "uncertain") return TimingQuality::Uncertain;
    return TimingQuality::Unknown;
}

QString toString(FeedbackCategory c) {
    switch (c) {
        case FeedbackCategory::Grammar: return QStringLiteral("Grammar");
        case FeedbackCategory::Naturalness: return QStringLiteral("Naturalness");
        case FeedbackCategory::Precision: return QStringLiteral("Precision");
        case FeedbackCategory::Register: return QStringLiteral("Register");
        case FeedbackCategory::ValidUnusual: return QStringLiteral("Unusual but valid");
        case FeedbackCategory::CheckRecording: return QStringLiteral("Check recording");
    }
    return QStringLiteral("Grammar");
}

QString shortCode(FeedbackCategory c) {
    switch (c) {
        case FeedbackCategory::Grammar: return QStringLiteral("G");
        case FeedbackCategory::Naturalness: return QStringLiteral("N");
        case FeedbackCategory::Precision: return QStringLiteral("P");
        case FeedbackCategory::Register: return QStringLiteral("S");
        case FeedbackCategory::ValidUnusual: return QStringLiteral("V");
        case FeedbackCategory::CheckRecording: return QStringLiteral("?");
    }
    return QStringLiteral("G");
}

FeedbackCategory feedbackCategoryFromString(const QString &s) {
    QString k = s.trimmed().toLower();
    if (k == "g" || k == "grammar") return FeedbackCategory::Grammar;
    if (k == "n" || k == "naturalness") return FeedbackCategory::Naturalness;
    if (k == "p" || k == "precision") return FeedbackCategory::Precision;
    if (k == "s" || k == "register") return FeedbackCategory::Register;
    if (k == "v" || k.contains("unusual") || k.contains("valid")) return FeedbackCategory::ValidUnusual;
    if (k == "?" || k.contains("check")) return FeedbackCategory::CheckRecording;
    return FeedbackCategory::Grammar;
}

QString toString(ServiceKind s) {
    switch (s) {
        case ServiceKind::LocalRecording: return QStringLiteral("local_recording");
        case ServiceKind::SophonVoice: return QStringLiteral("sophon_voice");
        case ServiceKind::SonioxCaptions: return QStringLiteral("soniox_captions");
        case ServiceKind::OpenRouterText: return QStringLiteral("openrouter_text");
    }
    return QStringLiteral("local_recording");
}

ServiceKind serviceKindFromString(const QString &s) {
    if (s == "sophon_voice" || s == "sophon") return ServiceKind::SophonVoice;
    if (s == "soniox_captions" || s == "soniox") return ServiceKind::SonioxCaptions;
    if (s == "openrouter_text" || s == "openrouter") return ServiceKind::OpenRouterText;
    return ServiceKind::LocalRecording;
}

// -----------------------------------------------------------------------------
// Struct Serialization
// -----------------------------------------------------------------------------
QJsonObject AudioFormatSpec::toJson() const {
    return QJsonObject{
        {"sampleRateHz", sampleRateHz},
        {"channels", channels},
        {"sampleFormat", sampleFormat},
        {"bytesPerSample", bytesPerSample}
    };
}

AudioFormatSpec AudioFormatSpec::fromJson(const QJsonObject &obj) {
    AudioFormatSpec s;
    s.sampleRateHz = obj["sampleRateHz"].toInt(48000);
    s.channels = obj["channels"].toInt(1);
    s.sampleFormat = obj["sampleFormat"].toString("pcm_s16le");
    s.bytesPerSample = obj["bytesPerSample"].toInt(s.sampleFormat == "f32le" ? 4 : 2);
    return s;
}

QJsonObject AudioChunkRef::toJson() const {
    QJsonObject o;
    o["relativePath"] = relativePath;
    o["track"] = toString(track);
    o["startFrame"] = startFrame;
    o["frameCount"] = frameCount;
    o["startUs"] = startUs;
    o["endUs"] = endUs;
    o["sampleRateHz"] = sampleRateHz;
    o["channels"] = channels;
    o["sampleFormat"] = sampleFormat;
    if (!sha256.isEmpty()) o["sha256"] = sha256;
    if (!responseId.isEmpty()) o["responseId"] = responseId;
    if (!epochId.isEmpty()) o["epochId"] = epochId;
    if (seq > 0) o["seq"] = seq;
    if (byteOffset > 0) o["byteOffset"] = byteOffset;
    if (byteLength > 0) o["byteLength"] = byteLength;
    return o;
}

AudioChunkRef AudioChunkRef::fromJson(const QJsonObject &obj) {
    AudioChunkRef c;
    c.relativePath = obj["relativePath"].toString();
    c.track = trackKindFromString(obj["track"].toString());
    c.startFrame = obj["startFrame"].toInteger();
    c.frameCount = obj["frameCount"].toInteger();
    c.startUs = obj["startUs"].toInteger();
    c.endUs = obj["endUs"].toInteger();
    c.sampleRateHz = obj["sampleRateHz"].toInt(48000);
    c.channels = obj["channels"].toInt(1);
    c.sampleFormat = obj["sampleFormat"].toString("pcm_s16le");
    c.sha256 = obj["sha256"].toString();
    c.responseId = obj["responseId"].toString();
    c.epochId = obj["epochId"].toString();
    c.seq = obj["seq"].toInt(0);
    c.byteOffset = obj["byteOffset"].toInteger(0);
    c.byteLength = obj["byteLength"].toInteger(0);
    return c;
}

QJsonObject TakeGap::toJson() const {
    return QJsonObject{
        {"id", id},
        {"startUs", startUs},
        {"endUs", endUs},
        {"reason", reason},
        {"detail", SecurityUtils::redactSecrets(detail)}
    };
}

TakeGap TakeGap::fromJson(const QJsonObject &obj) {
    TakeGap g;
    g.id = obj["id"].toString();
    g.startUs = obj["startUs"].toInteger();
    g.endUs = obj["endUs"].toInteger();
    g.reason = obj["reason"].toString();
    g.detail = obj["detail"].toString();
    return g;
}

QJsonObject PlayoutInterval::toJson() const {
    return QJsonObject{
        {"responseId", responseId},
        {"epochId", epochId},
        {"sourceStartFrame", sourceStartFrame},
        {"sourceFrameCount", sourceFrameCount},
        {"playedFrameCount", playedFrameCount},
        {"discardedFrameCount", discardedFrameCount},
        {"renderedStartUs", renderedStartUs},
        {"renderedEndUs", renderedEndUs},
        {"sampleRateHz", sampleRateHz},
        {"gainApplied", gainApplied},
        {"sinkLatencyUs", sinkLatencyUs},
        {"uncertain", uncertain},
        {"deviceId", deviceId},
        {"reason", reason}
    };
}

PlayoutInterval PlayoutInterval::fromJson(const QJsonObject &obj) {
    PlayoutInterval p;
    p.responseId = obj["responseId"].toString();
    p.epochId = obj["epochId"].toString();
    p.sourceStartFrame = obj["sourceStartFrame"].toInteger();
    p.sourceFrameCount = obj["sourceFrameCount"].toInteger();
    p.playedFrameCount = obj["playedFrameCount"].toInteger();
    p.discardedFrameCount = obj["discardedFrameCount"].toInteger();
    p.renderedStartUs = obj["renderedStartUs"].toInteger();
    p.renderedEndUs = obj["renderedEndUs"].toInteger();
    p.sampleRateHz = obj["sampleRateHz"].toInt(24000);
    p.gainApplied = obj["gainApplied"].toDouble(1.0);
    p.sinkLatencyUs = obj["sinkLatencyUs"].toInteger(0);
    p.uncertain = obj["uncertain"].toBool(false);
    p.deviceId = obj["deviceId"].toString();
    p.reason = obj["reason"].toString();
    return p;
}

QJsonObject ProviderEpoch::toJson() const {
    QJsonObject o;
    o["epochId"] = epochId;
    o["service"] = toString(service);
    o["model"] = model;
    o["region"] = region;
    o["startedAtUs"] = startedAtUs;
    o["endedAtUs"] = endedAtUs;
    o["startUtc"] = startUtc;
    o["endUtc"] = endUtc;
    o["status"] = status;
    o["disconnectReason"] = SecurityUtils::redactSecrets(disconnectReason);
    o["reconnectCount"] = reconnectCount;
    o["contextReset"] = contextReset;
    o["continuitySummarySent"] = continuitySummarySent;
    if (!continuitySummaryText.isEmpty()) o["continuitySummaryText"] = SecurityUtils::redactSecrets(continuitySummaryText);
    return o;
}

ProviderEpoch ProviderEpoch::fromJson(const QJsonObject &obj) {
    ProviderEpoch e;
    e.epochId = obj["epochId"].toString();
    e.service = serviceKindFromString(obj["service"].toString());
    e.model = obj["model"].toString();
    e.region = obj["region"].toString();
    e.startedAtUs = obj["startedAtUs"].toInteger();
    e.endedAtUs = obj["endedAtUs"].toInteger(-1);
    e.startUtc = obj["startUtc"].toString();
    e.endUtc = obj["endUtc"].toString();
    e.status = obj["status"].toString();
    e.disconnectReason = obj["disconnectReason"].toString();
    e.reconnectCount = obj["reconnectCount"].toInt(0);
    e.contextReset = obj["contextReset"].toBool(false);
    e.continuitySummarySent = obj["continuitySummarySent"].toBool(false);
    e.continuitySummaryText = obj["continuitySummaryText"].toString();
    return e;
}

QJsonObject WordTiming::toJson() const {
    QJsonObject o;
    o["text"] = text;
    if (startUs >= 0) o["startUs"] = startUs;
    if (endUs >= 0) o["endUs"] = endUs;
    if (confidence >= 0.0) o["confidence"] = confidence;
    return o;
}

WordTiming WordTiming::fromJson(const QJsonObject &obj) {
    WordTiming w;
    w.text = obj["text"].toString();
    w.startUs = obj.contains("startUs") ? obj["startUs"].toInteger(-1) : -1;
    w.endUs = obj.contains("endUs") ? obj["endUs"].toInteger(-1) : -1;
    w.confidence = obj.contains("confidence") ? obj["confidence"].toDouble(-1.0) : -1.0;
    return w;
}

QJsonObject CueRevision::toJson() const {
    QJsonObject o;
    o["revision"] = revision;
    o["text"] = text;
    o["source"] = source;
    if (confidence >= 0.0) o["confidence"] = confidence;
    o["language"] = language;
    o["createdAtUtc"] = createdAtUtc;
    o["timingQuality"] = toString(timingQuality);
    if (!words.isEmpty()) {
        QJsonArray arr;
        for (const auto &w : words) arr.append(w.toJson());
        o["words"] = arr;
    }
    return o;
}

CueRevision CueRevision::fromJson(const QJsonObject &obj) {
    CueRevision r;
    r.revision = obj["revision"].toInt(1);
    r.text = obj["text"].toString();
    r.source = obj["source"].toString();
    r.confidence = obj.contains("confidence") ? obj["confidence"].toDouble(-1.0) : -1.0;
    r.language = obj["language"].toString();
    r.createdAtUtc = obj["createdAtUtc"].toString();
    r.timingQuality = timingQualityFromString(obj["timingQuality"].toString());
    for (const auto &v : obj["words"].toArray()) {
        r.words.append(WordTiming::fromJson(v.toObject()));
    }
    return r;
}

QString TranscriptCue::currentText() const {
    if (auto *r = revisionByNumber(currentRevision)) return r->text;
    return revisions.isEmpty() ? QString() : revisions.last().text;
}

double TranscriptCue::currentConfidence() const {
    if (auto *r = revisionByNumber(currentRevision)) return r->confidence;
    return revisions.isEmpty() ? -1.0 : revisions.last().confidence;
}

QString TranscriptCue::currentSource() const {
    if (auto *r = revisionByNumber(currentRevision)) return r->source;
    return revisions.isEmpty() ? QString() : revisions.last().source;
}

CueRevision* TranscriptCue::revisionByNumber(int rev) {
    for (auto &r : revisions) {
        if (r.revision == rev) return &r;
    }
    return nullptr;
}

const CueRevision* TranscriptCue::revisionByNumber(int rev) const {
    for (const auto &r : revisions) {
        if (r.revision == rev) return &r;
    }
    return nullptr;
}

QJsonObject TranscriptCue::toJson() const {
    QJsonObject o;
    o["cueId"] = cueId;
    o["takeId"] = takeId;
    o["role"] = toString(role);
    o["track"] = toString(track);
    o["startUs"] = startUs;
    o["endUs"] = endUs;
    o["timingQuality"] = toString(timingQuality);
    o["currentRevision"] = currentRevision;
    o["isFinal"] = isFinal;
    o["isMissingCaption"] = isMissingCaption;
    o["interrupted"] = interrupted;
    if (playedEndUs >= 0) o["playedEndUs"] = playedEndUs;
    if (receivedEndUs >= 0) o["receivedEndUs"] = receivedEndUs;
    if (playedFrames >= 0) o["playedFrames"] = playedFrames;
    if (receivedFrames >= 0) o["receivedFrames"] = receivedFrames;
    o["language"] = language;
    if (!responseId.isEmpty()) o["responseId"] = responseId;
    if (!epochId.isEmpty()) o["epochId"] = epochId;
    if (!generatedAheadText.isEmpty()) o["generatedAheadText"] = generatedAheadText;
    o["bookmarked"] = bookmarked;
    if (!note.isEmpty()) o["note"] = note;
    QJsonArray arr;
    for (const auto &r : revisions) arr.append(r.toJson());
    o["revisions"] = arr;
    return o;
}

TranscriptCue TranscriptCue::fromJson(const QJsonObject &obj) {
    TranscriptCue c;
    c.cueId = obj["cueId"].toString();
    c.takeId = obj["takeId"].toString();
    c.role = speakerRoleFromString(obj["role"].toString());
    c.track = trackKindFromString(obj["track"].toString());
    c.startUs = obj["startUs"].toInteger();
    c.endUs = obj["endUs"].toInteger();
    c.timingQuality = timingQualityFromString(obj["timingQuality"].toString());
    c.currentRevision = obj["currentRevision"].toInt(1);
    c.isFinal = obj["isFinal"].toBool(false);
    c.isMissingCaption = obj["isMissingCaption"].toBool(false);
    c.interrupted = obj["interrupted"].toBool(false);
    c.playedEndUs = obj.contains("playedEndUs") ? obj["playedEndUs"].toInteger(-1) : -1;
    c.receivedEndUs = obj.contains("receivedEndUs") ? obj["receivedEndUs"].toInteger(-1) : -1;
    c.playedFrames = obj.contains("playedFrames") ? obj["playedFrames"].toInteger(-1) : -1;
    c.receivedFrames = obj.contains("receivedFrames") ? obj["receivedFrames"].toInteger(-1) : -1;
    c.language = obj["language"].toString();
    c.responseId = obj["responseId"].toString();
    c.epochId = obj["epochId"].toString();
    c.generatedAheadText = obj["generatedAheadText"].toString();
    c.bookmarked = obj["bookmarked"].toBool(false);
    c.note = obj["note"].toString();
    for (const auto &v : obj["revisions"].toArray()) {
        c.revisions.append(CueRevision::fromJson(v.toObject()));
    }
    return c;
}

QJsonObject FeedbackItem::toJson() const {
    QJsonObject o;
    o["id"] = id;
    o["runId"] = runId;
    o["takeId"] = takeId;
    o["cueId"] = cueId;
    o["revision"] = revision;
    o["category"] = shortCode(category);
    o["categoryLabel"] = toString(category);
    o["mandatory"] = mandatory;
    o["quote"] = quote;
    o["suggestion"] = suggestion;
    o["reason"] = reason;
    if (!replyCueIds.isEmpty()) {
        QJsonArray arr;
        for (const auto &r : replyCueIds) arr.append(r);
        o["replyCueIds"] = arr;
    }
    if (!syntheticTtsPath.isEmpty()) o["syntheticTtsPath"] = syntheticTtsPath;
    o["model"] = model;
    o["createdAtUtc"] = createdAtUtc;
    o["validated"] = validated;
    if (!validationError.isEmpty()) o["validationError"] = validationError;
    if (!retryTakeId.isEmpty()) o["retryTakeId"] = retryTakeId;
    return o;
}

FeedbackItem FeedbackItem::fromJson(const QJsonObject &obj) {
    FeedbackItem f;
    f.id = obj["id"].toString();
    f.runId = obj["runId"].toString();
    f.takeId = obj["takeId"].toString();
    f.cueId = obj["cueId"].toString();
    f.revision = obj["revision"].toInt(1);
    f.category = feedbackCategoryFromString(obj["category"].toString(obj["categoryLabel"].toString()));
    f.mandatory = obj["mandatory"].toBool(true);
    f.quote = obj["quote"].toString();
    f.suggestion = obj["suggestion"].toString();
    f.reason = obj["reason"].toString();
    for (const auto &v : obj["replyCueIds"].toArray()) f.replyCueIds.append(v.toString());
    f.syntheticTtsPath = obj["syntheticTtsPath"].toString();
    f.model = obj["model"].toString();
    f.createdAtUtc = obj["createdAtUtc"].toString();
    f.validated = obj["validated"].toBool(false);
    f.validationError = obj["validationError"].toString();
    f.retryTakeId = obj["retryTakeId"].toString();
    return f;
}

QJsonObject FeedbackRun::toJson() const {
    QJsonObject o;
    o["runId"] = runId;
    o["takeId"] = takeId;
    o["cueId"] = cueId;
    o["revision"] = revision;
    o["model"] = model;
    o["provider"] = provider;
    o["privacyPolicy"] = privacyPolicy;
    o["promptExcerpt"] = SecurityUtils::redactSecrets(promptExcerpt);
    o["createdAtUtc"] = createdAtUtc;
    if (!usageId.isEmpty()) o["usageId"] = usageId;
    QJsonArray arr;
    for (const auto &i : items) arr.append(i.toJson());
    o["items"] = arr;
    return o;
}

FeedbackRun FeedbackRun::fromJson(const QJsonObject &obj) {
    FeedbackRun r;
    r.runId = obj["runId"].toString();
    r.takeId = obj["takeId"].toString();
    r.cueId = obj["cueId"].toString();
    r.revision = obj["revision"].toInt(1);
    r.model = obj["model"].toString();
    r.provider = obj["provider"].toString();
    r.privacyPolicy = obj["privacyPolicy"].toString();
    r.promptExcerpt = obj["promptExcerpt"].toString();
    r.createdAtUtc = obj["createdAtUtc"].toString();
    r.usageId = obj["usageId"].toString();
    for (const auto &v : obj["items"].toArray()) r.items.append(FeedbackItem::fromJson(v.toObject()));
    return r;
}

QJsonObject ThreadMessage::toJson() const {
    QJsonObject o;
    o["schema"] = kThreadSchemaVersion;
    o["id"] = id;
    o["threadId"] = threadId;
    o["sequence"] = sequence;
    o["role"] = toString(role);
    o["origin"] = toString(origin);
    o["createdAtUtc"] = createdAtUtc;
    o["revision"] = revision;
    o["state"] = toString(state);
    o["text"] = text;
    if (!generatedAheadLabel.isEmpty()) o["generatedAheadLabel"] = generatedAheadLabel;
    if (!takeId.isEmpty()) o["takeId"] = takeId;
    if (!cueId.isEmpty()) o["cueId"] = cueId;
    if (!replyToMessageId.isEmpty()) o["replyToMessageId"] = replyToMessageId;
    if (startUs >= 0) o["startUs"] = startUs;
    if (endUs >= 0) o["endUs"] = endUs;
    if (playedEndUs >= 0) o["playedEndUs"] = playedEndUs;
    if (receivedEndUs >= 0) o["receivedEndUs"] = receivedEndUs;
    if (!responseId.isEmpty()) o["responseId"] = responseId;
    if (!usageId.isEmpty()) o["usageId"] = usageId;
    if (!language.isEmpty()) o["language"] = language;
    if (!syntheticTtsPath.isEmpty()) o["syntheticTtsPath"] = syntheticTtsPath;
    o["bookmarked"] = bookmarked;
    if (!errorMessage.isEmpty()) o["errorMessage"] = SecurityUtils::redactSecrets(errorMessage);
    if (!source.isEmpty()) o["source"] = source;
    if (!contextIds.isEmpty()) {
        QJsonArray arr;
        for (const auto &cid : contextIds) arr.append(cid);
        o["contextIds"] = arr;
    }
    if (!tags.isEmpty()) {
        QJsonArray arr;
        for (const auto &t : tags) arr.append(t);
        o["tags"] = arr;
    }
    return o;
}

ThreadMessage ThreadMessage::fromJson(const QJsonObject &obj) {
    ThreadMessage m;
    m.id = obj["id"].toString();
    m.threadId = obj["threadId"].toString();
    m.sequence = obj["sequence"].toInteger();
    m.role = speakerRoleFromString(obj["role"].toString());
    m.origin = turnOriginFromString(obj["origin"].toString());
    m.createdAtUtc = obj["createdAtUtc"].toString();
    m.revision = obj["revision"].toInt(1);
    m.state = deliveryStateFromString(obj["state"].toString());
    m.text = obj["text"].toString();
    m.generatedAheadLabel = obj["generatedAheadLabel"].toString();
    m.takeId = obj["takeId"].toString();
    m.cueId = obj["cueId"].toString();
    m.replyToMessageId = obj["replyToMessageId"].toString();
    m.startUs = obj.contains("startUs") ? obj["startUs"].toInteger(-1) : -1;
    m.endUs = obj.contains("endUs") ? obj["endUs"].toInteger(-1) : -1;
    m.playedEndUs = obj.contains("playedEndUs") ? obj["playedEndUs"].toInteger(-1) : -1;
    m.receivedEndUs = obj.contains("receivedEndUs") ? obj["receivedEndUs"].toInteger(-1) : -1;
    m.responseId = obj["responseId"].toString();
    m.usageId = obj["usageId"].toString();
    m.language = obj["language"].toString();
    m.syntheticTtsPath = obj["syntheticTtsPath"].toString();
    m.bookmarked = obj["bookmarked"].toBool(false);
    m.errorMessage = obj["errorMessage"].toString();
    m.source = obj["source"].toString();
    for (const auto &v : obj["contextIds"].toArray()) m.contextIds.append(v.toString());
    for (const auto &v : obj["tags"].toArray()) m.tags.append(v.toString());
    return m;
}

QJsonObject TimelineEvent::toJson() const {
    QJsonObject o;
    o["schema"] = kEventSchemaVersion;
    o["seq"] = seq;
    o["atUs"] = atUs;
    o["utc"] = utc;
    o["type"] = type;
    if (!takeId.isEmpty()) o["takeId"] = takeId;
    if (!epochId.isEmpty()) o["epochId"] = epochId;
    if (!responseId.isEmpty()) o["responseId"] = responseId;
    if (!cueId.isEmpty()) o["cueId"] = cueId;
    if (runGeneration > 0) o["runGeneration"] = static_cast<qint64>(runGeneration);
    if (!payload.isEmpty()) o["payload"] = SecurityUtils::sanitizeJson(payload);
    return o;
}

TimelineEvent TimelineEvent::fromJson(const QJsonObject &obj) {
    TimelineEvent e;
    e.seq = obj["seq"].toInteger();
    e.atUs = obj["atUs"].toInteger();
    e.utc = obj["utc"].toString();
    e.type = obj["type"].toString();
    e.takeId = obj["takeId"].toString();
    e.epochId = obj["epochId"].toString();
    e.responseId = obj["responseId"].toString();
    e.cueId = obj["cueId"].toString();
    e.runGeneration = static_cast<quint64>(obj["runGeneration"].toInteger(0));
    e.payload = obj["payload"].toObject();
    return e;
}

QJsonObject UsageRecord::toJson() const {
    QJsonObject o;
    o["id"] = id;
    o["clientRefId"] = clientRefId;
    o["service"] = toString(service);
    o["provider"] = provider;
    o["model"] = model;
    o["startedAtUtc"] = startedAtUtc;
    o["endedAtUtc"] = endedAtUtc;
    o["billingPeriodDay"] = billingPeriodDay;
    o["billingPeriodMonth"] = billingPeriodMonth;
    o["connectedSeconds"] = connectedSeconds;
    o["inputTokens"] = inputTokens;
    o["outputTokens"] = outputTokens;
    o["cachedTokens"] = cachedTokens;
    o["submittedAudioMs"] = submittedAudioMs;
    o["returnedAudioMs"] = returnedAudioMs;
    o["droppedChunks"] = droppedChunks;
    o["estimatedMicroUsd"] = estimatedMicroUsd;
    if (reportedMicroUsd >= 0) o["reportedMicroUsd"] = reportedMicroUsd;
    o["reservedMicroUsd"] = reservedMicroUsd;
    o["state"] = state;
    o["pricingVersion"] = pricingVersion;
    o["currency"] = currency;
    o["isEstimated"] = isEstimated;
    o["source"] = source;
    if (!providerRequestId.isEmpty()) o["providerRequestId"] = providerRequestId;
    if (!takeId.isEmpty()) o["takeId"] = takeId;
    return o;
}

UsageRecord UsageRecord::fromJson(const QJsonObject &obj) {
    UsageRecord u;
    u.id = obj["id"].toString();
    u.clientRefId = obj["clientRefId"].toString();
    u.service = serviceKindFromString(obj["service"].toString());
    u.provider = obj["provider"].toString();
    u.model = obj["model"].toString();
    u.startedAtUtc = obj["startedAtUtc"].toString();
    u.endedAtUtc = obj["endedAtUtc"].toString();
    u.billingPeriodDay = obj["billingPeriodDay"].toString();
    u.billingPeriodMonth = obj["billingPeriodMonth"].toString();
    u.connectedSeconds = obj["connectedSeconds"].toDouble(0.0);
    u.inputTokens = obj["inputTokens"].toInteger(0);
    u.outputTokens = obj["outputTokens"].toInteger(0);
    u.cachedTokens = obj["cachedTokens"].toInteger(0);
    u.submittedAudioMs = obj["submittedAudioMs"].toInteger(0);
    u.returnedAudioMs = obj["returnedAudioMs"].toInteger(0);
    u.droppedChunks = obj["droppedChunks"].toInteger(0);
    u.estimatedMicroUsd = obj["estimatedMicroUsd"].toInteger(0);
    u.reportedMicroUsd = obj.contains("reportedMicroUsd") ? obj["reportedMicroUsd"].toInteger(-1) : -1;
    u.reservedMicroUsd = obj["reservedMicroUsd"].toInteger(0);
    u.state = obj["state"].toString("unknown");
    u.pricingVersion = obj["pricingVersion"].toString();
    u.currency = obj["currency"].toString("USD");
    u.isEstimated = obj["isEstimated"].toBool(true);
    u.source = obj["source"].toString("local_estimate");
    u.providerRequestId = obj["providerRequestId"].toString();
    u.takeId = obj["takeId"].toString();
    return u;
}

QJsonObject TakeManifest::toJson() const {
    QJsonObject o;
    o["schema"] = schema;
    o["sessionId"] = sessionId;
    o["takeId"] = takeId;
    o["threadId"] = threadId;
    if (!parentTakeId.isEmpty()) o["parentTakeId"] = parentTakeId;
    o["title"] = title;
    o["startUtc"] = startUtc;
    o["updatedUtc"] = updatedUtc;
    o["durationUs"] = durationUs;
    o["status"] = status;
    o["recovered"] = recovered;
    o["droppedBlocks"] = droppedBlocks;
    o["micDeviceDesc"] = micDeviceDesc;
    if (!deviceProcessingNote.isEmpty()) o["deviceProcessingNote"] = deviceProcessingNote;
    if (!lastError.isEmpty()) o["lastError"] = SecurityUtils::redactSecrets(lastError);

    QJsonObject tracksObj;
    for (auto it = tracks.constBegin(); it != tracks.constEnd(); ++it) {
        tracksObj[toString(it.key())] = it.value().toJson();
    }
    o["tracks"] = tracksObj;

    QJsonArray chunksArr;
    for (const auto &c : chunks) chunksArr.append(c.toJson());
    o["chunks"] = chunksArr;

    QJsonArray gapsArr;
    for (const auto &g : gaps) gapsArr.append(g.toJson());
    o["gaps"] = gapsArr;

    QJsonArray epochsArr;
    for (const auto &e : epochs) epochsArr.append(e.toJson());
    o["epochs"] = epochsArr;

    QJsonArray playoutArr;
    for (const auto &p : playoutIntervals) playoutArr.append(p.toJson());
    o["playoutIntervals"] = playoutArr;

    if (!unreferencedValidChunks.isEmpty()) {
        QJsonArray unrefArr;
        for (const auto &u : unreferencedValidChunks) unrefArr.append(u);
        o["unreferencedValidChunks"] = unrefArr;
    }

    return o;
}

TakeManifest TakeManifest::fromJson(const QJsonObject &obj) {
    TakeManifest m;
    m.schema = obj["schema"].toInt(kManifestSchemaVersion);
    m.sessionId = obj["sessionId"].toString();
    m.takeId = obj["takeId"].toString();
    m.threadId = obj["threadId"].toString();
    m.parentTakeId = obj["parentTakeId"].toString();
    m.title = obj["title"].toString();
    m.startUtc = obj["startUtc"].toString();
    m.updatedUtc = obj["updatedUtc"].toString();
    m.durationUs = obj["durationUs"].toInteger(0);
    m.status = obj["status"].toString("open");
    m.recovered = obj["recovered"].toBool(false);
    m.droppedBlocks = obj["droppedBlocks"].toInteger(0);
    m.micDeviceDesc = obj["micDeviceDesc"].toString();
    m.deviceProcessingNote = obj["deviceProcessingNote"].toString();
    m.lastError = obj["lastError"].toString();

    QJsonObject tracksObj = obj["tracks"].toObject();
    for (auto it = tracksObj.constBegin(); it != tracksObj.constEnd(); ++it) {
        m.tracks[trackKindFromString(it.key())] = AudioFormatSpec::fromJson(it.value().toObject());
    }
    for (const auto &v : obj["chunks"].toArray()) m.chunks.append(AudioChunkRef::fromJson(v.toObject()));
    for (const auto &v : obj["gaps"].toArray()) m.gaps.append(TakeGap::fromJson(v.toObject()));
    for (const auto &v : obj["epochs"].toArray()) m.epochs.append(ProviderEpoch::fromJson(v.toObject()));
    for (const auto &v : obj["playoutIntervals"].toArray()) m.playoutIntervals.append(PlayoutInterval::fromJson(v.toObject()));
    for (const auto &v : obj["unreferencedValidChunks"].toArray()) m.unreferencedValidChunks.append(v.toString());
    return m;
}

} // namespace OratoV2
