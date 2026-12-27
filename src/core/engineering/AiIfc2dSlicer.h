#ifndef AIIFC2DSLICER_H
#define AIIFC2DSLICER_H

#include "AiCore_global.h"
#include "twin/AiTwinDwgProjector.h"

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiIfcSliceOptions
{
    QStringList views; // "plan", "top", "section", "facade_south"/"front"/"south", "facade_north"/"back"/"north", "facade_east"/"right"/"east", "facade_west"/"left"/"west" (empty => all 6)
    QString storeyName; // for "plan": empty => lowest storey, "ALL" => every storey
    bool hasPlanCutHeightM = false;
    double planCutHeightAboveStoreyM = 1.2;
    QString sectionAxis = QStringLiteral("y"); // "y" | "x"
    bool hasSectionCutCoordM = false;
    double sectionCutCoordM = 0.0;
    QString sectionName = QStringLiteral("1-1");
    QString standardsProfile = QStringLiteral("RU_GOST");
    QString layoutMode = QStringLiteral("multi_sheet"); // "multi_sheet" | "single_sheet"
    QString sheetFormat = QStringLiteral("AUTO");
    double requestedScaleDenom = 0.0;
    QString projectCode;
    QString projectName;
    QString stage; // empty when not given
    QString titleBlockMassText;
    QString titleBlockMaterial;
    int titleBlockForm = 0; // 0 = auto (Form 1 when mass provided for RU_GOST, else Form 3)
    bool hasIncludeHiddenLines = false; // false => auto (true for mechanical parts/details, false for AEC facades)
    bool includeHiddenLines = false;
};

struct AICORE_EXPORT AiIfcSliceResult
{
    bool ok = false;
    QString error;
    QString ifcPath;
    QString dwgPath;
    AiTwinMultiViewBundle bundle;
    int totalSlicedElements = 0;
    int slicedPlansCount = 0;
    int slicedSectionsCount = 0;
    int slicedFacadesCount = 0;
    QStringList warnings;                 // what the views do not show or show approximately
    QMap<QString, int> unsupportedByClass;
    QMap<QString, int> approximatedByClass;
    QMap<QString, int> withoutBodyByClass;
    QMap<QString, int> notDrawnByClass;
    QJsonObject dwgBuildResult;

    QJsonObject toJson() const;
};

/// Deterministic C++20 2D slicer for BIM3D02.
/// Reads any valid OpenBIM IFC2x3/IFC4/IFC4X3 file through AiIfcModelIndex + AiIfcGeometryProvider,
/// slices horizontal floor plans at +cutHeight, vertical architectural sections, and 4 orthogonal facades
/// into Layer 1 AiLayout2dScene views, and exports multi-sheet or single-sheet DWG via AiDwgEngine.
class AICORE_EXPORT AiIfc2dSlicer
{
public:
    static bool sliceIfcToBundle(const QString &ifcFilePath,
                                 const AiIfcSliceOptions &opts,
                                 AiIfcSliceResult &out);

    static bool sliceIfcToDwg(const QString &ifcFilePath,
                              const QString &outputDwgPath,
                              const AiIfcSliceOptions &opts,
                              AiIfcSliceResult &out,
                              bool alsoRenderPreview = true);
};

#endif // AIIFC2DSLICER_H
