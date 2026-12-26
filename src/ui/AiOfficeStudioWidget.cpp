#include "AiOfficeStudioWidget.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "documents/AiWordDocumentModel.h"

#include <QAbstractItemView>
#include <QByteArray>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPdfDocument>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>

#include <algorithm>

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
// Tab 2: PDF Studio (Preview, Title Block, 2D Tables -> XLSX, Redline-Diff, Vector -> DXF)
// ============================================================================

namespace {

QImage decodePngDataUrl(const QString &dataUrl)
{
    const int comma = dataUrl.indexOf(QLatin1Char(','));
    if (comma < 0) return {};
    const QByteArray raw = QByteArray::fromBase64(dataUrl.mid(comma + 1).toLatin1());
    if (raw.isEmpty()) return {};
    QImage img;
    img.loadFromData(raw, "PNG");
    return img;
}

QImage renderPdfPageImage(const QString &pdfPath, int pageIndex0, int maxDimPx = 1100)
{
    if (pdfPath.isEmpty() || pageIndex0 < 0 || !QFileInfo::exists(pdfPath)) return {};
    if (!AiPdfDocumentReader::ensurePdfRuntime()) return {};
    QPdfDocument doc;
    if (doc.load(pdfPath) != QPdfDocument::Error::None || pageIndex0 >= doc.pageCount()) {
        return {};
    }
    QSizeF pt = doc.pagePointSize(pageIndex0);
    if (!pt.isValid() || pt.width() <= 0.0 || pt.height() <= 0.0) {
        pt = QSizeF(595.0, 842.0);
    }
    const double sc = double(qMax(240, maxDimPx)) / qMax(pt.width(), pt.height());
    const QSize targetPx(qMax(120, qRound(pt.width() * sc)),
                         qMax(120, qRound(pt.height() * sc)));
    const QImage raw = doc.render(pageIndex0, targetPx);
    doc.close();
    if (raw.isNull()) return {};
    QImage white(raw.size(), QImage::Format_RGB32);
    white.fill(Qt::white);
    QPainter p(&white);
    p.drawImage(0, 0, raw);
    p.end();
    return white;
}

QString titleBlockFieldLabel(const QString &key)
{
    static const QHash<QString, QString> kLabels = {
        {QStringLiteral("code"), QStringLiteral("Шифр документа")},
        {QStringLiteral("title"), QStringLiteral("Наименование")},
        {QStringLiteral("sheet"), QStringLiteral("Лист")},
        {QStringLiteral("sheets_total"), QStringLiteral("Листов")},
        {QStringLiteral("scale"), QStringLiteral("Масштаб")},
        {QStringLiteral("stage"), QStringLiteral("Стадия")},
        {QStringLiteral("organization"), QStringLiteral("Организация")},
        {QStringLiteral("revision"), QStringLiteral("Изменение")}
    };
    return kLabels.value(key, key);
}

QString sanitizeExcelSheetName(const QString &raw, QSet<QString> &usedLower)
{
    QString s = raw.trimmed();
    for (const QChar c : QStringLiteral("\\/?*[]:")) {
        s.replace(c, QLatin1Char('_'));
    }
    if (s.isEmpty()) s = QStringLiteral("Таблица");
    if (s.size() > 31) s = s.left(31);
    QString candidate = s;
    int suffix = 2;
    while (usedLower.contains(candidate.toLower())) {
        const QString tag = QStringLiteral("_%1").arg(suffix++);
        candidate = s.left(31 - tag.size()) + tag;
    }
    usedLower.insert(candidate.toLower());
    return candidate;
}

} // namespace

QWidget *AiOfficeStudioWidget::buildPdfTab(QWidget *parent)
{
    const bool dark = (AiHostRegistry::host() && AiHostRegistry::host()->themeOverride() == 2) ||
                      ((!AiHostRegistry::host() || AiHostRegistry::host()->themeOverride() == 0) &&
                       palette().color(QPalette::Window).lightness() < 128);
    const QString mutedColor = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");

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
    mPdfRangeEdit->setMaximumWidth(150);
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

    auto *toolsRow = new QHBoxLayout();
    toolsRow->addWidget(new QLabel(tr("Масштаб DXF:"), page));
    mPdfDxfScaleEdit = new QLineEdit(QStringLiteral("1:100"), page);
    mPdfDxfScaleEdit->setMaximumWidth(82);
    mPdfDxfScaleEdit->setToolTip(tr("Масштаб чертежа при конвертации векторного PDF в DXF (например 1:100, 1:50 или 100)"));
    auto *dxfBtn = new QPushButton(tr("📐 Вектор PDF → DXF"), page);
    dxfBtn->setCursor(Qt::PointingHandCursor);
    connect(dxfBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onPdfConvertToDxfClicked);
    auto *xlsxBtn = new QPushButton(tr("📊 Таблицы PDF → XLSX"), page);
    xlsxBtn->setCursor(Qt::PointingHandCursor);
    connect(xlsxBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onPdfExportTablesClicked);
    mPdfToolsStatusLabel = new QLabel(tr("Откройте PDF для превью, распознавания штампа, 2D-таблиц, Redline-Diff и векторного DXF."), page);
    mPdfToolsStatusLabel->setStyleSheet(QStringLiteral("font-size: 8.5pt; color: %1;").arg(mutedColor));
    mPdfToolsStatusLabel->setWordWrap(true);

    toolsRow->addWidget(mPdfDxfScaleEdit);
    toolsRow->addWidget(dxfBtn);
    toolsRow->addWidget(xlsxBtn);
    toolsRow->addWidget(mPdfToolsStatusLabel, 1);
    lay->addLayout(toolsRow);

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

    mPdfDetailTabs = new QTabWidget(split);

    // Sub-tab 0: Visual Preview + Title Block Fields
    auto *previewTab = new QWidget(mPdfDetailTabs);
    auto *previewSplit = new QSplitter(Qt::Vertical, previewTab);
    auto *previewLay = new QVBoxLayout(previewTab);
    previewLay->setContentsMargins(4, 4, 4, 4);

    mPdfPreviewScroll = new QScrollArea(previewSplit);
    mPdfPreviewScroll->setWidgetResizable(true);
    mPdfPreviewScroll->setAlignment(Qt::AlignCenter);
    mPdfPreviewImageLabel = new QLabel(tr("Превью страницы PDF"), mPdfPreviewScroll);
    mPdfPreviewImageLabel->setAlignment(Qt::AlignCenter);
    mPdfPreviewImageLabel->setMinimumSize(180, 140);
    mPdfPreviewScroll->setWidget(mPdfPreviewImageLabel);

    auto *tbBox = new QWidget(previewSplit);
    auto *tbLay = new QVBoxLayout(tbBox);
    tbLay->setContentsMargins(0, 4, 0, 0);
    tbLay->setSpacing(3);
    auto *tbTitle = new QLabel(tr("🏷 Распознанный штамп (titleBlockFields):"), tbBox);
    tbTitle->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 8.5pt;"));
    mPdfTitleBlockTable = new QTableWidget(0, 2, tbBox);
    mPdfTitleBlockTable->setHorizontalHeaderLabels({tr("Поле штампа"), tr("Значение")});
    mPdfTitleBlockTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mPdfTitleBlockTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    mPdfTitleBlockTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    tbLay->addWidget(tbTitle);
    tbLay->addWidget(mPdfTitleBlockTable, 1);

    previewSplit->addWidget(mPdfPreviewScroll);
    previewSplit->addWidget(tbBox);
    previewSplit->setStretchFactor(0, 72);
    previewSplit->setStretchFactor(1, 28);
    previewLay->addWidget(previewSplit, 1);
    mPdfDetailTabs->addTab(previewTab, tr("🖼 Превью и штамп"));

    // Sub-tab 1: Raw Page Text
    mPdfPageTextView = new QPlainTextEdit(mPdfDetailTabs);
    mPdfPageTextView->setReadOnly(true);
    mPdfDetailTabs->addTab(mPdfPageTextView, tr("📝 Текст страницы"));

    // Sub-tab 2: Structured 2D Tables
    auto *tablesTab = new QWidget(mPdfDetailTabs);
    auto *tablesLay = new QVBoxLayout(tablesTab);
    tablesLay->setContentsMargins(4, 4, 4, 4);
    tablesLay->setSpacing(4);
    auto *tblHdrRow = new QHBoxLayout();
    tblHdrRow->addWidget(new QLabel(tr("Таблица на странице:"), tablesTab));
    mPdfTableSelector = new QComboBox(tablesTab);
    connect(mPdfTableSelector, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &AiOfficeStudioWidget::onPdfTableSelectionChanged);
    auto *tblExportBtn = new QPushButton(tr("📊 Экспорт таблиц → .xlsx"), tablesTab);
    tblExportBtn->setCursor(Qt::PointingHandCursor);
    connect(tblExportBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onPdfExportTablesClicked);
    tblHdrRow->addWidget(mPdfTableSelector, 1);
    tblHdrRow->addWidget(tblExportBtn);
    tablesLay->addLayout(tblHdrRow);

    mPdfTablesWidget = new QTableWidget(0, 0, tablesTab);
    mPdfTablesWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tablesLay->addWidget(mPdfTablesWidget, 1);
    mPdfDetailTabs->addTab(tablesTab, tr("📋 Таблицы (2D)"));

    // Sub-tab 3: Redline-Diff of PDF Revisions
    auto *diffTab = new QWidget(mPdfDetailTabs);
    auto *diffLay = new QVBoxLayout(diffTab);
    diffLay->setContentsMargins(4, 4, 4, 4);
    diffLay->setSpacing(4);

    auto makePdfPickRow = [&](const QString &lbl, QLineEdit *&edit, bool saveDlg) {
        auto *r = new QHBoxLayout();
        r->addWidget(new QLabel(lbl, diffTab));
        edit = new QLineEdit(diffTab);
        auto *b = new QPushButton(tr("…"), diffTab);
        b->setFixedWidth(26);
        connect(b, &QPushButton::clicked, this, [this, edit, saveDlg]() {
            const QString p = saveDlg
                ? QFileDialog::getSaveFileName(this, tr("Сохранить Redline PDF"), edit->text(), tr("PDF (*.pdf)"))
                : QFileDialog::getOpenFileName(this, tr("Выбрать PDF"), edit->text(), tr("PDF (*.pdf)"));
            if (!p.isEmpty()) edit->setText(p);
        });
        r->addWidget(edit, 1);
        r->addWidget(b);
        diffLay->addLayout(r);
    };
    makePdfPickRow(tr("Было (PDF рев. 1):"), mPdfDiffOldEdit, false);
    makePdfPickRow(tr("Стало (PDF рев. 2):"), mPdfDiffNewEdit, false);
    makePdfPickRow(tr("Redline PDF (опц.):"), mPdfDiffOutEdit, true);

    auto *diffBtnRow = new QHBoxLayout();
    auto *cmpBtn = new QPushButton(tr("⇄ Сравнить ревизии (Redline-Diff)"), diffTab);
    cmpBtn->setCursor(Qt::PointingHandCursor);
    connect(cmpBtn, &QPushButton::clicked, this, &AiOfficeStudioWidget::onPdfCompareRevisionsClicked);
    diffBtnRow->addWidget(cmpBtn);
    diffBtnRow->addStretch(1);
    diffLay->addLayout(diffBtnRow);

    auto *diffSplit = new QSplitter(Qt::Horizontal, diffTab);
    mPdfDiffList = new QListWidget(diffSplit);
    connect(mPdfDiffList, &QListWidget::currentRowChanged, this, &AiOfficeStudioWidget::onPdfDiffRowChanged);

    auto *diffRightSplit = new QSplitter(Qt::Vertical, diffSplit);
    auto *redlineScroll = new QScrollArea(diffRightSplit);
    redlineScroll->setWidgetResizable(true);
    redlineScroll->setAlignment(Qt::AlignCenter);
    mPdfRedlinePreviewLabel = new QLabel(tr("Красно-зелёный Redline-оверлей появится после сравнения ревизий PDF."), redlineScroll);
    mPdfRedlinePreviewLabel->setAlignment(Qt::AlignCenter);
    mPdfRedlinePreviewLabel->setMinimumSize(180, 140);
    redlineScroll->setWidget(mPdfRedlinePreviewLabel);

    mPdfDiffDetailsView = new QPlainTextEdit(diffRightSplit);
    mPdfDiffDetailsView->setReadOnly(true);
    diffRightSplit->addWidget(redlineScroll);
    diffRightSplit->addWidget(mPdfDiffDetailsView);
    diffRightSplit->setStretchFactor(0, 68);
    diffRightSplit->setStretchFactor(1, 32);

    diffSplit->addWidget(mPdfDiffList);
    diffSplit->addWidget(diffRightSplit);
    diffSplit->setStretchFactor(0, 32);
    diffSplit->setStretchFactor(1, 68);
    diffLay->addWidget(diffSplit, 1);

    mPdfDetailTabs->addTab(diffTab, tr("⇄ Redline-Diff PDF"));

    split->addWidget(mPdfPageList);
    split->addWidget(mPdfDetailTabs);
    split->setStretchFactor(0, 24);
    split->setStretchFactor(1, 76);
    lay->addWidget(split, 1);

    return page;
}

void AiOfficeStudioWidget::renderCurrentPdfPagePreview(int pageNumber1Based)
{
    mPdfCurrentPageImage = renderPdfPageImage(mPdfResult.filePath, pageNumber1Based - 1, 1000);
    if (!mPdfPreviewImageLabel) return;
    if (mPdfCurrentPageImage.isNull()) {
        mPdfPreviewImageLabel->setPixmap(QPixmap());
        mPdfPreviewImageLabel->setText(tr("Не удалось отрендерить превью страницы %1.").arg(pageNumber1Based));
        return;
    }
    const QSize box = mPdfPreviewScroll ? mPdfPreviewScroll->viewport()->size() : QSize(640, 480);
    const int targetW = qBound(240, box.width() - 16, 920);
    const int targetH = qBound(180, box.height() - 16, 920);
    mPdfPreviewImageLabel->setText(QString());
    mPdfPreviewImageLabel->setPixmap(
        QPixmap::fromImage(mPdfCurrentPageImage).scaled(targetW, targetH, Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

void AiOfficeStudioWidget::populatePdfTitleBlockAndTables(const AiPdfPageContent &pg)
{
    if (mPdfTitleBlockTable) {
        mPdfTitleBlockTable->clearContents();
        const QStringList keys = pg.titleBlockFields.keys();
        mPdfTitleBlockTable->setRowCount(keys.size());
        for (int r = 0; r < keys.size(); ++r) {
            const QString k = keys.at(r);
            const QString v = pg.titleBlockFields.value(k).toVariant().toString();
            mPdfTitleBlockTable->setItem(r, 0, new QTableWidgetItem(titleBlockFieldLabel(k)));
            mPdfTitleBlockTable->setItem(r, 1, new QTableWidgetItem(v));
        }
    }

    if (mPdfTableSelector) {
        mPdfTableSelector->blockSignals(true);
        mPdfTableSelector->clear();
        const int tblCount = pg.structuredTables.size();
        if (tblCount > 0) {
            for (int i = 0; i < tblCount; ++i) {
                const QJsonObject t = pg.structuredTables.at(i).toObject();
                mPdfTableSelector->addItem(
                    tr("Таблица #%1 (%2×%3)")
                        .arg(i + 1)
                        .arg(t.value(QStringLiteral("row_count")).toInt(t.value(QStringLiteral("rows")).toArray().size()))
                        .arg(t.value(QStringLiteral("column_count")).toInt(t.value(QStringLiteral("columns")).toArray().size())));
            }
        } else if (!pg.tableRows.isEmpty()) {
            mPdfTableSelector->addItem(tr("Таблица (строк: %1)").arg(pg.tableRows.size()));
        }
        mPdfTableSelector->blockSignals(false);
        onPdfTableSelectionChanged(mPdfTableSelector->count() > 0 ? 0 : -1);
    }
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
        if (mPdfToolsStatusLabel) mPdfToolsStatusLabel->setText(tr("Ошибка чтения PDF: %1").arg(out.error));
        return false;
    }

    mPdfResult = out;
    if (mPdfPathEdit) mPdfPathEdit->setText(pdfPath);
    if (mPdfDiffOldEdit && mPdfDiffOldEdit->text().trimmed().isEmpty()) {
        mPdfDiffOldEdit->setText(pdfPath);
    }
    int totalTables = 0;
    if (mPdfPageList) {
        mPdfPageList->clear();
        for (const AiPdfPageContent &pg : mPdfResult.pages) {
            const int pgTbls = pg.structuredTables.size();
            totalTables += pgTbls;
            QString itemLabel = tr("Стр. %1 (%2 · %3°)")
                                    .arg(pg.pageNumber)
                                    .arg(pg.contentKind)
                                    .arg(pg.rotationDegrees);
            if (pgTbls > 0) {
                itemLabel += tr(" · %1 табл.").arg(pgTbls);
            }
            if (!pg.titleBlockFields.isEmpty()) {
                const QString code = pg.titleBlockFields.value(QStringLiteral("code")).toString().trimmed();
                if (!code.isEmpty()) itemLabel += QStringLiteral(" · ") + code;
            }
            mPdfPageList->addItem(itemLabel);
        }
        if (!mPdfResult.pages.isEmpty()) {
            mPdfPageList->setCurrentRow(0);
            onPdfPageRowChanged(0);
        }
    }
    if (mPdfToolsStatusLabel) {
        mPdfToolsStatusLabel->setText(
            tr("Загружено стр.: %1 из %2 · распознано 2D-таблиц: %3")
                .arg(mPdfResult.pages.size())
                .arg(mPdfResult.totalPages)
                .arg(totalTables));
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

QJsonObject AiOfficeStudioWidget::currentPdfTitleBlockFields() const
{
    const int idx = currentPdfPageIndex();
    if (idx < 0 || idx >= mPdfResult.pages.size()) return {};
    return mPdfResult.pages.at(idx).titleBlockFields;
}

int AiOfficeStudioWidget::currentPdfStructuredTableCount() const
{
    const int idx = currentPdfPageIndex();
    if (idx < 0 || idx >= mPdfResult.pages.size()) return 0;
    return mPdfResult.pages.at(idx).structuredTables.size();
}

bool AiOfficeStudioWidget::exportPdfTablesToExcel(const QString &outXlsxPath, QString *errOut)
{
    const QString outPath = outXlsxPath.trimmed();
    if (outPath.isEmpty()) {
        const QString err = tr("Не указан путь выходного файла .xlsx.");
        if (errOut) *errOut = err;
        return false;
    }
    if (mPdfResult.pages.isEmpty()) {
        const QString err = tr("Сначала загрузите PDF-документ.");
        if (errOut) *errOut = err;
        return false;
    }

    QJsonArray sheetsSpec;
    QSet<QString> usedSheetNames;
    for (const AiPdfPageContent &pg : mPdfResult.pages) {
        const QString sheetTitleBase = pg.titleBlockFields.value(QStringLiteral("title")).toString().trimmed();
        if (!pg.structuredTables.isEmpty()) {
            for (int ti = 0; ti < pg.structuredTables.size(); ++ti) {
                const QJsonObject tbl = pg.structuredTables.at(ti).toObject();
                const QJsonArray rawRows = tbl.value(QStringLiteral("rows")).toArray();
                const QJsonArray cols = tbl.value(QStringLiteral("columns")).toArray();
                const int headerIdx = tbl.value(QStringLiteral("header_row_index")).toInt(-1);

                QJsonArray headers;
                for (const QJsonValue &cv : cols) {
                    if (cv.isObject()) {
                        headers.append(cv.toObject().value(QStringLiteral("header")).toString());
                    } else {
                        headers.append(cv.toString());
                    }
                }
                int dataStart = 0;
                if (headers.isEmpty() && !rawRows.isEmpty()) {
                    const QJsonArray firstRow = rawRows.at(0).toArray();
                    for (const QJsonValue &cell : firstRow) headers.append(cell.toString());
                    dataStart = 1;
                }

                QJsonArray dataRows;
                for (int ri = dataStart; ri < rawRows.size(); ++ri) {
                    if (ri == headerIdx) continue;
                    dataRows.append(rawRows.at(ri).toArray());
                }
                if (headers.isEmpty() && dataRows.isEmpty()) continue;

                QJsonObject sh;
                sh.insert(QStringLiteral("name"),
                          sanitizeExcelSheetName(QStringLiteral("Стр%1_Т%2").arg(pg.pageNumber).arg(ti + 1), usedSheetNames));
                sh.insert(QStringLiteral("title"),
                          sheetTitleBase.isEmpty()
                              ? tr("Страница %1 — Таблица %2").arg(pg.pageNumber).arg(ti + 1)
                              : QStringLiteral("%1 (стр. %2, табл. %3)").arg(sheetTitleBase).arg(pg.pageNumber).arg(ti + 1));
                sh.insert(QStringLiteral("headers"), headers);
                sh.insert(QStringLiteral("rows"), dataRows);
                sheetsSpec.append(sh);
            }
        } else if (!pg.tableRows.isEmpty()) {
            QJsonArray headers;
            QJsonArray dataRows;
            for (int ri = 0; ri < pg.tableRows.size(); ++ri) {
                const QJsonArray row = pg.tableRows.at(ri).toArray();
                if (ri == 0) headers = row;
                else dataRows.append(row);
            }
            if (!headers.isEmpty() || !dataRows.isEmpty()) {
                QJsonObject sh;
                sh.insert(QStringLiteral("name"),
                          sanitizeExcelSheetName(QStringLiteral("Стр%1").arg(pg.pageNumber), usedSheetNames));
                sh.insert(QStringLiteral("title"), tr("Страница %1 — Таблица").arg(pg.pageNumber));
                sh.insert(QStringLiteral("headers"), headers);
                sh.insert(QStringLiteral("rows"), dataRows);
                sheetsSpec.append(sh);
            }
        }
    }

    if (sheetsSpec.isEmpty()) {
        const QString err = tr("В загруженном PDF не найдено структурированных таблиц для экспорта в Excel.");
        if (errOut) *errOut = err;
        if (mPdfToolsStatusLabel) mPdfToolsStatusLabel->setText(err);
        return false;
    }

    const QJsonObject res = AiExcelProEngine::buildExcelPro(QJsonObject{
        {QStringLiteral("output_path"), outPath},
        {QStringLiteral("sheets"), sheetsSpec}
    });
    if (!res.value(QStringLiteral("ok")).toBool()) {
        const QString err = res.value(QStringLiteral("error")).toString(tr("Не удалось создать .xlsx"));
        if (errOut) *errOut = err;
        if (mPdfToolsStatusLabel) mPdfToolsStatusLabel->setText(tr("Ошибка экспорта XLSX: %1").arg(err));
        return false;
    }
    const QString writtenPath = res.value(QStringLiteral("result")).toObject().value(QStringLiteral("output_path")).toString(outPath);
    if (mPdfToolsStatusLabel) {
        mPdfToolsStatusLabel->setText(
            tr("✓ Экспортировано таблиц (%1 лист.) → %2").arg(sheetsSpec.size()).arg(QFileInfo(writtenPath).fileName()));
    }
    return QFileInfo::exists(writtenPath);
}

bool AiOfficeStudioWidget::comparePdfRevisions(const QString &oldPdf,
                                               const QString &newPdf,
                                               const QString &outDiffPdf,
                                               AiPdfDiffResult *resOut,
                                               QString *errOut)
{
    AiPdfDiffRequest req;
    req.oldPdfPath = oldPdf.trimmed();
    req.newPdfPath = newPdf.trimmed();
    req.outputDiffPdf = outDiffPdf.trimmed();
    req.includeImages = true;
    req.maxImages = 12;
    req.overwriteOutput = true;

    AiPdfDiffResult res;
    const bool ok = AiPdfVisualDiffEngine::comparePdf(req, res) && res.ok;
    if (resOut) *resOut = res;
    if (!ok) {
        const QString err = res.error.isEmpty() ? tr("Не удалось сравнить ревизии PDF.") : res.error;
        if (errOut) *errOut = err;
        if (mPdfDiffDetailsView) mPdfDiffDetailsView->setPlainText(tr("Ошибка Redline-Diff: %1").arg(err));
        if (mPdfToolsStatusLabel) mPdfToolsStatusLabel->setText(tr("Ошибка Redline-Diff: %1").arg(err));
        return false;
    }

    mPdfDiffResult = res;
    mPdfDiffPageIndices.clear();
    mPdfDiffImages.clear();
    mPdfCurrentRedlineImage = QImage();

    if (mPdfDiffOldEdit) mPdfDiffOldEdit->setText(req.oldPdfPath);
    if (mPdfDiffNewEdit) mPdfDiffNewEdit->setText(req.newPdfPath);
    if (mPdfDiffOutEdit && !req.outputDiffPdf.isEmpty()) mPdfDiffOutEdit->setText(req.outputDiffPdf);

    // Pair changed pages with Redline images (prefer outputDiffPdf 1-to-1 pages; else rank-matched visionImages)
    QList<int> changedIndices;
    for (int i = 0; i < res.pages.size(); ++i) {
        if (res.pages.at(i).status != QLatin1String("unchanged")) {
            changedIndices.append(i);
        }
    }

    QHash<int, QImage> imageByPageIdx;
    if (!res.outputDiffPdf.isEmpty() && QFileInfo::exists(res.outputDiffPdf)) {
        for (int k = 0; k < changedIndices.size(); ++k) {
            const QImage rendered = renderPdfPageImage(res.outputDiffPdf, k, 1100);
            if (!rendered.isNull()) {
                imageByPageIdx.insert(changedIndices.at(k), rendered);
            }
        }
    }
    if (imageByPageIdx.isEmpty() && !res.visionImages.isEmpty()) {
        // Reproduce AiPdfVisualDiffEngine ranking order to map visionImages back to changed pages
        QList<int> rankedOrder = changedIndices;
        std::stable_sort(rankedOrder.begin(), rankedOrder.end(), [&](int ia, int ib) {
            const auto &a = res.pages.at(ia);
            const auto &b = res.pages.at(ib);
            const double wa = (a.status == QLatin1String("changed")) ? (1.0 + a.changedPixelRatio) : 0.5;
            const double wb = (b.status == QLatin1String("changed")) ? (1.0 + b.changedPixelRatio) : 0.5;
            return wa > wb;
        });
        for (int k = 0; k < res.visionImages.size() && k < rankedOrder.size(); ++k) {
            const QImage decoded = decodePngDataUrl(res.visionImages.at(k).toString());
            if (!decoded.isNull()) {
                imageByPageIdx.insert(rankedOrder.at(k), decoded);
            }
        }
    }

    if (mPdfDiffList) {
        mPdfDiffList->blockSignals(true);
        mPdfDiffList->clear();
        for (int idx : changedIndices) {
            const AiPdfPageDiff &pd = res.pages.at(idx);
            mPdfDiffPageIndices.append(idx);
            mPdfDiffImages.append(imageByPageIdx.value(idx));
            const QString pairLabel = QStringLiteral("%1 → %2")
                                          .arg(pd.oldPage > 0 ? QString::number(pd.oldPage) : QStringLiteral("—"),
                                               pd.newPage > 0 ? QString::number(pd.newPage) : QStringLiteral("—"));
            QString itemText = tr("Лист %1 [%2] · обл.: %3 · Δ %4%")
                                   .arg(pairLabel, pd.status)
                                   .arg(pd.regions.size())
                                   .arg(QString::number(pd.changedPixelRatio * 100.0, 'f', 2));
            if (!pd.sheetCode.isEmpty()) {
                itemText += QStringLiteral(" · ") + pd.sheetCode;
            }
            mPdfDiffList->addItem(itemText);
        }
        mPdfDiffList->blockSignals(false);
    }

    if (!mPdfDiffPageIndices.isEmpty()) {
        if (mPdfDiffList) mPdfDiffList->setCurrentRow(0);
        onPdfDiffRowChanged(0);
    } else {
        if (mPdfRedlinePreviewLabel) {
            mPdfRedlinePreviewLabel->setPixmap(QPixmap());
            mPdfRedlinePreviewLabel->setText(tr("✓ Ревизии PDF идентичны — визуальных отличий не обнаружено."));
        }
        if (mPdfDiffDetailsView) {
            mPdfDiffDetailsView->setPlainText(
                tr("Сравнение ревизий PDF завершено: листов %1 → %2, изменений не обнаружено (identical=true).")
                    .arg(res.oldPageCount)
                    .arg(res.newPageCount));
        }
    }

    if (mPdfDetailTabs) {
        mPdfDetailTabs->setCurrentIndex(3);
    }
    if (mPdfToolsStatusLabel) {
        mPdfToolsStatusLabel->setText(
            res.identical
                ? tr("✓ Redline-Diff: ревизии PDF идентичны (%1 стр.).").arg(res.newPageCount)
                : tr("⇄ Redline-Diff: изменено листов — %1 из %2%3")
                      .arg(changedIndices.size())
                      .arg(qMax(res.oldPageCount, res.newPageCount))
                      .arg(res.outputDiffPdf.isEmpty() ? QString() : QStringLiteral(" · ") + QFileInfo(res.outputDiffPdf).fileName()));
    }
    return true;
}

bool AiOfficeStudioWidget::convertPdfPageToDxf(const QString &pdfPath,
                                               int pageNum,
                                               double scaleDenom,
                                               const QString &outDxfPath,
                                               AiPdfVectorPage *pageOut,
                                               QString *errOut)
{
    const QString src = pdfPath.trimmed();
    const QString dst = outDxfPath.trimmed();
    if (src.isEmpty() || dst.isEmpty() || pageNum < 1 || scaleDenom <= 0.0) {
        const QString err = tr("Некорректные параметры конвертации PDF → DXF (путь, номер страницы >= 1 и масштаб > 0).");
        if (errOut) *errOut = err;
        if (mPdfToolsStatusLabel) mPdfToolsStatusLabel->setText(err);
        return false;
    }

    AiPdfVectorRequest req;
    req.pdfPath = src;
    req.pageNumber = pageNum;
    req.drawingScale = scaleDenom;
    req.includeText = true;

    AiPdfVectorPage vecPage;
    if (!AiPdfVectorExtractor::extractPage(req, vecPage) || !vecPage.ok) {
        const QString err = vecPage.error.isEmpty() ? tr("Не удалось извлечь векторную геометрию из PDF.") : vecPage.error;
        if (pageOut) *pageOut = vecPage;
        if (errOut) *errOut = err;
        if (mPdfToolsStatusLabel) mPdfToolsStatusLabel->setText(tr("Ошибка PDF → DXF: %1").arg(err));
        return false;
    }

    QString writeErr;
    if (!AiPdfVectorExtractor::writeDxf(vecPage, dst, /*allowOverwrite=*/true, &writeErr)) {
        if (pageOut) *pageOut = vecPage;
        if (errOut) *errOut = writeErr;
        if (mPdfToolsStatusLabel) mPdfToolsStatusLabel->setText(tr("Ошибка записи DXF: %1").arg(writeErr));
        return false;
    }

    if (pageOut) *pageOut = vecPage;
    if (mPdfToolsStatusLabel) {
        mPdfToolsStatusLabel->setText(
            tr("✓ Стр. %1 → %2 (примитивов: %3, масштаб 1:%4)")
                .arg(pageNum)
                .arg(QFileInfo(dst).fileName())
                .arg(vecPage.entities.size())
                .arg(QString::number(scaleDenom, 'g', 6)));
    }
    return QFileInfo::exists(dst);
}

int AiOfficeStudioWidget::pdfDiffChangedSheetCount() const
{
    return mPdfDiffPageIndices.size();
}

QString AiOfficeStudioWidget::pdfDiffSummaryText() const
{
    return mPdfDiffDetailsView ? mPdfDiffDetailsView->toPlainText() : QString();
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
        if (mPdfPreviewImageLabel) mPdfPreviewImageLabel->setPixmap(QPixmap());
        if (mPdfTitleBlockTable) mPdfTitleBlockTable->setRowCount(0);
        if (mPdfTableSelector) mPdfTableSelector->clear();
        if (mPdfTablesWidget) {
            mPdfTablesWidget->setRowCount(0);
            mPdfTablesWidget->setColumnCount(0);
        }
        mPdfCurrentPageImage = QImage();
        return;
    }
    const AiPdfPageContent &pg = mPdfResult.pages.at(row);
    if (mPdfPageLabel) {
        mPdfPageLabel->setText(
            tr("Страница %1 из %2 (поворот: %3°, тип: %4, фрагментов: %5, таблиц: %6)")
                .arg(pg.pageNumber)
                .arg(mPdfResult.totalPages)
                .arg(pg.rotationDegrees)
                .arg(pg.contentKind)
                .arg(pg.fragments.size())
                .arg(pg.structuredTables.size()));
    }
    if (mPdfPrevBtn) mPdfPrevBtn->setEnabled(row > 0);
    if (mPdfNextBtn) mPdfNextBtn->setEnabled(row + 1 < mPdfResult.pages.size());
    if (mPdfPageTextView) {
        mPdfPageTextView->setPlainText(pg.combinedText);
    }
    renderCurrentPdfPagePreview(pg.pageNumber);
    populatePdfTitleBlockAndTables(pg);
}

void AiOfficeStudioWidget::onPdfTableSelectionChanged(int index)
{
    if (!mPdfTablesWidget) return;
    mPdfTablesWidget->clear();
    const int pageIdx = currentPdfPageIndex();
    if (pageIdx < 0 || pageIdx >= mPdfResult.pages.size() || index < 0) {
        mPdfTablesWidget->setRowCount(0);
        mPdfTablesWidget->setColumnCount(0);
        return;
    }
    const AiPdfPageContent &pg = mPdfResult.pages.at(pageIdx);
    QStringList headers;
    QList<QStringList> rows;

    if (index < pg.structuredTables.size()) {
        const QJsonObject tbl = pg.structuredTables.at(index).toObject();
        const int headerIdx = tbl.value(QStringLiteral("header_row_index")).toInt(-1);
        for (const QJsonValue &cv : tbl.value(QStringLiteral("columns")).toArray()) {
            headers << (cv.isObject() ? cv.toObject().value(QStringLiteral("header")).toString() : cv.toString());
        }
        const QJsonArray rawRows = tbl.value(QStringLiteral("rows")).toArray();
        for (int ri = 0; ri < rawRows.size(); ++ri) {
            if (ri == headerIdx) continue;
            QStringList rList;
            for (const QJsonValue &cell : rawRows.at(ri).toArray()) rList << cell.toString();
            rows.append(rList);
        }
    } else if (index == 0 && !pg.tableRows.isEmpty()) {
        for (int ri = 0; ri < pg.tableRows.size(); ++ri) {
            QStringList rList;
            for (const QJsonValue &cell : pg.tableRows.at(ri).toArray()) rList << cell.toString();
            if (ri == 0) headers = rList;
            else rows.append(rList);
        }
    }

    int colCount = headers.size();
    for (const QStringList &r : rows) colCount = qMax(colCount, r.size());
    if (colCount == 0) {
        mPdfTablesWidget->setRowCount(0);
        mPdfTablesWidget->setColumnCount(0);
        return;
    }
    while (headers.size() < colCount) {
        headers << tr("Кол. %1").arg(headers.size() + 1);
    }

    mPdfTablesWidget->setColumnCount(colCount);
    mPdfTablesWidget->setHorizontalHeaderLabels(headers);
    mPdfTablesWidget->setRowCount(rows.size());
    for (int r = 0; r < rows.size(); ++r) {
        const QStringList &vals = rows.at(r);
        for (int c = 0; c < vals.size(); ++c) {
            mPdfTablesWidget->setItem(r, c, new QTableWidgetItem(vals.at(c)));
        }
    }
    mPdfTablesWidget->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    mPdfTablesWidget->resizeColumnsToContents();
}

void AiOfficeStudioWidget::onPdfExportTablesClicked()
{
    const QString suggested = mPdfResult.filePath.isEmpty()
        ? QStringLiteral("pdf_tables.xlsx")
        : QFileInfo(mPdfResult.filePath).completeBaseName() + QStringLiteral("_tables.xlsx");
    const QString outPath = QFileDialog::getSaveFileName(this, tr("Экспорт таблиц PDF в Excel"), suggested, tr("Excel (*.xlsx)"));
    if (outPath.isEmpty()) return;
    QString err;
    if (!exportPdfTablesToExcel(outPath, &err)) {
        QMessageBox::warning(this, tr("Экспорт таблиц PDF"), err);
    }
}

void AiOfficeStudioWidget::onPdfConvertToDxfClicked()
{
    const QString pdfPath = mPdfPathEdit ? mPdfPathEdit->text().trimmed() : mPdfResult.filePath;
    if (pdfPath.isEmpty()) {
        QMessageBox::warning(this, tr("Вектор PDF → DXF"), tr("Сначала выберите файл PDF."));
        return;
    }
    const int idx = currentPdfPageIndex();
    const int pageNum = (idx >= 0 && idx < mPdfResult.pages.size()) ? mPdfResult.pages.at(idx).pageNumber : 1;
    double scale = 100.0;
    const QString scaleText = mPdfDxfScaleEdit ? mPdfDxfScaleEdit->text().trimmed() : QStringLiteral("1:100");
    if (!AiPdfVectorExtractor::parseDrawingScale(scaleText, scale) || scale <= 0.0) {
        QMessageBox::warning(this, tr("Вектор PDF → DXF"), tr("Некорректный масштаб: «%1» (укажите, например, 1:100).").arg(scaleText));
        return;
    }
    const QString suggested = QFileInfo(pdfPath).completeBaseName() + QStringLiteral("_p%1.dxf").arg(pageNum);
    const QString outDxf = QFileDialog::getSaveFileName(this, tr("Сохранить DXF"), suggested, tr("AutoCAD DXF (*.dxf)"));
    if (outDxf.isEmpty()) return;
    QString err;
    if (!convertPdfPageToDxf(pdfPath, pageNum, scale, outDxf, nullptr, &err)) {
        QMessageBox::warning(this, tr("Вектор PDF → DXF"), err);
    }
}

void AiOfficeStudioWidget::onPdfCompareRevisionsClicked()
{
    const QString oldP = mPdfDiffOldEdit ? mPdfDiffOldEdit->text().trimmed() : QString();
    const QString newP = mPdfDiffNewEdit ? mPdfDiffNewEdit->text().trimmed() : QString();
    const QString outP = mPdfDiffOutEdit ? mPdfDiffOutEdit->text().trimmed() : QString();
    QString err;
    if (!comparePdfRevisions(oldP, newP, outP, nullptr, &err)) {
        QMessageBox::warning(this, tr("Redline-Diff PDF"), err);
    }
}

void AiOfficeStudioWidget::onPdfDiffRowChanged(int row)
{
    if (row < 0 || row >= mPdfDiffPageIndices.size()) {
        mPdfCurrentRedlineImage = QImage();
        if (mPdfRedlinePreviewLabel) mPdfRedlinePreviewLabel->setPixmap(QPixmap());
        if (mPdfDiffDetailsView) mPdfDiffDetailsView->clear();
        return;
    }
    const int pageIdx = mPdfDiffPageIndices.at(row);
    const AiPdfPageDiff &pd = mPdfDiffResult.pages.at(pageIdx);
    mPdfCurrentRedlineImage = (row < mPdfDiffImages.size()) ? mPdfDiffImages.at(row) : QImage();

    if (mPdfRedlinePreviewLabel) {
        if (!mPdfCurrentRedlineImage.isNull()) {
            mPdfRedlinePreviewLabel->setText(QString());
            mPdfRedlinePreviewLabel->setPixmap(
                QPixmap::fromImage(mPdfCurrentRedlineImage).scaled(680, 420, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        } else {
            mPdfRedlinePreviewLabel->setPixmap(QPixmap());
            mPdfRedlinePreviewLabel->setText(tr("Redline-изображение недоступно для данного листа."));
        }
    }

    if (mPdfDiffDetailsView) {
        QStringList lines;
        lines << tr("Лист: %1 → %2 | Статус: %3 | Шифр: %4 | Сопоставление: %5")
                     .arg(pd.oldPage > 0 ? QString::number(pd.oldPage) : QStringLiteral("—"),
                          pd.newPage > 0 ? QString::number(pd.newPage) : QStringLiteral("—"),
                          pd.status,
                          pd.sheetCode.isEmpty() ? QStringLiteral("—") : pd.sheetCode,
                          pd.matchedBy.isEmpty() ? QStringLiteral("—") : pd.matchedBy);
        lines << tr("Сходство: %1% | Изменённых пикселей: %2% | Областей: %3 (всего %4)")
                     .arg(QString::number(pd.similarity * 100.0, 'f', 2),
                          QString::number(pd.changedPixelRatio * 100.0, 'f', 2))
                     .arg(pd.regions.size())
                     .arg(pd.regionsTotal);
        if (!pd.regions.isEmpty()) {
            lines << QString();
            lines << tr("--- Изменённые области (Redline #N) ---");
            for (const AiPdfDiffRegion &r : pd.regions) {
                lines << tr("  #%1 [%2] x=%3 мм, y=%4 мм, %5×%6 мм (Δ %7%)")
                             .arg(r.number)
                             .arg(r.kind)
                             .arg(QString::number(r.rectMm.x(), 'f', 1),
                                  QString::number(r.rectMm.y(), 'f', 1),
                                  QString::number(r.rectMm.width(), 'f', 1),
                                  QString::number(r.rectMm.height(), 'f', 1),
                                  QString::number(r.changedPixelRatio * 100.0, 'f', 2));
            }
        }
        if (!pd.removedText.isEmpty() || !pd.addedText.isEmpty()) {
            lines << QString();
            lines << tr("--- Текстовые изменения ---");
            for (const QString &t : pd.removedText) lines << QStringLiteral("  − ") + t;
            for (const QString &t : pd.addedText) lines << QStringLiteral("  + ") + t;
        }
        if (!pd.tableChanges.isEmpty()) {
            lines << QString();
            lines << tr("--- Изменения в таблицах (%1) ---").arg(pd.tableChanges.size());
            for (const QJsonValue &tv : pd.tableChanges) {
                const QJsonObject o = tv.toObject();
                lines << QStringLiteral("  • [%1 / %2]: «%3» → «%4»")
                             .arg(o.value(QStringLiteral("row_key")).toString(),
                                  o.value(QStringLiteral("column")).toString(),
                                  o.value(QStringLiteral("old")).toString(),
                                  o.value(QStringLiteral("new")).toString());
            }
        }
        mPdfDiffDetailsView->setPlainText(lines.join(QLatin1Char('\n')));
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
