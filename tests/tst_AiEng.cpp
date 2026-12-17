#include "AiBimEngine.h"
#include "AiDwgEngine.h"
#include "AiTestFixtures.h"
#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiIfcRevisionDiffer.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

class tst_AiEng : public QObject
{
    Q_OBJECT

private slots:
    void testEng01SyntheticIfc2x3Ifc4ParitySchemaGuardAndDefects();
    void testEng02IfcModelIndexTransformsCyclesCancellationAndResourceMetrics();
    void testEng03IfcRevisionDiffRenumberingMoveDuplicatesAndDualAddresses();
};

void tst_AiEng::testEng01SyntheticIfc2x3Ifc4ParitySchemaGuardAndDefects()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifc2x3Path = QDir(tmp.path()).filePath(QStringLiteral("synth_2x3.ifc"));
    const QString ifc4Path = QDir(tmp.path()).filePath(QStringLiteral("synth_4.ifc"));
    const QString defectPath = QDir(tmp.path()).filePath(QStringLiteral("defect.ifc"));
    const QString ap214Path = QDir(tmp.path()).filePath(QStringLiteral("mech_ap214.stp"));

    QString ioErr;
    QVERIFY2(AiIfcSyntheticCorpus::writeSyntheticIfc2x3(ifc2x3Path, &ioErr), qPrintable(ioErr));
    QVERIFY2(AiIfcSyntheticCorpus::writeSyntheticIfc4(ifc4Path, &ioErr), qPrintable(ioErr));
    QVERIFY2(AiIfcSyntheticCorpus::writeDefectIfc(defectPath, &ioErr), qPrintable(ioErr));
    QVERIFY2(AiIfcSyntheticCorpus::writeMechanicalStepAp214(ap214Path, &ioErr), qPrintable(ioErr));

    // 1. Supported OpenBIM schemas vs mechanical STEP
    const AiStepSchemaInfo s2x3 = AiIfcModelIndex::inspectStepSchema(ifc2x3Path);
    QCOMPARE(s2x3.kind, AiStepSchemaKind::Ifc2x3);
    QVERIFY(s2x3.isSupportedIfc);

    const AiStepSchemaInfo s4 = AiIfcModelIndex::inspectStepSchema(ifc4Path);
    QCOMPARE(s4.kind, AiStepSchemaKind::Ifc4);
    QVERIFY(s4.isSupportedIfc);

    const AiStepSchemaInfo sMech = AiIfcModelIndex::inspectStepSchema(ap214Path);
    QCOMPARE(sMech.kind, AiStepSchemaKind::MechanicalStepUnsupported);
    QVERIFY(!sMech.isSupportedIfc);
    QCOMPARE(sMech.errorCode, QStringLiteral("mechanical_step_not_supported"));

    // C# IfcStepEngine also explicitly rejects mechanical STEP AP214
    const QJsonObject csMech = AiDwgEngine::runDwgBatch(QJsonArray{
        QJsonObject{{QStringLiteral("op"), QStringLiteral("inspect_ifc")}, {QStringLiteral("file_path"), ap214Path}}
    });
    QVERIFY(csMech.value(QStringLiteral("ok")).toBool());
    const QJsonArray csMechRes = csMech.value(QStringLiteral("result")).toObject().value(QStringLiteral("results")).toArray();
    QVERIFY(!csMechRes.isEmpty());
    QVERIFY(!csMechRes.first().toObject().value(QStringLiteral("ok")).toBool());
    QVERIFY(csMechRes.first().toObject().value(QStringLiteral("error")).toString().contains(QStringLiteral("mechanical_step_not_supported")));

    // 2. C++ vs C# inspect parity on both IFC2X3 and IFC4 synthetic fixtures
    const AiIfcParityReport p2x3 = AiIfcModelIndex::compareCppAndCSharpInspect(ifc2x3Path);
    QVERIFY2(p2x3.ok, qPrintable(p2x3.errorMessage + QStringLiteral(" ") + p2x3.discrepancies.join(QStringLiteral(","))));
    QCOMPARE(p2x3.schemaCpp, QStringLiteral("IFC2X3"));
    QCOMPARE(p2x3.storeyCountCpp, 2);
    QCOMPARE(p2x3.elementCountCpp, 3);
    QCOMPARE(p2x3.spaceCountCpp, 1);

    const AiIfcParityReport p4 = AiIfcModelIndex::compareCppAndCSharpInspect(ifc4Path);
    QVERIFY2(p4.ok, qPrintable(p4.errorMessage + QStringLiteral(" ") + p4.discrepancies.join(QStringLiteral(","))));
    QCOMPARE(p4.schemaCpp, QStringLiteral("IFC4"));
    QCOMPARE(p4.storeyCountCpp, 2);
    QCOMPARE(p4.elementCountCpp, 3);
    QCOMPARE(p4.spaceCountCpp, 1);

    // 3. Defect IFC reports duplicate GlobalId in C++ entrance audit
    const QJsonObject defAudit = AiBimEngine::auditIfcModel(QJsonObject{{QStringLiteral("file_path"), defectPath}});
    QVERIFY(defAudit.value(QStringLiteral("ok")).toBool());
    bool foundDupIssue = false;
    for (const QJsonValue& iv : defAudit.value(QStringLiteral("result")).toObject().value(QStringLiteral("issues")).toArray()) {
        if (iv.toObject().value(QStringLiteral("code")).toString() == QStringLiteral("duplicate_global_id")) {
            foundDupIssue = true;
        }
    }
    QVERIFY(foundDupIssue);
}

void tst_AiEng::testEng02IfcModelIndexTransformsCyclesCancellationAndResourceMetrics()
{
    // 1. Golden coordinate transforms from ENGINEERING.md (order sensitivity, mm->m, X-reflection, distant origin)
    const AiVec3d pt{1.0, 0.0, 0.0};
    const AiMat4d rotThenTrans = AiMat4d::multiply(AiMat4d::translation(10.0, 0.0, 0.0), AiMat4d::rotationZ(90.0));
    const AiVec3d r1 = rotThenTrans.transformPoint(pt);
    QVERIFY(std::abs(r1.x - 10.0) < 1e-6);
    QVERIFY(std::abs(r1.y - 1.0) < 1e-6);
    QVERIFY(std::abs(r1.z) < 1e-6);

    const AiMat4d transThenRot = AiMat4d::multiply(AiMat4d::rotationZ(90.0), AiMat4d::translation(10.0, 0.0, 0.0));
    const AiVec3d r2 = transThenRot.transformPoint(pt);
    QVERIFY(std::abs(r2.x - 0.0) < 1e-6);
    QVERIFY(std::abs(r2.y - 11.0) < 1e-6);
    QVERIFY(std::abs(r1.x - r2.x) > 5.0);

    const AiVec3d reflected = AiMat4d::reflectionX().transformPoint(pt);
    QVERIFY(std::abs(reflected.x + 1.0) < 1e-6);

    // 2. Indexed IFC with mm->m conversion, rotated nested placement, distant site origin,
    //    type vs instance properties, void/fill relationships, and a placement cycle
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifcPath = QDir(tmp.path()).filePath(QStringLiteral("eng02_transform_cycle.ifc"));
    {
        QFile f(ifcPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(
            "ISO-10303-21;\n"
            "HEADER;\nFILE_DESCRIPTION(('CoordTest'),'2;1');\n"
            "FILE_NAME('t.ifc','2026-01-01',(''),(''),'','','');\n"
            "FILE_SCHEMA(('IFC4'));\nENDSEC;\n"
            "DATA;\n"
            "#1=IFCPROJECT('0000000000000000000401',$,'P',$,$,$,$,$,#2);\n"
            "#2=IFCUNITASSIGNMENT((#3));\n"
            "#3=IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);\n"
            "#4=IFCCARTESIANPOINT((500000000.,6000000000.,0.));\n" // 500,000 m, 6,000,000 m
            "#5=IFCCARTESIANPOINT((10000.,0.,0.));\n"              // 10 m along rotated parent X -> 0, 10 in parent? Wait:
            "#6=IFCCARTESIANPOINT((1000.,0.,0.));\n"               // 1 m
            "#7=IFCDIRECTION((0.,0.,1.));\n"
            "#8=IFCDIRECTION((0.,1.,0.));\n"                       // +90 deg Z rotation
            "#9=IFCAXIS2PLACEMENT3D(#4,$,$);\n"
            "#10=IFCLOCALPLACEMENT($,#9);\n"                       // Site at distant origin (500km, 6000km, 0)
            "#11=IFCSITE('0000000000000000000402',$,'Site',$,$,#10,$,$,.ELEMENT.,$,$,$,$,$);\n"
            "#12=IFCAXIS2PLACEMENT3D(#5,#7,#8);\n"                 // +10m along X, rotated +90 deg Z
            "#13=IFCLOCALPLACEMENT(#10,#12);\n"
            "#14=IFCAXIS2PLACEMENT3D(#6,$,$);\n"                   // +1m local X (becomes +1m world Y!)
            "#15=IFCLOCALPLACEMENT(#13,#14);\n"
            "#20=IFCWALLTYPE('0000000000000000000403',$,'WT',$,$,(#30),$,$,$,.STANDARD.);\n"
            "#21=IFCWALL('0000000000000000000404',$,'WallRot',$,'WT',#15,$,$,.STANDARD.);\n"
            "#22=IFCOPENINGELEMENT('0000000000000000000405',$,'Open',$,$,#15,$,$,.OPENING.);\n"
            "#23=IFCRELVOIDSELEMENT('0000000000000000000406',$,$,$,#21,#22);\n"
            "#30=IFCPROPERTYSET('0000000000000000000407',$,'Pset_Type',$,(#31,#32));\n"
            "#31=IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('EI 30'),$);\n"
            "#32=IFCPROPERTYSINGLEVALUE('Material',$,IFCLABEL('Brick'),$);\n"
            "#33=IFCPROPERTYSET('0000000000000000000408',$,'Pset_Inst',$,(#34));\n"
            "#34=IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('EI 90'),$);\n" // instance overrides type!
            "#35=IFCRELDEFINESBYPROPERTIES('0000000000000000000409',$,$,$,(#21),#33);\n"
            "#36=IFCRELDEFINESBYTYPE('0000000000000000000410',$,$,$,(#21),#20);\n"
            "#80=IFCLOCALPLACEMENT(#81,#14);\n"                    // Cycle #80 <-> #81
            "#81=IFCLOCALPLACEMENT(#80,#14);\n"
            "#82=IFCCOLUMN('0000000000000000000411',$,'ColCycle',$,$,#80,$,$,.COLUMN.);\n"
            "ENDSEC;\nEND-ISO-10303-21;\n");
    }

    AiIfcLoadOptions opts;
    opts.fileId = QStringLiteral("f-eng02");
    opts.revisionId = QStringLiteral("r-1");
    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcPath, opts);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));
    QVERIFY(std::abs(idx.lengthToMeters() - 0.001) < 1e-9);
    QVERIFY(!idx.diagnostics().placementCycleIds.isEmpty());

    const AiIfcIndexedElement* wall = idx.findByStepId(21);
    QVERIFY(wall != nullptr);
    QCOMPARE(wall->address.fileId, QStringLiteral("f-eng02"));
    QCOMPARE(wall->address.revisionId, QStringLiteral("r-1"));
    QVERIFY(wall->voidOpeningIds.contains(22));
    // Distant site (500000, 6000000, 0) + (10, 0, 0) + rotated(1, 0, 0) = (500010, 6000001, 0)
    QVERIFY(std::abs(wall->localOriginOffsetMeters.x - 10.0) < 1e-6);
    QVERIFY(std::abs(wall->localOriginOffsetMeters.y - 1.0) < 1e-6);
    QVERIFY(std::abs(wall->worldOriginMeters.x - 500010.0) < 1e-4);
    QVERIFY(std::abs(wall->worldOriginMeters.y - 6000001.0) < 1e-4);

    // Instance property overrides type property while inheriting type-only property
    const QMap<QString, QString> effProps = wall->effectiveProperties();
    QCOMPARE(effProps.value(QStringLiteral("FireRating")), QStringLiteral("EI 90"));
    QCOMPARE(effProps.value(QStringLiteral("Material")), QStringLiteral("Brick"));

    // 3. Large synthetic IFC (~5000 entities): resource measurement + maxEntities cap + cancellation
    const QString bigIfcPath = QDir(tmp.path()).filePath(QStringLiteral("eng02_large.ifc"));
    {
        QFile bf(bigIfcPath);
        QVERIFY(bf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        bf.write("ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('Large'),'2;1');\n"
                 "FILE_NAME('big.ifc','2026-01-01',(''),(''),'','','');\n"
                 "FILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n"
                 "#1=IFCPROJECT('0000000000000000000001',$,'Big',$,$,$,$,$,#2);\n"
                 "#2=IFCUNITASSIGNMENT((#3));\n#3=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n");
        for (int i = 10; i < 5010; ++i) {
            bf.write(QStringLiteral("#%1=IFCWALL('BIG_WALL_%2',$,'W%1',$,$,$,$,$,.STANDARD.);\n")
                         .arg(i)
                         .arg(i, 13, 10, QLatin1Char('0'))
                         .toUtf8());
        }
        bf.write("ENDSEC;\nEND-ISO-10303-21;\n");
    }

    const AiIfcModelIndex bigFull = AiIfcModelIndex::loadFromFile(bigIfcPath);
    QVERIFY(bigFull.isOk());
    QCOMPARE(bigFull.elements().size(), 5000);
    QVERIFY(bigFull.diagnostics().estimatedMemoryBytes > 100000);

    AiIfcLoadOptions capOpts;
    capOpts.maxEntities = 100;
    const AiIfcModelIndex bigCapped = AiIfcModelIndex::loadFromFile(bigIfcPath, capOpts);
    QVERIFY(bigCapped.isOk());
    QVERIFY(bigCapped.diagnostics().partialParse);
    QVERIFY(bigCapped.diagnostics().entityLimitHit);
    QVERIFY(bigCapped.elements().size() <= 100);

    AiIfcLoadOptions cancelOpts;
    cancelOpts.shouldCancel = []() { return true; };
    const AiIfcModelIndex cancelledIdx = AiIfcModelIndex::loadFromFile(bigIfcPath, cancelOpts);
    QVERIFY(!cancelledIdx.isOk());
    QVERIFY(cancelledIdx.diagnostics().cancelled);
    QCOMPARE(cancelledIdx.diagnostics().errorCode, QStringLiteral("cancelled"));
}

void tst_AiEng::testEng03IfcRevisionDiffRenumberingMoveDuplicatesAndDualAddresses()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    auto writeRevFile = [&](const QString& name, const QByteArray& content) -> QString {
        const QString path = QDir(tmp.path()).filePath(name);
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return {};
        }
        f.write(content);
        return path;
    };

    const QString basePath = QDir(tmp.path()).filePath(QStringLiteral("eng03_base.ifc"));
    QString ioErr;
    QVERIFY2(AiIfcSyntheticCorpus::writeSyntheticIfc4(basePath, &ioErr), qPrintable(ioErr));

    QFile baseFile(basePath);
    QVERIFY(baseFile.open(QIODevice::ReadOnly));
    QString renumberedText = QString::fromUtf8(baseFile.readAll());
    renumberedText.replace(QRegularExpression(QStringLiteral("#(\\d+)")),
                           QStringLiteral("#9\\1"));
    const QString renumPath = writeRevFile(QStringLiteral("eng03_renumbered.ifc"), renumberedText.toUtf8());
    QVERIFY(!renumPath.isEmpty());

    AiIfcLoadOptions optOld;
    optOld.fileId = QStringLiteral("f-eng03");
    optOld.revisionId = QStringLiteral("rev-1");
    const AiIfcModelIndex baseIdx = AiIfcModelIndex::loadFromFile(basePath, optOld);
    QVERIFY2(baseIdx.isOk(), qPrintable(baseIdx.diagnostics().errorMessage));

    AiIfcLoadOptions optRenum;
    optRenum.fileId = QStringLiteral("f-eng03");
    optRenum.revisionId = QStringLiteral("rev-1-renum");
    const AiIfcModelIndex renumIdx = AiIfcModelIndex::loadFromFile(renumPath, optRenum);
    QVERIFY2(renumIdx.isOk(), qPrintable(renumIdx.diagnostics().errorMessage));

    // 1. Pure STEP #id renumbering produces ZERO semantic changes
    const AiIfcDiffReport renumDiff = AiIfcRevisionDiffer::compare(baseIdx, renumIdx);
    QVERIFY2(renumDiff.ok, qPrintable(renumDiff.errorMessage));
    QCOMPARE(renumDiff.entries.size(), 0);
    QCOMPARE(renumDiff.addedCount, 0);
    QCOMPARE(renumDiff.removedCount, 0);
    QCOMPARE(renumDiff.movedCount, 0);
    QVERIFY(renumDiff.matchedCount >= 3);
    QCOMPARE(renumDiff.unchangedCount, renumDiff.matchedCount);
    QCOMPARE(renumDiff.stepRenumberedCount, renumDiff.matchedCount);

    // 2. Semantic revision diff across GlobalId with added, removed, moved, storey/type/prop/qty changes
    const QByteArray rev1Ifc =
        "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('DiffRev1'),'2;1');\n"
        "FILE_NAME('rev1.ifc','2026-01-01',(''),(''),'','','');\n"
        "FILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n"
        "#1=IFCPROJECT('0000000000000000000500',$,'P',$,$,$,$,$,#2);\n"
        "#2=IFCUNITASSIGNMENT((#3));\n"
        "#3=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
        "#10=IFCCARTESIANPOINT((0.,0.,0.));\n"
        "#11=IFCAXIS2PLACEMENT3D(#10,$,$);\n"
        "#12=IFCLOCALPLACEMENT($,#11);\n"
        "#13=IFCBUILDING('0000000000000000000501',$,'B',$,$,#12,$,$,.ELEMENT.,$,$,$);\n"
        "#14=IFCBUILDINGSTOREY('0000000000000000000502',$,'L1',$,$,#12,$,$,.ELEMENT.,0.);\n"
        "#15=IFCBUILDINGSTOREY('0000000000000000000503',$,'L2',$,$,#12,$,$,.ELEMENT.,3.5);\n"
        "#16=IFCCARTESIANPOINT((2.,0.,0.));\n"
        "#17=IFCAXIS2PLACEMENT3D(#16,$,$);\n"
        "#18=IFCLOCALPLACEMENT(#12,#17);\n"
        "#19=IFCWALLTYPE('0000000000000000000504',$,'Wall-150',$,$,$,$,$,$,.STANDARD.);\n"
        "#20=IFCWALLTYPE('0000000000000000000505',$,'Wall-250',$,$,$,$,$,$,.STANDARD.);\n"
        "#30=IFCWALL('GID_MOVE_0000000000001',$,'MovedWall',$,'Wall-150',#18,$,$,.STANDARD.);\n"
        "#31=IFCWALL('GID_REM_00000000000002',$,'RemovedWall',$,'Wall-150',#12,$,$,.STANDARD.);\n"
        "#32=IFCWALL('GID_META_0000000000003',$,'MetaWall',$,'Wall-150',#12,$,$,.STANDARD.);\n"
        "#40=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000510',$,$,$,(#30,#31,#32),#14);\n"
        "#41=IFCRELDEFINESBYTYPE('0000000000000000000511',$,$,$,(#30,#31,#32),#19);\n"
        "#42=IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('EI 60'),$);\n"
        "#43=IFCPROPERTYSET('0000000000000000000512',$,'Pset_WallCommon',$,(#42));\n"
        "#44=IFCRELDEFINESBYPROPERTIES('0000000000000000000513',$,$,$,(#32),#43);\n"
        "#45=IFCQUANTITYVOLUME('NetVolume',$,$,1.500,$);\n"
        "#46=IFCELEMENTQUANTITY('0000000000000000000514',$,'BaseQuantities',$,$,(#45));\n"
        "#47=IFCRELDEFINESBYPROPERTIES('0000000000000000000515',$,$,$,(#32),#46);\n"
        "ENDSEC;\nEND-ISO-10303-21;\n";

    const QByteArray rev2Ifc =
        "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('DiffRev2'),'2;1');\n"
        "FILE_NAME('rev2.ifc','2026-01-02',(''),(''),'','','');\n"
        "FILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n"
        "#1=IFCPROJECT('0000000000000000000500',$,'P',$,$,$,$,$,#2);\n"
        "#2=IFCUNITASSIGNMENT((#3));\n"
        "#3=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
        "#10=IFCCARTESIANPOINT((0.,0.,0.));\n"
        "#11=IFCAXIS2PLACEMENT3D(#10,$,$);\n"
        "#12=IFCLOCALPLACEMENT($,#11);\n"
        "#13=IFCBUILDING('0000000000000000000501',$,'B',$,$,#12,$,$,.ELEMENT.,$,$,$);\n"
        "#14=IFCBUILDINGSTOREY('0000000000000000000502',$,'L1',$,$,#12,$,$,.ELEMENT.,0.);\n"
        "#15=IFCBUILDINGSTOREY('0000000000000000000503',$,'L2',$,$,#12,$,$,.ELEMENT.,3.5);\n"
        "#116=IFCCARTESIANPOINT((3.25,0.,0.));\n" // Moved by +1.25 m
        "#117=IFCAXIS2PLACEMENT3D(#116,$,$);\n"
        "#118=IFCLOCALPLACEMENT(#12,#117);\n"
        "#19=IFCWALLTYPE('0000000000000000000504',$,'Wall-150',$,$,$,$,$,$,.STANDARD.);\n"
        "#20=IFCWALLTYPE('0000000000000000000505',$,'Wall-250',$,$,$,$,$,$,.STANDARD.);\n"
        "#130=IFCWALL('GID_MOVE_0000000000001',$,'MovedWall',$,'Wall-150',#118,$,$,.STANDARD.);\n"
        "#132=IFCWALL('GID_META_0000000000003',$,'MetaWall',$,'Wall-250',#12,$,$,.STANDARD.);\n"
        "#133=IFCWALL('GID_ADD_00000000000004',$,'AddedWall',$,'Wall-250',#12,$,$,.STANDARD.);\n"
        "#134=IFCCOLUMN('GID_DUP_00000000000005',$,'DupA',$,$,#12,$,$,.COLUMN.);\n"
        "#135=IFCCOLUMN('GID_DUP_00000000000005',$,'DupB',$,$,#12,$,$,.COLUMN.);\n"
        "#40=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000510',$,$,$,(#130,#133),#14);\n"
        "#41=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000516',$,$,$,(#132),#15);\n" // Storey L1->L2
        "#42=IFCRELDEFINESBYTYPE('0000000000000000000511',$,$,$,(#130),#19);\n"
        "#43=IFCRELDEFINESBYTYPE('0000000000000000000517',$,$,$,(#132,#133),#20);\n"       // Type Wall-150->Wall-250
        "#44=IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('EI 90'),$);\n"                 // EI 60->EI 90
        "#45=IFCPROPERTYSET('0000000000000000000512',$,'Pset_WallCommon',$,(#44));\n"
        "#46=IFCRELDEFINESBYPROPERTIES('0000000000000000000513',$,$,$,(#132),#45);\n"
        "#47=IFCQUANTITYVOLUME('NetVolume',$,$,2.750,$);\n"                                 // 1.500->2.750
        "#48=IFCELEMENTQUANTITY('0000000000000000000514',$,'BaseQuantities',$,$,(#47));\n"
        "#49=IFCRELDEFINESBYPROPERTIES('0000000000000000000515',$,$,$,(#132),#48);\n"
        "ENDSEC;\nEND-ISO-10303-21;\n";

    const QString rev1Path = writeRevFile(QStringLiteral("eng03_r1.ifc"), rev1Ifc);
    const QString rev2Path = writeRevFile(QStringLiteral("eng03_r2.ifc"), rev2Ifc);
    QVERIFY(!rev1Path.isEmpty() && !rev2Path.isEmpty());

    AiIfcLoadOptions r1Opts{QStringLiteral("file-1"), QStringLiteral("r1")};
    AiIfcLoadOptions r2Opts{QStringLiteral("file-1"), QStringLiteral("r2")};
    const AiIfcModelIndex idx1 = AiIfcModelIndex::loadFromFile(rev1Path, r1Opts);
    const AiIfcModelIndex idx2 = AiIfcModelIndex::loadFromFile(rev2Path, r2Opts);
    QVERIFY2(idx1.isOk() && idx2.isOk(), qPrintable(idx1.diagnostics().errorMessage + idx2.diagnostics().errorMessage));

    const AiIfcDiffReport diff = AiIfcRevisionDiffer::compare(idx1, idx2);
    QVERIFY2(diff.ok, qPrintable(diff.errorMessage));
    QCOMPARE(diff.addedCount, 1);
    QCOMPARE(diff.removedCount, 1);
    QCOMPARE(diff.movedCount, 1);
    QCOMPARE(diff.storeyChangedCount, 1);
    QCOMPARE(diff.typeChangedCount, 1);
    QCOMPARE(diff.propertyChangedCount, 1);
    QCOMPARE(diff.quantityChangedCount, 1);

    const AiIfcDiffEntry* movedEntry = nullptr;
    const AiIfcDiffEntry* metaEntry = nullptr;
    for (const AiIfcDiffEntry& e : diff.entries) {
        if (e.globalId == QStringLiteral("GID_MOVE_0000000000001")) {
            movedEntry = &e;
        } else if (e.globalId == QStringLiteral("GID_META_0000000000003")) {
            metaEntry = &e;
        }
    }
    QVERIFY(movedEntry != nullptr);
    QVERIFY(movedEntry->changeKinds.contains(AiIfcDiffChangeKind::Moved));
    QVERIFY(std::abs(movedEntry->moveDistanceMeters - 1.25) < 1e-6);
    QVERIFY(movedEntry->hasOldAddress && movedEntry->hasNewAddress);
    QCOMPARE(movedEntry->oldAddress.fileId, QStringLiteral("file-1"));
    QCOMPARE(movedEntry->oldAddress.revisionId, QStringLiteral("r1"));
    QCOMPARE(movedEntry->oldAddress.stepId, 30);
    QCOMPARE(movedEntry->newAddress.revisionId, QStringLiteral("r2"));
    QCOMPARE(movedEntry->newAddress.stepId, 130);

    QVERIFY(metaEntry != nullptr);
    QVERIFY(metaEntry->changeKinds.contains(AiIfcDiffChangeKind::StoreyChanged));
    QVERIFY(metaEntry->changeKinds.contains(AiIfcDiffChangeKind::TypeChanged));
    QVERIFY(metaEntry->changeKinds.contains(AiIfcDiffChangeKind::PropertyChanged));
    QVERIFY(metaEntry->changeKinds.contains(AiIfcDiffChangeKind::QuantityChanged));
    QCOMPARE(metaEntry->oldStorey, QStringLiteral("L1"));
    QCOMPARE(metaEntry->newStorey, QStringLiteral("L2"));
    QCOMPARE(metaEntry->oldType, QStringLiteral("Wall-150"));
    QCOMPARE(metaEntry->newType, QStringLiteral("Wall-250"));

    // 3. Duplicate GlobalId warning records all conflicting STEP IDs without overwrite
    bool foundDupWarn = false;
    for (const AiIfcIdentityWarning& w : diff.identityWarnings) {
        if (w.code == QStringLiteral("duplicate_global_id") &&
            w.globalId == QStringLiteral("GID_DUP_00000000000005")) {
            foundDupWarn = true;
            QVERIFY(w.stepIds.contains(134));
            QVERIFY(w.stepIds.contains(135));
        }
    }
    QVERIFY(foundDupWarn);

    // 4. Unloaded/invalid revision returns ok=false
    const AiIfcModelIndex emptyIdx;
    const AiIfcDiffReport invalidDiff = AiIfcRevisionDiffer::compare(emptyIdx, idx2);
    QVERIFY(!invalidDiff.ok);
    QVERIFY(!invalidDiff.errorMessage.isEmpty());
}

QTEST_MAIN(tst_AiEng)
#include "tst_AiEng.moc"
