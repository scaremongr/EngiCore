#ifndef AIIFCSHAPEREADER_H
#define AIIFCSHAPEREADER_H

// IfcRepresentationItem -> solid body in metres. Internal to AiCore.

#include "engineering/AiIfcStepFile.h"
#include "engineering/AiSolidMesh.h"

struct AiIfcShape
{
    AiIfcGeometryAccuracy accuracy = AiIfcGeometryAccuracy::UnsupportedRepresentation;
    AiSolid::Faces faces;   // in the coordinate system of the representation
    double volumeM3 = 0.0;  // exact for arcs, while `faces` follow them with chords
    bool closed = true;     // the faces enclose the body
    int mappedSourceId = 0; // IfcRepresentationMap
    int styledItemId = 0;   // first item with its own colour
    QString type;           // class of the item
    QString note;

    bool hasBody() const { return !faces.isEmpty(); }
};

class AiIfcShapeReader
{
public:
    AiIfcShapeReader(const AiStepFile &file, const AiIfcUnits &units, const QSet<int> &styledItems)
        : m_file(file), m_units(units), m_styled(styledItems), m_axes(file, units.length) {}

    AiIfcShape item(int itemId, int depth = 0);
    AiIfcShape items(const QList<int> &itemIds, int depth = 0);

private:
    struct Curve
    {
        AiSolid::Loop points;     // a closed curve does not repeat its first point
        double arcArea = 0.0;     // area between the arcs and their chords, signed as the outline (about +Z)
        double lengthM = 0.0;
        bool closed = false;
        bool approximate = false; // splines
        QString error;
    };
    struct Outline { AiSolid::Loop loop; double areaM2 = 0.0; }; // counter-clockwise
    struct ProfileRegion { Outline outer; QList<Outline> holes; };
    struct Profile
    {
        QList<ProfileRegion> regions;
        bool approximate = false;
        QString error;
        double area() const;
    };

    Curve curve(int id, int depth = 0);
    Curve conic(const AiStepRecord &r, double from, double to, bool full);
    Curve trimmed(const AiStepRecord &r, int depth);
    Curve spline(const AiStepRecord &r);
    Profile profile(int id, int depth = 0);
    Outline outline(const Curve &c) const;
    Outline roundedOutline(const AiSolid::Loop &corners, const QList<double> &radii) const;

    AiIfcShape extruded(const AiStepRecord &r);
    AiIfcShape revolved(const AiStepRecord &r);
    AiIfcShape sweptDisk(const AiStepRecord &r);
    AiIfcShape primitive(const AiStepRecord &r);
    AiIfcShape faceSet(const AiStepRecord &r);
    AiIfcShape surfaceModel(const AiStepRecord &r);
    AiIfcShape booleanResult(const AiStepRecord &r, int depth);
    AiIfcShape halfSpace(const AiStepRecord &r, const AiAabb3d &around);
    AiIfcShape mapped(const AiStepRecord &r, int depth);
    AiIfcShape fromLoops(QList<QList<AiSolid::Loop>> faces, const QString &type) const;
    bool shellLoops(int shellId, QList<QList<AiSolid::Loop>> &out, QString &error);
    AiMat4d transformOperator(int id) const;
    AiVec3d direction(int id, const AiVec3d &fallback, bool *ok = nullptr) const;
    double num(const AiStepRecord &r, int i) const { return AiStepFile::number(r.arg(i)); }
    double len(const AiStepRecord &r, int i) const { return AiStepFile::number(r.arg(i)) * m_units.length; }

    const AiStepFile &m_file;
    const AiIfcUnits &m_units;
    const QSet<int> &m_styled;
    AiIfcPlacementResolver m_axes;
    QHash<int, AiIfcShape> m_cache;
};

#endif // AIIFCSHAPEREADER_H
