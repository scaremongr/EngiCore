#include "engineering/AiIfcStepFile.h"

#include "AiBimEngine.h"

#include <QStringDecoder>

#include <algorithm>
#include <cmath>

namespace {

bool isStepSpace(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v' || c == '\0';
}

/// Next statement up to ';' without comments and line breaks. False at the end of the data.
bool nextStatement(const char *d, qint64 n, qint64 &pos, QByteArray &out, bool &terminated)
{
    out.resize(0);
    terminated = false;
    bool inStr = false;
    while (pos < n) {
        const char c = d[pos];
        if (inStr) {
            // A line break inside a string literal is not part of the text (ISO 10303-21, 6.4.3).
            if (c != '\r' && c != '\n') out.append(c);
            if (c == '\'') inStr = false; // a doubled quote re-enters the string at the next character
            ++pos;
            continue;
        }
        if (c == '\'') {
            inStr = true;
            out.append(c);
            ++pos;
        } else if (c == '/' && pos + 1 < n && d[pos + 1] == '*') {
            pos += 2;
            while (pos + 1 < n && !(d[pos] == '*' && d[pos + 1] == '/')) ++pos;
            pos = std::min(n, pos + 2);
        } else if (c == ';') {
            ++pos;
            terminated = true;
            return true;
        } else {
            if (!isStepSpace(c)) out.append(c);
            else if (!out.isEmpty() && out.back() != ' ') out.append(' ');
            ++pos;
        }
    }
    return !out.trimmed().isEmpty();
}

QString firstOfList(const QString &arg)
{
    const QStringList l = AiStepFile::list(arg);
    return l.isEmpty() ? QString() : AiStepFile::text(l.first());
}

double siPrefix(const QString &arg)
{
    static const QHash<QString, double> k = {
        {QStringLiteral(".EXA."), 1e18}, {QStringLiteral(".PETA."), 1e15}, {QStringLiteral(".TERA."), 1e12},
        {QStringLiteral(".GIGA."), 1e9}, {QStringLiteral(".MEGA."), 1e6}, {QStringLiteral(".KILO."), 1e3},
        {QStringLiteral(".HECTO."), 1e2}, {QStringLiteral(".DECA."), 1e1}, {QStringLiteral(".DECI."), 1e-1},
        {QStringLiteral(".CENTI."), 1e-2}, {QStringLiteral(".MILLI."), 1e-3}, {QStringLiteral(".MICRO."), 1e-6},
        {QStringLiteral(".NANO."), 1e-9}, {QStringLiteral(".PICO."), 1e-12}, {QStringLiteral(".FEMTO."), 1e-15},
        {QStringLiteral(".ATTO."), 1e-18}};
    return k.value(arg.trimmed().toUpper(), 1.0);
}

QString lengthLabelFor(double f)
{
    struct L { double f; const char *id; };
    for (const L &l : {L{0.001, "mm"}, L{0.01, "cm"}, L{0.1, "dm"}, L{1.0, "m"}, L{1000.0, "km"}, L{0.0254, "in"},
                       L{0.3048, "ft"}, L{0.9144, "yd"}, L{1609.344, "mi"}}) {
        if (std::abs(f - l.f) <= 1e-5 * l.f) return QString::fromLatin1(l.id);
    }
    return QStringLiteral("%1 m").arg(f, 0, 'g', 9);
}

} // namespace

// ─── STEP file ──────────────────────────────────────────────────────────────

AiStepFile AiStepFile::parse(const QByteArray &bytes, const Options &options)
{
    AiStepFile f;
    const char *d = bytes.constData();
    const qint64 n = bytes.size();
    qint64 pos = 0;
    enum { None, Header, Data } section = None;
    bool dataClosed = false;

    QStringDecoder check(QStringDecoder::Utf8);
    auto decode = [&](const QByteArray &b) -> QString {
        const bool ascii = std::all_of(b.cbegin(), b.cend(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
        if (ascii) return QString::fromLatin1(b);
        check.resetState();
        const QString s = check.decode(b);
        if (check.hasError()) f.invalidUtf8 = true;
        return s;
    };

    QByteArray stmt;
    stmt.reserve(1024);
    int counter = 0;
    bool terminated = false;
    while (nextStatement(d, n, pos, stmt, terminated)) {
        if ((counter++ & 255) == 0 && options.shouldCancel && options.shouldCancel()) {
            f.cancelled = true;
            return f;
        }
        const QByteArray s = stmt.trimmed();
        if (s.isEmpty()) continue;

        if (s.front() != '#') {
            const QByteArray up = s.left(24).toUpper();
            if (up == "HEADER") section = Header;
            else if (up == "DATA" || up.startsWith("DATA(") || up.startsWith("DATA (")) {
                section = Data;
                f.hasDataSection = true;
                dataClosed = false;
            } else if (up == "ENDSEC") {
                if (section == Data) dataClosed = true;
                section = None;
            } else if (section == Header) {
                const QString h = decode(s);
                const int lp = h.indexOf(QLatin1Char('(')), rp = h.lastIndexOf(QLatin1Char(')'));
                if (lp <= 0 || rp <= lp) continue;
                const QString name = h.left(lp).trimmed().toUpper();
                const QStringList a = splitArgs(h.mid(lp + 1, rp - lp - 1));
                if (name == QLatin1String("FILE_SCHEMA") && !a.isEmpty()) {
                    f.schema = firstOfList(a.first()).trimmed();
                } else if (name == QLatin1String("FILE_NAME")) {
                    if (a.size() > 1) f.timestamp = text(a.at(1));
                    if (a.size() > 3) f.organization = firstOfList(a.at(3));
                    if (a.size() > 4) f.preprocessor = text(a.at(4));
                    if (a.size() > 5) f.originatingSystem = text(a.at(5));
                }
            } else if (section == Data) {
                ++f.malformedRecords;
            }
            continue;
        }
        if (section != Data) continue;
        if (!terminated) break; // the file ends inside this record
        if (options.maxEntities > 0 && f.records.size() >= options.maxEntities) {
            f.entityLimitHit = true;
            break;
        }

        const int eq = s.indexOf('=');
        const int lp = s.indexOf('(', eq + 1);
        const int rp = s.lastIndexOf(')');
        bool okId = false;
        const int id = eq > 1 ? s.mid(1, eq - 1).trimmed().toInt(&okId) : 0;
        if (!okId || id <= 0 || lp < 0 || rp < lp) {
            ++f.malformedRecords;
            continue;
        }
        AiStepRecord r;
        r.id = id;
        // An empty type is a complex instance "#1=(A()B());". IFC does not use them.
        r.type = QString::fromLatin1(s.mid(eq + 1, lp - eq - 1).trimmed().toUpper());
        r.args = splitArgs(decode(s.mid(lp + 1, rp - lp - 1)));
        if (f.records.contains(id)) f.duplicateIds.append(id);
        else f.order.append(id);
        f.records.insert(id, std::move(r));
    }
    f.truncated = f.hasDataSection && !dataClosed && !f.entityLimitHit;
    return f;
}

const AiStepRecord *AiStepFile::find(int id) const
{
    const auto it = records.constFind(id);
    return it == records.constEnd() ? nullptr : &it.value();
}

QStringList AiStepFile::warnings() const
{
    QStringList w;
    if (truncated) {
        w << QStringLiteral("Файл IFC обрывается: нет конца секции DATA (ENDSEC). Прочитано записей: %1, результат неполный.")
                 .arg(records.size());
    }
    if (malformedRecords > 0) {
        w << QStringLiteral("Пропущено повреждённых записей STEP: %1.").arg(malformedRecords);
    }
    if (!duplicateIds.isEmpty()) {
        w << QStringLiteral("Повторяются номера записей STEP (%1 шт., например #%2): использована последняя запись.")
                 .arg(duplicateIds.size()).arg(duplicateIds.first());
    }
    if (invalidUtf8) {
        w << QStringLiteral("Тексты файла записаны не по ISO 10303-21 и не в UTF-8: часть имён может читаться неверно.");
    }
    return w;
}

QStringList AiStepFile::splitArgs(const QString &body)
{
    QStringList out;
    int depth = 0;
    bool inStr = false;
    int start = 0;
    const int n = body.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = body.at(i);
        if (ch == QLatin1Char('\'')) inStr = !inStr; // a doubled quote toggles twice
        else if (inStr) continue;
        else if (ch == QLatin1Char('(')) ++depth;
        else if (ch == QLatin1Char(')')) --depth;
        else if (ch == QLatin1Char(',') && depth == 0) {
            out.append(body.mid(start, i - start).trimmed());
            start = i + 1;
        }
    }
    const QString last = body.mid(start).trimmed();
    if (!last.isEmpty() || !out.isEmpty()) out.append(last);
    return out;
}

bool AiStepFile::isNull(const QString &arg)
{
    const QString t = arg.trimmed();
    return t.isEmpty() || t == QLatin1String("$") || t == QLatin1String("*");
}

int AiStepFile::ref(const QString &arg)
{
    const QStringView t = QStringView(arg).trimmed();
    if (!t.startsWith(QLatin1Char('#'))) return 0;
    bool ok = false;
    const int id = t.mid(1).toInt(&ok);
    return ok && id > 0 ? id : 0;
}

QStringList AiStepFile::list(const QString &arg)
{
    const QString t = arg.trimmed();
    if (t.size() < 2 || !t.startsWith(QLatin1Char('(')) || !t.endsWith(QLatin1Char(')'))) return {};
    return splitArgs(t.mid(1, t.size() - 2));
}

QList<int> AiStepFile::refs(const QString &arg)
{
    QList<int> out;
    for (const QString &p : list(arg)) {
        const int id = ref(p);
        if (id > 0) out.append(id);
    }
    return out;
}

QString AiStepFile::unwrap(const QString &arg)
{
    const QString t = arg.trimmed();
    const int lp = t.indexOf(QLatin1Char('('));
    if (lp > 0 && t.at(0).isLetter() && t.endsWith(QLatin1Char(')'))) return unwrap(t.mid(lp + 1, t.size() - lp - 2));
    return t;
}

double AiStepFile::number(const QString &arg, double fallback, bool *okOut)
{
    bool ok = false;
    const double v = unwrap(arg).toDouble(&ok);
    ok = ok && std::isfinite(v);
    if (okOut) *okOut = ok;
    return ok ? v : fallback;
}

QString AiStepFile::text(const QString &arg)
{
    const QString t = unwrap(arg);
    if (t.size() >= 2 && t.startsWith(QLatin1Char('\'')) && t.endsWith(QLatin1Char('\''))) {
        return AiBimEngine::decodeStepString(t.mid(1, t.size() - 2));
    }
    return {};
}

bool AiStepFile::isTrue(const QString &arg, bool fallback)
{
    const QString t = unwrap(arg).toUpper();
    if (t == QLatin1String(".T.")) return true;
    if (t == QLatin1String(".F.")) return false;
    return fallback;
}

bool AiStepFile::vec3(int id, double scale, AiVec3d &out) const
{
    const AiStepRecord *r = find(id);
    if (!r || r->args.isEmpty()) return false;
    const QStringList c = list(r->args.first());
    if (c.size() < 2) return false;
    bool okX = false, okY = false, okZ = true;
    out.x = number(c.at(0), 0.0, &okX) * scale;
    out.y = number(c.at(1), 0.0, &okY) * scale;
    out.z = c.size() > 2 ? number(c.at(2), 0.0, &okZ) * scale : 0.0;
    return okX && okY && okZ;
}

// ─── Units ──────────────────────────────────────────────────────────────────

bool AiIfcUnits::unitFactor(const AiStepFile &file, int unitId, Kind kind, double &out, int depth)
{
    const AiStepRecord *u = file.find(unitId);
    if (!u || depth > 8) return false;
    if (u->type == QLatin1String("IFCSIUNIT") && u->args.size() >= 4) {
        const QString name = u->args.at(3).trimmed().toUpper();
        const double p = siPrefix(u->args.at(2));
        switch (kind) {
        case Kind::Length: if (name != QLatin1String(".METRE.")) return false; out = p; return true;
        case Kind::Area:   if (name != QLatin1String(".SQUARE_METRE.")) return false; out = p * p; return true;
        case Kind::Volume: if (name != QLatin1String(".CUBIC_METRE.")) return false; out = p * p * p; return true;
        case Kind::Angle:  if (name != QLatin1String(".RADIAN.")) return false; out = p; return true;
        case Kind::Mass:   if (name != QLatin1String(".GRAM.")) return false; out = p * 1e-3; return true;
        }
        return false;
    }
    if (u->type.startsWith(QLatin1String("IFCCONVERSIONBASEDUNIT")) && u->args.size() >= 4) {
        const AiStepRecord *m = file.find(u->args.at(3));
        bool ok = false;
        const double v = m ? AiStepFile::number(m->arg(0), 0.0, &ok) : 0.0;
        double base = 1.0;
        if (!ok || v <= 0.0 || !unitFactor(file, AiStepFile::ref(m->arg(1)), kind, base, depth + 1)) return false;
        out = v * base;
        return true;
    }
    if (u->type == QLatin1String("IFCDERIVEDUNIT") && (kind == Kind::Area || kind == Kind::Volume)) {
        const QList<int> parts = AiStepFile::refs(u->arg(0));
        if (parts.size() != 1) return false;
        const AiStepRecord *e = file.find(parts.first());
        double base = 1.0;
        const double want = kind == Kind::Area ? 2.0 : 3.0;
        if (!e || AiStepFile::number(e->arg(1)) != want ||
            !unitFactor(file, AiStepFile::ref(e->arg(0)), Kind::Length, base, depth + 1)) {
            return false;
        }
        out = std::pow(base, want);
        return true;
    }
    return false;
}

AiIfcUnits AiIfcUnits::resolve(const AiStepFile &file)
{
    AiIfcUnits u;
    int assignment = 0;
    QSet<int> assignments;
    for (int id : file.order) {
        const AiStepRecord *r = file.find(id);
        if (r->type == QLatin1String("IFCPROJECT")) {
            const int a = AiStepFile::ref(r->arg(8));
            if (a > 0) {
                assignments.insert(a);
                if (assignment == 0) assignment = a;
            }
        }
    }
    if (assignment == 0) {
        // A damaged or partial file: a single assignment is still unambiguous.
        for (int id : file.order) {
            if (file.find(id)->type == QLatin1String("IFCUNITASSIGNMENT")) assignments.insert(id);
        }
        if (assignments.size() == 1) assignment = *assignments.cbegin();
    }
    if (assignments.size() > 1) {
        u.warnings << QStringLiteral("В файле несколько назначений единиц (IfcUnitAssignment): использованы единицы первого IfcProject.");
    }

    const AiStepRecord *a = file.find(assignment);
    for (int unitId : a ? AiStepFile::refs(a->arg(0)) : QList<int>{}) {
        const AiStepRecord *r = file.find(unitId);
        if (!r) continue;
        const QString type = r->arg(1).trimmed().toUpper();
        auto take = [&](const char *name, Kind kind, double &factor, bool &has) {
            if (type != QLatin1String(name) || has) return;
            has = unitFactor(file, unitId, kind, factor);
            if (!has && kind == Kind::Length) {
                u.error = QStringLiteral("Единица длины проекта (#%1 %2) не распознана: размеры модели нельзя перевести в метры.")
                              .arg(unitId).arg(r->type);
            } else if (!has) {
                u.warnings << QStringLiteral("Единица #%1 (%2, %3) не распознана.").arg(unitId).arg(r->type, type);
            }
        };
        bool hasAngle = false;
        take(".LENGTHUNIT.", Kind::Length, u.length, u.hasLength);
        take(".AREAUNIT.", Kind::Area, u.area, u.hasArea);
        take(".VOLUMEUNIT.", Kind::Volume, u.volume, u.hasVolume);
        take(".MASSUNIT.", Kind::Mass, u.mass, u.hasMass);
        take(".PLANEANGLEUNIT.", Kind::Angle, u.angle, hasAngle);
    }
    if (!u.hasLength && assignments.isEmpty()) {
        // A fragment without IfcProject: one single length unit in the file leaves no doubt.
        QSet<int> units, usedByOthers;
        for (int id : file.order) {
            const AiStepRecord *r = file.find(id);
            if (r->arg(1).trimmed().toUpper() == QLatin1String(".LENGTHUNIT.")) units.insert(id);
            for (const QString &arg : r->args) if (AiStepFile::ref(arg) > 0) usedByOthers.insert(AiStepFile::ref(arg));
        }
        if (units.size() > 1) units.subtract(usedByOthers);
        if (units.size() == 1 && unitFactor(file, *units.cbegin(), Kind::Length, u.length)) {
            u.hasLength = true;
            u.warnings << QStringLiteral("В файле нет IfcUnitAssignment: взята единственная описанная единица длины #%1.").arg(*units.cbegin());
        }
    }
    if (u.hasLength) u.error.clear();
    else if (u.error.isEmpty()) {
        u.warnings << QStringLiteral("В проекте не задана единица длины (IfcUnitAssignment): размеры прочитаны как метры, проверьте масштаб.");
    }
    u.lengthLabel = lengthLabelFor(u.length);
    return u;
}

// ─── Quantities ─────────────────────────────────────────────────────────────

void AiIfcQuantities::addSet(const AiStepFile &file, const AiIfcUnits &units, const AiStepRecord &def)
{
    const QString setName = AiStepFile::text(def.arg(2));
    double len = 0.0, area = 0.0, vol = 0.0, wt = 0.0;
    bool lenNamed = false;
    for (int qid : AiStepFile::refs(def.arg(5))) {
        const AiStepRecord *q = file.find(qid);
        if (!q || q->args.size() < 4) continue;
        const QString label = AiStepFile::text(q->args.at(0));
        const QString name = label.toLower();
        bool ok = false;
        double v = AiStepFile::number(q->args.at(3), 0.0, &ok);
        if (!ok || v < 0.0) continue;
        const int ownUnit = AiStepFile::ref(q->args.at(2));
        // The unit of the quantity, else the unit of the project, else SI. Never a guess from the magnitude.
        auto convert = [&](AiIfcUnits::Kind kind, double projectFactor) {
            double f = projectFactor;
            if (ownUnit > 0) AiIfcUnits::unitFactor(file, ownUnit, kind, f);
            v *= f;
        };
        if (q->type == QLatin1String("IFCQUANTITYLENGTH")) {
            convert(AiIfcUnits::Kind::Length, units.length);
            // Thickness, height or perimeter is a size, but not the length of the element.
            static const QStringList other = {QStringLiteral("width"), QStringLiteral("height"), QStringLiteral("depth"),
                                              QStringLiteral("thickness"), QStringLiteral("perimeter"), QStringLiteral("girth"),
                                              QStringLiteral("ширина"), QStringLiteral("высота"), QStringLiteral("толщина"),
                                              QStringLiteral("периметр")};
            const bool named = name.contains(QLatin1String("length")) || name.contains(QStringLiteral("длина"));
            const bool isOther = std::any_of(other.cbegin(), other.cend(), [&](const QString &o) { return name.contains(o); });
            if (v > 0.0 && ((named && !lenNamed) || (len <= 0.0 && !isOther))) {
                len = v;
                lenNamed = named;
            }
        } else if (q->type == QLatin1String("IFCQUANTITYAREA")) {
            convert(AiIfcUnits::Kind::Area, units.area);
            if (ownUnit == 0 && !units.hasArea) guessedAreaUnit = true;
            if (v > 0.0 && (name.contains(QLatin1String("netfloor")) || name.contains(QLatin1String("netside")) ||
                            name.contains(QLatin1String("netarea")) || area <= 0.0)) {
                area = v;
            }
        } else if (q->type == QLatin1String("IFCQUANTITYVOLUME")) {
            convert(AiIfcUnits::Kind::Volume, units.volume);
            if (ownUnit == 0 && !units.hasVolume) guessedVolumeUnit = true;
            if (v > 0.0 && (name.contains(QLatin1String("netvolume")) || vol <= 0.0)) vol = v;
        } else if (q->type == QLatin1String("IFCQUANTITYWEIGHT")) {
            convert(AiIfcUnits::Kind::Mass, units.mass);
            if (v > 0.0 && wt <= 0.0) wt = v;
        }
        sets[setName].insert(label, v);
    }
    if (lengthM <= 0.0) lengthM = len;
    if (areaM2 <= 0.0) areaM2 = area;
    if (volumeM3 <= 0.0) volumeM3 = vol;
    if (weightKg <= 0.0) weightKg = wt;
}

// ─── Placements ─────────────────────────────────────────────────────────────

AiMat4d AiIfcPlacementResolver::axisPlacement(int axisId) const
{
    const AiStepRecord *r = m_file.find(axisId);
    if (!r || r->args.isEmpty()) return AiMat4d::identity();
    AiVec3d o, z{0, 0, 1}, x{1, 0, 0};
    m_file.vec3(AiStepFile::ref(r->args.at(0)), m_scale, o);
    if (r->type == QLatin1String("IFCAXIS2PLACEMENT2D")) {
        const bool hasX = m_file.vec3(AiStepFile::ref(r->arg(1)), 1.0, x);
        return AiMat4d::fromAxis2Placement3D(o, z, x, false, hasX);
    }
    const bool hasZ = m_file.vec3(AiStepFile::ref(r->arg(1)), 1.0, z);
    const bool hasX = m_file.vec3(AiStepFile::ref(r->arg(2)), 1.0, x);
    return AiMat4d::fromAxis2Placement3D(o, z, x, hasZ, hasX);
}

AiMat4d AiIfcPlacementResolver::resolve(int placementId)
{
    if (placementId <= 0) return AiMat4d::identity();
    QList<int> chain; // from the element towards the root
    QSet<int> onChain;
    AiMat4d world = AiMat4d::identity();
    bool bad = false;
    for (int cur = placementId; cur > 0;) {
        const auto hit = m_cache.constFind(cur);
        if (hit != m_cache.constEnd()) {
            world = hit.value();
            bad = m_unsupported.contains(cur);
            break;
        }
        if (onChain.contains(cur)) {
            cycles.insert(cur);
            break;
        }
        const AiStepRecord *r = m_file.find(cur);
        if (!r) {
            missingRefs.insert(cur);
            break;
        }
        onChain.insert(cur);
        chain.append(cur);
        cur = AiStepFile::ref(r->arg(0));
    }
    for (int i = chain.size() - 1; i >= 0; --i) {
        const AiStepRecord *r = m_file.find(chain.at(i));
        int axis = AiStepFile::ref(r->arg(1));
        if (r->type == QLatin1String("IFCLINEARPLACEMENT")) {
            axis = AiStepFile::ref(r->arg(2)); // the exporter's own Cartesian equivalent, optional
            if (axis == 0) bad = true;
        } else if (r->type != QLatin1String("IFCLOCALPLACEMENT")) {
            axis = 0; // IfcGridPlacement
            bad = true;
        }
        if (axis > 0) {
            const AiStepRecord *ax = m_file.find(axis);
            if (!ax) missingRefs.insert(axis);
            else if (const int pt = AiStepFile::ref(ax->arg(0)); pt > 0 && !m_file.find(pt)) missingRefs.insert(pt);
        }
        world = AiMat4d::multiply(world, axisPlacement(axis));
        m_cache.insert(chain.at(i), world);
        if (bad) m_unsupported.insert(chain.at(i));
    }
    return world;
}

// ─── Classes ────────────────────────────────────────────────────────────────

AiIfcClassKind aiIfcClassKind(const QString &ifcClass)
{
    static const QHash<QString, AiIfcClassKind> table = [] {
        QHash<QString, AiIfcClassKind> t;
        auto add = [&t](AiIfcClassKind k, const char *names) {
            for (const QByteArray &n : QByteArray(names).split(' ')) t.insert(QStringLiteral("IFC") + QString::fromLatin1(n).toUpper(), k);
        };
        add(AiIfcClassKind::Building,
            "Beam BeamStandardCase Bearing Borehole BuildingElement BuildingElementComponent BuildingElementPart "
            "BuildingElementProxy BuiltElement CaissonFoundation Chimney CivilElement Column ColumnStandardCase Course Covering "
            "CurtainWall DeepFoundation DiscreteAccessory Door DoorStandardCase EarthworksElement EarthworksFill ElectricalElement "
            "Element ElementAssembly ElementComponent EquipmentElement Fastener Footing FurnishingElement Furniture GeographicElement "
            "Geomodel Geoslice GeotechnicalAssembly GeotechnicalElement GeotechnicalStratum ImpactProtectionDevice Kerb "
            "MechanicalFastener Member MemberStandardCase MooringDevice NavigationElement Pavement Pile Plate PlateStandardCase Rail "
            "Railing Ramp RampFlight ReinforcedSoil ReinforcingBar ReinforcingElement ReinforcingMesh Roof ShadingDevice Sign Slab "
            "SlabElementedCase SlabStandardCase Stair StairFlight SystemFurnitureElement Tendon TendonAnchor TendonConduit "
            "TrackElement TransportElement TransportationDevice Vehicle VibrationDamper VibrationIsolator VirtualElement Wall "
            "WallElementedCase WallStandardCase Window WindowStandardCase");
        add(AiIfcClassKind::Distribution,
            "Actuator AirTerminal AirTerminalBox AirToAirHeatRecovery Alarm AudioVisualAppliance Boiler Burner CableCarrierFitting "
            "CableCarrierSegment CableFitting CableSegment Chiller Coil CommunicationsAppliance Compressor Condenser Controller "
            "ConveyorSegment CooledBeam CoolingTower Damper DistributionBoard DistributionChamberElement DistributionControlElement "
            "DistributionElement DistributionFlowElement DuctFitting DuctSegment DuctSilencer ElectricAppliance "
            "ElectricDistributionBoard ElectricDistributionPoint ElectricFlowStorageDevice ElectricFlowTreatmentDevice "
            "ElectricGenerator ElectricMotor ElectricTimeControl EnergyConversionDevice Engine EvaporativeCooler Evaporator Fan Filter "
            "FireSuppressionTerminal FlowController FlowFitting FlowInstrument FlowMeter FlowMovingDevice FlowSegment "
            "FlowStorageDevice FlowTerminal FlowTreatmentDevice HeatExchanger Humidifier Interceptor JunctionBox Lamp LightFixture "
            "LiquidTerminal MedicalDevice MobileTelecommunicationsAppliance MotorConnection Outlet PipeFitting PipeSegment "
            "ProtectiveDevice ProtectiveDeviceTrippingUnit Pump SanitaryTerminal Sensor Signal SolarDevice SpaceHeater StackTerminal "
            "SwitchingDevice Tank Transformer TubeBundle UnitaryControlElement UnitaryEquipment Valve WasteTerminal");
        add(AiIfcClassKind::Feature,
            "ChamferEdgeFeature EarthworksCut EdgeFeature FeatureElement FeatureElementAddition FeatureElementSubtraction "
            "OpeningElement OpeningStandardCase ProjectionElement RoundedEdgeFeature SurfaceFeature VoidingFeature");
        add(AiIfcClassKind::Space, "Space");
        add(AiIfcClassKind::SpatialStructure,
            "Bridge BridgePart Building BuildingStorey ExternalSpatialElement ExternalSpatialStructureElement Facility FacilityPart "
            "FacilityPartCommon MarineFacility MarinePart Railway RailwayPart Road RoadPart Site SpatialElement "
            "SpatialStructureElement SpatialZone");
        add(AiIfcClassKind::OtherProduct,
            "Alignment AlignmentCant AlignmentHorizontal AlignmentSegment AlignmentVertical Annotation DistributionPort Grid "
            "LinearElement LinearPositioningElement Port PositioningElement Product Proxy Referent StructuralAction "
            "StructuralActivity StructuralConnection StructuralCurveAction StructuralCurveConnection StructuralCurveMember "
            "StructuralCurveMemberVarying StructuralCurveReaction StructuralItem StructuralLinearAction "
            "StructuralLinearActionVarying StructuralMember StructuralPlanarAction StructuralPlanarActionVarying "
            "StructuralPointAction StructuralPointConnection StructuralPointReaction StructuralReaction StructuralSurfaceAction "
            "StructuralSurfaceConnection StructuralSurfaceMember StructuralSurfaceMemberVarying StructuralSurfaceReaction");
        return t;
    }();
    return table.value(ifcClass, AiIfcClassKind::NotProduct);
}

bool aiIfcIsValidGlobalId(const QString &g)
{
    if (g.size() != 22 || g.at(0) < QLatin1Char('0') || g.at(0) > QLatin1Char('3')) return false;
    return std::all_of(g.cbegin(), g.cend(), [](QChar c) {
        return (c >= QLatin1Char('0') && c <= QLatin1Char('9')) || (c >= QLatin1Char('A') && c <= QLatin1Char('Z')) ||
               (c >= QLatin1Char('a') && c <= QLatin1Char('z')) || c == QLatin1Char('_') || c == QLatin1Char('$');
    });
}
