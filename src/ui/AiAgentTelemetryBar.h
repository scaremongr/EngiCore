#ifndef AIAGENTTELEMETRYBAR_H
#define AIAGENTTELEMETRYBAR_H

#include "AiCoreUi_global.h"
#include "runtime/AiContextBudgetManager.h"

#include <QFrame>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

class QLabel;
class QPushButton;
class QPlainTextEdit;

/// Compact, theme-aware session diagnostics strip (hidden by default; auto-revealed when actionable,
/// or toggled explicitly via the chat overflow menu "Панель диагностики ИИ"):
/// - Context window usage & one-click compaction
/// - Active multi-step plan progress (shown only when a plan exists)
/// - Parallel background read batches (shown only after a batch runs)
/// - Specialist team runs (shown only when active or completed)
class AICOREUI_EXPORT AiAgentTelemetryBar : public QFrame
{
    Q_OBJECT
public:
    explicit AiAgentTelemetryBar(QWidget *parent = nullptr);

    void updateContextBudget(const AiMeasuredContextBudget &budget);
    void recordCompaction(int tokensBefore, int tokensAfter, int removedMessages);
    void updateDependencyPlan(const QJsonObject &planJson,
                              const QString &replanTarget = QString(),
                              const QStringList &invalidatedSteps = QStringList());
    void updateParallelBatchStarted(int batchSize, int maxConcurrency, int cadTasks);
    void updateParallelBatchCompleted(int batchSize,
                                      int succeeded,
                                      int failed,
                                      int distinctThreads,
                                      qint64 durationMs);
    void updateSpecialistStarted(const QString &role, const QString &promptPreview);
    void updateSpecialistCompleted(const QJsonObject &proposalJson);
    void updateRunnerState(const QString &stateLabel, bool coreRunnerActive);
    void applyTheme(bool dark);
    void resetForNewSession();

    void setUserPinnedVisible(bool pinned);
    bool isUserPinnedVisible() const { return mUserPinnedVisible; }
    bool hasActionableActivity() const;

    void setDetailsExpanded(bool expanded);
    bool isDetailsExpanded() const { return mDetailsExpanded; }

    QString contextBudgetText() const;
    QString dagPlanText() const;
    QString parallelText() const;
    QString specialistText() const;
    QString runnerStateText() const;
    QString detailsSummaryText() const;

    int compactionCount() const { return mCompactionCount; }
    int replanCount() const { return mReplanCount; }
    int parallelBatchCount() const { return mParallelBatchCount; }
    int specialistCallCount() const { return mSpecialistRecords.size(); }

signals:
    void compactRequested();

private:
    void buildUi();
    void toggleDetails();
    void refreshLabels();
    void rebuildDetailsText();
    void updateAutoVisibility();

    bool mDarkTheme = false;
    bool mUserPinnedVisible = false;
    bool mDetailsExpanded = false;
    bool mCoreRunnerActive = true;
    QString mRunnerStateLabel = QStringLiteral("Готов");

    AiMeasuredContextBudget mBudget;
    bool mHasBudget = false;
    int mCompactionCount = 0;
    int mLastCompactionBefore = 0;
    int mLastCompactionAfter = 0;
    int mLastCompactionRemoved = 0;

    QJsonObject mPlanJson;
    int mReplanCount = 0;
    QString mLastReplanTarget;
    QStringList mLastInvalidatedSteps;

    bool mParallelRunning = false;
    int mParallelBatchCount = 0;
    int mLastBatchSize = 0;
    int mLastBatchConcurrency = 0;
    int mLastBatchCadTasks = 0;
    int mLastBatchSucceeded = 0;
    int mLastBatchFailed = 0;
    int mLastBatchThreads = 0;
    qint64 mLastBatchDurationMs = 0;

    bool mSpecialistRunning = false;
    QString mActiveSpecialistRole;
    QString mActiveSpecialistPrompt;
    QJsonArray mSpecialistRecords;

    QPushButton *mContextBudgetBtn = nullptr;
    QPushButton *mDagPlanBtn = nullptr;
    QPushButton *mParallelBtn = nullptr;
    QPushButton *mSpecialistBtn = nullptr;
    QLabel *mRunnerStateBadge = nullptr;
    QPushButton *mExpandBtn = nullptr;

    QFrame *mDetailsFrame = nullptr;
    QPlainTextEdit *mDetailsView = nullptr;
    QPushButton *mCompactNowBtn = nullptr;
};

#endif // AIAGENTTELEMETRYBAR_H
