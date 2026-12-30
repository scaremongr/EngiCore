#include "AiStandaloneQualityWidget.h"

#include "AiDialogTheme.h"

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
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTabWidget>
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
        tr("Только локальное хранение без PostgreSQL и отправки в сеть. "
           "Тексты запросов, ответов и пути к документам не сохраняются."));
    cfgLay->addWidget(mEnableCheck);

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
    filterGrid->addWidget(mOpCombo, 1, 0);
    filterGrid->addWidget(mReasonCombo, 1, 1);
    filterGrid->setColumnStretch(0, 1);
    filterGrid->setColumnStretch(1, 1);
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
    auto *actCsv = exportMenu->addAction(tr("Агрегаты CSV (без ID)…"));
    auto *actJson = exportMenu->addAction(tr("Агрегаты JSON (без ID)…"));
    auto *actHtml = exportMenu->addAction(tr("HTML-пакет (index / runtime / tasks.md)…"));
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

    root->addWidget(mTabs, 1);

    scroll->setWidget(content);
    outer->addWidget(scroll, 1);

    updateBannerStyles();

    connect(mEnableCheck, &QCheckBox::toggled, this, &AiStandaloneQualityWidget::onConfigToggled);
    connect(mRetentionCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::onConfigToggled);
    connect(mBrowseBtn, &QPushButton::clicked, this, &AiStandaloneQualityWidget::onBrowseDirectory);
    connect(mOpenDirBtn, &QPushButton::clicked, this, &AiStandaloneQualityWidget::onOpenDirectory);
    connect(mPurgeBtn, &QPushButton::clicked, this, &AiStandaloneQualityWidget::onPurgeClicked);

    connect(mPeriodCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mBuildCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mOpCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mReasonCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::refreshNow);
    connect(mRefreshBtn, &QPushButton::clicked, this, &AiStandaloneQualityWidget::refreshNow);
    connect(mQuestionCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, &AiStandaloneQualityWidget::updateQuestionAnswer);

    connect(actCsv, &QAction::triggered, this, [this]() {
        onExportRequested(AiStandaloneQualityMonitor::ExportFormat::CsvAggregates);
    });
    connect(actJson, &QAction::triggered, this, [this]() {
        onExportRequested(AiStandaloneQualityMonitor::ExportFormat::JsonAggregates);
    });
    connect(actHtml, &QAction::triggered, this, [this]() {
        onExportRequested(AiStandaloneQualityMonitor::ExportFormat::HtmlBundle);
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
    f.operationClass = mOpCombo ? mOpCombo->currentData().toString().trimmed() : QString();
    f.reason = mReasonCombo ? mReasonCombo->currentData().toString().trimmed() : QString();
    return f;
}

void AiStandaloneQualityWidget::onConfigToggled()
{
    if (!mMonitor || mUpdatingControls) return;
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
        auto *c2 = new QTableWidgetItem(QStringLiteral("%1 / %2").arg(r.operationClass, r.delivery));
        c2->setToolTip(tr("Проверка: %1").arg(r.verificationStatus));
        auto *c3 = new QTableWidgetItem(reasonDisplayRu(r.reason));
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
}
