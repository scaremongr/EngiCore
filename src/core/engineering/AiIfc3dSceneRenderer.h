#ifndef AIIFC3DSCENERENDERER_H
#define AIIFC3DSCENERENDERER_H

#include "AiCore_global.h"
#include "engineering/AiIfcGeometryProvider.h"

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

    static AiIfc3dCamera fromPreset(const QString &presetName);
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
    QList<AiFace3d> surfaceFaces;
    QList<AiAabb3d> openingVoids;
    QList<QList<AiFace3d>> openingFaces;
    QColor styleColor;
    QMap<QString, QString> properties;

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

/// Pure-C++20 + Qt6::Gui software 3D IFC scene renderer (BIM3D03).
/// Requires ZERO OpenGL/GPU drivers and ZERO QtWidgets so headless CLI/Agent/CI environments
/// can render multi-view PNGs for Vision inspection as well as feed embedded UI canvases.
class AICORE_EXPORT AiIfc3dScene
{
public:
    bool loadFromIfcFile(const QString &ifcPath, QString *errOut = nullptr);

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
    QString m_filePath;
    QString m_schema;
    QString m_projectName;
    QList<QPair<QString, double>> m_storeys;
    AiAabb3d m_bounds;
    QList<AiIfc3dElementSummary> m_elements;
};

#endif // AIIFC3DSCENERENDERER_H
