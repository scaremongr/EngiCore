#ifndef AIMODELTRANSPORT_H
#define AIMODELTRANSPORT_H

#include "AiCore_global.h"
#include "AiLlmClient.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

/// Immutable outbound request envelope sent to an LLM transport (AG01).
struct AICORE_EXPORT AiModelRequest {
    QString requestId;
    AiProviderProfile profile;
    QJsonArray messages;
    QJsonArray tools;
    AiChatOptions options;
    int turnIndex = 0;
    std::function<void(const QString &chunk)> onReasoningDelta;
    std::function<void(const QString &toolName)> onToolCallStarted;

    QJsonObject toJson() const;
};

/// Abstract model transport boundary (live WinHTTP/SSE or offline recorded replay) (AG01).
/// Streaming delta callbacks are strictly for UI display and MUST NEVER trigger tool execution.
class AICORE_EXPORT IAiModelTransport
{
public:
    using StreamTextFn = std::function<void(const QString &chunk)>;
    using FinishedFn = std::function<void(const QString &responseId, const AiLlmResponse &resp)>;

    virtual ~IAiModelTransport() = default;

    virtual bool isOffline() const = 0;
    virtual void sendRequest(const AiModelRequest &req,
                             StreamTextFn onStreamDelta,
                             FinishedFn onFinished) = 0;
    virtual void cancel() = 0;
    /// How the last finished answer was obtained: parameter fallbacks, cache, truncation, images, timings.
    virtual AiTransportMetadata lastTransportMetadata() const { return {}; }
};

/// Live model transport delegating directly to AiLlmClient (zero behavioral change for production UI).
class AICORE_EXPORT AiLiveLlmTransport final : public IAiModelTransport
{
public:
    explicit AiLiveLlmTransport(AiLlmClient *client);

    bool isOffline() const override { return false; }
    void sendRequest(const AiModelRequest &req,
                     StreamTextFn onStreamDelta,
                     FinishedFn onFinished) override;
    void cancel() override;
    AiTransportMetadata lastTransportMetadata() const override { return *mLast; }

private:
    void dropConnections();

    AiLlmClient *mClient = nullptr;
    // Subscriptions of the current request; a cancelled request never emits chatFinished to remove them itself.
    std::shared_ptr<QList<QMetaObject::Connection>> mConnections = std::make_shared<QList<QMetaObject::Connection>>();
    // Shared with the finish handler, which may outlive this object.
    std::shared_ptr<AiTransportMetadata> mLast = std::make_shared<AiTransportMetadata>();
};

/// Single scripted turn in an offline recorded dialogue (AG01).
struct AICORE_EXPORT AiRecordedTurn {
    QString responseId;
    AiLlmResponse response;
    QStringList streamChunks;
    QStringList reasoningChunks;
    bool interruptedMidArgument = false;
    bool duplicateResponseId = false;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiRecordedTurn &out, QString *errOut = nullptr);
};

/// Load/save JSON replay scenario with prompt, attached docs, scripted turns, and expected decisions (AG01).
struct AICORE_EXPORT AiReplayScenario {
    QString scenarioId;
    QString kind; // "read_r12" | "error_recovery" | "policy_refusal" | "waiting_input" | "cancel_mid_run"
    QString userPrompt;
    QStringList expectedToolSequence;
    QString expectedFinalState = QStringLiteral("completed");
    QStringList expectedArtifacts;
    QList<AiRecordedTurn> turns;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiReplayScenario &out, QString *errOut = nullptr);
    static bool loadFromFile(const QString &path, AiReplayScenario &out, QString *errOut = nullptr);
    bool saveToFile(const QString &path, QString *errOut = nullptr) const;
};

/// Deterministic offline transport playing back AiRecordedTurn sequences with zero network access (AG01).
/// Rejects interrupted mid-argument chunks cleanly (ok=false, argumentsParseFailed=true) before any tool executes.
class AICORE_EXPORT AiRecordedLlmTransport final : public IAiModelTransport
{
public:
    explicit AiRecordedLlmTransport(const QList<AiRecordedTurn> &turns = {});
    explicit AiRecordedLlmTransport(const AiReplayScenario &scenario);

    bool isOffline() const override { return true; }
    void setTurns(const QList<AiRecordedTurn> &turns);
    void replaceTurn(int index, const AiRecordedTurn &turn);
    int turnCursor() const { return mCursor; }
    int totalTurns() const { return mTurns.size(); }
    const QList<AiModelRequest> &recordedRequests() const { return mRecordedRequests; }
    const QStringList &emittedStreamChunks() const { return mEmittedStreamChunks; }
    bool wasCancelled() const { return mCancelled; }
    void reset();

    void sendRequest(const AiModelRequest &req,
                     StreamTextFn onStreamDelta,
                     FinishedFn onFinished) override;
    void cancel() override;
    AiTransportMetadata lastTransportMetadata() const override { return mLast; }

private:
    AiTransportMetadata mLast;
    QList<AiRecordedTurn> mTurns;
    int mCursor = 0;
    bool mCancelled = false;
    QList<AiModelRequest> mRecordedRequests;
    QStringList mEmittedStreamChunks;
};

/// Recorded outcome of a single replay execution used for semantic comparison across runs/clients (AG01).
struct AICORE_EXPORT AiReplayRunRecord {
    QString runId;
    qint64 startedAtUtcMs = 0;
    qint64 finishedAtUtcMs = 0;
    QString finalState;
    QStringList executedTools;
    QList<QJsonObject> normalizedToolArgs;
    QStringList decisions;
    QStringList artifacts;
    QJsonObject finalAnswer;
};

/// Semantic comparator tolerating differing timestamps and generated run/step IDs (AG01).
class AICORE_EXPORT AiReplayComparator
{
public:
    static bool compareRuns(const AiReplayRunRecord &expected,
                            const AiReplayRunRecord &actual,
                            QString *diffOut = nullptr);
};

#endif // AIMODELTRANSPORT_H
