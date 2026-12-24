#include "AiChangeRegisterWidget.h"
#include "AiCadOfficeEngine.h"
#include "AiChangeRegisterService.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "AiToolCancellation.h"

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QMetaObject>
#include <QProgressBar>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QThread>
#include <QVBoxLayout>

AiChangeRegisterWidget::AiChangeRegisterWidget(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
}

AiChangeRegisterWidget::~AiChangeRegisterWidget()
{
    mCancelFlag.store(true, std::memory_order_release);
    if (mWorkerThread) {
        mWorkerThread->wait();
        delete mWorkerThread;
        mWorkerThread = nullptr;
    }
}

void AiChangeRegisterWidget::buildUi()
{
    const bool dark = (AiHostRegistry::host() && AiHostRegistry::host()->themeOverride() == 2) ||
                      ((!AiHostRegistry::host() || AiHostRegistry::host()->themeOverride() == 0) &&
                       palette().color(QPalette::Window).lightness() < 128);
    if (dark) {
        QPalette dp = palette();
        dp.setColor(QPalette::Window, QColor(QStringLiteral("#0d1117")));
        dp.setColor(QPalette::WindowText, QColor(QStringLiteral("#e2e8f0")));
        dp.setColor(QPalette::Base, QColor(QStringLiteral("#161b22")));
        dp.setColor(QPalette::Text, QColor(QStringLiteral("#f1f5f9")));
        dp.setColor(QPalette::Button, QColor(QStringLiteral("#21262d")));
        dp.setColor(QPalette::ButtonText, QColor(QStringLiteral("#f1f5f9")));
        dp.setColor(QPalette::Mid, QColor(QStringLiteral("#64748b")));
        dp.setColor(QPalette::Highlight, QColor(QStringLiteral("#1f6feb")));
        dp.setColor(QPalette::HighlightedText, QColor(QStringLiteral("#ffffff")));
        setPalette(dp);
        setStyleSheet(QStringLiteral(
            "QWidget { background-color: #0d1117; color: #e2e8f0; }"
            "QGroupBox { background-color: #0d1117; border: 1px solid #30363d; border-radius: 6px; margin-top: 10px; padding-top: 8px; color: #e2e8f0; }"
            "QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 10px; padding: 0 4px; color: #cbd5e1; }"
            "QTabWidget::pane { background-color: #0d1117; border: 1px solid #30363d; border-radius: 4px; }"
            "QTabBar::tab { background-color: #161b22; color: #94a3b8; border: 1px solid #30363d; border-bottom: none; padding: 5px 10px; margin-right: 2px; border-top-left-radius: 4px; border-top-right-radius: 4px; }"
            "QTabBar::tab:selected { background-color: #0d1117; color: #f8fafc; font-weight: bold; }"
            "QTabBar::tab:hover:!selected { background-color: #21262d; color: #e2e8f0; }"
            "QListWidget, QTextBrowser, QComboBox { background-color: #161b22; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; }"
            "QComboBox QAbstractItemView { background-color: #161b22; color: #f1f5f9; selection-background-color: #1f6feb; border: 1px solid #30363d; }"
            "QTableWidget { background-color: #0d1117; alternate-background-color: #161b22; color: #e2e8f0; gridline-color: #30363d; border: 1px solid #30363d; }"
            "QHeaderView, QHeaderView::section, QTableCornerButton::section { background-color: #161b22; color: #cbd5e1; border: 1px solid #30363d; padding: 4px; }"
            "QPushButton { background-color: #21262d; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 4px 10px; }"
            "QPushButton:hover { background-color: #30363d; }"
            "QPushButton:disabled { color: #64748b; background-color: #161b22; }"
            "QToolButton { background-color: #21262d; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 2px 4px; }"
            "QToolButton:hover { background-color: #30363d; }"
            "QToolButton:checked { background-color: #1f6feb; border-color: #388bfd; }"
            "QCheckBox { min-height: 20px; spacing: 6px; }"
            "QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid #64748b; border-radius: 3px; background-color: #161b22; }"
            "QCheckBox::indicator:hover { border-color: #93c5fd; }"
            "QCheckBox::indicator:checked { background-color: #1f6feb; border: 2px solid #93c5fd; }"
            "QCheckBox::indicator:disabled { background-color: #11161d; border-color: #30363d; }"
            "QLabel { color: #e2e8f0; background: transparent; }"
            "QProgressBar { background-color: #161b22; color: #e2e8f0; border: 1px solid #30363d; border-radius: 3px; text-align: center; }"
            "QProgressBar::chunk { background-color: #1f6feb; }"
            "QSplitter::handle { background-color: #30363d; }"));
    }

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    // 1. Top Revision Package Selectors (Previous vs Current)
    auto *pkgRow = new QHBoxLayout();
    auto buildPkgBox = [&](const QString &title,
                           QListWidget *&listOut,
                           const char *addSlot,
                           const char *clearSlot) -> QGroupBox * {
        auto *box = new QGroupBox(title, this);
        auto *lay = new QVBoxLayout(box);
        lay->setContentsMargins(6, 6, 6, 6);
        lay->setSpacing(4);
        listOut = new QListWidget(box);
        listOut->setMaximumHeight(92);
        lay->addWidget(listOut, 1);

        auto *btns = new QHBoxLayout();
        auto *addBtn = new QPushButton(tr("Добавить файлы…"), box);
        auto *clrBtn = new QPushButton(tr("Очистить"), box);
        connect(addBtn, SIGNAL(clicked()), this, addSlot);
        connect(clrBtn, SIGNAL(clicked()), this, clearSlot);
        btns->addWidget(addBtn);
        btns->addWidget(clrBtn);
        btns->addStretch();
        lay->addLayout(btns);
        return box;
    };

    pkgRow->addWidget(buildPkgBox(tr("Предыдущая ревизия"), mPrevList,
                                  SLOT(onAddPreviousClicked()), SLOT(onClearPreviousClicked())), 1);
    pkgRow->addWidget(buildPkgBox(tr("Текущая ревизия"), mCurrList,
                                  SLOT(onAddCurrentClicked()), SLOT(onClearCurrentClicked())), 1);
    root->addLayout(pkgRow);

    // 2. Action Bar (Run, Recheck, Cancel, Scope, Filter, Exports, Progress)
    auto *ctrlBar = new QHBoxLayout();
    mRunBtn = new QPushButton(tr("▶ Проверить комплект"), this);
    mRecheckBtn = new QPushButton(tr("↻ Повторная проверка"), this);
    mRecheckBtn->setEnabled(false);
    mCancelBtn = new QPushButton(tr("⏹ Отмена"), this);
    mCancelBtn->setEnabled(false);

    mScopeCombo = new QComboBox(this);
    mScopeCombo->addItem(tr("Область: ModelOnly"), QStringLiteral("model_only"));
    mScopeCombo->addItem(tr("Область: Model + Paper"), QStringLiteral("model_and_paper"));
    mScopeCombo->addItem(tr("Область: Model + XRef"), QStringLiteral("model_and_xref"));
    mScopeCombo->addItem(tr("Область: All"), QStringLiteral("all"));
    connect(mScopeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        mCountingScope = mScopeCombo->itemData(idx).toString();
    });

    mFilterCombo = new QComboBox(this);
    mFilterCombo->addItem(tr("Фильтр: Все"), static_cast<int>(FilterMode::All));
    mFilterCombo->addItem(tr("Фильтр: Открытые замечания"), static_cast<int>(FilterMode::OpenOnly));
    mFilterCombo->addItem(tr("Фильтр: Закрытые"), static_cast<int>(FilterMode::ClosedOnly));
    mFilterCombo->addItem(tr("Фильтр: Пропуски и ошибки"), static_cast<int>(FilterMode::UncheckedOnly));
    connect(mFilterCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
        setFilterMode(static_cast<FilterMode>(mFilterCombo->itemData(idx).toInt()));
    });

    mExportXlsxBtn = new QPushButton(tr("Экспорт XLSX…"), this);
    mExportJsonBtn = new QPushButton(tr("Экспорт JSON…"), this);
    mExportXlsxBtn->setEnabled(false);
    mExportJsonBtn->setEnabled(false);

    connect(mRunBtn, &QPushButton::clicked, this, [this]() { runCheckAsync(false); });
    connect(mRecheckBtn, &QPushButton::clicked, this, [this]() { runCheckAsync(true); });
    connect(mCancelBtn, &QPushButton::clicked, this, &AiChangeRegisterWidget::cancelCheck);
    connect(mExportXlsxBtn, &QPushButton::clicked, this, &AiChangeRegisterWidget::onExportXlsxClicked);
    connect(mExportJsonBtn, &QPushButton::clicked, this, &AiChangeRegisterWidget::onExportJsonClicked);

    ctrlBar->addWidget(mRunBtn);
    ctrlBar->addWidget(mRecheckBtn);
    ctrlBar->addWidget(mCancelBtn);
    ctrlBar->addWidget(mScopeCombo);
    ctrlBar->addWidget(mFilterCombo);
    ctrlBar->addStretch();
    ctrlBar->addWidget(mExportXlsxBtn);
    ctrlBar->addWidget(mExportJsonBtn);
    root->addLayout(ctrlBar);

    auto *progBar = new QHBoxLayout();
    mProgressBar = new QProgressBar(this);
    mProgressBar->setRange(0, 1);
    mProgressBar->setValue(0);
    mProgressBar->setMaximumHeight(14);
    mStatusLabel = new QLabel(tr("Выберите файлы предыдущей и текущей ревизии и нажмите «Проверить комплект»."), this);
    progBar->addWidget(mStatusLabel, 1);
    progBar->addWidget(mProgressBar);
    root->addLayout(progBar);

    // 3. Splitter: Result Tabs (top) + Source Inspector / Local Excel Fragment (bottom)
    auto *splitter = new QSplitter(Qt::Vertical, this);

    mResultsTabs = new QTabWidget(splitter);

    mRemarksTable = new QTableWidget(0, 9, mResultsTabs);
    mRemarksTable->setHorizontalHeaderLabels({
        tr("Ключ"), tr("Позиция"), tr("Правило"), tr("Жизненный цикл"),
        tr("Статус"), tr("Раньше DWG/XLSX"), tr("Сейчас DWG/XLSX"),
        tr("Источники"), tr("Обоснование")
    });
    mRemarksTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mRemarksTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mRemarksTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mRemarksTable->horizontalHeader()->setStretchLastSection(true);
    mRemarksTable->resizeColumnsToContents();
    connect(mRemarksTable, &QTableWidget::itemSelectionChanged,
            this, &AiChangeRegisterWidget::onRemarkSelectionChanged);
    mResultsTabs->addTab(mRemarksTable, tr("Замечания"));

    mPeriodTable = new QTableWidget(0, 5, mResultsTabs);
    mPeriodTable->setHorizontalHeaderLabels({
        tr("Ключ"), tr("Позиция"), tr("Раньше DWG/XLSX"), tr("Сейчас DWG/XLSX"), tr("Изменение за период")
    });
    mPeriodTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mPeriodTable->horizontalHeader()->setStretchLastSection(true);
    mPeriodTable->resizeColumnsToContents();
    mResultsTabs->addTab(mPeriodTable, tr("Изменения за период"));

    mUncheckedTable = new QTableWidget(0, 4, mResultsTabs);
    mUncheckedTable->setHorizontalHeaderLabels({
        tr("Категория"), tr("Объект"), tr("Состояние"), tr("Причина")
    });
    mUncheckedTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mUncheckedTable->horizontalHeader()->setStretchLastSection(true);
    mUncheckedTable->resizeColumnsToContents();
    mResultsTabs->addTab(mUncheckedTable, tr("Непроверенные и пропуски"));

    auto *ambContainer = new QWidget(mResultsTabs);
    auto *ambLay = new QVBoxLayout(ambContainer);
    ambLay->setContentsMargins(4, 4, 4, 4);
    mAmbiguousTable = new QTableWidget(0, 4, ambContainer);
    mAmbiguousTable->setHorizontalHeaderLabels({
        tr("Ключ / Базовое имя"), tr("Кандидат (предыдущая)"), tr("Кандидат (текущая)"), tr("Причина")
    });
    mAmbiguousTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mAmbiguousTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mAmbiguousTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mAmbiguousTable->horizontalHeader()->setStretchLastSection(true);
    mAmbiguousTable->resizeColumnsToContents();
    ambLay->addWidget(mAmbiguousTable, 1);

    mConfirmPairBtn = new QPushButton(tr("✓ Подтвердить выбранную пару и добавить привязку"), ambContainer);
    connect(mConfirmPairBtn, &QPushButton::clicked, this, &AiChangeRegisterWidget::onConfirmAmbiguousClicked);
    ambLay->addWidget(mConfirmPairBtn);
    mResultsTabs->addTab(ambContainer, tr("Неоднозначные пары"));

    splitter->addWidget(mResultsTabs);

    auto *srcBox = new QGroupBox(tr("Источники замечания (DWG и локальный фрагмент листа Excel)"), splitter);
    auto *srcLay = new QVBoxLayout(srcBox);
    srcLay->setContentsMargins(6, 6, 6, 6);
    mSourcePreview = new QTextBrowser(srcBox);
    mSourcePreview->setOpenExternalLinks(false);
    mSourcePreview->setHtml(tr("<p style='color:%1'>Выберите строку замечания для просмотра адресов DWG и ячейки Excel.</p>")
                                .arg(dark ? QStringLiteral("#94a3b8") : QStringLiteral("#6b7280")));
    srcLay->addWidget(mSourcePreview, 1);

    auto *srcBtns = new QHBoxLayout();
    mOpenDwgBtn = new QPushButton(tr("📐 Открыть DWG в CAD-студии"), srcBox);
    mOpenDwgBtn->setEnabled(false);
    connect(mOpenDwgBtn, &QPushButton::clicked, this, &AiChangeRegisterWidget::onOpenDwgSourceClicked);
    srcBtns->addWidget(mOpenDwgBtn);
    srcBtns->addStretch();
    srcLay->addLayout(srcBtns);

    splitter->addWidget(srcBox);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);
}

void AiChangeRegisterWidget::setPreviousFiles(const QStringList &paths, const QString &rootDir)
{
    mPrevFiles.clear();
    for (const QString &p : paths) {
        const QString clean = QDir::cleanPath(p.trimmed());
        if (!clean.isEmpty() && !mPrevFiles.contains(clean)) mPrevFiles.append(clean);
    }
    mPrevRootDir = rootDir.trimmed();
    refreshFileLists();
}

void AiChangeRegisterWidget::setCurrentFiles(const QStringList &paths, const QString &rootDir)
{
    mCurrFiles.clear();
    for (const QString &p : paths) {
        const QString clean = QDir::cleanPath(p.trimmed());
        if (!clean.isEmpty() && !mCurrFiles.contains(clean)) mCurrFiles.append(clean);
    }
    mCurrRootDir = rootDir.trimmed();
    refreshFileLists();
}

void AiChangeRegisterWidget::addPreviousFiles(const QStringList &paths)
{
    for (const QString &p : paths) {
        const QString clean = QDir::cleanPath(p.trimmed());
        if (!clean.isEmpty() && !mPrevFiles.contains(clean)) mPrevFiles.append(clean);
    }
    refreshFileLists();
}

void AiChangeRegisterWidget::addCurrentFiles(const QStringList &paths)
{
    for (const QString &p : paths) {
        const QString clean = QDir::cleanPath(p.trimmed());
        if (!clean.isEmpty() && !mCurrFiles.contains(clean)) mCurrFiles.append(clean);
    }
    refreshFileLists();
}

void AiChangeRegisterWidget::setManualBindings(const QList<AiManualRevisionBinding> &bindings)
{
    mManualBindings = bindings;
}

void AiChangeRegisterWidget::confirmManualBinding(const QString &previousKey,
                                                  const QString &currentKey,
                                                  const QString &reason)
{
    if (previousKey.trimmed().isEmpty() || currentKey.trimmed().isEmpty()) return;
    for (const AiManualRevisionBinding &b : mManualBindings) {
        if (b.previousKey == previousKey && b.currentKey == currentKey) return;
    }
    AiManualRevisionBinding b;
    b.previousKey = previousKey;
    b.currentKey = currentKey;
    b.reason = reason;
    mManualBindings.append(b);
}

void AiChangeRegisterWidget::setCountingScope(const QString &scope)
{
    mCountingScope = scope.trimmed().isEmpty() ? QStringLiteral("model_only") : scope.trimmed();
    const int idx = mScopeCombo->findData(mCountingScope);
    if (idx >= 0) mScopeCombo->setCurrentIndex(idx);
}

void AiChangeRegisterWidget::setFilterMode(FilterMode mode)
{
    mFilterMode = mode;
    const int idx = mFilterCombo->findData(static_cast<int>(mode));
    if (idx >= 0 && mFilterCombo->currentIndex() != idx) {
        mFilterCombo->blockSignals(true);
        mFilterCombo->setCurrentIndex(idx);
        mFilterCombo->blockSignals(false);
    }
    applyFilterToTables();
    if (mode == FilterMode::UncheckedOnly) {
        mResultsTabs->setCurrentWidget(mUncheckedTable);
    } else if (mResultsTabs->currentIndex() == 2) {
        mResultsTabs->setCurrentIndex(0);
    }
}

void AiChangeRegisterWidget::refreshFileLists()
{
    mPrevList->clear();
    for (const QString &p : mPrevFiles) mPrevList->addItem(QDir::toNativeSeparators(p));
    mCurrList->clear();
    for (const QString &p : mCurrFiles) mCurrList->addItem(QDir::toNativeSeparators(p));
}

void AiChangeRegisterWidget::runCheckAsync(bool usePriorRegisterAsBaseline)
{
    if (mRunning) return;
    if (mPrevFiles.isEmpty() && mCurrFiles.isEmpty()) {
        mStatusLabel->setText(tr("Добавьте файлы предыдущей и/или текущей ревизии."));
        return;
    }

    if (mWorkerThread) {
        mWorkerThread->wait();
        delete mWorkerThread;
        mWorkerThread = nullptr;
    }

    AiChangeRegisterRequest req;
    req.previousRootDir = mPrevRootDir;
    req.currentRootDir = mCurrRootDir;
    req.countingScope = mCountingScope;
    req.manualBindings = mManualBindings;
    if (usePriorRegisterAsBaseline && mHasAcceptedResult) {
        req.previousRegisterJson = mAcceptedRegisterJson;
    }
    for (const QString &p : mPrevFiles) {
        req.previousEntries.append(QJsonObject{{QStringLiteral("file_path"), p}});
    }
    for (const QString &p : mCurrFiles) {
        req.currentEntries.append(QJsonObject{{QStringLiteral("file_path"), p}});
    }

    mCancelFlag.store(false, std::memory_order_release);
    mRunning = true;
    mRunBtn->setEnabled(false);
    mRecheckBtn->setEnabled(false);
    mCancelBtn->setEnabled(true);
    mProgressBar->setRange(0, 0);
    mStatusLabel->setText(tr("Выполняется проверка и сверка ревизий…"));
    emit checkStarted();

    mWorkerThread = QThread::create([this, req]() {
        const AiScopedRuntimeProfile localPilot(AiRuntimeProfile::LocalPilot);
        const AiToolCancelScope cancelScope(&mCancelFlag);
        const AiChangeRegisterResult res = AiChangeRegisterService::run(req);

        QMetaObject::invokeMethod(this, [this, res]() {
            mRunning = false;
            mRunBtn->setEnabled(true);
            mCancelBtn->setEnabled(false);
            mProgressBar->setRange(0, 1);
            mProgressBar->setValue(res.ok ? 1 : 0);

            if (res.cancelled || mCancelFlag.load(std::memory_order_acquire)) {
                mRecheckBtn->setEnabled(mHasAcceptedResult);
                mStatusLabel->setText(tr("Проверка отменена — прежний принятый результат не изменён."));
                emit checkFinished(false, true);
                return;
            }
            if (!res.ok) {
                mRecheckBtn->setEnabled(mHasAcceptedResult);
                mStatusLabel->setText(tr("Ошибка проверки: %1").arg(res.error));
                emit checkFinished(false, false);
                return;
            }

            mHasAcceptedResult = true;
            mAcceptedRegisterJson = res.registerJson;
            mRecheckBtn->setEnabled(true);
            mExportXlsxBtn->setEnabled(true);
            mExportJsonBtn->setEnabled(true);

            populateAllTables();
            mStatusLabel->setText(tr("Готово: статус %1 | открыто замечаний: %2 | закрыто: %3 | непроверенных: %4")
                                      .arg(res.verificationStatus)
                                      .arg(res.openRemarksCount)
                                      .arg(res.closedRemarksCount)
                                      .arg(res.uncheckedCount));
            emit checkFinished(true, false);
        }, Qt::QueuedConnection);
    });
    mWorkerThread->start();
}

void AiChangeRegisterWidget::cancelCheck()
{
    mCancelFlag.store(true, std::memory_order_release);
    if (mRunning) {
        mCancelBtn->setEnabled(false);
        mStatusLabel->setText(tr("Остановка проверки…"));
    }
}

void AiChangeRegisterWidget::populateAllTables()
{
    mRemarksTable->setRowCount(0);
    const QJsonArray remarks = mAcceptedRegisterJson.value(QStringLiteral("remarks")).toArray();
    for (const QJsonValue &rv : remarks) {
        const QJsonObject r = rv.toObject();
        const int row = mRemarksTable->rowCount();
        mRemarksTable->insertRow(row);
        auto fmtPair = [](const QJsonValue &d, const QJsonValue &s) {
            const QString ds = d.isDouble() ? QString::number(d.toDouble(), 'g', 6) : QStringLiteral("н/д");
            const QString ss = s.isDouble() ? QString::number(s.toDouble(), 'g', 6) : QStringLiteral("н/д");
            return QStringLiteral("%1 / %2").arg(ds, ss);
        };
        mRemarksTable->setItem(row, 0, new QTableWidgetItem(r.value(QStringLiteral("remark_key")).toString()));
        mRemarksTable->setItem(row, 1, new QTableWidgetItem(r.value(QStringLiteral("item_label")).toString()));
        mRemarksTable->setItem(row, 2, new QTableWidgetItem(r.value(QStringLiteral("rule_id")).toString()));
        mRemarksTable->setItem(row, 3, new QTableWidgetItem(r.value(QStringLiteral("lifecycle_state")).toString()));
        mRemarksTable->setItem(row, 4, new QTableWidgetItem(r.value(QStringLiteral("verification_status")).toString()));
        mRemarksTable->setItem(row, 5, new QTableWidgetItem(fmtPair(r.value(QStringLiteral("previous_dwg_qty")),
                                                                   r.value(QStringLiteral("previous_spec_qty")))));
        mRemarksTable->setItem(row, 6, new QTableWidgetItem(fmtPair(r.value(QStringLiteral("current_dwg_qty")),
                                                                   r.value(QStringLiteral("current_spec_qty")))));
        mRemarksTable->setItem(row, 7, new QTableWidgetItem(r.value(QStringLiteral("sources")).toObject().value(QStringLiteral("summary")).toString()));
        mRemarksTable->setItem(row, 8, new QTableWidgetItem(r.value(QStringLiteral("justification")).toString()));
    }

    mPeriodTable->setRowCount(0);
    for (const QJsonValue &pv : mAcceptedRegisterJson.value(QStringLiteral("period_changes")).toArray()) {
        const QJsonObject p = pv.toObject();
        const int row = mPeriodTable->rowCount();
        mPeriodTable->insertRow(row);
        auto fmtPair = [](const QJsonValue &d, const QJsonValue &s) {
            const QString ds = d.isDouble() ? QString::number(d.toDouble(), 'g', 6) : QStringLiteral("н/д");
            const QString ss = s.isDouble() ? QString::number(s.toDouble(), 'g', 6) : QStringLiteral("н/д");
            return QStringLiteral("%1 / %2").arg(ds, ss);
        };
        mPeriodTable->setItem(row, 0, new QTableWidgetItem(p.value(QStringLiteral("item_key")).toString()));
        mPeriodTable->setItem(row, 1, new QTableWidgetItem(p.value(QStringLiteral("item_label")).toString()));
        mPeriodTable->setItem(row, 2, new QTableWidgetItem(fmtPair(p.value(QStringLiteral("previous_dwg_qty")),
                                                                  p.value(QStringLiteral("previous_spec_qty")))));
        mPeriodTable->setItem(row, 3, new QTableWidgetItem(fmtPair(p.value(QStringLiteral("current_dwg_qty")),
                                                                  p.value(QStringLiteral("current_spec_qty")))));
        mPeriodTable->setItem(row, 4, new QTableWidgetItem(p.value(QStringLiteral("summary")).toString()));
    }

    mUncheckedTable->setRowCount(0);
    for (const QJsonValue &uv : mAcceptedRegisterJson.value(QStringLiteral("unchecked_items")).toArray()) {
        const QJsonObject u = uv.toObject();
        const int row = mUncheckedTable->rowCount();
        mUncheckedTable->insertRow(row);
        mUncheckedTable->setItem(row, 0, new QTableWidgetItem(u.value(QStringLiteral("category")).toString()));
        mUncheckedTable->setItem(row, 1, new QTableWidgetItem(u.value(QStringLiteral("target")).toString()));
        mUncheckedTable->setItem(row, 2, new QTableWidgetItem(u.value(QStringLiteral("status")).toString()));
        mUncheckedTable->setItem(row, 3, new QTableWidgetItem(u.value(QStringLiteral("reason")).toString()));
    }

    mAmbiguousTable->setRowCount(0);
    const QJsonArray amb = mAcceptedRegisterJson.value(QStringLiteral("pairing")).toObject().value(QStringLiteral("ambiguous")).toArray();
    for (const QJsonValue &av : amb) {
        const QJsonObject a = av.toObject();
        const QJsonArray prevCands = a.value(QStringLiteral("previous_candidates")).toArray();
        const QJsonArray currCands = a.value(QStringLiteral("current_candidates")).toArray();
        const QString currKey = currCands.isEmpty() ? QString() : currCands.first().toObject().value(QStringLiteral("relative_path")).toString();
        for (const QJsonValue &pv : prevCands) {
            const QString prevKey = pv.toObject().value(QStringLiteral("relative_path")).toString();
            const int row = mAmbiguousTable->rowCount();
            mAmbiguousTable->insertRow(row);
            mAmbiguousTable->setItem(row, 0, new QTableWidgetItem(a.value(QStringLiteral("key")).toString()));
            mAmbiguousTable->setItem(row, 1, new QTableWidgetItem(prevKey));
            mAmbiguousTable->setItem(row, 2, new QTableWidgetItem(currKey));
            mAmbiguousTable->setItem(row, 3, new QTableWidgetItem(a.value(QStringLiteral("reason")).toString()));
        }
    }

    applyFilterToTables();
    if (mRemarksTable->rowCount() > 0) {
        selectRemarkRow(0);
    } else {
        const bool dark = (AiHostRegistry::host() && AiHostRegistry::host()->themeOverride() == 2) ||
                          ((!AiHostRegistry::host() || AiHostRegistry::host()->themeOverride() == 0) &&
                           palette().color(QPalette::Window).lightness() < 128);
        mSourcePreview->setHtml(tr("<p style='color:%1'>Открытых замечаний нет.</p>")
                                    .arg(dark ? QStringLiteral("#4ade80") : QStringLiteral("#16a34a")));
        mOpenDwgBtn->setEnabled(false);
    }
}

void AiChangeRegisterWidget::applyFilterToTables()
{
    for (int r = 0; r < mRemarksTable->rowCount(); ++r) {
        const QString life = mRemarksTable->item(r, 3) ? mRemarksTable->item(r, 3)->text() : QString();
        bool show = true;
        if (mFilterMode == FilterMode::OpenOnly) {
            show = (life == QLatin1String("new") || life == QLatin1String("recurring") || life == QLatin1String("unknown_unconfirmed"));
        } else if (mFilterMode == FilterMode::ClosedOnly) {
            show = (life == QLatin1String("closed"));
        } else if (mFilterMode == FilterMode::UncheckedOnly) {
            show = (life == QLatin1String("unknown_unconfirmed"));
        }
        mRemarksTable->setRowHidden(r, !show);
    }
}

int AiChangeRegisterWidget::visibleRemarkRows() const
{
    int n = 0;
    for (int r = 0; r < mRemarksTable->rowCount(); ++r) {
        if (!mRemarksTable->isRowHidden(r)) ++n;
    }
    return n;
}

int AiChangeRegisterWidget::visibleUncheckedRows() const
{
    return mUncheckedTable->rowCount();
}

int AiChangeRegisterWidget::visibleAmbiguousRows() const
{
    return mAmbiguousTable->rowCount();
}

bool AiChangeRegisterWidget::selectRemarkRow(int row)
{
    if (row < 0 || row >= mRemarksTable->rowCount()) return false;
    mRemarksTable->selectRow(row);
    updateSourcePreviewForRow(row);
    return true;
}

void AiChangeRegisterWidget::onRemarkSelectionChanged()
{
    const auto ranges = mRemarksTable->selectedRanges();
    if (ranges.isEmpty()) return;
    updateSourcePreviewForRow(ranges.first().topRow());
}

void AiChangeRegisterWidget::updateSourcePreviewForRow(int remarkTableRow)
{
    mSelectedDwgPath.clear();
    mSelectedDwgLayout.clear();
    mSelectedDwgHandle.clear();
    mOpenDwgBtn->setEnabled(false);

    const QJsonArray remarks = mAcceptedRegisterJson.value(QStringLiteral("remarks")).toArray();
    if (remarkTableRow < 0 || remarkTableRow >= remarks.size()) return;
    const QJsonObject r = remarks.at(remarkTableRow).toObject();
    const QJsonObject srcs = r.value(QStringLiteral("sources")).toObject();
    const QJsonArray dwgSrcs = srcs.value(QStringLiteral("dwg_sources")).toArray();
    const QJsonArray specSrcs = srcs.value(QStringLiteral("spec_sources")).toArray();

    QString html;
    html += QStringLiteral("<h4>%1 — %2 (%3)</h4>")
                .arg(AiCadOfficeEngine::xmlEscape(r.value(QStringLiteral("item_label")).toString()),
                     AiCadOfficeEngine::xmlEscape(r.value(QStringLiteral("lifecycle_state")).toString()),
                     AiCadOfficeEngine::xmlEscape(r.value(QStringLiteral("rule_id")).toString()));

    if (!dwgSrcs.isEmpty()) {
        html += QStringLiteral("<b>Объекты DWG:</b><ul>");
        for (const QJsonValue &dv : dwgSrcs) {
            const QJsonObject d = dv.toObject();
            if (mSelectedDwgPath.isEmpty()) {
                // Map file label back to full path in current/previous files
                const QString lbl = d.value(QStringLiteral("file")).toString();
                for (const QString &fp : mCurrFiles) {
                    if (fp.endsWith(lbl, Qt::CaseInsensitive) || QFileInfo(fp).fileName() == lbl) {
                        mSelectedDwgPath = fp;
                        break;
                    }
                }
                mSelectedDwgLayout = d.value(QStringLiteral("layout")).toString();
                mSelectedDwgHandle = d.value(QStringLiteral("handle")).toString();
            }
            html += QStringLiteral("<li>%1 | лист: <b>%2</b> (%3) | слой: %4 | handle: <code>%5</code> | insert_id: <code>%6</code></li>")
                        .arg(AiCadOfficeEngine::xmlEscape(d.value(QStringLiteral("file")).toString()),
                             AiCadOfficeEngine::xmlEscape(d.value(QStringLiteral("layout")).toString()),
                             AiCadOfficeEngine::xmlEscape(d.value(QStringLiteral("space")).toString()),
                             AiCadOfficeEngine::xmlEscape(d.value(QStringLiteral("layer")).toString()),
                             AiCadOfficeEngine::xmlEscape(d.value(QStringLiteral("handle")).toString()),
                             AiCadOfficeEngine::xmlEscape(d.value(QStringLiteral("insert_id")).toString()));
        }
        html += QStringLiteral("</ul>");
    }

    if (!specSrcs.isEmpty()) {
        html += QStringLiteral("<b>Ячейки спецификации Excel:</b><ul>");
        QString firstXlsxPath;
        for (const QJsonValue &sv : specSrcs) {
            const QJsonObject s = sv.toObject();
            if (firstXlsxPath.isEmpty()) {
                firstXlsxPath = s.value(QStringLiteral("file_path")).toString();
                if (firstXlsxPath.isEmpty()) {
                    const QString lbl = s.value(QStringLiteral("file")).toString();
                    for (const QString &fp : mCurrFiles) {
                        if (fp.endsWith(lbl, Qt::CaseInsensitive) || QFileInfo(fp).fileName() == lbl) {
                            firstXlsxPath = fp;
                            break;
                        }
                    }
                }
            }
            html += QStringLiteral("<li>%1 | лист: <b>%2</b> | адрес: <code>%3</code> (строка %4) | значение: %5</li>")
                        .arg(AiCadOfficeEngine::xmlEscape(s.value(QStringLiteral("file")).toString()),
                             AiCadOfficeEngine::xmlEscape(s.value(QStringLiteral("sheet")).toString()),
                             AiCadOfficeEngine::xmlEscape(s.value(QStringLiteral("address")).toString()),
                             QString::number(s.value(QStringLiteral("row")).toInt()),
                             QString::number(s.value(QStringLiteral("qty")).toDouble(), 'g', 8));
        }
        html += QStringLiteral("</ul>");
        if (!firstXlsxPath.isEmpty() && QFileInfo::exists(firstXlsxPath)) {
            const QString previewHtml = AiExcelProEngine::renderHtmlPreview(firstXlsxPath, false, 12, 8);
            if (!previewHtml.isEmpty()) {
                html += QStringLiteral("<b>Локальный фрагмент книги Excel (без запуска Excel):</b>") + previewHtml;
            }
        }
    }

    mSourcePreview->setHtml(html);
    mOpenDwgBtn->setEnabled(!mSelectedDwgPath.isEmpty());
}

QString AiChangeRegisterWidget::selectedSourcePreviewHtml() const
{
    return mSourcePreview ? mSourcePreview->toHtml() : QString();
}

void AiChangeRegisterWidget::onOpenDwgSourceClicked()
{
    if (!mSelectedDwgPath.isEmpty()) {
        emit openDwgSourceRequested(mSelectedDwgPath, mSelectedDwgLayout, mSelectedDwgHandle);
    }
}

void AiChangeRegisterWidget::onConfirmAmbiguousClicked()
{
    const auto ranges = mAmbiguousTable->selectedRanges();
    int row = ranges.isEmpty() ? 0 : ranges.first().topRow();
    if (row < 0 || row >= mAmbiguousTable->rowCount()) return;
    const QString prevKey = mAmbiguousTable->item(row, 1) ? mAmbiguousTable->item(row, 1)->text() : QString();
    const QString currKey = mAmbiguousTable->item(row, 2) ? mAmbiguousTable->item(row, 2)->text() : QString();
    confirmManualBinding(prevKey, currKey, QStringLiteral("Подтверждено в UI"));
    mStatusLabel->setText(tr("Добавлена привязка пары: %1 ↔ %2. Нажмите «Проверить комплект».").arg(prevKey, currKey));
}

bool AiChangeRegisterWidget::exportCurrentXlsx(const QString &xlsxPath, QString *errOut) const
{
    if (!mHasAcceptedResult) {
        if (errOut) *errOut = tr("Нет завершённого расчёта ведомости.");
        return false;
    }
    return AiChangeRegisterService::exportXlsx(mAcceptedRegisterJson, xlsxPath, errOut);
}

bool AiChangeRegisterWidget::exportCurrentJson(const QString &jsonPath, QString *errOut) const
{
    if (!mHasAcceptedResult) {
        if (errOut) *errOut = tr("Нет завершённого расчёта ведомости.");
        return false;
    }
    return AiChangeRegisterService::exportJson(mAcceptedRegisterJson, jsonPath, errOut);
}

void AiChangeRegisterWidget::onAddPreviousClicked()
{
    const QStringList picked = QFileDialog::getOpenFileNames(
        this, tr("Выберите файлы предыдущей ревизии"), mPrevRootDir,
        tr("Инженерные документы (*.dwg *.dxf *.xlsx *.xlsm *.xls *.docx *.pdf);;Все файлы (*.*)"));
    if (!picked.isEmpty()) addPreviousFiles(picked);
}

void AiChangeRegisterWidget::onAddCurrentClicked()
{
    const QStringList picked = QFileDialog::getOpenFileNames(
        this, tr("Выберите файлы текущей ревизии"), mCurrRootDir,
        tr("Инженерные документы (*.dwg *.dxf *.xlsx *.xlsm *.xls *.docx *.pdf);;Все файлы (*.*)"));
    if (!picked.isEmpty()) addCurrentFiles(picked);
}

void AiChangeRegisterWidget::onClearPreviousClicked()
{
    mPrevFiles.clear();
    refreshFileLists();
}

void AiChangeRegisterWidget::onClearCurrentClicked()
{
    mCurrFiles.clear();
    refreshFileLists();
}

void AiChangeRegisterWidget::onExportXlsxClicked()
{
    const QString out = QFileDialog::getSaveFileName(this, tr("Сохранить ведомость XLSX"),
                                                     QStringLiteral("Ведомость_изменений.xlsx"),
                                                     tr("Excel Workbook (*.xlsx)"));
    if (out.isEmpty()) return;
    QString err;
    if (!exportCurrentXlsx(out, &err)) {
        QMessageBox::warning(this, tr("Экспорт XLSX"), err);
    } else {
        mStatusLabel->setText(tr("Сохранено: %1").arg(QDir::toNativeSeparators(out)));
    }
}

void AiChangeRegisterWidget::onExportJsonClicked()
{
    const QString out = QFileDialog::getSaveFileName(this, tr("Сохранить ведомость JSON"),
                                                     QStringLiteral("register.json"),
                                                     tr("JSON (*.json)"));
    if (out.isEmpty()) return;
    QString err;
    if (!exportCurrentJson(out, &err)) {
        QMessageBox::warning(this, tr("Экспорт JSON"), err);
    } else {
        mStatusLabel->setText(tr("Сохранено: %1").arg(QDir::toNativeSeparators(out)));
    }
}
