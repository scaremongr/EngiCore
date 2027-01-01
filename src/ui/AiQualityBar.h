#pragma once

#include <QFrame>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include "AiCoreUi_global.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPoint;
class QPushButton;
class QWidget;

/// Optional Tier-2 turn context attached ONLY when the user submits a negative rating
/// and the active sink/pilot allows detailed incident reporting.
struct AiQualityTurnContext {
    QString modelId;
    QString executionMode;
    QString reasoningEffort;
    int projectId = 0;
    int plotId = 0;
    QString fileName;
    QString sessionId;
    bool dlpRedacted = false;
    QString promptExcerpt;
    QString answerExcerpt;
    QJsonArray toolTrace;
    QString w7RunId;
    int turnMs = 0;
    int ttftMs = 0;
    int promptTokens = 0;
    int completionTokens = 0;
    int compactionCount = 0;
    int maxGuiStallMs = 0;
    bool autoCapture = false;
    QString autoCaptureSummary;
    QJsonObject diagnosticJson;
};

// Only enabled explicitly for an opted-in policy or local standalone monitor.
class AICOREUI_EXPORT AiQualitySink : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    virtual bool available() const = 0;
    virtual QString buildId() const = 0;
    virtual quint64 contextGeneration() const { return 1; }
    virtual QJsonObject metadata() const { return {}; }
    virtual bool allowsIncidentDetails() const { return false; }
    /// True in pilot_full_blackbox mode: captures full diagnostic Blackbox on every turn (even green unrated ones).
    virtual bool captureAllTurns() const { return false; }
    /// False in silent_passive mode: passive turn & plan-outcome metrics still flow,
    /// while the interactive thumbs prompt bar never pops up in the user's chat.
    virtual bool allowsInteractivePrompt() const { return true; }
    virtual void recordContextDrop() {}
    virtual void submit(const QJsonObject &item) = 0;
    static AiQualitySink *current();
    void install();
    void revoke();
signals:
    void completed(QString id, int revision, bool accepted);
    void disabled();
};

class AICOREUI_EXPORT AiQualityBar final : public QFrame
{
    Q_OBJECT
public:
    explicit AiQualityBar(QWidget *parent);
    void setPilotDirectory(const QString &path);
    void setPilotAllowDetails(bool allow);
    void setPilotCaptureAllTurns(bool allow) { mPilotCaptureAllTurns = allow; }
    bool pilotCaptureAllTurns() const { return mPilotCaptureAllTurns; }
    void setPilotInteractivePrompt(bool allow);
    bool pilotInteractivePrompt() const { return mPilotInteractivePrompt; }

    /// Personal user preference ("Показывать панель оценки ответов (👍/👎)").
    /// When false, the bar stays hidden while passive monitoring (if enabled by policy) remains non-intrusive.
    void setUserPromptVisible(bool visible);
    bool isUserPromptVisible() const { return mUserPromptVisible; }

    void applyTheme(bool dark);
    void notifyTurnStarted();
    void beginAnswer(const QString &delivery,
                     const QJsonObject &turnDims = {},
                     const AiQualityTurnContext &turnCtx = {});
    /// Updates the passive engineering outcome signal ("plan_approved", "plan_discarded",
    /// "plan_abandoned", "artifact_opened", "turn_undone") for the current answer as a new revision,
    /// preserving any existing user rating/reason and incident details.
    void updateOutcomeSignal(const QString &outcomeSignal);
    QString currentOutcomeSignal() const { return mCurrentOutcomeSignal; }
    bool hasActiveAnswer() const { return !mSnapshot.isEmpty(); }
    void clearAnswer();

signals:
    /// Emitted when the user clicks the contextual 1-click recovery chip after a negative rating.
    /// actionCode: "enable_economy", "show_deliverables", or "refine_prompt".
    void recoveryActionRequested(const QString &actionCode, const QString &reasonCode);
    /// Emitted when the user chooses "Больше не показывать панель оценки" from the bar's context menu.
    void mutePromptBarRequested();

private:
    bool allowsDetailsCurrently() const;
    bool shouldShowInteractivePrompt() const;
    void showContextMenuAt(const QPoint &globalPos);
    void showProblemComposer(bool visible);
    void updateButtonStates();
    void updateRecoveryAction(const QString &reasonCode);
    void record(const QString &rating, const QString &reason, bool silentOutcomeOnly = false);

    QString mDirectory;
    bool mPilotAllowDetails = false;
    bool mPilotCaptureAllTurns = false;
    bool mPilotInteractivePrompt = true;
    bool mUserPromptVisible = true;
    bool mDark = false;
    QPointer<AiQualitySink> mHost;
    QPointer<AiQualitySink> mTurnStartSink;
    quint64 mTurnStartGeneration = 0;
    quint64 mBoundGeneration = 0;
    bool mHasTurnStartSnapshot = false;
    QJsonObject mSnapshot;
    AiQualityTurnContext mTurnCtx;
    QString mCurrentRating;
    QString mCurrentReason;
    QString mCurrentOutcomeSignal;
    QString mRecoveryActionCode;

    QLabel *mStatus = nullptr;
    QPushButton *mGood = nullptr;
    QPushButton *mBad = nullptr;
    QPushButton *mRecoveryBtn = nullptr;
    QPushButton *mDismissBtn = nullptr;
    QWidget *mProblemPane = nullptr;
    QComboBox *mReasons = nullptr;
    QPushButton *mSubmitBadBtn = nullptr;
    QPushButton *mCancel = nullptr;
    QWidget *mDetailsRow = nullptr;
    QLineEdit *mCommentEdit = nullptr;
    QCheckBox *mIncludeDetailsCheck = nullptr;
};
