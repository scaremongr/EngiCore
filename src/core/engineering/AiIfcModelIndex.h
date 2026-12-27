#ifndef AIIFCMODELINDEX_H
#define AIIFCMODELINDEX_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QSharedPointer>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

class AiStepFile;
struct AiIfcUnits;

enum class AiStepSchemaKind
{
    Ifc2x3 = 0,
    Ifc4,
    Ifc4x3,
    MechanicalStepUnsupported,
    UnknownSchema
};

struct AICORE_EXPORT AiStepSchemaInfo
{
    AiStepSchemaKind kind = AiStepSchemaKind::UnknownSchema;
    QString rawSchema;
    bool isSupportedIfc = false;
    QString errorCode;
    QString diagnosticMessage;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfcParityReport
{
    bool ok = false;
    bool schemaMatch = false;
    bool storeyCountMatch = false;
    bool elementCountMatch = false;
    bool spaceCountMatch = false;
    QString schemaCpp;
    QString schemaCs;
    int storeyCountCpp = 0;
    int storeyCountCs = 0;
    int elementCountCpp = 0;
    int elementCountCs = 0;
    int spaceCountCpp = 0;
    int spaceCountCs = 0;
    QStringList discrepancies;
    QString errorMessage;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiVec3d
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct AICORE_EXPORT AiMat4d
{
    double m[4][4] = {
        {1.0, 0.0, 0.0, 0.0},
        {0.0, 1.0, 0.0, 0.0},
        {0.0, 0.0, 1.0, 0.0},
        {0.0, 0.0, 0.0, 1.0}
    };

    static AiMat4d identity();
    static AiMat4d translation(double tx, double ty, double tz);
    static AiMat4d rotationZ(double degrees);
    static AiMat4d reflectionX();
    static AiMat4d fromAxis2Placement3D(const AiVec3d& origin,
                                         const AiVec3d& axisZ,
                                         const AiVec3d& refDirX,
                                         bool hasAxisZ = true,
                                         bool hasRefDirX = true);
    static AiMat4d fromCartesianTransformOp3D(const AiVec3d& axis1,
                                             const AiVec3d& axis2,
                                             const AiVec3d& axis3,
                                             const AiVec3d& origin,
                                             double scale = 1.0,
                                             bool hasAxis1 = true,
                                             bool hasAxis2 = true,
                                             bool hasAxis3 = false);
    static AiMat4d multiply(const AiMat4d& a, const AiMat4d& b);

    AiVec3d transformPoint(const AiVec3d& p) const;
    AiVec3d origin() const;
};

struct AICORE_EXPORT AiIfcElementAddress
{
    QString fileId;
    QString revisionId;
    int stepId = 0;
    QString globalId;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfcIndexedElement
{
    AiIfcElementAddress address;
    QString ifcClass;
    QString name;
    QString description;
    QString objectType;
    QString tag;
    QString longName;
    QString storeyName;
    QString typeName;
    int typeStepId = 0;
    int placementStepId = 0;
    int parentStepId = 0;              // whole this element is a part of (IfcRelAggregates / IfcRelNests)
    bool placementUnsupported = false; // grid or alignment placement: the position is not reliable
    AiMat4d worldMatrix;
    AiVec3d worldOriginMeters;
    AiVec3d localOriginOffsetMeters;
    QMap<QString, QString> instanceProperties;
    QMap<QString, QString> typeProperties;
    /// Properties by set: the same name may occur in several sets. Set name -> property -> value.
    QMap<QString, QMap<QString, QString>> propertySets;
    QMap<QString, QMap<QString, QString>> typePropertySets;
    double lengthM = 0.0;
    double areaM2 = 0.0;
    double volumeM3 = 0.0;
    double weightKg = 0.0;
    /// Наборы IfcElementQuantity как в файле: имя набора -> имя количества -> значение (м, м2, м3, кг).
    QMap<QString, QMap<QString, double>> quantitySets;
    QStringList systemNames; // инженерные системы (IfcSystem), в которые входит элемент
    QList<int> voidOpeningIds;
    QList<int> filledByIds;

    QMap<QString, QString> effectiveProperties() const;
};

/// IfcSystem / IfcDistributionSystem с составом из IfcRelAssignsToGroup.
struct AICORE_EXPORT AiIfcIndexedSystem
{
    int stepId = 0;
    QString globalId;
    QString ifcClass;
    QString name;
    QString objectType;
    QList<int> memberStepIds;
};

struct AICORE_EXPORT AiIfcIndexedStorey
{
    int stepId = 0;
    QString globalId;
    QString name;
    double elevationM = 0.0; // IfcBuildingStorey.Elevation, or the placement when the attribute is empty
    double worldZM = 0.0;    // where the storey is in the coordinates of the geometry
};

struct AICORE_EXPORT AiIfcLoadOptions
{
    QString fileId;
    QString revisionId;
    int maxEntities = 2000000;
    qint64 maxFileBytes = 512LL * 1024LL * 1024LL;
    std::function<bool()> shouldCancel;
    /// Entrance audit: read what is readable even when the schema is unknown or the length unit cannot be resolved.
    bool diagnosticMode = false;
};

struct AICORE_EXPORT AiIfcLoadDiagnostics
{
    bool ok = false;
    bool cancelled = false;
    bool partialParse = false;
    bool entityLimitHit = false;
    qint64 elapsedMs = 0;
    qint64 estimatedMemoryBytes = 0;
    int entityCount = 0;
    QList<int> missingReferenceIds;
    QStringList duplicateGlobalIds;
    QList<int> placementCycleIds;
    QStringList unknownClasses;
    QMap<QString, int> notIndexedProducts; // products with a shape that no tool uses (terrain, bridge parts), by class
    QStringList warnings;
    QString errorCode;
    QString errorMessage;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiIfcSyntheticCorpus
{
public:
    static bool writeSyntheticIfc2x3(const QString& filePath, QString* errOut = nullptr);
    static bool writeSyntheticIfc4(const QString& filePath, QString* errOut = nullptr);
    static bool writeDefectIfc(const QString& filePath, QString* errOut = nullptr);
    static bool writeMechanicalStepAp214(const QString& filePath, QString* errOut = nullptr);
};

class AICORE_EXPORT AiIfcModelIndex
{
public:
    static AiStepSchemaInfo inspectStepSchema(const QString& filePath);
    static AiIfcParityReport compareCppAndCSharpInspect(const QString& ifcPath);
    static AiIfcModelIndex loadFromFile(const QString& filePath, const AiIfcLoadOptions& options = {});

    bool isOk() const { return m_diagnostics.ok; }
    QString fileId() const { return m_fileId; }
    QString revisionId() const { return m_revisionId; }
    QString schema() const { return m_schema; }
    double lengthToMeters() const { return m_lengthToMeters; }
    QString lengthUnitLabel() const { return m_lengthUnitLabel; }
    AiVec3d siteOriginMeters() const { return m_siteOriginMeters; }
    AiIfcLoadDiagnostics diagnostics() const { return m_diagnostics; }
    QList<QPair<QString, double>> storeys() const { return m_storeys; }
    const QList<AiIfcIndexedStorey>& indexedStoreys() const { return m_indexedStoreys; } // from the lowest up
    const QVector<AiIfcIndexedElement>& elements() const { return m_elements; }

    const QList<AiIfcIndexedSystem>& systems() const { return m_systems; }

    const AiIfcIndexedElement* findByStepId(int stepId) const;
    QList<const AiIfcIndexedElement*> findAllByGlobalId(const QString& globalId) const;

    /// Parsed file and project units shared by all readers; null until a file is loaded.
    const AiStepFile* stepFile() const { return m_stepFile.data(); }
    const AiIfcUnits* units() const { return m_units.data(); }

private:
    QString m_fileId;
    QString m_revisionId;
    QString m_schema;
    double m_lengthToMeters = 1.0;
    QString m_lengthUnitLabel;
    AiVec3d m_siteOriginMeters;
    AiIfcLoadDiagnostics m_diagnostics;
    QList<QPair<QString, double>> m_storeys;
    QVector<AiIfcIndexedElement> m_elements;
    QList<AiIfcIndexedSystem> m_systems;
    QList<AiIfcIndexedStorey> m_indexedStoreys;
    QSharedPointer<const AiStepFile> m_stepFile;
    QSharedPointer<const AiIfcUnits> m_units;
    QHash<int, int> m_stepIdToIndex;
    QHash<QString, QList<int>> m_globalIdToIndices;
};

#endif // AIIFCMODELINDEX_H
