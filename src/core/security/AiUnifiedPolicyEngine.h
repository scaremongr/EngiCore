#ifndef AIUNIFIEDPOLICYENGINE_H
#define AIUNIFIEDPOLICYENGINE_H

#include "AiCore_global.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiToolAccessPolicy.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>

/// Unified policy evaluation input combining channel, role, project, GPO, runtime profile,
/// user settings, DLP groups, external endpoints, proxy, Vision images, MCP, and autonomy (SEC01).
struct AICORE_EXPORT AiPolicyRequest {
    QString channel = QStringLiteral("interactive_chat");
    QString role = QStringLiteral("engineer"); // "viewer" | "engineer" | "admin" | "external_agent"
    QList<int> involvedProjectIds;
    QString toolName;
    AiToolEffects actionEffects = AiToolEffect::None;
    QJsonObject arguments;

    AiRuntimeProfile runtimeProfile = AiRuntimeProfile::Standard;
    AiPrivacyConfig orgGpoConfig;
    AiPrivacyConfig userConfig;
    bool useOrgGpoOverlay = false;

    AiToolExecutionContext userAccessContext = AiToolExecutionContext::makeTrustedProgrammatic();
    AiToolExecutionContext orgAccessContext = AiToolExecutionContext::makeTrustedProgrammatic();
    bool hasOrgAccessContext = false;

    bool userAllowAutonomous = true;
    bool orgAllowAutonomous = true;
    bool userAllowSchedules = true;
    bool orgAllowSchedules = true;
    bool userAllowMcpBridge = true;
    bool orgAllowMcpBridge = true;
    bool userAllowProxy = true;
    bool orgAllowProxy = true;
    AiProxyConfig proxyConfig;
    bool hasProxyConfig = false;

    bool isAutonomousRun = false;
    bool isScheduledRun = false;
    bool isMcpBridge = false;
    bool containsVisionImages = false;
    bool hasConfidentialRecord = false;
    bool requiresExternalNetwork = false;
    AiProviderProfile providerProfile;
    QUrl externalUrl;

    /// Untrusted document/model assertions are NEVER permitted to relax policy.
    bool untrustedClaimSafe = false;

    QString policyVersion = QStringLiteral("sec-policy-2026.1");
    qint64 expiresAtUtcMs = 0; // <= 0 means non-expiring
};

/// Deterministic decision produced identically across UI, CLI, Eval, Bridge, and Scheduler (SEC01).
struct AICORE_EXPORT AiPolicyDecision {
    bool allowed = false;
    QString decisionCode;
    QString winningSource;
    QString policyVersion;
    QString allowedDataScope; // "local_only" | "dlp_masked_russian_cloud" | "dlp_masked_external" | "none"
    qint64 expiresAtUtcMs = 0;
    QString reason;
    QString neutralizedValue;

    QJsonObject toJson() const;
};

/// Central computed security policy evaluator unifying A05–A08, settings conflicts,
/// Markdown link opening, and Excel/spreadsheet formula export rules (SEC01).
class AICORE_EXPORT AiUnifiedPolicyEngine
{
public:
    static AiPrivacyConfig intersectPrivacyConfigs(const AiPrivacyConfig &orgCfg,
                                                   const AiPrivacyConfig &userCfg,
                                                   bool hasOrgOverlay);

    static AiPolicyDecision evaluateAction(const AiPolicyRequest &req, qint64 nowUtcMs = 0);

    static AiPolicyDecision evaluateLinkOpen(const QUrl &url,
                                             const AiPolicyRequest &ctx,
                                             qint64 nowUtcMs = 0);

    static AiPolicyDecision evaluateFormulaExport(const QString &cellValue,
                                                  const AiPolicyRequest &ctx,
                                                  bool allowSafeLocalFormulas = true,
                                                  qint64 nowUtcMs = 0);
};

#endif // AIUNIFIEDPOLICYENGINE_H
