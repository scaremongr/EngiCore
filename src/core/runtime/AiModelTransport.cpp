#include "AiModelTransport.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>

// ============================================================================
// AiModelRequest
// ============================================================================

QJsonObject AiModelRequest::toJson() const
{
    return QJsonObject{
        {QStringLiteral("request_id"), requestId},
        {QStringLiteral("provider_id"), profile.id},
        {QStringLiteral("model"), profile.model},
        {QStringLiteral("turn_index"), turnIndex},
        {QStringLiteral("messages"), messages},
        {QStringLiteral("tools_count"), tools.size()}
    };
}

// ============================================================================
// AiLiveLlmTransport
// ============================================================================

AiLiveLlmTransport::AiLiveLlmTransport(AiLlmClient *client)
    : mClient(client)
{
}

void AiLiveLlmTransport::sendRequest(const AiModelRequest &req,
                                     StreamTextFn onStreamDelta,
                                     FinishedFn onFinished)
{
    if (!mClient) {
        AiLlmResponse errResp;
        errResp.ok = false;
        errResp.error = QStringLiteral("AiLlmClient не подключён к AiLiveLlmTransport.");
        if (onFinished) onFinished(QString(), errResp);
        return;
    }

    QObject *ctx = mClient;
    QMetaObject::Connection deltaConn;
    if (onStreamDelta) {
        deltaConn = QObject::connect(mClient, &AiLlmClient::streamDelta, ctx,
                                     [onStreamDelta](const QString &chunk) {
                                         onStreamDelta(chunk);
                                     });
    }
    QMetaObject::Connection reasonConn;
    if (req.onReasoningDelta) {
        reasonConn = QObject::connect(mClient, &AiLlmClient::streamReasoningDelta, ctx,
                                      [cb = req.onReasoningDelta](const QString &chunk) {
                                          cb(chunk);
                                      });
    }
    QMetaObject::Connection toolStartConn;
    if (req.onToolCallStarted) {
        toolStartConn = QObject::connect(mClient, &AiLlmClient::streamToolCallStarted, ctx,
                                         [cb = req.onToolCallStarted](const QString &toolName) {
                                             cb(toolName);
                                         });
    }

    auto finishConn = std::make_shared<QMetaObject::Connection>();
    *finishConn = QObject::connect(
        mClient, &AiLlmClient::chatFinished, ctx,
        [finishConn, deltaConn, reasonConn, toolStartConn, onFinished, reqId = req.requestId](const AiLlmResponse &resp) {
            QObject::disconnect(deltaConn);
            QObject::disconnect(reasonConn);
            QObject::disconnect(toolStartConn);
            QObject::disconnect(*finishConn);
            const QString rid = QStringLiteral("live_") + (reqId.isEmpty()
                ? QUuid::createUuid().toString(QUuid::Id128).left(12)
                : reqId);
            if (onFinished) onFinished(rid, resp);
        });

    mClient->sendChat(req.profile, req.messages, req.tools, req.options);
}

void AiLiveLlmTransport::cancel()
{
    if (mClient) {
        mClient->abort();
    }
}

// ============================================================================
// AiRecordedTurn
// ============================================================================

QJsonObject AiRecordedTurn::toJson() const
{
    QJsonArray tcArr;
    for (const AiToolCall &tc : response.toolCalls) {
        tcArr.append(QJsonObject{
            {QStringLiteral("id"), tc.id},
            {QStringLiteral("name"), tc.name},
            {QStringLiteral("arguments"), tc.arguments},
            {QStringLiteral("arguments_parse_failed"), tc.argumentsParseFailed},
            {QStringLiteral("raw_arguments_snippet"), tc.rawArgumentsSnippet}
        });
    }
    QJsonObject o{
        {QStringLiteral("response_id"), responseId},
        {QStringLiteral("ok"), response.ok},
        {QStringLiteral("error"), response.error},
        {QStringLiteral("content"), response.content},
        {QStringLiteral("tool_calls"), tcArr},
        {QStringLiteral("stream_chunks"), QJsonArray::fromStringList(streamChunks)},
        {QStringLiteral("interrupted_mid_argument"), interruptedMidArgument},
        {QStringLiteral("duplicate_response_id"), duplicateResponseId},
        {QStringLiteral("prompt_tokens"), response.usage.promptTokens},
        {QStringLiteral("completion_tokens"), response.usage.completionTokens},
        {QStringLiteral("cost_usd"), response.usage.costUsd}
    };
    if (!reasoningChunks.isEmpty()) {
        o.insert(QStringLiteral("reasoning_chunks"), QJsonArray::fromStringList(reasoningChunks));
    }
    if (!response.reasoning.isEmpty()) {
        o.insert(QStringLiteral("reasoning"), response.reasoning);
    }
    return o;
}

bool AiRecordedTurn::fromJson(const QJsonObject &obj, AiRecordedTurn &out, QString *errOut)
{
    AiRecordedTurn t;
    t.responseId = obj.value(QStringLiteral("response_id")).toString();
    t.interruptedMidArgument = obj.value(QStringLiteral("interrupted_mid_argument")).toBool(false);
    t.duplicateResponseId = obj.value(QStringLiteral("duplicate_response_id")).toBool(false);

    t.response.ok = obj.value(QStringLiteral("ok")).toBool(true);
    t.response.error = obj.value(QStringLiteral("error")).toString();
    t.response.content = obj.value(QStringLiteral("content")).toString();
    t.response.reasoning = obj.value(QStringLiteral("reasoning")).toString();
    t.response.usage.promptTokens = obj.value(QStringLiteral("prompt_tokens")).toInt(0);
    t.response.usage.completionTokens = obj.value(QStringLiteral("completion_tokens")).toInt(0);
    t.response.usage.totalTokens = t.response.usage.promptTokens + t.response.usage.completionTokens;
    t.response.usage.costUsd = obj.value(QStringLiteral("cost_usd")).toDouble(-1.0);

    for (const QJsonValue &sv : obj.value(QStringLiteral("stream_chunks")).toArray()) {
        t.streamChunks << sv.toString();
    }
    for (const QJsonValue &rv : obj.value(QStringLiteral("reasoning_chunks")).toArray()) {
        t.reasoningChunks << rv.toString();
    }

    QJsonArray msgToolCalls;
    for (const QJsonValue &tv : obj.value(QStringLiteral("tool_calls")).toArray()) {
        if (!tv.isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент tool_calls в AiRecordedTurn должен быть объектом.");
            return false;
        }
        const QJsonObject to = tv.toObject();
        AiToolCall tc;
        tc.id = to.value(QStringLiteral("id")).toString();
        tc.name = to.value(QStringLiteral("name")).toString();
        tc.arguments = to.value(QStringLiteral("arguments")).toObject();
        tc.argumentsParseFailed = to.value(QStringLiteral("arguments_parse_failed")).toBool(false);
        tc.rawArgumentsSnippet = to.value(QStringLiteral("raw_arguments_snippet")).toString();
        t.response.toolCalls.append(tc);

        msgToolCalls.append(QJsonObject{
            {QStringLiteral("id"), tc.id},
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"), QJsonObject{
                {QStringLiteral("name"), tc.name},
                {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(tc.arguments).toJson(QJsonDocument::Compact))}
            }}
        });
    }

    t.response.rawAssistantMessage = QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), t.response.content}
    };
    if (!msgToolCalls.isEmpty()) {
        t.response.rawAssistantMessage.insert(QStringLiteral("tool_calls"), msgToolCalls);
    }

    out = t;
    return true;
}

// ============================================================================
// AiReplayScenario
// ============================================================================

QJsonObject AiReplayScenario::toJson() const
{
    QJsonArray tArr;
    for (const AiRecordedTurn &t : turns) {
        tArr.append(t.toJson());
    }
    return QJsonObject{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("scenario_id"), scenarioId},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("user_prompt"), userPrompt},
        {QStringLiteral("expected_tool_sequence"), QJsonArray::fromStringList(expectedToolSequence)},
        {QStringLiteral("expected_final_state"), expectedFinalState},
        {QStringLiteral("expected_artifacts"), QJsonArray::fromStringList(expectedArtifacts)},
        {QStringLiteral("turns"), tArr}
    };
}

bool AiReplayScenario::fromJson(const QJsonObject &obj, AiReplayScenario &out, QString *errOut)
{
    if (obj.value(QStringLiteral("scenario_id")).toString().trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В AiReplayScenario отсутствует обязательное поле scenario_id.");
        return false;
    }
    AiReplayScenario sc;
    sc.scenarioId = obj.value(QStringLiteral("scenario_id")).toString();
    sc.kind = obj.value(QStringLiteral("kind")).toString();
    sc.userPrompt = obj.value(QStringLiteral("user_prompt")).toString();
    sc.expectedFinalState = obj.value(QStringLiteral("expected_final_state")).toString(QStringLiteral("completed"));
    for (const QJsonValue &v : obj.value(QStringLiteral("expected_tool_sequence")).toArray()) {
        sc.expectedToolSequence << v.toString();
    }
    for (const QJsonValue &v : obj.value(QStringLiteral("expected_artifacts")).toArray()) {
        sc.expectedArtifacts << v.toString();
    }
    for (const QJsonValue &tv : obj.value(QStringLiteral("turns")).toArray()) {
        AiRecordedTurn turn;
        if (!AiRecordedTurn::fromJson(tv.toObject(), turn, errOut)) {
            return false;
        }
        sc.turns.append(turn);
    }
    out = sc;
    return true;
}

bool AiReplayScenario::loadFromFile(const QString &path, AiReplayScenario &out, QString *errOut)
{
    QFile f(path);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть сценарий воспроизведения %1: %2").arg(path, f.errorString());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) *errOut = QStringLiteral("Ошибка JSON сценария %1: %2").arg(path, pe.errorString());
        return false;
    }
    return fromJson(doc.object(), out, errOut);
}

bool AiReplayScenario::saveToFile(const QString &path, QString *errOut) const
{
    const QFileInfo fi(path);
    if (!fi.dir().exists() && !QDir().mkpath(fi.dir().absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог сценария %1.").arg(fi.dir().absolutePath());
        return false;
    }
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = sf.errorString();
        return false;
    }
    const QByteArray bytes = QJsonDocument(toJson()).toJson(QJsonDocument::Indented);
    if (sf.write(bytes) != bytes.size() || !sf.commit()) {
        if (errOut) *errOut = sf.errorString();
        sf.cancelWriting();
        return false;
    }
    return true;
}

// ============================================================================
// AiRecordedLlmTransport
// ============================================================================

AiRecordedLlmTransport::AiRecordedLlmTransport(const QList<AiRecordedTurn> &turns)
    : mTurns(turns)
{
}

AiRecordedLlmTransport::AiRecordedLlmTransport(const AiReplayScenario &scenario)
    : mTurns(scenario.turns)
{
}

void AiRecordedLlmTransport::setTurns(const QList<AiRecordedTurn> &turns)
{
    mTurns = turns;
    reset();
}

void AiRecordedLlmTransport::replaceTurn(int index, const AiRecordedTurn &turn)
{
    if (index >= 0 && index < mTurns.size()) {
        mTurns[index] = turn;
    }
}

void AiRecordedLlmTransport::reset()
{
    mCursor = 0;
    mCancelled = false;
    mRecordedRequests.clear();
    mEmittedStreamChunks.clear();
}

void AiRecordedLlmTransport::sendRequest(const AiModelRequest &req,
                                         StreamTextFn onStreamDelta,
                                         FinishedFn onFinished)
{
    mRecordedRequests.append(req);

    if (mCancelled) {
        AiLlmResponse cancelResp;
        cancelResp.ok = false;
        cancelResp.error = QStringLiteral("Запрос к записанному транспорту отменён.");
        if (onFinished) onFinished(QStringLiteral("cancelled_turn"), cancelResp);
        return;
    }

    if (mCursor >= mTurns.size()) {
        AiLlmResponse endResp;
        endResp.ok = false;
        endResp.error = QStringLiteral("Записанный сценарий исчерпан (запрос %1 >= %2).").arg(mCursor).arg(mTurns.size());
        if (onFinished) onFinished(QString(), endResp);
        return;
    }

    const AiRecordedTurn turn = mTurns.at(mCursor++);
    for (const QString &rChunk : turn.reasoningChunks) {
        if (mCancelled) break;
        if (req.onReasoningDelta) {
            req.onReasoningDelta(rChunk);
        }
    }
    if (mCancelled) {
        // Reset cancellation raised inside reasoningChunks (CoT loop abort) so the runner's
        // recovery turn can consume the next recorded turn; external pre-call cancel() already returned above.
        mCancelled = false;
        AiLlmResponse cancelResp;
        cancelResp.ok = false;
        cancelResp.error = QStringLiteral("Запрос к записанному транспорту отменён (reasoning loop).");
        if (onFinished) onFinished(QStringLiteral("cancelled_reasoning_turn"), cancelResp);
        return;
    }
    for (const QString &chunk : turn.streamChunks) {
        mEmittedStreamChunks.append(chunk);
        if (onStreamDelta) {
            onStreamDelta(chunk);
        }
    }

    AiLlmResponse outResp = turn.response;
    if (turn.interruptedMidArgument) {
        // Streaming fragments are display-only; interrupted mid-argument MUST never execute any tool call
        outResp.ok = false;
        if (outResp.error.isEmpty()) {
            outResp.error = QStringLiteral("Поток ответа модели оборвался внутри аргументов вызова инструмента.");
        }
        for (AiToolCall &tc : outResp.toolCalls) {
            tc.argumentsParseFailed = true;
        }
        outResp.toolCalls.clear();
    }

    const QString respId = turn.responseId.trimmed().isEmpty()
        ? QStringLiteral("rec_turn_%1").arg(mCursor)
        : turn.responseId.trimmed();
    if (onFinished) {
        onFinished(respId, outResp);
    }
}

void AiRecordedLlmTransport::cancel()
{
    mCancelled = true;
}

// ============================================================================
// AiReplayComparator
// ============================================================================

bool AiReplayComparator::compareRuns(const AiReplayRunRecord &expected,
                                     const AiReplayRunRecord &actual,
                                     QString *diffOut)
{
    QStringList diffs;
    // Intentionally ignore differing runId, step IDs, and timestamps
    if (expected.finalState != actual.finalState) {
        diffs << QStringLiteral("finalState: '%1' != '%2'").arg(expected.finalState, actual.finalState);
    }
    if (expected.executedTools != actual.executedTools) {
        diffs << QStringLiteral("executedTools: [%1] != [%2]")
                     .arg(expected.executedTools.join(QStringLiteral(", ")),
                          actual.executedTools.join(QStringLiteral(", ")));
    }
    if (expected.normalizedToolArgs.size() != actual.normalizedToolArgs.size()) {
        diffs << QStringLiteral("normalizedToolArgs count: %1 != %2")
                     .arg(expected.normalizedToolArgs.size())
                     .arg(actual.normalizedToolArgs.size());
    } else {
        for (int i = 0; i < expected.normalizedToolArgs.size(); ++i) {
            if (expected.normalizedToolArgs.at(i) != actual.normalizedToolArgs.at(i)) {
                diffs << QStringLiteral("normalizedToolArgs[%1] differs").arg(i);
            }
        }
    }
    if (expected.decisions != actual.decisions) {
        diffs << QStringLiteral("decisions differ (%1 vs %2)")
                     .arg(expected.decisions.size()).arg(actual.decisions.size());
    }
    if (expected.artifacts != actual.artifacts) {
        diffs << QStringLiteral("artifacts differ ([%1] vs [%2])")
                     .arg(expected.artifacts.join(QStringLiteral(", ")),
                          actual.artifacts.join(QStringLiteral(", ")));
    }

    if (diffOut) {
        *diffOut = diffs.join(QStringLiteral("; "));
    }
    return diffs.isEmpty();
}
