#ifndef AIREGIONALRULEPROVIDER_H
#define AIREGIONALRULEPROVIDER_H

#include "AiCore_global.h"
#include "AiHostBridge.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

struct AICORE_EXPORT AiAuditRuleProfile
{
    QString profileId;
    QString regionCode;
    double maxBookletFileSizeMb = 0.0;
    bool requireIulSheet = false;
    QStringList requiredStampFields;
    QStringList boqColumns;
    QMap<QString, double> mepVelocityLimitsMs;
    QStringList supportedTemplates;

    static AiAuditRuleProfile neutralDefault();
    static AiAuditRuleProfile russianGost783();
};

struct AICORE_EXPORT AiRuleFinding
{
    QString ruleId;
    QString severity;
    QString message;
    QString profileId;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPackageRuleReport
{
    bool ok = true;
    QString profileId;
    QString regionCode;
    QVector<AiRuleFinding> findings;
    QStringList executedChecks;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiNeutralRuleEngine
{
public:
    static AiPackageRuleReport evaluatePackageRules(const AiAuditRuleProfile& profile,
                                                    const QJsonObject& packageInput);
};

class AICORE_EXPORT AiRussianDeliverablesToolProvider : public IAiToolProvider
{
public:
    QString providerId() const override;
    QStringList supportedTemplates() const;
    QJsonArray toolDefinitions() const override;
    QSet<QString> coreToolNames() const override;
    QHash<QString, QSet<QString>> toolGroups() const override;
    QStringList extraToolGroupOrder() const override;
    QHash<QString, QString> toolGroupDescriptions() const override;
    bool handlesTool(const QString& toolName) const override;
    QJsonObject executeTool(const QString& toolName, const QJsonObject& arguments) override;
};

#endif // AIREGIONALRULEPROVIDER_H
