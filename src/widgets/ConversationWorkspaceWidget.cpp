#include "ConversationWorkspaceWidget.h"
#include "ConversationDialogs.h"
#include "FlowLayout.h"
#include "../conversation/SecurityUtils.h"
#include "../conversation/SophonClient.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QInputDialog>
#include <QMessageBox>
#include <QMenu>

namespace OratoV2 {

ConversationWorkspaceWidget::ConversationWorkspaceWidget(ConversationController *controller, QWidget *parent)
    : QWidget(parent)
    , m_controller(controller) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(4);

    // Single compact header row (R7: maximizes vertical space for messages!)
    m_headerBar = new QWidget(this);
    auto *hLay = new QHBoxLayout(m_headerBar);
    hLay->setContentsMargins(0, 0, 0, 0);
    hLay->setSpacing(4);

    auto mkTab = [&](const QString &lbl, ViewMode mode) {
        auto *b = new QPushButton(lbl, m_headerBar);
        b->setCheckable(true);
        connect(b, &QPushButton::clicked, this, [this, mode]() { setViewMode(mode); });
        hLay->addWidget(b);
        return b;
    };
    m_chatBtn = mkTab(tr("Chat"), ViewMode::Chat);
    m_audioBtn = mkTab(tr("Audio"), ViewMode::Audio);
    m_splitBtn = mkTab(tr("Split"), ViewMode::Split);

    hLay->addStretch(1);

    m_searchBtn = new QPushButton(tr("Search"), m_headerBar);
    m_searchBtn->setCheckable(true);
    m_searchBtn->setStyleSheet("QPushButton { background: #172e38; color: #e2e8f0; border: 1px solid #2b4c5b; padding: 3px 9px; border-radius: 4px; font-size: 11px; } QPushButton:checked { background: #0f766e; color: white; }");
    connect(m_searchBtn, &QPushButton::toggled, this, [this](bool on) {
        if (m_chatView) m_chatView->setSearchVisible(on);
    });
    hLay->addWidget(m_searchBtn);

    m_exportBtn = new QPushButton(tr("Export"), m_headerBar);
    m_exportBtn->setStyleSheet("QPushButton { background: #172e38; color: #e2e8f0; border: 1px solid #2b4c5b; padding: 3px 9px; border-radius: 4px; font-size: 11px; }");
    connect(m_exportBtn, &QPushButton::clicked, this, &ConversationWorkspaceWidget::exportRequested);
    hLay->addWidget(m_exportBtn);

    auto *moreBtn = new QPushButton(tr("More…"), m_headerBar);
    moreBtn->setStyleSheet("QPushButton { background: #172e38; color: #e2e8f0; border: 1px solid #2b4c5b; padding: 3px 9px; border-radius: 4px; font-size: 11px; }");
    auto *moreMenu = new QMenu(moreBtn);
    m_hideCaptionsAct = moreMenu->addAction(tr("Hide captions (display only — no billing effect)"));
    m_hideCaptionsAct->setCheckable(true);
    connect(m_hideCaptionsAct, &QAction::toggled, this, [this](bool hidden) {
        if (m_controller) m_controller->setCaptionsVisible(!hidden);
    });
    moreMenu->addAction(tr("Usage & Limits…"), this, [this]() {
        ResourcesDialog dlg(m_controller, this);
        dlg.exec();
    });
    moreMenu->addAction(tr("Import archive…"), this, &ConversationWorkspaceWidget::importArchiveRequested);
    moreMenu->addAction(tr("Settings…"), this, &ConversationWorkspaceWidget::settingsRequested);
    moreMenu->addSeparator();
    moreMenu->addAction(tr("Try 60s offline demo"), this, &ConversationWorkspaceWidget::loadDemoRequested);
    moreBtn->setMenu(moreMenu);
    hLay->addWidget(moreBtn);

    root->addWidget(m_headerBar);

    // Persistent compact control bar (hidden on quiet setup screen!)
    m_controlBar = new SessionControlBar(m_controller, this);
    connect(m_controlBar, &SessionControlBar::resumeRequested, this, [this]() {
        ResumeDialog dlg(m_controller, this);
        if (dlg.exec() == QDialog::Accepted) {
            QString err;
            if (!m_controller->startWithSelection(dlg.selection(), &err)) {
                QMessageBox::warning(this, tr("Cannot Start Service"), err);
            }
        }
    });
    connect(m_controlBar, &SessionControlBar::resourcesRequested, this, [this]() {
        ResourcesDialog dlg(m_controller, this);
        dlg.exec();
        refreshSetupSummary();
    });
    connect(m_controlBar, &SessionControlBar::continueInNewTakeRequested, this, &ConversationWorkspaceWidget::continueInNewTakeRequested);
    connect(m_controlBar, &SessionControlBar::retryVoiceRequested, this, [this]() {
        if (!m_controller) return;
        ResumeSelection sel;
        sel.localRecording = true;
        sel.sophonVoice = true;
        sel.sonioxCaptions = m_controller->isCaptionsConnected();
        QString err;
        if (!m_controller->startWithSelection(sel, &err)) {
            QMessageBox::warning(this, tr("Retry Voice Failed"), err);
        }
    });
    connect(m_controlBar, &SessionControlBar::voiceDetailsRequested, this, [this]() {
        if (!m_controller) return;
        QString msg = m_controller->lastVoiceError();
        if (msg.isEmpty()) msg = tr("No recent voice error recorded.");
        QMessageBox::information(this, tr("Voice Diagnostics"), msg);
    });
    root->addWidget(m_controlBar);

    // Body stack: 0 = Active Conversation splitter (Chat/Audio/Split), 1 = Quiet Before-First-Start setup panel
    m_bodyStack = new QStackedWidget(this);

    m_splitter = new QSplitter(Qt::Horizontal, m_bodyStack);
    m_splitter->setChildrenCollapsible(false);

    m_chatView = new ChatView(m_splitter);
    m_waveform = new DualWaveformWidget(m_controller ? m_controller->player() : nullptr,
                                        m_controller ? m_controller->timeline() : nullptr,
                                        m_splitter);
    m_splitter->addWidget(m_chatView);
    m_splitter->addWidget(m_waveform);
    m_splitter->setStretchFactor(0, 1);
    m_splitter->setStretchFactor(1, 1);
    m_bodyStack->addWidget(m_splitter);

    m_setupPanel = new QWidget(m_bodyStack);
    buildSetupPanel(m_setupPanel);
    m_bodyStack->addWidget(m_setupPanel);

    root->addWidget(m_bodyStack, 1);

    // Wire ChatView <-> DualWaveformWidget <-> ConversationController
    connect(m_chatView, &ChatView::localNoteSubmitted, this, [this](const QString &text) {
        if (!m_controller || !m_controller->isTakeOpen()) {
            emit localNoteFromSetupRequested(text);
            return;
        }
        qint64 atUs = m_controller->player() ? m_controller->player()->positionUs() : -1;
        m_controller->addLocalNote(text, atUs);
    });
    connect(m_chatView, &ChatView::askAiRequested, this, [this](const QString &draft) {
        if (!m_controller) return;
        if (!m_controller->isTakeOpen()) {
            emit askAiFromSetupRequested(draft);
            return;
        }
        auto msgs = m_controller->journal() ? m_controller->journal()->messages() : QList<ThreadMessage>{};
        QList<ThreadMessage> recent = msgs.size() > 8 ? msgs.mid(msgs.size() - 8) : msgs;
        AskAiPreviewDialog dlg(m_controller, draft, recent, this);
        if (dlg.exec() == QDialog::Accepted) {
            emit askAiSendRequested(draft, dlg.selectedContextMessages(), dlg.selectedContextIds(),
                                    dlg.model(), dlg.maxOutputTokens());
        }
    });
    connect(m_chatView, &ChatView::bookmarkToggled, this, [this](const QString &msgId) {
        if (m_controller) m_controller->toggleMessageBookmark(msgId);
    });
    connect(m_chatView, &ChatView::editRequested, this, [this](const ThreadMessage &msg) {
        if (!m_controller || msg.cueId.isEmpty()) return;
        bool ok = false;
        QString edited = QInputDialog::getMultiLineText(this, tr("Edit Caption (Preserves Original Revision)"),
                                                        tr("Corrected wording (original audio & prior recognition remain intact):"),
                                                        msg.text, &ok);
        if (ok && !edited.trimmed().isEmpty()) {
            m_controller->editCueText(msg.cueId, edited.trimmed());
        }
    });
    connect(m_chatView, &ChatView::playMessageRequested, this, [this](const ThreadMessage &msg) {
        if (!guardLiveReplay() || !m_controller || msg.startUs < 0 || msg.endUs <= msg.startUs) return;
        m_waveform->revealIntervalUs(msg.startUs, msg.endUs);
        m_controller->player()->setListenMode(msg.role == SpeakerRole::Me ? ListenMode::MeOnly : ListenMode::AssistantOnly);
        m_controller->player()->playRangeUs(msg.startUs, msg.endUs, false);
    });
    connect(m_chatView, &ChatView::hearExchangeRequested, this, [this](const ThreadMessage &msg) {
        if (!guardLiveReplay() || !m_controller || msg.startUs < 0 || msg.endUs <= msg.startUs) return;
        m_waveform->revealIntervalUs(msg.startUs, msg.endUs);
        m_controller->player()->setListenMode(ListenMode::Both);
        m_controller->player()->playInContextUs(msg.startUs, msg.endUs, false);
    });
    connect(m_chatView, &ChatView::loopMessageRequested, this, [this](const ThreadMessage &msg) {
        if (!guardLiveReplay() || !m_controller || msg.startUs < 0 || msg.endUs <= msg.startUs) return;
        m_waveform->revealIntervalUs(msg.startUs, msg.endUs);
        m_controller->player()->playRangeUs(msg.startUs, msg.endUs, true);
    });
    connect(m_chatView, &ChatView::inspectInterruptionRequested, this, [this](const ThreadMessage &msg) {
        if (!guardLiveReplay() || !m_controller || msg.responseId.isEmpty()) return;
        auto answer = QMessageBox::question(
            this, tr("Inspect Received-Only Tail"),
            tr("This reply stopped at %1. Received audio continued to %2 (including unplayed tail).\n\nPlay full RECEIVED reply (NOT mixed into normal replay)?")
                .arg(formatDurationUs(msg.playedEndUs), formatDurationUs(msg.receivedEndUs)),
            QMessageBox::Yes | QMessageBox::No);
        if (answer == QMessageBox::Yes) {
            m_controller->player()->playReceivedReply(msg.responseId);
        }
    });
    connect(m_chatView, &ChatView::showOnTimelineRequested, this, [this](const ThreadMessage &msg) {
        if (msg.startUs >= 0 && msg.endUs > msg.startUs) {
            setViewMode(ViewMode::Split);
            m_waveform->revealIntervalUs(msg.startUs, msg.endUs);
        }
    });
    connect(m_chatView, &ChatView::messageSelected, this, [this](const ThreadMessage &msg) {
        if (msg.startUs >= 0 && msg.endUs > msg.startUs) {
            m_waveform->revealIntervalUs(msg.startUs, msg.endUs);
        }
    });
    connect(m_chatView, &ChatView::reviewRequested, this, [this](const ThreadMessage &msg) {
        if (!m_controller || msg.cueId.isEmpty()) return;
        auto *dlg = new ReviewDrawerDialog(m_controller, msg.cueId, this);
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        connect(dlg, &ReviewDrawerDialog::hearOriginalRequested, this, [this](qint64 s, qint64 e) {
            if (!guardLiveReplay()) return;
            m_controller->player()->setListenMode(ListenMode::MeOnly);
            m_controller->player()->playRangeUs(s, e, false);
        });
        connect(dlg, &ReviewDrawerDialog::hearExchangeRequested, this, [this](qint64 s, qint64 e) {
            if (!guardLiveReplay()) return;
            m_controller->player()->setListenMode(ListenMode::Both);
            m_controller->player()->playInContextUs(s, e, false);
        });
        connect(dlg, &ReviewDrawerDialog::hearReplyRequested, this, [this](const QString &rid) {
            if (!guardLiveReplay()) return;
            m_controller->player()->playReceivedReply(rid);
        });
        connect(dlg, &ReviewDrawerDialog::generateSyntheticExampleRequested, this, &ConversationWorkspaceWidget::syntheticExampleRequested);
        connect(dlg, &ReviewDrawerDialog::recordRetryRequested, this, &ConversationWorkspaceWidget::recordRetryRequested);
        connect(dlg, &ReviewDrawerDialog::runCloudReviewRequested, this, &ConversationWorkspaceWidget::cloudReviewRequested);
        dlg->show();
    });

    connect(m_waveform, &DualWaveformWidget::playPauseRequested, this, [this]() {
        if (!m_controller) return;
        if (!m_controller->player()->isPlaying() && !guardLiveReplay()) return;
        m_controller->player()->togglePlayPause();
    });
    connect(m_waveform, &DualWaveformWidget::seekRequestedUs, this, [this](qint64 posUs) {
        if (!m_controller) return;
        m_controller->player()->seekUs(posUs);
        QStringList ids;
        for (const auto &c : m_controller->timeline()->cuesAtTime(posUs)) ids.append(c.cueId);
        m_chatView->highlightOverlappingCues(ids);
    });
    connect(m_waveform, &DualWaveformWidget::rangeSelectedUs, this, [this](qint64 s, qint64 e) {
        if (!m_controller) return;
        QStringList ids;
        for (const auto &c : m_controller->timeline()->cuesOverlapping(s, e)) ids.append(c.cueId);
        m_chatView->highlightOverlappingCues(ids);
    });
    connect(m_waveform, &DualWaveformWidget::cueSelected, this, [this](const QString &cueId) {
        m_chatView->selectMessageById(cueId);
    });

    if (m_controller) {
        connect(m_controller, &ConversationController::stateChanged, this, [this]() {
            m_waveform->setCaptionsVisible(m_controller->captionsVisible());
            if (m_hideCaptionsAct) {
                m_hideCaptionsAct->blockSignals(true);
                m_hideCaptionsAct->setChecked(!m_controller->captionsVisible());
                m_hideCaptionsAct->blockSignals(false);
            }
            if (m_exportBtn) {
                m_exportBtn->setEnabled(m_controller->isTakeOpen());
            }
        });
        connect(m_controller, &ConversationController::messageAddedOrUpdated, this, [this](const ThreadMessage &msg) {
            m_chatView->upsertMessage(msg);
        });
        connect(m_controller, &ConversationController::cuesUpdated, this, [this]() {
            m_waveform->refreshCues();
        });
        if (m_controller->resources()) {
            connect(m_controller->resources(), &ResourceMonitor::redrawThrottleChanged, m_waveform, &DualWaveformWidget::setThrottled);
        }
    }

    setViewMode(ViewMode::Chat);
}

void ConversationWorkspaceWidget::buildSetupPanel(QWidget *parent) {
    auto *outer = new QVBoxLayout(parent);
    outer->setContentsMargins(16, 16, 16, 16);
    outer->addStretch(1);

    auto *card = new QWidget(parent);
    card->setMaximumWidth(640);
    card->setStyleSheet("QWidget#setupCard { background: #0d2129; border: 1px solid #1e3d49; border-radius: 10px; }");
    card->setObjectName("setupCard");
    auto *lay = new QVBoxLayout(card);
    lay->setContentsMargins(20, 18, 20, 18);
    lay->setSpacing(10);

    auto *title = new QLabel(tr("Start a conversation"), card);
    title->setStyleSheet("font-size: 16px; font-weight: 800; color: #f8fafc;");
    lay->addWidget(title);

    auto *form = new QFormLayout();
    form->setSpacing(8);

    m_practiceCombo = new QComboBox(card);
    m_practiceCombo->addItem(tr("Voice practice · Sophon (with live reply)"), 0);
    m_practiceCombo->addItem(tr("Captions only · Soniox (transcribe my speech)"), 1);
    m_practiceCombo->addItem(tr("Local recording · $0 (offline, nothing uploaded)"), 2);
    form->addRow(tr("Practice:"), m_practiceCombo);

    m_captionMySpeechCheck = new QCheckBox(tr("Caption my speech with Soniox (independent billing)"), card);
    form->addRow(QString(), m_captionMySpeechCheck);

    m_setupLangCombo = new QComboBox(card);
    m_setupLangCombo->addItem(tr("German (de)"), "de");
    m_setupLangCombo->addItem(tr("English (en)"), "en");
    m_setupLangCombo->addItem(tr("French (fr)"), "fr");
    m_setupLangCombo->addItem(tr("Spanish (es)"), "es");
    m_setupLangCombo->addItem(tr("Vietnamese (vi)"), "vi");
    form->addRow(tr("Language:"), m_setupLangCombo);

    lay->addLayout(form);

    m_setupSummaryLabel = new QLabel(card);
    m_setupSummaryLabel->setWordWrap(true);
    m_setupSummaryLabel->setStyleSheet("background: #102a34; border: 1px solid #265161; padding: 8px; border-radius: 6px; font-size: 11px; color: #5eead4;");
    lay->addWidget(m_setupSummaryLabel);

    m_setupMissingLabel = new QLabel(card);
    m_setupMissingLabel->setWordWrap(true);
    m_setupMissingLabel->setStyleSheet("color: #fbbf24; font-size: 11px;");
    m_setupMissingLabel->hide();
    lay->addWidget(m_setupMissingLabel);

    // Expandable Run Options (hidden by default for quiet first start!)
    m_runOptsToggle = new QPushButton(tr("▸ Run options"), card);
    m_runOptsToggle->setCheckable(true);
    m_runOptsToggle->setFlat(true);
    m_runOptsToggle->setStyleSheet("color: #94a3b8; text-align: left; font-size: 11px;");
    lay->addWidget(m_runOptsToggle);

    m_runOptsBox = new QWidget(card);
    auto *optForm = new QFormLayout(m_runOptsBox);
    optForm->setContentsMargins(10, 0, 0, 0);
    m_setupMinutesSpin = new QSpinBox(m_runOptsBox);
    m_setupMinutesSpin->setRange(0, 600);
    m_setupMinutesSpin->setValue(25);
    m_setupMinutesSpin->setSpecialValueText(tr("No timer"));
    m_setupMinutesSpin->setSuffix(tr(" min"));
    optForm->addRow(tr("Time limit:"), m_setupMinutesSpin);
    m_setupIdleSpin = new QSpinBox(m_runOptsBox);
    m_setupIdleSpin->setRange(0, 3600);
    m_setupIdleSpin->setValue(120);
    m_setupIdleSpin->setSpecialValueText(tr("Off"));
    m_setupIdleSpin->setSuffix(tr(" sec"));
    optForm->addRow(tr("Idle pause:"), m_setupIdleSpin);
    m_setupKeepLocalCheck = new QCheckBox(tr("Keep recording locally if a budget cutoff triggers"), m_runOptsBox);
    optForm->addRow(m_setupKeepLocalCheck);
    m_runOptsBox->hide();
    lay->addWidget(m_runOptsBox);
    connect(m_runOptsToggle, &QPushButton::toggled, this, [this](bool on) {
        m_runOptsBox->setVisible(on);
        m_runOptsToggle->setText(on ? tr("▾ Run options") : tr("▸ Run options"));
    });

    auto *btns = new FlowLayout(nullptr, 0, 6, 4);
    auto *btnWrap = new QWidget(card);
    btnWrap->setLayout(btns);

    auto *startBtn = new QPushButton(tr("Start conversation"), btnWrap);
    startBtn->setStyleSheet("background: #34d399; color: #052e16; font-weight: 800; padding: 6px 14px; border-radius: 5px;");
    connect(startBtn, &QPushButton::clicked, this, [this]() {
        const int mode = m_practiceCombo->currentData().toInt();
        ResumeSelection sel;
        sel.localRecording = true;
        sel.sophonVoice = (mode == 0);
        sel.sonioxCaptions = (mode == 1) || (mode == 0 && m_captionMySpeechCheck->isChecked());
        sel.timeLimitMinutes = m_setupMinutesSpin->value();
        sel.idleTimeoutSeconds = m_setupIdleSpin->value();
        sel.keepRecordingOnBudgetCutoff = m_setupKeepLocalCheck->isChecked();
        emit startConversationRequested(sel);
    });
    btns->addWidget(startBtn);

    auto *localBtn = new QPushButton(tr("Record locally ($0)"), btnWrap);
    localBtn->setStyleSheet("background: #0f766e; color: white; font-weight: 700; padding: 6px 12px; border-radius: 5px;");
    connect(localBtn, &QPushButton::clicked, this, [this]() {
        ResumeSelection sel;
        sel.localRecording = true;
        sel.timeLimitMinutes = m_setupMinutesSpin->value();
        sel.idleTimeoutSeconds = m_setupIdleSpin->value();
        emit startConversationRequested(sel);
    });
    btns->addWidget(localBtn);

    auto *testSpkBtn = new QPushButton(tr("Test speaker"), btnWrap);
    connect(testSpkBtn, &QPushButton::clicked, this, &ConversationWorkspaceWidget::testSpeakerRequested);
    btns->addWidget(testSpkBtn);

    auto *setupLinkBtn = new QPushButton(tr("Setup keys / budget…"), btnWrap);
    connect(setupLinkBtn, &QPushButton::clicked, this, &ConversationWorkspaceWidget::settingsRequested);
    btns->addWidget(setupLinkBtn);

    auto *demoBtn = new QPushButton(tr("Try offline demo"), btnWrap);
    connect(demoBtn, &QPushButton::clicked, this, &ConversationWorkspaceWidget::loadDemoRequested);
    btns->addWidget(demoBtn);

    lay->addWidget(btnWrap);

    auto *hint = new QLabel(tr("Use headphones for voice calls to prevent speaker echo. Opening this screen creates no take and sends nothing."), card);
    hint->setStyleSheet("color: #94a3b8; font-size: 10px;");
    hint->setWordWrap(true);
    lay->addWidget(hint);

    outer->addWidget(card, 0, Qt::AlignHCenter);
    outer->addStretch(2);

    connect(m_practiceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ConversationWorkspaceWidget::refreshSetupSummary);
    connect(m_captionMySpeechCheck, &QCheckBox::toggled, this, &ConversationWorkspaceWidget::refreshSetupSummary);
    refreshSetupSummary();
}

void ConversationWorkspaceWidget::refreshSetupSummary() {
    if (!m_practiceCombo || !m_setupSummaryLabel) return;
    const int mode = m_practiceCombo->currentData().toInt();
    m_captionMySpeechCheck->setVisible(mode == 0);
    const bool wantVoice = (mode == 0);
    const bool wantCap = (mode == 1) || (mode == 0 && m_captionMySpeechCheck->isChecked());

    QStringList leaves;
    QList<ServiceKind> svcs;
    if (wantVoice) { leaves << QStringLiteral("Sophon"); svcs.append(ServiceKind::SophonVoice); }
    if (wantCap) { leaves << QStringLiteral("Soniox"); svcs.append(ServiceKind::SonioxCaptions); }

    QString saveLine = tr("Saved locally: microphone WAV chunks on this device.");
    QString sendLine = leaves.isEmpty()
        ? tr("Leaves this device: nothing (offline, $0/h).")
        : tr("Leaves this device: microphone audio sent to %1.").arg(leaves.join(QStringLiteral(" + ")));

    QString costLine = tr("Estimated rate: $0/h");
    QStringList missing;
    if (m_controller && m_controller->budget() && !svcs.isEmpty()) {
        qint64 rate = m_controller->budget()->combinedHourlyRateMicroUsd(svcs);
        BudgetSnapshot snap = m_controller->budget()->snapshot(QString(), svcs, 0);
        costLine = tr("Estimated rate: ~%1/h · Monthly spendable: %2 / %3")
                       .arg(formatMicroUsd(rate, 3), formatMicroUsd(snap.spendableMicroUsd), formatMicroUsd(snap.monthlyLimitMicroUsd));
        if (snap.monthlyLimitMicroUsd <= 0) {
            missing << tr("Paid allowance is $0.00 (raise in Usage & Limits to use cloud services).");
        }
    }
    if (wantVoice && !SecretStore::hasKey(SecretStore::Provider::Sophon)) {
        missing << tr("Sophon API key is missing.");
    }
    if (wantCap && !SecretStore::hasKey(SecretStore::Provider::Soniox)) {
        missing << tr("Soniox API key is missing.");
    }
    if (wantVoice && !SophonClient::isCompiledIn()) {
        missing << tr("WebSocket cloud support is disabled in this build.");
    }

    m_setupSummaryLabel->setText(saveLine + "\n" + sendLine + "\n" + costLine);
    if (missing.isEmpty()) {
        m_setupMissingLabel->hide();
    } else {
        m_setupMissingLabel->setText(missing.join(QStringLiteral(" ")));
        m_setupMissingLabel->show();
    }
}

void ConversationWorkspaceWidget::showSetupScreen(const QString &defaultLanguage) {
    if (m_setupLangCombo && !defaultLanguage.isEmpty()) {
        int idx = m_setupLangCombo->findData(defaultLanguage);
        if (idx >= 0) m_setupLangCombo->setCurrentIndex(idx);
    }
    m_controlBar->hide();
    m_bodyStack->setCurrentWidget(m_setupPanel);
    refreshSetupSummary();
}

bool ConversationWorkspaceWidget::isSetupScreenVisible() const {
    return m_bodyStack && m_bodyStack->currentWidget() == m_setupPanel;
}

bool ConversationWorkspaceWidget::guardLiveReplay() {
    if (!m_controller || m_controller->canPlaySavedAudioIntoLiveMic()) return true;
    auto rep = QMessageBox::question(
        this, tr("Pause All Before Replay?"),
        tr("A live microphone or voice stream is active. Playing saved audio could feed it back into the paid call.\n\nChoose 'Yes' to Pause all & replay (never resumes automatically)."),
        QMessageBox::Yes | QMessageBox::No);
    if (rep == QMessageBox::Yes) {
        m_controller->pauseAll(QStringLiteral("pause_all_for_replay"));
        return true;
    }
    return false;
}

void ConversationWorkspaceWidget::setViewMode(ViewMode mode) {
    m_viewMode = mode;
    auto style = [](bool active) {
        return active ? QStringLiteral("background: #34d399; color: #052e16; font-weight: 800; padding: 3px 11px; border-radius: 4px; font-size: 11px;")
                      : QStringLiteral("background: #172e38; color: #e2e8f0; border: 1px solid #2b4c5b; padding: 3px 11px; border-radius: 4px; font-size: 11px;");
    };
    m_chatBtn->setChecked(mode == ViewMode::Chat);
    m_audioBtn->setChecked(mode == ViewMode::Audio);
    m_splitBtn->setChecked(mode == ViewMode::Split);
    m_chatBtn->setStyleSheet(style(mode == ViewMode::Chat));
    m_audioBtn->setStyleSheet(style(mode == ViewMode::Audio));
    m_splitBtn->setStyleSheet(style(mode == ViewMode::Split));

    // Only toggle visibility — NEVER destroy/recreate views, drafts, timers, or connections!
    if (mode == ViewMode::Chat) {
        m_chatView->show();
        m_waveform->hide();
    } else if (mode == ViewMode::Audio) {
        m_chatView->hide();
        m_waveform->show();
    } else {
        m_splitter->setOrientation(width() < 860 ? Qt::Vertical : Qt::Horizontal);
        m_chatView->show();
        m_waveform->show();
        m_splitter->setSizes({480, 520});
    }
}

void ConversationWorkspaceWidget::reloadCurrentTake() {
    if (!m_controller || !m_controller->isTakeOpen()) {
        showSetupScreen();
        return;
    }
    m_bodyStack->setCurrentWidget(m_splitter);
    m_controlBar->show();
    m_waveform->reloadFromPlayer();
    if (m_controller->journal()) {
        m_chatView->refreshFromMessages(m_controller->journal()->messages());
    }
    m_controlBar->refresh();
}

} // namespace OratoV2
