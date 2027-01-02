#include "AiSpecialistDelegator.h"

#include "runtime/AiRunCheckpointStore.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#include <QTimer>
#include <future>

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

    const QString teamCkDir = (!report.projectRootDir.isEmpty())
        ? QDir(report.projectRootDir).filePath(QStringLiteral(".engicore_checkpoints"))
        : QString();
    auto syncTeamWorkPackage = [&](const AiProjectTeamTaskSpec &task,
                                   const QString &newStatus,
                                   const QString &summaryText) {
        if (request.twinFilePath.isEmpty() || !QFileInfo::exists(request.twinFilePath)) return;
        AiBuildingIr wpIr;
        if (!AiBuildingIr::loadFromFile(request.twinFilePath, wpIr, nullptr) || wpIr.workPackages.isEmpty()) return;
        const QString discLow = task.disciplineCode.trimmed().toLower();
        const QString taskLow = task.taskId.trimmed().toLower();
        bool changed = false;
        AiWorkPackageSpec matchedPkg;
        for (AiWorkPackageSpec &wp : wpIr.workPackages) {
            const QString idLow = wp.id.trimmed().toLower();
            const QString scopeLow = wp.ownerScope.trimmed().toLower();
            const bool match = (!taskLow.isEmpty() && idLow == taskLow) ||
                               (!discLow.isEmpty() && (idLow.contains(discLow) || scopeLow.contains(discLow)));
            if (!match) continue;
            wp.status = newStatus;
            wp.lastIrSha256 = wpIr.computeModelSha256();
            matchedPkg = wp;
            changed = true;
            break;
        }
        if (!changed) return;
        wpIr.saveToFile(request.twinFilePath, nullptr);
        if (!teamCkDir.isEmpty() && newStatus != QLatin1String("running")) {
            AiRunCheckpointStore store(teamCkDir);
            AiRunCheckpoint ck;
            ck.runId = QStringLiteral("wp_%1").arg(matchedPkg.id);
            ck.sessionId = QStringLiteral("project_team");
            ck.channel = QStringLiteral("project_team");
            ck.state = (newStatus == QLatin1String("verified")) ? AiAgentRunState::Completed : AiAgentRunState::Failed;
            ck.decisions = QStringList{
                QStringLiteral("package_id=%1").arg(matchedPkg.id),
                QStringLiteral("owner_scope=%1").arg(matchedPkg.ownerScope),
                QStringLiteral("status=%1").arg(newStatus),
                QStringLiteral("ir_sha256=%1").arg(matchedPkg.lastIrSha256)
            };
            ck.finalAnswer = summaryText;
            ck.savedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
            store.saveCheckpointAtomic(ck, nullptr);
        }
    };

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

        syncTeamWorkPackage(task, QStringLiteral("running"), QString());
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
        syncTeamWorkPackage(task, prop.ok ? QStringLiteral("verified") : QStringLiteral("needs_fix"),
                            prop.ok ? prop.summary : prop.error);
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

QJsonObject AiWorkPackageStageResult::toJson() const
{
    QJsonObject o{
        {QStringLiteral("package_id"), packageId},
        {QStringLiteral("owner_scope"), ownerScope},
        {QStringLiteral("status"), status},
        {QStringLiteral("execution_count"), executionCount},
        {QStringLiteral("retry_count"), retryCount},
        {QStringLiteral("coordination_rounds_used"), coordinationRoundsUsed},
        {QStringLiteral("open_requests_count"), openRequestsCount},
        {QStringLiteral("estimated_tokens"), estimatedTokens},
        {QStringLiteral("duration_ms"), static_cast<qint64>(durationMs)}
    };
    if (!checkpointPath.isEmpty()) o.insert(QStringLiteral("checkpoint_path"), checkpointPath);
    if (!lastIrSha256.isEmpty()) o.insert(QStringLiteral("last_ir_sha256"), lastIrSha256);
    if (!error.isEmpty()) o.insert(QStringLiteral("error"), error);
    return o;
}

QJsonObject AiWorkPackagePipelineReport::toJson() const
{
    QJsonArray stages;
    for (const AiWorkPackageStageResult &sr : stageResults) {
        stages.append(sr.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("cancelled"), cancelled},
        {QStringLiteral("error"), error},
        {QStringLiteral("max_concurrency_used"), maxConcurrencyUsed},
        {QStringLiteral("total_executions"), totalExecutions},
        {QStringLiteral("total_retries"), totalRetries},
        {QStringLiteral("coordination_rounds_run"), coordinationRoundsRun},
        {QStringLiteral("total_estimated_tokens"), totalEstimatedTokens},
        {QStringLiteral("open_requests_remaining"), openRequestsRemaining},
        {QStringLiteral("wall_clock_ms"), static_cast<qint64>(wallClockMs)},
        {QStringLiteral("final_ir_sha256"), finalIrSha256},
        {QStringLiteral("stages"), stages}
    };
}

namespace {

bool scopeMatchesTarget(const QString &reqToScope, const QString &pkgScope)
{
    const QString a = reqToScope.trimmed().toLower();
    const QString b = pkgScope.trimmed().toLower();
    if (a.isEmpty() || b.isEmpty()) return false;
    return a == b || a.startsWith(b + QLatin1Char('/')) || b.startsWith(a + QLatin1Char('/'));
}

QList<AiInterfaceRequest> collectOpenRequestsForScope(const AiBuildingIr &ir, const QString &ownerScope)
{
    QList<AiInterfaceRequest> out;
    for (const AiInterfaceRequest &r : ir.interfaceRequests) {
        if (r.status == QLatin1String("open") && scopeMatchesTarget(r.toScope, ownerScope)) {
            out.append(r);
        }
    }
    return out;
}

int countTotalOpenRequests(const AiBuildingIr &ir)
{
    int n = 0;
    for (const AiInterfaceRequest &r : ir.interfaceRequests) {
        if (r.status == QLatin1String("open")) ++n;
    }
    return n;
}

bool computeTopologicalOrder(const QList<AiWorkPackageSpec> &pkgs, QList<int> &orderOut, QString *errOut)
{
    orderOut.clear();
    QHash<QString, int> idxById;
    for (int i = 0; i < pkgs.size(); ++i) {
        idxById.insert(pkgs.at(i).id.trimmed().toLower(), i);
    }
    QList<int> indeg(pkgs.size(), 0);
    QList<QList<int>> adj(pkgs.size());
    for (int i = 0; i < pkgs.size(); ++i) {
        for (const QString &dep : pkgs.at(i).dependsOn) {
            const auto it = idxById.constFind(dep.trimmed().toLower());
            if (it == idxById.constEnd()) {
                if (errOut) {
                    *errOut = QStringLiteral("Work package '%1' depends on unknown package '%2'.")
                                  .arg(pkgs.at(i).id, dep);
                }
                return false;
            }
            adj[it.value()].append(i);
            indeg[i] += 1;
        }
    }
    QList<int> ready;
    for (int i = 0; i < pkgs.size(); ++i) {
        if (indeg[i] == 0) ready.append(i);
    }
    while (!ready.isEmpty()) {
        const int u = ready.takeFirst();
        orderOut.append(u);
        for (int v : adj[u]) {
            indeg[v] -= 1;
            if (indeg[v] == 0) ready.append(v);
        }
    }
    if (orderOut.size() != pkgs.size()) {
        if (errOut) *errOut = QStringLiteral("Work package dependency graph contains a cycle.");
        return false;
    }
    return true;
}

bool savePackageCheckpoint(const QString &storeDir,
                           const AiWorkPackageSpec &pkg,
                           const QString &status,
                           const QString &irSha256,
                           const QString &summary,
                           const QStringList &producedArtifacts,
                           QString *pathOut)
{
    if (storeDir.trimmed().isEmpty()) {
        if (pathOut) pathOut->clear();
        return true;
    }
    AiRunCheckpointStore store(storeDir);
    AiRunCheckpoint ck;
    ck.runId = QStringLiteral("wp_%1").arg(pkg.id);
    ck.sessionId = QStringLiteral("w9_pipeline");
    ck.channel = QStringLiteral("staged_pipeline");
    ck.state = (status == QLatin1String("verified")) ? AiAgentRunState::Completed : AiAgentRunState::Failed;
    ck.decisions = QStringList{
        QStringLiteral("package_id=%1").arg(pkg.id),
        QStringLiteral("owner_scope=%1").arg(pkg.ownerScope),
        QStringLiteral("status=%1").arg(status),
        QStringLiteral("ir_sha256=%1").arg(irSha256)
    };
    ck.producedArtifacts = producedArtifacts;
    ck.finalAnswer = summary;
    ck.savedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
    QString err;
    if (!store.saveCheckpointAtomic(ck, &err)) {
        return false;
    }
    if (pathOut) *pathOut = store.checkpointFilePath(ck.runId);
    return true;
}

AiTwinPatchReport applyStagePatchWithRetry(const QString &twinFilePath,
                                           const QString &ownerScope,
                                           const QString &initialBaseSha,
                                           const QList<AiTwinPatchOp> &ops,
                                           int maxRetries,
                                           int *retriesOut)
{
    if (ops.isEmpty()) {
        AiBuildingIr cur;
        AiTwinPatchReport noop;
        if (AiBuildingIr::loadFromFile(twinFilePath, cur, &noop.error)) {
            noop.ok = true;
            noop.filePath = twinFilePath;
            noop.ownerScope = ownerScope;
            noop.baseIrSha256 = initialBaseSha;
            noop.newIrSha256 = cur.computeModelSha256();
        }
        return noop;
    }
    QString baseSha = initialBaseSha;
    AiTwinPatchReport last;
    for (int attempt = 0; attempt <= maxRetries; ++attempt) {
        AiTwinPatchRequest preq;
        preq.filePath = twinFilePath;
        preq.baseIrSha256 = baseSha;
        preq.ownerScope = ownerScope;
        preq.ops = ops;
        preq.validateAfter = true;
        preq.failOnValidationErrors = true;
        last = AiProjectTwinSync::applyTwinPatch(preq);
        if (last.ok || last.errorCode != QLatin1String("stale_base_ir")) {
            return last;
        }
        if (retriesOut) *retriesOut += 1;
        baseSha = last.currentIrSha256;
    }
    return last;
}

bool updateWorkPackagesOnDisk(const QString &twinFilePath,
                              const QList<AiWorkPackageSpec> &updatedPkgs,
                              QString *errOut)
{
    AiBuildingIr cur;
    if (!AiBuildingIr::loadFromFile(twinFilePath, cur, errOut)) return false;
    cur.workPackages = updatedPkgs;
    return cur.saveToFile(twinFilePath, errOut);
}

} // namespace

QStringList AiSpecialistDelegator::invalidateWorkPackageAndDependents(AiBuildingIr &ir,
                                                                      const QString &packageId)
{
    const QString rootKey = packageId.trimmed().toLower();
    if (rootKey.isEmpty()) return {};

    QHash<QString, int> idxById;
    QHash<QString, QStringList> children;
    for (int i = 0; i < ir.workPackages.size(); ++i) {
        const QString k = ir.workPackages.at(i).id.trimmed().toLower();
        idxById.insert(k, i);
        for (const QString &dep : ir.workPackages.at(i).dependsOn) {
            children[dep.trimmed().toLower()].append(k);
        }
    }
    if (!idxById.contains(rootKey)) return {};

    QSet<QString> visited;
    QStringList queue{rootKey};
    QStringList invalidated;
    while (!queue.isEmpty()) {
        const QString cur = queue.takeFirst();
        if (visited.contains(cur)) continue;
        visited.insert(cur);
        const int idx = idxById.value(cur, -1);
        if (idx >= 0) {
            ir.workPackages[idx].status = QStringLiteral("stale");
            invalidated.append(ir.workPackages[idx].id);
        }
        for (const QString &ch : children.value(cur)) {
            if (!visited.contains(ch)) queue.append(ch);
        }
    }
    return invalidated;
}

AiWorkPackagePipelineReport AiSpecialistDelegator::runWorkPackagePipeline(
    const AiWorkPackagePipelineRequest &request,
    const AiWorkPackagePipelineCallbacks &callbacks)
{
    QElapsedTimer wallTimer;
    wallTimer.start();

    AiWorkPackagePipelineReport report;
    report.maxConcurrencyUsed = std::max(1, request.maxConcurrency);

    if (request.twinFilePath.trimmed().isEmpty() || !request.stageExecutor) {
        report.error = QStringLiteral("runWorkPackagePipeline requires twinFilePath and stageExecutor.");
        report.wallClockMs = wallTimer.elapsed();
        return report;
    }

    AiBuildingIr ir;
    if (!AiBuildingIr::loadFromFile(request.twinFilePath, ir, &report.error)) {
        report.wallClockMs = wallTimer.elapsed();
        return report;
    }
    if (ir.workPackages.isEmpty()) {
        report.ok = true;
        report.finalIrSha256 = ir.computeModelSha256();
        report.openRequestsRemaining = countTotalOpenRequests(ir);
        report.wallClockMs = wallTimer.elapsed();
        return report;
    }

    const AiIrValidationReport initialVal = ir.validate();
    if (!initialVal.ok) {
        report.error = initialVal.errors.isEmpty()
            ? QStringLiteral("Invalid work_packages DAG.")
            : initialVal.errors.first().message;
        report.wallClockMs = wallTimer.elapsed();
        return report;
    }

    QList<int> topoOrder;
    if (!computeTopologicalOrder(ir.workPackages, topoOrder, &report.error)) {
        report.wallClockMs = wallTimer.elapsed();
        return report;
    }

    if (!request.restartFromPackageId.trimmed().isEmpty()) {
        invalidateWorkPackageAndDependents(ir, request.restartFromPackageId);
        if (!ir.saveToFile(request.twinFilePath, &report.error)) {
            report.wallClockMs = wallTimer.elapsed();
            return report;
        }
    }

    QHash<QString, AiWorkPackageStageResult> resultsById;
    for (const AiWorkPackageSpec &wp : ir.workPackages) {
        AiWorkPackageStageResult sr;
        sr.packageId = wp.id;
        sr.ownerScope = wp.ownerScope;
        sr.status = wp.status;
        sr.lastIrSha256 = wp.lastIrSha256;
        sr.openRequestsCount = wp.openRequestsCount;
        resultsById.insert(wp.id, sr);
    }

    const int maxRounds = std::max(1, request.maxCoordinationRounds);
    for (int round = 0; round < maxRounds; ++round) {
        if (request.cancelToken && request.cancelToken->load()) {
            report.cancelled = true;
            break;
        }
        report.coordinationRoundsRun = round + 1;

        if (!AiBuildingIr::loadFromFile(request.twinFilePath, ir, &report.error)) {
            report.wallClockMs = wallTimer.elapsed();
            return report;
        }

        // Run all non-verified packages respecting DAG order and maxConcurrency.
        QSet<QString> doneKeys;
        QHash<QString, int> idxByKey;
        for (int i = 0; i < ir.workPackages.size(); ++i) {
            const QString k = ir.workPackages.at(i).id.trimmed().toLower();
            idxByKey.insert(k, i);
            if (ir.workPackages.at(i).status == QLatin1String("verified")) {
                doneKeys.insert(k);
            }
        }

        bool progress = true;
        while (progress && doneKeys.size() < ir.workPackages.size()) {
            if (request.cancelToken && request.cancelToken->load()) {
                report.cancelled = true;
                break;
            }
            progress = false;

            // Gather ready wave in topological order.
            QList<int> wave;
            QSet<QString> usedScopes;
            for (int idx : topoOrder) {
                const AiWorkPackageSpec &wp = ir.workPackages.at(idx);
                const QString k = wp.id.trimmed().toLower();
                if (doneKeys.contains(k)) continue;
                bool depsOk = true;
                for (const QString &dep : wp.dependsOn) {
                    if (!doneKeys.contains(dep.trimmed().toLower())) {
                        depsOk = false;
                        break;
                    }
                }
                if (!depsOk) continue;

                const QString scopeKey = wp.ownerScope.trimmed().toLower();
                if (wave.isEmpty()) {
                    wave.append(idx);
                    usedScopes.insert(scopeKey);
                } else if (report.maxConcurrencyUsed > 1 &&
                           wave.size() < report.maxConcurrencyUsed &&
                           !usedScopes.contains(scopeKey)) {
                    wave.append(idx);
                    usedScopes.insert(scopeKey);
                }
                if (report.maxConcurrencyUsed <= 1) {
                    break; // strictly sequential: 1 package at a time
                }
            }

            if (wave.isEmpty()) break;

            // Build fresh, clean contexts strictly from on-disk project_twin.json (zero carry-over history).
            AiBuildingIr freshDiskIr;
            if (!AiBuildingIr::loadFromFile(request.twinFilePath, freshDiskIr, &report.error)) {
                report.wallClockMs = wallTimer.elapsed();
                return report;
            }
            const QString freshSha = freshDiskIr.computeModelSha256();
            const AiProjectDigest digest = AiProjectTwinSync::generateProjectDigest(freshDiskIr, nullptr, 1200);

            struct WaveItem {
                int idx = 0;
                AiWorkPackageStageContext ctx;
                AiWorkPackageStageOutcome outcome;
                qint64 durationMs = 0;
            };
            QList<WaveItem> items;
            items.reserve(wave.size());
            for (int idx : wave) {
                WaveItem wi;
                wi.idx = idx;
                wi.ctx.package = freshDiskIr.workPackages.at(idx);
                wi.ctx.twinFilePath = request.twinFilePath;
                wi.ctx.irSha256 = freshSha;
                wi.ctx.twinDigestMarkdown = digest.markdown;
                wi.ctx.openRequestsForScope = collectOpenRequestsForScope(freshDiskIr, wi.ctx.package.ownerScope);
                wi.ctx.coordinationRound = round;
                wi.ctx.freshMessageCount = 0;
                if (callbacks.onStageStatus) {
                    callbacks.onStageStatus(wi.ctx.package, QStringLiteral("running"));
                }
                items.append(std::move(wi));
            }

            if (items.size() == 1 || report.maxConcurrencyUsed <= 1) {
                for (WaveItem &wi : items) {
                    QElapsedTimer st;
                    st.start();
                    wi.outcome = request.stageExecutor(wi.ctx);
                    wi.durationMs = st.elapsed();
                }
            } else {
                std::vector<std::future<std::pair<AiWorkPackageStageOutcome, qint64>>> futs;
                futs.reserve(static_cast<size_t>(items.size()));
                for (const WaveItem &wi : items) {
                    const AiWorkPackageStageContext ctxCopy = wi.ctx;
                    auto execFn = request.stageExecutor;
                    futs.push_back(std::async(std::launch::async, [execFn, ctxCopy]() {
                        QElapsedTimer st;
                        st.start();
                        AiWorkPackageStageOutcome out = execFn(ctxCopy);
                        return std::make_pair(std::move(out), st.elapsed());
                    }));
                }
                for (int i = 0; i < items.size(); ++i) {
                    auto pair = futs[static_cast<size_t>(i)].get();
                    items[i].outcome = std::move(pair.first);
                    items[i].durationMs = pair.second;
                }
            }

            // Apply patches through optimistic-lock applyTwinPatch & persist checkpoints.
            for (const WaveItem &wi : items) {
                AiWorkPackageSpec wp = ir.workPackages[wi.idx];
                AiWorkPackageStageResult &sr = resultsById[wp.id];
                sr.executionCount += 1;
                sr.coordinationRoundsUsed = round + 1;
                sr.estimatedTokens += wi.outcome.estimatedTokens;
                sr.durationMs += wi.durationMs;
                report.totalExecutions += 1;
                report.totalEstimatedTokens += wi.outcome.estimatedTokens;

                if (!wi.outcome.ok) {
                    sr.status = QStringLiteral("failed");
                    sr.error = wi.outcome.error.isEmpty() ? QStringLiteral("Stage execution failed.") : wi.outcome.error;
                    wp.status = QStringLiteral("needs_fix");
                    ir.workPackages[wi.idx] = wp;
                    report.error = sr.error;
                    updateWorkPackagesOnDisk(request.twinFilePath, ir.workPackages, nullptr);
                    savePackageCheckpoint(request.checkpointStoreDir, wp, sr.status, freshSha, sr.error, wi.outcome.producedArtifacts, &sr.checkpointPath);
                    if (callbacks.onStageStatus) callbacks.onStageStatus(wp, wp.status);
                    report.wallClockMs = wallTimer.elapsed();
                    for (const AiWorkPackageSpec &p : ir.workPackages) report.stageResults.append(resultsById.value(p.id));
                    return report;
                }

                int retries = 0;
                const AiTwinPatchReport patchRep = applyStagePatchWithRetry(
                    request.twinFilePath, wp.ownerScope, freshSha, wi.outcome.patchOps, 3, &retries);
                sr.retryCount += retries;
                report.totalRetries += retries;

                if (!patchRep.ok) {
                    sr.status = QStringLiteral("failed");
                    sr.error = patchRep.error;
                    wp.status = QStringLiteral("needs_fix");
                    ir.workPackages[wi.idx] = wp;
                    report.error = patchRep.error;
                    updateWorkPackagesOnDisk(request.twinFilePath, ir.workPackages, nullptr);
                    savePackageCheckpoint(request.checkpointStoreDir, wp, sr.status, freshSha, sr.error, wi.outcome.producedArtifacts, &sr.checkpointPath);
                    if (callbacks.onStageStatus) callbacks.onStageStatus(wp, wp.status);
                    report.wallClockMs = wallTimer.elapsed();
                    for (const AiWorkPackageSpec &p : ir.workPackages) report.stageResults.append(resultsById.value(p.id));
                    return report;
                }

                if (wi.outcome.hasClash) {
                    wp.status = QStringLiteral("clash");
                } else if (wi.outcome.needsFix) {
                    wp.status = QStringLiteral("needs_fix");
                } else {
                    wp.status = QStringLiteral("verified");
                }
                wp.lastIrSha256 = patchRep.newIrSha256;
                sr.status = wp.status;
                sr.lastIrSha256 = wp.lastIrSha256;
                ir.workPackages[wi.idx] = wp;
                doneKeys.insert(wp.id.trimmed().toLower());
                progress = true;

                savePackageCheckpoint(request.checkpointStoreDir, wp, wp.status, wp.lastIrSha256,
                                      wi.outcome.summary, wi.outcome.producedArtifacts, &sr.checkpointPath);
                if (callbacks.onStageStatus) callbacks.onStageStatus(wp, wp.status);
            }

            if (!updateWorkPackagesOnDisk(request.twinFilePath, ir.workPackages, &report.error)) {
                report.wallClockMs = wallTimer.elapsed();
                return report;
            }
        }

        if (report.cancelled) break;

        // Reload fresh model and evaluate coordination check across open interface_requests[].
        AiBuildingIr postRoundIr;
        if (!AiBuildingIr::loadFromFile(request.twinFilePath, postRoundIr, &report.error)) {
            report.wallClockMs = wallTimer.elapsed();
            return report;
        }
        report.finalIrSha256 = postRoundIr.computeModelSha256();
        report.openRequestsRemaining = countTotalOpenRequests(postRoundIr);

        for (AiWorkPackageSpec &wp : postRoundIr.workPackages) {
            const int openCnt = collectOpenRequestsForScope(postRoundIr, wp.ownerScope).size();
            wp.openRequestsCount = openCnt;
            resultsById[wp.id].openRequestsCount = openCnt;
        }

        QStringList coordIssues;
        const bool coordOk = request.coordinationCheck
            ? request.coordinationCheck(postRoundIr, round, coordIssues)
            : (report.openRequestsRemaining == 0);

        if (coordOk) {
            postRoundIr.saveToFile(request.twinFilePath, nullptr);
            ir = postRoundIr;
            break;
        }

        if (round + 1 < maxRounds) {
            bool anyRequeued = false;
            for (const AiWorkPackageSpec &wp : postRoundIr.workPackages) {
                if (wp.openRequestsCount > 0) {
                    invalidateWorkPackageAndDependents(postRoundIr, wp.id);
                    for (AiWorkPackageSpec &w2 : postRoundIr.workPackages) {
                        if (w2.id == wp.id) w2.status = QStringLiteral("needs_fix");
                    }
                    anyRequeued = true;
                }
            }
            if (!anyRequeued) {
                ir = postRoundIr;
                postRoundIr.saveToFile(request.twinFilePath, nullptr);
                break;
            }
            postRoundIr.saveToFile(request.twinFilePath, &report.error);
            ir = postRoundIr;
        } else {
            ir = postRoundIr;
            postRoundIr.saveToFile(request.twinFilePath, nullptr);
        }
    }

    for (const AiWorkPackageSpec &wp : ir.workPackages) {
        report.stageResults.append(resultsById.value(wp.id));
    }
    report.wallClockMs = wallTimer.elapsed();
    report.ok = !report.cancelled && report.error.isEmpty() && (report.openRequestsRemaining == 0);
    if (!report.ok && report.error.isEmpty() && report.openRequestsRemaining > 0) {
        report.error = QStringLiteral("Unresolved open interface_requests remaining: %1").arg(report.openRequestsRemaining);
    }
    return report;
}
