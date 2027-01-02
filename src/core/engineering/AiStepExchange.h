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
    bool complete = true;               // false: a part of the file was not read, the warnings say what
    int skippedFaces = 0;
    double facetingToleranceMm = 0.0;   // largest distance between a curved surface and its triangles
};

class AiBuildingIr;

/// Pure C++20 ISO-10303-21 STEP AP214 exporter & native reader/converter (S3-05).
/// Zero external dependencies (works without FreeCAD / OpenCASCADE).
/// Exports full AP214 assembly hierarchy (PRODUCT_DEFINITION, NEXT_ASSEMBLY_USAGE_OCCURRENCE,
/// COLOUR_RGB / STYLED_ITEM, materials, SI MILLIMETRE units, FACETED_BREP / BREP_WITH_VOIDS with planar
/// FACE_SURFACE) and natively reads STEP AP203/AP214/AP242 files (planar, cylindrical, conical, spherical,
/// toroidal, swept and B-spline faces, assemblies with placements) into AiParametric3dModel for inspection
/// and conversion to STL/OBJ/IFC4/2D DWG. Whatever is not read is listed in the warnings; a body that is not
/// closed has no volume and no mass.
class AICORE_EXPORT AiStepExchange
{
public:
    static bool exportStepAp214(const AiParametric3dModel &model,
                                const QString &outputStepPath,
                                QString *errOut = nullptr);

    /// W9-R1-03: Builds a watertight 3D assembly model from Layer 1 nodes[], ports[], and routes_3d[].
    static bool buildParametricModelFromTwin(const AiBuildingIr &ir,
                                             AiParametric3dModel &outModel,
                                             QString *errOut = nullptr);

    /// W9-R1-03: Exports a universal twin (mech_assembly_v1 / industrial / generic) directly to STEP AP214.
    static bool exportStepFromTwin(const AiBuildingIr &ir,
                                   const QString &outputStepPath,
                                   QString *errOut = nullptr);

    static bool importStep(const QString &inputStepPath,
                           AiParametric3dModel &outModel,
                           AiStepInspectSummary *summaryOut = nullptr,
                           QString *errOut = nullptr);

    static bool inspectStepFile(const QString &inputStepPath,
                                QJsonObject &outJson,
                                QString *errOut = nullptr);

    /// The result of inspectStepFile for a model that has already been read.
    static QJsonObject summaryJson(const AiParametric3dModel &model, const AiStepInspectSummary &summary);
};

#endif // AISTEPEXCHANGE_H
