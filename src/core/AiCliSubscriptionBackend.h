#ifndef AICLISUBSCRIPTIONBACKEND_H
#define AICLISUBSCRIPTIONBACKEND_H

#include "AiCore_global.h"
#include "AiLlmClient.h"

#include <QJsonArray>
#include <QList>
#include <QProcess>
#include <QSet>
#include <QString>
#include <QStringList>

/// Adapter and protocol helpers for official subscription CLI tools
/// (Claude Code CLI, OpenAI Codex CLI, Gemini CLI).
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

    static bool isCliProvider(AiProviderType type);
    static QString executableBaseName(AiProviderType type);
    static QString resolveExecutable(AiProviderType type, const QString &customPath = QString());
    static QString cliInstallHint(AiProviderType type);
    static QString loginCommandHint(AiProviderType type);
    static QList<AiModelInfo> loadCodexModelsCache(const QString &overrideCachePath = QString(),
                                                   QStringList *sourcePathsOut = nullptr);
    static QList<AiModelInfo> loadClaudeModelsCache(const QString &overrideConfigPath = QString(),
                                                    QStringList *sourcePathsOut = nullptr);
    static QList<AiModelInfo> loadGeminiModelsCache(const QString &overrideConfigPath = QString(),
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
                                      bool persistentSession = false);
    static QString buildPromptForCli(const QJsonArray &openAiMessages,
                                     const QJsonArray &openAiTools,
                                     bool isTest = false);
    /// QUOTA01: compact incremental prompt for a resumed CLI session. Sends ONLY the new
    /// user/assistant/tool messages and never repeats system instructions or the tool catalog.
    static QString buildDeltaPromptForCli(const QJsonArray &deltaMessages,
                                          bool isTest = false);
    /// Normalize CLI turn token usage into per-turn values. Codex CLI `exec resume --json`
    /// reports cumulative thread totals in `turn.completed.usage`, which must be differenced
    /// so `mLastPromptTokens` reflects the real context window occupancy instead of summing turns.
    static AiTokenUsage normalizeTurnUsage(AiProviderType provider,
                                           bool isResumedTurn,
                                           const AiTokenUsage &rawUsage,
                                           int &cumulativePromptTokensInOut,
                                           int &cumulativeCachedTokensInOut,
                                           int prevTurnPromptTokens);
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
        QString cliSessionId; // Codex thread_id / Claude session_id extracted from stream-json

        struct LineDelta {
            QString textDelta;
            QString reasoningDelta;
        };

        LineDelta feedStdoutLine(const QByteArray &rawLine);
        AiLlmResponse finalizeResponse(int exitCode, const QString &stdErr, const QString &exePath) const;

    private:
        QString filterStreamingToolTags(const QString &chunk);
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
