#ifndef AIBUILDINGIR_H
#define AIBUILDINGIR_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <array>

struct AICORE_EXPORT AiPoint2dMm
{
    double xMm = 0.0;
    double yMm = 0.0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiRectMm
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
    static bool fromJsonArray(const QJsonArray &arr, AiRectMm &out);
};

struct AICORE_EXPORT AiProjectMeta
{
    QString code;
    QString name;
    QString stage;
    QString units = QStringLiteral("mm");
    QString standardsProfile = QStringLiteral("RU_GOST");
    bool hasTotalAreaM2 = false;
    double totalAreaM2 = 0.0;
    QJsonObject rawMetrics;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson(bool twoLayerMetrics = false) const;
    static bool fromJson(const QJsonObject &obj, AiProjectMeta &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiGridAxis
{
    QString id;
    double coordMm = 0.0;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiGridAxis &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingGrid
{
    QList<AiGridAxis> x;
    QList<AiGridAxis> y;

    const AiGridAxis *findAxisX(const QString &id) const;
    const AiGridAxis *findAxisY(const QString &id) const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingGrid &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiAxisAnchor
{
    QString axisX;
    QString axisY;
    double dxMm = 0.0;
    double dyMm = 0.0;
    bool hasDx = false;
    bool hasDy = false;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiAxisAnchor &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingLevel
{
    QString id;
    QString name;
    double elevationMm = 0.0;
    double slabThicknessMm = 0.0;
    double clearHeightMm = 0.0;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingLevel &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiWallType
{
    QString id;
    double thicknessMm = 0.0;
    bool loadBearing = false;
    QString material;
    QString layer;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiWallType &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingWall
{
    QString id;
    QString level;
    QString type;
    AiAxisAnchor from;
    AiAxisAnchor to;
    QString heightToLevel;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingWall &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingOpening
{
    QString id;
    QString mark;
    QString kind;
    QString hostWallId;
    double offsetMm = 0.0;
    double widthMm = 0.0;
    double heightMm = 0.0;
    double sillMm = 0.0;
    QString swing;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingOpening &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingShaft
{
    QString id;
    QString kind;
    QStringList levels;
    AiAxisAnchor anchor;
    double widthMm = 0.0;
    double depthMm = 0.0;
    QJsonObject meta;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingShaft &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiRoomBoundsAxes
{
    bool valid = false;
    AiAxisAnchor minAnchor;
    AiAxisAnchor maxAnchor;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiRoomBoundsAxes &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingRoom
{
    QString id;
    QString number;
    QString name;
    QString level;
    bool hasBoundsMm = false;
    AiRectMm boundsMm;
    AiRoomBoundsAxes boundsAxes;
    QList<AiPoint2dMm> polygonMm;
    QStringList wallIds;
    double areaM2 = 0.0;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    bool hasPolygonMm() const { return polygonMm.size() >= 3; }
    double polygonAreaM2() const;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingRoom &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingRoof
{
    bool present = false;
    QString type;
    QString baseLevel;
    double ridgeElevationMm = 0.0;
    double slopeDeg = 0.0;
    double overhangMm = 0.0;
    QString ridgeAxis;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingRoof &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiElectricalGroup
{
    QString id;
    QString name;
    double powerKw = 0.0;
    double voltageV = 230.0;
    QString breaker;
    QString cable;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiElectricalGroup &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiElectricalPanel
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
    QList<AiElectricalGroup> groups;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    double totalInstalledPowerKw() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiElectricalPanel &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiHeatingSpec
{
    bool present = false;
    double designHeatLossKw = 0.0;
    double boilerKw = 0.0;
    QString boilerRoomId;
    int radiatorsCount = 0;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiHeatingSpec &out, QString *errOut = nullptr);
};

/// Инженерная система (В1, Т1, П1...), в которую входят участки и оконечные устройства.
struct AICORE_EXPORT AiMepSystem
{
    QString id;
    QString name;
    QString kind; // свободная метка: water_supply, sewerage, heating, ventilation, electrical...
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiMepSystem &out, QString *errOut = nullptr);
};

/// Прямой участок трубы, воздуховода или лотка. Координаты осевой линии - абсолютные,
/// в миллиметрах проекта (Z от нуля проекта, а не от пола этажа).
struct AICORE_EXPORT AiMepSegment
{
    QString id;
    QString system;
    QString level;    // пусто - этаж определяется по отметке
    QString kind;     // pipe | duct | cable_tray
    double diameterMm = 0.0; // круглое сечение; иначе widthMm x heightMm
    double widthMm = 0.0;
    double heightMm = 0.0;
    std::array<double, 3> startMm{0.0, 0.0, 0.0};
    std::array<double, 3> endMm{0.0, 0.0, 0.0};
    QString material;
    QString mark;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    bool isRound() const { return diameterMm > 0.0; }
    double lengthMm() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiMepSegment &out, QString *errOut = nullptr);
};

/// Оконечное устройство (радиатор, решётка, прибор): габаритный блок с центром в positionMm.
struct AICORE_EXPORT AiMepTerminal
{
    QString id;
    QString system;
    QString level;
    QString kind;
    QString name;
    std::array<double, 3> positionMm{0.0, 0.0, 0.0};
    std::array<double, 3> sizeMm{0.0, 0.0, 0.0};
    QString material;
    QString mark;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiMepTerminal &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingMep
{
    bool present = false;
    QList<AiElectricalPanel> electricalPanels;
    AiHeatingSpec heating;
    QList<AiMepSystem> systems;
    QList<AiMepSegment> segments;
    QList<AiMepTerminal> terminals;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    double totalElectricalPowerKw() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingMep &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiTwinArtifact
{
    QString logicalId;
    QString path;
    QString kind;
    QStringList dependsOn;
    QString sourceIrSha256;
    QString fileSha256;
    QString status;
    QJsonObject extra; ///< fields this version does not know; written back unchanged

    /// The model was extracted from this file. It belongs to the user and is never regenerated.
    bool isExtractionSource() const;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiTwinArtifact &out, QString *errOut = nullptr);
};

/// Universal cross-stage / cross-discipline interface request (W9-R1-02).
struct AICORE_EXPORT AiInterfaceRequest
{
    QString id;
    QString fromScope;
    QString toScope;
    QString kind; // opening | clearance | mount_point | load_budget | interface_port | clash_resolution
    QString targetElementId;
    bool hasLocation = false;
    std::array<double, 3> locationMm{0.0, 0.0, 0.0};
    bool hasSize = false;
    std::array<double, 3> sizeMm{0.0, 0.0, 0.0};
    QString status = QStringLiteral("open"); // open | accepted | rejected | resolved
    QString reason;
    QString resolutionRef;
    QJsonObject extra; ///< unknown fields preserved unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiInterfaceRequest &out, QString *errOut = nullptr);
    static QStringList allowedKinds();
    static QStringList allowedStatuses();
};

/// Domain-neutral staged work package descriptor (W9-R3-01 Layer 1).
struct AICORE_EXPORT AiWorkPackageSpec
{
    QString id;
    QString title;
    QString ownerScope;
    QStringList dependsOn;
    QStringList inputs;
    QStringList outputs;
    QString status = QStringLiteral("pending"); // pending | running | needs_fix | clash | verified | stale
    QString lastIrSha256;
    int openRequestsCount = 0;
    QJsonObject extra; ///< unknown fields preserved unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiWorkPackageSpec &out, QString *errOut = nullptr);
    static QStringList allowedStatuses();
};

/// Universal 3D connection port (W9-R1-03 Layer 1).
struct AICORE_EXPORT AiTwinPort3d
{
    QString id;
    QString nodeId;
    std::array<double, 3> positionMm{0.0, 0.0, 0.0};
    std::array<double, 3> direction{1.0, 0.0, 0.0};
    QString medium;
    double diameterMm = 0.0; // size_mm or diameter_mm
    double widthMm = 0.0;
    double heightMm = 0.0;
    QJsonObject extra; ///< unknown fields preserved unchanged

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiTwinPort3d &out, QString *errOut = nullptr);
};

/// Universal 3D routed connection between ports (W9-R1-03 Layer 1).
struct AICORE_EXPORT AiTwinRoute3d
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
    double minBendRadiusMm = 0.0;
    double slopePct = 0.0;
    QList<std::array<double, 3>> waypointsMm;
    QJsonObject extra; ///< unknown fields preserved unchanged

    bool isRound() const { return diameterMm > 0.0; }
    double totalLengthMm() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiTwinRoute3d &out, QString *errOut = nullptr);
};

/// AEC structural elements (W9-R1-03 aec_building_v1 -> IFC4).
struct AICORE_EXPORT AiStructuralBoxItem
{
    QString id;
    QString level;
    QString name;
    QString material;
    std::array<double, 3> positionMm{0.0, 0.0, 0.0}; // footing/column base center or slab origin_mm
    std::array<double, 3> sizeMm{0.0, 0.0, 0.0};
    bool isOriginCorner = false;
    QJsonObject extra;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiStructuralBoxItem &out, bool defaultOriginCorner = false, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiStructuralLinearItem
{
    QString id;
    QString level;
    QString name;
    QString material;
    std::array<double, 3> startMm{0.0, 0.0, 0.0};
    std::array<double, 3> endMm{0.0, 0.0, 0.0};
    double widthMm = 0.0;
    double heightMm = 0.0;
    QJsonObject extra;

    double lengthMm() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiStructuralLinearItem &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiBuildingStructural
{
    bool present = false;
    QList<AiStructuralBoxItem> footings;
    QList<AiStructuralBoxItem> columns;
    QList<AiStructuralLinearItem> beams;
    QList<AiStructuralBoxItem> slabs;
    QList<AiStructuralLinearItem> members;
    QJsonObject extra;

    bool isEmpty() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiBuildingStructural &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiResolvedWall
{
    QString id;
    QString level;
    QString type;
    double thicknessMm = 0.0;
    bool loadBearing = false;
    AiPoint2dMm startMm;
    AiPoint2dMm endMm;
    double lengthMm = 0.0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIrValidationIssue
{
    QString severity; // "error" | "warning"
    int rule = 0;     // 1..6 from BUILDING_IR_V1.md
    QString code;
    QString elementId;
    QString message;
    QJsonObject details;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiIrValidationReport
{
    bool ok = false;
    QString irSha256;
    QList<AiIrValidationIssue> errors;
    QList<AiIrValidationIssue> warnings;
    QJsonObject summary;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiBuildingIr
{
public:
    static constexpr int kSupportedSchemaVersion = 1;

    int schemaVersion = kSupportedSchemaVersion;
    QString domain;
    bool usesTwoLayerLayout = false;
    AiProjectMeta project;
    QJsonObject parameters;
    AiBuildingGrid grid;
    QList<AiBuildingLevel> levels;
    QJsonArray nodes;
    QJsonArray constraints;
    QList<AiTwinPort3d> ports;      ///< W9-R1-03 universal 3D connection ports
    QList<AiTwinRoute3d> routes3d;  ///< W9-R1-03 universal 3D routed connections
    QList<AiWallType> wallTypes;
    QList<AiBuildingWall> walls;
    QList<AiBuildingOpening> openings;
    QList<AiBuildingShaft> shafts;
    QList<AiBuildingRoom> rooms;
    AiBuildingRoof roof;
    AiBuildingMep mep;
    AiBuildingStructural structural; ///< W9-R1-03 AEC structural block
    QJsonObject domainDataExtra;
    QJsonObject datumsExtra; ///< unknown keys of "datums"
    QJsonObject ownerScopes; ///< W9-R1-01 optional ownership & freeze map ("owners", "frozen")
    QList<AiInterfaceRequest> interfaceRequests; ///< W9-R1-02 universal cross-stage requests queue
    QList<AiWorkPackageSpec> workPackages;       ///< W9-R3-01 optional staged work package DAG
    QJsonObject rootExtra;   ///< unknown top-level keys
    QList<AiTwinArtifact> artifacts;

    QJsonObject toJson(bool includeArtifacts = true) const;
    QByteArray toCanonicalModelJson() const;
    QString computeModelSha256() const;

    static bool fromJson(const QJsonObject &obj, AiBuildingIr &out, QString *errOut = nullptr);
    static bool loadFromFile(const QString &filePath, AiBuildingIr &out, QString *errOut = nullptr);
    bool saveToFile(const QString &filePath, QString *errOut = nullptr) const;

    bool resolveAnchor(const AiAxisAnchor &anchor, AiPoint2dMm &out, QString *errOut = nullptr) const;
    bool resolveWall(const AiBuildingWall &wall, AiResolvedWall &out, QString *errOut = nullptr) const;
    bool resolveRoomBounds(const AiBuildingRoom &room, AiRectMm &out, QString *errOut = nullptr) const;
    bool resolveShaftBounds(const AiBuildingShaft &shaft, AiRectMm &out, QString *errOut = nullptr) const;

    const AiBuildingLevel *findLevel(const QString &id) const;
    const AiWallType *findWallType(const QString &id) const;
    const AiBuildingWall *findWall(const QString &id) const;
    const AiBuildingOpening *findOpening(const QString &id) const;
    const AiBuildingShaft *findShaft(const QString &id) const;
    const AiBuildingRoom *findRoom(const QString &id) const;
    const AiElectricalPanel *findPanel(const QString &id) const;
    const AiTwinArtifact *findArtifact(const QString &logicalId) const;
    AiTwinArtifact *findArtifactMutable(const QString &logicalId);

    double totalDeclaredRoomAreaM2() const;
    double totalComputedRoomAreaM2() const;
    double totalElectricalPowerKw() const;
    QHash<QString, double> evaluateNumericParameters(QStringList *errorsOut = nullptr) const;
    QJsonObject buildInspectSummary(bool includeResolvedGeometry = true) const;

    QString effectiveDomain() const;
    bool isAecDomain() const;
    AiIrValidationReport validate() const;
    void runAecDomainValidation(AiIrValidationReport &report) const;
};

#endif // AIBUILDINGIR_H
