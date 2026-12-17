#ifndef AIIFCMODELINDEX_H
#define AIIFCMODELINDEX_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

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
};

#endif // AIIFCMODELINDEX_H
