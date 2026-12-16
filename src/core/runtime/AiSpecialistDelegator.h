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
#include <memory>

enum class AiSpecialistRole {
    DrawingAnalyst = 0,
    SpecAnalyst,
    VerificationAuditor
};

/// Bounded read-only sub-task delegated to a domain specialist (AG11).
struct AICORE_EXPORT AiSpecialistTaskRequest {
    AiSpecialistRole role = AiSpecialistRole::DrawingAnalyst;
    QString prompt;
    QList<AiDocumentRef> allowedDocRefs;
    AiExecutionBudget budgetSlice;
    int delegationDepth = 0; // Parent depth is 0; >= 1 triggers recursive_delegation_forbidden
};

/// Structured read-only proposal returned to the lead coordinator (never executes writes directly) (AG11).
struct AICORE_EXPORT AiSpecialistProposal {
    AiSpecialistRole role = AiSpecialistRole::DrawingAnalyst;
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
    int blockedWriteAttempts = 0;
    QStringList blockedTools;
    QStringList allowedDocIdsPassed;

    static QString roleToString(AiSpecialistRole r);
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
/// accounting, minimal document refs, and recursion depth limits (AG11).
class AICORE_EXPORT AiSpecialistDelegator
{
public:
    AiSpecialistProposal runSpecialist(const AiSpecialistTaskRequest &request,
                                       AiExecutionBudget &parentBudgetInOut,
                                       AiAgentService *toolService,
                                       const std::shared_ptr<IAiModelTransport> &transport) const;

    static AiSpecialistComparison compareSingleVsSpecialist(int singleFindings,
                                                            int singleEvidence,
                                                            double singleCostUsd,
                                                            const QList<AiSpecialistProposal> &proposals);
};

#endif // AISPECIALISTDELEGATOR_H
