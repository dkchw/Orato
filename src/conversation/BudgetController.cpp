#include "BudgetController.h"
#include "SecurityUtils.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

namespace OratoV2 {

// -----------------------------------------------------------------------------
// Serialization
// -----------------------------------------------------------------------------
QJsonObject ServicePricing::toJson() const {
    return QJsonObject{
        {"service", toString(service)},
        {"model", model},
        {"version", version},
        {"updatedUtc", updatedUtc},
        {"microUsdPerHour", microUsdPerHour},
        {"microUsdPerMillionInputTokens", microUsdPerMillionInputTokens},
        {"microUsdPerMillionOutputTokens", microUsdPerMillionOutputTokens},
        {"maxStaleHours", maxStaleHours},
        {"isKnown", isKnown}
    };
}

ServicePricing ServicePricing::fromJson(const QJsonObject &obj) {
    ServicePricing p;
    p.service = serviceKindFromString(obj["service"].toString());
    p.model = obj["model"].toString();
    p.version = obj["version"].toString();
    p.updatedUtc = obj["updatedUtc"].toString();
    p.microUsdPerHour = obj["microUsdPerHour"].toInteger(0);
    p.microUsdPerMillionInputTokens = obj["microUsdPerMillionInputTokens"].toInteger(0);
    p.microUsdPerMillionOutputTokens = obj["microUsdPerMillionOutputTokens"].toInteger(0);
    p.maxStaleHours = obj["maxStaleHours"].toInteger(24 * 30);
    p.isKnown = obj["isKnown"].toBool(false);
    return p;
}

BudgetLimits BudgetLimits::illustrativeFiveDollarPlan() {
    BudgetLimits l;
    l.monthlyLimitMicroUsd = 5'000'000;      // $5.00/mo example
    l.dailyLimitMicroUsd = 500'000;          // $0.50/day cap
    l.perTakeLimitMicroUsd = 300'000;        // $0.30/take cap
    l.perRequestLimitMicroUsd = 100'000;     // $0.10/request cap
    l.reserveMicroUsd = 650'000;             // $0.65 reserve
    l.dailyLiveMinutesLimit = 25;            // 25 live min/day
    l.monthlyTextLimitMicroUsd = 750'000;    // $0.75/mo text ceiling
    l.perServiceDailyMicroUsd[static_cast<int>(ServiceKind::SophonVoice)] = 300'000;
    l.perServiceDailyMicroUsd[static_cast<int>(ServiceKind::SonioxCaptions)] = 150'000;
    l.perServiceDailyMicroUsd[static_cast<int>(ServiceKind::OpenRouterText)] = 150'000;
    l.strictPricingMode = true;
    return l;
}

QJsonObject BudgetLimits::toJson() const {
    QJsonArray warnArr;
    for (int w : warningThresholds) warnArr.append(w);
    QJsonObject svcObj;
    for (int i = 0; i < 4; ++i) {
        svcObj[toString(static_cast<ServiceKind>(i))] = perServiceDailyMicroUsd[i];
    }
    return QJsonObject{
        {"monthlyLimitMicroUsd", monthlyLimitMicroUsd},
        {"dailyLimitMicroUsd", dailyLimitMicroUsd},
        {"perTakeLimitMicroUsd", perTakeLimitMicroUsd},
        {"perRequestLimitMicroUsd", perRequestLimitMicroUsd},
        {"reserveMicroUsd", reserveMicroUsd},
        {"perServiceDailyMicroUsd", svcObj},
        {"dailyLiveMinutesLimit", dailyLiveMinutesLimit},
        {"monthlyTextLimitMicroUsd", monthlyTextLimitMicroUsd},
        {"strictPricingMode", strictPricingMode},
        {"billingIntervalSec", billingIntervalSec},
        {"closeMarginMicroUsd", closeMarginMicroUsd},
        {"timeZoneId", timeZoneId},
        {"maxDataBytesPerMonth", maxDataBytesPerMonth},
        {"cutoffAction", cutoffAction == BudgetCutoffAction::KeepRecordingLocally ? "keep_recording_locally" : "pause_all"},
        {"warningThresholds", warnArr}
    };
}

BudgetLimits BudgetLimits::fromJson(const QJsonObject &obj) {
    BudgetLimits l;
    l.monthlyLimitMicroUsd = obj["monthlyLimitMicroUsd"].toInteger(0);
    l.dailyLimitMicroUsd = obj["dailyLimitMicroUsd"].toInteger(0);
    l.perTakeLimitMicroUsd = obj["perTakeLimitMicroUsd"].toInteger(0);
    l.perRequestLimitMicroUsd = obj["perRequestLimitMicroUsd"].toInteger(0);
    l.reserveMicroUsd = obj["reserveMicroUsd"].toInteger(0);
    QJsonObject svcObj = obj["perServiceDailyMicroUsd"].toObject();
    for (int i = 0; i < 4; ++i) {
        l.perServiceDailyMicroUsd[i] = svcObj[toString(static_cast<ServiceKind>(i))].toInteger(0);
    }
    l.dailyLiveMinutesLimit = obj["dailyLiveMinutesLimit"].toInt(0);
    l.monthlyTextLimitMicroUsd = obj["monthlyTextLimitMicroUsd"].toInteger(0);
    l.strictPricingMode = obj["strictPricingMode"].toBool(true);
    l.billingIntervalSec = std::max<qint64>(1, obj["billingIntervalSec"].toInteger(60));
    l.closeMarginMicroUsd = std::max<qint64>(0, obj["closeMarginMicroUsd"].toInteger(5000));
    l.timeZoneId = obj["timeZoneId"].toString("UTC");
    l.maxDataBytesPerMonth = obj["maxDataBytesPerMonth"].toInteger(0);
    l.cutoffAction = (obj["cutoffAction"].toString() == "keep_recording_locally")
        ? BudgetCutoffAction::KeepRecordingLocally : BudgetCutoffAction::PauseAll;
    QJsonArray warnArr = obj["warningThresholds"].toArray();
    if (!warnArr.isEmpty()) {
        l.warningThresholds.clear();
        for (const auto &v : warnArr) l.warningThresholds.append(v.toInt());
    }
    return l;
}

// -----------------------------------------------------------------------------
// BudgetController
// -----------------------------------------------------------------------------
BudgetController::BudgetController(const QString &ledgerFilePath, IClock *clock, QObject *parent)
    : QObject(parent)
    , m_ledgerPath(ledgerFilePath)
    , m_clock(clock ? clock : &m_defaultClock) {
    installReferencePricingCatalog();
    if (QFile::exists(m_ledgerPath)) {
        load();
    }
}

void BudgetController::installReferencePricingCatalog() {
    std::lock_guard<std::mutex> lock(m_mutex);
    // Fixed catalog quote date — NEVER reset updatedUtc to today on every launch (Phase 6)!
    static const QString kCatalogDateUtc = QStringLiteral("2026-12-20T00:00:00Z");
    m_pricing.clear();

    // Reference planning estimates (NOT guaranteed rates or consent to spend)
    // Sophon v2: $10 / 3,571 min = ~$0.0028/min = $0.168/hour = 168,000 micro-USD/hour
    m_pricing.append({ServiceKind::SophonVoice, QStringLiteral("sophon-realtime-v2"),
                      QStringLiteral("ref-2026-12-20"), kCatalogDateUtc, 168'000, 0, 0, 24 * 30, true});

    // Soniox v6: ~$0.12/hour = 120,000 micro-USD/hour
    m_pricing.append({ServiceKind::SonioxCaptions, QStringLiteral("stt-rt-v6"),
                      QStringLiteral("ref-2026-12-20"), kCatalogDateUtc, 120'000, 0, 0, 24 * 30, true});

    // OpenRouter shipped default estimate (conservative planning rate; update from live quote!)
    m_pricing.append({ServiceKind::OpenRouterText, QStringLiteral("deepseek/deepseek-v4.1-flash-1214"),
                      QStringLiteral("ref-2026-12-20"), kCatalogDateUtc, 0, 500'000, 1'500'000, 24 * 30, true});

    // Fallback planning rate labeled explicitly as default
    m_pricing.append({ServiceKind::OpenRouterText, QStringLiteral("default"),
                      QStringLiteral("ref-2026-12-20"), kCatalogDateUtc, 0, 1'000'000, 3'000'000, 24 * 30, true});
}

bool BudgetController::load() {
    QFile f(m_ledgerPath);
    if (!f.exists()) return true;
    if (!f.open(QIODevice::ReadOnly)) return false;
    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) return false;

    std::lock_guard<std::mutex> lock(m_mutex);
    QJsonObject root = doc.object();
    m_limits = BudgetLimits::fromJson(root["limits"].toObject());

    QJsonArray pArr = root["pricing"].toArray();
    if (!pArr.isEmpty()) {
        m_pricing.clear();
        for (const auto &v : pArr) m_pricing.append(ServicePricing::fromJson(v.toObject()));
    }

    m_records.clear();
    QSet<QString> seenIds;
    for (const auto &v : root["records"].toArray()) {
        UsageRecord r = UsageRecord::fromJson(v.toObject());
        if (!r.id.isEmpty() && !seenIds.contains(r.id)) {
            seenIds.insert(r.id);
            m_records.append(r);
        }
    }

    m_dataBytesByMonth.clear();
    QJsonObject dataObj = root["dataBytesByMonth"].toObject();
    for (auto it = dataObj.constBegin(); it != dataObj.constEnd(); ++it) {
        m_dataBytesByMonth[it.key()] = it.value().toInteger(0);
    }
    return true;
}

bool BudgetController::saveLocked() {
    QJsonArray pArr;
    for (const auto &p : m_pricing) pArr.append(p.toJson());
    QJsonArray rArr;
    for (const auto &r : m_records) rArr.append(r.toJson());
    QJsonObject dObj;
    for (auto it = m_dataBytesByMonth.constBegin(); it != m_dataBytesByMonth.constEnd(); ++it) {
        dObj[it.key()] = it.value();
    }
    QJsonObject root{
        {"schema", kLedgerSchemaVersion},
        {"updatedUtc", m_clock->utcNow().toString(Qt::ISODateWithMs)},
        {"limits", m_limits.toJson()},
        {"pricing", pArr},
        {"records", rArr},
        {"dataBytesByMonth", dObj}
    };
    return SecurityUtils::writeFileAtomic(m_ledgerPath,
                                          QJsonDocument(root).toJson(QJsonDocument::Indented),
                                          true);
}

bool BudgetController::save() {
    std::lock_guard<std::mutex> lock(m_mutex);
    return saveLocked();
}

void BudgetController::setLimits(const BudgetLimits &limits) {
    BudgetSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_limits = limits;
        saveLocked();
    }
    snap = snapshot();
    emit budgetChanged(snap);
}

BudgetLimits BudgetController::limits() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_limits;
}

void BudgetController::setPricing(const ServicePricing &pricing) {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (auto &p : m_pricing) {
        if (p.service == pricing.service && p.model == pricing.model) {
            p = pricing;
            saveLocked();
            return;
        }
    }
    m_pricing.append(pricing);
    saveLocked();
}

ServicePricing BudgetController::pricingFor(ServiceKind service, const QString &model) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const auto &p : m_pricing) {
        if (p.service == service && p.model == model) return p;
    }
    for (const auto &p : m_pricing) {
        if (p.service == service && p.model == "default") return p;
    }
    for (const auto &p : m_pricing) {
        if (p.service == service) return p;
    }
    ServicePricing unknown;
    unknown.service = service;
    unknown.model = model;
    unknown.isKnown = false;
    return unknown;
}

QList<ServicePricing> BudgetController::allPricing() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_pricing;
}

bool BudgetController::isPricingFresh(const ServicePricing &p) const {
    if (!p.isKnown) return false;
    if (p.updatedUtc.isEmpty()) return false;
    QDateTime updated = QDateTime::fromString(p.updatedUtc, Qt::ISODate);
    if (!updated.isValid()) return false;
    qint64 ageSecs = updated.secsTo(m_clock->utcNow());
    return ageSecs >= -3600 && ageSecs <= p.maxStaleHours * 3600LL;
}

QString BudgetController::dayKeyForUtc(const QDateTime &utc) const {
    QTimeZone tz(m_limits.timeZoneId.toUtf8());
    if (!tz.isValid()) tz = QTimeZone::UTC;
    return utc.toTimeZone(tz).date().toString(QStringLiteral("yyyy-MM-dd"));
}

QString BudgetController::monthKeyForUtc(const QDateTime &utc) const {
    QTimeZone tz(m_limits.timeZoneId.toUtf8());
    if (!tz.isValid()) tz = QTimeZone::UTC;
    return utc.toTimeZone(tz).date().toString(QStringLiteral("yyyy-MM"));
}

QString BudgetController::currentDayKey() const {
    return dayKeyForUtc(m_clock->utcNow());
}

QString BudgetController::currentMonthKey() const {
    return monthKeyForUtc(m_clock->utcNow());
}

qint64 BudgetController::estimateTextCostMicroUsd(const QString &model, qint64 inputTokens, qint64 maxOutputTokens, bool *outPriceKnown) const {
    ServicePricing p = pricingFor(ServiceKind::OpenRouterText, model);
    if (outPriceKnown) *outPriceKnown = p.isKnown && (!m_limits.strictPricingMode || isPricingFresh(p));
    if (!p.isKnown) return 0;
    qint64 inCost = (std::max<qint64>(0, inputTokens) * p.microUsdPerMillionInputTokens + 999'999) / 1'000'000;
    qint64 outCost = (std::max<qint64>(0, maxOutputTokens) * p.microUsdPerMillionOutputTokens + 999'999) / 1'000'000;
    return inCost + outCost;
}

qint64 BudgetController::combinedHourlyRateMicroUsd(const QList<ServiceKind> &services) const {
    qint64 total = 0;
    for (auto s : services) {
        if (s == ServiceKind::LocalRecording || s == ServiceKind::OpenRouterText) continue;
        ServicePricing p = pricingFor(s);
        total += p.microUsdPerHour;
    }
    return total;
}

qint64 BudgetController::computeSpendableLocked(const QString &takeId,
                                                ServiceKind service,
                                                QString *limitingFactorOut,
                                                bool isTextRoute) const {
    QString day = dayKeyForUtc(m_clock->utcNow());
    QString month = monthKeyForUtc(m_clock->utcNow());

    if (m_limits.monthlyLimitMicroUsd <= 0) {
        if (limitingFactorOut) *limitingFactorOut = QStringLiteral("zero_allowance");
        return 0;
    }

    qint64 monthUsed = 0;
    qint64 dayUsed = 0;
    qint64 takeUsed = 0;
    qint64 svcDayUsed = 0;
    qint64 textMonthUsed = 0;

    for (const auto &r : m_records) {
        if (r.state == "released") continue;
        qint64 charge = 0;
        if (r.state == "reported" && r.reportedMicroUsd >= 0) charge = r.reportedMicroUsd;
        else if (r.state == "pending") charge = std::max(r.estimatedMicroUsd, r.reportedMicroUsd >= 0 ? r.reportedMicroUsd : 0);
        else if (r.state == "reserved") charge = r.reservedMicroUsd;
        else charge = r.estimatedMicroUsd;

        if (r.billingPeriodMonth == month) {
            monthUsed += charge;
            if (r.service == ServiceKind::OpenRouterText) textMonthUsed += charge;
        }
        if (r.billingPeriodDay == day) {
            dayUsed += charge;
            if (r.service == service) svcDayUsed += charge;
        }
        if (!takeId.isEmpty() && r.takeId == takeId) {
            takeUsed += charge;
        }
    }

    qint64 best = m_limits.monthlyLimitMicroUsd - monthUsed - m_limits.reserveMicroUsd;
    QString reason = QStringLiteral("monthly_budget");

    if (m_limits.dailyLimitMicroUsd > 0) {
        qint64 avail = m_limits.dailyLimitMicroUsd - dayUsed;
        if (avail < best) { best = avail; reason = QStringLiteral("daily_budget"); }
    }
    if (m_limits.perTakeLimitMicroUsd > 0 && !takeId.isEmpty()) {
        qint64 avail = m_limits.perTakeLimitMicroUsd - takeUsed;
        if (avail < best) { best = avail; reason = QStringLiteral("per_take_limit"); }
    }
    int svcIdx = static_cast<int>(service);
    if (svcIdx >= 0 && svcIdx < 4 && m_limits.perServiceDailyMicroUsd[svcIdx] > 0) {
        qint64 avail = m_limits.perServiceDailyMicroUsd[svcIdx] - svcDayUsed;
        if (avail < best) { best = avail; reason = QStringLiteral("per_service_daily_limit"); }
    }
    if (isTextRoute && m_limits.monthlyTextLimitMicroUsd > 0) {
        qint64 avail = m_limits.monthlyTextLimitMicroUsd - textMonthUsed;
        if (avail < best) { best = avail; reason = QStringLiteral("monthly_text_limit"); }
    }

    if (limitingFactorOut) *limitingFactorOut = (best > 0) ? QStringLiteral("ok") : reason;
    return std::max<qint64>(0, best);
}

ReservationResult BudgetController::reserveTextRequest(const QString &takeId,
                                                       const QString &provider,
                                                       const QString &model,
                                                       qint64 estimatedInputTokens,
                                                       qint64 maxOutputTokens) {
    ReservationResult res;
    ServicePricing pricing = pricingFor(ServiceKind::OpenRouterText, model);
    if (m_limits.strictPricingMode && !isPricingFresh(pricing)) {
        res.allowed = false;
        res.isStaleOrUnknownPrice = true;
        res.limitingFactor = pricing.isKnown ? QStringLiteral("stale_pricing") : QStringLiteral("unknown_pricing");
        res.denyReason = pricing.isKnown
            ? QStringLiteral("Pricing for model '%1' is stale. Update pricing or disable strict mode.").arg(model)
            : QStringLiteral("Pricing for model '%1' is unknown. Blocked in strict mode.").arg(model);
        return res;
    }

    qint64 cost = estimateTextCostMicroUsd(model, estimatedInputTokens, maxOutputTokens);

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_limits.monthlyLimitMicroUsd <= 0) {
        res.allowed = false;
        res.limitingFactor = QStringLiteral("zero_allowance");
        res.denyReason = QStringLiteral("Paid allowance is $0.00. Set a budget in Resources before sending a paid AI request.");
        return res;
    }
    if (m_limits.perRequestLimitMicroUsd > 0 && cost > m_limits.perRequestLimitMicroUsd) {
        res.allowed = false;
        res.limitingFactor = QStringLiteral("per_request_limit");
        res.denyReason = QStringLiteral("Estimated cost %1 exceeds per-request limit %2.")
                             .arg(formatMicroUsd(cost, 4), formatMicroUsd(m_limits.perRequestLimitMicroUsd, 4));
        return res;
    }
    if (m_limits.maxDataBytesPerMonth > 0 &&
        m_dataBytesByMonth.value(monthKeyForUtc(m_clock->utcNow()), 0) >= m_limits.maxDataBytesPerMonth) {
        res.allowed = false;
        res.limitingFactor = QStringLiteral("data_allowance_exhausted");
        res.denyReason = QStringLiteral("Monthly data allowance reached.");
        return res;
    }

    QString factor;
    qint64 spendable = computeSpendableLocked(takeId, ServiceKind::OpenRouterText, &factor, true);
    if (cost > spendable) {
        res.allowed = false;
        res.limitingFactor = factor;
        res.denyReason = QStringLiteral("Insufficient allowance (%1): need %2, spendable %3.")
                             .arg(factor, formatMicroUsd(cost, 4), formatMicroUsd(spendable, 4));
        return res;
    }

    QDateTime nowUtc = m_clock->utcNow();
    UsageRecord rec;
    rec.id = newId("res");
    rec.clientRefId = newId("cref");
    rec.service = ServiceKind::OpenRouterText;
    rec.provider = provider;
    rec.model = model;
    rec.startedAtUtc = nowUtc.toString(Qt::ISODateWithMs);
    rec.billingPeriodDay = dayKeyForUtc(nowUtc);
    rec.billingPeriodMonth = monthKeyForUtc(nowUtc);
    rec.inputTokens = estimatedInputTokens;
    rec.outputTokens = maxOutputTokens;
    rec.estimatedMicroUsd = cost;
    rec.reservedMicroUsd = cost;
    rec.state = QStringLiteral("reserved");
    rec.pricingVersion = pricing.version;
    rec.isEstimated = true;
    rec.source = QStringLiteral("local_estimate");
    rec.takeId = takeId;

    // Fail closed if durable ledger write fails (Phase 6)
    m_records.append(rec);
    if (!saveLocked()) {
        m_records.removeLast();
        res.allowed = false;
        res.limitingFactor = QStringLiteral("ledger_write_failed");
        res.denyReason = QStringLiteral("Could not write spending ledger (%1). Request blocked to prevent untracked spend.").arg(m_ledgerPath);
        return res;
    }

    res.allowed = true;
    res.reservationId = rec.id;
    res.clientRefId = rec.clientRefId;
    res.reservedMicroUsd = cost;
    res.limitingFactor = QStringLiteral("ok");
    return res;
}

ReservationResult BudgetController::reserveSttRequest(const QString &takeId,
                                                      const QString &model,
                                                      qint64 durationSec) {
    ReservationResult res;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_limits.monthlyLimitMicroUsd <= 0) {
        res.allowed = false;
        res.limitingFactor = QStringLiteral("zero_allowance");
        res.denyReason = QStringLiteral("Paid allowance is $0.00. Set a budget in Settings → Usage & Limits before using OpenRouter STT.");
        return res;
    }
    if (m_limits.maxDataBytesPerMonth > 0 &&
        m_dataBytesByMonth.value(monthKeyForUtc(m_clock->utcNow()), 0) >= m_limits.maxDataBytesPerMonth) {
        res.allowed = false;
        res.limitingFactor = QStringLiteral("data_allowance_exhausted");
        res.denyReason = QStringLiteral("Monthly data allowance reached.");
        return res;
    }

    // Conservative planning reservation ($0.36/h = 100 micro-USD/sec); replaced by provider usage.cost on response!
    const qint64 useSec = std::max<qint64>(1, durationSec);
    const qint64 estCost = useSec * 100LL;
    if (m_limits.perRequestLimitMicroUsd > 0 && estCost > m_limits.perRequestLimitMicroUsd) {
        res.allowed = false;
        res.limitingFactor = QStringLiteral("per_request_limit");
        res.denyReason = QStringLiteral("Estimated STT reservation %1 exceeds per-request limit %2.")
                             .arg(formatMicroUsd(estCost, 4), formatMicroUsd(m_limits.perRequestLimitMicroUsd, 4));
        return res;
    }

    QString factor;
    const qint64 spendable = computeSpendableLocked(takeId, ServiceKind::OpenRouterText, &factor, true);
    if (estCost > spendable) {
        res.allowed = false;
        res.limitingFactor = factor;
        res.denyReason = QStringLiteral("Insufficient allowance (%1): need %2, spendable %3.")
                             .arg(factor, formatMicroUsd(estCost, 4), formatMicroUsd(spendable, 4));
        return res;
    }

    const QDateTime nowUtc = m_clock->utcNow();
    UsageRecord rec;
    rec.id = newId("res");
    rec.clientRefId = newId("cref");
    rec.service = ServiceKind::OpenRouterText;
    rec.provider = QStringLiteral("openrouter_stt");
    rec.model = model;
    rec.startedAtUtc = nowUtc.toString(Qt::ISODateWithMs);
    rec.billingPeriodDay = dayKeyForUtc(nowUtc);
    rec.billingPeriodMonth = monthKeyForUtc(nowUtc);
    rec.connectedSeconds = static_cast<double>(useSec);
    rec.estimatedMicroUsd = estCost;
    rec.reservedMicroUsd = estCost;
    rec.state = QStringLiteral("reserved");
    rec.pricingVersion = QStringLiteral("stt-ref-2026-12-20");
    rec.isEstimated = true;
    rec.source = QStringLiteral("local_estimate");
    rec.takeId = takeId;

    m_records.append(rec);
    if (!saveLocked()) {
        m_records.removeLast();
        res.allowed = false;
        res.limitingFactor = QStringLiteral("ledger_write_failed");
        res.denyReason = QStringLiteral("Could not write spending ledger (%1). Request blocked to prevent untracked spend.").arg(m_ledgerPath);
        return res;
    }

    res.allowed = true;
    res.reservationId = rec.id;
    res.clientRefId = rec.clientRefId;
    res.reservedMicroUsd = estCost;
    res.limitingFactor = QStringLiteral("ok");
    return res;
}

ReservationResult BudgetController::reserveLiveInterval(ServiceKind service,
                                                        const QString &takeId,
                                                        const QString &provider,
                                                        const QString &model,
                                                        qint64 durationSec) {
    ReservationResult res;
    if (service == ServiceKind::LocalRecording) {
        res.allowed = true;
        res.limitingFactor = QStringLiteral("local_free");
        return res;
    }

    ServicePricing pricing = pricingFor(service, model);
    if (m_limits.strictPricingMode && !isPricingFresh(pricing)) {
        res.allowed = false;
        res.isStaleOrUnknownPrice = true;
        res.limitingFactor = pricing.isKnown ? QStringLiteral("stale_pricing") : QStringLiteral("unknown_pricing");
        res.denyReason = pricing.isKnown
            ? QStringLiteral("Pricing for %1 is stale. Update pricing in Resources.").arg(toString(service))
            : QStringLiteral("Pricing for %1 is unknown. Blocked in strict mode.").arg(toString(service));
        return res;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_limits.monthlyLimitMicroUsd <= 0) {
        res.allowed = false;
        res.limitingFactor = QStringLiteral("zero_allowance");
        res.denyReason = QStringLiteral("Paid allowance is $0.00. Only Local recording and Local notes are enabled.");
        return res;
    }

    qint64 useSec = (durationSec > 0) ? durationSec : m_limits.billingIntervalSec;
    qint64 intervalCost = (pricing.microUsdPerHour * useSec + 3599) / 3600;
    qint64 totalNeeded = intervalCost + m_limits.closeMarginMicroUsd;

    if (m_limits.maxDataBytesPerMonth > 0 &&
        m_dataBytesByMonth.value(monthKeyForUtc(m_clock->utcNow()), 0) >= m_limits.maxDataBytesPerMonth) {
        res.allowed = false;
        res.limitingFactor = QStringLiteral("data_allowance_exhausted");
        res.denyReason = QStringLiteral("Monthly data allowance reached.");
        return res;
    }

    // Count simultaneous streams in the same take as ONE practice interval (Phase 6)
    QString day = dayKeyForUtc(m_clock->utcNow());
    if (m_limits.dailyLiveMinutesLimit > 0) {
        QMap<QString, qint64> maxSecByTake;
        for (const auto &r : m_records) {
            if (r.state != "released" && r.billingPeriodDay == day &&
                (r.service == ServiceKind::SophonVoice || r.service == ServiceKind::SonioxCaptions)) {
                QString key = r.takeId.isEmpty() ? r.id : r.takeId;
                qint64 sec = static_cast<qint64>(std::ceil(r.connectedSeconds));
                maxSecByTake[key] = std::max(maxSecByTake.value(key, 0), sec);
            }
        }
        qint64 usedSecToday = 0;
        for (qint64 v : maxSecByTake) usedSecToday += v;
        if (usedSecToday >= m_limits.dailyLiveMinutesLimit * 60LL) {
            res.allowed = false;
            res.limitingFactor = QStringLiteral("daily_time_limit");
            res.denyReason = QStringLiteral("Daily live allowance (%1 min) exhausted.").arg(m_limits.dailyLiveMinutesLimit);
            return res;
        }
    }

    QString factor;
    qint64 spendable = computeSpendableLocked(takeId, service, &factor, false);
    if (totalNeeded > spendable) {
        res.allowed = false;
        res.limitingFactor = factor;
        res.denyReason = QStringLiteral("Insufficient allowance (%1): need %2 (incl. close margin), spendable %3.")
                             .arg(factor, formatMicroUsd(totalNeeded, 4), formatMicroUsd(spendable, 4));
        return res;
    }

    QDateTime nowUtc = m_clock->utcNow();
    UsageRecord rec;
    rec.id = newId("res");
    rec.clientRefId = newId("cref");
    rec.service = service;
    rec.provider = provider;
    rec.model = model;
    rec.startedAtUtc = nowUtc.toString(Qt::ISODateWithMs);
    rec.billingPeriodDay = day;
    rec.billingPeriodMonth = monthKeyForUtc(nowUtc);
    rec.estimatedMicroUsd = intervalCost;
    rec.reservedMicroUsd = totalNeeded;
    rec.state = QStringLiteral("reserved");
    rec.pricingVersion = pricing.version;
    rec.isEstimated = true;
    rec.source = QStringLiteral("local_estimate");
    rec.takeId = takeId;

    // Fail closed if durable ledger write fails (Phase 6)
    m_records.append(rec);
    if (!saveLocked()) {
        m_records.removeLast();
        res.allowed = false;
        res.limitingFactor = QStringLiteral("ledger_write_failed");
        res.denyReason = QStringLiteral("Could not write spending ledger (%1). Request blocked to prevent untracked spend.").arg(m_ledgerPath);
        return res;
    }

    res.allowed = true;
    res.reservationId = rec.id;
    res.clientRefId = rec.clientRefId;
    res.reservedMicroUsd = totalNeeded;
    res.limitingFactor = QStringLiteral("ok");
    return res;
}

bool BudgetController::markPending(const QString &reservationId,
                                   qint64 estimatedMicroUsd,
                                   double connectedSeconds,
                                   qint64 inputTokens,
                                   qint64 outputTokens,
                                   qint64 cachedTokens) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto &r : m_records) {
            if (r.id == reservationId || r.clientRefId == reservationId) {
                if (r.state == "reported") return false; // never regress reported charge!
                r.state = QStringLiteral("pending");
                r.estimatedMicroUsd = std::max<qint64>(0, estimatedMicroUsd);
                r.reservedMicroUsd = 0;
                r.connectedSeconds = std::max(r.connectedSeconds, connectedSeconds);
                if (inputTokens > 0) r.inputTokens = inputTokens;
                if (outputTokens > 0) r.outputTokens = outputTokens;
                if (cachedTokens > 0) r.cachedTokens = cachedTokens;
                r.endedAtUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
                saveLocked();
                changed = true;
                break;
            }
        }
    }
    if (changed) {
        auto snap = snapshot();
        emit budgetChanged(snap);
    }
    return changed;
}

bool BudgetController::releaseReservation(const QString &reservationId, const QString &) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto &r : m_records) {
            if (r.id == reservationId || r.clientRefId == reservationId) {
                if (r.state != "reserved") return false; // only unspent reservations can be released
                r.state = QStringLiteral("released");
                r.reservedMicroUsd = 0;
                r.estimatedMicroUsd = 0;
                r.endedAtUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
                saveLocked();
                changed = true;
                break;
            }
        }
    }
    if (changed) emit budgetChanged(snapshot());
    return changed;
}

bool BudgetController::reconcileReportedCharge(const QString &idOrClientRef,
                                               qint64 reportedMicroUsd,
                                               const QString &providerRequestId,
                                               qint64 inputTokens,
                                               qint64 outputTokens,
                                               qint64 cachedTokens,
                                               const QString &source) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto &r : m_records) {
            if (r.id == idOrClientRef || r.clientRefId == idOrClientRef ||
                (!providerRequestId.isEmpty() && r.providerRequestId == providerRequestId)) {
                // Idempotent: ignore duplicate reconciliation once reported
                if (r.state == "reported" && r.reportedMicroUsd == reportedMicroUsd) {
                    return false;
                }
                r.state = QStringLiteral("reported");
                r.reportedMicroUsd = std::max<qint64>(0, reportedMicroUsd);
                r.reservedMicroUsd = 0;
                r.isEstimated = false;
                r.source = source;
                if (!providerRequestId.isEmpty()) r.providerRequestId = providerRequestId;
                if (inputTokens >= 0) r.inputTokens = inputTokens;
                if (outputTokens >= 0) r.outputTokens = outputTokens;
                if (cachedTokens >= 0) r.cachedTokens = cachedTokens;
                if (r.endedAtUtc.isEmpty()) r.endedAtUtc = m_clock->utcNow().toString(Qt::ISODateWithMs);
                saveLocked();
                changed = true;
                break;
            }
        }
    }
    if (changed) emit budgetChanged(snapshot());
    return changed;
}

void BudgetController::recordActiveStreamElapsed(const QString &reservationId,
                                                 ServiceKind service,
                                                 qint64 elapsedSeconds,
                                                 qint64 bytesTransferred) {
    BudgetSnapshot snap;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        QDateTime nowUtc = m_clock->utcNow();
        QString day = dayKeyForUtc(nowUtc);
        QString month = monthKeyForUtc(nowUtc);
        if (bytesTransferred > 0) {
            m_dataBytesByMonth[month] = m_dataBytesByMonth.value(month, 0) + bytesTransferred;
        }

        // Cross-midnight allocation: if reservation started on a previous day, split into a new record
        for (auto &r : m_records) {
            if (r.id == reservationId) {
                if (r.billingPeriodDay != day && elapsedSeconds > 0) {
                    UsageRecord rolled;
                    rolled.id = newId("res");
                    rolled.clientRefId = r.clientRefId + "_" + day;
                    rolled.service = service;
                    rolled.provider = r.provider;
                    rolled.model = r.model;
                    rolled.startedAtUtc = nowUtc.toString(Qt::ISODateWithMs);
                    rolled.billingPeriodDay = day;
                    rolled.billingPeriodMonth = month;
                    rolled.connectedSeconds = static_cast<double>(elapsedSeconds);
                    rolled.pricingVersion = r.pricingVersion;
                    rolled.state = QStringLiteral("pending");
                    rolled.takeId = r.takeId;
                    m_records.append(rolled);
                } else {
                    r.connectedSeconds = static_cast<double>(elapsedSeconds);
                    // Update estimatedMicroUsd without double counting
                    for (const auto &p : m_pricing) {
                        if (p.service == service) {
                            r.estimatedMicroUsd = (p.microUsdPerHour * elapsedSeconds + 3599) / 3600;
                            break;
                        }
                    }
                }
                break;
            }
        }
        saveLocked();
    }
    snap = snapshot();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        evaluateWarningsLocked(snap);
    }
    emit budgetChanged(snap);
}

bool BudgetController::recordUsageEntry(const UsageRecord &record) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto &existing : m_records) {
            if ((!record.id.isEmpty() && existing.id == record.id) ||
                (!record.clientRefId.isEmpty() && existing.clientRefId == record.clientRefId)) {
                return false; // prevent duplicate ledger writes!
            }
        }
        m_records.append(record);
        saveLocked();
    }
    emit budgetChanged(snapshot());
    return true;
}

BudgetSnapshot BudgetController::snapshot(const QString &currentTakeId,
                                          const QList<ServiceKind> &activeServices,
                                          qint64 activeRunElapsedSec) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    BudgetSnapshot s;
    s.monthlyLimitMicroUsd = m_limits.monthlyLimitMicroUsd;
    s.unallocatedReserveMicroUsd = m_limits.reserveMicroUsd;

    QString day = dayKeyForUtc(m_clock->utcNow());
    QString month = monthKeyForUtc(m_clock->utcNow());

    // Simultaneous streams count once toward daily practice minutes, while provider durations remain separate (Phase 6)
    QMap<QString, qint64> maxPracticeByTakeToday;
    for (const auto &r : m_records) {
        if (r.state == "released") continue;
        qint64 charge = 0;
        if (r.state == "reported" && r.reportedMicroUsd >= 0) {
            charge = r.reportedMicroUsd;
            if (r.billingPeriodMonth == month) s.reportedMicroUsd += r.reportedMicroUsd;
        } else if (r.state == "pending") {
            charge = r.estimatedMicroUsd;
            if (r.billingPeriodMonth == month) s.pendingMicroUsd += r.estimatedMicroUsd;
        } else if (r.state == "reserved") {
            charge = r.reservedMicroUsd;
            if (r.billingPeriodMonth == month) s.reservedMicroUsd += r.reservedMicroUsd;
        } else {
            charge = r.estimatedMicroUsd;
            if (r.billingPeriodMonth == month) s.pendingMicroUsd += r.estimatedMicroUsd;
        }

        if (r.billingPeriodMonth == month) {
            s.spendMonthByService[r.service] = s.spendMonthByService.value(r.service, 0) + charge;
            s.connectedSecondsMonth[r.service] = s.connectedSecondsMonth.value(r.service, 0) + static_cast<qint64>(r.connectedSeconds);
        }
        if (r.billingPeriodDay == day) {
            s.todaySpentMicroUsd += charge;
            s.connectedSecondsToday[r.service] = s.connectedSecondsToday.value(r.service, 0) + static_cast<qint64>(r.connectedSeconds);
            if (r.service == ServiceKind::SophonVoice || r.service == ServiceKind::SonioxCaptions) {
                QString key = r.takeId.isEmpty() ? r.id : r.takeId;
                qint64 sec = static_cast<qint64>(r.connectedSeconds);
                maxPracticeByTakeToday[key] = std::max(maxPracticeByTakeToday.value(key, 0), sec);
            }
        }
        if (!currentTakeId.isEmpty() && r.takeId == currentTakeId) {
            s.currentTakeSpentMicroUsd += charge;
        }
    }
    for (qint64 v : maxPracticeByTakeToday) s.usedDailySeconds += v;

    s.usedDailySeconds = std::max(s.usedDailySeconds, activeRunElapsedSec);
    qint64 committed = s.reportedMicroUsd + s.pendingMicroUsd + s.reservedMicroUsd + s.unallocatedReserveMicroUsd;
    s.spendableMicroUsd = std::max<qint64>(0, s.monthlyLimitMicroUsd - committed);
    s.monthlyDataBytes = m_dataBytesByMonth.value(month, 0);

    // Current hourly rate
    qint64 rate = 0;
    for (auto svc : activeServices) {
        if (svc == ServiceKind::LocalRecording || svc == ServiceKind::OpenRouterText) continue;
        for (const auto &p : m_pricing) {
            if (p.service == svc) {
                rate += p.microUsdPerHour;
                break;
            }
        }
    }
    s.currentHourlyRateMicroUsd = rate;

    // Estimated remaining minutes at current rate (or default combined $0.288/h if idle)
    qint64 refRate = (rate > 0) ? rate : 288'000;
    if (refRate > 0) {
        s.estimatedRemainingMinutes = (s.spendableMicroUsd * 60LL) / refRate;
    }

    // Daily time limit remaining
    if (m_limits.dailyLiveMinutesLimit > 0) {
        qint64 limitSec = m_limits.dailyLiveMinutesLimit * 60LL;
        s.remainingDailySeconds = std::max<qint64>(0, limitSec - s.usedDailySeconds);
    }

    // Projection based on day-of-month
    int dayOfMonth = std::max(1, m_clock->utcNow().date().day());
    int daysInMonth = std::max(28, m_clock->utcNow().date().daysInMonth());
    s.projectedMonthEndMicroUsd = ((s.reportedMicroUsd + s.pendingMicroUsd) * daysInMonth) / dayOfMonth;

    // Limiting factor
    if (m_limits.monthlyLimitMicroUsd <= 0) {
        s.limitingFactor = QStringLiteral("zero_allowance");
    } else if (m_limits.maxDataBytesPerMonth > 0 && s.monthlyDataBytes >= m_limits.maxDataBytesPerMonth) {
        s.limitingFactor = QStringLiteral("data_allowance_exhausted");
    } else if (s.remainingDailySeconds == 0) {
        s.limitingFactor = QStringLiteral("daily_time_limit");
    } else if (s.spendableMicroUsd == 0) {
        s.limitingFactor = QStringLiteral("monthly_budget");
    } else {
        s.limitingFactor = QStringLiteral("ok");
    }

    if (m_limits.monthlyLimitMicroUsd > 0) {
        qint64 usedPct = ((s.reportedMicroUsd + s.pendingMicroUsd + s.reservedMicroUsd) * 100LL) / m_limits.monthlyLimitMicroUsd;
        for (int t : m_limits.warningThresholds) {
            if (usedPct >= t && t > s.highestWarningPercent) s.highestWarningPercent = t;
        }
    }
    return s;
}

void BudgetController::evaluateWarningsLocked(const BudgetSnapshot &snap) {
    QString month = monthKeyForUtc(m_clock->utcNow());
    int prev = m_lastWarningSentByMonth.value(month, 0);
    if (snap.highestWarningPercent > prev) {
        m_lastWarningSentByMonth[month] = snap.highestWarningPercent;
        emit thresholdWarning(snap.highestWarningPercent,
                              QStringLiteral("Budget usage reached %1% of monthly limit (%2 spendable).")
                                  .arg(snap.highestWarningPercent)
                                  .arg(formatMicroUsd(snap.spendableMicroUsd)));
    }
}

bool BudgetController::shouldCutoffNow(const QString &takeId,
                                       const QList<ServiceKind> &activeServices,
                                       qint64 activeRunElapsedSec,
                                       QString *reasonOut) const {
    bool hasPaid = false;
    for (auto s : activeServices) {
        if (s != ServiceKind::LocalRecording) { hasPaid = true; break; }
    }
    if (!hasPaid) return false;

    BudgetSnapshot snap = snapshot(takeId, activeServices, activeRunElapsedSec);
    if (snap.monthlyLimitMicroUsd <= 0) {
        if (reasonOut) *reasonOut = QStringLiteral("Paid allowance is $0.00.");
        return true;
    }
    if (snap.limitingFactor == "data_allowance_exhausted") {
        if (reasonOut) *reasonOut = QStringLiteral("Monthly data allowance exhausted.");
        return true;
    }
    if (snap.remainingDailySeconds == 0) {
        if (reasonOut) *reasonOut = QStringLiteral("Daily live time limit (%1 min) reached.").arg(m_limits.dailyLiveMinutesLimit);
        return true;
    }
    if (snap.spendableMicroUsd <= 0) {
        if (reasonOut) *reasonOut = QStringLiteral("Monthly budget allowance reached.");
        return true;
    }
    return false;
}

QList<UsageRecord> BudgetController::records() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_records;
}

bool BudgetController::exportJson(const QString &outPath) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    QJsonArray rArr;
    for (const auto &r : m_records) rArr.append(r.toJson());
    QJsonObject root{
        {"schema", kLedgerSchemaVersion},
        {"exportedUtc", m_clock->utcNow().toString(Qt::ISODateWithMs)},
        {"limits", m_limits.toJson()},
        {"records", rArr}
    };
    return SecurityUtils::writeFileAtomic(outPath, QJsonDocument(root).toJson(QJsonDocument::Indented), true);
}

bool BudgetController::exportCsv(const QString &outPath) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    QByteArray out = "id,clientRefId,service,provider,model,day,month,state,connectedSeconds,inputTokens,outputTokens,cachedTokens,estimatedMicroUsd,reportedMicroUsd,reservedMicroUsd,source\n";
    for (const auto &r : m_records) {
        out.append(QString("%1,%2,%3,%4,%5,%6,%7,%8,%9,%10,%11,%12,%13,%14,%15,%16\n")
            .arg(r.id, r.clientRefId, toString(r.service), r.provider, r.model,
                 r.billingPeriodDay, r.billingPeriodMonth, r.state)
            .arg(r.connectedSeconds, 0, 'f', 2)
            .arg(r.inputTokens)
            .arg(r.outputTokens)
            .arg(r.cachedTokens)
            .arg(r.estimatedMicroUsd)
            .arg(r.reportedMicroUsd)
            .arg(r.reservedMicroUsd)
            .arg(r.source)
            .toUtf8());
    }
    return SecurityUtils::writeFileAtomic(outPath, out, true);
}

} // namespace OratoV2
