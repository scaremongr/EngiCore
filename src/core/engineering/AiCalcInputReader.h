#ifndef AICALCINPUTREADER_H
#define AICALCINPUTREADER_H

#include "engineering/AiCalcRegistry.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

// Shared reader of numeric inputs. The rule for every calculation: a value that is present but cannot be read
// is an error that names the field; it is never treated as absent.
namespace AiCalcInput
{

struct AICORE_EXPORT ParsedNumber
{
    enum Status { Ok, Empty, Unreadable, Ambiguous };
    Status status = Empty;
    double value = 0.0;
    QString suffix; // text after the number, normally a unit
};

// "0,85", "1 250,5", "1,234.50" and "2.5E3 kW" are read; "1,250" is ambiguous (1.25 or 1250).
AICORE_EXPORT ParsedNumber parseNumberText(const QString& text);
AICORE_EXPORT ParsedNumber parseNumber(const QJsonValue& value);

// Converts a number that carries its own unit into the unit of the field; false for an incompatible or unknown unit.
AICORE_EXPORT bool convertUnitSuffix(double value, const QString& suffix, const QString& fieldUnit, double* out);

// "cu" / "al", or an empty string for an unknown conductor material.
AICORE_EXPORT QString conductorMaterialId(const QString& text);

// Rounds to the given number of decimals, but keeps at least three significant digits of a small value.
AICORE_EXPORT double roundKeepingSignificance(double value, int decimals);

struct NormalizedInputs
{
    AiCalcStatus status = AiCalcStatus::Ok;
    QString error;
    QJsonObject inputs;              // canonical names, plain numbers in the canonical unit
    QMap<QString, QString> sources;  // canonical name -> source
    QStringList warnings;
};

// procedureId is the canonical registry id; elementType narrows preliminary_structural_sizing.
NormalizedInputs normalizeProcedureInputs(const QString& procedureId,
                                          const QString& elementType,
                                          const QJsonObject& inputs,
                                          const QMap<QString, QString>& inputSources);

} // namespace AiCalcInput

#endif // AICALCINPUTREADER_H
