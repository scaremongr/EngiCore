#ifndef AIAGENTSERVICE_H
#define AIAGENTSERVICE_H

#include "AiCore_global.h"
#include "AiToolAccessPolicy.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <atomic>
#include <memory>

class AiSchedulerManager;
class IAiToolProvider;
struct AiRunContext;

enum class AiLoopGuardAction {
    Allow = 0,
    WarnRepeat,
    BlockLoop
};

struct AiLoopGuardDecision {
    AiLoopGuardAction action = AiLoopGuardAction::Allow;
    QString hint;
    int repeatCount = 0;
};

/// Shared per-turn Loop Breaker used by both AiChatDockWidget and AiEvalEngine.
/// Detects repeated identical calls, repeated errors, and repeated zero-effect no-ops
/// so mid-tier / local LLMs recover on repeat #2 and stop spinning on repeat #3.
class AICORE_EXPORT AiToolLoopGuard
{
public:
    static QString canonicalJsonCompact(const QJsonValue &val);
    void reset();
    AiLoopGuardDecision checkBeforeExecute(const QString &toolName, const QJsonObject &normalizedArgs);
    QString recordResult(const QString &toolName, const QJsonObject &normalizedArgs, const QJsonObject &toolResult);

private:
    QHash<QString, int> mExactCallCounts;
    QString mLastToolName;
    int mConsecutiveErrorsOnTool = 0;
    int mConsecutiveNoOpsOnTool = 0;
    QSet<QString> mHighScoreBuiltDwgs;
    QHash<QString, int> mBuildDwgLogicalCounts;
    QHash<QString, int> mHighScoreRebuildsAfterPass;
    int mTotalBuildDwgCalls = 0;
    QHash<QString, int> mSpatialQueriesByFile;
    QString mLastErrorSignature;
    int mConsecutiveAnyErrorsOnTool = 0;
};

enum class AiToolScope {
    All = 0,        // Full toolset immediately in every turn
    Auto = 1        // Progressive context-aware group loading (3-5x fewer tokens, auto-expands on demand)
};

struct AiBackgroundToolTask {
    QString toolName;
    QJsonObject originalArgs;
    QJsonObject workerArgs;
    QJsonObject postMergeFields;
    QStringList tempFilesToCleanup;
    bool needsPostUpload = false;
    bool isDwgUpload = false;
    int origPlotId = 0;
    QString ownerProviderId; // empty = universal AiCore tool; non-empty = provider-owned background tool
    QString runId;
    QString runChannel;
    std::shared_ptr<std::atomic_bool> cancelToken;
};

/// Core AI Agent Service & Tool Registry.
/// Ships out-of-the-box with all universal engineering, Office (Word/Excel), CAD (DWG/AiDwgCore),
/// OpenBIM (IFC), PDF/Deliverables (ИУЛ / 783/пр), Calculation/Normative, Web, Local Folder,
/// and Cron Scheduler tools. Host applications extend it cleanly via IAiToolProvider plugins.
class AICORE_EXPORT AiAgentService : public QObject
{
    Q_OBJECT
public:
    explicit AiAgentService(QObject *parent = nullptr);

    /// Attach or detach an instance-local IAiToolProvider (in addition to AiHostRegistry::globalToolProviders()).
    /// Caller retains ownership of `provider`.
    void addToolProvider(IAiToolProvider *provider);
    void removeToolProvider(IAiToolProvider *provider);
    QList<IAiToolProvider *> activeToolProviders() const;

    /// Returns built-in universal AiCore tool definitions (without host providers).
    static QJsonArray coreToolDefinitions();

    /// Returns metadata for all active tools (universal AiCore + registered IAiToolProviders):
    /// [{ "name", "description", "readOnly", "category", "inputSchema": { ... } }]
    QJsonArray toolDefinitions() const;

    /// Returns tools formatted for OpenAI-compatible Chat Completions `tools` parameter.
    QJsonArray openAiToolDefinitions(bool compact = false, AiToolScope scope = AiToolScope::All) const;

    /// Returns tools formatted for OpenAI Chat Completions filtered for a specific standards profile
    /// (`RU_GOST`, `ISO_5457`, `ASME_Y14`, `UNIVERSAL`) and active host bridge exclusions.
    QJsonArray openAiToolDefinitionsForProfile(bool compact,
                                               const QString &standardsProfileId,
                                               AiToolScope scope = AiToolScope::All) const;

    /// Tool names automatically excluded outside the RU_GOST profile (expertise/IUL RU-only tools).
    static QSet<QString> toolsExcludedForStandardsProfile(const QString &standardsProfileId);

    /// Returns true if `toolName` should be exposed for `standardsProfileId` (defaulting to active host profile).
    static bool isToolVisibleForProfile(const QString &toolName,
                                        const QString &standardsProfileId = QString());

    /// Progressive-discovery tool definitions: exposes cross-domain core tools + `enable_tool_group`
    /// plus all tools in `activeGroups` (monotonic union over a conversation).
    QJsonArray openAiToolDefinitionsForGroups(bool compact, const QSet<QString> &activeGroups) const;

    static QStringList allToolGroupIds();
    static QString toolGroupDescription(const QString &groupId);
    static QSet<QString> progressiveCoreToolNames(const QList<IAiToolProvider *> &extraProviders = {});
    static QHash<QString, QSet<QString>> toolGroupsMap(const QList<IAiToolProvider *> &extraProviders = {});
    static QSet<QString> detectToolGroupsForContext(const QString &userMessage,
                                                    const QStringList &attachedExtensions = QStringList());
    static QSet<QString> groupsContainingTool(const QString &toolName);
    static QSet<QString> groupsContainingTool(const QString &toolName,
                                              const QList<IAiToolProvider *> &extraProviders);

    /// Result of validating top-level argument keys against a tool's schema properties.
    struct AiUnknownArgsValidation {
        bool ok = true;
        QStringList unknownKeys;
        QJsonObject suggestions;
        QString error;
    };

    /// Parses universal drafting scale representations ("1:100", "М 1:50", "1/100", "2:1", "100", 100, 0.01)
    /// into a scale denominator M where 1 mm on paper = M model units. Returns `fallback` on invalid input.
    static double parseUniversalScaleDenominator(const QJsonValue &val,
                                                 double fallback = 0.0,
                                                 bool *okOut = nullptr);

    /// Formats a positive scale denominator as a standard ratio label ("1:100", "2:1", "1:2.5").
    static QString formatUniversalScaleLabel(double denom);

    /// Normalizes common LLM argument mistakes (JSON-encoded strings for object/array, string numbers/booleans,
    /// and safe parameter name aliases like path->file_path, output_path->output_*, sheet_name->sheet, doc_id->plot_id).
    static QJsonObject normalizeToolArguments(const QString &toolName,
                                              const QJsonObject &rawArgs,
                                              QStringList *notesOut = nullptr,
                                              const QJsonObject &explicitSchemaProps = QJsonObject());

    /// Validates top-level argument keys against the tool's schema properties (ignoring internal '_' keys and run_id).
    /// Unknown keys produce an actionable self-correction error with Levenshtein suggestions.
    static AiUnknownArgsValidation validateTopLevelArguments(const QString &toolName,
                                                             const QJsonObject &normalizedArgs,
                                                             const QJsonObject &inputSchema = QJsonObject());

    /// Returns up to `maxSuggestions` closest registered tool names by edit distance + substring match.
    static QStringList suggestSimilarToolNames(const QString &unknownName, int maxSuggestions = 3);

    static QString toolScopeLabel(AiToolScope scope);
    static AiToolScope toolScopeFromInt(int value);

    /// Default caller/environment access policy applied by single-context executeTool/prepareBackgroundTool.
    void setDefaultAccessContext(const AiToolExecutionContext &ctx);
    AiToolExecutionContext defaultAccessContext() const;

    /// Evaluates tool registration, argument normalization, reserved-arg stripping,
    /// side-effect classification, and capability permissions before execution.
    AiToolAccessDecision evaluateToolAccess(const QString &toolName,
                                              const QJsonObject &rawArguments,
                                              const AiToolExecutionContext &ctx) const;
    AiToolAccessDecision evaluateToolAccess(const QString &toolName,
                                              const QJsonObject &rawArguments) const;

    /// True if the tool only reads data and does not mutate host DMS / files / external apps.
    bool isReadOnlyTool(const QString &toolName) const;
    /// Argument-aware read-only classification (distinguishes schedule reads vs writes, export flags, etc.).
    bool isReadOnlyToolCall(const QString &toolName, const QJsonObject &rawArguments) const;

    /// Executes a tool under default access context, explicit access context, or explicit trusted C++ context.
    /// Returns { "ok": true, "result": ... } or { "ok": false, "error": "..." }.
    QJsonObject executeTool(const QString &toolName, const QJsonObject &arguments);
    QJsonObject executeTool(const QString &toolName,
                            const QJsonObject &arguments,
                            const AiToolExecutionContext &ctx);
    QJsonObject executeTool(const QString &toolName,
                            const QJsonObject &arguments,
                            const AiRunContext &runCtx);
    QJsonObject executeToolTrusted(const QString &toolName, const QJsonObject &arguments);

    /// True if tool performs heavy local work (OCR, PDF render, DWG core/AutoCAD, Office COM/OOXML)
    /// and should run off the GUI thread using prepareBackgroundTool -> executeBackgroundTool -> finalizeBackgroundTool.
    static bool isHeavyBackgroundTool(const QString &toolName);
    bool prepareBackgroundTool(const QString &toolName,
                               const QJsonObject &arguments,
                               AiBackgroundToolTask &taskOut,
                               QString *errOut = nullptr);
    bool prepareBackgroundTool(const QString &toolName,
                               const QJsonObject &arguments,
                               const AiToolExecutionContext &ctx,
                               AiBackgroundToolTask &taskOut,
                               QString *errOut = nullptr,
                               AiToolAccessDecision *decisionOut = nullptr);
    bool prepareBackgroundTool(const QString &toolName,
                               const QJsonObject &arguments,
                               const AiRunContext &runCtx,
                               AiBackgroundToolTask &taskOut,
                               QString *errOut = nullptr,
                               AiToolAccessDecision *decisionOut = nullptr);
    static QJsonObject executeBackgroundTool(const QString &toolName, const QJsonObject &workerArgs);
    static QJsonObject executeBackgroundTool(const QString &toolName,
                                             const QJsonObject &workerArgs,
                                             const AiRunContext &runCtx);
    QJsonObject finalizeBackgroundTool(const AiBackgroundToolTask &task, const QJsonObject &workerResult);

    /// True if tool is a read-only DB query tool eligible to run on a host async DB worker thread.
    static bool isAsyncDbReadTool(const QString &toolName);
    QJsonObject prepareAsyncDbToolArgs(const QString &toolName, const QJsonObject &arguments) const;
    static QJsonObject executeAsyncDbReadTool(const QString &toolName, const QJsonObject &preparedArgs);

    /// Pure SQL read-only guard (SELECT / WITH ... SELECT only; blocks DDL/DML, comments bypass, locking, pg_*).
    static bool isSafeReadOnlySql(const QString &sql, QString *reasonOut = nullptr);

    /// True if `candidatePath` resolves (via canonicalFilePath, preventing '..' & symlink escapes)
    /// inside at least one of the user-attached `allowedFolderRoots`.
    static bool isPathInsideAllowedFolders(const QString &candidatePath, const QStringList &allowedFolderRoots);

    /// Read-only quick summary of an attached local folder (total files, extension counts, sample names).
    static QJsonObject inspectAttachedFolderSummary(const QString &folderPath, int maxSampleFiles = 12);
    static QJsonObject buildProjectTeamPlanJson(const QJsonObject &arguments);

    void setSchedulerManager(AiSchedulerManager *scheduler);
    AiSchedulerManager *schedulerManager();

    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);

private:
    QJsonObject executeToolInternal(const QString &toolName,
                                    const QJsonObject &arguments,
                                    const AiToolExecutionContext &ctx,
                                    bool bypassPolicyFloor);
    QJsonObject toolGetContext(const QJsonObject &args);
    QJsonObject toolGetDomainGuide(const QJsonObject &args);
    QJsonObject toolAskUserOptions(const QJsonObject &args);
    QJsonObject toolManageSchedule(const QJsonObject &args);
    QJsonObject toolListAttachedFolder(const QJsonObject &args);
    QJsonObject toolWriteWorkspaceFile(const QJsonObject &args, const AiToolExecutionContext &ctx);

    QPointer<AiSchedulerManager> mScheduler;
    QList<IAiToolProvider *> mExtraProviders;
    quint64 mInstanceProviderGen = 0;
    AiToolExecutionContext mDefaultAccessContext = AiToolExecutionContext::makeTrustedProgrammatic();
};

#endif // AIAGENTSERVICE_H
