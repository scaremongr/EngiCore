#include "AiEvalStore.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>

#include <algorithm>
#include <cmath>

namespace {

QString sanitizeSlug(const QString &raw, const QString &fallback = QStringLiteral("item"))
{
    QString s = raw.trimmed();
    s.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]+")), QStringLiteral("_"));
    while (s.contains(QStringLiteral("__"))) {
        s.replace(QStringLiteral("__"), QStringLiteral("_"));
    }
    if (s.startsWith(QLatin1Char('_'))) s.remove(0, 1);
    if (s.endsWith(QLatin1Char('_'))) s.chop(1);
    return s.isEmpty() ? fallback : s;
}

double roundTo1(double v)
{
    return std::round(v * 10.0) / 10.0;
}

double roundTo2(double v)
{
    return std::round(v * 100.0) / 100.0;
}

double roundTo4(double v)
{
    return std::round(v * 10000.0) / 10000.0;
}

AiToolScope parseToolScope(const QString &label)
{
    const QString low = label.trimmed().toLower();
    if (low.contains(QStringLiteral("all")) || low.contains(QStringLiteral("все"))) {
        return AiToolScope::All;
    }
    return AiToolScope::Auto;
}

AiReasoningEffort parseReasoningEffort(const QString &label)
{
    const QString low = label.trimmed().toLower();
    if (low == QLatin1String("off") || low.contains(QStringLiteral("выкл"))) return AiReasoningEffort::Off;
    if (low == QLatin1String("low") || low.contains(QStringLiteral("низк"))) return AiReasoningEffort::Low;
    if (low == QLatin1String("medium") || low.contains(QStringLiteral("сред"))) return AiReasoningEffort::Medium;
    if (low == QLatin1String("high") || low.contains(QStringLiteral("высок"))) return AiReasoningEffort::High;
    return AiReasoningEffort::Auto;
}

bool writeTextAtomic(const QString &targetPath, const QByteArray &bytes, QString *errOut)
{
    const QFileInfo fi(targetPath);
    QDir().mkpath(fi.absolutePath());
    const QString tmpPath = targetPath + QStringLiteral(".tmp");
    {
        QFile f(tmpPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errOut) *errOut = QStringLiteral("Не удалось открыть временный файл: %1").arg(tmpPath);
            return false;
        }
        if (f.write(bytes) != bytes.size()) {
            if (errOut) *errOut = QStringLiteral("Не удалось полностью записать файл: %1").arg(tmpPath);
            f.remove();
            return false;
        }
        f.close();
    }
    if (QFile::exists(targetPath)) {
        QFile::remove(targetPath);
    }
    if (!QFile::rename(tmpPath, targetPath)) {
        if (errOut) *errOut = QStringLiteral("Не удалось переименовать %1 -> %2").arg(tmpPath, targetPath);
        QFile::remove(tmpPath);
        return false;
    }
    return true;
}

QString csvEscape(QString s)
{
    const bool needQuotes = s.contains(QLatin1Char(',')) || s.contains(QLatin1Char('"')) ||
                            s.contains(QLatin1Char('\n')) || s.contains(QLatin1Char('\r'));
    s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return needQuotes ? (QLatin1Char('"') + s + QLatin1Char('"')) : s;
}

QString resolveReportsRootForJson(const QString &jsonPath)
{
    const QFileInfo fi(jsonPath);
    const QDir parent = fi.absoluteDir();
    const QDir parent2(QDir::cleanPath(parent.absoluteFilePath(QStringLiteral(".."))));
    if (parent2.dirName().compare(QStringLiteral("runs"), Qt::CaseInsensitive) == 0) {
        return QDir::cleanPath(parent2.absoluteFilePath(QStringLiteral("..")));
    }
    return parent.absolutePath();
}

void updateIndexFile(const QString &reportsDir, const QList<AiEvalRunIndexEntry> &entries)
{
    QJsonArray arr;
    for (const auto &e : entries) {
        arr.append(e.toJson());
    }
    const QJsonObject root{
        {QStringLiteral("schema_version"), 2},
        {QStringLiteral("updated_at"), QDateTime::currentDateTime().toString(Qt::ISODate)},
        {QStringLiteral("runs_count"), arr.size()},
        {QStringLiteral("runs"), arr}
    };
    writeTextAtomic(QDir(reportsDir).filePath(QStringLiteral("index.json")),
                    QJsonDocument(root).toJson(QJsonDocument::Indented),
                    nullptr);
}

struct AggregatedCaseStats {
    QString caseId;
    QString title;
    QString category;
    int totalRuns = 0;
    int passedRuns = 0;
    double avgCheckPct = 0.0;
    qint64 avgElapsedMs = 0;
    int avgSteps = 0;
    int avgToolErrors = 0;
    int avgTokens = 0;
    double avgCostUsd = -1.0;
    int bestDwgScore = -1;
};

QList<AggregatedCaseStats> aggregateCasesById(const AiEvalSuiteReport &suite)
{
    QMap<QString, QList<const AiEvalCaseReport *>> grouped;
    QStringList order;
    for (const auto &c : suite.cases) {
        if (c.skipped) continue;
        if (!grouped.contains(c.caseId)) {
            order.append(c.caseId);
        }
        grouped[c.caseId].append(&c);
    }
    QList<AggregatedCaseStats> out;
    for (const QString &cid : order) {
        const QList<const AiEvalCaseReport *> &list = grouped[cid];
        if (list.isEmpty()) continue;
        AggregatedCaseStats s;
        s.caseId = cid;
        s.title = list.first()->title;
        s.category = list.first()->category;
        s.totalRuns = list.size();
        double sumChk = 0.0;
        qint64 sumMs = 0;
        int sumSteps = 0;
        int sumErrs = 0;
        qint64 sumTok = 0;
        double sumCost = 0.0;
        int costCnt = 0;
        for (const AiEvalCaseReport *r : list) {
            if (r->passed) ++s.passedRuns;
            const double chkPct = (r->checksTotal > 0)
                ? (100.0 * r->checksPassed / r->checksTotal)
                : (r->passed ? 100.0 : 0.0);
            sumChk += chkPct;
            sumMs += r->elapsedMs;
            sumSteps += r->stepsCount;
            sumErrs += r->toolErrorsCount;
            sumTok += (r->promptTokens + r->completionTokens);
            if (r->costUsd >= 0.0) {
                sumCost += r->costUsd;
                ++costCnt;
            }
            if (r->dwgQualityScore >= 0) {
                s.bestDwgScore = qMax(s.bestDwgScore, r->dwgQualityScore);
            }
        }
        s.avgCheckPct = sumChk / list.size();
        s.avgElapsedMs = sumMs / list.size();
        s.avgSteps = qRound(double(sumSteps) / list.size());
        s.avgToolErrors = qRound(double(sumErrs) / list.size());
        s.avgTokens = qRound(double(sumTok) / list.size());
        s.avgCostUsd = costCnt > 0 ? (sumCost / costCnt) : -1.0;
        out.append(s);
    }
    return out;
}

} // namespace

QJsonObject AiEvalRunIndexEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("run_id"), runId},
        {QStringLiteral("json_path"), jsonPath},
        {QStringLiteral("markdown_path"), markdownPath},
        {QStringLiteral("run_dir"), runDir},
        {QStringLiteral("started_at"), startedAt},
        {QStringLiteral("finished_at"), finishedAt},
        {QStringLiteral("model"), modelName},
        {QStringLiteral("provider"), providerName},
        {QStringLiteral("tool_scope"), toolScope},
        {QStringLiteral("compact_tools"), compactTools},
        {QStringLiteral("reasoning_effort"), reasoningEffort},
        {QStringLiteral("run_tag"), runTag},
        {QStringLiteral("preset_id"), presetId},
        {QStringLiteral("git_commit"), gitCommit},
        {QStringLiteral("is_baseline"), isBaseline},
        {QStringLiteral("baseline_label"), baselineLabel},
        {QStringLiteral("repeat_count"), repeatCount},
        {QStringLiteral("total_cases"), totalCases},
        {QStringLiteral("passed_cases"), passedCases},
        {QStringLiteral("skipped_cases"), skippedCases},
        {QStringLiteral("pass_rate_pct"), roundTo1(passRatePct)},
        {QStringLiteral("quality_score_pct"), roundTo1(qualityScorePct)},
        {QStringLiteral("efficiency_index"), roundTo1(efficiencyIndex)},
        {QStringLiteral("total_elapsed_ms"), totalElapsedMs},
        {QStringLiteral("total_llm_elapsed_ms"), totalLlmElapsedMs},
        {QStringLiteral("total_tools_elapsed_ms"), totalToolsElapsedMs},
        {QStringLiteral("avg_ttft_ms"), avgTtftMs},
        {QStringLiteral("avg_tokens_per_sec"), roundTo1(avgTokensPerSec)},
        {QStringLiteral("total_prompt_tokens"), totalPromptTokens},
        {QStringLiteral("total_completion_tokens"), totalCompletionTokens},
        {QStringLiteral("total_cached_tokens"), totalCachedTokens},
        {QStringLiteral("total_cost_usd"), totalCostUsd >= 0.0 ? roundTo4(totalCostUsd) : -1.0},
        {QStringLiteral("cost_per_passed_case_usd"), costPerPassedCaseUsd >= 0.0 ? roundTo4(costPerPassedCaseUsd) : -1.0},
        {QStringLiteral("total_tool_calls"), totalToolCalls},
        {QStringLiteral("total_tool_errors"), totalToolErrors},
        {QStringLiteral("total_loop_breaker_blocks"), totalLoopBreakerBlocks},
        {QStringLiteral("total_reasoning_loop_aborts"), totalReasoningLoopAborts}
    };
}

AiEvalRunIndexEntry AiEvalRunIndexEntry::fromJson(const QJsonObject &obj)
{
    AiEvalRunIndexEntry e;
    e.runId = obj.value(QStringLiteral("run_id")).toString();
    e.jsonPath = obj.value(QStringLiteral("json_path")).toString();
    e.markdownPath = obj.value(QStringLiteral("markdown_path")).toString();
    e.runDir = obj.value(QStringLiteral("run_dir")).toString();
    e.startedAt = obj.value(QStringLiteral("started_at")).toString();
    e.finishedAt = obj.value(QStringLiteral("finished_at")).toString();
    e.modelName = obj.value(QStringLiteral("model")).toString();
    e.providerName = obj.value(QStringLiteral("provider")).toString();
    e.toolScope = obj.value(QStringLiteral("tool_scope")).toString();
    e.compactTools = obj.value(QStringLiteral("compact_tools")).toBool(false);
    e.reasoningEffort = obj.value(QStringLiteral("reasoning_effort")).toString();
    e.runTag = obj.value(QStringLiteral("run_tag")).toString();
    e.presetId = obj.value(QStringLiteral("preset_id")).toString();
    e.gitCommit = obj.value(QStringLiteral("git_commit")).toString();
    e.isBaseline = obj.value(QStringLiteral("is_baseline")).toBool(false);
    e.baselineLabel = obj.value(QStringLiteral("baseline_label")).toString();
    e.repeatCount = qMax(1, obj.value(QStringLiteral("repeat_count")).toInt(1));
    e.totalCases = obj.value(QStringLiteral("total_cases")).toInt(0);
    e.passedCases = obj.value(QStringLiteral("passed_cases")).toInt(0);
    e.skippedCases = obj.value(QStringLiteral("skipped_cases")).toInt(0);
    e.passRatePct = obj.value(QStringLiteral("pass_rate_pct")).toDouble(0.0);
    e.qualityScorePct = obj.value(QStringLiteral("quality_score_pct")).toDouble(0.0);
    e.efficiencyIndex = obj.value(QStringLiteral("efficiency_index")).toDouble(0.0);
    e.totalElapsedMs = static_cast<qint64>(obj.value(QStringLiteral("total_elapsed_ms")).toDouble(0.0));
    e.totalLlmElapsedMs = static_cast<qint64>(obj.value(QStringLiteral("total_llm_elapsed_ms")).toDouble(0.0));
    e.totalToolsElapsedMs = static_cast<qint64>(obj.value(QStringLiteral("total_tools_elapsed_ms")).toDouble(0.0));
    e.avgTtftMs = static_cast<qint64>(obj.value(QStringLiteral("avg_ttft_ms")).toDouble(-1.0));
    e.avgTokensPerSec = obj.value(QStringLiteral("avg_tokens_per_sec")).toDouble(0.0);
    e.totalPromptTokens = obj.value(QStringLiteral("total_prompt_tokens")).toInt(0);
    e.totalCompletionTokens = obj.value(QStringLiteral("total_completion_tokens")).toInt(0);
    e.totalCachedTokens = obj.value(QStringLiteral("total_cached_tokens")).toInt(0);
    e.totalCostUsd = obj.value(QStringLiteral("total_cost_usd")).toDouble(-1.0);
    e.costPerPassedCaseUsd = obj.value(QStringLiteral("cost_per_passed_case_usd")).toDouble(-1.0);
    e.totalToolCalls = obj.value(QStringLiteral("total_tool_calls")).toInt(0);
    e.totalToolErrors = obj.value(QStringLiteral("total_tool_errors")).toInt(0);
    e.totalLoopBreakerBlocks = obj.value(QStringLiteral("total_loop_breaker_blocks")).toInt(0);
    e.totalReasoningLoopAborts = obj.value(QStringLiteral("total_reasoning_loop_aborts")).toInt(0);
    return e;
}

AiEvalRunIndexEntry AiEvalRunIndexEntry::fromSuiteReport(const AiEvalSuiteReport &suite)
{
    AiEvalRunIndexEntry e;
    e.runId = suite.runId;
    e.jsonPath = suite.jsonReportPath;
    e.markdownPath = suite.markdownReportPath;
    e.runDir = suite.runDir;
    e.startedAt = suite.startedAt.isValid() ? suite.startedAt.toString(Qt::ISODate) : QString();
    e.finishedAt = suite.finishedAt.isValid() ? suite.finishedAt.toString(Qt::ISODate) : e.startedAt;
    e.modelName = suite.modelName;
    e.providerName = suite.providerName;
    e.toolScope = AiAgentService::toolScopeLabel(suite.toolScope);
    e.compactTools = suite.compactTools;
    e.reasoningEffort = AiLlmClient::reasoningEffortLabel(suite.reasoningEffort);
    e.runTag = suite.runTag;
    e.presetId = suite.presetId;
    e.gitCommit = suite.gitCommit;
    e.isBaseline = suite.isBaseline;
    e.baselineLabel = suite.baselineLabel;
    e.repeatCount = qMax(1, suite.repeatCount);
    e.totalCases = suite.cases.isEmpty() ? suite.totalCases : suite.cases.size();
    e.passedCases = suite.passedCases;
    e.skippedCases = suite.skippedCases;
    const int evalCnt = qMax(0, e.totalCases - e.skippedCases);
    e.passRatePct = evalCnt > 0 ? (100.0 * e.passedCases / evalCnt) : 0.0;
    e.qualityScorePct = suite.qualityScorePct;
    e.efficiencyIndex = suite.efficiencyIndex;
    e.totalElapsedMs = suite.totalElapsedMs;
    e.totalLlmElapsedMs = suite.totalLlmElapsedMs;
    e.totalToolsElapsedMs = suite.totalToolsElapsedMs;
    e.avgTtftMs = suite.avgTtftMs;
    e.avgTokensPerSec = suite.avgTokensPerSec;
    e.totalPromptTokens = suite.totalPromptTokens;
    e.totalCompletionTokens = suite.totalCompletionTokens;
    e.totalCachedTokens = suite.totalCachedTokens;
    e.totalCostUsd = suite.totalCostUsd;
    e.costPerPassedCaseUsd = suite.costPerPassedCaseUsd;
    e.totalToolCalls = suite.totalToolCalls;
    e.totalToolErrors = suite.totalToolErrors;
    e.totalLoopBreakerBlocks = suite.totalLoopBreakerBlocks;
    e.totalReasoningLoopAborts = suite.totalReasoningLoopAborts;
    return e;
}

QJsonObject AiEvalCaseDelta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("case_id"), caseId},
        {QStringLiteral("title"), title},
        {QStringLiteral("category"), category},
        {QStringLiteral("candidate_passed"), candidatePassed},
        {QStringLiteral("baseline_passed"), baselinePassed},
        {QStringLiteral("is_regression"), isRegression},
        {QStringLiteral("is_improvement"), isImprovement},
        {QStringLiteral("candidate_check_pct"), roundTo1(candidateCheckPct)},
        {QStringLiteral("baseline_check_pct"), roundTo1(baselineCheckPct)},
        {QStringLiteral("candidate_elapsed_ms"), candidateElapsedMs},
        {QStringLiteral("baseline_elapsed_ms"), baselineElapsedMs},
        {QStringLiteral("speed_ratio"), roundTo2(speedRatio)},
        {QStringLiteral("candidate_steps"), candidateSteps},
        {QStringLiteral("baseline_steps"), baselineSteps},
        {QStringLiteral("candidate_tool_errors"), candidateToolErrors},
        {QStringLiteral("baseline_tool_errors"), baselineToolErrors},
        {QStringLiteral("candidate_tokens"), candidateTokens},
        {QStringLiteral("baseline_tokens"), baselineTokens},
        {QStringLiteral("candidate_cost_usd"), candidateCostUsd >= 0.0 ? roundTo4(candidateCostUsd) : -1.0},
        {QStringLiteral("baseline_cost_usd"), baselineCostUsd >= 0.0 ? roundTo4(baselineCostUsd) : -1.0},
        {QStringLiteral("candidate_dwg_score"), candidateDwgScore},
        {QStringLiteral("baseline_dwg_score"), baselineDwgScore}
    };
}

QJsonObject AiEvalBaselineComparison::toJson() const
{
    QJsonArray arr;
    for (const auto &d : caseDeltas) {
        arr.append(d.toJson());
    }
    return QJsonObject{
        {QStringLiteral("candidate_run_id"), candidateRunId},
        {QStringLiteral("candidate_model"), candidateModel},
        {QStringLiteral("baseline_run_id"), baselineRunId},
        {QStringLiteral("baseline_label"), baselineLabel},
        {QStringLiteral("baseline_model"), baselineModel},
        {QStringLiteral("common_cases_count"), commonCasesCount},
        {QStringLiteral("regressions_count"), regressionsCount},
        {QStringLiteral("improvements_count"), improvementsCount},
        {QStringLiteral("candidate_pass_rate_pct"), roundTo1(candidatePassRatePct)},
        {QStringLiteral("baseline_pass_rate_pct"), roundTo1(baselinePassRatePct)},
        {QStringLiteral("delta_pass_rate_pct"), roundTo1(deltaPassRatePct)},
        {QStringLiteral("candidate_quality_pct"), roundTo1(candidateQualityPct)},
        {QStringLiteral("baseline_quality_pct"), roundTo1(baselineQualityPct)},
        {QStringLiteral("delta_quality_pct"), roundTo1(deltaQualityPct)},
        {QStringLiteral("speed_ratio_vs_baseline"), roundTo2(speedRatioVsBaseline)},
        {QStringLiteral("steps_ratio_vs_baseline"), roundTo2(stepsRatioVsBaseline)},
        {QStringLiteral("tokens_ratio_vs_baseline"), roundTo2(tokensRatioVsBaseline)},
        {QStringLiteral("candidate_cost_usd"), candidateCostUsd >= 0.0 ? roundTo4(candidateCostUsd) : -1.0},
        {QStringLiteral("baseline_cost_usd"), baselineCostUsd >= 0.0 ? roundTo4(baselineCostUsd) : -1.0},
        {QStringLiteral("cost_delta_usd"), roundTo4(costDeltaUsd)},
        {QStringLiteral("candidate_efficiency_index"), roundTo1(candidateEfficiencyIndex)},
        {QStringLiteral("baseline_efficiency_index"), roundTo1(baselineEfficiencyIndex)},
        {QStringLiteral("delta_efficiency_index"), roundTo1(deltaEfficiencyIndex)},
        {QStringLiteral("case_deltas"), arr}
    };
}

QString AiEvalStore::defaultCustomCasesDir()
{
    const QString base = AiEvalEngine::defaultReportsDir();
    const QString dir = QDir(base).filePath(QStringLiteral("custom_cases"));
    QDir().mkpath(dir);
    return dir;
}

QList<AiEvalCustomCaseSpec> AiEvalStore::loadCustomCases(const QString &dir)
{
    const QString root = dir.trimmed().isEmpty() ? defaultCustomCasesDir() : dir.trimmed();
    QDir d(root);
    if (!d.exists()) return {};

    const QFileInfoList files = d.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    QList<AiEvalCustomCaseSpec> out;
    QSet<QString> seenIds;
    for (const QFileInfo &fi : files) {
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
        if (!doc.isObject()) continue;
        AiEvalCustomCaseSpec spec;
        if (AiEvalCustomCaseSpec::fromJson(doc.object(), spec) && !seenIds.contains(spec.id)) {
            seenIds.insert(spec.id);
            out.append(spec);
        }
    }
    return out;
}

bool AiEvalStore::saveCustomCase(const AiEvalCustomCaseSpec &spec,
                                 const QString &dir,
                                 QString *pathOut,
                                 QString *errOut)
{
    if (spec.id.trimmed().isEmpty() || spec.prompts.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Пользовательский кейс должен содержать id и хотя бы один prompt.");
        return false;
    }
    const QString root = dir.trimmed().isEmpty() ? defaultCustomCasesDir() : dir.trimmed();
    QDir().mkpath(root);
    const QString safeId = sanitizeSlug(spec.id, QStringLiteral("custom_case"));
    const QString filePath = QDir(root).filePath(safeId + QStringLiteral(".json"));
    if (pathOut) *pathOut = filePath;
    return writeTextAtomic(filePath,
                           QJsonDocument(spec.toJson()).toJson(QJsonDocument::Indented),
                           errOut);
}

bool AiEvalStore::deleteCustomCase(const QString &caseId, const QString &dir)
{
    const QString root = dir.trimmed().isEmpty() ? defaultCustomCasesDir() : dir.trimmed();
    const QString safeId = sanitizeSlug(caseId, QString());
    if (safeId.isEmpty()) return false;
    bool removed = QFile::remove(QDir(root).filePath(safeId + QStringLiteral(".json")));
    if (!removed && safeId != caseId.trimmed()) {
        removed = QFile::remove(QDir(root).filePath(caseId.trimmed() + QStringLiteral(".json")));
    }
    return removed;
}

void AiEvalStore::recomputeDerivedMetrics(AiEvalSuiteReport &suite)
{
    int passed = 0;
    int skipped = 0;
    int evaluated = 0;
    int totalToolCalls = 0;
    int totalToolErrors = 0;
    int totalNorm = 0;
    int totalParseErrors = 0;
    int totalLoopBlocks = 0;
    int totalCotAborts = 0;
    int totalPromptTok = 0;
    int totalCompTok = 0;
    int totalCachedTok = 0;
    qint64 sumLlmMs = 0;
    qint64 sumToolsMs = 0;
    qint64 sumCaseElapsedMs = 0;
    int totalReasoningChars = 0;
    double sumCost = 0.0;
    bool hasAnyCost = false;
    double sumCaseCheckPct = 0.0;

    qint64 suiteTtftSum = 0;
    int suiteTtftCnt = 0;

    for (auto &c : suite.cases) {
        if (c.elapsedMs == 0 && (c.llmElapsedMs > 0 || c.toolsElapsedMs > 0)) {
            c.elapsedMs = c.llmElapsedMs + c.toolsElapsedMs;
        }
        if (c.llmElapsedMs == 0 && !c.llmTrace.isEmpty()) {
            for (const auto &lt : c.llmTrace) c.llmElapsedMs += qMax<qint64>(0, lt.latencyMs);
        }
        if (c.toolsElapsedMs == 0 && !c.trace.isEmpty()) {
            for (const auto &tt : c.trace) c.toolsElapsedMs += qMax<qint64>(0, tt.elapsedMs);
        }
        if (!c.llmTrace.isEmpty()) {
            qint64 ttftSum = 0;
            int ttftCnt = 0;
            int cacheSum = 0;
            int rChars = 0;
            double cCost = 0.0;
            bool cHasCost = false;
            int abortCnt = 0;
            for (const auto &lt : c.llmTrace) {
                if (lt.ttftMs >= 0) {
                    ttftSum += lt.ttftMs;
                    ++ttftCnt;
                }
                cacheSum += qMax(0, lt.cachedTokens);
                rChars += qMax(0, lt.reasoningChars);
                if (lt.costUsd >= 0.0) {
                    cCost += lt.costUsd;
                    cHasCost = true;
                }
                if (lt.reasoningLoopAborted) ++abortCnt;
            }
            if (ttftCnt > 0) c.avgTtftMs = ttftSum / ttftCnt;
            if (c.cachedTokens == 0 && cacheSum > 0) c.cachedTokens = cacheSum;
            if (c.reasoningChars == 0 && rChars > 0) c.reasoningChars = rChars;
            if (c.costUsd < 0.0 && cHasCost) c.costUsd = cCost;
            if (c.reasoningLoopAborts == 0 && abortCnt > 0) c.reasoningLoopAborts = abortCnt;
        }

        const qint64 genMs = c.llmElapsedMs > 0 ? c.llmElapsedMs : c.elapsedMs;
        if (c.completionTokens > 0 && genMs > 0) {
            c.tokensPerSec = (double(c.completionTokens) * 1000.0) / double(genMs);
        } else {
            c.tokensPerSec = 0.0;
        }

        if (c.skipped) {
            ++skipped;
            continue;
        }

        ++evaluated;
        if (c.passed) ++passed;
        totalToolCalls += c.toolCallsCount;
        totalToolErrors += c.toolErrorsCount;
        totalNorm += c.normalizedCallsCount;
        totalParseErrors += c.parseErrorsCount;
        totalLoopBlocks += c.loopBreakerBlocks;
        totalCotAborts += c.reasoningLoopAborts;
        totalPromptTok += c.promptTokens;
        totalCompTok += c.completionTokens;
        totalCachedTok += c.cachedTokens;
        sumLlmMs += c.llmElapsedMs;
        sumToolsMs += c.toolsElapsedMs;
        sumCaseElapsedMs += c.elapsedMs;
        totalReasoningChars += c.reasoningChars;
        if (c.costUsd >= 0.0) {
            sumCost += c.costUsd;
            hasAnyCost = true;
        }
        if (c.avgTtftMs >= 0) {
            suiteTtftSum += c.avgTtftMs;
            ++suiteTtftCnt;
        }
        const double caseChkPct = (c.checksTotal > 0)
            ? (100.0 * c.checksPassed / c.checksTotal)
            : (c.passed ? 100.0 : 0.0);
        sumCaseCheckPct += caseChkPct;
    }

    suite.totalCases = suite.cases.size();
    suite.passedCases = passed;
    suite.skippedCases = skipped;
    suite.totalToolCalls = totalToolCalls;
    suite.totalToolErrors = totalToolErrors;
    suite.totalNormalizedCalls = totalNorm;
    suite.totalParseErrors = totalParseErrors;
    suite.totalLoopBreakerBlocks = totalLoopBlocks;
    suite.totalReasoningLoopAborts = totalCotAborts;
    suite.totalPromptTokens = totalPromptTok;
    suite.totalCompletionTokens = totalCompTok;
    suite.totalCachedTokens = totalCachedTok;
    suite.totalCostUsd = hasAnyCost ? sumCost : -1.0;
    suite.totalLlmElapsedMs = sumLlmMs;
    suite.totalToolsElapsedMs = sumToolsMs;
    if (suite.totalElapsedMs <= 0 && sumCaseElapsedMs > 0) {
        suite.totalElapsedMs = sumCaseElapsedMs;
    }
    suite.avgTtftMs = suiteTtftCnt > 0 ? (suiteTtftSum / suiteTtftCnt) : -1;
    const qint64 denomGenMs = suite.totalLlmElapsedMs > 0 ? suite.totalLlmElapsedMs : suite.totalElapsedMs;
    suite.avgTokensPerSec = (suite.totalCompletionTokens > 0 && denomGenMs > 0)
        ? (double(suite.totalCompletionTokens) * 1000.0 / double(denomGenMs))
        : 0.0;
    suite.totalReasoningChars = totalReasoningChars;
    suite.qualityScorePct = evaluated > 0 ? (sumCaseCheckPct / evaluated) : 0.0;
    suite.costPerPassedCaseUsd = (hasAnyCost && passed > 0) ? (sumCost / passed) : -1.0;

    if (evaluated <= 0) {
        suite.efficiencyIndex = 0.0;
    } else {
        const double qComponent = 0.60 * suite.qualityScorePct;
        const double penalty = double(totalToolErrors + totalParseErrors * 2 + totalLoopBlocks * 3 + totalCotAborts * 3);
        const double denom = std::max(1.0, double(totalToolCalls + evaluated));
        const double reliabilityFactor = std::clamp(1.0 - (penalty / denom), 0.0, 1.0);
        const double relComponent = 20.0 * reliabilityFactor;
        const qint64 speedMs = suite.totalElapsedMs > 0 ? suite.totalElapsedMs : sumCaseElapsedMs;
        const double avgCaseSec = double(speedMs) / (1000.0 * evaluated);
        const double speedFactor = std::clamp(1.0 / (1.0 + (avgCaseSec / 45.0)), 0.0, 1.0);
        const double speedComponent = 20.0 * speedFactor;
        const double incidentDeduction = std::min(30.0, double(totalLoopBlocks * 5 + totalParseErrors * 3 + totalCotAborts * 4));
        suite.efficiencyIndex = std::clamp(qComponent + relComponent + speedComponent - incidentDeduction, 0.0, 100.0);
    }
}

AiEvalSuiteReport AiEvalStore::suiteReportFromJson(const QJsonObject &obj, const QString &sourceJsonPath)
{
    AiEvalSuiteReport s;
    s.schemaVersion = obj.value(QStringLiteral("schema_version")).toInt(1);
    s.runId = obj.value(QStringLiteral("run_id")).toString();
    if (s.runId.isEmpty() && !sourceJsonPath.isEmpty()) {
        const QFileInfo fi(sourceJsonPath);
        if (fi.fileName() == QLatin1String("report.json")) {
            s.runId = fi.dir().dirName();
        } else {
            s.runId = fi.completeBaseName();
        }
    }
    s.runTag = obj.value(QStringLiteral("run_tag")).toString();
    s.presetId = obj.value(QStringLiteral("preset_id")).toString();
    s.gitCommit = obj.value(QStringLiteral("git_commit")).toString();
    s.isBaseline = obj.value(QStringLiteral("is_baseline")).toBool(false);
    s.baselineLabel = obj.value(QStringLiteral("baseline_label")).toString();
    s.repeatCount = qMax(1, obj.value(QStringLiteral("repeat_count")).toInt(1));

    s.modelName = obj.value(QStringLiteral("model")).toString();
    s.providerName = obj.value(QStringLiteral("provider")).toString();
    s.toolScope = parseToolScope(obj.value(QStringLiteral("tool_scope")).toString());
    s.compactTools = obj.value(QStringLiteral("compact_tools")).toBool(false);
    s.supportsVision = obj.value(QStringLiteral("supports_vision")).toBool(false);
    s.reasoningEffort = parseReasoningEffort(obj.value(QStringLiteral("reasoning_effort")).toString());

    const QString startedStr = obj.value(QStringLiteral("started_at")).toString();
    const QString finishedStr = obj.value(QStringLiteral("finished_at")).toString();
    if (!startedStr.isEmpty()) s.startedAt = QDateTime::fromString(startedStr, Qt::ISODate);
    if (!finishedStr.isEmpty()) s.finishedAt = QDateTime::fromString(finishedStr, Qt::ISODate);

    s.totalElapsedMs = static_cast<qint64>(obj.value(QStringLiteral("total_elapsed_ms")).toDouble(0.0));
    s.jsonReportPath = sourceJsonPath;
    if (!sourceJsonPath.isEmpty()) {
        const QFileInfo fi(sourceJsonPath);
        s.runDir = fi.absolutePath();
        const QString mdCand = (fi.fileName() == QLatin1String("report.json"))
            ? fi.dir().filePath(QStringLiteral("report.md"))
            : fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".md"));
        if (QFileInfo::exists(mdCand)) {
            s.markdownReportPath = mdCand;
        }
    }

    for (const QJsonValue &cv : obj.value(QStringLiteral("cases")).toArray()) {
        const QJsonObject co = cv.toObject();
        AiEvalCaseReport c;
        c.caseId = co.value(QStringLiteral("case_id")).toString();
        c.title = co.value(QStringLiteral("title")).toString();
        c.category = co.value(QStringLiteral("category")).toString();
        for (const QJsonValue &pv : co.value(QStringLiteral("user_prompts")).toArray()) {
            c.userPrompts.append(pv.toString());
        }
        c.repeatIndex = qMax(1, co.value(QStringLiteral("repeat_index")).toInt(1));
        c.repeatTotal = qMax(1, co.value(QStringLiteral("repeat_total")).toInt(1));
        c.passed = co.value(QStringLiteral("passed")).toBool(false);
        c.skipped = co.value(QStringLiteral("skipped")).toBool(false);
        c.skipOrFatalError = co.value(QStringLiteral("fatal_error")).toString();
        c.checksPassed = co.value(QStringLiteral("checks_passed")).toInt(0);
        c.checksTotal = co.value(QStringLiteral("checks_total")).toInt(0);
        for (const QJsonValue &chv : co.value(QStringLiteral("checks")).toArray()) {
            const QJsonObject cho = chv.toObject();
            c.checks.append({
                cho.value(QStringLiteral("name")).toString(),
                cho.value(QStringLiteral("passed")).toBool(false),
                cho.value(QStringLiteral("detail")).toString()
            });
        }
        c.stepsCount = co.value(QStringLiteral("steps")).toInt(0);
        c.toolCallsCount = co.value(QStringLiteral("tool_calls")).toInt(0);
        c.toolErrorsCount = co.value(QStringLiteral("tool_errors")).toInt(0);
        c.normalizedCallsCount = co.value(QStringLiteral("normalized_calls")).toInt(0);
        c.parseErrorsCount = co.value(QStringLiteral("parse_errors")).toInt(0);
        c.loopBreakerBlocks = co.value(QStringLiteral("loop_breaker_blocks")).toInt(0);
        c.reasoningLoopAborts = co.value(QStringLiteral("reasoning_loop_aborts")).toInt(0);
        for (const QJsonValue &gv : co.value(QStringLiteral("activated_groups")).toArray()) {
            c.activatedGroups.append(gv.toString());
        }
        for (const QJsonValue &sn : co.value(QStringLiteral("schema_recovery_notes")).toArray()) {
            c.schemaRecoveryNotes.append(sn.toString());
        }
        c.promptTokens = co.value(QStringLiteral("prompt_tokens")).toInt(0);
        c.completionTokens = co.value(QStringLiteral("completion_tokens")).toInt(0);
        c.cachedTokens = co.value(QStringLiteral("cached_tokens")).toInt(0);
        c.costUsd = co.value(QStringLiteral("cost_usd")).toDouble(-1.0);
        c.elapsedMs = static_cast<qint64>(co.value(QStringLiteral("elapsed_ms")).toDouble(0.0));
        c.llmElapsedMs = static_cast<qint64>(co.value(QStringLiteral("llm_elapsed_ms")).toDouble(0.0));
        c.toolsElapsedMs = static_cast<qint64>(co.value(QStringLiteral("tools_elapsed_ms")).toDouble(0.0));
        c.avgTtftMs = static_cast<qint64>(co.value(QStringLiteral("avg_ttft_ms")).toDouble(-1.0));
        c.tokensPerSec = co.value(QStringLiteral("tokens_per_sec")).toDouble(0.0);
        c.reasoningChars = co.value(QStringLiteral("reasoning_chars")).toInt(0);
        c.dwgQualityScore = co.value(QStringLiteral("dwg_quality_score")).toInt(-1);
        c.dwgPaperCollisions = co.value(QStringLiteral("dwg_paper_collisions")).toInt(-1);
        c.dwgRebuildCount = co.value(QStringLiteral("dwg_rebuild_count")).toInt(0);
        c.finalAnswer = co.value(QStringLiteral("final_answer")).toString();
        for (const QJsonValue &ap : co.value(QStringLiteral("generated_artifacts")).toArray()) {
            c.generatedArtifacts.append(ap.toString());
        }
        for (const QJsonValue &tv : co.value(QStringLiteral("trace")).toArray()) {
            const QJsonObject to = tv.toObject();
            AiEvalToolTrace t;
            t.turnIndex = to.value(QStringLiteral("turn")).toInt(0);
            t.stepIndex = to.value(QStringLiteral("step")).toInt(0);
            t.toolName = to.value(QStringLiteral("tool")).toString();
            t.rawArgs = to.value(QStringLiteral("raw_args")).toObject();
            for (const QJsonValue &nv : to.value(QStringLiteral("normalization")).toArray()) {
                t.normalizationNotes.append(nv.toString());
            }
            t.ok = to.value(QStringLiteral("ok")).toBool(false);
            t.blockedBySandbox = to.value(QStringLiteral("blocked_by_sandbox")).toBool(false);
            t.resultSummary = to.value(QStringLiteral("result_summary")).toString();
            t.errorText = to.value(QStringLiteral("error")).toString();
            t.elapsedMs = static_cast<qint64>(to.value(QStringLiteral("elapsed_ms")).toDouble(0.0));
            c.trace.append(t);
        }
        for (const QJsonValue &lv : co.value(QStringLiteral("llm_trace")).toArray()) {
            const QJsonObject lo = lv.toObject();
            AiEvalLlmCallTrace lt;
            lt.turnIndex = lo.value(QStringLiteral("turn")).toInt(0);
            lt.stepIndex = lo.value(QStringLiteral("step")).toInt(0);
            lt.ttftMs = static_cast<qint64>(lo.value(QStringLiteral("ttft_ms")).toDouble(-1.0));
            lt.latencyMs = static_cast<qint64>(lo.value(QStringLiteral("latency_ms")).toDouble(0.0));
            lt.promptTokens = lo.value(QStringLiteral("prompt_tokens")).toInt(0);
            lt.completionTokens = lo.value(QStringLiteral("completion_tokens")).toInt(0);
            lt.cachedTokens = lo.value(QStringLiteral("cached_tokens")).toInt(0);
            lt.costUsd = lo.value(QStringLiteral("cost_usd")).toDouble(-1.0);
            lt.reasoningChars = lo.value(QStringLiteral("reasoning_chars")).toInt(0);
            lt.reasoningSnippet = lo.value(QStringLiteral("reasoning_snippet")).toString();
            lt.toolCallsReturned = lo.value(QStringLiteral("tool_calls_returned")).toInt(0);
            lt.reasoningLoopAborted = lo.value(QStringLiteral("reasoning_loop_aborted")).toBool(false);
            lt.loopAbortReason = lo.value(QStringLiteral("loop_abort_reason")).toString();
            lt.ok = lo.value(QStringLiteral("ok")).toBool(true);
            lt.errorText = lo.value(QStringLiteral("error")).toString();
            c.llmTrace.append(lt);
        }
        s.cases.append(c);
    }

    recomputeDerivedMetrics(s);
    return s;
}

bool AiEvalStore::saveRun(AiEvalSuiteReport &suite, const QString &reportsDir, QString *errOut)
{
    const QString root = reportsDir.trimmed().isEmpty() ? AiEvalEngine::defaultReportsDir() : reportsDir.trimmed();
    QDir().mkpath(root);

    if (!suite.startedAt.isValid()) {
        suite.startedAt = QDateTime::currentDateTime();
    }
    if (!suite.finishedAt.isValid()) {
        suite.finishedAt = QDateTime::currentDateTime();
    }
    recomputeDerivedMetrics(suite);

    if (suite.runId.trimmed().isEmpty()) {
        const QString stamp = suite.finishedAt.toString(QStringLiteral("yyyyMMdd_HHmmss"));
        const QString safeModel = sanitizeSlug(suite.modelName, QStringLiteral("model")).left(36);
        const QString hex = QUuid::createUuid().toString(QUuid::Id128).left(4);
        suite.runId = QStringLiteral("%1_%2_%3").arg(stamp, safeModel, hex);
    }

    const QString runDir = QDir(root).filePath(QStringLiteral("runs/%1").arg(suite.runId));
    QDir().mkpath(runDir);
    suite.runDir = QDir::toNativeSeparators(runDir);
    suite.jsonReportPath = QDir::toNativeSeparators(QDir(runDir).filePath(QStringLiteral("report.json")));
    suite.markdownReportPath = QDir::toNativeSeparators(QDir(runDir).filePath(QStringLiteral("report.md")));

    if (!writeTextAtomic(suite.markdownReportPath, AiEvalEngine::renderMarkdownReport(suite).toUtf8(), errOut)) {
        return false;
    }
    const QJsonObject repObj = AiEvalEngine::suiteReportToJson(suite);
    if (!writeTextAtomic(suite.jsonReportPath, QJsonDocument(repObj).toJson(QJsonDocument::Indented), errOut)) {
        return false;
    }

    QList<AiEvalRunIndexEntry> entries = listRuns(root);
    const QString cleanJson = QDir::cleanPath(suite.jsonReportPath).toLower();
    bool replaced = false;
    const AiEvalRunIndexEntry newEntry = AiEvalRunIndexEntry::fromSuiteReport(suite);
    for (int i = 0; i < entries.size(); ++i) {
        if (entries[i].runId == newEntry.runId ||
            QDir::cleanPath(entries[i].jsonPath).toLower() == cleanJson) {
            entries[i] = newEntry;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        entries.prepend(newEntry);
    }
    std::sort(entries.begin(), entries.end(), [](const AiEvalRunIndexEntry &a, const AiEvalRunIndexEntry &b) {
        return a.finishedAt > b.finishedAt;
    });
    updateIndexFile(root, entries);
    return true;
}

QList<AiEvalRunIndexEntry> AiEvalStore::listRuns(const QString &reportsDir)
{
    const QString root = reportsDir.trimmed().isEmpty() ? AiEvalEngine::defaultReportsDir() : reportsDir.trimmed();
    QDir dir(root);
    if (!dir.exists()) return {};

    QList<AiEvalRunIndexEntry> out;
    QSet<QString> seenPaths;

    const QString indexPath = dir.filePath(QStringLiteral("index.json"));
    if (QFileInfo::exists(indexPath)) {
        QFile f(indexPath);
        if (f.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
            for (const QJsonValue &rv : doc.object().value(QStringLiteral("runs")).toArray()) {
                const AiEvalRunIndexEntry e = AiEvalRunIndexEntry::fromJson(rv.toObject());
                const QString clean = QDir::cleanPath(e.jsonPath).toLower();
                if (!e.jsonPath.isEmpty() && QFileInfo::exists(e.jsonPath) && !seenPaths.contains(clean)) {
                    seenPaths.insert(clean);
                    out.append(e);
                }
            }
        }
    }

    auto ingestJsonFile = [&](const QString &filePath) {
        const QString clean = QDir::cleanPath(filePath).toLower();
        if (seenPaths.contains(clean)) return;
        AiEvalSuiteReport rep;
        if (!loadRun(filePath, rep)) return;
        seenPaths.insert(clean);
        out.append(AiEvalRunIndexEntry::fromSuiteReport(rep));
    };

    const QString runsDir = dir.filePath(QStringLiteral("runs"));
    if (QDir(runsDir).exists()) {
        QDirIterator it(runsDir, QStringList{QStringLiteral("report.json")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            ingestJsonFile(it.next());
        }
    }

    const QFileInfoList legacyFiles = dir.entryInfoList(QStringList{QStringLiteral("eval_report_*.json")}, QDir::Files, QDir::Time);
    for (const QFileInfo &fi : legacyFiles) {
        ingestJsonFile(fi.absoluteFilePath());
    }

    std::sort(out.begin(), out.end(), [](const AiEvalRunIndexEntry &a, const AiEvalRunIndexEntry &b) {
        return a.finishedAt > b.finishedAt;
    });
    return out;
}

bool AiEvalStore::loadRun(const QString &jsonPath, AiEvalSuiteReport &out, QString *errOut)
{
    QFile f(jsonPath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть отчёт прогона: %1").arg(jsonPath);
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) *errOut = QStringLiteral("Невалидный JSON отчёта (%1): %2").arg(jsonPath, pe.errorString());
        return false;
    }
    out = suiteReportFromJson(doc.object(), jsonPath);
    return !out.cases.isEmpty() || !out.runId.isEmpty();
}

bool AiEvalStore::setRunBaseline(const QString &jsonPath,
                                 bool isBaseline,
                                 const QString &baselineLabel,
                                 QString *errOut)
{
    AiEvalSuiteReport rep;
    if (!loadRun(jsonPath, rep, errOut)) {
        return false;
    }
    rep.isBaseline = isBaseline;
    rep.baselineLabel = isBaseline
        ? (baselineLabel.trimmed().isEmpty() ? rep.modelName : baselineLabel.trimmed())
        : QString();

    const QJsonObject repObj = AiEvalEngine::suiteReportToJson(rep);
    if (!writeTextAtomic(jsonPath, QJsonDocument(repObj).toJson(QJsonDocument::Indented), errOut)) {
        return false;
    }
    if (!rep.markdownReportPath.isEmpty()) {
        writeTextAtomic(rep.markdownReportPath, AiEvalEngine::renderMarkdownReport(rep).toUtf8(), nullptr);
    }

    const QString reportsRoot = resolveReportsRootForJson(jsonPath);
    QList<AiEvalRunIndexEntry> entries = listRuns(reportsRoot);
    const QString cleanJson = QDir::cleanPath(jsonPath).toLower();
    const AiEvalRunIndexEntry updated = AiEvalRunIndexEntry::fromSuiteReport(rep);
    bool found = false;
    for (int i = 0; i < entries.size(); ++i) {
        if (QDir::cleanPath(entries[i].jsonPath).toLower() == cleanJson) {
            entries[i] = updated;
            found = true;
            break;
        }
    }
    if (!found) entries.prepend(updated);
    updateIndexFile(reportsRoot, entries);
    return true;
}

bool AiEvalStore::deleteRun(const QString &jsonPath, const QString &reportsDir, QString *errOut)
{
    const QString trimmedPath = jsonPath.trimmed();
    if (trimmedPath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан путь к отчёту прогона.");
        return false;
    }
    const QString root = reportsDir.trimmed().isEmpty()
        ? resolveReportsRootForJson(trimmedPath)
        : reportsDir.trimmed();
    const QString cleanRoot = QDir::cleanPath(QFileInfo(root).absoluteFilePath());
    const QString cleanJson = QDir::cleanPath(QFileInfo(trimmedPath).absoluteFilePath());
    const QString rootPrefix = cleanRoot.endsWith(QLatin1Char('/')) ? cleanRoot : (cleanRoot + QLatin1Char('/'));
    if (!cleanJson.startsWith(rootPrefix, Qt::CaseInsensitive)) {
        if (errOut) *errOut = QStringLiteral("Отказано в удалении файла за пределами каталога отчётов.");
        return false;
    }

    const QFileInfo fi(cleanJson);
    const QString runsRoot = QDir::cleanPath(QDir(cleanRoot).filePath(QStringLiteral("runs")));
    const QString runsPrefix = runsRoot.endsWith(QLatin1Char('/')) ? runsRoot : (runsRoot + QLatin1Char('/'));
    const QString parentPath = QDir::cleanPath(fi.absolutePath());

    if (fi.fileName().compare(QLatin1String("report.json"), Qt::CaseInsensitive) == 0 &&
        parentPath.startsWith(runsPrefix, Qt::CaseInsensitive) &&
        parentPath.size() > runsPrefix.size()) {
        QDir runDir(parentPath);
        if (runDir.exists() && !runDir.removeRecursively()) {
            if (errOut) *errOut = QStringLiteral("Не удалось удалить каталог прогона: %1").arg(parentPath);
            return false;
        }
    } else {
        if (QFileInfo::exists(cleanJson) && !QFile::remove(cleanJson)) {
            if (errOut) *errOut = QStringLiteral("Не удалось удалить файл отчёта: %1").arg(cleanJson);
            return false;
        }
        const QString mdSibling = fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".md"));
        if (QFileInfo::exists(mdSibling)) {
            QFile::remove(mdSibling);
        }
    }

    const QList<AiEvalRunIndexEntry> remaining = listRuns(cleanRoot);
    updateIndexFile(cleanRoot, remaining);
    return true;
}

AiEvalBaselineComparison AiEvalStore::compareAgainstBaseline(const AiEvalSuiteReport &candidate,
                                                             const AiEvalSuiteReport &baseline)
{
    AiEvalBaselineComparison cmp;
    cmp.candidateRunId = candidate.runId;
    cmp.candidateModel = candidate.modelName;
    cmp.baselineRunId = baseline.runId;
    cmp.baselineLabel = baseline.baselineLabel.isEmpty() ? baseline.modelName : baseline.baselineLabel;
    cmp.baselineModel = baseline.modelName;
    cmp.candidateEfficiencyIndex = candidate.efficiencyIndex;
    cmp.baselineEfficiencyIndex = baseline.efficiencyIndex;
    cmp.deltaEfficiencyIndex = candidate.efficiencyIndex - baseline.efficiencyIndex;

    const QList<AggregatedCaseStats> candList = aggregateCasesById(candidate);
    const QList<AggregatedCaseStats> baseList = aggregateCasesById(baseline);

    QHash<QString, AggregatedCaseStats> baseMap;
    for (const auto &b : baseList) {
        baseMap.insert(b.caseId, b);
    }

    int candPassCommon = 0;
    int basePassCommon = 0;
    double candCheckSum = 0.0;
    double baseCheckSum = 0.0;
    qint64 candMsSum = 0;
    qint64 baseMsSum = 0;
    int candStepsSum = 0;
    int baseStepsSum = 0;
    qint64 candTokSum = 0;
    qint64 baseTokSum = 0;
    double candCostSum = 0.0;
    double baseCostSum = 0.0;
    bool candHasCost = false;
    bool baseHasCost = false;

    for (const auto &c : candList) {
        if (!baseMap.contains(c.caseId)) continue;
        const auto &b = baseMap[c.caseId];
        ++cmp.commonCasesCount;

        AiEvalCaseDelta d;
        d.caseId = c.caseId;
        d.title = c.title.isEmpty() ? b.title : c.title;
        d.category = c.category.isEmpty() ? b.category : c.category;
        d.candidatePassed = (c.passedRuns == c.totalRuns && c.totalRuns > 0);
        d.baselinePassed = (b.passedRuns == b.totalRuns && b.totalRuns > 0);
        d.isRegression = d.baselinePassed && !d.candidatePassed;
        d.isImprovement = !d.baselinePassed && d.candidatePassed;
        d.candidateCheckPct = c.avgCheckPct;
        d.baselineCheckPct = b.avgCheckPct;
        d.candidateElapsedMs = c.avgElapsedMs;
        d.baselineElapsedMs = b.avgElapsedMs;
        d.speedRatio = (c.avgElapsedMs > 0 && b.avgElapsedMs > 0)
            ? (double(b.avgElapsedMs) / double(c.avgElapsedMs))
            : 0.0;
        d.candidateSteps = c.avgSteps;
        d.baselineSteps = b.avgSteps;
        d.candidateToolErrors = c.avgToolErrors;
        d.baselineToolErrors = b.avgToolErrors;
        d.candidateTokens = c.avgTokens;
        d.baselineTokens = b.avgTokens;
        d.candidateCostUsd = c.avgCostUsd;
        d.baselineCostUsd = b.avgCostUsd;
        d.candidateDwgScore = c.bestDwgScore;
        d.baselineDwgScore = b.bestDwgScore;

        if (d.isRegression) ++cmp.regressionsCount;
        if (d.isImprovement) ++cmp.improvementsCount;
        if (d.candidatePassed) ++candPassCommon;
        if (d.baselinePassed) ++basePassCommon;
        candCheckSum += d.candidateCheckPct;
        baseCheckSum += d.baselineCheckPct;
        candMsSum += d.candidateElapsedMs;
        baseMsSum += d.baselineElapsedMs;
        candStepsSum += d.candidateSteps;
        baseStepsSum += d.baselineSteps;
        candTokSum += d.candidateTokens;
        baseTokSum += d.baselineTokens;
        if (d.candidateCostUsd >= 0.0) {
            candCostSum += d.candidateCostUsd;
            candHasCost = true;
        }
        if (d.baselineCostUsd >= 0.0) {
            baseCostSum += d.baselineCostUsd;
            baseHasCost = true;
        }

        cmp.caseDeltas.append(d);
    }

    if (cmp.commonCasesCount > 0) {
        cmp.candidatePassRatePct = (100.0 * candPassCommon) / cmp.commonCasesCount;
        cmp.baselinePassRatePct = (100.0 * basePassCommon) / cmp.commonCasesCount;
        cmp.deltaPassRatePct = cmp.candidatePassRatePct - cmp.baselinePassRatePct;
        cmp.candidateQualityPct = candCheckSum / cmp.commonCasesCount;
        cmp.baselineQualityPct = baseCheckSum / cmp.commonCasesCount;
        cmp.deltaQualityPct = cmp.candidateQualityPct - cmp.baselineQualityPct;
        cmp.speedRatioVsBaseline = (candMsSum > 0 && baseMsSum > 0) ? (double(baseMsSum) / double(candMsSum)) : 0.0;
        cmp.stepsRatioVsBaseline = (baseStepsSum > 0) ? (double(candStepsSum) / double(baseStepsSum)) : 0.0;
        cmp.tokensRatioVsBaseline = (baseTokSum > 0) ? (double(candTokSum) / double(baseTokSum)) : 0.0;
        cmp.candidateCostUsd = candHasCost ? candCostSum : -1.0;
        cmp.baselineCostUsd = baseHasCost ? baseCostSum : -1.0;
        cmp.costDeltaUsd = (candHasCost && baseHasCost) ? (candCostSum - baseCostSum) : 0.0;
    }

    return cmp;
}

QString AiEvalStore::renderBaselineComparisonMarkdown(const AiEvalBaselineComparison &cmp)
{
    QString md;
    md += QStringLiteral("# Сравнение прогона с эталоном\n\n");
    md += QStringLiteral("- **Кандидат:** `%1` (run `%2`)\n").arg(cmp.candidateModel, cmp.candidateRunId);
    md += QStringLiteral("- **Эталон:** **%1** (`%2`, run `%3`)\n")
              .arg(cmp.baselineLabel, cmp.baselineModel, cmp.baselineRunId);
    md += QStringLiteral("- **Общих кейсов:** %1 · **Улучшений:** +%2 · **Регрессий:** -%3\n\n")
              .arg(cmp.commonCasesCount).arg(cmp.improvementsCount).arg(cmp.regressionsCount);

    md += QStringLiteral("| Метрика | Кандидат | Эталон | Дельта |\n");
    md += QStringLiteral("|---|---:|---:|---:|\n");
    auto fmtSigned = [](double v, const QString &suffix = QString()) -> QString {
        return QStringLiteral("%1%2%3")
            .arg(v >= 0.0 ? QStringLiteral("+") : QString())
            .arg(QString::number(v, 'f', 1))
            .arg(suffix);
    };
    md += QStringLiteral("| Pass Rate | %1% | %2% | **%3** |\n")
              .arg(QString::number(cmp.candidatePassRatePct, 'f', 1),
                   QString::number(cmp.baselinePassRatePct, 'f', 1),
                   fmtSigned(cmp.deltaPassRatePct, QStringLiteral("%")));
    md += QStringLiteral("| Качество проверок | %1% | %2% | **%3** |\n")
              .arg(QString::number(cmp.candidateQualityPct, 'f', 1),
                   QString::number(cmp.baselineQualityPct, 'f', 1),
                   fmtSigned(cmp.deltaQualityPct, QStringLiteral("%")));
    md += QStringLiteral("| Индекс эффективности | %1 | %2 | **%3** |\n")
              .arg(QString::number(cmp.candidateEfficiencyIndex, 'f', 1),
                   QString::number(cmp.baselineEfficiencyIndex, 'f', 1),
                   fmtSigned(cmp.deltaEfficiencyIndex));
    md += QStringLiteral("| Скорость vs эталон | — | — | **%1×** |\n")
              .arg(QString::number(cmp.speedRatioVsBaseline, 'f', 2));
    md += QStringLiteral("| Шаги vs эталон | — | — | %1× |\n")
              .arg(QString::number(cmp.stepsRatioVsBaseline, 'f', 2));
    md += QStringLiteral("| Токены vs эталон | — | — | %1× |\n\n")
              .arg(QString::number(cmp.tokensRatioVsBaseline, 'f', 2));

    if (!cmp.caseDeltas.isEmpty()) {
        md += QStringLiteral("## По кейсам\n\n");
        md += QStringLiteral("| Кейс | Кандидат | Эталон | Итог Δ | Время (кан / эт) | Шаги | Токены |\n");
        md += QStringLiteral("|---|---:|---:|:---:|---|---:|---:|\n");
        for (const auto &d : cmp.caseDeltas) {
            const QString deltaIcon = d.isRegression
                ? QStringLiteral("🔻 РЕГРЕСС")
                : (d.isImprovement ? QStringLiteral("🔺 УЛУЧШ.") : (d.candidatePassed ? QStringLiteral("✅ ОК") : QStringLiteral("❌ FAIL")));
            md += QStringLiteral("| `%1` | %2% | %3% | %4 | %5 с / %6 с (%7×) | %8 / %9 | %10 / %11 |\n")
                      .arg(d.caseId)
                      .arg(QString::number(d.candidateCheckPct, 'f', 0))
                      .arg(QString::number(d.baselineCheckPct, 'f', 0))
                      .arg(deltaIcon)
                      .arg(QString::number(d.candidateElapsedMs / 1000.0, 'f', 1))
                      .arg(QString::number(d.baselineElapsedMs / 1000.0, 'f', 1))
                      .arg(QString::number(d.speedRatio, 'f', 2))
                      .arg(d.candidateSteps).arg(d.baselineSteps)
                      .arg(d.candidateTokens).arg(d.baselineTokens);
        }
    }
    return md;
}

QString AiEvalStore::exportRunsCsv(const QList<AiEvalRunIndexEntry> &runs)
{
    QStringList lines;
    lines << QStringLiteral("run_id,finished_at,is_baseline,baseline_label,model,provider,tool_scope,compact_tools,reasoning_effort,preset_id,run_tag,git_commit,passed_cases,skipped_cases,total_cases,pass_rate_pct,quality_score_pct,efficiency_index,total_elapsed_ms,total_llm_elapsed_ms,total_tools_elapsed_ms,avg_ttft_ms,avg_tokens_per_sec,total_prompt_tokens,total_completion_tokens,total_cached_tokens,total_cost_usd,cost_per_passed_case_usd,total_tool_calls,total_tool_errors,total_loop_breaker_blocks,total_reasoning_loop_aborts");
    for (const auto &r : runs) {
        QStringList cols{
            csvEscape(r.runId),
            csvEscape(r.finishedAt),
            r.isBaseline ? QStringLiteral("true") : QStringLiteral("false"),
            csvEscape(r.baselineLabel),
            csvEscape(r.modelName),
            csvEscape(r.providerName),
            csvEscape(r.toolScope),
            r.compactTools ? QStringLiteral("true") : QStringLiteral("false"),
            csvEscape(r.reasoningEffort),
            csvEscape(r.presetId),
            csvEscape(r.runTag),
            csvEscape(r.gitCommit),
            QString::number(r.passedCases),
            QString::number(r.skippedCases),
            QString::number(r.totalCases),
            QString::number(r.passRatePct, 'f', 1),
            QString::number(r.qualityScorePct, 'f', 1),
            QString::number(r.efficiencyIndex, 'f', 1),
            QString::number(r.totalElapsedMs),
            QString::number(r.totalLlmElapsedMs),
            QString::number(r.totalToolsElapsedMs),
            QString::number(r.avgTtftMs),
            QString::number(r.avgTokensPerSec, 'f', 1),
            QString::number(r.totalPromptTokens),
            QString::number(r.totalCompletionTokens),
            QString::number(r.totalCachedTokens),
            QString::number(r.totalCostUsd, 'f', 4),
            QString::number(r.costPerPassedCaseUsd, 'f', 4),
            QString::number(r.totalToolCalls),
            QString::number(r.totalToolErrors),
            QString::number(r.totalLoopBreakerBlocks),
            QString::number(r.totalReasoningLoopAborts)
        };
        lines << cols.join(QLatin1Char(','));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}
