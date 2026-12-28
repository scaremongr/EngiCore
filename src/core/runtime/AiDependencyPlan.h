#ifndef AIDEPENDENCYPLAN_H
#define AIDEPENDENCYPLAN_H

#include "AiCore_global.h"
#include "contracts/AiCoreContracts.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

enum class AiPlanStepStatus {
    Pending = 0,
    Running,
    Done,
    Failed,
    Invalidated,
    Skipped
};

/// Single step in an explicit DAG dependency plan with completion conditions (AG07).
struct AICORE_EXPORT AiPlanStep {
    QString stepId;
    QString title;
    QStringList dependsOn;
    QString targetKey;
    QString completionCondition;
    AiDocumentRef boundDocumentRef;
    AiPlanStepStatus status = AiPlanStepStatus::Pending;
    QString resultSummary;
    QString error;

    QJsonObject toJson() const;
    static QString statusToString(AiPlanStepStatus s);
};

/// Explicit DAG plan supporting topological scheduling and selective branch replanning (AG07).
class AICORE_EXPORT AiDependencyPlan
{
public:
    void addStep(const AiPlanStep &step);
    bool hasStep(const QString &stepId) const;
    AiPlanStep step(const QString &stepId) const;
    QList<AiPlanStep> steps() const { return mSteps; }

    QList<AiPlanStep> readySteps() const;
    bool markStepDone(const QString &stepId, const QString &resultSummary = QString());
    bool markStepFailed(const QString &stepId, const QString &error);

    /// Invalidates ONLY steps matching `targetKey` and their transitive downstream dependents,
    /// leaving independent completed branches untouched. Returns invalidated step IDs.
    QStringList invalidateAndReplanTarget(const QString &targetKey,
                                            const AiDocumentRef *updatedDocRef = nullptr);

    int completedCount() const;
    int incompleteCount() const;
    QJsonObject toJson() const;

private:
    int indexOfStep(const QString &stepId) const;

    QList<AiPlanStep> mSteps;
};

/// Explicit execution resource budget preventing runaway requests, tool calls, tokens, and USD cost (AG07).
struct AICORE_EXPORT AiExecutionBudget {
    int maxModelRequests = 0; // <= 0 = unlimited (governed by AiAgentRunnerConfig::maxSteps)
    int maxToolCalls = 0;
    int maxTotalTokens = 0;
    double maxCostUsd = 0.0;

    int usedModelRequests = 0;
    int usedToolCalls = 0;
    int usedTotalTokens = 0;
    double usedCostUsd = 0.0;

    void recordModelUsage(int promptTokens, int completionTokens, double costUsd);
    void recordToolCall();
    bool isExhausted(QString *reasonOut = nullptr) const;
    QJsonObject toJson() const;

    /// Builds a structured incomplete report summarizing partial progress and exhaustion cause.
    QJsonObject buildIncompleteReport(const AiDependencyPlan *plan, const QString &reason) const;
};

/// Result of per-target cycle / alternating A-B-A-B loop inspection (AG07).
struct AICORE_EXPORT AiCycleGuardDecision {
    bool blocked = false;
    bool isAlternatingAbab = false;
    QString denialCode; // "abab_cycle_detected" | "repeat_error_loop" | "zero_effect_loop" | "repeat_same_call"
    QString reason;
};

/// Detects repeated errors, zero-effect loops, and alternating cross-tool A-B-A-B cycles
/// per target, while allowing valid retries once input arguments genuinely change (AG07).
class AICORE_EXPORT AiCycleAndNoOpGuard
{
public:
    AiCycleGuardDecision checkBeforeExecute(const QString &toolName,
                                            const QJsonObject &normalizedArgs,
                                            const QString &targetKey = QString());

    void recordResult(const QString &toolName,
                      const QJsonObject &normalizedArgs,
                      const QJsonObject &toolResult,
                      const QString &targetKey = QString());

    void reset();

private:
    struct HistoryEntry {
        QString toolName;
        QString canonicalArgs;
        QString signature;
        bool ok = false;
        bool zeroEffect = false;
    };

    static QString extractTargetKey(const QJsonObject &args, const QString &explicitTargetKey);
    static bool isZeroEffectResult(const QString &toolName, const QJsonObject &res);

    /// The same call that succeeded again and again and brought nothing new.
    struct SameSuccess {
        int count = 0;
        QByteArray result;
    };

    QHash<QString, QList<HistoryEntry>> mTargetHistory;
    QHash<QString, SameSuccess> mSameSuccess; // by signature, since the last write of another call
};

#endif // AIDEPENDENCYPLAN_H
