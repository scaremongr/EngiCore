#include "AiAgentTelemetryBar.h"
#include "AiDialogTheme.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace {

QString formatKiloTokens(int tokens)
{
    if (tokens < 1000) {
        return QString::number(tokens);
    }
    return QString::number(double(tokens) / 1000.0, 'f', 1) + QStringLiteral("k");
}

QString stepStatusIcon(const QString &status)
{
    if (status == QLatin1String("done")) return QStringLiteral("✅");
    if (status == QLatin1String("running")) return QStringLiteral("▶");
    if (status == QLatin1String("failed")) return QStringLiteral("❌");
    if (status == QLatin1String("invalidated")) return QStringLiteral("↻");
    if (status == QLatin1String("skipped")) return QStringLiteral("⏭");
    return QStringLiteral("⏳");
}

} // namespace

AiAgentTelemetryBar::AiAgentTelemetryBar(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("aiAgentTelemetryBar"));
    setFrameShape(QFrame::NoFrame);
    buildUi();
    applyTheme(false);
    refreshLabels();
    updateAutoVisibility();
}

void AiAgentTelemetryBar::buildUi()
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(4);

    auto *stripRow = new QHBoxLayout();
    stripRow->setContentsMargins(0, 0, 0, 0);
    stripRow->setSpacing(4);

    auto makePill = [this](const QString &objName) -> QPushButton * {
        auto *btn = new QPushButton(this);
        btn->setObjectName(objName);
        btn->setFlat(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setFixedHeight(22);
        btn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        connect(btn, &QPushButton::clicked, this, &AiAgentTelemetryBar::toggleDetails);
        return btn;
    };

    mContextBudgetBtn = makePill(QStringLiteral("aiTelemetryContextBtn"));
    mDagPlanBtn = makePill(QStringLiteral("aiTelemetryDagBtn"));
    mParallelBtn = makePill(QStringLiteral("aiTelemetryParallelBtn"));
    mSpecialistBtn = makePill(QStringLiteral("aiTelemetrySpecialistBtn"));

    mRunnerStateBadge = new QLabel(this);
    mRunnerStateBadge->setObjectName(QStringLiteral("aiTelemetryRunnerLabel"));
    mRunnerStateBadge->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    mRunnerStateBadge->setFixedHeight(22);

    mExpandBtn = makePill(QStringLiteral("aiTelemetryExpandBtn"));
    mExpandBtn->setText(QStringLiteral("▾"));
    mExpandBtn->setToolTip(tr("Показать или скрыть подробности контекста, плана выполнения и работы специалистов"));

    stripRow->addWidget(mContextBudgetBtn);
    stripRow->addWidget(mDagPlanBtn);
    stripRow->addWidget(mParallelBtn);
    stripRow->addWidget(mSpecialistBtn);
    stripRow->addStretch(1);
    stripRow->addWidget(mRunnerStateBadge);
    stripRow->addWidget(mExpandBtn);
    root->addLayout(stripRow);

    mDetailsFrame = new QFrame(this);
    mDetailsFrame->setObjectName(QStringLiteral("aiTelemetryDetailsFrame"));
    mDetailsFrame->setVisible(false);
    auto *detLay = new QVBoxLayout(mDetailsFrame);
    detLay->setContentsMargins(6, 6, 6, 6);
    detLay->setSpacing(4);

    auto *detHeader = new QHBoxLayout();
    auto *detTitle = new QLabel(tr("Диагностика сессии ИИ"), mDetailsFrame);
    detTitle->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 8.5pt;"));
    mCompactNowBtn = new QPushButton(tr("🧹 Сжать контекст"), mDetailsFrame);
    mCompactNowBtn->setObjectName(QStringLiteral("aiTelemetryCompactBtn"));
    mCompactNowBtn->setCursor(Qt::PointingHandCursor);
    mCompactNowBtn->setFixedHeight(22);
    connect(mCompactNowBtn, &QPushButton::clicked, this, &AiAgentTelemetryBar::compactRequested);

    detHeader->addWidget(detTitle, 1);
    detHeader->addWidget(mCompactNowBtn, 0);
    detLay->addLayout(detHeader);

    mDetailsView = new QPlainTextEdit(mDetailsFrame);
    mDetailsView->setObjectName(QStringLiteral("aiTelemetryDetailsView"));
    mDetailsView->setReadOnly(true);
    mDetailsView->setMinimumHeight(90);
    mDetailsView->setMaximumHeight(175);
    detLay->addWidget(mDetailsView);

    root->addWidget(mDetailsFrame);
}

void AiAgentTelemetryBar::toggleDetails()
{
    setDetailsExpanded(!mDetailsExpanded);
}

void AiAgentTelemetryBar::setUserPinnedVisible(bool pinned)
{
    mUserPinnedVisible = pinned;
    updateAutoVisibility();
}

bool AiAgentTelemetryBar::hasActionableActivity() const
{
    if (mDetailsExpanded) return true;
    if (mHasBudget && mBudget.utilizationPercent >= 75) return true;
    if (!mPlanJson.value(QStringLiteral("steps")).toArray().isEmpty()) return true;
    if (mSpecialistRunning || !mSpecialistRecords.isEmpty()) return true;
    return false;
}

void AiAgentTelemetryBar::updateAutoVisibility()
{
    const bool shouldShow = mUserPinnedVisible || hasActionableActivity();
    setVisible(shouldShow);
}

void AiAgentTelemetryBar::setDetailsExpanded(bool expanded)
{
    mDetailsExpanded = expanded;
    if (mDetailsFrame) {
        mDetailsFrame->setVisible(expanded);
    }
    if (mExpandBtn) {
        mExpandBtn->setText(expanded ? QStringLiteral("▴") : QStringLiteral("▾"));
    }
    if (expanded) {
        rebuildDetailsText();
    }
    updateAutoVisibility();
}

void AiAgentTelemetryBar::updateContextBudget(const AiMeasuredContextBudget &budget)
{
    mBudget = budget;
    mHasBudget = true;
    refreshLabels();
}

void AiAgentTelemetryBar::recordCompaction(int tokensBefore, int tokensAfter, int removedMessages)
{
    ++mCompactionCount;
    mLastCompactionBefore = tokensBefore;
    mLastCompactionAfter = tokensAfter;
    mLastCompactionRemoved = removedMessages;
    refreshLabels();
}

void AiAgentTelemetryBar::updateDependencyPlan(const QJsonObject &planJson,
                                               const QString &replanTarget,
                                               const QStringList &invalidatedSteps)
{
    mPlanJson = planJson;
    if (!replanTarget.isEmpty() || !invalidatedSteps.isEmpty()) {
        ++mReplanCount;
        mLastReplanTarget = replanTarget;
        mLastInvalidatedSteps = invalidatedSteps;
    }
    refreshLabels();
}

void AiAgentTelemetryBar::updateParallelBatchStarted(int batchSize, int maxConcurrency, int cadTasks)
{
    mParallelRunning = true;
    mLastBatchSize = batchSize;
    mLastBatchConcurrency = maxConcurrency;
    mLastBatchCadTasks = cadTasks;
    refreshLabels();
}

void AiAgentTelemetryBar::updateParallelBatchCompleted(int batchSize,
                                                       int succeeded,
                                                       int failed,
                                                       int distinctThreads,
                                                       qint64 durationMs)
{
    mParallelRunning = false;
    ++mParallelBatchCount;
    mLastBatchSize = batchSize;
    mLastBatchSucceeded = succeeded;
    mLastBatchFailed = failed;
    mLastBatchThreads = distinctThreads;
    mLastBatchDurationMs = durationMs;
    refreshLabels();
}

void AiAgentTelemetryBar::updateSpecialistStarted(const QString &role, const QString &promptPreview)
{
    mSpecialistRunning = true;
    mActiveSpecialistRole = role;
    mActiveSpecialistPrompt = promptPreview;
    refreshLabels();
}

void AiAgentTelemetryBar::updateSpecialistCompleted(const QJsonObject &proposalJson)
{
    mSpecialistRunning = false;
    mActiveSpecialistRole.clear();
    mActiveSpecialistPrompt.clear();
    mSpecialistRecords.append(proposalJson);
    refreshLabels();
}

void AiAgentTelemetryBar::updateRunnerState(const QString &stateLabel, bool coreRunnerActive)
{
    if (!stateLabel.trimmed().isEmpty()) {
        mRunnerStateLabel = stateLabel.trimmed();
    }
    mCoreRunnerActive = coreRunnerActive;
    refreshLabels();
}

void AiAgentTelemetryBar::resetForNewSession()
{
    mHasBudget = false;
    mBudget = AiMeasuredContextBudget();
    mCompactionCount = 0;
    mLastCompactionBefore = 0;
    mLastCompactionAfter = 0;
    mLastCompactionRemoved = 0;
    mPlanJson = QJsonObject();
    mReplanCount = 0;
    mLastReplanTarget.clear();
    mLastInvalidatedSteps.clear();
    mParallelRunning = false;
    mParallelBatchCount = 0;
    mLastBatchSize = 0;
    mLastBatchSucceeded = 0;
    mLastBatchFailed = 0;
    mLastBatchThreads = 0;
    mLastBatchDurationMs = 0;
    mSpecialistRunning = false;
    mActiveSpecialistRole.clear();
    mActiveSpecialistPrompt.clear();
    mSpecialistRecords = QJsonArray();
    mRunnerStateLabel = QStringLiteral("Готов");
    refreshLabels();
}

void AiAgentTelemetryBar::refreshLabels()
{
    if (mContextBudgetBtn) {
        if (!mHasBudget) {
            mContextBudgetBtn->setText(tr("Контекст: —"));
            mContextBudgetBtn->setStyleSheet(QString());
        } else {
            QString txt = tr("Контекст: %1% (%2)")
                              .arg(mBudget.utilizationPercent)
                              .arg(formatKiloTokens(mBudget.totalTokens));
            if (mCompactionCount > 0) {
                txt += tr(" · сжатий: %1").arg(mCompactionCount);
            }
            mContextBudgetBtn->setText(txt);
            if (mBudget.utilizationPercent >= 90) {
                mContextBudgetBtn->setStyleSheet(QStringLiteral("color: %1; border-color: %1; font-weight: 600;").arg(AiDialogTheme::palette(mDarkTheme).danger.name()));
            } else if (mBudget.utilizationPercent >= 75) {
                mContextBudgetBtn->setStyleSheet(QStringLiteral("color: %1; border-color: %1; font-weight: 600;").arg(AiDialogTheme::palette(mDarkTheme).warn.name()));
            } else {
                mContextBudgetBtn->setStyleSheet(QString());
            }
            mContextBudgetBtn->setToolTip(
                tr("Заполнение контекстного окна модели:\n"
                   "• Системная инструкция: %1 ток.\n"
                   "• Описания инструментов (%2 шт.): %3 ток.\n"
                   "• История диалога (%4 шт.): %5 ток.\n"
                   "• Всего: %6 / %7 ток. (%8%)\n"
                   "• Выполнено сжатий: %9")
                    .arg(mBudget.systemPromptTokens)
                    .arg(mBudget.toolSchemasCount)
                    .arg(mBudget.toolSchemasTokens)
                    .arg(mBudget.messagesCount)
                    .arg(mBudget.messagesTokens)
                    .arg(mBudget.totalTokens)
                    .arg(mBudget.contextWindowTokens)
                    .arg(mBudget.utilizationPercent)
                    .arg(mCompactionCount));
        }
    }

    if (mDagPlanBtn) {
        const QJsonArray steps = mPlanJson.value(QStringLiteral("steps")).toArray();
        mDagPlanBtn->setVisible(!steps.isEmpty());
        if (!steps.isEmpty()) {
            const int done = mPlanJson.value(QStringLiteral("completed_count")).toInt(0);
            QString txt = tr("План: %1/%2").arg(done).arg(steps.size());
            if (mReplanCount > 0) {
                txt += tr(" ↻%1").arg(mReplanCount);
            }
            mDagPlanBtn->setText(txt);
            mDagPlanBtn->setToolTip(
                tr("Выполнено шагов плана: %1 из %2 · Перестроений: %3")
                    .arg(done)
                    .arg(steps.size())
                    .arg(mReplanCount));
        }
    }

    if (mParallelBtn) {
        const bool showParallel = mParallelRunning || mParallelBatchCount > 0;
        mParallelBtn->setVisible(showParallel);
        if (mParallelRunning) {
            mParallelBtn->setText(tr("Фон: %1 задач…").arg(mLastBatchSize));
        } else if (mParallelBatchCount > 0) {
            mParallelBtn->setText(tr("Фон: %1 задач").arg(mLastBatchSize));
            mParallelBtn->setToolTip(
                tr("Последняя пачка фонового чтения:\n"
                   "• Задач: %1 (успешно: %2, ошибок: %3)\n"
                   "• Потоков: %4 · Время: %5 мс\n"
                   "• Всего пачек за диалог: %6")
                    .arg(mLastBatchSize)
                    .arg(mLastBatchSucceeded)
                    .arg(mLastBatchFailed)
                    .arg(mLastBatchThreads)
                    .arg(mLastBatchDurationMs)
                    .arg(mParallelBatchCount));
        }
    }

    if (mSpecialistBtn) {
        const bool showSpec = mSpecialistRunning || !mSpecialistRecords.isEmpty();
        mSpecialistBtn->setVisible(showSpec);
        if (mSpecialistRunning) {
            mSpecialistBtn->setText(tr("Команда: %1…").arg(mActiveSpecialistRole.left(14)));
        } else if (!mSpecialistRecords.isEmpty()) {
            int totalFindings = 0;
            for (const QJsonValue &v : mSpecialistRecords) {
                totalFindings += v.toObject().value(QStringLiteral("findings_count")).toInt(0);
            }
            mSpecialistBtn->setText(totalFindings > 0
                                        ? tr("Команда: %1 (%2)").arg(mSpecialistRecords.size()).arg(totalFindings)
                                        : tr("Команда: %1").arg(mSpecialistRecords.size()));
        }
    }

    if (mRunnerStateBadge) {
        mRunnerStateBadge->setText(mRunnerStateLabel);
        mRunnerStateBadge->setToolTip(tr("Состояние: %1").arg(mRunnerStateLabel));
    }

    rebuildDetailsText();
    updateAutoVisibility();
}

void AiAgentTelemetryBar::rebuildDetailsText()
{
    if (!mDetailsView) {
        return;
    }
    QStringList lines;
    if (mHasBudget) {
        lines << QStringLiteral("[Контекст] %1% (%2 / %3 ток.) | Промпт: %4 | Схемы(%5): %6 | Сообщения(%7): %8 | Сжатий: %9")
                     .arg(mBudget.utilizationPercent)
                     .arg(mBudget.totalTokens)
                     .arg(mBudget.contextWindowTokens)
                     .arg(mBudget.systemPromptTokens)
                     .arg(mBudget.toolSchemasCount)
                     .arg(mBudget.toolSchemasTokens)
                     .arg(mBudget.messagesCount)
                     .arg(mBudget.messagesTokens)
                     .arg(mCompactionCount);
        if (mCompactionCount > 0) {
            lines << QStringLiteral("  Последнее сжатие: %1 → %2 ток. (свёрнуто %3 сообщ., баланс tool_calls проверен)")
                         .arg(mLastCompactionBefore)
                         .arg(mLastCompactionAfter)
                         .arg(mLastCompactionRemoved);
        }
    } else {
        lines << QStringLiteral("[Контекст] Ожидание измерения бюджета...");
    }

    const QJsonArray steps = mPlanJson.value(QStringLiteral("steps")).toArray();
    if (!steps.isEmpty()) {
        lines << QStringLiteral("[План выполнения] Выполнено %1/%2 | Перестроений: %3")
                     .arg(mPlanJson.value(QStringLiteral("completed_count")).toInt(0))
                     .arg(steps.size())
                     .arg(mReplanCount);
        if (!mLastReplanTarget.isEmpty()) {
            lines << QStringLiteral("  Последнее перепланирование цели '%1': сброшены шаги [%2]")
                         .arg(mLastReplanTarget, mLastInvalidatedSteps.join(QStringLiteral(", ")));
        }
        for (const QJsonValue &sv : steps) {
            const QJsonObject so = sv.toObject();
            const QString st = so.value(QStringLiteral("status")).toString();
            const QString title = so.value(QStringLiteral("title")).toString();
            const QString sid = so.value(QStringLiteral("step_id")).toString();
            const QString tk = so.value(QStringLiteral("target_key")).toString();
            lines << QStringLiteral("  %1 %2 [%3] цель=%4")
                         .arg(stepStatusIcon(st),
                              title.isEmpty() ? sid : title,
                              st,
                              tk.isEmpty() ? QStringLiteral("—") : tk);
        }
    } else {
        lines << QStringLiteral("[План выполнения] Многошаговый план не активен.");
    }

    if (mParallelRunning) {
        lines << QStringLiteral("[Параллельное чтение] Выполняется пакет из %1 задач (CAD: %2, макс. потоков: %3)...")
                     .arg(mLastBatchSize)
                     .arg(mLastBatchCadTasks)
                     .arg(qMax(1, mLastBatchConcurrency));
    } else if (mParallelBatchCount > 0) {
        lines << QStringLiteral("[Параллельное чтение] Пакетов: %1 | Посл.: %2 задач (ОК: %3, ош.: %4, потоков: %5, %6 мс)")
                     .arg(mParallelBatchCount)
                     .arg(mLastBatchSize)
                     .arg(mLastBatchSucceeded)
                     .arg(mLastBatchFailed)
                     .arg(mLastBatchThreads)
                     .arg(mLastBatchDurationMs);
    } else {
        lines << QStringLiteral("[Параллельное чтение] Пока не запускалось.");
    }

    if (!mSpecialistRecords.isEmpty() || mSpecialistRunning) {
        lines << QStringLiteral("[Специалисты] Завершено: %1%2")
                     .arg(mSpecialistRecords.size())
                     .arg(mSpecialistRunning
                              ? QStringLiteral(" | В работе: %1 (%2)").arg(mActiveSpecialistRole, mActiveSpecialistPrompt)
                              : QString());
        for (const QJsonValue &pv : mSpecialistRecords) {
            const QJsonObject po = pv.toObject();
            lines << QStringLiteral("  • %1: %2, находок=%3, откл.записей=%4 | %5")
                         .arg(po.value(QStringLiteral("role")).toString(),
                              po.value(QStringLiteral("denied")).toBool(false) ? QStringLiteral("ОТКЛОНЁН") : QStringLiteral("OK"))
                         .arg(po.value(QStringLiteral("findings_count")).toInt(0))
                         .arg(po.value(QStringLiteral("blocked_write_attempts")).toInt(0))
                         .arg(po.value(QStringLiteral("summary")).toString().left(110));
        }
    } else {
        lines << QStringLiteral("[Специалисты] Делегирования не выполнялись.");
    }

    mDetailsView->setPlainText(lines.join(QLatin1Char('\n')));
}

void AiAgentTelemetryBar::applyTheme(bool dark)
{
    mDarkTheme = dark;
    const QString bg = dark ? QStringLiteral("#11161d") : QStringLiteral("#f8fafc");
    const QString border = dark ? QStringLiteral("#26303d") : QStringLiteral("#e2e8f0");
    const QString pillBg = dark ? QStringLiteral("#1a222d") : QStringLiteral("#ffffff");
    const QString pillHover = dark ? QStringLiteral("#243040") : QStringLiteral("#eff6ff");
    const QString pillText = dark ? QStringLiteral("#cbd5e1") : QStringLiteral("#334155");
    const QString muted = dark ? QStringLiteral("#8b949e") : QStringLiteral("#64748b");
    const QString detBg = dark ? QStringLiteral("#0d1117") : QStringLiteral("#ffffff");

    setStyleSheet(QStringLiteral(
        "QFrame#aiAgentTelemetryBar { background-color: %1; border: 1px solid %2; border-radius: 6px; }"
        "QFrame#aiAgentTelemetryBar QPushButton { background-color: %3; color: %5; border: 1px solid %2; "
        "  border-radius: 4px; padding: 1px 7px; font-size: 8pt; }"
        "QFrame#aiAgentTelemetryBar QPushButton:hover { background-color: %4; border-color: #3b82f6; }"
        "QFrame#aiAgentTelemetryBar QLabel#aiTelemetryRunnerLabel { color: %6; font-size: 8pt; padding-right: 4px; }"
        "QFrame#aiTelemetryDetailsFrame { background-color: %7; border-top: 1px solid %2; }"
        "QFrame#aiTelemetryDetailsFrame QLabel { color: %5; background: transparent; }"
        "QPlainTextEdit#aiTelemetryDetailsView { background-color: %7; color: %5; border: 1px solid %2; "
        "  border-radius: 4px; font-family: Consolas, monospace; font-size: 8pt; }")
                      .arg(bg, border, pillBg, pillHover, pillText, muted, detBg));
}

QString AiAgentTelemetryBar::contextBudgetText() const
{
    return mContextBudgetBtn ? mContextBudgetBtn->text() : QString();
}

QString AiAgentTelemetryBar::dagPlanText() const
{
    return mDagPlanBtn ? mDagPlanBtn->text() : QString();
}

QString AiAgentTelemetryBar::parallelText() const
{
    return mParallelBtn ? mParallelBtn->text() : QString();
}

QString AiAgentTelemetryBar::specialistText() const
{
    return mSpecialistBtn ? mSpecialistBtn->text() : QString();
}

QString AiAgentTelemetryBar::runnerStateText() const
{
    return mRunnerStateBadge ? mRunnerStateBadge->text() : QString();
}

QString AiAgentTelemetryBar::detailsSummaryText() const
{
    return mDetailsView ? mDetailsView->toPlainText() : QString();
}
