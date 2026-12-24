#include "AiOfficeStudioWidget.h"
#include "AiHostBridge.h"
#include "documents/AiWordDocumentModel.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

AiOfficeStudioWidget::AiOfficeStudioWidget(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
}

void AiOfficeStudioWidget::buildUi()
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
            "QTabWidget::pane { background-color: #0d1117; border: 1px solid #30363d; border-radius: 4px; }"
            "QTabBar::tab { background-color: #161b22; color: #94a3b8; border: 1px solid #30363d; border-bottom: none; padding: 5px 10px; margin-right: 2px; border-top-left-radius: 4px; border-top-right-radius: 4px; }"
            "QTabBar::tab:selected { background-color: #0d1117; color: #f8fafc; font-weight: bold; }"
            "QTabBar::tab:hover:!selected { background-color: #21262d; color: #e2e8f0; }"
            "QLineEdit, QPlainTextEdit, QListWidget { background-color: #161b22; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 3px 6px; }"
            "QTableWidget { background-color: #0d1117; alternate-background-color: #161b22; color: #e2e8f0; gridline-color: #30363d; border: 1px solid #30363d; }"
            "QHeaderView, QHeaderView::section, QTableCornerButton::section { background-color: #161b22; color: #cbd5e1; border: 1px solid #30363d; padding: 4px; }"
            "QPushButton { background-color: #21262d; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 4px 10px; }"
            "QPushButton:hover { background-color: #30363d; }"
            "QToolButton { background-color: #21262d; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 2px 4px; }"
            "QToolButton:hover { background-color: #30363d; }"
            "QToolButton:checked { background-color: #1f6feb; border-color: #388bfd; }"
            "QCheckBox, QLabel { color: #e2e8f0; background: transparent; }"
            "QCheckBox { min-height: 20px; spacing: 6px; }"
            "QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid #64748b; border-radius: 3px; background-color: #161b22; }"
            "QCheckBox::indicator:hover { border-color: #93c5fd; }"
            "QCheckBox::indicator:checked { background-color: #1f6feb; border: 2px solid #93c5fd; }"
            "QCheckBox::indicator:disabled { background-color: #11161d; border-color: #30363d; }"
            "QSplitter::handle { background-color: #30363d; }"));
    }
    const QString mutedColor = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    auto *hdr = new QLabel(
        tr("📄 Office-студия ядра AiCore (без Microsoft Office / CLI-обёрток): модель Word, Track Changes Redline, пересчёт формул Excel, постраничный PDF и сборка тома."),
        this);
    hdr->setWordWrap(true);
    hdr->setStyleSheet(QStringLiteral("font-size: 8.5pt; color: %1;").arg(mutedColor));
    root->addWidget(hdr);

    mTabs = new QTabWidget(this);
    mTabs->addTab(buildWordTab(mTabs), tr("📝 Word и Redline"));
    mTabs->addTab(buildExcelTab(mTabs), tr("📊 Формулы Excel"));
    mTabs->addTab(buildPdfTab(mTabs), tr("📕 Страницы PDF"));
    mTabs->addTab(buildVolumeTab(mTabs), tr("📦 Сборка тома"));
    root->addWidget(mTabs, 1);
}

void AiOfficeStudioWidget::setActiveTab(int index)
{
    if (mTabs && index >= 0 && index < mTabs->count()) {
        mTabs->setCurrentIndex(index);
    }
}

// ============================================================================
// Tab 0: Word Model + Track Changes Redline
// ============================================================================

QWidget *AiOfficeStudioWidget::buildWordTab(QWidget *parent)
{
    auto *page = new QWidget(parent);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(8, 8, 8, 8);
    lay->setSpacing(6);

    auto makeRow = [&](const QString &lbl, QLineEdit *&edit, const QString &filter, bool saveDlg) {
        auto *row = new QHBoxLayout();
        row->addWidget(new QLabel(lbl, page), 0);
        edit = new QLineEdit(page);
        auto *btn = new QPushButton(tr("…"), page);
        btn->setFixedWidth(28);
        connect(btn, &QPushButton::clicked, this, [this, edit, filter, saveDlg]() {
            const QString p = saveDlg
                ? QFileDialog::getSaveFileName(this, tr("Сохранить DOCX"), edit->text(), filter)
                : QFileDialog::getOpenFileName(this, tr("Выбрать DOCX"), edit->text(), filter);
            if (!p.isEmpty()) edit->setText(p);
        });
        row->addWidget(edit, 1);
        row->addWidget(btn, 0);
        lay->addLayout(row);
    };

    makeRow(tr("Базовый / текущий DOCX:"), mWordOldEdit, tr("Word (*.docx)"), false);
    makeRow(tr("Новая версия DOCX:"), mWordNewEdit, tr("Word (*.docx)"), false);
    makeRow(tr("Выходной Redline (.docx):"), mWordRedlineOutEdit, tr("Word (*.docx)"), true);

    auto *btnRow = new QHBoxLayout();
    auto *inspectBtn = new QPushButton(tr("📖 Разобрать модель (AiWordDocumentModel)"), page);
    inspectBtn->setCursor(Qt::PointingHandCursor);
    connect(inspectBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onWordInspectClicked);

    auto *redlineBtn = new QPushButton(tr("⇄ Сравнить и создать Redline (.docx)"), page);
    redlineBtn->setCursor(Qt::PointingHandCursor);
    connect(redlineBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onWordRedlineClicked);

    btnRow->addWidget(inspectBtn);
    btnRow->addWidget(redlineBtn);
    btnRow->addStretch(1);
    lay->addLayout(btnRow);

    mWordSummaryView = new QPlainTextEdit(page);
    mWordSummaryView->setReadOnly(true);
    lay->addWidget(mWordSummaryView, 1);
    return page;
}

bool AiOfficeStudioWidget::inspectWordFile(const QString &docxPath, QString *errOut)
{
    AiWordDocumentModel model;
    QString err;
    if (!AiWordDocumentModel::loadFromFile(docxPath, model, &err)) {
        if (errOut) *errOut = err;
        if (mWordSummaryView) {
            mWordSummaryView->setPlainText(tr("Ошибка чтения Word-модели: %1").arg(err));
        }
        return false;
    }

    int paras = 0;
    int tables = 0;
    for (const AiWordBlock &b : model.mainBody.blocks) {
        if (b.kind == AiWordBlock::Kind::Paragraph) ++paras;
        else if (b.kind == AiWordBlock::Kind::Table) ++tables;
    }

    QStringList lines;
    lines << QStringLiteral("Файл: %1").arg(docxPath);
    lines << QStringLiteral("complete: %1 | SHA-256: %2")
                 .arg(model.complete ? QStringLiteral("true") : QStringLiteral("false"),
                      model.revisionSha256);
    lines << QStringLiteral("Абзацев (main): %1 | Таблиц: %2 | Колонтитулов: %3/%4 | Комментариев: %5 | Tracked Changes: %6")
                 .arg(paras)
                 .arg(tables)
                 .arg(model.headers.size())
                 .arg(model.footers.size())
                 .arg(model.comments.size())
                 .arg(model.trackedChanges.size());
    lines << QString();
    lines << QStringLiteral("--- Извлечённый текст ---");
    lines << model.mainBody.plainText().left(4000);
    if (mWordOldEdit) {
        mWordOldEdit->setText(docxPath);
    }
    if (mWordSummaryView) {
        mWordSummaryView->setPlainText(lines.join(QLatin1Char('\n')));
    }
    return true;
}

bool AiOfficeStudioWidget::compareAndGenerateRedline(const QString &oldDocx,
                                                     const QString &newDocx,
                                                     const QString &outRedlineDocx,
                                                     AiWordRedlineResult *resOut)
{
    AiWordRedlineRequest req;
    req.oldDocxPath = oldDocx;
    req.newDocxPath = newDocx;
    req.outputRedlinePath = outRedlineDocx;
    req.author = QStringLiteral("AiCore Studio");
    req.overwriteDest = true;

    AiWordRedlineResult res;
    const bool ok = AiWordDiffRedlineEngine::generateRedlineDocx(req, res) && res.ok;
    if (resOut) *resOut = res;

    QStringList lines;
    lines << QStringLiteral("Redline DOCX: %1").arg(ok ? res.outputPath : res.error);
    lines << QStringLiteral("Изменений: %1 | Вставок (w:ins): %2 | Удалений (w:del): %3 | identical=%4")
                 .arg(res.diffReport.changes.size())
                 .arg(res.totalInsertions)
                 .arg(res.totalDeletions)
                 .arg(res.diffReport.identical ? QStringLiteral("true") : QStringLiteral("false"));
    for (const AiWordDiffItem &it : res.diffReport.changes) {
        lines << QStringLiteral("  • [%1] '%2' → '%3'")
                     .arg(it.kind, it.oldText.left(80), it.newText.left(80));
    }
    if (mWordSummaryView) {
        mWordSummaryView->setPlainText(lines.join(QLatin1Char('\n')));
    }
    return ok;
}

QString AiOfficeStudioWidget::wordSummaryText() const
{
    return mWordSummaryView ? mWordSummaryView->toPlainText() : QString();
}

void AiOfficeStudioWidget::onWordInspectClicked()
{
    const QString path = mWordOldEdit ? mWordOldEdit->text().trimmed() : QString();
    QString err;
    if (!inspectWordFile(path, &err)) {
        QMessageBox::warning(this, tr("Модель Word"), err);
    }
}

void AiOfficeStudioWidget::onWordRedlineClicked()
{
    const QString oldP = mWordOldEdit ? mWordOldEdit->text().trimmed() : QString();
    const QString newP = mWordNewEdit ? mWordNewEdit->text().trimmed() : QString();
    const QString outP = mWordRedlineOutEdit ? mWordRedlineOutEdit->text().trimmed() : QString();
    AiWordRedlineResult res;
    if (!compareAndGenerateRedline(oldP, newP, outP, &res)) {
        QMessageBox::warning(this, tr("Redline DOCX"), res.error);
    }
}

// ============================================================================
// Tab 1: Excel Formula Evaluator & Targeted Edits
// ============================================================================

QWidget *AiOfficeStudioWidget::buildExcelTab(QWidget *parent)
{
    auto *page = new QWidget(parent);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(8, 8, 8, 8);
    lay->setSpacing(6);

    auto *srcRow = new QHBoxLayout();
    srcRow->addWidget(new QLabel(tr("Книга XLSX:"), page));
    mExcelPathEdit = new QLineEdit(page);
    auto *pickBtn = new QPushButton(tr("…"), page);
    pickBtn->setFixedWidth(28);
    connect(pickBtn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getOpenFileName(this, tr("Выбрать XLSX"), mExcelPathEdit->text(), tr("Excel (*.xlsx)"));
        if (!p.isEmpty()) mExcelPathEdit->setText(p);
    });
    auto *evalBtn = new QPushButton(tr("🧮 Пересчитать формулы"), page);
    evalBtn->setCursor(Qt::PointingHandCursor);
    connect(evalBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onExcelEvaluateClicked);
    srcRow->addWidget(mExcelPathEdit, 1);
    srcRow->addWidget(pickBtn);
    srcRow->addWidget(evalBtn);
    lay->addLayout(srcRow);

    const bool dark = (AiHostRegistry::host() && AiHostRegistry::host()->themeOverride() == 2) ||
                      ((!AiHostRegistry::host() || AiHostRegistry::host()->themeOverride() == 0) &&
                       palette().color(QPalette::Window).lightness() < 128);
    mExcelStatusLabel = new QLabel(tr("Укажите файл .xlsx для локального пересчёта формул."), page);
    mExcelStatusLabel->setStyleSheet(QStringLiteral("font-size: 8.5pt; color: %1;").arg(dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b")));
    lay->addWidget(mExcelStatusLabel);

    mExcelTable = new QTableWidget(0, 5, page);
    mExcelTable->setHorizontalHeaderLabels({tr("Адрес"), tr("Формула"), tr("Вычислено"), tr("Кэш"), tr("Статус")});
    mExcelTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mExcelTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mExcelTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    lay->addWidget(mExcelTable, 1);

    auto *editRow = new QHBoxLayout();
    mExcelSheetEdit = new QLineEdit(page);
    mExcelSheetEdit->setPlaceholderText(tr("Лист"));
    mExcelCellEdit = new QLineEdit(page);
    mExcelCellEdit->setPlaceholderText(tr("Ячейка (напр. B2)"));
    mExcelValueEdit = new QLineEdit(page);
    mExcelValueEdit->setPlaceholderText(tr("Новое число"));
    mExcelOutPathEdit = new QLineEdit(page);
    mExcelOutPathEdit->setPlaceholderText(tr("Выходной .xlsx..."));
    auto *applyBtn = new QPushButton(tr("✏️ Применить и пересчитать"), page);
    applyBtn->setCursor(Qt::PointingHandCursor);
    connect(applyBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onExcelApplyEditClicked);

    editRow->addWidget(mExcelSheetEdit);
    editRow->addWidget(mExcelCellEdit);
    editRow->addWidget(mExcelValueEdit);
    editRow->addWidget(mExcelOutPathEdit, 1);
    editRow->addWidget(applyBtn);
    lay->addLayout(editRow);

    return page;
}

bool AiOfficeStudioWidget::evaluateExcelFile(const QString &xlsxPath,
                                             AiExcelWorkbookEvalReport *repOut,
                                             QString *errOut)
{
    AiExcelWorkbookEvalReport rep;
    if (!AiExcelFormulaEvaluator::evaluateFile(xlsxPath, rep, errOut) || !rep.ok) {
        if (mExcelStatusLabel) {
            mExcelStatusLabel->setText(tr("Ошибка расчёта Excel: %1").arg(rep.error));
        }
        return false;
    }
    if (repOut) *repOut = rep;

    if (mExcelTable) {
        const QList<AiExcelEvalCellResult> cells = rep.cellsByAddress.values();
        mExcelTable->setRowCount(cells.size());
        for (int r = 0; r < cells.size(); ++r) {
            const AiExcelEvalCellResult &c = cells.at(r);
            mExcelTable->setItem(r, 0, new QTableWidgetItem(c.address));
            mExcelTable->setItem(r, 1, new QTableWidgetItem(c.formula));
            mExcelTable->setItem(r, 2, new QTableWidgetItem(c.computed.toDisplayString()));
            mExcelTable->setItem(r, 3, new QTableWidgetItem(c.hadCachedValue ? c.cachedValue : QStringLiteral("—")));
            mExcelTable->setItem(r, 4, new QTableWidgetItem(c.staleCache ? tr("%1 (уст. кэш)").arg(c.status) : c.status));
        }
    }
    if (mExcelPathEdit) {
        mExcelPathEdit->setText(xlsxPath);
    }
    if (mExcelStatusLabel) {
        mExcelStatusLabel->setText(
            tr("Формул: %1 · Устаревших кэшей: %2 · Ошибок: %3 · Внешний пересчёт: %4")
                .arg(rep.cellsByAddress.size())
                .arg(rep.staleCacheAddresses.size())
                .arg(rep.errorAddresses.size())
                .arg(rep.requiresExternalRecalcAddresses.size()));
    }
    return true;
}

bool AiOfficeStudioWidget::applyExcelCellEdit(const QString &xlsxPath,
                                                const QString &outXlsxPath,
                                                const QString &sheetName,
                                                const QString &cellRef,
                                                double numericValue,
                                                AiExcelTargetedEditResult *resOut)
{
    AiExcelTargetedEditRequest req;
    req.sourcePath = xlsxPath;
    req.outputPath = outXlsxPath;
    req.overwriteDest = true;
    req.updateComputedCaches = true;

    AiExcelCellEditOp op;
    op.sheetName = sheetName;
    op.cellRef = cellRef;
    op.kind = AiExcelCellEditOp::Kind::SetNumber;
    op.numberValue = numericValue;
    req.edits.append(op);

    AiExcelTargetedEditResult res;
    const bool ok = AiExcelFormulaEvaluator::applyTargetedEdits(req, res) && res.ok;
    if (resOut) *resOut = res;
    if (ok) {
        if (mExcelPathEdit) mExcelPathEdit->setText(res.outputPath);
        evaluateExcelFile(res.outputPath);
    } else if (mExcelStatusLabel) {
        mExcelStatusLabel->setText(tr("Ошибка правки: %1").arg(res.error));
    }
    return ok;
}

int AiOfficeStudioWidget::excelRowCount() const
{
    return mExcelTable ? mExcelTable->rowCount() : 0;
}

void AiOfficeStudioWidget::onExcelEvaluateClicked()
{
    QString err;
    if (!evaluateExcelFile(mExcelPathEdit ? mExcelPathEdit->text().trimmed() : QString(), nullptr, &err)) {
        if (!err.isEmpty()) QMessageBox::warning(this, tr("Формулы Excel"), err);
    }
}

void AiOfficeStudioWidget::onExcelApplyEditClicked()
{
    bool numOk = false;
    const double val = mExcelValueEdit ? mExcelValueEdit->text().trimmed().toDouble(&numOk) : 0.0;
    if (!numOk) {
        QMessageBox::warning(this, tr("Правка Excel"), tr("Введите числовое значение для ячейки."));
        return;
    }
    AiExcelTargetedEditResult res;
    if (!applyExcelCellEdit(mExcelPathEdit ? mExcelPathEdit->text().trimmed() : QString(),
                            mExcelOutPathEdit ? mExcelOutPathEdit->text().trimmed() : QString(),
                            mExcelSheetEdit ? mExcelSheetEdit->text().trimmed() : QString(),
                            mExcelCellEdit ? mExcelCellEdit->text().trimmed() : QString(),
                            val, &res)) {
        QMessageBox::warning(this, tr("Правка Excel"), res.error);
    }
}

// ============================================================================
// Tab 2: PDF Page-by-Page Navigator
// ============================================================================

QWidget *AiOfficeStudioWidget::buildPdfTab(QWidget *parent)
{
    auto *page = new QWidget(parent);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(8, 8, 8, 8);
    lay->setSpacing(6);

    auto *topRow = new QHBoxLayout();
    topRow->addWidget(new QLabel(tr("PDF:"), page));
    mPdfPathEdit = new QLineEdit(page);
    auto *pickBtn = new QPushButton(tr("…"), page);
    pickBtn->setFixedWidth(28);
    connect(pickBtn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getOpenFileName(this, tr("Выбрать PDF"), mPdfPathEdit->text(), tr("PDF (*.pdf)"));
        if (!p.isEmpty()) mPdfPathEdit->setText(p);
    });
    mPdfRangeEdit = new QLineEdit(page);
    mPdfRangeEdit->setPlaceholderText(tr("Страницы (напр. 1-3,5)"));
    mPdfRangeEdit->setMaximumWidth(160);
    mPdfOcrCheck = new QCheckBox(tr("Windows OCR"), page);
    mPdfOcrCheck->setChecked(true);
    auto *readBtn = new QPushButton(tr("📄 Прочитать постранично"), page);
    readBtn->setCursor(Qt::PointingHandCursor);
    connect(readBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onPdfReadClicked);

    topRow->addWidget(mPdfPathEdit, 1);
    topRow->addWidget(pickBtn);
    topRow->addWidget(mPdfRangeEdit);
    topRow->addWidget(mPdfOcrCheck);
    topRow->addWidget(readBtn);
    lay->addLayout(topRow);

    auto *navRow = new QHBoxLayout();
    mPdfPrevBtn = new QPushButton(tr("◀ Пред."), page);
    mPdfNextBtn = new QPushButton(tr("След. ▶"), page);
    mPdfPageLabel = new QLabel(tr("Страница: —"), page);
    connect(mPdfPrevBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onPdfPrevPageClicked);
    connect(mPdfNextBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onPdfNextPageClicked);
    navRow->addWidget(mPdfPrevBtn);
    navRow->addWidget(mPdfPageLabel, 1);
    navRow->addWidget(mPdfNextBtn);
    lay->addLayout(navRow);

    auto *split = new QSplitter(Qt::Horizontal, page);
    mPdfPageList = new QListWidget(split);
    connect(mPdfPageList, &QListWidget::currentRowChanged, this, &AiOfficeStudioWidget::onPdfPageRowChanged);
    mPdfPageTextView = new QPlainTextEdit(split);
    mPdfPageTextView->setReadOnly(true);
    split->addWidget(mPdfPageList);
    split->addWidget(mPdfPageTextView);
    split->setStretchFactor(0, 28);
    split->setStretchFactor(1, 72);
    lay->addWidget(split, 1);

    return page;
}

bool AiOfficeStudioWidget::loadPdfFile(const QString &pdfPath,
                                       const QString &pageRange,
                                       bool enableOcr,
                                       QString *errOut)
{
    AiPdfReadRequest req;
    req.filePath = pdfPath;
    req.pageRange = pageRange;
    req.enableOcr = enableOcr;

    AiPdfReadResult out;
    if (!AiPdfDocumentReader::readPdf(req, out) || !out.ok) {
        if (errOut) *errOut = out.error;
        if (mPdfPageTextView) mPdfPageTextView->setPlainText(tr("Ошибка чтения PDF: %1").arg(out.error));
        return false;
    }

    mPdfResult = out;
    if (mPdfPathEdit) mPdfPathEdit->setText(pdfPath);
    if (mPdfPageList) {
        mPdfPageList->clear();
        for (const AiPdfPageContent &pg : mPdfResult.pages) {
            mPdfPageList->addItem(
                tr("Стр. %1 (%2 · %3°)")
                    .arg(pg.pageNumber)
                    .arg(pg.contentKind)
                    .arg(pg.rotationDegrees));
        }
        if (!mPdfResult.pages.isEmpty()) {
            mPdfPageList->setCurrentRow(0);
            onPdfPageRowChanged(0);
        }
    }
    return true;
}

bool AiOfficeStudioWidget::selectPdfPageIndex(int index)
{
    if (!mPdfPageList || index < 0 || index >= mPdfResult.pages.size()) {
        return false;
    }
    mPdfPageList->setCurrentRow(index);
    return true;
}

int AiOfficeStudioWidget::currentPdfPageIndex() const
{
    return mPdfPageList ? mPdfPageList->currentRow() : -1;
}

QString AiOfficeStudioWidget::pdfPageText() const
{
    return mPdfPageTextView ? mPdfPageTextView->toPlainText() : QString();
}

void AiOfficeStudioWidget::onPdfReadClicked()
{
    QString err;
    if (!loadPdfFile(mPdfPathEdit ? mPdfPathEdit->text().trimmed() : QString(),
                     mPdfRangeEdit ? mPdfRangeEdit->text().trimmed() : QString(),
                     mPdfOcrCheck && mPdfOcrCheck->isChecked(),
                     &err)) {
        if (!err.isEmpty()) QMessageBox::warning(this, tr("Чтение PDF"), err);
    }
}

void AiOfficeStudioWidget::onPdfPrevPageClicked()
{
    const int cur = currentPdfPageIndex();
    if (cur > 0) selectPdfPageIndex(cur - 1);
}

void AiOfficeStudioWidget::onPdfNextPageClicked()
{
    const int cur = currentPdfPageIndex();
    if (cur + 1 < pdfPageCount()) selectPdfPageIndex(cur + 1);
}

void AiOfficeStudioWidget::onPdfPageRowChanged(int row)
{
    if (row < 0 || row >= mPdfResult.pages.size()) {
        if (mPdfPageLabel) mPdfPageLabel->setText(tr("Страница: —"));
        if (mPdfPageTextView) mPdfPageTextView->clear();
        return;
    }
    const AiPdfPageContent &pg = mPdfResult.pages.at(row);
    if (mPdfPageLabel) {
        mPdfPageLabel->setText(
            tr("Страница %1 из %2 (поворот: %3°, тип: %4, фрагментов: %5)")
                .arg(pg.pageNumber)
                .arg(mPdfResult.totalPages)
                .arg(pg.rotationDegrees)
                .arg(pg.contentKind)
                .arg(pg.fragments.size()));
    }
    if (mPdfPrevBtn) mPdfPrevBtn->setEnabled(row > 0);
    if (mPdfNextBtn) mPdfNextBtn->setEnabled(row + 1 < mPdfResult.pages.size());
    if (mPdfPageTextView) {
        mPdfPageTextView->setPlainText(pg.combinedText);
    }
}

// ============================================================================
// Tab 3: Volume Release Assembler (PDF + Index + Bookmarks + Manifest)
// ============================================================================

QWidget *AiOfficeStudioWidget::buildVolumeTab(QWidget *parent)
{
    auto *page = new QWidget(parent);
    auto *lay = new QVBoxLayout(page);
    lay->setContentsMargins(8, 8, 8, 8);
    lay->setSpacing(6);

    auto *metaRow = new QHBoxLayout();
    mVolCodeEdit = new QLineEdit(QStringLiteral("ТОМ 1"), page);
    mVolCodeEdit->setPlaceholderText(tr("Шифр тома"));
    mVolProjectEdit = new QLineEdit(QStringLiteral("Проект"), page);
    mVolProjectEdit->setPlaceholderText(tr("Наименование проекта"));
    mVolOutDirEdit = new QLineEdit(page);
    mVolOutDirEdit->setPlaceholderText(tr("Папка вывода..."));
    mVolBaseNameEdit = new QLineEdit(QStringLiteral("volume_release"), page);
    mVolBaseNameEdit->setPlaceholderText(tr("Базовое имя файла"));
    metaRow->addWidget(new QLabel(tr("Том:"), page));
    metaRow->addWidget(mVolCodeEdit);
    metaRow->addWidget(new QLabel(tr("Проект:"), page));
    metaRow->addWidget(mVolProjectEdit);
    metaRow->addWidget(new QLabel(tr("Папка:"), page));
    metaRow->addWidget(mVolOutDirEdit, 1);
    metaRow->addWidget(new QLabel(tr("Файл:"), page));
    metaRow->addWidget(mVolBaseNameEdit);
    lay->addLayout(metaRow);

    mVolEntriesTable = new QTableWidget(0, 4, page);
    mVolEntriesTable->setHorizontalHeaderLabels({tr("Тип"), tr("Раздел"), tr("Заголовок"), tr("Путь к файлу")});
    mVolEntriesTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mVolEntriesTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    lay->addWidget(mVolEntriesTable, 1);

    auto *btnRow = new QHBoxLayout();
    auto *addBtn = new QPushButton(tr("➕ Добавить PDF/Office…"), page);
    connect(addBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onVolumeAddFilesClicked);
    auto *remBtn = new QPushButton(tr("✕ Удалить выбранный"), page);
    connect(remBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onVolumeRemoveSelectedClicked);
    auto *buildBtn = new QPushButton(tr("📦 Собрать том (PDF + Манифест)"), page);
    buildBtn->setCursor(Qt::PointingHandCursor);
    connect(buildBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onVolumeAssembleClicked);
    btnRow->addWidget(addBtn);
    btnRow->addWidget(remBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(buildBtn);
    lay->addLayout(btnRow);

    mVolSummaryView = new QPlainTextEdit(page);
    mVolSummaryView->setReadOnly(true);
    mVolSummaryView->setMaximumHeight(150);
    lay->addWidget(mVolSummaryView);
    return page;
}

void AiOfficeStudioWidget::addVolumeFile(const QString &filePath,
                                         const QString &sectionCode,
                                         const QString &title)
{
    if (!mVolEntriesTable || filePath.trimmed().isEmpty()) {
        return;
    }
    const QFileInfo fi(filePath);
    const QString ext = fi.suffix().toLower();
    const QString kind = (ext == QLatin1String("docx") || ext == QLatin1String("xlsx"))
        ? ext
        : QStringLiteral("pdf");
    const int r = mVolEntriesTable->rowCount();
    mVolEntriesTable->insertRow(r);
    mVolEntriesTable->setItem(r, 0, new QTableWidgetItem(kind));
    mVolEntriesTable->setItem(r, 1, new QTableWidgetItem(sectionCode.isEmpty() ? QStringLiteral("Р%1").arg(r + 1) : sectionCode));
    mVolEntriesTable->setItem(r, 2, new QTableWidgetItem(title.isEmpty() ? fi.completeBaseName() : title));
    mVolEntriesTable->setItem(r, 3, new QTableWidgetItem(filePath));
}

bool AiOfficeStudioWidget::assembleVolumeRelease(const QString &volumeCode,
                                                 const QString &projectName,
                                                 const QString &outputDir,
                                                 const QString &baseName,
                                                 AiVolumeReleaseResult *resOut)
{
    AiVolumeReleaseRequest req;
    req.volumeCode = volumeCode;
    req.projectName = projectName;
    req.outputDir = outputDir;
    req.volumeBaseName = baseName;
    req.overwriteDest = true;

    if (mVolEntriesTable) {
        for (int r = 0; r < mVolEntriesTable->rowCount(); ++r) {
            AiVolumeArtifactEntry e;
            e.artifactId = QStringLiteral("vol_%1").arg(r + 1);
            e.kind = mVolEntriesTable->item(r, 0)->text().trimmed();
            e.sectionCode = mVolEntriesTable->item(r, 1)->text().trimmed();
            e.title = mVolEntriesTable->item(r, 2)->text().trimmed();
            e.sourcePath = mVolEntriesTable->item(r, 3)->text().trimmed();
            req.entries.append(e);
        }
    }

    AiVolumeReleaseResult res;
    const bool ok = AiVolumeReleaseAssembler::assembleVolume(req, res) && res.ok;
    if (resOut) *resOut = res;

    QStringList lines;
    lines << QStringLiteral("Сборка тома %1: %2 (страниц: %3, complete=%4)")
                 .arg(volumeCode,
                      ok ? QStringLiteral("УСПЕХ") : res.error)
                 .arg(res.totalPages)
                 .arg(res.complete ? QStringLiteral("true") : QStringLiteral("false"));
    if (!res.volumePdfPath.isEmpty()) {
        lines << QStringLiteral("PDF: %1").arg(res.volumePdfPath);
    }
    if (!res.manifestJsonPath.isEmpty()) {
        lines << QStringLiteral("Манифест: %1").arg(res.manifestJsonPath);
    }
    if (!res.structureFingerprintSha256.isEmpty()) {
        lines << QStringLiteral("Отпечаток структуры SHA-256: %1").arg(res.structureFingerprintSha256);
    }
    for (const AiVolumeSheetIndexEntry &si : res.sheetIndex) {
        lines << QStringLiteral("  • [%1] %2 — стр. %3..%4")
                     .arg(si.sectionCode, si.title)
                     .arg(si.startPage)
                     .arg(si.endPage);
    }
    if (mVolSummaryView) {
        mVolSummaryView->setPlainText(lines.join(QLatin1Char('\n')));
    }
    return ok;
}

QString AiOfficeStudioWidget::volumeSummaryText() const
{
    return mVolSummaryView ? mVolSummaryView->toPlainText() : QString();
}

void AiOfficeStudioWidget::onVolumeAddFilesClicked()
{
    const QStringList files = QFileDialog::getOpenFileNames(
        this,
        tr("Добавить документы в том"),
        QString(),
        tr("Документы (*.pdf *.docx *.xlsx)"));
    for (const QString &f : files) {
        addVolumeFile(f);
    }
}

void AiOfficeStudioWidget::onVolumeRemoveSelectedClicked()
{
    if (!mVolEntriesTable) return;
    const int row = mVolEntriesTable->currentRow();
    if (row >= 0) mVolEntriesTable->removeRow(row);
}

void AiOfficeStudioWidget::onVolumeAssembleClicked()
{
    AiVolumeReleaseResult res;
    if (!assembleVolumeRelease(mVolCodeEdit ? mVolCodeEdit->text().trimmed() : QString(),
                               mVolProjectEdit ? mVolProjectEdit->text().trimmed() : QString(),
                               mVolOutDirEdit ? mVolOutDirEdit->text().trimmed() : QString(),
                               mVolBaseNameEdit ? mVolBaseNameEdit->text().trimmed() : QString(),
                               &res)) {
        QMessageBox::warning(this, tr("Сборка тома"), res.error);
    }
}
