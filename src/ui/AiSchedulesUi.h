#ifndef AISCHEDULESUI_H
#define AISCHEDULESUI_H

#include "AiCronSchedule.h"
#include "AiCoreUi_global.h"

#include <QDialog>
#include <QFrame>
#include <QList>
#include <QString>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDateTimeEdit;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QTimer;
class QToolButton;
class AiSchedulerManager;
struct AiRunCheckpoint;

/// Pure presentation/reveal decision computed when a scheduled task triggers or completes.
/// Decouples window-reveal and focus-preservation policy from VProject singletons so it is 100% unit-testable.
struct AICOREUI_EXPORT AiScheduleRevealDecision {
    bool openDock = false;
    bool switchToSession = false;
    bool showBannerAlert = false;
    bool showToast = false;
    bool alertTaskbar = false;

    static AiScheduleRevealDecision forTrigger(AiScheduleRevealMode revealMode,
                                               bool dockWasHidden,
                                               bool userBusyInOtherPane,
                                               bool appInBackground);

    static AiScheduleRevealDecision forCompletion(AiScheduleRevealMode revealMode,
                                                  bool userViewingThisSession,
                                                  bool dockIsVisible,
                                                  bool appInBackground);
};

/// Modal dialog for creating or editing an AI scheduled task (cron or one-shot)
/// with quick Russian presets and live validation + next-3-runs preview.
class AICOREUI_EXPORT AiScheduleEditDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiScheduleEditDialog(const AiScheduledTask &initial,
                                  bool isNew,
                                  bool darkTheme = false,
                                  QWidget *parent = nullptr);

    AiScheduledTask resultTask() const { return mResult; }

private slots:
    void onScheduleTypeToggled();
    void updateLivePreview();
    void onSaveClicked();

private:
    void applyPresetCron(const QString &cron, const QString &suggestedTitleIfEmpty = QString());
    void applyPresetDelayMinutes(int minutes);

    AiScheduledTask mInitial;
    AiScheduledTask mResult;
    bool mIsNew = true;
    bool mDark = false;

    QLineEdit *mTitleEdit = nullptr;
    QRadioButton *mCronRadio = nullptr;
    QRadioButton *mOneShotRadio = nullptr;
    QWidget *mCronGroup = nullptr;
    QLineEdit *mCronEdit = nullptr;
    QWidget *mOneShotGroup = nullptr;
    QDateTimeEdit *mRunAtEdit = nullptr;
    QLabel *mPreviewLabel = nullptr;
    QPlainTextEdit *mPromptEdit = nullptr;
    QSpinBox *mProjectIdSpin = nullptr;
    QComboBox *mSessionModeCombo = nullptr;
    QComboBox *mRevealModeCombo = nullptr;
    QCheckBox *mEnabledCheck = nullptr;
    QLabel *mErrorLabel = nullptr;
    QPushButton *mSaveBtn = nullptr;
};

/// Embeddable schedules list panel used both inside AiChatDockWidget's floating popover
/// and inside the standalone AiSchedulesDialog.
class AICOREUI_EXPORT AiSchedulesPanel : public QWidget
{
    Q_OBJECT
public:
    explicit AiSchedulesPanel(QWidget *parent = nullptr);

    void setDarkTheme(bool dark);
    void setCompactHeaderCloseVisible(bool visible);
    void setEmptyText(const QString &text);
    void setSchedules(const QList<AiScheduledTask> &tasks);
    void setWaitingCheckpoints(const QList<AiRunCheckpoint> &checkpoints);

    int rowCount() const;
    int waitingCheckpointCount() const { return mCheckpoints.size(); }

signals:
    void createRequested();
    void editRequested(const QString &taskId);
    void toggleEnabledRequested(const QString &taskId, bool enabled);
    void runNowRequested(const QString &taskId);
    void openSessionRequested(const QString &sessionId);
    void deleteRequested(const QString &taskId);
    void resumeCheckpointRequested(const QString &runId);
    void closeRequested();

private:
    struct CheckpointEntry {
        QString runId;
        QString sessionId;
        QString stateLabel;
        QString summary;
        bool readOnlyUnknown = false;
    };

    void applyTheme();
    void rebuildList();
    void rebuildCheckpointsList();

    bool mDark = false;
    QList<AiScheduledTask> mTasks;
    QList<CheckpointEntry> mCheckpoints;

    QLabel *mHeaderTitle = nullptr;
    QPushButton *mNewBtn = nullptr;
    QToolButton *mCloseBtn = nullptr;
    QListWidget *mList = nullptr;
    QLabel *mEmptyLabel = nullptr;
    QLabel *mCheckpointsHeader = nullptr;
    QListWidget *mCheckpointsList = nullptr;
};

/// Standalone dialog wrapper around AiSchedulesPanel (opened e.g. from MainWindow status bar
/// even when AiChatDockWidget is hidden).
class AICOREUI_EXPORT AiSchedulesDialog : public QDialog
{
    Q_OBJECT
public:
    explicit AiSchedulesDialog(AiSchedulerManager *scheduler,
                               bool darkTheme = false,
                               QWidget *parent = nullptr);

    void setDarkTheme(bool dark);
    int waitingCheckpointCount() const;
    bool triggerResumeCheckpoint(const QString &runId, QString *errOut = nullptr);

signals:
    void openSessionRequested(const QString &sessionId);
    void resumeCheckpointRequested(const QString &runId);

private slots:
    void refreshFromManager();
    void onCreateRequested();
    void onEditRequested(const QString &taskId);
    void onToggleEnabledRequested(const QString &taskId, bool enabled);
    void onRunNowRequested(const QString &taskId);
    void onDeleteRequested(const QString &taskId);
    void onResumeCheckpointRequested(const QString &runId);

private:
    AiSchedulerManager *mScheduler = nullptr;
    bool mDark = false;
    AiSchedulesPanel *mPanel = nullptr;
};

/// Ultra-compact top strip inside AiChatDockWidget:
/// - Displays live alert when a scheduled task fires or completes in background,
/// - Or displays a sleek 1-line active schedule summary with quick manage / delete controls.
class AICOREUI_EXPORT AiScheduleBannerWidget : public QFrame
{
    Q_OBJECT
public:
    enum class AlertKind {
        None = 0,
        Triggered,
        CompletedOk,
        CompletedError
    };

    explicit AiScheduleBannerWidget(QWidget *parent = nullptr);

    void setDarkTheme(bool dark);
    void setActiveSchedulesSummary(int activeCount,
                                   const QString &nearestId,
                                   const QString &nearestTitle,
                                   const QString &nearestWhenHuman);
    void showAlert(AlertKind kind,
                   const QString &text,
                   const QString &sessionId);
    void clearAlert();

    bool hasActiveAlert() const { return mAlertKind != AlertKind::None; }
    QString currentSummaryText() const;

signals:
    void manageSchedulesRequested();
    void quickDeleteScheduleRequested(const QString &taskId);
    void openSessionRequested(const QString &sessionId);

private:
    void updateVisuals();
    void applyTheme();

    bool mDark = false;
    int mActiveCount = 0;
    QString mNearestId;
    QString mNearestTitle;
    QString mNearestWhen;

    AlertKind mAlertKind = AlertKind::None;
    QString mAlertText;
    QString mAlertSessionId;

    QLabel *mIconLabel = nullptr;
    QLabel *mTextLabel = nullptr;
    QPushButton *mActionBtn = nullptr;
    QToolButton *mQuickDeleteBtn = nullptr;
    QToolButton *mDismissBtn = nullptr;
};

/// Non-focus-stealing desktop notification card shown in the corner of the screen
/// when a scheduled task fires or finishes while VProject or the AI chat is in the background.
class AICOREUI_EXPORT AiScheduleToast : public QFrame
{
    Q_OBJECT
public:
    enum class Kind {
        Triggered = 0,
        CompletedOk,
        CompletedError
    };

    explicit AiScheduleToast(QWidget *parent = nullptr);

    void setDarkTheme(bool dark);
    void showNotification(Kind kind,
                          const QString &title,
                          const QString &body,
                          const QString &sessionId,
                          QWidget *anchorWindow = nullptr,
                          int autoHideMs = 15000);

signals:
    void openSessionRequested(const QString &sessionId);

protected:
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    void applyTheme();
    void positionNearWindow(QWidget *anchorWindow);

    bool mDark = false;
    Kind mKind = Kind::Triggered;
    QString mSessionId;
    int mAutoHideMs = 15000;

    QLabel *mHeaderLabel = nullptr;
    QLabel *mTitleLabel = nullptr;
    QLabel *mBodyLabel = nullptr;
    QPushButton *mOpenBtn = nullptr;
    QToolButton *mCloseBtn = nullptr;
    QTimer *mAutoHideTimer = nullptr;
};

#endif // AISCHEDULESUI_H
