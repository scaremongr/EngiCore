#include "AiRunCheckpointStore.h"
#include "../AiFileBoundaryPolicy.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>

namespace {

bool isSensitiveKey(const QString &keyLower)
{
    return keyLower == QLatin1String("reasoning") ||
           keyLower == QLatin1String("reasoning_content") ||
           keyLower == QLatin1String("thinking") ||
           keyLower == QLatin1String("api_key") ||
           keyLower == QLatin1String("apikey") ||
           keyLower == QLatin1String("secret") ||
           keyLower == QLatin1String("password") ||
           keyLower == QLatin1String("access_token") ||
           keyLower == QLatin1String("refresh_token") ||
           keyLower == QLatin1String("authorization") ||
           keyLower == QLatin1String("dlp_map") ||
           keyLower == QLatin1String("dlp_mapping") ||
           keyLower == QLatin1String("substitution_map") ||
           keyLower == QLatin1String("raw_http") ||
           keyLower == QLatin1String("raw_http_response") ||
           keyLower == QLatin1String("raw_network_payload") ||
           keyLower == QLatin1String("http_headers");
}

AiAgentRunState runStateFromString(const QString &s)
{
    if (s == QLatin1String("planning")) return AiAgentRunState::Planning;
    if (s == QLatin1String("requesting_model")) return AiAgentRunState::RequestingModel;
    if (s == QLatin1String("validating_calls")) return AiAgentRunState::ValidatingCalls;
    if (s == QLatin1String("executing")) return AiAgentRunState::Executing;
    if (s == QLatin1String("checking")) return AiAgentRunState::Checking;
    if (s == QLatin1String("waiting_input")) return AiAgentRunState::WaitingInput;
    if (s == QLatin1String("waiting_approval")) return AiAgentRunState::WaitingApproval;
    if (s == QLatin1String("publishing")) return AiAgentRunState::Publishing;
    if (s == QLatin1String("completed")) return AiAgentRunState::Completed;
    if (s == QLatin1String("rejected")) return AiAgentRunState::Rejected;
    if (s == QLatin1String("stale")) return AiAgentRunState::Stale;
    if (s == QLatin1String("cancelling")) return AiAgentRunState::Cancelling;
    if (s == QLatin1String("cancelled")) return AiAgentRunState::Cancelled;
    if (s == QLatin1String("reconciliation_required")) return AiAgentRunState::ReconciliationRequired;
    if (s == QLatin1String("failed")) return AiAgentRunState::Failed;
    return AiAgentRunState::Created;
}

} // namespace

QJsonValue AiRunCheckpoint::stripSensitiveFields(const QJsonValue &val)
{
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        QJsonObject clean;
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (isSensitiveKey(it.key().toLower())) {
                continue;
            }
            clean.insert(it.key(), stripSensitiveFields(it.value()));
        }
        return clean;
    }
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        QJsonArray clean;
        for (const QJsonValue &item : arr) {
            clean.append(stripSensitiveFields(item));
        }
        return clean;
    }
    return val;
}

QJsonObject AiRunCheckpoint::toJson() const
{
    if (readOnlyUnknownVersion && !rawUnknownJson.isEmpty()) {
        return rawUnknownJson;
    }
    QJsonObject rcptObj;
    for (auto it = receiptsByActionId.constBegin(); it != receiptsByActionId.constEnd(); ++it) {
        rcptObj.insert(it.key(), it.value());
    }
    QStringList groupList(activeGroups.cbegin(), activeGroups.cend());
    groupList.sort();

    return QJsonObject{
        {QStringLiteral("checkpoint_version"), checkpointVersion},
        {QStringLiteral("run_id"), runId},
        {QStringLiteral("session_id"), sessionId},
        {QStringLiteral("channel"), channel},
        {QStringLiteral("scheduled_task_id"), scheduledTaskId},
        {QStringLiteral("trigger_key"), triggerKey},
        {QStringLiteral("state"), AiAgentRunner::stateToString(state)},
        {QStringLiteral("state_version"), static_cast<qint64>(stateVersion)},
        {QStringLiteral("step_count"), stepCount},
        {QStringLiteral("plan"), planSnapshot.toJson()},
        {QStringLiteral("results"), stripSensitiveFields(completedToolTrace).toArray()},
        {QStringLiteral("pending"), QJsonObject{
            {QStringLiteral("choice_call_id"), pendingChoiceCallId},
            {QStringLiteral("question"), pendingQuestion},
            {QStringLiteral("options"), QJsonArray::fromStringList(pendingOptions)}
        }},
        {QStringLiteral("receipts"), rcptObj},
        {QStringLiteral("sanitized_messages"), stripSensitiveFields(sanitizedMessages).toArray()},
        {QStringLiteral("working_digest"), stripSensitiveFields(workingDigest.toJson()).toObject()},
        {QStringLiteral("decisions"), QJsonArray::fromStringList(decisions)},
        {QStringLiteral("artifacts"), QJsonArray::fromStringList(producedArtifacts)},
        {QStringLiteral("final_answer"), finalAnswer},
        {QStringLiteral("error"), lastError},
        {QStringLiteral("active_groups"), QJsonArray::fromStringList(groupList)},
        {QStringLiteral("saved_at_utc_ms"), savedAtUtcMs}
    };
}

bool AiRunCheckpoint::fromJson(const QJsonObject &obj,
                               AiRunCheckpoint &out,
                               bool *readOnlyUnknownVersionOut,
                               QString *errOut)
{
    out = AiRunCheckpoint{};
    if (readOnlyUnknownVersionOut) *readOnlyUnknownVersionOut = false;

    const int ver = obj.value(QStringLiteral("checkpoint_version")).toInt(
        obj.contains(QStringLiteral("messages")) ? 1 : 0);

    if (ver > kCurrentCheckpointVersion) {
        out.checkpointVersion = ver;
        out.runId = obj.value(QStringLiteral("run_id")).toString();
        out.sessionId = obj.value(QStringLiteral("session_id")).toString();
        out.state = runStateFromString(obj.value(QStringLiteral("state")).toString());
        out.stateVersion = static_cast<quint64>(obj.value(QStringLiteral("state_version")).toInteger(0));
        out.readOnlyUnknownVersion = true;
        out.rawUnknownJson = stripSensitiveFields(obj).toObject();
        if (readOnlyUnknownVersionOut) *readOnlyUnknownVersionOut = true;
        return true;
    }

    if (ver == 1 || (!obj.contains(QStringLiteral("checkpoint_version")) && obj.contains(QStringLiteral("messages")))) {
        out = migrateLegacySessionV1ToV2(obj);
        return true;
    }

    if (ver <= 0) {
        if (errOut) *errOut = QStringLiteral("Некорректная версия контрольной точки (%1).").arg(ver);
        return false;
    }

    out.checkpointVersion = ver;
    out.runId = obj.value(QStringLiteral("run_id")).toString();
    out.sessionId = obj.value(QStringLiteral("session_id")).toString();
    out.channel = obj.value(QStringLiteral("channel")).toString(QStringLiteral("interactive_chat"));
    out.scheduledTaskId = obj.value(QStringLiteral("scheduled_task_id")).toString();
    out.triggerKey = obj.value(QStringLiteral("trigger_key")).toString();
    out.state = runStateFromString(obj.value(QStringLiteral("state")).toString());
    out.stateVersion = static_cast<quint64>(obj.value(QStringLiteral("state_version")).toInteger(0));
    out.stepCount = obj.value(QStringLiteral("step_count")).toInt(0);

    out.completedToolTrace = stripSensitiveFields(obj.value(QStringLiteral("results")).toArray()).toArray();
    const QJsonObject pendingObj = obj.value(QStringLiteral("pending")).toObject();
    out.pendingChoiceCallId = pendingObj.value(QStringLiteral("choice_call_id")).toString();
    out.pendingQuestion = pendingObj.value(QStringLiteral("question")).toString();
    for (const QJsonValue &ov : pendingObj.value(QStringLiteral("options")).toArray()) {
        out.pendingOptions << ov.toString();
    }

    const QJsonObject rcptObj = obj.value(QStringLiteral("receipts")).toObject();
    for (auto it = rcptObj.constBegin(); it != rcptObj.constEnd(); ++it) {
        out.receiptsByActionId.insert(it.key(), it.value().toString());
    }

    const QJsonObject planObj = obj.value(QStringLiteral("plan")).toObject();
    out.planSnapshot.planId = planObj.value(QStringLiteral("plan_id")).toString();
    out.planSnapshot.runId = planObj.value(QStringLiteral("run_id")).toString();
    out.planSnapshot.approvalVersion = static_cast<quint64>(planObj.value(QStringLiteral("approval_version")).toInteger(1));
    out.planSnapshot.requiresReapproval = planObj.value(QStringLiteral("requires_reapproval")).toBool(false);

    out.sanitizedMessages = stripSensitiveFields(obj.value(QStringLiteral("sanitized_messages")).toArray()).toArray();
    AiWorkingContextDigest::fromJson(obj.value(QStringLiteral("working_digest")).toObject(), out.workingDigest);
    for (const QJsonValue &dv : obj.value(QStringLiteral("decisions")).toArray()) out.decisions << dv.toString();
    for (const QJsonValue &av : obj.value(QStringLiteral("artifacts")).toArray()) out.producedArtifacts << av.toString();
    out.finalAnswer = obj.value(QStringLiteral("final_answer")).toString();
    out.lastError = obj.value(QStringLiteral("error")).toString();
    for (const QJsonValue &gv : obj.value(QStringLiteral("active_groups")).toArray()) out.activeGroups.insert(gv.toString());
    out.savedAtUtcMs = obj.value(QStringLiteral("saved_at_utc_ms")).toInteger(0);
    return true;
}

AiRunCheckpoint AiRunCheckpoint::migrateLegacySessionV1ToV2(const QJsonObject &v1Json)
{
    AiRunCheckpoint cp;
    cp.checkpointVersion = kCurrentCheckpointVersion;
    cp.sessionId = v1Json.value(QStringLiteral("id")).toString();
    if (cp.sessionId.isEmpty()) {
        cp.sessionId = v1Json.value(QStringLiteral("session_id")).toString();
    }
    cp.runId = v1Json.value(QStringLiteral("run_id")).toString();
    if (cp.runId.isEmpty()) {
        cp.runId = cp.sessionId.isEmpty() ? QStringLiteral("migrated_v1") : QStringLiteral("run_%1").arg(cp.sessionId);
    }
    cp.channel = v1Json.value(QStringLiteral("channel")).toString(QStringLiteral("interactive_chat"));
    cp.state = v1Json.contains(QStringLiteral("pending_question")) &&
                       !v1Json.value(QStringLiteral("pending_question")).toString().isEmpty()
                   ? AiAgentRunState::WaitingInput
                   : runStateFromString(v1Json.value(QStringLiteral("state")).toString(QStringLiteral("completed")));
    cp.stateVersion = static_cast<quint64>(v1Json.value(QStringLiteral("state_version")).toInteger(1));
    cp.pendingQuestion = v1Json.value(QStringLiteral("pending_question")).toString();
    cp.finalAnswer = v1Json.value(QStringLiteral("final_answer")).toString();
    cp.sanitizedMessages = stripSensitiveFields(v1Json.value(QStringLiteral("messages")).toArray()).toArray();
    cp.completedToolTrace = stripSensitiveFields(v1Json.value(QStringLiteral("tool_trace")).toArray()).toArray();
    AiContextBudgetManager::updateDigestFromMessages(cp.sanitizedMessages, cp.workingDigest);
    cp.decisions << QStringLiteral("migrated_from_session_v1");
    cp.savedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
    return cp;
}

AiRunCheckpointStore::AiRunCheckpointStore(const QString &storageDir)
    : mStorageDir(storageDir)
{
}

QString AiRunCheckpointStore::checkpointFilePath(const QString &runId) const
{
    QString safeId = runId.trimmed();
    safeId.replace(QLatin1Char('/'), QLatin1Char('_'));
    safeId.replace(QLatin1Char('\\'), QLatin1Char('_'));
    safeId.replace(QLatin1String(".."), QStringLiteral("_"));
    return QDir(mStorageDir).filePath(QStringLiteral("%1.checkpoint.json").arg(safeId));
}

bool AiRunCheckpointStore::saveCheckpointAtomic(const AiRunCheckpoint &checkpoint, QString *errOut) const
{
    if (checkpoint.readOnlyUnknownVersion) {
        if (errOut) {
            *errOut = QStringLiteral("Нельзя перезаписывать контрольную точку неизвестной будущей версии v%1.")
                          .arg(checkpoint.checkpointVersion);
        }
        return false;
    }
    QDir dir(mStorageDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог контрольных точек: %1").arg(mStorageDir);
        return false;
    }
    const QString path = checkpointFilePath(checkpoint.runId);
    if (QFile::exists(path)) {
        AiRunCheckpoint existing;
        bool unknown = false;
        if (!loadCheckpoint(checkpoint.runId, existing, &unknown)) {
            AiFileBoundaryPolicy::keepDamagedCopy(path);
        } else if (unknown) {
            if (errOut) {
                *errOut = QStringLiteral("Файл на диске имеет более новую версию v%1 (только чтение).")
                              .arg(existing.checkpointVersion);
            }
            return false;
        }
    }

    AiRunCheckpoint toWrite = checkpoint;
    if (toWrite.savedAtUtcMs <= 0) {
        toWrite.savedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = file.errorString();
        return false;
    }
    const QByteArray bytes = QJsonDocument(toWrite.toJson()).toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !AiFileBoundaryPolicy::commitChecked(file)) {
        if (errOut) *errOut = file.errorString();
        return false;
    }
    return true;
}

bool AiRunCheckpointStore::loadCheckpoint(const QString &runId,
                                          AiRunCheckpoint &out,
                                          bool *readOnlyUnknownVersionOut,
                                          QString *errOut) const
{
    const QString path = checkpointFilePath(runId);
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Контрольная точка не найдена: %1").arg(path);
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) *errOut = QStringLiteral("Контрольная точка «%1» повреждена и не прочитана (JSON, позиция %2).").arg(path).arg(pe.offset);
        return false;
    }
    return AiRunCheckpoint::fromJson(doc.object(), out, readOnlyUnknownVersionOut, errOut);
}

QList<AiRunCheckpoint> AiRunCheckpointStore::listAllCheckpoints() const
{
    QList<AiRunCheckpoint> res;
    QDir dir(mStorageDir);
    const QStringList files = dir.entryList(QStringList{QStringLiteral("*.checkpoint.json")}, QDir::Files, QDir::Name);
    for (const QString &fn : files) {
        const QString runId = fn.left(fn.size() - QStringLiteral(".checkpoint.json").size());
        AiRunCheckpoint cp;
        bool unknown = false;
        if (loadCheckpoint(runId, cp, &unknown)) {
            res.append(cp);
        }
    }
    return res;
}

QList<AiRunCheckpoint> AiRunCheckpointStore::listWaitingCheckpoints() const
{
    QList<AiRunCheckpoint> waiting;
    for (const AiRunCheckpoint &cp : listAllCheckpoints()) {
        if (cp.state == AiAgentRunState::WaitingInput ||
            cp.state == AiAgentRunState::WaitingApproval ||
            cp.state == AiAgentRunState::ReconciliationRequired) {
            waiting.append(cp);
        }
    }
    return waiting;
}

AiScheduledRunCoordinator::AiScheduledRunCoordinator(AiSchedulerManager *scheduler,
                                                     AiRunCheckpointStore *checkpointStore,
                                                     QObject *parent)
    : QObject(parent)
    , mScheduler(scheduler)
    , mCheckpointStore(checkpointStore)
{
    if (mScheduler) {
        connect(mScheduler, &AiSchedulerManager::taskTriggered,
                this, [this](const AiScheduledTask &task) {
                    handleTaskTriggered(task);
                });
    }
}

std::shared_ptr<AiAgentRunner> AiScheduledRunCoordinator::handleTaskTriggered(const AiScheduledTask &task,
                                                                              const QString &explicitTriggerKey)
{
    const QString tKey = !explicitTriggerKey.trimmed().isEmpty()
        ? explicitTriggerKey.trimmed()
        : QStringLiteral("%1@%2")
              .arg(task.id,
                   task.lastRunAt.isValid()
                       ? task.lastRunAt.toUTC().toString(Qt::ISODateWithMs)
                       : QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));

    if (mSeenTriggerKeys.contains(tKey)) {
        return nullptr; // Deduplicated: one trigger creates exactly one run
    }
    mSeenTriggerKeys.insert(tKey);

    AiRunContext runCtx = AiRunContext::create(
        QStringLiteral("scheduler"),
        AiToolExecutionContext::makeTrustedProgrammatic(QStringLiteral("scheduler")));
    runCtx.runId = QStringLiteral("sched_%1_%2")
                       .arg(task.id.isEmpty() ? QStringLiteral("task") : task.id)
                       .arg(mCreatedRunCount + 1);

    std::shared_ptr<AiAgentRunner> runner;
    if (mRunnerFactory) {
        runner = mRunnerFactory(task, tKey, runCtx);
    } else {
        AiAgentRunnerConfig cfg;
        AiAgentRunnerDeps deps;
        deps.toolService = mToolService;
        deps.transport = mTransport;
        runner = std::make_shared<AiAgentRunner>(runCtx, cfg, deps);
    }
    if (!runner) {
        return nullptr;
    }

    ++mCreatedRunCount;
    mRunsById.insert(runner->runId(), runner);
    if (mScheduler && !task.id.isEmpty()) {
        mScheduler->markTaskRunBoundSession(task.id, runner->runId());
    }

    const QString taskId = task.id;
    std::weak_ptr<AiAgentRunner> weakRunner = runner;
    runner->addObserver(std::weak_ptr<void>(runner), [this, weakRunner, taskId, tKey](const AiAgentEvent &ev) {
        const std::shared_ptr<AiAgentRunner> lockedRunner = weakRunner.lock();
        if (!lockedRunner) {
            return;
        }
        const AiAgentRunState st = ev.state;
        const bool shouldPersist =
            st == AiAgentRunState::WaitingInput ||
            st == AiAgentRunState::WaitingApproval ||
            st == AiAgentRunState::ReconciliationRequired ||
            AiAgentRunner::isTerminalState(st);
        if (shouldPersist && mCheckpointStore) {
            AiRunCheckpoint cp = lockedRunner->exportCheckpoint(lockedRunner->runId());
            cp.scheduledTaskId = taskId;
            cp.triggerKey = tKey;
            mCheckpointStore->saveCheckpointAtomic(cp);
        }
        // Only mark finished when genuinely terminal (Completed/Rejected/Cancelled/Failed/Stale),
        // NEVER while WaitingInput / WaitingApproval!
        if (mScheduler && !taskId.isEmpty() && AiAgentRunner::isTerminalState(st)) {
            mScheduler->markTaskRunFinished(
                taskId,
                lockedRunner->runId(),
                st == AiAgentRunState::Completed,
                st == AiAgentRunState::Completed ? lockedRunner->finalAnswer() : lockedRunner->lastError());
        }
    });

    runner->start(runner->stateVersion(), task.prompt);
    return runner;
}

QList<AiRunCheckpoint> AiScheduledRunCoordinator::reloadWaitingRunsAfterRestart() const
{
    return mCheckpointStore ? mCheckpointStore->listWaitingCheckpoints() : QList<AiRunCheckpoint>{};
}
