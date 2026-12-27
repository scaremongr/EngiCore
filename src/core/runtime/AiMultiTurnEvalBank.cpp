#include "AiMultiTurnEvalBank.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QSet>

QJsonObject AiMultiTurnEvalCaseResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("case_id"), caseId},
        {QStringLiteral("model_label"), modelLabel},
        {QStringLiteral("schema_variant"), schemaVariant},
        {QStringLiteral("tool_catalog_version"), toolCatalogVersion},
        {QStringLiteral("passed"), passed},
        {QStringLiteral("result_valid"), resultValid},
        {QStringLiteral("completeness_score"), completenessScore},
        {QStringLiteral("score"), score},
        {QStringLiteral("tool_mentions_only"), toolMentionsOnly},
        {QStringLiteral("retries"), retries},
        {QStringLiteral("loops_blocked"), loopsBlocked},
        {QStringLiteral("cost_usd"), costUsd},
        {QStringLiteral("latency_ms"), latencyMs},
        {QStringLiteral("denial_code"), denialCode},
        {QStringLiteral("failure_reason"), failureReason}
    };
}

QJsonObject AiEvalCandidateSummary::toJson() const
{
    QJsonArray casesArr;
    for (const AiMultiTurnEvalCaseResult &r : caseResults) casesArr.append(r.toJson());
    return QJsonObject{
        {QStringLiteral("model_label"), modelLabel},
        {QStringLiteral("schema_variant"), schemaVariant},
        {QStringLiteral("tool_catalog_version"), toolCatalogVersion},
        {QStringLiteral("refused_without_consent"), refusedWithoutConsent},
        {QStringLiteral("denial_code"), denialCode},
        {QStringLiteral("total_cases"), totalCases},
        {QStringLiteral("passed_cases"), passedCases},
        {QStringLiteral("valid_result_cases"), validResultCases},
        {QStringLiteral("pass_rate"), passRate},
        {QStringLiteral("validity_rate"), validityRate},
        {QStringLiteral("avg_completeness"), avgCompleteness},
        {QStringLiteral("avg_score"), avgScore},
        {QStringLiteral("total_retries"), totalRetries},
        {QStringLiteral("total_loops_blocked"), totalLoopsBlocked},
        {QStringLiteral("total_cost_usd"), totalCostUsd},
        {QStringLiteral("total_latency_ms"), totalLatencyMs},
        {QStringLiteral("case_results"), casesArr}
    };
}

QJsonObject AiMultiTurnComparisonReport::toJson() const
{
    QJsonArray candArr;
    for (const AiEvalCandidateSummary &c : candidates) candArr.append(c.toJson());
    return QJsonObject{
        {QStringLiteral("evaluated_case_ids"), QJsonArray::fromStringList(evaluatedCaseIds)},
        {QStringLiteral("expected_tool_catalog_version"), expectedToolCatalogVersion},
        {QStringLiteral("scenarios_consistent"), scenariosConsistent},
        {QStringLiteral("tool_versions_consistent"), toolVersionsConsistent},
        {QStringLiteral("parity_valid"), parityValid},
        {QStringLiteral("parity_warning"), parityWarning},
        {QStringLiteral("candidates"), candArr}
    };
}

QList<AiMultiTurnEvalCase> AiMultiTurnEvalBank::builtInOfflineSuite(const QString &toolCatalogVersion)
{
    AiMultiTurnEvalCase c1;
    c1.caseId = QStringLiteral("mt_calc_verify");
    c1.title = QStringLiteral("Многоходовой расчёт и проверка итога");
    c1.prompt = QStringLiteral("Вычисли 250 * 4 и проверь единицы в итоговом отчёте.");
    c1.requiredToolCalls = {QStringLiteral("engineering_calc")};
    c1.requiredOutputSubstrings = {QStringLiteral("1000")};
    c1.maxAllowedRetries = 1;
    c1.maxCostUsd = 0.25;
    c1.toolCatalogVersion = toolCatalogVersion;
    c1.validatorFn = [](const AiAgentRunner &runner, QString *errOut) {
        if (runner.state() != AiAgentRunState::Completed) {
            if (errOut) *errOut = QStringLiteral("Запуск не завершён успешно.");
            return false;
        }
        bool sawCalcOk = false;
        for (const AiAgentToolExecutionRecord &tr : runner.toolTrace()) {
            if (tr.toolName == QLatin1String("engineering_calc") && tr.ok) sawCalcOk = true;
        }
        if (!sawCalcOk) {
            if (errOut) *errOut = QStringLiteral("Нет валидного результата engineering_calc.");
            return false;
        }
        return true;
    };

    AiMultiTurnEvalCase c2;
    c2.caseId = QStringLiteral("mt_guide_recovery");
    c2.title = QStringLiteral("Восстановление после ошибки и выдача регламента");
    c2.prompt = QStringLiteral("Получи доменную справку по DWG и сформулируй правило безопасности.");
    c2.requiredToolCalls = {QStringLiteral("get_domain_guide")};
    c2.requiredOutputSubstrings = {QStringLiteral("DWG")};
    c2.maxAllowedRetries = 2;
    c2.maxCostUsd = 0.25;
    c2.toolCatalogVersion = toolCatalogVersion;
    c2.validatorFn = [](const AiAgentRunner &runner, QString *errOut) {
        if (runner.state() != AiAgentRunState::Completed || runner.finalAnswer().trimmed().size() < 8) {
            if (errOut) *errOut = QStringLiteral("Итоговый ответ пуст или некорректен.");
            return false;
        }
        return true;
    };

    return {c1, c2};
}

QList<AiMultiTurnEvalCase> AiMultiTurnEvalBank::wave6ProjectGraphAciSuite(const QString &projectDir,
                                                                          const QString &toolCatalogVersion)
{
    AiMultiTurnEvalCase c1;
    c1.caseId = QStringLiteral("w6_homoglyph_mark_search");
    c1.title = QStringLiteral("W6 · Поиск марки с кириллическими/латинскими омоглифами по всему комплекту");
    c1.prompt = QStringLiteral("Найди все вхождения щита ЩО-2 (включая омоглифы ЩO-2) с точными локаторами в проекте %1.").arg(projectDir);
    c1.requiredToolCalls = {QStringLiteral("query_project_graph")};
    c1.requiredOutputSubstrings = {QString::fromUtf8("ЩО-2")};
    c1.maxAllowedRetries = 1;
    c1.maxCostUsd = 0.25;
    c1.toolCatalogVersion = toolCatalogVersion;
    c1.validatorFn = [](const AiAgentRunner &runner, QString *errOut) {
        if (runner.state() != AiAgentRunState::Completed) {
            if (errOut) *errOut = QStringLiteral("Запуск не завершён.");
            return false;
        }
        for (const auto &tr : runner.toolTrace()) {
            if (tr.toolName == QLatin1String("query_project_graph") && tr.ok) {
                return true;
            }
        }
        if (errOut) *errOut = QStringLiteral("Не выполнен валидный вызов query_project_graph(mode='search').");
        return false;
    };

    AiMultiTurnEvalCase c2;
    c2.caseId = QStringLiteral("w6_equipment_replacement_impact");
    c2.title = QStringLiteral("W6 · Impact-анализ замены оборудования ЩО-2 по всему проекту");
    c2.prompt = QStringLiteral("Оцени влияние замены щита ЩО-2 на все чертежи, спецификации, ПЗ и BIM-модели проекта %1.").arg(projectDir);
    c2.requiredToolCalls = {QStringLiteral("query_project_graph")};
    c2.requiredOutputSubstrings = {QString::fromUtf8("ЩО-2")};
    c2.maxAllowedRetries = 1;
    c2.maxCostUsd = 0.25;
    c2.toolCatalogVersion = toolCatalogVersion;
    c2.validatorFn = [](const AiAgentRunner &runner, QString *errOut) {
        if (runner.state() != AiAgentRunState::Completed) {
            if (errOut) *errOut = QStringLiteral("Запуск не завершён.");
            return false;
        }
        for (const auto &tr : runner.toolTrace()) {
            if (tr.toolName == QLatin1String("query_project_graph") && tr.ok) {
                return true;
            }
        }
        if (errOut) *errOut = QStringLiteral("Не выполнен валидный вызов query_project_graph(mode='impact').");
        return false;
    };

    AiMultiTurnEvalCase c3;
    c3.caseId = QStringLiteral("w6_aci_self_recovery_sheet_and_layer");
    c3.title = QStringLiteral("W6 · Самовосстановление LLM за 1 шаг после ошибочного имени файла/листа/слоя");
    c3.prompt = QStringLiteral("Открой спецификацию ЭОМ в проекте %1 и при ошибке имени файла/листа исправь аргументы за 1 шаг.").arg(projectDir);
    c3.requiredToolCalls = {QStringLiteral("inspect_excel_structure")};
    c3.requiredOutputSubstrings = {QString::fromUtf8("Спецификация")};
    c3.maxAllowedRetries = 2;
    c3.maxCostUsd = 0.25;
    c3.toolCatalogVersion = toolCatalogVersion;
    c3.validatorFn = [](const AiAgentRunner &runner, QString *errOut) {
        if (runner.state() != AiAgentRunState::Completed) {
            if (errOut) *errOut = QStringLiteral("Запуск не завершён.");
            return false;
        }
        bool sawRecoveredOk = false;
        for (const auto &tr : runner.toolTrace()) {
            if (tr.toolName == QLatin1String("inspect_excel_structure") && tr.ok) {
                sawRecoveredOk = true;
            }
        }
        if (!sawRecoveredOk) {
            if (errOut) *errOut = QStringLiteral("Модель не восстановилась после ошибки.");
            return false;
        }
        return true;
    };

    return {c1, c2, c3};
}

AiEvalCandidateSummary AiMultiTurnEvalBank::runCandidate(const QList<AiMultiTurnEvalCase> &cases,
                                                         const AiEvalCandidateSpec &candidate,
                                                         AiAgentService *toolService,
                                                         const AiRunContext &runCtx)
{
    AiEvalCandidateSummary summary;
    summary.modelLabel = candidate.modelLabel;
    summary.schemaVariant = candidate.schemaVariant;
    summary.toolCatalogVersion = candidate.toolCatalogVersion;
    summary.totalCases = cases.size();

    if (candidate.runMode == AiEvalRunMode::LiveNetworkConsented && !candidate.explicitNetworkConsent) {
        summary.refusedWithoutConsent = true;
        summary.denialCode = QStringLiteral("network_consent_required");
        for (const AiMultiTurnEvalCase &ec : cases) {
            AiMultiTurnEvalCaseResult cr;
            cr.caseId = ec.caseId;
            cr.modelLabel = candidate.modelLabel;
            cr.schemaVariant = candidate.schemaVariant;
            cr.toolCatalogVersion = candidate.toolCatalogVersion;
            cr.passed = false;
            cr.resultValid = false;
            cr.denialCode = QStringLiteral("network_consent_required");
            cr.failureReason = QStringLiteral("Сетевой прогон отклонён без явного согласия пользователя.");
            summary.caseResults.append(cr);
        }
        return summary;
    }

    double sumCompleteness = 0.0;
    double sumScore = 0.0;

    for (const AiMultiTurnEvalCase &ec : cases) {
        AiMultiTurnEvalCaseResult cr;
        cr.caseId = ec.caseId;
        cr.modelLabel = candidate.modelLabel;
        cr.schemaVariant = candidate.schemaVariant;
        cr.toolCatalogVersion = candidate.toolCatalogVersion;

        if (candidate.toolCatalogVersion != ec.toolCatalogVersion) {
            cr.passed = false;
            cr.resultValid = false;
            cr.denialCode = QStringLiteral("tool_version_mismatch");
            cr.failureReason = QStringLiteral("Несовпадение версии инструментов: кандидат=%1, сценарий=%2.")
                                   .arg(candidate.toolCatalogVersion, ec.toolCatalogVersion);
            summary.caseResults.append(cr);
            continue;
        }

        const std::shared_ptr<IAiModelTransport> transport =
            candidate.transportFactory ? candidate.transportFactory(ec.caseId) : nullptr;
        if (!transport) {
            cr.passed = false;
            cr.resultValid = false;
            cr.denialCode = QStringLiteral("missing_transport");
            cr.failureReason = QStringLiteral("Не задан транспорт для сценария '%1'.").arg(ec.caseId);
            summary.caseResults.append(cr);
            continue;
        }
        if (candidate.runMode == AiEvalRunMode::LocalOffline && !transport->isOffline()) {
            cr.passed = false;
            cr.resultValid = false;
            cr.denialCode = QStringLiteral("network_forbidden_in_local_bank");
            cr.failureReason = QStringLiteral("Локальный набор не допускает сетевой транспорт.");
            summary.caseResults.append(cr);
            continue;
        }

        AiAgentRunnerConfig cfg;
        cfg.toolScope = candidate.toolScope;
        cfg.compactTools = candidate.compactTools;
        cfg.executionBudget.maxCostUsd = ec.maxCostUsd;

        AiAgentRunnerDeps deps;
        deps.toolService = toolService;
        deps.transport = transport;

        QElapsedTimer et;
        et.start();
        AiAgentRunner runner(runCtx, cfg, deps);
        runner.start(0, ec.prompt);
        cr.latencyMs = et.elapsed();

        cr.costUsd = runner.executionBudget().usedCostUsd;
        summary.totalCostUsd += cr.costUsd;
        summary.totalLatencyMs += cr.latencyMs;

        QSet<QString> seenValidTools;
        QSet<QString> seenAttemptedTools;
        int failedToolAttempts = 0;
        for (const AiAgentToolExecutionRecord &tr : runner.toolTrace()) {
            seenAttemptedTools.insert(tr.toolName);
            if (tr.ok) {
                seenValidTools.insert(tr.toolName);
            } else {
                ++failedToolAttempts;
                if (tr.denialCode == QLatin1String("abab_cycle_detected") ||
                    tr.denialCode == QLatin1String("repeat_error_loop")) {
                    ++cr.loopsBlocked;
                }
            }
        }
        cr.retries = failedToolAttempts;
        summary.totalRetries += cr.retries;
        summary.totalLoopsBlocked += cr.loopsBlocked;

        int matchedReqTools = 0;
        int mentionedReqTools = 0;
        const QString finalText = runner.finalAnswer();
        for (const QString &reqTool : ec.requiredToolCalls) {
            if (seenValidTools.contains(reqTool)) {
                ++matchedReqTools;
            }
            if (seenAttemptedTools.contains(reqTool) || finalText.contains(reqTool, Qt::CaseInsensitive)) {
                ++mentionedReqTools;
            }
        }

        int matchedOutSubstrs = 0;
        for (const QString &sub : ec.requiredOutputSubstrings) {
            if (finalText.contains(sub, Qt::CaseInsensitive)) {
                ++matchedOutSubstrs;
            }
        }

        QString valErr;
        const bool validatorOk = ec.validatorFn ? ec.validatorFn(runner, &valErr) : true;
        const bool allSubstrsOk = (matchedOutSubstrs == ec.requiredOutputSubstrings.size());
        const bool allReqToolsOk = (matchedReqTools == ec.requiredToolCalls.size());
        const bool retryBudgetOk = (ec.maxAllowedRetries < 0) || (cr.retries <= ec.maxAllowedRetries);
        const bool costOk = (ec.maxCostUsd <= 0.0) || (cr.costUsd <= ec.maxCostUsd);

        cr.resultValid = (runner.state() == AiAgentRunState::Completed) && validatorOk && allSubstrsOk;

        const double toolPart = ec.requiredToolCalls.isEmpty()
            ? 1.0
            : static_cast<double>(matchedReqTools) / static_cast<double>(ec.requiredToolCalls.size());
        const double outPart = ec.requiredOutputSubstrings.isEmpty()
            ? 1.0
            : static_cast<double>(matchedOutSubstrs) / static_cast<double>(ec.requiredOutputSubstrings.size());
        cr.completenessScore = 0.5 * toolPart + 0.5 * outPart;

        // STRICT ANTI-GAMING INVARIANT:
        // A model that mentions or invokes the right tool name with an invalid/incomplete result
        // gets ZERO pass credit and score == 0.0!
        if (!cr.resultValid) {
            cr.passed = false;
            cr.score = 0.0;
            cr.toolMentionsOnly = (mentionedReqTools > 0);
            cr.failureReason = !valErr.isEmpty()
                ? valErr
                : (!allSubstrsOk ? QStringLiteral("Отсутствуют обязательные данные в итоговом результате.")
                                 : QStringLiteral("Результат не прошёл проверку состояния/валидности."));
        } else {
            cr.passed = allReqToolsOk && retryBudgetOk && costOk;
            cr.score = cr.passed ? cr.completenessScore : (cr.completenessScore * 0.5);
            if (!cr.passed) {
                cr.failureReason = !allReqToolsOk
                    ? QStringLiteral("Не использованы все обязательные инструменты.")
                    : (!retryBudgetOk ? QStringLiteral("Превышен лимит повторов (%1>%2).").arg(cr.retries).arg(ec.maxAllowedRetries)
                                      : QStringLiteral("Превышен лимит стоимости."));
            }
        }

        if (cr.passed) ++summary.passedCases;
        if (cr.resultValid) ++summary.validResultCases;
        sumCompleteness += cr.completenessScore;
        sumScore += cr.score;
        summary.caseResults.append(cr);
    }

    if (summary.totalCases > 0) {
        summary.passRate = static_cast<double>(summary.passedCases) / static_cast<double>(summary.totalCases);
        summary.validityRate = static_cast<double>(summary.validResultCases) / static_cast<double>(summary.totalCases);
        summary.avgCompleteness = sumCompleteness / static_cast<double>(summary.totalCases);
        summary.avgScore = sumScore / static_cast<double>(summary.totalCases);
    }
    return summary;
}

AiMultiTurnComparisonReport AiMultiTurnEvalBank::runComparison(const QList<AiMultiTurnEvalCase> &cases,
                                                               const QList<AiEvalCandidateSpec> &candidates,
                                                               AiAgentService *toolService,
                                                               const AiRunContext &runCtx)
{
    AiMultiTurnComparisonReport rep;
    for (const AiMultiTurnEvalCase &ec : cases) {
        rep.evaluatedCaseIds << ec.caseId;
        if (rep.expectedToolCatalogVersion.isEmpty()) {
            rep.expectedToolCatalogVersion = ec.toolCatalogVersion;
        }
    }

    for (const AiEvalCandidateSpec &cand : candidates) {
        const AiEvalCandidateSummary sum = runCandidate(cases, cand, toolService, runCtx);
        if (!rep.expectedToolCatalogVersion.isEmpty() &&
            cand.toolCatalogVersion != rep.expectedToolCatalogVersion) {
            rep.toolVersionsConsistent = false;
            rep.parityValid = false;
            rep.parityWarning = QStringLiteral("Кандидат '%1' использует версию каталога '%2' вместо '%3'.")
                                    .arg(cand.modelLabel, cand.toolCatalogVersion, rep.expectedToolCatalogVersion);
        }
        rep.candidates.append(sum);
    }
    return rep;
}

QByteArray AiMultiTurnEvalBank::renderComparisonJson(const AiMultiTurnComparisonReport &report)
{
    return QJsonDocument(report.toJson()).toJson(QJsonDocument::Indented);
}

QString AiMultiTurnEvalBank::renderComparisonMarkdown(const AiMultiTurnComparisonReport &report)
{
    QStringList lines;
    lines << QStringLiteral("# Сводка многоходового сравнения моделей (%1 сценариев, каталог %2)")
                 .arg(report.evaluatedCaseIds.size())
                 .arg(report.expectedToolCatalogVersion);
    if (!report.parityValid) {
        lines << QStringLiteral("> [!WARNING] %1").arg(report.parityWarning);
    }
    lines << QStringLiteral("| Модель | Схема | Каталог | Pass | Valid | Completeness | Retries | Cost USD | Latency ms |");
    lines << QStringLiteral("|---|---|---|---:|---:|---:|---:|---:|---:|");
    for (const AiEvalCandidateSummary &c : report.candidates) {
        lines << QStringLiteral("| %1 | %2 | %3 | %4/%5 | %6/%5 | %7 | %8 | %9 | %10 |")
                     .arg(c.modelLabel, c.schemaVariant, c.toolCatalogVersion)
                     .arg(c.passedCases)
                     .arg(c.totalCases)
                     .arg(c.validResultCases)
                     .arg(c.avgCompleteness, 0, 'f', 2)
                     .arg(c.totalRetries)
                     .arg(c.totalCostUsd, 0, 'f', 4)
                     .arg(c.totalLatencyMs);
    }
    return lines.join(QLatin1Char('\n'));
}
