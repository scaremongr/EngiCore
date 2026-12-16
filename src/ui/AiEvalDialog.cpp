#include "AiEvalDialog.h"
#include "AiPrivacyShield.h"
#include "AiSettingsDialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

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

    setWindowTitle(tr("Диагностика и автотест модели (VProject AI Eval)"));
    resize(940, 700);

    auto *root = new QVBoxLayout(this);
    root->setSpacing(6);

    // ── Profile & Reasoning selector row (allows testing ANY configured profile directly without reopening Settings!) ──
    auto *profRow = new QHBoxLayout();
    profRow->setSpacing(6);
    profRow->addWidget(new QLabel(tr("<b>Профиль для теста:</b>"), this));

    mProfileCombo = new QComboBox(this);
    mProfileCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mProfileCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mProfileCombo->setMinimumContentsLength(16);
    for (int i = 0; i < mAvailableProfiles.size(); ++i) {
        const auto &p = mAvailableProfiles[i];
        const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
        const bool ready = AiSettingsDialog::isProfileReadyForChat(p);
        const QString vis = p.supportsVision ? QStringLiteral("👁 ") : QStringLiteral("📝 ");
        const QString modPart = p.model.trimmed().isEmpty() ? QString() : QStringLiteral("  [%1]").arg(p.model.trimmed());
        const QString warnPart = ready ? QString() : tr("  (нет API-ключа)");
        const QString lbl = AiPrivacyShield::tierBadge(tier) + QLatin1Char(' ') + vis + p.displayName + modPart + warnPart;
        mProfileCombo->addItem(lbl, i);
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
    root->addLayout(profRow);

    mHeaderLabel = new QLabel(this);
    mHeaderLabel->setWordWrap(true);
    root->addWidget(mHeaderLabel);
    refreshSelectedProfileUi();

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

    auto *optRow = new QHBoxLayout();
    optRow->addWidget(new QLabel(tr("Набор инструментов:"), this));
    mScopeCombo = new QComboBox(this);
    mScopeCombo->addItem(tr("🤖 Авто (умный подбор с догрузкой групп)"), static_cast<int>(AiToolScope::Auto));
    mScopeCombo->addItem(tr("🧰 Все инструменты сразу"), static_cast<int>(AiToolScope::All));
    mScopeCombo->setToolTip(tr(
        "• Авто — стартует с базовых инструментов + нужной группы по файлам/запросу и сам догружает новые группы по ходу диалога (экономит 3–5× токенов).\n"
        "• Все — передаёт сразу полный каталог инструментов на каждом шаге (больше токенов, без догрузки)."));
    {
        const int idx = mScopeCombo->findData(static_cast<int>(mConfig.toolScope));
        mScopeCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    optRow->addWidget(mScopeCombo);

    mCompactCheck = new QCheckBox(tr("Компактные схемы (Эконом-режим)"), this);
    mCompactCheck->setChecked(mConfig.compactTools);
    optRow->addWidget(mCompactCheck);

    optRow->addStretch(1);
    mSelectAllBtn = new QPushButton(tr("Выбрать все"), this);
    mSelectDwgBtn = new QPushButton(tr("Только DWG"), this);
    mSelectDwgBtn->setToolTip(tr("Выбрать только кейсы проверки чертёжного CAD/BIM-ядра AiDwgCore"));
    mSelectVProjBtn = new QPushButton(tr("VProject / Safety"), this);
    mSelectVProjBtn->setToolTip(tr("Выбрать кейсы терминологии VProject, ГИПа, Web/NDA, RAG/OCR и безопасности"));
    mSelectNoneBtn = new QPushButton(tr("Снять все"), this);
    optRow->addWidget(mSelectAllBtn);
    optRow->addWidget(mSelectDwgBtn);
    optRow->addWidget(mSelectVProjBtn);
    optRow->addWidget(mSelectNoneBtn);
    root->addLayout(optRow);

    auto *modeHintLabel = new QLabel(this);
    modeHintLabel->setWordWrap(true);
    auto refreshModeHint = [this, modeHintLabel]() {
        const AiToolScope sc = AiAgentService::toolScopeFromInt(mScopeCombo->currentData().toInt());
        const bool compact = mCompactCheck->isChecked();
        if (sc == AiToolScope::Auto && compact) {
            modeHintLabel->setText(tr("<span style='color:#15803d;'>✓ Оптимальный режим: умный подбор групп инструментов («Авто») + компактные схемы "
                                      "(в 3–5× меньше входных токенов и выше точность на средних/локальных моделях).</span>"));
        } else {
            modeHintLabel->setText(tr("<span style='color:#b45309;'>💡 Совет: для средних/быстрых и локальных моделей рекомендуется режим "
                                      "<b>«Авто» + «Компактные схемы»</b> — это экономит 3–5× входных токенов и снижает риск ошибок в параметрах.</span>"));
        }
    };
    refreshModeHint();
    connect(mScopeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, refreshModeHint);
    connect(mCompactCheck, &QCheckBox::toggled, this, refreshModeHint);
    root->addWidget(modeHintLabel);

    const QList<AiEvalCaseSpec> cases = AiEvalEngine::builtInCases();
    mTable = new QTableWidget(cases.size(), 6, this);
    mTable->setHorizontalHeaderLabels({
        tr("Кейс"), tr("Категория"), tr("Статус"), tr("Проверки"), tr("Шаги / Вызовы"), tr("Время / Токены")
    });
    mTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mTable->verticalHeader()->setVisible(false);
    mTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int c = 1; c < 6; ++c) {
        mTable->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    }

    for (int i = 0; i < cases.size(); ++i) {
        const auto &cs = cases[i];
        mCaseIdToRow.insert(cs.id, i);
        auto *titleItem = new QTableWidgetItem(cs.title);
        titleItem->setFlags(titleItem->flags() | Qt::ItemIsUserCheckable);
        titleItem->setCheckState(Qt::Checked);
        titleItem->setData(Qt::UserRole, cs.id);
        titleItem->setToolTip(cs.description);
        mTable->setItem(i, 0, titleItem);
        mTable->setItem(i, 1, new QTableWidgetItem(cs.category));
        mTable->setItem(i, 2, new QTableWidgetItem(tr("Ожидает")));
        mTable->setItem(i, 3, new QTableWidgetItem(QStringLiteral("—")));
        mTable->setItem(i, 4, new QTableWidgetItem(QStringLiteral("—")));
        mTable->setItem(i, 5, new QTableWidgetItem(QStringLiteral("—")));
    }
    root->addWidget(mTable, 2);

    mProgress = new QProgressBar(this);
    mProgress->setRange(0, qMax(1, cases.size()));
    mProgress->setValue(0);
    root->addWidget(mProgress);

    mStatusLabel = new QLabel(tr("Готово к запуску. Выберите кейсы и нажмите «Запустить диагностику»."), this);
    root->addWidget(mStatusLabel);

    mLogView = new QPlainTextEdit(this);
    mLogView->setReadOnly(true);
    mLogView->setMaximumHeight(180);
    mLogView->setPlaceholderText(tr("Здесь отображается живой журнал шагов, ошибок, автонормализаций и итоговый путь к .md отчёту..."));
    root->addWidget(mLogView, 1);

    auto *btnRow = new QHBoxLayout();
    mStartBtn = new QPushButton(tr("▶ Запустить диагностику"), this);
    mStopBtn = new QPushButton(tr("⏹ Остановить"), this);
    mOpenReportBtn = new QPushButton(tr("📄 Открыть отчёт (.md)"), this);
    mMatrixBtn = new QPushButton(tr("📊 Матрица A/B"), this);
    mMatrixBtn->setToolTip(tr("Собрать и открыть сводную A/B-таблицу сравнения всех прогонов из папки отчётов"));
    mOpenFolderBtn = new QPushButton(tr("📂 Папка отчётов"), this);
    mCopyPathBtn = new QPushButton(tr("📋 Копировать путь"), this);
    auto *closeBtn = new QPushButton(tr("Закрыть"), this);

    btnRow->addWidget(mStartBtn);
    btnRow->addWidget(mStopBtn);
    btnRow->addSpacing(12);
    btnRow->addWidget(mOpenReportBtn);
    btnRow->addWidget(mMatrixBtn);
    btnRow->addWidget(mOpenFolderBtn);
    btnRow->addWidget(mCopyPathBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(closeBtn);
    root->addLayout(btnRow);

    connect(mSelectAllBtn, &QPushButton::clicked, this, [this]() {
        for (int i = 0; i < mTable->rowCount(); ++i) mTable->item(i, 0)->setCheckState(Qt::Checked);
    });
    connect(mSelectDwgBtn, &QPushButton::clicked, this, [this]() {
        const QList<AiEvalCaseSpec> allCases = AiEvalEngine::builtInCases();
        QSet<QString> dwgIds;
        for (const auto &cs : allCases) {
            if (cs.requiresDwgCore || cs.category.contains(QStringLiteral("DWG"), Qt::CaseInsensitive)) {
                dwgIds.insert(cs.id);
            }
        }
        for (int i = 0; i < mTable->rowCount(); ++i) {
            const QString id = mTable->item(i, 0)->data(Qt::UserRole).toString();
            mTable->item(i, 0)->setCheckState(dwgIds.contains(id) ? Qt::Checked : Qt::Unchecked);
        }
    });
    connect(mSelectVProjBtn, &QPushButton::clicked, this, [this]() {
        const QList<AiEvalCaseSpec> allCases = AiEvalEngine::builtInCases();
        QSet<QString> targetIds;
        for (const auto &cs : allCases) {
            if (cs.category.contains(QStringLiteral("VProject"), Qt::CaseInsensitive) ||
                cs.category.contains(QStringLiteral("Safety"), Qt::CaseInsensitive) ||
                cs.category.contains(QStringLiteral("RAG"), Qt::CaseInsensitive)) {
                targetIds.insert(cs.id);
            }
        }
        for (int i = 0; i < mTable->rowCount(); ++i) {
            const QString id = mTable->item(i, 0)->data(Qt::UserRole).toString();
            mTable->item(i, 0)->setCheckState(targetIds.contains(id) ? Qt::Checked : Qt::Unchecked);
        }
    });
    connect(mSelectNoneBtn, &QPushButton::clicked, this, [this]() {
        for (int i = 0; i < mTable->rowCount(); ++i) mTable->item(i, 0)->setCheckState(Qt::Unchecked);
    });
    connect(mStartBtn, &QPushButton::clicked, this, &AiEvalDialog::onStartClicked);
    connect(mStopBtn, &QPushButton::clicked, this, &AiEvalDialog::onStopClicked);
    connect(mOpenReportBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenReportClicked);
    connect(mMatrixBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenMatrixClicked);
    connect(mOpenFolderBtn, &QPushButton::clicked, this, &AiEvalDialog::onOpenFolderClicked);
    connect(mCopyPathBtn, &QPushButton::clicked, this, &AiEvalDialog::onCopyPathClicked);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::close);

    updateActionButtons();
}

AiEvalDialog::~AiEvalDialog()
{
    if (mEngine && mEngine->isRunning()) {
        mEngine->stopSuite();
    }
}

void AiEvalDialog::refreshSelectedProfileUi()
{
    if (!mHeaderLabel) return;
    const auto &p = mConfig.profile;
    const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
    const bool ready = AiSettingsDialog::isProfileReadyForChat(p);
    const QString warnHtml = ready
        ? QString()
        : tr("<br><span style='color:#dc2626; font-weight:bold;'>⚠ У выбранного облачного профиля не задан API-ключ — заполните его в Настройках или выберите другой профиль выше.</span>");
    mHeaderLabel->setText(
        tr("<b>Модель:</b> <code>%1</code> · %2 · %3 · reasoning: <b>%4</b>%5<br>"
           "<span style='color:#64748b;'>Все кейсы выполняются в изолированной файловой песочнице "
           "(боевая База проектов защищена от любых записей). По завершении формируется подробный отчёт <code>.md</code> + <code>.json</code>.</span>")
            .arg(p.model.trimmed().isEmpty() ? tr("(не указана)") : p.model.toHtmlEscaped(),
                 AiPrivacyShield::tierBadge(tier),
                 p.supportsVision ? tr("👁 Vision") : tr("📝 Текст + OCR"),
                 AiLlmClient::reasoningEffortLabel(mConfig.reasoningEffort).toHtmlEscaped(),
                 warnHtml));
}

void AiEvalDialog::updateActionButtons()
{
    const bool running = mEngine && mEngine->isRunning();
    mStartBtn->setEnabled(!running);
    mStopBtn->setEnabled(running);
    if (mProfileCombo) mProfileCombo->setEnabled(!running);
    if (mReasoningCombo) mReasoningCombo->setEnabled(!running);
    mScopeCombo->setEnabled(!running);
    mCompactCheck->setEnabled(!running);
    mSelectAllBtn->setEnabled(!running);
    mSelectDwgBtn->setEnabled(!running);
    mSelectVProjBtn->setEnabled(!running);
    mSelectNoneBtn->setEnabled(!running);
    const bool hasReport = !mLastSuite.markdownReportPath.isEmpty() && QFileInfo::exists(mLastSuite.markdownReportPath);
    mOpenReportBtn->setEnabled(!running && hasReport);
    mMatrixBtn->setEnabled(!running);
    mCopyPathBtn->setEnabled(!running && hasReport);
    mOpenFolderBtn->setEnabled(!running);
}

void AiEvalDialog::onStartClicked()
{
    if (mProfileCombo) {
        const int pIdx = mProfileCombo->currentIndex();
        if (pIdx >= 0 && pIdx < mAvailableProfiles.size()) {
            mConfig.profile = mAvailableProfiles[pIdx];
        }
    }
    if (mReasoningCombo) {
        mConfig.reasoningEffort = AiLlmClient::reasoningEffortFromInt(mReasoningCombo->currentData().toInt());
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
            mTable->item(i, 2)->setText(tr("В очереди"));
            mTable->item(i, 3)->setText(QStringLiteral("—"));
            mTable->item(i, 4)->setText(QStringLiteral("—"));
            mTable->item(i, 5)->setText(QStringLiteral("—"));
        } else {
            mTable->item(i, 2)->setText(tr("Не выбран"));
        }
    }
    if (selected.isEmpty()) {
        QMessageBox::information(this, tr("Нет выбранных кейсов"), tr("Отметьте хотя бы один кейс для запуска диагностики."));
        return;
    }

    mConfig.toolScope = AiAgentService::toolScopeFromInt(mScopeCombo->currentData().toInt());
    mConfig.compactTools = mCompactCheck->isChecked();
    mConfig.selectedCaseIds = selected;

    mLastSuite = AiEvalSuiteReport{};
    mProgress->setRange(0, selected.size());
    mProgress->setValue(0);
    mLogView->clear();
    mLogView->appendPlainText(tr("=== Старт Eval (%1 кейсов) на модели %2 (%3) ===")
                                  .arg(selected.size())
                                  .arg(mConfig.profile.model, mConfig.profile.displayName));

    mEngine->startSuite(mConfig);
    updateActionButtons();
}

void AiEvalDialog::onStopClicked()
{
    mStatusLabel->setText(tr("Остановка диагностики..."));
    mEngine->stopSuite();
    updateActionButtons();
}

void AiEvalDialog::onCaseStarted(int index, int total, const QString &caseId, const QString &title)
{
    const int row = mCaseIdToRow.value(caseId, -1);
    if (row >= 0) {
        mTable->item(row, 2)->setText(tr("⏳ Выполняется..."));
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
        mTable->item(row, 2)->setText(statusStr);
        mTable->item(row, 3)->setText(QStringLiteral("%1/%2").arg(rep.checksPassed).arg(rep.checksTotal));
        mTable->item(row, 4)->setText(QStringLiteral("%1 ш. / %2 выз. (ош:%3, норм:%4)")
                                          .arg(rep.stepsCount).arg(rep.toolCallsCount)
                                          .arg(rep.toolErrorsCount).arg(rep.normalizedCallsCount));
        mTable->item(row, 5)->setText(QStringLiteral("%1 с · %2+%3 т.")
                                          .arg(QString::number(rep.elapsedMs / 1000.0, 'f', 1))
                                          .arg(rep.promptTokens).arg(rep.completionTokens));
    }

    QString line = tr("  → %1 [%2/%3] (%4 с, вызовов=%5, ошибок=%6)")
                       .arg(statusStr).arg(rep.checksPassed).arg(rep.checksTotal)
                       .arg(QString::number(rep.elapsedMs / 1000.0, 'f', 1))
                       .arg(rep.toolCallsCount).arg(rep.toolErrorsCount);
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
    const int evalCnt = qMax(0, suite.cases.size() - suite.skippedCases);
    const double pct = evalCnt > 0 ? (100.0 * suite.passedCases / evalCnt) : 0.0;
    mStatusLabel->setText(tr("Готово: %1/%2 пройдено (%3%) · Отчёт сохранён: %4")
                              .arg(suite.passedCases).arg(evalCnt)
                              .arg(QString::number(pct, 'f', 1),
                                   QDir::toNativeSeparators(suite.markdownReportPath)));
    mLogView->appendPlainText(tr("=== Завершено: %1/%2 (%3%), время %4 с ===")
                                  .arg(suite.passedCases).arg(evalCnt)
                                  .arg(QString::number(pct, 'f', 1),
                                       QString::number(suite.totalElapsedMs / 1000.0, 'f', 1)));
    mLogView->appendPlainText(tr("Markdown-отчёт: %1").arg(QDir::toNativeSeparators(suite.markdownReportPath)));
    updateActionButtons();
}

void AiEvalDialog::onOpenReportClicked()
{
    if (!mLastSuite.markdownReportPath.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(mLastSuite.markdownReportPath));
    }
}

void AiEvalDialog::onOpenMatrixClicked()
{
    const QString dir = mLastSuite.markdownReportPath.isEmpty()
        ? AiEvalEngine::defaultReportsDir()
        : QFileInfo(mLastSuite.markdownReportPath).absolutePath();
    QString mdPath;
    if (AiEvalEngine::generateComparisonMatrix(dir, &mdPath, nullptr) && !mdPath.isEmpty()) {
        mStatusLabel->setText(tr("A/B-матрица обновлена: %1").arg(QDir::toNativeSeparators(mdPath)));
        QDesktopServices::openUrl(QUrl::fromLocalFile(mdPath));
    } else {
        QMessageBox::information(this, tr("Нет данных для A/B-матрицы"),
                                 tr("В папке отчётов (%1) пока нет сохранённых файлов eval_report_*.json.")
                                     .arg(QDir::toNativeSeparators(dir)));
    }
}

void AiEvalDialog::onOpenFolderClicked()
{
    const QString dir = mLastSuite.markdownReportPath.isEmpty()
        ? AiEvalEngine::defaultReportsDir()
        : QFileInfo(mLastSuite.markdownReportPath).absolutePath();
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

void AiEvalDialog::onCopyPathClicked()
{
    if (!mLastSuite.markdownReportPath.isEmpty()) {
        QApplication::clipboard()->setText(QDir::toNativeSeparators(mLastSuite.markdownReportPath));
        mStatusLabel->setText(tr("Путь к отчёту скопирован в буфер обмена."));
    }
}
