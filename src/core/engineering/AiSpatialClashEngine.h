#ifndef AISPATIALCLASHENGINE_H
#define AISPATIALCLASHENGINE_H

#include "AiCore_global.h"
#include "engineering/AiIfcGeometryProvider.h"

#include <QJsonObject>
#include <QList>
#include <QString>

enum class AiSpatialClashKind
{
    NoClashSeparatedZ = 0,
    ConfirmedHardClash,
    ConfirmedTouchContact,
    ClearanceViolation,
    CandidateUnknownElevation,
    CoordinateSystemMismatch,
    CandidateUnverifiedGeometry // the bounding boxes meet, but the body of at least one element is not known
};

AICORE_EXPORT QString aiSpatialClashKindToString(AiSpatialClashKind kind);

struct AICORE_EXPORT AiSpatialElement
{
    QString elementId;
    QString discipline;
    QString name;
    QString coordinateSystemId = QStringLiteral("PROJECT_LOCAL_M");
    AiAabb3d worldBounds;
    bool hasKnownZ = true;
    QList<AiAabb3d> voidOpenings;
    AiIfcGeometryAccuracy geometryAccuracy = AiIfcGeometryAccuracy::ExactSubset;
    /// Closed body in world metres. Empty: the element is the box worldBounds without voidOpenings.
    QList<AiFace3d> solidFaces;
    /// true: the body could not be read, worldBounds only show where the element is.
    bool boundsOnly = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiSpatialClashOptions
{
    /// Both lists come from one model: an element is not compared with itself and a pair is reported once.
    bool singleModel = false;
    double contactToleranceMeters = 1e-3;
    double clearanceMeters = 0.0;
    bool includeSeparatedZDiagnostics = true;
};

struct AICORE_EXPORT AiSpatialClashFinding
{
    QString elementAId;
    QString disciplineA;
    QString elementBId;
    QString disciplineB;
    QString coordinateSystemA;
    QString coordinateSystemB;
    AiSpatialClashKind kind = AiSpatialClashKind::NoClashSeparatedZ;
    bool isConfirmedClash = false;
    AiAabb3d clashRegion;
    double xyOverlapAreaM2 = 0.0;
    double zSeparationMeters = 0.0;
    double penetrationDepthMeters = 0.0; // thickness of the common body
    double overlapVolumeM3 = 0.0;
    double distanceMeters = 0.0;         // clearance violations: shortest distance between the surfaces
    QString explanation;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiSpatialClashReport
{
    bool ok = false;
    QString errorMessage;
    int broadphaseCandidatesCount = 0;
    int confirmedHardClashCount = 0;
    int confirmedTouchCount = 0;
    int clearanceViolationCount = 0;
    int separatedZCount = 0;
    int unknownElevationCount = 0;
    int coordinateMismatchCount = 0;
    int unverifiedCandidateCount = 0;
    QList<AiSpatialClashFinding> findings;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiSpatialClashEngine
{
public:
    static AiSpatialClashReport checkDisciplines(const QList<AiSpatialElement>& disciplineA,
                                                 const QList<AiSpatialElement>& disciplineB,
                                                 const AiSpatialClashOptions& options = {});
};

#endif // AISPATIALCLASHENGINE_H
