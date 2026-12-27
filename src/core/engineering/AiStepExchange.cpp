#include "engineering/AiStepExchange.h"

#include "AiToolCancellation.h"
#include "engineering/AiSolidMeshKernel.h"

#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

using Vec3 = AiParametric3dVec3;

/// Decodes ISO-10303-21 Part 21 string literal (including '' and \X2\...\X0\ / \X\HH).
QString decodeStepString(const QString &raw)
{
    QString s = raw;
    s.replace(QStringLiteral("''"), QStringLiteral("'"));
    QString out;
    out.reserve(s.size());
    int i = 0;
    const int n = s.size();
    while (i < n) {
        if (i + 3 < n && s.mid(i, 4) == QLatin1String("\\X2\\")) {
            const int endIdx = s.indexOf(QStringLiteral("\\X0\\"), i + 4);
            if (endIdx > i + 4) {
                const QString hex = s.mid(i + 4, endIdx - (i + 4));
                for (int k = 0; k + 3 < hex.size(); k += 4) {
                    bool ok = false;
                    const ushort code = hex.mid(k, 4).toUShort(&ok, 16);
                    if (ok) out.append(QChar(code));
                }
                i = endIdx + 4;
                continue;
            }
        }
        if (i + 3 < n && s.mid(i, 3) == QLatin1String("\\X\\") && i + 5 <= n) {
            bool ok = false;
            const ushort code = s.mid(i + 3, 2).toUShort(&ok, 16);
            if (ok) {
                out.append(QChar(code));
                i += 5;
                continue;
            }
        }
        if (i + 1 < n && s.at(i) == QLatin1Char('\\') && s.at(i + 1) == QLatin1Char('\\')) {
            out.append(QLatin1Char('\\'));
            i += 2;
            continue;
        }
        out.append(s.at(i));
        ++i;
    }
    return out;
}

QColor parseColorHex(const QString &hex)
{
    QColor c(hex.trimmed());
    if (!c.isValid()) c = QColor(140, 155, 174);
    return c;
}

struct StepEntity
{
    int id = 0;
    QString type; // UPPERCASE
    QString argsRaw; // contents inside outer (...)
};

/// Splits top-level comma-separated arguments inside a STEP parameter list,
/// respecting nested parentheses and single-quoted string literals.
QStringList splitStepArgs(const QString &s)
{
    QStringList out;
    int depth = 0;
    bool inStr = false;
    int start = 0;
    const int n = s.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = s.at(i);
        if (inStr) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < n && s.at(i + 1) == QLatin1Char('\'')) {
                    ++i; // escaped quote
                } else {
                    inStr = false;
                }
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
        } else if (ch == QLatin1Char('(')) {
            ++depth;
        } else if (ch == QLatin1Char(')')) {
            if (depth > 0) --depth;
        } else if (ch == QLatin1Char(',') && depth == 0) {
            out.append(s.mid(start, i - start).trimmed());
            start = i + 1;
        }
    }
    if (start <= n) {
        const QString tail = s.mid(start).trimmed();
        if (!tail.isEmpty() || !out.isEmpty()) out.append(tail);
    }
    return out;
}

QString unwrapParens(const QString &s)
{
    const QString t = s.trimmed();
    if (t.size() >= 2 && t.startsWith(QLatin1Char('(')) && t.endsWith(QLatin1Char(')'))) {
        return t.mid(1, t.size() - 2).trimmed();
    }
    return t;
}

QString parseStepStrArg(const QString &tok)
{
    const QString t = tok.trimmed();
    if (t.size() >= 2 && t.startsWith(QLatin1Char('\'')) && t.endsWith(QLatin1Char('\''))) {
        return decodeStepString(t.mid(1, t.size() - 2));
    }
    return QString();
}

int parseStepRef(const QString &tok)
{
    const QString t = tok.trimmed();
    if (t.startsWith(QLatin1Char('#'))) {
        bool ok = false;
        const int id = t.mid(1).toInt(&ok);
        return ok ? id : 0;
    }
    return 0;
}

QList<int> parseStepRefList(const QString &tok)
{
    QList<int> refs;
    const QString inner = unwrapParens(tok);
    if (inner.isEmpty()) return refs;
    const QStringList parts = splitStepArgs(inner);
    refs.reserve(parts.size());
    for (const QString &p : parts) {
        const int id = parseStepRef(p);
        if (id > 0) refs.append(id);
    }
    return refs;
}

bool parseStepVec3(const QString &tok, Vec3 &out)
{
    const QStringList parts = splitStepArgs(unwrapParens(tok));
    if (parts.size() < 2) return false;
    bool ok0 = false, ok1 = false, ok2 = true;
    const double x = parts.at(0).toDouble(&ok0);
    const double y = parts.at(1).toDouble(&ok1);
    const double z = (parts.size() >= 3) ? parts.at(2).toDouble(&ok2) : 0.0;
    if (!ok0 || !ok1 || !ok2 || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
        return false;
    }
    out = Vec3{x, y, z};
    return true;
}

QString stripStepComments(const QString &src)
{
    QString out;
    out.reserve(src.size());
    bool inStr = false;
    bool inComment = false;
    const int n = src.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = src.at(i);
        if (inComment) {
            if (ch == QLatin1Char('*') && i + 1 < n && src.at(i + 1) == QLatin1Char('/')) {
                inComment = false;
                ++i;
            }
            continue;
        }
        if (inStr) {
            out.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < n && src.at(i + 1) == QLatin1Char('\'')) {
                    out.append(src.at(i + 1));
                    ++i;
                } else {
                    inStr = false;
                }
            }
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && src.at(i + 1) == QLatin1Char('*')) {
            inComment = true;
            ++i;
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
        }
        out.append(ch);
    }
    return out;
}

/// Splits Part 21 section text into individual semicolon-terminated statements (respecting string literals).
QStringList splitPart21Statements(const QString &secText)
{
    QStringList stmts;
    bool inStr = false;
    int start = 0;
    const int n = secText.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = secText.at(i);
        if (inStr) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < n && secText.at(i + 1) == QLatin1Char('\'')) {
                    ++i;
                } else {
                    inStr = false;
                }
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
        } else if (ch == QLatin1Char(';')) {
            const QString st = secText.mid(start, i - start).trimmed();
            if (!st.isEmpty()) stmts.append(st);
            start = i + 1;
        }
    }
    return stmts;
}

struct Transform3D
{
    double r[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    Vec3 t{0, 0, 0};

    Vec3 apply(const Vec3 &p) const
    {
        return Vec3{
            r[0][0] * p.x + r[0][1] * p.y + r[0][2] * p.z + t.x,
            r[1][0] * p.x + r[1][1] * p.y + r[1][2] * p.z + t.y,
            r[2][0] * p.x + r[2][1] * p.y + r[2][2] * p.z + t.z
        };
    }

    static Transform3D multiply(const Transform3D &a, const Transform3D &b)
    {
        Transform3D out;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                out.r[i][j] = a.r[i][0] * b.r[0][j] + a.r[i][1] * b.r[1][j] + a.r[i][2] * b.r[2][j];
            }
        }
        out.t = a.apply(b.t);
        return out;
    }
};

Vec3 norm3(const Vec3 &v, const Vec3 &fallback)
{
    const double l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (l < 1e-12) return fallback;
    return {v.x / l, v.y / l, v.z / l};
}

Vec3 cross3(const Vec3 &a, const Vec3 &b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}

} // namespace

bool AiStepExchange::exportStepAp214(const AiParametric3dModel &model,
                                     const QString &outputStepPath,
                                     QString *errOut)
{
    using AiSolidMesh::Mesh;
    if (model.parts.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Cannot export empty 3D model to STEP AP214.");
        return false;
    }

    const QFileInfo fi(outputStepPath);
    QDir().mkpath(fi.absolutePath());

    int nextId = 1;
    QStringList lines;
    const auto add = [&](const QString &expr) -> int {
        const int id = nextId++;
        lines.append(QStringLiteral("#%1=%2;").arg(id).arg(expr));
        return id;
    };
    const auto text = [](const QString &s) { return AiSolidMesh::part21Text(s); };
    const auto triple = [](const Vec3 &v) {
        return QStringLiteral("(%1,%2,%3)").arg(AiSolidMesh::part21Real(v.x), AiSolidMesh::part21Real(v.y), AiSolidMesh::part21Real(v.z));
    };
    const auto refs = [](const QList<int> &ids) {
        QStringList out;
        out.reserve(ids.size());
        for (int id : ids) out.append(QStringLiteral("#%1").arg(id));
        return out.join(QLatin1Char(','));
    };

    const int appCtx = add(QStringLiteral("APPLICATION_CONTEXT('automotive design')"));
    add(QStringLiteral("APPLICATION_PROTOCOL_DEFINITION('international standard','automotive_design',2000,#%1)").arg(appCtx));
    const int prodCtx = add(QStringLiteral("PRODUCT_CONTEXT('',#%1,'mechanical')").arg(appCtx));
    const int prodDefCtx = add(QStringLiteral("PRODUCT_DEFINITION_CONTEXT('part definition',#%1,'design')").arg(appCtx));

    // The names inside a complex instance go in alphabetical order.
    const int uLen = add(QStringLiteral("(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.))"));
    const int uAng = add(QStringLiteral("(NAMED_UNIT(*)PLANE_ANGLE_UNIT()SI_UNIT($,.RADIAN.))"));
    const int uSol = add(QStringLiteral("(NAMED_UNIT(*)SI_UNIT($,.STERADIAN.)SOLID_ANGLE_UNIT())"));
    const int unc = add(QStringLiteral("UNCERTAINTY_MEASURE_WITH_UNIT(LENGTH_MEASURE(1.E-05),#%1,'distance_accuracy_value','maximum model space distance between geometric entities')").arg(uLen));
    const int geomCtx = add(QStringLiteral("(GEOMETRIC_REPRESENTATION_CONTEXT(3)GLOBAL_UNCERTAINTY_ASSIGNED_CONTEXT((#%1))GLOBAL_UNIT_ASSIGNED_CONTEXT((#%2,#%3,#%4))REPRESENTATION_CONTEXT('Context3D','3D Context with UNIT and UNCERTAINTY'))")
                                .arg(unc).arg(uLen).arg(uAng).arg(uSol));
    const int gram = add(QStringLiteral("(MASS_UNIT()NAMED_UNIT(*)SI_UNIT($,.GRAM.))"));
    const int centimetre = add(QStringLiteral("(LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.CENTI.,.METRE.))"));
    const int uDensity = add(QStringLiteral("DERIVED_UNIT((#%1,#%2))").arg(add(QStringLiteral("DERIVED_UNIT_ELEMENT(#%1,1.)").arg(gram)))
                                 .arg(add(QStringLiteral("DERIVED_UNIT_ELEMENT(#%1,-3.)").arg(centimetre))));

    const int origPt = add(QStringLiteral("CARTESIAN_POINT('',(0.,0.,0.))"));
    const int dirZ = add(QStringLiteral("DIRECTION('',(0.,0.,1.))"));
    const int dirX = add(QStringLiteral("DIRECTION('',(1.,0.,0.))"));
    const int worldAxis = add(QStringLiteral("AXIS2_PLACEMENT_3D('',#%1,#%2,#%3)").arg(origPt).arg(dirZ).arg(dirX));

    // Every planar face becomes one FACE_SURFACE with its plane; a face without a surface is not a face for other CAD systems.
    const auto emitShell = [&](const Mesh &m, const QString &entity, const QString &name) {
        const std::vector<AiSolidMesh::PlanarFace> faces = AiSolidMesh::planarFaces(m);
        std::vector<int> uses(m.v.size(), 0);
        for (const auto &f : faces)
            for (const auto &loop : f.loops)
                for (int i : loop) ++uses[size_t(i)];
        std::vector<int> pointId(m.v.size(), 0);
        QList<int> faceIds;
        for (const auto &f : faces) {
            QStringList bounds;
            for (size_t k = 0; k < f.loops.size(); ++k) {
                const std::vector<int> &loop = f.loops[k];
                QList<int> points;
                for (size_t i = 0; i < loop.size(); ++i) {
                    const Vec3 &a = m.v[size_t(loop[(i + loop.size() - 1) % loop.size()])], &b = m.v[size_t(loop[i])], &c = m.v[size_t(loop[(i + 1) % loop.size()])];
                    // A point on a straight edge between two faces is left over from the triangles.
                    if (uses[size_t(loop[i])] == 2 && AiSolidMesh::distanceToTriangle(b, a, c, c) < 1e-9 * AiSolidMesh::distance(a, c)) continue;
                    int &id = pointId[size_t(loop[i])];
                    if (id == 0) id = add(QStringLiteral("CARTESIAN_POINT('',%1)").arg(triple(b)));
                    points.append(id);
                }
                if (points.size() < 3) continue;
                const int poly = add(QStringLiteral("POLY_LOOP('',(%1))").arg(refs(points)));
                bounds.append(QStringLiteral("#%1").arg(add(QStringLiteral("%1('',#%2,.T.)").arg(k == 0 ? QStringLiteral("FACE_OUTER_BOUND") : QStringLiteral("FACE_BOUND")).arg(poly))));
            }
            if (bounds.isEmpty()) continue;
            Vec3 u, v;
            AiSolidMesh::basisFor(f.normal, u, v);
            const int at = pointId[size_t(*std::find_if(f.loops[0].begin(), f.loops[0].end(), [&](int i) { return pointId[size_t(i)] != 0; }))];
            const int n = add(QStringLiteral("DIRECTION('',%1)").arg(triple(f.normal)));
            const int x = add(QStringLiteral("DIRECTION('',%1)").arg(triple(u)));
            const int place = add(QStringLiteral("AXIS2_PLACEMENT_3D('',#%1,#%2,#%3)").arg(at).arg(n).arg(x));
            faceIds.append(add(QStringLiteral("FACE_SURFACE('',(%1),#%2,.T.)").arg(bounds.join(QLatin1Char(','))).arg(add(QStringLiteral("PLANE('',#%1)").arg(place)))));
        }
        return add(QStringLiteral("%1('%2',(%3))").arg(entity, name, refs(faceIds)));
    };

    QList<int> products, childProdDefs, childShapeReps, styledItems;
    QStringList childNames;
    for (int pi = 0; pi < model.parts.size(); ++pi) {
        const AiParametric3dPartMesh &pm = model.parts.at(pi);
        if (AiToolCancellation::isCancelled()) {
            if (errOut) *errOut = QStringLiteral("Экспорт STEP остановлен пользователем.");
            return false;
        }
        const QString pName = text(pm.name.isEmpty() ? QStringLiteral("Part_%1").arg(pi + 1) : pm.name);
        const QString pMat = text(pm.material);

        const int prod = add(QStringLiteral("PRODUCT('PART_%1','%2','%3',(#%4))").arg(pi + 1).arg(pName, pMat).arg(prodCtx));
        products.append(prod);
        const int pdf = add(QStringLiteral("PRODUCT_DEFINITION_FORMATION('','',#%1)").arg(prod));
        const int pd = add(QStringLiteral("PRODUCT_DEFINITION('design','',#%1,#%2)").arg(pdf).arg(prodDefCtx));
        const int pds = add(QStringLiteral("PRODUCT_DEFINITION_SHAPE('','',#%1)").arg(pd));

        Mesh mesh;
        for (const auto &t : pm.triangles)
            for (int i : t)
                if (i < 0 || i >= pm.vertices.size()) {
                    if (errOut) *errOut = QStringLiteral("Деталь '%1': повреждённая сетка, экспорт в STEP невозможен.").arg(pm.name);
                    return false;
                }
        mesh.v.assign(pm.vertices.begin(), pm.vertices.end());
        mesh.t.assign(pm.triangles.begin(), pm.triangles.end());
        if (!AiSolidMesh::isClosed(mesh)) AiSolidMesh::weld(mesh, 1e-6);
        const bool closed = AiSolidMesh::isClosed(mesh);

        QList<int> bodies;
        bool faceted = closed;
        if (closed) {
            // Shells of negative volume are cavities and belong to the smallest solid around them.
            struct Shell { Mesh mesh; double volume; std::vector<size_t> cavities; };
            std::vector<Shell> solids, cavities;
            for (Mesh &m : AiSolidMesh::connectedParts(mesh)) {
                const double v = AiSolidMesh::signedVolume(m);
                (v >= 0.0 ? solids : cavities).push_back({std::move(m), std::abs(v), {}});
            }
            for (size_t c = 0; c < cavities.size(); ++c) {
                Shell *owner = nullptr;
                for (Shell &s : solids)
                    if (s.volume > cavities[c].volume && (!owner || s.volume < owner->volume) && AiSolidMesh::windingNumber(s.mesh, cavities[c].mesh.v.front()) > 0.5) owner = &s;
                if (!owner) {
                    if (errOut) *errOut = QStringLiteral("Деталь '%1': оболочка вывернута наизнанку, экспорт в STEP невозможен.").arg(pm.name);
                    return false;
                }
                owner->cavities.push_back(c);
            }
            for (const Shell &s : solids) {
                const int outer = emitShell(s.mesh, QStringLiteral("CLOSED_SHELL"), pName);
                if (s.cavities.empty()) {
                    bodies.append(add(QStringLiteral("FACETED_BREP('%1',#%2)").arg(pName).arg(outer)));
                    continue;
                }
                faceted = false;
                QList<int> voids;
                for (size_t c : s.cavities) {
                    Mesh turned = cavities[c].mesh;
                    for (auto &t : turned.t) std::swap(t[1], t[2]);
                    voids.append(add(QStringLiteral("ORIENTED_CLOSED_SHELL('',*,#%1,.F.)").arg(emitShell(turned, QStringLiteral("CLOSED_SHELL"), QString()))));
                }
                bodies.append(add(QStringLiteral("BREP_WITH_VOIDS('%1',#%2,(%3))").arg(pName).arg(outer).arg(refs(voids))));
            }
        } else {
            bodies.append(add(QStringLiteral("SHELL_BASED_SURFACE_MODEL('%1',(#%2))").arg(pName).arg(emitShell(mesh, QStringLiteral("OPEN_SHELL"), pName))));
        }

        const QColor col = parseColorHex(pm.colorHex);
        const int rgbId = add(QStringLiteral("COLOUR_RGB('',%1,%2,%3)").arg(AiSolidMesh::part21Real(col.red() / 255.0), AiSolidMesh::part21Real(col.green() / 255.0), AiSolidMesh::part21Real(col.blue() / 255.0)));
        const int fillCol = add(QStringLiteral("FILL_AREA_STYLE_COLOUR('',#%1)").arg(rgbId));
        const int fillStyle = add(QStringLiteral("FILL_AREA_STYLE('',(#%1))").arg(fillCol));
        const int surfFill = add(QStringLiteral("SURFACE_STYLE_FILL_AREA(#%1)").arg(fillStyle));
        const int sideStyle = add(QStringLiteral("SURFACE_SIDE_STYLE('',(#%1))").arg(surfFill));
        const int surfUsage = add(QStringLiteral("SURFACE_STYLE_USAGE(.BOTH.,#%1)").arg(sideStyle));
        const int psa = add(QStringLiteral("PRESENTATION_STYLE_ASSIGNMENT((#%1))").arg(surfUsage));
        for (int b : std::as_const(bodies)) styledItems.append(add(QStringLiteral("STYLED_ITEM('',(#%1),#%2)").arg(psa).arg(b)));

        const int shapeRep = add(QStringLiteral("%1('%2',(%3,#%4),#%5)")
                                     .arg(faceted ? QStringLiteral("FACETED_BREP_SHAPE_REPRESENTATION") : QStringLiteral("SHAPE_REPRESENTATION"), pName, refs(bodies)).arg(worldAxis).arg(geomCtx));
        add(QStringLiteral("SHAPE_DEFINITION_REPRESENTATION(#%1,#%2)").arg(pds).arg(shapeRep));

        if (!pm.material.isEmpty()) {
            const auto property = [&](const char *name, const QString &item) {
                const int rep = add(QStringLiteral("REPRESENTATION('%1',(#%2),#%3)").arg(QLatin1String(name)).arg(add(item)).arg(geomCtx));
                const int def = add(QStringLiteral("PROPERTY_DEFINITION('material property','%1',#%2)").arg(QLatin1String(name)).arg(pd));
                add(QStringLiteral("PROPERTY_DEFINITION_REPRESENTATION(#%1,#%2)").arg(def).arg(rep));
            };
            property("material name", QStringLiteral("DESCRIPTIVE_REPRESENTATION_ITEM('%1','')").arg(pMat));
            property("density", QStringLiteral("MEASURE_REPRESENTATION_ITEM('density measure',POSITIVE_RATIO_MEASURE(%1),#%2)").arg(AiSolidMesh::part21Real(pm.densityKgM3 / 1000.0)).arg(uDensity));
        }
        childProdDefs.append(pd);
        childShapeReps.append(shapeRep);
        childNames.append(pName);
    }
    add(QStringLiteral("MECHANICAL_DESIGN_GEOMETRIC_PRESENTATION_REPRESENTATION('',(%1),#%2)").arg(refs(styledItems)).arg(geomCtx));

    if (model.parts.size() > 1) {
        const QString asmName = text(model.modelName.isEmpty() ? QStringLiteral("Assembly") : model.modelName);
        const int asmProd = add(QStringLiteral("PRODUCT('ASM_ROOT','%1','Assembly',(#%2))").arg(asmName).arg(prodCtx));
        products.prepend(asmProd);
        const int asmPdf = add(QStringLiteral("PRODUCT_DEFINITION_FORMATION('','',#%1)").arg(asmProd));
        const int asmPd = add(QStringLiteral("PRODUCT_DEFINITION('design','',#%1,#%2)").arg(asmPdf).arg(prodDefCtx));
        const int asmPds = add(QStringLiteral("PRODUCT_DEFINITION_SHAPE('','',#%1)").arg(asmPd));
        const int asmRep = add(QStringLiteral("SHAPE_REPRESENTATION('%1',(#%2),#%3)").arg(asmName).arg(worldAxis).arg(geomCtx));
        add(QStringLiteral("SHAPE_DEFINITION_REPRESENTATION(#%1,#%2)").arg(asmPds).arg(asmRep));

        // Parts are written in assembly coordinates, so every placement is the identity.
        const int place = add(QStringLiteral("ITEM_DEFINED_TRANSFORMATION('','',#%1,#%1)").arg(worldAxis));
        for (int i = 0; i < childProdDefs.size(); ++i) {
            const int nauo = add(QStringLiteral("NEXT_ASSEMBLY_USAGE_OCCURRENCE('NAUO_%1','%2','',#%3,#%4,$)").arg(i + 1).arg(childNames.at(i)).arg(asmPd).arg(childProdDefs.at(i)));
            const int nauoPds = add(QStringLiteral("PRODUCT_DEFINITION_SHAPE('','',#%1)").arg(nauo));
            const int repRel = add(QStringLiteral("(REPRESENTATION_RELATIONSHIP('','',#%1,#%2)REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION(#%3)SHAPE_REPRESENTATION_RELATIONSHIP())")
                                       .arg(childShapeReps.at(i)).arg(asmRep).arg(place));
            add(QStringLiteral("CONTEXT_DEPENDENT_SHAPE_REPRESENTATION(#%1,#%2)").arg(repRel).arg(nauoPds));
        }
    }
    add(QStringLiteral("PRODUCT_RELATED_PRODUCT_CATEGORY('part',$,(%1))").arg(refs(products)));

    const QString isoTimestamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd'T'HH:mm:ss"));
    QString content;
    content += QStringLiteral("ISO-10303-21;\nHEADER;\n");
    content += QStringLiteral("FILE_DESCRIPTION(('STEP AP214 Faceted B-Rep Assembly','AiStepExchange Pure C++20'),'2;1');\n");
    content += QStringLiteral("FILE_NAME('%1','%2',('EngiCore'),('EngiCore'),'AiStepExchange','AiParametric3dEngine','');\n").arg(text(fi.fileName()), isoTimestamp);
    content += QStringLiteral("FILE_SCHEMA(('AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }'));\n");
    content += QStringLiteral("ENDSEC;\nDATA;\n");
    content += lines.join(QLatin1Char('\n'));
    content += QStringLiteral("\nENDSEC;\nEND-ISO-10303-21;\n");

    QSaveFile sf(fi.absoluteFilePath());
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Failed to open STEP output file for writing: %1").arg(fi.absoluteFilePath());
        return false;
    }
    sf.write(content.toUtf8());
    if (!sf.commit()) {
        if (errOut) *errOut = QStringLiteral("Failed to commit STEP output file: %1").arg(fi.absoluteFilePath());
        return false;
    }
    return true;
}

bool AiStepExchange::importStep(const QString &inputStepPath,
                                AiParametric3dModel &outModel,
                                AiStepInspectSummary *summaryOut,
                                QString *errOut)
{
    outModel = AiParametric3dModel{};
    AiStepInspectSummary summary;

    QFile f(inputStepPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Failed to open STEP file: %1").arg(inputStepPath);
        return false;
    }
    const QString raw = QString::fromUtf8(f.readAll());
    f.close();

    const QString cleaned = stripStepComments(raw);
    if (!cleaned.contains(QLatin1String("ISO-10303-21"), Qt::CaseInsensitive)) {
        if (errOut) *errOut = QStringLiteral("Input file is not a valid ISO-10303-21 STEP file.");
        return false;
    }

    const int headerIdx = cleaned.indexOf(QLatin1String("HEADER;"), 0, Qt::CaseInsensitive);
    const int dataIdx = cleaned.indexOf(QLatin1String("DATA;"), 0, Qt::CaseInsensitive);
    if (dataIdx < 0) {
        if (errOut) *errOut = QStringLiteral("STEP file missing DATA section.");
        return false;
    }

    // 1. Parse HEADER section
    if (headerIdx >= 0 && headerIdx < dataIdx) {
        const QString hdrSec = cleaned.mid(headerIdx + 7, dataIdx - (headerIdx + 7));
        for (const QString &st : splitPart21Statements(hdrSec)) {
            const int lp = st.indexOf(QLatin1Char('('));
            if (lp <= 0) continue;
            const QString key = st.left(lp).trimmed().toUpper();
            const QString inner = unwrapParens(st.mid(lp));
            if (key == QLatin1String("FILE_SCHEMA")) {
                const QStringList arr = splitStepArgs(unwrapParens(inner));
                if (!arr.isEmpty()) summary.schema = parseStepStrArg(arr.first());
            } else if (key == QLatin1String("FILE_DESCRIPTION")) {
                const QStringList args = splitStepArgs(inner);
                if (!args.isEmpty()) {
                    const QStringList desc = splitStepArgs(unwrapParens(args.first()));
                    if (!desc.isEmpty()) summary.description = parseStepStrArg(desc.first());
                }
            }
        }
    }

    // 2. Parse DATA section entity table
    const int endDataIdx = cleaned.indexOf(QLatin1String("ENDSEC;"), dataIdx + 5, Qt::CaseInsensitive);
    const QString dataSec = (endDataIdx > dataIdx)
        ? cleaned.mid(dataIdx + 5, endDataIdx - (dataIdx + 5))
        : cleaned.mid(dataIdx + 5);

    QHash<int, StepEntity> entities;
    QList<int> entityOrder;
    const QStringList dataStmts = splitPart21Statements(dataSec);
    entities.reserve(dataStmts.size());
    entityOrder.reserve(dataStmts.size());

    for (const QString &st : dataStmts) {
        if (!st.startsWith(QLatin1Char('#'))) continue;
        const int eq = st.indexOf(QLatin1Char('='));
        if (eq <= 1) continue;
        bool okId = false;
        const int id = st.mid(1, eq - 1).trimmed().toInt(&okId);
        if (!okId || id <= 0) continue;

        const QString rhs = st.mid(eq + 1).trimmed();
        StepEntity ent;
        ent.id = id;
        if (rhs.startsWith(QLatin1Char('('))) {
            // Complex entity instance, e.g. (LENGTH_UNIT()NAMED_UNIT(*)SI_UNIT(.MILLI.,.METRE.))
            ent.type = QStringLiteral("__COMPLEX__");
            ent.argsRaw = unwrapParens(rhs);
        } else {
            const int lp = rhs.indexOf(QLatin1Char('('));
            if (lp <= 0) continue;
            ent.type = rhs.left(lp).trimmed().toUpper();
            ent.argsRaw = unwrapParens(rhs.mid(lp));
        }
        entities.insert(id, ent);
        entityOrder.append(id);
    }
    summary.totalEntities = entities.size();

    // 3. Detect SI length unit scale to millimeters
    for (int id : entityOrder) {
        const StepEntity &e = entities.value(id);
        const QString rawCheck = (e.type == QLatin1String("__COMPLEX__")) ? e.argsRaw.toUpper() : (e.type + QLatin1Char('(') + e.argsRaw + QLatin1Char(')')).toUpper();
        if (rawCheck.contains(QLatin1String("LENGTH_UNIT")) && rawCheck.contains(QLatin1String("SI_UNIT"))) {
            if (rawCheck.contains(QLatin1String(".MILLI."))) {
                summary.unitName = QStringLiteral("MILLIMETRE");
                summary.unitScaleToMm = 1.0;
            } else if (rawCheck.contains(QLatin1String(".CENTI."))) {
                summary.unitName = QStringLiteral("CENTIMETRE");
                summary.unitScaleToMm = 10.0;
            } else if (rawCheck.contains(QLatin1String(".MICRO."))) {
                summary.unitName = QStringLiteral("MICROMETRE");
                summary.unitScaleToMm = 0.001;
            } else if (rawCheck.contains(QLatin1String(".METRE."))) {
                summary.unitName = QStringLiteral("METRE");
                summary.unitScaleToMm = 1000.0;
            }
            break;
        } else if (rawCheck.contains(QLatin1String("CONVERSION_BASED_UNIT")) && rawCheck.contains(QLatin1String("INCH"))) {
            summary.unitName = QStringLiteral("INCH");
            summary.unitScaleToMm = 25.4;
            break;
        }
    }
    const double uScale = summary.unitScaleToMm;

    // 4. Parse geometric primitives: CARTESIAN_POINT, DIRECTION, AXIS2_PLACEMENT_3D, VERTEX_POINT, EDGE_CURVE, ORIENTED_EDGE
    QHash<int, Vec3> points;
    QHash<int, Vec3> directions;
    QHash<int, int> vertexToPoint;
    QHash<int, QPair<int, int>> edgeCurveVerts;
    QHash<int, QPair<int, bool>> orientedEdges; // edge_curve_id, orientation
    QHash<int, QString> colourRgbHex;
    QHash<int, QString> itemColorHex;

    for (int id : entityOrder) {
        const StepEntity &e = entities.value(id);
        if (e.type == QLatin1String("CARTESIAN_POINT")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            Vec3 pt;
            if (args.size() >= 2 && parseStepVec3(args.at(1), pt)) {
                points.insert(id, Vec3{pt.x * uScale, pt.y * uScale, pt.z * uScale});
            }
        } else if (e.type == QLatin1String("DIRECTION")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            Vec3 d;
            if (args.size() >= 2 && parseStepVec3(args.at(1), d)) {
                directions.insert(id, norm3(d, {0, 0, 1}));
            }
        } else if (e.type == QLatin1String("VERTEX_POINT")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 2) {
                const int pid = parseStepRef(args.at(1));
                if (pid > 0) vertexToPoint.insert(id, pid);
            }
        } else if (e.type == QLatin1String("EDGE_CURVE")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 3) {
                edgeCurveVerts.insert(id, qMakePair(parseStepRef(args.at(1)), parseStepRef(args.at(2))));
            }
        } else if (e.type == QLatin1String("ORIENTED_EDGE")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 5) {
                const int ec = parseStepRef(args.at(3));
                const bool orient = !args.at(4).trimmed().contains(QLatin1String(".F."), Qt::CaseInsensitive);
                orientedEdges.insert(id, qMakePair(ec, orient));
            }
        } else if (e.type == QLatin1String("COLOUR_RGB")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 4) {
                const double r = std::clamp(args.at(1).toDouble(), 0.0, 1.0);
                const double g = std::clamp(args.at(2).toDouble(), 0.0, 1.0);
                const double b = std::clamp(args.at(3).toDouble(), 0.0, 1.0);
                QColor c;
                c.setRgbF(static_cast<float>(r), static_cast<float>(g), static_cast<float>(b));
                colourRgbHex.insert(id, c.name().toUpper());
            }
        }
    }

    // Resolve STYLED_ITEM -> COLOUR_RGB recursively (up to depth 6)
    auto resolveColorFromStyle = [&](int startId) -> QString {
        QList<int> queue{startId};
        QSet<int> visited;
        for (int step = 0; step < 32 && !queue.isEmpty(); ++step) {
            const int cur = queue.takeFirst();
            if (visited.contains(cur)) continue;
            visited.insert(cur);
            if (colourRgbHex.contains(cur)) return colourRgbHex.value(cur);
            if (!entities.contains(cur)) continue;
            const StepEntity &se = entities.value(cur);
            const QRegularExpression refRx(QStringLiteral("#(\\d+)"));
            auto it = refRx.globalMatch(se.argsRaw);
            while (it.hasNext()) {
                const int rid = it.next().captured(1).toInt();
                if (rid > 0 && !visited.contains(rid)) queue.append(rid);
            }
        }
        return QString();
    };
    for (int id : entityOrder) {
        const StepEntity &e = entities.value(id);
        if (e.type == QLatin1String("STYLED_ITEM") || e.type == QLatin1String("OVER_RIDING_STYLED_ITEM")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 3) {
                const QList<int> styles = parseStepRefList(args.at(1));
                const int targetItem = parseStepRef(args.at(2));
                if (targetItem > 0 && !styles.isEmpty()) {
                    const QString hex = resolveColorFromStyle(styles.first());
                    if (!hex.isEmpty()) itemColorHex.insert(targetItem, hex);
                }
            }
        }
    }

    auto resolveAxisPlacement = [&](int axId) -> Transform3D {
        Transform3D xf;
        if (!entities.contains(axId)) return xf;
        const StepEntity &e = entities.value(axId);
        if (e.type != QLatin1String("AXIS2_PLACEMENT_3D")) return xf;
        const QStringList args = splitStepArgs(e.argsRaw);
        if (args.size() >= 2) {
            const int pid = parseStepRef(args.at(1));
            if (points.contains(pid)) xf.t = points.value(pid);
        }
        Vec3 zDir{0, 0, 1};
        Vec3 xRef{1, 0, 0};
        if (args.size() >= 3) {
            const int zid = parseStepRef(args.at(2));
            if (directions.contains(zid)) zDir = directions.value(zid);
        }
        if (args.size() >= 4) {
            const int xid = parseStepRef(args.at(3));
            if (directions.contains(xid)) xRef = directions.value(xid);
        }
        const Vec3 yDir = norm3(cross3(zDir, xRef), {0, 1, 0});
        const Vec3 xDir = norm3(cross3(yDir, zDir), {1, 0, 0});
        xf.r[0][0] = xDir.x; xf.r[0][1] = yDir.x; xf.r[0][2] = zDir.x;
        xf.r[1][0] = xDir.y; xf.r[1][1] = yDir.y; xf.r[1][2] = zDir.y;
        xf.r[2][0] = xDir.z; xf.r[2][1] = yDir.z; xf.r[2][2] = zDir.z;
        return xf;
    };

    // 5. Parse product & shape representation hierarchy
    struct ProdMeta { QString name; QString desc; };
    QHash<int, ProdMeta> products;
    QHash<int, int> pdfToProd;
    QHash<int, int> pdToPdf;
    QHash<int, int> pdsToDef; // PRODUCT_DEFINITION_SHAPE -> PRODUCT_DEFINITION or NAUO
    QHash<int, QList<int>> pdToShapeReps;
    QHash<int, QList<int>> shapeRepItems;
    QHash<int, QString> shapeRepNames;
    QList<QPair<int, int>> nauoLinks; // parentPd -> childPd

    for (int id : entityOrder) {
        const StepEntity &e = entities.value(id);
        if (e.type == QLatin1String("PRODUCT")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            QString nm = args.size() >= 2 ? parseStepStrArg(args.at(1)) : QString();
            if (nm.isEmpty() && !args.isEmpty()) nm = parseStepStrArg(args.at(0));
            const QString ds = args.size() >= 3 ? parseStepStrArg(args.at(2)) : QString();
            products.insert(id, ProdMeta{nm, ds});
        } else if (e.type == QLatin1String("PRODUCT_DEFINITION_FORMATION") ||
                   e.type == QLatin1String("PRODUCT_DEFINITION_FORMATION_WITH_SPECIFIED_SOURCE")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 3) pdfToProd.insert(id, parseStepRef(args.at(2)));
        } else if (e.type == QLatin1String("PRODUCT_DEFINITION")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 3) pdToPdf.insert(id, parseStepRef(args.at(2)));
        } else if (e.type == QLatin1String("PRODUCT_DEFINITION_SHAPE")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 3) pdsToDef.insert(id, parseStepRef(args.at(2)));
        } else if (e.type == QLatin1String("SHAPE_REPRESENTATION") ||
                   e.type == QLatin1String("ADVANCED_BREP_SHAPE_REPRESENTATION") ||
                   e.type == QLatin1String("FACETED_BREP_SHAPE_REPRESENTATION") ||
                   e.type == QLatin1String("MANIFOLD_SURFACE_SHAPE_REPRESENTATION")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 2) {
                shapeRepNames.insert(id, parseStepStrArg(args.at(0)));
                shapeRepItems.insert(id, parseStepRefList(args.at(1)));
            }
        } else if (e.type == QLatin1String("NEXT_ASSEMBLY_USAGE_OCCURRENCE")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 5) {
                nauoLinks.append(qMakePair(parseStepRef(args.at(3)), parseStepRef(args.at(4))));
                summary.assemblyRelationsCount++;
            }
        }
    }

    for (int id : entityOrder) {
        const StepEntity &e = entities.value(id);
        if (e.type == QLatin1String("SHAPE_DEFINITION_REPRESENTATION")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 2) {
                const int pds = parseStepRef(args.at(0));
                const int rep = parseStepRef(args.at(1));
                const int def = pdsToDef.value(pds, 0);
                if (def > 0 && rep > 0) pdToShapeReps[def].append(rep);
            }
        } else if (e.type == QLatin1String("SHAPE_REPRESENTATION_RELATIONSHIP")) {
            const QStringList args = splitStepArgs(e.argsRaw);
            if (args.size() >= 4) {
                const int r1 = parseStepRef(args.at(2));
                const int r2 = parseStepRef(args.at(3));
                if (r1 > 0 && r2 > 0) {
                    // Propagate geometry items from r2 into r1 if r1 has no breps directly
                    shapeRepItems[r1].append(shapeRepItems.value(r2));
                }
            }
        }
    }

    // 6. Helper to extract triangles from a FACE / ADVANCED_FACE / FACE_SURFACE -> loop -> points
    auto extractLoopPoints = [&](int loopId) -> QList<Vec3> {
        QList<Vec3> pts;
        if (!entities.contains(loopId)) return pts;
        const StepEntity &le = entities.value(loopId);
        const QStringList args = splitStepArgs(le.argsRaw);
        if (le.type == QLatin1String("POLY_LOOP") && args.size() >= 2) {
            for (int pid : parseStepRefList(args.at(1))) {
                if (points.contains(pid)) pts.append(points.value(pid));
            }
        } else if (le.type == QLatin1String("EDGE_LOOP") && args.size() >= 2) {
            for (int oeId : parseStepRefList(args.at(1))) {
                if (!orientedEdges.contains(oeId)) continue;
                const auto oe = orientedEdges.value(oeId);
                if (!edgeCurveVerts.contains(oe.first)) continue;
                const auto ec = edgeCurveVerts.value(oe.first);
                const int vStart = oe.second ? ec.first : ec.second;
                const int pStart = vertexToPoint.value(vStart, 0);
                if (points.contains(pStart)) pts.append(points.value(pStart));
            }
        }
        return pts;
    };

    auto appendShellToMesh = [&](int shellId, const Transform3D &xf, AiParametric3dPartMesh &pm, int &faceCountAcc) {
        if (!entities.contains(shellId)) return;
        const StepEntity &se = entities.value(shellId);
        const QStringList sArgs = splitStepArgs(se.argsRaw);
        if (sArgs.size() < 2) return;
        const QList<int> faceIds = parseStepRefList(sArgs.at(1));
        QHash<QString, int> vertLookup;

        auto getOrAddVert = [&](const Vec3 &rawPt) -> int {
            const Vec3 tp = xf.apply(rawPt);
            const QString key = QStringLiteral("%1|%2|%3")
                                    .arg(qRound64(tp.x * 1e4))
                                    .arg(qRound64(tp.y * 1e4))
                                    .arg(qRound64(tp.z * 1e4));
            auto it = vertLookup.constFind(key);
            if (it != vertLookup.constEnd()) return it.value();
            const int idx = pm.vertices.size();
            pm.vertices.append(tp);
            vertLookup.insert(key, idx);
            return idx;
        };

        for (int fid : faceIds) {
            if (!entities.contains(fid)) continue;
            const StepEntity &fe = entities.value(fid);
            if (fe.type != QLatin1String("FACE") &&
                fe.type != QLatin1String("ADVANCED_FACE") &&
                fe.type != QLatin1String("FACE_SURFACE")) {
                continue;
            }
            faceCountAcc++;
            const QStringList fArgs = splitStepArgs(fe.argsRaw);
            if (fArgs.size() < 2) continue;
            const QList<int> boundIds = parseStepRefList(fArgs.at(1));
            const bool faceSameSense = (fArgs.size() < 4) ||
                                       !fArgs.at(3).trimmed().contains(QLatin1String(".F."), Qt::CaseInsensitive);

            // Pick outer bound (prefer FACE_OUTER_BOUND, fallback to first FACE_BOUND)
            int chosenBound = 0;
            for (int bid : boundIds) {
                if (entities.contains(bid) && entities.value(bid).type == QLatin1String("FACE_OUTER_BOUND")) {
                    chosenBound = bid;
                    break;
                }
            }
            if (chosenBound == 0 && !boundIds.isEmpty()) chosenBound = boundIds.first();
            if (chosenBound == 0 || !entities.contains(chosenBound)) continue;

            const StepEntity &be = entities.value(chosenBound);
            const QStringList bArgs = splitStepArgs(be.argsRaw);
            if (bArgs.size() < 2) continue;
            const int loopId = parseStepRef(bArgs.at(1));
            const bool boundSense = (bArgs.size() < 3) ||
                                    !bArgs.at(2).trimmed().contains(QLatin1String(".F."), Qt::CaseInsensitive);

            QList<Vec3> loopPts = extractLoopPoints(loopId);
            if (loopPts.size() < 3) continue;
            if (faceSameSense != boundSense) {
                std::reverse(loopPts.begin(), loopPts.end());
            }

            const int i0 = getOrAddVert(loopPts.at(0));
            for (int k = 1; k + 1 < loopPts.size(); ++k) {
                const int i1 = getOrAddVert(loopPts.at(k));
                const int i2 = getOrAddVert(loopPts.at(k + 1));
                if (i0 != i1 && i1 != i2 && i2 != i0) {
                    pm.triangles.append({i0, i1, i2});
                }
            }
        }
    };

    // 7. Collect solids/shells grouped by PRODUCT_DEFINITION (or standalone FACETED_BREP/MANIFOLD_SOLID_BREP fallback)
    QSet<int> consumedBreps;
    auto collectBrepsFromRep = [&](int repId) -> QList<int> {
        QList<int> breps;
        for (int itemId : shapeRepItems.value(repId)) {
            if (!entities.contains(itemId)) continue;
            const QString &t = entities.value(itemId).type;
            if (t == QLatin1String("FACETED_BREP") ||
                t == QLatin1String("MANIFOLD_SOLID_BREP") ||
                t == QLatin1String("SHELL_BASED_SURFACE_MODEL") ||
                t == QLatin1String("CLOSED_SHELL") ||
                t == QLatin1String("OPEN_SHELL")) {
                breps.append(itemId);
            }
        }
        return breps;
    };

    auto appendBrepOrShell = [&](int itemId, const Transform3D &xf, AiParametric3dPartMesh &pm, int &faceCountAcc) {
        if (!entities.contains(itemId)) return;
        const StepEntity &ie = entities.value(itemId);
        const QStringList iArgs = splitStepArgs(ie.argsRaw);
        if (itemColorHex.contains(itemId) && pm.colorHex.isEmpty()) {
            pm.colorHex = itemColorHex.value(itemId);
        }
        if (ie.type == QLatin1String("FACETED_BREP") || ie.type == QLatin1String("MANIFOLD_SOLID_BREP")) {
            summary.solidsCount++;
            if (iArgs.size() >= 2) {
                const int shId = parseStepRef(iArgs.at(1));
                if (shId > 0) {
                    summary.shellsCount++;
                    appendShellToMesh(shId, xf, pm, faceCountAcc);
                }
            }
        } else if (ie.type == QLatin1String("SHELL_BASED_SURFACE_MODEL")) {
            if (iArgs.size() >= 2) {
                for (int shId : parseStepRefList(iArgs.at(1))) {
                    summary.shellsCount++;
                    appendShellToMesh(shId, xf, pm, faceCountAcc);
                }
            }
        } else if (ie.type == QLatin1String("CLOSED_SHELL") || ie.type == QLatin1String("OPEN_SHELL")) {
            summary.shellsCount++;
            appendShellToMesh(itemId, xf, pm, faceCountAcc);
        }
    };

    // Determine root assembly model name if present
    QSet<int> childPds;
    for (const auto &lk : nauoLinks) childPds.insert(lk.second);

    for (int pdId : pdToPdf.keys()) {
        const int prodId = pdfToProd.value(pdToPdf.value(pdId, 0), 0);
        const ProdMeta meta = products.value(prodId);
        const QList<int> reps = pdToShapeReps.value(pdId);
        QList<int> breps;
        for (int r : reps) breps.append(collectBrepsFromRep(r));

        if (breps.isEmpty()) {
            // Root assembly container node
            if (!childPds.contains(pdId) && !meta.name.isEmpty() && outModel.modelName.isEmpty()) {
                outModel.modelName = meta.name;
            }
            continue;
        }

        AiParametric3dPartMesh pm;
        pm.name = meta.name.isEmpty() ? QStringLiteral("STEP_Part_%1").arg(outModel.parts.size() + 1) : meta.name;
        pm.materialSpec = AiMaterialCatalog::resolveFromJson(QJsonObject{}, meta.desc.isEmpty() ? QStringLiteral("Ст3") : meta.desc);
        pm.material = pm.materialSpec.displayName;
        pm.densityKgM3 = pm.materialSpec.densityKgM3;
        pm.ifcClass = QStringLiteral("IFCBUILDINGELEMENTPROXY");

        int faces = 0;
        Transform3D xf;
        for (int bId : breps) {
            consumedBreps.insert(bId);
            appendBrepOrShell(bId, xf, pm, faces);
        }
        summary.facesCount += faces;
        if (pm.colorHex.isEmpty()) pm.colorHex = pm.materialSpec.defaultColorHex;
        if (!pm.triangles.isEmpty()) {
            AiParametric3dEngine::recomputePartMassProperties(pm);
            pm.isManifold = AiParametric3dEngine::isWatertightManifold(pm);
            outModel.parts.append(pm);
        }
    }

    // Fallback: any FACETED_BREP / MANIFOLD_SOLID_BREP / CLOSED_SHELL not linked via PRODUCT_DEFINITION
    for (int id : entityOrder) {
        if (consumedBreps.contains(id)) continue;
        const StepEntity &e = entities.value(id);
        if (e.type != QLatin1String("FACETED_BREP") &&
            e.type != QLatin1String("MANIFOLD_SOLID_BREP")) {
            continue;
        }
        const QStringList args = splitStepArgs(e.argsRaw);
        const QString bName = !args.isEmpty() ? parseStepStrArg(args.at(0)) : QString();
        AiParametric3dPartMesh pm;
        pm.name = bName.isEmpty() ? QStringLiteral("STEP_Solid_%1").arg(outModel.parts.size() + 1) : bName;
        pm.materialSpec = AiMaterialCatalog::resolveFromJson(QJsonObject{}, QStringLiteral("Ст3"));
        pm.material = pm.materialSpec.displayName;
        pm.densityKgM3 = pm.materialSpec.densityKgM3;
        pm.ifcClass = QStringLiteral("IFCBUILDINGELEMENTPROXY");
        int faces = 0;
        appendBrepOrShell(id, Transform3D{}, pm, faces);
        summary.facesCount += faces;
        if (pm.colorHex.isEmpty()) pm.colorHex = pm.materialSpec.defaultColorHex;
        if (!pm.triangles.isEmpty()) {
            AiParametric3dEngine::recomputePartMassProperties(pm);
            pm.isManifold = AiParametric3dEngine::isWatertightManifold(pm);
            outModel.parts.append(pm);
        }
    }

    // Preserve product metadata even for STEP files with analytical surfaces without tessellated loops
    if (outModel.modelName.isEmpty()) {
        outModel.modelName = QFileInfo(inputStepPath).completeBaseName();
    }
    if (outModel.parts.isEmpty() && !products.isEmpty()) {
        summary.warnings.append(QStringLiteral("STEP file contains product definitions but no tessellated POLY_LOOP/EDGE_LOOP faces."));
    }

    if (!outModel.parts.isEmpty()) {
        AiParametric3dEngine::recomputeModelMassProperties(outModel);
    }
    summary.partsCount = outModel.parts.isEmpty() ? products.size() : outModel.parts.size();

    if (summaryOut) *summaryOut = summary;
    return true;
}

bool AiStepExchange::inspectStepFile(const QString &inputStepPath,
                                     QJsonObject &outJson,
                                     QString *errOut)
{
    AiParametric3dModel model;
    AiStepInspectSummary summary;
    if (!importStep(inputStepPath, model, &summary, errOut)) {
        return false;
    }

    auto r3 = [](double v) { return std::round(v * 1000.0) * 0.001; };
    auto r2 = [](double v) { return std::round(v * 100.0) * 0.01; };

    QJsonArray partsArr;
    for (const AiParametric3dPartMesh &p : model.parts) {
        partsArr.append(QJsonObject{
            {QStringLiteral("name"), p.name},
            {QStringLiteral("material"), p.material},
            {QStringLiteral("color"), p.colorHex},
            {QStringLiteral("solids"), 1},
            {QStringLiteral("vertices_count"), p.vertices.size()},
            {QStringLiteral("triangles_count"), p.triangles.size()},
            {QStringLiteral("volume_mm3"), r2(p.volumeMm3)},
            {QStringLiteral("surface_area_mm2"), r2(p.surfaceAreaMm2)},
            {QStringLiteral("mass_kg"), std::round(p.massKg * 10000.0) * 0.0001},
            {QStringLiteral("is_manifold"), p.isManifold},
            {QStringLiteral("bbox_min_mm"), QJsonArray{r3(p.bboxMin[0]), r3(p.bboxMin[1]), r3(p.bboxMin[2])}},
            {QStringLiteral("bbox_max_mm"), QJsonArray{r3(p.bboxMax[0]), r3(p.bboxMax[1]), r3(p.bboxMax[2])}}
        });
    }

    outJson = QJsonObject{
        {QStringLiteral("engine"), QStringLiteral("AiStepExchange (Pure C++20 ISO-10303-21)")},
        {QStringLiteral("native_step_engine"), true},
        {QStringLiteral("model_name"), model.modelName},
        {QStringLiteral("schema"), summary.schema.isEmpty() ? QStringLiteral("STEP_AP214") : summary.schema},
        {QStringLiteral("description"), summary.description},
        {QStringLiteral("unit"), summary.unitName},
        {QStringLiteral("unit_scale_to_mm"), summary.unitScaleToMm},
        {QStringLiteral("total_step_entities"), summary.totalEntities},
        {QStringLiteral("solids_count"), summary.solidsCount},
        {QStringLiteral("shells_count"), summary.shellsCount},
        {QStringLiteral("faces_count"), summary.facesCount},
        {QStringLiteral("parts_count"), summary.partsCount},
        {QStringLiteral("assembly_relations_count"), summary.assemblyRelationsCount},
        {QStringLiteral("volume_mm3"), r2(model.totalVolumeMm3)},
        {QStringLiteral("surface_area_mm2"), r2(model.totalAreaMm2)},
        {QStringLiteral("bbox_mm"), QJsonObject{
            {QStringLiteral("min"), QJsonArray{r3(model.bboxMin[0]), r3(model.bboxMin[1]), r3(model.bboxMin[2])}},
            {QStringLiteral("max"), QJsonArray{r3(model.bboxMax[0]), r3(model.bboxMax[1]), r3(model.bboxMax[2])}},
            {QStringLiteral("size"), QJsonArray{
                r3(model.bboxMax[0] - model.bboxMin[0]),
                r3(model.bboxMax[1] - model.bboxMin[1]),
                r3(model.bboxMax[2] - model.bboxMin[2])}}
        }},
        {QStringLiteral("mass_properties"), model.massPropertiesJson()},
        {QStringLiteral("parts"), partsArr}
    };
    if (!summary.warnings.isEmpty()) {
        outJson.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(summary.warnings));
    }
    return true;
}
