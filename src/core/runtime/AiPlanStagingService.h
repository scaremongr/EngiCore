#ifndef AIPLANSTAGINGSERVICE_H
#define AIPLANSTAGINGSERVICE_H

#include "AiCore_global.h"
#include "AiHostRevisionCoordinator.h"
#include "AiToolAccessPolicy.h"
#include "artifacts/AiDraftTransaction.h"
#include "contracts/AiCoreContracts.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>

enum class AiStagedActionStatus {
    Pending = 0,
    Approved,
    Rejected,
    Applied,
    ConflictStale,
    ReconciliationRequired,
    Blocked
};

/// Single staged write/mutation action held in core Plan Mode prior to approval & publish (AG05).
struct AICORE_EXPORT AiStagedPlanAction {
    QString actionId;
    QString toolName;
    QJsonObject arguments;
    AiDocumentRef baseRef;
    QString draftTxId;
    QString verifiedDraftSha256;
    AiToolEffects effects = AiToolEffect::None;
    QStringList blockReasons;
    bool approved = false;
    bool rejected = false;
    bool applied = false;
    QString receiptId;
    AiStagedActionStatus status = AiStagedActionStatus::Pending;

    QJsonObject toJson() const;
};

/// Immutable snapshot of a staged plan showing aggregate effects, base refs, verified drafts,
/// block reasons, and approval version (AG05).
struct AICORE_EXPORT AiStagedPlanSnapshot {
    QString planId;
    QString runId;
    quint64 approvalVersion = 1;
    QList<AiStagedPlanAction> actions;
    AiToolEffects totalEffects = AiToolEffect::None;
    QList<AiDocumentRef> baseRefs;
    QStringList verifiedDraftSha256s;
    QStringList blockReasons;
    bool requiresReapproval = false;

    static QString effectsToSummaryString(AiToolEffects fx);
    QJsonObject toJson() const;
};

/// Result of publishing approved actions from core Plan Mode (AG05).
struct AICORE_EXPORT AiPlanPublishOutcome {
    bool ok = false;
    QString finalStateLabel = QStringLiteral("completed"); // "completed" | "rejected" | "stale" | "reconciliation_required" | "waiting_approval"
    QStringList appliedActionIds;
    QStringList skippedActionIds;
    bool deduplicatedReplay = false;
    bool conflictStale = false;
    bool reconciliationRequired = false;
    QString denialCode;
    QString error;
    QHash<QString, QString> receiptsByActionId;

    QJsonObject toJson() const;
};

/// Core-owned Plan Mode staging, partial approval, quick-edit invalidation,
/// R18 revision conflict detection, idempotent publish, and lost-receipt recovery (AG05).
/// Zero QtWidgets dependencies. Closing a UI pane NEVER triggers publish.
class AICORE_EXPORT AiPlanStagingService
{
public:
    using RevisionCheckFn = std::function<bool(const AiStagedPlanAction &action, QString *conflictReasonOut)>;
    using ApplyActionFn = std::function<bool(const AiStagedPlanAction &action,
                                             QString *receiptIdOut,
                                             bool *outcomeUnknownOut,
                                             QString *errOut)>;

    AiStagedPlanSnapshot stageActions(const QString &runId, const QList<AiStagedPlanAction> &actions);
    bool hasPlan(const QString &planId) const;
    AiStagedPlanSnapshot snapshot(const QString &planId) const;

    /// Edits an action in-place (quick edit), clearing prior approvals and bumping `approvalVersion`
    /// so any previous approval token becomes stale and explicit re-approval is required.
    bool applyQuickEdit(const QString &planId,
                        const QString &actionId,
                        const QJsonObject &editedArgs,
                        const QString &editedVerifiedDraftSha256 = QString(),
                        QString *errOut = nullptr);

    /// Records full, partial, or rejected decisions against `expectedApprovalVersion`.
    bool decideActions(const QString &planId,
                       quint64 expectedApprovalVersion,
                       const QStringList &approvedActionIds,
                       const QStringList &rejectedActionIds,
                       QString *errOut = nullptr);

    /// Publishes approved actions using R18 base-revision checks and idempotency keys.
    AiPlanPublishOutcome publishApproved(const QString &planId,
                                         quint64 expectedApprovalVersion,
                                         const QString &idempotencyKey,
                                         const RevisionCheckFn &revisionCheckFn,
                                         const ApplyActionFn &applyFn);

private:
    void recomputeAggregates(AiStagedPlanSnapshot &plan);

    QHash<QString, AiStagedPlanSnapshot> mPlans;
    QHash<QString, AiPlanPublishOutcome> mIdempotencyCache;
    int mNextPlanSeq = 1;
};

#endif // AIPLANSTAGINGSERVICE_H
