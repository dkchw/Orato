#pragma once

#include <QObject>
#include <QString>
#include <QList>
#include <QMap>
#include <QTimer>
#include <QDateTime>
#include <QTimeZone>
#include <mutex>
#include "ConversationTypes.h"

namespace OratoV2 {

struct ServicePricing {
    ServiceKind service = ServiceKind::SophonVoice;
    QString model;
    QString version = QStringLiteral("2026-12-20");
    QString updatedUtc; // checked for staleness in strict mode
    qint64 microUsdPerHour = 0;         // continuous voice/caption rate (e.g. 168000 for Sophon, 120000 for Soniox)
    qint64 microUsdPerMillionInputTokens = 0;
    qint64 microUsdPerMillionOutputTokens = 0;
    qint64 maxStaleHours = 24 * 30;     // 30 days default before stale warning/block
    bool isKnown = false;               // unknown rate blocks in strict mode

    QJsonObject toJson() const;
    static ServicePricing fromJson(const QJsonObject &obj);
};

struct BudgetLimits {
    // DEFAULT: $0 paid allowance! Nothing spendable until the learner explicitly raises limits.
    qint64 monthlyLimitMicroUsd = 0;
    qint64 dailyLimitMicroUsd = 0;
    qint64 perTakeLimitMicroUsd = 0;
    qint64 perRequestLimitMicroUsd = 0;
    qint64 reserveMicroUsd = 0;
    qint64 perServiceDailyMicroUsd[4] = {0, 0, 0, 0}; // indexed by int(ServiceKind)
    int dailyLiveMinutesLimit = 0;      // e.g. 25 min in the optional $5/mo example
    qint64 monthlyTextLimitMicroUsd = 0; // optional text ceiling (e.g. $0.75)
    bool strictPricingMode = true;      // block unknown or stale prices
    qint64 billingIntervalSec = 60;     // reserve next billing interval atomically
    qint64 closeMarginMicroUsd = 5000;  // $0.005 closing teardown margin
    QString timeZoneId = QStringLiteral("UTC");
    qint64 maxDataBytesPerMonth = 0;    // 0 = unlimited
    BudgetCutoffAction cutoffAction = BudgetCutoffAction::PauseAll;

    // Warning thresholds (percent)
    QList<int> warningThresholds = {50, 80, 95};

    // Convenience helper matching the optional $5/month illustrative preset (user-chosen only!)
    static BudgetLimits illustrativeFiveDollarPlan();

    QJsonObject toJson() const;
    static BudgetLimits fromJson(const QJsonObject &obj);
};

struct BudgetSnapshot {
    qint64 monthlyLimitMicroUsd = 0;
    qint64 reportedMicroUsd = 0;
    qint64 pendingMicroUsd = 0;
    qint64 reservedMicroUsd = 0;
    qint64 unallocatedReserveMicroUsd = 0;
    qint64 spendableMicroUsd = 0;
    qint64 todaySpentMicroUsd = 0;
    qint64 currentTakeSpentMicroUsd = 0;
    qint64 currentHourlyRateMicroUsd = 0;
    qint64 estimatedRemainingMinutes = 0;
    qint64 remainingDailySeconds = -1; // -1 = no daily minute limit
    qint64 usedDailySeconds = 0;
    qint64 monthlyDataBytes = 0;
    qint64 projectedMonthEndMicroUsd = 0;
    QString limitingFactor; // e.g. "zero_allowance", "daily_time_limit", "monthly_budget", "per_request_limit", "ok"
    QMap<ServiceKind, qint64> connectedSecondsToday;
    QMap<ServiceKind, qint64> connectedSecondsMonth;
    QMap<ServiceKind, qint64> spendMonthByService;
    int highestWarningPercent = 0; // 0, 50, 80, or 95
};

struct ReservationResult {
    bool allowed = false;
    QString reservationId;
    QString clientRefId;
    qint64 reservedMicroUsd = 0;
    QString denyReason;
    QString limitingFactor;
    bool isStaleOrUnknownPrice = false;
};

// Durable app-wide spending ledger stored OUTSIDE take directories.
// Serializes all chargeable actions, atomic micro-USD reservations, reconciliation
// without double-counting, cross-midnight period allocation, and independent cutoff scheduling.
class BudgetController : public QObject {
    Q_OBJECT

public:
    explicit BudgetController(const QString &ledgerFilePath,
                              IClock *clock = nullptr,
                              QObject *parent = nullptr);
    ~BudgetController() override = default;

    QString ledgerFilePath() const { return m_ledgerPath; }
    bool load();
    bool save();

    void setLimits(const BudgetLimits &limits);
    BudgetLimits limits() const;

    void setPricing(const ServicePricing &pricing);
    ServicePricing pricingFor(ServiceKind service, const QString &model = QString()) const;
    QList<ServicePricing> allPricing() const;
    bool isPricingFresh(const ServicePricing &p) const;

    // Seed conservative default catalog rates (explicitly marked as reference estimates, never consent to spend!)
    void installReferencePricingCatalog();

    // Check and atomically reserve funds BEFORE any network dispatch or stream open.
    ReservationResult reserveTextRequest(const QString &takeId,
                                         const QString &provider,
                                         const QString &model,
                                         qint64 estimatedInputTokens,
                                         qint64 maxOutputTokens);

    // Reserve a duration-based cloud STT request (e.g. OpenRouter /api/v1/audio/transcriptions).
    // Reconciled immediately against usage.cost when the provider responds.
    ReservationResult reserveSttRequest(const QString &takeId,
                                        const QString &model,
                                        qint64 durationSec);

    ReservationResult reserveLiveInterval(ServiceKind service,
                                          const QString &takeId,
                                          const QString &provider,
                                          const QString &model,
                                          qint64 durationSec = -1);

    // Move reservation -> pending (cancelled / interrupted / in-flight waiting for invoice)
    bool markPending(const QString &reservationId,
                     qint64 estimatedMicroUsd,
                     double connectedSeconds = 0.0,
                     qint64 inputTokens = 0,
                     qint64 outputTokens = 0,
                     qint64 cachedTokens = 0);

    // Release an unused reservation (e.g., request never sent)
    bool releaseReservation(const QString &reservationId, const QString &reason = QStringLiteral("not_sent"));

    // Reconcile reported usage by reservation ID or clientRefId or providerRequestId EXACTLY ONCE.
    // Replaces estimate/reservation with reported cost; duplicate calls are idempotent!
    bool reconcileReportedCharge(const QString &idOrClientRef,
                                 qint64 reportedMicroUsd,
                                 const QString &providerRequestId = QString(),
                                 qint64 inputTokens = -1,
                                 qint64 outputTokens = -1,
                                 qint64 cachedTokens = -1,
                                 const QString &source = QStringLiteral("provider_reported"));

    // Record cross-midnight streaming duration split into correct day/month periods
    void recordActiveStreamElapsed(const QString &reservationId,
                                   ServiceKind service,
                                   qint64 elapsedSeconds,
                                   qint64 bytesTransferred = 0);

    // Add direct ledger record for testing or manual reconciliation (still idempotent by id/clientRefId)
    bool recordUsageEntry(const UsageRecord &record);

    // Live meter & cutoff check
    BudgetSnapshot snapshot(const QString &currentTakeId = QString(),
                            const QList<ServiceKind> &activeServices = {},
                            qint64 activeRunElapsedSec = 0) const;

    // Estimate text request cost in micro-USD before Send
    qint64 estimateTextCostMicroUsd(const QString &model, qint64 inputTokens, qint64 maxOutputTokens, bool *outPriceKnown = nullptr) const;
    qint64 combinedHourlyRateMicroUsd(const QList<ServiceKind> &services) const;

    // Check if an active run with given services has reached a budget/daily-time/data limit
    bool shouldCutoffNow(const QString &takeId,
                         const QList<ServiceKind> &activeServices,
                         qint64 activeRunElapsedSec,
                         QString *reasonOut = nullptr) const;

    QList<UsageRecord> records() const;

    // Export usage ledger to CSV or JSON (read-only snapshot; never modifies ledger)
    bool exportJson(const QString &outPath) const;
    bool exportCsv(const QString &outPath) const;

    // Current billing day/month strings in configured timezone
    QString currentDayKey() const;
    QString currentMonthKey() const;
    QString dayKeyForUtc(const QDateTime &utc) const;
    QString monthKeyForUtc(const QDateTime &utc) const;

signals:
    void budgetChanged(const BudgetSnapshot &snapshot);
    void thresholdWarning(int percent, const QString &message);
    void cutoffTriggered(const QString &reason, BudgetCutoffAction action);

private:
    qint64 computeSpendableLocked(const QString &takeId,
                                  ServiceKind service,
                                  QString *limitingFactorOut,
                                  bool isTextRoute = false) const;
    void evaluateWarningsLocked(const BudgetSnapshot &snap);
    bool saveLocked();

    QString m_ledgerPath;
    IClock *m_clock = nullptr;
    SystemClock m_defaultClock;

    mutable std::mutex m_mutex;
    BudgetLimits m_limits;
    QList<ServicePricing> m_pricing;
    QList<UsageRecord> m_records;
    QMap<QString, qint64> m_dataBytesByMonth;
    QMap<QString, int> m_lastWarningSentByMonth;
};

} // namespace OratoV2
