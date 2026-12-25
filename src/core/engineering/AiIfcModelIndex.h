#ifndef AIIFCMODELINDEX_H
#define AIIFCMODELINDEX_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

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
    int placementStepId = 0;
    AiMat4d worldMatrix;
    AiVec3d worldOriginMeters;
    AiVec3d localOriginOffsetMeters;
    QMap<QString, QString> instanceProperties;
    QMap<QString, QString> typeProperties;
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

struct AICORE_EXPORT AiIfcLoadOptions
{
    QString fileId;
    QString revisionId;
    int maxEntities = 2000000;
    qint64 maxFileBytes = 512LL * 1024LL * 1024LL;
    std::function<bool()> shouldCancel;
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
    const QVector<AiIfcIndexedElement>& elements() const { return m_elements; }

    const QList<AiIfcIndexedSystem>& systems() const { return m_systems; }

    const AiIfcIndexedElement* findByStepId(int stepId) const;
    QList<const AiIfcIndexedElement*> findAllByGlobalId(const QString& globalId) const;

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
    QHash<int, int> m_stepIdToIndex;
    QHash<QString, QList<int>> m_globalIdToIndices;
};

#endif // AIIFCMODELINDEX_H
