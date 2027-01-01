#include "AiStandaloneMainWindow.h"
#include "AiDialogTheme.h"
#include "AiArtifactPreviewPane.h"
#include "AiFirstRunWizard.h"
#include "AiStandaloneHostBridge.h"
#include "AiWorkspaceExplorer.h"

#include "AiAgentService.h"
#include "AiBridgeServer.h"
#include "AiChangeRegisterWidget.h"
#include "AiChatDockWidget.h"
#include "AiDwgEngine.h"
#include "AiIfc3dViewerWidget.h"
#include "AiKnowledgeBrowserWidget.h"
#include "AiMarkdownViewer.h"
#include "AiOfficeStudioWidget.h"
#include "AiPrivacyShield.h"
#include "AiSchedulerManager.h"
#include "AiSecurityAuditWidget.h"
#include "AiStandaloneQualityMonitor.h"
#include "AiStandaloneQualityWidget.h"
#include "security/AiSecurityAuditCenter.h"
#include "twin/AiProjectTwinSync.h"

#include <QAbstractNativeEventFilter>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

AiStandaloneMainWindow::AiStandaloneMainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(AiPrivacyShield::isLocalPilotProfile()
                       ? tr("AiEngineer — Локальный пилот (AiCore Standalone)")
                       : tr("AiEngineer — Инженерный ИИ-Ассистент (AiCore Standalone)"));
    setAcceptDrops(true);
    resize(1340, 860);
    setMinimumSize(860, 560);

    mService = new AiAgentService(this);
    mScheduler = new AiSchedulerManager(this);
    mService->setSchedulerManager(mScheduler);
    mQualityMonitor = new AiStandaloneQualityMonitor(this);

    mBridge = new AiBridgeServer(mService, this);
    if (!AiPrivacyShield::isLocalPilotProfile()) {
        mBridge->start();
    }

    setupCentralLayout();
    setupMenus();
    setupStatusBar();
    restoreWindowState();

    AiStandaloneHostBridge::instance().connectThemeChanged(this, [this]() { applyTheme(); });
    applyTheme();

    connect(mScheduler, &AiSchedulerManager::schedulesChanged,
            this, &AiStandaloneMainWindow::updateStatusBarIndicators);
    connect(mQualityMonitor, &AiStandaloneQualityMonitor::configChanged,
            this, &AiStandaloneMainWindow::updateStatusBarIndicators);
    connect(mQualityMonitor, &AiStandaloneQualityMonitor::dataChanged,
            this, &AiStandaloneMainWindow::updateStatusBarIndicators);

    mStatusRefreshTimer = new QTimer(this);
    mStatusRefreshTimer->setInterval(60000);
    connect(mStatusRefreshTimer, &QTimer::timeout,
            this, &AiStandaloneMainWindow::updateStatusBarIndicators);
    mStatusRefreshTimer->start();

    // Defer disk/registry status probes (DWG core, Project Twin, Audit summary)
    // to the first event loop turn so the main window paints faster.
    QTimer::singleShot(0, this, &AiStandaloneMainWindow::updateStatusBarIndicators);
    if (!AiPrivacyShield::isLocalPilotProfile()) {
        mScheduler->start();
    } else {
        openChangeRegisterTool();
    }

    if (AiFirstRunWizard::shouldAutoShow()) {
        QTimer::singleShot(400, this, [this]() { openFirstRunWizard(); });
    }
}

AiStandaloneMainWindow::~AiStandaloneMainWindow()
{
    if (mQualityMonitor) mQualityMonitor->shutdown();
    if (mScheduler) mScheduler->stop();
    if (mBridge) mBridge->stop();
    AiDwgEngine::shutdownServer();
}

void AiStandaloneMainWindow::setupCentralLayout()
{
    mSplitter = new QSplitter(Qt::Horizontal, this);
    mSplitter->setObjectName(QStringLiteral("aiStandaloneSplitter"));
    mSplitter->setChildrenCollapsible(false);
    mSplitter->setHandleWidth(4);

    mExplorer = new AiWorkspaceExplorer(mSplitter);
    mChatDock = new AiChatDockWidget(mService, mBridge, mSplitter, mScheduler);
    mChatDock->setObjectName(QStringLiteral("aiStandaloneChatDock"));
    mChatDock->setEmbeddedMode(true);

    mSplitter->addWidget(mExplorer);
    mSplitter->addWidget(mChatDock);
    mSplitter->setStretchFactor(0, 0);
    mSplitter->setStretchFactor(1, 1);
    mSplitter->setSizes({280, 1060});

    setCentralWidget(mSplitter);

    connect(mChatDock, &AiChatDockWidget::activeSessionFilesChanged,
            mExplorer, &AiWorkspaceExplorer::setSessionFiles);
    connect(mChatDock, &AiChatDockWidget::activeSessionFilesChanged,
            this, [this](const QStringList &, const QList<QPair<QString, QString>> &generated) {
        const bool any = std::any_of(generated.cbegin(), generated.cend(), [](const auto &g) {
            return QFileInfo(g.first).isFile() && AiArtifactPreviewPane::canPreview(g.first);
        });
        if (!any) {
            mPreviewDismissed = false;
            if (mPreviewPane) {
                mPreviewPane->clearPreview();
                setPreviewVisible(false);
            }
            return;
        }
        const QString changed = ensurePreviewPane()->setSessionFiles(generated);
        if (!changed.isEmpty() && !mPreviewDismissed) setPreviewVisible(true);
    });
    connect(mExplorer, &AiWorkspaceExplorer::previewFileRequested,
            this, &AiStandaloneMainWindow::previewFile);
    connect(mChatDock, &AiChatDockWidget::openIfc3dViewerRequested,
            this, [this](const QString &ifcPath) {
        openIfc3dViewerTool(ifcPath);
    });
    connect(mChatDock, &AiChatDockWidget::activeProjectTwinStatusChanged,
            this, [this](const QString &summary, const QString &tip, bool hasTwin, bool inSync, const QString &) {
        mChatHasTwinStatus = hasTwin;
        mChatTwinInSync = inSync;
        mChatTwinSummary = summary;
        mChatTwinTooltip = tip;
        updateStatusBarIndicators();
    });
    connect(mExplorer, &AiWorkspaceExplorer::openSessionArtifactRequested,
            this, [this](const QString &filePath) {
        if (mChatDock && !filePath.isEmpty()) {
            mChatDock->openDeliverableFile(filePath);
        }
    });
    connect(mExplorer, &AiWorkspaceExplorer::revealSessionArtifactRequested,
            this, [this](const QString &filePath) {
        if (mChatDock && !filePath.isEmpty()) {
            mChatDock->revealDeliverableFile(filePath);
        }
    });
    connect(mExplorer, &AiWorkspaceExplorer::attachFilesRequested,
            this, [this](const QStringList &files) {
        if (mChatDock) mChatDock->attachLocalFiles(files);
    });
    connect(mExplorer, &AiWorkspaceExplorer::addToPreviousRevisionRequested,
            this, [this](const QStringList &files) {
        if (auto *cr = openChangeRegisterTool()) {
            cr->addPreviousFiles(files);
        }
    });
    connect(mExplorer, &AiWorkspaceExplorer::addToCurrentRevisionRequested,
            this, [this](const QStringList &files) {
        if (auto *cr = openChangeRegisterTool()) {
            cr->addCurrentFiles(files);
        }
    });
    connect(mExplorer, &AiWorkspaceExplorer::attachFoldersRequested,
            this, [this](const QStringList &folders) {
        if (mChatDock) mChatDock->attachLocalFolders(folders);
    });
    connect(mExplorer, &AiWorkspaceExplorer::runPromptWithFilesRequested,
            this, [this](const QStringList &files, const QString &prompt) {
        if (mChatDock) mChatDock->sendPromptWithAttachments(files, prompt, true);
    });
    connect(mExplorer, &AiWorkspaceExplorer::openDrawingMarkupRequested,
            this, [this](const QString &dwgPath) {
        if (mChatDock) mChatDock->openDrawingMarkupForFile(dwgPath);
    });
    connect(mExplorer, &AiWorkspaceExplorer::openIfc3dViewerRequested,
            this, [this](const QString &ifcPath) {
        openIfc3dViewerTool(ifcPath);
    });
    connect(mExplorer, &AiWorkspaceExplorer::openMarkdownRequested,
            this, &AiStandaloneMainWindow::onOpenMarkdownFile);
    connect(mExplorer, &AiWorkspaceExplorer::rootFolderChanged,
            this, [this](const QString &folder) {
        const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
        QSettings st(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
        st.setValue(QStringLiteral("standalone/workspace_folder"), folder);
        statusBar()->showMessage(tr("Рабочая папка: %1").arg(QDir::toNativeSeparators(folder)), 4000);
        updateStatusBarIndicators();
    });
}

AiArtifactPreviewPane *AiStandaloneMainWindow::ensurePreviewPane()
{
    if (mPreviewPane) return mPreviewPane;
    mPreviewPane = new AiArtifactPreviewPane(mSplitter);
    mPreviewPane->applyTheme(AiStandaloneHostBridge::instance().isEffectiveDarkTheme());
    mPreviewPane->hide();
    mSplitter->addWidget(mPreviewPane);
    mSplitter->setStretchFactor(2, 1);
    connect(mPreviewPane, &AiArtifactPreviewPane::hideRequested, this, [this]() {
        mPreviewDismissed = true;
        setPreviewVisible(false);
    });
    connect(mPreviewPane, &AiArtifactPreviewPane::promptRequested,
            this, [this](const QStringList &files, const QString &prompt) {
        if (mChatDock) mChatDock->sendPromptWithAttachments(files, prompt, true);
    });
    connect(mPreviewPane, &AiArtifactPreviewPane::drawingMarkupRequested, this, [this](const QString &path) {
        if (mChatDock) mChatDock->openDrawingMarkupForFile(path);
    });
    connect(mPreviewPane, &AiArtifactPreviewPane::openExternallyRequested, this, [this](const QString &path) {
        if (mChatDock) mChatDock->openDeliverableFile(path);
    });
    return mPreviewPane;
}

void AiStandaloneMainWindow::setPreviewVisible(bool visible)
{
    if (!visible && !mPreviewPane) return;
    AiArtifactPreviewPane *pane = ensurePreviewPane();
    if (visible && pane->isHidden()) {
        const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
        const int saved = QSettings(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp)
                              .value(QStringLiteral("standalone/preview_width"), 0).toInt();
        QList<int> sizes = mSplitter->sizes();
        pane->show();
        if (sizes.size() == 3) {
            const int room = sizes.at(1) + sizes.at(2);
            const int want = qBound(320, saved > 0 ? saved : room * 45 / 100, std::max(320, room - 380));
            sizes[1] = std::max(0, room - want);
            sizes[2] = want;
            mSplitter->setSizes(sizes);
        }
    } else {
        pane->setVisible(visible);
    }
    if (mTogglePreviewAct) {
        const QSignalBlocker block(mTogglePreviewAct);
        mTogglePreviewAct->setChecked(visible);
    }
}

void AiStandaloneMainWindow::previewFile(const QString &filePath)
{
    if (filePath.trimmed().isEmpty()) return;
    mPreviewDismissed = false;
    ensurePreviewPane()->showFile(filePath);
    setPreviewVisible(true);
}

AiFirstRunWizard *AiStandaloneMainWindow::openFirstRunWizard()
{
    if (!mFirstRunWizard) {
        mFirstRunWizard = new AiFirstRunWizard(this);
        mFirstRunWizard->setAttribute(Qt::WA_DeleteOnClose);
        if (mExplorer) mFirstRunWizard->setWorkspaceFolder(mExplorer->rootFolder());
        connect(mFirstRunWizard, &AiFirstRunWizard::settingsApplied, this, [this](const QString &folder) {
            if (mChatDock) mChatDock->reloadEnterpriseSettings();
            if (!folder.isEmpty() && mExplorer) mExplorer->setRootFolder(folder);
            updateStatusBarIndicators();
        });
        mFirstRunWizard->startDiagnostics();
    }
    mFirstRunWizard->show();
    mFirstRunWizard->raise();
    mFirstRunWizard->activateWindow();
    return mFirstRunWizard;
}

QDialog *AiStandaloneMainWindow::createToolDialog(const QString &objectName,
                                                  const QString &title,
                                                  QWidget *content,
                                                  const QSize &size)
{
    auto *dlg = new QDialog(
        this,
        Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
            Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
    dlg->setObjectName(objectName);
    dlg->setWindowTitle(title);
    dlg->setModal(false);
    dlg->setAttribute(Qt::WA_QuitOnClose, false);
    auto *lay = new QVBoxLayout(dlg);
    lay->setContentsMargins(4, 4, 4, 4);
    if (content) {
        content->setParent(dlg);
        lay->addWidget(content, 1);
    }
    dlg->resize(size);
    return dlg;
}

AiChangeRegisterWidget *AiStandaloneMainWindow::openChangeRegisterTool()
{
    if (!mChangeRegisterDialog) {
        mChangeRegisterWidget = new AiChangeRegisterWidget();
        connect(mChangeRegisterWidget, &AiChangeRegisterWidget::openDwgSourceRequested,
                this, [this](const QString &dwgPath, const QString &, const QString &) {
            if (mChatDock && !dwgPath.isEmpty()) {
                mChatDock->openDrawingMarkupForFile(dwgPath);
            }
        });
        mChangeRegisterDialog = createToolDialog(
            QStringLiteral("aiChangeRegisterDialog"),
            tr("📋 Ведомость изменений и сверка (без чата)"),
            mChangeRegisterWidget,
            QSize(1120, 740));
    }
    if (mChangeRegisterDialog->isMinimized()) mChangeRegisterDialog->showNormal();
    mChangeRegisterDialog->show();
    mChangeRegisterDialog->raise();
    mChangeRegisterDialog->activateWindow();
    return mChangeRegisterWidget;
}

AiSecurityAuditWidget *AiStandaloneMainWindow::openSecurityAuditTool()
{
    if (!mSecurityAuditDialog) {
        mSecurityAuditWidget = new AiSecurityAuditWidget();
        mSecurityAuditDialog = createToolDialog(
            QStringLiteral("aiSecurityAuditDialog"),
            tr("🛡️ Аудит безопасности и отчёт ИБ"),
            mSecurityAuditWidget,
            QSize(1020, 700));
    }
    if (mSecurityAuditWidget) mSecurityAuditWidget->refreshNow();
    if (mSecurityAuditDialog->isMinimized()) mSecurityAuditDialog->showNormal();
    mSecurityAuditDialog->show();
    mSecurityAuditDialog->raise();
    mSecurityAuditDialog->activateWindow();
    return mSecurityAuditWidget;
}

AiKnowledgeBrowserWidget *AiStandaloneMainWindow::openKnowledgeBrowserTool()
{
    if (!mKnowledgeBrowserDialog) {
        mKnowledgeBrowserWidget = new AiKnowledgeBrowserWidget(QString());
        mKnowledgeBrowserDialog = createToolDialog(
            QStringLiteral("aiKnowledgeBrowserDialog"),
            tr("📚 База знаний и хранилище (FTS5 / TTL)"),
            mKnowledgeBrowserWidget,
            QSize(1020, 700));
    }
    if (mKnowledgeBrowserWidget) mKnowledgeBrowserWidget->refreshNow();
    if (mKnowledgeBrowserDialog->isMinimized()) mKnowledgeBrowserDialog->showNormal();
    mKnowledgeBrowserDialog->show();
    mKnowledgeBrowserDialog->raise();
    mKnowledgeBrowserDialog->activateWindow();
    return mKnowledgeBrowserWidget;
}

AiOfficeStudioWidget *AiStandaloneMainWindow::openOfficeStudioTool(int initialTab)
{
    if (!mOfficeStudioDialog) {
        mOfficeStudioWidget = new AiOfficeStudioWidget();
        mOfficeStudioDialog = createToolDialog(
            QStringLiteral("aiOfficeStudioDialog"),
            tr("📄 Office-студия (Word · Excel · PDF · Сборка тома)"),
            mOfficeStudioWidget,
            QSize(1060, 720));
    }
    if (mOfficeStudioWidget && initialTab >= 0) {
        mOfficeStudioWidget->setActiveTab(initialTab);
    }
    if (mOfficeStudioDialog->isMinimized()) mOfficeStudioDialog->showNormal();
    mOfficeStudioDialog->show();
    mOfficeStudioDialog->raise();
    mOfficeStudioDialog->activateWindow();
    return mOfficeStudioWidget;
}

AiIfc3dViewerWidget *AiStandaloneMainWindow::openIfc3dViewerTool(const QString &ifcPath)
{
    if (!mIfc3dViewerDialog) {
        mIfc3dViewerWidget = new AiIfc3dViewerWidget();
        mIfc3dViewerWidget->applyTheme(AiStandaloneHostBridge::instance().isEffectiveDarkTheme());
        mIfc3dViewerDialog = createToolDialog(
            QStringLiteral("aiIfc3dViewerDialog"),
            tr("🧊 3D-просмотрщик IFC (OpenBIM)"),
            mIfc3dViewerWidget,
            QSize(1120, 740));
        connect(mIfc3dViewerWidget, &AiIfc3dViewerWidget::sendClashToAgentRequested,
                this, [this](const QString &summary, const QString &pngPath) {
            if (!mChatDock) return;
            mChatDock->sendPromptWithAttachments({mIfc3dViewerWidget->currentFilePath(), pngPath},
                                                 summary + tr("\n\nПредложи, как устранить коллизию."), true);
        });
    }
    if (mIfc3dViewerWidget && !ifcPath.trimmed().isEmpty()) {
        if (mIfc3dViewerWidget->loadModelFile(ifcPath.trimmed())) {
            mIfc3dViewerDialog->setWindowTitle(
                tr("🧊 3D-просмотрщик IFC — %1").arg(QFileInfo(ifcPath.trimmed()).fileName()));
        }
    }
    if (mIfc3dViewerDialog->isMinimized()) mIfc3dViewerDialog->showNormal();
    mIfc3dViewerDialog->show();
    mIfc3dViewerDialog->raise();
    mIfc3dViewerDialog->activateWindow();
    return mIfc3dViewerWidget;
}

AiStandaloneQualityWidget *AiStandaloneMainWindow::openQualityMonitorTool()
{
    if (!mQualityDialog) {
        mQualityWidget = new AiStandaloneQualityWidget(mQualityMonitor);
        mQualityDialog = createToolDialog(
            QStringLiteral("aiStandaloneQualityDialog"),
            tr("📊 Мониторинг качества и телеметрия (W7/W8)"),
            mQualityWidget,
            QSize(1060, 720));
        mQualityWidget->applyTheme(AiStandaloneHostBridge::instance().isEffectiveDarkTheme());
    } else if (mQualityWidget) {
        mQualityWidget->refreshNow();
    }
    if (mQualityDialog->isMinimized()) mQualityDialog->showNormal();
    mQualityDialog->show();
    mQualityDialog->raise();
    mQualityDialog->activateWindow();
    return mQualityWidget;
}

void AiStandaloneMainWindow::setupMenus()
{
    // ── Файл ────────────────────────────────────────────────────────────────
    QMenu *fileMenu = menuBar()->addMenu(tr("&Файл"));

    QAction *newChatAct = fileMenu->addAction(tr("💬 Новый диалог"), this, [this]() {
        if (mChatDock) mChatDock->startNewSession();
    });
    newChatAct->setShortcut(QKeySequence::New);

    fileMenu->addSeparator();

    QAction *openDirAct = fileMenu->addAction(tr("📂 Открыть рабочую папку…"),
                                              this, &AiStandaloneMainWindow::onOpenWorkspaceFolder);
    openDirAct->setShortcut(QKeySequence::Open);

    QAction *attachFilesAct = fileMenu->addAction(tr("📎 Прикрепить файлы с диска в чат…"),
                                                  this, &AiStandaloneMainWindow::onAttachFilesFromDisk);
    attachFilesAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+O")));

    QAction *openDwgAct = fileMenu->addAction(tr("✏️ Открыть DWG/DXF в CAD-студии разметки…"),
                                              this, &AiStandaloneMainWindow::onOpenDwgInStudio);
    openDwgAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+D")));

    fileMenu->addAction(tr("📖 Открыть Markdown-файл (.md)…"), this, [this]() {
        onOpenMarkdownFile(QString());
    });

    fileMenu->addSeparator();
    QAction *exitAct = fileMenu->addAction(tr("Выход"), this, &QWidget::close);
    exitAct->setShortcut(QKeySequence::Quit);

    // ── Инструменты ─────────────────────────────────────────────────────────
    QMenu *toolsMenu = menuBar()->addMenu(tr("&Инструменты"));
    toolsMenu->setObjectName(QStringLiteral("aiToolsMenu"));

    QAction *changeRegAct = toolsMenu->addAction(tr("📋 Ведомость изменений и сверка (без чата)…"), this, [this]() {
        openChangeRegisterTool();
    });
    changeRegAct->setObjectName(QStringLiteral("aiActionChangeRegister"));

    QAction *kbAct = toolsMenu->addAction(tr("📚 База знаний и хранилище (FTS5 / TTL)…"), this, [this]() {
        openKnowledgeBrowserTool();
    });
    kbAct->setObjectName(QStringLiteral("aiActionKnowledgeBrowser"));

    QAction *officeAct = toolsMenu->addAction(tr("📄 Office-студия (Word · Excel · PDF · Сборка тома)…"), this, [this]() {
        openOfficeStudioTool(0);
    });
    officeAct->setObjectName(QStringLiteral("aiActionOfficeStudio"));

    QAction *volumeAct = toolsMenu->addAction(tr("📦 Мастер сборки тома (PDF + Манифест)…"), this, [this]() {
        openOfficeStudioTool(3);
    });
    volumeAct->setObjectName(QStringLiteral("aiActionVolumeAssembler"));

    QAction *ifc3dAct = toolsMenu->addAction(tr("🧊 3D-просмотрщик IFC (BIM)…"), this, [this]() {
        openIfc3dViewerTool();
    });
    ifc3dAct->setObjectName(QStringLiteral("aiActionIfc3dViewer"));

    QAction *twinSyncAct = toolsMenu->addAction(tr("🧩 Проверить синхронизацию Project Twin…"),
                                                this, &AiStandaloneMainWindow::onCheckProjectTwinSyncClicked);
    twinSyncAct->setObjectName(QStringLiteral("aiActionCheckTwinSync"));

    toolsMenu->addSeparator();

    toolsMenu->addAction(tr("⏰ Расписание задач (Cron)…"), this, [this]() {
        if (mChatDock) mChatDock->openSchedulesManagerDialog();
    });

    toolsMenu->addAction(tr("🧪 Диагностика и автотест модели (Eval)…"), this, [this]() {
        if (mChatDock) mChatDock->openEvalDialog();
    });

    toolsMenu->addSeparator();

    toolsMenu->addAction(tr("📐 Возможности CAD / DWG-ядра…"),
                         this, &AiStandaloneMainWindow::onShowDwgCapabilities);
    toolsMenu->addAction(tr("🔌 Скопировать адрес локального MCP-моста"),
                         this, &AiStandaloneMainWindow::onCopyMcpPipeInfo);

    // ── Сервис ──────────────────────────────────────────────────────────────
    QMenu *serviceMenu = menuBar()->addMenu(tr("&Сервис"));
    serviceMenu->setObjectName(QStringLiteral("aiServiceMenu"));

    QAction *settingsAct = serviceMenu->addAction(tr("⚙ Настройки ИИ, моделей и приватности (DLP)…"), this, [this]() {
        if (mChatDock) mChatDock->openSettings(0);
    });
    settingsAct->setObjectName(QStringLiteral("aiActionSettings"));
    settingsAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));

    QMenu *securitySubMenu = serviceMenu->addMenu(tr("🛡️ Безопасность"));
    securitySubMenu->setObjectName(QStringLiteral("aiSecuritySubMenu"));

    QAction *secAuditAct = securitySubMenu->addAction(tr("🛡️ Аудит безопасности и отчёт ИБ…"), this, [this]() {
        openSecurityAuditTool();
    });
    secAuditAct->setObjectName(QStringLiteral("aiActionSecurityAudit"));

    QAction *privacyAct = securitySubMenu->addAction(tr("🔒 Настройки приватности и DLP…"), this, [this]() {
        if (mChatDock) mChatDock->openSettings(1);
    });
    privacyAct->setObjectName(QStringLiteral("aiActionPrivacySettings"));

    QAction *qualityAct = serviceMenu->addAction(tr("📊 Мониторинг качества и телеметрия (W7/W8)…"), this, [this]() {
        openQualityMonitorTool();
    });
    qualityAct->setObjectName(QStringLiteral("aiActionStandaloneQuality"));
    qualityAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Q")));

    // ── Вид ─────────────────────────────────────────────────────────────────
    QMenu *viewMenu = menuBar()->addMenu(tr("&Вид"));

    mToggleExplorerAct = viewMenu->addAction(tr("Проводник рабочих файлов"));
    mToggleExplorerAct->setCheckable(true);
    mToggleExplorerAct->setChecked(true);
    mToggleExplorerAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+B")));
    connect(mToggleExplorerAct, &QAction::toggled, this, [this](bool visible) {
        if (mExplorer) mExplorer->setVisible(visible);
    });

    mTogglePreviewAct = viewMenu->addAction(tr("Панель предпросмотра"));
    mTogglePreviewAct->setObjectName(QStringLiteral("aiActionTogglePreview"));
    mTogglePreviewAct->setCheckable(true);
    mTogglePreviewAct->setShortcuts({
        QKeySequence(QStringLiteral("Ctrl+Shift+P")),
        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key(0x0417)), // Russian Cyrillic 'З' (same physical VK_P)
        QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key(0x0437)), // Russian Cyrillic 'з'
    });
    mTogglePreviewAct->setShortcutContext(Qt::ApplicationShortcut);
    addAction(mTogglePreviewAct);
    connect(mTogglePreviewAct, &QAction::toggled, this, [this](bool visible) {
        mPreviewDismissed = !visible;
        setPreviewVisible(visible);
    });
    // Handle physical Ctrl+Shift+VK_P (0x50) at the native Win32 WM_KEYDOWN level so it works
    // identically under English, Russian, or any other keyboard layout, and works via direct
    // PostMessage without requiring global SendInput or foreground focus stealing.
#ifdef Q_OS_WIN
    struct PreviewVkPNativeFilter final : QObject, QAbstractNativeEventFilter {
        QPointer<QWidget> win;
        QPointer<QAction> act;
        bool postedCtrl = false;
        bool postedShift = false;
        PreviewVkPNativeFilter(QWidget *w, QAction *a) : QObject(w), win(w), act(a) {
            if (qApp) qApp->installNativeEventFilter(this);
        }
        ~PreviewVkPNativeFilter() override {
            if (qApp) qApp->removeNativeEventFilter(this);
        }
        bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override {
            if (eventType != "windows_generic_MSG" || !win || !act || !message) return false;
            const MSG *msg = static_cast<const MSG *>(message);
            if (msg->message != WM_KEYDOWN && msg->message != WM_SYSKEYDOWN
                && msg->message != WM_KEYUP && msg->message != WM_SYSKEYUP) {
                return false;
            }
            if (!win->testAttribute(Qt::WA_WState_Created)) return false;
            const HWND topHwnd = reinterpret_cast<HWND>(win->effectiveWinId());
            if (!topHwnd || (msg->hwnd != topHwnd && !IsChild(topHwnd, msg->hwnd))) return false;
            if (msg->message == WM_KEYDOWN || msg->message == WM_SYSKEYDOWN) {
                if (msg->wParam == VK_CONTROL) { postedCtrl = true; return false; }
                if (msg->wParam == VK_SHIFT) { postedShift = true; return false; }
                if (msg->wParam == 0x50 /* VK_P */ && (msg->lParam & 0x40000000) == 0) {
                    const bool ctrl = postedCtrl || ((GetKeyState(VK_CONTROL) & 0x8000) != 0);
                    const bool shift = postedShift || ((GetKeyState(VK_SHIFT) & 0x8000) != 0);
                    const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
                    if (ctrl && shift && !alt) {
                        QMetaObject::invokeMethod(act, &QAction::toggle, Qt::QueuedConnection);
                        if (result) *result = 0;
                        return true;
                    }
                }
            } else if (msg->message == WM_KEYUP || msg->message == WM_SYSKEYUP) {
                if (msg->wParam == VK_CONTROL) { postedCtrl = false; return false; }
                if (msg->wParam == VK_SHIFT) { postedShift = false; return false; }
            }
            return false;
        }
    };
    new PreviewVkPNativeFilter(this, mTogglePreviewAct);
#endif

    viewMenu->addSeparator();

    QMenu *themeMenu = viewMenu->addMenu(tr("Тема оформления"));
    mThemeGroup = new QActionGroup(this);
    mThemeGroup->setExclusive(true);

    const int curTheme = AiStandaloneHostBridge::instance().themeMode();
    auto addThemeAct = [&](const QString &label, int mode) {
        QAction *a = themeMenu->addAction(label);
        a->setCheckable(true);
        a->setChecked(curTheme == mode);
        mThemeGroup->addAction(a);
        connect(a, &QAction::triggered, this, [mode]() {
            AiStandaloneHostBridge::instance().setThemeMode(mode);
        });
    };
    addThemeAct(tr("Системная (как в Windows)"), AiStandaloneHostBridge::SystemTheme);
    addThemeAct(tr("Светлая"), AiStandaloneHostBridge::LightTheme);
    addThemeAct(tr("Тёмная"), AiStandaloneHostBridge::DarkTheme);

    // ── Справка ─────────────────────────────────────────────────────────────
    QMenu *helpMenu = menuBar()->addMenu(tr("&Справка"));
    helpMenu->addAction(tr("📘 Инженерное руководство AiCore"), this, [this]() {
        if (mChatDock) mChatDock->openDomainGuide();
    });
    QAction *wizardAct = helpMenu->addAction(tr("🧭 Мастер быстрой настройки и проверка окружения…"),
                                             this, [this]() { openFirstRunWizard(); });
    wizardAct->setObjectName(QStringLiteral("aiActionFirstRunWizard"));
    helpMenu->addSeparator();
    helpMenu->addAction(tr("О программе AiEngineer…"), this, &AiStandaloneMainWindow::onShowAbout);
}

void AiStandaloneMainWindow::setupStatusBar()
{
    auto makePill = [this](const QString &tip) -> QPushButton * {
        auto *btn = new QPushButton(statusBar());
        btn->setFlat(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setToolTip(tip);
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { min-height: 20px; padding: 2px 8px; border-radius: 4px; font-size: 8.5pt; }"
            "QPushButton:hover { background-color: rgba(59, 130, 246, 0.16); }"));
        statusBar()->addPermanentWidget(btn);
        return btn;
    };

    mPreviewStatusBtn = makePill(tr("Показать или скрыть панель предпросмотра (Ctrl+Shift+P)"));
    mPreviewStatusBtn->setObjectName(QStringLiteral("aiPreviewStatusBtn"));
    mPreviewStatusBtn->setText(tr("👁 Предпросмотр"));
    connect(mPreviewStatusBtn, &QPushButton::clicked, this, [this]() {
        if (mTogglePreviewAct) mTogglePreviewAct->toggle();
    });

    mTwinStatusBtn = makePill(tr("Статус Project Twin (project_twin.json). Нажмите, чтобы проверить синхронизацию."));
    mTwinStatusBtn->setObjectName(QStringLiteral("aiTwinStatusBtn"));
    mTwinStatusBtn->setVisible(false);
    connect(mTwinStatusBtn, &QPushButton::clicked, this, &AiStandaloneMainWindow::onCheckProjectTwinSyncClicked);

    mToolsStatusBtn = makePill(tr("Открыть инженерное руководство AiCore и список инструментов"));
    mToolsStatusBtn->setObjectName(QStringLiteral("aiToolsStatusBtn"));
    connect(mToolsStatusBtn, &QPushButton::clicked, this, [this]() {
        if (mChatDock) mChatDock->openDomainGuide();
    });

    mSecurityStatusBtn = makePill(tr("Открыть Центр аудита безопасности и отчёт ИБ"));
    mSecurityStatusBtn->setObjectName(QStringLiteral("aiSecurityStatusBtn"));
    connect(mSecurityStatusBtn, &QPushButton::clicked, this, [this]() {
        openSecurityAuditTool();
    });

    mQualityStatusBtn = makePill(tr("Локальный мониторинг качества и телеметрии (W7/W8) — Ctrl+Shift+Q"));
    mQualityStatusBtn->setObjectName(QStringLiteral("aiQualityStatusBtn"));
    connect(mQualityStatusBtn, &QPushButton::clicked, this, [this]() {
        openQualityMonitorTool();
    });

    mDwgStatusBtn = makePill(tr("Нажмите для диагностики CAD/DWG-ядра (AiDwgCore и AutoCAD)"));
    mDwgStatusBtn->setObjectName(QStringLiteral("aiDwgStatusBtn"));
    connect(mDwgStatusBtn, &QPushButton::clicked, this, &AiStandaloneMainWindow::onShowDwgCapabilities);

    mMcpStatusBtn = makePill(tr("Нажмите, чтобы скопировать путь локального MCP Named Pipe"));
    mMcpStatusBtn->setObjectName(QStringLiteral("aiMcpStatusBtn"));
    connect(mMcpStatusBtn, &QPushButton::clicked, this, &AiStandaloneMainWindow::onCopyMcpPipeInfo);

    mSchedStatusBtn = makePill(tr("Открыть менеджер расписаний (Cron)"));
    mSchedStatusBtn->setObjectName(QStringLiteral("aiSchedStatusBtn"));
    mSchedStatusBtn->setVisible(false);
    connect(mSchedStatusBtn, &QPushButton::clicked, this, [this]() {
        if (mChatDock) mChatDock->openSchedulesManagerDialog();
    });
}

void AiStandaloneMainWindow::onCheckProjectTwinSyncClicked()
{
    if (mChatDock && !mChatDock->activeAttachedFolders().isEmpty()) {
        mChatDock->checkActiveFolderTwinSync(true);
    } else if (mExplorer && !mExplorer->rootFolder().isEmpty()) {
        const QString root = mExplorer->rootFolder();
        const QString twinPath = AiProjectTwinSync::findProjectTwinInFolder(root, false);
        if (!twinPath.isEmpty() && mChatDock) {
            mChatDock->attachLocalFolders(QStringList{root});
            mChatDock->checkActiveFolderTwinSync(true);
        } else {
            statusBar()->showMessage(
                tr("Project Twin (project_twin.json) не найден в прикреплённой или рабочей папке."),
                5000);
        }
    } else {
        statusBar()->showMessage(
            tr("Project Twin (project_twin.json) не найден в прикреплённой или рабочей папке."),
            5000);
    }
    updateStatusBarIndicators();
}

void AiStandaloneMainWindow::updateStatusBarIndicators()
{
    if (mTwinStatusBtn) {
        bool showTwin = false;
        bool inSync = false;
        bool hasError = false;
        QString summary;
        QString tip;
        if (mChatHasTwinStatus && !mChatTwinSummary.isEmpty()) {
            showTwin = true;
            inSync = mChatTwinInSync;
            hasError = !inSync && mChatTwinSummary.contains(tr("ошибка"), Qt::CaseInsensitive);
            summary = mChatTwinSummary;
            tip = mChatTwinTooltip;
        } else if (mExplorer && !mExplorer->rootFolder().isEmpty()) {
            const QString root = mExplorer->rootFolder();
            const QString twinPath = AiProjectTwinSync::findProjectTwinInFolder(root, false);
            if (!twinPath.isEmpty()) {
                showTwin = true;
                const QString explicitRoot =
                    (QFileInfo(root).fileName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) != 0)
                        ? root
                        : QString();
                const AiProjectSyncReport rep = AiProjectTwinSync::checkProjectSyncFromFile(twinPath, explicitRoot);
                if (!rep.ok) {
                    hasError = true;
                    summary = tr("⚠️ Twin: ошибка");
                    tip = tr("Project Twin: %1\nОшибка: %2\nНажмите, чтобы проверить синхронизацию.")
                              .arg(QDir::toNativeSeparators(twinPath), rep.error);
                } else {
                    inSync = rep.inSync;
                    summary = inSync
                        ? tr("🧩 Twin: IN_SYNC (%1/%2)").arg(rep.upToDateCount).arg(rep.totalArtifacts)
                        : tr("🧩 Twin: OUT_OF_SYNC (%1/%2)").arg(rep.upToDateCount).arg(rep.totalArtifacts);
                    tip = tr("Project Twin в рабочей папке: %1\nАктуальны: %2/%3 · устарело: %4 · отсутствует: %5\nНажмите, чтобы проверить синхронизацию.")
                              .arg(QDir::toNativeSeparators(twinPath))
                              .arg(rep.upToDateCount)
                              .arg(rep.totalArtifacts)
                              .arg(rep.staleCount)
                              .arg(rep.missingCount);
                }
            }
        }
        if (showTwin) {
            const AiDialogPalette pal = AiDialogTheme::palette(AiDialogTheme::isDark(this));
            const QString fg = (hasError ? pal.danger : inSync ? pal.success : pal.warn).name();
            mTwinStatusBtn->setText(summary);
            mTwinStatusBtn->setToolTip(tip);
            mTwinStatusBtn->setStyleSheet(QStringLiteral(
                "QPushButton { padding: 1px 8px; border-radius: 4px; font-size: 8.5pt; font-weight: 600; color: %1; }"
                "QPushButton:hover { background-color: rgba(59, 130, 246, 0.16); }").arg(fg));
            mTwinStatusBtn->setVisible(true);
        } else {
            mTwinStatusBtn->setVisible(false);
        }
    }

    if (mToolsStatusBtn && mService) {
        const int toolCount = mService->toolDefinitions().size();
        mToolsStatusBtn->setText(tr("🤖 AiCore · %1 инстр.").arg(toolCount));
    }

    if (mSecurityStatusBtn) {
        const quint64 gen = AiSecurityAuditCenter::instance().generation();
        if (mSecurityStatusBtn->text().isEmpty() || gen != mLastAuditGeneration) {
            mLastAuditGeneration = gen;
            const AiSecurityAuditSummary sum = AiSecurityAuditCenter::instance().computeSummary();
            const QString modeTxt = AiPrivacyShield::isLocalPilotProfile()
                ? tr("Локальный")
                : tr("Защита");
            mSecurityStatusBtn->setText(
                tr("🛡️ %1 · DLP: %2 · Блок: %3")
                    .arg(modeTxt)
                    .arg(sum.totalMaskedOccurrences)
                    .arg(sum.blockedCount));
            mSecurityStatusBtn->setToolTip(
                tr("Событий аудита: %1 (разрешено: %2, заблокировано: %3)\n"
                   "Замаскировано фрагментов DLP: %4 · Цепочка SHA-256: %5\n"
                   "Нажмите, чтобы открыть отчёт аудита ИБ.")
                    .arg(sum.totalEvents)
                    .arg(sum.allowedCount)
                    .arg(sum.blockedCount)
                    .arg(sum.totalMaskedOccurrences)
                    .arg(sum.chainIntegrity.valid ? tr("OK") : tr("НАРУШЕНИЕ")));
        }
    }

    if (mQualityStatusBtn && mQualityMonitor) {
        if (!mQualityMonitor->isEnabled()) {
            mQualityStatusBtn->setText(tr("📊 Качество: выкл."));
            mQualityStatusBtn->setToolTip(tr("Локальный мониторинг W7/W8 выключен. Нажмите для настройки (Ctrl+Shift+Q)."));
        } else {
            const auto st = mQualityMonitor->deliveryStats();
            mQualityStatusBtn->setText(tr("📊 W7/W8: +%1 / !%2")
                                           .arg(st.accepted)
                                           .arg(st.anomaliesSaved));
            mQualityStatusBtn->setToolTip(
                tr("Локальный мониторинг активен (%1)\nПринято оценок: %2 · Повторов: %3 · Батчей W7: %4 · Аномалий: %5\nНажмите для открытия сводки (Ctrl+Shift+Q).")
                    .arg(QDir::toNativeSeparators(mQualityMonitor->directory()))
                    .arg(st.accepted).arg(st.duplicates)
                    .arg(st.metricsBatchesSaved).arg(st.anomaliesSaved));
        }
    }

    if (mDwgStatusBtn) {
        const QString coreExe = AiDwgEngine::findDwgCoreExe();
        if (!coreExe.isEmpty()) {
            mDwgStatusBtn->setText(tr("📐 AiDwgCore: готов"));
            mDwgStatusBtn->setToolTip(tr("AiDwgCore найден: %1\nНажмите для подробностей.").arg(coreExe));
        } else {
            mDwgStatusBtn->setText(tr("⚠ AiDwgCore не найден"));
            mDwgStatusBtn->setToolTip(tr("Соберите ai_core/dwg_core/AiDwgCore.csproj или задайте AICORE_DWG_CORE."));
        }
    }

    if (mMcpStatusBtn && mBridge) {
        if (AiPrivacyShield::isLocalPilotProfile()) {
            mMcpStatusBtn->setText(tr("🔒 Локальный пилот (сеть/мост откл.)"));
            mMcpStatusBtn->setToolTip(tr("Режим принудительного локального пилота: MCP-мост, расписания, веб и внешние ИИ отключены."));
        } else if (mBridge->isRunning()) {
            mMcpStatusBtn->setText(tr("🔌 MCP: %1").arg(mBridge->serverName()));
            mMcpStatusBtn->setToolTip(tr("Локальный MCP Named Pipe: %1\nНажмите, чтобы скопировать.")
                                          .arg(mBridge->fullPipePath()));
        } else {
            mMcpStatusBtn->setText(tr("🔌 MCP: выкл."));
        }
    }

    if (mSchedStatusBtn && mScheduler) {
        const int activeCnt = mScheduler->activeTaskCount();
        if (AiPrivacyShield::isLocalPilotProfile() || activeCnt <= 0) {
            mSchedStatusBtn->setVisible(false);
        } else {
            const QDateTime now = QDateTime::currentDateTime();
            AiScheduledTask nearest;
            QDateTime nearestWhen;
            if (mScheduler->nextUpcomingTask(nearest, nearestWhen, now)) {
                mSchedStatusBtn->setText(tr("⏰ Расписание: %1 (след. %2)").arg(activeCnt).arg(nearest.humanNextRun(now)));
            } else {
                mSchedStatusBtn->setText(tr("⏰ Расписание: %1").arg(activeCnt));
            }
            mSchedStatusBtn->setVisible(true);
        }
    }
}

void AiStandaloneMainWindow::applyTheme()
{
    const bool dark = AiStandaloneHostBridge::instance().isEffectiveDarkTheme();
    if (mExplorer) {
        mExplorer->applyTheme(dark);
    }
    if (mIfc3dViewerWidget) {
        mIfc3dViewerWidget->applyTheme(dark);
    }
    if (mPreviewPane) {
        mPreviewPane->applyTheme(dark);
    }
    if (mQualityWidget) {
        mQualityWidget->applyTheme(dark);
    }
}

void AiStandaloneMainWindow::openInitialPaths(const QStringList &paths)
{
    QStringList files;
    QStringList folders;
    for (const QString &raw : paths) {
        const QFileInfo fi(raw.trimmed());
        if (!fi.exists()) continue;
        const QString abs = QDir::toNativeSeparators(fi.absoluteFilePath());
        if (fi.isDir()) {
            folders.append(abs);
        } else if (fi.isFile()) {
            files.append(abs);
        }
    }
    if (!folders.isEmpty() && mExplorer) {
        mExplorer->setRootFolder(folders.first());
        if (mChatDock) mChatDock->attachLocalFolders(folders);
    }
    if (!files.isEmpty()) {
        if (folders.isEmpty() && mExplorer) {
            mExplorer->setRootFolder(QFileInfo(files.first()).absolutePath());
        }
        if (mChatDock) mChatDock->attachLocalFiles(files);
    }
}

void AiStandaloneMainWindow::onOpenWorkspaceFolder()
{
    const QString picked = QFileDialog::getExistingDirectory(
        this,
        tr("Выберите рабочую папку на диске"),
        mExplorer ? mExplorer->rootFolder() : QDir::homePath(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (!picked.isEmpty() && mExplorer) {
        mExplorer->setRootFolder(picked);
        if (mToggleExplorerAct && !mToggleExplorerAct->isChecked()) {
            mToggleExplorerAct->setChecked(true);
        }
    }
}

void AiStandaloneMainWindow::onAttachFilesFromDisk()
{
    const QString startDir = mExplorer ? mExplorer->rootFolder() : QDir::homePath();
    const QStringList files = QFileDialog::getOpenFileNames(
        this,
        tr("Выберите файлы для передачи ИИ-инженеру"),
        startDir,
        tr("Инженерные файлы (*.dwg *.dxf *.docx *.doc *.rtf *.xlsx *.xls *.pdf *.ifc *.obj *.stl *.png *.jpg *.jpeg *.tif *.tiff *.bmp *.txt *.csv *.json *.md);;Все файлы (*.*)"));
    if (!files.isEmpty() && mChatDock) {
        mChatDock->attachLocalFiles(files);
    }
}

void AiStandaloneMainWindow::onOpenDwgInStudio()
{
    const QString startDir = mExplorer ? mExplorer->rootFolder() : QDir::homePath();
    const QString dwgPath = QFileDialog::getOpenFileName(
        this,
        tr("Выберите чертёж DWG / DXF для интерактивной CAD-студии"),
        startDir,
        tr("Чертежи AutoCAD (*.dwg *.dxf);;Все файлы (*.*)"));
    if (!dwgPath.isEmpty() && mChatDock) {
        mChatDock->openDrawingMarkupForFile(dwgPath);
    }
}

void AiStandaloneMainWindow::onOpenMarkdownFile(const QString &filePath)
{
    if (filePath.trimmed().isEmpty()) {
        if (mChatDock) mChatDock->openMarkdownFile();
        return;
    }
    AiMarkdownViewerDialog dlg(QFileInfo(filePath).fileName(), this);
    dlg.viewer()->setEditable(true);
    dlg.viewer()->openLocalFile(filePath);
    dlg.exec();
}

void AiStandaloneMainWindow::onShowDwgCapabilities()
{
    const QJsonObject caps = AiDwgEngine::capabilities();
    const QString pretty = QString::fromUtf8(QJsonDocument(caps).toJson(QJsonDocument::Indented));
    QMessageBox box(this);
    box.setWindowTitle(tr("Диагностика CAD / DWG-ядра (AiDwgCore)"));
    box.setIcon(QMessageBox::Information);
    box.setText(tr("Состояние автономного чертёжного движка AiDwgCore и резервного AutoCAD Core Console:"));
    box.setInformativeText(QStringLiteral("<pre>%1</pre>").arg(pretty.toHtmlEscaped()));
    box.exec();
}

void AiStandaloneMainWindow::onCopyMcpPipeInfo()
{
    if (!mBridge || !mBridge->isRunning()) {
        QMessageBox::information(this, tr("MCP-мост"), tr("Локальный MCP-мост не запущен."));
        return;
    }
    const QString pipe = mBridge->fullPipePath();
    if (QClipboard *cb = QApplication::clipboard()) {
        cb->setText(pipe);
    }
    statusBar()->showMessage(tr("Путь MCP Named Pipe скопирован: %1").arg(pipe), 5000);
}

void AiStandaloneMainWindow::onShowAbout()
{
    const int toolsCnt = mService ? mService->toolDefinitions().size() : 0;
    QMessageBox::about(
        this,
        tr("О программе AiEngineer"),
        tr("<h3>AiEngineer (AiCore Standalone)</h3>"
           "<p>Автономный десктопный ИИ-инженер на базе переиспользуемого SDK <b>AiCore + AiCoreUi + AiDwgCore</b>.</p>"
           "<ul>"
           "<li><b>Word ГОСТ Pro</b> — сборка, ревью с примечаниями и Track Changes, правка, склейка</li>"
           "<li><b>Excel Pro</b> — аудит формул, ВОР, спецификации с живыми формулами</li>"
           "<li><b>DWG / DXF (AiDwgCore)</b> — черчение (JS CAD + CSG + ГОСТ/СПДС), нормоконтроль, рендер, diff, интерактивная CAD-студия</li>"
           "<li><b>OpenBIM IFC</b> — входной контроль МГЭ/СП 333, ВОР, экспликация, GlobalId diff</li>"
           "<li><b>PDF / 783/пр / ИУЛ</b> — инспекция томов, MD5/CRC32, ответы на замечания экспертизы</li>"
           "<li><b>Безопасность и автоматизация</b> — DPAPI-хранилище ключей, обратимый DLP-щит, Cron-расписания, MCP-мост</li>"
           "</ul>"
           "<p>Доступно универсальных инструментов: <b>%1</b> (без подключения к внешней БД).</p>")
            .arg(toolsCnt));
}

void AiStandaloneMainWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (event && event->mimeData() && event->mimeData()->hasUrls()) {
        for (const QUrl &u : event->mimeData()->urls()) {
            if (u.isLocalFile()) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    QMainWindow::dragEnterEvent(event);
}

void AiStandaloneMainWindow::dropEvent(QDropEvent *event)
{
    if (!event || !event->mimeData() || !event->mimeData()->hasUrls()) {
        QMainWindow::dropEvent(event);
        return;
    }
    QStringList files;
    QStringList folders;
    for (const QUrl &u : event->mimeData()->urls()) {
        if (!u.isLocalFile()) continue;
        const QFileInfo fi(u.toLocalFile());
        if (!fi.exists()) continue;
        if (fi.isDir()) {
            folders.append(QDir::toNativeSeparators(fi.absoluteFilePath()));
        } else if (fi.isFile()) {
            files.append(QDir::toNativeSeparators(fi.absoluteFilePath()));
        }
    }
    if (!files.isEmpty() && mChatDock) mChatDock->attachLocalFiles(files);
    if (!folders.isEmpty() && mChatDock) mChatDock->attachLocalFolders(folders);
    if (!files.isEmpty() || !folders.isEmpty()) {
        event->acceptProposedAction();
    }
}

void AiStandaloneMainWindow::restoreWindowState()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings st(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);

    const QByteArray geom = st.value(QStringLiteral("standalone/window_geometry")).toByteArray();
    if (!geom.isEmpty()) restoreGeometry(geom);

    const QByteArray split = st.value(QStringLiteral("standalone/splitter_state")).toByteArray();
    if (!split.isEmpty() && mSplitter) mSplitter->restoreState(split);

    const bool showExp = st.value(QStringLiteral("standalone/show_explorer"), true).toBool();
    if (mToggleExplorerAct) mToggleExplorerAct->setChecked(showExp);
    if (mExplorer) mExplorer->setVisible(showExp);

    const QString savedDir = st.value(QStringLiteral("standalone/workspace_folder")).toString().trimmed();
    if (!savedDir.isEmpty() && QDir(savedDir).exists() && mExplorer) {
        mExplorer->setRootFolder(savedDir);
    }
}

void AiStandaloneMainWindow::saveWindowState()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings st(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);

    st.setValue(QStringLiteral("standalone/window_geometry"), saveGeometry());
    if (mPreviewPane && !mPreviewPane->isHidden()) {
        st.setValue(QStringLiteral("standalone/preview_width"), mPreviewPane->width());
    }
    // The saved layout covers explorer + chat; a three-pane state would not fit the next start.
    if (mSplitter && mSplitter->count() == 2) {
        st.setValue(QStringLiteral("standalone/splitter_state"), mSplitter->saveState());
    }
    if (mExplorer) {
        st.setValue(QStringLiteral("standalone/show_explorer"), mExplorer->isVisible());
        st.setValue(QStringLiteral("standalone/workspace_folder"), mExplorer->rootFolder());
    }
}

void AiStandaloneMainWindow::closeEvent(QCloseEvent *event)
{
    QStringList lost;
    if (const int running = mChatDock ? mChatDock->runningSessionsCount() : 0) {
        lost << tr("Работа ещё идёт (сессий: %1). Если закрыть окно, она прервётся. Уже сохранённые файлы останутся.").arg(running);
    }
    for (const QString &draft : mChatDock ? mChatDock->unsentDrafts() : QStringList()) {
        const QString line = draft.simplified();
        lost << tr("Набранный текст не отправлен и пропадёт: «%1»").arg(line.size() > 80 ? line.left(79) + QStringLiteral("…") : line);
        if (lost.size() == 5) break;
    }
    if (!lost.isEmpty() && !AiDialogTheme::confirm(this, tr("Закрыть программу"), lost.join(QStringLiteral("\n\n")),
                                                   tr("Закрыть программу?"), tr("Закрыть"), tr("Остаться"))) {
        event->ignore();
        return;
    }
    saveWindowState();
    if (mQualityMonitor) mQualityMonitor->shutdown();
    for (QDialog *dlg : {mChangeRegisterDialog.data(),
                         mSecurityAuditDialog.data(),
                         mKnowledgeBrowserDialog.data(),
                         mOfficeStudioDialog.data(),
                         mIfc3dViewerDialog.data(),
                         mQualityDialog.data()}) {
        if (dlg) dlg->close();
    }
    if (mScheduler) mScheduler->stop();
    if (mBridge) mBridge->stop();
    AiDwgEngine::shutdownServer();
    QMainWindow::closeEvent(event);
}
