#ifndef AIMEPGRAPHCALCVERIFIER_H
#define AIMEPGRAPHCALCVERIFIER_H

#include "AiCore_global.h"
#include "engineering/AiCalcRegistry.h"
#include "engineering/AiMepGraphExtractor.h"
#include "intl/AiProfileSeparationGuard.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

enum class AiMepVerificationVerdict
{
    Pass = 0,
    FailDeviation,
    UnverifiableMissingInputs,
    UnverifiableOutOfDomain,
    UnverifiableStaleNorm,
    FailLimit // the value matches the reference, but the calculation itself breaks a limit
};

AICORE_EXPORT QString aiMepVerificationVerdictToString(AiMepVerificationVerdict verdict);

struct AICORE_EXPORT AiMepBranchCalcInput
{
    int componentId = 0;
    QString branchLabel;
    QString procedureId = QStringLiteral("voltage_drop");
    QString calcProfileId; // empty: the registry default
    QJsonObject parameters;
    QMap<QString, QString> inputSources;
    double referenceValue = 0.0;
    bool hasReferenceValue = false;
    QString referenceOutputKey = QStringLiteral("dU_percent");
    QString referenceUnit; // empty: the unit of the calculated output
    double allowedAbsTolerance = 0.05;
    QString referenceSource;
};

struct AICORE_EXPORT AiMepBranchProtocolEntry
{
    int componentId = 0;
    QString branchLabel;
    AiMepVerificationVerdict verdict = AiMepVerificationVerdict::UnverifiableMissingInputs;
    bool passed = false;
    AiCalcResult calcResult;
    AiNormEvaluationResult normCheck;
    double computedValue = 0.0;
    double referenceValue = 0.0;
    double absDeviation = 0.0;
    double allowedAbsTolerance = 0.0;
    QString unit;
    QString referenceSource;
    QStringList highlightHandles;
    QStringList reasons;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiMepVerificationProtocol
{
    bool ok = false;
    bool allBranchesVerifiedPassed = false;
    int passCount = 0;
    int failCount = 0;
    int unverifiableCount = 0;
    QString generatedAtUtcIso;
    AiNormEvaluationResult normEvaluation;
    QList<AiMepBranchProtocolEntry> entries;

    QJsonObject toJson() const;
    QString toMarkdownReport() const;
};

class AICORE_EXPORT AiMepGraphCalcVerifier
{
public:
    static AiMepVerificationProtocol verifyGraph(const AiMepGraphResult& graph,
                                                 const QList<AiMepBranchCalcInput>& branchInputs,
                                                 const AiNormReferenceRecord& normRecord,
                                                 qint64 nowUtcMs = 0);
};

#endif // AIMEPGRAPHCALCVERIFIER_H
