// Contract tests for the LLM transport layer (S4-01..S4-06). Fully offline: a loopback HTTP/SSE server
// on 127.0.0.1:0 plays the provider, and this very binary plays the subscription CLI.

#include "AiCliSubscriptionBackend.h"
#include "AiAgentService.h"
#include "AiLlmClient.h"
#include "AiDomainGuide.h"
#include "AiMessageDialect.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiModelTransport.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtTest>

#include <cstdio>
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

QString imageDataUrl(int w, int h, const char *format = "PNG")
{
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(Qt::darkCyan);
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, format);
    return QStringLiteral("data:image/%1;base64,%2").arg(QString::fromLatin1(format).toLower(), QString::fromLatin1(bytes.toBase64()));
}

/// Windows converts environment variables to the ANSI code page, so text travels as base64.
QString mockVariable(const char *name)
{
    return QString::fromUtf8(QByteArray::fromBase64(qgetenv(name)));
}

/// Plays a subscription CLI. The parent test selects the behaviour through AICORE_MOCK_CLI and reads what the
/// process has seen from AICORE_MOCK_LOG (one JSON object per run).
int runMockCli(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments().mid(1);
    const QString mode = qEnvironmentVariable("AICORE_MOCK_CLI");
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) return 3;
    const QString rawPrompt = QString::fromUtf8(in.readAll());
    const bool codex = args.value(0) == QLatin1String("exec");
    const bool claude = args.value(0) == QLatin1String("-p");
    const bool agy = args.contains(QLatin1String("--input-format"));
    QString prompt = rawPrompt;
    if (agy && rawPrompt.trimmed().startsWith(QLatin1Char('{'))) {
        const QJsonDocument pd = QJsonDocument::fromJson(rawPrompt.trimmed().toUtf8());
        if (pd.isObject()) {
            const QString unwrapped = pd.object().value(QStringLiteral("message")).toObject()
                                          .value(QStringLiteral("content")).toString();
            if (!unwrapped.isEmpty()) prompt = unwrapped;
        }
    }

    QStringList files;
    for (int i = 0; i + 1 < args.size(); ++i) {
        if (args.at(i) == QLatin1String("--image")) files << args.at(i + 1);
    }
    if (claude) { // absolute paths listed in the prompt
        for (const QString &line : prompt.split('\n')) {
            if (line.startsWith("- ") && line.contains("vision_turn_")) files << line.mid(2).trimmed();
        }
    } else if (!codex) { // @path references with escaped spaces
        static const QRegularExpression atRe(QStringLiteral("@((?:\\\\ |\\S)+)"));
        for (auto it = atRe.globalMatch(prompt); it.hasNext();) files << it.next().captured(1).replace("\\ ", " ");
    }
    QJsonArray seen;
    for (const QString &f : files) {
        const QImage img(f);
        seen.append(QJsonObject{{"path", QDir::fromNativeSeparators(f)}, {"width", img.width()}, {"height", img.height()},
                                {"png", QFileInfo(f).suffix() == QLatin1String("png")},
                                {"file_mode", int(QFile::permissions(f))},
                                {"dir_mode", int(QFile::permissions(QFileInfo(f).absolutePath()))}});
    }
    QFile log(mockVariable("AICORE_MOCK_LOG"));
    if (!log.open(QIODevice::Append)) return 4;
    log.write(compact(QJsonObject{{"args", QJsonArray::fromStringList(args)}, {"prompt", prompt}, {"files", seen}}) + "\n");
    log.close();

    if (mode == QLatin1String("hang")) QThread::sleep(120);
    if (mode == QLatin1String("fail") || (mode == QLatin1String("fail_resume") && args.contains("resume"))) {
        std::fputs("mock failure\n", stderr);
        return 7;
    }
    const QString answer = mode == QLatin1String("tool_call")
        ? mockVariable("AICORE_MOCK_ANSWER") : QStringLiteral("Вижу изображений: %1").arg(files.size());
    QList<QJsonObject> events;
    if (codex) {
        events << QJsonObject{{"type", "thread.started"}, {"thread_id", "thread-1"}}
               << QJsonObject{{"type", "item.completed"}, {"item", QJsonObject{{"id", "i1"}, {"type", "agent_message"}, {"text", answer}}}};
    } else if (claude) {
        events << QJsonObject{{"type", "assistant"}, {"session_id", "s-1"},
                              {"message", QJsonObject{{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", answer}}}}}}};
    } else if (agy) {
        events << QJsonObject{{"event", "init"}, {"conversation_id", "agy-conv-1"}}
               << QJsonObject{{"event", "step_update"},
                              {"step_update", QJsonObject{{"conversation_id", "agy-conv-1"}, {"step_index", 1}, {"state", "ACTIVE"}, {"step_type", "agent_response"}, {"text_delta", answer}}}}
               << QJsonObject{{"event", "result"},
                              {"result", QJsonObject{{"conversation_id", "agy-conv-1"}, {"status", "SUCCESS"}, {"response", answer}, {"usage", QJsonObject{{"input_tokens", 10}, {"output_tokens", 5}, {"cache_read_tokens", 2}, {"total_tokens", 15}}}}}};
    } else {
        events << QJsonObject{{"type", "message"}, {"role", "assistant"}, {"content", answer}, {"delta", true}};
    }
    for (const QJsonObject &e : events) {
        std::fputs((compact(e) + "\n").constData(), stdout);
    }
    return 0;
}

/// Runs the test binary itself as the CLI and collects its log.
class MockCli
{
public:
    explicit MockCli(const char *mode, const QString &answer = QString())
    {
        qputenv("AICORE_MOCK_CLI", mode);
        qputenv("AICORE_MOCK_LOG", logPath().toUtf8().toBase64());
        qputenv("AICORE_MOCK_ANSWER", answer.toUtf8().toBase64());
    }
    ~MockCli()
    {
        for (const char *v : {"AICORE_MOCK_CLI", "AICORE_MOCK_LOG", "AICORE_MOCK_ANSWER"}) qunsetenv(v);
    }
    QString logPath() const { return mDir.filePath(QStringLiteral("runs.jsonl")); }
    QList<QJsonObject> runs() const
    {
        QList<QJsonObject> out;
        QFile f(logPath());
        if (!f.open(QIODevice::ReadOnly)) return out;
        for (const QByteArray &line : f.readAll().split('\n')) {
            const QJsonDocument d = QJsonDocument::fromJson(line);
            if (d.isObject()) out.append(d.object());
        }
        return out;
    }
    static AiProviderProfile profile(AiProviderType type)
    {
        AiProviderProfile p = makeProfile(type, QCoreApplication::applicationFilePath(), QStringLiteral("auto"));
        p.supportsVision = true;
        return p;
    }

private:
    QTemporaryDir mDir;
};

QStringList visionDirs()
{
    return QDir(QDir::tempPath()).entryList({QStringLiteral("aicore_cli_vision_*")}, QDir::Dirs | QDir::NoDotAndDotDot);
}

/// A tool turn whose rendered sheet and zoomed crop arrive as images.
QJsonArray visionHistory()
{
    return {userMsg(QStringLiteral("Проверь лист")),
            QJsonObject{{"role", "assistant"}, {"content", ""}, {"tool_calls", QJsonArray{toolCall("c1", "render_dwg_preview", "{}")}}},
            toolMsg("c1", "{\"ok\":true}"),
            userMsg(QJsonArray{QJsonObject{{"type", "text"}, {"text", "Лист и увеличенный фрагмент"}},
                               imagePart(imageDataUrl(31, 17)), imagePart(imageDataUrl(12, 9, "JPEG"))})};
}

} // namespace

class tst_AiLlmTransport : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();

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

    void testS403VisionFilesReachEveryCli();
    void testS403ResumedSessionGetsOnlyNewImages();
    void testS403VisionDirIsRemovedOnAbortErrorAndDestruction();
    void testS403VisionSkipsOldBrokenAndExcessImages();
    void testS403ToolCallWithClosingTagInsideArgument();
    void testS403UnclosedAndFencedToolCalls();
    void testS403ToolCallJsonRepair();
    void testS403BrokenToolCallsAreReportedNotGuessed();
    void testS403StreamFilterFollowsJsonStrings();

    void testS404RejectedParameterIsDroppedOnceAndRemembered();
    void testS404UnrelatedBadRequestIsNotRetried();
    void testS404AnthropicFallbacks();
    void testS404RejectedThinkingSignatureIsRecovered();
    void testS404DefaultOutputLimits();
    void testS404TruncatedToolCallGetsRecoveryHint();
    void testS404TruncatedTextIsContinued();
    void testS404FailedContinuationKeepsFirstPart();
    void testIncompleteReasonOfFinishedStreams_data();
    void testIncompleteReasonOfFinishedStreams();
    void testInterruptedStreamKeepsTextButNotCutCalls();
    void testRunnerMarksIncompleteAnswer();
    void testRunnerFitsRequestToWindow();
    void testRunnerRecoversFromOverflow();
    void testRunnerCorrectsUnofferedTextCall();
    void testCompactionReadsTextOfImageMessages();
    void testLocalServerIsAskedForRealWindow();
    void testTextToolCallsOnlyWhenMeant_data();
    void testTextToolCallsOnlyWhenMeant();
    void testServerWithoutToolSupportUsesText();
    void testChatTemplateLimitsAreLearned();
    void testCapabilitiesPreferWhatTheServerSays();
    void testMessagesForStrictTemplates();

    void testS405CachedTokensInEveryDialect();
    void testS405SeveralImagesInOneToolTurn();
    void testS405IdleStreamIsClosed();
    void testS405LongThinkingIsNotCut();
    void testS405BrokenConnectionIsNotAnAnswer();
    void testS405CompletedAnswerSurvivesOpenSocket();
    void testS405TransportMetadataAndReplay();

    void testS406AnthropicAgentLoopKeepsEverySignature();
    void testS406DeepSeekReasoningOfAllTurnsReturns();
    void testS406SeveralRejectedParametersInOneDialogue();
    void testS406AbortOfHungStream();
    void testS406AbortBeforeRetryAndDestruction();
    void testS406CancelledTransportStaysSilent();
    void testS406CliDialogueWithImagesAndNestedCode();
};

void tst_AiLlmTransport::initTestCase()
{
    QStandardPaths::setTestModeEnabled(true);
}

void tst_AiLlmTransport::init()
{
    AiLlmClient::resetLearnedParameterLimits();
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
    // A plain answer keeps its reasoning too: DeepSeek with tools requires the reasoning of all turns.
    const AiLlmResponse plain = AiLlmClient::parseOpenAiSseStream(
        openAiChunk({{"reasoning_content", "x"}}) + openAiChunk({{"content", "ok"}}, "stop") + kDone);
    QCOMPARE(plain.rawAssistantMessage["_turn_reasoning"].toString(), QStringLiteral("x"));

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

// ============================================================================
// S4-03 · CLI subscriptions: images and tool calls
// ============================================================================

void tst_AiLlmTransport::testS403VisionFilesReachEveryCli()
{
    const QStringList before = visionDirs();
    for (const AiProviderType type : {AiProviderType::CodexCli, AiProviderType::ClaudeCli, AiProviderType::AntigravityCli}) {
        MockCli cli("vision");
        AiLlmClient client;
        const AiLlmResponse r = runChat(client, MockCli::profile(type), visionHistory(), sampleTools(), {});
        QVERIFY2(r.ok, qPrintable(r.error));
        QCOMPARE(r.content, QStringLiteral("Вижу изображений: 2"));

        QCOMPARE(cli.runs().size(), 1);
        const QJsonObject run = cli.runs().first();
        const QJsonArray files = run["files"].toArray();
        QCOMPARE(files.size(), 2);
        QCOMPARE(files.at(0).toObject()["width"].toInt(), 31);
        QCOMPARE(files.at(0).toObject()["height"].toInt(), 17);
        QCOMPARE(files.at(1).toObject()["width"].toInt(), 12); // JPEG arrives as PNG
        for (const QJsonValue &v : files) {
            const QJsonObject f = v.toObject();
            QVERIFY(f["png"].toBool());
            QVERIFY(!QFileInfo::exists(f["path"].toString()));
#ifdef Q_OS_UNIX
            const int foreign = QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup |
                                QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
            QCOMPARE(f["dir_mode"].toInt() & foreign, 0);
            QCOMPARE(f["file_mode"].toInt() & foreign, 0);
#endif
        }
        QVERIFY(files.at(0).toObject()["path"].toString().endsWith("/vision_turn_1_1.png"));
        QVERIFY(files.at(1).toObject()["path"].toString().endsWith("/vision_turn_1_2.png"));
        QVERIFY(!run["prompt"].toString().contains("base64"));
        QVERIFY(run["prompt"].toString().contains(QStringLiteral("[Изображение: vision_turn_1_2.png]")));
        QTRY_COMPARE(visionDirs(), before);
    }
}

void tst_AiLlmTransport::testS403ResumedSessionGetsOnlyNewImages()
{
    MockCli cli("fail_resume");
    QJsonArray history = visionHistory();
    history.append(QJsonObject{{"role", "assistant"}, {"content", "Вижу лист"}});
    const int sent = history.size();
    history.append(userMsg(QJsonArray{QJsonObject{{"type", "text"}, {"text", "А это?"}}, imagePart(imageDataUrl(5, 4))}));
    AiChatOptions opts;
    opts.cliStatefulSession = true;
    opts.cliResumeSessionId = QStringLiteral("thread-1");
    opts.cliSentMessageCount = sent;

    AiLlmClient client;
    const AiLlmResponse r = runChat(client, MockCli::profile(AiProviderType::CodexCli), history, sampleTools(), opts);
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(r.cliUsedResumeFallback);
    // The resumed attempt failed; the cold start got its own copy of the same image.
    QCOMPARE(cli.runs().size(), 2);
    for (const QJsonObject &run : cli.runs()) {
        QCOMPARE(run["files"].toArray().size(), 1);
        QCOMPARE(run["files"].toArray().at(0).toObject()["width"].toInt(), 5);
    }
    QStringList args;
    for (const QJsonValue &v : cli.runs().first()["args"].toArray()) args << v.toString();
    QCOMPARE(args.mid(0, 3), (QStringList{"exec", "resume", "--image"}));
    QVERIFY(args.at(4).startsWith("--")); // the list-valued option is closed by the next one
    QCOMPARE(args.mid(args.size() - 2), (QStringList{"thread-1", "-"}));
}

void tst_AiLlmTransport::testS403VisionDirIsRemovedOnAbortErrorAndDestruction()
{
    const QStringList before = visionDirs();
    const AiProviderProfile prof = MockCli::profile(AiProviderType::ClaudeCli);
    {
        MockCli cli("fail");
        AiLlmClient client;
        QVERIFY(!runChat(client, prof, visionHistory(), {}, {}).ok);
        QCOMPARE(cli.runs().first()["files"].toArray().size(), 2);
        QTRY_COMPARE(visionDirs(), before);
    }
    {
        MockCli cli("hang");
        AiLlmClient client;
        client.sendChat(prof, visionHistory(), {}, {});
        QTRY_COMPARE_WITH_TIMEOUT(cli.runs().size(), 1, 10000);
        QCOMPARE(visionDirs().size(), before.size() + 1);
        client.abort();
        QTRY_COMPARE(visionDirs(), before);
    }
    {
        MockCli cli("hang");
        auto client = std::make_unique<AiLlmClient>();
        client->sendChat(prof, visionHistory(), {}, {});
        QTRY_COMPARE_WITH_TIMEOUT(cli.runs().size(), 1, 10000);
        client.reset();
        QTRY_COMPARE(visionDirs(), before);
    }
}

void tst_AiLlmTransport::testS403VisionSkipsOldBrokenAndExcessImages()
{
    using Cli = AiCliSubscriptionBackend;
    // Images of a finished turn are not sent again.
    QJsonArray old = visionHistory();
    old.append(QJsonObject{{"role", "assistant"}, {"content", "ok"}});
    old.append(userMsg("next"));
    QVERIFY(Cli::materializeVisionImages(AiProviderType::ClaudeCli, old, true).isEmpty());
    QCOMPARE(Cli::materializeVisionImages(AiProviderType::ClaudeCli, old, false).paths.size(), 2);

    // Unusable images leave a marker and do not shift the others.
    const QJsonArray mixed{userMsg(QJsonArray{imagePart("data:image/png;base64,@@@"), imagePart("https://example.invalid/a.png"),
                                              imagePart("data:image/png;base64,AAAA"), imagePart(imageDataUrl(3, 3))})};
    const Cli::VisionFiles files = Cli::materializeVisionImages(AiProviderType::ClaudeCli, mixed, true);
    QCOMPARE(files.paths.size(), 1);
    QCOMPARE(files.pathsByMessage.value(0).size(), 4);
    const QString prompt = Cli::buildPromptForCli(mixed, {}, false, files);
    QCOMPARE(prompt.count(QStringLiteral("[Изображение опущено")), 3);
    QVERIFY(prompt.contains(QStringLiteral("[Изображение: vision_turn_1_4.png]")));

    QJsonArray many;
    for (int i = 1; i <= Cli::kMaxVisionFiles + 2; ++i) many.append(imagePart(imageDataUrl(i, 1)));
    const Cli::VisionFiles capped = Cli::materializeVisionImages(AiProviderType::CodexCli, {userMsg(many)}, true);
    QCOMPARE(capped.paths.size(), Cli::kMaxVisionFiles);
    QCOMPARE(QImage(capped.paths.last()).width(), Cli::kMaxVisionFiles + 2);

    // A text-only profile writes nothing.
    MockCli cli("vision");
    AiProviderProfile textOnly = MockCli::profile(AiProviderType::ClaudeCli);
    textOnly.supportsVision = false;
    AiLlmClient client;
    QVERIFY(runChat(client, textOnly, visionHistory(), {}, {}).ok);
    QVERIFY(!compact(cli.runs().first()).contains("vision_turn_"));
    QVERIFY(AiLlmClient::guessModelSupportsVision("auto", AiProviderType::ClaudeCli));
    QVERIFY(!AiLlmClient::guessModelSupportsVision("gpt-5.3-codex-spark", AiProviderType::CodexCli));
}

void tst_AiLlmTransport::testS403ToolCallWithClosingTagInsideArgument()
{
    const QString code = QStringLiteral("doc = \"</tool_call>\"\nif (a < b) { print(\"<tool_call>{}\") }\n```json\n{\"x\": 1}\n```");
    const QJsonObject call{{"name", "cad_script"}, {"arguments", QJsonObject{{"code", code}, {"dry_run", true}}}};
    const QString text = QStringLiteral("Запускаю.\n<tool_call>%1</tool_call>\n<tool_call>{\"name\":\"b\",\"arguments\":{}}</tool_call>")
                             .arg(QString::fromUtf8(compact(call)));
    QString clean;
    const QList<AiToolCall> calls = AiCliSubscriptionBackend::extractToolCallsFromText(text, &clean);
    QCOMPARE(calls.size(), 2);
    QCOMPARE(calls.at(0).arguments["code"].toString(), code);
    QVERIFY(!calls.at(0).argumentsParseFailed);
    QCOMPARE(calls.at(1).name, QStringLiteral("b"));
    QCOMPARE(clean, QStringLiteral("Запускаю."));

    // The same answer through the real process pipeline.
    MockCli cli("tool_call", text);
    AiLlmClient client;
    const AiLlmResponse r = runChat(client, MockCli::profile(AiProviderType::CodexCli), {userMsg("q")}, sampleTools(), {});
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.toolCalls.size(), 2);
    QCOMPARE(r.toolCalls.at(0).arguments["code"].toString(), code);
}

void tst_AiLlmTransport::testS403UnclosedAndFencedToolCalls()
{
    auto extract = [](const char *text, QString *clean = nullptr) {
        return AiCliSubscriptionBackend::extractToolCallsFromText(QString::fromUtf8(text), clean);
    };
    QString clean;
    // No closing tag; no closing tag and one brace missing; code fence inside the tag.
    for (const char *t : {"Ок <tool_call>{\"name\":\"f\",\"arguments\":{\"a\":1}}",
                          "Ок <tool_call>{\"name\":\"f\",\"arguments\":{\"a\":1}",
                          "Ок <tool_call>\n```json\n{\"name\":\"f\",\"arguments\":{\"a\":1}}\n```\n</tool_call>",
                          "Ок\n```tool_call\n{\"name\":\"f\",\"arguments\":{\"a\":1}}\n```",
                          "Ок\n```json\n{\"name\": \"f\", \"arguments\": {\"a\": 1}}\n```"}) {
        const QList<AiToolCall> calls = extract(t, &clean);
        QVERIFY2(calls.size() == 1, t);
        QCOMPARE(calls.first().name, QStringLiteral("f"));
        QVERIFY2(!calls.first().argumentsParseFailed, t);
        QCOMPARE(calls.first().arguments["a"].toInt(), 1);
        QCOMPARE(clean, QStringLiteral("Ок"));
    }
    // An unclosed call before a complete one.
    QCOMPARE(extract("<tool_call>{\"name\":\"a\",\"arguments\":{}}\n<tool_call>{\"name\":\"b\",\"arguments\":{}}</tool_call>").size(), 2);
    // Ordinary json examples and a tag mentioned in prose stay text.
    for (const char *t : {"```json\n{\"name\": \"Стена\", \"height\": 3000}\n```",
                          "```json\n{\"name\": \"x\", \"arguments\": {}, \"note\": 1}\n```",
                          "Я использую тег <tool_call> для вызовов."}) {
        QVERIFY2(extract(t, &clean).isEmpty(), t);
        QCOMPARE(clean, QString::fromUtf8(t));
    }
}

void tst_AiLlmTransport::testS403ToolCallJsonRepair()
{
    const QString text = QString::fromUtf8(
        "<tool_call>{\"name\":\"write\",\"arguments\":{\"code\":\"a = 1,\n\tb = [1, 2,]\",\"path\":\"D:\\Проекты\\АР.dwg\",\"n\":[1,2,],},}</tool_call>");
    const QList<AiToolCall> calls = AiCliSubscriptionBackend::extractToolCallsFromText(text);
    QCOMPARE(calls.size(), 1);
    QVERIFY(!calls.first().argumentsParseFailed);
    // The string content is untouched, including the comma that looks like a trailing one.
    QCOMPARE(calls.first().arguments["code"].toString(), QStringLiteral("a = 1,\n\tb = [1, 2,]"));
    QCOMPARE(calls.first().arguments["path"].toString(), QStringLiteral("D:\\Проекты\\АР.dwg"));
    QCOMPARE(calls.first().arguments["n"].toArray().size(), 2);

    // HTTP providers share the repair.
    const AiLlmResponse http = AiLlmClient::parseOpenAiResponse(compact(QJsonObject{{"choices", QJsonArray{QJsonObject{
        {"message", QJsonObject{{"tool_calls", QJsonArray{toolCall("c", "f", "{\"code\":\"x\ny\",}")}}}}}}}}));
    QCOMPARE(http.toolCalls.first().arguments["code"].toString(), QStringLiteral("x\ny"));
}

void tst_AiLlmTransport::testS403BrokenToolCallsAreReportedNotGuessed()
{
    // Cut inside a string or a nested object; arguments lost by a premature brace; no JSON at all.
    for (const char *t : {"<tool_call>{\"name\":\"f\",\"arguments\":{\"code\":\"line 1",
                          "<tool_call>{\"name\":\"f\",\"arguments\":{\"a\":{\"b\":1}",
                          "<tool_call>{\"name\":\"f\"},\"arguments\":{\"a\":1}}</tool_call>",
                          "```tool_call\n{\"name\":\"f\",\"arguments\":{\"code\":\"x\n```"}) {
        const QList<AiToolCall> calls = AiCliSubscriptionBackend::extractToolCallsFromText(QString::fromUtf8(t));
        QVERIFY2(calls.size() == 1, t);
        QCOMPARE(calls.first().name, QStringLiteral("f"));
        QVERIFY2(calls.first().argumentsParseFailed, t);
        QVERIFY(calls.first().arguments.isEmpty());
        QVERIFY(!calls.first().rawArgumentsSnippet.isEmpty());
    }
    const QList<AiToolCall> none = AiCliSubscriptionBackend::extractToolCallsFromText("<tool_call>oops</tool_call>");
    QCOMPARE(none.size(), 1);
    QCOMPARE(none.first().name, QStringLiteral("invalid_tool_call"));
}

void tst_AiLlmTransport::testS403StreamFilterFollowsJsonStrings()
{
    const QString text = QString::fromUtf8(
        "До <tool_call>{\"name\":\"f\",\"arguments\":{\"code\":\"\\\"</tool_call> секрет\"}}</tool_call> между "
        "```tool_call\n{\"name\":\"g\",\"arguments\":{\"s\":\"```\"}}\n``` тег <tool_call> в тексте");
    for (const int step : {1, 3, 1000}) {
        AiCliSubscriptionBackend::StreamAccumulator acc;
        acc.suppressToolCallStream = true;
        QString shown;
        for (int i = 0; i < text.size(); i += step) {
            shown += acc.feedStdoutLine(compact(QJsonObject{{"type", "message"}, {"role", "assistant"}, {"delta", true},
                                                            {"content", text.mid(i, step)}})).textDelta;
        }
        QCOMPARE(shown, QStringLiteral("До  между  тег <tool_call> в тексте"));
        QCOMPARE(acc.finalizeResponse(0, QString(), QStringLiteral("cli")).toolCalls.size(), 2);
    }
}

// ============================================================================
// S4-04 · Rejected parameters and truncated answers
// ============================================================================

static Reply badRequest(const char *message, int status = 400)
{
    return jsonReply(QJsonObject{{"error", QJsonObject{{"message", QString::fromUtf8(message)}, {"type", "invalid_request_error"}}}}, status);
}

static Reply openAiText(const char *text, const char *finish = "stop")
{
    return jsonReply(QJsonObject{
        {"choices", QJsonArray{QJsonObject{{"finish_reason", finish},
                                           {"message", QJsonObject{{"role", "assistant"}, {"content", QString::fromUtf8(text)}}}}}},
        {"usage", QJsonObject{{"prompt_tokens", 100}, {"completion_tokens", 7}, {"total_tokens", 107}}}});
}

void tst_AiLlmTransport::testS404RejectedParameterIsDroppedOnceAndRemembered()
{
    struct Case { const char *error; const char *param; const char *id; int status; };
    for (const Case &c : {Case{"Unsupported parameter: 'reasoning_effort' is not supported with this model.", "reasoning_effort", "reasoning", 400},
                          Case{"Unsupported value: 'temperature' does not support 0.2 with this model.", "temperature", "temperature", 400},
                          Case{"[{'type': 'extra_forbidden', 'loc': ('body', 'stream_options')}]", "stream_options", "stream_options", 422}}) {
        AiLlmClient::resetLearnedParameterLimits();
        const QList<QByteArray> ok{openAiChunk({{"content", "ok"}}, "stop"), kDone};
        LoopbackProvider provider({badRequest(c.error, c.status), sseReply(ok), sseReply(ok)});
        AiProviderProfile prof = makeProfile(AiProviderType::OpenAI, provider.url(), "corp-model");
        prof.temperature = 0.2;
        AiLlmClient client;
        QSignalSpy retries(&client, &AiLlmClient::retryScheduled);
        const AiChatOptions opts = withEffort(AiReasoningEffort::High, true);

        const AiLlmResponse first = runChat(client, prof, {userMsg("q")}, sampleTools(), opts);
        QVERIFY2(first.ok, qPrintable(first.error));
        QCOMPARE(first.content, QStringLiteral("ok"));
        QCOMPARE(provider.bodies.size(), 2);
        QVERIFY2(provider.bodies.at(0).contains(QLatin1String(c.param)), c.param);
        // Nothing but the rejected parameter differs.
        QJsonObject expected = provider.bodies.at(0);
        expected.remove(QLatin1String(c.param));
        QCOMPARE(provider.bodies.at(1), expected);
        QVERIFY(first.transport.capabilityFallbackUsed);
        QCOMPARE(first.transport.httpAttempts, 2);
        QCOMPARE(first.transport.adaptedParameters, QStringList{QString::fromLatin1(c.id)});
        QCOMPARE(retries.count(), 0);
        QCOMPARE(AiLlmClient::learnedParameterLimits(prof), QStringList{QString::fromLatin1(c.id)});

        // The next request, even from another client, is right from the start.
        AiLlmClient other;
        const AiLlmResponse second = runChat(other, prof, {userMsg("q2")}, sampleTools(), opts);
        QVERIFY(second.ok);
        QCOMPARE(provider.bodies.size(), 3);
        QVERIFY(!provider.bodies.at(2).contains(QLatin1String(c.param)));
        QVERIFY(!second.transport.capabilityFallbackUsed);
        QCOMPARE(second.transport.adaptedParameters, QStringList{QString::fromLatin1(c.id)});

        AiProviderProfile otherModel = prof;
        otherModel.model = QStringLiteral("other");
        QVERIFY(AiLlmClient::learnedParameterLimits(otherModel).isEmpty());
    }
}

void tst_AiLlmTransport::testS404UnrelatedBadRequestIsNotRetried()
{
    for (const char *error : {"Invalid schema for function 'inspect_dwg'",
                              "This model's maximum context length is 8192 tokens, reasoning_effort high, you requested 9000 tokens"}) {
        LoopbackProvider provider({badRequest(error), openAiText("must not be asked")});
        AiLlmClient client;
        const AiProviderProfile prof = makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5");
        const AiLlmResponse r = runChat(client, prof, {userMsg("q")}, {}, withEffort(AiReasoningEffort::High));
        QVERIFY(!r.ok);
        QVERIFY(r.error.contains(QString::fromUtf8(error).left(30)));
        QCOMPARE(provider.bodies.size(), 1);
    }
    // The server keeps refusing: one repeat, no loop, nothing is learned.
    const char *refusal = "Unknown parameter: 'reasoning_effort'";
    LoopbackProvider provider({badRequest(refusal), badRequest(refusal), badRequest(refusal)});
    AiLlmClient client;
    const AiProviderProfile prof = makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5");
    QVERIFY(!runChat(client, prof, {userMsg("q")}, {}, withEffort(AiReasoningEffort::High)).ok);
    QCOMPARE(provider.bodies.size(), 2);
    QVERIFY(AiLlmClient::learnedParameterLimits(prof).isEmpty());

    QVERIFY(AiLlmClient::isUnsupportedReasoningError("HTTP 400: `thinking` is not supported"));
    QVERIFY(!AiLlmClient::isUnsupportedReasoningError("HTTP 400: Invalid `signature` in `thinking` block"));
}

void tst_AiLlmTransport::testS404AnthropicFallbacks()
{
    // A proxy alias hides the generation: budget_tokens is refused, then the output limit.
    LoopbackProvider provider({
        badRequest("\"thinking.type.enabled\" is not supported for this model. Use \"thinking.type.adaptive\" and \"output_config.effort\"."),
        badRequest("max_tokens: 18192 > 16000, which is the maximum allowed number of output tokens for corp-claude"),
        jsonReply(anthropicFinal()), jsonReply(anthropicFinal())});
    const AiProviderProfile prof = makeProfile(AiProviderType::AnthropicClaude, provider.url(), "corp-claude");
    AiLlmClient client;
    const AiLlmResponse r = runChat(client, prof, {userMsg("q")}, {}, withEffort(AiReasoningEffort::High));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(provider.bodies.at(0)["thinking"].toObject()["type"].toString(), QStringLiteral("enabled"));
    QCOMPARE(provider.bodies.at(1)["thinking"].toObject()["type"].toString(), QStringLiteral("adaptive"));
    QCOMPARE(provider.bodies.at(1)["output_config"].toObject()["effort"].toString(), QStringLiteral("high"));
    QCOMPARE(provider.bodies.at(2)["max_tokens"].toInt(), 16000);
    QVERIFY(runChat(client, prof, {userMsg("q")}, {}, withEffort(AiReasoningEffort::High)).ok);
    QCOMPARE(provider.bodies.at(3), provider.bodies.at(2));

    // Prompt caching is refused by some gateways; a tool argument named cache_control is not a parameter.
    LoopbackProvider gateway({badRequest("system.0.cache_control: Extra inputs are not permitted"), jsonReply(anthropicFinal())});
    AiProviderProfile old = makeProfile(AiProviderType::AnthropicClaude, gateway.url(), "claude-sonnet-4-5");
    QJsonArray tools = sampleTools();
    QJsonObject tool = tools.at(0).toObject();
    QJsonObject fn = tool["function"].toObject();
    fn["parameters"] = QJsonObject{{"type", "object"}, {"properties", QJsonObject{{"cache_control", QJsonObject{{"type", "string"}}}}}};
    tool["function"] = fn;
    tools[0] = tool;
    QVERIFY(runChat(client, old, {QJsonObject{{"role", "system"}, {"content", QString(1200, 'x')}}, userMsg("q")}, tools, {}).ok);
    QCOMPARE(compact(gateway.bodies.at(0)).count("\"ephemeral\""), 2);
    QCOMPARE(compact(gateway.bodies.at(1)).count("\"ephemeral\""), 0);
    QVERIFY(gateway.bodies.at(1)["tools"].toArray().at(0).toObject()["input_schema"].toObject()["properties"].toObject().contains("cache_control"));
}

void tst_AiLlmTransport::testS404RejectedThinkingSignatureIsRecovered()
{
    LoopbackProvider provider({
        badRequest("messages.1.content.0: Invalid `signature` in `thinking` block. The block is bound to a different conversation."),
        jsonReply(anthropicFinal()), jsonReply(anthropicFinal())});
    const AiProviderProfile prof = makeProfile(AiProviderType::AnthropicClaude, provider.url(), "claude-opus-5-5");
    const AiLlmResponse turn = AiLlmClient::parseAnthropicResponse(compact(anthropicToolTurn()));
    QJsonArray history{userMsg("edited question"), turn.rawAssistantMessage, toolMsg("toolu_1", "{}")};
    AiLlmClient client;
    const AiLlmResponse r = runChat(client, prof, history, sampleTools(), withEffort(AiReasoningEffort::High));
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY(compact(provider.bodies.at(0)).contains(kSigA.toUtf8().left(20)));
    QVERIFY(!compact(provider.bodies.at(1)).contains("redacted_thinking"));
    QCOMPARE(provider.bodies.at(1)["thinking"].toObject()["type"].toString(), QStringLiteral("adaptive"));
    // It is a property of these blocks, not of the model. The refused blocks are not sent again.
    QVERIFY(AiLlmClient::learnedParameterLimits(prof).isEmpty());
    history.append(QJsonObject{{"role", "assistant"}, {"content", "ok"}});
    history.append(userMsg("next"));
    QVERIFY(runChat(client, prof, history, sampleTools(), withEffort(AiReasoningEffort::High)).ok);
    QCOMPARE(provider.bodies.size(), 3);
    QVERIFY(!compact(provider.bodies.at(2)).contains("redacted_thinking"));
}

void tst_AiLlmTransport::testS404DefaultOutputLimits()
{
    auto maxTokens = [](const char *model, int userLimit = 0) {
        AiProviderProfile p = staticProfile(AiProviderType::AnthropicClaude, model);
        p.maxOutputTokens = userLimit;
        return AiLlmClient::convertOpenAiToAnthropicBody(p, {userMsg("q")}, {})["max_tokens"].toInt();
    };
    QCOMPARE(maxTokens("claude-sonnet-4-5"), 8192);
    QCOMPARE(maxTokens("corp-claude"), 8192);
    QCOMPARE(maxTokens("claude-opus-4-8"), 8192);
    QCOMPARE(maxTokens("claude-3-haiku-20240307"), 4096);
    QCOMPARE(maxTokens("claude-sonnet-4-5", 3000), 3000);
}

void tst_AiLlmTransport::testS404TruncatedToolCallGetsRecoveryHint()
{
    const QString cut = QStringLiteral("{\"path\":\"a.dwg\",\"code\":\"for i in range(");
    QJsonObject call = toolCall("c", "cad_script", cut);
    call.insert("index", 0);
    const AiLlmResponse openAi = AiLlmClient::parseOpenAiSseStream(
        openAiChunk({{"tool_calls", QJsonArray{call}}}) + openAiChunk({}, "length") + kDone);
    // The non-streamed Anthropic API returns the part that has arrived as a valid object.
    const AiLlmResponse claude = AiLlmClient::parseAnthropicResponse(compact(QJsonObject{
        {"stop_reason", "max_tokens"}, {"content", QJsonArray{QJsonObject{{"type", "tool_use"}, {"id", "t"}, {"name", "cad_script"},
                                                                       {"input", QJsonObject{{"path", "a.dwg"}}}}}}}));
    for (const AiLlmResponse &r : {openAi, claude}) {
        QVERIFY(r.ok);
        QVERIFY(r.truncatedByMaxTokens);
        QCOMPARE(r.toolCalls.size(), 1);
        const AiToolCall &tc = r.toolCalls.first();
        QVERIFY(tc.truncatedByMaxTokens);
        QVERIFY(tc.argumentsParseFailed);
        QVERIFY(tc.arguments.isEmpty());
        QVERIFY(tc.recoveryHint.contains("delegate_engineering_task"));
        // The runner forwards 240 characters, the UI and the evaluator 140.
        for (const char *word : {"max_tokens", "2 вызова", "cad_script", "delegate_engineering_task"}) {
            QVERIFY2(tc.rawArgumentsSnippet.left(140).contains(QString::fromUtf8(word)), word);
        }
        QVERIFY(tc.rawArgumentsSnippet.contains("a.dwg"));
    }
    // A complete call is executed even if the text after it was cut; ordinary broken JSON has no such mark.
    call = toolCall("c", "f", "{\"a\":1}");
    call.insert("index", 0);
    const AiLlmResponse whole = AiLlmClient::parseOpenAiSseStream(openAiChunk({{"tool_calls", QJsonArray{call}}}, "length") + kDone);
    QVERIFY(whole.truncatedByMaxTokens);
    QVERIFY(!whole.toolCalls.first().argumentsParseFailed);
    call = toolCall("c", "f", "{\"a\":");
    call.insert("index", 0);
    const AiLlmResponse broken = AiLlmClient::parseOpenAiSseStream(openAiChunk({{"tool_calls", QJsonArray{call}}}, "tool_calls") + kDone);
    QVERIFY(broken.toolCalls.first().argumentsParseFailed);
    QVERIFY(!broken.toolCalls.first().truncatedByMaxTokens);
}

void tst_AiLlmTransport::testS404TruncatedTextIsContinued()
{
    LoopbackProvider provider({
        sseReply({openAiChunk({{"content", "Раздел 1. Перечень помещений и их пло"}}, "length"), kDone}, 5),
        // The model repeats the end of the first part before going on.
        sseReply({openAiChunk({{"content", "Перечень помещений и их площади:"}}), openAiChunk({{"content", " 12 "}}, "length"), kDone}),
        sseReply({openAiChunk({{"content", "м²."}}, "stop"), kDone})});
    const AiProviderProfile prof = makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5");
    AiLlmClient client;
    QSignalSpy finished(&client, &AiLlmClient::chatFinished);
    const AiLlmResponse r = runChat(client, prof, {userMsg("q")}, {}, withEffort(AiReasoningEffort::Auto, true));
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.content, QStringLiteral("Раздел 1. Перечень помещений и их площади: 12 м²."));
    QCOMPARE(r.rawAssistantMessage["content"].toString(), r.content);
    QVERIFY(!r.truncatedByMaxTokens);
    QCOMPARE(r.transport.continuationCount, 2);
    QCOMPARE(r.transport.httpAttempts, 3);
    QCOMPARE(finished.count(), 1);
    const QJsonArray lastMessages = provider.bodies.at(2)["messages"].toArray();
    QCOMPARE(lastMessages.size(), 3); // question, everything collected so far, request to go on
    QCOMPARE(lastMessages.at(1).toObject()["content"].toString(), QStringLiteral("Раздел 1. Перечень помещений и их площади: 12 "));

    // A limit chosen by the user is respected.
    LoopbackProvider limited({openAiText("коротко", "length"), openAiText("лишнее")});
    AiProviderProfile capped = makeProfile(AiProviderType::OpenAI, limited.url(), "gpt-5");
    capped.maxOutputTokens = 50;
    const AiLlmResponse cut = runChat(client, capped, {userMsg("q")}, {}, {});
    QCOMPARE(cut.content, QStringLiteral("коротко"));
    QVERIFY(cut.truncatedByMaxTokens);
    QCOMPARE(limited.bodies.size(), 1);
}

void tst_AiLlmTransport::testIncompleteReasonOfFinishedStreams_data()
{
    QTest::addColumn<QString>("finish");
    QTest::addColumn<QString>("expected");
    // Words for a normal end differ between servers and must not mark a good answer as partial.
    for (const char *normal : {"stop", "STOP", "end_turn", "eos_token", "eos", "tool_calls", "natural_end", "eot_id"}) {
        QTest::newRow(normal) << QString::fromLatin1(normal) << QString();
    }
    QTest::newRow("openai limit") << "length" << "max_tokens";
    QTest::newRow("mistral window") << "model_length" << "context_window";
    QTest::newRow("filter") << "content_filter" << "content_filter";
    QTest::newRow("gigachat filter") << "blacklist" << "content_filter";
    QTest::newRow("deepseek overload") << "insufficient_system_resource" << "interrupted";
    QTest::newRow("unknown limit") << "token_limit_reached" << "token_limit_reached";
}

void tst_AiLlmTransport::testIncompleteReasonOfFinishedStreams()
{
    QFETCH(QString, finish);
    QFETCH(QString, expected);
    const AiLlmResponse r = AiLlmClient::parseOpenAiSseStream(
        openAiChunk({{"content", "Ответ."}}) + openAiChunk({}, finish) + kDone);
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.content, QStringLiteral("Ответ."));
    QCOMPARE(r.incompleteReason, expected);
    QCOMPARE(r.transport.finishReason, finish);
    QCOMPARE(AiLlmClient::incompleteAnswerNote(r.incompleteReason).isEmpty(), expected.isEmpty());
}

void tst_AiLlmTransport::testInterruptedStreamKeepsTextButNotCutCalls()
{
    const AiLlmResponse text = AiLlmClient::parseOpenAiSseStream(openAiChunk({{"content", "Начало"}}));
    QVERIFY(text.ok);
    QCOMPARE(text.incompleteReason, QStringLiteral("stream_interrupted"));
    // Some gateways send only [DONE] and never a reason.
    QVERIFY(AiLlmClient::parseOpenAiSseStream(openAiChunk({{"content", "Всё"}}) + kDone).incompleteReason.isEmpty());

    QJsonObject call = toolCall("c", "cad_script", "{\"path\":\"a.dw");
    call.insert("index", 0);
    QVERIFY(!AiLlmClient::parseOpenAiSseStream(openAiChunk({{"tool_calls", QJsonArray{call}}})).ok);

    const AiLlmResponse failed = AiLlmClient::parseOpenAiSseStream(
        openAiChunk({{"content", "Начало"}}) + "data: {\"error\":\"CUDA out of memory\"}\n\n" + kDone);
    QVERIFY(!failed.ok);
    QVERIFY(failed.error.contains("CUDA out of memory"));

    // Thoughts cut by the limit are not an answer; a finished answer sent in the wrong field still is.
    const QJsonObject thoughts{{"reasoning_content", "Пусть x = 5, тогда"}};
    const AiLlmResponse cut = AiLlmClient::parseOpenAiSseStream(openAiChunk(thoughts) + openAiChunk({}, "length") + kDone);
    QVERIFY(!cut.ok);
    QVERIFY(cut.content.isEmpty());
    QCOMPARE(AiLlmClient::parseOpenAiSseStream(openAiChunk(thoughts) + openAiChunk({}, "stop") + kDone).content,
             QStringLiteral("Пусть x = 5, тогда"));

    AiCliSubscriptionBackend::StreamAccumulator cli;
    cli.feedStdoutLine("{\"type\":\"stream_event\",\"event\":{\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"Начало\"}}}\n");
    QVERIFY(cli.finalizeResponse(0, QString(), QString()).incompleteReason.isEmpty());
    QCOMPARE(cli.finalizeResponse(1, QStringLiteral("connection lost"), QString()).incompleteReason, QStringLiteral("interrupted"));
}

void tst_AiLlmTransport::testRunnerMarksIncompleteAnswer()
{
    AiRecordedTurn turn;
    turn.responseId = QStringLiteral("r1");
    turn.response.ok = true;
    turn.response.content = QStringLiteral("Начало отчёта");
    turn.response.incompleteReason = QStringLiteral("content_filter");
    AiRecordedTurn loaded;
    QVERIFY(AiRecordedTurn::fromJson(turn.toJson(), loaded));

    AiAgentService service;
    AiAgentRunnerConfig cfg;
    AiAgentRunnerDeps deps;
    deps.toolService = &service;
    deps.transport = std::make_shared<AiRecordedLlmTransport>(QList<AiRecordedTurn>{loaded});
    AiAgentRunner runner(AiRunContext::create(QStringLiteral("interactive_chat"),
                                              AiToolExecutionContext::makeTrustedProgrammatic()), cfg, deps);
    runner.start(runner.stateVersion(), QStringLiteral("Составь отчёт"));
    QCOMPARE(runner.state(), AiAgentRunState::Completed);
    QCOMPARE(runner.deliveryStatus(), AiRunDeliveryStatus::PartialResult);
    QVERIFY(runner.finalAnswer().startsWith(QStringLiteral("Начало отчёта")));
    QVERIFY(runner.finalAnswer().contains(AiLlmClient::incompleteAnswerNote(QStringLiteral("content_filter"))));
    // The note is for the reader; the model must not see it as its own words.
    QCOMPARE(runner.messages().last().toObject()["content"].toString(), QStringLiteral("Начало отчёта"));
}

// Answers from a function and keeps what the runner has sent.
class ScriptedTransport final : public IAiModelTransport
{
public:
    explicit ScriptedTransport(std::function<AiLlmResponse(int)> answer) : mAnswer(std::move(answer)) {}
    bool isOffline() const override { return true; }
    void sendRequest(const AiModelRequest &req, StreamTextFn, FinishedFn onFinished) override
    {
        requests.append(req);
        onFinished(QStringLiteral("r%1").arg(requests.size()), mAnswer(int(requests.size()) - 1));
    }
    void cancel() override {}
    QList<AiModelRequest> requests;

private:
    std::function<AiLlmResponse(int)> mAnswer;
};

static AiLlmResponse textAnswer(const QString &text)
{
    AiLlmResponse r;
    r.ok = true;
    r.content = text;
    r.rawAssistantMessage = QJsonObject{{"role", "assistant"}, {"content", text}};
    return r;
}

static AiLlmResponse failedAnswer(const QString &error)
{
    AiLlmResponse r;
    r.error = error;
    return r;
}

struct RunnerCase {
    std::shared_ptr<ScriptedTransport> transport;
    AiAgentService service;
    std::unique_ptr<AiAgentRunner> runner;
    QStringList notices;

    RunnerCase(int window, std::function<AiLlmResponse(int)> answer, const char *model, const QJsonArray &history = {},
               const QString &prompt = QString())
        : transport(std::make_shared<ScriptedTransport>(std::move(answer)))
    {
        AiAgentRunnerConfig cfg;
        cfg.profile = makeProfile(AiProviderType::LmStudioOrVllm, QStringLiteral("http://127.0.0.1:1/v1"), QString::fromLatin1(model));
        cfg.profile.contextWindowTokens = window;
        cfg.contextWindowTokens = window;
        cfg.toolScope = AiToolScope::All;
        AiSystemPromptOptions opts;
        opts.supportsVision = cfg.profile.supportsVision;
        cfg.systemPrompt = prompt.isEmpty() ? AiDomainGuide::assembleSystemPrompt(opts) : prompt;
        cfg.initialMessages = history;
        AiAgentRunnerDeps deps;
        deps.toolService = &service;
        deps.transport = transport;
        runner = std::make_unique<AiAgentRunner>(AiRunContext::create(QStringLiteral("interactive_chat"),
                                                                      AiToolExecutionContext::makeTrustedProgrammatic()), cfg, deps);
        runner->addObserver(transport, [this](const AiAgentEvent &ev) {
            if (ev.kind == QLatin1String("model_capability_notice")) notices.append(ev.payload.value("id").toString());
        });
        runner->start(runner->stateVersion(), QStringLiteral("Проверь план первого этажа"));
    }
    static int bytes(const AiModelRequest &r)
    {
        return int(QJsonDocument(r.messages).toJson(QJsonDocument::Compact).size() + QJsonDocument(r.tools).toJson(QJsonDocument::Compact).size());
    }
};

void tst_AiLlmTransport::testRunnerFitsRequestToWindow()
{
    const auto done = [](int) { return textAnswer(QStringLiteral("Готово")); };
    RunnerCase large(200000, done, "fit-large");
    QCOMPARE(large.runner->state(), AiAgentRunState::Completed);
    QVERIFY(large.notices.isEmpty());

    RunnerCase tight(16384, done, "fit-small");
    QCOMPARE(tight.runner->state(), AiAgentRunState::Completed);
    QCOMPARE(tight.transport->requests.size(), 1);
    const AiModelRequest sent = tight.transport->requests.first();
    QVERIFY(tight.notices.contains(QStringLiteral("economy_form")));
    QVERIFY(!sent.tools.isEmpty());
    QVERIFY(sent.tools.size() < large.transport->requests.first().tools.size());
    // Cyrillic text takes at least two bytes a letter and about three bytes a token, schemas about four.
    QVERIFY2(RunnerCase::bytes(sent) / 3 < 16384, qPrintable(QString::number(RunnerCase::bytes(sent))));
    // Only the request is shortened: the history keeps the full instructions for a model with a larger window.
    QVERIFY(sent.messages.first().toObject()["content"].toString().size()
            < tight.runner->messages().first().toObject()["content"].toString().size());
    QCOMPARE(sent.messages.last().toObject()["content"].toString(), QStringLiteral("Проверь план первого этажа"));

    // A prompt written by the user is never replaced.
    const QString own = QStringLiteral("Отвечай только по ГОСТ.");
    RunnerCase custom(16384, done, "fit-custom", {}, own);
    QVERIFY(custom.transport->requests.first().messages.first().toObject()["content"].toString().startsWith(own));

    // Nothing useful fits: say what is needed and send nothing.
    RunnerCase tiny(2048, done, "fit-tiny");
    QCOMPARE(tiny.runner->state(), AiAgentRunState::Failed);
    QVERIFY(tiny.transport->requests.isEmpty());
    QVERIFY2(tiny.runner->lastError().contains(QStringLiteral("2048")), qPrintable(tiny.runner->lastError()));
}

void tst_AiLlmTransport::testRunnerRecoversFromOverflow()
{
    const QString overflow = QStringLiteral("HTTP 400: Your input exceeds the context window of this model.");
    QJsonArray history;
    for (int i = 0; i < 14; ++i) {
        const QString id = QStringLiteral("call_%1").arg(i);
        history.append(QJsonObject{{"role", "assistant"}, {"content", ""}, {"tool_calls", QJsonArray{toolCall(id, "inspect_dwg", "{}")}}});
        history.append(toolMsg(id, QString(6000, QLatin1Char('x')) + QString::number(i)));
    }
    RunnerCase once(64000, [&](int n) { return n == 0 ? failedAnswer(overflow) : textAnswer(QStringLiteral("Готово")); },
                    "overflow-once", history, QStringLiteral("Инструкция"));
    QVERIFY2(once.runner->state() == AiAgentRunState::Completed, qPrintable(once.runner->lastError()));
    QCOMPARE(once.transport->requests.size(), 2);
    QVERIFY(RunnerCase::bytes(once.transport->requests.at(1)) < RunnerCase::bytes(once.transport->requests.at(0)));
    QVERIFY(compact(QJsonObject{{"m", once.transport->requests.at(1).messages}}).contains("Проверь план первого этажа"));
    QVERIFY(once.notices.contains(QStringLiteral("context_overflow")));

    // A server that always refuses ends in an error, not in an endless loop.
    RunnerCase always(64000, [&](int) { return failedAnswer(overflow); }, "overflow-always", history, QStringLiteral("Инструкция"));
    QCOMPARE(always.runner->state(), AiAgentRunState::Failed);
    QVERIFY(always.transport->requests.size() <= 4);
    // Another error is not repeated.
    RunnerCase other(64000, [&](int) { return failedAnswer(QStringLiteral("HTTP 401: bad key")); }, "overflow-other", history);
    QCOMPARE(other.transport->requests.size(), 1);
}

void tst_AiLlmTransport::testRunnerCorrectsUnofferedTextCall()
{
    const auto unoffered = [] {
        AiLlmResponse r = textAnswer(QStringLiteral("<tool_call>{\"name\":\"erase_disk\",\"arguments\":{}}</tool_call>"));
        r.unofferedToolCall = QStringLiteral("erase_disk");
        return r;
    };
    RunnerCase once(200000, [&](int n) { return n == 0 ? unoffered() : textAnswer(QStringLiteral("Готово")); }, "unoffered-once");
    QCOMPARE(once.runner->state(), AiAgentRunState::Completed);
    QCOMPARE(once.runner->finalAnswer(), QStringLiteral("Готово"));
    QVERIFY(once.transport->requests.at(1).messages.last().toObject()["content"].toString().contains(QStringLiteral("erase_disk")));
    QVERIFY(once.runner->toolTrace().isEmpty());

    RunnerCase always(200000, [&](int) { return unoffered(); }, "unoffered-always");
    QCOMPARE(always.transport->requests.size(), 2);
}

void tst_AiLlmTransport::testCompactionReadsTextOfImageMessages()
{
    const QJsonObject image = imagePart(QStringLiteral("data:image/png;base64,AAAA"));
    const QJsonObject text{{"type", "text"}, {"text", QStringLiteral("Исправь размер на листе 3")}};
    const QJsonObject preview{{"type", "text"}, {"text", QStringLiteral("Превью листа 1")}};
    QJsonObject previewTurn = userMsg(QJsonArray{preview, image});
    previewTurn.insert("_aicore_vision_turn", true);
    const QJsonArray history{QJsonObject{{"role", "system"}, {"content", "S"}}, userMsg(QStringLiteral("Проверь план")),
                             userMsg(QJsonArray{text, image}),
                             QJsonObject{{"role", "assistant"}, {"content", ""}, {"tool_calls", QJsonArray{toolCall("c1", "inspect_dwg", "{}")}}},
                             toolMsg("c1", "{}"), previewTurn};
    AiWorkingContextDigest digest;
    AiContextBudgetManager::updateDigestFromMessages(history, digest);
    QCOMPARE(digest.latestUserCorrection, QStringLiteral("Исправь размер на листе 3"));

    // The system message is part of the history and is sent once.
    const QString system(8000, QLatin1Char('s'));
    const QJsonArray withSystem{QJsonObject{{"role", "system"}, {"content", system}}, userMsg("q")};
    const int once = AiContextBudgetManager::measureBudget(system, {}, {userMsg("q")}, 32000).totalTokens;
    QCOMPARE(AiContextBudgetManager::measureBudget(system, {}, withSystem, 32000).totalTokens, once);
}

void tst_AiLlmTransport::testLocalServerIsAskedForRealWindow()
{
    // Reply shapes: docs.ollama.com/api, lmstudio.ai/docs REST API v0, llama.cpp tools/server README.
    AiModelInfo info;
    QVERIFY(AiLlmClient::readServerDetails(R"({"data":[{"id":"other","type":"vlm","loaded_context_length":99},
        {"id":"m","type":"llm","max_context_length":131072,"loaded_context_length":8192}]})", "m", info));
    QCOMPARE(info.contextLength, 8192);
    QVERIFY(!info.supportsVision);
    info = AiModelInfo();
    QVERIFY(AiLlmClient::readServerDetails(R"({"default_generation_settings":{"n_ctx":16384},"modalities":{"vision":true}})", "m", info));
    QCOMPARE(info.contextLength, 16384);
    QVERIFY(info.supportsVision);
    info = AiModelInfo();
    QVERIFY(!AiLlmClient::readServerDetails("{\"error\":\"not found\"}", "m", info));

    LoopbackProvider ollama({Reply{200, "application/json", {R"({"capabilities":["completion"],"model_info":{"gemma2.context_length":8192}})"}},
                             Reply{200, "application/json", {R"({"models":[{"name":"gemma2:latest","context_length":4096}]})"}},
                             Reply{200, "application/json", {R"({"data":[{"id":"gemma2"}]})"}}});
    AiProviderProfile p = makeProfile(AiProviderType::Ollama, ollama.url(), QStringLiteral("gemma2"));
    AiLlmClient client;
    QSignalSpy detected(&client, &AiLlmClient::capabilitiesDetected);
    client.detectCapabilities(p);
    QTRY_COMPARE_WITH_TIMEOUT(detected.count(), 1, 5000);
    info = detected.first().first().value<AiModelInfo>();
    QCOMPARE(info.contextLength, 4096); // the loaded window, not the limit of the model
    QCOMPARE(info.nativeTools, 0);
    QVERIFY(!AiLlmClient::capabilities(p).nativeTools);
    p.discoveredContextWindowTokens = info.contextLength;
    QVERIFY(AiLlmClient::capabilitySummary(p).contains(QStringLiteral("4096")));

    // A list without a window must not turn a guess into a fact.
    QSignalSpy fetched(&client, &AiLlmClient::modelsFetched);
    client.fetchModels(p);
    QTRY_COMPARE_WITH_TIMEOUT(fetched.count(), 1, 5000);
    const auto models = fetched.first().at(1).value<QList<AiModelInfo>>();
    QCOMPARE(models.size(), 1);
    QVERIFY(models.first().contextIsGuess);

    QCOMPARE(AiLlmClient::computeRetryDelayMs(0, 429, 60, {}), 60000);
    QCOMPARE(AiLlmClient::computeRetryDelayMs(0, 429, 0, R"({"details":[{"retryDelay":"34.07s"}]})"), 35000);
    QCOMPARE(AiLlmClient::computeRetryDelayMs(0, 429, 3600, {}), 65000);
}

void tst_AiLlmTransport::testTextToolCallsOnlyWhenMeant_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("arguments"); // empty = not a call
    QTest::addColumn<QString>("rest");
    const QString call = QStringLiteral("{\"name\":\"calc\",\"arguments\":{\"f\":\"2+2\"}}");
    const QString args = QStringLiteral("{\"f\":\"2+2\"}");
    QTest::newRow("tag after text") << "Считаю.\n<tool_call>" + call + "</tool_call>" << args << "Считаю.";
    QTest::newRow("closing tag missing") << "<tool_call>" + call << args << "";
    QTest::newRow("mistral v11") << "[TOOL_CALLS]calc[ARGS]{\"f\":\"2+2\"}" << args << "";
    QTest::newRow("llama python tag") << "<|python_tag|>{\"name\":\"calc\",\"parameters\":{\"f\":\"2+2\"}}<|eom_id|>" << args << "";
    QTest::newRow("qwen3-coder") << "<tool_call>\n<function=calc>\n<parameter=f>\n2+2\n</parameter>\n<parameter=n>\n3\n</parameter>\n</function>\n</tool_call>"
                                 << "{\"f\":\"2+2\",\"n\":3}" << "";
    QTest::newRow("code in argument") << "<tool_call>{\"name\":\"calc\",\"arguments\":{\"f\":\"```js\\n</tool_call>\"}}</tool_call>"
                                      << "{\"f\":\"```js\\n</tool_call>\"}" << "";
    // Examples and quotations must never run.
    QTest::newRow("example in fence") << "Вот формат:\n```\n<tool_call>" + call + "</tool_call>\n```\nПонятно?" << "" << "";
    QTest::newRow("example in json fence") << "Можно вызвать так:\n```json\n" + call + "\n```" << "" << "";
    QTest::newRow("inline code") << "Формат `<tool_call>" + call + "</tool_call>` описан выше." << "" << "";
    QTest::newRow("quotation") << "В файле написано:\n> <tool_call>" + call + "</tool_call>" << "" << "";
    QTest::newRow("not offered") << "<tool_call>{\"name\":\"delete_all\",\"arguments\":{}}</tool_call>" << "" << "";
    QTest::newRow("data that looks similar") << "{\"name\":\"calc\",\"arguments\":{\"f\":1},\"version\":2}" << "" << "";
    QTest::newRow("plain json answer") << "{\"name\":\"calc\"}" << "" << "";
}

void tst_AiLlmTransport::testTextToolCallsOnlyWhenMeant()
{
    QFETCH(QString, text);
    QFETCH(QString, arguments);
    QFETCH(QString, rest);
    const QJsonArray tools{QJsonObject{{"type", "function"}, {"function", QJsonObject{{"name", "calc"}}}}};
    QString clean;
    QString unoffered;
    const QList<AiToolCall> calls = AiMessageDialect::textToolCalls(text, tools, &clean, &unoffered);
    if (arguments.isEmpty()) {
        QVERIFY(calls.isEmpty());
        QCOMPARE(clean, text);
        QCOMPARE(unoffered, text.contains("delete_all") ? QStringLiteral("delete_all") : QString());
        return;
    }
    QCOMPARE(calls.size(), 1);
    QCOMPARE(calls.first().name, QStringLiteral("calc"));
    QVERIFY(!calls.first().argumentsParseFailed);
    QCOMPARE(calls.first().arguments, QJsonDocument::fromJson(arguments.toUtf8()).object());
    QCOMPARE(clean, rest);
}

void tst_AiLlmTransport::testServerWithoutToolSupportUsesText()
{
    AiLlmClient::resetLearnedParameterLimits();
    LoopbackProvider provider({badRequest("model gemma2 does not support tools"),
                               openAiText("<tool_call>{\"name\":\"f\",\"arguments\":{\"a\":1}}</tool_call>"),
                               openAiText("Готово")});
    const AiProviderProfile prof = makeProfile(AiProviderType::CustomOpenAi, provider.url(), "gemma2");
    const QJsonArray tools{QJsonObject{{"type", "function"}, {"function", QJsonObject{
        {"name", "f"}, {"description", "demo"}, {"parameters", QJsonObject{{"type", "object"}}}}}}};
    AiLlmClient client;
    QVERIFY(AiLlmClient::capabilities(prof).nativeTools);
    QJsonArray history{QJsonObject{{"role", "system"}, {"content", "Правила"}}, userMsg("q")};
    const AiLlmResponse first = runChat(client, prof, history, tools, {});
    QVERIFY2(first.ok, qPrintable(first.error));
    QCOMPARE(first.toolCalls.size(), 1);
    QCOMPARE(first.toolCalls.first().arguments, QJsonObject({{"a", 1}}));
    QVERIFY(!AiLlmClient::capabilities(prof).nativeTools);

    history << first.rawAssistantMessage
            << QJsonObject{{"role", "tool"}, {"tool_call_id", first.toolCalls.first().id}, {"content", "{\"ok\":true}"}};
    QCOMPARE(runChat(client, prof, history, tools, {}).content, QStringLiteral("Готово"));
    QCOMPARE(provider.bodies.size(), 3); // the second question goes out in the right form at once
    const QJsonObject body = provider.bodies.last();
    QVERIFY(!body.contains("tools") && !body.contains("tool_choice"));
    const QJsonArray sent = body["messages"].toArray();
    QCOMPARE(sent.size(), 4);
    QVERIFY(sent.at(0).toObject()["content"].toString().startsWith("Правила"));
    QVERIFY(sent.at(0).toObject()["content"].toString().contains("- f: demo"));
    QVERIFY(sent.at(2).toObject()["content"].toString().contains("<tool_call>"));
    QVERIFY(!sent.at(2).toObject().contains("tool_calls"));
    QCOMPARE(sent.at(3).toObject()["role"].toString(), QStringLiteral("user"));
    QVERIFY(sent.at(3).toObject()["content"].toString().contains("{\"ok\":true}"));
}

void tst_AiLlmTransport::testChatTemplateLimitsAreLearned()
{
    AiLlmClient::resetLearnedParameterLimits();
    // The refusals follow one another, as with a Gemma 2 template behind llama.cpp.
    LoopbackProvider provider({badRequest("System role not supported", 500),
                               badRequest("Conversation roles must alternate user/assistant/user/assistant/..."),
                               openAiText("ok"), openAiText("ok")});
    const AiProviderProfile prof = makeProfile(AiProviderType::LmStudioOrVllm, provider.url(), "m");
    AiLlmClient client;
    const QJsonArray history{QJsonObject{{"role", "system"}, {"content", "S"}}, userMsg("a"), userMsg("b")};
    const AiLlmResponse r = runChat(client, prof, history, {}, {});
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.transport.adaptedParameters, QStringList({"system_role", "turn_alternation"}));
    QVERIFY(runChat(client, prof, history, {}, {}).ok);
    QCOMPARE(provider.bodies.size(), 4);
    const QJsonArray sent = provider.bodies.last()["messages"].toArray();
    QCOMPARE(sent.size(), 1);
    QCOMPARE(sent.at(0).toObject()["content"].toString(), QStringLiteral("S\n\na\n\nb"));
}

void tst_AiLlmTransport::testCapabilitiesPreferWhatTheServerSays()
{
    AiLlmClient::resetLearnedParameterLimits();
    LoopbackProvider provider({badRequest("request (9000 tokens) exceeds the available context size (8192 tokens), try increasing it")});
    AiProviderProfile prof = makeProfile(AiProviderType::LmStudioOrVllm, provider.url(), "corp");
    QCOMPARE(AiLlmClient::capabilities(prof).contextWindowSource, QStringLiteral("guess"));
    prof.discoveredContextWindowTokens = 16384;
    QCOMPARE(AiLlmClient::capabilities(prof).contextWindowSource, QStringLiteral("server"));
    prof.contextWindowTokens = 32768;
    QCOMPARE(AiLlmClient::effectiveContextWindow(prof), 32768);
    AiLlmClient client;
    QVERIFY(!runChat(client, prof, {userMsg("q")}, {}, {}).ok);
    QCOMPARE(AiLlmClient::effectiveContextWindow(prof), 8192);
    QCOMPARE(AiLlmClient::capabilities(prof).contextWindowSource, QStringLiteral("learned"));
    prof.contextWindowTokens = 4096; // a smaller choice of the user still wins
    QCOMPARE(AiLlmClient::effectiveContextWindow(prof), 4096);
}

void tst_AiLlmTransport::testMessagesForStrictTemplates()
{
    const QJsonObject call = toolCall("functions.f:0", "f", "{\"a\":1}");
    const QJsonObject second = toolCall("functions.f:1", "f", "{\"a\":2}");
    const QJsonArray history{
        userMsg("q"),
        QJsonObject{{"role", "assistant"}, {"content", "t"}, {"tool_calls", QJsonArray{call, second}}},
        QJsonObject{{"role", "tool"}, {"tool_call_id", "functions.f:0"}, {"content", "текст"}},
        QJsonObject{{"role", "tool"}, {"tool_call_id", "functions.f:1"}, {"content", "{\"r\":2}"}},
        QJsonObject{{"role", "system"}, {"content", "S"}}};

    const QJsonArray ids = AiMessageDialect::acceptableCallIds(history, true);
    const QString first = ids.at(1).toObject()["tool_calls"].toArray().at(0).toObject()["id"].toString();
    QVERIFY(QRegularExpression("^[a-zA-Z0-9]{9}$").match(first).hasMatch());
    QCOMPARE(ids.at(2).toObject()["tool_call_id"].toString(), first);
    QVERIFY(ids.at(3).toObject()["tool_call_id"].toString() != first);

    // GigaChat: one call per message, each followed by its own result, the result is a JSON object in a string.
    const QJsonArray giga = AiLlmClient::buildOpenAiChatBody(
        makeProfile(AiProviderType::GigaChat, "https://x/api/v1", "GigaChat-2-Max"), history, {})["messages"].toArray();
    QStringList roles;
    for (const QJsonValue &v : giga) roles << v.toObject()["role"].toString();
    QCOMPARE(roles, QStringList({"system", "user", "assistant", "function", "assistant", "function"}));
    QCOMPARE(giga.at(3).toObject()["content"].toString(), QStringLiteral("{\"result\":\"текст\"}"));
    QCOMPARE(giga.at(4).toObject()["function_call"].toObject()["arguments"].toObject(), QJsonObject({{"a", 2}}));
    QCOMPARE(giga.at(5).toObject()["content"].toString(), QStringLiteral("{\"r\":2}"));
}

void tst_AiLlmTransport::testS404FailedContinuationKeepsFirstPart()
{
    LoopbackProvider provider({openAiText("Первая часть", "length"), badRequest("boom", 500)});
    AiLlmClient client;
    const AiLlmResponse r = runChat(client, makeProfile(AiProviderType::CustomOpenAi, provider.url(), "m"), {userMsg("q")}, {}, {});
    QVERIFY2(r.ok, qPrintable(r.error));
    QCOMPARE(r.content, QStringLiteral("Первая часть"));
    QVERIFY(r.truncatedByMaxTokens);
    QCOMPARE(r.usage.completionTokens, 7);
    QCOMPARE(r.rawAssistantMessage["role"].toString(), QStringLiteral("assistant"));
}

// ============================================================================
// S4-05 · Usage, images, stream watchdog, telemetry
// ============================================================================

void tst_AiLlmTransport::testS405CachedTokensInEveryDialect()
{
    const QJsonObject message{{"role", "assistant"}, {"content", "ok"}};
    const QJsonArray choices{QJsonObject{{"finish_reason", "stop"}, {"message", message}}};
    for (const QJsonObject &usage : {
             QJsonObject{{"prompt_tokens", 900}, {"completion_tokens", 30}, {"prompt_tokens_details", QJsonObject{{"cached_tokens", 700}}}},
             QJsonObject{{"prompt_tokens", 900}, {"completion_tokens", 30}, {"cached_content_token_count", 700}},
             QJsonObject{{"prompt_tokens", 900}, {"completion_tokens", 30}, {"prompt_cache_hit_tokens", 700}}}) {
        const AiLlmResponse json = AiLlmClient::parseOpenAiResponse(compact({{"choices", choices}, {"usage", usage}}));
        const AiLlmResponse sse = AiLlmClient::parseOpenAiSseStream(
            openAiChunk({{"content", "ok"}}, "stop") + sseData({{"choices", QJsonArray()}, {"usage", usage}}) + kDone);
        for (const AiLlmResponse &r : {json, sse}) {
            QCOMPARE(r.usage.cachedTokens, 700);
            QCOMPARE(r.usage.promptTokens, 900);
            QCOMPARE(r.usage.totalTokens, 930);
        }
    }
    const AiLlmResponse native = AiLlmClient::parseOpenAiResponse(compact({{"choices", choices}, {"usageMetadata", QJsonObject{
        {"promptTokenCount", 900}, {"candidatesTokenCount", 20}, {"thoughtsTokenCount", 10}, {"cachedContentTokenCount", 700}}}}));
    QCOMPARE(native.usage.completionTokens, 30);
    QCOMPARE(native.usage.cachedTokens, 700);
    // Broken usage does not spoil the answer.
    const AiLlmResponse odd = AiLlmClient::parseOpenAiResponse(compact({{"choices", choices}, {"usage", "n/a"}}));
    QVERIFY(odd.ok);
    QCOMPARE(odd.usage.totalTokens, 0);
    // Gemini reports usage in a stream only on request.
    QVERIFY(AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::GoogleGemini, "gemini-2.5-pro"), {userMsg("q")}, {}, false,
                                             withEffort(AiReasoningEffort::Auto, true)).contains("stream_options"));
}

void tst_AiLlmTransport::testS405SeveralImagesInOneToolTurn()
{
    const QString sheet = imageDataUrl(8, 6);
    const QString zoom = imageDataUrl(4, 3);
    const QString legend = imageDataUrl(2, 2);
    // The sheet is attached between two parallel results, the zoom comes inside a tool message.
    const QJsonArray history{
        userMsg("q"),
        QJsonObject{{"role", "assistant"}, {"content", ""},
                    {"tool_calls", QJsonArray{toolCall("a", "render_dwg_preview", "{}"), toolCall("b", "render_dwg_region", "{}")}}},
        toolMsg("a", "{\"n\":1}"),
        userMsg(QJsonArray{QJsonObject{{"type", "text"}, {"text", "Лист"}}, imagePart(sheet), imagePart(legend)}),
        QJsonObject{{"role", "tool"}, {"tool_call_id", "b"},
                    {"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", "{\"n\":2}"}}, imagePart(zoom)}}}};

    const QJsonArray openAi = AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::OpenRouter, "google/gemini-3-pro"),
                                                               history, sampleTools())["messages"].toArray();
    QStringList roles;
    QStringList urls;
    for (const QJsonValue &v : openAi) {
        roles << v.toObject()["role"].toString();
        for (const QJsonValue &p : v.toObject()["content"].toArray()) {
            if (p.toObject().contains("image_url")) urls << p.toObject()["image_url"].toObject()["url"].toString();
        }
    }
    QCOMPARE(roles, (QStringList{"user", "assistant", "tool", "tool", "user", "user"}));
    QCOMPARE(urls, (QStringList{sheet, legend, zoom}));
    QCOMPARE(openAi.at(3).toObject()["content"].toString(), QStringLiteral("{\"n\":2}"));

    const QJsonArray claude = AiLlmClient::convertOpenAiToAnthropicBody(staticProfile(AiProviderType::AnthropicClaude, "claude-sonnet-4-5"),
                                                                        history, sampleTools())["messages"].toArray();
    QCOMPARE(claude.size(), 3);
    QStringList types = blockTypes(claude.at(2).toObject()["content"].toArray());
    QCOMPARE(types.mid(0, 2), (QStringList{"tool_result", "tool_result"}));
    QCOMPARE(types.count("image"), 3);
    // An ordinary history is sent as is.
    QCOMPARE(AiLlmClient::buildOpenAiChatBody(staticProfile(AiProviderType::OpenAI, "gpt-5"), {userMsg("q"), userMsg(QJsonArray{imagePart(zoom)})}, {})
                 ["messages"].toArray().size(), 2);
}

void tst_AiLlmTransport::testS405IdleStreamIsClosed()
{
    Reply hung = sseReply({openAiChunk({{"content", "Начал отвечать"}})});
    hung.holdOpen = true;
    LoopbackProvider provider({hung, openAiText("second")});
    AiLlmClient client;
    AiChatOptions opts = withEffort(AiReasoningEffort::Auto, true);
    opts.streamIdleTimeoutMs = 250;
    opts.firstTokenTimeoutMs = 20000;
    const AiProviderProfile prof = makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5");
    QSignalSpy finished(&client, &AiLlmClient::chatFinished);
    QElapsedTimer t;
    t.start();
    const AiLlmResponse r = runChat(client, prof, {userMsg("q")}, {}, opts);
    QVERIFY(!r.ok);
    QVERIFY2(r.error.contains(QStringLiteral("таймауту простоя")), qPrintable(r.error));
    QVERIFY(r.transport.idleTimeout);
    QVERIFY(t.elapsed() >= 240);
    QVERIFY(t.elapsed() < 5000);
    QVERIFY(!client.isBusy());
    QTRY_COMPARE(provider.disconnects, 1); // the socket is released
    // The client stays usable and the closed request does not answer twice.
    opts.enableStreaming = false;
    QCOMPARE(runChat(client, prof, {userMsg("q")}, {}, opts).content, QStringLiteral("second"));
    QTest::qWait(100);
    QCOMPARE(finished.count(), 2);

    // A server that accepts the request and never answers.
    Reply silent;
    silent.holdOpen = true;
    LoopbackProvider mute({silent});
    opts.firstTokenTimeoutMs = 200;
    const AiLlmResponse none = runChat(client, makeProfile(AiProviderType::AnthropicClaude, mute.url(), "claude-sonnet-4-5"), {userMsg("q")}, {}, opts);
    QVERIFY(!none.ok);
    QVERIFY(none.transport.idleTimeout);
}

void tst_AiLlmTransport::testS405LongThinkingIsNotCut()
{
    AiChatOptions opts = withEffort(AiReasoningEffort::High, true);
    opts.streamIdleTimeoutMs = 120;
    opts.firstTokenTimeoutMs = 20000;
    AiLlmClient client;
    // Pauses of 400 ms after reasoning and after a finished thinking block are three times the idle limit.
    Reply r1 = sseReply({openAiChunk({{"reasoning_content", "думаю"}}), openAiChunk({{"reasoning_content", " ещё"}}),
                         openAiChunk({{"content", "ответ"}}, "stop") + kDone});
    r1.chunkDelayMs = 400;
    LoopbackProvider p1({r1});
    const AiLlmResponse openAi = runChat(client, makeProfile(AiProviderType::DeepSeek, p1.url(), "deepseek-reasoner"), {userMsg("q")}, {}, opts);
    QVERIFY2(openAi.ok, qPrintable(openAi.error));
    QCOMPARE(openAi.content, QStringLiteral("ответ"));

    const QByteArray all = anthropicToolTurnSse().join();
    const int cut = all.indexOf("event: content_block_start", all.indexOf("redacted_thinking"));
    Reply r2 = sseReply({all.left(cut), all.mid(cut)});
    r2.chunkDelayMs = 400;
    LoopbackProvider p2({r2});
    const AiLlmResponse claude = runChat(client, makeProfile(AiProviderType::AnthropicClaude, p2.url(), "claude-opus-4-8"), {userMsg("q")}, sampleTools(), opts);
    QVERIFY2(claude.ok, qPrintable(claude.error));
    QCOMPARE(claude.toolCalls.size(), 1);
}

void tst_AiLlmTransport::testS405BrokenConnectionIsNotAnAnswer()
{
    AiLlmClient client;
    const AiChatOptions opts = withEffort(AiReasoningEffort::Auto, true);
    QJsonObject call = toolCall("c", "delete_file", "{\"path\":\"a.dwg\"}");
    call.insert("index", 0);
    Reply cut = sseReply({openAiChunk({{"content", "Половина"}}), openAiChunk({{"tool_calls", QJsonArray{call}}})});
    cut.dropAfter = true;
    LoopbackProvider p1({cut});
    const AiLlmResponse half = runChat(client, makeProfile(AiProviderType::OpenAI, p1.url(), "gpt-5"), {userMsg("q")}, sampleTools(), opts);
    QVERIFY(!half.ok);
    QVERIFY(half.toolCalls.isEmpty());
    QVERIFY2(half.error.contains(QStringLiteral("оборвалось")), qPrintable(half.error));

    // The same break after the end marker has lost nothing.
    Reply done = sseReply({openAiChunk({{"content", "Целый ответ"}}, "stop"), kDone});
    done.dropAfter = true;
    LoopbackProvider p2({done});
    const AiLlmResponse whole = runChat(client, makeProfile(AiProviderType::OpenAI, p2.url(), "gpt-5"), {userMsg("q")}, {}, opts);
    QVERIFY2(whole.ok, qPrintable(whole.error));
    QCOMPARE(whole.content, QStringLiteral("Целый ответ"));

    Reply json = openAiText("x");
    json.chunks = {json.chunks.first().left(40)};
    json.dropAfter = true;
    LoopbackProvider p3({json});
    QVERIFY(!runChat(client, makeProfile(AiProviderType::OpenAI, p3.url(), "gpt-5"), {userMsg("q")}, {}, {}).ok);
}

void tst_AiLlmTransport::testS405CompletedAnswerSurvivesOpenSocket()
{
    AiLlmClient client;
    AiChatOptions opts = withEffort(AiReasoningEffort::Auto, true);
    opts.streamIdleTimeoutMs = 200;
    QList<QByteArray> claude = anthropicToolTurnSse();
    for (const bool anthropic : {false, true}) {
        Reply r = sseReply(anthropic ? claude : QList<QByteArray>{openAiChunk({{"content", "Готово"}}, "stop"), kDone});
        r.holdOpen = true;
        LoopbackProvider provider({r});
        const AiLlmResponse resp = runChat(client, makeProfile(anthropic ? AiProviderType::AnthropicClaude : AiProviderType::OpenAI,
                                                               provider.url(), anthropic ? "claude-opus-4-8" : "gpt-5"),
                                           {userMsg("q")}, sampleTools(), opts);
        QVERIFY2(resp.ok, qPrintable(resp.error));
        QCOMPARE(resp.content, anthropic ? QStringLiteral("Смотрю чертёж.") : QStringLiteral("Готово"));
        QCOMPARE(resp.toolCalls.size(), anthropic ? 1 : 0);
        QVERIFY(!resp.transport.idleTimeout);
    }

    // The visible text is complete, and nothing is printed after the final signal.
    for (const bool holdOpen : {false, true}) {
        Reply r = sseReply({openAiChunk({{"content", "Раз "}}) + openAiChunk({{"content", "два "}}) +
                            openAiChunk({{"content", "три"}}, "stop") + kDone});
        r.holdOpen = holdOpen;
        LoopbackProvider provider({r});
        QString shown;
        QString shownAtFinish;
        const auto c1 = connect(&client, &AiLlmClient::streamDelta, &client, [&](const QString &t) { shown += t; });
        const auto c2 = connect(&client, &AiLlmClient::chatFinished, &client, [&]() { shownAtFinish = shown; });
        QVERIFY(runChat(client, makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5"), {userMsg("q")}, {}, opts).ok);
        QTest::qWait(50);
        disconnect(c1);
        disconnect(c2);
        QCOMPARE(shownAtFinish, QStringLiteral("Раз два три"));
        QCOMPARE(shown, shownAtFinish);
    }
}

void tst_AiLlmTransport::testS405TransportMetadataAndReplay()
{
    Reply slow = sseReply({": keep-alive\n\n", openAiChunk({{"content", "a"}}),
                           openAiChunk({}, "stop") + sseData({{"choices", QJsonArray()}, {"usage", QJsonObject{
                               {"prompt_tokens", 50}, {"completion_tokens", 1}, {"prompt_tokens_details", QJsonObject{{"cached_tokens", 40}}}}}}) + kDone});
    slow.chunkDelayMs = 60;
    LoopbackProvider provider({badRequest("Unsupported parameter: 'reasoning_effort'"), slow});
    AiLlmClient client;
    AiLiveLlmTransport live(&client);
    AiModelRequest req;
    req.profile = makeProfile(AiProviderType::OpenAI, provider.url(), "corp-model");
    req.messages = {userMsg("q")};
    req.options = withEffort(AiReasoningEffort::Low, true);
    AiLlmResponse got;
    bool done = false;
    live.sendRequest(req, nullptr, [&](const QString &, const AiLlmResponse &r) { got = r; done = true; });
    QTRY_VERIFY(done);
    QVERIFY2(got.ok, qPrintable(got.error));
    const AiTransportMetadata meta = live.lastTransportMetadata();
    QVERIFY(meta.capabilityFallbackUsed);
    QCOMPARE(meta.httpAttempts, 2);
    QCOMPARE(meta.cachedTokens, 40);
    QCOMPARE(meta.finishReason, QStringLiteral("stop"));
    QVERIFY(meta.timeToFirstTokenMs >= 50); // the keep-alive comment is not a token
    QVERIFY(meta.totalMs >= meta.timeToFirstTokenMs + 50);

    // Replay keeps the metadata, the truncation mark and the signatures.
    AiRecordedTurn turn;
    turn.responseId = QStringLiteral("r1");
    turn.response = AiLlmClient::parseAnthropicResponse(compact(anthropicToolTurn()));
    turn.response.transport = meta;
    turn.response.toolCalls[0].truncatedByMaxTokens = true;
    turn.response.toolCalls[0].recoveryHint = QStringLiteral("hint");
    AiRecordedTurn loaded;
    QVERIFY(AiRecordedTurn::fromJson(QJsonDocument::fromJson(compact(turn.toJson())).object(), loaded));
    QCOMPARE(loaded.response.rawAssistantMessage, turn.response.rawAssistantMessage);
    QCOMPARE(loaded.response.transport.toJson(), meta.toJson());
    QVERIFY(loaded.response.toolCalls.first().truncatedByMaxTokens);
    AiRecordedLlmTransport replay({loaded});
    replay.sendRequest(req, nullptr, nullptr);
    QCOMPARE(replay.lastTransportMetadata().cachedTokens, 40);
    // Old recordings gain no new keys.
    AiRecordedTurn plain;
    plain.response.ok = true;
    plain.response.content = QStringLiteral("x");
    for (const char *key : {"transport", "raw_assistant_message", "cached_tokens", "truncated_by_max_tokens"}) {
        QVERIFY2(!plain.toJson().contains(QLatin1String(key)), key);
    }

    MockCli cli("vision");
    const AiLlmResponse viaCli = runChat(client, MockCli::profile(AiProviderType::ClaudeCli), visionHistory(), {}, {});
    QCOMPARE(viaCli.transport.cliVisionFilesCount, 2);
    QVERIFY(viaCli.transport.timeToFirstTokenMs >= 0);
}

// ============================================================================
// S4-06 · Whole dialogues against the loopback provider and the mock CLI
// ============================================================================

void tst_AiLlmTransport::testS406AnthropicAgentLoopKeepsEverySignature()
{
    // Two tool steps in one turn, streamed and plain, then the answer. Each step has its own signature.
    const QString sigB = QStringLiteral("U0lHTkFUVVJFLUI=");
    QJsonObject step2 = anthropicToolTurn();
    step2["content"] = QJsonArray{QJsonObject{{"type", "thinking"}, {"thinking", ""}, {"signature", sigB}},
                                  QJsonObject{{"type", "tool_use"}, {"id", "toolu_2"}, {"name", "inspect_dwg"}, {"input", QJsonObject{{"path", "b.dwg"}}}}};
    LoopbackProvider provider({sseReply(anthropicToolTurnSse(), 5), jsonReply(step2), jsonReply(anthropicFinal())});
    const AiProviderProfile prof = makeProfile(AiProviderType::AnthropicClaude, provider.url(), "claude-sonnet-4-5");
    AiLlmClient client;
    QJsonArray history{userMsg("Сравни a.dwg и b.dwg")};
    QString answer;
    for (int step = 0; step < 3; ++step) {
        const AiLlmResponse r = runChat(client, prof, history, sampleTools(), withEffort(AiReasoningEffort::High, step == 0));
        QVERIFY2(r.ok, qPrintable(r.error));
        answer = r.content;
        // The history passes through JSON text, as it does when a chat is saved and reopened.
        history.append(QJsonDocument::fromJson(compact(r.rawAssistantMessage)).object());
        for (const AiToolCall &tc : r.toolCalls) history.append(toolMsg(tc.id, "{\"ok\":true}"));
    }
    QCOMPARE(answer, QStringLiteral("Готово."));
    QCOMPARE(provider.bodies.size(), 3);

    // What the API validates: blocks are verbatim, come before tool_use, and every call has its result next.
    const QJsonArray last = provider.bodies.at(2)["messages"].toArray();
    QCOMPARE(last.size(), 5);
    const QJsonArray first = last.at(1).toObject()["content"].toArray();
    QCOMPARE(blockTypes(first), (QStringList{"thinking", "redacted_thinking", "text", "tool_use"}));
    QCOMPARE(first.at(0).toObject(), (QJsonObject{{"type", "thinking"}, {"thinking", kThink}, {"signature", kSigA}}));
    QCOMPARE(first.at(1).toObject()["data"].toString(), QStringLiteral("cmVkYWN0ZWQ="));
    const QJsonArray second = last.at(3).toObject()["content"].toArray();
    QCOMPARE(blockTypes(second), (QStringList{"thinking", "tool_use"}));
    QCOMPARE(second.at(0).toObject()["signature"].toString(), sigB);
    for (const int i : {2, 4}) {
        const QJsonObject result = last.at(i).toObject()["content"].toArray().at(0).toObject();
        QCOMPARE(result["type"].toString(), QStringLiteral("tool_result"));
        QCOMPARE(result["tool_use_id"].toString(), i == 2 ? QStringLiteral("toolu_1") : QStringLiteral("toolu_2"));
    }
    // Thinking stays enabled on every step, and the common prefix of the history does not change.
    for (const QJsonObject &body : provider.bodies) QVERIFY(body.contains("thinking"));
    QCOMPARE(provider.bodies.at(1)["messages"].toArray().at(1).toObject()["content"].toArray().at(0), first.at(0));
}

void tst_AiLlmTransport::testS406DeepSeekReasoningOfAllTurnsReturns()
{
    QJsonObject call = toolCall("call_0", "inspect_dwg", "{\"path\":");
    call.insert("index", 0);
    const QJsonObject rest{{"index", 0}, {"function", QJsonObject{{"arguments", "\"a.dwg\"}"}}}};
    const QList<QByteArray> step1{openAiChunk({{"role", "assistant"}, {"reasoning_content", "Нужно открыть"}}),
                                  openAiChunk({{"reasoning_content", " чертёж."}}),
                                  openAiChunk({{"tool_calls", QJsonArray{call}}}), openAiChunk({{"tool_calls", QJsonArray{rest}}}),
                                  openAiChunk({}, "tool_calls"), kDone};
    const QList<QByteArray> step2{openAiChunk({{"reasoning_content", "Готовлю вывод"}}), openAiChunk({{"content", "Три слоя"}}, "stop"), kDone};
    LoopbackProvider provider({sseReply(step1, 5), sseReply(step2, 3), sseReply(step2)});
    const AiProviderProfile prof = makeProfile(AiProviderType::DeepSeek, provider.url(), "deepseek-reasoner");
    AiLlmClient client;
    QSignalSpy reasoning(&client, &AiLlmClient::streamReasoningDelta);
    const AiChatOptions opts = withEffort(AiReasoningEffort::High, true);

    QJsonArray history{userMsg("Сколько слоёв?")};
    const AiLlmResponse first = runChat(client, prof, history, sampleTools(), opts);
    QVERIFY2(first.ok, qPrintable(first.error));
    QCOMPARE(first.toolCalls.size(), 1);
    QCOMPARE(first.toolCalls.first().arguments["path"].toString(), QStringLiteral("a.dwg"));
    QVERIFY(reasoning.count() >= 2);
    history.append(first.rawAssistantMessage);
    history.append(toolMsg("call_0", "{\"layers\":3}"));
    const AiLlmResponse second = runChat(client, prof, history, sampleTools(), opts);
    QVERIFY2(second.ok, qPrintable(second.error));
    QCOMPARE(second.content, QStringLiteral("Три слоя"));
    QCOMPARE(provider.bodies.at(1)["messages"].toArray().at(1).toObject()["reasoning_content"].toString(),
             QStringLiteral("Нужно открыть чертёж."));

    // With tools DeepSeek answers 400 unless the reasoning of all finished turns comes back (api-docs.deepseek.com, thinking mode).
    history.append(second.rawAssistantMessage);
    history.append(userMsg("А блоков?"));
    QVERIFY(runChat(client, prof, history, sampleTools(), opts).ok);
    const QJsonArray third = provider.bodies.at(2)["messages"].toArray();
    QCOMPARE(third.size(), 5);
    QCOMPARE(third.at(1).toObject()["reasoning_content"].toString(), QStringLiteral("Нужно открыть чертёж."));
    QCOMPARE(third.at(3).toObject()["reasoning_content"].toString(), QStringLiteral("Готовлю вывод"));
    QVERIFY(!compact(provider.bodies.at(2)).contains("_turn_reasoning"));
}

void tst_AiLlmTransport::testS406SeveralRejectedParametersInOneDialogue()
{
    QJsonObject call = toolCall("c1", "inspect_dwg", "{}");
    call.insert("index", 0);
    LoopbackProvider provider({badRequest("Unsupported parameter: 'reasoning_effort' is not supported with this model."),
                               badRequest("Unsupported value: 'temperature' does not support 0.2 with this model."),
                               sseReply({openAiChunk({{"tool_calls", QJsonArray{call}}}, "tool_calls"), kDone}, 9),
                               sseReply({openAiChunk({{"content", "ok"}}, "stop"), kDone})});
    AiProviderProfile prof = makeProfile(AiProviderType::OpenAI, provider.url(), "corp-model");
    prof.temperature = 0.2;
    const AiChatOptions opts = withEffort(AiReasoningEffort::Medium, true);
    AiLlmClient client;
    QSignalSpy finished(&client, &AiLlmClient::chatFinished);
    QJsonArray history{userMsg("q")};
    const AiLlmResponse first = runChat(client, prof, history, sampleTools(), opts);
    QVERIFY2(first.ok, qPrintable(first.error));
    QCOMPARE(first.toolCalls.size(), 1);
    QCOMPARE(first.transport.httpAttempts, 3);
    QCOMPARE(first.transport.adaptedParameters, (QStringList{"reasoning", "temperature"}));

    history.append(first.rawAssistantMessage);
    history.append(toolMsg("c1", "{}"));
    const AiLlmResponse second = runChat(client, prof, history, sampleTools(), opts);
    QVERIFY(second.ok);
    QCOMPARE(second.transport.httpAttempts, 1);
    QCOMPARE(provider.bodies.size(), 4);
    for (const int i : {2, 3}) {
        QVERIFY(!provider.bodies.at(i).contains("reasoning_effort"));
        QVERIFY(!provider.bodies.at(i).contains("temperature"));
        QVERIFY(provider.bodies.at(i).contains("tools"));
    }
    QCOMPARE(finished.count(), 2); // the user sees no intermediate errors
}

void tst_AiLlmTransport::testS406AbortOfHungStream()
{
    for (const bool fromSlot : {false, true}) {
        Reply hung = sseReply({openAiChunk({{"content", "Начало"}})});
        hung.holdOpen = true;
        LoopbackProvider provider({hung, sseReply({openAiChunk({{"content", "Новый"}}, "stop"), kDone})});
        const AiProviderProfile prof = makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5");
        AiChatOptions opts = withEffort(AiReasoningEffort::Auto, true);
        opts.streamIdleTimeoutMs = 400;
        AiLlmClient client;
        QSignalSpy finished(&client, &AiLlmClient::chatFinished);
        QSignalSpy deltas(&client, &AiLlmClient::streamDelta);
        QMetaObject::Connection stop;
        if (fromSlot) stop = connect(&client, &AiLlmClient::streamDelta, &client, [&client]() { client.abort(); });
        client.sendChat(prof, {userMsg("q")}, {}, opts);
        QTRY_COMPARE(deltas.count(), 1);
        client.abort();
        client.abort();
        QVERIFY(!client.isBusy());
        QTRY_COMPARE(provider.disconnects, 1);
        QTest::qWait(600); // neither the closed socket nor the watchdog may report anything
        QCOMPARE(finished.count(), 0);

        disconnect(stop);
        QCOMPARE(runChat(client, prof, {userMsg("q")}, {}, opts).content, QStringLiteral("Новый"));
        QCOMPARE(finished.count(), 1);
    }
}

void tst_AiLlmTransport::testS406AbortBeforeRetryAndDestruction()
{
    {
        LoopbackProvider provider({badRequest("overloaded", 503), openAiText("late")});
        AiLlmClient client;
        QSignalSpy finished(&client, &AiLlmClient::chatFinished);
        QSignalSpy retry(&client, &AiLlmClient::retryScheduled);
        client.sendChat(makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5"), {userMsg("q")}, {}, {});
        QTRY_COMPARE(retry.count(), 1);
        client.abort();
        QTest::qWait(2500);
        QCOMPARE(provider.bodies.size(), 1);
        QCOMPARE(finished.count(), 0);
    }
    Reply hung = sseReply({openAiChunk({{"content", "Начало"}})});
    hung.holdOpen = true;
    LoopbackProvider provider({hung});
    auto client = std::make_unique<AiLlmClient>();
    QSignalSpy deltas(client.get(), &AiLlmClient::streamDelta);
    client->sendChat(makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5"), {userMsg("q")}, {}, withEffort(AiReasoningEffort::Auto, true));
    QTRY_COMPARE(deltas.count(), 1);
    client.reset();
    QTRY_COMPARE(provider.disconnects, 1);
}

void tst_AiLlmTransport::testS406CancelledTransportStaysSilent()
{
    Reply hung = sseReply({openAiChunk({{"content", "старый"}})});
    hung.holdOpen = true;
    LoopbackProvider provider({hung, sseReply({openAiChunk({{"content", "новый"}}, "stop"), kDone})});
    AiLlmClient client;
    AiLiveLlmTransport live(&client);
    AiModelRequest req;
    req.profile = makeProfile(AiProviderType::OpenAI, provider.url(), "gpt-5");
    req.messages = {userMsg("q")};
    req.options = withEffort(AiReasoningEffort::Auto, true);
    QString oldText;
    QString newText;
    int oldFinished = 0;
    int newFinished = 0;
    live.sendRequest(req, [&](const QString &t) { oldText += t; }, [&](const QString &, const AiLlmResponse &) { ++oldFinished; });
    QTRY_COMPARE(oldText, QStringLiteral("старый"));
    live.cancel();
    live.sendRequest(req, [&](const QString &t) { newText += t; }, [&](const QString &, const AiLlmResponse &) { ++newFinished; });
    QTRY_COMPARE(newFinished, 1);
    QCOMPARE(newText, QStringLiteral("новый"));
    // Callbacks of the cancelled request never see the answer to the next one.
    QCOMPARE(oldText, QStringLiteral("старый"));
    QCOMPARE(oldFinished, 0);
}

void tst_AiLlmTransport::testS406CliDialogueWithImagesAndNestedCode()
{
    const QStringList before = visionDirs();
    const QString code = QStringLiteral("using System; // </tool_call>\nvar s = \"{\\\"a\\\": [1, 2}\";\nif (x < 1 && y > 2) {\n\tWrite($\"{s}\");\n}\n```json\n{\"name\":\"fake\",\"arguments\":{}}\n```");
    const QJsonObject args{{"code", code}, {"options", QJsonObject{{"layers", QJsonArray{"0", "АР-01"}}, {"dry_run", true}}}};
    const QString answer = QStringLiteral("Вижу лист.\n<tool_call>\n%1\n</tool_call>")
                               .arg(QString::fromUtf8(compact(QJsonObject{{"name", "cad_script"}, {"arguments", args}})));
    for (const AiProviderType type : {AiProviderType::CodexCli, AiProviderType::ClaudeCli, AiProviderType::AntigravityCli}) {
        MockCli cli("tool_call", answer);
        AiLlmClient client;
        QString shown;
        connect(&client, &AiLlmClient::streamDelta, &client, [&shown](const QString &t) { shown += t; });
        QJsonArray history = visionHistory();
        const AiLlmResponse first = runChat(client, MockCli::profile(type), history, sampleTools(), withEffort(AiReasoningEffort::Auto, true));
        QVERIFY2(first.ok, qPrintable(first.error));
        QCOMPARE(first.toolCalls.size(), 1);
        QCOMPARE(first.toolCalls.first().arguments, args);
        QCOMPARE(first.content, QStringLiteral("Вижу лист."));
        QCOMPARE(first.transport.cliVisionFilesCount, 2);
        QVERIFY2(!shown.contains("cad_script"), qPrintable(shown));

        // The images belong to the open turn, so the next step gets them again in a directory of its own.
        history.append(first.rawAssistantMessage);
        history.append(toolMsg(first.toolCalls.first().id, "{\"ok\":true}"));
        QVERIFY(runChat(client, MockCli::profile(type), history, sampleTools(), {}).ok);
        QCOMPARE(cli.runs().size(), 2);
        QStringList paths;
        for (const QJsonObject &run : cli.runs()) {
            QCOMPARE(run["files"].toArray().size(), 2);
            QCOMPARE(run["files"].toArray().at(0).toObject()["width"].toInt(), 31); // readable while the CLI runs
            paths << run["files"].toArray().at(0).toObject()["path"].toString();
        }
        QVERIFY(paths.at(0) != paths.at(1));
        QTRY_COMPARE(visionDirs(), before);
    }
}

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsSet("AICORE_MOCK_CLI")) return runMockCli(argc, argv);
    QCoreApplication app(argc, argv);
    tst_AiLlmTransport tc;
    return QTest::qExec(&tc, argc, argv);
}
#include "tst_AiLlmTransport.moc"
