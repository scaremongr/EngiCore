#ifndef AIQUALITYOBSERVER_H
#define AIQUALITYOBSERVER_H

#include "AiCoreUi_global.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiQualityBar.h"
#include "AiSessionDeliverables.h"
#include "AiTranscriptRenderer.h"
#include "runtime/AiEditSelfVerificationGate.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>

class AiAgentRunner;

/// Read-only snapshot of a completed chat turn passed to the isolated W7/W8 observer.
/// Core chat & agent execution remain completely decoupled from W7/W8 telemetry internals.
struct AiQualityObservedTurn {
    AiRunDeliveryStatus deliveryStatus = AiRunDeliveryStatus::Answer;
    bool runnerActive = true;
    AiProviderProfile profile;
    AiExecutionMode executionMode = AiExecutionMode::PlanStaging;
    AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto;
    int projectId = 0;
    QString sessionId;
    bool sessionHasConfidentialRecord = false;
    bool hasStagedActions = false;
    const AiTargetVerificationLedger *verificationLedger = nullptr;
    const QList<AiToolLogEntry> *toolLogs = nullptr;
    const QJsonArray *messages = nullptr;
    const AiSessionDeliverables *deliverables = nullptr;
    const AiPrivacyConfig *privacyConfig = nullptr;
    AiDlpVault *dlpVault = nullptr;
    const AiAgentRunner *coreRunner = nullptr;
    int lastPromptTokens = 0;
    int lastCompletionTokens = 0;
    QString terminalState;
    QString terminalError;
};

/// Isolated W7/W8 Product Quality & Turn Telemetry Observer.
/// Does zero work when quality monitoring is disabled (`isCollectionActive() == false`),
/// keeps all W7/W8 correlation, DLP masking, and plan-fate tracking out of working chat code,
/// and supports both interactive ratings and 100% silent background collection.
class AICOREUI_EXPORT AiQualityObserver final : public QObject
{
    Q_OBJECT
public:
    explicit AiQualityObserver(AiQualityBar *bar, QObject *parent = nullptr);

    /// True only when an opted-in AiQualitySink or local pilot directory is active.
    bool isCollectionActive() const;

    void setPilotDirectory(const QString &path);
    void setUserPromptVisible(bool visible);
    bool isUserPromptVisible() const;

    /// Lifecycle notifications from AiChatSessionPane (all O(1) no-ops when inactive).
    void onTurnStarted();
    void onFirstTokenOrChunk();
    void onTurnFinished(const AiQualityObservedTurn &turn);

    /// Passive engineering outcome notifications (Block C — zero extra UI clicks).
    void onPlanApproved();
    void onPlanDiscarded();
    void onArtifactOpened();
    void onTurnUndone();

    /// Called when the session closes, clears, or switches away:
    /// automatically transitions an unapplied staged plan to "plan_abandoned".
    void onSessionClosingOrReset();

private:
    QPointer<AiQualityBar> mBar;
    QString mPilotDirectory;
    QElapsedTimer mTurnClock;
    qint64 mFirstTokenMs = 0;
    qint64 mStallBaselineMs = 0;
    qint64 mTurnStartedUtcMs = 0;
    int mToolLogStartIdx = 0;
    bool mPendingPlanStaged = false;
};

#endif // AIQUALITYOBSERVER_H
