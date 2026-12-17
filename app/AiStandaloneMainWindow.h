#ifndef AISTANDALONEMAINWINDOW_H
#define AISTANDALONEMAINWINDOW_H

#include <QMainWindow>
#include <QStringList>

class QAction;
class QActionGroup;
class QCloseEvent;
class QDragEnterEvent;
class QDropEvent;
class QPushButton;
class QSplitter;
class QTabWidget;
class QTimer;
class AiAgentService;
class AiBridgeServer;
class AiChangeRegisterWidget;
class AiChatDockWidget;
class AiKnowledgeBrowserWidget;
class AiOfficeStudioWidget;
class AiSchedulerManager;
class AiSecurityAuditWidget;
class AiWorkspaceExplorer;

/// Independent desktop frontend for AiCore & AiCoreUi (zero VProject / DB dependency).
/// Combines a local disk Workspace File Explorer, full multi-session AI Engineer chat,
/// LLM & Privacy/DLP settings, Cron scheduler, interactive DWG Markup Studio, and MCP bridge.
class AiStandaloneMainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit AiStandaloneMainWindow(QWidget *parent = nullptr);
    ~AiStandaloneMainWindow() override;

    void openInitialPaths(const QStringList &paths);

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
    void updateStatusBarIndicators();
    void applyTheme();

private:
    void setupMenus();
    void setupCentralLayout();
    void setupStatusBar();
    void restoreWindowState();
    void saveWindowState();

    AiAgentService *mService = nullptr;
    AiSchedulerManager *mScheduler = nullptr;
    AiBridgeServer *mBridge = nullptr;

    QSplitter *mSplitter = nullptr;
    AiWorkspaceExplorer *mExplorer = nullptr;
    QTabWidget *mCenterTabs = nullptr;
    AiChatDockWidget *mChatDock = nullptr;
    AiChangeRegisterWidget *mChangeRegisterWidget = nullptr;
    AiSecurityAuditWidget *mSecurityAuditWidget = nullptr;
    AiKnowledgeBrowserWidget *mKnowledgeBrowserWidget = nullptr;
    AiOfficeStudioWidget *mOfficeStudioWidget = nullptr;

    QAction *mToggleExplorerAct = nullptr;
    QActionGroup *mThemeGroup = nullptr;

    QPushButton *mToolsStatusBtn = nullptr;
    QPushButton *mSecurityStatusBtn = nullptr;
    QPushButton *mDwgStatusBtn = nullptr;
    QPushButton *mMcpStatusBtn = nullptr;
    QPushButton *mSchedStatusBtn = nullptr;
    quint64 mLastAuditGeneration = 0;
    QTimer *mStatusRefreshTimer = nullptr;
};

#endif // AISTANDALONEMAINWINDOW_H
