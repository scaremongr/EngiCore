#ifndef AIDRAWINGPROFILE_H
#define AIDRAWINGPROFILE_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QMap>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <QVector>

struct AICORE_EXPORT AiDrawingStandardProfile
{
    QString profileId = QStringLiteral("gost_spds_2020");
    QString organizationName;

    double marginLeftMm = 20.0;
    double marginRightMm = 5.0;
    double marginTopMm = 5.0;
    double marginBottomMm = 5.0;

    QMap<QString, QString> layerMap;
    QVector<double> standardScales;
    QMap<QString, QSizeF> paperFormats;
    QString textStyleName = QStringLiteral("GOST_2304");
    QMap<QString, QString> hatchPresets;
    QMap<QString, QStringList> stampFieldAliases;

    QString docxTitlePrefix;
    QString docxDefaultTemplatePath;
    bool docxIncludeGostFrame = true;

    QString standardFamily = QStringLiteral("RU_GOST");
    QString projectionAngle = QStringLiteral("first_angle");
    QString unitSystem = QStringLiteral("metric_mm");
    QString titleBlockStyle = QStringLiteral("gost_form3");

    static AiDrawingStandardProfile gostSpdsDefault();
    static AiDrawingStandardProfile iso5457Default();
    static AiDrawingStandardProfile asmeY14Default(bool architecturalImperial = false);
    static AiDrawingStandardProfile universalDefault();
    static AiDrawingStandardProfile forStandardId(const QString& id, bool* recognizedOut = nullptr);
    static bool fromJson(const QJsonObject& obj, AiDrawingStandardProfile& out, QString* errOut = nullptr);
    QJsonObject toJson() const;

    QJsonObject resolveCanonicalStampFields(const QJsonObject& args, QStringList* usedAliasesOut = nullptr) const;
    QJsonObject applyToDocxBuildArgs(const QJsonObject& args, QStringList* usedAliasesOut = nullptr) const;

    static QJsonObject extractCanonicalStampFieldsFromDocx(const QString& docxPath, QString* errOut = nullptr);
};

#endif // AIDRAWINGPROFILE_H
