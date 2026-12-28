#include "engineering/AiIfcModelIndex.h"
#include "AiBimEngine.h"
#include "AiDwgEngine.h"
#include "AiToolCancellation.h"
#include "engineering/AiIfcStepFile.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace {

bool writeUtf8File(const QString& filePath, const QByteArray& bytes, QString* errOut)
{
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) {
            *errOut = QStringLiteral("Cannot write synthetic IFC file '%1': %2").arg(filePath, f.errorString());
        }
        return false;
    }
    if (f.write(bytes) != bytes.size()) {
        if (errOut) {
            *errOut = QStringLiteral("Short write on '%1'").arg(filePath);
        }
        return false;
    }
    return true;
}

double vecDot(const AiVec3d& a, const AiVec3d& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

AiVec3d vecCross(const AiVec3d& a, const AiVec3d& b)
{
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

double vecNorm(const AiVec3d& v)
{
    return std::sqrt(vecDot(v, v));
}

AiVec3d vecNormalize(const AiVec3d& v, const AiVec3d& fallback)
{
    const double len = vecNorm(v);
    if (len <= 1e-12) {
        return fallback;
    }
    return {v.x / len, v.y / len, v.z / len};
}

QMap<QString, QString> propertySetValues(const AiStepFile& file, const AiStepRecord& propertySet)
{
    QMap<QString, QString> kv;
    auto one = [](const QString& raw) -> QString {
        const QString v = AiStepFile::unwrap(raw);
        if (AiStepFile::isNull(v)) return {};
        if (v == QLatin1String(".T.")) return QStringLiteral("true");
        if (v == QLatin1String(".F.")) return QStringLiteral("false");
        return v.startsWith(QLatin1Char('\'')) ? AiStepFile::text(v).trimmed() : v;
    };
    // IfcComplexProperty nests properties: walk them with a work list, names joined with a dot.
    QList<QPair<QString, int>> todo;
    for (int pid : AiStepFile::refs(propertySet.arg(4))) todo.append(qMakePair(QString(), pid));
    QSet<int> seen;
    for (int i = 0; i < todo.size() && i < 100000; ++i) {
        const auto [prefix, pid] = todo.at(i);
        const AiStepRecord* p = file.find(pid);
        if (!p || seen.contains(pid)) continue;
        seen.insert(pid);
        const QString name = prefix + AiStepFile::text(p->arg(0)).trimmed();
        if (name.isEmpty()) continue;
        QString value;
        if (p->type == QLatin1String("IFCCOMPLEXPROPERTY")) {
            for (int child : AiStepFile::refs(p->arg(3))) todo.append(qMakePair(name + QLatin1Char('.'), child));
        } else if (p->type == QLatin1String("IFCPROPERTYENUMERATEDVALUE") || p->type == QLatin1String("IFCPROPERTYLISTVALUE")) {
            QStringList vals;
            for (const QString& v : AiStepFile::list(p->arg(2))) vals << one(v);
            value = vals.join(QStringLiteral("; "));
        } else if (p->type == QLatin1String("IFCPROPERTYBOUNDEDVALUE")) {
            const QString hi = one(p->arg(2)), lo = one(p->arg(3));
            if (!hi.isEmpty() || !lo.isEmpty()) value = lo + QStringLiteral("..") + hi;
        } else if (p->type == QLatin1String("IFCPROPERTYSINGLEVALUE")) {
            value = one(p->arg(2));
        }
        if (!value.isEmpty()) kv.insert(name, value);
    }
    return kv;
}

/// A class outside the known schemas that still looks like an IfcProduct: GlobalId first, placement or shape reference.
bool looksLikeUnknownProduct(const AiStepRecord& r)
{
    return !r.type.startsWith(QLatin1String("IFCREL")) && !r.type.endsWith(QLatin1String("TYPE"))
        && aiIfcClassKind(r.type) == AiIfcClassKind::NotProduct
        && AiStepFile::text(r.arg(0)).size() == 22
        && (AiStepFile::ref(r.arg(5)) > 0 || AiStepFile::ref(r.arg(6)) > 0);
}

} // namespace

// ─── AiMat4d ────────────────────────────────────────────────────────────────

AiMat4d AiMat4d::identity()
{
    return AiMat4d{};
}

AiMat4d AiMat4d::translation(double tx, double ty, double tz)
{
    AiMat4d r = identity();
    r.m[0][3] = tx;
    r.m[1][3] = ty;
    r.m[2][3] = tz;
    return r;
}

AiMat4d AiMat4d::rotationZ(double degrees)
{
    const double rad = qDegreesToRadians(degrees);
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    AiMat4d r = identity();
    r.m[0][0] = c;
    r.m[0][1] = -s;
    r.m[1][0] = s;
    r.m[1][1] = c;
    return r;
}

AiMat4d AiMat4d::reflectionX()
{
    AiMat4d r = identity();
    r.m[0][0] = -1.0;
    return r;
}

AiMat4d AiMat4d::fromAxis2Placement3D(const AiVec3d& origin,
                                      const AiVec3d& axisZ,
                                      const AiVec3d& refDirX,
                                      bool hasAxisZ,
                                      bool hasRefDirX)
{
    const AiVec3d z = vecNormalize(hasAxisZ ? axisZ : AiVec3d{0.0, 0.0, 1.0}, {0.0, 0.0, 1.0});
    AiVec3d ref = hasRefDirX ? refDirX : AiVec3d{1.0, 0.0, 0.0};
    // If refDir is nearly collinear with Z, pick orthogonal axis cleanly
    if (std::abs(vecDot(vecNormalize(ref, {1.0, 0.0, 0.0}), z)) > 0.9999) {
        ref = (std::abs(z.x) < 0.9) ? AiVec3d{1.0, 0.0, 0.0} : AiVec3d{0.0, 1.0, 0.0};
    }
    const double proj = vecDot(ref, z);
    const AiVec3d xRaw{ref.x - proj * z.x, ref.y - proj * z.y, ref.z - proj * z.z};
    const AiVec3d x = vecNormalize(xRaw, {1.0, 0.0, 0.0});
    const AiVec3d y = vecNormalize(vecCross(z, x), {0.0, 1.0, 0.0});

    AiMat4d r = identity();
    r.m[0][0] = x.x; r.m[0][1] = y.x; r.m[0][2] = z.x; r.m[0][3] = origin.x;
    r.m[1][0] = x.y; r.m[1][1] = y.y; r.m[1][2] = z.y; r.m[1][3] = origin.y;
    r.m[2][0] = x.z; r.m[2][1] = y.z; r.m[2][2] = z.z; r.m[2][3] = origin.z;
    return r;
}

AiMat4d AiMat4d::fromCartesianTransformOp3D(const AiVec3d& axis1,
                                           const AiVec3d& axis2,
                                           const AiVec3d& axis3,
                                           const AiVec3d& origin,
                                           double scale,
                                           bool hasAxis1,
                                           bool hasAxis2,
                                           bool hasAxis3)
{
    const AiVec3d x = vecNormalize(hasAxis1 ? axis1 : AiVec3d{1.0, 0.0, 0.0}, {1.0, 0.0, 0.0});
    const AiVec3d a2Raw = hasAxis2 ? axis2 : AiVec3d{0.0, 1.0, 0.0};
    const double p12 = vecDot(a2Raw, x);
    const AiVec3d y = vecNormalize({a2Raw.x - p12 * x.x, a2Raw.y - p12 * x.y, a2Raw.z - p12 * x.z}, {0.0, 1.0, 0.0});
    AiVec3d z = hasAxis3 ? vecNormalize(axis3, vecCross(x, y)) : vecCross(x, y);
    if (vecNorm(z) <= 1e-12) {
        z = {0.0, 0.0, 1.0};
    }

    AiMat4d r = identity();
    r.m[0][0] = scale * x.x; r.m[0][1] = scale * y.x; r.m[0][2] = scale * z.x; r.m[0][3] = origin.x;
    r.m[1][0] = scale * x.y; r.m[1][1] = scale * y.y; r.m[1][2] = scale * z.y; r.m[1][3] = origin.y;
    r.m[2][0] = scale * x.z; r.m[2][1] = scale * y.z; r.m[2][2] = scale * z.z; r.m[2][3] = origin.z;
    return r;
}

AiMat4d AiMat4d::multiply(const AiMat4d& a, const AiMat4d& b)
{
    AiMat4d out;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) {
                sum += a.m[r][k] * b.m[k][c];
            }
            out.m[r][c] = sum;
        }
    }
    return out;
}

AiVec3d AiMat4d::transformPoint(const AiVec3d& p) const
{
    return {
        m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3],
        m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
        m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]
    };
}

AiVec3d AiMat4d::origin() const
{
    return {m[0][3], m[1][3], m[2][3]};
}

// ─── JSON helpers ───────────────────────────────────────────────────────────

QJsonObject AiStepSchemaInfo::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("raw_schema"), rawSchema);
    o.insert(QStringLiteral("is_supported_ifc"), isSupportedIfc);
    o.insert(QStringLiteral("error_code"), errorCode);
    o.insert(QStringLiteral("diagnostic_message"), diagnosticMessage);
    return o;
}

QJsonObject AiIfcParityReport::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("schema_match"), schemaMatch);
    o.insert(QStringLiteral("storey_count_match"), storeyCountMatch);
    o.insert(QStringLiteral("element_count_match"), elementCountMatch);
    o.insert(QStringLiteral("space_count_match"), spaceCountMatch);
    o.insert(QStringLiteral("schema_cpp"), schemaCpp);
    o.insert(QStringLiteral("schema_cs"), schemaCs);
    o.insert(QStringLiteral("storey_count_cpp"), storeyCountCpp);
    o.insert(QStringLiteral("storey_count_cs"), storeyCountCs);
    o.insert(QStringLiteral("element_count_cpp"), elementCountCpp);
    o.insert(QStringLiteral("element_count_cs"), elementCountCs);
    o.insert(QStringLiteral("space_count_cpp"), spaceCountCpp);
    o.insert(QStringLiteral("space_count_cs"), spaceCountCs);
    o.insert(QStringLiteral("discrepancies"), QJsonArray::fromStringList(discrepancies));
    o.insert(QStringLiteral("error_message"), errorMessage);
    return o;
}

QJsonObject AiIfcElementAddress::toJson() const
{
    return QJsonObject{
        {QStringLiteral("file_id"), fileId},
        {QStringLiteral("revision_id"), revisionId},
        {QStringLiteral("step_id"), stepId},
        {QStringLiteral("global_id"), globalId}
    };
}

QMap<QString, QString> AiIfcIndexedElement::effectiveProperties() const
{
    QMap<QString, QString> merged = typeProperties;
    for (auto it = instanceProperties.constBegin(); it != instanceProperties.constEnd(); ++it) {
        merged.insert(it.key(), it.value());
    }
    return merged;
}

QJsonObject AiIfcLoadDiagnostics::toJson() const
{
    QJsonArray missingArr, cyclesArr;
    for (int id : missingReferenceIds) missingArr.append(id);
    for (int id : placementCycleIds) cyclesArr.append(id);
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("cancelled"), cancelled},
        {QStringLiteral("partial_parse"), partialParse},
        {QStringLiteral("entity_limit_hit"), entityLimitHit},
        {QStringLiteral("elapsed_ms"), elapsedMs},
        {QStringLiteral("estimated_memory_bytes"), estimatedMemoryBytes},
        {QStringLiteral("entity_count"), entityCount},
        {QStringLiteral("missing_reference_ids"), missingArr},
        {QStringLiteral("duplicate_global_ids"), QJsonArray::fromStringList(duplicateGlobalIds)},
        {QStringLiteral("placement_cycle_ids"), cyclesArr},
        {QStringLiteral("unknown_classes"), QJsonArray::fromStringList(unknownClasses)},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("not_indexed_products"), [this] {
            QJsonObject o;
            for (auto it = notIndexedProducts.cbegin(); it != notIndexedProducts.cend(); ++it) o.insert(it.key(), it.value());
            return o;
        }()},
        {QStringLiteral("error_code"), errorCode},
        {QStringLiteral("error_message"), errorMessage}
    };
}

// ─── Synthetic Corpus ───────────────────────────────────────────────────────

bool AiIfcSyntheticCorpus::writeSyntheticIfc2x3(const QString& filePath, QString* errOut)
{
    const QByteArray ifc =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('ViewDefinition [CoordinationView]'),'2;1');\n"
        "FILE_NAME('synth_2x3.ifc','2026-01-10T10:00:00',('Eng'),('Org'),'AiCore','Synth','');\n"
        "FILE_SCHEMA(('IFC2X3'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "#1=IFCPROJECT('0000000000000000000101',#2,'SynthProject2x3',$,$,$,$,(#10),#11);\n"
        "#2=IFCOWNERHISTORY(#3,#6,$,.ADDED.,$,$,$,1700000000);\n"
        "#3=IFCPERSONANDORGANIZATION(#4,#5,$);\n"
        "#4=IFCPERSON($,'Eng','Ivan',$,$,$,$,$);\n"
        "#5=IFCORGANIZATION($,'AiCore',$,$,$);\n"
        "#6=IFCAPPLICATION(#5,'1.0','AiCore','AiCore');\n"
        "#10=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-5,#12,$);\n"
        "#11=IFCUNITASSIGNMENT((#13));\n"
        "#12=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
        "#13=IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);\n"
        "#14=IFCCARTESIANPOINT((0.,0.,0.));\n"
        "#15=IFCCARTESIANPOINT((0.,0.,3000.));\n"
        "#16=IFCCARTESIANPOINT((1000.,2000.,0.));\n"
        "#17=IFCDIRECTION((0.,0.,1.));\n"
        "#18=IFCDIRECTION((0.,1.,0.));\n"
        "#20=IFCSITE('0000000000000000000102',#2,'Site',$,$,#21,$,$,.ELEMENT.,$,$,$,$,$);\n"
        "#21=IFCLOCALPLACEMENT($,#12);\n"
        "#22=IFCBUILDING('0000000000000000000103',#2,'MainBuilding',$,$,#23,$,$,.ELEMENT.,$,$,$);\n"
        "#23=IFCLOCALPLACEMENT(#21,#12);\n"
        "#24=IFCBUILDINGSTOREY('0000000000000000000104',#2,'Floor 1',$,$,#25,$,$,.ELEMENT.,0.);\n"
        "#25=IFCLOCALPLACEMENT(#23,#12);\n"
        "#26=IFCBUILDINGSTOREY('0000000000000000000105',#2,'Floor 2',$,$,#27,$,$,.ELEMENT.,3000.);\n"
        "#27=IFCLOCALPLACEMENT(#23,#28);\n"
        "#28=IFCAXIS2PLACEMENT3D(#15,#17,$);\n"
        "#29=IFCRELAGGREGATES('0000000000000000000106',#2,$,$,#1,(#20));\n"
        "#30=IFCRELAGGREGATES('0000000000000000000107',#2,$,$,#20,(#22));\n"
        "#31=IFCRELAGGREGATES('0000000000000000000108',#2,$,$,#22,(#24,#26));\n"
        "#40=IFCSPACE('0000000000000000000109',#2,'101',$,$,#25,$,'Office 101',.ELEMENT.,.INTERNAL.,$);\n"
        "#41=IFCRELAGGREGATES('0000000000000000000110',#2,$,$,#24,(#40));\n"
        "#50=IFCWALLTYPE('0000000000000000000111',#2,'Brick250',$,$,(#62),$,'WT-250',$,.STANDARD.);\n"
        "#51=IFCLOCALPLACEMENT(#25,#52);\n"
        "#52=IFCAXIS2PLACEMENT3D(#16,#17,#18);\n"
        "#53=IFCWALLSTANDARDCASE('0000000000000000000112',#2,'Wall-1',$,'Brick250',#51,$,'W-01');\n"
        "#54=IFCCOLUMN('0000000000000000000113',#2,'Col-1',$,'RC-400',#51,$,'C-01');\n"
        "#55=IFCOPENINGELEMENT('0000000000000000000114',#2,'Open-1',$,$,#51,$,'O-01');\n"
        "#56=IFCDOOR('0000000000000000000115',#2,'Door-1',$,'D-900',#51,$,'D-01',2100.,900.);\n"
        "#57=IFCRELVOIDSELEMENT('0000000000000000000116',#2,$,$,#53,#55);\n"
        "#58=IFCRELFILLSELEMENT('0000000000000000000117',#2,$,$,#55,#56);\n"
        "#59=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000118',#2,$,$,(#53,#54,#56),#24);\n"
        "#60=IFCPROPERTYSET('0000000000000000000119',#2,'Pset_WallCommon',$,(#61));\n"
        "#61=IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('EI 60'),$);\n"
        "#62=IFCPROPERTYSET('0000000000000000000120',#2,'Pset_WallType',$,(#63));\n"
        "#63=IFCPROPERTYSINGLEVALUE('IsExternal',$,IFCBOOLEAN(.T.),$);\n"
        "#64=IFCRELDEFINESBYPROPERTIES('0000000000000000000121',#2,$,$,(#53),#60);\n"
        "#65=IFCRELDEFINESBYTYPE('0000000000000000000122',#2,$,$,(#53),#50);\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";
    return writeUtf8File(filePath, ifc, errOut);
}

bool AiIfcSyntheticCorpus::writeSyntheticIfc4(const QString& filePath, QString* errOut)
{
    const QByteArray ifc =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');\n"
        "FILE_NAME('synth_4.ifc','2026-01-10T10:00:00',('Eng'),('Org'),'AiCore','Synth','');\n"
        "FILE_SCHEMA(('IFC4'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "#1=IFCPROJECT('0000000000000000000201',$,'SynthProject4',$,$,$,$,(#10),#11);\n"
        "#10=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-5,#12,$);\n"
        "#11=IFCUNITASSIGNMENT((#13));\n"
        "#12=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
        "#13=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
        "#14=IFCCARTESIANPOINT((0.,0.,0.));\n"
        "#15=IFCCARTESIANPOINT((0.,0.,3.5));\n"
        "#16=IFCCARTESIANPOINT((4.0,5.0,0.));\n"
        "#17=IFCDIRECTION((0.,0.,1.));\n"
        "#18=IFCDIRECTION((0.,1.,0.));\n"
        "#20=IFCSITE('0000000000000000000202',$,'Site',$,$,#21,$,$,.ELEMENT.,$,$,$,$,$);\n"
        "#21=IFCLOCALPLACEMENT($,#12);\n"
        "#22=IFCBUILDING('0000000000000000000203',$,'BuildingA',$,$,#23,$,$,.ELEMENT.,$,$,$);\n"
        "#23=IFCLOCALPLACEMENT(#21,#12);\n"
        "#24=IFCBUILDINGSTOREY('0000000000000000000204',$,'Level 0',$,$,#25,$,$,.ELEMENT.,0.);\n"
        "#25=IFCLOCALPLACEMENT(#23,#12);\n"
        "#26=IFCBUILDINGSTOREY('0000000000000000000205',$,'Level 1',$,$,#27,$,$,.ELEMENT.,3.5);\n"
        "#27=IFCLOCALPLACEMENT(#23,#28);\n"
        "#28=IFCAXIS2PLACEMENT3D(#15,#17,$);\n"
        "#29=IFCRELAGGREGATES('0000000000000000000206',$,$,$,#1,(#20));\n"
        "#30=IFCRELAGGREGATES('0000000000000000000207',$,$,$,#20,(#22));\n"
        "#31=IFCRELAGGREGATES('0000000000000000000208',$,$,$,#22,(#24,#26));\n"
        "#40=IFCSPACE('0000000000000000000209',$,'201',$,$,#25,$,'Lobby',.ELEMENT.,.INTERNAL.,$);\n"
        "#41=IFCRELAGGREGATES('0000000000000000000210',$,$,$,#24,(#40));\n"
        "#50=IFCWALLTYPE('0000000000000000000211',$,'Concrete200',$,$,(#62),$,'WT-200',$,.STANDARD.);\n"
        "#51=IFCLOCALPLACEMENT(#25,#52);\n"
        "#52=IFCAXIS2PLACEMENT3D(#16,#17,#18);\n"
        "#53=IFCWALL('0000000000000000000212',$,'Wall-4A',$,'Concrete200',#51,$,'W-401',.STANDARD.);\n"
        "#54=IFCSLAB('0000000000000000000213',$,'Slab-4A',$,'FloorSlab',#25,$,'S-401',.FLOOR.);\n"
        "#55=IFCOPENINGELEMENT('0000000000000000000214',$,'Void-4A',$,$,#51,$,'V-01',.OPENING.);\n"
        "#56=IFCWINDOW('0000000000000000000215',$,'Win-4A',$,'W-1200',#51,$,'Win-01',1500.,1200.,.WINDOW.,.SINGLE_PANEL.,$);\n"
        "#57=IFCRELVOIDSELEMENT('0000000000000000000216',$,$,$,#53,#55);\n"
        "#58=IFCRELFILLSELEMENT('0000000000000000000217',$,$,$,#55,#56);\n"
        "#59=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000218',$,$,$,(#53,#54,#56),#24);\n"
        "#60=IFCPROPERTYSET('0000000000000000000219',$,'Pset_WallCommon',$,(#61));\n"
        "#61=IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('EI 90'),$);\n"
        "#62=IFCPROPERTYSET('0000000000000000000220',$,'Pset_WallType',$,(#63));\n"
        "#63=IFCPROPERTYSINGLEVALUE('LoadBearing',$,IFCBOOLEAN(.T.),$);\n"
        "#64=IFCRELDEFINESBYPROPERTIES('0000000000000000000221',$,$,$,(#53),#60);\n"
        "#65=IFCRELDEFINESBYTYPE('0000000000000000000222',$,$,$,(#53),#50);\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";
    return writeUtf8File(filePath, ifc, errOut);
}

bool AiIfcSyntheticCorpus::writeDefectIfc(const QString& filePath, QString* errOut)
{
    const QByteArray ifc =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('Defect Fixture'),'2;1');\n"
        "FILE_NAME('defect.ifc','2026-01-10T10:00:00',('Eng'),('Org'),'AiCore','Synth','');\n"
        "FILE_SCHEMA(('IFC4'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "#1=IFCPROJECT('0000000000000000000301',$,'DefectProj',$,$,$,$,(#10),#11);\n"
        "#10=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-5,#12,$);\n"
        "#11=IFCUNITASSIGNMENT((#13));\n"
        "#12=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
        "#13=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
        "#14=IFCCARTESIANPOINT((0.,0.,0.));\n"
        "#24=IFCBUILDINGSTOREY('0000000000000000000302',$,'L1',$,$,#99999,$,$,.ELEMENT.,0.);\n"
        "#50=IFCWALL('DUPLICATE_GUID_0000001',$,'Wall-Dup1',$,$,#12,$,'D1',.STANDARD.);\n"
        "#51=IFCCOLUMN('DUPLICATE_GUID_0000001',$,'Col-Dup2',$,$,#12,$,'D2',.COLUMN.);\n"
        "#52=IFCCUSTOMFUTUREELEMENT('0000000000000000000303',$,'Future-1',$,$,#99999,$,'F1');\n"
        "#59=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000304',$,$,$,(#50,#51,#52,#99999),#24);\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";
    return writeUtf8File(filePath, ifc, errOut);
}

bool AiIfcSyntheticCorpus::writeMechanicalStepAp214(const QString& filePath, QString* errOut)
{
    const QByteArray stp =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('STEP AP214 Mechanical Assembly'),'2;1');\n"
        "FILE_NAME('bracket.stp','2026-01-10T10:00:00',('ME'),('MCAD'),'AiCore','Part','');\n"
        "FILE_SCHEMA(('AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "#1=CARTESIAN_POINT('',(0.,0.,0.));\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";
    return writeUtf8File(filePath, stp, errOut);
}

// ─── Inspect Schema & Parity ────────────────────────────────────────────────

AiStepSchemaInfo AiIfcModelIndex::inspectStepSchema(const QString& filePath)
{
    AiStepSchemaInfo info;
    QFile f(filePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        info.kind = AiStepSchemaKind::UnknownSchema;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("file_not_found");
        info.diagnosticMessage = QStringLiteral("Не удалось открыть файл IFC/STEP: %1").arg(filePath);
        return info;
    }

    const QString head = QString::fromUtf8(f.read(32768));
    static const QRegularExpression re(
        QStringLiteral("FILE_SCHEMA\\s*\\(\\s*\\(\\s*'([^']+)'"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(head);
    if (!m.hasMatch()) {
        info.kind = AiStepSchemaKind::UnknownSchema;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("missing_step_schema");
        info.diagnosticMessage = QStringLiteral("Файл повреждён или это не IFC: в начале нет строки FILE_SCHEMA (%1).").arg(filePath);
        return info;
    }

    info.rawSchema = m.captured(1).trimmed();
    const QString up = info.rawSchema.toUpper();

    if (up.contains(QLatin1String("AUTOMOTIVE_DESIGN"))
        || up.contains(QLatin1String("CONFIG_CONTROL_DESIGN"))
        || up.startsWith(QLatin1String("AP242"))
        || up.startsWith(QLatin1String("AP214"))
        || up.startsWith(QLatin1String("AP203"))) {
        info.kind = AiStepSchemaKind::MechanicalStepUnsupported;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("mechanical_step_not_supported");
        info.diagnosticMessage = QStringLiteral(
            "Это машиностроительный файл STEP (схема %1), а не модель IFC").arg(info.rawSchema);
        return info;
    }

    if (up.startsWith(QLatin1String("IFC2X3"))) {
        info.kind = AiStepSchemaKind::Ifc2x3;
        info.isSupportedIfc = true;
    } else if (up.startsWith(QLatin1String("IFC4X3"))) {
        info.kind = AiStepSchemaKind::Ifc4x3;
        info.isSupportedIfc = true;
    } else if (up.startsWith(QLatin1String("IFC4"))) {
        info.kind = AiStepSchemaKind::Ifc4;
        info.isSupportedIfc = true;
    } else {
        info.kind = AiStepSchemaKind::UnknownSchema;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("unsupported_step_schema");
        info.diagnosticMessage = QStringLiteral("Неизвестная схема «%1» в FILE_SCHEMA: файл повреждён или это не IFC").arg(info.rawSchema);
    }
    return info;
}

AiIfcParityReport AiIfcModelIndex::compareCppAndCSharpInspect(const QString& ifcPath)
{
    AiIfcParityReport rep;
    const QJsonObject cppRes = AiBimEngine::auditIfcModel(QJsonObject{{QStringLiteral("file_path"), ifcPath}});
    if (!cppRes.value(QStringLiteral("ok")).toBool()) {
        rep.errorMessage = QStringLiteral("C++ auditIfcModel failed: %1")
                               .arg(cppRes.value(QStringLiteral("error")).toString());
        return rep;
    }

    const QJsonObject csBatch = AiDwgEngine::runDwgBatch(QJsonArray{
        QJsonObject{{QStringLiteral("op"), QStringLiteral("inspect_ifc")}, {QStringLiteral("file_path"), ifcPath}}
    });
    if (!csBatch.value(QStringLiteral("ok")).toBool()) {
        rep.errorMessage = QStringLiteral("C# inspect_ifc batch failed: %1")
                               .arg(csBatch.value(QStringLiteral("error")).toString());
        return rep;
    }
    const QJsonArray results = csBatch.value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("results")).toArray();
    if (results.isEmpty() || !results.first().toObject().value(QStringLiteral("ok")).toBool()) {
        rep.errorMessage = QStringLiteral("C# inspect_ifc failed: %1")
                               .arg(results.isEmpty() ? QStringLiteral("empty")
                                                      : results.first().toObject().value(QStringLiteral("error")).toString());
        return rep;
    }

    const QJsonObject cppObj = cppRes.value(QStringLiteral("result")).toObject();
    const QJsonObject csObj = results.first().toObject().value(QStringLiteral("result")).toObject();

    rep.schemaCpp = cppObj.value(QStringLiteral("schema")).toString().trimmed();
    rep.schemaCs = csObj.value(QStringLiteral("ifc_schema")).toString().trimmed();
    rep.storeyCountCpp = cppObj.value(QStringLiteral("storeys_count")).toInt();
    rep.storeyCountCs = csObj.value(QStringLiteral("storeys_count")).toInt();
    rep.elementCountCpp = cppObj.value(QStringLiteral("elements_count")).toInt();
    rep.elementCountCs = csObj.value(QStringLiteral("total_building_elements")).toInt();
    rep.spaceCountCpp = cppObj.value(QStringLiteral("spaces_count")).toInt();
    rep.spaceCountCs = csObj.value(QStringLiteral("spaces_count")).toInt();

    rep.schemaMatch = (rep.schemaCpp.compare(rep.schemaCs, Qt::CaseInsensitive) == 0);
    rep.storeyCountMatch = (rep.storeyCountCpp == rep.storeyCountCs);
    rep.elementCountMatch = (rep.elementCountCpp == rep.elementCountCs);
    rep.spaceCountMatch = (rep.spaceCountCpp == rep.spaceCountCs);

    if (!rep.schemaMatch) rep.discrepancies.append(QStringLiteral("schema mismatch"));
    if (!rep.storeyCountMatch) rep.discrepancies.append(QStringLiteral("storeys_count mismatch"));
    if (!rep.elementCountMatch) rep.discrepancies.append(QStringLiteral("elements_count mismatch"));
    if (!rep.spaceCountMatch) rep.discrepancies.append(QStringLiteral("spaces_count mismatch"));

    rep.ok = rep.schemaMatch && rep.storeyCountMatch && rep.elementCountMatch && rep.spaceCountMatch;
    return rep;
}

// ─── Unified Index Loader (ENG02) ───────────────────────────────────────────

AiIfcModelIndex AiIfcModelIndex::loadFromFile(const QString& filePath, const AiIfcLoadOptions& options)
{
    AiIfcModelIndex idx;
    QElapsedTimer timer;
    timer.start();

    const QFileInfo fi(filePath);
    idx.m_fileId = options.fileId.trimmed().isEmpty() ? fi.fileName() : options.fileId.trimmed();
    idx.m_revisionId = options.revisionId.trimmed().isEmpty() ? QStringLiteral("rev-1") : options.revisionId.trimmed();

    if (!fi.exists() || !fi.isFile()) {
        idx.m_diagnostics.errorCode = QStringLiteral("file_not_found");
        idx.m_diagnostics.errorMessage = QStringLiteral("Файл IFC не найден: %1").arg(filePath);
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }
    if (options.maxFileBytes > 0 && fi.size() > options.maxFileBytes) {
        idx.m_diagnostics.errorCode = QStringLiteral("file_too_large");
        idx.m_diagnostics.errorMessage = QStringLiteral("Файл IFC слишком большой: %1 МБ при пределе %2 МБ. Разделите модель на части (по этажам или разделам).")
                                             .arg(fi.size() / (1024 * 1024))
                                             .arg(options.maxFileBytes / (1024 * 1024));
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }

    const AiStepSchemaInfo schemaInfo = inspectStepSchema(filePath);
    idx.m_schema = schemaInfo.rawSchema;
    if (!schemaInfo.isSupportedIfc && !options.diagnosticMode) {
        idx.m_diagnostics.errorCode = schemaInfo.errorCode;
        idx.m_diagnostics.errorMessage = schemaInfo.diagnosticMessage;
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        idx.m_diagnostics.errorCode = QStringLiteral("file_read_error");
        idx.m_diagnostics.errorMessage = f.errorString();
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }

    auto isCancelled = [&]() -> bool {
        return AiToolCancellation::isCancelled() || (options.shouldCancel && options.shouldCancel());
    };
    auto cancelled = [&]() {
        idx.m_diagnostics.cancelled = true;
        idx.m_diagnostics.errorCode = QStringLiteral("cancelled");
        idx.m_diagnostics.errorMessage = QStringLiteral("Чтение IFC остановлено пользователем.");
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    };

    AiStepFile::Options stepOptions;
    stepOptions.maxEntities = options.maxEntities;
    stepOptions.shouldCancel = isCancelled;
    const QSharedPointer<AiStepFile> parsed = QSharedPointer<AiStepFile>::create(AiStepFile::parse(f.readAll(), stepOptions));
    f.close();
    if (parsed->cancelled || isCancelled()) return cancelled();
    if (!parsed->hasDataSection) {
        idx.m_diagnostics.errorCode = QStringLiteral("missing_data_section");
        idx.m_diagnostics.errorMessage = QStringLiteral("Файл IFC повреждён: нет раздела DATA с элементами модели.");
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }
    const AiStepFile& file = *parsed;
    idx.m_stepFile = parsed;
    idx.m_diagnostics.entityLimitHit = file.entityLimitHit;
    idx.m_diagnostics.partialParse = file.entityLimitHit || file.truncated || file.malformedRecords > 0;
    if (file.entityLimitHit) {
        idx.m_diagnostics.warnings.append(QStringLiteral("Stopped parsing at maxEntities=%1").arg(options.maxEntities));
    }
    idx.m_diagnostics.warnings.append(file.warnings());

    // 1. Units
    const AiIfcUnits units = AiIfcUnits::resolve(file);
    if (!units.error.isEmpty() && !options.diagnosticMode) {
        idx.m_diagnostics.errorCode = QStringLiteral("unresolved_length_unit");
        idx.m_diagnostics.errorMessage = units.error;
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }
    idx.m_units = QSharedPointer<const AiIfcUnits>::create(units);
    idx.m_diagnostics.warnings.append(units.warnings);
    if (!units.error.isEmpty()) idx.m_diagnostics.warnings.append(units.error);
    idx.m_lengthToMeters = units.length;
    idx.m_lengthUnitLabel = units.lengthLabel;

    // 2. Relationships & missing references check
    QSet<int> missingRefSet;
    auto checkRef = [&](int refId) {
        if (refId > 0 && !file.find(refId)) missingRefSet.insert(refId);
    };

    AiIfcPlacementResolver placements(file, units.length);
    QHash<int, QString> storeyNames;
    for (int id : file.order) {
        const AiStepRecord& r = *file.find(id);
        if (r.type != QLatin1String("IFCBUILDINGSTOREY")) continue;
        AiIfcIndexedStorey st;
        st.stepId = id;
        st.globalId = AiStepFile::text(r.arg(0));
        st.name = AiStepFile::text(r.arg(2)).trimmed();
        if (st.name.isEmpty()) st.name = AiStepFile::text(r.arg(7)).trimmed();
        if (st.name.isEmpty()) st.name = QStringLiteral("Storey #%1").arg(id);
        const int placementId = AiStepFile::ref(r.arg(5));
        st.worldZM = placements.resolve(placementId).origin().z;
        bool hasElevation = false;
        const double elevation = AiStepFile::number(r.arg(9), 0.0, &hasElevation) * units.length;
        st.elevationM = hasElevation ? elevation : st.worldZM;
        if (placementId == 0) st.worldZM = st.elevationM;
        idx.m_indexedStoreys.append(st);
        storeyNames.insert(id, st.name);
    }
    {
        // Some exporters give every storey the same placement and keep the levels in Elevation only.
        QSet<qint64> zs, elevations;
        for (const AiIfcIndexedStorey& st : idx.m_indexedStoreys) {
            zs.insert(qRound64(st.worldZM * 1000.0));
            elevations.insert(qRound64(st.elevationM * 1000.0));
        }
        if (zs.size() == 1 && elevations.size() > 1) {
            for (AiIfcIndexedStorey& st : idx.m_indexedStoreys) st.worldZM += st.elevationM;
        }
    }
    std::stable_sort(idx.m_indexedStoreys.begin(), idx.m_indexedStoreys.end(), [](const auto& a, const auto& b) {
        return a.elevationM < b.elevationM;
    });
    for (const AiIfcIndexedStorey& st : idx.m_indexedStoreys) idx.m_storeys.append(qMakePair(st.name, st.elevationM));

    QHash<int, int> containerOf; // element -> spatial element (IfcRelContainedInSpatialStructure)
    QHash<int, int> partOf;      // part -> whole (IfcRelAggregates, IfcRelNests)
    QHash<int, QList<int>> elemPsets;
    QHash<int, int> elemType;
    QHash<int, QList<int>> elemVoids;
    QHash<int, QList<int>> elemFills;
    QHash<int, QList<int>> groupMembers;

    for (int relId : file.order) {
        const AiStepRecord& r = *file.find(relId);
        if (!r.type.startsWith(QLatin1String("IFCREL")) || r.args.size() < 6) continue;
        if (r.type == QLatin1String("IFCRELAGGREGATES") || r.type == QLatin1String("IFCRELNESTS")) {
            const int parentId = AiStepFile::ref(r.arg(4));
            checkRef(parentId);
            for (int cId : AiStepFile::refs(r.arg(5))) {
                checkRef(cId);
                partOf.insert(cId, parentId);
            }
        } else if (r.type == QLatin1String("IFCRELCONTAINEDINSPATIALSTRUCTURE")) {
            const int spatialId = AiStepFile::ref(r.arg(5));
            checkRef(spatialId);
            for (int eId : AiStepFile::refs(r.arg(4))) {
                checkRef(eId);
                containerOf.insert(eId, spatialId);
            }
        } else if (r.type == QLatin1String("IFCRELDEFINESBYPROPERTIES")) {
            QList<int> defs = AiStepFile::refs(r.arg(5)); // IFC4: a set of property set definitions
            if (const int one = AiStepFile::ref(r.arg(5)); one > 0) defs = {one};
            for (int pDefId : defs) checkRef(pDefId);
            for (int eId : AiStepFile::refs(r.arg(4))) {
                checkRef(eId);
                elemPsets[eId].append(defs);
            }
        } else if (r.type == QLatin1String("IFCRELDEFINESBYTYPE")) {
            const int typeId = AiStepFile::ref(r.arg(5));
            checkRef(typeId);
            for (int eId : AiStepFile::refs(r.arg(4))) {
                checkRef(eId);
                elemType.insert(eId, typeId);
            }
        } else if (r.type == QLatin1String("IFCRELVOIDSELEMENT")) {
            const int hostId = AiStepFile::ref(r.arg(4));
            const int openingId = AiStepFile::ref(r.arg(5));
            checkRef(hostId);
            checkRef(openingId);
            if (hostId > 0 && openingId > 0) elemVoids[hostId].append(openingId);
        } else if (r.type == QLatin1String("IFCRELFILLSELEMENT")) {
            const int openingId = AiStepFile::ref(r.arg(4));
            const int fillElemId = AiStepFile::ref(r.arg(5));
            checkRef(openingId);
            checkRef(fillElemId);
            if (openingId > 0 && fillElemId > 0) elemFills[fillElemId].append(openingId);
        } else if (r.type == QLatin1String("IFCRELASSIGNSTOGROUP") && r.args.size() >= 7) {
            const int groupId = AiStepFile::ref(r.arg(6));
            checkRef(groupId);
            for (int eId : AiStepFile::refs(r.arg(4))) {
                checkRef(eId);
                groupMembers[groupId].append(eId);
            }
        }
    }

    // A part belongs to the storey of its whole, an element inside a room to the storey of the room.
    auto storeyOf = [&](int elementId) -> QString {
        QSet<int> seen;
        for (int cur = elementId; cur > 0 && !seen.contains(cur);) {
            seen.insert(cur);
            if (storeyNames.contains(cur)) return storeyNames.value(cur);
            cur = containerOf.contains(cur) ? containerOf.value(cur) : partOf.value(cur);
        }
        return {};
    };

    QHash<int, QStringList> elemSystems;
    for (int id : file.order) {
        const AiStepRecord& r = *file.find(id);
        if (r.type != QLatin1String("IFCSYSTEM") && r.type != QLatin1String("IFCDISTRIBUTIONSYSTEM") &&
            r.type != QLatin1String("IFCDISTRIBUTIONCIRCUIT")) {
            continue;
        }
        AiIfcIndexedSystem sys;
        sys.stepId = id;
        sys.ifcClass = r.type;
        sys.globalId = AiStepFile::text(r.arg(0));
        sys.name = AiStepFile::text(r.arg(2)).trimmed();
        sys.objectType = AiStepFile::text(r.arg(4)).trimmed();
        if (sys.name.isEmpty()) sys.name = QStringLiteral("%1 #%2").arg(r.type).arg(id);
        sys.memberStepIds = groupMembers.value(id);
        std::sort(sys.memberStepIds.begin(), sys.memberStepIds.end());
        idx.m_systems.append(sys);
    }
    std::sort(idx.m_systems.begin(), idx.m_systems.end(), [](const auto& a, const auto& b) {
        return a.stepId < b.stepId;
    });
    for (const AiIfcIndexedSystem& sys : idx.m_systems) {
        for (int eId : sys.memberStepIds) {
            if (!elemSystems[eId].contains(sys.name)) elemSystems[eId].append(sys.name);
        }
    }

    // 3. Site base point, if present (supports distant origins)
    for (int id : file.order) {
        const AiStepRecord& r = *file.find(id);
        if (r.type != QLatin1String("IFCSITE")) continue;
        idx.m_siteOriginMeters = placements.resolve(AiStepFile::ref(r.arg(5))).origin();
        break;
    }

    // 4. Index all product/space entities + unknown element-like classes
    QSet<QString> seenGlobalIds;
    QSet<QString> dupGids;
    QSet<QString> unknownCls;
    QHash<int, QMap<QString, QString>> psetCache;
    auto psetValues = [&](int id) -> const QMap<QString, QString>& {
        const auto it = psetCache.constFind(id);
        if (it != psetCache.constEnd()) return it.value();
        const AiStepRecord* r = file.find(id);
        const bool isSet = r && r->type == QLatin1String("IFCPROPERTYSET");
        return psetCache.insert(id, isSet ? propertySetValues(file, *r) : QMap<QString, QString>()).value();
    };
    qint64 estBytes = static_cast<qint64>(sizeof(AiIfcModelIndex));
    int counter = 0;
    int unsupportedPlacements = 0;
    bool guessedArea = false, guessedVolume = false;

    for (int id : file.order) {
        if ((++counter & 4095) == 0 && isCancelled()) return cancelled();
        const AiStepRecord& r = *file.find(id);
        for (const QString& a : r.args) estBytes += a.size() * 2 + static_cast<qint64>(sizeof(QString));
        estBytes += static_cast<qint64>(sizeof(AiStepRecord));

        const AiIfcClassKind kind = aiIfcClassKind(r.type);
        if (kind == AiIfcClassKind::Feature) continue;
        if (kind == AiIfcClassKind::SpatialStructure) {
            if (AiStepFile::ref(r.arg(6)) > 0) idx.m_diagnostics.notIndexedProducts[r.type]++;
            continue;
        }
        if (kind == AiIfcClassKind::NotProduct) {
            if (!looksLikeUnknownProduct(r)) continue;
            unknownCls.insert(r.type);
        }

        AiIfcIndexedElement item;
        item.address.fileId = idx.m_fileId;
        item.address.revisionId = idx.m_revisionId;
        item.address.stepId = id;
        item.address.globalId = AiStepFile::text(r.arg(0)).trimmed();
        item.ifcClass = r.type;
        item.name = AiStepFile::text(r.arg(2)).trimmed();
        item.description = AiStepFile::text(r.arg(3)).trimmed();
        item.objectType = AiStepFile::text(r.arg(4)).trimmed();
        item.placementStepId = AiStepFile::ref(r.arg(5));
        if (r.type == QLatin1String("IFCSPACE")) item.longName = AiStepFile::text(r.arg(7)).trimmed();
        else item.tag = AiStepFile::text(r.arg(7)).trimmed();
        item.storeyName = storeyOf(id);
        item.parentStepId = partOf.value(id);
        const AiStepRecord* type = file.find(elemType.value(id));
        item.typeStepId = type ? type->id : 0;
        if (type) item.typeName = AiStepFile::text(type->arg(2)).trimmed();
        if (item.objectType.isEmpty()) item.objectType = item.typeName;

        if (!item.address.globalId.isEmpty()) {
            if (seenGlobalIds.contains(item.address.globalId)) dupGids.insert(item.address.globalId);
            else seenGlobalIds.insert(item.address.globalId);
        }

        if (item.placementStepId > 0) {
            item.worldMatrix = placements.resolve(item.placementStepId);
            item.placementUnsupported = placements.isUnsupported(item.placementStepId);
            if (item.placementUnsupported) ++unsupportedPlacements;
            item.worldOriginMeters = item.worldMatrix.origin();
            item.localOriginOffsetMeters = {
                item.worldOriginMeters.x - idx.m_siteOriginMeters.x,
                item.worldOriginMeters.y - idx.m_siteOriginMeters.y,
                item.worldOriginMeters.z - idx.m_siteOriginMeters.z
            };
        }

        for (int tp : type ? AiStepFile::refs(type->arg(5)) : QList<int>{}) {
            const QMap<QString, QString>& kv = psetValues(tp);
            if (!kv.isEmpty()) item.typePropertySets[AiStepFile::text(file.find(tp)->arg(2)).trimmed()].insert(kv);
            item.typeProperties.insert(kv);
        }
        AiIfcQuantities quantities;
        for (int ip : elemPsets.value(id)) {
            const AiStepRecord* def = file.find(ip);
            if (!def) continue;
            if (def->type == QLatin1String("IFCELEMENTQUANTITY")) {
                quantities.addSet(file, units, *def);
                continue;
            }
            const QMap<QString, QString>& kv = psetValues(ip);
            if (!kv.isEmpty()) item.propertySets[AiStepFile::text(def->arg(2)).trimmed()].insert(kv);
            item.instanceProperties.insert(kv);
        }
        item.lengthM = quantities.lengthM;
        item.areaM2 = quantities.areaM2;
        item.volumeM3 = quantities.volumeM3;
        item.weightKg = quantities.weightKg;
        item.quantitySets = quantities.sets;
        guessedArea |= quantities.guessedAreaUnit;
        guessedVolume |= quantities.guessedVolumeUnit;

        item.voidOpeningIds = elemVoids.value(id);
        item.filledByIds = elemFills.value(id);
        item.systemNames = elemSystems.value(id);

        const int outIdx = idx.m_elements.size();
        idx.m_stepIdToIndex.insert(id, outIdx);
        if (!item.address.globalId.isEmpty()) {
            idx.m_globalIdToIndices[item.address.globalId].append(outIdx);
        }
        estBytes += static_cast<qint64>(sizeof(AiIfcIndexedElement) + item.instanceProperties.size() * 64);
        idx.m_elements.append(std::move(item));
    }
    if (unsupportedPlacements > 0) {
        idx.m_diagnostics.warnings.append(
            QStringLiteral("Привязка к сетке или трассе (IfcGridPlacement, IfcLinearPlacement) не поддерживается: положение %1 элементов неизвестно.")
                .arg(unsupportedPlacements));
    }
    if (guessedArea || guessedVolume) {
        idx.m_diagnostics.warnings.append(
            QStringLiteral("В проекте не заданы единицы %1: значения из файла приняты как м² и м³.")
                .arg(guessedArea && guessedVolume ? QStringLiteral("площади и объёма")
                                                  : (guessedArea ? QStringLiteral("площади") : QStringLiteral("объёма"))));
    }

    missingRefSet.unite(placements.missingRefs);
    idx.m_diagnostics.missingReferenceIds = missingRefSet.values();
    std::sort(idx.m_diagnostics.missingReferenceIds.begin(), idx.m_diagnostics.missingReferenceIds.end());
    idx.m_diagnostics.placementCycleIds = placements.cycles.values();
    std::sort(idx.m_diagnostics.placementCycleIds.begin(), idx.m_diagnostics.placementCycleIds.end());
    idx.m_diagnostics.duplicateGlobalIds = dupGids.values();
    idx.m_diagnostics.duplicateGlobalIds.sort();
    idx.m_diagnostics.unknownClasses = unknownCls.values();
    idx.m_diagnostics.unknownClasses.sort();
    idx.m_diagnostics.entityCount = file.records.size();
    idx.m_diagnostics.estimatedMemoryBytes = estBytes;
    idx.m_diagnostics.elapsedMs = timer.elapsed();
    idx.m_diagnostics.ok = true;
    return idx;
}

const AiIfcIndexedElement* AiIfcModelIndex::findByStepId(int stepId) const
{
    if (!m_stepIdToIndex.contains(stepId)) {
        return nullptr;
    }
    const int i = m_stepIdToIndex.value(stepId);
    return (i >= 0 && i < m_elements.size()) ? &m_elements.at(i) : nullptr;
}

QList<const AiIfcIndexedElement*> AiIfcModelIndex::findAllByGlobalId(const QString& globalId) const
{
    QList<const AiIfcIndexedElement*> out;
    for (int i : m_globalIdToIndices.value(globalId)) {
        if (i >= 0 && i < m_elements.size()) {
            out.append(&m_elements.at(i));
        }
    }
    return out;
}
