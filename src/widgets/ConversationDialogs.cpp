#include "ConversationDialogs.h"
#include "../conversation/SecurityUtils.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QFormLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QFileDialog>
#include <QMessageBox>
#include <QTimeZone>

namespace OratoV2 {

// -----------------------------------------------------------------------------
// ResumeDialog
// -----------------------------------------------------------------------------
ResumeDialog::ResumeDialog(ConversationController *controller, QWidget *parent)
    : QDialog(parent), m_controller(controller) {
    setWindowTitle(tr("Start / Resume Conversation Services"));
    resize(540, 520);
    setStyleSheet("QDialog { background: #0f171e; color: #f8fafc; }");

    auto *root = new QVBoxLayout(this);
    root->setSpacing(10);

    auto *info = new QLabel(tr("<b>Manual control by default.</b> Select only what you want to start. Nothing reconnects unless you press <b>Start</b>."), this);
    info->setWordWrap(true);
    root->addWidget(info);

    auto *svcGroup = new QGroupBox(tr("Services to enable for this run"), this);
    auto *svcLay = new QVBoxLayout(svcGroup);

    m_localCheck = new QCheckBox(tr("Local recording (Free, $0/h — offline microphone WAV chunks)"), svcGroup);
    m_localCheck->setChecked(true);
    svcLay->addWidget(m_localCheck);

    bool hasSophonKey = SecretStore::hasKey(SecretStore::Provider::Sophon);
    qint64 sophonRate = (m_controller && m_controller->budget())
        ? m_controller->budget()->pricingFor(ServiceKind::SophonVoice, m_controller->settings().sophonModel).microUsdPerHour : 0;
    m_voiceCheck = new QCheckBox(tr("Sophon voice (~%1/h · key: %2)")
                                     .arg(formatMicroUsd(sophonRate, 3), hasSophonKey ? tr("present") : tr("missing")), svcGroup);
    m_voiceCheck->setChecked(false);
    svcLay->addWidget(m_voiceCheck);

    bool hasSonioxKey = SecretStore::hasKey(SecretStore::Provider::Soniox);
    qint64 sonioxRate = (m_controller && m_controller->budget())
        ? m_controller->budget()->pricingFor(ServiceKind::SonioxCaptions, m_controller->settings().sonioxModel).microUsdPerHour : 0;
    m_captionsCheck = new QCheckBox(tr("Soniox live captions (~%1/h · key: %2)")
                                        .arg(formatMicroUsd(sonioxRate, 3), hasSonioxKey ? tr("present") : tr("missing")), svcGroup);
    m_captionsCheck->setChecked(false);
    svcLay->addWidget(m_captionsCheck);
    root->addWidget(svcGroup);

    auto *optGroup = new QGroupBox(tr("Limits & Safety for this run"), this);
    auto *form = new QFormLayout(optGroup);

    m_minutesSpin = new QSpinBox(optGroup);
    m_minutesSpin->setRange(0, 600);
    m_minutesSpin->setValue(25);
    m_minutesSpin->setSpecialValueText(tr("No minute timer"));
    m_minutesSpin->setSuffix(tr(" min"));
    form->addRow(tr("Run timer:"), m_minutesSpin);

    auto *stopRow = new QHBoxLayout();
    m_useStopTimeCheck = new QCheckBox(tr("Stop at local time:"), optGroup);
    m_stopTimeEdit = new QTimeEdit(QTime::currentTime().addSecs(1500), optGroup);
    m_stopTimeEdit->setEnabled(false);
    connect(m_useStopTimeCheck, &QCheckBox::toggled, m_stopTimeEdit, &QWidget::setEnabled);
    stopRow->addWidget(m_useStopTimeCheck);
    stopRow->addWidget(m_stopTimeEdit);
    form->addRow(stopRow);

    m_idleSpin = new QSpinBox(optGroup);
    m_idleSpin->setRange(0, 3600);
    m_idleSpin->setValue(120);
    m_idleSpin->setSpecialValueText(tr("Disabled"));
    m_idleSpin->setSuffix(tr(" sec"));
    form->addRow(tr("Idle auto-pause:"), m_idleSpin);

    m_autoRenewCheck = new QCheckBox(tr("Allow budgeted connection renewal (30 min Sophon rotation) for THIS run only"), optGroup);
    m_reconnectCheck = new QCheckBox(tr("Allow bounded reconnect on drop for THIS run only (revoked on Stop)"), optGroup);
    m_keepLocalOnCutoffCheck = new QCheckBox(tr("Keep recording locally if a budget cutoff triggers"), optGroup);
    form->addRow(m_autoRenewCheck);
    form->addRow(m_reconnectCheck);
    form->addRow(m_keepLocalOnCutoffCheck);
    root->addWidget(optGroup);

    m_continuityCheck = new QCheckBox(tr("Send continuity summary to Sophon on start (explicit opt-in)"), this);
    m_continuityEdit = new QPlainTextEdit(this);
    m_continuityEdit->setMaximumHeight(64);
    m_continuityEdit->setPlaceholderText(tr("Lesson objective, unresolved question, or recent turns to share…"));
    m_continuityEdit->setEnabled(false);
    connect(m_continuityCheck, &QCheckBox::toggled, m_continuityEdit, &QWidget::setEnabled);
    root->addWidget(m_continuityCheck);
    root->addWidget(m_continuityEdit);

    m_priceSummary = new QLabel(this);
    m_priceSummary->setStyleSheet("background: #102a34; border: 1px solid #265161; padding: 8px; border-radius: 6px; font-family: monospace; font-size: 11px; color: #5eead4;");
    m_priceSummary->setWordWrap(true);
    root->addWidget(m_priceSummary);

    auto *btns = new QHBoxLayout();
    auto *cancelBtn = new QPushButton(tr("Cancel"), this);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    btns->addWidget(cancelBtn);
    btns->addStretch();

    auto *localBtn = new QPushButton(tr("Local only ($0)"), this);
    localBtn->setStyleSheet("background: #0f766e; color: white; font-weight: 700; padding: 6px 14px;");
    connect(localBtn, &QPushButton::clicked, this, [this]() {
        m_selection = ResumeSelection{};
        m_selection.localRecording = true;
        m_selection.timeLimitMinutes = m_minutesSpin->value();
        accept();
    });
    btns->addWidget(localBtn);

    auto *startBtn = new QPushButton(tr("Start selected"), this);
    startBtn->setStyleSheet("background: #34d399; color: #052e16; font-weight: 800; padding: 6px 16px;");
    connect(startBtn, &QPushButton::clicked, this, [this]() {
        m_selection.localRecording = m_localCheck->isChecked() || m_voiceCheck->isChecked() || m_captionsCheck->isChecked();
        m_selection.sophonVoice = m_voiceCheck->isChecked();
        m_selection.sonioxCaptions = m_captionsCheck->isChecked();
        m_selection.allowAutoRenewalForRun = m_autoRenewCheck->isChecked();
        m_selection.allowReconnectThisRun = m_reconnectCheck->isChecked();
        m_selection.keepRecordingOnBudgetCutoff = m_keepLocalOnCutoffCheck->isChecked();
        m_selection.sendContinuitySummary = m_continuityCheck->isChecked();
        m_selection.continuitySummaryText = m_continuityEdit->toPlainText();
        m_selection.timeLimitMinutes = m_minutesSpin->value();
        m_selection.idleTimeoutSeconds = m_idleSpin->value();
        if (m_useStopTimeCheck->isChecked()) {
            QDateTime dt(QDate::currentDate(), m_stopTimeEdit->time(), QTimeZone::systemTimeZone());
            if (dt <= QDateTime::currentDateTime()) dt = dt.addDays(1);
            m_selection.stopTimeUtc = dt.toUTC();
        }
        accept();
    });
    btns->addWidget(startBtn);
    root->addLayout(btns);

    connect(m_voiceCheck, &QCheckBox::toggled, this, &ResumeDialog::updateRateSummary);
    connect(m_captionsCheck, &QCheckBox::toggled, this, &ResumeDialog::updateRateSummary);
    updateRateSummary();
}

void ResumeDialog::updateRateSummary() {
    if (!m_controller || !m_controller->budget()) return;
    QList<ServiceKind> sel;
    if (m_voiceCheck->isChecked()) sel.append(ServiceKind::SophonVoice);
    if (m_captionsCheck->isChecked()) sel.append(ServiceKind::SonioxCaptions);
    auto *b = m_controller->budget();
    qint64 rate = b->combinedHourlyRateMicroUsd(sel);
    BudgetSnapshot snap = b->snapshot(m_controller->takeId(), sel, m_controller->activeRunElapsedSeconds());
    m_priceSummary->setText(
        tr("Estimated rate: ~%1/h · Monthly spendable: %2 / %3 · Limiting: %4\n"
           "Note: Local estimates cannot guarantee provider invoice totals. Silence on live connections can still accrue charges.")
            .arg(formatMicroUsd(rate, 3), formatMicroUsd(snap.spendableMicroUsd),
                 formatMicroUsd(snap.monthlyLimitMicroUsd), snap.limitingFactor));
}

// -----------------------------------------------------------------------------
// ResourcesDialog
// -----------------------------------------------------------------------------
ResourcesDialog::ResourcesDialog(ConversationController *controller, QWidget *parent)
    : QDialog(parent), m_controller(controller) {
    setWindowTitle(tr("Orato Resources, Spending Ledger & Limits"));
    resize(760, 620);
    setStyleSheet("QDialog { background: #0f171e; color: #f8fafc; }");

    auto *root = new QVBoxLayout(this);
    root->setSpacing(10);

    auto *moneyBox = new QGroupBox(tr("Money & Budget Meter (App-wide Ledger)"), this);
    auto *mLay = new QVBoxLayout(moneyBox);
    m_moneySummary = new QLabel(moneyBox);
    m_moneySummary->setStyleSheet("font-family: monospace; font-size: 12px; color: #5eead4;");
    m_moneySummary->setWordWrap(true);
    mLay->addWidget(m_moneySummary);
    m_timeSummary = new QLabel(moneyBox);
    m_timeSummary->setStyleSheet("font-family: monospace; font-size: 11px; color: #fbbf24;");
    m_timeSummary->setWordWrap(true);
    mLay->addWidget(m_timeSummary);
    root->addWidget(moneyBox);

    m_serviceTable = new QTableWidget(0, 4, this);
    m_serviceTable->setHorizontalHeaderLabels({tr("Service"), tr("Month Spend"), tr("Today (s)"), tr("Month (s)")});
    m_serviceTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_serviceTable->setMaximumHeight(130);
    root->addWidget(m_serviceTable);

    auto *compBox = new QGroupBox(tr("Computer & Archive Resources"), this);
    auto *cLay = new QVBoxLayout(compBox);
    m_computerSummary = new QLabel(compBox);
    m_computerSummary->setStyleSheet("font-family: monospace; font-size: 11px; color: #cbd5e1;");
    m_computerSummary->setWordWrap(true);
    cLay->addWidget(m_computerSummary);
    root->addWidget(compBox);

    auto *limBox = new QGroupBox(tr("Editable Limits (Defaults to $0.00 paid allowance)"), this);
    auto *form = new QFormLayout(limBox);
    BudgetLimits cur = (m_controller && m_controller->budget()) ? m_controller->budget()->limits() : BudgetLimits{};

    auto mkUsd = [&](qint64 microUsd) {
        auto *sb = new QDoubleSpinBox(limBox);
        sb->setRange(0.0, 10000.0);
        sb->setDecimals(2);
        sb->setSingleStep(0.25);
        sb->setPrefix("$");
        sb->setValue(microUsd / 1'000'000.0);
        return sb;
    };
    m_monthlySpin = mkUsd(cur.monthlyLimitMicroUsd);
    m_dailySpin = mkUsd(cur.dailyLimitMicroUsd);
    m_takeSpin = mkUsd(cur.perTakeLimitMicroUsd);
    m_reqSpin = mkUsd(cur.perRequestLimitMicroUsd);
    m_reserveSpin = mkUsd(cur.reserveMicroUsd);
    m_textCapSpin = mkUsd(cur.monthlyTextLimitMicroUsd);

    m_dailyMinSpin = new QSpinBox(limBox);
    m_dailyMinSpin->setRange(0, 1440);
    m_dailyMinSpin->setValue(cur.dailyLiveMinutesLimit);
    m_dailyMinSpin->setSpecialValueText(tr("No limit"));
    m_dailyMinSpin->setSuffix(tr(" min/day"));

    m_dataMbSpin = new QDoubleSpinBox(limBox);
    m_dataMbSpin->setRange(0, 1000000);
    m_dataMbSpin->setValue(cur.maxDataBytesPerMonth / (1024.0 * 1024.0));
    m_dataMbSpin->setSpecialValueText(tr("Unlimited"));
    m_dataMbSpin->setSuffix(tr(" MB/month"));

    m_strictPricingCheck = new QCheckBox(tr("Strict pricing mode (block unknown or stale rates)"), limBox);
    m_strictPricingCheck->setChecked(cur.strictPricingMode);

    m_cutoffActionCombo = new QComboBox(limBox);
    m_cutoffActionCombo->addItem(tr("Pause all on shared limit"), static_cast<int>(BudgetCutoffAction::PauseAll));
    m_cutoffActionCombo->addItem(tr("Keep recording locally on budget cutoff"), static_cast<int>(BudgetCutoffAction::KeepRecordingLocally));
    m_cutoffActionCombo->setCurrentIndex(cur.cutoffAction == BudgetCutoffAction::KeepRecordingLocally ? 1 : 0);

    m_tzEdit = new QLineEdit(cur.timeZoneId, limBox);

    auto *row1 = new QHBoxLayout();
    row1->addWidget(new QLabel(tr("Monthly:"), limBox)); row1->addWidget(m_monthlySpin);
    row1->addWidget(new QLabel(tr("Daily:"), limBox)); row1->addWidget(m_dailySpin);
    row1->addWidget(new QLabel(tr("Reserve:"), limBox)); row1->addWidget(m_reserveSpin);
    form->addRow(row1);

    auto *row2 = new QHBoxLayout();
    row2->addWidget(new QLabel(tr("Per-take:"), limBox)); row2->addWidget(m_takeSpin);
    row2->addWidget(new QLabel(tr("Per-req:"), limBox)); row2->addWidget(m_reqSpin);
    row2->addWidget(new QLabel(tr("Text/mo:"), limBox)); row2->addWidget(m_textCapSpin);
    form->addRow(row2);

    auto *row3 = new QHBoxLayout();
    row3->addWidget(m_dailyMinSpin);
    row3->addWidget(m_dataMbSpin);
    row3->addWidget(m_tzEdit);
    form->addRow(row3);
    form->addRow(m_strictPricingCheck);
    form->addRow(tr("Cutoff action:"), m_cutoffActionCombo);

    auto *presetBtn = new QPushButton(tr("Load $5/mo example values (25 min/day · $0.75 text · $0.65 reserve)"), limBox);
    connect(presetBtn, &QPushButton::clicked, this, [this]() {
        BudgetLimits p = BudgetLimits::illustrativeFiveDollarPlan();
        m_monthlySpin->setValue(p.monthlyLimitMicroUsd / 1e6);
        m_dailySpin->setValue(p.dailyLimitMicroUsd / 1e6);
        m_takeSpin->setValue(p.perTakeLimitMicroUsd / 1e6);
        m_reqSpin->setValue(p.perRequestLimitMicroUsd / 1e6);
        m_reserveSpin->setValue(p.reserveMicroUsd / 1e6);
        m_textCapSpin->setValue(p.monthlyTextLimitMicroUsd / 1e6);
        m_dailyMinSpin->setValue(p.dailyLiveMinutesLimit);
    });
    form->addRow(presetBtn);
    root->addWidget(limBox);

    auto *btnRow = new QHBoxLayout();
    auto *csvBtn = new QPushButton(tr("Export CSV…"), this);
    connect(csvBtn, &QPushButton::clicked, this, [this]() {
        QString p = QFileDialog::getSaveFileName(this, tr("Export Usage CSV"), QStringLiteral("orato-usage.csv"), tr("CSV (*.csv)"));
        if (!p.isEmpty() && m_controller && m_controller->budget()) {
            m_controller->budget()->exportCsv(p);
        }
    });
    btnRow->addWidget(csvBtn);

    auto *jsonBtn = new QPushButton(tr("Export JSON…"), this);
    connect(jsonBtn, &QPushButton::clicked, this, [this]() {
        QString p = QFileDialog::getSaveFileName(this, tr("Export Usage JSON"), QStringLiteral("orato-usage.json"), tr("JSON (*.json)"));
        if (!p.isEmpty() && m_controller && m_controller->budget()) {
            m_controller->budget()->exportJson(p);
        }
    });
    btnRow->addWidget(jsonBtn);
    btnRow->addStretch();

    auto *closeBtn = new QPushButton(tr("Close"), this);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    btnRow->addWidget(closeBtn);

    auto *saveBtn = new QPushButton(tr("Save Limits"), this);
    saveBtn->setStyleSheet("background: #34d399; color: #052e16; font-weight: 800; padding: 6px 14px;");
    connect(saveBtn, &QPushButton::clicked, this, [this]() {
        applyLimits();
        refreshDisplay();
    });
    btnRow->addWidget(saveBtn);
    root->addLayout(btnRow);

    refreshDisplay();
}

void ResourcesDialog::applyLimits() {
    if (!m_controller || !m_controller->budget()) return;
    BudgetLimits l = m_controller->budget()->limits();
    l.monthlyLimitMicroUsd = static_cast<qint64>(std::llround(m_monthlySpin->value() * 1'000'000.0));
    l.dailyLimitMicroUsd = static_cast<qint64>(std::llround(m_dailySpin->value() * 1'000'000.0));
    l.perTakeLimitMicroUsd = static_cast<qint64>(std::llround(m_takeSpin->value() * 1'000'000.0));
    l.perRequestLimitMicroUsd = static_cast<qint64>(std::llround(m_reqSpin->value() * 1'000'000.0));
    l.reserveMicroUsd = static_cast<qint64>(std::llround(m_reserveSpin->value() * 1'000'000.0));
    l.monthlyTextLimitMicroUsd = static_cast<qint64>(std::llround(m_textCapSpin->value() * 1'000'000.0));
    l.dailyLiveMinutesLimit = m_dailyMinSpin->value();
    l.maxDataBytesPerMonth = static_cast<qint64>(std::llround(m_dataMbSpin->value() * 1024.0 * 1024.0));
    l.strictPricingMode = m_strictPricingCheck->isChecked();
    l.cutoffAction = static_cast<BudgetCutoffAction>(m_cutoffActionCombo->currentData().toInt());
    l.timeZoneId = m_tzEdit->text().trimmed().isEmpty() ? QStringLiteral("UTC") : m_tzEdit->text().trimmed();
    m_controller->budget()->setLimits(l);
}

void ResourcesDialog::refreshDisplay() {
    if (!m_controller) return;
    if (auto *b = m_controller->budget()) {
        BudgetSnapshot snap = b->snapshot(m_controller->takeId(),
                                          m_controller->activeServices(),
                                          m_controller->activeRunElapsedSeconds());
        m_moneySummary->setText(
            QString("Budget: %1  |  Reported: %2  |  Pending: %3  |  Reserved: %4  |  Reserve: %5  |  Spendable: %6\n"
                    "Rate: ~%7/h  |  Projected month-end: %8  |  Limiting factor: %9\n"
                    "Disclaimer: Local estimates cannot guarantee the final provider invoice.")
                .arg(formatMicroUsd(snap.monthlyLimitMicroUsd),
                     formatMicroUsd(snap.reportedMicroUsd),
                     formatMicroUsd(snap.pendingMicroUsd),
                     formatMicroUsd(snap.reservedMicroUsd),
                     formatMicroUsd(snap.unallocatedReserveMicroUsd),
                     formatMicroUsd(snap.spendableMicroUsd),
                     formatMicroUsd(snap.currentHourlyRateMicroUsd, 3),
                     formatMicroUsd(snap.projectedMonthEndMicroUsd),
                     snap.limitingFactor));
        QString remDaily = (snap.remainingDailySeconds >= 0)
            ? formatDurationUs(snap.remainingDailySeconds * 1'000'000LL, false)
            : tr("none");
        m_timeSummary->setText(
            QString("Remaining minutes (budget): ~%1 min  |  Daily live time left: %2  |  Used today: %3")
                .arg(snap.estimatedRemainingMinutes)
                .arg(remDaily, formatDurationUs(snap.usedDailySeconds * 1'000'000LL, false)));

        const QList<ServiceKind> svcs = {ServiceKind::SophonVoice, ServiceKind::SonioxCaptions, ServiceKind::OpenRouterText};
        m_serviceTable->setRowCount(svcs.size());
        for (int r = 0; r < svcs.size(); ++r) {
            m_serviceTable->setItem(r, 0, new QTableWidgetItem(toString(svcs[r])));
            m_serviceTable->setItem(r, 1, new QTableWidgetItem(formatMicroUsd(snap.spendMonthByService.value(svcs[r], 0), 4)));
            m_serviceTable->setItem(r, 2, new QTableWidgetItem(QString::number(snap.connectedSecondsToday.value(svcs[r], 0))));
            m_serviceTable->setItem(r, 3, new QTableWidgetItem(QString::number(snap.connectedSecondsMonth.value(svcs[r], 0))));
        }
    }

    if (auto *rm = m_controller->resources()) {
        ResourceSnapshot rs = rm->sampleNow();
        QString projDisk = (rs.projectedRemainingSec >= 0) ? formatDurationUs(rs.projectedRemainingSec * 1'000'000LL, false) : tr("unknown");
        m_computerSummary->setText(
            QString("CPU: %1%  |  RAM (RSS): %2 MB  |  Net Up/Down: %3 / %4 KB  |  Dropped blocks: %5\n"
                    "Archive size: %6 MB  |  Free disk: %7 GB  |  Est. time to disk floor: %8  |  Status: %9%10")
                .arg(rs.cpuPercent, 0, 'f', 1)
                .arg(rs.rssBytes / (1024 * 1024))
                .arg(rs.networkUploadBytes / 1024)
                .arg(rs.networkDownloadBytes / 1024)
                .arg(rs.droppedBlocks)
                .arg(rs.archiveSizeBytes / (1024.0 * 1024.0), 0, 'f', 2)
                .arg(rs.freeDiskBytes / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2)
                .arg(projDisk, rs.constrainedResource, rs.throttleRedraws ? tr(" (waveform redraws throttled)") : QString()));
    }
}

// -----------------------------------------------------------------------------
// AskAiPreviewDialog
// -----------------------------------------------------------------------------
AskAiPreviewDialog::AskAiPreviewDialog(ConversationController *controller,
                                       const QString &userDraft,
                                       const QList<ThreadMessage> &recentContext,
                                       QWidget *parent)
    : QDialog(parent), m_controller(controller), m_userDraft(userDraft), m_context(recentContext) {
    setWindowTitle(tr("Ask AI (OpenRouter) — Preview Context & Cost"));
    resize(560, 460);
    setStyleSheet("QDialog { background: #0f171e; color: #f8fafc; }");

    auto *root = new QVBoxLayout(this);
    root->addWidget(new QLabel(tr("<b>Authorize ONE text request only.</b> Mic, Sophon, and Soniox stay OFF. Local notes are excluded by default."), this));

    auto *form = new QFormLayout();
    m_modelEdit = new QLineEdit(m_controller ? m_controller->settings().openRouterModel : QStringLiteral("deepseek/deepseek-v4.1-flash-1214"), this);
    form->addRow(tr("Model:"), m_modelEdit);
    m_maxTokensSpin = new QSpinBox(this);
    m_maxTokensSpin->setRange(64, 4096);
    m_maxTokensSpin->setValue(m_controller ? m_controller->settings().openRouterMaxOutputTokens : 600);
    form->addRow(tr("Max output tokens:"), m_maxTokensSpin);
    root->addLayout(form);

    // Render ACTUAL OpenRouter privacy policy flags (never hardcoded green text — Phase 6!)
    const bool reqZdr = m_controller ? m_controller->settings().openRouterRequireZdr : true;
    const bool denyCol = m_controller ? m_controller->settings().openRouterDenyDataCollection : true;
    const QString policyTxt = tr("Privacy policy: Zero Data Retention (ZDR) %1 · Data collection %2 · Fallbacks denied (fail closed).")
        .arg(reqZdr ? tr("REQUIRED") : tr("NOT required"),
             denyCol ? tr("DENY") : tr("ALLOWED"));
    m_policyLabel = new QLabel(policyTxt, this);
    m_policyLabel->setStyleSheet((reqZdr && denyCol)
        ? "color: #6ee7b7; font-size: 11px;"
        : "color: #fbbf24; font-size: 11px; font-weight: 700;");
    m_policyLabel->setWordWrap(true);
    root->addWidget(m_policyLabel);

    root->addWidget(new QLabel(tr("Context messages to include (click to inspect full text; uncheck to exclude):"), this));
    m_ctxList = new QListWidget(this);
    for (const auto &m : m_context) {
        auto *item = new QListWidgetItem(QString("[%1] %2").arg(toString(m.role).toUpper(), m.text.left(100)), m_ctxList);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        // Local notes excluded by default!
        item->setCheckState(m.origin == TurnOrigin::TypedLocalNote ? Qt::Unchecked : Qt::Checked);
    }
    root->addWidget(m_ctxList, 1);

    m_ctxPreview = new QPlainTextEdit(this);
    m_ctxPreview->setReadOnly(true);
    m_ctxPreview->setMaximumHeight(88);
    m_ctxPreview->setPlaceholderText(tr("Full outgoing text of the selected context message appears here…"));
    root->addWidget(m_ctxPreview);
    connect(m_ctxList, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < m_context.size()) m_ctxPreview->setPlainText(m_context[row].text);
        else m_ctxPreview->clear();
    });
    if (m_ctxList->count() > 0) {
        m_ctxList->setCurrentRow(0);
    }

    m_costLabel = new QLabel(this);
    m_costLabel->setStyleSheet("background: #102a34; border: 1px solid #265161; padding: 8px; border-radius: 6px; font-family: monospace; color: #fbbf24;");
    root->addWidget(m_costLabel);

    auto *btns = new QHBoxLayout();
    auto *cancelBtn = new QPushButton(tr("Cancel"), this);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    btns->addWidget(cancelBtn);
    btns->addStretch();
    auto *sendBtn = new QPushButton(tr("Send text request"), this);
    sendBtn->setStyleSheet("background: #2563eb; color: white; font-weight: 700; padding: 6px 14px;");
    connect(sendBtn, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(sendBtn);
    root->addLayout(btns);

    connect(m_maxTokensSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, &AskAiPreviewDialog::updateEstimate);
    connect(m_modelEdit, &QLineEdit::textChanged, this, &AskAiPreviewDialog::updateEstimate);
    connect(m_ctxList, &QListWidget::itemChanged, this, &AskAiPreviewDialog::updateEstimate);
    updateEstimate();
}

QList<QPair<QString, QString>> AskAiPreviewDialog::selectedContextMessages() const {
    QList<QPair<QString, QString>> out;
    for (int i = 0; i < m_ctxList->count() && i < m_context.size(); ++i) {
        if (m_ctxList->item(i)->checkState() == Qt::Checked) {
            out.append({m_context[i].role == SpeakerRole::Assistant ? QStringLiteral("assistant") : QStringLiteral("user"),
                        m_context[i].text});
        }
    }
    return out;
}

QStringList AskAiPreviewDialog::selectedContextIds() const {
    QStringList out;
    for (int i = 0; i < m_ctxList->count() && i < m_context.size(); ++i) {
        if (m_ctxList->item(i)->checkState() == Qt::Checked) out.append(m_context[i].id);
    }
    return out;
}

int AskAiPreviewDialog::maxOutputTokens() const { return m_maxTokensSpin->value(); }
QString AskAiPreviewDialog::model() const { return m_modelEdit->text().trimmed(); }

void AskAiPreviewDialog::updateEstimate() {
    qint64 chars = m_userDraft.size();
    for (const auto &p : selectedContextMessages()) chars += p.second.size();
    qint64 estIn = 100 + chars / 3;
    if (m_controller && m_controller->budget()) {
        bool known = false;
        qint64 cost = m_controller->budget()->estimateTextCostMicroUsd(model(), estIn, maxOutputTokens(), &known);
        m_costLabel->setText(tr("Est. input: ~%1 tokens · Max output: %2 tokens · Max reserve: %3%4")
                                 .arg(estIn).arg(maxOutputTokens()).arg(formatMicroUsd(cost, 4))
                                 .arg(known ? QString() : tr(" (UNKNOWN RATE)")));
    }
}

// -----------------------------------------------------------------------------
// ReviewDrawerDialog
// -----------------------------------------------------------------------------
ReviewDrawerDialog::ReviewDrawerDialog(ConversationController *controller,
                                       const QString &cueId,
                                       QWidget *parent)
    : QDialog(parent), m_controller(controller), m_cueId(cueId) {
    setWindowTitle(tr("Review & Corrections"));
    resize(620, 440);
    setStyleSheet("QDialog { background: #0f171e; color: #f8fafc; }");

    auto *root = new QVBoxLayout(this);
    m_cueHeader = new QLabel(this);
    m_cueHeader->setWordWrap(true);
    m_cueHeader->setStyleSheet("background: #102a34; padding: 10px; border-radius: 6px; font-size: 13px; color: #f8fafc;");
    root->addWidget(m_cueHeader);

    m_feedbackList = new QListWidget(this);
    m_feedbackList->setWordWrap(true);
    root->addWidget(m_feedbackList, 1);

    m_noteLabel = new QLabel(tr("Note: Text-only feedback never grades pronunciation, stress, or intonation. Retries create a linked new take."), this);
    m_noteLabel->setStyleSheet("color: #94a3b8; font-size: 11px;");
    m_noteLabel->setWordWrap(true);
    root->addWidget(m_noteLabel);

    auto *btnRow = new QHBoxLayout();
    auto *origBtn = new QPushButton(tr("Hear original"), this);
    auto *exchBtn = new QPushButton(tr("Hear exchange"), this);
    auto *replyBtn = new QPushButton(tr("Hear reply"), this);
    auto *ttsBtn = new QPushButton(tr("Synthetic example"), this);
    auto *retryBtn = new QPushButton(tr("Record retry (linked take)"), this);
    auto *cloudBtn = new QPushButton(tr("Run OpenRouter review…"), this);

    btnRow->addWidget(origBtn);
    btnRow->addWidget(exchBtn);
    btnRow->addWidget(replyBtn);
    btnRow->addWidget(ttsBtn);
    btnRow->addWidget(retryBtn);
    btnRow->addWidget(cloudBtn);
    root->addLayout(btnRow);

    connect(origBtn, &QPushButton::clicked, this, [this]() {
        TranscriptCue c;
        if (m_controller && m_controller->timeline()->cueById(m_cueId, c)) {
            emit hearOriginalRequested(c.startUs, c.endUs);
        }
    });
    connect(exchBtn, &QPushButton::clicked, this, [this]() {
        TranscriptCue c;
        if (m_controller && m_controller->timeline()->cueById(m_cueId, c)) {
            emit hearExchangeRequested(c.startUs, c.endUs);
        }
    });
    connect(replyBtn, &QPushButton::clicked, this, [this]() {
        int r = m_feedbackList->currentRow();
        auto items = m_controller ? m_controller->timeline()->feedbackForCue(m_cueId) : QList<FeedbackItem>{};
        if (r >= 0 && r < items.size() && !items[r].replyCueIds.isEmpty()) {
            emit hearReplyRequested(items[r].replyCueIds.first());
        }
    });
    connect(ttsBtn, &QPushButton::clicked, this, [this]() {
        int r = m_feedbackList->currentRow();
        auto items = m_controller ? m_controller->timeline()->feedbackForCue(m_cueId) : QList<FeedbackItem>{};
        if (r >= 0 && r < items.size()) {
            emit generateSyntheticExampleRequested(items[r].id, items[r].suggestion);
        }
    });
    connect(retryBtn, &QPushButton::clicked, this, [this]() {
        int r = m_feedbackList->currentRow();
        auto items = m_controller ? m_controller->timeline()->feedbackForCue(m_cueId) : QList<FeedbackItem>{};
        QString fid = (r >= 0 && r < items.size()) ? items[r].id : QString();
        emit recordRetryRequested(fid, m_cueId);
    });
    connect(cloudBtn, &QPushButton::clicked, this, [this]() {
        TranscriptCue c;
        if (m_controller && m_controller->timeline()->cueById(m_cueId, c)) {
            emit runCloudReviewRequested(m_cueId, c.currentRevision);
        }
    });

    reload();
}

void ReviewDrawerDialog::reload() {
    if (!m_controller) return;
    TranscriptCue c;
    if (!m_controller->timeline()->cueById(m_cueId, c)) {
        m_cueHeader->setText(tr("Cue not found."));
        return;
    }
    m_cueHeader->setText(QString("<b>%1</b> · %2–%3 · Rev %4 (%5)<br>%6")
                             .arg(toString(c.role).toUpper(),
                                  formatDurationUs(c.startUs),
                                  formatDurationUs(c.endUs))
                             .arg(c.currentRevision)
                             .arg(c.currentSource(),
                                  c.isMissingCaption ? tr("(No caption — audio available)") : c.currentText()));
    m_feedbackList->clear();
    auto items = m_controller->timeline()->feedbackForCue(m_cueId);
    for (const auto &it : items) {
        QString status = it.validated ? tr("✓ validated") : (tr("✗ rejected: ") + it.validationError);
        QString txt = QString("[%1] %2 (rev %3 · %4)\nQuote: \"%5\"\nSuggestion: \"%6\"\nReason: %7%8")
            .arg(shortCode(it.category), toString(it.category))
            .arg(it.revision)
            .arg(status, it.quote, it.suggestion, it.reason,
                 it.retryTakeId.isEmpty() ? QString() : QString("\nLinked retry: %1").arg(it.retryTakeId));
        m_feedbackList->addItem(txt);
    }
    if (items.isEmpty()) {
        m_feedbackList->addItem(tr("No corrections yet for this cue. Use 'Run OpenRouter review…' when authorized."));
    } else {
        m_feedbackList->setCurrentRow(0);
    }
}

// -----------------------------------------------------------------------------
// ExportDialog
// -----------------------------------------------------------------------------
ExportDialog::ExportDialog(ConversationController *controller, QWidget *parent)
    : QDialog(parent), m_controller(controller) {
    setWindowTitle(tr("Export Conversation Take"));
    resize(560, 480);
    setStyleSheet("QDialog { background: #0f171e; color: #f8fafc; }");

    auto *root = new QVBoxLayout(this);
    auto *form = new QFormLayout();

    m_levelCombo = new QComboBox(this);
    m_levelCombo->addItem(tr("Listen (conversation.wav only)"), static_cast<int>(ExportLevel::Listen));
    m_levelCombo->addItem(tr("Study (aligned stems + VTT + Markdown + feedback)"), static_cast<int>(ExportLevel::Study));
    m_levelCombo->addItem(tr("Full archive (all 4 tracks + logs + checksums + README)"), static_cast<int>(ExportLevel::FullArchive));
    m_levelCombo->addItem(tr("Thread only (chat.md + messages.jsonl)"), static_cast<int>(ExportLevel::ThreadOnly));
    m_levelCombo->setCurrentIndex(1);
    form->addRow(tr("Export level:"), m_levelCombo);

    m_zip64Check = new QCheckBox(tr("Package as ZIP64 archive (.zip)"), this);
    form->addRow(m_zip64Check);
    m_sentMicCheck = new QCheckBox(tr("Use cleaned Sent mic instead of raw mic for mix"), this);
    form->addRow(m_sentMicCheck);
    m_includeLocalNotesCheck = new QCheckBox(tr("Include private Local notes"), this);
    form->addRow(m_includeLocalNotesCheck);
    m_includeSessionMdCheck = new QCheckBox(tr("Include session Markdown notes (note.md)"), this);
    form->addRow(m_includeSessionMdCheck);

    m_redactEdit = new QLineEdit(this);
    m_redactEdit->setPlaceholderText(tr("Optional comma-separated terms to redact in text files"));
    form->addRow(tr("Redact text literals:"), m_redactEdit);
    auto *redWarn = new QLabel(tr("Note: Text redaction applies to VTT, JSON, JSONL, and Markdown only — spoken WAV audio remains unchanged."), this);
    redWarn->setStyleSheet("color: #fbbf24; font-size: 10px;");
    redWarn->setWordWrap(true);
    form->addRow(redWarn);

    auto *destRow = new QHBoxLayout();
    m_destEdit = new QLineEdit(QDir::homePath() + "/orato-export", this);
    auto *browseBtn = new QPushButton(tr("Browse…"), this);
    connect(browseBtn, &QPushButton::clicked, this, [this]() {
        QString path = m_zip64Check->isChecked()
            ? QFileDialog::getSaveFileName(this, tr("Save ZIP64 Archive"), m_destEdit->text() + ".zip", tr("ZIP (*.zip)"))
            : QFileDialog::getExistingDirectory(this, tr("Choose Export Directory"), m_destEdit->text());
        if (!path.isEmpty()) m_destEdit->setText(path);
    });
    destRow->addWidget(m_destEdit, 1);
    destRow->addWidget(browseBtn);
    form->addRow(tr("Destination:"), destRow);
    root->addLayout(form);

    m_previewLabel = new QLabel(this);
    m_previewLabel->setStyleSheet("color: #5eead4; font-weight: 600;");
    root->addWidget(m_previewLabel);
    m_fileList = new QListWidget(this);
    root->addWidget(m_fileList, 1);

    auto *btns = new QHBoxLayout();
    auto *cancelBtn = new QPushButton(tr("Cancel"), this);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    btns->addWidget(cancelBtn);
    btns->addStretch();
    auto *expBtn = new QPushButton(tr("Export"), this);
    expBtn->setStyleSheet("background: #34d399; color: #052e16; font-weight: 800; padding: 6px 16px;");
    connect(expBtn, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(expBtn);
    root->addLayout(btns);

    connect(m_levelCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ExportDialog::updatePreview);
    connect(m_zip64Check, &QCheckBox::toggled, this, &ExportDialog::updatePreview);
    connect(m_includeSessionMdCheck, &QCheckBox::toggled, this, &ExportDialog::updatePreview);
    connect(m_includeLocalNotesCheck, &QCheckBox::toggled, this, &ExportDialog::updatePreview);
    updatePreview();
}

ExportOptions ExportDialog::options() const {
    ExportOptions opt;
    opt.level = static_cast<ExportLevel>(m_levelCombo->currentData().toInt());
    opt.asZip64 = m_zip64Check->isChecked();
    opt.useSentMicForMix = m_sentMicCheck->isChecked();
    opt.includePrivateLocalNotes = m_includeLocalNotesCheck->isChecked();
    opt.includeSessionMarkdown = m_includeSessionMdCheck->isChecked();
    for (const auto &t : m_redactEdit->text().split(',', Qt::SkipEmptyParts)) {
        opt.redactLiterals.append(t.trimmed());
    }
    return opt;
}

QString ExportDialog::destinationPath() const {
    return m_destEdit->text().trimmed();
}

void ExportDialog::updatePreview() {
    if (!m_controller) return;
    ExportInventory inv = SessionExporter::previewExport(m_controller->sessionDirectory(),
                                                         m_controller->takeDirectory(),
                                                         options());
    m_previewLabel->setText(tr("Inventory preview: %1 (credentials excluded)").arg(inv.summary));
    m_fileList->clear();
    m_fileList->addItems(inv.files);
}

} // namespace OratoV2
