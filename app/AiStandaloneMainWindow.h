#ifndef AISTANDALONEMAINWINDOW_H
#define AISTANDALONEMAINWINDOW_H

#include <QDialog>
#include <QMainWindow>
#include <QPointer>
#include <QSize>
#include <QStringList>

class QAction;
class QActionGroup;
class QCloseEvent;
class QDragEnterEvent;
class QDropEvent;
class QPushButton;
class QSplitter;
class QTimer;
class AiAgentService;
class AiArtifactPreviewPane;
class AiBridgeServer;
class AiChangeRegisterWidget;
class AiChatDockWidget;
class AiFirstRunWizard;
class AiIfc3dViewerWidget;
class AiKnowledgeBrowserWidget;
class AiOfficeStudioWidget;
class AiSchedulerManager;
class AiSecurityAuditWidget;
class AiStandaloneQualityMonitor;
class AiStandaloneQualityWidget;
class AiWorkspaceExplorer;

/// Independent desktop frontend for AiCore & AiCoreUi (zero VProject / DB dependency).
/// Agent-First layout: Workspace File Explorer + active session artifacts on the left,
/// full multi-session AI Engineer chat in the center, and manual engineering studios
/// accessible on demand via Tools / Service menus (auto-opening Change Register in LocalPilot).
class AiStandaloneMainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit AiStandaloneMainWindow(QWidget *parent = nullptr);
    ~AiStandaloneMainWindow() override;

    void openInitialPaths(const QStringList &paths);

    AiChatDockWidget *chatDock() const { return mChatDock; }
    AiWorkspaceExplorer *workspaceExplorer() const { return mExplorer; }
    QSplitter *centralSplitter() const { return mSplitter; }

    AiChangeRegisterWidget *openChangeRegisterTool();
    AiSecurityAuditWidget *openSecurityAuditTool();
    AiKnowledgeBrowserWidget *openKnowledgeBrowserTool();
    AiOfficeStudioWidget *openOfficeStudioTool(int initialTab = 0);
    AiIfc3dViewerWidget *openIfc3dViewerTool(const QString &ifcPath = QString());
    AiStandaloneQualityWidget *openQualityMonitorTool();
    AiStandaloneQualityMonitor *qualityMonitor() const { return mQualityMonitor; }

    QDialog *changeRegisterDialog() const { return mChangeRegisterDialog; }
    QDialog *securityAuditDialog() const { return mSecurityAuditDialog; }
    QDialog *knowledgeBrowserDialog() const { return mKnowledgeBrowserDialog; }
    QDialog *officeStudioDialog() const { return mOfficeStudioDialog; }
    QDialog *ifc3dViewerDialog() const { return mIfc3dViewerDialog; }
    QDialog *qualityMonitorDialog() const { return mQualityDialog; }
    QPushButton *twinStatusButton() const { return mTwinStatusBtn; }
    QPushButton *qualityStatusButton() const { return mQualityStatusBtn; }

    /// Live preview is the third splitter pane, created on the first artifact or explicit request.
    AiArtifactPreviewPane *previewPane() const { return mPreviewPane; }
    void setPreviewVisible(bool visible);
    void previewFile(const QString &filePath);
    AiFirstRunWizard *openFirstRunWizard();

protected:
    void closeEvent(QCloseEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private slots:
    void onOpenWorkspaceFolder();
    void onAttachFilesFromDisk();
    void onOpenDwgInStudio();
    void onOpenMarkdownFile(const QString &filePath = QString());
    void onShowDwgCapabilities();
    void onCopyMcpPipeInfo();
    void onShowAbout();
    void onCheckProjectTwinSyncClicked();
    void updateStatusBarIndicators();
    void applyTheme();

private:
    void setupMenus();
    void setupCentralLayout();
    void setupStatusBar();
    void restoreWindowState();
    void saveWindowState();
    AiArtifactPreviewPane *ensurePreviewPane();
    QDialog *createToolDialog(const QString &objectName,
                              const QString &title,
                              QWidget *content,
                              const QSize &size);

    AiAgentService *mService = nullptr;
    AiSchedulerManager *mScheduler = nullptr;
    AiBridgeServer *mBridge = nullptr;

    QSplitter *mSplitter = nullptr;
    AiWorkspaceExplorer *mExplorer = nullptr;
    AiChatDockWidget *mChatDock = nullptr;
    AiArtifactPreviewPane *mPreviewPane = nullptr;
    QPointer<AiFirstRunWizard> mFirstRunWizard;
    bool mPreviewDismissed = false; // the user hid the pane: do not reopen it on every edit

    AiChangeRegisterWidget *mChangeRegisterWidget = nullptr;
    AiSecurityAuditWidget *mSecurityAuditWidget = nullptr;
    AiKnowledgeBrowserWidget *mKnowledgeBrowserWidget = nullptr;
    AiOfficeStudioWidget *mOfficeStudioWidget = nullptr;
    AiIfc3dViewerWidget *mIfc3dViewerWidget = nullptr;
    AiStandaloneQualityMonitor *mQualityMonitor = nullptr;
    AiStandaloneQualityWidget *mQualityWidget = nullptr;

    QPointer<QDialog> mChangeRegisterDialog;
    QPointer<QDialog> mSecurityAuditDialog;
    QPointer<QDialog> mKnowledgeBrowserDialog;
    QPointer<QDialog> mOfficeStudioDialog;
    QPointer<QDialog> mIfc3dViewerDialog;
    QPointer<QDialog> mQualityDialog;

    QAction *mToggleExplorerAct = nullptr;
    QAction *mTogglePreviewAct = nullptr;
    QPushButton *mPreviewStatusBtn = nullptr;
    QActionGroup *mThemeGroup = nullptr;

    QPushButton *mTwinStatusBtn = nullptr;
    QPushButton *mToolsStatusBtn = nullptr;
    QPushButton *mSecurityStatusBtn = nullptr;
    QPushButton *mQualityStatusBtn = nullptr;
    QPushButton *mDwgStatusBtn = nullptr;
    QPushButton *mMcpStatusBtn = nullptr;
    QPushButton *mSchedStatusBtn = nullptr;
    bool mChatHasTwinStatus = false;
    bool mChatTwinInSync = false;
    QString mChatTwinSummary;
    QString mChatTwinTooltip;
    quint64 mLastAuditGeneration = 0;
    QTimer *mStatusRefreshTimer = nullptr;
};

#endif // AISTANDALONEMAINWINDOW_H
