#include "AiQualityObserver.h"

#include "AiQualityReportUtils.h"
#include "AiRuntimeTelemetry.h"
#include "runtime/AiAgentRunner.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <algorithm>

namespace {

bool looksLikeHeavyBase64(const QString &s)
{
    if (s.size() < 512) return false;
    if (s.startsWith(QLatin1String("data:"), Qt::CaseInsensitive) &&
        s.contains(QLatin1String(";base64,"), Qt::CaseInsensitive)) {
        return true;
    }
    int sampleLen = qMin<int>(256, s.size());
    int b64Chars = 0;
    for (int i = 0; i < sampleLen; ++i) {
        const ushort u = s.at(i).unicode();
        if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
            (u >= '0' && u <= '9') || u == '+' || u == '/' || u == '=' || u == '-' || u == '_') {
            ++b64Chars;
        } else if (u == ' ' || u == '\n' || u == '\r' || u == '\t') {
            return false;
        }
    }
    return b64Chars >= (sampleLen * 95) / 100;
}

bool isBinaryPayloadKey(const QString &k)
{
    const QString low = k.trimmed().toLower();
    return low == QLatin1String("base64") ||
           low.endsWith(QLatin1String("_base64")) ||
           low == QLatin1String("inline_data") ||
           low == QLatin1String("image_url") ||
           low == QLatin1String("raw_bytes") ||
           low == QLatin1String("thumbnail_png");
}

QString sanitizeAndMaskString(const QString &raw,
                              int maxChars,
                              bool shouldDlp,
                              AiDlpVault *dlp,
                              const QStringList &customTerms,
                              int *totalRedactions)
{
    if (raw.isEmpty()) return raw;
    if (looksLikeHeavyBase64(raw)) {
        return QStringLiteral("[binary/base64 len=%1]").arg(raw.size());
    }
    QString s = raw;
    if (maxChars > 0 && s.size() > maxChars) {
        const int extra = s.size() - maxChars;
        s = s.left(maxChars) + QStringLiteral("… [+%1 chars]").arg(extra);
    }
    if (shouldDlp && dlp) {
        int r = 0;
        s = dlp->maskText(s, customTerms, &r);
        if (totalRedactions) *totalRedactions += r;
    }
    return s;
}

QJsonValue sanitizeJsonForBlackbox(const QJsonValue &val,
                                   int depth,
                                   int maxStrChars,
                                   bool shouldDlp,
                                   AiDlpVault *dlp,
                                   const QStringList &customTerms,
                                   int *totalRedactions)
{
    if (depth > 6) {
        return QStringLiteral("[max_depth]");
    }
    if (val.isString()) {
        return sanitizeAndMaskString(val.toString(), maxStrChars, shouldDlp, dlp, customTerms, totalRedactions);
    }
    if (val.isArray()) {
        const QJsonArray src = val.toArray();
        QJsonArray dst;
        const int limit = qMin<int>(48, src.size());
        for (int i = 0; i < limit; ++i) {
            dst.append(sanitizeJsonForBlackbox(src.at(i), depth + 1, maxStrChars, shouldDlp, dlp, customTerms, totalRedactions));
        }
        if (src.size() > limit) {
            dst.append(QStringLiteral("[+%1 more items]").arg(src.size() - limit));
        }
        return dst;
    }
    if (val.isObject()) {
        const QJsonObject src = val.toObject();
        QJsonObject dst;
        int count = 0;
        for (auto it = src.constBegin(); it != src.constEnd(); ++it) {
            if (++count > 64) {
                dst.insert(QStringLiteral("_truncated_keys"), src.size() - 64);
                break;
            }
            if (isBinaryPayloadKey(it.key())) {
                dst.insert(it.key(), QStringLiteral("[binary omitted]"));
                continue;
            }
            dst.insert(it.key(), sanitizeJsonForBlackbox(it.value(), depth + 1, maxStrChars, shouldDlp, dlp, customTerms, totalRedactions));
        }
        return dst;
    }
    return val;
}

QJsonObject parseOrWrapPrettyJson(const QString &pretty)
{
    const QString t = pretty.trimmed();
    if (t.isEmpty()) return {};
    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(t.toUtf8(), &perr);
    if (perr.error == QJsonParseError::NoError && doc.isObject()) {
        return doc.object();
    }
    if (perr.error == QJsonParseError::NoError && doc.isArray()) {
        return QJsonObject{{QStringLiteral("items"), doc.array()}};
    }
    return QJsonObject{{QStringLiteral("text"), t}};
}

QString classifyProviderTag(const AiProviderProfile &prof)
{
    switch (prof.provider) {
    case AiProviderType::Ollama:
    case AiProviderType::LmStudioOrVllm: return QStringLiteral("ollama");
    case AiProviderType::AnthropicClaude: return QStringLiteral("anthropic");
    case AiProviderType::GoogleGemini: return QStringLiteral("gemini");
    case AiProviderType::ClaudeCli:
    case AiProviderType::CodexCli:
    case AiProviderType::AntigravityCli: return QStringLiteral("cli_subscription");
    default: return QStringLiteral("openai_compat");
    }
}

QString executionModeSlug(AiExecutionMode mode)
{
    switch (mode) {
    case AiExecutionMode::PlanStaging: return QStringLiteral("plan_staging");
    case AiExecutionMode::AskBeforeWrite: return QStringLiteral("ask_before_write");
    case AiExecutionMode::Autonomous: return QStringLiteral("autonomous");
    }
    return QStringLiteral("unknown");
}

QString reasoningEffortSlug(AiReasoningEffort eff)
{
    switch (eff) {
    case AiReasoningEffort::Off: return QStringLiteral("off");
    case AiReasoningEffort::Low: return QStringLiteral("low");
    case AiReasoningEffort::Medium: return QStringLiteral("medium");
    case AiReasoningEffort::High: return QStringLiteral("high");
    default: return QStringLiteral("auto");
    }
}

} // namespace

AiQualityObserver::AiQualityObserver(AiQualityBar *bar, QObject *parent)
    : QObject(parent)
    , mBar(bar)
{
}

bool AiQualityObserver::isCollectionActive() const
{
    if (!mBar) return false;
    if (!mPilotDirectory.isEmpty()) return true;
    if (qApp && !qApp->property("aiQualityPilotPath").toString().trimmed().isEmpty()) return true;
    const auto *sink = AiQualitySink::current();
    return sink && sink->available();
}

void AiQualityObserver::setPilotDirectory(const QString &path)
{
    mPilotDirectory = path.trimmed();
    if (mBar) mBar->setPilotDirectory(path);
}

void AiQualityObserver::setUserPromptVisible(bool visible)
{
    if (mBar) mBar->setUserPromptVisible(visible);
}

bool AiQualityObserver::isUserPromptVisible() const
{
    return mBar ? mBar->isUserPromptVisible() : true;
}

void AiQualityObserver::onTurnStarted()
{
    // If a previous turn left an unapplied staged plan and the engineer moved on,
    // keep its current state (or only mark abandoned on session close/reset).
    mPendingPlanStaged = false;
    mFirstTokenMs = 0;
    mTurnClock.restart();
    mTurnStartedUtcMs = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
    mStallBaselineMs = AiRuntimeTelemetry::instance().maxObservedGuiStallMs();
    if (mBar) mBar->notifyTurnStarted();
}

void AiQualityObserver::onFirstTokenOrChunk()
{
    if (mFirstTokenMs <= 0 && mTurnClock.isValid()) {
        mFirstTokenMs = qMax<qint64>(1, mTurnClock.elapsed());
    }
}

void AiQualityObserver::onTurnFinished(const AiQualityObservedTurn &turn)
{
    if (!mBar) return;
    if (turn.deliveryStatus == AiRunDeliveryStatus::Waiting) {
        return;
    }
    if (!isCollectionActive()) {
        mPendingPlanStaged = false;
        return;
    }

    const qint64 elapsedTurnMs = mTurnClock.isValid() ? qBound(qint64(1), mTurnClock.elapsed(), qint64(86400000)) : 0;
    const qint64 ttftMs = (mFirstTokenMs > 0 && mFirstTokenMs <= elapsedTurnMs) ? mFirstTokenMs : 0;
    const qint64 curMaxStall = AiRuntimeTelemetry::instance().maxObservedGuiStallMs();
    const int observedTurnStallMs = (curMaxStall > mStallBaselineMs)
        ? static_cast<int>(qMin<qint64>(86400000, curMaxStall))
        : 0;

    QString opClass = QStringLiteral("chat_only");
    QString verStatus = QStringLiteral("not_applicable");
    if (turn.verificationLedger) {
        const auto allRecs = turn.verificationLedger->allRecords();
        if (!allRecs.isEmpty()) {
            const bool anyFailed = !turn.verificationLedger->failedRecords().isEmpty();
            const bool anyStale = !turn.verificationLedger->staleRecords().isEmpty();
            if (anyFailed || anyStale) verStatus = QStringLiteral("failed");
            else if (turn.verificationLedger->hasAnyUnverifiedDiskOutput()) verStatus = QStringLiteral("unverified");
            else verStatus = QStringLiteral("verified");
            const QString target = allRecs.last().targetKey.toLower();
            if (target.endsWith(QLatin1String(".dwg")) || target.endsWith(QLatin1String(".dxf"))) opClass = QStringLiteral("dwg");
            else if (target.endsWith(QLatin1String(".pdf"))) opClass = QStringLiteral("pdf");
            else if (target.endsWith(QLatin1String(".docx")) || target.endsWith(QLatin1String(".doc"))) opClass = QStringLiteral("word");
            else if (target.endsWith(QLatin1String(".xlsx")) || target.endsWith(QLatin1String(".xls"))) opClass = QStringLiteral("excel");
            else opClass = QStringLiteral("file");
        }
    }
    if (opClass == QLatin1String("chat_only") && turn.toolLogs && !turn.toolLogs->isEmpty()) {
        const QString tn = turn.toolLogs->last().toolName.toLower();
        if (tn.contains(QLatin1String("dwg")) || tn.contains(QLatin1String("dxf"))) opClass = QStringLiteral("dwg");
        else if (tn.contains(QLatin1String("pdf"))) opClass = QStringLiteral("pdf");
        else if (tn.contains(QLatin1String("word")) || tn.contains(QLatin1String("docx"))) opClass = QStringLiteral("word");
        else if (tn.contains(QLatin1String("excel")) || tn.contains(QLatin1String("xlsx"))) opClass = QStringLiteral("excel");
        else opClass = QStringLiteral("host_db");
    }

    int toolCallsCount = 0;
    int toolErrorsCount = 0;
    if (turn.coreRunner) {
        const auto &trace = turn.coreRunner->toolTrace();
        toolCallsCount = trace.size();
        for (const auto &rec : trace) {
            if (!rec.ok) ++toolErrorsCount;
        }
    } else if (turn.toolLogs) {
        const int startIdx = qBound(0, mToolLogStartIdx, turn.toolLogs->size());
        for (int i = startIdx; i < turn.toolLogs->size(); ++i) {
            ++toolCallsCount;
            if (!turn.toolLogs->at(i).ok) ++toolErrorsCount;
        }
    }
    if (turn.toolLogs) {
        mToolLogStartIdx = turn.toolLogs->size();
    }

    const QString modelTag = AiQualityReportUtils::sanitizeModelTag(turn.profile.model);
    const QString execMode = executionModeSlug(turn.executionMode);
    const QString reasEff = reasoningEffortSlug(turn.reasoningEffort);
    const bool stagedNow = turn.hasStagedActions || (turn.deliveryStatus == AiRunDeliveryStatus::Draft);
    mPendingPlanStaged = stagedNow;
    const QString outcomeSig = stagedNow ? QStringLiteral("plan_staged") : QStringLiteral("none");

    const QJsonObject dims{
        {QStringLiteral("runner_type"), turn.runnerActive ? QStringLiteral("agent_runner") : QStringLiteral("legacy_chat")},
        {QStringLiteral("provider_type"), classifyProviderTag(turn.profile)},
        {QStringLiteral("operation_class"), opClass},
        {QStringLiteral("verification_status"), verStatus},
        {QStringLiteral("model_tag"), modelTag},
        {QStringLiteral("execution_mode"), execMode},
        {QStringLiteral("reasoning_effort"), reasEff},
        {QStringLiteral("outcome_signal"), outcomeSig},
        {QStringLiteral("turn_ms"), static_cast<int>(elapsedTurnMs)},
        {QStringLiteral("ttft_ms"), static_cast<int>(ttftMs)},
        {QStringLiteral("tool_calls"), toolCallsCount},
        {QStringLiteral("tool_errors"), toolErrorsCount},
        {QStringLiteral("max_gui_stall_ms"), observedTurnStallMs}
    };

    AiQualityTurnContext turnCtx;
    const auto *activeSink = AiQualitySink::current();
    const bool wantDetails = (activeSink && activeSink->available() && activeSink->allowsIncidentDetails())
        || !mPilotDirectory.isEmpty()
        || (qApp && !qApp->property("aiQualityPilotPath").toString().trimmed().isEmpty());
    if (wantDetails) {
        turnCtx.modelId = turn.profile.model.trimmed();
        turnCtx.executionMode = execMode;
        turnCtx.reasoningEffort = reasEff;
        turnCtx.projectId = turn.projectId;
        turnCtx.sessionId = turn.sessionId;
        turnCtx.turnMs = static_cast<int>(elapsedTurnMs);
        turnCtx.ttftMs = static_cast<int>(ttftMs);
        turnCtx.maxGuiStallMs = observedTurnStallMs;
        turnCtx.promptTokens = qMax(0, turn.lastPromptTokens);
        turnCtx.completionTokens = qMax(0, turn.lastCompletionTokens);

        const bool hasConfProj = turn.privacyConfig && turn.projectId > 0
            && turn.privacyConfig->confidentialProjectIds.contains(turn.projectId);
        const bool shouldDlp = hasConfProj
            || turn.sessionHasConfidentialRecord
            || (turn.dlpVault && !turn.dlpVault->isEmpty());
        const QStringList customTerms = turn.privacyConfig ? turn.privacyConfig->customProtectedTerms : QStringList{};
        int totalRedactions = 0;

        if (turn.coreRunner) {
            turnCtx.w7RunId = turn.coreRunner->runId().trimmed().left(64);
            turnCtx.compactionCount = qMax(0, turn.coreRunner->compactionCount());
            const auto &budget = turn.coreRunner->executionBudget();
            if (turnCtx.promptTokens <= 0 && turn.coreRunner->lastMeasuredBudget().totalTokens > 0) {
                turnCtx.promptTokens = turn.coreRunner->lastMeasuredBudget().totalTokens;
            }
            if (turnCtx.completionTokens <= 0 && budget.usedTotalTokens > turnCtx.promptTokens) {
                turnCtx.completionTokens = budget.usedTotalTokens - turnCtx.promptTokens;
            }

            const auto &trace = turn.coreRunner->toolTrace();
            const int traceStart = qMax(0, trace.size() - 32);
            for (int ti = traceStart; ti < trace.size(); ++ti) {
                const auto &rec = trace.at(ti);
                QJsonObject entry{
                    {QStringLiteral("tool"), rec.toolName.left(64)},
                    {QStringLiteral("ok"), rec.ok},
                    {QStringLiteral("ms"), static_cast<qint64>(qMax<qint64>(0, rec.durationMs))}
                };
                if (!rec.stepId.isEmpty()) entry.insert(QStringLiteral("step_id"), rec.stepId.left(32));
                if (!rec.callId.isEmpty()) entry.insert(QStringLiteral("call_id"), rec.callId.left(48));
                if (rec.denied) entry.insert(QStringLiteral("denied"), true);
                if (!rec.ok) {
                    const QString errCode = !rec.denialCode.isEmpty()
                        ? rec.denialCode
                        : rec.error.section(QLatin1Char('\n'), 0, 0).trimmed();
                    if (!errCode.isEmpty()) {
                        entry.insert(QStringLiteral("error_code"),
                                     sanitizeAndMaskString(errCode, 120, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                    }
                    if (!rec.error.trimmed().isEmpty()) {
                        entry.insert(QStringLiteral("error"),
                                     sanitizeAndMaskString(rec.error.trimmed(), 1000, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                    }
                }
                if (!rec.normalizationNotes.isEmpty()) {
                    entry.insert(QStringLiteral("normalization_notes"),
                                 sanitizeJsonForBlackbox(QJsonArray::fromStringList(rec.normalizationNotes),
                                                         1, 300, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                }
                const int argMaxStr = rec.ok ? 1200 : 2000;
                if (!rec.normalizedArgs.isEmpty()) {
                    entry.insert(QStringLiteral("input_args"),
                                 sanitizeJsonForBlackbox(rec.normalizedArgs, 1, argMaxStr, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                } else if (!rec.rawArgs.isEmpty()) {
                    entry.insert(QStringLiteral("input_args"),
                                 sanitizeJsonForBlackbox(rec.rawArgs, 1, argMaxStr, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                }
                if (!rec.rawArgs.isEmpty() && rec.rawArgs != rec.normalizedArgs) {
                    entry.insert(QStringLiteral("raw_args"),
                                 sanitizeJsonForBlackbox(rec.rawArgs, 1, argMaxStr, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                }
                if (!rec.result.isEmpty()) {
                    entry.insert(QStringLiteral("output_result"),
                                 sanitizeJsonForBlackbox(rec.result, 1, argMaxStr, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                } else if (!rec.resultSummary.trimmed().isEmpty()) {
                    entry.insert(QStringLiteral("output_result"),
                                 QJsonObject{{QStringLiteral("summary"),
                                              sanitizeAndMaskString(rec.resultSummary, argMaxStr, shouldDlp, turn.dlpVault, customTerms, &totalRedactions)}});
                }
                turnCtx.toolTrace.append(entry);
            }
        } else if (turn.toolLogs) {
            const int traceStart = qMax(0, turn.toolLogs->size() - 32);
            for (int ti = traceStart; ti < turn.toolLogs->size(); ++ti) {
                const AiToolLogEntry &tl = turn.toolLogs->at(ti);
                QJsonObject entry{
                    {QStringLiteral("tool"), tl.toolName.left(64)},
                    {QStringLiteral("ok"), tl.ok},
                    {QStringLiteral("ms"), 0}
                };
                if (!tl.ok && !tl.shortError.isEmpty()) {
                    const QString cleanErr = sanitizeAndMaskString(tl.shortError, 1000, shouldDlp, turn.dlpVault, customTerms, &totalRedactions);
                    entry.insert(QStringLiteral("error_code"), cleanErr.left(120));
                    entry.insert(QStringLiteral("error"), cleanErr);
                }
                const QJsonObject inObj = parseOrWrapPrettyJson(tl.argsPretty);
                if (!inObj.isEmpty()) {
                    entry.insert(QStringLiteral("input_args"),
                                 sanitizeJsonForBlackbox(inObj, 1, 1400, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                }
                const QJsonObject outObj = parseOrWrapPrettyJson(tl.resultPretty);
                if (!outObj.isEmpty()) {
                    entry.insert(QStringLiteral("output_result"),
                                 sanitizeJsonForBlackbox(outObj, 1, 1400, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                }
                turnCtx.toolTrace.append(entry);
            }
        }

        // Enforce <= 110 KB UTF-8 cap on toolTrace (preserving failed calls in full)
        while (QJsonDocument(turnCtx.toolTrace).toJson(QJsonDocument::Compact).size() > 110000 && !turnCtx.toolTrace.isEmpty()) {
            bool trimmedAnyOk = false;
            for (int i = 0; i < turnCtx.toolTrace.size(); ++i) {
                QJsonObject o = turnCtx.toolTrace.at(i).toObject();
                if (o.value(QStringLiteral("ok")).toBool(true) && o.contains(QStringLiteral("output_result"))) {
                    o.remove(QStringLiteral("output_result"));
                    o.insert(QStringLiteral("output_trimmed"), true);
                    turnCtx.toolTrace[i] = o;
                    trimmedAnyOk = true;
                    break;
                }
            }
            if (!trimmedAnyOk) {
                turnCtx.toolTrace.removeFirst();
            }
        }

        if (turn.deliverables) {
            const auto activeSlots = turn.deliverables->activeSlots(true);
            if (!activeSlots.isEmpty()) {
                turnCtx.fileName = QFileInfo(activeSlots.first().current.filePath).fileName();
            }
        }
        const QJsonArray *srcMessages = (turn.coreRunner && !turn.coreRunner->messages().isEmpty())
            ? &turn.coreRunner->messages()
            : turn.messages;
        if (srcMessages) {
            for (int mi = srcMessages->size() - 1; mi >= 0; --mi) {
                const QJsonObject mo = srcMessages->at(mi).toObject();
                const QString role = mo.value(QStringLiteral("role")).toString();
                const QString textVal = mo.value(QStringLiteral("content")).isString()
                    ? mo.value(QStringLiteral("content")).toString()
                    : QString();
                if (turnCtx.answerExcerpt.isEmpty() && role == QLatin1String("assistant") && !textVal.trimmed().isEmpty()) {
                    turnCtx.answerExcerpt = textVal.trimmed().left(1800);
                } else if (turnCtx.promptExcerpt.isEmpty() && role == QLatin1String("user") && !textVal.trimmed().isEmpty()) {
                    turnCtx.promptExcerpt = textVal.trimmed().left(1800);
                }
                if (!turnCtx.answerExcerpt.isEmpty() && !turnCtx.promptExcerpt.isEmpty()) break;
            }
        }
        if (turnCtx.answerExcerpt.isEmpty() && !turn.terminalError.trimmed().isEmpty()) {
            turnCtx.answerExcerpt = QStringLiteral("[Сбой хода] ") + turn.terminalError.trimmed().left(1700);
        }

        if (shouldDlp && turn.dlpVault) {
            int r1 = 0, r2 = 0, r3 = 0;
            if (!turnCtx.promptExcerpt.isEmpty()) {
                turnCtx.promptExcerpt = turn.dlpVault->maskText(turnCtx.promptExcerpt, customTerms, &r1);
            }
            if (!turnCtx.answerExcerpt.isEmpty()) {
                turnCtx.answerExcerpt = turn.dlpVault->maskText(turnCtx.answerExcerpt, customTerms, &r2);
            }
            if (!turnCtx.fileName.isEmpty()) {
                turnCtx.fileName = turn.dlpVault->maskText(turnCtx.fileName, customTerms, &r3);
            }
            totalRedactions += (r1 + r2 + r3);
        }

        const int delivAnomCount = turn.deliverables
            ? turn.deliverables->detectStructuredAnomalies(false).size()
            : 0;
        const QString effTermState = !turn.terminalState.trimmed().isEmpty()
            ? turn.terminalState.trimmed()
            : (turn.coreRunner ? AiAgentRunner::stateToString(turn.coreRunner->state()) : QStringLiteral("completed"));
        const QString rawTermErr = !turn.terminalError.trimmed().isEmpty()
            ? turn.terminalError.trimmed()
            : (turn.coreRunner ? turn.coreRunner->lastError().trimmed() : QString());
        const bool isTerminalFail = !rawTermErr.isEmpty()
            || turn.deliveryStatus == AiRunDeliveryStatus::Error
            || turn.deliveryStatus == AiRunDeliveryStatus::PartialResult
            || verStatus == QLatin1String("failed")
            || (effTermState != QLatin1String("completed") &&
                effTermState != QLatin1String("waiting_approval") &&
                effTermState != QLatin1String("waiting_input"));
        const bool captureAll = (activeSink && activeSink->captureAllTurns())
            || (mBar && mBar->pilotCaptureAllTurns());
        const bool objectiveIssue = isTerminalFail
            || (toolErrorsCount > 0)
            || (delivAnomCount > 0)
            || (observedTurnStallMs >= 2000);

        // Build full Diagnostic Blackbox JSON (available both for auto-captured turns and 1-click user 👎)
        QJsonObject diag;
        diag.insert(QStringLiteral("schema_version"), 1);
        QString trigger = QStringLiteral("user_feedback");
        if (isTerminalFail) trigger = QStringLiteral("terminal_failure");
        else if (toolErrorsCount > 0) trigger = QStringLiteral("tool_error");
        else if (delivAnomCount > 0) trigger = QStringLiteral("deliverable_anomaly");
        else if (observedTurnStallMs >= 2000) trigger = QStringLiteral("gui_stall");
        else if (captureAll) trigger = QStringLiteral("pilot_all_turns");
        diag.insert(QStringLiteral("capture_trigger"), trigger);
        diag.insert(QStringLiteral("terminal_state"), effTermState);
        if (!rawTermErr.isEmpty()) {
            diag.insert(QStringLiteral("terminal_error"),
                        sanitizeAndMaskString(rawTermErr, 2000, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
        }
        if (turn.verificationLedger && !turn.verificationLedger->isEmpty()) {
            diag.insert(QStringLiteral("verification_ledger"),
                        sanitizeJsonForBlackbox(turn.verificationLedger->toJson(), 1, 1000,
                                                shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
        }
        if (turn.deliverables && !turn.deliverables->isEmpty()) {
            diag.insert(QStringLiteral("deliverables"),
                        sanitizeJsonForBlackbox(turn.deliverables->toJson(), 1, 800,
                                                shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
        }

        // Attach GUI stalls observed during this turn
        QJsonArray turnStalls;
        for (const QJsonObject &ev : AiRuntimeTelemetry::instance().recentEvents(64, QStringLiteral("gui_stall"))) {
            const QDateTime ts = QDateTime::fromString(ev.value(QStringLiteral("ts")).toString(), Qt::ISODateWithMs);
            if (mTurnStartedUtcMs > 0 && ts.isValid() && ts.toMSecsSinceEpoch() + 50 < mTurnStartedUtcMs) {
                continue;
            }
            turnStalls.append(QJsonObject{
                {QStringLiteral("ts"), ev.value(QStringLiteral("ts")).toString()},
                {QStringLiteral("stall_ms"), ev.value(QStringLiteral("stall_ms")).toInteger()},
                {QStringLiteral("active_operation"), ev.value(QStringLiteral("active_operation")).toString()}
            });
        }
        if (!turnStalls.isEmpty()) {
            diag.insert(QStringLiteral("gui_stalls"), turnStalls);
        }

        // Attach full step-by-step dialogue messages (excluding static system prompt)
        if (srcMessages) {
            QJsonArray fullMsgs;
            for (int mi = 0; mi < srcMessages->size(); ++mi) {
                const QJsonObject mo = srcMessages->at(mi).toObject();
                const QString role = mo.value(QStringLiteral("role")).toString();
                if (role == QLatin1String("system")) continue;
                QJsonObject cleanMsg;
                cleanMsg.insert(QStringLiteral("role"), role);
                if (mo.contains(QStringLiteral("content"))) {
                    cleanMsg.insert(QStringLiteral("content"),
                                    sanitizeJsonForBlackbox(mo.value(QStringLiteral("content")), 1, 2400,
                                                            shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                }
                const QString reas = mo.value(QStringLiteral("_turn_reasoning")).toString(
                    mo.value(QStringLiteral("reasoning")).toString());
                if (!reas.trimmed().isEmpty()) {
                    cleanMsg.insert(QStringLiteral("reasoning"),
                                    sanitizeAndMaskString(reas.trimmed(), 1600, shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                }
                if (mo.value(QStringLiteral("tool_calls")).isArray() && !mo.value(QStringLiteral("tool_calls")).toArray().isEmpty()) {
                    cleanMsg.insert(QStringLiteral("tool_calls"),
                                    sanitizeJsonForBlackbox(mo.value(QStringLiteral("tool_calls")), 1, 1600,
                                                            shouldDlp, turn.dlpVault, customTerms, &totalRedactions));
                }
                if (mo.contains(QStringLiteral("tool_call_id"))) {
                    cleanMsg.insert(QStringLiteral("tool_call_id"), mo.value(QStringLiteral("tool_call_id")).toString().left(64));
                }
                fullMsgs.append(cleanMsg);
            }
            while (fullMsgs.size() > 40) {
                fullMsgs.removeAt(1);
            }
            diag.insert(QStringLiteral("messages"), fullMsgs);
        }

        // Enforce <= 220 KB UTF-8 cap on diagnostic_json (well below PG 262144 byte constraint)
        while (QJsonDocument(diag).toJson(QJsonDocument::Compact).size() > 220000) {
            QJsonArray msgs = diag.value(QStringLiteral("messages")).toArray();
            if (msgs.size() > 4) {
                msgs.removeAt(1);
                diag.insert(QStringLiteral("messages"), msgs);
                diag.insert(QStringLiteral("messages_trimmed"), true);
            } else {
                diag.remove(QStringLiteral("deliverables"));
                break;
            }
        }
        turnCtx.diagnosticJson = diag;
        turnCtx.dlpRedacted = (totalRedactions > 0) || turn.sessionHasConfidentialRecord || hasConfProj;

        if (objectiveIssue || captureAll) {
            QStringList reasons;
            if (!rawTermErr.isEmpty()) {
                reasons << rawTermErr.left(140);
            } else if (turn.deliveryStatus == AiRunDeliveryStatus::Error) {
                reasons << QStringLiteral("Ошибка выполнения хода");
            } else if (turn.deliveryStatus == AiRunDeliveryStatus::PartialResult) {
                reasons << QStringLiteral("Частичный результат (%1)").arg(effTermState);
            }
            if (toolErrorsCount > 0) {
                reasons << QStringLiteral("Ошибок инстр.: %1").arg(toolErrorsCount);
            }
            if (delivAnomCount > 0) {
                reasons << QStringLiteral("Аномалий файлов: %1").arg(delivAnomCount);
            }
            if (observedTurnStallMs >= 2000) {
                reasons << QStringLiteral("Подвисание GUI: %1 мс").arg(observedTurnStallMs);
            }
            if (reasons.isEmpty() && captureAll) {
                reasons << QStringLiteral("Пилот: полный дамп хода");
            }
            turnCtx.autoCapture = true;
            turnCtx.autoCaptureSummary = QStringLiteral("[Авто] ") + reasons.join(QStringLiteral(" · "));
        }
    }

    mBar->beginAnswer(aiRunDeliveryStatusToString(turn.deliveryStatus), dims, turnCtx);
}

void AiQualityObserver::onPlanApproved()
{
    mPendingPlanStaged = false;
    if (mBar && mBar->hasActiveAnswer()) {
        mBar->updateOutcomeSignal(QStringLiteral("plan_approved"));
    }
}

void AiQualityObserver::onPlanDiscarded()
{
    mPendingPlanStaged = false;
    if (mBar && mBar->hasActiveAnswer()) {
        mBar->updateOutcomeSignal(QStringLiteral("plan_discarded"));
    }
}

void AiQualityObserver::onArtifactOpened()
{
    if (!mBar || !mBar->hasActiveAnswer()) return;
    // Do not overwrite an explicit plan decision or undo signal with a passive file preview click
    const QString cur = mBar->currentOutcomeSignal();
    if (cur == QLatin1String("none")) {
        mBar->updateOutcomeSignal(QStringLiteral("artifact_opened"));
    }
}

void AiQualityObserver::onTurnUndone()
{
    mPendingPlanStaged = false;
    if (mBar && mBar->hasActiveAnswer()) {
        mBar->updateOutcomeSignal(QStringLiteral("turn_undone"));
    }
}

void AiQualityObserver::onSessionClosingOrReset()
{
    if (mPendingPlanStaged && mBar && mBar->hasActiveAnswer()
        && mBar->currentOutcomeSignal() == QLatin1String("plan_staged")) {
        mBar->updateOutcomeSignal(QStringLiteral("plan_abandoned"));
    }
    mPendingPlanStaged = false;
    mToolLogStartIdx = 0;
    if (mBar) {
        mBar->clearAnswer();
    }
}
