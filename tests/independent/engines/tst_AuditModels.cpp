// Independent audit: does EngiCore work with any LLM? Loopback provider and canned payloads only.
// Expected behaviour is taken from public provider documentation or server/chat-template sources cited in each slot.

#include "AiAgentService.h"
#include "AiCliSubscriptionBackend.h"
#include "AiContextCompactor.h"
#include "AiDomainGuide.h"
#include "AiLlmClient.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiModelTransport.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <functional>
#include <memory>

namespace {

QByteArray compact(const QJsonObject &o) { return QJsonDocument(o).toJson(QJsonDocument::Compact); }

struct Reply {
    int status = 200;
    QByteArray type = "application/json";
    QByteArray body;
    int pieceSize = 0; // split the body into TCP writes of this size
    QByteArray extraHeaders;
};

Reply json(const QJsonObject &o, int status = 200) { return Reply{status, "application/json", compact(o), 0, {}}; }
Reply raw(const QByteArray &b, int status) { return Reply{status, "application/json", b, 0, {}}; }
Reply sse(const QByteArray &b, int piece = 0) { return Reply{200, "text/event-stream", b, piece, {}}; }
QByteArray ev(const QJsonObject &o) { return "data: " + compact(o) + "\n\n"; }

QJsonObject completion(const QJsonObject &message, const QString &finish = QStringLiteral("stop"))
{
    return {{"choices", QJsonArray{QJsonObject{{"index", 0}, {"finish_reason", finish}, {"message", message}}}},
            {"usage", QJsonObject{{"prompt_tokens", 10}, {"completion_tokens", 3}, {"total_tokens", 13}}}};
}
QJsonObject say(const QString &text) { return {{"role", "assistant"}, {"content", text}}; }
QJsonObject chunk(const QJsonObject &delta, const QJsonValue &finish = QJsonValue())
{
    return {{"choices", QJsonArray{QJsonObject{{"index", 0}, {"delta", delta}, {"finish_reason", finish}}}}};
}
QJsonObject call(const QString &id, const QString &name, const QString &args)
{
    return {{"id", id}, {"type", "function"}, {"function", QJsonObject{{"name", name}, {"arguments", args}}}};
}
QJsonObject sys(const QString &t) { return {{"role", "system"}, {"content", t}}; }
QJsonObject user(const QJsonValue &c) { return {{"role", "user"}, {"content", c}}; }
QJsonObject tool(const QString &id, const QString &t) { return {{"role", "tool"}, {"tool_call_id", id}, {"content", t}}; }

const char *kPng = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==";
QJsonArray imageContent()
{
    return {QJsonObject{{"type", "text"}, {"text", "Что на листе?"}},
            QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{{"url", QString::fromLatin1(kPng)}}}}};
}

/// Scripted server. `answer` gets the request number and body.
class Server : public QObject
{
public:
    using Fn = std::function<Reply(int, const QJsonObject &)>;
    explicit Server(Fn fn) : mFn(std::move(fn))
    {
        connect(&mSrv, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = mSrv.nextPendingConnection()) {
                connect(s, &QTcpSocket::readyRead, this, [this, s]() { onRead(s); });
                connect(s, &QTcpSocket::disconnected, this, [this, s]() { mBuf.remove(s); s->deleteLater(); });
            }
        });
        mSrv.listen(QHostAddress::LocalHost, 0);
    }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1/v1").arg(mSrv.serverPort()); }
    QList<QJsonObject> bodies;
    QList<int> sizes;

private:
    void onRead(QTcpSocket *s)
    {
        QByteArray &b = mBuf[s];
        b += s->readAll();
        const int head = b.indexOf("\r\n\r\n");
        if (head < 0) return;
        int len = 0;
        for (const QByteArray &l : b.left(head).split('\n')) {
            if (l.toLower().startsWith("content-length:")) len = l.mid(15).trimmed().toInt();
        }
        if (b.size() < head + 4 + len) return;
        const QByteArray payload = b.mid(head + 4, len);
        b.clear();
        bodies << QJsonDocument::fromJson(payload).object();
        sizes << payload.size();
        const Reply r = mFn(bodies.size() - 1, bodies.last());
        s->write("HTTP/1.1 " + QByteArray::number(r.status) + " X\r\nContent-Type: " + r.type + "\r\n" + r.extraHeaders +
                 "Content-Length: " + QByteArray::number(r.body.size()) + "\r\nConnection: close\r\n\r\n");
        const int step = r.pieceSize > 0 ? r.pieceSize : qMax(1, int(r.body.size()));
        for (int i = 0; i < r.body.size(); i += step) { s->write(r.body.mid(i, step)); s->flush(); }
        s->disconnectFromHost();
    }
    Fn mFn;
    QTcpServer mSrv;
    QHash<QTcpSocket *, QByteArray> mBuf;
};

AiProviderProfile prof(AiProviderType t, const QString &url, const QString &model)
{
    AiProviderProfile p;
    p.id = p.displayName = QStringLiteral("loopback");
    p.provider = t;
    p.baseUrl = url;
    p.apiKey = QStringLiteral("test-key");
    p.model = model;
    p.supportsVision = false;
    return p;
}

QJsonArray oneTool()
{
    return {QJsonObject{{"type", "function"}, {"function", QJsonObject{
        {"name", "engineering_calc"}, {"description", "calc"},
        {"parameters", QJsonObject{{"type", "object"}, {"properties", QJsonObject{{"formula", QJsonObject{{"type", "string"}}}}}}}}}}};
}

void spin(const std::function<bool()> &done, int ms)
{
    QElapsedTimer t;
    t.start();
    while (!done() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

AiLlmResponse chat(const AiProviderProfile &p, const QJsonArray &msgs, const QJsonArray &tools, bool stream, int ms = 12000,
                   AiReasoningEffort eff = AiReasoningEffort::Auto)
{
    AiLlmClient c;
    AiLlmResponse out;
    out.error = QStringLiteral("audit timeout");
    bool done = false;
    QObject::connect(&c, &AiLlmClient::chatFinished, &c, [&](const AiLlmResponse &r) { out = r; done = true; });
    AiChatOptions o;
    o.enableStreaming = stream;
    o.reasoningEffort = eff;
    c.sendChat(p, msgs, tools, o);
    spin([&]() { return done; }, ms);
    return out;
}

struct RunOut {
    AiAgentRunState state = AiAgentRunState::Created;
    QString answer;
    QString error;
    QJsonArray messages;
    QList<AiAgentEvent> events;
    int tools = 0;
};

/// The same runner and transport classes that serve the chat window.
RunOut run(const AiProviderProfile &p, const QString &prompt, int window = 128000, const QJsonArray &initial = {}, bool compactMode = false,
           bool stream = false)
{
    AiAgentService service;
    AiLlmClient client;
    AiAgentRunnerConfig cfg;
    cfg.profile = p;
    AiSystemPromptOptions so;
    so.compact = compactMode;
    so.supportsVision = p.supportsVision;
    so.dynamicToolGroups = true;
    cfg.systemPrompt = AiDomainGuide::assembleSystemPrompt(so);
    cfg.compactTools = compactMode;
    cfg.contextWindowTokens = window;
    cfg.enableStreaming = stream;
    cfg.maxDegenerateRetries = 2;
    cfg.maxSteps = 6;
    cfg.initialMessages = initial;
    AiAgentRunnerDeps deps;
    deps.toolService = &service;
    deps.transport = std::make_shared<AiLiveLlmTransport>(&client);
    AiAgentRunner r(AiRunContext::create(QStringLiteral("interactive_chat"), AiToolExecutionContext::makeTrustedProgrammatic()), cfg, deps);
    r.start(r.stateVersion(), prompt);
    spin([&]() { return AiAgentRunner::isTerminalState(r.state()) || r.state() == AiAgentRunState::WaitingInput; }, 20000);
    RunOut o;
    o.state = r.state();
    o.messages = r.messages();
    o.events = r.events();
    o.tools = r.toolTrace().size();
    for (const AiAgentEvent &e : r.events()) {
        if (e.kind == QLatin1String("completed")) o.answer = e.payload.value("content").toString();
        if (!e.payload.value("error").toString().isEmpty()) o.error = e.payload.value("error").toString();
    }
    return o;
}

int estTokens(qint64 bytes) { return int(bytes / 3.2); } // the product's own estimate (AiContextBudgetManager.cpp:12)
// Measured with the public Qwen3-8B tokenizer on the prompts dumped by measurePromptSizes: 4.15-4.28 bytes per token.
int realTokens(qint64 bytes) { return int(bytes / 4.2); }

void schemaIssues(const QString &path, const QJsonObject &s, QStringList &out)
{
    if (s.value("type").isArray()) out << path + ": type is an array";
    for (const char *k : {"oneOf", "allOf", "not", "$ref", "patternProperties", "const"}) {
        if (s.contains(QLatin1String(k))) out << path + ": " + QLatin1String(k);
    }
    if (s.value("type").toString() == QLatin1String("array") && !s.value("items").isObject()) out << path + ": array without items";
    if (s.contains("enum")) {
        for (const QJsonValue &v : s.value("enum").toArray()) {
            if (!v.isString()) { out << path + ": non-string enum"; break; }
        }
    }
    const QJsonObject props = s.value("properties").toObject();
    for (auto it = props.begin(); it != props.end(); ++it) schemaIssues(path + '.' + it.key(), it.value().toObject(), out);
    for (const QJsonValue &v : s.value("required").toArray()) {
        if (!props.contains(v.toString())) out << path + ": required without property " + v.toString();
    }
    if (s.value("items").isObject()) schemaIssues(path + "[]", s.value("items").toObject(), out);
}

} // namespace

class tst_AuditModels : public QObject
{
    Q_OBJECT
private slots:
    void init() { AiLlmClient::resetLearnedParameterLimits(); }

    // ---- defects
    void textToolCallIsExecutedNotShownAsAnswer_data();
    void textToolCallIsExecutedNotShownAsAnswer();
    void agentRunDoesNotCompleteWithRawToolCallText();
    void thinkingWithoutOpeningTagIsNotPartOfAnswer();
    void mistralReasoningContentArrayIsRead();
    void deepSeekReasoningIsReturnedAfterNextUserMessage();
    void kimiReasoningIsReturnedAfterNextUserMessage();
    void serverRequiringReasoningIsAnswered_data();
    void serverRequiringReasoningIsAnswered();
    void gigaChatToolLoopUsesFunctionRole();
    void gigaChatImagesAreNotSentAsImageUrl();
    void textOnlyProfileNeverSendsImages();
    void compactedHistoryHasOneSystemMessage();
    void compactionKeepsUserRequestWithImage();
    void rejectedFeatureIsRetriedWithoutIt_data();
    void rejectedFeatureIsRetriedWithoutIt();
    void contextOverflowIsRecoveredByLiveRunner();
    void overflowWordingIsRecognised_data();
    void overflowWordingIsRecognised();
    void contextWindowGuessIsNotAboveRealWindow_data();
    void contextWindowGuessIsNotAboveRealWindow();
    void modelListReportsServerContextWindow_data();
    void modelListReportsServerContextWindow();
    void userWindowBelow4kIsRespected();
    void requestFitsConfiguredWindow_data();
    void requestFitsConfiguredWindow();
    void ollamaReasoningOffUsesSupportedParameter();
    void ollamaReceivesReasoningInSupportedField();
    void localServersAreAskedForStreamUsage();
    void geminiPerMinuteLimitIsRetried();
    void cutStreamWithoutFinishIsNotCompleteAnswer_data();
    void cutStreamWithoutFinishIsNotCompleteAnswer();
    void truncatedOrFilteredAnswerIsReportedByRunner_data();
    void truncatedOrFilteredAnswerIsReportedByRunner();
    void reasoningCutByLimitIsNotShownAsAnswer();
    void parallelCallsWithoutIdsStaySeparate();
    void cliCallIdsAreUniqueAcrossTurns();
    void foreignToolCallIdsAreValidForTarget_data();
    void foreignToolCallIdsAreValidForTarget();
    void visionOfKnownMultimodalModels_data();
    void visionOfKnownMultimodalModels();
    void presetModelsAreNotRetired();

    // ---- verified behaviour
    void okStreamVariants_data();
    void okStreamVariants();
    void okArgumentForms_data();
    void okArgumentForms();
    void okParameterFallbacks_data();
    void okParameterFallbacks();
    void okToolSchemasStayInsideCommonSubset();
    void okToolCountBelowOpenAiLimit();
    void okRetryAfterAndRateLimitRetry();
    void okStreamErrorsAreErrors();
    void okOpenAiToolLoopEndToEnd();
    void missingCallIdIsConsistentInNextRequest_data();
    void missingCallIdIsConsistentInNextRequest();
    void measurePromptSizes();
};

// Hermes / Qwen: <tool_call>{...}</tool_call> (Qwen3 model card, vLLM docs "Hermes Models").
// LM Studio default format: https://lmstudio.ai/docs/developer/openai-compat/tools - when the server cannot parse a call it
// "will simply return the response to the standard choices[0].message.content field".
// Mistral [TOOL_CALLS] and Llama 3.1 {"name","parameters"}: the native formats listed at docs.vllm.ai/en/latest/features/tool_calling/.
void tst_AuditModels::textToolCallIsExecutedNotShownAsAnswer_data()
{
    QTest::addColumn<QString>("text");
    QTest::newRow("hermes") << QStringLiteral("<tool_call>\n{\"name\":\"engineering_calc\",\"arguments\":{\"formula\":\"2+2\"}}\n</tool_call>");
    QTest::newRow("lmstudio") << QStringLiteral("[TOOL_REQUEST]{\"name\":\"engineering_calc\",\"arguments\":{\"formula\":\"2+2\"}}[END_TOOL_REQUEST]");
    QTest::newRow("mistral") << QStringLiteral("[TOOL_CALLS] [{\"name\":\"engineering_calc\",\"arguments\":{\"formula\":\"2+2\"}}]");
    QTest::newRow("llama31") << QStringLiteral("{\"name\":\"engineering_calc\",\"parameters\":{\"formula\":\"2+2\"}}");
    QTest::newRow("json-fence") << QStringLiteral("```json\n{\"name\":\"engineering_calc\",\"arguments\":{\"formula\":\"2+2\"}}\n```");
}
void tst_AuditModels::textToolCallIsExecutedNotShownAsAnswer()
{
    QFETCH(QString, text);
    Server s([&](int, const QJsonObject &) { return json(completion(say(text))); });
    const AiLlmResponse r = chat(prof(AiProviderType::LmStudioOrVllm, s.url(), "qwen2.5-7b"), {user("Посчитай 2+2")}, oneTool(), false);
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.toolCalls.size(), 1);
    QCOMPARE(r.toolCalls.first().name, QStringLiteral("engineering_calc"));
}

void tst_AuditModels::agentRunDoesNotCompleteWithRawToolCallText()
{
    Server s([](int, const QJsonObject &) {
        return json(completion(say("<tool_call>\n{\"name\":\"engineering_calc\",\"arguments\":{\"formula\":\"2+2\"}}\n</tool_call>")));
    });
    const RunOut o = run(prof(AiProviderType::LmStudioOrVllm, s.url(), "qwen2.5-7b"), QStringLiteral("Посчитай 2+2"));
    QVERIFY2(!(o.state == AiAgentRunState::Completed && o.answer.contains("<tool_call>")),
             qPrintable("run Completed, tools executed " + QString::number(o.tools) + ", answer: " + o.answer));
}

// DeepSeek-R1 / QwQ templates put "<think>\n" into the prompt, so without a server-side reasoning parser the answer holds only
// the closing tag (chat_template of deepseek-ai/DeepSeek-R1: "add_generation_prompt ... <｜Assistant｜><think>\n").
void tst_AuditModels::thinkingWithoutOpeningTagIsNotPartOfAnswer()
{
    const AiLlmResponse r = AiLlmClient::parseOpenAiResponse(compact(completion(say("Сначала возьму 5 м.\n</think>\n\nОтвет: 7 м"))));
    QVERIFY(r.ok);
    QCOMPARE(r.content, QStringLiteral("Ответ: 7 м"));
    QVERIFY(r.reasoning.contains("5 м"));
}

// https://docs.mistral.ai/capabilities/reasoning/ : message.content is an array of {"type":"thinking"} and {"type":"text"} chunks.
void tst_AuditModels::mistralReasoningContentArrayIsRead()
{
    const QJsonArray content{QJsonObject{{"type", "thinking"}, {"thinking", QJsonArray{QJsonObject{{"type", "text"}, {"text", "Думаю"}}}}},
                             QJsonObject{{"type", "text"}, {"text", "Ответ 42"}}};
    const AiLlmResponse r = AiLlmClient::parseOpenAiResponse(compact(completion(QJsonObject{{"role", "assistant"}, {"content", content}})));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.content, QStringLiteral("Ответ 42"));
    const AiLlmResponse st = AiLlmClient::parseOpenAiSseStream(ev(chunk({{"content", content}})) + ev(chunk({}, "stop")) + "data: [DONE]\n\n");
    QVERIFY2(st.ok, qPrintable(st.error));
}

static QJsonArray twoTurnReasoningHistory()
{
    return {sys("s"), user("Проверь лист"),
            QJsonObject{{"role", "assistant"}, {"content", ""}, {"_turn_reasoning", "R-CALL"},
                        {"tool_calls", QJsonArray{call("c1", "engineering_calc", "{}")}}},
            tool("c1", "{\"ok\":true}"), say("Готово"), user("А теперь второй лист")};
}

// https://api-docs.deepseek.com/guides/thinking_mode : "for requests carrying the tools parameter, the reasoning_content must be
// fully passed back to the API in all subsequent requests ... If your code does not correctly pass back reasoning_content, the
// API will return a 400 error." Thinking is the default mode of deepseek-flash and deepseek-v4-pro (pricing page).
void tst_AuditModels::deepSeekReasoningIsReturnedAfterNextUserMessage()
{
    const QJsonObject b = AiLlmClient::buildOpenAiChatBody(prof(AiProviderType::DeepSeek, "https://api.deepseek.com", "deepseek-v4-pro"),
                                                           twoTurnReasoningHistory(), oneTool());
    QCOMPARE(b.value("messages").toArray().at(2).toObject().value("reasoning_content").toString(), QStringLiteral("R-CALL"));
}

// https://platform.kimi.ai/docs/guide/use-kimi-k2-thinking-model : "In both single-task tool-call loops and multi-turn conversations,
// pass the complete assistant message back as-is, including reasoning_content."
void tst_AuditModels::kimiReasoningIsReturnedAfterNextUserMessage()
{
    const QJsonObject b = AiLlmClient::buildOpenAiChatBody(prof(AiProviderType::CustomOpenAi, "https://api.moonshot.cn/v1", "kimi-k3"),
                                                           twoTurnReasoningHistory(), oneTool());
    QCOMPARE(b.value("messages").toArray().at(2).toObject().value("reasoning_content").toString(), QStringLiteral("R-CALL"));
}

// Same rule end to end: the mock answers 400 while an assistant message with tool_calls has no reasoning_content (documented by DeepSeek
// and Kimi, see the two slots above). The error wording is not documented by DeepSeek; the Kimi wording is from forum.cursor.com/t/159625.
void tst_AuditModels::serverRequiringReasoningIsAnswered_data()
{
    QTest::addColumn<int>("provider");
    QTest::addColumn<QString>("model");
    QTest::addColumn<QByteArray>("error");
    QTest::newRow("deepseek") << int(AiProviderType::DeepSeek) << "deepseek-v4-pro" << QByteArray(R"({"error":{"message":"The `reasoning_content` in the thinking mode must be passed back to the API.","type":"invalid_request_error"}})");
    QTest::newRow("kimi") << int(AiProviderType::CustomOpenAi) << "kimi-k2-thinking" << QByteArray(R"({"error":{"message":"thinking is enabled but reasoning_content is missing in assistant tool call message at index 2","type":"invalid_request_error"}})");
}
void tst_AuditModels::serverRequiringReasoningIsAnswered()
{
    QFETCH(int, provider);
    QFETCH(QString, model);
    QFETCH(QByteArray, error);
    Server s([&](int, const QJsonObject &b) {
        for (const QJsonValue &m : b.value("messages").toArray()) {
            const QJsonObject o = m.toObject();
            if (o.contains("tool_calls") && o.value("reasoning_content").toString().isEmpty()) return raw(error, 400);
        }
        return json(completion(say("Готово")));
    });
    const AiLlmResponse r = chat(prof(AiProviderType(provider), s.url(), model), twoTurnReasoningHistory(), oneTool(), false);
    QVERIFY2(r.ok, qPrintable(QStringLiteral("requests=%1 error=%2").arg(s.bodies.size()).arg(r.error)));
}

// https://developers.sber.ru/docs/ru/gigachat/llms-full.txt (guides/functions): the result goes back with role "function" and "name";
// the assistant message carries function_call with an OBJECT in arguments. The schema knows only system/user/assistant/function.
void tst_AuditModels::gigaChatToolLoopUsesFunctionRole()
{
    const AiLlmResponse first = AiLlmClient::parseOpenAiResponse(compact(completion(
        {{"role", "assistant"}, {"content", ""}, {"functions_state_id", "st-1"},
         {"function_call", QJsonObject{{"name", "engineering_calc"}, {"arguments", QJsonObject{{"formula", "2+2"}}}}}}, "function_call")));
    QCOMPARE(first.toolCalls.size(), 1);
    const QJsonArray msgs{user("Посчитай"), first.rawAssistantMessage, tool(first.toolCalls.first().id, "{\"ok\":true}")};
    const QJsonArray sent = AiLlmClient::buildOpenAiChatBody(prof(AiProviderType::GigaChat, "https://x/api/v1", "GigaChat-2-Max"), msgs, oneTool())
                                .value("messages").toArray();
    const QJsonObject res = sent.at(2).toObject();
    QCOMPARE(res.value("role").toString(), QStringLiteral("function"));
    QCOMPARE(res.value("name").toString(), QStringLiteral("engineering_calc"));
    const QJsonObject as = sent.at(1).toObject();
    QVERIFY(as.value("function_call").toObject().value("arguments").isObject());
    QVERIFY(!as.contains("tool_calls"));
}

// Same source: message "content" is a string; files are uploaded and referenced by id in "attachments".
void tst_AuditModels::gigaChatImagesAreNotSentAsImageUrl()
{
    AiProviderProfile p = prof(AiProviderType::GigaChat, "https://x/api/v1", "GigaChat-2-Max");
    p.supportsVision = true; // as in the built-in preset
    const QByteArray b = compact(AiLlmClient::buildOpenAiChatBody(p, {user(imageContent())}, {}));
    QVERIFY2(!b.contains("image_url"), b.left(200).constData());
}

// Text-only servers reject image parts (llama.cpp: "image input is not supported"; vLLM: "... is not a multimodal model").
// Reached by switching the model in a chat whose last turn had an image.
void tst_AuditModels::textOnlyProfileNeverSendsImages()
{
    const QByteArray b = compact(AiLlmClient::buildOpenAiChatBody(prof(AiProviderType::Ollama, "http://l/v1", "qwen3:14b"), {user(imageContent())}, {}));
    QVERIFY2(!b.contains("image_url"), b.left(200).constData());
}

static QJsonArray longToolHistory(const QJsonValue &firstUser)
{
    QJsonArray h{sys("SYSTEM"), user(firstUser)};
    for (int i = 0; i < 8; ++i) {
        const QString id = QStringLiteral("c%1").arg(i);
        h << QJsonObject{{"role", "assistant"}, {"content", ""}, {"tool_calls", QJsonArray{call(id, "engineering_calc", "{}")}}};
        h << tool(id, QString(4000, QLatin1Char('x')));
    }
    return h;
}

// Qwen3.5 chat template: raise_exception('System message must be at the beginning.') for a second system message
// (huggingface.co/Qwen/Qwen3.5-35B-A3B/raw/main/chat_template.jinja). GigaChat: "Массив может содержать только один системный промпт",
// otherwise 422 "Invalid params: system message must be the first message".
void tst_AuditModels::compactedHistoryHasOneSystemMessage()
{
    const auto c = AiContextBudgetManager::compactPreservingWorkingState(longToolHistory("Проверь план"), {}, 8192, 0, 6, false);
    QVERIFY(c.compacted);
    const QJsonArray sent = AiLlmClient::buildOpenAiChatBody(prof(AiProviderType::LmStudioOrVllm, "http://l/v1", "qwen3.5-35b"), c.messages, {})
                                .value("messages").toArray();
    int systems = 0;
    for (const QJsonValue &v : sent) systems += v.toObject().value("role").toString() == QLatin1String("system");
    QCOMPARE(systems, 1);
}

// The task itself must survive. Qwen3.5 template also raises 'No user query found in messages.' without a user message.
void tst_AuditModels::compactionKeepsUserRequestWithImage()
{
    const auto c = AiContextBudgetManager::compactPreservingWorkingState(longToolHistory(imageContent()), {}, 8192, 0, 6, false);
    QVERIFY(c.compacted);
    QVERIFY2(QJsonDocument(c.messages).toJson().contains("Что на листе?"), "the engineer's request disappeared from the history");
}

// Error texts: Ollama server/images.go errCapabilities "does not support" + "tools"; vLLM serving_chat.py v0.9.1 line 170;
// Gemma 2 chat template raise_exception('System role not supported'); Gemma 3 / Mistral templates "roles must alternate".
void tst_AuditModels::rejectedFeatureIsRetriedWithoutIt_data()
{
    QTest::addColumn<QByteArray>("error");
    QTest::addColumn<QString>("feature");
    QTest::newRow("ollama-tools") << QByteArray(R"({"error":{"message":"registry.ollama.ai/library/gemma2:9b does not support tools","type":"api_error"}})") << "tools";
    QTest::newRow("vllm-auto-tool-choice") << QByteArray(R"({"object":"error","message":"\"auto\" tool choice requires --enable-auto-tool-choice and --tool-call-parser to be set","type":"BadRequestError","code":400})") << "tools";
    QTest::newRow("gemma2-system-role") << QByteArray(R"({"object":"error","message":"System role not supported","type":"BadRequestError","code":400})") << "system";
    QTest::newRow("image") << QByteArray(R"({"error":{"message":"image input is not supported - hint: if this is unexpected, you may need to provide the mmproj","code":500}})") << "image";
}
void tst_AuditModels::rejectedFeatureIsRetriedWithoutIt()
{
    QFETCH(QByteArray, error);
    QFETCH(QString, feature);
    Server s([&](int, const QJsonObject &b) {
        bool has = feature == QLatin1String("tools") && b.contains("tools");
        for (const QJsonValue &m : b.value("messages").toArray()) {
            has = has || (feature == QLatin1String("system") && m.toObject().value("role").toString() == QLatin1String("system"));
        }
        has = has || (feature == QLatin1String("image") && compact(b).contains("image_url"));
        return has ? raw(error, 400) : json(completion(say("Готово")));
    });
    AiProviderProfile p = prof(AiProviderType::LmStudioOrVllm, s.url(), "gemma-2-9b-it");
    p.supportsVision = feature == QLatin1String("image");
    const RunOut o = run(p, feature == QLatin1String("image") ? QString() : QStringLiteral("Привет"), 128000,
                         feature == QLatin1String("image") ? QJsonArray{user(imageContent())} : QJsonArray{});
    QVERIFY2(o.state == AiAgentRunState::Completed, qPrintable(QStringLiteral("requests=%1 state=%2 error=%3")
             .arg(s.bodies.size()).arg(AiAgentRunner::stateToString(o.state), o.error)));
}

// The chat window promises automatic recovery (AiChatSessionPaneRunner.cpp:2334), but live chats run through AiAgentRunner.
void tst_AuditModels::contextOverflowIsRecoveredByLiveRunner()
{
    Server s([](int n, const QJsonObject &) {
        return n == 0 ? raw(R"({"error":{"message":"This model's maximum context length is 8192 tokens. However, your request has 9000 input tokens.","type":"BadRequestError","code":400}})", 400)
                      : json(completion(say("Готово")));
    });
    QJsonArray h = longToolHistory("Проверь план");
    const RunOut o = run(prof(AiProviderType::LmStudioOrVllm, s.url(), "some-model"), QString(), 128000, h);
    QVERIFY2(o.state == AiAgentRunState::Completed, qPrintable(QStringLiteral("requests=%1 error=%2").arg(s.bodies.size()).arg(o.error)));
}

void tst_AuditModels::overflowWordingIsRecognised_data()
{
    QTest::addColumn<QString>("text");
    QTest::newRow("openai") << "HTTP 400: Your input exceeds the context window of this model. Please adjust your input and try again.";
    QTest::newRow("openai-old") << "HTTP 400: This model's maximum context length is 8192 tokens. However, your messages resulted in 9000 tokens.";
    QTest::newRow("anthropic") << "Anthropic HTTP 400: prompt is too long: 215000 tokens > 200000 maximum";
    QTest::newRow("mistral") << "HTTP 400: Prompt contains 40000 tokens and 0 draft tokens, too large for model with 32768 maximum context length";
    QTest::newRow("lmstudio") << "HTTP 400: The number of tokens to keep from the initial prompt is greater than the context length.";
    // llama.cpp tools/server/server-context.cpp, ERROR_TYPE_EXCEED_CONTEXT_SIZE
    QTest::newRow("llama.cpp") << "HTTP 400: request (18235 tokens) exceeds the available context size (4096 tokens), try increasing it";
    // discuss.ai.google.dev/t/70784
    QTest::newRow("gemini") << "HTTP 400: The input token count (35868) exceeds the maximum number of tokens allowed (32768).";
}
void tst_AuditModels::overflowWordingIsRecognised()
{
    QFETCH(QString, text);
    QVERIFY(AiContextCompactor::isContextOverflowError(text));
}

// Real windows: config.json max_position_embeddings (SOLAR 4096, Gemma 2 8192), OpenAI model pages (gpt-4 8192, gpt-3.5-turbo 16385),
// Phi-3 "4k-instruct" in the model name.
void tst_AuditModels::contextWindowGuessIsNotAboveRealWindow_data()
{
    QTest::addColumn<QString>("model");
    QTest::addColumn<int>("provider");
    QTest::addColumn<int>("real");
    QTest::newRow("solar-10.7b") << "solar-10.7b-instruct-v1.0" << int(AiProviderType::LmStudioOrVllm) << 4096;
    QTest::newRow("gemma-2") << "gemma-2-9b-it" << int(AiProviderType::LmStudioOrVllm) << 8192;
    QTest::newRow("gemma-2-gateway") << "google/gemma-2-9b-it" << int(AiProviderType::OpenRouter) << 8192;
    QTest::newRow("phi-3-4k") << "phi-3-mini-4k-instruct" << int(AiProviderType::CustomOpenAi) << 4096;
    QTest::newRow("gpt-4") << "gpt-4" << int(AiProviderType::OpenAI) << 8192;
    QTest::newRow("gpt-3.5-turbo") << "gpt-3.5-turbo" << int(AiProviderType::OpenAI) << 16385;
    // https://docs.ollama.com/context-length : "< 24 GiB VRAM: 4k context". The server cuts older messages without an error
    // (server/prompt.go chatPrompt), and /v1 "does not have a way of setting the context size".
    QTest::newRow("ollama-default") << "qwen3:14b" << int(AiProviderType::Ollama) << 4096;
}
void tst_AuditModels::contextWindowGuessIsNotAboveRealWindow()
{
    QFETCH(QString, model);
    QFETCH(int, provider);
    QFETCH(int, real);
    const int guess = AiLlmClient::guessModelContextWindow(model, AiProviderType(provider));
    QVERIFY2(guess <= real, qPrintable(QStringLiteral("guess %1, real %2").arg(guess).arg(real)));
}

// vLLM ModelCard.max_model_len (engine/protocol.py); llama.cpp README GET /v1/models: meta.n_ctx_train.
void tst_AuditModels::modelListReportsServerContextWindow_data()
{
    QTest::addColumn<QJsonObject>("entry");
    QTest::newRow("vllm") << QJsonObject{{"id", "corp-model"}, {"object", "model"}, {"max_model_len", 16384}};
    QTest::newRow("llama.cpp") << QJsonObject{{"id", "corp-model"}, {"object", "model"}, {"meta", QJsonObject{{"n_ctx_train", 16384}}}};
    QTest::newRow("openrouter") << QJsonObject{{"id", "corp-model"}, {"context_length", 16384}};
}
void tst_AuditModels::modelListReportsServerContextWindow()
{
    QFETCH(QJsonObject, entry);
    Server s([&](int, const QJsonObject &) { return json({{"object", "list"}, {"data", QJsonArray{entry}}}); });
    AiLlmClient c;
    QList<AiModelInfo> got;
    bool done = false;
    connect(&c, &AiLlmClient::modelsFetched, &c, [&](bool, const QList<AiModelInfo> &m, const QString &) { got = m; done = true; });
    c.fetchModels(prof(AiProviderType::LmStudioOrVllm, s.url(), "x"));
    spin([&]() { return done; }, 5000);
    QCOMPARE(got.size(), 1);
    QCOMPARE(got.first().contextLength, 16384);
}

void tst_AuditModels::userWindowBelow4kIsRespected()
{
    AiProviderProfile p = prof(AiProviderType::LmStudioOrVllm, "http://l/v1", "tiny");
    p.contextWindowTokens = 2048;
    QVERIFY2(AiLlmClient::effectiveContextWindow(p) <= 4096, qPrintable(QString::number(AiLlmClient::effectiveContextWindow(p))));
}

// Either the first request fits the window the user configured, or the run says that it cannot.
void tst_AuditModels::requestFitsConfiguredWindow_data()
{
    QTest::addColumn<int>("window");
    QTest::addColumn<bool>("compactMode");
    for (int w : {4096, 8192, 16384, 32768}) {
        for (bool c : {false, true}) QTest::newRow(qPrintable(QStringLiteral("%1-%2").arg(w).arg(c ? "economy" : "normal"))) << w << c;
    }
}
void tst_AuditModels::requestFitsConfiguredWindow()
{
    QFETCH(int, window);
    QFETCH(bool, compactMode);
    Server s([](int, const QJsonObject &) { return json(completion(say("Готово"))); });
    AiProviderProfile p = prof(AiProviderType::LmStudioOrVllm, s.url(), "small");
    p.contextWindowTokens = window;
    const RunOut o = run(p, QStringLiteral("Посчитай площадь помещений на чертеже plan.dwg"), window, {}, compactMode);
    if (s.sizes.isEmpty()) { QVERIFY(!o.error.isEmpty()); return; }
    const int est = realTokens(s.sizes.first());
    QVERIFY2(est < window, qPrintable(QStringLiteral("request ~%1 tokens (%2 bytes) sent into a window of %3; state %4, no warning")
                                          .arg(est).arg(s.sizes.first()).arg(window).arg(AiAgentRunner::stateToString(o.state))));
}

// https://docs.ollama.com/api/openai-compatibility : /v1/chat/completions accepts reasoning_effort / reasoning.effort; `think` is listed
// for other endpoints only (openai/openai.go ChatCompletionRequest has no such field), so it is ignored silently.
void tst_AuditModels::ollamaReasoningOffUsesSupportedParameter()
{
    AiChatOptions o;
    o.reasoningEffort = AiReasoningEffort::Off;
    const QJsonObject b = AiLlmClient::buildOpenAiChatBody(prof(AiProviderType::Ollama, "http://localhost:11434/v1", "qwen3:14b"), {user("q")}, {}, false, o);
    QVERIFY2(b.value("reasoning_effort").toString() == QLatin1String("none") ||
             b.value("reasoning").toObject().value("effort").toString() == QLatin1String("none"), compact(b).constData());
}

// ollama openai/openai.go: type Message { ... Reasoning string `json:"reasoning"` }; reasoning_content is not a field of it.
void tst_AuditModels::ollamaReceivesReasoningInSupportedField()
{
    QJsonArray h = twoTurnReasoningHistory();
    h.removeLast();
    h.removeLast();
    const QJsonObject b = AiLlmClient::buildOpenAiChatBody(prof(AiProviderType::Ollama, "http://localhost:11434/v1", "gpt-oss:20b"), h, oneTool());
    QCOMPARE(b.value("messages").toArray().at(2).toObject().value("reasoning").toString(), QStringLiteral("R-CALL"));
}

// Ollama and vLLM report tokens in a stream only for stream_options.include_usage = true (same page; OpenAI API reference).
void tst_AuditModels::localServersAreAskedForStreamUsage()
{
    AiChatOptions o;
    o.enableStreaming = true;
    for (AiProviderType t : {AiProviderType::Ollama, AiProviderType::LmStudioOrVllm, AiProviderType::CustomOpenAi}) {
        const QJsonObject b = AiLlmClient::buildOpenAiChatBody(prof(t, "http://localhost:1/v1", "qwen3:14b"), {user("q")}, {}, false, o);
        QVERIFY2(b.value("stream_options").toObject().value("include_usage").toBool(), qPrintable(AiLlmClient::providerTypeName(t)));
    }
}

// Google uses the same sentence for per-minute and per-day limits, the kind is in quotaId and RetryInfo
// (https://ai.google.dev/gemini-api/docs/troubleshooting asks to retry 429 with backoff).
void tst_AuditModels::geminiPerMinuteLimitIsRetried()
{
    const QByteArray body = R"([{"error":{"code":429,"message":"You exceeded your current quota, please check your plan and billing details. Please retry in 12.3s.","status":"RESOURCE_EXHAUSTED","details":[{"@type":"type.googleapis.com/google.rpc.QuotaFailure","violations":[{"quotaId":"GenerateRequestsPerMinutePerProjectPerModel-FreeTier"}]},{"@type":"type.googleapis.com/google.rpc.RetryInfo","retryDelay":"12s"}]}}])";
    QVERIFY(AiLlmClient::isTransientHttpError(429, body));
}

// OpenAI API reference: "the stream terminated by a data: [DONE] message"; every choice ends with finish_reason.
void tst_AuditModels::cutStreamWithoutFinishIsNotCompleteAnswer_data()
{
    QTest::addColumn<QByteArray>("tail");
    QTest::newRow("clean-close") << QByteArray();
    QTest::newRow("string-error") << QByteArray("data: {\"error\":\"model runner has unexpectedly stopped\"}\n\n");
}
void tst_AuditModels::cutStreamWithoutFinishIsNotCompleteAnswer()
{
    QFETCH(QByteArray, tail);
    Server s([&](int, const QJsonObject &) { return sse(ev(chunk({{"content", "Площадь помещения 12"}})) + tail); });
    const AiLlmResponse r = chat(prof(AiProviderType::LmStudioOrVllm, s.url(), "m"), {user("q")}, {}, true);
    QVERIFY2(!r.ok || r.truncatedByMaxTokens || !r.incompleteReason.isEmpty(), qPrintable("accepted as complete: " + r.content));
}

// OpenAI: finish_reason `content_filter` "if content was omitted"; `length` = cut. Anthropic: model_context_window_exceeded
// "Treat the response as truncated". The engineer must be able to see that the answer is not complete.
void tst_AuditModels::truncatedOrFilteredAnswerIsReportedByRunner_data()
{
    QTest::addColumn<bool>("anthropic");
    QTest::addColumn<QString>("reason");
    QTest::newRow("length") << false << "length";
    QTest::newRow("content_filter") << false << "content_filter";
    QTest::newRow("claude-window") << true << "model_context_window_exceeded";
}
void tst_AuditModels::truncatedOrFilteredAnswerIsReportedByRunner()
{
    QFETCH(bool, anthropic);
    QFETCH(QString, reason);
    Server s([&](int, const QJsonObject &) {
        return anthropic ? json({{"type", "message"}, {"stop_reason", reason}, {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "Итого: 12"}}}}})
                         : json(completion(say("Итого: 12"), reason));
    });
    AiProviderProfile p = prof(anthropic ? AiProviderType::AnthropicClaude : AiProviderType::CustomOpenAi, s.url(), anthropic ? "claude-sonnet-5-6" : "m");
    p.maxOutputTokens = 512; // set by the user, so finishChatRun does not continue the answer automatically
    const RunOut o = run(p, QStringLiteral("Посчитай итог"));
    bool told = o.state != AiAgentRunState::Completed || o.answer != QStringLiteral("Итого: 12");
    for (const AiAgentEvent &e : o.events) {
        const QByteArray j = compact(e.payload);
        told = told || j.contains("truncat") || j.contains("\"" + reason.toUtf8() + "\"") || j.contains("finish_reason");
    }
    QVERIFY2(told, "state Completed, answer \"Итого: 12\", no event mentions the cut");
}

// DeepSeek/OpenAI-compatible: reasoning is not the answer. finish_reason=length with empty content = no answer was produced.
void tst_AuditModels::reasoningCutByLimitIsNotShownAsAnswer()
{
    const AiLlmResponse r = AiLlmClient::parseOpenAiResponse(compact(completion(
        {{"role", "assistant"}, {"content", ""}, {"reasoning_content", "Допустим, нагрузка 5 кН, хотя нет, проверю"}}, "length")));
    QVERIFY2(!r.ok || r.content.isEmpty(), qPrintable("shown as the answer: " + r.content));
}

// Two calls without id and with index 0. Existing tests cover the same index with different ids.
void tst_AuditModels::parallelCallsWithoutIdsStaySeparate()
{
    auto tc = [](const QString &args) {
        return QJsonArray{QJsonObject{{"index", 0}, {"function", QJsonObject{{"name", "engineering_calc"}, {"arguments", args}}}}};
    };
    const AiLlmResponse r = AiLlmClient::parseOpenAiSseStream(ev(chunk({{"tool_calls", tc("{\"formula\":\"1\"}")}})) +
                                                              ev(chunk({{"tool_calls", tc("{\"formula\":\"2\"}")}})) +
                                                              ev(chunk({}, "tool_calls")) + "data: [DONE]\n\n");
    QVERIFY2(r.toolCalls.size() == 2 || (!r.toolCalls.isEmpty() && r.toolCalls.first().argumentsParseFailed),
             qPrintable(QStringLiteral("%1 call(s), arguments %2").arg(r.toolCalls.size())
                            .arg(QString::fromUtf8(compact(r.toolCalls.value(0).arguments)))));
    QCOMPARE(r.toolCalls.size(), 2);
}

// A chat may continue with another provider; Anthropic requires unique tool_use ids in the history.
void tst_AuditModels::cliCallIdsAreUniqueAcrossTurns()
{
    const QString t = QStringLiteral("<tool_call>{\"name\":\"engineering_calc\",\"arguments\":{}}</tool_call>");
    const auto a = AiCliSubscriptionBackend::extractToolCallsFromText(t);
    const auto b = AiCliSubscriptionBackend::extractToolCallsFromText(t);
    QVERIFY2(a.first().id != b.first().id, qPrintable(a.first().id));
}

// Anthropic Messages API: tool_use.id pattern ^[a-zA-Z0-9_-]+$. Kimi returns ids like "functions.read:0" (model card).
// Mistral: "Tool call IDs should be alphanumeric strings with length 9!" (Mistral-7B-Instruct-v0.3 chat template).
void tst_AuditModels::foreignToolCallIdsAreValidForTarget_data()
{
    QTest::addColumn<int>("target");
    QTest::addColumn<QString>("url");
    QTest::addColumn<QString>("id");
    QTest::addColumn<QString>("pattern");
    QTest::newRow("kimi->claude") << int(AiProviderType::AnthropicClaude) << "https://api.anthropic.com/v1" << "functions.engineering_calc:0" << "^[a-zA-Z0-9_-]+$";
    QTest::newRow("openai->mistral") << int(AiProviderType::CustomOpenAi) << "https://api.mistral.ai/v1" << "call_abc123def456" << "^[a-zA-Z0-9]{9}$";
}
void tst_AuditModels::foreignToolCallIdsAreValidForTarget()
{
    QFETCH(int, target);
    QFETCH(QString, url);
    QFETCH(QString, id);
    QFETCH(QString, pattern);
    const QJsonArray h{user("q"), QJsonObject{{"role", "assistant"}, {"content", ""}, {"tool_calls", QJsonArray{call(id, "engineering_calc", "{}")}}}, tool(id, "{}")};
    const AiProviderProfile p = prof(AiProviderType(target), url, target == int(AiProviderType::AnthropicClaude) ? "claude-sonnet-5-6" : "mistral-large-latest");
    QString sent;
    if (target == int(AiProviderType::AnthropicClaude)) {
        for (const QJsonValue &b : AiLlmClient::convertOpenAiToAnthropicBody(p, h, oneTool()).value("messages").toArray().at(1).toObject().value("content").toArray()) {
            if (b.toObject().value("type").toString() == QLatin1String("tool_use")) sent = b.toObject().value("id").toString();
        }
    } else {
        sent = AiLlmClient::buildOpenAiChatBody(p, h, oneTool()).value("messages").toArray().at(1).toObject().value("tool_calls").toArray().at(0).toObject().value("id").toString();
    }
    QVERIFY2(QRegularExpression(pattern).match(sent).hasMatch(), qPrintable(sent));
}

// Sources: Qwen3.5-35B-A3B config.json has vision_config; OpenAI o3 page "Input modalities: text, image", snapshot o3-2025-04-16;
// DeepSeek pricing page: Vision yes for deepseek-flash.
void tst_AuditModels::visionOfKnownMultimodalModels_data()
{
    QTest::addColumn<QString>("model");
    QTest::addColumn<int>("provider");
    QTest::newRow("qwen3.5") << "Qwen/Qwen3.5-35B-A3B" << int(AiProviderType::LmStudioOrVllm);
    QTest::newRow("o3-snapshot") << "o3-2025-04-16" << int(AiProviderType::OpenAI);
    QTest::newRow("deepseek-flash") << "deepseek-flash" << int(AiProviderType::DeepSeek);
    QTest::newRow("gpt-4o") << "gpt-4o" << int(AiProviderType::OpenAI);
    QTest::newRow("claude") << "claude-sonnet-5-6" << int(AiProviderType::AnthropicClaude);
    QTest::newRow("gemini") << "gemini-3-pro" << int(AiProviderType::GoogleGemini);
}
void tst_AuditModels::visionOfKnownMultimodalModels()
{
    QFETCH(QString, model);
    QFETCH(int, provider);
    QVERIFY(AiLlmClient::guessModelSupportsVision(model, AiProviderType(provider)));
}

// https://api-docs.deepseek.com/updates : "deepseek-chat and deepseek-reasoner, will be discontinued in three months (2026-07-24)".
void tst_AuditModels::presetModelsAreNotRetired()
{
    for (const AiProviderProfile &p : AiLlmClient::builtInPresets()) {
        QVERIFY2(p.model != QLatin1String("deepseek-chat"), qPrintable(p.id + " uses " + p.model));
    }
}

// ------------------------------------------------------------------------------------------------ verified behaviour

void tst_AuditModels::okStreamVariants_data()
{
    QTest::addColumn<QByteArray>("body");
    QTest::addColumn<int>("piece");
    const QByteArray a = ev(chunk({{"role", "assistant"}, {"content", "Площадь "}})), b = ev(chunk({{"content", "12 м²"}})), f = ev(chunk({}, "stop"));
    const QByteArray d = "data: [DONE]\n\n";
    QByteArray crlf = a + b + f + d;
    crlf.replace("\n", "\r\n");
    QTest::newRow("plain") << QByteArray(a + b + f + d) << 0;
    QTest::newRow("crlf") << crlf << 0;
    QTest::newRow("byte-by-byte-utf8") << QByteArray(a + b + f + d) << 1;
    QTest::newRow("comments") << QByteArray(": OPENROUTER PROCESSING\n\n" + a + ": ping\n\n" + b + f + d) << 0;
    QTest::newRow("no-done") << QByteArray(a + b + f) << 0;
    QTest::newRow("usage-only-chunk") << QByteArray(a + b + f + ev({{"choices", QJsonArray()}, {"usage", QJsonObject{{"prompt_tokens", 5}, {"completion_tokens", 2}}}}) + d) << 0;
    QTest::newRow("no-space-after-data") << QByteArray(a + b + f + d).replace("data: ", "data:") << 0;
    QTest::newRow("json-instead-of-sse") << compact(completion(say("Площадь 12 м²"))) << 0;
    QTest::newRow("last-line-without-newline") << QByteArray(a + b + f).trimmed() << 0;
}
void tst_AuditModels::okStreamVariants()
{
    QFETCH(QByteArray, body);
    QFETCH(int, piece);
    Server s([&](int, const QJsonObject &) { return sse(body, piece); });
    const AiLlmResponse r = chat(prof(AiProviderType::CustomOpenAi, s.url(), "m"), {user("q")}, {}, true);
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.content, QStringLiteral("Площадь 12 м²"));
}

void tst_AuditModels::okArgumentForms_data()
{
    QTest::addColumn<QJsonValue>("args");
    QTest::addColumn<bool>("fail");
    QTest::addColumn<QString>("formula");
    QTest::newRow("string") << QJsonValue("{\"formula\":\"2+2\"}") << false << "2+2";
    QTest::newRow("object") << QJsonValue(QJsonObject{{"formula", "2+2"}}) << false << "2+2";
    QTest::newRow("double-encoded") << QJsonValue("\"{\\\"formula\\\":\\\"2+2\\\"}\"") << false << "2+2";
    QTest::newRow("fenced") << QJsonValue("```json\n{\"formula\":\"2+2\"}\n```") << false << "2+2";
    QTest::newRow("trailing-comma") << QJsonValue("{\"formula\":\"2+2\",}") << false << "2+2";
    QTest::newRow("empty") << QJsonValue("") << false << "";
    QTest::newRow("null") << QJsonValue() << false << "";
    QTest::newRow("truncated") << QJsonValue("{\"formula\":\"2+") << true << "";
    QTest::newRow("garbage") << QJsonValue("formula = 2") << true << "";
}
void tst_AuditModels::okArgumentForms()
{
    QFETCH(QJsonValue, args);
    QFETCH(bool, fail);
    QFETCH(QString, formula);
    const AiLlmResponse r = AiLlmClient::parseOpenAiResponse(compact(completion({{"role", "assistant"}, {"content", QJsonValue()},
        {"tool_calls", QJsonArray{QJsonObject{{"type", "function"}, {"function", QJsonObject{{"name", "engineering_calc"}, {"arguments", args}}}}}}}, "tool_calls")));
    QCOMPARE(r.toolCalls.size(), 1);
    QVERIFY(!r.toolCalls.first().id.isEmpty()); // the id was missing
    QCOMPARE(r.toolCalls.first().argumentsParseFailed, fail);
    QCOMPARE(r.toolCalls.first().arguments.value("formula").toString(), formula);
}

void tst_AuditModels::okParameterFallbacks_data()
{
    QTest::addColumn<QByteArray>("error");
    QTest::addColumn<QString>("param");
    QTest::newRow("temperature") << QByteArray(R"({"error":{"message":"Unsupported value: 'temperature' does not support 0.2 with this model. Only the default (1) value is supported.","param":"temperature"}})") << "temperature";
    QTest::newRow("max_tokens") << QByteArray(R"({"error":{"message":"Unsupported parameter: 'max_tokens' is not supported with this model. Use 'max_completion_tokens' instead.","param":"max_tokens"}})") << "max_tokens";
    QTest::newRow("reasoning_effort") << QByteArray(R"({"error":{"message":"Unrecognized request argument supplied: reasoning_effort"}})") << "reasoning_effort";
}
void tst_AuditModels::okParameterFallbacks()
{
    QFETCH(QByteArray, error);
    QFETCH(QString, param);
    Server s([&](int, const QJsonObject &b) { return b.contains(param) ? raw(error, 400) : json(completion(say("ok"))); });
    AiProviderProfile p = prof(AiProviderType::CustomOpenAi, s.url(), "future-model-9");
    p.temperature = 0.2;
    p.maxOutputTokens = 1000;
    const AiLlmResponse r = chat(p, {user("q")}, oneTool(), false, 12000, AiReasoningEffort::Low);
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(s.bodies.size(), 2);
}

// Common subset: ai.google.dev function declarations, OpenAI non-strict function parameters, Anthropic input_schema.
void tst_AuditModels::okToolSchemasStayInsideCommonSubset()
{
    AiAgentService svc;
    QStringList issues;
    const QJsonArray defs = svc.openAiToolDefinitions(false, AiToolScope::All);
    static const QRegularExpression nameRe(QStringLiteral("^[a-zA-Z0-9_-]{1,64}$"));
    for (const QJsonValue &v : defs) {
        const QJsonObject fn = v.toObject().value("function").toObject();
        const QString n = fn.value("name").toString();
        if (!nameRe.match(n).hasMatch()) issues << n + ": name";
        if (fn.value("parameters").toObject().value("type").toString() != QLatin1String("object")) issues << n + ": root is not an object";
        schemaIssues(n, fn.value("parameters").toObject(), issues);
    }
    qInfo("%lld tools checked, %lld issues", (long long)defs.size(), (long long)issues.size());
    QVERIFY2(issues.isEmpty(), qPrintable(issues.mid(0, 25).join("\n")));
}

// openai-openapi manual_spec: "A max of 128 functions are supported."
void tst_AuditModels::okToolCountBelowOpenAiLimit()
{
    AiAgentService svc;
    const int n = svc.openAiToolDefinitions(false, AiToolScope::All).size();
    QVERIFY2(n <= 128, qPrintable(QString::number(n)));
}

void tst_AuditModels::okRetryAfterAndRateLimitRetry()
{
    Server s([](int n, const QJsonObject &) {
        Reply r = n == 0 ? raw(R"({"error":{"message":"Rate limit reached"}})", 429) : json(completion(say("ok")));
        if (n == 0) r.extraHeaders = "Retry-After: 1\r\n";
        return r;
    });
    const AiLlmResponse r = chat(prof(AiProviderType::CustomOpenAi, s.url(), "m"), {user("q")}, {}, false);
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(s.bodies.size(), 2);
    QCOMPARE(AiLlmClient::parseRetryAfterSeconds("17"), 17);
}

void tst_AuditModels::okStreamErrorsAreErrors()
{
    const AiLlmResponse r = AiLlmClient::parseOpenAiSseStream(ev(chunk({{"content", "Площадь"}})) +
        ev({{"error", QJsonObject{{"code", "server_error"}, {"message", "Provider disconnected"}}},
            {"choices", QJsonArray{QJsonObject{{"index", 0}, {"delta", QJsonObject{{"content", ""}}}, {"finish_reason", "error"}}}}}));
    QVERIFY(!r.ok);
    QVERIFY(!AiLlmClient::parseOpenAiResponse(compact(completion(say("")))).ok);
}

void tst_AuditModels::okOpenAiToolLoopEndToEnd()
{
    Server s([](int n, const QJsonObject &) {
        return n == 0 ? json(completion({{"role", "assistant"}, {"content", QJsonValue()}, {"tool_calls", QJsonArray{call("call_1", "get_domain_guide", "{\"topic\":\"cad_script\"}")}}}, "tool_calls"))
                      : json(completion(say("Готово")));
    });
    const RunOut o = run(prof(AiProviderType::CustomOpenAi, s.url(), "m"), QStringLiteral("Покажи справку"));
    QCOMPARE(o.state, AiAgentRunState::Completed);
    QCOMPARE(o.tools, 1);
    QCOMPARE(s.bodies.at(1).value("messages").toArray().last().toObject().value("tool_call_id").toString(), QStringLiteral("call_1"));
}

// OpenAI API reference: tool message `tool_call_id` = "Tool call that this message is responding to". A server that omits the id
// must still get the same non-empty id in the assistant message and in the result.
void tst_AuditModels::missingCallIdIsConsistentInNextRequest_data()
{
    QTest::addColumn<bool>("stream");
    QTest::newRow("json") << false;
    QTest::newRow("sse") << true;
}
void tst_AuditModels::missingCallIdIsConsistentInNextRequest()
{
    QFETCH(bool, stream);
    QJsonObject c = call("", "get_domain_guide", "{\"topic\":\"cad_script\"}");
    c.remove("id");
    Server s([&](int n, const QJsonObject &) {
        if (n > 0) return json(completion(say("Готово")));
        if (!stream) return json(completion({{"role", "assistant"}, {"content", QJsonValue()}, {"tool_calls", QJsonArray{c}}}, "tool_calls"));
        QJsonObject d = c;
        d.insert("index", 0);
        return sse(ev(chunk({{"tool_calls", QJsonArray{d}}})) + ev(chunk({}, "tool_calls")) + "data: [DONE]\n\n");
    });
    const RunOut o = run(prof(AiProviderType::CustomOpenAi, s.url(), "m"), QStringLiteral("Покажи справку"), 128000, {}, false, stream);
    QCOMPARE(o.tools, 1);
    const QJsonArray m = s.bodies.at(1).value("messages").toArray();
    const QString result = m.last().toObject().value("tool_call_id").toString();
    const QString sent = m.at(m.size() - 2).toObject().value("tool_calls").toArray().at(0).toObject().value("id").toString();
    QVERIFY2(!sent.isEmpty() && sent == result, qPrintable(QStringLiteral("assistant id '%1', result id '%2'").arg(sent, result)));
}

/// Prints the size of the fixed part of every request; AICORE_AUDIT_DUMP=<dir> also saves it for an external tokenizer.
void tst_AuditModels::measurePromptSizes()
{
    AiAgentService svc;
    const QString dump = qEnvironmentVariable("AICORE_AUDIT_DUMP");
    const QSet<QString> dwg = AiAgentService::detectToolGroupsForContext(QStringLiteral("Посчитай площадь помещений на чертеже plan.dwg"), {});
    for (bool c : {false, true}) {
        for (int scope = 0; scope < 3; ++scope) {
            AiSystemPromptOptions o;
            o.compact = c;
            o.supportsVision = false;
            o.dynamicToolGroups = scope > 0;
            if (scope == 2) o.activeToolGroups = dwg;
            const QByteArray sp = AiDomainGuide::assembleSystemPrompt(o).toUtf8();
            const QJsonArray t = scope == 0 ? svc.openAiToolDefinitions(c, AiToolScope::All)
                                            : svc.openAiToolDefinitionsForGroups(c, scope == 2 ? dwg : QSet<QString>{});
            const QByteArray tb = QJsonDocument(t).toJson(QJsonDocument::Compact);
            const char *names[] = {"all", "auto-base", "auto-dwg"};
            qInfo("%s %s: system %lld B, tools %lld (%lld B), product estimate %d tokens", c ? "economy" : "normal", names[scope],
                  (long long)sp.size(), (long long)t.size(), (long long)tb.size(), estTokens(sp.size() + tb.size()));
            if (!dump.isEmpty()) {
                QFile f(dump + QStringLiteral("/%1_%2.txt").arg(c ? "economy" : "normal", names[scope]));
                if (f.open(QIODevice::WriteOnly)) f.write(sp + "\n\x01\n" + tb);
            }
        }
    }
}

int main(int argc, char **argv)
{
    // No real settings, tokens or CLI logins may be visible to this process.
    QTemporaryDir home;
    for (const char *v : {"HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "CODEX_HOME", "CLAUDE_CONFIG_DIR"}) qputenv(v, home.path().toUtf8());
    qputenv("PATH", "/usr/bin:/bin");
    QCoreApplication app(argc, argv);
    tst_AuditModels t;
    return QTest::qExec(&t, argc, argv);
}

#include "tst_AuditModels.moc"
