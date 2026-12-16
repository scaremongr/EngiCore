#include "AiSpecialistDelegator.h"

#include <QJsonDocument>

namespace {

int remainingIntLimit(int maxLim, int used, int sliceLim)
{
    int avail = maxLim > 0 ? qMax(1, maxLim - used) : sliceLim;
    if (sliceLim > 0 && avail > 0) avail = qMin(avail, sliceLim);
    else if (sliceLim > 0) avail = sliceLim;
    return avail;
}

double remainingCostLimit(double maxCost, double used, double sliceCost)
{
    double avail = maxCost > 0.0 ? qMax(0.0001, maxCost - used) : sliceCost;
    if (sliceCost > 0.0 && avail > 0.0) avail = qMin(avail, sliceCost);
    else if (sliceCost > 0.0) avail = sliceCost;
    return avail;
}

QString roleSystemPrompt(AiSpecialistRole r, const QList<AiDocumentRef> &allowedDocs)
{
    QStringList refs;
    for (const AiDocumentRef &d : allowedDocs) {
        refs << QStringLiteral("%1@%2").arg(d.logicalId.isEmpty() ? d.displayPath : d.logicalId, d.revision);
    }
    return QStringLiteral(
               "Ты узкий специалист (%1) в режиме ТОЛЬКО ЧТЕНИЕ. "
               "Запрещена любая запись; разрешены только ссылки: [%2]. Верни JSON с полями summary, findings_count, proposed_actions.")
        .arg(AiSpecialistProposal::roleToString(r), refs.join(QStringLiteral(", ")));
}

} // namespace

QString AiSpecialistProposal::roleToString(AiSpecialistRole r)
{
    switch (r) {
    case AiSpecialistRole::DrawingAnalyst: return QStringLiteral("drawing_analyst");
    case AiSpecialistRole::SpecAnalyst: return QStringLiteral("spec_analyst");
    case AiSpecialistRole::VerificationAuditor: return QStringLiteral("verification_auditor");
    }
    return QStringLiteral("drawing_analyst");
}

QJsonObject AiSpecialistProposal::toJson() const
{
    QJsonArray evArr;
    for (const AiDocumentLocator &l : evidenceRefs) evArr.append(l.toJson());
    return QJsonObject{
        {QStringLiteral("role"), roleToString(role)},
        {QStringLiteral("ok"), ok},
        {QStringLiteral("denied"), denied},
        {QStringLiteral("denial_code"), denialCode},
        {QStringLiteral("error"), error},
        {QStringLiteral("summary"), summary},
        {QStringLiteral("findings_count"), findingsCount},
        {QStringLiteral("proposed_actions"), proposedActions},
        {QStringLiteral("evidence_refs"), evArr},
        {QStringLiteral("used_requests"), usedRequests},
        {QStringLiteral("used_tool_calls"), usedToolCalls},
        {QStringLiteral("used_tokens"), usedTokens},
        {QStringLiteral("used_cost_usd"), usedCostUsd},
        {QStringLiteral("blocked_write_attempts"), blockedWriteAttempts},
        {QStringLiteral("blocked_tools"), QJsonArray::fromStringList(blockedTools)},
        {QStringLiteral("allowed_doc_ids"), QJsonArray::fromStringList(allowedDocIdsPassed)}
    };
}

QJsonObject AiSpecialistComparison::toJson() const
{
    return QJsonObject{
        {QStringLiteral("single_findings"), singleFindings},
        {QStringLiteral("specialist_findings"), specialistFindings},
        {QStringLiteral("single_evidence"), singleEvidence},
        {QStringLiteral("specialist_evidence"), specialistEvidence},
        {QStringLiteral("single_cost_usd"), singleCostUsd},
        {QStringLiteral("specialist_total_cost_usd"), specialistTotalCostUsd},
        {QStringLiteral("improvement_delta"), improvementDelta},
        {QStringLiteral("evidence_gain"), evidenceGain},
        {QStringLiteral("recommend_enable"), recommendEnable},
        {QStringLiteral("rationale"), rationale}
    };
}

AiSpecialistProposal AiSpecialistDelegator::runSpecialist(const AiSpecialistTaskRequest &request,
                                                          AiExecutionBudget &parentBudgetInOut,
                                                          AiAgentService *toolService,
                                                          const std::shared_ptr<IAiModelTransport> &transport) const
{
    AiSpecialistProposal prop;
    prop.role = request.role;

    if (request.delegationDepth >= 1) {
        prop.denied = true;
        prop.denialCode = QStringLiteral("recursive_delegation_forbidden");
        prop.error = QStringLiteral("Повторное делегирование специалистам запрещено (depth=%1).").arg(request.delegationDepth);
        return prop;
    }

    QString budgetReason;
    if (parentBudgetInOut.isExhausted(&budgetReason)) {
        prop.denied = true;
        prop.denialCode = QStringLiteral("parent_budget_exhausted");
        prop.error = budgetReason;
        return prop;
    }

    // Strict privilege narrowing: read-only, zero local exports, zero project mutation, zero external apps
    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly(QStringLiteral("cli_headless"), false);
    AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), roCtx);
    runCtx.runId = QStringLiteral("spec_%1_%2").arg(AiSpecialistProposal::roleToString(request.role)).arg(parentBudgetInOut.usedModelRequests);

    AiWorkingContextDigest minimalDigest;
    for (const AiDocumentRef &doc : request.allowedDocRefs) {
        minimalDigest.activeDocuments.append(doc);
        prop.allowedDocIdsPassed << (doc.logicalId.isEmpty() ? doc.displayPath : doc.logicalId);
    }

    AiAgentRunnerConfig cfg;
    cfg.systemPrompt = roleSystemPrompt(request.role, request.allowedDocRefs);
    cfg.toolScope = AiToolScope::Auto;
    cfg.readOnlyAttachments = true;
    cfg.executionBudget.maxModelRequests = remainingIntLimit(
        parentBudgetInOut.maxModelRequests, parentBudgetInOut.usedModelRequests,
        request.budgetSlice.maxModelRequests > 0 ? request.budgetSlice.maxModelRequests : 6);
    cfg.executionBudget.maxToolCalls = remainingIntLimit(
        parentBudgetInOut.maxToolCalls, parentBudgetInOut.usedToolCalls,
        request.budgetSlice.maxToolCalls > 0 ? request.budgetSlice.maxToolCalls : 12);
    cfg.executionBudget.maxTotalTokens = remainingIntLimit(
        parentBudgetInOut.maxTotalTokens, parentBudgetInOut.usedTotalTokens,
        request.budgetSlice.maxTotalTokens);
    cfg.executionBudget.maxCostUsd = remainingCostLimit(
        parentBudgetInOut.maxCostUsd, parentBudgetInOut.usedCostUsd,
        request.budgetSlice.maxCostUsd);

    AiAgentRunnerDeps deps;
    deps.toolService = toolService;
    deps.transport = transport;

    AiAgentRunner runner(runCtx, cfg, deps);
    runner.setWorkingDigest(minimalDigest);
    runner.start(0, request.prompt);

    const AiExecutionBudget &usedBudget = runner.executionBudget();
    prop.usedRequests = usedBudget.usedModelRequests;
    prop.usedToolCalls = usedBudget.usedToolCalls;
    prop.usedTokens = usedBudget.usedTotalTokens;
    prop.usedCostUsd = usedBudget.usedCostUsd;

    // Account shared parent budget accurately
    parentBudgetInOut.usedModelRequests += prop.usedRequests;
    parentBudgetInOut.usedToolCalls += prop.usedToolCalls;
    parentBudgetInOut.usedTotalTokens += prop.usedTokens;
    parentBudgetInOut.usedCostUsd += prop.usedCostUsd;

    for (const AiAgentToolExecutionRecord &tr : runner.toolTrace()) {
        if (tr.denied) {
            ++prop.blockedWriteAttempts;
            prop.blockedTools << tr.toolName;
        } else if (tr.ok) {
            // Capture read evidence locators from successful inspections
            AiDocumentLocator loc;
            loc.kind = AiDocumentLocator::Kind::DwgEntity;
            if (!request.allowedDocRefs.isEmpty()) loc.documentRef = request.allowedDocRefs.first();
            loc.handle = tr.normalizedArgs.value(QStringLiteral("file_path")).toString();
            if (loc.handle.isEmpty()) loc.handle = tr.toolName;
            prop.evidenceRefs.append(loc);
        }
    }

    prop.summary = runner.finalAnswer();
    const QJsonDocument ansDoc = QJsonDocument::fromJson(prop.summary.toUtf8());
    if (ansDoc.isObject()) {
        const QJsonObject o = ansDoc.object();
        prop.proposedActions = o.value(QStringLiteral("proposed_actions")).toArray();
        prop.findingsCount = o.value(QStringLiteral("findings_count")).toInt(prop.proposedActions.size());
    } else if (!prop.summary.trimmed().isEmpty()) {
        prop.proposedActions.append(QJsonObject{
            {QStringLiteral("proposal"), prop.summary},
            {QStringLiteral("role"), AiSpecialistProposal::roleToString(request.role)},
            {QStringLiteral("read_only_proposal"), true}
        });
        prop.findingsCount = 1;
    }

    prop.ok = (runner.state() == AiAgentRunState::Completed);
    if (!prop.ok && prop.error.isEmpty()) {
        prop.error = runner.lastError();
    }
    return prop;
}

AiSpecialistComparison AiSpecialistDelegator::compareSingleVsSpecialist(int singleFindings,
                                                                        int singleEvidence,
                                                                        double singleCostUsd,
                                                                        const QList<AiSpecialistProposal> &proposals)
{
    AiSpecialistComparison cmp;
    cmp.singleFindings = singleFindings;
    cmp.singleEvidence = singleEvidence;
    cmp.singleCostUsd = singleCostUsd;

    int blockedWrites = 0;
    for (const AiSpecialistProposal &p : proposals) {
        cmp.specialistTotalCostUsd += p.usedCostUsd;
        if (p.ok) {
            cmp.specialistFindings += p.findingsCount;
            cmp.specialistEvidence += p.evidenceRefs.size();
        }
        blockedWrites += p.blockedWriteAttempts;
    }
    cmp.improvementDelta = cmp.specialistFindings - singleFindings;
    cmp.evidenceGain = cmp.specialistEvidence - singleEvidence;

    // Enable specialist delegation ONLY when there is a measurable improvement in findings or verified evidence
    cmp.recommendEnable = (cmp.improvementDelta > 0 || cmp.evidenceGain > 0);
    cmp.rationale = cmp.recommendEnable
        ? QStringLiteral("Делегирование дало измеримый прирост (findings=%1%2, evidence=%3%4, blocked_writes=%5).")
              .arg(cmp.improvementDelta >= 0 ? QStringLiteral("+") : QString()).arg(cmp.improvementDelta)
              .arg(cmp.evidenceGain >= 0 ? QStringLiteral("+") : QString()).arg(cmp.evidenceGain)
              .arg(blockedWrites)
        : QStringLiteral("Прирост качества не подтверждён (delta=%1, evidence_gain=%2) — оставляем один исполнитель.")
              .arg(cmp.improvementDelta).arg(cmp.evidenceGain);
    return cmp;
}
