#ifndef AITOOLACCESSPOLICY_H
#define AITOOLACCESSPOLICY_H

#include "AiCore_global.h"
#include "AiFileBoundaryPolicy.h"

#include <QFlags>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

/// Explicit side-effect flags for every AiCore and host-provider tool invocation.
/// Evaluated from both the tool descriptor and the normalized runtime arguments.
enum class AiToolEffect : quint32 {
    None                  = 0x000,
    ReadInput             = 0x001,
    CreateTempFile        = 0x002,
    ExportFile            = 0x004,
    MutateProject         = 0x008,
    ScheduleRead          = 0x010,
    ScheduleMutate        = 0x020,
    Network               = 0x040,
    ExternalProcess       = 0x080,
    ManagedLocalCad       = 0x100,
    LegacyArbitraryScript = 0x200,
    UiInteraction         = 0x400
};
Q_DECLARE_FLAGS(AiToolEffects, AiToolEffect)
Q_DECLARE_OPERATORS_FOR_FLAGS(AiToolEffects)

/// Caller/session execution profile determining which tool effects are allowed.
enum class AiToolAccessMode {
    TrustedProgrammatic = 0,
    InteractivePlanStaging,
    InteractiveAskBeforeWrite,
    InteractiveAutonomous,
    ReadOnly,
    LocalPilot,
    EvalSandbox,
    ExternalBridge
};

/// Runtime access capabilities and caller-owned reserved parameters for a tool invocation.
struct AICORE_EXPORT AiToolExecutionContext {
    AiToolAccessMode mode = AiToolAccessMode::TrustedProgrammatic;
    QString channel = QStringLiteral("programmatic");

    bool allowLocalExport = true;
    bool allowNetwork = true;
    bool allowExternalProcesses = true;
    bool allowManagedLocalCad = true;
    bool allowScheduleRead = true;
    bool allowScheduleMutate = true;
    bool allowProjectMutate = true;
    bool allowTempFiles = true;
    bool allowBridgeWrites = false;
    bool isTrustedCaller = true;
    bool allowLegacyHiddenTools = false;
    bool enforceChannelAllowlist = false;

    // Caller-owned reserved fields (never accepted from untrusted agent JSON arguments).
    QStringList trustedAllowedFolders;
    bool forceNoDbUpload = false;
    bool forceSandboxTempOnly = false;
    QString continuedFromDraft;
    QString sessionSpillDir;
    AiFileBoundaryContext fileBoundary;

    static AiToolExecutionContext makeTrustedProgrammatic(
        const QString &channel = QStringLiteral("programmatic"));
    static AiToolExecutionContext makeReadOnly(
        const QString &channel = QStringLiteral("readonly"),
        bool allowLocalExport = false);
    static AiToolExecutionContext makeLocalPilot(
        const QString &channel = QStringLiteral("local_pilot"),
        bool allowLocalExport = false,
        bool allowScheduleRead = true);
    static AiToolExecutionContext makeEvalSandbox(
        const QString &channel = QStringLiteral("eval"));
    static AiToolExecutionContext makeExternalBridge(
        bool allowWrites,
        const QString &channel = QStringLiteral("bridge"));
    static AiToolExecutionContext makeInteractiveChat(
        int executionModeInt,
        const QStringList &attachedFolders,
        bool allowNetwork);
    static AiToolExecutionContext makeApprovedPlanAction(
        const QStringList &attachedFolders,
        bool allowNetwork);

    /// Returns the stricter intersection between `this` and `policyFloor`.
    AiToolExecutionContext intersectWith(const AiToolExecutionContext &policyFloor) const;
};

/// Static descriptor table entry for built-in and legacy tools.
struct AICORE_EXPORT AiToolDescriptor {
    QString name;
    QString category;
    AiToolEffects baseEffects = AiToolEffect::None;
    bool hiddenLegacy = false;
    bool readOnlyByDefault = false;
    QString summary;
};

/// Result of evaluating tool access before any execution or side effect occurs.
struct AICORE_EXPORT AiToolAccessDecision {
    bool allowed = false;
    QString denialCode;
    QString denialReason;
    QString toolName;
    bool registered = false;
    bool hiddenLegacy = false;
    AiToolEffects effects = AiToolEffect::None;
    QJsonObject normalizedArgs;
    QJsonObject effectiveArgs;
    QStringList strippedReservedKeys;
    QString accessModeName;

    bool isEffectivelyReadOnly() const;
};

/// Unified capability & side-effect policy enforced across direct calls,
/// background workers, named-pipe bridge, Eval sandbox, and chat UI.
class AICORE_EXPORT AiToolAccessPolicy
{
public:
    static const QList<AiToolDescriptor> &coreToolDescriptors();
    static bool hasCoreDescriptor(const QString &toolName);
    static AiToolDescriptor descriptorForTool(const QString &toolName,
                                                const QJsonArray &registeredToolDefs = QJsonArray());

    static QString normalizeScheduleAction(const QString &rawAction,
                                           bool *isValidOut = nullptr,
                                           bool *implicitEnableSetOut = nullptr,
                                           bool *implicitEnableValOut = nullptr);

    static QJsonObject stripReservedServiceArgs(const QJsonObject &rawArgs,
                                                QStringList *strippedKeysOut = nullptr);

    static QStringList effectNames(AiToolEffects effects);
    static QString accessModeName(AiToolAccessMode mode);
    static const QStringList &knownChannels();
    static bool isKnownChannel(const QString &channel);

    static AiToolEffects evaluateEffects(const QString &toolName,
                                         const QJsonObject &normalizedArgs,
                                         const QJsonArray &registeredToolDefs = QJsonArray());

    /// True for a call that runs a script written by the model. The chat asks the user before each one.
    static bool runsArbitraryCode(const QString &toolName, const QJsonObject &normalizedArgs);

    static AiToolAccessDecision evaluate(const QString &toolName,
                                         const QJsonObject &rawArgs,
                                         const AiToolExecutionContext &ctx,
                                         const QJsonArray &registeredToolDefs);

    static QJsonObject makeDeniedResponse(const AiToolAccessDecision &decision);
};

#endif // AITOOLACCESSPOLICY_H
