#ifndef AIUNITCATALOG_H
#define AIUNITCATALOG_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

enum class AiUnitProfile
{
    StrictUnambiguous = 0,
    MetricIso,
    ImperialUs,
    ImperialUk
};

enum class AiUnitDimension
{
    Unknown = 0,
    Length,
    Area,
    Volume,
    Mass,
    Power,
    FlowVolumetric,
    FlowMass,
    TemperatureAbs,
    TemperatureDelta,
    Pressure,
    Force,
    Velocity,
    Energy,
    PowerDensity,
    ThermalConductivity
};

struct AICORE_EXPORT AiUnitResolution
{
    bool ok = false;
    bool ambiguous = false;
    bool clarificationRequired = false;
    QString canonicalId;
    QString dimensionId;
    AiUnitDimension dimension = AiUnitDimension::Unknown;
    double toBaseScale = 1.0;
    double baseOffset = 0.0;
    bool isAffineTemperature = false;
    QStringList candidateIds;
    QString error;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiUnitConversionResult
{
    bool ok = false;
    bool ambiguous = false;
    bool clarificationRequired = false;
    double value = 0.0;
    QString fromCanonicalId;
    QString toCanonicalId;
    QString dimensionId;
    QStringList candidateIds;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiUnitCatalog
{
public:
    static QString profileName(AiUnitProfile profile);
    static AiUnitProfile parseProfile(const QString &name, bool *ok = nullptr);
    static QString dimensionName(AiUnitDimension dim);

    static AiUnitResolution resolve(const QString &rawUnit,
                                    AiUnitProfile profile = AiUnitProfile::StrictUnambiguous);

    static AiUnitConversionResult convert(double value,
                                          const QString &fromUnit,
                                          const QString &toUnit,
                                          AiUnitProfile profile = AiUnitProfile::StrictUnambiguous);

    static bool parseArchitecturalLength(const QString &expr,
                                         double *metersOut,
                                         QString *errOut = nullptr);

    static AiUnitResolution resolveCadInsUnits(const QString &insUnitsName,
                                                 AiUnitProfile profile = AiUnitProfile::StrictUnambiguous);

    static AiUnitResolution resolveIfcUnit(const QString &ifcUnitName,
                                             const QString &prefix = QString(),
                                             AiUnitProfile profile = AiUnitProfile::StrictUnambiguous);

    static QStringList canonicalIdsForDimension(AiUnitDimension dim);
};

#endif // AIUNITCATALOG_H
