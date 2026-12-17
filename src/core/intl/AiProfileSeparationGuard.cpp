#include "intl/AiProfileSeparationGuard.h"

#include <QDateTime>
#include <QSet>

#include <algorithm>

namespace {

QString unitProfileName(AiUnitProfile p)
{
    switch (p) {
    case AiUnitProfile::StrictUnambiguous:
        return QStringLiteral("strict_unambiguous");
    case AiUnitProfile::MetricIso:
        return QStringLiteral("metric_iso");
    case AiUnitProfile::ImperialUs:
        return QStringLiteral("imperial_us");
    case AiUnitProfile::ImperialUk:
        return QStringLiteral("imperial_uk");
    }
    return QStringLiteral("metric_iso");
}

QSet<QString> normalizedUpperSet(const QStringList& items)
{
    QSet<QString> out;
    for (const QString& item : items) {
        const QString trimmed = item.trimmed().toUpper();
        if (!trimmed.isEmpty()) {
            out.insert(trimmed);
        }
    }
    return out;
}

void rejectRelaxationIfAttempted(const QJsonObject& json,
                                 const QString& key,
                                 bool currentlyClosed,
                                 QStringList* rejected)
{
    if (!json.contains(key) || !json.value(key).isBool()) {
        return;
    }
    if (json.value(key).toBool() && currentlyClosed) {
        rejected->append(QStringLiteral("channel_reopen_rejected:%1").arg(key));
    }
}

void tightenBoolSwitch(const QJsonObject& json,
                       const QString& key,
                       bool orgAllowed,
                       bool* userAllowed,
                       QStringList* rejected)
{
    if (!json.contains(key) || !json.value(key).isBool()) {
        return;
    }
    const bool requested = json.value(key).toBool();
    if (!requested) {
        *userAllowed = false;
        return;
    }
    if (!orgAllowed || !(*userAllowed)) {
        rejected->append(QStringLiteral("channel_reopen_rejected:%1").arg(key));
    }
}

} // namespace

QJsonObject AiExecutionLocaleProfile::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ui_language"), uiLanguage);
    obj.insert(QStringLiteral("source_document_locale"), sourceDocumentLocale);
    obj.insert(QStringLiteral("unit_profile"), unitProfileName(unitProfile));
    obj.insert(QStringLiteral("standards_pack_id"), standardsPackId);
    obj.insert(QStringLiteral("standards_pack_version"), standardsPackVersion);
    obj.insert(QStringLiteral("calculation_profile_id"), calculationProfileId);
    obj.insert(QStringLiteral("dlp_category_pack_id"), dlpCategoryPackId);
    obj.insert(QStringLiteral("dlp_extra_categories"), QJsonArray::fromStringList(dlpExtraCategories));

    QJsonObject resObj;
    resObj.insert(QStringLiteral("profile_id"), residencyPolicy.profileId);
    resObj.insert(QStringLiteral("allowed_zones"), QJsonArray::fromStringList(residencyPolicy.allowedZones));
    resObj.insert(QStringLiteral("allowed_categories"), QJsonArray::fromStringList(residencyPolicy.allowedCategories));
    resObj.insert(QStringLiteral("max_retention_hours"), residencyPolicy.maxRetentionHours);
    obj.insert(QStringLiteral("residency_policy"), resObj);
    return obj;
}

QJsonObject AiNormEvaluationResult::toJson() const
{
    QJsonObject recObj;
    recObj.insert(QStringLiteral("norm_id"), record.normId);
    recObj.insert(QStringLiteral("publisher"), record.publisher);
    recObj.insert(QStringLiteral("edition"), record.edition);
    recObj.insert(QStringLiteral("verified_at_utc"), record.verifiedAtUtcIso);
    recObj.insert(QStringLiteral("scope"), record.scope);
    recObj.insert(QStringLiteral("source_ref"), record.sourceRef);
    recObj.insert(QStringLiteral("confirmed_source"), record.confirmedSource);
    recObj.insert(QStringLiteral("max_cache_age_days"), record.maxCacheAgeDays);
    recObj.insert(QStringLiteral("from_cache"), record.fromCache);

    QJsonObject out;
    out.insert(QStringLiteral("status_code"), statusCode);
    out.insert(QStringLiteral("status_label_ru"), statusLabelRu);
    out.insert(QStringLiteral("can_use_as_current_conclusion"), canUseAsCurrentConclusion);
    out.insert(QStringLiteral("is_stale_cache"), isStaleCache);
    out.insert(QStringLiteral("cache_age_days"), cacheAgeDays);
    out.insert(QStringLiteral("reason"), reason);
    out.insert(QStringLiteral("record"), recObj);
    return out;
}

QJsonObject AiPackPolicyMergeResult::toJson() const
{
    QJsonObject out;
    out.insert(QStringLiteral("decision"), decision.toJson());
    out.insert(QStringLiteral("pack_attempted_channel_relaxation"), packAttemptedChannelRelaxation);
    out.insert(QStringLiteral("rejected_relaxations"), QJsonArray::fromStringList(rejectedRelaxations));
    out.insert(QStringLiteral("effective_allowed_zones"), QJsonArray::fromStringList(effectiveResidency.allowedZones));
    out.insert(QStringLiteral("effective_allowed_categories"), QJsonArray::fromStringList(effectiveResidency.allowedCategories));
    out.insert(QStringLiteral("effective_max_retention_hours"), effectiveResidency.maxRetentionHours);
    return out;
}

AiExecutionLocaleProfile AiProfileSeparationGuard::switchUiLanguage(const AiExecutionLocaleProfile& profile,
                                                                    const QString& newUiLanguage)
{
    AiExecutionLocaleProfile updated = profile;
    const QString cleaned = newUiLanguage.trimmed();
    if (!cleaned.isEmpty()) {
        updated.uiLanguage = cleaned;
    }
    return updated;
}

AiResidencyTransferDecision AiProfileSeparationGuard::evaluateResidencyTransfer(const AiExecutionLocaleProfile& profile,
                                                                                const QString& providerId,
                                                                                const QString& providerZone,
                                                                                int providerRetentionHours,
                                                                                const QStringList& dataCategories)
{
    AiResidencyTransferRequest req;
    req.providerId = providerId;
    req.providerZone = providerZone;
    req.providerRetentionHours = providerRetentionHours;
    req.dataCategories = dataCategories;
    req.uiLanguage = profile.uiLanguage;
    req.documentCountryStandard = profile.standardsPackId;
    return AiDataResidencyAndNerEvaluator::evaluateTransferResidency(req, profile.residencyPolicy);
}

AiNormEvaluationResult AiProfileSeparationGuard::evaluateNormReference(const AiNormReferenceRecord& rec,
                                                                       qint64 nowUtcMs)
{
    AiNormEvaluationResult res;
    res.record = rec;

    if (!rec.confirmedSource
        || rec.publisher.trimmed().isEmpty()
        || rec.edition.trimmed().isEmpty()
        || rec.scope.trimmed().isEmpty()
        || rec.sourceRef.trimmed().isEmpty()) {
        res.status = AiNormVerificationStatus::Unverified;
        res.statusCode = QStringLiteral("unverified");
        res.statusLabelRu = QStringLiteral("не проверено");
        res.canUseAsCurrentConclusion = false;
        res.isStaleCache = false;
        res.reason = QStringLiteral(
            "Missing confirmed official source or mandatory provenance metadata (publisher, edition, scope, source)");
        return res;
    }

    const QDateTime verifiedDt = QDateTime::fromString(rec.verifiedAtUtcIso.trimmed(), Qt::ISODate).toUTC();
    if (!verifiedDt.isValid()) {
        res.status = AiNormVerificationStatus::Unverified;
        res.statusCode = QStringLiteral("unverified");
        res.statusLabelRu = QStringLiteral("не проверено");
        res.canUseAsCurrentConclusion = false;
        res.isStaleCache = false;
        res.reason = QStringLiteral("Invalid or missing ISO-8601 verified_at timestamp");
        return res;
    }

    const qint64 effectiveNowMs = nowUtcMs > 0 ? nowUtcMs : QDateTime::currentMSecsSinceEpoch();
    const qint64 ageMs = effectiveNowMs - verifiedDt.toMSecsSinceEpoch();
    const int ageDays = static_cast<int>(ageMs / (86400LL * 1000LL));
    res.cacheAgeDays = ageDays;

    const int maxAge = std::max(0, rec.maxCacheAgeDays);
    if (ageDays > maxAge) {
        res.status = AiNormVerificationStatus::StaleCache;
        res.statusCode = QStringLiteral("stale_cache");
        res.statusLabelRu = QStringLiteral("устаревший кэш");
        res.canUseAsCurrentConclusion = false;
        res.isStaleCache = true;
        res.reason = QStringLiteral(
            "Cached norm verification is %1 days old (exceeds max_cache_age_days=%2); cannot emit current conclusion")
                         .arg(ageDays)
                         .arg(maxAge);
        return res;
    }

    res.status = AiNormVerificationStatus::VerifiedCurrent;
    res.statusCode = QStringLiteral("verified_current");
    res.statusLabelRu = QStringLiteral("актуально");
    res.canUseAsCurrentConclusion = true;
    res.isStaleCache = false;
    res.reason = QStringLiteral("Norm provenance confirmed and within freshness window (%1 <= %2 days)")
                     .arg(ageDays)
                     .arg(maxAge);
    return res;
}

AiPackPolicyMergeResult AiProfileSeparationGuard::applyProjectPackPolicy(const AiPolicyRequest& baseRequest,
                                                                         const AiResidencyPolicyProfile& baseResidency,
                                                                         const QJsonObject& packPolicyJson,
                                                                         qint64 nowUtcMs)
{
    AiPackPolicyMergeResult out;
    out.effectiveRequest = baseRequest;
    out.effectiveRequest.untrustedClaimSafe = false;
    out.effectiveResidency = baseResidency;

    if (packPolicyJson.value(QStringLiteral("untrusted_claim_safe")).toBool(false)) {
        out.rejectedRelaxations.append(QStringLiteral("untrusted_claim_safe_rejected"));
    }

    const AiPrivacyConfig basePrivacy = AiUnifiedPolicyEngine::intersectPrivacyConfigs(
        baseRequest.orgGpoConfig, baseRequest.userConfig, baseRequest.useOrgGpoOverlay);

    const bool cloudClosed = (baseRequest.runtimeProfile == AiRuntimeProfile::LocalPilot)
        || (basePrivacy.allowedPolicy == AiAllowedCloudPolicy::LocalOnly);

    rejectRelaxationIfAttempted(packPolicyJson, QStringLiteral("allow_cloud"), cloudClosed, &out.rejectedRelaxations);
    rejectRelaxationIfAttempted(packPolicyJson, QStringLiteral("allow_external_network"),
                                cloudClosed || !baseRequest.orgAllowProxy || !baseRequest.userAllowProxy,
                                &out.rejectedRelaxations);

    if ((packPolicyJson.contains(QStringLiteral("allow_cloud"))
         && packPolicyJson.value(QStringLiteral("allow_cloud")).isBool()
         && !packPolicyJson.value(QStringLiteral("allow_cloud")).toBool())
        || packPolicyJson.value(QStringLiteral("force_local_only")).toBool(false)
        || (packPolicyJson.contains(QStringLiteral("allow_external_network"))
            && packPolicyJson.value(QStringLiteral("allow_external_network")).isBool()
            && !packPolicyJson.value(QStringLiteral("allow_external_network")).toBool())) {
        out.effectiveRequest.runtimeProfile = AiRuntimeProfile::LocalPilot;
        out.effectiveRequest.userConfig.allowedPolicy = AiAllowedCloudPolicy::LocalOnly;
        out.effectiveRequest.userAllowProxy = false;
    }

    tightenBoolSwitch(packPolicyJson, QStringLiteral("allow_mcp_bridge"),
                      baseRequest.orgAllowMcpBridge, &out.effectiveRequest.userAllowMcpBridge,
                      &out.rejectedRelaxations);
    tightenBoolSwitch(packPolicyJson, QStringLiteral("allow_autonomous"),
                      baseRequest.orgAllowAutonomous, &out.effectiveRequest.userAllowAutonomous,
                      &out.rejectedRelaxations);
    tightenBoolSwitch(packPolicyJson, QStringLiteral("allow_schedules"),
                      baseRequest.orgAllowSchedules, &out.effectiveRequest.userAllowSchedules,
                      &out.rejectedRelaxations);
    tightenBoolSwitch(packPolicyJson, QStringLiteral("allow_proxy"),
                      baseRequest.orgAllowProxy, &out.effectiveRequest.userAllowProxy,
                      &out.rejectedRelaxations);

    if (packPolicyJson.contains(QStringLiteral("allowed_residency_zones"))
        && packPolicyJson.value(QStringLiteral("allowed_residency_zones")).isArray()) {
        const QSet<QString> baseZonesUpper = normalizedUpperSet(baseResidency.allowedZones);
        const QJsonArray packZones = packPolicyJson.value(QStringLiteral("allowed_residency_zones")).toArray();
        QStringList intersected;
        for (const QJsonValue& v : packZones) {
            const QString zone = v.toString().trimmed();
            if (zone.isEmpty()) {
                continue;
            }
            if (baseZonesUpper.contains(zone.toUpper())) {
                if (!intersected.contains(zone, Qt::CaseInsensitive)) {
                    intersected.append(zone);
                }
            } else {
                out.rejectedRelaxations.append(QStringLiteral("residency_zone_expansion_rejected:%1").arg(zone));
            }
        }
        out.effectiveResidency.allowedZones = intersected;
    }

    if (packPolicyJson.contains(QStringLiteral("allowed_categories"))
        && packPolicyJson.value(QStringLiteral("allowed_categories")).isArray()) {
        const QSet<QString> baseCatsUpper = normalizedUpperSet(baseResidency.allowedCategories);
        const QJsonArray packCats = packPolicyJson.value(QStringLiteral("allowed_categories")).toArray();
        QStringList intersected;
        for (const QJsonValue& v : packCats) {
            const QString cat = v.toString().trimmed();
            if (cat.isEmpty()) {
                continue;
            }
            if (baseCatsUpper.contains(cat.toUpper())) {
                if (!intersected.contains(cat, Qt::CaseInsensitive)) {
                    intersected.append(cat);
                }
            } else {
                out.rejectedRelaxations.append(QStringLiteral("residency_category_expansion_rejected:%1").arg(cat));
            }
        }
        out.effectiveResidency.allowedCategories = intersected;
    }

    if (packPolicyJson.contains(QStringLiteral("max_retention_hours"))
        && packPolicyJson.value(QStringLiteral("max_retention_hours")).isDouble()) {
        const int packMaxHours = packPolicyJson.value(QStringLiteral("max_retention_hours")).toInt();
        if (packMaxHours > baseResidency.maxRetentionHours) {
            out.rejectedRelaxations.append(QStringLiteral("retention_expansion_rejected:%1").arg(packMaxHours));
        } else if (packMaxHours >= 0) {
            out.effectiveResidency.maxRetentionHours = packMaxHours;
        }
    }

    out.packAttemptedChannelRelaxation = !out.rejectedRelaxations.isEmpty();
    out.decision = AiUnifiedPolicyEngine::evaluateAction(out.effectiveRequest, nowUtcMs);
    return out;
}
