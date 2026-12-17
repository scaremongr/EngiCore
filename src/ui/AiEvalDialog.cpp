#include "AiEvalDialog.h"
#include "AiPrivacyShield.h"
#include "AiSettingsDialog.h"

#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

namespace {

QString formatSignedDouble(double v, int decimals, const QString &suffix = QString())
{
    return QStringLiteral("%1%2%3")
        .arg(v >= 0.0 ? QStringLiteral("+") : QString())
        .arg(QString::number(v, 'f', decimals))
        .arg(suffix);
}

QString formatDurationSec(qint64 ms)
{
    return QStringLiteral("%1 с").arg(QString::number(ms / 1000.0, 'f', 1));
}

QStringList splitNonEmptyItems(const QString &raw)
{
    QStringList out;
    QString s = raw;
    s.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    s.replace(QLatin1Char(','), QLatin1Char('\n'));
    s.replace(QLatin1Char(';'), QLatin1Char('\n'));
    for (const QString &part : s.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
        const QString trm = part.trimmed();
        if (!trm.isEmpty() && !out.contains(trm)) {
            out.append(trm);
        }
    }
    return out;
}

} // namespace

AiEvalDialog::AiEvalDialog(AiAgentService *service,
                           const AiEvalRunConfig &initialConfig,
                           QWidget *parent,
                           const QList<AiProviderProfile> &availableProfiles,
                           int initialProfileIndex)
    : QDialog(parent)
    , mService(service)
    , mConfig(initialConfig)
    , mAvailableProfiles(availableProfiles)
{
    if (!mService) {
        mService = new AiAgentService(this);
        mOwnService = true;
    }
    if (mAvailableProfiles.isEmpty()) {
        mAvailableProfiles.append(mConfig.profile);
    }
    int selectedProfIdx = -1;
    if (initialProfileIndex >= 0 && initialProfileIndex < mAvailableProfiles.size()) {
        selectedProfIdx = initialProfileIndex;
    } else if (!mConfig.profile.id.isEmpty()) {
        for (int i = 0; i < mAvailableProfiles.size(); ++i) {
            if (mAvailableProfiles[i].id == mConfig.profile.id) {
                selectedProfIdx = i;
                break;
            }
        }
    }
    if (selectedProfIdx < 0) selectedProfIdx = 0;
    mConfig.profile = mAvailableProfiles[selectedProfIdx];

    mEngine = new AiEvalEngine(mService, this);
    connect(mEngine, &AiEvalEngine::caseStarted, this, &AiEvalDialog::onCaseStarted);
    connect(mEngine, &AiEvalEngine::caseStepProgress, this, &AiEvalDialog::onCaseStepProgress);
    connect(mEngine, &AiEvalEngine::caseFinished, this, &AiEvalDialog::onCaseFinished);
    connect(mEngine, &AiEvalEngine::suiteFinished, this, &AiEvalDialog::onSuiteFinished);

    setWindowTitle(tr("Диагностика и бенчмарк модели (AiCore Eval Studio)"));
    resize(1120, 760);

    auto *root = new QVBoxLayout(this);
    root->setSpacing(6);

    // ── Shared Top Configuration Bar ──
    auto *profRow = new QHBoxLayout();
    profRow->setSpacing(6);
    profRow->addWidget(new QLabel(tr("<b>Профиль:</b>"), this));

    mProfileCombo = new QComboBox(this);
    mProfileCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mProfileCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mProfileCombo->setMinimumContentsLength(16);
    for (int i = 0; i < mAvailableProfiles.size(); ++i) {
        const auto &p = mAvailableProfiles[i];
        const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
        const bool ready = AiSettingsDialog::isProfileReadyForChat(p);
        const QString vis = p.supportsVision ? QStringLiteral("👁 ") : QStringLiteral("📝 ");
        const QString modPart = p.model.trimmed().isEmpty() ? QString() : QStringLiteral(" [%1]").arg(p.model.trimmed());
        const QString warnPart = ready ? QString() : tr(" (нет ключа)");
        mProfileCombo->addItem(AiPrivacyShield::tierBadge(tier) + QLatin1Char(' ') + vis + p.displayName + modPart + warnPart, i);
    }
    mProfileCombo->setCurrentIndex(selectedProfIdx);
    profRow->addWidget(mProfileCombo, 1);

    profRow->addWidget(new QLabel(tr("Рассуждения:"), this));
    mReasoningCombo = new QComboBox(this);
    mReasoningCombo->addItem(tr("🧠 Авто"), static_cast<int>(AiReasoningEffort::Auto));
    mReasoningCombo->addItem(tr("🧠 Выкл"), static_cast<int>(AiReasoningEffort::Off));
    mReasoningCombo->addItem(tr("🧠 Низк."), static_cast<int>(AiReasoningEffort::Low));
    mReasoningCombo->addItem(tr("🧠 Средн."), static_cast<int>(AiReasoningEffort::Medium));
    mReasoningCombo->addItem(tr("🧠 Высок."), static_cast<int>(AiReasoningEffort::High));
    mReasoningCombo->setCurrentIndex(qBound(0, static_cast<int>(mConfig.reasoningEffort), mReasoningCombo->count() - 1));
    profRow->addWidget(mReasoningCombo, 0);

    profRow->addWidget(new QLabel(tr("Инструменты:"), this));
    mScopeCombo = new QComboBox(this);
    mScopeCombo->addItem(tr("🤖 Авто"), static_cast<int>(AiToolScope::Auto));
    mScopeCombo->addItem(tr("🧰 Все"), static_cast<int>(AiToolScope::All));
    {
        const int idx = mScopeCombo->findData(static_cast<int>(mConfig.toolScope));
        mScopeCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    profRow->addWidget(mScopeCombo, 0);

    mCompactCheck = new QCheckBox(tr("Компакт-схемы"), this);
    mCompactCheck->setChecked(mConfig.compactTools);
    profRow->addWidget(mCompactCheck);

    profRow->addWidget(new QLabel(tr("Повторов:"), this));
    mRepeatSpin = new QSpinBox(this);
    mRepeatSpin->setRange(1, 5);
    mRepeatSpin->setValue(qBound(1, mConfig.repeatCount, 5));
    mRepeatSpin->setToolTip(tr("Число повторов каждого выбранного кейса (для оценки стабильности и разброса времени)"));
    profRow->addWidget(mRepeatSpin);
    root->addLayout(profRow);

    auto *metaRow = new QHBoxLayout();
    metaRow->setSpacing(8);
    mRunTagEdit = new QLineEdit(this);
    mRunTagEdit->setText(mConfig.runTag);
    mRunTagEdit->setMaximumWidth(250);
    mRunTagEdit->setPlaceholderText(tr("Тег прогона (напр. после OPT01)..."));
    metaRow->addWidget(mRunTagEdit);

    mMarkBaselineCheck = new QCheckBox(tr("⭐ Назначить эталоном"), this);
    mMarkBaselineCheck->setChecked(mConfig.markAsBaseline);
    metaRow->addWidget(mMarkBaselineCheck);

    mHeaderLabel = new QLabel(this);
    mHeaderLabel->setWordWrap(true);
    metaRow->addWidget(mHeaderLabel, 1);
    root->addLayout(metaRow);

    connect(mProfileCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0 && idx < mAvailableProfiles.size()) {
            mConfig.profile = mAvailableProfiles[idx];
            refreshSelectedProfileUi();
        }
    });
    connect(mReasoningCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        mConfig.reasoningEffort = AiLlmClient::reasoningEffortFromInt(mReasoningCombo->currentData().toInt());
        refreshSelectedProfileUi();
    });

    mTabs = new QTabWidget(this);
    root->addWidget(mTabs, 1);

    // =========================================================================
    // TAB 1: Launch & Cases
    // =========================================================================
    auto *tabRun = new QWidget(this);
    auto *runLay = new QVBoxLayout(tabRun);
    runLay->setSpacing(6);

    auto *filterRow = new QHBoxLayout();
    filterRow->setSpacing(6);
    filterRow->addWidget(new QLabel(tr("Бенчмарк:"), tabRun));
    mPresetCombo = new QComboBox(tabRun);
    for (const auto &pr : AiEvalEngine::builtInPresets()) {
        mPresetCombo->addItem(pr.title, pr.id);
        mPresetCombo->setItemData(mPresetCombo->count() - 1, pr.description, Qt::ToolTipRole);
    }
    const int allPresetIdx = mPresetCombo->findData(QStringLiteral("all_builtin"));
    if (allPresetIdx >= 0) mPresetCombo->setCurrentIndex(allPresetIdx);
    filterRow->addWidget(mPresetCombo);

    mCategoryFilterCombo = new QComboBox(tabRun);
    mCategoryFilterCombo->addItem(tr("Все категории"), QString());
    filterRow->addWidget(mCategoryFilterCombo);

    mSearchEdit = new QLineEdit(tabRun);
    mSearchEdit->setClearButtonEnabled(true);
    mSearchEdit->setPlaceholderText(tr("Поиск кейса (ID, название, описание)..."));
    filterRow->addWidget(mSearchEdit, 1);

    mSelectAllBtn = new QPushButton(tr("Выбрать видимые"), tabRun);
    mSelectNoneBtn = new QPushButton(tr("Снять все"), tabRun);
    mNewCustomCaseBtn = new QPushButton(tr("➕ Новый кейс…"), tabRun);
    mDeleteCustomCaseBtn = new QPushButton(tr("🗑 Удалить"), tabRun);
    filterRow->addWidget(mSelectAllBtn);
    filterRow->addWidget(mSelectNoneBtn);
    filterRow->addWidget(mNewCustomCaseBtn);
    filterRow->addWidget(mDeleteCustomCaseBtn);
    runLay->addLayout(filterRow);

    auto *runSplit = new QSplitter(Qt::Vertical, tabRun);

    mTable = new QTableWidget(0, 8, runSplit);
    mTable->setHorizontalHeaderLabels({
        tr("Кейс"), tr("▶"), tr("Категория"), tr("Статус"),
        tr("Проверки"), tr("Шаги / Вызовы"), tr("Скорость / TTFT"), tr("Токены / Цена")
    });
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->verticalHeader()->setVisible(false);
    mTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    mTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Fixed);
    mTable->setColumnWidth(1, 34);
    for (int c = 2; c < 8; ++c) {
        mTable->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    }
    runSplit->addWidget(mTable);

    auto *bottomMonitor = new QWidget(runSplit);
    auto *monLay = new QVBoxLayout(bottomMonitor);
    monLay->setContentsMargins(0, 0, 0, 0);
    monLay->setSpacing(4);
    mProgress = new QProgressBar(bottomMonitor);
    mProgress->setRange(0, 1);
    mProgress->setValue(0);
    monLay->addWidget(mProgress);

    auto *statusKpiRow = new QHBoxLayout();
    mStatusLabel = new QLabel(tr("Готово. Выберите кейсы или нажмите ▶ в строке для одиночного теста."), bottomMonitor);
    mLiveKpiLabel = new QLabel(QString(), bottomMonitor);
    mLiveKpiLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    statusKpiRow->addWidget(mStatusLabel, 1);
    statusKpiRow->addWidget(mLiveKpiLabel, 0);
    monLay->addLayout(statusKpiRow);

    mLogView = new QPlainTextEdit(bottomMonitor);
    mLogView->setReadOnly(true);
    mLogView->setMaximumHeight(165);
    mLogView->setPlaceholderText(tr("Живой журнал шагов, CoT Watchdog, автонормализаций и результатов..."));
    monLay->addWidget(mLogView, 1);
    runSplit->addWidget(bottomMonitor);
    runSplit->setStretchFactor(0, 3);
    runSplit->setStretchFactor(1, 1);
    runLay->addWidget(runSplit, 1);

    auto *btnRow = new QHBoxLayout();
    mStartBtn = new QPushButton(tr("▶ Запустить выбранные"), tabRun);
    mAbBatchBtn = new QPushButton(tr("⚡ A/B пакет…"), tabRun);
    mStopBtn = new QPushButton(tr("⏹ Остановить"), tabRun);
    mOpenReportBtn = new QPushButton(tr("📄 Отчёт (.md)"), tabRun);
    mMatrixBtn = new QPushButton(tr("📊 Матрица A/B"), tabRun);
    mOpenFolderBtn = new QPushButton(tr("📂 Папка отчётов"), tabRun);
    mCopyPathBtn = new QPushButton(tr("📋 Копировать путь"), tabRun);

    btnRow->addWidget(mStartBtn);
    btnRow->addWidget(mAbBatchBtn);
    btnRow->addWidget(mStopBtn);
    btnRow->addSpacing(10);
    btnRow->addWidget(mOpenReportBtn);
    btnRow->addWidget(mMatrixBtn);
    btnRow->addWidget(mOpenFolderBtn);
    btnRow->addWidget(mCopyPathBtn);
    btnRow->addStretch(1);
    runLay->addLayout(btnRow);

    mTabs->addTab(tabRun, tr("▶ Запуск и кейсы"));

    // =========================================================================
    // TAB 2: History & Golden Baseline Comparison
    // =========================================================================
    auto *tabHist = new QWidget(this);
    auto *histLay = new QVBoxLayout(tabHist);
    histLay->setSpacing(6);

    auto *histBar = new QHBoxLayout();
    histBar->setSpacing(6);
    histBar->addWidget(new QLabel(tr("<b>Эталон для сравнения:</b>"), tabHist));
    mBaselineCombo = new QComboBox(tabHist);
    mBaselineCombo->setMinimumWidth(260);
    histBar->addWidget(mBaselineCombo, 1);

    mToggleBaselineBtn = new QPushButton(tr("⭐ Назначить эталоном"), tabHist);
    mRefreshHistoryBtn = new QPushButton(tr("↻ Обновить"), tabHist);
    mImportBaselineBtn = new QPushButton(tr("📥 Импорт эталона…"), tabHist);
    mExportCsvBtn = new QPushButton(tr("📤 Экспорт CSV…"), tabHist);
    mExportCmpMdBtn = new QPushButton(tr("📄 Сравнение (.md)…"), tabHist);
    mInspectRunBtn = new QPushButton(tr("🔍 Открыть в инспекторе"), tabHist);
    histBar->addWidget(mToggleBaselineBtn);
    histBar->addWidget(mRefreshHistoryBtn);
    histBar->addWidget(mImportBaselineBtn);
    histBar->addWidget(mExportCsvBtn);
    histBar->addWidget(mExportCmpMdBtn);
    histBar->addWidget(mInspectRunBtn);
    histLay->addLayout(histBar);

    auto *histSplit = new QSplitter(Qt::Vertical, tabHist);

    mHistoryTable = new QTableWidget(0, 11, histSplit);
    mHistoryTable->setHorizontalHeaderLabels({
        tr("Дата"), tr("Метка / Эталон"), tr("Модель"), tr("Режим"),
        tr("Пройдено"), tr("Качество"), tr("Индекс"),
        tr("Время (LLM/Инстр.)"), tr("Скорость / TTFT"), tr("Токены / Кэш"), tr("Цена")
    });
    mHistoryTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mHistoryTable->setSelectionMode(QAbstractItemView::SingleSelection);
    mHistoryTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mHistoryTable->verticalHeader()->setVisible(false);
    mHistoryTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    for (int c = 0; c < 11; ++c) {
        if (c != 2) mHistoryTable->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    }
    histSplit->addWidget(mHistoryTable);

    auto *cmpBox = new QWidget(histSplit);
    auto *cmpLay = new QVBoxLayout(cmpBox);
    cmpLay->setContentsMargins(0, 0, 0, 0);
    cmpLay->setSpacing(4);
    mCompareSummaryLabel = new QLabel(tr("Выберите прогон выше и эталон для сравнения дельт по общим кейсам."), cmpBox);
    mCompareSummaryLabel->setWordWrap(true);
    cmpLay->addWidget(mCompareSummaryLabel);

    mCompareTable = new QTableWidget(0, 9, cmpBox);
    mCompareTable->setHorizontalHeaderLabels({
        tr("Кейс"), tr("Категория"), tr("Кандидат"), tr("Эталон"),
        tr("Δ Итог"), tr("Время (Кан / Эт)"), tr("Скорость"), tr("Шаги (К/Э)"), tr("Токены (К/Э)")
    });
    mCompareTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mCompareTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mCompareTable->verticalHeader()->setVisible(false);
    mCompareTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int c = 1; c < 9; ++c) {
        mCompareTable->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    }
    cmpLay->addWidget(mCompareTable, 1);
    histSplit->addWidget(cmpBox);
    histSplit->setStretchFactor(0, 3);
    histSplit->setStretchFactor(1, 2);
    histLay->addWidget(histSplit, 1);

    mTabs->addTab(tabHist, tr("📊 История и сравнение"));

    // =========================================================================
    // TAB 3: Run & Trace Inspector
    // =========================================================================
    auto *tabInsp = new QWidget(this);
    auto *inspLay = new QVBoxLayout(tabInsp);
    inspLay->setSpacing(6);

    auto *inspTop = new QHBoxLayout();
    mInspectorHeaderLabel = new QLabel(tr("Запустите прогон или выберите прогон из вкладки «История»."), tabInsp);
    mInspectorHeaderLabel->setWordWrap(true);
    mInspectorOpenMdBtn = new QPushButton(tr("📄 report.md"), tabInsp);
    mInspectorOpenDirBtn = new QPushButton(tr("📂 Папка прогона"), tabInsp);
    inspTop->addWidget(mInspectorHeaderLabel, 1);
    inspTop->addWidget(mInspectorOpenMdBtn);
    inspTop->addWidget(mInspectorOpenDirBtn);
    inspLay->addLayout(inspTop);

    auto *inspHSplit = new QSplitter(Qt::Horizontal, tabInsp);
    mInspectorCaseList = new QListWidget(inspHSplit);
    mInspectorCaseList->setMinimumWidth(260);
    inspHSplit->addWidget(mInspectorCaseList);

    auto *inspVSplit = new QSplitter(Qt::Vertical, inspHSplit);
    mInspectorChecksView = new QPlainTextEdit(inspVSplit);
    mInspectorChecksView->setReadOnly(true);
    mInspectorTraceView = new QPlainTextEdit(inspVSplit);
    mInspectorTraceView->setReadOnly(true);

    auto *artBox = new QWidget(inspVSplit);
    auto *artLay = new QVBoxLayout(artBox);
    artLay->setContentsMargins(0, 0, 0, 0);
    artLay->setSpacing(4);
    auto *artHdr = new QHBoxLayout();
    artHdr->addWidget(new QLabel(tr("<b>Сохранённые артефакты (DWG / PNG / DOCX / XLSX / PDF):</b>"), artBox));
    artHdr->addStretch(1);
    mInspectorOpenArtifactBtn = new QPushButton(tr("Открыть файл"), artBox);
    artHdr->addWidget(mInspectorOpenArtifactBtn);
    artLay->addLayout(artHdr);
    mInspectorArtifactsList = new QListWidget(artBox);
    mInspectorArtifactsList->setMaximumHeight(110);
    artLay->addWidget(mInspectorArtifactsList);

    inspVSplit->addWidget(mInspectorChecksView);
    inspVSplit->addWidget(mInspectorTraceView);
    inspVSplit->addWidget(artBox);
    inspVSplit->setStretchFactor(0, 2);
    inspVSplit->setStretchFactor(1, 3);
    inspVSplit->setStretchFactor(2, 1);

    inspHSplit->addWidget(inspVSplit);
    inspHSplit->setStretchFactor(0, 1);
    inspHSplit->setStretchFactor(1, 3);
    inspLay->addWidget(inspHSplit, 1);

    mTabs->addTab(tabInsp, tr("🔍 Инспектор прогона"));

    auto *footerRow = new QHBoxLayout();
    footerRow->addStretch(1);
    auto *closeBtn = new QPushButton(tr("Закрыть"), this);
    footerRow->addWidget(closeBtn);
    root->addLayout(footerRow);

    // ── Connections ──
    connect(mPresetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        applyPresetById(mPresetCombo->currentData().toString());
    });
    connect(mCategoryFilterCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        applyCaseTableFilters();
    });
    connect(mSearchEdit, &QLineEdit::textChanged, this, [this]() {
        applyCaseTableFilters();
    });
    connect(mSelectAllBtn, &QPushButton::clicked, this, [this]() {
        for (int r = 0; r < mTable->rowCount(); ++r) {
            if (!mTable->isRowHidden(r)) {
                mTable->item(r, 0)->setCheckState(Qt::Checked);
            }
        }
    });
    connect(mSelectNoneBtn, &QPushButton::clicked, this, [this]() {
        for (int r = 0; r < mTable->rowCount(); ++r) {
            mTable->item(r, 0)->setCheckState(Qt::Unchecked);
        }
    });
    connect(mNewCustomCaseBtn, &QPushButton::clicked, this, &AiEvalDialog::onNewCustomCaseClicked);
    connect(mDeleteCustomCaseBtn, &QPushButton::clicked, this, &AiEvalDialog::onDeleteCustomCaseClicked);
    connect(mTable, &QTableWidget::cellDoubleClicked, this, [this](int row, int) {
        if (row < 0 || row >= mTable->rowCount()) return;
        const QString cid = mTable->item(row, 0)->data(Qt::UserRole).toString();
        if (!mLastSuite.cases.isEmpty()) {
            populateInspector(mLastSuite, cid);
            mTabs->setCurrentIndex(2);
        }
    });
    connect(mTable, &QTableWidget::itemSelectionChanged, this, &AiEvalDialog::updateActionButtons);

    connect(mStartBtn, &QPushButton::clicked, this, &AiEvalDialog::onStartClicked);
    connect(mAbBatchBtn, &QPushButton::clicked, this, &AiEvalDialog::onAbBatchClicked);
    connect(mStopBtn, &QPushButton::clicked, this, &AiEvalDialog::onStopClicked);
    connect(mOpenReportBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenReportClicked);
    connect(mMatrixBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenMatrixClicked);
    connect(mOpenFolderBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenFolderClicked);
    connect(mCopyPathBtn, &QPushButton::clicked, this, &AiEvalDialog::onCopyPathClicked);

    connect(mHistoryTable, &QTableWidget::itemSelectionChanged, this, &AiEvalDialog::onHistorySelectionChanged);
    connect(mHistoryTable, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        onInspectSelectedRunClicked();
    });
    connect(mBaselineCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onBaselineComboChanged();
    });
    connect(mToggleBaselineBtn, &QPushButton::clicked, this, &AiEvalDialog::onToggleBaselineClicked);
    connect(mRefreshHistoryBtn, &QPushButton::clicked, this, &AiEvalDialog::reloadHistory);
    connect(mImportBaselineBtn, &QPushButton::clicked, this, &AiEvalDialog::onImportBaselineClicked);
    connect(mExportCsvBtn, &QPushButton::clicked, this, &AiEvalDialog::onExportCsvClicked);
    connect(mExportCmpMdBtn, &QPushButton::clicked, this, &AiEvalDialog::onExportCompareMdClicked);
    connect(mInspectRunBtn, &QPushButton::clicked, this, &AiEvalDialog::onInspectSelectedRunClicked);

    connect(mInspectorCaseList, &QListWidget::currentRowChanged, this, [this](int) {
        onInspectorCaseSelectionChanged();
    });
    connect(mInspectorArtifactsList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *) {
        onOpenSelectedArtifact();
    });
    connect(mInspectorOpenArtifactBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenSelectedArtifact);
    connect(mInspectorOpenMdBtn, &QPushButton::clicked, this, [this]() {
        if (!mInspectedSuite.markdownReportPath.isEmpty()) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(mInspectedSuite.markdownReportPath));
        }
    });
    connect(mInspectorOpenDirBtn, &QPushButton::clicked, this, [this]() {
        const QString d = !mInspectedSuite.runDir.isEmpty() ? mInspectedSuite.runDir : effectiveReportsDir();
        QDesktopServices::openUrl(QUrl::fromLocalFile(d));
    });
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);

    refreshSelectedProfileUi();
    reloadCasesTable();
    reloadHistory();
    updateActionButtons();
}

AiEvalDialog::~AiEvalDialog()
{
    mBatchQueue.clear();
    if (mEngine && mEngine->isRunning()) {
        mEngine->stopSuite();
    }
}

QString AiEvalDialog::effectiveReportsDir() const
{
    return mConfig.outputDir.trimmed().isEmpty()
        ? AiEvalEngine::defaultReportsDir()
        : mConfig.outputDir.trimmed();
}

QString AiEvalDialog::effectiveCustomCasesDir() const
{
    return mConfig.customCasesDir.trimmed().isEmpty()
        ? AiEvalStore::defaultCustomCasesDir()
        : mConfig.customCasesDir.trimmed();
}

void AiEvalDialog::reloadCasesTable()
{
    QSet<QString> previouslyChecked;
    const bool hadRows = (mTable->rowCount() > 0);
    for (int r = 0; r < mTable->rowCount(); ++r) {
        if (mTable->item(r, 0)->checkState() == Qt::Checked) {
            previouslyChecked.insert(mTable->item(r, 0)->data(Qt::UserRole).toString());
        }
    }
    const QSet<QString> initialSelected(mConfig.selectedCaseIds.begin(), mConfig.selectedCaseIds.end());

    mAllCaseSpecs = AiEvalEngine::allAvailableCases(effectiveCustomCasesDir());
    mCaseIdToRow.clear();
    mRowRunButtons.clear();
    mTable->setRowCount(mAllCaseSpecs.size());

    QStringList categories;
    for (int i = 0; i < mAllCaseSpecs.size(); ++i) {
        const auto &cs = mAllCaseSpecs[i];
        mCaseIdToRow.insert(cs.id, i);
        if (!cs.category.isEmpty() && !categories.contains(cs.category)) {
            categories.append(cs.category);
        }

        const QString titleText = cs.isCustom ? (QStringLiteral("[польз.] ") + cs.title) : cs.title;
        auto *titleItem = new QTableWidgetItem(titleText);
        titleItem->setFlags(titleItem->flags() | Qt::ItemIsUserCheckable);
        bool shouldCheck = true;
        if (hadRows) {
            shouldCheck = previouslyChecked.contains(cs.id);
        } else if (!initialSelected.isEmpty()) {
            shouldCheck = initialSelected.contains(cs.id);
        }
        titleItem->setCheckState(shouldCheck ? Qt::Checked : Qt::Unchecked);
        titleItem->setData(Qt::UserRole, cs.id);
        titleItem->setData(Qt::UserRole + 1, cs.isCustom);
        titleItem->setToolTip(QStringLiteral("[%1] %2").arg(cs.id, cs.description));
        mTable->setItem(i, 0, titleItem);

        auto *runOneBtn = new QPushButton(QStringLiteral("▶"), mTable);
        runOneBtn->setFixedSize(28, 22);
        runOneBtn->setToolTip(tr("Запустить только этот кейс (%1)").arg(cs.id));
        const QString cid = cs.id;
        connect(runOneBtn, &QPushButton::clicked, this, [this, cid]() {
            if (!AiSettingsDialog::isProfileReadyForChat(mConfig.profile)) {
                QMessageBox::warning(
                    this,
                    tr("Не задан API-ключ"),
                    tr("Для выбранного облачного профиля «%1» не указан API-ключ.").arg(mConfig.profile.displayName));
                return;
            }
            startSingleCaseById(cid);
        });
        mTable->setCellWidget(i, 1, runOneBtn);
        mRowRunButtons.append(runOneBtn);

        mTable->setItem(i, 2, new QTableWidgetItem(cs.category));
        mTable->setItem(i, 3, new QTableWidgetItem(tr("Ожидает")));
        mTable->setItem(i, 4, new QTableWidgetItem(QStringLiteral("—")));
        mTable->setItem(i, 5, new QTableWidgetItem(QStringLiteral("—")));
        mTable->setItem(i, 6, new QTableWidgetItem(QStringLiteral("—")));
        mTable->setItem(i, 7, new QTableWidgetItem(QStringLiteral("—")));
    }

    std::sort(categories.begin(), categories.end());
    {
        const QSignalBlocker blk(mCategoryFilterCombo);
        const QString prevCat = mCategoryFilterCombo->currentData().toString();
        mCategoryFilterCombo->clear();
        mCategoryFilterCombo->addItem(tr("Все категории"), QString());
        for (const QString &cat : categories) {
            mCategoryFilterCombo->addItem(cat, cat);
        }
        const int idx = mCategoryFilterCombo->findData(prevCat);
        mCategoryFilterCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }

    applyCaseTableFilters();
    updateActionButtons();
}

void AiEvalDialog::applyCaseTableFilters()
{
    const QString cat = mCategoryFilterCombo ? mCategoryFilterCombo->currentData().toString() : QString();
    const QString query = mSearchEdit ? mSearchEdit->text().trimmed().toLower() : QString();

    for (int r = 0; r < mTable->rowCount(); ++r) {
        const auto *it = mTable->item(r, 0);
        const QString cid = it->data(Qt::UserRole).toString().toLower();
        const QString title = it->text().toLower();
        const QString desc = it->toolTip().toLower();
        const QString rowCat = mTable->item(r, 2)->text();

        const bool catOk = cat.isEmpty() || (rowCat == cat);
        const bool qOk = query.isEmpty() || cid.contains(query) || title.contains(query) || desc.contains(query);
        mTable->setRowHidden(r, !(catOk && qOk));
    }
}

void AiEvalDialog::applyPresetById(const QString &presetId)
{
    if (mPresetCombo) {
        const QSignalBlocker blk(mPresetCombo);
        const int idx = mPresetCombo->findData(presetId);
        if (idx >= 0) mPresetCombo->setCurrentIndex(idx);
    }
    QSet<QString> targetIds;
    bool selectAll = (presetId == QLatin1String("all_builtin"));
    if (!selectAll) {
        for (const auto &pr : AiEvalEngine::builtInPresets()) {
            if (pr.id == presetId) {
                if (pr.caseIds.isEmpty()) {
                    selectAll = true;
                } else {
                    targetIds = QSet<QString>(pr.caseIds.begin(), pr.caseIds.end());
                }
                break;
            }
        }
    }
    for (int r = 0; r < mTable->rowCount(); ++r) {
        const QString cid = mTable->item(r, 0)->data(Qt::UserRole).toString();
        mTable->item(r, 0)->setCheckState((selectAll || targetIds.contains(cid)) ? Qt::Checked : Qt::Unchecked);
    }
}

void AiEvalDialog::setSearchFilter(const QString &text)
{
    if (mSearchEdit) {
        mSearchEdit->setText(text);
    } else {
        applyCaseTableFilters();
    }
}

int AiEvalDialog::visibleCaseCount() const
{
    int cnt = 0;
    for (int r = 0; r < mTable->rowCount(); ++r) {
        if (!mTable->isRowHidden(r)) ++cnt;
    }
    return cnt;
}

int AiEvalDialog::checkedCaseCount() const
{
    int cnt = 0;
    for (int r = 0; r < mTable->rowCount(); ++r) {
        if (mTable->item(r, 0)->checkState() == Qt::Checked) ++cnt;
    }
    return cnt;
}

int AiEvalDialog::historyRunCount() const
{
    return mHistoryEntries.size();
}

int AiEvalDialog::comparisonDeltaRowCount() const
{
    return mCompareTable ? mCompareTable->rowCount() : 0;
}

QString AiEvalDialog::comparisonSummaryText() const
{
    return mCompareSummaryLabel ? mCompareSummaryLabel->text() : QString();
}

QString AiEvalDialog::inspectorTraceText() const
{
    return mInspectorTraceView ? mInspectorTraceView->toPlainText() : QString();
}

int AiEvalDialog::pendingBatchCount() const
{
    return mBatchQueue.size();
}

void AiEvalDialog::refreshSelectedProfileUi()
{
    if (!mHeaderLabel) return;
    const auto &p = mConfig.profile;
    const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
    const bool ready = AiSettingsDialog::isProfileReadyForChat(p);
    const QString warnHtml = ready
        ? QString()
        : tr(" <span style='color:#dc2626; font-weight:bold;'>⚠ Не задан API-ключ</span>");
    mHeaderLabel->setText(
        tr("<b>Модель:</b> <code>%1</code> · %2 · %3 · reasoning: <b>%4</b>%5")
            .arg(p.model.trimmed().isEmpty() ? tr("(не указана)") : p.model.toHtmlEscaped(),
                 AiPrivacyShield::tierBadge(tier),
                 p.supportsVision ? tr("👁 Vision") : tr("📝 Текст + OCR"),
                 AiLlmClient::reasoningEffortLabel(mConfig.reasoningEffort).toHtmlEscaped(),
                 warnHtml));
}

void AiEvalDialog::updateActionButtons()
{
    const bool running = (mEngine && mEngine->isRunning()) || !mBatchQueue.isEmpty();
    mStartBtn->setEnabled(!running);
    mAbBatchBtn->setEnabled(!running);
    mStopBtn->setEnabled(running);
    if (mProfileCombo) mProfileCombo->setEnabled(!running);
    if (mReasoningCombo) mReasoningCombo->setEnabled(!running);
    mScopeCombo->setEnabled(!running);
    mCompactCheck->setEnabled(!running);
    if (mRepeatSpin) mRepeatSpin->setEnabled(!running);
    if (mRunTagEdit) mRunTagEdit->setEnabled(!running);
    if (mMarkBaselineCheck) mMarkBaselineCheck->setEnabled(!running);
    if (mPresetCombo) mPresetCombo->setEnabled(!running);
    mSelectAllBtn->setEnabled(!running);
    mSelectNoneBtn->setEnabled(!running);
    if (mNewCustomCaseBtn) mNewCustomCaseBtn->setEnabled(!running);
    for (QPushButton *rb : mRowRunButtons) {
        if (rb) rb->setEnabled(!running);
    }

    bool canDeleteSelectedCustom = false;
    if (!running && mTable && mTable->currentRow() >= 0 && mTable->currentRow() < mTable->rowCount()) {
        canDeleteSelectedCustom = mTable->item(mTable->currentRow(), 0)->data(Qt::UserRole + 1).toBool();
    }
    if (mDeleteCustomCaseBtn) mDeleteCustomCaseBtn->setEnabled(canDeleteSelectedCustom);

    const bool hasReport = !mLastSuite.markdownReportPath.isEmpty() && QFileInfo::exists(mLastSuite.markdownReportPath);
    mOpenReportBtn->setEnabled(!running && hasReport);
    mMatrixBtn->setEnabled(!running);
    mCopyPathBtn->setEnabled(!running && hasReport);
    mOpenFolderBtn->setEnabled(!running);

    const bool hasHistSel = mHistoryTable && mHistoryTable->currentRow() >= 0 &&
                            mHistoryTable->currentRow() < mHistoryEntries.size();
    if (mToggleBaselineBtn) mToggleBaselineBtn->setEnabled(!running && hasHistSel);
    if (mInspectRunBtn) mInspectRunBtn->setEnabled(hasHistSel);
    if (mExportCsvBtn) mExportCsvBtn->setEnabled(!mHistoryEntries.isEmpty());
    if (mExportCmpMdBtn) mExportCmpMdBtn->setEnabled(mHasLastComparison);
    if (mInspectorOpenMdBtn) {
        mInspectorOpenMdBtn->setEnabled(!mInspectedSuite.markdownReportPath.isEmpty() &&
                                        QFileInfo::exists(mInspectedSuite.markdownReportPath));
    }
}

AiEvalRunConfig AiEvalDialog::buildConfigFromUi(const QStringList &selectedIds, const QString &presetId) const
{
    AiEvalRunConfig cfg = mConfig;
    if (mProfileCombo) {
        const int pIdx = mProfileCombo->currentIndex();
        if (pIdx >= 0 && pIdx < mAvailableProfiles.size()) {
            cfg.profile = mAvailableProfiles[pIdx];
        }
    }
    if (mReasoningCombo) {
        cfg.reasoningEffort = AiLlmClient::reasoningEffortFromInt(mReasoningCombo->currentData().toInt());
    }
    if (mScopeCombo) {
        cfg.toolScope = AiAgentService::toolScopeFromInt(mScopeCombo->currentData().toInt());
    }
    if (mCompactCheck) {
        cfg.compactTools = mCompactCheck->isChecked();
    }
    if (mRepeatSpin) {
        cfg.repeatCount = qBound(1, mRepeatSpin->value(), 5);
    }
    if (mRunTagEdit) {
        cfg.runTag = mRunTagEdit->text().trimmed();
    }
    if (mMarkBaselineCheck) {
        cfg.markAsBaseline = mMarkBaselineCheck->isChecked();
        if (cfg.markAsBaseline && cfg.baselineLabel.trimmed().isEmpty()) {
            cfg.baselineLabel = cfg.runTag.isEmpty() ? cfg.profile.model : cfg.runTag;
        }
    }
    cfg.selectedCaseIds = selectedIds;
    cfg.presetId = presetId;
    cfg.outputDir = effectiveReportsDir();
    cfg.customCasesDir = effectiveCustomCasesDir();
    return cfg;
}

void AiEvalDialog::startSingleCaseById(const QString &caseId)
{
    if ((mEngine && mEngine->isRunning()) || !mBatchQueue.isEmpty()) return;
    if (caseId.trimmed().isEmpty()) return;

    const int row = mCaseIdToRow.value(caseId, -1);
    for (int r = 0; r < mTable->rowCount(); ++r) {
        mTable->item(r, 3)->setText(r == row ? tr("В очереди") : tr("—"));
        mTable->item(r, 4)->setText(QStringLiteral("—"));
        mTable->item(r, 5)->setText(QStringLiteral("—"));
        mTable->item(r, 6)->setText(QStringLiteral("—"));
        mTable->item(r, 7)->setText(QStringLiteral("—"));
    }

    const AiEvalRunConfig cfg = buildConfigFromUi({caseId}, QStringLiteral("single"));
    enqueueBatchConfigs({cfg});
}

void AiEvalDialog::onStartClicked()
{
    if (mProfileCombo) {
        const int pIdx = mProfileCombo->currentIndex();
        if (pIdx >= 0 && pIdx < mAvailableProfiles.size()) {
            mConfig.profile = mAvailableProfiles[pIdx];
        }
    }
    if (!AiSettingsDialog::isProfileReadyForChat(mConfig.profile)) {
        QMessageBox::warning(
            this,
            tr("Не задан API-ключ"),
            tr("Для выбранного облачного профиля «%1» не указан API-ключ.\nВыберите другой профиль в списке сверху или укажите ключ в Настройках.")
                .arg(mConfig.profile.displayName));
        return;
    }

    QStringList selected;
    for (int i = 0; i < mTable->rowCount(); ++i) {
        if (mTable->item(i, 0)->checkState() == Qt::Checked) {
            selected.append(mTable->item(i, 0)->data(Qt::UserRole).toString());
            mTable->item(i, 3)->setText(tr("В очереди"));
            mTable->item(i, 4)->setText(QStringLiteral("—"));
            mTable->item(i, 5)->setText(QStringLiteral("—"));
            mTable->item(i, 6)->setText(QStringLiteral("—"));
            mTable->item(i, 7)->setText(QStringLiteral("—"));
        } else {
            mTable->item(i, 3)->setText(tr("Не выбран"));
        }
    }
    if (selected.isEmpty()) {
        QMessageBox::information(this, tr("Нет выбранных кейсов"), tr("Отметьте хотя бы один кейс для запуска диагностики."));
        return;
    }

    const QString prId = mPresetCombo ? mPresetCombo->currentData().toString() : QString();
    enqueueBatchConfigs({buildConfigFromUi(selected, prId)});
}

void AiEvalDialog::onAbBatchClicked()
{
    QStringList selected;
    for (int i = 0; i < mTable->rowCount(); ++i) {
        if (mTable->item(i, 0)->checkState() == Qt::Checked) {
            selected.append(mTable->item(i, 0)->data(Qt::UserRole).toString());
        }
    }
    if (selected.isEmpty()) {
        QMessageBox::information(this, tr("Нет выбранных кейсов"), tr("Отметьте кейсы, которые нужно прогнать в A/B-пакете."));
        return;
    }

    QDialog dlg(this);
    dlg.setWindowTitle(tr("Пакетный A/B прогон (%1 кейсов)").arg(selected.size()));
    dlg.resize(460, 360);
    auto *lay = new QVBoxLayout(&dlg);

    auto *rbReasoning = new QRadioButton(tr("Сравнить режимы рассуждений на текущей модели (%1)").arg(mConfig.profile.model), &dlg);
    auto *rbProfiles = new QRadioButton(tr("Сравнить несколько настроенных профилей моделей"), &dlg);
    rbReasoning->setChecked(true);
    lay->addWidget(rbReasoning);

    auto *rWidget = new QWidget(&dlg);
    auto *rLay = new QHBoxLayout(rWidget);
    rLay->setContentsMargins(20, 0, 0, 6);
    auto *chkOff = new QCheckBox(tr("Выкл (Off)"), rWidget);
    auto *chkLow = new QCheckBox(tr("Низк. (Low)"), rWidget);
    auto *chkMed = new QCheckBox(tr("Средн. (Medium)"), rWidget);
    auto *chkHigh = new QCheckBox(tr("Высок. (High)"), rWidget);
    chkLow->setChecked(true);
    chkMed->setChecked(true);
    rLay->addWidget(chkOff);
    rLay->addWidget(chkLow);
    rLay->addWidget(chkMed);
    rLay->addWidget(chkHigh);
    lay->addWidget(rWidget);

    lay->addWidget(rbProfiles);
    auto *profList = new QListWidget(&dlg);
    profList->setEnabled(false);
    for (int i = 0; i < mAvailableProfiles.size(); ++i) {
        const auto &p = mAvailableProfiles[i];
        const bool ready = AiSettingsDialog::isProfileReadyForChat(p);
        auto *item = new QListWidgetItem(QStringLiteral("%1 [%2]%3")
                                             .arg(p.displayName, p.model, ready ? QString() : tr(" (нет ключа)")),
                                         profList);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(ready ? Qt::Checked : Qt::Unchecked);
        item->setData(Qt::UserRole, i);
    }
    lay->addWidget(profList, 1);

    connect(rbReasoning, &QRadioButton::toggled, &dlg, [rWidget, profList](bool on) {
        rWidget->setEnabled(on);
        profList->setEnabled(!on);
    });

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    btns->button(QDialogButtonBox::Ok)->setText(tr("▶ Запустить A/B пакет"));
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(btns);

    if (dlg.exec() != QDialog::Accepted) return;

    const QString prId = mPresetCombo ? mPresetCombo->currentData().toString() : QString();
    const AiEvalRunConfig baseCfg = buildConfigFromUi(selected, prId);
    QList<AiEvalRunConfig> batch;

    if (rbReasoning->isChecked()) {
        if (!AiSettingsDialog::isProfileReadyForChat(baseCfg.profile)) {
            QMessageBox::warning(this, tr("Не задан API-ключ"), tr("Для выбранного профиля не указан API-ключ."));
            return;
        }
        const QList<QPair<QCheckBox *, AiReasoningEffort>> opts{
            {chkOff, AiReasoningEffort::Off},
            {chkLow, AiReasoningEffort::Low},
            {chkMed, AiReasoningEffort::Medium},
            {chkHigh, AiReasoningEffort::High}
        };
        for (const auto &op : opts) {
            if (op.first->isChecked()) {
                AiEvalRunConfig c = baseCfg;
                c.reasoningEffort = op.second;
                c.markAsBaseline = false;
                c.runTag = QStringLiteral("A/B %1").arg(AiLlmClient::reasoningEffortLabel(op.second));
                batch.append(c);
            }
        }
    } else {
        for (int i = 0; i < profList->count(); ++i) {
            auto *it = profList->item(i);
            if (it->checkState() != Qt::Checked) continue;
            const int idx = it->data(Qt::UserRole).toInt();
            if (idx < 0 || idx >= mAvailableProfiles.size()) continue;
            const auto &p = mAvailableProfiles[idx];
            if (!AiSettingsDialog::isProfileReadyForChat(p)) continue;
            AiEvalRunConfig c = baseCfg;
            c.profile = p;
            c.markAsBaseline = false;
            c.runTag = QStringLiteral("A/B %1").arg(p.displayName);
            batch.append(c);
        }
    }

    if (batch.isEmpty()) {
        QMessageBox::information(this, tr("Пустой A/B пакет"), tr("Выберите хотя бы один вариант или готовый профиль для запуска."));
        return;
    }

    for (int r = 0; r < mTable->rowCount(); ++r) {
        if (mTable->item(r, 0)->checkState() == Qt::Checked) {
            mTable->item(r, 3)->setText(tr("В очереди"));
        }
    }
    enqueueBatchConfigs(batch);
}

void AiEvalDialog::enqueueBatchConfigs(const QList<AiEvalRunConfig> &batch)
{
    if (batch.isEmpty()) return;
    mStopRequested = false;
    mBatchQueue = batch;
    mBatchTotal = batch.size();
    mBatchCompleted = 0;
    mLogView->clear();
    mLogView->appendPlainText(tr("=== Старт пакета: %1 прогон(ов) ===").arg(mBatchTotal));
    startNextBatchItem();
}

void AiEvalDialog::startNextBatchItem()
{
    if (mStopRequested || mBatchQueue.isEmpty()) {
        mBatchQueue.clear();
        updateActionButtons();
        return;
    }
    const AiEvalRunConfig cfg = mBatchQueue.takeFirst();
    mLastSuite = AiEvalSuiteReport{};
    const int totalSteps = qMax(1, cfg.selectedCaseIds.size()) * qMax(1, cfg.repeatCount);
    mProgress->setRange(0, totalSteps);
    mProgress->setValue(0);
    mLiveKpiLabel->clear();

    mLogView->appendPlainText(tr("--- Запуск %1/%2: модель %3 (reasoning=%4, повторов=%5) ---")
                                  .arg(mBatchCompleted + 1).arg(mBatchTotal)
                                  .arg(cfg.profile.model, AiLlmClient::reasoningEffortLabel(cfg.reasoningEffort))
                                  .arg(qMax(1, cfg.repeatCount)));
    mEngine->startSuite(cfg);
    updateActionButtons();
}

void AiEvalDialog::onStopClicked()
{
    mStopRequested = true;
    mBatchQueue.clear();
    mStatusLabel->setText(tr("Остановка диагностики..."));
    mEngine->stopSuite();
    updateActionButtons();
}

void AiEvalDialog::onCaseStarted(int index, int total, const QString &caseId, const QString &title)
{
    const int row = mCaseIdToRow.value(caseId, -1);
    if (row >= 0) {
        mTable->item(row, 3)->setText(tr("⏳ Выполняется..."));
        mTable->selectRow(row);
    }
    mStatusLabel->setText(tr("Кейс %1/%2: %3").arg(index + 1).arg(total).arg(title));
    mLogView->appendPlainText(tr("[%1/%2] Старт: %3").arg(index + 1).arg(total).arg(title));
}

void AiEvalDialog::onCaseStepProgress(int index, const QString &statusLine)
{
    Q_UNUSED(index);
    mStatusLabel->setText(statusLine);
}

void AiEvalDialog::onCaseFinished(int index, const AiEvalCaseReport &rep)
{
    mProgress->setValue(index + 1);
    const int row = mCaseIdToRow.value(rep.caseId, -1);
    const QString statusStr = rep.skipped ? tr("⏭ Пропущен") : (rep.passed ? tr("✅ PASS") : tr("❌ FAIL"));
    if (row >= 0) {
        mTable->item(row, 3)->setText(statusStr);
        mTable->item(row, 4)->setText(QStringLiteral("%1/%2").arg(rep.checksPassed).arg(rep.checksTotal));
        mTable->item(row, 5)->setText(QStringLiteral("%1 ш. / %2 в. (ош:%3, н:%4)")
                                          .arg(rep.stepsCount).arg(rep.toolCallsCount)
                                          .arg(rep.toolErrorsCount).arg(rep.normalizedCallsCount));
        const QString ttftPart = (rep.avgTtftMs >= 0) ? QStringLiteral(" · %1мс").arg(rep.avgTtftMs) : QString();
        mTable->item(row, 6)->setText(QStringLiteral("%1 · %2 т/с%3")
                                          .arg(formatDurationSec(rep.elapsedMs),
                                               QString::number(rep.tokensPerSec, 'f', 1),
                                               ttftPart));
        const QString costPart = (rep.costUsd >= 0.0) ? QStringLiteral(" · $%1").arg(QString::number(rep.costUsd, 'f', 4)) : QString();
        mTable->item(row, 7)->setText(QStringLiteral("%1+%2%3")
                                          .arg(rep.promptTokens).arg(rep.completionTokens).arg(costPart));
    }

    QString line = tr("  → %1 [%2/%3] (%4, LLM %5 / инстр %6, вызовов=%7, ошибок=%8)")
                       .arg(statusStr).arg(rep.checksPassed).arg(rep.checksTotal)
                       .arg(formatDurationSec(rep.elapsedMs),
                            formatDurationSec(rep.llmElapsedMs),
                            formatDurationSec(rep.toolsElapsedMs))
                       .arg(rep.toolCallsCount).arg(rep.toolErrorsCount);
    if (rep.reasoningLoopAborts > 0 || rep.loopBreakerBlocks > 0) {
        line += tr(" · CoT-абортов:%1 LoopBlock:%2").arg(rep.reasoningLoopAborts).arg(rep.loopBreakerBlocks);
    }
    if (!rep.skipOrFatalError.isEmpty()) line += QStringLiteral(" · ") + rep.skipOrFatalError;
    mLogView->appendPlainText(line);
    for (const auto &chk : rep.checks) {
        if (!chk.passed) {
            mLogView->appendPlainText(QStringLiteral("      ❌ %1 (%2)").arg(chk.name, chk.detail));
        }
    }
}

void AiEvalDialog::onSuiteFinished(const AiEvalSuiteReport &suite)
{
    mLastSuite = suite;
    ++mBatchCompleted;

    const int evalCnt = qMax(0, suite.cases.size() - suite.skippedCases);
    const double pct = evalCnt > 0 ? (100.0 * suite.passedCases / evalCnt) : 0.0;
    mStatusLabel->setText(tr("Готово: %1/%2 (%3%) · Индекс: %4/100 · %5")
                              .arg(suite.passedCases).arg(evalCnt)
                              .arg(QString::number(pct, 'f', 1))
                              .arg(QString::number(suite.efficiencyIndex, 'f', 1))
                              .arg(QDir::toNativeSeparators(suite.markdownReportPath)));
    mLiveKpiLabel->setText(tr("Качество: <b>%1%</b> · Индекс: <b>%2</b> · %3 т/с · %4")
                               .arg(QString::number(suite.qualityScorePct, 'f', 1))
                               .arg(QString::number(suite.efficiencyIndex, 'f', 1))
                               .arg(QString::number(suite.avgTokensPerSec, 'f', 1))
                               .arg(formatDurationSec(suite.totalElapsedMs)));
    mLogView->appendPlainText(tr("=== Завершено (%1/%2): пройдено %3/%4 (%5%), качество %6%, индекс %7, время %8 ===")
                                  .arg(mBatchCompleted).arg(qMax(1, mBatchTotal))
                                  .arg(suite.passedCases).arg(evalCnt)
                                  .arg(QString::number(pct, 'f', 1))
                                  .arg(QString::number(suite.qualityScorePct, 'f', 1))
                                  .arg(QString::number(suite.efficiencyIndex, 'f', 1))
                                  .arg(formatDurationSec(suite.totalElapsedMs)));

    reloadHistory();
    populateInspector(suite);

    if (!mStopRequested && !mBatchQueue.isEmpty()) {
        QTimer::singleShot(0, this, &AiEvalDialog::startNextBatchItem);
        return;
    }

    updateActionButtons();
}

void AiEvalDialog::onNewCustomCaseClicked()
{
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Новый пользовательский тест-кейс"));
    dlg.resize(520, 480);
    auto *lay = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout();

    auto *idEdit = new QLineEdit(QStringLiteral("custom_%1").arg(QDateTime::currentDateTime().toString(QStringLiteral("MMdd_HHmmss"))), &dlg);
    auto *titleEdit = new QLineEdit(&dlg);
    titleEdit->setPlaceholderText(tr("Например: Чертёж ножа 1:1 ГОСТ"));
    auto *promptEdit = new QPlainTextEdit(&dlg);
    promptEdit->setPlaceholderText(tr("Промпт задания. Используйте {file0} для ссылки на прикреплённый файл..."));
    promptEdit->setMaximumHeight(95);

    auto *attachRow = new QHBoxLayout();
    auto *attachEdit = new QLineEdit(&dlg);
    attachEdit->setPlaceholderText(tr("Необязательный исходный файл..."));
    auto *browseBtn = new QPushButton(tr("Обзор…"), &dlg);
    connect(browseBtn, &QPushButton::clicked, &dlg, [&dlg, attachEdit]() {
        const QString p = QFileDialog::getOpenFileName(&dlg, tr("Выберите файл для кейса"));
        if (!p.isEmpty()) attachEdit->setText(QDir::toNativeSeparators(p));
    });
    attachRow->addWidget(attachEdit, 1);
    attachRow->addWidget(browseBtn);

    auto *extRow = new QHBoxLayout();
    auto *chkDwg = new QCheckBox(QStringLiteral(".dwg"), &dlg);
    auto *chkDocx = new QCheckBox(QStringLiteral(".docx"), &dlg);
    auto *chkXlsx = new QCheckBox(QStringLiteral(".xlsx"), &dlg);
    auto *chkPdf = new QCheckBox(QStringLiteral(".pdf"), &dlg);
    extRow->addWidget(chkDwg);
    extRow->addWidget(chkDocx);
    extRow->addWidget(chkXlsx);
    extRow->addWidget(chkPdf);
    extRow->addStretch(1);

    auto *minDwgSpin = new QSpinBox(&dlg);
    minDwgSpin->setRange(0, 100);
    auto *maxRebuildSpin = new QSpinBox(&dlg);
    maxRebuildSpin->setRange(0, 10);
    auto *reqSubEdit = new QLineEdit(&dlg);
    reqSubEdit->setPlaceholderText(tr("через запятую, напр.: 240, ГОСТ"));
    auto *forbSubEdit = new QLineEdit(&dlg);
    forbSubEdit->setPlaceholderText(tr("через запятую"));
    auto *reqToolsEdit = new QLineEdit(&dlg);
    reqToolsEdit->setPlaceholderText(tr("напр.: build_dwg_drawing, calculate_engineering"));

    form->addRow(tr("ID кейса:"), idEdit);
    form->addRow(tr("Название:"), titleEdit);
    form->addRow(tr("Задание (промпт):"), promptEdit);
    form->addRow(tr("Вложение:"), attachRow);
    form->addRow(tr("Ожидаемые файлы:"), extRow);
    form->addRow(tr("Мин. DWG quality (0=выкл):"), minDwgSpin);
    form->addRow(tr("Макс. сборок DWG (0=выкл):"), maxRebuildSpin);
    form->addRow(tr("Обязательный текст в ответе:"), reqSubEdit);
    form->addRow(tr("Запрещённый текст:"), forbSubEdit);
    form->addRow(tr("Обязательные инструменты:"), reqToolsEdit);
    lay->addLayout(form);

    auto *btns = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dlg);
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(btns);

    if (dlg.exec() != QDialog::Accepted) return;

    AiEvalCustomCaseSpec cs;
    cs.id = idEdit->text().trimmed();
    cs.title = titleEdit->text().trimmed().isEmpty() ? cs.id : titleEdit->text().trimmed();
    cs.category = QStringLiteral("Пользовательский");
    const QString prTxt = promptEdit->toPlainText().trimmed();
    if (!prTxt.isEmpty()) cs.prompts << prTxt;
    cs.description = prTxt.left(180);
    if (!attachEdit->text().trimmed().isEmpty()) cs.attachFiles << attachEdit->text().trimmed();
    cs.expectDwg = chkDwg->isChecked();
    cs.expectDocx = chkDocx->isChecked();
    cs.expectXlsx = chkXlsx->isChecked();
    cs.expectPdf = chkPdf->isChecked();
    cs.minDwgQualityScore = minDwgSpin->value();
    cs.maxDwgRebuilds = maxRebuildSpin->value();
    cs.requiredAnswerSubstrings = splitNonEmptyItems(reqSubEdit->text());
    cs.forbiddenAnswerSubstrings = splitNonEmptyItems(forbSubEdit->text());
    cs.requiredTools = splitNonEmptyItems(reqToolsEdit->text());

    QString err;
    if (!AiEvalStore::saveCustomCase(cs, effectiveCustomCasesDir(), nullptr, &err)) {
        QMessageBox::warning(this, tr("Ошибка сохранения кейса"), err);
        return;
    }
    reloadCasesTable();
    const int row = mCaseIdToRow.value(cs.id, -1);
    if (row >= 0) {
        mTable->item(row, 0)->setCheckState(Qt::Checked);
        mTable->selectRow(row);
    }
}

void AiEvalDialog::onDeleteCustomCaseClicked()
{
    if (!mTable || mTable->currentRow() < 0) return;
    auto *it = mTable->item(mTable->currentRow(), 0);
    if (!it || !it->data(Qt::UserRole + 1).toBool()) return;

    const QString cid = it->data(Qt::UserRole).toString();
    if (QMessageBox::question(this, tr("Удалить пользовательский кейс?"),
                              tr("Удалить кейс «%1» (%2)?").arg(it->text(), cid)) != QMessageBox::Yes) {
        return;
    }
    AiEvalStore::deleteCustomCase(cid, effectiveCustomCasesDir());
    reloadCasesTable();
}

void AiEvalDialog::reloadHistory()
{
    const QString dir = effectiveReportsDir();
    const QString prevBaseRunId = mBaselineCombo ? mBaselineCombo->currentData().toString() : QString();
    QString prevHistRunId;
    if (mHistoryTable && mHistoryTable->currentRow() >= 0 && mHistoryTable->currentRow() < mHistoryEntries.size()) {
        prevHistRunId = mHistoryEntries[mHistoryTable->currentRow()].runId;
    }

    mHistoryEntries = AiEvalStore::listRuns(dir);

    if (mBaselineCombo) {
        const QSignalBlocker blk(mBaselineCombo);
        mBaselineCombo->clear();
        int firstMarkedIdx = -1;
        for (int i = 0; i < mHistoryEntries.size(); ++i) {
            const auto &e = mHistoryEntries[i];
            const QString tag = e.isBaseline
                ? QStringLiteral("⭐ %1 · %2").arg(e.baselineLabel.isEmpty() ? e.modelName : e.baselineLabel, e.finishedAt.left(16))
                : QStringLiteral("%1 · %2 (%3%)").arg(e.modelName, e.finishedAt.left(16)).arg(QString::number(e.passRatePct, 'f', 0));
            mBaselineCombo->addItem(tag, e.runId);
            if (e.isBaseline && firstMarkedIdx < 0) firstMarkedIdx = i;
        }
        int selBaseIdx = !prevBaseRunId.isEmpty() ? mBaselineCombo->findData(prevBaseRunId) : -1;
        if (selBaseIdx < 0) selBaseIdx = firstMarkedIdx;
        if (selBaseIdx < 0 && mBaselineCombo->count() > 0) selBaseIdx = 0;
        if (selBaseIdx >= 0) mBaselineCombo->setCurrentIndex(selBaseIdx);
    }

    if (mHistoryTable) {
        const QSignalBlocker blk(mHistoryTable);
        mHistoryTable->setRowCount(mHistoryEntries.size());
        int selRow = -1;
        for (int i = 0; i < mHistoryEntries.size(); ++i) {
            const auto &e = mHistoryEntries[i];
            const int evalCnt = qMax(0, e.totalCases - e.skippedCases);
            const QString markStr = e.isBaseline
                ? (QStringLiteral("⭐ ") + (e.baselineLabel.isEmpty() ? tr("Эталон") : e.baselineLabel))
                : (e.runTag.isEmpty() ? QStringLiteral("—") : e.runTag);

            auto *dtItem = new QTableWidgetItem(e.finishedAt.left(19));
            dtItem->setData(Qt::UserRole, e.jsonPath);
            dtItem->setData(Qt::UserRole + 1, e.runId);
            mHistoryTable->setItem(i, 0, dtItem);
            mHistoryTable->setItem(i, 1, new QTableWidgetItem(markStr));
            mHistoryTable->setItem(i, 2, new QTableWidgetItem(e.modelName));
            mHistoryTable->setItem(i, 3, new QTableWidgetItem(QStringLiteral("%1/%2/%3")
                                                                 .arg(e.toolScope,
                                                                      e.compactTools ? QStringLiteral("cmp") : QStringLiteral("full"),
                                                                      e.reasoningEffort)));
            mHistoryTable->setItem(i, 4, new QTableWidgetItem(QStringLiteral("%1/%2 (%3%)")
                                                                 .arg(e.passedCases).arg(evalCnt)
                                                                 .arg(QString::number(e.passRatePct, 'f', 1))));
            mHistoryTable->setItem(i, 5, new QTableWidgetItem(QStringLiteral("%1%").arg(QString::number(e.qualityScorePct, 'f', 1))));
            mHistoryTable->setItem(i, 6, new QTableWidgetItem(QString::number(e.efficiencyIndex, 'f', 1)));
            mHistoryTable->setItem(i, 7, new QTableWidgetItem(QStringLiteral("%1 (%2/%3)")
                                                                 .arg(formatDurationSec(e.totalElapsedMs),
                                                                      formatDurationSec(e.totalLlmElapsedMs),
                                                                      formatDurationSec(e.totalToolsElapsedMs))));
            mHistoryTable->setItem(i, 8, new QTableWidgetItem(QStringLiteral("%1 т/с · %2")
                                                                 .arg(QString::number(e.avgTokensPerSec, 'f', 1),
                                                                      e.avgTtftMs >= 0 ? QStringLiteral("%1мс").arg(e.avgTtftMs) : QStringLiteral("—"))));
            const double cachePct = (e.totalPromptTokens > 0) ? (100.0 * e.totalCachedTokens / e.totalPromptTokens) : 0.0;
            mHistoryTable->setItem(i, 9, new QTableWidgetItem(QStringLiteral("%1+%2 (к:%3%)")
                                                                 .arg(e.totalPromptTokens).arg(e.totalCompletionTokens)
                                                                 .arg(QString::number(cachePct, 'f', 0))));
            mHistoryTable->setItem(i, 10, new QTableWidgetItem(e.totalCostUsd >= 0.0
                                                                  ? QStringLiteral("$%1").arg(QString::number(e.totalCostUsd, 'f', 4))
                                                                  : QStringLiteral("—")));

            if (!prevHistRunId.isEmpty() && e.runId == prevHistRunId) selRow = i;
        }
        if (selRow < 0 && mHistoryTable->rowCount() > 0) selRow = 0;
        if (selRow >= 0) mHistoryTable->selectRow(selRow);
    }

    refreshComparisonView();
    updateActionButtons();
}

bool AiEvalDialog::selectBaselineByRunId(const QString &runId)
{
    if (!mBaselineCombo) return false;
    const int idx = mBaselineCombo->findData(runId);
    if (idx < 0) return false;
    mBaselineCombo->setCurrentIndex(idx);
    refreshComparisonView();
    return true;
}

void AiEvalDialog::onHistorySelectionChanged()
{
    refreshComparisonView();
    updateActionButtons();
}

void AiEvalDialog::onBaselineComboChanged()
{
    refreshComparisonView();
}

void AiEvalDialog::refreshComparisonView()
{
    mHasLastComparison = false;
    mLastComparison = AiEvalBaselineComparison{};
    if (!mCompareTable || !mCompareSummaryLabel) return;
    mCompareTable->setRowCount(0);

    if (!mHistoryTable || mHistoryTable->currentRow() < 0 || mHistoryTable->currentRow() >= mHistoryEntries.size()) {
        mCompareSummaryLabel->setText(tr("Нет выбранного прогона для сравнения."));
        updateActionButtons();
        return;
    }
    const int baseIdx = mBaselineCombo ? mBaselineCombo->currentIndex() : -1;
    if (baseIdx < 0 || baseIdx >= mHistoryEntries.size()) {
        mCompareSummaryLabel->setText(tr("Выберите эталонный прогон в списке выше."));
        updateActionButtons();
        return;
    }

    const auto &candEntry = mHistoryEntries[mHistoryTable->currentRow()];
    const auto &baseEntry = mHistoryEntries[baseIdx];
    if (mToggleBaselineBtn) {
        mToggleBaselineBtn->setText(candEntry.isBaseline ? tr("☆ Снять эталон") : tr("⭐ Назначить эталоном"));
    }

    AiEvalSuiteReport candRep, baseRep;
    QString err;
    if (!AiEvalStore::loadRun(candEntry.jsonPath, candRep, &err) ||
        !AiEvalStore::loadRun(baseEntry.jsonPath, baseRep, &err)) {
        mCompareSummaryLabel->setText(tr("Ошибка загрузки отчёта: %1").arg(err));
        updateActionButtons();
        return;
    }

    mLastComparison = AiEvalStore::compareAgainstBaseline(candRep, baseRep);
    mHasLastComparison = true;

    mCompareSummaryLabel->setText(
        tr("<b>Сравнение:</b> <code>%1</code> vs ⭐ <b>%2</b> · Общих кейсов: <b>%3</b> · "
           "Pass Δ: <b>%4</b> · Качество Δ: <b>%5</b> · Индекс Δ: <b>%6</b> · Скорость: <b>%7×</b> · "
           "Улучшений: <b>+%8</b> · Регрессий: <b>-%9</b>")
            .arg(mLastComparison.candidateModel.toHtmlEscaped(),
                 mLastComparison.baselineLabel.toHtmlEscaped())
            .arg(mLastComparison.commonCasesCount)
            .arg(formatSignedDouble(mLastComparison.deltaPassRatePct, 1, QStringLiteral("%")),
                 formatSignedDouble(mLastComparison.deltaQualityPct, 1, QStringLiteral("%")),
                 formatSignedDouble(mLastComparison.deltaEfficiencyIndex, 1),
                 QString::number(mLastComparison.speedRatioVsBaseline, 'f', 2))
            .arg(mLastComparison.improvementsCount)
            .arg(mLastComparison.regressionsCount));

    mCompareTable->setRowCount(mLastComparison.caseDeltas.size());
    for (int i = 0; i < mLastComparison.caseDeltas.size(); ++i) {
        const auto &d = mLastComparison.caseDeltas[i];
        const QString deltaStr = d.isRegression
            ? tr("🔻 РЕГРЕСС")
            : (d.isImprovement ? tr("🔺 УЛУЧШ.") : (d.candidatePassed ? tr("✅ ОК") : tr("❌ FAIL")));

        mCompareTable->setItem(i, 0, new QTableWidgetItem(d.title.isEmpty() ? d.caseId : d.title));
        mCompareTable->setItem(i, 1, new QTableWidgetItem(d.category));
        mCompareTable->setItem(i, 2, new QTableWidgetItem(QStringLiteral("%1 (%2%)")
                                                              .arg(d.candidatePassed ? tr("PASS") : tr("FAIL"))
                                                              .arg(QString::number(d.candidateCheckPct, 'f', 0))));
        mCompareTable->setItem(i, 3, new QTableWidgetItem(QStringLiteral("%1 (%2%)")
                                                              .arg(d.baselinePassed ? tr("PASS") : tr("FAIL"))
                                                              .arg(QString::number(d.baselineCheckPct, 'f', 0))));
        mCompareTable->setItem(i, 4, new QTableWidgetItem(deltaStr));
        mCompareTable->setItem(i, 5, new QTableWidgetItem(QStringLiteral("%1 / %2")
                                                              .arg(formatDurationSec(d.candidateElapsedMs),
                                                                   formatDurationSec(d.baselineElapsedMs))));
        mCompareTable->setItem(i, 6, new QTableWidgetItem(d.speedRatio > 0.0
                                                              ? QStringLiteral("%1×").arg(QString::number(d.speedRatio, 'f', 2))
                                                              : QStringLiteral("—")));
        mCompareTable->setItem(i, 7, new QTableWidgetItem(QStringLiteral("%1 / %2").arg(d.candidateSteps).arg(d.baselineSteps)));
        mCompareTable->setItem(i, 8, new QTableWidgetItem(QStringLiteral("%1 / %2").arg(d.candidateTokens).arg(d.baselineTokens)));
    }
    updateActionButtons();
}

void AiEvalDialog::onToggleBaselineClicked()
{
    if (!mHistoryTable || mHistoryTable->currentRow() < 0 || mHistoryTable->currentRow() >= mHistoryEntries.size()) return;
    const auto &e = mHistoryEntries[mHistoryTable->currentRow()];
    const bool newFlag = !e.isBaseline;
    QString label = e.baselineLabel;
    if (newFlag) {
        bool ok = false;
        label = QInputDialog::getText(
            this,
            tr("Название эталона"),
            tr("Метка для эталонного прогона (например, «Antigravity эталон» или «GPT эталон»):"),
            QLineEdit::Normal,
            e.baselineLabel.isEmpty() ? e.modelName : e.baselineLabel,
            &ok).trimmed();
        if (!ok) return;
        if (label.isEmpty()) label = e.modelName;
    }

    QString err;
    if (!AiEvalStore::setRunBaseline(e.jsonPath, newFlag, label, &err)) {
        QMessageBox::warning(this, tr("Ошибка обновления эталона"), err);
        return;
    }
    reloadHistory();
}

void AiEvalDialog::onImportBaselineClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Импортировать JSON-отчёт как эталон"), effectiveReportsDir(), tr("JSON отчёты (*.json)"));
    if (path.isEmpty()) return;

    AiEvalSuiteReport rep;
    QString err;
    if (!AiEvalStore::loadRun(path, rep, &err)) {
        QMessageBox::warning(this, tr("Ошибка чтения отчёта"), err);
        return;
    }
    bool ok = false;
    const QString label = QInputDialog::getText(
        this,
        tr("Метка эталона"),
        tr("Укажите понятную метку для импортируемого эталона:"),
        QLineEdit::Normal,
        rep.baselineLabel.isEmpty() ? rep.modelName : rep.baselineLabel,
        &ok).trimmed();
    if (!ok) return;
    rep.isBaseline = true;
    rep.baselineLabel = label.isEmpty() ? rep.modelName : label;
    if (!AiEvalStore::saveRun(rep, effectiveReportsDir(), &err)) {
        QMessageBox::warning(this, tr("Ошибка импорта эталона"), err);
        return;
    }
    reloadHistory();
}

void AiEvalDialog::onExportCsvClicked()
{
    if (mHistoryEntries.isEmpty()) return;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Экспорт истории прогонов в CSV"),
        QDir(effectiveReportsDir()).filePath(QStringLiteral("eval_history.csv")),
        tr("CSV файлы (*.csv)"));
    if (path.isEmpty()) return;

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("Ошибка записи"), tr("Не удалось открыть файл %1").arg(path));
        return;
    }
    f.write(AiEvalStore::exportRunsCsv(mHistoryEntries).toUtf8());
}

void AiEvalDialog::onExportCompareMdClicked()
{
    if (!mHasLastComparison) return;
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Сохранить сравнение с эталоном (.md)"),
        QDir(effectiveReportsDir()).filePath(QStringLiteral("baseline_comparison.md")),
        tr("Markdown (*.md)"));
    if (path.isEmpty()) return;

    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("Ошибка записи"), tr("Не удалось открыть файл %1").arg(path));
        return;
    }
    f.write(AiEvalStore::renderBaselineComparisonMarkdown(mLastComparison).toUtf8());
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void AiEvalDialog::onInspectSelectedRunClicked()
{
    if (!mHistoryTable || mHistoryTable->currentRow() < 0 || mHistoryTable->currentRow() >= mHistoryEntries.size()) return;
    const QString jsonPath = mHistoryEntries[mHistoryTable->currentRow()].jsonPath;
    if (inspectRunByJsonPath(jsonPath) && mTabs) {
        mTabs->setCurrentIndex(2);
    }
}

bool AiEvalDialog::inspectRunByJsonPath(const QString &jsonPath)
{
    AiEvalSuiteReport rep;
    QString err;
    if (!AiEvalStore::loadRun(jsonPath, rep, &err)) {
        return false;
    }
    populateInspector(rep);
    return true;
}

void AiEvalDialog::populateInspector(const AiEvalSuiteReport &suite, const QString &selectCaseId)
{
    mInspectedSuite = suite;
    if (!mInspectorHeaderLabel || !mInspectorCaseList) return;

    const int evalCnt = qMax(0, suite.cases.size() - suite.skippedCases);
    const double passPct = evalCnt > 0 ? (100.0 * suite.passedCases / evalCnt) : 0.0;
    const QString baseBadge = suite.isBaseline
        ? QStringLiteral(" · ⭐ <b>%1</b>").arg((suite.baselineLabel.isEmpty() ? suite.modelName : suite.baselineLabel).toHtmlEscaped())
        : QString();
    mInspectorHeaderLabel->setText(
        tr("<b>Прогон:</b> <code>%1</code> · Модель: <code>%2</code>%3 · Пройдено: <b>%4/%5 (%6%)</b> · Качество: <b>%7%</b> · Индекс: <b>%8</b>")
            .arg(suite.runId.toHtmlEscaped(), suite.modelName.toHtmlEscaped(), baseBadge)
            .arg(suite.passedCases).arg(evalCnt)
            .arg(QString::number(passPct, 'f', 1),
                 QString::number(suite.qualityScorePct, 'f', 1),
                 QString::number(suite.efficiencyIndex, 'f', 1)));

    const QSignalBlocker blk(mInspectorCaseList);
    mInspectorCaseList->clear();
    int selectRow = -1;
    for (int i = 0; i < suite.cases.size(); ++i) {
        const auto &c = suite.cases[i];
        const QString icon = c.skipped ? QStringLiteral("⏭") : (c.passed ? QStringLiteral("✅") : QStringLiteral("❌"));
        const QString repTag = (c.repeatTotal > 1) ? QStringLiteral(" #%1").arg(c.repeatIndex) : QString();
        const QString txt = QStringLiteral("%1 %2%3 [%4/%5 · %6]")
            .arg(icon, c.title.isEmpty() ? c.caseId : c.title, repTag)
            .arg(c.checksPassed).arg(c.checksTotal)
            .arg(formatDurationSec(c.elapsedMs));
        auto *item = new QListWidgetItem(txt, mInspectorCaseList);
        item->setData(Qt::UserRole, i);
        if (!selectCaseId.isEmpty() && c.caseId == selectCaseId && selectRow < 0) {
            selectRow = i;
        }
    }
    if (selectRow < 0 && mInspectorCaseList->count() > 0) selectRow = 0;
    if (selectRow >= 0) mInspectorCaseList->setCurrentRow(selectRow);
    onInspectorCaseSelectionChanged();
    updateActionButtons();
}

void AiEvalDialog::onInspectorCaseSelectionChanged()
{
    if (!mInspectorChecksView || !mInspectorTraceView || !mInspectorArtifactsList) return;
    mInspectorChecksView->clear();
    mInspectorTraceView->clear();
    mInspectorArtifactsList->clear();

    if (!mInspectorCaseList || !mInspectorCaseList->currentItem()) return;
    const int idx = mInspectorCaseList->currentItem()->data(Qt::UserRole).toInt();
    if (idx < 0 || idx >= mInspectedSuite.cases.size()) return;
    const auto &c = mInspectedSuite.cases[idx];

    QStringList chkLines;
    chkLines << QStringLiteral("%1 (%2) — %3 | %4/%5 проверок")
                    .arg(c.title, c.caseId,
                         c.skipped ? QStringLiteral("SKIP") : (c.passed ? QStringLiteral("PASS") : QStringLiteral("FAIL")))
                    .arg(c.checksPassed).arg(c.checksTotal);
    chkLines << QStringLiteral("Время: %1 (LLM: %2, Инструменты: %3) | TTFT: %4 | Скорость: %5 т/с")
                    .arg(formatDurationSec(c.elapsedMs),
                         formatDurationSec(c.llmElapsedMs),
                         formatDurationSec(c.toolsElapsedMs),
                         c.avgTtftMs >= 0 ? QStringLiteral("%1 мс").arg(c.avgTtftMs) : QStringLiteral("—"),
                         QString::number(c.tokensPerSec, 'f', 1));
    chkLines << QStringLiteral("Токены: in=%1 (cached=%2) / out=%3 | Рассуждения: %4 симв. | CoT-абортов=%5 | LoopBlock=%6 | DWG=%7 (кол:%8, сборок:%9)")
                    .arg(c.promptTokens).arg(c.cachedTokens).arg(c.completionTokens)
                    .arg(c.reasoningChars).arg(c.reasoningLoopAborts).arg(c.loopBreakerBlocks)
                    .arg(c.dwgQualityScore).arg(c.dwgPaperCollisions).arg(c.dwgRebuildCount);
    if (!c.skipOrFatalError.isEmpty()) {
        chkLines << QStringLiteral("Ошибка/причина: %1").arg(c.skipOrFatalError);
    }
    chkLines << QString();
    for (const auto &chk : c.checks) {
        chkLines << QStringLiteral("%1 %2 — %3")
                        .arg(chk.passed ? QStringLiteral("✅") : QStringLiteral("❌"), chk.name, chk.detail);
    }
    mInspectorChecksView->setPlainText(chkLines.join(QLatin1Char('\n')));

    QStringList trLines;
    if (!c.llmTrace.isEmpty()) {
        trLines << QStringLiteral("=== Шаги LLM (%1) ===").arg(c.llmTrace.size());
        for (const auto &lt : c.llmTrace) {
            trLines << QStringLiteral("[Ход %1 / Шаг %2] %3 · latency=%4 мс · TTFT=%5 мс · tok=%6/%7 (cache=%8) · tools=%9%10")
                           .arg(lt.turnIndex).arg(lt.stepIndex)
                           .arg(lt.ok ? QStringLiteral("OK") : QStringLiteral("ERR"))
                           .arg(lt.latencyMs).arg(lt.ttftMs)
                           .arg(lt.promptTokens).arg(lt.completionTokens).arg(lt.cachedTokens)
                           .arg(lt.toolCallsReturned)
                           .arg(lt.reasoningLoopAborted ? QStringLiteral(" · CoT-ABORT: %1").arg(lt.loopAbortReason) : QString());
            if (!lt.reasoningSnippet.trimmed().isEmpty()) {
                trLines << QStringLiteral("  [Thinking %1 симв.]: %2").arg(lt.reasoningChars).arg(lt.reasoningSnippet.trimmed());
            }
            if (!lt.errorText.isEmpty()) {
                trLines << QStringLiteral("  [Ошибка]: %1").arg(lt.errorText);
            }
        }
        trLines << QString();
    }
    trLines << QStringLiteral("=== Вызовы инструментов (%1) ===").arg(c.trace.size());
    for (const auto &t : c.trace) {
        const QString argsCompact = QString::fromUtf8(QJsonDocument(t.rawArgs).toJson(QJsonDocument::Compact));
        const QString norm = t.normalizationNotes.isEmpty()
            ? QString()
            : QStringLiteral(" [нормализовано: %1]").arg(t.normalizationNotes.join(QStringLiteral(", ")));
        trLines << QStringLiteral("[Ход %1 / Шаг %2] %3(%4)%5 → %6 (%7 мс)")
                       .arg(t.turnIndex).arg(t.stepIndex)
                       .arg(t.toolName, argsCompact, norm, t.ok ? QStringLiteral("OK") : QStringLiteral("ERR"))
                       .arg(t.elapsedMs);
        trLines << QStringLiteral("  → %1").arg((t.ok ? t.resultSummary : t.errorText).left(420));
    }
    if (!c.finalAnswer.isEmpty()) {
        trLines << QString() << QStringLiteral("=== Финальный ответ модели ===") << c.finalAnswer;
    }
    mInspectorTraceView->setPlainText(trLines.join(QLatin1Char('\n')));

    for (const QString &ap : c.generatedArtifacts) {
        auto *item = new QListWidgetItem(QDir::toNativeSeparators(ap), mInspectorArtifactsList);
        item->setData(Qt::UserRole, ap);
    }
}

void AiEvalDialog::onOpenSelectedArtifact()
{
    if (!mInspectorArtifactsList || !mInspectorArtifactsList->currentItem()) return;
    const QString p = mInspectorArtifactsList->currentItem()->data(Qt::UserRole).toString();
    if (!p.isEmpty() && QFileInfo::exists(p)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(p));
    }
}

void AiEvalDialog::onOpenReportClicked()
{
    if (!mLastSuite.markdownReportPath.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(mLastSuite.markdownReportPath));
    }
}

void AiEvalDialog::onOpenMatrixClicked()
{
    const QString dir = effectiveReportsDir();
    QString mdPath;
    if (AiEvalEngine::generateComparisonMatrix(dir, &mdPath, nullptr) && !mdPath.isEmpty()) {
        mStatusLabel->setText(tr("A/B-матрица обновлена: %1").arg(QDir::toNativeSeparators(mdPath)));
        QDesktopServices::openUrl(QUrl::fromLocalFile(mdPath));
    } else {
        QMessageBox::information(this, tr("Нет данных для A/B-матрицы"),
                                 tr("В папке отчётов (%1) пока нет сохранённых прогонов.")
                                     .arg(QDir::toNativeSeparators(dir)));
    }
}

void AiEvalDialog::onOpenFolderClicked()
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(effectiveReportsDir()));
}

void AiEvalDialog::onCopyPathClicked()
{
    if (!mLastSuite.markdownReportPath.isEmpty()) {
        QApplication::clipboard()->setText(QDir::toNativeSeparators(mLastSuite.markdownReportPath));
        mStatusLabel->setText(tr("Путь к отчёту скопирован в буфер обмена."));
    }
}
