#ifndef AIIFCSTEPFILE_H
#define AIIFCSTEPFILE_H

// The one ISO 10303-21 reader behind every IFC tool (index, geometry, audit, BOQ, slices), so that all of them
// agree on wrapped records, comments, units and element classes. Internal to AiCore.

#include "engineering/AiIfcModelIndex.h"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMap>
#include <QSet>
#include <QSharedPointer>
#include <QString>
#include <QStringList>

#include <functional>

struct AiStepRecord
{
    int id = 0;
    QString type;     // upper case
    QStringList args; // top-level attributes as written in the file

    QString arg(int i) const { return i < args.size() ? args.at(i) : QString(); }
};

class AiStepFile
{
public:
    struct Options
    {
        int maxEntities = 0; // 0 = no limit
        std::function<bool()> shouldCancel;
    };

    static AiStepFile parse(const QByteArray &bytes, const Options &options);

    QHash<int, AiStepRecord> records;
    QList<int> order; // record ids as they appear in the file: iterate this, not the hash, when order matters

    // Header
    QString schema;
    QString timestamp;
    QString organization;
    QString preprocessor;
    QString originatingSystem;

    // What went wrong while reading
    bool hasDataSection = false;
    bool truncated = false; // no ENDSEC after DATA, or the last record is not finished
    bool entityLimitHit = false;
    bool cancelled = false;
    bool invalidUtf8 = false;
    int malformedRecords = 0;
    QList<int> duplicateIds;

    const AiStepRecord *find(int id) const;
    const AiStepRecord *find(const QString &refArg) const { return find(ref(refArg)); }
    /// Problems of the file itself, in the words shown to the user.
    QStringList warnings() const;

    static QStringList splitArgs(const QString &body);
    static bool isNull(const QString &arg);
    static int ref(const QString &arg);
    static QList<int> refs(const QString &arg);
    static QStringList list(const QString &arg);        // members of an aggregate "(a,b,c)"
    static QString unwrap(const QString &arg);          // IFCLABEL('x') -> 'x'
    static double number(const QString &arg, double fallback = 0.0, bool *ok = nullptr);
    static QString text(const QString &arg);            // decoded string, empty for $ and non-strings
    static bool isTrue(const QString &arg, bool fallback);
    /// Coordinates of an IFCCARTESIANPOINT / IFCDIRECTION, missing z = 0.
    bool vec3(int id, double scale, AiVec3d &out) const;
};

/// Factors from the units of the file to m, m2, m3, rad and kg.
struct AiIfcUnits
{
    double length = 1.0;
    double area = 1.0;
    double volume = 1.0;
    double angle = 1.0;
    double mass = 1.0;
    bool hasLength = false;
    bool hasArea = false;
    bool hasVolume = false;
    bool hasMass = false;
    QString lengthLabel;   // canonical id: mm, cm, dm, m, km, in, ft
    QString error;         // the length unit exists but cannot be resolved: coordinates would be guesses
    QStringList warnings;

    /// The project units: IfcProject -> UnitsInContext -> IfcUnitAssignment.
    static AiIfcUnits resolve(const AiStepFile &file);

    enum class Kind { Length, Area, Volume, Angle, Mass };
    /// Factor of one unit record; false when it is of another kind or cannot be resolved.
    static bool unitFactor(const AiStepFile &file, int unitId, Kind kind, double &factorOut, int depth = 0);
};

/// Totals of the IfcElementQuantity sets of one element in m, m2, m3, kg.
struct AiIfcQuantities
{
    double lengthM = 0.0;
    double areaM2 = 0.0;
    double volumeM3 = 0.0;
    double weightKg = 0.0;
    QMap<QString, QMap<QString, double>> sets; // set -> quantity -> value

    bool guessedAreaUnit = false;   // no unit for areas in the file: square metres assumed
    bool guessedVolumeUnit = false;

    void addSet(const AiStepFile &file, const AiIfcUnits &units, const AiStepRecord &elementQuantity);
};

/// IfcObjectPlacement -> world matrix in metres. Iterative, so the depth of the chain is not limited by the stack.
class AiIfcPlacementResolver
{
public:
    AiIfcPlacementResolver(const AiStepFile &file, double lengthToMeters) : m_file(file), m_scale(lengthToMeters) {}

    AiMat4d resolve(int placementId);
    /// True when a placement of the chain is of a kind that is not supported, so the position is not reliable.
    bool isUnsupported(int placementId) const { return m_unsupported.contains(placementId); }
    AiMat4d axisPlacement(int axisId) const; // IfcAxis2Placement3D / 2D

    QSet<int> missingRefs;
    QSet<int> cycles;

private:
    const AiStepFile &m_file;
    double m_scale;
    QHash<int, AiMat4d> m_cache;
    QSet<int> m_unsupported;
};

enum class AiIfcClassKind
{
    Building,      // subtypes of IfcElement except the two below
    Distribution,  // IfcDistributionElement and subtypes: engineering systems
    Feature,       // openings, projections, voids
    Space,
    SpatialStructure,
    OtherProduct,  // ports, grids, annotations, alignment, structural analysis
    NotProduct
};

/// Class by the IFC2X3 TC1, IFC4 ADD2 and IFC4X3 ADD2 schemas. Upper-case name.
AiIfcClassKind aiIfcClassKind(const QString &ifcClass);
inline bool aiIfcIsElement(const QString &ifcClass)
{
    const AiIfcClassKind k = aiIfcClassKind(ifcClass);
    return k == AiIfcClassKind::Building || k == AiIfcClassKind::Distribution;
}

/// Attributes a record of this class must have. 0 = abstract class, -1 = not in the schema,
/// -2 = the schema (IFC4X1, IFC4X2, ...) is not in the table.
int aiIfcAttributeCount(const QString &schema, const QString &ifcClass);

/// 22 characters of the IFC base64 alphabet, the first one 0..3 (128 bits).
bool aiIfcIsValidGlobalId(const QString &globalId);

#endif // AIIFCSTEPFILE_H
