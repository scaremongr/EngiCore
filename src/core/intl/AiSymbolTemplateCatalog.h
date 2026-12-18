#ifndef AISYMBOLTEMPLATECATALOG_H
#define AISYMBOLTEMPLATECATALOG_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QMap>
#include <QPointF>
#include <QString>
#include <QVector>

struct AICORE_EXPORT AiSymbolDescriptor
{
    QString symbolId;
    QString role;
    QString version;
    QString unitId = QStringLiteral("mm");
    QPointF anchorPoint;
    double physicalWidthMm = 0.0;
    double physicalHeightMm = 0.0;
    QString blockName;
    QString graphicsTag;
    QString licenseTerms;
    bool redistributionAllowed = false;
    QString assetPath;
    QString assetFormat = QStringLiteral("procedural");
    QString standardProfile;
    QJsonObject parameters;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiSymbolPlacement
{
    QString placementId;
    QString role;
    QString preferredSymbolId;
    QPointF worldPositionMeters;
    double rotationDeg = 0.0;
    QJsonObject parameters;
    bool mandatory = true;
};

struct AICORE_EXPORT AiSymbolResolveResult
{
    bool ok = false;
    QString errorCode;
    QString errorMessage;
    bool silentFallbackUsed = false;
    AiSymbolDescriptor symbol;
    QPointF anchorOffsetMeters;
    QPointF resolvedWorldAnchorMeters;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiTemplateImportResult
{
    bool ok = false;
    QString errorCode;
    QString errorMessage;
    QString detectedFormat;
    AiSymbolDescriptor descriptor;

    QJsonObject toJson() const;
};

class AICORE_EXPORT IAiSymbolTemplateProvider
{
public:
    virtual ~IAiSymbolTemplateProvider() = default;
    virtual QString providerId() const = 0;
    virtual QVector<AiSymbolDescriptor> listByRole(const QString& role) const = 0;
    virtual bool findById(const QString& symbolId, AiSymbolDescriptor* out) const = 0;
};

class AICORE_EXPORT AiLocalSymbolTemplateProvider : public IAiSymbolTemplateProvider
{
public:
    explicit AiLocalSymbolTemplateProvider(QString providerId = QStringLiteral("local.symbol_catalog"));

    QString providerId() const override;
    QVector<AiSymbolDescriptor> listByRole(const QString& role) const override;
    bool findById(const QString& symbolId, AiSymbolDescriptor* out) const override;

    bool registerSymbol(const AiSymbolDescriptor& symbol, QString* errorCodeOut = nullptr, QString* errorMessageOut = nullptr);
    AiTemplateImportResult importTemplateAsset(const QString& filePath, const AiSymbolDescriptor& meta);

    static AiLocalSymbolTemplateProvider createBuiltInCatalogForProfile(const QString& standardsProfileId);

private:
    QString m_providerId;
    QVector<AiSymbolDescriptor> m_symbols;
};

class AICORE_EXPORT AiSymbolCatalogResolver
{
public:
    static AiSymbolResolveResult resolvePlacement(const IAiSymbolTemplateProvider& provider,
                                                  const AiSymbolPlacement& placement);

    static AiSymbolResolveResult resolveForProfile(const QString& standardsProfileId,
                                                   const AiSymbolPlacement& placement);

    static QJsonObject toDwgInsertSpec(const AiSymbolResolveResult& resolved,
                                       double scaleDenom = 100.0,
                                       const QString& layer = QString());

    static QMap<QString, int> extractRoleBoq(const QVector<AiSymbolResolveResult>& resolved);
};

#endif // AISYMBOLTEMPLATECATALOG_H
