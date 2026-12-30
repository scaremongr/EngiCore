#ifndef AIPRIVACYSHIELD_H
#define AIPRIVACYSHIELD_H

#include "AiCore_global.h"
#include "AiLlmClient.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

/// Data residency / trust classification of an LLM endpoint.
enum class AiProviderTrustTier {
    Local = 0,        // localhost / LAN / RFC1918 / .local (zero outbound internet traffic)
    RussianCloud = 1, // Russian cloud providers (GigaChat, Yandex Cloud, Cloud.ru, etc.)
    ForeignCloud = 2  // International / cross-border cloud APIs (OpenRouter, DeepSeek, OpenAI, etc.)
};

/// Scope for privacy protections (DLP masking or Vision image blocking).
enum class AiPrivacyScope {
    Off = 0,
    ForeignOnly = 1, // Apply only to ForeignCloud endpoints
    AllExternal = 2  // Apply to both ForeignCloud and RussianCloud (every non-local server)
};

/// Organization or user restriction on which provider tiers may receive requests.
enum class AiAllowedCloudPolicy {
    All = 0,
    LocalAndRussianOnly = 1,
    LocalOnly = 2
};

/// Forced runtime execution profile for the application/session.
enum class AiRuntimeProfile {
    Standard = 0,
    LocalPilot = 1
};

/// Outbound network attempt and policy-block counters (used by tests and security audits, e.g. R17/A08).
struct AICORE_EXPORT AiOutboundCounters {
    quint64 llmNetworkAttempts = 0;
    quint64 webNetworkAttempts = 0;
    quint64 blockedLlmRequests = 0;
    quint64 blockedWebRequests = 0;
    quint64 blockedImagePayloads = 0;
    quint64 blockedHelperModelRequests = 0;
    quint64 blockedBridgeStarts = 0;
    quint64 blockedSchedulerStarts = 0;

    quint64 totalNetworkAttempts() const { return llmNetworkAttempts + webNetworkAttempts; }
};

/// Result of validating an outbound LLM payload right at the transport boundary.
struct AICORE_EXPORT AiOutboundSendValidation {
    bool allowed = true;
    AiProviderTrustTier tier = AiProviderTrustTier::Local;
    bool containsImages = false;
    bool isHelperModel = false;
    QString blockReason;
};

/// RAII helper to set AiPrivacyShield runtime profile for a test or command scope.
class AICORE_EXPORT AiScopedRuntimeProfile
{
public:
    explicit AiScopedRuntimeProfile(AiRuntimeProfile profile);
    ~AiScopedRuntimeProfile();

    AiScopedRuntimeProfile(const AiScopedRuntimeProfile &) = delete;
    AiScopedRuntimeProfile &operator=(const AiScopedRuntimeProfile &) = delete;

private:
    bool m_hadExplicitPrevious = false;
    AiRuntimeProfile m_previousProfile = AiRuntimeProfile::Standard;
};

/// Fine-grained lock flags set when HKLM\SOFTWARE\Policies\VProject\AiAssistant enforces individual controls.
struct AiPrivacyGpoLocks {
    bool allowedPolicy = false;
    bool openRouterZdr = false;
    bool dlpMaskingScope = false;
    bool blockVisionScope = false;
    bool auditLogEnabled = false;
    bool confidentialProjectIds = false;
    bool customProtectedTerms = false;
    bool webToolsBlocked = false;
    bool blockedProjectIds = false;
    bool autonomousMode = false;
    bool schedules = false;
    bool mcpBridge = false;
    bool readOnlyDb = false;
    bool customProviders = false;
    bool webSearch = false;
    bool quotas = false;

    bool anyLocked() const
    {
        return allowedPolicy || openRouterZdr || dlpMaskingScope || blockVisionScope ||
               auditLogEnabled || confidentialProjectIds || customProtectedTerms || webToolsBlocked ||
               blockedProjectIds || autonomousMode || schedules || mcpBridge || readOnlyDb ||
               customProviders || webSearch || quotas;
    }
};

struct AiPrivacyConfig {
    AiAllowedCloudPolicy allowedPolicy = AiAllowedCloudPolicy::All;
    bool policyLockedByAdmin = false; // True when server DB admin policy or HKLM GPO enforces any policy
    bool serverPolicyEnforced = false;// True when centralized DB admin policy is active
    AiPrivacyGpoLocks gpoLocks;       // Exact per-control policy locks

    // OpenRouter Zero Data Retention routing flags (opt-in: some OpenRouter models like DeepSeek
    // route to third-party hosts under data_collection=deny that may have stricter tool-call parsers)
    bool openRouterDenyDataCollection = false; // provider: { data_collection: "deny" }
    bool openRouterStrictZdr = false;          // provider: { zdr: true }

    // Reversible in-memory DLP masking for external clouds
    AiPrivacyScope dlpMaskingScope = AiPrivacyScope::Off;

    // Strip raster images (DWG previews / PDF scans) before sending to external clouds
    AiPrivacyScope blockVisionScope = AiPrivacyScope::Off;

    // Metadata-only local outbound audit log (never logs prompt contents or API keys)
    bool auditLogEnabled = true;

    // Projects marked confidential: hard-blocked from ForeignCloud (and RussianCloud unless allowed)
    QList<int> confidentialProjectIds;
    bool confidentialAllowRussian = false;

    // Projects completely forbidden for AI (blocked even on local LLMs, search, indexing, and reads)
    QList<int> blockedProjectIds;

    // Centralized admin feature restrictions & quotas
    bool allowAutonomousMode = true;
    bool allowScheduledTasks = true;
    bool allowMcpBridge = true;
    bool readOnlyDbMode = false;
    bool allowUserCustomProviders = true;
    bool webSearchAllowed = true;
    bool webSearchRussianNormsOnly = false;
    int maxAgentStepsOverride = 0;      // 0 = no admin cap
    int maxResponseTokensOverride = 0;  // 0 = no admin cap
    int dailyRequestQuotaPerUser = 0;   // 0 = unlimited

    // User/organization confidential terms (object names, clients, codenames) masked when DLP is active
    QStringList customProtectedTerms;

    // Granular automatic DLP entity masking categories (active when dlpMaskingScope applies to endpoint)
    bool dlpMaskOrganizations = true;        // Russian/foreign legal entities (all OPFs, quoted/unquoted) + gCustomers
    bool dlpMaskPeople = true;               // Russian FIO (full/initials/role-anchored) + gUsers / CustomerPerson / logins
    bool dlpMaskProjectsAndContracts = true; // Active/involved gProjects names/ciphers + contract numbers
    bool dlpMaskAddressesAndPaths = true;    // Addresses, cadastral numbers, local/UNC file paths, URLs
    bool dlpMaskRequisitesAndContacts = true;// INN/KPP/OGRN/BIK/accounts/SNILS/OKPO/passport/cards/emails/phones
    bool dlpProtectWebTools = true;          // Block DLP tokens & confidential data in web_search / fetch_web_page
    bool dlpMaskMcpBridge = false;           // Optional reversible DLP masking on local MCP named-pipe bridge
};

/// Category switches controlling what AiDlpVault masks on outbound payloads.
struct AiDlpMaskOptions {
    bool maskOrganizations = true;
    bool maskPeople = true;
    bool maskProjectsAndContracts = true;
    bool maskAddressesAndPaths = true;
    bool maskRequisitesAndContacts = true;
    bool maskSystemMessages = true;

    bool operator==(const AiDlpMaskOptions &o) const
    {
        return maskOrganizations == o.maskOrganizations &&
               maskPeople == o.maskPeople &&
               maskProjectsAndContracts == o.maskProjectsAndContracts &&
               maskAddressesAndPaths == o.maskAddressesAndPaths &&
               maskRequisitesAndContacts == o.maskRequisitesAndContacts &&
               maskSystemMessages == o.maskSystemMessages;
    }
    bool operator!=(const AiDlpMaskOptions &o) const { return !(*this == o); }

    static AiDlpMaskOptions fromConfig(const AiPrivacyConfig &cfg)
    {
        AiDlpMaskOptions o;
        o.maskOrganizations = cfg.dlpMaskOrganizations;
        o.maskPeople = cfg.dlpMaskPeople;
        o.maskProjectsAndContracts = cfg.dlpMaskProjectsAndContracts;
        o.maskAddressesAndPaths = cfg.dlpMaskAddressesAndPaths;
        o.maskRequisitesAndContacts = cfg.dlpMaskRequisitesAndContacts;
        o.maskSystemMessages = true;
        return o;
    }
};

/// Pure-data dictionary of known VProject entities (populated from gCustomers/gUsers/gProjects or tests).
/// Kept decoupled from VProject globals so AiDlpVault remains 100% unit-testable without a database.
struct AiDlpEntityCatalog {
    QStringList organizations; // [ОРГ_N]
    QStringList people;        // [ФИО_N]
    QStringList logins;        // [ЛОГИН_N]
    QStringList projects;      // [ПРОЕКТ_N]
    QStringList contracts;     // [ДОГОВОР_N]
    QStringList addresses;     // [АДРЕС_N]
    QStringList emails;        // [EMAIL_N]
    QStringList phones;        // [ТЕЛ_N]
    QStringList requisites;    // [КОНФИД_N]
    QStringList customTerms;   // [КОНФИД_N]

    bool isEmpty() const
    {
        return organizations.isEmpty() && people.isEmpty() && logins.isEmpty() &&
               projects.isEmpty() && contracts.isEmpty() && addresses.isEmpty() &&
               emails.isEmpty() && phones.isEmpty() && requisites.isEmpty() &&
               customTerms.isEmpty();
    }

    bool operator==(const AiDlpEntityCatalog &o) const
    {
        return organizations == o.organizations &&
               people == o.people &&
               logins == o.logins &&
               projects == o.projects &&
               contracts == o.contracts &&
               addresses == o.addresses &&
               emails == o.emails &&
               phones == o.phones &&
               requisites == o.requisites &&
               customTerms == o.customTerms;
    }
    bool operator!=(const AiDlpEntityCatalog &o) const { return !(*this == o); }
};

struct AiOutboundCheckResult {
    bool allowed = true;
    AiProviderTrustTier tier = AiProviderTrustTier::Local;
    QString blockReason;
};

struct AiOutboundTransformStats {
    bool maskingApplied = false;
    bool visionBlocked = false;
    int maskedOccurrences = 0;
    int uniqueMaskedItems = 0;
    int imagesStripped = 0;
    int imagesSent = 0;
    int promptTokens = 0;
    int completionTokens = 0;
    int durationMs = 0;
};

struct AICORE_EXPORT AiDlpMaskMappingEntry {
    QString token;
    QString category;
    QString original;
    int occurrences = 0;
};

struct AiTempCleanupStats {
    int removedFiles = 0;
    int removedDirs = 0;
    qint64 freedBytes = 0;
};

/// Reversible in-memory DLP token vault (lives ONLY in RAM for a single chat session).
/// Uses a non-overlapping span-based detector engine (preventing nested or corrupted placeholders)
/// and key-aware JSON masking for VProject database records, while transparently restoring
/// original values on inbound answers and local tool-call arguments.
class AICORE_EXPORT AiDlpVault
{
public:
    void clear();
    bool isEmpty() const { return mTokenToOriginal.isEmpty(); }
    int uniqueCount() const { return mTokenToOriginal.size(); }
    QList<AiDlpMaskMappingEntry> snapshotMappings() const;

    void setMaskOptions(const AiDlpMaskOptions &opts);
    AiDlpMaskOptions maskOptions() const { return mMaskOptions; }

    void setEntityCatalog(const AiDlpEntityCatalog &catalog);
    const AiDlpEntityCatalog &entityCatalog() const { return mEntityCatalog; }

    QString maskText(const QString &input,
                     const QStringList &customTerms = QStringList(),
                     int *replacementsOut = nullptr);
    QString unmaskText(const QString &input) const;

    QJsonValue maskJsonValue(const QJsonValue &val,
                             const QStringList &customTerms = QStringList(),
                             int *replacementsOut = nullptr,
                             const QString &parentKey = QString());
    QJsonValue unmaskJsonValue(const QJsonValue &val) const;

    /// Produces a deep outbound copy of OpenAI messages with optional DLP masking and/or Vision stripping.
    /// The caller's local history array is NEVER modified.
    QJsonArray prepareOutboundMessages(const QJsonArray &messages,
                                       bool applyMasking,
                                       bool blockVisionImages,
                                       const QStringList &customTerms,
                                       AiOutboundTransformStats *statsOut = nullptr);

    /// Detects whether text or JSON contains any DLP placeholder (canonical Cyrillic or LLM-mutated ASCII/homoglyph).
    static bool containsDlpPlaceholder(const QString &text);
    static bool jsonContainsDlpPlaceholder(const QJsonValue &val);

private:
    struct CompiledCatalogEntry {
        QString normalized; // lowercased with 'ё' -> 'е'
        QString category;
        int priority = 0;
        bool requireWordBoundaries = false;
        bool requireCapitalizedStart = false;
    };

    QString internPlaceholder(const QString &category, const QString &original);
    QString maskTextInternal(const QString &input,
                             const QStringList &customTerms,
                             int *replacementsOut,
                             bool allowAliasFollowup);
    QString maskFilePathPreservingExtension(const QString &path, int *replacementsOut);
    void ensureCatalogIndexCompiled(const QStringList &customTerms);

    QHash<QString, QString> mOriginalKeyToToken; // lower(category + ":" + original) -> "[TAG_N]"
    QHash<QString, QString> mTokenToOriginal;    // "[TAG_N]" -> original
    QHash<QString, int> mCategoryCounters;       // "ИНН" -> next index

    AiDlpMaskOptions mMaskOptions;
    AiDlpEntityCatalog mEntityCatalog;
    QStringList mLearnedOrgAliases; // Core org names dynamically learned from seen "ООО «...»" / customer fields
    bool mTableChecked = false;       ///< inside maskJsonValue()
    bool mTableHasRequisites = false; ///< the JSON being masked mentions INN or KPP
    QStringList mCompiledCustomTerms;
    bool mCatalogDirty = true;
    quint64 mCatalogGeneration = 0;
    QVector<CompiledCatalogEntry> mCompiledEntries;
    QHash<quint64, QVector<int>> mPrefixIndex; // 3-char normalized prefix -> entry indices (sorted longest-first)

    // Cached masked system prompt (avoids re-running 25 Unicode regexes over the static ~30KB guide every turn!)
    bool mSysCacheValid = false;
    quint64 mSysCacheCatalogGen = 0;
    AiDlpMaskOptions mSysCacheOptions;
    QStringList mSysCacheCustomTerms;
    QString mSysCacheRaw;
    QString mSysCacheMasked;
    int mSysCacheHits = 0;
};

/// Security, DPAPI secret storage, endpoint trust classification, privacy policy,
/// metadata audit logging, and stale temp-file cleanup for AiLib.
class AICORE_EXPORT AiPrivacyShield
{
public:
    // ── Windows DPAPI secret storage (transparent migration from legacy plaintext) ──
    static bool isProtectedSecret(const QString &storedValue);
    static QString protectSecret(const QString &plainSecret);
    static QString unprotectSecret(const QString &storedValue);

    // ── Endpoint trust-tier classification ──
    static AiProviderTrustTier classifyProviderTier(const AiProviderProfile &profile);
    static AiProviderTrustTier classifyEndpointUrl(const QString &baseUrl,
                                                   AiProviderType providerHint = AiProviderType::CustomOpenAi);
    static QString tierBadge(AiProviderTrustTier tier);       // "🏠" / "☁️" / "🌐"
    static QString tierShortLabel(AiProviderTrustTier tier);  // "Локально" / "Облако РФ" / "Облако"
    static QString tierLongDescription(AiProviderTrustTier tier);
    static QString tierCode(AiProviderTrustTier tier);        // "local" / "russian_cloud" / "foreign_cloud"

    static bool scopeAppliesToTier(AiPrivacyScope scope, AiProviderTrustTier tier);

    // ── Tool classification & recursive metadata inspection ──
    static bool isExternalWebTool(const QString &toolName);
    static QList<int> extractProjectIdsFromJson(const QJsonValue &val, const QString &parentKey = QString());
    static QList<int> extractPlotIdsFromJson(const QJsonValue &val, const QString &parentKey = QString());
    static bool containsConfidentialFlag(const QJsonValue &val);

    // ── Policy persistence & enterprise HKLM override ──
    static AiRuntimeProfile runtimeProfile();
    static bool isLocalPilotProfile();
    static void setRuntimeProfile(AiRuntimeProfile profile);
    static QString runtimeProfileName(AiRuntimeProfile profile);

    static AiOutboundCounters outboundCounters();
    static void resetOutboundCounters();
    static void recordNetworkAttempt(bool isWeb);
    static void recordPolicyBlock(const QString &category);

    static AiPrivacyConfig effectiveConfig(const AiPrivacyConfig &baseCfg);
    static AiPrivacyConfig config();
    static void setConfig(const AiPrivacyConfig &cfg);
    static AiPrivacyConfig loadFromSettings();
    static void saveToSettings(const AiPrivacyConfig &cfg);
    static QJsonObject configToJson(const AiPrivacyConfig &cfg);
    static AiPrivacyConfig configFromJson(const QJsonObject &obj, const AiPrivacyConfig &fallback = AiPrivacyConfig{});

    static QList<int> parseProjectIdList(const QString &raw);
    static QString formatProjectIdList(const QList<int> &ids);
    static QStringList parseProtectedTerms(const QString &raw);

    // ── Outbound policy checks (LLM, Web tools, MCP bridge, session restore) ──
    static bool messagesContainVisionImages(const QJsonArray &messages);
    static AiOutboundSendValidation validateOutboundLlmSend(const AiProviderProfile &profile,
                                                            const QJsonArray &messages,
                                                            const QString &purpose = QStringLiteral("chat"),
                                                            const QList<int> &involvedProjectIds = QList<int>(),
                                                            const AiPrivacyConfig &cfg = config(),
                                                            bool hasConfidentialRecord = false);
    static AiOutboundCheckResult validateOutboundWebRequest(const QString &url,
                                                            const QString &toolName = QStringLiteral("web"));
    static QJsonObject sanitizeSessionPayloadForProfile(const QJsonObject &payload,
                                                        AiRuntimeProfile profile = runtimeProfile());

    static AiOutboundCheckResult checkOutboundAllowed(const AiProviderProfile &profile,
                                                      const QList<int> &involvedProjectIds,
                                                      const AiPrivacyConfig &cfg,
                                                      bool hasConfidentialRecord = false);

    static bool isProjectHardBlocked(int projectId, const AiPrivacyConfig &cfg = config());
    static bool checkProjectsAccessAllowed(const QList<int> &projectIds,
                                           QString *reasonOut = nullptr,
                                           const AiPrivacyConfig &cfg = config());

    static AiOutboundCheckResult checkWebToolAllowed(const QString &toolName,
                                                     const QJsonObject &args,
                                                     const QList<int> &involvedProjectIds,
                                                     const AiPrivacyConfig &cfg,
                                                     const AiDlpEntityCatalog *catalog = nullptr,
                                                     bool isLocalSearchEngine = false);

    static AiOutboundCheckResult checkMcpBridgeToolAllowed(const QString &toolName,
                                                           const QJsonObject &payload,
                                                           const QList<int> &involvedProjectIds,
                                                           const AiPrivacyConfig &cfg,
                                                           bool hasConfidentialRecord = false);

    // ── Local metadata-only outbound audit log ──
    static QString auditLogPath();
    static void appendOutboundAuditEntry(const QString &purpose,
                                         const AiProviderProfile &profile,
                                         const QList<int> &involvedProjectIds,
                                         int messageCount,
                                         qint64 payloadBytes,
                                         const AiOutboundTransformStats &stats,
                                         bool zdrApplied,
                                         bool blocked,
                                         const QString &blockReason = QString(),
                                         bool recordToSecurityCenter = true,
                                         const QJsonObject &detailsJson = QJsonObject());

    // ── Stale temporary files / renders cleanup ──
    static AiTempCleanupStats cleanupStaleTempFiles(const QStringList &targetDirs,
                                                    int maxAgeDays = 7,
                                                    const QSet<QString> &protectedPaths = QSet<QString>());
};

#endif // AIPRIVACYSHIELD_H
