#ifndef AIPROFILESDKKIT_H
#define AIPROFILESDKKIT_H

#include "AiCore_global.h"
#include "intl/AiStandardsPackManager.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

struct AICORE_EXPORT AiProfileScaffoldRequest
{
    QString packId;
    QString version = QStringLiteral("1.0.0");
    QString displayName;
    QString organizationName;
    QString targetMarket;
    QString unitSystem = QStringLiteral("metric_iso");
    QString classificationSystem = QStringLiteral("ISO-Uniclass-Pilot");
    QJsonObject drawingProfileJson;
    QJsonObject auditRulesJson;
    QVector<AiStandardsPackDependency> dependencies;
};

struct AICORE_EXPORT AiProfileScaffoldResult
{
    bool ok = false;
    QString packDir;
    QString fingerprintSha256;
    AiStandardsPackValidationResult validation;
    QString errorMessage;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPackEditionDiff
{
    bool ok = false;
    QString packId;
    QString fromVersion;
    QString toVersion;
    QStringList addedAssets;
    QStringList removedAssets;
    QStringList modifiedAssets;
    QStringList changedDrawingFields;
    QStringList changedRuleFields;
    QString errorMessage;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiProfileSdkKit
{
public:
    static AiProfileScaffoldResult scaffoldProfilePack(const QString& repoRoot,
                                                       const AiProfileScaffoldRequest& req);

    static AiStandardsUpdateStageResult checkPackConflicts(const QString& repoRoot,
                                                           const QVector<AiStandardsPackSelection>& selections);

    static AiPackEditionDiff diffPackEditions(const QString& repoRoot,
                                              const QString& packId,
                                              const QString& fromVersion,
                                              const QString& toVersion);

    static AiStandardsSnapshotLoadResult rollbackToLocalVersion(const QString& repoRoot,
                                                                const QVector<AiStandardsPackSelection>& targetSelections);
};

#endif // AIPROFILESDKKIT_H
