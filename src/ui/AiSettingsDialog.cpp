#include "AiSettingsDialog.h"
#include "AiCliSubscriptionBackend.h"
#include "AiDialogTheme.h"
#include "AiSecurityAuditWidget.h"
#include "AiSessionStore.h"
#include "AiDomainGuide.h"
#include "AiEvalDialog.h"
#include "AiHostBridge.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCursor>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QSet>
#include <QSettings>
#include <QShowEvent>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <memory>

bool AiSettingsDialog::isProfileReadyForChat(const AiProviderProfile &profile)
{
    if (profile.isCorporate && profile.hasCorporateApiKey) {
        return true;
    }
    if (AiLlmClient::isCliSubscriptionProvider(profile.provider)) {
        return true;
    }
    if (profile.provider == AiProviderType::Ollama || profile.provider == AiProviderType::LmStudioOrVllm) {
        return !profile.baseUrl.trimmed().isEmpty();
    }
    if (!profile.apiKey.trimmed().isEmpty()) {
        return true;
    }
    if (profile.provider == AiProviderType::CustomOpenAi && !profile.baseUrl.trimmed().isEmpty()) {
        const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(profile);
        return tier == AiProviderTrustTier::Local;
    }
    return false;
}

QList<int> AiSettingsDialog::chatVisibleProfileIndices(const QList<AiProviderProfile> &profiles, int activeIndex)
{
    QList<int> out;
    if (profiles.isEmpty()) return out;

    for (int i = 0; i < profiles.size(); ++i) {
        if (isProfileReadyForChat(profiles.at(i)) || i == activeIndex) {
            out.append(i);
        }
    }
    if (out.isEmpty()) {
        for (int i = 0; i < profiles.size(); ++i) out.append(i);
    }
    return out;
}

QString AiSettingsDialog::generateUniqueProfileId(const QString &baseSlug, const QList<AiProviderProfile> &existing)
{
    QString slug = baseSlug.trimmed().toLower();
    static const QRegularExpression nonSlugRe(QStringLiteral("[^a-z0-9_]+"));
    slug.replace(nonSlugRe, QStringLiteral("_"));
    while (slug.startsWith(QLatin1Char('_'))) slug.remove(0, 1);
    while (slug.endsWith(QLatin1Char('_'))) slug.chop(1);
    if (slug.isEmpty()) slug = QStringLiteral("profile");

    QSet<QString> used;
    for (const auto &p : existing) used.insert(p.id);
    if (!used.contains(slug)) return slug;

    for (int n = 2; n < 10000; ++n) {
        const QString cand = QStringLiteral("%1_%2").arg(slug).arg(n);
        if (!used.contains(cand)) return cand;
    }
    return QStringLiteral("%1_%2").arg(slug).arg(QDateTime::currentMSecsSinceEpoch());
}

AiProviderProfile AiSettingsDialog::duplicateProfile(const AiProviderProfile &src, const QList<AiProviderProfile> &existing)
{
    AiProviderProfile copy = src;
    QString baseId = src.id;
    static const QRegularExpression trailingNumRe(QStringLiteral("_\\d+$"));
    baseId.remove(trailingNumRe);
    copy.id = generateUniqueProfileId(baseId.isEmpty() ? QStringLiteral("profile") : baseId, existing);

    QString baseName = src.displayName.trimmed();
    static const QRegularExpression copySuffixRe(QStringLiteral("\\s*\\(копия(?:\\s+\\d+)?\\)$"));
    baseName.remove(copySuffixRe);
    if (baseName.isEmpty()) baseName = AiLlmClient::providerTypeName(src.provider);

    QSet<QString> names;
    for (const auto &p : existing) names.insert(p.displayName.trimmed());

    QString candName = QStringLiteral("%1 (копия)").arg(baseName);
    for (int n = 2; names.contains(candName) && n < 1000; ++n) {
        candName = QStringLiteral("%1 (копия %2)").arg(baseName).arg(n);
    }
    copy.displayName = candName;
    return copy;
}

AiProviderProfile AiSettingsDialog::createProfileFromTemplate(const AiProviderProfile &tmpl, const QList<AiProviderProfile> &existing)
{
    AiProviderProfile p = tmpl;
    p.id = generateUniqueProfileId(tmpl.id.isEmpty() ? QStringLiteral("profile") : tmpl.id, existing);

    QSet<QString> names;
    for (const auto &ex : existing) names.insert(ex.displayName.trimmed());
    QString candName = tmpl.displayName.trimmed();
    if (candName.isEmpty()) candName = AiLlmClient::providerTypeName(tmpl.provider);
    if (names.contains(candName)) {
        for (int n = 2; n < 1000; ++n) {
            const QString next = QStringLiteral("%1 #%2").arg(candName).arg(n);
            if (!names.contains(next)) {
                candName = next;
                break;
            }
        }
    }
    p.displayName = candName;

    // Auto-inherit API key (and extraParam) from an existing personal configured profile of the same provider
    // (never copy a centrally managed shared corporate admin key into a personal profile!)
    if (p.apiKey.trimmed().isEmpty()) {
        for (const auto &ex : existing) {
            if (ex.isCorporate && ex.hasCorporateApiKey) continue;
            if (ex.provider == p.provider && !ex.apiKey.trimmed().isEmpty()) {
                if (p.provider != AiProviderType::CustomOpenAi ||
                    ex.baseUrl.trimmed().compare(p.baseUrl.trimmed(), Qt::CaseInsensitive) == 0) {
                    p.apiKey = ex.apiKey;
                    if (p.extraParam.trimmed().isEmpty() && !ex.extraParam.trimmed().isEmpty()) {
                        p.extraParam = ex.extraParam;
                    }
                    break;
                }
            }
        }
    }
    return p;
}

void AiSettingsDialog::mergeCorporateProfiles(QList<AiProviderProfile> &profiles,
                                              int &activeIndexOut,
                                              int &helperIndexOut,
                                              QSettings *userSettings,
                                              const QJsonObject &policyOverride)
{
    const QJsonObject policy = policyOverride.isEmpty()
        ? (AiHostRegistry::host() ? AiHostRegistry::host()->loadEnterpriseAdminPolicy() : QJsonObject())
        : policyOverride;

    // Remember current active/helper IDs before replacing corporate entries
    QString activeId;
    if (activeIndexOut >= 0 && activeIndexOut < profiles.size()) {
        activeId = profiles[activeIndexOut].id;
    } else if (userSettings) {
        activeId = userSettings->value(QStringLiteral("activeProfileId")).toString().trimmed();
    }

    QString helperId;
    if (helperIndexOut >= 0 && helperIndexOut < profiles.size()) {
        helperId = profiles[helperIndexOut].id;
    } else if (userSettings && userSettings->contains(QStringLiteral("helperProfileId"))) {
        helperId = userSettings->value(QStringLiteral("helperProfileId")).toString().trimmed();
    }

    // Keep personal profiles in their exact saved order; drop stale corporate profiles
    QList<AiProviderProfile> personal;
    personal.reserve(profiles.size());
    for (const auto &p : profiles) {
        if (!p.isCorporate && !p.id.startsWith(QLatin1String("corp_"))) {
            personal.append(p);
        }
    }

    auto inferProviderFromUrl = [](const QString &urlLower) -> AiProviderType {
        if (urlLower.contains(QLatin1String(":11434")) || urlLower.contains(QLatin1String("ollama"))) {
            return AiProviderType::Ollama;
        }
        if (urlLower.contains(QLatin1String("gigachat"))) return AiProviderType::GigaChat;
        if (urlLower.contains(QLatin1String("yandex"))) return AiProviderType::YandexGpt;
        if (urlLower.contains(QLatin1String("deepseek"))) return AiProviderType::DeepSeek;
        if (urlLower.contains(QLatin1String("openrouter"))) return AiProviderType::OpenRouter;
        if (urlLower.contains(QLatin1String("anthropic"))) return AiProviderType::AnthropicClaude;
        if (urlLower.contains(QLatin1String("generativelanguage"))) return AiProviderType::GoogleGemini;
        if (urlLower.contains(QLatin1String("api.openai.com"))) return AiProviderType::OpenAI;
        return AiProviderType::CustomOpenAi;
    };

    auto sanitizeSlug = [](QString s) -> QString {
        s = s.trimmed().toLower();
        static const QRegularExpression nonSlug(QStringLiteral("[^a-z0-9_]+"));
        s.replace(nonSlug, QStringLiteral("_"));
        while (s.startsWith(QLatin1Char('_'))) s.remove(0, 1);
        while (s.endsWith(QLatin1Char('_'))) s.chop(1);
        return s.isEmpty() ? QStringLiteral("profile") : s;
    };

    QList<AiProviderProfile> corpList;
    QSet<QString> usedCorpIds;
    const QJsonArray arr = policy.value(QStringLiteral("corporate_profiles")).toArray();
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QString dispName = o.value(QStringLiteral("display_name")).toString().trimmed();
        const QString baseUrl = o.value(QStringLiteral("base_url")).toString().trimmed();
        const QString model = o.value(QStringLiteral("model")).toString().trimmed();
        if (dispName.isEmpty() && baseUrl.isEmpty() && model.isEmpty()) continue;

        QString id = o.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty()) {
            id = QStringLiteral("corp_") + sanitizeSlug(dispName + QLatin1Char('_') + model);
        } else if (!id.startsWith(QLatin1String("corp_"))) {
            id = QStringLiteral("corp_") + sanitizeSlug(id);
        }
        if (usedCorpIds.contains(id)) {
            int n = 2;
            while (usedCorpIds.contains(QStringLiteral("%1_%2").arg(id).arg(n))) ++n;
            id = QStringLiteral("%1_%2").arg(id).arg(n);
        }
        usedCorpIds.insert(id);

        AiProviderProfile p;
        p.id = id;
        p.provider = o.contains(QStringLiteral("provider"))
            ? AiLlmClient::providerTypeFromInt(o.value(QStringLiteral("provider")).toInt())
            : inferProviderFromUrl(baseUrl.toLower());
        p.displayName = dispName.isEmpty() ? AiLlmClient::providerTypeName(p.provider) : dispName;
        p.baseUrl = baseUrl;
        p.model = model;
        p.extraParam = o.value(QStringLiteral("extra_param")).toString().trimmed();
        p.ignoreSslErrors = o.value(QStringLiteral("ignore_ssl")).toBool(false);
        p.supportsVision = o.contains(QStringLiteral("vision"))
            ? o.value(QStringLiteral("vision")).toBool(false)
            : AiLlmClient::guessModelSupportsVision(p.model, p.provider);
        p.temperature = o.contains(QStringLiteral("temperature"))
            ? o.value(QStringLiteral("temperature")).toDouble(-1.0)
            : -1.0;
        p.contextWindowTokens = o.value(QStringLiteral("context_window_tokens")).toInt(0);
        p.maxOutputTokens = o.value(QStringLiteral("max_output_tokens")).toInt(0);
        p.defaultReasoningEffort = o.contains(QStringLiteral("default_reasoning_effort"))
            ? qBound(-1, o.value(QStringLiteral("default_reasoning_effort")).toInt(-1), 4) : -1;
        p.defaultEconomyMode = o.contains(QStringLiteral("default_economy_mode"))
            ? qBound(-1, o.value(QStringLiteral("default_economy_mode")).toInt(-1), 1) : -1;
        p.defaultToolScope = o.contains(QStringLiteral("default_tool_scope"))
            ? qBound(-1, o.value(QStringLiteral("default_tool_scope")).toInt(-1), 1) : -1;
        p.defaultMaxAgentSteps = o.contains(QStringLiteral("default_max_agent_steps"))
            ? qBound(0, o.value(QStringLiteral("default_max_agent_steps")).toInt(0), 250) : 0;
        p.defaultPromptCaching = o.contains(QStringLiteral("default_prompt_caching"))
            ? qBound(-1, o.value(QStringLiteral("default_prompt_caching")).toInt(-1), 1) : -1;
        p.enforceUsageDefaults = o.value(QStringLiteral("enforce_usage_defaults")).toBool(false);
        p.isCorporate = true;

        const QString sharedKey = o.value(QStringLiteral("api_key")).toString().trimmed();
        if (!sharedKey.isEmpty()) {
            p.apiKey = sharedKey;
            p.hasCorporateApiKey = true;
        } else {
            p.hasCorporateApiKey = false;
            if (userSettings) {
                userSettings->beginGroup(QStringLiteral("profile_") + p.id);
                if (userSettings->contains(QStringLiteral("apiKey"))) {
                    p.apiKey = AiPrivacyShield::unprotectSecret(userSettings->value(QStringLiteral("apiKey")).toString());
                }
                userSettings->endGroup();
            }
        }
        corpList.append(p);
    }

    profiles = corpList;
    profiles.append(personal);

    if (profiles.isEmpty()) {
        activeIndexOut = -1;
        helperIndexOut = -1;
        return;
    }

    int newActive = -1;
    if (!activeId.isEmpty()) {
        for (int i = 0; i < profiles.size(); ++i) {
            if (profiles[i].id == activeId) { newActive = i; break; }
        }
    }
    if (newActive < 0) {
        if (activeIndexOut >= 0 && activeIndexOut < profiles.size()) {
            newActive = activeIndexOut;
        } else {
            newActive = 0;
        }
    }
    activeIndexOut = newActive;

    int newHelper = -1;
    if (!helperId.isEmpty()) {
        for (int i = 0; i < profiles.size(); ++i) {
            if (profiles[i].id == helperId) { newHelper = i; break; }
        }
    }
    helperIndexOut = newHelper;
}

QList<AiProviderProfile> AiSettingsDialog::loadProfilesFromSettings(QSettings &s,
                                                                    int &activeIndexOut,
                                                                    int &helperIndexOut)
{
    const QList<AiProviderProfile> presets = AiLlmClient::builtInPresets();
    QHash<QString, AiProviderProfile> presetById;
    for (const auto &pr : presets) presetById.insert(pr.id, pr);

    auto readProfileFields = [&](AiProviderProfile &p) {
        s.beginGroup(QStringLiteral("profile_") + p.id);
        if (s.contains("displayName")) {
            const QString dn = s.value("displayName").toString().trimmed();
            if (!dn.isEmpty()) p.displayName = dn;
        }
        if (s.contains("provider")) {
            p.provider = AiLlmClient::providerTypeFromInt(s.value("provider").toInt());
        }
        if (s.contains("baseUrl")) p.baseUrl = s.value("baseUrl").toString();
        if (s.contains("apiKey")) p.apiKey = AiPrivacyShield::unprotectSecret(s.value("apiKey").toString());
        if (s.contains("model")) p.model = s.value("model").toString();
        if (s.contains("extraParam")) p.extraParam = s.value("extraParam").toString();
        if (s.contains("ignoreSslErrors")) p.ignoreSslErrors = s.value("ignoreSslErrors").toBool();
        if (s.contains("temperature")) p.temperature = s.value("temperature").toDouble();
        if (s.contains("supportsVision")) {
            p.supportsVision = s.value("supportsVision").toBool();
        } else {
            p.supportsVision = AiLlmClient::guessModelSupportsVision(p.model, p.provider);
        }
        if (s.contains("contextWindowTokens")) {
            p.contextWindowTokens = s.value("contextWindowTokens").toInt(0);
        }
        if (s.contains("discoveredContextWindowTokens")) {
            p.discoveredContextWindowTokens = s.value("discoveredContextWindowTokens").toInt(0);
        }
        if (s.contains("maxOutputTokens")) {
            p.maxOutputTokens = s.value("maxOutputTokens").toInt(0);
        }
        s.endGroup();
    };

    QList<AiProviderProfile> profiles;
    const bool initialized = s.value("profilesInitialized", false).toBool();
    const QStringList savedOrder = s.value("profileOrder").toStringList();
    if (!savedOrder.isEmpty()) {
        QSet<QString> seen;
        for (const QString &rawId : savedOrder) {
            const QString id = rawId.trimmed();
            if (id.isEmpty() || seen.contains(id)) continue;
            seen.insert(id);
            AiProviderProfile p = presetById.value(id);
            p.id = id;
            readProfileFields(p);
            if (p.displayName.trimmed().isEmpty()) {
                p.displayName = AiLlmClient::providerTypeName(p.provider);
            }
            profiles.append(p);
        }
    } else if (!initialized) {
        // Legacy pre-profileOrder migration: import only profiles that already have saved user keys/custom config
        for (const auto &pr : presets) {
            if (!s.childGroups().contains(QStringLiteral("profile_") + pr.id)) {
                continue;
            }
            AiProviderProfile p = pr;
            readProfileFields(p);
            const bool hasUserKey = !p.apiKey.trimmed().isEmpty();
            const bool hasCustomModel = !p.model.trimmed().isEmpty() && p.model.trimmed() != pr.model.trimmed();
            const bool hasCustomUrl = !p.baseUrl.trimmed().isEmpty() && p.baseUrl.trimmed() != pr.baseUrl.trimmed();
            if (hasUserKey || hasCustomModel || hasCustomUrl) {
                profiles.append(p);
            }
        }
    }

    // Resolve active & helper indices by stable profile ID first, falling back to legacy integer index
    if (profiles.isEmpty()) {
        activeIndexOut = -1;
        helperIndexOut = -1;
    } else {
        activeIndexOut = -1;
        const QString activeId = s.value("activeProfileId").toString().trimmed();
        if (!activeId.isEmpty()) {
            for (int i = 0; i < profiles.size(); ++i) {
                if (profiles[i].id == activeId) { activeIndexOut = i; break; }
            }
        }
        if (activeIndexOut < 0 && activeId.isEmpty()) {
            const int legIdx = s.value("activeProfileIndex", 0).toInt();
            activeIndexOut = qBound(0, legIdx, qMax(0, profiles.size() - 1));
        }

        helperIndexOut = -1;
        if (s.contains("helperProfileId")) {
            const QString helperId = s.value("helperProfileId").toString().trimmed();
            if (!helperId.isEmpty()) {
                for (int i = 0; i < profiles.size(); ++i) {
                    if (profiles[i].id == helperId) { helperIndexOut = i; break; }
                }
            }
        } else {
            const int legHelper = s.value("helperProfileIndex", -1).toInt();
            if (legHelper >= 0 && legHelper < profiles.size()) helperIndexOut = legHelper;
        }
    }

    // Merge centrally provisioned corporate profiles from v_ai_admin_policy (never drops personal profiles)
    mergeCorporateProfiles(profiles, activeIndexOut, helperIndexOut, &s);
    return profiles;
}

void AiSettingsDialog::saveProfilesToSettings(QSettings &s,
                                              const QList<AiProviderProfile> &profiles,
                                              int activeIndex,
                                              int helperIndex)
{
    QStringList order;
    order.reserve(profiles.size());
    for (const auto &p : profiles) {
        if (p.id.trimmed().isEmpty()) continue;
        if (p.isCorporate) {
            // NEVER persist shared admin API keys or corporate profile definitions to local QSettings.
            // If admin left api_key empty, allow the user to store their personal key override only.
            if (!p.hasCorporateApiKey) {
                s.beginGroup(QStringLiteral("profile_") + p.id);
                if (!p.apiKey.trimmed().isEmpty()) {
                    s.setValue("apiKey", AiPrivacyShield::protectSecret(p.apiKey));
                } else {
                    s.remove("apiKey");
                }
                s.endGroup();
            }
            continue;
        }
        order.append(p.id);
        s.beginGroup(QStringLiteral("profile_") + p.id);
        s.setValue("displayName", p.displayName);
        s.setValue("provider", static_cast<int>(p.provider));
        s.setValue("baseUrl", p.baseUrl);
        s.setValue("apiKey", AiPrivacyShield::protectSecret(p.apiKey));
        s.setValue("model", p.model);
        s.setValue("extraParam", p.extraParam);
        s.setValue("ignoreSslErrors", p.ignoreSslErrors);
        s.setValue("temperature", p.temperature);
        s.setValue("supportsVision", p.supportsVision);
        s.setValue("contextWindowTokens", p.contextWindowTokens);
        s.setValue("discoveredContextWindowTokens", p.discoveredContextWindowTokens);
        s.setValue("maxOutputTokens", p.maxOutputTokens);
        s.endGroup();
    }
    s.setValue("profilesInitialized", true);
    s.setValue("profileOrder", order);
    const int safeActive = profiles.isEmpty() ? -1 : qBound(0, activeIndex, profiles.size() - 1);
    const int safeHelper = (helperIndex >= 0 && helperIndex < profiles.size()) ? helperIndex : -1;
    s.setValue("activeProfileIndex", safeActive);
    s.setValue("helperProfileIndex", safeHelper);
    s.setValue("activeProfileId", (!profiles.isEmpty() && safeActive >= 0 && safeActive < profiles.size()) ? profiles[safeActive].id : QString());
    s.setValue("helperProfileId", (safeHelper >= 0 && safeHelper < profiles.size()) ? profiles[safeHelper].id : QString());
}

QJsonObject AiSettingsDialog::exportConfigToJson(const AiSettingsData &data, bool includeSecrets)
{
    QJsonObject root;
    root.insert("schema", AiHostRegistry::host()->appIdentity().configExportSchema);
    root.insert("includes_secrets", includeSecrets);
    root.insert("active_profile_id",
                (data.activeProfileIndex >= 0 && data.activeProfileIndex < data.profiles.size())
                    ? data.profiles[data.activeProfileIndex].id : QString());
    root.insert("helper_profile_id",
                (data.helperProfileIndex >= 0 && data.helperProfileIndex < data.profiles.size())
                    ? data.profiles[data.helperProfileIndex].id : QString());
    root.insert("chat_font_pt", data.chatFontPointSize);
    root.insert("max_agent_steps", data.maxAgentSteps);
    root.insert("auto_update_project_knowledge", data.autoUpdateProjectKnowledge);
    root.insert("enable_streaming", data.enableStreaming);
    root.insert("enable_prompt_caching", data.enablePromptCaching);
    root.insert("reasoning_effort", static_cast<int>(data.reasoningEffort));
    root.insert("tool_scope", static_cast<int>(data.toolScope));
    root.insert("economy_mode", data.economyMode);
    root.insert("show_quality_feedback_bar", data.showQualityFeedbackBar);

    QJsonArray profArr;
    for (const auto &p : data.profiles) {
        if (p.isCorporate) continue; // Never export centrally managed corporate profiles or shared keys
        QJsonObject po;
        po.insert("id", p.id);
        po.insert("display_name", p.displayName);
        po.insert("provider", static_cast<int>(p.provider));
        po.insert("base_url", p.baseUrl);
        if (includeSecrets && !p.apiKey.isEmpty()) {
            po.insert("api_key", p.apiKey);
        }
        po.insert("model", p.model);
        po.insert("extra_param", p.extraParam);
        po.insert("ignore_ssl_errors", p.ignoreSslErrors);
        po.insert("temperature", p.temperature);
        po.insert("supports_vision", p.supportsVision);
        po.insert("context_window_tokens", p.contextWindowTokens);
        po.insert("discovered_context_window_tokens", p.discoveredContextWindowTokens);
        po.insert("max_output_tokens", p.maxOutputTokens);
        profArr.append(po);
    }
    root.insert("profiles", profArr);

    QJsonObject proxyObj;
    proxyObj.insert("mode", data.proxy.mode);
    proxyObj.insert("host_port", data.proxy.hostPort);
    proxyObj.insert("username", data.proxy.username);
    if (includeSecrets && !data.proxy.password.isEmpty()) {
        proxyObj.insert("password", data.proxy.password);
    }
    proxyObj.insert("bypass_list", data.proxy.bypassList);
    root.insert("proxy", proxyObj);

    QJsonObject webObj;
    webObj.insert("enabled", data.webSearch.enabled);
    webObj.insert("provider", data.webSearch.provider);
    if (includeSecrets && !data.webSearch.apiKey.isEmpty()) {
        webObj.insert("api_key", data.webSearch.apiKey);
    }
    if (!data.webSearch.folderId.trimmed().isEmpty()) {
        webObj.insert("folder_id", data.webSearch.folderId.trimmed());
    }
    webObj.insert("custom_endpoint", data.webSearch.customEndpoint);
    webObj.insert("allowed_domains", data.webSearch.allowedDomains);
    webObj.insert("ignore_ssl_errors", data.webSearch.ignoreSslErrors);
    root.insert("web_search", webObj);

    root.insert("privacy", AiPrivacyShield::configToJson(data.privacy));
    return root;
}

AiSettingsData AiSettingsDialog::importConfigFromJson(const QJsonObject &obj, const AiSettingsData &base)
{
    AiSettingsData out = base;
    if (obj.contains("chat_font_pt")) out.chatFontPointSize = qBound(7, obj.value("chat_font_pt").toInt(out.chatFontPointSize), 18);
    if (obj.contains("max_agent_steps")) out.maxAgentSteps = qBound(0, obj.value("max_agent_steps").toInt(out.maxAgentSteps), 250);
    if (obj.contains("auto_update_project_knowledge")) out.autoUpdateProjectKnowledge = obj.value("auto_update_project_knowledge").toBool(out.autoUpdateProjectKnowledge);
    if (obj.contains("enable_streaming")) out.enableStreaming = obj.value("enable_streaming").toBool(out.enableStreaming);
    if (obj.contains("enable_prompt_caching")) out.enablePromptCaching = obj.value("enable_prompt_caching").toBool(out.enablePromptCaching);
    if (obj.contains("reasoning_effort")) out.reasoningEffort = AiLlmClient::reasoningEffortFromInt(obj.value("reasoning_effort").toInt());
    if (obj.contains("tool_scope")) out.toolScope = AiAgentService::toolScopeFromInt(obj.value("tool_scope").toInt());
    if (obj.contains("economy_mode")) out.economyMode = obj.value("economy_mode").toBool(out.economyMode);
    if (obj.contains("show_quality_feedback_bar")) out.showQualityFeedbackBar = obj.value("show_quality_feedback_bar").toBool(out.showQualityFeedbackBar);

    if (obj.value("profiles").isArray()) {
        for (const QJsonValue &pv : obj.value("profiles").toArray()) {
            const QJsonObject po = pv.toObject();
            const QString id = po.value("id").toString().trimmed();
            if (id.isEmpty()) continue;
            bool matched = false;
            for (auto &p : out.profiles) {
                if (p.id == id) {
                    if (po.contains("display_name") && !po.value("display_name").toString().trimmed().isEmpty()) {
                        p.displayName = po.value("display_name").toString().trimmed();
                    }
                    if (po.contains("provider")) p.provider = AiLlmClient::providerTypeFromInt(po.value("provider").toInt());
                    if (po.contains("base_url")) p.baseUrl = po.value("base_url").toString().trimmed();
                    if (po.contains("api_key") && !po.value("api_key").toString().trimmed().isEmpty()) {
                        p.apiKey = po.value("api_key").toString().trimmed();
                    }
                    if (po.contains("model")) p.model = po.value("model").toString().trimmed();
                    if (po.contains("extra_param")) p.extraParam = po.value("extra_param").toString().trimmed();
                    if (po.contains("ignore_ssl_errors")) p.ignoreSslErrors = po.value("ignore_ssl_errors").toBool(p.ignoreSslErrors);
                    if (po.contains("temperature")) p.temperature = po.value("temperature").toDouble(p.temperature);
                    if (po.contains("supports_vision")) p.supportsVision = po.value("supports_vision").toBool(p.supportsVision);
                    if (po.contains("context_window_tokens")) p.contextWindowTokens = po.value("context_window_tokens").toInt(p.contextWindowTokens);
                    if (po.contains("discovered_context_window_tokens")) p.discoveredContextWindowTokens = po.value("discovered_context_window_tokens").toInt(p.discoveredContextWindowTokens);
                    if (po.contains("max_output_tokens")) p.maxOutputTokens = po.value("max_output_tokens").toInt(p.maxOutputTokens);
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                AiProviderProfile np;
                np.id = id;
                np.provider = AiLlmClient::providerTypeFromInt(po.value("provider").toInt(static_cast<int>(AiProviderType::CustomOpenAi)));
                np.displayName = po.value("display_name").toString().trimmed();
                if (np.displayName.isEmpty()) np.displayName = AiLlmClient::providerTypeName(np.provider);
                np.baseUrl = po.value("base_url").toString().trimmed();
                np.apiKey = po.value("api_key").toString().trimmed();
                np.model = po.value("model").toString().trimmed();
                np.extraParam = po.value("extra_param").toString().trimmed();
                np.ignoreSslErrors = po.value("ignore_ssl_errors").toBool(false);
                np.temperature = po.value("temperature").toDouble(-1.0);
                np.supportsVision = po.contains("supports_vision")
                    ? po.value("supports_vision").toBool(true)
                    : AiLlmClient::guessModelSupportsVision(np.model, np.provider);
                np.contextWindowTokens = po.value("context_window_tokens").toInt(0);
                np.discoveredContextWindowTokens = po.value("discovered_context_window_tokens").toInt(0);
                np.maxOutputTokens = po.value("max_output_tokens").toInt(0);
                out.profiles.append(np);
            }
        }
    }

    const QString activeId = obj.value("active_profile_id").toString().trimmed();
    if (!activeId.isEmpty()) {
        for (int i = 0; i < out.profiles.size(); ++i) {
            if (out.profiles[i].id == activeId) {
                out.activeProfileIndex = i;
                break;
            }
        }
    }
    const QString helperId = obj.value("helper_profile_id").toString().trimmed();
    if (obj.contains("helper_profile_id")) {
        out.helperProfileIndex = -1;
        if (!helperId.isEmpty()) {
            for (int i = 0; i < out.profiles.size(); ++i) {
                if (out.profiles[i].id == helperId) {
                    out.helperProfileIndex = i;
                    break;
                }
            }
        }
    }

    if (obj.value("proxy").isObject()) {
        const QJsonObject po = obj.value("proxy").toObject();
        if (po.contains("mode")) out.proxy.mode = qBound(0, po.value("mode").toInt(), 2);
        if (po.contains("host_port")) out.proxy.hostPort = po.value("host_port").toString().trimmed();
        if (po.contains("username")) out.proxy.username = po.value("username").toString().trimmed();
        if (po.contains("password") && !po.value("password").toString().isEmpty()) {
            out.proxy.password = po.value("password").toString();
        }
        if (po.contains("bypass_list")) out.proxy.bypassList = po.value("bypass_list").toString().trimmed();
    }

    if (obj.value("web_search").isObject()) {
        const QJsonObject wo = obj.value("web_search").toObject();
        if (wo.contains("enabled")) out.webSearch.enabled = wo.value("enabled").toBool(out.webSearch.enabled);
        if (wo.contains("provider")) out.webSearch.provider = wo.value("provider").toString().trimmed().toLower();
        if (wo.contains("api_key") && !wo.value("api_key").toString().trimmed().isEmpty()) {
            out.webSearch.apiKey = wo.value("api_key").toString().trimmed();
        }
        if (wo.contains("folder_id")) out.webSearch.folderId = wo.value("folder_id").toString().trimmed();
        if (wo.contains("custom_endpoint")) out.webSearch.customEndpoint = wo.value("custom_endpoint").toString().trimmed();
        if (wo.contains("allowed_domains")) out.webSearch.allowedDomains = wo.value("allowed_domains").toString().trimmed();
        if (wo.contains("ignore_ssl_errors")) out.webSearch.ignoreSslErrors = wo.value("ignore_ssl_errors").toBool(out.webSearch.ignoreSslErrors);
    }

    if (obj.value("privacy").isObject()) {
        out.privacy = AiPrivacyShield::configFromJson(obj.value("privacy").toObject(), out.privacy);
    }
    return out;
}

AiSettingsDialog::AiSettingsDialog(const AiSettingsData &initial, QWidget *parent, int initialTab)
    : QDialog(parent)
    , mData(initial)
{
    if (mData.profiles.isEmpty()) {
        mData.activeProfileIndex = -1;
        mData.helperProfileIndex = -1;
        mEditedIdx = -1;
    } else {
        mData.activeProfileIndex = qBound(0, mData.activeProfileIndex, mData.profiles.size() - 1);
        mEditedIdx = qBound(0, mData.activeProfileIndex, mData.profiles.size() - 1);
    }

    setWindowTitle(tr("Настройки ИИ-Инженера"));
    setMinimumSize(700, 500);
    const bool darkTheme = AiDialogTheme::isDark(this);
    AiDialogTheme::apply(this, darkTheme);
    const AiDialogPalette themePal = AiDialogTheme::palette(darkTheme);
    const QString mutedColor = themePal.textMuted.name();
    const QString warnColor = darkTheme ? QStringLiteral("#fbbf24") : QStringLiteral("#92400e");
    const QString infoColor = darkTheme ? QStringLiteral("#93c5fd") : QStringLiteral("#1e3a8a");
    const QString errColor = darkTheme ? QStringLiteral("#f87171") : QStringLiteral("#b91c1c");
    const QString okColor = darkTheme ? QStringLiteral("#4ade80") : QStringLiteral("#15803d");
    const QString neutralResultColor = themePal.textSecondary.name();
    {
        QScreen *scr = parent ? parent->screen() : nullptr;
        if (!scr) scr = QGuiApplication::screenAt(QCursor::pos());
        if (!scr) scr = QGuiApplication::primaryScreen();
        if (scr) {
            const QRect avail = scr->availableGeometry();
            const int initW = qBound(700, qMin(940, avail.width() - 48), qMax(700, avail.width() - 24));
            const int initH = qBound(500, qMin(660, avail.height() - 80), qMax(500, avail.height() - 48));
            resize(initW, initH);
        } else {
            resize(940, 660);
        }
    }

    auto makeTabScroll = [](QWidget *content, QWidget *scrollParent) -> QScrollArea * {
        auto *sa = new QScrollArea(scrollParent);
        sa->setWidgetResizable(true);
        sa->setFrameShape(QFrame::NoFrame);
        sa->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        sa->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        sa->setWidget(content);
        return sa;
    };

    auto configureShrinkableCombo = [](QComboBox *cb, int minChars = 8) {
        cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        cb->setMinimumContentsLength(minChars);
        cb->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        cb->setMinimumWidth(80);
    };

    auto configureShrinkableEdit = [](QLineEdit *le, int minW = 80) {
        le->setMinimumWidth(minW);
        le->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    };

    auto configureCompactButton = [](QPushButton *btn) {
        btn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    };

    auto configureForm = [](QFormLayout *fl) {
        fl->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        fl->setRowWrapPolicy(QFormLayout::DontWrapRows);
        fl->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
        fl->setVerticalSpacing(8);
        fl->setHorizontalSpacing(10);
    };

    const QJsonObject enterprisePolicy = AiHostRegistry::host()
        ? AiHostRegistry::host()->loadEnterpriseAdminPolicy()
        : QJsonObject();
    const bool customProvidersLocked = mData.privacy.gpoLocks.customProviders && !mData.privacy.allowUserCustomProviders;
    const bool corpProxyForced = enterprisePolicy.value(QStringLiteral("corporate_proxy")).toObject().value(QStringLiteral("forced")).toBool(false) ||
                                 enterprisePolicy.value(QStringLiteral("corporate_proxy")).toObject().value(QStringLiteral("enforced")).toBool(false);
    const bool corpSearxngForced = enterprisePolicy.value(QStringLiteral("force_searxng")).toBool(false) &&
                                   !enterprisePolicy.value(QStringLiteral("searxng_url")).toString().trimmed().isEmpty();

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    auto *bodyRow = new QHBoxLayout();
    bodyRow->setContentsMargins(0, 0, 0, 0);
    bodyRow->setSpacing(0);

    auto *sidebarFrame = new QFrame(this);
    sidebarFrame->setObjectName(QStringLiteral("aiDialogSidebarFrame"));
    sidebarFrame->setStyleSheet(AiDialogTheme::sidebarFrameStyle(darkTheme));
    auto *sidebarLay = new QVBoxLayout(sidebarFrame);
    sidebarLay->setContentsMargins(4, 12, 4, 10);
    sidebarLay->setSpacing(8);

    auto *sidebarTitle = new QLabel(tr("Настройки ИИ"), sidebarFrame);
    sidebarTitle->setStyleSheet(QStringLiteral("font-size: 9.8pt; font-weight: 700; color: %1; padding: 0px 6px 2px 6px;")
                                    .arg(themePal.textPrimary.name()));
    sidebarLay->addWidget(sidebarTitle, 0);

    auto *contentWrap = new QWidget(this);
    auto *contentLay = new QVBoxLayout(contentWrap);
    contentLay->setContentsMargins(6, 6, 6, 4);
    contentLay->setSpacing(0);

    auto *tabs = new QTabWidget(contentWrap);
    contentLay->addWidget(tabs, 1);

    bodyRow->addWidget(sidebarFrame, 0);
    bodyRow->addWidget(contentWrap, 1);
    rootLayout->addLayout(bodyRow, 1);

    // =========================================================================
    // TAB 0: Профили моделей (resizable QSplitter Master–Detail)
    // =========================================================================
    auto *modelsTab = new QWidget(tabs);
    auto *masterDetailRow = new QHBoxLayout(modelsTab);
    masterDetailRow->setContentsMargins(2, 2, 2, 2);
    masterDetailRow->setSpacing(0);

    auto *splitter = new QSplitter(Qt::Horizontal, modelsTab);
    splitter->setChildrenCollapsible(false);
    splitter->setHandleWidth(5);
    masterDetailRow->addWidget(splitter, 1);

    // ── Left Column: Profiles List (resizable, stretches vertically) ──
    auto *leftCol = new QWidget(splitter);
    leftCol->setMinimumWidth(174);
    leftCol->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    auto *listGroupLay = new QVBoxLayout(leftCol);
    listGroupLay->setContentsMargins(0, 0, 4, 0);
    listGroupLay->setSpacing(6);

    auto *listHeaderLabel = new QLabel(tr("Профили моделей"), leftCol);
    listHeaderLabel->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 9pt; color: %1; padding: 2px 2px 0px 2px;")
                                       .arg(themePal.textPrimary.name()));
    listGroupLay->addWidget(listHeaderLabel, 0);

    auto *profilesList = new QListWidget(leftCol);
    mProfilesList = profilesList;
    profilesList->setObjectName(QStringLiteral("aiSettingsProfilesList"));
    profilesList->setAlternatingRowColors(false);
    profilesList->setUniformItemSizes(false);
    profilesList->setWordWrap(false);
    profilesList->setTextElideMode(Qt::ElideRight);
    profilesList->setIconSize(QSize(16, 16));
    profilesList->setSpacing(2);
    profilesList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    profilesList->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    profilesList->setContextMenuPolicy(Qt::CustomContextMenu);
    profilesList->installEventFilter(this);
    profilesList->setToolTip(tr(
        "Клик / ↑↓ — выбрать профиль; двойной клик или Пробел — сделать активным;\n"
        "Insert / Ctrl+N — добавить; F2 — переименовать; Ctrl+D — дублировать;\n"
        "Alt+↑ / Alt+↓ — переместить выше/ниже; Del — удалить"));
    listGroupLay->addWidget(profilesList, 1);

    // Row 1 under list: + Добавить | Копия
    auto *profTopBtns = new QHBoxLayout();
    profTopBtns->setContentsMargins(0, 0, 0, 0);
    profTopBtns->setSpacing(4);

    auto *addProfileBtn = new QPushButton(tr("Добавить"), leftCol);
    addProfileBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Plus, darkTheme, false, 13));
    addProfileBtn->setFixedHeight(28);
    addProfileBtn->setObjectName(QStringLiteral("aiSettingsAddProfileBtn"));
    addProfileBtn->setToolTip(tr("Создать новый профиль (подписка CLI, локальный сервер или API) · Insert"));
    auto *addProfileMenu = new QMenu(addProfileBtn);
    addProfileBtn->setMenu(addProfileMenu);

    auto *dupProfileBtn = new QPushButton(leftCol);
    dupProfileBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Copy, darkTheme, false, 13));
    dupProfileBtn->setFixedSize(28, 28);
    dupProfileBtn->setStyleSheet(QStringLiteral("padding: 0px;"));
    dupProfileBtn->setObjectName(QStringLiteral("aiSettingsDupProfileBtn"));
    dupProfileBtn->setToolTip(tr("Дублировать выбранный профиль (Ctrl+D)"));

    profTopBtns->addWidget(addProfileBtn, 1);
    profTopBtns->addWidget(dupProfileBtn, 0);
    listGroupLay->addLayout(profTopBtns, 0);

    // Row 2 under list: Активный | ↑ | ↓ | 🗑
    auto *profBottomBtns = new QHBoxLayout();
    profBottomBtns->setContentsMargins(0, 0, 0, 0);
    profBottomBtns->setSpacing(3);

    auto *setActiveBtn = new QPushButton(tr("Активен"), leftCol);
    setActiveBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Star, darkTheme, false, 13));
    setActiveBtn->setFixedHeight(28);
    setActiveBtn->setObjectName(QStringLiteral("aiSettingsSetActiveBtn"));
    setActiveBtn->setStyleSheet(QStringLiteral("padding: 4px 5px;"));
    setActiveBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setActiveBtn->setToolTip(tr("Назначить выбранный профиль активным по умолчанию (Пробел)"));

    auto *moveUpBtn = new QPushButton(leftCol);
    moveUpBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::ArrowUp, darkTheme, false, 12));
    moveUpBtn->setObjectName(QStringLiteral("aiSettingsMoveUpBtn"));
    moveUpBtn->setFixedSize(26, 28);
    moveUpBtn->setStyleSheet(QStringLiteral("padding: 0px;"));
    moveUpBtn->setToolTip(tr("Переместить профиль выше (Alt+↑)"));

    auto *moveDownBtn = new QPushButton(leftCol);
    moveDownBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::ArrowDown, darkTheme, false, 12));
    moveDownBtn->setObjectName(QStringLiteral("aiSettingsMoveDownBtn"));
    moveDownBtn->setFixedSize(26, 28);
    moveDownBtn->setStyleSheet(QStringLiteral("padding: 0px;"));
    moveDownBtn->setToolTip(tr("Переместить профиль ниже (Alt+↓)"));

    auto *delProfileBtn = new QPushButton(leftCol);
    delProfileBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Trash, darkTheme, false, 12));
    delProfileBtn->setProperty("aiRole", QStringLiteral("danger"));
    delProfileBtn->setObjectName(QStringLiteral("aiSettingsDelProfileBtn"));
    delProfileBtn->setFixedSize(26, 28);
    delProfileBtn->setStyleSheet(QStringLiteral("padding: 0px;"));
    delProfileBtn->setToolTip(tr("Удалить выбранный профиль (Del)"));

    profBottomBtns->addWidget(setActiveBtn, 1);
    profBottomBtns->addWidget(moveUpBtn, 0);
    profBottomBtns->addWidget(moveDownBtn, 0);
    profBottomBtns->addWidget(delProfileBtn, 0);
    listGroupLay->addLayout(profBottomBtns, 0);

    if (customProvidersLocked) {
        auto *lockLbl = new QLabel(tr("Добавление личных API-провайдеров ограничено администратором."), leftCol);
        lockLbl->setWordWrap(true);
        lockLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(warnColor));
        listGroupLay->addWidget(lockLbl, 0);
    }

    // ── Right Column: Clean Top-Anchored Profile Form inside ScrollArea (fits any screen / DPI) ──
    auto *rightScroll = new QScrollArea(splitter);
    rightScroll->setMinimumWidth(285);
    rightScroll->setWidgetResizable(true);
    rightScroll->setFrameShape(QFrame::NoFrame);
    rightScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    rightScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    splitter->setSizes({174, 580});
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    auto *rightPane = new QWidget(rightScroll);
    auto *rightCol = new QVBoxLayout(rightPane);
    rightCol->setContentsMargins(4, 0, 2, 0);
    rightCol->setSpacing(10);

    auto *emptyStateLabel = new QLabel(
        tr("<b>Список профилей пуст.</b> Нажмите «<b>Добавить</b>» слева (или клавишу <b>Insert</b>), "
           "чтобы подключить <b>подписку через CLI</b> (Claude Code, OpenAI Codex, Antigravity CLI), "
           "<b>локальный сервер</b> (Ollama, LM Studio / vLLM) или <b>облачный API</b>."),
        rightPane);
    emptyStateLabel->setObjectName(QStringLiteral("aiSettingsEmptyStateLabel"));
    emptyStateLabel->setWordWrap(true);
    emptyStateLabel->setStyleSheet(AiDialogTheme::calloutStyle(AiCalloutKind::Info, darkTheme, 10, 12));
    emptyStateLabel->setVisible(mData.profiles.isEmpty());
    rightCol->addWidget(emptyStateLabel, 0);

    auto *corpBannerLbl = new QLabel(
        tr("<b>Корпоративный профиль (настроен администратором).</b> "
           "Вы можете выбрать его активным для чата или переключиться на свой личный профиль."),
        rightPane);
    corpBannerLbl->setObjectName(QStringLiteral("aiSettingsCorpBanner"));
    corpBannerLbl->setWordWrap(true);
    corpBannerLbl->setStyleSheet(AiDialogTheme::calloutStyle(AiCalloutKind::Info, darkTheme, 8, 10));
    corpBannerLbl->setVisible(false);
    rightCol->addWidget(corpBannerLbl, 0);

    // Group 1: Connection & Model
    // Ensure zero horizontal overflow inside narrow QScrollAreas
    auto *connGroup = new QGroupBox(tr("Подключение и модель"), rightPane);
    connGroup->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *form = new QFormLayout(connGroup);
    form->setContentsMargins(0, 0, 0, 0);
    configureForm(form);

    auto *profileNameEdit = new QLineEdit(connGroup);
    profileNameEdit->setObjectName(QStringLiteral("aiSettingsProfileNameEdit"));
    profileNameEdit->setPlaceholderText(tr("Например: Claude Code CLI · Sonnet"));
    configureShrinkableEdit(profileNameEdit);

    auto *providerTypeCombo = new QComboBox(connGroup);
    providerTypeCombo->setObjectName(QStringLiteral("aiSettingsProviderCombo"));
    configureShrinkableCombo(providerTypeCombo, 10);
    for (int pt = static_cast<int>(AiProviderType::Ollama); pt <= static_cast<int>(AiProviderType::AntigravityCli); ++pt) {
        const auto t = static_cast<AiProviderType>(pt);
        providerTypeCombo->addItem(AiLlmClient::providerTypeName(t), pt);
    }

    auto *urlLabel = new QLabel(tr("Адрес (URL):"), connGroup);
    auto *urlRowWidget = new QWidget(connGroup);
    urlRowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *urlRow = new QHBoxLayout(urlRowWidget);
    urlRow->setContentsMargins(0, 0, 0, 0);
    urlRow->setSpacing(4);
    auto *urlEdit = new QLineEdit(urlRowWidget);
    urlEdit->setObjectName(QStringLiteral("aiSettingsUrlEdit"));
    configureShrinkableEdit(urlEdit);
    auto *urlBrowseBtn = new QToolButton(urlRowWidget);
    urlBrowseBtn->setObjectName(QStringLiteral("aiSettingsCliBrowseBtn"));
    urlBrowseBtn->setText(QStringLiteral("…"));
    urlBrowseBtn->setFixedSize(26, 24);
    urlBrowseBtn->setToolTip(tr("Выбрать исполняемый файл CLI (*.exe, *.cmd, *.bat)"));
    urlBrowseBtn->setVisible(false);
    connect(urlBrowseBtn, &QToolButton::clicked, this, [this, urlEdit]() {
        const QString chosen = QFileDialog::getOpenFileName(
            this,
            tr("Выберите исполняемый файл CLI"),
            urlEdit->text().trimmed(),
            tr("Исполняемые файлы (*.exe *.cmd *.bat);;Все файлы (*)"));
        if (!chosen.isEmpty()) {
            urlEdit->setText(chosen);
        }
    });
    urlRow->addWidget(urlEdit, 1);
    urlRow->addWidget(urlBrowseBtn, 0);

    auto *keyRowWidget = new QWidget(connGroup);
    keyRowWidget->setObjectName(QStringLiteral("aiSettingsKeyRowWidget"));
    keyRowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *keyRow = new QHBoxLayout(keyRowWidget);
    keyRow->setContentsMargins(0, 0, 0, 0);
    keyRow->setSpacing(4);
    auto *keyEdit = new QLineEdit(keyRowWidget);
    keyEdit->setObjectName(QStringLiteral("aiSettingsApiKeyEdit"));
    configureShrinkableEdit(keyEdit);
    keyEdit->setEchoMode(QLineEdit::Password);
    auto *revealKeyBtn = new QToolButton(keyRowWidget);
    revealKeyBtn->setObjectName(QStringLiteral("aiSettingsRevealKeyBtn"));
    revealKeyBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Eye, darkTheme, false, 14));
    revealKeyBtn->setCheckable(true);
    revealKeyBtn->setFixedSize(26, 26);
    revealKeyBtn->setToolTip(tr("Показать / скрыть API-ключ"));
    connect(revealKeyBtn, &QToolButton::toggled, this, [keyEdit, revealKeyBtn, darkTheme](bool show) {
        keyEdit->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
        revealKeyBtn->setIcon(AiDialogTheme::buttonIcon(show ? AiIcon::EyeOff : AiIcon::Eye, darkTheme, false, 14));
    });
    keyRow->addWidget(keyEdit, 1);
    keyRow->addWidget(revealKeyBtn, 0);

    auto *modelRowWidget = new QWidget(connGroup);
    modelRowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *modelRow = new QHBoxLayout(modelRowWidget);
    modelRow->setContentsMargins(0, 0, 0, 0);
    modelRow->setSpacing(5);
    auto *modelCombo = new QComboBox(modelRowWidget);
    modelCombo->setEditable(true);
    configureShrinkableCombo(modelCombo, 10);
    auto *refreshModelsBtn = new QPushButton(tr("Список"), modelRowWidget);
    refreshModelsBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Refresh, darkTheme, false, 13));
    refreshModelsBtn->setObjectName(QStringLiteral("aiSettingsRefreshModelsBtn"));
    refreshModelsBtn->setStyleSheet(QStringLiteral("padding: 5px 8px;"));
    configureCompactButton(refreshModelsBtn);
    refreshModelsBtn->setToolTip(tr("Загрузить актуальный каталог моделей с сервера провайдера (/models)"));
    modelRow->addWidget(modelCombo, 1);
    modelRow->addWidget(refreshModelsBtn, 0);

    auto *extraEdit = new QLineEdit(connGroup);
    configureShrinkableEdit(extraEdit);
    auto *extraLabel = new QLabel(tr("Доп. параметр:"), connGroup);

    form->addRow(tr("Название:"), profileNameEdit);
    form->addRow(tr("Провайдер:"), providerTypeCombo);
    form->addRow(urlLabel, urlRowWidget);
    form->addRow(tr("API-ключ:"), keyRowWidget);
    form->addRow(tr("Модель:"), modelRowWidget);
    form->addRow(extraLabel, extraEdit);
    rightCol->addWidget(connGroup, 0);

    // Group 2: Intuitive Model Generation Style, Memory & Output Limits
    auto *paramsGroup = new QGroupBox(tr("Параметры ответа и памяти модели"), rightPane);
    paramsGroup->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *paramsLay = new QVBoxLayout(paramsGroup);
    paramsLay->setContentsMargins(0, 0, 0, 0);
    paramsLay->setSpacing(6);

    auto *paramsForm = new QFormLayout();
    paramsForm->setContentsMargins(0, 0, 0, 0);
    configureForm(paramsForm);

    // 1) Стиль ответов (Температура)
    const QString tempTip = tr(
        "Стиль ответов (параметр «температура», от 0.0 до 1.5) — управляет строгостью нейросети:\n"
        "• Авто — по умолчанию модели (рекомендуется) — поле temperature не передаётся в API, "
        "поэтому рассуждающие и обычные модели используют свои штатные настройки (меньше риск зацикливания).\n"
        "• 0.0 (Строгий) — максимально одинаковые ответы без вариаций (формулы, таблицы, SQL).\n"
        "• 0.2 (Точный инженерный) — для чертежей DWG, норм ГОСТ/СП, расчётов и работы с инструментами.\n"
        "• 0.4 (Сбалансированный) — естественный деловой стиль для официальных писем, ПЗ и отчётов.\n"
        "• 0.7 (Свободный) — больше вариантов формулировок и идей.\n"
        "Совет: для рассуждающих моделей оставляйте «Авто» — принудительная низкая температура повышает риск повторов в мыслях.");

    auto *tempRowWidget = new QWidget(paramsGroup);
    tempRowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *tempRow = new QHBoxLayout(tempRowWidget);
    tempRow->setContentsMargins(0, 0, 0, 0);
    tempRow->setSpacing(6);

    auto *tempPresetCombo = new QComboBox(tempRowWidget);
    configureShrinkableCombo(tempPresetCombo, 10);
    tempPresetCombo->addItem(tr("Авто (по модели)"), -2);
    tempPresetCombo->addItem(tr("Строгий (0.0)"), 0);
    tempPresetCombo->addItem(tr("Точный инженерный (0.2)"), 200);
    tempPresetCombo->addItem(tr("Сбалансированный (0.4)"), 400);
    tempPresetCombo->addItem(tr("Свободный (0.7)"), 700);
    tempPresetCombo->addItem(tr("Своё значение…"), -1);
    tempPresetCombo->setToolTip(tempTip);

    auto *tempSpin = new QDoubleSpinBox(tempRowWidget);
    tempSpin->setRange(0.0, 1.5);
    tempSpin->setSingleStep(0.1);
    tempSpin->setDecimals(2);
    tempSpin->setMinimumWidth(82);
    tempSpin->setToolTip(tempTip);

    tempRow->addWidget(tempPresetCombo, 1);
    tempRow->addWidget(tempSpin, 0);

    // 2) Память диалога (Окно контекста)
    const QString ctxTip = tr(
        "Память диалога (окно контекста модели, в тысячах токенов; 1K токенов ≈ 1.5 страницы текста А4):\n"
        "Показывает, сколько сообщений, таблиц и прочитанных документов одновременно помещается в память текущего чата.\n\n"
        "• «Авто по модели» (рекомендуется) — программа сама подставляет паспортный объём памяти выбранной модели (32K / 128K / 200K / 1M).\n"
        "  До заполнения на 70% история хранится целиком; свыше 82% старые шаги аккуратно конспектируются без потери ID и фактов.\n"
        "• Когда стоит задать вручную:\n"
        "  — для локального сервера Ollama / vLLM с ограниченной видеопамятью (например, 16K или 32K);\n"
        "  — если хотите, чтобы длинные диалоги сжимались раньше ради экономии входных токенов.");

    auto *ctxRowWidget = new QWidget(paramsGroup);
    ctxRowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *ctxRow = new QHBoxLayout(ctxRowWidget);
    ctxRow->setContentsMargins(0, 0, 0, 0);
    ctxRow->setSpacing(6);

    auto *ctxPresetCombo = new QComboBox(ctxRowWidget);
    configureShrinkableCombo(ctxPresetCombo, 10);
    ctxPresetCombo->addItem(tr("Авто (по модели)"), 0);
    ctxPresetCombo->addItem(tr("32K (~50 стр.)"), 32);
    ctxPresetCombo->addItem(tr("64K (~100 стр.)"), 64);
    ctxPresetCombo->addItem(tr("128K (~200 стр.)"), 128);
    ctxPresetCombo->addItem(tr("200K (~320 стр.)"), 200);
    ctxPresetCombo->addItem(tr("256K (~400 стр.)"), 256);
    ctxPresetCombo->addItem(tr("1M (крупные архивы)"), 1000);
    ctxPresetCombo->addItem(tr("Вручную (тыс. ток.)…"), -1);
    ctxPresetCombo->setToolTip(ctxTip);

    auto *ctxSpin = new QSpinBox(ctxRowWidget);
    ctxSpin->setRange(8, 2000);
    ctxSpin->setSingleStep(16);
    ctxSpin->setValue(128);
    ctxSpin->setSuffix(tr("K"));
    ctxSpin->setMinimumWidth(92);
    ctxSpin->setToolTip(ctxTip);
    ctxSpin->setVisible(false);

    ctxRow->addWidget(ctxPresetCombo, 1);
    ctxRow->addWidget(ctxSpin, 0);

    // 3) Лимит одного ответа (max_tokens)
    const QString maxOutTip = tr(
        "Максимальная длина одного ответа/шага нейросети (max_tokens; 1 000 токенов ≈ 0.8 страницы текста А4):\n\n"
        "• «Авто — без потолка» (рекомендуется) — сервер использует штатный максимум модели.\n"
        "  Важно при генерации сложных чертежей DWG и больших документов Word.\n"
        "• Фиксированный лимит (2 048 – 32 768) ограничивает расход выходных токенов.");

    auto *maxOutRowWidget = new QWidget(paramsGroup);
    maxOutRowWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *maxOutRow = new QHBoxLayout(maxOutRowWidget);
    maxOutRow->setContentsMargins(0, 0, 0, 0);
    maxOutRow->setSpacing(6);

    auto *maxOutPresetCombo = new QComboBox(maxOutRowWidget);
    configureShrinkableCombo(maxOutPresetCombo, 10);
    maxOutPresetCombo->addItem(tr("Авто (без лимита)"), 0);
    maxOutPresetCombo->addItem(tr("Короткий — до 2 048 ток."), 2048);
    maxOutPresetCombo->addItem(tr("Стандартный — до 4 096 ток."), 4096);
    maxOutPresetCombo->addItem(tr("Подробный — до 8 192 ток."), 8192);
    maxOutPresetCombo->addItem(tr("Большой — до 16 384 ток."), 16384);
    maxOutPresetCombo->addItem(tr("Макс. — до 32 768 ток."), 32768);
    maxOutPresetCombo->addItem(tr("Вручную (токены)…"), -1);
    maxOutPresetCombo->setToolTip(maxOutTip);

    auto *maxOutSpin = new QSpinBox(maxOutRowWidget);
    maxOutSpin->setRange(512, 64000);
    maxOutSpin->setSingleStep(1024);
    maxOutSpin->setValue(8192);
    maxOutSpin->setMinimumWidth(104);
    maxOutSpin->setToolTip(maxOutTip);
    maxOutSpin->setVisible(false);

    maxOutRow->addWidget(maxOutPresetCombo, 1);
    maxOutRow->addWidget(maxOutSpin, 0);

    auto makeParamLabel = [paramsGroup](const QString &text, const QString &tip) {
        auto *lbl = new QLabel(text, paramsGroup);
        lbl->setToolTip(tip);
        return lbl;
    };
    paramsForm->addRow(makeParamLabel(tr("Стиль ответов:"), tempTip), tempRowWidget);
    paramsForm->addRow(makeParamLabel(tr("Память диалога:"), ctxTip), ctxRowWidget);
    paramsForm->addRow(makeParamLabel(tr("Лимит ответа:"), maxOutTip), maxOutRowWidget);
    paramsLay->addLayout(paramsForm);

    auto *paramsHintLabel = new QLabel(
        tr("💡 По умолчанию параметры уже настроены под инженерные задачи (наведите курсор для подсказки)."),
        paramsGroup);
    paramsHintLabel->setWordWrap(true);
    paramsHintLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 85%;").arg(mutedColor));
    paramsLay->addWidget(paramsHintLabel);

    auto *visionCheck = new QCheckBox(tr("Поддержка Vision (картинки / PDF)"), paramsGroup);
    visionCheck->setToolTip(tr("Если включено, в модель передаются изображения страниц PDF, вставленные скриншоты и PNG-рендеры чертежей DWG.\nЕсли выключено, сканы и PDF читаются локально через встроенный Windows OCR."));
    auto *sslIgnoreCheck = new QCheckBox(tr("Игнорировать ошибки SSL-сертификата"), paramsGroup);
    sslIgnoreCheck->setToolTip(tr("Включайте для серверов с сертификатами Минцифры РФ (GigaChat) или внутрисетевых корпоративных серверов с самоподписанным сертификатом."));
    paramsLay->addWidget(visionCheck);
    paramsLay->addWidget(sslIgnoreCheck);
    rightCol->addWidget(paramsGroup, 0);

    // Compact contour & provider hint box + connection test
    auto *infoFrame = new QFrame(rightPane);
    infoFrame->setProperty("aiRole", QStringLiteral("card"));
    infoFrame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *infoLay = new QVBoxLayout(infoFrame);
    infoLay->setContentsMargins(12, 9, 12, 9);
    infoLay->setSpacing(5);

    auto *tierBanner = new QLabel(infoFrame);
    tierBanner->setWordWrap(true);

    auto *hintLabel = new QLabel(infoFrame);
    hintLabel->setWordWrap(true);
    hintLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 88%;").arg(mutedColor));

    auto *testRow = new QHBoxLayout();
    testRow->setContentsMargins(0, 2, 0, 0);
    testRow->setSpacing(6);
    auto *testBtn = new QPushButton(tr("Проверить"), infoFrame);
    testBtn->setObjectName(QStringLiteral("aiSettingsTestConnectionBtn"));
    testBtn->setToolTip(tr("Проверить подключение к модели"));
    testBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    auto *cliLoginBtn = new QPushButton(tr("Вход в CLI"), infoFrame);
    cliLoginBtn->setObjectName(QStringLiteral("aiSettingsCliLoginBtn"));
    cliLoginBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    cliLoginBtn->setCursor(Qt::PointingHandCursor);
    cliLoginBtn->setVisible(false);

    auto *testStatusEdit = new QPlainTextEdit(infoFrame);
    testStatusEdit->setObjectName(QStringLiteral("aiSettingsTestStatusEdit"));
    testStatusEdit->setReadOnly(true);
    testStatusEdit->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    testStatusEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    testStatusEdit->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    testStatusEdit->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    testStatusEdit->setFrameShape(QFrame::StyledPanel);
    testStatusEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    testStatusEdit->setFixedHeight(36);
    testStatusEdit->setVisible(false);

    auto *copyStatusBtn = new QToolButton(infoFrame);
    copyStatusBtn->setObjectName(QStringLiteral("aiSettingsCopyStatusBtn"));
    copyStatusBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Copy, darkTheme, false, 14));
    copyStatusBtn->setFixedSize(26, 26);
    copyStatusBtn->setToolTip(tr("Скопировать текст результата / ошибки в буфер обмена"));
    copyStatusBtn->setVisible(false);
    connect(copyStatusBtn, &QToolButton::clicked, this, [testStatusEdit]() {
        if (QClipboard *cb = QApplication::clipboard()) {
            cb->setText(testStatusEdit->toPlainText());
        }
    });

    auto setTestStatus = [testStatusEdit, copyStatusBtn, darkTheme](const QString &msg, const QString &lightHex) {
        static const QHash<QString, QString> kOnDark = {{QStringLiteral("#1565c0"), QStringLiteral("#93c5fd")},
                                                        {QStringLiteral("#2e7d32"), QStringLiteral("#4ade80")},
                                                        {QStringLiteral("#c62828"), QStringLiteral("#f87171")}};
        const QString colorHex = darkTheme ? kOnDark.value(lightHex, lightHex) : lightHex;
        const QString trimmed = msg.trimmed();
        if (trimmed.isEmpty()) {
            testStatusEdit->clear();
            testStatusEdit->setVisible(false);
            copyStatusBtn->setVisible(false);
            return;
        }
        testStatusEdit->setPlainText(trimmed);
        testStatusEdit->setStyleSheet(QStringLiteral(
            "QPlainTextEdit#aiSettingsTestStatusEdit { color: %1; background: transparent; border: 1px solid %2; border-radius: 4px; padding: 2px 4px; }")
            .arg(colorHex.isEmpty() ? (darkTheme ? QStringLiteral("#e2e8f0") : QStringLiteral("#1e293b")) : colorHex,
                 darkTheme ? QStringLiteral("#30363d") : QStringLiteral("#cbd5e1")));
        const int lineEst = qMax(trimmed.count(QLatin1Char('\n')) + 1, (trimmed.size() / 76) + 1);
        const int h = qBound(34, 14 + lineEst * 17, 132);
        testStatusEdit->setFixedHeight(h);
        testStatusEdit->setVisible(true);
        copyStatusBtn->setVisible(true);
    };

    testRow->addWidget(testBtn, 0);
    testRow->addWidget(cliLoginBtn, 0);
    testRow->addStretch(1);
    testRow->addWidget(copyStatusBtn, 0);

    infoLay->addWidget(tierBanner);
    infoLay->addWidget(hintLabel);
    infoLay->addLayout(testRow);
    infoLay->addWidget(testStatusEdit);
    rightCol->addWidget(infoFrame, 0);

    // Top-anchor right column so vertical resize never scatters form controls
    rightCol->addStretch(1);
    rightScroll->setWidget(rightPane);

    tabs->addTab(modelsTab, tr("Профили моделей"));

    // =========================================================================
    // TAB 1: Privacy, Data Residency & DLP Shield
    // =========================================================================
    auto *privTab = new QWidget(tabs);
    auto *privLayout = new QVBoxLayout(privTab);
    privLayout->setContentsMargins(6, 6, 6, 6);
    privLayout->setSpacing(8);

    auto *privInfo = new QLabel(tr(
        "<b>Как защищаются данные:</b> бинарные файлы DWG/Word/Excel и база данных не копируются наружу — "
        "при работе с облачными моделями передаются только запрошенные тексты и (если включён Vision) изображения превью. "
        "Ниже можно включить обратимую DLP-маскировку, OpenRouter ZDR, блокировку Vision "
        "или ограничить закрытые проекты локальным сервером (Ollama / корпоративный vLLM)."),
        privTab);
    privInfo->setWordWrap(true);
    privInfo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    privInfo->setStyleSheet(AiDialogTheme::calloutStyle(AiCalloutKind::Info, darkTheme, 7, 10));
    privLayout->addWidget(privInfo, 0);

    if (mData.privacy.policyLockedByAdmin) {
        const QString source = mData.privacy.serverPolicyEnforced
            ? tr("централизованная политика администратора + %1").arg(AiHostRegistry::host()->appIdentity().gpoDisplayPath)
            : AiHostRegistry::host()->appIdentity().gpoDisplayPath;
        QString extra;
        if (!mData.privacy.blockedProjectIds.isEmpty()) {
            extra += tr("\n• Полностью запрещённые проекты для ИИ: #%1")
                         .arg(AiPrivacyShield::formatProjectIdList(mData.privacy.blockedProjectIds));
        }
        if (mData.privacy.readOnlyDbMode) extra += tr("\n• Включён режим «Только чтение БД» (запись через ИИ запрещена).");
        if (!mData.privacy.allowAutonomousMode) extra += tr("\n• Автономный режим отключён администратором.");
        if (!mData.privacy.allowScheduledTasks) extra += tr("\n• Фоновые расписания (Cron) отключены администратором.");
        if (!mData.privacy.allowMcpBridge) extra += tr("\n• Локальный MCP-мост отключён администратором.");
        if (!mData.privacy.webSearchAllowed) extra += tr("\n• Веб-поиск отключён администратором.");
        auto *gpoWarn = new QLabel(tr("⚙️ Действует корпоративная политика (%1). Ограничения безопасности не могут быть ослаблены.%2")
                                   .arg(source, extra), privTab);
        gpoWarn->setWordWrap(true);
        gpoWarn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        gpoWarn->setStyleSheet(QStringLiteral("color: %1; font-weight: bold;").arg(warnColor));
        privLayout->addWidget(gpoWarn, 0);
    }

    auto *privForm = new QFormLayout();
    privForm->setContentsMargins(0, 0, 0, 0);
    configureForm(privForm);

    auto *policyCombo = new QComboBox(privTab);
    configureShrinkableCombo(policyCombo, 10);
    policyCombo->addItem(tr("Все провайдеры (локальные + РФ + облако)"), static_cast<int>(AiAllowedCloudPolicy::All));
    policyCombo->addItem(tr("Только локальные и РФ-облака (152-ФЗ)"), static_cast<int>(AiAllowedCloudPolicy::LocalAndRussianOnly));
    policyCombo->addItem(tr("Строго локальный контур (Ollama / vLLM)"), static_cast<int>(AiAllowedCloudPolicy::LocalOnly));
    policyCombo->setCurrentIndex(qBound(0, static_cast<int>(mData.privacy.allowedPolicy), 2));
    if (mData.privacy.gpoLocks.allowedPolicy) policyCombo->setEnabled(false);

    auto *orDenyCheck = new QCheckBox(tr("Запрет сбора (deny)"), privTab);
    orDenyCheck->setChecked(mData.privacy.openRouterDenyDataCollection);
    if (mData.privacy.gpoLocks.openRouterZdr) orDenyCheck->setEnabled(false);
    orDenyCheck->setToolTip(tr(
        "OpenRouter: запрещать сбор и обучение на промптах (provider.data_collection=\"deny\").\n"
        "Исключает провайдеров, которые сохраняют промпты. Для части моделей (напр. DeepSeek)\n"
        "может перенаправлять запросы на хосты со строгим парсером tool-calls."));

    auto *orZdrCheck = new QCheckBox(tr("Строгий ZDR (zdr=true)"), privTab);
    orZdrCheck->setChecked(mData.privacy.openRouterStrictZdr);
    if (mData.privacy.gpoLocks.openRouterZdr) orZdrCheck->setEnabled(false);
    orZdrCheck->setToolTip(tr("Ограничивает маршрутизацию OpenRouter исключительно провайдерами с контрактом нулевого хранения логов (часть моделей может быть недоступна)."));

    auto *orRow = new QWidget(privTab);
    orRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *orLay = new QVBoxLayout(orRow);
    orLay->setContentsMargins(0, 0, 0, 0);
    orLay->setSpacing(2);
    orLay->addWidget(orDenyCheck);
    orLay->addWidget(orZdrCheck);

    auto *dlpScopeCombo = new QComboBox(privTab);
    configureShrinkableCombo(dlpScopeCombo, 10);
    dlpScopeCombo->addItem(tr("Выкл (передавать тексты как есть)"), static_cast<int>(AiPrivacyScope::Off));
    dlpScopeCombo->addItem(tr("Внешние облачные API"), static_cast<int>(AiPrivacyScope::ForeignOnly));
    dlpScopeCombo->addItem(tr("Все облака (внешние и РФ)"), static_cast<int>(AiPrivacyScope::AllExternal));
    dlpScopeCombo->setCurrentIndex(qBound(0, static_cast<int>(mData.privacy.dlpMaskingScope), 2));
    if (mData.privacy.gpoLocks.dlpMaskingScope) dlpScopeCombo->setEnabled(false);
    dlpScopeCombo->setToolTip(tr(
        "Обратимая маскировка в оперативной памяти (таблица соответствий никогда не сохраняется на диск):\n"
        "автоматически подменяет организации (из БД и по ОПФ), ФИО и логины, названия/шифры проектов и договоры,\n"
        "ИНН/КПП/ОГРН/счета/БИК/СНИЛС/ОКПО, адреса, кадастр, пути файлов, e-mail, телефоны и ваши стоп-слова\n"
        "на метки [ОРГ_1], [ФИО_1], [ПРОЕКТ_1], [ИНН_1], [КОНФИД_1], а после ответа прозрачно восстанавливает их локально."));

    auto *visionBlockCombo = new QComboBox(privTab);
    configureShrinkableCombo(visionBlockCombo, 10);
    visionBlockCombo->addItem(tr("Разрешать превью (по модели)"), static_cast<int>(AiPrivacyScope::Off));
    visionBlockCombo->addItem(tr("Скрывать во внешних облачных API"), static_cast<int>(AiPrivacyScope::ForeignOnly));
    visionBlockCombo->addItem(tr("Скрывать во всех облаках"), static_cast<int>(AiPrivacyScope::AllExternal));
    visionBlockCombo->setCurrentIndex(qBound(0, static_cast<int>(mData.privacy.blockVisionScope), 2));
    if (mData.privacy.gpoLocks.blockVisionScope) visionBlockCombo->setEnabled(false);
    visionBlockCombo->setToolTip(tr(
        "Вырезает растровые изображения (PNG-рендеры чертежей, сканы PDF, скриншоты) из исходящих запросов.\n"
        "Агент продолжит работать по локальному Windows OCR и текстовому разбору DWG."));

    auto *dlpVisionWarn = new QLabel(tr(
        "⚠️ Совет: DLP маскирует текст, но при разрешённом Vision реквизиты со сканов и штампов DWG могут уйти как картинки. "
        "Рекомендуется скрывать изображения для внешних облаков."), privTab);
    dlpVisionWarn->setWordWrap(true);
    dlpVisionWarn->setStyleSheet(QStringLiteral("color: %1; font-size: 86%;").arg(darkTheme ? QStringLiteral("#fbbf24") : QStringLiteral("#b45309")));
    auto updateDlpVisionWarn = [dlpScopeCombo, visionBlockCombo, dlpVisionWarn]() {
        const bool dlpOn = dlpScopeCombo->currentData().toInt() != static_cast<int>(AiPrivacyScope::Off);
        const bool visOff = visionBlockCombo->currentData().toInt() == static_cast<int>(AiPrivacyScope::Off);
        dlpVisionWarn->setVisible(dlpOn && visOff);
    };
    updateDlpVisionWarn();
    connect(dlpScopeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), privTab, updateDlpVisionWarn);
    connect(visionBlockCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), privTab, updateDlpVisionWarn);

    auto *dlpCatWrap = new QWidget(privTab);
    dlpCatWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *dlpCatGrid = new QGridLayout(dlpCatWrap);
    dlpCatGrid->setContentsMargins(0, 0, 0, 0);
    dlpCatGrid->setHorizontalSpacing(8);
    dlpCatGrid->setVerticalSpacing(3);
    auto *dlpOrgsCheck = new QCheckBox(tr("Организации"), dlpCatWrap);
    dlpOrgsCheck->setChecked(mData.privacy.dlpMaskOrganizations);
    auto *dlpPeopleCheck = new QCheckBox(tr("ФИО / логины"), dlpCatWrap);
    dlpPeopleCheck->setChecked(mData.privacy.dlpMaskPeople);
    auto *dlpProjectsCheck = new QCheckBox(tr("Проекты"), dlpCatWrap);
    dlpProjectsCheck->setToolTip(tr("Названия и шифры проектов, номера договоров"));
    dlpProjectsCheck->setChecked(mData.privacy.dlpMaskProjectsAndContracts);
    auto *dlpPathsCheck = new QCheckBox(tr("Адреса и пути"), dlpCatWrap);
    dlpPathsCheck->setChecked(mData.privacy.dlpMaskAddressesAndPaths);
    auto *dlpReqCheck = new QCheckBox(tr("Реквизиты"), dlpCatWrap);
    dlpReqCheck->setToolTip(tr("ИНН, КПП, ОГРН, счета, БИК, СНИЛС, телефоны и e-mail"));
    dlpReqCheck->setChecked(mData.privacy.dlpMaskRequisitesAndContacts);
    auto *dlpWebCheck = new QCheckBox(tr("Веб-фильтр"), dlpCatWrap);
    dlpWebCheck->setChecked(mData.privacy.dlpProtectWebTools);
    if (mData.privacy.gpoLocks.webToolsBlocked) dlpWebCheck->setEnabled(false);
    auto *dlpMcpCheck = new QCheckBox(tr("MCP-мост"), dlpCatWrap);
    dlpMcpCheck->setChecked(mData.privacy.dlpMaskMcpBridge);
    dlpMcpCheck->setToolTip(tr("Обратимо маскирует ответы локального MCP Named Pipe для внешних клиентов (Claude Desktop / Cursor). Закрытые проекты на мосте блокируются всегда."));
    dlpCatGrid->addWidget(dlpOrgsCheck, 0, 0);
    dlpCatGrid->addWidget(dlpPeopleCheck, 1, 0);
    dlpCatGrid->addWidget(dlpProjectsCheck, 2, 0);
    dlpCatGrid->addWidget(dlpPathsCheck, 3, 0);
    dlpCatGrid->addWidget(dlpReqCheck, 0, 1);
    dlpCatGrid->addWidget(dlpWebCheck, 1, 1);
    dlpCatGrid->addWidget(dlpMcpCheck, 2, 1);
    dlpCatGrid->setColumnStretch(0, 1);
    dlpCatGrid->setColumnStretch(1, 1);

    auto *confBox = new QWidget(privTab);
    confBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *confVLay = new QVBoxLayout(confBox);
    confVLay->setContentsMargins(0, 0, 0, 0);
    confVLay->setSpacing(4);
    auto *confIdsEdit = new QLineEdit(AiPrivacyShield::formatProjectIdList(mData.privacy.confidentialProjectIds), confBox);
    configureShrinkableEdit(confIdsEdit);
    confIdsEdit->setPlaceholderText(tr("ID закрытых проектов через запятую: 12, 45, 108"));
    auto *confAllowRuCheck = new QCheckBox(tr("Разрешать РФ-облака"), confBox);
    confAllowRuCheck->setChecked(mData.privacy.confidentialAllowRussian);
    confVLay->addWidget(confIdsEdit);
    confVLay->addWidget(confAllowRuCheck);

    auto *auditBox = new QWidget(privTab);
    auditBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *auditVLay = new QVBoxLayout(auditBox);
    auditVLay->setContentsMargins(0, 0, 0, 0);
    auditVLay->setSpacing(4);
    auto *auditCheck = new QCheckBox(tr("Журнал аудита (метаданные)"), auditBox);
    auditCheck->setToolTip(tr("Тексты запросов, содержимое файлов и API-ключи никогда не сохраняются в журнал."));
    auditCheck->setChecked(mData.privacy.auditLogEnabled);
    if (mData.privacy.gpoLocks.auditLogEnabled) auditCheck->setEnabled(false);
    auto *auditBtnsRow = new QHBoxLayout();
    auditBtnsRow->setContentsMargins(0, 0, 0, 0);
    auditBtnsRow->setSpacing(6);
    auto *openAuditBtn = new QPushButton(tr("Центр аудита…"), auditBox);
    configureCompactButton(openAuditBtn);
    connect(openAuditBtn, &QPushButton::clicked, this, [this]() {
        AiSecurityAuditDialog dlg(this);
        dlg.exec();
    });
    auto *openAuditDirBtn = new QPushButton(tr("Папка"), auditBox);
    configureCompactButton(openAuditDirBtn);
    connect(openAuditDirBtn, &QPushButton::clicked, this, []() {
        const QString p = AiPrivacyShield::auditLogPath();
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(p).absolutePath()));
    });
    auditBtnsRow->addWidget(openAuditBtn);
    auditBtnsRow->addWidget(openAuditDirBtn);
    auditBtnsRow->addStretch(1);
    auditVLay->addWidget(auditCheck);
    auditVLay->addLayout(auditBtnsRow);

    privForm->addRow(tr("Контуры:"), policyCombo);
    privForm->addRow(tr("OpenRouter:"), orRow);
    privForm->addRow(tr("Режим DLP:"), dlpScopeCombo);
    privForm->addRow(tr("Категории:"), dlpCatWrap);
    privForm->addRow(tr("Vision:"), visionBlockCombo);
    privForm->addRow(QString(), dlpVisionWarn);
    privForm->addRow(tr("Закр. проекты:"), confBox);
    privForm->addRow(tr("Аудит-лог:"), auditBox);

    auto *storageBox = new QWidget(privTab);
    storageBox->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *storageVLay = new QVBoxLayout(storageBox);
    storageVLay->setContentsMargins(0, 0, 0, 0);
    storageVLay->setSpacing(4);
    auto *storageTopRow = new QHBoxLayout();
    storageTopRow->setContentsMargins(0, 0, 0, 0);
    storageTopRow->setSpacing(6);
    auto *retentionDaysSpin = new QSpinBox(storageBox);
    retentionDaysSpin->setRange(1, 3650);
    retentionDaysSpin->setValue(AiSessionStore::defaultRetentionDays());
    retentionDaysSpin->setSuffix(tr(" дн."));
    retentionDaysSpin->setMinimumWidth(92);
    retentionDaysSpin->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto *storageStatsLbl = new QLabel(storageBox);
    storageStatsLbl->setWordWrap(true);
    storageStatsLbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    storageStatsLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 86%;").arg(mutedColor));
    auto refreshStorageStatsLbl = [storageStatsLbl]() {
        const QJsonObject sum = AiSessionStore::classifiedStorageSummary();
        storageStatsLbl->setText(
            tr("%1 · шифр.: %2, старых: %3")
                .arg(sum.value(QStringLiteral("backend")).toString())
                .arg(sum.value(QStringLiteral("classified_sessions")).toInt(0))
                .arg(sum.value(QStringLiteral("legacy_unmigrated")).toInt(0)));
    };
    refreshStorageStatsLbl();
    storageTopRow->addWidget(new QLabel(tr("TTL:"), storageBox), 0);
    storageTopRow->addWidget(retentionDaysSpin, 0);
    storageTopRow->addWidget(storageStatsLbl, 1);

    auto *storageBtnRow = new QHBoxLayout();
    storageBtnRow->setContentsMargins(0, 0, 0, 0);
    storageBtnRow->setSpacing(6);
    auto *migrateSessBtn = new QPushButton(tr("Миграция"), storageBox);
    configureCompactButton(migrateSessBtn);
    connect(migrateSessBtn, &QPushButton::clicked, this, [this, refreshStorageStatsLbl]() {
        const AiMigrationReport rep = AiSessionStore::migrateLegacySessionsToClassified();
        refreshStorageStatsLbl();
        QMessageBox::information(this, tr("Миграция сессий"),
                                 tr("Перенесено: %1, осталось: %2").arg(rep.migratedCount).arg(rep.remainingCount));
    });
    auto *purgeSessBtn = new QPushButton(tr("Очистить TTL"), storageBox);
    configureCompactButton(purgeSessBtn);
    connect(purgeSessBtn, &QPushButton::clicked, this, [this, refreshStorageStatsLbl]() {
        const AiPurgeReport rep = AiSessionStore::purgeExpiredClassifiedSessions();
        refreshStorageStatsLbl();
        QMessageBox::information(this, tr("Очистка по TTL"),
                                 tr("Удалено артефактов: %1, сессий: %2").arg(rep.removedArtifacts).arg(rep.removedSessions));
    });
    storageBtnRow->addWidget(migrateSessBtn);
    storageBtnRow->addWidget(purgeSessBtn);
    storageBtnRow->addStretch(1);
    storageVLay->addLayout(storageTopRow);
    storageVLay->addLayout(storageBtnRow);
    privForm->addRow(tr("Хранение:"), storageBox);

    auto *dlpCard = new QGroupBox(tr("Контур облаков и DLP-маскировка"), privTab);
    dlpCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *dlpCardLay = new QVBoxLayout(dlpCard);
    dlpCardLay->setContentsMargins(0, 0, 0, 0);
    dlpCardLay->addLayout(privForm);
    privLayout->addWidget(dlpCard, 0);

    auto *termsCard = new QGroupBox(tr("Корпоративные стоп-слова DLP (по одному на строку)"), privTab);
    termsCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    auto *termsCardLay = new QVBoxLayout(termsCard);
    termsCardLay->setContentsMargins(0, 0, 0, 0);
    termsCardLay->setSpacing(6);

    auto *termsHdrRow = new QHBoxLayout();
    termsHdrRow->setContentsMargins(0, 0, 0, 0);
    termsHdrRow->setSpacing(6);
    auto *termsHintLbl = new QLabel(tr("Можно развернуть редактор для удобной работы с длинным списком."), termsCard);
    termsHintLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(mutedColor));
    termsHintLbl->setWordWrap(true);
    termsHintLbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *expandTermsBtn = new QPushButton(tr("Развернуть…"), termsCard);
    expandTermsBtn->setObjectName(QStringLiteral("aiSettingsExpandTermsBtn"));
    expandTermsBtn->setToolTip(tr("Открыть список стоп-слов DLP в большом окне редактирования"));
    configureCompactButton(expandTermsBtn);
    termsHdrRow->addWidget(termsHintLbl, 1);
    termsHdrRow->addWidget(expandTermsBtn, 0);
    termsCardLay->addLayout(termsHdrRow, 0);

    auto *termsEdit = new QPlainTextEdit(mData.privacy.customProtectedTerms.join(QLatin1Char('\n')), termsCard);
    termsEdit->setPlaceholderText(tr("Например:\nСпецобъект Северный-5\nООО «Заказчик»\nШифр-2026-Секрет"));
    termsEdit->setMinimumHeight(96);
    termsEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    termsCardLay->addWidget(termsEdit, 1);

    auto openExpandedTextEditor = [this, darkTheme](const QString &title, QPlainTextEdit *target, int w, int h) {
        if (!target) return;
        QDialog dlg(this);
        dlg.setWindowTitle(title);
        dlg.setModal(true);
        dlg.resize(w, h);
        dlg.setMinimumSize(480, 340);
        auto *dl = new QVBoxLayout(&dlg);
        dl->setContentsMargins(10, 10, 10, 10);
        dl->setSpacing(8);
        auto *edit = new QPlainTextEdit(target->toPlainText(), &dlg);
        edit->setPlaceholderText(target->placeholderText());
        dl->addWidget(edit, 1);
        auto *stats = new QLabel(&dlg);
        auto updateStats = [edit, stats]() {
            const QString txt = edit->toPlainText();
            const int lines = txt.isEmpty() ? 0 : txt.split(QLatin1Char('\n')).size();
            stats->setText(QObject::tr("Строк: %1 · Символов: %2").arg(lines).arg(txt.size()));
        };
        updateStats();
        connect(edit, &QPlainTextEdit::textChanged, &dlg, updateStats);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        if (auto *okBtn = bb->button(QDialogButtonBox::Ok)) okBtn->setText(tr("Применить"));
        if (auto *cancelBtn = bb->button(QDialogButtonBox::Cancel)) cancelBtn->setText(tr("Отмена"));
        connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        auto *bottom = new QHBoxLayout();
        bottom->addWidget(stats, 1);
        bottom->addWidget(bb, 0);
        dl->addLayout(bottom, 0);
        AiDialogTheme::apply(&dlg, darkTheme);
        if (dlg.exec() == QDialog::Accepted) {
            target->setPlainText(edit->toPlainText());
        }
    };
    connect(expandTermsBtn, &QPushButton::clicked, this, [openExpandedTextEditor, termsEdit]() {
        openExpandedTextEditor(tr("Корпоративные и личные стоп-слова DLP"), termsEdit, 820, 560);
    });

    auto *dpapiLabel = new QLabel(tr("Хранение секретов: все API-ключи провайдеров, веб-поиска и пароль прокси шифруются через Windows DPAPI."), termsCard);
    dpapiLabel->setWordWrap(true);
    dpapiLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    dpapiLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(mutedColor));
    termsCardLay->addWidget(dpapiLabel, 0);
    privLayout->addWidget(termsCard, 1);

    tabs->addTab(makeTabScroll(privTab, tabs), tr("Защита и DLP"));

    // =========================================================================
    // TAB 2: Чат и агент (global agent settings + expanding System Prompt editor)
    // =========================================================================
    auto *agentTab = new QWidget(tabs);
    auto *agentLayout = new QVBoxLayout(agentTab);
    agentLayout->setContentsMargins(6, 6, 6, 6);
    agentLayout->setSpacing(8);

    auto *globalGroup = new QGroupBox(tr("Поведение агента, экономия токенов и интерфейс чата"), agentTab);
    globalGroup->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *globalForm = new QFormLayout(globalGroup);
    globalForm->setContentsMargins(0, 0, 0, 0);
    configureForm(globalForm);

    auto *reasoningCombo = new QComboBox(globalGroup);
    configureShrinkableCombo(reasoningCombo, 10);
    reasoningCombo->addItem(tr("Авто (по умолчанию модели)"), static_cast<int>(AiReasoningEffort::Auto));
    reasoningCombo->addItem(tr("Выкл (быстро и дёшево)"), static_cast<int>(AiReasoningEffort::Off));
    reasoningCombo->addItem(tr("Низкая (~1K ток.)"), static_cast<int>(AiReasoningEffort::Low));
    reasoningCombo->addItem(tr("Средняя (~4K ток.)"), static_cast<int>(AiReasoningEffort::Medium));
    reasoningCombo->addItem(tr("Высокая (~12K ток.)"), static_cast<int>(AiReasoningEffort::High));
    reasoningCombo->setCurrentIndex(qBound(0, static_cast<int>(mData.reasoningEffort), reasoningCombo->count() - 1));
    reasoningCombo->setToolTip(tr(
        "Управление глубиной рассуждений (thinking/reasoning) для российских, китайских и облачных моделей:\n"
        "• DeepSeek / Zhipu GLM / Kimi: thinking + reasoning_effort\n"
        "• Qwen / Alibaba DashScope: enable_thinking + thinking_budget\n"
        "• GigaChat / YandexGPT: reasoning_effort (с автооткатом для моделей без thinking)\n"
        "• Ollama / vLLM / OpenRouter / OpenAI / Gemini / Anthropic: нативные параметры.\n"
        "Также доступно прямо над полем ввода чата."));

    auto *scopeCombo = new QComboBox(globalGroup);
    configureShrinkableCombo(scopeCombo, 10);
    scopeCombo->addItem(tr("🤖 Авто (умный подбор · рек.)"), static_cast<int>(AiToolScope::Auto));
    scopeCombo->addItem(tr("🧰 Все инструменты (~115+)"), static_cast<int>(AiToolScope::All));
    {
        int sIdx = scopeCombo->findData(static_cast<int>(mData.toolScope));
        if (sIdx < 0) sIdx = 0;
        scopeCombo->setCurrentIndex(sIdx);
    }
    scopeCombo->setToolTip(tr(
        "• 🤖 Авто — передаёт базовые инструменты + нужную группу по файлам/запросу и сам догружает другие разделы по ходу диалога (экономия входа в 3–5×).\n"
        "• 🧰 Все — передаёт весь каталог инструментов в каждом запросе."));

    auto *helperCombo = new QComboBox(globalGroup);
    configureShrinkableCombo(helperCombo, 10);
    helperCombo->setToolTip(tr(
        "Отдельная быстрая/дешёвая или локальная модель для служебных фоновых задач:\n"
        "автообновления PROJECT.md и сжатия длинной истории диалога."));

    auto *fontAndStepsWrap = new QWidget(globalGroup);
    fontAndStepsWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *fontAndStepsRow = new QHBoxLayout(fontAndStepsWrap);
    fontAndStepsRow->setContentsMargins(0, 0, 0, 0);
    fontAndStepsRow->setSpacing(6);
    auto *fontSpin = new QSpinBox(fontAndStepsWrap);
    fontSpin->setRange(7, 18);
    fontSpin->setSuffix(" pt");
    fontSpin->setValue(mData.chatFontPointSize);
    fontSpin->setMinimumWidth(84);

    auto *maxStepsSpin = new QSpinBox(fontAndStepsWrap);
    maxStepsSpin->setRange(0, 250);
    maxStepsSpin->setSpecialValueText(tr("∞"));
    maxStepsSpin->setValue(qBound(0, mData.maxAgentSteps, 250));
    maxStepsSpin->setMinimumWidth(84);
    maxStepsSpin->setToolTip(tr("Максимум последовательных вызовов инструментов за один ход (0 = без лимита, защита от зацикливания работает отдельно)."));

    fontAndStepsRow->addWidget(fontSpin);
    fontAndStepsRow->addWidget(new QLabel(tr("Циклы:"), fontAndStepsWrap));
    fontAndStepsRow->addWidget(maxStepsSpin);
    fontAndStepsRow->addStretch(1);

    auto *perfWrap = new QWidget(globalGroup);
    perfWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *perfGrid = new QGridLayout(perfWrap);
    perfGrid->setContentsMargins(0, 0, 0, 0);
    perfGrid->setHorizontalSpacing(8);
    perfGrid->setVerticalSpacing(2);
    auto *streamCheck = new QCheckBox(tr("Streaming"), perfWrap);
    streamCheck->setChecked(mData.enableStreaming);
    auto *cacheCheck = new QCheckBox(tr("Кэш промпта"), perfWrap);
    cacheCheck->setToolTip(tr("Prompt Caching — ускоряет ответы и снижает стоимость повторных запросов"));
    cacheCheck->setChecked(mData.enablePromptCaching);
    auto *economyCheck = new QCheckBox(tr("Экономия"), perfWrap);
    economyCheck->setToolTip(tr("Компактный системный гайд и сжатые схемы инструментов для экономии входных токенов."));
    economyCheck->setChecked(mData.economyMode);
    auto *autoKbCheck = new QCheckBox(tr("Авто-БЗ"), perfWrap);
    autoKbCheck->setToolTip(tr("Автоматически обновлять базу знаний проекта (PROJECT.md) в фоновом режиме."));
    autoKbCheck->setChecked(mData.autoUpdateProjectKnowledge);
    auto *feedbackBarCheck = new QCheckBox(tr("Панель оценки ответов (👍 / 👎)"), perfWrap);
    feedbackBarCheck->setObjectName(QStringLiteral("aiSettingsShowFeedbackBarCheck"));
    feedbackBarCheck->setToolTip(
        tr("Показывать ненавязчивую строку оценки после ответа ИИ (если сбор оценок включён). "
           "Можно выключить в любой момент, чтобы панель не отвлекала от работы."));
    feedbackBarCheck->setChecked(mData.showQualityFeedbackBar);
    perfGrid->addWidget(streamCheck, 0, 0);
    perfGrid->addWidget(cacheCheck, 0, 1);
    perfGrid->addWidget(economyCheck, 1, 0);
    perfGrid->addWidget(autoKbCheck, 1, 1);
    perfGrid->addWidget(feedbackBarCheck, 2, 0, 1, 2);
    perfGrid->setColumnStretch(0, 1);
    perfGrid->setColumnStretch(1, 1);

    globalForm->addRow(tr("Рассуждения:"), reasoningCombo);
    globalForm->addRow(tr("Инструменты:"), scopeCombo);
    globalForm->addRow(tr("Фон. модель:"), helperCombo);
    globalForm->addRow(tr("Шрифт чата:"), fontAndStepsWrap);
    globalForm->addRow(tr("Режимы:"), perfWrap);

    if (!mData.mcpPipePath.isEmpty()) {
        auto *pipeWrap = new QWidget(globalGroup);
        pipeWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto *pipeRow = new QHBoxLayout(pipeWrap);
        pipeRow->setContentsMargins(0, 0, 0, 0);
        pipeRow->setSpacing(6);
        auto *pipeEdit = new QLineEdit(mData.mcpPipePath, pipeWrap);
        pipeEdit->setReadOnly(true);
        configureShrinkableEdit(pipeEdit);
        auto *copyBtn = new QPushButton(tr("Копировать"), pipeWrap);
        configureCompactButton(copyBtn);
        connect(copyBtn, &QPushButton::clicked, this, [pipeEdit]() {
            QApplication::clipboard()->setText(pipeEdit->text());
        });
        pipeRow->addWidget(pipeEdit, 1);
        pipeRow->addWidget(copyBtn, 0);
        globalForm->addRow(tr("MCP Pipe:"), pipeWrap);
    }
    agentLayout->addWidget(globalGroup, 0);

    auto *promptCard = new QGroupBox(tr("Системный промпт"), agentTab);
    promptCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    auto *promptCardLay = new QVBoxLayout(promptCard);
    promptCardLay->setContentsMargins(0, 0, 0, 0);
    promptCardLay->setSpacing(6);

    auto *promptHeaderRow = new QHBoxLayout();
    QString guideSrc;
    AiDomainGuide::loadFullGuide(&guideSrc);
    auto *promptLabel = new QLabel(tr("Источник: %1").arg(guideSrc), promptCard);
    promptLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(mutedColor));
    promptLabel->setWordWrap(true);
    promptLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *expandPromptBtn = new QPushButton(tr("Развернуть…"), promptCard);
    expandPromptBtn->setObjectName(QStringLiteral("aiSettingsExpandPromptBtn"));
    expandPromptBtn->setToolTip(tr("Открыть системный промпт в большом окне редактирования"));
    configureCompactButton(expandPromptBtn);
    auto *resetPromptBtn = new QPushButton(tr("Сбросить"), promptCard);
    resetPromptBtn->setToolTip(tr("Сбросить системный промпт к встроенному инженерному гайду"));
    configureCompactButton(resetPromptBtn);
    promptHeaderRow->addWidget(promptLabel, 1);
    promptHeaderRow->addWidget(expandPromptBtn, 0);
    promptHeaderRow->addWidget(resetPromptBtn, 0);
    promptCardLay->addLayout(promptHeaderRow, 0);

    auto *promptEdit = new QPlainTextEdit(mData.systemPrompt, promptCard);
    promptEdit->setMinimumHeight(150);
    promptEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    promptCardLay->addWidget(promptEdit, 1);
    agentLayout->addWidget(promptCard, 1);

    connect(expandPromptBtn, &QPushButton::clicked, this, [openExpandedTextEditor, promptEdit]() {
        openExpandedTextEditor(tr("Системный промпт"), promptEdit, 920, 640);
    });
    connect(resetPromptBtn, &QPushButton::clicked, this, [promptEdit]() {
        promptEdit->setPlainText(AiDomainGuide::loadFullGuide());
    });

    tabs->addTab(makeTabScroll(agentTab, tabs), tr("Чат и агент"));

    // =========================================================================
    // TAB 3: Сеть и веб-поиск (top-anchored groups + bottom stretch)
    // =========================================================================
    auto *netTab = new QWidget(tabs);
    auto *netLayout = new QVBoxLayout(netTab);
    netLayout->setContentsMargins(6, 6, 6, 6);
    netLayout->setSpacing(10);

    // ── Web search & normative lookup settings ──
    auto *webGroup = new QGroupBox(tr("Веб-поиск и проверка нормативов в Интернете"), netTab);
    webGroup->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    webGroup->setCheckable(true);
    webGroup->setChecked(mData.webSearch.enabled);
    webGroup->setToolTip(tr(
        "Позволяет агенту искать актуальные ГОСТ/СП/СНиП/ПП РФ и каталоги оборудования в Интернете.\n"
        "Доступ к локальной сети (localhost, 192.168.x.x, 10.x.x.x) всегда аппаратно заблокирован."));

    auto *webForm = new QFormLayout(webGroup);
    webForm->setContentsMargins(0, 0, 0, 0);
    configureForm(webForm);

    if (!mData.privacy.webSearchAllowed) {
        webGroup->setChecked(false);
        webGroup->setEnabled(false);
        auto *webLockLbl = new QLabel(tr("⛔ Веб-поиск отключён администратором."), webGroup);
        webLockLbl->setWordWrap(true);
        webLockLbl->setStyleSheet(QStringLiteral("color: %1; font-weight: bold;").arg(darkTheme ? QStringLiteral("#f87171") : QStringLiteral("#991b1b")));
        webForm->addRow(webLockLbl);
    } else if (corpSearxngForced) {
        auto *sxLockLbl = new QLabel(tr("🔒 Администратором задан корпоративный SearXNG."), webGroup);
        sxLockLbl->setWordWrap(true);
        sxLockLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 86%;").arg(infoColor));
        webForm->addRow(sxLockLbl);
    }

    auto *webProviderCombo = new QComboBox(webGroup);
    configureShrinkableCombo(webProviderCombo, 10);
    webProviderCombo->addItem(tr("Serper.dev — Google Search API"), QStringLiteral("serper"));
    webProviderCombo->addItem(tr("Tavily Search API"), QStringLiteral("tavily"));
    webProviderCombo->addItem(tr("Brave Search API"), QStringLiteral("brave"));
    webProviderCombo->addItem(tr("Yandex Search API v2 (РФ / ГОСТ)"), QStringLiteral("yandex"));
    webProviderCombo->addItem(tr("SearXNG (корпоративный инстанс)"), QStringLiteral("searxng"));
    webProviderCombo->addItem(tr("Через активного провайдера LLM"), QStringLiteral("llm_native"));
    webProviderCombo->addItem(tr("DuckDuckGo + Bing (бесплатно)"), QStringLiteral("duckduckgo"));
    {
        int idx = webProviderCombo->findData(mData.webSearch.provider.toLower());
        if (idx < 0) idx = webProviderCombo->findData(QStringLiteral("duckduckgo"));
        if (idx < 0) idx = 0;
        webProviderCombo->setCurrentIndex(idx);
    }

    auto *webCredLabel = new QLabel(tr("API-ключ / URL:"), webGroup);
    auto *webCredWrap = new QWidget(webGroup);
    webCredWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *webCredRow = new QHBoxLayout(webCredWrap);
    webCredRow->setContentsMargins(0, 0, 0, 0);
    webCredRow->setSpacing(4);
    auto *webKeyEdit = new QLineEdit(mData.webSearch.apiKey, webCredWrap);
    configureShrinkableEdit(webKeyEdit);
    webKeyEdit->setEchoMode(QLineEdit::Password);
    auto *webUrlEdit = new QLineEdit(mData.webSearch.customEndpoint, webCredWrap);
    configureShrinkableEdit(webUrlEdit);
    webUrlEdit->setPlaceholderText(QStringLiteral("https://searxng.company.local"));
    auto *webFolderIdEdit = new QLineEdit(mData.webSearch.folderId, webGroup);
    configureShrinkableEdit(webFolderIdEdit);
    webFolderIdEdit->setPlaceholderText(QStringLiteral("b1g... (Folder ID Яндекс Облака)"));
    auto *webFolderLabel = new QLabel(tr("Folder ID:"), webGroup);
    webCredRow->addWidget(webKeyEdit, 1);
    webCredRow->addWidget(webUrlEdit, 1);

    if (corpSearxngForced) {
        webProviderCombo->setEnabled(false);
        webUrlEdit->setEnabled(false);
    }

    auto *webHintLabel = new QLabel(webGroup);
    webHintLabel->setWordWrap(true);
    webHintLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    webHintLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 11px;").arg(mutedColor));

    auto updateWebProviderFields = [webProviderCombo, webCredLabel, webKeyEdit, webUrlEdit, webFolderLabel, webFolderIdEdit, webHintLabel]() {
        const QString prov = webProviderCombo->currentData().toString();
        webFolderLabel->setVisible(false);
        webFolderIdEdit->setVisible(false);
        if (prov == QLatin1String("duckduckgo")) {
            webCredLabel->setVisible(false);
            webKeyEdit->setVisible(false);
            webUrlEdit->setVisible(false);
            webHintLabel->setText(tr("Бесплатный парсинг без ключа часто блокируется антиботом (HTTP 202/403). Тихая подмена на Wikipedia отключена — при блокировке вернётся честная ошибка."));
        } else if (prov == QLatin1String("llm_native")) {
            webCredLabel->setVisible(false);
            webKeyEdit->setVisible(false);
            webUrlEdit->setVisible(false);
            webHintLabel->setText(tr("Использует встроенный веб-поиск активного API-профиля (Google Gemini, OpenAI, Anthropic Claude или OpenRouter). Для CLI-подписок и Ollama выберите Serper / Tavily / Yandex / SearXNG."));
        } else if (prov == QLatin1String("searxng")) {
            webCredLabel->setText(tr("URL SearXNG:"));
            webCredLabel->setVisible(true);
            webKeyEdit->setVisible(false);
            webUrlEdit->setVisible(true);
            webHintLabel->setText(tr("Путь /search добавляется автоматически, если не указан. Для закрытого контура можно развернуть локальный инстанс SearXNG."));
        } else if (prov == QLatin1String("yandex")) {
            webCredLabel->setText(tr("Yandex API Key:"));
            webCredLabel->setVisible(true);
            webKeyEdit->setPlaceholderText(QStringLiteral("AQVN... (или IAM-токен t1....)"));
            webKeyEdit->setVisible(true);
            webUrlEdit->setVisible(false);
            webFolderLabel->setVisible(true);
            webFolderIdEdit->setVisible(true);
            webHintLabel->setText(tr("Yandex Cloud Search API v2 — лучший вариант для российских ГОСТ/СП и docs.cntd.ru. Требуются API-ключ и Folder ID каталога."));
        } else if (prov == QLatin1String("serper")) {
            webCredLabel->setText(tr("Serper API Key:"));
            webCredLabel->setVisible(true);
            webKeyEdit->setPlaceholderText(QStringLiteral("API-ключ с serper.dev"));
            webKeyEdit->setVisible(true);
            webUrlEdit->setVisible(false);
            webHintLabel->setText(tr("Прямая выдача Google Search API (serper.dev, 2500 бесплатных запросов при регистрации). Работает с любыми моделями и CLI-подписками."));
        } else {
            webCredLabel->setText(prov == QLatin1String("tavily") ? tr("Tavily API Key:") : tr("Brave API Key:"));
            webCredLabel->setVisible(true);
            webKeyEdit->setPlaceholderText(prov == QLatin1String("tavily") ? QStringLiteral("tvly-...") : QStringLiteral("BSA..."));
            webKeyEdit->setVisible(true);
            webUrlEdit->setVisible(false);
            webHintLabel->setText(prov == QLatin1String("tavily")
                ? tr("Tavily Search API (tavily.com, 1000 бесплатных запросов/мес). Возвращает готовый краткий ответ и чистые выдержки.")
                : tr("Brave Search API (api.search.brave.com). Независимый поисковый индекс без привязки к модели."));
        }
    };
    updateWebProviderFields();
    connect(webProviderCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [updateWebProviderFields](int) {
        updateWebProviderFields();
    });

    auto *webDomainsWrap = new QWidget(webGroup);
    webDomainsWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *webDomainsRow = new QHBoxLayout(webDomainsWrap);
    webDomainsRow->setContentsMargins(0, 0, 0, 0);
    webDomainsRow->setSpacing(6);
    auto *webDomainsEdit = new QLineEdit(mData.webSearch.allowedDomains, webDomainsWrap);
    configureShrinkableEdit(webDomainsEdit);
    webDomainsEdit->setPlaceholderText(tr("Пусто = любые публичные сайты"));
    webDomainsEdit->setToolTip(tr("Белый список доменов через запятую. Если пусто — разрешены любые публичные HTTPS/HTTP сайты (внутренние IP всегда запрещены)."));
    auto *normPresetBtn = new QPushButton(tr("Нормативы"), webDomainsWrap);
    configureCompactButton(normPresetBtn);
    normPresetBtn->setToolTip(tr("Ограничить веб-доступ проверенными базами ГОСТ/СП/законодательства РФ (docs.cntd.ru, minstroyrf.gov.ru, consultant.ru, garant.ru и др.)"));
    connect(normPresetBtn, &QPushButton::clicked, this, [webDomainsEdit]() {
        webDomainsEdit->setText(AiWebTools::defaultNormativeDomains());
    });
    webDomainsRow->addWidget(webDomainsEdit, 1);
    webDomainsRow->addWidget(normPresetBtn, 0);

    auto *webSslCheck = new QCheckBox(tr("Игнорировать ошибки SSL"), webGroup);
    webSslCheck->setToolTip(tr("Включайте при использовании корпоративного HTTPS-прокси с перехватом трафика."));
    webSslCheck->setChecked(mData.webSearch.ignoreSslErrors);

    auto *webTestWrap = new QWidget(webGroup);
    webTestWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *webTestRow = new QHBoxLayout(webTestWrap);
    webTestRow->setContentsMargins(0, 0, 0, 0);
    webTestRow->setSpacing(8);
    auto *testWebSearchBtn = new QPushButton(tr("Проверить поиск"), webTestWrap);
    configureCompactButton(testWebSearchBtn);
    testWebSearchBtn->setToolTip(tr("Выполнить тестовый запрос «ГОСТ Р 21.101-2020» с текущими (ещё не сохранёнными) настройками и показать реальный источник выдачи."));
    auto *webTestResultLabel = new QLabel(webTestWrap);
    webTestResultLabel->setWordWrap(true);
    webTestResultLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    webTestResultLabel->setStyleSheet(QStringLiteral("font-size: 11px; color: %1;").arg(neutralResultColor));
    webTestRow->addWidget(testWebSearchBtn, 0);
    webTestRow->addWidget(webTestResultLabel, 1);

    webForm->addRow(tr("Поисковик:"), webProviderCombo);
    webForm->addRow(webCredLabel, webCredWrap);
    webForm->addRow(webFolderLabel, webFolderIdEdit);
    webForm->addRow(QString(), webHintLabel);
    webForm->addRow(tr("Домены:"), webDomainsWrap);
    webForm->addRow(QString(), webSslCheck);
    webForm->addRow(QString(), webTestWrap);
    netLayout->addWidget(webGroup, 0);

    // ── Corporate HTTP/HTTPS Proxy settings (WinHTTP) ──
    auto *proxyGroup = new QGroupBox(tr("Корпоративный HTTP/HTTPS-прокси (WinHTTP)"), netTab);
    proxyGroup->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    auto *proxyForm = new QFormLayout(proxyGroup);
    proxyForm->setContentsMargins(0, 0, 0, 0);
    configureForm(proxyForm);

    if (corpProxyForced) {
        auto *pxLockLbl = new QLabel(tr("🔒 Параметры прокси принудительно заданы администратором."), proxyGroup);
        pxLockLbl->setWordWrap(true);
        pxLockLbl->setStyleSheet(QStringLiteral("color: %1; font-size: 86%;").arg(infoColor));
        proxyForm->addRow(pxLockLbl);
    }

    auto *proxyModeCombo = new QComboBox(proxyGroup);
    configureShrinkableCombo(proxyModeCombo, 10);
    proxyModeCombo->addItem(tr("Системный прокси Windows (авто / PAC)"), static_cast<int>(AiProxyConfig::SystemAuto));
    proxyModeCombo->addItem(tr("Напрямую (без прокси)"), static_cast<int>(AiProxyConfig::DirectNoProxy));
    proxyModeCombo->addItem(tr("Свой прокси (host:port)"), static_cast<int>(AiProxyConfig::CustomProxy));
    proxyModeCombo->setCurrentIndex(qBound(0, mData.proxy.mode, 2));

    auto *proxyHostEdit = new QLineEdit(mData.proxy.hostPort, proxyGroup);
    configureShrinkableEdit(proxyHostEdit);
    proxyHostEdit->setPlaceholderText(QStringLiteral("proxy.company.local:8080"));
    auto *proxyHostLabel = new QLabel(tr("Адрес прокси:"), proxyGroup);

    auto *proxyAuthWrap = new QWidget(proxyGroup);
    proxyAuthWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *proxyAuthRow = new QHBoxLayout(proxyAuthWrap);
    proxyAuthRow->setContentsMargins(0, 0, 0, 0);
    proxyAuthRow->setSpacing(6);
    auto *proxyUserEdit = new QLineEdit(mData.proxy.username, proxyAuthWrap);
    configureShrinkableEdit(proxyUserEdit);
    proxyUserEdit->setPlaceholderText(tr("Логин (опц.)"));
    auto *proxyPassEdit = new QLineEdit(mData.proxy.password, proxyAuthWrap);
    configureShrinkableEdit(proxyPassEdit);
    proxyPassEdit->setEchoMode(QLineEdit::Password);
    proxyPassEdit->setPlaceholderText(tr("Пароль"));
    proxyAuthRow->addWidget(proxyUserEdit, 1);
    proxyAuthRow->addWidget(proxyPassEdit, 1);
    auto *proxyAuthLabel = new QLabel(tr("Авторизация:"), proxyGroup);

    auto *proxyBypassEdit = new QLineEdit(mData.proxy.bypassList, proxyGroup);
    configureShrinkableEdit(proxyBypassEdit);
    proxyBypassEdit->setPlaceholderText(QStringLiteral("localhost;127.0.0.1;<local>"));
    auto *proxyBypassLabel = new QLabel(tr("Исключения:"), proxyGroup);

    proxyForm->addRow(tr("Режим прокси:"), proxyModeCombo);
    proxyForm->addRow(proxyHostLabel, proxyHostEdit);
    proxyForm->addRow(proxyAuthLabel, proxyAuthWrap);
    proxyForm->addRow(proxyBypassLabel, proxyBypassEdit);

    if (corpProxyForced) {
        proxyModeCombo->setEnabled(false);
        proxyHostEdit->setEnabled(false);
        proxyBypassEdit->setEnabled(false);
    }

    auto updateProxyUi = [proxyModeCombo, proxyHostLabel, proxyHostEdit, proxyAuthLabel, proxyAuthWrap, proxyBypassLabel, proxyBypassEdit]() {
        const bool isCustom = (proxyModeCombo->currentData().toInt() == static_cast<int>(AiProxyConfig::CustomProxy));
        proxyHostLabel->setVisible(isCustom);
        proxyHostEdit->setVisible(isCustom);
        proxyAuthLabel->setVisible(isCustom);
        proxyAuthWrap->setVisible(isCustom);
        proxyBypassLabel->setVisible(isCustom);
        proxyBypassEdit->setVisible(isCustom);
    };
    updateProxyUi();
    connect(proxyModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [updateProxyUi](int) {
        updateProxyUi();
    });
    netLayout->addWidget(proxyGroup, 0);
    netLayout->addStretch(1);

    tabs->addTab(makeTabScroll(netTab, tabs), tr("Сеть и прокси"));
    tabs->setCurrentIndex(qBound(0, initialTab, tabs->count() - 1));

    // Bind modern left sidebar navigation to the hidden-tabbar QTabWidget
    auto *sidebarNav = AiDialogTheme::createBoundSidebar(
        tabs,
        {
            {tr("Модели"), AiIcon::Models},
            {tr("Защита"), AiIcon::Shield},
            {tr("Агент"), AiIcon::ChatAgent},
            {tr("Сеть"), AiIcon::Globe}
        },
        darkTheme,
        114,
        sidebarFrame);
    sidebarLay->addWidget(sidebarNav, 0);
    sidebarLay->addStretch(1);

    // =========================================================================
    // Profile list + editor synchronization (unlimited profiles)
    // =========================================================================
    mEditedIdx = qBound(0, mData.activeProfileIndex, qMax(0, mData.profiles.size() - 1));

    auto stripModelBadge = [](QString text) -> QString {
        text = text.trimmed();
        if (text.startsWith(QStringLiteral("👁 "))) text.remove(0, QStringLiteral("👁 ").size());
        else if (text.startsWith(QStringLiteral("📝 "))) text.remove(0, QStringLiteral("📝 ").size());
        const int sepIdx = text.indexOf(QStringLiteral(" · "));
        if (sepIdx > 0) text = text.left(sepIdx);
        return text.trimmed();
    };

    auto rebuildHelperCombo = [this, helperCombo]() {
        const QString prevHelperId = (mData.helperProfileIndex >= 0 && mData.helperProfileIndex < mData.profiles.size())
            ? mData.profiles[mData.helperProfileIndex].id : QString();
        helperCombo->blockSignals(true);
        helperCombo->clear();
        helperCombo->addItem(tr("Как основная модель"), QString());
        int matchRow = 0;
        for (int i = 0; i < mData.profiles.size(); ++i) {
            const auto &p = mData.profiles[i];
            const QString lbl = p.displayName + (p.model.trimmed().isEmpty() ? QString() : QStringLiteral(" (%1)").arg(p.model.trimmed()));
            helperCombo->addItem(lbl, p.id);
            if (!prevHelperId.isEmpty() && p.id == prevHelperId) {
                matchRow = i + 1;
            }
        }
        helperCombo->setCurrentIndex(matchRow);
        helperCombo->blockSignals(false);
    };

    auto refreshProfileListItem = [this, profilesList, darkTheme](int idx) {
        if (idx < 0 || idx >= mData.profiles.size() || idx >= profilesList->count()) return;
        const auto &p = mData.profiles[idx];
        const bool isActive = (idx == mData.activeProfileIndex);
        const bool ready = isProfileReadyForChat(p);
        const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
        const bool isCli = AiLlmClient::isCliSubscriptionProvider(p.provider);

        AiIcon ic = AiIcon::Cloud;
        QColor icCol = darkTheme ? QColor(QStringLiteral("#94a3b8")) : QColor(QStringLiteral("#64748b"));
        if (p.isCorporate) {
            ic = AiIcon::Building;
            icCol = darkTheme ? QColor(QStringLiteral("#60a5fa")) : QColor(QStringLiteral("#2563eb"));
        } else if (isCli) {
            ic = AiIcon::Terminal;
            icCol = darkTheme ? QColor(QStringLiteral("#a78bfa")) : QColor(QStringLiteral("#7c3aed"));
        } else if (tier == AiProviderTrustTier::Local) {
            ic = AiIcon::Home;
            icCol = darkTheme ? QColor(QStringLiteral("#4ade80")) : QColor(QStringLiteral("#16a34a"));
        } else if (tier == AiProviderTrustTier::RussianCloud) {
            ic = AiIcon::Cloud;
            icCol = darkTheme ? QColor(QStringLiteral("#38bdf8")) : QColor(QStringLiteral("#0284c7"));
        }

        const QString titleLine = (isActive ? QStringLiteral("★ ") : QString()) + p.displayName;
        QStringList metaParts;
        if (p.isCorporate) metaParts << tr("Корп.");
        else if (isCli) metaParts << QStringLiteral("CLI");
        else if (tier == AiProviderTrustTier::Local) metaParts << tr("Лок.");
        else if (tier == AiProviderTrustTier::RussianCloud) metaParts << tr("РФ");
        if (!p.model.trimmed().isEmpty()) metaParts << p.model.trimmed();
        if (p.supportsVision) metaParts << QStringLiteral("Vision");
        const QString label = metaParts.isEmpty()
            ? titleLine
            : (titleLine + QLatin1Char('\n') + metaParts.join(QStringLiteral(" · ")));

        auto *item = profilesList->item(idx);
        item->setIcon(AiDialogTheme::icon(ic, icCol, 16));
        item->setText(label);
        QFont f = item->font();
        f.setBold(isActive);
        item->setFont(f);
        if (!ready) {
            item->setForeground(QColor(QStringLiteral("#94a3b8")));
        } else {
            item->setData(Qt::ForegroundRole, QVariant());
        }
        const QString corpTip = p.isCorporate
            ? tr("Корпоративный профиль (настроен администратором)\n")
            : QString();
        item->setToolTip(corpTip + tr("%1\nПровайдер: %2\nМодель: %3\nСтатус: %4%5")
                             .arg(p.displayName,
                                  AiLlmClient::providerTypeName(p.provider),
                                  p.model.isEmpty() ? tr("(не указана)") : p.model,
                                  ready ? tr("Настроен (отображается в чате)") : tr("Не задан API-ключ (скрыт в быстром списке чата)"),
                                  isActive ? tr("\nАктивный профиль по умолчанию") : QString()));
    };

    auto rebuildProfilesList = [this, profilesList, refreshProfileListItem, customProvidersLocked,
                                addProfileBtn, emptyStateLabel, corpBannerLbl, connGroup, paramsGroup, infoFrame,
                                testBtn, cliLoginBtn, refreshModelsBtn, dupProfileBtn, delProfileBtn, moveUpBtn, moveDownBtn, setActiveBtn,
                                rebuildHelperCombo](int selectIdx) {
        profilesList->blockSignals(true);
        profilesList->clear();
        for (int i = 0; i < mData.profiles.size(); ++i) {
            profilesList->addItem(QString());
            refreshProfileListItem(i);
        }
        const bool hasProfiles = !mData.profiles.isEmpty();
        const int clamped = hasProfiles ? qBound(0, selectIdx, mData.profiles.size() - 1) : -1;
        if (clamped >= 0 && clamped < profilesList->count()) {
            profilesList->setCurrentRow(clamped);
        }
        profilesList->blockSignals(false);
        const bool isCorp = hasProfiles && clamped >= 0 && mData.profiles[clamped].isCorporate;
        emptyStateLabel->setVisible(!hasProfiles);
        corpBannerLbl->setVisible(isCorp);
        if (isCorp) {
            const auto &p = mData.profiles[clamped];
            QStringList defs;
            if (p.defaultReasoningEffort >= 0) {
                defs << tr("рассуждения: %1").arg(AiLlmClient::reasoningEffortLabel(
                    AiLlmClient::reasoningEffortFromInt(p.defaultReasoningEffort)));
            }
            if (p.defaultEconomyMode >= 0) {
                defs << tr("экономия: %1").arg(p.defaultEconomyMode ? tr("Вкл") : tr("Выкл"));
            }
            if (p.defaultToolScope >= 0) {
                defs << tr("инструменты: %1").arg(p.defaultToolScope ? tr("Авто") : tr("Все"));
            }
            if (p.defaultMaxAgentSteps > 0) {
                defs << tr("лимит шагов: %1").arg(p.defaultMaxAgentSteps);
            }
            if (p.defaultPromptCaching >= 0) {
                defs << tr("кэш: %1").arg(p.defaultPromptCaching ? tr("Вкл") : tr("Выкл"));
            }
            QString banner = tr("<b>Корпоративный профиль (настроен администратором).</b> "
                                "Вы можете выбрать его активным для чата или переключиться на свой личный профиль.");
            if (!defs.isEmpty()) {
                banner += tr("<br><b>Параметры по умолчанию:</b> %1%2")
                              .arg(defs.join(QStringLiteral(" · ")).toHtmlEscaped(),
                                   p.enforceUsageDefaults ? tr(" <i>(зафиксировано администратором)</i>") : QString());
            }
            corpBannerLbl->setText(banner);
        }
        connGroup->setEnabled(hasProfiles);
        paramsGroup->setEnabled(hasProfiles);
        infoFrame->setEnabled(hasProfiles);
        testBtn->setEnabled(hasProfiles);
        if (!hasProfiles) {
            cliLoginBtn->setVisible(false);
            cliLoginBtn->setEnabled(false);
        }
        refreshModelsBtn->setEnabled(hasProfiles && !isCorp);
        addProfileBtn->setEnabled(!customProvidersLocked);
        dupProfileBtn->setEnabled(hasProfiles && !customProvidersLocked);
        delProfileBtn->setEnabled(hasProfiles && !isCorp);
        moveUpBtn->setEnabled(hasProfiles && !isCorp && clamped > 0 && !mData.profiles[clamped - 1].isCorporate);
        moveDownBtn->setEnabled(hasProfiles && !isCorp && clamped + 1 < mData.profiles.size());
        setActiveBtn->setEnabled(hasProfiles && clamped != mData.activeProfileIndex);
        setActiveBtn->setText((hasProfiles && clamped == mData.activeProfileIndex) ? tr("Активен") : tr("Выбрать"));
        if (mEvalBtn) {
            mEvalBtn->setEnabled(hasProfiles);
        }
        rebuildHelperCombo();
    };

    auto updateTierBanner = [this, darkTheme, urlEdit, providerTypeCombo, tierBanner]() {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        const auto prov = AiLlmClient::providerTypeFromInt(providerTypeCombo->currentData().toInt());
        const AiProviderTrustTier tier = AiPrivacyShield::classifyEndpointUrl(urlEdit->text().trimmed(), prov);
        const QString color = darkTheme
            ? ((tier == AiProviderTrustTier::Local) ? QStringLiteral("#4ade80")
               : (tier == AiProviderTrustTier::RussianCloud) ? QStringLiteral("#60a5fa")
               : QStringLiteral("#fbbf24"))
            : ((tier == AiProviderTrustTier::Local) ? QStringLiteral("#1f6b47")
               : (tier == AiProviderTrustTier::RussianCloud) ? QStringLiteral("#255387")
               : QStringLiteral("#475569"));
        tierBanner->setStyleSheet(QStringLiteral("color: %1;").arg(color));
        tierBanner->setText(tr("<b>Контур:</b> %1 %2").arg(
            AiPrivacyShield::tierBadge(tier),
            AiPrivacyShield::tierLongDescription(tier).toHtmlEscaped()));
    };

    auto setTempUiFromValue = [tempPresetCombo, tempSpin](double temp) {
        tempPresetCombo->blockSignals(true);
        tempSpin->blockSignals(true);
        if (temp < 0.0) {
            const int autoIdx = tempPresetCombo->findData(-2);
            if (autoIdx >= 0) tempPresetCombo->setCurrentIndex(autoIdx);
            tempSpin->setVisible(false);
        } else {
            const double clamped = qBound(0.0, temp, 1.5);
            tempSpin->setValue(clamped);
            tempSpin->setVisible(true);
            const int milli = qRound(clamped * 1000.0);
            int targetIdx = tempPresetCombo->findData(-1);
            for (int i = 0; i < tempPresetCombo->count(); ++i) {
                const int d = tempPresetCombo->itemData(i).toInt();
                if (d >= 0 && qAbs(d - milli) <= 4) {
                    targetIdx = i;
                    break;
                }
            }
            if (targetIdx >= 0) tempPresetCombo->setCurrentIndex(targetIdx);
        }
        tempSpin->blockSignals(false);
        tempPresetCombo->blockSignals(false);
    };

    auto getEffectiveTemp = [tempPresetCombo, tempSpin]() -> double {
        const int d = tempPresetCombo->currentData().toInt();
        if (d == -2) return -1.0;
        if (d >= 0) return static_cast<double>(d) / 1000.0;
        return tempSpin->value();
    };

    connect(tempPresetCombo, QOverload<int>::of(&QComboBox::activated), this, [tempPresetCombo, tempSpin](int idx) {
        if (idx < 0) return;
        const int d = tempPresetCombo->itemData(idx).toInt();
        if (d == -2) {
            tempSpin->setVisible(false);
        } else if (d >= 0) {
            tempSpin->setVisible(true);
            tempSpin->blockSignals(true);
            tempSpin->setValue(static_cast<double>(d) / 1000.0);
            tempSpin->blockSignals(false);
        } else {
            tempSpin->setVisible(true);
            tempSpin->setFocus();
            tempSpin->selectAll();
        }
    });
    connect(tempSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [tempPresetCombo, tempSpin](double val) {
        if (tempPresetCombo->currentData().toInt() == -2) return;
        const int milli = qRound(val * 1000.0);
        int targetIdx = tempPresetCombo->findData(-1);
        for (int i = 0; i < tempPresetCombo->count(); ++i) {
            const int d = tempPresetCombo->itemData(i).toInt();
            if (d >= 0 && qAbs(d - milli) <= 4) {
                targetIdx = i;
                break;
            }
        }
        tempPresetCombo->blockSignals(true);
        if (targetIdx >= 0) tempPresetCombo->setCurrentIndex(targetIdx);
        tempPresetCombo->blockSignals(false);
    });

    auto updateAutoCtxItemLabel = [ctxPresetCombo](const QString &modelId, AiProviderType prov, int explicitServerCtxTokens = 0) {
        const int autoTokens = (explicitServerCtxTokens > 0)
            ? explicitServerCtxTokens
            : AiLlmClient::guessModelContextWindow(modelId.trimmed(), prov);
        const int autoK = qMax(1, autoTokens / 1000);
        const int approxPages = qMax(1, qRound(autoK * 1.6));
        const int autoIdx = ctxPresetCombo->findData(0);
        if (autoIdx >= 0) {
            ctxPresetCombo->setItemText(
                autoIdx,
                QObject::tr("Авто (~%1K · ~%2 стр.)").arg(autoK).arg(approxPages));
        }
    };

    auto setCtxUiFromTokens = [ctxPresetCombo, ctxSpin](int contextTokens) {
        ctxPresetCombo->blockSignals(true);
        ctxSpin->blockSignals(true);
        if (contextTokens <= 0) {
            const int idx0 = ctxPresetCombo->findData(0);
            if (idx0 >= 0) ctxPresetCombo->setCurrentIndex(idx0);
            ctxSpin->setVisible(false);
        } else {
            const int kVal = qBound(8, contextTokens / 1000, 2000);
            ctxSpin->setValue(kVal);
            const int presetIdx = ctxPresetCombo->findData(kVal);
            if (presetIdx >= 0) {
                ctxPresetCombo->setCurrentIndex(presetIdx);
                ctxSpin->setVisible(false);
            } else {
                const int customIdx = ctxPresetCombo->findData(-1);
                if (customIdx >= 0) ctxPresetCombo->setCurrentIndex(customIdx);
                ctxSpin->setVisible(true);
            }
        }
        ctxSpin->blockSignals(false);
        ctxPresetCombo->blockSignals(false);
    };

    auto getEffectiveCtxTokens = [ctxPresetCombo, ctxSpin]() -> int {
        const int d = ctxPresetCombo->currentData().toInt();
        if (d == 0) return 0;
        if (d > 0) return d * 1000;
        return ctxSpin->value() * 1000;
    };

    connect(ctxPresetCombo, QOverload<int>::of(&QComboBox::activated), this, [ctxPresetCombo, ctxSpin](int idx) {
        if (idx < 0) return;
        const int d = ctxPresetCombo->itemData(idx).toInt();
        if (d < 0) {
            ctxSpin->setVisible(true);
            ctxSpin->setFocus();
            ctxSpin->selectAll();
        } else {
            if (d > 0) ctxSpin->setValue(d);
            ctxSpin->setVisible(false);
        }
    });

    auto setMaxOutUiFromTokens = [maxOutPresetCombo, maxOutSpin](int maxTokens) {
        maxOutPresetCombo->blockSignals(true);
        maxOutSpin->blockSignals(true);
        if (maxTokens <= 0) {
            const int idx0 = maxOutPresetCombo->findData(0);
            if (idx0 >= 0) maxOutPresetCombo->setCurrentIndex(idx0);
            maxOutSpin->setVisible(false);
        } else {
            const int clamped = qBound(512, maxTokens, 64000);
            maxOutSpin->setValue(clamped);
            const int presetIdx = maxOutPresetCombo->findData(clamped);
            if (presetIdx >= 0) {
                maxOutPresetCombo->setCurrentIndex(presetIdx);
                maxOutSpin->setVisible(false);
            } else {
                const int customIdx = maxOutPresetCombo->findData(-1);
                if (customIdx >= 0) maxOutPresetCombo->setCurrentIndex(customIdx);
                maxOutSpin->setVisible(true);
            }
        }
        maxOutSpin->blockSignals(false);
        maxOutPresetCombo->blockSignals(false);
    };

    auto getEffectiveMaxOutTokens = [maxOutPresetCombo, maxOutSpin]() -> int {
        const int d = maxOutPresetCombo->currentData().toInt();
        if (d == 0) return 0;
        if (d > 0) return d;
        return maxOutSpin->value();
    };

    connect(maxOutPresetCombo, QOverload<int>::of(&QComboBox::activated), this, [maxOutPresetCombo, maxOutSpin](int idx) {
        if (idx < 0) return;
        const int d = maxOutPresetCombo->itemData(idx).toInt();
        if (d < 0) {
            maxOutSpin->setVisible(true);
            maxOutSpin->setFocus();
            maxOutSpin->selectAll();
        } else {
            if (d > 0) maxOutSpin->setValue(d);
            maxOutSpin->setVisible(false);
        }
    });

    auto saveFieldsToEdited = [this, profileNameEdit, providerTypeCombo, urlEdit, keyEdit, modelCombo, extraEdit,
                               getEffectiveTemp, getEffectiveCtxTokens, getEffectiveMaxOutTokens, sslIgnoreCheck, visionCheck,
                               stripModelBadge, refreshProfileListItem]() {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        auto &p = mData.profiles[mEditedIdx];
        if (p.isCorporate) {
            // Only allow updating user's personal key override when admin did NOT supply a shared key
            if (!p.hasCorporateApiKey) {
                p.apiKey = keyEdit->text().trimmed();
                refreshProfileListItem(mEditedIdx);
            }
            return;
        }
        const QString nm = profileNameEdit->text().trimmed();
        if (!nm.isEmpty()) p.displayName = nm;
        p.provider = AiLlmClient::providerTypeFromInt(providerTypeCombo->currentData().toInt());
        p.baseUrl = urlEdit->text().trimmed();
        p.apiKey = keyEdit->text().trimmed();
        p.model = stripModelBadge(modelCombo->currentText());
        p.extraParam = extraEdit->text().trimmed();
        p.temperature = getEffectiveTemp();
        p.contextWindowTokens = getEffectiveCtxTokens();
        p.maxOutputTokens = getEffectiveMaxOutTokens();
        p.ignoreSslErrors = sslIgnoreCheck->isChecked();
        p.supportsVision = visionCheck->isChecked();
        refreshProfileListItem(mEditedIdx);
    };

    auto loadFieldsFromEdited = [this, form, profileNameEdit, providerTypeCombo, urlLabel, urlEdit, urlBrowseBtn,
                                 keyRowWidget, keyEdit, revealKeyBtn, modelCombo, refreshModelsBtn, extraEdit, extraLabel,
                                 tempPresetCombo, tempSpin, ctxPresetCombo, ctxSpin, maxOutPresetCombo, maxOutSpin,
                                 setTempUiFromValue, updateAutoCtxItemLabel, setCtxUiFromTokens, setMaxOutUiFromTokens,
                                 sslIgnoreCheck, visionCheck, tierBanner, hintLabel, updateTierBanner, setTestStatus,
                                 emptyStateLabel, corpBannerLbl, connGroup, paramsGroup, infoFrame, customProvidersLocked,
                                 testBtn, cliLoginBtn, dupProfileBtn, delProfileBtn, moveUpBtn, moveDownBtn, setActiveBtn](int idx) {
        setTestStatus(QString(), QString());
        if (idx < 0 || idx >= mData.profiles.size()) {
            mEditedIdx = -1;
            profileNameEdit->blockSignals(true);
            profileNameEdit->clear();
            profileNameEdit->blockSignals(false);
            urlEdit->blockSignals(true);
            urlEdit->clear();
            urlEdit->blockSignals(false);
            keyEdit->blockSignals(true);
            keyEdit->clear();
            keyEdit->blockSignals(false);
            extraEdit->clear();
            modelCombo->blockSignals(true);
            modelCombo->clear();
            modelCombo->blockSignals(false);
            setTempUiFromValue(-1.0);
            setCtxUiFromTokens(0);
            setMaxOutUiFromTokens(0);
            tierBanner->clear();
            hintLabel->clear();
            emptyStateLabel->setVisible(true);
            corpBannerLbl->setVisible(false);
            connGroup->setEnabled(false);
            paramsGroup->setEnabled(false);
            infoFrame->setEnabled(false);
            testBtn->setEnabled(false);
            cliLoginBtn->setVisible(false);
            cliLoginBtn->setEnabled(false);
            refreshModelsBtn->setEnabled(false);
            dupProfileBtn->setEnabled(false);
            delProfileBtn->setEnabled(false);
            moveUpBtn->setEnabled(false);
            moveDownBtn->setEnabled(false);
            setActiveBtn->setEnabled(false);
            setActiveBtn->setText(tr("Активен"));
            return;
        }
        emptyStateLabel->setVisible(false);
        connGroup->setEnabled(true);
        paramsGroup->setEnabled(true);
        infoFrame->setEnabled(true);
        testBtn->setEnabled(true);

        mEditedIdx = idx;
        const auto &p = mData.profiles[idx];
        const bool isCli = AiLlmClient::isCliSubscriptionProvider(p.provider);
        const bool isCorp = p.isCorporate;
        const bool corpHasKey = isCorp && p.hasCorporateApiKey;

        corpBannerLbl->setVisible(isCorp);
        if (isCorp) {
            QStringList defs;
            if (p.defaultReasoningEffort >= 0) {
                defs << tr("рассуждения: %1").arg(AiLlmClient::reasoningEffortLabel(
                    AiLlmClient::reasoningEffortFromInt(p.defaultReasoningEffort)));
            }
            if (p.defaultEconomyMode >= 0) {
                defs << tr("экономия: %1").arg(p.defaultEconomyMode ? tr("Вкл") : tr("Выкл"));
            }
            if (p.defaultToolScope >= 0) {
                defs << tr("инструменты: %1").arg(p.defaultToolScope ? tr("Авто") : tr("Все"));
            }
            if (p.defaultMaxAgentSteps > 0) {
                defs << tr("лимит шагов: %1").arg(p.defaultMaxAgentSteps);
            }
            if (p.defaultPromptCaching >= 0) {
                defs << tr("кэш: %1").arg(p.defaultPromptCaching ? tr("Вкл") : tr("Выкл"));
            }
            QString banner = tr("<b>Корпоративный профиль (настроен администратором).</b> "
                                "Вы можете выбрать его активным для чата или переключиться на свой личный профиль.");
            if (!defs.isEmpty()) {
                banner += tr("<br><b>Параметры по умолчанию:</b> %1%2")
                              .arg(defs.join(QStringLiteral(" · ")).toHtmlEscaped(),
                                   p.enforceUsageDefaults ? tr(" <i>(зафиксировано администратором)</i>") : QString());
            }
            corpBannerLbl->setText(banner);
        }
        refreshModelsBtn->setEnabled(!isCorp);
        dupProfileBtn->setEnabled(!customProvidersLocked);
        delProfileBtn->setEnabled(!isCorp);

        profileNameEdit->setEnabled(!isCorp);
        providerTypeCombo->setEnabled(!isCorp);
        urlEdit->setEnabled(!isCorp);
        urlBrowseBtn->setEnabled(!isCorp);
        modelCombo->setEnabled(!isCorp);
        extraEdit->setEnabled(!isCorp);
        tempPresetCombo->setEnabled(!isCorp);
        tempSpin->setEnabled(!isCorp);
        ctxPresetCombo->setEnabled(!isCorp);
        ctxSpin->setEnabled(!isCorp);
        maxOutPresetCombo->setEnabled(!isCorp);
        maxOutSpin->setEnabled(!isCorp);
        visionCheck->setEnabled(!isCorp);
        sslIgnoreCheck->setEnabled(!isCorp);

        profileNameEdit->blockSignals(true);
        profileNameEdit->setText(p.displayName);
        profileNameEdit->blockSignals(false);

        providerTypeCombo->blockSignals(true);
        const int ptIdx = providerTypeCombo->findData(static_cast<int>(p.provider));
        providerTypeCombo->setCurrentIndex(ptIdx >= 0 ? ptIdx : 0);
        providerTypeCombo->blockSignals(false);

        urlEdit->blockSignals(true);
        urlEdit->setText(p.baseUrl);
        urlEdit->blockSignals(false);
        urlLabel->setText(isCli ? tr("Путь к CLI:") : tr("Адрес (URL):"));
        urlBrowseBtn->setVisible(isCli);
        form->setRowVisible(keyRowWidget, !isCli);
        sslIgnoreCheck->setVisible(!isCli);
        cliLoginBtn->setVisible(isCli);
        cliLoginBtn->setEnabled(isCli);
        if (isCli) {
            cliLoginBtn->setToolTip(
                tr("Открыть системный терминал и выполнить авторизацию: %1")
                    .arg(AiCliSubscriptionBackend::loginCommandHint(p.provider)));
        } else {
            cliLoginBtn->setToolTip(QString());
        }
        refreshModelsBtn->setToolTip(isCli
            ? tr("Обновить список моделей из локальных конфигов/кэша CLI (%1)")
                  .arg(AiCliSubscriptionBackend::executableBaseName(p.provider))
            : tr("Загрузить актуальный каталог моделей с сервера провайдера (/models)"));

        keyEdit->blockSignals(true);
        if (corpHasKey) {
            // Never expose raw shared corporate API key to users!
            keyEdit->clear();
            keyEdit->setReadOnly(true);
            keyEdit->setEchoMode(QLineEdit::Password);
            keyEdit->setPlaceholderText(tr("•••••••• (ключ задан администратором)"));
            revealKeyBtn->setChecked(false);
            revealKeyBtn->setEnabled(false);
            revealKeyBtn->setVisible(false);
        } else {
            keyEdit->setReadOnly(false);
            keyEdit->setText(p.apiKey);
            revealKeyBtn->setEnabled(true);
            revealKeyBtn->setVisible(true);
            if (isCorp) {
                keyEdit->setPlaceholderText(tr("Введите ваш личный API-ключ (или оставьте пустым)"));
            }
        }
        keyEdit->blockSignals(false);

        extraEdit->setText(p.extraParam);
        setTempUiFromValue(p.temperature);
        updateAutoCtxItemLabel(p.model, p.provider, p.discoveredContextWindowTokens);
        setCtxUiFromTokens(p.contextWindowTokens);
        setMaxOutUiFromTokens(p.maxOutputTokens);
        sslIgnoreCheck->setChecked(p.ignoreSslErrors);
        visionCheck->setChecked(p.supportsVision);

        moveUpBtn->setEnabled(!isCorp && idx > 0 && !mData.profiles[idx - 1].isCorporate);
        moveDownBtn->setEnabled(!isCorp && idx + 1 < mData.profiles.size());
        setActiveBtn->setEnabled(idx != mData.activeProfileIndex);
        setActiveBtn->setText(idx == mData.activeProfileIndex ? tr("Активен") : tr("Выбрать"));

        const bool showExtraRow = isCli || (p.provider == AiProviderType::GigaChat || p.provider == AiProviderType::YandexGpt);
        form->setRowVisible(extraEdit, showExtraRow);

        QList<AiModelInfo> cliSuggestedInfos;
        QStringList suggestedModels;
        switch (p.provider) {
        case AiProviderType::ClaudeCli:
        case AiProviderType::CodexCli:
        case AiProviderType::AntigravityCli: {
            cliSuggestedInfos = AiLlmClient::defaultCliModels(p.provider);
            const QString exeName = AiCliSubscriptionBackend::executableBaseName(p.provider);
            urlEdit->setPlaceholderText(tr("Пусто = автопоиск в PATH (%1)").arg(exeName));
            extraLabel->setText(tr("Доп. флаги CLI:"));
            extraEdit->setPlaceholderText(tr("Опционально (например, --max-turns 1)"));
            const QString detected = AiLlmClient::resolveCliExecutable(p.provider, p.baseUrl);
            const QString statusLine = detected.isEmpty()
                ? tr("CLI «%1» пока не найден в PATH или по указанному пути.").arg(exeName)
                : tr("Найден CLI: %1").arg(detected);
            hintLabel->setText(statusLine + QLatin1Char('\n') + AiLlmClient::cliInstallHint(p.provider));
            break;
        }
        case AiProviderType::GigaChat:
            urlEdit->setPlaceholderText(QString());
            suggestedModels = {"GigaChat-2-Max", "GigaChat-2-Pro", "GigaChat-2", "GigaChat-3.5-Reasoning"};
            extraLabel->setText(tr("Scope (GigaChat):"));
            extraEdit->setPlaceholderText("GIGACHAT_API_PERS / GIGACHAT_API_B2B / GIGACHAT_API_CORP");
            keyEdit->setPlaceholderText(tr("Authorization Key (Base64) из кабинета Сбер Developers"));
            hintLabel->setText(tr("GigaChat (РФ): OAuth2-токен получается автоматически. Для экономии токенов включите «⚡ Экономия»."));
            break;
        case AiProviderType::YandexGpt:
            urlEdit->setPlaceholderText(QString());
            suggestedModels = {"yandexgpt/latest", "yandexgpt-lite/latest", "qwen3-235b-a22b-fp8"};
            extraLabel->setText(tr("Folder ID (Яндекс):"));
            extraEdit->setPlaceholderText("b1gxxxxxxxxxxxxxxx");
            keyEdit->setPlaceholderText(tr("API-ключ сервисного аккаунта Yandex Cloud"));
            hintLabel->setText(tr("YandexGPT / AI Studio (РФ): укажите Folder ID и API Key. Для окна 32K рекомендуется «⚡ Экономия»."));
            break;
        case AiProviderType::Ollama:
            urlEdit->setPlaceholderText(QString());
            suggestedModels = {"qwen3:14b", "qwen3:32b", "qwen2.5-coder:32b", "deepseek-r1:14b"};
            extraLabel->setText(tr("Доп. параметр:"));
            extraEdit->setPlaceholderText(tr("Не требуется"));
            keyEdit->setPlaceholderText(tr("Не требуется для локального Ollama"));
            hintLabel->setText(tr("Ollama (локально, NDA-safe): нажмите «Обновить» для загрузки установленных моделей."));
            break;
        case AiProviderType::OpenRouter:
            urlEdit->setPlaceholderText(QString());
            suggestedModels = {
                "anthropic/claude-sonnet-4.5",
                "anthropic/claude-opus-4.5",
                "openai/gpt-5",
                "google/gemini-2.5-pro",
                "deepseek/deepseek-v3.2",
                "qwen/qwen3-235b-a22b"
            };
            extraLabel->setText(tr("Доп. параметр:"));
            extraEdit->setPlaceholderText(tr("Не требуется"));
            keyEdit->setPlaceholderText("sk-or-v1-...");
            hintLabel->setText(tr("OpenRouter: нажмите «Список» для загрузки каталога. Нажмите кнопку копирования слева, чтобы создать ещё один профиль с тем же ключом."));
            break;
        case AiProviderType::DeepSeek:
            urlEdit->setPlaceholderText(QString());
            suggestedModels = {"deepseek-chat", "deepseek-reasoner"};
            extraLabel->setText(tr("Доп. параметр:"));
            extraEdit->setPlaceholderText(tr("Не требуется"));
            keyEdit->setPlaceholderText("sk-...");
            hintLabel->setText(tr("DeepSeek API (Китай, прямой): поддерживаются управление рассуждениями и автоматический prefix-кэш."));
            break;
        case AiProviderType::AnthropicClaude:
            urlEdit->setPlaceholderText(QString());
            suggestedModels = {"claude-sonnet-4-5", "claude-opus-4-5"};
            extraLabel->setText(tr("Доп. параметр:"));
            extraEdit->setPlaceholderText(tr("Не требуется"));
            keyEdit->setPlaceholderText("sk-ant-...");
            hintLabel->setText(tr("Нативный Anthropic Messages API."));
            break;
        case AiProviderType::OpenAI:
            urlEdit->setPlaceholderText(QString());
            suggestedModels = {"gpt-5", "gpt-5-mini", "o4-mini", "gpt-4.1"};
            extraLabel->setText(tr("Доп. параметр:"));
            extraEdit->setPlaceholderText(tr("Не требуется"));
            keyEdit->setPlaceholderText("sk-...");
            hintLabel->setText(tr("OpenAI Chat Completions API."));
            break;
        case AiProviderType::GoogleGemini:
            urlEdit->setPlaceholderText(QString());
            suggestedModels = {"gemini-2.5-pro", "gemini-2.5-flash"};
            extraLabel->setText(tr("Доп. параметр:"));
            extraEdit->setPlaceholderText(tr("Не требуется"));
            keyEdit->setPlaceholderText("AIza...");
            hintLabel->setText(tr("Google Gemini (OpenAI-совместимый endpoint)."));
            break;
        default:
            urlEdit->setPlaceholderText(QString());
            if (p.id.startsWith(QLatin1String("qwen_china")) || p.baseUrl.contains("dashscope", Qt::CaseInsensitive)) {
                suggestedModels = {"qwen-plus", "qwen3-max", "qwen3.5-plus", "qwen-vl-max", "qwen-turbo"};
                keyEdit->setPlaceholderText("sk-...");
                hintLabel->setText(tr("Alibaba Cloud DashScope (Китай, прямой): поддерживаются enable_thinking, thinking_budget и авто-кэш."));
            } else if (p.id.startsWith(QLatin1String("zhipu_glm")) || p.baseUrl.contains("bigmodel.cn", Qt::CaseInsensitive)) {
                suggestedModels = {"glm-4.7", "glm-5", "glm-4.5", "glm-4.5v"};
                keyEdit->setPlaceholderText("id.secret");
                hintLabel->setText(tr("Zhipu GLM (Китай, прямой · open.bigmodel.cn): поддерживаются thinking и reasoning_effort."));
            } else if (p.id.startsWith(QLatin1String("moonshot_kimi")) || p.baseUrl.contains("moonshot.", Qt::CaseInsensitive)) {
                suggestedModels = {"kimi-k2.5", "kimi-k2-thinking", "kimi-k2-0905-preview"};
                keyEdit->setPlaceholderText("sk-...");
                hintLabel->setText(tr("Moonshot Kimi (Китай, прямой · api.moonshot.cn): поддерживаются thinking, Vision и авто-кэш."));
            } else {
                suggestedModels = {p.model};
                keyEdit->setPlaceholderText(tr("Bearer API Key (если требуется)"));
                hintLabel->setText(tr("Любой OpenAI-совместимый сервер (корпоративный, китайский или локальный шлюз)."));
            }
            extraLabel->setText(tr("Доп. параметр:"));
            extraEdit->setPlaceholderText(tr("Опционально"));
            break;
        }

        modelCombo->blockSignals(true);
        modelCombo->clear();
        if (!cliSuggestedInfos.isEmpty()) {
            for (const auto &mi : cliSuggestedInfos) {
                if (mi.id.isEmpty()) continue;
                const QString lbl = (mi.id.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0)
                    ? QStringLiteral("📝 auto · по умолчанию CLI")
                    : QStringLiteral("%1%2 · %3K")
                          .arg(mi.supportsVision ? QStringLiteral("👁 ") : QStringLiteral("📝 "), mi.id)
                          .arg(qMax(1, mi.contextLength / 1000));
                modelCombo->addItem(lbl, mi.id);
                modelCombo->setItemData(modelCombo->count() - 1, mi.supportsVision, Qt::UserRole + 1);
                modelCombo->setItemData(modelCombo->count() - 1, mi.contextIsGuess ? 0 : mi.contextLength, Qt::UserRole + 2);
            }
        } else {
            for (const QString &m : suggestedModels) {
                if (!m.isEmpty()) {
                    const bool vis = AiLlmClient::guessModelSupportsVision(m, p.provider);
                    const int ctx = AiLlmClient::guessModelContextWindow(m, p.provider);
                    const QString lbl = QStringLiteral("%1%2 · %3K")
                                            .arg(vis ? QStringLiteral("👁 ") : QStringLiteral("📝 "), m)
                                            .arg(qMax(1, ctx / 1000));
                    modelCombo->addItem(lbl, m);
                    modelCombo->setItemData(modelCombo->count() - 1, vis, Qt::UserRole + 1);
                    modelCombo->setItemData(modelCombo->count() - 1, 0, Qt::UserRole + 2); // a guess by the name
                }
            }
        }
        modelCombo->setCurrentText(p.model);
        if (QLineEdit *le = modelCombo->lineEdit()) le->setCursorPosition(0);
        modelCombo->blockSignals(false);
        updateTierBanner();
    };

    rebuildProfilesList(mEditedIdx);
    loadFieldsFromEdited(mEditedIdx);

    // Populate "+ Добавить" grouped template menu from builtInPresets()
    {
        const QList<AiProviderProfile> allPresets = AiLlmClient::builtInPresets();
        QList<AiProviderProfile> cliPresets, localPresets, cloudPresets;
        for (const auto &tmpl : allPresets) {
            if (AiLlmClient::isCliSubscriptionProvider(tmpl.provider)) {
                cliPresets.append(tmpl);
            } else if (tmpl.provider == AiProviderType::Ollama || tmpl.provider == AiProviderType::LmStudioOrVllm) {
                localPresets.append(tmpl);
            } else {
                cloudPresets.append(tmpl);
            }
        }
        auto addGroup = [&](const QString &title, const QList<AiProviderProfile> &group) {
            if (group.isEmpty()) return;
            addProfileMenu->addSection(title);
            for (const auto &tmpl : group) {
                const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(tmpl);
                const QString badge = AiLlmClient::isCliSubscriptionProvider(tmpl.provider)
                    ? QStringLiteral("💻")
                    : AiPrivacyShield::tierBadge(tier);
                QAction *act = addProfileMenu->addAction(badge + QLatin1Char(' ') + tmpl.displayName);
                act->setData(tmpl.id);
                connect(act, &QAction::triggered, this, [this, tmpl, saveFieldsToEdited, rebuildProfilesList, loadFieldsFromEdited, profileNameEdit]() {
                    saveFieldsToEdited();
                    const bool wasEmpty = mData.profiles.isEmpty();
                    const AiProviderProfile np = createProfileFromTemplate(tmpl, mData.profiles);
                    mData.profiles.append(np);
                    const int newIdx = mData.profiles.size() - 1;
                    if (wasEmpty || mData.activeProfileIndex < 0) {
                        mData.activeProfileIndex = newIdx;
                    }
                    rebuildProfilesList(newIdx);
                    loadFieldsFromEdited(newIdx);
                    profileNameEdit->setFocus();
                    profileNameEdit->selectAll();
                });
            }
        };
        addGroup(tr("Подписки через CLI (без API-ключа)"), cliPresets);
        addGroup(tr("Локальные серверы (NDA-safe)"), localPresets);
        addGroup(tr("Облачные API (по ключу)"), cloudPresets);
    }

    connect(dupProfileBtn, &QPushButton::clicked, this, [this, saveFieldsToEdited, rebuildProfilesList, loadFieldsFromEdited, profileNameEdit]() {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        saveFieldsToEdited();
        const AiProviderProfile copy = duplicateProfile(mData.profiles[mEditedIdx], mData.profiles);
        const int insertPos = mEditedIdx + 1;
        mData.profiles.insert(insertPos, copy);
        if (mData.activeProfileIndex >= insertPos) mData.activeProfileIndex++;
        if (mData.helperProfileIndex >= insertPos) mData.helperProfileIndex++;
        rebuildProfilesList(insertPos);
        loadFieldsFromEdited(insertPos);
        profileNameEdit->setFocus();
        profileNameEdit->selectAll();
    });

    connect(delProfileBtn, &QPushButton::clicked, this, [this, saveFieldsToEdited, rebuildProfilesList, loadFieldsFromEdited]() {
        if (mData.profiles.isEmpty() || mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        saveFieldsToEdited();
        const int rem = mEditedIdx;
        mData.profiles.removeAt(rem);
        if (mData.profiles.isEmpty()) {
            mData.activeProfileIndex = -1;
            mData.helperProfileIndex = -1;
            mEditedIdx = -1;
            rebuildProfilesList(-1);
            loadFieldsFromEdited(-1);
            return;
        }
        if (mData.activeProfileIndex == rem) {
            mData.activeProfileIndex = qBound(0, rem, mData.profiles.size() - 1);
        } else if (mData.activeProfileIndex > rem) {
            mData.activeProfileIndex--;
        }
        if (mData.helperProfileIndex == rem) {
            mData.helperProfileIndex = -1;
        } else if (mData.helperProfileIndex > rem) {
            mData.helperProfileIndex--;
        }
        const int nextIdx = qBound(0, rem, mData.profiles.size() - 1);
        mEditedIdx = nextIdx;
        rebuildProfilesList(nextIdx);
        loadFieldsFromEdited(nextIdx);
    });

    connect(moveUpBtn, &QPushButton::clicked, this, [this, saveFieldsToEdited, rebuildProfilesList, loadFieldsFromEdited]() {
        if (mEditedIdx <= 0 || mEditedIdx >= mData.profiles.size()) return;
        saveFieldsToEdited();
        const int a = mEditedIdx;
        const int b = mEditedIdx - 1;
        mData.profiles.swapItemsAt(a, b);
        if (mData.activeProfileIndex == a) mData.activeProfileIndex = b;
        else if (mData.activeProfileIndex == b) mData.activeProfileIndex = a;
        if (mData.helperProfileIndex == a) mData.helperProfileIndex = b;
        else if (mData.helperProfileIndex == b) mData.helperProfileIndex = a;
        mEditedIdx = b;
        rebuildProfilesList(b);
        loadFieldsFromEdited(b);
    });

    connect(moveDownBtn, &QPushButton::clicked, this, [this, saveFieldsToEdited, rebuildProfilesList, loadFieldsFromEdited]() {
        if (mEditedIdx < 0 || mEditedIdx + 1 >= mData.profiles.size()) return;
        saveFieldsToEdited();
        const int a = mEditedIdx;
        const int b = mEditedIdx + 1;
        mData.profiles.swapItemsAt(a, b);
        if (mData.activeProfileIndex == a) mData.activeProfileIndex = b;
        else if (mData.activeProfileIndex == b) mData.activeProfileIndex = a;
        if (mData.helperProfileIndex == a) mData.helperProfileIndex = b;
        else if (mData.helperProfileIndex == b) mData.helperProfileIndex = a;
        mEditedIdx = b;
        rebuildProfilesList(b);
        loadFieldsFromEdited(b);
    });

    auto markEditedAsActive = [this, refreshProfileListItem, setActiveBtn]() {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        const int prev = mData.activeProfileIndex;
        mData.activeProfileIndex = mEditedIdx;
        if (prev >= 0 && prev < mData.profiles.size()) refreshProfileListItem(prev);
        refreshProfileListItem(mEditedIdx);
        setActiveBtn->setEnabled(false);
        setActiveBtn->setText(tr("Активен"));
    };
    connect(setActiveBtn, &QPushButton::clicked, this, markEditedAsActive);
    connect(profilesList, &QListWidget::itemDoubleClicked, this, [markEditedAsActive](QListWidgetItem *) {
        markEditedAsActive();
    });

    mOnDeleteProfile = [delProfileBtn, profilesList]() {
        if (delProfileBtn->isEnabled()) {
            delProfileBtn->click();
            profilesList->setFocus();
        }
    };
    mOnDuplicateProfile = [dupProfileBtn]() {
        if (dupProfileBtn->isEnabled()) {
            dupProfileBtn->click();
        }
    };
    mOnMoveProfileUp = [moveUpBtn, profilesList]() {
        if (moveUpBtn->isEnabled()) {
            moveUpBtn->click();
            profilesList->setFocus();
        }
    };
    mOnMoveProfileDown = [moveDownBtn, profilesList]() {
        if (moveDownBtn->isEnabled()) {
            moveDownBtn->click();
            profilesList->setFocus();
        }
    };
    mOnAddProfileMenu = [addProfileBtn]() {
        if (addProfileBtn && addProfileBtn->menu()) {
            addProfileBtn->menu()->popup(addProfileBtn->mapToGlobal(QPoint(0, addProfileBtn->height())));
        }
    };
    mOnRenameProfile = [this, profileNameEdit]() {
        if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size()) {
            profileNameEdit->setFocus();
            profileNameEdit->selectAll();
        }
    };
    mOnActivateProfile = [markEditedAsActive, profilesList]() {
        markEditedAsActive();
        profilesList->setFocus();
    };
    mOnProfileContextMenu = [this, profilesList, addProfileBtn, markEditedAsActive, dupProfileBtn, moveUpBtn, moveDownBtn, delProfileBtn, profileNameEdit](const QPoint &pos) {
        QMenu ctx(profilesList);
        QAction *aAdd = ctx.addAction(tr("+ Добавить профиль… (Insert)"));
        connect(aAdd, &QAction::triggered, this, [addProfileBtn]() {
            if (addProfileBtn && addProfileBtn->menu()) {
                addProfileBtn->menu()->popup(addProfileBtn->mapToGlobal(QPoint(0, addProfileBtn->height())));
            }
        });
        if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size()) {
            ctx.addSeparator();
            QAction *aAct = ctx.addAction(tr("★ Сделать активным (Пробел)"));
            aAct->setEnabled(mEditedIdx != mData.activeProfileIndex);
            connect(aAct, &QAction::triggered, this, markEditedAsActive);
            QAction *aRen = ctx.addAction(tr("✏ Переименовать (F2)"));
            connect(aRen, &QAction::triggered, this, [profileNameEdit]() {
                profileNameEdit->setFocus();
                profileNameEdit->selectAll();
            });
            QAction *aDup = ctx.addAction(tr("⧉ Дублировать (Ctrl+D)"));
            connect(aDup, &QAction::triggered, dupProfileBtn, &QPushButton::click);
            QAction *aUp = ctx.addAction(tr("↑ Переместить выше (Alt+↑)"));
            aUp->setEnabled(moveUpBtn->isEnabled());
            connect(aUp, &QAction::triggered, moveUpBtn, &QPushButton::click);
            QAction *aDown = ctx.addAction(tr("↓ Переместить ниже (Alt+↓)"));
            aDown->setEnabled(moveDownBtn->isEnabled());
            connect(aDown, &QAction::triggered, moveDownBtn, &QPushButton::click);
            ctx.addSeparator();
            QAction *aDel = ctx.addAction(tr("🗑 Удалить (Del)"));
            connect(aDel, &QAction::triggered, delProfileBtn, &QPushButton::click);
        }
        ctx.exec(profilesList->viewport()->mapToGlobal(pos));
    };
    connect(profilesList, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (mOnProfileContextMenu) mOnProfileContextMenu(pos);
    });
    connect(profilesList, &QListWidget::currentRowChanged, this, [saveFieldsToEdited, loadFieldsFromEdited](int newRow) {
        if (newRow < 0) return;
        saveFieldsToEdited();
        loadFieldsFromEdited(newRow);
    });

    connect(profileNameEdit, &QLineEdit::textChanged, this, [this, refreshProfileListItem, rebuildHelperCombo](const QString &txt) {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        if (!txt.trimmed().isEmpty()) {
            mData.profiles[mEditedIdx].displayName = txt.trimmed();
            refreshProfileListItem(mEditedIdx);
            rebuildHelperCombo();
        }
    });
    connect(providerTypeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, providerTypeCombo, urlEdit, saveFieldsToEdited, loadFieldsFromEdited, refreshProfileListItem](int) {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        const AiProviderType oldProv = mData.profiles[mEditedIdx].provider;
        const AiProviderType newProv = AiLlmClient::providerTypeFromInt(providerTypeCombo->currentData().toInt());
        if (oldProv == newProv) return;
        saveFieldsToEdited();
        mData.profiles[mEditedIdx].provider = newProv;
        // If URL was empty or matched old provider's built-in URL, auto-fill new provider's default URL
        const auto presets = AiLlmClient::builtInPresets();
        QString oldDefUrl, newDefUrl;
        for (const auto &pr : presets) {
            if (pr.provider == oldProv && oldDefUrl.isEmpty()) oldDefUrl = pr.baseUrl;
            if (pr.provider == newProv && newDefUrl.isEmpty()) newDefUrl = pr.baseUrl;
        }
        const QString curUrl = urlEdit->text().trimmed();
        if (AiLlmClient::isCliSubscriptionProvider(newProv)) {
            if (curUrl.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
                curUrl.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
                mData.profiles[mEditedIdx].baseUrl.clear();
            }
            const auto cliModels = AiLlmClient::defaultCliModels(newProv);
            if (!cliModels.isEmpty()) {
                mData.profiles[mEditedIdx].model = cliModels.first().id;
            }
        } else if (curUrl.isEmpty() || (!oldDefUrl.isEmpty() && curUrl.compare(oldDefUrl, Qt::CaseInsensitive) == 0)) {
            mData.profiles[mEditedIdx].baseUrl = newDefUrl;
        }
        loadFieldsFromEdited(mEditedIdx);
        refreshProfileListItem(mEditedIdx);
    });
    connect(urlEdit, &QLineEdit::textChanged, this, [this, updateTierBanner, refreshProfileListItem, hintLabel](const QString &txt) {
        if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size()) {
            mData.profiles[mEditedIdx].baseUrl = txt.trimmed();
            refreshProfileListItem(mEditedIdx);
            const auto &p = mData.profiles[mEditedIdx];
            if (AiLlmClient::isCliSubscriptionProvider(p.provider)) {
                const QString exeName = AiCliSubscriptionBackend::executableBaseName(p.provider);
                const QString detected = AiLlmClient::resolveCliExecutable(p.provider, p.baseUrl);
                const QString statusLine = detected.isEmpty()
                    ? tr("CLI «%1» пока не найден в PATH или по указанному пути.").arg(exeName)
                    : tr("Найден CLI: %1").arg(detected);
                hintLabel->setText(statusLine + QLatin1Char('\n') + AiLlmClient::cliInstallHint(p.provider));
            }
        }
        updateTierBanner();
    });
    connect(keyEdit, &QLineEdit::textChanged, this, [this, refreshProfileListItem](const QString &txt) {
        if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size()) {
            auto &p = mData.profiles[mEditedIdx];
            if (p.isCorporate && p.hasCorporateApiKey) return; // Never overwrite shared admin key
            p.apiKey = txt.trimmed();
            refreshProfileListItem(mEditedIdx);
        }
    });
    connect(visionCheck, &QCheckBox::toggled, this, [this, refreshProfileListItem](bool checked) {
        if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size()) {
            mData.profiles[mEditedIdx].supportsVision = checked;
            refreshProfileListItem(mEditedIdx);
        }
    });
    connect(modelCombo, QOverload<int>::of(&QComboBox::activated), this, [this, modelCombo, visionCheck, updateAutoCtxItemLabel, refreshProfileListItem](int idx) {
        if (idx < 0) return;
        const QString rawId = modelCombo->itemData(idx, Qt::UserRole).toString();
        const QVariant visVar = modelCombo->itemData(idx, Qt::UserRole + 1);
        const int ctxLen = modelCombo->itemData(idx, Qt::UserRole + 2).toInt();
        if (!rawId.isEmpty()) {
            modelCombo->blockSignals(true);
            modelCombo->setEditText(rawId);
            if (QLineEdit *le = modelCombo->lineEdit()) le->setCursorPosition(0);
            modelCombo->blockSignals(false);
            if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size()) {
                mData.profiles[mEditedIdx].model = rawId;
                mData.profiles[mEditedIdx].discoveredContextWindowTokens = ctxLen;
                updateAutoCtxItemLabel(rawId, mData.profiles[mEditedIdx].provider, ctxLen);
                refreshProfileListItem(mEditedIdx);
            }
        }
        if (visVar.isValid()) {
            visionCheck->setChecked(visVar.toBool());
        }
    });
    connect(modelCombo, &QComboBox::editTextChanged, this, [this, modelCombo, visionCheck, updateAutoCtxItemLabel, stripModelBadge, refreshProfileListItem](const QString &txt) {
        const QString clean = stripModelBadge(txt);
        if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size() && !clean.isEmpty()) {
            mData.profiles[mEditedIdx].model = clean;
            refreshProfileListItem(mEditedIdx);
            for (int i = 0; i < modelCombo->count(); ++i) {
                if (modelCombo->itemData(i, Qt::UserRole).toString() == clean) {
                    const int itemCtxLen = modelCombo->itemData(i, Qt::UserRole + 2).toInt();
                    visionCheck->setChecked(modelCombo->itemData(i, Qt::UserRole + 1).toBool());
                    mData.profiles[mEditedIdx].discoveredContextWindowTokens = itemCtxLen;
                    updateAutoCtxItemLabel(clean, mData.profiles[mEditedIdx].provider, itemCtxLen);
                    return;
                }
            }
            mData.profiles[mEditedIdx].discoveredContextWindowTokens = 0;
            visionCheck->setChecked(AiLlmClient::guessModelSupportsVision(clean, mData.profiles[mEditedIdx].provider));
            updateAutoCtxItemLabel(clean, mData.profiles[mEditedIdx].provider);
        }
    });

    auto *testClient = new AiLlmClient(this);
    connect(testBtn, &QPushButton::clicked, this, [this, saveFieldsToEdited, testBtn, setTestStatus, testClient]() {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        saveFieldsToEdited();
        testBtn->setEnabled(false);
        const auto &p = mData.profiles[mEditedIdx];
        if (AiLlmClient::isCliSubscriptionProvider(p.provider)) {
            setTestStatus(
                tr("Запуск тестового запроса CLI «%1» (ожидание до 35 с). "
                   "Если профиль ещё не авторизован, нажмите «Открыть терминал для входа»…")
                    .arg(AiCliSubscriptionBackend::executableBaseName(p.provider)),
                QStringLiteral("#1565c0"));
        } else {
            setTestStatus(tr("Отправка тестового запроса..."), QStringLiteral("#1565c0"));
        }
        testClient->testConnection(p);
    });
    connect(cliLoginBtn, &QPushButton::clicked, this, [this, saveFieldsToEdited, setTestStatus]() {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        saveFieldsToEdited();
        const auto &p = mData.profiles[mEditedIdx];
        QString launchedCmd;
        QString err;
        if (AiCliSubscriptionBackend::launchTerminalLogin(p.provider, p.baseUrl, &launchedCmd, &err)) {
            setTestStatus(
                tr("Открыт терминал для входа (%1). Завершите авторизацию в терминале/браузере, "
                   "затем нажмите «Проверить подключение».")
                    .arg(launchedCmd.isEmpty() ? AiCliSubscriptionBackend::loginCommandHint(p.provider) : launchedCmd),
                QStringLiteral("#1565c0"));
        } else {
            setTestStatus(err, QStringLiteral("#c62828"));
        }
    });
    // After a successful test the server is asked about the loaded model, so that its real window is used.
    auto testedProfile = std::make_shared<AiProviderProfile>();
    auto testMessage = std::make_shared<QString>();
    connect(testClient, &AiLlmClient::testFinished, this, [this, testBtn, setTestStatus, testClient, testedProfile, testMessage](bool ok, const QString &msg) {
        setTestStatus(ok ? msg : msg + QLatin1Char('\n') + AiLlmClient::adviceForError(msg),
                      ok ? QStringLiteral("#2e7d32") : QStringLiteral("#c62828"));
        if (!ok || mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) {
            testBtn->setEnabled(true);
            return;
        }
        *testedProfile = mData.profiles[mEditedIdx];
        *testMessage = msg;
        QTimer::singleShot(0, testClient, [testClient, testedProfile]() { testClient->detectCapabilities(*testedProfile); });
    });
    connect(testClient, &AiLlmClient::capabilitiesDetected, this,
            [this, testBtn, visionCheck, updateAutoCtxItemLabel, setTestStatus, testedProfile, testMessage](const AiModelInfo &info) {
        testBtn->setEnabled(true);
        // The user may have opened another profile meanwhile.
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size() || mData.profiles[mEditedIdx].id != testedProfile->id) return;
        AiProviderProfile &p = mData.profiles[mEditedIdx];
        if (!p.isCorporate) {
            if (info.contextLength > 0) {
                p.discoveredContextWindowTokens = info.contextLength;
                updateAutoCtxItemLabel(p.model, p.provider, info.contextLength);
            }
            p.supportsVision = info.supportsVision;
            visionCheck->setChecked(info.supportsVision);
        }
        setTestStatus(*testMessage + QLatin1Char('\n') + AiLlmClient::capabilitySummary(p), QStringLiteral("#2e7d32"));
    });

    connect(refreshModelsBtn, &QPushButton::clicked, this, [this, saveFieldsToEdited, refreshModelsBtn, setTestStatus, testClient]() {
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) return;
        saveFieldsToEdited();
        refreshModelsBtn->setEnabled(false);
        const auto &p = mData.profiles[mEditedIdx];
        setTestStatus(AiLlmClient::isCliSubscriptionProvider(p.provider)
                          ? tr("Поиск моделей в локальных конфигах и кэше CLI...")
                          : tr("Загрузка актуального списка моделей..."),
                      QStringLiteral("#1565c0"));
        testClient->fetchModels(p);
    });
    connect(testClient, &AiLlmClient::modelsFetched, this,
            [this, refreshModelsBtn, modelCombo, visionCheck, updateAutoCtxItemLabel, setTestStatus, stripModelBadge](bool ok, const QList<AiModelInfo> &models, const QString &err) {
        refreshModelsBtn->setEnabled(true);
        if (!ok) {
            setTestStatus(tr("Не удалось загрузить модели: %1").arg(err), QStringLiteral("#c62828"));
            return;
        }
        const QString prev = stripModelBadge(modelCombo->currentText());
        int visionCount = 0;
        modelCombo->blockSignals(true);
        modelCombo->clear();
        for (const auto &mi : models) {
            if (mi.supportsVision) visionCount++;
            const QString ctxBadge = mi.contextLength >= 4096
                ? QStringLiteral(" · %1K").arg(mi.contextLength / 1000)
                : QString();
            const QString lbl = (mi.id.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0)
                ? QStringLiteral("📝 auto · по умолчанию CLI")
                : (mi.supportsVision ? QStringLiteral("👁 ") : QStringLiteral("📝 ")) + mi.id + ctxBadge;
            modelCombo->addItem(lbl, mi.id);
            modelCombo->setItemData(modelCombo->count() - 1, mi.supportsVision, Qt::UserRole + 1);
            modelCombo->setItemData(modelCombo->count() - 1, mi.contextIsGuess ? 0 : mi.contextLength, Qt::UserRole + 2);
            if (mi.id == prev) {
                visionCheck->setChecked(mi.supportsVision);
                if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size()) {
                    mData.profiles[mEditedIdx].discoveredContextWindowTokens = mi.contextIsGuess ? 0 : mi.contextLength;
                    updateAutoCtxItemLabel(mi.id, mData.profiles[mEditedIdx].provider, mi.contextLength);
                }
            }
        }
        if (!prev.isEmpty()) modelCombo->setEditText(prev);
        if (QLineEdit *le = modelCombo->lineEdit()) le->setCursorPosition(0);
        modelCombo->blockSignals(false);
        if (mEditedIdx >= 0 && mEditedIdx < mData.profiles.size() &&
            AiLlmClient::isCliSubscriptionProvider(mEditedIdx >= 0 ? mData.profiles[mEditedIdx].provider : AiProviderType::Ollama)) {
            const auto disc = AiCliSubscriptionBackend::discoverModels(mData.profiles[mEditedIdx].provider);
            if (disc.discoveredCount > 0 && !disc.sourcePaths.isEmpty()) {
                QStringList srcNames;
                for (const QString &sp : disc.sourcePaths) {
                    srcNames << (sp.startsWith(QLatin1String("env:")) ? sp : QFileInfo(sp).fileName());
                }
                srcNames.removeDuplicates();
                setTestStatus(
                    tr("Список моделей обновлён: %1 (из локального кэша/конфигов CLI: %2 · %3)")
                        .arg(models.size())
                        .arg(disc.discoveredCount)
                        .arg(srcNames.join(QStringLiteral(", "))),
                    QStringLiteral("#2e7d32"));
            } else {
                setTestStatus(
                    tr("Загружено моделей: %1 (базовый список CLI; локальный кэш/конфиг пока пуст).")
                        .arg(models.size()),
                    QStringLiteral("#2e7d32"));
            }
        } else {
            setTestStatus(tr("Загружено моделей: %1 (с поддержкой сканов 👁 Vision: %2)").arg(models.size()).arg(visionCount), QStringLiteral("#2e7d32"));
        }
    });

    auto collectAllUiToData = [this, saveFieldsToEdited, fontSpin, maxStepsSpin, autoKbCheck, streamCheck, cacheCheck,
                               reasoningCombo, economyCheck, feedbackBarCheck, helperCombo, scopeCombo,
                               policyCombo, orDenyCheck, orZdrCheck, dlpScopeCombo, visionBlockCombo,
                               dlpOrgsCheck, dlpPeopleCheck, dlpProjectsCheck, dlpPathsCheck, dlpReqCheck, dlpWebCheck, dlpMcpCheck,
                               confIdsEdit, confAllowRuCheck, termsEdit, auditCheck, retentionDaysSpin,
                               proxyModeCombo, proxyHostEdit, proxyUserEdit, proxyPassEdit, proxyBypassEdit,
                               webGroup, webProviderCombo, webKeyEdit, webFolderIdEdit, webUrlEdit, webDomainsEdit, webSslCheck, promptEdit]() {
        saveFieldsToEdited();
        if (mEditedIdx < 0 || mEditedIdx >= mData.profiles.size()) {
            mData.activeProfileIndex = -1;
        } else {
            mData.activeProfileIndex = qBound(0, mData.activeProfileIndex, mData.profiles.size() - 1);
        }
        const QString helperId = helperCombo->currentData().toString();
        mData.helperProfileIndex = -1;
        if (!helperId.isEmpty()) {
            for (int i = 0; i < mData.profiles.size(); ++i) {
                if (mData.profiles[i].id == helperId) { mData.helperProfileIndex = i; break; }
            }
        }
        mData.chatFontPointSize = fontSpin->value();
        mData.maxAgentSteps = maxStepsSpin->value();
        mData.autoUpdateProjectKnowledge = autoKbCheck->isChecked();
        mData.enableStreaming = streamCheck->isChecked();
        mData.enablePromptCaching = cacheCheck->isChecked();
        mData.reasoningEffort = AiLlmClient::reasoningEffortFromInt(reasoningCombo->currentData().toInt());
        mData.toolScope = AiAgentService::toolScopeFromInt(scopeCombo->currentData().toInt());
        mData.economyMode = economyCheck->isChecked();
        mData.showQualityFeedbackBar = feedbackBarCheck->isChecked();

        mData.privacy.allowedPolicy = static_cast<AiAllowedCloudPolicy>(policyCombo->currentData().toInt());
        mData.privacy.openRouterDenyDataCollection = orDenyCheck->isChecked();
        mData.privacy.openRouterStrictZdr = orZdrCheck->isChecked();
        mData.privacy.dlpMaskingScope = static_cast<AiPrivacyScope>(dlpScopeCombo->currentData().toInt());
        mData.privacy.blockVisionScope = static_cast<AiPrivacyScope>(visionBlockCombo->currentData().toInt());
        mData.privacy.dlpMaskOrganizations = dlpOrgsCheck->isChecked();
        mData.privacy.dlpMaskPeople = dlpPeopleCheck->isChecked();
        mData.privacy.dlpMaskProjectsAndContracts = dlpProjectsCheck->isChecked();
        mData.privacy.dlpMaskAddressesAndPaths = dlpPathsCheck->isChecked();
        mData.privacy.dlpMaskRequisitesAndContacts = dlpReqCheck->isChecked();
        mData.privacy.dlpProtectWebTools = dlpWebCheck->isChecked();
        mData.privacy.dlpMaskMcpBridge = dlpMcpCheck->isChecked();
        mData.privacy.confidentialProjectIds = AiPrivacyShield::parseProjectIdList(confIdsEdit->text());
        mData.privacy.confidentialAllowRussian = confAllowRuCheck->isChecked();
        mData.privacy.customProtectedTerms = AiPrivacyShield::parseProtectedTerms(termsEdit->toPlainText());
        mData.privacy.auditLogEnabled = auditCheck->isChecked();
        AiSessionStore::setDefaultRetentionDays(retentionDaysSpin->value());

        mData.proxy.mode = proxyModeCombo->currentData().toInt();
        mData.proxy.hostPort = proxyHostEdit->text().trimmed();
        mData.proxy.username = proxyUserEdit->text().trimmed();
        mData.proxy.password = proxyPassEdit->text();
        mData.proxy.bypassList = proxyBypassEdit->text().trimmed();
        mData.webSearch.enabled = webGroup->isChecked();
        mData.webSearch.provider = webProviderCombo->currentData().toString();
        mData.webSearch.apiKey = webKeyEdit->text().trimmed();
        mData.webSearch.folderId = webFolderIdEdit->text().trimmed();
        mData.webSearch.customEndpoint = webUrlEdit->text().trimmed();
        mData.webSearch.allowedDomains = webDomainsEdit->text().trimmed();
        mData.webSearch.ignoreSslErrors = webSslCheck->isChecked();
        mData.systemPrompt = promptEdit->toPlainText().trimmed();
    };

    connect(testWebSearchBtn, &QPushButton::clicked, this,
            [this, collectAllUiToData, webGroup, webProviderCombo, webKeyEdit, webFolderIdEdit, webUrlEdit,
             webDomainsEdit, webSslCheck, testWebSearchBtn, webTestResultLabel, errColor, okColor, neutralResultColor]() {
        if (!webGroup->isChecked()) {
            webTestResultLabel->setStyleSheet(QStringLiteral("font-size: 11px; color: %1;").arg(errColor));
            webTestResultLabel->setText(tr("Сначала включите галочку «Веб-поиск и Интернет»."));
            return;
        }
        collectAllUiToData();
        AiWebSearchConfig tmpCfg = mData.webSearch;
        tmpCfg.enabled = true;
        tmpCfg.provider = webProviderCombo->currentData().toString();
        tmpCfg.apiKey = webKeyEdit->text().trimmed();
        tmpCfg.folderId = webFolderIdEdit->text().trimmed();
        tmpCfg.customEndpoint = webUrlEdit->text().trimmed();
        tmpCfg.allowedDomains = webDomainsEdit->text().trimmed();
        tmpCfg.ignoreSslErrors = webSslCheck->isChecked();

        bool hasProf = !mData.profiles.isEmpty();
        AiProviderProfile profCopy;
        if (hasProf) {
            const int idx = qBound(0, mEditedIdx, mData.profiles.size() - 1);
            profCopy = mData.profiles.at(idx);
        }

        testWebSearchBtn->setEnabled(false);
        webTestResultLabel->setStyleSheet(QStringLiteral("font-size: 11px; color: %1;").arg(neutralResultColor));
        webTestResultLabel->setText(tr("Проверка поиска..."));

        QPointer<AiSettingsDialog> self(this);
        QPointer<QPushButton> btnPtr(testWebSearchBtn);
        QPointer<QLabel> lblPtr(webTestResultLabel);
        QThread *worker = QThread::create([self, btnPtr, lblPtr, tmpCfg, hasProf, profCopy, errColor, okColor]() {
            const QJsonObject res = AiWebTools::testWebSearch(
                tmpCfg, QStringLiteral("ГОСТ Р 21.101-2020"), hasProf ? &profCopy : nullptr);
            if (!self) return;
            QMetaObject::invokeMethod(self, [self, btnPtr, lblPtr, res, errColor, okColor]() {
                if (!self) return;
                if (btnPtr) btnPtr->setEnabled(true);
                if (!lblPtr) return;
                if (!res.value(QStringLiteral("ok")).toBool(false)) {
                    lblPtr->setStyleSheet(QStringLiteral("font-size: 11px; color: %1;").arg(errColor));
                    lblPtr->setText(tr("Ошибка: %1").arg(res.value(QStringLiteral("error")).toString()));
                    return;
                }
                const QJsonObject r = res.value(QStringLiteral("result")).toObject();
                const QString used = r.value(QStringLiteral("provider")).toString();
                const QJsonArray arr = r.value(QStringLiteral("results")).toArray();
                QStringList top;
                for (int i = 0; i < qMin(3, arr.size()); ++i) {
                    const QJsonObject item = arr.at(i).toObject();
                    const QString t = item.value(QStringLiteral("title")).toString().left(45);
                    const QString d = item.value(QStringLiteral("domain")).toString();
                    top.append(QStringLiteral("%1) %2 (%3)").arg(i + 1).arg(t, d));
                }
                lblPtr->setStyleSheet(QStringLiteral("font-size: 11px; color: %1;").arg(okColor));
                if (top.isEmpty()) {
                    lblPtr->setText(tr("OK · %1 · найдено 0 источников (ответ получен).").arg(used));
                } else {
                    lblPtr->setText(tr("OK · %1 · найдено %2: %3").arg(used).arg(arr.size()).arg(top.join(QStringLiteral("; "))));
                }
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
    });

    // =========================================================================
    // Bottom footer bar: Config template + Diagnostics + Save/Cancel
    // =========================================================================
    auto *footerBar = new QFrame(this);
    footerBar->setObjectName(QStringLiteral("aiDialogFooterBar"));
    footerBar->setStyleSheet(AiDialogTheme::footerBarStyle(darkTheme));
    auto *bottomRow = new QHBoxLayout(footerBar);
    bottomRow->setContentsMargins(12, 8, 12, 8);
    bottomRow->setSpacing(8);

    auto *cfgMenuBtn = new QPushButton(tr("Шаблон"), footerBar);
    cfgMenuBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Sliders, darkTheme, false, 14));
    cfgMenuBtn->setObjectName(QStringLiteral("aiSettingsConfigMenuBtn"));
    configureCompactButton(cfgMenuBtn);
    cfgMenuBtn->setToolTip(tr("Экспорт или импорт шаблона настроек (JSON)"));
    auto *cfgMenu = new QMenu(cfgMenuBtn);
    QAction *exportCfgAct = cfgMenu->addAction(tr("Экспорт шаблона…"));
    QAction *importCfgAct = cfgMenu->addAction(tr("Импорт…"));
    cfgMenuBtn->setMenu(cfgMenu);

    connect(exportCfgAct, &QAction::triggered, this, [this, collectAllUiToData]() {
        collectAllUiToData();
        const QString file = QFileDialog::getSaveFileName(
            this,
            tr("Экспорт корпоративного шаблона настроек ИИ (без API-ключей)"),
            AiHostRegistry::host()->appIdentity().configExportDefaultFile,
            tr("JSON конфигурация (*.json)"));
        if (file.isEmpty()) return;
        QFile f(file);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QMessageBox::warning(this, tr("Экспорт настроек"), tr("Не удалось записать файл: %1").arg(file));
            return;
        }
        const QJsonObject obj = exportConfigToJson(mData, /*includeSecrets=*/false);
        f.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
        f.close();
        QMessageBox::information(this, tr("Экспорт настроек"),
                                 tr("Корпоративный шаблон сохранён (личные API-ключи и пароль прокси исключены):\n%1").arg(file));
    });

    connect(importCfgAct, &QAction::triggered, this,
            [this, collectAllUiToData, rebuildProfilesList, loadFieldsFromEdited,
             fontSpin, maxStepsSpin, autoKbCheck, streamCheck, cacheCheck,
             reasoningCombo, economyCheck, feedbackBarCheck, helperCombo, scopeCombo,
             policyCombo, orDenyCheck, orZdrCheck, dlpScopeCombo, visionBlockCombo, updateDlpVisionWarn,
             dlpOrgsCheck, dlpPeopleCheck, dlpProjectsCheck, dlpPathsCheck, dlpReqCheck, dlpWebCheck, dlpMcpCheck,
             confIdsEdit, confAllowRuCheck, termsEdit, auditCheck,
             proxyModeCombo, proxyHostEdit, proxyUserEdit, proxyPassEdit, proxyBypassEdit, updateProxyUi,
             webGroup, webProviderCombo, webKeyEdit, webFolderIdEdit, webUrlEdit, webDomainsEdit, webSslCheck, updateWebProviderFields]() {
        const QString file = QFileDialog::getOpenFileName(
            this,
            tr("Импорт настроек ИИ-Инженера"),
            QString(),
            tr("JSON конфигурация (*.json)"));
        if (file.isEmpty()) return;
        QFile f(file);
        if (!f.open(QIODevice::ReadOnly)) {
            QMessageBox::warning(this, tr("Импорт настроек"), tr("Не удалось открыть файл: %1").arg(file));
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        f.close();
        if (!doc.isObject()) {
            QMessageBox::warning(this, tr("Импорт настроек"), tr("Файл не содержит корректного JSON-объекта."));
            return;
        }
        collectAllUiToData();
        mData = importConfigFromJson(doc.object(), mData);

        // Reflect imported values into all tabs immediately
        mEditedIdx = qBound(0, mData.activeProfileIndex, qMax(0, mData.profiles.size() - 1));
        rebuildProfilesList(mEditedIdx);
        loadFieldsFromEdited(mEditedIdx);

        fontSpin->setValue(mData.chatFontPointSize);
        maxStepsSpin->setValue(mData.maxAgentSteps);
        autoKbCheck->setChecked(mData.autoUpdateProjectKnowledge);
        streamCheck->setChecked(mData.enableStreaming);
        cacheCheck->setChecked(mData.enablePromptCaching);
        reasoningCombo->setCurrentIndex(qBound(0, static_cast<int>(mData.reasoningEffort), reasoningCombo->count() - 1));
        economyCheck->setChecked(mData.economyMode);
        feedbackBarCheck->setChecked(mData.showQualityFeedbackBar);
        {
            const QString hId = (mData.helperProfileIndex >= 0 && mData.helperProfileIndex < mData.profiles.size())
                ? mData.profiles[mData.helperProfileIndex].id : QString();
            int hIdx = helperCombo->findData(hId);
            helperCombo->setCurrentIndex(hIdx >= 0 ? hIdx : 0);
            int sIdx = scopeCombo->findData(static_cast<int>(mData.toolScope));
            scopeCombo->setCurrentIndex(sIdx >= 0 ? sIdx : 0);
        }
        policyCombo->setCurrentIndex(qBound(0, static_cast<int>(mData.privacy.allowedPolicy), 2));
        orDenyCheck->setChecked(mData.privacy.openRouterDenyDataCollection);
        orZdrCheck->setChecked(mData.privacy.openRouterStrictZdr);
        dlpScopeCombo->setCurrentIndex(qBound(0, static_cast<int>(mData.privacy.dlpMaskingScope), 2));
        visionBlockCombo->setCurrentIndex(qBound(0, static_cast<int>(mData.privacy.blockVisionScope), 2));
        updateDlpVisionWarn();
        dlpOrgsCheck->setChecked(mData.privacy.dlpMaskOrganizations);
        dlpPeopleCheck->setChecked(mData.privacy.dlpMaskPeople);
        dlpProjectsCheck->setChecked(mData.privacy.dlpMaskProjectsAndContracts);
        dlpPathsCheck->setChecked(mData.privacy.dlpMaskAddressesAndPaths);
        dlpReqCheck->setChecked(mData.privacy.dlpMaskRequisitesAndContacts);
        dlpWebCheck->setChecked(mData.privacy.dlpProtectWebTools);
        dlpMcpCheck->setChecked(mData.privacy.dlpMaskMcpBridge);
        confIdsEdit->setText(AiPrivacyShield::formatProjectIdList(mData.privacy.confidentialProjectIds));
        confAllowRuCheck->setChecked(mData.privacy.confidentialAllowRussian);
        termsEdit->setPlainText(mData.privacy.customProtectedTerms.join(QLatin1Char('\n')));
        auditCheck->setChecked(mData.privacy.auditLogEnabled);

        proxyModeCombo->setCurrentIndex(qBound(0, mData.proxy.mode, 2));
        proxyHostEdit->setText(mData.proxy.hostPort);
        proxyUserEdit->setText(mData.proxy.username);
        proxyPassEdit->setText(mData.proxy.password);
        proxyBypassEdit->setText(mData.proxy.bypassList);
        updateProxyUi();

        webGroup->setChecked(mData.webSearch.enabled);
        {
            int wIdx = webProviderCombo->findData(mData.webSearch.provider.toLower());
            webProviderCombo->setCurrentIndex(wIdx >= 0 ? wIdx : 0);
        }
        webKeyEdit->setText(mData.webSearch.apiKey);
        webFolderIdEdit->setText(mData.webSearch.folderId);
        webUrlEdit->setText(mData.webSearch.customEndpoint);
        webDomainsEdit->setText(mData.webSearch.allowedDomains);
        webSslCheck->setChecked(mData.webSearch.ignoreSslErrors);
        updateWebProviderFields();

        QMessageBox::information(this, tr("Импорт настроек"),
                                 tr("Настройки загружены в форму. Проверьте вкладки и нажмите «Сохранить»."));
    });

    auto *evalBtn = new QPushButton(tr("Диагностика"), footerBar);
    mEvalBtn = evalBtn;
    evalBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Beaker, darkTheme, false, 14));
    evalBtn->setObjectName(QStringLiteral("aiSettingsEvalBtn"));
    configureCompactButton(evalBtn);
    evalBtn->setEnabled(!mData.profiles.isEmpty());
    evalBtn->setToolTip(tr("Диагностика модели (Eval): запустить встроенные инженерные автотесты прямо на выделенном профиле модели."));
    connect(evalBtn, &QPushButton::clicked, this, [this, collectAllUiToData]() {
        collectAllUiToData();
        AiLlmClient::setProxyConfig(mData.proxy);
        AiWebTools::setConfig(mData.webSearch);
        AiEvalRunConfig cfg;
        int startIdx = 0;
        if (!mData.profiles.isEmpty()) {
            startIdx = qBound(0, mEditedIdx, mData.profiles.size() - 1);
            cfg.profile = mData.profiles[startIdx];
        }
        cfg.toolScope = mData.toolScope;
        cfg.compactTools = mData.economyMode;
        cfg.reasoningEffort = mData.reasoningEffort;
        if (!mData.systemPrompt.trimmed().isEmpty()) {
            cfg.systemPrompt = mData.systemPrompt;
        }
        AiEvalDialog dlg(nullptr, cfg, this, mData.profiles, startIdx);
        dlg.exec();
    });

    auto *okBtn = new QPushButton(tr("Сохранить"), footerBar);
    okBtn->setObjectName(QStringLiteral("aiSettingsOkBtn"));
    okBtn->setProperty("aiRole", QStringLiteral("primary"));
    okBtn->setDefault(true);
    configureCompactButton(okBtn);
    auto *cancelBtn = new QPushButton(tr("Отмена"), footerBar);
    cancelBtn->setObjectName(QStringLiteral("aiSettingsCancelBtn"));
    configureCompactButton(cancelBtn);
    connect(okBtn, &QPushButton::clicked, this, [this, collectAllUiToData]() {
        collectAllUiToData();
        accept();
    });
    connect(cancelBtn, &QPushButton::clicked, this, [this]() { QDialog::reject(); });
    mFormState = [this, collectAllUiToData]() {
        collectAllUiToData();
        return QJsonDocument(exportConfigToJson(mData, /*includeSecrets=*/true)).toJson(QJsonDocument::Compact) + mData.systemPrompt.toUtf8();
    };

    bottomRow->addWidget(cfgMenuBtn, 0);
    bottomRow->addWidget(evalBtn, 0);
    bottomRow->addStretch(1);
    bottomRow->addWidget(okBtn, 0);
    bottomRow->addWidget(cancelBtn, 0);
    rootLayout->addWidget(footerBar, 0);
}

void AiSettingsDialog::showEvent(QShowEvent *ev)
{
    QDialog::showEvent(ev);
    if (!mGeometryClampedOnShow) {
        mGeometryClampedOnShow = true;
        if (mFormState) mStateAtOpen = mFormState();
        clampToAvailableScreen();
        QPointer<AiSettingsDialog> self(this);
        QTimer::singleShot(0, this, [self]() {
            if (self && self->isVisible()) {
                self->clampToAvailableScreen();
            }
        });
    }
}

void AiSettingsDialog::reject()
{
    if (mFormState && !mStateAtOpen.isEmpty() && mFormState() != mStateAtOpen
        && !AiDialogTheme::confirm(this, tr("Настройки ИИ"),
                                   tr("Изменения в настройках ещё не сохранены."),
                                   tr("Закрыть окно без сохранения?"),
                                   tr("Не сохранять"), tr("Вернуться к настройкам"))) {
        return;
    }
    QDialog::reject();
}

void AiSettingsDialog::clampToAvailableScreen()
{
    QScreen *scr = nullptr;
    if (QWidget *p = parentWidget()) {
        scr = p->window() ? p->window()->screen() : p->screen();
    }
    if (!scr) scr = screen();
    if (!scr) scr = QGuiApplication::screenAt(QCursor::pos());
    if (!scr) scr = QGuiApplication::primaryScreen();
    if (!scr) return;

    const QRect avail = scr->availableGeometry();
    if (!avail.isValid() || avail.width() < 200 || avail.height() < 200) return;

    // Measure actual native window frame (titlebar + borders) with safe Windows fallback
    const QRect fg = frameGeometry();
    const QRect cg = geometry();
    const int topFrame = (fg.isValid() && cg.isValid() && cg.top() > fg.top()) ? (cg.top() - fg.top()) : 34;
    const int bottomFrame = (fg.isValid() && cg.isValid() && fg.bottom() > cg.bottom()) ? (fg.bottom() - cg.bottom()) : 8;
    const int sideFrame = (fg.isValid() && cg.isValid() && fg.width() > cg.width()) ? (fg.width() - cg.width()) : 16;

    const int maxClientW = qMax(480, avail.width() - sideFrame - 24);
    const int maxClientH = qMax(360, avail.height() - topFrame - bottomFrame - 24);

    if (minimumWidth() > maxClientW || minimumHeight() > maxClientH) {
        setMinimumSize(qMin(minimumWidth(), maxClientW), qMin(minimumHeight(), maxClientH));
    }

    const int targetW = qMin(width(), maxClientW);
    const int targetH = qMin(height(), maxClientH);
    if (targetW != width() || targetH != height()) {
        resize(targetW, targetH);
    }

    // Center on parent's top-level window (if on the same screen) or on screen, then strictly clamp
    // so the native title bar (frameGeometry().top()) is ALWAYS visible below avail.top().
    QPoint anchorCenter = avail.center();
    if (QWidget *p = parentWidget()) {
        QWidget *topWin = p->window() ? p->window() : p;
        if (topWin && topWin->isVisible() && avail.intersects(topWin->frameGeometry())) {
            anchorCenter = topWin->frameGeometry().center();
        }
    }

    const int totalW = targetW + sideFrame;
    const int totalH = targetH + topFrame + bottomFrame;
    int frameX = anchorCenter.x() - totalW / 2;
    int frameY = anchorCenter.y() - totalH / 2;

    const int minFrameX = avail.left() + 4;
    const int maxFrameX = qMax(minFrameX, avail.right() - totalW - 4);
    const int minFrameY = avail.top() + 4;
    const int maxFrameY = qMax(minFrameY, avail.bottom() - totalH - 4);

    frameX = qBound(minFrameX, frameX, maxFrameX);
    frameY = qBound(minFrameY, frameY, maxFrameY);
    move(frameX, frameY);
}

bool AiSettingsDialog::eventFilter(QObject *obj, QEvent *ev)
{
    if (obj == mProfilesList && ev->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(ev);
        const Qt::KeyboardModifiers mods = ke->modifiers();
        const int key = ke->key();

        if ((mods & (Qt::AltModifier | Qt::ControlModifier)) && key == Qt::Key_Up) {
            if (mOnMoveProfileUp) mOnMoveProfileUp();
            return true;
        }
        if ((mods & (Qt::AltModifier | Qt::ControlModifier)) && key == Qt::Key_Down) {
            if (mOnMoveProfileDown) mOnMoveProfileDown();
            return true;
        }
        if (mods == Qt::NoModifier && (key == Qt::Key_Delete || key == Qt::Key_Backspace)) {
            if (mOnDeleteProfile) mOnDeleteProfile();
            return true;
        }
        if ((mods == Qt::NoModifier && key == Qt::Key_Insert) ||
            ((mods & Qt::ControlModifier) && key == Qt::Key_N)) {
            if (mOnAddProfileMenu) mOnAddProfileMenu();
            return true;
        }
        if (mods == Qt::NoModifier && key == Qt::Key_F2) {
            if (mOnRenameProfile) mOnRenameProfile();
            return true;
        }
        if ((mods & Qt::ControlModifier) && key == Qt::Key_D) {
            if (mOnDuplicateProfile) mOnDuplicateProfile();
            return true;
        }
        if (mods == Qt::NoModifier && key == Qt::Key_Space) {
            if (mOnActivateProfile) mOnActivateProfile();
            return true;
        }
    }
    return QDialog::eventFilter(obj, ev);
}
