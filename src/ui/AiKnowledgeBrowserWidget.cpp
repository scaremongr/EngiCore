#include "AiKnowledgeBrowserWidget.h"
#include "AiDialogTheme.h"
#include "AiHostBridge.h"
#include "AiSessionStore.h"

#include <QAbstractItemView>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

AiKnowledgeBrowserWidget::AiKnowledgeBrowserWidget(const QString &customDbPath, QWidget *parent)
    : QWidget(parent)
    , mCustomDbPath(customDbPath.trimmed())
{
    buildUi();
    refreshNow();
}

QString AiKnowledgeBrowserWidget::dbPath() const
{
    return mCustomDbPath.isEmpty() ? AiSessionStore::knowledgeIndexDbPath() : mCustomDbPath;
}

void AiKnowledgeBrowserWidget::buildUi()
{
    const bool dark = AiDialogTheme::isDark(this);
    AiDialogTheme::apply(this, dark);
    const AiDialogPalette pal = AiDialogTheme::palette(dark);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    mMainTabs = new QTabWidget(this);
    root->addWidget(mMainTabs, 1);

    // ── Tab 0: Versioned Project Knowledge (AG09 / SEC04) ──────────────────
    auto *kbTab = new QWidget(mMainTabs);
    auto *kbLay = new QVBoxLayout(kbTab);
    kbLay->setContentsMargins(6, 6, 6, 6);
    kbLay->setSpacing(6);

    // 1. Classified local storage status & maintenance strip (SEC04)
    auto *storageFrame = new QFrame(kbTab);
    storageFrame->setProperty("aiRole", QStringLiteral("card"));
    auto *storageLay = new QHBoxLayout(storageFrame);
    storageLay->setContentsMargins(10, 6, 8, 6);
    storageLay->setSpacing(8);

    mStorageStatusLabel = new QLabel(storageFrame);
    mStorageStatusLabel->setWordWrap(true);
    auto *migrateBtn = new QPushButton(tr("Миграция сессий"), storageFrame);
    migrateBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Refresh, dark, false, 12));
    migrateBtn->setCursor(Qt::PointingHandCursor);
    connect(migrateBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::onMigrateSessionsClicked);

    auto *purgeBtn = new QPushButton(tr("Очистить просроч."), storageFrame);
    purgeBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Broom, dark, false, 12));
    purgeBtn->setCursor(Qt::PointingHandCursor);
    connect(purgeBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::onPurgeExpiredClicked);

    storageLay->addWidget(mStorageStatusLabel, 1);
    storageLay->addWidget(migrateBtn, 0);
    storageLay->addWidget(purgeBtn, 0);
    kbLay->addWidget(storageFrame);

    // 2. Search & Project Isolation Toolbar (AG09 FTS5)
    auto *searchRow = new QHBoxLayout();
    searchRow->setSpacing(6);

    searchRow->addWidget(new QLabel(tr("Проект ID:"), kbTab));
    mProjectIdSpin = new QSpinBox(kbTab);
    mProjectIdSpin->setRange(1, 999999999);
    mProjectIdSpin->setValue(1);
    connect(mProjectIdSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int) { refreshNow(); });
    searchRow->addWidget(mProjectIdSpin);

    mSearchEdit = new QLineEdit(kbTab);
    mSearchEdit->setClearButtonEnabled(true);
    mSearchEdit->setPlaceholderText(tr("Полнотекстовый поиск FTS5 (например: бетон, ЭОМ, ГОСТ)…"));
    connect(mSearchEdit, &QLineEdit::returnPressed, this, &AiKnowledgeBrowserWidget::refreshNow);
    searchRow->addWidget(mSearchEdit, 1);

    auto *findBtn = new QPushButton(tr("Найти"), kbTab);
    findBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Search, dark, true, 12));
    findBtn->setProperty("aiRole", QStringLiteral("primary"));
    findBtn->setCursor(Qt::PointingHandCursor);
    connect(findBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::refreshNow);
    searchRow->addWidget(findBtn);

    auto *addBtn = new QPushButton(tr("Добавить"), kbTab);
    addBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Plus, dark, false, 12));
    addBtn->setCursor(Qt::PointingHandCursor);
    connect(addBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::onAddEntryClicked);
    searchRow->addWidget(addBtn);

    kbLay->addLayout(searchRow);

    mStatsLabel = new QLabel(kbTab);
    mStatsLabel->setStyleSheet(QStringLiteral("font-size: 8.2pt; color: %1;").arg(pal.textMuted.name()));
    kbLay->addWidget(mStatsLabel);

    // 3. Split View: Left = active search hits; Right = version history + preview + rollback
    auto *splitter = new QSplitter(Qt::Horizontal, kbTab);
    splitter->setChildrenCollapsible(false);

    mHitsTable = new QTableWidget(0, 5, splitter);
    mHitsTable->setHorizontalHeaderLabels({
        tr("ID записи"), tr("Заголовок"), tr("Марки"), tr("Версия"), tr("Режим / Скор")
    });
    AiDialogTheme::styleDataTable(mHitsTable, 26);
    mHitsTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mHitsTable->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    mHitsTable->setColumnWidth(0, 74);
    mHitsTable->setColumnWidth(2, 64);
    mHitsTable->setColumnWidth(3, 56);
    mHitsTable->setColumnWidth(4, 96);
    mHitsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    connect(mHitsTable->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onHitRowChanged(); });
    splitter->addWidget(mHitsTable);

    auto *rightPane = new QWidget(splitter);
    auto *rightLay = new QVBoxLayout(rightPane);
    rightLay->setContentsMargins(0, 0, 0, 0);
    rightLay->setSpacing(6);

    auto *histHdr = new QHBoxLayout();
    auto *histTitle = new QLabel(tr("История версий записи:"), rightPane);
    histTitle->setStyleSheet(QStringLiteral("font-weight: 600;"));
    mRollbackBtn = new QPushButton(tr("Откатить версию"), rightPane);
    mRollbackBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Undo, dark, false, 12));
    mRollbackBtn->setCursor(Qt::PointingHandCursor);
    mRollbackBtn->setEnabled(false);
    connect(mRollbackBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::onRollbackClicked);
    histHdr->addWidget(histTitle, 1);
    histHdr->addWidget(mRollbackBtn, 0);
    rightLay->addLayout(histHdr);

    mHistoryTable = new QTableWidget(0, 4, rightPane);
    mHistoryTable->setHorizontalHeaderLabels({
        tr("Версия"), tr("Статус"), tr("Обновлено"), tr("Источник")
    });
    AiDialogTheme::styleDataTable(mHistoryTable, 25);
    mHistoryTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mHistoryTable->setMaximumHeight(160);
    mHistoryTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
    mHistoryTable->setColumnWidth(0, 56);
    mHistoryTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    mHistoryTable->setColumnWidth(1, 88);
    mHistoryTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    mHistoryTable->setColumnWidth(2, 108);
    mHistoryTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    connect(mHistoryTable->selectionModel(), &QItemSelectionModel::currentRowChanged,
            this, [this](const QModelIndex &, const QModelIndex &) { onHistoryRowChanged(); });
    rightLay->addWidget(mHistoryTable);

    mPreviewEdit = new QPlainTextEdit(rightPane);
    mPreviewEdit->setReadOnly(true);
    mPreviewEdit->setPlaceholderText(tr("Выберите запись или версию для просмотра содержимого..."));
    rightLay->addWidget(mPreviewEdit, 1);

    splitter->addWidget(rightPane);
    splitter->setStretchFactor(0, 56);
    splitter->setStretchFactor(1, 44);
    splitter->setSizes({480, 380});
    kbLay->addWidget(splitter, 1);

    mMainTabs->addTab(kbTab, AiDialogTheme::navIcon(AiIcon::Book, dark, 14), tr("База знаний проекта"));

    // ── Tab 1: Project Semantic Graph & Impact Analysis (W6-1-05) ──────────
    auto *graphTab = new QWidget(mMainTabs);
    auto *graphLay = new QVBoxLayout(graphTab);
    graphLay->setContentsMargins(6, 6, 6, 6);
    graphLay->setSpacing(6);

    auto *dirRow = new QHBoxLayout();
    dirRow->setSpacing(6);
    dirRow->addWidget(new QLabel(tr("Папка комплекта:"), graphTab));
    mGraphDirEdit = new QLineEdit(graphTab);
    mGraphDirEdit->setPlaceholderText(tr("Выберите папку комплекта (DWG/DXF, XLSX, DOCX, PDF, IFC/STEP)…"));
    dirRow->addWidget(mGraphDirEdit, 1);

    auto *browseDirBtn = new QPushButton(tr("Обзор…"), graphTab);
    browseDirBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Folder, dark, false, 12));
    browseDirBtn->setCursor(Qt::PointingHandCursor);
    connect(browseDirBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::onBrowseGraphDirClicked);
    dirRow->addWidget(browseDirBtn);

    auto *reindexBtn = new QPushButton(tr("Индексировать"), graphTab);
    reindexBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Refresh, dark, false, 12));
    reindexBtn->setCursor(Qt::PointingHandCursor);
    connect(reindexBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::reindexProjectGraphNow);
    dirRow->addWidget(reindexBtn);

    auto *healthBtn = new QPushButton(tr("Проверка связей"), graphTab);
    healthBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Activity, dark, false, 12));
    healthBtn->setCursor(Qt::PointingHandCursor);
    connect(healthBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::runProjectGraphHealthNow);
    dirRow->addWidget(healthBtn);
    graphLay->addLayout(dirRow);

    auto *gSearchRow = new QHBoxLayout();
    gSearchRow->setSpacing(6);
    mGraphSearchEdit = new QLineEdit(graphTab);
    mGraphSearchEdit->setClearButtonEnabled(true);
    mGraphSearchEdit->setPlaceholderText(tr("Живой поиск по маркам, шифрам, осям, спецификациям (например: ЩО-2, Н-101, 123-2026-ЭОМ)…"));
    connect(mGraphSearchEdit, &QLineEdit::textChanged, this, &AiKnowledgeBrowserWidget::onGraphSearchChanged);
    connect(mGraphSearchEdit, &QLineEdit::returnPressed, this, &AiKnowledgeBrowserWidget::onGraphSearchChanged);
    gSearchRow->addWidget(mGraphSearchEdit, 1);

    auto *gFindBtn = new QPushButton(tr("Найти в графе"), graphTab);
    gFindBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Search, dark, true, 12));
    gFindBtn->setProperty("aiRole", QStringLiteral("primary"));
    gFindBtn->setCursor(Qt::PointingHandCursor);
    connect(gFindBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::onGraphSearchChanged);
    gSearchRow->addWidget(gFindBtn);
    graphLay->addLayout(gSearchRow);

    mGraphStatsLabel = new QLabel(tr("Укажите папку проекта и нажмите «Индексировать»."), graphTab);
    mGraphStatsLabel->setStyleSheet(QStringLiteral("font-size: 8.2pt; color: %1;").arg(pal.textMuted.name()));
    graphLay->addWidget(mGraphStatsLabel);

    auto *gSplit = new QSplitter(Qt::Horizontal, graphTab);
    gSplit->setChildrenCollapsible(false);

    mGraphTree = new QTreeWidget(gSplit);
    mGraphTree->setHeaderLabels({tr("Сущность / Марка"), tr("Тип"), tr("Точный локатор"), tr("Фрагмент")});
    mGraphTree->setAlternatingRowColors(true);
    mGraphTree->setRootIsDecorated(true);
    mGraphTree->setSelectionMode(QAbstractItemView::SingleSelection);
    mGraphTree->header()->setSectionResizeMode(QHeaderView::Interactive);
    mGraphTree->setColumnWidth(0, 150);
    mGraphTree->setColumnWidth(1, 100);
    mGraphTree->setColumnWidth(2, 180);
    mGraphTree->header()->setStretchLastSection(true);
    connect(mGraphTree, &QTreeWidget::itemSelectionChanged,
            this, &AiKnowledgeBrowserWidget::onGraphTreeSelectionChanged);
    gSplit->addWidget(mGraphTree);

    auto *impactPane = new QWidget(gSplit);
    auto *impactLay = new QVBoxLayout(impactPane);
    impactLay->setContentsMargins(0, 0, 0, 0);
    impactLay->setSpacing(6);

    auto *impHdr = new QHBoxLayout();
    auto *impTitle = new QLabel(tr("Анализ влияния (Impact):"), impactPane);
    impTitle->setStyleSheet(QStringLiteral("font-weight: 600;"));
    mSendImpactToChatBtn = new QPushButton(tr("Отправить контекст связей в чат ИИ"), impactPane);
    mSendImpactToChatBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::ChatAgent, dark, true, 12));
    mSendImpactToChatBtn->setProperty("aiRole", QStringLiteral("primary"));
    mSendImpactToChatBtn->setCursor(Qt::PointingHandCursor);
    mSendImpactToChatBtn->setEnabled(false);
    connect(mSendImpactToChatBtn, &QPushButton::clicked,
            this, &AiKnowledgeBrowserWidget::triggerSendGraphContextToChat);
    impHdr->addWidget(impTitle, 1);
    impHdr->addWidget(mSendImpactToChatBtn, 0);
    impactLay->addLayout(impHdr);

    mImpactPreviewEdit = new QPlainTextEdit(impactPane);
    mImpactPreviewEdit->setReadOnly(true);
    mImpactPreviewEdit->setPlaceholderText(tr("Выберите узел в дереве вхождений для просмотра графа влияния и чеклиста проверок…"));
    impactLay->addWidget(mImpactPreviewEdit, 1);

    gSplit->addWidget(impactPane);
    gSplit->setStretchFactor(0, 56);
    gSplit->setStretchFactor(1, 44);
    gSplit->setSizes({500, 380});
    graphLay->addWidget(gSplit, 1);

    mMainTabs->addTab(graphTab, AiDialogTheme::navIcon(AiIcon::Globe, dark, 14), tr("Граф комплекта"));
}

void AiKnowledgeBrowserWidget::setProjectId(int projectId)
{
    if (mProjectIdSpin && projectId > 0) {
        mProjectIdSpin->setValue(projectId);
    }
}

int AiKnowledgeBrowserWidget::projectId() const
{
    return mProjectIdSpin ? mProjectIdSpin->value() : 1;
}

void AiKnowledgeBrowserWidget::setSearchQuery(const QString &query)
{
    if (mSearchEdit) {
        mSearchEdit->setText(query);
    }
    refreshNow();
}

void AiKnowledgeBrowserWidget::refreshStorageBanner()
{
    if (!mStorageStatusLabel) {
        return;
    }
    const QJsonObject sum = AiSessionStore::classifiedStorageSummary();
    QString backendLbl = sum.value(QStringLiteral("backend")).toString();
    if (backendLbl == QLatin1String("windows_dpapi_file")) backendLbl = tr("Windows DPAPI (шифр.)");
    else if (backendLbl == QLatin1String("protected_file_store")) backendLbl = tr("Защищённое хранилище");
    QString sensLbl = sum.value(QStringLiteral("sensitivity")).toString();
    if (sensLbl == QLatin1String("confidential")) sensLbl = tr("конфиденциальный");
    else if (sensLbl == QLatin1String("restricted")) sensLbl = tr("ограниченный");
    else if (sensLbl == QLatin1String("internal")) sensLbl = tr("внутренний");
    else if (sensLbl == QLatin1String("public")) sensLbl = tr("публичный");

    mStorageStatusLabel->setText(
        tr("Локальное хранилище сессий: <b>%1</b> · Класс: %2 · Хранение: %3 дн. (TTL) · Шифр.: %4 · Старых JSON: %5")
            .arg(backendLbl, sensLbl)
            .arg(sum.value(QStringLiteral("retention_days")).toInt(30))
            .arg(sum.value(QStringLiteral("classified_sessions")).toInt(0))
            .arg(sum.value(QStringLiteral("legacy_unmigrated")).toInt(0)));
}

void AiKnowledgeBrowserWidget::refreshNow()
{
    refreshStorageBanner();
    const QString pid = QString::number(projectId());
    const QString query = mSearchEdit ? mSearchEdit->text().trimmed() : QString();

    AiProjectKnowledgeIndex idx(dbPath());
    AiKnowledgeQueryStats stats;
    mCurrentHits = idx.query(pid, query, {}, 0, 50, 200, &stats);

    if (mHitsTable) {
        mHitsTable->setRowCount(mCurrentHits.size());
        for (int r = 0; r < mCurrentHits.size(); ++r) {
            const AiKnowledgeQueryHit &h = mCurrentHits.at(r);
            mHitsTable->setItem(r, 0, new QTableWidgetItem(h.entry.entryId));
            mHitsTable->setItem(r, 1, new QTableWidgetItem(h.entry.title));
            mHitsTable->setItem(r, 2, new QTableWidgetItem(h.entry.marks));
            mHitsTable->setItem(r, 3, new QTableWidgetItem(QStringLiteral("v%1").arg(h.entry.version)));
            mHitsTable->setItem(r, 4, new QTableWidgetItem(
                QStringLiteral("%1 (%2)")
                    .arg(h.matchedViaFts5 ? QStringLiteral("FTS5") : QStringLiteral("Scan"))
                    .arg(h.score, 0, 'f', 2)));
        }
    }

    if (mStatsLabel) {
        mStatsLabel->setText(
            tr("Проект #%1 · Найдено записей: %2 · Движок: %3 · Время: %4 мс")
                .arg(pid)
                .arg(mCurrentHits.size())
                .arg(stats.usedFts5 ? QStringLiteral("SQLite FTS5 (unicode61)") : QStringLiteral("SQL Fallback"))
                .arg(stats.latencyMs, 0, 'f', 2));
    }

    if (!mCurrentHits.isEmpty() && mHitsTable) {
        mHitsTable->selectRow(0);
        onHitRowChanged();
    } else {
        mSelectedEntryId.clear();
        mCurrentHistory.clear();
        if (mHistoryTable) mHistoryTable->setRowCount(0);
        if (mPreviewEdit) mPreviewEdit->clear();
        if (mRollbackBtn) mRollbackBtn->setEnabled(false);
    }
}

void AiKnowledgeBrowserWidget::loadHistoryForEntry(const QString &entryId)
{
    mSelectedEntryId = entryId;
    mCurrentHistory.clear();
    if (entryId.isEmpty()) {
        if (mHistoryTable) mHistoryTable->setRowCount(0);
        if (mRollbackBtn) mRollbackBtn->setEnabled(false);
        return;
    }

    AiProjectKnowledgeIndex idx(dbPath());
    mCurrentHistory = idx.historyForEntry(QString::number(projectId()), entryId);

    if (mHistoryTable) {
        mHistoryTable->setRowCount(mCurrentHistory.size());
        int activeRow = 0;
        for (int r = 0; r < mCurrentHistory.size(); ++r) {
            const AiVersionedKnowledgeEntry &e = mCurrentHistory.at(r);
            if (!e.superseded) {
                activeRow = r;
            }
            const QString statusStr = e.superseded
                ? tr("Заменена → v%1").arg(e.supersededByVersion)
                : tr("Активна");
            const QString dtStr = e.updatedAtUtcMs > 0
                ? QDateTime::fromMSecsSinceEpoch(e.updatedAtUtcMs).toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))
                : QStringLiteral("—");
            mHistoryTable->setItem(r, 0, new QTableWidgetItem(QStringLiteral("v%1").arg(e.version)));
            mHistoryTable->setItem(r, 1, new QTableWidgetItem(statusStr));
            mHistoryTable->setItem(r, 2, new QTableWidgetItem(dtStr));
            mHistoryTable->setItem(r, 3, new QTableWidgetItem(
                e.sourceRef.displayPath.isEmpty() ? e.sourceRef.logicalId : e.sourceRef.displayPath));
        }
        if (!mCurrentHistory.isEmpty()) {
            mHistoryTable->selectRow(activeRow);
            onHistoryRowChanged();
        }
    }
}

void AiKnowledgeBrowserWidget::onHitRowChanged()
{
    const int row = mHitsTable ? mHitsTable->currentRow() : -1;
    if (row < 0 || row >= mCurrentHits.size()) {
        loadHistoryForEntry(QString());
        return;
    }
    const AiVersionedKnowledgeEntry &e = mCurrentHits.at(row).entry;
    loadHistoryForEntry(e.entryId);
    if (mPreviewEdit) {
        mPreviewEdit->setPlainText(e.content);
    }
}

void AiKnowledgeBrowserWidget::onHistoryRowChanged()
{
    const int row = mHistoryTable ? mHistoryTable->currentRow() : -1;
    if (row < 0 || row >= mCurrentHistory.size()) {
        if (mRollbackBtn) mRollbackBtn->setEnabled(false);
        return;
    }
    const AiVersionedKnowledgeEntry &e = mCurrentHistory.at(row);
    if (mPreviewEdit) {
        mPreviewEdit->setPlainText(e.content);
    }
    if (mRollbackBtn) {
        mRollbackBtn->setEnabled(e.superseded);
    }
}

bool AiKnowledgeBrowserWidget::addOrUpdateEntry(const AiVersionedKnowledgeEntry &entry,
                                                int *assignedVersionOut,
                                                QString *errOut)
{
    AiProjectKnowledgeIndex idx(dbPath());
    const bool ok = idx.upsertEntry(entry, assignedVersionOut, errOut);
    if (ok) {
        if (const int pid = entry.projectId.toInt(); pid > 0 && pid != projectId()) {
            setProjectId(pid);
        } else {
            refreshNow();
        }
    }
    return ok;
}

bool AiKnowledgeBrowserWidget::rollbackSelectedOrVersion(const QString &entryId,
                                                         int targetVersion,
                                                         QString *errOut)
{
    const QString eid = entryId.trimmed().isEmpty() ? mSelectedEntryId : entryId.trimmed();
    if (eid.isEmpty() || targetVersion <= 0) {
        if (errOut) *errOut = QStringLiteral("Не выбрана запись или версия для отката.");
        return false;
    }
    bool ok = false;
    if (mCustomDbPath.isEmpty()) {
        ok = AiSessionStore::rollbackProjectKnowledge(projectId(), eid, targetVersion, errOut);
    } else {
        AiProjectKnowledgeIndex idx(mCustomDbPath);
        ok = idx.revertKnowledgeVersion(QString::number(projectId()), eid, targetVersion, errOut);
    }
    if (ok) {
        refreshNow();
    }
    return ok;
}

void AiKnowledgeBrowserWidget::onRollbackClicked()
{
    const int row = mHistoryTable ? mHistoryTable->currentRow() : -1;
    if (row < 0 || row >= mCurrentHistory.size()) return;
    const int targetVer = mCurrentHistory.at(row).version;
    QString err;
    if (!rollbackSelectedOrVersion(mSelectedEntryId, targetVer, &err)) {
        QMessageBox::warning(this, tr("Откат версии знаний"), err);
    }
}

void AiKnowledgeBrowserWidget::onAddEntryClicked()
{
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Добавить / обновить запись базы знаний"));
    dlg.resize(480, 320);
    auto *lay = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout();
    auto *idEdit = new QLineEdit(mSelectedEntryId.isEmpty() ? QStringLiteral("note_1") : mSelectedEntryId, &dlg);
    auto *titleEdit = new QLineEdit(&dlg);
    auto *marksEdit = new QLineEdit(QStringLiteral("ЭОМ ОВиК КЖ"), &dlg);
    auto *contentEdit = new QPlainTextEdit(&dlg);
    form->addRow(tr("ID записи:"), idEdit);
    form->addRow(tr("Заголовок:"), titleEdit);
    form->addRow(tr("Марки / теги:"), marksEdit);
    form->addRow(tr("Содержание:"), contentEdit);
    lay->addLayout(form, 1);

    auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(bb);

    if (dlg.exec() != QDialog::Accepted) return;

    AiVersionedKnowledgeEntry entry;
    entry.entryId = idEdit->text().trimmed();
    entry.projectId = QString::number(projectId());
    entry.title = titleEdit->text().trimmed().isEmpty() ? entry.entryId : titleEdit->text().trimmed();
    entry.marks = marksEdit->text().trimmed();
    entry.content = contentEdit->toPlainText().trimmed();
    entry.confirmed = true;
    entry.updatedAtUtcMs = QDateTime::currentMSecsSinceEpoch();

    QString err;
    if (!addOrUpdateEntry(entry, nullptr, &err)) {
        QMessageBox::warning(this, tr("Ошибка сохранения"), err);
    }
}

void AiKnowledgeBrowserWidget::onMigrateSessionsClicked()
{
    const AiMigrationReport rep = AiSessionStore::migrateLegacySessionsToClassified();
    refreshStorageBanner();
    QMessageBox::information(
        this,
        tr("Миграция локальных сессий"),
        tr("Миграция %1.\nПеренесено: %2 · Пропущено (уже перенесено): %3 · Осталось: %4 · Сохранено черновиков: %5")
            .arg(rep.completed ? tr("завершена и проверена") : tr("прервана (можно продолжить)"))
            .arg(rep.migratedCount)
            .arg(rep.skippedAlreadyMigratedCount)
            .arg(rep.remainingCount)
            .arg(rep.preservedDraftCount));
}

void AiKnowledgeBrowserWidget::onPurgeExpiredClicked()
{
    const AiPurgeReport rep = AiSessionStore::purgeExpiredClassifiedSessions();
    refreshStorageBanner();
    QMessageBox::information(
        this,
        tr("Очистка по TTL"),
        tr("Удалено просроченных артефактов: %1 · Сессий: %2 · Осталось активных: %3 · Сохранено черновиков: %4")
            .arg(rep.removedArtifacts)
            .arg(rep.removedSessions)
            .arg(rep.keptArtifacts)
            .arg(rep.keptDrafts));
}

int AiKnowledgeBrowserWidget::hitRowCount() const
{
    return mHitsTable ? mHitsTable->rowCount() : 0;
}

int AiKnowledgeBrowserWidget::historyRowCount() const
{
    return mHistoryTable ? mHistoryTable->rowCount() : 0;
}

QString AiKnowledgeBrowserWidget::previewText() const
{
    return mPreviewEdit ? mPreviewEdit->toPlainText() : QString();
}

QString AiKnowledgeBrowserWidget::storageStatusText() const
{
    return mStorageStatusLabel ? mStorageStatusLabel->text() : QString();
}

// ============================================================================
// Project Semantic Graph & Impact tab (W6-1-05)
// ============================================================================
QString AiKnowledgeBrowserWidget::resolvedGraphDbPath() const
{
    if (!mGraphCustomDbPath.isEmpty()) return mGraphCustomDbPath;
    if (!mGraphProjectDir.isEmpty()) return AiProjectSemanticGraph::defaultDbPathForProjectRoot(mGraphProjectDir);
    return QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_ui_project_graph.sqlite"));
}

void AiKnowledgeBrowserWidget::setProjectGraphDir(const QString &projectDir, const QString &graphDbPath)
{
    mGraphProjectDir = projectDir.trimmed();
    mGraphCustomDbPath = graphDbPath.trimmed();
    if (mGraphDirEdit) mGraphDirEdit->setText(mGraphProjectDir);
    reindexProjectGraphNow();
}

void AiKnowledgeBrowserWidget::setGraphSearchQuery(const QString &query)
{
    if (mGraphSearchEdit) {
        mGraphSearchEdit->setText(query);
    }
    refreshGraphSearch();
}

void AiKnowledgeBrowserWidget::reindexProjectGraphNow()
{
    if (mGraphDirEdit && !mGraphDirEdit->text().trimmed().isEmpty()) {
        mGraphProjectDir = mGraphDirEdit->text().trimmed();
    }
    if (mGraphProjectDir.isEmpty() || !QFileInfo(mGraphProjectDir).isDir()) {
        if (mGraphStatsLabel) {
            mGraphStatsLabel->setText(tr("Укажите существующую папку проекта для индексации графа."));
        }
        return;
    }
    AiProjectSemanticGraph graph(resolvedGraphDbPath());
    const AiProjectGraphIndexStats st = graph.indexDirectory(mGraphProjectDir);
    if (mGraphStatsLabel) {
        if (st.ok) {
            mGraphStatsLabel->setText(
                tr("Граф проекта: %1 док. (парсинг: %2, из кэша: %3) · Сущностей: %4 · Связей: %5 · %6 · %7 мс")
                    .arg(st.totalDocuments)
                    .arg(st.parsedDocuments)
                    .arg(st.skippedUnchangedDocuments)
                    .arg(st.totalEntities)
                    .arg(st.totalEdges)
                    .arg(st.usedFts5 ? QStringLiteral("FTS5") : QStringLiteral("LIKE"))
                    .arg(st.elapsedMs));
        } else {
            mGraphStatsLabel->setText(tr("Ошибка индексации графа: %1").arg(st.error));
        }
    }
    refreshGraphSearch();
}

void AiKnowledgeBrowserWidget::runProjectGraphHealthNow()
{
    AiProjectSemanticGraph graph(resolvedGraphDbPath());
    const AiGraphHealthReport rep = graph.checkHealthAndRevisions();
    if (!mImpactPreviewEdit) return;
    QStringList lines;
    lines << tr("Сводка целостности комплекта (%1 док., %2 сущностей, %3 связей):")
                 .arg(rep.totalDocuments).arg(rep.totalEntities).arg(rep.totalEdges);
    lines << tr("- Битые ссылки: %1 | Неразрешённые XRef: %2 | Конфликты кол-ва: %3 | Конфликты мощности: %4 | Рассинхрон Изм.: %5")
                 .arg(rep.brokenReferencesCount)
                 .arg(rep.unresolvedXrefsCount)
                 .arg(rep.quantityConflictsCount)
                 .arg(rep.powerConflictsCount)
                 .arg(rep.revisionMismatchesCount);
    for (const auto &iss : rep.issues) {
        lines << QStringLiteral("[%1/%2] %3 (%4)").arg(iss.severity, iss.code, iss.summary, iss.locatorA.humanLabel());
    }
    if (rep.issues.isEmpty()) {
        lines << tr("Замечаний целостности и рассинхронизаций ревизий не обнаружено.");
    }
    mImpactPreviewEdit->setPlainText(lines.join(QLatin1Char('\n')));
    if (mSendImpactToChatBtn) mSendImpactToChatBtn->setEnabled(true);
}

void AiKnowledgeBrowserWidget::onBrowseGraphDirClicked()
{
    const QString picked = QFileDialog::getExistingDirectory(this, tr("Выберите папку проекта"), mGraphProjectDir);
    if (!picked.isEmpty()) {
        setProjectGraphDir(picked, mGraphCustomDbPath);
    }
}

void AiKnowledgeBrowserWidget::onGraphSearchChanged()
{
    refreshGraphSearch();
}

void AiKnowledgeBrowserWidget::refreshGraphSearch()
{
    if (!mGraphTree) return;
    mGraphTree->clear();
    const QString q = mGraphSearchEdit ? mGraphSearchEdit->text().trimmed() : QString();
    const QString db = resolvedGraphDbPath();
    if (!QFileInfo::exists(db)) return;

    AiProjectSemanticGraph graph(db);
    if (q.isEmpty()) {
        // Show indexed documents overview when query is empty
        for (const auto &d : graph.listDocuments()) {
            auto *top = new QTreeWidgetItem(mGraphTree);
            top->setText(0, QFileInfo(d.filePath).fileName());
            top->setText(1, d.format.toUpper());
            top->setText(2, d.docCode.isEmpty() ? d.filePath : d.docCode);
            top->setText(3, d.docRevision.isEmpty() ? d.docTitle : tr("Изм. %1 · %2").arg(d.docRevision, d.docTitle));
            top->setData(0, Qt::UserRole, d.filePath);
        }
        return;
    }

    AiGraphSearchRequest sReq;
    sReq.query = q;
    sReq.limit = 80;
    mLastGraphSearch = graph.search(sReq);

    QHash<QString, QTreeWidgetItem *> groupByNorm;
    for (const auto &h : mLastGraphSearch.hits) {
        const QString gKey = h.entity.normalizedKey.isEmpty() ? h.entity.rawKey : h.entity.normalizedKey;
        QTreeWidgetItem *parentItem = groupByNorm.value(gKey, nullptr);
        if (!parentItem) {
            parentItem = new QTreeWidgetItem(mGraphTree);
            parentItem->setText(0, h.entity.rawKey);
            parentItem->setText(1, h.entity.entityKind);
            parentItem->setText(2, QString());
            parentItem->setText(3, tr("Ключ: %1").arg(gKey));
            parentItem->setData(0, Qt::UserRole, h.entity.rawKey);
            groupByNorm.insert(gKey, parentItem);
        }
        auto *child = new QTreeWidgetItem(parentItem);
        child->setText(0, h.entity.rawKey);
        child->setText(1, h.entity.entityKind);
        child->setText(2, h.entity.locator.humanLabel());
        child->setText(3, h.entity.textSnippet.left(140));
        child->setData(0, Qt::UserRole, h.entity.rawKey);
    }
    mGraphTree->expandAll();
    if (mGraphTree->topLevelItemCount() > 0) {
        mGraphTree->setCurrentItem(mGraphTree->topLevelItem(0));
        onGraphTreeSelectionChanged();
    } else if (mImpactPreviewEdit) {
        mImpactPreviewEdit->setPlainText(tr("Совпадений по запросу «%1» не найдено.").arg(q));
        if (mSendImpactToChatBtn) mSendImpactToChatBtn->setEnabled(false);
    }
}

void AiKnowledgeBrowserWidget::onGraphTreeSelectionChanged()
{
    if (!mGraphTree) return;
    const QList<QTreeWidgetItem *> sel = mGraphTree->selectedItems();
    if (sel.isEmpty()) return;
    const QString target = sel.first()->data(0, Qt::UserRole).toString().trimmed();
    if (!target.isEmpty()) {
        updateImpactPanelForTarget(target);
    }
}

void AiKnowledgeBrowserWidget::updateImpactPanelForTarget(const QString &target)
{
    AiProjectSemanticGraph graph(resolvedGraphDbPath());
    AiGraphImpactRequest iReq;
    iReq.target = target;
    iReq.maxHops = 2;
    mLastGraphImpact = graph.analyzeImpact(iReq);

    if (!mImpactPreviewEdit) return;
    if (!mLastGraphImpact.ok) {
        mImpactPreviewEdit->setPlainText(tr("Не удалось выполнить анализ влияния: %1").arg(mLastGraphImpact.error));
        if (mSendImpactToChatBtn) mSendImpactToChatBtn->setEnabled(false);
        return;
    }

    QStringList lines;
    lines << tr("Объект анализа: %1 (ключ: %2)").arg(mLastGraphImpact.target, mLastGraphImpact.normalizedTarget);
    lines << tr("Затронуто документов: %1 · Связей пройдено: %2 (%3 мс)")
                 .arg(mLastGraphImpact.affectedDocuments.size())
                 .arg(mLastGraphImpact.traversedEdges.size())
                 .arg(mLastGraphImpact.elapsedMs);
    lines << QString();
    lines << tr("Затронутые документы и локаторы:");
    for (const auto &ad : mLastGraphImpact.affectedDocuments) {
        QStringList locs;
        for (int i = 0; i < std::min<int>(ad.matchedEntities.size(), 3); ++i) {
            locs << ad.matchedEntities[i].locator.humanLabel();
        }
        lines << QStringLiteral("  [hop %1] %2 (%3) — %4")
                     .arg(ad.hopDistance)
                     .arg(QFileInfo(ad.filePath).fileName(), ad.format.toUpper(), locs.join(QStringLiteral("; ")));
    }
    if (!mLastGraphImpact.recommendedChecks.isEmpty()) {
        lines << QString();
        lines << tr("Рекомендуемые проверки / правки:");
        for (const QString &chk : mLastGraphImpact.recommendedChecks) {
            lines << QStringLiteral("  - %1").arg(chk);
        }
    }
    mImpactPreviewEdit->setPlainText(lines.join(QLatin1Char('\n')));
    if (mSendImpactToChatBtn) mSendImpactToChatBtn->setEnabled(!mLastGraphImpact.affectedDocuments.isEmpty());
}

int AiKnowledgeBrowserWidget::graphTreeItemCount() const
{
    if (!mGraphTree) return 0;
    int total = 0;
    for (int i = 0; i < mGraphTree->topLevelItemCount(); ++i) {
        const auto *top = mGraphTree->topLevelItem(i);
        total += std::max(1, top->childCount());
    }
    return total;
}

QString AiKnowledgeBrowserWidget::impactPreviewText() const
{
    return mImpactPreviewEdit ? mImpactPreviewEdit->toPlainText() : QString();
}

QString AiKnowledgeBrowserWidget::buildSelectedGraphContextPrompt() const
{
    const QString preview = impactPreviewText().trimmed();
    if (preview.isEmpty()) return {};
    return tr("Контекст графа проекта (%1):\n%2\n\nПроверь затронутые документы и предложи план согласованных правок.")
        .arg(mGraphProjectDir, preview);
}

void AiKnowledgeBrowserWidget::triggerSendGraphContextToChat()
{
    const QString ctx = buildSelectedGraphContextPrompt();
    if (!ctx.isEmpty()) {
        emit sendGraphContextToChatRequested(ctx);
    }
}

// ============================================================================
// AiKnowledgeBrowserDialog
// ============================================================================

AiKnowledgeBrowserDialog::AiKnowledgeBrowserDialog(QWidget *parent, const QString &customDbPath)
    : QDialog(parent)
{
    setWindowTitle(tr("База знаний проектов и граф комплекта"));
    resize(980, 620);

    const bool dark = (AiHostRegistry::host()->themeOverride() == 2) ||
                      (AiHostRegistry::host()->themeOverride() == 0 &&
                       palette().color(QPalette::Window).lightness() < 128);
    if (dark) {
        setStyleSheet(QStringLiteral(
            "QDialog, AiKnowledgeBrowserWidget { background-color: #0d1117; color: #e2e8f0; }"
            "QFrame { background-color: #161b22; color: #e2e8f0; border-color: #30363d; }"
            "QLabel { color: #e2e8f0; background: transparent; }"
            "QLineEdit, QSpinBox, QPlainTextEdit { background-color: #161b22; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 2px 6px; }"
            "QPushButton { background-color: #21262d; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 3px 10px; }"
            "QPushButton:hover { background-color: #30363d; }"
            "QPushButton:disabled { background-color: #161b22; color: #64748b; border-color: #21262d; }"
            "QTableWidget { background-color: #0d1117; alternate-background-color: #161b22; color: #e2e8f0; gridline-color: #30363d; border: 1px solid #30363d; }"
            "QHeaderView::section { background-color: #161b22; color: #cbd5e1; border: 1px solid #30363d; padding: 4px; }"));
    }

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(8, 8, 8, 8);
    mWidget = new AiKnowledgeBrowserWidget(customDbPath, this);
    lay->addWidget(mWidget, 1);

    auto *bb = new QDialogButtonBox(QDialogButtonBox::Close, this);
    if (auto *closeBtn = bb->button(QDialogButtonBox::Close)) {
        closeBtn->setText(tr("Закрыть"));
    }
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    lay->addWidget(bb);
}
