// Reader of ISO 10303-21 files (AP203, AP214, AP242): implements AiStepExchange::importStep.
// Every edge is sampled once and shared by its faces, so a solid that was read completely is a closed mesh.
// Whatever cannot be read is counted and reported, and a body that is not closed has no volume.

#include "engineering/AiStepExchange.h"

#include "AiToolCancellation.h"
#include "engineering/AiMaterialCatalog.h"
#include "engineering/AiSolidMeshKernel.h"

#include <QColor>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QStringDecoder>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using namespace AiSolidMesh;
using Id = qint64;
using View = std::string_view;

constexpr double kPi = 3.14159265358979323846;
constexpr double kStep = 5.0 * kPi / 180.0;     // turn of a curve or surface between neighbouring vertices
constexpr int kMaxOccurrences = 100000;
constexpr size_t kMaxTriangles = 12000000;
constexpr int kMaxDegree = 25;

// --------------------------------------------------------------------------------------------------------------- file

bool isSpace(char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; }
View trimmed(View s)
{
    while (!s.empty() && isSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isSpace(s.back())) s.remove_suffix(1);
    return s;
}
/// Content of a list: "(a,b)" becomes "a,b".
View unwrapped(View s)
{
    s = trimmed(s);
    if (s.size() >= 2 && s.front() == '(' && s.back() == ')') return s.substr(1, s.size() - 2);
    return s;
}
/// End of the balanced group that starts at the opening parenthesis s[at].
size_t groupEnd(View s, size_t at)
{
    int depth = 0;
    bool text = false;
    for (size_t i = at; i < s.size(); ++i) {
        const char c = s[i];
        if (text) text = c != '\'';
        else if (c == '\'') text = true;
        else if (c == '(') ++depth;
        else if (c == ')' && --depth == 0) return i;
    }
    return View::npos;
}
std::vector<View> split(View s)
{
    std::vector<View> out;
    int depth = 0;
    bool text = false;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (text) text = c != '\'';
        else if (c == '\'') text = true;
        else if (c == '(') ++depth;
        else if (c == ')') --depth;
        else if (c == ',' && depth == 0) {
            out.push_back(trimmed(s.substr(start, i - start)));
            start = i + 1;
        }
    }
    const View last = trimmed(s.substr(start));
    if (!last.empty() || !out.empty()) out.push_back(last);
    return out;
}
Id toRef(View s)
{
    s = trimmed(s);
    if (s.empty() || s.front() != '#') return 0;
    Id v = 0;
    std::from_chars(s.data() + 1, s.data() + s.size(), v);
    return v;
}
/// All references of a value outside its strings.
std::vector<Id> toRefs(View s)
{
    std::vector<Id> out;
    bool text = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\'') text = !text;
        if (text || s[i] != '#') continue;
        Id v = 0;
        std::from_chars(s.data() + i + 1, s.data() + s.size(), v);
        if (v > 0) out.push_back(v);
    }
    return out;
}
/// Reads 1.5E-3 and typed values such as LENGTH_MEASURE(25.4).
bool toNumber(View s, double &out)
{
    s = trimmed(s);
    const size_t p = s.find('(');
    if (p != View::npos) s = trimmed(s.substr(p + 1, s.rfind(')') - p - 1));
    if (!s.empty() && s.front() == '+') s.remove_prefix(1);
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc() && std::isfinite(out);
}
double number(View s, double fallback = 0.0)
{
    double v = fallback;
    return toNumber(s, v) ? v : fallback;
}
bool isFalse(View s) { return s.find(".F.") != View::npos || s.find(".f.") != View::npos; }
std::vector<double> toNumbers(View list)
{
    std::vector<double> out;
    for (View v : split(unwrapped(list))) out.push_back(number(v, std::numeric_limits<double>::quiet_NaN()));
    return out;
}

/// Text that is not valid UTF-8 comes from CAD systems of the Russian Windows code page.
QString fromBytes(const QByteArray &raw)
{
    QStringDecoder utf8(QStringDecoder::Utf8);
    const QString s = utf8(raw);
    if (!utf8.hasError()) return s;
    QString out;
    for (const char ch : raw) {
        const uchar c = uchar(ch);
        if (c >= 0xC0) out += QChar(0x0410 + c - 0xC0);
        else if (c == 0xA8) out += QChar(0x0401);
        else if (c == 0xB8) out += QChar(0x0451);
        else if (c == 0xB9) out += QChar(0x2116);
        else out += QChar(c);
    }
    return out;
}
QString toText(View s)
{
    s = trimmed(s);
    const size_t open = s.find('\'');
    if (open == View::npos) return {};
    const size_t close = s.rfind('\'');
    if (close <= open) return {};
    s = s.substr(open + 1, close - open - 1);
    QByteArray plain;
    QString out;
    const auto flush = [&] {
        if (!plain.isEmpty()) out += fromBytes(plain);
        plain.clear();
    };
    const auto starts = [&](size_t i, const char *what) { return s.compare(i, std::char_traits<char>::length(what), what) == 0; };
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (uchar(c) < 0x20) continue; // line breaks inside a string are not part of it
        if (c == '\'' && i + 1 < s.size() && s[i + 1] == '\'') ++i;
        if (c != '\\') {
            plain.append(c);
            continue;
        }
        const bool wide = starts(i, "\\X4\\");
        if (starts(i, "\\X2\\") || wide) {
            const size_t end = s.find("\\X0\\", i + 4);
            QByteArray hex;
            for (char h : s.substr(i + 4, (end == View::npos ? s.size() : end) - i - 4))
                if (!isSpace(h)) hex.append(h);
            flush();
            const int digits = wide ? 8 : 4;
            for (int k = 0; k + digits <= hex.size(); k += digits) {
                const char32_t code = hex.mid(k, digits).toUInt(nullptr, 16);
                if (wide) out += QString::fromUcs4(&code, 1);
                else out += QChar(ushort(code)); // surrogate pairs join by themselves
            }
            i = end == View::npos ? s.size() : end + 3;
        } else if (starts(i, "\\X\\") && i + 4 < s.size()) {
            flush();
            out += QChar(ushort(QByteArray(s.data() + i + 3, 2).toUInt(nullptr, 16)));
            i += 4;
        } else if (starts(i, "\\S\\") && i + 3 < s.size()) {
            flush();
            out += QChar(ushort(uchar(s[i + 3]) + 128));
            i += 3;
        } else if (i + 3 < s.size() && s[i + 1] == 'P' && s[i + 3] == '\\') {
            i += 3; // choice of an ISO 8859 page, only matters for \S\ of non-Latin pages
        } else {
            plain.append('\\');
            if (i + 1 < s.size() && s[i + 1] == '\\') ++i;
        }
    }
    flush();
    return out.trimmed();
}

struct Record
{
    Id id = 0;
    View type;  // empty for a complex instance
    View args;
};

class Part21File
{
public:
    bool load(const QString &path, QString *errOut)
    {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return fail(errOut, QStringLiteral("Failed to open STEP file: %1").arg(path));
        m_data = f.readAll();
        blankComments();
        const View all(m_data.constData(), size_t(m_data.size()));
        if (all.find("ISO-10303-21") == View::npos) return fail(errOut, QStringLiteral("Файл повреждён или это не STEP: нет заголовка ISO-10303-21."));
        size_t pos = 0, data = View::npos;
        View st;
        while (next(all, pos, st)) {
            const View key = st.substr(0, st.find('('));
            const View name = trimmed(key);
            if (name == "DATA") {
                data = pos;
                break;
            }
            if (name.size() == st.size()) continue;
            const View body = unwrapped(st.substr(key.size()));
            if (name == "FILE_SCHEMA") schema = firstText(body);
            else if (name == "FILE_DESCRIPTION") {
                const auto a = split(body);
                if (!a.empty()) description = firstText(unwrapped(a[0]));
            }
        }
        if (data == View::npos) return fail(errOut, QStringLiteral("Файл STEP повреждён: нет раздела DATA с геометрией."));

        bool inData = true, ended = false;
        while (next(all, pos, st)) {
            if (st.front() == '#') {
                if (inData) addRecord(st);
                continue;
            }
            const View name = trimmed(st.substr(0, st.find('(')));
            if (name == "ENDSEC") inData = false;
            else if (name == "DATA") inData = true;
            else if (name == "END-ISO-10303-21") {
                ended = true;
                break;
            }
        }
        truncated = !ended;
        m_index.reserve(records.size());
        for (size_t i = 0; i < records.size(); ++i)
            if (!m_index.emplace(records[i].id, int(i)).second) ++duplicates;
        for (const Record &r : records) {
            bool text = false;
            for (size_t i = 0; i < r.args.size(); ++i) {
                if (r.args[i] == '\'') text = !text;
                if (text || r.args[i] != '#') continue;
                Id v = 0;
                std::from_chars(r.args.data() + i + 1, r.args.data() + r.args.size(), v);
                if (!m_index.count(v)) ++dangling;
            }
        }
        return true;
    }

    const Record *find(Id id) const
    {
        const auto it = m_index.find(id);
        return it == m_index.end() ? nullptr : &records[size_t(it->second)];
    }
    bool is(const Record *r, View type) const { return r && (r->type == type || (r->type.empty() && !part(*r, type).empty())); }
    /// Arguments of one entity type; for a complex instance those of the matching partial record, "()" when it has none.
    View part(const Record &r, View type) const
    {
        if (r.type == type) return r.args;
        if (!r.type.empty()) return {};
        size_t i = 0;
        while (i < r.args.size()) {
            const size_t open = r.args.find('(', i);
            if (open == View::npos) break;
            const size_t close = groupEnd(r.args, open);
            if (close == View::npos) break;
            if (trimmed(r.args.substr(i, open - i)) == type) return close > open + 1 ? r.args.substr(open + 1, close - open - 1) : View("()");
            i = close + 1;
        }
        return {};
    }
    std::vector<View> args(const Record &r) const { return split(r.args); }
    const std::vector<Id> &ofType(const char *type) const
    {
        static const std::vector<Id> none;
        const auto it = m_byType.find(type);
        return it == m_byType.end() ? none : it->second;
    }

    std::vector<Record> records;
    QString schema, description;
    bool truncated = false;
    int duplicates = 0;
    int dangling = 0;

private:
    static bool fail(QString *errOut, const QString &text)
    {
        if (errOut) *errOut = text;
        return false;
    }
    static QString firstText(View body)
    {
        const auto a = split(unwrapped(body));
        return a.empty() ? QString() : toText(a[0]);
    }
    void blankComments()
    {
        if (!m_data.contains("/*")) return;
        char *p = m_data.data();
        const qsizetype n = m_data.size();
        bool text = false;
        for (qsizetype i = 0; i < n; ++i) {
            if (p[i] == '\'') text = !text;
            if (text || p[i] != '/' || i + 1 >= n || p[i + 1] != '*') continue;
            const qsizetype end = m_data.indexOf("*/", i + 2);
            const qsizetype stop = end < 0 ? n : end + 2;
            for (; i < stop; ++i) p[i] = ' ';
            --i;
        }
    }
    /// Next statement without its semicolon; an unfinished last statement is dropped.
    static bool next(View all, size_t &pos, View &out)
    {
        for (;;) {
            while (pos < all.size() && isSpace(all[pos])) ++pos;
            bool text = false;
            size_t i = pos;
            for (; i < all.size(); ++i) {
                if (all[i] == '\'') text = !text;
                else if (all[i] == ';' && !text) break;
            }
            if (i >= all.size()) return false;
            out = trimmed(all.substr(pos, i - pos));
            pos = i + 1;
            if (!out.empty()) return true;
        }
    }
    void addRecord(View st)
    {
        const size_t eq = st.find('=');
        if (eq == View::npos) return;
        Record r;
        r.id = toRef(st.substr(0, eq));
        const View rhs = trimmed(st.substr(eq + 1));
        const size_t open = rhs.find('(');
        if (r.id <= 0 || open == View::npos || rhs.back() != ')') return;
        r.type = trimmed(rhs.substr(0, open));
        r.args = rhs.substr(open + 1, rhs.size() - open - 2);
        records.push_back(r);
        if (!r.type.empty()) {
            m_byType[r.type].push_back(r.id);
            return;
        }
        for (size_t i = 0; i < r.args.size();) {
            const size_t p = r.args.find('(', i);
            const size_t close = p == View::npos ? p : groupEnd(r.args, p);
            if (close == View::npos) break;
            m_byType[trimmed(r.args.substr(i, p - i))].push_back(r.id);
            i = close + 1;
        }
    }

    QByteArray m_data;
    std::unordered_map<Id, int> m_index;
    std::unordered_map<View, std::vector<Id>> m_byType;
};

// ------------------------------------------------------------------------------------------------------------ placement

struct Frame
{
    Vec3 o, x{1.0, 0.0, 0.0}, y{0.0, 1.0, 0.0}, z{0.0, 0.0, 1.0};
    Vec3 local(const Vec3 &p) const
    {
        const Vec3 d = sub(p, o);
        return {dot(d, x), dot(d, y), dot(d, z)};
    }
    Vec3 world(const Vec3 &p) const { return add(o, direction(p)); }
    Vec3 direction(const Vec3 &p) const { return add(add(mul(x, p.x), mul(y, p.y)), mul(z, p.z)); }
};
/// Affine map: columns x, y, z and the image o of the origin.
Frame product(const Frame &a, const Frame &b) { return {a.world(b.o), a.direction(b.x), a.direction(b.y), a.direction(b.z)}; }
bool inverse(const Frame &a, Frame &out)
{
    const double det = dot(a.x, cross(a.y, a.z));
    if (std::abs(det) < 1e-30) return false;
    const Vec3 r0 = mul(cross(a.y, a.z), 1.0 / det), r1 = mul(cross(a.z, a.x), 1.0 / det), r2 = mul(cross(a.x, a.y), 1.0 / det);
    out.x = {r0.x, r1.x, r2.x};
    out.y = {r0.y, r1.y, r2.y};
    out.z = {r0.z, r1.z, r2.z};
    out.o = {};
    out.o = mul(out.direction(a.o), -1.0);
    return true;
}
double determinant(const Frame &a) { return dot(a.x, cross(a.y, a.z)); }

// --------------------------------------------------------------------------------------------------------------- curves

struct Basis
{
    int first = 0;
    double n[kMaxDegree + 1], d[kMaxDegree + 1];
};
/// Values and first derivatives of the B-spline basis functions that are not zero at t.
void basisAt(const std::vector<double> &knots, int degree, double t, Basis &b)
{
    const int last = int(knots.size()) - degree - 2;
    int span = int(std::upper_bound(knots.begin() + degree, knots.begin() + last + 1, t) - knots.begin()) - 1;
    span = std::clamp(span, degree, last);
    while (span > degree && !(knots[size_t(span + 1)] > knots[size_t(span)])) --span;
    b.first = span - degree;
    double left[kMaxDegree + 1], right[kMaxDegree + 1], lower[kMaxDegree + 1] = {};
    b.n[0] = 1.0;
    for (int j = 1; j <= degree; ++j) {
        if (j == degree) std::copy(b.n, b.n + j, lower);
        left[j] = t - knots[size_t(span + 1 - j)];
        right[j] = knots[size_t(span + j)] - t;
        double saved = 0.0;
        for (int r = 0; r < j; ++r) {
            const double w = right[r + 1] + left[j - r];
            const double q = w != 0.0 ? b.n[r] / w : 0.0;
            b.n[r] = saved + right[r + 1] * q;
            saved = left[j - r] * q;
        }
        b.n[j] = saved;
    }
    for (int r = 0; r <= degree; ++r) {
        const int i = b.first + r;
        const double w0 = knots[size_t(i + degree)] - knots[size_t(i)], w1 = knots[size_t(i + degree + 1)] - knots[size_t(i + 1)];
        b.d[r] = degree * ((r > 0 && w0 > 0.0 ? lower[r - 1] / w0 : 0.0) - (r < degree && w1 > 0.0 ? lower[r] / w1 : 0.0));
    }
}

class Curve
{
public:
    enum Kind { Line, Conic, Parabola, Hyperbola, Spline, Polyline };
    Kind kind = Line;
    Frame f;                       // Line: point o and vector x
    double a = 0.0, b = 0.0;       // semi-axes or focal distance
    int degree = 0;
    std::vector<double> knots, weights;
    std::vector<Vec3> points;
    bool reversed = false;         // the parameter runs backwards (TRIMMED_CURVE)
    double lo = 0.0, hi = 0.0;     // range of a bounded curve
    double period = 0.0;

    void finish()
    {
        if (kind == Conic) {
            hi = period = 2.0 * kPi;
        } else if (kind == Spline) {
            lo = knots[size_t(degree)];
            hi = knots[knots.size() - size_t(degree) - 1];
        } else if (kind == Polyline) {
            hi = double(points.size() - 1);
        }
        if (reversed) {
            std::swap(lo, hi);
            lo = -lo;
            hi = -hi;
        }
        if (kind == Spline || kind == Polyline) {
            double size = 0.0;
            for (const Vec3 &p : points) size = std::max(size, distance(p, points[0]));
            if (distance(at(lo), at(hi)) <= 1e-7 * size) period = hi - lo;
        }
        if (bounded()) {
            const int n = kind == Conic ? 24 : std::clamp(int(points.size()) * (kind == Spline ? 3 : 1), 24, 3000);
            for (int i = 0; i <= n; ++i) table.push_back(lo + (hi - lo) * i / n);
            for (double t : table) tablePoints.push_back(at(t));
        }
    }
    bool bounded() const { return hi > lo; }
    Vec3 at(double t) const
    {
        Vec3 p, d;
        eval(t, p, d);
        return p;
    }
    void eval(double t, Vec3 &p, Vec3 &d) const
    {
        if (period > 0.0 && kind != Conic) t = lo + std::fmod(std::fmod(t - lo, period) + period, period);
        if (reversed) t = -t;
        const double c = std::cos(t), s = std::sin(t);
        switch (kind) {
        case Line:
            p = add(f.o, mul(f.x, t));
            d = f.x;
            break;
        case Conic:
            p = f.world({a * c, b * s, 0.0});
            d = f.direction({-a * s, b * c, 0.0});
            break;
        case Parabola:
            p = f.world({a * t * t, 2.0 * a * t, 0.0});
            d = f.direction({2.0 * a * t, 2.0 * a, 0.0});
            break;
        case Hyperbola:
            p = f.world({a * std::cosh(t), b * std::sinh(t), 0.0});
            d = f.direction({a * std::sinh(t), b * std::cosh(t), 0.0});
            break;
        case Polyline: {
            const int i = std::clamp(int(std::floor(t)), 0, int(points.size()) - 2);
            d = sub(points[size_t(i + 1)], points[size_t(i)]);
            p = add(points[size_t(i)], mul(d, t - i));
            break;
        }
        case Spline: {
            const double sideLo = reversed ? -hi : lo, sideHi = reversed ? -lo : hi;
            Basis bs;
            basisAt(knots, degree, std::clamp(t, sideLo, sideHi), bs);
            Vec3 sp, sd;
            double w = 0.0, wd = 0.0;
            for (int i = 0; i <= degree; ++i) {
                const size_t k = size_t(bs.first + i);
                const double wk = weights.empty() ? 1.0 : weights[k];
                sp = add(sp, mul(points[k], wk * bs.n[i]));
                sd = add(sd, mul(points[k], wk * bs.d[i]));
                w += wk * bs.n[i];
                wd += wk * bs.d[i];
            }
            p = mul(sp, 1.0 / w);
            d = mul(sub(sd, mul(p, wd)), 1.0 / w);
            break;
        }
        }
        if (reversed) d = mul(d, -1.0);
    }
    /// Parameter at which map(point) comes nearest to target. map must be linear or smooth; mapD maps the derivative.
    template <class Map, class MapD>
    double nearest(const Vec3 &target, Map map, MapD mapD, double hint, bool hasHint) const
    {
        const auto refine = [&](double t, double &miss) {
            Vec3 p, d;
            for (int i = 0; i < 40; ++i) {
                eval(t, p, d);
                const Vec3 r = sub(target, map(p)), g = mapD(p, d);
                const double gg = dot(g, g);
                if (gg <= 0.0) break;
                double step = dot(r, g) / gg;
                if (bounded()) step = std::clamp(step, -0.1 * (hi - lo), 0.1 * (hi - lo));
                double next = t + step;
                if (bounded() && period <= 0.0) next = std::clamp(next, lo, hi);
                if (std::abs(next - t) <= 1e-14 * (1.0 + std::abs(t))) break;
                t = next;
            }
            miss = distance(target, map(at(t)));
            return t;
        };
        double best = std::numeric_limits<double>::max(), bestT = 0.0;
        const auto attempt = [&](double t) {
            double miss = 0.0;
            t = refine(t, miss);
            if (miss < best) {
                best = miss;
                bestT = t;
            }
        };
        if (!bounded()) {
            attempt(hasHint ? hint : 0.0);
            return bestT;
        }
        std::vector<double> miss(table.size());
        for (size_t i = 0; i < table.size(); ++i) miss[i] = distance(target, map(tablePoints[i]));
        std::vector<size_t> seeds;
        for (size_t i = 0; i < miss.size(); ++i)
            if ((i == 0 || miss[i] <= miss[i - 1]) && (i + 1 == miss.size() || miss[i] <= miss[i + 1])) seeds.push_back(i);
        std::sort(seeds.begin(), seeds.end(), [&](size_t i, size_t j) { return miss[i] < miss[j]; });
        for (size_t i = 0; i < seeds.size() && i < 4; ++i) attempt(table[seeds[i]]);
        return bestT;
    }
    double locate(const Vec3 &p) const
    {
        if (kind == Conic) {
            const Vec3 q = f.local(p);
            const double t = std::atan2(q.y / b, q.x / a);
            if (a == b) return reversed ? -t : t;
        }
        double start = 0.0;
        if (kind == Parabola) start = f.local(p).y / (2.0 * a);
        if (kind == Hyperbola) start = std::asinh(f.local(p).y / b);
        return nearest(p, [](const Vec3 &q) { return q; }, [](const Vec3 &, const Vec3 &d) { return d; }, reversed ? -start : start, true);
    }

    std::vector<double> table;
    std::vector<Vec3> tablePoints;
};

// ------------------------------------------------------------------------------------------------------------- surfaces

class Surface
{
public:
    virtual ~Surface() = default;
    virtual void eval(const double c[2], Vec3 &p, Vec3 &du, Vec3 &dv) const = 0;
    /// Parameters of a point on the surface; hint holds those of a point nearby.
    virtual bool locate(const Vec3 &p, const double *hint, double c[2]) const = 0;

    double period[2] = {0.0, 0.0};
    std::vector<double> poles[2];  // values of c[i] at which the whole line shrinks to one point
    double size = 1.0;             // for tolerances
    double sense = 1.0;            // -1 when the normal is opposite to du x dv

    Vec3 at(const double c[2]) const
    {
        Vec3 p, u, v;
        eval(c, p, u, v);
        return p;
    }
    bool normal(const double c[2], Vec3 &n) const
    {
        Vec3 p, u, v;
        eval(c, p, u, v);
        n = cross(u, v);
        const double l = length(n);
        if (l <= 1e-9 * length(u) * length(v) || l <= 0.0) return false;
        n = mul(n, sense / l);
        return true;
    }
};

class CylinderOrCone final : public Surface
{
public:
    Frame f;
    double r = 0.0, slope = 0.0;
    void finish()
    {
        period[0] = 2.0 * kPi;
        if (slope != 0.0) poles[1].push_back(-r / slope);
    }
    void eval(const double c[2], Vec3 &p, Vec3 &du, Vec3 &dv) const override
    {
        const double cu = std::cos(c[0]), su = std::sin(c[0]), rv = r + slope * c[1];
        p = f.world({rv * cu, rv * su, c[1]});
        du = f.direction({-rv * su, rv * cu, 0.0});
        dv = f.direction({slope * cu, slope * su, 1.0});
    }
    bool locate(const Vec3 &p, const double *, double c[2]) const override
    {
        const Vec3 q = f.local(p);
        // On a cone the nearest generator may lie in the other half when the point is beyond the apex.
        const double away = r + slope * q.z < 0.0 ? -1.0 : 1.0;
        c[0] = std::atan2(away * q.y, away * q.x);
        c[1] = q.z;
        return true;
    }
};

class Torus final : public Surface
{
public:
    Frame f;
    double major = 0.0, minor = 0.0;
    void finish()
    {
        period[0] = period[1] = 2.0 * kPi;
        if (major <= minor) {
            const double v = std::acos(-major / minor);
            poles[1] = {-v, v};
        }
    }
    void eval(const double c[2], Vec3 &p, Vec3 &du, Vec3 &dv) const override
    {
        const double cu = std::cos(c[0]), su = std::sin(c[0]), cv = std::cos(c[1]), sv = std::sin(c[1]), rv = major + minor * cv;
        p = f.world({rv * cu, rv * su, minor * sv});
        du = f.direction({-rv * su, rv * cu, 0.0});
        dv = f.direction({-minor * sv * cu, -minor * sv * su, minor * cv});
    }
    bool locate(const Vec3 &p, const double *, double c[2]) const override
    {
        const Vec3 q = f.local(p);
        const double d = std::hypot(q.x, q.y);
        // A torus that crosses its axis has a second, inner sheet.
        const bool inner = major < minor && std::abs(std::hypot(-d - major, q.z) - minor) < std::abs(std::hypot(d - major, q.z) - minor);
        c[0] = inner ? std::atan2(-q.y, -q.x) : std::atan2(q.y, q.x);
        c[1] = std::atan2(q.z, (inner ? -d : d) - major);
        return true;
    }
};

class Extrusion final : public Surface
{
public:
    std::shared_ptr<Curve> curve;
    Vec3 v;
    void finish() { period[0] = curve->period; }
    void eval(const double c[2], Vec3 &p, Vec3 &du, Vec3 &dv) const override
    {
        curve->eval(c[0], p, du);
        p = add(p, mul(v, c[1]));
        dv = v;
    }
    bool locate(const Vec3 &p, const double *hint, double c[2]) const override
    {
        const double vv = dot(v, v);
        const auto flat = [&](const Vec3 &q) { return sub(q, mul(v, dot(q, v) / vv)); };
        c[0] = curve->nearest(flat(p), flat, [&](const Vec3 &, const Vec3 &d) { return flat(d); }, hint ? hint[0] : 0.0, hint != nullptr);
        c[1] = dot(sub(p, curve->at(c[0])), v) / vv;
        return distance(at(c), p) <= 1e-3 * size;
    }
};

class Revolution final : public Surface
{
public:
    std::shared_ptr<Curve> curve;
    Frame f; // z is the axis
    void finish()
    {
        period[0] = 2.0 * kPi;
        period[1] = curve->period;
        const auto radius = [&](double t) {
            const Vec3 q = f.local(curve->at(t));
            return std::hypot(q.x, q.y);
        };
        std::vector<double> starts;
        if (curve->bounded()) {
            for (size_t i = 0; i < curve->table.size(); ++i) {
                const double r = radius(curve->table[i]);
                if ((i == 0 || r <= radius(curve->table[i - 1])) && (i + 1 == curve->table.size() || r <= radius(curve->table[i + 1]))) starts.push_back(curve->table[i]);
            }
        } else {
            starts.push_back(0.0);
        }
        const double w = curve->bounded() ? (curve->hi - curve->lo) / double(curve->table.size() - 1) : 0.0;
        for (double t : starts) {
            if (curve->bounded()) {
                double a = std::max(curve->lo, t - w), b = std::min(curve->hi, t + w);
                for (int i = 0; i < 100; ++i) {
                    const double m1 = a + (b - a) / 3.0, m2 = b - (b - a) / 3.0;
                    (radius(m1) < radius(m2) ? b : a) = radius(m1) < radius(m2) ? m2 : m1;
                }
                const double m = 0.5 * (a + b);
                t = radius(t) <= radius(m) ? t : m;
            } else { // a line that meets the axis
                const Vec3 q = f.local(curve->f.o);
                const Vec3 d{dot(curve->f.x, f.x), dot(curve->f.x, f.y), 0.0};
                const double dd = dot(d, d);
                if (dd <= 0.0) continue;
                t = -(q.x * d.x + q.y * d.y) / dd;
                if (curve->reversed) t = -t;
            }
            if (radius(t) <= 1e-7 * size && std::none_of(poles[1].begin(), poles[1].end(), [&](double p) { return std::abs(p - t) < 0.5 * w; })) poles[1].push_back(t);
        }
    }
    void eval(const double c[2], Vec3 &p, Vec3 &du, Vec3 &dv) const override
    {
        Vec3 q, d;
        curve->eval(c[1], q, d);
        q = f.local(q);
        const Vec3 e{dot(d, f.x), dot(d, f.y), dot(d, f.z)};
        const double cu = std::cos(c[0]), su = std::sin(c[0]);
        const Vec3 s{q.x * cu - q.y * su, q.x * su + q.y * cu, q.z};
        p = f.world(s);
        du = f.direction({-s.y, s.x, 0.0});
        dv = f.direction({e.x * cu - e.y * su, e.x * su + e.y * cu, e.z});
    }
    bool locate(const Vec3 &p, const double *hint, double c[2]) const override
    {
        const Vec3 q = f.local(p);
        const auto meridian = [&](const Vec3 &w) {
            const Vec3 l = f.local(w);
            return Vec3{std::hypot(l.x, l.y), l.z, 0.0};
        };
        const auto slope = [&](const Vec3 &w, const Vec3 &d) {
            const Vec3 l = f.local(w);
            const double r = std::hypot(l.x, l.y);
            return Vec3{r > 0.0 ? (l.x * dot(d, f.x) + l.y * dot(d, f.y)) / r : std::hypot(dot(d, f.x), dot(d, f.y)), dot(d, f.z), 0.0};
        };
        c[1] = curve->nearest({std::hypot(q.x, q.y), q.z, 0.0}, meridian, slope, hint ? hint[1] : 0.0, hint != nullptr);
        const Vec3 l = f.local(curve->at(c[1]));
        c[0] = std::atan2(q.y, q.x) - std::atan2(l.y, l.x);
        return distance(at(c), p) <= 1e-3 * size;
    }
};

class SplineSurface final : public Surface
{
public:
    int degree[2] = {0, 0};
    int count[2] = {0, 0};
    std::vector<double> knots[2], weights;
    std::vector<Vec3> points; // [i * count[1] + j]
    double lo[2] = {0, 0}, hi[2] = {0, 0};
    void finish()
    {
        for (int k = 0; k < 2; ++k) {
            lo[k] = knots[k][size_t(degree[k])];
            hi[k] = knots[k][knots[k].size() - size_t(degree[k]) - 1];
            grid[k] = std::clamp(count[k] * 3, 8, 80);
        }
        for (int i = 0; i <= grid[0]; ++i)
            for (int j = 0; j <= grid[1]; ++j) {
                const double c[2] = {lo[0] + (hi[0] - lo[0]) * i / grid[0], lo[1] + (hi[1] - lo[1]) * j / grid[1]};
                samples.push_back(at(c));
            }
        double extent = 0.0;
        for (const Vec3 &p : samples) extent = std::max(extent, distance(p, samples[0]));
        const auto sample = [&](int k, int along, int across) { return samples[size_t(k == 0 ? along * (grid[1] + 1) + across : across * (grid[1] + 1) + along)]; };
        for (int k = 0; k < 2; ++k) {
            const int n = grid[k], m = grid[1 - k];
            bool closed = true;
            for (int j = 0; j <= m; ++j) closed = closed && distance(sample(k, 0, j), sample(k, n, j)) <= 1e-6 * extent;
            for (int side = 0; side < 2; ++side) {
                bool point = true;
                for (int j = 1; j <= m; ++j) point = point && distance(sample(k, side * n, j), sample(k, side * n, 0)) <= 1e-7 * extent;
                if (point) poles[k].push_back(side ? hi[k] : lo[k]);
            }
            if (closed && poles[k].size() < 2) period[k] = hi[k] - lo[k];
        }
    }
    void eval(const double cIn[2], Vec3 &p, Vec3 &du, Vec3 &dv) const override
    {
        double c[2] = {cIn[0], cIn[1]};
        Basis b[2];
        for (int k = 0; k < 2; ++k) {
            if (period[k] > 0.0 && (c[k] < lo[k] || c[k] > hi[k])) c[k] = lo[k] + std::fmod(std::fmod(c[k] - lo[k], period[k]) + period[k], period[k]);
            basisAt(knots[k], degree[k], std::clamp(c[k], lo[k], hi[k]), b[k]);
        }
        Vec3 s, su, sv;
        double w = 0.0, wu = 0.0, wv = 0.0;
        for (int i = 0; i <= degree[0]; ++i)
            for (int j = 0; j <= degree[1]; ++j) {
                const size_t k = size_t(b[0].first + i) * size_t(count[1]) + size_t(b[1].first + j);
                const double wk = weights.empty() ? 1.0 : weights[k];
                const double n = wk * b[0].n[i] * b[1].n[j], nu = wk * b[0].d[i] * b[1].n[j], nv = wk * b[0].n[i] * b[1].d[j];
                s = add(s, mul(points[k], n));
                su = add(su, mul(points[k], nu));
                sv = add(sv, mul(points[k], nv));
                w += n;
                wu += nu;
                wv += nv;
            }
        p = mul(s, 1.0 / w);
        du = mul(sub(su, mul(p, wu)), 1.0 / w);
        dv = mul(sub(sv, mul(p, wv)), 1.0 / w);
    }
    bool locate(const Vec3 &p, const double *hint, double c[2]) const override
    {
        const auto refine = [&](double t[2]) {
            for (int it = 0; it < 60; ++it) {
                Vec3 s, u, v;
                eval(t, s, u, v);
                const Vec3 r = sub(p, s);
                const double uu = dot(u, u), uv = dot(u, v), vv = dot(v, v), ru = dot(r, u), rv = dot(r, v);
                const double e = 1e-12 * (uu + vv);
                const double det = (uu + e) * (vv + e) - uv * uv;
                if (det <= 0.0) break;
                double d[2] = {(ru * (vv + e) - rv * uv) / det, (rv * (uu + e) - ru * uv) / det};
                double moved = 0.0;
                for (int k = 0; k < 2; ++k) {
                    d[k] = std::clamp(d[k], -0.15 * (hi[k] - lo[k]), 0.15 * (hi[k] - lo[k]));
                    double n = t[k] + d[k];
                    if (period[k] <= 0.0) n = std::clamp(n, lo[k], hi[k]);
                    moved = std::max(moved, std::abs(n - t[k]) / (hi[k] - lo[k]));
                    t[k] = n;
                }
                if (moved < 1e-13) break;
            }
            return distance(at(t), p);
        };
        double best = std::numeric_limits<double>::max();
        if (hint) {
            double t[2] = {hint[0], hint[1]};
            best = refine(t);
            c[0] = t[0];
            c[1] = t[1];
            if (best <= 1e-6 * size) return true;
        }
        std::vector<std::pair<double, int>> seeds;
        for (size_t i = 0; i < samples.size(); ++i) seeds.push_back({distance(samples[i], p), int(i)});
        const size_t n = std::min<size_t>(12, seeds.size());
        std::partial_sort(seeds.begin(), seeds.begin() + std::ptrdiff_t(n), seeds.end());
        for (size_t i = 0; i < n && best > 1e-7 * size; ++i) {
            const int k = seeds[i].second;
            double t[2] = {lo[0] + (hi[0] - lo[0]) * (k / (grid[1] + 1)) / grid[0], lo[1] + (hi[1] - lo[1]) * (k % (grid[1] + 1)) / grid[1]};
            const double miss = refine(t);
            if (miss < best) {
                best = miss;
                c[0] = t[0];
                c[1] = t[1];
            }
        }
        return best <= 1e-3 * size;
    }

private:
    int grid[2] = {0, 0};
    std::vector<Vec3> samples;
};

class Offset final : public Surface
{
public:
    std::shared_ptr<Surface> base;
    double by = 0.0;
    void finish()
    {
        for (int k = 0; k < 2; ++k) period[k] = base->period[k];
        sense = base->sense;
    }
    void eval(const double c[2], Vec3 &p, Vec3 &du, Vec3 &dv) const override
    {
        p = point(c);
        Vec3 *const d[2] = {&du, &dv};
        Vec3 q, bu, bv;
        base->eval(c, q, bu, bv);
        for (int k = 0; k < 2; ++k) { // a step of about 1e-5 of the size in space
            const double l = length(k == 0 ? bu : bv);
            const double h = l > 0.0 ? 1e-5 * size / l : 1e-6;
            double a[2] = {c[0], c[1]}, b[2] = {c[0], c[1]};
            a[k] -= h;
            b[k] += h;
            *d[k] = mul(sub(point(b), point(a)), 0.5 / h);
        }
    }
    bool locate(const Vec3 &p, const double *hint, double c[2]) const override
    {
        // The foot of the perpendicular on the base surface has the same parameters.
        base->locate(p, hint, c);
        return distance(at(c), p) <= 1e-3 * size;
    }

private:
    Vec3 point(const double c[2]) const
    {
        Vec3 n;
        const Vec3 p = base->at(c);
        return base->normal(c, n) ? add(p, mul(n, by)) : p;
    }
};

// --------------------------------------------------------------------------------------------------------------- bodies

struct Body
{
    Mesh mesh;
    bool solid = false;            // declared as a solid, not as a surface
    bool closed = false;
    int solids = 0, shells = 0, faces = 0, badFaces = 0;
    double facetingTolerance = 0.0, volumeTolerance = 0.0;
    QString name, colour;
    QStringList problems;          // reasons of unread faces
    std::vector<Id> crossed;       // faces whose contours cross
};

QString crossingContours() { return QStringLiteral("контуры грани пересекаются"); }

/// Turns one solid or surface model into triangles.
class BodyBuilder
{
public:
    /// Edges that need shorter chords: how many times the step is halved.
    using Halvings = std::unordered_map<Id, int>;

    BodyBuilder(const Part21File &file, double length, double angle, double step, const Halvings &halvings, Body &body)
        : m_file(file), m_length(length), m_angle(angle), m_step(step), m_halvings(halvings), m_body(body) {}

    bool shellList(const Record &r, std::vector<std::pair<Id, bool>> &shells, std::vector<std::pair<Id, bool>> &voids) const;
    void build(const std::vector<std::pair<Id, bool>> &shells, const std::vector<std::pair<Id, bool>> &voids);
    /// Faces whose contours still cross, of the given ones. size: extent of the whole body.
    std::vector<Id> crossing(const std::vector<Id> &faces, double size);
    std::vector<Id> edgesOf(Id face) const;
    double size() const { return m_size; }
    bool tessellated(const Record &r);

    static bool isSolid(const Part21File &f, const Record *r)
    {
        for (const char *t : {"MANIFOLD_SOLID_BREP", "FACETED_BREP", "BREP_WITH_VOIDS"})
            if (f.is(r, t)) return true;
        return false;
    }

private:
    struct Bad { QString reason; };
    using Loop = std::vector<int>;
    struct ChartPoint { double c[2]; int vertex; int pole; };   // pole: axis whose value is that of a pole, or -1

    [[noreturn]] static void bad(const QString &reason) { throw Bad{reason}; }
    const Record &record(Id id) const
    {
        const Record *r = m_file.find(id);
        if (!r) bad(QStringLiteral("нет записи #%1").arg(id));
        return *r;
    }
    static View arg(const std::vector<View> &a, size_t i)
    {
        if (i >= a.size()) bad(QStringLiteral("неполная запись"));
        return a[i];
    }
    Vec3 vector(Id id, double scale) const
    {
        const std::vector<View> a = m_file.args(record(id));
        const std::vector<double> v = toNumbers(arg(a, 1));
        if (v.size() < 2 || v.size() > 3) bad(QStringLiteral("точка без координат"));
        const Vec3 p{v[0] * scale, v[1] * scale, v.size() > 2 ? v[2] * scale : 0.0};
        if (!std::isfinite(p.x + p.y + p.z)) bad(QStringLiteral("координаты не читаются"));
        return p;
    }
    Vec3 point(Id id) const { return vector(id, m_length); }
    Frame frame(Id id) const;
    std::shared_ptr<Curve> curve(Id id, int depth = 0);
    std::shared_ptr<Surface> surface(Id id, int depth = 0);
    static std::vector<double> knotVector(const std::vector<double> &mult, const std::vector<double> &values, int degree, int count);
    static std::vector<double> plainKnots(const Part21File &file, const Record &r, bool surface, int degree, int count);

    int vertex(const Vec3 &p)
    {
        m_body.mesh.v.push_back(p);
        return int(m_body.mesh.v.size()) - 1;
    }
    int pointVertex(Id id)
    {
        const auto it = m_points.find(id);
        if (it != m_points.end()) return it->second;
        const int v = vertex(point(id));
        m_points.emplace(id, v);
        return v;
    }
    int vertexPoint(Id id)
    {
        const Record &r = record(id);
        return pointVertex(m_file.is(&r, "VERTEX_POINT") ? toRef(arg(m_file.args(r), 1)) : id);
    }
    const Loop &edge(Id id);
    void sample(const Curve &c, double step, double t0, const Vec3 &p0, double t1, const Vec3 &p1, int depth, Loop &out);
    Loop loop(Id id, bool &single);
    const Vec3 &at(int v) const { return m_body.mesh.v[size_t(v)]; }

    struct FaceJob { Id face = 0, surface = 0; bool sameSense = true; bool turned = false; int shell = 0; std::vector<Loop> loops; };
    void readFace(Id id, bool turned, int shell);
    void fill(const FaceJob &f);
    void fillPlane(const Frame &f, const std::vector<Loop> &loops, bool turned);
    void fillSphere(const Frame &f, double radius, const std::vector<Loop> &loops, double sense, bool turned);
    void fillSurface(const Surface &s, const std::vector<Loop> &loops, bool sameSense, bool turned);
    void fillWholeSurface(const Surface &s, bool turned);
    bool againstNeighbours(const std::vector<Loop> &loops);
    struct Chart
    {
        std::vector<std::vector<std::pair<Vec2, int>>> loops;                 // chart position and vertex
        std::vector<std::pair<Vec2, int>> fixed;                              // points inside the region (poles)
        std::function<bool(const Vec2 &, Vec3 &, Vec3 &, bool &)> surface;    // position, normal, whether the normal exists
        bool turned = false;
    };
    void triangulate(Chart chart);
    static double untangle(Chart &chart, double limit, double same);
    void triangle(int a, int b, int c, bool turned)
    {
        if (a == b || b == c || c == a) return;
        if (turned) std::swap(b, c);
        m_triangles.push_back({{a, b, c}});
        if (m_triangles.size() > kMaxTriangles) bad(QStringLiteral("слишком много треугольников"));
    }

    const Part21File &m_file;
    const double m_length, m_angle, m_step;
    const Halvings &m_halvings;
    Body &m_body;
    double m_size = 0.0;
    std::unordered_map<Id, int> m_points;
    std::unordered_map<Id, Loop> m_edges;
    std::unordered_map<Id, std::shared_ptr<Curve>> m_curves;
    std::unordered_map<Id, std::shared_ptr<Surface>> m_surfaces;
    std::vector<FaceJob> m_faces;
    bool m_directionMatters = false; // a face took the side of its contour that the direction tells
    std::map<std::pair<int, int>, int> m_directed; // how often the contours run along each side
    std::vector<std::array<int, 3>> m_triangles;
};

Frame placement(const Part21File &file, Id id, double unitLength, bool *ok)
{
    Frame f;
    *ok = false;
    const Record *r = file.find(id);
    if (!r) return f;
    const std::vector<View> a = file.args(*r);
    const auto triple = [&](size_t i, double scale, Vec3 &out) {
        const Record *p = i < a.size() ? file.find(toRef(a[i])) : nullptr;
        if (!p) return false;
        const std::vector<View> pa = file.args(*p);
        const std::vector<double> v = pa.size() > 1 ? toNumbers(pa[1]) : std::vector<double>{};
        if (v.size() < 2) return false;
        out = {v[0] * scale, v[1] * scale, v.size() > 2 ? v[2] * scale : 0.0};
        return std::isfinite(out.x + out.y + out.z);
    };
    if (file.is(r, "CARTESIAN_TRANSFORMATION_OPERATOR_3D")) {
        // (name, [name, description,] axis1, axis2, origin, scale, axis3); a complex instance is not supported
        if (!r->type.empty()) {
            size_t i = a.size() >= 8 ? 3 : (a.size() >= 6 ? 1 : 0);
            Vec3 x{1.0, 0.0, 0.0}, y{0.0, 1.0, 0.0}, z{0.0, 0.0, 1.0};
            const bool hasX = triple(i, 1.0, x), hasY = triple(i + 1, 1.0, y), hasZ = triple(i + 4, 1.0, z);
            if (!triple(i + 2, unitLength, f.o)) return f;
            const double s = i + 3 < a.size() ? number(a[i + 3], 1.0) : 1.0;
            if (hasZ || (hasX && hasY)) {
                z = hasZ ? normalized(z) : normalized(cross(x, y));
                x = hasX ? normalized(sub(x, mul(z, dot(x, z)))) : normalized(cross(y, z));
                const Vec3 right = cross(z, x);
                y = hasY && dot(right, y) < 0.0 ? mul(right, -1.0) : right;
            }
            f.x = mul(x, s);
            f.y = mul(y, s);
            f.z = mul(z, s);
            *ok = s > 0.0;
        }
        return f;
    }
    if (!file.is(r, "AXIS2_PLACEMENT_3D") && !file.is(r, "AXIS1_PLACEMENT") && !file.is(r, "AXIS2_PLACEMENT_2D")) return f;
    if (!triple(1, unitLength, f.o)) return f;
    *ok = true;
    if (file.is(r, "AXIS2_PLACEMENT_2D")) return f;
    Vec3 z{0.0, 0.0, 1.0}, x{1.0, 0.0, 0.0};
    triple(2, 1.0, z);
    const bool hasX = file.is(r, "AXIS2_PLACEMENT_3D") && triple(3, 1.0, x);
    f.z = normalized(z);
    Vec3 side = sub(x, mul(f.z, dot(x, f.z)));
    if (length(side) < 1e-9) {
        if (hasX) *ok = false; // the reference direction runs along the axis
        side = sub(Vec3{0.0, 0.0, 1.0}, mul(f.z, f.z.z));
    }
    f.x = normalized(side);
    f.y = cross(f.z, f.x);
    return f;
}

Frame BodyBuilder::frame(Id id) const
{
    bool ok = false;
    const Frame f = placement(m_file, id, m_length, &ok);
    if (!ok) bad(QStringLiteral("система координат не читается"));
    return f;
}

std::vector<double> BodyBuilder::knotVector(const std::vector<double> &mult, const std::vector<double> &values, int degree, int count)
{
    if (mult.size() != values.size() || degree < 1 || degree > kMaxDegree || count <= degree) bad(QStringLiteral("B-сплайн задан неверно"));
    std::vector<double> out;
    for (size_t i = 0; i < mult.size(); ++i) {
        if (!(mult[i] >= 1.0 && mult[i] <= kMaxDegree + 2) || !std::isfinite(values[i]) || (i > 0 && values[i] <= values[i - 1])) bad(QStringLiteral("узлы B-сплайна заданы неверно"));
        out.insert(out.end(), size_t(mult[i]), values[i]);
    }
    if (int(out.size()) != count + degree + 1 || !(out[size_t(count)] > out[size_t(degree)])) bad(QStringLiteral("число узлов B-сплайна не сходится"));
    return out;
}

std::vector<double> BodyBuilder::plainKnots(const Part21File &file, const Record &r, bool surface, int degree, int count)
{
    if (degree < 1 || degree > kMaxDegree || count <= degree) bad(QStringLiteral("B-сплайн задан неверно"));
    std::vector<double> out;
    if (file.is(&r, surface ? "UNIFORM_SURFACE" : "UNIFORM_CURVE")) {
        for (int i = 0; i < count + degree + 1; ++i) out.push_back(i - degree);
        return out;
    }
    const bool bezier = file.is(&r, surface ? "BEZIER_SURFACE" : "BEZIER_CURVE");
    if (!bezier && !file.is(&r, surface ? "QUASI_UNIFORM_SURFACE" : "QUASI_UNIFORM_CURVE")) bad(QStringLiteral("B-сплайн без узлов"));
    if (bezier && (count - 1) % degree != 0) bad(QStringLiteral("кривая Безье задана неверно"));
    out.assign(size_t(degree + 1), 0.0);
    const int inner = count - degree - 1;
    for (int i = 0; i < inner; ++i) out.push_back(bezier ? i / degree + 1 : i + 1);
    out.insert(out.end(), size_t(degree + 1), out.back() + 1.0);
    return out;
}

std::shared_ptr<Curve> BodyBuilder::curve(Id id, int depth)
{
    const auto known = m_curves.find(id);
    if (known != m_curves.end()) return known->second;
    if (depth > 8) bad(QStringLiteral("кривая ссылается сама на себя"));
    const Record &r = record(id);
    const std::vector<View> a = m_file.args(r);
    auto c = std::make_shared<Curve>();
    const auto is = [&](const char *t) { return m_file.is(&r, t); };
    if (is("LINE")) {
        c->f.o = point(toRef(arg(a, 1)));
        const std::vector<View> v = m_file.args(record(toRef(arg(a, 2))));
        c->f.x = mul(normalized(vector(toRef(arg(v, 1)), 1.0)), number(arg(v, 2), 1.0) * m_length);
        if (dot(c->f.x, c->f.x) <= 0.0) bad(QStringLiteral("прямая без направления"));
    } else if (is("CIRCLE") || is("ELLIPSE")) {
        c->kind = Curve::Conic;
        c->f = frame(toRef(arg(a, 1)));
        c->a = number(arg(a, 2)) * m_length;
        c->b = is("CIRCLE") ? c->a : number(arg(a, 3)) * m_length;
        if (!(c->a > 0.0 && c->b > 0.0)) bad(QStringLiteral("окружность без радиуса"));
    } else if (is("PARABOLA") || is("HYPERBOLA")) {
        c->kind = is("PARABOLA") ? Curve::Parabola : Curve::Hyperbola;
        c->f = frame(toRef(arg(a, 1)));
        c->a = number(arg(a, 2)) * m_length;
        c->b = c->kind == Curve::Hyperbola ? number(arg(a, 3)) * m_length : 1.0;
        if (!(c->a > 0.0 && c->b > 0.0)) bad(QStringLiteral("коническая кривая задана неверно"));
    } else if (is("POLYLINE")) {
        c->kind = Curve::Polyline;
        for (Id p : toRefs(arg(a, 1))) c->points.push_back(point(p));
        if (c->points.size() < 2) bad(QStringLiteral("ломаная без точек"));
    } else if (is("SURFACE_CURVE") || is("SEAM_CURVE") || is("INTERSECTION_CURVE")) {
        c = curve(toRef(arg(a, 1)), depth + 1);
        m_curves.emplace(id, c);
        return c;
    } else if (is("TRIMMED_CURVE")) {
        c = std::make_shared<Curve>(*curve(toRef(arg(a, 1)), depth + 1));
        if (isFalse(arg(a, 4))) {
            c->reversed = !c->reversed;
            c->table.clear();
            c->tablePoints.clear();
            c->period = 0.0;
            c->lo = c->hi = 0.0;
            c->finish();
        }
        m_curves.emplace(id, c);
        return c;
    } else if (is("B_SPLINE_CURVE") || is("B_SPLINE_CURVE_WITH_KNOTS") || is("BEZIER_CURVE") || is("QUASI_UNIFORM_CURVE") || is("UNIFORM_CURVE")) {
        c->kind = Curve::Spline;
        const bool complex = r.type.empty();
        const std::vector<View> s = complex ? split(m_file.part(r, "B_SPLINE_CURVE")) : a;
        const size_t k = complex ? 0 : 1;
        c->degree = int(number(arg(s, k)));
        for (Id p : toRefs(arg(s, k + 1))) c->points.push_back(point(p));
        if (is("B_SPLINE_CURVE_WITH_KNOTS")) {
            const std::vector<View> n = complex ? split(m_file.part(r, "B_SPLINE_CURVE_WITH_KNOTS")) : std::vector<View>(a.begin() + std::ptrdiff_t(std::min<size_t>(6, a.size())), a.end());
            c->knots = knotVector(toNumbers(arg(n, 0)), toNumbers(arg(n, 1)), c->degree, int(c->points.size()));
        } else {
            c->knots = plainKnots(m_file, r, false, c->degree, int(c->points.size()));
        }
        if (is("RATIONAL_B_SPLINE_CURVE")) {
            c->weights = toNumbers(arg(split(m_file.part(r, "RATIONAL_B_SPLINE_CURVE")), 0));
            if (c->weights.size() != c->points.size() || std::any_of(c->weights.begin(), c->weights.end(), [](double w) { return !(w > 0.0); })) bad(QStringLiteral("веса B-сплайна заданы неверно"));
        }
    } else {
        bad(QStringLiteral("кривая %1 не поддерживается").arg(QString::fromLatin1(r.type.data(), qsizetype(r.type.size()))));
    }
    c->finish();
    m_curves.emplace(id, c);
    return c;
}

std::shared_ptr<Surface> BodyBuilder::surface(Id id, int depth)
{
    const auto known = m_surfaces.find(id);
    if (known != m_surfaces.end()) return known->second;
    if (depth > 8) bad(QStringLiteral("поверхность ссылается сама на себя"));
    const Record &r = record(id);
    const std::vector<View> a = m_file.args(r);
    const auto is = [&](const char *t) { return m_file.is(&r, t); };
    const auto store = [&](std::shared_ptr<Surface> s) {
        m_surfaces.emplace(id, s);
        return s;
    };
    if (is("CYLINDRICAL_SURFACE") || is("CONICAL_SURFACE")) {
        auto s = std::make_shared<CylinderOrCone>();
        s->size = m_size;
        s->f = frame(toRef(arg(a, 1)));
        s->r = number(arg(a, 2), -1.0) * m_length;
        if (is("CONICAL_SURFACE")) s->slope = std::tan(number(arg(a, 3)) * m_angle);
        if (s->r < 0.0 || (s->r == 0.0 && s->slope == 0.0) || std::abs(s->slope) > 1e6) bad(QStringLiteral("цилиндр или конус задан неверно"));
        s->finish();
        return store(s);
    }
    if (is("TOROIDAL_SURFACE") || is("DEGENERATE_TOROIDAL_SURFACE")) {
        auto s = std::make_shared<Torus>();
        s->size = m_size;
        s->f = frame(toRef(arg(a, 1)));
        s->major = number(arg(a, 2)) * m_length;
        s->minor = number(arg(a, 3)) * m_length;
        if (!(s->minor > 0.0) || s->major < 0.0 || (a.size() > 4 && isFalse(a[4]))) bad(QStringLiteral("тор задан неверно или вырожден"));
        s->finish();
        return store(s);
    }
    if (is("SURFACE_OF_LINEAR_EXTRUSION")) {
        auto s = std::make_shared<Extrusion>();
        s->size = m_size;
        s->curve = curve(toRef(arg(a, 1)));
        const std::vector<View> v = m_file.args(record(toRef(arg(a, 2))));
        s->v = mul(normalized(vector(toRef(arg(v, 1)), 1.0)), number(arg(v, 2), 1.0) * m_length);
        if (dot(s->v, s->v) <= 0.0) bad(QStringLiteral("поверхность выдавливания без направления"));
        s->finish();
        return store(s);
    }
    if (is("SURFACE_OF_REVOLUTION")) {
        auto s = std::make_shared<Revolution>();
        s->size = m_size;
        s->curve = curve(toRef(arg(a, 1)));
        s->f = frame(toRef(arg(a, 2)));
        s->finish();
        return store(s);
    }
    if (is("OFFSET_SURFACE")) {
        auto s = std::make_shared<Offset>();
        s->size = m_size;
        s->base = surface(toRef(arg(a, 1)), depth + 1);
        s->by = number(arg(a, 2)) * m_length;
        s->finish();
        return store(s);
    }
    if (is("RECTANGULAR_TRIMMED_SURFACE")) {
        const std::shared_ptr<Surface> base = surface(toRef(arg(a, 1)), depth + 1);
        if (isFalse(arg(a, 6)) != isFalse(arg(a, 7))) bad(QStringLiteral("обрезанная поверхность с обратным направлением не поддерживается"));
        return store(base);
    }
    if (is("B_SPLINE_SURFACE") || is("B_SPLINE_SURFACE_WITH_KNOTS") || is("BEZIER_SURFACE") || is("QUASI_UNIFORM_SURFACE") || is("UNIFORM_SURFACE")) {
        auto s = std::make_shared<SplineSurface>();
        s->size = m_size;
        const bool complex = r.type.empty();
        const std::vector<View> b = complex ? split(m_file.part(r, "B_SPLINE_SURFACE")) : a;
        const size_t k = complex ? 0 : 1;
        s->degree[0] = int(number(arg(b, k)));
        s->degree[1] = int(number(arg(b, k + 1)));
        const std::vector<View> rows = split(unwrapped(arg(b, k + 2)));
        s->count[0] = int(rows.size());
        for (View row : rows) {
            const std::vector<Id> ids = toRefs(row);
            if (s->count[1] != 0 && int(ids.size()) != s->count[1]) bad(QStringLiteral("сетка точек B-сплайна неполная"));
            s->count[1] = int(ids.size());
            for (Id p : ids) s->points.push_back(point(p));
        }
        if (is("B_SPLINE_SURFACE_WITH_KNOTS")) {
            const std::vector<View> n = complex ? split(m_file.part(r, "B_SPLINE_SURFACE_WITH_KNOTS")) : std::vector<View>(a.begin() + std::ptrdiff_t(std::min<size_t>(8, a.size())), a.end());
            for (int i = 0; i < 2; ++i) s->knots[i] = knotVector(toNumbers(arg(n, size_t(i))), toNumbers(arg(n, size_t(i + 2))), s->degree[i], s->count[i]);
        } else {
            for (int i = 0; i < 2; ++i) s->knots[i] = plainKnots(m_file, r, true, s->degree[i], s->count[i]);
        }
        if (is("RATIONAL_B_SPLINE_SURFACE")) {
            for (View row : split(unwrapped(arg(split(m_file.part(r, "RATIONAL_B_SPLINE_SURFACE")), 0))))
                for (double w : toNumbers(row)) s->weights.push_back(w);
            if (s->weights.size() != s->points.size() || std::any_of(s->weights.begin(), s->weights.end(), [](double w) { return !(w > 0.0); })) bad(QStringLiteral("веса B-сплайна заданы неверно"));
        }
        s->finish();
        return store(s);
    }
    bad(QStringLiteral("поверхность %1 не поддерживается").arg(QString::fromLatin1(r.type.data(), qsizetype(r.type.size()))));
}

// ---------------------------------------------------------------------------------------------------------- edges, loops

void BodyBuilder::sample(const Curve &c, double step, double t0, const Vec3 &p0, double t1, const Vec3 &p1, int depth, Loop &out)
{
    const double t = 0.5 * (t0 + t1);
    const Vec3 p = c.at(t), a = sub(p, p0), b = sub(p1, p);
    const double turn = std::atan2(length(cross(a, b)), dot(a, b));
    if (depth <= 0 || turn <= 0.5 * step * 1.0001 || length(a) + length(b) <= 1e-9 * (length(p0) + length(p1)) + 1e-9) return;
    sample(c, step, t0, p0, t, p, depth - 1, out);
    out.push_back(vertex(p));
    sample(c, step, t, p, t1, p1, depth - 1, out);
}

const BodyBuilder::Loop &BodyBuilder::edge(Id id)
{
    const auto known = m_edges.find(id);
    if (known != m_edges.end()) return known->second;
    const Record &r = record(id);
    if (!m_file.is(&r, "EDGE_CURVE")) bad(QStringLiteral("ребро без кривой"));
    const std::vector<View> a = m_file.args(r);
    const int v0 = vertexPoint(toRef(arg(a, 1))), v1 = vertexPoint(toRef(arg(a, 2)));
    const std::shared_ptr<Curve> c = curve(toRef(arg(a, 3)));
    const bool forward = !isFalse(arg(a, 4));
    const Vec3 p0 = at(v0), p1 = at(v1);
    const auto finer = m_halvings.find(id);
    const double step = finer == m_halvings.end() ? m_step : std::ldexp(m_step, -finer->second);
    Loop out{v0};
    const bool closed = v0 == v1 || distance(p0, p1) <= 1e-9 * (1.0 + length(p0));
    if (c->kind != Curve::Line) {
        double t0 = c->locate(p0), t1 = closed ? t0 : c->locate(p1);
        if (c->period > 0.0) {
            if (closed) {
                t1 = t0 + (forward ? c->period : -c->period);
            } else {
                double turn = std::fmod(t1 - t0, c->period);
                if (forward && turn <= 0.0) turn += c->period;
                if (!forward && turn >= 0.0) turn -= c->period;
                t1 = t0 + turn;
            }
        } else if (closed) {
            t0 = forward ? c->lo : c->hi;
            t1 = forward ? c->hi : c->lo;
        }
        double extent = c->a;
        for (const Vec3 &q : c->points) extent = std::max(extent, distance(q, c->points.front()));
        const double gap = std::max(distance(c->at(t0), p0), distance(c->at(t1), p1));
        if (gap > 0.06 * distance(p0, p1) + 0.005 * extent + 1e-3 && c->kind != Curve::Polyline) bad(QStringLiteral("конец ребра не лежит на его кривой"));
        if (c->kind == Curve::Conic) {
            const double turn = std::abs(t1 - t0);
            const int n = std::max(closed ? 8 : 1, int(std::ceil(turn / step - 1e-6)));
            for (int i = 1; i < n; ++i) out.push_back(vertex(c->at(t0 + (t1 - t0) * i / n)));
        } else {
            // Split at the knots, then where the curve turns.
            std::vector<double> stops{t0};
            std::vector<double> inner;
            if (c->kind == Curve::Polyline) {
                for (size_t i = 1; i + 1 < c->points.size(); ++i) inner.push_back(c->reversed ? -double(i) : double(i));
            } else if (c->kind == Curve::Spline) {
                double last = std::numeric_limits<double>::quiet_NaN();
                for (double k : c->knots) {
                    if (k == last) continue;
                    if (!std::isnan(last))
                        for (int i = 1; i < std::max(2, c->degree); ++i) inner.push_back(last + (k - last) * i / std::max(2, c->degree));
                    inner.push_back(k);
                    last = k;
                }
                if (c->reversed)
                    for (double &k : inner) k = -k;
            } else {
                for (int i = 1; i < 8; ++i) inner.push_back(t0 + (t1 - t0) * i / 8);
            }
            const double lo = std::min(t0, t1), hi = std::max(t0, t1), gap = 1e-9 * (hi - lo);
            std::vector<double> used;
            for (double k : inner)
                for (int s = c->period > 0.0 ? -2 : 0; s <= (c->period > 0.0 ? 2 : 0); ++s) {
                    const double t = k + s * c->period;
                    if (t > lo + gap && t < hi - gap) used.push_back(t);
                }
            std::sort(used.begin(), used.end());
            if (t1 < t0) std::reverse(used.begin(), used.end());
            for (double t : used)
                if (std::abs(t - stops.back()) > gap) stops.push_back(t);
            stops.push_back(t1);
            Vec3 before = p0;
            for (size_t i = 1; i < stops.size(); ++i) {
                const bool end = i + 1 == stops.size();
                const Vec3 p = end ? p1 : c->at(stops[i]);
                sample(*c, step, stops[i - 1], before, stops[i], p, 12, out);
                if (!end && distance(p, at(out.back())) > 1e-9 * (1.0 + length(p))) out.push_back(vertex(p));
                before = p;
            }
            // Points where the curve hardly turns are not needed: they would only make thin triangles.
            const double enough = c->kind == Curve::Polyline ? 1e-7 : 0.75 * step;
            Loop thin{out.front()};
            double turned = 0.0;
            for (size_t i = 1; i < out.size(); ++i) {
                const Vec3 &next = i + 1 < out.size() ? at(out[i + 1]) : p1;
                const Vec3 u = sub(at(out[i]), at(out[i - 1])), w = sub(next, at(out[i]));
                turned += std::atan2(length(cross(u, w)), dot(u, w));
                if (turned <= enough) continue;
                thin.push_back(out[i]);
                turned = 0.0;
            }
            out = std::move(thin);
        }
        if (closed && out.size() < 3) bad(QStringLiteral("замкнутое ребро вырождено"));
    }
    if (v1 != v0) out.push_back(v1);
    else if (out.size() > 1) out.push_back(v0);
    return m_edges.emplace(id, std::move(out)).first->second;
}

BodyBuilder::Loop BodyBuilder::loop(Id id, bool &single)
{
    const Record &r = record(id);
    const std::vector<View> a = m_file.args(r);
    Loop out;
    single = false;
    if (m_file.is(&r, "POLY_LOOP")) {
        for (Id p : toRefs(arg(a, 1))) out.push_back(pointVertex(p));
    } else if (m_file.is(&r, "VERTEX_LOOP")) {
        single = true;
    } else if (m_file.is(&r, "EDGE_LOOP")) {
        std::vector<Loop> chains;
        for (Id e : toRefs(arg(a, 1))) {
            const Record &o = record(e);
            Id curveId = e;
            bool forward = true;
            if (m_file.is(&o, "ORIENTED_EDGE")) {
                const std::vector<View> oa = m_file.args(o);
                curveId = toRef(arg(oa, 3));
                forward = !isFalse(arg(oa, 4));
            }
            Loop chain = edge(curveId);
            if (!forward) std::reverse(chain.begin(), chain.end());
            chains.push_back(std::move(chain));
        }
        for (size_t i = 0; i < chains.size(); ++i) {
            const int end = chains[i].back(), next = chains[(i + 1) % chains.size()].front();
            if (end != next && distance(at(end), at(next)) > 1e-3 + 1e-6 * length(at(end))) bad(QStringLiteral("контур грани не замкнут"));
            // Vertices given twice keep both, the weld at the end joins them.
            out.insert(out.end(), chains[i].begin(), chains[i].end() - (end == next || chains[i].size() == 1 ? 1 : 0));
            if (chains[i].size() == 1 && end != next) out.push_back(end);
        }
    } else {
        bad(QStringLiteral("контур %1 не поддерживается").arg(QString::fromLatin1(r.type.data(), qsizetype(r.type.size()))));
    }
    Loop clean;
    for (int v : out)
        if (clean.empty() || clean.back() != v) clean.push_back(v);
    while (clean.size() > 1 && clean.front() == clean.back()) clean.pop_back();
    if (!single && clean.size() < 2) single = true; // shrunk to one point
    return clean;
}

// --------------------------------------------------------------------------------------------------------------- faces

void BodyBuilder::readFace(Id id, bool turned, int shell)
{
    const Record &r = record(id);
    const std::vector<View> a = m_file.args(r);
    if (m_file.is(&r, "ORIENTED_FACE")) {
        readFace(toRef(arg(a, 2)), turned != isFalse(arg(a, 3)), shell);
        return;
    }
    FaceJob f;
    f.face = id;
    f.turned = turned;
    f.shell = shell;
    if (m_file.is(&r, "ADVANCED_FACE") || m_file.is(&r, "FACE_SURFACE")) {
        f.surface = toRef(arg(a, 2));
        f.sameSense = !isFalse(arg(a, 3));
    } else if (!m_file.is(&r, "FACE")) {
        bad(QStringLiteral("грань %1 не поддерживается").arg(QString::fromLatin1(r.type.data(), qsizetype(r.type.size()))));
    }
    for (Id b : toRefs(arg(a, 1))) {
        const std::vector<View> ba = m_file.args(record(b));
        bool single = false;
        Loop l = loop(toRef(arg(ba, 1)), single);
        if (single) continue;
        if (ba.size() > 2 && isFalse(ba[2])) std::reverse(l.begin(), l.end());
        f.loops.push_back(std::move(l));
    }
    m_faces.push_back(std::move(f));
}

void BodyBuilder::fill(const FaceJob &f)
{
    const Record *s = f.surface ? m_file.find(f.surface) : nullptr;
    if (!s || m_file.is(s, "PLANE")) {
        Frame plane;
        double sense = f.sameSense ? 1.0 : -1.0;
        if (s) {
            plane = frame(toRef(arg(m_file.args(*s), 1)));
        } else {
            if (f.surface) bad(QStringLiteral("у грани нет поверхности"));
            if (f.loops.empty()) bad(QStringLiteral("у грани нет контура"));
            Vec3 n; // a face without a surface is flat, its contour gives the normal
            for (const Loop &l : f.loops) {
                Vec3 m;
                for (size_t i = 0; i < l.size(); ++i) m = add(m, cross(sub(at(l[i]), at(l[0])), sub(at(l[(i + 1) % l.size()]), at(l[0]))));
                if (dot(m, m) > dot(n, n)) n = m;
            }
            if (dot(n, n) <= 0.0) return;
            plane.o = at(f.loops[0][0]);
            plane.z = normalized(n);
            basisFor(plane.z, plane.x, plane.y);
            sense = 1.0;
        }
        if (f.loops.empty()) bad(QStringLiteral("плоская грань без границы"));
        fillPlane(plane, f.loops, (sense < 0.0) != f.turned);
        return;
    }
    if (m_file.is(s, "SPHERICAL_SURFACE")) {
        const std::vector<View> a = m_file.args(*s);
        const double r = number(arg(a, 2)) * m_length;
        if (!(r > 0.0)) bad(QStringLiteral("сфера без радиуса"));
        fillSphere(frame(toRef(arg(a, 1))), r, f.loops, f.sameSense ? 1.0 : -1.0, (!f.sameSense) != f.turned);
        return;
    }
    const std::shared_ptr<Surface> surf = surface(f.surface);
    if (f.loops.empty()) fillWholeSurface(*surf, ((surf->sense < 0.0) != !f.sameSense) != f.turned);
    else fillSurface(*surf, f.loops, f.sameSense, f.turned);
}

void BodyBuilder::fillPlane(const Frame &f, const std::vector<Loop> &loops, bool turned)
{
    if (loops.size() == 1 && loops[0].size() == 3) { // files of triangles hold hundreds of thousands of these
        const Vec3 n = cross(sub(at(loops[0][1]), at(loops[0][0])), sub(at(loops[0][2]), at(loops[0][0])));
        triangle(loops[0][0], loops[0][1], loops[0][2], (dot(n, f.z) < 0.0) != turned);
        return;
    }
    Chart c;
    c.turned = turned;
    double off = 0.0, extent = 0.0;
    for (const Loop &l : loops) {
        std::vector<std::pair<Vec2, int>> flat;
        for (int v : l) {
            const Vec3 p = f.local(at(v));
            flat.push_back({{p.x, p.y}, v});
            off = std::max(off, std::abs(p.z));
            extent = std::max(extent, distance(at(v), at(loops[0][0])));
        }
        c.loops.push_back(std::move(flat));
    }
    if (off > 2e-3 * extent) bad(QStringLiteral("контур плоской грани не лежит в её плоскости"));
    m_body.facetingTolerance = std::max(m_body.facetingTolerance, off);
    triangulate(c);
}

/// A part of a sphere is mapped to the plane from a point that the face does not contain.
void BodyBuilder::fillSphere(const Frame &f, double radius, const std::vector<Loop> &loops, double sense, bool turned)
{
    std::map<std::pair<int, int>, int> directed;
    for (const Loop &l : loops)
        for (size_t i = 0; i < l.size(); ++i) {
            const int a = l[i], b = l[(i + 1) % l.size()];
            const auto back = directed.find({b, a});
            if (back != directed.end()) { // a seam runs both ways
                if (--back->second == 0) directed.erase(back);
            } else {
                ++directed[{a, b}];
            }
        }
    for (const Loop &l : loops)
        for (int v : l) {
            const double off = std::abs(distance(at(v), f.o) - radius);
            if (off > 1e-3 * m_size) bad(QStringLiteral("граница не лежит на поверхности"));
            m_body.facetingTolerance = std::max(m_body.facetingTolerance, off);
        }
    const auto point = [&](const Vec3 &unit) { return add(f.o, mul(unit, radius)); };
    if (directed.empty()) {
        const int columns = std::max(8, int(std::ceil(2.0 * kPi / m_step - 1e-6))), rows = std::max(4, columns / 2);
        std::vector<std::vector<int>> grid;
        for (int i = 0; i <= rows; ++i) {
            const double v = -0.5 * kPi + kPi * i / rows;
            std::vector<int> row;
            const bool pole = i == 0 || i == rows;
            for (int j = 0; j < (pole ? 1 : columns); ++j) {
                const double u = 2.0 * kPi * j / columns;
                row.push_back(vertex(point(f.direction(pole ? Vec3{0.0, 0.0, i ? 1.0 : -1.0} : Vec3{std::cos(v) * std::cos(u), std::cos(v) * std::sin(u), std::sin(v)}))));
            }
            grid.push_back(row);
        }
        for (int i = 0; i < rows; ++i)
            for (int j = 0; j < columns; ++j) {
                const auto pick = [&](int row, int col) { return grid[size_t(row)][size_t(col) % grid[size_t(row)].size()]; };
                triangle(pick(i, j), pick(i, j + 1), pick(i + 1, j + 1), turned);
                triangle(pick(i, j), pick(i + 1, j + 1), pick(i + 1, j), turned);
            }
        const double dev = radius * (1.0 - std::cos(kPi / columns) * std::cos(0.5 * kPi / rows));
        m_body.facetingTolerance = std::max(m_body.facetingTolerance, dev);
        m_body.volumeTolerance += dev * 4.0 * kPi * radius * radius;
        return;
    }
    // The direction of the contour is all that tells a cap from the rest of the sphere.
    if (againstNeighbours(loops)) bad(QStringLiteral("направление контура противоречит соседним граням"));
    m_directionMatters = true;

    const auto unit = [&](int v) { return normalized(sub(at(v), f.o)); };
    const auto chartOf = [&](const Vec3 &away) {
        Frame c;
        c.z = mul(away, -1.0);
        basisFor(c.z, c.x, c.y);
        return c;
    };
    const auto flatten = [](const Frame &c, const Vec3 &p) {
        const double w = std::max(1e-12, 1.0 + dot(p, c.z));
        return Vec2{dot(p, c.x) / w, dot(p, c.y) / w};
    };
    // A point just to the right of the boundary lies outside the face.
    const auto first = std::max_element(directed.begin(), directed.end(), [&](const auto &p, const auto &q) {
        return distance(at(p.first.first), at(p.first.second)) < distance(at(q.first.first), at(q.first.second));
    })->first;
    const Vec3 a = unit(first.first), b = unit(first.second), middle = normalized(add(a, b));
    const Vec3 left = normalized(cross(mul(middle, sense), sub(b, a)));
    Frame chart = chartOf(normalized(sub(middle, mul(left, std::min(0.05, 0.2 * distance(a, b))))));
    // Take the outside point farthest from the boundary: the map distorts least from there.
    std::vector<std::pair<Vec2, Vec2>> sides;
    for (const auto &e : directed) sides.push_back({flatten(chart, unit(e.first.first)), flatten(chart, unit(e.first.second))});
    double best = 0.0;
    Vec3 away;
    for (int i = 0; i < 400; ++i) {
        const double z = 1.0 - (2.0 * i + 1.0) / 400.0, t = i * 2.399963229728653, r = std::sqrt(1.0 - z * z);
        const Vec3 p{r * std::cos(t), r * std::sin(t), z};
        double nearest = 4.0;
        for (const auto &e : directed) nearest = std::min(nearest, distance(p, unit(e.first.first)));
        if (nearest <= best) continue;
        const Vec2 q = flatten(chart, p);
        bool inside = false;
        for (const auto &s : sides)
            if ((s.first.y > q.y) != (s.second.y > q.y) && q.x < s.first.x + (q.y - s.first.y) * (s.second.x - s.first.x) / (s.second.y - s.first.y)) inside = !inside;
        if (inside) continue;
        best = nearest;
        away = p;
    }
    if (best > 0.2) chart = chartOf(away);
    Chart c;
    for (const Loop &l : loops) {
        std::vector<std::pair<Vec2, int>> flat;
        for (int v : l) flat.push_back({flatten(chart, unit(v)), v});
        c.loops.push_back(std::move(flat));
    }
    c.turned = turned;
    c.surface = [&, chart](const Vec2 &q, Vec3 &p, Vec3 &n, bool &hasNormal) {
        const double s = q.x * q.x + q.y * q.y;
        n = mul(add(add(mul(chart.x, 2.0 * q.x), mul(chart.y, 2.0 * q.y)), mul(chart.z, 1.0 - s)), 1.0 / (1.0 + s));
        p = point(n);
        hasNormal = true;
        return true;
    };
    triangulate(c);
}

void BodyBuilder::fillWholeSurface(const Surface &s, bool turned)
{
    // No boundary: the surface closes in both directions (torus), or in one with a pole at each end of the other.
    int around = 0;
    double lo = 0.0, hi = 0.0;
    const bool torus = s.period[0] > 0.0 && s.period[1] > 0.0;
    if (torus) {
        hi = s.period[1];
    } else {
        around = s.period[0] > 0.0 ? 0 : 1;
        const std::vector<double> &poles = s.poles[1 - around];
        if (!(s.period[around] > 0.0) || poles.size() != 2) bad(QStringLiteral("грань без границы на незамкнутой поверхности"));
        lo = std::min(poles[0], poles[1]);
        hi = std::max(poles[0], poles[1]);
    }
    const auto position = [&](double i, double j, int n) {
        const double u = s.period[around] * i / n, v = lo + (hi - lo) * j / n;
        std::array<double, 2> c{{u, v}};
        if (around == 1) std::swap(c[0], c[1]);
        return s.at(c.data());
    };
    const auto deviation = [&](int n) {
        double dev = 0.0;
        for (int i = 0; i < n; ++i)
            for (int j = 0; j < n; ++j)
                dev = std::max(dev, distance(position(i + 0.5, j + 0.5, n), mul(add(position(i, j, n), position(i + 1, j + 1, n)), 0.5)));
        return dev;
    };
    int n = std::max(8, int(std::ceil(2.0 * kPi / m_step - 1e-6)));
    double dev = deviation(n);
    while (dev > 0.004 * m_size && n < 200) dev = deviation(n *= 2);
    if (dev > 0.02 * m_size) bad(QStringLiteral("замкнутая поверхность слишком сложна"));
    const int rows = torus ? n : n + 1;
    std::vector<int> grid;
    for (int j = 0; j < rows; ++j) {
        const bool pole = !torus && (j == 0 || j == n);
        for (int i = 0; i < n; ++i) grid.push_back(pole && i > 0 ? grid.back() : vertex(position(i, j, n)));
    }
    double area = 0.0;
    const bool flip = turned != (around == 1);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j) {
            const auto pick = [&](int a, int b) { return grid[size_t((b % rows) * n + a % n)]; };
            const int q[4] = {pick(i, j), pick(i + 1, j), pick(i + 1, j + 1), pick(i, j + 1)};
            triangle(q[0], q[1], q[2], flip);
            triangle(q[0], q[2], q[3], flip);
            area += length(cross(sub(at(q[2]), at(q[0])), sub(at(q[3]), at(q[1])))) * 0.5;
        }
    m_body.facetingTolerance = std::max(m_body.facetingTolerance, dev);
    m_body.volumeTolerance += dev * area;
}

/// Neighbouring faces run along their common edge in opposite directions. Some files give the contour of a face the wrong way.
bool BodyBuilder::againstNeighbours(const std::vector<Loop> &loops)
{
    if (m_directed.empty())
        for (const FaceJob &f : m_faces)
            for (const Loop &l : f.loops)
                for (size_t i = 0; i < l.size(); ++i) ++m_directed[{l[i], l[(i + 1) % l.size()]}];
    int same = 0, opposite = 0;
    for (const Loop &l : loops)
        for (size_t i = 0; i < l.size(); ++i) {
            const int a = l[i], b = l[(i + 1) % l.size()];
            same += m_directed[{a, b}] > 1;
            opposite += m_directed[{b, a}] > 0;
        }
    return same > opposite;
}

void BodyBuilder::fillSurface(const Surface &s, const std::vector<Loop> &loops, bool sameSense, bool turned)
{
    const bool reverse = !sameSense != (s.sense < 0.0); // face normal opposite to du x dv
    struct Path { std::vector<ChartPoint> p; int winding[2] = {0, 0}; };
    std::vector<Path> paths;
    double misfit = 0.0; // of the contour and the surface
    double lowest[2] = {1e300, 1e300}, highest[2] = {-1e300, -1e300};

    // 1. Follow every contour in the parameters of the surface without jumps at its seams.
    for (const Loop &source : loops) {
        Loop l = source;
        if (reverse) std::reverse(l.begin(), l.end());
        Path path;
        double hint[2] = {0.0, 0.0};
        bool hasHint = false;
        std::vector<size_t> passes; // positions of pole points
        int free = -1;              // the parameter that jumps there
        const auto poleOf = [&](const double c[2]) {
            for (int k = 0; k < 2; ++k)
                for (double pole : s.poles[k]) {
                    double q[2] = {c[0], c[1]};
                    q[k] = pole;
                    if (distance(s.at(q), s.at(c)) <= 1e-7 * s.size) return std::make_pair(k, pole);
                }
            return std::make_pair(-1, 0.0);
        };
        const auto place = [&](int v, ChartPoint &out) {
            out.vertex = v;
            out.pole = -1;
            const double off = s.locate(at(v), hasHint ? hint : nullptr, out.c) ? distance(s.at(out.c), at(v)) : 1e300;
            if (off > 1e-3 * s.size) bad(QStringLiteral("граница не лежит на поверхности"));
            misfit = std::max(misfit, off);
            const auto pole = poleOf(out.c);
            if (pole.first >= 0) {
                out.pole = pole.first;
                out.c[pole.first] = pole.second;
                if (hasHint) out.c[1 - pole.first] = hint[1 - pole.first];
            }
            for (int k = 0; k < 2; ++k)
                if (hasHint && s.period[k] > 0.0) out.c[k] += s.period[k] * std::round((hint[k] - out.c[k]) / s.period[k]);
            hint[0] = out.c[0];
            hint[1] = out.c[1];
            hasHint = true;
        };
        // Begin away from the poles.
        size_t begin = 0;
        for (; begin < l.size(); ++begin) {
            double c[2];
            if (s.locate(at(l[begin]), nullptr, c) && poleOf(c).first < 0) break;
        }
        if (begin == l.size()) bad(QStringLiteral("граница вырождена"));
        std::rotate(l.begin(), l.begin() + std::ptrdiff_t(begin), l.end());
        for (size_t i = 0; i < l.size(); ++i) {
            ChartPoint q;
            place(l[i], q);
            path.p.push_back(q);
            if (q.pole < 0) continue;
            // Leave the pole along the parameter line of the next point.
            passes.push_back(path.p.size());
            const int pole = q.pole;
            if (free >= 0 && free != 1 - pole) bad(QStringLiteral("граница проходит через разные особые точки"));
            free = 1 - pole;
            ChartPoint next;
            double keep[2] = {hint[0], hint[1]};
            const int nextVertex = l[(i + 1) % l.size()];
            place(nextVertex, next);
            q.c[free] = next.pole < 0 ? next.c[free] : q.c[free];
            path.p.push_back(q);
            hint[pole] = keep[pole];
            hint[free] = q.c[free];
        }
        ChartPoint last;
        place(l[0], last);
        const auto shift = [&](size_t from, size_t to, int k, double by) {
            for (size_t i = from; i < to; ++i) path.p[i].c[k] += by;
        };
        const auto area = [&] {
            std::vector<Vec2> poly;
            for (const ChartPoint &q : path.p) poly.push_back({q.c[0], q.c[1]});
            return signedArea(poly);
        };
        for (int k = 0; k < 2; ++k) {
            if (s.period[k] <= 0.0) continue;
            path.winding[k] = int(std::lround((last.c[k] - path.p[0].c[k]) / s.period[k]));
            if (k != free) continue;
            if (path.winding[k] != 0) {
                shift(passes.back(), path.p.size(), k, -path.winding[k] * s.period[k]);
                path.winding[k] = 0;
            }
            if (passes.size() == 2) {
                // Between two poles both sides of the contour are possible, the direction of the contour decides.
                const double unit = 1e-6 * s.period[k];
                double chosen = 0.0, smallest = 1e300;
                for (int t = -1; t <= 1; ++t) {
                    shift(passes[0], passes[1], k, t * s.period[k]);
                    const double now = area();
                    if (now > unit * 1e-6 && now < smallest) {
                        smallest = now;
                        chosen = t * s.period[k];
                    }
                    shift(passes[0], passes[1], k, -t * s.period[k]);
                }
                shift(passes[0], passes[1], k, chosen);
            }
        }
        for (const ChartPoint &q : path.p)
            for (int k = 0; k < 2; ++k) {
                lowest[k] = std::min(lowest[k], q.c[k]);
                highest[k] = std::max(highest[k], q.c[k]);
            }
        paths.push_back(std::move(path));
    }

    m_body.facetingTolerance = std::max(m_body.facetingTolerance, misfit);

    // Lengths of one unit of each parameter: the map keeps shapes roughly.
    double unit[2] = {0.0, 0.0};
    int samples = 0;
    for (const Path &p : paths)
        for (size_t i = 0; i < p.p.size(); i += 1 + p.p.size() / 16) {
            Vec3 q, u, v;
            s.eval(p.p[i].c, q, u, v);
            unit[0] += length(u);
            unit[1] += length(v);
            ++samples;
        }
    for (double &u : unit) u = u > 0.0 ? u / samples : 1.0;
    // A direction in which the surface hardly bends is shortened: long narrow fillets then need few points along them.
    double bend[2] = {0.0, 0.0};
    for (const Path &p : paths)
        for (size_t i = 0; i < p.p.size(); i += 1 + p.p.size() / 16)
            for (int k = 0; k < 2; ++k) {
                const double h = 1e-3 * (highest[k] - lowest[k]);
                double c[2] = {p.p[i].c[0], p.p[i].c[1]};
                Vec3 a, b;
                const bool known = s.normal(c, a);
                c[k] += c[k] > 0.5 * (lowest[k] + highest[k]) ? -h : h;
                if (known && h > 0.0 && s.normal(c, b)) bend[k] += std::acos(std::clamp(dot(a, b), -1.0, 1.0)) / (h * unit[k]);
            }
    const double most = std::max(bend[0], bend[1]);
    if (most > 0.0)
        for (int k = 0; k < 2; ++k) unit[k] *= std::max(0.05, bend[k] / most);

    Chart chart;
    const auto describe = [&s](const double c[2], Vec3 &p, Vec3 &n, bool &hasNormal) {
        p = s.at(c);
        hasNormal = s.normal(c, n);
    };
    int around = -1;
    for (const Path &p : paths)
        for (int k = 0; k < 2; ++k)
            if (p.winding[k] != 0) {
                if ((around >= 0 && around != k) || std::abs(p.winding[k]) != 1) bad(QStringLiteral("контур обходит поверхность несколько раз"));
                around = k;
            }

    if (around < 0) {
        // 2. Ordinary region. Holes may have been found one turn away from the outer contour.
        const auto flat = [&](const ChartPoint &q) { return Vec2{q.c[0] * unit[0], q.c[1] * unit[1]}; };
        size_t outer = 0;
        double largest = -1.0;
        std::vector<double> areas;
        for (size_t i = 0; i < paths.size(); ++i) {
            std::vector<Vec2> poly;
            for (const ChartPoint &q : paths[i].p) poly.push_back(flat(q));
            areas.push_back(signedArea(poly));
            if (std::abs(areas[i]) > largest) {
                largest = std::abs(areas[i]);
                outer = i;
            }
        }
        // A seam edge lies inside the face, so the unrolled contour is the face itself. Without one a clockwise contour
        // on a surface closed in both directions means everything except the contour.
        const auto hasSeam = [&](const Path &p) {
            std::unordered_map<int, const ChartPoint *> first;
            for (const ChartPoint &q : p.p) {
                const auto known = first.emplace(q.vertex, &q);
                if (known.second) continue;
                for (int k = 0; k < 2; ++k)
                    if (s.period[k] > 0.0 && std::abs(q.c[k] - known.first->second->c[k]) > 0.5 * s.period[k]) return true;
            }
            return false;
        };
        const bool backwards = areas[outer] < 0.0, against = backwards && againstNeighbours(loops);
        const bool selfCrossing = s.poles[0].size() + s.poles[1].size() > 0;
        if (backwards && !against && s.period[0] > 0.0 && s.period[1] > 0.0 && !selfCrossing && !hasSeam(paths[outer])) bad(QStringLiteral("грань охватывает весь тор, кроме отверстия"));
        const auto inOuter = [&](const Vec2 &q) {
            bool in = false;
            const std::vector<ChartPoint> &o = paths[outer].p;
            for (size_t i = 0; i < o.size(); ++i) {
                const Vec2 a = flat(o[i]), b = flat(o[(i + 1) % o.size()]);
                if ((a.y > q.y) != (b.y > q.y) && q.x < a.x + (q.y - a.y) * (b.x - a.x) / (b.y - a.y)) in = !in;
            }
            return in;
        };
        for (size_t i = 0; i < paths.size(); ++i) {
            if (i != outer && (s.period[0] > 0.0 || s.period[1] > 0.0)) {
                int bestHits = -1;
                double move[2] = {0.0, 0.0};
                for (int u = (s.period[0] > 0.0 ? -2 : 0); u <= (s.period[0] > 0.0 ? 2 : 0); ++u)
                    for (int v = (s.period[1] > 0.0 ? -2 : 0); v <= (s.period[1] > 0.0 ? 2 : 0); ++v) {
                        int hits = 0;
                        for (const ChartPoint &q : paths[i].p) hits += inOuter({(q.c[0] + u * s.period[0]) * unit[0], (q.c[1] + v * s.period[1]) * unit[1]});
                        if (hits > bestHits) {
                            bestHits = hits;
                            move[0] = u * s.period[0];
                            move[1] = v * s.period[1];
                        }
                    }
                for (ChartPoint &q : paths[i].p)
                    for (int k = 0; k < 2; ++k) q.c[k] += move[k];
            }
            std::vector<std::pair<Vec2, int>> flatLoop;
            for (const ChartPoint &q : paths[i].p) flatLoop.push_back({flat(q), q.vertex});
            chart.loops.push_back(std::move(flatLoop));
        }
        chart.surface = [describe, u0 = unit[0], u1 = unit[1]](const Vec2 &q, Vec3 &p, Vec3 &n, bool &hasNormal) {
            const double c[2] = {q.x / u0, q.y / u1};
            describe(c, p, n, hasNormal);
            return true;
        };
        // A contour that fits its neighbours is right and the flag of the face is wrong; otherwise the other way round.
        chart.turned = (reverse != turned) != (backwards && !against);
        triangulate(chart);
        return;
    }

    // 3. Contours that go once around: the surface is mapped to a ring, or to a disc when the face ends in a pole.
    const int across = 1 - around;
    const double period = s.period[around];
    int low = -1, high = -1, count = 0;
    for (size_t i = 0; i < paths.size(); ++i) {
        const int w = paths[i].winding[around];
        if (w == 0) continue;
        ++count;
        // The face lies to the left of its contour.
        ((w > 0) == (around == 0) ? low : high) = int(i);
    }
    const auto mean = [&](const Path &p) {
        double m = 0.0;
        for (const ChartPoint &q : p.p) m += q.c[across] / double(p.p.size());
        return m;
    };
    double pole = std::numeric_limits<double>::quiet_NaN();
    if (count == 2 && low >= 0 && high >= 0) {
        if (s.period[across] > 0.0 && againstNeighbours(loops)) bad(QStringLiteral("направление контура противоречит соседним граням"));
        if (s.period[across] > 0.0) {
            const double gap = mean(paths[size_t(high)]) - mean(paths[size_t(low)]);
            const double by = -s.period[across] * std::floor(gap / s.period[across]);
            for (ChartPoint &q : paths[size_t(high)].p) q.c[across] += by;
        }
    } else if (count == 1) {
        const double m = mean(paths[size_t(low >= 0 ? low : high)]);
        for (double p : s.poles[across]) {
            std::vector<double> images{p};
            if (s.period[across] > 0.0) images = {p - s.period[across], p, p + s.period[across]};
            for (double q : images)
                if ((low >= 0 ? q > m : q < m) && (std::isnan(pole) || std::abs(q - m) < std::abs(pole - m))) pole = q;
        }
        if (std::isnan(pole)) bad(QStringLiteral("грань на замкнутой поверхности ограничена только с одной стороны"));
    } else {
        bad(QStringLiteral("контуры грани противоречат друг другу"));
    }
    double lo = std::isnan(pole) ? 1e300 : pole, hi = std::isnan(pole) ? -1e300 : pole;
    for (const Path &p : paths)
        if (p.winding[around] != 0)
            for (const ChartPoint &q : p.p) {
                lo = std::min(lo, q.c[across]);
                hi = std::max(hi, q.c[across]);
            }
    if (!(hi > lo)) bad(QStringLiteral("грань вырождена"));
    if (s.period[across] > 0.0)
        for (Path &p : paths)
            if (p.winding[around] == 0) {
                const double by = -s.period[across] * std::floor((mean(p) - lo) / s.period[across]);
                for (ChartPoint &q : p.p) q.c[across] += by;
            }
    const bool disc = !std::isnan(pole);
    const bool outwards = !disc || pole == lo; // the radius grows with the parameter
    const auto radius = [=](double c) { return disc ? (outwards ? (c - lo) : (hi - c)) / (hi - lo) : 1.0 + (c - lo) / (hi - lo); };
    for (const Path &p : paths) {
        std::vector<std::pair<Vec2, int>> flatLoop;
        for (const ChartPoint &q : p.p) {
            const double r = radius(q.c[across]), t = 2.0 * kPi * q.c[around] / period;
            flatLoop.push_back({{r * std::cos(t), r * std::sin(t)}, q.vertex});
        }
        chart.loops.push_back(std::move(flatLoop));
    }
    if (disc) {
        double c[2] = {0.0, 0.0};
        c[across] = pole;
        const Vec3 top = s.at(c);
        int v = -1; // the pole may already be a vertex of the body
        for (const Path &p : paths)
            for (const ChartPoint &q : p.p)
                if (q.pole >= 0 && distance(at(q.vertex), top) <= 1e-6 * s.size) v = q.vertex;
        chart.fixed.push_back({{0.0, 0.0}, v >= 0 ? v : vertex(top)});
    }
    chart.surface = [=](const Vec2 &q, Vec3 &p, Vec3 &n, bool &hasNormal) {
        const double r = std::hypot(q.x, q.y);
        double c[2];
        c[around] = std::atan2(q.y, q.x) * period / (2.0 * kPi);
        c[across] = disc ? (outwards ? lo + r * (hi - lo) : hi - r * (hi - lo)) : lo + (r - 1.0) * (hi - lo);
        describe(c, p, n, hasNormal);
        return true;
    };
    // A ring whose radius grows with v turns the orientation around when it goes round in u.
    const bool mirrored = (around == 0) == outwards;
    chart.turned = (mirrored != reverse) != turned;
    triangulate(chart);
}

/// Contours of real files may cross by less than their own accuracy. Positions on the map only decide which points are
/// joined, so the points in the way are moved there and stay where they are in space. Returns the largest move, -1 when
/// more than the limit is needed. Points closer than "same" become one.
double BodyBuilder::untangle(Chart &chart, double limit, double same)
{
    std::map<std::pair<double, double>, int> known;
    std::vector<Vec2> p;
    std::vector<std::array<int, 2>> sides;
    std::vector<std::vector<int>> loops;
    for (const auto &l : chart.loops) {
        std::vector<int> ids;
        for (const auto &q : l) {
            int found = -1;
            for (auto it = known.lower_bound({q.first.x - same, -1e300}); it != known.end() && it->first.first <= q.first.x + same && found < 0; ++it)
                if (std::hypot(it->first.first - q.first.x, it->first.second - q.first.y) <= same) found = it->second;
            if (found < 0) {
                found = int(p.size());
                known.emplace(std::make_pair(q.first.x, q.first.y), found);
                p.push_back(q.first);
            }
            ids.push_back(found);
        }
        for (size_t i = 0; i < ids.size(); ++i)
            if (ids[i] != ids[(i + 1) % ids.size()]) sides.push_back({{ids[i], ids[(i + 1) % ids.size()]}});
        loops.push_back(std::move(ids));
    }
    if (sides.size() > 20000) return -1.0;
    const std::vector<Vec2> start = p;
    const auto side = [&](int a, int b, int c) { // distance of c from the line a-b, left is positive
        const double x = p[size_t(b)].x - p[size_t(a)].x, y = p[size_t(b)].y - p[size_t(a)].y, l = std::hypot(x, y);
        return l > 0.0 ? (x * (p[size_t(c)].y - p[size_t(a)].y) - y * (p[size_t(c)].x - p[size_t(a)].x)) / l : 0.0;
    };
    double moved = 0.0;
    for (int round = 0; round < 60; ++round) {
        std::sort(sides.begin(), sides.end(), [&](const auto &a, const auto &b) { return std::min(p[size_t(a[0])].x, p[size_t(a[1])].x) < std::min(p[size_t(b[0])].x, p[size_t(b[1])].x); });
        bool any = false;
        for (size_t i = 0; i < sides.size(); ++i)
            for (size_t j = i + 1; j < sides.size(); ++j) {
                const int a = sides[i][0], b = sides[i][1], c = sides[j][0], d = sides[j][1];
                if (std::min(p[size_t(c)].x, p[size_t(d)].x) > std::max(p[size_t(a)].x, p[size_t(b)].x) + limit) break;
                if (a == c || a == d || b == c || b == d) continue;
                if (std::max(p[size_t(c)].y, p[size_t(d)].y) < std::min(p[size_t(a)].y, p[size_t(b)].y) || std::min(p[size_t(c)].y, p[size_t(d)].y) > std::max(p[size_t(a)].y, p[size_t(b)].y)) continue;
                const double sc = side(a, b, c), sd = side(a, b, d), sa = side(c, d, a), sb = side(c, d, b);
                if (sc * sd > 0.0 || sa * sb > 0.0) continue;
                const double away[4] = {std::abs(sc), std::abs(sd), std::abs(sa), std::abs(sb)};
                const int k = int(std::min_element(away, away + 4) - away);
                const int point = k == 0 ? c : k == 1 ? d : k == 2 ? a : b, from = k < 2 ? a : c, to = k < 2 ? b : d;
                const double s = k == 0 ? sc : k == 1 ? sd : k == 2 ? sa : sb, other = k == 0 ? sd : k == 1 ? sc : k == 2 ? sb : sa;
                const double x = p[size_t(to)].x - p[size_t(from)].x, y = p[size_t(to)].y - p[size_t(from)].y, l = std::hypot(x, y);
                if (!(l > 0.0)) return -1.0;
                const double by = (other < 0.0 ? -1.0 : 1.0) * (0.2 * std::abs(s) + 1e-7 * limit) - s;
                Vec2 &q = p[size_t(point)];
                q = {q.x - y / l * by, q.y + x / l * by};
                const double off = std::hypot(q.x - start[size_t(point)].x, q.y - start[size_t(point)].y);
                if (off > limit) return -1.0;
                moved = std::max(moved, off);
                any = true;
            }
        if (any) continue;
        for (size_t i = 0; i < loops.size(); ++i)
            for (size_t k = 0; k < loops[i].size(); ++k) chart.loops[i][k].first = p[size_t(loops[i][k])];
        return moved;
    }
    return -1.0;
}

void BodyBuilder::triangulate(Chart chart)
{
    double lo[2] = {1e300, 1e300}, hi[2] = {-1e300, -1e300};
    for (const auto &l : chart.loops)
        for (const auto &q : l) {
            lo[0] = std::min(lo[0], q.first.x);
            lo[1] = std::min(lo[1], q.first.y);
            hi[0] = std::max(hi[0], q.first.x);
            hi[1] = std::max(hi[1], q.first.y);
        }
    Cdt2d cdt(lo[0], lo[1], hi[0], hi[1]);
    std::vector<int> vertices;
    const auto draw = [&] {
        cdt = Cdt2d(lo[0], lo[1], hi[0], hi[1]);
        vertices.clear();
        const auto put = [&](const Vec2 &q, int v) {
            const int i = cdt.addPoint(q);
            if (i < 0) bad(QStringLiteral("контур грани не читается"));
            if (i >= int(vertices.size())) vertices.resize(size_t(i + 1), -1);
            if (vertices[size_t(i)] < 0) vertices[size_t(i)] = v;
            return i;
        };
        std::vector<std::pair<int, int>> edges;
        for (const auto &l : chart.loops) {
            int before = -1, first = -1;
            for (const auto &q : l) {
                const int i = put(q.first, q.second);
                if (before >= 0) edges.push_back({before, i});
                else first = i;
                before = i;
            }
            edges.push_back({before, first});
        }
        for (const auto &q : chart.fixed) put(q.first, q.second);
        return std::all_of(edges.begin(), edges.end(), [&](const auto &e) { return cdt.addEdge(e.first, e.second); });
    };
    if (!draw()) {
        const double extent = std::max(hi[0] - lo[0], hi[1] - lo[1]);
        const auto repaired = [&](double same) { return untangle(chart, std::max(1e-4 * extent, 1e-6 * m_size), same) >= 0.0 && draw(); };
        if (!repaired(0.0) && !repaired(1e-7 * extent) && !repaired(1e-6 * extent) && !repaired(3e-5 * extent) && !repaired(1e-7 * m_size)) bad(crossingContours());
        m_body.facetingTolerance = std::max(m_body.facetingTolerance, 1e-4 * m_size);
    }
    if (!cdt.markInside()) bad(QStringLiteral("контур грани не замкнут"));

    if (chart.surface) {
        struct Normal { Vec3 n; bool known = false; };
        std::vector<Normal> normals;
        const auto normalAt = [&](int i) -> const Normal & {
            while (int(normals.size()) <= i) {
                const int k = int(normals.size());
                Normal n;
                Vec3 p;
                if (vertices.size() > size_t(k) && vertices[size_t(k)] >= 0) chart.surface(cdt.point(k), p, n.n, n.known);
                normals.push_back(n);
            }
            return normals[size_t(i)];
        };
        double coarser = 1.0, bend = std::cos(1.6 * m_step), sag = 0.5 * std::tan(0.4 * m_step);
        const double tiny = 1e-5 * m_size;
        size_t added = 0;
        const auto key = [](int a, int b) { return (quint64(quint32(std::min(a, b))) << 32) | quint32(std::max(a, b)); };
        std::unordered_map<quint64, double> known; // sides already measured: their distance from the surface
        struct Wanted { Vec2 at; int vertex; };
        for (int pass = 0; pass < 40; ++pass) {
            std::vector<Wanted> wanted;
            for (const Cdt2d::Tri &t : cdt.triangles()) {
                if (!t.inside) continue;
                for (int k = 0; k < 3; ++k) {
                    int a = t.v[size_t((k + 1) % 3)] - 3, b = t.v[size_t((k + 2) % 3)] - 3;
                    if (a > b) std::swap(a, b);
                    const auto entry = known.emplace(key(a, b), 0.0);
                    if (!entry.second) continue;
                    const Vec3 &pa = at(vertices[size_t(a)]), &pb = at(vertices[size_t(b)]);
                    const Vec2 qa = cdt.point(a), qb = cdt.point(b), middle{0.5 * (qa.x + qb.x), 0.5 * (qa.y + qb.y)};
                    const double l = distance(pa, pb);
                    Vec3 p, n;
                    bool hasNormal = false;
                    chart.surface(middle, p, n, hasNormal);
                    // Along the surface the middle of the map may slide; only the distance across counts.
                    const Vec3 d = sub(p, mul(add(pa, pb), 0.5));
                    const double off = hasNormal ? std::abs(dot(d, n)) : length(d);
                    entry.first->second = off;
                    if (t.c[size_t(k)] || l <= tiny) continue;
                    const Normal na = normalAt(a), nb = normalAt(b);
                    const bool bent = na.known && nb.known ? dot(na.n, nb.n) < bend : (hasNormal && ((na.known && dot(na.n, n) < bend) || (nb.known && dot(nb.n, n) < bend)));
                    if (bent || off > std::max(std::min(sag * l, 1.5e-3 * coarser * m_size), 3e-5 * m_size)) wanted.push_back({middle, a});
                }
            }
            if (wanted.empty()) break;
            size_t now = 0;
            for (const Wanted &q : wanted) {
                const int i = cdt.addInteriorPoint(q.at, q.vertex);
                if (i < 0) continue;
                Vec3 p, n;
                bool hasNormal = false;
                chart.surface(cdt.point(i), p, n, hasNormal);
                if (i >= int(vertices.size())) vertices.resize(size_t(i + 1), -1);
                vertices[size_t(i)] = vertex(p);
                ++now;
            }
            added += now;
            if (now == 0) break;
            if (added > 250000) bad(QStringLiteral("поверхность слишком сложна"));
            // Long coiled surfaces (springs) are finished with coarser triangles, the tolerance tells how coarse.
            coarser = added > 80000 ? 4.0 : added > 25000 ? 2.0 : 1.0;
            bend = std::cos(1.6 * m_step * coarser);
            sag = 0.5 * std::tan(0.4 * m_step * coarser);
        }
        // The volume between a triangle and the surface: its area times the largest distance at the middles of its sides.
        for (const Cdt2d::Tri &t : cdt.triangles()) {
            if (!t.inside) continue;
            const Vec3 c[3] = {at(vertices[size_t(t.v[0] - 3)]), at(vertices[size_t(t.v[1] - 3)]), at(vertices[size_t(t.v[2] - 3)])};
            double off = 0.0;
            for (size_t k = 0; k < 3; ++k) {
                const auto side = known.find(key(t.v[k] - 3, t.v[(k + 1) % 3] - 3));
                if (side != known.end()) off = std::max(off, side->second);
            }
            m_body.facetingTolerance = std::max(m_body.facetingTolerance, off);
            m_body.volumeTolerance += 0.5 * off * length(cross(sub(c[1], c[0]), sub(c[2], c[0])));
        }
    }
    for (const Cdt2d::Tri &t : cdt.triangles())
        if (t.inside) triangle(vertices[size_t(t.v[0] - 3)], vertices[size_t(t.v[1] - 3)], vertices[size_t(t.v[2] - 3)], chart.turned);
}

// --------------------------------------------------------------------------------------------------------- whole bodies

bool BodyBuilder::shellList(const Record &r, std::vector<std::pair<Id, bool>> &shells, std::vector<std::pair<Id, bool>> &voids) const
{
    const std::function<void(Id, bool, std::vector<std::pair<Id, bool>> &)> addShell = [&](Id id, bool turned, std::vector<std::pair<Id, bool>> &out) {
        const Record *s = m_file.find(id);
        if (s && (m_file.is(s, "ORIENTED_CLOSED_SHELL") || m_file.is(s, "ORIENTED_OPEN_SHELL"))) {
            const std::vector<View> a = m_file.args(*s);
            addShell(a.size() > 2 ? toRef(a[2]) : 0, turned != (a.size() > 3 && isFalse(a[3])), out);
        } else {
            out.push_back({id, turned});
        }
    };
    const std::vector<View> a = m_file.args(r);
    if (isSolid(m_file, &r)) {
        const bool complex = r.type.empty();
        const View outer = complex ? m_file.part(r, "MANIFOLD_SOLID_BREP") : (a.size() > 1 ? a[1] : View());
        addShell(toRef(outer), false, shells);
        if (m_file.is(&r, "BREP_WITH_VOIDS"))
            for (Id v : toRefs(complex ? m_file.part(r, "BREP_WITH_VOIDS") : (a.size() > 2 ? a[2] : View()))) addShell(v, false, voids);
        return true;
    }
    if (m_file.is(&r, "SHELL_BASED_SURFACE_MODEL") || m_file.is(&r, "FACE_BASED_SURFACE_MODEL")) {
        for (Id s : toRefs(a.size() > 1 ? a[1] : View())) addShell(s, false, shells);
        return true;
    }
    if (m_file.is(&r, "CLOSED_SHELL") || m_file.is(&r, "OPEN_SHELL") || m_file.is(&r, "CONNECTED_FACE_SET") || m_file.is(&r, "ORIENTED_CLOSED_SHELL")
        || m_file.is(&r, "ORIENTED_OPEN_SHELL")) {
        addShell(r.id, false, shells);
        return true;
    }
    return false;
}

void BodyBuilder::build(const std::vector<std::pair<Id, bool>> &shells, const std::vector<std::pair<Id, bool>> &voids)
{
    const auto attempt = [&](const std::function<void()> &work) {
        if (AiToolCancellation::isCancelled()) throw Bad{QString()};
        try {
            work();
        } catch (const Bad &b) {
            ++m_body.badFaces;
            if (!m_body.problems.contains(b.reason)) m_body.problems.append(b.reason);
        }
    };
    int index = 0;
    for (const auto *list : {&shells, &voids})
        for (const auto &shell : *list) {
            ++m_body.shells;
            const Record *r = m_file.find(shell.first);
            const std::vector<View> a = r ? m_file.args(*r) : std::vector<View>{};
            const std::vector<Id> faces = a.size() > 1 ? toRefs(a[1]) : std::vector<Id>{};
            if (faces.empty()) attempt([] { bad(QStringLiteral("оболочка без граней")); });
            for (Id f : faces) {
                ++m_body.faces;
                attempt([&] { readFace(f, shell.second, index); });
            }
            ++index;
        }
    Vec3 lo{1e300, 1e300, 1e300}, hi{-1e300, -1e300, -1e300};
    for (const Vec3 &p : m_body.mesh.v) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    m_size = m_body.mesh.v.empty() ? 1.0 : std::max(1e-9, distance(lo, hi));

    std::vector<int> shellOf;
    for (const FaceJob &f : m_faces) {
        attempt([&] {
            try {
                fill(f);
            } catch (const Bad &b) {
                if (b.reason == crossingContours()) m_body.crossed.push_back(f.face);
                throw;
            }
        });
        shellOf.resize(m_triangles.size(), f.shell);
    }

    // Every shell on its own: its outside must face away from the material.
    Mesh all;
    m_body.closed = m_body.badFaces == 0;
    for (int s = 0; s < index; ++s) {
        Mesh m;
        std::vector<int> map(m_body.mesh.v.size(), -1);
        for (size_t i = 0; i < m_triangles.size(); ++i) {
            if (shellOf[i] != s) continue;
            std::array<int, 3> t = m_triangles[i];
            for (int &v : t) {
                int &n = map[size_t(v)];
                if (n < 0) {
                    n = int(m.v.size());
                    m.v.push_back(m_body.mesh.v[size_t(v)]);
                }
                v = n;
            }
            m.t.push_back(t);
        }
        bool closed = !m.t.empty() && isClosed(m);
        if (!closed) { // faces that do not share their edges
            for (const double tolerance : {1e-6, 1e-4, 1e-3, 1e-2}) {
                if (tolerance > 1e-4 * m_size) break;
                Mesh joined = m;
                weld(joined, tolerance);
                closed = !joined.t.empty() && isClosed(joined);
                if (closed || tolerance == 1e-6) m = closed ? std::move(joined) : m;
                if (closed) break;
            }
        }
        if (closed && m_body.solid && (signedVolume(m) < 0.0) != (s >= int(shells.size()))) {
            for (auto &t : m.t) std::swap(t[1], t[2]);
            if (m_directionMatters && s < int(shells.size())) {
                m_body.problems.append(QStringLiteral("грани направлены внутрь тела, поэтому неясно, какая часть сферы относится к телу"));
                ++m_body.badFaces;
                closed = false;
            }
        }
        m_body.closed = m_body.closed && closed;
        const int first = int(all.v.size());
        all.v.insert(all.v.end(), m.v.begin(), m.v.end());
        for (const auto &t : m.t) all.t.push_back({{t[0] + first, t[1] + first, t[2] + first}});
    }
    m_body.mesh = std::move(all);
    if (index == 0) m_body.closed = false;
}

std::vector<Id> BodyBuilder::edgesOf(Id face) const
{
    std::vector<Id> out;
    const Record *f = m_file.find(face);
    const std::vector<View> fa = f ? m_file.args(*f) : std::vector<View>{};
    for (Id b : fa.size() > 1 ? toRefs(fa[1]) : std::vector<Id>{}) {
        const Record *bound = m_file.find(b);
        const std::vector<View> ba = bound ? m_file.args(*bound) : std::vector<View>{};
        const Record *l = ba.size() > 1 ? m_file.find(toRef(ba[1])) : nullptr;
        if (!l || !m_file.is(l, "EDGE_LOOP")) continue;
        const std::vector<View> la = m_file.args(*l);
        for (Id e : la.size() > 1 ? toRefs(la[1]) : std::vector<Id>{}) {
            const Record *o = m_file.find(e);
            const std::vector<View> oa = o && m_file.is(o, "ORIENTED_EDGE") ? m_file.args(*o) : std::vector<View>{};
            out.push_back(oa.size() > 3 ? toRef(oa[3]) : e);
        }
    }
    return out;
}

std::vector<Id> BodyBuilder::crossing(const std::vector<Id> &faces, double size)
{
    std::vector<Id> out;
    for (Id id : faces)
        try {
            m_faces.clear();
            readFace(id, false, 0);
            m_size = size;
            fill(m_faces.back());
        } catch (const Bad &b) {
            if (b.reason == crossingContours()) out.push_back(id);
        }
    return out;
}

/// Triangles stored in the file itself (AP242).
bool BodyBuilder::tessellated(const Record &r)
{
    const std::vector<View> a = m_file.args(r);
    if (m_file.is(&r, "TESSELLATED_SOLID") || m_file.is(&r, "TESSELLATED_SHELL")) {
        m_body.solid = m_body.solid || m_file.is(&r, "TESSELLATED_SOLID");
        for (Id i : toRefs(a.size() > 1 ? a[1] : View())) {
            const Record *item = m_file.find(i);
            if (!item || !tessellated(*item)) ++m_body.badFaces;
        }
    } else {
        // name, coordinates, [pnmax, normals, link,] indices, triangles or strips and fans
        const bool complex = m_file.is(&r, "COMPLEX_TRIANGULATED_FACE") || m_file.is(&r, "COMPLEX_TRIANGULATED_SURFACE_SET");
        const bool face = m_file.is(&r, "TRIANGULATED_FACE") || m_file.is(&r, "COMPLEX_TRIANGULATED_FACE");
        if (!complex && !face && !m_file.is(&r, "TRIANGULATED_SURFACE_SET")) return false;
        const size_t k = face ? 5 : 4;
        const Record *c = a.size() > k + 1 ? m_file.find(toRef(a[1])) : nullptr;
        if (!c) return false;
        const std::vector<View> ca = m_file.args(*c);
        if (ca.size() < 3) return false;
        const int first = int(m_body.mesh.v.size());
        for (View p : split(unwrapped(ca[2]))) {
            const std::vector<double> v = toNumbers(p);
            if (v.size() != 3 || !std::isfinite(v[0] + v[1] + v[2])) return false;
            m_body.mesh.v.push_back({v[0] * m_length, v[1] * m_length, v[2] * m_length});
        }
        const int count = int(m_body.mesh.v.size()) - first;
        std::vector<int> map;
        for (double v : toNumbers(a[k])) map.push_back(int(v));
        bool ok = true;
        const auto index = [&](double v) {
            int i = int(v);
            if (!map.empty()) i = i >= 1 && i <= int(map.size()) ? map[size_t(i - 1)] : 0;
            ok = ok && i >= 1 && i <= count;
            return first + i - 1;
        };
        const auto put = [&](double x, double y, double z) {
            const std::array<int, 3> t{{index(x), index(y), index(z)}};
            if (ok && t[0] != t[1] && t[1] != t[2] && t[2] != t[0]) m_body.mesh.t.push_back(t);
        };
        for (size_t list = k + 1; list < a.size(); ++list)
            for (View row : split(unwrapped(a[list]))) {
                const std::vector<double> v = toNumbers(row);
                if (!complex) {
                    if (v.size() == 3) put(v[0], v[1], v[2]);
                    else ok = false;
                } else if (list == k + 1) {
                    for (size_t i = 0; i + 2 < v.size(); ++i) i % 2 ? put(v[i + 1], v[i], v[i + 2]) : put(v[i], v[i + 1], v[i + 2]);
                } else {
                    for (size_t i = 1; i + 1 < v.size(); ++i) put(v[0], v[i], v[i + 1]);
                }
            }
        ++m_body.faces;
        return ok;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------- model

struct Units { double length = 1.0; double angle = 1.0; QString name = QStringLiteral("MILLIMETRE"); bool known = false; };

class ModelReader
{
public:
    ModelReader(const Part21File &file, AiParametric3dModel &model, AiStepInspectSummary &summary) : m_file(file), m_model(model), m_summary(summary) {}
    bool read(QString *errOut);

private:
    struct Item { Id id; Frame place; Units units; };
    struct Link { Id nauo = 0; Id child = 0; };

    Units units(Id representation);
    double unitFactor(Id unit, const char *kind, int depth, QString *name) const;
    void collect(Id rep, const Frame &place, std::set<Id> &seen, std::set<Id> &path, std::vector<Item> &out, Id owner);
    std::shared_ptr<Body> body(Id id, const Units &u);
    bool link(const Link &l, Id parent, Frame &out);
    void walk(Id definition, const Frame &place, std::set<Id> &path, const QString &occurrenceName);
    void addPart(const std::vector<Item> &items, const Frame &place, const QString &name, Id definition);
    void incomplete(const QString &text)
    {
        m_summary.complete = false;
        warn(text);
    }
    void warn(const QString &text) { ++m_warnings[text]; if (m_warnings[text] == 1) m_order.append(text); }
    QString productName(Id definition, QString *description = nullptr) const;
    AiMaterialSpec material(Id definition);
    QString colour(Id style, int depth) const;

    const Part21File &m_file;
    AiParametric3dModel &m_model;
    AiStepInspectSummary &m_summary;
    std::unordered_map<Id, Units> m_units;                            // by representation
    std::unordered_map<Id, std::vector<Id>> m_representations;        // definition -> shape representations
    std::unordered_map<Id, std::vector<Id>> m_related;                // representations that describe the same thing
    struct Placed { Id child = 0; Id transformation = 0; bool swapped = false; };
    std::unordered_map<Id, std::vector<Placed>> m_placed;             // parent representation -> children without NAUO
    std::unordered_map<Id, Id> m_placementOf;                         // NAUO -> representation relationship
    std::unordered_map<Id, std::vector<Link>> m_children;
    std::unordered_map<Id, std::vector<Id>> m_materials;              // definition -> material property definitions
    std::unordered_map<Id, QString> m_colours;
    std::unordered_map<Id, std::shared_ptr<Body>> m_bodies;
    std::set<Id> m_used, m_representationsRead;
    std::unordered_map<Id, std::vector<Frame>> m_mapped;              // child representation -> placements found in MAPPED_ITEM
    int m_occurrences = 0;
    std::set<Id> m_walked; // products reached from the roots
    size_t m_triangleCount = 0;
    std::map<QString, int> m_warnings;
    QStringList m_order;
};

double ModelReader::unitFactor(Id unit, const char *kind, int depth, QString *name) const
{
    const Record *r = m_file.find(unit);
    if (!r || depth > 6 || !m_file.is(r, kind)) return 0.0;
    if (m_file.is(r, "SI_UNIT")) {
        const std::vector<View> a = split(m_file.part(*r, "SI_UNIT"));
        // SI_UNIT(prefix, name), or with the dimensions first when it is a simple instance
        if (a.size() < 2) return 0.0;
        static const std::pair<const char *, double> kPrefixes[] = {
            {".EXA.", 1e18}, {".PETA.", 1e15}, {".TERA.", 1e12}, {".GIGA.", 1e9}, {".MEGA.", 1e6}, {".KILO.", 1e3}, {".HECTO.", 1e2}, {".DECA.", 10.0}, {".DECI.", 0.1},
            {".CENTI.", 1e-2}, {".MILLI.", 1e-3}, {".MICRO.", 1e-6}, {".NANO.", 1e-9}, {".PICO.", 1e-12}, {".FEMTO.", 1e-15}, {".ATTO.", 1e-18}};
        const View base = a[a.size() - 1], prefix = a[a.size() - 2];
        double f = 1.0;
        if (prefix != "$" && prefix != "*") {
            f = 0.0;
            for (const auto &p : kPrefixes)
                if (prefix == p.first) f = p.second;
        }
        if (name) *name = QString(QString::fromLatin1(prefix == "$" || prefix == "*" ? View() : prefix) + QString::fromLatin1(base)).remove(QLatin1Char('.'));
        const bool isLength = View(kind) == "LENGTH_UNIT", isMass = View(kind) == "MASS_UNIT";
        if (base != (isLength ? ".METRE." : (isMass ? ".GRAM." : ".RADIAN."))) return 0.0;
        return f;
    }
    if (m_file.is(r, "CONVERSION_BASED_UNIT")) {
        const std::vector<View> a = split(m_file.part(*r, "CONVERSION_BASED_UNIT"));
        const Record *measure = a.size() > 1 ? m_file.find(toRef(a[1])) : nullptr;
        if (!measure) return 0.0;
        if (name) *name = toText(a[0]).toUpper();
        const View body = measure->type.empty() ? m_file.part(*measure, "MEASURE_WITH_UNIT") : measure->args;
        const std::vector<View> m = split(body);
        if (m.size() < 2) return 0.0;
        return number(m[0]) * unitFactor(toRef(m[1]), kind, depth + 1, nullptr);
    }
    return 0.0;
}

Units ModelReader::units(Id representation)
{
    const auto known = m_units.find(representation);
    if (known != m_units.end()) return known->second;
    Units u;
    const Record *r = m_file.find(representation);
    const std::vector<View> a = r ? m_file.args(*r) : std::vector<View>{};
    const Record *context = a.size() > 2 ? m_file.find(toRef(a[2])) : nullptr;
    bool angleKnown = false;
    if (context)
        for (Id id : toRefs(m_file.part(*context, "GLOBAL_UNIT_ASSIGNED_CONTEXT"))) {
            QString name;
            const Record *unit = m_file.find(id);
            if (m_file.is(unit, "LENGTH_UNIT")) {
                const double f = unitFactor(id, "LENGTH_UNIT", 0, &name);
                if (f > 0.0) {
                    u.length = f * 1000.0;
                    u.name = name;
                    u.known = true;
                }
            } else if (m_file.is(unit, "PLANE_ANGLE_UNIT")) {
                const double f = unitFactor(id, "PLANE_ANGLE_UNIT", 0, nullptr);
                if (f > 0.0) {
                    u.angle = f;
                    angleKnown = true;
                }
            }
        }
    // Rounding such as 0.0254 * 1000 or 25.4000000000001 must not show up in the results.
    for (const double exact : {1.0, 10.0, 1000.0, 25.4, 304.8, 914.4, 0.0254, 1e-3, 1e6})
        if (std::abs(u.length / exact - 1.0) < 1e-9) u.length = exact;
    if (!u.known) incomplete(QStringLiteral("Единица длины в файле не указана или не читается: размеры приняты в миллиметрах."));
    else if (!angleKnown) u.angle = 1.0;
    m_units.emplace(representation, u);
    return u;
}

QString ModelReader::productName(Id definition, QString *description) const
{
    const Record *d = m_file.find(definition);
    const std::vector<View> da = d ? m_file.args(*d) : std::vector<View>{};
    const Record *f = da.size() > 2 ? m_file.find(toRef(da[2])) : nullptr;
    const std::vector<View> fa = f ? m_file.args(*f) : std::vector<View>{};
    const Record *p = fa.size() > 2 ? m_file.find(toRef(fa[2])) : nullptr;
    if (!p) return {};
    const std::vector<View> pa = m_file.args(*p);
    if (description && pa.size() > 2) *description = toText(pa[2]);
    const QString name = pa.size() > 1 ? toText(pa[1]) : QString();
    return name.isEmpty() && !pa.empty() ? toText(pa[0]) : name;
}

AiMaterialSpec ModelReader::material(Id definition)
{
    QString name, description;
    double density = 0.0;
    productName(definition, &description);
    const auto it = m_materials.find(definition);
    for (Id property : it == m_materials.end() ? std::vector<Id>{} : it->second)
        for (Id link : m_file.ofType("PROPERTY_DEFINITION_REPRESENTATION")) {
            const std::vector<Id> refs = toRefs(m_file.find(link)->args);
            if (refs.size() != 2 || refs[0] != property) continue;
            const Record *rep = m_file.find(refs[1]);
            for (Id item : rep ? toRefs(rep->args) : std::vector<Id>{}) {
                const Record *r = m_file.find(item);
                if (m_file.is(r, "DESCRIPTIVE_REPRESENTATION_ITEM")) {
                    const std::vector<View> a = m_file.args(*r);
                    if (name.isEmpty() && !a.empty()) name = toText(a[0]);
                } else if (m_file.is(r, "MEASURE_REPRESENTATION_ITEM")) {
                    const std::vector<View> a = r->type.empty() ? split(m_file.part(*r, "MEASURE_WITH_UNIT")) : m_file.args(*r);
                    if (a.size() < 2) continue;
                    const Record *unit = m_file.find(toRef(a.back()));
                    double mass = 0.0, length = 0.0;
                    for (Id e : unit ? toRefs(unit->args) : std::vector<Id>{}) {
                        const Record *element = m_file.find(e);
                        for (Id base : element ? toRefs(element->args) : std::vector<Id>{}) {
                            mass = std::max(mass, unitFactor(base, "MASS_UNIT", 0, nullptr));
                            length = std::max(length, unitFactor(base, "LENGTH_UNIT", 0, nullptr));
                        }
                    }
                    if (mass > 0.0 && length > 0.0) density = number(a[a.size() - 2]) * mass / 1000.0 / (length * length * length);
                }
            }
        }
    AiMaterialSpec spec;
    // Our own files and some others keep the material in the description of the product; other descriptions are not materials.
    const bool found = !name.isEmpty() ? AiMaterialCatalog::lookup(name, spec) : (!description.isEmpty() && AiMaterialCatalog::lookup(description, spec) && spec.warnings.isEmpty());
    if (density > 100.0 && density < 25000.0) {
        if (!found) {
            spec = AiMaterialSpec{};
            spec.displayName = name.isEmpty() ? QStringLiteral("Материал из файла") : name;
            spec.category = QStringLiteral("custom");
        }
        if (!found || std::abs(density - spec.densityKgM3) > 0.005 * density) {
            spec.densityKgM3 = density;
            spec.isCustom = true;
        }
        spec.warnings.clear();
        return spec;
    }
    if (found) return spec;
    AiMaterialCatalog::lookup(QStringLiteral("Ст3"), spec);
    spec.resolvedFromCatalog = false;
    spec.warnings = QStringList{name.isEmpty() ? QStringLiteral("В файле STEP не указан материал: масса условно посчитана для стали Ст3 (7850 кг/м3).")
                                               : QStringLiteral("Материал '%1' из файла STEP не найден в каталоге и не имеет плотности: масса условно посчитана для стали Ст3 (7850 кг/м3).").arg(name)};
    return spec;
}

QString ModelReader::colour(Id style, int depth) const
{
    const Record *r = m_file.find(style);
    if (!r || depth > 10 || m_file.is(r, "CURVE_STYLE") || m_file.is(r, "POINT_STYLE") || m_file.is(r, "SURFACE_STYLE_BOUNDARY")) return {};
    const std::vector<View> a = m_file.args(*r);
    if (m_file.is(r, "COLOUR_RGB") && a.size() >= 4) {
        QColor c;
        c.setRgbF(float(std::clamp(number(a[1]), 0.0, 1.0)), float(std::clamp(number(a[2]), 0.0, 1.0)), float(std::clamp(number(a[3]), 0.0, 1.0)));
        return c.name().toUpper();
    }
    if (m_file.is(r, "DRAUGHTING_PRE_DEFINED_COLOUR") || m_file.is(r, "PRE_DEFINED_COLOUR")) {
        static const std::map<QString, QString> kNames{{QStringLiteral("red"), QStringLiteral("#FF0000")}, {QStringLiteral("green"), QStringLiteral("#00FF00")},
            {QStringLiteral("blue"), QStringLiteral("#0000FF")}, {QStringLiteral("yellow"), QStringLiteral("#FFFF00")}, {QStringLiteral("magenta"), QStringLiteral("#FF00FF")},
            {QStringLiteral("cyan"), QStringLiteral("#00FFFF")}, {QStringLiteral("black"), QStringLiteral("#000000")}, {QStringLiteral("white"), QStringLiteral("#FFFFFF")}};
        const auto it = kNames.find(a.empty() ? QString() : toText(a[0]).toLower());
        return it == kNames.end() ? QString() : it->second;
    }
    for (Id id : toRefs(r->args)) {
        const QString c = colour(id, depth + 1);
        if (!c.isEmpty()) return c;
    }
    return {};
}

std::shared_ptr<Body> ModelReader::body(Id id, const Units &u)
{
    const auto known = m_bodies.find(id);
    if (known != m_bodies.end()) return known->second;
    const Record *r = m_file.find(id);
    std::shared_ptr<Body> best;
    double step = kStep;
    // A face whose contours meet too closely for the sampling is tried again with a finer one.
    BodyBuilder::Halvings halvings;
    double size = 0.0;
    const auto make = [&] {
        auto b = std::make_shared<Body>();
        BodyBuilder builder(m_file, u.length, u.angle, step, halvings, *b);
        std::vector<std::pair<Id, bool>> shells, voids;
        if (builder.shellList(*r, shells, voids)) {
            b->solid = BodyBuilder::isSolid(m_file, r);
            builder.build(shells, voids);
            size = builder.size();
        } else {
            if (!builder.tessellated(*r)) ++b->badFaces;
            weld(b->mesh, 1e-6);
            b->closed = b->badFaces == 0 && !b->mesh.t.empty() && isClosed(b->mesh);
            if (b->closed && signedVolume(b->mesh) < 0.0)
                for (auto &t : b->mesh.t) std::swap(t[1], t[2]);
        }
        b->solids = b->solid ? 1 : 0;
        return b;
    };
    try {
        if (r) best = make();
        // Coarse chords of neighbouring contours may cross: such contours get shorter ones.
        for (int round = 0; r && round < 2 && !best->crossed.empty(); ++round) {
            std::vector<Id> crossed = best->crossed;
            for (int i = 0; i < 5 && !crossed.empty(); ++i) {
                Body probe;
                BodyBuilder builder(m_file, u.length, u.angle, step, halvings, probe);
                std::set<Id> edges;
                for (Id f : crossed)
                    for (Id e : builder.edgesOf(f)) edges.insert(e);
                for (Id e : edges) ++halvings[e];
                crossed = builder.crossing(crossed, size);
            }
            const std::shared_ptr<Body> next = make();
            if (next->badFaces >= best->badFaces) break;
            best = next;
        }
    } catch (...) {
        if (AiToolCancellation::isCancelled()) return nullptr;
        throw;
    }
    if (r && best) {
        const std::vector<View> a = m_file.args(*r);
        if (!r->type.empty() && !a.empty()) best->name = toText(a[0]);
        // Colour of the body, else of its shells, else of the first face that has one.
        std::vector<Id> level{id};
        for (int depth = 0; depth < 4 && best->colour.isEmpty(); ++depth) {
            std::vector<Id> next;
            for (Id i : level) {
                const auto c = m_colours.find(i);
                if (c != m_colours.end()) {
                    best->colour = c->second;
                    break;
                }
                const Record *x = depth < 3 ? m_file.find(i) : nullptr;
                if (!x || m_file.is(x, "ADVANCED_FACE") || m_file.is(x, "FACE_SURFACE")) continue;
                for (Id n : toRefs(x->args)) next.push_back(n);
            }
            level = std::move(next);
        }
    }
    m_bodies.emplace(id, best);
    return best;
}

/// Geometry of a representation, of those linked to it as equals, and of mapped or placed ones.
void ModelReader::collect(Id rep, const Frame &place, std::set<Id> &seen, std::set<Id> &path, std::vector<Item> &out, Id owner)
{
    if (!seen.insert(rep).second) return;
    m_representationsRead.insert(rep);
    const Record *r = m_file.find(rep);
    if (!r) return;
    const std::vector<View> a = m_file.args(*r);
    std::vector<Id> items = a.size() > 1 ? toRefs(a[1]) : std::vector<Id>{};
    const auto below = [&](Id child, const Frame &t) {
        if (path.count(child) || path.size() > 60) {
            incomplete(QStringLiteral("Представления формы ссылаются друг на друга по кругу, повтор пропущен."));
            return;
        }
        path.insert(child);
        std::set<Id> fresh;
        collect(child, product(place, t), fresh, path, out, 0);
        path.erase(child);
    };
    for (Id id : items) {
        const Record *item = m_file.find(id);
        if (!item) continue;
        if (m_file.is(item, "MAPPED_ITEM")) {
            const std::vector<View> ia = m_file.args(*item);
            const Record *map = ia.size() > 2 ? m_file.find(toRef(ia[1])) : nullptr;
            const std::vector<View> ma = map ? m_file.args(*map) : std::vector<View>{};
            if (ma.size() < 2) {
                incomplete(QStringLiteral("Повторное вхождение без исходной геометрии пропущено."));
                continue;
            }
            const Id source = toRef(ma[1]);
            bool ok1 = false, ok2 = false;
            const Frame from = placement(m_file, toRef(ma[0]), units(source).length, &ok1);
            const Frame to = placement(m_file, toRef(ia[2]), units(rep).length, &ok2);
            Frame back;
            if (!ok1 || !ok2 || !inverse(from, back)) {
                incomplete(QStringLiteral("Положение повторного вхождения не читается, вхождение пропущено."));
                continue;
            }
            const Frame t = product(to, back);
            if (owner && m_mapped.count(source)) m_mapped[source].push_back(t); // belongs to a component of the assembly
            else below(source, t);
            continue;
        }
        if (++m_occurrences > kMaxOccurrences) continue;
        out.push_back({id, place, units(rep)});
    }
    const auto placed = m_placed.find(rep);
    if (placed != m_placed.end())
        for (const Placed &p : placed->second) {
            bool ok = false;
            Frame t;
            const Record *tr = m_file.find(p.transformation);
            if (m_file.is(tr, "ITEM_DEFINED_TRANSFORMATION")) {
                const std::vector<View> ta = m_file.args(*tr);
                bool ok1 = false, ok2 = false;
                const Frame from = placement(m_file, ta.size() > 3 ? toRef(ta[p.swapped ? 3 : 2]) : 0, units(p.child).length, &ok1);
                const Frame to = placement(m_file, ta.size() > 3 ? toRef(ta[p.swapped ? 2 : 3]) : 0, units(rep).length, &ok2);
                Frame back;
                ok = ok1 && ok2 && inverse(from, back);
                t = product(to, back);
            } else if (tr) {
                t = placement(m_file, p.transformation, units(rep).length, &ok);
            }
            if (ok) below(p.child, t);
            else incomplete(QStringLiteral("Положение части сборки не читается, часть пропущена."));
        }
    const auto related = m_related.find(rep);
    if (related != m_related.end())
        for (Id other : related->second) collect(other, place, seen, path, out, owner);
}

/// Placement of a component in its assembly.
bool ModelReader::link(const Link &l, Id parent, Frame &out)
{
    const auto it = m_placementOf.find(l.nauo);
    const Record *rel = it == m_placementOf.end() ? nullptr : m_file.find(it->second);
    if (!rel) {
        // Older files place components with MAPPED_ITEM.
        for (Id rep : m_representations[l.child])
            if (m_mapped.count(rep) && !m_mapped[rep].empty()) {
                out = m_mapped[rep].front();
                m_mapped[rep].erase(m_mapped[rep].begin());
                return true;
            }
        return false;
    }
    const std::vector<View> a = rel->type.empty() ? split(m_file.part(*rel, "REPRESENTATION_RELATIONSHIP")) : m_file.args(*rel);
    if (a.size() < 4) return false;
    const Id rep1 = toRef(a[2]), rep2 = toRef(a[3]);
    const auto belongs = [&](Id rep, Id definition) {
        std::set<Id> seen;
        std::vector<Id> stack = m_representations[definition];
        while (!stack.empty()) {
            const Id r = stack.back();
            stack.pop_back();
            if (r == rep) return true;
            if (!seen.insert(r).second) continue;
            const auto more = m_related.find(r);
            if (more != m_related.end()) stack.insert(stack.end(), more->second.begin(), more->second.end());
        }
        return false;
    };
    const bool swapped = !belongs(rep1, l.child) && belongs(rep2, l.child) && belongs(rep1, parent);
    const Id childRep = swapped ? rep2 : rep1, parentRep = swapped ? rep1 : rep2;
    const std::vector<View> t = split(m_file.part(*rel, "REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION"));
    const Id id = t.empty() ? 0 : toRef(t.size() > 4 ? t[4] : t[0]);
    const Record *tr = m_file.find(id);
    bool ok = false;
    if (m_file.is(tr, "ITEM_DEFINED_TRANSFORMATION")) {
        const std::vector<View> ta = m_file.args(*tr);
        if (ta.size() < 4) return false;
        bool ok2 = false;
        const Frame from = placement(m_file, toRef(ta[swapped ? 3 : 2]), units(childRep).length, &ok);
        const Frame to = placement(m_file, toRef(ta[swapped ? 2 : 3]), units(parentRep).length, &ok2);
        Frame back;
        if (!ok || !ok2 || !inverse(from, back)) return false;
        out = product(to, back);
        return true;
    }
    if (!tr) return false;
    out = placement(m_file, id, units(parentRep).length, &ok);
    if (ok && swapped) {
        Frame back;
        ok = inverse(out, back);
        out = back;
    }
    return ok;
}

void ModelReader::addPart(const std::vector<Item> &items, const Frame &place, const QString &name, Id definition)
{
    // Solids and surfaces go to separate parts: only solids have a volume.
    bool tessellatedOnly = true;
    for (const Item &i : items) {
        const Record *r = m_file.find(i.id);
        if (BodyBuilder::isSolid(m_file, r) || m_file.is(r, "SHELL_BASED_SURFACE_MODEL")) tessellatedOnly = false;
    }
    AiParametric3dPartMesh parts[2];
    std::set<std::pair<Id, std::array<double, 12>>> once;
    for (const Item &i : items) {
        const Record *r = m_file.find(i.id);
        const QString type = r->type.empty() ? QStringLiteral("COMPLEX") : QString::fromLatin1(r->type.data(), qsizetype(r->type.size()));
        const bool stored = type.startsWith(QLatin1String("TESSELLATED_")) || type.contains(QLatin1String("TRIANGULATED_"));
        static const char *const kShapes[] = {"MANIFOLD_SOLID_BREP", "FACETED_BREP", "BREP_WITH_VOIDS", "SHELL_BASED_SURFACE_MODEL", "FACE_BASED_SURFACE_MODEL", "CLOSED_SHELL",
                                              "OPEN_SHELL", "CONNECTED_FACE_SET", "ORIENTED_CLOSED_SHELL", "ORIENTED_OPEN_SHELL"};
        const bool shape = stored || std::any_of(std::begin(kShapes), std::end(kShapes), [&](const char *t) { return m_file.is(r, t); });
        if (!shape) {
            static const char *const kNoBody[] = {"AXIS2_PLACEMENT_3D", "AXIS1_PLACEMENT", "AXIS2_PLACEMENT_2D", "CARTESIAN_POINT", "DIRECTION", "PLACEMENT", "PLANE", "CAMERA_MODEL_D3",
                                                  "PLANAR_BOX", "DESCRIPTIVE_REPRESENTATION_ITEM", "MEASURE_REPRESENTATION_ITEM", "VALUE_REPRESENTATION_ITEM", "COMPLEX"};
            if (type.contains(QLatin1String("CURVE")) || type == QLatin1String("GEOMETRIC_SET") || type == QLatin1String("LINE") || type == QLatin1String("CIRCLE") || type == QLatin1String("POLYLINE"))
                warn(QStringLiteral("Линии и точки, не входящие в тела, не читаются."));
            else if (type.contains(QLatin1String("ANNOTATION")) || type.contains(QLatin1String("STYLED")) || type.contains(QLatin1String("CALLOUT")))
                warn(QStringLiteral("Размеры и аннотации модели не читаются."));
            else if (std::none_of(std::begin(kNoBody), std::end(kNoBody), [&](const char *t) { return type == QLatin1String(t); }))
                incomplete(QStringLiteral("Геометрия вида %1 не поддерживается и пропущена.").arg(type));
            continue;
        }
        if (stored && !tessellatedOnly) continue; // the same body is also given exactly
        const Frame at = product(place, i.place);
        if (!once.insert({i.id, {{at.o.x, at.o.y, at.o.z, at.x.x, at.x.y, at.x.z, at.y.x, at.y.y, at.y.z, at.z.x, at.z.y, at.z.z}}}).second) continue;
        m_used.insert(i.id);
        const std::shared_ptr<Body> b = body(i.id, i.units);
        if (!b) continue;
        m_triangleCount += b->mesh.t.size();
        if (m_triangleCount > kMaxTriangles) continue;
        m_summary.solidsCount += b->solids;
        m_summary.shellsCount += b->shells;
        m_summary.facesCount += b->faces;
        const QString label = !name.isEmpty() ? name : (b->name.isEmpty() ? QStringLiteral("STEP_Solid_%1").arg(m_model.parts.size() + 1) : b->name);
        if (b->badFaces > 0) {
            m_summary.skippedFaces += b->badFaces;
            QStringList why = b->problems.mid(0, 4);
            if (b->problems.size() > 4) why.append(QStringLiteral("…"));
            incomplete(QStringLiteral("Деталь '%1': не построено граней %2 из %3 (%4).").arg(label).arg(b->badFaces).arg(b->faces).arg(why.join(QStringLiteral("; "))));
        }
        AiParametric3dPartMesh &pm = parts[b->solid || b->closed ? 0 : 1];
        pm.name = label;
        if (pm.solidCount == 1 && pm.vertices.isEmpty()) pm.solidCount = 0;
        if (pm.colorHex.isEmpty()) pm.colorHex = b->colour;
        const int first = int(pm.vertices.size());
        const double det = determinant(at);
        for (const Vec3 &v : b->mesh.v) pm.vertices.append(at.world(v));
        for (const auto &t : b->mesh.t) {
            if (det < 0.0) pm.triangles.append({t[0] + first, t[2] + first, t[1] + first});
            else pm.triangles.append({t[0] + first, t[1] + first, t[2] + first});
        }
        const double k = std::cbrt(std::abs(det));
        pm.solidCount += b->solid && b->closed ? 1 : 0;
        pm.facetingToleranceMm = std::max(pm.facetingToleranceMm, b->facetingTolerance * k);
        pm.volumeToleranceMm3 += b->volumeTolerance * std::abs(det);
        if (!b->closed) {
            pm.isClosed = false;
            if (b->solid) incomplete(QStringLiteral("Деталь '%1': тело прочитано не замкнутым, его объём и масса неизвестны.").arg(label));
            else warn(QStringLiteral("Деталь '%1' задана поверхностями, а не телом: объёма и массы у неё нет.").arg(label));
        }
    }
    for (AiParametric3dPartMesh &pm : parts) {
        if (pm.triangles.isEmpty()) continue;
        if (&pm == &parts[1] && !parts[0].triangles.isEmpty()) pm.name += QStringLiteral(" (поверхности)");
        pm.materialSpec = material(definition);
        pm.material = pm.materialSpec.displayName;
        pm.densityKgM3 = pm.materialSpec.densityKgM3;
        pm.ifcClass = QStringLiteral("IFCBUILDINGELEMENTPROXY");
        if (pm.colorHex.isEmpty()) pm.colorHex = pm.materialSpec.defaultColorHex;
        if (!pm.isClosed) pm.volumeToleranceMm3 = 0.0;
        for (const QString &w : std::as_const(pm.materialSpec.warnings)) warn(w);
        pm.isManifold = pm.isClosed && AiParametric3dEngine::isWatertightManifold(pm);
        m_model.parts.append(pm);
    }
}

void ModelReader::walk(Id definition, const Frame &place, std::set<Id> &path, const QString &occurrenceName)
{
    if (AiToolCancellation::isCancelled()) return;
    if (++m_occurrences > kMaxOccurrences) return;
    m_walked.insert(definition);
    const auto children = m_children.find(definition);
    m_mapped.clear();
    if (children != m_children.end())
        for (const Link &l : children->second)
            if (!m_placementOf.count(l.nauo))
                for (Id rep : m_representations[l.child]) m_mapped[rep];
    std::vector<Item> items;
    std::set<Id> seen, reps;
    for (Id rep : m_representations[definition]) collect(rep, Frame{}, seen, reps, items, definition);
    QString name = productName(definition);
    if (name.isEmpty()) name = occurrenceName;
    const qsizetype before = m_model.parts.size();
    if (!items.empty()) addPart(items, place, name, definition);
    if (children == m_children.end()) {
        if (m_model.parts.size() == before) warn(QStringLiteral("Изделие '%1' не содержит тел.").arg(name));
        return;
    }
    std::vector<std::pair<Link, Frame>> below;
    for (const Link &l : children->second) {
        Frame t;
        if (!link(l, definition, t)) incomplete(QStringLiteral("Положение '%1' в сборке '%2' не указано или не читается: деталь оставлена в начале координат.").arg(productName(l.child), name));
        below.push_back({l, t});
    }
    for (const auto &[l, t] : below) {
        if (path.count(l.child)) {
            incomplete(QStringLiteral("Сборка '%1' входит сама в себя, повтор пропущен.").arg(productName(l.child)));
            continue;
        }
        const Record *n = m_file.find(l.nauo);
        const std::vector<View> na = n ? m_file.args(*n) : std::vector<View>{};
        path.insert(l.child);
        walk(l.child, product(place, t), path, na.size() > 1 ? toText(na[1]) : QString());
        path.erase(l.child);
    }
}

bool ModelReader::read(QString *errOut)
{
    m_summary.schema = m_file.schema;
    m_summary.description = m_file.description;
    m_summary.totalEntities = int(m_file.records.size());
    if (m_file.truncated) incomplete(QStringLiteral("Файл обрывается: нет завершающей записи END-ISO-10303-21. Часть модели может отсутствовать."));
    if (m_file.dangling > 0) incomplete(QStringLiteral("В файле есть ссылки на отсутствующие записи (%1): часть модели потеряна.").arg(m_file.dangling));
    if (m_file.duplicates > 0) incomplete(QStringLiteral("В файле повторяются номера записей (%1): прочитаны первые из них.").arg(m_file.duplicates));

    const auto records = [&](const char *type) { return m_file.ofType(type); };
    std::unordered_map<Id, Id> definitionOf; // PRODUCT_DEFINITION_SHAPE -> PRODUCT_DEFINITION or NAUO
    for (Id id : records("PRODUCT_DEFINITION_SHAPE")) {
        const auto a = m_file.args(*m_file.find(id));
        if (a.size() > 2) definitionOf[id] = toRef(a[2]);
    }
    for (Id id : records("SHAPE_DEFINITION_REPRESENTATION")) {
        const std::vector<Id> r = toRefs(m_file.find(id)->args);
        const auto d = r.size() == 2 ? definitionOf.find(r[0]) : definitionOf.end();
        if (d == definitionOf.end()) continue;
        std::vector<Id> &reps = m_representations[d->second];
        if (std::find(reps.begin(), reps.end(), r[1]) == reps.end()) reps.push_back(r[1]);
    }
    std::set<Id> positioned;
    for (Id id : records("CONTEXT_DEPENDENT_SHAPE_REPRESENTATION")) {
        const std::vector<Id> r = toRefs(m_file.find(id)->args);
        const auto d = r.size() == 2 ? definitionOf.find(r[1]) : definitionOf.end();
        if (d == definitionOf.end()) continue;
        m_placementOf.emplace(d->second, r[0]);
        if (!m_file.is(m_file.find(d->second), "NEXT_ASSEMBLY_USAGE_OCCURRENCE")) incomplete(QStringLiteral("В сборке есть положение без детали: часть модели потеряна."));
        positioned.insert(r[0]);
    }
    std::set<Id> relations;
    for (const char *type : {"SHAPE_REPRESENTATION_RELATIONSHIP", "REPRESENTATION_RELATIONSHIP"})
        for (Id id : records(type)) relations.insert(id);
    for (Id id : relations) {
        if (positioned.count(id)) continue;
        const Record &r = *m_file.find(id);
        const auto a = r.type.empty() ? split(m_file.part(r, "REPRESENTATION_RELATIONSHIP")) : m_file.args(r);
        if (a.size() < 4) continue;
        const Id rep1 = toRef(a[2]), rep2 = toRef(a[3]);
        const auto t = split(m_file.part(r, "REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION"));
        if (rep1 == rep2) continue;
        if (!t.empty()) {
            m_placed[rep2].push_back({rep1, toRef(t.size() > 4 ? t[4] : t[0]), false});
        } else {
            m_related[rep1].push_back(rep2);
            m_related[rep2].push_back(rep1);
        }
    }
    for (const char *type : {"STYLED_ITEM", "OVER_RIDING_STYLED_ITEM"})
        for (Id id : records(type)) {
            const auto a = m_file.args(*m_file.find(id));
            if (a.size() < 3) continue;
            for (Id style : toRefs(a[1])) {
                const QString c = colour(style, 0);
                if (c.isEmpty()) continue;
                m_colours[toRef(a[2])] = c;
                break;
            }
        }
    for (Id id : records("PROPERTY_DEFINITION")) {
        const auto a = m_file.args(*m_file.find(id));
        if (a.size() > 2 && toText(a[0]).contains(QLatin1String("material"), Qt::CaseInsensitive)) m_materials[toRef(a[2])].push_back(id);
    }

    std::set<Id> components;
    for (Id id : records("NEXT_ASSEMBLY_USAGE_OCCURRENCE")) {
        const auto a = m_file.args(*m_file.find(id));
        if (a.size() < 5) continue;
        ++m_summary.assemblyRelationsCount;
        const Record *child = m_file.find(toRef(a[4])), *parent = m_file.find(toRef(a[3]));
        const auto product = [&](const Record *x) { return m_file.is(x, "PRODUCT_DEFINITION") || m_file.is(x, "PRODUCT_DEFINITION_WITH_ASSOCIATED_DOCUMENTS"); };
        if (!product(child) || !product(parent)) incomplete(QStringLiteral("Вхождение в сборку ссылается не на изделие: часть модели потеряна."));
        m_children[toRef(a[3])].push_back({id, toRef(a[4])});
        components.insert(toRef(a[4]));
    }
    std::vector<Id> definitions = records("PRODUCT_DEFINITION");
    for (Id id : records("PRODUCT_DEFINITION_WITH_ASSOCIATED_DOCUMENTS")) definitions.push_back(id);
    std::vector<Id> roots;
    for (Id id : definitions)
        if (!components.count(id)) roots.push_back(id);
    if (roots.empty() && !definitions.empty()) {
        incomplete(QStringLiteral("Все изделия файла входят друг в друга: начало сборки не определено."));
        roots.push_back(definitions.front());
    }
    const auto start = [&](Id id) {
        std::set<Id> path{id};
        if (m_model.modelName.isEmpty() && m_children.count(id)) m_model.modelName = productName(id);
        walk(id, Frame{}, path, QString());
    };
    for (Id id : roots) start(id);
    for (Id id : definitions) {
        if (m_walked.count(id) || m_occurrences > kMaxOccurrences) continue;
        incomplete(QStringLiteral("Изделие '%1' входит само в себя и ни к чему не привязано: его положение не определено.").arg(productName(id)));
        start(id);
    }

    // Bodies that belong to no product.
    std::vector<std::pair<Id, Id>> loose;
    std::set<Id> listed;
    for (const Record &r : m_file.records) {
        const bool representation = r.type.size() >= 14 && r.type.substr(r.type.size() - 14) == "REPRESENTATION" && r.type.find("PRESENTATION_R") == View::npos;
        if (!representation) continue;
        const auto a = m_file.args(r);
        for (Id item : a.size() > 1 ? toRefs(a[1]) : std::vector<Id>{})
            if (!m_used.count(item) && listed.insert(item).second) {
                const Record *x = m_file.find(item);
                if (BodyBuilder::isSolid(m_file, x) || m_file.is(x, "SHELL_BASED_SURFACE_MODEL")) loose.push_back({item, r.id});
            }
    }
    for (const char *type : {"MANIFOLD_SOLID_BREP", "FACETED_BREP", "BREP_WITH_VOIDS"})
        for (Id id : records(type))
            if (!m_used.count(id) && listed.insert(id).second) loose.push_back({id, 0});
    for (const auto &[item, rep] : loose) {
        if (m_used.count(item)) continue;
        Units u;
        if (rep) u = units(rep);
        else if (!m_units.empty()) u = m_units.begin()->second;
        else u = units(0);
        addPart({{item, Frame{}, u}}, Frame{}, QString(), 0);
    }

    if (AiToolCancellation::isCancelled()) {
        if (errOut) *errOut = QStringLiteral("Чтение STEP остановлено пользователем.");
        return false;
    }
    if (m_occurrences > kMaxOccurrences) incomplete(QStringLiteral("В сборке больше %1 вхождений, остальные пропущены.").arg(kMaxOccurrences));
    if (m_triangleCount > kMaxTriangles) incomplete(QStringLiteral("Модель слишком подробная: прочитаны первые %1 млн треугольников.").arg(kMaxTriangles / 1000000));
    if (m_model.parts.isEmpty()) incomplete(QStringLiteral("В файле не найдено тел, которые можно прочитать."));

    for (const auto &u : m_units)
        if (u.second.known) {
            m_summary.unitName = u.second.name;
            m_summary.unitScaleToMm = u.second.length;
        }
    for (qsizetype i = 0; i < m_order.size() && i < 40; ++i) {
        const int n = m_warnings[m_order.at(i)];
        m_summary.warnings.append(n > 1 ? QStringLiteral("%1 (повторов: %2)").arg(m_order.at(i)).arg(n) : m_order.at(i));
    }
    if (m_order.size() > 40) m_summary.warnings.append(QStringLiteral("…и ещё предупреждений: %1.").arg(m_order.size() - 40));
    return true;
}

} // namespace

bool AiStepExchange::importStep(const QString &inputStepPath, AiParametric3dModel &outModel, AiStepInspectSummary *summaryOut, QString *errOut)
{
    outModel = AiParametric3dModel{};
    AiStepInspectSummary summary;
    Part21File file;
    if (!file.load(inputStepPath, errOut)) return false;
    ModelReader reader(file, outModel, summary);
    if (!reader.read(errOut)) return false;

    if (outModel.modelName.isEmpty()) outModel.modelName = QFileInfo(inputStepPath).completeBaseName();
    if (!outModel.parts.isEmpty()) AiParametric3dEngine::recomputeModelMassProperties(outModel);
    outModel.warnings = summary.warnings;
    for (const AiParametric3dPartMesh &p : std::as_const(outModel.parts)) summary.facetingToleranceMm = std::max(summary.facetingToleranceMm, p.facetingToleranceMm);
    summary.partsCount = outModel.parts.isEmpty() ? int(file.ofType("PRODUCT").size()) : int(outModel.parts.size());
    if (summaryOut) *summaryOut = summary;
    return true;
}
