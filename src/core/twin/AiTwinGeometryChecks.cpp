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
