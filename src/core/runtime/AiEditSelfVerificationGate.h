#ifndef AIEDITSELFVERIFICATIONGATE_H
#define AIEDITSELFVERIFICATIONGATE_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <functional>

/// Explicit delivery status distinguishing text answers, drafts, partial/waiting runs,
/// verified deliveries, and errors (P0.2).
enum class AiRunDeliveryStatus {
    Answer = 0,
    Draft,
    PartialResult,
    Waiting,
    VerifiedDelivery,
    Error
};

AICORE_EXPORT QString aiRunDeliveryStatusToString(AiRunDeliveryStatus status);

/// Specification for mandatory domain verification of an edit before proposing it to the user (AG10).
struct AICORE_EXPORT AiEditVerificationSpec {
    QString domain; // "docx" | "dwg"
    QString beforeFilePath;
    QString afterFilePath;
    bool expectedSha256Changed = true;
    int reportedChangeCount = 1;
    QStringList expectedTextFragments;
    QStringList expectedLayersOrHandles;
    bool domainCheckIncomplete = false;
};

/// Result of post-edit verification; non-passing results prevent the agent from claiming success (AG10).
struct AICORE_EXPORT AiEditVerificationOutcome {
    bool passed = false;
    QString status = QStringLiteral("rejected_corrupt_output"); // "verified" | "rejected_zero_effect" | "rejected_invalid_address" | "rejected_corrupt_output" | "clarification_required"
    QStringList verifiedChecks;
    QStringList failedChecks;
    QString clarificationPrompt;
    QString beforeSha256;
    QString afterSha256;

    QJsonObject toJson() const;
    static AiEditVerificationOutcome fromJson(const QJsonObject &obj);
};

/// Per-target verification record bound to a specific content revision (SHA-256).
struct AICORE_EXPORT AiTargetVerificationRecord {
    QString targetKey;
    QString beforeRevision;
    QString revision;
    QString toolName;
    AiEditVerificationOutcome outcome;
    bool fileExistsAndHashed = false;
    bool effectiveEditConfirmed = false;
    bool domainValidatorPassed = false;
    bool published = false;
    bool stale = false;
    QString staleReason;
    qint64 checkedAtUtcMs = 0;

    QJsonObject toJson() const;
    static AiTargetVerificationRecord fromJson(const QJsonObject &obj);
};

/// Tracks verification outcomes per target and revision so a later successful edit on B
/// never overwrites an unresolved failure on A, and detects stale derived outputs (e.g. PDF older than DWG).
class AICORE_EXPORT AiTargetVerificationLedger
{
public:
    static QString normalizeTargetKey(const QString &rawTarget);

    void clear();
    void recordAssessment(const AiTargetVerificationRecord &record);
    void recordVerification(const QString &targetKey,
                            const QString &revision,
                            const QString &toolName,
                            const AiEditVerificationOutcome &outcome,
                            qint64 checkedAtUtcMs = 0);
    void recordToolFailure(const QString &targetKey,
                           const QString &toolName,
                           const QString &errorCode,
                           const QString &errorDetail,
                           qint64 checkedAtUtcMs = 0);
    void registerDependency(const QString &derivedTargetKey,
                            const QString &upstreamTargetKey);
    void clearDependenciesFor(const QString &derivedTargetKey);
    /// Classifies tool inputs for a newly written target:
    /// - Single-source same-format copy-on-write evolution (e.g. A.dwg -> A_geom_1.dwg) records lineage
    ///   supersession and heals any prior non-destructive failed mutation attempt on A.dwg.
    /// - Cross-format projection or multi-source assembly (e.g. A.dwg -> A.pdf, [p1.pdf, p2.pdf] -> booklet.pdf)
    ///   replaces A.pdf's current-revision dependencies so rebuilding A.pdf drops obsolete upstream bindings.
    void recordArtifactInputs(const QString &targetKey,
                              const QStringList &inputTargetKeys,
                              bool isMultiSourceAssembly = false);
    void markStale(const QString &targetKey, const QString &reason);
    void refreshStaleness();

    bool isEmpty() const;
    bool hasAnyFailure() const;
    bool hasAnyStale() const;
    bool hasAnyVerified() const;
    bool hasAnyUnverifiedDiskOutput() const;
    bool hasClarificationRequired() const;
    QString firstClarificationPrompt() const;
    QList<AiTargetVerificationRecord> failedRecords() const;
    QList<AiTargetVerificationRecord> staleRecords() const;
    QList<AiTargetVerificationRecord> allRecords() const;
    QList<AiTargetVerificationRecord> supersededFailures() const { return mSupersededFailures; }
    int healSupersededFailuresForTool(const QString &toolName, const QString &verifiedTargetKey);

    /// After a success of @p toolName forgets its failures on files that never existed: the model had a wrong path.
    /// A file that the user named in @p userRequest stays in the list.
    int healWrongPathFailures(const QString &toolName, const QString &verifiedTargetKey, const QString &userRequest);
    const AiTargetVerificationRecord *findLatest(const QString &targetKey) const;

    static AiRunDeliveryStatus classifyDeliveryStatus(const AiTargetVerificationLedger &ledger,
                                                      bool hasFinalAnswerText,
                                                      bool isWaitingForUser,
                                                      bool hasStagedUnappliedDraft,
                                                      bool hadAnyMutationAttempt,
                                                      bool hadFatalError,
                                                      QString *reasonOut = nullptr);

    QJsonObject toJson() const;
    static AiTargetVerificationLedger fromJson(const QJsonObject &obj);

private:
    QMap<QString, AiTargetVerificationRecord> mByTarget;
    QMap<QString, AiTargetVerificationRecord> mLastVerifiedByTarget;
    QList<AiTargetVerificationRecord> mSupersededFailures;
    QMap<QString, QStringList> mDependencies;
    QMap<QString, QString> mUpstreamShaAtBind;
    QMap<QString, qint64> mDerivedMtimeAtBind;
    QMap<QString, qint64> mDerivedBindSeq;
    QMap<QString, QString> mSupersededBySuccessor;
    QMap<QString, qint64> mSuccessorCreatedSeq;
    qint64 mMutationSeq = 0;
};

/// Mandatory post-edit verification gate enforcing real SHA-256 and domain inspection
/// checks on DOCX and DWG outputs before completion can be reported (AG10).
class AICORE_EXPORT AiEditSelfVerificationGate
{
public:
    using ExternalGateFn = std::function<AiEditVerificationOutcome(
        const QString &toolName,
        const QJsonObject &normArgs,
        const QJsonObject &rawToolResult)>;

    static AiEditVerificationOutcome verifyEdit(const AiEditVerificationSpec &spec);
    static QString computeFileSha256Hex(const QString &filePath);

    /// Detects explicit no-op indicators or contradictory flags (e.g. edited=true + no_effective_changes=true
    /// or edited=true + replacements_applied=0).
    static bool hasNoEffectiveChangesOrConflict(const QString &toolName,
                                                const QJsonObject &normArgs,
                                                const QJsonObject &resObj,
                                                QString *statusOut = nullptr,
                                                QString *detailOut = nullptr);

    static QString extractTargetPathForTool(const QString &toolName,
                                            const QString &callId,
                                            const QJsonObject &normArgs,
                                            const QJsonObject &rawToolResult);

    static QStringList extractUpstreamDependencyPaths(const QString &targetKey,
                                                      const QJsonObject &normArgs,
                                                      bool *isCollectionAssemblyOut = nullptr);

    /// Unified per-target/revision delivery assessment shared by UI, Core, and Eval.
    /// Separates file existence & hash, effective edit confirmation, domain validation, and publication.
    static AiTargetVerificationRecord assessMutatingToolResult(
        const QString &toolName,
        const QString &callId,
        const QJsonObject &normArgs,
        const QJsonObject &rawToolResult,
        const QString &beforeTargetSha256,
        bool wasStaged,
        const ExternalGateFn &externalGate = {},
        qint64 checkedAtUtcMs = 0);
};

#endif // AIEDITSELFVERIFICATIONGATE_H
