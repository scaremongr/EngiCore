#include "engineering/AiIfcShapeReader.h"

#include <algorithm>
#include <cmath>
#include <numeric>

using namespace AiSolid;

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kMaxDepth = 200; // long chains of clippings are ordinary, endless ones are damaged files

/// Pieces of a circular arc: the chord stays within 2 mm of the arc.
int arcSteps(double radius, double sweep, bool full)
{
    const double step = std::clamp(2.0 * std::acos(std::clamp(1.0 - 0.002 / std::max(radius, 1e-9), -1.0, 1.0)), kPi / 180.0, kPi / 8.0);
    int n = std::max(1, int(std::ceil(std::fabs(sweep) / step - 1e-9)));
    if (full) n = (n + 3) / 4 * 4; // the extreme points stay exact
    return n;
}

double shoelace(const Loop &l)
{
    double s = 0.0;
    for (int i = 1; i + 1 < l.size(); ++i) {
        const AiVec3d a = sub(l.at(i), l.first()), b = sub(l.at(i + 1), l.first());
        s += a.x * b.y - a.y * b.x;
    }
    return 0.5 * s;
}

Loop cleaned(Loop l)
{
    Loop out;
    for (const AiVec3d &p : l) if (out.isEmpty() || length(sub(p, out.last())) > 1e-8) out.append(p);
    while (out.size() > 1 && length(sub(out.first(), out.last())) <= 1e-8) out.removeLast();
    return out;
}

/// Sides and caps between the outline and the same outline moved by `move`.
bool prism(const Loop &outer, const QList<Loop> &holes, const AiVec3d &move, Faces &out)
{
    const bool down = move.z < 0.0;
    auto shifted = [&move](Loop l) { for (AiVec3d &p : l) p = add(p, move); return l; };
    auto reversed = [](Loop l) { std::reverse(l.begin(), l.end()); return l; };
    QList<Loop> topHoles, bottomHoles;
    for (const Loop &h : holes) {
        topHoles.append(shifted(h));
        bottomHoles.append(reversed(h));
    }
    Faces faces;
    bool ok = appendPolygon(shifted(outer), topHoles, faces);
    ok = appendPolygon(reversed(outer), bottomHoles, faces) && ok;
    auto sides = [&](const Loop &l) {
        for (int i = 0; i < l.size(); ++i) {
            const AiVec3d &a = l.at(i), &b = l.at((i + 1) % l.size());
            appendPolygon({a, b, add(b, move), add(a, move)}, {}, faces);
        }
    };
    sides(outer);
    for (const Loop &h : holes) sides(h);
    out.append(down ? flipped(faces) : faces);
    return ok;
}

AiIfcShape failed(const QString &type, const QString &note, AiIfcGeometryAccuracy a = AiIfcGeometryAccuracy::UnsupportedRepresentation)
{
    AiIfcShape s;
    s.accuracy = a;
    s.type = type;
    s.note = note;
    return s;
}

void worsen(AiIfcShape &s, AiIfcGeometryAccuracy a, const QString &note)
{
    if (int(a) <= int(s.accuracy)) return;
    s.accuracy = a;
    s.note = note;
}

bool isCurveOrText(const QString &t)
{
    static const QSet<QString> types{
        QStringLiteral("IFCPOLYLINE"), QStringLiteral("IFCINDEXEDPOLYCURVE"), QStringLiteral("IFCCOMPOSITECURVE"), QStringLiteral("IFCTRIMMEDCURVE"),
        QStringLiteral("IFCCIRCLE"), QStringLiteral("IFCELLIPSE"), QStringLiteral("IFCLINE"), QStringLiteral("IFCGEOMETRICCURVESET"),
        QStringLiteral("IFCTEXTLITERAL"), QStringLiteral("IFCTEXTLITERALWITHEXTENT"), QStringLiteral("IFCANNOTATIONFILLAREA"),
        QStringLiteral("IFCCARTESIANPOINT"), QStringLiteral("IFCDIRECTION"), QStringLiteral("IFCEDGE"), QStringLiteral("IFCVERTEXPOINT"),
        QStringLiteral("IFCGRADIENTCURVE"), QStringLiteral("IFCSEGMENTEDREFERENCECURVE"), QStringLiteral("IFCCURVESEGMENT"),
        QStringLiteral("IFCBSPLINECURVEWITHKNOTS"), QStringLiteral("IFCRATIONALBSPLINECURVEWITHKNOTS")};
    return types.contains(t);
}
} // namespace

double AiIfcShapeReader::Profile::area() const
{
    double a = 0.0;
    for (const ProfileRegion &r : regions) {
        a += r.outer.areaM2;
        for (const Outline &h : r.holes) a -= h.areaM2;
    }
    return a;
}

AiVec3d AiIfcShapeReader::direction(int id, const AiVec3d &fallback, bool *ok) const
{
    AiVec3d d;
    const bool good = m_file.vec3(id, 1.0, d) && length(d) > 1e-12;
    if (ok) *ok = good;
    return good ? normalized(d) : fallback;
}

AiMat4d AiIfcShapeReader::transformOperator(int id) const
{
    // IfcCartesianTransformationOperator2D/3D with one or several scales; the axes may describe a mirror image.
    const AiStepRecord *r = m_file.find(id);
    if (!r) return AiMat4d::identity();
    if (!r->type.startsWith(QLatin1String("IFCCARTESIANTRANSFORMATIONOPERATOR"))) return m_axes.axisPlacement(id);
    const bool flat = r->type.contains(QLatin1String("OPERATOR2D"));
    AiVec3d o;
    m_file.vec3(AiStepFile::ref(r->arg(2)), m_units.length, o);
    bool has1 = false, has2 = false;
    AiVec3d x = direction(AiStepFile::ref(r->arg(0)), {1, 0, 0}, &has1);
    AiVec3d y = direction(AiStepFile::ref(r->arg(1)), {0, 1, 0}, &has2);
    AiVec3d z{0, 0, 1};
    if (flat) {
        if (!has1 && has2) x = {y.y, -y.x, 0};
    } else {
        z = direction(AiStepFile::ref(r->arg(4)), {0, 0, 1});
        if (!has1 && std::fabs(z.x) > 0.999999) x = {0, 1, 0};
        x = normalized(sub(x, mul(z, dot(x, z))), {1, 0, 0});
    }
    y = sub(sub(y, mul(z, dot(y, z))), mul(x, dot(y, x)));
    y = length(y) > 1e-9 ? normalized(y) : cross(z, x);
    bool ok = false;
    double s1 = AiStepFile::number(r->arg(3), 1.0, &ok);
    if (!ok) s1 = 1.0;
    double s2 = s1, s3 = s1;
    if (r->type.endsWith(QLatin1String("NONUNIFORM"))) {
        const double a = AiStepFile::number(r->arg(flat ? 4 : 5), s1, &ok);
        if (ok) s2 = a;
        if (!flat) {
            const double b = AiStepFile::number(r->arg(6), s1, &ok);
            if (ok) s3 = b;
        }
    }
    AiMat4d m;
    const AiVec3d cols[4] = {mul(x, s1), mul(y, s2), mul(z, flat ? 1.0 : s3), o};
    for (int c = 0; c < 4; ++c) {
        m.m[0][c] = cols[c].x;
        m.m[1][c] = cols[c].y;
        m.m[2][c] = cols[c].z;
    }
    return m;
}

// ─── Curves ─────────────────────────────────────────────────────────────────

AiIfcShapeReader::Curve AiIfcShapeReader::conic(const AiStepRecord &r, double from, double sweep, bool full)
{
    Curve c;
    const double a = len(r, 1), b = r.type == QLatin1String("IFCELLIPSE") ? len(r, 2) : a;
    if (a <= 0.0 || b <= 0.0) { c.error = QStringLiteral("invalid_radius"); return c; }
    const AiMat4d m = m_axes.axisPlacement(AiStepFile::ref(r.arg(0)));
    const int n = arcSteps(std::max(a, b), sweep, full);
    for (int i = 0; i <= n; ++i) {
        if (full && i == n) break;
        const double t = from + sweep * i / n;
        c.points.append(m.transformPoint({a * std::cos(t), b * std::sin(t), 0.0}));
    }
    const double d = std::fabs(sweep) / n;
    c.arcArea = n * 0.5 * a * b * (d - std::sin(d)) * (sweep < 0.0 ? -1.0 : 1.0) * m.m[2][2];
    if (r.type == QLatin1String("IFCCIRCLE")) c.lengthM = a * std::fabs(sweep);
    else for (int i = 0; i + (full ? 0 : 1) < c.points.size(); ++i) c.lengthM += length(sub(c.points.at((i + 1) % c.points.size()), c.points.at(i)));
    c.closed = full;
    return c;
}

AiIfcShapeReader::Curve AiIfcShapeReader::trimmed(const AiStepRecord &r, int depth)
{
    Curve c;
    const AiStepRecord *basis = m_file.find(r.arg(0));
    if (!basis) { c.error = QStringLiteral("missing_basis_curve"); return c; }
    const bool preferPoint = r.arg(4).contains(QLatin1String("CARTESIAN"), Qt::CaseInsensitive);
    struct Trim { bool hasParam = false, hasPoint = false; double param = 0.0; AiVec3d point; } t[2];
    for (int k = 0; k < 2; ++k) {
        for (const QString &v : AiStepFile::list(r.arg(1 + k))) {
            if (const int id = AiStepFile::ref(v); id > 0) t[k].hasPoint = m_file.vec3(id, m_units.length, t[k].point);
            else t[k].param = AiStepFile::number(v, 0.0, &t[k].hasParam);
        }
        if (!t[k].hasParam && !t[k].hasPoint) { c.error = QStringLiteral("invalid_trim"); return c; }
    }
    const bool sense = AiStepFile::isTrue(r.arg(3), true);
    if (basis->type == QLatin1String("IFCCIRCLE") || basis->type == QLatin1String("IFCELLIPSE")) {
        const AiMat4d m = m_axes.axisPlacement(AiStepFile::ref(basis->arg(0)));
        const double a = len(*basis, 1), b = basis->type == QLatin1String("IFCELLIPSE") ? len(*basis, 2) : a;
        double ang[2];
        for (int k = 0; k < 2; ++k) {
            if (t[k].hasParam && !(preferPoint && t[k].hasPoint)) {
                ang[k] = t[k].param * m_units.angle;
            } else {
                const AiVec3d q = sub(t[k].point, m.origin());
                ang[k] = std::atan2(dot(q, {m.m[0][1], m.m[1][1], m.m[2][1]}) / b, dot(q, {m.m[0][0], m.m[1][0], m.m[2][0]}) / a);
            }
        }
        double sweep = std::fmod(sense ? ang[1] - ang[0] : ang[0] - ang[1], 2.0 * kPi);
        if (sweep < 1e-9) sweep += 2.0 * kPi;
        const bool full = std::fabs(sweep - 2.0 * kPi) < 1e-9;
        return conic(*basis, ang[0], sense ? sweep : -sweep, full);
    }
    if (basis->type == QLatin1String("IFCLINE")) {
        AiVec3d o;
        m_file.vec3(AiStepFile::ref(basis->arg(0)), m_units.length, o);
        const AiStepRecord *v = m_file.find(basis->arg(1));
        const AiVec3d d = v ? mul(direction(AiStepFile::ref(v->arg(0)), {}), len(*v, 1)) : AiVec3d{};
        for (const Trim &k : t) c.points.append(k.hasPoint && (preferPoint || !k.hasParam) ? k.point : add(o, mul(d, k.param)));
        c.lengthM = length(sub(c.points.at(1), c.points.at(0)));
        if (c.lengthM < 1e-12) c.error = QStringLiteral("invalid_trim");
        return c;
    }
    if (basis->type == QLatin1String("IFCPOLYLINE") && t[0].hasParam && t[1].hasParam) {
        Curve whole = curve(basis->id, depth + 1);
        if (whole.closed) whole.points.append(whole.points.first());
        const double lo = std::max(0.0, std::min(t[0].param, t[1].param)), hi = std::min(double(whole.points.size() - 1), std::max(t[0].param, t[1].param));
        auto at = [&whole](double p) {
            const int i = std::min(int(p), int(whole.points.size()) - 2);
            return add(whole.points.at(i), mul(sub(whole.points.at(i + 1), whole.points.at(i)), p - i));
        };
        if (whole.points.size() < 2 || hi <= lo) { c.error = QStringLiteral("invalid_trim"); return c; }
        c.points.append(at(lo));
        for (int i = int(std::floor(lo)) + 1; i < hi; ++i) c.points.append(whole.points.at(i));
        c.points.append(at(hi));
        if (!sense) std::reverse(c.points.begin(), c.points.end());
        return c;
    }
    c.error = QStringLiteral("unsupported_curve:%1").arg(basis->type);
    return c;
}

AiIfcShapeReader::Curve AiIfcShapeReader::spline(const AiStepRecord &r)
{
    Curve c;
    c.approximate = true;
    const int degree = int(num(r, 0));
    QList<AiVec3d> ctrl;
    for (int id : AiStepFile::refs(r.arg(1))) {
        AiVec3d p;
        if (m_file.vec3(id, m_units.length, p)) ctrl.append(p);
    }
    QList<double> knots, w(ctrl.size(), 1.0);
    const bool withKnots = r.type.endsWith(QLatin1String("WITHKNOTS"));
    if (withKnots) {
        const QStringList mult = AiStepFile::list(r.arg(5)), val = AiStepFile::list(r.arg(6));
        for (int i = 0; i < std::min(mult.size(), val.size()); ++i) {
            for (int k = 0; k < std::min(mult.at(i).toInt(), 64); ++k) knots.append(AiStepFile::number(val.at(i)));
        }
    } else if (ctrl.size() == degree + 1) { // Bezier
        for (int k = 0; k <= degree; ++k) knots.append(0.0);
        for (int k = 0; k <= degree; ++k) knots.append(1.0);
    }
    if (r.type.contains(QLatin1String("RATIONAL"))) {
        const QStringList ws = AiStepFile::list(r.arg(withKnots ? 8 : 5));
        for (int i = 0; i < std::min(ws.size(), w.size()); ++i) w[i] = AiStepFile::number(ws.at(i), 1.0);
    }
    if (degree < 1 || degree > 16 || ctrl.size() <= degree || knots.size() != ctrl.size() + degree + 1) {
        c.error = QStringLiteral("invalid_spline");
        return c;
    }
    auto at = [&](int span, double t) { // de Boor in homogeneous coordinates
        QList<AiVec3d> p;
        QList<double> q;
        for (int j = 0; j <= degree; ++j) {
            const int i = span - degree + j;
            p.append(mul(ctrl.at(i), w.at(i)));
            q.append(w.at(i));
        }
        for (int k = 1; k <= degree; ++k) {
            for (int j = degree; j >= k; --j) {
                const int i = span - degree + j;
                const double den = knots.at(i + degree - k + 1) - knots.at(i);
                const double a = den > 0.0 ? (t - knots.at(i)) / den : 0.0;
                p[j] = add(mul(p.at(j - 1), 1.0 - a), mul(p.at(j), a));
                q[j] = q.at(j - 1) * (1.0 - a) + q.at(j) * a;
            }
        }
        return mul(p.at(degree), std::fabs(q.at(degree)) > 1e-12 ? 1.0 / q.at(degree) : 1.0);
    };
    for (int span = degree; span < ctrl.size(); ++span) {
        const double t0 = knots.at(span), t1 = knots.at(span + 1);
        if (t1 <= t0) continue;
        const int n = degree == 1 ? 1 : 12;
        for (int i = c.points.isEmpty() ? 0 : 1; i <= n; ++i) c.points.append(at(span, t0 + (t1 - t0) * i / n));
    }
    return c;
}

AiIfcShapeReader::Curve AiIfcShapeReader::curve(int id, int depth)
{
    Curve c;
    const AiStepRecord *r = m_file.find(id);
    if (!r) { c.error = QStringLiteral("missing_curve"); return c; }
    if (depth > kMaxDepth) { c.error = QStringLiteral("curve_depth_limit"); return c; }
    const QString &t = r->type;
    if (t == QLatin1String("IFCPOLYLINE")) {
        for (int pid : AiStepFile::refs(r->arg(0))) {
            AiVec3d p;
            if (!m_file.vec3(pid, m_units.length, p)) { c.error = QStringLiteral("invalid_point"); return c; }
            c.points.append(p);
        }
    } else if (t == QLatin1String("IFCINDEXEDPOLYCURVE")) {
        const AiStepRecord *pl = m_file.find(r->arg(0));
        QList<AiVec3d> pts;
        for (const QString &tuple : pl ? AiStepFile::list(pl->arg(0)) : QStringList{}) {
            const QStringList v = AiStepFile::list(tuple);
            if (v.size() < 2) continue;
            pts.append({AiStepFile::number(v.at(0)) * m_units.length, AiStepFile::number(v.at(1)) * m_units.length,
                        v.size() > 2 ? AiStepFile::number(v.at(2)) * m_units.length : 0.0});
        }
        if (AiStepFile::isNull(r->arg(1))) c.points = pts;
        else for (const QString &seg : AiStepFile::list(r->arg(1))) {
            QList<AiVec3d> p;
            for (const QString &i : AiStepFile::list(AiStepFile::unwrap(seg))) {
                const int k = i.trimmed().toInt() - 1;
                if (k < 0 || k >= pts.size()) { c.error = QStringLiteral("invalid_point_index"); return c; }
                p.append(pts.at(k));
            }
            const bool arc = seg.trimmed().startsWith(QLatin1String("IFCARCINDEX"), Qt::CaseInsensitive) && p.size() == 3;
            const AiVec3d e1 = arc ? sub(p.at(1), p.at(0)) : AiVec3d{}, e2 = arc ? sub(p.at(2), p.at(0)) : AiVec3d{};
            const AiVec3d n = cross(e1, e2);
            if (!arc || dot(n, n) < 1e-18 * dot(e2, e2)) { c.points.append(p); continue; }
            // Circle through three points; a -> b -> c is counter-clockwise about n.
            const AiVec3d toCentre = mul(add(mul(cross(n, e1), dot(e2, e2)), mul(cross(e2, n), dot(e1, e1))), 0.5 / dot(n, n));
            const AiVec3d centre = add(p.at(0), toCentre), x = mul(toCentre, -1.0), axis = normalized(n), y = cross(axis, x);
            const double radius = length(x), rr = radius * radius;
            const AiVec3d q = sub(p.at(2), centre);
            double sweep = std::atan2(dot(q, y) / rr, dot(q, x) / rr);
            if (sweep <= 0.0) sweep += 2.0 * kPi;
            const int steps = arcSteps(radius, sweep, false);
            for (int i = 0; i <= steps; ++i) {
                const double a = sweep * i / steps;
                c.points.append(i == steps ? p.at(2) : add(centre, add(mul(x, std::cos(a)), mul(y, std::sin(a)))));
            }
            const double d = sweep / steps;
            c.arcArea += steps * 0.5 * rr * (d - std::sin(d)) * axis.z;
            c.lengthM += radius * (sweep - 2.0 * steps * std::sin(0.5 * d)); // added to the length of the chords below
        }
    } else if (t == QLatin1String("IFCCIRCLE") || t == QLatin1String("IFCELLIPSE")) {
        c = conic(*r, 0.0, 2.0 * kPi, true);
        return c;
    } else if (t == QLatin1String("IFCTRIMMEDCURVE")) {
        c = trimmed(*r, depth);
        if (!c.error.isEmpty() || c.closed) return c;
        if (c.lengthM > 0.0) {
            for (int i = 0; i + 1 < c.points.size(); ++i) c.lengthM -= length(sub(c.points.at(i + 1), c.points.at(i)));
        }
    } else if (t == QLatin1String("IFCCOMPOSITECURVE") || t == QLatin1String("IFCBOUNDARYCURVE") || t == QLatin1String("IFCOUTERBOUNDARYCURVE") ||
               t == QLatin1String("IFC2DCOMPOSITECURVE")) {
        for (int sid : AiStepFile::refs(r->arg(0))) {
            const AiStepRecord *s = m_file.find(sid);
            if (!s || !s->type.contains(QLatin1String("COMPOSITECURVESEGMENT"))) {
                c.error = QStringLiteral("unsupported_curve:%1").arg(s ? s->type : QStringLiteral("missing_segment"));
                return c;
            }
            Curve part = curve(AiStepFile::ref(s->arg(2)), depth + 1);
            if (!part.error.isEmpty()) return part;
            if (part.closed) part.points.append(part.points.first());
            if (!AiStepFile::isTrue(s->arg(1), true)) {
                std::reverse(part.points.begin(), part.points.end());
                part.arcArea = -part.arcArea;
            }
            double chords = 0.0;
            for (int i = 0; i + 1 < part.points.size(); ++i) chords += length(sub(part.points.at(i + 1), part.points.at(i)));
            c.points.append(part.points);
            c.arcArea += part.arcArea;
            c.lengthM += part.lengthM - chords;
            c.approximate = c.approximate || part.approximate;
        }
    } else if (t.contains(QLatin1String("BSPLINECURVE")) || t.contains(QLatin1String("BEZIERCURVE"))) {
        c = spline(*r);
        if (!c.error.isEmpty()) return c;
    } else {
        c.error = QStringLiteral("unsupported_curve:%1").arg(t);
        return c;
    }
    // One place for repeated points, closing and the length: c.lengthM holds the excess of the arcs over their chords.
    Loop pts;
    for (const AiVec3d &p : std::as_const(c.points)) if (pts.isEmpty() || length(sub(p, pts.last())) > 1e-7) pts.append(p);
    for (int i = 0; i + 1 < pts.size(); ++i) c.lengthM += length(sub(pts.at(i + 1), pts.at(i)));
    if (pts.size() > 2 && length(sub(pts.first(), pts.last())) < 1e-5) {
        pts.removeLast();
        c.closed = true;
    }
    c.points = pts;
    if (pts.size() < 2) c.error = QStringLiteral("empty_curve");
    return c;
}

// ─── Profiles ───────────────────────────────────────────────────────────────

AiIfcShapeReader::Outline AiIfcShapeReader::outline(const Curve &c) const
{
    Outline o;
    o.loop = c.points;
    const double a = shoelace(o.loop) + c.arcArea;
    if (a < 0.0) std::reverse(o.loop.begin(), o.loop.end());
    o.areaM2 = std::fabs(a);
    return o;
}

AiIfcShapeReader::Outline AiIfcShapeReader::roundedOutline(const Loop &in, const QList<double> &radii) const
{
    Curve c;
    const int n = in.size();
    for (int i = 0; i < n; ++i) {
        const AiVec3d &p = in.at(i);
        const double r = i < radii.size() ? radii.at(i) : 0.0;
        const AiVec3d a = sub(in.at((i + n - 1) % n), p), b = sub(in.at((i + 1) % n), p);
        const AiVec3d ua = normalized(a), ub = normalized(b);
        const double half = 0.5 * std::acos(std::clamp(dot(ua, ub), -1.0, 1.0));
        if (r <= 1e-9 || half < 1e-6 || half > 0.5 * kPi - 1e-6) { c.points.append(p); continue; }
        const double t = std::min({r / std::tan(half), length(a), length(b)}), rad = t * std::tan(half);
        const AiVec3d centre = add(p, mul(normalized(add(ua, ub)), rad / std::sin(half)));
        const AiVec3d from = sub(add(p, mul(ua, t)), centre);
        const double turn = cross(ua, ub).z < 0.0 ? 1.0 : -1.0; // counter-clockwise at convex corners
        const double sweep = turn * (kPi - 2.0 * half);
        const int steps = arcSteps(rad, sweep, false);
        for (int k = 0; k <= steps; ++k) {
            const double ang = sweep * k / steps, cs = std::cos(ang), sn = std::sin(ang);
            c.points.append(add(centre, {from.x * cs - from.y * sn, from.x * sn + from.y * cs, 0.0}));
        }
        const double d = std::fabs(sweep) / steps;
        c.arcArea += turn * steps * 0.5 * rad * rad * (d - std::sin(d));
    }
    c.points = cleaned(c.points);
    return outline(c);
}

AiIfcShapeReader::Profile AiIfcShapeReader::profile(int id, int depth)
{
    Profile p;
    const AiStepRecord *rec = m_file.find(id);
    if (!rec || depth > 20) { p.error = QStringLiteral("missing_profile"); return p; }
    const AiStepRecord &r = *rec;
    const QString &t = r.type;

    if (t == QLatin1String("IFCARBITRARYCLOSEDPROFILEDEF") || t == QLatin1String("IFCARBITRARYPROFILEDEFWITHVOIDS")) {
        const Curve outer = curve(AiStepFile::ref(r.arg(2)));
        if (!outer.error.isEmpty()) { p.error = outer.error; return p; }
        p.approximate = outer.approximate;
        ProfileRegion reg{outline(outer), {}};
        if (t.endsWith(QLatin1String("WITHVOIDS"))) {
            for (int hid : AiStepFile::refs(r.arg(3))) {
                const Curve h = curve(hid);
                if (!h.error.isEmpty()) { p.error = h.error; return p; }
                p.approximate = p.approximate || h.approximate;
                reg.holes.append(outline(h));
            }
        }
        if (reg.outer.loop.size() < 3 || reg.outer.areaM2 <= 1e-12) p.error = QStringLiteral("empty_profile");
        p.regions.append(reg);
        return p;
    }
    if (t == QLatin1String("IFCCOMPOSITEPROFILEDEF")) {
        for (int pid : AiStepFile::refs(r.arg(2))) {
            const Profile part = profile(pid, depth + 1);
            if (!part.error.isEmpty()) return part;
            p.regions.append(part.regions);
            p.approximate = p.approximate || part.approximate;
        }
        if (p.regions.isEmpty()) p.error = QStringLiteral("empty_profile");
        return p;
    }
    if (t == QLatin1String("IFCDERIVEDPROFILEDEF") || t == QLatin1String("IFCMIRROREDPROFILEDEF")) {
        p = profile(AiStepFile::ref(r.arg(2)), depth + 1);
        AiMat4d m;
        if (t == QLatin1String("IFCMIRROREDPROFILEDEF")) m.m[0][0] = -1.0; // about the Y axis
        else m = transformOperator(AiStepFile::ref(r.arg(3)));
        const double det = m.m[0][0] * m.m[1][1] - m.m[0][1] * m.m[1][0];
        auto move = [&](Outline &o) {
            for (AiVec3d &q : o.loop) q = m.transformPoint(q);
            if (det < 0.0) std::reverse(o.loop.begin(), o.loop.end());
            o.areaM2 *= std::fabs(det);
        };
        for (ProfileRegion &reg : p.regions) { move(reg.outer); for (Outline &h : reg.holes) move(h); }
        return p;
    }

    // Parameterized profiles: outlines about the centre, then the position.
    QList<Outline> loops; // the first one is the outer outline
    auto L = [&](int i) { return len(r, i); };
    auto rect = [this](double x, double y, double rad) {
        return roundedOutline({{-x / 2, -y / 2, 0}, {x / 2, -y / 2, 0}, {x / 2, y / 2, 0}, {-x / 2, y / 2, 0}}, {rad, rad, rad, rad});
    };
    auto circle = [](double rad) {
        Curve c;
        const int n = arcSteps(rad, 2.0 * kPi, true);
        for (int i = 0; i < n; ++i) c.points.append({rad * std::cos(2.0 * kPi * i / n), rad * std::sin(2.0 * kPi * i / n), 0.0});
        return Outline{c.points, kPi * rad * rad};
    };
    bool valid = true;
    double slope = 0.0;
    if (t == QLatin1String("IFCRECTANGLEPROFILEDEF")) {
        valid = L(3) > 0 && L(4) > 0;
        if (valid) loops.append(rect(L(3), L(4), 0.0));
    } else if (t == QLatin1String("IFCROUNDEDRECTANGLEPROFILEDEF")) {
        valid = L(3) > 0 && L(4) > 0 && L(5) >= 0 && 2 * L(5) <= std::min(L(3), L(4)) + 1e-9;
        if (valid) loops.append(rect(L(3), L(4), L(5)));
    } else if (t == QLatin1String("IFCRECTANGLEHOLLOWPROFILEDEF")) {
        const double x = L(3), y = L(4), w = L(5);
        valid = x > 0 && y > 0 && w > 0 && 2 * w < std::min(x, y);
        if (valid) { loops.append(rect(x, y, L(7))); loops.append(rect(x - 2 * w, y - 2 * w, L(6))); }
    } else if (t == QLatin1String("IFCCIRCLEPROFILEDEF")) {
        valid = L(3) > 0;
        if (valid) loops.append(circle(L(3)));
    } else if (t == QLatin1String("IFCCIRCLEHOLLOWPROFILEDEF")) {
        valid = L(3) > 0 && L(4) > 0 && L(4) < L(3);
        if (valid) { loops.append(circle(L(3))); loops.append(circle(L(3) - L(4))); }
    } else if (t == QLatin1String("IFCELLIPSEPROFILEDEF")) {
        valid = L(3) > 0 && L(4) > 0;
        if (valid) {
            Outline o = circle(std::max(L(3), L(4)));
            const double k = std::max(L(3), L(4));
            for (AiVec3d &q : o.loop) q = {q.x * L(3) / k, q.y * L(4) / k, 0.0};
            o.areaM2 = kPi * L(3) * L(4);
            loops.append(o);
        }
    } else if (t == QLatin1String("IFCTRAPEZIUMPROFILEDEF")) {
        const double b = L(3), top = L(4), y = L(5), off = L(6);
        valid = b > 0 && top > 0 && y > 0;
        if (valid) loops.append(roundedOutline({{-b / 2, -y / 2, 0}, {b / 2, -y / 2, 0}, {off + top - b / 2, y / 2, 0}, {off - b / 2, y / 2, 0}}, {}));
    } else if (t == QLatin1String("IFCISHAPEPROFILEDEF") || t == QLatin1String("IFCASYMMETRICISHAPEPROFILEDEF")) {
        const bool asym = t.contains(QLatin1String("ASYMMETRIC"));
        const double w = L(3) / 2, d = L(4) / 2, web = L(5) / 2, f = L(6), rad = L(7);
        const double w2 = asym ? L(8) / 2 : w, f2 = asym && L(9) > 0 ? L(9) : f, rad2 = asym ? L(10) : rad;
        const double e1 = asym ? L(11) : L(8), e2 = asym ? L(13) : L(8);
        slope = asym ? num(r, 12) + num(r, 14) : num(r, 9);
        valid = w > web && w2 > web && web > 0 && f > 0 && f + f2 < 2 * d;
        if (valid) loops.append(roundedOutline({{-w, -d, 0}, {w, -d, 0}, {w, -d + f, 0}, {web, -d + f, 0}, {web, d - f2, 0}, {w2, d - f2, 0}, {w2, d, 0},
                                                {-w2, d, 0}, {-w2, d - f2, 0}, {-web, d - f2, 0}, {-web, -d + f, 0}, {-w, -d + f, 0}},
                                               {0, 0, e1, rad, rad2, e2, 0, 0, e2, rad2, rad, e1}));
    } else if (t == QLatin1String("IFCLSHAPEPROFILEDEF")) {
        const double d = L(3) / 2, w = L(4) > 0 ? L(4) / 2 : d, th = L(5), rad = L(6), e = L(7);
        slope = num(r, 8);
        valid = d > 0 && th > 0 && th < 2 * std::min(d, w);
        if (valid) loops.append(roundedOutline({{-w, -d, 0}, {w, -d, 0}, {w, -d + th, 0}, {-w + th, -d + th, 0}, {-w + th, d, 0}, {-w, d, 0}},
                                               {0, 0, e, rad, e, 0}));
    } else if (t == QLatin1String("IFCTSHAPEPROFILEDEF")) {
        const double d = L(3) / 2, w = L(4) / 2, web = L(5) / 2, f = L(6), rad = L(7), e = L(8), we = L(9);
        slope = num(r, 10) + num(r, 11);
        valid = d > 0 && web > 0 && w > web && f > 0 && f < 2 * d;
        if (valid) loops.append(roundedOutline({{-web, -d, 0}, {web, -d, 0}, {web, d - f, 0}, {w, d - f, 0}, {w, d, 0}, {-w, d, 0}, {-w, d - f, 0}, {-web, d - f, 0}},
                                               {we, we, rad, e, 0, 0, e, rad}));
    } else if (t == QLatin1String("IFCUSHAPEPROFILEDEF")) {
        const double d = L(3) / 2, w = L(4) / 2, web = L(5), f = L(6), rad = L(7), e = L(8);
        slope = num(r, 9);
        valid = d > 0 && web > 0 && web < 2 * w && f > 0 && f < d;
        if (valid) loops.append(roundedOutline({{-w, -d, 0}, {w, -d, 0}, {w, -d + f, 0}, {-w + web, -d + f, 0}, {-w + web, d - f, 0}, {w, d - f, 0}, {w, d, 0}, {-w, d, 0}},
                                               {0, 0, e, rad, rad, e, 0, 0}));
    } else if (t == QLatin1String("IFCCSHAPEPROFILEDEF")) {
        const double d = L(3) / 2, w = L(4) / 2, th = L(5), g = L(6), rad = L(7), out = rad > 0 ? rad + th : 0.0;
        valid = d > th && w > th && th > 0 && g > th && g < d;
        if (valid) loops.append(roundedOutline({{-w, -d, 0}, {w, -d, 0}, {w, -d + g, 0}, {w - th, -d + g, 0}, {w - th, -d + th, 0}, {-w + th, -d + th, 0},
                                                {-w + th, d - th, 0}, {w - th, d - th, 0}, {w - th, d - g, 0}, {w, d - g, 0}, {w, d, 0}, {-w, d, 0}},
                                               {out, out, 0, 0, rad, rad, rad, rad, 0, 0, out, out}));
    } else if (t == QLatin1String("IFCZSHAPEPROFILEDEF")) {
        const double d = L(3) / 2, web = L(5) / 2, x = L(4) - web, f = L(6), rad = L(7), e = L(8);
        valid = d > 0 && web > 0 && x > web && f > 0 && f < 2 * d;
        if (valid) loops.append(roundedOutline({{-web, -d, 0}, {x, -d, 0}, {x, -d + f, 0}, {web, -d + f, 0}, {web, d, 0}, {-x, d, 0}, {-x, d - f, 0}, {-web, d - f, 0}},
                                               {0, 0, e, rad, 0, 0, e, rad}));
    } else {
        p.error = QStringLiteral("unsupported_profile:%1").arg(t);
        return p;
    }
    if (!valid) {
        p.error = QStringLiteral("invalid_profile_dimensions:%1").arg(t);
        return p;
    }
    p.approximate = std::fabs(slope) > 1e-9; // the taper of rolled flanges is not modelled
    const AiMat4d m = m_axes.axisPlacement(AiStepFile::ref(r.arg(2)));
    for (Outline &o : loops) for (AiVec3d &q : o.loop) q = m.transformPoint(q);
    p.regions.append(ProfileRegion{loops.first(), loops.mid(1)});
    return p;
}

// ─── Solids ─────────────────────────────────────────────────────────────────

AiIfcShape AiIfcShapeReader::extruded(const AiStepRecord &r)
{
    const Profile p = profile(AiStepFile::ref(r.arg(0)));
    if (!p.error.isEmpty()) return failed(r.type, p.error);
    bool hasDir = false;
    const AiVec3d dir = direction(AiStepFile::ref(r.arg(2)), {0, 0, 1}, &hasDir);
    const double depth = len(r, 3);
    if (depth <= 0.0 || !hasDir || std::fabs(dir.z) < 1e-9) return failed(r.type, QStringLiteral("invalid_extrusion_depth_or_direction"));
    const AiVec3d move = mul(dir, depth);

    AiIfcShape s;
    s.type = r.type;
    s.accuracy = AiIfcGeometryAccuracy::ExactSubset;
    s.note = QStringLiteral("exact_extruded_area_solid");
    bool ok = true;
    if (r.type == QLatin1String("IFCEXTRUDEDAREASOLIDTAPERED")) {
        const Profile end = profile(AiStepFile::ref(r.arg(4)));
        if (!end.error.isEmpty()) return failed(r.type, end.error);
        const bool same = p.regions.size() == 1 && end.regions.size() == 1 && p.regions.first().holes.size() == end.regions.first().holes.size();
        QList<QPair<Loop, Loop>> pairs;
        if (same) {
            pairs.append(qMakePair(p.regions.first().outer.loop, end.regions.first().outer.loop));
            for (int i = 0; i < p.regions.first().holes.size(); ++i) pairs.append(qMakePair(p.regions.first().holes.at(i).loop, end.regions.first().holes.at(i).loop));
        }
        for (const auto &pr : pairs) if (pr.first.size() != pr.second.size()) pairs.clear();
        if (pairs.isEmpty()) return failed(r.type, QStringLiteral("tapered_profiles_differ"));
        QList<Loop> bottom, top;
        for (int k = 0; k < pairs.size(); ++k) {
            Loop a = pairs.at(k).first, b = pairs.at(k).second;
            if (k > 0) { std::reverse(a.begin(), a.end()); std::reverse(b.begin(), b.end()); }
            for (AiVec3d &q : b) q = add(q, move);
            for (int i = 0; i < a.size(); ++i) {
                const int j = (i + 1) % a.size();
                appendPolygon({a.at(i), a.at(j), b.at(j), b.at(i)}, {}, s.faces);
            }
            top.append(b);
            std::reverse(a.begin(), a.end());
            bottom.append(a);
        }
        ok = appendPolygon(top.first(), top.mid(1), s.faces);
        ok = appendPolygon(bottom.first(), bottom.mid(1), s.faces) && ok;
        if (dir.z < 0.0) s.faces = flipped(s.faces);
        s.volumeM3 = AiSolid::volume(s.faces);
        s.note = QStringLiteral("exact_tapered_solid");
    } else {
        for (const ProfileRegion &reg : p.regions) {
            QList<Loop> holes;
            for (const Outline &h : reg.holes) { Loop l = h.loop; std::reverse(l.begin(), l.end()); holes.append(l); }
            ok = prism(reg.outer.loop, holes, move, s.faces) && ok;
        }
        s.volumeM3 = p.area() * depth * std::fabs(dir.z);
    }
    s.faces = transformed(s.faces, m_axes.axisPlacement(AiStepFile::ref(r.arg(1))));
    if (p.approximate) worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("profile_approximated_by_chords"));
    if (!ok) worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("self_intersecting_profile"));
    return s;
}

AiIfcShape AiIfcShapeReader::revolved(const AiStepRecord &r)
{
    const Profile p = profile(AiStepFile::ref(r.arg(0)));
    if (!p.error.isEmpty()) return failed(r.type, p.error);
    const AiStepRecord *ax = m_file.find(r.arg(2));
    AiVec3d o;
    if (!ax || !m_file.vec3(AiStepFile::ref(ax->arg(0)), m_units.length, o)) return failed(r.type, QStringLiteral("invalid_revolution_axis"));
    const AiVec3d d = direction(AiStepFile::ref(ax->arg(1)), {0, 0, 1});
    const double angle = std::min(num(r, 3) * m_units.angle, 2.0 * kPi);
    if (angle <= 1e-9 || std::fabs(d.z) > 1e-6) return failed(r.type, QStringLiteral("invalid_revolution_axis"));
    const bool full = angle > 2.0 * kPi - 1e-6;
    const AiVec3d side{-d.y, d.x, 0.0}; // distance from the axis in the plane of the profile

    double maxR = 0.0, lo = 0.0, hi = 0.0, moment = 0.0, polyArea = 0.0;
    QList<Loop> all;
    for (const ProfileRegion &reg : p.regions) {
        all.append(reg.outer.loop);
        for (const Outline &h : reg.holes) all.append(h.loop);
        auto add1 = [&](const Loop &l, double sign) {
            for (int i = 1; i + 1 < l.size(); ++i) {
                const AiVec3d &a = l.at(0), &b = l.at(i), &c = l.at(i + 1);
                const double tri = 0.5 * cross(sub(b, a), sub(c, a)).z * sign;
                polyArea += tri;
                moment += tri * dot(side, sub(mul(add(a, add(b, c)), 1.0 / 3.0), o));
            }
        };
        add1(reg.outer.loop, 1.0);
        for (const Outline &h : reg.holes) add1(h.loop, -1.0);
    }
    for (const Loop &l : all) for (const AiVec3d &q : l) {
        const double t = dot(side, sub(q, o));
        lo = std::min(lo, t);
        hi = std::max(hi, t);
        maxR = std::max(maxR, std::fabs(t));
    }
    if (lo < -1e-6 && hi > 1e-6) return failed(r.type, QStringLiteral("profile_crosses_revolution_axis"));

    const int n = std::max(full ? 8 : 1, arcSteps(maxR, angle, full));
    auto rotated = [&](const AiVec3d &q, int k) {
        const double a = angle * k / n, cs = std::cos(a), sn = std::sin(a);
        const AiVec3d v = sub(q, o);
        return add(o, add(add(mul(v, cs), mul(cross(d, v), sn)), mul(d, dot(d, v) * (1.0 - cs))));
    };
    AiIfcShape s;
    s.type = r.type;
    s.accuracy = AiIfcGeometryAccuracy::ExactSubset;
    s.note = QStringLiteral("exact_revolved_area_solid");
    bool ok = true;
    for (const ProfileRegion &reg : p.regions) {
        QList<Loop> loops{reg.outer.loop};
        for (const Outline &h : reg.holes) { Loop l = h.loop; std::reverse(l.begin(), l.end()); loops.append(l); }
        Faces faces;
        for (const Loop &l : loops) for (int k = 0; k < n; ++k) for (int i = 0; i < l.size(); ++i) {
            const AiVec3d &a = l.at(i), &b = l.at((i + 1) % l.size());
            const int k2 = full ? (k + 1) % n : k + 1;
            appendPolygon({rotated(b, k), rotated(a, k), rotated(a, k2), rotated(b, k2)}, {}, faces);
        }
        if (!full) {
            QList<Loop> end, start;
            for (const Loop &l : loops) {
                Loop e, b;
                for (const AiVec3d &q : l) { e.append(rotated(q, n)); b.prepend(q); }
                end.append(e);
                start.append(b);
            }
            // The profile starts along its normal or against it, depending on the side of the axis.
            const bool forward = moment > 0.0;
            Faces caps;
            ok = appendPolygon(start.first(), start.mid(1), caps) && ok;
            ok = appendPolygon(end.first(), end.mid(1), caps) && ok;
            // Sides built as (b, a, a', b') look outwards when the profile moves backwards, the caps when it moves forwards.
            faces = forward ? flipped(faces) + caps : faces + flipped(caps);
        }
        if (AiSolid::volume(faces) < 0.0) faces = flipped(faces);
        s.faces.append(faces);
    }
    s.volumeM3 = angle * std::fabs(moment) * (polyArea > 0.0 ? p.area() / polyArea : 1.0);
    s.faces = transformed(s.faces, m_axes.axisPlacement(AiStepFile::ref(r.arg(1))));
    if (p.approximate) worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("profile_approximated_by_chords"));
    if (!ok) worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("self_intersecting_profile"));
    return s;
}

AiIfcShape AiIfcShapeReader::sweptDisk(const AiStepRecord &r)
{
    Curve c = curve(AiStepFile::ref(r.arg(0)));
    if (!c.error.isEmpty()) return failed(r.type, c.error);
    const double R = len(r, 1), ri = len(r, 2);
    if (R <= 0.0 || ri >= R) return failed(r.type, QStringLiteral("invalid_radius"));
    AiIfcShape s;
    s.type = r.type;
    s.accuracy = AiIfcGeometryAccuracy::ExactSubset;
    s.note = QStringLiteral("exact_swept_disk_solid");
    if (c.approximate) worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("directrix_approximated_by_chords"));
    if (r.type.endsWith(QLatin1String("POLYGONAL")) && len(r, 5) > 0.0)
        worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("directrix_fillet_ignored"));

    bool h0 = false, h1 = false;
    const double p0 = AiStepFile::number(r.arg(3), 0.0, &h0), p1 = AiStepFile::number(r.arg(4), 0.0, &h1);
    const AiStepRecord *dr = m_file.find(r.arg(0));
    if ((h0 || h1) && dr && dr->type == QLatin1String("IFCPOLYLINE") && !c.closed) {
        const int segments = c.points.size() - 1;
        const double a = h0 ? std::clamp(p0, 0.0, double(segments)) : 0.0, b = h1 ? std::clamp(p1, 0.0, double(segments)) : segments;
        auto at = [&c](double t) {
            const int i = std::min(int(t), int(c.points.size()) - 2);
            return add(c.points.at(i), mul(sub(c.points.at(i + 1), c.points.at(i)), t - i));
        };
        if (b > a && (a > 0.0 || b < segments)) {
            Loop l{at(a)};
            for (int i = int(std::floor(a)) + 1; i < b; ++i) l.append(c.points.at(i));
            l.append(at(b));
            c.points = l;
            c.lengthM = 0.0;
            for (int i = 0; i + 1 < l.size(); ++i) c.lengthM += length(sub(l.at(i + 1), l.at(i)));
        }
    }

    const Loop &pts = c.points;
    const int n = pts.size(), sides = arcSteps(R, 2.0 * kPi, true), segs = c.closed ? n : n - 1;
    QList<AiVec3d> dirs;
    for (int i = 0; i < segs; ++i) dirs.append(normalized(sub(pts.at((i + 1) % n), pts.at(i))));
    const AiVec3d d0 = dirs.first(), first = c.closed ? normalized(add(dirs.last(), d0), d0) : d0;
    const AiVec3d u = normalized(std::fabs(d0.z) < 0.9 ? cross({0, 0, 1}, d0) : cross({1, 0, 0}, d0)), v = cross(d0, u);
    auto tube = [&](double rad, Faces &faces, Loop &startRing, Loop &endRing) {
        auto onto = [](const AiVec3d &q, const AiVec3d &dir, const AiVec3d &at, const AiVec3d &nrm) {
            return add(q, mul(dir, dot(sub(at, q), nrm) / dot(dir, nrm)));
        };
        Loop ring;
        for (int k = 0; k < sides; ++k) {
            const double a = 2.0 * kPi * k / sides;
            ring.append(onto(add(pts.first(), add(mul(u, rad * std::cos(a)), mul(v, rad * std::sin(a)))), d0, pts.first(), first));
        }
        startRing = ring;
        for (int i = 0; i < segs; ++i) {
            const bool last = i + 1 == segs;
            const AiVec3d nrm = last ? (c.closed ? first : dirs.at(i)) : normalized(add(dirs.at(i), dirs.at(i + 1)), {});
            if (std::fabs(dot(nrm, dirs.at(i))) < 0.05) return false; // the pipe turns back on itself
            Loop next;
            for (const AiVec3d &q : std::as_const(ring)) next.append(onto(q, dirs.at(i), pts.at((i + 1) % n), nrm));
            for (int k = 0; k < sides; ++k) {
                const int j = (k + 1) % sides;
                appendPolygon({ring.at(k), ring.at(j), next.at(j), next.at(k)}, {}, faces);
            }
            ring = next;
        }
        endRing = ring;
        return !c.closed || length(sub(startRing.first(), endRing.first())) < 1e-5; // a ring in space may end up twisted
    };
    Loop a0, a1, b0, b1;
    Faces outer, inner;
    if (!tube(R, outer, a0, a1) || (ri > 0.0 && !tube(ri, inner, b0, b1))) return failed(r.type, QStringLiteral("unsupported_directrix_shape"));
    s.faces = outer + flipped(inner);
    if (!c.closed) {
        std::reverse(a0.begin(), a0.end());
        std::reverse(b1.begin(), b1.end());
        appendPolygon(a0, ri > 0.0 ? QList<Loop>{b0} : QList<Loop>{}, s.faces);
        appendPolygon(a1, ri > 0.0 ? QList<Loop>{b1} : QList<Loop>{}, s.faces);
    }
    s.volumeM3 = kPi * (R * R - ri * ri) * c.lengthM;
    return s;
}

AiIfcShape AiIfcShapeReader::primitive(const AiStepRecord &r)
{
    AiIfcShape s;
    s.type = r.type;
    s.accuracy = AiIfcGeometryAccuracy::ExactSubset;
    s.note = QStringLiteral("exact_csg_primitive");
    const double a = len(r, 1), b = len(r, 2), c = len(r, 3);
    auto ring = [](double rad, double z) {
        Loop l;
        const int n = arcSteps(rad, 2.0 * kPi, true);
        for (int i = 0; i < n; ++i) l.append({rad * std::cos(2.0 * kPi * i / n), rad * std::sin(2.0 * kPi * i / n), z});
        return l;
    };
    auto cone = [&s](Loop base, const AiVec3d &top) {
        for (int i = 0; i < base.size(); ++i) appendPolygon({base.at(i), base.at((i + 1) % base.size()), top}, {}, s.faces);
        std::reverse(base.begin(), base.end());
        appendPolygon(base, {}, s.faces);
    };
    bool valid = a > 0.0;
    if (r.type == QLatin1String("IFCBLOCK")) {
        valid = valid && b > 0.0 && c > 0.0;
        if (valid) prism({{0, 0, 0}, {a, 0, 0}, {a, b, 0}, {0, b, 0}}, {}, {0, 0, c}, s.faces);
        s.volumeM3 = a * b * c;
    } else if (r.type == QLatin1String("IFCRECTANGULARPYRAMID")) {
        valid = valid && b > 0.0 && c > 0.0;
        if (valid) cone({{0, 0, 0}, {a, 0, 0}, {a, b, 0}, {0, b, 0}}, {a / 2, b / 2, c});
        s.volumeM3 = a * b * c / 3.0;
    } else if (r.type == QLatin1String("IFCRIGHTCIRCULARCYLINDER")) {
        valid = valid && b > 0.0;
        if (valid) prism(ring(b, 0.0), {}, {0, 0, a}, s.faces);
        s.volumeM3 = kPi * b * b * a;
    } else if (r.type == QLatin1String("IFCRIGHTCIRCULARCONE")) {
        valid = valid && b > 0.0;
        if (valid) cone(ring(b, 0.0), {0, 0, a});
        s.volumeM3 = kPi * b * b * a / 3.0;
    } else { // IFCSPHERE
        const int n = valid ? arcSteps(a, 2.0 * kPi, true) : 0, half = n / 2;
        auto at = [&](int i, int k) {
            const double t = kPi * i / half, f = 2.0 * kPi * k / n;
            return AiVec3d{a * std::sin(t) * std::cos(f), a * std::sin(t) * std::sin(f), i == half ? -a : a * std::cos(t)};
        };
        for (int i = 0; i < half; ++i) for (int k = 0; k < n; ++k) {
            const int j = (k + 1) % n;
            if (i == 0) appendPolygon({{0, 0, a}, at(1, k), at(1, j)}, {}, s.faces);
            else if (i + 1 == half) appendPolygon({at(i, k), {0, 0, -a}, at(i, j)}, {}, s.faces);
            else appendPolygon({at(i, k), at(i + 1, k), at(i + 1, j), at(i, j)}, {}, s.faces);
        }
        s.volumeM3 = 4.0 / 3.0 * kPi * a * a * a;
    }
    if (!valid) return failed(r.type, QStringLiteral("invalid_dimensions"));
    s.faces = transformed(s.faces, m_axes.axisPlacement(AiStepFile::ref(r.arg(0))));
    return s;
}

AiIfcShape AiIfcShapeReader::fromLoops(QList<QList<Loop>> fs, const QString &type) const
{
    AiIfcShape s;
    s.type = type;
    s.accuracy = AiIfcGeometryAccuracy::ExactSubset;
    s.note = QStringLiteral("exact_closed_mesh");
    s.closed = closeAndOrient(fs);
    bool ok = true;
    for (const QList<Loop> &f : std::as_const(fs)) if (!f.isEmpty()) ok = appendPolygon(f.first(), f.mid(1), s.faces) && ok;
    if (s.faces.isEmpty()) return failed(type, QStringLiteral("empty_mesh"));
    if (s.closed) s.volumeM3 = AiSolid::volume(s.faces);
    else worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("open_shell_without_volume"));
    if (!ok) worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("self_intersecting_face"));
    return s;
}

AiIfcShape AiIfcShapeReader::faceSet(const AiStepRecord &r)
{
    const AiStepRecord *pl = m_file.find(r.arg(0));
    QList<AiVec3d> pts;
    for (const QString &tuple : pl ? AiStepFile::list(pl->arg(0)) : QStringList{}) {
        const QStringList v = AiStepFile::list(tuple);
        if (v.size() < 3) return failed(r.type, QStringLiteral("invalid_coordinates"));
        pts.append({AiStepFile::number(v.at(0)) * m_units.length, AiStepFile::number(v.at(1)) * m_units.length, AiStepFile::number(v.at(2)) * m_units.length});
    }
    const bool polygonal = r.type == QLatin1String("IFCPOLYGONALFACESET");
    // IFC4 drafts had no Closed attribute before CoordIndex: take the attribute that is a list of lists.
    int idxArg = 3;
    if (!polygonal) for (int i : {3, 2, 4}) if (r.arg(i).simplified().remove(QLatin1Char(' ')).startsWith(QLatin1String("(("))) { idxArg = i; break; }
    QList<int> pn;
    for (const QString &v : AiStepFile::list(r.arg(polygonal ? 3 : idxArg + 1))) pn.append(v.trimmed().toInt());
    int bad = 0;
    auto loopOf = [&](const QString &tuple) {
        Loop l;
        for (const QString &v : AiStepFile::list(tuple)) {
            int i = v.trimmed().toInt();
            if (!pn.isEmpty()) i = i >= 1 && i <= pn.size() ? pn.at(i - 1) : 0;
            if (i < 1 || i > pts.size()) { ++bad; return Loop{}; }
            l.append(pts.at(i - 1));
        }
        return l;
    };
    QList<QList<Loop>> faces;
    if (polygonal) {
        for (int fid : AiStepFile::refs(r.arg(2))) {
            const AiStepRecord *f = m_file.find(fid);
            if (!f) { ++bad; continue; }
            QList<Loop> loops{loopOf(f->arg(0))};
            if (f->type.endsWith(QLatin1String("WITHVOIDS"))) for (const QString &h : AiStepFile::list(f->arg(1))) loops.append(loopOf(h));
            if (loops.first().size() >= 3) faces.append(loops);
        }
    } else {
        for (const QString &tri : AiStepFile::list(r.arg(idxArg))) {
            const Loop l = loopOf(tri);
            if (l.size() >= 3) faces.append(QList<Loop>{l});
        }
    }
    AiIfcShape s = fromLoops(faces, r.type);
    if (bad > 0) worsen(s, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("invalid_point_index"));
    return s;
}

bool AiIfcShapeReader::shellLoops(int shellId, QList<QList<Loop>> &out, QString &error)
{
    const AiStepRecord *shell = m_file.find(shellId);
    if (!shell) { error = QStringLiteral("missing_shell"); return false; }
    for (int fid : AiStepFile::refs(shell->arg(0))) {
        const AiStepRecord *f = m_file.find(fid);
        if (!f) { error = QStringLiteral("missing_face"); return false; }
        if (f->type != QLatin1String("IFCFACE")) {
            const AiStepRecord *surface = m_file.find(f->arg(1));
            if (!surface || surface->type != QLatin1String("IFCPLANE")) {
                error = QStringLiteral("curved_face:%1").arg(surface ? surface->type : f->type);
                return false;
            }
        }
        QList<Loop> loops;
        int outer = -1;
        for (int bid : AiStepFile::refs(f->arg(0))) {
            const AiStepRecord *b = m_file.find(bid);
            const AiStepRecord *lr = b ? m_file.find(b->arg(0)) : nullptr;
            if (!lr) { error = QStringLiteral("missing_face_bound"); return false; }
            Loop l;
            if (lr->type == QLatin1String("IFCPOLYLOOP")) {
                for (int pid : AiStepFile::refs(lr->arg(0))) {
                    AiVec3d p;
                    if (!m_file.vec3(pid, m_units.length, p)) { error = QStringLiteral("invalid_point"); return false; }
                    l.append(p);
                }
            } else if (lr->type == QLatin1String("IFCEDGELOOP")) {
                for (int oid : AiStepFile::refs(lr->arg(0))) {
                    const AiStepRecord *oe = m_file.find(oid);
                    const AiStepRecord *e = oe ? m_file.find(oe->arg(2)) : nullptr;
                    const AiStepRecord *vs = e ? m_file.find(e->arg(0)) : nullptr, *ve = e ? m_file.find(e->arg(1)) : nullptr;
                    AiVec3d a, z;
                    if (!vs || !ve || !m_file.vec3(AiStepFile::ref(vs->arg(0)), m_units.length, a) || !m_file.vec3(AiStepFile::ref(ve->arg(0)), m_units.length, z)) {
                        error = QStringLiteral("invalid_edge");
                        return false;
                    }
                    Loop pts{a, z};
                    const AiStepRecord *g = e->type == QLatin1String("IFCEDGECURVE") ? m_file.find(e->arg(2)) : nullptr;
                    if (g && (g->type == QLatin1String("IFCCIRCLE") || g->type == QLatin1String("IFCELLIPSE"))) {
                        const AiMat4d m = m_axes.axisPlacement(AiStepFile::ref(g->arg(0)));
                        const double ra = len(*g, 1), rb = g->type == QLatin1String("IFCELLIPSE") ? len(*g, 2) : ra;
                        auto angleOf = [&](const AiVec3d &p) {
                            const AiVec3d q = sub(p, m.origin());
                            return std::atan2(dot(q, {m.m[0][1], m.m[1][1], m.m[2][1]}) / rb, dot(q, {m.m[0][0], m.m[1][0], m.m[2][0]}) / ra);
                        };
                        const bool same = AiStepFile::isTrue(e->arg(3), true);
                        double sweep = std::fmod(same ? angleOf(z) - angleOf(a) : angleOf(a) - angleOf(z), 2.0 * kPi);
                        if (sweep < 1e-9) sweep += 2.0 * kPi;
                        const Curve arc = conic(*g, angleOf(a), same ? sweep : -sweep, false);
                        if (!arc.error.isEmpty()) { error = arc.error; return false; }
                        pts = arc.points;
                    } else if (g && g->type != QLatin1String("IFCLINE") && !(g->type == QLatin1String("IFCPOLYLINE") && AiStepFile::refs(g->arg(0)).size() == 2)) {
                        error = QStringLiteral("unsupported_edge_curve:%1").arg(g->type);
                        return false;
                    }
                    if (!AiStepFile::isTrue(oe->arg(3), true)) std::reverse(pts.begin(), pts.end());
                    pts.removeLast();
                    l.append(pts);
                }
            } else {
                error = QStringLiteral("unsupported_loop:%1").arg(lr->type);
                return false;
            }
            if (!AiStepFile::isTrue(b->arg(1), true)) std::reverse(l.begin(), l.end());
            if (b->type == QLatin1String("IFCFACEOUTERBOUND")) outer = loops.size();
            loops.append(l);
        }
        if (loops.isEmpty()) continue;
        if (outer < 0) {
            double best = -1.0;
            for (int i = 0; i < loops.size(); ++i) {
                AiVec3d n;
                for (int k = 1; k + 1 < loops.at(i).size(); ++k) n = add(n, cross(sub(loops.at(i).at(k), loops.at(i).first()), sub(loops.at(i).at(k + 1), loops.at(i).first())));
                if (length(n) > best) { best = length(n); outer = i; }
            }
        }
        loops.move(outer, 0);
        out.append(loops);
    }
    return true;
}

AiIfcShape AiIfcShapeReader::surfaceModel(const AiStepRecord &r)
{
    QList<int> shells;
    const bool brep = r.type.endsWith(QLatin1String("BREP")) || r.type.endsWith(QLatin1String("BREPWITHVOIDS"));
    if (brep) shells << AiStepFile::ref(r.arg(0));
    else if (r.type.endsWith(QLatin1String("SURFACEMODEL"))) shells = AiStepFile::refs(r.arg(0));
    else shells << r.id; // a shell used directly as an item

    AiIfcShape s;
    QString error;
    for (int k = 0; k < shells.size(); ++k) {
        QList<QList<Loop>> loops;
        if (!shellLoops(shells.at(k), loops, error)) return failed(r.type, error);
        const AiIfcShape one = fromLoops(loops, r.type);
        if (k == 0) { s = one; continue; }
        s.faces.append(one.faces);
        s.volumeM3 += one.volumeM3;
        s.closed = s.closed && one.closed;
        worsen(s, one.accuracy, one.note);
    }
    if (shells.size() > 1 && !s.closed) { // the shells may close one body together
        QList<QList<Loop>> loops;
        for (int id : shells) shellLoops(id, loops, error);
        const AiIfcShape whole = fromLoops(loops, r.type);
        if (whole.closed) s = whole;
    }
    if (r.type.endsWith(QLatin1String("WITHVOIDS"))) {
        for (int id : AiStepFile::refs(r.arg(1))) {
            QList<QList<Loop>> loops;
            if (!shellLoops(id, loops, error)) return failed(r.type, error);
            const AiIfcShape hollow = fromLoops(loops, r.type);
            s.faces.append(flipped(hollow.faces));
            s.volumeM3 -= hollow.volumeM3;
            s.closed = s.closed && hollow.closed;
            worsen(s, hollow.accuracy, hollow.note);
        }
    }
    if (shells.isEmpty()) return failed(r.type, QStringLiteral("empty_mesh"));
    return s;
}

AiIfcShape AiIfcShapeReader::halfSpace(const AiStepRecord &r, const AiAabb3d &around)
{
    const AiStepRecord *plane = m_file.find(r.arg(0));
    if (!plane || plane->type != QLatin1String("IFCPLANE")) return failed(r.type, QStringLiteral("unsupported_half_space:%1").arg(plane ? plane->type : r.type));
    const AiMat4d m = m_axes.axisPlacement(AiStepFile::ref(plane->arg(0)));
    // A box large enough to hold the part of the half space that can touch the body.
    double lo[2] = {0, 0}, hi[2] = {0, 0}, deep = 0.0;
    const AiVec3d x{m.m[0][0], m.m[1][0], m.m[2][0]}, y{m.m[0][1], m.m[1][1], m.m[2][1]}, z{m.m[0][2], m.m[1][2], m.m[2][2]};
    const bool below = AiStepFile::isTrue(r.arg(1), true); // the normal looks out of the material
    for (int i = 0; i < 8; ++i) {
        const AiVec3d q = sub({i & 1 ? around.max.x : around.min.x, i & 2 ? around.max.y : around.min.y, i & 4 ? around.max.z : around.min.z}, m.origin());
        const double u = dot(q, x), v = dot(q, y), w = dot(q, z) * (below ? -1.0 : 1.0);
        lo[0] = i ? std::min(lo[0], u) : u; hi[0] = i ? std::max(hi[0], u) : u;
        lo[1] = i ? std::min(lo[1], v) : v; hi[1] = i ? std::max(hi[1], v) : v;
        deep = std::max(deep, w);
    }
    const double pad = 1.0;
    AiIfcShape s;
    s.type = r.type;
    s.accuracy = AiIfcGeometryAccuracy::ExactSubset;
    prism({{lo[0] - pad, lo[1] - pad, 0}, {hi[0] + pad, lo[1] - pad, 0}, {hi[0] + pad, hi[1] + pad, 0}, {lo[0] - pad, hi[1] + pad, 0}}, {},
          {0, 0, (deep + pad) * (below ? -1.0 : 1.0)}, s.faces);
    s.faces = transformed(s.faces, m);

    if (r.type == QLatin1String("IFCPOLYGONALBOUNDEDHALFSPACE")) {
        const Curve c = curve(AiStepFile::ref(r.arg(3)));
        if (!c.error.isEmpty()) return failed(r.type, c.error);
        const AiMat4d pm = m_axes.axisPlacement(AiStepFile::ref(r.arg(2)));
        const AiVec3d pz{pm.m[0][2], pm.m[1][2], pm.m[2][2]};
        double w0 = 1e300, w1 = -1e300;
        for (int i = 0; i < 8; ++i) {
            const double w = dot(pz, sub({i & 1 ? around.max.x : around.min.x, i & 2 ? around.max.y : around.min.y, i & 4 ? around.max.z : around.min.z}, pm.origin()));
            w0 = std::min(w0, w);
            w1 = std::max(w1, w);
        }
        Loop base = outline(c).loop;
        for (AiVec3d &q : base) q.z = w0 - pad;
        Faces column, cut;
        if (!prism(base, {}, {0, 0, w1 - w0 + 2 * pad}, column)) return failed(r.type, QStringLiteral("self_intersecting_boundary"));
        if (!boolean(transformed(column, pm), s.faces, Op::Intersect, cut)) return failed(r.type, QStringLiteral("boolean_limit"));
        s.faces = cut;
    }
    s.volumeM3 = AiSolid::volume(s.faces);
    return s;
}

AiIfcShape AiIfcShapeReader::booleanResult(const AiStepRecord &r, int depth)
{
    AiIfcShape a = item(AiStepFile::ref(r.arg(1)), depth + 1);
    a.type = r.type;
    if (!a.hasBody()) return a;
    const AiStepRecord *br = m_file.find(r.arg(2));
    const QString op = r.arg(0).trimmed().toUpper();
    const AiIfcShape b = !br ? failed(r.type, QStringLiteral("missing_operand"))
        : br->type.contains(QLatin1String("HALFSPACE")) ? halfSpace(*br, AiSolid::bounds(a.faces))
                                                         : item(br->id, depth + 1);
    const bool infinite = br && br->type.contains(QLatin1String("HALFSPACE"));
    auto skipped = [&](const QString &why) {
        worsen(a, AiIfcGeometryAccuracy::ApproximatedBounding, QStringLiteral("boolean_not_applied:%1").arg(why));
        return a;
    };
    if (b.accuracy == AiIfcGeometryAccuracy::UnsupportedRepresentation || b.accuracy == AiIfcGeometryAccuracy::MissingRepresentation) return skipped(b.note);
    if (!a.closed || !b.closed) return skipped(QStringLiteral("open_shell"));
    if (infinite && op == QLatin1String(".UNION.")) return skipped(QStringLiteral("union_with_half_space"));
    Faces out;
    const Op kind = op == QLatin1String(".UNION.") ? Op::Unite : op == QLatin1String(".INTERSECTION.") ? Op::Intersect : Op::Subtract;
    if (!boolean(a.faces, b.faces, kind, out)) return skipped(QStringLiteral("size_limit"));
    // Chords of arcs hold slightly less than the arcs: carry the ratio of the curved operand over to the result.
    const double meshA = AiSolid::volume(a.faces), meshB = AiSolid::volume(b.faces), meshOut = AiSolid::volume(out);
    const double ka = meshA > 0.0 ? a.volumeM3 / meshA : 1.0, kb = meshB > 0.0 ? b.volumeM3 / meshB : 1.0;
    if (kind == Op::Unite) a.volumeM3 = meshOut + (a.volumeM3 - meshA) + (b.volumeM3 - meshB);
    else if (kind == Op::Intersect) a.volumeM3 = meshOut * (std::fabs(ka - 1.0) > 1e-9 ? ka : kb);
    else a.volumeM3 = std::max(0.0, a.volumeM3 - (meshA - meshOut) * (std::fabs(kb - 1.0) > 1e-9 ? kb : ka));
    a.faces = out;
    if (a.accuracy == AiIfcGeometryAccuracy::ExactSubset) a.note = QStringLiteral("exact_boolean_result");
    worsen(a, b.accuracy, b.note);
    return a;
}

AiIfcShape AiIfcShapeReader::mapped(const AiStepRecord &r, int depth)
{
    const AiStepRecord *map = m_file.find(r.arg(0));
    const AiStepRecord *rep = map ? m_file.find(map->arg(1)) : nullptr;
    if (!map || !rep) return failed(r.type, QStringLiteral("invalid_representation_map"));
    auto cached = m_cache.constFind(map->id);
    if (cached == m_cache.constEnd()) {
        AiIfcShape base = items(AiStepFile::refs(rep->arg(3)), depth + 1);
        base.faces = transformed(base.faces, m_axes.axisPlacement(AiStepFile::ref(map->arg(0))));
        cached = m_cache.insert(map->id, base);
    }
    AiIfcShape s = cached.value();
    const AiMat4d target = transformOperator(AiStepFile::ref(r.arg(1)));
    s.faces = transformed(s.faces, target);
    s.volumeM3 *= std::fabs(determinant(target));
    s.type = QStringLiteral("MappedRepresentation");
    s.mappedSourceId = map->id;
    return s;
}

AiIfcShape AiIfcShapeReader::item(int itemId, int depth)
{
    const AiStepRecord *r = m_file.find(itemId);
    if (!r) return failed({}, QStringLiteral("missing_rep_entity_%1").arg(itemId), AiIfcGeometryAccuracy::MissingRepresentation);
    if (depth > kMaxDepth) return failed(r->type, QStringLiteral("representation_depth_limit"));
    const QString &t = r->type;
    AiIfcShape s;
    if (t == QLatin1String("IFCEXTRUDEDAREASOLID") || t == QLatin1String("IFCEXTRUDEDAREASOLIDTAPERED")) s = extruded(*r);
    else if (t == QLatin1String("IFCREVOLVEDAREASOLID")) s = revolved(*r);
    else if (t == QLatin1String("IFCSWEPTDISKSOLID") || t == QLatin1String("IFCSWEPTDISKSOLIDPOLYGONAL")) s = sweptDisk(*r);
    else if (t == QLatin1String("IFCBLOCK") || t == QLatin1String("IFCRECTANGULARPYRAMID") || t == QLatin1String("IFCRIGHTCIRCULARCYLINDER") ||
             t == QLatin1String("IFCRIGHTCIRCULARCONE") || t == QLatin1String("IFCSPHERE")) s = primitive(*r);
    else if (t == QLatin1String("IFCCSGSOLID")) s = item(AiStepFile::ref(r->arg(0)), depth + 1);
    else if (t == QLatin1String("IFCBOOLEANRESULT") || t == QLatin1String("IFCBOOLEANCLIPPINGRESULT")) s = booleanResult(*r, depth);
    else if (t == QLatin1String("IFCMAPPEDITEM")) s = mapped(*r, depth);
    else if (t == QLatin1String("IFCTRIANGULATEDFACESET") || t == QLatin1String("IFCTRIANGULATEDIRREGULARNETWORK") || t == QLatin1String("IFCPOLYGONALFACESET")) s = faceSet(*r);
    else if (t == QLatin1String("IFCFACETEDBREP") || t == QLatin1String("IFCFACETEDBREPWITHVOIDS") || t == QLatin1String("IFCADVANCEDBREP") ||
             t == QLatin1String("IFCADVANCEDBREPWITHVOIDS") || t == QLatin1String("IFCFACEBASEDSURFACEMODEL") || t == QLatin1String("IFCSHELLBASEDSURFACEMODEL") ||
             t == QLatin1String("IFCCLOSEDSHELL") || t == QLatin1String("IFCOPENSHELL") || t == QLatin1String("IFCCONNECTEDFACESET")) s = surfaceModel(*r);
    else if (t == QLatin1String("IFCBOUNDINGBOX")) {
        AiVec3d c;
        const double x = len(*r, 1), y = len(*r, 2), z = len(*r, 3);
        if (!m_file.vec3(AiStepFile::ref(r->arg(0)), m_units.length, c) || x <= 0.0 || y <= 0.0 || z <= 0.0) return failed(t, QStringLiteral("invalid_dimensions"));
        prism({c, {c.x + x, c.y, c.z}, {c.x + x, c.y + y, c.z}, {c.x, c.y + y, c.z}}, {}, {0, 0, z}, s.faces);
        s.type = t;
        s.volumeM3 = x * y * z;
        s.accuracy = AiIfcGeometryAccuracy::ApproximatedBounding;
        s.note = QStringLiteral("ifc_bounding_box_approximation");
    } else {
        s = isCurveOrText(t) ? failed(t, QStringLiteral("no_solid_geometry:%1").arg(t), AiIfcGeometryAccuracy::MissingRepresentation)
                             : failed(t, QStringLiteral("unsupported_representation:%1").arg(t));
    }
    if (m_styled.contains(itemId)) s.styledItemId = itemId;
    return s;
}

AiIfcShape AiIfcShapeReader::items(const QList<int> &ids, int depth)
{
    if (ids.isEmpty()) return failed({}, QStringLiteral("empty_shape_items"), AiIfcGeometryAccuracy::MissingRepresentation);
    AiIfcShape all;
    bool first = true;
    QString missing;
    for (int id : ids) {
        const AiIfcShape s = item(id, depth);
        if (s.accuracy == AiIfcGeometryAccuracy::MissingRepresentation && m_file.find(id)) { // curves beside the body
            if (missing.isEmpty()) missing = s.note;
            continue;
        }
        if (first) { all = s; first = false; continue; }
        all.faces.append(s.faces);
        all.volumeM3 += s.volumeM3;
        all.closed = all.closed && s.closed;
        if (all.mappedSourceId == 0) all.mappedSourceId = s.mappedSourceId;
        if (all.styledItemId == 0) all.styledItemId = s.styledItemId;
        worsen(all, s.accuracy, s.note);
    }
    return first ? failed({}, missing, AiIfcGeometryAccuracy::MissingRepresentation) : all;
}
