#include "engineering/AiIfcModelIndex.h"
#include "AiBimEngine.h"
#include "AiDwgEngine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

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

} // namespace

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

AiStepSchemaInfo AiIfcModelIndex::inspectStepSchema(const QString& filePath)
{
    AiStepSchemaInfo info;
    QFile f(filePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        info.kind = AiStepSchemaKind::UnknownSchema;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("file_not_found");
        info.diagnosticMessage = QStringLiteral("Cannot open STEP/IFC file '%1'").arg(filePath);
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
        info.diagnosticMessage = QStringLiteral("FILE_SCHEMA header missing in '%1'").arg(filePath);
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
            "Schema '%1' is a mechanical CAD STEP schema, not supported OpenBIM IFC").arg(info.rawSchema);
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
        info.diagnosticMessage = QStringLiteral("Unrecognized STEP/IFC schema '%1'").arg(info.rawSchema);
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
