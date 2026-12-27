#include "AiSpecialistDelegator.h"

#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"

#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTimer>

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

QString roleDisciplineCode(AiSpecialistRole r)
{
    switch (r) {
    case AiSpecialistRole::DisciplineAr: return QStringLiteral("AR");
    case AiSpecialistRole::DisciplineKr: return QStringLiteral("KR");
    case AiSpecialistRole::DisciplineMep: return QStringLiteral("MEP");
    case AiSpecialistRole::NormController: return QStringLiteral("NORM");
    case AiSpecialistRole::DrawingAnalyst:
    case AiSpecialistRole::SpecAnalyst:
    case AiSpecialistRole::VerificationAuditor:
        return QString();
    }
    return QString();
}

QStringList defaultToolGroupsForRole(AiSpecialistRole r)
{
    switch (r) {
    case AiSpecialistRole::DisciplineAr:
        return {QStringLiteral("bim"), QStringLiteral("dwg_analysis")};
    case AiSpecialistRole::DisciplineKr:
        return {QStringLiteral("bim"), QStringLiteral("dwg_analysis"), QStringLiteral("engineering")};
    case AiSpecialistRole::DisciplineMep:
        return {QStringLiteral("bim"), QStringLiteral("dwg_analysis"), QStringLiteral("engineering")};
    case AiSpecialistRole::NormController:
        return {QStringLiteral("bim"), QStringLiteral("dwg_analysis"), QStringLiteral("expertise_pdf"), QStringLiteral("engineering")};
    default:
        return {};
    }
}

QString disciplineSpecificInstruction(AiSpecialistRole r)
{
    switch (r) {
    case AiSpecialistRole::DisciplineAr:
        return QStringLiteral(
            "Роль: инженер раздела АР (архитектурные решения). Проверь планировочную логику, "
            "открывания дверей (door swing), площади и экспликацию помещений, пути эвакуации, "
            "фасады/разрезы и согласованность листов АР по project_twin.");
    case AiSpecialistRole::DisciplineKr:
        return QStringLiteral(
            "Роль: инженер раздела КР (конструктивные решения). Проверь несущую схему стен, "
            "перекрытий, стропильной системы и фундаментов, узлы сопряжений, при необходимости "
            "используй preliminary_structural_sizing (с обязательной пометкой «предварительный подбор; требует проверки конструктором/МКЭ»).");
    case AiSpecialistRole::DisciplineMep:
        return QStringLiteral(
            "Роль: инженер разделов ЭОМ/ОВ/ВК (инженерные сети). Проверь щиты и группы ЭОМ, "
            "теплопотери/мощность отопления ОВ и гидравлику/трассировку ВК по project_twin; "
            "при наличии данных проверь расчёты через run_engineering_calc (read-only).");
    case AiSpecialistRole::NormController:
        return QStringLiteral(
            "Роль: Нормоконтролёр. Сверь актуальность ссылок СП/ГОСТ/ПУЭ, полноту комплекта, "
            "статус синхронизации project_twin и отсутствие междисциплинарных противоречий между АР, КР и ЭОМ/ОВ/ВК.");
    default:
        return QString();
    }
}

QString roleSystemPrompt(AiSpecialistRole r,
                         const QList<AiDocumentRef> &allowedDocs,
                         const QString &sharedTwinDigestMarkdown)
{
    QStringList refs;
    for (const AiDocumentRef &d : allowedDocs) {
        refs << QStringLiteral("%1@%2").arg(d.logicalId.isEmpty() ? d.displayPath : d.logicalId, d.revision);
    }
    const QString discInstr = disciplineSpecificInstruction(r);
    QString base = QStringLiteral(
                       "Ты узкий специалист (%1) в режиме ТОЛЬКО ЧТЕНИЕ. "
                       "Запрещена любая запись и изменение файлов; разрешены только ссылки: [%2]. ")
                       .arg(AiSpecialistProposal::roleToString(r), refs.join(QStringLiteral(", ")));
    if (!discInstr.isEmpty()) {
        base += discInstr + QLatin1Char(' ');
    }
    base += QStringLiteral("Верни JSON с полями summary, findings_count, proposed_actions.");
    if (!sharedTwinDigestMarkdown.trimmed().isEmpty()) {
        base += QStringLiteral("\n\n=== Общий дайджест Project Twin (только для чтения) ===\n")
              + sharedTwinDigestMarkdown.trimmed();
    }
    return base;
}

QString domainNeutralSystemPrompt(const QString &taskTitle,
                                  bool allowWrites,
                                  const QList<AiDocumentRef> &allowedDocs,
                                  const QStringList &allowedWriteRoots)
{
    QStringList refs;
    for (const AiDocumentRef &d : allowedDocs) {
        refs << (d.displayPath.isEmpty() ? d.logicalId : d.displayPath);
    }
    QString prompt = QStringLiteral(
        "Ты — изолированный инженерный субагент для выполнения конкретной подзадачи%1. "
        "Не предполагай конкретную отрасль и не требуй наличия project_twin.json. ")
        .arg(taskTitle.trimmed().isEmpty() ? QString() : QStringLiteral(" «%1»").arg(taskTitle.trimmed()));
    if (allowWrites) {
        prompt += QStringLiteral(
            "Запись и обновление файлов разрешены СТРОГО в пределах разрешённого рабочего каталога (%1) с проверкой целостности. ")
            .arg(allowedWriteRoots.isEmpty() ? QStringLiteral("текущая рабочая область") : allowedWriteRoots.join(QStringLiteral(", ")));
    } else {
        prompt += QStringLiteral(
            "Режим ТОЛЬКО ЧТЕНИЕ: любая запись и изменение файлов запрещены. ");
    }
    if (!refs.isEmpty()) {
        prompt += QStringLiteral("Релевантные файлы: [%1]. ").arg(refs.join(QStringLiteral(", ")));
    }
    prompt += QStringLiteral(
        "Работай экономно, опирайся только на фактические результаты инструментов и верни краткий структурированный итог "
        "(JSON с полями summary, findings_count, proposed_actions или чёткий Markdown-отчёт с путями созданных файлов).");
    return prompt;
}

bool artifactMatchesDiscipline(const AiTwinArtifact &art, AiSpecialistRole role)
{
    if (role == AiSpecialistRole::NormController) {
        return true;
    }
    const QString hay = QStringLiteral("%1 %2 %3").arg(art.logicalId, art.kind, art.path).toLower();
    if (role == AiSpecialistRole::DisciplineAr) {
        return hay.contains(QLatin1String("ar")) || hay.contains(QLatin1String("arch"))
            || hay.contains(QLatin1String("plan")) || hay.contains(QLatin1String("section"))
            || hay.contains(QLatin1String("facade")) || hay.contains(QLatin1String("ifc"))
            || hay.contains(QLatin1String("album"));
    }
    if (role == AiSpecialistRole::DisciplineKr) {
        return hay.contains(QLatin1String("kr")) || hay.contains(QLatin1String("kzh"))
            || hay.contains(QLatin1String("km")) || hay.contains(QLatin1String("struct"))
            || hay.contains(QLatin1String("section")) || hay.contains(QLatin1String("ifc"));
    }
    if (role == AiSpecialistRole::DisciplineMep) {
        return hay.contains(QLatin1String("mep")) || hay.contains(QLatin1String("eom"))
            || hay.contains(QLatin1String("ov")) || hay.contains(QLatin1String("vk"))
            || hay.contains(QLatin1String("hvac")) || hay.contains(QLatin1String("elec"))
            || hay.contains(QLatin1String("plumb")) || hay.contains(QLatin1String("spec"))
            || hay.contains(QLatin1String("boq"));
    }
    return true;
}

QList<AiDocumentRef> buildScopedDocRefs(const AiBuildingIr &ir,
                                        const QString &twinPath,
                                        const QString &projectRootDir,
                                        const QString &irSha256,
                                        AiSpecialistRole role)
{
    QList<AiDocumentRef> refs;
    if (!twinPath.trimmed().isEmpty()) {
        AiDocumentRef twinRef;
        twinRef.logicalId = QStringLiteral("project_twin");
        twinRef.revision = irSha256.left(12);
        twinRef.displayPath = twinPath;
        refs.append(twinRef);
    }

    const QDir rootDir(projectRootDir.isEmpty() ? QFileInfo(twinPath).absolutePath() : projectRootDir);
    for (const AiTwinArtifact &art : ir.artifacts) {
        if (!artifactMatchesDiscipline(art, role)) {
            continue;
        }
        AiDocumentRef ref;
        ref.logicalId = art.logicalId.isEmpty() ? art.kind : art.logicalId;
        ref.revision = !art.fileSha256.isEmpty()
            ? art.fileSha256.left(12)
            : (!art.sourceIrSha256.isEmpty() ? art.sourceIrSha256.left(12) : irSha256.left(12));
        if (!art.path.isEmpty()) {
            const QFileInfo fi(art.path);
            ref.displayPath = fi.isAbsolute()
                ? QDir::cleanPath(fi.filePath())
                : QDir::cleanPath(rootDir.filePath(art.path));
        }
        refs.append(ref);
    }
    return refs;
}

} // namespace

QString AiSpecialistProposal::roleToString(AiSpecialistRole r)
{
    switch (r) {
    case AiSpecialistRole::DrawingAnalyst: return QStringLiteral("drawing_analyst");
    case AiSpecialistRole::SpecAnalyst: return QStringLiteral("spec_analyst");
    case AiSpecialistRole::VerificationAuditor: return QStringLiteral("verification_auditor");
    case AiSpecialistRole::DisciplineAr: return QStringLiteral("discipline_ar");
    case AiSpecialistRole::DisciplineKr: return QStringLiteral("discipline_kr");
    case AiSpecialistRole::DisciplineMep: return QStringLiteral("discipline_mep");
    case AiSpecialistRole::NormController: return QStringLiteral("norm_controller");
    }
    return QStringLiteral("drawing_analyst");
}

QString AiSpecialistProposal::roleDisplayName(AiSpecialistRole r)
{
    switch (r) {
    case AiSpecialistRole::DrawingAnalyst: return QStringLiteral("Аналитик чертежей");
    case AiSpecialistRole::SpecAnalyst: return QStringLiteral("Аналитик спецификаций");
    case AiSpecialistRole::VerificationAuditor: return QStringLiteral("Аудитор верификации");
    case AiSpecialistRole::DisciplineAr: return QStringLiteral("АР");
    case AiSpecialistRole::DisciplineKr: return QStringLiteral("КР");
    case AiSpecialistRole::DisciplineMep: return QStringLiteral("ЭОМ/ОВ/ВК");
    case AiSpecialistRole::NormController: return QStringLiteral("Нормоконтролёр");
    }
    return QStringLiteral("Специалист");
}

bool AiSpecialistProposal::roleFromString(const QString &str, AiSpecialistRole *outRole)
{
    const QString k = str.trimmed().toLower();
    AiSpecialistRole r = AiSpecialistRole::DrawingAnalyst;
    if (k == QLatin1String("ar") || k == QLatin1String("discipline_ar")
        || k == QStringLiteral("ар") || k == QStringLiteral("архитектура")) {
        r = AiSpecialistRole::DisciplineAr;
    } else if (k == QLatin1String("kr") || k == QLatin1String("discipline_kr")
               || k == QStringLiteral("кр") || k == QStringLiteral("конструкции")) {
        r = AiSpecialistRole::DisciplineKr;
    } else if (k == QLatin1String("mep") || k == QLatin1String("eom")
               || k == QLatin1String("ov") || k == QLatin1String("vk")
               || k == QLatin1String("ov/vk") || k == QLatin1String("eom/ov/vk")
               || k == QLatin1String("discipline_mep")
               || k == QStringLiteral("эом") || k == QStringLiteral("ов") || k == QStringLiteral("вк")
               || k == QStringLiteral("эом/ов/вк") || k == QStringLiteral("инженерия")) {
        r = AiSpecialistRole::DisciplineMep;
    } else if (k == QLatin1String("norm") || k == QLatin1String("norm_controller")
               || k == QLatin1String("normcontrol")
               || k == QStringLiteral("норм") || k == QStringLiteral("нормоконтроль")
               || k == QStringLiteral("нормоконтролёр")) {
        r = AiSpecialistRole::NormController;
    } else if (k == QLatin1String("drawing_analyst")) {
        r = AiSpecialistRole::DrawingAnalyst;
    } else if (k == QLatin1String("spec_analyst")) {
        r = AiSpecialistRole::SpecAnalyst;
    } else if (k == QLatin1String("verification_auditor")) {
        r = AiSpecialistRole::VerificationAuditor;
    } else {
        return false;
    }
    if (outRole) *outRole = r;
    return true;
}

QJsonObject AiSpecialistProposal::toJson() const
{
    QJsonArray evArr;
    for (const AiDocumentLocator &l : evidenceRefs) evArr.append(l.toJson());
    return QJsonObject{
        {QStringLiteral("role"), roleToString(role)},
        {QStringLiteral("role_display"), roleDisplayName(role)},
        {QStringLiteral("discipline_code"), disciplineCode},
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
        {QStringLiteral("measured_context_tokens"), measuredContextTokens},
        {QStringLiteral("isolated_message_count"), isolatedMessageCount},
        {QStringLiteral("blocked_write_attempts"), blockedWriteAttempts},
        {QStringLiteral("blocked_tools"), QJsonArray::fromStringList(blockedTools)},
        {QStringLiteral("allowed_doc_ids"), QJsonArray::fromStringList(allowedDocIdsPassed)},
        {QStringLiteral("writes_allowed"), writesAllowed},
        {QStringLiteral("produced_artifacts"), QJsonArray::fromStringList(producedArtifacts)}
    };
}

QJsonObject AiProjectTeamTaskSpec::toJson() const
{
    QJsonArray docsArr;
    for (const AiDocumentRef &d : docRefs) docsArr.append(d.toJson());
    return QJsonObject{
        {QStringLiteral("task_id"), taskId},
        {QStringLiteral("role"), AiSpecialistProposal::roleToString(role)},
        {QStringLiteral("role_display"), AiSpecialistProposal::roleDisplayName(role)},
        {QStringLiteral("discipline_code"), disciplineCode},
        {QStringLiteral("title"), title},
        {QStringLiteral("prompt"), prompt},
        {QStringLiteral("doc_refs"), docsArr},
        {QStringLiteral("tool_groups"), QJsonArray::fromStringList(toolGroups)},
        {QStringLiteral("depends_on_task_ids"), QJsonArray::fromStringList(dependsOnTaskIds)}
    };
}

QJsonObject AiProjectTeamReport::toJson() const
{
    QJsonArray planArr;
    for (const AiProjectTeamTaskSpec &t : plan) planArr.append(t.toJson());
    QJsonArray propArr;
    for (const AiSpecialistProposal &p : proposals) propArr.append(p.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("partial"), partial},
        {QStringLiteral("cancelled"), cancelled},
        {QStringLiteral("error"), error},
        {QStringLiteral("user_goal"), userGoal},
        {QStringLiteral("twin_file_path"), twinFilePath},
        {QStringLiteral("project_root_dir"), projectRootDir},
        {QStringLiteral("twin_ir_sha256"), twinIrSha256},
        {QStringLiteral("project_code"), projectCode},
        {QStringLiteral("project_name"), projectName},
        {QStringLiteral("twin_digest_markdown"), twinDigestMarkdown},
        {QStringLiteral("twin_digest_tokens"), twinDigestTokens},
        {QStringLiteral("twin_in_sync"), twinInSync},
        {QStringLiteral("twin_stale_artifacts_count"), twinStaleArtifactsCount},
        {QStringLiteral("plan"), planArr},
        {QStringLiteral("proposals"), propArr},
        {QStringLiteral("completed_disciplines"), completedDisciplines},
        {QStringLiteral("failed_disciplines"), failedDisciplines},
        {QStringLiteral("total_findings"), totalFindings},
        {QStringLiteral("total_blocked_write_attempts"), totalBlockedWriteAttempts},
        {QStringLiteral("budget_after"), budgetAfter.toJson()},
        {QStringLiteral("final_summary_markdown"), finalSummaryMarkdown},
        {QStringLiteral("consolidated_actions"), consolidatedActions}
    };
}

AiSpecialistProposal AiSpecialistDelegator::runSpecialist(const AiSpecialistTaskRequest &request,
                                                          AiExecutionBudget &parentBudgetInOut,
                                                          AiAgentService *toolService,
                                                          const std::shared_ptr<IAiModelTransport> &transport) const
{
    AiSpecialistProposal prop;
    prop.role = request.role;
    prop.disciplineCode = roleDisciplineCode(request.role);

    if (request.delegationDepth >= 1) {
        prop.denied = true;
        prop.denialCode = QStringLiteral("recursive_delegation_forbidden");
        prop.error = QStringLiteral("Повторное делегирование специалистам запрещено (depth=%1).").arg(request.delegationDepth);
        return prop;
    }

    if (request.cancelToken && request.cancelToken->load()) {
        prop.denied = true;
        prop.denialCode = QStringLiteral("cancelled");
        prop.error = QStringLiteral("Выполнение специалиста (%1) отменено до запуска.")
                         .arg(AiSpecialistProposal::roleDisplayName(request.role));
        return prop;
    }

    QString budgetReason;
    if (parentBudgetInOut.isExhausted(&budgetReason)) {
        prop.denied = true;
        prop.denialCode = QStringLiteral("parent_budget_exhausted");
        prop.error = budgetReason;
        return prop;
    }

    if (!transport) {
        prop.ok = false;
        prop.error = QStringLiteral("Не задан транспорт модели (IAiModelTransport) для субагента.");
        return prop;
    }

    prop.writesAllowed = request.allowWrites;

    AiToolExecutionContext childCtx;
    if (request.allowWrites) {
        const QStringList writeRoots = !request.allowedWriteRoots.isEmpty()
            ? request.allowedWriteRoots
            : (request.hasParentAccessContext ? request.parentAccessContext.fileBoundary.allowedWriteRoots : QStringList{});
        const QStringList readRoots = !request.allowedReadRoots.isEmpty()
            ? request.allowedReadRoots
            : (request.hasParentAccessContext ? request.parentAccessContext.fileBoundary.allowedReadRoots : writeRoots);

        if (!writeRoots.isEmpty()) {
            childCtx = AiToolExecutionContext::makeInteractiveChat(2 /*Autonomous*/, writeRoots, false);
            childCtx.channel = QStringLiteral("cli_headless");
            childCtx.fileBoundary.enforceBoundaries = true;
            childCtx.fileBoundary.allowedReadRoots = readRoots;
            childCtx.fileBoundary.allowedWriteRoots = writeRoots;
            childCtx.fileBoundary.workspaceOutputRoot = !request.workspaceOutputRoot.isEmpty()
                ? request.workspaceOutputRoot
                : writeRoots.first();
            childCtx.fileBoundary.allowTransactionalInPlaceUpdate = true;
        } else {
            childCtx = AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("cli_headless"));
        }
        childCtx.forceNoDbUpload = true;
        childCtx.allowProjectMutate = false;
        childCtx.allowScheduleMutate = false;
        childCtx.allowExternalProcesses = false;
        childCtx.allowNetwork = false;
        if (request.hasParentAccessContext) {
            childCtx = childCtx.intersectWith(request.parentAccessContext);
            // Never escalate past parent's channel-derived write permissions or roots
            childCtx.allowProjectMutate = false;
            childCtx.allowScheduleMutate = false;
            childCtx.allowNetwork = false;
            childCtx.forceNoDbUpload = true;
            if (!request.parentAccessContext.allowLocalExport) {
                prop.denied = true;
                prop.denialCode = QStringLiteral("local_export_forbidden");
                prop.error = QStringLiteral("Родительский запуск работает без права записи; субагент с allow_writes=true запрещён.");
                return prop;
            }
        }
    } else {
        // Strict privilege narrowing: read-only, zero local exports, zero project mutation, zero external apps
        childCtx = AiToolExecutionContext::makeReadOnly(QStringLiteral("cli_headless"), false);
        if (!request.allowedReadRoots.isEmpty()) {
            childCtx.fileBoundary.enforceBoundaries = true;
            childCtx.fileBoundary.allowedReadRoots = request.allowedReadRoots;
            childCtx.fileBoundary.allowedWriteRoots.clear();
        } else if (request.hasParentAccessContext && request.parentAccessContext.fileBoundary.enforceBoundaries) {
            childCtx.fileBoundary.enforceBoundaries = true;
            childCtx.fileBoundary.allowedReadRoots = request.parentAccessContext.fileBoundary.allowedReadRoots;
            childCtx.fileBoundary.allowedWriteRoots.clear();
        }
        if (request.hasParentAccessContext && !request.parentAccessContext.sessionSpillDir.isEmpty()) {
            childCtx.sessionSpillDir = request.parentAccessContext.sessionSpillDir;
        }
    }

    AiRunContext runCtx = AiRunContext::create(QStringLiteral("cli_headless"), childCtx);
    runCtx.runId = QStringLiteral("spec_%1_%2").arg(AiSpecialistProposal::roleToString(request.role)).arg(parentBudgetInOut.usedModelRequests);
    if (request.cancelToken) {
        runCtx.cancelToken = request.cancelToken;
    }

    AiWorkingContextDigest minimalDigest;
    for (const AiDocumentRef &doc : request.allowedDocRefs) {
        minimalDigest.activeDocuments.append(doc);
        prop.allowedDocIdsPassed << (doc.logicalId.isEmpty() ? doc.displayPath : doc.logicalId);
    }

    AiAgentRunnerConfig cfg;
    cfg.profile = request.profile;
    cfg.systemPrompt = request.domainNeutral
        ? domainNeutralSystemPrompt(request.taskTitle, request.allowWrites, request.allowedDocRefs, childCtx.fileBoundary.allowedWriteRoots)
        : roleSystemPrompt(request.role, request.allowedDocRefs, request.sharedTwinDigestMarkdown);
    cfg.toolScope = AiToolScope::Auto;
    cfg.readOnlyAttachments = !request.allowWrites;
    cfg.delegationDepth = request.delegationDepth + 1;
    cfg.contextWindowTokens = request.domainNeutral
        ? qBound(2048, request.contextWindowTokens, 35000) // never above the real window; the runner shortens the request
        : qMax(4096, request.contextWindowTokens);
    for (const QString &grp : request.allowedToolGroups) {
        const QString tg = grp.trimmed().toLower();
        if (!tg.isEmpty()) cfg.initialActiveGroups.insert(tg);
    }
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
    const int baseSteps = request.maxStepsOverride > 0
        ? qBound(2, request.maxStepsOverride, 12)
        : qBound(2, cfg.executionBudget.maxModelRequests + 1, 10);
    cfg.maxSteps = qMin(baseSteps, qMax(2, cfg.executionBudget.maxModelRequests + 1));

    AiAgentRunnerDeps deps;
    deps.toolService = toolService;
    deps.transport = transport;
    deps.workspaceOverlay = request.workspaceOverlay;
    deps.toolInterceptor = request.toolInterceptor;
    deps.toolInterceptorOnlyForWrites = request.toolInterceptorOnlyForWrites;
    deps.delegatedToolObserver = request.toolObserver;

    AiAgentRunner runner(runCtx, cfg, deps);
    runner.setWorkingDigest(minimalDigest);
    const auto toolObserverGuard = std::make_shared<int>(1);
    if (request.toolObserver) {
        runner.addObserver(toolObserverGuard, [&request](const AiAgentEvent &ev) {
            if (ev.kind != QLatin1String("tool_executed")) return;
            request.toolObserver(ev.payload.value(QStringLiteral("tool")).toString(),
                                 ev.payload.value(QStringLiteral("args")).toObject(),
                                 ev.payload.value(QStringLiteral("result")).toObject());
        });
    }

    QEventLoop asyncLoop;
    auto observerGuard = std::make_shared<int>(1);
    if (!transport->isOffline() && QCoreApplication::instance() != nullptr) {
        runner.addObserver(observerGuard, [&asyncLoop](const AiAgentEvent &ev) {
            if (AiAgentRunner::isTerminalState(ev.state)
                || ev.state == AiAgentRunState::WaitingInput
                || ev.state == AiAgentRunState::WaitingApproval) {
                if (asyncLoop.isRunning()) {
                    asyncLoop.quit();
                }
            }
        });
    }

    runner.start(0, request.prompt);

    if (!AiAgentRunner::isTerminalState(runner.state())
        && runner.state() != AiAgentRunState::WaitingInput
        && runner.state() != AiAgentRunState::WaitingApproval
        && !transport->isOffline()
        && QCoreApplication::instance() != nullptr) {
        QTimer cancelPoll;
        cancelPoll.setInterval(150);
        QObject::connect(&cancelPoll, &QTimer::timeout, &asyncLoop, [&]() {
            if (request.cancelToken && request.cancelToken->load()) {
                runner.cancel(runner.stateVersion());
                if (asyncLoop.isRunning()) asyncLoop.quit();
            }
        });
        cancelPoll.start();

        QTimer timeoutTimer;
        timeoutTimer.setSingleShot(true);
        timeoutTimer.setInterval(120000);
        QObject::connect(&timeoutTimer, &QTimer::timeout, &asyncLoop, [&]() {
            if (!AiAgentRunner::isTerminalState(runner.state())) {
                runner.cancel(runner.stateVersion());
            }
            if (asyncLoop.isRunning()) asyncLoop.quit();
        });
        timeoutTimer.start();

        asyncLoop.exec();
    }

    const AiExecutionBudget &usedBudget = runner.executionBudget();
    prop.usedRequests = usedBudget.usedModelRequests;
    prop.usedToolCalls = usedBudget.usedToolCalls;
    prop.usedTokens = usedBudget.usedTotalTokens;
    prop.usedCostUsd = usedBudget.usedCostUsd;
    prop.measuredContextTokens = runner.lastMeasuredBudget().totalTokens;
    prop.isolatedMessageCount = runner.messages().size();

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
            for (const char *ak : {"output_path", "output_dwg", "output_xlsx", "output_docx", "output_pdf"}) {
                const QString ap = tr.result.value(QLatin1String(ak)).toString().trimmed();
                if (!ap.isEmpty() && !prop.producedArtifacts.contains(ap)) {
                    prop.producedArtifacts.append(ap);
                }
            }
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
        const QString jsonSummary = o.value(QStringLiteral("summary")).toString().trimmed();
        if (!jsonSummary.isEmpty()) prop.summary = jsonSummary;
        prop.proposedActions = o.value(QStringLiteral("proposed_actions")).toArray();
        prop.findingsCount = o.value(QStringLiteral("findings_count")).toInt(prop.proposedActions.size());
    } else if (!prop.summary.trimmed().isEmpty()) {
        prop.proposedActions.append(QJsonObject{
            {QStringLiteral("proposal"), prop.summary},
            {QStringLiteral("role"), AiSpecialistProposal::roleToString(request.role)},
            {QStringLiteral("read_only_proposal"), !request.allowWrites}
        });
        prop.findingsCount = 1;
    }

    // Refused writes of a read-only specialist are in blockedTools; a failed write of the others must reach the lead agent.
    if (request.allowWrites && !runner.unfinishedNote().isEmpty()) prop.summary += QStringLiteral("\n\n") + runner.unfinishedNote();

    prop.ok = (runner.state() == AiAgentRunState::Completed);
    if (!prop.ok && prop.error.isEmpty()) {
        prop.error = runner.lastError();
        if (prop.error.isEmpty() && runner.state() == AiAgentRunState::Cancelled) {
            prop.error = QStringLiteral("Отменено");
        }
    }
    return prop;
}

bool AiSpecialistDelegator::decomposeProjectTeamPlan(const AiProjectTeamRequest &request,
                                                     QList<AiProjectTeamTaskSpec> &planOut,
                                                     AiProjectTeamReport *metaOut,
                                                     QString *errOut)
{
    planOut.clear();
    if (metaOut) {
        metaOut->userGoal = request.userGoal.trimmed();
        metaOut->plan.clear();
    }

    if (request.delegationDepth >= 1) {
        const QString msg = QStringLiteral("Повторное вложенное делегирование Проектной команды запрещено (depth=%1).")
                                .arg(request.delegationDepth);
        if (errOut) *errOut = msg;
        if (metaOut) metaOut->error = msg;
        return false;
    }

    const QString goal = request.userGoal.trimmed();
    if (goal.isEmpty()) {
        const QString msg = QStringLiteral("Не указана инженерная цель задачи (user_goal) для режима «Проектная команда».");
        if (errOut) *errOut = msg;
        if (metaOut) metaOut->error = msg;
        return false;
    }

    AiBuildingIr ir;
    QString twinPath = request.twinFilePath.trimmed();
    QString loadErr;
    if (!request.inlineTwinJson.isEmpty()) {
        if (!AiBuildingIr::fromJson(request.inlineTwinJson, ir, &loadErr)) {
            const QString msg = QStringLiteral("Не удалось разобрать inline project_twin.json: %1").arg(loadErr);
            if (errOut) *errOut = msg;
            if (metaOut) metaOut->error = msg;
            return false;
        }
    } else {
        if (twinPath.isEmpty() && !request.projectFolderPath.trimmed().isEmpty()) {
            twinPath = AiProjectTwinSync::findProjectTwinInFolder(request.projectFolderPath.trimmed(), true);
        }
        if (twinPath.isEmpty()) {
            const QString msg = QStringLiteral("Не найден файл project_twin.json для запуска режима «Проектная команда».");
            if (errOut) *errOut = msg;
            if (metaOut) metaOut->error = msg;
            return false;
        }
        if (!AiBuildingIr::loadFromFile(twinPath, ir, &loadErr)) {
            const QString msg = QStringLiteral("Ошибка загрузки project_twin.json (%1): %2").arg(twinPath, loadErr);
            if (errOut) *errOut = msg;
            if (metaOut) metaOut->error = msg;
            return false;
        }
        twinPath = QDir::cleanPath(QFileInfo(twinPath).absoluteFilePath());
    }

    const QString irSha = ir.computeModelSha256();
    const QString rootDir = twinPath.isEmpty()
        ? QDir::cleanPath(request.projectFolderPath.trimmed())
        : AiProjectTwinSync::inferProjectRootDir(twinPath, ir, request.projectFolderPath.trimmed());

    AiProjectSyncReport syncRep;
    if (!rootDir.isEmpty()) {
        syncRep = AiProjectTwinSync::checkProjectSync(ir, rootDir, nullptr);
    }

    const int digestCap = qBound(256, request.twinDigestMaxTokens, 2400);
    const AiProjectDigest digest = AiProjectTwinSync::generateProjectDigest(
        ir, syncRep.ok ? &syncRep : nullptr, digestCap);
    QString fullDigestMd = digest.markdown.trimmed();

    const AiIrValidationReport valRep = ir.validate();
    if (!valRep.errors.isEmpty() || !valRep.warnings.isEmpty()) {
        QStringList valLines;
        for (int i = 0; i < qMin(5, valRep.errors.size()); ++i) {
            valLines << QStringLiteral("- [ERROR rule %1] %2").arg(valRep.errors.at(i).rule).arg(valRep.errors.at(i).message);
        }
        for (int i = 0; i < qMin(4, valRep.warnings.size()); ++i) {
            valLines << QStringLiteral("- [WARN rule %1] %2").arg(valRep.warnings.at(i).rule).arg(valRep.warnings.at(i).message);
        }
        fullDigestMd += QStringLiteral("\n\n### Замечания валидации Building IR (%1 error, %2 warning):\n%3")
                            .arg(valRep.errors.size())
                            .arg(valRep.warnings.size())
                            .arg(valLines.join(QLatin1Char('\n')));
    }

    QList<AiSpecialistRole> roles = request.disciplines;
    if (roles.isEmpty()) {
        roles = {
            AiSpecialistRole::DisciplineAr,
            AiSpecialistRole::DisciplineKr,
            AiSpecialistRole::DisciplineMep,
            AiSpecialistRole::NormController
        };
    }

    QStringList nonNormTaskIds;
    for (int i = 0; i < roles.size(); ++i) {
        const AiSpecialistRole role = roles.at(i);
        const QString code = roleDisciplineCode(role);
        const QString disp = AiSpecialistProposal::roleDisplayName(role);

        AiProjectTeamTaskSpec spec;
        spec.taskId = QStringLiteral("team_%1_%2")
                          .arg(code.isEmpty() ? AiSpecialistProposal::roleToString(role) : code.toLower())
                          .arg(i + 1);
        spec.role = role;
        spec.disciplineCode = code.isEmpty() ? AiSpecialistProposal::roleToString(role).toUpper() : code;
        spec.title = QStringLiteral("Раздел %1: анализ по задаче ГИП").arg(disp);
        spec.docRefs = buildScopedDocRefs(ir, twinPath, rootDir, irSha, role);
        spec.toolGroups = defaultToolGroupsForRole(role);
        if (role == AiSpecialistRole::NormController && !nonNormTaskIds.isEmpty()) {
            spec.dependsOnTaskIds = nonNormTaskIds;
        } else {
            nonNormTaskIds.append(spec.taskId);
        }

        spec.prompt = QStringLiteral(
                          "Общая задача ГИП (проект %1 / %2, IR SHA-256: %3):\n%4\n\n"
                          "Выполни изолированный аудит и предложения строго в зоне ответственности дисциплины «%5» "
                          "(режим ТОЛЬКО ЧТЕНИЕ). Укажи конкретные ссылки на оси/помещения/элементы/артефакты и верни JSON: "
                          "{\"summary\": \"...\", \"findings_count\": <int>, \"proposed_actions\": [{\"action\": \"...\", \"target\": \"...\"}]}.")
                          .arg(ir.project.code.isEmpty() ? QStringLiteral("TWIN") : ir.project.code,
                               ir.project.name.isEmpty() ? QStringLiteral("Объект") : ir.project.name,
                               irSha.left(12),
                               goal,
                               disp);
        planOut.append(spec);
    }

    if (metaOut) {
        metaOut->twinFilePath = twinPath;
        metaOut->projectRootDir = rootDir;
        metaOut->twinIrSha256 = irSha;
        metaOut->projectCode = ir.project.code;
        metaOut->projectName = ir.project.name;
        metaOut->twinDigestMarkdown = fullDigestMd;
        metaOut->twinDigestTokens = digest.estimatedTokens;
        metaOut->twinInSync = syncRep.ok ? syncRep.inSync : false;
        metaOut->twinStaleArtifactsCount = syncRep.ok ? (syncRep.staleCount + syncRep.missingCount) : 0;
        metaOut->plan = planOut;
    }
    return true;
}

AiProjectTeamReport AiSpecialistDelegator::runProjectTeam(const AiProjectTeamRequest &request,
                                                          AiAgentService *toolService,
                                                          const std::shared_ptr<IAiModelTransport> &sharedTransport,
                                                          const SpecialistTransportFactory &transportFactory,
                                                          const AiProjectTeamCallbacks &callbacks) const
{
    AiProjectTeamReport report;
    report.userGoal = request.userGoal.trimmed();

    QString planErr;
    if (!decomposeProjectTeamPlan(request, report.plan, &report, &planErr)) {
        report.ok = false;
        report.error = planErr;
        return report;
    }

    if (callbacks.onPlanReady) {
        callbacks.onPlanReady(report.plan, report.twinIrSha256);
    }

    if (request.cancelToken && request.cancelToken->load()) {
        report.ok = false;
        report.cancelled = true;
        report.error = QStringLiteral("Выполнение «Проектной команды» отменено до запуска специалистов.");
        return report;
    }

    AiExecutionBudget budget = request.totalBudget;
    if (budget.maxModelRequests <= 0 && budget.maxToolCalls <= 0
        && budget.maxTotalTokens <= 0 && budget.maxCostUsd <= 0.0) {
        budget.maxModelRequests = qMax(8, report.plan.size() * 4);
        budget.maxToolCalls = qMax(16, report.plan.size() * 8);
    }

    QStringList readRoots;
    if (!report.projectRootDir.isEmpty()) readRoots << report.projectRootDir;
    if (!report.twinFilePath.isEmpty()) {
        const QString twinDir = QFileInfo(report.twinFilePath).absolutePath();
        if (!twinDir.isEmpty() && !readRoots.contains(twinDir)) readRoots << twinDir;
    }

    QStringList priorDisciplineSummaries;
    const int total = report.plan.size();
    for (int idx = 0; idx < total; ++idx) {
        const AiProjectTeamTaskSpec &task = report.plan.at(idx);

        if (request.cancelToken && request.cancelToken->load()) {
            report.cancelled = true;
            report.partial = (report.completedDisciplines > 0);
            report.error = QStringLiteral("Режим «Проектная команда» прерван пользователем на шаге %1 из %2.")
                               .arg(idx + 1).arg(total);
            break;
        }

        QString budgetErr;
        if (budget.isExhausted(&budgetErr)) {
            AiSpecialistProposal deniedProp;
            deniedProp.role = task.role;
            deniedProp.disciplineCode = task.disciplineCode;
            deniedProp.ok = false;
            deniedProp.denied = true;
            deniedProp.denialCode = QStringLiteral("parent_budget_exhausted");
            deniedProp.error = budgetErr;
            report.proposals.append(deniedProp);
            ++report.failedDisciplines;
            report.partial = (report.completedDisciplines > 0);
            if (report.error.isEmpty()) report.error = budgetErr;
            if (callbacks.onSpecialistCompleted) {
                callbacks.onSpecialistCompleted(task, deniedProp, idx, total);
            }
            break;
        }

        if (callbacks.onSpecialistStarted) {
            callbacks.onSpecialistStarted(task, idx, total);
        }

        QString taskPrompt = task.prompt;
        if (task.role == AiSpecialistRole::NormController && !priorDisciplineSummaries.isEmpty()) {
            taskPrompt += QStringLiteral("\n\n=== Краткие результаты разделов для сводного нормоконтроля ===\n")
                        + priorDisciplineSummaries.join(QLatin1Char('\n'));
        }

        AiSpecialistTaskRequest specReq;
        specReq.role = task.role;
        specReq.prompt = taskPrompt;
        specReq.allowedDocRefs = task.docRefs;
        specReq.budgetSlice = request.perSpecialistBudget;
        if (specReq.budgetSlice.maxModelRequests <= 0) specReq.budgetSlice.maxModelRequests = 4;
        if (specReq.budgetSlice.maxToolCalls <= 0) specReq.budgetSlice.maxToolCalls = 8;
        specReq.delegationDepth = request.delegationDepth;
        specReq.sharedTwinDigestMarkdown = report.twinDigestMarkdown;
        specReq.allowedToolGroups = task.toolGroups;
        specReq.allowedReadRoots = readRoots;
        specReq.profile = request.profile;
        specReq.contextWindowTokens = request.perSpecialistContextWindowTokens;
        specReq.cancelToken = request.cancelToken;

        const std::shared_ptr<IAiModelTransport> tx = transportFactory
            ? transportFactory(task.role, task)
            : sharedTransport;
        AiSpecialistProposal prop = runSpecialist(specReq, budget, toolService, tx);
        if (prop.disciplineCode.isEmpty()) {
            prop.disciplineCode = task.disciplineCode;
        }

        report.proposals.append(prop);
        report.totalBlockedWriteAttempts += prop.blockedWriteAttempts;
        if (prop.ok) {
            ++report.completedDisciplines;
            report.totalFindings += prop.findingsCount;
            const QString compactSum = prop.summary.simplified().left(320);
            priorDisciplineSummaries.append(QStringLiteral("- [%1 / %2] (находок: %3): %4")
                                                .arg(task.disciplineCode,
                                                     AiSpecialistProposal::roleDisplayName(task.role))
                                                .arg(prop.findingsCount)
                                                .arg(compactSum));
            for (const QJsonValue &actVal : prop.proposedActions) {
                if (actVal.isObject()) {
                    QJsonObject actObj = actVal.toObject();
                    actObj.insert(QStringLiteral("discipline"), task.disciplineCode);
                    actObj.insert(QStringLiteral("role"), AiSpecialistProposal::roleToString(task.role));
                    report.consolidatedActions.append(actObj);
                } else if (!actVal.toString().trimmed().isEmpty()) {
                    report.consolidatedActions.append(QJsonObject{
                        {QStringLiteral("discipline"), task.disciplineCode},
                        {QStringLiteral("role"), AiSpecialistProposal::roleToString(task.role)},
                        {QStringLiteral("action"), actVal.toString().trimmed()}
                    });
                }
            }
        } else {
            ++report.failedDisciplines;
            if (report.error.isEmpty() && !prop.error.isEmpty()) {
                report.error = prop.error;
            }
        }

        if (callbacks.onSpecialistCompleted) {
            callbacks.onSpecialistCompleted(task, prop, idx, total);
        }

        if (request.cancelToken && request.cancelToken->load()) {
            report.cancelled = true;
            report.partial = (report.completedDisciplines > 0);
            if (report.error.isEmpty()) {
                report.error = QStringLiteral("Режим «Проектная команда» отменён пользователем.");
            }
            break;
        }
    }

    report.budgetAfter = budget;
    report.ok = (!report.cancelled && report.completedDisciplines > 0 && report.failedDisciplines == 0);
    if (!report.cancelled && report.completedDisciplines > 0 && report.failedDisciplines > 0) {
        report.partial = true;
    }

    // Assemble final consolidated GIP report in Markdown
    QStringList md;
    md << QStringLiteral("## Сводный отчёт ГИП («Проектная команда»)");
    md << QStringLiteral("- **Проект**: %1 — %2 | **IR SHA-256**: `%3`")
              .arg(report.projectCode.isEmpty() ? QStringLiteral("TWIN") : report.projectCode,
                   report.projectName.isEmpty() ? QStringLiteral("Объект") : report.projectName,
                   report.twinIrSha256.left(12));
    md << QStringLiteral("- **Статус синхронизации Project Twin**: %1 | **Завершено дисциплин**: %2/%3 | **Всего замечаний/находок**: %4")
              .arg(report.twinInSync
                       ? QStringLiteral("IN_SYNC")
                       : QStringLiteral("OUT_OF_SYNC (устарело/отсутствует: %1)").arg(report.twinStaleArtifactsCount))
              .arg(report.completedDisciplines)
              .arg(report.plan.size())
              .arg(report.totalFindings);
    if (report.totalBlockedWriteAttempts > 0) {
        md << QStringLiteral("- **Изоляция субагентов**: заблокировано попыток записи — %1 (строгий режим только чтение).")
                  .arg(report.totalBlockedWriteAttempts);
    }
    md << QString();

    for (const AiSpecialistProposal &p : report.proposals) {
        const QString title = QStringLiteral("### %1 (`%2`)").arg(
            AiSpecialistProposal::roleDisplayName(p.role),
            p.disciplineCode.isEmpty() ? AiSpecialistProposal::roleToString(p.role) : p.disciplineCode);
        md << title;
        if (!p.ok) {
            md << QStringLiteral("- **Статус**: ошибка/отказ (`%1`): %2")
                      .arg(p.denialCode.isEmpty() ? QStringLiteral("failed") : p.denialCode, p.error);
        } else {
            md << QStringLiteral("- **Находок**: %1 | **Запросов**: %2 | **Контекст**: %3 ток. (%4 сообщ.)")
                      .arg(p.findingsCount)
                      .arg(p.usedRequests)
                      .arg(p.measuredContextTokens)
                      .arg(p.isolatedMessageCount);
            if (!p.summary.trimmed().isEmpty()) {
                md << QStringLiteral("- **Заключение**: %1").arg(p.summary.trimmed());
            }
        }
        md << QString();
    }

    if (!report.consolidatedActions.isEmpty()) {
        md << QStringLiteral("### Предлагаемые мероприятия к согласованию (%1):").arg(report.consolidatedActions.size());
        for (int i = 0; i < report.consolidatedActions.size(); ++i) {
            const QJsonObject act = report.consolidatedActions.at(i).toObject();
            const QString desc = !act.value(QStringLiteral("action")).toString().trimmed().isEmpty()
                ? act.value(QStringLiteral("action")).toString().trimmed()
                : act.value(QStringLiteral("proposal")).toString().trimmed();
            const QString tgt = act.value(QStringLiteral("target")).toString().trimmed();
            md << QStringLiteral("%1. **[%2]** %3%4")
                      .arg(i + 1)
                      .arg(act.value(QStringLiteral("discipline")).toString())
                      .arg(desc)
                      .arg(tgt.isEmpty() ? QString() : QStringLiteral(" (`%1`)").arg(tgt));
        }
        md << QString();
    }

    md << QStringLiteral("_Общий расход бюджета ГИП: запросов %1, вызовов инструментов %2, токенов %3, стоимость $%4._")
              .arg(budget.usedModelRequests)
              .arg(budget.usedToolCalls)
              .arg(budget.usedTotalTokens)
              .arg(budget.usedCostUsd, 0, 'f', 4);
    report.finalSummaryMarkdown = md.join(QLatin1Char('\n'));
    return report;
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
