#include "twin/AiBuildingIr.h"
#include "../AiFileBoundaryPolicy.h"
#include "twin/AiTwinDomainPack.h"
#include "twin/AiTwinGeometryChecks.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <functional>
#include <initializer_list>

namespace {

constexpr double kGeomEps = 1e-6;
constexpr double kWallBodyEps = 1e-3;
constexpr double kMinStoreyHeightMm = 2000.0;
constexpr double kMinOpeningPierMm = 100.0;
constexpr double kPi = 3.14159265358979323846;

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

bool readFiniteDouble(const QJsonValue &v, double &out)
{
    if (!v.isDouble()) {
        return false;
    }
    const double d = v.toDouble();
    if (!std::isfinite(d)) {
        return false;
    }
    out = d;
    return true;
}

QJsonObject unknownFields(const QJsonObject &obj, std::initializer_list<const char *> known)
{
    QJsonObject rest = obj;
    for (const char *k : known) rest.remove(QLatin1String(k));
    return rest;
}

QJsonObject withExtra(QJsonObject obj, const QJsonObject &extra)
{
    for (auto it = extra.begin(); it != extra.end(); ++it) {
        if (!obj.contains(it.key())) obj.insert(it.key(), it.value());
    }
    return obj;
}

bool readVec3(const QJsonValue &v, std::array<double, 3> &out)
{
    const QJsonArray arr = v.toArray();
    std::array<double, 3> tmp{0.0, 0.0, 0.0};
    if (arr.size() != 3) {
        return false;
    }
    for (int i = 0; i < 3; ++i) {
        if (!readFiniteDouble(arr.at(i), tmp[static_cast<size_t>(i)])) {
            return false;
        }
    }
    out = tmp;
    return true;
}

QJsonArray vec3ToJson(const std::array<double, 3> &v)
{
    return QJsonArray{v[0], v[1], v[2]};
}

/// Читает необязательный список объектов раздела 'mep'.
template <typename T>
bool readObjectList(const QJsonObject &obj, const QString &key, QList<T> &out, QString *errOut)
{
    if (!obj.contains(key)) {
        return true;
    }
    if (!obj.value(key).isArray()) {
        if (errOut) *errOut = QStringLiteral("Поле 'mep.%1' должно быть массивом.").arg(key);
        return false;
    }
    const QJsonArray arr = obj.value(key).toArray();
    for (int i = 0; i < arr.size(); ++i) {
        if (!arr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент mep.%1[%2] должен быть объектом.").arg(key).arg(i);
            return false;
        }
        T item;
        if (!T::fromJson(arr.at(i).toObject(), item, errOut)) return false;
        out.append(item);
    }
    return true;
}

QStringList readStringList(const QJsonArray &arr)
{
    QStringList out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        if (v.isString()) {
            const QString s = v.toString().trimmed();
            if (!s.isEmpty()) {
                out.append(s);
            }
        }
    }
    return out;
}

bool isWetRoom(const AiBuildingRoom &room, const QString &boilerRoomId)
{
    if (!boilerRoomId.trimmed().isEmpty() &&
        room.id.trimmed().compare(boilerRoomId.trimmed(), Qt::CaseInsensitive) == 0) {
        return true;
    }
    const QString n = room.name.toLower();
    static const QStringList kWetKeywords = {
        QStringLiteral("сануз"),
        QStringLiteral("с/у"),
        QStringLiteral("ванн"),
        QStringLiteral("котельн"),
        QStringLiteral("кухн"),
        QStringLiteral("душ"),
        QStringLiteral("туалет"),
        QStringLiteral("постироч"),
        QStringLiteral("мойк"),
        QStringLiteral("бойлер"),
        QStringLiteral("топочн"),
        QStringLiteral("bath"),
        QStringLiteral("wc"),
        QStringLiteral("toilet"),
        QStringLiteral("boiler"),
        QStringLiteral("kitchen"),
        QStringLiteral("laundry"),
        QStringLiteral("utility"),
        QStringLiteral("wet")
    };
    for (const QString &kw : kWetKeywords) {
        if (n.contains(kw)) {
            return true;
        }
    }
    return false;
}

double rectIntersectionAreaMm2(const AiRectMm &a, const AiRectMm &b)
{
    const double ix = std::min(a.maxX, b.maxX) - std::max(a.minX, b.minX);
    const double iy = std::min(a.maxY, b.maxY) - std::max(a.minY, b.minY);
    if (ix <= 0.0 || iy <= 0.0) {
        return 0.0;
    }
    return ix * iy;
}

bool rectContainsWithTol(const AiRectMm &outer, const AiRectMm &inner, double tolMm)
{
    return inner.minX >= outer.minX - tolMm &&
           inner.minY >= outer.minY - tolMm &&
           inner.maxX <= outer.maxX + tolMm &&
           inner.maxY <= outer.maxY + tolMm;
}

bool segmentCutsRectStrictInterior(double x1, double y1, double x2, double y2, const AiRectMm &rect)
{
    const double rxMin = rect.minX + kWallBodyEps;
    const double ryMin = rect.minY + kWallBodyEps;
    const double rxMax = rect.maxX - kWallBodyEps;
    const double ryMax = rect.maxY - kWallBodyEps;
    if (rxMax <= rxMin || ryMax <= ryMin) {
        return false;
    }

    const double dx = x2 - x1;
    const double dy = y2 - y1;
    double t0 = 0.0;
    double t1 = 1.0;

    auto clip = [&](double p, double q) -> bool {
        if (std::abs(p) <= kGeomEps) {
            return q >= 0.0;
        }
        const double r = q / p;
        if (p < 0.0) {
            if (r > t1) return false;
            if (r > t0) t0 = r;
        } else {
            if (r < t0) return false;
            if (r < t1) t1 = r;
        }
        return true;
    };

    if (!clip(-dx, x1 - rxMin)) return false;
    if (!clip(dx, rxMax - x1)) return false;
    if (!clip(-dy, y1 - ryMin)) return false;
    if (!clip(dy, ryMax - y1)) return false;

    return t1 > t0 + kGeomEps;
}

bool wallBodyCutsRectInterior(const AiResolvedWall &wall, const AiRectMm &rect)
{
    const double fx = wall.startMm.xMm;
    const double fy = wall.startMm.yMm;
    const double tx = wall.endMm.xMm;
    const double ty = wall.endMm.yMm;
    const double halfT = std::max(0.0, wall.thicknessMm) * 0.5;

    if (std::abs(fy - ty) < kWallBodyEps) {
        const AiRectMm body{
            std::min(fx, tx),
            fy - halfT,
            std::max(fx, tx),
            fy + halfT
        };
        const double ix = std::min(body.maxX, rect.maxX) - std::max(body.minX, rect.minX);
        const double iy = std::min(body.maxY, rect.maxY) - std::max(body.minY, rect.minY);
        return ix > kWallBodyEps && iy > kWallBodyEps;
    }

    if (std::abs(fx - tx) < kWallBodyEps) {
        const AiRectMm body{
            fx - halfT,
            std::min(fy, ty),
            fx + halfT,
            std::max(fy, ty)
        };
        const double ix = std::min(body.maxX, rect.maxX) - std::max(body.minX, rect.minX);
        const double iy = std::min(body.maxY, rect.maxY) - std::max(body.minY, rect.minY);
        return ix > kWallBodyEps && iy > kWallBodyEps;
    }

    return segmentCutsRectStrictInterior(fx, fy, tx, ty, rect);
}

int parseBreakerRatingAmps(const QString &breaker)
{
    const QString s = breaker.trimmed();
    if (s.isEmpty()) {
        return 0;
    }
    static const QRegularExpression curveRe(
        QStringLiteral("(?:^|[^A-Za-zА-Яа-я0-9_])[BCDKZbcdkzВвСс]\\s*(\\d{1,4})(?=$|[^0-9.,])"));
    const QRegularExpressionMatch m1 = curveRe.match(s);
    if (m1.hasMatch()) {
        bool ok = false;
        const int v = m1.captured(1).toInt(&ok);
        if (ok && v > 0) return v;
    }
    static const QRegularExpression ampRe(
        QStringLiteral("(\\d{1,4})\\s*[AА](?=$|[^A-Za-zА-Яа-я0-9])"));
    const QRegularExpressionMatch m2 = ampRe.match(s);
    if (m2.hasMatch()) {
        bool ok = false;
        const int v = m2.captured(1).toInt(&ok);
        if (ok && v > 0) return v;
    }
    return 0;
}

double parseCableSectionMm2(const QString &cable)
{
    const QString s = cable.trimmed();
    if (s.isEmpty()) {
        return 0.0;
    }
    static const QRegularExpression secRe(
        QStringLiteral("\\d+\\s*[×xXхХ\\*]\\s*(\\d+(?:[.,]\\d+)?)"));
    const QRegularExpressionMatch m = secRe.match(s);
    if (!m.hasMatch()) {
        return 0.0;
    }
    QString num = m.captured(1);
    num.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    const double val = num.toDouble(&ok);
    return (ok && std::isfinite(val) && val > 0.0) ? val : 0.0;
}

double copperCableAmpacityPue(double sectionMm2)
{
    if (sectionMm2 <= 0.0) return 0.0;
    struct Entry { double mm2; double amps; };
    static const Entry kTable[] = {
        {1.0, 14.0},
        {1.5, 19.0},
        {2.5, 25.0},
        {4.0, 35.0},
        {6.0, 42.0},
        {10.0, 55.0},
        {16.0, 75.0},
        {25.0, 95.0},
        {35.0, 115.0},
        {50.0, 145.0},
        {70.0, 180.0},
        {95.0, 220.0}
    };
    double bestAmps = 0.0;
    for (const Entry &e : kTable) {
        if (sectionMm2 + 1e-6 >= e.mm2) {
            bestAmps = e.amps;
        }
    }
    if (bestAmps > 0.0) {
        if (sectionMm2 > 95.0) {
            return sectionMm2 * 2.3;
        }
        return bestAmps;
    }
    return sectionMm2 * 14.0;
}

bool isValidDependsOnToken(const QString &dep, const QSet<QString> &artifactIds)
{
    const QString k = normKey(dep);
    if (k.isEmpty()) return false;
    if (artifactIds.contains(k)) return true;

    static const QSet<QString> kScopeTokens = {
        QStringLiteral("twin"),
        QStringLiteral("project"),
        QStringLiteral("grid"),
        QStringLiteral("levels"),
        QStringLiteral("wall_types"),
        QStringLiteral("walls"),
        QStringLiteral("openings"),
        QStringLiteral("shafts"),
        QStringLiteral("rooms"),
        QStringLiteral("roof"),
        QStringLiteral("mep"),
        QStringLiteral("artifacts"),
        QStringLiteral("parameters"),
        QStringLiteral("nodes"),
        QStringLiteral("constraints"),
        QStringLiteral("datums")
    };
    if (kScopeTokens.contains(k)) return true;

    static const QStringList kPrefixes = {
        QStringLiteral("axis:"),
        QStringLiteral("level:"),
        QStringLiteral("wall:"),
        QStringLiteral("opening:"),
        QStringLiteral("shaft:"),
        QStringLiteral("room:"),
        QStringLiteral("panel:"),
        QStringLiteral("node:"),
        QStringLiteral("constraint:"),
        QStringLiteral("param:"),
        QStringLiteral("datum:")
    };
    for (const QString &p : kPrefixes) {
        if (k.startsWith(p) && k.size() > p.size()) {
            return true;
        }
    }
    return false;
}

} // namespace

QJsonObject AiPoint2dMm::toJson() const
{
    return QJsonObject{
        {QStringLiteral("x_mm"), xMm},
        {QStringLiteral("y_mm"), yMm}
    };
}

bool AiRectMm::isValid() const
{
    return std::isfinite(minX) && std::isfinite(minY) &&
           std::isfinite(maxX) && std::isfinite(maxY) &&
           (maxX > minX + kGeomEps) && (maxY > minY + kGeomEps);
}

double AiRectMm::widthMm() const
{
    return std::max(0.0, maxX - minX);
}

double AiRectMm::depthMm() const
{
    return std::max(0.0, maxY - minY);
}

double AiRectMm::areaM2() const
{
    return isValid() ? ((maxX - minX) * (maxY - minY) / 1000000.0) : 0.0;
}

QJsonArray AiRectMm::toJsonArray() const
{
    return QJsonArray{minX, minY, maxX, maxY};
}

bool AiRectMm::fromJsonArray(const QJsonArray &arr, AiRectMm &out)
{
    if (arr.size() != 4) {
        return false;
    }
    AiRectMm r;
    if (!readFiniteDouble(arr.at(0), r.minX) ||
        !readFiniteDouble(arr.at(1), r.minY) ||
        !readFiniteDouble(arr.at(2), r.maxX) ||
        !readFiniteDouble(arr.at(3), r.maxY)) {
        return false;
    }
    out = r;
    return true;
}

QJsonObject AiProjectMeta::toJson(bool twoLayerMetrics) const
{
    QJsonObject obj{
        {QStringLiteral("code"), code},
        {QStringLiteral("name"), name},
        {QStringLiteral("stage"), stage},
        {QStringLiteral("units"), units},
        {QStringLiteral("standards_profile"), standardsProfile}
    };
    if (twoLayerMetrics || !rawMetrics.isEmpty()) {
        QJsonObject metrics = rawMetrics;
        if (hasTotalAreaM2) {
            metrics.insert(QStringLiteral("total_area_m2"), totalAreaM2);
        }
        if (!metrics.isEmpty()) {
            obj.insert(QStringLiteral("metrics"), metrics);
        }
    } else if (hasTotalAreaM2) {
        obj.insert(QStringLiteral("total_area_m2"), totalAreaM2);
    }
    return withExtra(obj, extra);
}

bool AiProjectMeta::fromJson(const QJsonObject &obj, AiProjectMeta &out, QString *errOut)
{
    if (obj.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Объект 'project' пуст.");
        return false;
    }
    AiProjectMeta p;
    p.code = obj.value(QStringLiteral("code")).toString().trimmed();
    p.name = obj.value(QStringLiteral("name")).toString().trimmed();
    p.stage = obj.value(QStringLiteral("stage")).toString().trimmed();
    const QString units = obj.value(QStringLiteral("units")).toString().trimmed();
    p.units = units.isEmpty() ? QStringLiteral("mm") : units;
    const QString prof = obj.value(QStringLiteral("standards_profile")).toString().trimmed();
    p.standardsProfile = prof.isEmpty() ? QStringLiteral("RU_GOST") : prof;

    if (obj.contains(QStringLiteral("metrics")) && obj.value(QStringLiteral("metrics")).isObject()) {
        p.rawMetrics = obj.value(QStringLiteral("metrics")).toObject();
        const QJsonValue mArea = p.rawMetrics.value(QStringLiteral("total_area_m2"));
        if (!mArea.isUndefined() && !mArea.isNull()) {
            double area = 0.0;
            if (!readFiniteDouble(mArea, area)) {
                if (errOut) *errOut = QStringLiteral("Поле 'project.metrics.total_area_m2' должно быть числом.");
                return false;
            }
            p.hasTotalAreaM2 = true;
            p.totalAreaM2 = area;
        }
    }
    if (obj.contains(QStringLiteral("total_area_m2")) && !obj.value(QStringLiteral("total_area_m2")).isNull()) {
        double area = 0.0;
        if (!readFiniteDouble(obj.value(QStringLiteral("total_area_m2")), area)) {
            if (errOut) *errOut = QStringLiteral("Поле 'project.total_area_m2' должно быть числом.");
            return false;
        }
        p.hasTotalAreaM2 = true;
        p.totalAreaM2 = area;
    }
    p.extra = unknownFields(obj, {"code", "name", "stage", "units", "standards_profile", "metrics", "total_area_m2"});
    out = p;
    return true;
}

QJsonObject AiGridAxis::toJson() const
{
    return withExtra(QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("coord_mm"), coordMm}
    }, extra);
}

bool AiGridAxis::fromJson(const QJsonObject &obj, AiGridAxis &out, QString *errOut)
{
    AiGridAxis ax;
    ax.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (!readFiniteDouble(obj.value(QStringLiteral("coord_mm")), ax.coordMm)) {
        if (errOut) *errOut = QStringLiteral("Ось сетки '%1' содержит некорректное 'coord_mm'.").arg(ax.id);
        return false;
    }
    ax.extra = unknownFields(obj, {"id", "coord_mm"});
    out = ax;
    return true;
}

const AiGridAxis *AiBuildingGrid::findAxisX(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiGridAxis &a : x) {
        if (a.id == q) return &a;
    }
    for (const AiGridAxis &a : x) {
        if (a.id.compare(q, Qt::CaseInsensitive) == 0) return &a;
    }
    return nullptr;
}

const AiGridAxis *AiBuildingGrid::findAxisY(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiGridAxis &a : y) {
        if (a.id == q) return &a;
    }
    for (const AiGridAxis &a : y) {
        if (a.id.compare(q, Qt::CaseInsensitive) == 0) return &a;
    }
    return nullptr;
}

QJsonObject AiBuildingGrid::toJson() const
{
    QJsonArray xArr;
    for (const AiGridAxis &a : x) xArr.append(a.toJson());
    QJsonArray yArr;
    for (const AiGridAxis &a : y) yArr.append(a.toJson());
    return QJsonObject{
        {QStringLiteral("x"), xArr},
        {QStringLiteral("y"), yArr}
    };
}

bool AiBuildingGrid::fromJson(const QJsonObject &obj, AiBuildingGrid &out, QString *errOut)
{
    if (!obj.value(QStringLiteral("x")).isArray() || !obj.value(QStringLiteral("y")).isArray()) {
        if (errOut) *errOut = QStringLiteral("Объект 'grid' должен содержать массивы 'x' и 'y'.");
        return false;
    }
    AiBuildingGrid g;
    const QJsonArray xArr = obj.value(QStringLiteral("x")).toArray();
    for (int i = 0; i < xArr.size(); ++i) {
        if (!xArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент grid.x[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiGridAxis ax;
        if (!AiGridAxis::fromJson(xArr.at(i).toObject(), ax, errOut)) return false;
        g.x.append(ax);
    }
    const QJsonArray yArr = obj.value(QStringLiteral("y")).toArray();
    for (int i = 0; i < yArr.size(); ++i) {
        if (!yArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент grid.y[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiGridAxis ax;
        if (!AiGridAxis::fromJson(yArr.at(i).toObject(), ax, errOut)) return false;
        g.y.append(ax);
    }
    out = g;
    return true;
}

QJsonObject AiAxisAnchor::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("axis_x"), axisX},
        {QStringLiteral("axis_y"), axisY}
    };
    if (hasDx || std::abs(dxMm) > 1e-9) {
        obj.insert(QStringLiteral("dx_mm"), dxMm);
    }
    if (hasDy || std::abs(dyMm) > 1e-9) {
        obj.insert(QStringLiteral("dy_mm"), dyMm);
    }
    return withExtra(obj, extra);
}

bool AiAxisAnchor::fromJson(const QJsonObject &obj, AiAxisAnchor &out, QString *errOut)
{
    AiAxisAnchor a;
    a.axisX = obj.value(QStringLiteral("axis_x")).toString().trimmed();
    a.axisY = obj.value(QStringLiteral("axis_y")).toString().trimmed();
    if (a.axisX.isEmpty() || a.axisY.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Привязка AxisAnchor должна содержать 'axis_x' и 'axis_y'.");
        return false;
    }
    if (obj.contains(QStringLiteral("dx_mm")) && !obj.value(QStringLiteral("dx_mm")).isNull()) {
        if (!readFiniteDouble(obj.value(QStringLiteral("dx_mm")), a.dxMm)) {
            if (errOut) *errOut = QStringLiteral("Поле 'dx_mm' в AxisAnchor должно быть числом.");
            return false;
        }
        a.hasDx = true;
    }
    if (obj.contains(QStringLiteral("dy_mm")) && !obj.value(QStringLiteral("dy_mm")).isNull()) {
        if (!readFiniteDouble(obj.value(QStringLiteral("dy_mm")), a.dyMm)) {
            if (errOut) *errOut = QStringLiteral("Поле 'dy_mm' в AxisAnchor должно быть числом.");
            return false;
        }
        a.hasDy = true;
    }
    a.extra = unknownFields(obj, {"axis_x", "axis_y", "dx_mm", "dy_mm"});
    out = a;
    return true;
}

QJsonObject AiBuildingLevel::toJson() const
{
    return withExtra(QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("elevation_mm"), elevationMm},
        {QStringLiteral("slab_thickness_mm"), slabThicknessMm},
        {QStringLiteral("clear_height_mm"), clearHeightMm}
    }, extra);
}

bool AiBuildingLevel::fromJson(const QJsonObject &obj, AiBuildingLevel &out, QString *errOut)
{
    AiBuildingLevel l;
    l.id = obj.value(QStringLiteral("id")).toString().trimmed();
    l.name = obj.value(QStringLiteral("name")).toString().trimmed();
    const QJsonValue elevVal = obj.contains(QStringLiteral("elevation_mm"))
                                   ? obj.value(QStringLiteral("elevation_mm"))
                                   : obj.value(QStringLiteral("coord_mm"));
    if (!readFiniteDouble(elevVal, l.elevationMm)) {
        if (errOut) *errOut = QStringLiteral("Уровень '%1' должен содержать числовое 'elevation_mm' или 'coord_mm'.").arg(l.id);
        return false;
    }
    const QJsonObject meta = obj.value(QStringLiteral("meta")).toObject();
    const QJsonValue slabVal = obj.contains(QStringLiteral("slab_thickness_mm"))
                                   ? obj.value(QStringLiteral("slab_thickness_mm"))
                                   : meta.value(QStringLiteral("slab_thickness_mm"));
    if (!slabVal.isUndefined() && !slabVal.isNull()) {
        if (!readFiniteDouble(slabVal, l.slabThicknessMm)) {
            if (errOut) *errOut = QStringLiteral("Уровень '%1' содержит некорректное 'slab_thickness_mm'.").arg(l.id);
            return false;
        }
    }
    const QJsonValue clearVal = obj.contains(QStringLiteral("clear_height_mm"))
                                    ? obj.value(QStringLiteral("clear_height_mm"))
                                    : meta.value(QStringLiteral("clear_height_mm"));
    l.extra = unknownFields(obj, {"id", "name", "elevation_mm", "coord_mm", "slab_thickness_mm", "clear_height_mm", "meta"});
    const QJsonObject metaExtra = unknownFields(meta, {"slab_thickness_mm", "clear_height_mm"});
    if (!metaExtra.isEmpty()) l.extra.insert(QStringLiteral("meta"), metaExtra);
    if (!clearVal.isUndefined() && !clearVal.isNull()) {
        if (!readFiniteDouble(clearVal, l.clearHeightMm)) {
            if (errOut) *errOut = QStringLiteral("Уровень '%1' содержит некорректное 'clear_height_mm'.").arg(l.id);
            return false;
        }
    }
    out = l;
    return true;
}

QJsonObject AiWallType::toJson() const
{
    return withExtra(QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("thickness_mm"), thicknessMm},
        {QStringLiteral("load_bearing"), loadBearing},
        {QStringLiteral("material"), material},
        {QStringLiteral("layer"), layer}
    }, extra);
}

bool AiWallType::fromJson(const QJsonObject &obj, AiWallType &out, QString *errOut)
{
    AiWallType wt;
    wt.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (!readFiniteDouble(obj.value(QStringLiteral("thickness_mm")), wt.thicknessMm)) {
        if (errOut) *errOut = QStringLiteral("Тип стены '%1' должен содержать числовое 'thickness_mm'.").arg(wt.id);
        return false;
    }
    wt.loadBearing = obj.value(QStringLiteral("load_bearing")).toBool(false);
    wt.material = obj.value(QStringLiteral("material")).toString().trimmed();
    wt.layer = obj.value(QStringLiteral("layer")).toString().trimmed();
    wt.extra = unknownFields(obj, {"id", "thickness_mm", "load_bearing", "material", "layer"});
    out = wt;
    return true;
}

QJsonObject AiBuildingWall::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("level"), level},
        {QStringLiteral("type"), type},
        {QStringLiteral("from"), from.toJson()},
        {QStringLiteral("to"), to.toJson()}
    };
    if (!heightToLevel.isEmpty()) {
        obj.insert(QStringLiteral("height_to_level"), heightToLevel);
    }
    return withExtra(obj, extra);
}

bool AiBuildingWall::fromJson(const QJsonObject &obj, AiBuildingWall &out, QString *errOut)
{
    AiBuildingWall w;
    w.id = obj.value(QStringLiteral("id")).toString().trimmed();
    w.level = obj.value(QStringLiteral("level")).toString().trimmed();
    w.type = obj.value(QStringLiteral("type")).toString().trimmed();
    w.heightToLevel = obj.value(QStringLiteral("height_to_level")).toString().trimmed();
    if (!obj.value(QStringLiteral("from")).isObject() || !obj.value(QStringLiteral("to")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Стена '%1' должна содержать объекты 'from' и 'to'.").arg(w.id);
        return false;
    }
    if (!AiAxisAnchor::fromJson(obj.value(QStringLiteral("from")).toObject(), w.from, errOut)) return false;
    if (!AiAxisAnchor::fromJson(obj.value(QStringLiteral("to")).toObject(), w.to, errOut)) return false;
    w.extra = unknownFields(obj, {"id", "level", "type", "from", "to", "height_to_level"});
    out = w;
    return true;
}

QJsonObject AiBuildingOpening::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("mark"), mark},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("host_wall_id"), hostWallId},
        {QStringLiteral("offset_mm"), offsetMm},
        {QStringLiteral("width_mm"), widthMm},
        {QStringLiteral("height_mm"), heightMm},
        {QStringLiteral("sill_mm"), sillMm}
    };
    if (!swing.isEmpty()) {
        obj.insert(QStringLiteral("swing"), swing);
    }
    return withExtra(obj, extra);
}

bool AiBuildingOpening::fromJson(const QJsonObject &obj, AiBuildingOpening &out, QString *errOut)
{
    AiBuildingOpening o;
    o.id = obj.value(QStringLiteral("id")).toString().trimmed();
    o.mark = obj.value(QStringLiteral("mark")).toString().trimmed();
    o.kind = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
    o.hostWallId = obj.value(QStringLiteral("host_wall_id")).toString().trimmed();
    o.swing = obj.value(QStringLiteral("swing")).toString().trimmed();

    if (!readFiniteDouble(obj.value(QStringLiteral("offset_mm")), o.offsetMm) ||
        !readFiniteDouble(obj.value(QStringLiteral("width_mm")), o.widthMm) ||
        !readFiniteDouble(obj.value(QStringLiteral("height_mm")), o.heightMm)) {
        if (errOut) *errOut = QStringLiteral("Проём '%1' должен содержать числовые 'offset_mm', 'width_mm' и 'height_mm'.").arg(o.id);
        return false;
    }
    if (obj.contains(QStringLiteral("sill_mm"))) {
        if (!readFiniteDouble(obj.value(QStringLiteral("sill_mm")), o.sillMm)) {
            if (errOut) *errOut = QStringLiteral("Проём '%1' содержит некорректное 'sill_mm'.").arg(o.id);
            return false;
        }
    }
    o.extra = unknownFields(obj, {"id", "mark", "kind", "host_wall_id", "offset_mm", "width_mm", "height_mm", "sill_mm", "swing"});
    out = o;
    return true;
}

QJsonObject AiBuildingShaft::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("levels"), QJsonArray::fromStringList(levels)},
        {QStringLiteral("anchor"), anchor.toJson()},
        {QStringLiteral("width_mm"), widthMm},
        {QStringLiteral("depth_mm"), depthMm}
    };
    if (!meta.isEmpty()) {
        obj.insert(QStringLiteral("meta"), meta);
    }
    return withExtra(obj, extra);
}

bool AiBuildingShaft::fromJson(const QJsonObject &obj, AiBuildingShaft &out, QString *errOut)
{
    AiBuildingShaft s;
    s.id = obj.value(QStringLiteral("id")).toString().trimmed();
    s.kind = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
    s.levels = readStringList(obj.value(QStringLiteral("levels")).toArray());
    if (!obj.value(QStringLiteral("anchor")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Шахта '%1' должна содержать объект 'anchor'.").arg(s.id);
        return false;
    }
    if (!AiAxisAnchor::fromJson(obj.value(QStringLiteral("anchor")).toObject(), s.anchor, errOut)) return false;
    if (!readFiniteDouble(obj.value(QStringLiteral("width_mm")), s.widthMm) ||
        !readFiniteDouble(obj.value(QStringLiteral("depth_mm")), s.depthMm)) {
        if (errOut) *errOut = QStringLiteral("Шахта '%1' должна содержать числовые 'width_mm' и 'depth_mm'.").arg(s.id);
        return false;
    }
    if (obj.value(QStringLiteral("meta")).isObject()) {
        s.meta = obj.value(QStringLiteral("meta")).toObject();
    }
    s.extra = unknownFields(obj, {"id", "kind", "levels", "anchor", "width_mm", "depth_mm", "meta"});
    out = s;
    return true;
}

QJsonObject AiRoomBoundsAxes::toJson() const
{
    if (!valid) return QJsonObject{};
    return QJsonObject{
        {QStringLiteral("from"), minAnchor.toJson()},
        {QStringLiteral("to"), maxAnchor.toJson()}
    };
}

bool AiRoomBoundsAxes::fromJson(const QJsonObject &obj, AiRoomBoundsAxes &out, QString *errOut)
{
    const QJsonValue vFrom = obj.contains(QStringLiteral("from"))
        ? obj.value(QStringLiteral("from"))
        : obj.value(QStringLiteral("min"));
    const QJsonValue vTo = obj.contains(QStringLiteral("to"))
        ? obj.value(QStringLiteral("to"))
        : obj.value(QStringLiteral("max"));
    if (!vFrom.isObject() || !vTo.isObject()) {
        if (errOut) *errOut = QStringLiteral("Привязка помещения по осям должна содержать объекты 'from'/'to' или 'min'/'max'.");
        return false;
    }
    AiRoomBoundsAxes b;
    if (!AiAxisAnchor::fromJson(vFrom.toObject(), b.minAnchor, errOut)) return false;
    if (!AiAxisAnchor::fromJson(vTo.toObject(), b.maxAnchor, errOut)) return false;
    b.valid = true;
    out = b;
    return true;
}

double AiBuildingRoom::polygonAreaM2() const
{
    if (polygonMm.size() < 3) return 0.0;
    double twice = 0.0;
    const int n = polygonMm.size();
    for (int i = 0; i < n; ++i) {
        const AiPoint2dMm &a = polygonMm.at(i);
        const AiPoint2dMm &b = polygonMm.at((i + 1) % n);
        twice += (a.xMm * b.yMm) - (b.xMm * a.yMm);
    }
    return std::abs(twice) * 0.5 / 1.0e6;
}

QJsonObject AiBuildingRoom::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("number"), number},
        {QStringLiteral("name"), name},
        {QStringLiteral("level"), level},
        {QStringLiteral("area_m2"), areaM2}
    };
    if (hasBoundsMm) {
        obj.insert(QStringLiteral("bounds_mm"), boundsMm.toJsonArray());
    }
    if (boundsAxes.valid) {
        obj.insert(QStringLiteral("bounds_axes"), boundsAxes.toJson());
    }
    if (hasPolygonMm()) {
        QJsonArray polyArr;
        for (const AiPoint2dMm &pt : polygonMm) {
            polyArr.append(QJsonArray{pt.xMm, pt.yMm});
        }
        obj.insert(QStringLiteral("polygon_mm"), polyArr);
    }
    if (!wallIds.isEmpty()) {
        obj.insert(QStringLiteral("wall_ids"), QJsonArray::fromStringList(wallIds));
    }
    return withExtra(obj, extra);
}

bool AiBuildingRoom::fromJson(const QJsonObject &obj, AiBuildingRoom &out, QString *errOut)
{
    AiBuildingRoom r;
    r.id = obj.value(QStringLiteral("id")).toString().trimmed();
    r.number = obj.value(QStringLiteral("number")).toString().trimmed();
    r.name = obj.value(QStringLiteral("name")).toString().trimmed();
    r.level = obj.value(QStringLiteral("level")).toString().trimmed();
    if (!readFiniteDouble(obj.value(QStringLiteral("area_m2")), r.areaM2)) {
        if (errOut) *errOut = QStringLiteral("Помещение '%1' должно содержать числовое 'area_m2'.").arg(r.id);
        return false;
    }
    if (obj.value(QStringLiteral("bounds_mm")).isArray()) {
        if (!AiRectMm::fromJsonArray(obj.value(QStringLiteral("bounds_mm")).toArray(), r.boundsMm)) {
            if (errOut) *errOut = QStringLiteral("Помещение '%1' содержит некорректный массив 'bounds_mm'.").arg(r.id);
            return false;
        }
        r.hasBoundsMm = true;
    }
    if (obj.value(QStringLiteral("bounds_axes")).isObject()) {
        if (!AiRoomBoundsAxes::fromJson(obj.value(QStringLiteral("bounds_axes")).toObject(), r.boundsAxes, errOut)) {
            return false;
        }
    }
    if (obj.contains(QStringLiteral("bounds_axes_or_mm"))) {
        const QJsonValue v = obj.value(QStringLiteral("bounds_axes_or_mm"));
        if (v.isArray()) {
            if (!AiRectMm::fromJsonArray(v.toArray(), r.boundsMm)) {
                if (errOut) *errOut = QStringLiteral("Помещение '%1' содержит некорректный массив 'bounds_axes_or_mm'.").arg(r.id);
                return false;
            }
            r.hasBoundsMm = true;
        } else if (v.isObject()) {
            if (!AiRoomBoundsAxes::fromJson(v.toObject(), r.boundsAxes, errOut)) {
                return false;
            }
        }
    }
    if (obj.value(QStringLiteral("polygon_mm")).isArray()) {
        const QJsonArray pArr = obj.value(QStringLiteral("polygon_mm")).toArray();
        for (int i = 0; i < pArr.size(); ++i) {
            const QJsonArray xy = pArr.at(i).toArray();
            const QJsonObject po = pArr.at(i).toObject();
            const QJsonValue vx = !xy.isEmpty() ? xy.at(0) : po.contains(QStringLiteral("x")) ? po.value(QStringLiteral("x")) : po.value(QStringLiteral("x_mm"));
            const QJsonValue vy = !xy.isEmpty() ? xy.at(1) : po.contains(QStringLiteral("y")) ? po.value(QStringLiteral("y")) : po.value(QStringLiteral("y_mm"));
            AiPoint2dMm pt;
            if (!readFiniteDouble(vx, pt.xMm) || !readFiniteDouble(vy, pt.yMm)) {
                if (errOut) *errOut = QStringLiteral("Помещение '%1': точка %2 в 'polygon_mm' должна быть парой чисел [x, y].").arg(r.id).arg(i + 1);
                return false;
            }
            r.polygonMm.append(pt);
        }
        if (r.polygonMm.size() >= 3 && !r.hasBoundsMm) {
            double minX = r.polygonMm.first().xMm, maxX = minX;
            double minY = r.polygonMm.first().yMm, maxY = minY;
            for (const AiPoint2dMm &pt : r.polygonMm) {
                minX = std::min(minX, pt.xMm);
                maxX = std::max(maxX, pt.xMm);
                minY = std::min(minY, pt.yMm);
                maxY = std::max(maxY, pt.yMm);
            }
            r.boundsMm = AiRectMm{minX, minY, maxX, maxY};
            r.hasBoundsMm = true;
        }
    }
    if (obj.value(QStringLiteral("wall_ids")).isArray()) {
        r.wallIds = readStringList(obj.value(QStringLiteral("wall_ids")).toArray());
    }
    r.extra = unknownFields(obj, {"id", "number", "name", "level", "area_m2", "bounds_mm", "bounds_axes", "bounds_axes_or_mm", "polygon_mm", "wall_ids"});
    out = r;
    return true;
}

QJsonObject AiBuildingRoof::toJson() const
{
    if (!present) return QJsonObject{};
    return withExtra(QJsonObject{
        {QStringLiteral("type"), type},
        {QStringLiteral("base_level"), baseLevel},
        {QStringLiteral("ridge_elevation_mm"), ridgeElevationMm},
        {QStringLiteral("slope_deg"), slopeDeg},
        {QStringLiteral("overhang_mm"), overhangMm},
        {QStringLiteral("ridge_axis"), ridgeAxis}
    }, extra);
}

bool AiBuildingRoof::fromJson(const QJsonObject &obj, AiBuildingRoof &out, QString *errOut)
{
    if (obj.isEmpty()) {
        out = AiBuildingRoof{};
        return true;
    }
    AiBuildingRoof r;
    r.present = true;
    r.type = obj.value(QStringLiteral("type")).toString().trimmed().toLower();
    if (r.type.isEmpty()) r.type = obj.value(QStringLiteral("roof_type")).toString().trimmed().toLower();
    r.baseLevel = obj.value(QStringLiteral("base_level")).toString().trimmed();
    r.ridgeAxis = obj.value(QStringLiteral("ridge_axis")).toString().trimmed().toLower();
    if (obj.contains(QStringLiteral("ridge_elevation_mm")) &&
        !readFiniteDouble(obj.value(QStringLiteral("ridge_elevation_mm")), r.ridgeElevationMm)) {
        if (errOut) *errOut = QStringLiteral("Поле 'roof.ridge_elevation_mm' должно быть числом.");
        return false;
    }
    if (obj.contains(QStringLiteral("slope_deg")) &&
        !readFiniteDouble(obj.value(QStringLiteral("slope_deg")), r.slopeDeg)) {
        if (errOut) *errOut = QStringLiteral("Поле 'roof.slope_deg' должно быть числом.");
        return false;
    }
    if (obj.contains(QStringLiteral("overhang_mm")) &&
        !readFiniteDouble(obj.value(QStringLiteral("overhang_mm")), r.overhangMm)) {
        if (errOut) *errOut = QStringLiteral("Поле 'roof.overhang_mm' должно быть числом.");
        return false;
    }
    r.extra = unknownFields(obj, {"type", "roof_type", "base_level", "ridge_axis", "ridge_elevation_mm", "slope_deg", "overhang_mm"});
    out = r;
    return true;
}

QJsonObject AiElectricalGroup::toJson() const
{
    return withExtra(QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("power_kw"), powerKw},
        {QStringLiteral("voltage_v"), voltageV},
        {QStringLiteral("breaker"), breaker},
        {QStringLiteral("cable"), cable}
    }, extra);
}

bool AiElectricalGroup::fromJson(const QJsonObject &obj, AiElectricalGroup &out, QString *errOut)
{
    AiElectricalGroup g;
    g.id = obj.value(QStringLiteral("id")).toString().trimmed();
    g.name = obj.value(QStringLiteral("name")).toString().trimmed();
    g.breaker = obj.value(QStringLiteral("breaker")).toString().trimmed();
    g.cable = obj.value(QStringLiteral("cable")).toString().trimmed();
    if (!readFiniteDouble(obj.value(QStringLiteral("power_kw")), g.powerKw)) {
        if (errOut) *errOut = QStringLiteral("Группа ЭОМ '%1' должна содержать числовое 'power_kw'.").arg(g.id);
        return false;
    }
    if (obj.contains(QStringLiteral("voltage_v"))) {
        if (!readFiniteDouble(obj.value(QStringLiteral("voltage_v")), g.voltageV)) {
            if (errOut) *errOut = QStringLiteral("Группа ЭОМ '%1' содержит некорректное 'voltage_v'.").arg(g.id);
            return false;
        }
    }
    g.extra = unknownFields(obj, {"id", "name", "breaker", "cable", "power_kw", "voltage_v"});
    out = g;
    return true;
}

double AiElectricalPanel::totalInstalledPowerKw() const
{
    double sum = 0.0;
    for (const AiElectricalGroup &g : groups) {
        sum += g.powerKw;
    }
    return sum;
}

QJsonObject AiElectricalPanel::toJson() const
{
    QJsonArray gArr;
    for (const AiElectricalGroup &g : groups) {
        gArr.append(g.toJson());
    }
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("level"), level},
        {QStringLiteral("host_wall_id"), hostWallId},
        {QStringLiteral("offset_mm"), offsetMm},
        {QStringLiteral("voltage_v"), voltageV},
        {QStringLiteral("cos_phi"), cosPhi},
        {QStringLiteral("groups"), gArr}
    };
    if (demandFactor > 0.0) obj.insert(QStringLiteral("demand_factor"), demandFactor);
    if (maxPowerKw > 0.0) obj.insert(QStringLiteral("max_power_kw"), maxPowerKw);
    if (!mainBreaker.isEmpty()) obj.insert(QStringLiteral("main_breaker"), mainBreaker);
    if (!inputCable.isEmpty()) obj.insert(QStringLiteral("input_cable"), inputCable);
    return withExtra(obj, extra);
}

bool AiElectricalPanel::fromJson(const QJsonObject &obj, AiElectricalPanel &out, QString *errOut)
{
    AiElectricalPanel p;
    p.id = obj.value(QStringLiteral("id")).toString().trimmed();
    p.name = obj.value(QStringLiteral("name")).toString().trimmed();
    p.level = obj.value(QStringLiteral("level")).toString().trimmed();
    p.hostWallId = obj.value(QStringLiteral("host_wall_id")).toString().trimmed();
    p.mainBreaker = obj.value(QStringLiteral("main_breaker")).toString().trimmed();
    p.inputCable = obj.value(QStringLiteral("input_cable")).toString().trimmed();

    if (obj.contains(QStringLiteral("offset_mm")) && !readFiniteDouble(obj.value(QStringLiteral("offset_mm")), p.offsetMm)) {
        if (errOut) *errOut = QStringLiteral("Щит '%1' содержит некорректное 'offset_mm'.").arg(p.id);
        return false;
    }
    if (obj.contains(QStringLiteral("voltage_v")) && !readFiniteDouble(obj.value(QStringLiteral("voltage_v")), p.voltageV)) {
        if (errOut) *errOut = QStringLiteral("Щит '%1' содержит некорректное 'voltage_v'.").arg(p.id);
        return false;
    }
    if (obj.contains(QStringLiteral("cos_phi")) && !readFiniteDouble(obj.value(QStringLiteral("cos_phi")), p.cosPhi)) {
        if (errOut) *errOut = QStringLiteral("Щит '%1' содержит некорректное 'cos_phi'.").arg(p.id);
        return false;
    }
    if (obj.contains(QStringLiteral("demand_factor")) && !readFiniteDouble(obj.value(QStringLiteral("demand_factor")), p.demandFactor)) {
        if (errOut) *errOut = QStringLiteral("Щит '%1' содержит некорректное 'demand_factor'.").arg(p.id);
        return false;
    }
    if (obj.contains(QStringLiteral("max_power_kw")) && !readFiniteDouble(obj.value(QStringLiteral("max_power_kw")), p.maxPowerKw)) {
        if (errOut) *errOut = QStringLiteral("Щит '%1' содержит некорректное 'max_power_kw'.").arg(p.id);
        return false;
    }
    const QJsonArray gArr = obj.value(QStringLiteral("groups")).toArray();
    for (int i = 0; i < gArr.size(); ++i) {
        if (!gArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Группа %1 щита '%2' должна быть объектом.").arg(i).arg(p.id);
            return false;
        }
        AiElectricalGroup g;
        if (!AiElectricalGroup::fromJson(gArr.at(i).toObject(), g, errOut)) return false;
        p.groups.append(g);
    }
    p.extra = unknownFields(obj, {"id", "name", "level", "host_wall_id", "main_breaker", "input_cable", "offset_mm", "voltage_v", "cos_phi", "demand_factor", "max_power_kw", "groups"});
    out = p;
    return true;
}

QJsonObject AiHeatingSpec::toJson() const
{
    if (!present) return QJsonObject{};
    return withExtra(QJsonObject{
        {QStringLiteral("design_heat_loss_kw"), designHeatLossKw},
        {QStringLiteral("boiler_kw"), boilerKw},
        {QStringLiteral("boiler_room_id"), boilerRoomId},
        {QStringLiteral("radiators_count"), radiatorsCount}
    }, extra);
}

bool AiHeatingSpec::fromJson(const QJsonObject &obj, AiHeatingSpec &out, QString *errOut)
{
    if (obj.isEmpty()) {
        out = AiHeatingSpec{};
        return true;
    }
    AiHeatingSpec h;
    h.present = true;
    if (obj.contains(QStringLiteral("design_heat_loss_kw")) &&
        !readFiniteDouble(obj.value(QStringLiteral("design_heat_loss_kw")), h.designHeatLossKw)) {
        if (errOut) *errOut = QStringLiteral("Поле 'mep.heating.design_heat_loss_kw' должно быть числом.");
        return false;
    }
    if (obj.contains(QStringLiteral("boiler_kw")) &&
        !readFiniteDouble(obj.value(QStringLiteral("boiler_kw")), h.boilerKw)) {
        if (errOut) *errOut = QStringLiteral("Поле 'mep.heating.boiler_kw' должно быть числом.");
        return false;
    }
    h.boilerRoomId = obj.value(QStringLiteral("boiler_room_id")).toString().trimmed();
    if (obj.contains(QStringLiteral("radiators_count")) && !obj.value(QStringLiteral("radiators_count")).isDouble()) {
        if (errOut) *errOut = QStringLiteral("Поле 'mep.heating.radiators_count' должно быть числом.");
        return false;
    }
    h.radiatorsCount = obj.value(QStringLiteral("radiators_count")).toInt(0);
    h.extra = unknownFields(obj, {"design_heat_loss_kw", "boiler_kw", "boiler_room_id", "radiators_count"});
    out = h;
    return true;
}

QJsonObject AiMepSystem::toJson() const
{
    QJsonObject obj{{QStringLiteral("id"), id}};
    if (!name.isEmpty()) obj.insert(QStringLiteral("name"), name);
    if (!kind.isEmpty()) obj.insert(QStringLiteral("kind"), kind);
    return withExtra(obj, extra);
}

bool AiMepSystem::fromJson(const QJsonObject &obj, AiMepSystem &out, QString *errOut)
{
    AiMepSystem s;
    s.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (s.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Система в 'mep.systems' не содержит 'id'.");
        return false;
    }
    s.name = obj.value(QStringLiteral("name")).toString().trimmed();
    s.kind = normKey(obj.value(QStringLiteral("kind")).toString());
    s.extra = unknownFields(obj, {"id", "name", "kind"});
    out = s;
    return true;
}

double AiMepSegment::lengthMm() const
{
    return std::hypot(endMm[0] - startMm[0], endMm[1] - startMm[1], endMm[2] - startMm[2]);
}

QJsonObject AiMepSegment::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("start_mm"), vec3ToJson(startMm)},
        {QStringLiteral("end_mm"), vec3ToJson(endMm)}
    };
    if (isRound()) {
        obj.insert(QStringLiteral("diameter_mm"), diameterMm);
    } else {
        obj.insert(QStringLiteral("width_mm"), widthMm);
        obj.insert(QStringLiteral("height_mm"), heightMm);
    }
    if (!system.isEmpty()) obj.insert(QStringLiteral("system"), system);
    if (!level.isEmpty()) obj.insert(QStringLiteral("level"), level);
    if (!material.isEmpty()) obj.insert(QStringLiteral("material"), material);
    if (!mark.isEmpty()) obj.insert(QStringLiteral("mark"), mark);
    return withExtra(obj, extra);
}

bool AiMepSegment::fromJson(const QJsonObject &obj, AiMepSegment &out, QString *errOut)
{
    AiMepSegment s;
    s.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (s.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Участок в 'mep.segments' не содержит 'id'.");
        return false;
    }
    s.system = obj.value(QStringLiteral("system")).toString().trimmed();
    s.level = obj.value(QStringLiteral("level")).toString().trimmed();
    s.material = obj.value(QStringLiteral("material")).toString().trimmed();
    s.mark = obj.value(QStringLiteral("mark")).toString().trimmed();
    if (!readVec3(obj.value(QStringLiteral("start_mm")), s.startMm) ||
        !readVec3(obj.value(QStringLiteral("end_mm")), s.endMm)) {
        if (errOut) *errOut = QStringLiteral("Участок '%1': 'start_mm' и 'end_mm' должны быть массивами из трёх чисел [x, y, z].").arg(s.id);
        return false;
    }
    const std::array<std::pair<QString, double *>, 3> sizes{{
        {QStringLiteral("diameter_mm"), &s.diameterMm},
        {QStringLiteral("width_mm"), &s.widthMm},
        {QStringLiteral("height_mm"), &s.heightMm}
    }};
    for (const auto &[key, target] : sizes) {
        if (obj.contains(key) && !readFiniteDouble(obj.value(key), *target)) {
            if (errOut) *errOut = QStringLiteral("Участок '%1' содержит некорректное '%2'.").arg(s.id, key);
            return false;
        }
    }
    if (s.diameterMm > 0.0 && (s.widthMm > 0.0 || s.heightMm > 0.0)) {
        if (errOut) *errOut = QStringLiteral("Участок '%1': задайте либо 'diameter_mm', либо 'width_mm' и 'height_mm', но не оба варианта.").arg(s.id);
        return false;
    }
    s.kind = normKey(obj.value(QStringLiteral("kind")).toString());
    if (s.kind.isEmpty()) {
        s.kind = s.isRound() ? QStringLiteral("pipe") : QStringLiteral("duct");
    }
    if (s.kind != QLatin1String("pipe") && s.kind != QLatin1String("duct") && s.kind != QLatin1String("cable_tray")) {
        if (errOut) *errOut = QStringLiteral("Участок '%1': неизвестный вид '%2' (допустимы pipe, duct, cable_tray).").arg(s.id, s.kind);
        return false;
    }
    s.extra = unknownFields(obj, {"id", "kind", "start_mm", "end_mm", "diameter_mm", "width_mm", "height_mm", "system", "level", "material", "mark"});
    out = s;
    return true;
}

QJsonObject AiMepTerminal::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("position_mm"), vec3ToJson(positionMm)},
        {QStringLiteral("size_mm"), vec3ToJson(sizeMm)}
    };
    if (!system.isEmpty()) obj.insert(QStringLiteral("system"), system);
    if (!level.isEmpty()) obj.insert(QStringLiteral("level"), level);
    if (!kind.isEmpty()) obj.insert(QStringLiteral("kind"), kind);
    if (!name.isEmpty()) obj.insert(QStringLiteral("name"), name);
    if (!material.isEmpty()) obj.insert(QStringLiteral("material"), material);
    if (!mark.isEmpty()) obj.insert(QStringLiteral("mark"), mark);
    return withExtra(obj, extra);
}

bool AiMepTerminal::fromJson(const QJsonObject &obj, AiMepTerminal &out, QString *errOut)
{
    AiMepTerminal t;
    t.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (t.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Устройство в 'mep.terminals' не содержит 'id'.");
        return false;
    }
    if (!readVec3(obj.value(QStringLiteral("position_mm")), t.positionMm) ||
        !readVec3(obj.value(QStringLiteral("size_mm")), t.sizeMm)) {
        if (errOut) *errOut = QStringLiteral("Устройство '%1': 'position_mm' и 'size_mm' должны быть массивами из трёх чисел [x, y, z].").arg(t.id);
        return false;
    }
    t.system = obj.value(QStringLiteral("system")).toString().trimmed();
    t.level = obj.value(QStringLiteral("level")).toString().trimmed();
    t.kind = normKey(obj.value(QStringLiteral("kind")).toString());
    t.name = obj.value(QStringLiteral("name")).toString().trimmed();
    t.material = obj.value(QStringLiteral("material")).toString().trimmed();
    t.mark = obj.value(QStringLiteral("mark")).toString().trimmed();
    t.extra = unknownFields(obj, {"id", "position_mm", "size_mm", "system", "level", "kind", "name", "material", "mark"});
    out = t;
    return true;
}

double AiBuildingMep::totalElectricalPowerKw() const
{
    double sum = 0.0;
    for (const AiElectricalPanel &p : electricalPanels) {
        sum += p.totalInstalledPowerKw();
    }
    return sum;
}

QJsonObject AiBuildingMep::toJson() const
{
    if (!present) return QJsonObject{};
    QJsonArray pArr;
    for (const AiElectricalPanel &p : electricalPanels) {
        pArr.append(p.toJson());
    }
    QJsonObject obj{
        {QStringLiteral("electrical_panels"), pArr}
    };
    if (heating.present) {
        obj.insert(QStringLiteral("heating"), heating.toJson());
    }
    // Пустые списки не пишутся: хеш моделей без трасс остаётся прежним.
    const auto insertList = [&obj](const QString &key, const auto &list) {
        if (list.isEmpty()) return;
        QJsonArray arr;
        for (const auto &item : list) arr.append(item.toJson());
        obj.insert(key, arr);
    };
    insertList(QStringLiteral("systems"), systems);
    insertList(QStringLiteral("segments"), segments);
    insertList(QStringLiteral("terminals"), terminals);
    return withExtra(obj, extra);
}

bool AiBuildingMep::fromJson(const QJsonObject &obj, AiBuildingMep &out, QString *errOut)
{
    if (obj.isEmpty()) {
        out = AiBuildingMep{};
        return true;
    }
    AiBuildingMep m;
    m.present = true;
    const QJsonArray pArr = obj.value(QStringLiteral("electrical_panels")).toArray();
    for (int i = 0; i < pArr.size(); ++i) {
        if (!pArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент mep.electrical_panels[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiElectricalPanel p;
        if (!AiElectricalPanel::fromJson(pArr.at(i).toObject(), p, errOut)) return false;
        m.electricalPanels.append(p);
    }
    if (obj.contains(QStringLiteral("heating"))) {
        if (!obj.value(QStringLiteral("heating")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'mep.heating' должно быть объектом.");
            return false;
        }
        if (!AiHeatingSpec::fromJson(obj.value(QStringLiteral("heating")).toObject(), m.heating, errOut)) {
            return false;
        }
    }
    if (!readObjectList(obj, QStringLiteral("systems"), m.systems, errOut) ||
        !readObjectList(obj, QStringLiteral("segments"), m.segments, errOut) ||
        !readObjectList(obj, QStringLiteral("terminals"), m.terminals, errOut)) {
        return false;
    }
    m.extra = unknownFields(obj, {"electrical_panels", "heating", "systems", "segments", "terminals"});
    out = m;
    return true;
}

bool AiTwinArtifact::isExtractionSource() const
{
    // Twins extracted before the role was stored are recognised by the status that only extraction writes.
    return extra.value(QStringLiteral("role")).toString() == QLatin1String("source") ||
           (status == QLatin1String("in_sync") && logicalId.startsWith(QLatin1String("dwg_")));
}

QJsonObject AiTwinArtifact::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("path"), path},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("depends_on"), QJsonArray::fromStringList(dependsOn)},
        {QStringLiteral("status"), status.isEmpty() ? QStringLiteral("pending") : status}
    };
    if (!sourceIrSha256.isEmpty()) {
        obj.insert(QStringLiteral("source_ir_sha256"), sourceIrSha256);
    }
    if (!fileSha256.isEmpty()) {
        obj.insert(QStringLiteral("file_sha256"), fileSha256);
    }
    return withExtra(obj, extra);
}

bool AiTwinArtifact::fromJson(const QJsonObject &obj, AiTwinArtifact &out, QString *errOut)
{
    AiTwinArtifact a;
    a.logicalId = obj.value(QStringLiteral("logical_id")).toString().trimmed();
    a.path = obj.value(QStringLiteral("path")).toString().trimmed();
    a.kind = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
    a.dependsOn = readStringList(obj.value(QStringLiteral("depends_on")).toArray());
    a.sourceIrSha256 = obj.value(QStringLiteral("source_ir_sha256")).toString().trimmed().toLower();
    a.fileSha256 = obj.value(QStringLiteral("file_sha256")).toString().trimmed().toLower();
    a.status = obj.value(QStringLiteral("status")).toString(QStringLiteral("pending")).trimmed().toLower();
    if (a.path.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Артефакт '%1' не содержит 'path'.").arg(a.logicalId);
        return false;
    }
    a.extra = unknownFields(obj, {"logical_id", "path", "kind", "depends_on", "status", "source_ir_sha256", "file_sha256"});
    out = a;
    return true;
}

QJsonObject AiResolvedWall::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("level"), level},
        {QStringLiteral("type"), type},
        {QStringLiteral("thickness_mm"), thicknessMm},
        {QStringLiteral("load_bearing"), loadBearing},
        {QStringLiteral("start_mm"), startMm.toJson()},
        {QStringLiteral("end_mm"), endMm.toJson()},
        {QStringLiteral("length_mm"), std::round(lengthMm * 1000.0) / 1000.0}
    };
}

QJsonObject AiIrValidationIssue::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("severity"), severity},
        {QStringLiteral("rule"), rule},
        {QStringLiteral("code"), code},
        {QStringLiteral("element_id"), elementId},
        {QStringLiteral("message"), message}
    };
    if (!details.isEmpty()) {
        obj.insert(QStringLiteral("details"), details);
    }
    return obj;
}

QJsonObject AiIrValidationReport::toJson() const
{
    QJsonArray errArr;
    for (const AiIrValidationIssue &i : errors) errArr.append(i.toJson());
    QJsonArray warnArr;
    for (const AiIrValidationIssue &i : warnings) warnArr.append(i.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("ir_sha256"), irSha256},
        {QStringLiteral("error_count"), errors.size()},
        {QStringLiteral("warning_count"), warnings.size()},
        {QStringLiteral("errors"), errArr},
        {QStringLiteral("warnings"), warnArr},
        {QStringLiteral("summary"), summary}
    };
}

QStringList AiInterfaceRequest::allowedKinds()
{
    return {
        QStringLiteral("opening"),
        QStringLiteral("clearance"),
        QStringLiteral("mount_point"),
        QStringLiteral("load_budget"),
        QStringLiteral("interface_port"),
        QStringLiteral("clash_resolution")
    };
}

QStringList AiInterfaceRequest::allowedStatuses()
{
    return {
        QStringLiteral("open"),
        QStringLiteral("accepted"),
        QStringLiteral("rejected"),
        QStringLiteral("resolved")
    };
}

QJsonObject AiInterfaceRequest::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("from_scope"), fromScope},
        {QStringLiteral("to_scope"), toScope},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("status"), status.isEmpty() ? QStringLiteral("open") : status}
    };
    if (!targetElementId.isEmpty()) o.insert(QStringLiteral("target_element_id"), targetElementId);
    if (hasLocation) o.insert(QStringLiteral("location_mm"), vec3ToJson(locationMm));
    if (hasSize) o.insert(QStringLiteral("size_mm"), vec3ToJson(sizeMm));
    if (!reason.isEmpty()) o.insert(QStringLiteral("reason"), reason);
    if (!resolutionRef.isEmpty()) o.insert(QStringLiteral("resolution_ref"), resolutionRef);
    return withExtra(o, extra);
}

bool AiInterfaceRequest::fromJson(const QJsonObject &obj, AiInterfaceRequest &out, QString *errOut)
{
    out = AiInterfaceRequest{};
    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (out.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Поле 'interface_requests[].id' обязательно и не должно быть пустым.");
        return false;
    }
    out.fromScope = obj.value(QStringLiteral("from_scope")).toString().trimmed();
    out.toScope = obj.value(QStringLiteral("to_scope")).toString().trimmed();
    out.kind = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
    out.targetElementId = obj.value(QStringLiteral("target_element_id")).toString().trimmed();
    if (obj.contains(QStringLiteral("location_mm"))) {
        if (!readVec3(obj.value(QStringLiteral("location_mm")), out.locationMm)) {
            if (errOut) *errOut = QStringLiteral("Поле 'interface_requests[].location_mm' для '%1' должно быть массивом из 3 чисел.").arg(out.id);
            return false;
        }
        out.hasLocation = true;
    }
    if (obj.contains(QStringLiteral("size_mm"))) {
        if (!readVec3(obj.value(QStringLiteral("size_mm")), out.sizeMm)) {
            if (errOut) *errOut = QStringLiteral("Поле 'interface_requests[].size_mm' для '%1' должно быть массивом из 3 чисел.").arg(out.id);
            return false;
        }
        out.hasSize = true;
    }
    const QString st = obj.value(QStringLiteral("status")).toString().trimmed().toLower();
    out.status = st.isEmpty() ? QStringLiteral("open") : st;
    out.reason = obj.value(QStringLiteral("reason")).toString();
    out.resolutionRef = obj.value(QStringLiteral("resolution_ref")).toString().trimmed();
    out.extra = unknownFields(obj, {
        "id", "from_scope", "to_scope", "kind", "target_element_id",
        "location_mm", "size_mm", "status", "reason", "resolution_ref"
    });
    return true;
}

QStringList AiWorkPackageSpec::allowedStatuses()
{
    return {
        QStringLiteral("pending"),
        QStringLiteral("running"),
        QStringLiteral("needs_fix"),
        QStringLiteral("clash"),
        QStringLiteral("verified"),
        QStringLiteral("stale")
    };
}

QJsonObject AiWorkPackageSpec::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("owner_scope"), ownerScope},
        {QStringLiteral("status"), status.isEmpty() ? QStringLiteral("pending") : status}
    };
    if (!title.isEmpty()) o.insert(QStringLiteral("title"), title);
    if (!dependsOn.isEmpty()) o.insert(QStringLiteral("depends_on"), QJsonArray::fromStringList(dependsOn));
    if (!inputs.isEmpty()) o.insert(QStringLiteral("inputs"), QJsonArray::fromStringList(inputs));
    if (!outputs.isEmpty()) o.insert(QStringLiteral("outputs"), QJsonArray::fromStringList(outputs));
    if (!lastIrSha256.isEmpty()) o.insert(QStringLiteral("last_ir_sha256"), lastIrSha256);
    if (openRequestsCount > 0) o.insert(QStringLiteral("open_requests_count"), openRequestsCount);
    return withExtra(o, extra);
}

bool AiWorkPackageSpec::fromJson(const QJsonObject &obj, AiWorkPackageSpec &out, QString *errOut)
{
    out = AiWorkPackageSpec{};
    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (out.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Поле 'work_packages[].id' обязательно и не должно быть пустым.");
        return false;
    }
    out.title = obj.value(QStringLiteral("title")).toString().trimmed();
    out.ownerScope = obj.value(QStringLiteral("owner_scope")).toString().trimmed();
    auto readStrList = [](const QJsonValue &v) -> QStringList {
        QStringList res;
        for (const QJsonValue &it : v.toArray()) {
            const QString s = it.toString().trimmed();
            if (!s.isEmpty()) res.append(s);
        }
        return res;
    };
    out.dependsOn = readStrList(obj.value(QStringLiteral("depends_on")));
    out.inputs = readStrList(obj.value(QStringLiteral("inputs")));
    out.outputs = readStrList(obj.value(QStringLiteral("outputs")));
    const QString st = obj.value(QStringLiteral("status")).toString().trimmed().toLower();
    out.status = st.isEmpty() ? QStringLiteral("pending") : st;
    out.lastIrSha256 = obj.value(QStringLiteral("last_ir_sha256")).toString().trimmed();
    out.openRequestsCount = std::max(0, obj.value(QStringLiteral("open_requests_count")).toInt(0));
    out.extra = unknownFields(obj, {
        "id", "title", "owner_scope", "depends_on", "inputs", "outputs",
        "status", "last_ir_sha256", "open_requests_count"
    });
    return true;
}

QJsonObject AiTwinPort3d::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("position_mm"), vec3ToJson(positionMm)},
        {QStringLiteral("direction"), vec3ToJson(direction)}
    };
    if (!nodeId.isEmpty()) o.insert(QStringLiteral("node_id"), nodeId);
    if (!medium.isEmpty()) o.insert(QStringLiteral("medium"), medium);
    if (diameterMm > 0.0) o.insert(QStringLiteral("diameter_mm"), diameterMm);
    if (widthMm > 0.0) o.insert(QStringLiteral("width_mm"), widthMm);
    if (heightMm > 0.0) o.insert(QStringLiteral("height_mm"), heightMm);
    return withExtra(o, extra);
}

bool AiTwinPort3d::fromJson(const QJsonObject &obj, AiTwinPort3d &out, QString *errOut)
{
    out = AiTwinPort3d{};
    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (out.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Поле 'ports[].id' обязательно и не должно быть пустым.");
        return false;
    }
    out.nodeId = obj.value(QStringLiteral("node_id")).toString().trimmed();
    if (out.nodeId.isEmpty()) out.nodeId = obj.value(QStringLiteral("owner_id")).toString().trimmed();
    if (obj.contains(QStringLiteral("position_mm")) && !readVec3(obj.value(QStringLiteral("position_mm")), out.positionMm)) {
        if (errOut) *errOut = QStringLiteral("Поле 'ports[].position_mm' для '%1' должно быть массивом из 3 чисел.").arg(out.id);
        return false;
    }
    if (obj.contains(QStringLiteral("direction"))) {
        if (!readVec3(obj.value(QStringLiteral("direction")), out.direction)) {
            if (errOut) *errOut = QStringLiteral("Поле 'ports[].direction' для '%1' должно быть массивом из 3 чисел.").arg(out.id);
            return false;
        }
    }
    out.medium = obj.value(QStringLiteral("medium")).toString().trimmed();
    if (obj.contains(QStringLiteral("diameter_mm"))) {
        out.diameterMm = obj.value(QStringLiteral("diameter_mm")).toDouble(0.0);
    } else if (obj.contains(QStringLiteral("size_mm")) && obj.value(QStringLiteral("size_mm")).isDouble()) {
        out.diameterMm = obj.value(QStringLiteral("size_mm")).toDouble(0.0);
    }
    out.widthMm = obj.value(QStringLiteral("width_mm")).toDouble(0.0);
    out.heightMm = obj.value(QStringLiteral("height_mm")).toDouble(0.0);
    out.extra = unknownFields(obj, {
        "id", "node_id", "owner_id", "position_mm", "direction",
        "medium", "diameter_mm", "size_mm", "width_mm", "height_mm"
    });
    return true;
}

double AiTwinRoute3d::totalLengthMm() const
{
    double sum = 0.0;
    for (int i = 1; i < waypointsMm.size(); ++i) {
        const double dx = waypointsMm[i][0] - waypointsMm[i - 1][0];
        const double dy = waypointsMm[i][1] - waypointsMm[i - 1][1];
        const double dz = waypointsMm[i][2] - waypointsMm[i - 1][2];
        sum += std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    return sum;
}

QJsonObject AiTwinRoute3d::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("from_port_id"), fromPortId},
        {QStringLiteral("to_port_id"), toPortId},
        {QStringLiteral("kind"), kind.isEmpty() ? QStringLiteral("pipe") : kind}
    };
    if (!system.isEmpty()) o.insert(QStringLiteral("system"), system);
    if (!medium.isEmpty()) o.insert(QStringLiteral("medium"), medium);
    if (diameterMm > 0.0) o.insert(QStringLiteral("diameter_mm"), diameterMm);
    if (widthMm > 0.0) o.insert(QStringLiteral("width_mm"), widthMm);
    if (heightMm > 0.0) o.insert(QStringLiteral("height_mm"), heightMm);
    if (minBendRadiusMm > 0.0) o.insert(QStringLiteral("min_bend_radius_mm"), minBendRadiusMm);
    if (std::abs(slopePct) > 1e-9) o.insert(QStringLiteral("slope_pct"), slopePct);
    if (!waypointsMm.isEmpty()) {
        QJsonArray wp;
        for (const auto &p : waypointsMm) wp.append(vec3ToJson(p));
        o.insert(QStringLiteral("waypoints_mm"), wp);
    }
    return withExtra(o, extra);
}

bool AiTwinRoute3d::fromJson(const QJsonObject &obj, AiTwinRoute3d &out, QString *errOut)
{
    out = AiTwinRoute3d{};
    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (out.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Поле 'routes_3d[].id' обязательно и не должно быть пустым.");
        return false;
    }
    out.fromPortId = obj.value(QStringLiteral("from_port_id")).toString().trimmed();
    out.toPortId = obj.value(QStringLiteral("to_port_id")).toString().trimmed();
    out.system = obj.value(QStringLiteral("system")).toString().trimmed();
    out.medium = obj.value(QStringLiteral("medium")).toString().trimmed();
    const QString k = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
    out.kind = k.isEmpty() ? QStringLiteral("pipe") : k;
    out.diameterMm = obj.value(QStringLiteral("diameter_mm")).toDouble(0.0);
    out.widthMm = obj.value(QStringLiteral("width_mm")).toDouble(0.0);
    out.heightMm = obj.value(QStringLiteral("height_mm")).toDouble(0.0);
    out.minBendRadiusMm = obj.value(QStringLiteral("min_bend_radius_mm")).toDouble(0.0);
    out.slopePct = obj.value(QStringLiteral("slope_pct")).toDouble(0.0);
    if (obj.contains(QStringLiteral("waypoints_mm"))) {
        if (!obj.value(QStringLiteral("waypoints_mm")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'routes_3d[].waypoints_mm' для '%1' должно быть массивом.").arg(out.id);
            return false;
        }
        const QJsonArray wp = obj.value(QStringLiteral("waypoints_mm")).toArray();
        for (int i = 0; i < wp.size(); ++i) {
            std::array<double, 3> p{0.0, 0.0, 0.0};
            if (!readVec3(wp.at(i), p)) {
                if (errOut) *errOut = QStringLiteral("Точка routes_3d[%1].waypoints_mm[%2] должна быть массивом из 3 чисел.").arg(out.id).arg(i);
                return false;
            }
            out.waypointsMm.append(p);
        }
    }
    out.extra = unknownFields(obj, {
        "id", "from_port_id", "to_port_id", "system", "medium", "kind",
        "diameter_mm", "width_mm", "height_mm", "min_bend_radius_mm", "slope_pct", "waypoints_mm"
    });
    return true;
}

QJsonObject AiStructuralBoxItem::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {isOriginCorner ? QStringLiteral("origin_mm") : QStringLiteral("position_mm"), vec3ToJson(positionMm)},
        {QStringLiteral("size_mm"), vec3ToJson(sizeMm)}
    };
    if (!level.isEmpty()) o.insert(QStringLiteral("level"), level);
    if (!name.isEmpty()) o.insert(QStringLiteral("name"), name);
    if (!material.isEmpty()) o.insert(QStringLiteral("material"), material);
    return withExtra(o, extra);
}

bool AiStructuralBoxItem::fromJson(const QJsonObject &obj, AiStructuralBoxItem &out, bool defaultOriginCorner, QString *errOut)
{
    out = AiStructuralBoxItem{};
    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (out.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Элемент 'structural' должен содержать непустой 'id'.");
        return false;
    }
    out.level = obj.value(QStringLiteral("level")).toString().trimmed();
    out.name = obj.value(QStringLiteral("name")).toString().trimmed();
    out.material = obj.value(QStringLiteral("material")).toString().trimmed();
    if (obj.contains(QStringLiteral("origin_mm"))) {
        if (!readVec3(obj.value(QStringLiteral("origin_mm")), out.positionMm)) {
            if (errOut) *errOut = QStringLiteral("Поле 'origin_mm' для '%1' должно быть массивом из 3 чисел.").arg(out.id);
            return false;
        }
        out.isOriginCorner = true;
    } else if (obj.contains(QStringLiteral("position_mm"))) {
        if (!readVec3(obj.value(QStringLiteral("position_mm")), out.positionMm)) {
            if (errOut) *errOut = QStringLiteral("Поле 'position_mm' для '%1' должно быть массивом из 3 чисел.").arg(out.id);
            return false;
        }
        out.isOriginCorner = defaultOriginCorner;
    } else {
        out.isOriginCorner = defaultOriginCorner;
    }
    if (!readVec3(obj.value(QStringLiteral("size_mm")), out.sizeMm)) {
        if (errOut) *errOut = QStringLiteral("Поле 'size_mm' для '%1' должно быть массивом из 3 чисел.").arg(out.id);
        return false;
    }
    out.extra = unknownFields(obj, {"id", "level", "name", "material", "origin_mm", "position_mm", "size_mm"});
    return true;
}

double AiStructuralLinearItem::lengthMm() const
{
    const double dx = endMm[0] - startMm[0];
    const double dy = endMm[1] - startMm[1];
    const double dz = endMm[2] - startMm[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

QJsonObject AiStructuralLinearItem::toJson() const
{
    QJsonObject o{
        {QStringLiteral("id"), id},
        {QStringLiteral("start_mm"), vec3ToJson(startMm)},
        {QStringLiteral("end_mm"), vec3ToJson(endMm)},
        {QStringLiteral("width_mm"), widthMm},
        {QStringLiteral("height_mm"), heightMm}
    };
    if (!level.isEmpty()) o.insert(QStringLiteral("level"), level);
    if (!name.isEmpty()) o.insert(QStringLiteral("name"), name);
    if (!material.isEmpty()) o.insert(QStringLiteral("material"), material);
    return withExtra(o, extra);
}

bool AiStructuralLinearItem::fromJson(const QJsonObject &obj, AiStructuralLinearItem &out, QString *errOut)
{
    out = AiStructuralLinearItem{};
    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (out.id.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Линейный элемент 'structural' должен содержать непустой 'id'.");
        return false;
    }
    out.level = obj.value(QStringLiteral("level")).toString().trimmed();
    out.name = obj.value(QStringLiteral("name")).toString().trimmed();
    out.material = obj.value(QStringLiteral("material")).toString().trimmed();
    if (!readVec3(obj.value(QStringLiteral("start_mm")), out.startMm) ||
        !readVec3(obj.value(QStringLiteral("end_mm")), out.endMm)) {
        if (errOut) *errOut = QStringLiteral("Поля 'start_mm' и 'end_mm' для '%1' должны быть массивами из 3 чисел.").arg(out.id);
        return false;
    }
    out.widthMm = obj.value(QStringLiteral("width_mm")).toDouble(0.0);
    out.heightMm = obj.value(QStringLiteral("height_mm")).toDouble(0.0);
    out.extra = unknownFields(obj, {"id", "level", "name", "material", "start_mm", "end_mm", "width_mm", "height_mm"});
    return true;
}

bool AiBuildingStructural::isEmpty() const
{
    return footings.isEmpty() && columns.isEmpty() && beams.isEmpty() && slabs.isEmpty() && members.isEmpty();
}

QJsonObject AiBuildingStructural::toJson() const
{
    QJsonObject o;
    auto writeBox = [&](const char *k, const QList<AiStructuralBoxItem> &list) {
        if (list.isEmpty()) return;
        QJsonArray arr;
        for (const auto &it : list) arr.append(it.toJson());
        o.insert(QLatin1String(k), arr);
    };
    auto writeLin = [&](const char *k, const QList<AiStructuralLinearItem> &list) {
        if (list.isEmpty()) return;
        QJsonArray arr;
        for (const auto &it : list) arr.append(it.toJson());
        o.insert(QLatin1String(k), arr);
    };
    writeBox("footings", footings);
    writeBox("columns", columns);
    writeLin("beams", beams);
    writeBox("slabs", slabs);
    writeLin("members", members);
    return withExtra(o, extra);
}

bool AiBuildingStructural::fromJson(const QJsonObject &obj, AiBuildingStructural &out, QString *errOut)
{
    out = AiBuildingStructural{};
    out.present = true;
    auto readBox = [&](const char *k, QList<AiStructuralBoxItem> &list, bool defaultCorner) -> bool {
        const QString key = QLatin1String(k);
        if (!obj.contains(key)) return true;
        if (!obj.value(key).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'structural.%1' должно быть массивом.").arg(key);
            return false;
        }
        for (const QJsonValue &v : obj.value(key).toArray()) {
            AiStructuralBoxItem it;
            if (!AiStructuralBoxItem::fromJson(v.toObject(), it, defaultCorner, errOut)) return false;
            list.append(it);
        }
        return true;
    };
    auto readLin = [&](const char *k, QList<AiStructuralLinearItem> &list) -> bool {
        const QString key = QLatin1String(k);
        if (!obj.contains(key)) return true;
        if (!obj.value(key).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'structural.%1' должно быть массивом.").arg(key);
            return false;
        }
        for (const QJsonValue &v : obj.value(key).toArray()) {
            AiStructuralLinearItem it;
            if (!AiStructuralLinearItem::fromJson(v.toObject(), it, errOut)) return false;
            list.append(it);
        }
        return true;
    };
    if (!readBox("footings", out.footings, false)) return false;
    if (!readBox("columns", out.columns, false)) return false;
    if (!readLin("beams", out.beams)) return false;
    if (!readBox("slabs", out.slabs, true)) return false;
    if (!readLin("members", out.members)) return false;
    out.extra = unknownFields(obj, {"footings", "columns", "beams", "slabs", "members"});
    return true;
}

QString AiBuildingIr::effectiveDomain() const
{
    const QString d = domain.trimmed();
    if (!d.isEmpty()) {
        return d;
    }
    if (usesTwoLayerLayout && wallTypes.isEmpty() && walls.isEmpty() && rooms.isEmpty() &&
        (!nodes.isEmpty() || !constraints.isEmpty() || !parameters.isEmpty())) {
        return QStringLiteral("generic");
    }
    return QStringLiteral("aec_building_v1");
}

bool AiBuildingIr::isAecDomain() const
{
    const QString d = normKey(effectiveDomain());
    return d == QLatin1String("aec_building_v1") ||
           d == QLatin1String("aec") ||
           d == QLatin1String("building");
}

QJsonObject AiBuildingIr::toJson(bool includeArtifacts) const
{
    const bool twoLayer = usesTwoLayerLayout || !domain.isEmpty() ||
                          !parameters.isEmpty() || !nodes.isEmpty() || !constraints.isEmpty();

    QJsonArray wtArr;
    for (const AiWallType &wt : wallTypes) wtArr.append(wt.toJson());
    QJsonArray wallsArr;
    for (const AiBuildingWall &w : walls) wallsArr.append(w.toJson());
    QJsonArray openArr;
    for (const AiBuildingOpening &o : openings) openArr.append(o.toJson());
    QJsonArray roomArr;
    for (const AiBuildingRoom &r : rooms) roomArr.append(r.toJson());

    if (twoLayer) {
        QJsonArray xArr;
        for (const AiGridAxis &a : grid.x) xArr.append(a.toJson());
        QJsonArray yArr;
        for (const AiGridAxis &a : grid.y) yArr.append(a.toJson());
        QJsonArray zArr;
        for (const AiBuildingLevel &l : levels) {
            zArr.append(withExtra(QJsonObject{
                {QStringLiteral("id"), l.id},
                {QStringLiteral("name"), l.name},
                {QStringLiteral("coord_mm"), l.elevationMm},
                {QStringLiteral("meta"), withExtra(QJsonObject{
                    {QStringLiteral("slab_thickness_mm"), l.slabThicknessMm},
                    {QStringLiteral("clear_height_mm"), l.clearHeightMm}
                }, l.extra.value(QStringLiteral("meta")).toObject())}
            }, l.extra));
        }
        const QJsonObject datumsObj = withExtra(QJsonObject{
            {QStringLiteral("x"), xArr},
            {QStringLiteral("y"), yArr},
            {QStringLiteral("z"), zArr}
        }, datumsExtra);

        QJsonObject domData = domainDataExtra;
        if (isAecDomain() || !wallTypes.isEmpty() || !walls.isEmpty() || !openings.isEmpty() ||
            !shafts.isEmpty() || !rooms.isEmpty() || roof.present || mep.present) {
            domData.insert(QStringLiteral("wall_types"), wtArr);
            domData.insert(QStringLiteral("walls"), wallsArr);
            domData.insert(QStringLiteral("openings"), openArr);
            domData.insert(QStringLiteral("rooms"), roomArr);
            if (!shafts.isEmpty()) {
                QJsonArray shaftArr;
                for (const AiBuildingShaft &s : shafts) shaftArr.append(s.toJson());
                domData.insert(QStringLiteral("shafts"), shaftArr);
            }
            if (roof.present) {
                domData.insert(QStringLiteral("roof"), roof.toJson());
            }
            if (mep.present) {
                domData.insert(QStringLiteral("mep"), mep.toJson());
            }
            if (structural.present && !structural.isEmpty()) {
                domData.insert(QStringLiteral("structural"), structural.toJson());
            }
        }

        QJsonObject root{
            {QStringLiteral("schema_version"), schemaVersion},
            {QStringLiteral("domain"), effectiveDomain()},
            {QStringLiteral("project"), project.toJson(true)},
            {QStringLiteral("parameters"), parameters},
            {QStringLiteral("datums"), datumsObj},
            {QStringLiteral("nodes"), nodes},
            {QStringLiteral("constraints"), constraints},
            {QStringLiteral("domain_data"), domData}
        };
        if (!ports.isEmpty()) {
            QJsonArray pArr;
            for (const AiTwinPort3d &p : ports) pArr.append(p.toJson());
            root.insert(QStringLiteral("ports"), pArr);
        }
        if (!routes3d.isEmpty()) {
            QJsonArray rArr;
            for (const AiTwinRoute3d &r : routes3d) rArr.append(r.toJson());
            root.insert(QStringLiteral("routes_3d"), rArr);
        }
        if (!ownerScopes.isEmpty()) {
            root.insert(QStringLiteral("owner_scopes"), ownerScopes);
        }
        if (!interfaceRequests.isEmpty()) {
            QJsonArray irReqArr;
            for (const AiInterfaceRequest &r : interfaceRequests) irReqArr.append(r.toJson());
            root.insert(QStringLiteral("interface_requests"), irReqArr);
        }
        if (!workPackages.isEmpty()) {
            QJsonArray wpArr;
            for (const AiWorkPackageSpec &wp : workPackages) wpArr.append(wp.toJson());
            root.insert(QStringLiteral("work_packages"), wpArr);
        }
        if (includeArtifacts && !artifacts.isEmpty()) {
            QJsonArray artArr;
            for (const AiTwinArtifact &a : artifacts) artArr.append(a.toJson());
            root.insert(QStringLiteral("artifacts"), artArr);
        }
        return withExtra(root, rootExtra);
    }

    QJsonArray levelsArr;
    for (const AiBuildingLevel &l : levels) levelsArr.append(l.toJson());
    QJsonObject root{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("project"), project.toJson(false)},
        {QStringLiteral("grid"), grid.toJson()},
        {QStringLiteral("levels"), levelsArr},
        {QStringLiteral("wall_types"), wtArr},
        {QStringLiteral("walls"), wallsArr},
        {QStringLiteral("openings"), openArr},
        {QStringLiteral("rooms"), roomArr}
    };
    if (!shafts.isEmpty()) {
        QJsonArray shaftArr;
        for (const AiBuildingShaft &s : shafts) shaftArr.append(s.toJson());
        root.insert(QStringLiteral("shafts"), shaftArr);
    }
    if (roof.present) {
        root.insert(QStringLiteral("roof"), roof.toJson());
    }
    if (mep.present) {
        root.insert(QStringLiteral("mep"), mep.toJson());
    }
    if (structural.present && !structural.isEmpty()) {
        root.insert(QStringLiteral("structural"), structural.toJson());
    }
    if (!ports.isEmpty()) {
        QJsonArray pArr;
        for (const AiTwinPort3d &p : ports) pArr.append(p.toJson());
        root.insert(QStringLiteral("ports"), pArr);
    }
    if (!routes3d.isEmpty()) {
        QJsonArray rArr;
        for (const AiTwinRoute3d &r : routes3d) rArr.append(r.toJson());
        root.insert(QStringLiteral("routes_3d"), rArr);
    }
    if (!ownerScopes.isEmpty()) {
        root.insert(QStringLiteral("owner_scopes"), ownerScopes);
    }
    if (!interfaceRequests.isEmpty()) {
        QJsonArray irReqArr;
        for (const AiInterfaceRequest &r : interfaceRequests) irReqArr.append(r.toJson());
        root.insert(QStringLiteral("interface_requests"), irReqArr);
    }
    if (!workPackages.isEmpty()) {
        QJsonArray wpArr;
        for (const AiWorkPackageSpec &wp : workPackages) wpArr.append(wp.toJson());
        root.insert(QStringLiteral("work_packages"), wpArr);
    }
    if (includeArtifacts && !artifacts.isEmpty()) {
        QJsonArray artArr;
        for (const AiTwinArtifact &a : artifacts) artArr.append(a.toJson());
        root.insert(QStringLiteral("artifacts"), artArr);
    }
    return withExtra(root, rootExtra);
}

QByteArray AiBuildingIr::toCanonicalModelJson() const
{
    return QJsonDocument(toJson(false)).toJson(QJsonDocument::Compact);
}

QString AiBuildingIr::computeModelSha256() const
{
    return QString::fromLatin1(
        QCryptographicHash::hash(toCanonicalModelJson(), QCryptographicHash::Sha256).toHex());
}

bool AiBuildingIr::fromJson(const QJsonObject &obj, AiBuildingIr &out, QString *errOut)
{
    if (!obj.contains(QStringLiteral("schema_version")) || !obj.value(QStringLiteral("schema_version")).isDouble()) {
        if (errOut) {
            const QJsonValue v = obj.value(QStringLiteral("schema_version"));
            *errOut = v.isUndefined() ? QStringLiteral("Отсутствует или некорректен 'schema_version': поля нет, нужно число %1.").arg(kSupportedSchemaVersion)
                                      : QStringLiteral("Отсутствует или некорректен 'schema_version': нужно число %1 без кавычек. "
                                                       "Все числа модели записываются числами, а не строками.").arg(kSupportedSchemaVersion);
        }
        return false;
    }
    const int ver = obj.value(QStringLiteral("schema_version")).toInt(-1);
    if (ver != kSupportedSchemaVersion) {
        if (errOut) {
            *errOut = QStringLiteral("Неподдерживаемая версия схемы Building IR: %1 (ожидается %2).")
                          .arg(ver).arg(kSupportedSchemaVersion);
        }
        return false;
    }

    if (!obj.value(QStringLiteral("project")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Отсутствует обязательный объект 'project'.");
        return false;
    }

    AiBuildingIr ir;
    ir.schemaVersion = ver;
    ir.domain = obj.value(QStringLiteral("domain")).toString().trimmed();
    const bool hasTwoLayer = obj.contains(QStringLiteral("domain")) ||
                             obj.contains(QStringLiteral("datums")) ||
                             obj.contains(QStringLiteral("domain_data")) ||
                             obj.contains(QStringLiteral("nodes")) ||
                             obj.contains(QStringLiteral("constraints"));
    ir.usesTwoLayerLayout = hasTwoLayer;

    if (!AiProjectMeta::fromJson(obj.value(QStringLiteral("project")).toObject(), ir.project, errOut)) return false;

    if (obj.contains(QStringLiteral("parameters"))) {
        if (!obj.value(QStringLiteral("parameters")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'parameters' должно быть объектом.");
            return false;
        }
        ir.parameters = obj.value(QStringLiteral("parameters")).toObject();
    }
    if (obj.contains(QStringLiteral("nodes"))) {
        if (!obj.value(QStringLiteral("nodes")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'nodes' должно быть массивом.");
            return false;
        }
        ir.nodes = obj.value(QStringLiteral("nodes")).toArray();
        for (int i = 0; i < ir.nodes.size(); ++i) {
            if (!ir.nodes.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент nodes[%1] должен быть объектом.").arg(i);
                return false;
            }
        }
    }
    if (obj.contains(QStringLiteral("constraints"))) {
        if (!obj.value(QStringLiteral("constraints")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'constraints' должно быть массивом.");
            return false;
        }
        ir.constraints = obj.value(QStringLiteral("constraints")).toArray();
        for (int i = 0; i < ir.constraints.size(); ++i) {
            if (!ir.constraints.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент constraints[%1] должен быть объектом.").arg(i);
                return false;
            }
        }
    }

    const bool aec = ir.isAecDomain();

    if (obj.contains(QStringLiteral("datums"))) {
        if (!obj.value(QStringLiteral("datums")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'datums' должно быть объектом.");
            return false;
        }
        const QJsonObject datumsObj = obj.value(QStringLiteral("datums")).toObject();
        if (datumsObj.contains(QStringLiteral("x")) || datumsObj.contains(QStringLiteral("y"))) {
            const QJsonArray xArr = datumsObj.value(QStringLiteral("x")).toArray();
            const QJsonArray yArr = datumsObj.value(QStringLiteral("y")).toArray();
            for (int i = 0; i < xArr.size(); ++i) {
                if (!xArr.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("Элемент datums.x[%1] должен быть объектом.").arg(i);
                    return false;
                }
                AiGridAxis ax;
                if (!AiGridAxis::fromJson(xArr.at(i).toObject(), ax, errOut)) return false;
                ir.grid.x.append(ax);
            }
            for (int i = 0; i < yArr.size(); ++i) {
                if (!yArr.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("Элемент datums.y[%1] должен быть объектом.").arg(i);
                    return false;
                }
                AiGridAxis ax;
                if (!AiGridAxis::fromJson(yArr.at(i).toObject(), ax, errOut)) return false;
                ir.grid.y.append(ax);
            }
        }
        if (datumsObj.contains(QStringLiteral("z"))) {
            if (!datumsObj.value(QStringLiteral("z")).isArray()) {
                if (errOut) *errOut = QStringLiteral("Поле 'datums.z' должно быть массивом.");
                return false;
            }
            const QJsonArray zArr = datumsObj.value(QStringLiteral("z")).toArray();
            for (int i = 0; i < zArr.size(); ++i) {
                if (!zArr.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("Элемент datums.z[%1] должен быть объектом.").arg(i);
                    return false;
                }
                AiBuildingLevel lvl;
                if (!AiBuildingLevel::fromJson(zArr.at(i).toObject(), lvl, errOut)) return false;
                ir.levels.append(lvl);
            }
        }
    } else {
        if (obj.contains(QStringLiteral("grid"))) {
            if (!obj.value(QStringLiteral("grid")).isObject()) {
                if (errOut) *errOut = QStringLiteral("Поле 'grid' должно быть объектом.");
                return false;
            }
            if (!AiBuildingGrid::fromJson(obj.value(QStringLiteral("grid")).toObject(), ir.grid, errOut)) return false;
        } else if (aec) {
            if (errOut) *errOut = QStringLiteral("Отсутствует обязательный объект 'grid' или 'datums'.");
            return false;
        }

        if (obj.contains(QStringLiteral("levels"))) {
            if (!obj.value(QStringLiteral("levels")).isArray()) {
                if (errOut) *errOut = QStringLiteral("Поле 'levels' должно быть массивом.");
                return false;
            }
            const QJsonArray levelsArr = obj.value(QStringLiteral("levels")).toArray();
            for (int i = 0; i < levelsArr.size(); ++i) {
                if (!levelsArr.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("Элемент levels[%1] должен быть объектом.").arg(i);
                    return false;
                }
                AiBuildingLevel lvl;
                if (!AiBuildingLevel::fromJson(levelsArr.at(i).toObject(), lvl, errOut)) return false;
                ir.levels.append(lvl);
            }
        } else if (aec) {
            if (errOut) *errOut = QStringLiteral("Отсутствует обязательный массив 'levels' или 'datums.z'.");
            return false;
        }
    }

    {
        // Keys that another section replaces (levels next to datums, walls next to domain_data) are kept as they are too.
        QStringList used{"schema_version", "domain", "project", "parameters", "nodes", "constraints", "ports", "routes_3d", "datums", "domain_data", "owner_scopes", "interface_requests", "work_packages", "artifacts"};
        if (!obj.contains(QStringLiteral("datums"))) used << QStringLiteral("grid") << QStringLiteral("levels");
        if (!obj.contains(QStringLiteral("domain_data")))
            used << QStringLiteral("wall_types") << QStringLiteral("walls") << QStringLiteral("openings") << QStringLiteral("shafts")
                 << QStringLiteral("rooms") << QStringLiteral("roof") << QStringLiteral("mep") << QStringLiteral("structural");
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            if (!used.contains(it.key())) ir.rootExtra.insert(it.key(), it.value());
        }
        if (obj.contains(QStringLiteral("owner_scopes"))) {
            if (!obj.value(QStringLiteral("owner_scopes")).isObject()) {
                if (errOut) *errOut = QStringLiteral("Поле 'owner_scopes' должно быть объектом.");
                return false;
            }
            ir.ownerScopes = obj.value(QStringLiteral("owner_scopes")).toObject();
        }
        if (obj.contains(QStringLiteral("ports"))) {
            if (!obj.value(QStringLiteral("ports")).isArray()) {
                if (errOut) *errOut = QStringLiteral("Поле 'ports' должно быть массивом.");
                return false;
            }
            const QJsonArray pArr = obj.value(QStringLiteral("ports")).toArray();
            for (int i = 0; i < pArr.size(); ++i) {
                if (!pArr.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("Элемент ports[%1] должен быть объектом.").arg(i);
                    return false;
                }
                AiTwinPort3d p;
                if (!AiTwinPort3d::fromJson(pArr.at(i).toObject(), p, errOut)) return false;
                ir.ports.append(p);
            }
        }
        if (obj.contains(QStringLiteral("routes_3d"))) {
            if (!obj.value(QStringLiteral("routes_3d")).isArray()) {
                if (errOut) *errOut = QStringLiteral("Поле 'routes_3d' должно быть массивом.");
                return false;
            }
            const QJsonArray rArr = obj.value(QStringLiteral("routes_3d")).toArray();
            for (int i = 0; i < rArr.size(); ++i) {
                if (!rArr.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("Элемент routes_3d[%1] должен быть объектом.").arg(i);
                    return false;
                }
                AiTwinRoute3d r;
                if (!AiTwinRoute3d::fromJson(rArr.at(i).toObject(), r, errOut)) return false;
                ir.routes3d.append(r);
            }
        }
        if (obj.contains(QStringLiteral("interface_requests"))) {
            if (!obj.value(QStringLiteral("interface_requests")).isArray()) {
                if (errOut) *errOut = QStringLiteral("Поле 'interface_requests' должно быть массивом.");
                return false;
            }
            const QJsonArray reqArr = obj.value(QStringLiteral("interface_requests")).toArray();
            for (int i = 0; i < reqArr.size(); ++i) {
                if (!reqArr.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("Элемент interface_requests[%1] должен быть объектом.").arg(i);
                    return false;
                }
                AiInterfaceRequest req;
                if (!AiInterfaceRequest::fromJson(reqArr.at(i).toObject(), req, errOut)) return false;
                ir.interfaceRequests.append(req);
            }
        }
        if (obj.contains(QStringLiteral("work_packages"))) {
            if (!obj.value(QStringLiteral("work_packages")).isArray()) {
                if (errOut) *errOut = QStringLiteral("Поле 'work_packages' должно быть массивом.");
                return false;
            }
            const QJsonArray wpArr = obj.value(QStringLiteral("work_packages")).toArray();
            for (int i = 0; i < wpArr.size(); ++i) {
                if (!wpArr.at(i).isObject()) {
                    if (errOut) *errOut = QStringLiteral("Элемент work_packages[%1] должен быть объектом.").arg(i);
                    return false;
                }
                AiWorkPackageSpec wp;
                if (!AiWorkPackageSpec::fromJson(wpArr.at(i).toObject(), wp, errOut)) return false;
                ir.workPackages.append(wp);
            }
        }
        ir.datumsExtra = unknownFields(obj.value(QStringLiteral("datums")).toObject(), {"x", "y", "z"});
    }

    QJsonObject domainObj = obj;
    const bool hasDomainDataObj = obj.contains(QStringLiteral("domain_data"));
    if (hasDomainDataObj) {
        if (!obj.value(QStringLiteral("domain_data")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'domain_data' должно быть объектом.");
            return false;
        }
        domainObj = obj.value(QStringLiteral("domain_data")).toObject();
        static const QSet<QString> kKnownAecDomainKeys = {
            QStringLiteral("wall_types"), QStringLiteral("walls"), QStringLiteral("openings"),
            QStringLiteral("shafts"), QStringLiteral("rooms"), QStringLiteral("roof"), QStringLiteral("mep"),
            QStringLiteral("structural")
        };
        for (auto it = domainObj.begin(); it != domainObj.end(); ++it) {
            if (!kKnownAecDomainKeys.contains(it.key())) {
                ir.domainDataExtra.insert(it.key(), it.value());
            }
        }
    } else if (hasTwoLayer && aec && !obj.contains(QStringLiteral("walls"))) {
        if (errOut) *errOut = QStringLiteral("Отсутствует обязательный объект 'domain_data'.");
        return false;
    }

    if (domainObj.contains(QStringLiteral("structural"))) {
        if (!domainObj.value(QStringLiteral("structural")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'structural' должно быть объектом.");
            return false;
        }
        if (!AiBuildingStructural::fromJson(domainObj.value(QStringLiteral("structural")).toObject(), ir.structural, errOut)) return false;
    } else if (obj.contains(QStringLiteral("structural")) && obj.value(QStringLiteral("structural")).isObject()) {
        if (!AiBuildingStructural::fromJson(obj.value(QStringLiteral("structural")).toObject(), ir.structural, errOut)) return false;
    }

    if (aec) {
        for (const char *reqArr : {"wall_types", "walls", "openings", "rooms"}) {
            if (!domainObj.value(QLatin1String(reqArr)).isArray()) {
                if (errOut) *errOut = QStringLiteral("Отсутствует обязательный массив '%1'.").arg(QLatin1String(reqArr));
                return false;
            }
        }
    }

    if (domainObj.contains(QStringLiteral("wall_types"))) {
        const QJsonArray wtArr = domainObj.value(QStringLiteral("wall_types")).toArray();
        for (int i = 0; i < wtArr.size(); ++i) {
            if (!wtArr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент wall_types[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiWallType wt;
            if (!AiWallType::fromJson(wtArr.at(i).toObject(), wt, errOut)) return false;
            ir.wallTypes.append(wt);
        }
    }

    if (domainObj.contains(QStringLiteral("walls"))) {
        const QJsonArray wallsArr = domainObj.value(QStringLiteral("walls")).toArray();
        for (int i = 0; i < wallsArr.size(); ++i) {
            if (!wallsArr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент walls[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiBuildingWall w;
            if (!AiBuildingWall::fromJson(wallsArr.at(i).toObject(), w, errOut)) return false;
            ir.walls.append(w);
        }
    }

    if (domainObj.contains(QStringLiteral("openings"))) {
        const QJsonArray openArr = domainObj.value(QStringLiteral("openings")).toArray();
        for (int i = 0; i < openArr.size(); ++i) {
            if (!openArr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент openings[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiBuildingOpening o;
            if (!AiBuildingOpening::fromJson(openArr.at(i).toObject(), o, errOut)) return false;
            ir.openings.append(o);
        }
    }

    if (domainObj.contains(QStringLiteral("shafts"))) {
        if (!domainObj.value(QStringLiteral("shafts")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'shafts' должно быть массивом.");
            return false;
        }
        const QJsonArray shaftArr = domainObj.value(QStringLiteral("shafts")).toArray();
        for (int i = 0; i < shaftArr.size(); ++i) {
            if (!shaftArr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент shafts[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiBuildingShaft s;
            if (!AiBuildingShaft::fromJson(shaftArr.at(i).toObject(), s, errOut)) return false;
            ir.shafts.append(s);
        }
    }

    if (domainObj.contains(QStringLiteral("rooms"))) {
        const QJsonArray roomsArr = domainObj.value(QStringLiteral("rooms")).toArray();
        for (int i = 0; i < roomsArr.size(); ++i) {
            if (!roomsArr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент rooms[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiBuildingRoom r;
            if (!AiBuildingRoom::fromJson(roomsArr.at(i).toObject(), r, errOut)) return false;
            ir.rooms.append(r);
        }
    }

    if (domainObj.contains(QStringLiteral("roof"))) {
        if (!domainObj.value(QStringLiteral("roof")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'roof' должно быть объектом.");
            return false;
        }
        if (!AiBuildingRoof::fromJson(domainObj.value(QStringLiteral("roof")).toObject(), ir.roof, errOut)) {
            return false;
        }
    }

    if (domainObj.contains(QStringLiteral("mep"))) {
        if (!domainObj.value(QStringLiteral("mep")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'mep' должно быть объектом.");
            return false;
        }
        if (!AiBuildingMep::fromJson(domainObj.value(QStringLiteral("mep")).toObject(), ir.mep, errOut)) {
            return false;
        }
    }

    if (obj.contains(QStringLiteral("artifacts"))) {
        if (!obj.value(QStringLiteral("artifacts")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'artifacts' должно быть массивом.");
            return false;
        }
        const QJsonArray artArr = obj.value(QStringLiteral("artifacts")).toArray();
        for (int i = 0; i < artArr.size(); ++i) {
            if (!artArr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент artifacts[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiTwinArtifact a;
            if (!AiTwinArtifact::fromJson(artArr.at(i).toObject(), a, errOut)) return false;
            ir.artifacts.append(a);
        }
    }

    out = ir;
    return true;
}

bool AiBuildingIr::loadFromFile(const QString &filePath, AiBuildingIr &out, QString *errOut)
{
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан путь к файлу project_twin.json.");
        return false;
    }
    QFile f(cleanPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть '%1': %2").arg(cleanPath, f.errorString());
        return false;
    }
    const QByteArray raw = f.readAll();
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) {
            *errOut = QStringLiteral("Ошибка разбора JSON '%1': %2 (смещение %3).")
                          .arg(cleanPath, pe.errorString()).arg(pe.offset);
        }
        return false;
    }
    return fromJson(doc.object(), out, errOut);
}

bool AiBuildingIr::saveToFile(const QString &filePath, QString *errOut) const
{
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан путь сохранения project_twin.json.");
        return false;
    }
    const QFileInfo fi(cleanPath);
    if (!fi.absolutePath().isEmpty() && !QDir().mkpath(fi.absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог '%1'.").arg(fi.absolutePath());
        return false;
    }
    return AiFileBoundaryPolicy::writeFileAtomic(cleanPath, QJsonDocument(toJson(true)).toJson(QJsonDocument::Indented), errOut);
}

bool AiBuildingIr::resolveAnchor(const AiAxisAnchor &anchor, AiPoint2dMm &out, QString *errOut) const
{
    const AiGridAxis *ax = grid.findAxisX(anchor.axisX);
    if (!ax) {
        if (errOut) *errOut = QStringLiteral("Не найдена ось X '%1'.").arg(anchor.axisX);
        return false;
    }
    const AiGridAxis *ay = grid.findAxisY(anchor.axisY);
    if (!ay) {
        if (errOut) *errOut = QStringLiteral("Не найдена ось Y '%1'.").arg(anchor.axisY);
        return false;
    }
    out.xMm = ax->coordMm + anchor.dxMm;
    out.yMm = ay->coordMm + anchor.dyMm;
    return true;
}

bool AiBuildingIr::resolveWall(const AiBuildingWall &wall, AiResolvedWall &out, QString *errOut) const
{
    AiPoint2dMm p1, p2;
    if (!resolveAnchor(wall.from, p1, errOut)) return false;
    if (!resolveAnchor(wall.to, p2, errOut)) return false;

    const AiWallType *wt = findWallType(wall.type);
    if (!wt) {
        if (errOut) *errOut = QStringLiteral("Не найден тип стены '%1'.").arg(wall.type);
        return false;
    }

    AiResolvedWall rw;
    rw.id = wall.id;
    rw.level = wall.level;
    rw.type = wall.type;
    rw.thicknessMm = wt->thicknessMm;
    rw.loadBearing = wt->loadBearing;
    rw.startMm = p1;
    rw.endMm = p2;
    rw.lengthMm = std::hypot(p2.xMm - p1.xMm, p2.yMm - p1.yMm);
    out = rw;
    return true;
}

bool AiBuildingIr::resolveRoomBounds(const AiBuildingRoom &room, AiRectMm &out, QString *errOut) const
{
    if (room.boundsAxes.valid) {
        AiPoint2dMm p1, p2;
        if (!resolveAnchor(room.boundsAxes.minAnchor, p1, errOut)) return false;
        if (!resolveAnchor(room.boundsAxes.maxAnchor, p2, errOut)) return false;
        out = AiRectMm{
            std::min(p1.xMm, p2.xMm),
            std::min(p1.yMm, p2.yMm),
            std::max(p1.xMm, p2.xMm),
            std::max(p1.yMm, p2.yMm)
        };
        return true;
    }
    if (room.hasBoundsMm) {
        out = room.boundsMm;
        return true;
    }
    if (room.hasPolygonMm()) {
        double minX = room.polygonMm.first().xMm, maxX = minX;
        double minY = room.polygonMm.first().yMm, maxY = minY;
        for (const AiPoint2dMm &pt : room.polygonMm) {
            minX = std::min(minX, pt.xMm);
            maxX = std::max(maxX, pt.xMm);
            minY = std::min(minY, pt.yMm);
            maxY = std::max(maxY, pt.yMm);
        }
        out = AiRectMm{minX, minY, maxX, maxY};
        return true;
    }
    if (errOut) *errOut = QStringLiteral("У помещения '%1' не заданы границы.").arg(room.id);
    return false;
}

bool AiBuildingIr::resolveShaftBounds(const AiBuildingShaft &shaft, AiRectMm &out, QString *errOut) const
{
    AiPoint2dMm p;
    if (!resolveAnchor(shaft.anchor, p, errOut)) return false;
    out = AiRectMm{p.xMm, p.yMm, p.xMm + shaft.widthMm, p.yMm + shaft.depthMm};
    return true;
}

const AiBuildingLevel *AiBuildingIr::findLevel(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiBuildingLevel &l : levels) {
        if (l.id == q) return &l;
    }
    for (const AiBuildingLevel &l : levels) {
        if (l.id.compare(q, Qt::CaseInsensitive) == 0) return &l;
    }
    return nullptr;
}

const AiWallType *AiBuildingIr::findWallType(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiWallType &wt : wallTypes) {
        if (wt.id == q) return &wt;
    }
    for (const AiWallType &wt : wallTypes) {
        if (wt.id.compare(q, Qt::CaseInsensitive) == 0) return &wt;
    }
    return nullptr;
}

const AiBuildingWall *AiBuildingIr::findWall(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiBuildingWall &w : walls) {
        if (w.id == q) return &w;
    }
    for (const AiBuildingWall &w : walls) {
        if (w.id.compare(q, Qt::CaseInsensitive) == 0) return &w;
    }
    return nullptr;
}

const AiBuildingOpening *AiBuildingIr::findOpening(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiBuildingOpening &o : openings) {
        if (o.id == q) return &o;
    }
    for (const AiBuildingOpening &o : openings) {
        if (o.id.compare(q, Qt::CaseInsensitive) == 0) return &o;
    }
    return nullptr;
}

const AiBuildingShaft *AiBuildingIr::findShaft(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiBuildingShaft &s : shafts) {
        if (s.id == q) return &s;
    }
    for (const AiBuildingShaft &s : shafts) {
        if (s.id.compare(q, Qt::CaseInsensitive) == 0) return &s;
    }
    return nullptr;
}

const AiBuildingRoom *AiBuildingIr::findRoom(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiBuildingRoom &r : rooms) {
        if (r.id == q) return &r;
    }
    for (const AiBuildingRoom &r : rooms) {
        if (r.id.compare(q, Qt::CaseInsensitive) == 0) return &r;
    }
    return nullptr;
}

const AiElectricalPanel *AiBuildingIr::findPanel(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiElectricalPanel &p : mep.electricalPanels) {
        if (p.id == q) return &p;
    }
    for (const AiElectricalPanel &p : mep.electricalPanels) {
        if (p.id.compare(q, Qt::CaseInsensitive) == 0) return &p;
    }
    return nullptr;
}

const AiTwinArtifact *AiBuildingIr::findArtifact(const QString &logicalId) const
{
    const QString q = logicalId.trimmed();
    for (const AiTwinArtifact &a : artifacts) {
        if (a.logicalId == q) return &a;
    }
    for (const AiTwinArtifact &a : artifacts) {
        if (a.logicalId.compare(q, Qt::CaseInsensitive) == 0) return &a;
    }
    return nullptr;
}

AiTwinArtifact *AiBuildingIr::findArtifactMutable(const QString &logicalId)
{
    const QString q = logicalId.trimmed();
    for (AiTwinArtifact &a : artifacts) {
        if (a.logicalId == q) return &a;
    }
    for (AiTwinArtifact &a : artifacts) {
        if (a.logicalId.compare(q, Qt::CaseInsensitive) == 0) return &a;
    }
    return nullptr;
}

double AiBuildingIr::totalDeclaredRoomAreaM2() const
{
    double sum = 0.0;
    for (const AiBuildingRoom &r : rooms) {
        sum += r.areaM2;
    }
    return sum;
}

double AiBuildingIr::totalComputedRoomAreaM2() const
{
    double sum = 0.0;
    for (const AiBuildingRoom &r : rooms) {
        if (r.hasPolygonMm()) {
            sum += r.polygonAreaM2();
            continue;
        }
        AiRectMm rect;
        if (resolveRoomBounds(r, rect) && rect.isValid()) {
            sum += rect.areaM2();
        }
    }
    return sum;
}

namespace {

struct TwinExprParser {
    QString src;
    int pos = 0;
    const QHash<QString, double> &vars;
    QString error;

    void skipWs() { while (pos < src.size() && src.at(pos).isSpace()) ++pos; }
    double parseExpr() {
        double v = parseTerm();
        while (error.isEmpty()) {
            skipWs();
            if (pos < src.size() && src.at(pos) == QLatin1Char('+')) { ++pos; v += parseTerm(); }
            else if (pos < src.size() && src.at(pos) == QLatin1Char('-')) { ++pos; v -= parseTerm(); }
            else break;
        }
        return v;
    }
    double parseTerm() {
        double v = parseUnary();
        while (error.isEmpty()) {
            skipWs();
            if (pos < src.size() && src.at(pos) == QLatin1Char('*')) { ++pos; v *= parseUnary(); }
            else if (pos < src.size() && src.at(pos) == QLatin1Char('/')) {
                ++pos;
                const double d = parseUnary();
                if (std::abs(d) < 1e-12) { error = QStringLiteral("division_by_zero"); return 0.0; }
                v /= d;
            } else break;
        }
        return v;
    }
    double parseUnary() {
        skipWs();
        if (pos < src.size() && src.at(pos) == QLatin1Char('-')) { ++pos; return -parseUnary(); }
        if (pos < src.size() && src.at(pos) == QLatin1Char('+')) { ++pos; return parseUnary(); }
        return parsePrimary();
    }
    double parsePrimary() {
        skipWs();
        if (pos >= src.size()) { error = QStringLiteral("unexpected_end"); return 0.0; }
        if (src.at(pos) == QLatin1Char('(')) {
            ++pos;
            const double v = parseExpr();
            skipWs();
            if (pos >= src.size() || src.at(pos) != QLatin1Char(')')) { error = QStringLiteral("missing_rparen"); return 0.0; }
            ++pos;
            return v;
        }
        if (src.at(pos).isDigit() || src.at(pos) == QLatin1Char('.')) {
            const int st = pos;
            while (pos < src.size() && (src.at(pos).isDigit() || src.at(pos) == QLatin1Char('.'))) ++pos;
            if (pos < src.size() && (src.at(pos) == QLatin1Char('e') || src.at(pos) == QLatin1Char('E'))) {
                ++pos;
                if (pos < src.size() && (src.at(pos) == QLatin1Char('+') || src.at(pos) == QLatin1Char('-'))) ++pos;
                while (pos < src.size() && src.at(pos).isDigit()) ++pos;
            }
            bool ok = false;
            const double d = src.mid(st, pos - st).toDouble(&ok);
            if (!ok || !std::isfinite(d)) { error = QStringLiteral("invalid_number"); return 0.0; }
            return d;
        }
        if (src.at(pos).isLetter() || src.at(pos) == QLatin1Char('_')) {
            const int st = pos;
            while (pos < src.size() && (src.at(pos).isLetterOrNumber() || src.at(pos) == QLatin1Char('_') || src.at(pos) == QLatin1Char('.'))) ++pos;
            const QString ident = src.mid(st, pos - st);
            skipWs();
            if (pos < src.size() && src.at(pos) == QLatin1Char('(')) {
                ++pos;
                QList<double> args;
                skipWs();
                if (pos < src.size() && src.at(pos) != QLatin1Char(')')) {
                    while (error.isEmpty()) {
                        args.append(parseExpr());
                        skipWs();
                        if (pos < src.size() && src.at(pos) == QLatin1Char(',')) { ++pos; continue; }
                        break;
                    }
                }
                if (pos >= src.size() || src.at(pos) != QLatin1Char(')')) { error = QStringLiteral("missing_func_rparen"); return 0.0; }
                ++pos;
                const QString fn = ident.toLower();
                if (fn == QLatin1String("abs") && args.size() == 1) return std::abs(args[0]);
                if (fn == QLatin1String("sqrt") && args.size() == 1) return args[0] >= 0.0 ? std::sqrt(args[0]) : 0.0;
                if (fn == QLatin1String("round") && args.size() == 1) return std::round(args[0]);
                if (fn == QLatin1String("floor") && args.size() == 1) return std::floor(args[0]);
                if (fn == QLatin1String("ceil") && args.size() == 1) return std::ceil(args[0]);
                if (fn == QLatin1String("pow") && args.size() == 2) return std::pow(args[0], args[1]);
                if (fn == QLatin1String("min") && !args.isEmpty()) { double m = args[0]; for (double a : args) m = std::min(m, a); return m; }
                if (fn == QLatin1String("max") && !args.isEmpty()) { double m = args[0]; for (double a : args) m = std::max(m, a); return m; }
                error = QStringLiteral("unknown_func:%1").arg(ident);
                return 0.0;
            }
            if (!vars.contains(ident)) {
                error = QStringLiteral("unknown_param:%1").arg(ident);
                return 0.0;
            }
            return vars.value(ident);
        }
        error = QStringLiteral("unexpected_char:%1").arg(src.at(pos));
        return 0.0;
    }
};

} // namespace

QHash<QString, double> AiBuildingIr::evaluateNumericParameters(QStringList *errorsOut) const
{
    QHash<QString, double> resolved;
    QHash<QString, QString> formulas;
    for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
        if (it.value().isDouble()) {
            const double d = it.value().toDouble();
            if (std::isfinite(d)) resolved.insert(it.key(), d);
        } else if (it.value().isString()) {
            const QString raw = it.value().toString().trimmed();
            const bool explicitFormula = raw.startsWith(QLatin1Char('='));
            const QString s = explicitFormula ? raw.mid(1).trimmed() : raw;
            if (!s.isEmpty()) {
                bool numOk = false;
                const double d = s.toDouble(&numOk);
                if (numOk && std::isfinite(d)) {
                    resolved.insert(it.key(), d);
                } else if (explicitFormula) {
                    formulas.insert(it.key(), s);
                } else if (s.contains(QRegularExpression(QStringLiteral("[+\\-*/()]")))) {
                    // Only treat unprefixed strings as formulas if all identifiers refer to parameters or math funcs
                    // (never treat codes like "SYNC06-HOUSE-2F" or dates like "2026-12-25" as expressions!).
                    static const QSet<QString> kFuncs = {
                        QStringLiteral("abs"), QStringLiteral("sqrt"), QStringLiteral("round"),
                        QStringLiteral("floor"), QStringLiteral("ceil"), QStringLiteral("pow"),
                        QStringLiteral("min"), QStringLiteral("max")
                    };
                    static const QRegularExpression idRe(QStringLiteral("[A-Za-z_][A-Za-z0-9_\\.]*"));
                    auto mit = idRe.globalMatch(s);
                    bool sawParam = false;
                    bool allKnown = true;
                    while (mit.hasNext()) {
                        const QString tok = mit.next().captured(0);
                        if (parameters.contains(tok) && tok != it.key()) sawParam = true;
                        else if (!kFuncs.contains(tok.toLower())) { allKnown = false; break; }
                    }
                    if (sawParam && allKnown) {
                        formulas.insert(it.key(), s);
                    }
                }
            }
        }
    }
    const int maxPasses = qMax(1, formulas.size() + 2);
    for (int pass = 0; pass < maxPasses && !formulas.isEmpty(); ++pass) {
        bool progressed = false;
        QStringList keys = formulas.keys();
        for (const QString &k : keys) {
            TwinExprParser p{formulas.value(k), 0, resolved, QString()};
            const double v = p.parseExpr();
            p.skipWs();
            if (p.error.isEmpty() && p.pos == p.src.size() && std::isfinite(v)) {
                resolved.insert(k, v);
                formulas.remove(k);
                progressed = true;
            }
        }
        if (!progressed) break;
    }
    if (errorsOut && !formulas.isEmpty()) {
        for (auto it = formulas.constBegin(); it != formulas.constEnd(); ++it) {
            TwinExprParser p{it.value(), 0, resolved, QString()};
            p.parseExpr();
            errorsOut->append(QStringLiteral("parameters.%1 ('%2'): %3")
                                  .arg(it.key(), it.value(), p.error.isEmpty() ? QStringLiteral("unresolved_cycle_or_trailing") : p.error));
        }
    }
    return resolved;
}

double AiBuildingIr::totalElectricalPowerKw() const
{
    return mep.totalElectricalPowerKw();
}

QJsonObject AiBuildingIr::buildInspectSummary(bool includeResolvedGeometry) const
{
    double spanX = 0.0;
    double spanY = 0.0;
    if (grid.x.size() >= 2) {
        spanX = grid.x.last().coordMm - grid.x.first().coordMm;
    }
    if (grid.y.size() >= 2) {
        spanY = grid.y.last().coordMm - grid.y.first().coordMm;
    }

    QJsonObject obj{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("ir_sha256"), computeModelSha256()},
        {QStringLiteral("project"), project.toJson()},
        {QStringLiteral("counts"), QJsonObject{
            {QStringLiteral("axes_x"), grid.x.size()},
            {QStringLiteral("axes_y"), grid.y.size()},
            {QStringLiteral("levels"), levels.size()},
            {QStringLiteral("wall_types"), wallTypes.size()},
            {QStringLiteral("walls"), walls.size()},
            {QStringLiteral("openings"), openings.size()},
            {QStringLiteral("shafts"), shafts.size()},
            {QStringLiteral("rooms"), rooms.size()},
            {QStringLiteral("electrical_panels"), mep.electricalPanels.size()},
            {QStringLiteral("mep_segments"), mep.segments.size()},
            {QStringLiteral("mep_terminals"), mep.terminals.size()},
            {QStringLiteral("artifacts"), artifacts.size()}
        }},
        {QStringLiteral("footprint_axes_mm"), QJsonObject{
            {QStringLiteral("width_mm"), spanX},
            {QStringLiteral("depth_mm"), spanY}
        }},
        {QStringLiteral("areas_m2"), QJsonObject{
            {QStringLiteral("declared_rooms_total"), std::round(totalDeclaredRoomAreaM2() * 100.0) / 100.0},
            {QStringLiteral("computed_rooms_total"), std::round(totalComputedRoomAreaM2() * 100.0) / 100.0}
        }},
        {QStringLiteral("mep_summary"), QJsonObject{
            {QStringLiteral("total_electrical_kw"), std::round(totalElectricalPowerKw() * 100.0) / 100.0},
            {QStringLiteral("design_heat_loss_kw"), mep.heating.designHeatLossKw},
            {QStringLiteral("boiler_kw"), mep.heating.boilerKw}
        }}
    };

    if (includeResolvedGeometry) {
        QJsonArray resolvedWalls;
        for (const AiBuildingWall &w : walls) {
            AiResolvedWall rw;
            if (resolveWall(w, rw)) {
                resolvedWalls.append(rw.toJson());
            }
        }
        QJsonArray resolvedShafts;
        for (const AiBuildingShaft &s : shafts) {
            AiRectMm rect;
            if (resolveShaftBounds(s, rect)) {
                resolvedShafts.append(QJsonObject{
                    {QStringLiteral("id"), s.id},
                    {QStringLiteral("kind"), s.kind},
                    {QStringLiteral("levels"), QJsonArray::fromStringList(s.levels)},
                    {QStringLiteral("bounds_mm"), rect.toJsonArray()}
                });
            }
        }
        QJsonArray resolvedRooms;
        for (const AiBuildingRoom &r : rooms) {
            AiRectMm rect;
            const bool hasRect = resolveRoomBounds(r, rect);
            resolvedRooms.append(QJsonObject{
                {QStringLiteral("id"), r.id},
                {QStringLiteral("number"), r.number},
                {QStringLiteral("name"), r.name},
                {QStringLiteral("level"), r.level},
                {QStringLiteral("declared_area_m2"), r.areaM2},
                {QStringLiteral("computed_area_m2"), hasRect ? (std::round(rect.areaM2() * 1000.0) / 1000.0) : 0.0},
                {QStringLiteral("bounds_mm"), hasRect ? QJsonValue(rect.toJsonArray()) : QJsonValue()}
            });
        }
        obj.insert(QStringLiteral("resolved_walls"), resolvedWalls);
        obj.insert(QStringLiteral("resolved_shafts"), resolvedShafts);
        obj.insert(QStringLiteral("resolved_rooms"), resolvedRooms);
    }
    return obj;
}

AiIrValidationReport AiBuildingIr::validate() const
{
    AiIrValidationReport report;
    report.irSha256 = computeModelSha256();

    auto addError = [&](int rule, const QString &code, const QString &elementId,
                        const QString &message, const QJsonObject &details = {}) {
        report.errors.append(AiIrValidationIssue{
            QStringLiteral("error"), rule, code, elementId, message, details
        });
    };
    auto addWarning = [&](int rule, const QString &code, const QString &elementId,
                          const QString &message, const QJsonObject &details = {}) {
        report.warnings.append(AiIrValidationIssue{
            QStringLiteral("warning"), rule, code, elementId, message, details
        });
    };

    // Universal layer checks (domain-agnostic)
    if (schemaVersion != kSupportedSchemaVersion) {
        addError(1, QStringLiteral("unsupported_schema_version"), QStringLiteral("schema_version"),
                 QStringLiteral("Неподдерживаемая версия схемы: %1.").arg(schemaVersion));
    }
    if (project.code.trimmed().isEmpty()) {
        addError(1, QStringLiteral("empty_project_code"), QStringLiteral("project.code"),
                 QStringLiteral("Не заполнен шифр проекта 'project.code'."));
    }

    QSet<QString> universalIds;
    for (int i = 0; i < nodes.size(); ++i) {
        const QJsonObject nodeObj = nodes.at(i).toObject();
        const QString id = nodeObj.value(QStringLiteral("id")).toString().trimmed();
        const QString kind = nodeObj.value(QStringLiteral("kind")).toString().trimmed();
        if (id.isEmpty()) {
            addError(1, QStringLiteral("empty_id"), QStringLiteral("nodes[%1]").arg(i),
                     QStringLiteral("Узел nodes[%1] имеет пустой 'id'.").arg(i));
        } else {
            const QString k = normKey(id);
            if (universalIds.contains(k)) {
                addError(1, QStringLiteral("duplicate_id"), id,
                         QStringLiteral("Дублирующийся идентификатор узла '%1'.").arg(id));
            } else {
                universalIds.insert(k);
            }
        }
        if (kind.isEmpty()) {
            addError(1, QStringLiteral("missing_node_kind"), id.isEmpty() ? QStringLiteral("nodes[%1]").arg(i) : id,
                     QStringLiteral("Узел '%1' должен содержать 'kind'.").arg(id));
        }
    }

    for (int i = 0; i < constraints.size(); ++i) {
        const QJsonObject cObj = constraints.at(i).toObject();
        const QString id = cObj.value(QStringLiteral("id")).toString().trimmed();
        const QString kind = cObj.value(QStringLiteral("kind")).toString().trimmed();
        if (id.isEmpty()) {
            addError(1, QStringLiteral("empty_id"), QStringLiteral("constraints[%1]").arg(i),
                     QStringLiteral("Ограничение constraints[%1] имеет пустой 'id'.").arg(i));
        } else {
            const QString k = normKey(id);
            if (universalIds.contains(k)) {
                addError(1, QStringLiteral("duplicate_id"), id,
                         QStringLiteral("Дублирующийся идентификатор ограничения '%1'.").arg(id));
            } else {
                universalIds.insert(k);
            }
        }
        if (kind.isEmpty()) {
            addError(1, QStringLiteral("missing_constraint_kind"), id.isEmpty() ? QStringLiteral("constraints[%1]").arg(i) : id,
                     QStringLiteral("Ограничение '%1' должно содержать 'kind'.").arg(id));
        }
    }

    // W3-16: Evaluate parametric expressions & check geometric constraints across any domain
    {
        QStringList paramErrs;
        const QHash<QString, double> resolvedParams = evaluateNumericParameters(&paramErrs);
        for (const QString &pe : paramErrs) {
            addError(2, QStringLiteral("invalid_parameter_expression"), pe,
                     QStringLiteral("Не удалось вычислить параметрическое выражение: %1").arg(pe));
        }

        // Index node rects/centers/dimensions for geometric constraint checking
        struct NodeGeom {
            bool hasCenter = false;
            AiPoint2dMm center;
            bool hasRect = false;
            AiRectMm rect;
            double value = 0.0;
            bool hasValue = false;
            bool hasDir = false;
            double dirAngleRad = 0.0;
        };
        QHash<QString, NodeGeom> geomMap;
        for (const QJsonValue &nv : nodes) {
            const QJsonObject no = nv.toObject();
            const QString nid = no.value(QStringLiteral("id")).toString().trimmed();
            if (nid.isEmpty()) continue;
            const QJsonObject props = no.value(QStringLiteral("props")).toObject();
            auto getNum = [&](const QString &key, bool *okOut) -> double {
                const QJsonValue v = no.contains(key) ? no.value(key) : props.value(key);
                if (v.isDouble()) { if (okOut) *okOut = true; return v.toDouble(); }
                if (okOut) *okOut = false;
                return 0.0;
            };
            NodeGeom g;
            const QJsonArray bArr = no.value(QStringLiteral("bounds_mm")).isArray()
                ? no.value(QStringLiteral("bounds_mm")).toArray()
                : props.value(QStringLiteral("bounds_mm")).toArray();
            if (bArr.size() >= 4) {
                g.rect = AiRectMm{
                    std::min(bArr.at(0).toDouble(), bArr.at(2).toDouble()),
                    std::min(bArr.at(1).toDouble(), bArr.at(3).toDouble()),
                    std::max(bArr.at(0).toDouble(), bArr.at(2).toDouble()),
                    std::max(bArr.at(1).toDouble(), bArr.at(3).toDouble())
                };
                g.hasRect = g.rect.isValid();
                if (g.hasRect) {
                    g.center = AiPoint2dMm{(g.rect.minX + g.rect.maxX) * 0.5, (g.rect.minY + g.rect.maxY) * 0.5};
                    g.hasCenter = true;
                    g.value = std::max(g.rect.widthMm(), g.rect.depthMm());
                    g.hasValue = true;
                }
            }
            const QJsonArray pArr = no.value(QStringLiteral("position_mm")).isArray()
                ? no.value(QStringLiteral("position_mm")).toArray()
                : props.value(QStringLiteral("position_mm")).toArray();
            if (!g.hasCenter && pArr.size() >= 2) {
                g.center = AiPoint2dMm{pArr.at(0).toDouble(), pArr.at(1).toDouble()};
                g.hasCenter = true;
            }
            bool okD = false;
            const double diam = getNum(QStringLiteral("diameter_mm"), &okD);
            if (okD && !g.hasValue) { g.value = diam; g.hasValue = true; }
            bool okA = false;
            const double angDeg = getNum(QStringLiteral("angle_deg"), &okA);
            if (okA) { g.dirAngleRad = angDeg * kPi / 180.0; g.hasDir = true; }
            geomMap.insert(nid, g);
        }
        // Also index rooms & resolved walls
        for (const AiBuildingRoom &rm : rooms) {
            AiRectMm rr;
            if (resolveRoomBounds(rm, rr) && rr.isValid()) {
                NodeGeom g;
                g.rect = rr;
                g.hasRect = true;
                g.center = AiPoint2dMm{(rr.minX + rr.maxX) * 0.5, (rr.minY + rr.maxY) * 0.5};
                g.hasCenter = true;
                g.value = rm.hasPolygonMm() ? rm.polygonAreaM2() : rr.areaM2();
                g.hasValue = true;
                geomMap.insert(rm.id, g);
            }
        }
        for (const AiBuildingWall &w : walls) {
            AiResolvedWall rw;
            if (resolveWall(w, rw)) {
                NodeGeom g;
                g.center = AiPoint2dMm{(rw.startMm.xMm + rw.endMm.xMm) * 0.5, (rw.startMm.yMm + rw.endMm.yMm) * 0.5};
                g.hasCenter = true;
                g.value = rw.lengthMm;
                g.hasValue = true;
                g.dirAngleRad = std::atan2(rw.endMm.yMm - rw.startMm.yMm, rw.endMm.xMm - rw.startMm.xMm);
                g.hasDir = true;
                geomMap.insert(w.id, g);
            }
        }
        auto rectGap = [](const AiRectMm &a, const AiRectMm &b) -> double {
            const double dx = std::max({0.0, a.minX - b.maxX, b.minX - a.maxX});
            const double dy = std::max({0.0, a.minY - b.maxY, b.minY - a.maxY});
            return std::hypot(dx, dy);
        };
        auto resolveConstraintTargetValue = [&](const QJsonObject &cObj, const QString &key, double defVal) -> double {
            const QJsonValue v = cObj.value(key);
            if (v.isDouble()) return v.toDouble();
            if (v.isString()) {
                QString s = v.toString().trimmed();
                if (s.startsWith(QStringLiteral("param:"))) s = s.mid(6);
                if (resolvedParams.contains(s)) return resolvedParams.value(s);
            }
            return defVal;
        };

        for (const QJsonValue &cv : constraints) {
            const QJsonObject cObj = cv.toObject();
            const QString cid = cObj.value(QStringLiteral("id")).toString().trimmed();
            const QString kind = cObj.value(QStringLiteral("kind")).toString().trimmed().toLower();
            QStringList targets;
            if (cObj.value(QStringLiteral("targets")).isArray()) {
                for (const QJsonValue &tv : cObj.value(QStringLiteral("targets")).toArray()) {
                    const QString t = tv.toString().trimmed();
                    if (!t.isEmpty()) targets.append(t);
                }
            }
            if (targets.size() < 2) continue;
            if (!geomMap.contains(targets[0]) || !geomMap.contains(targets[1])) continue;
            const NodeGeom &g0 = geomMap.value(targets[0]);
            const NodeGeom &g1 = geomMap.value(targets[1]);
            const double tol = cObj.value(QStringLiteral("tolerance_mm")).toDouble(1.0);

            if (kind == QLatin1String("distance") && g0.hasCenter && g1.hasCenter) {
                const double expected = resolveConstraintTargetValue(cObj, QStringLiteral("value_mm"),
                    resolveConstraintTargetValue(cObj, QStringLiteral("value"), -1.0));
                if (expected >= 0.0) {
                    const double actual = std::hypot(g1.center.xMm - g0.center.xMm, g1.center.yMm - g0.center.yMm);
                    if (std::abs(actual - expected) > tol) {
                        addError(4, QStringLiteral("constraint_distance_violated"), cid,
                                 QStringLiteral("Ограничение distance '%1' нарушено: факт %2 мм, ожидается %3 мм (допуск %4 мм).")
                                     .arg(cid).arg(actual, 0, 'f', 1).arg(expected, 0, 'f', 1).arg(tol, 0, 'f', 1));
                    }
                }
            } else if (kind == QLatin1String("min_clearance") && g0.hasRect && g1.hasRect) {
                const double minClr = resolveConstraintTargetValue(cObj, QStringLiteral("min_mm"),
                    resolveConstraintTargetValue(cObj, QStringLiteral("value_mm"), 0.0));
                const double gap = rectGap(g0.rect, g1.rect);
                if (gap + tol < minClr) {
                    addError(4, QStringLiteral("constraint_min_clearance_violated"), cid,
                             QStringLiteral("Ограничение min_clearance '%1' нарушено: зазор %2 мм < %3 мм.")
                                 .arg(cid).arg(gap, 0, 'f', 1).arg(minClr, 0, 'f', 1));
                }
            } else if (kind == QLatin1String("coincident") && g0.hasCenter && g1.hasCenter) {
                const double dist = std::hypot(g1.center.xMm - g0.center.xMm, g1.center.yMm - g0.center.yMm);
                if (dist > tol) {
                    addError(4, QStringLiteral("constraint_coincident_violated"), cid,
                             QStringLiteral("Ограничение coincident '%1' нарушено: смещение %2 мм > %3 мм.")
                                 .arg(cid).arg(dist, 0, 'f', 2).arg(tol, 0, 'f', 2));
                }
            } else if (kind == QLatin1String("equal") && g0.hasValue && g1.hasValue) {
                if (std::abs(g0.value - g1.value) > tol) {
                    addError(4, QStringLiteral("constraint_equal_violated"), cid,
                             QStringLiteral("Ограничение equal '%1' нарушено: %2 != %3.")
                                 .arg(cid).arg(g0.value, 0, 'f', 2).arg(g1.value, 0, 'f', 2));
                }
            } else if (kind == QLatin1String("parallel") && g0.hasDir && g1.hasDir) {
                double diff = std::abs(std::fmod(g0.dirAngleRad - g1.dirAngleRad, kPi));
                if (diff > kPi * 0.5) diff = kPi - diff;
                const double tolRad = cObj.value(QStringLiteral("tolerance_deg")).toDouble(1.0) * kPi / 180.0;
                if (diff > tolRad) {
                    addError(4, QStringLiteral("constraint_parallel_violated"), cid,
                             QStringLiteral("Ограничение parallel '%1' нарушено: угол расхождения %2°.")
                                 .arg(cid).arg(diff * 180.0 / kPi, 0, 'f', 2));
                }
            }
        }
    }

    if (!isAecDomain()) {
        auto checkNonAecDatums = [&](const QString &axisLabel, const QList<AiGridAxis> &axes) {
            QSet<QString> axisIds;
            for (int i = 0; i < axes.size(); ++i) {
                const QString k = normKey(axes[i].id);
                if (k.isEmpty() || axisIds.contains(k)) {
                    addError(1, QStringLiteral("duplicate_id"), axes[i].id,
                             QStringLiteral("Некорректный или повторяющийся datum '%1' в %2.").arg(axes[i].id, axisLabel));
                } else {
                    axisIds.insert(k);
                }
                if (i > 0 && axes[i].coordMm <= axes[i - 1].coordMm + kGeomEps) {
                    addError(2, QStringLiteral("non_monotonic_datums"), axes[i].id,
                             QStringLiteral("Координаты '%1' должны строго возрастать (%2 <= %3).")
                                 .arg(axisLabel).arg(axes[i].coordMm).arg(axes[i - 1].coordMm));
                }
            }
        };
        checkNonAecDatums(QStringLiteral("datums.x"), grid.x);
        checkNonAecDatums(QStringLiteral("datums.y"), grid.y);
    }

    QSet<QString> artifactIds;
    QSet<QString> artifactPaths;
    for (const AiTwinArtifact &a : artifacts) {
        const QString ak = normKey(a.logicalId);
        if (ak.isEmpty()) {
            addError(1, QStringLiteral("empty_id"), QStringLiteral("artifacts"),
                     QStringLiteral("Артефакт имеет пустой 'logical_id'."));
        } else if (artifactIds.contains(ak)) {
            addError(1, QStringLiteral("duplicate_id"), a.logicalId,
                     QStringLiteral("Дублирующийся 'logical_id' артефакта '%1'.").arg(a.logicalId));
        } else {
            artifactIds.insert(ak);
        }
        const QString ap = normKey(a.path);
        if (artifactPaths.contains(ap)) {
            addError(1, QStringLiteral("duplicate_artifact_path"), a.path,
                     QStringLiteral("Дублирующийся путь артефакта '%1'.").arg(a.path));
        } else {
            artifactPaths.insert(ap);
        }
    }

    QHash<QString, QStringList> artDeps;
    for (const AiTwinArtifact &a : artifacts) {
        const QString ak = normKey(a.logicalId);
        for (const QString &dep : a.dependsOn) {
            if (!isValidDependsOnToken(dep, artifactIds)) {
                addError(3, QStringLiteral("invalid_artifact_dependency"), a.logicalId,
                         QStringLiteral("Артефакт '%1' ссылается на неизвестную зависимость '%2'.").arg(a.logicalId, dep));
            }
            const QString dk = normKey(dep);
            if (artifactIds.contains(dk)) {
                artDeps[ak].append(dk);
            }
        }
    }
    QHash<QString, int> color;
    std::function<bool(const QString &)> hasCycle = [&](const QString &node) -> bool {
        const int c = color.value(node, 0);
        if (c == 1) return true;
        if (c == 2) return false;
        color.insert(node, 1);
        for (const QString &nxt : artDeps.value(node)) {
            if (hasCycle(nxt)) return true;
        }
        color.insert(node, 2);
        return false;
    };
    for (const AiTwinArtifact &a : artifacts) {
        const QString ak = normKey(a.logicalId);
        if (color.value(ak, 0) == 0 && hasCycle(ak)) {
            addError(3, QStringLiteral("cyclic_artifact_dependency"), a.logicalId,
                     QStringLiteral("Обнаружен цикл зависимостей артефактов с участием '%1'.").arg(a.logicalId));
            break;
        }
    }

    if (!interfaceRequests.isEmpty()) {
        const QStringList validKinds = AiInterfaceRequest::allowedKinds();
        const QStringList validStatuses = AiInterfaceRequest::allowedStatuses();
        QSet<QString> knownIds;
        for (const AiBuildingLevel &l : levels) if (!l.id.isEmpty()) knownIds.insert(normKey(l.id));
        for (const AiBuildingWall &w : walls) if (!w.id.isEmpty()) knownIds.insert(normKey(w.id));
        for (const AiBuildingOpening &o : openings) if (!o.id.isEmpty()) knownIds.insert(normKey(o.id));
        for (const AiBuildingShaft &s : shafts) if (!s.id.isEmpty()) knownIds.insert(normKey(s.id));
        for (const AiBuildingRoom &r : rooms) if (!r.id.isEmpty()) knownIds.insert(normKey(r.id));
        for (const AiElectricalPanel &p : mep.electricalPanels) if (!p.id.isEmpty()) knownIds.insert(normKey(p.id));
        for (const AiMepSegment &seg : mep.segments) if (!seg.id.isEmpty()) knownIds.insert(normKey(seg.id));
        for (const AiMepTerminal &term : mep.terminals) if (!term.id.isEmpty()) knownIds.insert(normKey(term.id));
        for (const AiStructuralBoxItem &it : structural.footings) if (!it.id.isEmpty()) knownIds.insert(normKey(it.id));
        for (const AiStructuralBoxItem &it : structural.columns) if (!it.id.isEmpty()) knownIds.insert(normKey(it.id));
        for (const AiStructuralLinearItem &it : structural.beams) if (!it.id.isEmpty()) knownIds.insert(normKey(it.id));
        for (const AiStructuralBoxItem &it : structural.slabs) if (!it.id.isEmpty()) knownIds.insert(normKey(it.id));
        for (const AiStructuralLinearItem &it : structural.members) if (!it.id.isEmpty()) knownIds.insert(normKey(it.id));
        for (const AiTwinPort3d &p : ports) if (!p.id.isEmpty()) knownIds.insert(normKey(p.id));
        for (const AiTwinRoute3d &r : routes3d) if (!r.id.isEmpty()) knownIds.insert(normKey(r.id));
        for (const QJsonValue &nv : nodes) {
            const QString nid = nv.toObject().value(QStringLiteral("id")).toString().trimmed();
            if (!nid.isEmpty()) knownIds.insert(normKey(nid));
        }

        QSet<QString> seenReqIds;
        for (const AiInterfaceRequest &req : interfaceRequests) {
            const QString rk = normKey(req.id);
            if (rk.isEmpty()) {
                addError(1, QStringLiteral("interface_request_missing_id"), QString(),
                         QStringLiteral("Запрос интерфейса не содержит 'id'."));
                continue;
            }
            if (seenReqIds.contains(rk)) {
                addError(3, QStringLiteral("duplicate_interface_request_id"), req.id,
                         QStringLiteral("Дублирующийся id запроса интерфейса '%1'.").arg(req.id));
            }
            seenReqIds.insert(rk);

            if (req.fromScope.trimmed().isEmpty() || req.toScope.trimmed().isEmpty()) {
                addError(1, QStringLiteral("interface_request_missing_scope"), req.id,
                         QStringLiteral("Запрос интерфейса '%1' должен содержать непустые from_scope и to_scope.").arg(req.id));
            }
            if (!validKinds.contains(normKey(req.kind))) {
                addError(1, QStringLiteral("interface_request_invalid_kind"), req.id,
                         QStringLiteral("Недопустимый kind '%1' в запросе интерфейса '%2'.").arg(req.kind, req.id));
            }
            const QString st = req.status.trimmed().isEmpty() ? QStringLiteral("open") : normKey(req.status);
            if (!validStatuses.contains(st)) {
                addError(1, QStringLiteral("interface_request_invalid_status"), req.id,
                         QStringLiteral("Недопустимый status '%1' в запросе интерфейса '%2'.").arg(req.status, req.id));
            }
            if (!req.targetElementId.trimmed().isEmpty() && !knownIds.contains(normKey(req.targetElementId))) {
                addError(3, QStringLiteral("interface_request_unknown_target"), req.id,
                         QStringLiteral("Запрос интерфейса '%1' ссылается на несуществующий элемент '%2'.")
                             .arg(req.id, req.targetElementId));
            }
        }
    }

    if (!ports.isEmpty() || !routes3d.isEmpty()) {
        QSet<QString> knownOwnerIds;
        for (const QJsonValue &nv : nodes) {
            const QString nid = nv.toObject().value(QStringLiteral("id")).toString().trimmed();
            if (!nid.isEmpty()) knownOwnerIds.insert(normKey(nid));
        }
        for (const AiBuildingWall &w : walls) if (!w.id.isEmpty()) knownOwnerIds.insert(normKey(w.id));
        for (const AiBuildingRoom &r : rooms) if (!r.id.isEmpty()) knownOwnerIds.insert(normKey(r.id));
        for (const AiMepTerminal &t : mep.terminals) if (!t.id.isEmpty()) knownOwnerIds.insert(normKey(t.id));
        for (const AiElectricalPanel &p : mep.electricalPanels) if (!p.id.isEmpty()) knownOwnerIds.insert(normKey(p.id));

        QSet<QString> portIds;
        for (const AiTwinPort3d &p : ports) {
            const QString pk = normKey(p.id);
            if (portIds.contains(pk)) {
                addError(3, QStringLiteral("duplicate_port_id"), p.id,
                         QStringLiteral("Дублирующийся id порта '%1'.").arg(p.id));
            }
            portIds.insert(pk);
            const double dirLen = std::sqrt(p.direction[0] * p.direction[0] + p.direction[1] * p.direction[1] + p.direction[2] * p.direction[2]);
            if (dirLen < 1e-6) {
                addError(1, QStringLiteral("port_zero_direction"), p.id,
                         QStringLiteral("Порт '%1' имеет нулевой вектор направления.").arg(p.id));
            }
            if (!p.nodeId.trimmed().isEmpty() && !knownOwnerIds.isEmpty() && !knownOwnerIds.contains(normKey(p.nodeId))) {
                addError(3, QStringLiteral("port_unknown_node"), p.id,
                         QStringLiteral("Порт '%1' ссылается на несуществующий узел '%2'.").arg(p.id, p.nodeId));
            }
            if (p.diameterMm < 0.0 || p.widthMm < 0.0 || p.heightMm < 0.0) {
                addError(1, QStringLiteral("port_negative_size"), p.id,
                         QStringLiteral("Порт '%1' имеет отрицательный размер.").arg(p.id));
            }
        }

        QSet<QString> routeIds;
        for (const AiTwinRoute3d &rt : routes3d) {
            const QString rk = normKey(rt.id);
            if (routeIds.contains(rk)) {
                addError(3, QStringLiteral("duplicate_route_id"), rt.id,
                         QStringLiteral("Дублирующийся id трассы '%1'.").arg(rt.id));
            }
            routeIds.insert(rk);
            if (!rt.fromPortId.trimmed().isEmpty() && !portIds.contains(normKey(rt.fromPortId))) {
                addError(3, QStringLiteral("route_unknown_port"), rt.id,
                         QStringLiteral("Трасса '%1' ссылается на несуществующий from_port_id '%2'.").arg(rt.id, rt.fromPortId));
            }
            if (!rt.toPortId.trimmed().isEmpty() && !portIds.contains(normKey(rt.toPortId))) {
                addError(3, QStringLiteral("route_unknown_port"), rt.id,
                         QStringLiteral("Трасса '%1' ссылается на несуществующий to_port_id '%2'.").arg(rt.id, rt.toPortId));
            }
            if (!rt.waypointsMm.isEmpty() && rt.waypointsMm.size() < 2) {
                addError(1, QStringLiteral("route_insufficient_waypoints"), rt.id,
                         QStringLiteral("Трасса '%1' должна содержать не менее 2 точек.").arg(rt.id));
            }
        }
    }

    const QString dom = effectiveDomain();
    const IAiTwinDomainPack *pack = AiTwinDomainRegistry::instance().findPack(dom);
    if (pack) {
        pack->validateDomain(*this, report);
        if (report.summary.isEmpty()) {
            report.summary = pack->buildDomainSummary(*this);
        }
    } else {
        if (const IAiTwinDomainPack *genericPack = AiTwinDomainRegistry::instance().findPack(QStringLiteral("generic"))) {
            genericPack->validateDomain(*this, report);
            report.summary = genericPack->buildDomainSummary(*this);
        }
        addWarning(1, QStringLiteral("unknown_domain_pack"), dom,
                   QStringLiteral("Не зарегистрирован пакет домена '%1'; выполнена базовая проверка универсального ядра.")
                       .arg(dom));
    }

    AiTwinGeometryChecks::verify3dConstraints(*this, report);

    report.summary.insert(QStringLiteral("domain"), dom);
    report.summary.insert(QStringLiteral("nodes"), nodes.size());
    report.summary.insert(QStringLiteral("constraints"), constraints.size());
    if (!ports.isEmpty()) report.summary.insert(QStringLiteral("ports"), ports.size());
    if (!routes3d.isEmpty()) report.summary.insert(QStringLiteral("routes_3d"), routes3d.size());
    if (!interfaceRequests.isEmpty()) {
        report.summary.insert(QStringLiteral("interface_requests"), interfaceRequests.size());
    }
    if (!workPackages.isEmpty()) {
        QSet<QString> wpIds;
        QHash<QString, QStringList> depsById;
        const QStringList validWpStatuses = AiWorkPackageSpec::allowedStatuses();
        for (const AiWorkPackageSpec &wp : workPackages) {
            const QString k = normKey(wp.id);
            if (wpIds.contains(k)) {
                addError(1, QStringLiteral("work_package_duplicate_id"), wp.id,
                         QStringLiteral("Дублирующийся id рабочего пакета '%1'.").arg(wp.id));
            } else {
                wpIds.insert(k);
                QStringList normDeps;
                for (const QString &d : wp.dependsOn) normDeps.append(normKey(d));
                depsById.insert(k, normDeps);
            }
            if (!validWpStatuses.contains(wp.status.trimmed().toLower())) {
                addError(1, QStringLiteral("work_package_invalid_status"), wp.id,
                         QStringLiteral("Недопустимый статус рабочего пакета '%1': '%2'.").arg(wp.id, wp.status));
            }
        }
        for (const AiWorkPackageSpec &wp : workPackages) {
            for (const QString &d : wp.dependsOn) {
                if (!wpIds.contains(normKey(d))) {
                    addError(3, QStringLiteral("work_package_unknown_dependency"), wp.id,
                             QStringLiteral("Рабочий пакет '%1' ссылается на неизвестную зависимость '%2'.").arg(wp.id, d));
                }
            }
        }
        // 3-color DFS cycle detection (0=unvisited, 1=visiting, 2=done)
        QHash<QString, int> color;
        bool hasCycle = false;
        std::function<void(const QString &)> dfs = [&](const QString &u) {
            if (hasCycle) return;
            color[u] = 1;
            for (const QString &v : depsById.value(u)) {
                if (!depsById.contains(v)) continue;
                const int cv = color.value(v, 0);
                if (cv == 1) {
                    hasCycle = true;
                    addError(3, QStringLiteral("work_package_cycle"), u,
                             QStringLiteral("Обнаружен цикл зависимостей в work_packages с участием '%1' -> '%2'.").arg(u, v));
                    return;
                }
                if (cv == 0) dfs(v);
            }
            color[u] = 2;
        };
        for (auto it = depsById.constBegin(); it != depsById.constEnd() && !hasCycle; ++it) {
            if (color.value(it.key(), 0) == 0) dfs(it.key());
        }
        report.summary.insert(QStringLiteral("work_packages"), workPackages.size());
    }
    report.ok = report.errors.isEmpty();
    return report;
}

void AiBuildingIr::runAecDomainValidation(AiIrValidationReport &report) const
{
    auto addError = [&](int rule, const QString &code, const QString &elementId,
                        const QString &message, const QJsonObject &details = {}) {
        report.errors.append(AiIrValidationIssue{
            QStringLiteral("error"), rule, code, elementId, message, details
        });
    };
    auto addWarning = [&](int rule, const QString &code, const QString &elementId,
                          const QString &message, const QJsonObject &details = {}) {
        report.warnings.append(AiIrValidationIssue{
            QStringLiteral("warning"), rule, code, elementId, message, details
        });
    };

    // -------------------------------------------------------------------------
    // Rule 1: Unique case-insensitive IDs across AEC model elements
    // -------------------------------------------------------------------------
    QHash<QString, QString> seenGlobalIds;
    auto registerId = [&](const QString &category, const QString &id) {
        const QString trimmed = id.trimmed();
        if (trimmed.isEmpty()) {
            addError(1, QStringLiteral("empty_id"), category,
                     QStringLiteral("Элемент категории '%1' имеет пустой идентификатор.").arg(category));
            return;
        }
        const QString k = normKey(trimmed);
        if (seenGlobalIds.contains(k)) {
            addError(1, QStringLiteral("duplicate_id"), trimmed,
                     QStringLiteral("Дублирующийся идентификатор '%1' (без учёта регистра): уже использован в '%2', повтор в '%3'.")
                         .arg(trimmed, seenGlobalIds.value(k), category),
                     QJsonObject{{QStringLiteral("first_category"), seenGlobalIds.value(k)},
                                 {QStringLiteral("duplicate_category"), category}});
        } else {
            seenGlobalIds.insert(k, category);
        }
    };

    for (const AiGridAxis &a : grid.x) registerId(QStringLiteral("grid.x"), a.id);
    for (const AiGridAxis &a : grid.y) registerId(QStringLiteral("grid.y"), a.id);
    for (const AiBuildingLevel &l : levels) registerId(QStringLiteral("levels"), l.id);
    for (const AiWallType &wt : wallTypes) registerId(QStringLiteral("wall_types"), wt.id);
    for (const AiBuildingWall &w : walls) registerId(QStringLiteral("walls"), w.id);
    for (const AiBuildingOpening &o : openings) registerId(QStringLiteral("openings"), o.id);
    for (const AiBuildingShaft &s : shafts) registerId(QStringLiteral("shafts"), s.id);
    for (const AiBuildingRoom &r : rooms) registerId(QStringLiteral("rooms"), r.id);
    for (const AiMepSystem &m : mep.systems) registerId(QStringLiteral("mep.systems"), m.id);
    for (const AiMepSegment &m : mep.segments) registerId(QStringLiteral("mep.segments"), m.id);
    for (const AiMepTerminal &m : mep.terminals) registerId(QStringLiteral("mep.terminals"), m.id);
    for (const AiElectricalPanel &p : mep.electricalPanels) {
        registerId(QStringLiteral("mep.electrical_panels"), p.id);
        QSet<QString> panelGroupIds;
        for (const AiElectricalGroup &g : p.groups) {
            const QString gk = normKey(g.id);
            if (gk.isEmpty()) {
                addError(1, QStringLiteral("empty_id"), p.id,
                         QStringLiteral("Группа щита '%1' имеет пустой идентификатор.").arg(p.id));
            } else if (panelGroupIds.contains(gk)) {
                addError(1, QStringLiteral("duplicate_id"), g.id,
                         QStringLiteral("Дублирующийся ID группы '%1' внутри щита '%2'.").arg(g.id, p.id));
            } else {
                panelGroupIds.insert(gk);
            }
        }
    }

    // -------------------------------------------------------------------------
    // Rule 2: Monotonicity of grid X/Y and levels (step > 0, storey height >= 2000 mm)
    // -------------------------------------------------------------------------
    if (grid.x.size() < 2) {
        addError(2, QStringLiteral("insufficient_grid_axes"), QStringLiteral("grid.x"),
                 QStringLiteral("Сетка по оси X должна содержать минимум 2 оси."));
    }
    if (grid.y.size() < 2) {
        addError(2, QStringLiteral("insufficient_grid_axes"), QStringLiteral("grid.y"),
                 QStringLiteral("Сетка по оси Y должна содержать минимум 2 оси."));
    }
    for (int i = 1; i < grid.x.size(); ++i) {
        if (grid.x[i].coordMm <= grid.x[i - 1].coordMm + kGeomEps) {
            addError(2, QStringLiteral("non_monotonic_grid"), grid.x[i].id,
                     QStringLiteral("Координаты осей X должны строго возрастать: ось '%1' (%2 мм) <= '%3' (%4 мм).")
                         .arg(grid.x[i].id).arg(grid.x[i].coordMm)
                         .arg(grid.x[i - 1].id).arg(grid.x[i - 1].coordMm),
                     QJsonObject{{QStringLiteral("axis_dir"), QStringLiteral("x")},
                                 {QStringLiteral("prev_coord_mm"), grid.x[i - 1].coordMm},
                                 {QStringLiteral("coord_mm"), grid.x[i].coordMm}});
        }
    }
    for (int i = 1; i < grid.y.size(); ++i) {
        if (grid.y[i].coordMm <= grid.y[i - 1].coordMm + kGeomEps) {
            addError(2, QStringLiteral("non_monotonic_grid"), grid.y[i].id,
                     QStringLiteral("Координаты осей Y должны строго возрастать: ось '%1' (%2 мм) <= '%3' (%4 мм).")
                         .arg(grid.y[i].id).arg(grid.y[i].coordMm)
                         .arg(grid.y[i - 1].id).arg(grid.y[i - 1].coordMm),
                     QJsonObject{{QStringLiteral("axis_dir"), QStringLiteral("y")},
                                 {QStringLiteral("prev_coord_mm"), grid.y[i - 1].coordMm},
                                 {QStringLiteral("coord_mm"), grid.y[i].coordMm}});
        }
    }

    QSet<QString> referencedLevels;
    for (const AiBuildingWall &w : walls) referencedLevels.insert(normKey(w.level));
    for (const AiBuildingRoom &r : rooms) referencedLevels.insert(normKey(r.level));
    for (const AiBuildingShaft &s : shafts) {
        for (const QString &sl : s.levels) referencedLevels.insert(normKey(sl));
    }

    if (levels.isEmpty()) {
        addError(2, QStringLiteral("missing_levels"), QStringLiteral("levels"),
                 QStringLiteral("Список уровней 'levels' не должен быть пустым."));
    }
    for (int i = 0; i < levels.size(); ++i) {
        const AiBuildingLevel &lvl = levels[i];
        if (i > 0 && lvl.elevationMm <= levels[i - 1].elevationMm + kGeomEps) {
            addError(2, QStringLiteral("non_monotonic_levels"), lvl.id,
                     QStringLiteral("Отметки уровней должны строго возрастать: '%1' (%2 мм) <= '%3' (%4 мм).")
                         .arg(lvl.id).arg(lvl.elevationMm)
                         .arg(levels[i - 1].id).arg(levels[i - 1].elevationMm));
        }
        const bool isSubgradeUnoccupied = (lvl.elevationMm < 0.0) && !referencedLevels.contains(normKey(lvl.id));
        if (!isSubgradeUnoccupied) {
            if (lvl.clearHeightMm > 0.0 && lvl.clearHeightMm < kMinStoreyHeightMm - kGeomEps) {
                addError(2, QStringLiteral("level_clear_height_too_small"), lvl.id,
                         QStringLiteral("Высота этажа '%1' в свету (%2 мм) меньше минимальных 2000 мм.")
                             .arg(lvl.id).arg(lvl.clearHeightMm));
            }
            if (i + 1 < levels.size()) {
                const double step = levels[i + 1].elevationMm - lvl.elevationMm;
                if (step < kMinStoreyHeightMm - kGeomEps) {
                    addError(2, QStringLiteral("level_step_too_small"), lvl.id,
                             QStringLiteral("Межэтажный шаг от '%1' до '%2' (%3 мм) меньше минимальных 2000 мм.")
                                 .arg(lvl.id, levels[i + 1].id).arg(step));
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // Rule 3: Reference validity (axes, levels, wall_types, host_wall_id, boiler_room_id, artifacts)
    // -------------------------------------------------------------------------
    auto checkAnchorRefs = [&](const AiAxisAnchor &anchor, const QString &ownerId, const QString &fieldLabel) -> bool {
        bool ok = true;
        if (!grid.findAxisX(anchor.axisX)) {
            addError(3, QStringLiteral("invalid_axis_ref"), ownerId,
                     QStringLiteral("Элемент '%1' (%2) ссылается на несуществующую ось X '%3'.")
                         .arg(ownerId, fieldLabel, anchor.axisX));
            ok = false;
        }
        if (!grid.findAxisY(anchor.axisY)) {
            addError(3, QStringLiteral("invalid_axis_ref"), ownerId,
                     QStringLiteral("Элемент '%1' (%2) ссылается на несуществующую ось Y '%3'.")
                         .arg(ownerId, fieldLabel, anchor.axisY));
            ok = false;
        }
        return ok;
    };

    QHash<QString, AiResolvedWall> resolvedWallsByLowerId;
    for (const AiBuildingWall &w : walls) {
        if (!findLevel(w.level)) {
            addError(3, QStringLiteral("invalid_level_ref"), w.id,
                     QStringLiteral("Стена '%1' ссылается на несуществующий уровень '%2'.").arg(w.id, w.level));
        }
        if (!w.heightToLevel.isEmpty() && !findLevel(w.heightToLevel)) {
            addError(3, QStringLiteral("invalid_level_ref"), w.id,
                     QStringLiteral("Стена '%1' (height_to_level) ссылается на несуществующий уровень '%2'.")
                         .arg(w.id, w.heightToLevel));
        }
        const AiWallType *wt = findWallType(w.type);
        if (!wt) {
            addError(3, QStringLiteral("invalid_wall_type_ref"), w.id,
                     QStringLiteral("Стена '%1' ссылается на несуществующий тип стены '%2'.").arg(w.id, w.type));
        } else if (wt->thicknessMm <= 0.0) {
            addError(3, QStringLiteral("invalid_wall_type_thickness"), wt->id,
                     QStringLiteral("Тип стены '%1' имеет неположительную толщину %2 мм.").arg(wt->id).arg(wt->thicknessMm));
        }
        const bool fromOk = checkAnchorRefs(w.from, w.id, QStringLiteral("from"));
        const bool toOk = checkAnchorRefs(w.to, w.id, QStringLiteral("to"));
        if (wt && fromOk && toOk) {
            AiResolvedWall rw;
            if (resolveWall(w, rw)) {
                if (rw.lengthMm <= kWallBodyEps) {
                    addError(3, QStringLiteral("zero_length_wall"), w.id,
                             QStringLiteral("Стена '%1' имеет нулевую длину.").arg(w.id));
                } else {
                    resolvedWallsByLowerId.insert(normKey(w.id), rw);
                }
            }
        }
    }

    for (const AiBuildingOpening &o : openings) {
        if (!findWall(o.hostWallId)) {
            addError(3, QStringLiteral("invalid_host_wall_ref"), o.id,
                     QStringLiteral("Проём '%1' ссылается на несуществующую стену '%2'.").arg(o.id, o.hostWallId));
        }
    }

    for (const AiBuildingShaft &s : shafts) {
        if (s.levels.isEmpty()) {
            addError(5, QStringLiteral("shaft_missing_levels"), s.id,
                     QStringLiteral("Шахта '%1' должна перечислять уровни в 'levels[]'.").arg(s.id));
        }
        for (const QString &lvlId : s.levels) {
            if (!findLevel(lvlId)) {
                addError(3, QStringLiteral("invalid_level_ref"), s.id,
                         QStringLiteral("Шахта '%1' ссылается на несуществующий уровень '%2'.").arg(s.id, lvlId));
            }
        }
        checkAnchorRefs(s.anchor, s.id, QStringLiteral("anchor"));
    }

    for (const AiBuildingRoom &r : rooms) {
        if (!findLevel(r.level)) {
            addError(3, QStringLiteral("invalid_level_ref"), r.id,
                     QStringLiteral("Помещение '%1' ссылается на несуществующий уровень '%2'.").arg(r.id, r.level));
        }
        for (const QString &wid : r.wallIds) {
            if (!findWall(wid)) {
                addError(3, QStringLiteral("invalid_wall_ref"), r.id,
                         QStringLiteral("Помещение '%1' ссылается на несуществующую стену '%2'.").arg(r.id, wid));
            }
        }
        if (r.boundsAxes.valid) {
            checkAnchorRefs(r.boundsAxes.minAnchor, r.id, QStringLiteral("bounds_axes.from"));
            checkAnchorRefs(r.boundsAxes.maxAnchor, r.id, QStringLiteral("bounds_axes.to"));
        }
    }

    if (roof.present && !roof.baseLevel.isEmpty() && !findLevel(roof.baseLevel)) {
        addError(3, QStringLiteral("invalid_level_ref"), QStringLiteral("roof"),
                 QStringLiteral("Кровля ссылается на несуществующий базовый уровень '%1'.").arg(roof.baseLevel));
    }

    for (const AiElectricalPanel &p : mep.electricalPanels) {
        if (!p.level.isEmpty() && !findLevel(p.level)) {
            addError(3, QStringLiteral("invalid_level_ref"), p.id,
                     QStringLiteral("Щит ЭОМ '%1' ссылается на несуществующий уровень '%2'.").arg(p.id, p.level));
        }
        if (!p.hostWallId.isEmpty()) {
            if (!findWall(p.hostWallId)) {
                addError(3, QStringLiteral("invalid_host_wall_ref"), p.id,
                         QStringLiteral("Щит ЭОМ '%1' ссылается на несуществующую стену '%2'.").arg(p.id, p.hostWallId));
            } else if (resolvedWallsByLowerId.contains(normKey(p.hostWallId))) {
                const AiResolvedWall &rw = resolvedWallsByLowerId[normKey(p.hostWallId)];
                if (p.offsetMm < -kGeomEps || p.offsetMm > rw.lengthMm + kGeomEps) {
                    addError(3, QStringLiteral("panel_out_of_wall_bounds"), p.id,
                             QStringLiteral("Щит ЭОМ '%1' (offset %2 мм) выходит за длину стены '%3' (%4 мм).")
                                 .arg(p.id).arg(p.offsetMm).arg(rw.id).arg(rw.lengthMm));
                }
            }
        }
    }

    QSet<QString> mepSystemKeys;
    for (const AiMepSystem &m : mep.systems) mepSystemKeys.insert(normKey(m.id));
    const auto checkMepRefs = [&](const QString &id, const QString &system, const QString &level) {
        if (!level.isEmpty() && !findLevel(level)) {
            addError(3, QStringLiteral("invalid_level_ref"), id,
                     QStringLiteral("Элемент сети '%1' ссылается на несуществующий уровень '%2'.").arg(id, level));
        }
        if (system.isEmpty()) {
            addWarning(3, QStringLiteral("mep_without_system"), id,
                       QStringLiteral("Элемент сети '%1' не отнесён ни к одной системе.").arg(id));
        } else if (!mepSystemKeys.contains(normKey(system))) {
            addError(3, QStringLiteral("invalid_system_ref"), id,
                     QStringLiteral("Элемент сети '%1' ссылается на несуществующую систему '%2'.").arg(id, system));
        }
    };
    for (const AiMepSegment &m : mep.segments) {
        checkMepRefs(m.id, m.system, m.level);
        if (!m.isRound() && !(m.widthMm > 0.0 && m.heightMm > 0.0)) {
            addError(3, QStringLiteral("invalid_mep_section"), m.id,
                     QStringLiteral("Участок '%1' не имеет сечения: нужен 'diameter_mm' или 'width_mm' и 'height_mm' больше нуля.").arg(m.id));
        }
        if (m.lengthMm() < 1.0) {
            addError(3, QStringLiteral("zero_length_segment"), m.id,
                     QStringLiteral("Участок '%1' имеет нулевую длину.").arg(m.id));
        }
    }
    for (const AiMepTerminal &m : mep.terminals) {
        checkMepRefs(m.id, m.system, m.level);
        if (!(m.sizeMm[0] > 0.0 && m.sizeMm[1] > 0.0 && m.sizeMm[2] > 0.0)) {
            addError(3, QStringLiteral("invalid_mep_section"), m.id,
                     QStringLiteral("Устройство '%1': все размеры 'size_mm' должны быть больше нуля.").arg(m.id));
        }
    }

    if (mep.heating.present && !mep.heating.boilerRoomId.isEmpty() && !findRoom(mep.heating.boilerRoomId)) {
        addError(3, QStringLiteral("invalid_room_ref"), QStringLiteral("mep.heating"),
                 QStringLiteral("Отопление ссылается на несуществующую котельную '%1'.").arg(mep.heating.boilerRoomId));
    }

    // -------------------------------------------------------------------------
    // Rule 4: Openings inside host wall bounds (0 < offset, offset + width <= length)
    //         and no overlaps (min 100 mm pier between adjacent openings)
    // -------------------------------------------------------------------------
    QHash<QString, QList<AiBuildingOpening>> openingsByWall;
    for (const AiBuildingOpening &o : openings) {
        if (o.kind != QLatin1String("window") && o.kind != QLatin1String("door")) {
            addError(4, QStringLiteral("invalid_opening_kind"), o.id,
                     QStringLiteral("Проём '%1' имеет неизвестный тип '%2' (ожидается 'window' или 'door').")
                         .arg(o.id, o.kind));
        }
        if (o.widthMm <= 0.0 || o.heightMm <= 0.0 || o.sillMm < 0.0) {
            addError(4, QStringLiteral("invalid_opening_dimensions"), o.id,
                     QStringLiteral("Проём '%1' имеет некорректные габариты (width=%2, height=%3, sill=%4).")
                         .arg(o.id).arg(o.widthMm).arg(o.heightMm).arg(o.sillMm));
        }
        const QString wk = normKey(o.hostWallId);
        if (!resolvedWallsByLowerId.contains(wk)) {
            continue;
        }
        const AiResolvedWall &rw = resolvedWallsByLowerId[wk];
        if (o.offsetMm <= 0.0 || o.offsetMm + o.widthMm > rw.lengthMm + kGeomEps) {
            addError(4, QStringLiteral("opening_out_of_wall_bounds"), o.id,
                     QStringLiteral("Проём '%1' [%2..%3 мм] выходит за пределы стены '%4' (длина %5 мм).")
                         .arg(o.id).arg(o.offsetMm).arg(o.offsetMm + o.widthMm).arg(rw.id).arg(rw.lengthMm),
                     QJsonObject{{QStringLiteral("host_wall_id"), rw.id},
                                 {QStringLiteral("offset_mm"), o.offsetMm},
                                 {QStringLiteral("width_mm"), o.widthMm},
                                 {QStringLiteral("wall_length_mm"), rw.lengthMm}});
        }
        openingsByWall[wk].append(o);
    }

    for (auto it = openingsByWall.begin(); it != openingsByWall.end(); ++it) {
        QList<AiBuildingOpening> &list = it.value();
        std::sort(list.begin(), list.end(), [](const AiBuildingOpening &a, const AiBuildingOpening &b) {
            if (std::abs(a.offsetMm - b.offsetMm) > kGeomEps) {
                return a.offsetMm < b.offsetMm;
            }
            return a.id < b.id;
        });
        for (int i = 1; i < list.size(); ++i) {
            const AiBuildingOpening &prev = list[i - 1];
            const AiBuildingOpening &curr = list[i];
            const double prevEnd = prev.offsetMm + prev.widthMm;
            const double gap = curr.offsetMm - prevEnd;
            if (gap < -kGeomEps) {
                addError(4, QStringLiteral("opening_overlap"), curr.id,
                         QStringLiteral("Проёмы '%1' [%2..%3] и '%4' [%5..%6] на стене '%7' пересекаются (наложение %8 мм).")
                             .arg(prev.id).arg(prev.offsetMm).arg(prevEnd)
                             .arg(curr.id).arg(curr.offsetMm).arg(curr.offsetMm + curr.widthMm)
                             .arg(curr.hostWallId).arg(-gap),
                         QJsonObject{{QStringLiteral("host_wall_id"), curr.hostWallId},
                                     {QStringLiteral("prev_opening_id"), prev.id},
                                     {QStringLiteral("overlap_mm"), -gap}});
            } else if (gap < kMinOpeningPierMm - kGeomEps) {
                addError(4, QStringLiteral("opening_pier_too_narrow"), curr.id,
                         QStringLiteral("Простенок между проёмами '%1' и '%2' на стене '%3' (%4 мм) меньше минимальных 100 мм.")
                             .arg(prev.id, curr.id, curr.hostWallId).arg(gap),
                         QJsonObject{{QStringLiteral("host_wall_id"), curr.hostWallId},
                                     {QStringLiteral("prev_opening_id"), prev.id},
                                     {QStringLiteral("pier_mm"), gap}});
            }
        }
    }

    // Rule 4b: Door swing envelope conflicts (door-to-door overlap or leaf swinging into another wall)
    {
        struct DoorSwingEntry {
            QString openingId;
            QString hostWallId;
            QString levelKey;
            AiRectMm swingBox;
        };
        QList<DoorSwingEntry> swingEntries;
        for (const AiBuildingOpening &o : openings) {
            if (o.kind != QLatin1String("door")) {
                continue;
            }
            const QString swingKey = normKey(o.swing);
            double side = 0.0;
            if (swingKey == QLatin1String("inward") || swingKey == QLatin1String("left") || swingKey == QLatin1String("in")) {
                side = 1.0;
            } else if (swingKey == QLatin1String("outward") || swingKey == QLatin1String("right") || swingKey == QLatin1String("out")) {
                side = -1.0;
            } else {
                continue;
            }
            const QString wk = normKey(o.hostWallId);
            if (!resolvedWallsByLowerId.contains(wk)) {
                continue;
            }
            const AiResolvedWall &rw = resolvedWallsByLowerId.value(wk);
            if (rw.lengthMm <= kGeomEps || o.widthMm <= 100.0) {
                continue;
            }
            const double ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
            const double uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
            const double nx = -uy * side;
            const double ny = ux * side;
            const double halfThick = rw.thicknessMm * 0.5;
            const double insetT = std::min(40.0, o.widthMm * 0.1);
            const double t0 = o.offsetMm + insetT;
            const double t1 = o.offsetMm + o.widthMm - insetT;
            const double n0 = halfThick + 20.0;
            const double n1 = halfThick + o.widthMm - insetT;
            if (t1 <= t0 + kGeomEps || n1 <= n0 + kGeomEps) {
                continue;
            }

            auto makeSwingRect = [&](double a0, double a1, double b0, double b1) -> AiRectMm {
                const double ts[2] = {a0, a1};
                const double ns[2] = {b0, b1};
                AiRectMm r{1e18, 1e18, -1e18, -1e18};
                for (int ti = 0; ti < 2; ++ti) {
                    for (int ni = 0; ni < 2; ++ni) {
                        const double px = rw.startMm.xMm + ux * ts[ti] + nx * ns[ni];
                        const double py = rw.startMm.yMm + uy * ts[ti] + ny * ns[ni];
                        r.minX = std::min(r.minX, px);
                        r.minY = std::min(r.minY, py);
                        r.maxX = std::max(r.maxX, px);
                        r.maxY = std::max(r.maxY, py);
                    }
                }
                return r;
            };

            const AiRectMm swingBox = makeSwingRect(t0, t1, n0, n1);
            const QString lvlKey = normKey(rw.level);

            for (const DoorSwingEntry &prev : swingEntries) {
                if (prev.levelKey != lvlKey) {
                    continue;
                }
                const double overlapArea = rectIntersectionAreaMm2(prev.swingBox, swingBox);
                if (overlapArea > 10000.0) {
                    addWarning(4, QStringLiteral("door_swing_conflict"), o.id,
                               QStringLiteral("Сектор открывания двери '%1' пересекается с дверью '%2' на уровне '%3'.")
                                   .arg(o.id, prev.openingId, rw.level),
                               QJsonObject{{QStringLiteral("conflict_kind"), QStringLiteral("door_to_door")},
                                           {QStringLiteral("other_opening_id"), prev.openingId},
                                           {QStringLiteral("level"), rw.level},
                                           {QStringLiteral("overlap_area_mm2"), std::round(overlapArea)}});
                }
            }

            const double wallInsetT = std::min(80.0, o.widthMm * 0.15);
            const double wallN0 = halfThick + std::min(80.0, o.widthMm * 0.15);
            const double wallN1 = halfThick + o.widthMm - 40.0;
            if (o.offsetMm + o.widthMm - wallInsetT > o.offsetMm + wallInsetT + kGeomEps &&
                wallN1 > wallN0 + kGeomEps) {
                const AiRectMm wallCheckBox = makeSwingRect(
                    o.offsetMm + wallInsetT, o.offsetMm + o.widthMm - wallInsetT, wallN0, wallN1);
                for (auto itW = resolvedWallsByLowerId.constBegin(); itW != resolvedWallsByLowerId.constEnd(); ++itW) {
                    const AiResolvedWall &otherW = itW.value();
                    if (normKey(otherW.level) != lvlKey || normKey(otherW.id) == wk) {
                        continue;
                    }
                    if (wallBodyCutsRectInterior(otherW, wallCheckBox)) {
                        addWarning(4, QStringLiteral("door_swing_conflict"), o.id,
                                   QStringLiteral("Полотно двери '%1' открывается в перегородку/стену '%2' на уровне '%3'.")
                                       .arg(o.id, otherW.id, rw.level),
                                   QJsonObject{{QStringLiteral("conflict_kind"), QStringLiteral("door_into_wall")},
                                               {QStringLiteral("blocking_wall_id"), otherW.id},
                                               {QStringLiteral("level"), rw.level}});
                        break;
                    }
                }
            }

            swingEntries.append(DoorSwingEntry{o.id, o.hostWallId, lvlKey, swingBox});
        }
    }

    // -------------------------------------------------------------------------
    // Rule 5: Through-floor shaft consistency
    // -------------------------------------------------------------------------
    struct ResolvedRoomEntry {
        AiBuildingRoom room;
        AiRectMm rect;
        bool validRect = false;
        bool wet = false;
    };
    QHash<QString, QList<ResolvedRoomEntry>> roomsByLevel;
    for (const AiBuildingRoom &r : rooms) {
        ResolvedRoomEntry e;
        e.room = r;
        e.validRect = resolveRoomBounds(r, e.rect) && e.rect.isValid();
        e.wet = isWetRoom(r, mep.heating.boilerRoomId);
        roomsByLevel[normKey(r.level)].append(e);
    }

    for (const AiBuildingShaft &s : shafts) {
        if (s.widthMm <= 0.0 || s.depthMm <= 0.0) {
            addError(5, QStringLiteral("invalid_shaft_dimensions"), s.id,
                     QStringLiteral("Шахта '%1' должна иметь положительные width_mm и depth_mm.").arg(s.id));
            continue;
        }
        AiRectMm shaftRect;
        if (!resolveShaftBounds(s, shaftRect) || !shaftRect.isValid()) {
            continue;
        }

        for (const QString &lvlId : s.levels) {
            if (!findLevel(lvlId)) {
                continue;
            }
            const QString lk = normKey(lvlId);

            // Check load-bearing walls on this level for strict interior cut
            for (const AiBuildingWall &w : walls) {
                if (normKey(w.level) != lk) continue;
                const QString wk = normKey(w.id);
                if (!resolvedWallsByLowerId.contains(wk)) continue;
                const AiResolvedWall &rw = resolvedWallsByLowerId[wk];
                if (!rw.loadBearing) continue;

                if (wallBodyCutsRectInterior(rw, shaftRect)) {
                    addError(5, QStringLiteral("shaft_cut_by_load_bearing_wall"), s.id,
                             QStringLiteral("Несущая стена '%1' на уровне '%2' перерезает шахту '%3'.")
                                 .arg(rw.id, lvlId, s.id),
                             QJsonObject{{QStringLiteral("wall_id"), rw.id},
                                         {QStringLiteral("level"), lvlId},
                                         {QStringLiteral("shaft_bounds_mm"), shaftRect.toJsonArray()}});
                }
            }

            if (s.kind == QLatin1String("wet_mep")) {
                const QList<ResolvedRoomEntry> levelRooms = roomsByLevel.value(lk);
                QList<ResolvedRoomEntry> wetRooms;
                QList<ResolvedRoomEntry> dryRooms;
                for (const ResolvedRoomEntry &re : levelRooms) {
                    if (!re.validRect) continue;
                    if (re.wet) wetRooms.append(re);
                    else dryRooms.append(re);
                }

                if (!levelRooms.isEmpty() && wetRooms.isEmpty()) {
                    addError(5, QStringLiteral("wet_shaft_no_wet_room_on_level"), s.id,
                             QStringLiteral("Мокрая/инженерная шахта '%1' привязана к уровню '%2', где нет мокрых помещений.")
                                 .arg(s.id, lvlId));
                } else if (!wetRooms.isEmpty()) {
                    AiRectMm wetEnv = wetRooms.first().rect;
                    bool insideAnySingleWetRoom = false;
                    for (const ResolvedRoomEntry &wr : wetRooms) {
                        wetEnv.minX = std::min(wetEnv.minX, wr.rect.minX);
                        wetEnv.minY = std::min(wetEnv.minY, wr.rect.minY);
                        wetEnv.maxX = std::max(wetEnv.maxX, wr.rect.maxX);
                        wetEnv.maxY = std::max(wetEnv.maxY, wr.rect.maxY);
                        if (rectContainsWithTol(wr.rect, shaftRect, 1.0)) {
                            insideAnySingleWetRoom = true;
                        }
                    }
                    if (!rectContainsWithTol(wetEnv, shaftRect, 1.0)) {
                        addError(5, QStringLiteral("wet_shaft_outside_wet_zone"), s.id,
                                 QStringLiteral("Мокрая шахта '%1' на уровне '%2' выходит за границы мокрых помещений.")
                                     .arg(s.id, lvlId),
                                 QJsonObject{{QStringLiteral("level"), lvlId},
                                             {QStringLiteral("shaft_bounds_mm"), shaftRect.toJsonArray()},
                                             {QStringLiteral("wet_envelope_mm"), wetEnv.toJsonArray()}});
                    } else if (!insideAnySingleWetRoom) {
                        for (const ResolvedRoomEntry &dr : dryRooms) {
                            if (rectIntersectionAreaMm2(shaftRect, dr.rect) > 100.0) {
                                addError(5, QStringLiteral("wet_shaft_in_dry_room"), s.id,
                                         QStringLiteral("Мокрая шахта '%1' на уровне '%2' заходит в сухое помещение '%3' (%4).")
                                             .arg(s.id, lvlId, dr.room.id, dr.room.name));
                            }
                        }
                    }
                }
            }
        }
    }

    // -------------------------------------------------------------------------
    // Rule 6: Room areas vs geometry, project total_area_m2, MEP electrical & heating loads
    // -------------------------------------------------------------------------
    for (const AiBuildingRoom &r : rooms) {
        if (r.areaM2 <= 0.0) {
            addError(6, QStringLiteral("invalid_room_area"), r.id,
                     QStringLiteral("Помещение '%1' имеет неположительную площадь %2 м².").arg(r.id).arg(r.areaM2));
            continue;
        }
        if (r.hasBoundsMm || r.boundsAxes.valid) {
            AiRectMm rect;
            QString bErr;
            if (!resolveRoomBounds(r, rect, &bErr) || !rect.isValid()) {
                addError(6, QStringLiteral("invalid_room_geometry"), r.id,
                         bErr.isEmpty() ? QStringLiteral("Помещение '%1' имеет некорректную геометрию границ.").arg(r.id) : bErr);
                continue;
            }
            const double calcArea = r.hasPolygonMm() ? r.polygonAreaM2() : rect.areaM2();
            const double relDiff = std::abs(r.areaM2 - calcArea) / std::max(calcArea, 1e-9);
            if (relDiff > 0.50) {
                addError(6, QStringLiteral("room_area_gross_mismatch"), r.id,
                         QStringLiteral("Площадь помещения '%1' (%2 м²) расходится с геометрией (%3 м²) на %4% (> 50%).")
                             .arg(r.id).arg(r.areaM2, 0, 'f', 2).arg(calcArea, 0, 'f', 2).arg(relDiff * 100.0, 0, 'f', 1),
                         QJsonObject{{QStringLiteral("declared_m2"), r.areaM2},
                                     {QStringLiteral("computed_m2"), std::round(calcArea * 1000.0) / 1000.0},
                                     {QStringLiteral("diff_pct"), std::round(relDiff * 1000.0) / 10.0}});
            } else if (relDiff > 0.05) {
                addWarning(6, QStringLiteral("room_area_geometry_deviation"), r.id,
                           QStringLiteral("Заявленная площадь помещения '%1' (%2 м²) отличается от габарита bounds (%3 м²) на %4% (> 5%).")
                               .arg(r.id).arg(r.areaM2, 0, 'f', 2).arg(calcArea, 0, 'f', 2).arg(relDiff * 100.0, 0, 'f', 1),
                           QJsonObject{{QStringLiteral("declared_m2"), r.areaM2},
                                       {QStringLiteral("computed_m2"), std::round(calcArea * 1000.0) / 1000.0},
                                       {QStringLiteral("diff_pct"), std::round(relDiff * 1000.0) / 10.0}});
            }
        }
    }

    if (project.hasTotalAreaM2) {
        if (project.totalAreaM2 <= 0.0) {
            addError(6, QStringLiteral("invalid_project_total_area"), QStringLiteral("project.total_area_m2"),
                     QStringLiteral("Поле 'project.total_area_m2' должно быть положительным."));
        } else if (!rooms.isEmpty()) {
            const double sumRooms = totalDeclaredRoomAreaM2();
            const double relTotal = std::abs(sumRooms - project.totalAreaM2) / std::max(project.totalAreaM2, 1e-9);
            if (relTotal > 0.05) {
                addError(6, QStringLiteral("project_total_area_mismatch"), QStringLiteral("project.total_area_m2"),
                         QStringLiteral("Сумма площадей помещений (%1 м²) расходится с project.total_area_m2 (%2 м²) на %3% (> 5%).")
                             .arg(sumRooms, 0, 'f', 2).arg(project.totalAreaM2, 0, 'f', 2).arg(relTotal * 100.0, 0, 'f', 1));
            }
        }
    }

    for (const AiElectricalPanel &p : mep.electricalPanels) {
        if (p.voltageV <= 0.0 || p.cosPhi <= 0.0 || p.cosPhi > 1.0) {
            addError(6, QStringLiteral("invalid_panel_electrical_params"), p.id,
                     QStringLiteral("Щит ЭОМ '%1' имеет некорректные параметры (voltage_v=%2, cos_phi=%3).")
                         .arg(p.id).arg(p.voltageV).arg(p.cosPhi));
            continue;
        }
        for (const AiElectricalGroup &g : p.groups) {
            if (g.powerKw < 0.0 || g.voltageV <= 0.0) {
                addError(6, QStringLiteral("invalid_group_electrical_params"), g.id,
                         QStringLiteral("Группа '%1' щита '%2' имеет некорректную мощность/напряжение.")
                             .arg(g.id, p.id));
                continue;
            }
            const int breakerAmps = parseBreakerRatingAmps(g.breaker);
            const double secMm2 = parseCableSectionMm2(g.cable);
            const double cableAmps = copperCableAmpacityPue(secMm2);
            if (breakerAmps > 0 && cableAmps > 0.0 && static_cast<double>(breakerAmps) > cableAmps + kGeomEps) {
                addError(6, QStringLiteral("group_breaker_exceeds_cable_ampacity"), g.id,
                         QStringLiteral("Группа '%1' щита '%2': номинал автомата %3 А превышает допустимый ток кабеля %4 (%5 А, ПУЭ).")
                             .arg(g.id, p.id).arg(breakerAmps).arg(g.cable).arg(cableAmps, 0, 'f', 1),
                         QJsonObject{{QStringLiteral("panel_id"), p.id},
                                     {QStringLiteral("breaker_a"), breakerAmps},
                                     {QStringLiteral("cable_ampacity_a"), cableAmps}});
            }
            const double phaseFactor = (g.voltageV >= 380.0) ? std::sqrt(3.0) : 1.0;
            const double currentA = (g.powerKw * 1000.0) / (phaseFactor * g.voltageV * p.cosPhi);
            if (breakerAmps > 0 && currentA > static_cast<double>(breakerAmps) * 2.5) {
                addError(6, QStringLiteral("group_severe_overload"), g.id,
                         QStringLiteral("Группа '%1' щита '%2': расчётный ток %3 А критически превышает автомат %4 А (>2.5x).")
                             .arg(g.id, p.id).arg(currentA, 0, 'f', 1).arg(breakerAmps));
            } else if (breakerAmps > 0 && currentA > static_cast<double>(breakerAmps) + kGeomEps) {
                addWarning(6, QStringLiteral("group_installed_current_exceeds_breaker"), g.id,
                           QStringLiteral("Группа '%1' щита '%2': установленный ток %3 А превышает номинал автомата %4 А (проверить Kc/группировку).")
                               .arg(g.id, p.id).arg(currentA, 0, 'f', 1).arg(breakerAmps));
            }
        }

        const double totalKw = p.totalInstalledPowerKw();
        const double kc = (p.demandFactor > 0.0) ? p.demandFactor : 0.70;
        const double demandKw = totalKw * kc;
        if (p.maxPowerKw > 0.0 && demandKw > p.maxPowerKw * 1.05) {
            addError(6, QStringLiteral("panel_demand_exceeds_max_power"), p.id,
                     QStringLiteral("Расчётная мощность щита '%1' (%2 кВт) превышает разрешённый предел %3 кВт.")
                         .arg(p.id).arg(demandKw, 0, 'f', 2).arg(p.maxPowerKw, 0, 'f', 2));
        }
        const double panelPhase = (p.voltageV >= 380.0) ? std::sqrt(3.0) : 1.0;
        const double panelCalcCurrentA = (demandKw * 1000.0) / (panelPhase * p.voltageV * p.cosPhi);
        const int mainAmps = parseBreakerRatingAmps(p.mainBreaker);
        const double inCableAmps = copperCableAmpacityPue(parseCableSectionMm2(p.inputCable));
        if (mainAmps > 0 && panelCalcCurrentA > static_cast<double>(mainAmps) + kGeomEps) {
            addError(6, QStringLiteral("panel_current_exceeds_main_breaker"), p.id,
                     QStringLiteral("Расчётный ток ввода щита '%1' (%2 А) превышает вводной автомат %3 А.")
                         .arg(p.id).arg(panelCalcCurrentA, 0, 'f', 1).arg(mainAmps));
        }
        if (inCableAmps > 0.0 && panelCalcCurrentA > inCableAmps + kGeomEps) {
            addError(6, QStringLiteral("panel_current_exceeds_input_cable"), p.id,
                     QStringLiteral("Расчётный ток ввода щита '%1' (%2 А) превышает допустимый ток кабеля '%3' (%4 А).")
                         .arg(p.id).arg(panelCalcCurrentA, 0, 'f', 1).arg(p.inputCable).arg(inCableAmps, 0, 'f', 1));
        }
        if (mainAmps > 0 && inCableAmps > 0.0 && static_cast<double>(mainAmps) > inCableAmps + kGeomEps) {
            addError(6, QStringLiteral("panel_main_breaker_exceeds_input_cable"), p.id,
                     QStringLiteral("Вводной автомат щита '%1' (%2 А) превышает допустимый ток вводного кабеля '%3' (%4 А).")
                         .arg(p.id).arg(mainAmps).arg(p.inputCable).arg(inCableAmps, 0, 'f', 1));
        }
    }

    if (mep.heating.present && mep.heating.designHeatLossKw > 0.0 && mep.heating.boilerKw > 0.0 &&
        mep.heating.boilerKw + kGeomEps < mep.heating.designHeatLossKw) {
        addError(6, QStringLiteral("boiler_underpowered"), QStringLiteral("mep.heating"),
                 QStringLiteral("Мощность котла (%1 кВт) меньше расчётных теплопотерь (%2 кВт).")
                     .arg(mep.heating.boilerKw, 0, 'f', 1).arg(mep.heating.designHeatLossKw, 0, 'f', 1));
    }

    AiTwinGeometryChecks::run(*this, report);

    report.summary = QJsonObject{
        {QStringLiteral("project_code"), project.code},
        {QStringLiteral("walls_resolved"), resolvedWallsByLowerId.size()},
        {QStringLiteral("openings_checked"), openings.size()},
        {QStringLiteral("shafts_checked"), shafts.size()},
        {QStringLiteral("rooms_checked"), rooms.size()},
        {QStringLiteral("declared_rooms_area_m2"), std::round(totalDeclaredRoomAreaM2() * 100.0) / 100.0},
        {QStringLiteral("total_electrical_kw"), std::round(totalElectricalPowerKw() * 100.0) / 100.0}
    };
}
