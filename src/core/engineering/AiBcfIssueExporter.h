#ifndef AIBCFISSUEEXPORTER_H
#define AIBCFISSUEEXPORTER_H

#include "AiCore_global.h"
#include "engineering/AiIfcModelIndex.h"

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiInfoRequirementRule
{
    QString ruleId;
    QString ruleKind; // required_property | property_regex | min_quantity
    QString targetIfcClass;
    QString propertyName;
    QString expectedPattern;
    double minQuantity = 0.0;
    QString severity = QStringLiteral("Error");
};

struct AICORE_EXPORT AiInfoRequirementFinding
{
    QString ruleId;
    QString elementGlobalId;
    QString elementName;
    QString ifcClass;
    QString severity;
    QString message;
    AiVec3d cameraTargetMeters;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiInfoCheckReport
{
    bool ok = false;
    int evaluatedRuleCount = 0;
    int unhandledRuleCount = 0;
    QStringList unhandledRuleIds;
    QStringList unhandledRuleReasons;
    QStringList rulesWithoutElements; // evaluated, but the model has no element of the class
    QList<AiInfoRequirementFinding> findings;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiBcfTopic
{
    QString topicGuid;
    QString title;
    QString description;
    QString author;
    QString topicStatus = QStringLiteral("Open");
    QString priority = QStringLiteral("Normal");
    QString ifcGlobalId;
    QStringList otherIfcGlobalIds; // further elements to select, the second side of a clash
    QDateTime creationDate;        // now when not set
    AiVec3d cameraPositionMeters;
    AiVec3d cameraDirection{0.0, 1.0, 0.0};
    AiVec3d cameraUpVector{0.0, 0.0, 1.0};
};

struct AICORE_EXPORT AiBcfExportResult
{
    bool ok = false;
    QString bcfVersion;
    QString outputPath;
    int exportedTopicCount = 0;
    QStringList archiveParts;
    QString errorMessage;

    QJsonObject toJson() const;
};

class AiBuildingIr;
struct AiInterfaceRequest;

class AICORE_EXPORT AiBcfIssueExporter
{
public:
    static QStringList supportedBcfVersions();
    static QStringList supportedRuleKinds();

    static AiInfoCheckReport checkModelRequirements(const AiIfcModelIndex& index,
                                                    const QList<AiInfoRequirementRule>& rules);

    static AiBcfExportResult exportBcfZip(const QString& outputPath,
                                          const QList<AiBcfTopic>& topics,
                                          const QString& bcfVersion = QStringLiteral("2.1"));

    static AiBcfExportResult exportInterfaceRequestsToBcf(const QString& outputPath,
                                                          const AiBuildingIr& ir,
                                                          const QString& bcfVersion = QStringLiteral("2.1"));

    static bool importInterfaceRequestsFromBcf(const QString& bcfPath,
                                               QList<AiInterfaceRequest>& outRequests,
                                               QString* errOut = nullptr);

    static bool validateBcfZip(const QString& bcfPath,
                               QString* detectedVersionOut = nullptr,
                               QStringList* topicGuidsOut = nullptr,
                               QStringList* selectedIfcGuidsOut = nullptr,
                               QString* errOut = nullptr);
};

#endif // AIBCFISSUEEXPORTER_H
