#ifndef AIPILOTPROFILEKIT_H
#define AIPILOTPROFILEKIT_H

#include "AiCore_global.h"
#include "intl/AiDrawingProfile.h"
#include "intl/AiRegionalRuleProvider.h"
#include "intl/AiUnitCatalog.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiDeliverableProfileSpec
{
    QString profileId;
    QString displayName;
    QString uiLanguage = QStringLiteral("ru");
    QString documentLocale = QStringLiteral("ru-RU");
    AiUnitProfile unitProfile = AiUnitProfile::MetricIso;
    QString projectionSystem;
    QString classificationSystem;
    AiDrawingStandardProfile drawingProfile;
    AiAuditRuleProfile auditRuleProfile;
    QStringList supportedRequirements;
    QStringList excludedRequirements;
    bool certified = false;
    QString certificationDisclaimer;
};

struct AICORE_EXPORT AiPilotDeliverableResult
{
    bool ok = false;
    QString errorMessage;
    QString docxPath;
    QString dwgPath;
    QString manifestPath;
    QJsonObject manifestJson;
};

class AICORE_EXPORT AiPilotProfileKit
{
public:
    static AiDeliverableProfileSpec internalGostBaselineProfile();
    static AiDeliverableProfileSpec internalEuroPilotProfile();
};

class AICORE_EXPORT AiPilotPackageBuilder
{
public:
    static AiPilotDeliverableResult buildVerifiedDeliverableSet(const AiDeliverableProfileSpec& spec,
                                                                const QJsonObject& projectInput,
                                                                const QString& outputDir);
};

#endif // AIPILOTPROFILEKIT_H
