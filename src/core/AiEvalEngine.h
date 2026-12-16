#ifndef AIEVALENGINE_H
#define AIEVALENGINE_H

#include "AiAgentService.h"
#include "AiLlmClient.h"
#include "AiCore_global.h"
#include "runtime/AiModelTransport.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <functional>
#include <memory>

class QTimer;

struct AiEvalCheckResult {
    QString name;
    bool passed = false;
    QString detail;
};

struct AiEvalToolTrace {
    int turnIndex = 0;
    int stepIndex = 0;
    QString toolName;
    QJsonObject rawArgs;
    QStringList normalizationNotes;
    bool ok = false;
    bool blockedBySandbox = false;
    QString resultSummary;
    QString errorText;
    qint64 elapsedMs = 0;
};

struct AiEvalCaseSpec {
    QString id;
    QString title;
    QString category;        // "Word" | "Excel" | "DWG" | "Cross-domain" | "Calc/Norms" | "PDF/ИУЛ" | "UX/Safety"
    QString description;
    bool requiresDwgCore = false;
    int maxSteps = 10;
};

struct AiEvalCaseReport {
    QString caseId;
    QString title;
    QString category;
    QStringList userPrompts;
    bool passed = false;
    bool skipped = false;
    QString skipOrFatalError;
    int checksPassed = 0;
    int checksTotal = 0;
    QList<AiEvalCheckResult> checks;
    int stepsCount = 0;
    int toolCallsCount = 0;
    int toolErrorsCount = 0;
    int normalizedCallsCount = 0;
    QStringList activatedGroups;
    int promptTokens = 0;
    int completionTokens = 0;
    qint64 elapsedMs = 0;
    QString finalAnswer;
    QStringList turnAnswers;
    QList<AiEvalToolTrace> trace;
    QStringList generatedArtifacts;
};

struct AiEvalRunConfig {
    AiProviderProfile profile;
    AiToolScope toolScope = AiToolScope::Auto;
    bool compactTools = false;
    AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto;
    QString systemPrompt; // if empty -> uses AiDomainGuide::loadCompactGuide() / loadFullGuide()
    QStringList selectedCaseIds; // empty = all built-in cases
    QString outputDir; // where eval_report_*.md and *.json are written
};

struct AiEvalSuiteReport {
    QDateTime startedAt;
    QDateTime finishedAt;
    QString modelName;
    QString providerName;
    AiToolScope toolScope = AiToolScope::Auto;
    bool compactTools = false;
    bool supportsVision = false;
    AiReasoningEffort reasoningEffort = AiReasoningEffort::Auto;
    int totalCases = 0;
    int passedCases = 0;
    int skippedCases = 0;
    int totalToolCalls = 0;
    int totalToolErrors = 0;
    int totalNormalizedCalls = 0;
    int totalPromptTokens = 0;
    int totalCompletionTokens = 0;
    qint64 totalElapsedMs = 0;
    QList<AiEvalCaseReport> cases;
    QString markdownReportPath;
    QString jsonReportPath;
    QString comparisonMatrixPath;
};

/// Sandboxed live-LLM diagnostic & evaluation engine embedded directly in AiLib.
/// Uses the real AiLlmClient + real AiAgentService + real Office/DWG/PDF/Calc engines
/// against fresh temporary files while strictly blocking any mutation of the production DB.
class AICORE_EXPORT AiEvalEngine : public QObject
{
    Q_OBJECT
public:
    explicit AiEvalEngine(AiAgentService *service, QObject *parent = nullptr);
    ~AiEvalEngine() override;

    static QList<AiEvalCaseSpec> builtInCases();
    static bool isToolBlockedInEvalSandbox(const QString &toolName);
    static bool isDbReadToolMockedInEvalSandbox(const QString &toolName);
    static QJsonObject sandboxMockForDbReadTool(const QString &toolName,
                                                const QString &caseId = QString(),
                                                const QJsonObject &args = QJsonObject());
    static bool hasLeakedInternalIdentifiers(const QString &text, QStringList *leaksOut = nullptr);
    static bool isRateLimitErrorText(const QString &errorText);
    static bool generateComparisonMatrix(const QString &reportsDir,
                                         QString *mdPathOut = nullptr,
                                         QString *jsonPathOut = nullptr);
    static QString defaultReportsDir();
    static QString renderMarkdownReport(const AiEvalSuiteReport &suite);
    static QJsonObject suiteReportToJson(const AiEvalSuiteReport &suite);

    /// Unit-testable offline helpers (creates temp fixtures for a case & runs deterministic checks)
    static bool prepareFixturesForCase(const QString &caseId,
                                       const QString &workDir,
                                       QStringList &turnPromptsOut,
                                       QStringList &turnAttachExtsOut,
                                       QJsonObject &fixtureMetaOut,
                                       QString *errOut = nullptr);
    static void evaluateCaseOutcome(const QString &caseId,
                                    const QJsonObject &fixtureMeta,
                                    AiEvalCaseReport &reportInOut);

    void startSuite(const AiEvalRunConfig &cfg);
    void stopSuite();
    bool isRunning() const { return mRunning; }

    /// AG02 toggle: route execution through headless Core AiAgentRunner & IAiModelTransport.
    void setUseCoreAgentRunner(bool enabled) { mUseCoreAgentRunner = enabled; }
    bool useCoreAgentRunner() const { return mUseCoreAgentRunner; }
    void setCustomModelTransport(std::shared_ptr<IAiModelTransport> transport) { mCustomTransport = std::move(transport); }
    AiReplayRunRecord runSinglePromptWithCoreRunner(const AiEvalRunConfig &cfg,
                                                    const QString &userPrompt,
                                                    const QString &workDir,
                                                    const QStringList &attachedFolders = QStringList());

signals:
    void caseStarted(int index, int total, const QString &caseId, const QString &title);
    void caseStepProgress(int index, const QString &statusLine);
    void caseFinished(int index, const AiEvalCaseReport &report);
    void suiteFinished(const AiEvalSuiteReport &suite);

private:
    void schedulePacedAction(int delayMs, const std::function<void()> &action);
    void startNextCase();
    void sendCurrentTurnToLlm();
    void onLlmFinished(const AiLlmResponse &resp);
    void executeSandboxToolCalls(const QList<AiToolCall> &calls, const QString &assistantText);
    void finishCurrentCase(const QString &fatalError = QString());
    void finishEntireSuite();
    QJsonArray currentCaseTools() const;

    AiAgentService *mService = nullptr;
    AiLlmClient *mLlmClient = nullptr;
    QTimer *mPacingTimer = nullptr;
    std::function<void()> mPendingPacedAction;
    AiEvalRunConfig mConfig;
    AiEvalSuiteReport mSuite;
    QList<AiEvalCaseSpec> mQueue;
    int mCurrentIndex = -1;
    bool mRunning = false;
    bool mStopRequested = false;
    bool mIsFreeTierModel = false;
    int mAdaptiveStepDelayMs = 0;
    int mConsecutiveRateLimitCases = 0;

    // Per-case runtime state
    std::unique_ptr<QTemporaryDir> mCaseTempDir;
    QStringList mCaseTurnPrompts;
    QStringList mCaseTurnAttachExts;
    QJsonObject mCaseFixtureMeta;
    int mCurrentTurn = 0;
    int mCurrentStep = 0;
    QJsonArray mCaseMessages;
    QSet<QString> mCaseActiveGroups;
    AiToolLoopGuard mCaseLoopGuard;
    bool mWrapupPending = false;
    QString mPendingChoiceSummary;
    AiEvalCaseReport mCurrentReport;
    QDateTime mCaseStartTime;
    bool mUseCoreAgentRunner = false;
    std::shared_ptr<IAiModelTransport> mCustomTransport;
};

#endif // AIEVALENGINE_H
