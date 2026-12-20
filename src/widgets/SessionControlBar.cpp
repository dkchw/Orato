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
        "QWidget#sessionControlBar { background-color: #0d2129; border: 1px solid #1e3d49; border-radius: 8px; }"
    );

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    // Row 1: State badge + live status summary + rate/budget meter + timer
    auto *topRow = new QHBoxLayout();
    topRow->setSpacing(8);

    m_stateBadge = new QLabel(tr("IDLE"), this);
    m_stateBadge->setStyleSheet("background: #1e3a46; color: #5eead4; font-weight: 800; font-size: 11px; padding: 3px 8px; border-radius: 4px;");
    topRow->addWidget(m_stateBadge);

    m_statusLabel = new QLabel(tr("Mic off · Cloud off · $0/h"), this);
    m_statusLabel->setStyleSheet("color: #cbd5e1; font-size: 12px; font-weight: 500;");
    m_statusLabel->setWordWrap(true);
    topRow->addWidget(m_statusLabel, 1);

    m_meterBtn = new QPushButton(tr("Budget: $0.00"), this);
    m_meterBtn->setToolTip(tr("Open Resources, Spending Ledger & Limits"));
    m_meterBtn->setAccessibleName(tr("Open Resources and Spending Ledger"));
    m_meterBtn->setStyleSheet(
        "QPushButton { background: #14323c; color: #5eead4; border: 1px solid #2b5a68; border-radius: 4px; padding: 3px 9px; font-family: monospace; font-size: 11px; font-weight: 700; }"
        "QPushButton:hover { background: #1d4452; }"
    );
    connect(m_meterBtn, &QPushButton::clicked, this, &SessionControlBar::resourcesRequested);
    topRow->addWidget(m_meterBtn);

    m_timerLabel = new QLabel(this);
    m_timerLabel->setStyleSheet("color: #fbbf24; font-family: monospace; font-size: 11px; font-weight: 700;");
    topRow->addWidget(m_timerLabel);

    root->addLayout(topRow);

    // Row 2: Text-labelled, keyboard-accessible stop/resume controls (FlowLayout never compresses!)
    auto *btnContainer = new QWidget(this);
    auto *flow = new FlowLayout(btnContainer, 0, 6, 4);

    auto makeBtn = [&](const QString &text, const QString &tip, const QString &style = QString()) -> QPushButton* {
        auto *b = new QPushButton(text, btnContainer);
        b->setToolTip(tip);
        b->setAccessibleName(text);
        b->setFocusPolicy(Qt::StrongFocus);
        if (!style.isEmpty()) b->setStyleSheet(style);
        else b->setStyleSheet("QPushButton { background: #1f3540; color: #f8fafc; border: 1px solid #355666; border-radius: 5px; padding: 5px 10px; font-size: 11px; font-weight: 600; } QPushButton:hover { background: #2c4a59; } QPushButton:disabled { color: #64748b; background: #15242b; border-color: #20343d; }");
        flow->addWidget(b);
        return b;
    };

    m_stopReplyBtn = makeBtn(tr("Stop reply"), tr("Immediately silence the current reply and keep partial text. Live streams may remain billable."));
    connect(m_stopReplyBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->stopReply(); });

    m_muteMicBtn = makeBtn(tr("Mute mic"), tr("Stop real mic capture and upload. Shows 'Muted · still billable' if a live voice call sends silence."));
    connect(m_muteMicBtn, &QPushButton::clicked, this, [this]() {
        if (m_controller) m_controller->setMicMuted(!m_controller->isMicMuted());
    });

    m_voiceOffBtn = makeBtn(tr("Voice off"), tr("Disconnect Sophon voice stream only and cancel its renewals."));
    connect(m_voiceOffBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->turnVoiceOff(); });

    m_captionsOffBtn = makeBtn(tr("Captions off"), tr("Disconnect Soniox caption stream only. Hiding captions is separate."));
    connect(m_captionsOffBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->turnCaptionsOff(); });

    m_captionsHideBtn = makeBtn(tr("Hide captions"), tr("Display toggle only — has ZERO billing effect."));
    connect(m_captionsHideBtn, &QPushButton::clicked, this, [this]() {
        if (m_controller) m_controller->setCaptionsVisible(!m_controller->captionsVisible());
    });

    m_stopCloudBtn = makeBtn(tr("Stop cloud"), tr("Close all remote streams and retries. Keeps an active local recording running."));
    connect(m_stopCloudBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->stopCloud(); });

    m_endSaveBtn = makeBtn(tr("End & save"), tr("Stop all activity, finalize files, and seal this take."));
    connect(m_endSaveBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->endAndSave(); });

    m_resumeBtn = makeBtn(tr("Resume…"), tr("Choose which services to start, review prices, allowance, and timer."),
        "QPushButton { background: #34d399; color: #06281e; border: 1px solid #6ee7b7; border-radius: 5px; padding: 5px 14px; font-size: 11px; font-weight: 800; } QPushButton:hover { background: #6ee7b7; }");
    connect(m_resumeBtn, &QPushButton::clicked, this, &SessionControlBar::resumeRequested);

    m_continueBtn = makeBtn(tr("Continue in new take"), tr("Create a linked take preserving this thread. Current sealed take stays untouched."),
        "QPushButton { background: #2dd4bf; color: #042f2e; border: 1px solid #5eead4; border-radius: 5px; padding: 5px 12px; font-size: 11px; font-weight: 700; }");
    connect(m_continueBtn, &QPushButton::clicked, this, &SessionControlBar::continueInNewTakeRequested);

    m_pauseAllBtn = makeBtn(tr("Pause all"), tr("IMMEDIATELY stop mic, recording, output, uploads, requests, and retries."),
        "QPushButton { background: #f59e0b; color: #1f1300; border: 1px solid #fcd34d; border-radius: 5px; padding: 5px 16px; font-size: 12px; font-weight: 800; } QPushButton:hover { background: #fbbf24; }");
    connect(m_pauseAllBtn, &QPushButton::clicked, this, [this]() { if (m_controller) m_controller->pauseAll(); });

    root->addWidget(btnContainer);

    m_warningBanner = new QLabel(this);
    m_warningBanner->setWordWrap(true);
    m_warningBanner->setStyleSheet("background: #422006; color: #fde68a; border: 1px solid #b45309; border-radius: 4px; padding: 4px 8px; font-size: 11px;");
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
        m_stateBadge->setStyleSheet("background: #065f46; color: #6ee7b7; font-weight: 800; font-size: 11px; padding: 3px 8px; border-radius: 4px;");
    } else if (st == SessionRunState::Closing) {
        m_stateBadge->setStyleSheet("background: #78350f; color: #fde68a; font-weight: 800; font-size: 11px; padding: 3px 8px; border-radius: 4px;");
    } else if (st == SessionRunState::Paused) {
        m_stateBadge->setStyleSheet("background: #1e3a46; color: #fcd34d; font-weight: 800; font-size: 11px; padding: 3px 8px; border-radius: 4px;");
    } else {
        m_stateBadge->setStyleSheet("background: #1e293b; color: #94a3b8; font-weight: 800; font-size: 11px; padding: 3px 8px; border-radius: 4px;");
    }

    m_statusLabel->setText(m_controller->statusSummaryText());

    if (auto *b = m_controller->budget()) {
        BudgetSnapshot snap = b->snapshot(m_controller->takeId(),
                                          m_controller->activeServices(),
                                          m_controller->activeRunElapsedSeconds());
        QString meterText = (snap.monthlyLimitMicroUsd <= 0)
            ? tr("Allowance: $0.00 (Free/Local)")
            : tr("Spendable: %1 / %2").arg(formatMicroUsd(snap.spendableMicroUsd), formatMicroUsd(snap.monthlyLimitMicroUsd));
        if (snap.remainingDailySeconds >= 0) {
            meterText += tr(" · %1 left").arg(formatDurationUs(snap.remainingDailySeconds * 1'000'000LL, false));
        }
        m_meterBtn->setText(meterText);
    }

    qint64 rem = m_controller->remainingTimerSeconds();
    if (rem >= 0) {
        m_timerLabel->setText(tr("Auto-pause in %1").arg(formatDurationUs(rem * 1'000'000LL, false)));
        m_timerLabel->show();
    } else {
        m_timerLabel->hide();
    }

    const bool live = (st == SessionRunState::Live);
    const bool sealed = (st == SessionRunState::Sealed);
    const bool voiceOn = m_controller->isVoiceConnected();
    const bool capOn = m_controller->isCaptionsConnected();

    m_stopReplyBtn->setEnabled(live || m_controller->isTextStreaming() || (m_controller->player() && m_controller->player()->isPlaying()));
    m_muteMicBtn->setEnabled(m_controller->isMicActive());
    m_muteMicBtn->setText(m_controller->isMicMuted() ? tr("Unmute mic") : tr("Mute mic"));
    m_voiceOffBtn->setVisible(voiceOn);
    m_captionsOffBtn->setVisible(capOn);
    m_captionsHideBtn->setText(m_controller->captionsVisible() ? tr("Hide captions") : tr("Show captions"));
    m_stopCloudBtn->setEnabled(voiceOn || capOn || m_controller->isTextStreaming());
    m_endSaveBtn->setEnabled(m_controller->isTakeOpen() && !sealed);
    m_pauseAllBtn->setEnabled(live || m_controller->isRecordingLocally() || voiceOn || capOn || m_controller->isTextStreaming());
    m_resumeBtn->setVisible(!live && !sealed && m_controller->isTakeOpen());
    m_continueBtn->setVisible(sealed && m_controller->isTakeOpen());
}

} // namespace OratoV2
