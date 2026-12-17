#ifndef AIIFCREVISIONDIFFER_H
#define AIIFCREVISIONDIFFER_H

#include "AiCore_global.h"
#include "engineering/AiIfcModelIndex.h"

#include <QJsonObject>
#include <QList>
#include <QString>

enum class AiIfcDiffChangeKind
{
    Added = 0,
    Removed,
    Moved,
    StoreyChanged,
    TypeChanged,
    PropertyChanged,
    QuantityChanged
};

AICORE_EXPORT QString aiIfcDiffChangeKindToString(AiIfcDiffChangeKind kind);

struct AICORE_EXPORT AiIfcPropertyDelta
{
    QString key;
    QString oldValue;
    QString newValue;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfcQuantityDelta
{
    QString quantityName;
    double oldValue = 0.0;
    double newValue = 0.0;
    double delta = 0.0;
    QString unit;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfcIdentityWarning
{
    QString code;
    QString revisionSide;
    QString globalId;
    QList<int> stepIds;
    QString message;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfcDiffEntry
{
    QString globalId;
    QString ifcClass;
    QString name;
    QList<AiIfcDiffChangeKind> changeKinds;
    AiIfcDiffChangeKind primaryKind = AiIfcDiffChangeKind::Added;
    bool hasOldAddress = false;
    AiIfcElementAddress oldAddress;
    bool hasNewAddress = false;
    AiIfcElementAddress newAddress;
    AiVec3d oldOriginMeters;
    AiVec3d newOriginMeters;
    double moveDistanceMeters = 0.0;
    QString oldStorey;
    QString newStorey;
    QString oldType;
    QString newType;
    QList<AiIfcPropertyDelta> propertyDeltas;
    QList<AiIfcQuantityDelta> quantityDeltas;
    bool stepIdRenumbered = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIfcDiffOptions
{
    double positionTolMeters = 1e-3;
    double quantityTol = 1e-4;
    bool trackPropertyChanges = true;
    bool trackQuantityChanges = true;
};

struct AICORE_EXPORT AiIfcDiffReport
{
    bool ok = false;
    QString errorMessage;
    QString oldFileId;
    QString oldRevisionId;
    QString newFileId;
    QString newRevisionId;
    int matchedCount = 0;
    int unchangedCount = 0;
    int stepRenumberedCount = 0;
    int addedCount = 0;
    int removedCount = 0;
    int movedCount = 0;
    int storeyChangedCount = 0;
    int typeChangedCount = 0;
    int propertyChangedCount = 0;
    int quantityChangedCount = 0;
    QList<AiIfcDiffEntry> entries;
    QList<AiIfcIdentityWarning> identityWarnings;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiIfcRevisionDiffer
{
public:
    static AiIfcDiffReport compare(const AiIfcModelIndex& oldRev,
                                   const AiIfcModelIndex& newRev,
                                   const AiIfcDiffOptions& options = {});
};

#endif // AIIFCREVISIONDIFFER_H
