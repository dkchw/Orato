#include "ConversationWorkspaceWidget.h"
#include "ConversationDialogs.h"
#include "FlowLayout.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QMessageBox>

namespace OratoV2 {

ConversationWorkspaceWidget::ConversationWorkspaceWidget(ConversationController *controller, QWidget *parent)
    : QWidget(parent)
    , m_controller(controller) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(6);

    // Header: View mode switchers (Chat default!) + Demo/Export/Import/Settings
    auto *header = new QWidget(this);
    auto *hFlow = new FlowLayout(header, 0, 6, 4);

    auto mkTab = [&](const QString &lbl, ViewMode mode) {
        auto *b = new QPushButton(lbl, header);
        b->setCheckable(true);
        connect(b, &QPushButton::clicked, this, [this, mode]() { setViewMode(mode); });
        hFlow->addWidget(b);
        return b;
    };
    m_chatBtn = mkTab(tr("Chat"), ViewMode::Chat);
    m_audioBtn = mkTab(tr("Audio"), ViewMode::Audio);
    m_splitBtn = mkTab(tr("Split"), ViewMode::Split);

    auto *demoBtn = new QPushButton(tr("Load 60s Offline Demo"), header);
    demoBtn->setToolTip(tr("Loads the deterministic 60-second overlap & interruption demo offline ($0)"));
    connect(demoBtn, &QPushButton::clicked, this, &ConversationWorkspaceWidget::loadDemoRequested);
    hFlow->addWidget(demoBtn);

    auto *exportBtn = new QPushButton(tr("Export…"), header);
    connect(exportBtn, &QPushButton::clicked, this, &ConversationWorkspaceWidget::exportRequested);
    hFlow->addWidget(exportBtn);

    auto *importBtn = new QPushButton(tr("Import…"), header);
    connect(importBtn, &QPushButton::clicked, this, &ConversationWorkspaceWidget::importArchiveRequested);
    hFlow->addWidget(importBtn);

    auto *cfgBtn = new QPushButton(tr("Resources & Limits…"), header);
    connect(cfgBtn, &QPushButton::clicked, this, [this]() {
        ResourcesDialog dlg(m_controller, this);
        dlg.exec();
    });
    hFlow->addWidget(cfgBtn);

    auto *setBtn = new QPushButton(tr("Cloud Settings…"), header);
    connect(setBtn, &QPushButton::clicked, this, &ConversationWorkspaceWidget::settingsRequested);
    hFlow->addWidget(setBtn);

    root->addWidget(header);

    // Persistent control bar (identical across Chat, Audio, Split)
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
    });
    connect(m_controlBar, &SessionControlBar::continueInNewTakeRequested, this, &ConversationWorkspaceWidget::continueInNewTakeRequested);
    root->addWidget(m_controlBar);

    // Single persistent splitter hosting ChatView & DualWaveformWidget (never recreated on view change!)
    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter->setChildrenCollapsible(false);

    m_chatView = new ChatView(m_splitter);
    m_waveform = new DualWaveformWidget(m_controller ? m_controller->player() : nullptr,
                                        m_controller ? m_controller->timeline() : nullptr,
                                        m_splitter);
    m_splitter->addWidget(m_chatView);
    m_splitter->addWidget(m_waveform);
    m_splitter->setStretchFactor(0, 1);
    m_splitter->setStretchFactor(1, 1);
    root->addWidget(m_splitter, 1);

    // Wire ChatView <-> DualWaveformWidget <-> ConversationController
    connect(m_chatView, &ChatView::localNoteSubmitted, this, [this](const QString &text) {
        if (!m_controller) return;
        qint64 atUs = m_controller->player() ? m_controller->player()->positionUs() : -1;
        m_controller->addLocalNote(text, atUs);
    });
    connect(m_chatView, &ChatView::askAiRequested, this, [this](const QString &draft) {
        if (!m_controller) return;
        auto msgs = m_controller->journal() ? m_controller->journal()->messages() : QList<ThreadMessage>{};
        // Keep last 8 turns as previewable context candidates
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
        // Highlight all overlapping turns at playhead!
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

    // Chat opens first!
    setViewMode(ViewMode::Chat);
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
        return active ? QStringLiteral("background: #34d399; color: #052e16; font-weight: 800; padding: 5px 14px; border-radius: 5px;")
                      : QStringLiteral("background: #172e38; color: #e2e8f0; border: 1px solid #2b4c5b; padding: 5px 14px; border-radius: 5px;");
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
        m_chatView->show();
        m_waveform->show();
        m_splitter->setSizes({480, 520});
    }
}

void ConversationWorkspaceWidget::reloadCurrentTake() {
    if (!m_controller) return;
    m_waveform->reloadFromPlayer();
    if (m_controller->journal()) {
        m_chatView->refreshFromMessages(m_controller->journal()->messages());
    }
    m_controlBar->refresh();
}

} // namespace OratoV2
