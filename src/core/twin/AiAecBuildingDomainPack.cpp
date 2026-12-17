#include "twin/AiAecBuildingDomainPack.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kGeomEps = 1e-6;
constexpr double kWallBodyEps = 1e-3;
constexpr double kMinStoreyHeightMm = 2000.0;
constexpr double kMinOpeningPierMm = 100.0;

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

double round3(double v)
{
    return std::round(v * 1000.0) / 1000.0;
}

bool readFiniteDouble(const QJsonValue &v, double &out)
{
    if (!v.isDouble()) return false;
    const double d = v.toDouble();
    if (!std::isfinite(d)) return false;
    out = d;
    return true;
}

QStringList readStringList(const QJsonArray &arr)
{
    QStringList out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        if (v.isString()) {
            const QString s = v.toString().trimmed();
            if (!s.isEmpty()) out.append(s);
        }
    }
    return out;
}

void appendUniqueStr(QStringList &list, const QString &val)
{
    if (!val.isEmpty() && !list.contains(val)) {
        list.append(val);
    }
}

QString formatCoord(double v)
{
    if (std::abs(v - std::round(v)) < 1e-6) {
        return QString::number(static_cast<qint64>(std::llround(v)));
    }
    return QString::number(v, 'f', 1);
}

bool isWetRoom(const AiAecRoom &room, const QString &boilerRoomId)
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
        if (n.contains(kw)) return true;
    }
    return false;
}

double rectIntersectionAreaMm2(const AiAecRectMm &a, const AiAecRectMm &b)
{
    const double ix = std::min(a.maxX, b.maxX) - std::max(a.minX, b.minX);
    const double iy = std::min(a.maxY, b.maxY) - std::max(a.minY, b.minY);
    if (ix <= 0.0 || iy <= 0.0) return 0.0;
    return ix * iy;
}

bool rectContainsWithTol(const AiAecRectMm &outer, const AiAecRectMm &inner, double tolMm)
{
    return inner.minX >= outer.minX - tolMm &&
           inner.minY >= outer.minY - tolMm &&
           inner.maxX <= outer.maxX + tolMm &&
           inner.maxY <= outer.maxY + tolMm;
}

bool segmentCutsRectStrictInterior(double x1, double y1, double x2, double y2, const AiAecRectMm &rect)
{
    const double rxMin = rect.minX + kWallBodyEps;
    const double ryMin = rect.minY + kWallBodyEps;
    const double rxMax = rect.maxX - kWallBodyEps;
    const double ryMax = rect.maxY - kWallBodyEps;
    if (rxMax <= rxMin || ryMax <= ryMin) return false;

    const double dx = x2 - x1;
    const double dy = y2 - y1;
    double t0 = 0.0;
    double t1 = 1.0;

    auto clip = [&](double p, double q) -> bool {
        if (std::abs(p) <= kGeomEps) return q >= 0.0;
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

bool wallBodyCutsRectInterior(const AiAecResolvedWall &wall, const AiAecRectMm &rect)
{
    const double fx = wall.startMm.xMm;
    const double fy = wall.startMm.yMm;
    const double tx = wall.endMm.xMm;
    const double ty = wall.endMm.yMm;
    const double halfT = std::max(0.0, wall.thicknessMm) * 0.5;

    if (std::abs(fy - ty) < kWallBodyEps) {
        const AiAecRectMm body{std::min(fx, tx), fy - halfT, std::max(fx, tx), fy + halfT};
        const double ix = std::min(body.maxX, rect.maxX) - std::max(body.minX, rect.minX);
        const double iy = std::min(body.maxY, rect.maxY) - std::max(body.minY, rect.minY);
        return ix > kWallBodyEps && iy > kWallBodyEps;
    }

    if (std::abs(fx - tx) < kWallBodyEps) {
        const AiAecRectMm body{fx - halfT, std::min(fy, ty), fx + halfT, std::max(fy, ty)};
        const double ix = std::min(body.maxX, rect.maxX) - std::max(body.minX, rect.minX);
        const double iy = std::min(body.maxY, rect.maxY) - std::max(body.minY, rect.minY);
        return ix > kWallBodyEps && iy > kWallBodyEps;
    }

    return segmentCutsRectStrictInterior(fx, fy, tx, ty, rect);
}

int parseBreakerRatingAmps(const QString &breaker)
{
    const QString s = breaker.trimmed();
    if (s.isEmpty()) return 0;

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
    if (s.isEmpty()) return 0.0;

    static const QRegularExpression secRe(
        QStringLiteral("\\d+\\s*[×xXхХ\\*]\\s*(\\d+(?:[.,]\\d+)?)"));
    const QRegularExpressionMatch m = secRe.match(s);
    if (!m.hasMatch()) return 0.0;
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
        if (sectionMm2 + 1e-6 >= e.mm2) bestAmps = e.amps;
    }
    if (bestAmps > 0.0) {
        if (sectionMm2 > 95.0) return sectionMm2 * 2.3;
        return bestAmps;
    }
    return sectionMm2 * 14.0;
}

bool anchorUsesChangedDatum(const AiAecAxisAnchor &anchor,
                            const QSet<QString> &changedX,
                            const QSet<QString> &changedY)
{
    return changedX.contains(normKey(anchor.axisX)) || changedY.contains(normKey(anchor.axisY));
}

} // namespace

std::shared_ptr<IAiTwinDomainPack> aiCreateBuiltinAecBuildingDomainPack()
{
    return std::make_shared<AiAecBuildingDomainPack>();
}

QJsonObject AiAecPoint2dMm::toJson() const
{
    return QJsonObject{
        {QStringLiteral("x_mm"), xMm},
        {QStringLiteral("y_mm"), yMm}
    };
}

bool AiAecRectMm::isValid() const
{
    return std::isfinite(minX) && std::isfinite(minY) &&
           std::isfinite(maxX) && std::isfinite(maxY) &&
           (maxX > minX + kGeomEps) && (maxY > minY + kGeomEps);
}

double AiAecRectMm::widthMm() const
{
    return std::max(0.0, maxX - minX);
}

double AiAecRectMm::depthMm() const
{
    return std::max(0.0, maxY - minY);
}

double AiAecRectMm::areaM2() const
{
    return isValid() ? ((maxX - minX) * (maxY - minY) / 1000000.0) : 0.0;
}

QJsonArray AiAecRectMm::toJsonArray() const
{
    return QJsonArray{minX, minY, maxX, maxY};
}

bool AiAecRectMm::fromJsonArray(const QJsonArray &arr, AiAecRectMm &out)
{
    if (arr.size() != 4) return false;
    AiAecRectMm r;
    if (!readFiniteDouble(arr.at(0), r.minX) ||
        !readFiniteDouble(arr.at(1), r.minY) ||
        !readFiniteDouble(arr.at(2), r.maxX) ||
        !readFiniteDouble(arr.at(3), r.maxY)) {
        return false;
    }
    out = r;
    return true;
}

QJsonObject AiAecAxisAnchor::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("axis_x"), axisX},
        {QStringLiteral("axis_y"), axisY}
    };
    if (hasDx || std::abs(dxMm) > 1e-9) obj.insert(QStringLiteral("dx_mm"), dxMm);
    if (hasDy || std::abs(dyMm) > 1e-9) obj.insert(QStringLiteral("dy_mm"), dyMm);
    return obj;
}

bool AiAecAxisAnchor::fromJson(const QJsonObject &obj, AiAecAxisAnchor &out, QString *errOut)
{
    AiAecAxisAnchor a;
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
    out = a;
    return true;
}

QJsonObject AiAecWallType::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("thickness_mm"), thicknessMm},
        {QStringLiteral("load_bearing"), loadBearing},
        {QStringLiteral("material"), material},
        {QStringLiteral("layer"), layer}
    };
}

bool AiAecWallType::fromJson(const QJsonObject &obj, AiAecWallType &out, QString *errOut)
{
    AiAecWallType wt;
    wt.id = obj.value(QStringLiteral("id")).toString().trimmed();
    if (!readFiniteDouble(obj.value(QStringLiteral("thickness_mm")), wt.thicknessMm)) {
        if (errOut) *errOut = QStringLiteral("Тип стены '%1' должен содержать числовое 'thickness_mm'.").arg(wt.id);
        return false;
    }
    wt.loadBearing = obj.value(QStringLiteral("load_bearing")).toBool(false);
    wt.material = obj.value(QStringLiteral("material")).toString().trimmed();
    wt.layer = obj.value(QStringLiteral("layer")).toString().trimmed();
    out = wt;
    return true;
}

QJsonObject AiAecWall::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("level"), level},
        {QStringLiteral("type"), type},
        {QStringLiteral("from"), from.toJson()},
        {QStringLiteral("to"), to.toJson()}
    };
    if (!heightToLevel.isEmpty()) obj.insert(QStringLiteral("height_to_level"), heightToLevel);
    return obj;
}

bool AiAecWall::fromJson(const QJsonObject &obj, AiAecWall &out, QString *errOut)
{
    AiAecWall w;
    w.id = obj.value(QStringLiteral("id")).toString().trimmed();
    w.level = obj.value(QStringLiteral("level")).toString().trimmed();
    w.type = obj.value(QStringLiteral("type")).toString().trimmed();
    w.heightToLevel = obj.value(QStringLiteral("height_to_level")).toString().trimmed();
    if (!obj.value(QStringLiteral("from")).isObject() || !obj.value(QStringLiteral("to")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Стена '%1' должна содержать объекты 'from' и 'to'.").arg(w.id);
        return false;
    }
    if (!AiAecAxisAnchor::fromJson(obj.value(QStringLiteral("from")).toObject(), w.from, errOut)) return false;
    if (!AiAecAxisAnchor::fromJson(obj.value(QStringLiteral("to")).toObject(), w.to, errOut)) return false;
    out = w;
    return true;
}

QJsonObject AiAecResolvedWall::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("level"), level},
        {QStringLiteral("type"), type},
        {QStringLiteral("thickness_mm"), thicknessMm},
        {QStringLiteral("load_bearing"), loadBearing},
        {QStringLiteral("start_mm"), startMm.toJson()},
        {QStringLiteral("end_mm"), endMm.toJson()},
        {QStringLiteral("length_mm"), round3(lengthMm)}
    };
}

QJsonObject AiAecOpening::toJson() const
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
    if (!swing.isEmpty()) obj.insert(QStringLiteral("swing"), swing);
    return obj;
}

bool AiAecOpening::fromJson(const QJsonObject &obj, AiAecOpening &out, QString *errOut)
{
    AiAecOpening o;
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
    if (obj.contains(QStringLiteral("sill_mm")) &&
        !readFiniteDouble(obj.value(QStringLiteral("sill_mm")), o.sillMm)) {
        if (errOut) *errOut = QStringLiteral("Проём '%1' содержит некорректное 'sill_mm'.").arg(o.id);
        return false;
    }
    out = o;
    return true;
}

QJsonObject AiAecShaft::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("levels"), QJsonArray::fromStringList(levels)},
        {QStringLiteral("anchor"), anchor.toJson()},
        {QStringLiteral("width_mm"), widthMm},
        {QStringLiteral("depth_mm"), depthMm}
    };
    if (!meta.isEmpty()) obj.insert(QStringLiteral("meta"), meta);
    return obj;
}

bool AiAecShaft::fromJson(const QJsonObject &obj, AiAecShaft &out, QString *errOut)
{
    AiAecShaft s;
    s.id = obj.value(QStringLiteral("id")).toString().trimmed();
    s.kind = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
    s.levels = readStringList(obj.value(QStringLiteral("levels")).toArray());
    if (!obj.value(QStringLiteral("anchor")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Шахта '%1' должна содержать объект 'anchor'.").arg(s.id);
        return false;
    }
    if (!AiAecAxisAnchor::fromJson(obj.value(QStringLiteral("anchor")).toObject(), s.anchor, errOut)) return false;
    if (!readFiniteDouble(obj.value(QStringLiteral("width_mm")), s.widthMm) ||
        !readFiniteDouble(obj.value(QStringLiteral("depth_mm")), s.depthMm)) {
        if (errOut) *errOut = QStringLiteral("Шахта '%1' должна содержать числовые 'width_mm' и 'depth_mm'.").arg(s.id);
        return false;
    }
    if (obj.value(QStringLiteral("meta")).isObject()) s.meta = obj.value(QStringLiteral("meta")).toObject();
    out = s;
    return true;
}

QJsonObject AiAecRoomBoundsAxes::toJson() const
{
    if (!valid) return {};
    return QJsonObject{
        {QStringLiteral("from"), minAnchor.toJson()},
        {QStringLiteral("to"), maxAnchor.toJson()}
    };
}

bool AiAecRoomBoundsAxes::fromJson(const QJsonObject &obj, AiAecRoomBoundsAxes &out, QString *errOut)
{
    const QJsonValue vFrom = obj.contains(QStringLiteral("from"))
        ? obj.value(QStringLiteral("from"))
        : obj.value(QStringLiteral("min"));
    const QJsonValue vTo = obj.contains(QStringLiteral("to"))
        ? obj.value(QStringLiteral("to"))
        : obj.value(QStringLiteral("max"));
    if (!vFrom.isObject() || !vTo.isObject()) {
        if (errOut) *errOut = QStringLiteral("Привязка помещения по осям должна содержать 'from'/'to' или 'min'/'max'.");
        return false;
    }
    AiAecRoomBoundsAxes b;
    if (!AiAecAxisAnchor::fromJson(vFrom.toObject(), b.minAnchor, errOut)) return false;
    if (!AiAecAxisAnchor::fromJson(vTo.toObject(), b.maxAnchor, errOut)) return false;
    b.valid = true;
    out = b;
    return true;
}

QJsonObject AiAecRoom::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("number"), number},
        {QStringLiteral("name"), name},
        {QStringLiteral("level"), level},
        {QStringLiteral("area_m2"), areaM2}
    };
    if (hasBoundsMm) obj.insert(QStringLiteral("bounds_mm"), boundsMm.toJsonArray());
    if (boundsAxes.valid) obj.insert(QStringLiteral("bounds_axes"), boundsAxes.toJson());
    if (!wallIds.isEmpty()) obj.insert(QStringLiteral("wall_ids"), QJsonArray::fromStringList(wallIds));
    return obj;
}

bool AiAecRoom::fromJson(const QJsonObject &obj, AiAecRoom &out, QString *errOut)
{
    AiAecRoom r;
    r.id = obj.value(QStringLiteral("id")).toString().trimmed();
    r.number = obj.value(QStringLiteral("number")).toString().trimmed();
    r.name = obj.value(QStringLiteral("name")).toString().trimmed();
    r.level = obj.value(QStringLiteral("level")).toString().trimmed();
    if (!readFiniteDouble(obj.value(QStringLiteral("area_m2")), r.areaM2)) {
        if (errOut) *errOut = QStringLiteral("Помещение '%1' должно содержать числовое 'area_m2'.").arg(r.id);
        return false;
    }
    if (obj.value(QStringLiteral("bounds_mm")).isArray()) {
        if (!AiAecRectMm::fromJsonArray(obj.value(QStringLiteral("bounds_mm")).toArray(), r.boundsMm)) {
            if (errOut) *errOut = QStringLiteral("Помещение '%1' содержит некорректный массив 'bounds_mm'.").arg(r.id);
            return false;
        }
        r.hasBoundsMm = true;
    }
    if (obj.value(QStringLiteral("bounds_axes")).isObject()) {
        if (!AiAecRoomBoundsAxes::fromJson(obj.value(QStringLiteral("bounds_axes")).toObject(), r.boundsAxes, errOut)) {
            return false;
        }
    }
    if (obj.contains(QStringLiteral("bounds_axes_or_mm"))) {
        const QJsonValue v = obj.value(QStringLiteral("bounds_axes_or_mm"));
        if (v.isArray()) {
            if (!AiAecRectMm::fromJsonArray(v.toArray(), r.boundsMm)) {
                if (errOut) *errOut = QStringLiteral("Помещение '%1' содержит некорректный 'bounds_axes_or_mm'.").arg(r.id);
                return false;
            }
            r.hasBoundsMm = true;
        } else if (v.isObject()) {
            if (!AiAecRoomBoundsAxes::fromJson(v.toObject(), r.boundsAxes, errOut)) return false;
        }
    }
    if (obj.value(QStringLiteral("wall_ids")).isArray()) {
        r.wallIds = readStringList(obj.value(QStringLiteral("wall_ids")).toArray());
    }
    out = r;
    return true;
}

QJsonObject AiAecRoof::toJson() const
{
    if (!present) return {};
    return QJsonObject{
        {QStringLiteral("type"), type},
        {QStringLiteral("base_level"), baseLevel},
        {QStringLiteral("ridge_elevation_mm"), ridgeElevationMm},
        {QStringLiteral("slope_deg"), slopeDeg},
        {QStringLiteral("overhang_mm"), overhangMm},
        {QStringLiteral("ridge_axis"), ridgeAxis}
    };
}

bool AiAecRoof::fromJson(const QJsonObject &obj, AiAecRoof &out, QString *errOut)
{
    if (obj.isEmpty()) {
        out = AiAecRoof{};
        return true;
    }
    AiAecRoof r;
    r.present = true;
    r.type = obj.value(QStringLiteral("type")).toString().trimmed().toLower();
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
    out = r;
    return true;
}

QJsonObject AiAecElectricalGroup::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), name},
        {QStringLiteral("power_kw"), powerKw},
        {QStringLiteral("voltage_v"), voltageV},
        {QStringLiteral("breaker"), breaker},
        {QStringLiteral("cable"), cable}
    };
}

bool AiAecElectricalGroup::fromJson(const QJsonObject &obj, AiAecElectricalGroup &out, QString *errOut)
{
    AiAecElectricalGroup g;
    g.id = obj.value(QStringLiteral("id")).toString().trimmed();
    g.name = obj.value(QStringLiteral("name")).toString().trimmed();
    g.breaker = obj.value(QStringLiteral("breaker")).toString().trimmed();
    g.cable = obj.value(QStringLiteral("cable")).toString().trimmed();
    if (!readFiniteDouble(obj.value(QStringLiteral("power_kw")), g.powerKw)) {
        if (errOut) *errOut = QStringLiteral("Группа ЭОМ '%1' должна содержать числовое 'power_kw'.").arg(g.id);
        return false;
    }
    if (obj.contains(QStringLiteral("voltage_v")) &&
        !readFiniteDouble(obj.value(QStringLiteral("voltage_v")), g.voltageV)) {
        if (errOut) *errOut = QStringLiteral("Группа ЭОМ '%1' содержит некорректное 'voltage_v'.").arg(g.id);
        return false;
    }
    out = g;
    return true;
}

double AiAecElectricalPanel::totalInstalledPowerKw() const
{
    double sum = 0.0;
    for (const AiAecElectricalGroup &g : groups) sum += g.powerKw;
    return sum;
}

QJsonObject AiAecElectricalPanel::toJson() const
{
    QJsonArray gArr;
    for (const AiAecElectricalGroup &g : groups) gArr.append(g.toJson());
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
    return obj;
}

bool AiAecElectricalPanel::fromJson(const QJsonObject &obj, AiAecElectricalPanel &out, QString *errOut)
{
    AiAecElectricalPanel p;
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
        AiAecElectricalGroup g;
        if (!AiAecElectricalGroup::fromJson(gArr.at(i).toObject(), g, errOut)) return false;
        p.groups.append(g);
    }
    out = p;
    return true;
}

QJsonObject AiAecHeatingSpec::toJson() const
{
    if (!present) return {};
    return QJsonObject{
        {QStringLiteral("design_heat_loss_kw"), designHeatLossKw},
        {QStringLiteral("boiler_kw"), boilerKw},
        {QStringLiteral("boiler_room_id"), boilerRoomId},
        {QStringLiteral("radiators_count"), radiatorsCount}
    };
}

bool AiAecHeatingSpec::fromJson(const QJsonObject &obj, AiAecHeatingSpec &out, QString *errOut)
{
    if (obj.isEmpty()) {
        out = AiAecHeatingSpec{};
        return true;
    }
    AiAecHeatingSpec h;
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
    h.radiatorsCount = obj.value(QStringLiteral("radiators_count")).toInt(0);
    out = h;
    return true;
}

double AiAecMep::totalElectricalPowerKw() const
{
    double sum = 0.0;
    for (const AiAecElectricalPanel &p : electricalPanels) sum += p.totalInstalledPowerKw();
    return sum;
}

QJsonObject AiAecMep::toJson() const
{
    if (!present) return {};
    QJsonArray pArr;
    for (const AiAecElectricalPanel &p : electricalPanels) pArr.append(p.toJson());
    QJsonObject obj{{QStringLiteral("electrical_panels"), pArr}};
    if (heating.present) obj.insert(QStringLiteral("heating"), heating.toJson());
    return obj;
}

bool AiAecMep::fromJson(const QJsonObject &obj, AiAecMep &out, QString *errOut)
{
    if (obj.isEmpty()) {
        out = AiAecMep{};
        return true;
    }
    AiAecMep m;
    m.present = true;
    const QJsonArray pArr = obj.value(QStringLiteral("electrical_panels")).toArray();
    for (int i = 0; i < pArr.size(); ++i) {
        if (!pArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент mep.electrical_panels[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiAecElectricalPanel p;
        if (!AiAecElectricalPanel::fromJson(pArr.at(i).toObject(), p, errOut)) return false;
        m.electricalPanels.append(p);
    }
    if (obj.contains(QStringLiteral("heating"))) {
        if (!obj.value(QStringLiteral("heating")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'mep.heating' должно быть объектом.");
            return false;
        }
        if (!AiAecHeatingSpec::fromJson(obj.value(QStringLiteral("heating")).toObject(), m.heating, errOut)) {
            return false;
        }
    }
    out = m;
    return true;
}

bool AiAecBuildingModel::fromTwin(const AiProjectTwin &twin, AiAecBuildingModel &out, QString *errOut)
{
    AiAecBuildingModel model;
    const QJsonObject &dd = twin.domainData;

    if (twin.project.metrics.contains(QStringLiteral("total_area_m2")) &&
        !twin.project.metrics.value(QStringLiteral("total_area_m2")).isNull()) {
        double area = 0.0;
        if (!readFiniteDouble(twin.project.metrics.value(QStringLiteral("total_area_m2")), area)) {
            if (errOut) *errOut = QStringLiteral("Метрика 'project.metrics.total_area_m2' должна быть числом.");
            return false;
        }
        model.hasTotalAreaM2 = true;
        model.totalAreaM2 = area;
    }

    auto checkArr = [&](const char *key, QJsonArray &arrOut) -> bool {
        const QString k = QLatin1String(key);
        if (!dd.contains(k)) return true;
        if (!dd.value(k).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'domain_data.%1' должно быть массивом.").arg(k);
            return false;
        }
        arrOut = dd.value(k).toArray();
        return true;
    };

    QJsonArray wtArr, wArr, oArr, sArr, rArr;
    if (!checkArr("wall_types", wtArr) || !checkArr("walls", wArr) ||
        !checkArr("openings", oArr) || !checkArr("shafts", sArr) || !checkArr("rooms", rArr)) {
        return false;
    }

    for (int i = 0; i < wtArr.size(); ++i) {
        if (!wtArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент domain_data.wall_types[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiAecWallType wt;
        if (!AiAecWallType::fromJson(wtArr.at(i).toObject(), wt, errOut)) return false;
        model.wallTypes.append(wt);
    }
    for (int i = 0; i < wArr.size(); ++i) {
        if (!wArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент domain_data.walls[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiAecWall w;
        if (!AiAecWall::fromJson(wArr.at(i).toObject(), w, errOut)) return false;
        model.walls.append(w);
    }
    for (int i = 0; i < oArr.size(); ++i) {
        if (!oArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент domain_data.openings[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiAecOpening o;
        if (!AiAecOpening::fromJson(oArr.at(i).toObject(), o, errOut)) return false;
        model.openings.append(o);
    }
    for (int i = 0; i < sArr.size(); ++i) {
        if (!sArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент domain_data.shafts[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiAecShaft s;
        if (!AiAecShaft::fromJson(sArr.at(i).toObject(), s, errOut)) return false;
        model.shafts.append(s);
    }
    for (int i = 0; i < rArr.size(); ++i) {
        if (!rArr.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент domain_data.rooms[%1] должен быть объектом.").arg(i);
            return false;
        }
        AiAecRoom r;
        if (!AiAecRoom::fromJson(rArr.at(i).toObject(), r, errOut)) return false;
        model.rooms.append(r);
    }

    if (dd.contains(QStringLiteral("roof"))) {
        if (!dd.value(QStringLiteral("roof")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'domain_data.roof' должно быть объектом.");
            return false;
        }
        if (!AiAecRoof::fromJson(dd.value(QStringLiteral("roof")).toObject(), model.roof, errOut)) return false;
    }
    if (dd.contains(QStringLiteral("mep"))) {
        if (!dd.value(QStringLiteral("mep")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'domain_data.mep' должно быть объектом.");
            return false;
        }
        if (!AiAecMep::fromJson(dd.value(QStringLiteral("mep")).toObject(), model.mep, errOut)) return false;
    }

    out = model;
    return true;
}

QJsonObject AiAecBuildingModel::toDomainDataJson() const
{
    QJsonArray wtArr, wArr, oArr, sArr, rArr;
    for (const AiAecWallType &wt : wallTypes) wtArr.append(wt.toJson());
    for (const AiAecWall &w : walls) wArr.append(w.toJson());
    for (const AiAecOpening &o : openings) oArr.append(o.toJson());
    for (const AiAecShaft &s : shafts) sArr.append(s.toJson());
    for (const AiAecRoom &r : rooms) rArr.append(r.toJson());

    QJsonObject obj{
        {QStringLiteral("wall_types"), wtArr},
        {QStringLiteral("walls"), wArr},
        {QStringLiteral("openings"), oArr},
        {QStringLiteral("rooms"), rArr}
    };
    if (!sArr.isEmpty()) obj.insert(QStringLiteral("shafts"), sArr);
    if (roof.present) obj.insert(QStringLiteral("roof"), roof.toJson());
    if (mep.present) obj.insert(QStringLiteral("mep"), mep.toJson());
    return obj;
}

const AiAecWallType *AiAecBuildingModel::findWallType(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiAecWallType &wt : wallTypes) if (wt.id == q) return &wt;
    for (const AiAecWallType &wt : wallTypes) if (wt.id.compare(q, Qt::CaseInsensitive) == 0) return &wt;
    return nullptr;
}

const AiAecWall *AiAecBuildingModel::findWall(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiAecWall &w : walls) if (w.id == q) return &w;
    for (const AiAecWall &w : walls) if (w.id.compare(q, Qt::CaseInsensitive) == 0) return &w;
    return nullptr;
}

const AiAecOpening *AiAecBuildingModel::findOpening(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiAecOpening &o : openings) if (o.id == q) return &o;
    for (const AiAecOpening &o : openings) if (o.id.compare(q, Qt::CaseInsensitive) == 0) return &o;
    return nullptr;
}

const AiAecShaft *AiAecBuildingModel::findShaft(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiAecShaft &s : shafts) if (s.id == q) return &s;
    for (const AiAecShaft &s : shafts) if (s.id.compare(q, Qt::CaseInsensitive) == 0) return &s;
    return nullptr;
}

const AiAecRoom *AiAecBuildingModel::findRoom(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiAecRoom &r : rooms) if (r.id == q) return &r;
    for (const AiAecRoom &r : rooms) if (r.id.compare(q, Qt::CaseInsensitive) == 0) return &r;
    return nullptr;
}

const AiAecElectricalPanel *AiAecBuildingModel::findPanel(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiAecElectricalPanel &p : mep.electricalPanels) if (p.id == q) return &p;
    for (const AiAecElectricalPanel &p : mep.electricalPanels) if (p.id.compare(q, Qt::CaseInsensitive) == 0) return &p;
    return nullptr;
}

bool AiAecBuildingModel::resolveAnchor(const AiTwinDatums &datums,
                                       const AiAecAxisAnchor &anchor,
                                       AiAecPoint2dMm &out,
                                       QString *errOut)
{
    return datums.resolveXY(anchor.axisX, anchor.axisY, anchor.dxMm, anchor.dyMm, out.xMm, out.yMm, errOut);
}

bool AiAecBuildingModel::resolveWall(const AiTwinDatums &datums,
                                     const AiAecWall &wall,
                                     AiAecResolvedWall &out,
                                     QString *errOut) const
{
    AiAecPoint2dMm p1, p2;
    if (!resolveAnchor(datums, wall.from, p1, errOut)) return false;
    if (!resolveAnchor(datums, wall.to, p2, errOut)) return false;
    const AiAecWallType *wt = findWallType(wall.type);
    if (!wt) {
        if (errOut) *errOut = QStringLiteral("Не найден тип стены '%1'.").arg(wall.type);
        return false;
    }
    AiAecResolvedWall rw;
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

bool AiAecBuildingModel::resolveShaftBounds(const AiTwinDatums &datums,
                                            const AiAecShaft &shaft,
                                            AiAecRectMm &out,
                                            QString *errOut) const
{
    AiAecPoint2dMm p;
    if (!resolveAnchor(datums, shaft.anchor, p, errOut)) return false;
    out = AiAecRectMm{p.xMm, p.yMm, p.xMm + shaft.widthMm, p.yMm + shaft.depthMm};
    return true;
}

bool AiAecBuildingModel::resolveRoomBounds(const AiTwinDatums &datums,
                                           const AiAecRoom &room,
                                           AiAecRectMm &out,
                                           QString *errOut) const
{
    if (room.boundsAxes.valid) {
        AiAecPoint2dMm p1, p2;
        if (!resolveAnchor(datums, room.boundsAxes.minAnchor, p1, errOut)) return false;
        if (!resolveAnchor(datums, room.boundsAxes.maxAnchor, p2, errOut)) return false;
        out = AiAecRectMm{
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
    if (errOut) *errOut = QStringLiteral("У помещения '%1' не заданы границы.").arg(room.id);
    return false;
}

double AiAecBuildingModel::totalDeclaredRoomAreaM2() const
{
    double sum = 0.0;
    for (const AiAecRoom &r : rooms) sum += r.areaM2;
    return sum;
}

double AiAecBuildingModel::totalComputedRoomAreaM2(const AiTwinDatums &datums) const
{
    double sum = 0.0;
    for (const AiAecRoom &r : rooms) {
        AiAecRectMm rect;
        if (resolveRoomBounds(datums, r, rect) && rect.isValid()) sum += rect.areaM2();
    }
    return sum;
}

double AiAecBuildingModel::totalElectricalPowerKw() const
{
    return mep.totalElectricalPowerKw();
}

QString AiAecBuildingDomainPack::domainId() const
{
    return QString::fromLatin1(kDomainId);
}

bool AiAecBuildingDomainPack::validate(const AiProjectTwin &twin,
                                       QStringList &errorsOut,
                                       QStringList &warningsOut) const
{
    QList<AiTwinValidationIssue> errs, warns;
    validateStructured(twin, errs, warns);
    for (const AiTwinValidationIssue &e : errs) errorsOut.append(e.message);
    for (const AiTwinValidationIssue &w : warns) warningsOut.append(w.message);
    return errs.isEmpty();
}

void AiAecBuildingDomainPack::validateStructured(const AiProjectTwin &twin,
                                                 QList<AiTwinValidationIssue> &errorsOut,
                                                 QList<AiTwinValidationIssue> &warningsOut) const
{
    auto addError = [&](int rule, const QString &code, const QString &elementId,
                        const QString &message, const QJsonObject &details = {}) {
        errorsOut.append(AiTwinValidationIssue{
            QStringLiteral("error"), rule, code, elementId, message, details
        });
    };
    auto addWarning = [&](int rule, const QString &code, const QString &elementId,
                          const QString &message, const QJsonObject &details = {}) {
        warningsOut.append(AiTwinValidationIssue{
            QStringLiteral("warning"), rule, code, elementId, message, details
        });
    };

    AiAecBuildingModel model;
    QString parseErr;
    if (!AiAecBuildingModel::fromTwin(twin, model, &parseErr)) {
        addError(5, QStringLiteral("invalid_aec_domain_data"), QStringLiteral("domain_data"), parseErr);
        return;
    }

    // -------------------------------------------------------------------------
    // Rule 5: AEC ID uniqueness, axis/level structure, and reference integrity
    // -------------------------------------------------------------------------
    QHash<QString, QString> seenAecIds;
    for (const AiDatumAxis &a : twin.datums.x) seenAecIds.insert(normKey(a.id), QStringLiteral("datums.x"));
    for (const AiDatumAxis &a : twin.datums.y) seenAecIds.insert(normKey(a.id), QStringLiteral("datums.y"));
    for (const AiDatumAxis &a : twin.datums.z) seenAecIds.insert(normKey(a.id), QStringLiteral("datums.z"));
    for (const AiTwinNode &n : twin.nodes) seenAecIds.insert(normKey(n.id), QStringLiteral("nodes"));
    for (const AiTwinConstraint &c : twin.constraints) seenAecIds.insert(normKey(c.id), QStringLiteral("constraints"));

    auto registerAecId = [&](const QString &category, const QString &rawId) {
        const QString trimmed = rawId.trimmed();
        if (trimmed.isEmpty()) {
            addError(5, QStringLiteral("empty_id"), category,
                     QStringLiteral("Элемент '%1' имеет пустой идентификатор.").arg(category));
            return;
        }
        const QString k = normKey(trimmed);
        if (seenAecIds.contains(k)) {
            addError(5, QStringLiteral("duplicate_id"), trimmed,
                     QStringLiteral("Дублирующийся идентификатор '%1' (без учёта регистра): '%2' и '%3'.")
                         .arg(trimmed, seenAecIds.value(k), category));
        } else {
            seenAecIds.insert(k, category);
        }
    };

    for (const AiAecWallType &wt : model.wallTypes) registerAecId(QStringLiteral("wall_types"), wt.id);
    for (const AiAecWall &w : model.walls) registerAecId(QStringLiteral("walls"), w.id);
    for (const AiAecOpening &o : model.openings) registerAecId(QStringLiteral("openings"), o.id);
    for (const AiAecShaft &s : model.shafts) registerAecId(QStringLiteral("shafts"), s.id);
    for (const AiAecRoom &r : model.rooms) registerAecId(QStringLiteral("rooms"), r.id);
    for (const AiAecElectricalPanel &p : model.mep.electricalPanels) {
        registerAecId(QStringLiteral("mep.electrical_panels"), p.id);
        QSet<QString> groupIds;
        for (const AiAecElectricalGroup &g : p.groups) {
            const QString gk = normKey(g.id);
            if (gk.isEmpty()) {
                addError(5, QStringLiteral("empty_id"), p.id,
                         QStringLiteral("Группа щита '%1' имеет пустой ID.").arg(p.id));
            } else if (groupIds.contains(gk)) {
                addError(5, QStringLiteral("duplicate_id"), g.id,
                         QStringLiteral("Дублирующийся ID группы '%1' внутри щита '%2'.").arg(g.id, p.id));
            } else {
                groupIds.insert(gk);
            }
        }
    }

    if (twin.datums.x.size() < 2) {
        addError(5, QStringLiteral("insufficient_grid_axes"), QStringLiteral("datums.x"),
                 QStringLiteral("Сетка datums.x должна содержать минимум 2 оси."));
    }
    if (twin.datums.y.size() < 2) {
        addError(5, QStringLiteral("insufficient_grid_axes"), QStringLiteral("datums.y"),
                 QStringLiteral("Сетка datums.y должна содержать минимум 2 оси."));
    }
    if (twin.datums.z.isEmpty()) {
        addError(5, QStringLiteral("missing_levels"), QStringLiteral("datums.z"),
                 QStringLiteral("Список уровней 'datums.z' не должен быть пустым для строительной модели."));
    }

    QSet<QString> referencedLevels;
    for (const AiAecWall &w : model.walls) referencedLevels.insert(normKey(w.level));
    for (const AiAecRoom &r : model.rooms) referencedLevels.insert(normKey(r.level));
    for (const AiAecShaft &s : model.shafts) {
        for (const QString &sl : s.levels) referencedLevels.insert(normKey(sl));
    }

    for (int i = 0; i < twin.datums.z.size(); ++i) {
        const AiDatumAxis &lvl = twin.datums.z[i];
        const bool isSubgradeUnoccupied = (lvl.coordMm < 0.0) && !referencedLevels.contains(normKey(lvl.id));
        if (!isSubgradeUnoccupied) {
            const double clearH = lvl.meta.value(QStringLiteral("clear_height_mm")).toDouble(0.0);
            if (clearH > 0.0 && clearH < kMinStoreyHeightMm - kGeomEps) {
                addError(5, QStringLiteral("level_clear_height_too_small"), lvl.id,
                         QStringLiteral("Высота этажа '%1' в свету (%2 мм) меньше 2000 мм.")
                             .arg(lvl.id).arg(clearH));
            }
            if (i + 1 < twin.datums.z.size()) {
                const double step = twin.datums.z[i + 1].coordMm - lvl.coordMm;
                if (step < kMinStoreyHeightMm - kGeomEps) {
                    addError(5, QStringLiteral("level_step_too_small"), lvl.id,
                             QStringLiteral("Межэтажный шаг от '%1' до '%2' (%3 мм) меньше 2000 мм.")
                                 .arg(lvl.id, twin.datums.z[i + 1].id).arg(step));
                }
            }
        }
    }

    auto checkAnchorRefs = [&](const AiAecAxisAnchor &anchor, const QString &ownerId, const QString &fieldLabel) -> bool {
        bool ok = true;
        if (!twin.datums.findX(anchor.axisX)) {
            addError(5, QStringLiteral("invalid_axis_ref"), ownerId,
                     QStringLiteral("Элемент '%1' (%2) ссылается на несуществующую ось X '%3'.")
                         .arg(ownerId, fieldLabel, anchor.axisX));
            ok = false;
        }
        if (!twin.datums.findY(anchor.axisY)) {
            addError(5, QStringLiteral("invalid_axis_ref"), ownerId,
                     QStringLiteral("Элемент '%1' (%2) ссылается на несуществующую ось Y '%3'.")
                         .arg(ownerId, fieldLabel, anchor.axisY));
            ok = false;
        }
        return ok;
    };

    QHash<QString, AiAecResolvedWall> resolvedWalls;
    for (const AiAecWall &w : model.walls) {
        if (!twin.datums.findZ(w.level)) {
            addError(5, QStringLiteral("invalid_level_ref"), w.id,
                     QStringLiteral("Стена '%1' ссылается на несуществующий уровень '%2'.").arg(w.id, w.level));
        }
        if (!w.heightToLevel.isEmpty() && !twin.datums.findZ(w.heightToLevel)) {
            addError(5, QStringLiteral("invalid_level_ref"), w.id,
                     QStringLiteral("Стена '%1' (height_to_level) ссылается на несуществующий уровень '%2'.")
                         .arg(w.id, w.heightToLevel));
        }
        const AiAecWallType *wt = model.findWallType(w.type);
        if (!wt) {
            addError(5, QStringLiteral("invalid_wall_type_ref"), w.id,
                     QStringLiteral("Стена '%1' ссылается на несуществующий тип стены '%2'.").arg(w.id, w.type));
        } else if (wt->thicknessMm <= 0.0) {
            addError(5, QStringLiteral("invalid_wall_type_thickness"), wt->id,
                     QStringLiteral("Тип стены '%1' имеет неположительную толщину %2 мм.").arg(wt->id).arg(wt->thicknessMm));
        }
        const bool fromOk = checkAnchorRefs(w.from, w.id, QStringLiteral("from"));
        const bool toOk = checkAnchorRefs(w.to, w.id, QStringLiteral("to"));
        if (wt && fromOk && toOk) {
            AiAecResolvedWall rw;
            if (model.resolveWall(twin.datums, w, rw)) {
                if (rw.lengthMm <= kWallBodyEps) {
                    addError(5, QStringLiteral("zero_length_wall"), w.id,
                             QStringLiteral("Стена '%1' имеет нулевую длину.").arg(w.id));
                } else {
                    resolvedWalls.insert(normKey(w.id), rw);
                }
            }
        }
    }

    for (const AiAecOpening &o : model.openings) {
        if (!model.findWall(o.hostWallId)) {
            addError(5, QStringLiteral("invalid_host_wall_ref"), o.id,
                     QStringLiteral("Проём '%1' ссылается на несуществующую стену '%2'.").arg(o.id, o.hostWallId));
        }
    }

    for (const AiAecShaft &s : model.shafts) {
        if (s.levels.isEmpty()) {
            addError(7, QStringLiteral("shaft_missing_levels"), s.id,
                     QStringLiteral("Шахта '%1' должна перечислять уровни в 'levels[]'.").arg(s.id));
        }
        for (const QString &lvlId : s.levels) {
            if (!twin.datums.findZ(lvlId)) {
                addError(5, QStringLiteral("invalid_level_ref"), s.id,
                         QStringLiteral("Шахта '%1' ссылается на несуществующий уровень '%2'.").arg(s.id, lvlId));
            }
        }
        checkAnchorRefs(s.anchor, s.id, QStringLiteral("anchor"));
    }

    for (const AiAecRoom &r : model.rooms) {
        if (!twin.datums.findZ(r.level)) {
            addError(5, QStringLiteral("invalid_level_ref"), r.id,
                     QStringLiteral("Помещение '%1' ссылается на несуществующий уровень '%2'.").arg(r.id, r.level));
        }
        for (const QString &wid : r.wallIds) {
            if (!model.findWall(wid)) {
                addError(5, QStringLiteral("invalid_wall_ref"), r.id,
                         QStringLiteral("Помещение '%1' ссылается на несуществующую стену '%2'.").arg(r.id, wid));
            }
        }
        if (r.boundsAxes.valid) {
            checkAnchorRefs(r.boundsAxes.minAnchor, r.id, QStringLiteral("bounds_axes.from"));
            checkAnchorRefs(r.boundsAxes.maxAnchor, r.id, QStringLiteral("bounds_axes.to"));
        }
    }

    if (model.roof.present && !model.roof.baseLevel.isEmpty() && !twin.datums.findZ(model.roof.baseLevel)) {
        addError(5, QStringLiteral("invalid_level_ref"), QStringLiteral("roof"),
                 QStringLiteral("Кровля ссылается на несуществующий базовый уровень '%1'.").arg(model.roof.baseLevel));
    }

    for (const AiAecElectricalPanel &p : model.mep.electricalPanels) {
        if (!p.level.isEmpty() && !twin.datums.findZ(p.level)) {
            addError(5, QStringLiteral("invalid_level_ref"), p.id,
                     QStringLiteral("Щит ЭОМ '%1' ссылается на несуществующий уровень '%2'.").arg(p.id, p.level));
        }
        if (!p.hostWallId.isEmpty()) {
            if (!model.findWall(p.hostWallId)) {
                addError(5, QStringLiteral("invalid_host_wall_ref"), p.id,
                         QStringLiteral("Щит ЭОМ '%1' ссылается на несуществующую стену '%2'.").arg(p.id, p.hostWallId));
            } else if (resolvedWalls.contains(normKey(p.hostWallId))) {
                const AiAecResolvedWall &rw = resolvedWalls[normKey(p.hostWallId)];
                if (p.offsetMm < -kGeomEps || p.offsetMm > rw.lengthMm + kGeomEps) {
                    addError(5, QStringLiteral("panel_out_of_wall_bounds"), p.id,
                             QStringLiteral("Щит ЭОМ '%1' (offset %2 мм) выходит за длину стены '%3' (%4 мм).")
                                 .arg(p.id).arg(p.offsetMm).arg(rw.id).arg(rw.lengthMm));
                }
            }
        }
    }

    if (model.mep.heating.present && !model.mep.heating.boilerRoomId.isEmpty() &&
        !model.findRoom(model.mep.heating.boilerRoomId)) {
        addError(5, QStringLiteral("invalid_room_ref"), QStringLiteral("mep.heating"),
                 QStringLiteral("Отопление ссылается на несуществующую котельную '%1'.").arg(model.mep.heating.boilerRoomId));
    }

    // -------------------------------------------------------------------------
    // Rule 6: Openings inside host wall & no overlaps (min 100 mm pier)
    // -------------------------------------------------------------------------
    QHash<QString, QList<AiAecOpening>> openingsByWall;
    for (const AiAecOpening &o : model.openings) {
        if (o.kind != QLatin1String("window") && o.kind != QLatin1String("door")) {
            addError(6, QStringLiteral("invalid_opening_kind"), o.id,
                     QStringLiteral("Проём '%1' имеет неизвестный тип '%2'.").arg(o.id, o.kind));
        }
        if (o.widthMm <= 0.0 || o.heightMm <= 0.0 || o.sillMm < 0.0) {
            addError(6, QStringLiteral("invalid_opening_dimensions"), o.id,
                     QStringLiteral("Проём '%1' имеет некорректные габариты (width=%2, height=%3, sill=%4).")
                         .arg(o.id).arg(o.widthMm).arg(o.heightMm).arg(o.sillMm));
        }
        const QString wk = normKey(o.hostWallId);
        if (!resolvedWalls.contains(wk)) continue;
        const AiAecResolvedWall &rw = resolvedWalls[wk];
        if (o.offsetMm <= 0.0 || o.offsetMm + o.widthMm > rw.lengthMm + kGeomEps) {
            addError(6, QStringLiteral("opening_out_of_wall_bounds"), o.id,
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
        QList<AiAecOpening> &list = it.value();
        std::sort(list.begin(), list.end(), [](const AiAecOpening &a, const AiAecOpening &b) {
            if (std::abs(a.offsetMm - b.offsetMm) > kGeomEps) return a.offsetMm < b.offsetMm;
            return a.id < b.id;
        });
        for (int i = 1; i < list.size(); ++i) {
            const AiAecOpening &prev = list[i - 1];
            const AiAecOpening &curr = list[i];
            const double prevEnd = prev.offsetMm + prev.widthMm;
            const double gap = curr.offsetMm - prevEnd;
            if (gap < -kGeomEps) {
                addError(6, QStringLiteral("opening_overlap"), curr.id,
                         QStringLiteral("Проёмы '%1' и '%2' на стене '%3' пересекаются (наложение %4 мм).")
                             .arg(prev.id, curr.id, curr.hostWallId).arg(-gap),
                         QJsonObject{{QStringLiteral("host_wall_id"), curr.hostWallId},
                                     {QStringLiteral("prev_opening_id"), prev.id},
                                     {QStringLiteral("overlap_mm"), -gap}});
            } else if (gap < kMinOpeningPierMm - kGeomEps) {
                addError(6, QStringLiteral("opening_pier_too_narrow"), curr.id,
                         QStringLiteral("Простенок между проёмами '%1' и '%2' на стене '%3' (%4 мм) меньше 100 мм.")
                             .arg(prev.id, curr.id, curr.hostWallId).arg(gap),
                         QJsonObject{{QStringLiteral("host_wall_id"), curr.hostWallId},
                                     {QStringLiteral("prev_opening_id"), prev.id},
                                     {QStringLiteral("pier_mm"), gap}});
            }
        }
    }

    // -------------------------------------------------------------------------
    // Rule 7: Through-floor shafts (stair & wet_mep)
    // -------------------------------------------------------------------------
    struct ResolvedRoomEntry {
        AiAecRoom room;
        AiAecRectMm rect;
        bool validRect = false;
        bool wet = false;
    };
    QHash<QString, QList<ResolvedRoomEntry>> roomsByLevel;
    for (const AiAecRoom &r : model.rooms) {
        ResolvedRoomEntry e;
        e.room = r;
        e.validRect = model.resolveRoomBounds(twin.datums, r, e.rect) && e.rect.isValid();
        e.wet = isWetRoom(r, model.mep.heating.boilerRoomId);
        roomsByLevel[normKey(r.level)].append(e);
    }

    AiAecRectMm gridEnvelope{};
    bool hasGridEnv = false;
    if (twin.datums.x.size() >= 2 && twin.datums.y.size() >= 2) {
        gridEnvelope = AiAecRectMm{
            twin.datums.x.first().coordMm,
            twin.datums.y.first().coordMm,
            twin.datums.x.last().coordMm,
            twin.datums.y.last().coordMm
        };
        hasGridEnv = gridEnvelope.isValid();
    }

    for (const AiAecShaft &s : model.shafts) {
        if (s.widthMm <= 0.0 || s.depthMm <= 0.0) {
            addError(7, QStringLiteral("invalid_shaft_dimensions"), s.id,
                     QStringLiteral("Шахта '%1' должна иметь положительные width_mm и depth_mm.").arg(s.id));
            continue;
        }
        AiAecRectMm shaftRect;
        if (!model.resolveShaftBounds(twin.datums, s, shaftRect) || !shaftRect.isValid()) continue;

        if (hasGridEnv && !rectContainsWithTol(gridEnvelope, shaftRect, 1.0)) {
            addError(7, QStringLiteral("shaft_outside_building_bounds"), s.id,
                     QStringLiteral("Шахта '%1' выходит за габариты сетки здания.").arg(s.id));
        }

        for (const QString &lvlId : s.levels) {
            if (!twin.datums.findZ(lvlId)) continue;
            const QString lk = normKey(lvlId);

            for (const AiAecWall &w : model.walls) {
                if (normKey(w.level) != lk) continue;
                const QString wk = normKey(w.id);
                if (!resolvedWalls.contains(wk)) continue;
                const AiAecResolvedWall &rw = resolvedWalls[wk];
                if (!rw.loadBearing) continue;

                if (wallBodyCutsRectInterior(rw, shaftRect)) {
                    addError(7, QStringLiteral("shaft_cut_by_load_bearing_wall"), s.id,
                             QStringLiteral("Несущая стена '%1' на уровне '%2' перерезает шахту '%3'.")
                                 .arg(rw.id, lvlId, s.id),
                             QJsonObject{{QStringLiteral("wall_id"), rw.id},
                                         {QStringLiteral("level"), lvlId},
                                         {QStringLiteral("shaft_bounds_mm"), shaftRect.toJsonArray()}});
                }
            }

            if (s.kind == QLatin1String("wet_mep")) {
                const QList<ResolvedRoomEntry> levelRooms = roomsByLevel.value(lk);
                QList<ResolvedRoomEntry> wetRooms, dryRooms;
                for (const ResolvedRoomEntry &re : levelRooms) {
                    if (!re.validRect) continue;
                    if (re.wet) wetRooms.append(re);
                    else dryRooms.append(re);
                }

                if (!levelRooms.isEmpty() && wetRooms.isEmpty()) {
                    addError(7, QStringLiteral("wet_shaft_no_wet_room_on_level"), s.id,
                             QStringLiteral("Мокрая шахта '%1' привязана к уровню '%2', где нет мокрых помещений.")
                                 .arg(s.id, lvlId));
                } else if (!wetRooms.isEmpty()) {
                    AiAecRectMm wetEnv = wetRooms.first().rect;
                    bool insideSingleWet = false;
                    for (const ResolvedRoomEntry &wr : wetRooms) {
                        wetEnv.minX = std::min(wetEnv.minX, wr.rect.minX);
                        wetEnv.minY = std::min(wetEnv.minY, wr.rect.minY);
                        wetEnv.maxX = std::max(wetEnv.maxX, wr.rect.maxX);
                        wetEnv.maxY = std::max(wetEnv.maxY, wr.rect.maxY);
                        if (rectContainsWithTol(wr.rect, shaftRect, 1.0)) insideSingleWet = true;
                    }
                    if (!rectContainsWithTol(wetEnv, shaftRect, 1.0)) {
                        addError(7, QStringLiteral("wet_shaft_outside_wet_zone"), s.id,
                                 QStringLiteral("Мокрая шахта '%1' на уровне '%2' выходит за границы мокрых помещений.")
                                     .arg(s.id, lvlId),
                                 QJsonObject{{QStringLiteral("level"), lvlId},
                                             {QStringLiteral("shaft_bounds_mm"), shaftRect.toJsonArray()},
                                             {QStringLiteral("wet_envelope_mm"), wetEnv.toJsonArray()}});
                    } else if (!insideSingleWet) {
                        for (const ResolvedRoomEntry &dr : dryRooms) {
                            if (rectIntersectionAreaMm2(shaftRect, dr.rect) > 100.0) {
                                addError(7, QStringLiteral("wet_shaft_in_dry_room"), s.id,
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
    // Rule 8: Room area verification & MEP load / protection verification
    // -------------------------------------------------------------------------
    for (const AiAecRoom &r : model.rooms) {
        if (r.areaM2 <= 0.0) {
            addError(8, QStringLiteral("invalid_room_area"), r.id,
                     QStringLiteral("Помещение '%1' имеет неположительную площадь %2 м².").arg(r.id).arg(r.areaM2));
            continue;
        }
        if (r.hasBoundsMm || r.boundsAxes.valid) {
            AiAecRectMm rect;
            QString bErr;
            if (!model.resolveRoomBounds(twin.datums, r, rect, &bErr) || !rect.isValid()) {
                addError(8, QStringLiteral("invalid_room_geometry"), r.id,
                         bErr.isEmpty() ? QStringLiteral("Помещение '%1' имеет некорректную геометрию границ.").arg(r.id) : bErr);
                continue;
            }
            const double calcArea = rect.areaM2();
            const double relDiff = std::abs(r.areaM2 - calcArea) / std::max(calcArea, 1e-9);
            if (relDiff > 0.50) {
                addError(8, QStringLiteral("room_area_gross_mismatch"), r.id,
                         QStringLiteral("Площадь помещения '%1' (%2 м²) расходится с геометрией (%3 м²) на %4% (> 50%).")
                             .arg(r.id).arg(r.areaM2, 0, 'f', 2).arg(calcArea, 0, 'f', 2).arg(relDiff * 100.0, 0, 'f', 1));
            } else if (relDiff > 0.05) {
                addWarning(8, QStringLiteral("room_area_geometry_deviation"), r.id,
                           QStringLiteral("Заявленная площадь помещения '%1' (%2 м²) отличается от bounds (%3 м²) на %4% (> 5%).")
                               .arg(r.id).arg(r.areaM2, 0, 'f', 2).arg(calcArea, 0, 'f', 2).arg(relDiff * 100.0, 0, 'f', 1));
            }
        }
    }

    if (model.hasTotalAreaM2) {
        if (model.totalAreaM2 <= 0.0) {
            addError(8, QStringLiteral("invalid_project_total_area"), QStringLiteral("project.metrics.total_area_m2"),
                     QStringLiteral("Метрика 'project.metrics.total_area_m2' должна быть положительной."));
        } else if (!model.rooms.isEmpty()) {
            const double sumRooms = model.totalDeclaredRoomAreaM2();
            const double relTotal = std::abs(sumRooms - model.totalAreaM2) / std::max(model.totalAreaM2, 1e-9);
            if (relTotal > 0.05) {
                addError(8, QStringLiteral("project_total_area_mismatch"), QStringLiteral("project.metrics.total_area_m2"),
                         QStringLiteral("Сумма площадей помещений (%1 м²) расходится с total_area_m2 (%2 м²) на %3% (> 5%).")
                             .arg(sumRooms, 0, 'f', 2).arg(model.totalAreaM2, 0, 'f', 2).arg(relTotal * 100.0, 0, 'f', 1));
            }
        }
    }

    for (const AiAecElectricalPanel &p : model.mep.electricalPanels) {
        if (p.voltageV <= 0.0 || p.cosPhi <= 0.0 || p.cosPhi > 1.0) {
            addError(8, QStringLiteral("invalid_panel_electrical_params"), p.id,
                     QStringLiteral("Щит ЭОМ '%1' имеет некорректные параметры (voltage_v=%2, cos_phi=%3).")
                         .arg(p.id).arg(p.voltageV).arg(p.cosPhi));
            continue;
        }
        for (const AiAecElectricalGroup &g : p.groups) {
            if (g.powerKw < 0.0 || g.voltageV <= 0.0) {
                addError(8, QStringLiteral("invalid_group_electrical_params"), g.id,
                         QStringLiteral("Группа '%1' щита '%2' имеет некорректную мощность/напряжение.").arg(g.id, p.id));
                continue;
            }
            const int breakerAmps = parseBreakerRatingAmps(g.breaker);
            const double secMm2 = parseCableSectionMm2(g.cable);
            const double cableAmps = copperCableAmpacityPue(secMm2);
            if (breakerAmps > 0 && cableAmps > 0.0 && static_cast<double>(breakerAmps) > cableAmps + kGeomEps) {
                addError(8, QStringLiteral("group_breaker_exceeds_cable_ampacity"), g.id,
                         QStringLiteral("Группа '%1' щита '%2': автомат %3 А превышает допустимый ток кабеля %4 (%5 А, ПУЭ).")
                             .arg(g.id, p.id).arg(breakerAmps).arg(g.cable).arg(cableAmps, 0, 'f', 1));
            }
            const double phaseFactor = (g.voltageV >= 380.0) ? std::sqrt(3.0) : 1.0;
            const double currentA = (g.powerKw * 1000.0) / (phaseFactor * g.voltageV * p.cosPhi);
            if (breakerAmps > 0 && currentA > static_cast<double>(breakerAmps) * 2.5) {
                addError(8, QStringLiteral("group_severe_overload"), g.id,
                         QStringLiteral("Группа '%1' щита '%2': ток %3 А критически превышает автомат %4 А (>2.5x).")
                             .arg(g.id, p.id).arg(currentA, 0, 'f', 1).arg(breakerAmps));
            } else if (breakerAmps > 0 && currentA > static_cast<double>(breakerAmps) + kGeomEps) {
                addWarning(8, QStringLiteral("group_installed_current_exceeds_breaker"), g.id,
                           QStringLiteral("Группа '%1' щита '%2': установленный ток %3 А превышает номинал автомата %4 А.")
                               .arg(g.id, p.id).arg(currentA, 0, 'f', 1).arg(breakerAmps));
            }
        }

        const double totalKw = p.totalInstalledPowerKw();
        const double kc = (p.demandFactor > 0.0) ? p.demandFactor : 0.70;
        const double demandKw = totalKw * kc;
        if (p.maxPowerKw > 0.0 && demandKw > p.maxPowerKw * 1.05) {
            addError(8, QStringLiteral("panel_demand_exceeds_max_power"), p.id,
                     QStringLiteral("Расчётная мощность щита '%1' (%2 кВт) превышает разрешённую %3 кВт.")
                         .arg(p.id).arg(demandKw, 0, 'f', 2).arg(p.maxPowerKw, 0, 'f', 2));
        }
        const double panelPhase = (p.voltageV >= 380.0) ? std::sqrt(3.0) : 1.0;
        const double panelCurrentA = (demandKw * 1000.0) / (panelPhase * p.voltageV * p.cosPhi);
        const int mainAmps = parseBreakerRatingAmps(p.mainBreaker);
        const double inCableAmps = copperCableAmpacityPue(parseCableSectionMm2(p.inputCable));
        if (mainAmps > 0 && panelCurrentA > static_cast<double>(mainAmps) + kGeomEps) {
            addError(8, QStringLiteral("panel_current_exceeds_main_breaker"), p.id,
                     QStringLiteral("Расчётный ток ввода щита '%1' (%2 А) превышает вводной автомат %3 А.")
                         .arg(p.id).arg(panelCurrentA, 0, 'f', 1).arg(mainAmps));
        }
        if (inCableAmps > 0.0 && panelCurrentA > inCableAmps + kGeomEps) {
            addError(8, QStringLiteral("panel_current_exceeds_input_cable"), p.id,
                     QStringLiteral("Расчётный ток ввода щита '%1' (%2 А) превышает допустимый ток кабеля '%3' (%4 А).")
                         .arg(p.id).arg(panelCurrentA, 0, 'f', 1).arg(p.inputCable).arg(inCableAmps, 0, 'f', 1));
        }
        if (mainAmps > 0 && inCableAmps > 0.0 && static_cast<double>(mainAmps) > inCableAmps + kGeomEps) {
            addError(8, QStringLiteral("panel_main_breaker_exceeds_input_cable"), p.id,
                     QStringLiteral("Вводной автомат щита '%1' (%2 А) превышает допустимый ток вводного кабеля '%3' (%4 А).")
                         .arg(p.id).arg(mainAmps).arg(p.inputCable).arg(inCableAmps, 0, 'f', 1));
        }
    }

    if (model.mep.heating.present && model.mep.heating.designHeatLossKw > 0.0 && model.mep.heating.boilerKw > 0.0 &&
        model.mep.heating.boilerKw + kGeomEps < model.mep.heating.designHeatLossKw) {
        addError(8, QStringLiteral("boiler_underpowered"), QStringLiteral("mep.heating"),
                 QStringLiteral("Мощность котла (%1 кВт) меньше расчётных теплопотерь (%2 кВт).")
                     .arg(model.mep.heating.boilerKw, 0, 'f', 1).arg(model.mep.heating.designHeatLossKw, 0, 'f', 1));
    }
}

QSet<QString> AiAecBuildingDomainPack::collectDomainEntityIds(const AiProjectTwin &twin) const
{
    AiAecBuildingModel model;
    if (!AiAecBuildingModel::fromTwin(twin, model)) return {};
    QSet<QString> ids;
    for (const AiAecWallType &wt : model.wallTypes) if (!wt.id.isEmpty()) ids.insert(normKey(wt.id));
    for (const AiAecWall &w : model.walls) if (!w.id.isEmpty()) ids.insert(normKey(w.id));
    for (const AiAecOpening &o : model.openings) if (!o.id.isEmpty()) ids.insert(normKey(o.id));
    for (const AiAecShaft &s : model.shafts) if (!s.id.isEmpty()) ids.insert(normKey(s.id));
    for (const AiAecRoom &r : model.rooms) if (!r.id.isEmpty()) ids.insert(normKey(r.id));
    for (const AiAecElectricalPanel &p : model.mep.electricalPanels) if (!p.id.isEmpty()) ids.insert(normKey(p.id));
    return ids;
}

void AiAecBuildingDomainPack::collectDomainDiff(const AiProjectTwin &oldTwin,
                                                const AiProjectTwin &newTwin,
                                                const QSet<QString> &changedDatumX,
                                                const QSet<QString> &changedDatumY,
                                                const QSet<QString> &changedDatumZ,
                                                const QSet<QString> &changedParamKeys,
                                                QStringList &addedOut,
                                                QStringList &modifiedOut,
                                                QStringList &removedOut,
                                                QSet<QString> &changedTokensOut) const
{
    Q_UNUSED(changedParamKeys);
    AiAecBuildingModel oldModel, newModel;
    if (!AiAecBuildingModel::fromTwin(oldTwin, oldModel) ||
        !AiAecBuildingModel::fromTwin(newTwin, newModel)) {
        return;
    }

    QSet<QString> changedWallTypeKeys, changedWallKeys;
    {
        QHash<QString, AiAecWallType> oldWt, newWt;
        for (const AiAecWallType &wt : oldModel.wallTypes) oldWt.insert(normKey(wt.id), wt);
        for (const AiAecWallType &wt : newModel.wallTypes) newWt.insert(normKey(wt.id), wt);
        for (const AiAecWallType &wt : newModel.wallTypes) {
            const QString k = normKey(wt.id);
            if (!oldWt.contains(k) || oldWt[k].toJson() != wt.toJson()) {
                changedWallTypeKeys.insert(k);
                changedTokensOut.insert(QStringLiteral("wall_types"));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
        for (const AiAecWallType &wt : oldModel.wallTypes) {
            if (!newWt.contains(normKey(wt.id))) {
                changedWallTypeKeys.insert(normKey(wt.id));
                changedTokensOut.insert(QStringLiteral("wall_types"));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
    }

    {
        QHash<QString, AiAecWall> oldW, newW;
        for (const AiAecWall &w : oldModel.walls) oldW.insert(normKey(w.id), w);
        for (const AiAecWall &w : newModel.walls) newW.insert(normKey(w.id), w);
        for (const AiAecWall &nw : newModel.walls) {
            const QString k = normKey(nw.id);
            if (!oldW.contains(k)) {
                appendUniqueStr(addedOut, QStringLiteral("wall:%1").arg(nw.id));
                changedWallKeys.insert(k);
                changedTokensOut.insert(QStringLiteral("walls"));
                changedTokensOut.insert(QStringLiteral("wall:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            } else {
                const AiAecWall &ow = oldW[k];
                const bool touchedByDatum =
                    anchorUsesChangedDatum(nw.from, changedDatumX, changedDatumY) ||
                    anchorUsesChangedDatum(nw.to, changedDatumX, changedDatumY) ||
                    changedDatumZ.contains(normKey(nw.level));
                const bool touchedByType = changedWallTypeKeys.contains(normKey(nw.type));
                if (ow.toJson() != nw.toJson() || touchedByDatum || touchedByType) {
                    appendUniqueStr(modifiedOut, QStringLiteral("wall:%1").arg(nw.id));
                    changedWallKeys.insert(k);
                    changedTokensOut.insert(QStringLiteral("walls"));
                    changedTokensOut.insert(QStringLiteral("wall:%1").arg(k));
                    changedTokensOut.insert(QStringLiteral("domain_data"));
                }
            }
        }
        for (const AiAecWall &ow : oldModel.walls) {
            const QString k = normKey(ow.id);
            if (!newW.contains(k)) {
                appendUniqueStr(removedOut, QStringLiteral("wall:%1").arg(ow.id));
                changedWallKeys.insert(k);
                changedTokensOut.insert(QStringLiteral("walls"));
                changedTokensOut.insert(QStringLiteral("wall:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
    }

    {
        QHash<QString, AiAecOpening> oldO, newO;
        for (const AiAecOpening &o : oldModel.openings) oldO.insert(normKey(o.id), o);
        for (const AiAecOpening &o : newModel.openings) newO.insert(normKey(o.id), o);
        for (const AiAecOpening &no : newModel.openings) {
            const QString k = normKey(no.id);
            if (!oldO.contains(k)) {
                appendUniqueStr(addedOut, QStringLiteral("opening:%1").arg(no.id));
                changedTokensOut.insert(QStringLiteral("openings"));
                changedTokensOut.insert(QStringLiteral("opening:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            } else if (oldO[k].toJson() != no.toJson() || changedWallKeys.contains(normKey(no.hostWallId))) {
                appendUniqueStr(modifiedOut, QStringLiteral("opening:%1").arg(no.id));
                changedTokensOut.insert(QStringLiteral("openings"));
                changedTokensOut.insert(QStringLiteral("opening:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
        for (const AiAecOpening &oo : oldModel.openings) {
            const QString k = normKey(oo.id);
            if (!newO.contains(k)) {
                appendUniqueStr(removedOut, QStringLiteral("opening:%1").arg(oo.id));
                changedTokensOut.insert(QStringLiteral("openings"));
                changedTokensOut.insert(QStringLiteral("opening:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
    }

    {
        QHash<QString, AiAecShaft> oldS, newS;
        for (const AiAecShaft &s : oldModel.shafts) oldS.insert(normKey(s.id), s);
        for (const AiAecShaft &s : newModel.shafts) newS.insert(normKey(s.id), s);
        for (const AiAecShaft &ns : newModel.shafts) {
            const QString k = normKey(ns.id);
            if (!oldS.contains(k)) {
                appendUniqueStr(addedOut, QStringLiteral("shaft:%1").arg(ns.id));
                changedTokensOut.insert(QStringLiteral("shafts"));
                changedTokensOut.insert(QStringLiteral("shaft:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            } else {
                bool levelTouched = false;
                for (const QString &lvl : ns.levels) {
                    if (changedDatumZ.contains(normKey(lvl))) levelTouched = true;
                }
                if (oldS[k].toJson() != ns.toJson() ||
                    anchorUsesChangedDatum(ns.anchor, changedDatumX, changedDatumY) ||
                    levelTouched) {
                    appendUniqueStr(modifiedOut, QStringLiteral("shaft:%1").arg(ns.id));
                    changedTokensOut.insert(QStringLiteral("shafts"));
                    changedTokensOut.insert(QStringLiteral("shaft:%1").arg(k));
                    changedTokensOut.insert(QStringLiteral("domain_data"));
                }
            }
        }
        for (const AiAecShaft &os : oldModel.shafts) {
            const QString k = normKey(os.id);
            if (!newS.contains(k)) {
                appendUniqueStr(removedOut, QStringLiteral("shaft:%1").arg(os.id));
                changedTokensOut.insert(QStringLiteral("shafts"));
                changedTokensOut.insert(QStringLiteral("shaft:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
    }

    {
        QHash<QString, AiAecRoom> oldR, newR;
        for (const AiAecRoom &r : oldModel.rooms) oldR.insert(normKey(r.id), r);
        for (const AiAecRoom &r : newModel.rooms) newR.insert(normKey(r.id), r);
        for (const AiAecRoom &nr : newModel.rooms) {
            const QString k = normKey(nr.id);
            if (!oldR.contains(k)) {
                appendUniqueStr(addedOut, QStringLiteral("room:%1").arg(nr.id));
                changedTokensOut.insert(QStringLiteral("rooms"));
                changedTokensOut.insert(QStringLiteral("room:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            } else {
                const bool axisTouched = nr.boundsAxes.valid &&
                    (anchorUsesChangedDatum(nr.boundsAxes.minAnchor, changedDatumX, changedDatumY) ||
                     anchorUsesChangedDatum(nr.boundsAxes.maxAnchor, changedDatumX, changedDatumY));
                bool wallTouched = changedDatumZ.contains(normKey(nr.level));
                for (const QString &wid : nr.wallIds) {
                    if (changedWallKeys.contains(normKey(wid))) wallTouched = true;
                }
                if (oldR[k].toJson() != nr.toJson() || axisTouched || wallTouched) {
                    appendUniqueStr(modifiedOut, QStringLiteral("room:%1").arg(nr.id));
                    changedTokensOut.insert(QStringLiteral("rooms"));
                    changedTokensOut.insert(QStringLiteral("room:%1").arg(k));
                    changedTokensOut.insert(QStringLiteral("domain_data"));
                }
            }
        }
        for (const AiAecRoom &oroom : oldModel.rooms) {
            const QString k = normKey(oroom.id);
            if (!newR.contains(k)) {
                appendUniqueStr(removedOut, QStringLiteral("room:%1").arg(oroom.id));
                changedTokensOut.insert(QStringLiteral("rooms"));
                changedTokensOut.insert(QStringLiteral("room:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
    }

    if (oldModel.roof.toJson() != newModel.roof.toJson() || oldModel.roof.present != newModel.roof.present) {
        appendUniqueStr(modifiedOut, QStringLiteral("roof"));
        changedTokensOut.insert(QStringLiteral("roof"));
        changedTokensOut.insert(QStringLiteral("domain_data"));
    }

    {
        QHash<QString, AiAecElectricalPanel> oldP, newP;
        for (const AiAecElectricalPanel &p : oldModel.mep.electricalPanels) oldP.insert(normKey(p.id), p);
        for (const AiAecElectricalPanel &p : newModel.mep.electricalPanels) newP.insert(normKey(p.id), p);
        for (const AiAecElectricalPanel &np : newModel.mep.electricalPanels) {
            const QString k = normKey(np.id);
            if (!oldP.contains(k)) {
                appendUniqueStr(addedOut, QStringLiteral("panel:%1").arg(np.id));
                changedTokensOut.insert(QStringLiteral("mep"));
                changedTokensOut.insert(QStringLiteral("panel:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            } else if (oldP[k].toJson() != np.toJson() ||
                       changedDatumZ.contains(normKey(np.level)) ||
                       changedWallKeys.contains(normKey(np.hostWallId))) {
                appendUniqueStr(modifiedOut, QStringLiteral("panel:%1").arg(np.id));
                changedTokensOut.insert(QStringLiteral("mep"));
                changedTokensOut.insert(QStringLiteral("panel:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
        for (const AiAecElectricalPanel &op : oldModel.mep.electricalPanels) {
            const QString k = normKey(op.id);
            if (!newP.contains(k)) {
                appendUniqueStr(removedOut, QStringLiteral("panel:%1").arg(op.id));
                changedTokensOut.insert(QStringLiteral("mep"));
                changedTokensOut.insert(QStringLiteral("panel:%1").arg(k));
                changedTokensOut.insert(QStringLiteral("domain_data"));
            }
        }
    }

    if (oldModel.mep.heating.toJson() != newModel.mep.heating.toJson() ||
        oldModel.mep.heating.present != newModel.mep.heating.present) {
        appendUniqueStr(modifiedOut, QStringLiteral("mep:heating"));
        changedTokensOut.insert(QStringLiteral("mep"));
        changedTokensOut.insert(QStringLiteral("domain_data"));
    }
}

QJsonArray AiAecBuildingDomainPack::computeDerivedDeltas(const AiProjectTwin &oldTwin,
                                                         const AiProjectTwin &newTwin) const
{
    AiAecBuildingModel oldModel, newModel;
    if (!AiAecBuildingModel::fromTwin(oldTwin, oldModel) ||
        !AiAecBuildingModel::fromTwin(newTwin, newModel)) {
        return {};
    }

    QJsonArray deltas;
    auto pushDelta = [&](const QString &kind, const QString &id, double fromV, double toV, const QString &unit) {
        deltas.append(QJsonObject{
            {QStringLiteral("kind"), kind},
            {QStringLiteral("id"), id},
            {QStringLiteral("from"), round3(fromV)},
            {QStringLiteral("to"), round3(toV)},
            {QStringLiteral("unit"), unit}
        });
    };

    // Wall length deltas
    QHash<QString, AiAecWall> oldWallMap;
    for (const AiAecWall &w : oldModel.walls) oldWallMap.insert(normKey(w.id), w);
    for (const AiAecWall &nw : newModel.walls) {
        const QString k = normKey(nw.id);
        if (!oldWallMap.contains(k)) continue;
        AiAecResolvedWall oldRW, newRW;
        if (oldModel.resolveWall(oldTwin.datums, oldWallMap[k], oldRW) &&
            newModel.resolveWall(newTwin.datums, nw, newRW) &&
            std::abs(oldRW.lengthMm - newRW.lengthMm) > 1e-2) {
            pushDelta(QStringLiteral("wall_length"), QStringLiteral("wall:%1").arg(nw.id),
                      oldRW.lengthMm, newRW.lengthMm, QStringLiteral("mm"));
        }
    }

    // Room area deltas
    QHash<QString, AiAecRoom> oldRoomMap;
    for (const AiAecRoom &r : oldModel.rooms) oldRoomMap.insert(normKey(r.id), r);
    for (const AiAecRoom &nr : newModel.rooms) {
        const QString k = normKey(nr.id);
        if (!oldRoomMap.contains(k)) continue;
        const AiAecRoom &oroom = oldRoomMap[k];
        if (std::abs(oroom.areaM2 - nr.areaM2) > 1e-4) {
            pushDelta(QStringLiteral("room_area"), QStringLiteral("room:%1").arg(nr.id),
                      oroom.areaM2, nr.areaM2, QStringLiteral("m2"));
        } else if (nr.boundsAxes.valid) {
            AiAecRectMm oldRect, newRect;
            if (oldModel.resolveRoomBounds(oldTwin.datums, oroom, oldRect) &&
                newModel.resolveRoomBounds(newTwin.datums, nr, newRect) &&
                std::abs(oldRect.areaM2() - newRect.areaM2()) > 1e-4) {
                pushDelta(QStringLiteral("room_area"), QStringLiteral("room:%1").arg(nr.id),
                          oldRect.areaM2(), newRect.areaM2(), QStringLiteral("m2"));
            }
        }
    }

    const double oldTotalArea = oldModel.totalDeclaredRoomAreaM2();
    const double newTotalArea = newModel.totalDeclaredRoomAreaM2();
    if (std::abs(oldTotalArea - newTotalArea) > 1e-4) {
        pushDelta(QStringLiteral("total_area"), QStringLiteral("project:total_area"),
                  oldTotalArea, newTotalArea, QStringLiteral("m2"));
    }

    // Electrical panel power deltas
    QHash<QString, AiAecElectricalPanel> oldPanelMap;
    for (const AiAecElectricalPanel &p : oldModel.mep.electricalPanels) oldPanelMap.insert(normKey(p.id), p);
    for (const AiAecElectricalPanel &np : newModel.mep.electricalPanels) {
        const QString k = normKey(np.id);
        if (!oldPanelMap.contains(k)) continue;
        const double oldKw = oldPanelMap[k].totalInstalledPowerKw();
        const double newKw = np.totalInstalledPowerKw();
        if (std::abs(oldKw - newKw) > 1e-4) {
            pushDelta(QStringLiteral("panel_power"), QStringLiteral("panel:%1").arg(np.id),
                      oldKw, newKw, QStringLiteral("kW"));
        }
    }

    const double oldTotalKw = oldModel.totalElectricalPowerKw();
    const double newTotalKw = newModel.totalElectricalPowerKw();
    if (std::abs(oldTotalKw - newTotalKw) > 1e-4) {
        pushDelta(QStringLiteral("total_electrical_power"), QStringLiteral("mep:total_electrical_power"),
                  oldTotalKw, newTotalKw, QStringLiteral("kW"));
    }

    if (std::abs(oldModel.mep.heating.designHeatLossKw - newModel.mep.heating.designHeatLossKw) > 1e-4) {
        pushDelta(QStringLiteral("heating_load"), QStringLiteral("mep:heating"),
                  oldModel.mep.heating.designHeatLossKw, newModel.mep.heating.designHeatLossKw, QStringLiteral("kW"));
    }

    return deltas;
}

QString AiAecBuildingDomainPack::formatDomainDigest(const AiProjectTwin &twin) const
{
    AiAecBuildingModel model;
    if (!AiAecBuildingModel::fromTwin(twin, model)) return {};

    QStringList lines;
    lines << QStringLiteral("- АР-конструкции: типов стен=%1, стен=%2, проёмов=%3, шахт=%4, помещений=%5 (%6 м²)")
                 .arg(model.wallTypes.size())
                 .arg(model.walls.size())
                 .arg(model.openings.size())
                 .arg(model.shafts.size())
                 .arg(model.rooms.size())
                 .arg(model.totalDeclaredRoomAreaM2(), 0, 'f', 1);

    if (!model.shafts.isEmpty()) {
        QStringList shParts;
        for (const AiAecShaft &s : model.shafts) {
            AiAecRectMm r;
            if (model.resolveShaftBounds(twin.datums, s, r)) {
                shParts << QStringLiteral("%1(%2 [%3]: %4..%5 x %6..%7)")
                               .arg(s.id, s.kind, s.levels.join(QLatin1Char(',')))
                               .arg(formatCoord(r.minX), formatCoord(r.maxX),
                                    formatCoord(r.minY), formatCoord(r.maxY));
            }
        }
        if (!shParts.isEmpty()) {
            lines << QStringLiteral("- Шахты: %1").arg(shParts.join(QStringLiteral("; ")));
        }
    }

    if (!model.rooms.isEmpty()) {
        QStringList rParts;
        for (const AiAecRoom &r : model.rooms) {
            rParts << QStringLiteral("%1(%2, %3): %4 м²")
                          .arg(r.number.isEmpty() ? r.id : r.number, r.name, r.level)
                          .arg(r.areaM2, 0, 'f', 1);
        }
        lines << QStringLiteral("- Помещения: %1").arg(rParts.join(QStringLiteral("; ")));
    }

    if (model.roof.present) {
        lines << QStringLiteral("- Кровля: %1, база %2, конёк %3 мм, уклон %4°")
                     .arg(model.roof.type, model.roof.baseLevel)
                     .arg(formatCoord(model.roof.ridgeElevationMm))
                     .arg(model.roof.slopeDeg, 0, 'f', 1);
    }

    if (model.mep.present) {
        lines << QStringLiteral("- Инженерия (MEP): щитов=%1, ЭОМ Pу=%2 кВт, теплопотери=%3 кВт, котёл=%4 кВт")
                     .arg(model.mep.electricalPanels.size())
                     .arg(model.totalElectricalPowerKw(), 0, 'f', 1)
                     .arg(model.mep.heating.designHeatLossKw, 0, 'f', 1)
                     .arg(model.mep.heating.boilerKw, 0, 'f', 1);
        for (const AiAecElectricalPanel &p : model.mep.electricalPanels) {
            QStringList gParts;
            for (const AiAecElectricalGroup &g : p.groups) {
                gParts << QStringLiteral("%1=%2кВт(%3)").arg(g.id).arg(g.powerKw, 0, 'f', 1).arg(g.breaker);
            }
            lines << QStringLiteral("  - %1 (%2): %3").arg(p.id, p.name, gParts.join(QStringLiteral(", ")));
        }
    }

    return lines.join(QLatin1Char('\n'));
}

QJsonObject AiAecBuildingDomainPack::buildDomainInspectSummary(const AiProjectTwin &twin,
                                                               bool includeResolvedGeometry) const
{
    AiAecBuildingModel model;
    if (!AiAecBuildingModel::fromTwin(twin, model)) return {};

    QJsonObject obj{
        {QStringLiteral("wall_types"), static_cast<int>(model.wallTypes.size())},
        {QStringLiteral("walls"), static_cast<int>(model.walls.size())},
        {QStringLiteral("openings"), static_cast<int>(model.openings.size())},
        {QStringLiteral("shafts"), static_cast<int>(model.shafts.size())},
        {QStringLiteral("rooms"), static_cast<int>(model.rooms.size())},
        {QStringLiteral("declared_rooms_area_m2"), std::round(model.totalDeclaredRoomAreaM2() * 100.0) / 100.0},
        {QStringLiteral("computed_rooms_area_m2"), std::round(model.totalComputedRoomAreaM2(twin.datums) * 100.0) / 100.0},
        {QStringLiteral("total_electrical_kw"), std::round(model.totalElectricalPowerKw() * 100.0) / 100.0},
        {QStringLiteral("design_heat_loss_kw"), model.mep.heating.designHeatLossKw},
        {QStringLiteral("boiler_kw"), model.mep.heating.boilerKw}
    };

    if (includeResolvedGeometry) {
        QJsonArray wArr, sArr, rArr;
        for (const AiAecWall &w : model.walls) {
            AiAecResolvedWall rw;
            if (model.resolveWall(twin.datums, w, rw)) wArr.append(rw.toJson());
        }
        for (const AiAecShaft &s : model.shafts) {
            AiAecRectMm r;
            if (model.resolveShaftBounds(twin.datums, s, r)) {
                sArr.append(QJsonObject{
                    {QStringLiteral("id"), s.id},
                    {QStringLiteral("kind"), s.kind},
                    {QStringLiteral("levels"), QJsonArray::fromStringList(s.levels)},
                    {QStringLiteral("bounds_mm"), r.toJsonArray()}
                });
            }
        }
        for (const AiAecRoom &rm : model.rooms) {
            AiAecRectMm r;
            const bool ok = model.resolveRoomBounds(twin.datums, rm, r);
            rArr.append(QJsonObject{
                {QStringLiteral("id"), rm.id},
                {QStringLiteral("number"), rm.number},
                {QStringLiteral("name"), rm.name},
                {QStringLiteral("level"), rm.level},
                {QStringLiteral("declared_area_m2"), rm.areaM2},
                {QStringLiteral("computed_area_m2"), ok ? round3(r.areaM2()) : 0.0},
                {QStringLiteral("bounds_mm"), ok ? QJsonValue(r.toJsonArray()) : QJsonValue()}
            });
        }
        obj.insert(QStringLiteral("resolved_walls"), wArr);
        obj.insert(QStringLiteral("resolved_shafts"), sArr);
        obj.insert(QStringLiteral("resolved_rooms"), rArr);
    }
    return obj;
}

bool AiAecBuildingDomainPack::recognizesSemanticPrefix(const QString &semanticId) const
{
    const QString low = semanticId.trimmed().toLower();
    return low.startsWith(QLatin1String("tag:room:")) ||
           low.startsWith(QLatin1String("room:")) ||
           low.startsWith(QLatin1String("callout:stair:")) ||
           low.startsWith(QLatin1String("shaft:")) ||
           low.startsWith(QLatin1String("wall:")) ||
           low.startsWith(QLatin1String("opening:")) ||
           low.startsWith(QLatin1String("panel:"));
}

bool AiAecBuildingDomainPack::hasSemanticTarget(const AiProjectTwin &twin,
                                                const QString &semanticId) const
{
    AiAecBuildingModel model;
    if (!AiAecBuildingModel::fromTwin(twin, model)) return false;

    const QString sid = semanticId.trimmed();
    const QString low = sid.toLower();

    if (low.startsWith(QLatin1String("tag:room:")) || low.startsWith(QLatin1String("room:"))) {
        const QString target = low.startsWith(QLatin1String("tag:room:")) ? sid.mid(9).trimmed() : sid.mid(5).trimmed();
        for (const AiAecRoom &r : model.rooms) {
            if (r.id.compare(target, Qt::CaseInsensitive) == 0 ||
                r.number.compare(target, Qt::CaseInsensitive) == 0) {
                return true;
            }
        }
        return false;
    }
    if (low.startsWith(QLatin1String("callout:stair:"))) {
        const QString target = sid.mid(14).trimmed();
        if (model.findShaft(target) != nullptr) return true;
        int stairCount = 0;
        for (const AiAecShaft &s : model.shafts) if (s.kind == QLatin1String("stair")) ++stairCount;
        bool numOk = false;
        const int idx = target.toInt(&numOk);
        return numOk && idx >= 1 && idx <= stairCount;
    }
    if (low.startsWith(QLatin1String("shaft:"))) return model.findShaft(sid.mid(6)) != nullptr;
    if (low.startsWith(QLatin1String("wall:"))) return model.findWall(sid.mid(5)) != nullptr;
    if (low.startsWith(QLatin1String("opening:"))) {
        const QString target = sid.mid(8).trimmed();
        for (const AiAecOpening &o : model.openings) {
            if (o.id.compare(target, Qt::CaseInsensitive) == 0 ||
                o.mark.compare(target, Qt::CaseInsensitive) == 0) {
                return true;
            }
        }
        return false;
    }
    if (low.startsWith(QLatin1String("panel:"))) return model.findPanel(sid.mid(6)) != nullptr;
    return false;
}
