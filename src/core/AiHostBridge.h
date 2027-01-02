#ifndef AIHOSTBRIDGE_H
#define AIHOSTBRIDGE_H

#include "AiCore_global.h"

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <atomic>
#include <functional>
#include <memory>

class QObject;
struct AiBackgroundToolTask;
struct AiDlpEntityCatalog;
struct AiKnowledgeHistoryItem;
struct AiPrivacyConfig;
struct AiProjectKnowledgeRecord;
struct AiSessionSummary;

/// Application branding, persistence namespaces, and security identifiers
/// supplied by the host application (defaults to standalone "AiCore").
struct AiHostAppIdentity {
    QString settingsOrg = QStringLiteral("AiCore");
    QString settingsApp = QStringLiteral("AiAssistant");
    QString displayName = QStringLiteral("AI-Инженер (AiCore)");
    QString pipePrefix = QStringLiteral("aicore-ai");
    QString tempSubdir = QStringLiteral("aicore_ai");
    QByteArray dpapiEntropy = QByteArrayLiteral("AiCore.Secrets.v1");
    QString dpapiDescription = QStringLiteral("AiCore Secret");
    QString gpoRegistryPath = QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Policies\\AiCore\\AiAssistant");
    QString gpoDisplayPath = QStringLiteral("HKLM\\SOFTWARE\\Policies\\AiCore\\AiAssistant");
    QString configExportSchema = QStringLiteral("aicore_ai_config_v1");
    QString configExportDefaultFile = QStringLiteral("aicore_ai_config.json");
    QString httpUserAgent = QStringLiteral("AiCore-AI-Engineer/1.0");
    QString httpReferer = QStringLiteral("https://aicore.local");
    QString httpTitle = QStringLiteral("AiCore AI Engineer");
    QString bridgeWritesEnvVar = QStringLiteral("AICORE_AI_BRIDGE_ALLOW_WRITES");
    QString productName = QStringLiteral("AiEngineer");
    QString storageLabelNom = QStringLiteral("Проект");
    QString storageLabelLoc = QStringLiteral("в рабочей папке");
    QString storageLabelAcc = QStringLiteral("в рабочую папку");
    QString storageLabelGen = QStringLiteral("рабочей папки");
    QString hostExecutableName = QStringLiteral("AiEngineer.exe");
    QString appDataSubdir = QStringLiteral("AiEngineer_AI");
};

/// Pure-data document descriptor returned by a host document management system
/// (e.g., VProject PlotData, PDM, or DMS). Zero coupling to host C++ types.
struct AiHostDocumentInfo {
    int id = 0;
    int projectId = 0;
    int typeId = 0;
    QString code;
    QString sheet;
    QString stage;
    QString section;
    QString nameTop;
    QString name;
    QString blockName;
    QString notes;
    QString extension;
    QString displayTitle;
    QString versionInt;
    QString versionExt;
    int fileVersionMax = 0;
    bool isSent = false;
    bool isCadDrawing = false;
    bool isXrefGroup = false;
    bool canLoad = true;
    int projectVerLen = 0;
    QString treePath;
};

/// Pure-data project descriptor returned by a host project management system.
struct AiHostProjectInfo {
    int id = 0;
    QString shortName;
    QString name;
    QString shortNum;
    QString stage;
    QString gip;
    QString contract;
    int docCount = 0;
    bool archived = false;
};

/// Pure-data shared/personal reusable prompt/scenario descriptor (backed by PostgreSQL v_ai_prompts
/// when available, or local JSON fallback in standalone mode).
struct AiSharedPromptItem {
    qint64 id = 0;
    QString title;
    QString category;
    QString description;
    QString promptText;
    bool isShared = true;
    QString authorLogin;
    QString authorName;
    QString tags;
    bool isPinned = false;
    int usageCount = 0;
    QString updatedAt;
    bool canEdit = true;
};

/// Ownership semantics for local files provisioned by IAiHostBridge.
enum class AiHostFileOwnership {
    HostManagedCache = 0,   // Owned by host cache; caller MUST NOT delete
    OperationOwnedTemp = 1  // Fresh temporary copy owned by current operation; caller cleans up
};

/// Pure-data diff row used by Plan Review UI to display "Before -> After" changes
/// for host-specific staged mutations.
struct AiHostDiffRow {
    enum class Kind { Changed, Added, Removed, Info };
    QString field;
    QString oldValue;
    QString newValue;
    Kind kind = Kind::Changed;
};

/// RAII guard base class for temporarily silencing host modal error/log popups
/// during autonomous background or tool operations.
class AICORE_EXPORT AiHostSilentGuard
{
public:
    virtual ~AiHostSilentGuard() = default;
    virtual bool hasErrors() const { return false; }
    virtual QString appendToError(const QString &baseError) const { return baseError; }
};

/// Host application integration interface for AiCore & AiCoreUi.
///
/// Every method has a safe standalone default so AiCore works out-of-the-box with
/// local files, JSON sessions, Word/Excel/DWG/IFC/PDF engines, LLM client, DLP,
/// cron scheduler, and interactive CAD studio without any database or host DMS.
///
/// Host applications (such as VProject) subclass IAiHostBridge to attach their
/// document archive, XRef graph, project metadata, DB-backed sessions/KB, DLP
/// entity directory, theme settings, and Plan Review diff/edit integrations.
class AICORE_EXPORT IAiHostBridge
{
public:
    virtual ~IAiHostBridge() = default;

    // ── 1. App identity, paths & lifecycle ─────────────────────────────────
    virtual AiHostAppIdentity appIdentity() const;
    virtual bool isHostReady() const;
    virtual QString tempDataDir() const;
    virtual QString baseDataDir() const;
    virtual QString databaseName() const;
    virtual QString currentUserDisplayName() const;
    virtual QStringList additionalGuideSearchPaths() const;
    virtual QStringList additionalTempCleanupDirs() const;
    virtual QStringList additionalDwgCoreSearchPaths() const;
    virtual std::unique_ptr<AiHostSilentGuard> createSilentLogGuard() const;

    // ── 2. Document / project storage hooks (optional host DMS) ────────────
    virtual bool getDocumentInfo(int docId, AiHostDocumentInfo &out) const;
    /// Pure in-memory lookup (guaranteed zero SQL/network I/O — safe during UI label formatting).
    virtual bool getLoadedDocumentInfoInMemory(int docId, AiHostDocumentInfo &out) const;
    virtual bool getProjectInfo(int projectId, AiHostProjectInfo &out) const;
    virtual QList<AiHostProjectInfo> listProjectsSummary() const;
    virtual QList<AiHostDocumentInfo> listProjectDrawings(int projectId,
                                                          const QString &sectionFilter,
                                                          int maxCount) const;
    /// Downloads document into caller-owned `destPath` (OperationOwnedTemp; caller cleans up).
    virtual bool downloadDocumentFile(int docId, const QString &destPath, QString *errOut = nullptr) const;
    /// Resolves a drawing path for reading: if `outNeedsCleanup` is true, ownership is OperationOwnedTemp
    /// and the caller must delete `outPath`; if false, it is HostManagedCache and MUST NOT be deleted.
    virtual bool prepareCachedDrawing(int docId,
                                      QString &outPath,
                                      quint64 *outDwgId = nullptr,
                                      bool *outNeedsCleanup = nullptr,
                                      QString *errOut = nullptr) const;
    virtual void resolveDrawingXrefs(int hostDocId,
                                     QJsonObject &xrefMapOut,
                                     QJsonArray &xrefMetaOut,
                                     QStringList *tempFilesToCleanupOut = nullptr,
                                     quint64 knownHostDwgId = 0) const;
    /// Extracts attached companion/additional files (fonts .shx/.ttf/.otf, plot styles .ctb/.stb,
    /// plotter configs .pc3/.pmp, raster images, .las, etc.) preserving original filenames.
    virtual void resolveDrawingCompanionFiles(int hostDocId,
                                              QString &supportDirOut,
                                              QJsonArray &filesMetaOut,
                                              QStringList *tempDirsToCleanupOut = nullptr,
                                              quint64 knownHostDwgId = 0) const;
    virtual bool updateCurrentDocumentFile(int docId,
                                           const QString &localFilePath,
                                           QString *errOut = nullptr) const;
    virtual QJsonObject uploadDocument(const QString &localFilePath, const QJsonObject &args) const;
    virtual QJsonObject createDocumentVersion(int docId,
                                              const QString &localFilePath,
                                              const QString &versionIntOverride = QString(),
                                              const QString &versionExtOverride = QString(),
                                              const QString &comment = QString(),
                                              int reason = 0) const;

    // Optional hierarchical document tree validation
    virtual bool isLeafInProjectTree(int projectId, int typeId, int *leafRootTreeNameIdOut = nullptr) const;
    virtual bool validateTreeLeafForProject(int projectId,
                                            int typeId,
                                            QString *treePathOut = nullptr,
                                            QString *errorOut = nullptr) const;
    virtual bool resolveTreeLeafByNameForProject(int projectId,
                                                 const QString &leafHint,
                                                 const QString &extLower,
                                                 int *typeIdOut,
                                                 QString *treePathOut = nullptr,
                                                 QString *errorOut = nullptr) const;
    virtual QString resolveTreeLeafPath(int typeId) const;

    // ── 3. DLP entity directory hooks ──────────────────────────────────────
    virtual AiDlpEntityCatalog buildDlpEntityCatalog(const QList<int> &involvedProjectIds,
                                                     const AiPrivacyConfig &cfg) const;
    virtual QList<int> resolveProjectIdsFromDocuments(const QList<int> &docIds) const;

    // ── 4. Domain guide, standards profile & host addendum hooks ────────────
    virtual bool hasHostDomainGuide() const;
    virtual QString hostBuiltInGuide() const;
    virtual QString loadHostFullGuide(QString *sourcePathOut = nullptr) const;
    virtual QString loadHostCompactGuide() const;
    virtual QString hostGuideByTopic(const QString &topic) const;
    /// Active drafting/audit standards family ID: "RU_GOST" | "ISO_5457" | "ASME_Y14" | "UNIVERSAL".
    virtual QString activeStandardsProfileId() const;
    /// Active UI/guide language ("ru", "en", ...).
    virtual QString activeLocaleLanguage() const;
    /// Host-specific addendum appended as Layer 3 of the layered system prompt.
    virtual QString hostSystemPromptAddendum() const;
    /// Additional tool names hidden by the host for a given standards profile.
    virtual QSet<QString> hiddenToolNamesForProfile(const QString &standardsProfileId) const;

    // ── 5. Remote session & knowledge storage + background I/O worker ──────
    virtual bool isRemoteSessionStorageAvailable() const;
    virtual QString remoteSessionStorageLabel() const;
    virtual bool listRemoteSessions(QList<AiSessionSummary> &out) const;
    virtual bool loadRemoteSession(const QString &sessionId, QJsonObject &payloadOut) const;
    virtual bool saveRemoteSession(const QString &sessionId, const QJsonObject &payload, int projectId) const;
    virtual bool renameRemoteSession(const QString &sessionId, const QString &newTitle) const;
    virtual bool deleteRemoteSession(const QString &sessionId) const;
    virtual int deleteRemoteSessionsOlderThan(int days) const;

    virtual bool isRemoteKnowledgeAvailable() const;
    virtual QString remoteKnowledgeStorageLabel() const;
    virtual bool loadRemoteKnowledge(int projectId, AiProjectKnowledgeRecord &out) const;
    virtual bool saveRemoteKnowledge(int projectId, const QString &contentMd, QString *errOut = nullptr) const;
    virtual QList<AiKnowledgeHistoryItem> listRemoteKnowledgeHistory(int projectId) const;

    virtual void enqueueBackgroundIo(bool needsRemoteDb, std::function<void()> work) const;
    virtual void waitBackgroundIoIdle(int timeoutMs) const;
    virtual void warmupAsync() const;

    // ── 6. Theme & UI host integration ─────────────────────────────────────
    /// 0 = system default, 1 = force light, 2 = force dark.
    virtual int themeOverride() const;
    virtual void connectThemeChanged(QObject *receiver, std::function<void()> callback) const;
    virtual bool buildHostPlanDiffRows(const QString &toolName,
                                       const QJsonObject &args,
                                       QList<AiHostDiffRow> &rowsOut) const;
    virtual bool executeAsyncHostReadTool(const QString &toolName,
                                          const QJsonObject &preparedArgs,
                                          std::shared_ptr<std::atomic_bool> cancelFlag,
                                          std::function<void(QJsonObject)> onFinishedGui) const;
    virtual QString formatHostDocumentShortLabel(int docId) const;
    virtual QString resolveUserDisplayName(const QString &login) const;
    virtual QString resolveCustomerDisplayName(int customerId) const;

    // ── 7. Centralized enterprise admin policy & remote security audit ─────
    /// Returns cached organization-wide admin policy JSON (empty if none/standalone).
    virtual QJsonObject loadEnterpriseAdminPolicy() const;
    /// Asynchronously forwards a metadata-only security audit record to the host DB.
    virtual void recordRemoteSecurityAuditEvent(const QJsonObject &eventJson) const;

    // ── 8. Shared prompts / scenarios database (with local JSON default) ───
    virtual bool isRemotePromptsStorageAvailable() const;
    virtual QString remotePromptsStorageLabel() const;
    virtual bool listSharedPrompts(QList<AiSharedPromptItem> &out, QString *errOut = nullptr) const;
    virtual bool saveSharedPrompt(AiSharedPromptItem &itemInOut, QString *errOut = nullptr) const;
    virtual bool deleteSharedPrompt(qint64 promptId, QString *errOut = nullptr) const;
    virtual void incrementSharedPromptUsage(qint64 promptId) const;

    // ── 9. Optional host component library hooks (W9-R2-03, ABI v4 safe) ──
    virtual bool hasHostComponentLibrary() const;
    virtual QJsonArray queryHostComponents(const QJsonObject &filter) const;
    virtual bool resolveHostComponent(const QString &componentRef,
                                      const QJsonObject &params,
                                      QJsonObject &descriptorOut,
                                      QString *errOut = nullptr) const;
};

/// Plugin interface allowing any host application to register domain-specific AI tools
/// (e.g. database queries, ERP/PDM/VProject entities, correspondence, tasks, approvals)
/// cleanly into AiAgentService without modifying AiCore.
class AICORE_EXPORT IAiToolProvider
{
public:
    virtual ~IAiToolProvider() = default;

    virtual QString providerId() const = 0;

    /// Tool definitions in standard schema format:
    /// [{ "name", "description", "readOnly", "category", "inputSchema": { ... } }]
    virtual QJsonArray toolDefinitions() const = 0;

    /// Tool names included in the always-on progressive core set.
    virtual QSet<QString> coreToolNames() const { return {}; }

    /// Progressive tool groups introduced or extended by this provider.
    virtual QHash<QString, QSet<QString>> toolGroups() const { return {}; }

    /// Ordered list of additional group IDs introduced by this provider.
    virtual QStringList extraToolGroupOrder() const { return {}; }

    /// Human-readable descriptions for groups introduced or overridden by this provider.
    virtual QHash<QString, QString> toolGroupDescriptions() const { return {}; }

    /// Additional context-based progressive group detection rules.
    virtual QSet<QString> detectToolGroups(const QString &userMessageLower,
                                           const QStringList &attachedExtensions) const
    {
        Q_UNUSED(userMessageLower);
        Q_UNUSED(attachedExtensions);
        return {};
    }

    /// Returns true if this provider executes `toolName`.
    virtual bool handlesTool(const QString &toolName) const = 0;

    /// Executes a synchronous tool on the caller thread.
    virtual QJsonObject executeTool(const QString &toolName, const QJsonObject &arguments) = 0;

    // ── Heavy background worker hooks ──────────────────────────────────────
    virtual bool isHeavyBackgroundTool(const QString &toolName) const
    {
        Q_UNUSED(toolName);
        return false;
    }
    virtual bool prepareBackgroundTool(const QString &toolName,
                                       const QJsonObject &arguments,
                                       AiBackgroundToolTask &taskOut,
                                       QString *errOut = nullptr)
    {
        Q_UNUSED(toolName);
        Q_UNUSED(arguments);
        Q_UNUSED(taskOut);
        Q_UNUSED(errOut);
        return false;
    }
    virtual QJsonObject executeBackgroundTool(const QString &toolName, const QJsonObject &workerArgs)
    {
        Q_UNUSED(toolName);
        Q_UNUSED(workerArgs);
        return {};
    }
    virtual QJsonObject finalizeBackgroundTool(const AiBackgroundToolTask &task, const QJsonObject &workerResult)
    {
        Q_UNUSED(task);
        return workerResult;
    }

    /// Pre-hook executed on the caller (GUI) thread before a universal AiCore heavy tool runs
    /// off-thread (e.g. downloading host document IDs, XRefs, or templates to local temp files).
    virtual bool preprocessUniversalBackgroundTool(const QString &toolName,
                                                   const QJsonObject &arguments,
                                                   AiBackgroundToolTask &taskInOut,
                                                   QString *errOut = nullptr)
    {
        Q_UNUSED(toolName);
        Q_UNUSED(arguments);
        Q_UNUSED(taskInOut);
        Q_UNUSED(errOut);
        return true;
    }

    /// Post-hook executed on the caller (GUI) thread after a universal AiCore heavy tool completes
    /// (e.g. uploading generated files back into the host DMS when requested).
    virtual QJsonObject postprocessUniversalBackgroundTool(const AiBackgroundToolTask &task,
                                                           const QJsonObject &workerResult)
    {
        Q_UNUSED(task);
        return workerResult;
    }

    // ── Async DB read worker hooks ─────────────────────────────────────────
    virtual bool isAsyncDbReadTool(const QString &toolName) const
    {
        Q_UNUSED(toolName);
        return false;
    }
    virtual QJsonObject prepareAsyncDbToolArgs(const QString &toolName, const QJsonObject &arguments) const
    {
        Q_UNUSED(toolName);
        return arguments;
    }
    virtual QJsonObject executeAsyncDbReadTool(const QString &toolName, const QJsonObject &preparedArgs)
    {
        Q_UNUSED(toolName);
        Q_UNUSED(preparedArgs);
        return {};
    }
};

using AiHostFactoryFn = IAiHostBridge *(*)();
using AiToolProviderFactoryFn = IAiToolProvider *(*)();

/// Central registry for the active IAiHostBridge and default IAiToolProvider plugins.
/// Supports both explicit injection (`setHost` / `registerToolProvider`) and lazy POD
/// factory registration (`registerDefaultHostFactory` / `registerDefaultToolProviderFactory`)
/// safe during DLL static initialization on Windows/MSVC.
class AICORE_EXPORT AiHostRegistry
{
public:
    /// Explicitly install a host bridge (caller retains ownership; pass nullptr to revert).
    static void setHost(IAiHostBridge *host);

    /// Register a lazy factory for the default host bridge (POD pointer — safe in static init).
    static void registerDefaultHostFactory(AiHostFactoryFn factory);

    /// Returns the active host bridge (explicit override -> lazy factory -> built-in standalone default).
    /// Guaranteed non-null.
    static IAiHostBridge *host();

    /// Shorthand for `host()->appIdentity()`.
    static AiHostAppIdentity identity() { return host()->appIdentity(); }

    /// Returns true if a non-default host bridge is currently active.
    static bool hasCustomHost();

    /// Explicitly register / unregister a global tool provider (caller retains ownership).
    /// Silently ignores nullptr, duplicate pointer, empty providerId(), or duplicate providerId().
    static void registerToolProvider(IAiToolProvider *provider);

    /// Duplicate-safe registration returning false with *errOut on nullptr, empty providerId(),
    /// already-registered pointer, or conflicting providerId() (case-insensitive).
    static bool tryRegisterToolProvider(IAiToolProvider *provider, QString *errOut = nullptr);

    static void unregisterToolProvider(IAiToolProvider *provider);

    /// Register a lazy factory for a default global tool provider (safe in static init).
    static void registerDefaultToolProviderFactory(AiToolProviderFactoryFn factory);

    /// Returns all active global tool providers (initializing lazy factories on first use).
    static QList<IAiToolProvider *> globalToolProviders();

    /// Validates all active tool providers: checks non-empty unique providerId(),
    /// valid JSON tool schemas, and duplicate/conflicting tool names within or across providers.
    /// Returns true iff no issues were found.
    static bool validateRegisteredProviders(QStringList *warningsOut = nullptr);

    /// Monotonically incremented whenever global tool providers change (used for schema cache invalidation).
    static quint64 toolProvidersGeneration();
};

/// RAII scope guard for safely attaching and detaching a host bridge and its tool providers
/// inside large host applications (DMS / VProject).
/// On release() / destruction:
///   1. Unregisters every tool provider registered through this guard.
///   2. Restores the previous explicit host bridge so no new callers see the departing host.
///   3. Calls waitBackgroundIoIdle(shutdownWaitMs) on the departing host before returning.
class AICORE_EXPORT AiHostScopeGuard
{
public:
    explicit AiHostScopeGuard(IAiHostBridge *host,
                              const QList<IAiToolProvider *> &providers = {},
                              int shutdownWaitMs = 5000);
    ~AiHostScopeGuard();

    AiHostScopeGuard(const AiHostScopeGuard &) = delete;
    AiHostScopeGuard &operator=(const AiHostScopeGuard &) = delete;
    AiHostScopeGuard(AiHostScopeGuard &&other) noexcept;
    AiHostScopeGuard &operator=(AiHostScopeGuard &&other) noexcept;

    /// Registers an additional provider owned by this scope guard.
    bool addToolProvider(IAiToolProvider *provider, QString *errOut = nullptr);

    /// Returns list of providers successfully registered through this guard (still active).
    QList<IAiToolProvider *> registeredProviders() const { return mRegisteredProviders; }

    /// Returns whether this guard is still active (not yet released).
    bool isActive() const { return mActive; }

    /// Idempotent manual teardown in strict safe order.
    void release();

private:
    bool mActive = false;
    IAiHostBridge *mInstalledHost = nullptr;
    IAiHostBridge *mPreviousHost = nullptr;
    QList<IAiToolProvider *> mRegisteredProviders;
    int mShutdownWaitMs = 5000;
};

#endif // AIHOSTBRIDGE_H
