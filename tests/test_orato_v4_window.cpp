#include <QtTest/QtTest>
#include <QTemporaryDir>
#include <QStandardPaths>
#include <QSignalSpy>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QFile>
#include <QDir>
#include <QListView>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QPlainTextEdit>
#include <QUrlQuery>
#include <cmath>
#include <memory>

#include "MainWindow.h"
#include "audio/AudioUtils.h"
#include "audio/LiveVoiceOutput.h"
#include "settings/AppSettings.h"
#include "widgets/ConfigDialog.h"
#include "widgets/ConversationDialogs.h"
#include "conversation/SessionExporter.h"
#include "conversation/TrackWriter.h"
#include "conversation/BudgetController.h"
#include "conversation/SecurityUtils.h"
#include "conversation/OpenRouterSttClient.h"
#include <QTcpServer>
#include <QTcpSocket>

#if ORATO_HAS_CLOUD
#include <QWebSocketServer>
#include <QWebSocket>
#endif

using namespace OratoV2;

namespace {

QByteArray makeSinePcm16(int rateHz, int ms, int freqHz, int amp = 6000) {
    const qint64 frames = static_cast<qint64>(rateHz) * ms / 1000;
    QByteArray out(static_cast<int>(frames * 2), 0);
    int16_t *p = reinterpret_cast<int16_t*>(out.data());
    constexpr double tau = 6.28318530717958647692;
    for (qint64 i = 0; i < frames; ++i) {
        p[i] = static_cast<int16_t>(std::llround(amp * std::sin(tau * freqHz * i / rateHz)));
    }
    return out;
}

void clearTestDataDir() {
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!appData.isEmpty() && (appData.contains(QStringLiteral("qttest"), Qt::CaseInsensitive) ||
                               QStandardPaths::isTestModeEnabled())) {
        QDir(appData).removeRecursively();
    }
    // Also ensure legacy test home fallback dirs are wiped between test slots inside isolated HOME
    const QString homeData = QDir::homePath() + QStringLiteral("/.local/share/orato");
    if (homeData.contains(QStringLiteral("/tmp/orato-v4-audit"))) {
        QDir(homeData).removeRecursively();
    }
}

} // namespace

class TestOratoV4Window : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanup();
    void testR1TakeCollisionAndUuidSessions();
    void testR2ClosePreservesSealedIdlePaused();
    void testR3CaptureFailurePreventsPaidSocket();
    void testR4IndependentVoiceAndCaptions();
    void testR5LocalOnlyTimerAndSilenceIdle();
    void testR6SophonLiveAudioAndTranscript();
    void testR7WindowLayoutAndQuietSwitch();
    void testPhase4RecordSonioxAndMultiEndpoint();
    void testPhase6SettingsPrivacyAndBudgetFixes();
    void testPhase7StreamedExportAndMemoryRelease();
    void testSophonRestartAndServerDrop();
    void testOpenRouterSttEndToEnd();
};

void TestOratoV4Window::initTestCase() {
    QStandardPaths::setTestModeEnabled(true);
    clearTestDataDir();
}

void TestOratoV4Window::cleanup() {
    SecretStore::clearAllRuntimeOverrides();
    clearTestDataDir();
}

void TestOratoV4Window::testR1TakeCollisionAndUuidSessions() {
    SessionManager mgr;
    SessionData s1 = mgr.createNewSession(QStringLiteral("First"));
    SessionData s2 = mgr.createNewSession(QStringLiteral("Second"));
    QVERIFY(s1.id != s2.id);

    // Takes 1, 2, 3 -> delete 2 -> add new take -> distinct IDs & filenames, Take 3 untouched!
    auto &t1 = s1.addNewTake(QStringLiteral("Take 1"));
    const QString id1 = t1.id;
    auto &t2 = s1.addNewTake(QStringLiteral("Take 2"));
    const QString id2 = t2.id;
    auto &t3 = s1.addNewTake(QStringLiteral("Take 3"));
    const QString id3 = t3.id;
    const QString file3 = t3.audioFileName;

    QVERIFY(id1 != id2 && id2 != id3 && id1 != id3);
    std::vector<float> pcm1(1600, 0.25f);
    std::vector<float> pcm3(1600, -0.50f);
    QDir().mkpath(mgr.getTakesDirectory(s1.id));
    QVERIFY(AudioUtils::writeWavFile(mgr.getTakeAudioPath(s1.id, s1.takes[0].audioFileName), pcm1, 16000, 1));
    QVERIFY(AudioUtils::writeWavFile(mgr.getTakeAudioPath(s1.id, file3), pcm3, 16000, 1));
    // Also place a legacy root audio.wav to verify blank new take NEVER falls back to it!
    QVERIFY(AudioUtils::writeWavFile(mgr.getAudioPath(s1.id), pcm1, 16000, 1));
    const QByteArray take3Before = [&]() {
        QFile f(mgr.getTakeAudioPath(s1.id, file3));
        const bool ok = f.open(QIODevice::ReadOnly);
        Q_UNUSED(ok);
        return f.readAll();
    }();

    s1.removeTake(s1.indexOfTakeId(id2));
    auto &t4 = s1.addNewTake();
    QVERIFY(t4.id != id1 && t4.id != id2 && t4.id != id3);
    QVERIFY(t4.audioFileName != file3);

    // Blank new take must NOT load root audio.wav
    std::vector<float> loadedPcm;
    qint64 durMs = -1;
    QVERIFY(!mgr.loadTakeAudio(s1.id, t4, loadedPcm, durMs));
    QVERIFY(loadedPcm.empty());
    QCOMPARE(durMs, 0LL);

    // Take 3 bytes must be byte-for-byte unchanged
    QFile f3(mgr.getTakeAudioPath(s1.id, file3));
    QVERIFY(f3.open(QIODevice::ReadOnly));
    QCOMPARE(f3.readAll(), take3Before);

    // Duplicate legacy audioFileName warning check
    s1.takes[0].audioFileName = file3;
    s1.takes[1].audioFileName = file3;
    QVERIFY(mgr.saveSessionMetadataAndNote(s1));
    SessionData reloaded;
    std::vector<float> rPcm;
    QStringList warnings;
    QVERIFY(mgr.loadSession(s1.id, reloaded, rPcm, &warnings));
    QVERIFY(!warnings.isEmpty());
}

void TestOratoV4Window::testR2ClosePreservesSealedIdlePaused() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString prefsPath = tmp.path() + "/prefs.ini";

    // 1. Sealed take must stay sealed across closeEvent
    QString takeDir;
    {
        MainWindow w(nullptr, prefsPath, true);
        w.onNewConversationTake();
        QVERIFY(w.m_convController->isTakeOpen());
        takeDir = w.m_convController->takeDirectory();
        w.m_convController->endAndSave();
        QCOMPARE(OratoV2::toString(w.m_convController->runState()), QString("SEALED"));
        w.close();
    }
    TakeManifest mf;
    QVERIFY(TrackWriter::loadManifest(takeDir, mf));
    QCOMPARE(mf.status, QString("sealed"));

    // 2. Idle take must stay idle across closeEvent
    {
        MainWindow w(nullptr, prefsPath, true);
        w.onNewConversationTake();
        takeDir = w.m_convController->takeDirectory();
        QCOMPARE(OratoV2::toString(w.m_convController->runState()), QString("IDLE"));
        w.close();
    }
    TakeManifest mfIdle;
    QVERIFY(TrackWriter::loadManifest(takeDir, mfIdle));
    QVERIFY(mfIdle.status != QString("paused"));

    // 3. Paused take must stay paused with unchanged status
    {
        MainWindow w(nullptr, prefsPath, true);
        w.onNewConversationTake();
        takeDir = w.m_convController->takeDirectory();
        w.m_recorder->setCaptureBackendOverride(
            [](const QAudioDevice &, AudioFormatSpec &fmt, QString *) {
                fmt = {16000, 1, "pcm_s16le", 2};
                return true;
            },
            []() {}
        );
        ResumeSelection localSel;
        localSel.localRecording = true;
        QString err;
        QVERIFY2(w.m_convController->startWithSelection(localSel, &err), qPrintable(err));
        w.m_convController->pauseAll(QStringLiteral("manual"));
        QCOMPARE(OratoV2::toString(w.m_convController->runState()), QString("PAUSED"));
        w.close();
    }
    TakeManifest mfPaused;
    QVERIFY(TrackWriter::loadManifest(takeDir, mfPaused));
    QCOMPARE(mfPaused.status, QString("paused"));
}

void TestOratoV4Window::testR3CaptureFailurePreventsPaidSocket() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString prefsPath = tmp.path() + "/prefs.ini";

#if ORATO_HAS_CLOUD
    QWebSocketServer server("r3-sophon", QWebSocketServer::NonSecureMode);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    int connCount = 0;
    QObject::connect(&server, &QWebSocketServer::newConnection, &server, [&]() {
        connCount++;
        auto *p = server.nextPendingConnection();
        p->close();
    });
#endif

    MainWindow w(nullptr, prefsPath, true);
    w.m_budgetController->setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    SecretStore::setRuntimeOverride(SecretStore::Provider::Sophon, QStringLiteral("dummy-test-key"));
    auto cfg = w.m_convController->settings();
#if ORATO_HAS_CLOUD
    cfg.sophonEndpoint = QString("ws://127.0.0.1:%1/realtime").arg(server.serverPort());
#endif
    w.m_convController->setSettings(cfg);

    w.m_recorder->setCaptureBackendOverride(
        [](const QAudioDevice &, AudioFormatSpec &, QString *errOut) {
            if (errOut) *errOut = QStringLiteral("Simulated mic open failure");
            return false;
        },
        []() {}
    );

    w.ensureConversationTakeForAction();
    ResumeSelection sel;
    sel.sophonVoice = true;
    QString err;
    QVERIFY(!w.m_convController->startWithSelection(sel, &err));
    QVERIFY(!err.isEmpty());
    QVERIFY(!w.m_convController->isVoiceConnected());
    QCOMPARE(w.m_budgetController->snapshot().reservedMicroUsd, 0LL);

#if ORATO_HAS_CLOUD
    QTest::qWait(100);
    QCOMPARE(connCount, 0);
#endif
    w.close();
}

void TestOratoV4Window::testR4IndependentVoiceAndCaptions() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    FakeClock clock;
    BudgetController budget(tmp.path() + "/ledger.json", &clock);
    budget.setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    ResourceMonitor res;
    ConversationController ctrl(&budget, &res, &clock);

    auto sink = std::make_shared<FakeAudioOutputSink>(24000, true);
    ctrl.liveVoiceOutput()->setSink(sink);
    ctrl.liveVoiceOutput()->setClock(&clock);

    ctrl.setCaptureHooks(
        [](const QString &, QString *) { return true; },
        [](const QString &) {}
    );
    ctrl.setVoiceStartHook([&](quint64 gen, const QString &ep, const QString &, const ResumeSelection &, const QString &, QString *) {
        Q_UNUSED(gen);
        ctrl.notifyServiceReady(ServiceKind::SophonVoice, ep);
        return true;
    });
    ctrl.setCaptionsStartHook([&](quint64 gen, const QString &ep, const QString &, const ResumeSelection &, const QString &, QString *) {
        Q_UNUSED(gen);
        ctrl.notifyServiceReady(ServiceKind::SonioxCaptions, ep);
        return true;
    });

    QVERIFY(ctrl.openTake(tmp.path() + "/sess", tmp.path() + "/sess/conversations/t1", "s1", "t1", "th1", "R4"));
    ResumeSelection sel;
    sel.localRecording = true;
    sel.sophonVoice = true;
    sel.sonioxCaptions = true;
    QString err;
    QVERIFY2(ctrl.startWithSelection(sel, &err), qPrintable(err));

    const quint64 vGen = ctrl.voiceGeneration();
    const quint64 cGen = ctrl.captionsGeneration();

    // Direction 1: Voice OFF leaves Captions active, final cue commits ONCE
    ctrl.turnVoiceOff();
    QVERIFY(!ctrl.isVoiceConnected());
    QVERIFY(ctrl.isCaptionsConnected());
    ctrl.onFinalCaption(cGen, "me-r4-1", SpeakerRole::Me, 0, 1'000'000, QStringLiteral("Guten Abend"), QStringLiteral("soniox"));
    TranscriptCue cue;
    QVERIFY(ctrl.timeline()->cueById("me-r4-1", cue));
    QCOMPARE(cue.currentText(), QStringLiteral("Guten Abend"));
    // Old voice generation must be rejected!
    QVERIFY(!ctrl.onAssistantAudioChunk(vGen, "old-r", "ep", makeSinePcm16(24000, 50, 440), {24000, 1, "pcm_s16le", 2}, 0, 1));

    // Direction 2: Captions OFF leaves Voice active and audio plays cleanly!
    ctrl.pauseAll();
    QVERIFY2(ctrl.startWithSelection(sel, &err), qPrintable(err));
    const quint64 vGen2 = ctrl.voiceGeneration();
    ctrl.turnCaptionsOff();
    QVERIFY(!ctrl.isCaptionsConnected());
    QVERIFY(ctrl.isVoiceConnected());
    QVERIFY(ctrl.onAssistantAudioChunk(vGen2, "asst-r4", ctrl.activeVoiceEpochId(),
                                       makeSinePcm16(24000, 100, 440), {24000, 1, "pcm_s16le", 2}, 0, 1));
    ctrl.onAssistantAudioDone(vGen2, "asst-r4");
    ctrl.liveVoiceOutput()->pumpNow();
    QCOMPARE(sink->totalConsumedFrames(), 2400LL);
}

void TestOratoV4Window::testR5LocalOnlyTimerAndSilenceIdle() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    FakeClock clock;
    BudgetController budget(tmp.path() + "/ledger.json", &clock);
    ResourceMonitor res;
    ConversationController ctrl(&budget, &res, &clock);
    ctrl.setCaptureHooks([](const QString &, QString *) { return true; }, [](const QString &) {});

    QVERIFY(ctrl.openTake(tmp.path() + "/sess", tmp.path() + "/sess/conversations/t1", "s1", "t1", "th1", "R5"));

    // 1. Local-only 60s timer pauses once at 65s with $0 spend
    ResumeSelection sel;
    sel.localRecording = true;
    sel.timeLimitMinutes = 1;
    sel.idleTimeoutSeconds = 0;
    QString err;
    QVERIFY2(ctrl.startWithSelection(sel, &err), qPrintable(err));
    QCOMPARE(ctrl.remainingTimerSeconds(), 60LL);
    clock.advanceSec(65);
    ctrl.tickWatchdog();
    QVERIFY(!ctrl.isRecordingLocally());
    QCOMPARE(OratoV2::toString(ctrl.runState()), QString("PAUSED"));
    QCOMPARE(budget.snapshot().reportedMicroUsd, 0LL);
    QCOMPARE(budget.snapshot().pendingMicroUsd, 0LL);

    // 2. Silence blocks must NOT reset idle timer!
    ResumeSelection idleSel;
    idleSel.localRecording = true;
    idleSel.idleTimeoutSeconds = 10;
    QVERIFY2(ctrl.startWithSelection(idleSel, &err), qPrintable(err));
    QByteArray silence(3200, 0);
    for (int i = 0; i < 12; ++i) {
        clock.advanceSec(1);
        ctrl.onRawMicBlock(silence, {16000, 1, "pcm_s16le", 2}, clock.monotonicUs(), false);
    }
    ctrl.tickWatchdog();
    QVERIFY(!ctrl.isRecordingLocally());
}

void TestOratoV4Window::testR6SophonLiveAudioAndTranscript() {
#if !ORATO_HAS_CLOUD
    QSKIP("Cloud WebSockets disabled in OFF build");
#else
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString prefsPath = tmp.path() + "/prefs.ini";

    QWebSocketServer server("r6-sophon", QWebSocketServer::NonSecureMode);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    QString seenModelParam;
    bool sawUndocumentedDefaultVoice = false;
    bool sawSampleRateInAppend = false;
    QWebSocket *peer = nullptr;

    QObject::connect(&server, &QWebSocketServer::newConnection, &server, [&]() {
        peer = server.nextPendingConnection();
        QUrlQuery q(peer->requestUrl());
        seenModelParam = q.queryItemValue(QStringLiteral("model"));
        QObject::connect(peer, &QWebSocket::textMessageReceived, peer, [&, peer](const QString &msg) {
            const QJsonObject o = QJsonDocument::fromJson(msg.toUtf8()).object();
            const QString type = o["type"].toString();
            if (type == "session.update") {
                const QJsonObject sess = o["session"].toObject();
                if (sess.contains("voice") && sess["voice"].toString() == "default") {
                    sawUndocumentedDefaultVoice = true;
                }
                peer->sendTextMessage(QString::fromUtf8(QJsonDocument(QJsonObject{{"type", "session.updated"}}).toJson(QJsonDocument::Compact)));
            } else if (type == "input_audio_buffer.append") {
                if (o.contains("sample_rate_hz")) sawSampleRateInAppend = true;
            }
        });
    });

    MainWindow w(nullptr, prefsPath, true);
    w.m_budgetController->setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    SecretStore::setRuntimeOverride(SecretStore::Provider::Sophon, QStringLiteral("dummy-key"));
    auto cfg = w.m_convController->settings();
    cfg.sophonEndpoint = QString("ws://127.0.0.1:%1/realtime").arg(server.serverPort());
    cfg.sophonModel = QStringLiteral("sophon-realtime-v2");
    cfg.sophonVoice.clear();
    w.m_convController->setSettings(cfg);

    auto sink = std::make_shared<FakeAudioOutputSink>(24000, true);
    w.m_convController->liveVoiceOutput()->setSink(sink);

    w.m_recorder->setCaptureBackendOverride(
        [](const QAudioDevice &, AudioFormatSpec &fmt, QString *) {
            fmt = {16000, 1, "pcm_s16le", 2};
            return true;
        },
        []() {}
    );

    w.ensureConversationTakeForAction();
    ResumeSelection sel;
    sel.localRecording = true;
    sel.sophonVoice = true;
    QString err;
    QVERIFY2(w.m_convController->startWithSelection(sel, &err), qPrintable(err));
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr && w.m_convController->voiceState() == ServiceState::Ready, 3000);
    QCOMPARE(seenModelParam, QStringLiteral("sophon-realtime-v2"));
    QVERIFY(!sawUndocumentedDefaultVoice);

    // Push one mic block so sample_rate_hz is checked
    SentAudioBlock mb;
    mb.runGeneration = w.m_convController->voiceGeneration();
    mb.pcm16le = makeSinePcm16(16000, 100, 440);
    mb.sampleRateHz = 16000;
    QVERIFY(w.m_sophonClient->sendAudioAppend(mb));
    QTRY_VERIFY_WITH_TIMEOUT(sawSampleRateInAppend, 2000);

    auto sendEv = [peer](const QJsonObject &obj) {
        peer->sendTextMessage(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    };

    // Sequence 1: full turn + duplicate response.done
    const QByteArray pcm4800 = makeSinePcm16(24000, 100, 880); // 2400 frames
    QCOMPARE(pcm4800.size(), 4800);
    sendEv({{"type", "response.created"}, {"response_id", "resp-1"}});
    sendEv({{"type", "response.output_audio_transcript.delta"}, {"response_id", "resp-1"}, {"delta", "Guten "}});
    sendEv({{"type", "response.output_audio_transcript.delta"}, {"response_id", "resp-1"}, {"delta", "Tag!"}});
    sendEv({{"type", "response.output_audio.delta"}, {"response_id", "resp-1"}, {"sample_rate_hz", 24000}, {"delta", QString::fromLatin1(pcm4800.toBase64())}});
    sendEv({{"type", "response.output_audio.done"}, {"response_id", "resp-1"}});
    sendEv({{"type", "response.done"}, {"response_id", "resp-1"}});
    sendEv({{"type", "response.done"}, {"response_id", "resp-1"}});

    QTRY_VERIFY_WITH_TIMEOUT(sink->totalConsumedFrames() >= 2400, 3000);
    w.m_convController->liveVoiceOutput()->pumpNow();
    QCOMPARE(sink->totalConsumedFrames(), 2400LL);
    TranscriptCue c1;
    QTRY_VERIFY_WITH_TIMEOUT(w.m_convController->timeline()->cueById("resp-1", c1), 2000);
    QCOMPARE(c1.currentText(), QStringLiteral("Guten Tag!"));
    QCOMPARE(c1.revisions.size(), 1);

    // Sequence 2: text-only turn
    sendEv({{"type", "response.created"}, {"response_id", "resp-text"}});
    sendEv({{"type", "response.output_audio_transcript.delta"}, {"response_id", "resp-text"}, {"delta", "Hallo"}});
    sendEv({{"type", "response.done"}, {"response_id", "resp-text"}});
    TranscriptCue cText;
    QTRY_VERIFY_WITH_TIMEOUT(w.m_convController->timeline()->cueById("resp-text", cText), 2000);
    QCOMPARE(cText.currentText(), QStringLiteral("Hallo"));
    QCOMPARE(sink->totalConsumedFrames(), 2400LL);

    // Sequence 3: audio-only turn (1200 frames)
    const QByteArray pcm2400 = makeSinePcm16(24000, 50, 660);
    sendEv({{"type", "response.created"}, {"response_id", "resp-aud"}});
    sendEv({{"type", "response.output_audio.delta"}, {"response_id", "resp-aud"}, {"sample_rate_hz", 24000}, {"delta", QString::fromLatin1(pcm2400.toBase64())}});
    sendEv({{"type", "response.output_audio.done"}, {"response_id", "resp-aud"}});
    sendEv({{"type", "response.done"}, {"response_id", "resp-aud"}});
    QTRY_VERIFY_WITH_TIMEOUT(sink->totalConsumedFrames() >= 3600, 3000);
    QCOMPARE(sink->totalConsumedFrames(), 3600LL);

    // Sequence 4: interrupt after 960 frames consumed (2400 received -> late tail blocked)
    sink->setAutoConsume(false);
    const qint64 baseConsumed = sink->totalConsumedFrames();
    sendEv({{"type", "response.created"}, {"response_id", "resp-int"}});
    sendEv({{"type", "response.output_audio.delta"}, {"response_id", "resp-int"}, {"sample_rate_hz", 24000}, {"delta", QString::fromLatin1(pcm4800.toBase64())}});
    QTRY_VERIFY_WITH_TIMEOUT(w.m_convController->playout()->receivedFrameCount("resp-int") == 2400, 3000);
    w.m_convController->liveVoiceOutput()->pumpNow();
    sink->consumeFrames(960);
    w.m_convController->liveVoiceOutput()->pumpNow();
    sendEv({{"type", "audio.cancelled"}, {"response_id", "resp-int"}, {"sink_frames_consumed_at_native_rate", 960}});
    QTRY_VERIFY_WITH_TIMEOUT(w.m_convController->playout()->renderedFrameCount("resp-int") == 960, 3000);
    QCOMPARE(w.m_convController->playout()->receivedFrameCount("resp-int"), 2400LL);
    QCOMPARE(sink->totalConsumedFrames(), baseConsumed + 960);

    // Late tail after cancel must NOT play
    sendEv({{"type", "response.output_audio.delta"}, {"response_id", "resp-int"}, {"sample_rate_hz", 24000}, {"delta", QString::fromLatin1(pcm2400.toBase64())}});
    QTest::qWait(100);
    w.m_convController->liveVoiceOutput()->pumpNow();
    QCOMPARE(sink->totalConsumedFrames(), baseConsumed + 960);

    w.close();
#endif
}

void TestOratoV4Window::testR7WindowLayoutAndQuietSwitch() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    MainWindow w(nullptr, tmp.path() + "/prefs.ini", true);
    w.show();
    w.resize(1320, 880);
    QCoreApplication::processEvents();

    const int takesBefore = w.m_currentSession.takes.size();
    w.onOpenConversationMode();
    QCoreApplication::processEvents();

    // Idle switch creates ZERO takes, connections, or files!
    QCOMPARE(w.m_currentSession.takes.size(), takesBefore);
    QVERIFY(!w.m_convController->isTakeOpen());
    QVERIFY(w.m_convWorkspace->isSetupScreenVisible());

    // Record/Whisper controls hidden in Conversation workspace
    QVERIFY(!w.m_topBarWidget->isVisible());
    QVERIFY(!w.m_legacyWaveformContainer->isVisible());
    QVERIFY(!w.m_transcribeBtn->isVisible());

    // Mode toggle labels unclipped at 1320x880
    QVERIFY(w.m_recordModeBtn->width() >= w.m_recordModeBtn->fontMetrics().horizontalAdvance(QStringLiteral("Record")));
    QVERIFY(w.m_conversationModeBtn->width() >= w.m_conversationModeBtn->fontMetrics().horizontalAdvance(QStringLiteral("Conversation")));

    // Resize to 900x600 -> sidebar auto-collapses, labels still unclipped
    w.resize(900, 600);
    QCoreApplication::processEvents();
    QVERIFY(!w.m_sidebarWidget->isVisible());
    QVERIFY(w.m_recordModeBtn->width() >= w.m_recordModeBtn->fontMetrics().horizontalAdvance(QStringLiteral("Record")));
    QVERIFY(w.m_conversationModeBtn->width() >= w.m_conversationModeBtn->fontMetrics().horizontalAdvance(QStringLiteral("Conversation")));

    // Active Chat list height >= 300 px at 900x600
    w.ensureConversationTakeForAction();
    w.m_convWorkspace->setViewMode(ConversationWorkspaceWidget::ViewMode::Chat);
    QCoreApplication::processEvents();
    auto *chatList = w.m_convWorkspace->chatView()->findChild<QListView*>();
    QVERIFY(chatList != nullptr);
    QVERIFY2(chatList->height() >= 300, qPrintable(QString("Chat list height too small: %1 px").arg(chatList->height())));

    w.close();
}

void TestOratoV4Window::testPhase4RecordSonioxAndMultiEndpoint() {
    // Multi-endpoint & duplicate seq checks (runs in BOTH OFF and ON builds!)
    {
        SonioxClient client;
        QSignalSpy finalSpy(&client, &SonioxClient::finalCaptionCommitted);
        client.setEpochStartTakeUs(30'000'000LL);
        client.handleServerMessageJson(QJsonObject{
            {"seq", 1},
            {"tokens", QJsonArray{
                QJsonObject{{"text", "Erster "}, {"is_final", true}, {"start_ms", 0}, {"end_ms", 400}},
                QJsonObject{{"text", "Satz"}, {"is_final", true}, {"start_ms", 400}, {"end_ms", 800}},
                QJsonObject{{"text", "<end>"}, {"is_final", true}},
                QJsonObject{{"text", "Zweiter"}, {"is_final", true}, {"start_ms", 1000}, {"end_ms", 1500}},
                QJsonObject{{"text", "<fin>"}, {"is_final", true}}
            }}
        }, 0);
        // Duplicate seq 1 must be ignored!
        client.handleServerMessageJson(QJsonObject{
            {"seq", 1},
            {"tokens", QJsonArray{QJsonObject{{"text", "DUP"}, {"is_final", true}}, QJsonObject{{"text", "<end>"}, {"is_final", true}}}}
        }, 0);
        QCOMPARE(finalSpy.count(), 2);
        QCOMPARE(finalSpy.at(0).at(2).toLongLong(), 30'000'000LL); // anchored at 30s!
        QCOMPARE(finalSpy.at(0).at(4).toString(), QStringLiteral("Erster Satz"));
        QCOMPARE(finalSpy.at(1).at(4).toString(), QStringLiteral("Zweiter"));
    }

#if ORATO_HAS_CLOUD
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    QWebSocketServer server("p4-soniox", QWebSocketServer::NonSecureMode);
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    qint64 binaryBytesReceived = 0;
    bool gotEmptyFinishText = false;
    QWebSocket *peer = nullptr;
    QObject::connect(&server, &QWebSocketServer::newConnection, &server, [&]() {
        peer = server.nextPendingConnection();
        QObject::connect(peer, &QWebSocket::binaryMessageReceived, peer, [&](const QByteArray &bin) {
            binaryBytesReceived += bin.size();
        });
        QObject::connect(peer, &QWebSocket::textMessageReceived, peer, [&](const QString &txt) {
            if (txt.isEmpty()) gotEmptyFinishText = true;
        });
    });

    MainWindow w(nullptr, tmp.path() + "/prefs.ini", true);
    w.m_prefs.recordTranscriptionMode = RecordTranscriptionMode::SonioxLive;
    w.m_prefs.sonioxEndpoint = QString("ws://127.0.0.1:%1/soniox").arg(server.serverPort());
    w.m_budgetController->setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    SecretStore::setRuntimeOverride(SecretStore::Provider::Soniox, QStringLiteral("dummy-soniox-key"));

    // Seed 30s existing audio for Append
    w.m_currentAudioPcm.assign(30 * 16000, 0.0f);
    w.m_recorder->setCaptureBackendOverride(
        [](const QAudioDevice &, AudioFormatSpec &fmt, QString *) {
            fmt = {16000, 1, "pcm_s16le", 2};
            return true;
        },
        []() {}
    );

    w.onRecordAppendToggle();
    QTRY_VERIFY_WITH_TIMEOUT(peer != nullptr, 3000);
    QVERIFY(w.m_recordSonioxActive);
    QVERIFY(!w.m_convController->isTakeOpen()); // NEVER creates a conversation take!
    QCOMPARE(w.m_recordSonioxClient->epochStartTakeUs(), 30'000'000LL);

    // Inject 10s of new speech -> ONLY 10s (320,000 bytes), NEVER 30s base!
    const QByteArray chunk100ms = makeSinePcm16(16000, 100, 440);
    for (int i = 0; i < 100; ++i) {
        w.m_recorder->injectRawBlockForTest(chunk100ms, {16000, 1, "pcm_s16le", 2}, i * 100'000LL);
    }
    w.finishRecordSoniox(true);
    QTRY_VERIFY_WITH_TIMEOUT(gotEmptyFinishText, 3000);
    QCOMPARE(binaryBytesReceived, 320'000LL);

    // Stop cloud keeps AudioRecorder recording!
    w.m_recordSonioxActive = true;
    w.stopRecordSonioxNow(QStringLiteral("test_stop_cloud"));
    QVERIFY(!w.m_recordSonioxActive);
    QCOMPARE(w.m_recorder->state(), AudioRecorder::State::Recording);
    w.m_recorder->stopRecording();
    w.close();
#endif
}

void TestOratoV4Window::testPhase6SettingsPrivacyAndBudgetFixes() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. ConfigDialog Cancel leaves prefs and keyring/runtime keys untouched!
    SecretStore::setRuntimeOverride(SecretStore::Provider::OpenRouter, QStringLiteral("orig-key-123"));
    AppPreferences origPrefs;
    origPrefs.theme = QStringLiteral("dark");
    {
        ConfigDialog dlg(nullptr, nullptr, nullptr, nullptr, false, nullptr, nullptr, origPrefs);
        dlg.reject();
    }
    QCOMPARE(SecretStore::getKey(SecretStore::Provider::OpenRouter), QStringLiteral("orig-key-123"));

    // 2. AskAiPreviewDialog displays real ZDR/deny flags + full context preview
    BudgetController prevBudget(tmp.path() + "/prev_ledger.json");
    ResourceMonitor prevRes;
    ConversationController prevCtrl(&prevBudget, &prevRes);
    ConversationSettings privCfg;
    privCfg.openRouterRequireZdr = false;
    privCfg.openRouterDenyDataCollection = false;
    prevCtrl.setSettings(privCfg);
    ThreadMessage ctxMsg;
    ctxMsg.id = QStringLiteral("ctx-1");
    ctxMsg.role = SpeakerRole::Me;
    ctxMsg.origin = TurnOrigin::Spoken;
    ctxMsg.state = DeliveryState::Final;
    ctxMsg.text = QStringLiteral("SENTENCE_CTX_MARKER");
    AskAiPreviewDialog prev(&prevCtrl, QStringLiteral("Draft question"), {ctxMsg});
    QVERIFY(prev.findChildren<QPlainTextEdit*>().size() >= 1);
    bool foundCtx = false;
    for (auto *pte : prev.findChildren<QPlainTextEdit*>()) {
        if (pte->toPlainText().contains(QStringLiteral("SENTENCE_CTX_MARKER"))) foundCtx = true;
    }
    QVERIFY(foundCtx);
    bool foundPolicyOff = false;
    for (auto *lbl : prev.findChildren<QLabel*>()) {
        const QString t = lbl->text();
        if (t.contains(QStringLiteral("NOT required")) && t.contains(QStringLiteral("ALLOWED"))) {
            foundPolicyOff = true;
        }
    }
    QVERIFY(foundPolicyOff);

    // 3. BudgetController: fixed catalog quote date, concurrent streams counted ONCE, fail-closed save
    BudgetController bc(tmp.path() + "/ledger.json");
    bc.setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    const QString quoteDate = bc.pricingFor(ServiceKind::SophonVoice).updatedUtc;
    QCOMPARE(quoteDate, QStringLiteral("2026-12-20T00:00:00Z"));

    UsageRecord u1; u1.id = "u1"; u1.clientRefId = "c1"; u1.takeId = "same_take";
    u1.service = ServiceKind::SophonVoice; u1.billingPeriodDay = bc.currentDayKey();
    u1.billingPeriodMonth = bc.currentMonthKey(); u1.connectedSeconds = 300; u1.state = "reported";
    UsageRecord u2 = u1; u2.id = "u2"; u2.clientRefId = "c2"; u2.service = ServiceKind::SonioxCaptions;
    QVERIFY(bc.recordUsageEntry(u1));
    QVERIFY(bc.recordUsageEntry(u2));
    auto snap = bc.snapshot("same_take");
    QCOMPARE(snap.usedDailySeconds, 300LL); // counted ONCE, not 600!
    QCOMPARE(snap.connectedSecondsToday.value(ServiceKind::SophonVoice), 300LL);
    QCOMPARE(snap.connectedSecondsToday.value(ServiceKind::SonioxCaptions), 300LL);

    // Fail-closed ledger write failure check
    BudgetController badBc(QStringLiteral("/nonexistent_readonly_dir_orato/sub/ledger.json"));
    badBc.setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    QVERIFY(!badBc.reserveTextRequest("t1", "openrouter", "deepseek/deepseek-v4.1-flash-1214", 10, 100).allowed);

    // 4. SessionExporter redaction across ALL text formats + includeSessionMarkdown=false
    QString sessDir = tmp.path() + "/sess";
    QString takeDir = sessDir + "/conversations/t1";
    TakeManifest mf;
    mf.sessionId = "sess"; mf.takeId = "t1"; mf.threadId = "th1"; mf.title = "Redact PATIENT_X";
    mf.durationUs = 1'000'000; mf.status = "sealed";
    TrackWriter writer(takeDir, mf);
    writer.start();
    writer.appendAudioBlock(TrackKind::Mic, makeSinePcm16(16000, 1000, 440), {16000, 1, "pcm_s16le", 2}, 0, 0);
    writer.appendProviderLog("sophon", "ep1", QJsonObject{{"note", "Mentioned PATIENT_X here"}});
    writer.stopAndFlush(true);

    ThreadJournal journal(sessDir);
    ThreadMessage msg;
    msg.id = "m1"; msg.threadId = "th1"; msg.takeId = "t1"; msg.role = SpeakerRole::Me;
    msg.origin = TurnOrigin::TypedLocalNote; msg.state = DeliveryState::LocalOnly;
    msg.text = QStringLiteral("Hello PATIENT_X secret");
    journal.appendOrUpdate(msg);

    ExportOptions opt;
    opt.level = ExportLevel::FullArchive;
    opt.includePrivateLocalNotes = true;
    opt.includeSessionMarkdown = false;
    opt.redactLiterals = {QStringLiteral("PATIENT_X")};
    ExportInventory inv = SessionExporter::previewExport(sessDir, takeDir, opt);
    QVERIFY(!inv.files.contains(QStringLiteral("note.md")));

    QString outDir = tmp.path() + "/exp_redacted";
    ExportResult res = SessionExporter::exportTake(sessDir, takeDir, QStringLiteral("Note about PATIENT_X"), outDir, opt);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    QVERIFY(!QFile::exists(outDir + "/note.md"));

    // Verify ZERO occurrences of PATIENT_X in any exported text file!
    QDirIterator it(outDir, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString fp = it.next();
        if (fp.endsWith(".wav")) continue;
        QFile f(fp);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY2(!QString::fromUtf8(f.readAll()).contains(QStringLiteral("PATIENT_X")), qPrintable(fp));
    }
}

void TestOratoV4Window::testPhase7StreamedExportAndMemoryRelease() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. PlayoutTracker releases PCM buffers while preserving finalized interval metadata
    PlayoutTracker pt;
    const QByteArray pcm = makeSinePcm16(24000, 1000, 440);
    pt.recordReceivedChunk("r1", "ep1", pcm, {24000, 1, "pcm_s16le", 2}, 0, 1);
    pt.markPlaybackStarted("r1", 100'000, 0);
    pt.commitProgress("r1", 12000, 100'000);
    PlayoutInterval iv = pt.finalizePlayback("r1", 12000, 100'000, false, QStringLiteral("cancelled"));
    QCOMPARE(iv.playedFrameCount, 12000LL);
    QCOMPARE(iv.sourceFrameCount, 24000LL);
    pt.releaseResponseBuffers("r1");
    QCOMPARE(pt.receivedPcmForResponse("r1").size(), 0);
    QCOMPARE(pt.renderedPcmForResponse("r1").size(), 0);
    // Finalize remains idempotent!
    PlayoutInterval iv2 = pt.finalizePlayback("r1", 12000, 100'000, false, QStringLiteral("cancelled"));
    QCOMPARE(iv2.playedFrameCount, 12000LL);

    // 2. Streamed multi-turn 2-minute WAV export (< 50 ms drift)
    QString sessDir = tmp.path() + "/sess";
    QString takeDir = sessDir + "/conversations/t_stream";
    TakeManifest mf;
    mf.sessionId = "sess"; mf.takeId = "t_stream"; mf.threadId = "th1";
    mf.durationUs = 120'000'000LL; mf.status = "sealed";
    TrackWriter writer(takeDir, mf);
    writer.start();
    const QByteArray oneSec48 = makeSinePcm16(48000, 1000, 440);
    for (int s = 0; s < 120; ++s) {
        QVERIFY(writer.appendAudioBlock(TrackKind::Mic, oneSec48, {48000, 1, "pcm_s16le", 2}, s * 1'000'000LL, s * 48000LL));
    }
    writer.stopAndFlush(true);

    ExportOptions opt;
    opt.level = ExportLevel::Study;
    opt.exportRateHz = 48000;
    QString outDir = tmp.path() + "/streamed_out";
    ExportResult res = SessionExporter::exportTake(sessDir, takeDir, QString(), outDir, opt);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    WavChunkHeaderInfo info = inspectWavFile(outDir + "/conversation.wav");
    QVERIFY(info.valid);
    const qint64 expectedFrames = 120LL * 48000;
    QVERIFY(std::abs(info.frameCount - expectedFrames) < 48 * 50); // < 50 ms drift!
}

void TestOratoV4Window::testSophonRestartAndServerDrop() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    BudgetController budget(tmp.path() + "/ledger.json");
    budget.setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    ResourceMonitor res;
    ConversationController ctrl(&budget, &res);

    auto sink = std::make_shared<FakeAudioOutputSink>(24000, true);
    ctrl.liveVoiceOutput()->setSink(sink);
    ctrl.setCaptureHooks([](const QString &, QString *) { return true; }, [](const QString &) {});
    ctrl.setVoiceStartHook([&](quint64, const QString &ep, const QString &, const ResumeSelection &, const QString &, QString *) {
        ctrl.notifyServiceReady(ServiceKind::SophonVoice, ep);
        return true;
    });

    QVERIFY(ctrl.openTake(tmp.path() + "/sess", tmp.path() + "/sess/conversations/t1", "s1", "t1", "th1", "SophonRestart"));
    ResumeSelection sel;
    sel.localRecording = true;
    sel.sophonVoice = true;
    QString err;
    QVERIFY2(ctrl.startWithSelection(sel, &err), qPrintable(err));

    // 1. Pause (starts 2s closing timer) and restart immediately -> closing timer MUST NOT flip Ready -> Off!
    ctrl.pauseAll(QStringLiteral("manual"));
    QVERIFY2(ctrl.startWithSelection(sel, &err), qPrintable(err));
    QCOMPARE(OratoV2::toString(ctrl.voiceState()), QStringLiteral("Ready"));
    QTest::qWait(2200);
    QCOMPARE(OratoV2::toString(ctrl.voiceState()), QStringLiteral("Ready"));
    QVERIFY(ctrl.isVoiceConnected());

    // 2. LiveVoiceOutput closes sink on cancelResponse and reopens cleanly on next reply; true FIFO drain works!
    const QByteArray pcm = makeSinePcm16(24000, 50, 440); // 1200 frames
    QVERIFY(ctrl.liveVoiceOutput()->enqueueAudio(QStringLiteral("r1"), pcm, {24000, 1, "pcm_s16le", 2}, 0));
    ctrl.liveVoiceOutput()->cancelResponse(QStringLiteral("r1"));
    QVERIFY(!sink->isOpen());
    sink->setAutoConsume(false);
    QSignalSpy drainedSpy(ctrl.liveVoiceOutput(), &LiveVoiceOutput::playbackDrained);
    QVERIFY(ctrl.liveVoiceOutput()->enqueueAudio(QStringLiteral("r2"), pcm, {24000, 1, "pcm_s16le", 2}, 0));
    QVERIFY(sink->isOpen());
    ctrl.liveVoiceOutput()->markEndOfStream(QStringLiteral("r2"));
    QVERIFY(ctrl.liveVoiceOutput()->enqueueAudio(QStringLiteral("r3"), pcm, {24000, 1, "pcm_s16le", 2}, 100));
    ctrl.liveVoiceOutput()->markEndOfStream(QStringLiteral("r3"));
    QCOMPARE(drainedSpy.count(), 0);
    sink->consumeFrames(1200);
    ctrl.liveVoiceOutput()->pumpNow();
    QCOMPARE(drainedSpy.count(), 1);
    QCOMPARE(drainedSpy.at(0).at(0).toString(), QStringLiteral("r2"));
    sink->consumeFrames(1200);
    ctrl.liveVoiceOutput()->pumpNow();
    QCOMPARE(drainedSpy.count(), 2);
    QCOMPARE(drainedSpy.at(1).at(0).toString(), QStringLiteral("r3"));

    // 3. Unexpected remote disconnect transitions truthfully to Failed and stops active voice flag!
    ctrl.notifyRemoteServiceClosed(ServiceKind::SophonVoice);
    QCOMPARE(OratoV2::toString(ctrl.voiceState()), QStringLiteral("Failed"));
    QVERIFY(!ctrl.isVoiceConnected());
}

void TestOratoV4Window::testOpenRouterSttEndToEnd() {
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Preset models & persistence
    const QStringList presets = OpenRouterSttClient::presetModels();
    QVERIFY(presets.contains(QStringLiteral("openai/whisper-large-v3-turbo")));
    QVERIFY(presets.contains(QStringLiteral("qwen/qwen3-asr-1.7b")));

    const QString ini = tmp.path() + "/prefs.ini";
    AppPreferences p;
    p.recordTranscriptionMode = RecordTranscriptionMode::OpenRouterStt;
    p.openRouterSttModel = QStringLiteral("qwen/qwen3-asr-1.7b");
    QVERIFY(AppSettingsStore::save(p, ini));
    const AppPreferences loaded = AppSettingsStore::load(ini);
    QCOMPARE(OratoV2::toString(loaded.recordTranscriptionMode), QStringLiteral("openrouter_stt"));
    QCOMPARE(loaded.openRouterSttModel, QStringLiteral("qwen/qwen3-asr-1.7b"));

    // 2. Payload builder & model catalog parsing
    OpenRouterSttConfig pcfg;
    pcfg.model = QStringLiteral("openai/whisper-large-v3-turbo");
    pcfg.language = QStringLiteral("auto");
    pcfg.requireZdr = true;
    pcfg.denyDataCollection = true;
    const QJsonObject payload = OpenRouterSttClient::buildRequestPayload(pcfg, QByteArray("RIFFfake"), true);
    QCOMPARE(payload.value("response_format").toString(), QStringLiteral("verbose_json"));
    QVERIFY(!payload.contains("language"));
    QCOMPARE(payload.value("input_audio").toObject().value("format").toString(), QStringLiteral("wav"));
    QVERIFY(payload.value("provider").toObject().value("zdr").toBool());
    QCOMPARE(payload.value("provider").toObject().value("data_collection").toString(), QStringLiteral("deny"));

    const QByteArray modelsJson = R"({"data":[{"id":"openai/whisper-1","name":"Whisper 1","output_modalities":[{"type":"transcription","supported_parameters":{"response_format":{"type":"enum","values":["json","verbose_json"]},"timestamp_granularities":{"type":"array","items":{"type":"enum","values":["word","segment"]}}}}]}]})";
    const auto parsedModels = OpenRouterSttClient::parseModelsResponse(modelsJson);
    QCOMPARE(parsedModels.size(), 1);
    QVERIFY(parsedModels[0].supportsVerboseJson);
    QVERIFY(parsedModels[0].supportsWordTimestamps);

    // 3. Budget block at $0.00 (zero HTTP calls made)
    BudgetController zeroBudget(tmp.path() + "/zero.json");
    OpenRouterSttClient zeroClient(&zeroBudget);
    std::vector<float> shortPcm(16000, 0.1f);
    QString err;
    QVERIFY(!zeroClient.transcribe(shortPcm, "t1", 1, pcfg, "dummy-key", &err));
    QVERIFY(err.contains("$0.00"));

    // 4. Local HTTP mock server: 50s audio (2 chunks: 45s + 5s), chunk 1 rejects verbose_json (400) -> retries with json!
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    int reqCount = 0;
    QStringList seenFormats;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
        QTcpSocket *sock = server.nextPendingConnection();
        auto buf = std::make_shared<QByteArray>();
        QObject::connect(sock, &QTcpSocket::readyRead, sock, [&, sock, buf]() {
            buf->append(sock->readAll());
            const int hdrEnd = buf->indexOf("\r\n\r\n");
            if (hdrEnd < 0) return;
            const QByteArray hdrs = buf->left(hdrEnd);
            int contentLen = 0;
            for (const QByteArray &line : hdrs.split('\n')) {
                if (line.toLower().startsWith("content-length:")) {
                    contentLen = line.mid(15).trimmed().toInt();
                }
            }
            if (buf->size() < hdrEnd + 4 + contentLen) return;
            const QByteArray bodyBytes = buf->mid(hdrEnd + 4, contentLen);
            const QJsonObject reqObj = QJsonDocument::fromJson(bodyBytes).object();
            const QString fmt = reqObj.value("response_format").toString();
            seenFormats.append(fmt);
            ++reqCount;

            int httpCode = 200;
            QByteArray respBody;
            if (reqCount == 1) {
                httpCode = 400;
                respBody = R"({"error":{"message":"verbose_json unsupported"}})";
            } else if (reqCount == 2) {
                respBody = R"({"text":"First chunk text.","usage":{"seconds":45,"cost":0.0005}})";
            } else {
                respBody = R"({"text":"Second chunk text.","segments":[{"id":0,"start":0.2,"end":2.4,"text":"Second chunk text."}],"usage":{"seconds":5,"cost":0.0001}})";
            }
            QByteArray httpResp = QString("HTTP/1.1 %1 OK\r\nContent-Type: application/json\r\nX-Generation-Id: gen-stt-%2\r\nContent-Length: %3\r\nConnection: close\r\n\r\n")
                                      .arg(httpCode).arg(reqCount).arg(respBody.size()).toUtf8() + respBody;
            sock->write(httpResp);
            sock->flush();
            sock->disconnectFromHost();
        });
    });

    BudgetController budget(tmp.path() + "/paid.json");
    budget.setLimits(BudgetLimits::illustrativeFiveDollarPlan());
    OpenRouterSttClient stt(&budget);
    QSignalSpy doneSpy(&stt, &OpenRouterSttClient::transcriptionCompletedForTake);
    QSignalSpy failSpy(&stt, &OpenRouterSttClient::transcriptionFailedForTake);

    OpenRouterSttConfig cfg;
    cfg.endpoint = QString("http://127.0.0.1:%1/api/v1/audio/transcriptions").arg(server.serverPort());
    cfg.model = QStringLiteral("openai/whisper-large-v3-turbo");
    cfg.language = QStringLiteral("de");

    std::vector<float> fiftySec(50 * 16000, 0.05f);
    QVERIFY2(stt.transcribe(fiftySec, "take_stt", 3, cfg, "dummy-openrouter-key", &err), qPrintable(err));
    QTRY_VERIFY_WITH_TIMEOUT(doneSpy.count() == 1 || failSpy.count() == 1, 5000);
    QVERIFY2(failSpy.count() == 0, failSpy.isEmpty() ? "" : qPrintable(failSpy.at(0).at(2).toString()));
    QCOMPARE(doneSpy.at(0).at(0).toString(), QStringLiteral("take_stt"));
    QCOMPARE(doneSpy.at(0).at(1).toInt(), 3);
    const QList<AudioSegment> segs = doneSpy.at(0).at(2).value<QList<AudioSegment>>();
    QCOMPARE(segs.size(), 2);
    QCOMPARE(segs[0].text, QStringLiteral("First chunk text."));
    QCOMPARE(segs[0].startMs, 0LL);
    QCOMPARE(segs[0].endMs, 45000LL);
    QCOMPARE(segs[1].text, QStringLiteral("Second chunk text."));
    QCOMPARE(segs[1].startMs, 45200LL); // 45s chunk offset + 0.2s segment start!
    QCOMPARE(segs[1].endMs, 47400LL);   // 45s chunk offset + 2.4s segment end!
    QCOMPARE(seenFormats, (QStringList{"verbose_json", "json", "verbose_json"}));
    // Reconciled reported cost: $0.0005 + $0.0001 = 600 micro-USD!
    QCOMPARE(budget.snapshot("take_stt").reportedMicroUsd, 600LL);
}

QTEST_MAIN(TestOratoV4Window)
#include "test_orato_v4_window.moc"
