#include "AiStandaloneQualityWidget.h"

#include "AiDialogTheme.h"
#include "AiQualityReportUtils.h"
#include "AiQualityTrendChartWidget.h"

#include <QAbstractItemView>
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace {

void setupExpandingCombo(QComboBox *cb, int minChars)
{
    cb->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    cb->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    cb->setMinimumContentsLength(minChars);
}

QString reasonDisplayRu(const QString &reason)
{
    if (reason == QLatin1String("incorrect")) return QStringLiteral("Неверный результат");
    if (reason == QLatin1String("incomplete")) return QStringLiteral("Неполный ответ");
    if (reason == QLatin1String("missing_files")) return QStringLiteral("Не хватает файлов");
    if (reason == QLatin1String("slow")) return QStringLiteral("Медленно");
    if (reason == QLatin1String("freeze")) return QStringLiteral("Зависание");
    if (reason == QLatin1String("misunderstood")) return QStringLiteral("Не понял задачу");
    if (reason == QLatin1String("other")) return QStringLiteral("Другое");
    return reason;
}

} // namespace

AiStandaloneQualityWidget::AiStandaloneQualityWidget(AiStandaloneQualityMonitor *monitor,
                                                     QWidget *parent)
    : QWidget(parent)
    , mMonitor(monitor)
{
    mDark = AiDialogTheme::isDark(this);
    buildUi();
    syncConfigControls();
    QTimer::singleShot(0, this, &AiStandaloneQualityWidget::refreshNow);

    if (mMonitor) {
        connect(mMonitor, &AiStandaloneQualityMonitor::configChanged,
                this, &AiStandaloneQualityWidget::syncConfigControls);
        connect(mMonitor, &AiStandaloneQualityMonitor::dataChanged,
                this, &AiStandaloneQualityWidget::refreshNow);
    }
}

void AiStandaloneQualityWidget::buildUi()
{
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("standaloneQualityScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *content = new QWidget(scroll);
    content->setObjectName(QStringLiteral("standaloneQualityContent"));
    auto *root = new QVBoxLayout(content);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // Section 1: Opt-in local storage card
    auto *cfgCard = new QFrame(content);
    cfgCard->setObjectName(QStringLiteral("standaloneQualityConfigCard"));
    cfgCard->setProperty("aiRole", QStringLiteral("card"));
    auto *cfgLay = new QVBoxLayout(cfgCard);
    cfgLay->setContentsMargins(10, 8, 10, 8);
    cfgLay->setSpacing(6);

    mEnableCheck = new QCheckBox(
        tr("Включить локальный мониторинг качества (W8) и телеметрии рантайма (W7)"), cfgCard);
    mEnableCheck->setObjectName(QStringLiteral("standaloneQualityEnableCheck"));
    mEnableCheck->setToolTip(
        tr("Только локальное хранение без PostgreSQL и отправки в сеть."));
    cfgLay->addWidget(mEnableCheck);

    mShowPromptCheck = new QCheckBox(
        tr("Показывать плашку оценки ответов (👍/👎) в чате (выкл. — тихий сбор)"), cfgCard);
    mShowPromptCheck->setObjectName(QStringLiteral("standaloneQualityShowPromptCheck"));
    mShowPromptCheck->setToolTip(
        tr("При выключении плашка опроса не всплывает в чате, но модели, скорость и судьба планов продолжают собираться в фоне."));
    cfgLay->addWidget(mShowPromptCheck);

    mAllowDetailsCheck = new QCheckBox(
        tr("Сохранять детальный контекст проблем (комментарий, модель, трасса инструментов)"), cfgCard);
    mAllowDetailsCheck->setObjectName(QStringLiteral("standaloneQualityAllowDetailsCheck"));
    mAllowDetailsCheck->setToolTip(
        tr("Детали пишутся отдельно в папку incidents/ и никогда не попадают в обезличенные CSV/JSON/HTML-агрегаты."));
    cfgLay->addWidget(mAllowDetailsCheck);

    mCaptureAllCheck = new QCheckBox(
        tr("Пилот: сохранять полный дамп каждого диалога и JSON инструментов (даже без ошибок)"), cfgCard);
    mCaptureAllCheck->setObjectName(QStringLiteral("standaloneQualityCaptureAllCheck"));
    mCaptureAllCheck->setToolTip(
        tr("Режим глубокой отладки: сохраняет входной/выходной JSON инструментов и полный ход диалога на каждом ответе."));
    cfgLay->addWidget(mCaptureAllCheck);

    auto *dirRow = new QHBoxLayout();
    dirRow->setSpacing(6);
    auto *dirLbl = new QLabel(tr("Папка:"), cfgCard);
    dirLbl->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mDirEdit = new QLineEdit(cfgCard);
    mDirEdit->setObjectName(QStringLiteral("standaloneQualityDirEdit"));
    mDirEdit->setReadOnly(true);
    mDirEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mBrowseBtn = new QPushButton(tr("Папка…"), cfgCard);
    mBrowseBtn->setObjectName(QStringLiteral("standaloneQualityBrowseBtn"));
    mBrowseBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mOpenDirBtn = new QPushButton(tr("Открыть"), cfgCard);
    mOpenDirBtn->setObjectName(QStringLiteral("standaloneQualityOpenDirBtn"));
    mOpenDirBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    dirRow->addWidget(dirLbl);
    dirRow->addWidget(mDirEdit, 1);
    dirRow->addWidget(mBrowseBtn);
    dirRow->addWidget(mOpenDirBtn);
    cfgLay->addLayout(dirRow);

    auto *retRow = new QHBoxLayout();
    retRow->setSpacing(6);
    auto *retLbl = new QLabel(tr("Хранение:"), cfgCard);
    retLbl->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mRetentionCombo = new QComboBox(cfgCard);
    mRetentionCombo->setObjectName(QStringLiteral("standaloneQualityRetentionCombo"));
    setupExpandingCombo(mRetentionCombo, 10);
    mRetentionCombo->addItem(tr("30 дней"), 30);
    mRetentionCombo->addItem(tr("90 дней"), 90);
    mRetentionCombo->addItem(tr("180 дней"), 180);
    mRetentionCombo->addItem(tr("365 дней"), 365);
    mPurgeBtn = new QPushButton(tr("Очистить старые"), cfgCard);
    mPurgeBtn->setObjectName(QStringLiteral("standaloneQualityPurgeBtn"));
    mPurgeBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    retRow->addWidget(retLbl);
    retRow->addWidget(mRetentionCombo, 1);
    retRow->addWidget(mPurgeBtn);
    cfgLay->addLayout(retRow);

    mDeliveryLabel = new QLabel(cfgCard);
    mDeliveryLabel->setObjectName(QStringLiteral("standaloneQualityDeliveryLabel"));
    mDeliveryLabel->setWordWrap(true);
    cfgLay->addWidget(mDeliveryLabel);

    root->addWidget(cfgCard);

    // Section 2: 2x2 filter grid + actions
    auto *filterGrid = new QGridLayout();
    filterGrid->setHorizontalSpacing(6);
    filterGrid->setVerticalSpacing(4);

    mPeriodCombo = new QComboBox(content);
    mPeriodCombo->setObjectName(QStringLiteral("standaloneQualityPeriodCombo"));
    setupExpandingCombo(mPeriodCombo, 6);
    mPeriodCombo->addItem(tr("7 дней UTC"), 7);
    mPeriodCombo->addItem(tr("14 дней UTC"), 14);
    mPeriodCombo->addItem(tr("30 дней UTC"), 30);
    mPeriodCombo->addItem(tr("90 дней UTC"), 90);

    mBuildCombo = new QComboBox(content);
    mBuildCombo->setObjectName(QStringLiteral("standaloneQualityBuildCombo"));
    setupExpandingCombo(mBuildCombo, 8);
    mBuildCombo->addItem(tr("Все сборки"), QString());

    mBuildBCombo = new QComboBox(content);
    mBuildBCombo->setObjectName(QStringLiteral("standaloneQualityBuildBCombo"));
    setupExpandingCombo(mBuildBCombo, 8);
    mBuildBCombo->addItem(tr("Без сравнения"), QString());

    mOpCombo = new QComboBox(content);
    mOpCombo->setObjectName(QStringLiteral("standaloneQualityOpCombo"));
    setupExpandingCombo(mOpCombo, 7);
    mOpCombo->addItem(tr("Все операции"), QString());
    mOpCombo->addItem(tr("Чат (без файлов)"), QStringLiteral("chat_only"));
    mOpCombo->addItem(tr("Чертёж DWG/DXF"), QStringLiteral("dwg"));
    mOpCombo->addItem(tr("PDF"), QStringLiteral("pdf"));
    mOpCombo->addItem(tr("Word"), QStringLiteral("word"));
    mOpCombo->addItem(tr("Excel"), QStringLiteral("excel"));
    mOpCombo->addItem(tr("Файлы"), QStringLiteral("file"));

    mModelCombo = new QComboBox(content);
    mModelCombo->setObjectName(QStringLiteral("standaloneQualityModelCombo"));
    setupExpandingCombo(mModelCombo, 7);
    mModelCombo->addItem(tr("Все модели"), QString());

    mReasonCombo = new QComboBox(content);
    mReasonCombo->setObjectName(QStringLiteral("standaloneQualityReasonCombo"));
    setupExpandingCombo(mReasonCombo, 7);
    mReasonCombo->addItem(tr("Все причины"), QString());
    mReasonCombo->addItem(tr("Неверный результат"), QStringLiteral("incorrect"));
    mReasonCombo->addItem(tr("Неполный ответ"), QStringLiteral("incomplete"));
    mReasonCombo->addItem(tr("Не хватает файлов"), QStringLiteral("missing_files"));
    mReasonCombo->addItem(tr("Медленно"), QStringLiteral("slow"));
    mReasonCombo->addItem(tr("Зависание"), QStringLiteral("freeze"));
    mReasonCombo->addItem(tr("Не понял задачу"), QStringLiteral("misunderstood"));
    mReasonCombo->addItem(tr("Другое"), QStringLiteral("other"));

    filterGrid->addWidget(mPeriodCombo, 0, 0);
    filterGrid->addWidget(mBuildCombo, 0, 1);
    filterGrid->addWidget(mBuildBCombo, 0, 2);
    filterGrid->addWidget(mOpCombo, 1, 0);
    filterGrid->addWidget(mModelCombo, 1, 1);
    filterGrid->addWidget(mReasonCombo, 1, 2);
    filterGrid->setColumnStretch(0, 1);
    filterGrid->setColumnStretch(1, 1);
    filterGrid->setColumnStretch(2, 1);
    root->addLayout(filterGrid);

    auto *actRow = new QHBoxLayout();
    actRow->setSpacing(6);
    mRefreshBtn = new QPushButton(tr("Обновить"), content);
    mRefreshBtn->setObjectName(QStringLiteral("standaloneQualityRefreshBtn"));
    mRefreshBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);

    mExportBtn = new QPushButton(tr("Экспорт отчёта"), content);
    mExportBtn->setObjectName(QStringLiteral("standaloneQualityExportBtn"));
    mExportBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *exportMenu = new QMenu(mExportBtn);
    auto *actCsv = exportMenu->addAction(tr("Обезличенный CSV (агрегаты)…"));
    auto *actJson = exportMenu->addAction(tr("Обезличенный JSON (агрегаты)…"));
    auto *actHtml = exportMenu->addAction(tr("Обезличенный HTML-пакет (index / runtime / tasks.md)…"));
    exportMenu->addSeparator();
    auto *actHtmlFull = exportMenu->addAction(tr("Полный HTML-отчёт (с деталями инцидентов)…"));
    auto *actJsonFull = exportMenu->addAction(tr("Полный JSON инцидентов (для разбора)…"));
    mExportBtn->setMenu(exportMenu);

    actRow->addWidget(mRefreshBtn);
    actRow->addWidget(mExportBtn);
    actRow->addStretch(1);
    root->addLayout(actRow);

    // Section 3: KPI banners (never green when disabled, 0 answers, or small sample)
    mKpiBanner = new QLabel(content);
    mKpiBanner->setObjectName(QStringLiteral("standaloneQualityKpiBanner"));
    mKpiBanner->setWordWrap(true);
    root->addWidget(mKpiBanner);

    mRuntimeBanner = new QLabel(content);
    mRuntimeBanner->setObjectName(QStringLiteral("standaloneQualityRuntimeBanner"));
    mRuntimeBanner->setWordWrap(true);
    root->addWidget(mRuntimeBanner);

    mComparisonBanner = new QLabel(content);
    mComparisonBanner->setObjectName(QStringLiteral("standaloneQualityComparisonBanner"));
    mComparisonBanner->setWordWrap(true);
    mComparisonBanner->hide();
    root->addWidget(mComparisonBanner);

    mTrendChart = new AiQualityTrendChartWidget(content);
    root->addWidget(mTrendChart);

    // Section 4: Guided questions
    auto *qRow = new QHBoxLayout();
    qRow->setSpacing(6);
    auto *qLbl = new QLabel(tr("Вопрос:"), content);
    qLbl->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mQuestionCombo = new QComboBox(content);
    mQuestionCombo->setObjectName(QStringLiteral("standaloneQualityQuestionCombo"));
    setupExpandingCombo(mQuestionCombo, 8);
    mQuestionCombo->addItem(tr("Охват оценками и слепые зоны?"), 0);
    mQuestionCombo->addItem(tr("Где результат неверный после успеха?"), 1);
    mQuestionCombo->addItem(tr("Сравнение сборок за период?"), 2);
    mQuestionCombo->addItem(tr("Где узкие места и зависания рантайма?"), 3);
    qRow->addWidget(qLbl, 0);
    qRow->addWidget(mQuestionCombo, 1);
    root->addLayout(qRow);

    mQuestionAnswer = new QLabel(content);
    mQuestionAnswer->setObjectName(QStringLiteral("standaloneQualityQuestionAnswer"));
    mQuestionAnswer->setWordWrap(true);
    root->addWidget(mQuestionAnswer);

    // Section 5: Data tables
    mTabs = new QTabWidget(content);
    mTabs->setObjectName(QStringLiteral("standaloneQualityTabs"));

    mComplaintsTable = new QTableWidget(0, 5, mTabs);
    mComplaintsTable->setObjectName(QStringLiteral("standaloneQualityComplaintsTable"));
    AiDialogTheme::styleDataTable(mComplaintsTable);
    mComplaintsTable->setHorizontalHeaderLabels({
        tr("День UTC"), tr("Сборка"), tr("Операция / Выдача"), tr("Причина"), tr("Ответов")
    });
    auto *ch = mComplaintsTable->horizontalHeader();
    ch->setMinimumSectionSize(48);
    ch->setStretchLastSection(false);
    ch->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    ch->setSectionResizeMode(1, QHeaderView::Interactive);
    ch->setSectionResizeMode(2, QHeaderView::Interactive);
    ch->setSectionResizeMode(3, QHeaderView::Stretch);
    ch->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    mComplaintsTable->setColumnWidth(1, 148);
    mComplaintsTable->setColumnWidth(2, 130);
    mComplaintsTable->setMinimumHeight(140);
    mTabs->addTab(mComplaintsTable, tr("Жалобы и сигналы (W8)"));

    mRuntimeTable = new QTableWidget(0, 5, mTabs);
    mRuntimeTable->setObjectName(QStringLiteral("standaloneQualityRuntimeTable"));
    AiDialogTheme::styleDataTable(mRuntimeTable);
    mRuntimeTable->setHorizontalHeaderLabels({
        tr("Дата / Вид"), tr("Сборка"), tr("Единица / Инструмент"), tr("Исход / Ошибка"), tr("Кол-во")
    });
    auto *rh = mRuntimeTable->horizontalHeader();
    rh->setMinimumSectionSize(48);
    rh->setStretchLastSection(false);
    rh->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    rh->setSectionResizeMode(1, QHeaderView::Interactive);
    rh->setSectionResizeMode(2, QHeaderView::Interactive);
    rh->setSectionResizeMode(3, QHeaderView::Stretch);
    rh->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    mRuntimeTable->setColumnWidth(1, 148);
    mRuntimeTable->setColumnWidth(2, 135);
    mRuntimeTable->setMinimumHeight(140);
    mTabs->addTab(mRuntimeTable, tr("Рантайм и аномалии (W7)"));

    auto *incPage = new QWidget(mTabs);
    auto *incLay = new QVBoxLayout(incPage);
    incLay->setContentsMargins(2, 4, 2, 2);
    incLay->setSpacing(4);
    auto *incHdr = new QHBoxLayout();
    incHdr->setContentsMargins(0, 0, 0, 0);
    incHdr->setSpacing(6);
    auto *incHint = new QLabel(tr("Выберите инцидент для разбора или выгрузки:"), incPage);
    incHint->setWordWrap(true);
    mExportDiagPkgBtn = new QPushButton(tr("📦 Пакет (.json)…"), incPage);
    mExportDiagPkgBtn->setObjectName(QStringLiteral("standaloneQualityExportDiagPkgBtn"));
    mExportDiagPkgBtn->setToolTip(tr("Сохранить полный диагностический дамп (входной/выходной JSON инструментов, диалог, реестр файлов)"));
    mExportDiagPkgBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mExportDiagPkgBtn->setEnabled(false);
    mExportEvalBtn = new QPushButton(tr("🧪 В Eval-тест (.json)…"), incPage);
    mExportEvalBtn->setObjectName(QStringLiteral("standaloneQualityExportEvalBtn"));
    mExportEvalBtn->setToolTip(tr("Сохранить выбранный инцидент как готовый JSON-сценарий для AiEvalEngine / Диагностики моделей"));
    mExportEvalBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mExportEvalBtn->setEnabled(false);
    incHdr->addWidget(incHint, 1);
    incHdr->addWidget(mExportDiagPkgBtn, 0);
    incHdr->addWidget(mExportEvalBtn, 0);
    incLay->addLayout(incHdr);

    mIncidentsTable = new QTableWidget(0, 5, incPage);
    mIncidentsTable->setObjectName(QStringLiteral("standaloneQualityIncidentsTable"));
    AiDialogTheme::styleDataTable(mIncidentsTable);
    mIncidentsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mIncidentsTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mIncidentsTable->setHorizontalHeaderLabels({
        tr("День UTC"), tr("Модель"), tr("Операция"), tr("Причина"), tr("Комментарий")
    });
    auto *ih = mIncidentsTable->horizontalHeader();
    ih->setMinimumSectionSize(56);
    ih->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    ih->setSectionResizeMode(1, QHeaderView::Interactive);
    ih->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    ih->setSectionResizeMode(3, QHeaderView::Interactive);
    ih->setSectionResizeMode(4, QHeaderView::Stretch);
    mIncidentsTable->setColumnWidth(1, 125);
    mIncidentsTable->setColumnWidth(3, 144);
    mIncidentsTable->setMinimumHeight(88);
    mIncidentsTable->setMaximumHeight(135);
    incLay->addWidget(mIncidentsTable, 1);

    mIncidentDetailView = new QTextBrowser(incPage);
    mIncidentDetailView->setObjectName(QStringLiteral("standaloneQualityIncidentDetailView"));
    mIncidentDetailView->setOpenExternalLinks(false);
    mIncidentDetailView->setMinimumHeight(135);
    incLay->addWidget(mIncidentDetailView, 2);
    mTabs->addTab(incPage, tr("Детали инцидентов (W8)"));

    mModelsTable = new QTableWidget(0, 6, mTabs);
    mModelsTable->setObjectName(QStringLiteral("standaloneQualityModelsTable"));
    AiDialogTheme::styleDataTable(mModelsTable);
    mModelsTable->setHorizontalHeaderLabels({
        tr("Модель"), tr("Ответов"), tr("Оценки (+ / −)"),
        tr("Планы (прин. / откл. / брош.)"), tr("Ср. время"), tr("Инстр. / сбои")
    });
    auto *mh = mModelsTable->horizontalHeader();
    mh->setMinimumSectionSize(52);
    mh->setStretchLastSection(false);
    mh->setSectionResizeMode(0, QHeaderView::Stretch);
    mh->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    mh->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    mh->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    mh->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    mh->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    mModelsTable->setMinimumHeight(140);
    mTabs->addTab(mModelsTable, tr("Модели (W8)"));

    root->addWidget(mTabs, 1);

    scroll->setWidget(content);
    outer->addWidget(scroll, 1);

    updateBannerStyles();

    connect(mEnableCheck, &QCheckBox::toggled, this, &AiStandaloneQualityWidget::onConfigToggled);
    connect(mShowPromptCheck, &QCheckBox::toggled, this, &AiStandaloneQualityWidget::onConfigToggled);
    connect(mAllowDetailsCheck, &QCheckBox::toggled, this, &AiStandaloneQualityWidget::onConfigToggled);
    if (mCaptureAllCheck) {
        connect(mCaptureAllCheck, &QCheckBox::toggled, this, &AiStandaloneQualityWidget::onConfigToggled);
    }
    connect(mRetentionCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::onConfigToggled);
    connect(mBrowseBtn, &QPushButton::clicked, this, &AiStandaloneQualityWidget::onBrowseDirectory);
    connect(mOpenDirBtn, &QPushButton::clicked, this, &AiStandaloneQualityWidget::onOpenDirectory);
    connect(mPurgeBtn, &QPushButton::clicked, this, &AiStandaloneQualityWidget::onPurgeClicked);

    connect(mPeriodCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mBuildCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mBuildBCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mOpCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mModelCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mReasonCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mRefreshBtn, &QPushButton::clicked, this, &AiStandaloneQualityWidget::refreshNow);
    connect(mQuestionCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::updateQuestionAnswer);
    connect(mIncidentsTable, &QTableWidget::currentCellChanged, this, [this](int row, int, int, int) {
        const bool validRow = (row >= 0 && row < mLastDashboard.incidents.size());
        if (mExportDiagPkgBtn) mExportDiagPkgBtn->setEnabled(validRow);
        if (mExportEvalBtn) mExportEvalBtn->setEnabled(validRow);
        if (!mIncidentDetailView) return;
        if (validRow) {
            mIncidentDetailView->setHtml(
                AiQualityReportUtils::formatIncidentDetailHtml(mLastDashboard.incidents.at(row), mDark));
        } else {
            mIncidentDetailView->setHtml(
                tr("<p style='color:#64748b;'>Выберите инцидент в таблице выше, чтобы увидеть детали.</p>"));
        }
    });
    connect(mExportDiagPkgBtn, &QPushButton::clicked, this, [this]() {
        const int row = mIncidentsTable ? mIncidentsTable->currentRow() : -1;
        if (row < 0 || row >= mLastDashboard.incidents.size()) return;
        const auto &inc = mLastDashboard.incidents.at(row);
        const QString defName = QStringLiteral("diag_incident_%1.json")
            .arg(inc.answerId.isEmpty() ? QStringLiteral("case") : inc.answerId.left(8));
        const QString target = QFileDialog::getSaveFileName(
            this, tr("Экспорт полного пакета разбора (.json)"), defName, tr("JSON (*.json)"));
        if (target.isEmpty()) return;
        QString err;
        if (!exportIncidentToDiagnosticFile(row, target, &err)) {
            QMessageBox::warning(this, tr("Экспорт пакета разбора"), err);
            return;
        }
        if (mDeliveryLabel) {
            mDeliveryLabel->setText(tr("Пакет разбора сохранён: %1").arg(QDir::toNativeSeparators(target)));
        }
    });
    connect(mExportEvalBtn, &QPushButton::clicked, this, [this]() {
        const int row = mIncidentsTable ? mIncidentsTable->currentRow() : -1;
        if (row < 0 || row >= mLastDashboard.incidents.size()) return;
        const auto &inc = mLastDashboard.incidents.at(row);
        const QString defName = QStringLiteral("eval_incident_%1.json")
            .arg(inc.answerId.isEmpty() ? QStringLiteral("case") : inc.answerId.left(8));
        const QString target = QFileDialog::getSaveFileName(
            this, tr("Экспорт инцидента в Eval-тест (.json)"), defName, tr("JSON (*.json)"));
        if (target.isEmpty()) return;
        QString err;
        if (!exportIncidentToEvalFile(row, target, &err)) {
            QMessageBox::warning(this, tr("Экспорт Eval-теста"), err);
            return;
        }
        if (mDeliveryLabel) {
            mDeliveryLabel->setText(tr("Eval-сценарий сохранён: %1").arg(QDir::toNativeSeparators(target)));
        }
    });

    connect(actCsv, &QAction::triggered, this, [this]() {
        onExportRequested(AiStandaloneQualityMonitor::ExportFormat::CsvAggregates);
    });
    connect(actJson, &QAction::triggered, this, [this]() {
        onExportRequested(AiStandaloneQualityMonitor::ExportFormat::JsonAggregates);
    });
    connect(actHtml, &QAction::triggered, this, [this]() {
        onExportRequested(AiStandaloneQualityMonitor::ExportFormat::HtmlBundle);
    });
    connect(actHtmlFull, &QAction::triggered, this, [this]() {
        onExportRequested(AiStandaloneQualityMonitor::ExportFormat::HtmlFullIncidents);
    });
    connect(actJsonFull, &QAction::triggered, this, [this]() {
        onExportRequested(AiStandaloneQualityMonitor::ExportFormat::JsonFullIncidents);
    });
}

void AiStandaloneQualityWidget::applyTheme(bool dark)
{
    mDark = dark;
    const AiDialogPalette pal = AiDialogTheme::palette(dark);
    if (auto *host = parentWidget(); host && host->isWindow()) {
        AiDialogTheme::apply(host, dark);
    } else {
        AiDialogTheme::apply(this, dark);
    }
    if (auto *scroll = findChild<QScrollArea *>(QStringLiteral("standaloneQualityScroll"))) {
        scroll->setStyleSheet(
            QStringLiteral("QScrollArea#standaloneQualityScroll { background-color: %1; border: none; }"
                           "QScrollArea#standaloneQualityScroll > QWidget > QWidget { background-color: %1; }"
                           "QWidget#standaloneQualityContent { background-color: %1; }"
                           "QWidget#standaloneQualityContent QLabel { color: %2; background: transparent; }")
                .arg(pal.window.name(), pal.textPrimary.name()));
    }
    if (auto *card = findChild<QFrame *>(QStringLiteral("standaloneQualityConfigCard"))) {
        card->setStyleSheet(
            QStringLiteral("QFrame#standaloneQualityConfigCard { background-color: %1; border: 1px solid %2; border-radius: 8px; }"
                           "QFrame#standaloneQualityConfigCard QLabel { background: transparent; border: none; color: %3; }")
                .arg(pal.card.name(), pal.cardBorder.name(), pal.textPrimary.name()));
    }
    if (mRefreshBtn) {
        mRefreshBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Refresh, dark, false, 13));
    }
    if (mExportBtn) {
        mExportBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Download, dark, false, 13));
    }
    if (mOpenDirBtn) {
        mOpenDirBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Folder, dark, false, 13));
    }
    if (mPurgeBtn) {
        mPurgeBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Broom, dark, false, 13));
    }
    if (mTrendChart) {
        mTrendChart->applyTheme(dark);
    }
    if (mIncidentDetailView) {
        mIncidentDetailView->setStyleSheet(
            QStringLiteral("QTextBrowser#standaloneQualityIncidentDetailView { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px; padding: 4px; }")
                .arg(pal.card.name(), pal.textPrimary.name(), pal.cardBorder.name()));
        const int row = mIncidentsTable ? mIncidentsTable->currentRow() : -1;
        if (row >= 0 && row < mLastDashboard.incidents.size()) {
            mIncidentDetailView->setHtml(
                AiQualityReportUtils::formatIncidentDetailHtml(mLastDashboard.incidents.at(row), dark));
        }
    }
    updateBannerStyles();
}

void AiStandaloneQualityWidget::updateBannerStyles()
{
    if (mQuestionAnswer) {
        mQuestionAnswer->setStyleSheet(AiDialogTheme::calloutStyle(AiCalloutKind::Info, mDark, 6, 9));
    }
    if (mRuntimeBanner) {
        const AiCalloutKind rtKind = (mLastDashboard.technicalFailed > 0 || mLastDashboard.guiStalls > 0 || mLastDashboard.anomalyCount > 0)
            ? AiCalloutKind::Warn : AiCalloutKind::Info;
        mRuntimeBanner->setStyleSheet(AiDialogTheme::calloutStyle(rtKind, mDark, 5, 9));
    }
    if (mComparisonBanner) {
        const AiCalloutKind ck = (mLastDashboard.comparisonCalloutKind == 1) ? AiCalloutKind::Success
            : (mLastDashboard.comparisonCalloutKind == 2) ? AiCalloutKind::Warn
            : (mLastDashboard.comparisonCalloutKind == 3) ? AiCalloutKind::Danger
            : AiCalloutKind::Info;
        mComparisonBanner->setStyleSheet(AiDialogTheme::calloutStyle(ck, mDark, 5, 9));
    }
    if (mKpiBanner) {
        AiCalloutKind k = AiCalloutKind::Info;
        if (!mLastDashboard.enabled || mLastDashboard.totalAnswers == 0 || mLastDashboard.smallSample) {
            k = AiCalloutKind::Info;
        } else if (mLastDashboard.negativeAfterSuccess > 0 || mLastDashboard.deliveryErrors > 0) {
            k = AiCalloutKind::Warn;
        } else {
            k = AiCalloutKind::Success;
        }
        mKpiBanner->setStyleSheet(AiDialogTheme::calloutStyle(k, mDark, 6, 9));
    }
}

void AiStandaloneQualityWidget::syncConfigControls()
{
    if (!mMonitor) return;
    mUpdatingControls = true;
    {
        const QSignalBlocker b1(mEnableCheck);
        mEnableCheck->setChecked(mMonitor->isEnabled());
    }
    if (mShowPromptCheck) {
        const QSignalBlocker bp(mShowPromptCheck);
        mShowPromptCheck->setChecked(mMonitor->showInteractivePrompt());
    }
    {
        const QSignalBlocker bd(mAllowDetailsCheck);
        mAllowDetailsCheck->setChecked(mMonitor->allowDetails());
    }
    if (mCaptureAllCheck) {
        const QSignalBlocker bc(mCaptureAllCheck);
        mCaptureAllCheck->setChecked(mMonitor->captureAllTurnsEnabled());
        mCaptureAllCheck->setEnabled(mMonitor->allowDetails());
    }
    mDirEdit->setText(QDir::toNativeSeparators(mMonitor->directory()));
    {
        const QSignalBlocker b2(mRetentionCombo);
        int idx = mRetentionCombo->findData(mMonitor->retentionDays());
        if (idx < 0) idx = mRetentionCombo->findData(90);
        if (idx >= 0) mRetentionCombo->setCurrentIndex(idx);
    }
    mUpdatingControls = false;
}

AiStandaloneQualityFilter AiStandaloneQualityWidget::currentFilter() const
{
    AiStandaloneQualityFilter f;
    f.periodDays = mPeriodCombo ? mPeriodCombo->currentData().toInt() : 7;
    if (f.periodDays <= 0) f.periodDays = 7;
    f.buildA = mBuildCombo ? mBuildCombo->currentData().toString().trimmed() : QString();
    f.buildB = mBuildBCombo ? mBuildBCombo->currentData().toString().trimmed() : QString();
    f.operationClass = mOpCombo ? mOpCombo->currentData().toString().trimmed() : QString();
    f.modelTag = mModelCombo ? mModelCombo->currentData().toString().trimmed() : QString();
    f.reason = mReasonCombo ? mReasonCombo->currentData().toString().trimmed() : QString();
    return f;
}

bool AiStandaloneQualityWidget::exportIncidentToEvalFile(int row,
                                                         const QString &outPath,
                                                         QString *errorOut) const
{
    if (row < 0 || row >= mLastDashboard.incidents.size()) {
        if (errorOut) *errorOut = tr("Инцидент не выбран.");
        return false;
    }
    if (outPath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = tr("Путь сохранения не указан.");
        return false;
    }
    const QJsonObject spec = AiQualityReportUtils::buildEvalCaseJsonFromIncident(mLastDashboard.incidents.at(row));
    QSaveFile f(outPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    const QByteArray bytes = QJsonDocument(spec).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size() || !f.commit()) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    return true;
}

bool AiStandaloneQualityWidget::exportIncidentToDiagnosticFile(int row,
                                                               const QString &outPath,
                                                               QString *errorOut) const
{
    if (row < 0 || row >= mLastDashboard.incidents.size()) {
        if (errorOut) *errorOut = tr("Инцидент не выбран.");
        return false;
    }
    if (outPath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = tr("Путь сохранения не указан.");
        return false;
    }
    const QJsonObject pkg = AiQualityReportUtils::buildFullDiagnosticPackageJson(mLastDashboard.incidents.at(row));
    QSaveFile f(outPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    const QByteArray bytes = QJsonDocument(pkg).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size() || !f.commit()) {
        if (errorOut) *errorOut = f.errorString();
        return false;
    }
    return true;
}

void AiStandaloneQualityWidget::onConfigToggled()
{
    if (!mMonitor || mUpdatingControls) return;
    if (mShowPromptCheck) mMonitor->setShowInteractivePrompt(mShowPromptCheck->isChecked());
    mMonitor->setAllowDetails(mAllowDetailsCheck->isChecked());
    if (mCaptureAllCheck) {
        mCaptureAllCheck->setEnabled(mAllowDetailsCheck->isChecked());
        mMonitor->setCaptureAllTurns(mCaptureAllCheck->isChecked());
    }
    mMonitor->configure(
        mEnableCheck->isChecked(),
        mDirEdit->text().trimmed().isEmpty() ? mMonitor->directory() : QDir::fromNativeSeparators(mDirEdit->text().trimmed()),
        mRetentionCombo->currentData().toInt(),
        true);
    refreshNow();
}

void AiStandaloneQualityWidget::onBrowseDirectory()
{
    if (!mMonitor) return;
    const QString picked = QFileDialog::getExistingDirectory(
        this,
        tr("Выберите папку для локальных данных мониторинга W7/W8"),
        mMonitor->directory(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (picked.isEmpty()) return;
    mMonitor->setDirectory(picked);
    syncConfigControls();
    refreshNow();
}

void AiStandaloneQualityWidget::onOpenDirectory()
{
    if (!mMonitor) return;
    QDir().mkpath(mMonitor->directory());
    QDesktopServices::openUrl(QUrl::fromLocalFile(mMonitor->directory()));
}

void AiStandaloneQualityWidget::onPurgeClicked()
{
    if (!mMonitor) return;
    const int removed = mMonitor->purgeExpired();
    if (mDeliveryLabel) {
        mDeliveryLabel->setText(tr("Очищено устаревших записей (старше %1 дн.): %2")
                                    .arg(mMonitor->retentionDays()).arg(removed));
    }
    refreshNow();
}

void AiStandaloneQualityWidget::onExportRequested(AiStandaloneQualityMonitor::ExportFormat format)
{
    if (!mMonitor) return;
    QString target;
    if (format == AiStandaloneQualityMonitor::ExportFormat::CsvAggregates) {
        target = QFileDialog::getSaveFileName(
            this, tr("Экспорт агрегатов W8 (CSV)"),
            QStringLiteral("ai_standalone_quality.csv"), tr("CSV (*.csv)"));
    } else if (format == AiStandaloneQualityMonitor::ExportFormat::JsonAggregates) {
        target = QFileDialog::getSaveFileName(
            this, tr("Экспорт агрегатов W7/W8 (JSON)"),
            QStringLiteral("ai_standalone_quality.json"), tr("JSON (*.json)"));
    } else if (format == AiStandaloneQualityMonitor::ExportFormat::HtmlFullIncidents) {
        target = QFileDialog::getSaveFileName(
            this, tr("Сохранить полный HTML-отчёт с деталями инцидентов"),
            QStringLiteral("ai_standalone_incidents.html"), tr("HTML (*.html)"));
    } else if (format == AiStandaloneQualityMonitor::ExportFormat::JsonFullIncidents) {
        target = QFileDialog::getSaveFileName(
            this, tr("Сохранить полный JSON инцидентов"),
            QStringLiteral("ai_standalone_incidents.json"), tr("JSON (*.json)"));
    } else {
        target = QFileDialog::getExistingDirectory(
            this, tr("Выберите папку для HTML-пакета (index / runtime / tasks.md)"),
            mMonitor->directory(), QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    }
    if (target.isEmpty()) return;

    QString err;
    if (!mMonitor->exportReport(currentFilter(), target, format, &err)) {
        QMessageBox::warning(this, tr("Экспорт отчёта"), tr("Не удалось сохранить отчёт: %1").arg(err));
        return;
    }
    if (mDeliveryLabel) {
        mDeliveryLabel->setText(tr("Отчёт сохранён: %1").arg(QDir::toNativeSeparators(target)));
    }
}

void AiStandaloneQualityWidget::refreshNow()
{
    if (!mMonitor) return;
    const AiStandaloneQualityFilter flt = currentFilter();
    const AiStandaloneQualityDashboard d = mMonitor->queryDashboard(flt);
    mLastDashboard = d;

    // Update observed builds combo without losing selection
    {
        const QSignalBlocker blk(mBuildCombo);
        const QString prev = mBuildCombo->currentData().toString();
        mBuildCombo->clear();
        mBuildCombo->addItem(tr("Все сборки"), QString());
        for (const QString &b : d.observedBuilds) {
            mBuildCombo->addItem(b, b);
        }
        const int idx = mBuildCombo->findData(prev);
        mBuildCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    {
        const QSignalBlocker blk(mBuildBCombo);
        const QString prev = mBuildBCombo->currentData().toString();
        mBuildBCombo->clear();
        mBuildBCombo->addItem(tr("Без сравнения"), QString());
        for (const QString &b : d.observedBuilds) {
            mBuildBCombo->addItem(b, b);
        }
        const int idx = mBuildBCombo->findData(prev);
        mBuildBCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    if (mModelCombo) {
        const QSignalBlocker blk(mModelCombo);
        const QString prev = mModelCombo->currentData().toString();
        mModelCombo->clear();
        mModelCombo->addItem(tr("Все модели"), QString());
        for (const QString &m : d.observedModels) {
            mModelCombo->addItem(m, m);
        }
        const int idx = mModelCombo->findData(prev);
        mModelCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }

    const auto &st = d.stats;
    mDeliveryLabel->setText(
        tr("Локальная запись: принято %1 · повторов %2 · конфликтов %3 · сбросов контекста %4 · батчей W7 %5 · аномалий W7 %6")
            .arg(st.accepted).arg(st.duplicates).arg(st.conflicts)
            .arg(st.contextDropped).arg(st.metricsBatchesSaved).arg(st.anomaliesSaved));

    if (!d.enabled) {
        mKpiBanner->setText(tr("Локальный мониторинг выключен. Оценки и телеметрия W7 не записываются."));
    } else if (d.totalAnswers == 0) {
        mKpiBanner->setText(tr("Ответов: 0 за выбранный период (%1 дн.). Нет данных для оценки качества.").arg(flt.periodDays));
    } else {
        const QString negPct = d.ratedAnswers > 0
            ? QStringLiteral("%1%").arg(100.0 * double(d.negativeAnswers) / double(d.ratedAnswers), 0, 'f', 1)
            : QStringLiteral("н/д");
        const QString smallNote = d.smallSample ? tr(" · малая выборка (<10 оцен.)") : QString();
        mKpiBanner->setText(
            tr("Ответов: %1 · Полезно: %2 · Жалобы: %3 (%4 от %5 оцен.) · Без оценки: %6 · После успеха: %7%8")
                .arg(d.totalAnswers).arg(d.positiveAnswers).arg(d.negativeAnswers)
                .arg(negPct).arg(d.ratedAnswers).arg(d.unratedAnswers)
                .arg(d.negativeAfterSuccess).arg(smallNote));
    }

    mRuntimeBanner->setText(
        tr("Рантайм W7: ходов %1 · запросов модели %2 · инструментов %3 · тех. ошибок %4 · зависаний GUI %5 · потерь %6 · проверено артефактов %7/%8 (сбоев %9)")
            .arg(d.turns).arg(d.modelRequests).arg(d.toolAttempts)
            .arg(d.technicalFailed).arg(d.guiStalls).arg(d.droppedCount)
            .arg(d.verifiedCount).arg(d.verifiedCount + d.unverifiedCount + d.verificationFailedCount)
            .arg(d.verificationFailedCount));

    if (mComparisonBanner) {
        mComparisonBanner->setVisible(!d.comparisonSummary.isEmpty());
        mComparisonBanner->setText(d.comparisonSummary);
    }
    if (mTrendChart) {
        mTrendChart->setDailyPoints(d.dailyPoints);
    }
    updateBannerStyles();
    updateQuestionAnswer();
    populateTables(d);
}

void AiStandaloneQualityWidget::updateQuestionAnswer()
{
    const int idx = mQuestionCombo ? mQuestionCombo->currentData().toInt() : 0;
    QString text;
    switch (idx) {
    case 1: text = mLastDashboard.qWrongAfterSuccess; break;
    case 2: text = mLastDashboard.qComparison; break;
    case 3: text = mLastDashboard.qRuntimeBottlenecks; break;
    default: text = mLastDashboard.qCoverage; break;
    }
    if (mQuestionAnswer) mQuestionAnswer->setText(text);
}

void AiStandaloneQualityWidget::populateTables(const AiStandaloneQualityDashboard &d)
{
    mComplaintsTable->setRowCount(0);
    mComplaintsTable->setRowCount(d.complaintRows.size());
    for (int i = 0; i < d.complaintRows.size(); ++i) {
        const auto &r = d.complaintRows.at(i);
        auto *c0 = new QTableWidgetItem(r.dayUtc);
        auto *c1 = new QTableWidgetItem(r.buildId);
        auto *c2 = new QTableWidgetItem(AiQualityReportUtils::deliveryBadgeRu(r.delivery, r.verificationStatus));
        c2->setToolTip(tr("Операция: %1 · Выдача: %2 · Проверка: %3")
                           .arg(r.operationClass, r.delivery, r.verificationStatus));
        auto *c3 = new QTableWidgetItem(AiQualityReportUtils::reasonLabelRu(r.reason));
        auto *c4 = new QTableWidgetItem(QString::number(r.count));
        c4->setTextAlignment(Qt::AlignCenter);
        mComplaintsTable->setItem(i, 0, c0);
        mComplaintsTable->setItem(i, 1, c1);
        mComplaintsTable->setItem(i, 2, c2);
        mComplaintsTable->setItem(i, 3, c3);
        mComplaintsTable->setItem(i, 4, c4);
    }

    mRuntimeTable->setRowCount(0);
    mRuntimeTable->setRowCount(d.runtimeRows.size());
    for (int i = 0; i < d.runtimeRows.size(); ++i) {
        const auto &r = d.runtimeRows.at(i);
        auto *c0 = new QTableWidgetItem(r.dateOrKind);
        auto *c1 = new QTableWidgetItem(r.buildId);
        auto *c2 = new QTableWidgetItem(r.unitOrTool);
        auto *c3 = new QTableWidgetItem(r.outcomeOrError);
        auto *c4 = new QTableWidgetItem(QString::number(r.count));
        c4->setTextAlignment(Qt::AlignCenter);
        mRuntimeTable->setItem(i, 0, c0);
        mRuntimeTable->setItem(i, 1, c1);
        mRuntimeTable->setItem(i, 2, c2);
        mRuntimeTable->setItem(i, 3, c3);
        mRuntimeTable->setItem(i, 4, c4);
    }

    if (mIncidentsTable) {
        mIncidentsTable->setRowCount(0);
        mIncidentsTable->setRowCount(d.incidents.size());
        for (int i = 0; i < d.incidents.size(); ++i) {
            const auto &it = d.incidents.at(i);
            mIncidentsTable->setItem(i, 0, new QTableWidgetItem(it.dayUtc));
            mIncidentsTable->setItem(i, 1, new QTableWidgetItem(it.modelId.isEmpty() ? QStringLiteral("—") : it.modelId));
            mIncidentsTable->setItem(i, 2, new QTableWidgetItem(AiQualityReportUtils::operationLabelRu(it.operationClass)));
            const QString incReasonDisp = (it.rating == QLatin1String("unrated") &&
                                           (it.reason.isEmpty() || it.reason == QLatin1String("none")))
                ? tr("Авто: сбой / аномалия")
                : AiQualityReportUtils::reasonLabelRu(it.reason);
            mIncidentsTable->setItem(i, 3, new QTableWidgetItem(incReasonDisp));
            const QString preview = it.userComment.isEmpty() ? it.promptExcerpt.left(80) : it.userComment.left(80);
            mIncidentsTable->setItem(i, 4, new QTableWidgetItem(preview.isEmpty() ? QStringLiteral("—") : preview));
        }
        if (!d.incidents.isEmpty()) {
            mIncidentsTable->selectRow(0);
            if (mExportDiagPkgBtn) mExportDiagPkgBtn->setEnabled(true);
            if (mExportEvalBtn) mExportEvalBtn->setEnabled(true);
            if (mIncidentDetailView) {
                mIncidentDetailView->setHtml(
                    AiQualityReportUtils::formatIncidentDetailHtml(d.incidents.first(), mDark));
            }
        } else {
            if (mExportDiagPkgBtn) mExportDiagPkgBtn->setEnabled(false);
            if (mExportEvalBtn) mExportEvalBtn->setEnabled(false);
            if (mIncidentDetailView) {
                mIncidentDetailView->setHtml(
                    tr("<p style='color:#64748b;'>Детальных карточек инцидентов за выбранный период нет.</p>"));
            }
        }
    }

    if (mModelsTable) {
        mModelsTable->setRowCount(0);
        mModelsTable->setRowCount(d.modelRows.size());
        for (int i = 0; i < d.modelRows.size(); ++i) {
            const auto &m = d.modelRows.at(i);
            const QString modelDisp = (m.providerType.isEmpty() || m.providerType == QLatin1String("unknown"))
                ? m.modelTag
                : QStringLiteral("%1 (%2)").arg(m.modelTag, m.providerType);
            auto *c0 = new QTableWidgetItem(modelDisp);
            auto *c1 = new QTableWidgetItem(QString::number(m.totalAnswers));
            c1->setTextAlignment(Qt::AlignCenter);
            const QString rateTxt = m.ratedAnswers > 0
                ? QStringLiteral("+%1 / −%2").arg(m.positiveAnswers).arg(m.negativeAnswers)
                : QStringLiteral("0 / 0");
            auto *c2 = new QTableWidgetItem(rateTxt);
            c2->setTextAlignment(Qt::AlignCenter);
            const QString planTxt = m.plansStaged > 0
                ? QStringLiteral("%1 / %2 / %3").arg(m.plansApproved).arg(m.plansDiscarded).arg(m.plansAbandoned)
                : QStringLiteral("—");
            auto *c3 = new QTableWidgetItem(planTxt);
            c3->setTextAlignment(Qt::AlignCenter);
            c3->setToolTip(tr("Подготовлено планов: %1 · Утверждено: %2 · Отклонено: %3 · Брошено: %4 · Открыто файлов: %5 · Откатов: %6")
                               .arg(m.plansStaged).arg(m.plansApproved).arg(m.plansDiscarded)
                               .arg(m.plansAbandoned).arg(m.artifactsOpened).arg(m.turnsUndone));
            auto fmtDur = [](qint64 ms) {
                return ms < 1000
                    ? QStringLiteral("%1 мс").arg(ms)
                    : QStringLiteral("%1 с").arg(ms / 1000.0, 0, 'f', 1);
            };
            const QString timeTxt = m.avgTurnMs() > 0
                ? (m.avgTtftMs() > 0
                    ? QStringLiteral("%1 (TTFT %2)").arg(fmtDur(m.avgTurnMs()), fmtDur(m.avgTtftMs()))
                    : fmtDur(m.avgTurnMs()))
                : QStringLiteral("—");
            auto *c4 = new QTableWidgetItem(timeTxt);
            c4->setTextAlignment(Qt::AlignCenter);
            auto *c5 = new QTableWidgetItem(QStringLiteral("%1 / %2").arg(m.toolCalls).arg(m.toolErrors));
            c5->setTextAlignment(Qt::AlignCenter);
            c5->setToolTip(tr("Вызовов инструментов: %1 · Ошибок: %2 · Пик сталла GUI: %3 мс")
                               .arg(m.toolCalls).arg(m.toolErrors).arg(m.peakGuiStallMs));
            mModelsTable->setItem(i, 0, c0);
            mModelsTable->setItem(i, 1, c1);
            mModelsTable->setItem(i, 2, c2);
            mModelsTable->setItem(i, 3, c3);
            mModelsTable->setItem(i, 4, c4);
            mModelsTable->setItem(i, 5, c5);
        }
    }
}
