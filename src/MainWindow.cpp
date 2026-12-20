#include "MainWindow.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QFileDialog>
#include <QMessageBox>
#include <QStatusBar>
#include <QGroupBox>
#include <QShortcut>
#include <QKeySequence>
#include <QTableWidget>
#include <QHeaderView>
#include <QDesktopServices>
#include <QUrl>
#include <QDir>
#include <QDebug>
#include <QEvent>
#include <QResizeEvent>
#include <QCloseEvent>
#include <QApplication>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QMenu>
#include <QProgressDialog>
#include <QThread>
#include <QPointer>
#include <cmath>
#include "widgets/ModelManagerDialog.h"
#include "widgets/ConfigDialog.h"
#include "widgets/SessionItemDelegate.h"
#include "widgets/FlowLayout.h"
#include "widgets/ConversationDialogs.h"
#include "conversation/SessionExporter.h"
#include "conversation/SecurityUtils.h"

MainWindow::MainWindow(QWidget *parent, const QString &prefsOverridePath, bool testMode)
    : QMainWindow(parent)
    , m_prefsOverridePath(prefsOverridePath)
    , m_testMode(testMode) {
    setWindowTitle(tr("Orato — Speech & Pronunciation Studio"));
    setWindowIcon(QIcon(":/icons/orato.png"));
    resize(1320, 880);
    setMinimumSize(780, 520);

    m_prefs = OratoV2::AppSettingsStore::load(m_prefsOverridePath);
    m_sidebarOnRight = m_prefs.sidebarOnRight;
    m_savedSidebarWidth = m_prefs.sidebarWidth;

    // Core managers
    m_recorder = new AudioRecorder(this);
    m_recorder->setInputGain(m_prefs.inputGain);
    m_player = new AudioPlayer(this);
    m_player->setVolume(m_prefs.monitorVolumePercent / 100.0f);
    m_whisper = new WhisperEngine(this);
    m_whisper->setLanguage(m_prefs.defaultLanguage);
    m_whisper->setTranslate(m_prefs.whisperTranslateToEnglish);
    if (m_prefs.whisperThreads > 0) m_whisper->setThreads(m_prefs.whisperThreads);
    if (!m_prefs.whisperModelPath.isEmpty()) m_whisper->setModelPath(m_prefs.whisperModelPath);
    m_modelManager = new ModelManager(this);
    m_tts = new PocketTTSEngine(this);
    m_sessionManager = new SessionManager(this);

    setupConversationSubsystem();
    setupUi();
    applyThemeAndPreferences(m_prefs);

    // Setup Keyboard Shortcuts (guarded so typing NEVER triggers recording/replay!)
    auto *spaceShortcut = new QShortcut(QKeySequence(Qt::Key_Space), this);
    connect(spaceShortcut, &QShortcut::activated, this, [this]() {
        if (isTextInputFocused()) return;
        if (m_currentLayout == WorkspaceLayout::Conversation && m_convController) {
            if (m_convController->canPlaySavedAudioIntoLiveMic()) {
                m_convController->player()->togglePlayPause();
            }
        } else {
            onPlayToggle();
        }
    });

    auto *replayShortcut = new QShortcut(QKeySequence(Qt::Key_R), this);
    connect(replayShortcut, &QShortcut::activated, this, [this]() {
        if (isTextInputFocused()) return;
        if (m_currentLayout == WorkspaceLayout::Conversation && m_convController) {
            if (!m_convController->canPlaySavedAudioIntoLiveMic()) return;
            auto *wf = m_convWorkspace ? m_convWorkspace->waveformWidget() : nullptr;
            if (wf && wf->hasSelection()) {
                m_convController->player()->playRangeUs(wf->selectionStartUs(), wf->selectionEndUs(), false);
            }
        } else {
            onReplayCurrentSentence();
        }
    });

    auto *sidebarShortcut = new QShortcut(QKeySequence("Ctrl+B"), this);
    connect(sidebarShortcut, &QShortcut::activated, this, &MainWindow::onSidebarToggle);

    // Initial hardware and models discovery
    refreshAudioDevices();
    refreshModelList();
    updateSessionList();

    // Optional background Whisper preload only outside test mode
    QString defaultModelPath = m_prefs.whisperModelPath;
    if (!m_testMode) {
        if (defaultModelPath.isEmpty() || !QFile::exists(defaultModelPath)) {
            for (const auto &p : m_modelManager->presetModels()) {
                if (m_modelManager->isModelInstalled(p.id)) {
                    defaultModelPath = m_modelManager->getModelPath(p.id);
                    break;
                }
            }
        }
        if (defaultModelPath.isEmpty()) {
            auto models = m_modelManager->installedModels();
            if (!models.isEmpty()) defaultModelPath = models.first().filePath;
        }
        if (!defaultModelPath.isEmpty()) {
            m_whisper->preloadModel(defaultModelPath);
        }
    }

    // Load initial session
    auto sessions = m_sessionManager->listSessions();
    if (!sessions.isEmpty()) {
        m_sessionListWidget->setCurrentRow(0);
    } else {
        onNewSession();
    }

    // Truthful readiness status (never claims heavy engines are preloaded if absent — Phase 6!)
    QStringList readyParts;
    readyParts << (m_recorder->defaultDevice().isNull() ? tr("No mic detected") : tr("Mic ready"));
    readyParts << (defaultModelPath.isEmpty() ? tr("No Whisper model") : tr("Whisper model found"));
    readyParts << (m_tts->isAvailable() ? tr("Pocket TTS on-demand") : tr("Pocket TTS missing"));
    statusBar()->showMessage(readyParts.join(QStringLiteral(" · ")));
}

MainWindow::~MainWindow() {
    // Disconnect cloud & recorder callbacks before child widgets are destroyed
    if (m_recordSonioxClient) {
        m_recordSonioxClient->disconnect(this);
        m_recordSonioxClient->disconnectImmediately(QStringLiteral("window_destroyed"));
    }
    if (m_sophonClient) {
        m_sophonClient->disconnect(this);
        m_sophonClient->disconnectImmediately(QStringLiteral("window_destroyed"));
    }
    if (m_sonioxClient) {
        m_sonioxClient->disconnect(this);
        m_sonioxClient->disconnectImmediately(QStringLiteral("window_destroyed"));
    }
    if (m_openRouterClient) {
        m_openRouterClient->disconnect(this);
        m_openRouterClient->abortActive();
    }
    if (m_openRouterSttClient) {
        m_openRouterSttClient->disconnect(this);
        m_openRouterSttClient->cancel();
    }
    if (m_recorder) {
        m_recorder->disconnect(this);
        if (m_recorder->state() != AudioRecorder::State::Stopped) {
            m_recorder->stopRecording();
        }
    }
    if (m_convController) {
        m_convController->disconnect(this);
        m_convController->closeTake();
    }
}

void MainWindow::applyThemeAndPreferences(const OratoV2::AppPreferences &prefs) {
    m_prefs = prefs;
    if (prefs.theme == QStringLiteral("light")) {
        setStyleSheet(
            "QMainWindow { background-color: #f4f6f9; color: #0f172a; }"
            "QWidget { color: #0f172a; font-family: -apple-system, BlinkMacSystemFont, 'Inter', 'Segoe UI', Roboto, sans-serif; }"
            "QPushButton { background-color: #e2e8f0; border: 1px solid #cbd5e1; border-radius: 5px; padding: 4px 8px; color: #0f172a; font-size: 12px; }"
            "QPushButton:hover { background-color: #cbd5e1; }"
            "QComboBox, QLineEdit, QPlainTextEdit, QListWidget { background-color: #ffffff; border: 1px solid #cbd5e1; color: #0f172a; border-radius: 5px; }"
            "QStatusBar { background-color: #e2e8f0; color: #334155; border-top: 1px solid #cbd5e1; font-size: 11px; }"
        );
    } else {
        setStyleSheet(
            "QMainWindow { background-color: #0f1013; color: #f8fafc; }"
            "QWidget { color: #f8fafc; font-family: -apple-system, BlinkMacSystemFont, 'Inter', 'Segoe UI', Roboto, Helvetica, Arial, sans-serif; }"
            "QSplitter::handle { background-color: #272a34; }"
            "QSplitter::handle:horizontal { width: 4px; }"
            "QSplitter::handle:vertical { height: 4px; }"
            "QSplitter::handle:hover { background-color: #4f46e5; }"
            "QGroupBox { font-weight: 600; border: 1px solid #272a34; border-radius: 6px; margin-top: 10px; padding-top: 12px; }"
            "QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 4px; color: #818cf8; }"
            "QPushButton { background-color: #1e2129; border: 1px solid #333846; border-radius: 5px; padding: 4px 8px; color: #f8fafc; font-size: 12px; font-weight: 500; }"
            "QPushButton:hover { background-color: #2a2e3b; border-color: #4f46e5; }"
            "QPushButton:pressed { background-color: #16181f; }"
            "QPushButton:disabled { background-color: #181a20; color: #64748b; border-color: #252833; }"
            "QComboBox { background-color: #1a1c23; border: 1px solid #333846; border-radius: 5px; padding: 3px 8px; color: #f8fafc; min-height: 22px; font-size: 12px; }"
            "QComboBox::drop-down { border: none; width: 18px; }"
            "QComboBox QAbstractItemView { background-color: #1a1c23; color: #f8fafc; selection-background-color: #4338ca; border: 1px solid #333846; }"
            "QLineEdit { background-color: #1a1c23; border: 1px solid #333846; border-radius: 5px; padding: 4px 8px; color: #f8fafc; font-size: 12px; }"
            "QLineEdit:focus { border-color: #6366f1; background-color: #20232c; }"
            "QSlider::groove:horizontal { height: 5px; background: #272a34; border-radius: 2px; }"
            "QSlider::sub-page:horizontal { background: #4f46e5; border-radius: 2px; }"
            "QSlider::handle:horizontal { background: #818cf8; width: 14px; margin-top: -5px; margin-bottom: -5px; border-radius: 7px; }"
            "QTabWidget::pane { border: 1px solid #272a34; background-color: #14161c; border-radius: 6px; }"
            "QTabBar::tab { background: #1a1c23; color: #94a3b8; padding: 6px 14px; border-top-left-radius: 5px; border-top-right-radius: 5px; margin-right: 3px; font-weight: 600; font-size: 12px; }"
            "QTabBar::tab:selected { background: #14161c; color: #818cf8; border: 1px solid #272a34; border-bottom: none; }"
            "QTabBar::tab:hover:!selected { background: #222631; color: #e2e8f0; }"
            "QListWidget { background-color: #14161c; border: 1px solid #272a34; border-radius: 6px; outline: none; }"
            "QListWidget::item { padding: 8px; border-bottom: 1px solid #1e2129; border-radius: 4px; margin: 1px 2px; }"
            "QListWidget::item:selected { background-color: #262a36; color: #818cf8; }"
            "QListWidget::item:hover:!selected { background-color: #1a1c23; }"
            "QStatusBar { background-color: #14161c; color: #94a3b8; border-top: 1px solid #20232b; font-size: 11px; }"
        );
    }
    QFont f = font();
    f.setPointSizeF(std::max(8.0, 10.0 * prefs.fontScalePercent / 100.0));
    setFont(f);
    if (m_recorder) m_recorder->setInputGain(prefs.inputGain);
    if (m_player) m_player->setVolume(prefs.monitorVolumePercent / 100.0f);
    if (m_convController) {
        m_convController->setSettings(prefs.toConversationSettings());
        if (m_convController->liveVoiceOutput()) {
            m_convController->liveVoiceOutput()->setOutputDeviceId(prefs.outputDeviceId);
            m_convController->liveVoiceOutput()->setVolume(prefs.monitorVolumePercent / 100.0f);
        }
    }
    if (m_recordTransModeCombo) {
        int idx = m_recordTransModeCombo->findData(static_cast<int>(prefs.recordTranscriptionMode));
        if (idx >= 0) m_recordTransModeCombo->setCurrentIndex(idx);
    }
    if (m_openRouterSttModelCombo) {
        m_openRouterSttModelCombo->blockSignals(true);
        if (!prefs.openRouterSttModel.trimmed().isEmpty() &&
            m_openRouterSttModelCombo->findText(prefs.openRouterSttModel.trimmed()) < 0) {
            m_openRouterSttModelCombo->addItem(prefs.openRouterSttModel.trimmed(), prefs.openRouterSttModel.trimmed());
        }
        m_openRouterSttModelCombo->setCurrentText(prefs.openRouterSttModel);
        m_openRouterSttModelCombo->blockSignals(false);
    }
    updateRecordTranscriptionUi();
    if (m_convWorkspace) m_convWorkspace->refreshSetupSummary();
}

void MainWindow::setupUi() {
    auto *centralWidget = new QWidget(this);
    setCentralWidget(centralWidget);

    auto *mainLayout = new QHBoxLayout(centralWidget);
    mainLayout->setContentsMargins(4, 4, 4, 4);
    mainLayout->setSpacing(0);

    // Resizable Main Splitter (Left Sidebar + Right Studio)
    m_mainSplitter = new QSplitter(Qt::Horizontal, centralWidget);
    m_mainSplitter->setChildrenCollapsible(false); // Smooth, continuous resizing without snapping to 0
    m_mainSplitter->setHandleWidth(6);

    // 1. Sidebar (Sessions panel)
    m_sidebarWidget = new QWidget(m_mainSplitter);
    m_sidebarWidget->setMinimumWidth(220);
    setupSidebar(m_sidebarWidget);
    m_mainSplitter->addWidget(m_sidebarWidget);

    // 2. Right Studio Area
    m_studioWidget = new QWidget(m_mainSplitter);
    m_studioWidget->setMinimumWidth(450);
    auto *studioLayout = new QVBoxLayout(m_studioWidget);
    studioLayout->setContentsMargins(4, 3, 4, 3);
    studioLayout->setSpacing(4);

    // Shared Session Header (OUTSIDE Record/Conversation workspace stack — Phase 5 / R7!)
    auto *sharedHeader = new QWidget(m_studioWidget);
    setupSessionHeader(sharedHeader);
    studioLayout->addWidget(sharedHeader);

    // Top-level workspace stack: Page 0 = Record, Page 1 = Conversation
    m_topModeStack = new QStackedWidget(m_studioWidget);

    // --- Page 0: Record Workspace (Record toolbar + waveform + Notes/Sentences/Tabs) ---
    m_recordPage = new QWidget(m_topModeStack);
    auto *recordLayout = new QVBoxLayout(m_recordPage);
    recordLayout->setContentsMargins(0, 0, 0, 0);
    recordLayout->setSpacing(4);

    m_topBarWidget = new QWidget(m_recordPage);
    setupRecordToolbar(m_topBarWidget);
    recordLayout->addWidget(m_topBarWidget);

    m_legacyWaveformContainer = new QWidget(m_recordPage);
    setupWaveformArea(m_legacyWaveformContainer);
    recordLayout->addWidget(m_legacyWaveformContainer);

    m_workspaceStack = new QStackedWidget(m_recordPage);

    m_noteEditor = new MarkdownNoteEditor(this);
    connect(m_noteEditor, &MarkdownNoteEditor::textChanged, this, [this]() {
        m_currentSession.noteMarkdown = m_noteEditor->markdownText();
        m_notesDirty = true;
    });
    connect(m_noteEditor, &MarkdownNoteEditor::timestampClicked,
            this, &MainWindow::onNoteTimestampClicked);

    m_sentenceListView = new SentenceListView(this);
    connect(m_sentenceListView, &SentenceListView::playSentenceRequested,
            this, [this](qint64 startMs, qint64 endMs, bool loop) {
        m_player->playSegment(startMs, endMs, loop);
    });
    connect(m_sentenceListView, &SentenceListView::ttsSentenceRequested,
            this, &MainWindow::onTtsSentenceRequested);
    connect(m_sentenceListView, &SentenceListView::appendToNoteRequested,
            this, [this](qint64 ms, const QString &text) {
        m_noteEditor->appendSentence(ms, text);
    });
    connect(m_sentenceListView, &SentenceListView::segmentsChanged, this, [this]() {
        m_currentSession.segments = m_sentenceListView->segments();
        if (auto *t = m_currentSession.currentTake(); t && !m_sessionManager->isConversationTake(*t)) {
            t->segments = m_currentSession.segments;
        }
        m_waveformWidget->setSegments(m_currentSession.segments);
    });

    m_workspaceSplitter = new QSplitter(Qt::Vertical, m_workspaceStack);
    m_workspaceSplitter->addWidget(m_noteEditor);
    m_workspaceSplitter->addWidget(m_sentenceListView);
    m_workspaceSplitter->setStretchFactor(0, 1);
    m_workspaceSplitter->setStretchFactor(1, 1);
    m_workspaceStack->addWidget(m_workspaceSplitter);

    m_tabWidget = new QTabWidget(m_workspaceStack);
    auto *ttsTabWidget = new QWidget(this);
    setupTtsStudioTab(ttsTabWidget);
    m_tabWidget->addTab(ttsTabWidget, QIcon(":/icons/volume.svg"), tr("TTS Studio"));
    auto *modelTabWidget = new QWidget(this);
    setupModelManagerTab(modelTabWidget);
    m_tabWidget->addTab(modelTabWidget, QIcon(":/icons/cpu.svg"), tr("Whisper Models"));
    m_workspaceStack->addWidget(m_tabWidget);

    recordLayout->addWidget(m_workspaceStack, 1);
    m_topModeStack->addWidget(m_recordPage);

    // --- Page 1: Conversation Workspace (NO Record, Append, Retake, or Whisper controls!) ---
    m_convWorkspace = new OratoV2::ConversationWorkspaceWidget(m_convController, m_topModeStack);
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::startConversationRequested, this,
            [this](const OratoV2::ResumeSelection &sel) {
        ensureConversationTakeForAction();
        QString err;
        if (!m_convController->startWithSelection(sel, &err)) {
            QMessageBox::warning(this, tr("Cannot Start Conversation"), err);
            m_convWorkspace->refreshSetupSummary();
        } else {
            m_convWorkspace->reloadCurrentTake();
        }
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::localNoteFromSetupRequested, this,
            [this](const QString &text) {
        ensureConversationTakeForAction();
        m_convController->addLocalNote(text);
        m_convWorkspace->reloadCurrentTake();
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::askAiFromSetupRequested, this,
            [this](const QString &text) {
        ensureConversationTakeForAction();
        m_convWorkspace->reloadCurrentTake();
        emit m_convWorkspace->chatView()->askAiRequested(text);
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::loadDemoRequested, this, &MainWindow::onLoadOfflineDemo);
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::exportRequested, this, &MainWindow::onExportConversation);
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::importArchiveRequested, this, &MainWindow::onImportConversationArchive);
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::continueInNewTakeRequested, this, [this]() {
        onContinueInNewConversationTake();
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::recordRetryRequested, this, [this](const QString &fid, const QString &cid) {
        onContinueInNewConversationTake(fid, cid);
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::testSpeakerRequested, this, [this]() {
        if (m_convController && m_convController->liveVoiceOutput()) {
            QString err;
            if (!m_convController->liveVoiceOutput()->playLocalTestTone(&err)) {
                QMessageBox::warning(this, tr("Speaker Test Failed"), err);
            } else {
                statusBar()->showMessage(tr("Playing local test tone ($0)."), 2500);
            }
        }
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::settingsRequested, this, [this]() {
        ConfigDialog dlg(m_whisper, m_modelManager, m_tts, m_player, m_sidebarOnRight, this, m_convController, m_prefs);
        connect(&dlg, &ConfigDialog::preferencesApplied, this, [this](const OratoV2::AppPreferences &p) {
            applyThemeAndPreferences(p);
            OratoV2::AppSettingsStore::save(p, m_prefsOverridePath);
            refreshModelList();
        });
        connect(&dlg, &ConfigDialog::sidebarDockSideChanged, this, [this](bool onRight) {
            if (onRight != m_sidebarOnRight) onToggleSidebarDockSide();
        });
        connect(&dlg, &ConfigDialog::openModelManagerRequested, this, &MainWindow::onOpenModelManager);
        connect(&dlg, &ConfigDialog::testSpeakerRequested, m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::testSpeakerRequested);
        dlg.openConversationTab();
        dlg.exec();
        if (m_convWorkspace) m_convWorkspace->refreshSetupSummary();
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::askAiSendRequested, this,
            [this](const QString &draft, const QList<QPair<QString, QString>> &ctx,
                   const QStringList &ctxIds, const QString &model, int maxTokens) {
        if (!m_convController || !m_openRouterClient) return;
        QString msgId = OratoV2::newId("ask");
        OratoV2::ThreadMessage um;
        um.id = OratoV2::newId("user");
        um.threadId = m_convController->threadId();
        um.role = OratoV2::SpeakerRole::Me;
        um.origin = OratoV2::TurnOrigin::TypedAskAi;
        um.state = OratoV2::DeliveryState::Final;
        um.source = QStringLiteral("typed");
        um.text = draft;
        um.takeId = m_convController->takeId();
        um.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        if (m_convController->journal()) m_convController->journal()->appendOrUpdate(um);
        m_convWorkspace->chatView()->upsertMessage(um);

        OratoV2::TextChatRequest req;
        req.messageId = msgId;
        req.takeId = m_convController->takeId();
        req.contextMessages = ctx;
        req.contextIds = ctxIds;
        req.userText = draft;
        auto cfg = m_convController->settings();
        req.config = {cfg.openRouterEndpoint, model, cfg.openRouterRequireZdr, cfg.openRouterDenyDataCollection, maxTokens};

        QString err;
        QString key = OratoV2::SecretStore::getKey(OratoV2::SecretStore::Provider::OpenRouter);
        if (!m_openRouterClient->sendStreamingChat(m_convController->textGeneration(), req, key, &err)) {
            QMessageBox::warning(this, tr("Ask AI Blocked"), err);
        } else {
            m_convWorkspace->chatView()->composer()->clear();
        }
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::cloudReviewRequested, this,
            [this](const QString &cueId, int rev) {
        if (!m_convController || !m_openRouterClient) return;
        OratoV2::TranscriptCue cue;
        if (!m_convController->timeline()->cueById(cueId, cue)) return;
        OratoV2::FeedbackRequest req;
        req.takeId = m_convController->takeId();
        req.cue = cue;
        req.revision = rev;
        req.targetLanguage = m_currentSession.language;
        auto cfg = m_convController->settings();
        req.config = {cfg.openRouterEndpoint, cfg.openRouterModel, cfg.openRouterRequireZdr, cfg.openRouterDenyDataCollection, cfg.openRouterMaxOutputTokens};
        QString err;
        QString key = OratoV2::SecretStore::getKey(OratoV2::SecretStore::Provider::OpenRouter);
        if (!m_openRouterClient->sendFeedbackReview(m_convController->textGeneration(), req, key, &err)) {
            QMessageBox::warning(this, tr("Review Blocked"), err);
        }
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::syntheticExampleRequested, this,
            [this](const QString &feedbackId, const QString &text) {
        if (!m_tts || text.trimmed().isEmpty()) return;
        m_pendingConvTtsFeedbackId = feedbackId;
        QString outDir = m_sessionManager->getTtsDirectory(m_currentSession.id);
        QDir().mkpath(outDir);
        const QString lang = m_currentSession.language;
        const QString voice = OratoV2::AppSettingsStore::preferredTtsVoice(m_prefs, lang);
        const QString hash = OratoV2::SecurityUtils::sha256Bytes((text + "|" + lang + "|" + voice).toUtf8()).left(10);
        QString outPath = QString("%1/synthetic_%2_%3.wav").arg(outDir, feedbackId, hash);
        if (QFile::exists(outPath)) {
            m_player->setSource(outPath);
            m_player->play();
            statusBar()->showMessage(tr("Playing Synthetic Pocket TTS example (NOT original recording)."), 4000);
            return;
        }
        m_requestingTtsSentenceId = -1;
        m_tts->generateSpeech(text, outPath, lang, voice);
    });
    m_topModeStack->addWidget(m_convWorkspace);

    studioLayout->addWidget(m_topModeStack, 1);
    m_mainSplitter->addWidget(m_studioWidget);

    m_mainSplitter->setSizes({m_savedSidebarWidth, 1020});
    mainLayout->addWidget(m_mainSplitter);

    connect(m_mainSplitter, &QSplitter::splitterMoved, this, [this]() {
        if (m_flowContainer) m_flowContainer->updateGeometry();
        if (m_topBarWidget) {
            m_topBarWidget->updateGeometry();
            if (m_topBarWidget->parentWidget() && m_topBarWidget->parentWidget()->layout()) {
                m_topBarWidget->parentWidget()->layout()->activate();
            }
        }
        m_sessionListWidget->doItemsLayout();
    });

    // Connect core recorder signals (routed cleanly by capture mode & take ID — Phase 1 & 4!)
    connect(m_recorder, &AudioRecorder::durationChanged, this, &MainWindow::onRecordingDurationChanged);
    connect(m_recorder, &AudioRecorder::levelChanged, m_levelMeter, &AudioLevelMeter::setLevels);
    connect(m_recorder, &AudioRecorder::legacyRecordingFinished, this, &MainWindow::onLegacyRecordingFinished);
    connect(m_recorder, &AudioRecorder::liveAudioUpdated, this, [this](const std::vector<float> &liveSamples, qint64 durMs) {
        if (m_recorder->captureMode() == AudioRecorder::CaptureMode::LegacyRecord) {
            m_currentAudioPcm = liveSamples;
            m_waveformWidget->setLiveAudioData(liveSamples, durMs);
            m_recordingTimeLabel->setText(formatTime(durMs));
        }
    });

    // Connect core player signals
    connect(m_player, &AudioPlayer::positionChanged, this, &MainWindow::onPlaybackPositionChanged);
    connect(m_player, &AudioPlayer::durationChanged, this, &MainWindow::onPlaybackDurationChanged);
    connect(m_player, &AudioPlayer::playbackStateChanged, this, &MainWindow::onPlaybackStateChanged);

    // Connect Whisper signals (fenced by takeId + audioRevision — Phase 4!)
    connect(m_whisper, &WhisperEngine::transcriptionStarted, this, &MainWindow::onWhisperStarted);
    connect(m_whisper, &WhisperEngine::progress, this, &MainWindow::onWhisperProgress);
    connect(m_whisper, &WhisperEngine::segmentDiscovered, this, &MainWindow::onWhisperSegmentDiscovered);
    connect(m_whisper, &WhisperEngine::transcriptionCompletedForTake, this,
            [this](const QString &takeId, int audioRev, const QList<AudioSegment> &segments) {
        auto *cur = m_currentSession.currentTake();
        if (!takeId.isEmpty() && (!cur || cur->id != takeId || cur->audioRevision != audioRev)) {
            m_transcribeBtn->setEnabled(true);
            m_transcribeProgress->hide();
            statusBar()->showMessage(tr("Ignored stale Whisper result for another take or audio revision."), 4000);
            return;
        }
        onWhisperCompleted(segments);
    });
    connect(m_whisper, &WhisperEngine::transcriptionFailedForTake, this,
            [this](const QString &takeId, int audioRev, const QString &err) {
        auto *cur = m_currentSession.currentTake();
        if (!takeId.isEmpty() && (!cur || cur->id != takeId || cur->audioRevision != audioRev)) {
            m_transcribeBtn->setEnabled(true);
            m_transcribeProgress->hide();
            return;
        }
        onWhisperFailed(err);
    });

    // Connect TTS engine signals
    connect(m_tts, &PocketTTSEngine::generationStarted, this, &MainWindow::onTtsStarted);
    connect(m_tts, &PocketTTSEngine::generationCompleted, this, &MainWindow::onTtsCompleted);
    connect(m_tts, &PocketTTSEngine::generationFailed, this, &MainWindow::onTtsFailed);

    // Connect ModelManager signals
    connect(m_modelManager, &ModelManager::modelsListChanged, this, &MainWindow::refreshModelList);

    setWorkspaceLayout(WorkspaceLayout::StackedSplit);
}

void MainWindow::setupSidebar(QWidget *container) {
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(8);

    auto *headerRow = new QHBoxLayout();
    auto *titleLabel = new QLabel(tr("Sessions"), container);
    titleLabel->setStyleSheet("font-weight: 700; font-size: 13px; color: #818cf8; letter-spacing: 0.5px;");
    headerRow->addWidget(titleLabel);
    headerRow->addStretch();

    // Open Folder Button
    m_openFolderBtn = new QPushButton(container);
    m_openFolderBtn->setIcon(QIcon(":/icons/folder-open.svg"));
    m_openFolderBtn->setToolTip(tr("Open Session Folder in File Manager"));
    m_openFolderBtn->setFixedSize(28, 28);
    connect(m_openFolderBtn, &QPushButton::clicked, this, &MainWindow::onOpenFolder);
    headerRow->addWidget(m_openFolderBtn);

    // Dock Side Button (Toggle Left / Right placement)
    m_dockSideBtn = new QPushButton(container);
    m_dockSideBtn->setIcon(QIcon(":/icons/dock.svg"));
    m_dockSideBtn->setToolTip(tr("Dock Sessions Panel to Right / Left"));
    m_dockSideBtn->setFixedSize(28, 28);
    connect(m_dockSideBtn, &QPushButton::clicked, this, &MainWindow::onToggleSidebarDockSide);
    headerRow->addWidget(m_dockSideBtn);

    layout->addLayout(headerRow);

    // Action buttons row: New, Save, Delete
    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(4);

    auto *newBtn = new QPushButton(tr("New"), container);
    newBtn->setIcon(QIcon(":/icons/plus.svg"));
    newBtn->setStyleSheet("background-color: #059669; color: white; font-weight: 600;");
    connect(newBtn, &QPushButton::clicked, this, &MainWindow::onNewSession);
    btnRow->addWidget(newBtn);

    auto *saveBtn = new QPushButton(tr("Save"), container);
    saveBtn->setIcon(QIcon(":/icons/save.svg"));
    saveBtn->setStyleSheet("background-color: #4338ca; color: white; font-weight: 600;");
    connect(saveBtn, &QPushButton::clicked, this, &MainWindow::onSaveSession);
    btnRow->addWidget(saveBtn);

    auto *delBtn = new QPushButton(container);
    delBtn->setIcon(QIcon(":/icons/trash-2.svg"));
    delBtn->setToolTip(tr("Delete Session"));
    delBtn->setStyleSheet("background-color: #991b1b; color: white;");
    delBtn->setFixedSize(28, 28);
    connect(delBtn, &QPushButton::clicked, this, &MainWindow::onDeleteSession);
    btnRow->addWidget(delBtn);

    layout->addLayout(btnRow);

    // Sessions List with custom item delegate (full word-wrapping, dynamic height, zero clipping)
    m_sessionListWidget = new QListWidget(container);
    m_sessionListWidget->setItemDelegate(new SessionItemDelegate(m_sessionListWidget));
    m_sessionListWidget->setResizeMode(QListView::Adjust);
    m_sessionListWidget->setWordWrap(true);
    m_sessionListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_sessionListWidget->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    m_sessionListWidget->installEventFilter(this);
    m_sessionListWidget->setStyleSheet(
        "QListWidget { background-color: #14161c; border: 1px solid #272a34; border-radius: 6px; outline: none; padding: 2px; }"
        "QListWidget::item { border: none; margin: 0; }"
    );
    connect(m_sessionListWidget, &QListWidget::currentRowChanged, this, &MainWindow::onSessionSelected);
    layout->addWidget(m_sessionListWidget, 1);

    auto *titleLbl = new QLabel(tr("Session Title:"), container);
    titleLbl->setStyleSheet("color: #94a3b8; font-size: 11px; font-weight: 600; margin-top: 4px;");
    layout->addWidget(titleLbl);

    m_sessionTitleEdit = new QLineEdit(container);
    m_sessionTitleEdit->setPlaceholderText(tr("Type session title..."));
    connect(m_sessionTitleEdit, &QLineEdit::textEdited, this, [this](const QString &t) {
        m_currentSession.title = t;
        m_titleDirty = true;
        if (m_topSessionTitleEdit && m_topSessionTitleEdit->text() != t) {
            m_topSessionTitleEdit->setText(t);
        }
        int row = m_sessionListWidget->currentRow();
        if (row >= 0 && row < m_sessionListWidget->count()) {
            auto *item = m_sessionListWidget->item(row);
            item->setData(Qt::DisplayRole, t.trimmed().isEmpty() ? tr("Untitled Session") : t);
            item->setToolTip(QString("%1\nCreated: %2\nDuration: %3")
                .arg(t)
                .arg(m_currentSession.createdAt.toString("yyyy-MM-dd hh:mm:ss"))
                .arg(formatTime(m_currentSession.durationMs)));
            m_sessionListWidget->doItemsLayout();
        }
    });
    layout->addWidget(m_sessionTitleEdit);
}

void MainWindow::setupTopBar(QWidget *container) {
    setupRecordToolbar(container);
}

void MainWindow::setupSessionHeader(QWidget *container) {
    auto *lay = new QHBoxLayout(container);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(6);

    m_sidebarToggleBtn = new QPushButton(container);
    m_sidebarToggleBtn->setIcon(QIcon(":/icons/sidebar.svg"));
    m_sidebarToggleBtn->setToolTip(tr("Toggle Sessions Sidebar [Ctrl+B]"));
    m_sidebarToggleBtn->setFixedSize(26, 26);
    connect(m_sidebarToggleBtn, &QPushButton::clicked, this, &MainWindow::onSidebarToggle);
    lay->addWidget(m_sidebarToggleBtn);

    m_topSessionTitleEdit = new QLineEdit(container);
    m_topSessionTitleEdit->setPlaceholderText(tr("Untitled Session"));
    m_topSessionTitleEdit->setStyleSheet(
        "QLineEdit { background: #161822; border: 1px solid #2b3044; border-radius: 5px; padding: 3px 8px; "
        "font-size: 13px; font-weight: 700; color: #f8fafc; min-width: 110px; } "
        "QLineEdit:focus { border-color: #6366f1; }"
    );
    connect(m_topSessionTitleEdit, &QLineEdit::textEdited, this, [this](const QString &t) {
        m_currentSession.title = t;
        m_titleDirty = true;
        if (m_sessionTitleEdit && m_sessionTitleEdit->text() != t) {
            m_sessionTitleEdit->setText(t);
        }
        int row = m_sessionListWidget->currentRow();
        if (row >= 0 && row < m_sessionListWidget->count()) {
            auto *item = m_sessionListWidget->item(row);
            item->setData(Qt::DisplayRole, t.trimmed().isEmpty() ? tr("Untitled Session") : t);
            m_sessionListWidget->doItemsLayout();
        }
    });
    lay->addWidget(m_topSessionTitleEdit, 1);

    // Compact Take switcher (shows stable ID-mapped takes!)
    m_takeCombo = new QComboBox(container);
    m_takeCombo->setMinimumWidth(90);
    m_takeCombo->setMaximumWidth(175);
    m_takeCombo->setToolTip(tr("Select Take"));
    connect(m_takeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onTakeSelected);
    lay->addWidget(m_takeCombo);

    // Shared [Record | Conversation] workspace switcher — NEVER clipped at 900x600 or 1320x880 (R7)!
    auto *modePill = new QWidget(container);
    modePill->setObjectName("modePill");
    modePill->setStyleSheet("QWidget#modePill { background: #181b26; border: 1px solid #2b3248; border-radius: 6px; }");
    auto *mpLay = new QHBoxLayout(modePill);
    mpLay->setContentsMargins(2, 2, 2, 2);
    mpLay->setSpacing(2);

    m_recordModeBtn = new QPushButton(tr("Record"), modePill);
    m_recordModeBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    m_recordModeBtn->setMinimumWidth(m_recordModeBtn->fontMetrics().horizontalAdvance(tr("Record")) + 20);
    connect(m_recordModeBtn, &QPushButton::clicked, this, &MainWindow::onSwitchToRecordMode);
    mpLay->addWidget(m_recordModeBtn);

    m_conversationModeBtn = new QPushButton(tr("Conversation"), modePill);
    m_conversationModeBtn->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
    m_conversationModeBtn->setMinimumWidth(m_conversationModeBtn->fontMetrics().horizontalAdvance(tr("Conversation")) + 22);
    connect(m_conversationModeBtn, &QPushButton::clicked, this, &MainWindow::onOpenConversationMode);
    mpLay->addWidget(m_conversationModeBtn);

    lay->addWidget(modePill);

    m_configBtn = new QPushButton(tr("Settings"), container);
    m_configBtn->setIcon(QIcon(":/icons/settings.svg"));
    m_configBtn->setStyleSheet("padding: 3px 9px; font-size: 11px; min-height: 24px;");
    m_configBtn->setMinimumWidth(m_configBtn->fontMetrics().horizontalAdvance(tr("Settings")) + 34);
    connect(m_configBtn, &QPushButton::clicked, this, &MainWindow::onOpenConfigDialog);
    lay->addWidget(m_configBtn);

    auto *helpBtn = new QPushButton(tr("Tools"), container);
    helpBtn->setStyleSheet("padding: 3px 8px; font-size: 11px; min-height: 24px;");
    auto *helpMenu = new QMenu(helpBtn);
    helpMenu->addAction(tr("Whisper Models Manager…"), this, &MainWindow::onOpenModelManager);
    helpMenu->addAction(tr("Pocket TTS Studio"), this, &MainWindow::onOpenTtsStudio);
    helpMenu->addAction(tr("Import Archive…"), this, &MainWindow::onImportConversationArchive);
    helpMenu->addSeparator();
    helpMenu->addAction(tr("Try 60s Offline Demo (sample session)"), this, &MainWindow::onLoadOfflineDemo);
    helpBtn->setMenu(helpMenu);
    lay->addWidget(helpBtn);

    // Hidden legacy badges retained safely as labels updated by existing slots
    m_sessionDateBadge = new QLabel(container);
    m_sessionDateBadge->hide();
    m_sessionTakeBadge = new QLabel(container);
    m_sessionTakeBadge->hide();
}

void MainWindow::updateModeToggleStyles() {
    const bool inConv = (m_currentLayout == WorkspaceLayout::Conversation);
    if (m_recordModeBtn) {
        m_recordModeBtn->setStyleSheet(!inConv
            ? "background-color: #4f46e5; color: white; font-weight: 700; padding: 3px 10px; font-size: 11px; border-radius: 4px; border: none;"
            : "background-color: transparent; color: #94a3b8; font-weight: 600; padding: 3px 10px; font-size: 11px; border-radius: 4px; border: none;");
    }
    if (m_conversationModeBtn) {
        m_conversationModeBtn->setStyleSheet(inConv
            ? "background-color: #34d399; color: #052e16; font-weight: 800; padding: 3px 10px; font-size: 11px; border-radius: 4px; border: none;"
            : "background-color: transparent; color: #94a3b8; font-weight: 600; padding: 3px 10px; font-size: 11px; border-radius: 4px; border: none;");
    }
}

void MainWindow::setupRecordToolbar(QWidget *container) {
    auto *mainLayout = new QVBoxLayout(container);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(4);

    // Compact Record-only console (NEVER visible in Conversation workspace — Phase 5!)
    m_flowContainer = new QWidget(container);
    m_flowContainer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    m_flowContainer->installEventFilter(this);
    auto *flowLayout = new FlowLayout(m_flowContainer, 0, 6, 4);

    auto *recordCard = new QWidget(m_flowContainer);
    recordCard->setObjectName("recordCard");
    recordCard->setStyleSheet("QWidget#recordCard { background: #161924; border: 1px solid #293046; border-radius: 7px; }");
    auto *recLay = new QHBoxLayout(recordCard);
    recLay->setContentsMargins(6, 3, 6, 3);
    recLay->setSpacing(5);

    m_inputDeviceCombo = new QComboBox(recordCard);
    m_inputDeviceCombo->setMinimumWidth(90);
    m_inputDeviceCombo->setMaximumWidth(150);
    connect(m_inputDeviceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onAudioInputDeviceChanged);
    recLay->addWidget(m_inputDeviceCombo);

    auto *refreshDevBtn = new QPushButton(recordCard);
    refreshDevBtn->setIcon(QIcon(":/icons/refresh-cw.svg"));
    refreshDevBtn->setToolTip(tr("Refresh Audio Devices"));
    refreshDevBtn->setFixedSize(24, 24);
    connect(refreshDevBtn, &QPushButton::clicked, this, &MainWindow::refreshAudioDevices);
    recLay->addWidget(refreshDevBtn);

    m_levelMeter = new AudioLevelMeter(recordCard);
    m_levelMeter->setFixedWidth(40);
    m_levelMeter->setFixedHeight(16);
    recLay->addWidget(m_levelMeter);

    // Phase 4: Single Transcription menu in Record!
    auto *trLbl = new QLabel(tr("Transcription:"), recordCard);
    trLbl->setStyleSheet("font-size: 11px; color: #94a3b8;");
    recLay->addWidget(trLbl);

    m_recordTransModeCombo = new QComboBox(recordCard);
    m_recordTransModeCombo->addItem(tr("Whisper · local after recording"), static_cast<int>(OratoV2::RecordTranscriptionMode::WhisperLocal));
    m_recordTransModeCombo->addItem(tr("Soniox · live cloud"), static_cast<int>(OratoV2::RecordTranscriptionMode::SonioxLive));
    m_recordTransModeCombo->addItem(tr("OpenRouter · cloud after recording"), static_cast<int>(OratoV2::RecordTranscriptionMode::OpenRouterStt));
    m_recordTransModeCombo->addItem(tr("Off"), static_cast<int>(OratoV2::RecordTranscriptionMode::Off));
    int recIdx = m_recordTransModeCombo->findData(static_cast<int>(m_prefs.recordTranscriptionMode));
    if (recIdx >= 0) m_recordTransModeCombo->setCurrentIndex(recIdx);
    connect(m_recordTransModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        m_prefs.recordTranscriptionMode = static_cast<OratoV2::RecordTranscriptionMode>(m_recordTransModeCombo->currentData().toInt());
        OratoV2::AppSettingsStore::save(m_prefs, m_prefsOverridePath);
        updateRecordTranscriptionUi();
    });
    recLay->addWidget(m_recordTransModeCombo);

    m_recordBtn = new QPushButton(tr("Record"), recordCard);
    m_recordBtn->setIcon(QIcon(":/icons/record.svg"));
    m_recordBtn->setStyleSheet("QPushButton { background: #dc2626; color: white; font-weight: 700; font-size: 11px; padding: 3px 11px; min-height: 24px; border-radius: 4px; } QPushButton:hover { background: #ef4444; }");
    connect(m_recordBtn, &QPushButton::clicked, this, &MainWindow::onRecordToggle);
    recLay->addWidget(m_recordBtn);

    m_recordAppendBtn = new QPushButton(tr("Append"), recordCard);
    m_recordAppendBtn->setIcon(QIcon(":/icons/mic-plus.svg"));
    m_recordAppendBtn->setStyleSheet("QPushButton { background: #991b1b; color: white; font-weight: 600; font-size: 11px; padding: 3px 8px; min-height: 24px; border-radius: 4px; }");
    connect(m_recordAppendBtn, &QPushButton::clicked, this, &MainWindow::onRecordAppendToggle);
    recLay->addWidget(m_recordAppendBtn);

    m_pauseBtn = new QPushButton(recordCard);
    m_pauseBtn->setIcon(QIcon(":/icons/pause.svg"));
    m_pauseBtn->setToolTip(tr("Pause / Resume recording"));
    m_pauseBtn->setEnabled(false);
    m_pauseBtn->setFixedSize(24, 24);
    connect(m_pauseBtn, &QPushButton::clicked, this, &MainWindow::onPauseToggle);
    recLay->addWidget(m_pauseBtn);

    m_recordStopCloudBtn = new QPushButton(tr("Stop cloud"), recordCard);
    m_recordStopCloudBtn->setStyleSheet("background: #b45309; color: white; font-weight: 700; font-size: 11px; padding: 3px 8px; border-radius: 4px;");
    m_recordStopCloudBtn->setToolTip(tr("Stop Soniox live upload immediately while keeping local recording running."));
    m_recordStopCloudBtn->hide();
    connect(m_recordStopCloudBtn, &QPushButton::clicked, this, [this]() { stopRecordSonioxNow(QStringLiteral("user_stop_cloud")); });
    recLay->addWidget(m_recordStopCloudBtn);

    m_recordingTimeLabel = new QLabel("00:00.0", recordCard);
    m_recordingTimeLabel->setStyleSheet("background: #1c1114; border: 1px solid #7f1d1d; border-radius: 4px; padding: 2px 6px; font-family: monospace; font-size: 11px; font-weight: bold; color: #f87171;");
    recLay->addWidget(m_recordingTimeLabel);

    m_newTakeBtn = new QPushButton(tr("+ Take"), recordCard);
    m_newTakeBtn->setIcon(QIcon(":/icons/plus.svg"));
    m_newTakeBtn->setStyleSheet("padding: 3px 7px; font-size: 11px; min-height: 22px;");
    connect(m_newTakeBtn, &QPushButton::clicked, this, &MainWindow::onNewTakeClicked);
    recLay->addWidget(m_newTakeBtn);

    m_deleteTakeBtn = new QPushButton(recordCard);
    m_deleteTakeBtn->setIcon(QIcon(":/icons/trash-2.svg"));
    m_deleteTakeBtn->setToolTip(tr("Delete current take"));
    m_deleteTakeBtn->setFixedSize(24, 24);
    connect(m_deleteTakeBtn, &QPushButton::clicked, this, &MainWindow::onDeleteTakeClicked);
    recLay->addWidget(m_deleteTakeBtn);

    // Secondary recording options tucked neatly into a labeled menu!
    auto *moreRecBtn = new QPushButton(tr("More…"), recordCard);
    moreRecBtn->setStyleSheet("padding: 3px 7px; font-size: 11px;");
    auto *moreRecMenu = new QMenu(moreRecBtn);
    moreRecMenu->addAction(tr("Replace current take (Retake)…"), this, &MainWindow::onRetake);
    moreRecMenu->addAction(tr("Manage Whisper models…"), this, &MainWindow::onOpenModelManager);
    moreRecBtn->setMenu(moreRecMenu);
    recLay->addWidget(moreRecBtn);

    m_retakeBtn = new QPushButton(recordCard);
    m_retakeBtn->hide();
    m_micGainSlider = new QSlider(Qt::Horizontal, recordCard);
    m_micGainSlider->setRange(10, 40);
    m_micGainSlider->setValue(static_cast<int>(m_recorder->inputGain() * 10.0f));
    m_micGainSlider->hide();
    m_gainValueLabel = new QLabel(QString("%1x").arg(m_recorder->inputGain(), 0, 'f', 1), recordCard);
    m_gainValueLabel->hide();

    flowLayout->addWidget(recordCard);

    // Whisper + Layout compact card
    auto *transCard = new QWidget(m_flowContainer);
    transCard->setObjectName("transCard");
    transCard->setStyleSheet("QWidget#transCard { background: #171a2a; border: 1px solid #3730a3; border-radius: 7px; }");
    auto *transLay = new QHBoxLayout(transCard);
    transLay->setContentsMargins(6, 3, 6, 3);
    transLay->setSpacing(5);

    m_modelCombo = new QComboBox(transCard);
    m_modelCombo->setMinimumWidth(100);
    m_modelCombo->setMaximumWidth(155);
    connect(m_modelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onModelSelectionChanged);
    transLay->addWidget(m_modelCombo);

    m_openRouterSttModelCombo = new QComboBox(transCard);
    m_openRouterSttModelCombo->setEditable(true);
    m_openRouterSttModelCombo->setMinimumWidth(150);
    m_openRouterSttModelCombo->setMaximumWidth(230);
    m_openRouterSttModelCombo->setToolTip(tr("OpenRouter Speech-to-Text model slug (e.g. openai/whisper-large-v3-turbo or qwen/qwen3-asr-1.7b)"));
    for (const auto &slug : OratoV2::OpenRouterSttClient::presetModels()) {
        m_openRouterSttModelCombo->addItem(slug, slug);
    }
    if (!m_prefs.openRouterSttModel.trimmed().isEmpty() &&
        m_openRouterSttModelCombo->findText(m_prefs.openRouterSttModel.trimmed()) < 0) {
        m_openRouterSttModelCombo->addItem(m_prefs.openRouterSttModel.trimmed(), m_prefs.openRouterSttModel.trimmed());
    }
    m_openRouterSttModelCombo->setCurrentText(m_prefs.openRouterSttModel);
    connect(m_openRouterSttModelCombo, &QComboBox::currentTextChanged, this, [this](const QString &txt) {
        const QString clean = txt.trimmed();
        if (!clean.isEmpty() && clean != m_prefs.openRouterSttModel) {
            m_prefs.openRouterSttModel = clean;
            OratoV2::AppSettingsStore::save(m_prefs, m_prefsOverridePath);
        }
    });
    transLay->addWidget(m_openRouterSttModelCombo);

    m_addModelBtn = new QPushButton(transCard);
    m_addModelBtn->setIcon(QIcon(":/icons/folder-plus.svg"));
    m_addModelBtn->setToolTip(tr("Import Local Whisper Model (.bin / .gguf)"));
    m_addModelBtn->setFixedSize(24, 24);
    connect(m_addModelBtn, &QPushButton::clicked, this, &MainWindow::onAddCustomModelClicked);
    transLay->addWidget(m_addModelBtn);

    m_languageCombo = new QComboBox(transCard);
    m_languageCombo->addItem("German (de)", "de");
    m_languageCombo->addItem("English (en)", "en");
    m_languageCombo->addItem("Auto Detect", "auto");
    m_languageCombo->addItem("French (fr)", "fr");
    m_languageCombo->addItem("Spanish (es)", "es");
    m_languageCombo->addItem("Italian (it)", "it");
    m_languageCombo->addItem("Portuguese (pt)", "pt");
    m_languageCombo->addItem("Vietnamese (vi)", "vi");
    int langIdx = m_languageCombo->findData(m_prefs.defaultLanguage);
    if (langIdx >= 0) m_languageCombo->setCurrentIndex(langIdx);
    m_languageCombo->setMinimumWidth(82);
    m_languageCombo->setMaximumWidth(120);
    connect(m_languageCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
        QString lang = m_languageCombo->itemData(idx).toString();
        m_currentSession.language = lang;
        m_whisper->setLanguage(lang);
        m_prefs.defaultLanguage = lang;
    });
    transLay->addWidget(m_languageCombo);

    m_transcribeBtn = new QPushButton(tr("Transcribe"), transCard);
    m_transcribeBtn->setIcon(QIcon(":/icons/zap.svg"));
    m_transcribeBtn->setStyleSheet("QPushButton { background: #4f46e5; color: white; font-weight: 700; font-size: 11px; padding: 3px 10px; min-height: 24px; border-radius: 4px; }");
    connect(m_transcribeBtn, &QPushButton::clicked, this, &MainWindow::onTranscribeClicked);
    transLay->addWidget(m_transcribeBtn);

    m_layoutSplitVBtn = new QPushButton(transCard);
    m_layoutSplitVBtn->setIcon(QIcon(":/icons/layout-split-v.svg"));
    m_layoutSplitVBtn->setToolTip(tr("Stacked View"));
    m_layoutSplitVBtn->setFixedSize(24, 24);
    connect(m_layoutSplitVBtn, &QPushButton::clicked, this, [this]() { setWorkspaceLayout(WorkspaceLayout::StackedSplit); });
    transLay->addWidget(m_layoutSplitVBtn);

    m_layoutSplitHBtn = new QPushButton(transCard);
    m_layoutSplitHBtn->setIcon(QIcon(":/icons/layout-split-h.svg"));
    m_layoutSplitHBtn->setToolTip(tr("Side-by-Side View"));
    m_layoutSplitHBtn->setFixedSize(24, 24);
    connect(m_layoutSplitHBtn, &QPushButton::clicked, this, [this]() { setWorkspaceLayout(WorkspaceLayout::SideSplit); });
    transLay->addWidget(m_layoutSplitHBtn);

    m_layoutTabsBtn = new QPushButton(transCard);
    m_layoutTabsBtn->setIcon(QIcon(":/icons/layout-tabs.svg"));
    m_layoutTabsBtn->setToolTip(tr("Tabs View"));
    m_layoutTabsBtn->setFixedSize(24, 24);
    connect(m_layoutTabsBtn, &QPushButton::clicked, this, [this]() { setWorkspaceLayout(WorkspaceLayout::Tabbed); });
    transLay->addWidget(m_layoutTabsBtn);

    updateRecordTranscriptionUi();

    flowLayout->addWidget(transCard);
    mainLayout->addWidget(m_flowContainer);

    m_recordCloudStatusLabel = new QLabel(container);
    m_recordCloudStatusLabel->setStyleSheet("color: #5eead4; font-size: 11px; padding: 1px 4px;");
    m_recordCloudStatusLabel->hide();
    mainLayout->addWidget(m_recordCloudStatusLabel);

    m_transcribeProgress = new QProgressBar(container);
    m_transcribeProgress->setRange(0, 100);
    m_transcribeProgress->setValue(0);
    m_transcribeProgress->setFixedHeight(3);
    m_transcribeProgress->setTextVisible(false);
    m_transcribeProgress->hide();
    mainLayout->addWidget(m_transcribeProgress);

    // Unused pointers preserved cleanly
    m_manageModelsBtn = nullptr;
    m_ttsStudioBtn = nullptr;
}

void MainWindow::setupWaveformArea(QWidget *container) {
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(3);

    // =========================================================================
    // Waveform Top Toolbar: Audio Playback Transport & Multi-Mode Speech Inspector
    // =========================================================================
    m_waveformToolbar = new QWidget(container);
    m_waveformToolbar->setStyleSheet(
        "QWidget#waveformToolbar { background: #151822; border: 1px solid #282e42; border-radius: 7px; }"
    );
    m_waveformToolbar->setObjectName("waveformToolbar");
    m_waveformToolbar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    m_waveformToolbar->installEventFilter(this);
    auto *toolbarFlow = new FlowLayout(m_waveformToolbar, 4, 6, 4);

    // -------------------------------------------------------------------------
    // Capsule 1: Playback Transport & Clock
    // -------------------------------------------------------------------------
    auto *transCard = new QWidget(m_waveformToolbar);
    transCard->setStyleSheet("QWidget#transCard { background: #181b26; border: 1px solid #293043; border-radius: 6px; }");
    transCard->setObjectName("transCard");
    auto *transLay = new QHBoxLayout(transCard);
    transLay->setContentsMargins(4, 2, 4, 2);
    transLay->setSpacing(4);

    m_playBtn = new QPushButton(tr("Play"), transCard);
    m_playBtn->setIcon(QIcon(":/icons/play.svg"));
    m_playBtn->setStyleSheet(
        "QPushButton { background-color: #059669; color: white; font-weight: 700; min-width: 58px; padding: 4px 8px; font-size: 11px; border-radius: 4px; } "
        "QPushButton:hover { background-color: #10b981; }"
    );
    connect(m_playBtn, &QPushButton::clicked, this, &MainWindow::onPlayToggle);
    transLay->addWidget(m_playBtn);

    m_stopBtn = new QPushButton(transCard);
    m_stopBtn->setIcon(QIcon(":/icons/stop.svg"));
    m_stopBtn->setToolTip(tr("Stop playback"));
    m_stopBtn->setFixedSize(24, 24);
    connect(m_stopBtn, &QPushButton::clicked, this, &MainWindow::onStop);
    transLay->addWidget(m_stopBtn);

    m_skipBackBtn = new QPushButton(tr("-5s"), transCard);
    m_skipBackBtn->setIcon(QIcon(":/icons/skip-back.svg"));
    m_skipBackBtn->setToolTip(tr("Skip backward 5s"));
    m_skipBackBtn->setStyleSheet("padding: 2px 5px; font-size: 11px; min-height: 22px;");
    connect(m_skipBackBtn, &QPushButton::clicked, this, [this]() { m_player->skipBackward(5000); });
    transLay->addWidget(m_skipBackBtn);

    m_skipForwardBtn = new QPushButton(tr("+5s"), transCard);
    m_skipForwardBtn->setIcon(QIcon(":/icons/skip-forward.svg"));
    m_skipForwardBtn->setToolTip(tr("Skip forward 5s"));
    m_skipForwardBtn->setStyleSheet("padding: 2px 5px; font-size: 11px; min-height: 22px;");
    connect(m_skipForwardBtn, &QPushButton::clicked, this, [this]() { m_player->skipForward(5000); });
    transLay->addWidget(m_skipForwardBtn);

    m_playbackTimeLabel = new QLabel("00:00.0 / 00:00.0", transCard);
    m_playbackTimeLabel->setStyleSheet("font-family: monospace; font-size: 11px; color: #a5b4fc; font-weight: 600; background: #1c1f2e; border: 1px solid #2d3450; border-radius: 4px; padding: 2px 6px;");
    transLay->addWidget(m_playbackTimeLabel);

    toolbarFlow->addWidget(transCard);

    // -------------------------------------------------------------------------
    // Capsule 2: Waveform Visual & Click Interaction Modes
    // -------------------------------------------------------------------------
    auto *modeCard = new QWidget(m_waveformToolbar);
    modeCard->setStyleSheet("QWidget#modeCard { background: #181b26; border: 1px solid #293043; border-radius: 6px; }");
    modeCard->setObjectName("modeCard");
    auto *modeLay = new QHBoxLayout(modeCard);
    modeLay->setContentsMargins(6, 2, 6, 2);
    modeLay->setSpacing(5);

    auto *modeLbl = new QLabel(tr("Mode:"), modeCard);
    modeLbl->setStyleSheet("font-size: 11px; color: #94a3b8; font-weight: 600;");
    modeLay->addWidget(modeLbl);

    auto *modeCombo = new QComboBox(modeCard);
    modeCombo->addItem(tr("🌊 Waveform"), static_cast<int>(WaveformWidget::WaveformMode::Waveform));
    modeCombo->addItem(tr("🎵 Pitch / Intonation (F0)"), static_cast<int>(WaveformWidget::WaveformMode::PitchContour));
    modeCombo->addItem(tr("⚡ Speech Energy (dB)"), static_cast<int>(WaveformWidget::WaveformMode::EnergyEnvelope));
    modeCombo->addItem(tr("✨ Master Speech (Combined)"), static_cast<int>(WaveformWidget::WaveformMode::CombinedStudio));
    modeCombo->setCurrentIndex(3);
    modeCombo->setMinimumWidth(150);
    modeCombo->setToolTip(tr("Select visual analysis mode (Waveform, Pitch Intonation, Energy, or Master Speech)"));
    connect(modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, modeCombo](int idx) {
        auto mode = static_cast<WaveformWidget::WaveformMode>(modeCombo->itemData(idx).toInt());
        m_waveformWidget->setMode(mode);
    });
    modeLay->addWidget(modeCombo);

    auto *sepMode = new QFrame(modeCard);
    sepMode->setFrameShape(QFrame::VLine);
    sepMode->setStyleSheet("color: #2b3348;");
    modeLay->addWidget(sepMode);

    auto *clickLbl = new QLabel(tr("Click:"), modeCard);
    clickLbl->setStyleSheet("font-size: 11px; color: #94a3b8; font-weight: 600;");
    modeLay->addWidget(clickLbl);

    m_waveformClickModeCombo = new QComboBox(modeCard);
    m_waveformClickModeCombo->addItem(tr("▶ Play on Click"), static_cast<int>(WaveformWidget::ClickMode::PlayFromClick));
    m_waveformClickModeCombo->setItemData(0, 0, Qt::UserRole + 1);

    m_waveformClickModeCombo->addItem(tr("⚡ Preview (1.5s)"), static_cast<int>(WaveformWidget::ClickMode::PreviewSnippet));
    m_waveformClickModeCombo->setItemData(1, 1500, Qt::UserRole + 1);

    m_waveformClickModeCombo->addItem(tr("⚡ Preview (2.5s)"), static_cast<int>(WaveformWidget::ClickMode::PreviewSnippet));
    m_waveformClickModeCombo->setItemData(2, 2500, Qt::UserRole + 1);

    m_waveformClickModeCombo->addItem(tr("⚡ Preview (5.0s)"), static_cast<int>(WaveformWidget::ClickMode::PreviewSnippet));
    m_waveformClickModeCombo->setItemData(3, 5000, Qt::UserRole + 1);

    m_waveformClickModeCombo->addItem(tr("📍 Seek Only"), static_cast<int>(WaveformWidget::ClickMode::SeekOnly));
    m_waveformClickModeCombo->setItemData(4, 0, Qt::UserRole + 1);

    m_waveformClickModeCombo->setCurrentIndex(0); // Default to Play on Click
    m_waveformClickModeCombo->setMinimumWidth(125);
    m_waveformClickModeCombo->setToolTip(tr("Action on clicking waveform: Play continuously, Preview snippet (1.5s/2.5s/5s), or Seek playhead only"));
    connect(m_waveformClickModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        int modeVal = m_waveformClickModeCombo->itemData(idx).toInt();
        int durVal = m_waveformClickModeCombo->itemData(idx, Qt::UserRole + 1).toInt();
        m_waveformWidget->setClickMode(static_cast<WaveformWidget::ClickMode>(modeVal));
        if (durVal > 0) {
            m_waveformWidget->setPreviewDuration(durVal);
        }
    });
    modeLay->addWidget(m_waveformClickModeCombo);

    toolbarFlow->addWidget(modeCard);

    // -------------------------------------------------------------------------
    // Capsule 3: Range Selection & Replay
    // -------------------------------------------------------------------------
    auto *rangeCard = new QWidget(m_waveformToolbar);
    rangeCard->setStyleSheet("QWidget#rangeCard { background: #181b26; border: 1px solid #293043; border-radius: 6px; }");
    rangeCard->setObjectName("rangeCard");
    auto *rangeLay = new QHBoxLayout(rangeCard);
    rangeLay->setContentsMargins(6, 2, 6, 2);
    rangeLay->setSpacing(4);

    m_replayRangeBtn = new QPushButton(tr("▶ Range"), rangeCard);
    m_replayRangeBtn->setEnabled(false);
    m_replayRangeBtn->setStyleSheet(
        "QPushButton { background-color: #1e2129; color: #64748b; font-weight: 600; padding: 3px 8px; font-size: 11px; min-height: 22px; border-radius: 4px; } "
        "QPushButton:enabled { background-color: #d97706; color: white; } "
        "QPushButton:enabled:hover { background-color: #f59e0b; }"
    );
    m_replayRangeBtn->setToolTip(tr("Replay selected range [Click & drag across waveform to select, or click selected range]"));
    rangeLay->addWidget(m_replayRangeBtn);

    m_loopRangeBtn = new QPushButton(tr("Loop"), rangeCard);
    m_loopRangeBtn->setIcon(QIcon(":/icons/loop.svg"));
    m_loopRangeBtn->setToolTip(tr("Loop selected range continuously"));
    m_loopRangeBtn->setCheckable(true);
    m_loopRangeBtn->setEnabled(false);
    m_loopRangeBtn->setStyleSheet("padding: 3px 6px; font-size: 11px; min-height: 22px; border-radius: 4px;");
    rangeLay->addWidget(m_loopRangeBtn);

    m_clearRangeBtn = new QPushButton(rangeCard);
    m_clearRangeBtn->setIcon(QIcon(":/icons/trash-2.svg"));
    m_clearRangeBtn->setToolTip(tr("Clear selection range [Right-click waveform or Esc]"));
    m_clearRangeBtn->setEnabled(false);
    m_clearRangeBtn->setFixedSize(24, 24);
    rangeLay->addWidget(m_clearRangeBtn);

    toolbarFlow->addWidget(rangeCard);

    // -------------------------------------------------------------------------
    // Capsule 4: Sentence Replay & Loop
    // -------------------------------------------------------------------------
    auto *sentenceCard = new QWidget(m_waveformToolbar);
    sentenceCard->setStyleSheet("QWidget#sentenceCard { background: #181b26; border: 1px solid #293043; border-radius: 6px; }");
    sentenceCard->setObjectName("sentenceCard");
    auto *sentenceLay = new QHBoxLayout(sentenceCard);
    sentenceLay->setContentsMargins(6, 2, 6, 2);
    sentenceLay->setSpacing(4);

    m_replaySentenceBtn = new QPushButton(tr("Sentence [R]"), sentenceCard);
    m_replaySentenceBtn->setIcon(QIcon(":/icons/replay.svg"));
    m_replaySentenceBtn->setToolTip(tr("Replay currently selected sentence [R]"));
    m_replaySentenceBtn->setStyleSheet(
        "QPushButton { background-color: #4338ca; color: white; font-weight: 600; padding: 3px 8px; font-size: 11px; min-height: 22px; border-radius: 4px; } "
        "QPushButton:hover { background-color: #4f46e5; }"
    );
    connect(m_replaySentenceBtn, &QPushButton::clicked, this, &MainWindow::onReplayCurrentSentence);
    sentenceLay->addWidget(m_replaySentenceBtn);

    m_loopSentenceBtn = new QPushButton(tr("Loop"), sentenceCard);
    m_loopSentenceBtn->setIcon(QIcon(":/icons/loop.svg"));
    m_loopSentenceBtn->setToolTip(tr("Loop currently selected sentence continuously"));
    m_loopSentenceBtn->setCheckable(true);
    m_loopSentenceBtn->setStyleSheet("padding: 3px 6px; font-size: 11px; min-height: 22px; border-radius: 4px;");
    connect(m_loopSentenceBtn, &QPushButton::toggled, this, &MainWindow::onLoopSentenceToggle);
    sentenceLay->addWidget(m_loopSentenceBtn);

    toolbarFlow->addWidget(sentenceCard);

    // -------------------------------------------------------------------------
    // Capsule 5: Playback Speed, Volume & Zoom Controls
    // -------------------------------------------------------------------------
    auto *audioToolsCard = new QWidget(m_waveformToolbar);
    audioToolsCard->setStyleSheet("QWidget#audioToolsCard { background: #181b26; border: 1px solid #293043; border-radius: 6px; }");
    audioToolsCard->setObjectName("audioToolsCard");
    auto *toolsLay = new QHBoxLayout(audioToolsCard);
    toolsLay->setContentsMargins(6, 2, 6, 2);
    toolsLay->setSpacing(4);

    auto *speedLbl = new QLabel(tr("Speed:"), audioToolsCard);
    speedLbl->setStyleSheet("font-size: 11px; color: #94a3b8;");
    toolsLay->addWidget(speedLbl);

    m_speedCombo = new QComboBox(audioToolsCard);
    m_speedCombo->addItem("0.5x", 0.5);
    m_speedCombo->addItem("0.75x", 0.75);
    m_speedCombo->addItem("1.0x", 1.0);
    m_speedCombo->addItem("1.25x", 1.25);
    m_speedCombo->addItem("1.5x", 1.5);
    m_speedCombo->addItem("2.0x", 2.0);
    m_speedCombo->setCurrentIndex(2); // 1.0x
    m_speedCombo->setFixedWidth(64);
    connect(m_speedCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onSpeedChanged);
    toolsLay->addWidget(m_speedCombo);

    m_muteBtn = new QPushButton(audioToolsCard);
    m_muteBtn->setIcon(QIcon(":/icons/volume.svg"));
    m_muteBtn->setFixedSize(24, 24);
    connect(m_muteBtn, &QPushButton::clicked, this, &MainWindow::onMuteToggle);
    toolsLay->addWidget(m_muteBtn);

    m_volumeSlider = new QSlider(Qt::Horizontal, audioToolsCard);
    m_volumeSlider->setRange(0, 100);
    m_volumeSlider->setValue(100);
    m_volumeSlider->setFixedWidth(52);
    connect(m_volumeSlider, &QSlider::valueChanged, this, &MainWindow::onVolumeSliderChanged);
    toolsLay->addWidget(m_volumeSlider);

    auto *sepTools = new QFrame(audioToolsCard);
    sepTools->setFrameShape(QFrame::VLine);
    sepTools->setStyleSheet("color: #2b3348;");
    toolsLay->addWidget(sepTools);

    auto *zoomInBtn = new QPushButton(audioToolsCard);
    zoomInBtn->setIcon(QIcon(":/icons/zoom-in.svg"));
    zoomInBtn->setToolTip(tr("Zoom In [Ctrl + Mouse Wheel]"));
    zoomInBtn->setFixedSize(24, 24);
    connect(zoomInBtn, &QPushButton::clicked, this, [this]() { m_waveformWidget->zoomIn(); });
    toolsLay->addWidget(zoomInBtn);

    auto *zoomOutBtn = new QPushButton(audioToolsCard);
    zoomOutBtn->setIcon(QIcon(":/icons/zoom-out.svg"));
    zoomOutBtn->setToolTip(tr("Zoom Out"));
    zoomOutBtn->setFixedSize(24, 24);
    connect(zoomOutBtn, &QPushButton::clicked, this, [this]() { m_waveformWidget->zoomOut(); });
    toolsLay->addWidget(zoomOutBtn);

    auto *zoomFitBtn = new QPushButton(audioToolsCard);
    zoomFitBtn->setIcon(QIcon(":/icons/maximize-2.svg"));
    zoomFitBtn->setToolTip(tr("Fit Waveform to Window"));
    zoomFitBtn->setFixedSize(24, 24);
    connect(zoomFitBtn, &QPushButton::clicked, this, [this]() { m_waveformWidget->zoomFit(); });
    toolsLay->addWidget(zoomFitBtn);

    toolbarFlow->addWidget(audioToolsCard);

    layout->addWidget(m_waveformToolbar);

    // -------------------------------------------------------------------------
    // 6. Waveform Canvas & Signal Connections
    // -------------------------------------------------------------------------
    m_waveformWidget = new WaveformWidget(container);
    connect(m_waveformWidget, &WaveformWidget::seekRequested, this, &MainWindow::onTimelineSeekRequested);
    connect(m_waveformWidget, &WaveformWidget::playRequested, this, [this](qint64 ms) {
        m_player->stopSegmentPlayback();
        m_player->seek(ms);
        m_player->play();
    });
    connect(m_waveformWidget, &WaveformWidget::previewRequested, this, [this](qint64 ms, qint64 durMs) {
        qint64 endMs = std::min(m_player->duration(), ms + durMs);
        m_player->playSegment(ms, endMs, false);
    });
    connect(m_waveformWidget, &WaveformWidget::playRangeRequested, this, [this](qint64 startMs, qint64 endMs) {
        m_player->playSegment(startMs, endMs, m_loopRangeBtn->isChecked());
    });
    connect(m_waveformWidget, &WaveformWidget::rangeSelected, this, [this](qint64 startMs, qint64 endMs) {
        double sec = (endMs - startMs) / 1000.0;
        m_replayRangeBtn->setText(QString("▶ Range (%1s)").arg(sec, 0, 'f', 2));
        m_replayRangeBtn->setEnabled(true);
        m_loopRangeBtn->setEnabled(true);
        m_clearRangeBtn->setEnabled(true);
    });
    connect(m_waveformWidget, &WaveformWidget::selectionCleared, this, [this]() {
        m_replayRangeBtn->setText(tr("▶ Range"));
        m_replayRangeBtn->setEnabled(false);
        m_loopRangeBtn->setEnabled(false);
        m_clearRangeBtn->setEnabled(false);
        if (m_player->isLoopingSegment()) {
            m_player->stopSegmentPlayback();
        }
    });

    connect(m_replayRangeBtn, &QPushButton::clicked, this, [this]() {
        if (m_waveformWidget->hasSelection()) {
            m_player->playSegment(m_waveformWidget->selectionStart(),
                                  m_waveformWidget->selectionEnd(),
                                  m_loopRangeBtn->isChecked());
        }
    });
    connect(m_loopRangeBtn, &QPushButton::toggled, this, [this](bool checked) {
        m_loopRangeBtn->setStyleSheet(
            checked ? "background-color: #d97706; color: white; font-weight: 600; border-color: #f59e0b;"
                    : "background-color: #1e2129; color: #f8fafc;"
        );
        if (m_waveformWidget->hasSelection()) {
            m_player->setLoopSegment(checked);
            if (!m_player->isPlaying()) {
                m_player->playSegment(m_waveformWidget->selectionStart(),
                                      m_waveformWidget->selectionEnd(),
                                      checked);
            }
        }
    });
    connect(m_clearRangeBtn, &QPushButton::clicked, this, [this]() {
        m_waveformWidget->clearSelection();
    });

    connect(m_waveformWidget, &WaveformWidget::segmentClicked, this, &MainWindow::onTimelineSegmentClicked);
    connect(m_waveformWidget, &WaveformWidget::segmentDoubleClicked, this, &MainWindow::onTimelineSegmentDoubleClicked);
    layout->addWidget(m_waveformWidget);
}

void MainWindow::setupTtsStudioTab(QWidget *container) {
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);

    auto *descLabel = new QLabel(
        tr("<b>Kyutai Pocket TTS Studio:</b> High-speed CPU text-to-speech for language practice and native accent comparison."),
        container
    );
    descLabel->setStyleSheet("color: #818cf8; font-size: 13px;");
    layout->addWidget(descLabel);

    auto *inputGroup = new QGroupBox(tr("Speech Synthesis"), container);
    auto *groupLayout = new QVBoxLayout(inputGroup);

    m_ttsInputEdit = new QLineEdit(inputGroup);
    m_ttsInputEdit->setPlaceholderText(tr("Type text to synthesize with Pocket TTS..."));
    m_ttsInputEdit->setText("Guten Tag! Ich lerne heute Deutsch mit dem Orato Studio.");
    groupLayout->addWidget(m_ttsInputEdit);

    auto *optRow = new QHBoxLayout();
    optRow->addWidget(new QLabel(tr("Voice:"), inputGroup));
    m_ttsVoiceCombo = new QComboBox(inputGroup);
    for (const auto &v : m_tts->availableVoices()) {
        m_ttsVoiceCombo->addItem(v.displayName, v.id);
    }
    optRow->addWidget(m_ttsVoiceCombo);

    m_ttsGenerateBtn = new QPushButton(tr("Generate Speech"), inputGroup);
    m_ttsGenerateBtn->setIcon(QIcon(":/icons/volume.svg"));
    m_ttsGenerateBtn->setStyleSheet("background-color: #d97706; color: white; font-weight: 600;");
    connect(m_ttsGenerateBtn, &QPushButton::clicked, this, &MainWindow::onTtsStudioGenerate);
    optRow->addWidget(m_ttsGenerateBtn);

    m_ttsPlayResultBtn = new QPushButton(tr("Play Generated"), inputGroup);
    m_ttsPlayResultBtn->setIcon(QIcon(":/icons/play.svg"));
    m_ttsPlayResultBtn->setEnabled(false);
    connect(m_ttsPlayResultBtn, &QPushButton::clicked, this, [this]() {
        if (!m_lastTtsAudioPath.isEmpty()) {
            m_player->setSource(m_lastTtsAudioPath);
            m_player->play();
        }
    });
    optRow->addWidget(m_ttsPlayResultBtn);

    optRow->addStretch();
    groupLayout->addLayout(optRow);

    m_ttsStatusLabel = new QLabel(tr("Pocket TTS ready for CPU inference."), inputGroup);
    m_ttsStatusLabel->setStyleSheet("color: #94a3b8; font-size: 11px;");
    groupLayout->addWidget(m_ttsStatusLabel);

    layout->addWidget(inputGroup);
    layout->addStretch();
}

void MainWindow::setupModelManagerTab(QWidget *container) {
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(12);

    auto *topRow = new QHBoxLayout();
    auto *hdr = new QLabel(
        tr("<b>Whisper.cpp Models:</b> Download fine-tuned German or standard Whisper models, or import custom models."),
        container
    );
    hdr->setStyleSheet("color: #818cf8; font-size: 13px;");
    topRow->addWidget(hdr, 1);

    auto *importBtn = new QPushButton(tr("Import Model..."), container);
    importBtn->setIcon(QIcon(":/icons/folder-plus.svg"));
    connect(importBtn, &QPushButton::clicked, this, &MainWindow::onAddCustomModelClicked);
    topRow->addWidget(importBtn);

    auto *openDirBtn = new QPushButton(tr("Open Folder"), container);
    openDirBtn->setIcon(QIcon(":/icons/folder-open.svg"));
    connect(openDirBtn, &QPushButton::clicked, this, [this]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_modelManager->modelsDirectory()));
    });
    topRow->addWidget(openDirBtn);

    layout->addLayout(topRow);

    auto *table = new QTableWidget(container);
    table->setColumnCount(4);
    table->setHorizontalHeaderLabels({tr("Model Name"), tr("Language"), tr("Size"), tr("Action")});
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table->setStyleSheet("QTableWidget { background-color: #1a1c23; border: 1px solid #272a34; }");

    auto presets = m_modelManager->presetModels();
    table->setRowCount(presets.size());

    for (int r = 0; r < presets.size(); ++r) {
        const auto &p = presets[r];
        table->setItem(r, 0, new QTableWidgetItem(p.name));
        table->setItem(r, 1, new QTableWidgetItem(p.language.toUpper()));
        table->setItem(r, 2, new QTableWidgetItem(QString("%1 MB").arg(p.approxSizeMb)));

        bool installed = m_modelManager->isModelInstalled(p.id);
        auto *actionWidget = new QWidget(table);
        auto *actionLayout = new QHBoxLayout(actionWidget);
        actionLayout->setContentsMargins(2, 2, 2, 2);
        actionLayout->setSpacing(6);

        QString pid = p.id;
        if (installed) {
            auto *badge = new QLabel(tr("Installed ✓"), actionWidget);
            badge->setStyleSheet("color: #34d399; font-weight: 600; padding: 2px 6px;");
            actionLayout->addWidget(badge);

            auto *delBtn = new QPushButton(tr("Delete"), actionWidget);
            delBtn->setIcon(QIcon(":/icons/trash-2.svg"));
            delBtn->setStyleSheet("background-color: #991b1b; color: white; padding: 3px 8px; font-size: 11px;");
            connect(delBtn, &QPushButton::clicked, this, [this, pid]() {
                auto rep = QMessageBox::question(this, tr("Delete Model"),
                    tr("Are you sure you want to delete this model file?"),
                    QMessageBox::Yes | QMessageBox::No);
                if (rep == QMessageBox::Yes) {
                    m_modelManager->deletePresetModel(pid);
                    refreshModelList();
                }
            });
            actionLayout->addWidget(delBtn);
        } else {
            auto *actionBtn = new QPushButton(tr("Download"), actionWidget);
            actionBtn->setIcon(QIcon(":/icons/download.svg"));
            actionBtn->setStyleSheet("background-color: #4338ca; color: white; font-weight: 600; padding: 4px 10px;");
            connect(actionBtn, &QPushButton::clicked, this, [this, pid]() {
                onDownloadPresetRequested(pid);
            });
            actionLayout->addWidget(actionBtn);
        }
        table->setCellWidget(r, 3, actionWidget);
    }
    layout->addWidget(table, 1);

    m_modelDownloadStatusLabel = new QLabel(container);
    m_modelDownloadStatusLabel->setStyleSheet("color: #818cf8; font-size: 11px;");
    layout->addWidget(m_modelDownloadStatusLabel);

    m_modelDownloadProgressBar = new QProgressBar(container);
    m_modelDownloadProgressBar->setRange(0, 100);
    m_modelDownloadProgressBar->setValue(0);
    m_modelDownloadProgressBar->hide();
    layout->addWidget(m_modelDownloadProgressBar);

    connect(m_modelManager, &ModelManager::downloadStarted, this, [this](const QString &name) {
        m_modelDownloadStatusLabel->setText(tr("Downloading %1...").arg(name));
        m_modelDownloadProgressBar->setValue(0);
        m_modelDownloadProgressBar->show();
    });
    connect(m_modelManager, &ModelManager::downloadProgress, this, [this](qint64, qint64, int pct) {
        m_modelDownloadProgressBar->setValue(pct);
    });
    connect(m_modelManager, &ModelManager::downloadCompleted, this, [this](const QString &path) {
        m_modelDownloadStatusLabel->setText(tr("Successfully installed: %1").arg(path));
        m_modelDownloadProgressBar->hide();
        refreshModelList();
    });
    connect(m_modelManager, &ModelManager::downloadFailed, this, [this](const QString &err) {
        m_modelDownloadStatusLabel->setText(tr("Download failed: %1").arg(err));
        m_modelDownloadProgressBar->hide();
    });

    auto *bottomRow = new QHBoxLayout();
    auto *addCustomBtn = new QPushButton(tr("Browse Custom Model..."), container);
    addCustomBtn->setIcon(QIcon(":/icons/folder.svg"));
    connect(addCustomBtn, &QPushButton::clicked, this, &MainWindow::onAddCustomModelClicked);
    bottomRow->addWidget(addCustomBtn);

    bottomRow->addSpacing(16);

    bottomRow->addWidget(new QLabel(tr("Hugging Face Model:"), container));
    m_hfInputEdit = new QLineEdit("https://huggingface.co/primeline/whisper-tiny-german", container);
    bottomRow->addWidget(m_hfInputEdit, 1);

    auto *convertBtn = new QPushButton(tr("Convert to GGML"), container);
    convertBtn->setIcon(QIcon(":/icons/zap.svg"));
    connect(convertBtn, &QPushButton::clicked, this, &MainWindow::onConvertHfModelClicked);
    bottomRow->addWidget(convertBtn);

    layout->addLayout(bottomRow);
}

// -----------------------------------------------------------------------------
// Layout & Sidebar Slots
// -----------------------------------------------------------------------------

void MainWindow::onSidebarToggle() {
    if (m_sidebarWidget->isVisible()) {
        QList<int> sz = m_mainSplitter->sizes();
        int sideIdx = m_sidebarOnRight ? 1 : 0;
        if (sz.size() > sideIdx && sz[sideIdx] > 50) {
            m_savedSidebarWidth = sz[sideIdx];
        }
        m_sidebarWidget->setVisible(false);
    } else {
        m_sidebarWidget->setVisible(true);
        QList<int> sz = m_mainSplitter->sizes();
        int total = (sz.size() > 1) ? (sz[0] + sz[1]) : width();
        if (m_sidebarOnRight) {
            m_mainSplitter->setSizes({total - m_savedSidebarWidth, m_savedSidebarWidth});
        } else {
            m_mainSplitter->setSizes({m_savedSidebarWidth, total - m_savedSidebarWidth});
        }
    }
}

void MainWindow::onToggleSidebarDockSide() {
    m_sidebarOnRight = !m_sidebarOnRight;
    m_prefs.sidebarOnRight = m_sidebarOnRight;
    OratoV2::AppSettingsStore::save(m_prefs, m_prefsOverridePath);

    QList<int> currentSizes = m_mainSplitter->sizes();
    int sideWidth = (currentSizes.size() > 1) ? (m_sidebarOnRight ? currentSizes[0] : currentSizes[1]) : 280;
    int studioWidth = (currentSizes.size() > 1) ? (m_sidebarOnRight ? currentSizes[1] : currentSizes[0]) : 1000;
    if (sideWidth < 160) sideWidth = 280;

    m_sidebarWidget->setParent(nullptr);
    m_studioWidget->setParent(nullptr);

    if (m_sidebarOnRight) {
        m_mainSplitter->addWidget(m_studioWidget);
        m_mainSplitter->addWidget(m_sidebarWidget);
        m_mainSplitter->setSizes({studioWidth, sideWidth});
        m_dockSideBtn->setToolTip(tr("Dock Sessions Panel to Left"));
        statusBar()->showMessage(tr("Sessions panel docked to right side."), 3000);
    } else {
        m_mainSplitter->addWidget(m_sidebarWidget);
        m_mainSplitter->addWidget(m_studioWidget);
        m_mainSplitter->setSizes({sideWidth, studioWidth});
        m_dockSideBtn->setToolTip(tr("Dock Sessions Panel to Right"));
        statusBar()->showMessage(tr("Sessions panel docked to left side."), 3000);
    }
}

void MainWindow::onOpenModelManager() {
    ModelManagerDialog dlg(m_modelManager, m_whisper, this);
    dlg.exec();
    refreshModelList();
}

void MainWindow::onOpenConfigDialog() {
    ConfigDialog dlg(m_whisper, m_modelManager, m_tts, m_player, m_sidebarOnRight, this, m_convController, m_prefs);
    connect(&dlg, &ConfigDialog::preferencesApplied, this, [this](const OratoV2::AppPreferences &p) {
        applyThemeAndPreferences(p);
        OratoV2::AppSettingsStore::save(p, m_prefsOverridePath);
        refreshModelList();
    });
    connect(&dlg, &ConfigDialog::sidebarDockSideChanged, this, [this](bool onRight) {
        if (onRight != m_sidebarOnRight) {
            onToggleSidebarDockSide();
        }
    });
    connect(&dlg, &ConfigDialog::openModelManagerRequested, this, &MainWindow::onOpenModelManager);
    connect(&dlg, &ConfigDialog::testSpeakerRequested, this, [this]() {
        if (m_convController && m_convController->liveVoiceOutput()) {
            QString err;
            if (!m_convController->liveVoiceOutput()->playLocalTestTone(&err)) {
                QMessageBox::warning(this, tr("Speaker Test Failed"), err);
            } else {
                statusBar()->showMessage(tr("Playing local test tone ($0)."), 2500);
            }
        }
    });
    if (dlg.exec() == QDialog::Accepted) {
        if (m_convWorkspace) m_convWorkspace->refreshSetupSummary();
        statusBar()->showMessage(tr("Configuration applied successfully."), 3000);
    }
}

void MainWindow::onOpenTtsStudio() {
    if (m_currentLayout == WorkspaceLayout::Conversation) {
        onSwitchToRecordMode();
        if (m_currentLayout == WorkspaceLayout::Conversation) return;
    }
    setWorkspaceLayout(WorkspaceLayout::Tabbed);
    for (int i = 0; i < m_tabWidget->count(); ++i) {
        if (m_tabWidget->tabText(i).contains("TTS", Qt::CaseInsensitive)) {
            m_tabWidget->setCurrentIndex(i);
            break;
        }
    }
}

void MainWindow::setWorkspaceLayout(WorkspaceLayout layout) {
    m_currentLayout = layout;

    if (m_layoutSplitVBtn) {
        m_layoutSplitVBtn->setStyleSheet(layout == WorkspaceLayout::StackedSplit
            ? "background-color: #4f46e5; border-color: #818cf8;" : "");
    }
    if (m_layoutSplitHBtn) {
        m_layoutSplitHBtn->setStyleSheet(layout == WorkspaceLayout::SideSplit
            ? "background-color: #4f46e5; border-color: #818cf8;" : "");
    }
    if (m_layoutTabsBtn) {
        m_layoutTabsBtn->setStyleSheet(layout == WorkspaceLayout::Tabbed
            ? "background-color: #4f46e5; border-color: #818cf8;" : "");
    }
    updateModeToggleStyles();

    if (layout == WorkspaceLayout::Conversation) {
        if (m_topModeStack) m_topModeStack->setCurrentIndex(1);
        if (width() < 960 && m_sidebarWidget && m_sidebarWidget->isVisible()) {
            m_sidebarWidget->setVisible(false);
        }
        return;
    }

    if (m_topModeStack) m_topModeStack->setCurrentIndex(0);
    if (layout == WorkspaceLayout::StackedSplit) {
        m_workspaceStack->setCurrentIndex(0);
        m_workspaceSplitter->setOrientation(Qt::Vertical);
        m_workspaceSplitter->addWidget(m_noteEditor);
        m_workspaceSplitter->addWidget(m_sentenceListView);
        m_noteEditor->show();
        m_sentenceListView->show();
        m_workspaceSplitter->setSizes({400, 350});
        m_prefs.recordLayoutIndex = 0;
    } else if (layout == WorkspaceLayout::SideSplit) {
        m_workspaceStack->setCurrentIndex(0);
        m_workspaceSplitter->setOrientation(Qt::Horizontal);
        m_workspaceSplitter->addWidget(m_noteEditor);
        m_workspaceSplitter->addWidget(m_sentenceListView);
        m_noteEditor->show();
        m_sentenceListView->show();
        m_workspaceSplitter->setSizes({500, 500});
        m_prefs.recordLayoutIndex = 1;
    } else if (layout == WorkspaceLayout::Tabbed) {
        m_tabWidget->insertTab(0, m_noteEditor, QIcon(":/icons/file-text.svg"), tr("Notes"));
        m_tabWidget->insertTab(1, m_sentenceListView, QIcon(":/icons/subtitles.svg"), tr("Sentences"));
        m_tabWidget->setCurrentIndex(0);
        m_workspaceStack->setCurrentIndex(1);
        m_prefs.recordLayoutIndex = 2;
    }
}

void MainWindow::onOpenFolder() {
    QString sessionDir = m_sessionManager->sessionDirectory(m_currentSession.id);
    QDesktopServices::openUrl(QUrl::fromLocalFile(sessionDir));
}

// -----------------------------------------------------------------------------
// Audio Recording Slots (Record Mode — Phase 1 & Phase 4)
// -----------------------------------------------------------------------------

void MainWindow::refreshAudioDevices() {
    m_inputDeviceCombo->clear();
    auto devices = m_recorder->availableDevices();
    auto defaultDev = m_recorder->defaultDevice();

    int defaultIndex = 0;
    for (int i = 0; i < devices.size(); ++i) {
        m_inputDeviceCombo->addItem(devices[i].description(), QVariant::fromValue(devices[i]));
        if (!m_prefs.inputDeviceId.isEmpty() && QString::fromLatin1(devices[i].id()) == m_prefs.inputDeviceId) {
            defaultIndex = i;
        } else if (m_prefs.inputDeviceId.isEmpty() && devices[i].id() == defaultDev.id()) {
            defaultIndex = i;
        }
    }
    if (!devices.isEmpty()) {
        m_inputDeviceCombo->setCurrentIndex(defaultIndex);
    }
}

void MainWindow::onAudioInputDeviceChanged(int) {
    // Current device will be used on next record
}

void MainWindow::onRecordToggle() {
    if (m_recorder->state() != AudioRecorder::State::Stopped &&
        m_recorder->captureMode() == AudioRecorder::CaptureMode::LegacyRecord) {
        const QString takeId = m_recorder->captureTakeId();
        auto *take = m_currentSession.findTakeById(takeId);
        QString audioPath = (take && !take->audioFileName.isEmpty())
            ? m_sessionManager->getTakeAudioPath(m_currentSession.id, take->audioFileName)
            : QString();
        if (m_recordSonioxActive) {
            finishRecordSoniox(true);
        }
        m_recorder->stopRecording(audioPath);
        m_recordBtn->setText(tr("Record"));
        m_recordBtn->setIcon(QIcon(":/icons/record.svg"));
        m_recordBtn->setStyleSheet("QPushButton { background: #dc2626; color: white; font-weight: 700; font-size: 11px; padding: 3px 11px; min-height: 24px; border-radius: 4px; } QPushButton:hover { background: #ef4444; }");
        m_recordAppendBtn->setEnabled(true);
        m_pauseBtn->setEnabled(false);
        return;
    }

    if (m_convController && m_convController->hasAnyActiveActivity()) {
        QMessageBox::information(this, tr("Conversation Active"),
            tr("Pause or stop the active Conversation before recording in Record mode."));
        return;
    }

    // Ensure we never record into a conversation take!
    auto *cur = m_currentSession.currentTake();
    if (!cur || m_sessionManager->isConversationTake(*cur)) {
        auto &nt = m_currentSession.addNewTake();
        m_currentSession.lastRecordTakeId = nt.id;
        m_currentAudioPcm.clear();
        m_currentSession.segments.clear();
        m_sentenceListView->setSegments({});
        m_waveformWidget->setAudioData({}, 0);
        m_waveformWidget->setSegments({});
        updateTakesUi();
        cur = m_currentSession.currentTake();
    }
    if (!cur) return;

    cur->audioRevision += 1;
    cur->segments.clear();
    m_currentSession.segments.clear();
    m_sentenceListView->setSegments({});
    m_waveformWidget->setSegments({});
    m_currentSession.lastRecordTakeId = cur->id;

    QAudioDevice dev = m_inputDeviceCombo->currentData().value<QAudioDevice>();
    if (m_recorder->startRecording(dev, false, AudioRecorder::CaptureMode::LegacyRecord, cur->id, cur->audioRevision)) {
        m_recordBtn->setText(tr("Stop"));
        m_recordBtn->setIcon(QIcon(":/icons/stop.svg"));
        m_recordBtn->setStyleSheet("background-color: #b91c1c; color: #fef08a; font-weight: 700; border: 2px solid #eab308; padding: 3px 11px; min-height: 24px; border-radius: 4px;");
        m_recordAppendBtn->setEnabled(false);
        m_pauseBtn->setEnabled(true);
        m_pauseBtn->setIcon(QIcon(":/icons/pause.svg"));

        // Optional Phase 4 live Soniox captions (never blocks local capture!)
        const bool sonioxOk = startRecordSonioxIfSelected(false, cur->id, 0);
        if (!sonioxOk && m_prefs.recordTranscriptionMode == OratoV2::RecordTranscriptionMode::SonioxLive) {
            statusBar()->showMessage(tr("Recording locally (live Soniox unavailable — check banner)."), 4000);
        } else {
            statusBar()->showMessage(tr("Recording fresh take '%1'...").arg(cur->name));
        }
    }
}

void MainWindow::onRecordAppendToggle() {
    if (m_recorder->state() != AudioRecorder::State::Stopped &&
        m_recorder->captureMode() == AudioRecorder::CaptureMode::LegacyRecord) {
        const QString takeId = m_recorder->captureTakeId();
        auto *take = m_currentSession.findTakeById(takeId);
        QString audioPath = (take && !take->audioFileName.isEmpty())
            ? m_sessionManager->getTakeAudioPath(m_currentSession.id, take->audioFileName)
            : QString();
        if (m_recordSonioxActive) {
            finishRecordSoniox(true);
        }
        m_recorder->stopRecording(audioPath);
        m_recordAppendBtn->setText(tr("Append"));
        m_recordAppendBtn->setIcon(QIcon(":/icons/mic-plus.svg"));
        m_recordAppendBtn->setStyleSheet("QPushButton { background: #991b1b; color: white; font-weight: 600; font-size: 11px; padding: 3px 8px; min-height: 24px; border-radius: 4px; }");
        m_recordBtn->setEnabled(true);
        m_pauseBtn->setEnabled(false);
        return;
    }

    auto *cur = m_currentSession.currentTake();
    if (!cur || m_sessionManager->isConversationTake(*cur)) {
        QMessageBox::information(this, tr("Cannot Append"),
            tr("Select a Record take before appending audio."));
        return;
    }
    if (m_convController && m_convController->hasAnyActiveActivity()) {
        QMessageBox::information(this, tr("Conversation Active"),
            tr("Pause or stop the active Conversation before appending."));
        return;
    }

    const qint64 appendOffsetMs = static_cast<qint64>((m_currentAudioPcm.size() * 1000LL) / 16000);
    cur->audioRevision += 1;
    m_currentSession.lastRecordTakeId = cur->id;

    QAudioDevice dev = m_inputDeviceCombo->currentData().value<QAudioDevice>();
    m_recorder->setPcmSamples(m_currentAudioPcm);

    if (m_recorder->startRecording(dev, true, AudioRecorder::CaptureMode::LegacyRecord, cur->id, cur->audioRevision)) {
        m_recordAppendBtn->setText(tr("Stop"));
        m_recordAppendBtn->setIcon(QIcon(":/icons/stop.svg"));
        m_recordAppendBtn->setStyleSheet("background-color: #7f1d1d; color: #fef08a; font-weight: 700; border: 2px solid #f97316; padding: 3px 8px; min-height: 24px; border-radius: 4px;");
        m_recordBtn->setEnabled(false);
        m_pauseBtn->setEnabled(true);
        startRecordSonioxIfSelected(true, cur->id, appendOffsetMs);
        statusBar()->showMessage(tr("Appending to '%1' from %2...").arg(cur->name, formatTime(appendOffsetMs)));
    }
}

void MainWindow::onRetake() {
    auto *cur = m_currentSession.currentTake();
    if (!cur || m_sessionManager->isConversationTake(*cur)) return;
    auto reply = QMessageBox::question(
        this, tr("Retake Audio"),
        tr("Clear current take '%1' audio and transcript?").arg(cur->name),
        QMessageBox::Yes | QMessageBox::No
    );
    if (reply == QMessageBox::Yes) {
        if (m_recordSonioxActive) stopRecordSonioxNow(QStringLiteral("retake"));
        if (m_recorder->state() != AudioRecorder::State::Stopped &&
            m_recorder->captureMode() == AudioRecorder::CaptureMode::LegacyRecord) {
            m_recorder->stopRecording();
        }
        m_recorder->clearAudio();
        m_currentAudioPcm.clear();
        cur->audioRevision += 1;
        cur->durationMs = 0;
        cur->segments.clear();
        m_currentSession.durationMs = 0;
        m_currentSession.segments.clear();
        m_sentenceListView->setSegments({});
        m_waveformWidget->setAudioData(m_currentAudioPcm, 0);
        m_waveformWidget->setSegments({});
        m_player->stop();
        m_player->setSource(QString());
        m_recordingTimeLabel->setText("00:00.0");
        statusBar()->showMessage(tr("Audio cleared. Ready for fresh take."));
    }
}

void MainWindow::onPauseToggle() {
    if (m_recorder->state() == AudioRecorder::State::Recording) {
        m_recorder->pauseRecording();
        m_pauseBtn->setIcon(QIcon(":/icons/play.svg"));
        statusBar()->showMessage(tr("Recording paused."));
    } else if (m_recorder->state() == AudioRecorder::State::Paused) {
        m_recorder->resumeRecording();
        m_pauseBtn->setIcon(QIcon(":/icons/pause.svg"));
        statusBar()->showMessage(tr("Recording resumed..."));
    }
}

void MainWindow::onRecordingDurationChanged(qint64 ms) {
    if (m_recorder->captureMode() == AudioRecorder::CaptureMode::LegacyRecord) {
        m_recordingTimeLabel->setText(formatTime(ms));
    }
}

void MainWindow::onRecordingFinished(const QString &savedPath, qint64 durationMs) {
    onLegacyRecordingFinished(m_recorder->captureTakeId(), m_recorder->captureAudioRevision(), savedPath, durationMs);
}

void MainWindow::onLegacyRecordingFinished(const QString &takeId, int audioRevision, const QString &savedPath, qint64 durationMs) {
    Q_UNUSED(savedPath);
    // Strict mode & take-ID routing (Phase 1): never touch conversation takes or wrong takes!
    auto *targetTake = m_currentSession.findTakeById(takeId);
    if (!targetTake || m_sessionManager->isConversationTake(*targetTake)) {
        qWarning() << "[MainWindow] Ignored legacyRecordingFinished for missing/conversation take:" << takeId;
        return;
    }
    if (targetTake->audioRevision != audioRevision && audioRevision > 0) {
        qWarning() << "[MainWindow] Ignored stale legacyRecordingFinished rev" << audioRevision << "for" << takeId;
        return;
    }

    const std::vector<float> samples = m_recorder->pcmSamples();
    targetTake->durationMs = durationMs;
    if (targetTake->audioFileName.isEmpty()) {
        targetTake->audioFileName = targetTake->id + QStringLiteral(".wav");
    }

    QString saveErr;
    const QString takePath = m_sessionManager->getTakeAudioPath(m_currentSession.id, targetTake->audioFileName);
    auto *cur = m_currentSession.currentTake();
    const bool isCurrent = (cur && cur->id == takeId);

    if (isCurrent) {
        m_currentAudioPcm = samples;
        m_currentSession.durationMs = durationMs;
        targetTake->segments = m_currentSession.segments;
        m_waveformWidget->setAudioData(m_currentAudioPcm, durationMs);
        if (!m_sessionManager->saveSession(m_currentSession, m_currentAudioPcm, &saveErr)) {
            QMessageBox::warning(this, tr("Save Failed"),
                tr("Recording finished, but saving failed: %1").arg(saveErr));
        } else if (QFile::exists(takePath)) {
            m_player->setSource(takePath);
        }
    } else {
        // Save strictly to target take without touching current UI take!
        QDir().mkpath(m_sessionManager->getTakesDirectory(m_currentSession.id));
        const QString tmpPath = takePath + QStringLiteral(".tmp");
        if (AudioUtils::writeWavFile(tmpPath, samples, 16000, 1)) {
            QFile::remove(takePath);
            QFile::rename(tmpPath, takePath);
        }
        m_sessionManager->saveSessionMetadataAndNote(m_currentSession, &saveErr);
    }

    updateTakesUi();
    if (m_prefs.recordTranscriptionMode == OratoV2::RecordTranscriptionMode::WhisperLocal) {
        statusBar()->showMessage(tr("Recording complete (%1). Click Transcribe to run local Whisper.").arg(formatTime(durationMs)));
    } else if (m_prefs.recordTranscriptionMode == OratoV2::RecordTranscriptionMode::SonioxLive) {
        statusBar()->showMessage(tr("Recording complete (%1).").arg(formatTime(durationMs)));
    } else {
        statusBar()->showMessage(tr("Saved local audio (%1).").arg(formatTime(durationMs)));
    }
}

bool MainWindow::startRecordSonioxIfSelected(bool appendMode, const QString &takeId, qint64 startOffsetMs) {
    if (m_prefs.recordTranscriptionMode != OratoV2::RecordTranscriptionMode::SonioxLive) {
        if (m_recordCloudStatusLabel) m_recordCloudStatusLabel->hide();
        return false;
    }
    if (!OratoV2::SonioxClient::isCompiledIn()) {
        if (m_recordCloudStatusLabel) {
            m_recordCloudStatusLabel->setText(tr("Live Soniox unavailable in this offline build — recording locally ($0)."));
            m_recordCloudStatusLabel->show();
        }
        return false;
    }
    const QString key = OratoV2::SecretStore::getKey(OratoV2::SecretStore::Provider::Soniox);
    if (key.isEmpty()) {
        if (m_recordCloudStatusLabel) {
            m_recordCloudStatusLabel->setText(tr("No Soniox API key configured (Settings → Cloud & Privacy) — recording locally ($0)."));
            m_recordCloudStatusLabel->show();
        }
        return false;
    }
    m_recordSonioxReservationId.clear();
    if (m_budgetController) {
        auto res = m_budgetController->reserveLiveInterval(OratoV2::ServiceKind::SonioxCaptions, takeId,
                                                           QStringLiteral("soniox"), m_prefs.sonioxModel, 60);
        if (!res.allowed) {
            if (m_recordCloudStatusLabel) {
                m_recordCloudStatusLabel->setText(tr("Soniox budget limit reached (%1) — recording locally ($0).").arg(res.denyReason));
                m_recordCloudStatusLabel->show();
            }
            return false;
        }
        m_recordSonioxReservationId = res.reservationId;
    }

    if (!m_recordTimeline) m_recordTimeline = new OratoV2::TimelineIndex(this);
    if (!m_recordFanout) m_recordFanout = new OratoV2::AudioFanout(nullptr, this);
    if (!m_recordSonioxClient) {
        m_recordSonioxClient = new OratoV2::SonioxClient(nullptr, this);
        connect(m_recordSonioxClient, &OratoV2::SonioxClient::draftCaptionUpdated, this,
                [this](quint64, const QString &cid, qint64 s, qint64 e, const QString &txt, const QString &lang, const QString &ep) {
            if (!m_recordTimeline || m_recordSonioxTakeId.isEmpty()) return;
            auto *take = m_currentSession.findTakeById(m_recordSonioxTakeId);
            if (!take || m_sessionManager->isConversationTake(*take)) return;
            m_recordTimeline->updateDraftCue(cid, OratoV2::SpeakerRole::Me, OratoV2::TrackKind::Mic,
                                             s, e, txt, QStringLiteral("soniox"), lang, ep);
            auto segs = m_recordTimeline->toLegacySegments();
            take->segments = segs;
            if (m_currentSession.currentTake() && m_currentSession.currentTake()->id == m_recordSonioxTakeId) {
                m_currentSession.segments = segs;
                m_sentenceListView->setSegments(segs);
                m_waveformWidget->setSegments(segs);
            }
        });
        connect(m_recordSonioxClient, &OratoV2::SonioxClient::finalCaptionCommitted, this,
                [this](quint64, const QString &cid, qint64 s, qint64 e, const QString &txt, double conf,
                       const QString &lang, const QList<OratoV2::WordTiming> &words, const QString &ep) {
            if (!m_recordTimeline || m_recordSonioxTakeId.isEmpty()) return;
            auto *take = m_currentSession.findTakeById(m_recordSonioxTakeId);
            if (!take || m_sessionManager->isConversationTake(*take)) return;
            m_recordTimeline->commitFinalCue(cid, OratoV2::SpeakerRole::Me, OratoV2::TrackKind::Mic,
                                             s, e, txt, QStringLiteral("soniox"), conf, lang,
                                             OratoV2::TimingQuality::AsrEstimate, words, ep);
            auto segs = m_recordTimeline->toLegacySegments();
            take->segments = segs;
            if (m_currentSession.currentTake() && m_currentSession.currentTake()->id == m_recordSonioxTakeId) {
                m_currentSession.segments = segs;
                m_sentenceListView->setSegments(segs);
                m_waveformWidget->setSegments(segs);
            }
        });
        connect(m_recordSonioxClient, &OratoV2::SonioxClient::errorOccurred, this,
                [this](quint64, const QString &err) {
            if (m_recordCloudStatusLabel) {
                m_recordCloudStatusLabel->setText(tr("Live Soniox stopped (%1) — local recording continues.").arg(err));
                m_recordCloudStatusLabel->show();
            }
            m_recordSonioxActive = false;
            m_recordSonioxFinishing = false;
            if (m_recordStopCloudBtn) m_recordStopCloudBtn->hide();
        });
        connect(m_recordSonioxClient, &OratoV2::SonioxClient::streamFinished, this, [this](quint64, const QString &) {
            m_recordSonioxActive = false;
            m_recordSonioxFinishing = false;
            if (m_recordStopCloudBtn) m_recordStopCloudBtn->hide();
            if (m_recordCloudStatusLabel) {
                m_recordCloudStatusLabel->setText(tr("Live Soniox captions finalized."));
                m_recordCloudStatusLabel->show();
            }
        });
        connect(m_recordSonioxClient, &OratoV2::SonioxClient::disconnected, this, [this](quint64, const QString &, const QString &) {
            m_recordSonioxActive = false;
            m_recordSonioxFinishing = false;
            if (m_recordStopCloudBtn) m_recordStopCloudBtn->hide();
        });
    }

    if (!appendMode) {
        m_recordTimeline->clear();
    }
    const QString ep = OratoV2::newId("rec_ep");
    m_recordFanout->resetForNewEpoch(1, ep);
    m_recordFanout->setSophonQueueEnabled(false);
    m_recordFanout->setSonioxQueueEnabled(true);
    m_recordFanout->setInputGain(1.0f); // send clean pre-gain audio!

    m_recordSonioxClient->setAudioQueue(m_recordFanout->sonioxQueue());
    m_recordSonioxClient->setEpochStartTakeUs(appendMode ? (startOffsetMs * 1000LL) : 0);

    OratoV2::SonioxConfig xcfg;
    xcfg.endpoint = m_prefs.sonioxEndpoint;
    xcfg.model = m_prefs.sonioxModel;
    xcfg.languageHints = m_prefs.sonioxLanguageHints;
    xcfg.vocabulary = m_prefs.sonioxVocabulary;
    xcfg.enableReconnect = false;

    m_recordSonioxTakeId = takeId;
    m_recordSonioxFinishing = false;
    if (!m_recordSonioxClient->connectSession(1, ep, xcfg, key, false)) {
        if (m_budgetController && !m_recordSonioxReservationId.isEmpty()) {
            m_budgetController->releaseReservation(m_recordSonioxReservationId, QStringLiteral("connect_failed"));
            m_recordSonioxReservationId.clear();
        }
        if (m_recordCloudStatusLabel) {
            m_recordCloudStatusLabel->setText(tr("Could not connect Soniox (%1) — recording locally ($0).")
                .arg(m_recordSonioxClient->lastError()));
            m_recordCloudStatusLabel->show();
        }
        return false;
    }
    m_recordSonioxActive = true;
    if (m_recordStopCloudBtn) m_recordStopCloudBtn->show();
    if (m_recordCloudStatusLabel) {
        m_recordCloudStatusLabel->setText(appendMode
            ? tr("Soniox live captions active (new speech from %1 only — earlier audio not uploaded).").arg(formatTime(startOffsetMs))
            : tr("Soniox live captions active (cloud upload enabled)."));
        m_recordCloudStatusLabel->show();
    }
    return true;
}

void MainWindow::finishRecordSoniox(bool graceful) {
    if (!m_recordSonioxClient) return;
    if (m_recordFanout) m_recordFanout->flushPendingChunk();
    m_recordSonioxActive = false;
    m_recordSonioxFinishing = graceful;
    if (graceful) {
        m_recordSonioxClient->finishGracefully();
        if (m_recordCloudStatusLabel) {
            m_recordCloudStatusLabel->setText(tr("Finalizing Soniox live captions…"));
            m_recordCloudStatusLabel->show();
        }
    } else {
        m_recordSonioxClient->disconnectImmediately(QStringLiteral("user_stop"));
    }
    if (m_recordStopCloudBtn) m_recordStopCloudBtn->hide();
}

void MainWindow::stopRecordSonioxNow(const QString &reason) {
    if (m_recordFanout) m_recordFanout->purgeSonioxQueue();
    m_recordSonioxActive = false;
    m_recordSonioxFinishing = false;
    if (m_recordSonioxClient) {
        m_recordSonioxClient->disconnectImmediately(reason);
    }
    if (m_recordStopCloudBtn) m_recordStopCloudBtn->hide();
    if (m_recordCloudStatusLabel) {
        m_recordCloudStatusLabel->setText(tr("Live Soniox stopped — local recording continues."));
        m_recordCloudStatusLabel->show();
    }
}

// -----------------------------------------------------------------------------
// Playback Slots
// -----------------------------------------------------------------------------

void MainWindow::onPlayToggle() {
    m_player->togglePlayPause();
}

void MainWindow::onStop() {
    m_player->stop();
}

void MainWindow::onPlaybackPositionChanged(qint64 ms) {
    m_waveformWidget->setPlaybackPosition(ms);
    m_sentenceListView->updatePlaybackPosition(ms);

    qint64 dur = m_player->duration();
    if (dur > 0 && m_timelineSlider) {
        int sliderVal = static_cast<int>((ms * 1000) / dur);
        m_timelineSlider->blockSignals(true);
        m_timelineSlider->setValue(sliderVal);
        m_timelineSlider->blockSignals(false);
    }

    m_playbackTimeLabel->setText(QString("%1 / %2").arg(formatTime(ms), formatTime(dur)));
}

void MainWindow::onPlaybackDurationChanged(qint64 ms) {
    m_playbackTimeLabel->setText(QString("%1 / %2").arg(formatTime(m_player->position()), formatTime(ms)));
}

void MainWindow::onPlaybackStateChanged(QMediaPlayer::PlaybackState state) {
    if (state == QMediaPlayer::PlayingState) {
        m_playBtn->setText(tr("Pause"));
        m_playBtn->setIcon(QIcon(":/icons/pause.svg"));
        m_playBtn->setStyleSheet("background-color: #d97706; color: white; font-weight: 600; min-width: 65px; padding: 4px 8px;");
    } else {
        m_playBtn->setText(tr("Play"));
        m_playBtn->setIcon(QIcon(":/icons/play.svg"));
        m_playBtn->setStyleSheet("background-color: #059669; color: white; font-weight: 600; min-width: 65px; padding: 4px 8px;");
    }
}

void MainWindow::onSpeedChanged(int idx) {
    qreal speed = m_speedCombo->itemData(idx).toReal();
    m_player->setPlaybackRate(speed);
}

void MainWindow::onVolumeSliderChanged(int val) {
    m_player->setVolume(val / 100.0f);
}

void MainWindow::onMuteToggle() {
    bool muted = !m_player->isMuted();
    m_player->setMuted(muted);
    m_muteBtn->setIcon(QIcon(muted ? ":/icons/volume-x.svg" : ":/icons/volume.svg"));
}

void MainWindow::onReplayCurrentSentence() {
    qint64 pos = m_player->position();
    for (const auto &seg : m_currentSession.segments) {
        if (pos >= seg.startMs && pos <= seg.endMs) {
            m_player->playSegment(seg.startMs, seg.endMs, m_loopSentenceBtn->isChecked());
            return;
        }
    }
    if (!m_currentSession.segments.isEmpty()) {
        const auto &first = m_currentSession.segments.first();
        m_player->playSegment(first.startMs, first.endMs, m_loopSentenceBtn->isChecked());
    }
}

void MainWindow::onLoopSentenceToggle(bool checked) {
    m_player->setLoopSegment(checked);
    m_loopSentenceBtn->setStyleSheet(
        checked ? "background-color: #4f46e5; color: white; font-weight: 600; border-color: #818cf8;"
                : "background-color: #1e2129; color: #f8fafc;"
    );
}

// -----------------------------------------------------------------------------
// Timeline & Note Slots
// -----------------------------------------------------------------------------

void MainWindow::onTimelineSeekRequested(qint64 ms) {
    m_player->seek(ms);
}

void MainWindow::onTimelineSegmentClicked(int segmentId, qint64 startMs, qint64) {
    m_activeSentenceId = segmentId;
    m_player->seek(startMs);
}

void MainWindow::onTimelineSegmentDoubleClicked(int segmentId, qint64 startMs, qint64 endMs) {
    m_activeSentenceId = segmentId;
    m_player->playSegment(startMs, endMs, m_loopSentenceBtn->isChecked());
}

void MainWindow::onNoteTimestampClicked(qint64 ms) {
    m_player->seek(ms);
    m_player->play();
}

// -----------------------------------------------------------------------------
// Whisper STT Slots
// -----------------------------------------------------------------------------

void MainWindow::refreshModelList() {
    const QString keepPath = !m_modelCombo->currentData().toString().isEmpty()
        ? m_modelCombo->currentData().toString()
        : m_prefs.whisperModelPath;

    m_modelCombo->blockSignals(true);
    m_modelCombo->clear();
    auto installed = m_modelManager->installedModels();

    for (const auto &m : installed) {
        m_modelCombo->addItem(m.name, m.filePath);
    }

    if (m_modelCombo->count() == 0) {
        m_modelCombo->addItem(tr("(No models installed)"), QString());
    } else {
        int pickIdx = !keepPath.isEmpty() ? m_modelCombo->findData(keepPath) : -1;
        if (pickIdx < 0) pickIdx = 0;
        m_modelCombo->setCurrentIndex(pickIdx);
        QString path = m_modelCombo->itemData(pickIdx).toString();
        if (!path.isEmpty()) {
            m_whisper->setModelPath(path);
            m_currentSession.whisperModel = path;
        }
    }
    m_modelCombo->blockSignals(false);
}

void MainWindow::onModelSelectionChanged(int idx) {
    QString path = m_modelCombo->itemData(idx).toString();
    if (!path.isEmpty()) {
        m_whisper->setModelPath(path);
        m_currentSession.whisperModel = path;
        m_prefs.whisperModelPath = path;
        OratoV2::AppSettingsStore::save(m_prefs, m_prefsOverridePath);
    }
}

void MainWindow::updateRecordTranscriptionUi() {
    const auto mode = m_prefs.recordTranscriptionMode;
    const bool isWhisper = (mode == OratoV2::RecordTranscriptionMode::WhisperLocal);
    const bool isOpenRouter = (mode == OratoV2::RecordTranscriptionMode::OpenRouterStt);
    if (m_modelCombo) m_modelCombo->setVisible(isWhisper);
    if (m_addModelBtn) m_addModelBtn->setVisible(isWhisper);
    if (m_openRouterSttModelCombo) m_openRouterSttModelCombo->setVisible(isOpenRouter);
    if (m_transcribeBtn) {
        m_transcribeBtn->setVisible(isWhisper || isOpenRouter);
        m_transcribeBtn->setText(isOpenRouter ? tr("Transcribe (Cloud)") : tr("Transcribe"));
    }
}

void MainWindow::onTranscribeClicked() {
    if (m_currentAudioPcm.empty()) {
        QMessageBox::warning(this, tr("No Audio"), tr("Please record or open an audio session first."));
        return;
    }

    auto *cur = m_currentSession.currentTake();
    m_pendingWhisperTakeId = cur ? cur->id : QString();
    m_pendingWhisperAudioRev = cur ? cur->audioRevision : 0;

    if (m_prefs.recordTranscriptionMode == OratoV2::RecordTranscriptionMode::OpenRouterStt) {
        if (!m_openRouterSttClient) {
            m_openRouterSttClient = new OratoV2::OpenRouterSttClient(m_budgetController, this);
            connect(m_openRouterSttClient, &OratoV2::OpenRouterSttClient::transcriptionStarted, this, [this]() {
                m_transcribeBtn->setEnabled(false);
                m_transcribeProgress->show();
                m_transcribeProgress->setValue(5);
                statusBar()->showMessage(tr("OpenRouter STT transcribing audio (%1)…").arg(m_prefs.openRouterSttModel));
            });
            connect(m_openRouterSttClient, &OratoV2::OpenRouterSttClient::progress, this, &MainWindow::onWhisperProgress);
            connect(m_openRouterSttClient, &OratoV2::OpenRouterSttClient::transcriptionCompletedForTake, this,
                    [this](const QString &takeId, int audioRev, const QList<AudioSegment> &segments) {
                auto *active = m_currentSession.currentTake();
                if (!takeId.isEmpty() && (!active || active->id != takeId || active->audioRevision != audioRev)) {
                    m_transcribeBtn->setEnabled(true);
                    m_transcribeProgress->hide();
                    statusBar()->showMessage(tr("Ignored stale OpenRouter STT result for another take or revision."), 4000);
                    return;
                }
                onWhisperCompleted(segments);
            });
            connect(m_openRouterSttClient, &OratoV2::OpenRouterSttClient::transcriptionFailedForTake, this,
                    [this](const QString &takeId, int audioRev, const QString &err) {
                auto *active = m_currentSession.currentTake();
                if (!takeId.isEmpty() && (!active || active->id != takeId || active->audioRevision != audioRev)) {
                    m_transcribeBtn->setEnabled(true);
                    m_transcribeProgress->hide();
                    return;
                }
                onWhisperFailed(err);
            });
            connect(m_openRouterSttClient, &OratoV2::OpenRouterSttClient::networkBytesTransferred,
                    m_resourceMonitor, &OratoV2::ResourceMonitor::addNetworkBytes);
        }

        OratoV2::OpenRouterSttConfig cfg;
        cfg.endpoint = m_prefs.openRouterSttEndpoint;
        cfg.modelsEndpoint = OratoV2::OpenRouterSttClient::deriveModelsEndpoint(cfg.endpoint);
        cfg.model = m_openRouterSttModelCombo ? m_openRouterSttModelCombo->currentText().trimmed() : m_prefs.openRouterSttModel;
        cfg.language = m_languageCombo ? m_languageCombo->currentData().toString() : m_prefs.defaultLanguage;
        cfg.requireZdr = m_prefs.openRouterRequireZdr;
        cfg.denyDataCollection = m_prefs.openRouterDenyDataCollection;
        cfg.requestVerboseJson = true;

        QString err;
        const QString key = OratoV2::SecretStore::getKey(OratoV2::SecretStore::Provider::OpenRouter);
        if (!m_openRouterSttClient->transcribe(m_currentAudioPcm, m_pendingWhisperTakeId, m_pendingWhisperAudioRev, cfg, key, &err)) {
            QMessageBox::warning(this, tr("OpenRouter STT Blocked"), err);
        }
        return;
    }

    QString modelPath = m_modelCombo->currentData().toString();
    if (modelPath.isEmpty() || !QFile::exists(modelPath)) {
        QMessageBox::warning(this, tr("No Model Selected"),
                             tr("Please select or download a Whisper model."));
        setWorkspaceLayout(WorkspaceLayout::Tabbed);
        m_tabWidget->setCurrentIndex(1); // Models tab
        return;
    }

    m_whisper->setModelPath(modelPath);
    m_whisper->setLanguage(m_languageCombo->currentData().toString());
    m_whisper->setTranslate(m_prefs.whisperTranslateToEnglish);
    if (m_prefs.whisperThreads > 0) m_whisper->setThreads(m_prefs.whisperThreads);
    m_whisper->transcribe(m_currentAudioPcm, m_pendingWhisperTakeId, m_pendingWhisperAudioRev);
}

void MainWindow::onWhisperStarted() {
    m_transcribeBtn->setEnabled(false);
    m_transcribeProgress->show();
    m_transcribeProgress->setValue(10);
    statusBar()->showMessage(tr("Whisper.cpp transcribing audio..."));
}

void MainWindow::onWhisperProgress(int pct) {
    m_transcribeProgress->setValue(pct);
}

void MainWindow::onWhisperSegmentDiscovered(const AudioSegment &) {
}

void MainWindow::onWhisperCompleted(const QList<AudioSegment> &segments) {
    m_transcribeBtn->setEnabled(true);
    m_transcribeProgress->hide();

    m_currentSession.segments = segments;
    if (auto *cur = m_currentSession.currentTake(); cur && !m_sessionManager->isConversationTake(*cur)) {
        cur->segments = segments;
    }
    m_sentenceListView->setSegments(segments);
    m_waveformWidget->setSegments(segments);

    onSaveSession();
    statusBar()->showMessage(tr("Transcription finished! %1 sentences transcribed.").arg(segments.size()));
}

void MainWindow::onWhisperFailed(const QString &err) {
    m_transcribeBtn->setEnabled(true);
    m_transcribeProgress->hide();
    QMessageBox::critical(this, tr("Transcription Error"), err);
    statusBar()->showMessage(tr("Transcription error: %1").arg(err));
}

// -----------------------------------------------------------------------------
// Pocket TTS Slots
// -----------------------------------------------------------------------------

void MainWindow::onTtsSentenceRequested(int id, const QString &text) {
    m_requestingTtsSentenceId = id;
    auto *cur = m_currentSession.currentTake();
    m_pendingTtsTakeId = cur ? cur->id : QString();
    m_pendingTtsAudioRev = cur ? cur->audioRevision : 0;
    QString outDir = m_sessionManager->getTtsDirectory(m_currentSession.id);
    QDir().mkpath(outDir);
    const QString lang = m_currentSession.language;
    const QString voice = OratoV2::AppSettingsStore::preferredTtsVoice(m_prefs, lang);
    const QString hash = OratoV2::SecurityUtils::sha256Bytes((text + "|" + lang + "|" + voice).toUtf8()).left(10);
    QString outPath = QString("%1/tts_sentence_%2_%3.wav").arg(outDir).arg(id).arg(hash);

    if (QFile::exists(outPath)) {
        m_player->setSource(outPath);
        m_player->play();
        return;
    }

    statusBar()->showMessage(tr("Generating Pocket TTS pronunciation for sentence #%1...").arg(id));
    m_tts->generateSpeech(text, outPath, lang, voice);
}

void MainWindow::onTtsStudioGenerate() {
    QString text = m_ttsInputEdit->text();
    QString voice = m_ttsVoiceCombo->currentData().toString();
    QString lang = m_currentSession.language.isEmpty() ? m_prefs.defaultLanguage : m_currentSession.language;
    QString outDir = m_sessionManager->getTtsDirectory(m_currentSession.id);
    QDir().mkpath(outDir);
    QString outPath = QString("%1/pocket_tts_studio_%2.wav").arg(outDir).arg(QDateTime::currentMSecsSinceEpoch());

    m_ttsGenerateBtn->setEnabled(false);
    m_ttsStatusLabel->setText(tr("Generating speech..."));

    m_requestingTtsSentenceId = -1;
    m_pendingTtsTakeId.clear();
    m_pendingConvTtsFeedbackId.clear();
    m_tts->generateSpeech(text, outPath, lang, voice);
}

void MainWindow::onTtsStarted(const QString &) {
    statusBar()->showMessage(tr("Pocket TTS generating..."));
}

void MainWindow::onTtsCompleted(const QString &outputPath) {
    m_ttsGenerateBtn->setEnabled(true);
    m_lastTtsAudioPath = outputPath;
    m_ttsPlayResultBtn->setEnabled(true);
    m_ttsStatusLabel->setText(tr("Speech generated successfully!"));

    if (!m_pendingConvTtsFeedbackId.isEmpty() && m_convController && m_convController->timeline()) {
        m_convController->timeline()->setFeedbackSyntheticTts(m_pendingConvTtsFeedbackId, outputPath);
        if (m_convController->writer()) m_convController->timeline()->persistToWriter(m_convController->writer());
        m_pendingConvTtsFeedbackId.clear();
        m_player->setSource(outputPath);
        m_player->play();
        statusBar()->showMessage(tr("Playing Synthetic Pocket TTS example: %1").arg(outputPath));
        return;
    }

    if (m_requestingTtsSentenceId != -1) {
        auto *cur = m_currentSession.currentTake();
        const bool sameTake = m_pendingTtsTakeId.isEmpty() ||
                              (cur && cur->id == m_pendingTtsTakeId && cur->audioRevision == m_pendingTtsAudioRev);
        if (sameTake) {
            m_sentenceListView->markTtsAvailable(m_requestingTtsSentenceId, outputPath);
            m_player->setSource(outputPath);
            m_player->play();
        }
        m_requestingTtsSentenceId = -1;
        m_pendingTtsTakeId.clear();
    }

    statusBar()->showMessage(tr("Pocket TTS audio ready: %1").arg(outputPath));
}

void MainWindow::onTtsFailed(const QString &err) {
    m_ttsGenerateBtn->setEnabled(true);
    m_ttsStatusLabel->setText(tr("Error: %1").arg(err));
    statusBar()->showMessage(tr("TTS generation failed: %1").arg(err));
}

// -----------------------------------------------------------------------------
// Session & Navigation Guard Slots (Phase 1 & Phase 5)
// -----------------------------------------------------------------------------

bool MainWindow::confirmLeaveActiveWork(const QString &actionLabel) {
    const bool recordActive = (m_recorder && m_recorder->state() != AudioRecorder::State::Stopped &&
                               m_recorder->captureMode() == AudioRecorder::CaptureMode::LegacyRecord);
    const bool convActive = (m_convController && m_convController->hasAnyActiveActivity());
    if (!recordActive && !convActive && !m_recordSonioxActive) return true;

    QMessageBox box(this);
    box.setWindowTitle(tr("Active Work Running"));
    box.setIcon(QMessageBox::Question);
    box.setText(tr("An active recording or cloud stream is running.\nPause it before you %1?").arg(actionLabel));
    auto *pauseBtn = box.addButton(tr("Pause and switch"), QMessageBox::AcceptRole);
    box.addButton(tr("Stay here"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != pauseBtn) return false;

    if (m_recordSonioxActive) stopRecordSonioxNow(QStringLiteral("mode_or_session_switch"));
    if (recordActive) {
        const QString takeId = m_recorder->captureTakeId();
        auto *take = m_currentSession.findTakeById(takeId);
        const QString path = (take && !take->audioFileName.isEmpty())
            ? m_sessionManager->getTakeAudioPath(m_currentSession.id, take->audioFileName) : QString();
        m_recorder->stopRecording(path);
        m_recordBtn->setText(tr("Record"));
        m_recordBtn->setEnabled(true);
        m_recordAppendBtn->setText(tr("Append"));
        m_recordAppendBtn->setEnabled(true);
        m_pauseBtn->setEnabled(false);
    }
    if (convActive) {
        m_convController->pauseAll(QStringLiteral("mode_or_session_switch"));
    }
    return true;
}

bool MainWindow::saveDirtyCurrentSession(bool showDialogOnFailure) {
    if (m_currentSession.id.isEmpty()) return true;
    if (!m_notesDirty && !m_titleDirty) return true;

    if (m_sessionTitleEdit) m_currentSession.title = m_sessionTitleEdit->text();
    if (m_noteEditor) m_currentSession.noteMarkdown = m_noteEditor->markdownText();
    QString err;
    if (!m_sessionManager->saveSessionMetadataAndNote(m_currentSession, &err)) {
        if (showDialogOnFailure) {
            QMessageBox box(this);
            box.setIcon(QMessageBox::Warning);
            box.setWindowTitle(tr("Save Failed"));
            box.setText(tr("Could not save changes to this session:\n%1").arg(err));
            auto *retryBtn = box.addButton(tr("Retry"), QMessageBox::AcceptRole);
            auto *copyBtn = box.addButton(tr("Save a copy…"), QMessageBox::ActionRole);
            box.addButton(tr("Cancel"), QMessageBox::RejectRole);
            box.exec();
            if (box.clickedButton() == retryBtn) {
                return saveDirtyCurrentSession(true);
            }
            if (box.clickedButton() == copyBtn) {
                const QString copyPath = QFileDialog::getSaveFileName(this, tr("Save Session Copy"),
                    QDir::homePath() + "/orato-note-copy.md", tr("Markdown (*.md)"));
                if (!copyPath.isEmpty()) {
                    OratoV2::SecurityUtils::writeFileAtomic(copyPath, m_currentSession.noteMarkdown.toUtf8(), true);
                }
            }
        }
        return false;
    }
    m_notesDirty = false;
    m_titleDirty = false;
    return true;
}

void MainWindow::onNewSession() {
    if (!m_currentSession.id.isEmpty()) {
        if (!confirmLeaveActiveWork(tr("create a new session"))) return;
        if (!saveDirtyCurrentSession(true)) return;
    }
    m_currentSession = m_sessionManager->createNewSession(QString(), m_prefs.defaultLanguage);
    m_currentAudioPcm.clear();
    m_notesDirty = false;
    m_titleDirty = false;
    loadCurrentSessionData();
    updateSessionList();
    if (m_sessionListWidget) {
        for (int i = 0; i < m_sessionListWidget->count(); ++i) {
            if (m_sessionListWidget->item(i)->data(Qt::UserRole + 3).toString() == m_currentSession.id) {
                m_sessionListWidget->blockSignals(true);
                m_sessionListWidget->setCurrentRow(i);
                m_sessionListWidget->blockSignals(false);
                break;
            }
        }
    }
}

void MainWindow::onSaveSession() {
    if (m_sessionTitleEdit) m_currentSession.title = m_sessionTitleEdit->text();
    if (m_noteEditor) m_currentSession.noteMarkdown = m_noteEditor->markdownText();
    m_currentSession.segments = m_sentenceListView->segments();

    QString err;
    auto *curTake = m_currentSession.currentTake();
    if (curTake && m_sessionManager->isConversationTake(*curTake)) {
        if (m_convController && m_convController->writer()) {
            m_convController->timeline()->persistToWriter(m_convController->writer());
            m_convController->writer()->checkpoint(false);
        }
        if (!m_sessionManager->saveSessionMetadataAndNote(m_currentSession, &err)) {
            QMessageBox::warning(this, tr("Save Failed"), err);
            return;
        }
        m_notesDirty = false;
        m_titleDirty = false;
        updateTakesUi();
        statusBar()->showMessage(tr("Conversation session saved: %1").arg(m_currentSession.title));
        return;
    }
    if (curTake) {
        curTake->segments = m_currentSession.segments;
        curTake->durationMs = m_currentSession.durationMs;
    }

    if (!m_sessionManager->saveSession(m_currentSession, m_currentAudioPcm, &err)) {
        QMessageBox::warning(this, tr("Save Failed"), err);
        return;
    }
    m_notesDirty = false;
    m_titleDirty = false;
    updateTakesUi();
    statusBar()->showMessage(tr("Session saved: %1").arg(m_currentSession.title));
}

void MainWindow::onDeleteSession() {
    auto *item = m_sessionListWidget->currentItem();
    if (!item) return;
    const QString targetId = item->data(Qt::UserRole + 3).toString();
    if (targetId.isEmpty()) return;

    if (targetId == m_currentSession.id && !confirmLeaveActiveWork(tr("delete this session"))) return;

    auto reply = QMessageBox::question(
        this, tr("Delete Session"),
        tr("Are you sure you want to delete session '%1'?").arg(m_currentSession.title),
        QMessageBox::Yes | QMessageBox::No
    );

    if (reply == QMessageBox::Yes) {
        if (targetId == m_currentSession.id && m_convController) {
            m_convController->closeTake();
        }
        m_sessionManager->deleteSession(targetId);
        m_notesDirty = false;
        m_titleDirty = false;
        updateSessionList();
        if (m_sessionListWidget->count() > 0) {
            m_sessionListWidget->setCurrentRow(0);
        } else {
            m_currentSession = SessionData();
            onNewSession();
        }
    }
}

void MainWindow::onSessionSelected(int row) {
    if (row < 0 || row >= m_sessionListWidget->count()) return;
    auto *item = m_sessionListWidget->item(row);
    const QString sessionId = item ? item->data(Qt::UserRole + 3).toString() : QString();
    if (sessionId.isEmpty() || sessionId == m_currentSession.id) return;

    if (!confirmLeaveActiveWork(tr("switch sessions")) || !saveDirtyCurrentSession(true)) {
        m_sessionListWidget->blockSignals(true);
        for (int i = 0; i < m_sessionListWidget->count(); ++i) {
            if (m_sessionListWidget->item(i)->data(Qt::UserRole + 3).toString() == m_currentSession.id) {
                m_sessionListWidget->setCurrentRow(i);
                break;
            }
        }
        m_sessionListWidget->blockSignals(false);
        return;
    }

    SessionData nextSession;
    std::vector<float> nextPcm;
    QStringList warnings;
    if (!m_sessionManager->loadSession(sessionId, nextSession, nextPcm, &warnings)) {
        QMessageBox::warning(this, tr("Load Failed"), tr("Could not load selected session."));
        return;
    }
    if (m_convController && m_convController->isTakeOpen()) {
        m_convController->closeTake();
    }
    m_currentSession = std::move(nextSession);
    m_currentAudioPcm = std::move(nextPcm);
    m_notesDirty = false;
    m_titleDirty = false;
    loadCurrentSessionData();
    if (!warnings.isEmpty()) {
        statusBar()->showMessage(warnings.join(QStringLiteral(" | ")), 8000);
    }
}

void MainWindow::loadCurrentSessionData() {
    m_sessionTitleEdit->setText(m_currentSession.title);
    if (m_topSessionTitleEdit) {
        m_topSessionTitleEdit->setText(m_currentSession.title);
    }
    if (m_sessionDateBadge) {
        m_sessionDateBadge->setText(m_currentSession.createdAt.toString("yyyy-MM-dd hh:mm"));
    }

    m_noteEditor->blockSignals(true);
    m_noteEditor->setMarkdownText(m_currentSession.noteMarkdown);
    m_noteEditor->blockSignals(false);
    updateTakesUi();

    if (m_languageCombo) {
        int li = m_languageCombo->findData(m_currentSession.language);
        if (li >= 0) {
            m_languageCombo->blockSignals(true);
            m_languageCombo->setCurrentIndex(li);
            m_languageCombo->blockSignals(false);
        }
    }

    auto *curTake = m_currentSession.currentTake();
    if (curTake && m_sessionManager->isConversationTake(*curTake)) {
        openActiveConversationTake();
        return;
    }
    if (m_currentLayout == WorkspaceLayout::Conversation) {
        setWorkspaceLayout(static_cast<WorkspaceLayout>(qBound(0, m_prefs.recordLayoutIndex, 2)));
    }
    if (curTake) {
        QString resolvedPath;
        qint64 durMs = 0;
        m_sessionManager->loadTakeAudio(m_currentSession.id, *curTake, m_currentAudioPcm, durMs, &resolvedPath);
        curTake->durationMs = durMs;
        m_currentSession.durationMs = durMs;
        m_currentSession.segments = curTake->segments;
        m_sentenceListView->setSegments(curTake->segments);
        m_waveformWidget->setAudioData(m_currentAudioPcm, durMs);
        m_waveformWidget->setSegments(curTake->segments);
        m_player->setSource((!resolvedPath.isEmpty() && QFile::exists(resolvedPath)) ? resolvedPath : QString());
        m_recordingTimeLabel->setText(formatTime(durMs));
    } else {
        m_currentAudioPcm.clear();
        m_sentenceListView->setSegments({});
        m_waveformWidget->setAudioData({}, 0);
        m_waveformWidget->setSegments({});
        m_player->setSource(QString());
        m_recordingTimeLabel->setText("00:00.0");
    }
}

void MainWindow::updateTakesUi() {
    if (!m_takeCombo) return;
    m_takeCombo->blockSignals(true);
    m_takeCombo->clear();
    for (int i = 0; i < m_currentSession.takes.size(); ++i) {
        const auto &take = m_currentSession.takes[i];
        QString tag = m_sessionManager->isConversationTake(take) ? tr(" · Conv") : QString();
        QString label = QString("%1%2 (%3)").arg(take.name, tag, formatTime(take.durationMs));
        m_takeCombo->addItem(label, take.id);
    }
    if (m_currentSession.currentTakeIndex >= 0 && m_currentSession.currentTakeIndex < m_takeCombo->count()) {
        m_takeCombo->setCurrentIndex(m_currentSession.currentTakeIndex);
    }
    m_takeCombo->blockSignals(false);
    if (m_deleteTakeBtn) {
        m_deleteTakeBtn->setEnabled(m_currentSession.takes.size() > 1);
    }
    if (m_sessionTakeBadge) {
        int cur = m_currentSession.currentTakeIndex + 1;
        int tot = std::max(1, static_cast<int>(m_currentSession.takes.size()));
        m_sessionTakeBadge->setText(tr("Take %1 of %2").arg(cur).arg(tot));
    }
}

void MainWindow::onTakeSelected(int index) {
    if (index < 0 || !m_takeCombo || index >= m_takeCombo->count()) return;
    const QString takeId = m_takeCombo->itemData(index).toString();
    const int targetIdx = m_currentSession.indexOfTakeId(takeId);
    if (targetIdx < 0 || targetIdx == m_currentSession.currentTakeIndex) return;

    if (!confirmLeaveActiveWork(tr("switch takes"))) {
        m_takeCombo->blockSignals(true);
        m_takeCombo->setCurrentIndex(m_currentSession.currentTakeIndex);
        m_takeCombo->blockSignals(false);
        return;
    }

    if (m_convController && m_convController->isTakeOpen()) {
        m_convController->closeTake();
    }
    m_currentSession.currentTakeIndex = targetIdx;
    auto *take = m_currentSession.currentTake();
    if (take && m_sessionManager->isConversationTake(*take)) {
        m_currentSession.lastConversationTakeId = take->id;
        m_currentAudioPcm.clear();
        openActiveConversationTake();
        statusBar()->showMessage(tr("Active conversation take: %1").arg(take->name), 2000);
        return;
    }
    if (m_currentLayout == WorkspaceLayout::Conversation) {
        setWorkspaceLayout(static_cast<WorkspaceLayout>(qBound(0, m_prefs.recordLayoutIndex, 2)));
    }
    if (take) {
        m_currentSession.lastRecordTakeId = take->id;
        QString resolvedPath;
        qint64 durMs = 0;
        if (m_sessionManager->loadTakeAudio(m_currentSession.id, *take, m_currentAudioPcm, durMs, &resolvedPath)) {
            m_currentSession.durationMs = durMs;
            take->durationMs = durMs;
            m_waveformWidget->setAudioData(m_currentAudioPcm, durMs);
            m_player->setSource(resolvedPath);
            m_recordingTimeLabel->setText(formatTime(durMs));
        } else {
            m_currentAudioPcm.clear();
            m_currentSession.durationMs = 0;
            m_waveformWidget->setAudioData({}, 0);
            m_player->stop();
            m_player->setSource(QString());
            m_recordingTimeLabel->setText("00:00.0");
        }
        m_currentSession.segments = take->segments;
        m_sentenceListView->setSegments(take->segments);
        m_waveformWidget->setSegments(take->segments);
        statusBar()->showMessage(tr("Active take: %1").arg(take->name), 2000);
    }
}

void MainWindow::onNewTakeClicked() {
    if (!confirmLeaveActiveWork(tr("create a new take"))) return;
    auto &newTake = m_currentSession.addNewTake();
    m_currentSession.lastRecordTakeId = newTake.id;
    m_currentAudioPcm.clear();
    m_currentSession.durationMs = 0;
    m_currentSession.segments.clear();

    m_waveformWidget->setAudioData({}, 0);
    m_waveformWidget->setSegments({});
    m_sentenceListView->setSegments({});
    m_player->stop();
    m_player->setSource(QString());
    m_recordingTimeLabel->setText("00:00.0");

    QString err;
    if (!m_sessionManager->saveSessionMetadataAndNote(m_currentSession, &err)) {
        QMessageBox::warning(this, tr("Save Failed"), err);
    }
    updateTakesUi();
    statusBar()->showMessage(tr("Created %1. Ready to record.").arg(newTake.name), 3000);
}

void MainWindow::onDeleteTakeClicked() {
    if (m_currentSession.takes.size() <= 1) return;
    auto *take = m_currentSession.currentTake();
    if (!take) return;

    if (m_recorder && m_recorder->state() != AudioRecorder::State::Stopped &&
        m_recorder->captureTakeId() == take->id) {
        QMessageBox::warning(this, tr("Take In Use"), tr("Stop recording before deleting this take."));
        return;
    }

    auto reply = QMessageBox::question(
        this, tr("Delete Take"),
        tr("Are you sure you want to delete '%1'?").arg(take->name),
        QMessageBox::Yes | QMessageBox::No
    );
    if (reply != QMessageBox::Yes) return;

    const QString deletedId = take->id;
    if (m_sessionManager->isConversationTake(*take)) {
        if (m_convController) m_convController->closeTake();
        const QString convRoot = QDir(m_sessionManager->getConversationsRoot(m_currentSession.id)).canonicalPath();
        const QString convDir = m_sessionManager->getConversationDirectory(m_currentSession.id, take->conversationRef);
        const QString canonDir = QDir(convDir).canonicalPath();
        if (!convRoot.isEmpty() && !canonDir.isEmpty() && canonDir.startsWith(convRoot + QLatin1Char('/'))) {
            QDir(canonDir).removeRecursively();
        }
        if (m_currentSession.lastConversationTakeId == deletedId) m_currentSession.lastConversationTakeId.clear();
        statusBar()->showMessage(tr("Conversation take deleted (previously exported copies remain)."), 4000);
    } else {
        const QString takesRoot = QDir(m_sessionManager->getTakesDirectory(m_currentSession.id)).canonicalPath();
        const QString takePath = m_sessionManager->getTakeAudioPath(m_currentSession.id, take->audioFileName);
        const QString canonPath = QFileInfo(takePath).canonicalFilePath();
        if (!takesRoot.isEmpty() && !canonPath.isEmpty() && canonPath.startsWith(takesRoot + QLatin1Char('/'))) {
            QFile::remove(canonPath);
        }
        if (m_currentSession.lastRecordTakeId == deletedId) m_currentSession.lastRecordTakeId.clear();
    }

    m_currentSession.removeTake(m_currentSession.currentTakeIndex);
    m_sessionManager->saveSessionMetadataAndNote(m_currentSession);
    updateTakesUi();
    loadCurrentSessionData();
    statusBar()->showMessage(tr("Take deleted."), 2000);
}

void MainWindow::updateSessionList() {
    m_sessionListWidget->blockSignals(true);
    m_sessionListWidget->clear();

    auto sessions = m_sessionManager->listSessions();
    for (const auto &s : sessions) {
        QString displayTitle = s.title.trimmed().isEmpty() ? tr("Untitled Session") : s.title;

        auto *item = new QListWidgetItem(m_sessionListWidget);
        item->setData(Qt::DisplayRole, displayTitle);
        item->setData(Qt::UserRole + 1, s.createdAt.toString("yyyy-MM-dd hh:mm"));
        item->setData(Qt::UserRole + 2, formatTime(s.durationMs));
        item->setData(Qt::UserRole + 3, s.id);
        item->setData(Qt::UserRole + 4, s.takes.size());

        item->setToolTip(QString("%1\nCreated: %2\nDuration: %3\nTakes: %4")
            .arg(displayTitle)
            .arg(s.createdAt.toString("yyyy-MM-dd hh:mm:ss"))
            .arg(formatTime(s.durationMs))
            .arg(s.takes.size()));

        m_sessionListWidget->addItem(item);
    }
    m_sessionListWidget->blockSignals(false);
}

// -----------------------------------------------------------------------------
// Model Manager UI Slots
// -----------------------------------------------------------------------------

void MainWindow::onDownloadPresetRequested(const QString &presetId) {
    m_modelManager->downloadPreset(presetId);
}

void MainWindow::onAddCustomModelClicked() {
    QString path = QFileDialog::getOpenFileName(
        this, tr("Select Whisper Model"),
        QDir::homePath(), tr("Whisper Models (*.bin *.gguf);;All Files (*)")
    );
    if (!path.isEmpty()) {
        m_modelManager->addCustomModel(path);
    }
}

void MainWindow::onConvertHfModelClicked() {
    QString hfId = m_hfInputEdit->text().trimmed();
    if (hfId.isEmpty()) return;

    statusBar()->showMessage(tr("Converting %1 to GGML...").arg(hfId));
    m_modelManager->convertHuggingFaceModel(hfId);
}

QString MainWindow::formatTime(qint64 ms) const {
    int totalSec = static_cast<int>(ms / 1000);
    int minutes = totalSec / 60;
    int seconds = totalSec % 60;
    int tenths = static_cast<int>((ms % 1000) / 100);
    return QString("%1:%2.%3")
        .arg(minutes, 2, 10, QChar('0'))
        .arg(seconds, 2, 10, QChar('0'))
        .arg(tenths);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_sessionListWidget && event->type() == QEvent::Resize) {
        m_sessionListWidget->doItemsLayout();
    }
    if (watched == m_flowContainer && event->type() == QEvent::Resize) {
        auto *re = static_cast<QResizeEvent*>(event);
        if (re->oldSize().width() != re->size().width()) {
            m_flowContainer->updateGeometry();
            if (m_topBarWidget) {
                m_topBarWidget->updateGeometry();
                if (m_topBarWidget->parentWidget() && m_topBarWidget->parentWidget()->layout()) {
                    m_topBarWidget->parentWidget()->layout()->activate();
                }
            }
        }
    }
    if (watched == m_waveformToolbar && event->type() == QEvent::Resize) {
        auto *re = static_cast<QResizeEvent*>(event);
        if (re->oldSize().width() != re->size().width()) {
            m_waveformToolbar->updateGeometry();
            if (m_waveformToolbar->parentWidget() && m_waveformToolbar->parentWidget()->layout()) {
                m_waveformToolbar->parentWidget()->layout()->activate();
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::resizeEvent(QResizeEvent *event) {
    QMainWindow::resizeEvent(event);
    // R7: auto-collapse sessions sidebar when window width < 960 px so Conversation chat stays spacious
    if (event->size().width() < 960 && m_currentLayout == WorkspaceLayout::Conversation &&
        m_sidebarWidget && m_sidebarWidget->isVisible()) {
        m_sidebarWidget->setVisible(false);
    }
    if (m_flowContainer) {
        m_flowContainer->updateGeometry();
    }
    if (m_topBarWidget) {
        m_topBarWidget->updateGeometry();
        if (m_topBarWidget->parentWidget() && m_topBarWidget->parentWidget()->layout()) {
            m_topBarWidget->parentWidget()->layout()->activate();
        }
    }
    if (m_waveformToolbar) {
        m_waveformToolbar->updateGeometry();
        if (m_waveformToolbar->parentWidget() && m_waveformToolbar->parentWidget()->layout()) {
            m_waveformToolbar->parentWidget()->layout()->activate();
        }
    }
}

void MainWindow::closeEvent(QCloseEvent *event) {
    // Save dirty note/title safely before shutdown
    saveDirtyCurrentSession(false);

    if (m_recordSonioxActive) {
        stopRecordSonioxNow(QStringLiteral("app_exit"));
    }
    if (m_recorder && m_recorder->state() != AudioRecorder::State::Stopped) {
        if (m_recorder->captureMode() == AudioRecorder::CaptureMode::LegacyRecord) {
            auto *take = m_currentSession.findTakeById(m_recorder->captureTakeId());
            const QString path = (take && !take->audioFileName.isEmpty())
                ? m_sessionManager->getTakeAudioPath(m_currentSession.id, take->audioFileName) : QString();
            m_recorder->stopRecording(path);
        } else {
            m_recorder->stopRecording();
        }
    }

    // R2: NEVER call pauseAll on sealed, paused, or idle takes!
    if (m_convController) {
        if (m_convController->hasAnyActiveActivity()) {
            m_convController->pauseAll(QStringLiteral("app_exit"));
        }
        m_convController->closeTake();
    }
    QMainWindow::closeEvent(event);
}

// -----------------------------------------------------------------------------
// V2/V4 Conversation Subsystem (Phase 2 & Phase 3 — explicit hooks, no stateChanged loop!)
// -----------------------------------------------------------------------------

void MainWindow::setupConversationSubsystem() {
    m_budgetController = new OratoV2::BudgetController(m_sessionManager->getAppLedgerPath(), nullptr, this);
    m_resourceMonitor = new OratoV2::ResourceMonitor(this);
    m_convController = new OratoV2::ConversationController(m_budgetController, m_resourceMonitor, nullptr, this);
    m_convController->setSettings(m_prefs.toConversationSettings());

    m_sophonClient = new OratoV2::SophonClient(m_budgetController, nullptr, this);
    m_sonioxClient = new OratoV2::SonioxClient(nullptr, this);
    m_openRouterClient = new OratoV2::OpenRouterClient(m_budgetController, nullptr, this);

    m_convController->setVoiceAdapter(m_sophonClient);
    m_convController->setCaptionsAdapter(m_sonioxClient);
    m_convController->setTextAdapter(m_openRouterClient);

    // Phase 2 (R3): Single explicit capture/voice/captions hooks — mic confirmed BEFORE paid sockets!
    m_convController->setCaptureHooks(
        [this](const QString &takeId, QString *errorOut) -> bool {
            if (m_recorder->state() != AudioRecorder::State::Stopped &&
                m_recorder->captureMode() == AudioRecorder::CaptureMode::Conversation) {
                return true;
            }
            QAudioDevice dev = m_inputDeviceCombo ? m_inputDeviceCombo->currentData().value<QAudioDevice>() : QAudioDevice();
            m_recorder->setConversationMode(true);
            if (!m_recorder->startRecording(dev, false, AudioRecorder::CaptureMode::Conversation, takeId, 0)) {
                m_recorder->setConversationMode(false);
                if (errorOut) *errorOut = tr("Could not open microphone capture.");
                return false;
            }
            return true;
        },
        [this](const QString &) {
            if (m_recorder->captureMode() == AudioRecorder::CaptureMode::Conversation &&
                m_recorder->state() != AudioRecorder::State::Stopped) {
                m_recorder->stopRecording();
                m_recorder->setConversationMode(false);
            }
        }
    );

    m_convController->setVoiceStartHook(
        [this](quint64 voiceGen, const QString &epochId, const QString &takeId,
               const OratoV2::ResumeSelection &, const QString &reservationId, QString *errorOut) -> bool {
            const QString key = OratoV2::SecretStore::getKey(OratoV2::SecretStore::Provider::Sophon);
            if (key.isEmpty()) {
                if (errorOut) *errorOut = tr("Missing Sophon API key (Settings → Cloud & Privacy).");
                return false;
            }
            m_sophonClient->setTrackWriter(m_convController->writer());
            m_sophonClient->setAudioQueue(m_convController->fanout() ? m_convController->fanout()->sophonQueue() : nullptr);
            auto cfg = m_convController->settings();
            OratoV2::SophonConfig scfg;
            scfg.endpoint = cfg.sophonEndpoint;
            scfg.model = cfg.sophonModel;
            scfg.voice = cfg.sophonVoice;
            scfg.instructions = cfg.sophonInstructions;
            if (!m_sophonClient->connectSession(voiceGen, epochId, takeId, scfg, key, reservationId)) {
                if (errorOut) *errorOut = m_sophonClient->lastError();
                return false;
            }
            return true;
        }
    );

    m_convController->setCaptionsStartHook(
        [this](quint64 captionsGen, const QString &epochId, const QString &,
               const OratoV2::ResumeSelection &, const QString &, QString *errorOut) -> bool {
            const QString key = OratoV2::SecretStore::getKey(OratoV2::SecretStore::Provider::Soniox);
            if (key.isEmpty()) {
                if (errorOut) *errorOut = tr("Missing Soniox API key (Settings → Cloud & Privacy).");
                return false;
            }
            m_sonioxClient->setTrackWriter(m_convController->writer());
            m_sonioxClient->setAudioQueue(m_convController->fanout() ? m_convController->fanout()->sonioxQueue() : nullptr);
            m_sonioxClient->setEpochStartTakeUs(m_convController->currentTakeUs());
            auto cfg = m_convController->settings();
            OratoV2::SonioxConfig xcfg;
            xcfg.endpoint = cfg.sonioxEndpoint;
            xcfg.model = cfg.sonioxModel;
            xcfg.languageHints = cfg.sonioxLanguageHints;
            xcfg.vocabulary = cfg.sonioxVocabulary;
            if (!m_sonioxClient->connectSession(captionsGen, epochId, xcfg, key)) {
                if (errorOut) *errorOut = m_sonioxClient->lastError();
                return false;
            }
            return true;
        }
    );

    // Bridge AudioRecorder raw stream block -> Conversation OR Record Soniox ONLY (never both!)
    connect(m_recorder, &AudioRecorder::rawBlockCaptured, this,
            [this](const QByteArray &pcm, const OratoV2::AudioFormatSpec &fmt, qint64 monoUs, bool hasSignal) {
        if (m_recorder->captureMode() == AudioRecorder::CaptureMode::Conversation) {
            if (m_convController && m_convController->isTakeOpen() && m_convController->isRecordingLocally()) {
                m_convController->onRawMicBlock(pcm, fmt, monoUs, hasSignal);
            }
        } else if (m_recordSonioxActive && m_recordFanout) {
            m_recordFanout->pushMicBlock(pcm, fmt, monoUs);
        }
    });

    // Bridge Stop/Pause signals from controller -> recorder & cloud adapters (STOP always wins!)
    connect(m_convController, &OratoV2::ConversationController::stopAllAdaptersRequested, this, [this](const QString &reason) {
        m_sophonClient->disconnectImmediately(reason);
        m_sonioxClient->disconnectImmediately(reason);
        m_openRouterClient->abortActive();
        if (m_recorder->captureMode() == AudioRecorder::CaptureMode::Conversation &&
            m_recorder->state() != AudioRecorder::State::Stopped) {
            m_recorder->stopRecording();
            m_recorder->setConversationMode(false);
        }
    });
    // Phase 2: stopCloud keeps local AudioRecorder running!
    connect(m_convController, &OratoV2::ConversationController::stopCloudAdaptersRequested, this, [this](const QString &reason) {
        m_sophonClient->disconnectImmediately(reason);
        m_sonioxClient->disconnectImmediately(reason);
        m_openRouterClient->abortActive();
    });
    connect(m_convController, &OratoV2::ConversationController::stopVoiceAdapterRequested, this, [this](const QString &reason) {
        m_sophonClient->disconnectImmediately(reason);
    });
    connect(m_convController, &OratoV2::ConversationController::stopCaptionsAdapterRequested, this, [this](const QString &reason) {
        m_sonioxClient->disconnectImmediately(reason);
    });
    connect(m_convController, &OratoV2::ConversationController::cancelReplyAdapterRequested, this, [this](const QString &rid) {
        m_sophonClient->cancelActiveResponse(rid);
    });
    connect(m_convController, &OratoV2::ConversationController::cancelTextAdapterRequested, this, [this]() {
        m_openRouterClient->abortActive();
    });

    // Sophon callbacks (fenced by voiceGen inside ConversationController — R4 & R6!)
    connect(m_sophonClient, &OratoV2::SophonClient::sessionUpdated, this, [this](quint64 gen, const QString &ep) {
        if (gen == m_convController->voiceGeneration()) {
            m_convController->notifyServiceReady(OratoV2::ServiceKind::SophonVoice, ep);
        }
    });
    // Also mark Ready when a server replies without emitting session.updated explicitly
    connect(m_sophonClient, &OratoV2::SophonClient::responseCreated, this, [this](quint64 gen, const QString &) {
        if (gen == m_convController->voiceGeneration() &&
            m_convController->voiceState() == OratoV2::ServiceState::Starting) {
            m_convController->notifyServiceReady(OratoV2::ServiceKind::SophonVoice);
        }
    });
    connect(m_sophonClient, &OratoV2::SophonClient::errorOccurred, this, [this](quint64 gen, const QString &err) {
        m_convController->notifyServiceError(OratoV2::ServiceKind::SophonVoice, gen, err);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::disconnected, this, [this](quint64 gen, const QString &, const QString &) {
        if (gen == m_convController->voiceGeneration()) {
            m_convController->notifyRemoteServiceClosed(OratoV2::ServiceKind::SophonVoice);
        }
    });
    connect(m_sophonClient, &OratoV2::SophonClient::assistantAudioDelta, this,
            [this](quint64 gen, const QString &rid, const QString &ep, const QByteArray &pcm,
                   const OratoV2::AudioFormatSpec &fmt, qint64 rxUs, int seq) {
        m_convController->onAssistantAudioChunk(gen, rid, ep, pcm, fmt, rxUs, seq);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::assistantAudioCompleted, this,
            [this](quint64 gen, const QString &rid) {
        m_convController->onAssistantAudioDone(gen, rid);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::assistantTranscriptDelta, this,
            [this](quint64 gen, const QString &rid, const QString &text, bool isFinal) {
        if (isFinal) {
            m_convController->onFinalCaption(gen, rid, OratoV2::SpeakerRole::Assistant, 0, 0, text,
                                             QStringLiteral("sophon"), -1.0, QString(),
                                             OratoV2::TimingQuality::PlayheadEstimated, {}, QString(), rid);
        } else {
            m_convController->onDraftCaption(gen, rid, OratoV2::SpeakerRole::Assistant, 0, 0, text,
                                             QStringLiteral("sophon"), QString(), QString(), rid);
        }
    });
    connect(m_sophonClient, &OratoV2::SophonClient::responseCompleted, this,
            [this](quint64 gen, const QString &rid) {
        m_convController->onAssistantResponseDone(gen, rid);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::assistantCancelled, this,
            [this](quint64 gen, const QString &rid, qint64 consumed) {
        m_convController->onAssistantCancel(gen, rid, consumed, consumed < 0);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::networkBytesTransferred, m_resourceMonitor, &OratoV2::ResourceMonitor::addNetworkBytes);

    // Soniox callbacks (fenced by captionsGen inside ConversationController — R4!)
    connect(m_sonioxClient, &OratoV2::SonioxClient::connected, this, [this](quint64 gen, const QString &ep) {
        if (gen == m_convController->captionsGeneration()) {
            m_convController->notifyServiceReady(OratoV2::ServiceKind::SonioxCaptions, ep);
        }
    });
    connect(m_sonioxClient, &OratoV2::SonioxClient::errorOccurred, this, [this](quint64 gen, const QString &err) {
        m_convController->notifyServiceError(OratoV2::ServiceKind::SonioxCaptions, gen, err);
    });
    connect(m_sonioxClient, &OratoV2::SonioxClient::disconnected, this, [this](quint64 gen, const QString &, const QString &) {
        if (gen == m_convController->captionsGeneration()) {
            m_convController->notifyRemoteServiceClosed(OratoV2::ServiceKind::SonioxCaptions);
        }
    });
    connect(m_sonioxClient, &OratoV2::SonioxClient::draftCaptionUpdated, this,
            [this](quint64 gen, const QString &cid, qint64 s, qint64 e, const QString &txt, const QString &lang, const QString &ep) {
        m_convController->onDraftCaption(gen, cid, OratoV2::SpeakerRole::Me, s, e, txt, QStringLiteral("soniox"), lang, ep);
    });
    connect(m_sonioxClient, &OratoV2::SonioxClient::finalCaptionCommitted, this,
            [this](quint64 gen, const QString &cid, qint64 s, qint64 e, const QString &txt, double conf,
                   const QString &lang, const QList<OratoV2::WordTiming> &words, const QString &ep) {
        m_convController->onFinalCaption(gen, cid, OratoV2::SpeakerRole::Me, s, e, txt,
                                         QStringLiteral("soniox"), conf, lang,
                                         OratoV2::TimingQuality::AsrEstimate, words, ep);
    });
    connect(m_sonioxClient, &OratoV2::SonioxClient::networkBytesTransferred, m_resourceMonitor, &OratoV2::ResourceMonitor::addNetworkBytes);

    // OpenRouter callbacks (fenced by textGen!)
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::chatStreamStarted, m_convController, &OratoV2::ConversationController::onTextStreamStarted);
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::chatStreamDelta, m_convController, &OratoV2::ConversationController::onTextStreamDelta);
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::chatStreamFinished, m_convController, &OratoV2::ConversationController::onTextStreamFinished);
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::feedbackReady, this, [this](quint64 gen, const OratoV2::FeedbackRun &run) {
        if (gen != m_convController->textGeneration()) return;
        m_convController->timeline()->addFeedbackRun(run);
        if (m_convController->writer()) m_convController->timeline()->persistToWriter(m_convController->writer());
        statusBar()->showMessage(tr("Feedback received and validated (%1 item(s)).").arg(run.items.size()), 4000);
    });
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::feedbackFailed, this, [this](quint64, const QString &err) {
        QMessageBox::warning(this, tr("Feedback Review Failed"), err);
    });
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::networkBytesTransferred, m_resourceMonitor, &OratoV2::ResourceMonitor::addNetworkBytes);

    if (!m_testMode) {
        m_resourceMonitor->start(2500);
    }
}

bool MainWindow::isTextInputFocused() const {
    QWidget *fw = QApplication::focusWidget();
    return qobject_cast<QLineEdit*>(fw) || qobject_cast<QPlainTextEdit*>(fw) || qobject_cast<QTextEdit*>(fw);
}

void MainWindow::onSwitchToRecordMode() {
    if (m_currentLayout != WorkspaceLayout::Conversation) return;
    if (!confirmLeaveActiveWork(tr("switch to Record"))) return;
    if (!saveDirtyCurrentSession(true)) return;

    if (m_convController && m_convController->isTakeOpen()) {
        m_convController->closeTake();
    }

    int targetIdx = -1;
    if (!m_currentSession.lastRecordTakeId.isEmpty()) {
        targetIdx = m_currentSession.indexOfTakeId(m_currentSession.lastRecordTakeId);
    }
    if (targetIdx < 0) {
        for (int i = 0; i < m_currentSession.takes.size(); ++i) {
            if (!m_sessionManager->isConversationTake(m_currentSession.takes[i])) {
                targetIdx = i;
                break;
            }
        }
    }
    if (targetIdx >= 0) {
        m_currentSession.currentTakeIndex = targetIdx;
        updateTakesUi();
        loadCurrentSessionData();
    }
    setWorkspaceLayout(static_cast<WorkspaceLayout>(qBound(0, m_prefs.recordLayoutIndex, 2)));
}

void MainWindow::onOpenConversationMode() {
    if (m_currentLayout == WorkspaceLayout::Conversation) return;
    if (!confirmLeaveActiveWork(tr("switch to Conversation"))) return;
    if (!saveDirtyCurrentSession(true)) return;

    // Remember current Record take
    if (auto *cur = m_currentSession.currentTake(); cur && !m_sessionManager->isConversationTake(*cur)) {
        m_currentSession.lastRecordTakeId = cur->id;
    }

    int convIdx = -1;
    if (!m_currentSession.lastConversationTakeId.isEmpty()) {
        convIdx = m_currentSession.indexOfTakeId(m_currentSession.lastConversationTakeId);
        if (convIdx >= 0 && !m_sessionManager->isConversationTake(m_currentSession.takes[convIdx])) {
            convIdx = -1;
        }
    }
    if (convIdx >= 0) {
        m_currentSession.currentTakeIndex = convIdx;
        updateTakesUi();
        openActiveConversationTake();
    } else {
        // Phase 5: Show quiet setup screen WITHOUT creating any take, directory, or socket!
        setWorkspaceLayout(WorkspaceLayout::Conversation);
        if (m_convWorkspace) m_convWorkspace->showSetupScreen(m_currentSession.language);
    }
}

QString MainWindow::ensureConversationTakeForAction() {
    if (m_convController && m_convController->isTakeOpen()) {
        return m_convController->takeId();
    }
    if (m_currentSession.id.isEmpty()) onNewSession();
    bool savedOk = false;
    auto nt = m_sessionManager->createConversationTake(m_currentSession, QString(), QString(), &savedOk);
    Q_UNUSED(savedOk);
    m_currentSession.lastConversationTakeId = nt.id;
    updateTakesUi();
    openActiveConversationTake();
    return nt.takeUuid.isEmpty() ? nt.id : nt.takeUuid;
}

void MainWindow::onNewConversationTake() {
    if (m_currentSession.id.isEmpty()) onNewSession();
    bool savedOk = false;
    auto nt = m_sessionManager->createConversationTake(m_currentSession, QString(), QString(), &savedOk);
    Q_UNUSED(savedOk);
    m_currentSession.lastConversationTakeId = nt.id;
    updateTakesUi();
    openActiveConversationTake();
}

void MainWindow::onContinueInNewConversationTake(const QString &feedbackId, const QString &cueId) {
    if (!confirmLeaveActiveWork(tr("start a new conversation take"))) return;
    QString parentId = m_convController ? m_convController->takeId() : QString();
    QString label = feedbackId.isEmpty() ? QString() : tr("Retry (%1)").arg(cueId);
    auto newTake = m_sessionManager->createConversationTake(m_currentSession, label, parentId);
    m_currentSession.lastConversationTakeId = newTake.id;
    if (!feedbackId.isEmpty() && m_convController && m_convController->timeline()) {
        m_convController->timeline()->setFeedbackRetryTake(feedbackId, newTake.takeUuid);
        if (m_convController->writer()) m_convController->timeline()->persistToWriter(m_convController->writer());
    }
    updateTakesUi();
    openActiveConversationTake();
    statusBar()->showMessage(tr("Created linked take '%1'. Original take remains untouched.").arg(newTake.name), 4000);
}

void MainWindow::openActiveConversationTake() {
    auto *take = m_currentSession.currentTake();
    if (!take || !m_sessionManager->isConversationTake(*take)) return;
    QString sessDir = m_sessionManager->sessionDirectory(m_currentSession.id);
    QString takeDir = m_sessionManager->getConversationDirectory(m_currentSession.id, take->conversationRef);
    if (takeDir.isEmpty()) return;

    m_convController->openTake(sessDir, takeDir, m_currentSession.id,
                               take->takeUuid.isEmpty() ? take->id : take->takeUuid,
                               m_currentSession.threadId, take->name, true);
    m_openRouterClient->setTrackWriter(m_convController->writer());
    m_currentSession.lastConversationTakeId = take->id;
    setWorkspaceLayout(WorkspaceLayout::Conversation);
    if (m_convWorkspace) m_convWorkspace->reloadCurrentTake();
}

void MainWindow::onLoadOfflineDemo() {
    if (!confirmLeaveActiveWork(tr("load the offline demo")) || !saveDirtyCurrentSession(true)) return;
    // Phase 5: Always open an ISOLATED sample session so user's current session is untouched!
    m_currentSession = m_sessionManager->createNewSession(tr("Offline Demo Sample"), QStringLiteral("de"));
    m_currentAudioPcm.clear();
    m_notesDirty = false;
    m_titleDirty = false;
    updateSessionList();
    onNewConversationTake();

    QString sessDir = m_sessionManager->sessionDirectory(m_currentSession.id);
    QString tmpFixture = sessDir + "/.demo_fixture_tmp";
    OratoV2::SecurityUtils::ensurePrivateDir(tmpFixture);

    const int micRate = 48000, replyRate = 24000, durSec = 60, peak = 6000;
    QByteArray micPcm(micRate * durSec * 2, 0);
    int16_t *mp = reinterpret_cast<int16_t*>(micPcm.data());
    auto fillTone = [](int16_t *dst, int rate, int startMs, int endMs, int hz, int amp) {
        const qint64 i0 = static_cast<qint64>(startMs) * rate / 1000;
        const qint64 count = static_cast<qint64>(endMs - startMs) * rate / 1000;
        constexpr double tau = 6.28318530717958647692;
        for (qint64 i = 0; i < count; ++i) {
            dst[i0 + i] = static_cast<int16_t>(std::lrint(amp * std::sin(tau * hz * i / rate)));
        }
    };
    fillTone(mp, micRate, 42100, 45600, 440, peak);
    fillTone(mp, micRate, 47000, 47800, 550, peak);

    QByteArray replyPcm(replyRate * 2080 / 1000 * 2, 0);
    int16_t *rp = reinterpret_cast<int16_t*>(replyPcm.data());
    fillTone(rp, replyRate, 0, 1900, 880, peak);
    fillTone(rp, replyRate, 1900, 2080, 1320, peak);

    QString micPath = tmpFixture + "/mic.wav";
    QString recPath = tmpFixture + "/received.wav";
    QString scenPath = tmpFixture + "/scenario.json";
    OratoV2::writeLosslessWavFile(micPath, micPcm, {micRate, 1, "pcm_s16le", 2});
    OratoV2::writeLosslessWavFile(recPath, replyPcm, {replyRate, 1, "pcm_s16le", 2});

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
    OratoV2::SecurityUtils::writeFileAtomic(scenPath, QJsonDocument(scenario).toJson(), true);

    QString err;
    if (m_convController->loadSyntheticOverlapFixture(micPath, recPath, scenPath, &err)) {
        m_convController->addLocalNote(QStringLiteral("Ask why 'bin' goes last in this sentence."), 42'100'000, QStringLiteral("me-017"));
        m_convWorkspace->reloadCurrentTake();
        statusBar()->showMessage(tr("Loaded 60s offline overlap demo in sample session."), 6000);
    } else {
        QMessageBox::warning(this, tr("Demo Load Failed"), err);
    }
    QDir(tmpFixture).removeRecursively();
}

void MainWindow::onExportConversation() {
    if (!m_convController || !m_convController->isTakeOpen()) return;
    OratoV2::ExportDialog dlg(m_convController, this);
    if (dlg.exec() != QDialog::Accepted) return;

    auto opt = dlg.options();
    QString dest = dlg.destinationPath();
    const QString sessDir = m_convController->sessionDirectory();
    const QString takeDir = m_convController->takeDirectory();
    const QString noteMd = m_currentSession.noteMarkdown;
    const QString title = m_currentSession.title;

    // Phase 7: Run export off the GUI thread with cancelable progress dialog!
    auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
    auto *pd = new QProgressDialog(tr("Exporting archive…"), tr("Cancel"), 0, 100, this);
    pd->setWindowModality(Qt::WindowModal);
    pd->setMinimumDuration(0);
    pd->setAttribute(Qt::WA_DeleteOnClose, false);
    QPointer<QProgressDialog> safePd(pd);
    QPointer<MainWindow> safeSelf(this);
    connect(pd, &QProgressDialog::canceled, this, [cancelFlag]() { cancelFlag->store(true); });

    QThread *worker = QThread::create([safeSelf, opt, dest, sessDir, takeDir, noteMd, title, cancelFlag, safePd]() mutable {
        opt.cancelFlag = cancelFlag.get();
        opt.progressCb = [safePd](int pct, const QString &stage) {
            if (!safePd) return;
            QMetaObject::invokeMethod(safePd.data(), [safePd, pct, stage]() {
                if (!safePd) return;
                safePd->setValue(pct);
                safePd->setLabelText(stage);
            }, Qt::QueuedConnection);
        };
        OratoV2::ExportResult res;
        if (opt.level == OratoV2::ExportLevel::ThreadOnly) {
            res = OratoV2::SessionExporter::exportThreadOnly(sessDir, dest, title, opt.includePrivateLocalNotes, opt.redactLiterals);
        } else {
            res = OratoV2::SessionExporter::exportTake(sessDir, takeDir, noteMd, dest, opt);
        }
        if (safeSelf) {
            QMetaObject::invokeMethod(safeSelf.data(), [safeSelf, safePd, res]() {
                if (safePd) {
                    safePd->hide();
                    safePd->deleteLater();
                }
                if (!safeSelf) return;
                if (res.ok) {
                    QMessageBox::information(safeSelf.data(), tr("Export Complete"),
                                             tr("Exported %1 file(s) to:\n%2").arg(res.writtenFiles.size()).arg(res.outputPath));
                } else {
                    QMessageBox::warning(safeSelf.data(), tr("Export Failed"), res.errorMessage);
                }
            }, Qt::QueuedConnection);
        }
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void MainWindow::onImportConversationArchive() {
    QString path = QFileDialog::getExistingDirectory(this, tr("Select Exported Archive Directory (or Cancel for .zip)"));
    if (path.isEmpty()) {
        path = QFileDialog::getOpenFileName(this, tr("Select ZIP64 Archive"), QString(), tr("ZIP Archive (*.zip)"));
    }
    if (path.isEmpty()) return;

    const QString rootDir = m_sessionManager->sessionsRootDirectory();
    const QString prefix = tr("[Imported]");
    auto *pd = new QProgressDialog(tr("Importing archive…"), QString(), 0, 0, this);
    pd->setWindowModality(Qt::WindowModal);
    pd->setCancelButton(nullptr);
    pd->show();
    QPointer<QProgressDialog> safePd(pd);
    QPointer<MainWindow> safeSelf(this);

    QThread *worker = QThread::create([safeSelf, path, rootDir, prefix, safePd]() {
        auto res = OratoV2::SessionImporter::importArchive(path, rootDir, prefix);
        if (safeSelf) {
            QMetaObject::invokeMethod(safeSelf.data(), [safeSelf, safePd, res]() {
                if (safePd) {
                    safePd->hide();
                    safePd->deleteLater();
                }
                if (!safeSelf) return;
                if (res.ok) {
                    safeSelf->updateSessionList();
                    QMessageBox::information(safeSelf.data(), tr("Import Complete"),
                                             tr("Imported offline under new ID '%1' (%2 file(s) verified).\nSpending ledger was NOT modified.")
                                                 .arg(res.importedSessionId).arg(res.verifiedFiles.size()));
                } else {
                    QMessageBox::warning(safeSelf.data(), tr("Import Rejected"), res.errorMessage);
                }
            }, Qt::QueuedConnection);
        }
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}
