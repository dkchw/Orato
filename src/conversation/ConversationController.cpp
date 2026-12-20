#include "ConversationController.h"
#include "SecurityUtils.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QDateTime>
#include <QTimer>
#include <algorithm>

namespace OratoV2 {

QString toString(SessionRunState st) {
    switch (st) {
        case SessionRunState::IdleReview: return QStringLiteral("IDLE");
        case SessionRunState::Live: return QStringLiteral("LIVE");
        case SessionRunState::Closing: return QStringLiteral("CLOSING");
        case SessionRunState::Paused: return QStringLiteral("PAUSED");
        case SessionRunState::Sealed: return QStringLiteral("SEALED");
    }
    return QStringLiteral("IDLE");
}

QString toString(ServiceState st) {
    switch (st) {
        case ServiceState::Off: return QStringLiteral("Off");
        case ServiceState::Starting: return QStringLiteral("Connecting…");
        case ServiceState::Ready: return QStringLiteral("Ready");
        case ServiceState::Stopping: return QStringLiteral("Stopping…");
        case ServiceState::Failed: return QStringLiteral("Failed");
    }
    return QStringLiteral("Off");
}

ConversationController::ConversationController(BudgetController *budget,
                                               ResourceMonitor *resources,
                                               IClock *clock,
                                               QObject *parent)
    : QObject(parent)
    , m_budget(budget)
    , m_resources(resources)
    , m_clock(clock ? clock : &m_defaultClock) {
    m_timeline = std::make_unique<TimelineIndex>(this);
    m_playout = std::make_unique<PlayoutTracker>(nullptr, this);
    m_player = std::make_unique<ConversationPlayer>(this);
    m_liveVoiceOutput = std::make_unique<LiveVoiceOutput>(m_clock, this);

    connect(m_liveVoiceOutput.get(), &LiveVoiceOutput::playbackStarted,
            this, &ConversationController::handleLivePlaybackStarted);
    connect(m_liveVoiceOutput.get(), &LiveVoiceOutput::playbackProgress,
            this, &ConversationController::handleLivePlaybackProgress);
    connect(m_liveVoiceOutput.get(), &LiveVoiceOutput::playbackDrained,
            this, &ConversationController::handleLivePlaybackDrained);
    connect(m_liveVoiceOutput.get(), &LiveVoiceOutput::outputError,
            this, &ConversationController::handleLiveOutputError);

    m_watchdogTimer.setInterval(1000);
    connect(&m_watchdogTimer, &QTimer::timeout, this, &ConversationController::tickWatchdog);

    m_closingTimer.setSingleShot(true);
    m_closingTimer.setInterval(2000);
    connect(&m_closingTimer, &QTimer::timeout, this, [this]() {
        if (m_waitingVoiceClose) { m_waitingVoiceClose = false; m_voiceState = ServiceState::Off; }
        if (m_waitingCaptionsClose) { m_waitingCaptionsClose = false; m_captionsState = ServiceState::Off; }
        if (m_waitingTextClose) { m_waitingTextClose = false; m_textState = ServiceState::Off; }
        checkClosingComplete();
    });
}

void ConversationController::setCaptureHooks(StartCaptureFn startFn, StopCaptureFn stopFn) {
    m_startCaptureFn = std::move(startFn);
    m_stopCaptureFn = std::move(stopFn);
}

void ConversationController::setVoiceStartHook(StartVoiceFn startFn) {
    m_startVoiceFn = std::move(startFn);
}

void ConversationController::setCaptionsStartHook(StartCaptionsFn startFn) {
    m_startCaptionsFn = std::move(startFn);
}

bool ConversationController::isVoiceGenValid(quint64 callbackGen) const {
    return callbackGen == m_voiceGen.load();
}

bool ConversationController::isCaptionsGenValid(quint64 callbackGen) const {
    return callbackGen == m_captionsGen.load();
}

bool ConversationController::isTextGenValid(quint64 callbackGen) const {
    return callbackGen == m_textGen.load();
}

ConversationController::~ConversationController() {
    closeTake();
}

qint64 ConversationController::currentTakeUs() const {
    if (!m_takeOpen) return 0;
    return std::max<qint64>(0, m_clock->monotonicUs() - m_takeOriginMonoUs);
}

bool ConversationController::openTake(const QString &sessionDir,
                                      const QString &takeDir,
                                      const QString &sessionId,
                                      const QString &takeId,
                                      const QString &threadId,
                                      const QString &title,
                                      bool recoverIfNeeded) {
    closeTake();

    m_sessionDir = sessionDir;
    m_takeDir = takeDir;
    m_sessionId = sessionId;
    m_takeId = takeId;
    m_threadId = threadId;
    m_title = title;

    SecurityUtils::ensurePrivateDir(m_sessionDir);
    SecurityUtils::ensurePrivateDir(m_takeDir);

    TakeManifest mf;
    bool loaded = TrackWriter::loadManifest(m_takeDir, mf);
    if (loaded && recoverIfNeeded && (mf.status == "open" || mf.status == "error")) {
        bool wasRec = false;
        mf = TrackWriter::recoverTakeDirectory(m_takeDir, &wasRec);
        if (wasRec) {
            emit warningBanner(tr("Take recovered after incomplete write. Gaps have been labelled."));
        }
    } else if (!loaded) {
        mf.schema = kManifestSchemaVersion;
        mf.sessionId = sessionId;
        mf.takeId = takeId;
        mf.threadId = threadId;
        mf.title = title;
        mf.startUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
        mf.updatedUtc = mf.startUtc;
        mf.status = QStringLiteral("idle");
        SecurityUtils::writeFileAtomic(m_takeDir + "/manifest.json",
                                       QJsonDocument(mf.toJson()).toJson(QJsonDocument::Indented), true);
    }

    m_writer = std::make_unique<TrackWriter>(m_takeDir, mf);
    connect(m_writer.get(), &TrackWriter::diskErrorOccurred, this, [this](const QString &msg) {
        pauseAll(QStringLiteral("disk_error"));
        emit diskErrorStopped(msg);
    });
    connect(m_writer.get(), &TrackWriter::blockDropped, this, [this](TrackKind, qint64 total) {
        if (m_resources) m_resources->setDroppedBlocks(total);
    });

    m_fanout = std::make_unique<AudioFanout>(m_writer.get(), this);
    m_playout->setWriter(m_writer.get());
    m_timeline->loadFromDirectory(m_takeDir);
    m_timeline->setManifest(mf);

    m_journal = std::make_unique<ThreadJournal>(m_sessionDir);
    m_journal->setThreadId(threadId);
    m_journal->load();

    if (m_resources) m_resources->setArchiveDirectory(m_takeDir);

    m_player->loadTake(m_takeDir, mf);
    m_takeOriginMonoUs = m_clock->monotonicUs() - mf.durationUs;
    m_accumulatedLiveSec = 0;
    m_accumulatedVoiceSec = 0;
    m_accumulatedCaptionsSec = 0;
    m_responsesWithAudio.clear();
    m_takeOpen = true;

    // Opening ALWAYS starts in IdleReview or Sealed — NEVER starts mic or paid connections!
    m_micActive = false;
    m_micMuted = false;
    m_localRecordingActive = false;
    m_voiceConnected = false;
    m_captionsConnected = false;
    m_textStreaming = false;
    m_voiceState = ServiceState::Off;
    m_captionsState = ServiceState::Off;
    m_localState = ServiceState::Off;
    m_textState = ServiceState::Off;
    m_lastVoiceError.clear();
    m_lastCaptionsError.clear();
    m_lastLocalError.clear();
    m_activeRunId.clear();
    m_activeVoiceEpochId.clear();
    m_activeCaptionsEpochId.clear();
    m_activeResponseId.clear();
    m_runState = (mf.status == "sealed") ? SessionRunState::Sealed : SessionRunState::IdleReview;
    m_runGeneration.fetch_add(1);
    m_voiceGen.store(m_runGeneration.load());
    m_captionsGen.store(m_runGeneration.load());
    m_textGen.store(m_runGeneration.load());

    emit cuesUpdated();
    emit stateChanged();
    return true;
}

void ConversationController::closeTake() {
    if (!m_takeOpen) return;
    // Stop active work safely first — NEVER mutate an idle, paused, or sealed take!
    if (hasAnyActiveActivity()) {
        pauseAll(QStringLiteral("take_closed"));
    }
    m_watchdogTimer.stop();
    m_closingTimer.stop();
    if (m_liveVoiceOutput) m_liveVoiceOutput->flushAll();
    if (m_writer) {
        if (m_runState != SessionRunState::Sealed && m_timeline) {
            m_timeline->persistToWriter(m_writer.get());
        }
        m_writer->stopAndFlush(false);
        m_writer.reset();
    }
    m_fanout.reset();
    m_playout->setWriter(nullptr);
    m_player->unload();
    m_takeOpen = false;
}

void ConversationController::setCaptionsVisible(bool visible) {
    // Hiding captions is strictly a display toggle — ZERO billing effect!
    m_captionsVisible = visible;
    emit stateChanged();
}

qint64 ConversationController::activeRunElapsedSeconds() const {
    // Count local-only time as well as cloud time whenever a run is Live (R5)!
    qint64 total = m_accumulatedLiveSec;
    if (m_runState == SessionRunState::Live) {
        total += std::max<qint64>(0, (m_clock->monotonicUs() - m_runStartMonoUs) / 1'000'000LL);
    }
    return total;
}

qint64 ConversationController::activeVoiceElapsedSeconds() const {
    qint64 total = m_accumulatedVoiceSec;
    if (m_voiceConnected) {
        total += std::max<qint64>(0, (m_clock->monotonicUs() - m_voiceStartMonoUs) / 1'000'000LL);
    }
    return total;
}

qint64 ConversationController::activeCaptionsElapsedSeconds() const {
    qint64 total = m_accumulatedCaptionsSec;
    if (m_captionsConnected) {
        total += std::max<qint64>(0, (m_clock->monotonicUs() - m_captionsStartMonoUs) / 1'000'000LL);
    }
    return total;
}

qint64 ConversationController::remainingTimerSeconds() const {
    qint64 rem = -1;
    if (m_timeLimitSec > 0) {
        rem = std::max<qint64>(0, m_timeLimitSec - activeRunElapsedSeconds());
    }
    if (m_stopTimeUtc.isValid()) {
        qint64 wallRem = std::max<qint64>(0, m_clock->utcNow().secsTo(m_stopTimeUtc));
        rem = (rem < 0) ? wallRem : std::min(rem, wallRem);
    }
    return rem;
}

QList<ServiceKind> ConversationController::activeServices() const {
    QList<ServiceKind> list;
    if (m_localRecordingActive) list.append(ServiceKind::LocalRecording);
    if (m_voiceConnected) list.append(ServiceKind::SophonVoice);
    if (m_captionsConnected) list.append(ServiceKind::SonioxCaptions);
    if (m_textStreaming) list.append(ServiceKind::OpenRouterText);
    return list;
}

QString ConversationController::statusSummaryText() const {
    if (m_runState == SessionRunState::Closing) {
        return tr("Closing connections · Final charges pending");
    }
    if (m_runState == SessionRunState::Sealed) {
        return tr("Sealed · Mic off · Cloud off · $0/h");
    }
    QStringList parts;
    parts << (m_micActive ? (m_micMuted ? (m_voiceConnected ? tr("Muted · still billable") : tr("Mic muted")) : tr("Mic live")) : tr("Mic off"));
    if (m_localRecordingActive) parts << tr("Recording locally");
    else if (m_runState == SessionRunState::Paused) parts << tr("Recording paused");

    if (m_voiceConnected && m_captionsConnected) {
        QString vTxt = (m_voiceState == ServiceState::Starting) ? tr("Voice connecting…") : tr("Voice on");
        QString cTxt = (m_captionsState == ServiceState::Starting) ? tr("Captions connecting…") : tr("Captions on");
        parts << QString("%1 · %2").arg(vTxt, cTxt);
    } else if (m_voiceConnected) {
        parts << ((m_voiceState == ServiceState::Starting) ? tr("Voice connecting… · Captions off") : tr("Voice on · Captions off"));
    } else if (m_captionsConnected) {
        parts << ((m_captionsState == ServiceState::Starting) ? tr("Voice off · Captions connecting…") : tr("Voice off · Captions on"));
    } else {
        parts << tr("Cloud off");
    }

    if (m_budget) {
        qint64 rate = m_budget->combinedHourlyRateMicroUsd(activeServices());
        parts << (rate > 0 ? QString("~%1/h").arg(formatMicroUsd(rate, 3)) : QStringLiteral("$0/h"));
    }
    if (m_hasPendingCharges) parts << tr("Final charges pending");
    return parts.join(QStringLiteral(" · "));
}

bool ConversationController::startWithSelection(const ResumeSelection &sel, QString *errorOut) {
    if (!m_takeOpen) {
        if (errorOut) *errorOut = tr("No conversation take is open.");
        return false;
    }
    if (m_runState == SessionRunState::Sealed) {
        if (errorOut) *errorOut = tr("This take is sealed. Use 'Continue in new take' to keep speaking.");
        return false;
    }
    if (!sel.localRecording && !sel.sophonVoice && !sel.sonioxCaptions && !sel.openRouterTextOnly) {
        if (errorOut) *errorOut = tr("Select at least one mode to start.");
        return false;
    }

    const bool needsMic = sel.localRecording || sel.sophonVoice || sel.sonioxCaptions;

    // 1. Verify budget & availability BEFORE starting hardware or sockets!
    ReservationResult voiceRes, capRes;
    if (sel.sophonVoice && !m_budget) {
        if (errorOut) *errorOut = tr("Budget controller unavailable.");
        return false;
    }
    if (sel.sonioxCaptions && !m_budget) {
        if (errorOut) *errorOut = tr("Budget controller unavailable.");
        return false;
    }

    // 2. Confirm microphone REALLY opens BEFORE reserving funds or dispatching paid cloud requests (R3)!
    if (needsMic && m_startCaptureFn) {
        QString capErr;
        if (!m_startCaptureFn(m_takeId, &capErr)) {
            m_localState = ServiceState::Failed;
            m_lastLocalError = capErr.isEmpty() ? tr("Microphone could not be opened.") : capErr;
            if (errorOut) *errorOut = m_lastLocalError;
            emit serviceStatusChanged(ServiceKind::LocalRecording, ServiceState::Failed, m_lastLocalError);
            emit warningBanner(m_lastLocalError);
            emit stateChanged();
            return false;
        }
    }

    // 3. Reserve budget strictly BEFORE opening any paid connection!
    if (sel.sophonVoice) {
        voiceRes = m_budget->reserveLiveInterval(ServiceKind::SophonVoice, m_takeId,
                                                 QStringLiteral("sophon"), m_settings.sophonModel);
        if (!voiceRes.allowed) {
            if (needsMic && m_stopCaptureFn) m_stopCaptureFn(QStringLiteral("budget_denied"));
            if (errorOut) *errorOut = voiceRes.denyReason;
            return false;
        }
    }
    if (sel.sonioxCaptions) {
        capRes = m_budget->reserveLiveInterval(ServiceKind::SonioxCaptions, m_takeId,
                                               QStringLiteral("soniox"), m_settings.sonioxModel);
        if (!capRes.allowed) {
            if (!voiceRes.reservationId.isEmpty()) m_budget->releaseReservation(voiceRes.reservationId, QStringLiteral("captions_budget_denied"));
            if (needsMic && m_stopCaptureFn) m_stopCaptureFn(QStringLiteral("budget_denied"));
            if (errorOut) *errorOut = capRes.denyReason;
            return false;
        }
    }

    // 4. Advance generations & allocate controller-owned run/epoch IDs (never reset take origin!)
    // Cancel any stale closing timer from a previous pause/stop so it cannot flip live state to Off!
    m_closingTimer.stop();
    m_waitingVoiceClose = false;
    m_waitingCaptionsClose = false;
    m_waitingTextClose = false;

    const quint64 gen = m_runGeneration.fetch_add(1) + 1;
    m_voiceGen.store(gen);
    m_captionsGen.store(gen);
    m_textGen.store(gen);
    m_activeRunId = newId("run");
    m_writer->start();

    if (!m_openPauseGapId.isEmpty()) {
        closeGapIfOpen(m_openPauseGapId, currentTakeUs());
        m_openPauseGapId.clear();
    }

    m_allowAutoRenewal = sel.allowAutoRenewalForRun;
    m_allowReconnect = sel.allowReconnectThisRun;
    m_keepLocalOnBudgetCutoff = sel.keepRecordingOnBudgetCutoff;
    m_timeLimitSec = (sel.timeLimitMinutes > 0) ? (sel.timeLimitMinutes * 60LL) : 0;
    m_stopTimeUtc = sel.stopTimeUtc;
    m_idleTimeoutSec = sel.idleTimeoutSeconds;
    m_runStartMonoUs = m_clock->monotonicUs();
    m_lastActivityMonoUs = m_runStartMonoUs;
    m_lastVoiceError.clear();
    m_lastCaptionsError.clear();
    m_lastLocalError.clear();

    if (needsMic) {
        m_localRecordingActive = true;
        m_micActive = true;
        m_micMuted = false;
        m_localState = ServiceState::Ready;
    }

    QStringList startWarnings;
    m_fanout->resetForNewEpoch(gen, QString());

    if (sel.sophonVoice) {
        const QString epochId = newId("sophon_ep");
        // Set active state & epoch BEFORE calling hook so synchronous ready/error callbacks aren't clobbered!
        m_voiceConnected = true;
        m_voiceStartMonoUs = m_clock->monotonicUs();
        m_activeVoiceReservationId = voiceRes.reservationId;
        m_activeVoiceEpochId = epochId;
        m_voiceState = m_startVoiceFn ? ServiceState::Starting : ServiceState::Ready;
        m_fanout->setSophonQueueEnabled(true);
        m_fanout->setSendSilenceWhenMuted(true);

        bool started = true;
        QString vErr;
        if (m_startVoiceFn) {
            started = m_startVoiceFn(m_voiceGen.load(), epochId, m_takeId, sel, voiceRes.reservationId, &vErr);
        }
        if (!started) {
            m_voiceConnected = false;
            m_activeVoiceReservationId.clear();
            m_activeVoiceEpochId.clear();
            m_fanout->setSophonQueueEnabled(false);
            m_fanout->setSendSilenceWhenMuted(false);
            m_budget->releaseReservation(voiceRes.reservationId, QStringLiteral("voice_start_failed"));
            m_voiceState = ServiceState::Failed;
            m_lastVoiceError = vErr.isEmpty() ? tr("Sophon voice failed to start.") : vErr;
            startWarnings.append(m_lastVoiceError);
            emit serviceStatusChanged(ServiceKind::SophonVoice, ServiceState::Failed, m_lastVoiceError);
        } else if (m_voiceConnected) {
            ProviderEpoch ep;
            ep.epochId = epochId;
            ep.service = ServiceKind::SophonVoice;
            ep.model = m_settings.sophonModel;
            ep.startedAtUs = currentTakeUs();
            ep.startUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
            ep.status = QStringLiteral("active");
            ep.continuitySummarySent = sel.sendContinuitySummary;
            ep.continuitySummaryText = sel.sendContinuitySummary ? sel.continuitySummaryText : QString();
            m_timeline->addOrUpdateEpoch(ep);
            emit serviceStatusChanged(ServiceKind::SophonVoice, m_voiceState, QString());
        }
    }

    if (sel.sonioxCaptions) {
        const QString epochId = newId("soniox_ep");
        // Set active state & epoch BEFORE calling hook so synchronous ready/error callbacks aren't clobbered!
        m_captionsConnected = true;
        m_captionsStartMonoUs = m_clock->monotonicUs();
        m_activeCaptionsReservationId = capRes.reservationId;
        m_activeCaptionsEpochId = epochId;
        m_captionsState = m_startCaptionsFn ? ServiceState::Starting : ServiceState::Ready;
        m_fanout->setSonioxQueueEnabled(true);

        bool started = true;
        QString cErr;
        if (m_startCaptionsFn) {
            started = m_startCaptionsFn(m_captionsGen.load(), epochId, m_takeId, sel, capRes.reservationId, &cErr);
        }
        if (!started) {
            m_captionsConnected = false;
            m_activeCaptionsReservationId.clear();
            m_activeCaptionsEpochId.clear();
            m_fanout->setSonioxQueueEnabled(false);
            m_budget->releaseReservation(capRes.reservationId, QStringLiteral("captions_start_failed"));
            m_captionsState = ServiceState::Failed;
            m_lastCaptionsError = cErr.isEmpty() ? tr("Soniox captions failed to start.") : cErr;
            startWarnings.append(m_lastCaptionsError);
            emit serviceStatusChanged(ServiceKind::SonioxCaptions, ServiceState::Failed, m_lastCaptionsError);
        } else if (m_captionsConnected) {
            ProviderEpoch ep;
            ep.epochId = epochId;
            ep.service = ServiceKind::SonioxCaptions;
            ep.model = m_settings.sonioxModel;
            ep.startedAtUs = currentTakeUs();
            ep.startUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
            ep.status = QStringLiteral("active");
            m_timeline->addOrUpdateEpoch(ep);
            emit serviceStatusChanged(ServiceKind::SonioxCaptions, m_captionsState, QString());
        }
    }

    if (!m_localRecordingActive && !m_voiceConnected && !m_captionsConnected && !sel.openRouterTextOnly) {
        if (errorOut) *errorOut = startWarnings.join(QStringLiteral("\n"));
        emit stateChanged();
        return false;
    }

    m_runState = SessionRunState::Live;
    m_writer->updateManifestMetadata([](TakeManifest &m) { m.status = QStringLiteral("open"); });

    recordEvent(QStringLiteral("run_started"), QJsonObject{
        {"runId", m_activeRunId},
        {"localRecording", m_localRecordingActive},
        {"voice", m_voiceConnected},
        {"captions", m_captionsConnected},
        {"timeLimitSec", m_timeLimitSec},
        {"autoRenewal", m_allowAutoRenewal}
    });

    if (!startWarnings.isEmpty()) {
        emit warningBanner(startWarnings.join(QStringLiteral(" · ")));
    }

    m_watchdogTimer.start();
    emit stateChanged();
    return true;
}

void ConversationController::stopReply() {
    // Immediately silence live voice output & saved player, purge queued sound, keep partial text!
    m_player->pause();
    if (!m_activeResponseId.isEmpty()) {
        bool unc = false;
        qint64 consumed = m_liveVoiceOutput
            ? m_liveVoiceOutput->cancelResponse(m_activeResponseId, &unc)
            : m_playout->renderedFrameCount(m_activeResponseId);
        if (consumed == 0 && m_playout->renderedFrameCount(m_activeResponseId) > 0) {
            consumed = m_playout->renderedFrameCount(m_activeResponseId);
        }
        PlayoutInterval pi = m_playout->cancelResponse(m_activeResponseId, consumed, unc, QStringLiteral("stop_reply"));
        if (m_timeline) m_timeline->addPlayoutInterval(pi);
        recordEvent(QStringLiteral("stop_reply"), QJsonObject{{"playedFrames", pi.playedFrameCount}, {"discardedFrames", pi.discardedFrameCount}}, QString(), m_activeResponseId);
        emit cancelReplyAdapterRequested(m_activeResponseId);
        m_playout->releaseResponseBuffers(m_activeResponseId);
        m_activeResponseId.clear();
    }
    if (m_textStreaming) {
        m_textGen.fetch_add(1);
        if (!m_activeTextMessageId.isEmpty() && m_journal) {
            ThreadMessage msg;
            if (m_journal->messageById(m_activeTextMessageId, msg)) {
                msg.state = DeliveryState::Interrupted;
                m_journal->appendOrUpdate(msg);
                emit messageAddedOrUpdated(msg);
            }
        }
        m_textStreaming = false;
        m_waitingTextClose = false;
        m_textState = ServiceState::Off;
        emit cancelTextAdapterRequested();
    }
    if (m_voiceConnected || m_captionsConnected) {
        emit warningBanner(tr("Reply stopped. Live stream(s) remain active and billable — use Voice off / Stop cloud / Pause all to stop billing."));
    }
    emit stateChanged();
}

void ConversationController::setMicMuted(bool muted) {
    if (m_micMuted == muted) return;
    m_micMuted = muted;
    if (m_fanout) {
        m_fanout->setMuted(muted);
        m_fanout->setSendSilenceWhenMuted(m_voiceConnected);
    }
    qint64 nowUs = currentTakeUs();
    if (muted) {
        m_openMuteGapId = newId("gap_mute");
        TakeGap g{m_openMuteGapId, nowUs, nowUs, QStringLiteral("muted"),
                  m_voiceConnected ? QStringLiteral("Muted · still billable (continuity silence)") : QStringLiteral("Mic muted")};
        m_timeline->addGap(g);
        recordEvent(QStringLiteral("mic_muted"), QJsonObject{{"stillBillable", m_voiceConnected}});
    } else {
        if (!m_openMuteGapId.isEmpty()) {
            closeGapIfOpen(m_openMuteGapId, nowUs);
            m_openMuteGapId.clear();
        }
        recordEvent(QStringLiteral("mic_unmuted"));
    }
    emit stateChanged();
}

void ConversationController::closeEpochRecord(const QString &epochId, const QString &reason) {
    if (epochId.isEmpty() || !m_timeline) return;
    for (auto ep : m_timeline->epochs()) {
        if (ep.epochId == epochId) {
            ep.endedAtUs = currentTakeUs();
            ep.endUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
            ep.status = QStringLiteral("closed");
            ep.disconnectReason = reason;
            m_timeline->addOrUpdateEpoch(ep);
            break;
        }
    }
}

void ConversationController::turnVoiceOff(const QString &reason) {
    if (!m_voiceConnected && m_voiceState != ServiceState::Starting) return;
    // Invalidate ONLY Sophon's generation so Soniox captions stay healthy (R4)!
    m_voiceGen.fetch_add(1);
    m_allowAutoRenewal = false;
    m_voiceConnected = false;
    m_waitingVoiceClose = true;
    m_voiceState = ServiceState::Stopping;
    m_hasPendingCharges = true;
    if (m_liveVoiceOutput) m_liveVoiceOutput->flushAll();
    if (!m_activeResponseId.isEmpty()) {
        qint64 consumed = m_playout->renderedFrameCount(m_activeResponseId);
        PlayoutInterval pi = m_playout->cancelResponse(m_activeResponseId, consumed, true, reason);
        if (m_timeline) m_timeline->addPlayoutInterval(pi);
        m_playout->releaseResponseBuffers(m_activeResponseId);
        m_activeResponseId.clear();
    }
    if (m_fanout) {
        m_fanout->setSophonQueueEnabled(false);
        m_fanout->setSendSilenceWhenMuted(false);
    }
    const qint64 vElapsed = activeVoiceElapsedSeconds();
    m_accumulatedVoiceSec = vElapsed;
    if (!m_activeVoiceReservationId.isEmpty() && m_budget) {
        m_budget->markPending(m_activeVoiceReservationId,
                              m_budget->combinedHourlyRateMicroUsd({ServiceKind::SophonVoice}) * vElapsed / 3600,
                              static_cast<double>(vElapsed));
        m_activeVoiceReservationId.clear();
    }
    closeEpochRecord(m_activeVoiceEpochId, reason);
    m_activeVoiceEpochId.clear();
    recordEvent(QStringLiteral("voice_off"), QJsonObject{{"reason", reason}});
    emit serviceStatusChanged(ServiceKind::SophonVoice, ServiceState::Stopping, QString());
    emit stopVoiceAdapterRequested(reason);
    m_closingTimer.start();
    emit stateChanged();
}

void ConversationController::turnCaptionsOff(const QString &reason) {
    if (!m_captionsConnected && m_captionsState != ServiceState::Starting) return;
    // Invalidate ONLY Soniox's generation so Sophon voice stays healthy (R4)!
    m_captionsGen.fetch_add(1);
    m_captionsConnected = false;
    m_waitingCaptionsClose = true;
    m_captionsState = ServiceState::Stopping;
    m_hasPendingCharges = true;
    if (m_fanout) m_fanout->setSonioxQueueEnabled(false);
    const qint64 cElapsed = activeCaptionsElapsedSeconds();
    m_accumulatedCaptionsSec = cElapsed;
    if (!m_activeCaptionsReservationId.isEmpty() && m_budget) {
        m_budget->markPending(m_activeCaptionsReservationId,
                              m_budget->combinedHourlyRateMicroUsd({ServiceKind::SonioxCaptions}) * cElapsed / 3600,
                              static_cast<double>(cElapsed));
        m_activeCaptionsReservationId.clear();
    }
    closeEpochRecord(m_activeCaptionsEpochId, reason);
    m_activeCaptionsEpochId.clear();
    recordEvent(QStringLiteral("captions_off"), QJsonObject{{"reason", reason}});
    emit serviceStatusChanged(ServiceKind::SonioxCaptions, ServiceState::Stopping, QString());
    emit stopCaptionsAdapterRequested(reason);
    m_closingTimer.start();
    emit stateChanged();
}

void ConversationController::stopCloud(const QString &reason) {
    // Fence all cloud service generations FIRST before any network or disk work!
    m_voiceGen.fetch_add(1);
    m_captionsGen.fetch_add(1);
    m_textGen.fetch_add(1);
    m_allowAutoRenewal = false;
    m_allowReconnect = false;

    const bool hadVoice = m_voiceConnected || m_voiceState == ServiceState::Starting;
    const bool hadCap = m_captionsConnected || m_captionsState == ServiceState::Starting;
    const bool hadText = m_textStreaming;

    if (hadVoice) turnVoiceOff(reason);
    if (hadCap) turnCaptionsOff(reason);
    if (hadText) {
        stopReply();
        m_waitingTextClose = false;
    }
    if (m_fanout) m_fanout->purgeAllProviderQueues();
    if (m_liveVoiceOutput) m_liveVoiceOutput->flushAll();

    // Crucial rule: preserve an already-active LOCAL recording WITHOUT stopping/restarting AudioRecorder!
    if (m_localRecordingActive) {
        recordEvent(QStringLiteral("cloud_stopped_local_continues"), QJsonObject{{"reason", reason}});
        emit warningBanner(tr("Cloud stopped. Recording locally continues — intervening audio will NOT be uploaded automatically."));
    } else if (m_runState == SessionRunState::Live) {
        m_runState = SessionRunState::Paused;
    }

    emit stopCloudAdaptersRequested(reason);
    emit stateChanged();
}

void ConversationController::pauseAll(const QString &reason) {
    if (!m_takeOpen) return;

    // R2: Pausing a sealed, idle, or already-paused take with NO active activity MUST NOT overwrite status or add gaps!
    const bool hadActive = hasAnyActiveActivity();
    if (m_runState == SessionRunState::Sealed) {
        if (m_textStreaming) {
            m_textGen.fetch_add(1);
            m_textStreaming = false;
            emit cancelTextAdapterRequested();
        }
        return;
    }
    if (!hadActive) {
        return;
    }

    // STOP WINS EVERY RACE: invalidate ALL generations, cancel renewals/retries, purge queues FIRST!
    m_runGeneration.fetch_add(1);
    m_voiceGen.fetch_add(1);
    m_captionsGen.fetch_add(1);
    m_textGen.fetch_add(1);
    m_allowAutoRenewal = false;
    m_allowReconnect = false;

    if (m_runState == SessionRunState::Live) {
        m_accumulatedLiveSec += std::max<qint64>(0, (m_clock->monotonicUs() - m_runStartMonoUs) / 1'000'000LL);
    }

    const bool hadRemote = m_voiceConnected || m_captionsConnected || m_textStreaming;
    if (m_voiceConnected || m_voiceState == ServiceState::Starting) {
        m_accumulatedVoiceSec += m_voiceConnected ? std::max<qint64>(0, (m_clock->monotonicUs() - m_voiceStartMonoUs) / 1'000'000LL) : 0;
        m_waitingVoiceClose = true;
        m_voiceConnected = false;
        m_voiceState = ServiceState::Stopping;
        m_hasPendingCharges = true;
        closeEpochRecord(m_activeVoiceEpochId, reason);
        m_activeVoiceEpochId.clear();
    }
    if (m_captionsConnected || m_captionsState == ServiceState::Starting) {
        m_accumulatedCaptionsSec += m_captionsConnected ? std::max<qint64>(0, (m_clock->monotonicUs() - m_captionsStartMonoUs) / 1'000'000LL) : 0;
        m_waitingCaptionsClose = true;
        m_captionsConnected = false;
        m_captionsState = ServiceState::Stopping;
        m_hasPendingCharges = true;
        closeEpochRecord(m_activeCaptionsEpochId, reason);
        m_activeCaptionsEpochId.clear();
    }
    if (m_textStreaming) {
        m_waitingTextClose = true;
        m_textStreaming = false;
        m_textState = ServiceState::Off;
        if (!m_activeTextMessageId.isEmpty() && m_journal) {
            ThreadMessage msg;
            if (m_journal->messageById(m_activeTextMessageId, msg)) {
                msg.state = DeliveryState::Interrupted;
                m_journal->appendOrUpdate(msg);
                emit messageAddedOrUpdated(msg);
            }
        }
        emit cancelTextAdapterRequested();
    }

    if (!m_activeVoiceReservationId.isEmpty() && m_budget) {
        m_budget->markPending(m_activeVoiceReservationId,
                              m_budget->combinedHourlyRateMicroUsd({ServiceKind::SophonVoice}) * m_accumulatedVoiceSec / 3600,
                              static_cast<double>(m_accumulatedVoiceSec));
        m_activeVoiceReservationId.clear();
    }
    if (!m_activeCaptionsReservationId.isEmpty() && m_budget) {
        m_budget->markPending(m_activeCaptionsReservationId,
                              m_budget->combinedHourlyRateMicroUsd({ServiceKind::SonioxCaptions}) * m_accumulatedCaptionsSec / 3600,
                              static_cast<double>(m_accumulatedCaptionsSec));
        m_activeCaptionsReservationId.clear();
    }

    m_micActive = false;
    m_localRecordingActive = false;
    m_localState = ServiceState::Off;
    if (m_stopCaptureFn) m_stopCaptureFn(reason);
    m_player->pause();
    if (m_liveVoiceOutput) m_liveVoiceOutput->flushAll();
    m_playout->cancelAllActive(reason);
    if (m_fanout) {
        m_fanout->setSophonQueueEnabled(false);
        m_fanout->setSonioxQueueEnabled(false);
        m_fanout->purgeAllProviderQueues();
    }
    m_watchdogTimer.stop();

    qint64 nowUs = currentTakeUs();
    if (m_openPauseGapId.isEmpty()) {
        m_openPauseGapId = newId("gap_pause");
        m_timeline->addGap({m_openPauseGapId, nowUs, nowUs, QStringLiteral("paused"), reason});
    }
    recordEvent(QStringLiteral("pause_all"), QJsonObject{{"reason", reason}});
    if (m_writer) {
        m_timeline->persistToWriter(m_writer.get());
        m_writer->updateManifestMetadata([](TakeManifest &m) { m.status = QStringLiteral("paused"); });
        m_writer->checkpoint(false);
    }

    m_runState = hadRemote ? SessionRunState::Closing : SessionRunState::Paused;
    if (hadRemote) m_closingTimer.start();
    emit stopAllAdaptersRequested(reason);
    emit stateChanged();
}

void ConversationController::notifyRemoteServiceClosed(ServiceKind service) {
    if (service == ServiceKind::SophonVoice) {
        // Unexpected remote drop while still marked live -> fail truthfully & stop billing!
        if (m_voiceConnected && !m_waitingVoiceClose) {
            notifyServiceError(ServiceKind::SophonVoice, 0, tr("Voice connection closed by server."));
            return;
        }
        m_waitingVoiceClose = false;
        if (!m_voiceConnected && m_voiceState != ServiceState::Failed) m_voiceState = ServiceState::Off;
    }
    if (service == ServiceKind::SonioxCaptions) {
        if (m_captionsConnected && !m_waitingCaptionsClose) {
            notifyServiceError(ServiceKind::SonioxCaptions, 0, tr("Captions connection closed by server."));
            return;
        }
        m_waitingCaptionsClose = false;
        if (!m_captionsConnected && m_captionsState != ServiceState::Failed) m_captionsState = ServiceState::Off;
    }
    if (service == ServiceKind::OpenRouterText) {
        m_waitingTextClose = false;
        if (!m_textStreaming) m_textState = ServiceState::Off;
    }
    checkClosingComplete();
}

void ConversationController::checkClosingComplete() {
    if (m_runState == SessionRunState::Closing &&
        !m_waitingVoiceClose && !m_waitingCaptionsClose && !m_waitingTextClose) {
        m_closingTimer.stop();
        m_runState = SessionRunState::Paused;
        emit stateChanged();
    }
}

void ConversationController::notifyServiceReady(ServiceKind service, const QString &epochId) {
    if (service == ServiceKind::SophonVoice && m_voiceConnected &&
        (epochId.isEmpty() || epochId == m_activeVoiceEpochId)) {
        m_voiceState = ServiceState::Ready;
        emit serviceStatusChanged(service, m_voiceState, QString());
        emit stateChanged();
    } else if (service == ServiceKind::SonioxCaptions && m_captionsConnected &&
               (epochId.isEmpty() || epochId == m_activeCaptionsEpochId)) {
        m_captionsState = ServiceState::Ready;
        emit serviceStatusChanged(service, m_captionsState, QString());
        emit stateChanged();
    }
}

void ConversationController::notifyServiceError(ServiceKind service, quint64 callbackGen, const QString &message) {
    if (service == ServiceKind::SophonVoice) {
        if (callbackGen != 0 && !isVoiceGenValid(callbackGen)) return;
        m_voiceConnected = false;
        m_waitingVoiceClose = false;
        m_voiceState = ServiceState::Failed;
        m_lastVoiceError = message;
        if (m_fanout) {
            m_fanout->setSophonQueueEnabled(false);
            m_fanout->setSendSilenceWhenMuted(false);
        }
        if (m_liveVoiceOutput) m_liveVoiceOutput->flushAll();
        if (!m_activeVoiceReservationId.isEmpty() && m_budget) {
            m_budget->markPending(m_activeVoiceReservationId, 0, static_cast<double>(activeVoiceElapsedSeconds()));
            m_activeVoiceReservationId.clear();
        }
        closeEpochRecord(m_activeVoiceEpochId, QStringLiteral("error: ") + message);
        m_activeVoiceEpochId.clear();
        emit serviceStatusChanged(service, m_voiceState, message);
        emit warningBanner(tr("Voice disconnected: %1").arg(message));
        emit stateChanged();
    } else if (service == ServiceKind::SonioxCaptions) {
        if (callbackGen != 0 && !isCaptionsGenValid(callbackGen)) return;
        m_captionsConnected = false;
        m_waitingCaptionsClose = false;
        m_captionsState = ServiceState::Failed;
        m_lastCaptionsError = message;
        if (m_fanout) m_fanout->setSonioxQueueEnabled(false);
        if (!m_activeCaptionsReservationId.isEmpty() && m_budget) {
            m_budget->markPending(m_activeCaptionsReservationId, 0, static_cast<double>(activeCaptionsElapsedSeconds()));
            m_activeCaptionsReservationId.clear();
        }
        closeEpochRecord(m_activeCaptionsEpochId, QStringLiteral("error: ") + message);
        m_activeCaptionsEpochId.clear();
        emit serviceStatusChanged(service, m_captionsState, message);
        emit warningBanner(tr("Captions disconnected: %1").arg(message));
        emit stateChanged();
    }
}

void ConversationController::notifyQueuedRetryReceived(quint64 retryRunGen, ServiceKind service) {
    const bool validGen = (service == ServiceKind::SophonVoice) ? isVoiceGenValid(retryRunGen)
                        : (service == ServiceKind::SonioxCaptions) ? isCaptionsGenValid(retryRunGen)
                        : (retryRunGen == m_runGeneration.load());
    if (!validGen) {
        emit lateCallbackFenced(retryRunGen, QStringLiteral("retry_") + toString(service));
        return;
    }
    if (!m_allowReconnect) {
        emit lateCallbackFenced(retryRunGen, QStringLiteral("retry_disallowed_") + toString(service));
    }
}

void ConversationController::endAndSave() {
    if (!m_takeOpen || m_runState == SessionRunState::Sealed) return;
    if (hasAnyActiveActivity()) {
        pauseAll(QStringLiteral("end_and_save"));
    }
    m_closingTimer.stop();
    m_waitingVoiceClose = false;
    m_waitingCaptionsClose = false;
    m_waitingTextClose = false;
    m_openPauseGapId.clear();

    bool durableOk = true;
    if (m_writer) {
        m_timeline->persistToWriter(m_writer.get());
        m_writer->stopAndFlush(true);
        durableOk = !m_writer->hasFatalDiskError();
        if (durableOk) {
            TakeManifest mf = m_writer->manifest();
            m_player->loadTake(m_takeDir, mf);
        }
    }
    if (durableOk) {
        m_runState = SessionRunState::Sealed;
    } else {
        m_runState = SessionRunState::Paused;
        emit warningBanner(tr("Could not seal take due to a disk error. Your partial data remains paused for retry."));
    }
    emit stateChanged();
}

void ConversationController::onSystemLockOrSuspend() {
    if (m_settings.pauseOnLockOrSuspend && hasAnyActiveActivity()) {
        pauseAll(QStringLiteral("system_lock_or_suspend"));
    }
}

void ConversationController::tickWatchdog() {
    if (m_runState != SessionRunState::Live) return;

    // Update elapsed duration for active paid streams using independent billing clocks
    qint64 elapsed = activeRunElapsedSeconds();
    if (m_budget) {
        if (m_voiceConnected && !m_activeVoiceReservationId.isEmpty()) {
            m_budget->recordActiveStreamElapsed(m_activeVoiceReservationId, ServiceKind::SophonVoice, activeVoiceElapsedSeconds());
        }
        if (m_captionsConnected && !m_activeCaptionsReservationId.isEmpty()) {
            m_budget->recordActiveStreamElapsed(m_activeCaptionsReservationId, ServiceKind::SonioxCaptions, activeCaptionsElapsedSeconds());
        }
        if (m_voiceConnected || m_captionsConnected) {
            QString reason;
            if (m_budget->shouldCutoffNow(m_takeId, activeServices(), elapsed, &reason)) {
                if (m_keepLocalOnBudgetCutoff && m_localRecordingActive) {
                    stopCloud(QStringLiteral("budget_cutoff: ") + reason);
                } else {
                    pauseAll(QStringLiteral("budget_cutoff: ") + reason);
                }
                emit warningBanner(tr("Budget/time cutoff reached: %1").arg(reason));
                return;
            }
        }
    }

    // Timer / wall-clock stop deadline (now applies to local-only runs too — R5!)
    qint64 rem = remainingTimerSeconds();
    if (rem == 0) {
        pauseAll(QStringLiteral("timer_expired"));
        emit warningBanner(tr("Session timer expired — paused all activity."));
        return;
    }

    // Idle countdown (only resets on speech activity or user actions, NEVER on silent blocks!)
    if (m_idleTimeoutSec > 0 && (m_voiceConnected || m_captionsConnected || m_localRecordingActive)) {
        qint64 idleSec = (m_clock->monotonicUs() - m_lastActivityMonoUs) / 1'000'000LL;
        if (idleSec >= m_idleTimeoutSec) {
            pauseAll(QStringLiteral("idle_timeout"));
            emit warningBanner(tr("Idle timeout reached — paused all activity."));
            return;
        }
    }
    emit stateChanged();
}

void ConversationController::onRawMicBlock(const QByteArray &pcmBytes, const AudioFormatSpec &format, qint64 monoUs, bool hasSignal) {
    if (!m_takeOpen || !m_localRecordingActive || !m_fanout) return;
    qint64 startUs = (monoUs >= 0) ? monoUs : currentTakeUs();
    if (hasSignal && !m_micMuted) {
        m_lastActivityMonoUs = m_clock->monotonicUs();
    }
    m_fanout->pushMicBlock(pcmBytes, format, startUs, m_activeVoiceEpochId);
}

bool ConversationController::onAssistantAudioChunk(quint64 callbackRunGen,
                                                   const QString &responseId,
                                                   const QString &epochId,
                                                   const QByteArray &pcmBytes,
                                                   const AudioFormatSpec &format,
                                                   qint64 receivedAtUs,
                                                   int seq,
                                                   const QString &targetTakeId) {
    // Ownership guard: never mutate the active take for a chunk from a different take!
    if (!targetTakeId.isEmpty() && targetTakeId != m_takeId) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("assistant_audio_wrong_take"));
        return false;
    }
    // Always archive received audio even if late/fenced!
    bool allowPlay = m_playout->recordReceivedChunk(responseId, epochId, pcmBytes, format, receivedAtUs, seq);
    if (!isVoiceGenValid(callbackRunGen)) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("assistant_audio"));
        return false;
    }
    if (allowPlay) {
        m_activeResponseId = responseId;
        m_responsesWithAudio.insert(responseId);
        m_lastActivityMonoUs = m_clock->monotonicUs();
        // Phase 3 (R6): Route accepted assistant PCM to live speaker output!
        if (m_liveVoiceOutput) {
            qint64 anchorUs = (receivedAtUs >= 0) ? receivedAtUs : currentTakeUs();
            m_liveVoiceOutput->enqueueAudio(responseId, pcmBytes, format, anchorUs);
        }
    }
    return allowPlay;
}

void ConversationController::onAssistantAudioDone(quint64 callbackRunGen, const QString &responseId) {
    if (!isVoiceGenValid(callbackRunGen)) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("assistant_audio_done"));
        return;
    }
    if (m_liveVoiceOutput && !responseId.isEmpty()) {
        m_liveVoiceOutput->markEndOfStream(responseId);
    }
}

void ConversationController::onAssistantResponseDone(quint64 callbackRunGen, const QString &responseId) {
    if (!isVoiceGenValid(callbackRunGen)) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("assistant_response_done"));
        return;
    }
    if (responseId.isEmpty()) return;
    if (m_responsesWithAudio.contains(responseId)) {
        if (m_liveVoiceOutput) m_liveVoiceOutput->markEndOfStream(responseId);
    } else {
        // Text-only turn: ensure cue is finalized cleanly without waiting on audio sink
        TranscriptCue c;
        if (m_timeline && m_timeline->cueById(responseId, c) && !c.isFinal) {
            qint64 nowUs = currentTakeUs();
            m_timeline->commitFinalCue(c.cueId, SpeakerRole::Assistant, TrackKind::Rendered,
                                       c.startUs > 0 ? c.startUs : nowUs,
                                       std::max(c.endUs, nowUs),
                                       c.currentText(), c.currentSource(), -1.0, c.language,
                                       TimingQuality::PlayheadEstimated, {}, c.epochId, responseId);
            if (m_timeline->cueById(responseId, c)) syncCueToJournal(c);
            emit cuesUpdated();
        }
        if (m_activeResponseId == responseId) m_activeResponseId.clear();
    }
}

void ConversationController::handleLivePlaybackStarted(const QString &responseId, qint64 startedAtTakeUs, qint64 latencyUs, bool) {
    if (m_playout) {
        m_playout->markPlaybackStarted(responseId, startedAtTakeUs, latencyUs);
    }
}

void ConversationController::handleLivePlaybackProgress(const QString &responseId, qint64 consumedNativeFrames, bool) {
    if (m_playout) {
        m_playout->commitProgress(responseId, consumedNativeFrames);
    }
}

void ConversationController::handleLivePlaybackDrained(const QString &responseId, qint64 consumedNativeFrames, qint64 startedAtTakeUs, bool uncertain) {
    PlayoutInterval pi = m_playout->finalizePlayback(responseId, consumedNativeFrames, startedAtTakeUs, uncertain, QStringLiteral("completed"));
    if (m_timeline) {
        m_timeline->addPlayoutInterval(pi);
        TranscriptCue cue;
        if (m_timeline->cueById(responseId, cue)) {
            const QString txt = cue.currentText();
            m_timeline->commitFinalCue(responseId, SpeakerRole::Assistant, TrackKind::Rendered,
                                       pi.renderedStartUs, pi.renderedEndUs,
                                       txt, cue.currentSource().isEmpty() ? QStringLiteral("sophon") : cue.currentSource(),
                                       -1.0, cue.language,
                                       uncertain ? TimingQuality::Uncertain : TimingQuality::PlayheadEstimated,
                                       {}, pi.epochId, responseId);
        } else {
            // Audio-only turn with no transcript text still produces a timed turn (Phase 3)!
            m_timeline->commitFinalCue(responseId, SpeakerRole::Assistant, TrackKind::Rendered,
                                       pi.renderedStartUs, pi.renderedEndUs,
                                       QStringLiteral("(Voice reply — no transcript)"),
                                       QStringLiteral("sophon"), -1.0, QString(),
                                       uncertain ? TimingQuality::Uncertain : TimingQuality::PlayheadEstimated,
                                       {}, pi.epochId, responseId);
        }
        if (m_timeline->cueById(responseId, cue)) syncCueToJournal(cue);
    }
    m_playout->releaseResponseBuffers(responseId);
    m_responsesWithAudio.remove(responseId);
    if (m_activeResponseId == responseId) m_activeResponseId.clear();
    emit cuesUpdated();
    emit stateChanged();
}

void ConversationController::handleLiveOutputError(const QString &responseId, const QString &message) {
    Q_UNUSED(responseId);
    // Stop ONLY voice output visibly while keeping healthy local recording & captions alive (Phase 3)!
    notifyServiceError(ServiceKind::SophonVoice, 0, tr("Speaker output error: %1").arg(message));
}

void ConversationController::onAssistantCancel(quint64 callbackRunGen,
                                                 const QString &responseId,
                                                 qint64 sinkConsumedFramesAtNativeRate,
                                                 bool uncertain,
                                                 const QString &targetTakeId) {
    if (!targetTakeId.isEmpty() && targetTakeId != m_takeId) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("assistant_cancel_wrong_take"));
        return;
    }
    qint64 useConsumed = sinkConsumedFramesAtNativeRate;
    if (m_liveVoiceOutput && m_liveVoiceOutput->activeResponseId() == responseId) {
        bool outUnc = uncertain;
        qint64 localConsumed = m_liveVoiceOutput->cancelResponse(responseId, &outUnc);
        if (sinkConsumedFramesAtNativeRate <= 0) {
            useConsumed = localConsumed;
            uncertain = outUnc;
        }
    }
    PlayoutInterval pi = m_playout->cancelResponse(responseId, useConsumed, uncertain, QStringLiteral("server_cancel"));
    m_timeline->addPlayoutInterval(pi);
    m_playout->releaseResponseBuffers(responseId);
    m_responsesWithAudio.remove(responseId);
    if (m_activeResponseId == responseId) m_activeResponseId.clear();

    // Find matching cue by responseId and mark interrupted with exact played vs received boundaries
    for (const auto &c : m_timeline->cues()) {
        if (c.responseId == responseId) {
            qint64 recvDurUs = (pi.sourceFrameCount * 1'000'000LL) / std::max(1, pi.sampleRateHz);
            m_timeline->markCueInterrupted(c.cueId, pi.renderedEndUs, pi.renderedStartUs + recvDurUs,
                                           pi.playedFrameCount, pi.sourceFrameCount);
            if (m_journal) {
                ThreadMessage m;
                if (m_journal->messageById(c.cueId, m)) {
                    m.state = DeliveryState::Interrupted;
                    m.endUs = pi.renderedEndUs;
                    m.playedEndUs = pi.renderedEndUs;
                    m.receivedEndUs = pi.renderedStartUs + recvDurUs;
                    m_journal->appendOrUpdate(m);
                    emit messageAddedOrUpdated(m);
                }
            }
            break;
        }
    }
    if (!isVoiceGenValid(callbackRunGen)) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("assistant_cancel"));
    }
    emit cuesUpdated();
}

void ConversationController::onDraftCaption(quint64 callbackRunGen,
                                            const QString &cueId,
                                            SpeakerRole role,
                                            qint64 startUs,
                                            qint64 endUs,
                                            const QString &text,
                                            const QString &source,
                                            const QString &language,
                                            const QString &epochId,
                                            const QString &responseId) {
    const bool valid = (role == SpeakerRole::Me) ? isCaptionsGenValid(callbackRunGen) : isVoiceGenValid(callbackRunGen);
    if (!valid) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("draft_caption"));
        return;
    }
    m_lastActivityMonoUs = m_clock->monotonicUs();
    TrackKind tk = (role == SpeakerRole::Me) ? TrackKind::Mic : TrackKind::Rendered;
    qint64 sUs = startUs;
    qint64 eUs = endUs;
    if (role == SpeakerRole::Assistant && sUs == 0 && eUs == 0) {
        qint64 ps = m_playout ? m_playout->playbackStartUs(responseId.isEmpty() ? cueId : responseId) : -1;
        sUs = (ps >= 0) ? ps : currentTakeUs();
        eUs = sUs;
    }
    m_timeline->updateDraftCue(cueId, role, tk, sUs, eUs, text, source, language, epochId, responseId);
    TranscriptCue cue;
    if (m_timeline->cueById(cueId, cue)) syncCueToJournal(cue);
    emit cuesUpdated();
}

void ConversationController::onFinalCaption(quint64 callbackRunGen,
                                            const QString &cueId,
                                            SpeakerRole role,
                                            qint64 startUs,
                                            qint64 endUs,
                                            const QString &text,
                                            const QString &source,
                                            double confidence,
                                            const QString &language,
                                            TimingQuality tq,
                                            const QList<WordTiming> &words,
                                            const QString &epochId,
                                            const QString &responseId) {
    const bool valid = (role == SpeakerRole::Me) ? isCaptionsGenValid(callbackRunGen) : isVoiceGenValid(callbackRunGen);
    if (!valid) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("final_caption"));
        return;
    }
    m_lastActivityMonoUs = m_clock->monotonicUs();
    TrackKind tk = (role == SpeakerRole::Me) ? TrackKind::Mic : TrackKind::Rendered;
    qint64 sUs = startUs;
    qint64 eUs = endUs;
    if (role == SpeakerRole::Assistant && sUs == 0 && eUs == 0) {
        const QString rid = responseId.isEmpty() ? cueId : responseId;
        qint64 ps = m_playout ? m_playout->playbackStartUs(rid) : -1;
        qint64 recFrames = m_playout ? m_playout->receivedFrameCount(rid) : 0;
        AudioFormatSpec fmt = m_playout ? m_playout->formatForResponse(rid) : AudioFormatSpec{};
        sUs = (ps >= 0) ? ps : currentTakeUs();
        eUs = (recFrames > 0 && fmt.sampleRateHz > 0)
            ? (sUs + (recFrames * 1'000'000LL) / fmt.sampleRateHz)
            : sUs;
    }
    m_timeline->commitFinalCue(cueId, role, tk, sUs, eUs, text, source, confidence, language, tq, words, epochId, responseId);
    TranscriptCue cue;
    if (m_timeline->cueById(cueId, cue)) syncCueToJournal(cue);
    emit cuesUpdated();
}

void ConversationController::onTextStreamStarted(quint64 callbackRunGen, const QString &messageId, const QString &model, const QStringList &contextIds) {
    if (!isTextGenValid(callbackRunGen)) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("text_stream_start"));
        return;
    }
    m_textStreaming = true;
    m_textState = ServiceState::Ready;
    m_activeTextMessageId = messageId;
    if (m_journal) {
        ThreadMessage msg;
        msg.id = messageId;
        msg.threadId = m_threadId;
        msg.role = SpeakerRole::Assistant;
        msg.origin = TurnOrigin::TypedAskAi;
        msg.state = DeliveryState::Streaming;
        msg.source = model;
        msg.takeId = m_takeId;
        msg.contextIds = contextIds;
        msg.createdAtUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
        m_journal->appendOrUpdate(msg);
        emit messageAddedOrUpdated(msg);
    }
    emit stateChanged();
}

void ConversationController::onTextStreamDelta(quint64 callbackRunGen, const QString &messageId, const QString &delta) {
    if (!isTextGenValid(callbackRunGen)) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("text_stream_delta"));
        return;
    }
    if (!m_journal) return;
    ThreadMessage msg;
    if (m_journal->messageById(messageId, msg)) {
        msg.text.append(delta);
        msg.state = DeliveryState::Streaming;
        m_journal->appendOrUpdate(msg);
        emit messageAddedOrUpdated(msg);
    }
}

void ConversationController::onTextStreamFinished(quint64 callbackRunGen, const QString &messageId, bool interrupted, const QString &error) {
    if (!isTextGenValid(callbackRunGen)) {
        emit lateCallbackFenced(callbackRunGen, QStringLiteral("text_stream_finish"));
        return;
    }
    m_textStreaming = false;
    m_waitingTextClose = false;
    m_textState = ServiceState::Off;
    if (m_journal) {
        ThreadMessage msg;
        if (m_journal->messageById(messageId, msg)) {
            if (!error.isEmpty()) {
                msg.state = DeliveryState::Failed;
                msg.errorMessage = error;
            } else {
                msg.state = interrupted ? DeliveryState::Interrupted : DeliveryState::Final;
            }
            m_journal->appendOrUpdate(msg);
            emit messageAddedOrUpdated(msg);
        }
    }
    if (m_activeTextMessageId == messageId) m_activeTextMessageId.clear();
    emit stateChanged();
}

ThreadMessage ConversationController::addLocalNote(const QString &text, qint64 linkedAtUs, const QString &linkedCueId) {
    ThreadMessage msg;
    msg.id = newId("note");
    msg.threadId = m_threadId;
    msg.role = SpeakerRole::Me;
    msg.origin = TurnOrigin::TypedLocalNote;
    msg.state = DeliveryState::LocalOnly;
    msg.source = QStringLiteral("local");
    msg.text = text;
    msg.takeId = m_takeId;
    msg.cueId = linkedCueId;
    msg.startUs = linkedAtUs;
    msg.createdAtUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
    if (m_journal) {
        m_journal->appendOrUpdate(msg);
    }
    emit messageAddedOrUpdated(msg);
    return msg;
}

void ConversationController::toggleMessageBookmark(const QString &messageId) {
    if (!m_journal) return;
    ThreadMessage msg;
    if (!m_journal->messageById(messageId, msg)) return;
    msg.bookmarked = !msg.bookmarked;
    m_journal->appendOrUpdate(msg);
    if (!msg.cueId.isEmpty() && m_timeline) {
        m_timeline->setCueBookmark(msg.cueId, msg.bookmarked);
        if (m_writer) m_timeline->persistToWriter(m_writer.get());
    }
    emit messageAddedOrUpdated(msg);
}

bool ConversationController::editCueText(const QString &cueId, const QString &newText) {
    if (!m_timeline) return false;
    int rev = 0;
    if (!m_timeline->addUserEditRevision(cueId, newText, &rev)) return false;
    TranscriptCue cue;
    if (m_timeline->cueById(cueId, cue)) {
        syncCueToJournal(cue);
    }
    if (m_writer) m_timeline->persistToWriter(m_writer.get());
    emit cuesUpdated();
    return true;
}

void ConversationController::syncCueToJournal(const TranscriptCue &cue) {
    if (!m_journal) return;
    ThreadMessage msg;
    m_journal->messageById(cue.cueId, msg); // preserves bookmark/sequence if exists
    msg.id = cue.cueId;
    msg.threadId = m_threadId;
    msg.role = cue.role;
    msg.origin = TurnOrigin::Spoken;
    msg.revision = cue.currentRevision;
    msg.state = cue.interrupted ? DeliveryState::Interrupted
              : (cue.isFinal ? DeliveryState::Final : DeliveryState::Draft);
    msg.text = cue.isMissingCaption ? QStringLiteral("(No caption — audio available)") : cue.currentText();
    msg.takeId = m_takeId;
    msg.cueId = cue.cueId;
    msg.startUs = cue.startUs;
    msg.endUs = cue.interrupted && cue.playedEndUs >= 0 ? cue.playedEndUs : cue.endUs;
    msg.playedEndUs = cue.playedEndUs;
    msg.receivedEndUs = cue.receivedEndUs;
    msg.responseId = cue.responseId;
    msg.language = cue.language;
    msg.source = cue.currentSource();
    msg.bookmarked = msg.bookmarked || cue.bookmarked;
    if (msg.createdAtUtc.isEmpty()) msg.createdAtUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
    m_journal->appendOrUpdate(msg);
    emit messageAddedOrUpdated(msg);
}

void ConversationController::closeGapIfOpen(const QString &gapId, qint64 endUs) {
    auto gaps = m_timeline->gaps();
    for (auto &g : gaps) {
        if (g.id == gapId) {
            g.endUs = std::max(g.startUs, endUs);
            break;
        }
    }
    if (m_writer) {
        m_writer->updateManifestMetadata([&](TakeManifest &m) {
            for (auto &g : m.gaps) {
                if (g.id == gapId) g.endUs = std::max(g.startUs, endUs);
            }
        });
    }
}

void ConversationController::recordEvent(const QString &type, const QJsonObject &payload,
                                         const QString &cueId, const QString &responseId, const QString &epochId) {
    if (!m_writer) return;
    TimelineEvent ev;
    ev.atUs = currentTakeUs();
    ev.utc = m_clock->utcNow().toString(Qt::ISODateWithMs);
    ev.type = type;
    ev.takeId = m_takeId;
    ev.cueId = cueId;
    ev.responseId = responseId;
    ev.epochId = epochId;
    ev.runGeneration = m_runGeneration.load();
    ev.payload = payload;
    m_writer->appendEvent(ev);
}

bool ConversationController::loadSyntheticOverlapFixture(const QString &micWavPath,
                                                         const QString &receivedWavPath,
                                                         const QString &scenarioJsonPath,
                                                         QString *errorOut) {
    if (!m_takeOpen) {
        if (errorOut) *errorOut = tr("Open a conversation take before loading the fixture.");
        return false;
    }

    QFile sf(scenarioJsonPath);
    if (!sf.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = tr("Failed to open scenario.json: %1").arg(scenarioJsonPath);
        return false;
    }
    QJsonDocument doc = QJsonDocument::fromJson(sf.readAll());
    if (!doc.isObject()) {
        if (errorOut) *errorOut = tr("Invalid scenario.json.");
        return false;
    }
    QJsonObject scenario = doc.object();

    WavChunkHeaderInfo micInfo = inspectWavFile(micWavPath);
    WavChunkHeaderInfo recInfo = inspectWavFile(receivedWavPath);
    if (!micInfo.valid || !recInfo.valid) {
        if (errorOut) *errorOut = tr("Invalid fixture WAV files.");
        return false;
    }

    // Run through the REAL production TrackWriter + AudioFanout + PlayoutTracker + TimelineIndex + ThreadJournal!
    m_writer->start();
    const quint64 gen = m_runGeneration.load();

    // Feed mic audio in realistic 100 ms blocks (never one huge dump!)
    const qint64 blockFrames = micInfo.format.sampleRateHz / 10;
    qint64 frameCursor = 0;
    while (frameCursor < micInfo.frameCount) {
        qint64 count = std::min(blockFrames, micInfo.frameCount - frameCursor);
        QByteArray block = readWavFrames(micWavPath, frameCursor, count);
        qint64 startUs = (frameCursor * 1'000'000LL) / micInfo.format.sampleRateHz;
        m_writer->appendAudioBlock(TrackKind::Mic, block, micInfo.format, frameCursor, startUs,
                                   QString(), QStringLiteral("fixture_local"), static_cast<int>(frameCursor / blockFrames + 1));
        frameCursor += count;
    }

    QByteArray receivedPcm = readWavFrames(receivedWavPath, 0, recInfo.frameCount);

    // Process normalized events from scenario.json
    const QJsonArray events = scenario["events"].toArray();
    for (const auto &evVal : events) {
        QJsonObject ev = evVal.toObject();
        const QString type = ev["type"].toString();
        const qint64 atUs = ev["at_us"].toInteger(0);

        if (type == "draft_caption") {
            onDraftCaption(gen, ev["id"].toString(), SpeakerRole::Me,
                           42'100'000, atUs, ev["text"].toString(),
                           QStringLiteral("fixture"), QStringLiteral("de"), QStringLiteral("fixture_soniox"));
        } else if (type == "receive_entire_reply") {
            QString respId = ev["id"].toString();
            m_playout->recordReceivedChunk(respId, QStringLiteral("fixture_sophon"),
                                           receivedPcm, recInfo.format, atUs, 1);
            // Also register the assistant cue text matching design doc
            onDraftCaption(gen, respId, SpeakerRole::Assistant,
                           45'300'000, 47'380'000,
                           QStringLiteral("Hör noch einmal auf das Verb …"),
                           QStringLiteral("fixture"), QStringLiteral("de"), QStringLiteral("fixture_sophon"), respId);
        } else if (type == "playback_start") {
            m_playout->markPlaybackStarted(ev["id"].toString(), atUs, 0);
        } else if (type == "final_caption") {
            onFinalCaption(gen, ev["id"].toString(), SpeakerRole::Me,
                           ev["start_us"].toInteger(), ev["end_us"].toInteger(),
                           ev["text"].toString(), QStringLiteral("fixture"),
                           0.95, QStringLiteral("de"), TimingQuality::ExactFrame,
                           {}, QStringLiteral("fixture_soniox"));
        } else if (type == "cancel_reply") {
            QString respId = ev["id"].toString();
            qint64 consumedFrames = ev["sink_frames_consumed_at_native_rate"].toInteger();
            onAssistantCancel(gen, respId, consumedFrames, false);
        } else if (type == "learner_end") {
            if (ev["caption"].isNull()) {
                // Missing caption on interruption interval — MUST leave playable audio!
                onFinalCaption(gen, ev["id"].toString(), SpeakerRole::Me,
                               47'000'000, atUs, QString(),
                               QStringLiteral("fixture"), -1.0, QStringLiteral("de"),
                               TimingQuality::ExactFrame);
            }
        } else if (type == "correction") {
            FeedbackRun run;
            run.runId = QStringLiteral("fixture_review_run_1");
            run.takeId = m_takeId;
            run.cueId = ev["cue_id"].toString();
            run.revision = ev["revision"].toInt(1);
            run.model = QStringLiteral("fixture-offline");
            run.provider = QStringLiteral("local");
            run.privacyPolicy = QStringLiteral("offline");
            run.createdAtUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);

            FeedbackItem item;
            item.id = QStringLiteral("review-04");
            item.runId = run.runId;
            item.takeId = m_takeId;
            item.cueId = run.cueId;
            item.revision = run.revision;
            item.category = FeedbackCategory::Grammar;
            item.mandatory = true;
            item.quote = QStringLiteral("weil ich bin krank");
            item.suggestion = QStringLiteral("weil ich krank bin");
            item.reason = QStringLiteral("In standard written German, the finite verb goes last after 'weil'.");
            item.replyCueIds = {QStringLiteral("assistant-018")};
            item.model = run.model;
            item.createdAtUtc = run.createdAtUtc;
            run.items.append(item);
            m_timeline->addFeedbackRun(run);
        }
    }

    // Seal & checkpoint durably, then reload into player
    const qint64 durationUs = scenario["duration_us"].toInteger(60'000'000);
    m_writer->updateManifestMetadata([&](TakeManifest &m) {
        m.durationUs = durationUs;
        m.status = QStringLiteral("sealed");
        m.title = m_title.isEmpty() ? QStringLiteral("German practice (Offline Demo)") : m_title;
    });
    m_timeline->persistToWriter(m_writer.get());
    m_writer->stopAndFlush(true);

    TakeManifest finalMf = m_writer->manifest();
    m_player->loadTake(m_takeDir, finalMf);
    m_runState = SessionRunState::Sealed;
    emit cuesUpdated();
    emit stateChanged();
    return true;
}

} // namespace OratoV2
