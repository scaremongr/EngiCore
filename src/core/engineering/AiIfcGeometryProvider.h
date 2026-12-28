#ifndef AIIFCGEOMETRYPROVIDER_H
#define AIIFCGEOMETRYPROVIDER_H

#include "AiCore_global.h"
#include "engineering/AiIfcModelIndex.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

enum class AiIfcGeometryAccuracy
{
    ExactSubset = 0,
    ApproximatedBounding,
    UnsupportedRepresentation,
    MissingRepresentation
};

AICORE_EXPORT QString aiIfcGeometryAccuracyToString(AiIfcGeometryAccuracy accuracy);

struct AICORE_EXPORT AiAabb3d
{
    bool valid = false;
    AiVec3d min;
    AiVec3d max;

    void includePoint(const AiVec3d& p);
    void includeBox(const AiAabb3d& other);
    double volumeM3() const;
    bool intersects(const AiAabb3d& other, double tol = 0.0) const;
    bool intersectsXY(const AiAabb3d& other, double tol = 0.0) const;
    AiAabb3d intersection(const AiAabb3d& other) const;
    bool containsBox(const AiAabb3d& inner, double tol = 1e-4) const;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiFace3d
{
    QList<AiVec3d> vertices; // world-space polygon vertices in meters (CCW outward winding)
    AiVec3d normal;          // unit outward normal in world space
};

struct AICORE_EXPORT AiIfcGeometryOpeningCut
{
    int openingStepId = 0;
    QString openingGlobalId;
    AiAabb3d worldBox;
    double cutVolumeM3 = 0.0;
    QList<AiFace3d> surfaceFaces;
    bool subtracted = false; // false: the shape of the opening or of the element could not be used

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfcElementGeometry
{
    AiIfcElementAddress address;
    QString ifcClass;
    QString name;
    QString representationType;
    AiIfcGeometryAccuracy accuracy = AiIfcGeometryAccuracy::MissingRepresentation;
    bool isOpeningVoid = false;
    bool isMappedReuse = false;
    int mappedSourceStepId = 0;
    bool hasFallbackPlacementMarker = false;
    AiAabb3d worldBounds;
    double grossVolumeM3 = 0.0;
    double openingsVolumeM3 = 0.0;
    double netVolumeM3 = 0.0;
    QList<AiFace3d> surfaceFaces; // body before the openings are cut
    QList<AiFace3d> solidFaces;   // body with the openings cut out: use this for sections, clashes and quantities
    bool hasSolid = false;        // solidFaces enclose the body (closed surface, known position)
    QList<AiIfcGeometryOpeningCut> openings;
    bool hasStyleColor = false;
    double styleR = 0.0;
    double styleG = 0.0;
    double styleB = 0.0;
    QString approximationNote;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfcGeometryProviderReport
{
    bool ok = false;
    QString errorMessage;
    int exactCount = 0;
    int approximatedCount = 0;
    int unsupportedCount = 0;
    int missingCount = 0;
    int mappedReuseCount = 0;
    int openingsSubtractedCount = 0; // elements with at least one opening cut out
    int openingsNotSubtractedCount = 0;
    QMap<QString, int> unsupportedByClass;
    QMap<QString, int> approximatedByClass;
    QMap<QString, int> missingByClass;
    QSet<QString> unsupportedNotes;
    QSet<QString> approximatedNotes;
    QVector<AiIfcElementGeometry> geometries;
    QHash<int, int> stepIdToGeomIndex;
    QHash<QString, int> globalIdToGeomIndex;

    const AiIfcElementGeometry* findByStepId(int stepId) const;
    const AiIfcElementGeometry* findByGlobalId(const QString& globalId) const;
    /// What was not read exactly, with classes and counts, in the words shown to the user.
    QStringList warnings() const;
    QJsonObject industrialCoverageAssessment() const;
    QJsonObject toJson() const;
};

class AICORE_EXPORT AiIfcGeometryProvider
{
public:
    static AiIfcGeometryProviderReport extractFromIfcFile(const QString& filePath,
                                                          const AiIfcModelIndex& index);

    static bool isPointInsideElementSolid(const AiIfcElementGeometry& geom,
                                          const AiVec3d& pointMeters,
                                          double tol = 1e-4);
};

#endif // AIIFCGEOMETRYPROVIDER_H
