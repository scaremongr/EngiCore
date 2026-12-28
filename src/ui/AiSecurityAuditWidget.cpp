#include "AiSecurityAuditWidget.h"
#include "AiDialogTheme.h"
#include "AiHostBridge.h"
#include "AiMarkdownViewer.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

AiSecurityAuditWidget::AiSecurityAuditWidget(QWidget *parent)
    : QWidget(parent)
{
    buildUi();
    refreshNow();
}

void AiSecurityAuditWidget::buildUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // 1. Top KPI strip
    const bool dark = AiDialogTheme::isDark(this);
    auto *kpiFrame = new QFrame(this);
    kpiFrame->setProperty("aiRole", QStringLiteral("card"));
    auto *kpiLayout = new QHBoxLayout(kpiFrame);
    kpiLayout->setContentsMargins(12, 8, 12, 8);
    kpiLayout->setSpacing(14);

    mProfileBadge = new QLabel(kpiFrame);
    mProfileBadge->setStyleSheet(QStringLiteral("font-weight: 600;"));
    mTotalsLabel = new QLabel(kpiFrame);
    mDlpLabel = new QLabel(kpiFrame);
    mChainBadge = new QLabel(kpiFrame);
    mChainBadge->setStyleSheet(QStringLiteral("font-weight: 600;"));

    kpiLayout->addWidget(mProfileBadge);
    kpiLayout->addWidget(mTotalsLabel, 1);
    kpiLayout->addWidget(mDlpLabel);
    kpiLayout->addWidget(mChainBadge);
    root->addWidget(kpiFrame);

    // 2. Filter & report options row
    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(8);

    mChannelCombo = new QComboBox(this);
    mChannelCombo->addItem(tr("Все каналы"), QString());
    mChannelCombo->addItem(tr("Чат ИИ"), QStringLiteral("chat"));
    mChannelCombo->addItem(tr("Веб-поиск"), QStringLiteral("web_search"));
    mChannelCombo->addItem(tr("Чтение веб-страницы"), QStringLiteral("web_fetch"));
    mChannelCombo->addItem(tr("MCP-мост"), QStringLiteral("mcp_bridge"));
    mChannelCombo->addItem(tr("Перехват ссылок"), QStringLiteral("link_guard"));
    mChannelCombo->addItem(tr("Запросы LLM"), QStringLiteral("llm"));

    mOutcomeCombo = new QComboBox(this);
    mOutcomeCombo->addItem(tr("Все исходы"), QString());
    mOutcomeCombo->addItem(tr("Разрешено"), QStringLiteral("allowed"));
    mOutcomeCombo->addItem(tr("Заблокировано"), QStringLiteral("blocked"));
    mOutcomeCombo->addItem(tr("Контролируемый выпуск"), QStringLiteral("released"));
    mOutcomeCombo->addItem(tr("Отозвано"), QStringLiteral("revoked"));

    mSearchEdit = new QLineEdit(this);
    mSearchEdit->setClearButtonEnabled(true);
    mSearchEdit->setMinimumWidth(160);
    mSearchEdit->setPlaceholderText(tr("Поиск: провайдер, токен, исходное значение, файл, причина…"));

    mIncludeMasksCheck = new QCheckBox(tr("Показывать расшифровку масок (исходное → токен)"), this);
    mIncludeMasksCheck->setChecked(true);
    mIncludeMasksCheck->setToolTip(
        tr("Для локального просмотра ИБ-админом и пользователем включено по умолчанию. "
           "Снимите флажок перед отправкой отчёта наружу, чтобы исключить открытые значения."));

    mIncludePreviewsCheck = new QCheckBox(tr("Обезличенное превью"), this);
    mIncludePreviewsCheck->setChecked(true);

    filterRow->addWidget(new QLabel(tr("Канал:"), this));
    filterRow->addWidget(mChannelCombo);
    filterRow->addWidget(new QLabel(tr("Исход:"), this));
    filterRow->addWidget(mOutcomeCombo);
    filterRow->addWidget(mSearchEdit, 1);
    root->addLayout(filterRow);

    auto *optsRow = new QHBoxLayout();
    optsRow->setSpacing(12);
    optsRow->addWidget(mIncludeMasksCheck);
    optsRow->addWidget(mIncludePreviewsCheck);
    optsRow->addStretch(1);
    root->addLayout(optsRow);

    // 3. Actions bar
    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(8);

    auto *refreshBtn = new QPushButton(tr("Обновить"), this);
    refreshBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Refresh, dark, false, 13));
    auto *verifyBtn = new QPushButton(tr("Проверить SHA-256 цепочку"), this);
    verifyBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Shield, dark, false, 13));
    auto *saveMdBtn = new QPushButton(tr("Отчёт (.md)…"), this);
    saveMdBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::FileText, dark, false, 13));
    auto *exportSiemBtn = new QPushButton(tr("Экспорт SIEM…"), this);
    exportSiemBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Download, dark, false, 13));
    auto *openDirBtn = new QPushButton(tr("Папка логов"), this);
    openDirBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Folder, dark, false, 13));

    btnRow->addWidget(refreshBtn);
    btnRow->addWidget(verifyBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(saveMdBtn);
    btnRow->addWidget(exportSiemBtn);
    btnRow->addWidget(openDirBtn);
    root->addLayout(btnRow);

    // 4. Main split view: left events table, right rendered Markdown report
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    mEventsTable = new QTableWidget(0, 7, splitter);
    mEventsTable->setHorizontalHeaderLabels({
        tr("Время"),
        tr("Канал"),
        tr("Провайдер"),
        tr("Итог"),
        tr("DLP"),
        tr("Объём"),
        tr("Основание")
    });
    AiDialogTheme::styleDataTable(mEventsTable);
    mEventsTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mEventsTable->horizontalHeader()->setMinimumSectionSize(34);
    mEventsTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
    mEventsTable->setColumnWidth(0, 70);
    mEventsTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    mEventsTable->setColumnWidth(1, 56);
    mEventsTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    mEventsTable->setColumnWidth(2, 86);
    mEventsTable->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Fixed);
    mEventsTable->setColumnWidth(3, 62);
    mEventsTable->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Fixed);
    mEventsTable->setColumnWidth(4, 38);
    mEventsTable->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Fixed);
    mEventsTable->setColumnWidth(5, 58);
    mEventsTable->horizontalHeader()->setSectionResizeMode(6, QHeaderView::Stretch);

    mMarkdownViewer = new AiMarkdownViewerWidget(splitter);
    mMarkdownViewer->setEditable(false);
    mMarkdownViewer->setTocVisible(false);
    mMarkdownViewer->setViewMode(AiMarkdownViewerWidget::ViewMode::Preview);
    mMarkdownViewer->setHeaderInfo(
        tr("Отчёт аудита ИБ (Markdown)"),
        tr("Детальная расшифровка масок DLP, обезличенные пакеты и блокировки"));

    splitter->addWidget(mEventsTable);
    splitter->addWidget(mMarkdownViewer);
    mEventsTable->setMinimumWidth(458);
    mMarkdownViewer->setMinimumWidth(485);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({475, 525});
    root->addWidget(splitter, 1);

    connect(refreshBtn, &QPushButton::clicked, this, &AiSecurityAuditWidget::refreshNow);
    connect(verifyBtn, &QPushButton::clicked, this, &AiSecurityAuditWidget::onVerifyIntegrityClicked);
    connect(saveMdBtn, &QPushButton::clicked, this, &AiSecurityAuditWidget::onSaveMarkdownClicked);
    connect(exportSiemBtn, &QPushButton::clicked, this, &AiSecurityAuditWidget::onExportSiemClicked);
    connect(openDirBtn, &QPushButton::clicked, this, &AiSecurityAuditWidget::onOpenFolderClicked);

    auto *searchDebounce = new QTimer(this);
    searchDebounce->setSingleShot(true);
    searchDebounce->setInterval(200);
    connect(searchDebounce, &QTimer::timeout, this, &AiSecurityAuditWidget::refreshNow);

    connect(mChannelCombo, &QComboBox::currentIndexChanged, this, &AiSecurityAuditWidget::refreshNow);
    connect(mOutcomeCombo, &QComboBox::currentIndexChanged, this, &AiSecurityAuditWidget::refreshNow);
    connect(mSearchEdit, &QLineEdit::textChanged, this, [searchDebounce]() { searchDebounce->start(); });
    connect(mIncludeMasksCheck, &QCheckBox::toggled, this, &AiSecurityAuditWidget::refreshNow);
    connect(mIncludePreviewsCheck, &QCheckBox::toggled, this, &AiSecurityAuditWidget::refreshNow);
}

void AiSecurityAuditWidget::setIncludeMaskDecryption(bool include)
{
    if (mIncludeMasksCheck) {
        mIncludeMasksCheck->setChecked(include);
    }
}

bool AiSecurityAuditWidget::includeMaskDecryption() const
{
    return mIncludeMasksCheck ? mIncludeMasksCheck->isChecked() : true;
}

void AiSecurityAuditWidget::setIncludeOutboundPreviews(bool include)
{
    if (mIncludePreviewsCheck) {
        mIncludePreviewsCheck->setChecked(include);
    }
}

bool AiSecurityAuditWidget::includeOutboundPreviews() const
{
    return mIncludePreviewsCheck ? mIncludePreviewsCheck->isChecked() : true;
}

int AiSecurityAuditWidget::eventRowCount() const
{
    return mEventsTable ? mEventsTable->rowCount() : 0;
}

QString AiSecurityAuditWidget::currentMarkdownReport() const
{
    return mLastMarkdownReport;
}

AiSecurityAuditFilter AiSecurityAuditWidget::currentFilter() const
{
    AiSecurityAuditFilter f;
    if (mChannelCombo) {
        f.channel = mChannelCombo->currentData().toString();
    }
    if (mOutcomeCombo) {
        f.outcome = mOutcomeCombo->currentData().toString();
    }
    if (mSearchEdit) {
        f.searchText = mSearchEdit->text().trimmed();
    }
    return f;
}

void AiSecurityAuditWidget::refreshNow()
{
    AiSecurityAuditReportOptions opts;
    opts.filter = currentFilter();
    opts.includeMaskDecryptionTable = includeMaskDecryption();
    opts.includeOutboundPreviews = includeOutboundPreviews();
    opts.maxDetailedEvents = 100;

    const QList<AiSecurityAuditEvent> events = AiSecurityAuditCenter::instance().loadEvents(opts.filter);
    const AiSecurityAuditSummary summary = AiSecurityAuditCenter::instance().computeSummary(opts.filter);
    mLastMarkdownReport = AiSecurityAuditCenter::instance().generateMarkdownReport(events, summary, opts);

    updateKpiLabels(summary);
    populateTable(events);
    if (mMarkdownViewer) {
        mMarkdownViewer->setMarkdown(mLastMarkdownReport, true);
    }
}

void AiSecurityAuditWidget::updateKpiLabels(const AiSecurityAuditSummary &summary)
{
    const bool localPilot = AiPrivacyShield::isLocalPilotProfile();
    if (mProfileBadge) {
        mProfileBadge->setText(localPilot
            ? tr("🔒 Режим: Локальный пилот")
            : tr("🛡️ Режим: Стандартный (с DLP/шлюзом)"));
    }
    if (mTotalsLabel) {
        mTotalsLabel->setText(tr("Событий: %1 (разрешено: %2 · заблокировано: %3)")
                                  .arg(summary.totalEvents)
                                  .arg(summary.allowedCount)
                                  .arg(summary.blockedCount));
    }
    if (mDlpLabel) {
        mDlpLabel->setText(tr("DLP масок: %1 (уник.: %2) · Vision скрыто: %3")
                               .arg(summary.totalMaskedOccurrences)
                               .arg(summary.totalUniqueTokens)
                               .arg(summary.totalImagesStripped));
    }
    if (mChainBadge) {
        if (summary.chainIntegrity.valid) {
            mChainBadge->setText(tr("✅ SHA-256: %1 зап.").arg(summary.chainIntegrity.verifiedRecordCount));
            mChainBadge->setStyleSheet(QStringLiteral("font-weight: 600; color: %1;").arg(AiDialogTheme::palette(AiDialogTheme::isDark(this)).success.name()));
        } else {
            mChainBadge->setText(tr("⚠️ SHA-256: НАРУШЕНИЕ"));
            mChainBadge->setStyleSheet(QStringLiteral("font-weight: 600; color: %1;").arg(AiDialogTheme::palette(AiDialogTheme::isDark(this)).danger.name()));
        }
    }
}

void AiSecurityAuditWidget::populateTable(const QList<AiSecurityAuditEvent> &events)
{
    if (!mEventsTable) {
        return;
    }
    mEventsTable->setUpdatesEnabled(false);
    constexpr int kMaxTableRows = 500;
    const int rowsToShow = qMin(events.size(), kMaxTableRows);
    mEventsTable->setRowCount(rowsToShow);
    int row = 0;
    for (int i = events.size() - 1; i >= 0 && row < rowsToShow; --i, ++row) {
        const AiSecurityAuditEvent &ev = events.at(i);
        const QString ts = ev.timestampUtcMs > 0
            ? QDateTime::fromMSecsSinceEpoch(ev.timestampUtcMs).toLocalTime().toString(QStringLiteral("MM-dd HH:mm:ss"))
            : QStringLiteral("—");
        const QString target = !ev.providerName.isEmpty() ? ev.providerName : ev.host;

        mEventsTable->setItem(row, 0, new QTableWidgetItem(ts));
        mEventsTable->setItem(row, 1, new QTableWidgetItem(AiSecurityAuditCenter::channelDisplayNameRu(ev.channel)));
        mEventsTable->setItem(row, 2, new QTableWidgetItem(target));
        mEventsTable->setItem(row, 3, new QTableWidgetItem(AiSecurityAuditCenter::outcomeDisplayNameRu(ev.outcome)));
        mEventsTable->setItem(row, 4, new QTableWidgetItem(QString::number(ev.dlpMaskedOccurrences)));
        mEventsTable->setItem(row, 5, new QTableWidgetItem(QString::number(ev.payloadBytes)));
        mEventsTable->setItem(row, 6, new QTableWidgetItem(ev.basis));
    }
    mEventsTable->setUpdatesEnabled(true);
}

bool AiSecurityAuditWidget::exportMarkdownToPath(const QString &filePath, QString *errOut) const
{
    AiSecurityAuditReportOptions opts;
    opts.filter = currentFilter();
    opts.includeMaskDecryptionTable = includeMaskDecryption();
    opts.includeOutboundPreviews = includeOutboundPreviews();
    return AiSecurityAuditCenter::instance().exportMarkdownReport(filePath, opts, errOut);
}

bool AiSecurityAuditWidget::exportSiemToPath(const QString &filePath, bool cefFormat, QString *errOut) const
{
    return AiSecurityAuditCenter::instance().exportSiemBundle(filePath, cefFormat, errOut);
}

void AiSecurityAuditWidget::onVerifyIntegrityClicked()
{
    const AiJournalIntegrityReport rep = AiSecurityAuditCenter::instance().verifyDecisionChain();
    refreshNow();
    if (rep.valid) {
        QMessageBox::information(
            this,
            tr("Целостность журнала ИБ"),
            tr("Цепочка SHA-256 журнала решений подтверждена.\nПроверено записей: %1\nРотированных сегментов: %2")
                .arg(rep.verifiedRecordCount)
                .arg(rep.rotatedSegmentCount));
    } else {
        QMessageBox::critical(
            this,
            tr("Нарушение целостности журнала ИБ"),
            tr("Обнаружено нарушение последовательности или подписи SHA-256 на записи #%1:\n%2")
                .arg(rep.brokenAtSequence)
                .arg(rep.reason));
    }
}

void AiSecurityAuditWidget::onSaveMarkdownClicked()
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm"));
    const QString defaultName = QStringLiteral("AiCore_Security_Audit_%1.md").arg(stamp);
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Сохранить отчёт аудита ИБ в Markdown"),
        defaultName,
        tr("Markdown (*.md);;Все файлы (*.*)"));
    if (path.isEmpty()) {
        return;
    }
    QString err;
    if (exportMarkdownToPath(path, &err)) {
        QMessageBox::information(this, tr("Отчёт сохранён"), tr("Markdown-отчёт ИБ сохранён:\n%1").arg(path));
    } else {
        QMessageBox::warning(this, tr("Ошибка сохранения"), err);
    }
}

void AiSecurityAuditWidget::onExportSiemClicked()
{
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm"));
    QString selectedFilter;
    const QString path = QFileDialog::getSaveFileName(
        this,
        tr("Экспорт обезличенного журнала для SIEM (без полезной нагрузки)"),
        QStringLiteral("AiCore_SIEM_%1.json").arg(stamp),
        tr("OCSF JSON (*.json);;CEF Log (*.cef)"),
        &selectedFilter);
    if (path.isEmpty()) {
        return;
    }
    const bool isCef = path.endsWith(QStringLiteral(".cef"), Qt::CaseInsensitive) ||
                       selectedFilter.contains(QStringLiteral("CEF"), Qt::CaseInsensitive);
    QString err;
    if (exportSiemToPath(path, isCef, &err)) {
        QMessageBox::information(this, tr("Экспорт SIEM выполнен"),
                                 tr("Обезличенный журнал для SIEM (без полезной нагрузки и масок) сохранён:\n%1").arg(path));
    } else {
        QMessageBox::warning(this, tr("Ошибка экспорта"), err);
    }
}

void AiSecurityAuditWidget::onOpenFolderClicked()
{
    const QString dir = AiSecurityAuditCenter::instance().auditRootDir();
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

AiSecurityAuditDialog::AiSecurityAuditDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Аудит безопасности и отчёт ИБ — AiCore"));
    resize(1180, 760);

    const bool dark = AiDialogTheme::isDark(this);
    AiDialogTheme::apply(this, dark);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    mWidget = new AiSecurityAuditWidget(this);
    layout->addWidget(mWidget, 1);

    auto *footerBar = new QFrame(this);
    footerBar->setObjectName(QStringLiteral("aiDialogFooterBar"));
    footerBar->setStyleSheet(AiDialogTheme::footerBarStyle(dark));
    auto *footLay = new QHBoxLayout(footerBar);
    footLay->setContentsMargins(12, 8, 12, 8);
    footLay->addStretch(1);
    auto *closeBtn = new QPushButton(tr("Закрыть"), footerBar);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);
    footLay->addWidget(closeBtn);
    layout->addWidget(footerBar, 0);
}
