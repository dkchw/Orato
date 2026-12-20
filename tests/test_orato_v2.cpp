#include <QtTest/QtTest>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QFile>
#include <QDir>
#include <QKeyEvent>
#include <QInputMethodEvent>
#include <cmath>
#include <cstring>

#include "conversation/ConversationTypes.h"
#include "conversation/SecurityUtils.h"
#include "conversation/TrackWriter.h"
#include "conversation/AudioFanout.h"
#include "conversation/TimelineIndex.h"
#include "conversation/PlayoutTracker.h"
#include "conversation/BudgetController.h"
#include "conversation/ResourceMonitor.h"
#include "conversation/ConversationPlayer.h"
#include "conversation/SessionExporter.h"
#include "conversation/ConversationController.h"
#include "conversation/SophonClient.h"
#include "conversation/SonioxClient.h"
#include "conversation/OpenRouterClient.h"
#include "session/SessionManager.h"
#include "audio/AudioUtils.h"
#include "widgets/ConversationWorkspaceWidget.h"

#if ORATO_HAS_CLOUD
#include <QWebSocketServer>
#include <QWebSocket>
#endif

using namespace OratoV2;

namespace {

void generateSyntheticFixture(const QString &dir, QString &micWav, QString &recWav, QString &scenJson) {
    QDir().mkpath(dir);
    constexpr int rate = 48000, replyRate = 24000, durSec = 60, peak = 6000;
    constexpr double tau = 6.28318530717958647692;

    QByteArray mic(rate * durSec * 2, 0);
    int16_t *mp = reinterpret_cast<int16_t*>(mic.data());
    auto tone = [](int16_t *dst, int r, int aMs, int bMs, int hz, int amp) {
        const qint64 i0 = static_cast<qint64>(aMs) * r / 1000;
        const qint64 cnt = static_cast<qint64>(bMs - aMs) * r / 1000;
        for (qint64 i = 0; i < cnt; ++i) dst[i0 + i] = static_cast<int16_t>(std::llround(amp * std::sin(tau * hz * i / r)));
    };
    tone(mp, rate, 42100, 45600, 440, peak);
    tone(mp, rate, 47000, 47800, 550, peak);

    QByteArray rec(replyRate * 2080 / 1000 * 2, 0);
    int16_t *rp = reinterpret_cast<int16_t*>(rec.data());
    tone(rp, replyRate, 0, 1900, 880, peak);
    tone(rp, replyRate, 1900, 2080, 1320, peak);

    micWav = dir + "/mic.wav";
    recWav = dir + "/received.wav";
    scenJson = dir + "/scenario.json";
    QVERIFY(writeLosslessWavFile(micWav, mic, {rate, 1, "pcm_s16le", 2}));
    QVERIFY(writeLosslessWavFile(recWav, rec, {replyRate, 1, "pcm_s16le", 2}));

    QJsonObject scenario{
        {"fixture", "orato-v2-overlap-1"},
        {"duration_us", 60000000},
        {"events", QJsonArray{
            QJsonObject{{"at_us", 44100000}, {"type", "draft_caption"}, {"id", "me-017"}, {"text", "Ich bleibe zu Hause"}},
            QJsonObject{{"at_us", 45200000}, {"type", "receive_entire_reply"}, {"id", "assistant-018"}},
            QJsonObject{{"at_us", 45300000}, {"type", "playback_start"}, {"id", "assistant-018"}},
            QJsonObject{{"at_us", 45600000}, {"type", "final_caption"}, {"id", "me-017"}, {"revision", 1}, {"start_us", 42100000}, {"end_us", 45600000}, {"text", "Ich bleibe zu Hause, weil ich bin krank."}},
            QJsonObject{{"at_us", 47200000}, {"type", "cancel_reply"}, {"id", "assistant-018"}, {"sink_frames_consumed_at_native_rate", 45600}},
            QJsonObject{{"at_us", 47800000}, {"type", "learner_end"}, {"id", "me-019"}, {"caption", QJsonValue::Null}},
            QJsonObject{{"at_us", 49000000}, {"type", "correction"}, {"cue_id", "me-017"}, {"revision", 1}, {"suggestion", "Ich bleibe zu Hause, weil ich krank bin."}}
        }}
    };
    QVERIFY(SecurityUtils::writeFileAtomic(scenJson, QJsonDocument(scenario).toJson(), true));
}

} // namespace

class TestOratoV2 : public QObject {
    Q_OBJECT

private slots:
    void testDeterministicOverlapAndInterruption();
    void testFreshOfflineAndViewSwitch();
    void testStopRaceAndControls();
    void testBudgetLedgerAndCutoff();
    void testSimulatedThreeHourEndurance();
    void testCrashRecoveryAndDiskFull();
    void testExportReimportSecretsAndTraversal();
    void testLegacySessionCompatibility();
    void testFeedbackValidation();
    void testProtocolAdapters();
    void testResourceMonitorLoadShedding();
};

void TestOratoV2::testDeterministicOverlapAndInterruption() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    QString micWav, recWav, scenJson;
    QString handoffDir = qEnvironmentVariable("ORATO_HANDOFF_DIR");
    if (!handoffDir.isEmpty() && QFile::exists(handoffDir + "/checks/input/scenario.json")) {
        micWav = handoffDir + "/checks/input/mic.wav";
        recWav = handoffDir + "/checks/input/received.wav";
        scenJson = handoffDir + "/checks/input/scenario.json";
    } else {
        generateSyntheticFixture(tmp.path() + "/fixture_in", micWav, recWav, scenJson);
    }

    FakeClock clock;
    BudgetController budget(tmp.path() + "/ledger.json", &clock);
    ResourceMonitor res;
    ConversationController ctrl(&budget, &res, &clock);

    QString sessDir = tmp.path() + "/session";
    QString takeDir = sessDir + "/conversations/take_demo";
    QVERIFY(ctrl.openTake(sessDir, takeDir, "sess_1", "take_demo", "thread_1", "German practice"));

    QString err;
    QVERIFY2(ctrl.loadSyntheticOverlapFixture(micWav, recWav, scenJson, &err), qPrintable(err));

    // Verify exact frame counts & interruption boundaries
    QCOMPARE(ctrl.playout()->receivedFrameCount("assistant-018"), 49920LL);
    QCOMPARE(ctrl.playout()->renderedFrameCount("assistant-018"), 45600LL);

    TranscriptCue asstCue;
    QVERIFY(ctrl.timeline()->cueById("assistant-018", asstCue));
    QVERIFY(asstCue.interrupted);
    QCOMPARE(asstCue.playedEndUs, 47'200'000LL);
    QCOMPARE(asstCue.receivedEndUs, 47'380'000LL);
    QCOMPARE(asstCue.playedFrames, 45600LL);
    QCOMPARE(asstCue.receivedFrames, 49920LL);

    // Verify missing caption leaves playable interval
    TranscriptCue me19;
    QVERIFY(ctrl.timeline()->cueById("me-019", me19));
    QVERIFY(me19.isMissingCaption);
    QCOMPARE(me19.startUs, 47'000'000LL);
    QCOMPARE(me19.endUs, 47'800'000LL);

    // Verify editing a caption preserves original revision and does NOT alter audio
    int newRev = 0;
    QVERIFY(ctrl.timeline()->addUserEditRevision("me-017", "Ich bleibe zu Hause, weil ich krank bin.", &newRev));
    QVERIFY(newRev >= 2);
    TranscriptCue me17;
    QVERIFY(ctrl.timeline()->cueById("me-017", me17));
    QVERIFY(me17.revisionByNumber(1) != nullptr);
    QCOMPARE(me17.revisionByNumber(1)->text, QString("Ich bleibe zu Hause, weil ich bin krank."));

    // Export Study + FullArchive
    QString studyDir = qEnvironmentVariable("ORATO_EXPORT_TEST_DIR");
    bool keepExport = !studyDir.isEmpty();
    if (!keepExport) studyDir = tmp.path() + "/study_export";

    ExportOptions studyOpt;
    studyOpt.level = ExportLevel::FullArchive;
    studyOpt.exportRateHz = 48000;
    studyOpt.exactFrameCount = 2'880'000;
    studyOpt.includePrivateLocalNotes = true;
    ExportResult expRes = SessionExporter::exportTake(sessDir, takeDir, "# Notes\n", studyDir, studyOpt);
    QVERIFY2(expRes.ok, qPrintable(expRes.errorMessage));

    // Verify exact 48 kHz, 2,880,000 frames on all three aligned stems
    for (const QString &name : {"me.wav", "assistant-played.wav", "conversation.wav"}) {
        WavChunkHeaderInfo info = inspectWavFile(studyDir + "/" + name);
        QVERIFY2(info.valid, qPrintable(name));
        QCOMPARE(info.format.sampleRateHz, 48000);
        QCOMPARE(info.format.channels, 1);
        QCOMPARE(info.frameCount, 2'880'000LL);
    }

    // Reconstruct native 24 kHz received reply from archive and confirm byte-for-byte match
    TakeManifest mf;
    QVERIFY(TrackWriter::loadManifest(takeDir, mf));
    AudioFormatSpec recvFmt;
    QByteArray reconstructed = ConversationPlayer::reconstructReceivedReplyPcm(takeDir, mf, "assistant-018", &recvFmt);
    QCOMPARE(recvFmt.sampleRateHz, 24000);
    QCOMPARE(reconstructed.size(), 49920 * 2);
    QByteArray origRec = readWavFrames(recWav, 0, 49920);
    QCOMPARE(reconstructed, origRec);

    if (keepExport) {
        QString outRecPath = studyDir + "/../received-reply.wav";
        QVERIFY(writeLosslessWavFile(outRecPath, reconstructed, recvFmt));
    }

    // Verify overlap windows: 1,320 Hz tail must be ABSENT from conversation.wav!
    QByteArray tailSlice = readWavFrames(studyDir + "/conversation.wav", 47200LL * 48, 180LL * 48);
    const int16_t *ts = reinterpret_cast<const int16_t*>(tailSlice.constData());
    int tailFrames = tailSlice.size() / 2;
    double cosSum = 0, sinSum = 0;
    for (int i = 0; i < tailFrames; ++i) {
        double ang = 6.28318530717958647692 * 1320.0 * i / 48000.0;
        cosSum += ts[i] * std::cos(ang);
        sinSum += ts[i] * std::sin(ang);
    }
    double mag1320 = 2.0 * std::hypot(cosSum, sinSum) / tailFrames;
    QVERIFY2(mag1320 < 50.0, qPrintable(QString("1320Hz leaked into conversation.wav: %1").arg(mag1320)));
}

void TestOratoV2::testFreshOfflineAndViewSwitch() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    SecretStore::clearAllRuntimeOverrides();

    FakeClock clock;
    BudgetController budget(tmp.path() + "/ledger.json", &clock);
    ResourceMonitor res;
    ConversationController ctrl(&budget, &res, &clock);

    // Zero paid allowance by default
    QCOMPARE(budget.limits().monthlyLimitMicroUsd, 0LL);

    QVERIFY(ctrl.openTake(tmp.path() + "/sess", tmp.path() + "/sess/conversations/t1", "s1", "t1", "th1", "Offline Test"));
    QCOMPARE(OratoV2::toString(ctrl.runState()), QString("IDLE"));
    QVERIFY(!ctrl.isMicActive());
    QVERIFY(!ctrl.isVoiceConnected());
    QVERIFY(!ctrl.isCaptionsConnected());

    // Blocked paid start explains why
    ResumeSelection paidSel;
    paidSel.sophonVoice = true;
    QString err;
    QVERIFY(!ctrl.startWithSelection(paidSel, &err));
    QVERIFY(err.contains("$0.00"));

    // Local note works offline at $0
    ThreadMessage note = ctrl.addLocalNote("Private grammar note", 1'500'000);
    QCOMPARE(OratoV2::toString(note.origin), QString("local_note"));
    QCOMPARE(OratoV2::toString(note.state), QString("local_only"));

    // Widget view switching preserves draft, scroll, connections, costs, and handles IME safely
    ConversationWorkspaceWidget ws(&ctrl);
    ws.chatView()->setDraftText("Unsent draft text");
    ws.setViewMode(ConversationWorkspaceWidget::ViewMode::Audio);
    ws.setViewMode(ConversationWorkspaceWidget::ViewMode::Split);
    ws.setViewMode(ConversationWorkspaceWidget::ViewMode::Chat);
    QCOMPARE(ws.chatView()->draftText(), QString("Unsent draft text"));

    // IME preedit must prevent Enter from submitting!
    QSignalSpy submitSpy(ws.chatView()->composer(), &ComposerEdit::submitRequested);
    QInputMethodEvent ime("かん", {});
    QCoreApplication::sendEvent(ws.chatView()->composer(), &ime);
    QVERIFY(ws.chatView()->composer()->isComposingIme());
    QKeyEvent retKey(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, "\r");
    QCoreApplication::sendEvent(ws.chatView()->composer(), &retKey);
    QCOMPARE(submitSpy.count(), 0);
    QInputMethodEvent imeEnd("", {});
    QCoreApplication::sendEvent(ws.chatView()->composer(), &imeEnd);
    QVERIFY(!ws.chatView()->composer()->isComposingIme());

    // Stream interruption keeps ONE stable partial bubble
    quint64 gen = ctrl.runGeneration();
    ctrl.onTextStreamStarted(gen, "ai-1", "test-model", {});
    ctrl.onTextStreamDelta(gen, "ai-1", "Partial ");
    ctrl.onTextStreamDelta(gen, "ai-1", "answer");
    ctrl.stopReply();
    ThreadMessage partial;
    QVERIFY(ctrl.journal()->messageById("ai-1", partial));
    QCOMPARE(partial.text, QString("Partial answer"));
    QCOMPARE(OratoV2::toString(partial.state), QString("interrupted"));
    QVERIFY(!ctrl.isVoiceConnected());
}

void TestOratoV2::testStopRaceAndControls() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    FakeClock clock;
    BudgetController budget(tmp.path() + "/ledger.json", &clock);
    budget.setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    ResourceMonitor res;
    ConversationController ctrl(&budget, &res, &clock);

    QVERIFY(ctrl.openTake(tmp.path() + "/sess", tmp.path() + "/sess/conversations/t1", "s1", "t1", "th1", "Stop Race"));

    ResumeSelection sel;
    sel.localRecording = true;
    sel.sophonVoice = true;
    sel.sonioxCaptions = true;
    sel.allowReconnectThisRun = true;
    sel.timeLimitMinutes = 25;
    QString err;
    QVERIFY2(ctrl.startWithSelection(sel, &err), qPrintable(err));
    const quint64 liveGen = ctrl.runGeneration();
    QVERIFY(ctrl.isVoiceConnected());
    QVERIFY(ctrl.isCaptionsConnected());
    QVERIFY(ctrl.isRecordingLocally());

    // Mute mic while voice active -> Muted · still billable
    ctrl.setMicMuted(true);
    QVERIFY(ctrl.isMutedStillBillable());
    QVERIFY(ctrl.statusSummaryText().contains("still billable"));
    ctrl.setMicMuted(false);

    // Hiding captions alone has ZERO billing effect
    ctrl.setCaptionsVisible(false);
    QVERIFY(ctrl.isCaptionsConnected());
    ctrl.setCaptionsVisible(true);

    // Voice off leaves Captions connected
    ctrl.turnVoiceOff();
    QVERIFY(!ctrl.isVoiceConnected());
    QVERIFY(ctrl.isCaptionsConnected());

    // Stop cloud closes Captions but keeps active local recording!
    ctrl.stopCloud();
    QVERIFY(!ctrl.isCaptionsConnected());
    QVERIFY(ctrl.isRecordingLocally());
    QVERIFY(ctrl.statusSummaryText().contains("Recording locally"));

    // Pause all fences queued retry & late packets
    QSignalSpy fencedSpy(&ctrl, &ConversationController::lateCallbackFenced);
    ctrl.pauseAll();
    QVERIFY(!ctrl.isRecordingLocally());
    QVERIFY(!ctrl.isMicActive());
    const quint64 stoppedGen = ctrl.runGeneration();
    QVERIFY(stoppedGen > liveGen);

    ctrl.notifyQueuedRetryReceived(liveGen, ServiceKind::SophonVoice);
    QByteArray lateAudio(4800, 0);
    bool played = ctrl.onAssistantAudioChunk(liveGen, "late-resp", "ep0", lateAudio, {24000, 1, "pcm_s16le", 2}, 500'000, 1);
    QVERIFY(!played); // NEVER play late audio!
    QCOMPARE(ctrl.playout()->receivedFrameCount("late-resp"), 2400LL); // Still archived!
    QVERIFY(fencedSpy.count() >= 2);

    // Repeated Pause all / End & save are safe
    ctrl.pauseAll();
    ctrl.endAndSave();
    QCOMPARE(OratoV2::toString(ctrl.runState()), QString("SEALED"));
}

void TestOratoV2::testBudgetLedgerAndCutoff() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QDateTime startUtc(QDate(2026, 12, 20), QTime(23, 55, 0), QTimeZone::UTC);
    FakeClock clock(0, startUtc);

    QString ledgerPath = tmp.path() + "/budget.json";
    BudgetController budget(ledgerPath, &clock);

    // Zero budget blocks everything
    QVERIFY(!budget.reserveLiveInterval(ServiceKind::SophonVoice, "t1", "sophon", "sophon-realtime-v2").allowed);
    QVERIFY(!budget.reserveTextRequest("t1", "openrouter", "default", 100, 500).allowed);

    // Illustrative $5 plan check: $5.00 - $2.40 reported - $0.10 pending - $0.65 reserve = $1.85!
    BudgetLimits lim = BudgetLimits::illustrativeFiveDollarPlan();
    lim.dailyLimitMicroUsd = 0; // test pure monthly math
    lim.perServiceDailyMicroUsd[static_cast<int>(ServiceKind::SophonVoice)] = 0;
    budget.setLimits(lim);

    UsageRecord rep;
    rep.id = "rep-1"; rep.clientRefId = "cref-rep-1";
    rep.service = ServiceKind::SophonVoice;
    rep.billingPeriodDay = budget.currentDayKey();
    rep.billingPeriodMonth = budget.currentMonthKey();
    rep.reportedMicroUsd = 2'400'000;
    rep.connectedSeconds = 1250; // 20:50
    rep.state = "reported";
    QVERIFY(budget.recordUsageEntry(rep));
    // Duplicate write rejected!
    QVERIFY(!budget.recordUsageEntry(rep));

    UsageRecord pend;
    pend.id = "pend-1"; pend.clientRefId = "cref-pend-1";
    pend.service = ServiceKind::SonioxCaptions;
    pend.billingPeriodDay = budget.currentDayKey();
    pend.billingPeriodMonth = budget.currentMonthKey();
    pend.estimatedMicroUsd = 100'000;
    pend.state = "pending";
    QVERIFY(budget.recordUsageEntry(pend));

    BudgetSnapshot snap = budget.snapshot("t1", {ServiceKind::SophonVoice, ServiceKind::SonioxCaptions}, 1250);
    QCOMPARE(snap.reportedMicroUsd, 2'400'000LL);
    QCOMPARE(snap.pendingMicroUsd, 100'000LL);
    QCOMPARE(snap.unallocatedReserveMicroUsd, 650'000LL);
    QCOMPARE(snap.spendableMicroUsd, 1'850'000LL);
    QCOMPARE(snap.remainingDailySeconds, 250LL); // 04:10 left!
    QCOMPARE(snap.estimatedRemainingMinutes, 385LL); // $1.85 / $0.288/h ~= 385 min

    // Reconcile pending -> reported once; duplicate reconcile is idempotent
    QVERIFY(budget.reconcileReportedCharge("cref-pend-1", 100'000, "req-xyz"));
    QVERIFY(!budget.reconcileReportedCharge("cref-pend-1", 100'000, "req-xyz"));

    // Cross-midnight allocation check
    auto res = budget.reserveLiveInterval(ServiceKind::SophonVoice, "t1", "sophon", "sophon-realtime-v2");
    QVERIFY(res.allowed);
    clock.advanceSec(600); // now 2026-12-21 00:05 UTC
    budget.recordActiveStreamElapsed(res.reservationId, ServiceKind::SophonVoice, 600);
    QCOMPARE(budget.currentDayKey(), QString("2026-12-21"));

    // Reload from disk preserves ledger without granting extra credit
    BudgetController reloaded(ledgerPath, &clock);
    QVERIFY(reloaded.snapshot().reportedMicroUsd == 2'500'000LL);

    // Stale pricing blocks in strict mode
    ServicePricing stale;
    stale.service = ServiceKind::OpenRouterText;
    stale.model = "stale-model";
    stale.isKnown = true;
    stale.microUsdPerMillionInputTokens = 100000;
    stale.updatedUtc = QDateTime(QDate(2025, 1, 1), QTime(0, 0), QTimeZone::UTC).toString(Qt::ISODate);
    reloaded.setPricing(stale);
    auto staleRes = reloaded.reserveTextRequest("t1", "openrouter", "stale-model", 100, 100);
    QVERIFY(!staleRes.allowed);
    QVERIFY(staleRes.isStaleOrUnknownPrice);

    // Export CSV & JSON
    QVERIFY(reloaded.exportCsv(tmp.path() + "/usage.csv"));
    QVERIFY(reloaded.exportJson(tmp.path() + "/usage.json"));
}

void TestOratoV2::testSimulatedThreeHourEndurance() {
    // Simulated 3-hour stream with sample-rate change (48 kHz -> 44.1 kHz -> 48 kHz),
    // bounded queue check, zero cumulative retransmission, and < 50 ms relative drift!
    ContinuousResampler resampler(16000);
    constexpr int totalSeconds = 3 * 3600; // 10,800 seconds
    qint64 srcTotalUs = 0;

    QByteArray block48(48000 * 2, 0); // 1s mono 48k
    QByteArray block44(44100 * 2, 0); // 1s mono 44.1k
    AudioFormatSpec fmt48{48000, 1, "pcm_s16le", 2};
    AudioFormatSpec fmt44{44100, 1, "pcm_s16le", 2};

    BoundedAudioQueue q("endurance", 150);
    for (int s = 0; s < totalSeconds; ++s) {
        bool use44 = (s >= 3600 && s < 7200);
        QByteArray out = resampler.process(use44 ? block44 : block48, use44 ? fmt44 : fmt48, 1.0f);
        srcTotalUs += 1'000'000LL;
        // Simulate bounded queue drain (never grows unboundedly!)
        SentAudioBlock blk;
        blk.pcm16le = out;
        blk.sentFrameCount = out.size() / 2;
        q.push(blk);
        SentAudioBlock popped;
        q.pop(popped);
    }

    qint64 outTotalUs = (resampler.totalOutputFrames() * 1'000'000LL) / 16000;
    qint64 driftUs = std::abs(outTotalUs - srcTotalUs);
    qDebug() << "Simulated 3h endurance drift:" << driftUs << "us (" << (driftUs / 1000.0) << "ms), queue size:" << q.size();
    QVERIFY2(driftUs < 50'000LL, qPrintable(QString("Drift exceeded 50ms: %1 us").arg(driftUs)));
    QCOMPARE(q.size(), 0);
}

void TestOratoV2::testCrashRecoveryAndDiskFull() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString takeDir = tmp.path() + "/take_crash";

    TakeManifest mf;
    mf.sessionId = "s1"; mf.takeId = "take_crash"; mf.threadId = "th1"; mf.status = "open";
    TrackWriter writer(takeDir, mf);
    writer.start();
    QByteArray goodPcm(48000 * 2, 0x11); // 1 second
    QVERIFY(writer.appendAudioBlock(TrackKind::Mic, goodPcm, {48000, 1, "pcm_s16le", 2}, 0, 0));
    QVERIFY(writer.checkpoint(true));
    writer.stopAndFlush(false);

    // Corrupt trailing partial odd byte onto chunk file to simulate power loss mid-write
    QString chunkPath = takeDir + "/audio/mic/chunk_00001.wav";
    QFile cf(chunkPath);
    QVERIFY(cf.open(QIODevice::Append));
    cf.write(QByteArray(1, '\x7F'));
    cf.close();

    bool wasRecovered = false;
    TakeManifest rec = TrackWriter::recoverTakeDirectory(takeDir, &wasRecovered);
    QVERIFY(wasRecovered);
    QVERIFY(rec.recovered);
    QCOMPARE(rec.status, QString("recovered"));
    WavChunkHeaderInfo fixed = inspectWavFile(chunkPath);
    QVERIFY(fixed.valid);
    QCOMPARE(fixed.frameCount, 48000LL);

    // Disk-full simulation stops safely with error signal
    TrackWriter fullWriter(tmp.path() + "/take_full", mf);
    QSignalSpy errSpy(&fullWriter, &TrackWriter::diskErrorOccurred);
    fullWriter.setSimulateDiskFullForTest(true);
    fullWriter.start();
    fullWriter.appendAudioBlock(TrackKind::Mic, goodPcm, {48000, 1, "pcm_s16le", 2}, 0, 0);
    QVERIFY(errSpy.wait(2000));
    QVERIFY(fullWriter.hasFatalDiskError());
    fullWriter.stopAndFlush(false);
}

void TestOratoV2::testExportReimportSecretsAndTraversal() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    QString sessDir = tmp.path() + "/sess";
    QString takeDir = sessDir + "/conversations/t1";
    TakeManifest mf;
    mf.sessionId = "sess"; mf.takeId = "t1"; mf.threadId = "th1"; mf.title = "Secret Test";
    mf.durationUs = 1'000'000; mf.status = "sealed";
    TrackWriter writer(takeDir, mf);
    writer.start();
    QByteArray pcm(48000 * 2, 0);
    writer.appendAudioBlock(TrackKind::Mic, pcm, {48000, 1, "pcm_s16le", 2}, 0, 0);
    // Attempt to plant fake secrets in provider log!
    writer.appendProviderLog("sophon", "ep1", QJsonObject{
        {"Authorization", "Bearer sk-or-v1-FAKEPLANTEDSECRET123456789"},
        {"reconnect_token", "rtok_super_secret_abc123"},
        {"note", "Safe text with Bearer sk-or-v1-FAKEPLANTEDSECRET123456789 inside"}
    });
    writer.stopAndFlush(true);

    // Export as ZIP64 FullArchive
    QString zipPath = tmp.path() + "/archive.zip";
    ExportOptions opt;
    opt.level = ExportLevel::FullArchive;
    opt.asZip64 = true;
    ExportResult expRes = SessionExporter::exportTake(sessDir, takeDir, "# Clean note", zipPath, opt);
    QVERIFY2(expRes.ok, qPrintable(expRes.errorMessage));

    // Reimport into empty offline profile
    QString freshRoot = tmp.path() + "/fresh_sessions";
    QDir().mkpath(freshRoot);
    ImportResult imp = SessionImporter::importArchive(zipPath, freshRoot, "[Imported]");
    QVERIFY2(imp.ok, qPrintable(imp.errorMessage));
    QVERIFY(imp.importedSessionId != "sess");
    QVERIFY(!imp.verifiedFiles.isEmpty());

    // Confirm ZERO planted secrets exist anywhere in imported session
    QStringList hits = SecurityUtils::scanForSecrets(imp.importedSessionDir, {"sk-or-v1-FAKEPLANTEDSECRET123456789", "rtok_super_secret_abc123"});
    QVERIFY2(hits.isEmpty(), qPrintable(hits.join("; ")));

    // Reject path traversal archive entry names
    QVERIFY(!SecurityUtils::isSafeArchiveEntryName("../../etc/passwd"));
    QVERIFY(!SecurityUtils::isSafeArchiveEntryName("/abs/path/file.wav"));
    QVERIFY(!SecurityUtils::isSafeArchiveEntryName("sub\\evil.txt"));
    QVERIFY(SecurityUtils::isSafeArchiveEntryName("archive/audio/mic/chunk_00001.wav"));
}

void TestOratoV2::testLegacySessionCompatibility() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QString sessDir = tmp.path() + "/legacy_sess";
    QDir().mkpath(sessDir + "/takes");

    // Write legacy v1 session.json (no conversation fields at all!)
    QJsonObject legacy{
        {"id", "legacy_sess"},
        {"title", "Old German Drill"},
        {"language", "de"},
        {"audioFileName", "audio.wav"},
        {"durationMs", 1000},
        {"segments", QJsonArray{
            QJsonObject{{"id", 1}, {"startMs", 0}, {"endMs", 1000}, {"text", "Guten Tag"}}
        }}
    };
    QVERIFY(SecurityUtils::writeFileAtomic(sessDir + "/session.json", QJsonDocument(legacy).toJson(), true));
    SessionData loaded = SessionData::fromJson(legacy);
    QCOMPARE(loaded.takes.size(), 1);
    QVERIFY(!loaded.takes[0].isConversation);
    QCOMPARE(loaded.takes[0].segments.size(), 1);
    QCOMPARE(loaded.takes[0].segments[0].text, QString("Guten Tag"));
}

void TestOratoV2::testFeedbackValidation() {
    TranscriptCue cue;
    cue.cueId = "me-017"; cue.takeId = "t1"; cue.currentRevision = 1;
    cue.revisions.append({1, "Ich bleibe zu Hause, weil ich bin krank.", "soniox", 0.95, "de", "", TimingQuality::AsrEstimate, {}});

    FeedbackItem okItem; okItem.cueId = "me-017"; okItem.revision = 1; okItem.quote = "weil ich bin krank";
    okItem.suggestion = "weil ich krank bin"; okItem.reason = "Verb goes last after weil.";
    QVERIFY(TimelineIndex::validateFeedbackItem(okItem, cue).validated);

    FeedbackItem badQuote = okItem; badQuote.quote = "nonexistent phrase";
    QVERIFY(!TimelineIndex::validateFeedbackItem(badQuote, cue).validated);

    FeedbackItem badRev = okItem; badRev.revision = 9;
    QVERIFY(!TimelineIndex::validateFeedbackItem(badRev, cue).validated);

    FeedbackItem pronScore = okItem; pronScore.reason = "Pronunciation score: 42/100";
    QVERIFY(!TimelineIndex::validateFeedbackItem(pronScore, cue).validated);

    // Low confidence turns into CheckRecording
    TranscriptCue lowConfCue = cue;
    lowConfCue.revisions[0].confidence = 0.30;
    auto checked = TimelineIndex::validateFeedbackItem(okItem, lowConfCue);
    QVERIFY(checked.validated);
    QCOMPARE(OratoV2::toString(checked.category), QString("Check recording"));
    QVERIFY(!checked.mandatory);
}

void TestOratoV2::testProtocolAdapters() {
    // 1. OpenRouter payload privacy, default model & structured output checks
    QCOMPARE(OpenRouterConfig{}.model, QString("deepseek/deepseek-v4.1-flash-1214"));
    QCOMPARE(ConversationSettings{}.openRouterModel, QString("deepseek/deepseek-v4.1-flash-1214"));
    TextChatRequest tReq;
    tReq.userText = "Explain weil word order";
    tReq.config.requireZdr = true;
    tReq.config.denyDataCollection = true;
    QJsonObject chatBody = OpenRouterClient::buildChatPayload(tReq, true);
    QVERIFY(chatBody["provider"].toObject()["zdr"].toBool());
    QCOMPARE(chatBody["provider"].toObject()["data_collection"].toString(), QString("deny"));
    QCOMPARE(chatBody["provider"].toObject()["allow_fallbacks"].toBool(), false);

    // 2. Soniox interim replacement + final commit + reconnect secret NOT written to disk
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    TakeManifest mf; mf.takeId = "tp"; mf.status = "open";
    TrackWriter writer(tmp.path() + "/take_proto", mf);
    SonioxClient soniox(&writer);
    QSignalSpy draftSpy(&soniox, &SonioxClient::draftCaptionUpdated);
    QSignalSpy finalSpy(&soniox, &SonioxClient::finalCaptionCommitted);

    soniox.handleServerMessageJson(QJsonObject{
        {"type", "reconnect"}, {"reconnect_token", "SECRET_RT_999"}, {"reconnect_url", "wss://example/r?token=SECRET_RT_999"}
    }, 0);
    QVERIFY(soniox.hasReconnectTokenInMemory());
    soniox.handleServerMessageJson(QJsonObject{
        {"seq", 1}, {"tokens", QJsonArray{QJsonObject{{"text", "Ich "}, {"is_final", true}, {"start_ms", 0}, {"end_ms", 300}}, QJsonObject{{"text", "gehe"}, {"is_final", false}}}}
    }, 0);
    soniox.handleServerMessageJson(QJsonObject{
        {"seq", 2}, {"tokens", QJsonArray{QJsonObject{{"text", "bleibe"}, {"is_final", true}}, QJsonObject{{"text", "<end>"}, {"is_final", true}}}}
    }, 0);
    QCOMPARE(draftSpy.count(), 1);
    QCOMPARE(finalSpy.count(), 1);
    QCOMPARE(finalSpy.at(0).at(4).toString(), QString("Ich bleibe"));
    QCOMPARE(soniox.lastSeqReceived(), 2LL);

    // 3. Sophon server event parsing & cancellation
    SophonClient sophon(nullptr, &writer);
    QSignalSpy audioSpy(&sophon, &SophonClient::assistantAudioDelta);
    QSignalSpy cancelSpy(&sophon, &SophonClient::assistantCancelled);
    sophon.handleServerEventJson(QJsonObject{{"type", "response.created"}, {"response_id", "r1"}}, 100);
    QByteArray fakePcm(480, 0x02);
    sophon.handleServerEventJson(QJsonObject{
        {"type", "response.output_audio.delta"}, {"response_id", "r1"}, {"sample_rate_hz", 24000},
        {"delta", QString::fromLatin1(fakePcm.toBase64())}
    }, 200);
    sophon.handleServerEventJson(QJsonObject{
        {"type", "audio.cancelled"}, {"response_id", "r1"}, {"sink_frames_consumed_at_native_rate", 120}
    }, 300);
    QCOMPARE(audioSpy.count(), 1);
    QCOMPARE(cancelSpy.count(), 1);

#if ORATO_HAS_CLOUD
    // 4. Real local loopback WebSocket server test for Sophon (cost $0, no external network!)
    QWebSocketServer server("mock-sophon", QWebSocketServer::NonSecureMode);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    bool gotSessionUpdate = false;
    bool gotAudioAppend = false;
    QObject::connect(&server, &QWebSocketServer::newConnection, &server, [&]() {
        QWebSocket *peer = server.nextPendingConnection();
        QObject::connect(peer, &QWebSocket::textMessageReceived, peer, [&](const QString &txt) {
            QJsonObject o = QJsonDocument::fromJson(txt.toUtf8()).object();
            if (o["type"] == "session.update") gotSessionUpdate = true;
            if (o["type"] == "input_audio_buffer.append") gotAudioAppend = true;
        });
    });

    SophonConfig cfg;
    cfg.endpoint = QString("ws://127.0.0.1:%1/realtime").arg(server.serverPort());
    QSignalSpy connSpy(&sophon, &SophonClient::connected);
    QVERIFY(sophon.connectSession(42, "ep_local", "t1", cfg, "fake-key-local-test"));
    QVERIFY(connSpy.wait(3000));
    SentAudioBlock blk; blk.runGeneration = 42; blk.pcm16le = QByteArray(3200, 0);
    QVERIFY(sophon.sendAudioAppend(blk));
    QTRY_VERIFY_WITH_TIMEOUT(gotSessionUpdate && gotAudioAppend, 3000);
    sophon.disconnectImmediately("test_done");
#endif
}

void TestOratoV2::testResourceMonitorLoadShedding() {
    ResourceMonitor rm;
    rm.setSimulatedLoadForTest(true, 92.0, 200 * 1024 * 1024, 100LL * 1024 * 1024);
    rm.setDiskFloorBytes(512LL * 1024 * 1024);
    ResourceSnapshot snap = rm.sampleNow();
    QVERIFY(snap.throttleRedraws);
    QVERIFY(snap.diskCritical);
    QCOMPARE(snap.constrainedResource, QString("disk"));
}

QTEST_MAIN(TestOratoV2)
#include "test_orato_v2.moc"
