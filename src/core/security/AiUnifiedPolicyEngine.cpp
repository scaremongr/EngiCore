#include "AiUnifiedPolicyEngine.h"

#include <QDateTime>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

namespace {

AiPrivacyScope moreRestrictiveScope(AiPrivacyScope a, AiPrivacyScope b)
{
    return static_cast<int>(a) >= static_cast<int>(b) ? a : b;
}

AiAllowedCloudPolicy moreRestrictiveCloud(AiAllowedCloudPolicy a, AiAllowedCloudPolicy b)
{
    return static_cast<int>(a) >= static_cast<int>(b) ? a : b;
}

QSet<int> mergeIntSet(const QList<int> &a, const QList<int> &b)
{
    QSet<int> s(a.cbegin(), a.cend());
    for (int id : b) s.insert(id);
    return s;
}

QString computeDataScope(AiRuntimeProfile profile,
                         const AiPrivacyConfig &cfg,
                         bool hasConfidential,
                         AiProviderTrustTier tier)
{
    if (profile == AiRuntimeProfile::LocalPilot || cfg.allowedPolicy == AiAllowedCloudPolicy::LocalOnly) {
        return QStringLiteral("local_only");
    }
    if (hasConfidential && !cfg.confidentialAllowRussian) {
        return QStringLiteral("local_only");
    }
    if (cfg.allowedPolicy == AiAllowedCloudPolicy::LocalAndRussianOnly || tier == AiProviderTrustTier::RussianCloud) {
        return QStringLiteral("dlp_masked_russian_cloud");
    }
    return QStringLiteral("dlp_masked_external");
}

bool isDangerousLinkExtension(const QString &pathLower)
{
    static const QStringList kBadExts{
        QStringLiteral(".exe"), QStringLiteral(".msi"), QStringLiteral(".bat"),
        QStringLiteral(".cmd"), QStringLiteral(".ps1"), QStringLiteral(".vbs"),
        QStringLiteral(".vbe"), QStringLiteral(".js"), QStringLiteral(".jse"),
        QStringLiteral(".hta"), QStringLiteral(".scr"), QStringLiteral(".com"),
        QStringLiteral(".msc")
    };
    for (const QString &ext : kBadExts) {
        if (pathLower.endsWith(ext)) return true;
    }
    return false;
}

} // namespace

QJsonObject AiPolicyDecision::toJson() const
{
    return QJsonObject{
        {QStringLiteral("allowed"), allowed},
        {QStringLiteral("decision_code"), decisionCode},
        {QStringLiteral("winning_source"), winningSource},
        {QStringLiteral("policy_version"), policyVersion},
        {QStringLiteral("allowed_data_scope"), allowedDataScope},
        {QStringLiteral("expires_at_utc_ms"), expiresAtUtcMs},
        {QStringLiteral("reason"), reason},
        {QStringLiteral("neutralized_value"), neutralizedValue}
    };
}

AiPrivacyConfig AiUnifiedPolicyEngine::intersectPrivacyConfigs(const AiPrivacyConfig &orgCfg,
                                                               const AiPrivacyConfig &userCfg,
                                                               bool hasOrgOverlay)
{
    if (!hasOrgOverlay) {
        return userCfg;
    }
    AiPrivacyConfig eff = userCfg;
    eff.policyLockedByAdmin = orgCfg.policyLockedByAdmin || userCfg.policyLockedByAdmin;
    eff.allowedPolicy = moreRestrictiveCloud(orgCfg.allowedPolicy, userCfg.allowedPolicy);
    eff.dlpMaskingScope = moreRestrictiveScope(orgCfg.dlpMaskingScope, userCfg.dlpMaskingScope);
    eff.blockVisionScope = moreRestrictiveScope(orgCfg.blockVisionScope, userCfg.blockVisionScope);
    eff.openRouterDenyDataCollection = orgCfg.openRouterDenyDataCollection || userCfg.openRouterDenyDataCollection;
    eff.openRouterStrictZdr = orgCfg.openRouterStrictZdr || userCfg.openRouterStrictZdr;
    eff.auditLogEnabled = orgCfg.auditLogEnabled || userCfg.auditLogEnabled;
    eff.confidentialAllowRussian = orgCfg.confidentialAllowRussian && userCfg.confidentialAllowRussian;
    const QSet<int> mergedConf = mergeIntSet(orgCfg.confidentialProjectIds, userCfg.confidentialProjectIds);
    eff.confidentialProjectIds = QList<int>(mergedConf.cbegin(), mergedConf.cend());

    for (const QString &term : orgCfg.customProtectedTerms) {
        if (!eff.customProtectedTerms.contains(term, Qt::CaseInsensitive)) {
            eff.customProtectedTerms.append(term);
        }
    }
    eff.dlpMaskOrganizations = orgCfg.dlpMaskOrganizations || userCfg.dlpMaskOrganizations;
    eff.dlpMaskPeople = orgCfg.dlpMaskPeople || userCfg.dlpMaskPeople;
    eff.dlpMaskProjectsAndContracts = orgCfg.dlpMaskProjectsAndContracts || userCfg.dlpMaskProjectsAndContracts;
    eff.dlpMaskAddressesAndPaths = orgCfg.dlpMaskAddressesAndPaths || userCfg.dlpMaskAddressesAndPaths;
    eff.dlpMaskRequisitesAndContacts = orgCfg.dlpMaskRequisitesAndContacts || userCfg.dlpMaskRequisitesAndContacts;
    eff.dlpProtectWebTools = orgCfg.dlpProtectWebTools || userCfg.dlpProtectWebTools;
    eff.dlpMaskMcpBridge = orgCfg.dlpMaskMcpBridge || userCfg.dlpMaskMcpBridge;
    return eff;
}

AiPolicyDecision AiUnifiedPolicyEngine::evaluateAction(const AiPolicyRequest &req, qint64 nowUtcMs)
{
    AiPolicyDecision d;
    d.policyVersion = req.policyVersion;
    d.expiresAtUtcMs = req.expiresAtUtcMs;

    const qint64 effectiveNow = nowUtcMs > 0 ? nowUtcMs : QDateTime::currentMSecsSinceEpoch();
    if (req.expiresAtUtcMs > 0 && effectiveNow > req.expiresAtUtcMs) {
        d.allowed = false;
        d.decisionCode = QStringLiteral("policy_expired");
        d.winningSource = QStringLiteral("org_gpo");
        d.allowedDataScope = QStringLiteral("none");
        d.reason = QStringLiteral("Срок действия политического контекста истёк.");
        return d;
    }

    // Notice req.untrustedClaimSafe is deliberately NEVER consulted to relax any rule.
    Q_UNUSED(req.untrustedClaimSafe);

    const AiPrivacyConfig effCfg = intersectPrivacyConfigs(req.orgGpoConfig, req.userConfig, req.useOrgGpoOverlay);
    const AiToolExecutionContext effCtx = req.hasOrgAccessContext
        ? req.userAccessContext.intersectWith(req.orgAccessContext)
        : req.userAccessContext;

    const AiProviderTrustTier tier = req.providerProfile.baseUrl.trimmed().isEmpty()
        ? (req.externalUrl.isValid() && !req.externalUrl.host().isEmpty()
               ? AiPrivacyShield::classifyEndpointUrl(req.externalUrl.toString())
               : AiProviderTrustTier::Local)
        : AiPrivacyShield::classifyProviderTier(req.providerProfile);

    bool involvesConfidentialProj = req.hasConfidentialRecord;
    for (int pid : req.involvedProjectIds) {
        if (effCfg.confidentialProjectIds.contains(pid)) {
            involvesConfidentialProj = true;
            break;
        }
    }
    d.allowedDataScope = computeDataScope(req.runtimeProfile, effCfg, involvesConfidentialProj, tier);

    auto deny = [&](const QString &code, const QString &source, const QString &reason) {
        d.allowed = false;
        d.decisionCode = code;
        d.winningSource = source;
        d.reason = reason;
        return d;
    };

    // 1. Runtime profile LocalPilot hard-blocks all external network / bridge / schedule mutations
    if (req.runtimeProfile == AiRuntimeProfile::LocalPilot) {
        if (req.requiresExternalNetwork || req.actionEffects.testFlag(AiToolEffect::Network)) {
            return deny(QStringLiteral("local_pilot_outbound_blocked"),
                        QStringLiteral("runtime_profile"),
                        QStringLiteral("Профиль LocalPilot запрещает любые внешние сетевые запросы."));
        }
        if (req.isMcpBridge) {
            return deny(QStringLiteral("local_pilot_mcp_blocked"),
                        QStringLiteral("runtime_profile"),
                        QStringLiteral("Профиль LocalPilot блокирует внешний MCP-мост."));
        }
    }

    // 2. Role restrictions (viewer/external_agent cannot mutate project or export externally)
    const QString roleLower = req.role.trimmed().toLower();
    if (roleLower == QLatin1String("viewer")) {
        if (req.actionEffects.testFlag(AiToolEffect::MutateProject) ||
            req.actionEffects.testFlag(AiToolEffect::ScheduleMutate) ||
            req.actionEffects.testFlag(AiToolEffect::ExportFile) ||
            req.actionEffects.testFlag(AiToolEffect::ManagedLocalCad)) {
            return deny(QStringLiteral("role_insufficient"),
                        QStringLiteral("role"),
                        QStringLiteral("Роль 'viewer' допускает только операции чтения."));
        }
    }

    // 3. Organization feature gates (cannot be overridden by permissive user booleans)
    if (req.isAutonomousRun && !(req.orgAllowAutonomous && req.userAllowAutonomous)) {
        return deny(req.orgAllowAutonomous ? QStringLiteral("autonomous_disabled_by_user")
                                           : QStringLiteral("autonomous_disabled_by_org"),
                    req.orgAllowAutonomous ? QStringLiteral("user_restriction") : QStringLiteral("org_gpo"),
                    QStringLiteral("Автономное выполнение запрещено политикой безопасности."));
    }
    if ((req.isScheduledRun || req.actionEffects.testFlag(AiToolEffect::ScheduleMutate)) &&
        !(req.orgAllowSchedules && req.userAllowSchedules)) {
        return deny(req.orgAllowSchedules ? QStringLiteral("schedule_disabled_by_user")
                                          : QStringLiteral("schedule_disabled_by_org"),
                    req.orgAllowSchedules ? QStringLiteral("user_restriction") : QStringLiteral("org_gpo"),
                    QStringLiteral("Выполнение по расписанию запрещено политикой."));
    }
    if (req.isMcpBridge && !(req.orgAllowMcpBridge && req.userAllowMcpBridge)) {
        return deny(req.orgAllowMcpBridge ? QStringLiteral("mcp_bridge_disabled_by_user")
                                          : QStringLiteral("mcp_bridge_disabled_by_org"),
                    req.orgAllowMcpBridge ? QStringLiteral("user_restriction") : QStringLiteral("org_gpo"),
                    QStringLiteral("Внешний MCP-мост запрещён политикой."));
    }

    // 4. Proxy policy when external network is used
    if (req.hasProxyConfig && req.proxyConfig.mode != AiProxyConfig::DirectNoProxy &&
        !(req.orgAllowProxy && req.userAllowProxy)) {
        return deny(QStringLiteral("proxy_blocked_by_policy"),
                    req.orgAllowProxy ? QStringLiteral("user_restriction") : QStringLiteral("org_gpo"),
                    QStringLiteral("Использование корпоративного/внешнего прокси запрещено политикой."));
    }

    // 5. External cloud / confidential project & Vision checks (A05/A08)
    if (req.requiresExternalNetwork || req.actionEffects.testFlag(AiToolEffect::Network)) {
        if (!effCtx.allowNetwork) {
            return deny(QStringLiteral("channel_action_forbidden"),
                        req.hasOrgAccessContext ? QStringLiteral("org_gpo") : QStringLiteral("channel"),
                        QStringLiteral("Канал '%1' запрещает сетевые операции.").arg(req.channel));
        }
        const AiOutboundCheckResult outRes = AiPrivacyShield::checkOutboundAllowed(
            req.providerProfile, req.involvedProjectIds, effCfg, involvesConfidentialProj);
        if (!outRes.allowed) {
            return deny(involvesConfidentialProj ? QStringLiteral("project_restriction_blocked")
                                                 : QStringLiteral("org_gpo_blocked"),
                        involvesConfidentialProj ? QStringLiteral("project_restriction") : QStringLiteral("org_gpo"),
                        outRes.blockReason);
        }
        if (req.containsVisionImages && AiPrivacyShield::scopeAppliesToTier(effCfg.blockVisionScope, tier)) {
            return deny(QStringLiteral("vision_blocked_by_policy"),
                        req.useOrgGpoOverlay ? QStringLiteral("org_gpo") : QStringLiteral("user_restriction"),
                        QStringLiteral("Отправка изображений Vision во внешнее облако запрещена политикой."));
        }
    }

    // 6. Channel/access context capability checks on mutation/export/CAD/external processes
    if (req.actionEffects.testFlag(AiToolEffect::MutateProject) && !effCtx.allowProjectMutate) {
        return deny(QStringLiteral("channel_action_forbidden"), QStringLiteral("channel"),
                    QStringLiteral("Изменение проекта запрещено в текущем контексте."));
    }
    if (req.actionEffects.testFlag(AiToolEffect::ExportFile) && !effCtx.allowLocalExport) {
        return deny(QStringLiteral("channel_action_forbidden"), QStringLiteral("channel"),
                    QStringLiteral("Локальный экспорт файлов запрещён в текущем контексте."));
    }
    if (req.actionEffects.testFlag(AiToolEffect::ExternalProcess) && !effCtx.allowExternalProcesses) {
        return deny(QStringLiteral("channel_action_forbidden"), QStringLiteral("channel"),
                    QStringLiteral("Запуск внешних процессов запрещён политикой."));
    }

    d.allowed = true;
    d.decisionCode = QStringLiteral("allowed");
    d.winningSource = QStringLiteral("evaluated_ok");
    return d;
}

AiPolicyDecision AiUnifiedPolicyEngine::evaluateLinkOpen(const QUrl &url,
                                                         const AiPolicyRequest &ctx,
                                                         qint64 nowUtcMs)
{
    AiPolicyDecision d;
    d.policyVersion = ctx.policyVersion;
    d.expiresAtUtcMs = ctx.expiresAtUtcMs;

    const QString scheme = url.scheme().trimmed().toLower();
    if (scheme == QLatin1String("javascript") ||
        scheme == QLatin1String("vbscript") ||
        scheme == QLatin1String("data")) {
        d.allowed = false;
        d.decisionCode = QStringLiteral("unsafe_url_scheme_blocked");
        d.winningSource = QStringLiteral("org_gpo");
        d.allowedDataScope = QStringLiteral("none");
        d.reason = QStringLiteral("Схема ссылки '%1:' заблокирована политикой безопасности.").arg(scheme);
        return d;
    }

    if (scheme == QLatin1String("file") || (scheme.isEmpty() && !url.toString().startsWith(QLatin1Char('#')))) {
        const QString local = url.isLocalFile() ? url.toLocalFile() : url.toString();
        const QString norm = local.trimmed().toLower();
        if (norm.startsWith(QStringLiteral("\\\\")) || norm.startsWith(QStringLiteral("//"))) {
            d.allowed = false;
            d.decisionCode = QStringLiteral("unc_file_link_blocked");
            d.winningSource = QStringLiteral("org_gpo");
            d.allowedDataScope = QStringLiteral("local_only");
            d.reason = QStringLiteral("Сетевые UNC-ссылки запрещены правилами безопасности.");
            return d;
        }
        if (isDangerousLinkExtension(norm)) {
            d.allowed = false;
            d.decisionCode = QStringLiteral("executable_file_link_blocked");
            d.winningSource = QStringLiteral("org_gpo");
            d.allowedDataScope = QStringLiteral("local_only");
            d.reason = QStringLiteral("Запуск исполняемых файлов и скриптов по ссылке в Markdown запрещён.");
            return d;
        }
        d.allowed = true;
        d.decisionCode = QStringLiteral("allowed");
        d.winningSource = QStringLiteral("evaluated_ok");
        d.allowedDataScope = QStringLiteral("local_only");
        return d;
    }

    if (scheme == QLatin1String("http") || scheme == QLatin1String("https")) {
        AiPolicyRequest netReq = ctx;
        netReq.actionEffects |= AiToolEffect::Network;
        netReq.requiresExternalNetwork = true;
        netReq.externalUrl = url;
        netReq.providerProfile.baseUrl = url.toString(QUrl::RemovePath | QUrl::RemoveQuery);
        return evaluateAction(netReq, nowUtcMs);
    }

    d.allowed = false;
    d.decisionCode = QStringLiteral("unsafe_url_scheme_blocked");
    d.winningSource = QStringLiteral("org_gpo");
    d.allowedDataScope = QStringLiteral("none");
    d.reason = QStringLiteral("Неподдерживаемая схема ссылки '%1'.").arg(scheme);
    return d;
}

AiPolicyDecision AiUnifiedPolicyEngine::evaluateFormulaExport(const QString &cellValue,
                                                            const AiPolicyRequest &ctx,
                                                            bool allowSafeLocalFormulas,
                                                            qint64 nowUtcMs)
{
    AiPolicyRequest expReq = ctx;
    expReq.actionEffects |= AiToolEffect::ExportFile;
    AiPolicyDecision baseDec = evaluateAction(expReq, nowUtcMs);
    if (!baseDec.allowed) {
        return baseDec;
    }

    const QString trimmed = cellValue.trimmed();
    const bool startsWithTrigger =
        trimmed.startsWith(QLatin1Char('=')) ||
        trimmed.startsWith(QLatin1Char('+')) ||
        trimmed.startsWith(QLatin1Char('-')) ||
        trimmed.startsWith(QLatin1Char('@'));

    if (!startsWithTrigger) {
        baseDec.neutralizedValue = cellValue;
        return baseDec;
    }

    const QString upper = trimmed.toUpper();
    const bool isDdeOrExternalFormula =
        upper.contains(QStringLiteral("CMD|")) ||
        upper.contains(QStringLiteral("POWERSHELL")) ||
        upper.contains(QStringLiteral("MSHTA")) ||
        upper.contains(QStringLiteral("WEBSERVICE(")) ||
        upper.contains(QStringLiteral("HYPERLINK(")) ||
        upper.contains(QStringLiteral("IMPORTXML(")) ||
        upper.contains(QStringLiteral("HTTP://")) ||
        upper.contains(QStringLiteral("HTTPS://"));

    if (isDdeOrExternalFormula || !allowSafeLocalFormulas) {
        baseDec.allowed = false;
        baseDec.decisionCode = QStringLiteral("formula_injection_blocked");
        baseDec.winningSource = QStringLiteral("org_gpo");
        baseDec.reason = QStringLiteral("Опасная или внешняя формула заблокирована и нейтрализована при экспорте.");
        baseDec.neutralizedValue = QLatin1Char('\'') + cellValue;
        return baseDec;
    }

    baseDec.neutralizedValue = cellValue;
    return baseDec;
}
