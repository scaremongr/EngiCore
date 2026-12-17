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
    QString viewKind = QStringLiteral("plan");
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
    bool failOnValidationErrors = true;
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
};

#endif // AITWINDWGPROJECTOR_H
