// Contract tests for the LLM transport layer (S4-01..S4-06). Fully offline: a loopback HTTP/SSE server
// on 127.0.0.1:0 plays the provider, and this very binary plays the subscription CLI.

#include "AiLlmClient.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtTest>

#include <memory>

namespace {

QByteArray compact(const QJsonObject &o)
{
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

/// One scripted HTTP exchange.
struct Reply {
    int status = 200;
    QByteArray contentType = "application/json";
    QList<QByteArray> chunks;
    int chunkDelayMs = 0;
    bool holdOpen = false;  // never finish the response (half-open connection)
    bool dropAfter = false; // cut the TCP connection without the terminating chunk
};

Reply jsonReply(const QJsonObject &body, int status = 200)
{
    Reply r;
    r.status = status;
    r.chunks = {compact(body)};
    return r;
}

/// SSE reply delivered in `pieceSize`-byte TCP writes, so events and UTF-8 sequences get split mid-way.
Reply sseReply(const QList<QByteArray> &events, int pieceSize = 0)
{
    Reply r;
    r.contentType = "text/event-stream";
    if (pieceSize <= 0) {
        r.chunks = events;
        return r;
    }
    const QByteArray all = events.join();
    for (int i = 0; i < all.size(); i += pieceSize) {
        r.chunks.append(all.mid(i, pieceSize));
    }
    return r;
}

QByteArray sseData(const QJsonObject &o)
{
    return "data: " + compact(o) + "\n\n";
}

QByteArray sseEvent(const QJsonObject &o)
{
    return "event: " + o.value(QStringLiteral("type")).toString().toUtf8() + "\n" + sseData(o);
}

/// Scripted provider: answers request N with reply N and records every JSON body it received.
class LoopbackProvider : public QObject
{
public:
    explicit LoopbackProvider(QList<Reply> replies)
        : mReplies(std::move(replies))
    {
        QObject::connect(&mServer, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *s = mServer.nextPendingConnection()) {
                QObject::connect(s, &QTcpSocket::readyRead, this, [this, s]() { onReadyRead(s); });
                QObject::connect(s, &QTcpSocket::disconnected, this, [this, s]() {
                    ++disconnects;
                    mBuffers.remove(s);
                    s->deleteLater();
                });
            }
        });
        mOk = mServer.listen(QHostAddress::LocalHost, 0);
    }

    bool isListening() const { return mOk; }
    QString url() const { return QStringLiteral("http://127.0.0.1:%1/v1").arg(mServer.serverPort()); }

    QList<QJsonObject> bodies;
    QList<QByteArray> paths;
    int disconnects = 0;

private:
    void onReadyRead(QTcpSocket *s)
    {
        QByteArray &buf = mBuffers[s];
        buf += s->readAll();
        const int headEnd = buf.indexOf("\r\n\r\n");
        if (headEnd < 0) return;
        const QByteArray head = buf.left(headEnd);
        int contentLength = 0;
        for (const QByteArray &line : head.split('\n')) {
            if (line.toLower().startsWith("content-length:")) {
                contentLength = line.mid(15).trimmed().toInt();
            }
        }
        if (buf.size() < headEnd + 4 + contentLength) return;
        paths.append(head.split(' ').value(1));
        bodies.append(QJsonDocument::fromJson(buf.mid(headEnd + 4, contentLength)).object());
        buf.clear();

        const int idx = bodies.size() - 1;
        if (idx >= mReplies.size()) {
            Reply extra = jsonReply(QJsonObject{{"error", QJsonObject{{"message", "unexpected extra request"}}}}, 418);
            send(s, extra);
            return;
        }
        send(s, mReplies.at(idx));
    }

    void send(QTcpSocket *s, const Reply &r)
    {
        s->write("HTTP/1.1 " + QByteArray::number(r.status) + " X\r\nContent-Type: " + r.contentType +
                 "\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n");
        s->flush();
        pump(s, r, 0);
    }

    void pump(QPointer<QTcpSocket> s, const Reply &r, int i)
    {
        if (!s || s->state() != QAbstractSocket::ConnectedState) return;
        if (i >= r.chunks.size()) {
            if (r.holdOpen) return;
            if (!r.dropAfter) s->write("0\r\n\r\n");
            s->flush();
            s->disconnectFromHost();
            return;
        }
        const QByteArray &c = r.chunks.at(i);
        if (!c.isEmpty()) {
            s->write(QByteArray::number(c.size(), 16) + "\r\n" + c + "\r\n");
            s->flush();
        }
        QTimer::singleShot(r.chunkDelayMs, this, [this, s, r, i]() { pump(s, r, i + 1); });
    }

    QTcpServer mServer;
    QList<Reply> mReplies;
    QHash<QTcpSocket *, QByteArray> mBuffers;
    bool mOk = false;
};

AiProviderProfile makeProfile(AiProviderType type, const QString &url, const QString &model)
{
    AiProviderProfile p;
    p.id = QStringLiteral("loopback");
    p.displayName = p.id;
    p.provider = type;
    p.baseUrl = url;
    p.apiKey = QStringLiteral("test-key");
    p.model = model;
    return p;
}

/// Sends one chat request and waits for exactly one chatFinished.
AiLlmResponse runChat(AiLlmClient &client,
                      const AiProviderProfile &profile,
                      const QJsonArray &messages,
                      const QJsonArray &tools,
                      const AiChatOptions &options,
                      int timeoutMs = 15000)
{
    AiLlmResponse out;
    out.error = QStringLiteral("test timeout: chatFinished was not emitted");
    bool done = false;
    const auto conn = QObject::connect(&client, &AiLlmClient::chatFinished, &client,
                                       [&](const AiLlmResponse &r) { out = r; done = true; });
    client.sendChat(profile, messages, tools, options);
    QElapsedTimer t;
    t.start();
    while (!done && t.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QTest::qSleep(1);
    }
    QObject::disconnect(conn);
    return out;
}

QJsonObject userMsg(const QJsonValue &content)
{
    return QJsonObject{{"role", "user"}, {"content", content}};
}

QJsonObject toolMsg(const QString &id, const QString &content)
{
    return QJsonObject{{"role", "tool"}, {"tool_call_id", id}, {"content", content}};
}

QJsonObject imagePart(const QString &dataUrl)
{
    return QJsonObject{{"type", "image_url"}, {"image_url", QJsonObject{{"url", dataUrl}}}};
}

QJsonObject toolCall(const QString &id, const QString &name, const QString &args)
{
    return QJsonObject{{"id", id}, {"type", "function"},
                       {"function", QJsonObject{{"name", name}, {"arguments", args}}}};
}

QJsonArray sampleTools()
{
    return QJsonArray{QJsonObject{
        {"type", "function"},
        {"function", QJsonObject{
            {"name", "inspect_dwg"},
            {"description", "Inspect a drawing"},
            {"parameters", QJsonObject{{"type", "object"},
                                       {"properties", QJsonObject{{"path", QJsonObject{{"type", "string"}}}}}}}
        }}
    }};
}

QStringList blockTypes(const QJsonArray &blocks)
{
    QStringList out;
    for (const QJsonValue &v : blocks) out << v.toObject().value(QStringLiteral("type")).toString();
    return out;
}

const QString kSigA = QStringLiteral("EqQBCgIYAhIM1gbcDa9GJwZA2b3hGgxBdjrkzLoky3dl1pk+/==");
const QString kThink = QStringLiteral("  Проверяю слои АР-01.\nНужен inspect_dwg. ");

QJsonObject anthropicToolTurn()
{
    return QJsonObject{
        {"type", "message"}, {"role", "assistant"}, {"stop_reason", "tool_use"},
        {"content", QJsonArray{
            QJsonObject{{"type", "thinking"}, {"thinking", kThink}, {"signature", kSigA}},
            QJsonObject{{"type", "redacted_thinking"}, {"data", "cmVkYWN0ZWQ="}},
            QJsonObject{{"type", "text"}, {"text", "Смотрю чертёж."}},
            QJsonObject{{"type", "tool_use"}, {"id", "toolu_1"}, {"name", "inspect_dwg"},
                        {"input", QJsonObject{{"path", "a.dwg"}}}}
        }},
        {"usage", QJsonObject{{"input_tokens", 10}, {"output_tokens", 5}}}
    };
}

QList<QByteArray> anthropicToolTurnSse()
{
    auto start = [](int i, const QJsonObject &cb) {
        return sseEvent(QJsonObject{{"type", "content_block_start"}, {"index", i}, {"content_block", cb}});
    };
    auto delta = [](int i, const QJsonObject &d) {
        return sseEvent(QJsonObject{{"type", "content_block_delta"}, {"index", i}, {"delta", d}});
    };
    auto stop = [](int i) { return sseEvent(QJsonObject{{"type", "content_block_stop"}, {"index", i}}); };
    return {
        sseEvent(QJsonObject{{"type", "message_start"},
                             {"message", QJsonObject{{"usage", QJsonObject{{"input_tokens", 10}}}}}}),
        start(0, QJsonObject{{"type", "thinking"}, {"thinking", ""}, {"signature", ""}}),
        delta(0, QJsonObject{{"type", "thinking_delta"}, {"thinking", kThink.left(9)}}),
        delta(0, QJsonObject{{"type", "thinking_delta"}, {"thinking", kThink.mid(9)}}),
        delta(0, QJsonObject{{"type", "signature_delta"}, {"signature", kSigA.left(20)}}),
        delta(0, QJsonObject{{"type", "signature_delta"}, {"signature", kSigA.mid(20)}}),
        stop(0),
        start(1, QJsonObject{{"type", "redacted_thinking"}, {"data", "cmVkYWN0ZWQ="}}),
        stop(1),
        start(2, QJsonObject{{"type", "text"}, {"text", ""}}),
        delta(2, QJsonObject{{"type", "text_delta"}, {"text", "Смотрю чертёж."}}),
        stop(2),
        start(3, QJsonObject{{"type", "tool_use"}, {"id", "toolu_1"}, {"name", "inspect_dwg"},
                             {"input", QJsonObject()}}),
        delta(3, QJsonObject{{"type", "input_json_delta"}, {"partial_json", "{\"path\":"}}),
        delta(3, QJsonObject{{"type", "input_json_delta"}, {"partial_json", "\"a.dwg\"}"}}),
        stop(3),
        sseEvent(QJsonObject{{"type", "message_delta"}, {"delta", QJsonObject{{"stop_reason", "tool_use"}}},
                             {"usage", QJsonObject{{"output_tokens", 5}}}}),
        sseEvent(QJsonObject{{"type", "message_stop"}})
    };
}

QJsonObject anthropicFinal(const QString &text = QStringLiteral("Готово."))
{
    return QJsonObject{{"type", "message"}, {"role", "assistant"}, {"stop_reason", "end_turn"},
                       {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}},
                       {"usage", QJsonObject{{"input_tokens", 20}, {"output_tokens", 2}}}};
}

AiChatOptions withEffort(AiReasoningEffort eff, bool stream = false)
{
    AiChatOptions o;
    o.reasoningEffort = eff;
    o.enableStreaming = stream;
    return o;
}

} // namespace

class tst_AiLlmTransport : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();

    void testS401AnthropicSignedThinkingSurvivesSecondToolTurnJson();
    void testS401AnthropicSignedThinkingSurvivesSecondToolTurnSse();
    void testS401UnsignedOrMissingThinkingNeverBreaksOpenToolTurn();
    void testS401ThinkingConfigMatchesClaudeGeneration();
    void testS401InterleavedBlocksKeepOriginalOrder();
    void testS401AnthropicBrokenResponsesFailCleanly();

    void testS402StreamedToolCallExtensionsEqualJsonParser();
    void testS402ParallelCallsWithRepeatedOrMissingIndexStaySeparate();
    void testS402TurnReasoningIsStoredByBothParsers();
    void testS402GeminiSignatureReturnsOnSecondTurn();
    void testS402ForeignExtensionsAreRemovedForStrictProviders();
    void testS402ReasoningOffMapping();
    void testS402BrokenStreamsAreErrors();
};

void tst_AiLlmTransport::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

// ============================================================================
// S4-01 · Anthropic signed thinking
// ============================================================================

static void verifyAnthropicSecondTurn(const Reply &firstReply, bool stream)
{
    LoopbackProvider provider({firstReply, jsonReply(anthropicFinal())});
    QVERIFY(provider.isListening());
    const AiProviderProfile prof = makeProfile(AiProviderType::AnthropicClaude, provider.url(),
                                               QStringLiteral("claude-sonnet-4-5"));
    const AiChatOptions opts = withEffort(AiReasoningEffort::High, stream);
    AiLlmClient client;
    QJsonArray history{userMsg(QStringLiteral("Проверь a.dwg"))};

    const AiLlmResponse first = runChat(client, prof, history, sampleTools(), opts);
    QVERIFY2(first.ok, qPrintable(first.error));
    QCOMPARE(first.toolCalls.size(), 1);
    QCOMPARE(first.toolCalls.first().arguments.value(QStringLiteral("path")).toString(), QStringLiteral("a.dwg"));
    QCOMPARE(first.reasoning, kThink.trimmed());

    history.append(first.rawAssistantMessage);
    history.append(toolMsg(QStringLiteral("toolu_1"), QStringLiteral("{\"ok\":true}")));
    const AiLlmResponse second = runChat(client, prof, history, sampleTools(), opts);
    QVERIFY2(second.ok, qPrintable(second.error));
    QCOMPARE(second.content, QStringLiteral("Готово."));

    QCOMPARE(provider.bodies.size(), 2);
    const QJsonObject body = provider.bodies.at(1);
    QCOMPARE(body.value(QStringLiteral("thinking")).toObject().value(QStringLiteral("type")).toString(),
             QStringLiteral("enabled"));
    const QJsonArray blocks = body.value(QStringLiteral("messages")).toArray().at(1).toObject()
                                  .value(QStringLiteral("content")).toArray();
    QCOMPARE(blockTypes(blocks), (QStringList{"thinking", "redacted_thinking", "text", "tool_use"}));
    // The thinking text must come back byte for byte: the signature covers it.
    QCOMPARE(blocks.at(0).toObject().value(QStringLiteral("thinking")).toString(), kThink);
    QCOMPARE(blocks.at(0).toObject().value(QStringLiteral("signature")).toString(), kSigA);
    QCOMPARE(blocks.at(1).toObject().value(QStringLiteral("data")).toString(), QStringLiteral("cmVkYWN0ZWQ="));
}

void tst_AiLlmTransport::testS401AnthropicSignedThinkingSurvivesSecondToolTurnJson()
{
    verifyAnthropicSecondTurn(jsonReply(anthropicToolTurn()), false);
}

void tst_AiLlmTransport::testS401AnthropicSignedThinkingSurvivesSecondToolTurnSse()
{
    verifyAnthropicSecondTurn(sseReply(anthropicToolTurnSse(), 1), true);
}

void tst_AiLlmTransport::testS401UnsignedOrMissingThinkingNeverBreaksOpenToolTurn()
{
    const AiProviderProfile prof = makeProfile(AiProviderType::AnthropicClaude, QStringLiteral("http://127.0.0.1:1"),
                                               QStringLiteral("claude-sonnet-4-5"));
    const QJsonArray calls{toolCall(QStringLiteral("t1"), QStringLiteral("inspect_dwg"), QStringLiteral("{}"))};
    auto build = [&](const QJsonArray &msgs) {
        return AiLlmClient::convertOpenAiToAnthropicBody(prof, msgs, sampleTools(), true,
                                                         withEffort(AiReasoningEffort::High));
    };

    // The user switched Off -> High while a tool turn is still open.
    const QJsonObject plain{{"role", "assistant"}, {"content", ""}, {"tool_calls", calls}};
    QJsonObject body = build({userMsg("q"), plain, toolMsg("t1", "{}")});
    QVERIFY(!body.contains(QStringLiteral("thinking")));
    QCOMPARE(blockTypes(body["messages"].toArray().at(1).toObject()["content"].toArray()), QStringList{"tool_use"});

    // A thinking block without a signature is unusable and must not be sent.
    QJsonObject unsignedMsg = plain;
    unsignedMsg.insert(QStringLiteral("_anthropic_thinking_blocks"),
                       QJsonArray{QJsonObject{{"type", "thinking"}, {"thinking", "x"}, {"signature", ""}}});
    body = build({userMsg("q"), unsignedMsg, toolMsg("t1", "{}")});
    QVERIFY(!body.contains(QStringLiteral("thinking")));
    QVERIFY(!compact(body).contains("\"thinking\""));

    // An image after the tool result still belongs to the same open tool turn.
    body = build({userMsg("q"), plain, toolMsg("t1", "{}"),
                  userMsg(QJsonArray{imagePart(QStringLiteral("data:image/png;base64,AAAA"))})});
    QVERIFY(!body.contains(QStringLiteral("thinking")));

    // A closed old turn does not prevent thinking on the new question.
    body = build({userMsg("q"), plain, toolMsg("t1", "{}"),
                  QJsonObject{{"role", "assistant"}, {"content", "done"}}, userMsg("next")});
    QVERIFY(body.contains(QStringLiteral("thinking")));

    // Private history fields never leak to OpenAI-compatible providers.
    const QJsonObject openAi = AiLlmClient::buildOpenAiChatBody(
        makeProfile(AiProviderType::OpenAI, QStringLiteral("https://api.openai.com/v1"), QStringLiteral("gpt-5")),
        {userMsg("q"), unsignedMsg, toolMsg("t1", "{}")}, sampleTools());
    QVERIFY(!compact(openAi).contains("_anthropic"));
}

void tst_AiLlmTransport::testS401ThinkingConfigMatchesClaudeGeneration()
{
    auto build = [](const char *model, AiReasoningEffort eff, double temperature = -1.0) {
        AiProviderProfile p = makeProfile(AiProviderType::AnthropicClaude, QStringLiteral("http://127.0.0.1:1"),
                                          QString::fromLatin1(model));
        p.temperature = temperature;
        return AiLlmClient::convertOpenAiToAnthropicBody(p, {userMsg("q")}, {}, true, withEffort(eff));
    };
    // Claude up to 4.5 only knows budget_tokens.
    for (const char *m : {"claude-sonnet-4-5", "claude-opus-4-20250514", "claude-haiku-4-5", "claude-3-7-sonnet-20250219"}) {
        const QJsonObject b = build(m, AiReasoningEffort::Medium);
        QCOMPARE(b["thinking"].toObject()["type"].toString(), QStringLiteral("enabled"));
        QVERIFY(b["max_tokens"].toInt() > b["thinking"].toObject()["budget_tokens"].toInt());
        QVERIFY(!b.contains("output_config"));
    }
    // 4.6 and later: adaptive thinking plus effort; budget_tokens would be rejected with HTTP 400.
    for (const char *m : {"claude-opus-4-6", "anthropic/claude-sonnet-4.6", "claude-opus-4-8", "claude-opus-5-6", "claude-fable-5"}) {
        const QJsonObject b = build(m, AiReasoningEffort::High);
        QCOMPARE(b["thinking"].toObject()["type"].toString(), QStringLiteral("adaptive"));
        QVERIFY(!b["thinking"].toObject().contains("budget_tokens"));
        QCOMPARE(b["output_config"].toObject()["effort"].toString(), QStringLiteral("high"));
    }
    // "Off" on a model whose thinking cannot be disabled becomes the lowest effort.
    const QJsonObject alwaysOn = build("claude-opus-5-6", AiReasoningEffort::Off);
    QVERIFY(!alwaysOn.contains("thinking"));
    QCOMPARE(alwaysOn["output_config"].toObject()["effort"].toString(), QStringLiteral("low"));
    QCOMPARE(build("claude-sonnet-5", AiReasoningEffort::Off)["thinking"].toObject()["type"].toString(),
             QStringLiteral("disabled"));
    // Sampling parameters are gone since 4.7.
    QVERIFY(!build("claude-opus-4-8", AiReasoningEffort::Auto, 0.2).contains("temperature"));
    QVERIFY(build("claude-sonnet-4-5", AiReasoningEffort::Auto, 0.2).contains("temperature"));
}

void tst_AiLlmTransport::testS401InterleavedBlocksKeepOriginalOrder()
{
    const QJsonObject turn{{"stop_reason", "tool_use"}, {"content", QJsonArray{
        QJsonObject{{"type", "thinking"}, {"thinking", "one"}, {"signature", "s1"}},
        QJsonObject{{"type", "text"}, {"text", "note"}},
        QJsonObject{{"type", "thinking"}, {"thinking", ""}, {"signature", "s2"}},
        QJsonObject{{"type", "tool_use"}, {"id", "t1"}, {"name", "inspect_dwg"}, {"input", QJsonObject()}}
    }}};
    const AiLlmResponse r = AiLlmClient::parseAnthropicResponse(compact(turn));
    QVERIFY(r.ok);
    const QJsonObject body = AiLlmClient::convertOpenAiToAnthropicBody(
        makeProfile(AiProviderType::AnthropicClaude, QStringLiteral("http://127.0.0.1:1"), QStringLiteral("claude-opus-4-6")),
        {userMsg("q"), r.rawAssistantMessage, toolMsg("t1", "{}")}, sampleTools(), true,
        withEffort(AiReasoningEffort::High));
    const QJsonArray blocks = body["messages"].toArray().at(1).toObject()["content"].toArray();
    QCOMPARE(blockTypes(blocks), (QStringList{"thinking", "text", "thinking", "tool_use"}));
    // An empty but signed block (display: omitted) is valid and has to be echoed.
    QCOMPARE(blocks.at(2).toObject()["signature"].toString(), QStringLiteral("s2"));
}

void tst_AiLlmTransport::testS401AnthropicBrokenResponsesFailCleanly()
{
    QVERIFY(!AiLlmClient::parseAnthropicResponse("{\"content\":[").ok);
    QVERIFY(!AiLlmClient::parseAnthropicResponse("{\"content\":[],\"stop_reason\":\"refusal\"}").ok);

    // Stream cut inside the thinking block: no signature arrived, so nothing may be replayed later.
    const AiLlmResponse cut = AiLlmClient::parseAnthropicSseStream(anthropicToolTurnSse().mid(0, 4).join());
    const QJsonArray kept = cut.rawAssistantMessage.value(QStringLiteral("_anthropic_thinking_blocks")).toArray();
    for (const QJsonValue &v : kept) {
        QVERIFY(v.toObject().value(QStringLiteral("signature")).toString().isEmpty());
    }
    QVERIFY(cut.toolCalls.isEmpty());

    const AiLlmResponse apiErr = AiLlmClient::parseAnthropicSseStream(
        sseEvent(QJsonObject{{"type", "error"}, {"error", QJsonObject{{"message", "Overloaded"}}}}));
    QVERIFY(!apiErr.ok);
    QVERIFY(apiErr.error.contains(QStringLiteral("Overloaded")));
}

// ============================================================================
// S4-02 · Provider extension fields and reasoning on tool turns
// ============================================================================

static QByteArray openAiChunk(const QJsonObject &delta, const QJsonValue &finish = QJsonValue::Null)
{
    return sseData(QJsonObject{{"choices", QJsonArray{QJsonObject{{"index", 0}, {"delta", delta}, {"finish_reason", finish}}}}});
}

static const QByteArray kDone = "data: [DONE]\n\n";
static const QString kGoogleSig = QStringLiteral("CpwBAXLI2nw/3Yb+Q==");

static AiProviderProfile staticProfile(AiProviderType type, const char *model)
{
    return makeProfile(type, QStringLiteral("http://127.0.0.1:1/v1"), QString::fromLatin1(model));
}

void tst_AiLlmTransport::testS402StreamedToolCallExtensionsEqualJsonParser()
{
    const QJsonObject google{{"google", QJsonObject{{"thought_signature", kGoogleSig}}}};
    QJsonObject c0 = toolCall("c0", "inspect_dwg", "{\"path\":\"a.dwg\"}");
    c0.insert("extra_content", google);
    c0.insert("provider_specific_fields", QJsonObject{{"a", 1}, {"nested", QJsonObject{{"x", "1"}, {"y", "2"}}}});
    QJsonObject c1 = toolCall("c1", "read_file", "{\"path\":\"b\"}");
    c1.insert("thought_signature", "sig-b");

    const AiLlmResponse json = AiLlmClient::parseOpenAiResponse(compact(QJsonObject{{"choices", QJsonArray{QJsonObject{
        {"finish_reason", "tool_calls"},
        {"message", QJsonObject{{"role", "assistant"}, {"content", ""}, {"tool_calls", QJsonArray{c0, c1}}}}}}}}));

    auto part = [](int index, QJsonObject o) { o.insert("index", index); return QJsonObject{{"tool_calls", QJsonArray{o}}}; };
    const QByteArray stream =
        openAiChunk(part(0, {{"id", "c0"}, {"type", "function"}, {"function", QJsonObject{{"name", "inspect_dwg"}, {"arguments", ""}}},
                             {"provider_specific_fields", QJsonObject{{"a", 1}, {"nested", QJsonObject{{"x", "1"}}}}}})) +
        openAiChunk(part(1, {{"id", "c1"}, {"function", QJsonObject{{"name", "read_file"}, {"arguments", "{\"path\":"}}}})) +
        openAiChunk(part(0, {{"function", QJsonObject{{"arguments", "{\"path\":\"a.dwg\"}"}}}, {"extra_content", google}})) +
        openAiChunk(part(1, {{"function", QJsonObject{{"arguments", "\"b\"}"}}}, {"thought_signature", "sig-b"}})) +
        openAiChunk(part(0, {{"extra_content", QJsonObject{{"google", QJsonObject{{"thought_signature", ""}}}}},
                             {"provider_specific_fields", QJsonObject{{"nested", QJsonObject{{"y", "2"}}}}}})) +
        openAiChunk(QJsonObject(), "tool_calls") + kDone;
    const AiLlmResponse sse = AiLlmClient::parseOpenAiSseStream(stream);

    QVERIFY(json.ok);
    QVERIFY(sse.ok);
    QCOMPARE(sse.toolCalls.size(), 2);
    QCOMPARE(sse.rawAssistantMessage["tool_calls"].toArray(), json.rawAssistantMessage["tool_calls"].toArray());
    QCOMPARE(sse.rawAssistantMessage["tool_calls"].toArray().at(0).toObject()["extra_content"].toObject(), google);
}

void tst_AiLlmTransport::testS402ParallelCallsWithRepeatedOrMissingIndexStaySeparate()
{
    auto tc = [](const char *id, const char *name, const char *args) {
        return QJsonObject{{"id", id}, {"function", QJsonObject{{"name", name}, {"arguments", args}}}};
    };
    // Gemini and Ollama mark every parallel call with index 0; some gateways send no index at all.
    for (const bool withIndex : {true, false}) {
        QByteArray stream;
        for (QJsonObject o : {tc("a", "f1", "{\"n\":1}"), tc("b", "f2", "{\"n\":2}")}) {
            if (withIndex) o.insert("index", 0);
            stream += openAiChunk(QJsonObject{{"tool_calls", QJsonArray{o}}});
        }
        const AiLlmResponse r = AiLlmClient::parseOpenAiSseStream(stream + openAiChunk({}, "tool_calls") + kDone);
        QCOMPARE(r.toolCalls.size(), 2);
        QCOMPARE(r.toolCalls.at(0).name, QStringLiteral("f1"));
        QCOMPARE(r.toolCalls.at(1).id, QStringLiteral("b"));
        QCOMPARE(r.toolCalls.at(1).arguments["n"].toInt(), 2);
        QVERIFY(!r.toolCalls.at(0).argumentsParseFailed);
    }
    // Repeating id and name on every chunk must not duplicate the name.
    QByteArray repeated;
    for (const char *piece : {"{\"n\"", ":3}"}) {
        QJsonObject o = tc("a", "f1", piece);
        o.insert("index", 0);
        repeated += openAiChunk(QJsonObject{{"tool_calls", QJsonArray{o}}});
    }
    const AiLlmResponse r = AiLlmClient::parseOpenAiSseStream(repeated + kDone);
    QCOMPARE(r.toolCalls.size(), 1);
    QCOMPARE(r.toolCalls.first().name, QStringLiteral("f1"));
    QCOMPARE(r.toolCalls.first().arguments["n"].toInt(), 3);
}

void tst_AiLlmTransport::testS402TurnReasoningIsStoredByBothParsers()
{
    const QJsonArray calls{toolCall("c0", "inspect_dwg", "{}")};
    const AiLlmResponse json = AiLlmClient::parseOpenAiResponse(compact(QJsonObject{{"choices", QJsonArray{QJsonObject{
        {"message", QJsonObject{{"content", ""}, {"reasoning_content", "Сначала слои."}, {"tool_calls", calls}}}}}}}));
    QJsonObject indexed = calls.first().toObject();
    indexed.insert("index", 0);
    const AiLlmResponse sse = AiLlmClient::parseOpenAiSseStream(
        openAiChunk({{"reasoning_content", "Сначала "}}) + openAiChunk({{"reasoning_content", "слои."}}) +
        openAiChunk({{"tool_calls", QJsonArray{indexed}}}, "tool_calls") + kDone);
    for (const AiLlmResponse &r : {json, sse}) {
        QCOMPARE(r.rawAssistantMessage["_turn_reasoning"].toString(), QStringLiteral("Сначала слои."));
        // DeepSeek needs it back as reasoning_content, also when a rendered sheet follows the tool result.
        const QJsonObject body = AiLlmClient::buildOpenAiChatBody(
            staticProfile(AiProviderType::DeepSeek, "deepseek-reasoner"),
            {userMsg("q"), r.rawAssistantMessage, toolMsg("c0", "{}"),
             userMsg(QJsonArray{imagePart(QStringLiteral("data:image/png;base64,AAAA"))})},
            sampleTools());
        QCOMPARE(body["messages"].toArray().at(1).toObject()["reasoning_content"].toString(), QStringLiteral("Сначала слои."));
    }
    // A plain answer carries no reasoning into history.
    const AiLlmResponse plain = AiLlmClient::parseOpenAiSseStream(
        openAiChunk({{"reasoning_content", "x"}}) + openAiChunk({{"content", "ok"}}, "stop") + kDone);
    QVERIFY(!plain.rawAssistantMessage.contains("_turn_reasoning"));

    // OpenRouter: reasoning_details go back unmodified instead of plain text.
    const QJsonObject encrypted{{"type", "reasoning.encrypted"}, {"id", "r1"}, {"index", 1}, {"data", "ZGF0YQ=="}};
    const AiLlmResponse routed = AiLlmClient::parseOpenAiSseStream(
        openAiChunk({{"reasoning", "ab"}, {"reasoning_details", QJsonArray{QJsonObject{{"type", "reasoning.text"}, {"index", 0}, {"text", "a"}}}}}) +
        openAiChunk({{"reasoning_details", QJsonArray{QJsonObject{{"type", "reasoning.text"}, {"index", 0}, {"text", "b"}, {"signature", "s"}}, encrypted}}}) +
        openAiChunk({{"tool_calls", QJsonArray{indexed}}}, "tool_calls") + kDone);
    const QJsonObject body = AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::OpenRouter, "anthropic/claude-sonnet-4.5"),
                                                              {userMsg("q"), routed.rawAssistantMessage, toolMsg("c0", "{}")}, {});
    const QJsonObject echoed = body["messages"].toArray().at(1).toObject();
    const QJsonArray expected{QJsonObject{{"type", "reasoning.text"}, {"index", 0}, {"text", "ab"}, {"signature", "s"}}, encrypted};
    QCOMPARE(echoed["reasoning_details"].toArray(), expected);
    QVERIFY(!echoed.contains("reasoning_content"));
}

void tst_AiLlmTransport::testS402GeminiSignatureReturnsOnSecondTurn()
{
    QJsonObject call = toolCall("function-call-1", "inspect_dwg", "{}");
    call.insert("index", 0);
    call.insert("extra_content", QJsonObject{{"google", QJsonObject{{"thought_signature", kGoogleSig}}}});
    const QList<QByteArray> events{openAiChunk({{"role", "assistant"}, {"tool_calls", QJsonArray{call}}}),
                                   openAiChunk({}, "tool_calls"), kDone};
    LoopbackProvider provider({sseReply(events, 7), sseReply({openAiChunk({{"content", "Готово"}}, "stop"), kDone})});
    const AiProviderProfile prof = makeProfile(AiProviderType::GoogleGemini, provider.url(), "gemini-3-pro-preview");
    AiLlmClient client;
    QJsonArray history{userMsg("q")};
    const AiLlmResponse first = runChat(client, prof, history, sampleTools(), withEffort(AiReasoningEffort::High, true));
    QVERIFY2(first.ok, qPrintable(first.error));
    history.append(first.rawAssistantMessage);
    history.append(toolMsg("function-call-1", "{}"));
    QVERIFY(runChat(client, prof, history, sampleTools(), withEffort(AiReasoningEffort::High, true)).ok);
    auto signatureOf = [](const QJsonObject &body) {
        return body["messages"].toArray().at(1).toObject()["tool_calls"].toArray().at(0).toObject()["extra_content"]
            .toObject()["google"].toObject()["thought_signature"].toString();
    };
    QCOMPARE(signatureOf(provider.bodies.at(1)), kGoogleSig);

    // A step produced by another model has no signature; Gemini 3 requires one for the open turn.
    const QJsonArray foreign{userMsg("q"), QJsonObject{{"role", "assistant"}, {"tool_calls", QJsonArray{toolCall("x", "inspect_dwg", "{}")}}},
                             toolMsg("x", "{}")};
    QCOMPARE(signatureOf(AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::GoogleGemini, "gemini-3-pro-preview"), foreign, {})),
             QStringLiteral("skip_thought_signature_validator"));
    QVERIFY(signatureOf(AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::GoogleGemini, "gemini-2.5-pro"), foreign, {})).isEmpty());
}

void tst_AiLlmTransport::testS402ForeignExtensionsAreRemovedForStrictProviders()
{
    QJsonObject call = toolCall("c", "inspect_dwg", "{}");
    call.insert("extra_content", QJsonObject{{"google", QJsonObject{{"thought_signature", kGoogleSig}}}});
    const QJsonArray msgs{userMsg("q"), QJsonObject{{"role", "assistant"}, {"content", ""}, {"tool_calls", QJsonArray{call}}}, toolMsg("c", "{}")};
    QVERIFY(!compact(AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::OpenAI, "gpt-5"), msgs, {})).contains("extra_content"));
    QVERIFY(!compact(AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::DeepSeek, "deepseek-chat"), msgs, {})).contains("extra_content"));
    QVERIFY(compact(AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::CustomOpenAi, "gemini-3-pro"), msgs, {})).contains("extra_content"));
}

void tst_AiLlmTransport::testS402ReasoningOffMapping()
{
    auto effort = [](AiProviderType type, const char *model) {
        const QJsonObject b = AiLlmClient::buildOpenAiChatBody(staticProfile(type, model), {userMsg("q")}, {}, false,
                                                               withEffort(AiReasoningEffort::Off));
        return b.contains("reasoning_effort") ? b["reasoning_effort"].toString() : QStringLiteral("<omitted>");
    };
    const auto openAi = AiProviderType::OpenAI;
    const auto gemini = AiProviderType::GoogleGemini;
    QCOMPARE(effort(openAi, "gpt-5.1"), QStringLiteral("none"));
    QCOMPARE(effort(openAi, "gpt-5.4-mini"), QStringLiteral("none"));
    QCOMPARE(effort(openAi, "gpt-5"), QStringLiteral("minimal"));
    QCOMPARE(effort(openAi, "gpt-5-mini-2025-08-07"), QStringLiteral("minimal"));
    QCOMPARE(effort(openAi, "o4-mini"), QStringLiteral("low"));
    QCOMPARE(effort(openAi, "o3"), QStringLiteral("low"));
    QCOMPARE(effort(openAi, "gpt-4o"), QStringLiteral("<omitted>"));
    QCOMPARE(effort(gemini, "gemini-2.5-flash"), QStringLiteral("none"));
    QCOMPARE(effort(gemini, "gemini-2.5-pro"), QStringLiteral("low"));
    QCOMPARE(effort(gemini, "gemini-3-pro-preview"), QStringLiteral("low"));
    QCOMPARE(effort(gemini, "gemini-2.0-flash"), QStringLiteral("<omitted>"));
    QCOMPARE(effort(AiProviderType::CustomOpenAi, "corp-model"), QStringLiteral("none"));
}

void tst_AiLlmTransport::testS402BrokenStreamsAreErrors()
{
    // Garbage and truncated events are skipped, a mid-stream provider error is never a finished answer.
    const QByteArray err = sseData(QJsonObject{{"error", QJsonObject{{"message", "upstream died"}}}});
    QJsonObject call = toolCall("c", "delete_file", "{\"path\":\"a");
    call.insert("index", 0);
    const AiLlmResponse r = AiLlmClient::parseOpenAiSseStream(
        "data: {oops\n\n" + openAiChunk({{"tool_calls", QJsonArray{call}}}) + err);
    QVERIFY(!r.ok);
    QVERIFY(r.error.contains("upstream died"));
    QVERIFY(r.toolCalls.isEmpty());
    QVERIFY(!AiLlmClient::parseOpenAiSseStream("data: {oops\n\n" + kDone).ok);
    QVERIFY(!AiLlmClient::parseOpenAiResponse("{\"choices\":[]}").ok);
}

QTEST_GUILESS_MAIN(tst_AiLlmTransport)
#include "tst_AiLlmTransport.moc"
