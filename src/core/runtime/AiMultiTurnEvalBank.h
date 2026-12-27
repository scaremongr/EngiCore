#ifndef AIMULTITURNEVALBANK_H
#define AIMULTITURNEVALBANK_H

#include "AiCore_global.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiModelTransport.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

enum class AiEvalRunMode {
    LocalOffline = 0,
    LiveNetworkConsented
};

/// Single reproducible multi-turn evaluation task in the benchmark bank (AG12).
struct AICORE_EXPORT AiMultiTurnEvalCase {
    using ValidatorFn = std::function<bool(const AiAgentRunner &runner, QString *failureReasonOut)>;

    QString caseId;
    QString title;
    QString prompt;
    QStringList requiredToolCalls;
    QStringList requiredOutputSubstrings;
    ValidatorFn validatorFn;
    int maxAllowedRetries = 2;
    double maxCostUsd = 0.0;
    QString toolCatalogVersion = QStringLiteral("v1");
};

/// Model / tool-schema candidate configuration evaluated against identical scenarios (AG12).
struct AICORE_EXPORT AiEvalCandidateSpec {
    using TransportFactoryFn = std::function<std::shared_ptr<IAiModelTransport>(const QString &caseId)>;

    QString modelLabel;
    QString schemaVariant = QStringLiteral("auto_compact");
    QString toolCatalogVersion = QStringLiteral("v1");
    bool compactTools = true;
    AiToolScope toolScope = AiToolScope::Auto;
    AiEvalRunMode runMode = AiEvalRunMode::LocalOffline;
    bool explicitNetworkConsent = false;
    TransportFactoryFn transportFactory;
};

/// Per-case evaluation outcome enforcing anti-gaming validity checks (AG12).
struct AICORE_EXPORT AiMultiTurnEvalCaseResult {
    QString caseId;
    QString modelLabel;
    QString schemaVariant;
    QString toolCatalogVersion;
    bool passed = false;
    bool resultValid = false;
    double completenessScore = 0.0;
    double score = 0.0;
    bool toolMentionsOnly = false;
    int retries = 0;
    int loopsBlocked = 0;
    double costUsd = 0.0;
    qint64 latencyMs = 0;
    QString denialCode;
    QString failureReason;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiEvalCandidateSummary {
    QString modelLabel;
    QString schemaVariant;
    QString toolCatalogVersion;
    bool refusedWithoutConsent = false;
    QString denialCode;
    int totalCases = 0;
    int passedCases = 0;
    int validResultCases = 0;
    double passRate = 0.0;
    double validityRate = 0.0;
    double avgCompleteness = 0.0;
    double avgScore = 0.0;
    int totalRetries = 0;
    int totalLoopsBlocked = 0;
    double totalCostUsd = 0.0;
    qint64 totalLatencyMs = 0;
    QList<AiMultiTurnEvalCaseResult> caseResults;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiMultiTurnComparisonReport {
    QStringList evaluatedCaseIds;
    QString expectedToolCatalogVersion;
    bool scenariosConsistent = true;
    bool toolVersionsConsistent = true;
    bool parityValid = true;
    QString parityWarning;
    QList<AiEvalCandidateSummary> candidates;

    QJsonObject toJson() const;
};

/// Reproducible multi-turn evaluation harness separating local offline banks from
/// live network runs and comparing models/schemas on identical cases & tool versions (AG12).
/// Anti-gaming: an invalid result scores 0.0 / passed=false even if tool names were invoked or mentioned.
class AICORE_EXPORT AiMultiTurnEvalBank
{
public:
    static QList<AiMultiTurnEvalCase> builtInOfflineSuite(const QString &toolCatalogVersion = QStringLiteral("v1"));

    /// Wave 6 Stream 1 multi-file (8-12 files) project graph & ACI self-recovery benchmark suite.
    static QList<AiMultiTurnEvalCase> wave6ProjectGraphAciSuite(const QString &projectDir,
                                                                const QString &toolCatalogVersion = QStringLiteral("v1"));

    static AiEvalCandidateSummary runCandidate(const QList<AiMultiTurnEvalCase> &cases,
                                               const AiEvalCandidateSpec &candidate,
                                               AiAgentService *toolService,
                                               const AiRunContext &runCtx);

    static AiMultiTurnComparisonReport runComparison(const QList<AiMultiTurnEvalCase> &cases,
                                                     const QList<AiEvalCandidateSpec> &candidates,
                                                     AiAgentService *toolService,
                                                     const AiRunContext &runCtx);

    static QByteArray renderComparisonJson(const AiMultiTurnComparisonReport &report);
    static QString renderComparisonMarkdown(const AiMultiTurnComparisonReport &report);
};

#endif // AIMULTITURNEVALBANK_H
