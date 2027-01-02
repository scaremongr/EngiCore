#include "engineering/AiStepExchange.h"
#include "../AiFileBoundaryPolicy.h"

#include "AiToolCancellation.h"
#include "engineering/AiCalcInputReader.h"
#include "engineering/AiComponentLibraryRegistry.h"
#include "engineering/AiSolidMeshKernel.h"
#include "twin/AiBuildingIr.h"

#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QSaveFile>

#include <algorithm>
#include <cmath>

namespace {

using Vec3 = AiParametric3dVec3;

QColor parseColorHex(const QString &hex)
{
    QColor c(hex.trimmed());
    if (!c.isValid()) c = QColor(140, 155, 174);
    return c;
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
    if (!AiFileBoundaryPolicy::commitChecked(sf)) {
        if (errOut) *errOut = QStringLiteral("Failed to commit STEP output file: %1").arg(fi.absoluteFilePath());
        return false;
    }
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

    outJson = summaryJson(model, summary);
    return true;
}

QJsonObject AiStepExchange::summaryJson(const AiParametric3dModel &model, const AiStepInspectSummary &summary)
{
    auto r3 = [](double v) { return std::round(v * 1000.0) * 0.001; };
    auto r2 = [](double v) { return AiCalcInput::roundKeepingSignificance(v, 2); };

    QJsonArray partsArr;
    for (const AiParametric3dPartMesh &p : model.parts) {
        partsArr.append(QJsonObject{
            {QStringLiteral("name"), p.name},
            {QStringLiteral("material"), p.material},
            {QStringLiteral("color"), p.colorHex},
            {QStringLiteral("solids"), p.isClosed ? p.solidCount : 0},
            {QStringLiteral("volume_known"), p.isClosed},
            {QStringLiteral("faceting_tolerance_mm"), AiCalcInput::roundKeepingSignificance(p.facetingToleranceMm, 3)},
            {QStringLiteral("volume_tolerance_mm3"), r2(p.volumeToleranceMm3)},
            {QStringLiteral("vertices_count"), p.vertices.size()},
            {QStringLiteral("triangles_count"), p.triangles.size()},
            {QStringLiteral("volume_mm3"), r2(p.volumeMm3)},
            {QStringLiteral("surface_area_mm2"), r2(p.surfaceAreaMm2)},
            {QStringLiteral("mass_kg"), AiCalcInput::roundKeepingSignificance(p.massKg, 4)},
            {QStringLiteral("is_manifold"), p.isManifold},
            {QStringLiteral("bbox_min_mm"), QJsonArray{r3(p.bboxMin[0]), r3(p.bboxMin[1]), r3(p.bboxMin[2])}},
            {QStringLiteral("bbox_max_mm"), QJsonArray{r3(p.bboxMax[0]), r3(p.bboxMax[1]), r3(p.bboxMax[2])}}
        });
    }

    double volumeTolerance = 0.0;
    bool volumeKnown = !model.parts.isEmpty();
    for (const AiParametric3dPartMesh &p : model.parts) {
        volumeTolerance += p.volumeToleranceMm3;
        volumeKnown = volumeKnown && p.isClosed;
    }

    QJsonObject outJson{
        {QStringLiteral("complete"), summary.complete},
        {QStringLiteral("volume_known"), volumeKnown},
        {QStringLiteral("skipped_faces_count"), summary.skippedFaces},
        {QStringLiteral("faceting_tolerance_mm"), AiCalcInput::roundKeepingSignificance(summary.facetingToleranceMm, 3)},
        {QStringLiteral("volume_tolerance_mm3"), r2(volumeTolerance)},
        {QStringLiteral("volume_tolerance_percent"), model.totalVolumeMm3 > 0.0 ? AiCalcInput::roundKeepingSignificance(100.0 * volumeTolerance / model.totalVolumeMm3, 3) : 0.0},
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
    return outJson;
}

namespace {

constexpr double kStepPi = 3.14159265358979323846;

AiParametric3dVec3 vSub(const AiParametric3dVec3 &a, const AiParametric3dVec3 &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
AiParametric3dVec3 vAdd(const AiParametric3dVec3 &a, const AiParametric3dVec3 &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
AiParametric3dVec3 vScale(const AiParametric3dVec3 &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double vLen(const AiParametric3dVec3 &a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
AiParametric3dVec3 vNorm(const AiParametric3dVec3 &a)
{
    const double l = vLen(a);
    return l > 1e-9 ? AiParametric3dVec3{a.x / l, a.y / l, a.z / l} : AiParametric3dVec3{0.0, 0.0, 1.0};
}
AiParametric3dVec3 vCross(const AiParametric3dVec3 &a, const AiParametric3dVec3 &b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
void orthoFrame(const AiParametric3dVec3 &zAxis, AiParametric3dVec3 &uOut, AiParametric3dVec3 &vOut)
{
    const AiParametric3dVec3 ref = std::abs(zAxis.z) < 0.9 ? AiParametric3dVec3{0.0, 0.0, 1.0} : AiParametric3dVec3{1.0, 0.0, 0.0};
    uOut = vNorm(vCross(ref, zAxis));
    vOut = vNorm(vCross(zAxis, uOut));
}

void appendBoxMesh(AiParametric3dPartMesh &pm, double x0, double y0, double z0, double x1, double y1, double z1)
{
    const int base = pm.vertices.size();
    pm.vertices << AiParametric3dVec3{x0, y0, z0} << AiParametric3dVec3{x1, y0, z0}
                << AiParametric3dVec3{x1, y1, z0} << AiParametric3dVec3{x0, y1, z0}
                << AiParametric3dVec3{x0, y0, z1} << AiParametric3dVec3{x1, y0, z1}
                << AiParametric3dVec3{x1, y1, z1} << AiParametric3dVec3{x0, y1, z1};
    auto quad = [&](int a, int b, int c, int d) {
        pm.triangles.append({base + a, base + b, base + c});
        pm.triangles.append({base + a, base + c, base + d});
    };
    quad(0, 3, 2, 1); // -Z
    quad(4, 5, 6, 7); // +Z
    quad(0, 1, 5, 4); // -Y
    quad(2, 3, 7, 6); // +Y
    quad(0, 4, 7, 3); // -X
    quad(1, 2, 6, 5); // +X
}

void appendPrismSegment(AiParametric3dPartMesh &pm,
                        const AiParametric3dVec3 &a,
                        const AiParametric3dVec3 &b,
                        double radius,
                        int sides = 12)
{
    const AiParametric3dVec3 d = vSub(b, a);
    const double len = vLen(d);
    if (len < 1e-3 || radius <= 0.0) return;
    const AiParametric3dVec3 ax = vScale(d, 1.0 / len);
    AiParametric3dVec3 u, v;
    orthoFrame(ax, u, v);
    const int base = pm.vertices.size();
    for (int i = 0; i < sides; ++i) {
        const double ang = (2.0 * kStepPi * i) / sides;
        const AiParametric3dVec3 off = vAdd(vScale(u, radius * std::cos(ang)), vScale(v, radius * std::sin(ang)));
        pm.vertices.append(vAdd(a, off));
    }
    for (int i = 0; i < sides; ++i) {
        const double ang = (2.0 * kStepPi * i) / sides;
        const AiParametric3dVec3 off = vAdd(vScale(u, radius * std::cos(ang)), vScale(v, radius * std::sin(ang)));
        pm.vertices.append(vAdd(b, off));
    }
    const int cA = pm.vertices.size();
    pm.vertices.append(a);
    const int cB = pm.vertices.size();
    pm.vertices.append(b);
    for (int i = 0; i < sides; ++i) {
        const int j = (i + 1) % sides;
        pm.triangles.append({base + i, base + j, base + sides + j});
        pm.triangles.append({base + i, base + sides + j, base + sides + i});
        pm.triangles.append({cA, base + j, base + i});
        pm.triangles.append({cB, base + sides + i, base + sides + j});
    }
}

void appendRectSegment(AiParametric3dPartMesh &pm,
                       const AiParametric3dVec3 &a,
                       const AiParametric3dVec3 &b,
                       double width,
                       double height)
{
    const AiParametric3dVec3 d = vSub(b, a);
    const double len = vLen(d);
    if (len < 1e-3 || width <= 0.0 || height <= 0.0) return;
    const AiParametric3dVec3 ax = vScale(d, 1.0 / len);
    AiParametric3dVec3 u, v;
    orthoFrame(ax, u, v);
    const double hw = 0.5 * width, hh = 0.5 * height;
    const AiParametric3dVec3 corners[4] = {
        vAdd(vScale(u, -hw), vScale(v, -hh)),
        vAdd(vScale(u,  hw), vScale(v, -hh)),
        vAdd(vScale(u,  hw), vScale(v,  hh)),
        vAdd(vScale(u, -hw), vScale(v,  hh))
    };
    const int base = pm.vertices.size();
    for (int i = 0; i < 4; ++i) pm.vertices.append(vAdd(a, corners[i]));
    for (int i = 0; i < 4; ++i) pm.vertices.append(vAdd(b, corners[i]));
    auto quad = [&](int i0, int i1, int i2, int i3) {
        pm.triangles.append({base + i0, base + i1, base + i2});
        pm.triangles.append({base + i0, base + i2, base + i3});
    };
    quad(0, 3, 2, 1);
    quad(4, 5, 6, 7);
    for (int i = 0; i < 4; ++i) {
        const int j = (i + 1) % 4;
        quad(i, j, 4 + j, 4 + i);
    }
}

bool readVec3Arr(const QJsonValue &v, AiParametric3dVec3 &out)
{
    if (!v.isArray()) return false;
    const QJsonArray a = v.toArray();
    if (a.size() < 3) return false;
    out = {a.at(0).toDouble(0.0), a.at(1).toDouble(0.0), a.at(2).toDouble(0.0)};
    return true;
}

QString colorForKind(const QString &kind)
{
    const QString k = kind.trimmed().toLower();
    if (k == QLatin1String("frame") || k == QLatin1String("skid")) return QStringLiteral("#4C5D70");
    if (k == QLatin1String("pump")) return QStringLiteral("#2D7DD2");
    if (k == QLatin1String("heat_exchanger") || k == QLatin1String("hx")) return QStringLiteral("#E07A5F");
    if (k == QLatin1String("tank") || k == QLatin1String("vessel")) return QStringLiteral("#3D9970");
    if (k == QLatin1String("manifold") || k == QLatin1String("pipe")) return QStringLiteral("#6C8EAD");
    if (k == QLatin1String("cable_tray") || k == QLatin1String("conduit")) return QStringLiteral("#D4A373");
    if (k == QLatin1String("port")) return QStringLiteral("#F4A261");
    return QStringLiteral("#8D99AE");
}

} // namespace

bool AiStepExchange::buildParametricModelFromTwin(const AiBuildingIr &irIn,
                                                  AiParametric3dModel &outModel,
                                                  QString *errOut)
{
    AiBuildingIr expandedCopy;
    const AiBuildingIr *irPtr = &irIn;
    bool hasCompRef = false;
    for (const QJsonValue &nv : irIn.nodes) {
        const QJsonObject no = nv.toObject();
        if (!no.value(QStringLiteral("component_ref")).toString().trimmed().isEmpty() ||
            !no.value(QStringLiteral("cad_3d_ref")).toString().trimmed().isEmpty()) {
            hasCompRef = true;
            break;
        }
    }
    if (hasCompRef) {
        expandedCopy = irIn;
        AiComponentLibraryRegistry::createDefaultRegistry().expandTwinComponents(expandedCopy, true);
        irPtr = &expandedCopy;
    }
    const AiBuildingIr &ir = *irPtr;

    outModel = AiParametric3dModel{};
    outModel.modelName = ir.project.code.isEmpty() ? ir.project.name : ir.project.code;
    if (outModel.modelName.isEmpty()) outModel.modelName = QStringLiteral("TwinAssembly");

    double autoOffsetX = 0.0;
    for (int i = 0; i < ir.nodes.size(); ++i) {
        const QJsonObject no = ir.nodes.at(i).toObject();
        const QString id = no.value(QStringLiteral("id")).toString().trimmed();
        const QString name = no.value(QStringLiteral("name")).toString().trimmed();
        const QString kind = no.value(QStringLiteral("kind")).toString().trimmed();
        const QString mat = no.value(QStringLiteral("material")).toString().trimmed();

        AiParametric3dPartMesh pm;
        pm.name = name.isEmpty() ? (id.isEmpty() ? QStringLiteral("Part_%1").arg(i + 1) : id) : (id.isEmpty() ? name : (id + QLatin1Char('_') + name));
        pm.material = mat.isEmpty() ? QStringLiteral("Steel") : mat;
        pm.colorHex = colorForKind(kind);
        pm.densityKgM3 = mat.contains(QStringLiteral("Al"), Qt::CaseInsensitive) ? 2700.0
                       : (mat.contains(QStringLiteral("Cast"), Qt::CaseInsensitive) ? 7200.0 : 7850.0);

        AiParametric3dVec3 orig{0.0, 0.0, 0.0};
        const bool hasOrig = readVec3Arr(no.value(QStringLiteral("origin_mm")), orig);
        AiParametric3dVec3 pos{0.0, 0.0, 0.0};
        const bool hasPos = readVec3Arr(no.value(QStringLiteral("position_mm")), pos);

        const double dx = no.value(QStringLiteral("dx_mm")).toDouble(0.0);
        const double dy = no.value(QStringLiteral("dy_mm")).toDouble(0.0);
        const double dz = no.value(QStringLiteral("dz_mm")).toDouble(0.0);
        const double diam = no.value(QStringLiteral("diameter_mm")).toDouble(0.0);
        const double len = no.value(QStringLiteral("props")).toObject().value(QStringLiteral("length_mm")).toDouble(
            no.value(QStringLiteral("length_mm")).toDouble(0.0));
        AiParametric3dVec3 sz{0.0, 0.0, 0.0};
        const bool hasSz = readVec3Arr(no.value(QStringLiteral("size_mm")), sz);

        if (hasSz || (dx > 0.0 && dy > 0.0 && dz > 0.0)) {
            const double sx = hasSz ? sz.x : dx;
            const double sy = hasSz ? sz.y : dy;
            const double szVal = hasSz ? sz.z : dz;
            if (!hasOrig && hasPos) {
                orig = {pos.x - 0.5 * sx, pos.y - 0.5 * sy, pos.z - 0.5 * szVal};
            } else if (!hasOrig) {
                orig = {autoOffsetX, 0.0, 0.0};
                autoOffsetX += sx + 100.0;
            }
            appendBoxMesh(pm, orig.x, orig.y, orig.z, orig.x + sx, orig.y + sy, orig.z + szVal);
        } else if (diam > 0.0) {
            const double cylLen = len > 0.0 ? len : (dx > 0.0 ? dx : (dz > 0.0 ? dz : diam));
            const AiParametric3dVec3 base = hasOrig ? orig : (hasPos ? pos : AiParametric3dVec3{autoOffsetX, 0.0, 0.0});
            if (!hasOrig && !hasPos) autoOffsetX += cylLen + 100.0;
            const AiParametric3dVec3 tip = (kind.toLower() == QLatin1String("shaft"))
                ? AiParametric3dVec3{base.x + cylLen, base.y, base.z}
                : AiParametric3dVec3{base.x, base.y, base.z + cylLen};
            appendPrismSegment(pm, base, tip, 0.5 * diam, 16);
        } else {
            const double s = 150.0;
            const AiParametric3dVec3 base = hasOrig ? orig : (hasPos ? pos : AiParametric3dVec3{autoOffsetX, 0.0, 0.0});
            if (!hasOrig && !hasPos) autoOffsetX += s + 100.0;
            appendBoxMesh(pm, base.x, base.y, base.z, base.x + s, base.y + s, base.z + s);
        }

        if (!pm.triangles.isEmpty()) {
            AiParametric3dEngine::recomputePartMassProperties(pm);
            outModel.parts.append(pm);
        }
    }

    for (const AiTwinPort3d &p : ir.ports) {
        const double r = (p.diameterMm > 0.0) ? (0.5 * p.diameterMm) : 18.0;
        const AiParametric3dVec3 dir = vNorm({p.direction[0], p.direction[1], p.direction[2]});
        const AiParametric3dVec3 a{p.positionMm[0], p.positionMm[1], p.positionMm[2]};
        const AiParametric3dVec3 b = vAdd(a, vScale(dir, std::max(25.0, r)));
        AiParametric3dPartMesh pm;
        pm.name = QStringLiteral("Port_%1").arg(p.id);
        pm.material = QStringLiteral("Steel");
        pm.colorHex = colorForKind(QStringLiteral("port"));
        pm.densityKgM3 = 7850.0;
        appendPrismSegment(pm, a, b, std::max(6.0, r), 12);
        if (!pm.triangles.isEmpty()) {
            AiParametric3dEngine::recomputePartMassProperties(pm);
            outModel.parts.append(pm);
        }
    }

    for (const AiTwinRoute3d &rt : ir.routes3d) {
        if (rt.waypointsMm.size() < 2) continue;
        AiParametric3dPartMesh pm;
        pm.name = QStringLiteral("Route_%1").arg(rt.id);
        pm.material = (rt.kind == QLatin1String("cable_tray")) ? QStringLiteral("Al") : QStringLiteral("Steel");
        pm.colorHex = colorForKind(rt.kind);
        pm.densityKgM3 = (rt.kind == QLatin1String("cable_tray")) ? 2700.0 : 7850.0;
        for (int s = 1; s < rt.waypointsMm.size(); ++s) {
            const AiParametric3dVec3 a{rt.waypointsMm[s - 1][0], rt.waypointsMm[s - 1][1], rt.waypointsMm[s - 1][2]};
            const AiParametric3dVec3 b{rt.waypointsMm[s][0], rt.waypointsMm[s][1], rt.waypointsMm[s][2]};
            if (rt.isRound()) {
                appendPrismSegment(pm, a, b, 0.5 * rt.diameterMm, 12);
            } else {
                appendRectSegment(pm, a, b, std::max(10.0, rt.widthMm), std::max(10.0, rt.heightMm));
            }
        }
        if (!pm.triangles.isEmpty()) {
            AiParametric3dEngine::recomputePartMassProperties(pm);
            outModel.parts.append(pm);
        }
    }

    if (outModel.parts.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("No 3D nodes, ports, or routes found in project twin to export as STEP AP214.");
        return false;
    }
    AiParametric3dEngine::recomputeModelMassProperties(outModel);
    return true;
}

bool AiStepExchange::exportStepFromTwin(const AiBuildingIr &ir,
                                        const QString &outputStepPath,
                                        QString *errOut)
{
    AiParametric3dModel model;
    if (!buildParametricModelFromTwin(ir, model, errOut)) {
        return false;
    }
    return exportStepAp214(model, outputStepPath, errOut);
}
