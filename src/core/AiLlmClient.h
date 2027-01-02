#ifndef AILLMCLIENT_H
#define AILLMCLIENT_H

#include <QDateTime>
#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <atomic>
#include <functional>
#include <memory>

class QProcess;
class QTemporaryDir;
class QTimer;

/// Supported LLM provider backends (Russian on-prem/cloud + international + local + CLI subscriptions).
enum class AiProviderType {
    Ollama = 0,
    LmStudioOrVllm,
    GigaChat,
    YandexGpt,
    DeepSeek,
    OpenAI,
    AnthropicClaude,
    GoogleGemini,
    OpenRouter,
    CustomOpenAi,
    ClaudeCli,
    CodexCli,
    AntigravityCli
};

enum class AiReasoningEffort {
    Auto = 0, // Provider/model default (no explicit reasoning parameter sent)
    Off,      // Disable thinking/reasoning for fast, economical answers
    Low,      // Low reasoning depth (~1K tokens)
    Medium,   // Balanced reasoning depth (~4K tokens)
    High      // Deep reasoning (~10-12K tokens)
};

struct AiProviderProfile {
    QString id;
    QString displayName;
    AiProviderType provider = AiProviderType::Ollama;
    QString baseUrl;
    QString apiKey;       // API key, or Basic Auth key for GigaChat
    QString model;        // Model name, or gpt://<folder_id>/<model> for YandexGPT
    QString extraParam;   // GigaChat scope (GIGACHAT_API_PERS/B2B/CORP) or Yandex folder_id
    bool ignoreSslErrors = false;
    double temperature = -1.0; // < 0.0 = Auto (omit from API payload so provider/model uses its native default)
    bool supportsVision = true;
    int contextWindowTokens = 0;           // 0 = auto-detect from model / provider
    int maxOutputTokens = 0;               // 0 = provider default (no explicit output cap)
    int discoveredContextWindowTokens = 0; // cached context_length from provider /models or CLI discovery
    bool isCorporate = false;              // Provisioned centrally via admin policy (v_ai_admin_policy)
    bool hasCorporateApiKey = false;       // Shared API key supplied by admin (never shown in plain text or saved locally)
    // Optional admin-defined usage defaults for corporate profiles (-1/0 = keep user setting)
    int defaultReasoningEffort = -1;       // -1=user, 0=Auto, 1=Off, 2=Low, 3=Medium, 4=High
    int defaultEconomyMode = -1;           // -1=user, 0=Off, 1=On
    int defaultToolScope = -1;             // -1=user, 0=All, 1=Auto
    int defaultMaxAgentSteps = 0;          // 0=user, >0=max agent steps
    int defaultPromptCaching = -1;         // -1=user, 0=Off, 1=On
    bool enforceUsageDefaults = false;     // true = lock/override user controls when this corporate profile is active
};

struct AiModelInfo {
    QString id;
    bool supportsVision = false;
    int contextLength = 0; // tokens, 0 = unknown
    bool contextIsGuess = false; // taken from the name, the server has not reported it
    int nativeTools = -1;        // 1 yes, 0 no, -1 not reported
};

struct AiToolCall {
    QString id;
    QString name;
    QJsonObject arguments;
    bool argumentsParseFailed = false;
    QString rawArgumentsSnippet;       // starts with a short correction hint when the call was cut by max_tokens
    bool truncatedByMaxTokens = false; // the output limit was reached inside the arguments
    QString recoveryHint;              // full advice for the model, set together with truncatedByMaxTokens
};

struct AiTokenUsage {
    int promptTokens = 0;
    int completionTokens = 0;
    int cachedTokens = 0;
    int totalTokens = 0;
    double costUsd = -1.0; // >= 0 if reported by provider (e.g. OpenRouter)
};

/// What the transport did to get an answer. Contains no prompts, keys or addresses.
struct AICORE_EXPORT AiTransportMetadata {
    int httpAttempts = 0;
    bool capabilityFallbackUsed = false; // this request was repeated without a parameter the server rejected
    QStringList adaptedParameters;       // adjustments applied, including those learned earlier
    int continuationCount = 0;           // extra requests that finished an answer cut by the output limit
    bool truncatedByMaxTokens = false;
    QString finishReason;                // as reported by the provider, or stream_interrupted
    int cachedTokens = 0;                // prompt tokens served from the provider cache
    int cliVisionFilesCount = 0;         // images handed over to a subscription CLI
    qint64 timeToFirstTokenMs = -1;      // text, reasoning or tool call, whichever came first; -1 without streaming
    qint64 totalMs = -1;
    bool idleTimeout = false;            // the provider went silent and the request was closed

    QJsonObject toJson() const;
    static AiTransportMetadata fromJson(const QJsonObject &obj);
};

struct AiProxyConfig {
    enum Mode {
        SystemAuto = 0, // Use Windows system/PAC proxy automatically
        DirectNoProxy,  // Direct connection (bypass system proxy)
        CustomProxy     // Explicit corporate HTTP/HTTPS proxy (host:port + optional auth)
    };
    int mode = SystemAuto;
    QString hostPort;   // e.g. "proxy.company.local:8080" or "http://10.0.0.1:3128"
    QString username;
    QString password;
    QString bypassList; // semicolon-separated, e.g. "localhost;127.0.0.1;*.local"
};

struct AiChatOptions {
    bool enableStreaming = false;
    bool enablePromptCaching = true;
    AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto;
    int maxOutputTokens = 0; // 0 = use profile.maxOutputTokens / provider default
    bool autoContinueTruncated = true; // finish a text answer cut by the output limit, unless the user set that limit
    // Silence limits of the HTTP stream, any received byte counts as activity. 0 = environment variable
    // AICORE_LLM_FIRST_TOKEN_TIMEOUT_MS / AICORE_LLM_STREAM_IDLE_TIMEOUT_MS or the default.
    int firstTokenTimeoutMs = 0; // while the model has not started to answer or is thinking (300 s, 600 s without streaming)
    int streamIdleTimeoutMs = 0; // between chunks of the answer itself (120 s)
    bool openRouterDenyDataCollection = false; // OpenRouter provider.data_collection = "deny" (opt-in)
    bool openRouterStrictZdr = false;          // OpenRouter provider.zdr = true (Zero Data Retention endpoints only)
    QString requestPurpose = QStringLiteral("chat");
    QList<int> involvedProjectIds;
    bool hasConfidentialRecord = false;
    // QUOTA01: stateful subscription CLI session (Codex/Claude CLI only).
    // cliResumeSessionId resumes a remote CLI session; cliDeltaMessages holds ONLY the new
    // messages/tool results since cliSentMessageCount (the full prompt is never re-sent).
    QString cliResumeSessionId;
    int cliSentMessageCount = 0;
    QJsonArray cliDeltaMessages;
    // Newly unlocked tools added since the last synced CLI turn (appended as delta without resetting the session).
    QJsonArray cliAddedTools;
    bool cliStatefulSession = false;
    // Internal marker set for the single cold fallback attempt after a failed resume.
    bool cliFallbackColdStart = false;
    // Internal: the server demands the reasoning of all earlier turns.
    bool echoAllReasoning = false;
};

/// What is known about one server and model: the user's settings, server metadata and refused requests.
struct AiModelCapabilities {
    bool nativeTools = true; // otherwise tools are described in the prompt and calls are read from the text
    bool systemRole = true;
    bool images = false;
    int contextWindowTokens = 0;
    QString contextWindowSource; // user, server, learned (from an error of the server) or guess (by the name)
    QStringList adjustments;     // everything the server refused, see learnedParameterLimits()
};

struct AiLlmResponse {
    bool ok = false;
    QString error;
    QString content;
    QList<AiToolCall> toolCalls;
    QJsonObject rawAssistantMessage; // Normalized OpenAI-style assistant message for history
    AiTokenUsage usage;
    QString reasoning;               // Optional model chain-of-thought / thinking text (UI-only, not fed back into history)
    QString cliSessionId;            // QUOTA01: remote CLI session id (Codex thread_id / Claude session_id)
    bool cliUsedResumeFallback = false; // QUOTA01 telemetry: resume failed and cold-start fallback was used
    bool truncatedByMaxTokens = false; // the answer (text or the last tool call) hit the output limit
    /// Empty when the model finished by itself. Otherwise the answer is only a part: max_tokens, context_window,
    /// content_filter, refusal, interrupted (the provider stopped), stream_interrupted, or the provider's own word.
    QString incompleteReason;
    bool retryable = false;    // ok=false without any answer: the connection broke or the model returned nothing
    QString unofferedToolCall; // the text contains an explicit call to a tool that was not offered
    QString verbatimContent;           // untrimmed text of a truncated answer, needed to continue it seamlessly
    AiTransportMetadata transport;
};

/// Unified async LLM client supporting OpenAI-compatible APIs, OpenRouter, native GigaChat OAuth2,
/// YandexGPT (Yandex AI Studio), and native Anthropic Claude Messages API.
/// Uses Windows native WinHTTP on Windows so HTTPS/TLS works out-of-the-box without deploying Qt TLS/OpenSSL plugins.
class AICORE_EXPORT AiLlmClient : public QObject
{
    Q_OBJECT
public:
    explicit AiLlmClient(QObject *parent = nullptr);
    ~AiLlmClient() override;

    static QList<AiProviderProfile> builtInPresets();
    static QString providerTypeName(AiProviderType type);
    static AiProviderType providerTypeFromInt(int value);
    static bool isCliSubscriptionProvider(AiProviderType type);
    static QString resolveCliExecutable(AiProviderType type, const QString &customPath = QString());
    static QString cliInstallHint(AiProviderType type);
    static QList<AiModelInfo> defaultCliModels(AiProviderType type);
    static QString reasoningEffortLabel(AiReasoningEffort effort);
    static AiReasoningEffort reasoningEffortFromInt(int value);
    static bool isUnsupportedReasoningError(const QString &errorText);
    static AiModelCapabilities capabilities(const AiProviderProfile &profile);
    /// Request parameters this process has learned not to send to `baseUrl` + `model` (after an HTTP 400 that
    /// went away without them).
    static QStringList learnedParameterLimits(const AiProviderProfile &profile);
    static void resetLearnedParameterLimits();
    static bool looksLikePrematureToolDrop(const QString &assistantText);
    static bool looksLikeSuccessClaim(const QString &assistantText);
    static bool isTransientHttpError(int statusCode, const QByteArray &body);
    static int parseRetryAfterSeconds(const QString &retryAfterHeader,
                                      const QString &rateLimitResetHeader = QString(),
                                      qint64 nowEpochSecs = -1);
    static int computeRetryDelayMs(int attemptIndex,
                                   int statusCode,
                                   int retryAfterSec,
                                   const QByteArray &body = QByteArray());
    /// What the user can do about an error of the model server; empty when nothing certain can be said.
    static QString adviceForError(const QString &error);
    static QString formatHttpErrorForUser(int statusCode,
                                          const QByteArray &body,
                                          const QString &prefix = QString());

    static AiProxyConfig proxyConfig();
    static void setProxyConfig(const AiProxyConfig &cfg);
    static AiProxyConfig loadProxyFromSettings();
    static void saveProxyToSettings(const AiProxyConfig &cfg);
    static bool guessModelSupportsVision(const QString &modelId, AiProviderType provider);
    static int guessModelContextWindow(const QString &modelId, AiProviderType provider);
    static int effectiveContextWindow(const AiProviderProfile &profile);
    /// Successor of a model its provider has shut down, or an empty string.
    static QString replacementForRetiredModel(const AiProviderProfile &profile);

    using ChatTransportOverrideFn = std::function<void(
        const AiProviderProfile &profile,
        const QJsonArray &openAiMessages,
        const QJsonArray &openAiTools,
        const AiChatOptions &options,
        std::function<void(const AiLlmResponse &)> deliver)>;
    /// Installs a client-boundary transport override for recording/replaying identical inputs
    /// without altering caller route selection (UI / Eval).
    void setChatTransportOverride(ChatTransportOverrideFn overrideFn);
    bool hasChatTransportOverride() const { return static_cast<bool>(mChatTransportOverride); }

    void sendChat(const AiProviderProfile &profile,
                  const QJsonArray &openAiMessages,
                  const QJsonArray &openAiTools,
                  const AiChatOptions &options = AiChatOptions{});

    void testConnection(const AiProviderProfile &profile);
    void fetchModels(const AiProviderProfile &profile);
    /// Asks a local server (Ollama, LM Studio, llama.cpp, vLLM) about the loaded model: real window, images, tools.
    /// Other providers are described by what is already known. Ends with capabilitiesDetected().
    void detectCapabilities(const AiProviderProfile &profile);
    /// Adds what one server reply says about the model to info. False when it says nothing.
    static bool readServerDetails(const QByteArray &raw, const QString &model, AiModelInfo &info);
    /// What is known about the model, for the user.
    static QString capabilitySummary(const AiProviderProfile &profile);
    void abort();
    bool isBusy() const;

    // Public static builders & parsers (also covered by automated unit tests)
    static QJsonObject buildOpenAiChatBody(const AiProviderProfile &profile,
                                           const QJsonArray &messages,
                                           const QJsonArray &tools,
                                           bool isTest = false,
                                           const AiChatOptions &options = AiChatOptions{});
    static QJsonObject convertOpenAiToAnthropicBody(const AiProviderProfile &profile,
                                                    const QJsonArray &messages,
                                                    const QJsonArray &tools,
                                                    bool enablePromptCaching = true,
                                                    const AiChatOptions &options = AiChatOptions{});
    /// Index of the last user message that starts a turn, or -1. A rendered sheet attached after a tool result
    /// has the "user" role too, but it continues the open turn.
    static int turnStartIndex(const QJsonArray &openAiMessages);
    /// Marks an answer that hit the output limit. `lastCallIncomplete` means that the provider returned a valid
    /// but partial arguments object. `verbatimText` is the untrimmed answer text.
    static void applyFinishReason(AiLlmResponse &response, const QString &reason, const QString &verbatimText,
                                  bool lastCallIncomplete = false);
    /// Maps the provider's finish/stop reason to AiLlmResponse::incompleteReason.
    static QString incompleteReasonFromFinish(const QString &finishReason);
    /// Chooses the text by the interface language of the host.
    static QString localized(const QString &russian, const QString &english);
    /// What the user should know about an adjustment (see AiModelCapabilities::adjustments); empty for technical ones.
    static QString capabilityNotice(const QString &adjustmentId);
    /// Text for the user about an answer with this incompleteReason, in the interface language.
    static QString incompleteAnswerNote(const QString &incompleteReason);
    static AiLlmResponse parseOpenAiResponse(const QByteArray &raw);
    static AiLlmResponse parseAnthropicResponse(const QByteArray &raw);
    static AiLlmResponse parseOpenAiSseStream(const QByteArray &rawSse);
    static AiLlmResponse parseAnthropicSseStream(const QByteArray &rawSse);

    struct CancelHandle;

signals:
    void streamDelta(const QString &textChunk);
    void streamReasoningDelta(const QString &reasoningChunk);
    void streamToolCallStarted(const QString &toolName);
    void retryScheduled(int attempt, int maxAttempts, int delayMs, int statusCode, const QString &reason);
    void chatFinished(const AiLlmResponse &response);
    void testFinished(bool ok, const QString &message);
    void modelsFetched(bool ok, const QList<AiModelInfo> &models, const QString &error);
    /// contextLength is 0 and nativeTools -1 when the server has not reported them.
    void capabilitiesDetected(const AiModelInfo &info);

private:
    struct HttpResult {
        bool transportOk = false;
        int statusCode = 0;
        QByteArray body;
        QString error;
        int retryAfterSec = -1;
        bool interrupted = false; // headers arrived, but the connection broke before the end of the body
        QString location;         // target of a 3xx answer
    };

    using HttpCallback = std::function<void(const HttpResult &)>;
    using ChunkCallback = std::function<void(const QByteArray &)>;
    using BodyBuilder = std::function<QByteArray()>;
    using StreamFlushCallback = std::function<void()>;

    struct PendingHttpRequest;
    struct ParameterAdaptation;
    struct ChatRun;
    struct StreamProgress;

    void detectNext(const AiProviderProfile &profile, QList<QPair<QString, QByteArray>> requests, AiModelInfo info);
    void sendHttpAsync(const QString &method,
                       const QString &url,
                       const QList<QPair<QString, QString>> &headers,
                       const QByteArray &body,
                       bool ignoreSslErrors,
                       HttpCallback callback,
                       ChunkCallback onChunk = nullptr,
                       int maxRetries = 0,
                       BodyBuilder bodyBuilder = nullptr,
                       StreamFlushCallback onStreamEnd = nullptr,
                       std::shared_ptr<ParameterAdaptation> adaptation = nullptr,
                       std::shared_ptr<StreamProgress> progress = nullptr);
    void dispatchHttpAttempt(const std::shared_ptr<PendingHttpRequest> &req, int attempt);
    /// Decides what follows a finished attempt: parameter adaptation, a delayed retry or the callback.
    void completeHttpAttempt(const std::shared_ptr<PendingHttpRequest> &req, int attempt, const HttpResult &received);
    /// Closes a request whose connection has been silent for longer than allowed.
    void checkStreamActivity();
    /// Empty when the body is complete enough to be parsed, otherwise the error to show.
    static QString interruptedBodyError(const HttpResult &result, bool streamed);
    /// Emits chatFinished, or first asks the model to finish a text cut by the output limit.
    void finishChatRun(const std::shared_ptr<ChatRun> &run, AiLlmResponse response);

    void sendOpenAiCompatible(const AiProviderProfile &profile,
                              const QJsonArray &messages,
                              const QJsonArray &tools,
                              const QString &overrideBearerToken = QString(),
                              bool isTest = false,
                              const AiChatOptions &options = AiChatOptions{},
                              std::shared_ptr<ChatRun> run = nullptr);
    void sendAnthropic(const AiProviderProfile &profile,
                       const QJsonArray &messages,
                       const QJsonArray &tools,
                       bool isTest = false,
                       const AiChatOptions &options = AiChatOptions{},
                       std::shared_ptr<ChatRun> run = nullptr);
    void sendCliSubscription(const AiProviderProfile &profile,
                             const QJsonArray &messages,
                             const QJsonArray &tools,
                             bool isTest = false,
                             const AiChatOptions &options = AiChatOptions{});
    void ensureGigaChatTokenThenRun(const AiProviderProfile &profile,
                                    std::function<void(const QString &token)> onToken,
                                    std::function<void(const QString &err)> onError);

    static QList<AiModelInfo> parseModelsInfo(const QByteArray &raw, AiProviderType provider);

    std::shared_ptr<CancelHandle> mCancelHandle;
    QPointer<QProcess> mActiveCliProcess;
    std::shared_ptr<QTemporaryDir> mCliVisionDir; // images of the running CLI request
    QTimer *mRetryTimer = nullptr;
    std::shared_ptr<PendingHttpRequest> mPendingRetryReq;
    int mPendingRetryAttempt = 0;
    QTimer *mActivityTimer = nullptr;
    std::shared_ptr<PendingHttpRequest> mActiveReq;
    quint64 mRequestGen = 0;
    bool mBusy = false;
    ChatTransportOverrideFn mChatTransportOverride;

    // Cached GigaChat OAuth2 access token
    QString mGigaChatToken;
    QString mGigaChatTokenKeyHash;
    QDateTime mGigaChatTokenExpiryUtc;
};

#endif // AILLMCLIENT_H
