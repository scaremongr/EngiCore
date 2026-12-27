#ifndef AIMEPGRAPHEXTRACTOR_H
#define AIMEPGRAPHEXTRACTOR_H

#include "AiCore_global.h"
#include "engineering/AiIfcModelIndex.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiMepSourceSegment
{
    QString segmentId;
    QString sheetHandle;
    QString layer;
    AiVec3d startM;
    AiVec3d endM;
    double diameterOrSection = 0.0;
    bool isDoubleLinePair = false;
    QString doubleLinePairId;

    double lengthMeters() const;
    QJsonObject toJson() const;
};

enum class AiMepConnectorKind
{
    Tee = 0,
    CrossFitting,
    Transition,
    Elbow,
    EquipmentPort
};

AICORE_EXPORT QString aiMepConnectorKindToString(AiMepConnectorKind kind);

struct AICORE_EXPORT AiMepExplicitConnector
{
    QString connectorId;
    QString sheetHandle;
    AiMepConnectorKind kind = AiMepConnectorKind::Tee;
    AiVec3d positionM;
    QString layer;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiMepExtractOptions
{
    double endpointSnapToleranceM = 0.05;
    double designReserveFactor = 1.10;
    int lengthRoundingDecimals = 2;
    bool mergeCrossingWithoutConnector = false;
};

struct AICORE_EXPORT AiMepGraphNode
{
    int nodeId = 0;
    AiVec3d positionM;
    int degree = 0;
    bool isBreakGapEnd = false;
    QString connectorId;
    QStringList attachedSegmentIds;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiMepGraphComponent
{
    int componentId = 0;
    QString layer;
    QList<int> nodeIds;
    QStringList segmentIds;
    QStringList highlightHandles;
    QStringList connectorIds;
    double rawSourceLengthM = 0.0;
    double designAdjustedLengthM = 0.0;
    double roundedDesignLengthM = 0.0;
    double reserveFactor = 1.0;
    int roundingDecimals = 2;
    int branchCount = 0;
    int breakEndCount = 0;
    int crossingWithoutConnectorCount = 0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiMepGraphResult
{
    bool ok = false;
    QString errorMessage;
    QList<AiMepGraphNode> nodes;
    QList<AiMepGraphComponent> components;
    int unlinkedCrossingCount = 0;
    int collapsedDoubleLinePairs = 0;
    QStringList warnings;

    const AiMepGraphComponent* findComponent(int componentId) const;
    QJsonObject toJson() const;
};

class AICORE_EXPORT AiMepGraphExtractor
{
public:
    static AiMepGraphResult extract(const QList<AiMepSourceSegment>& segments,
                                    const QList<AiMepExplicitConnector>& connectors = {},
                                    const AiMepExtractOptions& options = {});
};

#endif // AIMEPGRAPHEXTRACTOR_H
