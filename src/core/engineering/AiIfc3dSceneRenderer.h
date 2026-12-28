#ifndef AIIFC3DSCENERENDERER_H
#define AIIFC3DSCENERENDERER_H

#include "AiCore_global.h"
#include "engineering/AiIfcGeometryProvider.h"

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QPointF>
#include <QPolygonF>
#include <QSet>
#include <QString>
#include <QStringList>
#include <vector>

struct AICORE_EXPORT AiIfc3dCamera
{
    QString preset = QStringLiteral("iso_sw");
    double yawDeg = -45.0;   // horizontal azimuth (deg)
    double pitchDeg = 30.0;  // elevation (-89..+89 deg; +89 = top-down)
    double zoom = 1.0;       // 0.1..20.0
    double panX = 0.0;       // screen-space pan fraction (-2..2)
    double panY = 0.0;
    bool perspective = false;
    // Orbit centre. Without a target the camera orbits the centre of the model bounds.
    bool hasTarget = false;
    AiVec3d target;

    static AiIfc3dCamera fromPreset(const QString &presetName);
    QJsonObject toJson() const;
};

/// Straight dimension between two surface points (world metres).
struct AICORE_EXPORT AiIfc3dMeasurement
{
    AiVec3d a;
    AiVec3d b;

    double dx() const;     // |ΔX|, m
    double dy() const;     // |ΔY|, m
    double dz() const;     // |ΔZ|, m
    double length() const; // m
    /// "L = … · ΔX … · ΔY … · ΔZ …"; millimetres for parts, metres for buildings.
    QString toText(bool millimetres) const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfc3dRenderOptions
{
    int widthPx = 1024;
    int heightPx = 768;
    AiIfc3dCamera camera;
    QSet<QString> hiddenStoreys;
    bool showSpaces = false;
    bool showRoof = true;
    bool showWireframeEdges = true;
    bool showAxesAndLegend = true;
    bool darkBackground = false;
    bool clipZEnabled = false;
    double clipZMaxMeters = 1e6;
    bool clipXEnabled = false;
    double clipXMaxMeters = 1e6;
    bool clipYEnabled = false;
    double clipYMaxMeters = 1e6;
    // An inverted plane keeps the half-space above clip?MaxMeters instead of the one below it.
    bool clipZInverted = false;
    bool clipXInverted = false;
    bool clipYInverted = false;
    QSet<QString> hiddenElementIds;    // globalId of components switched off in the tree
    QSet<QString> highlightElementIds; // drawn with a red-orange see-through outline (clashes)
    QList<AiIfc3dMeasurement> measurements;
    QList<AiVec3d> markers;            // single points, e.g. the first pick of a dimension
    bool measurementsInMillimetres = false;
    QString selectedGlobalId;
    QString overlayTitle;
};

struct AICORE_EXPORT AiIfc3dElementSummary
{
    int stepId = 0;
    QString globalId;
    QString ifcClass;
    QString name;
    QString storey;
    AiAabb3d worldBounds;
    QList<AiFace3d> surfaceFaces; // IFC: the body with its openings cut out when hasSolid
    bool hasSolid = false;        // surfaceFaces enclose the body
    QList<AiAabb3d> openingVoids;
    QList<QList<AiFace3d>> openingFaces;
    QColor styleColor;
    QMap<QString, QString> properties;

    // Mesh models (OBJ / STL / JSON) only; empty for IFC elements.
    QString parentName;           // OBJ object owning this group
    QList<QColor> faceColors;     // per-face material colour, aligned with surfaceFaces
    QList<quint32> faceEdgeMasks; // bit k: draw the edge k -> k+1; empty = draw all edges
    bool doubleSided = false;     // exported meshes do not guarantee outward winding

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfc3dHitResult
{
    bool hit = false;
    int elementIndex = -1;
    QString globalId;
    QString ifcClass;
    QString name;
    QString storey;
    AiAabb3d worldBounds;
    QMap<QString, QString> properties;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfc3dSurfacePick
{
    bool hit = false;
    AiVec3d point;  // world metres
    AiVec3d normal;
    int elementIndex = -1;
    QString globalId;
    bool snappedToVertex = false;
};

struct AICORE_EXPORT AiIfc3dClashOptions
{
    double contactToleranceMeters = 1e-3;
    int maxTrianglePairs = 5000000; // denser pairs are reported as not verified by mesh
};

struct AICORE_EXPORT AiIfc3dClash
{
    int elementA = -1; // index in elements()
    int elementB = -1;
    QString globalIdA;
    QString globalIdB;
    QString nameA;
    QString nameB;
    QString classA;
    QString classB;
    AiAabb3d region;                     // overlap of the bounding boxes, world metres
    double penetrationDepthMeters = 0.0; // smallest side of the region
    bool meshVerified = false;           // false: bounding boxes overlap, mesh too dense to verify

    AiVec3d center() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfc3dClashReport
{
    bool ok = false;
    QString message;           // why the check could not run
    QString scope;             // what was compared with what
    int boundingBoxHits = 0;   // hard clashes reported by AiSpatialClashEngine
    int rejectedByMesh = 0;    // of those, solids that do not actually intersect
    QList<AiIfc3dClash> clashes; // deepest first

    QJsonObject toJson() const;
};

/// Pure-C++20 + Qt6::Gui software 3D IFC scene renderer (BIM3D03).
/// Requires ZERO OpenGL/GPU drivers and ZERO QtWidgets so headless CLI/Agent/CI environments
/// can render multi-view PNGs for Vision inspection as well as feed embedded UI canvases.
class AICORE_EXPORT AiIfc3dScene
{
public:
    enum class SourceKind { None, Ifc, Obj, Stl, MeshJson, Step };

    bool loadFromIfcFile(const QString &ifcPath, QString *errOut = nullptr);

    /// Loads .ifc, ISO-10303-21 .step/.stp, Wavefront .obj, ASCII / binary .stl or a JSON assembly (.json) by extension.
    /// A failed load leaves the previously loaded scene untouched.
    bool loadModelFile(const QString &filePath, QString *errOut = nullptr);

    /// OBJ and STL carry no units. Empty = auto (OBJ "units:" comment, otherwise millimetres);
    /// "mm", "cm", "m", "in" force the unit for the next loadModelFile().
    void setMeshUnitOverride(const QString &unit) { m_unitOverride = unit.trimmed().toLower(); }
    QString meshUnit() const { return m_meshUnit; }
    bool meshUnitAssumed() const { return m_meshUnitAssumed; }

    /// True when the .json file is a mesh / parametric assembly rather than other project data.
    static bool isMeshJsonFile(const QString &filePath);

    SourceKind sourceKind() const { return m_sourceKind; }
    bool isMeshModel() const { return m_valid && m_sourceKind != SourceKind::Ifc; }
    QStringList warnings() const { return m_warnings; }

    bool isValid() const { return m_valid; }
    int elementCount() const { return m_elements.size(); }
    QString filePath() const { return m_filePath; }
    QString schema() const { return m_schema; }
    QString projectName() const { return m_projectName; }
    QList<QPair<QString, double>> storeys() const { return m_storeys; }
    AiAabb3d bounds() const { return m_bounds; }
    const QList<AiIfc3dElementSummary> &elements() const { return m_elements; }

    /// Renders a 2D projection image and optionally returns front-sorted hit polygons per element.
    QImage render(const AiIfc3dRenderOptions &opts,
                  QList<QPair<QPolygonF, int>> *hitPolygonsOut = nullptr) const;

    /// Performs 2D screen coordinate hit-test returning the topmost IFC element at pixelPos.
    AiIfc3dHitResult hitTest(const QPointF &pixelPos,
                             const AiIfc3dRenderOptions &opts) const;

    /// World coordinates of the surface under pixelPos, honouring section planes and hidden parts.
    /// With snapPixels > 0 the point snaps to a vertex of the picked face closer than that.
    AiIfc3dSurfacePick pickSurfacePoint(const QPointF &pixelPos,
                                        const AiIfc3dRenderOptions &opts,
                                        double snapPixels = 0.0) const;

    /// Viewport position of a world point for the given camera and size.
    QPointF projectToViewport(const AiVec3d &worldPoint, const AiIfc3dRenderOptions &opts) const;

    /// Same view direction, orbit centre and zoom fitted to region.
    AiIfc3dCamera cameraFocusedOn(const AiAabb3d &region, const AiIfc3dCamera &base) const;

    /// IFC: engineering systems against everything else. Mesh models: every pair of components.
    /// AiSpatialClashEngine finds the candidates, the element meshes confirm or reject them.
    AiIfc3dClashReport findClashes(const AiIfc3dClashOptions &opts = {}) const;

    int indexOfGlobalId(const QString &globalId) const;

    /// Headless batch renderer for Agent Vision: exports PNGs for iso/section/facades into outputDir.
    static QJsonObject renderMultiViewPngs(const QString &ifcPath,
                                           const QString &outputDir,
                                           const QStringList &views,
                                           int widthPx = 1024,
                                           int heightPx = 768,
                                           const AiIfc3dRenderOptions &baseOpts = {});

private:
    QImage renderInternal(const AiIfc3dRenderOptions &opts,
                          QList<QPair<QPolygonF, int>> *hitPolygonsOut,
                          std::vector<int> *elemBufferOut) const;

    bool m_valid = false;
    SourceKind m_sourceKind = SourceKind::None;
    QString m_unitOverride;
    QString m_meshUnit;
    bool m_meshUnitAssumed = false;
    QStringList m_warnings;
    QString m_filePath;
    QString m_schema;
    QString m_projectName;
    QList<QPair<QString, double>> m_storeys;
    AiAabb3d m_bounds;
    QList<AiIfc3dElementSummary> m_elements;
};

#endif // AIIFC3DSCENERENDERER_H
