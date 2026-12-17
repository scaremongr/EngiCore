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
    CoordinateSystemMismatch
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

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiSpatialClashOptions
{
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
    double penetrationDepthMeters = 0.0;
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
