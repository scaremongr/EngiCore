#ifndef AIPARAMETRIC3DENGINE_H
#define AIPARAMETRIC3DENGINE_H

#include "AiCore_global.h"
#include "engineering/AiMaterialCatalog.h"

#include <QJsonObject>
#include <QJsonArray>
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
    AiMaterialSpec materialSpec;
    QString colorHex;
    QString ifcClass;
    QList<AiParametric3dVec3> vertices;
    QList<std::array<int, 3>> triangles;
    double bboxMin[3] = {0.0, 0.0, 0.0};
    double bboxMax[3] = {0.0, 0.0, 0.0};
    double volumeMm3 = 0.0;
    double surfaceAreaMm2 = 0.0;
    double densityKgM3 = 7850.0;
    double massKg = 0.0;
    double centerOfMassMm[3] = {0.0, 0.0, 0.0};
    double inertiaTensorKgMm2[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}; // Ixx, Iyy, Izz, Ixy, Ixz, Iyz about CoM
    double principalMomentsKgMm2[3] = {0.0, 0.0, 0.0};             // sorted ascending I1 <= I2 <= I3
    bool isManifold = false;
};

struct AICORE_EXPORT AiParametric3dModel
{
    QString modelName;
    QString primaryMaterialLabel;
    QList<AiParametric3dPartMesh> parts;
    double bboxMin[3] = {0.0, 0.0, 0.0};
    double bboxMax[3] = {0.0, 0.0, 0.0};
    double totalVolumeMm3 = 0.0;
    double totalAreaMm2 = 0.0;
    double totalMassKg = 0.0;
    double centerOfMassMm[3] = {0.0, 0.0, 0.0};
    double inertiaTensorKgMm2[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}; // Ixx, Iyy, Izz, Ixy, Ixz, Iyz about assembly CoM
    double principalMomentsKgMm2[3] = {0.0, 0.0, 0.0};
    int totalTriangles = 0;
    QJsonArray appliedMates;

    QJsonObject toSummaryJson() const;
    QJsonObject massPropertiesJson() const;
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

    /// Recomputes bbox, signed volume, surface area, mass, center of mass, inertia tensor,
    /// and principal moments of inertia for a single part mesh and for an entire assembly.
    static void recomputePartMassProperties(AiParametric3dPartMesh &mesh);
    static void recomputeModelMassProperties(AiParametric3dModel &model);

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
