#include "twin/AiTwinGeometryChecks.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QVector>

#include <algorithm>
#include <cmath>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kMaxCoordMm = 1e11;           // 100 000 km: survey coordinates in millimetres still fit
constexpr double kUnusualThicknessMm = 1500.0;
constexpr int kMaxPerCode = 20;

QString key(const QString &s) { return s.trimmed().toLower(); }
QString mm(double v) { return QString::number(v, 'f', std::abs(v - std::round(v)) < 0.05 ? 0 : 1); }

struct Reporter {
    AiIrValidationReport &report;
    QHash<QString, int> count;
    QStringList order;

    void add(bool error, int rule, const char *code, const QString &id, const QString &text)
    {
        const QString c = QString::fromLatin1(code);
        if (++count[c] == 1) order << c;
        if (!error && count[c] > kMaxPerCode) return;
        AiIrValidationIssue issue;
        issue.severity = error ? QStringLiteral("error") : QStringLiteral("warning");
        issue.rule = rule;
        issue.code = c;
        issue.elementId = id;
        issue.message = text;
        (error ? report.errors : report.warnings).append(issue);
    }
    void error(int rule, const char *code, const QString &id, const QString &text) { add(true, rule, code, id, text); }
    void warn(int rule, const char *code, const QString &id, const QString &text) { add(false, rule, code, id, text); }
    void finish()
    {
        for (const QString &c : order) {
            for (AiIrValidationIssue &w : report.warnings) {
                if (w.code == c && count[c] > kMaxPerCode) {
                    w.message += QStringLiteral(" Всего таких замечаний: %1, показаны первые %2.").arg(count[c]).arg(kMaxPerCode);
                    break;
                }
            }
        }
    }
};

struct Wall {
    const AiBuildingWall *src = nullptr;
    AiPoint2dMm a, b;
    double len = 0, half = 0, ux = 0, uy = 0;
    double along(const AiPoint2dMm &p) const { return (p.xMm - a.xMm) * ux + (p.yMm - a.yMm) * uy; }
    double off(const AiPoint2dMm &p) const { return (p.yMm - a.yMm) * ux - (p.xMm - a.xMm) * uy; }
    double distance(const AiPoint2dMm &p) const
    {
        const double t = std::clamp(along(p), 0.0, len);
        return std::hypot(p.xMm - a.xMm - ux * t, p.yMm - a.yMm - uy * t);
    }
};

struct Room {
    const AiBuildingRoom *src = nullptr;
    QList<AiPoint2dMm> poly;
    AiRectMm box;
    double areaMm2 = 0;
    bool open = false; // balconies and terraces lie outside the walls by nature
};

QVector<double> crossings(const QList<AiPoint2dMm> &p, double y)
{
    QVector<double> x;
    for (int i = 0; i < p.size(); ++i) {
        const AiPoint2dMm &a = p.at(i), &b = p.at((i + 1) % p.size());
        if ((a.yMm > y) != (b.yMm > y)) x << a.xMm + (y - a.yMm) * (b.xMm - a.xMm) / (b.yMm - a.yMm);
    }
    std::sort(x.begin(), x.end());
    return x;
}

bool inside(const Room &r, double px, double py)
{
    bool in = false;
    for (double x : crossings(r.poly, py)) if (x > px) in = !in;
    return in;
}

double borderDistance(const Room &r, double px, double py)
{
    double best = 1e300;
    for (int i = 0; i < r.poly.size(); ++i) {
        const AiPoint2dMm &a = r.poly.at(i), &b = r.poly.at((i + 1) % r.poly.size());
        const double dx = b.xMm - a.xMm, dy = b.yMm - a.yMm, l2 = dx * dx + dy * dy;
        const double t = l2 > 0 ? std::clamp(((px - a.xMm) * dx + (py - a.yMm) * dy) / l2, 0.0, 1.0) : 0.0;
        best = std::min(best, std::hypot(px - a.xMm - t * dx, py - a.yMm - t * dy));
    }
    return best;
}

// Common area by horizontal strips: exact for rectangles, close enough for a check on any other shape.
double commonArea(const Room &a, const Room &b)
{
    const double y0 = std::max(a.box.minY, b.box.minY), y1 = std::min(a.box.maxY, b.box.maxY);
    if (y1 <= y0 || std::min(a.box.maxX, b.box.maxX) <= std::max(a.box.minX, b.box.minX)) return 0;
    constexpr int n = 400;
    const double h = (y1 - y0) / n;
    double sum = 0;
    for (int i = 0; i < n; ++i) {
        const double y = y0 + (i + 0.5) * h;
        const QVector<double> p = crossings(a.poly, y), q = crossings(b.poly, y);
        for (int k = 0; k + 1 < p.size(); k += 2)
            for (int m = 0; m + 1 < q.size(); m += 2)
                sum += std::max(0.0, std::min(p[k + 1], q[m + 1]) - std::max(p[k], q[m])) * h;
    }
    return sum;
}

bool crossesItself(const QList<AiPoint2dMm> &p)
{
    auto side = [](const AiPoint2dMm &a, const AiPoint2dMm &b, const AiPoint2dMm &c) {
        const double v = (b.xMm - a.xMm) * (c.yMm - a.yMm) - (b.yMm - a.yMm) * (c.xMm - a.xMm);
        return v > 1e-6 ? 1 : v < -1e-6 ? -1 : 0;
    };
    const int n = p.size();
    if (n > 2000) return false;
    for (int i = 0; i < n; ++i) {
        for (int j = i + 2; j < n; ++j) {
            if (i == 0 && j == n - 1) continue;
            const AiPoint2dMm &a = p.at(i), &b = p.at((i + 1) % n), &c = p.at(j), &d = p.at((j + 1) % n);
            if (side(a, b, c) * side(a, b, d) < 0 && side(c, d, a) * side(c, d, b) < 0) return true;
        }
    }
    return false;
}

bool isOpenAirName(const QString &name)
{
    static const QRegularExpression re(QStringLiteral("террас|балкон|лодж|крыльц|веранд|навес|патио|terrace|balcon|loggia|porch|veranda|patio|canopy|deck"),
                                       QRegularExpression::CaseInsensitiveOption);
    return name.contains(re);
}

void checkUnitsAndLevels(const AiBuildingIr &ir, Reporter &out)
{
    static const QSet<QString> millimetres{QStringLiteral("mm"), QStringLiteral("мм"), QStringLiteral("millimeter"), QStringLiteral("millimeters"),
                                           QStringLiteral("millimetre"), QStringLiteral("millimetres"), QString()};
    if (!millimetres.contains(key(ir.project.units))) {
        out.error(2, "unsupported_project_units", QStringLiteral("project.units"),
                  QStringLiteral("project.units = '%1', а все размеры модели (поля *_mm) задаются в миллиметрах. Пересчитайте размеры в мм и укажите \"mm\".")
                      .arg(ir.project.units));
    }
    auto finite = [&](const QString &id, double v) {
        if (std::abs(v) > kMaxCoordMm) {
            out.error(2, "coordinate_out_of_range", id, QStringLiteral("Координата '%1' = %2 мм вне разумных пределов.").arg(id).arg(v, 0, 'g', 6));
        }
    };
    for (const AiGridAxis &a : ir.grid.x) finite(a.id, a.coordMm);
    for (const AiGridAxis &a : ir.grid.y) finite(a.id, a.coordMm);
    for (int i = 0; i < ir.levels.size(); ++i) {
        const AiBuildingLevel &l = ir.levels.at(i);
        finite(l.id, l.elevationMm);
        if (l.slabThicknessMm < 0.0 || l.clearHeightMm < 0.0) {
            out.error(2, "negative_level_size", l.id, QStringLiteral("Уровень '%1': толщина плиты и высота в свету не могут быть отрицательными.").arg(l.id));
        }
        if (i + 1 < ir.levels.size()) {
            const double step = ir.levels.at(i + 1).elevationMm - l.elevationMm;
            if (step > 0.0 && l.clearHeightMm > step + 0.5) {
                out.warn(2, "level_clear_height_exceeds_storey", l.id,
                         QStringLiteral("Уровень '%1': высота в свету %2 мм больше расстояния до следующего уровня (%3 мм).").arg(l.id, mm(l.clearHeightMm), mm(step)));
            }
        }
    }
    for (const AiWallType &t : ir.wallTypes) {
        if (t.thicknessMm > kUnusualThicknessMm) {
            out.warn(3, "wall_thickness_unusual", t.id,
                     QStringLiteral("Тип стены '%1': толщина %2 мм (%3 м). Проверьте единицы.").arg(t.id, mm(t.thicknessMm)).arg(t.thicknessMm / 1000.0));
        }
    }
}

void checkRoof(const AiBuildingIr &ir, Reporter &out, const AiRectMm &axes, double halfWall)
{
    if (!ir.roof.present) return;
    static const QSet<QString> drawn{QString(), QStringLiteral("flat"), QStringLiteral("gable"), QStringLiteral("hip")};
    const QString type = key(ir.roof.type), id = QStringLiteral("roof");
    if (!drawn.contains(type)) {
        out.warn(3, "unsupported_roof_type", id,
                 QStringLiteral("roof: тип '%1' не поддерживается (есть flat, gable, hip); чертежи и IFC покажут двускатную крышу.").arg(ir.roof.type));
    }
    const AiBuildingLevel *base = ir.findLevel(ir.roof.baseLevel);
    if (!base || ir.roof.ridgeElevationMm == 0.0 || type == QLatin1String("flat")) return;
    const double rise = ir.roof.ridgeElevationMm - base->elevationMm;
    if (rise <= 0.0) {
        out.error(3, "roof_ridge_below_base", id,
                  QStringLiteral("roof: конёк (%1 мм) не выше основания крыши '%2' (%3 мм).").arg(mm(ir.roof.ridgeElevationMm), base->id, mm(base->elevationMm)));
        return;
    }
    if (ir.roof.slopeDeg <= 0.0 || !axes.isValid()) return;
    // The slope may be measured from the axis, the outer face or the edge of the overhang; any of them is accepted within 3 degrees.
    bool fits = false;
    double nearest = 0.0;
    for (int dir = 0; dir < 2; ++dir) {
        if ((dir == 0 && ir.roof.ridgeAxis == QLatin1String("y")) || (dir == 1 && ir.roof.ridgeAxis == QLatin1String("x"))) continue;
        const double half = (dir == 0 ? axes.depthMm() : axes.widthMm()) / 2.0;
        if (half <= 0.0) continue;
        const double steep = std::atan2(rise, half) * 180.0 / kPi;
        const double flat = std::atan2(rise, half + halfWall + std::max(0.0, ir.roof.overhangMm)) * 180.0 / kPi;
        fits = fits || (ir.roof.slopeDeg <= steep + 3.0 && ir.roof.slopeDeg >= flat - 3.0);
        if (nearest == 0.0 || std::abs(steep - ir.roof.slopeDeg) < std::abs(nearest - ir.roof.slopeDeg)) nearest = steep;
    }
    if (!fits && nearest > 0.0) {
        out.warn(3, "roof_slope_contradicts_ridge", id,
                 QStringLiteral("roof: уклон %1° не сходится с отметкой конька %2 мм: по размерам здания выходит около %3°.")
                     .arg(ir.roof.slopeDeg).arg(mm(ir.roof.ridgeElevationMm)).arg(nearest, 0, 'f', 1));
    }
}

void checkOpenings(const AiBuildingIr &ir, Reporter &out, const QHash<QString, Wall> &byId, const QHash<QString, QList<Wall>> &byLevel)
{
    for (const AiBuildingOpening &o : ir.openings) {
        if (o.kind == QLatin1String("door") && !AiTwinGeometryChecks::parseDoorSwing(o.swing).known) {
            out.warn(4, "unknown_door_swing", o.id,
                     QStringLiteral("Дверь '%1': swing '%2' не распознан, полотно не показано. Допустимо: inward, outward, inward_left, inward_right, outward_left, outward_right, sliding, none.")
                         .arg(o.id, o.swing));
        }
        const auto it = byId.constFind(key(o.hostWallId));
        if (it == byId.constEnd()) continue;
        const Wall &w = it.value();
        const AiBuildingLevel *level = ir.findLevel(w.src->level);
        if (level) {
            double top = 0.0;
            if (const AiBuildingLevel *to = ir.findLevel(w.src->heightToLevel)) {
                top = to->elevationMm - level->elevationMm;
            } else {
                for (const AiBuildingLevel &l : ir.levels)
                    if (l.elevationMm > level->elevationMm + 1.0 && (top == 0.0 || l.elevationMm - level->elevationMm < top)) top = l.elevationMm - level->elevationMm;
                if (top == 0.0) top = level->clearHeightMm;
            }
            if (top > 0.0 && o.sillMm + o.heightMm > top + 0.5) {
                out.error(4, "opening_above_wall_top", o.id,
                          QStringLiteral("Проём '%1' выше стены '%2': низ %3 + высота %4 мм больше высоты стены %5 мм.")
                              .arg(o.id, w.src->id, mm(o.sillMm), mm(o.heightMm), mm(top)));
            }
        }
        for (const Wall &c : byLevel.value(key(w.src->level))) {
            if (c.src == w.src || std::abs(c.ux * w.uy - c.uy * w.ux) < 0.2) continue;
            // Where the axis of the other wall meets this one, and whether the other wall reaches it at all.
            const double den = c.ux * w.uy - c.uy * w.ux;
            const double s = ((w.a.xMm - c.a.xMm) * w.uy - (w.a.yMm - c.a.yMm) * w.ux) / den;
            const AiPoint2dMm x{c.a.xMm + c.ux * s, c.a.yMm + c.uy * s};
            const double reach = w.half + 5.0;
            if (s < -reach || s > c.len + reach) continue;
            const double t = w.along(x);
            if (t + c.half > o.offsetMm + 10.0 && t - c.half < o.offsetMm + o.widthMm - 10.0) {
                out.warn(4, "opening_at_wall_junction", o.id,
                         QStringLiteral("Проём '%1' в стене '%2' попадает на примыкание стены '%3' (%4 мм от начала стены).").arg(o.id, w.src->id, c.src->id, mm(t)));
                break;
            }
        }
    }
}

void checkWallPairs(Reporter &out, const QList<Wall> &walls)
{
    for (int i = 0; i < walls.size(); ++i) {
        for (int j = i + 1; j < walls.size(); ++j) {
            const Wall &a = walls.at(i), &b = walls.at(j);
            if (std::abs(a.ux * b.uy - a.uy * b.ux) > 0.02) continue;
            const double gap = std::max(std::abs(a.off(b.a)), std::abs(a.off(b.b)));
            if (gap > a.half + b.half - 10.0) continue;
            const double common = std::min(a.len, std::max(a.along(b.a), a.along(b.b))) - std::max(0.0, std::min(a.along(b.a), a.along(b.b)));
            if (common > a.half + b.half + 50.0) {
                out.warn(3, "walls_overlap", b.src->id,
                         QStringLiteral("Стены '%1' и '%2' занимают одно место на длине %3 мм: объёмы и ведомости посчитают их дважды.").arg(a.src->id, b.src->id, mm(common)));
            }
        }
    }
}

// Rooms that can be reached from the street through a gap in the walls (openings count as closed).
void checkContour(Reporter &out, const QString &level, const QList<Wall> &walls, const QList<Room> &rooms)
{
    AiRectMm box{1e300, 1e300, -1e300, -1e300};
    for (const Wall &w : walls) {
        box.minX = std::min({box.minX, w.a.xMm - w.half, w.b.xMm - w.half}); box.maxX = std::max({box.maxX, w.a.xMm + w.half, w.b.xMm + w.half});
        box.minY = std::min({box.minY, w.a.yMm - w.half, w.b.yMm - w.half}); box.maxY = std::max({box.maxY, w.a.yMm + w.half, w.b.yMm + w.half});
    }
    const double cell = std::max(50.0, std::max(box.widthMm(), box.depthMm()) / 1500.0);
    const int nx = static_cast<int>(box.widthMm() / cell) + 5, ny = static_cast<int>(box.depthMm() / cell) + 5;
    const double ox = box.minX - 2 * cell, oy = box.minY - 2 * cell;
    QVector<char> grid(nx * ny, 0); // 1 wall, 2 street
    auto col = [&](double x) { return std::clamp(static_cast<int>((x - ox) / cell), 0, nx - 1); };
    auto row = [&](double y) { return std::clamp(static_cast<int>((y - oy) / cell), 0, ny - 1); };
    for (const Wall &w : walls) {
        const double r = std::max(w.half, cell * 0.75) + 1.0;
        for (int j = row(std::min(w.a.yMm, w.b.yMm) - r); j <= row(std::max(w.a.yMm, w.b.yMm) + r); ++j)
            for (int i = col(std::min(w.a.xMm, w.b.xMm) - r); i <= col(std::max(w.a.xMm, w.b.xMm) + r); ++i)
                if (w.distance(AiPoint2dMm{ox + (i + 0.5) * cell, oy + (j + 0.5) * cell}) <= r) grid[j * nx + i] = 1;
    }
    QVector<int> stack{0};
    grid[0] = 2;
    while (!stack.isEmpty()) {
        const int c = stack.takeLast(), i = c % nx, j = c / nx;
        auto visit = [&](int k) { if (grid[k] == 0) { grid[k] = 2; stack << k; } };
        if (i > 0) visit(c - 1);
        if (i + 1 < nx) visit(c + 1);
        if (j > 0) visit(c - nx);
        if (j + 1 < ny) visit(c + nx);
    }
    QStringList reached;
    for (const Room &r : rooms) {
        if (r.open) continue;
        const double w = r.box.widthMm(), h = r.box.depthMm();
        int in = 0, beyond = 0, street = 0;
        for (int i = 0; i < 25; ++i) {
            for (int j = 0; j < 25; ++j) {
                const double x = r.box.minX + (i + 0.5) * w / 25, y = r.box.minY + (j + 0.5) * h / 25;
                if (!inside(r, x, y)) continue;
                ++in;
                if (x < box.minX || x > box.maxX || y < box.minY || y > box.maxY) ++beyond;
                else if (grid[row(y) * nx + col(x)] == 2) ++street;
            }
        }
        if (in == 0) continue;
        if (beyond * 20 > in) {
            out.warn(6, "room_outside_walls", r.src->id,
                     QStringLiteral("Помещение '%1' на уровне '%2' выходит за наружные стены (%3 % площади).").arg(r.src->id, level).arg(100 * beyond / in));
        } else if (street * 2 > in) {
            reached << r.src->id;
        }
    }
    if (reached.isEmpty()) return;
    QStringList ends;
    QString first;
    for (const Wall &w : walls) {
        for (const AiPoint2dMm &p : {w.a, w.b}) {
            bool joined = false;
            for (const Wall &o : walls) joined = joined || (o.src != w.src && o.distance(p) <= o.half + w.half + 60.0);
            if (joined) continue;
            if (first.isEmpty()) first = w.src->id;
            if (ends.size() < 6) ends << QStringLiteral("'%1' (%2; %3)").arg(w.src->id, mm(p.xMm), mm(p.yMm));
        }
    }
    out.warn(6, "outer_contour_open", first.isEmpty() ? reached.first() : first,
             QStringLiteral("Уровень '%1': наружный контур стен не замкнут, помещения %2 открыты наружу.%3")
                 .arg(level, reached.mid(0, 8).join(QStringLiteral(", ")),
                      ends.isEmpty() ? QString() : QStringLiteral(" Свободные концы стен: %1.").arg(ends.join(QStringLiteral(", ")))));
}

void checkRooms(Reporter &out, const QString &level, const QList<Wall> &walls, const QList<Room> &rooms)
{
    QHash<QString, QString> numbers;
    for (const Room &r : rooms) {
        const QString n = key(r.src->number);
        if (!n.isEmpty()) {
            if (numbers.contains(n)) {
                out.warn(6, "duplicate_room_number", r.src->id, QStringLiteral("Номер помещения '%1' на уровне '%2' повторён: '%3' и '%4'.").arg(r.src->number, level, numbers.value(n), r.src->id));
            } else {
                numbers.insert(n, r.src->id);
            }
        }
    }
    for (int i = 0; i < rooms.size(); ++i) {
        for (int j = i + 1; j < rooms.size(); ++j) {
            const double common = commonArea(rooms.at(i), rooms.at(j)), smaller = std::min(rooms.at(i).areaMm2, rooms.at(j).areaMm2);
            if (common > std::max(1e5, smaller * 0.01)) {
                out.warn(6, "rooms_overlap", rooms.at(j).src->id,
                         QStringLiteral("Помещения '%1' и '%2' накладываются на %3 м²: площадь посчитана дважды.").arg(rooms.at(i).src->id, rooms.at(j).src->id).arg(common / 1e6, 0, 'f', 2));
            }
        }
        // A wall that cuts the room in two (partial screens inside a room are normal and are not reported).
        const Room &r = rooms.at(i);
        const double diag = std::hypot(r.box.widthMm(), r.box.depthMm());
        for (const Wall &w : walls) {
            const AiPoint2dMm mid{(r.box.minX + r.box.maxX) / 2, (r.box.minY + r.box.maxY) / 2};
            const double t0 = w.along(mid) - diag, step = 2 * diag / 400;
            int chord = 0, covered = 0;
            for (int k = 0; k < 400; ++k) {
                const double t = t0 + (k + 0.5) * step, x = w.a.xMm + w.ux * t, y = w.a.yMm + w.uy * t;
                if (!inside(r, x, y) || borderDistance(r, x, y) < 2 * w.half + 100.0) continue;
                ++chord;
                if (t >= -w.half && t <= w.len + w.half) ++covered;
            }
            if (chord * step > 500.0 && covered * 10 > chord * 9) {
                out.warn(6, "wall_through_room", r.src->id, QStringLiteral("Стена '%1' делит помещение '%2' на части: проверьте границы помещения.").arg(w.src->id, r.src->id));
                break;
            }
        }
    }
}

} // namespace

AiTwinGeometryChecks::DoorSwing AiTwinGeometryChecks::parseDoorSwing(const QString &text)
{
    DoorSwing d;
    static const QRegularExpression separators(QStringLiteral("[\\s_/,;-]+"));
    int hinge = 0;
    for (const QString &word : key(text).split(separators, Qt::SkipEmptyParts)) {
        if (QStringList{QStringLiteral("in"), QStringLiteral("inward"), QStringLiteral("inwards"), QStringLiteral("inside"), QStringLiteral("внутрь")}.contains(word)) d.side = 1;
        else if (QStringList{QStringLiteral("out"), QStringLiteral("outward"), QStringLiteral("outwards"), QStringLiteral("outside"), QStringLiteral("наружу")}.contains(word)) d.side = -1;
        else if (QStringList{QStringLiteral("left"), QStringLiteral("левая"), QStringLiteral("левое")}.contains(word)) hinge = 1;
        else if (QStringList{QStringLiteral("right"), QStringLiteral("правая"), QStringLiteral("правое")}.contains(word)) hinge = -1;
        else if (!QStringList{QStringLiteral("none"), QStringLiteral("no"), QStringLiteral("fixed"), QStringLiteral("sliding"), QStringLiteral("opening"), QStringLiteral("нет"),
                              QStringLiteral("раздвижная"), QStringLiteral("откатная"), QStringLiteral("door"), QStringLiteral("swing")}.contains(word)) d.known = false;
    }
    if (d.side == 0) d.side = hinge;          // «left» and «right» alone always meant the side of the leaf
    else d.hingeAtEnd = hinge < 0;
    if (!d.known) d.side = 0;
    return d;
}

void AiTwinGeometryChecks::run(const AiBuildingIr &ir, AiIrValidationReport &report)
{
    Reporter out{report, {}, {}};
    checkUnitsAndLevels(ir, out);

    QHash<QString, Wall> byId;
    QHash<QString, QList<Wall>> byLevel;
    AiRectMm axes{1e300, 1e300, -1e300, -1e300};
    double thickest = 0.0;
    bool broken = false;
    for (const AiBuildingWall &w : ir.walls) {
        AiResolvedWall rw;
        if (!ir.resolveWall(w, rw) || rw.lengthMm <= 1.0 || rw.thicknessMm <= 0.0) continue;
        if (std::max({std::abs(rw.startMm.xMm), std::abs(rw.startMm.yMm), std::abs(rw.endMm.xMm), std::abs(rw.endMm.yMm)}) > kMaxCoordMm) { broken = true; continue; }
        Wall k;
        k.src = &w;
        k.a = rw.startMm;
        k.b = rw.endMm;
        k.len = rw.lengthMm;
        k.half = rw.thicknessMm / 2.0;
        k.ux = (rw.endMm.xMm - rw.startMm.xMm) / rw.lengthMm;
        k.uy = (rw.endMm.yMm - rw.startMm.yMm) / rw.lengthMm;
        byId.insert(key(w.id), k);
        byLevel[key(w.level)].append(k);
        axes = AiRectMm{std::min({axes.minX, k.a.xMm, k.b.xMm}), std::min({axes.minY, k.a.yMm, k.b.yMm}), std::max({axes.maxX, k.a.xMm, k.b.xMm}), std::max({axes.maxY, k.a.yMm, k.b.yMm})};
        thickest = std::max(thickest, k.half);
        const AiBuildingLevel *own = ir.findLevel(w.level), *top = ir.findLevel(w.heightToLevel);
        if (own && top && top->elevationMm <= own->elevationMm) {
            out.error(3, "wall_top_below_floor", w.id, QStringLiteral("Стена '%1': верх (height_to_level '%2') не выше её уровня '%3'.").arg(w.id, top->id, own->id));
        }
    }
    checkRoof(ir, out, axes, thickest);
    checkOpenings(ir, out, byId, byLevel);
    if (broken) { out.finish(); return; }

    for (const AiBuildingLevel &level : ir.levels) {
        const QString lk = key(level.id);
        const QList<Wall> own = byLevel.value(lk);
        checkWallPairs(out, own);
        QList<Room> rooms;
        for (const AiBuildingRoom &r : ir.rooms) {
            if (key(r.level) != lk) continue;
            Room k;
            k.src = &r;
            if (!ir.resolveRoomBounds(r, k.box) || !k.box.isValid()) continue;
            if (std::max({std::abs(k.box.minX), std::abs(k.box.minY), std::abs(k.box.maxX), std::abs(k.box.maxY)}) > kMaxCoordMm) continue;
            if (r.hasPolygonMm()) {
                k.poly = r.polygonMm;
                if (crossesItself(k.poly)) {
                    out.error(6, "room_contour_crosses_itself", r.id, QStringLiteral("Контур помещения '%1' пересекает сам себя: площадь по нему не определена.").arg(r.id));
                    continue;
                }
                for (const AiPoint2dMm &p : k.poly) {
                    k.box = AiRectMm{std::min(k.box.minX, p.xMm), std::min(k.box.minY, p.yMm), std::max(k.box.maxX, p.xMm), std::max(k.box.maxY, p.yMm)};
                }
                k.areaMm2 = r.polygonAreaM2() * 1e6;
            } else {
                k.poly = {AiPoint2dMm{k.box.minX, k.box.minY}, AiPoint2dMm{k.box.maxX, k.box.minY}, AiPoint2dMm{k.box.maxX, k.box.maxY}, AiPoint2dMm{k.box.minX, k.box.maxY}};
                k.areaMm2 = k.box.areaM2() * 1e6;
            }
            k.open = isOpenAirName(r.name);
            rooms << k;
        }
        checkRooms(out, level.id, own, rooms);
        QList<Wall> standing = own;
        for (const AiBuildingWall &w : ir.walls) { // walls of lower storeys that rise through this one
            const AiBuildingLevel *from = ir.findLevel(w.level), *top = ir.findLevel(w.heightToLevel);
            if (from && top && from->elevationMm < level.elevationMm && top->elevationMm > level.elevationMm && byId.contains(key(w.id))) standing << byId.value(key(w.id));
        }
        if (standing.size() >= 3 && !rooms.isEmpty()) checkContour(out, level.id, standing, rooms);
    }
    out.finish();
}

namespace {

struct Box3d
{
    double minX = 0.0, minY = 0.0, minZ = 0.0;
    double maxX = 0.0, maxY = 0.0, maxZ = 0.0;
    QString hostId; // optional owner node/wall to exclude trivial mounting/port contact

    double cx() const { return 0.5 * (minX + maxX); }
    double cy() const { return 0.5 * (minY + maxY); }
    double cz() const { return 0.5 * (minZ + maxZ); }
    double minAxis(int ax) const { return ax == 0 ? minX : (ax == 1 ? minY : minZ); }
    double maxAxis(int ax) const { return ax == 0 ? maxX : (ax == 1 ? maxY : maxZ); }
    double centerAxis(int ax) const { return ax == 0 ? cx() : (ax == 1 ? cy() : cz()); }
    void expand(double x, double y, double z)
    {
        minX = std::min(minX, x); maxX = std::max(maxX, x);
        minY = std::min(minY, y); maxY = std::max(maxY, y);
        minZ = std::min(minZ, z); maxZ = std::max(maxZ, z);
    }
};

bool readVec3Json(const QJsonValue &v, std::array<double, 3> &out)
{
    if (!v.isArray()) return false;
    const QJsonArray a = v.toArray();
    if (a.size() < 3) return false;
    for (int i = 0; i < 3; ++i) {
        if (!a.at(i).isDouble() || !std::isfinite(a.at(i).toDouble())) return false;
        out[static_cast<size_t>(i)] = a.at(i).toDouble();
    }
    return true;
}

double boxDistance3d(const Box3d &a, const Box3d &b)
{
    const double dx = std::max({a.minX - b.maxX, b.minX - a.maxX, 0.0});
    const double dy = std::max({a.minY - b.maxY, b.minY - a.maxY, 0.0});
    const double dz = std::max({a.minZ - b.maxZ, b.minZ - a.maxZ, 0.0});
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

bool boxOverlap3d(const Box3d &a, const Box3d &b, double tol)
{
    return (a.maxX - b.minX > tol) && (b.maxX - a.minX > tol) &&
           (a.maxY - b.minY > tol) && (b.maxY - a.minY > tol) &&
           (a.maxZ - b.minZ > tol) && (b.maxZ - a.minZ > tol);
}

bool boxOverlap2dXY(const Box3d &a, const Box3d &b, double tol)
{
    return (a.maxX - b.minX > -tol) && (b.maxX - a.minX > -tol) &&
           (a.maxY - b.minY > -tol) && (b.maxY - a.minY > -tol);
}

int parseAxisIndex(const QString &axisStr)
{
    const QString a = axisStr.trimmed().toLower();
    if (a == QLatin1String("y")) return 1;
    if (a == QLatin1String("z")) return 2;
    return 0;
}

bool nodeToBox3d(const QJsonObject &n, Box3d &out)
{
    std::array<double, 3> orig{0.0, 0.0, 0.0};
    const bool hasOrig = readVec3Json(n.value(QStringLiteral("origin_mm")), orig);
    std::array<double, 3> pos{0.0, 0.0, 0.0};
    const bool hasPos = readVec3Json(n.value(QStringLiteral("position_mm")), pos);

    const double dx = n.value(QStringLiteral("dx_mm")).toDouble(0.0);
    const double dy = n.value(QStringLiteral("dy_mm")).toDouble(0.0);
    const double dz = n.value(QStringLiteral("dz_mm")).toDouble(0.0);
    const double diam = n.value(QStringLiteral("diameter_mm")).toDouble(0.0);
    const double len = n.value(QStringLiteral("props")).toObject().value(QStringLiteral("length_mm")).toDouble(
        n.value(QStringLiteral("length_mm")).toDouble(0.0));
    std::array<double, 3> sz{0.0, 0.0, 0.0};
    const bool hasSz = readVec3Json(n.value(QStringLiteral("size_mm")), sz);

    double sx = hasSz ? sz[0] : (dx > 0.0 ? dx : (len > 0.0 ? len : diam));
    double sy = hasSz ? sz[1] : (dy > 0.0 ? dy : diam);
    double szVal = hasSz ? sz[2] : (dz > 0.0 ? dz : diam);

    if (sx > 0.0 && sy > 0.0 && szVal > 0.0) {
        if (hasOrig) {
            out = Box3d{orig[0], orig[1], orig[2], orig[0] + sx, orig[1] + sy, orig[2] + szVal, {}};
            return true;
        }
        if (hasPos) {
            out = Box3d{pos[0] - 0.5 * sx, pos[1] - 0.5 * sy, pos[2] - 0.5 * szVal,
                        pos[0] + 0.5 * sx, pos[1] + 0.5 * sy, pos[2] + 0.5 * szVal, {}};
            return true;
        }
        // Fallback: check geometry_3d bounds before originless placement
    }

    const QJsonValue geom = n.value(QStringLiteral("geometry_3d"));
    if (geom.isObject() || geom.isArray()) {
        const QJsonArray arr = geom.isArray() ? geom.toArray() : QJsonArray{geom};
        bool init = false;
        Box3d gb;
        for (const QJsonValue &gv : arr) {
            const QJsonObject go = gv.toObject();
            std::array<double, 3> lo{0.0, 0.0, 0.0}, hi{0.0, 0.0, 0.0}, goOrig{0.0, 0.0, 0.0}, goSz{0.0, 0.0, 0.0};
            if (readVec3Json(go.value(QStringLiteral("min_mm")), lo) && readVec3Json(go.value(QStringLiteral("max_mm")), hi)) {
                Box3d b{lo[0], lo[1], lo[2], hi[0], hi[1], hi[2], {}};
                if (!init) { gb = b; init = true; } else { gb.expand(b.minX, b.minY, b.minZ); gb.expand(b.maxX, b.maxY, b.maxZ); }
            } else if (readVec3Json(go.value(QStringLiteral("size_mm")), goSz)) {
                readVec3Json(go.value(QStringLiteral("origin_mm")), goOrig);
                Box3d b{goOrig[0], goOrig[1], goOrig[2], goOrig[0] + goSz[0], goOrig[1] + goSz[1], goOrig[2] + goSz[2], {}};
                if (!init) { gb = b; init = true; } else { gb.expand(b.minX, b.minY, b.minZ); gb.expand(b.maxX, b.maxY, b.maxZ); }
            }
        }
        if (init) {
            out = gb;
            return true;
        }
    }
    return false;
}

bool routeToBox3d(const AiTwinRoute3d &r, Box3d &out)
{
    if (r.waypointsMm.size() < 2) return false;
    const double hw = r.isRound() ? 0.5 * r.diameterMm : 0.5 * std::max(r.widthMm, 1.0);
    const double hh = r.isRound() ? 0.5 * r.diameterMm : 0.5 * std::max(r.heightMm, 1.0);
    const auto &p0 = r.waypointsMm.first();
    out = Box3d{p0[0] - hw, p0[1] - hw, p0[2] - hh, p0[0] + hw, p0[1] + hw, p0[2] + hh, {}};
    for (const auto &p : r.waypointsMm) {
        out.expand(p[0] - hw, p[1] - hw, p[2] - hh);
        out.expand(p[0] + hw, p[1] + hw, p[2] + hh);
    }
    return true;
}

bool checkSlopeRun(const QList<std::array<double, 3>> &pts, double minSlopePct, bool bidirectional, double &actualPctOut)
{
    actualPctOut = 0.0;
    if (pts.size() < 2) return false;
    double totalHoriz = 0.0;
    double totalDrop = 0.0;
    for (int i = 1; i < pts.size(); ++i) {
        const double hx = pts[i][0] - pts[i - 1][0];
        const double hy = pts[i][1] - pts[i - 1][1];
        const double h = std::hypot(hx, hy);
        const double dz = pts[i - 1][2] - pts[i][2]; // positive = downward
        totalHoriz += h;
        totalDrop += dz;
        if (!bidirectional && h > 1.0 && dz < -0.5) {
            actualPctOut = (dz / h) * 100.0;
            return false;
        }
    }
    if (totalHoriz < 1e-3) {
        // Pure vertical drop passes any positive slope requirement if descending.
        actualPctOut = totalDrop >= 0.0 ? 100.0 : -100.0;
        return bidirectional || totalDrop >= -0.5;
    }
    const double pct = (bidirectional ? std::abs(totalDrop) : totalDrop) / totalHoriz * 100.0;
    actualPctOut = pct;
    return pct >= (minSlopePct - 0.05);
}

} // namespace

void AiTwinGeometryChecks::verify3dConstraints(const AiBuildingIr &ir, AiIrValidationReport &report)
{
    if (ir.constraints.isEmpty()) return;

    QHash<QString, Box3d> bodies;
    QHash<QString, QString> displayNames;
    QHash<QString, const AiTwinRoute3d *> routeById;
    QHash<QString, const AiMepSegment *> segById;

    for (const QJsonValue &nv : ir.nodes) {
        const QJsonObject no = nv.toObject();
        const QString id = no.value(QStringLiteral("id")).toString().trimmed();
        if (id.isEmpty()) continue;
        Box3d b;
        if (nodeToBox3d(no, b)) {
            bodies.insert(key(id), b);
            displayNames.insert(key(id), id);
        }
    }
    for (const AiStructuralBoxItem &it : ir.structural.footings) {
        const double hx = 0.5 * it.sizeMm[0], hy = 0.5 * it.sizeMm[1];
        Box3d b = it.isOriginCorner
            ? Box3d{it.positionMm[0], it.positionMm[1], it.positionMm[2],
                    it.positionMm[0] + it.sizeMm[0], it.positionMm[1] + it.sizeMm[1], it.positionMm[2] + it.sizeMm[2], {}}
            : Box3d{it.positionMm[0] - hx, it.positionMm[1] - hy, it.positionMm[2],
                    it.positionMm[0] + hx, it.positionMm[1] + hy, it.positionMm[2] + it.sizeMm[2], {}};
        bodies.insert(key(it.id), b);
        displayNames.insert(key(it.id), it.id);
    }
    for (const AiStructuralBoxItem &it : ir.structural.columns) {
        const double hx = 0.5 * it.sizeMm[0], hy = 0.5 * it.sizeMm[1];
        Box3d b = it.isOriginCorner
            ? Box3d{it.positionMm[0], it.positionMm[1], it.positionMm[2],
                    it.positionMm[0] + it.sizeMm[0], it.positionMm[1] + it.sizeMm[1], it.positionMm[2] + it.sizeMm[2], {}}
            : Box3d{it.positionMm[0] - hx, it.positionMm[1] - hy, it.positionMm[2],
                    it.positionMm[0] + hx, it.positionMm[1] + hy, it.positionMm[2] + it.sizeMm[2], {}};
        bodies.insert(key(it.id), b);
        displayNames.insert(key(it.id), it.id);
    }
    for (const AiStructuralBoxItem &it : ir.structural.slabs) {
        const double hx = 0.5 * it.sizeMm[0], hy = 0.5 * it.sizeMm[1];
        Box3d b = it.isOriginCorner
            ? Box3d{it.positionMm[0], it.positionMm[1], it.positionMm[2],
                    it.positionMm[0] + it.sizeMm[0], it.positionMm[1] + it.sizeMm[1], it.positionMm[2] + it.sizeMm[2], {}}
            : Box3d{it.positionMm[0] - hx, it.positionMm[1] - hy, it.positionMm[2],
                    it.positionMm[0] + hx, it.positionMm[1] + hy, it.positionMm[2] + it.sizeMm[2], {}};
        bodies.insert(key(it.id), b);
        displayNames.insert(key(it.id), it.id);
    }
    auto addLinear = [&](const AiStructuralLinearItem &it) {
        const double hw = 0.5 * it.widthMm, hh = 0.5 * it.heightMm;
        Box3d b{std::min(it.startMm[0], it.endMm[0]) - hw, std::min(it.startMm[1], it.endMm[1]) - hw, std::min(it.startMm[2], it.endMm[2]) - hh,
                std::max(it.startMm[0], it.endMm[0]) + hw, std::max(it.startMm[1], it.endMm[1]) + hw, std::max(it.startMm[2], it.endMm[2]) + hh, {}};
        bodies.insert(key(it.id), b);
        displayNames.insert(key(it.id), it.id);
    };
    for (const AiStructuralLinearItem &it : ir.structural.beams) addLinear(it);
    for (const AiStructuralLinearItem &it : ir.structural.members) addLinear(it);

    for (const AiTwinRoute3d &r : ir.routes3d) {
        const QString rk = key(r.id);
        routeById.insert(rk, &r);
        Box3d b;
        if (routeToBox3d(r, b)) {
            bodies.insert(rk, b);
            displayNames.insert(rk, r.id);
        }
    }
    for (const AiMepSegment &seg : ir.mep.segments) {
        const QString sk = key(seg.id);
        segById.insert(sk, &seg);
        const double hw = seg.isRound() ? 0.5 * seg.diameterMm : 0.5 * seg.widthMm;
        const double hh = seg.isRound() ? 0.5 * seg.diameterMm : 0.5 * seg.heightMm;
        Box3d b{std::min(seg.startMm[0], seg.endMm[0]) - hw, std::min(seg.startMm[1], seg.endMm[1]) - hw, std::min(seg.startMm[2], seg.endMm[2]) - hh,
                std::max(seg.startMm[0], seg.endMm[0]) + hw, std::max(seg.startMm[1], seg.endMm[1]) + hw, std::max(seg.startMm[2], seg.endMm[2]) + hh, {}};
        bodies.insert(sk, b);
        displayNames.insert(sk, seg.id);
    }

    auto emitError = [&](const char *code, const QString &cid, const QString &msg) {
        AiIrValidationIssue issue;
        issue.severity = QStringLiteral("error");
        issue.rule = 6;
        issue.code = QString::fromLatin1(code);
        issue.elementId = cid;
        issue.message = msg;
        report.errors.append(issue);
    };

    for (const QJsonValue &cv : ir.constraints) {
        const QJsonObject co = cv.toObject();
        const QString cid = co.value(QStringLiteral("id")).toString().trimmed();
        const QString kind = key(co.value(QStringLiteral("kind")).toString());
        QStringList targets;
        for (const QJsonValue &tv : co.value(QStringLiteral("targets")).toArray()) {
            const QString raw = tv.toString().trimmed();
            if (!raw.isEmpty()) targets.append(raw);
        }
        const double tol = co.value(QStringLiteral("tolerance_mm")).toDouble(1.0);

        if (kind == QLatin1String("clearance")) {
            const double minMm = co.value(QStringLiteral("min_mm")).toDouble(
                co.value(QStringLiteral("clearance_mm")).toDouble(
                    co.value(QStringLiteral("value_mm")).toDouble(0.0)));
            if (targets.size() >= 2 && minMm > 0.0) {
                for (int i = 0; i < targets.size(); ++i) {
                    for (int j = i + 1; j < targets.size(); ++j) {
                        const QString ki = key(targets.at(i)), kj = key(targets.at(j));
                        if (!bodies.contains(ki) || !bodies.contains(kj)) continue;
                        const double dist = boxDistance3d(bodies.value(ki), bodies.value(kj));
                        if (dist + 0.05 < minMm) {
                            emitError("constraint_clearance_violation", cid,
                                      QStringLiteral("Ограничение зазора '%1': между '%2' и '%3' %4 мм < требуемых %5 мм.")
                                          .arg(cid, targets.at(i), targets.at(j), mm(dist), mm(minMm)));
                        }
                    }
                }
            }
        } else if (kind == QLatin1String("aligned")) {
            const int ax = parseAxisIndex(co.value(QStringLiteral("axis")).toString(QStringLiteral("x")));
            if (targets.size() >= 2 && bodies.contains(key(targets.first()))) {
                const double refVal = bodies.value(key(targets.first())).centerAxis(ax);
                for (int i = 1; i < targets.size(); ++i) {
                    const QString ki = key(targets.at(i));
                    if (!bodies.contains(ki)) continue;
                    const double v = bodies.value(ki).centerAxis(ax);
                    if (std::abs(v - refVal) > tol) {
                        emitError("constraint_aligned_violation", cid,
                                  QStringLiteral("Ограничение выравнивания '%1': '%2' и '%3' смещены по оси %4 на %5 мм (> %6 мм).")
                                      .arg(cid, targets.first(), targets.at(i), QString(QLatin1Char("XYZ"[ax])), mm(std::abs(v - refVal)), mm(tol)));
                    }
                }
            }
        } else if (kind == QLatin1String("coaxial")) {
            const int ax = parseAxisIndex(co.value(QStringLiteral("axis")).toString(QStringLiteral("x")));
            const int a1 = (ax + 1) % 3;
            const int a2 = (ax + 2) % 3;
            if (targets.size() >= 2 && bodies.contains(key(targets.first()))) {
                const Box3d refB = bodies.value(key(targets.first()));
                for (int i = 1; i < targets.size(); ++i) {
                    const QString ki = key(targets.at(i));
                    if (!bodies.contains(ki)) continue;
                    const Box3d b = bodies.value(ki);
                    const double d1 = std::abs(b.centerAxis(a1) - refB.centerAxis(a1));
                    const double d2 = std::abs(b.centerAxis(a2) - refB.centerAxis(a2));
                    const double dev = std::hypot(d1, d2);
                    if (dev > tol) {
                        emitError("constraint_coaxial_violation", cid,
                                  QStringLiteral("Ограничение соосности '%1': отклонение осей '%2' и '%3' составляет %4 мм (> %5 мм).")
                                      .arg(cid, targets.first(), targets.at(i), mm(dev), mm(tol)));
                    }
                }
            }
        } else if (kind == QLatin1String("mounted_on")) {
            const double mTol = co.value(QStringLiteral("tolerance_mm")).toDouble(5.0);
            if (targets.size() >= 2 && bodies.contains(key(targets.at(0))) && bodies.contains(key(targets.at(1)))) {
                const Box3d child = bodies.value(key(targets.at(0)));
                const Box3d support = bodies.value(key(targets.at(1)));
                const double zGap = std::abs(child.minZ - support.maxZ);
                if (zGap > mTol || !boxOverlap2dXY(child, support, mTol)) {
                    emitError("constraint_mounted_on_violation", cid,
                              QStringLiteral("Ограничение установки '%1': '%2' не опирается на '%3' (зазор Z=%4 мм, допуск %5 мм).")
                                  .arg(cid, targets.at(0), targets.at(1), mm(zGap), mm(mTol)));
                }
            }
        } else if (kind == QLatin1String("slope")) {
            const double minSlopePct = co.value(QStringLiteral("min_slope_pct")).toDouble(
                co.value(QStringLiteral("slope_pct")).toDouble(0.0));
            const bool bidir = co.value(QStringLiteral("bidirectional")).toBool(false);
            for (const QString &t : targets) {
                const QString tk = key(t);
                double actualPct = 0.0;
                if (routeById.contains(tk)) {
                    if (!checkSlopeRun(routeById.value(tk)->waypointsMm, minSlopePct, bidir, actualPct)) {
                        emitError("constraint_slope_violation", cid,
                                  QStringLiteral("Ограничение уклона '%1': трасса '%2' имеет уклон %3%% < требуемых %4%%.")
                                      .arg(cid, t, QString::number(actualPct, 'f', 2), QString::number(minSlopePct, 'f', 2)));
                    }
                } else if (segById.contains(tk)) {
                    const AiMepSegment *seg = segById.value(tk);
                    if (!checkSlopeRun({seg->startMm, seg->endMm}, minSlopePct, bidir, actualPct)) {
                        emitError("constraint_slope_violation", cid,
                                  QStringLiteral("Ограничение уклона '%1': участок '%2' имеет уклон %3%% < требуемых %4%%.")
                                      .arg(cid, t, QString::number(actualPct, 'f', 2), QString::number(minSlopePct, 'f', 2)));
                    }
                }
            }
        } else if (kind == QLatin1String("no_clash")) {
            const double cTol = co.value(QStringLiteral("tolerance_mm")).toDouble(0.5);
            QStringList pool;
            if (targets.isEmpty() || (targets.size() == 1 && targets.first() == QLatin1String("*"))) {
                pool = bodies.keys();
                std::sort(pool.begin(), pool.end());
            } else {
                for (const QString &t : targets) {
                    const QString tk = key(t);
                    if (bodies.contains(tk) && !pool.contains(tk)) pool.append(tk);
                }
            }
            for (int i = 0; i < pool.size(); ++i) {
                for (int j = i + 1; j < pool.size(); ++j) {
                    if (boxOverlap3d(bodies.value(pool.at(i)), bodies.value(pool.at(j)), cTol)) {
                        emitError("constraint_no_clash_violation", cid,
                                  QStringLiteral("Обнаружено пересечение (no_clash '%1'): '%2' и '%3'.")
                                      .arg(cid, displayNames.value(pool.at(i)), displayNames.value(pool.at(j))));
                    }
                }
            }
        }
    }
}
