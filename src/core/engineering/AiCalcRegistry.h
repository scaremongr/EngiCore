#ifndef AICALCREGISTRY_H
#define AICALCREGISTRY_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiCalcProfile
{
    QString id;
    QString standardRef;
    double threePhaseVoltageV = 400.0;
    double singlePhaseVoltageV = 230.0;
    double rhoCuOhmMm2PerM = 0.0175;
    double rhoAlOhmMm2PerM = 0.0282;
    double defaultCosPhi = 0.85;
    double defaultMaxDropPct = 5.0;

    QJsonObject toJson() const;
};

enum class AiCalcStatus
{
    Ok = 0,
    IncompleteInputs,
    OutOfDomain,
    ContradictoryInputs,
    UnknownProcedure,
    UnknownProfile,
    Cancelled
};

AICORE_EXPORT QString aiCalcStatusToString(AiCalcStatus status);

struct AICORE_EXPORT AiCalcInputValue
{
    QString name;
    double value = 0.0;
    QString unit;
    QString source; // manual | profile_default | model_extracted | derived | assumption
    bool provided = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiCalcProcedureMeta
{
    QString id;
    QString version;
    QString title;
    QString methodologySource;
    QString roundingRule;
    QStringList requiredInputs;
    QStringList optionalInputs;
    QString applicabilityNotes;
    bool isPreliminary = false;
    QString applicabilityDisclaimer;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiCalcResult
{
    bool ok = false;
    AiCalcStatus status = AiCalcStatus::UnknownProcedure;
    QString procedureId;
    QString procedureVersion;
    QString calcProfileId;
    QString methodologySource;
    QString roundingRule;
    QList<AiCalcInputValue> resolvedInputs;
    QMap<QString, double> outputs;
    QMap<QString, QString> outputUnits;
    QJsonObject details;
    bool isPreliminary = false;
    QString applicabilityDisclaimer;
    QStringList missingInputs;
    QStringList warnings;
    QStringList limitViolations; // the subset of warnings that says a checked limit is exceeded
    QString errorMessage;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiCalcRegistry
{
public:
    static bool resolveProfile(const QString& profileId, AiCalcProfile* outProfile);
    static QStringList availableProfiles();
    static QList<AiCalcProcedureMeta> listProcedures();
    static AiCalcResult execute(const QString& procedureId,
                                const QJsonObject& inputs,
                                const QString& profileId = QString(), // empty: gost_29322_2014 (400/230 V)
                                const QMap<QString, QString>& inputSources = {});
};

#endif // AICALCREGISTRY_H
