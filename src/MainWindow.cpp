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
#include <cmath>
#include "widgets/ModelManagerDialog.h"
#include "widgets/ConfigDialog.h"
#include "widgets/SessionItemDelegate.h"
#include "widgets/FlowLayout.h"
#include "widgets/ConversationDialogs.h"
#include "conversation/SessionExporter.h"
#include "conversation/SecurityUtils.h"

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent) {
    setWindowTitle(tr("Orato — Speech & Pronunciation Studio"));
    setWindowIcon(QIcon(":/icons/orato.png"));
    resize(1320, 880);
    setMinimumSize(780, 520);

    // Modern clean dark theme with high contrast and legible typography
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
        "QComboBox { background-color: #1a1c23; border: 1px solid #333846; border-radius: 5px; padding: 4px 10px; color: #f8fafc; min-height: 24px; font-size: 12px; }"
        "QComboBox::drop-down { border: none; width: 20px; }"
        "QComboBox QAbstractItemView { background-color: #1a1c23; color: #f8fafc; selection-background-color: #4338ca; border: 1px solid #333846; }"
        "QLineEdit { background-color: #1a1c23; border: 1px solid #333846; border-radius: 5px; padding: 6px 10px; color: #f8fafc; font-size: 12px; }"
        "QLineEdit:focus { border-color: #6366f1; background-color: #20232c; }"
        "QSlider::groove:horizontal { height: 5px; background: #272a34; border-radius: 2px; }"
        "QSlider::sub-page:horizontal { background: #4f46e5; border-radius: 2px; }"
        "QSlider::handle:horizontal { background: #818cf8; width: 14px; margin-top: -5px; margin-bottom: -5px; border-radius: 7px; }"
        "QTabWidget::pane { border: 1px solid #272a34; background-color: #14161c; border-radius: 6px; }"
        "QTabBar::tab { background: #1a1c23; color: #94a3b8; padding: 8px 16px; border-top-left-radius: 5px; border-top-right-radius: 5px; margin-right: 3px; font-weight: 600; font-size: 12px; }"
        "QTabBar::tab:selected { background: #14161c; color: #818cf8; border: 1px solid #272a34; border-bottom: none; }"
        "QTabBar::tab:hover:!selected { background: #222631; color: #e2e8f0; }"
        "QListWidget { background-color: #14161c; border: 1px solid #272a34; border-radius: 6px; outline: none; }"
        "QListWidget::item { padding: 9px; border-bottom: 1px solid #1e2129; border-radius: 4px; margin: 1px 2px; }"
        "QListWidget::item:selected { background-color: #262a36; color: #818cf8; }"
        "QListWidget::item:hover:!selected { background-color: #1a1c23; }"
        "QStatusBar { background-color: #14161c; color: #94a3b8; border-top: 1px solid #20232b; font-size: 11px; }"
    );

    // Core managers
    m_recorder = new AudioRecorder(this);
    m_player = new AudioPlayer(this);
    m_whisper = new WhisperEngine(this);
    m_modelManager = new ModelManager(this);
    m_tts = new PocketTTSEngine(this);
    m_sessionManager = new SessionManager(this);

    setupConversationSubsystem();
    setupUi();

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

    // Background Model Preloading (Zero Cold Start)
    QString defaultModelPath;
    for (const auto &p : m_modelManager->presetModels()) {
        if (m_modelManager->isModelInstalled(p.id)) {
            defaultModelPath = m_modelManager->getModelPath(p.id);
            break;
        }
    }
    if (defaultModelPath.isEmpty()) {
        auto models = m_modelManager->installedModels();
        if (!models.isEmpty()) {
            defaultModelPath = models.first().filePath;
        }
    }
    if (!defaultModelPath.isEmpty()) {
        m_whisper->preloadModel(defaultModelPath);
    }

    // Load initial session
    auto sessions = m_sessionManager->listSessions();
    if (!sessions.isEmpty()) {
        m_sessionListWidget->setCurrentRow(0);
    } else {
        onNewSession();
    }

    statusBar()->showMessage(tr("Ready. Whisper & Pocket TTS preloaded."));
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
    studioLayout->setContentsMargins(6, 4, 4, 4);
    studioLayout->setSpacing(6);

    // Top Bar (Recording + STT controls)
    m_topBarWidget = new QWidget(m_studioWidget);
    setupTopBar(m_topBarWidget);
    studioLayout->addWidget(m_topBarWidget);

    // Waveform Timeline Area
    m_legacyWaveformContainer = new QWidget(m_studioWidget);
    setupWaveformArea(m_legacyWaveformContainer);
    studioLayout->addWidget(m_legacyWaveformContainer);

    // Workspace Area: Stacked widget containing Splitter mode (Note + Transcript) or Tabs mode
    m_workspaceStack = new QStackedWidget(m_studioWidget);

    // Sub-components: Note Editor & Sentence List
    m_noteEditor = new MarkdownNoteEditor(this);
    connect(m_noteEditor, &MarkdownNoteEditor::textChanged, this, [this]() {
        m_currentSession.noteMarkdown = m_noteEditor->markdownText();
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
        m_waveformWidget->setSegments(m_currentSession.segments);
    });

    // Page 0: Resizable Workspace Splitter (for Stacked Note-over-Transcript or Side-by-Side)
    m_workspaceSplitter = new QSplitter(Qt::Vertical, m_workspaceStack);
    m_workspaceSplitter->addWidget(m_noteEditor);
    m_workspaceSplitter->addWidget(m_sentenceListView);
    m_workspaceSplitter->setStretchFactor(0, 1);
    m_workspaceSplitter->setStretchFactor(1, 1);
    m_workspaceStack->addWidget(m_workspaceSplitter);

    // Page 1: Tabbed Widget (Sentences, Notes, TTS Studio, Models)
    m_tabWidget = new QTabWidget(m_workspaceStack);

    auto *ttsTabWidget = new QWidget(this);
    setupTtsStudioTab(ttsTabWidget);
    m_tabWidget->addTab(ttsTabWidget, QIcon(":/icons/volume.svg"), tr("TTS Studio"));

    auto *modelTabWidget = new QWidget(this);
    setupModelManagerTab(modelTabWidget);
    m_tabWidget->addTab(modelTabWidget, QIcon(":/icons/cpu.svg"), tr("Whisper Models"));

    m_workspaceStack->addWidget(m_tabWidget);

    // Page 2: V2 Conversation Workspace (Chat / Audio / Split + persistent Stop/Budget controls)
    m_convWorkspace = new OratoV2::ConversationWorkspaceWidget(m_convController, m_workspaceStack);
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::loadDemoRequested, this, &MainWindow::onLoadOfflineDemo);
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::exportRequested, this, &MainWindow::onExportConversation);
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::importArchiveRequested, this, &MainWindow::onImportConversationArchive);
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::continueInNewTakeRequested, this, [this]() {
        onContinueInNewConversationTake();
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::recordRetryRequested, this, [this](const QString &fid, const QString &cid) {
        onContinueInNewConversationTake(fid, cid);
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::settingsRequested, this, [this]() {
        ConfigDialog dlg(m_whisper, m_modelManager, m_tts, m_player, m_sidebarOnRight, this, m_convController);
        dlg.openConversationTab();
        dlg.exec();
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::askAiSendRequested, this,
            [this](const QString &draft, const QList<QPair<QString, QString>> &ctx,
                   const QStringList &ctxIds, const QString &model, int maxTokens) {
        if (!m_convController || !m_openRouterClient) return;
        QString msgId = OratoV2::newId("ask");
        // Append learner typed message first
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
        if (!m_openRouterClient->sendStreamingChat(m_convController->runGeneration(), req, key, &err)) {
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
        if (!m_openRouterClient->sendFeedbackReview(m_convController->runGeneration(), req, key, &err)) {
            QMessageBox::warning(this, tr("Review Blocked"), err);
        }
    });
    connect(m_convWorkspace, &OratoV2::ConversationWorkspaceWidget::syntheticExampleRequested, this,
            [this](const QString &feedbackId, const QString &text) {
        if (!m_tts || text.trimmed().isEmpty()) return;
        m_pendingConvTtsFeedbackId = feedbackId;
        QString outDir = m_sessionManager->getTtsDirectory(m_currentSession.id);
        QDir().mkpath(outDir);
        QString outPath = QString("%1/synthetic_%2.wav").arg(outDir, feedbackId);
        if (QFile::exists(outPath)) {
            m_player->setSource(outPath);
            m_player->play();
            statusBar()->showMessage(tr("Playing Synthetic Pocket TTS example (NOT original recording)."), 4000);
            return;
        }
        m_requestingTtsSentenceId = -1;
        m_tts->generateSpeech(text, outPath, m_currentSession.language, m_tts->defaultVoiceForLanguage(m_currentSession.language));
    });
    m_workspaceStack->addWidget(m_convWorkspace);

    studioLayout->addWidget(m_workspaceStack, 1);

    m_mainSplitter->addWidget(m_studioWidget);

    // Default splitter proportions (Sidebar: 300px, Studio: 1020px)
    m_mainSplitter->setSizes({300, 1020});

    mainLayout->addWidget(m_mainSplitter);

    connect(m_mainSplitter, &QSplitter::splitterMoved, this, [this]() {
        if (m_flowContainer) {
            m_flowContainer->updateGeometry();
        }
        if (m_topBarWidget) {
            m_topBarWidget->updateGeometry();
            if (m_topBarWidget->parentWidget() && m_topBarWidget->parentWidget()->layout()) {
                m_topBarWidget->parentWidget()->layout()->activate();
            }
        }
        m_sessionListWidget->doItemsLayout();
    });

    // Connect core recorder signals
    connect(m_recorder, &AudioRecorder::durationChanged, this, &MainWindow::onRecordingDurationChanged);
    connect(m_recorder, &AudioRecorder::levelChanged, m_levelMeter, &AudioLevelMeter::setLevels);
    connect(m_recorder, &AudioRecorder::recordingFinished, this, &MainWindow::onRecordingFinished);
    connect(m_recorder, &AudioRecorder::liveAudioUpdated, this, [this](const std::vector<float> &liveSamples, qint64 durMs) {
        m_currentAudioPcm = liveSamples;
        m_waveformWidget->setLiveAudioData(liveSamples, durMs);
        m_recordingTimeLabel->setText(formatTime(durMs));
    });

    // Connect core player signals
    connect(m_player, &AudioPlayer::positionChanged, this, &MainWindow::onPlaybackPositionChanged);
    connect(m_player, &AudioPlayer::durationChanged, this, &MainWindow::onPlaybackDurationChanged);
    connect(m_player, &AudioPlayer::playbackStateChanged, this, &MainWindow::onPlaybackStateChanged);

    // Connect Whisper signals
    connect(m_whisper, &WhisperEngine::transcriptionStarted, this, &MainWindow::onWhisperStarted);
    connect(m_whisper, &WhisperEngine::progress, this, &MainWindow::onWhisperProgress);
    connect(m_whisper, &WhisperEngine::segmentDiscovered, this, &MainWindow::onWhisperSegmentDiscovered);
    connect(m_whisper, &WhisperEngine::transcriptionCompleted, this, &MainWindow::onWhisperCompleted);
    connect(m_whisper, &WhisperEngine::transcriptionFailed, this, &MainWindow::onWhisperFailed);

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
    auto *mainLayout = new QVBoxLayout(container);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(6);

    // =========================================================================
    // Line 1: Studio Session & Takes Master Bar
    // =========================================================================
    auto *line1Widget = new QWidget(container);
    auto *line1Layout = new QHBoxLayout(line1Widget);
    line1Layout->setContentsMargins(0, 0, 0, 0);
    line1Layout->setSpacing(8);

    // Sidebar toggle button
    m_sidebarToggleBtn = new QPushButton(line1Widget);
    m_sidebarToggleBtn->setIcon(QIcon(":/icons/sidebar.svg"));
    m_sidebarToggleBtn->setToolTip(tr("Toggle Left Sidebar [Ctrl+B]"));
    m_sidebarToggleBtn->setFixedSize(28, 28);
    connect(m_sidebarToggleBtn, &QPushButton::clicked, this, &MainWindow::onSidebarToggle);
    line1Layout->addWidget(m_sidebarToggleBtn);

    // Prominent full Session Title editor
    m_topSessionTitleEdit = new QLineEdit(line1Widget);
    m_topSessionTitleEdit->setPlaceholderText(tr("Untitled Session"));
    m_topSessionTitleEdit->setStyleSheet(
        "QLineEdit { background: #161822; border: 1px solid #2b3044; border-radius: 6px; padding: 4px 10px; "
        "font-size: 13px; font-weight: 700; color: #f8fafc; min-width: 140px; } "
        "QLineEdit:focus { border-color: #6366f1; background: #1d2130; }"
    );
    m_topSessionTitleEdit->setToolTip(tr("Current session name. Click to edit."));
    connect(m_topSessionTitleEdit, &QLineEdit::textEdited, this, [this](const QString &t) {
        m_currentSession.title = t;
        if (m_sessionTitleEdit && m_sessionTitleEdit->text() != t) {
            m_sessionTitleEdit->setText(t);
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
    line1Layout->addWidget(m_topSessionTitleEdit, 1);

    // Date Badge
    m_sessionDateBadge = new QLabel(line1Widget);
    m_sessionDateBadge->setStyleSheet(
        "background: #181b26; color: #94a3b8; border: 1px solid #282d40; border-radius: 5px; padding: 3px 8px; font-size: 11px;"
    );
    line1Layout->addWidget(m_sessionDateBadge);

    // Takes Studio Hub (Moved UP from waveform area)
    auto *takesCard = new QWidget(line1Widget);
    takesCard->setStyleSheet(
        "QWidget#takesCard { background: #181b26; border: 1px solid #2b3248; border-radius: 6px; }"
    );
    takesCard->setObjectName("takesCard");
    auto *takesLay = new QHBoxLayout(takesCard);
    takesLay->setContentsMargins(6, 2, 6, 2);
    takesLay->setSpacing(5);

    auto *takesLbl = new QLabel(tr("Take:"), takesCard);
    takesLbl->setStyleSheet("font-size: 11px; font-weight: 600; color: #818cf8;");
    takesLay->addWidget(takesLbl);

    m_takeCombo = new QComboBox(takesCard);
    m_takeCombo->setMinimumWidth(105);
    m_takeCombo->setMaximumWidth(155);
    m_takeCombo->setToolTip(tr("Active Take"));
    connect(m_takeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onTakeSelected);
    takesLay->addWidget(m_takeCombo);

    m_newTakeBtn = new QPushButton(tr("+ Take"), takesCard);
    m_newTakeBtn->setIcon(QIcon(":/icons/plus.svg"));
    m_newTakeBtn->setStyleSheet(
        "QPushButton { background-color: #059669; color: white; font-weight: 600; padding: 3px 8px; font-size: 11px; border-radius: 4px; } "
        "QPushButton:hover { background-color: #10b981; }"
    );
    m_newTakeBtn->setToolTip(tr("Create a new take for this session"));
    connect(m_newTakeBtn, &QPushButton::clicked, this, &MainWindow::onNewTakeClicked);
    takesLay->addWidget(m_newTakeBtn);

    m_deleteTakeBtn = new QPushButton(takesCard);
    m_deleteTakeBtn->setIcon(QIcon(":/icons/trash-2.svg"));
    m_deleteTakeBtn->setToolTip(tr("Delete current take"));
    m_deleteTakeBtn->setFixedSize(26, 24);
    connect(m_deleteTakeBtn, &QPushButton::clicked, this, &MainWindow::onDeleteTakeClicked);
    takesLay->addWidget(m_deleteTakeBtn);

    m_sessionTakeBadge = new QLabel(takesCard);
    m_sessionTakeBadge->setStyleSheet(
        "background: #232738; color: #a5b4fc; border: 1px solid #373e59; border-radius: 4px; padding: 2px 6px; font-size: 11px; font-weight: 600;"
    );
    takesLay->addWidget(m_sessionTakeBadge);
    line1Layout->addWidget(takesCard);

    // Layout Switchers Pill
    auto *layoutCard = new QWidget(line1Widget);
    layoutCard->setStyleSheet("QWidget#layoutCard { background: #181b26; border: 1px solid #2b3248; border-radius: 6px; }");
    layoutCard->setObjectName("layoutCard");
    auto *layoutLay = new QHBoxLayout(layoutCard);
    layoutLay->setContentsMargins(5, 2, 5, 2);
    layoutLay->setSpacing(3);

    auto *layoutLbl = new QLabel(tr("View:"), layoutCard);
    layoutLbl->setStyleSheet("font-size: 11px; color: #94a3b8;");
    layoutLay->addWidget(layoutLbl);

    m_layoutSplitVBtn = new QPushButton(layoutCard);
    m_layoutSplitVBtn->setIcon(QIcon(":/icons/layout-split-v.svg"));
    m_layoutSplitVBtn->setToolTip(tr("Stacked View (Notes top, Transcript bottom)"));
    m_layoutSplitVBtn->setFixedSize(26, 24);
    connect(m_layoutSplitVBtn, &QPushButton::clicked, this, [this]() {
        setWorkspaceLayout(WorkspaceLayout::StackedSplit);
    });
    layoutLay->addWidget(m_layoutSplitVBtn);

    m_layoutSplitHBtn = new QPushButton(layoutCard);
    m_layoutSplitHBtn->setIcon(QIcon(":/icons/layout-split-h.svg"));
    m_layoutSplitHBtn->setToolTip(tr("Side-by-Side View (Notes left, Transcript right)"));
    m_layoutSplitHBtn->setFixedSize(26, 24);
    connect(m_layoutSplitHBtn, &QPushButton::clicked, this, [this]() {
        setWorkspaceLayout(WorkspaceLayout::SideSplit);
    });
    layoutLay->addWidget(m_layoutSplitHBtn);

    m_layoutTabsBtn = new QPushButton(layoutCard);
    m_layoutTabsBtn->setIcon(QIcon(":/icons/layout-tabs.svg"));
    m_layoutTabsBtn->setToolTip(tr("Tabs View (Notes, Sentences, TTS Studio, Models)"));
    m_layoutTabsBtn->setFixedSize(26, 24);
    connect(m_layoutTabsBtn, &QPushButton::clicked, this, [this]() {
        setWorkspaceLayout(WorkspaceLayout::Tabbed);
    });
    layoutLay->addWidget(m_layoutTabsBtn);
    line1Layout->addWidget(layoutCard);

    // Studio Tools Pill
    auto *toolsCard = new QWidget(line1Widget);
    toolsCard->setStyleSheet("QWidget#toolsCard { background: #181b26; border: 1px solid #2b3248; border-radius: 6px; }");
    toolsCard->setObjectName("toolsCard");
    auto *toolsLay = new QHBoxLayout(toolsCard);
    toolsLay->setContentsMargins(5, 2, 5, 2);
    toolsLay->setSpacing(4);

    m_manageModelsBtn = new QPushButton(tr("Models"), toolsCard);
    m_manageModelsBtn->setIcon(QIcon(":/icons/cpu.svg"));
    m_manageModelsBtn->setToolTip(tr("Open Whisper Models Manager (Download presets, import & delete models)"));
    m_manageModelsBtn->setStyleSheet("padding: 3px 8px; font-size: 11px; min-height: 24px;");
    connect(m_manageModelsBtn, &QPushButton::clicked, this, &MainWindow::onOpenModelManager);
    toolsLay->addWidget(m_manageModelsBtn);

    m_configBtn = new QPushButton(tr("Config"), toolsCard);
    m_configBtn->setIcon(QIcon(":/icons/settings.svg"));
    m_configBtn->setToolTip(tr("Configure Whisper STT, Pocket TTS, threads & dock position"));
    m_configBtn->setStyleSheet("padding: 3px 8px; font-size: 11px; min-height: 24px;");
    connect(m_configBtn, &QPushButton::clicked, this, &MainWindow::onOpenConfigDialog);
    toolsLay->addWidget(m_configBtn);

    m_ttsStudioBtn = new QPushButton(tr("TTS"), toolsCard);
    m_ttsStudioBtn->setIcon(QIcon(":/icons/volume.svg"));
    m_ttsStudioBtn->setToolTip(tr("Open Pocket TTS Speech Synthesis Studio"));
    m_ttsStudioBtn->setStyleSheet("padding: 3px 8px; font-size: 11px; min-height: 24px;");
    connect(m_ttsStudioBtn, &QPushButton::clicked, this, &MainWindow::onOpenTtsStudio);
    toolsLay->addWidget(m_ttsStudioBtn);

    m_conversationModeBtn = new QPushButton(tr("Conversation"), toolsCard);
    m_conversationModeBtn->setToolTip(tr("Open V2 Conversation mode (Chat / Audio / Split, offline-first, budget controls)"));
    m_conversationModeBtn->setStyleSheet("background-color: #0f766e; color: white; font-weight: 700; padding: 3px 10px; font-size: 11px; min-height: 24px; border-radius: 4px;");
    connect(m_conversationModeBtn, &QPushButton::clicked, this, &MainWindow::onOpenConversationMode);
    toolsLay->addWidget(m_conversationModeBtn);

    line1Layout->addWidget(toolsCard);

    mainLayout->addWidget(line1Widget);

    // =========================================================================
    // Line 2: Audio Recording & AI Transcription Studio Console (FlowLayout)
    // Consists of 2 unified, unbreakable studio consoles:
    // 1) Audio Recording Transport Console
    // 2) Whisper AI Transcription Console (Model + Language + Transcribe Button locked together)
    // Fits side-by-side on Line 2 in normal/fullscreen (2 lines total),
    // and wraps cleanly as whole cards into Line 3 only if the window is very narrow.
    // =========================================================================
    m_flowContainer = new QWidget(container);
    m_flowContainer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    m_flowContainer->installEventFilter(this);
    auto *flowLayout = new FlowLayout(m_flowContainer, 0, 8, 6);

    // -------------------------------------------------------------------------
    // Card 1: Audio Recording Transport Console
    // -------------------------------------------------------------------------
    auto *recordCard = new QWidget(m_flowContainer);
    recordCard->setStyleSheet(
        "QWidget#recordCard { background: #161924; border: 1px solid #293046; border-radius: 7px; }"
    );
    recordCard->setObjectName("recordCard");
    auto *recLay = new QHBoxLayout(recordCard);
    recLay->setContentsMargins(8, 4, 8, 4);
    recLay->setSpacing(6);

    // Audio Input device
    auto *inputLbl = new QLabel(tr("Input:"), recordCard);
    inputLbl->setStyleSheet("font-size: 11px; color: #94a3b8; font-weight: 500;");
    recLay->addWidget(inputLbl);

    m_inputDeviceCombo = new QComboBox(recordCard);
    m_inputDeviceCombo->setMinimumWidth(95);
    m_inputDeviceCombo->setMaximumWidth(145);
    connect(m_inputDeviceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onAudioInputDeviceChanged);
    recLay->addWidget(m_inputDeviceCombo);

    auto *refreshDevBtn = new QPushButton(recordCard);
    refreshDevBtn->setIcon(QIcon(":/icons/refresh-cw.svg"));
    refreshDevBtn->setToolTip(tr("Refresh Audio Devices"));
    refreshDevBtn->setFixedSize(26, 26);
    connect(refreshDevBtn, &QPushButton::clicked, this, &MainWindow::refreshAudioDevices);
    recLay->addWidget(refreshDevBtn);

    // Divider
    auto *sep1 = new QFrame(recordCard);
    sep1->setFrameShape(QFrame::VLine);
    sep1->setFrameShadow(QFrame::Sunken);
    sep1->setStyleSheet("color: #2b3348;");
    recLay->addWidget(sep1);

    // Transport buttons
    m_recordBtn = new QPushButton(tr("Record"), recordCard);
    m_recordBtn->setIcon(QIcon(":/icons/record.svg"));
    m_recordBtn->setStyleSheet(
        "QPushButton { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #dc2626, stop:1 #b91c1c); "
        "color: white; font-weight: 700; font-size: 11px; padding: 4px 10px; min-height: 24px; border-radius: 4px; } "
        "QPushButton:hover { background: #ef4444; }"
    );
    m_recordBtn->setToolTip(tr("Record a fresh take (replaces previous audio)"));
    connect(m_recordBtn, &QPushButton::clicked, this, &MainWindow::onRecordToggle);
    recLay->addWidget(m_recordBtn);

    m_recordAppendBtn = new QPushButton(tr("Append"), recordCard);
    m_recordAppendBtn->setIcon(QIcon(":/icons/mic-plus.svg"));
    m_recordAppendBtn->setStyleSheet(
        "QPushButton { background: #991b1b; color: white; font-weight: 600; font-size: 11px; padding: 4px 8px; min-height: 24px; border-radius: 4px; } "
        "QPushButton:hover { background: #b91c1c; }"
    );
    m_recordAppendBtn->setToolTip(tr("Record additional sentences/paragraphs to existing session audio"));
    connect(m_recordAppendBtn, &QPushButton::clicked, this, &MainWindow::onRecordAppendToggle);
    recLay->addWidget(m_recordAppendBtn);

    m_retakeBtn = new QPushButton(tr("Retake"), recordCard);
    m_retakeBtn->setIcon(QIcon(":/icons/rotate-ccw.svg"));
    m_retakeBtn->setText(tr("Retake"));
    m_retakeBtn->setStyleSheet(
        "QPushButton { background: #1f2433; color: #cbd5e1; border: 1px solid #333c54; padding: 4px 8px; font-size: 11px; min-height: 24px; border-radius: 4px; } "
        "QPushButton:hover { background: #282f44; color: white; }"
    );
    m_retakeBtn->setToolTip(tr("Clear existing recording and prepare for a fresh take"));
    connect(m_retakeBtn, &QPushButton::clicked, this, &MainWindow::onRetake);
    recLay->addWidget(m_retakeBtn);

    m_pauseBtn = new QPushButton(recordCard);
    m_pauseBtn->setIcon(QIcon(":/icons/pause.svg"));
    m_pauseBtn->setToolTip(tr("Pause / Resume recording"));
    m_pauseBtn->setEnabled(false);
    m_pauseBtn->setFixedSize(26, 26);
    connect(m_pauseBtn, &QPushButton::clicked, this, &MainWindow::onPauseToggle);
    recLay->addWidget(m_pauseBtn);

    // Divider
    auto *sep2 = new QFrame(recordCard);
    sep2->setFrameShape(QFrame::VLine);
    sep2->setFrameShadow(QFrame::Sunken);
    sep2->setStyleSheet("color: #2b3348;");
    recLay->addWidget(sep2);

    // Time Clock
    m_recordingTimeLabel = new QLabel("00:00.0", recordCard);
    m_recordingTimeLabel->setStyleSheet(
        "background: #1c1114; border: 1px solid #7f1d1d; border-radius: 4px; padding: 2px 7px; "
        "font-family: monospace; font-size: 12px; font-weight: bold; color: #f87171; min-width: 52px; text-align: center;"
    );
    recLay->addWidget(m_recordingTimeLabel);

    // Audio VU Level Meter
    m_levelMeter = new AudioLevelMeter(recordCard);
    m_levelMeter->setFixedWidth(42);
    m_levelMeter->setFixedHeight(18);
    recLay->addWidget(m_levelMeter);

    // Mic Gain Boost
    auto *gainLbl = new QLabel(tr("Gain:"), recordCard);
    gainLbl->setStyleSheet("font-size: 11px; color: #94a3b8;");
    recLay->addWidget(gainLbl);

    m_micGainSlider = new QSlider(Qt::Horizontal, recordCard);
    m_micGainSlider->setRange(10, 40);
    m_micGainSlider->setValue(static_cast<int>(m_recorder->inputGain() * 10.0f));
    m_micGainSlider->setFixedWidth(42);
    m_micGainSlider->setToolTip(tr("Microphone input boost (1.0x - 4.0x)"));
    m_gainValueLabel = new QLabel(QString("%1x").arg(m_recorder->inputGain(), 0, 'f', 1), recordCard);
    m_gainValueLabel->setStyleSheet("font-family: monospace; font-size: 11px; color: #a5b4fc; font-weight: 600;");
    connect(m_micGainSlider, &QSlider::valueChanged, this, [this](int val) {
        float gain = val / 10.0f;
        m_recorder->setInputGain(gain);
        m_gainValueLabel->setText(QString("%1x").arg(gain, 0, 'f', 1));
    });
    recLay->addWidget(m_micGainSlider);
    recLay->addWidget(m_gainValueLabel);

    flowLayout->addWidget(recordCard);

    // -------------------------------------------------------------------------
    // Card 2: Whisper AI Transcription Studio Console (COMPLETELY UNIFIED)
    // -------------------------------------------------------------------------
    auto *transCard = new QWidget(m_flowContainer);
    transCard->setStyleSheet(
        "QWidget#transCard { background: #171a2a; border: 1px solid #3730a3; border-radius: 7px; }"
    );
    transCard->setObjectName("transCard");
    auto *transLay = new QHBoxLayout(transCard);
    transLay->setContentsMargins(8, 4, 8, 4);
    transLay->setSpacing(6);

    auto *aiTitleLbl = new QLabel(tr("AI Transcribe"), transCard);
    aiTitleLbl->setStyleSheet("font-size: 11px; font-weight: 700; color: #a5b4fc; letter-spacing: 0.5px;");
    transLay->addWidget(aiTitleLbl);

    auto *sepTrans = new QFrame(transCard);
    sepTrans->setFrameShape(QFrame::VLine);
    sepTrans->setFrameShadow(QFrame::Sunken);
    sepTrans->setStyleSheet("color: #3730a3;");
    transLay->addWidget(sepTrans);

    auto *modelLbl = new QLabel(tr("Model:"), transCard);
    modelLbl->setStyleSheet("font-size: 11px; color: #94a3b8;");
    transLay->addWidget(modelLbl);

    m_modelCombo = new QComboBox(transCard);
    m_modelCombo->setMinimumWidth(110);
    m_modelCombo->setMaximumWidth(160);
    connect(m_modelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &MainWindow::onModelSelectionChanged);
    transLay->addWidget(m_modelCombo);

    m_addModelBtn = new QPushButton(transCard);
    m_addModelBtn->setIcon(QIcon(":/icons/folder-plus.svg"));
    m_addModelBtn->setToolTip(tr("Import Local Whisper Model (.bin / .gguf)"));
    m_addModelBtn->setFixedSize(26, 26);
    connect(m_addModelBtn, &QPushButton::clicked, this, &MainWindow::onAddCustomModelClicked);
    transLay->addWidget(m_addModelBtn);

    auto *langLbl = new QLabel(tr("Lang:"), transCard);
    langLbl->setStyleSheet("font-size: 11px; color: #94a3b8;");
    transLay->addWidget(langLbl);

    m_languageCombo = new QComboBox(transCard);
    m_languageCombo->addItem("German (de)", "de");
    m_languageCombo->addItem("English (en)", "en");
    m_languageCombo->addItem("Auto Detect", "auto");
    m_languageCombo->addItem("French (fr)", "fr");
    m_languageCombo->addItem("Spanish (es)", "es");
    m_languageCombo->addItem("Italian (it)", "it");
    m_languageCombo->setMinimumWidth(85);
    m_languageCombo->setMaximumWidth(120);
    connect(m_languageCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int idx) {
        QString lang = m_languageCombo->itemData(idx).toString();
        m_currentSession.language = lang;
        m_whisper->setLanguage(lang);
    });
    transLay->addWidget(m_languageCombo);

    m_transcribeBtn = new QPushButton(tr("Transcribe"), transCard);
    m_transcribeBtn->setIcon(QIcon(":/icons/zap.svg"));
    m_transcribeBtn->setStyleSheet(
        "QPushButton { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #6366f1, stop:1 #4f46e5); "
        "color: white; font-weight: 700; font-size: 11px; padding: 4px 14px; min-height: 24px; border-radius: 4px; } "
        "QPushButton:hover { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #818cf8, stop:1 #6366f1); }"
    );
    m_transcribeBtn->setToolTip(tr("Start AI transcription with Whisper"));
    connect(m_transcribeBtn, &QPushButton::clicked, this, &MainWindow::onTranscribeClicked);
    transLay->addWidget(m_transcribeBtn);

    flowLayout->addWidget(transCard);

    mainLayout->addWidget(m_flowContainer);

    // Transcribe Progress Bar
    m_transcribeProgress = new QProgressBar(container);
    m_transcribeProgress->setRange(0, 100);
    m_transcribeProgress->setValue(0);
    m_transcribeProgress->setFixedHeight(3);
    m_transcribeProgress->setTextVisible(false);
    m_transcribeProgress->setStyleSheet(
        "QProgressBar { background: #1a1c23; border: none; border-radius: 1px; }"
        "QProgressBar::chunk { background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #818cf8, stop:1 #34d399); border-radius: 1px; }"
    );
    m_transcribeProgress->hide();
    mainLayout->addWidget(m_transcribeProgress);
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
    ConfigDialog dlg(m_whisper, m_modelManager, m_tts, m_player, m_sidebarOnRight, this, m_convController);
    connect(&dlg, &ConfigDialog::sidebarDockSideChanged, this, [this](bool onRight) {
        if (onRight != m_sidebarOnRight) {
            onToggleSidebarDockSide();
        }
    });
    connect(&dlg, &ConfigDialog::openModelManagerRequested, this, &MainWindow::onOpenModelManager);
    if (dlg.exec() == QDialog::Accepted) {
        refreshModelList();
        statusBar()->showMessage(tr("Configuration applied successfully."), 3000);
    }
}

void MainWindow::onOpenTtsStudio() {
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

    m_layoutSplitVBtn->setStyleSheet(layout == WorkspaceLayout::StackedSplit
        ? "background-color: #4f46e5; border-color: #818cf8;" : "");
    m_layoutSplitHBtn->setStyleSheet(layout == WorkspaceLayout::SideSplit
        ? "background-color: #4f46e5; border-color: #818cf8;" : "");
    m_layoutTabsBtn->setStyleSheet(layout == WorkspaceLayout::Tabbed
        ? "background-color: #4f46e5; border-color: #818cf8;" : "");
    if (m_conversationModeBtn) {
        m_conversationModeBtn->setStyleSheet(layout == WorkspaceLayout::Conversation
            ? "background-color: #34d399; color: #052e16; font-weight: 800; padding: 3px 10px; font-size: 11px; min-height: 24px; border-radius: 4px;"
            : "background-color: #0f766e; color: white; font-weight: 700; padding: 3px 10px; font-size: 11px; min-height: 24px; border-radius: 4px;");
    }

    if (m_legacyWaveformContainer) {
        m_legacyWaveformContainer->setVisible(layout != WorkspaceLayout::Conversation);
    }

    if (layout == WorkspaceLayout::StackedSplit) {
        m_workspaceStack->setCurrentIndex(0);
        m_workspaceSplitter->setOrientation(Qt::Vertical);
        m_workspaceSplitter->addWidget(m_noteEditor);
        m_workspaceSplitter->addWidget(m_sentenceListView);
        m_noteEditor->show();
        m_sentenceListView->show();
        m_workspaceSplitter->setSizes({400, 350});
    } else if (layout == WorkspaceLayout::SideSplit) {
        m_workspaceStack->setCurrentIndex(0);
        m_workspaceSplitter->setOrientation(Qt::Horizontal);
        m_workspaceSplitter->addWidget(m_noteEditor);
        m_workspaceSplitter->addWidget(m_sentenceListView);
        m_noteEditor->show();
        m_sentenceListView->show();
        m_workspaceSplitter->setSizes({500, 500});
    } else if (layout == WorkspaceLayout::Tabbed) {
        // Tabbed mode
        m_tabWidget->insertTab(0, m_noteEditor, QIcon(":/icons/file-text.svg"), tr("Notes"));
        m_tabWidget->insertTab(1, m_sentenceListView, QIcon(":/icons/subtitles.svg"), tr("Sentences"));
        m_tabWidget->setCurrentIndex(0);
        m_workspaceStack->setCurrentIndex(1);
    } else if (layout == WorkspaceLayout::Conversation) {
        m_workspaceStack->setCurrentIndex(2);
    }
}

void MainWindow::onOpenFolder() {
    QString sessionDir = m_sessionManager->sessionDirectory(m_currentSession.id);
    QDesktopServices::openUrl(QUrl::fromLocalFile(sessionDir));
}

// -----------------------------------------------------------------------------
// Audio Recording Slots
// -----------------------------------------------------------------------------

void MainWindow::refreshAudioDevices() {
    m_inputDeviceCombo->clear();
    auto devices = m_recorder->availableDevices();
    auto defaultDev = m_recorder->defaultDevice();

    int defaultIndex = 0;
    for (int i = 0; i < devices.size(); ++i) {
        m_inputDeviceCombo->addItem(devices[i].description(), QVariant::fromValue(devices[i]));
        if (devices[i].id() == defaultDev.id()) {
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
    if (m_recorder->state() == AudioRecorder::State::Recording) {
        QString audioPath = m_sessionManager->getAudioPath(m_currentSession.id);
        m_recorder->stopRecording(audioPath);
        m_recordBtn->setText(tr("Record"));
        m_recordBtn->setIcon(QIcon(":/icons/record.svg"));
        m_recordBtn->setStyleSheet("background-color: #dc2626; color: white; font-weight: 600; padding: 4px 10px;");
        m_recordAppendBtn->setEnabled(true);
        m_pauseBtn->setEnabled(false);
    } else {
        QVariant data = m_inputDeviceCombo->currentData();
        QAudioDevice dev = data.value<QAudioDevice>();

        if (m_recorder->startRecording(dev, false)) {
            m_recordBtn->setText(tr("Stop"));
            m_recordBtn->setIcon(QIcon(":/icons/stop.svg"));
            m_recordBtn->setStyleSheet("background-color: #b91c1c; color: #fef08a; font-weight: 700; border: 2px solid #eab308; padding: 4px 10px;");
            m_recordAppendBtn->setEnabled(false);
            m_pauseBtn->setEnabled(true);
            m_pauseBtn->setIcon(QIcon(":/icons/pause.svg"));
            statusBar()->showMessage(tr("Recording fresh take..."));
        }
    }
}

void MainWindow::onRecordAppendToggle() {
    if (m_recorder->state() == AudioRecorder::State::Recording) {
        QString audioPath = m_sessionManager->getAudioPath(m_currentSession.id);
        m_recorder->stopRecording(audioPath);
        m_recordAppendBtn->setText(tr("Append"));
        m_recordAppendBtn->setIcon(QIcon(":/icons/mic-plus.svg"));
        m_recordAppendBtn->setStyleSheet("background-color: #b91c1c; color: white; font-weight: 500; padding: 4px 8px;");
        m_recordBtn->setEnabled(true);
        m_pauseBtn->setEnabled(false);
    } else {
        QVariant data = m_inputDeviceCombo->currentData();
        QAudioDevice dev = data.value<QAudioDevice>();

        // Pass existing samples to recorder before appending
        m_recorder->setPcmSamples(m_currentAudioPcm);

        if (m_recorder->startRecording(dev, true)) {
            m_recordAppendBtn->setText(tr("Stop"));
            m_recordAppendBtn->setIcon(QIcon(":/icons/stop.svg"));
            m_recordAppendBtn->setStyleSheet("background-color: #7f1d1d; color: #fef08a; font-weight: 700; border: 2px solid #f97316; padding: 4px 8px;");
            m_recordBtn->setEnabled(false);
            m_pauseBtn->setEnabled(true);
            statusBar()->showMessage(tr("Appending to session audio (multi-paragraph mode)..."));
        }
    }
}

void MainWindow::onRetake() {
    auto reply = QMessageBox::question(
        this, tr("Retake Audio"),
        tr("Are you sure you want to clear current audio and start a new take?"),
        QMessageBox::Yes | QMessageBox::No
    );
    if (reply == QMessageBox::Yes) {
        if (m_recorder->state() == AudioRecorder::State::Recording) {
            m_recorder->stopRecording();
        }
        m_recorder->clearAudio();
        m_currentAudioPcm.clear();
        m_currentSession.durationMs = 0;
        m_waveformWidget->setAudioData(m_currentAudioPcm, 0);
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
    m_recordingTimeLabel->setText(formatTime(ms));
}

void MainWindow::onRecordingFinished(const QString &savedPath, qint64 durationMs) {
    m_currentAudioPcm = m_recorder->pcmSamples();
    m_currentSession.durationMs = durationMs;

    if (m_currentSession.takes.isEmpty()) {
        m_currentSession.addNewTake("Take 1");
    }
    auto *curTake = m_currentSession.currentTake();
    if (curTake) {
        curTake->durationMs = durationMs;
        curTake->segments = m_currentSession.segments;
        if (curTake->audioFileName.isEmpty()) {
            curTake->audioFileName = curTake->id + ".wav";
        }
        QString takePath = m_sessionManager->getTakeAudioPath(m_currentSession.id, curTake->audioFileName);
        AudioUtils::writeWavFile(takePath, m_currentAudioPcm, 16000, 1);
    }

    m_waveformWidget->setAudioData(m_currentAudioPcm, durationMs);
    m_player->setSource(savedPath);

    onSaveSession();
    updateTakesUi();
    statusBar()->showMessage(tr("Recording complete (%1). Ready to transcribe.").arg(formatTime(durationMs)));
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
    m_modelCombo->clear();
    auto installed = m_modelManager->installedModels();

    for (const auto &m : installed) {
        m_modelCombo->addItem(m.name, m.filePath);
    }

    if (m_modelCombo->count() == 0) {
        m_modelCombo->addItem(tr("(No models installed)"), QString());
    } else {
        // Select German model by default if present
        for (int i = 0; i < m_modelCombo->count(); ++i) {
            if (m_modelCombo->itemText(i).contains("German", Qt::CaseInsensitive)) {
                m_modelCombo->setCurrentIndex(i);
                break;
            }
        }
        onModelSelectionChanged(m_modelCombo->currentIndex());
    }
}

void MainWindow::onModelSelectionChanged(int idx) {
    QString path = m_modelCombo->itemData(idx).toString();
    if (!path.isEmpty()) {
        m_whisper->setModelPath(path);
        m_currentSession.whisperModel = path;
    }
}

void MainWindow::onTranscribeClicked() {
    if (m_currentAudioPcm.empty()) {
        QMessageBox::warning(this, tr("No Audio"), tr("Please record or open an audio session first."));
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
    m_whisper->transcribe(m_currentAudioPcm);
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
    QString outDir = m_sessionManager->getTtsDirectory(m_currentSession.id);
    QString outPath = QString("%1/tts_sentence_%2.wav").arg(outDir).arg(id);

    if (QFile::exists(outPath)) {
        m_player->setSource(outPath);
        m_player->play();
        return;
    }

    QString lang = m_currentSession.language;
    QString voice = m_tts->defaultVoiceForLanguage(lang);
    statusBar()->showMessage(tr("Generating Pocket TTS pronunciation for sentence #%1...").arg(id));
    m_tts->generateSpeech(text, outPath, lang, voice);
}

void MainWindow::onTtsStudioGenerate() {
    QString text = m_ttsInputEdit->text();
    QString voice = m_ttsVoiceCombo->currentData().toString();
    QString outPath = QString("/tmp/pocket_tts_studio_%1.wav").arg(QDateTime::currentMSecsSinceEpoch());

    m_ttsGenerateBtn->setEnabled(false);
    m_ttsStatusLabel->setText(tr("Generating speech..."));

    m_requestingTtsSentenceId = -1;
    m_tts->generateSpeech(text, outPath, "german", voice);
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
        m_sentenceListView->markTtsAvailable(m_requestingTtsSentenceId, outputPath);
        m_player->setSource(outputPath);
        m_player->play();
        m_requestingTtsSentenceId = -1;
    }

    statusBar()->showMessage(tr("Pocket TTS audio ready: %1").arg(outputPath));
}

void MainWindow::onTtsFailed(const QString &err) {
    m_ttsGenerateBtn->setEnabled(true);
    m_ttsStatusLabel->setText(tr("Error: %1").arg(err));
    statusBar()->showMessage(tr("TTS generation failed: %1").arg(err));
}

// -----------------------------------------------------------------------------
// Session Slots
// -----------------------------------------------------------------------------

void MainWindow::onNewSession() {
    m_currentSession = m_sessionManager->createNewSession();
    m_currentAudioPcm.clear();
    loadCurrentSessionData();
    updateSessionList();
}

void MainWindow::onSaveSession() {
    m_currentSession.title = m_sessionTitleEdit->text();
    m_currentSession.noteMarkdown = m_noteEditor->markdownText();
    m_currentSession.segments = m_sentenceListView->segments();

    auto *curTake = m_currentSession.currentTake();
    if (curTake && m_sessionManager->isConversationTake(*curTake)) {
        if (m_convController && m_convController->writer()) {
            m_convController->timeline()->persistToWriter(m_convController->writer());
            m_convController->writer()->checkpoint(false);
        }
        m_sessionManager->saveSession(m_currentSession);
        updateTakesUi();
        statusBar()->showMessage(tr("Conversation session saved: %1").arg(m_currentSession.title));
        return;
    }
    if (curTake) {
        curTake->segments = m_currentSession.segments;
        curTake->durationMs = m_currentSession.durationMs;
    }

    m_sessionManager->saveSession(m_currentSession, m_currentAudioPcm);
    updateTakesUi();
    statusBar()->showMessage(tr("Session saved: %1").arg(m_currentSession.title));
}

void MainWindow::onDeleteSession() {
    int row = m_sessionListWidget->currentRow();
    if (row < 0) return;

    auto reply = QMessageBox::question(
        this, tr("Delete Session"),
        tr("Are you sure you want to delete session '%1'?").arg(m_currentSession.title),
        QMessageBox::Yes | QMessageBox::No
    );

    if (reply == QMessageBox::Yes) {
        m_sessionManager->deleteSession(m_currentSession.id);
        updateSessionList();
        if (m_sessionListWidget->count() > 0) {
            m_sessionListWidget->setCurrentRow(0);
        } else {
            onNewSession();
        }
    }
}

void MainWindow::onSessionSelected(int row) {
    if (row < 0) return;
    auto sessions = m_sessionManager->listSessions();
    if (row < sessions.size()) {
        m_sessionManager->loadSession(sessions[row].id, m_currentSession, m_currentAudioPcm);
        loadCurrentSessionData();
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

    m_noteEditor->setMarkdownText(m_currentSession.noteMarkdown);
    updateTakesUi();

    auto *curTake = m_currentSession.currentTake();
    if (curTake && m_sessionManager->isConversationTake(*curTake)) {
        openActiveConversationTake();
        return;
    }
    if (m_currentLayout == WorkspaceLayout::Conversation) {
        setWorkspaceLayout(WorkspaceLayout::StackedSplit);
    }
    if (curTake) {
        m_sentenceListView->setSegments(curTake->segments);
        m_waveformWidget->setAudioData(m_currentAudioPcm, curTake->durationMs);
        m_waveformWidget->setSegments(curTake->segments);
        QString takePath = m_sessionManager->getTakeAudioPath(m_currentSession.id, curTake->audioFileName);
        m_player->setSource(QFile::exists(takePath) ? takePath : QString());
        m_recordingTimeLabel->setText(formatTime(curTake->durationMs));
    } else {
        m_sentenceListView->setSegments(m_currentSession.segments);
        m_waveformWidget->setAudioData(m_currentAudioPcm, m_currentSession.durationMs);
        m_waveformWidget->setSegments(m_currentSession.segments);
        QString audioPath = m_sessionManager->getAudioPath(m_currentSession.id);
        m_player->setSource(QFile::exists(audioPath) ? audioPath : QString());
        m_recordingTimeLabel->setText(formatTime(m_currentSession.durationMs));
    }
}

void MainWindow::updateTakesUi() {
    if (!m_takeCombo) return;
    m_takeCombo->blockSignals(true);
    m_takeCombo->clear();
    for (int i = 0; i < m_currentSession.takes.size(); ++i) {
        const auto &take = m_currentSession.takes[i];
        QString label = QString("%1 (%2)").arg(take.name, formatTime(take.durationMs));
        m_takeCombo->addItem(label, i);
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
    if (index < 0 || index >= m_currentSession.takes.size()) return;
    if (index == m_currentSession.currentTakeIndex && !m_currentAudioPcm.empty()) return;

    m_currentSession.currentTakeIndex = index;
    auto *take = m_currentSession.currentTake();
    if (take && m_sessionManager->isConversationTake(*take)) {
        m_currentAudioPcm.clear();
        openActiveConversationTake();
        statusBar()->showMessage(tr("Active conversation take: %1").arg(take->name), 2000);
        return;
    }
    if (m_currentLayout == WorkspaceLayout::Conversation) {
        setWorkspaceLayout(WorkspaceLayout::StackedSplit);
    }
    if (take) {
        QString takePath = m_sessionManager->getTakeAudioPath(m_currentSession.id, take->audioFileName);
        if (QFile::exists(takePath)) {
            uint32_t dur = 0;
            AudioUtils::loadWavToMono16k(takePath, m_currentAudioPcm, dur);
            m_currentSession.durationMs = dur;
            take->durationMs = dur;
            m_waveformWidget->setAudioData(m_currentAudioPcm, dur);
            m_player->setSource(takePath);
            m_recordingTimeLabel->setText(formatTime(dur));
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
    auto &newTake = m_currentSession.addNewTake();
    m_currentAudioPcm.clear();
    m_currentSession.durationMs = 0;
    m_currentSession.segments.clear();

    m_waveformWidget->setAudioData({}, 0);
    m_waveformWidget->setSegments({});
    m_sentenceListView->setSegments({});
    m_player->stop();
    m_player->setSource(QString());
    m_recordingTimeLabel->setText("00:00.0");

    m_sessionManager->saveSession(m_currentSession);
    updateTakesUi();
    statusBar()->showMessage(tr("Created %1. Ready to record.").arg(newTake.name), 3000);
}

void MainWindow::onDeleteTakeClicked() {
    if (m_currentSession.takes.size() <= 1) return;
    auto *take = m_currentSession.currentTake();
    if (!take) return;

    auto reply = QMessageBox::question(
        this, tr("Delete Take"),
        tr("Are you sure you want to delete '%1'?").arg(take->name),
        QMessageBox::Yes | QMessageBox::No
    );
    if (reply != QMessageBox::Yes) return;

    if (m_sessionManager->isConversationTake(*take)) {
        if (m_convController) m_convController->closeTake();
        QString convDir = m_sessionManager->getConversationDirectory(m_currentSession.id, take->conversationRef);
        if (!convDir.isEmpty() && QDir(convDir).exists()) {
            QDir(convDir).removeRecursively();
        }
        statusBar()->showMessage(tr("Conversation take deleted (previously exported copies remain)."), 4000);
    } else {
        QString takePath = m_sessionManager->getTakeAudioPath(m_currentSession.id, take->audioFileName);
        if (QFile::exists(takePath)) {
            QFile::remove(takePath);
        }
    }

    m_currentSession.removeTake(m_currentSession.currentTakeIndex);
    m_sessionManager->saveSession(m_currentSession);
    updateTakesUi();

    auto *newActive = m_currentSession.currentTake();
    if (newActive) {
        QString path = m_sessionManager->getTakeAudioPath(m_currentSession.id, newActive->audioFileName);
        if (QFile::exists(path)) {
            uint32_t dur = 0;
            AudioUtils::loadWavToMono16k(path, m_currentAudioPcm, dur);
            m_currentSession.durationMs = dur;
            m_waveformWidget->setAudioData(m_currentAudioPcm, dur);
            m_player->setSource(path);
            m_recordingTimeLabel->setText(formatTime(dur));
        } else {
            m_currentAudioPcm.clear();
            m_currentSession.durationMs = 0;
            m_waveformWidget->setAudioData({}, 0);
            m_player->stop();
            m_player->setSource(QString());
            m_recordingTimeLabel->setText("00:00");
        }
        m_currentSession.segments = newActive->segments;
        m_sentenceListView->setSegments(newActive->segments);
        m_waveformWidget->setSegments(newActive->segments);
    }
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
    if (m_convController) {
        m_convController->pauseAll(QStringLiteral("app_exit"));
        m_convController->closeTake();
    }
    QMainWindow::closeEvent(event);
}

// -----------------------------------------------------------------------------
// V2 Conversation Subsystem
// -----------------------------------------------------------------------------

void MainWindow::setupConversationSubsystem() {
    m_budgetController = new OratoV2::BudgetController(m_sessionManager->getAppLedgerPath(), nullptr, this);
    m_resourceMonitor = new OratoV2::ResourceMonitor(this);
    m_convController = new OratoV2::ConversationController(m_budgetController, m_resourceMonitor, nullptr, this);

    m_sophonClient = new OratoV2::SophonClient(m_budgetController, nullptr, this);
    m_sonioxClient = new OratoV2::SonioxClient(nullptr, this);
    m_openRouterClient = new OratoV2::OpenRouterClient(m_budgetController, nullptr, this);

    m_convController->setVoiceAdapter(m_sophonClient);
    m_convController->setCaptionsAdapter(m_sonioxClient);
    m_convController->setTextAdapter(m_openRouterClient);

    // Bridge AudioRecorder raw stream block -> ConversationController ONLY in conversation mode
    connect(m_recorder, &AudioRecorder::rawBlockCaptured, this,
            [this](const QByteArray &pcm, const OratoV2::AudioFormatSpec &fmt, qint64 monoUs) {
        if (m_convController && m_convController->isTakeOpen() && m_convController->isRecordingLocally()) {
            m_convController->onRawMicBlock(pcm, fmt, monoUs);
        }
    });

    // Bridge Stop/Pause signals from controller -> recorder & cloud adapters (STOP always wins!)
    connect(m_convController, &OratoV2::ConversationController::stopAllAdaptersRequested, this, [this](const QString &reason) {
        m_sophonClient->disconnectImmediately(reason);
        m_sonioxClient->disconnectImmediately(reason);
        m_openRouterClient->abortActive();
        if (m_recorder->isConversationMode() && m_recorder->state() != AudioRecorder::State::Stopped) {
            m_recorder->stopRecording();
            m_recorder->setConversationMode(false);
        }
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

    // Connect adapter callbacks (all strictly fenced by runGeneration inside ConversationController!)
    connect(m_sophonClient, &OratoV2::SophonClient::disconnected, this, [this](quint64, const QString &, const QString &) {
        m_convController->notifyRemoteServiceClosed(OratoV2::ServiceKind::SophonVoice);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::assistantAudioDelta, this,
            [this](quint64 gen, const QString &rid, const QString &ep, const QByteArray &pcm,
                   const OratoV2::AudioFormatSpec &fmt, qint64 rxUs, int seq) {
        m_convController->onAssistantAudioChunk(gen, rid, ep, pcm, fmt, rxUs, seq);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::assistantTranscriptDelta, this,
            [this](quint64 gen, const QString &rid, const QString &text, bool isFinal) {
        if (isFinal) m_convController->onFinalCaption(gen, rid, OratoV2::SpeakerRole::Assistant, 0, 0, text, QStringLiteral("sophon"), -1.0, QString(), OratoV2::TimingQuality::PlayheadEstimated, {}, QString(), rid);
        else m_convController->onDraftCaption(gen, rid, OratoV2::SpeakerRole::Assistant, 0, 0, text, QStringLiteral("sophon"), QString(), QString(), rid);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::assistantCancelled, this,
            [this](quint64 gen, const QString &rid, qint64 consumed) {
        m_convController->onAssistantCancel(gen, rid, consumed, true);
    });
    connect(m_sophonClient, &OratoV2::SophonClient::networkBytesTransferred, m_resourceMonitor, &OratoV2::ResourceMonitor::addNetworkBytes);

    connect(m_sonioxClient, &OratoV2::SonioxClient::disconnected, this, [this](quint64, const QString &, const QString &) {
        m_convController->notifyRemoteServiceClosed(OratoV2::ServiceKind::SonioxCaptions);
    });
    connect(m_sonioxClient, &OratoV2::SonioxClient::draftCaptionUpdated, this,
            [this](quint64 gen, const QString &cid, qint64 s, qint64 e, const QString &txt, const QString &lang, const QString &ep) {
        m_convController->onDraftCaption(gen, cid, OratoV2::SpeakerRole::Me, s, e, txt, QStringLiteral("soniox"), lang, ep);
    });
    connect(m_sonioxClient, &OratoV2::SonioxClient::finalCaptionCommitted, this,
            [this](quint64 gen, const QString &cid, qint64 s, qint64 e, const QString &txt, double conf, const QString &lang, const QList<OratoV2::WordTiming> &words, const QString &ep) {
        m_convController->onFinalCaption(gen, cid, OratoV2::SpeakerRole::Me, s, e, txt, QStringLiteral("soniox"), conf, lang, OratoV2::TimingQuality::AsrEstimate, words, ep);
    });
    connect(m_sonioxClient, &OratoV2::SonioxClient::networkBytesTransferred, m_resourceMonitor, &OratoV2::ResourceMonitor::addNetworkBytes);

    connect(m_openRouterClient, &OratoV2::OpenRouterClient::chatStreamStarted, m_convController, &OratoV2::ConversationController::onTextStreamStarted);
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::chatStreamDelta, m_convController, &OratoV2::ConversationController::onTextStreamDelta);
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::chatStreamFinished, m_convController, &OratoV2::ConversationController::onTextStreamFinished);
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::feedbackReady, this, [this](quint64 gen, const OratoV2::FeedbackRun &run) {
        if (gen != m_convController->runGeneration()) return;
        m_convController->timeline()->addFeedbackRun(run);
        if (m_convController->writer()) m_convController->timeline()->persistToWriter(m_convController->writer());
        statusBar()->showMessage(tr("Feedback received and validated (%1 item(s)).").arg(run.items.size()), 4000);
    });
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::feedbackFailed, this, [this](quint64, const QString &err) {
        QMessageBox::warning(this, tr("Feedback Review Failed"), err);
    });
    connect(m_openRouterClient, &OratoV2::OpenRouterClient::networkBytesTransferred, m_resourceMonitor, &OratoV2::ResourceMonitor::addNetworkBytes);

    // Start local mic or cloud adapters only when ConversationController explicitly transitions to Live
    connect(m_convController, &OratoV2::ConversationController::stateChanged, this, [this]() {
        if (m_convController->isRecordingLocally() && m_recorder->state() != AudioRecorder::State::Recording) {
            QAudioDevice dev = m_inputDeviceCombo ? m_inputDeviceCombo->currentData().value<QAudioDevice>() : QAudioDevice();
            m_recorder->setConversationMode(true);
            m_recorder->startRecording(dev, false);
        } else if (!m_convController->isRecordingLocally() && m_recorder->isConversationMode() &&
                   m_recorder->state() != AudioRecorder::State::Stopped) {
            m_recorder->stopRecording();
            m_recorder->setConversationMode(false);
        }
        // Connect Sophon / Soniox ONLY if explicitly enabled by Resume -> Start
        if (m_convController->isVoiceConnected() && !m_sophonClient->isConnected()) {
            m_sophonClient->setTrackWriter(m_convController->writer());
            m_sophonClient->setAudioQueue(m_convController->fanout() ? m_convController->fanout()->sophonQueue() : nullptr);
            auto cfg = m_convController->settings();
            OratoV2::SophonConfig scfg;
            scfg.endpoint = cfg.sophonEndpoint; scfg.model = cfg.sophonModel; scfg.voice = cfg.sophonVoice;
            scfg.instructions = cfg.sophonInstructions;
            m_sophonClient->connectSession(m_convController->runGeneration(), OratoV2::newId("ep"),
                                           m_convController->takeId(), scfg,
                                           OratoV2::SecretStore::getKey(OratoV2::SecretStore::Provider::Sophon));
        }
        if (m_convController->isCaptionsConnected() && !m_sonioxClient->isConnected()) {
            m_sonioxClient->setTrackWriter(m_convController->writer());
            m_sonioxClient->setAudioQueue(m_convController->fanout() ? m_convController->fanout()->sonioxQueue() : nullptr);
            auto cfg = m_convController->settings();
            OratoV2::SonioxConfig xcfg;
            xcfg.endpoint = cfg.sonioxEndpoint; xcfg.model = cfg.sonioxModel;
            xcfg.languageHints = cfg.sonioxLanguageHints; xcfg.vocabulary = cfg.sonioxVocabulary;
            m_sonioxClient->connectSession(m_convController->runGeneration(), OratoV2::newId("ep"),
                                           xcfg, OratoV2::SecretStore::getKey(OratoV2::SecretStore::Provider::Soniox));
        }
    });

    m_resourceMonitor->start(2500);
}

bool MainWindow::isTextInputFocused() const {
    QWidget *fw = QApplication::focusWidget();
    return qobject_cast<QLineEdit*>(fw) || qobject_cast<QPlainTextEdit*>(fw) || qobject_cast<QTextEdit*>(fw);
}

void MainWindow::onOpenConversationMode() {
    auto *cur = m_currentSession.currentTake();
    if (!cur || !m_sessionManager->isConversationTake(*cur)) {
        onNewConversationTake();
    } else {
        openActiveConversationTake();
    }
}

void MainWindow::onNewConversationTake() {
    if (m_currentSession.id.isEmpty()) onNewSession();
    m_sessionManager->createConversationTake(m_currentSession, tr("Conversation Take %1").arg(m_currentSession.takes.size() + 1));
    updateTakesUi();
    openActiveConversationTake();
}

void MainWindow::onContinueInNewConversationTake(const QString &feedbackId, const QString &cueId) {
    QString parentId = m_convController ? m_convController->takeId() : QString();
    QString label = feedbackId.isEmpty()
        ? tr("Conversation Take %1").arg(m_currentSession.takes.size() + 1)
        : tr("Retry (%1)").arg(cueId);
    auto newTake = m_sessionManager->createConversationTake(m_currentSession, label, parentId);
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
    setWorkspaceLayout(WorkspaceLayout::Conversation);
    if (m_convWorkspace) m_convWorkspace->reloadCurrentTake();
}

void MainWindow::onLoadOfflineDemo() {
    onNewConversationTake();
    QString sessDir = m_sessionManager->sessionDirectory(m_currentSession.id);
    QString tmpFixture = sessDir + "/.demo_fixture_tmp";
    OratoV2::SecurityUtils::ensurePrivateDir(tmpFixture);

    // Synthesize the exact deterministic 60s overlap fixture purely in C++ (no bundled handoff dir required!)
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
        statusBar()->showMessage(tr("Loaded 60s offline overlap demo: reply ends at 47.200s; 180ms tail kept in Received only."), 6000);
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
    OratoV2::ExportResult res;
    if (opt.level == OratoV2::ExportLevel::ThreadOnly) {
        res = OratoV2::SessionExporter::exportThreadOnly(m_convController->sessionDirectory(), dest,
                                                        m_currentSession.title, opt.includePrivateLocalNotes);
    } else {
        res = OratoV2::SessionExporter::exportTake(m_convController->sessionDirectory(),
                                                   m_convController->takeDirectory(),
                                                   m_currentSession.noteMarkdown, dest, opt);
    }
    if (res.ok) {
        QMessageBox::information(this, tr("Export Complete"),
                                 tr("Exported %1 file(s) to:\n%2").arg(res.writtenFiles.size()).arg(res.outputPath));
    } else {
        QMessageBox::warning(this, tr("Export Failed"), res.errorMessage);
    }
}

void MainWindow::onImportConversationArchive() {
    QString path = QFileDialog::getExistingDirectory(this, tr("Select Exported Archive Directory (or Cancel for .zip)"));
    if (path.isEmpty()) {
        path = QFileDialog::getOpenFileName(this, tr("Select ZIP64 Archive"), QString(), tr("ZIP Archive (*.zip)"));
    }
    if (path.isEmpty()) return;

    auto res = OratoV2::SessionImporter::importArchive(path, m_sessionManager->sessionsRootDirectory(), tr("[Imported]"));
    if (res.ok) {
        updateSessionList();
        QMessageBox::information(this, tr("Import Complete"),
                                 tr("Imported offline under new ID '%1' (%2 file(s) verified).\nSpending ledger was NOT modified.")
                                     .arg(res.importedSessionId).arg(res.verifiedFiles.size()));
    } else {
        QMessageBox::warning(this, tr("Import Rejected"), res.errorMessage);
    }
}
