#include "AiLlmClient.h"
#include "AiCliSubscriptionBackend.h"
#include "AiContextCompactor.h"
#include "AiHostBridge.h"
#include "AiMessageDialect.h"
#include "AiPrivacyShield.h"
#include "AiWebTools.h"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocale>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QUrlQuery>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <QTimeZone>
#include <QUrl>
#include <QUuid>
#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#include <winhttp.h>
#else
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#endif

struct AiLlmClient::CancelHandle {
    std::atomic_bool cancelled{false};
    QMutex mutex;
    void *hRequest = nullptr;

    void cancel()
    {
        cancelled.store(true);
#ifdef Q_OS_WIN
        void *reqToClose = nullptr;
        {
            QMutexLocker lock(&mutex);
            reqToClose = hRequest;
            hRequest = nullptr;
        }
        if (reqToClose) {
            WinHttpCloseHandle(static_cast<HINTERNET>(reqToClose));
        }
#else
        QPointer<QNetworkReply> rep;
        {
            QMutexLocker lock(&mutex);
            rep = reply;
            reply = nullptr;
        }
        if (rep) {
            QMetaObject::invokeMethod(rep, "abort", Qt::QueuedConnection);
        }
#endif
    }

#ifndef Q_OS_WIN
    QPointer<QNetworkReply> reply;
#endif

#ifdef Q_OS_WIN
    bool attachRequest(HINTERNET req)
    {
        QMutexLocker lock(&mutex);
        if (cancelled.load()) {
            return false;
        }
        hRequest = static_cast<void *>(req);
        return true;
    }

    void closeRequestIfAttached()
    {
        void *reqToClose = nullptr;
        {
            QMutexLocker lock(&mutex);
            reqToClose = hRequest;
            hRequest = nullptr;
        }
        if (reqToClose) {
            WinHttpCloseHandle(static_cast<HINTERNET>(reqToClose));
        }
    }
#endif
};

struct AiLlmClient::PendingHttpRequest {
    quint64 gen = 0;
    QString method;
    QString url;
    QList<QPair<QString, QString>> headers;
    QByteArray body;
    BodyBuilder bodyBuilder;
    bool ignoreSslErrors = false;
    int maxRetries = 0;
    int redirects = 0;
    int internalErrors = 0; // answers with HTTP 500
    HttpCallback callback;
    ChunkCallback onChunk;
    StreamFlushCallback onStreamEnd;
    std::shared_ptr<ParameterAdaptation> adaptation;
    std::shared_ptr<StreamProgress> progress;
};

/// Activity of one HTTP exchange. Updated by the thread that reads the socket, watched by the client thread.
struct AiLlmClient::StreamProgress {
    enum Stage { Waiting = 0, Answering, Finished, Closed };

    explicit StreamProgress(qint64 waitMs = 120000, qint64 idleMs = 120000)
        : waitLimitMs(waitMs), idleLimitMs(idleMs)
    {
        clock.start();
    }

    void touch() { lastActivityMs.store(clock.elapsed()); }
    /// Something visible arrived. Reasoning keeps the long limit: the model may fall silent while it thinks.
    void token(bool answer)
    {
        qint64 unset = -1;
        firstTokenMs.compare_exchange_strong(unset, clock.elapsed());
        if (stage.load() < Finished) stage.store(answer ? Answering : Waiting);
    }
    void restart()
    {
        stage.store(Waiting);
        touch();
        QMutexLocker lock(&mutex);
        received.clear();
    }
    void append(const QByteArray &chunk)
    {
        QMutexLocker lock(&mutex);
        received += chunk;
    }
    qint64 silenceMs() const { return clock.elapsed() - lastActivityMs.load(); }
    qint64 limitMs() const
    {
        switch (stage.load()) {
        case Answering: return idleLimitMs;
        case Finished: return qMin<qint64>(idleLimitMs, 15000); // only usage may follow finish_reason
        case Closed: return qMin<qint64>(idleLimitMs, 2000);    // the stream has said goodbye, the socket has not
        default: return waitLimitMs;
        }
    }

    const qint64 waitLimitMs;
    const qint64 idleLimitMs;
    QElapsedTimer clock;
    std::atomic<qint64> lastActivityMs{0};
    std::atomic<qint64> firstTokenMs{-1};
    std::atomic<int> stage{Waiting};
    std::atomic_bool timedOut{false};
    QMutex mutex;
    QByteArray received; // copy of a streamed body, usable when the server never closes the connection
};

/// Parameter adjustments of one request. Written by the thread that builds the body before the request starts
/// and by the client thread afterwards, never at the same time.
struct AiLlmClient::ParameterAdaptation {
    QString cacheKey;
    QMap<QString, int> tried;         // adjustments made after a refusal of this request
    QSet<QByteArray> signatures;      // hashes of thinking blocks the server refused
    QStringList applied;              // everything that changed the body, for telemetry
    int httpAttempts = 0;
    bool chatDialect = false;         // chat completions: message format can be adapted too
    std::function<QJsonObject()> bodyWithReasoning; // the same request with the reasoning of all earlier turns
};

/// One logical chat request; may take several HTTP requests when the answer is continued.
struct AiLlmClient::ChatRun {
    AiProviderProfile profile;
    QJsonArray messages;
    QJsonArray tools;
    AiChatOptions options;
    QString bearerToken;
    QString text;      // text collected from truncated answers
    QString reasoning;
    AiTokenUsage usage;
    AiTransportMetadata meta;
    QElapsedTimer clock;
};

namespace {
/// The model gave nothing that could be used; asking once more is safe.
AiLlmResponse noAnswer(const QString &error, const AiTokenUsage &usage = {}, bool retryable = true)
{
    AiLlmResponse res;
    res.error = error;
    res.usage = usage;
    res.retryable = retryable;
    return res;
}
} // namespace

namespace {

/// Worker-thread SSE delta batcher: coalesces 100-200 tiny per-token SSE lines/sec into
/// at most ~15 batched GUI-thread notifications/sec so Windows interactive resize (WM_SIZING)
/// and Qt's event loop are never starved during fast reasoning/content streaming!
struct SseDeltaCoalescer {
    QPointer<AiLlmClient> self;
    quint64 expectedGen = 0;
    QString pendingContent;
    QString pendingReasoning;
    QElapsedTimer lastFlush;
    bool flushedAny = false;

    static constexpr qint64 kFlushIntervalMs = 65;
    static constexpr int kFlushMaxChars = 512;

    void pushContent(const QString &chunk)
    {
        if (chunk.isEmpty()) return;
        if (!pendingReasoning.isEmpty()) {
            flush(true);
        }
        pendingContent += chunk;
        maybeFlush();
    }

    void pushReasoning(const QString &chunk)
    {
        if (chunk.isEmpty()) return;
        if (!pendingContent.isEmpty()) {
            flush(true);
        }
        pendingReasoning += chunk;
        maybeFlush();
    }

    void maybeFlush()
    {
        const int buffered = pendingContent.size() + pendingReasoning.size();
        if (buffered == 0) return;
        if (!flushedAny || !lastFlush.isValid() || lastFlush.elapsed() >= kFlushIntervalMs || buffered >= kFlushMaxChars) {
            flush(true);
        }
    }

    void flush(bool force)
    {
        if (!force && lastFlush.isValid() && lastFlush.elapsed() < kFlushIntervalMs) return;
        if (pendingContent.isEmpty() && pendingReasoning.isEmpty()) return;
        QString outContent;
        QString outReasoning;
        outContent.swap(pendingContent);
        outReasoning.swap(pendingReasoning);
        flushedAny = true;
        lastFlush.restart();
        if (!self) return;
        QPointer<AiLlmClient> guard = self;
        const quint64 gen = expectedGen;
        QMetaObject::invokeMethod(guard, [guard, gen, outReasoning, outContent]() {
            if (!guard || guard->property("_aiReqGen").toULongLong() != gen) return;
            if (!outReasoning.isEmpty()) emit guard->streamReasoningDelta(outReasoning);
            if (!outContent.isEmpty()) emit guard->streamDelta(outContent);
        }, Qt::QueuedConnection);
    }
};

QJsonObject parseToolArgsDetailed(const QJsonValue &argsVal,
                                  bool *parseFailedOut = nullptr,
                                  QString *rawSnippetOut = nullptr)
{
    if (parseFailedOut) *parseFailedOut = false;
    if (rawSnippetOut) rawSnippetOut->clear();

    if (argsVal.isObject()) {
        return argsVal.toObject();
    }
    if (argsVal.isNull() || argsVal.isUndefined()) {
        return {};
    }
    const QString rawStr = argsVal.toString().trimmed();
    if (rawStr.isEmpty() || rawStr == QLatin1String("{}")) {
        return {};
    }

    const QJsonDocument aDoc = QJsonDocument::fromJson(rawStr.toUtf8());
    if (aDoc.isObject()) {
        return aDoc.object();
    }

    // Handle double-encoded JSON strings ("{\"a\":1}")
    if (rawStr.startsWith('"') && rawStr.endsWith('"')) {
        const QJsonDocument wrapDoc = QJsonDocument::fromJson(QByteArray("[" + rawStr.toUtf8() + "]"));
        if (wrapDoc.isArray() && !wrapDoc.array().isEmpty() && wrapDoc.array().first().isString()) {
            const QJsonDocument inner = QJsonDocument::fromJson(wrapDoc.array().first().toString().toUtf8());
            if (inner.isObject()) {
                return inner.object();
            }
        }
    }

    // Handle surrounding prose / markdown code fences
    const int firstBrace = rawStr.indexOf('{');
    const int lastBrace = rawStr.lastIndexOf('}');
    if (firstBrace >= 0 && lastBrace > firstBrace) {
        const QJsonDocument sliced = QJsonDocument::fromJson(rawStr.mid(firstBrace, lastBrace - firstBrace + 1).toUtf8());
        if (sliced.isObject()) {
            return sliced.object();
        }
    }

    // Last resort: raw line breaks in code strings, invalid escapes, trailing commas.
    QJsonObject repaired;
    if (AiCliSubscriptionBackend::parseLenientJsonObject(rawStr, &repaired) ||
        (firstBrace >= 0 && lastBrace > firstBrace &&
         AiCliSubscriptionBackend::parseLenientJsonObject(rawStr.mid(firstBrace, lastBrace - firstBrace + 1), &repaired))) {
        return repaired;
    }

    if (parseFailedOut) *parseFailedOut = true;
    if (rawSnippetOut) *rawSnippetOut = rawStr.left(240);
    return {};
}

// ---------------------------------------------------------------------------
// Anthropic extended thinking
// ---------------------------------------------------------------------------

// Private history fields of an assistant message produced by Claude. Every key that starts with '_' stays
// inside the application: provider body builders either translate it or drop it.
constexpr const char *kAnthropicBlocksKey = "_anthropic_thinking_blocks"; // signed blocks, verbatim
constexpr const char *kAnthropicLayoutKey = "_anthropic_block_layout";    // original order of all blocks

/// Claude generation parsed from a model id ("claude-sonnet-4-5-20250929", "anthropic/claude-opus-4.8",
/// "claude-3-7-sonnet-latest"). Proxies with custom names yield known() == false.
struct ClaudeGeneration {
    QString family;
    int version = 0; // major * 100 + minor

    bool known() const { return version > 0; }
    bool supportsThinking() const { return !known() || version >= 307; }
    /// 4.6+: thinking {type: adaptive} + output_config.effort. budget_tokens is rejected since 4.7.
    bool adaptiveThinking() const { return version >= 406; }
    bool rejectsSampling() const { return version >= 407; }
    bool thinksByDefault() const { return version >= 500; }
    bool canDisableThinking() const
    {
        if (!thinksByDefault()) return true;
        if (family == QLatin1String("haiku")) return true;
        return version == 500 && (family == QLatin1String("opus") || family == QLatin1String("sonnet"));
    }
};

ClaudeGeneration parseClaudeGeneration(const QString &modelId)
{
    static const QRegularExpression re(
        QStringLiteral("claude-(?:([a-z]+)-)?(\\d+)(?:[-.](\\d{1,2})(?!\\d))?"),
        QRegularExpression::CaseInsensitiveOption);
    ClaudeGeneration g;
    const QRegularExpressionMatch m = re.match(modelId);
    if (m.hasMatch()) {
        g.family = m.captured(1).toLower();
        g.version = m.captured(2).toInt() * 100 + m.captured(3).toInt();
    }
    return g;
}

/// Only blocks Claude can verify may be echoed: signed `thinking` (its text may legitimately be empty when
/// the display is omitted) and `redacted_thinking` with data.
bool isReplayableThinkingBlock(const QJsonObject &block)
{
    const QString type = block.value("type").toString();
    if (type == QLatin1String("thinking")) return !block.value("signature").toString().isEmpty();
    if (type == QLatin1String("redacted_thinking")) return !block.value("data").toString().isEmpty();
    return false;
}

bool isThinkingBlockType(const QString &type)
{
    return type == QLatin1String("thinking") || type == QLatin1String("redacted_thinking");
}

/// One content block of a Claude answer, filled by both the JSON and the SSE parser.
struct AnthropicBlock {
    QString type;
    QString text;      // text or thinking, verbatim
    QString signature;
    QString data;      // redacted_thinking payload
    QString id;
    QString name;
    QJsonValue input;  // object (JSON) or accumulated string (SSE)
};

/// The model was stopped while it was still thinking. Its notes are not an answer.
AiLlmResponse reasoningOnlyResponse(const AiLlmResponse &partial, const QString &finishReason)
{
    AiLlmResponse res;
    res.reasoning = partial.reasoning;
    res.usage = partial.usage;
    res.transport.finishReason = finishReason;
    res.incompleteReason = AiLlmClient::incompleteReasonFromFinish(finishReason);
    if (res.incompleteReason.isEmpty()) res.incompleteReason = QStringLiteral("stream_interrupted");
    res.error = AiLlmClient::localized(QStringLiteral("Модель не дошла до ответа: получены только её рассуждения. "),
                                       QStringLiteral("The model did not get to the answer: only its reasoning has arrived. "));
    res.error += AiLlmClient::incompleteAnswerNote(res.incompleteReason);
    if (res.incompleteReason == QLatin1String("max_tokens")) {
        res.error += AiLlmClient::localized(QStringLiteral(" Поможет и более низкий уровень рассуждений."),
                                            QStringLiteral(" A lower reasoning level also helps."));
    }
    return res;
}

/// Builds the response and the normalized history message from ordered blocks. Returns false in `ok`
/// (with an empty error) when there is neither text nor a tool call.
AiLlmResponse assembleAnthropicResponse(const QList<AnthropicBlock> &blocks, const QString &stopReason)
{
    AiLlmResponse res;
    res.ok = true;
    QStringList textParts;
    QStringList thinkingParts;
    QJsonArray toolCalls;
    QJsonArray signedBlocks;
    QJsonArray layout;

    for (const AnthropicBlock &b : blocks) {
        if (b.type == QLatin1String("text")) {
            if (b.text.isEmpty()) continue;
            textParts.append(b.text);
            layout.append(QJsonObject{{"type", "text"}, {"text", b.text}});
        } else if (isThinkingBlockType(b.type)) {
            const QJsonObject original = b.type == QLatin1String("thinking")
                ? QJsonObject{{"type", b.type}, {"thinking", b.text}, {"signature", b.signature}}
                : QJsonObject{{"type", b.type}, {"data", b.data}};
            if (!b.text.trimmed().isEmpty()) thinkingParts.append(b.text.trimmed());
            if (isReplayableThinkingBlock(original)) {
                layout.append(QJsonObject{{"type", "thinking"}, {"index", signedBlocks.size()}});
                signedBlocks.append(original);
            }
        } else if (b.type == QLatin1String("tool_use") && !b.name.isEmpty()) {
            AiToolCall call;
            call.id = b.id.isEmpty() ? ("toolu_" + QUuid::createUuid().toString(QUuid::Id128).left(12)) : b.id;
            call.name = b.name;
            call.arguments = parseToolArgsDetailed(b.input, &call.argumentsParseFailed, &call.rawArgumentsSnippet);
            res.toolCalls.append(call);
            layout.append(QJsonObject{{"type", "tool_use"}, {"id", call.id}});
            toolCalls.append(QJsonObject{
                {"id", call.id},
                {"type", "function"},
                {"function", QJsonObject{
                    {"name", call.name},
                    {"arguments", QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Compact))}
                }}
            });
        }
    }

    res.content = textParts.join("\n").trimmed();
    res.reasoning = thinkingParts.join("\n").trimmed();
    if (res.content.isEmpty() && res.toolCalls.isEmpty()) {
        const QString incomplete = AiLlmClient::incompleteReasonFromFinish(stopReason);
        if (res.reasoning.isEmpty() || !incomplete.isEmpty()) {
            if (!res.reasoning.isEmpty()) return reasoningOnlyResponse(res, stopReason);
            res.ok = false;
            return res;
        }
        res.content = res.reasoning;
        res.reasoning.clear();
    }

    // A non-streamed tool call cut by the limit comes as a valid object with missing fields.
    const bool lastBlockIsCall = !blocks.isEmpty() && blocks.last().type == QLatin1String("tool_use");
    AiLlmClient::applyFinishReason(res, stopReason, textParts.join("\n"), lastBlockIsCall && blocks.last().input.isObject());

    QJsonObject msg{{"role", "assistant"}, {"content", res.content}};
    if (!toolCalls.isEmpty()) msg.insert("tool_calls", toolCalls);
    if (!signedBlocks.isEmpty()) {
        msg.insert(QLatin1String(kAnthropicBlocksKey), signedBlocks);
        msg.insert(QLatin1String(kAnthropicLayoutKey), layout);
    }
    res.rawAssistantMessage = msg;
    return res;
}

/// Converts a normalized assistant message to Claude content blocks. Signed thinking returns to its exact
/// original position; histories without a layout get thinking first, then text, then tool calls.
QJsonArray anthropicAssistantBlocks(const QJsonObject &msg)
{
    QJsonArray toolUses;
    for (const QJsonValue &tcVal : msg.value("tool_calls").toArray()) {
        const QJsonObject tc = tcVal.toObject();
        const QJsonObject fn = tc.value("function").toObject();
        toolUses.append(QJsonObject{
            {"type", "tool_use"},
            {"id", tc.value("id").toString()},
            {"name", fn.value("name").toString()},
            {"input", parseToolArgsDetailed(fn.value("arguments"))}
        });
    }
    const QString content = msg.value("content").toString();
    const QJsonArray thinking = msg.value(QLatin1String(kAnthropicBlocksKey)).toArray();
    const QJsonArray layout = msg.value(QLatin1String(kAnthropicLayoutKey)).toArray();

    // The history may have been masked or shortened since the answer arrived: the current text always wins
    // over the remembered pieces.
    QStringList layoutTexts;
    for (const QJsonValue &v : layout) {
        const QJsonObject e = v.toObject();
        if (e.value("type").toString() == QLatin1String("text")) layoutTexts.append(e.value("text").toString());
    }
    const bool textsIntact = !layoutTexts.isEmpty() && layoutTexts.join("\n").trimmed() == content;

    QJsonArray out;
    bool textPlaced = content.trimmed().isEmpty();
    QSet<int> usedThinking;
    QSet<int> usedTools;
    auto placeText = [&]() {
        if (!textPlaced) out.append(QJsonObject{{"type", "text"}, {"text", content}});
        textPlaced = true;
    };
    auto placeThinking = [&](int i) {
        if (i < 0 || i >= thinking.size() || usedThinking.contains(i)) return;
        usedThinking.insert(i);
        if (isReplayableThinkingBlock(thinking.at(i).toObject())) out.append(thinking.at(i));
    };

    if (layout.isEmpty()) {
        for (int i = 0; i < thinking.size(); ++i) placeThinking(i);
    }
    for (const QJsonValue &v : layout) {
        const QJsonObject e = v.toObject();
        const QString type = e.value("type").toString();
        if (type == QLatin1String("thinking")) {
            placeThinking(e.value("index").toInt(-1));
        } else if (type == QLatin1String("text")) {
            if (!textsIntact) {
                placeText();
            } else if (!e.value("text").toString().trimmed().isEmpty()) {
                out.append(QJsonObject{{"type", "text"}, {"text", e.value("text").toString()}});
                textPlaced = true;
            }
        } else if (type == QLatin1String("tool_use")) {
            placeText();
            for (int i = 0; i < toolUses.size(); ++i) {
                if (!usedTools.contains(i) && toolUses.at(i).toObject().value("id") == e.value("id")) {
                    usedTools.insert(i);
                    out.append(toolUses.at(i));
                    break;
                }
            }
        }
    }
    placeText();
    for (int i = 0; i < toolUses.size(); ++i) {
        if (!usedTools.contains(i)) out.append(toolUses.at(i));
    }
    // Claude rejects an assistant message that ends with a thinking block.
    while (!out.isEmpty() && isThinkingBlockType(out.last().toObject().value("type").toString())) {
        out.removeLast();
    }
    return out;
}

/// True when the open tool loop (assistant messages after the last genuine user message) started without a
/// verifiable thinking block. Claude up to 4.5 answers HTTP 400 if thinking is enabled for such a loop.
bool openToolTurnLacksThinking(const QJsonArray &anthropicMessages)
{
    int firstAssistant = -1;
    for (int i = anthropicMessages.size() - 1; i >= 0; --i) {
        const QJsonObject m = anthropicMessages.at(i).toObject();
        if (m.value("role").toString() == QLatin1String("assistant")) {
            firstAssistant = i;
            continue;
        }
        bool hasToolResult = false;
        for (const QJsonValue &b : m.value("content").toArray()) {
            hasToolResult = hasToolResult || b.toObject().value("type").toString() == QLatin1String("tool_result");
        }
        if (!hasToolResult) break;
    }
    if (firstAssistant < 0) return false;
    const QJsonArray blocks = anthropicMessages.at(firstAssistant).toObject().value("content").toArray();
    return !isThinkingBlockType(blocks.first().toObject().value("type").toString());
}

void stripAnthropicThinkingBlocks(QJsonArray &anthropicMessages)
{
    for (int i = 0; i < anthropicMessages.size(); ++i) {
        QJsonObject m = anthropicMessages.at(i).toObject();
        if (m.value("role").toString() != QLatin1String("assistant")) continue;
        QJsonArray kept;
        for (const QJsonValue &b : m.value("content").toArray()) {
            if (!isThinkingBlockType(b.toObject().value("type").toString())) kept.append(b);
        }
        m.insert("content", kept);
        anthropicMessages[i] = m;
    }
}

// ---------------------------------------------------------------------------
// OpenAI-compatible provider extensions
// ---------------------------------------------------------------------------

constexpr const char *kReasoningDetailsKey = "_turn_reasoning_details"; // OpenRouter reasoning_details, verbatim
constexpr const char *kGeminiSkipSignature = "skip_thought_signature_validator";

/// Merges streamed fragments of provider fields. Objects merge recursively; an empty value never erases
/// something that has already arrived.
void mergeNonEmpty(QJsonObject &target, const QJsonObject &patch)
{
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        const QJsonValue v = it.value();
        if (v.isObject() && target.value(it.key()).isObject()) {
            QJsonObject merged = target.value(it.key()).toObject();
            mergeNonEmpty(merged, v.toObject());
            target.insert(it.key(), merged);
            continue;
        }
        const bool empty = v.isNull() || v.isUndefined() || (v.isString() && v.toString().isEmpty()) ||
                           (v.isDouble() && v.toDouble() == 0.0) || (v.isObject() && v.toObject().isEmpty()) ||
                           (v.isArray() && v.toArray().isEmpty());
        if (!empty || !target.contains(it.key())) target.insert(it.key(), v);
    }
}

/// Reassembles the tool_calls array of a non-streamed answer from streamed deltas.
class ToolCallAssembler
{
public:
    void add(const QJsonObject &delta)
    {
        const QJsonObject fn = delta.value("function").toObject();
        const QString name = fn.value("name").toString();
        Slot &slot = mSlots[slotFor(delta, name)];

        QJsonObject ext = delta;
        for (const char *key : {"index", "id", "type", "function"}) ext.remove(QLatin1String(key));
        QJsonObject fnExt = fn;
        fnExt.remove("name");
        fnExt.remove("arguments");
        mergeNonEmpty(slot.call, ext);
        mergeNonEmpty(slot.function, fnExt);

        if (!delta.value("id").toString().isEmpty()) slot.id = delta.value("id").toString();
        if (slot.name != name) slot.name += name; // some gateways repeat the full name on every chunk
        const QJsonValue args = fn.value("arguments");
        if (args.isObject()) {
            slot.args = QString::fromUtf8(QJsonDocument(args.toObject()).toJson(QJsonDocument::Compact));
        } else {
            slot.args += args.toString();
        }
    }

    QJsonArray toolCalls() const
    {
        QJsonArray out;
        for (const Slot &slot : mSlots) {
            QJsonObject call = slot.call;
            QJsonObject fn = slot.function;
            fn.insert("name", slot.name);
            fn.insert("arguments", slot.args);
            call.insert("id", slot.id);
            call.insert("type", QStringLiteral("function"));
            call.insert("function", fn);
            out.append(call);
        }
        return out;
    }

private:
    struct Slot {
        QString id;
        QString name;
        QString args;
        QJsonObject call;
        QJsonObject function;
    };

    int slotFor(const QJsonObject &delta, const QString &name)
    {
        const QString id = delta.value("id").toString();
        const bool hasIndex = delta.value("index").isDouble();
        const int index = delta.value("index").toInt();
        int found = -1;
        if (hasIndex) {
            found = mSlotByIndex.value(index, -1);
        } else if (!id.isEmpty()) {
            for (int i = 0; i < mSlots.size(); ++i) {
                if (mSlots.at(i).id == id) found = i;
            }
        } else if (name.isEmpty() || mSlots.isEmpty() || mSlots.last().name.isEmpty()) {
            found = mSlots.size() - 1;
        }
        // Gemini and Ollama put index 0 on every parallel call: a named chunk with another id is a new call.
        const bool otherCall = found >= 0 && !name.isEmpty() && !id.isEmpty() &&
                               !mSlots.at(found).id.isEmpty() && mSlots.at(found).id != id;
        // Some servers send neither ids nor different indexes: arguments that are already complete end a call.
        const QJsonValue newArgs = delta.value("function").toObject().value("arguments");
        const bool nextCall = found >= 0 && !name.isEmpty() && id.isEmpty() && mSlots.at(found).id.isEmpty() &&
                              QJsonDocument::fromJson(mSlots.at(found).args.toUtf8()).isObject() &&
                              (name != mSlots.at(found).name || newArgs.isObject() || !newArgs.toString().isEmpty());
        if (found < 0 || otherCall || nextCall) {
            mSlots.append(Slot());
            found = mSlots.size() - 1;
        }
        if (hasIndex) mSlotByIndex.insert(index, found);
        return found;
    }

    QList<Slot> mSlots;
    QHash<int, int> mSlotByIndex;
};

/// Appends streamed OpenRouter reasoning_details; fragments of one text or summary entry are glued together.
void appendReasoningDetails(QJsonArray &target, const QJsonArray &fragments)
{
    for (const QJsonValue &v : fragments) {
        QJsonObject f = v.toObject();
        const QString type = f.value("type").toString();
        const QString textKey = type == QLatin1String("reasoning.text") ? QStringLiteral("text")
                              : type == QLatin1String("reasoning.summary") ? QStringLiteral("summary") : QString();
        if (!textKey.isEmpty() && !target.isEmpty()) {
            QJsonObject last = target.last().toObject();
            if (last.value("type") == f.value("type") && last.value("index") == f.value("index")) {
                const QString glued = last.value(textKey).toString() + f.value(textKey).toString();
                mergeNonEmpty(last, f);
                last.insert(textKey, glued);
                target[target.size() - 1] = last;
                continue;
            }
        }
        target.append(f);
    }
}

/// Value of `reasoning_effort` that turns reasoning off, or down to the minimum the model allows.
/// An empty string means the model has no such switch and the parameter must be omitted.
QString reasoningOffEffort(AiProviderType provider, const QString &modelLow)
{
    if (provider == AiProviderType::GoogleGemini) {
        static const QRegularExpression verRe(QStringLiteral("gemini-(\\d+)(?:\\.(\\d+))?"));
        const QRegularExpressionMatch m = verRe.match(modelLow);
        const int version = m.hasMatch() ? m.captured(1).toInt() * 100 + m.captured(2).toInt() : 0;
        if (m.hasMatch() && version < 205) return QString();
        if (version == 205 && modelLow.contains(QLatin1String("flash"))) return QStringLiteral("none");
        return modelLow.contains(QLatin1String("gemini")) ? QStringLiteral("low") : QString();
    }
    if (provider == AiProviderType::OpenAI) {
        static const QRegularExpression oSeries(QStringLiteral("^o\\d"));
        static const QRegularExpression gpt(QStringLiteral("^gpt-(\\d+)(?:\\.(\\d+))?"));
        if (modelLow.startsWith(QLatin1String("o1-mini")) || modelLow.startsWith(QLatin1String("o1-preview"))) return QString();
        if (oSeries.match(modelLow).hasMatch()) return QStringLiteral("low");
        const QRegularExpressionMatch m = gpt.match(modelLow);
        if (!m.hasMatch() || m.captured(1).toInt() < 5) return QString();
        if (modelLow.contains(QLatin1String("-pro"))) return QString();
        if (modelLow.contains(QLatin1String("codex"))) return QStringLiteral("low");
        return m.captured(1).toInt() == 5 && m.captured(2).toInt() == 0 ? QStringLiteral("minimal") : QStringLiteral("none");
    }
    return QStringLiteral("none");
}

// ---------------------------------------------------------------------------
// Rejected request parameters
// ---------------------------------------------------------------------------

/// Defined next to the response parser.
void readTextToolCalls(AiLlmResponse &res, const QJsonArray &tools);

QString retiredModelHint(const AiProviderProfile &profile, int statusCode)
{
    if (statusCode != 400 && statusCode != 404 && statusCode != 410) return QString();
    const QString replacement = AiLlmClient::replacementForRetiredModel(profile);
    if (replacement.isEmpty()) return QString();
    return AiLlmClient::localized(QStringLiteral("\nПровайдер снял модель %1 с обслуживания. Выберите в настройках %2."),
                                  QStringLiteral("\nThe provider has retired the model %1. Choose %2 in the model settings."))
        .arg(profile.model, replacement);
}

/// Everything that was learned about the servers during the life of the process.
struct LearnedLimits {
    QMutex mutex;
    QHash<QString, QMap<QString, int>> byModel; // base URL + model -> adjustment id -> value
    QSet<QByteArray> rejectedThinking;          // hashes of signatures that no longer match their history
};

LearnedLimits &learnedLimits()
{
    static LearnedLimits limits;
    return limits;
}

QString learnedLimitsKey(const AiProviderProfile &profile)
{
    QString url = profile.baseUrl.trimmed().toLower();
    while (url.endsWith(QLatin1Char('/'))) url.chop(1);
    return url + QLatin1Char('\n') + profile.model.trimmed();
}

const QStringList &reasoningParameterNames()
{
    static const QStringList names{
        QStringLiteral("reasoning_effort"), QStringLiteral("reasoning"), QStringLiteral("thinking"),
        QStringLiteral("enable_thinking"), QStringLiteral("thinking_budget"), QStringLiteral("think"),
        QStringLiteral("chat_template_kwargs"), QStringLiteral("output_config")};
    return names;
}

bool asksToDisableReasoning(const QJsonObject &body)
{
    const QString effort = body.value("reasoning_effort").toString();
    return effort == QLatin1String("none") || effort == QLatin1String("minimal") ||
           body.value("thinking").toObject().value("type").toString() == QLatin1String("disabled") ||
           body.value("reasoning").toObject().value("enabled") == QJsonValue(false) ||
           body.value("enable_thinking") == QJsonValue(false) || body.value("think") == QJsonValue(false) ||
           body.value("chat_template_kwargs").toObject().value("enable_thinking") == QJsonValue(false);
}

QByteArray thinkingBlockHash(const QJsonObject &block)
{
    const QString key = block.value("signature").toString() + block.value("data").toString();
    return QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256);
}

QJsonValue withoutCacheControl(const QJsonValue &v)
{
    if (v.isArray()) {
        QJsonArray out;
        for (const QJsonValue &item : v.toArray()) out.append(withoutCacheControl(item));
        return out;
    }
    if (!v.isObject()) return v;
    QJsonObject o = v.toObject();
    o.remove("cache_control");
    // Tool schemas and arguments may use the same word as a property name, so only containers are entered.
    for (const char *key : {"content", "system", "messages", "tools"}) {
        const auto it = o.constFind(QLatin1String(key));
        if (it != o.constEnd() && !it->isString()) o.insert(QLatin1String(key), withoutCacheControl(*it));
    }
    return o;
}

/// Puts the validator bypass into the first tool call of every assistant message. With `replaceAll` existing
/// signatures are considered corrupted and replaced as well.
QJsonArray withGeminiSignatures(QJsonArray messages, bool replaceAll)
{
    for (int i = 0; i < messages.size(); ++i) {
        QJsonObject msg = messages.at(i).toObject();
        QJsonArray calls = msg.value("tool_calls").toArray();
        for (int k = 0; k < calls.size(); ++k) {
            QJsonObject tc = calls.at(k).toObject();
            QJsonObject extra = tc.value("extra_content").toObject();
            QJsonObject google = extra.value("google").toObject();
            const bool present = !google.value("thought_signature").toString().isEmpty();
            if (present ? !replaceAll : k > 0) continue;
            google.insert("thought_signature", QLatin1String(kGeminiSkipSignature));
            extra.insert("google", google);
            tc.insert("extra_content", extra);
            calls[k] = tc;
        }
        if (calls.isEmpty()) continue;
        msg.insert("tool_calls", calls);
        messages[i] = msg;
    }
    return messages;
}

/// Applies one adjustment to a finished request body. Unknown ids and absent parameters change nothing.
void applyParameterFix(QJsonObject &body, const QString &id, int value)
{
    auto dropThinkingBlocks = [&body]() {
        QJsonArray messages = body.value("messages").toArray();
        stripAnthropicThinkingBlocks(messages);
        body.insert("messages", messages);
    };
    auto dropReasoning = [&]() {
        const bool hadThinking = body.contains("thinking") && body.contains("max_tokens");
        for (const QString &name : reasoningParameterNames()) body.remove(name);
        if (hadThinking) dropThinkingBlocks();
    };
    if (id == QLatin1String("reasoning")) {
        dropReasoning();
    } else if (id == QLatin1String("reasoning_off")) {
        if (asksToDisableReasoning(body)) dropReasoning();
    } else if (id == QLatin1String("adaptive_thinking")) {
        const QJsonObject thinking = body.value("thinking").toObject();
        if (thinking.value("type").toString() != QLatin1String("enabled")) return;
        const int budget = thinking.value("budget_tokens").toInt();
        body.insert("thinking", QJsonObject{{"type", "adaptive"}, {"display", "summarized"}});
        body.insert("output_config", QJsonObject{{"effort", budget <= 1024 ? "low" : budget <= 4096 ? "medium" : "high"}});
    } else if (id == QLatin1String("budget_thinking")) {
        const QString effort = body.value("output_config").toObject().value("effort").toString();
        body.remove("output_config");
        if (body.value("thinking").toObject().value("type").toString() != QLatin1String("adaptive")) return;
        if (openToolTurnLacksThinking(body.value("messages").toArray())) {
            body.remove("thinking");
            dropThinkingBlocks();
            return;
        }
        const int budget = effort == QLatin1String("low") ? 1024 : effort == QLatin1String("medium") ? 4096 : 10000;
        body.insert("thinking", QJsonObject{{"type", "enabled"}, {"budget_tokens", budget}});
        body.insert("max_tokens", qMax(body.value("max_tokens").toInt(), budget + 1024));
    } else if (id == QLatin1String("output_config") || id == QLatin1String("stream_options")) {
        body.remove(id);
    } else if (id == QLatin1String("temperature")) {
        body.remove("temperature");
        body.remove("top_p");
    } else if (id == QLatin1String("cache_control")) {
        body = withoutCacheControl(body).toObject();
    } else if (id == QLatin1String("max_completion_tokens") || id == QLatin1String("max_tokens")) {
        const QString other = id == QLatin1String("max_tokens") ? QStringLiteral("max_completion_tokens") : QStringLiteral("max_tokens");
        if (body.contains(other)) body.insert(id, body.take(other));
    } else if (id == QLatin1String("output_limit")) {
        for (const char *key : {"max_tokens", "max_completion_tokens"}) {
            if (body.value(QLatin1String(key)).toInt() > value) body.insert(QLatin1String(key), value);
        }
        QJsonObject thinking = body.value("thinking").toObject();
        if (thinking.value("budget_tokens").toInt() >= value) {
            if (value / 2 >= 1024) {
                thinking.insert("budget_tokens", value / 2);
                body.insert("thinking", thinking);
            } else {
                dropReasoning();
            }
        }
    } else if (id == QLatin1String("thinking_blocks")) {
        QJsonArray messages = body.value("messages").toArray();
        stripAnthropicThinkingBlocks(messages);
        for (int i = 0; i < messages.size(); ++i) {
            QJsonObject m = messages.at(i).toObject();
            if (!m.contains("reasoning_details")) continue;
            m.remove("reasoning_details");
            messages[i] = m;
        }
        body.insert("messages", messages);
        if (body.value("thinking").toObject().value("type").toString() == QLatin1String("enabled") &&
            openToolTurnLacksThinking(messages)) {
            body.remove("thinking");
        }
    } else if (id == QLatin1String("tool_choice")) {
        body.remove("tool_choice");
    } else if (id == QLatin1String("images")) {
        body.insert("messages", AiMessageDialect::withoutImages(body.value("messages").toArray()));
    } else if (id == QLatin1String("native_tools")) {
        AiMessageDialect::toTextTools(body);
    } else if (id == QLatin1String("system_role")) {
        body.insert("messages", AiMessageDialect::systemInUser(body.value("messages").toArray()));
    } else if (id == QLatin1String("turn_alternation")) {
        body.insert("messages", AiMessageDialect::alternatingRoles(body.value("messages").toArray()));
    } else if (id == QLatin1String("tool_call_ids")) {
        body.insert("messages", AiMessageDialect::acceptableCallIds(body.value("messages").toArray(), true));
    } else if (id == QLatin1String("gemini_signature") || id == QLatin1String("gemini_signature_reset")) {
        body.insert("messages", withGeminiSignatures(body.value("messages").toArray(),
                                                     id == QLatin1String("gemini_signature_reset")));
    }
}

/// Conversation-specific repairs are not a property of the model and must not be remembered for it.
/// Largest context the server names in an overflow error, or 0.
int contextLimitFromError(const QString &errorText)
{
    static const QRegularExpression res[] = {
        QRegularExpression(QStringLiteral("maximum context length (?:is|of) (\\d+)")),
        QRegularExpression(QStringLiteral("(\\d+) maximum context length")),
        QRegularExpression(QStringLiteral("available context size \\((\\d+)")),
        QRegularExpression(QStringLiteral("> (\\d+) maximum")),
        QRegularExpression(QStringLiteral("tokens allowed \\((\\d+)\\)")),
        QRegularExpression(QStringLiteral("context (?:length|window|size)(?: of| is|:|=)+ ?(?:only )?(\\d+)")),
        QRegularExpression(QStringLiteral("n_ctx[ :=]+(\\d+)"))};
    const QString low = errorText.toLower();
    for (const QRegularExpression &re : res) {
        const int n = re.match(low).captured(1).toInt();
        if (n >= 512) return n;
    }
    return 0;
}

bool isModelLimit(const QString &id)
{
    return id != QLatin1String("thinking_blocks") && id != QLatin1String("gemini_signature_reset");
}

/// Finds which part of the chat format the server or its chat template refuses. The wordings come from the sources of
/// Ollama, vLLM, llama.cpp and chat templates and from OpenRouter. An empty id means that the error is something else.
QString diagnoseRejectedFeature(const QJsonObject &body, const QByteArray &errorBody)
{
    const QString low = QString::fromUtf8(errorBody.left(8000)).toLower().replace(QLatin1String("\\\""), QLatin1String("\""));
    auto says = [&low](const char *pattern) { return low.contains(QRegularExpression(QString::fromLatin1(pattern))); };
    if (says("reasoning_content[^.]*(missing|must be passed|must be provided|required)|(missing|pass back)[^.]*reasoning_content")) {
        return QStringLiteral("reasoning_history");
    }
    if (body.contains("tools")) {
        if (says("(does not|doesn't|do not|not) support (the )?(tool|function)|support tool use|enable-auto-tool-choice|tool-call-parser"
                 "|requires --jinja|(tools|tool use|tool calling|tool calls|function calling|functions) (is|are) (not|un) ?(supported|enabled|available)"
                 "|unsupported parameter:? .?tools|unknown (field|parameter|argument):? .?tools")) {
            return QStringLiteral("native_tools");
        }
        if (body.contains("tool_choice") && says("tool_choice") && says("not supported|unsupported|unknown|unrecognized|not permitted")) {
            return QStringLiteral("tool_choice");
        }
    }
    const QJsonArray messages = body.value("messages").toArray();
    if (AiMessageDialect::hasImages(messages) &&
        says("not a multimodal|support(s)? (the )?(image|vision|multimodal)|(image|vision|image_url|multimodal)[^.]*(not supported|unsupported|not allowed)"
             "|unknown variant .?image_url|content must be a string|expected a string|only .?text.? (content )?(type )?is supported")) {
        return QStringLiteral("images");
    }
    if (says("system role (is )?not supported|only user and assistant roles|(not|n't) support (the )?.?system.? (role|message|prompt|instruction)"
             "|developer instruction is not enabled")) {
        return QStringLiteral("system_role");
    }
    if (says("roles must alternate|must alternate")) return QStringLiteral("turn_alternation");
    if (says("tool call id[^.]*length of 9")) return QStringLiteral("tool_call_ids");
    return QString();
}

/// Finds which parameter of `body` an HTTP 400/422 answer complains about. Returns an empty id when the error
/// is about something else, so that the user sees the original message.
QPair<QString, int> diagnoseRejectedParameter(const QJsonObject &body, const QByteArray &errorBody)
{
    const QString low = QString::fromUtf8(errorBody.left(8000)).toLower();
    auto mentions = [&low](const QString &word) {
        const QRegularExpression re(QStringLiteral("(?<![a-z0-9_])%1(?![a-z0-9_])").arg(QRegularExpression::escape(word)));
        return low.contains(re);
    };
    auto fix = [](const char *id, int value = 0) { return qMakePair(QString::fromLatin1(id), value); };
    const QPair<QString, int> none;

    // An overflowing context is handled by compaction, not by dropping parameters.
    if (low.contains(QLatin1String("context length")) || low.contains(QLatin1String("context_length")) ||
        low.contains(QLatin1String("context window")) || low.contains(QLatin1String("context size")) ||
        low.contains(QLatin1String("input token count")) || low.contains(QLatin1String("prompt is too long"))) {
        return none;
    }

    bool hasBlocks = false;
    bool hasCalls = false;
    for (const QJsonValue &v : body.value("messages").toArray()) {
        const QJsonObject m = v.toObject();
        hasCalls = hasCalls || m.contains("tool_calls");
        hasBlocks = hasBlocks || m.contains("reasoning_details");
        if (m.value("role").toString() != QLatin1String("assistant")) continue;
        for (const QJsonValue &b : m.value("content").toArray()) {
            hasBlocks = hasBlocks || isThinkingBlockType(b.toObject().value("type").toString());
        }
    }
    if (hasCalls && (low.contains(QLatin1String("thought_signature")) || low.contains(QLatin1String("thought signature")))) {
        return low.contains(QLatin1String("missing")) ? fix("gemini_signature") : fix("gemini_signature_reset");
    }
    if (hasBlocks && (low.contains(QLatin1String("signature")) || low.contains(QLatin1String("different conversation")))) return fix("thinking_blocks");

    const QString thinkingType = body.value("thinking").toObject().value("type").toString();
    if (thinkingType == QLatin1String("enabled")) {
        if (low.contains(QLatin1String("adaptive"))) return fix("adaptive_thinking");
        // "Expected `thinking` or `redacted_thinking`, but found `tool_use`"
        if (low.contains(QLatin1String("expected")) && low.contains(QLatin1String("redacted_thinking"))) return fix("thinking_blocks");
    }
    if (thinkingType == QLatin1String("adaptive") && low.contains(QLatin1String("adaptive"))) return fix("budget_thinking");
    if (body.contains("output_config") && thinkingType.isEmpty() &&
        (mentions(QStringLiteral("output_config")) || mentions(QStringLiteral("effort")))) {
        return fix("output_config");
    }

    // Output limit: "max_tokens: 32000 > 8192, which is the maximum allowed number of output tokens".
    const bool newName = body.contains("max_completion_tokens");
    const int requested = body.value(newName ? "max_completion_tokens" : "max_tokens").toInt();
    if (requested > 0 && (mentions(QStringLiteral("max_tokens")) || mentions(QStringLiteral("max_completion_tokens")) ||
                          low.contains(QLatin1String("output tokens")) || low.contains(QLatin1String("completion tokens")))) {
        if (!newName && mentions(QStringLiteral("max_completion_tokens")) && low.contains(QLatin1String("instead"))) {
            return fix("max_completion_tokens");
        }
        if (newName && mentions(QStringLiteral("max_completion_tokens")) &&
            (low.contains(QLatin1String("unsupported")) || low.contains(QLatin1String("unrecognized")) ||
             low.contains(QLatin1String("unknown")) || low.contains(QLatin1String("extra")) ||
             low.contains(QLatin1String("unexpected")))) {
            return fix("max_tokens");
        }
        int limit = 0;
        static const QRegularExpression numberRe(QStringLiteral("(?<![\\w.-])(\\d{3,7})(?![\\w-])"));
        for (auto it = numberRe.globalMatch(low); it.hasNext();) {
            const int n = it.next().captured(1).toInt();
            if (n >= 256 && n < requested) limit = qMax(limit, n);
        }
        if (limit > 0) return fix("output_limit", limit);
    }

    if ((body.contains("temperature") && mentions(QStringLiteral("temperature"))) ||
        (body.contains("top_p") && mentions(QStringLiteral("top_p")))) {
        return fix("temperature");
    }
    if (body.contains("stream_options") && (mentions(QStringLiteral("stream_options")) || mentions(QStringLiteral("include_usage")))) {
        return fix("stream_options");
    }
    if (low.contains(QLatin1String("cache_control")) && QJsonDocument(body).toJson(QJsonDocument::Compact).contains("\"cache_control\":")) {
        return fix("cache_control");
    }
    for (const QString &name : reasoningParameterNames()) {
        if (!body.contains(name)) continue;
        if (mentions(name) || mentions(QStringLiteral("reasoning")) || mentions(QStringLiteral("thinking")) ||
            mentions(QStringLiteral("effort"))) {
            return asksToDisableReasoning(body) ? fix("reasoning_off") : fix("reasoning");
        }
    }
    return none;
}

/// Drops thinking blocks up to the last one the server has refused before: a gap in the middle of the history
/// would invalidate the rest.
void dropRejectedThinking(QJsonObject &body, const QSet<QByteArray> &rejected)
{
    if (rejected.isEmpty()) return;
    QJsonArray messages = body.value("messages").toArray();
    int last = -1;
    for (int i = 0; i < messages.size(); ++i) {
        for (const QJsonValue &b : messages.at(i).toObject().value("content").toArray()) {
            const QJsonObject block = b.toObject();
            if (isThinkingBlockType(block.value("type").toString()) && rejected.contains(thinkingBlockHash(block))) last = i;
        }
    }
    if (last < 0) return;
    QJsonArray head;
    for (int i = 0; i <= last; ++i) head.append(messages.at(i));
    stripAnthropicThinkingBlocks(head);
    for (int i = 0; i <= last; ++i) messages[i] = head.at(i);
    body.insert("messages", messages);
    if (body.value("thinking").toObject().value("type").toString() == QLatin1String("enabled") &&
        openToolTurnLacksThinking(messages)) {
        body.remove("thinking");
    }
}

void learnContextWindow(const QString &cacheKey, int tokens)
{
    if (tokens <= 0) return;
    LearnedLimits &limits = learnedLimits();
    QMutexLocker lock(&limits.mutex);
    limits.byModel[cacheKey].insert(QStringLiteral("context_window"), tokens);
}

void learnAdjustment(const QString &cacheKey, const QString &id)
{
    LearnedLimits &limits = learnedLimits();
    QMutexLocker lock(&limits.mutex);
    limits.byModel[cacheKey].insert(id, 1);
}

bool hasLearned(const QString &cacheKey, const char *id)
{
    LearnedLimits &limits = learnedLimits();
    QMutexLocker lock(&limits.mutex);
    return limits.byModel.value(cacheKey).contains(QLatin1String(id));
}

/// Brings a new body in line with everything already known about this server and model.
void applyLearnedLimits(QJsonObject &body, const QString &cacheKey, QStringList &appliedOut)
{
    QMap<QString, int> known;
    QSet<QByteArray> rejected;
    {
        LearnedLimits &limits = learnedLimits();
        QMutexLocker lock(&limits.mutex);
        known = limits.byModel.value(cacheKey);
        rejected = limits.rejectedThinking;
    }
    for (auto it = known.cbegin(); it != known.cend(); ++it) {
        const QJsonObject before = body;
        applyParameterFix(body, it.key(), it.value());
        if (body != before) appliedOut.append(it.key());
    }
    dropRejectedThinking(body, rejected);
}

// ---------------------------------------------------------------------------
// Answers cut by the output limit
// ---------------------------------------------------------------------------

int timeoutSetting(int option, const char *environmentName, int fallback)
{
    if (option > 0) return option;
    bool ok = false;
    const int fromEnvironment = qEnvironmentVariableIntValue(environmentName, &ok);
    return ok && fromEnvironment > 0 ? fromEnvironment : fallback;
}

/// True when an SSE body contains the end of the answer, so a broken connection has lost nothing.
bool hasStreamEnd(const QByteArray &body)
{
    static const QRegularExpression endRe(QStringLiteral(
        "^data:\\s*(?:\\[DONE\\]|.*\"finish_reason\"\\s*:\\s*\"|.*\"type\"\\s*:\\s*\"message_stop\")"),
        QRegularExpression::MultilineOption);
    return QString::fromUtf8(body).contains(endRe);
}

/// Providers require the results of parallel calls to follow the call message directly and accept only text in
/// them. Images returned by a tool or attached between two results move behind the last result, in order.
QJsonArray groupToolResults(const QJsonArray &messages)
{
    QJsonArray out;
    QJsonArray images;
    QSet<QString> open; // calls still waiting for a result
    auto flush = [&]() {
        for (const QJsonValue &v : images) out.append(v);
        images = QJsonArray();
    };
    for (const QJsonValue &v : messages) {
        QJsonObject m = v.toObject();
        const QString role = m.value("role").toString();
        const QJsonArray parts = m.value("content").toArray();
        if (role == QLatin1String("tool")) {
            open.remove(m.value("tool_call_id").toString());
            if (m.value("content").isArray()) {
                QStringList texts;
                QJsonArray moved;
                for (const QJsonValue &p : parts) {
                    const QJsonObject part = p.toObject();
                    if (part.value("type").toString() == QLatin1String("image_url")) moved.append(part);
                    else if (!part.value("text").toString().isEmpty()) texts.append(part.value("text").toString());
                }
                if (!moved.isEmpty()) {
                    moved.prepend(QJsonObject{{"type", "text"}, {"text", QStringLiteral("Изображения к результату инструмента %1:")
                                                                             .arg(m.value("tool_call_id").toString())}});
                    images.append(QJsonObject{{"role", "user"}, {"content", moved}});
                    if (texts.isEmpty()) texts.append(QStringLiteral("Изображения приложены следующим сообщением."));
                }
                m.insert("content", texts.join(QLatin1Char('\n')));
            }
            out.append(m);
            continue;
        }
        bool hasImage = false;
        for (const QJsonValue &p : parts) {
            hasImage = hasImage || p.toObject().value("type").toString() == QLatin1String("image_url");
        }
        if (role == QLatin1String("user") && hasImage && !open.isEmpty()) {
            images.append(m);
            continue;
        }
        flush();
        open.clear();
        for (const QJsonValue &tc : m.value("tool_calls").toArray()) open.insert(tc.toObject().value("id").toString());
        out.append(m);
    }
    flush();
    return out;
}

/// Joins a cut text with its continuation. Models often repeat the last words, such a repetition is dropped.
QString joinContinuation(const QString &head, const QString &tail)
{
    const int maxOverlap = qMin(400, qMin(head.size(), tail.size()));
    for (int n = maxOverlap; n >= 20; --n) {
        if (QStringView(head).right(n) == QStringView(tail).left(n)) return head + tail.mid(n);
    }
    return head + tail;
}

QString extractShortProviderErrorReason(const QByteArray &body)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject()) {
        return QString::fromUtf8(body.left(220)).simplified();
    }
    const QJsonObject errObj = doc.object().value("error").toObject();
    const QJsonObject meta = errObj.value("metadata").toObject();
    QString rawMeta = meta.value("raw").toString().trimmed();
    if (rawMeta.startsWith('{')) {
        const QJsonDocument innerDoc = QJsonDocument::fromJson(rawMeta.toUtf8());
        if (innerDoc.isObject()) {
            const QString innerMsg = innerDoc.object().value("error").toObject().value("message").toString().trimmed();
            if (!innerMsg.isEmpty()) rawMeta = innerMsg;
        }
    }
    if (!rawMeta.isEmpty()) return rawMeta;
    const QString msg = errObj.value("message").toString().trimmed();
    if (!msg.isEmpty()) return msg;
    return QString::fromUtf8(body.left(220)).simplified();
}

QMutex &proxyConfigMutex()
{
    static QMutex m;
    return m;
}

AiProxyConfig &globalProxyConfig()
{
    static AiProxyConfig cfg;
    return cfg;
}

#ifdef Q_OS_WIN
QString winErrorText(DWORD err)
{
    wchar_t *msgBuf = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS,
        GetModuleHandleW(L"winhttp.dll"),
        err,
        0,
        reinterpret_cast<LPWSTR>(&msgBuf),
        0,
        nullptr);
    QString res = len > 0 && msgBuf
        ? QString::fromWCharArray(msgBuf, static_cast<int>(len)).trimmed()
        : QString("WinHTTP error %1").arg(err);
    if (msgBuf) LocalFree(msgBuf);
    return res;
}

/// Request progress reported from inside the blocking WinHTTP calls.
struct WinHttpActivity {
    std::function<void()> touch;
    int receiveTimeoutMs = 150000; // safety net, the activity watchdog of the client fires earlier
};

struct WinHttpSyncResult {
    bool transportOk = false;
    int statusCode = 0;
    QByteArray body;
    QString error;
    int retryAfterSec = -1;
    bool interrupted = false;
    QString location;
};

WinHttpSyncResult performWinHttpRequest(const QString &method,
                                        const QString &urlStr,
                                        const QList<QPair<QString, QString>> &headers,
                                        const QByteArray &body,
                                        bool ignoreSslErrors,
                                        const std::shared_ptr<AiLlmClient::CancelHandle> &cancelHandle,
                                        const std::function<void(const QByteArray &)> &onChunk,
                                        const WinHttpActivity &activity)
{
    WinHttpSyncResult res;
    const QUrl url(urlStr);
    if (!url.isValid() || url.host().isEmpty()) {
        res.error = QString("Некорректный URL: %1").arg(urlStr);
        return res;
    }

    const bool isHttps = url.scheme().compare("https", Qt::CaseInsensitive) == 0;
    const INTERNET_PORT port = static_cast<INTERNET_PORT>(url.port(isHttps ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT));
    QString pathAndQuery = url.path(QUrl::FullyEncoded);
    if (pathAndQuery.isEmpty()) pathAndQuery = "/";
    if (url.hasQuery()) {
        pathAndQuery += "?" + url.query(QUrl::FullyEncoded);
    }

    AiProxyConfig proxyCfg;
    {
        QMutexLocker lock(&proxyConfigMutex());
        proxyCfg = globalProxyConfig();
    }

    if (AiPrivacyShield::isLocalPilotProfile()) {
        res.error = QStringLiteral(
            "Сетевой вызов WinHTTP заблокирован принудительным локальным профилем пилота (LocalPilot).");
        AiPrivacyShield::recordPolicyBlock(QStringLiteral("llm"));
        return res;
    }
    AiPrivacyShield::recordNetworkAttempt(false);

    const std::wstring wUa = AiHostRegistry::host()->appIdentity().httpUserAgent.toStdWString();
    HINTERNET hSession = nullptr;
    if (proxyCfg.mode == AiProxyConfig::DirectNoProxy) {
        hSession = WinHttpOpen(
            wUa.c_str(),
            WINHTTP_ACCESS_TYPE_NO_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    } else if (proxyCfg.mode == AiProxyConfig::CustomProxy && !proxyCfg.hostPort.trimmed().isEmpty()) {
        QString proxySpec = proxyCfg.hostPort.trimmed();
        if (proxySpec.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) proxySpec.remove(0, 7);
        else if (proxySpec.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) proxySpec.remove(0, 8);
        while (proxySpec.endsWith('/')) proxySpec.chop(1);
        QString bypass = proxyCfg.bypassList.trimmed();
        if (bypass.isEmpty()) bypass = QStringLiteral("localhost;127.0.0.1;<local>");
        const std::wstring wProxy = proxySpec.toStdWString();
        const std::wstring wBypass = bypass.toStdWString();
        hSession = WinHttpOpen(
            wUa.c_str(),
            WINHTTP_ACCESS_TYPE_NAMED_PROXY,
            wProxy.c_str(),
            wBypass.c_str(),
            0);
    } else {
        hSession = WinHttpOpen(
            wUa.c_str(),
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
        if (!hSession) {
            hSession = WinHttpOpen(
                wUa.c_str(),
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS,
                0);
        }
    }
    if (!hSession) {
        res.error = QString("WinHttpOpen failed: %1").arg(winErrorText(GetLastError()));
        return res;
    }

    // Timeouts: resolve 15s, connect 20s, send 60s. Waiting for headers has a separate limit of 90 s by default,
    // too short for a model that thinks before it answers.
    WinHttpSetTimeouts(hSession, 15000, 20000, 60000, activity.receiveTimeoutMs);
    DWORD responseTimeout = static_cast<DWORD>(activity.receiveTimeoutMs);
    WinHttpSetOption(hSession, WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT, &responseTimeout, sizeof(responseTimeout));

    // Enable TLS 1.2 + TLS 1.3 where supported
    DWORD secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols))) {
        secureProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &secureProtocols, sizeof(secureProtocols));
    }

    // A redirect would carry the key and the documents to another host; completeHttpAttempt decides about it.
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    const std::wstring wHost = url.host().toStdWString();
    HINTERNET hConnect = WinHttpConnect(hSession, wHost.c_str(), port, 0);
    if (!hConnect) {
        res.error = QString("WinHttpConnect failed: %1").arg(winErrorText(GetLastError()));
        WinHttpCloseHandle(hSession);
        return res;
    }

    const std::wstring wMethod = method.toStdWString();
    const std::wstring wPath = pathAndQuery.toStdWString();
    const DWORD flags = isHttps ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect, wMethod.c_str(), wPath.c_str(),
        nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) {
        res.error = QString("WinHttpOpenRequest failed: %1").arg(winErrorText(GetLastError()));
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return res;
    }

    if (cancelHandle && !cancelHandle->attachRequest(hRequest)) {
        res.error = "Cancelled";
        WinHttpCloseHandle(hRequest);
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return res;
    }

    auto closeAll = [&]() {
        if (cancelHandle) {
            cancelHandle->closeRequestIfAttached();
        } else {
            WinHttpCloseHandle(hRequest);
        }
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
    };

    if (isHttps && ignoreSslErrors) {
        DWORD secFlags = SECURITY_FLAG_IGNORE_UNKNOWN_CA |
                         SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                         SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                         SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_SECURITY_FLAGS, &secFlags, sizeof(secFlags));
    }

    if (proxyCfg.mode == AiProxyConfig::CustomProxy && !proxyCfg.username.trimmed().isEmpty()) {
        const std::wstring wUser = proxyCfg.username.trimmed().toStdWString();
        const std::wstring wPass = proxyCfg.password.toStdWString();
        WinHttpSetCredentials(hRequest,
                              WINHTTP_AUTH_TARGET_PROXY,
                              WINHTTP_AUTH_SCHEME_BASIC,
                              wUser.c_str(),
                              wPass.c_str(),
                              nullptr);
    }

    QString headerBlock;
    for (const auto &h : headers) {
        headerBlock += h.first + ": " + h.second + "\r\n";
    }
    const std::wstring wHeaders = headerBlock.toStdWString();

    BOOL sent = WinHttpSendRequest(
        hRequest,
        wHeaders.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : wHeaders.c_str(),
        static_cast<DWORD>(wHeaders.size()),
        WINHTTP_NO_REQUEST_DATA,
        0,
        static_cast<DWORD>(body.size()),
        0);

    if (!sent) {
        res.error = (cancelHandle && cancelHandle->cancelled.load())
            ? QStringLiteral("Cancelled")
            : QString("WinHttpSendRequest failed: %1").arg(winErrorText(GetLastError()));
        closeAll();
        return res;
    }

    // Stream request body in 64 KB chunks so large payloads upload reliably and abort immediately
    int offset = 0;
    constexpr int kChunkSize = 65536;
    while (offset < body.size()) {
        if (cancelHandle && cancelHandle->cancelled.load()) {
            res.error = QStringLiteral("Cancelled");
            closeAll();
            return res;
        }
        const DWORD toWrite = static_cast<DWORD>(qMin(kChunkSize, body.size() - offset));
        DWORD written = 0;
        if (!WinHttpWriteData(hRequest, body.constData() + offset, toWrite, &written)) {
            res.error = (cancelHandle && cancelHandle->cancelled.load())
                ? QStringLiteral("Cancelled")
                : QString("WinHttpWriteData failed: %1").arg(winErrorText(GetLastError()));
            closeAll();
            return res;
        }
        offset += static_cast<int>(written);
        activity.touch();
    }

    if (cancelHandle && cancelHandle->cancelled.load()) {
        res.error = QStringLiteral("Cancelled");
        closeAll();
        return res;
    }

    if (!WinHttpReceiveResponse(hRequest, nullptr)) {
        res.error = (cancelHandle && cancelHandle->cancelled.load())
            ? QStringLiteral("Cancelled")
            : QString("WinHttpReceiveResponse failed: %1").arg(winErrorText(GetLastError()));
        closeAll();
        return res;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
        hRequest,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &statusCode,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);
    res.statusCode = static_cast<int>(statusCode);
    activity.touch();

    auto queryHeaderStr = [&](DWORD infoLevel, LPCWSTR customName) -> QString {
        DWORD sz = 0;
        WinHttpQueryHeaders(hRequest, infoLevel, customName, WINHTTP_NO_OUTPUT_BUFFER, &sz, WINHTTP_NO_HEADER_INDEX);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || sz == 0 || sz > 4096) {
            return {};
        }
        std::wstring buf((sz / sizeof(wchar_t)) + 1, L'\0');
        if (!WinHttpQueryHeaders(hRequest, infoLevel, customName, buf.data(), &sz, WINHTTP_NO_HEADER_INDEX)) {
            return {};
        }
        return QString::fromWCharArray(buf.c_str()).trimmed();
    };
    if (res.statusCode >= 300 && res.statusCode < 400) {
        res.location = queryHeaderStr(WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX);
    }
    if (res.statusCode == 429 || res.statusCode == 503) {
        const QString retryAfterHdr = queryHeaderStr(WINHTTP_QUERY_RETRY_AFTER, WINHTTP_HEADER_NAME_BY_INDEX);
        const QString resetHdr = queryHeaderStr(WINHTTP_QUERY_CUSTOM, L"X-RateLimit-Reset");
        res.retryAfterSec = AiLlmClient::parseRetryAfterSeconds(retryAfterHdr, resetHdr);
    }

    QByteArray outBody;
    // The status and the part of the body that has arrived are kept: a stream may already contain the whole answer.
    auto connectionLost = [&](const char *call) {
        const DWORD code = GetLastError();
        const bool cancelled = cancelHandle && cancelHandle->cancelled.load();
        res.error = cancelled ? QStringLiteral("Cancelled")
                              : QStringLiteral("%1 failed: %2").arg(QLatin1String(call), winErrorText(code));
        closeAll();
        res.transportOk = !cancelled;
        res.interrupted = !cancelled;
        res.body = outBody;
        return res;
    };
    for (;;) {
        if (cancelHandle && cancelHandle->cancelled.load()) {
            res.error = QStringLiteral("Cancelled");
            closeAll();
            return res;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
            return connectionLost("WinHttpQueryDataAvailable");
        }
        if (avail == 0) break;

        QByteArray chunk(static_cast<int>(avail), '\0');
        DWORD downloaded = 0;
        if (!WinHttpReadData(hRequest, chunk.data(), avail, &downloaded)) {
            return connectionLost("WinHttpReadData");
        }
        outBody.append(chunk.constData(), static_cast<int>(downloaded));
        activity.touch();
        if (onChunk && res.statusCode >= 200 && res.statusCode < 300 && downloaded > 0) {
            onChunk(QByteArray(chunk.constData(), static_cast<int>(downloaded)));
        }
    }

    closeAll();
    res.transportOk = true;
    res.body = outBody;
    return res;
}
#endif

} // namespace

AiLlmClient::AiLlmClient(QObject *parent)
    : QObject(parent)
{
    mRetryTimer = new QTimer(this);
    mRetryTimer->setSingleShot(true);
    connect(mRetryTimer, &QTimer::timeout, this, [this]() {
        auto req = mPendingRetryReq;
        const int nextAttempt = mPendingRetryAttempt;
        mPendingRetryReq.reset();
        if (!req || req->gen != mRequestGen) {
            return;
        }
        dispatchHttpAttempt(req, nextAttempt);
    });
    mActivityTimer = new QTimer(this);
    connect(mActivityTimer, &QTimer::timeout, this, &AiLlmClient::checkStreamActivity);
}

AiLlmClient::~AiLlmClient()
{
    abort();
}

bool AiLlmClient::isBusy() const
{
    return mBusy;
}

void AiLlmClient::abort()
{
    ++mRequestGen;
    setProperty("_aiReqGen", QVariant::fromValue(mRequestGen));
    if (mRetryTimer) {
        mRetryTimer->stop();
    }
    mPendingRetryReq.reset();
    if (mCancelHandle) {
        mCancelHandle->cancel();
        mCancelHandle.reset();
    }
    if (mActiveCliProcess) {
        QProcess *proc = mActiveCliProcess.data();
        mActiveCliProcess.clear();
        disconnect(proc, nullptr, this, nullptr);
        AiCliSubscriptionBackend::terminateProcessTree(proc);
        proc->deleteLater();
    }
    mCliVisionDir.reset();
    mActiveReq.reset();
    if (mActivityTimer) {
        mActivityTimer->stop();
    }
    mBusy = false;
}

QString AiLlmClient::providerTypeName(AiProviderType type)
{
    switch (type) {
    case AiProviderType::Ollama:          return QStringLiteral("Ollama (локально, NDA-safe)");
    case AiProviderType::LmStudioOrVllm:  return QStringLiteral("LM Studio / vLLM (локально)");
    case AiProviderType::GigaChat:        return QStringLiteral("GigaChat (Сбер, РФ)");
    case AiProviderType::YandexGpt:       return QStringLiteral("YandexGPT / AI Studio (Яндекс, РФ)");
    case AiProviderType::DeepSeek:        return QStringLiteral("DeepSeek API");
    case AiProviderType::OpenAI:          return QStringLiteral("OpenAI (GPT)");
    case AiProviderType::AnthropicClaude: return QStringLiteral("Anthropic Claude");
    case AiProviderType::GoogleGemini:    return QStringLiteral("Google Gemini");
    case AiProviderType::OpenRouter:      return QStringLiteral("OpenRouter (все модели)");
    case AiProviderType::CustomOpenAi:    return QStringLiteral("Свой OpenAI-совместимый сервер");
    case AiProviderType::ClaudeCli:       return QStringLiteral("Claude Code CLI (подписка Pro/Max)");
    case AiProviderType::CodexCli:        return QStringLiteral("OpenAI Codex CLI (подписка ChatGPT Plus/Pro)");
    case AiProviderType::GeminiCli:       return QStringLiteral("Antigravity CLI (agy · подписка Google)");
    }
    return QStringLiteral("Custom");
}

AiProviderType AiLlmClient::providerTypeFromInt(int value)
{
    if (value < 0 || value > static_cast<int>(AiProviderType::GeminiCli)) {
        return AiProviderType::Ollama;
    }
    return static_cast<AiProviderType>(value);
}

bool AiLlmClient::isCliSubscriptionProvider(AiProviderType type)
{
    return AiCliSubscriptionBackend::isCliProvider(type);
}

QString AiLlmClient::resolveCliExecutable(AiProviderType type, const QString &customPath)
{
    return AiCliSubscriptionBackend::resolveExecutable(type, customPath);
}

QString AiLlmClient::cliInstallHint(AiProviderType type)
{
    return AiCliSubscriptionBackend::cliInstallHint(type);
}

QList<AiModelInfo> AiLlmClient::defaultCliModels(AiProviderType type)
{
    return AiCliSubscriptionBackend::defaultModels(type);
}

QString AiLlmClient::reasoningEffortLabel(AiReasoningEffort effort)
{
    switch (effort) {
    case AiReasoningEffort::Auto:   return QStringLiteral("Авто");
    case AiReasoningEffort::Off:    return QStringLiteral("Выкл");
    case AiReasoningEffort::Low:    return QStringLiteral("Низкая");
    case AiReasoningEffort::Medium: return QStringLiteral("Средняя");
    case AiReasoningEffort::High:   return QStringLiteral("Высокая");
    }
    return QStringLiteral("Авто");
}

AiReasoningEffort AiLlmClient::reasoningEffortFromInt(int value)
{
    if (value < static_cast<int>(AiReasoningEffort::Auto) ||
        value > static_cast<int>(AiReasoningEffort::High)) {
        return AiReasoningEffort::Auto;
    }
    return static_cast<AiReasoningEffort>(value);
}

AiProxyConfig AiLlmClient::proxyConfig()
{
    QMutexLocker lock(&proxyConfigMutex());
    return globalProxyConfig();
}

void AiLlmClient::setProxyConfig(const AiProxyConfig &cfg)
{
    QMutexLocker lock(&proxyConfigMutex());
    globalProxyConfig() = cfg;
}

AiProxyConfig AiLlmClient::loadProxyFromSettings()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(id.settingsOrg, id.settingsApp);
    s.beginGroup("proxy");
    AiProxyConfig cfg;
    cfg.mode = qBound(static_cast<int>(AiProxyConfig::SystemAuto),
                      s.value("mode", static_cast<int>(AiProxyConfig::SystemAuto)).toInt(),
                      static_cast<int>(AiProxyConfig::CustomProxy));
    cfg.hostPort = s.value("hostPort").toString().trimmed();
    cfg.username = s.value("username").toString().trimmed();
    cfg.password = AiPrivacyShield::unprotectSecret(s.value("password").toString());
    cfg.bypassList = s.value("bypassList", QStringLiteral("localhost;127.0.0.1;<local>")).toString().trimmed();
    s.endGroup();

    const QJsonObject policy = AiHostRegistry::host()->loadEnterpriseAdminPolicy();
    const QJsonObject corpProxy = policy.value(QStringLiteral("corporate_proxy")).toObject();
    if (corpProxy.value(QStringLiteral("forced")).toBool(false) ||
        corpProxy.value(QStringLiteral("enforced")).toBool(false)) {
        const QString modeStr = corpProxy.value(QStringLiteral("mode")).toString().trimmed().toLower();
        if (modeStr == QLatin1String("direct")) {
            cfg.mode = AiProxyConfig::DirectNoProxy;
        } else if (modeStr == QLatin1String("manual") || modeStr == QLatin1String("custom")) {
            cfg.mode = AiProxyConfig::CustomProxy;
        } else {
            cfg.mode = AiProxyConfig::SystemAuto;
        }
        if (cfg.mode == AiProxyConfig::CustomProxy) {
            const QString host = corpProxy.value(QStringLiteral("host")).toString().trimmed();
            const int port = corpProxy.value(QStringLiteral("port")).toInt(0);
            if (!host.isEmpty()) {
                cfg.hostPort = (port > 0 && !host.contains(QLatin1Char(':')))
                    ? QStringLiteral("%1:%2").arg(host).arg(port)
                    : host;
            }
        }
        const QString bypass = corpProxy.value(QStringLiteral("bypass")).toString().trimmed();
        if (!bypass.isEmpty()) {
            cfg.bypassList = bypass;
        }
    }

    setProxyConfig(cfg);
    return cfg;
}

void AiLlmClient::saveProxyToSettings(const AiProxyConfig &cfg)
{
    setProxyConfig(cfg);
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    QSettings s(id.settingsOrg, id.settingsApp);
    s.beginGroup("proxy");
    s.setValue("mode", cfg.mode);
    s.setValue("hostPort", cfg.hostPort.trimmed());
    s.setValue("username", cfg.username.trimmed());
    s.setValue("password", AiPrivacyShield::protectSecret(cfg.password));
    s.setValue("bypassList", cfg.bypassList.trimmed());
    s.endGroup();
}

bool AiLlmClient::isUnsupportedReasoningError(const QString &errorText)
{
    const QString low = errorText.toLower();
    // "Invalid `signature` in `thinking` block" is about the history, not about the effort setting.
    if (low.contains("signature")) return false;
    const bool mentionsParam =
        low.contains("output_config") ||
        low.contains("`thinking`") ||
        low.contains("thinking.type") ||
        low.contains("reasoning_effort") ||
        low.contains("enable_thinking") ||
        low.contains("thinking_budget") ||
        low.contains("chat_template_kwargs") ||
        low.contains("budget_tokens") ||
        low.contains("\"reasoning\"") ||
        low.contains("'reasoning'") ||
        low.contains("\"thinking\"") ||
        low.contains("'thinking'") ||
        low.contains("\"think\"") ||
        low.contains("'think'") ||
        low.contains("reasoning effort") ||
        low.contains("thinking mode") ||
        low.contains("extended thinking");
    if (!mentionsParam) return false;

    return low.contains("unsupported") ||
           low.contains("unknown") ||
           low.contains("unrecognized") ||
           low.contains("invalid") ||
           low.contains("not supported") ||
           low.contains("not permitted") ||
           low.contains("cannot be disabled") ||
           low.contains("does not support") ||
           low.contains("extra_forbidden") ||
           low.contains("http 400") ||
           low.contains("http 422") ||
           low.contains("ошибка api");
}

QString AiLlmClient::incompleteReasonFromFinish(const QString &finishReason)
{
    const QString r = finishReason.trimmed().toLower();
    static const QHash<QString, QString> known{
        {"length", "max_tokens"}, {"max_tokens", "max_tokens"}, {"max_output_tokens", "max_tokens"},
        {"model_context_window_exceeded", "context_window"}, {"model_length", "context_window"},
        {"content_filter", "content_filter"}, {"blacklist", "content_filter"}, {"sensitive", "content_filter"},
        {"safety", "content_filter"}, {"recitation", "content_filter"}, {"prohibited_content", "content_filter"},
        {"refusal", "refusal"},
        {"error", "interrupted"}, {"abort", "interrupted"}, {"cancelled", "interrupted"}, {"network_error", "interrupted"},
        {"insufficient_system_resource", "interrupted"}, {"server_timeout", "interrupted"}, {"pause_turn", "interrupted"},
        {"stream_interrupted", "stream_interrupted"}};
    const auto it = known.constFind(r);
    if (it != known.cend()) return it.value();
    // Servers name a normal end in many ways (stop, end_turn, eos_token, eos, ...), so an unfamiliar word alone does
    // not make an answer partial. It does when the word itself names a limit, a filter or a failure.
    static const QRegularExpression abnormal(QStringLiteral(
        "length|limit|max_|exceed|truncat|filter|safety|block|moderat|error|fail|timeout|abort|cancel|interrupt"));
    return r.contains(abnormal) ? r : QString();
}

QString AiLlmClient::localized(const QString &russian, const QString &english)
{
    return AiHostRegistry::host()->activeLocaleLanguage().startsWith(QLatin1String("en"), Qt::CaseInsensitive) ? english : russian;
}

QString AiLlmClient::capabilityNotice(const QString &id)
{
    if (id == QLatin1String("native_tools")) {
        return localized(QStringLiteral("Модель или сервер не поддерживает вызов инструментов. Инструменты описаны в тексте запроса, "
                                        "вызовы читаются из ответа. Запись файлов подтверждается как обычно."),
                         QStringLiteral("The model or the server does not support tool calls. Tools are described in the prompt and calls are "
                                        "read from the answer. File changes are confirmed as usual."));
    }
    if (id == QLatin1String("images")) {
        return localized(QStringLiteral("Модель не принимает изображения. Работа продолжается по тексту документов и OCR."),
                         QStringLiteral("The model does not accept images. The work continues with the document text and OCR."));
    }
    if (id == QLatin1String("system_role")) {
        return localized(QStringLiteral("Модель не принимает системные инструкции, они переданы в первом сообщении."),
                         QStringLiteral("The model does not accept a system message, so the instructions go into the first message."));
    }
    if (id == QLatin1String("reasoning") || id == QLatin1String("reasoning_off")) {
        return localized(QStringLiteral("Модель не принимает выбранный уровень рассуждений, используется её собственный."),
                         QStringLiteral("The model does not accept the chosen reasoning level, so its own is used."));
    }
    if (id == QLatin1String("output_limit")) {
        return localized(QStringLiteral("Сервер не принимает такой большой лимит ответа, он уменьшен."),
                         QStringLiteral("The server does not accept such a large answer limit, so it was reduced."));
    }
    return QString();
}

QString AiLlmClient::incompleteAnswerNote(const QString &reason)
{
    if (reason.isEmpty()) return QString();
    auto text = [](const char *ru, const char *en) { return localized(QString::fromUtf8(ru), QString::fromUtf8(en)); };
    QString cause;
    if (reason == QLatin1String("max_tokens")) {
        cause = text("достигнут лимит длины ответа. Увеличьте лимит ответа в настройках модели или попросите продолжить",
                     "the output limit was reached. Raise the answer limit in the model settings or ask to continue");
    } else if (reason == QLatin1String("context_window")) {
        cause = text("заполнено контекстное окно модели. Начните новый чат или выберите модель с большим окном",
                     "the context window of the model is full. Start a new chat or choose a model with a larger window");
    } else if (reason == QLatin1String("content_filter")) {
        cause = text("провайдер остановил ответ фильтром содержимого", "the provider stopped the answer with a content filter");
    } else if (reason == QLatin1String("refusal")) {
        cause = text("модель отказалась продолжать", "the model declined to continue");
    } else if (reason == QLatin1String("stream_interrupted")) {
        cause = text("поток закрылся без признака завершения", "the stream closed without an end mark");
    } else if (reason == QLatin1String("interrupted")) {
        cause = text("провайдер прервал генерацию. Повторите запрос", "the provider interrupted the generation. Repeat the request");
    } else {
        cause = text("причина остановки по данным провайдера: ", "stop reason reported by the provider: ") + reason.left(60);
    }
    return text("Ответ неполный: ", "The answer is incomplete: ") + cause + QLatin1Char('.');
}

void AiLlmClient::applyFinishReason(AiLlmResponse &res, const QString &reason, const QString &verbatimText, bool lastCallIncomplete)
{
    res.transport.finishReason = reason;
    res.incompleteReason = incompleteReasonFromFinish(reason);
    if (res.incompleteReason != QLatin1String("max_tokens") && res.incompleteReason != QLatin1String("context_window")) return;
    res.truncatedByMaxTokens = true;
    res.transport.truncatedByMaxTokens = true;
    if (res.toolCalls.isEmpty()) {
        if (!verbatimText.trimmed().isEmpty()) res.verbatimContent = verbatimText;
        return;
    }
    // Consumers show the model only the beginning of rawArgumentsSnippet, so the advice goes first.
    AiToolCall &call = res.toolCalls.last();
    if (!call.argumentsParseFailed && !lastCallIncomplete && !call.arguments.isEmpty()) return;
    if (!call.argumentsParseFailed) {
        call.rawArgumentsSnippet = QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Compact)).left(240);
    }
    call.argumentsParseFailed = true;
    call.arguments = {};
    call.truncatedByMaxTokens = true;
    call.recoveryHint = QStringLiteral(
        "Ответ упёрся в лимит max_tokens, аргументы вызова %1 пришли не полностью. Раздели операцию на 2 вызова, "
        "сожми повторы циклом в cad_script или передай часть работы через delegate_engineering_task.").arg(call.name);
    call.rawArgumentsSnippet = QStringLiteral(
        "ОБРЕЗАНО max_tokens: раздели на 2 вызова, сожми cad_script циклом или вызови delegate_engineering_task. Начало: ")
        + call.rawArgumentsSnippet;
}

AiModelCapabilities AiLlmClient::capabilities(const AiProviderProfile &profile)
{
    QMap<QString, int> known;
    {
        LearnedLimits &limits = learnedLimits();
        QMutexLocker lock(&limits.mutex);
        known = limits.byModel.value(learnedLimitsKey(profile));
    }
    AiModelCapabilities c;
    c.nativeTools = !known.contains(QStringLiteral("native_tools"));
    c.systemRole = !known.contains(QStringLiteral("system_role"));
    c.images = profile.supportsVision && profile.provider != AiProviderType::GigaChat && !known.contains(QStringLiteral("images"));
    if (profile.contextWindowTokens > 0) {
        c.contextWindowTokens = profile.contextWindowTokens;
        c.contextWindowSource = QStringLiteral("user");
    } else if (profile.discoveredContextWindowTokens > 0) {
        c.contextWindowTokens = profile.discoveredContextWindowTokens;
        c.contextWindowSource = QStringLiteral("server");
    } else {
        c.contextWindowTokens = guessModelContextWindow(profile.model, profile.provider);
        c.contextWindowSource = QStringLiteral("guess");
    }
    // The server has refused a longer request, whatever the settings say.
    const int learned = known.value(QStringLiteral("context_window"));
    if (learned > 0 && (learned < c.contextWindowTokens || c.contextWindowSource == QLatin1String("guess"))) {
        c.contextWindowTokens = learned;
        c.contextWindowSource = QStringLiteral("learned");
    }
    known.remove(QStringLiteral("context_window"));
    c.adjustments = known.keys();
    return c;
}

QStringList AiLlmClient::learnedParameterLimits(const AiProviderProfile &profile)
{
    LearnedLimits &limits = learnedLimits();
    QMutexLocker lock(&limits.mutex);
    return limits.byModel.value(learnedLimitsKey(profile)).keys();
}

void AiLlmClient::resetLearnedParameterLimits()
{
    LearnedLimits &limits = learnedLimits();
    QMutexLocker lock(&limits.mutex);
    limits.byModel.clear();
    limits.rejectedThinking.clear();
}

bool AiLlmClient::looksLikePrematureToolDrop(const QString &assistantText)
{
    const QString trimmed = assistantText.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 700) {
        return false;
    }

    const QString tail = trimmed.right(200);
    if (tail.contains(QLatin1Char('?'))) {
        return false;
    }

    static const QRegularExpression kHeadingRe(
        QStringLiteral("^#{1,3}\\s"),
        QRegularExpression::MultilineOption);
    if (kHeadingRe.match(trimmed).hasMatch() || trimmed.contains(QStringLiteral("\n|"))) {
        return false;
    }

    static const QRegularExpression kListLineRe(QStringLiteral("^\\s*([-*•]|\\d+[.)])\\s+"));
    const QStringList lines = trimmed.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    int listLines = 0;
    QString lastNonEmptyLine;
    for (const QString &ln : lines) {
        const QString t = ln.trimmed();
        if (t.isEmpty()) continue;
        if (kListLineRe.match(t).hasMatch()) ++listLines;
        lastNonEmptyLine = t;
    }
    if (listLines >= 3 || lastNonEmptyLine.isEmpty()) {
        return false;
    }

    static const QRegularExpression kSentenceSplitRe(QStringLiteral("[.!?]+\\s+"));
    const QStringList sentences = lastNonEmptyLine.split(kSentenceSplitRe, Qt::SkipEmptyParts);
    QString lastSentence = sentences.isEmpty() ? lastNonEmptyLine : sentences.last().trimmed();
    while (!lastSentence.isEmpty()) {
        const QChar ch = lastSentence.back();
        if (ch == QLatin1Char('.') || ch == QChar(0x2026) || ch == QLatin1Char(':') || ch.isSpace()) {
            lastSentence.chop(1);
        } else {
            break;
        }
    }
    if (lastSentence.isEmpty()) {
        return false;
    }

    static const QRegularExpression::PatternOptions kRxOpts =
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;
    static const QRegularExpression kDoneRe(
        QStringLiteral("\\b(готово|готов[аоы]?|выполнено|завершено|сформирован[аоы]?|создан[аоы]?|сохран[её]н[аоы]?|итог|резюме|done|completed|finished|saved)\\b"),
        kRxOpts);
    if (kDoneRe.match(lastSentence).hasMatch()) {
        return false;
    }

    static const QRegularExpression kActionPromiseRe(
        QStringLiteral("\\b(формирую|создаю|запускаю|выполняю|собираю|генерирую|строю|проверяю|исправляю|пересобираю|обновляю|сохраняю|экспортирую|подготавливаю|приступаю\\s+к|перехожу\\s+к|начинаю\\s+(формировать|создавать|собирать|строить|генерировать)|сейчас\\s+(сформирую|создам|запущу|выполню|соберу|построю|исправлю|сохраню|проверю|сгенерирую|экспортирую)|generating|creating|building|running|executing|exporting|saving|fixing|now\\s+(i\\s+will|i'll|let\\s+me)\\s+(generate|create|build|run|execute|export|save|fix|call))\\b"),
        kRxOpts);
    return kActionPromiseRe.match(lastSentence).hasMatch();
}

bool AiLlmClient::looksLikeSuccessClaim(const QString &assistantText)
{
    const QString trimmed = assistantText.trimmed();
    if (trimmed.isEmpty()) {
        return false;
    }

    static const QRegularExpression::PatternOptions kRxOpts =
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption;

    // Exclude explicit refusal / failure / partial / stale disclosures
    static const QRegularExpression kNegationRe(
        QStringLiteral("\\b(не\\s+удалось|ошибк[аиуе]|не\\s+выполнен[аоы]?|не\\s+смог(ла)?|сбой|частичн(о|ый|ая)|устарел[аои]?|failed|cannot|unable\\s+to|error)\\b"),
        kRxOpts);
    const QString tail = trimmed.right(320);
    if (kNegationRe.match(tail).hasMatch()) {
        return false;
    }

    static const QRegularExpression kClaimRe(
        QStringLiteral("\\b(готово|выполнено|завершено|всё\\s+готово|задача\\s+выполнена|"
                       "успешно\\s+(создан[аоы]?|обновл[её]н[аоы]?|сформирован[аоы]?|выполнен[аоы]?|исправлен[аоы]?|сохран[её]н[аоы]?)|"
                       "successfully\\s+(completed|created|updated|saved)|all\\s+done|task\\s+completed)\\b"),
        kRxOpts);
    return kClaimRe.match(trimmed).hasMatch();
}

void AiLlmClient::setChatTransportOverride(ChatTransportOverrideFn overrideFn)
{
    mChatTransportOverride = std::move(overrideFn);
}

bool AiLlmClient::isTransientHttpError(int statusCode, const QByteArray &body)
{
    if (statusCode == 408 || statusCode == 500 || statusCode == 502 || statusCode == 503 || statusCode == 504 || statusCode == 529) {
        return true;
    }
    if (statusCode != 429) {
        return false;
    }
    const QString low = QString::fromUtf8(body).toLower();
    // Gemini uses one sentence for all quotas; the kind is in quotaId ("...PerMinutePerProject...", "...PerDay...").
    if (low.contains(QStringLiteral("perday"))) return false;
    if (low.contains(QStringLiteral("perminute"))) return true;
    // Do NOT waste time retrying permanent billing / daily-cap exhaustion
    if (low.contains(QStringLiteral("insufficient_quota")) ||
        low.contains(QStringLiteral("insufficient balance")) ||
        low.contains(QStringLiteral("credit balance is too low")) ||
        low.contains(QStringLiteral("free-models-per-day")) ||
        low.contains(QStringLiteral("daily limit")) ||
        low.contains(QStringLiteral("exceeded your current quota"))) {
        return false;
    }
    return true;
}

int AiLlmClient::parseRetryAfterSeconds(const QString &retryAfterHeader,
                                        const QString &rateLimitResetHeader,
                                        qint64 nowEpochSecs)
{
    const qint64 nowSec = (nowEpochSecs >= 0) ? nowEpochSecs : QDateTime::currentSecsSinceEpoch();

    const QString ra = retryAfterHeader.trimmed();
    if (!ra.isEmpty()) {
        bool okInt = false;
        const int secs = ra.toInt(&okInt);
        if (okInt && secs >= 0) {
            return secs;
        }
        QDateTime dt = QDateTime::fromString(ra, Qt::RFC2822Date);
        if (!dt.isValid()) {
            dt = QLocale::c().toDateTime(ra, QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
            if (dt.isValid()) dt.setTimeZone(QTimeZone::utc());
        }
        if (dt.isValid()) {
            const qint64 delta = dt.toSecsSinceEpoch() - nowSec;
            if (delta > 0) return static_cast<int>(qMin<qint64>(delta, 3600));
            return 0;
        }
    }

    const QString rst = rateLimitResetHeader.trimmed();
    if (!rst.isEmpty()) {
        bool okNum = false;
        const qint64 val = rst.toLongLong(&okNum);
        if (okNum && val > 0) {
            if (val <= 120) {
                return static_cast<int>(val);
            }
            const qint64 resetSec = (val > 1000000000000LL) ? ((val + 999) / 1000) : val;
            const qint64 delta = resetSec - nowSec;
            if (delta > 0 && delta <= 120) {
                return static_cast<int>(delta);
            }
        }
    }
    return -1;
}

int AiLlmClient::computeRetryDelayMs(int attemptIndex,
                                     int statusCode,
                                     int retryAfterSec,
                                     const QByteArray &body)
{
    const int idx = qMax(0, attemptIndex);
    int baseMs = 1500;
    if (statusCode == 429) {
        static constexpr int k429Delays[] = { 2500, 6000, 14000 };
        baseMs = (idx < 3) ? k429Delays[idx] : 15000;
        const QString low = QString::fromUtf8(body).toLower();
        if (low.contains(QStringLiteral("upstream_provider_shared_pool"))) {
            // Shared free upstream pools fluctuate quickly — keep wait reasonable
            static constexpr int kPoolDelays[] = { 3000, 7000, 12000 };
            baseMs = (idx < 3) ? kPoolDelays[idx] : 12000;
        }
    } else {
        static constexpr int k5xxDelays[] = { 1500, 4000, 9000 };
        baseMs = (idx < 3) ? k5xxDelays[idx] : 10000;
    }

    if (retryAfterSec <= 0) {
        // Gemini puts the wait into the body (RetryInfo): "retryDelay": "34s".
        static const QRegularExpression delay(QStringLiteral("\"retryDelay\"\\s*:\\s*\"(\\d{1,5})(?:\\.\\d+)?s\""));
        const QRegularExpressionMatch m = delay.match(QString::fromUtf8(body));
        if (m.hasMatch()) retryAfterSec = m.captured(1).toInt() + 1;
    }
    if (retryAfterSec > 0) {
        // Limits per minute ask for up to a minute; an earlier retry is refused again.
        return qMax(baseMs, qMin(retryAfterSec, 65) * 1000);
    }
    return baseMs;
}

QString AiLlmClient::adviceForError(const QString &error)
{
    static const QRegularExpression kHttp(QStringLiteral("\\bHTTP (\\d{3})\\b"));
    const QRegularExpressionMatch m = kHttp.match(error);
    const int status = m.hasMatch() ? m.captured(1).toInt() : 0;
    if (status == 401) {
        return localized(QStringLiteral("Сервер не принял ключ API. Проверьте ключ и адрес в профиле: «Настройки → Модели»."),
                         QStringLiteral("The server did not accept the API key. Check the key and the address of the profile: Settings, Models."));
    }
    if (status == 402) {
        return localized(QStringLiteral("На счёте сервиса нет средств. Пополните баланс или выберите другой профиль: «Настройки → Модели»."),
                         QStringLiteral("The account of the service is empty. Top it up or choose another profile: Settings, Models."));
    }
    if (status == 403) {
        return localized(QStringLiteral("Сервер запретил доступ. Проверьте в кабинете сервиса права ключа и доступ к этой модели, профиль: «Настройки → Модели»."),
                         QStringLiteral("The server denied access. Check the rights of the key and the access to this model, profile: Settings, Models."));
    }
    if (status == 404) {
        return localized(QStringLiteral("Сервер не нашёл эту модель или адрес. Выберите модель из списка и проверьте адрес: «Настройки → Модели»."),
                         QStringLiteral("The server did not find this model or address. Choose the model from the list and check the address: Settings, Models."));
    }
    if (status == 429) {
        return localized(QStringLiteral("Превышен лимит запросов. Подождите минуту и повторите или выберите другой профиль: «Настройки → Модели»."),
                         QStringLiteral("The request limit is exceeded. Wait a minute and repeat, or choose another profile: Settings, Models."));
    }
    if (status >= 500) {
        return localized(QStringLiteral("Сервер модели временно не работает. Повторите позже или выберите другой профиль: «Настройки → Модели»."),
                         QStringLiteral("The model server does not work at the moment. Repeat later or choose another profile: Settings, Models."));
    }
    if (status == 0 && error.startsWith(QStringLiteral("Сетевая ошибка"))) {
        return localized(QStringLiteral("Проверьте, что сервер модели запущен, есть сеть и в профиле верный адрес: «Настройки → Модели». Затем отправьте вопрос ещё раз."),
                         QStringLiteral("Check that the model server is running, the network works and the address of the profile is right: Settings, Models. Then send the question again."));
    }
    return QString();
}

QString AiLlmClient::formatHttpErrorForUser(int statusCode,
                                            const QByteArray &body,
                                            const QString &prefix)
{
    const QString head = prefix.trimmed().isEmpty()
        ? QStringLiteral("HTTP %1").arg(statusCode)
        : QStringLiteral("%1 HTTP %2").arg(prefix.trimmed()).arg(statusCode);

    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        const QJsonObject root = doc.object();
        const QJsonObject errObj = root.value("error").toObject();
        const QString errMsg = errObj.value("message").toString().trimmed();
        const QJsonObject meta = errObj.value("metadata").toObject();
        const QString provName = meta.value("provider_name").toString().trimmed();
        const QString limitSource = meta.value("limit_source").toString().trimmed();
        QString rawMeta = meta.value("raw").toString().trimmed();
        if (rawMeta.startsWith('{')) {
            const QJsonDocument innerDoc = QJsonDocument::fromJson(rawMeta.toUtf8());
            if (innerDoc.isObject()) {
                const QString innerMsg = innerDoc.object().value("error").toObject().value("message").toString().trimmed();
                if (!innerMsg.isEmpty()) rawMeta = innerMsg;
            }
        }

        if (!rawMeta.isEmpty() || !errMsg.isEmpty()) {
            QString detail = !rawMeta.isEmpty() ? rawMeta : errMsg;
            if (!errMsg.isEmpty() && !rawMeta.isEmpty() &&
                errMsg.compare(QStringLiteral("Provider returned error"), Qt::CaseInsensitive) != 0 &&
                !detail.contains(errMsg, Qt::CaseInsensitive)) {
                detail = errMsg + QStringLiteral(" — ") + detail;
            }
            QString qualifier;
            if (!provName.isEmpty()) qualifier = provName;
            if (limitSource == QLatin1String("upstream_provider_shared_pool")) {
                if (!qualifier.isEmpty()) qualifier += QStringLiteral(", ");
                qualifier += QStringLiteral("общий бесплатный пул перегружен");
            }
            QString formatted = qualifier.isEmpty()
                ? QStringLiteral("%1:\n%2").arg(head, detail.left(700))
                : QStringLiteral("%1 (%2):\n%3").arg(head, qualifier, detail.left(700));
            if (statusCode == 429 && limitSource == QLatin1String("upstream_provider_shared_pool")) {
                formatted += QStringLiteral("\nСовет: бесплатный пул этой модели временно занят на стороне провайдера — повторите позже, выберите другую модель или используйте платный/свой API-ключ.");
            }
            return formatted;
        }
    }

    return QStringLiteral("%1:\n%2")
        .arg(head, QString::fromUtf8(body.left(700)));
}

bool AiLlmClient::guessModelSupportsVision(const QString &modelId, AiProviderType provider)
{
    if (isCliSubscriptionProvider(provider)) {
        // The CLI receives images as files; only the Codex Spark models are text-only.
        return !modelId.contains(QLatin1String("spark"), Qt::CaseInsensitive);
    }
    const QString m = modelId.trimmed().toLower();
    if (m.isEmpty()) {
        return provider == AiProviderType::AnthropicClaude ||
               provider == AiProviderType::GoogleGemini ||
               provider == AiProviderType::OpenAI ||
               provider == AiProviderType::OpenRouter;
    }
    static const QRegularExpression visionRe(QStringLiteral(
        "deepseek-flash|(?:^|/)o[34](?:$|-(?!mini$|mini-))|(?:^|/)o4-mini|qwen3\\.[5-9](?!.*coder)|kimi-k(?:2\\.[5-9]|3)|gpt-[56]|gemma-?[34]|claude-[^i2]"));
    static const QRegularExpression smallGemma3(QStringLiteral("gemma-?3[:-](?:270m|1b)"));
    if (m.contains(visionRe)) return !m.contains(smallGemma3);
    // Explicit text-only families
    if (m.contains("deepseek-chat") || m.contains("deepseek-reasoner") ||
        m.contains("deepseek-r1") || m.contains("deepseek-v3") || m.contains("deepseek/deepseek-v3") ||
        m.contains("deepseek/deepseek-r1") || m.contains("yandexgpt") || m.contains("codestral") ||
        m.contains("devstral") || m.contains("qwen3-coder")) {
        return false;
    }
    // Explicit multimodal / vision families
    if (m.contains("vision") || m.contains("-vl") || m.contains("vl:") || m.contains("llava") ||
        m.contains("pixtral") || m.contains("minicpm-v") || m.contains("internvl") ||
        m.contains("claude-3") || m.contains("claude-4") || m.contains("claude-sonnet") ||
        m.contains("claude-opus") || m.contains("claude-haiku") || m.contains("claude-fable") ||
        m.contains("gpt-4o") || m.contains("gpt-4.1") || m.contains("gpt-4.5") || m.contains("gpt-5") ||
        m.contains("openai/o3") || m.contains("openai/o4") || m == "o3" || m == "o4-mini" ||
        m.contains("gemini") || m.contains("gemma-3") || m.contains("gemma3") ||
        m.contains("llama-4") || m.contains("grok-4") || m.contains("grok-2-vision") ||
        m.contains("gigachat-2-max") || m.contains("gigachat-2-pro") ||
        m.contains("gigachat-3") || m.contains("gigachat-4") ||
        m.contains("kimi-k2.5") || m.contains("glm-4.5v") || m.contains("glm-4.6v") ||
        m.contains("qwen-vl") || m.contains("qwen2.5-vl") || m.contains("qwen3-vl") ||
        m.contains("mistral-small-3.1") || m.contains("mistral-medium-3")) {
        return true;
    }
    if (provider == AiProviderType::AnthropicClaude || provider == AiProviderType::GoogleGemini) {
        return true;
    }
    return false;
}

int AiLlmClient::guessModelContextWindow(const QString &modelId, AiProviderType provider)
{
    const QString m = modelId.trimmed().toLower();
    auto has = [&m](const char *pattern) {
        return m.contains(QRegularExpression(QStringLiteral("(?:^|[^a-z0-9.])(?:%1)").arg(QString::fromLatin1(pattern))));
    };

    // Ollama ignores the size of the model: without its own setting it opens 4096 tokens (docs.ollama.com/context-length)
    // and silently drops the beginning of a longer request.
    if (provider == AiProviderType::Ollama && !m.endsWith(QLatin1String("cloud"))) return 4096;

    // The name often states the window: phi-3-mini-4k-instruct, moonshot-v1-128k, claude-sonnet-4-6-1m.
    static const QRegularExpression sizeRe(QStringLiteral("[-_:.](\\d{1,4})(k|m)(?:$|[-_:.\\[\\]])"));
    const QRegularExpressionMatch size = sizeRe.match(m);
    if (size.hasMatch()) {
        const int n = size.captured(1).toInt();
        if (size.captured(2) == QLatin1String("k") && n >= 4) return n * 1000;
        if (size.captured(2) == QLatin1String("m") && n >= 1 && n <= 10) return n * 1000000;
    }

    // Older open models with a small window; vendors kept the family name for larger successors.
    if (has("solar-(?!pro)|llama-?2(?![.\\d])|vicuna")) return 4096;
    if (has("gemma-?2(?![.\\d])|llama-?3(?![.\\d])(?!-[1-9]-)|gpt-4(?:-0\\d{3})?$|openchat")) return 8192;
    if (has("gpt-3\\.5|phi-?4|deepseek-coder-(?!v2)")) return 16000;
    if (has("mistral-7b|mixtral|qwen-?2(?!\\.5)|qwen1\\.5|codestral|yandexgpt|gigachat(?!-?[234])")) return 32000;

    if (has("gemini-|gpt-4\\.1|llama-4-scout|qwen-plus|qwen3\\.[5-9]|kimi-k3")) return 1000000;
    if (has("deepseek-(?:v4|v3\\.[12])") || (m.contains("deepseek") && m.contains("flash"))) return 1000000;
    if (has("(?:sol|terra)(?:$|[^a-z0-9])")) return 500000;
    if (has("gpt-[5-9]|astra")) return 400000;
    if (has("claude|o[34](?:$|-)|grok-4|kimi-k2|qwen3-max|glm-(?:4\\.[67]|5)")) return 200000;
    if (has("deepseek|gpt-4o|gpt-4-turbo|mistral-(?:large|small|medium)|gigachat-|glm-4|llama-3\\.[13]|qwen3|qwen2\\.5")) return 128000;

    switch (provider) {
    case AiProviderType::GoogleGemini:
    case AiProviderType::GeminiCli:
        return 1000000;
    case AiProviderType::AnthropicClaude:
    case AiProviderType::ClaudeCli:
        return 200000;
    case AiProviderType::CodexCli:
        return 400000;
    case AiProviderType::YandexGpt:
    case AiProviderType::Ollama:
    case AiProviderType::LmStudioOrVllm:
        return 32768;
    default:
        return 128000;
    }
}

QString AiLlmClient::replacementForRetiredModel(const AiProviderProfile &profile)
{
    const QString url = profile.baseUrl.toLower();
    const QString m = profile.model.trimmed().toLower();
    auto starts = [&m](std::initializer_list<const char *> prefixes) {
        for (const char *p : prefixes) {
            if (m.startsWith(QLatin1String(p))) return true;
        }
        return false;
    };
    if (profile.provider == AiProviderType::DeepSeek || url.contains("deepseek.com")) {
        return starts({"deepseek-chat", "deepseek-reasoner"}) ? QStringLiteral("deepseek-flash") : QString();
    }
    if (profile.provider == AiProviderType::AnthropicClaude) {
        if (starts({"claude-sonnet-4-5", "claude-sonnet-4-2", "claude-3-7-sonnet", "claude-3-5-sonnet"})) return QStringLiteral("claude-sonnet-5-6");
        if (starts({"claude-opus-4-1", "claude-opus-4-2", "claude-3-opus"})) return QStringLiteral("claude-opus-5-6");
        if (starts({"claude-3-5-haiku", "claude-3-haiku"})) return QStringLiteral("claude-haiku-4-5-20251001");
        return QString();
    }
    if (profile.provider == AiProviderType::OpenAI) {
        return m == QLatin1String("gpt-5") || starts({"gpt-5-2025", "o3-2025"}) || m == QLatin1String("o3")
            ? QStringLiteral("gpt-6.2-sol") : QString();
    }
    if (url.contains("moonshot.") || url.contains("kimi.")) {
        return starts({"kimi-k2.5", "kimi-k2-", "moonshot-v1", "kimi-latest"}) ? QStringLiteral("kimi-k3") : QString();
    }
    if (profile.provider == AiProviderType::GoogleGemini && starts({"gemini-2.0-flash"})) return QStringLiteral("gemini-3.6-flash");
    return QString();
}

int AiLlmClient::effectiveContextWindow(const AiProviderProfile &profile)
{
    return capabilities(profile).contextWindowTokens;
}

QList<AiProviderProfile> AiLlmClient::builtInPresets()
{
    return {
        AiProviderProfile{
            "openrouter", "OpenRouter (Claude / GPT / Gemini / DeepSeek)", AiProviderType::OpenRouter,
            "https://openrouter.ai/api/v1", "", "anthropic/claude-sonnet-5.6", "", false, -1.0, true
        },
        AiProviderProfile{
            "ollama_local", "Ollama (локально · Qwen 3)", AiProviderType::Ollama,
            "http://localhost:11434/v1", "", "qwen3:14b", "", false, -1.0, false
        },
        AiProviderProfile{
            "vllm_local", "vLLM / LM Studio (корпоративный сервер)", AiProviderType::LmStudioOrVllm,
            "http://localhost:1234/v1", "", "qwen3-32b", "", false, -1.0, false
        },
        AiProviderProfile{
            "gigachat", "GigaChat 2 Max (Сбер, РФ)", AiProviderType::GigaChat,
            "https://gigachat.devices.sberbank.ru/api/v1", "", "GigaChat-2-Max", "GIGACHAT_API_PERS", true, -1.0, false
        },
        AiProviderProfile{
            "yandexgpt", "YandexGPT / AI Studio (Яндекс, РФ)", AiProviderType::YandexGpt,
            "https://llm.api.cloud.yandex.net/v1", "", "yandexgpt/latest", "", false, -1.0, false
        },
        AiProviderProfile{
            "deepseek", "DeepSeek API", AiProviderType::DeepSeek,
            "https://api.deepseek.com/v1", "", "deepseek-flash", "", false, -1.0, true
        },
        AiProviderProfile{
            "openai", "OpenAI (GPT-6)", AiProviderType::OpenAI,
            "https://api.openai.com/v1", "", "gpt-6.2-sol", "", false, -1.0, true
        },
        AiProviderProfile{
            "claude", "Anthropic Claude", AiProviderType::AnthropicClaude,
            "https://api.anthropic.com/v1", "", "claude-sonnet-5-6", "", false, -1.0, true
        },
        AiProviderProfile{
            "gemini", "Google Gemini", AiProviderType::GoogleGemini,
            "https://generativelanguage.googleapis.com/v1beta/openai", "", "gemini-3.8-flash", "", false, -1.0, true
        },
        AiProviderProfile{
            "custom", "Свой OpenAI-совместимый шлюз", AiProviderType::CustomOpenAi,
            "http://localhost:8000/v1", "", "model-name", "", false, -1.0, false
        },
        AiProviderProfile{
            "qwen_china", "Qwen / Alibaba Cloud (Китай, прямой)", AiProviderType::CustomOpenAi,
            "https://dashscope.aliyuncs.com/compatible-mode/v1", "", "qwen-plus", "", false, -1.0, false
        },
        AiProviderProfile{
            "zhipu_glm", "Zhipu GLM (Китай, прямой · bigmodel.cn)", AiProviderType::CustomOpenAi,
            "https://open.bigmodel.cn/api/paas/v4", "", "glm-4.7", "", false, -1.0, false
        },
        AiProviderProfile{
            "moonshot_kimi", "Moonshot Kimi (Китай, прямой)", AiProviderType::CustomOpenAi,
            "https://api.moonshot.cn/v1", "", "kimi-k3", "", false, -1.0, true
        },
        AiProviderProfile{
            "claude_cli", "Claude Code CLI (подписка Pro/Max)", AiProviderType::ClaudeCli,
            "", "", "auto", "", false, -1.0, true
        },
        AiProviderProfile{
            "codex_cli", "OpenAI Codex CLI (подписка ChatGPT Plus/Pro)", AiProviderType::CodexCli,
            "", "", "auto", "", false, -1.0, true
        },
        AiProviderProfile{
            "gemini_cli", "Antigravity CLI (agy · подписка Google)", AiProviderType::GeminiCli,
            "", "", "auto", "", false, -1.0, true
        }
    };
}

void AiLlmClient::sendHttpAsync(const QString &method,
                                const QString &url,
                                const QList<QPair<QString, QString>> &headers,
                                const QByteArray &body,
                                bool ignoreSslErrors,
                                HttpCallback callback,
                                ChunkCallback onChunk,
                                int maxRetries,
                                BodyBuilder bodyBuilder,
                                StreamFlushCallback onStreamEnd,
                                std::shared_ptr<ParameterAdaptation> adaptation,
                                std::shared_ptr<StreamProgress> progress)
{
    ++mRequestGen;
    setProperty("_aiReqGen", QVariant::fromValue(mRequestGen));
    if (mRetryTimer) {
        mRetryTimer->stop();
    }
    mPendingRetryReq.reset();
    if (mCancelHandle) {
        mCancelHandle->cancel();
        mCancelHandle.reset();
    }

    auto req = std::make_shared<PendingHttpRequest>();
    req->gen = mRequestGen;
    req->method = method;
    req->url = url;
    req->headers = headers;
    req->body = body;
    req->bodyBuilder = std::move(bodyBuilder);
    req->ignoreSslErrors = ignoreSslErrors;
    req->maxRetries = qBound(0, maxRetries, 5);
    req->callback = std::move(callback);
    req->onChunk = std::move(onChunk);
    req->onStreamEnd = std::move(onStreamEnd);
    req->adaptation = std::move(adaptation);
    req->progress = progress ? std::move(progress) : std::make_shared<StreamProgress>();

    dispatchHttpAttempt(req, 0);
}

void AiLlmClient::dispatchHttpAttempt(const std::shared_ptr<PendingHttpRequest> &req, int attempt)
{
    if (!req || req->gen != mRequestGen) {
        return;
    }

    auto cancel = std::make_shared<CancelHandle>();
    mCancelHandle = cancel;
    mBusy = true;
    if (req->adaptation) {
        ++req->adaptation->httpAttempts;
    }
    req->progress->restart();
    mActiveReq = req;
    mActivityTimer->start(static_cast<int>(qBound(
        qint64(20), qMin<qint64>(req->progress->waitLimitMs, req->progress->idleLimitMs) / 4, qint64(1000))));

#ifdef Q_OS_WIN
    QPointer<AiLlmClient> self(this);
    QThread *worker = QThread::create([self, req, attempt, cancel]() mutable {
        // Build & serialize heavy JSON request payload on the worker thread (keeps GUI thread 0ms non-blocking!)
        if (req->body.isEmpty() && req->bodyBuilder) {
            req->body = req->bodyBuilder();
            req->bodyBuilder = nullptr;
        }
        const std::shared_ptr<StreamProgress> progress = req->progress;
        progress->touch();
        const WinHttpActivity activity{[progress]() { progress->touch(); },
                                       static_cast<int>(qMax(progress->waitLimitMs, progress->idleLimitMs) + 30000)};
        const WinHttpSyncResult r = performWinHttpRequest(
            req->method, req->url, req->headers, req->body, req->ignoreSslErrors, cancel, req->onChunk, activity);
        if (req->onStreamEnd && !cancel->cancelled.load()) {
            req->onStreamEnd();
        }
        HttpResult out{r.transportOk, r.statusCode, r.body, r.error, r.retryAfterSec, r.interrupted, r.location};
        if (!self) {
            return;
        }
        QMetaObject::invokeMethod(self, [self, req, attempt, cancel, out]() {
            if (!self || cancel->cancelled.load() || req->gen != self->mRequestGen) {
                return;
            }
            if (self->mCancelHandle == cancel) {
                self->mCancelHandle.reset();
            }

            self->completeHttpAttempt(req, attempt, out);
        }, Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
#else
    if (req->body.isEmpty() && req->bodyBuilder) {
        req->body = req->bodyBuilder();
        req->bodyBuilder = nullptr;
    }
    const QUrl url(req->url);
    QNetworkRequest netReq(url);
    netReq.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    for (const auto &hdr : req->headers) {
        netReq.setRawHeader(hdr.first.toUtf8(), hdr.second.toUtf8());
    }

    auto *nam = new QNetworkAccessManager(this);
    const QString hostLower = url.host().toLower();
    if (hostLower == QLatin1String("127.0.0.1") || hostLower == QLatin1String("localhost") ||
        hostLower == QLatin1String("::1")) {
        nam->setProxy(QNetworkProxy::NoProxy);
    }

    const QByteArray method = req->method.toUpper().toUtf8();
    QNetworkReply *reply = nullptr;
    if (method == "GET") {
        reply = nam->get(netReq);
    } else if (method == "POST") {
        reply = nam->post(netReq, req->body);
    } else if (method == "PUT") {
        reply = nam->put(netReq, req->body);
    } else if (method == "DELETE") {
        reply = nam->deleteResource(netReq);
    } else {
        reply = nam->sendCustomRequest(netReq, method, req->body);
    }

    if (req->ignoreSslErrors) {
        QObject::connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }
    {
        QMutexLocker lock(&cancel->mutex);
        cancel->reply = reply;
    }

    auto bodyBuf = std::make_shared<QByteArray>();
    QObject::connect(reply, &QNetworkReply::uploadProgress, this, [req]() { req->progress->touch(); });
    QObject::connect(reply, &QNetworkReply::metaDataChanged, this, [req]() { req->progress->touch(); });
    QObject::connect(reply, &QNetworkReply::readyRead, this, [reply, req, cancel, bodyBuf]() {
        if (cancel->cancelled.load()) return;
        const QByteArray chunk = reply->readAll();
        if (chunk.isEmpty()) return;
        req->progress->touch();
        bodyBuf->append(chunk);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (req->onChunk && status >= 200 && status < 300) {
            req->onChunk(chunk);
        }
    });

    QPointer<AiLlmClient> self(this);
    QObject::connect(reply, &QNetworkReply::finished, this, [self, nam, reply, req, attempt, cancel, bodyBuf]() {
        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray tail = reply->isOpen() ? reply->readAll() : QByteArray();
        if (!tail.isEmpty()) {
            bodyBuf->append(tail);
            if (req->onChunk && !cancel->cancelled.load() && statusCode >= 200 && statusCode < 300) {
                req->onChunk(tail);
            }
        }
        if (req->onStreamEnd && !cancel->cancelled.load()) {
            req->onStreamEnd();
        }
        const QNetworkReply::NetworkError netErr = reply->error();
        const bool transportOk = (statusCode > 0) || (netErr == QNetworkReply::NoError);
        // Qt also reports 4xx/5xx answers as errors; only a failure after a 2xx status means a cut body.
        const bool interrupted = netErr != QNetworkReply::NoError && statusCode >= 200 && statusCode < 300;
        const QString errStr = (interrupted || !transportOk) ? reply->errorString() : QString();
        int retryAfterSec = -1;
        const QByteArray ra = reply->rawHeader("Retry-After").trimmed();
        if (!ra.isEmpty()) {
            bool ok = false;
            const int secs = ra.toInt(&ok);
            if (ok && secs >= 0) retryAfterSec = secs;
        }
        {
            QMutexLocker lock(&cancel->mutex);
            cancel->reply = nullptr;
        }
        reply->deleteLater();
        nam->deleteLater();

        if (!self) return;
        const QString location = QString::fromUtf8(reply->rawHeader("Location")).trimmed();
        const HttpResult out{transportOk, statusCode, *bodyBuf, errStr, retryAfterSec, interrupted, location};
        // Queued like the deltas flushed above, so the last piece of text is delivered before chatFinished.
        QMetaObject::invokeMethod(self, [self, req, attempt, cancel, out]() {
            if (!self || cancel->cancelled.load() || req->gen != self->mRequestGen) {
                return;
            }
            if (self->mCancelHandle == cancel) {
                self->mCancelHandle.reset();
            }
            self->completeHttpAttempt(req, attempt, out);
        }, Qt::QueuedConnection);
    });
#endif
}

namespace {
/// Some gateways quote the request in their errors. The text goes to the chat, the session file and the log.
void removeCredentials(QByteArray &body, QString &error, const QList<QPair<QString, QString>> &headers, const QString &requestUrl)
{
    static const QSet<QString> kSecretHeaders = {
        QStringLiteral("authorization"), QStringLiteral("x-api-key"), QStringLiteral("api-key"),
        QStringLiteral("x-goog-api-key"), QStringLiteral("proxy-authorization")};
    QStringList secrets;
    for (const auto &h : headers) {
        if (kSecretHeaders.contains(h.first.trimmed().toLower())) secrets << h.second.section(QLatin1Char(' '), -1).trimmed();
    }
    secrets << QUrlQuery(QUrl(requestUrl)).queryItemValue(QStringLiteral("key"), QUrl::FullyDecoded);
    for (const QString &secret : std::as_const(secrets)) {
        if (secret.size() < 6) continue; // "none", "ollama" and similar fillers of local servers
        body.replace(secret.toUtf8(), QByteArrayLiteral("[ключ скрыт]"));
        error.replace(secret, QStringLiteral("[ключ скрыт]"));
    }
}

bool isSameServer(const QUrl &from, const QUrl &to)
{
    if (from.host().compare(to.host(), Qt::CaseInsensitive) != 0) return false;
    if (from.scheme() == to.scheme()) {
        const int standard = from.scheme() == QLatin1String("https") ? 443 : 80;
        return from.port(standard) == to.port(standard);
    }
    return from.scheme() == QLatin1String("http") && to.scheme() == QLatin1String("https") &&
           from.port(80) == 80 && to.port(443) == 443;
}
} // namespace

void AiLlmClient::completeHttpAttempt(const std::shared_ptr<PendingHttpRequest> &req, int attempt, const HttpResult &received)
{
    mActivityTimer->stop();
    mActiveReq.reset();
    HttpResult result = received;
    removeCredentials(result.body, result.error, req->headers, req->url);
    if (result.transportOk && result.statusCode >= 300 && result.statusCode < 400) {
        const QUrl from(req->url);
        const QUrl target = from.resolved(QUrl(result.location));
        constexpr int kMaxRedirects = 3;
        if (!result.location.isEmpty() && isSameServer(from, target) && req->redirects < kMaxRedirects) {
            ++req->redirects;
            req->url = target.toString(QUrl::FullyEncoded);
            dispatchHttpAttempt(req, attempt);
            return;
        }
        result.transportOk = false;
        result.error = result.location.isEmpty()
            ? localized(QStringLiteral("сервер ответил перенаправлением HTTP %1 без адреса. Проверьте адрес API в настройках профиля."),
                        QStringLiteral("the server answered with redirect HTTP %1 without an address. Check the API address in the profile settings."))
                  .arg(result.statusCode)
            : localized(QStringLiteral("сервер перенаправляет запрос (HTTP %1) на другой адрес: %2. Ключ и данные туда не отправлены. "
                                       "Если это ваш провайдер, укажите этот адрес в настройках профиля."),
                        QStringLiteral("the server redirects the request (HTTP %1) to another address: %2. The key and the data were not "
                                       "sent there. If this is your provider, set this address in the profile settings."))
                  .arg(QString::number(result.statusCode),
                       target.toString(QUrl::RemoveUserInfo | QUrl::RemoveQuery | QUrl::RemoveFragment | QUrl::RemovePath));
    }
    bool overflow = false;
    const bool success = result.transportOk && result.statusCode >= 200 && result.statusCode < 300;
    if (ParameterAdaptation *a = req->adaptation.get()) {
        if (success && !a->tried.isEmpty()) {
            // Only a request that got through proves that the diagnosis was right.
            LearnedLimits &limits = learnedLimits();
            QMutexLocker lock(&limits.mutex);
            for (auto it = a->tried.cbegin(); it != a->tried.cend(); ++it) {
                if (isModelLimit(it.key())) limits.byModel[a->cacheKey].insert(it.key(), it.value());
            }
            limits.rejectedThinking.unite(a->signatures);
        }
        const QString errorText = success ? QString() : QString::fromUtf8(result.body.left(8000));
        overflow = result.transportOk && !success && result.statusCode < 503 && result.statusCode != 429 &&
                              AiContextCompactor::isContextOverflowError(errorText) &&
                              diagnoseRejectedParameter(QJsonDocument::fromJson(req->body).object(), result.body).first.isEmpty();
        if (overflow) learnContextWindow(a->cacheKey, contextLimitFromError(errorText));
        constexpr int kMaxFixesPerRequest = 8;
        const bool badRequest = result.statusCode == 400 || result.statusCode == 422;
        // Ollama and llama.cpp report an unsupported feature with 5xx, OpenRouter with 404.
        const bool mayBeFeature = a->chatDialect && (badRequest || result.statusCode == 404 || result.statusCode == 500 || result.statusCode == 501);
        if (result.transportOk && !overflow && (badRequest || mayBeFeature) && a->tried.size() < kMaxFixesPerRequest) {
            QJsonObject body = QJsonDocument::fromJson(req->body).object();
            QPair<QString, int> fix(mayBeFeature ? diagnoseRejectedFeature(body, result.body) : QString(), 0);
            if (fix.first.isEmpty() && badRequest) fix = diagnoseRejectedParameter(body, result.body);
            if (!fix.first.isEmpty() && !a->tried.contains(fix.first)) {
                if (fix.first == QLatin1String("thinking_blocks")) {
                    for (const QJsonValue &m : body.value("messages").toArray()) {
                        for (const QJsonValue &b : m.toObject().value("content").toArray()) {
                            const QJsonObject block = b.toObject();
                            if (isReplayableThinkingBlock(block)) a->signatures.insert(thinkingBlockHash(block));
                        }
                    }
                }
                const QJsonObject before = body;
                if (fix.first == QLatin1String("reasoning_history") && a->bodyWithReasoning) {
                    body = a->bodyWithReasoning();
                    for (auto it = a->tried.cbegin(); it != a->tried.cend(); ++it) applyParameterFix(body, it.key(), it.value());
                }
                applyParameterFix(body, fix.first, fix.second);
                if (body != before) {
                    a->tried.insert(fix.first, fix.second);
                    a->applied.append(fix.first);
                    req->body = QJsonDocument(body).toJson(QJsonDocument::Compact);
                    dispatchHttpAttempt(req, attempt);
                    return;
                }
            }
        }
    }

    // A server error 500 is often permanent (a broken template, a missing model file), one more try is enough.
    const bool mayRetry = result.statusCode != 500 || ++req->internalErrors <= 1;
    if (attempt < req->maxRetries && mayRetry && result.transportOk && !overflow && isTransientHttpError(result.statusCode, result.body)) {
        const int delayMs = computeRetryDelayMs(attempt, result.statusCode, result.retryAfterSec, result.body);
        mBusy = true;
        mPendingRetryReq = req;
        mPendingRetryAttempt = attempt + 1;
        emit retryScheduled(attempt + 1, req->maxRetries, delayMs, result.statusCode, extractShortProviderErrorReason(result.body));
        if (mRetryTimer && mRequestGen == req->gen) {
            mRetryTimer->start(delayMs);
        }
        return;
    }

    mBusy = false;
    if (req->callback) {
        req->callback(result);
    }
}

void AiLlmClient::checkStreamActivity()
{
    const std::shared_ptr<PendingHttpRequest> req = mActiveReq;
    if (!req || req->gen != mRequestGen) {
        mActivityTimer->stop();
        return;
    }
    StreamProgress &progress = *req->progress;
    if (progress.silenceMs() < progress.limitMs()) return;

    HttpResult result;
    if (progress.stage.load() >= StreamProgress::Finished) {
        // The answer is complete, only the connection was left open.
        QMutexLocker lock(&progress.mutex);
        result.transportOk = true;
        result.statusCode = 200;
        result.body = progress.received;
    } else {
        progress.timedOut.store(true);
        result.error = QStringLiteral("провайдер не присылал данных %1 с, запрос остановлен по таймауту простоя")
                           .arg(qMax<qint64>(1, progress.limitMs() / 1000));
    }
    if (mCancelHandle) {
        mCancelHandle->cancel();
        mCancelHandle.reset();
    }
    // Late chunks of the closed connection belong to a previous generation and are dropped.
    ++mRequestGen;
    setProperty("_aiReqGen", QVariant::fromValue(mRequestGen));
    mActivityTimer->stop();
    mActiveReq.reset();
    mBusy = false;
    if (req->callback) req->callback(result);
}

QString AiLlmClient::interruptedBodyError(const HttpResult &result, bool streamed)
{
    if (!result.interrupted) return QString();
    const bool complete = streamed ? hasStreamEnd(result.body) : QJsonDocument::fromJson(result.body).isObject();
    if (complete) return QString();
    return QStringLiteral("Соединение оборвалось до конца ответа (%1). Повторите запрос.").arg(result.error);
}

void AiLlmClient::finishChatRun(const std::shared_ptr<ChatRun> &run, AiLlmResponse response)
{
    constexpr int kMaxContinuations = 2;
    const bool continuing = run->meta.continuationCount > 0;
    if (response.ok && continuing) {
        // The context size is that of the last request; generated tokens and money add up.
        response.usage.completionTokens += run->usage.completionTokens;
        response.usage.totalTokens = response.usage.promptTokens + response.usage.completionTokens;
        if (run->usage.costUsd >= 0.0) response.usage.costUsd = qMax(0.0, response.usage.costUsd) + run->usage.costUsd;
        if (!run->reasoning.isEmpty()) response.reasoning = (run->reasoning + QLatin1Char('\n') + response.reasoning).trimmed();
    }

    const bool userLimit = run->options.maxOutputTokens > 0 || run->profile.maxOutputTokens > 0;
    if (response.ok && response.incompleteReason == QLatin1String("max_tokens") && response.toolCalls.isEmpty() && !response.verbatimContent.isEmpty() &&
        run->options.autoContinueTruncated && !userLimit && run->meta.continuationCount < kMaxContinuations) {
        run->text = joinContinuation(run->text, response.verbatimContent);
        run->usage = response.usage;
        run->reasoning = response.reasoning;
        ++run->meta.continuationCount;
        QJsonArray messages = run->messages;
        messages.append(QJsonObject{{"role", "assistant"}, {"content", run->text}});
        messages.append(QJsonObject{{"role", "user"}, {"content", QStringLiteral(
            "Ответ оборвался на лимите длины. Продолжи точно с места обрыва: без вступления, повторов и пояснений.")}});
        if (run->profile.provider == AiProviderType::AnthropicClaude) {
            sendAnthropic(run->profile, messages, run->tools, false, run->options, run);
        } else {
            sendOpenAiCompatible(run->profile, messages, run->tools, run->bearerToken, false, run->options, run);
        }
        return;
    }

    if (continuing) {
        if (!response.ok) {
            // The first part is a usable answer; report it as truncated instead of losing it.
            response = AiLlmResponse();
            response.ok = true;
            response.usage = run->usage;
            response.reasoning = run->reasoning;
            applyFinishReason(response, QStringLiteral("length"), QString());
            response.rawAssistantMessage = QJsonObject{{"role", "assistant"}};
        } else {
            run->text = joinContinuation(run->text, response.toolCalls.isEmpty() && !response.verbatimContent.isEmpty()
                                                        ? response.verbatimContent : response.content);
        }
        response.content = run->text.trimmed();
        response.rawAssistantMessage.insert("content", response.content);
        // Signatures cover the auxiliary "continue" request, which is not a part of the visible history.
        for (const char *key : {kAnthropicBlocksKey, kAnthropicLayoutKey, kReasoningDetailsKey}) {
            response.rawAssistantMessage.remove(QLatin1String(key));
        }
    }

    response.transport.httpAttempts = run->meta.httpAttempts;
    response.transport.capabilityFallbackUsed = run->meta.capabilityFallbackUsed;
    response.transport.adaptedParameters = run->meta.adaptedParameters;
    response.transport.continuationCount = run->meta.continuationCount;
    response.transport.timeToFirstTokenMs = run->meta.timeToFirstTokenMs;
    response.transport.idleTimeout = run->meta.idleTimeout;
    response.transport.totalMs = run->clock.elapsed();
    response.transport.cachedTokens = response.usage.cachedTokens;
    emit chatFinished(response);
}

void AiLlmClient::sendChat(const AiProviderProfile &profile,
                           const QJsonArray &openAiMessages,
                           const QJsonArray &openAiTools,
                           const AiChatOptions &options)
{
    abort();
    const AiOutboundSendValidation boundary = AiPrivacyShield::validateOutboundLlmSend(
        profile,
        openAiMessages,
        options.requestPurpose,
        options.involvedProjectIds,
        AiPrivacyShield::config(),
        options.hasConfidentialRecord);
    if (!boundary.allowed) {
        emit chatFinished(AiLlmResponse{false, boundary.blockReason, {}, {}, {}, {}});
        return;
    }

    const QString purpose = options.requestPurpose.trimmed().toLower();
    if (purpose.isEmpty() || purpose == QLatin1String("chat") || purpose == QLatin1String("eval")) {
        AiWebTools::setActiveLlmProfile(profile);
    }

    if (mChatTransportOverride) {
        mBusy = true;
        const quint64 gen = ++mRequestGen;
        QPointer<AiLlmClient> self(this);
        auto deliver = [self, gen](const AiLlmResponse &resp) {
            if (!self) return;
            QTimer::singleShot(0, self, [self, gen, resp]() {
                if (!self || gen != self->mRequestGen) return;
                self->mBusy = false;
                emit self->chatFinished(resp);
            });
        };
        mChatTransportOverride(profile, openAiMessages, openAiTools, options, std::move(deliver));
        return;
    }

    if (profile.provider == AiProviderType::GigaChat) {
        ensureGigaChatTokenThenRun(
            profile,
            [this, profile, openAiMessages, openAiTools, options](const QString &token) {
                sendOpenAiCompatible(profile, openAiMessages, openAiTools, token, false, options);
            },
            [this](const QString &err) {
                emit chatFinished(AiLlmResponse{false, err, {}, {}, {}, {}});
            });
        return;
    }
    if (profile.provider == AiProviderType::AnthropicClaude) {
        sendAnthropic(profile, openAiMessages, openAiTools, false, options);
        return;
    }
    if (isCliSubscriptionProvider(profile.provider)) {
        sendCliSubscription(profile, openAiMessages, openAiTools, false, options);
        return;
    }
    sendOpenAiCompatible(profile, openAiMessages, openAiTools, QString(), false, options);
}

void AiLlmClient::testConnection(const AiProviderProfile &profile)
{
    abort();
    const AiOutboundSendValidation boundary = AiPrivacyShield::validateOutboundLlmSend(
        profile,
        QJsonArray(),
        QStringLiteral("test_connection"));
    if (!boundary.allowed) {
        emit testFinished(false, boundary.blockReason);
        return;
    }

    const QJsonArray pingMsgs{
        QJsonObject{{"role", "user"}, {"content", "Ответь одним словом: OK"}}
    };
    const QJsonArray noTools;
    if (profile.provider == AiProviderType::GigaChat) {
        ensureGigaChatTokenThenRun(
            profile,
            [this, profile, pingMsgs, noTools](const QString &token) {
                sendOpenAiCompatible(profile, pingMsgs, noTools, token, true);
            },
            [this](const QString &err) {
                emit testFinished(false, err);
            });
        return;
    }
    if (profile.provider == AiProviderType::AnthropicClaude) {
        sendAnthropic(profile, pingMsgs, noTools, true);
        return;
    }
    if (isCliSubscriptionProvider(profile.provider)) {
        sendCliSubscription(profile, pingMsgs, noTools, true, AiChatOptions{});
        return;
    }
    sendOpenAiCompatible(profile, pingMsgs, noTools, QString(), true);
}

void AiLlmClient::fetchModels(const AiProviderProfile &profile)
{
    abort();
    const AiOutboundSendValidation boundary = AiPrivacyShield::validateOutboundLlmSend(
        profile,
        QJsonArray(),
        QStringLiteral("fetch_models"));
    if (!boundary.allowed) {
        emit modelsFetched(false, {}, boundary.blockReason);
        return;
    }

    if (isCliSubscriptionProvider(profile.provider)) {
        const quint64 gen = mRequestGen;
        if (profile.provider == AiProviderType::GeminiCli) {
            const QString agyExe = AiCliSubscriptionBackend::resolveExecutable(profile.provider, profile.baseUrl);
            const QString baseLower = QFileInfo(agyExe).baseName().toLower();
            if (!agyExe.isEmpty() && baseLower == QLatin1String("agy")) {
                auto *proc = new QProcess(this);
                auto done = std::make_shared<bool>(false);
                auto *timer = new QTimer(proc);
                timer->setSingleShot(true);
                auto fallback = [this, proc, done, gen, profile]() {
                    if (*done) return;
                    *done = true;
                    AiCliSubscriptionBackend::terminateProcessTree(proc);
                    proc->deleteLater();
                    if (gen != mRequestGen) return;
                    emit modelsFetched(true, defaultCliModels(profile.provider), QString());
                };
                connect(timer, &QTimer::timeout, this, fallback);
                connect(proc, &QProcess::errorOccurred, this, [fallback](QProcess::ProcessError) { fallback(); });
                connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                        [this, proc, timer, done, gen, profile](int exitCode, QProcess::ExitStatus status) {
                    timer->stop();
                    if (*done) return;
                    *done = true;
                    const QString out = QString::fromUtf8(proc->readAllStandardOutput());
                    proc->deleteLater();
                    if (gen != mRequestGen) return;
                    QList<AiModelInfo> parsed;
                    if (status == QProcess::NormalExit && exitCode == 0) {
                        parsed = AiCliSubscriptionBackend::parseAntigravityModelsOutput(out);
                    }
                    if (parsed.isEmpty()) {
                        emit modelsFetched(true, defaultCliModels(profile.provider), QString());
                        return;
                    }
                    bool hasAuto = false;
                    for (const auto &mi : parsed) {
                        if (mi.id.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0) {
                            hasAuto = true;
                            break;
                        }
                    }
                    if (!hasAuto) {
                        parsed.prepend(AiModelInfo{QStringLiteral("auto"), true, 1000000});
                    }
                    emit modelsFetched(true, parsed, QString());
                });
                AiCliSubscriptionBackend::startCliProcess(proc, agyExe, QStringList{QStringLiteral("models")});
                timer->start(8000);
                return;
            }
        }
        const QList<AiModelInfo> models = defaultCliModels(profile.provider);
        QTimer::singleShot(0, this, [this, gen, models]() {
            if (gen != mRequestGen) return;
            emit modelsFetched(true, models, QString());
        });
        return;
    }

    auto doFetch = [this, profile](const QString &overrideBearer) {
        QString endpoint = profile.baseUrl.trimmed();
        while (endpoint.endsWith('/')) endpoint.chop(1);
        if (endpoint.isEmpty()) {
            emit modelsFetched(false, {}, QStringLiteral("Не указан Endpoint URL."));
            return;
        }
        if (endpoint.endsWith("/chat/completions")) {
            endpoint.chop(QStringLiteral("/chat/completions").size());
        } else if (endpoint.endsWith("/messages")) {
            endpoint.chop(QStringLiteral("/messages").size());
        }
        endpoint += "/models";

        QList<QPair<QString, QString>> headers{{"Accept", "application/json"}};
        const QString token = !overrideBearer.isEmpty() ? overrideBearer : profile.apiKey.trimmed();

        if (profile.provider == AiProviderType::AnthropicClaude) {
            headers.emplaceBack(QStringLiteral("x-api-key"), token);
            headers.emplaceBack(QStringLiteral("anthropic-version"), QStringLiteral("2023-06-01"));
        } else if (!token.isEmpty()) {
            if (profile.provider == AiProviderType::YandexGpt &&
                !token.startsWith("Bearer ", Qt::CaseInsensitive) &&
                !token.startsWith("Api-Key ", Qt::CaseInsensitive)) {
                headers.emplaceBack(QStringLiteral("Authorization"), QStringLiteral("Api-Key ") + token);
            } else if (token.startsWith("Bearer ", Qt::CaseInsensitive) || token.startsWith("Api-Key ", Qt::CaseInsensitive)) {
                headers.emplaceBack(QStringLiteral("Authorization"), token);
            } else {
                headers.emplaceBack(QStringLiteral("Authorization"), QStringLiteral("Bearer ") + token);
            }
        }
        if (profile.provider == AiProviderType::YandexGpt && !profile.extraParam.trimmed().isEmpty()) {
            headers.emplaceBack(QStringLiteral("OpenAI-Project"), profile.extraParam.trimmed());
            headers.emplaceBack(QStringLiteral("x-folder-id"), profile.extraParam.trimmed());
        }

        sendHttpAsync("GET", endpoint, headers, QByteArray(), profile.ignoreSslErrors,
                      [this, prov = profile.provider](const HttpResult &r) {
            if (!r.transportOk) {
                emit modelsFetched(false, {}, r.error);
                return;
            }
            if (r.statusCode < 200 || r.statusCode >= 300) {
                emit modelsFetched(false, {}, QString("HTTP %1: %2").arg(r.statusCode).arg(QString::fromUtf8(r.body.left(300))));
                return;
            }
            const QList<AiModelInfo> models = parseModelsInfo(r.body, prov);
            if (models.isEmpty()) {
                emit modelsFetched(false, {}, QStringLiteral("Список моделей пуст."));
                return;
            }
            emit modelsFetched(true, models, QString());
        });
    };

    if (profile.provider == AiProviderType::GigaChat) {
        ensureGigaChatTokenThenRun(
            profile,
            [doFetch](const QString &token) { doFetch(token); },
            [this](const QString &err) { emit modelsFetched(false, {}, err); });
        return;
    }
    doFetch(QString());
}

bool AiLlmClient::readServerDetails(const QByteArray &raw, const QString &model, AiModelInfo &info)
{
    const QJsonObject root = QJsonDocument::fromJson(raw).object();
    bool found = false;
    auto window = [&](const QJsonValue &v) {
        if (v.toInt(0) <= 0) return;
        info.contextLength = v.toInt();
        found = true;
    };
    auto listed = [&](const QJsonValue &names) {
        for (const QJsonValue &n : names.toArray()) {
            if (n.toString() == QLatin1String("vision")) info.supportsVision = true;
        }
    };
    // Ollama POST /api/show: capabilities of the model. Its context_length is the limit of the model, not the loaded window.
    if (root.value("capabilities").isArray()) {
        const QJsonArray names = root.value("capabilities").toArray();
        info.supportsVision = false;
        listed(names);
        info.nativeTools = names.contains(QJsonValue(QStringLiteral("tools"))) ? 1 : 0;
        found = true;
    }
    // Ollama GET /api/ps: loaded models with the window in use.
    for (const QJsonValue &v : root.value("models").toArray()) {
        const QJsonObject o = v.toObject();
        const QString name = o.value("name").toString();
        if (name == model || name == model + QLatin1String(":latest") || o.value("model").toString() == model) window(o.value("context_length"));
    }
    // LM Studio GET /api/v0/models.
    for (const QJsonValue &v : root.value("data").toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value("id").toString() != model) continue;
        const QString type = o.value("type").toString();
        if (type == QLatin1String("vlm") || type == QLatin1String("llm")) {
            info.supportsVision = type == QLatin1String("vlm");
            found = true;
        }
        window(o.value("loaded_context_length"));
        window(o.value("max_model_len")); // vLLM GET /v1/models
    }
    // llama.cpp GET /props.
    window(root.value("default_generation_settings").toObject().value("n_ctx"));
    if (root.value("modalities").toObject().contains("vision")) {
        info.supportsVision = root.value("modalities").toObject().value("vision").toBool();
        found = true;
    }
    return found;
}

QString AiLlmClient::capabilitySummary(const AiProviderProfile &profile)
{
    const AiModelCapabilities c = capabilities(profile);
    const QString source = c.contextWindowSource == QLatin1String("user")
        ? localized(QStringLiteral("задано в настройках"), QStringLiteral("set in the settings"))
        : c.contextWindowSource == QLatin1String("server")
            ? localized(QStringLiteral("сообщил сервер"), QStringLiteral("reported by the server"))
            : c.contextWindowSource == QLatin1String("learned")
                ? localized(QStringLiteral("по отказу сервера"), QStringLiteral("from a refusal of the server"))
                : localized(QStringLiteral("оценка по названию"), QStringLiteral("guessed by the name"));
    QString out = localized(QStringLiteral("Окно модели: %1 токенов (%2). Инструменты: %3. Изображения: %4."),
                            QStringLiteral("Model window: %1 tokens (%2). Tools: %3. Images: %4."))
                      .arg(c.contextWindowTokens)
                      .arg(source,
                           c.nativeTools ? localized(QStringLiteral("встроенные"), QStringLiteral("native"))
                                         : localized(QStringLiteral("через текст запроса"), QStringLiteral("through the prompt text")),
                           c.images ? localized(QStringLiteral("да"), QStringLiteral("yes"))
                                    : localized(QStringLiteral("нет, используется текст и OCR"), QStringLiteral("no, text and OCR are used")));
    if (c.contextWindowTokens < 16384) {
        out += localized(QStringLiteral(" Для чертежей и документов нужно от 16384 токенов: увеличьте окно на сервере "
                                        "(Ollama: OLLAMA_CONTEXT_LENGTH)."),
                         QStringLiteral(" Drawings and documents need 16384 tokens or more: raise the window on the server "
                                        "(Ollama: OLLAMA_CONTEXT_LENGTH)."));
    }
    return out;
}

void AiLlmClient::detectCapabilities(const AiProviderProfile &profile)
{
    abort();
    AiModelInfo info;
    info.id = profile.model.trimmed();
    info.supportsVision = profile.supportsVision;
    QString root = profile.baseUrl.trimmed();
    for (const char *tail : {"/", "/chat/completions", "/", "/v1", "/"}) {
        while (root.endsWith(QLatin1String(tail))) root.chop(int(qstrlen(tail)));
    }
    QList<QPair<QString, QByteArray>> requests; // url and body, GET when there is no body
    const bool allowed = AiPrivacyShield::validateOutboundLlmSend(profile, QJsonArray(), QStringLiteral("fetch_models")).allowed;
    if (allowed && !root.isEmpty() && !info.id.isEmpty()) {
        if (profile.provider == AiProviderType::Ollama) {
            requests.append({root + QStringLiteral("/api/show"),
                             QJsonDocument(QJsonObject{{"model", info.id}}).toJson(QJsonDocument::Compact)});
            requests.append({root + QStringLiteral("/api/ps"), QByteArray()});
        } else if (profile.provider == AiProviderType::LmStudioOrVllm) {
            requests.append({root + QStringLiteral("/api/v0/models"), QByteArray()});
            requests.append({root + QStringLiteral("/props"), QByteArray()});
            requests.append({root + QStringLiteral("/v1/models"), QByteArray()});
        }
    }
    detectNext(profile, requests, info);
}

void AiLlmClient::detectNext(const AiProviderProfile &profile, QList<QPair<QString, QByteArray>> requests, AiModelInfo info)
{
    if (requests.isEmpty() || info.contextLength > 0) {
        if (info.nativeTools == 0) learnAdjustment(learnedLimitsKey(profile), QStringLiteral("native_tools"));
        emit capabilitiesDetected(info);
        return;
    }
    const auto next = requests.takeFirst();
    QList<QPair<QString, QString>> headers{{QStringLiteral("Accept"), QStringLiteral("application/json")}};
    if (!next.second.isEmpty()) headers.append({QStringLiteral("Content-Type"), QStringLiteral("application/json")});
    const QString token = profile.apiKey.trimmed();
    if (!token.isEmpty()) {
        headers.append({QStringLiteral("Authorization"),
                        token.startsWith(QLatin1String("Bearer "), Qt::CaseInsensitive) ? token : QStringLiteral("Bearer ") + token});
    }
    sendHttpAsync(next.second.isEmpty() ? QStringLiteral("GET") : QStringLiteral("POST"), next.first, headers, next.second,
                  profile.ignoreSslErrors, [this, profile, requests, info](const HttpResult &r) mutable {
        if (r.transportOk && r.statusCode == 200) readServerDetails(r.body, info.id, info);
        detectNext(profile, requests, info);
    });
}

QList<AiModelInfo> AiLlmClient::parseModelsInfo(const QByteArray &raw, AiProviderType provider)
{
    QList<AiModelInfo> out;
    QSet<QString> seen;
    const QJsonDocument doc = QJsonDocument::fromJson(raw);
    if (!doc.isObject()) return out;

    const QJsonObject root = doc.object();
    const QJsonArray data = root.contains("data") ? root.value("data").toArray() : root.value("models").toArray();
    for (const QJsonValue &v : data) {
        const QJsonObject obj = v.toObject();
        QString id = obj.value("id").toString();
        if (id.isEmpty()) id = obj.value("name").toString();
        if (id.isEmpty() || seen.contains(id)) continue;
        seen.insert(id);

        bool hasExplicitModality = false;
        bool supportsVision = false;

        // OpenRouter format: architecture.input_modalities: ["text", "image"] or architecture.modality: "text+image->text"
        if (obj.contains("architecture") && obj.value("architecture").isObject()) {
            const QJsonObject arch = obj.value("architecture").toObject();
            if (arch.contains("input_modalities") && arch.value("input_modalities").isArray()) {
                hasExplicitModality = true;
                for (const QJsonValue &mv : arch.value("input_modalities").toArray()) {
                    if (mv.toString().compare(QStringLiteral("image"), Qt::CaseInsensitive) == 0) {
                        supportsVision = true;
                        break;
                    }
                }
            } else if (arch.contains("modality")) {
                hasExplicitModality = true;
                const QString mod = arch.value("modality").toString().section(QStringLiteral("->"), 0, 0).toLower();
                supportsVision = mod.contains(QStringLiteral("image"));
            }
        }
        // Alternative provider fields (capabilities.vision / vision)
        if (!hasExplicitModality && obj.contains("capabilities") && obj.value("capabilities").isObject()) {
            const QJsonObject caps = obj.value("capabilities").toObject();
            if (caps.contains("vision")) {
                hasExplicitModality = true;
                supportsVision = caps.value("vision").toBool(false);
            }
        }
        if (!hasExplicitModality) {
            supportsVision = guessModelSupportsVision(id, provider);
        }

        int ctxLen = obj.value("context_length").toInt(0);
        if (ctxLen <= 0) ctxLen = obj.value("max_context_length").toInt(0);
        if (ctxLen <= 0) ctxLen = obj.value("max_model_len").toInt(0);                       // vLLM
        if (ctxLen <= 0) ctxLen = obj.value("context_window").toInt(0);                      // Groq
        if (ctxLen <= 0) ctxLen = obj.value("meta").toObject().value("n_ctx").toInt(0);       // llama.cpp, as started
        if (ctxLen <= 0) ctxLen = obj.value("meta").toObject().value("n_ctx_train").toInt(0); // llama.cpp, the model's own
        if (obj.value("loaded_context_length").toInt(0) > 0) ctxLen = obj.value("loaded_context_length").toInt(0); // LM Studio
        if (ctxLen <= 0 && obj.value("top_provider").isObject()) {
            ctxLen = obj.value("top_provider").toObject().value("context_length").toInt(0);
        }
        const bool guess = ctxLen <= 0;
        if (guess) {
            ctxLen = guessModelContextWindow(id, provider);
        }

        AiModelInfo info{id, supportsVision, ctxLen};
        info.contextIsGuess = guess;
        out.append(info);
    }

    std::sort(out.begin(), out.end(), [](const AiModelInfo &a, const AiModelInfo &b) {
        return a.id.compare(b.id, Qt::CaseInsensitive) < 0;
    });
    return out;
}

void AiLlmClient::ensureGigaChatTokenThenRun(const AiProviderProfile &profile,
                                             std::function<void(const QString &token)> onToken,
                                             std::function<void(const QString &err)> onError)
{
    if (profile.apiKey.trimmed().isEmpty()) {
        onError(QStringLiteral("Для GigaChat укажите Authorization Key (Base64) в поле API Key."));
        return;
    }

    const QString keyHash = QString::fromLatin1(
        QCryptographicHash::hash((profile.apiKey + "|" + profile.extraParam).toUtf8(),
                                 QCryptographicHash::Sha256).toHex());

    if (!mGigaChatToken.isEmpty() &&
        mGigaChatTokenKeyHash == keyHash &&
        QDateTime::currentDateTimeUtc().addSecs(60) < mGigaChatTokenExpiryUtc) {
        onToken(mGigaChatToken);
        return;
    }

    QString authVal = profile.apiKey.trimmed();
    if (!authVal.startsWith("Basic ", Qt::CaseInsensitive)) {
        authVal = "Basic " + authVal;
    }
    const QString scope = profile.extraParam.trimmed().isEmpty()
        ? QStringLiteral("GIGACHAT_API_PERS")
        : profile.extraParam.trimmed();

    QList<QPair<QString, QString>> headers{
        {"Content-Type", "application/x-www-form-urlencoded"},
        {"Accept", "application/json"},
        {"RqUID", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"Authorization", authVal}
    };

    sendHttpAsync(
        "POST",
        QStringLiteral("https://ngw.devices.sberbank.ru:9443/api/v2/oauth"),
        headers,
        ("scope=" + scope).toUtf8(),
        profile.ignoreSslErrors,
        [this, keyHash, onToken = std::move(onToken), onError = std::move(onError)](const HttpResult &r) {
            if (!r.transportOk) {
                onError(QStringLiteral("Ошибка OAuth GigaChat: %1").arg(r.error));
                return;
            }
            if (r.statusCode < 200 || r.statusCode >= 300) {
                onError(QStringLiteral("GigaChat OAuth HTTP %1: %2")
                            .arg(r.statusCode)
                            .arg(QString::fromUtf8(r.body.left(400))));
                return;
            }
            const QJsonDocument doc = QJsonDocument::fromJson(r.body);
            const QString token = doc.object().value("access_token").toString();
            const qint64 expiresAtMs = static_cast<qint64>(doc.object().value("expires_at").toDouble(0));
            if (token.isEmpty()) {
                onError(QStringLiteral("GigaChat OAuth не вернул access_token: %1")
                            .arg(QString::fromUtf8(r.body.left(400))));
                return;
            }
            mGigaChatToken = token;
            mGigaChatTokenKeyHash = keyHash;
            mGigaChatTokenExpiryUtc = expiresAtMs > 0
                ? QDateTime::fromMSecsSinceEpoch(expiresAtMs, QTimeZone::utc())
                : QDateTime::currentDateTimeUtc().addSecs(25 * 60);
            onToken(mGigaChatToken);
        });
}

int AiLlmClient::turnStartIndex(const QJsonArray &openAiMessages)
{
    int start = -1;
    bool afterToolResult = false;
    for (int i = 0; i < openAiMessages.size(); ++i) {
        const QJsonObject m = openAiMessages[i].toObject();
        const QString role = m.value("role").toString();
        if (role == QLatin1String("user")) {
            bool hasImage = false;
            for (const QJsonValue &part : m.value("content").toArray()) {
                hasImage = hasImage || part.toObject().value("type").toString() == QLatin1String("image_url");
            }
            if (afterToolResult && hasImage) continue;
            start = i;
        }
        afterToolResult = role == QLatin1String("tool");
    }
    return start;
}

QJsonObject AiLlmClient::buildOpenAiChatBody(const AiProviderProfile &profile,
                                             const QJsonArray &sourceMessages,
                                             const QJsonArray &tools,
                                             bool isTest,
                                             const AiChatOptions &options)
{
    QJsonArray messages = AiMessageDialect::singleSystem(groupToolResults(sourceMessages));
    if (!profile.supportsVision || profile.provider == AiProviderType::GigaChat) {
        messages = AiMessageDialect::withoutImages(messages);
    }
    QString modelName = profile.model.trimmed();
    if (profile.provider == AiProviderType::YandexGpt &&
        !modelName.startsWith("gpt://") &&
        !profile.extraParam.trimmed().isEmpty()) {
        modelName = QStringLiteral("gpt://%1/%2").arg(profile.extraParam.trimmed(), modelName);
    }

    const QString urlLow = profile.baseUrl.trimmed().toLower();
    const QString mLow = modelName.toLower();
    const bool isDashScope = urlLow.contains("dashscope") || urlLow.contains("aliyuncs.com");
    const bool isZhipu = urlLow.contains("bigmodel.cn") || urlLow.contains("api.z.ai") || mLow.startsWith("glm-");
    const bool isMoonshot = urlLow.contains("moonshot.") || mLow.contains("kimi");
    const bool isDeepSeekDirect = (profile.provider == AiProviderType::DeepSeek) || urlLow.contains("deepseek.com");
    if (urlLow.contains("mistral.ai")) messages = AiMessageDialect::acceptableCallIds(messages, true);
    // DeepSeek and Kimi answer HTTP 400 when the reasoning of an earlier turn is missing from a request with tools.
    const bool wantsAllReasoning = isDeepSeekDirect || isMoonshot || options.echoAllReasoning ||
                                   hasLearned(learnedLimitsKey(profile), "reasoning_history");
    const bool keepToolTurnReasoning =
        profile.provider != AiProviderType::OpenAI &&
        profile.provider != AiProviderType::GigaChat &&
        profile.provider != AiProviderType::YandexGpt &&
        profile.provider != AiProviderType::GoogleGemini;

    // 1. Clean messages: echo `reasoning_content` back during active tool-call turns (i > lastUserIdx
    //    with non-empty tool_calls and non-empty _turn_reasoning/reasoning_content) on all OpenAI-compatible
    //    gateways/local servers (OpenRouter, DeepSeek, Ollama, vLLM/LM Studio, DashScope, Zhipu, Moonshot,
    //    CustomOpenAi), and strip it from older turns to save tokens. DeepSeek and Kimi need all turns.
    const int lastUserIdx = turnStartIndex(messages);
    const bool isOpenRouter = profile.provider == AiProviderType::OpenRouter || urlLow.contains("openrouter.ai");
    const bool isGeminiDirect = profile.provider == AiProviderType::GoogleGemini ||
                                urlLow.contains("generativelanguage.googleapis.com");
    // These APIs validate messages strictly and never produce extension fields themselves, so anything found in
    // the history belongs to another provider the user has switched from.
    const bool dropForeignExtensions = !isGeminiDirect && !isOpenRouter &&
        (profile.provider == AiProviderType::OpenAI || urlLow.contains("api.openai.com") || isDeepSeekDirect ||
         profile.provider == AiProviderType::GigaChat || profile.provider == AiProviderType::YandexGpt);
    static const QRegularExpression geminiMajorRe(QStringLiteral("gemini-(\\d+)"));
    const bool needsGeminiSignature = isGeminiDirect && geminiMajorRe.match(mLow).captured(1).toInt() >= 3;
    QJsonArray preparedMessages;
    for (int i = 0; i < messages.size(); ++i) {
        QJsonObject msg = messages[i].toObject();
        QString turnReasoning = msg.value("_turn_reasoning").toString();
        if (turnReasoning.isEmpty()) {
            turnReasoning = msg.value("reasoning_content").toString();
        }
        const QJsonArray turnDetails = msg.value(QLatin1String(kReasoningDetailsKey)).toArray();
        msg.remove("reasoning_content");
        // Private history fields ("_turn_reasoning", "_anthropic_*") never leave the application as is.
        for (const QString &key : msg.keys()) {
            if (key.startsWith(QLatin1Char('_'))) msg.remove(key);
        }
        const bool isActiveToolTurn =
            msg.value("role").toString() == QLatin1String("assistant") &&
            i > lastUserIdx &&
            !msg.value("tool_calls").toArray().isEmpty();
        if (isActiveToolTurn && isOpenRouter && !turnDetails.isEmpty()) {
            // Carries signatures and encrypted reasoning that plain text cannot represent.
            msg.insert("reasoning_details", turnDetails);
        } else if (isActiveToolTurn && keepToolTurnReasoning && !turnReasoning.isEmpty()) {
            msg.insert(profile.provider == AiProviderType::Ollama ? "reasoning" : "reasoning_content", turnReasoning);
        } else if (wantsAllReasoning && msg.value("role").toString() == QLatin1String("assistant") &&
                   (!turnReasoning.isEmpty() || !tools.isEmpty())) {
            // Steps made by another model have no reasoning, but the field is still required.
            msg.insert("reasoning_content", turnReasoning.isEmpty() ? QStringLiteral("(нет записи рассуждений)") : turnReasoning);
        }
        if (profile.provider != AiProviderType::GigaChat) msg.remove("functions_state_id");
        if (dropForeignExtensions) {
            msg.remove("extra_content");
            msg.remove("provider_specific_fields");
        }
        // Guarantee every historical assistant tool_call carries a valid JSON object string in function.arguments
        // (strict upstream validators like OpenRouter/Meta/Google/OpenAI return HTTP 400 otherwise).
        if (msg.value("role").toString() == QLatin1String("assistant") && msg.value("tool_calls").isArray()) {
            const QJsonArray rawTcs = msg.value("tool_calls").toArray();
            QJsonArray cleanTcs;
            for (const QJsonValue &tcv : rawTcs) {
                QJsonObject tc = tcv.toObject();
                QJsonObject fn = tc.value("function").toObject();
                const QString fnName = fn.value("name").toString().trimmed();
                if (fnName.isEmpty()) continue;
                QString tcId = tc.value("id").toString().trimmed();
                if (tcId.isEmpty()) {
                    tcId = QStringLiteral("call_") + QUuid::createUuid().toString(QUuid::Id128).left(12);
                }
                tc.insert("id", tcId);
                tc.insert("type", QStringLiteral("function"));
                fn.insert("name", fnName);
                const QJsonValue rawArgsVal = fn.value("arguments");
                bool needsRewrite = !rawArgsVal.isString();
                if (!needsRewrite) {
                    const QString argStr = rawArgsVal.toString().trimmed();
                    const QJsonDocument chk = QJsonDocument::fromJson(argStr.toUtf8());
                    needsRewrite = argStr.isEmpty() || !chk.isObject();
                }
                if (needsRewrite) {
                    const QJsonObject recovered = parseToolArgsDetailed(rawArgsVal);
                    fn.insert("arguments", QString::fromUtf8(QJsonDocument(recovered).toJson(QJsonDocument::Compact)));
                }
                if (dropForeignExtensions) {
                    fn = QJsonObject{{"name", fn.value("name")}, {"arguments", fn.value("arguments")}};
                    tc = QJsonObject{{"id", tcId}, {"type", QStringLiteral("function")}};
                }
                tc.insert("function", fn);
                if (needsGeminiSignature && isActiveToolTurn && cleanTcs.isEmpty()) {
                    // Gemini 3+ rejects an open tool turn whose first call has no thought signature. Calls made
                    // by another model get the documented validator bypass.
                    QJsonObject extra = tc.value("extra_content").toObject();
                    QJsonObject google = extra.value("google").toObject();
                    if (google.value("thought_signature").toString().isEmpty()) {
                        google.insert("thought_signature", QLatin1String(kGeminiSkipSignature));
                        extra.insert("google", google);
                        tc.insert("extra_content", extra);
                    }
                }
                cleanTcs.append(tc);
            }
            if (!cleanTcs.isEmpty()) {
                msg.insert("tool_calls", cleanTcs);
            } else {
                msg.remove("tool_calls");
            }
        }
        preparedMessages.append(msg);
    }

    if (profile.provider == AiProviderType::GigaChat) preparedMessages = AiMessageDialect::toGigaChat(preparedMessages);

    // 2. Apply OpenRouter 3-breakpoint Prompt Caching (system + penultimate history message + last tool)
    //    for Anthropic Claude and Google Gemini models (~90% input cost reduction on multi-step agent turns).
    const bool openRouterCache = !isTest && options.enablePromptCaching &&
                                 profile.provider == AiProviderType::OpenRouter &&
                                 (mLow.contains("claude") || mLow.contains("anthropic/") || mLow.contains("gemini"));
    if (openRouterCache) {
        auto addCacheBreakpointToMsg = [](QJsonObject &msg, int minChars) -> bool {
            const QJsonValue contentVal = msg.value("content");
            if (contentVal.isString()) {
                const QString txt = contentVal.toString();
                if (txt.size() < minChars) return false;
                msg.insert("content", QJsonArray{
                    QJsonObject{
                        {"type", "text"},
                        {"text", txt},
                        {"cache_control", QJsonObject{{"type", "ephemeral"}}}
                    }
                });
                return true;
            }
            if (contentVal.isArray()) {
                QJsonArray arr = contentVal.toArray();
                for (int k = arr.size() - 1; k >= 0; --k) {
                    QJsonObject blk = arr[k].toObject();
                    if (blk.value("type").toString() == QLatin1String("text") &&
                        blk.value("text").toString().size() >= minChars) {
                        blk.insert("cache_control", QJsonObject{{"type", "ephemeral"}});
                        arr[k] = blk;
                        msg.insert("content", arr);
                        return true;
                    }
                }
            }
            return false;
        };

        if (!preparedMessages.isEmpty()) {
            QJsonObject firstMsg = preparedMessages[0].toObject();
            if (firstMsg.value("role").toString() == QLatin1String("system") &&
                addCacheBreakpointToMsg(firstMsg, 1000)) {
                preparedMessages[0] = firstMsg;
            }
        }
        if (preparedMessages.size() >= 3) {
            for (int i = preparedMessages.size() - 2; i >= 1; --i) {
                QJsonObject msg = preparedMessages[i].toObject();
                const QString role = msg.value("role").toString();
                if ((role == QLatin1String("user") || role == QLatin1String("tool")) &&
                    addCacheBreakpointToMsg(msg, 200)) {
                    preparedMessages[i] = msg;
                    break;
                }
            }
        }
    }

    const bool useStream = !isTest && options.enableStreaming &&
                           profile.provider != AiProviderType::GigaChat &&
                           profile.provider != AiProviderType::YandexGpt;

    QJsonObject body;
    body.insert("model", modelName);
    body.insert("messages", preparedMessages);

    // OpenAI strict o1/o3/o4 reasoning models reject custom `temperature` and require `max_completion_tokens`
    const bool isOpenAiReasoningNoTemp =
        (profile.provider == AiProviderType::OpenAI) &&
        (mLow == QLatin1String("o1") || mLow.startsWith("o1-") ||
         mLow == QLatin1String("o3") || mLow.startsWith("o3-") ||
         mLow.startsWith("o4-"));
    if (!isOpenAiReasoningNoTemp && profile.temperature >= 0.0) {
        body.insert("temperature", profile.temperature);
    }

    const int maxOut = (options.maxOutputTokens > 0) ? options.maxOutputTokens : profile.maxOutputTokens;
    if (!isTest && maxOut > 0) {
        if (profile.provider == AiProviderType::OpenAI &&
            (isOpenAiReasoningNoTemp || mLow.contains(QRegularExpression(QStringLiteral("gpt-[5-9]"))))) {
            body.insert("max_completion_tokens", maxOut);
        } else {
            body.insert("max_tokens", maxOut);
        }
    }

    // 3. Per-provider Reasoning / Thinking depth control (Russian, direct Chinese, local, and global servers)
    if (!isTest && options.reasoningEffort != AiReasoningEffort::Auto) {
        const AiReasoningEffort eff = options.reasoningEffort;
        const QString effortStr =
            (eff == AiReasoningEffort::Low) ? QStringLiteral("low")
            : (eff == AiReasoningEffort::Medium) ? QStringLiteral("medium")
            : (eff == AiReasoningEffort::High) ? QStringLiteral("high")
            : QStringLiteral("none");

        if (profile.provider == AiProviderType::OpenRouter) {
            if (eff == AiReasoningEffort::Off) {
                body.insert("reasoning", QJsonObject{{"enabled", false}});
            } else {
                body.insert("reasoning", QJsonObject{{"effort", effortStr}});
            }
        } else if (isDashScope) {
            // Alibaba Cloud DashScope (Qwen3 / Qwen-Plus / Qwen3.5) direct OpenAI-compatible mode
            if (eff == AiReasoningEffort::Off) {
                body.insert("enable_thinking", false);
            } else {
                const int budget = (eff == AiReasoningEffort::Low) ? 1024
                                   : (eff == AiReasoningEffort::Medium) ? 4096 : 12000;
                body.insert("enable_thinking", true);
                body.insert("thinking_budget", budget);
            }
        } else if (isMoonshot && !mLow.contains(QLatin1String("k2"))) {
            // Kimi K3: thinking is always on, the depth has the levels low, high and max.
            body.insert("reasoning_effort", eff == AiReasoningEffort::Off || eff == AiReasoningEffort::Low ? "low" : "high");
        } else if (isDeepSeekDirect || isZhipu || isMoonshot) {
            // Direct Chinese APIs: DeepSeek (api.deepseek.com), Zhipu GLM (open.bigmodel.cn), Moonshot Kimi (api.moonshot.cn)
            if (eff == AiReasoningEffort::Off) {
                body.insert("thinking", QJsonObject{{"type", "disabled"}});
            } else {
                body.insert("thinking", QJsonObject{{"type", "enabled"}});
                body.insert("reasoning_effort", effortStr);
            }
        } else if (profile.provider == AiProviderType::Ollama) {
            body.insert("reasoning_effort", effortStr); // /v1 ignores the native "think" field
        } else if (profile.provider == AiProviderType::LmStudioOrVllm) {
            if (eff == AiReasoningEffort::Off &&
                (mLow.contains("qwen") || mLow.contains("deepseek") || mLow.contains("glm"))) {
                body.insert("chat_template_kwargs", QJsonObject{{"enable_thinking", false}});
            } else {
                body.insert("reasoning_effort", effortStr);
            }
        } else if (profile.provider == AiProviderType::YandexGpt) {
            if (eff == AiReasoningEffort::Off && mLow.contains("qwen")) {
                body.insert("enable_thinking", false);
            } else {
                body.insert("reasoning_effort", effortStr);
            }
        } else {
            // GigaChat (3.5/4 Reasoning), OpenAI (GPT-5/o3/o4), Google Gemini, or generic OpenAI-compatible gateway
            const QString value = eff == AiReasoningEffort::Off ? reasoningOffEffort(profile.provider, mLow) : effortStr;
            if (!value.isEmpty()) body.insert("reasoning_effort", value);
        }
    }

    if (!isTest && (profile.provider == AiProviderType::OpenRouter || urlLow.contains("openrouter.ai")) &&
        (options.openRouterDenyDataCollection || options.openRouterStrictZdr)) {
        QJsonObject provRouting;
        if (options.openRouterDenyDataCollection) {
            provRouting.insert("data_collection", "deny");
        }
        if (options.openRouterStrictZdr) {
            provRouting.insert("zdr", true);
        }
        body.insert("provider", provRouting);
    }

    if (useStream) {
        body.insert("stream", true);
        // A server that does not know it answers 400 and is then asked without it.
        body.insert("stream_options", QJsonObject{{"include_usage", true}});
    }

    if (!tools.isEmpty()) {
        if (profile.provider == AiProviderType::GigaChat) {
            QJsonArray functions;
            for (const QJsonValue &v : tools) {
                functions.append(v.toObject().value("function").toObject());
            }
            body.insert("functions", functions);
            body.insert("function_call", "auto");
        } else {
            QJsonArray preparedTools = tools;
            if (openRouterCache && !preparedTools.isEmpty()) {
                QJsonObject lastTool = preparedTools.last().toObject();
                lastTool.insert("cache_control", QJsonObject{{"type", "ephemeral"}});
                preparedTools[preparedTools.size() - 1] = lastTool;
            }
            body.insert("tools", preparedTools);
            body.insert("tool_choice", "auto");
        }
    }
    return body;
}

void AiLlmClient::sendOpenAiCompatible(const AiProviderProfile &profile,
                                       const QJsonArray &messages,
                                       const QJsonArray &tools,
                                       const QString &overrideBearerToken,
                                       bool isTest,
                                       const AiChatOptions &options,
                                       std::shared_ptr<ChatRun> run)
{
    QString endpoint = profile.baseUrl.trimmed();
    while (endpoint.endsWith('/')) endpoint.chop(1);
    if (endpoint.isEmpty() || profile.model.trimmed().isEmpty()) {
        const QString msg = QStringLiteral("Укажите URL и имя модели в настройках провайдера.");
        if (isTest) emit testFinished(false, msg);
        else emit chatFinished(AiLlmResponse{false, msg, {}, {}, {}, {}});
        return;
    }
    if (!endpoint.endsWith("/chat/completions")) {
        endpoint += "/chat/completions";
    }

    const bool useStream = !isTest && options.enableStreaming &&
                           profile.provider != AiProviderType::GigaChat &&
                           profile.provider != AiProviderType::YandexGpt;

    QList<QPair<QString, QString>> headers{
        {"Content-Type", "application/json"},
        {"Accept", useStream ? "text/event-stream, application/json" : "application/json"}
    };

    const QString token = !overrideBearerToken.isEmpty() ? overrideBearerToken : profile.apiKey.trimmed();
    if (!token.isEmpty()) {
        if (profile.provider == AiProviderType::YandexGpt &&
            !token.startsWith("Bearer ", Qt::CaseInsensitive) &&
            !token.startsWith("Api-Key ", Qt::CaseInsensitive)) {
            headers.emplaceBack(QStringLiteral("Authorization"), QStringLiteral("Api-Key ") + token);
        } else if (token.startsWith("Bearer ", Qt::CaseInsensitive) || token.startsWith("Api-Key ", Qt::CaseInsensitive)) {
            headers.emplaceBack(QStringLiteral("Authorization"), token);
        } else {
            headers.emplaceBack(QStringLiteral("Authorization"), QStringLiteral("Bearer ") + token);
        }
    }

    if (profile.provider == AiProviderType::YandexGpt && !profile.extraParam.trimmed().isEmpty()) {
        headers.emplaceBack(QStringLiteral("OpenAI-Project"), profile.extraParam.trimmed());
        headers.emplaceBack(QStringLiteral("x-folder-id"), profile.extraParam.trimmed());
    }
    if (profile.provider == AiProviderType::OpenRouter) {
        const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
        headers.emplaceBack(QStringLiteral("HTTP-Referer"), id.httpReferer);
        headers.emplaceBack(QStringLiteral("X-Title"), id.httpTitle);
    }

    if (!run) {
        run = std::make_shared<ChatRun>();
        run->profile = profile;
        run->messages = messages;
        run->tools = tools;
        run->options = options;
        run->clock.start();
        run->bearerToken = overrideBearerToken;
    }
    auto adaptation = std::make_shared<ParameterAdaptation>();
    adaptation->cacheKey = learnedLimitsKey(profile);
    const int waitLimitMs = isTest ? 120000 : timeoutSetting(options.firstTokenTimeoutMs, "AICORE_LLM_FIRST_TOKEN_TIMEOUT_MS",
                                                             useStream ? 300000 : 600000);
    const int idleLimitMs = isTest ? 120000 : timeoutSetting(options.streamIdleTimeoutMs, "AICORE_LLM_STREAM_IDLE_TIMEOUT_MS", 120000);
    auto progress = std::make_shared<StreamProgress>(waitLimitMs, idleLimitMs);
    const qint64 startedMs = run->clock.elapsed();
    auto finish = [this, run, adaptation, progress, startedMs](const AiLlmResponse &response) {
        const qint64 firstToken = progress->firstTokenMs.load();
        if (run->meta.timeToFirstTokenMs < 0 && firstToken >= 0) run->meta.timeToFirstTokenMs = startedMs + firstToken;
        run->meta.idleTimeout = run->meta.idleTimeout || progress->timedOut.load();
        run->meta.httpAttempts += adaptation->httpAttempts;
        run->meta.capabilityFallbackUsed = run->meta.capabilityFallbackUsed || !adaptation->tried.isEmpty();
        for (const QString &id : adaptation->applied) {
            if (!run->meta.adaptedParameters.contains(id)) run->meta.adaptedParameters.append(id);
        }
        finishChatRun(run, response);
    };

    BodyBuilder bodyBuilder = [profile, messages, tools, isTest, options, adaptation]() -> QByteArray {
        QJsonObject body = AiLlmClient::buildOpenAiChatBody(profile, messages, tools, isTest, options);
        applyLearnedLimits(body, adaptation->cacheKey, adaptation->applied);
        return QJsonDocument(body).toJson(QJsonDocument::Compact);
    };
    adaptation->chatDialect = true;
    AiChatOptions withReasoning = options;
    withReasoning.echoAllReasoning = true;
    adaptation->bodyWithReasoning = [profile, messages, tools, isTest, withReasoning]() {
        return AiLlmClient::buildOpenAiChatBody(profile, messages, tools, isTest, withReasoning);
    };

    ChunkCallback chunkCb;
    StreamFlushCallback onStreamEnd;
    if (useStream) {
        QPointer<AiLlmClient> self(this);
        const quint64 expectedGen = mRequestGen + 1;
        auto sseBuf = std::make_shared<QByteArray>();
        auto seenToolNames = std::make_shared<QSet<int>>();
        auto coalescer = std::make_shared<SseDeltaCoalescer>();
        coalescer->self = self;
        coalescer->expectedGen = expectedGen;
        chunkCb = [self, expectedGen, sseBuf, seenToolNames, coalescer, progress](const QByteArray &chunk) {
            progress->append(chunk);
            sseBuf->append(chunk);
            for (;;) {
                const int nl = sseBuf->indexOf('\n');
                if (nl < 0) break;
                QByteArray line = sseBuf->left(nl).trimmed();
                sseBuf->remove(0, nl + 1);
                if (!line.startsWith("data:")) continue;
                const QByteArray payload = line.mid(5).trimmed();
                if (payload == "[DONE]") {
                    coalescer->flush(true); // the connection may stay open, onStreamEnd is not guaranteed
                    progress->stage.store(StreamProgress::Closed);
                }
                if (payload.isEmpty() || payload == "[DONE]") continue;
                const QJsonDocument d = QJsonDocument::fromJson(payload);
                if (!d.isObject()) continue;
                const QJsonArray choices = d.object().value("choices").toArray();
                if (choices.isEmpty()) continue;
                const QJsonObject delta = choices.first().toObject().value("delta").toObject();
                const QString txt = AiMessageDialect::contentText(delta.value("content"));
                if (!txt.isEmpty()) {
                    progress->token(true);
                    coalescer->pushContent(txt);
                }
                QString rTxt;
                if (delta.value("reasoning").isString()) rTxt = delta.value("reasoning").toString();
                else if (delta.value("reasoning_content").isString()) rTxt = delta.value("reasoning_content").toString();
                else if (delta.value("reasoning_details").isArray()) {
                    for (const QJsonValue &rv : delta.value("reasoning_details").toArray()) {
                        const QJsonObject ro = rv.toObject();
                        const QString part = ro.value("text").isString() ? ro.value("text").toString() : ro.value("summary").toString();
                        if (!part.isEmpty()) rTxt += part;
                    }
                }
                if (!rTxt.isEmpty()) {
                    progress->token(false);
                    coalescer->pushReasoning(rTxt);
                }
                const QJsonArray toolDeltas = delta.value("tool_calls").toArray();
                if (!toolDeltas.isEmpty()) progress->token(true);
                if (!choices.first().toObject().value("finish_reason").toString().isEmpty()) {
                    coalescer->flush(true);
                    progress->stage.store(StreamProgress::Finished);
                }
                for (const QJsonValue &tcv : toolDeltas) {
                    const QJsonObject tco = tcv.toObject();
                    const int idx = tco.value("index").toInt(0);
                    const QString tName = tco.value("function").toObject().value("name").toString();
                    if (!tName.isEmpty() && !seenToolNames->contains(idx) && self) {
                        seenToolNames->insert(idx);
                        coalescer->flush(true);
                        QMetaObject::invokeMethod(self, [self, expectedGen, tName]() {
                            if (self && self->mRequestGen == expectedGen) emit self->streamToolCallStarted(tName);
                        }, Qt::QueuedConnection);
                    }
                }
            }
        };
        onStreamEnd = [coalescer]() {
            coalescer->flush(true);
        };
    }

    sendHttpAsync(
        "POST",
        endpoint,
        headers,
        QByteArray(),
        profile.ignoreSslErrors,
        [this, isTest, useStream, finish, tools, profile](const HttpResult &r) {
            if (!r.transportOk) {
                const QString msg = QStringLiteral("Сетевая ошибка: %1").arg(r.error);
                if (isTest) emit testFinished(false, msg);
                else finish(AiLlmResponse{false, msg, {}, {}, {}, {}});
                return;
            }
            if (r.statusCode < 200 || r.statusCode >= 300) {
                const QString msg = formatHttpErrorForUser(r.statusCode, r.body) + retiredModelHint(profile, r.statusCode);
                if (isTest) emit testFinished(false, msg);
                else finish(AiLlmResponse{false, msg, {}, {}, {}, {}});
                return;
            }
            const QString cut = interruptedBodyError(r, useStream);
            if (!cut.isEmpty()) {
                if (isTest) emit testFinished(false, cut);
                else finish(noAnswer(cut));
                return;
            }
            const QByteArray trimmed = r.body.trimmed();
            const bool isSsePayload = useStream &&
                (trimmed.startsWith("data:") || trimmed.startsWith(":") || trimmed.contains("\ndata:"));
            AiLlmResponse parsed = isSsePayload
                ? parseOpenAiSseStream(r.body)
                : parseOpenAiResponse(r.body);
            if (!isTest) readTextToolCalls(parsed, tools);
            if (isTest) {
                emit testFinished(parsed.ok, parsed.ok
                    ? QStringLiteral("Подключение успешно! Ответ модели: %1").arg(parsed.content.left(120))
                    : parsed.error);
            } else {
                finish(parsed);
            }
        },
        std::move(chunkCb),
        isTest ? 0 : 3,
        std::move(bodyBuilder),
        std::move(onStreamEnd),
        adaptation,
        progress);
}

namespace {

/// Reads `usage` in the dialects met behind OpenAI-compatible URLs, including the native Gemini `usageMetadata`.
AiTokenUsage parseOpenAiUsage(const QJsonObject &u)
{
    auto first = [&u](std::initializer_list<const char *> names) {
        for (const char *name : names) {
            const int n = u.value(QLatin1String(name)).toInt(0);
            if (n > 0) return n;
        }
        return 0;
    };
    AiTokenUsage usage;
    usage.promptTokens = first({"prompt_tokens", "input_tokens", "promptTokenCount", "prompt_token_count"});
    usage.completionTokens = first({"completion_tokens", "output_tokens"});
    if (usage.completionTokens == 0) {
        usage.completionTokens = first({"candidatesTokenCount", "candidates_token_count"}) +
                                 first({"thoughtsTokenCount", "thoughts_token_count"});
    }
    usage.totalTokens = first({"total_tokens", "totalTokenCount", "total_token_count"});
    if (usage.totalTokens == 0) usage.totalTokens = usage.promptTokens + usage.completionTokens;
    usage.cachedTokens = first({"prompt_cache_hit_tokens", "cached_content_token_count", "cachedContentTokenCount",
                                "cache_read_input_tokens", "cached_tokens"});
    for (const char *details : {"prompt_tokens_details", "input_tokens_details"}) {
        usage.cachedTokens = qMax(usage.cachedTokens,
                                  u.value(QLatin1String(details)).toObject().value("cached_tokens").toInt(0));
    }
    if (u.value("cost").isDouble()) {
        usage.costUsd = u.value("cost").toDouble(-1.0);
    }
    return usage;
}

QJsonObject usageObject(const QJsonObject &root)
{
    for (const char *key : {"usage", "usageMetadata", "usage_metadata"}) {
        const QJsonObject u = root.value(QLatin1String(key)).toObject();
        if (!u.isEmpty()) return u;
    }
    return {};
}

/// Error text of a payload in any of the shapes servers use, or an empty string.
QString providerErrorText(const QJsonObject &root)
{
    const QJsonValue error = root.value("error");
    if (error.isString()) return error.toString().trimmed();
    const bool errorObject = root.value("object").toString() == QLatin1String("error");
    const QJsonObject o = error.isObject() ? error.toObject() : errorObject ? root : QJsonObject();
    if (o.isEmpty()) return QString();
    for (const char *key : {"message", "detail", "type"}) {
        const QString text = o.value(QLatin1String(key)).toString().trimmed();
        if (!text.isEmpty()) return text;
    }
    return QString();
}

/// The connection closed inside the arguments of a tool call. Such a call must never run.
QString cutToolCallError()
{
    return QStringLiteral("Поток закрылся посреди вызова инструмента, вызов не выполнен. Повторите запрос.");
}

/// Interprets a chat completion object. The SSE parser reassembles the same object from deltas first, so both
/// delivery modes give identical results.
AiLlmResponse interpretOpenAiCompletion(const QJsonObject &root, const QByteArray &raw, bool streamed)
{
    const QString errMsg = providerErrorText(root);
    if (!errMsg.isEmpty()) {
        return AiLlmResponse{false, QStringLiteral("Ошибка API: %1").arg(errMsg), {}, {}, {}};
    }

    const QJsonArray choices = root.value("choices").toArray();
    if (choices.isEmpty()) {
        return AiLlmResponse{false, QStringLiteral("Пустой ответ модели: %1").arg(QString::fromUtf8(raw.left(400))), {}, {}, {}};
    }

    const QJsonObject firstChoice = choices.first().toObject();
    const QString finishReason = firstChoice.value("finish_reason").toString();
    QJsonObject message = firstChoice.value("message").toObject();
    AiLlmResponse res;
    res.ok = true;
    QString thinkingParts;
    if (message.value("content").isArray()) {
        message.insert("content", AiMessageDialect::contentText(message.value("content"), &thinkingParts));
    }
    // Templates that put "<think>" into the prompt leave only the closing tag in the answer.
    const QString rawContent = message.value("content").toString();
    const int thinkEnd = rawContent.indexOf(QLatin1String("</think>"), 0, Qt::CaseInsensitive);
    const int thinkStart = rawContent.indexOf(QLatin1String("<think>"), 0, Qt::CaseInsensitive);
    if (thinkEnd >= 0 && (thinkStart < 0 || thinkStart > thinkEnd) && !rawContent.left(thinkEnd).contains(QLatin1Char('`'))) {
        message.insert("content", QStringLiteral("<think>") + rawContent);
    }
    res.content = message.value("content").toString().trimmed();
    if (res.content.isEmpty()) {
        const QString refusal = message.value("refusal").toString().trimmed();
        if (!refusal.isEmpty()) {
            res.content = refusal;
        }
    }

    const QJsonArray toolCalls = message.value("tool_calls").toArray();
    QJsonArray normToolCalls;
    for (const QJsonValue &tcVal : toolCalls) {
        const QJsonObject tc = tcVal.toObject();
        const QJsonObject fn = tc.value("function").toObject();
        const QString fnName = fn.value("name").toString().trimmed();
        if (fnName.isEmpty()) {
            continue;
        }
        AiToolCall call;
        call.id = tc.value("id").toString().trimmed();
        if (call.id.isEmpty()) {
            call.id = "call_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
        }
        call.name = fnName;
        call.arguments = parseToolArgsDetailed(fn.value("arguments"), &call.argumentsParseFailed, &call.rawArgumentsSnippet);
        res.toolCalls.append(call);

        // Preserve any provider-specific extension fields on tc (e.g. extra_content / thought_signature),
        // while guaranteeing valid id, type, name, and compact valid JSON string in function.arguments.
        QJsonObject normTc = tc;
        normTc.insert("id", call.id);
        normTc.insert("type", QStringLiteral("function"));
        QJsonObject normFn = fn;
        normFn.insert("name", call.name);
        normFn.insert("arguments", QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Compact)));
        normTc.insert("function", normFn);
        normToolCalls.append(normTc);
    }
    if (!normToolCalls.isEmpty()) {
        message.insert("tool_calls", normToolCalls);
    } else if (message.contains("tool_calls")) {
        message.remove("tool_calls");
    }

    if (res.toolCalls.isEmpty() && message.contains("function_call") && message.value("function_call").isObject()) {
        const QJsonObject fc = message.value("function_call").toObject();
        const QString fcName = fc.value("name").toString().trimmed();
        if (!fcName.isEmpty()) {
            AiToolCall call;
            call.id = "giga_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
            call.name = fcName;
            call.arguments = parseToolArgsDetailed(fc.value("arguments"), &call.argumentsParseFailed, &call.rawArgumentsSnippet);
            res.toolCalls.append(call);

            QJsonArray normCalls;
            normCalls.append(QJsonObject{
                {"id", call.id},
                {"type", "function"},
                {"function", QJsonObject{
                    {"name", call.name},
                    {"arguments", QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Compact))}
                }}
            });
            message.insert("tool_calls", normCalls);
        }
    }

    // Always extract reasoning/thinking even when tool_calls are present so UI can show why the model acts
    {
        QString rTxt = message.value("reasoning").toString().trimmed();
        if (rTxt.isEmpty()) rTxt = message.value("reasoning_content").toString().trimmed();
        if (rTxt.isEmpty() && message.value("reasoning_details").isArray()) {
            QStringList rParts;
            for (const QJsonValue &rv : message.value("reasoning_details").toArray()) {
                const QJsonObject ro = rv.toObject();
                const QString part = ro.value("text").isString() ? ro.value("text").toString().trimmed()
                                                                 : ro.value("summary").toString().trimmed();
                if (!part.isEmpty()) rParts << part;
            }
            rTxt = rParts.join(QStringLiteral("\n")).trimmed();
        }
        if (rTxt.isEmpty()) rTxt = thinkingParts.trimmed();
        res.reasoning = rTxt;
    }

    // Extract inline <think>...</think> blocks (GigaChat Reasoning, Ollama Qwen3/DeepSeek-R1, vLLM)
    const bool hadInlineThinking = res.content.contains(QStringLiteral("<think>"), Qt::CaseInsensitive);
    if (hadInlineThinking) {
        static const QRegularExpression thinkRe(
            QStringLiteral("<think>([\\s\\S]*?)</think>"),
            QRegularExpression::CaseInsensitiveOption);
        QStringList extracted;
        auto it = thinkRe.globalMatch(res.content);
        while (it.hasNext()) {
            const QString t = it.next().captured(1).trimmed();
            if (!t.isEmpty()) extracted << t;
        }
        res.content.remove(thinkRe);
        const int unclosedIdx = res.content.indexOf(QStringLiteral("<think>"), 0, Qt::CaseInsensitive);
        if (unclosedIdx >= 0) {
            const QString tailThink = res.content.mid(unclosedIdx + 7).trimmed();
            if (!tailThink.isEmpty()) extracted << tailThink;
            res.content = res.content.left(unclosedIdx);
        }
        res.content = res.content.trimmed();
        if (!extracted.isEmpty()) {
            if (!res.reasoning.isEmpty()) res.reasoning += QStringLiteral("\n");
            res.reasoning += extracted.join(QStringLiteral("\n"));
        }
        message.insert("content", res.content);
    }

    AiLlmClient::applyFinishReason(res, finishReason, res.content.isEmpty() || hadInlineThinking ? res.content
                                                                                    : message.value("content").toString());
    if (res.content.isEmpty() && res.toolCalls.isEmpty()) {
        if (!res.reasoning.isEmpty()) {
            res.usage = parseOpenAiUsage(usageObject(root));
            if (!res.incompleteReason.isEmpty()) return reasoningOnlyResponse(res, finishReason);
            res.content = res.reasoning;
            res.reasoning.clear();
        } else {
            const bool again = finishReason.isEmpty() || finishReason == QLatin1String("stop");
            return noAnswer(
                (streamed ? QStringLiteral("Модель вернула пустой поток (finish_reason=%1). Попробуйте повторить запрос.")
                          : QStringLiteral("Модель вернула пустой ответ (finish_reason=%1). Попробуйте повторить запрос или очистить чат."))
                    .arg(finishReason.isEmpty() ? QStringLiteral("unknown") : finishReason),
                parseOpenAiUsage(usageObject(root)), again);
        }
    }

    // Kept privately; buildOpenAiChatBody decides whether the provider gets it back.
    const QJsonArray details = message.value("reasoning_details").toArray();
    message.remove("reasoning");
    message.remove("reasoning_content");
    message.remove("reasoning_details");
    if (!res.reasoning.isEmpty()) message.insert("_turn_reasoning", res.reasoning);
    if (!res.toolCalls.isEmpty()) {
        if (!details.isEmpty()) message.insert(QLatin1String(kReasoningDetailsKey), details);
    }
    message.insert("role", "assistant");
    if (streamed || !res.content.isEmpty()) message.insert("content", res.content);
    res.rawAssistantMessage = message;
    res.usage = parseOpenAiUsage(usageObject(root));
    return res;
}

/// Turns calls written as text into ordinary tool calls, so that they pass the same access checks and confirmations.
void readTextToolCalls(AiLlmResponse &res, const QJsonArray &tools)
{
    if (!res.ok || !res.toolCalls.isEmpty()) return;
    QString clean;
    res.toolCalls = AiMessageDialect::textToolCalls(res.verbatimContent.isEmpty() ? res.content : res.verbatimContent, tools,
                                                    &clean, &res.unofferedToolCall);
    if (res.toolCalls.isEmpty()) return;
    res.content = clean;
    QJsonArray calls;
    for (const AiToolCall &call : res.toolCalls) {
        calls.append(QJsonObject{
            {"id", call.id},
            {"type", "function"},
            {"function", QJsonObject{{"name", call.name},
                                     {"arguments", QString::fromUtf8(QJsonDocument(call.arguments).toJson(QJsonDocument::Compact))}}}});
    }
    res.rawAssistantMessage.insert("content", clean);
    res.rawAssistantMessage.insert("tool_calls", calls);
}

} // namespace

AiLlmResponse AiLlmClient::parseOpenAiResponse(const QByteArray &raw)
{
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return AiLlmResponse{false, QStringLiteral("Некорректный JSON: %1").arg(parseErr.errorString()), {}, {}, {}};
    }
    return interpretOpenAiCompletion(doc.object(), raw, false);
}

AiLlmResponse AiLlmClient::parseOpenAiSseStream(const QByteArray &rawSse)
{
    const QByteArray trimmedAll = rawSse.trimmed();
    if (trimmedAll.startsWith('{') && !trimmedAll.contains("\ndata:")) {
        return parseOpenAiResponse(rawSse);
    }

    QString content;
    QString refusal;
    QString reasoning;
    QString finishReason;
    QString apiError;
    QJsonObject usage;
    QJsonObject messageExtra;
    QJsonArray reasoningDetails;
    ToolCallAssembler tools;
    bool finished = false;

    const QList<QByteArray> lines = rawSse.split('\n');
    for (QByteArray line : lines) {
        line = line.trimmed();
        if (!line.startsWith("data:")) continue;
        const QByteArray payload = line.mid(5).trimmed();
        if (payload == "[DONE]") finished = true;
        if (payload.isEmpty() || payload == "[DONE]") continue;

        const QJsonDocument doc = QJsonDocument::fromJson(payload);
        if (!doc.isObject()) continue;
        const QJsonObject root = doc.object();

        const QString errorText = providerErrorText(root);
        if (!errorText.isEmpty()) apiError = errorText;
        mergeNonEmpty(usage, usageObject(root));

        const QJsonArray choices = root.value("choices").toArray();
        if (choices.isEmpty()) continue;
        const QJsonObject c0 = choices.first().toObject();
        if (!c0.value("finish_reason").toString().isEmpty()) {
            finishReason = c0.value("finish_reason").toString();
        }
        const QJsonObject delta = c0.value("delta").toObject();
        QString thinkingPart;
        content += AiMessageDialect::contentText(delta.value("content"), &thinkingPart);
        reasoning += thinkingPart;
        refusal += delta.value("refusal").toString();
        const QJsonArray detailFragments = delta.value("reasoning_details").toArray();
        if (delta.value("reasoning").isString()) {
            reasoning += delta.value("reasoning").toString();
        } else if (delta.value("reasoning_content").isString()) {
            reasoning += delta.value("reasoning_content").toString();
        } else {
            for (const QJsonValue &rv : detailFragments) {
                const QJsonObject ro = rv.toObject();
                reasoning += ro.value("text").isString() ? ro.value("text").toString() : ro.value("summary").toString();
            }
        }
        appendReasoningDetails(reasoningDetails, detailFragments);
        if (delta.value("extra_content").isObject()) {
            mergeNonEmpty(messageExtra, delta.value("extra_content").toObject());
        }
        for (const QJsonValue &tcv : delta.value("tool_calls").toArray()) {
            tools.add(tcv.toObject());
        }
    }

    // A provider error in the middle of a stream leaves a cut answer: running its half-built tool calls or
    // showing it as complete would be wrong.
    if (!apiError.isEmpty() && (finishReason.isEmpty() || finishReason == QLatin1String("error"))) {
        return AiLlmResponse{false, QStringLiteral("Ошибка API: %1").arg(apiError), {}, {}, {}, parseOpenAiUsage(usage)};
    }

    QJsonObject message{{"role", "assistant"}, {"content", content}};
    if (!refusal.isEmpty()) message.insert("refusal", refusal);
    if (!reasoning.isEmpty()) message.insert("reasoning", reasoning);
    if (!reasoningDetails.isEmpty()) message.insert("reasoning_details", reasoningDetails);
    if (!messageExtra.isEmpty()) message.insert("extra_content", messageExtra);
    const QJsonArray toolCalls = tools.toolCalls();
    if (!toolCalls.isEmpty()) message.insert("tool_calls", toolCalls);
    if (finishReason.isEmpty() && !finished) {
        for (const QJsonValue &v : toolCalls) {
            const QString args = v.toObject().value("function").toObject().value("arguments").toString();
            if (!QJsonDocument::fromJson(args.toUtf8()).isObject()) {
                return noAnswer(cutToolCallError(), parseOpenAiUsage(usage));
            }
        }
        finishReason = QStringLiteral("stream_interrupted");
    }
    return interpretOpenAiCompletion(
        QJsonObject{{"choices", QJsonArray{QJsonObject{{"finish_reason", finishReason}, {"message", message}}}},
                    {"usage", usage}},
        rawSse, true);
}

QJsonObject AiLlmClient::convertOpenAiToAnthropicBody(const AiProviderProfile &profile,
                                                      const QJsonArray &messages,
                                                      const QJsonArray &tools,
                                                      bool enablePromptCaching,
                                                      const AiChatOptions &options)
{
    QString systemText;
    QJsonArray anthropicMessages;

    for (const QJsonValue &v : AiMessageDialect::acceptableCallIds(groupToolResults(messages), false)) {
        const QJsonObject m = v.toObject();
        const QString role = m.value("role").toString();

        if (role == "system") {
            if (!systemText.isEmpty()) systemText += "\n\n";
            systemText += AiMessageDialect::contentText(m.value("content"));
            continue;
        }
        if (role == "user") {
            QJsonArray userBlocks;
            const QJsonValue contentVal = m.value("content");
            if (contentVal.isArray()) {
                for (const QJsonValue &partVal : contentVal.toArray()) {
                    const QJsonObject part = partVal.toObject();
                    const QString pType = part.value("type").toString();
                    if (pType == "text") {
                        const QString t = part.value("text").toString();
                        if (!t.isEmpty()) userBlocks.append(QJsonObject{{"type", "text"}, {"text", t}});
                    } else if (pType == "image_url") {
                        const QString url = part.value("image_url").toObject().value("url").toString();
                        // Parse data:<mime>;base64,<data>
                        const int base64Pos = url.indexOf(QStringLiteral(";base64,"));
                        if (url.startsWith(QStringLiteral("data:")) && base64Pos > 5) {
                            const QString mediaType = url.mid(5, base64Pos - 5);
                            const QString b64Data = url.mid(base64Pos + 8);
                            userBlocks.append(QJsonObject{
                                {"type", "image"},
                                {"source", QJsonObject{
                                    {"type", "base64"},
                                    {"media_type", mediaType},
                                    {"data", b64Data}
                                }}
                            });
                        }
                    }
                }
            } else {
                const QString t = contentVal.toString();
                if (!t.isEmpty()) userBlocks.append(QJsonObject{{"type", "text"}, {"text", t}});
            }

            if (userBlocks.isEmpty()) continue;

            // Merge consecutive user messages (e.g., tool_result followed by Vision image user message)
            if (!anthropicMessages.isEmpty()) {
                QJsonObject last = anthropicMessages.last().toObject();
                if (last.value("role").toString() == "user") {
                    QJsonArray merged;
                    if (last.value("content").isArray()) {
                        merged = last.value("content").toArray();
                    } else {
                        merged.append(QJsonObject{{"type", "text"}, {"text", last.value("content").toString()}});
                    }
                    for (const QJsonValue &b : userBlocks) merged.append(b);
                    last.insert("content", merged);
                    anthropicMessages[anthropicMessages.size() - 1] = last;
                    continue;
                }
            }
            anthropicMessages.append(QJsonObject{
                {"role", "user"},
                {"content", userBlocks}
            });
            continue;
        }
        if (role == "assistant") {
            const QJsonArray blocks = anthropicAssistantBlocks(m);
            if (!blocks.isEmpty()) {
                anthropicMessages.append(QJsonObject{{"role", "assistant"}, {"content", blocks}});
            }
            continue;
        }
        if (role == "tool") {
            QJsonObject trBlock{
                {"type", "tool_result"},
                {"tool_use_id", m.value("tool_call_id").toString()},
                {"content", m.value("content").toString()}
            };
            if (!anthropicMessages.isEmpty()) {
                QJsonObject last = anthropicMessages.last().toObject();
                if (last.value("role").toString() == "user" && last.value("content").isArray()) {
                    QJsonArray arr = last.value("content").toArray();
                    arr.append(trBlock);
                    last.insert("content", arr);
                    anthropicMessages[anthropicMessages.size() - 1] = last;
                    continue;
                }
            }
            anthropicMessages.append(QJsonObject{
                {"role", "user"},
                {"content", QJsonArray{trBlock}}
            });
        }
    }

    QJsonObject body;
    body.insert("model", profile.model.trimmed());
    const int userMaxOut = (options.maxOutputTokens > 0) ? options.maxOutputTokens : profile.maxOutputTokens;
    const AiReasoningEffort eff = options.reasoningEffort;
    const ClaudeGeneration gen = parseClaudeGeneration(profile.model);
    const bool wantsThinking = gen.supportsThinking() &&
        (eff == AiReasoningEffort::Low || eff == AiReasoningEffort::Medium || eff == AiReasoningEffort::High);
    bool thinkingActive = false;
    bool replayThinking = true;
    // Claude 3 (Opus, Sonnet, Haiku) cannot produce more than 4096 tokens, everything later handles 8192.
    int defaultMaxTokens = gen.known() && gen.version < 305 ? 4096 : 8192;

    if (gen.adaptiveThinking()) {
        // Adaptive models accept a history without thinking blocks, so an effort change in the middle of a
        // tool turn needs no special care. The visible summary has to be requested explicitly since 4.7.
        if (wantsThinking) {
            thinkingActive = true;
            body.insert("thinking", QJsonObject{{"type", "adaptive"}, {"display", "summarized"}});
            body.insert("output_config", QJsonObject{{"effort",
                eff == AiReasoningEffort::Low ? "low" : eff == AiReasoningEffort::Medium ? "medium" : "high"}});
            defaultMaxTokens = eff == AiReasoningEffort::High ? 32000 : 16000; // shared by thinking and answer
        } else if (eff == AiReasoningEffort::Off && gen.thinksByDefault()) {
            if (gen.canDisableThinking()) {
                body.insert("thinking", QJsonObject{{"type", "disabled"}});
                replayThinking = false;
            } else {
                thinkingActive = true;
                body.insert("output_config", QJsonObject{{"effort", "low"}});
            }
        } else {
            thinkingActive = gen.thinksByDefault();
            replayThinking = thinkingActive;
        }
        if (userMaxOut > 0) defaultMaxTokens = userMaxOut;
    } else {
        // A tool loop that began without signed thinking cannot be continued with thinking enabled:
        // finish it in plain mode, the next user question gets thinking again.
        thinkingActive = wantsThinking && !openToolTurnLacksThinking(anthropicMessages);
        // Unknown names (corporate proxies) may think on their own, so in Auto keep what they signed.
        replayThinking = thinkingActive || (eff == AiReasoningEffort::Auto && !gen.known());
        if (thinkingActive) {
            const int budget = (eff == AiReasoningEffort::Low) ? 1024
                               : (eff == AiReasoningEffort::Medium) ? 4096 : 10000;
            body.insert("thinking", QJsonObject{{"type", "enabled"}, {"budget_tokens", budget}});
            // Anthropic requires max_tokens > budget_tokens
            defaultMaxTokens = (userMaxOut > budget + 512) ? userMaxOut : budget + 8192;
        } else if (userMaxOut > 0) {
            defaultMaxTokens = userMaxOut;
        }
    }
    body.insert("max_tokens", defaultMaxTokens);
    // A custom temperature is incompatible with thinking and was removed from the API in 4.7.
    if (profile.temperature >= 0.0 && !thinkingActive && !gen.rejectsSampling()) {
        body.insert("temperature", profile.temperature);
    }
    if (!replayThinking) {
        stripAnthropicThinkingBlocks(anthropicMessages);
    }
    if (!systemText.isEmpty()) {
        if (enablePromptCaching && systemText.size() >= 1000) {
            body.insert("system", QJsonArray{
                QJsonObject{
                    {"type", "text"},
                    {"text", systemText},
                    {"cache_control", QJsonObject{{"type", "ephemeral"}}}
                }
            });
        } else {
            body.insert("system", systemText);
        }
    }

    // Add cache breakpoint on penultimate user message in multi-turn conversations
    if (enablePromptCaching && anthropicMessages.size() >= 3) {
        for (int i = anthropicMessages.size() - 2; i >= 0; --i) {
            QJsonObject m = anthropicMessages[i].toObject();
            if (m.value("role").toString() == "user" && m.value("content").isArray()) {
                QJsonArray arr = m.value("content").toArray();
                if (!arr.isEmpty()) {
                    QJsonObject lastBlock = arr.last().toObject();
                    lastBlock.insert("cache_control", QJsonObject{{"type", "ephemeral"}});
                    arr[arr.size() - 1] = lastBlock;
                    m.insert("content", arr);
                    anthropicMessages[i] = m;
                    break;
                }
            }
        }
    }
    body.insert("messages", anthropicMessages);

    if (!tools.isEmpty()) {
        QJsonArray anthropicTools;
        for (const QJsonValue &tv : tools) {
            const QJsonObject fn = tv.toObject().value("function").toObject();
            anthropicTools.append(QJsonObject{
                {"name", fn.value("name")},
                {"description", fn.value("description")},
                {"input_schema", fn.value("parameters")}
            });
        }
        if (enablePromptCaching && !anthropicTools.isEmpty()) {
            QJsonObject lastTool = anthropicTools.last().toObject();
            lastTool.insert("cache_control", QJsonObject{{"type", "ephemeral"}});
            anthropicTools[anthropicTools.size() - 1] = lastTool;
        }
        body.insert("tools", anthropicTools);
    }

    return body;
}

void AiLlmClient::sendAnthropic(const AiProviderProfile &profile,
                                const QJsonArray &messages,
                                const QJsonArray &tools,
                                bool isTest,
                                const AiChatOptions &options,
                                std::shared_ptr<ChatRun> run)
{
    QString endpoint = profile.baseUrl.trimmed();
    while (endpoint.endsWith('/')) endpoint.chop(1);
    if (!endpoint.endsWith("/messages")) {
        endpoint += "/messages";
    }

    const bool useStream = !isTest && options.enableStreaming;

    QList<QPair<QString, QString>> headers{
        {"Content-Type", "application/json"},
        {"Accept", useStream ? "text/event-stream, application/json" : "application/json"},
        {"x-api-key", profile.apiKey.trimmed()},
        {"anthropic-version", "2023-06-01"}
    };

    if (!run) {
        run = std::make_shared<ChatRun>();
        run->profile = profile;
        run->messages = messages;
        run->tools = tools;
        run->options = options;
        run->clock.start();
    }
    auto adaptation = std::make_shared<ParameterAdaptation>();
    adaptation->cacheKey = learnedLimitsKey(profile);
    const int waitLimitMs = isTest ? 120000 : timeoutSetting(options.firstTokenTimeoutMs, "AICORE_LLM_FIRST_TOKEN_TIMEOUT_MS",
                                                             useStream ? 300000 : 600000);
    const int idleLimitMs = isTest ? 120000 : timeoutSetting(options.streamIdleTimeoutMs, "AICORE_LLM_STREAM_IDLE_TIMEOUT_MS", 120000);
    auto progress = std::make_shared<StreamProgress>(waitLimitMs, idleLimitMs);
    const qint64 startedMs = run->clock.elapsed();
    auto finish = [this, run, adaptation, progress, startedMs](const AiLlmResponse &response) {
        const qint64 firstToken = progress->firstTokenMs.load();
        if (run->meta.timeToFirstTokenMs < 0 && firstToken >= 0) run->meta.timeToFirstTokenMs = startedMs + firstToken;
        run->meta.idleTimeout = run->meta.idleTimeout || progress->timedOut.load();
        run->meta.httpAttempts += adaptation->httpAttempts;
        run->meta.capabilityFallbackUsed = run->meta.capabilityFallbackUsed || !adaptation->tried.isEmpty();
        for (const QString &id : adaptation->applied) {
            if (!run->meta.adaptedParameters.contains(id)) run->meta.adaptedParameters.append(id);
        }
        finishChatRun(run, response);
    };

    BodyBuilder bodyBuilder = [profile, messages, tools, isTest, useStream, options, adaptation]() -> QByteArray {
        QJsonObject body = AiLlmClient::convertOpenAiToAnthropicBody(
            profile, messages, tools, !isTest && options.enablePromptCaching, options);
        if (useStream) {
            body.insert("stream", true);
        }
        applyLearnedLimits(body, adaptation->cacheKey, adaptation->applied);
        return QJsonDocument(body).toJson(QJsonDocument::Compact);
    };

    ChunkCallback chunkCb;
    StreamFlushCallback onStreamEnd;
    if (useStream) {
        QPointer<AiLlmClient> self(this);
        const quint64 expectedGen = mRequestGen + 1;
        auto sseBuf = std::make_shared<QByteArray>();
        auto coalescer = std::make_shared<SseDeltaCoalescer>();
        coalescer->self = self;
        coalescer->expectedGen = expectedGen;
        chunkCb = [self, expectedGen, sseBuf, coalescer, progress](const QByteArray &chunk) {
            progress->append(chunk);
            sseBuf->append(chunk);
            for (;;) {
                const int nl = sseBuf->indexOf('\n');
                if (nl < 0) break;
                const QByteArray line = sseBuf->left(nl).trimmed();
                sseBuf->remove(0, nl + 1);
                if (!line.startsWith("data:")) continue;
                const QByteArray payload = line.mid(5).trimmed();
                const QJsonDocument d = QJsonDocument::fromJson(payload);
                if (!d.isObject()) continue;
                const QJsonObject obj = d.object();
                const QString evType = obj.value("type").toString();
                if (evType == "content_block_delta") {
                    const QJsonObject delta = obj.value("delta").toObject();
                    const QString dType = delta.value("type").toString();
                    progress->token(dType == "text_delta" || dType == "input_json_delta");
                    if (dType == "text_delta") {
                        const QString txt = delta.value("text").toString();
                        if (!txt.isEmpty()) coalescer->pushContent(txt);
                    } else if (dType == "thinking_delta") {
                        const QString th = delta.value("thinking").toString();
                        if (!th.isEmpty()) coalescer->pushReasoning(th);
                    }
                } else if (evType == "message_stop") {
                    coalescer->flush(true);
                    progress->stage.store(StreamProgress::Closed);
                } else if (evType == "content_block_stop") {
                    progress->token(false); // the model may think before it opens the next block
                } else if (evType == "content_block_start") {
                    const QJsonObject cb = obj.value("content_block").toObject();
                    if (cb.value("type").toString() == "tool_use") {
                        const QString tName = cb.value("name").toString();
                        if (!tName.isEmpty() && self) {
                            coalescer->flush(true);
                            QMetaObject::invokeMethod(self, [self, expectedGen, tName]() {
                                if (self && self->mRequestGen == expectedGen) emit self->streamToolCallStarted(tName);
                            }, Qt::QueuedConnection);
                        }
                    }
                }
            }
        };
        onStreamEnd = [coalescer]() {
            coalescer->flush(true);
        };
    }

    sendHttpAsync(
        "POST",
        endpoint,
        headers,
        QByteArray(),
        profile.ignoreSslErrors,
        [this, isTest, useStream, finish, profile](const HttpResult &r) {
            if (!r.transportOk) {
                const QString msg = QStringLiteral("Сетевая ошибка Anthropic: %1").arg(r.error);
                if (isTest) emit testFinished(false, msg);
                else finish(AiLlmResponse{false, msg, {}, {}, {}, {}});
                return;
            }
            if (r.statusCode < 200 || r.statusCode >= 300) {
                const QString msg = formatHttpErrorForUser(r.statusCode, r.body, QStringLiteral("Anthropic")) +
                                    retiredModelHint(profile, r.statusCode);
                if (isTest) emit testFinished(false, msg);
                else finish(AiLlmResponse{false, msg, {}, {}, {}, {}});
                return;
            }
            const QString cut = interruptedBodyError(r, useStream);
            if (!cut.isEmpty()) {
                if (isTest) emit testFinished(false, cut);
                else finish(noAnswer(cut));
                return;
            }
            const QByteArray trimmed = r.body.trimmed();
            const bool isSsePayload = useStream &&
                (trimmed.startsWith("event:") || trimmed.startsWith("data:") || trimmed.contains("\ndata:"));
            const AiLlmResponse parsed = isSsePayload
                ? parseAnthropicSseStream(r.body)
                : parseAnthropicResponse(r.body);
            if (isTest) {
                emit testFinished(parsed.ok, parsed.ok
                    ? QStringLiteral("Подключение к Claude успешно! Ответ: %1").arg(parsed.content.left(120))
                    : parsed.error);
            } else {
                finish(parsed);
            }
        },
        std::move(chunkCb),
        isTest ? 0 : 3,
        std::move(bodyBuilder),
        std::move(onStreamEnd),
        adaptation,
        progress);
}

AiLlmResponse AiLlmClient::parseAnthropicResponse(const QByteArray &raw)
{
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        return AiLlmResponse{false, QStringLiteral("Некорректный JSON Anthropic: %1").arg(parseErr.errorString()), {}, {}, {}};
    }

    const QJsonObject root = doc.object();
    const QJsonArray contentArr = root.value("content").toArray();
    QList<AnthropicBlock> blocks;
    for (const QJsonValue &bVal : contentArr) {
        const QJsonObject src = bVal.toObject();
        AnthropicBlock b;
        b.type = src.value("type").toString();
        b.text = src.value(b.type == QLatin1String("thinking") ? "thinking" : "text").toString();
        b.signature = src.value("signature").toString();
        b.data = src.value("data").toString();
        b.id = src.value("id").toString();
        b.name = src.value("name").toString();
        b.input = src.value("input");
        blocks.append(b);
    }

    AiLlmResponse res = assembleAnthropicResponse(blocks, root.value("stop_reason").toString());
    if (!res.ok && !res.error.isEmpty()) return res;
    if (!res.ok) {
        const QString stopReason = root.value("stop_reason").toString();
        return noAnswer(
            QStringLiteral("Anthropic вернул пустой ответ (stop_reason=%1). Попробуйте повторить запрос или очистить чат.")
                .arg(stopReason.isEmpty() ? QStringLiteral("unknown") : stopReason),
            {}, stopReason.isEmpty() || stopReason == QLatin1String("end_turn"));
    }
    if (root.contains("usage") && root.value("usage").isObject()) {
        const QJsonObject u = root.value("usage").toObject();
        res.usage.promptTokens = u.value("input_tokens").toInt(0) + u.value("cache_read_input_tokens").toInt(0) + u.value("cache_creation_input_tokens").toInt(0);
        res.usage.completionTokens = u.value("output_tokens").toInt(0);
        res.usage.cachedTokens = u.value("cache_read_input_tokens").toInt(0);
        res.usage.totalTokens = res.usage.promptTokens + res.usage.completionTokens;
    }
    return res;
}

AiLlmResponse AiLlmClient::parseAnthropicSseStream(const QByteArray &rawSse)
{
    const QByteArray trimmedAll = rawSse.trimmed();
    if (trimmedAll.startsWith('{') && !trimmedAll.contains("\ndata:")) {
        return parseAnthropicResponse(rawSse);
    }

    struct BlockAcc {
        AnthropicBlock block;
        QString inputJson;
    };
    QMap<int, BlockAcc> blocks;
    QString stopReason;
    QString apiError;
    AiTokenUsage usage;
    bool messageStopped = false;

    const QList<QByteArray> lines = rawSse.split('\n');
    for (QByteArray line : lines) {
        line = line.trimmed();
        if (!line.startsWith("data:")) continue;
        const QByteArray payload = line.mid(5).trimmed();
        const QJsonDocument d = QJsonDocument::fromJson(payload);
        if (!d.isObject()) continue;
        const QJsonObject obj = d.object();
        const QString evType = obj.value("type").toString();

        if (evType == "error") {
            apiError = providerErrorText(obj);
        } else if (evType == "message_stop") {
            messageStopped = true;
        } else if (evType == "message_start") {
            const QJsonObject u = obj.value("message").toObject().value("usage").toObject();
            usage.cachedTokens = u.value("cache_read_input_tokens").toInt(0);
            usage.promptTokens = u.value("input_tokens").toInt(0) + usage.cachedTokens + u.value("cache_creation_input_tokens").toInt(0);
        } else if (evType == "content_block_start") {
            const int idx = obj.value("index").toInt(0);
            const QJsonObject cb = obj.value("content_block").toObject();
            BlockAcc acc;
            AnthropicBlock &b = acc.block;
            b.type = cb.value("type").toString();
            b.text = cb.value(b.type == QLatin1String("thinking") ? "thinking" : "text").toString();
            b.signature = cb.value("signature").toString();
            b.data = cb.value("data").toString();
            b.id = cb.value("id").toString();
            b.name = cb.value("name").toString();
            b.input = cb.value("input");
            blocks.insert(idx, acc);
        } else if (evType == "content_block_delta") {
            BlockAcc &acc = blocks[obj.value("index").toInt(0)];
            const QJsonObject delta = obj.value("delta").toObject();
            const QString dt = delta.value("type").toString();
            if (dt == "text_delta") {
                acc.block.text += delta.value("text").toString();
            } else if (dt == "thinking_delta") {
                acc.block.text += delta.value("thinking").toString();
            } else if (dt == "signature_delta") {
                acc.block.signature += delta.value("signature").toString();
            } else if (dt == "input_json_delta") {
                acc.inputJson += delta.value("partial_json").toString();
            }
        } else if (evType == "message_delta") {
            stopReason = obj.value("delta").toObject().value("stop_reason").toString();
            const QJsonObject u = obj.value("usage").toObject();
            if (u.value("output_tokens").toInt(0) > 0) {
                usage.completionTokens = u.value("output_tokens").toInt(0);
            }
        }
    }

    usage.totalTokens = usage.promptTokens + usage.completionTokens;
    // An error event in the middle of a stream means the answer is incomplete, whatever has arrived so far.
    if (!apiError.isEmpty() && (blocks.isEmpty() || stopReason.isEmpty())) {
        return AiLlmResponse{false, QStringLiteral("Ошибка Anthropic: %1").arg(apiError), {}, {}, {}, usage};
    }

    QList<AnthropicBlock> ordered;
    for (auto it = blocks.cbegin(); it != blocks.cend(); ++it) {
        AnthropicBlock b = it->block;
        // Some gateways put the complete input into content_block_start and send no deltas.
        if (!it->inputJson.isEmpty()) b.input = it->inputJson;
        ordered.append(b);
    }
    const bool unfinished = stopReason.isEmpty() && !messageStopped;
    for (const AnthropicBlock &b : ordered) {
        if (unfinished && b.type == QLatin1String("tool_use") &&
            !(b.input.isObject() || QJsonDocument::fromJson(b.input.toString().toUtf8()).isObject())) {
            return noAnswer(cutToolCallError(), usage);
        }
    }
    AiLlmResponse res = assembleAnthropicResponse(ordered, unfinished ? QStringLiteral("stream_interrupted") : stopReason);
    if (!res.ok && !res.error.isEmpty()) {
        res.usage = usage;
        return res;
    }
    if (!res.ok) {
        return noAnswer(
            QStringLiteral("Anthropic вернул пустой поток (stop_reason=%1).")
                .arg(stopReason.isEmpty() ? QStringLiteral("unknown") : stopReason),
            usage, stopReason.isEmpty() || stopReason == QLatin1String("end_turn"));
    }
    res.usage = usage;
    return res;
}

void AiLlmClient::sendCliSubscription(const AiProviderProfile &profile,
                                      const QJsonArray &messages,
                                      const QJsonArray &tools,
                                      bool isTest,
                                      const AiChatOptions &options)
{
    const quint64 gen = mRequestGen;
    const QString exePath = resolveCliExecutable(profile.provider, profile.baseUrl);
    if (exePath.isEmpty()) {
        const QString err = AiCliSubscriptionBackend::formatCliError(
            profile.provider, QString(), -1, QString(), QString());
        QTimer::singleShot(0, this, [this, gen, isTest, err]() {
            if (gen != mRequestGen) return;
            if (isTest) {
                emit testFinished(false, err);
            } else {
                emit chatFinished(AiLlmResponse{false, err, {}, {}, {}, {}});
            }
        });
        return;
    }

    // QUOTA01: stateful subscription CLI session. Only a small delta is sent on resumed turns;
    // cold turns still get the full system prompt + tool catalog.
    const bool statefulCli = !isTest && options.cliStatefulSession;
    const QString resumeId = statefulCli ? options.cliResumeSessionId.trimmed() : QString();
    const bool resumeAttempt = !resumeId.isEmpty();
    QJsonArray deltaMessages = options.cliDeltaMessages;
    if (deltaMessages.isEmpty() && options.cliSentMessageCount > 0 &&
        options.cliSentMessageCount < messages.size()) {
        for (int i = options.cliSentMessageCount; i < messages.size(); ++i) {
            deltaMessages.append(messages.at(i));
        }
    }
    const bool useDeltaPrompt = resumeAttempt && !deltaMessages.isEmpty();
    AiCliSubscriptionBackend::VisionFiles vision;
    if (!isTest && profile.supportsVision) {
        // A resumed session has already seen everything before the delta.
        vision = AiCliSubscriptionBackend::materializeVisionImages(
            profile.provider, useDeltaPrompt ? deltaMessages : messages, !useDeltaPrompt);
    }
    const QString promptStr = useDeltaPrompt
        ? AiCliSubscriptionBackend::buildDeltaPromptForCli(deltaMessages, isTest, options.cliAddedTools, vision)
        : AiCliSubscriptionBackend::buildPromptForCli(messages, tools, isTest, vision);
    const QByteArray promptBytes = AiCliSubscriptionBackend::formatStdinPayload(profile.provider, promptStr);
    const QStringList args = AiCliSubscriptionBackend::buildArguments(
        profile, isTest, options.reasoningEffort,
        resumeAttempt ? resumeId : QString(), statefulCli, vision);
    mCliVisionDir = vision.dir; // the only owner once this function returns

    struct CliRunState {
        AiCliSubscriptionBackend::StreamAccumulator acc;
        QByteArray stdoutPending;
        QByteArray stderrBuf;
        bool completed = false;
        QElapsedTimer clock;
        qint64 firstTokenMs = -1;
        int visionFiles = 0;

        AiLlmResponse finish(AiLlmResponse response) const
        {
            response.transport.cliVisionFilesCount = visionFiles;
            response.transport.cachedTokens = response.usage.cachedTokens;
            response.transport.timeToFirstTokenMs = firstTokenMs;
            response.transport.totalMs = clock.elapsed();
            return response;
        }
    };
    auto state = std::make_shared<CliRunState>();
    state->clock.start();
    state->visionFiles = vision.paths.size();
    state->acc.provider = profile.provider;
    state->acc.suppressToolCallStream = !isTest && !tools.isEmpty();

    auto *proc = new QProcess(this);
    const QString cliWorkDir = QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_cli_workdir"));
    QDir().mkpath(cliWorkDir);
    proc->setWorkingDirectory(cliWorkDir);
    mActiveCliProcess = proc;
    mBusy = true;

    const int timeoutMs = isTest ? 35000 : 300000;
    auto *timeoutTimer = new QTimer(proc);
    timeoutTimer->setSingleShot(true);
    connect(timeoutTimer, &QTimer::timeout, this,
            [this, proc, state, timeoutTimer, gen, isTest, profile, exePath, timeoutMs]() {
        Q_UNUSED(timeoutTimer);
        if (state->completed) return;
        state->completed = true;
        disconnect(proc, nullptr, this, nullptr);
        state->stdoutPending.append(proc->readAllStandardOutput());
        state->stderrBuf.append(proc->readAllStandardError());
        const bool receivedAnyOutput =
            !state->acc.rawStdout.trimmed().isEmpty() ||
            !state->stdoutPending.trimmed().isEmpty() ||
            !state->stderrBuf.trimmed().isEmpty();
        const QString stdErrTail = QString::fromUtf8(state->stderrBuf).trimmed().right(800);
        const QString rawOutCombined = state->acc.rawStdout + QString::fromUtf8(state->stdoutPending);
        const QString stdOutTail = rawOutCombined.trimmed().right(800);
        AiCliSubscriptionBackend::terminateProcessTree(proc);
        if (mActiveCliProcess == proc) mActiveCliProcess.clear();
        mBusy = false;
        proc->deleteLater();
        if (gen != mRequestGen) return;
        mCliVisionDir.reset();
        const QString msg = AiCliSubscriptionBackend::formatCliTimeoutError(
            profile.provider, exePath, profile.model, timeoutMs, isTest,
            receivedAnyOutput, stdErrTail, stdOutTail);
        if (isTest) {
            emit testFinished(false, msg);
        } else {
            emit chatFinished(state->finish(AiLlmResponse{false, msg, {}, {}, {}, {}}));
        }
    });

    connect(proc, &QProcess::started, this, [proc, promptBytes]() {
        proc->write(promptBytes);
        proc->closeWriteChannel();
    });

    connect(proc, &QProcess::readyReadStandardError, this, [proc, state]() {
        state->stderrBuf.append(proc->readAllStandardError());
    });

    connect(proc, &QProcess::readyReadStandardOutput, this, [this, proc, state, gen, isTest, options]() {
        if (gen != mRequestGen || state->completed) return;
        state->stdoutPending.append(proc->readAllStandardOutput());
        while (true) {
            const int nl = state->stdoutPending.indexOf('\n');
            if (nl < 0) break;
            const QByteArray line = state->stdoutPending.left(nl + 1);
            state->stdoutPending.remove(0, nl + 1);
            const auto d = state->acc.feedStdoutLine(line);
            if (state->firstTokenMs < 0 && !(state->acc.accumulatedText.isEmpty() && state->acc.accumulatedReasoning.isEmpty())) {
                state->firstTokenMs = state->clock.elapsed();
            }
            if (!isTest && options.enableStreaming) {
                if (!d.reasoningDelta.isEmpty()) emit streamReasoningDelta(d.reasoningDelta);
                if (!d.textDelta.isEmpty()) emit streamDelta(d.textDelta);
            }
        }
    });

    connect(proc, &QProcess::errorOccurred, this,
            [this, proc, state, timeoutTimer, gen, isTest, profile, exePath](QProcess::ProcessError perr) {
        if (perr != QProcess::FailedToStart || state->completed) return;
        state->completed = true;
        timeoutTimer->stop();
        if (mActiveCliProcess == proc) mActiveCliProcess.clear();
        mBusy = false;
        const QString msg = AiCliSubscriptionBackend::formatCliError(
            profile.provider, exePath, -1, proc->errorString(), QString());
        proc->deleteLater();
        if (gen != mRequestGen) return;
        mCliVisionDir.reset();
        if (isTest) {
            emit testFinished(false, msg);
        } else {
            emit chatFinished(state->finish(AiLlmResponse{false, msg, {}, {}, {}, {}}));
        }
    });

    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, proc, state, timeoutTimer, gen, isTest, options, profile, exePath, messages, tools, resumeAttempt](int exitCode, QProcess::ExitStatus) {
        if (state->completed) return;
        state->completed = true;
        timeoutTimer->stop();
        state->stdoutPending.append(proc->readAllStandardOutput());
        state->stderrBuf.append(proc->readAllStandardError());
        while (!state->stdoutPending.isEmpty()) {
            const int nl = state->stdoutPending.indexOf('\n');
            const QByteArray line = (nl >= 0) ? state->stdoutPending.left(nl + 1) : state->stdoutPending;
            if (nl >= 0) state->stdoutPending.remove(0, nl + 1);
            else state->stdoutPending.clear();
            const auto d = state->acc.feedStdoutLine(line);
            if (state->firstTokenMs < 0 && !(state->acc.accumulatedText.isEmpty() && state->acc.accumulatedReasoning.isEmpty())) {
                state->firstTokenMs = state->clock.elapsed();
            }
            if (!isTest && options.enableStreaming) {
                if (!d.reasoningDelta.isEmpty()) emit streamReasoningDelta(d.reasoningDelta);
                if (!d.textDelta.isEmpty()) emit streamDelta(d.textDelta);
            }
        }
        if (mActiveCliProcess == proc) mActiveCliProcess.clear();
        mBusy = false;
        proc->deleteLater();
        if (gen != mRequestGen) return;
        mCliVisionDir.reset();

        const QString stdErrStr = QString::fromUtf8(state->stderrBuf).trimmed();
        const AiLlmResponse resp = state->acc.finalizeResponse(exitCode, stdErrStr, exePath);
        // QUOTA01: a failed resume (expired/unknown session, unsupported format, CLI error) gets
        // exactly ONE safe cold-start retry with the full prompt. The retried request carries
        // cliFallbackColdStart=true and an empty resume id, so it can never loop.
        if (!isTest && resumeAttempt && !resp.ok && !options.cliFallbackColdStart) {
            AiChatOptions cold = options;
            cold.cliResumeSessionId.clear();
            cold.cliDeltaMessages = QJsonArray();
            cold.cliAddedTools = QJsonArray();
            cold.cliSentMessageCount = 0;
            cold.cliFallbackColdStart = true;
            sendCliSubscription(profile, messages, tools, false, cold);
            return;
        }
        AiLlmResponse finalResp = state->finish(resp);
        if (options.cliFallbackColdStart) {
            finalResp.cliUsedResumeFallback = true;
        }
        if (isTest) {
            if (resp.ok) {
                emit testFinished(true, QStringLiteral("CLI %1 (%2) отвечает:\n%3")
                                            .arg(QFileInfo(exePath).fileName(),
                                                 profile.model.isEmpty() ? QStringLiteral("auto") : profile.model,
                                                 resp.content.left(200)));
            } else {
                emit testFinished(false, resp.error);
            }
            return;
        }
        for (const auto &tc : finalResp.toolCalls) {
            emit streamToolCallStarted(tc.name);
        }
        emit chatFinished(finalResp);
    });

    timeoutTimer->start(timeoutMs);
    AiCliSubscriptionBackend::startCliProcess(proc, exePath, args);
}
