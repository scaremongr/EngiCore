#ifndef AISPECIALISTDELEGATOR_H
#define AISPECIALISTDELEGATOR_H

#include "AiCore_global.h"
#include "contracts/AiCoreContracts.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiDependencyPlan.h"
#include "runtime/AiModelTransport.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>
#include <memory>

enum class AiSpecialistRole {
    DrawingAnalyst = 0,
    SpecAnalyst,
    VerificationAuditor,
    DisciplineAr,
    DisciplineKr,
    DisciplineMep,
    NormController
};

/// Bounded sub-task delegated to a domain specialist or domain-neutral engineering sub-agent (AG11 / ORCH02 / W3-06).
struct AICORE_EXPORT AiSpecialistTaskRequest {
    AiSpecialistRole role = AiSpecialistRole::DrawingAnalyst;
    QString prompt;
    QList<AiDocumentRef> allowedDocRefs;
    AiExecutionBudget budgetSlice;
    int delegationDepth = 0; // Parent depth is 0; >= 1 triggers recursive_delegation_forbidden
    QString sharedTwinDigestMarkdown;
    QStringList allowedToolGroups;
    QStringList allowedReadRoots;
    AiProviderProfile profile;
    int contextWindowTokens = 32768;
    std::shared_ptr<std::atomic_bool> cancelToken;
    // W3-06 domain-neutral writing sub-agent extensions (defaults preserve AG11/ORCH02 read-only invariants)
    bool allowWrites = false;
    bool domainNeutral = false;
    QString taskTitle;
    QStringList allowedWriteRoots;
    QString workspaceOutputRoot;
    bool hasParentAccessContext = false;
    AiToolExecutionContext parentAccessContext;
    AiWorkspaceOverlay *workspaceOverlay = nullptr;
    int maxStepsOverride = 0;
    /// The parent's interceptor (plan staging, confirmation, undo journal) also applies to the sub-agent.
    AiAgentRunnerDeps::ToolInterceptFn toolInterceptor;
    bool toolInterceptorOnlyForWrites = false;
    std::function<void(const QString &, const QJsonObject &, const QJsonObject &)> toolObserver;
};

/// Structured proposal / artifact report returned to the lead coordinator (AG11 / ORCH02 / W3-06).
struct AICORE_EXPORT AiSpecialistProposal {
    AiSpecialistRole role = AiSpecialistRole::DrawingAnalyst;
    QString disciplineCode;
    bool ok = false;
    bool denied = false;
    QString denialCode;
    QString error;
    QString summary;
    QJsonArray proposedActions;
    QList<AiDocumentLocator> evidenceRefs;
    int findingsCount = 0;
    int usedRequests = 0;
    int usedToolCalls = 0;
    int usedTokens = 0;
    double usedCostUsd = 0.0;
    int measuredContextTokens = 0;
    int isolatedMessageCount = 0;
    int blockedWriteAttempts = 0;
    QStringList blockedTools;
    QStringList allowedDocIdsPassed;
    bool writesAllowed = false;
    QStringList producedArtifacts;

    static QString roleToString(AiSpecialistRole r);
    static QString roleDisplayName(AiSpecialistRole r);
    static bool roleFromString(const QString &str, AiSpecialistRole *outRole);
    QJsonObject toJson() const;
};

/// Decomposed per-discipline task specification in GIP Project Team mode (ORCH02).
struct AICORE_EXPORT AiProjectTeamTaskSpec {
    QString taskId;
    AiSpecialistRole role = AiSpecialistRole::DisciplineAr;
    QString disciplineCode;
    QString title;
    QString prompt;
    QList<AiDocumentRef> docRefs;
    QStringList toolGroups;
    QStringList dependsOnTaskIds;

    QJsonObject toJson() const;
};

/// Input configuration for Project Team GIP multi-discipline orchestration over project_twin.json (ORCH02).
struct AICORE_EXPORT AiProjectTeamRequest {
    QString userGoal;
    QString twinFilePath;
    QString projectFolderPath;
    QJsonObject inlineTwinJson;
    QList<AiSpecialistRole> disciplines; // Empty => default 4: DisciplineAr, DisciplineKr, DisciplineMep, NormController
    AiExecutionBudget totalBudget;
    AiExecutionBudget perSpecialistBudget;
    int twinDigestMaxTokens = 1200;
    int perSpecialistContextWindowTokens = 32768;
    int delegationDepth = 0;
    AiProviderProfile profile;
    std::shared_ptr<std::atomic_bool> cancelToken;
};

/// Optional live progress callbacks fired as the GIP coordinator decomposes and runs disciplines (ORCH02).
struct AICORE_EXPORT AiProjectTeamCallbacks {
    std::function<void(const QList<AiProjectTeamTaskSpec> &plan, const QString &irSha256)> onPlanReady;
    std::function<void(const AiProjectTeamTaskSpec &task, int index, int total)> onSpecialistStarted;
    std::function<void(const AiProjectTeamTaskSpec &task, const AiSpecialistProposal &proposal, int index, int total)> onSpecialistCompleted;
};

/// Consolidated GIP report assembled from isolated read-only discipline specialists (ORCH02).
struct AICORE_EXPORT AiProjectTeamReport {
    bool ok = false;
    bool partial = false;
    bool cancelled = false;
    QString error;
    QString userGoal;
    QString twinFilePath;
    QString projectRootDir;
    QString twinIrSha256;
    QString projectCode;
    QString projectName;
    QString twinDigestMarkdown;
    int twinDigestTokens = 0;
    bool twinInSync = false;
    int twinStaleArtifactsCount = 0;
    QList<AiProjectTeamTaskSpec> plan;
    QList<AiSpecialistProposal> proposals;
    int completedDisciplines = 0;
    int failedDisciplines = 0;
    int totalFindings = 0;
    int totalBlockedWriteAttempts = 0;
    AiExecutionBudget budgetAfter;
    QString finalSummaryMarkdown;
    QJsonArray consolidatedActions;

    QJsonObject toJson() const;
};

/// Measurable benchmark comparing a single generalist runner against read-only specialist delegation (AG11).
struct AICORE_EXPORT AiSpecialistComparison {
    int singleFindings = 0;
    int specialistFindings = 0;
    int singleEvidence = 0;
    int specialistEvidence = 0;
    double singleCostUsd = 0.0;
    double specialistTotalCostUsd = 0.0;
    int improvementDelta = 0;
    int evidenceGain = 0;
    bool recommendEnable = false;
    QString rationale;

    QJsonObject toJson() const;
};

/// Executes specialized read-only sub-runners under strict privilege narrowing, shared budget
/// accounting, minimal document refs, and recursion depth limits (AG11 / ORCH02).
class AICORE_EXPORT AiSpecialistDelegator
{
public:
    using SpecialistTransportFactory =
        std::function<std::shared_ptr<IAiModelTransport>(AiSpecialistRole role, const AiProjectTeamTaskSpec &task)>;

    AiSpecialistProposal runSpecialist(const AiSpecialistTaskRequest &request,
                                       AiExecutionBudget &parentBudgetInOut,
                                       AiAgentService *toolService,
                                       const std::shared_ptr<IAiModelTransport> &transport) const;

    static bool decomposeProjectTeamPlan(const AiProjectTeamRequest &request,
                                         QList<AiProjectTeamTaskSpec> &planOut,
                                         AiProjectTeamReport *metaOut = nullptr,
                                         QString *errOut = nullptr);

    AiProjectTeamReport runProjectTeam(const AiProjectTeamRequest &request,
                                       AiAgentService *toolService,
                                       const std::shared_ptr<IAiModelTransport> &sharedTransport,
                                       const SpecialistTransportFactory &transportFactory = nullptr,
                                       const AiProjectTeamCallbacks &callbacks = AiProjectTeamCallbacks()) const;

    static AiSpecialistComparison compareSingleVsSpecialist(int singleFindings,
                                                            int singleEvidence,
                                                            double singleCostUsd,
                                                            const QList<AiSpecialistProposal> &proposals);
};

#endif // AISPECIALISTDELEGATOR_H
