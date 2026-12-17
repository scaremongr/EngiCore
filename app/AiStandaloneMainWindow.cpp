#include "AiStandaloneMainWindow.h"
#include "AiStandaloneHostBridge.h"
#include "AiWorkspaceExplorer.h"

#include "AiAgentService.h"
#include "AiBridgeServer.h"
#include "AiChangeRegisterWidget.h"
#include "AiChatDockWidget.h"
#include "AiDwgEngine.h"
#include "AiKnowledgeBrowserWidget.h"
#include "AiMarkdownViewer.h"
#include "AiOfficeStudioWidget.h"
#include "AiPrivacyShield.h"
#include "AiSchedulerManager.h"
#include "AiSecurityAuditWidget.h"
#include "security/AiSecurityAuditCenter.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QStatusBar>
#include <QTabWidget>
#include <QTimer>
#include <QUrl>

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

    mStatusRefreshTimer = new QTimer(this);
    mStatusRefreshTimer->setInterval(60000);
    connect(mStatusRefreshTimer, &QTimer::timeout,
            this, &AiStandaloneMainWindow::updateStatusBarIndicators);
    mStatusRefreshTimer->start();

    updateStatusBarIndicators();
    if (!AiPrivacyShield::isLocalPilotProfile()) {
        mScheduler->start();
    }
}

AiStandaloneMainWindow::~AiStandaloneMainWindow()
{
    if (mScheduler) mScheduler->stop();
    if (mBridge) mBridge->stop();
    AiDwgEngine::shutdownServer();
}

void AiStandaloneMainWindow::setupCentralLayout()
{
    mSplitter = new QSplitter(Qt::Horizontal, this);
    mSplitter->setChildrenCollapsible(false);
    mSplitter->setHandleWidth(4);

    mExplorer = new AiWorkspaceExplorer(mSplitter);
    mCenterTabs = new QTabWidget(mSplitter);
    mChatDock = new AiChatDockWidget(mService, mBridge, mCenterTabs, mScheduler);
    mChatDock->setEmbeddedMode(true);
    mChangeRegisterWidget = new AiChangeRegisterWidget(mCenterTabs);
    mSecurityAuditWidget = new AiSecurityAuditWidget(mCenterTabs);
    mKnowledgeBrowserWidget = new AiKnowledgeBrowserWidget(QString(), mCenterTabs);
    mOfficeStudioWidget = new AiOfficeStudioWidget(mCenterTabs);

    mCenterTabs->addTab(mChatDock, tr("💬 Чат ИИ-инженера"));
    mCenterTabs->addTab(mChangeRegisterWidget, tr("📋 Ведомость изменений (без чата)"));
    mCenterTabs->addTab(mSecurityAuditWidget, tr("🛡️ Аудит безопасности"));
    mCenterTabs->addTab(mKnowledgeBrowserWidget, tr("📚 База знаний (FTS5)"));
    mCenterTabs->addTab(mOfficeStudioWidget, tr("📄 Office-студия"));
    if (AiPrivacyShield::isLocalPilotProfile()) {
        mCenterTabs->setCurrentIndex(1);
    }
    connect(mCenterTabs, &QTabWidget::currentChanged, this, [this](int idx) {
        if (!mCenterTabs) return;
        if (mSecurityAuditWidget && mCenterTabs->widget(idx) == mSecurityAuditWidget) {
            mSecurityAuditWidget->refreshNow();
        } else if (mKnowledgeBrowserWidget && mCenterTabs->widget(idx) == mKnowledgeBrowserWidget) {
            mKnowledgeBrowserWidget->refreshNow();
        }
    });

    mSplitter->addWidget(mExplorer);
    mSplitter->addWidget(mCenterTabs);
    mSplitter->setStretchFactor(0, 0);
    mSplitter->setStretchFactor(1, 1);
    mSplitter->setSizes({300, 1040});

    setCentralWidget(mSplitter);

    connect(mExplorer, &AiWorkspaceExplorer::attachFilesRequested,
            this, [this](const QStringList &files) {
        if (mChatDock) mChatDock->attachLocalFiles(files);
    });
    connect(mExplorer, &AiWorkspaceExplorer::addToPreviousRevisionRequested,
            this, [this](const QStringList &files) {
        if (mChangeRegisterWidget) {
            mChangeRegisterWidget->addPreviousFiles(files);
            if (mCenterTabs) mCenterTabs->setCurrentWidget(mChangeRegisterWidget);
        }
    });
    connect(mExplorer, &AiWorkspaceExplorer::addToCurrentRevisionRequested,
            this, [this](const QStringList &files) {
        if (mChangeRegisterWidget) {
            mChangeRegisterWidget->addCurrentFiles(files);
            if (mCenterTabs) mCenterTabs->setCurrentWidget(mChangeRegisterWidget);
        }
    });
    connect(mChangeRegisterWidget, &AiChangeRegisterWidget::openDwgSourceRequested,
            this, [this](const QString &dwgPath, const QString &, const QString &) {
        if (mChatDock && !dwgPath.isEmpty()) {
            mChatDock->openDrawingMarkupForFile(dwgPath);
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
    connect(mExplorer, &AiWorkspaceExplorer::openMarkdownRequested,
            this, &AiStandaloneMainWindow::onOpenMarkdownFile);
    connect(mExplorer, &AiWorkspaceExplorer::rootFolderChanged,
            this, [this](const QString &folder) {
        const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
        QSettings st(id.settingsOrg, id.settingsApp);
        st.setValue(QStringLiteral("standalone/workspace_folder"), folder);
        statusBar()->showMessage(tr("Рабочая папка: %1").arg(QDir::toNativeSeparators(folder)), 4000);
    });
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

    QAction *settingsAct = toolsMenu->addAction(tr("⚙ Настройки ИИ, моделей и приватности (DLP)…"), this, [this]() {
        if (mChatDock) mChatDock->openSettings(0);
    });
    settingsAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));

    toolsMenu->addAction(tr("🔒 Настройки приватности и DLP…"), this, [this]() {
        if (mChatDock) mChatDock->openSettings(2);
    });

    toolsMenu->addAction(tr("🛡️ Аудит безопасности и отчёт ИБ…"), this, [this]() {
        if (mCenterTabs && mSecurityAuditWidget) {
            mSecurityAuditWidget->refreshNow();
            mCenterTabs->setCurrentWidget(mSecurityAuditWidget);
        }
    });

    toolsMenu->addAction(tr("📚 База знаний и хранилище (FTS5 / TTL)…"), this, [this]() {
        if (mCenterTabs && mKnowledgeBrowserWidget) {
            mKnowledgeBrowserWidget->refreshNow();
            mCenterTabs->setCurrentWidget(mKnowledgeBrowserWidget);
        }
    });

    toolsMenu->addSeparator();

    toolsMenu->addAction(tr("📋 Ведомость изменений и сверка (без чата)…"), this, [this]() {
        if (mCenterTabs && mChangeRegisterWidget) {
            mCenterTabs->setCurrentWidget(mChangeRegisterWidget);
        }
    });

    toolsMenu->addAction(tr("📄 Office-студия (Word · Excel · PDF · Сборка тома)…"), this, [this]() {
        if (mCenterTabs && mOfficeStudioWidget) {
            mOfficeStudioWidget->setActiveTab(0);
            mCenterTabs->setCurrentWidget(mOfficeStudioWidget);
        }
    });

    toolsMenu->addAction(tr("📦 Мастер сборки тома (PDF + Манифест)…"), this, [this]() {
        if (mCenterTabs && mOfficeStudioWidget) {
            mOfficeStudioWidget->setActiveTab(3);
            mCenterTabs->setCurrentWidget(mOfficeStudioWidget);
        }
    });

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

    // ── Вид ─────────────────────────────────────────────────────────────────
    QMenu *viewMenu = menuBar()->addMenu(tr("&Вид"));

    mToggleExplorerAct = viewMenu->addAction(tr("Проводник рабочих файлов"));
    mToggleExplorerAct->setCheckable(true);
    mToggleExplorerAct->setChecked(true);
    mToggleExplorerAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+B")));
    connect(mToggleExplorerAct, &QAction::toggled, this, [this](bool visible) {
        if (mExplorer) mExplorer->setVisible(visible);
    });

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
            "QPushButton { padding: 1px 8px; border-radius: 4px; font-size: 8.5pt; }"
            "QPushButton:hover { background-color: rgba(59, 130, 246, 0.16); }"));
        statusBar()->addPermanentWidget(btn);
        return btn;
    };

    mToolsStatusBtn = makePill(tr("Открыть инженерное руководство AiCore и список инструментов"));
    connect(mToolsStatusBtn, &QPushButton::clicked, this, [this]() {
        if (mChatDock) mChatDock->openDomainGuide();
    });

    mSecurityStatusBtn = makePill(tr("Открыть Центр аудита безопасности и отчёт ИБ"));
    connect(mSecurityStatusBtn, &QPushButton::clicked, this, [this]() {
        if (mCenterTabs && mSecurityAuditWidget) {
            mSecurityAuditWidget->refreshNow();
            mCenterTabs->setCurrentWidget(mSecurityAuditWidget);
        }
    });

    mDwgStatusBtn = makePill(tr("Нажмите для диагностики CAD/DWG-ядра (AiDwgCore и AutoCAD)"));
    connect(mDwgStatusBtn, &QPushButton::clicked, this, &AiStandaloneMainWindow::onShowDwgCapabilities);

    mMcpStatusBtn = makePill(tr("Нажмите, чтобы скопировать путь локального MCP Named Pipe"));
    connect(mMcpStatusBtn, &QPushButton::clicked, this, &AiStandaloneMainWindow::onCopyMcpPipeInfo);

    mSchedStatusBtn = makePill(tr("Открыть менеджер расписаний (Cron)"));
    mSchedStatusBtn->setVisible(false);
    connect(mSchedStatusBtn, &QPushButton::clicked, this, [this]() {
        if (mChatDock) mChatDock->openSchedulesManagerDialog();
    });
}

void AiStandaloneMainWindow::updateStatusBarIndicators()
{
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
        tr("Инженерные файлы (*.dwg *.dxf *.docx *.doc *.rtf *.xlsx *.xls *.pdf *.ifc *.png *.jpg *.jpeg *.tif *.tiff *.bmp *.txt *.csv *.json *.md);;Все файлы (*.*)"));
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
    QSettings st(id.settingsOrg, id.settingsApp);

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
    QSettings st(id.settingsOrg, id.settingsApp);

    st.setValue(QStringLiteral("standalone/window_geometry"), saveGeometry());
    if (mSplitter) st.setValue(QStringLiteral("standalone/splitter_state"), mSplitter->saveState());
    if (mExplorer) {
        st.setValue(QStringLiteral("standalone/show_explorer"), mExplorer->isVisible());
        st.setValue(QStringLiteral("standalone/workspace_folder"), mExplorer->rootFolder());
    }
}

void AiStandaloneMainWindow::closeEvent(QCloseEvent *event)
{
    saveWindowState();
    if (mScheduler) mScheduler->stop();
    if (mBridge) mBridge->stop();
    AiDwgEngine::shutdownServer();
    QMainWindow::closeEvent(event);
}
