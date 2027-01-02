#ifndef AICLISUBSCRIPTIONBACKEND_H
#define AICLISUBSCRIPTIONBACKEND_H

#include "AiCore_global.h"
#include "AiLlmClient.h"

#include <QHash>
#include <QJsonArray>
#include <QList>
#include <QProcess>
#include <QSet>
#include <QString>
#include <QStringList>
#include <memory>

class QTemporaryDir;

/// Images of the current turn written to a private temporary directory, because a CLI accepts files only.
/// The directory is deleted together with the last copy of `dir`.
struct AICORE_EXPORT AiCliVisionFiles {
    AiProviderType provider = AiProviderType::ClaudeCli;
    std::shared_ptr<QTemporaryDir> dir;
    QHash<int, QStringList> pathsByMessage; // message index -> one entry per image part, "" if unusable
    QStringList paths;                      // usable absolute paths in prompt order

    QString directory() const;
    bool isEmpty() const { return paths.isEmpty(); }
};

/// Adapter and protocol helpers for official subscription CLI tools
/// (Claude Code CLI, OpenAI Codex CLI, Google Antigravity CLI / agy).
class AICORE_EXPORT AiCliSubscriptionBackend
{
public:
    struct AICORE_EXPORT CliModelDiscoveryResult {
        QList<AiModelInfo> models;
        int discoveredCount = 0;
        QStringList sourcePaths;
    };

    struct AICORE_EXPORT TerminalLoginSpec {
        bool ok = false;
        QString program;
        QStringList arguments;
        QString displayCommand;
        QString error;
        bool cliFound = false;
    };

    using VisionFiles = AiCliVisionFiles;
    static constexpr int kMaxVisionFiles = 8;

    /// Writes data:image/(png|jpeg|webp|gif);base64 parts as vision_turn_<N>_<K>.png (N - message with images,
    /// K - image in it). With `currentTurnOnly` images before the last genuine user question are skipped.
    /// When there are more than kMaxVisionFiles images, the newest are kept.
    static VisionFiles materializeVisionImages(AiProviderType provider,
                                               const QJsonArray &messages,
                                               bool currentTurnOnly);
    /// Tolerant JSON object parser for model output: accepts raw line breaks and tabs inside strings, invalid
    /// escapes such as "D:\Docs" and trailing commas. Never completes a truncated object.
    static bool parseLenientJsonObject(const QString &text, QJsonObject *out);

    static bool isCliProvider(AiProviderType type);
    static QString executableBaseName(AiProviderType type);
    static QString resolveExecutable(AiProviderType type, const QString &customPath = QString());
    static QString cliInstallHint(AiProviderType type);
    static QString loginCommandHint(AiProviderType type);
    static QByteArray formatStdinPayload(AiProviderType type, const QString &prompt);
    static QList<AiModelInfo> parseAntigravityModelsOutput(const QString &stdoutText);
    static QList<AiModelInfo> loadCodexModelsCache(const QString &overrideCachePath = QString(),
                                                   QStringList *sourcePathsOut = nullptr);
    static QList<AiModelInfo> loadClaudeModelsCache(const QString &overrideConfigPath = QString(),
                                                    QStringList *sourcePathsOut = nullptr);
    static QList<AiModelInfo> loadAntigravityModelsCache(const QString &overrideConfigPath = QString(),
                                                         QStringList *sourcePathsOut = nullptr);
    static CliModelDiscoveryResult discoverModels(AiProviderType type,
                                                  const QString &overrideConfigPath = QString());
    static QList<AiModelInfo> defaultModels(AiProviderType type);
    static TerminalLoginSpec buildTerminalLoginSpec(AiProviderType type,
                                                    const QString &customPath = QString());
    static bool launchTerminalLogin(AiProviderType type,
                                    const QString &customPath = QString(),
                                    QString *launchedCommandOut = nullptr,
                                    QString *errorOut = nullptr);

    static QStringList buildArguments(const AiProviderProfile &profile,
                                      bool isTest,
                                      AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto,
                                      const QString &resumeSessionId = QString(),
                                      bool persistentSession = false,
                                      const VisionFiles &vision = VisionFiles());
    static QString buildPromptForCli(const QJsonArray &openAiMessages,
                                     const QJsonArray &openAiTools,
                                     bool isTest = false,
                                     const VisionFiles &vision = VisionFiles());
    /// QUOTA01: compact incremental prompt for a resumed CLI session. Sends ONLY the new
    /// user/assistant/tool messages and any newly unlocked tools, never repeating system instructions
    /// or the already-synced tool catalog.
    static QString buildDeltaPromptForCli(const QJsonArray &deltaMessages,
                                          bool isTest = false,
                                          const QJsonArray &addedTools = QJsonArray(),
                                          const VisionFiles &vision = VisionFiles());
    /// Build a per-tool SHA-256 fingerprint map (tool_name -> compact JSON SHA-256) for stateful CLI resume checks.
    static QHash<QString, QString> computeToolCatalogHashes(const QJsonArray &openAiTools);
    /// Check if `currentTools` is a compatible superset of `syncedToolHashes` (every previously synced tool
    /// still exists with the exact same schema). If compatible, returns true and writes any newly added tools
    /// to `addedToolsOut` (empty if unchanged) and the full updated map to `updatedHashesOut`.
    /// Returns false if any previously synced tool was removed or any schema changed.
    static bool computeAddedToolsForResume(const QHash<QString, QString> &syncedToolHashes,
                                           const QJsonArray &currentTools,
                                           QJsonArray *addedToolsOut = nullptr,
                                           QHash<QString, QString> *updatedHashesOut = nullptr);
    /// Normalize CLI turn token usage into per-turn values. Codex CLI `exec resume --json`
    /// and Antigravity CLI (`agy --conversation`) report cumulative session totals, which must
    /// be differenced so `mLastPromptTokens` reflects real context window occupancy instead of summing turns.
    static AiTokenUsage normalizeTurnUsage(AiProviderType provider,
                                           bool isResumedTurn,
                                           const AiTokenUsage &rawUsage,
                                           int &cumulativePromptTokensInOut,
                                           int &cumulativeCachedTokensInOut,
                                           int prevTurnPromptTokens,
                                           int *cumulativeCompletionTokensInOut = nullptr);
    /// Finds <tool_call>{...}</tool_call> (also without the closing tag at the end of the text), ```tool_call
    /// fences and, when there is nothing else, ```json fences holding {"name", "arguments"}.
    /// Text that lists the tools and explains how to call them with a <tool_call> block.
    static QString textToolProtocol(const QJsonArray &openAiTools);
    /// Position after the JSON object that starts at `pos`, or -1 when it is not closed.
    static int jsonObjectEnd(const QString &text, int pos);
    static QList<AiToolCall> extractToolCallsFromText(const QString &text, QString *cleanTextOut = nullptr);
    static QString formatCliError(AiProviderType type,
                                  const QString &exePath,
                                  int exitCode,
                                  const QString &stdErr,
                                  const QString &stdOut);
    static QString formatCliTimeoutError(AiProviderType type,
                                         const QString &exePath,
                                         const QString &model,
                                         int timeoutMs,
                                         bool isTest,
                                         bool receivedAnyOutput,
                                         const QString &stdErrTail = QString(),
                                         const QString &stdOutTail = QString());

    struct AICORE_EXPORT StreamAccumulator {
        AiProviderType provider = AiProviderType::ClaudeCli;
        QString rawStdout;
        QString accumulatedText;
        QString accumulatedReasoning;
        QString errorText;
        AiTokenUsage usage;
        bool sawStructuredJson = false;
        bool sawTextDelta = false;
        bool sawReasoningDelta = false;
        QSet<QString> streamedTextItemIds;
        QSet<QString> streamedReasoningItemIds;
        bool suppressToolCallStream = false;
        bool insideToolCallTag = false;
        QString streamTagHoldback;
        QString stopReason;   // of the last assistant message, when the CLI reports it
        QString cliSessionId; // Codex thread_id / Claude session_id extracted from stream-json

        struct LineDelta {
            QString textDelta;
            QString reasoningDelta;
        };

        LineDelta feedStdoutLine(const QByteArray &rawLine);
        AiLlmResponse finalizeResponse(int exitCode, const QString &stdErr, const QString &exePath) const;

    private:
        QString filterStreamingToolTags(const QString &chunk);
        // JSON state inside a hidden call: a closing tag within a string is an argument, not the end.
        QString streamCloser;
        int streamJsonDepth = 0;
        bool streamInString = false;
        bool streamEscape = false;
        void mergeUsageObject(const QJsonObject &u);
    };

    /// Configure process channel mode and launch CLI command (wrapping .cmd/.bat with cmd.exe /d /c on Windows).
    static void startCliProcess(QProcess *proc,
                                const QString &exePath,
                                const QStringList &cliArgs);
    /// Kill the running CLI process and any Windows child process tree cleanly.
    static void terminateProcessTree(QProcess *proc);
};

#endif // AICLISUBSCRIPTIONBACKEND_H
