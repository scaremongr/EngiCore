#ifndef AICOMPONENTLIBRARYREGISTRY_H
#define AICOMPONENTLIBRARYREGISTRY_H

#include "AiCore_global.h"
#include "twin/AiBuildingIr.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <array>

struct AICORE_EXPORT AiComponentPortTemplate
{
    QString idSuffix;
    std::array<double, 3> localOffsetMm{0.0, 0.0, 0.0};
    std::array<double, 3> direction{1.0, 0.0, 0.0};
    QString medium;
    double diameterMm = 0.0;
    double widthMm = 0.0;
    double heightMm = 0.0;
    QJsonObject extra;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiComponentPortTemplate &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiComponentDescriptor
{
    QString componentId;
    QString domain;
    QString kind;
    QString name;
    QString designation;
    QString material;
    QString unit = QStringLiteral("pcs");
    double massKg = 0.0;
    std::array<double, 3> sizeMm{0.0, 0.0, 0.0};
    QString symbol2dBlock;
    QString layer2d;
    QString cad3dShape = QStringLiteral("box");
    QString cad3dRef;
    QString ifcClass;
    QString colorHex;
    QStringList tags;
    QList<AiComponentPortTemplate> portTemplates;
    QString source = QStringLiteral("manifest");
    QJsonObject extra;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiComponentDescriptor &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiComponentExpandReport
{
    int expandedNodes = 0;
    int addedPorts = 0;
    int hostResolvedCount = 0;
    QStringList warnings;
};

/// Domain-neutral registry of parametric engineering components linking 2D DWG blocks/symbols,
/// 3D recipes (build_cad_3d / STEP / IFC), typed ports[], and BOM metadata (W9-R2-03).
/// Optionally merges components exposed by the host application through IAiHostBridge
/// without introducing any dependency on external hosts in AiCore.
class AICORE_EXPORT AiComponentLibraryRegistry
{
public:
    void clear();
    void loadEmbeddedDefaults();

    bool loadManifestFile(const QString &filePath, QString *errOut = nullptr);
    int loadManifestDirectory(const QString &dirPath, QStringList *errorsOut = nullptr);
    void registerComponent(const AiComponentDescriptor &desc);

    bool hasComponent(const QString &componentId, bool includeHost = true) const;
    bool resolveComponent(const QString &componentRef,
                          const QJsonObject &params,
                          AiComponentDescriptor &out,
                          QString *errOut = nullptr,
                          bool includeHost = true) const;
    QList<AiComponentDescriptor> queryComponents(const QString &domain = QString(),
                                                 const QString &kind = QString(),
                                                 const QString &tag = QString(),
                                                 bool includeHost = true) const;

    AiComponentExpandReport expandTwinComponents(AiBuildingIr &ir, bool includeHost = true) const;

    static AiComponentLibraryRegistry createDefaultRegistry();

private:
    QList<AiComponentDescriptor> mComponents;
};

#endif // AICOMPONENTLIBRARYREGISTRY_H
