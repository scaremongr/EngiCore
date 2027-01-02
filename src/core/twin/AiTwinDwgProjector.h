#ifndef AITWINDWGPROJECTOR_H
#define AITWINDWGPROJECTOR_H

#include "AiCore_global.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiLayout2dEngine.h"
#include "twin/AiProjectTwinSync.h"

#include <QString>

struct AICORE_EXPORT AiTwinProjectionOptions
{
    QString levelId;
    QString discipline = QStringLiteral("AR");
    QString viewKind = QStringLiteral("plan"); // "plan" | "section" | "facade_south" | "facade_north" | "facade_west" | "facade_east"
    QString sheetFormat = QStringLiteral("AUTO");
    bool landscape = true;
    double requestedScaleDenom = 0.0;
    QString sheetName;
    QString sheetNumber = QStringLiteral("1");
    QString sheetCode;
    QString drawingTitle;
    bool includeRoomExplication = true;
    bool includeOpeningMarks = true;
    bool includeMepPanels = true;
    bool includeMepNetworks = false;
    bool includeStructuralOverlay = false;
    bool failOnValidationErrors = true;

    // CADX02 section & multi-view options
    QString sectionAxis = QStringLiteral("y"); // "y" (parallel to X, shows X axes) | "x" (parallel to Y, shows Y axes)
    bool hasSectionCutCoord = false;
    double sectionCutCoordMm = 0.0;
    QString sectionName = QStringLiteral("1-1");
    QStringList views; // empty => ["section", "facade_south", "facade_north", "facade_west", "facade_east"]
    QString layoutMode = QStringLiteral("multi_sheet"); // "multi_sheet" | "single_sheet"
};

struct AICORE_EXPORT AiTwinProjectedView
{
    QString viewKind;
    QString title;
    QString sheetName;
    double modelOffsetXMm = 0.0;
    AiLayout2dScene scene;
    AiRectMm placedTotalBoundsMm;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiTwinMultiViewBundle
{
    QString standardsProfile = QStringLiteral("RU_GOST");
    QString projectCode;
    QString projectName;
    QString stage;
    QString layoutMode = QStringLiteral("multi_sheet");
    QString preferredSheetFormat = QStringLiteral("AUTO");
    double commonScaleDenom = 100.0;
    QList<AiTwinProjectedView> views;

    QJsonObject toDwgBuilderRequestJson(const QString &outputPath = QString(),
                                        bool alsoRenderPreview = true) const;
    QJsonObject buildSummaryJson() const;
};

class AICORE_EXPORT IAiTwin2dProjector
{
public:
    virtual ~IAiTwin2dProjector() = default;

    virtual QString domainId() const = 0;

    virtual bool project(const AiBuildingIr &ir,
                         const AiTwinProjectionOptions &opts,
                         AiLayout2dScene &sceneOut,
                         const AiSheetOverrides *overrides = nullptr,
                         QString *errOut = nullptr) const = 0;
};

class AICORE_EXPORT AiTwinDwgProjector : public IAiTwin2dProjector
{
public:
    QString domainId() const override;

    bool project(const AiBuildingIr &ir,
                 const AiTwinProjectionOptions &opts,
                 AiLayout2dScene &sceneOut,
                 const AiSheetOverrides *overrides = nullptr,
                 QString *errOut = nullptr) const override;

    static QString resolveDefaultLevelId(const AiBuildingIr &ir);

    static bool projectPlan(const AiBuildingIr &ir,
                            const AiTwinProjectionOptions &opts,
                            AiLayout2dScene &sceneOut,
                            const AiSheetOverrides *overrides = nullptr,
                            QString *errOut = nullptr);

    static bool projectSection(const AiBuildingIr &ir,
                               const AiTwinProjectionOptions &opts,
                               AiLayout2dScene &sceneOut,
                               const AiSheetOverrides *overrides = nullptr,
                               QString *errOut = nullptr);

    static bool projectFacade(const AiBuildingIr &ir,
                              const AiTwinProjectionOptions &opts,
                              const QString &side,
                              AiLayout2dScene &sceneOut,
                              const AiSheetOverrides *overrides = nullptr,
                              QString *errOut = nullptr);

    static bool projectElevationsAndSections(const AiBuildingIr &ir,
                                             const AiTwinProjectionOptions &opts,
                                             AiTwinMultiViewBundle &bundleOut,
                                             const AiSheetOverrides *overrides = nullptr,
                                             QString *errOut = nullptr);
};

class AICORE_EXPORT AiMechAssemblyProjector : public IAiTwin2dProjector
{
public:
    QString domainId() const override;

    static bool isMechDomain(const QString &domain);
    static bool hasRichMechanicalFeatures(const AiBuildingIr &ir);

    bool project(const AiBuildingIr &ir,
                 const AiTwinProjectionOptions &opts,
                 AiLayout2dScene &sceneOut,
                 const AiSheetOverrides *overrides = nullptr,
                 QString *errOut = nullptr) const override;

    static bool projectFrontView(const AiBuildingIr &ir,
                                 const AiTwinProjectionOptions &opts,
                                 AiLayout2dScene &sceneOut,
                                 const AiSheetOverrides *overrides = nullptr,
                                 QString *errOut = nullptr);

    static bool projectSideSectionView(const AiBuildingIr &ir,
                                       const AiTwinProjectionOptions &opts,
                                       AiLayout2dScene &sceneOut,
                                       const AiSheetOverrides *overrides = nullptr,
                                       QString *errOut = nullptr);

    static bool projectAssemblyDrawing(const AiBuildingIr &ir,
                                       const AiTwinProjectionOptions &opts,
                                       AiLayout2dScene &sceneOut,
                                       const AiSheetOverrides *overrides = nullptr,
                                       QString *errOut = nullptr);
};

#endif // AITWINDWGPROJECTOR_H
