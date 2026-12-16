#ifndef AIENGINEERINGTOOLS_H
#define AIENGINEERINGTOOLS_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>

/// Pure C++ engineering utilities for AiLib (zero Python dependency):
///  1. engineeringCalc: deterministic recursive math parser, SI/engineering unit converter,
///     specification/BOQ table sum & VAT verifier, and standard engineering formulas.
///  2. auditNormativeReferences: extracts RF normative references (ГОСТ/СП/СНиП/ПУЭ/СанПиН/ПП РФ/ФЗ)
///     from Word/Excel/PDF/DWG/plain text, flags superseded editions against a built-in registry,
///     and optionally verifies unknown norms online via AiWebTools.
///  3. compareDocumentVersions: structured diff between two versions of Word, Excel, PDF/TXT,
///     or DWG/DXF drawings (layers, block counts, title-block attributes, texts, XRefs).
class AICORE_EXPORT AiEngineeringTools
{
public:
    static bool evaluateExpression(const QString &expr, double *outVal, QString *errOut = nullptr);
    static bool convertUnits(double value,
                             const QString &fromUnit,
                             const QString &toUnit,
                             double *outVal,
                             QString *errOut = nullptr);

    static QJsonObject engineeringCalc(const QJsonObject &args);
    static QJsonObject auditNormativeReferences(const QJsonObject &args);
    static QJsonObject compareDocumentVersions(const QJsonObject &args);

private:
    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);
};

#endif // AIENGINEERINGTOOLS_H
