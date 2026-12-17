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
    static bool isCliProvider(AiProviderType type);
    static QString executableBaseName(AiProviderType type);
    static QString resolveExecutable(AiProviderType type, const QString &customPath = QString());
    static QString cliInstallHint(AiProviderType type);
    static QList<AiModelInfo> loadCodexModelsCache(const QString &overrideCachePath = QString());
    static QList<AiModelInfo> defaultModels(AiProviderType type);

    static QStringList buildArguments(const AiProviderProfile &profile,
                                      bool isTest,
                                      AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto);
    static QString buildPromptForCli(const QJsonArray &openAiMessages,
                                     const QJsonArray &openAiTools,
                                     bool isTest = false);
    static QList<AiToolCall> extractToolCallsFromText(const QString &text, QString *cleanTextOut = nullptr);
    static QString formatCliError(AiProviderType type,
                                  const QString &exePath,
                                  int exitCode,
                                  const QString &stdErr,
                                  const QString &stdOut);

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
