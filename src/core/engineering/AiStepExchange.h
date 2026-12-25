#ifndef AISTEPEXCHANGE_H
#define AISTEPEXCHANGE_H

#include "AiCore_global.h"
#include "engineering/AiParametric3dEngine.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiStepInspectSummary
{
    QString schema;
    QString description;
    QString unitName = QStringLiteral("MILLIMETRE");
    double unitScaleToMm = 1.0;
    int totalEntities = 0;
    int solidsCount = 0;
    int shellsCount = 0;
    int facesCount = 0;
    int partsCount = 0;
    int assemblyRelationsCount = 0;
    QStringList warnings;
};

/// Pure C++20 ISO-10303-21 STEP AP214 exporter & native reader/converter (S3-05).
/// Zero external dependencies (works without FreeCAD / OpenCASCADE).
/// Exports full AP214 assembly hierarchy (PRODUCT_DEFINITION, NEXT_ASSEMBLY_USAGE_OCCURRENCE,
/// COLOUR_RGB / STYLED_ITEM, SI MILLIMETRE units, FACETED_BREP / CLOSED_SHELL / FACE_OUTER_BOUND /
/// POLY_LOOP / CARTESIAN_POINT) and natively parses STEP AP203/AP214/AP242 files into
/// AiParametric3dModel for inspection and conversion to STL/OBJ/IFC4/2D DWG.
class AICORE_EXPORT AiStepExchange
{
public:
    static bool exportStepAp214(const AiParametric3dModel &model,
                                const QString &outputStepPath,
                                QString *errOut = nullptr);

    static bool importStep(const QString &inputStepPath,
                           AiParametric3dModel &outModel,
                           AiStepInspectSummary *summaryOut = nullptr,
                           QString *errOut = nullptr);

    static bool inspectStepFile(const QString &inputStepPath,
                                QJsonObject &outJson,
                                QString *errOut = nullptr);
};

#endif // AISTEPEXCHANGE_H
