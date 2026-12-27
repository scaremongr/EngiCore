#include "AiKnowledgeBrowserWidget.h"
#include "AiDialogTheme.h"
#include "AiHostBridge.h"
#include "AiSessionStore.h"

#include <QAbstractItemView>
#include <QDateTime>
#include <QDialogButtonBox>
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
#include <QTableWidget>
#include <QTableWidgetItem>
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

    // 1. Classified local storage status & maintenance strip (SEC04)
    auto *storageFrame = new QFrame(this);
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
    root->addWidget(storageFrame);

    // 2. Search & Project Isolation Toolbar (AG09 FTS5)
    auto *searchRow = new QHBoxLayout();
    searchRow->setSpacing(6);

    searchRow->addWidget(new QLabel(tr("Проект ID:"), this));
    mProjectIdSpin = new QSpinBox(this);
    mProjectIdSpin->setRange(1, 999999999);
    mProjectIdSpin->setValue(1);
    connect(mProjectIdSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int) { refreshNow(); });
    searchRow->addWidget(mProjectIdSpin);

    mSearchEdit = new QLineEdit(this);
    mSearchEdit->setClearButtonEnabled(true);
    mSearchEdit->setPlaceholderText(tr("Полнотекстовый поиск FTS5 (например: бетон, ЭОМ, ГОСТ)…"));
    connect(mSearchEdit, &QLineEdit::returnPressed, this, &AiKnowledgeBrowserWidget::refreshNow);
    searchRow->addWidget(mSearchEdit, 1);

    auto *findBtn = new QPushButton(tr("Найти"), this);
    findBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Search, dark, true, 12));
    findBtn->setProperty("aiRole", QStringLiteral("primary"));
    findBtn->setCursor(Qt::PointingHandCursor);
    connect(findBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::refreshNow);
    searchRow->addWidget(findBtn);

    auto *addBtn = new QPushButton(tr("Добавить"), this);
    addBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Plus, dark, false, 12));
    addBtn->setCursor(Qt::PointingHandCursor);
    connect(addBtn, &QPushButton::clicked, this, &AiKnowledgeBrowserWidget::onAddEntryClicked);
    searchRow->addWidget(addBtn);

    root->addLayout(searchRow);

    mStatsLabel = new QLabel(this);
    mStatsLabel->setStyleSheet(QStringLiteral("font-size: 8.2pt; color: %1;").arg(pal.textMuted.name()));
    root->addWidget(mStatsLabel);

    // 3. Split View: Left = active search hits; Right = version history + preview + rollback
    auto *splitter = new QSplitter(Qt::Horizontal, this);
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
    root->addWidget(splitter, 1);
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
        tr("Локальное хранилище сессий: <b>%1</b> · Класс: %2 · Хранение: %3 дн. · Шифр.: %4 · Старых JSON: %5")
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
// AiKnowledgeBrowserDialog
// ============================================================================

AiKnowledgeBrowserDialog::AiKnowledgeBrowserDialog(QWidget *parent, const QString &customDbPath)
    : QDialog(parent)
{
    setWindowTitle(tr("📚 База знаний проектов (FTS5) и классифицированное хранилище"));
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
