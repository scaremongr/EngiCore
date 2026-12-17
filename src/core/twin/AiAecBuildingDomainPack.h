#ifndef AIAECBUILDINGDOMAINPACK_H
#define AIAECBUILDINGDOMAINPACK_H

#include "AiCore_global.h"
#include "twin/AiProjectTwin.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiAecPoint2dMm
{
    double xMm = 0.0;
    double yMm = 0.0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiAecRectMm
{
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;

    bool isValid() const;
    double widthMm() const;
    double depthMm() const;
    double areaM2() const;
    QJsonArray toJsonArray() const;
    static bool fromJsonArray(const QJsonArray &arr, AiAecRectMm &out);
};

struct AICORE_EXPORT AiAecAxisAnchor
{
    QString axisX;
    QString axisY;
    double dxMm = 0.0;
    double dyMm = 0.0;
    bool hasDx = false;
    bool hasDy = false;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecAxisAnchor &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecWallType
{
    QString id;
    double thicknessMm = 0.0;
    bool loadBearing = false;
    QString material;
    QString layer;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecWallType &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecWall
{
    QString id;
    QString level;
    QString type;
    AiAecAxisAnchor from;
    AiAecAxisAnchor to;
    QString heightToLevel;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecWall &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecResolvedWall
{
    QString id;
    QString level;
    QString type;
    double thicknessMm = 0.0;
    bool loadBearing = false;
    AiAecPoint2dMm startMm;
    AiAecPoint2dMm endMm;
    double lengthMm = 0.0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiAecOpening
{
    QString id;
    QString mark;
    QString kind; // "window" | "door"
    QString hostWallId;
    double offsetMm = 0.0;
    double widthMm = 0.0;
    double heightMm = 0.0;
    double sillMm = 0.0;
    QString swing;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecOpening &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecShaft
{
    QString id;
    QString kind; // "stair" | "wet_mep"
    QStringList levels;
    AiAecAxisAnchor anchor;
    double widthMm = 0.0;
    double depthMm = 0.0;
    QJsonObject meta;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecShaft &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecRoomBoundsAxes
{
    bool valid = false;
    AiAecAxisAnchor minAnchor;
    AiAecAxisAnchor maxAnchor;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecRoomBoundsAxes &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecRoom
{
    QString id;
    QString number;
    QString name;
    QString level;
    bool hasBoundsMm = false;
    AiAecRectMm boundsMm;
    AiAecRoomBoundsAxes boundsAxes;
    QStringList wallIds;
    double areaM2 = 0.0;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecRoom &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecRoof
{
    bool present = false;
    QString type;
    QString baseLevel;
    double ridgeElevationMm = 0.0;
    double slopeDeg = 0.0;
    double overhangMm = 0.0;
    QString ridgeAxis;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecRoof &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecElectricalGroup
{
    QString id;
    QString name;
    double powerKw = 0.0;
    double voltageV = 230.0;
    QString breaker;
    QString cable;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecElectricalGroup &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecElectricalPanel
{
    QString id;
    QString name;
    QString level;
    QString hostWallId;
    double offsetMm = 0.0;
    double voltageV = 400.0;
    double cosPhi = 0.92;
    double demandFactor = 0.0;
    double maxPowerKw = 0.0;
    QString mainBreaker;
    QString inputCable;
    QList<AiAecElectricalGroup> groups;

    double totalInstalledPowerKw() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecElectricalPanel &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecHeatingSpec
{
    bool present = false;
    double designHeatLossKw = 0.0;
    double boilerKw = 0.0;
    QString boilerRoomId;
    int radiatorsCount = 0;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecHeatingSpec &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAecMep
{
    bool present = false;
    QList<AiAecElectricalPanel> electricalPanels;
    AiAecHeatingSpec heating;

    double totalElectricalPowerKw() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAecMep &out, QString *errOut = nullptr);
};

class AICORE_EXPORT AiAecBuildingModel
{
public:
    QList<AiAecWallType> wallTypes;
    QList<AiAecWall> walls;
    QList<AiAecOpening> openings;
    QList<AiAecShaft> shafts;
    QList<AiAecRoom> rooms;
    AiAecRoof roof;
    AiAecMep mep;
    bool hasTotalAreaM2 = false;
    double totalAreaM2 = 0.0;

    static bool fromTwin(const AiProjectTwin &twin, AiAecBuildingModel &out, QString *errOut = nullptr);
    QJsonObject toDomainDataJson() const;

    const AiAecWallType *findWallType(const QString &id) const;
    const AiAecWall *findWall(const QString &id) const;
    const AiAecOpening *findOpening(const QString &id) const;
    const AiAecShaft *findShaft(const QString &id) const;
    const AiAecRoom *findRoom(const QString &id) const;
    const AiAecElectricalPanel *findPanel(const QString &id) const;

    static bool resolveAnchor(const AiTwinDatums &datums,
                              const AiAecAxisAnchor &anchor,
                              AiAecPoint2dMm &out,
                              QString *errOut = nullptr);
    bool resolveWall(const AiTwinDatums &datums,
                     const AiAecWall &wall,
                     AiAecResolvedWall &out,
                     QString *errOut = nullptr) const;
    bool resolveShaftBounds(const AiTwinDatums &datums,
                            const AiAecShaft &shaft,
                            AiAecRectMm &out,
                            QString *errOut = nullptr) const;
    bool resolveRoomBounds(const AiTwinDatums &datums,
                           const AiAecRoom &room,
                           AiAecRectMm &out,
                           QString *errOut = nullptr) const;

    double totalDeclaredRoomAreaM2() const;
    double totalComputedRoomAreaM2(const AiTwinDatums &datums) const;
    double totalElectricalPowerKw() const;
};

/// Built-in Domain IR pack for AEC / architecture & building systems ("aec_building_v1").
class AICORE_EXPORT AiAecBuildingDomainPack final : public IAiTwinDomainPack
{
public:
    static constexpr const char *kDomainId = "aec_building_v1";

    QString domainId() const override;
    bool validate(const AiProjectTwin &twin,
                  QStringList &errorsOut,
                  QStringList &warningsOut) const override;
    QJsonArray computeDerivedDeltas(const AiProjectTwin &oldTwin,
                                    const AiProjectTwin &newTwin) const override;
    QString formatDomainDigest(const AiProjectTwin &twin) const override;

    void validateStructured(const AiProjectTwin &twin,
                            QList<AiTwinValidationIssue> &errorsOut,
                            QList<AiTwinValidationIssue> &warningsOut) const override;
    QSet<QString> collectDomainEntityIds(const AiProjectTwin &twin) const override;
    void collectDomainDiff(const AiProjectTwin &oldTwin,
                           const AiProjectTwin &newTwin,
                           const QSet<QString> &changedDatumX,
                           const QSet<QString> &changedDatumY,
                           const QSet<QString> &changedDatumZ,
                           const QSet<QString> &changedParamKeys,
                           QStringList &addedOut,
                           QStringList &modifiedOut,
                           QStringList &removedOut,
                           QSet<QString> &changedTokensOut) const override;
    QJsonObject buildDomainInspectSummary(const AiProjectTwin &twin,
                                          bool includeResolvedGeometry) const override;
    bool recognizesSemanticPrefix(const QString &semanticId) const override;
    bool hasSemanticTarget(const AiProjectTwin &twin,
                           const QString &semanticId) const override;
};

#endif // AIAECBUILDINGDOMAINPACK_H
