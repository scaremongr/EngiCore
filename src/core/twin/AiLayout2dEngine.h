#ifndef AILAYOUT2DENGINE_H
#define AILAYOUT2DENGINE_H

#include "AiCore_global.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiDatumLine2d
{
    QString id;
    double coordMm = 0.0;
    QString label;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiDatumLevel2d
{
    QString id;
    QString name;
    double elevationMm = 0.0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiDatumGrid2d
{
    QList<AiDatumLine2d> xAxes;
    QList<AiDatumLine2d> yAxes;
    QList<AiDatumLevel2d> levels;
    QString layer = QStringLiteral("IR_Оси");
    bool showBubbles = true;
    bool bubblesBothSides = false;
    double bubbleRadiusPaperMm = 5.0;

    bool isEmpty() const { return xAxes.isEmpty() && yAxes.isEmpty(); }
    bool validate(QString *errOut = nullptr) const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiBoundaryCutout2d
{
    QString id;
    QString kind = QStringLiteral("gap"); // "gap" | "window" | "door" | "opening" | "slot"
    double offsetMm = 0.0;
    double widthMm = 0.0;
    QString mark;
    QString swing;
    QJsonObject meta;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiBoundaryElement2d
{
    QString id;
    QString kind = QStringLiteral("segment"); // "segment" | "rect" | "polygon"
    QString layer = QStringLiteral("IR_Контуры");
    double thicknessMm = 200.0;
    QString hatchPattern;
    QString hatchLayer = QStringLiteral("IR_Штриховка");
    bool solidFill = false;
    AiPoint2dMm startMm;
    AiPoint2dMm endMm;
    AiRectMm boundsMm;
    QList<AiPoint2dMm> verticesMm;
    QList<AiBoundaryCutout2d> cutouts;
    QList<QList<AiPoint2dMm>> resolvedPolygonsMm;
    QJsonObject meta;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiClearanceEnvelope2d
{
    QString id;
    QString ownerId;
    QString hostBoundaryId;
    QString kind = QStringLiteral("arc_sweep"); // "arc_sweep" | "rect_zone"
    QString layer = QStringLiteral("IR_Зазоры");
    AiPoint2dMm pivotMm;
    double radiusMm = 0.0;
    double startAngleDeg = 0.0;
    double sweepAngleDeg = 90.0;
    double leafAngleDeg = 90.0;
    AiRectMm rectMm;
    QJsonObject meta;

    AiRectMm boundingBoxMm() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiClearanceClash2d
{
    QString envelopeAId;
    QString targetBId;
    QString kind; // "envelope_overlap" | "envelope_vs_boundary"
    QString message;
    AiRectMm intersectionMm;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiDimensionChain2d
{
    QString id;
    QString orientation = QStringLiteral("horizontal"); // "horizontal" | "vertical"
    QString side = QStringLiteral("bottom");            // "bottom" | "top" | "left" | "right"
    int tier = 1;                                       // 1 = nearest contour, 2+ = outer tiers
    QList<double> stationsMm;
    QString layer = QStringLiteral("IR_Размеры");
    double resolvedOffsetCoordMm = 0.0;
    double anchorCoordMm = 0.0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiAnnotationItem2d
{
    QString id;
    QString text;
    QString style = QStringLiteral("text"); // "text" | "room_tag" | "callout" | "block_attr"
    QString layer = QStringLiteral("IR_Аннотации");
    AiPoint2dMm preferredPosMm;
    AiPoint2dMm placedPosMm;
    double textHeightPaperMm = 2.5;
    double estimatedWidthMm = 0.0;
    double estimatedHeightMm = 0.0;
    AiRectMm confinementBoundsMm;
    bool hasConfinement = false;
    bool useLeaderIfMoved = false;
    bool moved = false;
    bool collisionFree = true;
    bool hidden = false;
    QJsonObject meta;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiLayoutSpecialElement2d
{
    QString id;
    QString kind; // "stair" | "cross_box" | "symbol"
    QString layer;
    AiRectMm boundsMm;
    QJsonObject props;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiSheetTable2d
{
    QString title;
    QStringList headers;
    QList<double> colWidthsMm;
    QList<QStringList> rows;
    QString dock = QStringLiteral("top_right");

    double estimatedWidthPaperMm() const;
    double estimatedHeightPaperMm() const;
    QJsonObject toJson(const QString &layoutName) const;
};

struct AICORE_EXPORT AiSheetComposition2d
{
    QString preferredFormat = QStringLiteral("AUTO"); // "AUTO" | "A4" | "A3" | "A2" | "A1" | "A0"
    bool landscape = true;
    QString standardsProfile = QStringLiteral("RU_GOST");
    int titleBlockForm = 3;
    double requestedScaleDenom = 0.0; // <= 0 => auto-select
    double dockedTableWidthPaperMm = 0.0;
    double dockedTableHeightPaperMm = 0.0;
    QString sheetName = QStringLiteral("Лист 1");
    QString sheetNumber = QStringLiteral("1");
    QString sheetCode;
    QString drawingTitle;
    QString projectName;
    QString buildingName;
    QString stage;

    // Resolved by SheetComposer
    QString resolvedFormat = QStringLiteral("A3");
    double paperWidthMm = 420.0;
    double paperHeightMm = 297.0;
    double resolvedScaleDenom = 100.0;
    AiRectMm viewportPaperRectMm;
    AiPoint2dMm viewCenterModelMm;
    AiRectMm titleBlockPaperRectMm;

    QJsonObject toGostSheetJson() const;
    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiLayout2dScene
{
    AiDatumGrid2d datumGrid;
    QList<AiBoundaryElement2d> boundaries;
    QList<AiClearanceEnvelope2d> clearances;
    QList<AiDimensionChain2d> dimensionChains;
    QList<AiAnnotationItem2d> annotations;
    QList<AiLayoutSpecialElement2d> specialElements;
    QList<AiSheetTable2d> sheetTables;
    AiSheetComposition2d sheet;

    // Computed outputs
    AiRectMm contentBoundsMm;
    AiRectMm totalBoundsMm;
    QList<AiClearanceClash2d> clearanceClashes;
    int movedAnnotationsCount = 0;
    int unresolvedAnnotationsCount = 0;
    QStringList warnings; ///< what the sheet does not show and what was assumed for it

    QJsonObject toLayoutSceneJson() const;
    QJsonObject toDwgBuilderRequestJson(const QString &outputPath = QString(),
                                        bool alsoRenderPreview = true) const;
    QJsonObject buildSummaryJson() const;
};

struct AICORE_EXPORT AiLayoutZoneSpec2d
{
    QString id;
    double widthMm = 0.0;
    double heightMm = 0.0;
    double clearanceMm = 0.0;
    int rowHint = 0;
    AiRectMm placedBoundsMm;
};

class AICORE_EXPORT AiLayout2dEngine
{
public:
    static bool validateSceneInputs(const AiLayout2dScene &scene, QString *errOut = nullptr);

    static void resolveBoundaries(QList<AiBoundaryElement2d> &boundaries, AiRectMm &contentBoundsOut);

    static QList<AiClearanceClash2d> detectClearanceClashes(
        const QList<AiClearanceEnvelope2d> &envelopes,
        const QList<AiBoundaryElement2d> &boundaries,
        double minPenetrationMm = 35.0);

    static void layoutDimensionChains(QList<AiDimensionChain2d> &chains,
                                      const AiRectMm &contentBoundsMm,
                                      double scaleDenom,
                                      double firstOffsetPaperMm = 12.0,
                                      double tierStepPaperMm = 8.5);

    static void placeAnnotations(QList<AiAnnotationItem2d> &annotations,
                                 const QList<AiBoundaryElement2d> &boundaries,
                                 const QList<AiClearanceEnvelope2d> &clearances,
                                 const QList<AiDimensionChain2d> &dimChains,
                                 double scaleDenom,
                                 const AiSheetOverrides *overrides = nullptr,
                                 const QString &sheetLayoutName = QString(),
                                 int *movedCountOut = nullptr,
                                 int *unresolvedCountOut = nullptr,
                                 const QList<AiLayoutSpecialElement2d> *specialElements = nullptr);

    /// Annotation bounding box in model mm for the current scale (same heuristic as the placer).
    static AiRectMm annotationBoundsMm(const AiAnnotationItem2d &ann, double scaleDenom);

    static void computeSheetComposition(const AiRectMm &totalModelBoundsMm,
                                        AiSheetComposition2d &sheet);

    static bool solveZonePlacement(QList<AiLayoutZoneSpec2d> &zones,
                                   const AiRectMm &container,
                                   double defaultGapMm = 20.0,
                                   QString *errOut = nullptr);

    static bool compose(AiLayout2dScene &scene,
                        const AiSheetOverrides *overrides = nullptr,
                        QString *errOut = nullptr);
};

#endif // AILAYOUT2DENGINE_H
