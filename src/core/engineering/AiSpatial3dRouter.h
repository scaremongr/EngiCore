#ifndef AISPATIAL3DROUTER_H
#define AISPATIAL3DROUTER_H

#include "AiCore_global.h"
#include "twin/AiBuildingIr.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <array>

struct AICORE_EXPORT AiSpatial3dObstacle
{
    QString id;
    std::array<double, 3> minMm{0.0, 0.0, 0.0};
    std::array<double, 3> maxMm{0.0, 0.0, 0.0};
    QString ownerScope;
    bool penetrableBarrier = false;
    double barrierPenalty = 25000.0;
};

struct AICORE_EXPORT AiSpatial3dCorridor
{
    QString id;
    std::array<double, 3> minMm{0.0, 0.0, 0.0};
    std::array<double, 3> maxMm{0.0, 0.0, 0.0};
    double costMultiplier = 0.45;
};

struct AICORE_EXPORT AiSpatial3dConnectionSpec
{
    QString id;
    QString fromPortId;
    QString toPortId;
    QString system;
    QString medium;
    QString kind = QStringLiteral("pipe"); // pipe | duct | cable_tray | conduit
    double diameterMm = 0.0;
    double widthMm = 0.0;
    double heightMm = 0.0;
    double clearanceMm = 25.0;
    double minBendRadiusMm = 0.0;
    double slopePct = 0.0;
    bool allowBarrierPenetration = false;
    QString callerScope;
};

struct AICORE_EXPORT AiSpatial3dRouterRequest
{
    QList<AiSpatial3dObstacle> obstacles;
    QList<AiSpatial3dCorridor> corridors;
    QList<AiTwinPort3d> ports;
    QList<AiSpatial3dConnectionSpec> connections;
    bool includeExistingRoutesAsObstacles = true;
};

struct AICORE_EXPORT AiSpatial3dRouterReport
{
    bool ok = false;
    QString errorCode;
    QString error;
    QList<AiTwinRoute3d> routes;
    QList<AiInterfaceRequest> generatedRequests;
    int routedCount = 0;
    int failedCount = 0;
    int hardClashesCount = 0;
    QStringList warnings;

    QJsonObject toJson() const;
};

/// Domain-neutral orthogonal 3D A* router with priority corridors, clearance inflation,
/// minimum bend radius enforcement, optional gravity slope, and automatic interface_requests[]
/// generation on barrier crossings (W9-R2-01).
class AICORE_EXPORT AiSpatial3dRouter
{
public:
    static void extractEnvironmentFromTwin(const AiBuildingIr &ir,
                                           QList<AiSpatial3dObstacle> &obstaclesOut,
                                           const QString &defaultBarrierOwner = QStringLiteral("struct/walls"),
                                           bool includeExistingRoutes = true);

    static AiSpatial3dRouterReport routeConnections(const AiSpatial3dRouterRequest &request);

    static AiSpatial3dRouterReport routeTwinConnections(const AiBuildingIr &ir,
                                                        const QList<AiSpatial3dConnectionSpec> &connections,
                                                        const QList<AiSpatial3dCorridor> &corridors = {},
                                                        bool allowBarrierPenetration = true,
                                                        const QString &callerScope = QString());
};

#endif // AISPATIAL3DROUTER_H
