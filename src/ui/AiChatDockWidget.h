#ifndef AICHATDOCKWIDGET_H
#define AICHATDOCKWIDGET_H

#include "AiCoreUi_global.h"

#include <QDockWidget>
#include <QHash>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <memory>

class QAction;
class QFrame;
class QHideEvent;
class QLineEdit;
class QMenu;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QStackedWidget;
class QTimer;
class QToolButton;
class QWidget;
class AiAgentService;
class AiBridgeServer;
class AiChatSessionPane;
class AiScheduleBannerWidget;
class AiSchedulerManager;
class AiSchedulesPanel;
class AiScheduleToast;
class AiSessionHeaderButton;
class AiSessionsSidebar;
struct AiScheduledTask;
enum class AiExecutionMode;
enum class AiReasoningEffort;
enum class AiToolScope;

/// Multi-session AI Engineer Dock Widget.
/// Uses an instant floating Session Selector Popover (Qt::Popup) so opening/closing
/// the sessions list never resizes or reflows the heavy chat view (zero layout jump!).
class AICOREUI_EXPORT AiChatDockWidget : public QDockWidget
{
    Q_OBJECT
public:
    explicit AiChatDockWidget(AiAgentService *service,
                              AiBridgeServer *bridge,
                              QWidget *parent = nullptr,
                              AiSchedulerManager *scheduler = nullptr);
    ~AiChatDockWidget() override;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

    /// Attach one or more VProject documents (plotId, display label) to the active chat session.
    /// If startReview is true, immediately launches a comprehensive Document Review prompt.
    void attachDocuments(const QList<QPair<int, QString>> &docs, bool startReview = false);

    /// Attach one or more local files (e.g. via Drag & Drop or File picker) to the active chat session.
    void attachLocalFiles(const QStringList &filePaths);

    /// Attach one or more local folders (e.g. via Drag & Drop or Folder picker) to the active chat session.
    void attachLocalFolders(const QStringList &folderPaths);

    /// Open standalone Schedules (Cron) management dialog (callable even while dock is hidden).
    void openSchedulesManagerDialog();

    /// Configure dock widget for seamless embedding as a standalone main window central pane
    /// (hides dock title bar and disables floating/closing chrome).
    void setEmbeddedMode(bool embedded);

    /// Enable the header/menu "Превью" toggle when the host attaches an AiArtifactPreviewPane.
    void setPreviewPaneAvailable(bool available);
    /// Sync the header/menu toggle state and optional previewable artifact count badge.
    void setPreviewPaneVisibleState(bool visible, int previewableCount = -1);

    /// Convenience triggers for standalone host windows / menus / file explorers.
    void openSettings(int initialTab = 0);
    void reloadEnterpriseSettings();
    void startNewSession();
    void openEvalDialog();
    void openDomainGuide();
    void openMarkdownFile();
    void sendPromptWithAttachments(const QStringList &filePaths, const QString &prompt, bool sendNow = true);
    void openDrawingMarkupForFile(const QString &filePath);
    void openDeliverableFile(const QString &filePath, const QString &caption = QString());
    void revealDeliverableFile(const QString &filePath);
    QString checkActiveFolderTwinSync(bool postSystemNote = true);
    QStringList activeAttachedFolders() const;
    /// Sessions of this window that still work, and texts that were typed but not sent.
    int runningSessionsCount() const;
    QStringList unsentDrafts() const;
    AiChatSessionPane *activeSessionPane() const { return activePane(); }

    /// Reveal the chat dock (even if closed) and focus the specified session.
    void revealSession(const QString &sessionId, bool activateMainWindow = false);

    int activeSchedulesCount() const;
    QString activeSessionId() const { return mActiveSessionId; }
    AiScheduleBannerWidget *scheduleBanner() const { return mScheduleBanner; }

signals:
    void activeSessionFilesChanged(const QStringList &attachedFiles,
                                   const QList<QPair<QString, QString>> &generatedFiles);
    void previewToggleRequested(bool visible);
    void previewFileInSidePaneRequested(const QString &filePath);
    void openIfc3dViewerRequested(const QString &ifcPath);
    void activeProjectTwinStatusChanged(const QString &summaryText,
                                        const QString &tooltipText,
                                        bool hasTwin,
                                        bool inSync,
                                        const QString &folderPath);

protected:
    void changeEvent(QEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onToggleSessionsPopup();
    void onNewSessionRequested();
    void onSessionActivated(const QString &sessionId);
    void onRenameSessionRequested(const QString &sessionId, const QString &newTitle);
    void onDeleteSessionRequested(const QString &sessionId);
    void onStopSessionRequested(const QString &sessionId);
    void onCleanupOldSessionsRequested();
    void onOpenSettingsAtTab(int initialTab);
    void onPaneStatusChanged(const QString &sessionId);
    void onPaneSessionPersisted(const QString &sessionId);
    void onPaneFontSizeDeltaRequested(int delta);
    void onHeaderTitleEditFinished();
    void onToggleSchedulesPopup();
    void onCreateScheduleRequested();
    void onEditScheduleRequested(const QString &taskId);
    void onToggleScheduleEnabledRequested(const QString &taskId, bool enabled);
    void onRunScheduleNowRequested(const QString &taskId);
    void onDeleteScheduleRequested(const QString &taskId);
    void onPaneScheduledRunFinished(const QString &scheduleId,
                                    const QString &sessionId,
                                    bool ok,
                                    const QString &previewOrError);
    void refreshSchedulesUi();
    void applyTheme();

private:
    void onPaneGlobalPrefsChanged(const QString &activeProfileId,
                                  AiExecutionMode execMode,
                                  AiReasoningEffort reasoning,
                                  AiToolScope scope,
                                  bool economyMode);
    void onScheduledTaskTriggered(const AiScheduledTask &task);

    void setupUi();
    void loadSharedSettings();
    void saveSharedSettings();
    void scheduleTempFilesCleanup();
    bool isDarkTheme() const;

    AiChatSessionPane *activePane() const;
    AiChatSessionPane *createSessionPane(const QString &existingSessionId = QString());
    void switchToPane(AiChatSessionPane *pane);
    void evictExcessIdlePanes();

    void refreshSessionsUi(bool forceReloadStore = false);
    void updateHeaderBar();
    void updatePreviewButtonVisuals();
    void emitActiveSessionFiles();
    void emitActiveProjectTwinStatus();
    void syncHeaderSpinnerState();
    void startHeaderInlineRename();

    AiAgentService *mService = nullptr;
    AiBridgeServer *mBridge = nullptr;
    QPointer<AiSchedulerManager> mScheduler;

    // Pimpl-isolated settings & execution state so public header stays decoupled from internal types
    struct Private;
    std::unique_ptr<Private> d;
    bool mHasCustomSystemPrompt = false;

    // Layout widgets (static geometry — zero reflow on session popup!)
    QWidget *mHeaderBar = nullptr;
    QStackedWidget *mHeaderSelectorStack = nullptr;
    AiSessionHeaderButton *mSessionSelectorBtn = nullptr;
    QLineEdit *mHeaderTitleEdit = nullptr;
    QToolButton *mRenameCurrentBtn = nullptr;
    QToolButton *mNewSessionBtn = nullptr;
    QPushButton *mWorkflowsBtn = nullptr;
    QMenu *mWorkflowsMenu = nullptr;
    QPushButton *mKbBtn = nullptr;
    QToolButton *mSchedulesBtn = nullptr;
    QToolButton *mPreviewBtn = nullptr;
    QToolButton *mMoreBtn = nullptr;
    QMenu *mMoreMenu = nullptr;
    QAction *mTogglePreviewAction = nullptr;
    QAction *mToggleTelemetryAction = nullptr;
    QAction *mToggleQualityBarAction = nullptr;
    bool mShowTelemetryBar = false;
    bool mPreviewPaneAvailable = false;
    bool mPreviewPaneVisible = false;
    int mPreviewableFilesCount = 0;
    QToolButton *mSettingsBtn = nullptr;

    // Floating zero-reflow Session Switcher Popover
    QFrame *mSessionsPopup = nullptr;
    AiSessionsSidebar *mSessionsListWidget = nullptr;

    // Floating zero-reflow Schedules Popover, top active/alert strip, and desktop toast
    QFrame *mSchedulesPopup = nullptr;
    AiSchedulesPanel *mSchedulesPanel = nullptr;
    AiScheduleBannerWidget *mScheduleBanner = nullptr;
    AiScheduleToast *mScheduleToast = nullptr;
    QTimer *mSchedulesRefreshTimer = nullptr;

    QStackedWidget *mSessionStack = nullptr;

    // Live concurrent session panes
    QHash<QString, AiChatSessionPane *> mLivePanes;
    QStringList mLivePaneMru;
    QString mActiveSessionId;
    bool mHeaderEditing = false;
    QTimer *mHeaderSpinnerTimer = nullptr;
    int mHeaderSpinnerFrame = 0;
    QString mLastHeaderTooltip;
    bool mDbWarmedUp = false;
};

#endif // AICHATDOCKWIDGET_H
