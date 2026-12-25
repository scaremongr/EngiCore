#ifndef AIPARAMETRIC3DENGINE_H
#define AIPARAMETRIC3DENGINE_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QList>
#include <QString>

#include <array>

struct AICORE_EXPORT AiParametric3dVec3
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct AICORE_EXPORT AiParametric3dPartMesh
{
    QString name;
    QString material;
    QString colorHex;
    QString ifcClass;
    QList<AiParametric3dVec3> vertices;
    QList<std::array<int, 3>> triangles;
    double bboxMin[3] = {0.0, 0.0, 0.0};
    double bboxMax[3] = {0.0, 0.0, 0.0};
    double volumeMm3 = 0.0;
    double surfaceAreaMm2 = 0.0;
    bool isManifold = false;
};

struct AICORE_EXPORT AiParametric3dModel
{
    QString modelName;
    QList<AiParametric3dPartMesh> parts;
    double bboxMin[3] = {0.0, 0.0, 0.0};
    double bboxMax[3] = {0.0, 0.0, 0.0};
    double totalVolumeMm3 = 0.0;
    double totalAreaMm2 = 0.0;
    int totalTriangles = 0;

    QJsonObject toSummaryJson() const;
};

/// Pure-C++20 universal parametric 3D geometry & mesh builder.
/// Units are millimeters (mm). Zero external CAD kernel dependencies.
/// Supports box (with chamfer), cylinder (with bevel), cone/frustum, sphere,
/// extrude (with fillet/taper/bevel & concave ear-clipping), loft (variable
/// cross-sections with arc-length resampling & sharp-edge/apex handling),
/// revolve (partial or full), raw indexed mesh, watertight BSP CSG booleans
/// (union, subtract, intersect), hole (through/blind/chamfer/counterbore),
/// shell, and linear/circular 3D arrays.
class AICORE_EXPORT AiParametric3dEngine
{
public:
    static bool buildFromJson(const QJsonObject &spec,
                              AiParametric3dModel &outModel,
                              QString *errOut = nullptr);

    /// Pure C++20 BSP-tree CSG boolean ("union" | "subtract" | "intersect").
    static bool csgBoolean(const AiParametric3dPartMesh &a,
                           const AiParametric3dPartMesh &b,
                           const QString &op,
                           AiParametric3dPartMesh &outMesh,
                           QString *errOut = nullptr);

    /// Checks closed two-manifold topology (every directed edge has exact opposite twin, positive volume).
    static bool isWatertightManifold(const AiParametric3dPartMesh &mesh);

    static bool exportIfc4(const AiParametric3dModel &model,
                           const QString &outputIfcPath,
                           QString *errOut = nullptr);

    static bool exportAsciiStl(const AiParametric3dModel &model,
                               const QString &outputStlPath,
                               QString *errOut = nullptr);

    static bool exportObj(const AiParametric3dModel &model,
                          const QString &outputObjPath,
                          QString *errOut = nullptr);
};

#endif // AIPARAMETRIC3DENGINE_H
