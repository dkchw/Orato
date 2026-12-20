#include "SessionControlBar.h"
#include "FlowLayout.h"
#include <QVBoxLayout>
#include <QHBoxLayout>

namespace OratoV2 {

SessionControlBar::SessionControlBar(ConversationController *controller, QWidget *parent)
    : QWidget(parent)
    , m_controller(controller) {
    setObjectName("sessionControlBar");
    setStyleSheet(
        "QWidget#sessionControlBar { background-color: #0d2129; border: 1px solid #1e3d49; border-radius: 7px; }"
    );

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 5, 8, 5);
    root->setSpacing(4);

    // Compact Row 1: State badge + plain-language status + timer + spendable meter
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(6);

    m_stateBadge = new QLabel(tr("IDLE"), this);
    m_stateBadge->setStyleSheet("background: #1e3a46; color: #5eead4; font-weight: 800; font-size: 10px; padding: 2px 7px; border-radius: 4px;");
    topRow->addWidget(m_stateBadge);

    m_statusLabel = new QLabel(tr("Mic off · Cloud off · $0/h"), this);
    m_statusLabel->setStyleSheet("color: #cbd5e1; font-size: 11px; font-weight: 500;");
    m_statusLabel->setWordWrap(true);
    topRow->addWidget(m_statusLabel, 1);

    m_timerLabel = new QLabel(this);
    m_timerLabel->setStyleSheet("color: #fbbf24; font-family: monospace; font-size: 11px; font-weight: 700;");
    topRow->addWidget(m_timerLabel);

    m_meterBtn = new QPushButton(tr("$0.00"), this);
    m_meterBtn->setToolTip(tr("Open Usage, Spending Ledger & Limits"));
    m_meterBtn->setAccessibleName(tr("Open Usage and Spending Ledger"));
    m_meterBtn->setStyleSheet(
        "QPushButton { background: #14323c; color: #5eead4; border: 1px solid #2b5a68; border-radius: 4px; padding: 2px 8px; font-family: monospace; font-size: 11px; font-weight: 700; }"
        "QPushButton:hover { background: #1d4452; }"
    );
    connect(m_meterBtn, &QPushButton::clicked, this, &SessionControlBar::resourcesRequested);
    topRow->addWidget(m_meterBtn);

    root->addLayout(topRow);

    // Compact Row 2: Only relevant, stable text-labelled controls (FlowLayout never compresses!)
    auto *btnContainer = new QWidget(this);
    auto *flow = new FlowLayout(btnContainer, 0, 5, 3);

    auto makeBtn = [&](const QString &text, const QString &tip, const QString &style = QString()) -> QPushButton* {
        auto *b = new QPushButton(text, btnContainer);
        b->setToolTip(tip);
        b->setAccessibleName(text);
        b->setFocusPolicy(Qt::StrongFocus);
        if (!style.isEmpty()) b->setStyleSheet(style);
        else b->setStyleSheet("QPushButton { background: #1f3540; color: #f8fafc; border: 1px solid #355666; border-radius: 4px; padding: 3px 9px; font-size: 11px; font-weight: 600; } QPushButton:hover { background: #2c4a59; } QPushButton:disabled { color: #64748b; background: #15242b; border-color: #20343d; }");
        flow->addWidget(b);
        return b;
    };

    m_muteMicBtn = makeBtn(tr("Mute"), tr("Suspend real mic capture immediately. Shows 'Muted · still billable' if a live call stays open."));
    connect(m_muteMicBtn, &QPushButton::clicked, this, [this]() {
        if (m_controller) m_controller->setMicMuted(!m_controller->isMicMuted());
    });

    m_stopReplyBtn = makeBtn(tr("Stop reply"), tr("Immediately silence the current reply and keep partial text."));
    connect(m_stopReplyBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->stopReply(); });

    m_voiceOffBtn = makeBtn(tr("Voice off"), tr("Disconnect Sophon voice only; captions and local recording keep running."));
    connect(m_voiceOffBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->turnVoiceOff(); });

    m_captionsOffBtn = makeBtn(tr("Captions off"), tr("Disconnect Soniox captions only; voice and local recording keep running."));
    connect(m_captionsOffBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->turnCaptionsOff(); });

    m_stopCloudBtn = makeBtn(tr("Stop cloud"), tr("Close all remote streams and retries. Keeps local recording uninterrupted."));
    connect(m_stopCloudBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->stopCloud(); });

    m_pauseAllBtn = makeBtn(tr("Pause all"), tr("Immediately stop mic, recording, playback, uploads, requests, and retries."),
        "QPushButton { background: #f59e0b; color: #1f1300; border: 1px solid #fcd34d; border-radius: 4px; padding: 3px 12px; font-size: 11px; font-weight: 800; } QPushButton:hover { background: #fbbf24; }");
    connect(m_pauseAllBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->pauseAll(); });

    m_endSaveBtn = makeBtn(tr("End & save"), tr("Stop all activity, finalize files, and seal this take."));
    connect(m_endSaveBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->endAndSave(); });

    m_resumeBtn = makeBtn(tr("Resume…"), tr("Choose services, review prices, allowance, and timer before starting."),
        "QPushButton { background: #34d399; color: #06281e; border: 1px solid #6ee7b7; border-radius: 4px; padding: 3px 12px; font-size: 11px; font-weight: 800; } QPushButton:hover { background: #6ee7b7; }");
    connect(m_resumeBtn, &QPushButton::clicked, this, &SessionControlBar::resumeRequested);

    m_continueBtn = makeBtn(tr("Continue in new take"), tr("Create a linked take preserving this thread. Original sealed take stays untouched."),
        "QPushButton { background: #2dd4bf; color: #042f2e; border: 1px solid #5eead4; border-radius: 4px; padding: 3px 10px; font-size: 11px; font-weight: 700; }");
    connect(m_continueBtn, &QPushButton::clicked, this, &SessionControlBar::continueInNewTakeRequested);

    m_retryVoiceBtn = makeBtn(tr("Retry voice"), tr("Recheck budget and reconnect Sophon voice."));
    connect(m_retryVoiceBtn, &QPushButton::clicked, this, &SessionControlBar::retryVoiceRequested);

    m_voiceDetailsBtn = makeBtn(tr("Details"), tr("View last sanitized voice failure details."));
    connect(m_voiceDetailsBtn, &QPushButton::clicked, this, &SessionControlBar::voiceDetailsRequested);

    root->addWidget(btnContainer);

    m_warningBanner = new QLabel(this);
    m_warningBanner->setWordWrap(true);
    m_warningBanner->setStyleSheet("background: #422006; color: #fde68a; border: 1px solid #b45309; border-radius: 4px; padding: 3px 8px; font-size: 11px;");
    m_warningBanner->hide();
    root->addWidget(m_warningBanner);

    if (m_controller) {
        connect(m_controller, &ConversationController::stateChanged, this, &SessionControlBar::refresh);
        connect(m_controller, &ConversationController::warningBanner, this, &SessionControlBar::showWarning);
        if (m_controller->budget()) {
            connect(m_controller->budget(), &BudgetController::budgetChanged, this, &SessionControlBar::refresh);
        }
    }
    refresh();
}

void SessionControlBar::showWarning(const QString &text) {
    if (text.isEmpty()) {
        m_warningBanner->hide();
    } else {
        m_warningBanner->setText(text);
        m_warningBanner->show();
    }
}

void SessionControlBar::clearWarning() {
    m_warningBanner->hide();
}

void SessionControlBar::refresh() {
    if (!m_controller) return;
    SessionRunState st = m_controller->runState();
    m_stateBadge->setText(toString(st));
    if (st == SessionRunState::Live) {
        m_stateBadge->setStyleSheet("background: #065f46; color: #6ee7b7; font-weight: 800; font-size: 10px; padding: 2px 7px; border-radius: 4px;");
    } else if (st == SessionRunState::Closing) {
        m_stateBadge->setStyleSheet("background: #78350f; color: #fde68a; font-weight: 800; font-size: 10px; padding: 2px 7px; border-radius: 4px;");
    } else if (st == SessionRunState::Paused) {
        m_stateBadge->setStyleSheet("background: #1e3a46; color: #fcd34d; font-weight: 800; font-size: 10px; padding: 2px 7px; border-radius: 4px;");
    } else {
        m_stateBadge->setStyleSheet("background: #1e293b; color: #94a3b8; font-weight: 800; font-size: 10px; padding: 2px 7px; border-radius: 4px;");
    }

    m_statusLabel->setText(m_controller->statusSummaryText());

    if (auto *b = m_controller->budget()) {
        BudgetSnapshot snap = b->snapshot(m_controller->takeId(),
                                          m_controller->activeServices(),
                                          m_controller->activeRunElapsedSeconds());
        QString meterText = (snap.monthlyLimitMicroUsd <= 0)
            ? tr("Allowance: $0.00")
            : tr("%1 / %2").arg(formatMicroUsd(snap.spendableMicroUsd), formatMicroUsd(snap.monthlyLimitMicroUsd));
        if (snap.remainingDailySeconds >= 0) {
            meterText += tr(" · %1").arg(formatDurationUs(snap.remainingDailySeconds * 1'000'000LL, false));
        }
        m_meterBtn->setText(meterText);
    }

    qint64 rem = m_controller->remainingTimerSeconds();
    if (rem >= 0) {
        m_timerLabel->setText(tr("⏱ %1").arg(formatDurationUs(rem * 1'000'000LL, false)));
        m_timerLabel->show();
    } else {
        m_timerLabel->hide();
    }

    const bool live = (st == SessionRunState::Live);
    const bool sealed = (st == SessionRunState::Sealed);
    const bool voiceOn = m_controller->isVoiceConnected();
    const bool capOn = m_controller->isCaptionsConnected();
    const bool voiceFailed = (m_controller->voiceState() == ServiceState::Failed);
    const bool remoteActive = voiceOn || capOn || m_controller->isTextStreaming();
    const bool anyActive = m_controller->hasAnyActiveActivity();
    const bool open = m_controller->isTakeOpen();

    // Hide inactive clutter so conversation fills the window (Phase 5 / R7)!
    m_muteMicBtn->setVisible(m_controller->isMicActive());
    m_muteMicBtn->setText(m_controller->isMicMuted() ? tr("Unmute") : tr("Mute"));
    m_stopReplyBtn->setVisible(live && (voiceOn || m_controller->isTextStreaming() ||
                                        (m_controller->liveVoiceOutput() && m_controller->liveVoiceOutput()->isPlaying())));
    m_voiceOffBtn->setVisible(voiceOn);
    m_captionsOffBtn->setVisible(capOn);
    m_stopCloudBtn->setVisible(remoteActive);
    m_pauseAllBtn->setVisible(anyActive);
    m_endSaveBtn->setVisible(open && !sealed && (anyActive || st == SessionRunState::Paused));
    m_resumeBtn->setVisible(!live && !sealed && open);
    m_continueBtn->setVisible(sealed && open);
    m_retryVoiceBtn->setVisible(voiceFailed && live);
    m_voiceDetailsBtn->setVisible(voiceFailed);
}

} // namespace OratoV2
