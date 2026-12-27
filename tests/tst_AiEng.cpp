#include "AiAgentService.h"
#include "AiBimEngine.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiReconciliationEngine.h"
#include "AiTestFixtures.h"
#include "AiToolAccessPolicy.h"
#include "AiToolCancellation.h"
#include "engineering/AiBcfIssueExporter.h"
#include "engineering/AiCalcRegistry.h"
#include "engineering/AiEngineeringSolver.h"
#include "engineering/AiCrossSourceLinker.h"
#include "engineering/AiIfc2dSlicer.h"
#include "engineering/AiIfc3dSceneRenderer.h"
#include "engineering/AiIfcBuilder.h"
#include "engineering/AiIfcGeometryProvider.h"
#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiParametric3dEngine.h"
#include "engineering/AiIfcRevisionDiffer.h"
#include "engineering/AiIncrementalDisciplineRegister.h"
#include "engineering/AiMepGraphCalcVerifier.h"
#include "engineering/AiMepGraphExtractor.h"
#include "engineering/AiSpatialClashEngine.h"
#include "engineering/AiStepExchange.h"
#include "twin/AiBuildingIr.h"

#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

class tst_AiEng : public QObject
{
    Q_OBJECT

private slots:
    void testStepReaderAgreesWithOpenCascade_data();
    void testStepReaderAgreesWithOpenCascade();
    void testStepReaderSaysWhatItCouldNotRead_data();
    void testStepReaderSaysWhatItCouldNotRead();
    void testStepReaderReportsEveryCutFile();
    void testStepReaderScalesAndMirrorsMappedBodies();
    void testEng01SyntheticIfc2x3Ifc4ParitySchemaGuardAndDefects();
    void testEng02IfcModelIndexTransformsCyclesCancellationAndResourceMetrics();
    void testEng03IfcRevisionDiffRenumberingMoveDuplicatesAndDualAddresses();
    void testEng04IfcGeometryExtrusionOpeningCutMappedReuseAndUnsupportedGuard();
    void testIfcSolidShapesHaveExactVolumes();
    void testEng05CalcRegistryUnifiedProfilesProvenanceAndIncompleteInputGuard();
    void testEng06CrossSourceReconciliationProvenanceXrefDedupAndStaleCheck();
    void testEng07SpatialClash3DVsSeparatedZTouchUnknownElevationAndCoordMismatch();
    void testEng08MepGraphExtractionCrossingGuardDoubleLineAndLengthBreakdown();
    void testEng09MepGraphCalcVerificationToleranceNormFreshnessAndProtocol();
    void testEng10IncrementalRegisterMatchesFullRunAndPreservesRemarks();
    void testEng11InfoRequirementCheckerUnhandledRulesAndBcfZipRoundtrip();
    void testBim3d01IfcBuilderFromTwinAuditGeometryAndClashRoundtrip();
    void testBim3d02Ifc2dSlicingPlansSectionsFacadesToDwg();
    void testBim3d03Ifc3dHeadlessMultiViewVisionRenderer();
    void testBim3d04OptionalStepIgesCliAdapterMockAndMissingGuard();
    void testOrch01DeterministicCalculatorsThermalEomHydraulicAndPreliminaryStructural();
    void testGableRoof3dIfcPrismAndRenderer();
    void testUniversal3dGeometryPrimitivesAndZeroHeuristicRenderer();
    void testZBufferOcclusionNoPopThroughAndExactHitTest();
    void testIfc4IndexedPolyCurveConcaveSmallScaleAndStyledColors();
    void testReadDocumentContentTextual3dFormats();
    void testIfcPolygonalFaceSetAndCompactMechanicalSlicing();
    void testBuildCad3dParametricAndScriptAdapters();
    void testW312EngineeringSolverLinearRootUnitsAndSandbox();
    void testMaterialNames_data();
    void testMaterialNames();
    void testMaterialOverridesAndMass();
    void testRegistryInputReading_data();
    void testRegistryInputReading();
    void testSimpleCalcModes_data();
    void testSimpleCalcModes();
    void testNotebookStrictness_data();
    void testNotebookStrictness();
    void testNotebookRecursionAndLimits();
    void testW313NormativeCalcsAndEngineeringToolWiring();
    void testW317Native3dCsgHlrSlabOpeningsAndHipRoof();
    void testS301AutoZoomIssuesOnA1Sheet();
    void testS302DynamicBlockReconciliation();
    void testS304MaterialCatalogAndMassPropertiesInTitleBlock();
    void testS305NativeStepAp214AndAssemblyMates();
    void testS306Mechanical2dSectionHatchCenterlinesAndZeroCollisions();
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

void tst_AiEng::testEng05CalcRegistryUnifiedProfilesProvenanceAndIncompleteInputGuard()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    // 1. Unified profiles parity across all 3 standard profiles
    AiCalcProfile profGost, profPue, profNec;
    QVERIFY(AiCalcRegistry::resolveProfile(QStringLiteral("gost_32144_2013"), &profGost));
    QVERIFY(AiCalcRegistry::resolveProfile(QStringLiteral("pue_legacy_380"), &profPue));
    QVERIFY(AiCalcRegistry::resolveProfile(QStringLiteral("nec_us_480"), &profNec));
    // ГОСТ 32144-2013, п. 4.2.2: стандартное номинальное напряжение низковольтных сетей 220/380 В.
    QCOMPARE(profGost.threePhaseVoltageV, 380.0);
    QCOMPARE(profGost.singlePhaseVoltageV, 220.0);
    // 230/400 В задаёт ГОСТ 29322-2014 (IEC 60038); это профиль по умолчанию.
    AiCalcProfile profIec;
    QVERIFY(AiCalcRegistry::resolveProfile(QString(), &profIec));
    QCOMPARE(profIec.id, QStringLiteral("gost_29322_2014"));
    QCOMPARE(profIec.threePhaseVoltageV, 400.0);
    QCOMPARE(profIec.singlePhaseVoltageV, 230.0);
    QCOMPARE(profPue.threePhaseVoltageV, 380.0);
    QCOMPARE(profPue.singlePhaseVoltageV, 220.0);
    QCOMPARE(profNec.threePhaseVoltageV, 480.0);
    QCOMPARE(profNec.singlePhaseVoltageV, 120.0);
    QCOMPARE(profGost.rhoCuOhmMm2PerM, 0.0175);
    QCOMPARE(profGost.rhoAlOhmMm2PerM, 0.0282);
    QVERIFY(AiCalcRegistry::listProcedures().size() >= 4);

    // 2. Golden calculations + INT01 unit conversion (L_mm = 50000 -> 50 m) + provenance + warnings
    const AiCalcResult dropGost = AiCalcRegistry::execute(
        QStringLiteral("voltage_drop"),
        QJsonObject{
            {QStringLiteral("L_mm"), 50000.0},
            {QStringLiteral("S_mm2"), 10.0},
            {QStringLiteral("I_a"), 25.0},
            {QStringLiteral("phases"), 3},
            {QStringLiteral("cos_phi"), 1.0},
            {QStringLiteral("material"), QStringLiteral("cu")}
        },
        QStringLiteral("gost_32144_2013"),
        {{QStringLiteral("L_m"), QStringLiteral("model_extracted")}});
    QVERIFY2(dropGost.ok, qPrintable(dropGost.errorMessage));
    QCOMPARE(dropGost.status, AiCalcStatus::Ok);
    QCOMPARE(dropGost.procedureVersion, QStringLiteral("1.0.0"));
    QCOMPARE(dropGost.calcProfileId, QStringLiteral("gost_32144_2013"));
    QVERIFY(!dropGost.methodologySource.isEmpty());
    QVERIFY(!dropGost.roundingRule.isEmpty());

    bool foundExtractedL = false;
    bool foundDefaultU = false;
    for (const AiCalcInputValue& iv : dropGost.resolvedInputs) {
        if (iv.name == QStringLiteral("L_m") && iv.source == QStringLiteral("model_extracted") && std::abs(iv.value - 50.0) < 1e-6) {
            foundExtractedL = true;
        }
        if (iv.name == QStringLiteral("U_v") && iv.source == QStringLiteral("profile_default") && std::abs(iv.value - 380.0) < 1e-6) {
            foundDefaultU = true;
        }
    }
    QVERIFY(foundExtractedL);
    QVERIFY(foundDefaultU);
    QVERIFY(dropGost.outputs.value(QStringLiteral("dU_percent")) > 0.0);

    // High voltage drop triggers >5% warning
    const AiCalcResult highDrop = AiCalcRegistry::execute(
        QStringLiteral("voltage_drop"),
        QJsonObject{
            {QStringLiteral("L_m"), 400.0},
            {QStringLiteral("S_mm2"), 2.5},
            {QStringLiteral("I_a"), 25.0},
            {QStringLiteral("phases"), 1},
            {QStringLiteral("material"), QStringLiteral("al")}
        },
        QStringLiteral("gost_32144_2013"));
    QVERIFY(highDrop.ok);
    QVERIFY(highDrop.outputs.value(QStringLiteral("dU_percent")) > 5.0);
    QVERIFY(!highDrop.warnings.isEmpty());

    // 3. Negative guards: incomplete / out-of-domain / contradictory / unknown NEVER emit numeric outputs
    const AiCalcResult incomplete = AiCalcRegistry::execute(
        QStringLiteral("voltage_drop"),
        QJsonObject{{QStringLiteral("L_m"), 50.0}},
        QStringLiteral("gost_32144_2013"));
    QVERIFY(!incomplete.ok);
    QCOMPARE(incomplete.status, AiCalcStatus::IncompleteInputs);
    QVERIFY(incomplete.outputs.isEmpty());
    QVERIFY(incomplete.missingInputs.contains(QStringLiteral("S_mm2")));

    const AiCalcResult outDom = AiCalcRegistry::execute(
        QStringLiteral("voltage_drop"),
        QJsonObject{{QStringLiteral("L_m"), 50.0}, {QStringLiteral("S_mm2"), 10.0}, {QStringLiteral("I_a"), 10.0}, {QStringLiteral("phases"), 2}},
        QStringLiteral("gost_32144_2013"));
    QVERIFY(!outDom.ok);
    QCOMPARE(outDom.status, AiCalcStatus::OutOfDomain);
    QVERIFY(outDom.outputs.isEmpty());

    const AiCalcResult contra = AiCalcRegistry::execute(
        QStringLiteral("voltage_drop"),
        QJsonObject{{QStringLiteral("L_m"), 50.0}, {QStringLiteral("S_mm2"), 10.0}, {QStringLiteral("I_a"), 10.0}, {QStringLiteral("P_kw"), 50.0}},
        QStringLiteral("gost_32144_2013"));
    QVERIFY(!contra.ok);
    QCOMPARE(contra.status, AiCalcStatus::ContradictoryInputs);
    QVERIFY(contra.outputs.isEmpty());

    const AiCalcResult unkProc = AiCalcRegistry::execute(QStringLiteral("no_such_calc"), QJsonObject{});
    QVERIFY(!unkProc.ok);
    QCOMPARE(unkProc.status, AiCalcStatus::UnknownProcedure);
    QVERIFY(unkProc.outputs.isEmpty());

    const AiCalcResult unkProf = AiCalcRegistry::execute(
        QStringLiteral("three_phase_current"),
        QJsonObject{{QStringLiteral("P_kw"), 10.0}},
        QStringLiteral("no_such_profile"));
    QVERIFY(!unkProf.ok);
    QCOMPARE(unkProf.status, AiCalcStatus::UnknownProfile);
    QVERIFY(unkProf.outputs.isEmpty());

    // 4. AiEngineeringTools backward compatibility & profile selection
    const QJsonObject legacyTool = AiEngineeringTools::engineeringCalc(QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("formula")},
        {QStringLiteral("formula"), QStringLiteral("three_phase_current")},
        {QStringLiteral("P_kw"), 15.0}
    });
    QVERIFY(legacyTool.value(QStringLiteral("ok")).toBool());
    const QJsonObject legacyRes = legacyTool.value(QStringLiteral("result")).toObject();
    QCOMPARE(legacyRes.value(QStringLiteral("U_v")).toDouble(), 380.0);
    QCOMPARE(legacyRes.value(QStringLiteral("calc_profile")).toString(), QStringLiteral("pue_legacy_380"));

    const QJsonObject gostTool = AiEngineeringTools::engineeringCalc(QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("formula")},
        {QStringLiteral("formula"), QStringLiteral("three_phase_current")},
        {QStringLiteral("calc_profile"), QStringLiteral("gost_32144_2013")},
        {QStringLiteral("P_kw"), 15.0}
    });
    QVERIFY(gostTool.value(QStringLiteral("ok")).toBool());
    const QJsonObject gostRes = gostTool.value(QStringLiteral("result")).toObject();
    QCOMPARE(gostRes.value(QStringLiteral("U_v")).toDouble(), 380.0); // ГОСТ 32144-2013, п. 4.2.2
    QCOMPARE(gostRes.value(QStringLiteral("calc_profile")).toString(), QStringLiteral("gost_32144_2013"));

    // 5. Cross-engine C++ AiCalcRegistry vs C# MepNetworkAnalyzer parity on identical electrical line
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString dwgPath = QDir(tmp.path()).filePath(QStringLiteral("eng05_parity.dwg"));
    const QJsonObject built = AiDwgEngine::runDwgBatch(QJsonArray{
        QJsonObject{
            {QStringLiteral("op"), QStringLiteral("build_drawing")},
            {QStringLiteral("output_path"), dwgPath},
            {QStringLiteral("scale"), QStringLiteral("1:100")},
            {QStringLiteral("entities"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("polyline")},
                    {QStringLiteral("layer"), QStringLiteral("ЭОМ_Кабели")},
                    {QStringLiteral("points"), QJsonArray{
                        QJsonArray{0, 0},
                        QJsonArray{50000, 0}
                    }}
                }
            }}
        }
    });
    QVERIFY2(built.value(QStringLiteral("ok")).toBool(), qPrintable(built.value(QStringLiteral("error")).toString()));

    for (const QString& profId : {QStringLiteral("gost_29322_2014"), QStringLiteral("gost_32144_2013"), QStringLiteral("pue_legacy_380")}) {
        const QJsonObject mepCall = AiDwgEngine::analyzeMepNetwork(QJsonObject{
            {QStringLiteral("file_path"), dwgPath},
            {QStringLiteral("mode"), QStringLiteral("electrical")},
            {QStringLiteral("phases"), 3},
            {QStringLiteral("power_kw"), 15.0},
            {QStringLiteral("reserve_factor"), 1.0},
            {QStringLiteral("conductor"), QStringLiteral("Cu")},
            {QStringLiteral("calc_profile"), profId},
            {QStringLiteral("also_render_preview"), false}
        });
        QVERIFY2(mepCall.value(QStringLiteral("ok")).toBool(), qPrintable(mepCall.value(QStringLiteral("error")).toString()));
        const QJsonObject mepRes = mepCall.value(QStringLiteral("result")).toObject();
        QCOMPARE(mepRes.value(QStringLiteral("calc_profile")).toString(), profId);
        const QJsonArray branches = mepRes.value(QStringLiteral("branches")).toArray();
        QCOMPARE(branches.size(), 1);
        const QJsonObject br = branches.first().toObject();
        const double csSectionMm2 = br.value(QStringLiteral("section_mm2")).toDouble();
        const double csDropPct = br.value(QStringLiteral("voltage_drop_pct")).toDouble();
        const double csVoltageV = mepRes.value(QStringLiteral("voltage_v")).toDouble();

        const AiCalcResult cppRes = AiCalcRegistry::execute(
            QStringLiteral("voltage_drop"),
            QJsonObject{
                {QStringLiteral("L_m"), 50.0},
                {QStringLiteral("S_mm2"), csSectionMm2},
                {QStringLiteral("P_kw"), 15.0},
                {QStringLiteral("phases"), 3},
                {QStringLiteral("material"), QStringLiteral("cu")}
            },
            profId);
        QVERIFY2(cppRes.ok, qPrintable(cppRes.errorMessage));
        QCOMPARE(cppRes.calcProfileId, profId);
        double cppUv = 0.0;
        for (const AiCalcInputValue& iv : cppRes.resolvedInputs) {
            if (iv.name == QStringLiteral("U_v")) cppUv = iv.value;
        }
        QCOMPARE(cppUv, csVoltageV);
        QVERIFY(std::abs(cppRes.outputs.value(QStringLiteral("dU_percent")) - csDropPct) <= 0.01);
    }
}

void tst_AiEng::testIfcSolidShapesHaveExactVolumes()
{
    // Every body as one IfcBuildingElementProxy; the expected volume follows from the dimensions by hand.
    constexpr double pi = 3.14159265358979323846;
    struct Case { const char *name; const char *item; double volume; };
    const Case cases[] = {
        {"tapered", "IFCEXTRUDEDAREASOLIDTAPERED(#100,$,#5,3.,#101)", 7.0},                    // frustum 2x2 -> 1x1, h 3: 3/3 (4+1+2)
        {"revolved 90", "IFCREVOLVEDAREASOLID(#102,$,#110,90.)", 1.0 * (pi / 2.0) * 3.0},      // Pappus: A R angle, degrees
        {"revolved full", "IFCREVOLVEDAREASOLID(#102,$,#110,360.)", 1.0 * 2.0 * pi * 3.0},
        {"swept disk", "IFCSWEPTDISKSOLID(#111,0.1,0.05,$,$)", pi * (0.01 - 0.0025) * 5.0},
        {"I shape", "IFCEXTRUDEDAREASOLID(#103,$,#5,2.)", 2.0 * 0.0106},
        {"I shape with fillets", "IFCEXTRUDEDAREASOLID(#104,$,#5,2.)", 2.0 * (0.0106 + 4.0 * 0.0001 * (1.0 - pi / 4.0))},
        {"hollow circle", "IFCEXTRUDEDAREASOLID(#105,$,#5,2.)", 2.0 * pi * (0.25 - 0.16)},
        {"ellipse", "IFCEXTRUDEDAREASOLID(#106,$,#5,2.)", 2.0 * pi * 2.0 * 1.0},
        {"trapezium", "IFCEXTRUDEDAREASOLID(#107,$,#5,2.)", 2.0 * 0.5 * (3.0 + 1.0) * 2.0},
        {"L shape", "IFCEXTRUDEDAREASOLID(#108,$,#5,2.)", 2.0 * (0.1 * 0.01 + 0.07 * 0.01)},
        {"scaled profile", "IFCEXTRUDEDAREASOLID(#109,$,#5,1.)", 16.0},                        // 2x2 scaled twice
        {"half disc", "IFCEXTRUDEDAREASOLID(#125,$,#5,1.)", pi / 2.0},
        {"block minus cylinder", "IFCBOOLEANRESULT(.DIFFERENCE.,#130,#131)", 1.0 - pi * 0.0625},
        {"block and cylinder", "IFCBOOLEANRESULT(.INTERSECTION.,#130,#131)", pi * 0.0625},
        {"cone", "IFCRIGHTCIRCULARCONE(#6,3.,1.)", pi},
        {"sphere", "IFCSPHERE(#6,1.)", 4.0 / 3.0 * pi},
        {"pyramid", "IFCRECTANGULARPYRAMID(#6,2.,3.,4.)", 8.0},
        {"bounded half space", "IFCBOOLEANCLIPPINGRESULT(.DIFFERENCE.,#132,#133)", 10.0},      // 4x1x3 minus 2x1x1
        {"chain of clippings", "IFCBOOLEANCLIPPINGRESULT(.DIFFERENCE.,#134,#133)", 6.0},       // first cut at z = 2 -> 8, then 2x1x1
        {"brep with a cavity", "IFCFACETEDBREPWITHVOIDS(#200,(#300))", 7.0},
    };
    QByteArray data =
        "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION((''),'2;1');\nFILE_NAME('','',(''),(''),'','','');\nFILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n"
        "#1=IFCPROJECT('0000000000000000000600',$,'P',$,$,$,$,$,#2);\n#2=IFCUNITASSIGNMENT((#3,#7));\n#3=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
        "#4=IFCCARTESIANPOINT((0.,0.,0.));\n#5=IFCDIRECTION((0.,0.,1.));\n#6=IFCAXIS2PLACEMENT3D(#4,$,$);\n"
        "#7=IFCCONVERSIONBASEDUNIT($,.PLANEANGLEUNIT.,'DEGREE',#8);\n#8=IFCMEASUREWITHUNIT(IFCPLANEANGLEMEASURE(0.0174532925199433),#9);\n"
        "#9=IFCSIUNIT(*,.PLANEANGLEUNIT.,$,.RADIAN.);\n"
        "#100=IFCRECTANGLEPROFILEDEF(.AREA.,$,$,2.,2.);\n#101=IFCRECTANGLEPROFILEDEF(.AREA.,$,$,1.,1.);\n"
        "#102=IFCRECTANGLEPROFILEDEF(.AREA.,$,#112,1.,1.);\n#112=IFCAXIS2PLACEMENT2D(#113,$);\n#113=IFCCARTESIANPOINT((3.,0.));\n"
        "#110=IFCAXIS1PLACEMENT(#4,#114);\n#114=IFCDIRECTION((0.,1.,0.));\n"
        "#111=IFCPOLYLINE((#4,#115,#116));\n#115=IFCCARTESIANPOINT((2.,0.,0.));\n#116=IFCCARTESIANPOINT((2.,3.,0.));\n"
        "#103=IFCISHAPEPROFILEDEF(.AREA.,$,$,0.2,0.3,0.01,0.02,$,$,$);\n#104=IFCISHAPEPROFILEDEF(.AREA.,$,$,0.2,0.3,0.01,0.02,0.01,$,$);\n"
        "#105=IFCCIRCLEHOLLOWPROFILEDEF(.AREA.,$,$,0.5,0.1);\n#106=IFCELLIPSEPROFILEDEF(.AREA.,$,$,2.,1.);\n"
        "#107=IFCTRAPEZIUMPROFILEDEF(.AREA.,$,$,3.,1.,2.,0.5);\n#108=IFCLSHAPEPROFILEDEF(.AREA.,$,$,0.08,0.1,0.01,$,$,$);\n"
        "#109=IFCDERIVEDPROFILEDEF(.AREA.,$,#100,#117,$);\n#117=IFCCARTESIANTRANSFORMATIONOPERATOR2D($,$,#118,2.);\n#118=IFCCARTESIANPOINT((0.,0.));\n"
        "#120=IFCCIRCLE(#121,1.);\n#121=IFCAXIS2PLACEMENT2D(#118,$);\n"
        "#122=IFCTRIMMEDCURVE(#120,(IFCPARAMETERVALUE(0.)),(IFCPARAMETERVALUE(180.)),.T.,.PARAMETER.);\n"
        "#123=IFCPOLYLINE((#126,#127));\n#126=IFCCARTESIANPOINT((-1.,0.));\n#127=IFCCARTESIANPOINT((1.,0.));\n"
        "#124=IFCCOMPOSITECURVE((#128,#129),.F.);\n#128=IFCCOMPOSITECURVESEGMENT(.CONTINUOUS.,.T.,#122);\n#129=IFCCOMPOSITECURVESEGMENT(.CONTINUOUS.,.T.,#123);\n"
        "#125=IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,$,#124);\n"
        "#130=IFCBLOCK(#6,1.,1.,1.);\n#131=IFCRIGHTCIRCULARCYLINDER(#135,3.,0.25);\n#135=IFCAXIS2PLACEMENT3D(#136,$,$);\n#136=IFCCARTESIANPOINT((0.5,0.5,-1.));\n"
        "#132=IFCBLOCK(#6,4.,1.,3.);\n#133=IFCPOLYGONALBOUNDEDHALFSPACE(#137,.F.,#6,#139);\n#137=IFCPLANE(#138);\n"
        "#138=IFCAXIS2PLACEMENT3D(#140,$,$);\n#140=IFCCARTESIANPOINT((0.,0.,2.));\n"
        "#139=IFCPOLYLINE((#118,#141,#142,#143,#118));\n#141=IFCCARTESIANPOINT((2.,0.));\n#142=IFCCARTESIANPOINT((2.,1.));\n#143=IFCCARTESIANPOINT((0.,1.));\n"
        "#134=IFCBOOLEANCLIPPINGRESULT(.DIFFERENCE.,#132,#144);\n#144=IFCHALFSPACESOLID(#145,.T.);\n#145=IFCPLANE(#146);\n"
        "#146=IFCAXIS2PLACEMENT3D(#147,$,$);\n#147=IFCCARTESIANPOINT((0.,0.,1.));\n";
    // Two cubes as closed shells: 2 m, and 1 m inside it.
    const auto cube = [&data](int id, double lo, double hi) {
        const int faces[6][4] = {{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {2, 3, 7, 6}, {3, 0, 4, 7}, {1, 2, 6, 5}};
        for (int i = 0; i < 8; ++i) {
            const double x = i == 1 || i == 2 || i == 5 || i == 6 ? hi : lo, y = i == 2 || i == 3 || i == 6 || i == 7 ? hi : lo, z = i > 3 ? hi : lo;
            data += QStringLiteral("#%1=IFCCARTESIANPOINT((%2,%3,%4));\n").arg(id + 1 + i).arg(x, 0, 'f', 2).arg(y, 0, 'f', 2).arg(z, 0, 'f', 2).toLatin1();
        }
        QStringList refs;
        for (int f = 0; f < 6; ++f) {
            data += QStringLiteral("#%1=IFCPOLYLOOP((#%2,#%3,#%4,#%5));\n").arg(id + 20 + f).arg(id + 1 + faces[f][0]).arg(id + 1 + faces[f][1])
                        .arg(id + 1 + faces[f][2]).arg(id + 1 + faces[f][3]).toLatin1();
            data += QStringLiteral("#%1=IFCFACEOUTERBOUND(#%2,.T.);\n#%3=IFCFACE((#%1));\n").arg(id + 30 + f).arg(id + 20 + f).arg(id + 40 + f).toLatin1();
            refs << QStringLiteral("#%1").arg(id + 40 + f);
        }
        data += QStringLiteral("#%1=IFCCLOSEDSHELL((%2));\n").arg(id).arg(refs.join(QLatin1Char(','))).toLatin1();
    };
    cube(200, 0.0, 2.0);
    cube(300, 0.5, 1.5);
    int id = 1000;
    for (const Case &c : cases) {
        data += QStringLiteral("#%1=%2;\n#%3=IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#%1));\n#%4=IFCPRODUCTDEFINITIONSHAPE($,$,(#%3));\n"
                               "#%5=IFCBUILDINGELEMENTPROXY('00000000000000000%1',$,'%6',$,$,$,#%4,$,$);\n")
                    .arg(id).arg(QLatin1String(c.item)).arg(id + 1).arg(id + 2).arg(id + 3).arg(QLatin1String(c.name)).toLatin1();
        id += 10;
    }
    // A 4 x 0.3 x 3 wall made of two layers, with a round opening of radius 0.5 on the wall itself.
    data += "#2000=IFCWALL('0000000000000000002000',$,'Layered',$,$,$,$,$,$);\n"
            "#2001=IFCBLOCK(#6,4.,0.1,3.);\n#2002=IFCSHAPEREPRESENTATION($,'Body','CSG',(#2001));\n#2003=IFCPRODUCTDEFINITIONSHAPE($,$,(#2002));\n"
            "#2004=IFCBUILDINGELEMENTPART('0000000000000000002004',$,'Layer 1',$,$,$,#2003,$,$);\n"
            "#2005=IFCBLOCK(#2010,4.,0.2,3.);\n#2006=IFCSHAPEREPRESENTATION($,'Body','CSG',(#2005));\n#2007=IFCPRODUCTDEFINITIONSHAPE($,$,(#2006));\n"
            "#2008=IFCBUILDINGELEMENTPART('0000000000000000002008',$,'Layer 2',$,$,$,#2007,$,$);\n"
            "#2009=IFCRELAGGREGATES('0000000000000000002009',$,$,$,#2000,(#2004,#2008));\n"
            "#2010=IFCAXIS2PLACEMENT3D(#2011,$,$);\n#2011=IFCCARTESIANPOINT((0.,0.1,0.));\n"
            "#2020=IFCRIGHTCIRCULARCYLINDER(#2021,1.,0.5);\n#2021=IFCAXIS2PLACEMENT3D(#2022,#114,$);\n#2022=IFCCARTESIANPOINT((2.,-0.5,1.5));\n"
            "#2023=IFCSHAPEREPRESENTATION($,'Body','CSG',(#2020));\n#2024=IFCPRODUCTDEFINITIONSHAPE($,$,(#2023));\n"
            "#2025=IFCOPENINGELEMENT('0000000000000000002025',$,'Hole',$,$,$,#2024,$,$);\n"
            "#2026=IFCRELVOIDSELEMENT('0000000000000000002026',$,$,$,#2000,#2025);\n";
    data += "ENDSEC;\nEND-ISO-10303-21;\n";

    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("shapes.ifc"));
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(data);
    f.close();
    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(path);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));
    const AiIfcGeometryProviderReport rep = AiIfcGeometryProvider::extractFromIfcFile(path, idx);
    QVERIFY2(rep.ok, qPrintable(rep.errorMessage));
    QVERIFY2(rep.warnings().isEmpty(), qPrintable(rep.warnings().join(QLatin1Char('\n'))));
    id = 1003;
    for (const Case &c : cases) {
        const AiIfcElementGeometry *g = rep.findByStepId(id);
        QVERIFY(g);
        QVERIFY2(std::abs(g->netVolumeM3 - c.volume) < 1e-6,
                 qPrintable(QStringLiteral("%1: %2, expected %3 (%4)").arg(QLatin1String(c.name)).arg(g->netVolumeM3).arg(c.volume).arg(g->approximationNote)));
        QVERIFY(g->hasSolid);
        id += 10;
    }
    const AiIfcElementGeometry *l1 = rep.findByStepId(2004), *l2 = rep.findByStepId(2008);
    QVERIFY(l1 && l2);
    QVERIFY(std::abs(l1->netVolumeM3 - 0.1 * (12.0 - pi * 0.25)) < 1e-6);
    QVERIFY(std::abs(l2->netVolumeM3 - 0.2 * (12.0 - pi * 0.25)) < 1e-6);
    // The hole is a hole, not its bounding box: the corner of the box is wall.
    QVERIFY(!AiIfcGeometryProvider::isPointInsideElementSolid(*l1, AiVec3d{2.0, 0.05, 1.9}));
    QVERIFY(AiIfcGeometryProvider::isPointInsideElementSolid(*l1, AiVec3d{2.45, 0.05, 1.95}));
}

void tst_AiEng::testEng04IfcGeometryExtrusionOpeningCutMappedReuseAndUnsupportedGuard()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifcPath = QDir(tmp.path()).filePath(QStringLiteral("eng04_geom.ifc"));
    {
        QFile f(ifcPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(
            "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('GeomTest'),'2;1');\n"
            "FILE_NAME('g.ifc','2026-01-01',(''),(''),'','','');\n"
            "FILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n"
            "#1=IFCPROJECT('0000000000000000000600',$,'P',$,$,$,$,$,#2);\n"
            "#2=IFCUNITASSIGNMENT((#3));\n"
            "#3=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
            "#4=IFCCARTESIANPOINT((0.,0.,0.));\n"
            "#5=IFCDIRECTION((0.,0.,1.));\n"
            "#6=IFCDIRECTION((1.,0.,0.));\n"
            "#7=IFCAXIS2PLACEMENT3D(#4,#5,#6);\n"
            "#8=IFCLOCALPLACEMENT($,#7);\n"
            "#9=IFCBUILDINGSTOREY('0000000000000000000601',$,'L1',$,$,#8,$,$,.ELEMENT.,0.);\n"
            // Wall: centered at (5.0, 0.15, 0), 10.0 x 0.3 x 3.0 m -> X:[0,10], Y:[0,0.3], Z:[0,3], gross=9.0 m3
            "#10=IFCCARTESIANPOINT((5.,0.15,0.));\n"
            "#11=IFCAXIS2PLACEMENT3D(#10,#5,#6);\n"
            "#12=IFCLOCALPLACEMENT(#8,#11);\n"
            "#13=IFCRECTANGLEPROFILEDEF(.AREA.,'WProf',$,10.0,0.3);\n"
            "#14=IFCEXTRUDEDAREASOLID(#13,#7,#5,3.0);\n"
            "#15=IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#14));\n"
            "#16=IFCPRODUCTDEFINITIONSHAPE($,$,(#15));\n"
            "#17=IFCWALL('GID_GEOM_WALL_00000001',$,'Wall-1',$,$,#12,#16,'W1',.STANDARD.);\n"
            // Opening inside wall at (3.0, 0.15, 0), 1.0 x 0.3 x 2.1 m -> X:[2.5,3.5], Y:[0,0.3], Z:[0,2.1], cut=0.63 m3
            "#20=IFCCARTESIANPOINT((3.,0.15,0.));\n"
            "#21=IFCAXIS2PLACEMENT3D(#20,#5,#6);\n"
            "#22=IFCLOCALPLACEMENT(#8,#21);\n"
            "#23=IFCRECTANGLEPROFILEDEF(.AREA.,'OProf',$,1.0,0.3);\n"
            "#24=IFCEXTRUDEDAREASOLID(#23,#7,#5,2.1);\n"
            "#25=IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#24));\n"
            "#26=IFCPRODUCTDEFINITIONSHAPE($,$,(#25));\n"
            "#27=IFCOPENINGELEMENT('GID_GEOM_OPEN_00000002',$,'DoorVoid',$,$,#22,#26,'O1',.OPENING.);\n"
            "#28=IFCRELVOIDSELEMENT('0000000000000000000602',$,$,$,#17,#27);\n"
            // Mapped columns sharing RepresentationMap #31
            "#30=IFCRECTANGLEPROFILEDEF(.AREA.,'CProf',$,0.4,0.4);\n"
            "#31=IFCEXTRUDEDAREASOLID(#30,#7,#5,3.2);\n"
            "#32=IFCSHAPEREPRESENTATION($,'Body','SweptSolid',(#31));\n"
            "#33=IFCREPRESENTATIONMAP(#7,#32);\n"
            "#34=IFCMAPPEDITEM(#33,$);\n"
            "#35=IFCSHAPEREPRESENTATION($,'Body','MappedRepresentation',(#34));\n"
            "#36=IFCPRODUCTDEFINITIONSHAPE($,$,(#35));\n"
            "#37=IFCCARTESIANPOINT((12.,0.,0.));\n"
            "#38=IFCLOCALPLACEMENT(#8,#39);\n"
            "#39=IFCAXIS2PLACEMENT3D(#37,#5,#6);\n"
            "#40=IFCCOLUMN('GID_GEOM_COL_000000003',$,'Col-A',$,$,#38,#36,'C1',.COLUMN.);\n"
            "#41=IFCCARTESIANPOINT((16.,0.,0.));\n"
            "#42=IFCAXIS2PLACEMENT3D(#41,#5,#6);\n"
            "#43=IFCLOCALPLACEMENT(#8,#42);\n"
            "#44=IFCSHAPEREPRESENTATION($,'Body','MappedRepresentation',(#34));\n"
            "#45=IFCPRODUCTDEFINITIONSHAPE($,$,(#44));\n"
            "#46=IFCCOLUMN('GID_GEOM_COL_000000004',$,'Col-B',$,$,#43,#45,'C2',.COLUMN.);\n"
            // Approximated BoundingBox element
            "#50=IFCBOUNDINGBOX(#4,2.0,1.0,1.5);\n"
            "#51=IFCSHAPEREPRESENTATION($,'Body','BoundingBox',(#50));\n"
            "#52=IFCPRODUCTDEFINITIONSHAPE($,$,(#51));\n"
            "#53=IFCFURNISHINGELEMENT('GID_GEOM_BBOX_00000005',$,'BoxObj',$,$,#8,#52,'B1',.NOTDEFINED.);\n"
            // Unsupported AdvancedBrep element
            "#60=IFCADVANCEDBREP($);\n"
            "#61=IFCSHAPEREPRESENTATION($,'Body','AdvancedBrep',(#60));\n"
            "#62=IFCPRODUCTDEFINITIONSHAPE($,$,(#61));\n"
            "#63=IFCBUILDINGELEMENTPROXY('GID_GEOM_UNSUP_0000006',$,'CustomBrep',$,$,#8,#62,'U1',.ELEMENT.);\n"
            "ENDSEC;\nEND-ISO-10303-21;\n");
    }

    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcPath);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));

    const AiIfcGeometryProviderReport rep = AiIfcGeometryProvider::extractFromIfcFile(ifcPath, idx);
    QVERIFY2(rep.ok, qPrintable(rep.errorMessage));
    QCOMPARE(rep.exactCount, 3);
    QCOMPARE(rep.approximatedCount, 1);
    QCOMPARE(rep.unsupportedCount, 1);
    QCOMPARE(rep.mappedReuseCount, 2);
    QCOMPARE(rep.openingsSubtractedCount, 1);

    // 1. Opening subtraction: void inside wall is NOT solid; solid wall body IS solid
    const AiIfcElementGeometry* wall = rep.findByGlobalId(QStringLiteral("GID_GEOM_WALL_00000001"));
    QVERIFY(wall != nullptr);
    QCOMPARE(wall->accuracy, AiIfcGeometryAccuracy::ExactSubset);
    QVERIFY(std::abs(wall->grossVolumeM3 - 9.0) < 1e-4);
    QVERIFY(std::abs(wall->openingsVolumeM3 - 0.63) < 1e-4);
    QVERIFY(std::abs(wall->netVolumeM3 - 8.37) < 1e-4);
    QVERIFY(!AiIfcGeometryProvider::isPointInsideElementSolid(*wall, AiVec3d{3.0, 0.15, 1.0}));
    QVERIFY(AiIfcGeometryProvider::isPointInsideElementSolid(*wall, AiVec3d{8.0, 0.15, 1.5}));

    // 2. Mapped item reuse
    const AiIfcElementGeometry* colA = rep.findByGlobalId(QStringLiteral("GID_GEOM_COL_000000003"));
    const AiIfcElementGeometry* colB = rep.findByGlobalId(QStringLiteral("GID_GEOM_COL_000000004"));
    QVERIFY(colA != nullptr && colB != nullptr);
    QVERIFY(colA->isMappedReuse && colB->isMappedReuse);
    QCOMPARE(colA->mappedSourceStepId, 33);
    QCOMPARE(colB->mappedSourceStepId, 33);
    QVERIFY(std::abs(colA->worldBounds.min.x - 11.8) < 1e-4);
    QVERIFY(std::abs(colB->worldBounds.min.x - 15.8) < 1e-4);

    // 3. Approximated vs Unsupported representations explicitly tagged
    const AiIfcElementGeometry* bboxObj = rep.findByGlobalId(QStringLiteral("GID_GEOM_BBOX_00000005"));
    QVERIFY(bboxObj != nullptr);
    QCOMPARE(bboxObj->accuracy, AiIfcGeometryAccuracy::ApproximatedBounding);
    QVERIFY(!bboxObj->approximationNote.isEmpty());

    const AiIfcElementGeometry* unsupObj = rep.findByGlobalId(QStringLiteral("GID_GEOM_UNSUP_0000006"));
    QVERIFY(unsupObj != nullptr);
    QCOMPARE(unsupObj->accuracy, AiIfcGeometryAccuracy::UnsupportedRepresentation);
    QVERIFY(unsupObj->hasFallbackPlacementMarker);
    QVERIFY(!AiIfcGeometryProvider::isPointInsideElementSolid(*unsupObj, AiVec3d{0.0, 0.0, 0.0}));

    // 4. Industrial coverage assessment includes both built-in and external trade-offs
    const QJsonObject assess = rep.industrialCoverageAssessment();
    QVERIFY(assess.contains(QStringLiteral("builtin_subset_provider")));
    QVERIFY(assess.contains(QStringLiteral("external_library_option")));
    QVERIFY(assess.value(QStringLiteral("external_library_option")).toObject().value(QStringLiteral("upgrade_recommended")).toBool());
}

void tst_AiEng::testEng06CrossSourceReconciliationProvenanceXrefDedupAndStaleCheck()
{
    AiCrossSourceLinkConfig cfg;
    cfg.aliasDictionary.insert(QStringLiteral("щиток щр-1"), QStringLiteral("PANEL-SHR-1"));
    cfg.confirmedMappings.append(AiConfirmedLinkMapping{
        QStringLiteral("pdf_frag_01"), QStringLiteral("PANEL-SHR-1"), QStringLiteral("pdf-r1"), QStringLiteral("lead_eng")
    });
    // Ambiguous mapping for amb_inst -> two distinct targets
    cfg.confirmedMappings.append(AiConfirmedLinkMapping{
        QStringLiteral("amb_inst"), QStringLiteral("PANEL-SHR-1"), QStringLiteral("r1"), QStringLiteral("eng1")
    });
    cfg.confirmedMappings.append(AiConfirmedLinkMapping{
        QStringLiteral("amb_inst"), QStringLiteral("PANEL-SHR-2"), QStringLiteral("r1"), QStringLiteral("eng2")
    });
    cfg.expectedRevisionsBySourceId.insert(QStringLiteral("ifc_main"), QStringLiteral("r1"));
    cfg.expectedRevisionsBySourceId.insert(QStringLiteral("dwg_plan"), QStringLiteral("r2")); // r1 record -> stale

    QList<AiCrossSourceRecord> records{
        AiCrossSourceRecord{AiSourceKind::IfcElement, QStringLiteral("ifc_main"), QStringLiteral("r1"),
                            QStringLiteral("GID_PANEL_1"), QStringLiteral("PANEL-SHR-1"), QStringLiteral("Panel SHR-1"), 2.0, QStringLiteral("pcs"), false, {}},
        AiCrossSourceRecord{AiSourceKind::DwgBlockInsert, QStringLiteral("dwg_plan"), QStringLiteral("r1"),
                            QStringLiteral("dwg_h_101"), QString(), QStringLiteral("Щиток ЩР-1"), 1.0, QStringLiteral("pcs"), false, {}},
        AiCrossSourceRecord{AiSourceKind::DwgBlockInsert, QStringLiteral("dwg_plan"), QStringLiteral("r1"),
                            QStringLiteral("dwg_h_102"), QString(), QStringLiteral("Щиток ЩР-1"), 1.0, QStringLiteral("pcs"), false, {}},
        // Duplicate of dwg_h_102 must NOT be double counted
        AiCrossSourceRecord{AiSourceKind::DwgBlockInsert, QStringLiteral("dwg_plan"), QStringLiteral("r1"),
                            QStringLiteral("dwg_h_102"), QString(), QStringLiteral("Щиток ЩР-1"), 1.0, QStringLiteral("pcs"), false, {}},
        // XRef mirror of active ifc_main/dwg_plan must NOT be double counted
        AiCrossSourceRecord{AiSourceKind::DwgBlockInsert, QStringLiteral("dwg_sheet_xref"), QStringLiteral("r1"),
                            QStringLiteral("xref_h_901"), QStringLiteral("PANEL-SHR-1"), QStringLiteral("Panel SHR-1"), 2.0, QStringLiteral("pcs"), true, QStringLiteral("dwg_plan")},
        AiCrossSourceRecord{AiSourceKind::XlsxRow, QStringLiteral("spec_xlsx"), QStringLiteral("r1"),
                            QStringLiteral("Spec!R5"), QStringLiteral("PANEL-SHR-1"), QStringLiteral("ЩР-1"), 2.0, QStringLiteral("pcs"), false, {}},
        AiCrossSourceRecord{AiSourceKind::PdfFragment, QStringLiteral("spec_pdf"), QStringLiteral("pdf-r1"),
                            QStringLiteral("pdf_frag_01"), QString(), QStringLiteral("Шкаф силовой"), 2.0, QStringLiteral("pcs"), false, {}},
        AiCrossSourceRecord{AiSourceKind::XlsxRow, QStringLiteral("spec_xlsx"), QStringLiteral("r1"),
                            QStringLiteral("amb_inst"), QString(), QStringLiteral("Unknown"), 5.0, QStringLiteral("pcs"), false, {}},
        AiCrossSourceRecord{AiSourceKind::PdfFragment, QStringLiteral("spec_pdf"), QStringLiteral("pdf-r1"),
                            QStringLiteral("unmapped_01"), QString(), QStringLiteral("Неизвестный прибор"), 1.0, QStringLiteral("pcs"), false, {}}
    };

    const AiCrossSourceReconcileReport rep = AiCrossSourceLinker::reconcile(records, cfg);
    QVERIFY2(rep.ok, qPrintable(rep.errorMessage));
    QCOMPARE(rep.unmatchedRecords.size(), 1);

    const AiCrossSourcePositionReport* pos = rep.findPosition(QStringLiteral("PANEL-SHR-1"));
    QVERIFY(pos != nullptr);
    QCOMPARE(pos->ifcTotal, 2.0);
    QCOMPARE(pos->dwgTotal, 2.0);
    QCOMPARE(pos->xlsxTotal, 2.0);
    QCOMPARE(pos->pdfTotal, 2.0);
    QCOMPARE(pos->reconciledQuantity, 2.0);
    QVERIFY(!pos->hasQuantityMismatch);
    QCOMPARE(pos->excludedDuplicateCount, 1);
    QCOMPARE(pos->excludedXrefMirrorCount, 1);
    QVERIFY(pos->hasStaleBinding);
    QVERIFY(pos->hasAmbiguity);
    QVERIFY(rep.staleBindingCount >= 1);
    QVERIFY(rep.ambiguityCount >= 1);

    bool sawDupExclusion = false;
    bool sawXrefExclusion = false;
    bool sawAmbExclusion = false;
    for (const AiQuantityExplanationItem& item : pos->provenance) {
        if (!item.includedInTotal && item.reason == QStringLiteral("excluded_duplicate_instance")) sawDupExclusion = true;
        if (!item.includedInTotal && item.reason == QStringLiteral("excluded_xref_already_counted")) sawXrefExclusion = true;
        if (!item.includedInTotal && item.reason == QStringLiteral("excluded_ambiguous_mapping")) sawAmbExclusion = true;
    }
    QVERIFY(sawDupExclusion);
    QVERIFY(sawXrefExclusion);
    QVERIFY(sawAmbExclusion);
}

void tst_AiEng::testEng07SpatialClash3DVsSeparatedZTouchUnknownElevationAndCoordMismatch()
{
    auto box = [](double minX, double minY, double minZ, double maxX, double maxY, double maxZ) {
        AiAabb3d b;
        b.valid = true;
        b.min = {minX, minY, minZ};
        b.max = {maxX, maxY, maxZ};
        return b;
    };

    // Case 1: XY overlap separated in Z (duct Z=[2.8, 3.2] vs slab Z=[0.0, 0.3]) -> NoClashSeparatedZ (false)
    const AiSpatialElement ductHigh{
        QStringLiteral("DUCT-01"), QStringLiteral("OV"), QStringLiteral("Duct Z=3m"),
        QStringLiteral("PROJECT_LOCAL_M"), box(1.0, 1.0, 2.8, 6.0, 1.5, 3.2), true, {}
    };
    const AiSpatialElement slabLow{
        QStringLiteral("SLAB-01"), QStringLiteral("KR"), QStringLiteral("Floor Slab"),
        QStringLiteral("PROJECT_LOCAL_M"), box(0.0, 0.0, 0.0, 8.0, 6.0, 0.3), true, {}
    };

    // Case 2: Hard 3D clash (zone X=[10..18]: duct Z=[2.1, 2.5] vs beam Z=[2.2, 2.7])
    const AiSpatialElement beamHit{
        QStringLiteral("BEAM-01"), QStringLiteral("KR"), QStringLiteral("Beam B1"),
        QStringLiteral("PROJECT_LOCAL_M"), box(12.0, 0.5, 2.2, 12.4, 3.0, 2.7), true, {}
    };
    const AiSpatialElement ductHit{
        QStringLiteral("DUCT-02"), QStringLiteral("OV"), QStringLiteral("Duct Clash"),
        QStringLiteral("PROJECT_LOCAL_M"), box(11.0, 1.2, 2.1, 15.0, 1.6, 2.5), true, {}
    };

    // Case 3: Duct passing through an explicit wall void opening (zone X=[20..28]) -> zero clash
    const AiAabb3d wallVoid = box(22.8, 0.0, 2.0, 23.2, 0.3, 2.6);
    const AiSpatialElement wallWithVoid{
        QStringLiteral("WALL-VOID"), QStringLiteral("AR"), QStringLiteral("Wall with void"),
        QStringLiteral("PROJECT_LOCAL_M"), box(20.0, 0.0, 0.0, 26.0, 0.3, 3.0), true, {wallVoid}
    };
    const AiSpatialElement ductThroughVoid{
        QStringLiteral("DUCT-PASS"), QStringLiteral("OV"), QStringLiteral("Duct through opening"),
        QStringLiteral("PROJECT_LOCAL_M"), box(22.9, -1.0, 2.1, 23.1, 2.0, 2.4), true, {}
    };

    // Case 4: Exact face touch (zone X=[30..38]: Z=2.500 touching Z=2.500) -> ConfirmedTouchContact
    const AiSpatialElement ductTouch{
        QStringLiteral("DUCT-TOUCH"), QStringLiteral("OV"), QStringLiteral("Duct Touch"),
        QStringLiteral("PROJECT_LOCAL_M"), box(30.0, 1.0, 2.5, 31.0, 1.5, 2.9), true, {}
    };
    const AiSpatialElement beamTouch{
        QStringLiteral("BEAM-TOUCH"), QStringLiteral("KR"), QStringLiteral("Beam Touch"),
        QStringLiteral("PROJECT_LOCAL_M"), box(30.2, 0.5, 2.1, 30.6, 2.0, 2.5), true, {}
    };

    // Case 5: Unknown Z (2D plan element, zone X=[40..48]) -> CandidateUnknownElevation
    const AiSpatialElement plan2dPipe{
        QStringLiteral("PIPE-2D"), QStringLiteral("VK"), QStringLiteral("2D Pipe"),
        QStringLiteral("PROJECT_LOCAL_M"), box(40.0, 1.0, 0.0, 45.0, 1.2, 0.0), false, {}
    };
    const AiSpatialElement colAt40{
        QStringLiteral("COL-20"), QStringLiteral("KR"), QStringLiteral("Column"),
        QStringLiteral("PROJECT_LOCAL_M"), box(42.0, 0.9, 0.0, 42.4, 1.3, 3.2), true, {}
    };

    // Case 6: Mismatched coordinate systems -> CoordinateSystemMismatch
    const AiSpatialElement mskWall{
        QStringLiteral("WALL-MSK"), QStringLiteral("AR"), QStringLiteral("Wall MSK77"),
        QStringLiteral("MSK_77"), box(1.0, 1.0, 0.0, 2.0, 2.0, 3.0), true, {}
    };

    const QList<AiSpatialElement> discA{ductHigh, ductHit, ductThroughVoid, ductTouch, plan2dPipe};
    const QList<AiSpatialElement> discB{slabLow, beamHit, wallWithVoid, beamTouch, colAt40, mskWall};
    AiSpatialClashOptions opts;
    opts.contactToleranceMeters = 1e-3;
    opts.clearanceMeters = 0.0;
    const AiSpatialClashReport rep = AiSpatialClashEngine::checkDisciplines(discA, discB, opts);
    QVERIFY2(rep.ok, qPrintable(rep.errorMessage));
    QCOMPARE(rep.separatedZCount, 1);
    QCOMPARE(rep.confirmedHardClashCount, 1);
    QCOMPARE(rep.confirmedTouchCount, 1);
    QCOMPARE(rep.unknownElevationCount, 1);
    QVERIFY(rep.coordinateMismatchCount >= 1);

    auto findPair = [&](const QString& aId, const QString& bId) -> const AiSpatialClashFinding* {
        for (const AiSpatialClashFinding& f : rep.findings) {
            if (f.elementAId == aId && f.elementBId == bId) return &f;
        }
        return nullptr;
    };

    const AiSpatialClashFinding* fSep = findPair(QStringLiteral("DUCT-01"), QStringLiteral("SLAB-01"));
    QVERIFY(fSep != nullptr);
    QCOMPARE(fSep->kind, AiSpatialClashKind::NoClashSeparatedZ);
    QVERIFY(!fSep->isConfirmedClash);
    QVERIFY(std::abs(fSep->zSeparationMeters - 2.5) < 1e-6);

    const AiSpatialClashFinding* fHard = findPair(QStringLiteral("DUCT-02"), QStringLiteral("BEAM-01"));
    QVERIFY(fHard != nullptr);
    QCOMPARE(fHard->kind, AiSpatialClashKind::ConfirmedHardClash);
    QVERIFY(fHard->isConfirmedClash);
    QVERIFY(std::abs(fHard->penetrationDepthMeters - 0.3) < 1e-4);

    // Wall void opening prevents false clash
    QVERIFY(findPair(QStringLiteral("DUCT-PASS"), QStringLiteral("WALL-VOID")) == nullptr);

    const AiSpatialClashFinding* fTouch = findPair(QStringLiteral("DUCT-TOUCH"), QStringLiteral("BEAM-TOUCH"));
    QVERIFY(fTouch != nullptr);
    QCOMPARE(fTouch->kind, AiSpatialClashKind::ConfirmedTouchContact);
    QVERIFY(fTouch->isConfirmedClash);

    const AiSpatialClashFinding* fUnk = findPair(QStringLiteral("PIPE-2D"), QStringLiteral("COL-20"));
    QVERIFY(fUnk != nullptr);
    QCOMPARE(fUnk->kind, AiSpatialClashKind::CandidateUnknownElevation);
    QVERIFY(!fUnk->isConfirmedClash);

    const AiSpatialClashFinding* fCrs = findPair(QStringLiteral("DUCT-01"), QStringLiteral("WALL-MSK"));
    QVERIFY(fCrs != nullptr);
    QCOMPARE(fCrs->kind, AiSpatialClashKind::CoordinateSystemMismatch);
    QVERIFY(!fCrs->isConfirmedClash);
}

void tst_AiEng::testEng08MepGraphExtractionCrossingGuardDoubleLineAndLengthBreakdown()
{
    const QList<AiMepSourceSegment> crossingSegs{
        AiMepSourceSegment{QStringLiteral("SEG-H"), QStringLiteral("H_10"), QStringLiteral("CABLE"), AiVec3d{0.0, 5.0, 0.0}, AiVec3d{10.0, 5.0, 0.0}},
        AiMepSourceSegment{QStringLiteral("SEG-V"), QStringLiteral("H_11"), QStringLiteral("CABLE"), AiVec3d{5.0, 0.0, 0.0}, AiVec3d{5.0, 10.0, 0.0}}
    };
    AiMepExtractOptions opts;
    opts.designReserveFactor = 1.15;
    opts.lengthRoundingDecimals = 2;

    // 1. Crossing lines WITHOUT connector must NOT merge into 1 component
    const AiMepGraphResult noConn = AiMepGraphExtractor::extract(crossingSegs, {}, opts);
    QVERIFY2(noConn.ok, qPrintable(noConn.errorMessage));
    QCOMPARE(noConn.components.size(), 2);
    QCOMPARE(noConn.unlinkedCrossingCount, 1);

    // 2. Same crossing WITH explicit CrossFitting connector MUST merge into 1 component
    const QList<AiMepExplicitConnector> conns{
        AiMepExplicitConnector{QStringLiteral("CONN-X1"), QStringLiteral("H_CONN"), AiMepConnectorKind::CrossFitting, AiVec3d{5.0, 5.0, 0.0}, QStringLiteral("CABLE")}
    };
    const AiMepGraphResult withConn = AiMepGraphExtractor::extract(crossingSegs, conns, opts);
    QVERIFY2(withConn.ok, qPrintable(withConn.errorMessage));
    QCOMPARE(withConn.components.size(), 1);
    QCOMPARE(withConn.unlinkedCrossingCount, 0);
    const AiMepGraphComponent& merged = withConn.components.first();
    QVERIFY(merged.highlightHandles.contains(QStringLiteral("H_10")));
    QVERIFY(merged.highlightHandles.contains(QStringLiteral("H_11")));
    QVERIFY(merged.highlightHandles.contains(QStringLiteral("H_CONN")));
    QVERIFY(std::abs(merged.rawSourceLengthM - 20.0) < 1e-6);
    QVERIFY(std::abs(merged.designAdjustedLengthM - 23.0) < 1e-6);
    QCOMPARE(merged.roundedDesignLengthM, 23.0);

    // 3. Double-line duct wall pair collapsed to single length with both handles retained
    const QList<AiMepSourceSegment> dblSegs{
        AiMepSourceSegment{QStringLiteral("DUCT-A"), QStringLiteral("H_W1"), QStringLiteral("HVAC"), AiVec3d{0.0, 0.0, 0.0}, AiVec3d{12.34, 0.0, 0.0}, 0.4, true, QStringLiteral("PAIR-1")},
        AiMepSourceSegment{QStringLiteral("DUCT-B"), QStringLiteral("H_W2"), QStringLiteral("HVAC"), AiVec3d{0.0, 0.4, 0.0}, AiVec3d{12.34, 0.4, 0.0}, 0.4, true, QStringLiteral("PAIR-1")}
    };
    const AiMepGraphResult dblRes = AiMepGraphExtractor::extract(dblSegs, {}, opts);
    QVERIFY(dblRes.ok);
    QCOMPARE(dblRes.collapsedDoubleLinePairs, 1);
    QCOMPARE(dblRes.components.size(), 1);
    const AiMepGraphComponent& dc = dblRes.components.first();
    QVERIFY(std::abs(dc.rawSourceLengthM - 12.34) < 1e-6);
    QVERIFY(std::abs(dc.designAdjustedLengthM - (12.34 * 1.15)) < 1e-6); // 14.191
    QCOMPARE(dc.roundedDesignLengthM, 14.19);
    QVERIFY(dc.highlightHandles.contains(QStringLiteral("H_W1")));
    QVERIFY(dc.highlightHandles.contains(QStringLiteral("H_W2")));
}

void tst_AiEng::testEng09MepGraphCalcVerificationToleranceNormFreshnessAndProtocol()
{
    const QList<AiMepSourceSegment> segs{
        AiMepSourceSegment{QStringLiteral("B1"), QStringLiteral("H_B1"), QStringLiteral("CABLE"), AiVec3d{0.0, 0.0, 0.0}, AiVec3d{50.0, 0.0, 0.0}},
        AiMepSourceSegment{QStringLiteral("B2"), QStringLiteral("H_B2"), QStringLiteral("CABLE"), AiVec3d{0.0, 20.0, 0.0}, AiVec3d{50.0, 20.0, 0.0}},
        AiMepSourceSegment{QStringLiteral("B3"), QStringLiteral("H_B3"), QStringLiteral("CABLE"), AiVec3d{0.0, 40.0, 0.0}, AiVec3d{30.0, 40.0, 0.0}}
    };
    AiMepExtractOptions gOpts;
    gOpts.designReserveFactor = 1.0;
    const AiMepGraphResult graph = AiMepGraphExtractor::extract(segs, {}, gOpts);
    QVERIFY(graph.ok);
    QCOMPARE(graph.components.size(), 3);

    // Compute exact reference value for L=50m, S=10mm2, I=25A, 3ph, cos=1.0, cu, 400V:
    // dU_v = sqrt(3)*25*(0.0175*50/10)*1.0 = 3.78886V -> dU% = 0.9472% -> rounded 0.95%
    QList<AiMepBranchCalcInput> inputs;
    {
        AiMepBranchCalcInput b1;
        b1.componentId = 1;
        b1.branchLabel = QStringLiteral("Gr.1 Pass");
        b1.parameters = QJsonObject{{QStringLiteral("S_mm2"), 10.0}, {QStringLiteral("I_a"), 25.0}, {QStringLiteral("cos_phi"), 1.0}};
        b1.hasReferenceValue = true;
        b1.referenceValue = 0.95;
        b1.allowedAbsTolerance = 0.02;
        b1.referenceSource = QStringLiteral("Engineer Excel Sheet v2");
        inputs.append(b1);
    }
    {
        AiMepBranchCalcInput b2;
        b2.componentId = 2;
        b2.branchLabel = QStringLiteral("Gr.2 Fail");
        b2.parameters = QJsonObject{{QStringLiteral("S_mm2"), 10.0}, {QStringLiteral("I_a"), 25.0}, {QStringLiteral("cos_phi"), 1.0}};
        b2.hasReferenceValue = true;
        b2.referenceValue = 0.40; // Intentional mismatch beyond +-0.05 tolerance
        b2.allowedAbsTolerance = 0.05;
        b2.referenceSource = QStringLiteral("Engineer HandCalc");
        inputs.append(b2);
    }
    {
        AiMepBranchCalcInput b3;
        b3.componentId = 3;
        b3.branchLabel = QStringLiteral("Gr.3 Incomplete");
        b3.parameters = QJsonObject{{QStringLiteral("I_a"), 15.0}}; // Missing S_mm2!
        b3.hasReferenceValue = true;
        b3.referenceValue = 1.0;
        b3.allowedAbsTolerance = 0.05;
        b3.referenceSource = QStringLiteral("Engineer HandCalc");
        inputs.append(b3);
    }

    const qint64 fixedNowMs = 1797500000000LL; // ~2026-12-17
    AiNormReferenceRecord freshNorm;
    freshNorm.normId = QStringLiteral("ГОСТ 32144-2013");
    freshNorm.publisher = QStringLiteral("Росстандарт");
    freshNorm.edition = QStringLiteral("2013");
    freshNorm.scope = QStringLiteral("Электрические сети 0.4 кВ");
    freshNorm.sourceRef = QStringLiteral("ФГИС Росстандарта ГОСТ 32144-2013");
    freshNorm.verifiedAtUtcIso = QDateTime::fromMSecsSinceEpoch(fixedNowMs - 86400000LL, Qt::UTC).toString(Qt::ISODate);
    freshNorm.confirmedSource = true;
    freshNorm.fromCache = false;

    const AiMepVerificationProtocol prot = AiMepGraphCalcVerifier::verifyGraph(graph, inputs, freshNorm, fixedNowMs);
    QVERIFY(prot.ok);
    QVERIFY(!prot.allBranchesVerifiedPassed);
    QCOMPARE(prot.passCount, 1);
    QCOMPARE(prot.failCount, 1);
    QCOMPARE(prot.unverifiableCount, 1);
    QCOMPARE(prot.entries.at(0).verdict, AiMepVerificationVerdict::Pass);
    QVERIFY(prot.entries.at(0).highlightHandles.contains(QStringLiteral("H_B1")));
    QCOMPARE(prot.entries.at(1).verdict, AiMepVerificationVerdict::FailDeviation);
    QCOMPARE(prot.entries.at(2).verdict, AiMepVerificationVerdict::UnverifiableMissingInputs);
    QVERIFY(!prot.entries.at(2).passed);

    const QString md = prot.toMarkdownReport();
    QVERIFY(md.contains(QStringLiteral("Gr.1 Pass")));
    QVERIFY(md.contains(QStringLiteral("fail_deviation")));
    QVERIFY(md.contains(QStringLiteral("H_B1")));

    // Stale/cached norm prevents ANY branch from passing
    AiNormReferenceRecord staleNorm = freshNorm;
    staleNorm.fromCache = true;
    staleNorm.verifiedAtUtcIso = QStringLiteral("2020-01-01T00:00:00Z");
    const AiMepVerificationProtocol staleProt = AiMepGraphCalcVerifier::verifyGraph(graph, inputs, staleNorm, fixedNowMs);
    QVERIFY(staleProt.ok);
    QCOMPARE(staleProt.passCount, 0);
    QCOMPARE(staleProt.unverifiableCount, 3);
    QCOMPARE(staleProt.entries.at(0).verdict, AiMepVerificationVerdict::UnverifiableStaleNorm);
}

void tst_AiEng::testEng10IncrementalRegisterMatchesFullRunAndPreservesRemarks()
{
    AiDisciplineRowInput r1{
        QStringLiteral("ROW-1"), QStringLiteral("GID-1"), QStringLiteral("H_101"), QStringLiteral("Spec!B4"),
        QStringLiteral("EOM"), 50.0, 50.0, 0.1,
        QStringLiteral("voltage_drop"), QJsonObject{{QStringLiteral("L_m"), 50.0}, {QStringLiteral("S_mm2"), 10.0}, {QStringLiteral("I_a"), 20.0}},
        QStringLiteral("gost_32144_2013"), QStringLiteral("r1")
    };
    AiDisciplineRowInput r2{
        QStringLiteral("ROW-2"), QStringLiteral("GID-2"), QStringLiteral("H_102"), QStringLiteral("Spec!B5"),
        QStringLiteral("EOM"), 40.0, 40.0, 0.1,
        QStringLiteral("voltage_drop"), QJsonObject{{QStringLiteral("L_m"), 40.0}, {QStringLiteral("S_mm2"), 6.0}, {QStringLiteral("I_a"), 16.0}},
        QStringLiteral("gost_32144_2013"), QStringLiteral("r1")
    };
    AiDisciplineRowInput r3{
        QStringLiteral("ROW-3"), QStringLiteral("GID-3"), QStringLiteral("H_103"), QStringLiteral("Spec!B6"),
        QStringLiteral("AR"), 12.5, 12.5, 0.05,
        QString(), QJsonObject{}, QStringLiteral("gost_32144_2013"), QStringLiteral("r1")
    };

    AiIncrementalDisciplineRegister incReg;
    const AiDisciplineUpdateStats initStats = incReg.fullRebuild({r1, r2, r3});
    QCOMPARE(initStats.totalRows, 3);
    QCOMPARE(initStats.recomputedRows, 3);
    QVERIFY(incReg.addManualRemark(QStringLiteral("ROW-1"), QStringLiteral("Проверено ГИП")));
    QVERIFY(incReg.addManualRemark(QStringLiteral("ROW-2"), QStringLiteral("Уточнить трассу")));

    // Update ONLY ROW-2 cleanly -> length & quantity discrepancy triggers attention_required
    AiDisciplineRowInput r2Updated = r2;
    r2Updated.measuredQuantity = 48.0;
    r2Updated.revisionId = QStringLiteral("r2");
    r2Updated.calcInputs.insert(QStringLiteral("L_m"), 48.0);

    const AiDisciplineUpdateStats incStats = incReg.incrementalUpdate({r2Updated});
    QCOMPARE(incStats.recomputedRows, 1);
    QCOMPARE(incStats.untouchedRows, 2);
    QCOMPARE(incStats.recomputedRowKeys, QStringList{QStringLiteral("ROW-2")});

    QCOMPARE(incReg.findRow(QStringLiteral("ROW-1"))->recomputeCount, 1);
    QCOMPARE(incReg.findRow(QStringLiteral("ROW-3"))->recomputeCount, 1);
    QCOMPARE(incReg.findRow(QStringLiteral("ROW-2"))->recomputeCount, 2);
    QCOMPARE(incReg.findRow(QStringLiteral("ROW-2"))->status, QStringLiteral("attention_required"));
    QVERIFY(incReg.findRow(QStringLiteral("ROW-2"))->issueCodes.contains(QStringLiteral("quantity_mismatch")));

    // Remarks on BOTH untouched and updated rows are preserved!
    QCOMPARE(incReg.findRow(QStringLiteral("ROW-1"))->preservedRemarks, QStringList{QStringLiteral("Проверено ГИП")});
    QCOMPARE(incReg.findRow(QStringLiteral("ROW-2"))->preservedRemarks, QStringList{QStringLiteral("Уточнить трассу")});

    // Incremental state matches fresh full rebuild on the updated revision snapshot
    AiIncrementalDisciplineRegister fullReg;
    fullReg.fullRebuild({r1, r2Updated, r3});
    QVERIFY(AiIncrementalDisciplineRegister::equivalentResults(incReg, fullReg));
}

void tst_AiEng::testEng11InfoRequirementCheckerUnhandledRulesAndBcfZipRoundtrip()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifcPath = QDir(tmp.path()).filePath(QStringLiteral("eng11_ifc4.ifc"));
    QString ioErr;
    QVERIFY2(AiIfcSyntheticCorpus::writeSyntheticIfc4(ifcPath, &ioErr), qPrintable(ioErr));

    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcPath);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));

    const QList<AiInfoRequirementRule> rules{
        AiInfoRequirementRule{QStringLiteral("R-PASS"), QStringLiteral("required_property"), QStringLiteral("IFCWALL"),
                              QStringLiteral("FireRating"), QString(), 0.0, QStringLiteral("Error")},
        AiInfoRequirementRule{QStringLiteral("R-FAIL"), QStringLiteral("property_regex"), QStringLiteral("IFCWALL"),
                              QStringLiteral("FireRating"), QStringLiteral("^EI\\s*120$"), 0.0, QStringLiteral("Error")},
        AiInfoRequirementRule{QStringLiteral("R-UNHANDLED"), QStringLiteral("thermal_u_value_layer"), QStringLiteral("IFCWALL"),
                              QStringLiteral("UValue"), QString(), 0.0, QStringLiteral("Warning")}
    };

    const AiInfoCheckReport chk = AiBcfIssueExporter::checkModelRequirements(idx, rules);
    QVERIFY(chk.ok);
    QCOMPARE(chk.evaluatedRuleCount, 2);
    QCOMPARE(chk.unhandledRuleCount, 1);
    QCOMPARE(chk.unhandledRuleIds, QStringList{QStringLiteral("R-UNHANDLED")});
    QCOMPARE(chk.findings.size(), 1);
    QCOMPARE(chk.findings.first().ruleId, QStringLiteral("R-FAIL"));
    QCOMPARE(chk.findings.first().elementGlobalId, QStringLiteral("0000000000000000000212"));

    AiBcfTopic topic;
    topic.topicGuid = QStringLiteral("11111111-2222-3333-4444-555555555555");
    topic.title = QStringLiteral("FireRating mismatch on Wall-4A");
    topic.description = chk.findings.first().message;
    topic.author = QStringLiteral("QA-Engineer");
    topic.ifcGlobalId = chk.findings.first().elementGlobalId;
    topic.cameraPositionMeters = chk.findings.first().cameraTargetMeters;

    for (const QString& ver : {QStringLiteral("2.1"), QStringLiteral("3.0")}) {
        const QString bcfPath = QDir(tmp.path()).filePath(QStringLiteral("issues_%1.bcfzip").arg(ver));
        const AiBcfExportResult exp = AiBcfIssueExporter::exportBcfZip(bcfPath, {topic}, ver);
        QVERIFY2(exp.ok, qPrintable(exp.errorMessage));
        QCOMPARE(exp.exportedTopicCount, 1);
        QVERIFY(exp.archiveParts.contains(QStringLiteral("bcf.version")));

        QString detVer;
        QStringList topicGuids, ifcGuids;
        QString valErr;
        QVERIFY2(AiBcfIssueExporter::validateBcfZip(bcfPath, &detVer, &topicGuids, &ifcGuids, &valErr),
                 qPrintable(valErr));
        QCOMPARE(detVer, ver);
        QCOMPARE(topicGuids, QStringList{topic.topicGuid});
        QCOMPARE(ifcGuids, QStringList{QStringLiteral("0000000000000000000212")});
    }

    const AiBcfExportResult badVer = AiBcfIssueExporter::exportBcfZip(
        QDir(tmp.path()).filePath(QStringLiteral("bad.bcfzip")), {topic}, QStringLiteral("1.0"));
    QVERIFY(!badVer.ok);
}

namespace {

AiBuildingIr makeSynthetic2fHouseIr()
{
    AiBuildingIr ir;
    ir.schemaVersion = AiBuildingIr::kSupportedSchemaVersion;
    ir.domain = QStringLiteral("aec_building_v1");
    ir.usesTwoLayerLayout = true;
    ir.project.code = QStringLiteral("2026-BIM3D-01");
    ir.project.name = QStringLiteral("Коттедж 2 этажа (BIM3D)");
    ir.project.stage = QStringLiteral("П");
    ir.project.units = QStringLiteral("mm");
    ir.project.standardsProfile = QStringLiteral("RU_GOST");
    ir.project.hasTotalAreaM2 = true;
    ir.project.totalAreaM2 = 96.0;

    ir.grid.x = {
        AiGridAxis{QStringLiteral("1"), 0.0},
        AiGridAxis{QStringLiteral("2"), 4000.0},
        AiGridAxis{QStringLiteral("3"), 8000.0}
    };
    ir.grid.y = {
        AiGridAxis{QStringLiteral("А"), 0.0},
        AiGridAxis{QStringLiteral("Б"), 6000.0}
    };

    ir.levels = {
        AiBuildingLevel{QStringLiteral("L1"), QStringLiteral("1 этаж"), 0.0, 200.0, 3000.0},
        AiBuildingLevel{QStringLiteral("L2"), QStringLiteral("2 этаж"), 3000.0, 200.0, 2800.0}
    };

    ir.wallTypes = {
        AiWallType{QStringLiteral("WT_EXT"), 300.0, true, QStringLiteral("Газобетон D500"), QStringLiteral("IR_Стены_Наруж")},
        AiWallType{QStringLiteral("WT_INT"), 150.0, false, QStringLiteral("Гипсоблок"), QStringLiteral("IR_Перегородки")}
    };

    auto anc = [](const QString &ax, const QString &ay, double dx = 0.0, double dy = 0.0) {
        AiAxisAnchor a;
        a.axisX = ax;
        a.axisY = ay;
        a.dxMm = dx;
        a.dyMm = dy;
        a.hasDx = (std::abs(dx) > 1e-6);
        a.hasDy = (std::abs(dy) > 1e-6);
        return a;
    };

    ir.walls = {
        AiBuildingWall{QStringLiteral("W_L1_S"), QStringLiteral("L1"), QStringLiteral("WT_EXT"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("3"), QStringLiteral("А")), QString()},
        AiBuildingWall{QStringLiteral("W_L1_N"), QStringLiteral("L1"), QStringLiteral("WT_EXT"), anc(QStringLiteral("1"), QStringLiteral("Б")), anc(QStringLiteral("3"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W_L1_W"), QStringLiteral("L1"), QStringLiteral("WT_EXT"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("1"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W_L1_E"), QStringLiteral("L1"), QStringLiteral("WT_EXT"), anc(QStringLiteral("3"), QStringLiteral("А")), anc(QStringLiteral("3"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W_L1_MID"), QStringLiteral("L1"), QStringLiteral("WT_INT"), anc(QStringLiteral("2"), QStringLiteral("А")), anc(QStringLiteral("2"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W_L2_S"), QStringLiteral("L2"), QStringLiteral("WT_EXT"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("3"), QStringLiteral("А")), QString()},
        AiBuildingWall{QStringLiteral("W_L2_N"), QStringLiteral("L2"), QStringLiteral("WT_EXT"), anc(QStringLiteral("1"), QStringLiteral("Б")), anc(QStringLiteral("3"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W_L2_W"), QStringLiteral("L2"), QStringLiteral("WT_EXT"), anc(QStringLiteral("1"), QStringLiteral("А")), anc(QStringLiteral("1"), QStringLiteral("Б")), QString()},
        AiBuildingWall{QStringLiteral("W_L2_E"), QStringLiteral("L2"), QStringLiteral("WT_EXT"), anc(QStringLiteral("3"), QStringLiteral("А")), anc(QStringLiteral("3"), QStringLiteral("Б")), QString()}
    };

    ir.openings = {
        AiBuildingOpening{QStringLiteral("WIN_1"), QStringLiteral("ОК-1"), QStringLiteral("window"), QStringLiteral("W_L1_S"), 1200.0, 1500.0, 1400.0, 900.0, QString()},
        AiBuildingOpening{QStringLiteral("DR_1"), QStringLiteral("Д-1"), QStringLiteral("door"), QStringLiteral("W_L1_MID"), 2200.0, 900.0, 2100.0, 0.0, QStringLiteral("left")},
        AiBuildingOpening{QStringLiteral("WIN_2"), QStringLiteral("ОК-2"), QStringLiteral("window"), QStringLiteral("W_L2_S"), 1200.0, 1500.0, 1400.0, 900.0, QString()}
    };

    AiBuildingShaft stair;
    stair.id = QStringLiteral("STAIR_1");
    stair.kind = QStringLiteral("stair");
    stair.levels = QStringList{QStringLiteral("L1"), QStringLiteral("L2")};
    stair.anchor = anc(QStringLiteral("2"), QStringLiteral("А"), 300.0, 300.0);
    stair.widthMm = 1800.0;
    stair.depthMm = 2400.0;
    ir.shafts.append(stair);

    auto makeRoom = [&](const QString &id, const QString &num, const QString &name, const QString &lvl,
                        const QString &x0, const QString &y0, const QString &x1, const QString &y1, double areaM2) {
        AiBuildingRoom r;
        r.id = id;
        r.number = num;
        r.name = name;
        r.level = lvl;
        r.boundsAxes.valid = true;
        r.boundsAxes.minAnchor = anc(x0, y0);
        r.boundsAxes.maxAnchor = anc(x1, y1);
        r.areaM2 = areaM2;
        return r;
    };
    ir.rooms = {
        makeRoom(QStringLiteral("RM_101"), QStringLiteral("101"), QStringLiteral("Гостиная"), QStringLiteral("L1"), QStringLiteral("1"), QStringLiteral("А"), QStringLiteral("2"), QStringLiteral("Б"), 24.0),
        makeRoom(QStringLiteral("RM_102"), QStringLiteral("102"), QStringLiteral("Котельная"), QStringLiteral("L1"), QStringLiteral("2"), QStringLiteral("А"), QStringLiteral("3"), QStringLiteral("Б"), 24.0),
        makeRoom(QStringLiteral("RM_201"), QStringLiteral("201"), QStringLiteral("Спальня"), QStringLiteral("L2"), QStringLiteral("1"), QStringLiteral("А"), QStringLiteral("3"), QStringLiteral("Б"), 48.0)
    };

    ir.roof.present = true;
    ir.roof.type = QStringLiteral("gable");
    ir.roof.baseLevel = QStringLiteral("L2");
    ir.roof.ridgeElevationMm = 7400.0;
    ir.roof.slopeDeg = 22.0;
    ir.roof.overhangMm = 500.0;
    ir.roof.ridgeAxis = QStringLiteral("x");

    AiElectricalPanel panel;
    panel.id = QStringLiteral("PANEL_1");
    panel.name = QStringLiteral("ЩР-1");
    panel.level = QStringLiteral("L1");
    panel.hostWallId = QStringLiteral("W_L1_MID");
    panel.offsetMm = 800.0;
    panel.voltageV = 400.0;
    panel.mainBreaker = QStringLiteral("C32");
    panel.groups.append(AiElectricalGroup{QStringLiteral("GR_1"), QStringLiteral("Освещение"), 2.5, 230.0, QStringLiteral("C16"), QStringLiteral("ВВГнг 3x1.5")});
    ir.mep.present = true;
    ir.mep.electricalPanels.append(panel);

    return ir;
}

} // namespace

void tst_AiEng::testBim3d01IfcBuilderFromTwinAuditGeometryAndClashRoundtrip()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const AiBuildingIr ir = makeSynthetic2fHouseIr();
    const AiIrValidationReport valRep = ir.validate();
    QVERIFY2(valRep.ok, qPrintable(QString::fromUtf8(QJsonDocument(valRep.toJson()).toJson(QJsonDocument::Compact))));

    // 1. Direct C++ build -> IFC4 STEP
    const QString ifcPath = QDir(tmp.path()).filePath(QStringLiteral("house_2f_bim3d01.ifc"));
    AiIfcBuildOptions buildOpts;
    buildOpts.outputPath = ifcPath;
    buildOpts.schema = QStringLiteral("IFC4");

    AiIfcBuildResult buildRes;
    QVERIFY2(AiIfcBuilder::buildFromBuildingIr(ir, buildOpts, buildRes), qPrintable(buildRes.error));
    QVERIFY(buildRes.ok);
    QVERIFY(QFileInfo::exists(ifcPath) && QFileInfo(ifcPath).size() > 2048);
    QCOMPARE(buildRes.storeyCount, 2);
    QCOMPARE(buildRes.wallCount, 9);
    QCOMPARE(buildRes.openingVoidCount, 4); // 2 windows + 1 door + 1 upper floor slab stair shaft opening
    QCOMPARE(buildRes.windowCount, 2);
    QCOMPARE(buildRes.doorCount, 1);
    QCOMPARE(buildRes.stairCount, 1);
    QCOMPARE(buildRes.slabCount, 2);
    QCOMPARE(buildRes.roofCount, 1);
    QCOMPARE(buildRes.spaceCount, 3);
    QCOMPARE(buildRes.mepCount, 1);

    // 2. MGE / SP 333 Audit -> 0 errors
    const QJsonObject auditResp = AiBimEngine::auditIfcModel(QJsonObject{{QStringLiteral("file_path"), ifcPath}});
    QVERIFY2(auditResp.value(QStringLiteral("ok")).toBool(), qPrintable(auditResp.value(QStringLiteral("error")).toString()));
    const QJsonObject auditRes = auditResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(auditRes.value(QStringLiteral("schema")).toString(), QStringLiteral("IFC4"));
    QCOMPARE(auditRes.value(QStringLiteral("error_count")).toInt(-1), 0);
    // The model holds neither classification codes nor bearing data of the slabs. Both are named instead of written at random.
    QStringList auditCodes;
    for (const QJsonValue &v : auditRes.value(QStringLiteral("issues")).toArray()) auditCodes << v.toObject().value(QStringLiteral("code")).toString();
    QCOMPARE(auditCodes, (QStringList{QStringLiteral("missing_mge_structural_attrs"), QStringLiteral("missing_ksi_classification")}));
    QCOMPARE(auditRes.value(QStringLiteral("readiness_score")).toInt(0), 88);
    QCOMPARE(auditRes.value(QStringLiteral("traffic_light")).toString(), QStringLiteral("yellow"));
    QCOMPARE(auditRes.value(QStringLiteral("mge_ready")).toBool(false), true);

    // 3. AiIfcModelIndex load + UTF-16BE Cyrillic decode + C++/C# Parity
    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcPath);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));
    QVERIFY(idx.diagnostics().missingReferenceIds.isEmpty());
    QVERIFY(idx.diagnostics().duplicateGlobalIds.isEmpty());
    QVERIFY(idx.diagnostics().placementCycleIds.isEmpty());
    QVERIFY(idx.diagnostics().unknownClasses.isEmpty());
    QCOMPARE(idx.storeys().size(), 2);

    bool foundLivingRoom = false;
    bool foundBoilerRoom = false;
    for (const AiIfcIndexedElement &el : idx.elements()) {
        if (el.ifcClass == QLatin1String("IFCSPACE")) {
            if (el.longName == QStringLiteral("Гостиная")) foundLivingRoom = true;
            if (el.longName == QStringLiteral("Котельная")) foundBoilerRoom = true;
        }
    }
    QVERIFY(foundLivingRoom);
    QVERIFY(foundBoilerRoom);

    const AiIfcParityReport parity = AiIfcModelIndex::compareCppAndCSharpInspect(ifcPath);
    QVERIFY2(parity.ok, qPrintable(parity.errorMessage + QStringLiteral(" ") + parity.discrepancies.join(QStringLiteral(","))));
    QCOMPARE(parity.schemaCpp, QStringLiteral("IFC4"));
    QCOMPARE(parity.storeyCountCpp, 2);
    QCOMPARE(parity.spaceCountCpp, 3);

    // 4. AiIfcGeometryProvider exact extraction & opening subtraction
    const AiIfcGeometryProviderReport geom = AiIfcGeometryProvider::extractFromIfcFile(ifcPath, idx);
    QVERIFY2(geom.ok, qPrintable(geom.errorMessage));
    QVERIFY(geom.exactCount >= 18);
    QCOMPARE(geom.unsupportedCount, 0);
    QCOMPARE(geom.missingCount, 0);
    QVERIFY(geom.openingsSubtractedCount >= 3);

    bool foundSubtractedWall = false;
    QList<AiSpatialElement> arWalls;
    for (const AiIfcIndexedElement &el : idx.elements()) {
        const AiIfcElementGeometry *g = geom.findByStepId(el.address.stepId);
        QVERIFY(g != nullptr);
        QVERIFY(g->worldBounds.valid);
        if (el.ifcClass == QLatin1String("IFCWALL")) {
            AiSpatialElement se;
            se.elementId = el.address.globalId;
            se.discipline = QStringLiteral("AR");
            se.name = el.name;
            se.worldBounds = g->worldBounds;
            se.geometryAccuracy = g->accuracy;
            for (const AiIfcGeometryOpeningCut &cut : g->openings) {
                se.voidOpenings.append(cut.worldBox);
            }
            arWalls.append(se);
            if (!g->openings.isEmpty() && g->netVolumeM3 < g->grossVolumeM3) {
                foundSubtractedWall = true;
            }
        }
    }
    QVERIFY(foundSubtractedWall);

    // 5. AiSpatialClashEngine 3D clash detection directly against exported IFC geometry
    AiSpatialElement pipeHit;
    pipeHit.elementId = QStringLiteral("PIPE-CLASH");
    pipeHit.discipline = QStringLiteral("MEP");
    pipeHit.name = QStringLiteral("Pipe thru south wall");
    pipeHit.worldBounds = AiAabb3d{true, {3.0, -0.5, 0.3}, {3.2, 0.5, 0.5}};
    AiSpatialElement pipeClear;
    pipeClear.elementId = QStringLiteral("PIPE-ABOVE");
    pipeClear.discipline = QStringLiteral("MEP");
    pipeClear.name = QStringLiteral("Pipe high above roof");
    pipeClear.worldBounds = AiAabb3d{true, {3.0, -0.5, 10.0}, {3.2, 0.5, 10.2}};

    const AiSpatialClashReport clashHit = AiSpatialClashEngine::checkDisciplines(arWalls, {pipeHit});
    QVERIFY(clashHit.ok);
    QVERIFY(clashHit.confirmedHardClashCount >= 1);

    const AiSpatialClashReport clashClear = AiSpatialClashEngine::checkDisciplines(arWalls, {pipeClear});
    QVERIFY(clashClear.ok);
    QCOMPARE(clashClear.confirmedHardClashCount, 0);
    QVERIFY(clashClear.separatedZCount >= 1);

    // 6. Agent tool build_ifc_from_twin roundtrip (inline twin_json + policy checks)
    AiAgentService svc;
    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly();
    const AiToolExecutionContext pilotCtx = AiToolExecutionContext::makeLocalPilot(QStringLiteral("local_pilot"), true);

    const QString toolIfc = QDir(tmp.path()).filePath(QStringLiteral("agent_roundtrip.ifc"));
    const QJsonObject denied = svc.executeTool(
        QStringLiteral("build_ifc_from_twin"),
        QJsonObject{{QStringLiteral("twin_json"), ir.toJson()}, {QStringLiteral("output_path"), toolIfc}},
        roCtx);
    QVERIFY(!denied.value(QStringLiteral("ok")).toBool(true));

    const QJsonObject agentOk = svc.executeTool(
        QStringLiteral("build_ifc_from_twin"),
        QJsonObject{{QStringLiteral("twin_json"), ir.toJson()}, {QStringLiteral("output_path"), toolIfc}},
        pilotCtx);
    QVERIFY2(agentOk.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(agentOk).toJson(QJsonDocument::Compact))));
    QVERIFY(QFileInfo::exists(toolIfc));
    QCOMPARE(agentOk.value(QStringLiteral("result")).toObject()
                 .value(QStringLiteral("audit_summary")).toObject()
                 .value(QStringLiteral("traffic_light")).toString(),
             QStringLiteral("yellow"));

    // 7. Error & boundary cases: invalid IR, unsupported schema, missing twin file, generic_v1 nodes
    AiBuildingIr badIr = ir;
    badIr.project.code.clear();
    AiIfcBuildResult badRes;
    QCOMPARE(AiIfcBuilder::buildFromBuildingIr(badIr, buildOpts, badRes), false);
    QVERIFY(!badRes.error.isEmpty());

    AiIfcBuildOptions badSchemaOpts = buildOpts;
    badSchemaOpts.schema = QStringLiteral("STEP_AP214");
    badSchemaOpts.outputPath = QDir(tmp.path()).filePath(QStringLiteral("bad_schema.ifc"));
    QCOMPARE(AiIfcBuilder::buildFromBuildingIr(ir, badSchemaOpts, badRes), false);

    QCOMPARE(AiIfcBuilder::buildFromTwinFile(QDir(tmp.path()).filePath(QStringLiteral("missing_twin.json")),
                                             buildOpts, badRes),
             false);

    AiBuildingIr genericIr;
    genericIr.schemaVersion = 1;
    genericIr.domain = QStringLiteral("generic_v1");
    genericIr.project.code = QStringLiteral("GEN-BIM-1");
    genericIr.project.name = QStringLiteral("Non-AEC Test");
    genericIr.nodes = QJsonArray{
        QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("kind"), QStringLiteral("cabinet")},
                    {QStringLiteral("props"), QJsonObject{{QStringLiteral("width_mm"), 800.0}, {QStringLiteral("depth_mm"), 600.0}, {QStringLiteral("height_mm"), 2000.0}}}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("kind"), QStringLiteral("rack")},
                    {QStringLiteral("props"), QJsonObject{{QStringLiteral("width_mm"), 1000.0}, {QStringLiteral("depth_mm"), 700.0}, {QStringLiteral("height_mm"), 1800.0}}}}
    };
    const QString genIfc = QDir(tmp.path()).filePath(QStringLiteral("generic_nodes.ifc"));
    AiIfcBuildOptions genOpts;
    genOpts.outputPath = genIfc;
    AiIfcBuildResult genRes;
    QVERIFY2(AiIfcBuilder::buildFromBuildingIr(genericIr, genOpts, genRes), qPrintable(genRes.error));
    QCOMPARE(genRes.proxyCount, 2);
    const QJsonObject genAudit = AiBimEngine::auditIfcModel(QJsonObject{{QStringLiteral("file_path"), genIfc}});
    QVERIFY(genAudit.value(QStringLiteral("ok")).toBool());
    QCOMPARE(genAudit.value(QStringLiteral("result")).toObject().value(QStringLiteral("mge_ready")).toBool(), true);
}

void tst_AiEng::testBim3d02Ifc2dSlicingPlansSectionsFacadesToDwg()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifcPath = QDir(tmp.path()).filePath(QStringLiteral("house_for_slice.ifc"));
    AiIfcBuildOptions buildOpts;
    buildOpts.outputPath = ifcPath;
    AiIfcBuildResult buildRes;
    QVERIFY2(AiIfcBuilder::buildFromBuildingIr(makeSynthetic2fHouseIr(), buildOpts, buildRes), qPrintable(buildRes.error));

    AiAgentService svc;
    const AiToolExecutionContext pilotCtx = AiToolExecutionContext::makeLocalPilot(QStringLiteral("local_pilot"), true);

    // 1. Default 6 views (1 plan + 1 section + 4 orthogonal facades) multi-sheet RU_GOST DWG
    const QString allDwg = QDir(tmp.path()).filePath(QStringLiteral("ifc_all_6views.dwg"));
    const QJsonObject resAll = svc.executeTool(
        QStringLiteral("slice_ifc_to_dwg"),
        QJsonObject{
            {QStringLiteral("file_path"), ifcPath},
            {QStringLiteral("output_path"), allDwg},
            {QStringLiteral("also_render_preview"), true}
        },
        pilotCtx);
    QVERIFY2(resAll.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(resAll).toJson(QJsonDocument::Compact))));
    const QJsonObject resAllObj = resAll.value(QStringLiteral("result")).toObject();
    QCOMPARE(resAllObj.value(QStringLiteral("sliced_plans_count")).toInt(), 1);
    QCOMPARE(resAllObj.value(QStringLiteral("sliced_sections_count")).toInt(), 1);
    QCOMPARE(resAllObj.value(QStringLiteral("sliced_facades_count")).toInt(), 4);
    QVERIFY(resAllObj.value(QStringLiteral("total_sliced_elements")).toInt() > 10);
    QVERIFY(QFileInfo::exists(allDwg) && QFileInfo(allDwg).size() > 2048);

    const QJsonObject insp = AiDwgEngine::inspectDwg(QJsonObject{{QStringLiteral("file_path"), allDwg}});
    QVERIFY2(insp.value(QStringLiteral("ok")).toBool(false), qPrintable(insp.value(QStringLiteral("error")).toString()));
    const QJsonObject inspObj = insp.value(QStringLiteral("result")).toObject();
    QVERIFY(inspObj.value(QStringLiteral("layouts")).toArray().size() >= 6);

    // 2. Boundary: slice ALL storeys horizontal plans (+1.2 m & +4.2 m)
    const QString plansDwg = QDir(tmp.path()).filePath(QStringLiteral("ifc_all_storeys_plans.dwg"));
    const QJsonObject resPlans = svc.executeTool(
        QStringLiteral("slice_ifc_to_dwg"),
        QJsonObject{
            {QStringLiteral("file_path"), ifcPath},
            {QStringLiteral("output_path"), plansDwg},
            {QStringLiteral("views"), QJsonArray{QStringLiteral("plan")}},
            {QStringLiteral("storey"), QStringLiteral("ALL")},
            {QStringLiteral("also_render_preview"), false}
        },
        pilotCtx);
    QVERIFY2(resPlans.value(QStringLiteral("ok")).toBool(false), qPrintable(resPlans.value(QStringLiteral("error")).toString()));
    QCOMPARE(resPlans.value(QStringLiteral("result")).toObject().value(QStringLiteral("sliced_plans_count")).toInt(), 2);
    QVERIFY(QFileInfo::exists(plansDwg) && QFileInfo(plansDwg).size() > 2048);

    // 3. Single-sheet ISO_GENERIC section + facade bundle
    const QString singleIsoDwg = QDir(tmp.path()).filePath(QStringLiteral("ifc_iso_single.dwg"));
    const QJsonObject resIso = svc.executeTool(
        QStringLiteral("slice_ifc_to_dwg"),
        QJsonObject{
            {QStringLiteral("file_path"), ifcPath},
            {QStringLiteral("output_path"), singleIsoDwg},
            {QStringLiteral("views"), QJsonArray{QStringLiteral("section"), QStringLiteral("facade_south")}},
            {QStringLiteral("standards_profile"), QStringLiteral("ISO_GENERIC")},
            {QStringLiteral("layout_mode"), QStringLiteral("single_sheet")},
            {QStringLiteral("section_axis"), QStringLiteral("x")},
            {QStringLiteral("also_render_preview"), false}
        },
        pilotCtx);
    QVERIFY2(resIso.value(QStringLiteral("ok")).toBool(false), qPrintable(resIso.value(QStringLiteral("error")).toString()));
    QVERIFY(QFileInfo::exists(singleIsoDwg) && QFileInfo(singleIsoDwg).size() > 2048);

    // 4. Error & negative cases: missing file, mechanical STEP AP214, invalid view name, invalid section axis
    QCOMPARE(svc.executeTool(QStringLiteral("slice_ifc_to_dwg"),
                             QJsonObject{{QStringLiteral("file_path"), QDir(tmp.path()).filePath(QStringLiteral("missing.ifc"))},
                                         {QStringLiteral("output_path"), QDir(tmp.path()).filePath(QStringLiteral("no.dwg"))}},
                             pilotCtx).value(QStringLiteral("ok")).toBool(true),
             false);

    const QString ap214Path = QDir(tmp.path()).filePath(QStringLiteral("mech_slice.stp"));
    QString ioErr;
    QVERIFY2(AiIfcSyntheticCorpus::writeMechanicalStepAp214(ap214Path, &ioErr), qPrintable(ioErr));
    QCOMPARE(svc.executeTool(QStringLiteral("slice_ifc_to_dwg"),
                             QJsonObject{{QStringLiteral("file_path"), ap214Path},
                                         {QStringLiteral("output_path"), QDir(tmp.path()).filePath(QStringLiteral("no2.dwg"))}},
                             pilotCtx).value(QStringLiteral("ok")).toBool(true),
             false);

    QCOMPARE(svc.executeTool(QStringLiteral("slice_ifc_to_dwg"),
                             QJsonObject{{QStringLiteral("file_path"), ifcPath},
                                         {QStringLiteral("output_path"), QDir(tmp.path()).filePath(QStringLiteral("no3.dwg"))},
                                         {QStringLiteral("views"), QJsonArray{QStringLiteral("invalid_view")}}},
                             pilotCtx).value(QStringLiteral("ok")).toBool(true),
             false);

    QCOMPARE(svc.executeTool(QStringLiteral("slice_ifc_to_dwg"),
                             QJsonObject{{QStringLiteral("file_path"), ifcPath},
                                         {QStringLiteral("output_path"), QDir(tmp.path()).filePath(QStringLiteral("no4.dwg"))},
                                         {QStringLiteral("views"), QJsonArray{QStringLiteral("section")}},
                                         {QStringLiteral("section_axis"), QStringLiteral("z")}},
                             pilotCtx).value(QStringLiteral("ok")).toBool(true),
             false);
}

void tst_AiEng::testBim3d03Ifc3dHeadlessMultiViewVisionRenderer()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifcPath = QDir(tmp.path()).filePath(QStringLiteral("house_3d_render.ifc"));
    AiIfcBuildOptions buildOpts;
    buildOpts.outputPath = ifcPath;
    AiIfcBuildResult buildRes;
    QVERIFY2(AiIfcBuilder::buildFromBuildingIr(makeSynthetic2fHouseIr(), buildOpts, buildRes), qPrintable(buildRes.error));

    // 1. Direct AiIfc3dScene loading & interactive queries
    AiIfc3dScene scene;
    QString err;
    QVERIFY2(scene.loadFromIfcFile(ifcPath, &err), qPrintable(err));
    QVERIFY(scene.isValid());
    QVERIFY(scene.elementCount() >= 18);
    QCOMPARE(scene.storeys().size(), 2);
    QVERIFY(scene.bounds().valid);

    // 2. Agent tool render_ifc_views multi-angle Vision PNG export (6 views)
    AiAgentService svc;
    const AiToolExecutionContext pilotCtx = AiToolExecutionContext::makeLocalPilot(QStringLiteral("local_pilot"), true);
    const QString pngDir = QDir(tmp.path()).filePath(QStringLiteral("vision_pngs"));

    const QJsonObject renderResp = svc.executeTool(
        QStringLiteral("render_ifc_views"),
        QJsonObject{
            {QStringLiteral("file_path"), ifcPath},
            {QStringLiteral("output_dir"), pngDir},
            {QStringLiteral("views"), QJsonArray{QStringLiteral("iso_sw"), QStringLiteral("section_z"),
                                                 QStringLiteral("south"), QStringLiteral("north"),
                                                 QStringLiteral("west"), QStringLiteral("east")}},
            {QStringLiteral("width"), 640},
            {QStringLiteral("height"), 480}
        },
        pilotCtx);
    QVERIFY2(renderResp.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(renderResp).toJson(QJsonDocument::Compact))));
    const QJsonObject renderRes = renderResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(renderRes.value(QStringLiteral("rendered_count")).toInt(), 6);

    QImage isoImg;
    QImage secImg;
    for (const QJsonValue &vv : renderRes.value(QStringLiteral("views")).toArray()) {
        const QJsonObject vo = vv.toObject();
        const QString pPath = vo.value(QStringLiteral("png_path")).toString();
        QVERIFY(QFileInfo::exists(pPath));
        QImage loaded(pPath);
        QVERIFY(!loaded.isNull());
        QCOMPARE(loaded.width(), 640);
        QCOMPARE(loaded.height(), 480);
        if (vo.value(QStringLiteral("view")).toString() == QLatin1String("iso_sw")) isoImg = loaded;
        if (vo.value(QStringLiteral("view")).toString() == QLatin1String("section_z")) secImg = loaded;
    }
    QVERIFY(!isoImg.isNull() && !secImg.isNull());
    QVERIFY(isoImg != secImg);

    QSet<QRgb> distinctCols;
    for (int y = 0; y < isoImg.height(); y += 8) {
        for (int x = 0; x < isoImg.width(); x += 8) {
            distinctCols.insert(isoImg.pixel(x, y));
        }
    }
    QVERIFY(distinctCols.size() > 8);

    // 3. Storey visibility filter changes rendered image & hitTest picks element
    AiIfc3dRenderOptions optsAll;
    optsAll.widthPx = 640;
    optsAll.heightPx = 480;
    optsAll.camera = AiIfc3dCamera::fromPreset(QStringLiteral("iso_sw"));
    const QImage fullImg = scene.render(optsAll);

    AiIfc3dRenderOptions optsHideL2 = optsAll;
    optsHideL2.hiddenStoreys.insert(scene.storeys().last().first);
    const QImage hiddenImg = scene.render(optsHideL2);
    QVERIFY(fullImg != hiddenImg);

    AiIfc3dHitResult hit;
    for (int y = 120; y <= 360 && !hit.hit; y += 20) {
        for (int x = 160; x <= 480 && !hit.hit; x += 20) {
            hit = scene.hitTest(QPointF(x, y), optsAll);
        }
    }
    QVERIFY(hit.hit);
    QVERIFY(!hit.globalId.isEmpty());
    QVERIFY(!hit.ifcClass.isEmpty());

    // 4. Policy effect check: read-only without output_dir vs ExportFile with output_dir
    const QJsonArray defs = AiAgentService::coreToolDefinitions();
    QVERIFY(!AiToolAccessPolicy::evaluateEffects(QStringLiteral("render_ifc_views"),
                                                 QJsonObject{{QStringLiteral("file_path"), ifcPath}}, defs)
                 .testFlag(AiToolEffect::ExportFile));
    QVERIFY(AiToolAccessPolicy::evaluateEffects(QStringLiteral("render_ifc_views"),
                                                QJsonObject{{QStringLiteral("file_path"), ifcPath}, {QStringLiteral("output_dir"), pngDir}}, defs)
                .testFlag(AiToolEffect::ExportFile));

    // 5. Error & boundary cases: missing file, unsupported view, mechanical STEP, tiny resolution clamp
    QCOMPARE(AiIfc3dScene::renderMultiViewPngs(QDir(tmp.path()).filePath(QStringLiteral("no.ifc")), pngDir, {})
                 .value(QStringLiteral("ok")).toBool(true),
             false);
    QCOMPARE(AiIfc3dScene::renderMultiViewPngs(ifcPath, pngDir, QStringList{QStringLiteral("invalid_angle_xyz")})
                 .value(QStringLiteral("ok")).toBool(true),
             false);

    const QJsonObject clamped = AiIfc3dScene::renderMultiViewPngs(
        ifcPath, QDir(tmp.path()).filePath(QStringLiteral("clamped")),
        QStringList{QStringLiteral("top")}, 50, 50);
    QVERIFY(clamped.value(QStringLiteral("ok")).toBool());
    const QJsonObject clampedView = clamped.value(QStringLiteral("result")).toObject().value(QStringLiteral("views")).toArray().first().toObject();
    QCOMPARE(clampedView.value(QStringLiteral("width")).toInt(), 240);
    QCOMPARE(clampedView.value(QStringLiteral("height")).toInt(), 180);
}

void tst_AiEng::testOrch01DeterministicCalculatorsThermalEomHydraulicAndPreliminaryStructural()
{
    // 1. Procedure catalog & preliminary boundary metadata
    const QList<AiCalcProcedureMeta> catalog = AiCalcRegistry::listProcedures();
    QSet<QString> procIds;
    bool foundStructMeta = false;
    for (const AiCalcProcedureMeta& m : catalog) {
        procIds.insert(m.id);
        if (m.id == QStringLiteral("preliminary_structural_sizing")) {
            foundStructMeta = true;
            QVERIFY(m.isPreliminary);
            QVERIFY(m.applicabilityDisclaimer.contains(QStringLiteral("предварительный подбор; требует проверки конструктором/МКЭ")));
            QVERIFY(!m.methodologySource.isEmpty());
        }
    }
    QVERIFY(procIds.contains(QStringLiteral("heat_loss_radiators")));
    QVERIFY(procIds.contains(QStringLiteral("electrical_groups_load_drop")));
    QVERIFY(procIds.contains(QStringLiteral("hydraulic_pipe_sizing")));
    QVERIFY(foundStructMeta);

    // 2. heat_loss_radiators: success (envelope array + infiltration + radiator sizing) + error/edge cases
    const QJsonArray envelopes = {
        QJsonObject{{QStringLiteral("name"), QStringLiteral("Exterior Wall")}, {QStringLiteral("area_m2"), 28.0}, {QStringLiteral("R_m2kw"), 3.2}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("Window")}, {QStringLiteral("area_m2"), 6.0}, {QStringLiteral("U_w_m2k"), 1.3}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("Floor")}, {QStringLiteral("area_m2"), 36.0}, {QStringLiteral("R_m2kw"), 2.8}, {QStringLiteral("n_factor"), 0.6}}
    };
    const AiCalcResult heatOk = AiCalcRegistry::execute(
        QStringLiteral("heat_loss_radiators"),
        QJsonObject{
            {QStringLiteral("envelope_items"), envelopes},
            {QStringLiteral("room_area_m2"), 36.0},
            {QStringLiteral("room_volume_m3"), 108.0},
            {QStringLiteral("air_changes_h"), 0.5},
            {QStringLiteral("t_inside_c"), 20.0},
            {QStringLiteral("t_outside_c"), -26.0},
            {QStringLiteral("t_supply_c"), 75.0},
            {QStringLiteral("t_return_c"), 55.0}
        },
        QStringLiteral("gost_32144_2013"));
    QVERIFY(heatOk.ok);
    QCOMPARE(heatOk.status, AiCalcStatus::Ok);
    QVERIFY(!heatOk.isPreliminary);
    QVERIFY(heatOk.methodologySource.contains(QStringLiteral("СП 50.13330")));
    QVERIFY(heatOk.outputs.value(QStringLiteral("transmission_loss_w")) > 1000.0);
    QVERIFY(heatOk.outputs.value(QStringLiteral("infiltration_loss_w")) > 500.0);
    QVERIFY(heatOk.outputs.value(QStringLiteral("total_heat_loss_w")) > heatOk.outputs.value(QStringLiteral("transmission_loss_w")));
    QVERIFY(heatOk.outputs.value(QStringLiteral("sections_required")) >= 10.0);
    QVERIFY(heatOk.outputs.value(QStringLiteral("installed_power_w")) >= heatOk.outputs.value(QStringLiteral("total_heat_loss_w")) - 1.0);
    QCOMPARE(heatOk.details.value(QStringLiteral("envelopes")).toArray().size(), 3);

    // Alias + low-temperature warning edge case
    const AiCalcResult heatLowTemp = AiCalcRegistry::execute(
        QStringLiteral("heat_loss"),
        QJsonObject{
            {QStringLiteral("wall_area_m2"), 20.0},
            {QStringLiteral("R_wall"), 1.0},
            {QStringLiteral("room_area_m2"), 12.0},
            {QStringLiteral("t_inside_c"), 20.0},
            {QStringLiteral("t_outside_c"), -25.0},
            {QStringLiteral("t_supply_c"), 42.0},
            {QStringLiteral("t_return_c"), 36.0}
        });
    QVERIFY(heatLowTemp.ok);
    QCOMPARE(heatLowTemp.procedureId, QStringLiteral("heat_loss_radiators"));
    QVERIFY(!heatLowTemp.warnings.isEmpty());

    const AiCalcResult heatMissing = AiCalcRegistry::execute(
        QStringLiteral("heat_loss_radiators"),
        QJsonObject{{QStringLiteral("wall_area_m2"), 20.0}, {QStringLiteral("R_wall"), 3.0}});
    QVERIFY(!heatMissing.ok);
    QCOMPARE(heatMissing.status, AiCalcStatus::IncompleteInputs);
    QVERIFY(heatMissing.outputs.isEmpty());

    const AiCalcResult heatContra = AiCalcRegistry::execute(
        QStringLiteral("heat_loss_radiators"),
        QJsonObject{
            {QStringLiteral("wall_area_m2"), 20.0},
            {QStringLiteral("R_wall"), 2.0},
            {QStringLiteral("U_wall"), 2.0},
            {QStringLiteral("t_outside_c"), -20.0}
        });
    QVERIFY(!heatContra.ok);
    QCOMPARE(heatContra.status, AiCalcStatus::ContradictoryInputs);

    // 3. electrical_groups_load_drop: multi-group panel + feeder + error/overload cases
    const QJsonArray panelGroups = {
        QJsonObject{{QStringLiteral("name"), QStringLiteral("Gr1_Lighting")}, {QStringLiteral("P_kw"), 1.8}, {QStringLiteral("L_m"), 32.0}, {QStringLiteral("S_mm2"), 1.5}, {QStringLiteral("phases"), 1}, {QStringLiteral("kd"), 0.9}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("Gr2_Sockets")}, {QStringLiteral("P_kw"), 3.5}, {QStringLiteral("L_m"), 28.0}, {QStringLiteral("S_mm2"), 2.5}, {QStringLiteral("phases"), 1}, {QStringLiteral("kd"), 0.8}},
        QJsonObject{{QStringLiteral("name"), QStringLiteral("Gr3_HVAC")}, {QStringLiteral("P_kw"), 12.0}, {QStringLiteral("L_m"), 40.0}, {QStringLiteral("S_mm2"), 6.0}, {QStringLiteral("phases"), 3}, {QStringLiteral("kd"), 0.85}}
    };
    const AiCalcResult eomOk = AiCalcRegistry::execute(
        QStringLiteral("eom_groups"),
        QJsonObject{
            {QStringLiteral("groups"), panelGroups},
            {QStringLiteral("panel_simultaneity"), 0.85},
            {QStringLiteral("feeder_L_m"), 25.0},
            {QStringLiteral("feeder_S_mm2"), 16.0}
        },
        QStringLiteral("gost_32144_2013"));
    QVERIFY(eomOk.ok);
    QCOMPARE(eomOk.procedureId, QStringLiteral("electrical_groups_load_drop"));
    QCOMPARE(eomOk.outputs.value(QStringLiteral("group_count")), 3.0);
    QVERIFY(eomOk.outputs.value(QStringLiteral("P_installed_kw")) > eomOk.outputs.value(QStringLiteral("P_calc_kw")));
    QVERIFY(eomOk.outputs.value(QStringLiteral("total_worst_dU_percent")) > eomOk.outputs.value(QStringLiteral("max_group_dU_percent")));
    QVERIFY(eomOk.outputs.value(QStringLiteral("recommended_main_mcb_a")) >= 20.0);
    QCOMPARE(eomOk.details.value(QStringLiteral("groups")).toArray().size(), 3);

    const AiCalcResult eomOverload = AiCalcRegistry::execute(
        QStringLiteral("electrical_groups_load_drop"),
        QJsonObject{
            {QStringLiteral("groups"), QJsonArray{
                QJsonObject{{QStringLiteral("name"), QStringLiteral("Gr_Overloaded")}, {QStringLiteral("P_kw"), 5.5}, {QStringLiteral("L_m"), 90.0}, {QStringLiteral("S_mm2"), 1.5}, {QStringLiteral("phases"), 1}}
            }}
        });
    QVERIFY(eomOverload.ok);
    QVERIFY(!eomOverload.warnings.isEmpty());
    QVERIFY(!eomOverload.details.value(QStringLiteral("groups")).toArray().first().toObject().value(QStringLiteral("drop_ok")).toBool());

    const AiCalcResult eomEmpty = AiCalcRegistry::execute(
        QStringLiteral("electrical_groups_load_drop"),
        QJsonObject{{QStringLiteral("groups"), QJsonArray{}}});
    QVERIFY(!eomEmpty.ok);
    QCOMPARE(eomEmpty.status, AiCalcStatus::OutOfDomain);

    // 4. hydraulic_pipe_sizing: Q_ls vs Q_kw+delta_t sizing + contradictory/out-of-domain guards
    const AiCalcResult hydThermalOk = AiCalcRegistry::execute(
        QStringLiteral("hydraulic_pipe_sizing"),
        QJsonObject{
            {QStringLiteral("Q_kw"), 40.0},
            {QStringLiteral("delta_t_k"), 20.0},
            {QStringLiteral("L_m"), 42.0},
            {QStringLiteral("system_kind"), QStringLiteral("heating")},
            {QStringLiteral("pipe_material"), QStringLiteral("steel")}
        });
    QVERIFY(hydThermalOk.ok);
    QVERIFY(hydThermalOk.methodologySource.contains(QStringLiteral("СП 30.13330")));
    QVERIFY(hydThermalOk.outputs.value(QStringLiteral("selected_dn_mm")) >= 20.0);
    QVERIFY(hydThermalOk.outputs.value(QStringLiteral("velocity_ms")) <= 1.2);
    QVERIFY(hydThermalOk.outputs.value(QStringLiteral("unit_head_loss_pa_m")) <= 250.0);
    QVERIFY(hydThermalOk.outputs.value(QStringLiteral("total_head_loss_kpa")) > 0.0);

    const AiCalcResult hydMissingDt = AiCalcRegistry::execute(
        QStringLiteral("pipe_sizing"),
        QJsonObject{{QStringLiteral("Q_kw"), 40.0}, {QStringLiteral("L_m"), 25.0}});
    QVERIFY(!hydMissingDt.ok);
    QCOMPARE(hydMissingDt.status, AiCalcStatus::IncompleteInputs);

    const AiCalcResult hydContraFlow = AiCalcRegistry::execute(
        QStringLiteral("hydraulic_pipe_sizing"),
        QJsonObject{{QStringLiteral("Q_ls"), 2.0}, {QStringLiteral("Q_m3h"), 2.0}, {QStringLiteral("L_m"), 25.0}});
    QVERIFY(!hydContraFlow.ok);
    QCOMPARE(hydContraFlow.status, AiCalcStatus::ContradictoryInputs);

    const AiCalcResult hydHugeFlow = AiCalcRegistry::execute(
        QStringLiteral("hydraulic_pipe_sizing"),
        QJsonObject{{QStringLiteral("Q_ls"), 2500.0}, {QStringLiteral("L_m"), 50.0}});
    QVERIFY(!hydHugeFlow.ok);
    QCOMPARE(hydHugeFlow.status, AiCalcStatus::OutOfDomain);

    // 5. preliminary_structural_sizing: beam, rafter, foundation + mandatory disclaimer & guards
    const QString kExpectedDisclaimer = QStringLiteral("предварительный подбор; требует проверки конструктором/МКЭ");

    const AiCalcResult beamOk = AiCalcRegistry::execute(
        QStringLiteral("beam_sizing"),
        QJsonObject{{QStringLiteral("span_m"), 6.0}, {QStringLiteral("q_kn_m"), 18.0}, {QStringLiteral("beam_material"), QStringLiteral("steel")}});
    QVERIFY(beamOk.ok);
    QVERIFY(beamOk.isPreliminary);
    QCOMPARE(beamOk.applicabilityDisclaimer, kExpectedDisclaimer);
    QVERIFY(beamOk.warnings.contains(kExpectedDisclaimer));
    QCOMPARE(beamOk.outputs.value(QStringLiteral("M_max_knm")), 81.0);
    QVERIFY(beamOk.outputs.value(QStringLiteral("strength_utilization")) <= 1.0);
    QVERIFY(beamOk.outputs.value(QStringLiteral("deflection_utilization")) <= 1.0);
    QVERIFY(!beamOk.details.value(QStringLiteral("profile_designation")).toString().isEmpty());

    const AiCalcResult rafterOk = AiCalcRegistry::execute(
        QStringLiteral("rafter_sizing"),
        QJsonObject{
            {QStringLiteral("span_m"), 4.2},
            {QStringLiteral("roof_slope_deg"), 32.0},
            {QStringLiteral("snow_load_kpa"), 2.1},
            {QStringLiteral("rafter_spacing_m"), 0.6}
        });
    QVERIFY(rafterOk.ok);
    QVERIFY(rafterOk.isPreliminary);
    QCOMPARE(rafterOk.applicabilityDisclaimer, kExpectedDisclaimer);
    QVERIFY(rafterOk.outputs.value(QStringLiteral("section_height_mm")) >= 150.0);

    const AiCalcResult foundOk = AiCalcRegistry::execute(
        QStringLiteral("foundation_sizing"),
        QJsonObject{{QStringLiteral("soil_R_kpa"), 220.0}, {QStringLiteral("linear_load_kn_m"), 140.0}, {QStringLiteral("foundation_depth_m"), 1.5}});
    QVERIFY(foundOk.ok);
    QVERIFY(foundOk.isPreliminary);
    QCOMPARE(foundOk.applicabilityDisclaimer, kExpectedDisclaimer);
    QVERIFY(foundOk.outputs.value(QStringLiteral("selected_width_m")) >= foundOk.outputs.value(QStringLiteral("required_width_m")));
    QVERIFY(foundOk.outputs.value(QStringLiteral("pressure_utilization")) <= 1.0);

    const AiCalcResult structContra = AiCalcRegistry::execute(
        QStringLiteral("beam_sizing"),
        QJsonObject{{QStringLiteral("element_type"), QStringLiteral("rafter")}, {QStringLiteral("span_m"), 4.0}, {QStringLiteral("q_kn_m"), 10.0}});
    QVERIFY(!structContra.ok);
    QCOMPARE(structContra.status, AiCalcStatus::ContradictoryInputs);

    const AiCalcResult weakSoil = AiCalcRegistry::execute(
        QStringLiteral("foundation_sizing"),
        QJsonObject{{QStringLiteral("soil_R_kpa"), 25.0}, {QStringLiteral("linear_load_kn_m"), 100.0}, {QStringLiteral("foundation_depth_m"), 1.5}});
    QVERIFY(!weakSoil.ok);
    QCOMPARE(weakSoil.status, AiCalcStatus::OutOfDomain);
    QVERIFY(weakSoil.isPreliminary);
    QCOMPARE(weakSoil.applicabilityDisclaimer, kExpectedDisclaimer);

    // 6. Agent tool schemas, access policy & AiAgentService::executeTool roundtrip
    QVERIFY(AiToolAccessPolicy::hasCoreDescriptor(QStringLiteral("run_engineering_calc")));
    QVERIFY(AiToolAccessPolicy::descriptorForTool(QStringLiteral("run_engineering_calc")).readOnlyByDefault);

    bool schemaHasRunCalc = false;
    for (const QJsonValue& tv : AiAgentService::coreToolDefinitions()) {
        if (tv.toObject().value(QStringLiteral("name")).toString() == QLatin1String("run_engineering_calc")) {
            schemaHasRunCalc = true;
            break;
        }
    }
    QVERIFY(schemaHasRunCalc);

    AiAgentService svc;
    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly();

    const QJsonObject toolList = svc.executeTool(
        QStringLiteral("run_engineering_calc"),
        QJsonObject{{QStringLiteral("action"), QStringLiteral("list_procedures")}},
        roCtx);
    QVERIFY(toolList.value(QStringLiteral("ok")).toBool());
    QVERIFY(toolList.value(QStringLiteral("result")).toObject().value(QStringLiteral("procedures")).toArray().size() >= 8);

    const QJsonObject toolExec = svc.executeTool(
        QStringLiteral("run_engineering_calc"),
        QJsonObject{
            {QStringLiteral("procedure"), QStringLiteral("preliminary_structural_sizing")},
            {QStringLiteral("inputs"), QJsonObject{
                {QStringLiteral("element_type"), QStringLiteral("beam")},
                {QStringLiteral("span_m"), 5.0},
                {QStringLiteral("q_kn_m"), 12.0}
            }}
        },
        roCtx);
    QVERIFY(toolExec.value(QStringLiteral("ok")).toBool());
    const QJsonObject toolExecRes = toolExec.value(QStringLiteral("result")).toObject();
    QVERIFY(toolExecRes.value(QStringLiteral("is_preliminary")).toBool());
    QCOMPARE(toolExecRes.value(QStringLiteral("applicability_disclaimer")).toString(), kExpectedDisclaimer);

    const QJsonObject legacyAlias = svc.executeTool(
        QStringLiteral("engineering_calc"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("registry")},
            {QStringLiteral("procedure"), QStringLiteral("hydraulic_pipe_sizing")},
            {QStringLiteral("inputs"), QJsonObject{{QStringLiteral("Q_ls"), 1.5}, {QStringLiteral("L_m"), 30.0}}}
        },
        roCtx);
    QVERIFY(legacyAlias.value(QStringLiteral("ok")).toBool());

    const QJsonObject toolErr = svc.executeTool(
        QStringLiteral("run_engineering_calc"),
        QJsonObject{{QStringLiteral("procedure"), QStringLiteral("heat_loss_radiators")}, {QStringLiteral("inputs"), QJsonObject{}}},
        roCtx);
    QVERIFY(!toolErr.value(QStringLiteral("ok")).toBool());
    QCOMPARE(toolErr.value(QStringLiteral("result")).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("incomplete_inputs"));
}

void tst_AiEng::testBim3d04OptionalStepIgesCliAdapterMockAndMissingGuard()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString stepPath = tmp.filePath(QStringLiteral("flange.stp"));
    QString stepErr;
    QVERIFY2(AiIfcSyntheticCorpus::writeMechanicalStepAp214(stepPath, &stepErr), qPrintable(stepErr));

    const QString ifcPath = tmp.filePath(QStringLiteral("model.ifc"));
    QString ifcErr;
    QVERIFY2(AiIfcSyntheticCorpus::writeSyntheticIfc4(ifcPath, &ifcErr), qPrintable(ifcErr));

    const QString txtPath = tmp.filePath(QStringLiteral("notes.txt"));
    {
        QFile tf(txtPath);
        QVERIFY(tf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
        tf.write("not a 3d CAD file\n");
    }

    const QString igsPath = tmp.filePath(QStringLiteral("flange.igs"));
    {
        QFile igf(igsPath);
        QVERIFY(igf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
        igf.write("Synthetic IGES 5.3 flange model                                         S0000001\n");
        igf.write("1H,,1H;,8Hflange.s,8Hflange.i,16HAiCoreSynthetic,16H5.3 (IGES 5.3),   G0000001\n");
        igf.write("S      1G      1D      0P      0                                        T0000001\n");
    }

    auto writeExecScript = [&](const QString &baseName, const QByteArray &winCmd, const QByteArray &unixSh) -> QString {
#ifdef Q_OS_WIN
        Q_UNUSED(unixSh);
        const QString p = tmp.filePath(baseName + QStringLiteral(".cmd"));
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        f.write(winCmd);
        f.close();
        return p;
#else
        Q_UNUSED(winCmd);
        const QString p = tmp.filePath(baseName + QStringLiteral(".sh"));
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        f.write(unixSh);
        f.close();
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                         QFileDevice::ReadUser | QFileDevice::ExeUser |
                         QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                         QFileDevice::ReadOther | QFileDevice::ExeOther);
        return p;
#endif
    };

    const QString mockOkCli = writeExecScript(
        QStringLiteral("mock_occt_ok"),
        QByteArrayLiteral(
            "@echo off\r\n"
            "if \"%AICORE_MECH3D_MODE%\"==\"convert_to_stl\" (\r\n"
            "  if not \"%AICORE_MECH3D_OUTPUT%\"==\"\" (\r\n"
            "    >\"%AICORE_MECH3D_OUTPUT%\" echo solid mock_flange\r\n"
            "    >>\"%AICORE_MECH3D_OUTPUT%\" echo endsolid mock_flange\r\n"
            "  )\r\n"
            ")\r\n"
            ">\"%AICORE_MECH3D_RESULT%\" echo {\"schema\":\"STEP_AP214\",\"solids_count\":2,\"parts_count\":3,\"faces_count\":18,\"volume_mm3\":12500.5,\"surface_area_mm2\":4200.0,\"bbox_mm\":{\"min\":[0,0,0],\"max\":[120,80,60]},\"parts\":[{\"name\":\"ValveBody\",\"solids\":1},{\"name\":\"Flange\",\"solids\":1}]}\r\n"
            "exit /b 0\r\n"),
        QByteArrayLiteral(
            "#!/bin/sh\n"
            "if [ \"$AICORE_MECH3D_MODE\" = \"convert_to_stl\" ] && [ -n \"$AICORE_MECH3D_OUTPUT\" ]; then\n"
            "  printf 'solid mock_flange\\nendsolid mock_flange\\n' > \"$AICORE_MECH3D_OUTPUT\"\n"
            "fi\n"
            "cat > \"$AICORE_MECH3D_RESULT\" <<'EOF'\n"
            "{\"schema\":\"STEP_AP214\",\"solids_count\":2,\"parts_count\":3,\"faces_count\":18,\"volume_mm3\":12500.5,\"surface_area_mm2\":4200.0,\"bbox_mm\":{\"min\":[0,0,0],\"max\":[120,80,60]},\"parts\":[{\"name\":\"ValveBody\",\"solids\":1},{\"name\":\"Flange\",\"solids\":1}]}\n"
            "EOF\n"));
    QVERIFY(!mockOkCli.isEmpty());

    const QString mockFailCli = writeExecScript(
        QStringLiteral("mock_occt_fail"),
        QByteArrayLiteral("@echo off\r\necho mock occt failure >&2\r\nexit /b 42\r\n"),
        QByteArrayLiteral("#!/bin/sh\necho mock occt failure >&2\nexit 42\n"));
    QVERIFY(!mockFailCli.isEmpty());

    const QString mockNoOutCli = writeExecScript(
        QStringLiteral("mock_occt_noout"),
        QByteArrayLiteral(
            "@echo off\r\n"
            ">\"%AICORE_MECH3D_RESULT%\" echo {\"schema\":\"STEP_AP214\",\"solids_count\":1}\r\n"
            "exit /b 0\r\n"),
        QByteArrayLiteral(
            "#!/bin/sh\n"
            "printf '{\"schema\":\"STEP_AP214\",\"solids_count\":1}\\n' > \"$AICORE_MECH3D_RESULT\"\n"));
    QVERIFY(!mockNoOutCli.isEmpty());

    const QString mockSlowCli = writeExecScript(
        QStringLiteral("mock_occt_slow"),
        QByteArrayLiteral(
            "@echo off\r\n"
            "ping -n 8 127.0.0.1 >nul 2>&1\r\n"
            ">\"%AICORE_MECH3D_RESULT%\" echo {\"schema\":\"STEP_AP214\",\"solids_count\":1}\r\n"),
        QByteArrayLiteral(
            "#!/bin/sh\n"
            "sleep 5\n"
            "printf '{\"schema\":\"STEP_AP214\",\"solids_count\":1}\\n' > \"$AICORE_MECH3D_RESULT\"\n"));
    QVERIFY(!mockSlowCli.isEmpty());

    // 1. Policy descriptor, effect classification, and group routing checks
    QVERIFY(AiToolAccessPolicy::hasCoreDescriptor(QStringLiteral("inspect_step_iges")));
    QCOMPARE(AiToolAccessPolicy::evaluateEffects(
                 QStringLiteral("inspect_step_iges"),
                 QJsonObject{{QStringLiteral("mode"), QStringLiteral("capabilities")}}),
             AiToolEffects(AiToolEffect::None));
    const AiToolEffects inspectEffects = AiToolAccessPolicy::evaluateEffects(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("inspect")}});
    QVERIFY(inspectEffects.testFlag(AiToolEffect::ExternalProcess));
    QVERIFY(!inspectEffects.testFlag(AiToolEffect::ExportFile));
    const AiToolEffects convertEffects = AiToolAccessPolicy::evaluateEffects(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("convert_to_stl")}});
    QVERIFY(convertEffects.testFlag(AiToolEffect::ExternalProcess));
    QVERIFY(convertEffects.testFlag(AiToolEffect::ExportFile));
    QVERIFY(AiAgentService::detectToolGroupsForContext(
                QStringLiteral("Проверь геометрию клапана STEP"),
                {QStringLiteral("stp")})
                .contains(QStringLiteral("bim")));

    // 2. Missing/disabled CLI adapter detection diagnostics
    const AiMechanical3dAdapterInfo disabledInfo = AiCadOfficeEngine::detectMechanical3dCliAdapter(QStringLiteral("__none__"), true);
    QVERIFY(!disabledInfo.available);
    QCOMPARE(disabledInfo.backendKind, QStringLiteral("none"));
    QCOMPARE(disabledInfo.source, QStringLiteral("override"));
    QVERIFY(!disabledInfo.diagnostic.isEmpty());

    const QString nonexistentCli = tmp.filePath(QStringLiteral("nonexistent_freecad_cli.exe"));
    const AiMechanical3dAdapterInfo missingInfo = AiCadOfficeEngine::detectMechanical3dCliAdapter(nonexistentCli, true);
    QVERIFY(!missingInfo.available);
    QCOMPARE(missingInfo.backendKind, QStringLiteral("none"));
    QVERIFY(!missingInfo.diagnostic.isEmpty());

    AiAgentService svc;
    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly();
    const AiToolExecutionContext trustedCtx = AiToolExecutionContext::makeTrustedProgrammatic();

    // capabilities succeeds under read-only context even when disabled
    const QJsonObject capsDisabled = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("capabilities")},
            {QStringLiteral("adapter_cli_path"), QStringLiteral("__none__")},
            {QStringLiteral("skip_system_discovery"), true}
        },
        roCtx);
    QVERIFY(capsDisabled.value(QStringLiteral("ok")).toBool());
    QVERIFY(!capsDisabled.value(QStringLiteral("result")).toObject().value(QStringLiteral("available")).toBool());

    // inspect under read-only context must be rejected by access policy (ExternalProcess)
    const QJsonObject roInspectDenied = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), stepPath},
            {QStringLiteral("adapter_cli_path"), mockOkCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        roCtx);
    QVERIFY(!roInspectDenied.value(QStringLiteral("ok")).toBool());
    QVERIFY(roInspectDenied.value(QStringLiteral("denied")).toBool());
    QCOMPARE(roInspectDenied.value(QStringLiteral("denial_code")).toString(), QStringLiteral("external_process_forbidden"));

    // missing external adapter on inspect returns adapter_unavailable with sniffed STEP header
    const QJsonObject unavailableRes = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), stepPath},
            {QStringLiteral("adapter_cli_path"), nonexistentCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY(!unavailableRes.value(QStringLiteral("ok")).toBool());
    QCOMPARE(unavailableRes.value(QStringLiteral("error_code")).toString(), QStringLiteral("adapter_unavailable"));
    QCOMPARE(unavailableRes.value(QStringLiteral("detected_header_format")).toString(), QStringLiteral("step_ap214"));

    // 3. Working mock CLI roundtrips (capabilities, STEP AP214 inspect, IGES 5.3 inspect, convert_to_stl)
    const QJsonObject capsOk = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("capabilities")},
            {QStringLiteral("adapter_cli_path"), mockOkCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        roCtx);
    QVERIFY(capsOk.value(QStringLiteral("ok")).toBool());
    const QJsonObject capsOkRes = capsOk.value(QStringLiteral("result")).toObject();
    QVERIFY(capsOkRes.value(QStringLiteral("available")).toBool());
    QCOMPARE(capsOkRes.value(QStringLiteral("backend_kind")).toString(), QStringLiteral("occt_cli"));
    QCOMPARE(capsOkRes.value(QStringLiteral("source")).toString(), QStringLiteral("override"));

    const QJsonObject stepInspect = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), stepPath},
            {QStringLiteral("adapter_cli_path"), mockOkCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY2(stepInspect.value(QStringLiteral("ok")).toBool(), qPrintable(stepInspect.value(QStringLiteral("error")).toString()));
    const QJsonObject stepRes = stepInspect.value(QStringLiteral("result")).toObject();
    QCOMPARE(stepRes.value(QStringLiteral("mode")).toString(), QStringLiteral("inspect"));
    QCOMPARE(stepRes.value(QStringLiteral("detected_header_format")).toString(), QStringLiteral("step_ap214"));
    QCOMPARE(stepRes.value(QStringLiteral("solids_count")).toInt(), 2);
    QCOMPARE(stepRes.value(QStringLiteral("parts_count")).toInt(), 3);
    QCOMPARE(stepRes.value(QStringLiteral("faces_count")).toInt(), 18);
    QCOMPARE(stepRes.value(QStringLiteral("parts")).toArray().size(), 2);

    const QJsonObject igesInspect = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), igsPath},
            {QStringLiteral("adapter_cli_path"), mockOkCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY2(igesInspect.value(QStringLiteral("ok")).toBool(), qPrintable(igesInspect.value(QStringLiteral("error")).toString()));
    QCOMPARE(igesInspect.value(QStringLiteral("result")).toObject().value(QStringLiteral("detected_header_format")).toString(),
             QStringLiteral("iges_5_3"));

    const QString outStlPath = tmp.filePath(QStringLiteral("exported_flange.stl"));
    const QJsonObject stlConv = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("convert_to_stl")},
            {QStringLiteral("file_path"), stepPath},
            {QStringLiteral("output_path"), outStlPath},
            {QStringLiteral("adapter_cli_path"), mockOkCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY2(stlConv.value(QStringLiteral("ok")).toBool(), qPrintable(stlConv.value(QStringLiteral("error")).toString()));
    QVERIFY(QFileInfo::exists(outStlPath));
    QVERIFY(QFileInfo(outStlPath).size() > 0);
    QCOMPARE(stlConv.value(QStringLiteral("result")).toObject().value(QStringLiteral("output_path")).toString(),
             QFileInfo(outStlPath).absoluteFilePath());

    // 4. Error inputs and failing/silent adapter guards
    const QJsonObject missingSrc = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), tmp.filePath(QStringLiteral("missing.step"))},
            {QStringLiteral("adapter_cli_path"), mockOkCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY(!missingSrc.value(QStringLiteral("ok")).toBool());
    QCOMPARE(missingSrc.value(QStringLiteral("error_code")).toString(), QStringLiteral("missing_source"));

    const QJsonObject badExt = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), txtPath},
            {QStringLiteral("adapter_cli_path"), mockOkCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY(!badExt.value(QStringLiteral("ok")).toBool());
    QCOMPARE(badExt.value(QStringLiteral("error_code")).toString(), QStringLiteral("unsupported_format"));

    const QJsonObject ifcGuard = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), ifcPath},
            {QStringLiteral("adapter_cli_path"), mockOkCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY(!ifcGuard.value(QStringLiteral("ok")).toBool());
    QCOMPARE(ifcGuard.value(QStringLiteral("error_code")).toString(), QStringLiteral("use_native_ifc_engine"));

    const QJsonObject badMode = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("remesh_invalid")},
            {QStringLiteral("file_path"), stepPath}
        },
        trustedCtx);
    QVERIFY(!badMode.value(QStringLiteral("ok")).toBool());
    QCOMPARE(badMode.value(QStringLiteral("error_code")).toString(), QStringLiteral("unsupported_mode"));

    const QJsonObject failExit = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), stepPath},
            {QStringLiteral("adapter_cli_path"), mockFailCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY(!failExit.value(QStringLiteral("ok")).toBool());
    QCOMPARE(failExit.value(QStringLiteral("error_code")).toString(), QStringLiteral("adapter_failed"));
    QCOMPARE(failExit.value(QStringLiteral("exit_code")).toInt(), 42);

    const QJsonObject missingOut = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("convert_to_stl")},
            {QStringLiteral("file_path"), stepPath},
            {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("never_written.stl"))},
            {QStringLiteral("adapter_cli_path"), mockNoOutCli},
            {QStringLiteral("skip_system_discovery"), true}
        },
        trustedCtx);
    QVERIFY(!missingOut.value(QStringLiteral("ok")).toBool());
    QCOMPARE(missingOut.value(QStringLiteral("error_code")).toString(), QStringLiteral("missing_output"));

    // 5. Timeout and pre-cancelled execution guards
    QElapsedTimer timer;
    timer.start();
    const QJsonObject timedOut = svc.executeTool(
        QStringLiteral("inspect_step_iges"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inspect")},
            {QStringLiteral("file_path"), stepPath},
            {QStringLiteral("adapter_cli_path"), mockSlowCli},
            {QStringLiteral("skip_system_discovery"), true},
            {QStringLiteral("timeout_ms"), 400}
        },
        trustedCtx);
    QVERIFY(!timedOut.value(QStringLiteral("ok")).toBool());
    QCOMPARE(timedOut.value(QStringLiteral("error_code")).toString(), QStringLiteral("timeout"));
    QVERIFY(timedOut.value(QStringLiteral("process_terminated")).toBool());
    QVERIFY(timer.elapsed() < 5000);

    std::atomic_bool cancelFlag{true};
    const AiToolCancelScope cancelScope(&cancelFlag);
    const QJsonObject canceledRes = AiCadOfficeEngine::inspectOrConvertStepIges(QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("inspect")},
        {QStringLiteral("file_path"), stepPath},
        {QStringLiteral("adapter_cli_path"), mockOkCli},
        {QStringLiteral("skip_system_discovery"), true}
    });
    QVERIFY(!canceledRes.value(QStringLiteral("ok")).toBool());
    QCOMPARE(canceledRes.value(QStringLiteral("error_code")).toString(), QStringLiteral("cancelled"));
}

void tst_AiEng::testGableRoof3dIfcPrismAndRenderer()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    AiAgentService svc;
    const AiToolExecutionContext trustedCtx = AiToolExecutionContext::makeTrustedProgrammatic();

    // Helper: minimal 2-story building IR with configurable roof type & ridge axis
    auto makeHouseTwin = [](const QString &roofType, const QString &ridgeAxis) {
        return QJsonObject{
            {QStringLiteral("schema_version"), 1},
            {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
            {QStringLiteral("project"), QJsonObject{
                {QStringLiteral("code"), QStringLiteral("ROOF-TEST-01")},
                {QStringLiteral("name"), QStringLiteral("Roof Test House")},
                {QStringLiteral("stage"), QStringLiteral("Р")},
                {QStringLiteral("units"), QStringLiteral("mm")}
            }},
            {QStringLiteral("datums"), QJsonObject{
                {QStringLiteral("x"), QJsonArray{
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("1")}, {QStringLiteral("coord_mm"), 0}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("2")}, {QStringLiteral("coord_mm"), 10000}}
                }},
                {QStringLiteral("y"), QJsonArray{
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("А")}, {QStringLiteral("coord_mm"), 0}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("Б")}, {QStringLiteral("coord_mm"), 8000}}
                }},
                {QStringLiteral("z"), QJsonArray{
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("L1")}, {QStringLiteral("name"), QStringLiteral("1-й этаж")}, {QStringLiteral("coord_mm"), 0},
                                {QStringLiteral("meta"), QJsonObject{{QStringLiteral("slab_thickness_mm"), 200}, {QStringLiteral("clear_height_mm"), 3000}}}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("L2")}, {QStringLiteral("name"), QStringLiteral("Чердак")}, {QStringLiteral("coord_mm"), 3200},
                                {QStringLiteral("meta"), QJsonObject{{QStringLiteral("slab_thickness_mm"), 200}, {QStringLiteral("clear_height_mm"), 2800}}}}
                }}
            }},
            {QStringLiteral("domain_data"), QJsonObject{
                {QStringLiteral("wall_types"), QJsonArray{
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("WT_EXT")}, {QStringLiteral("thickness_mm"), 400}, {QStringLiteral("load_bearing"), true}}
                }},
                {QStringLiteral("walls"), QJsonArray{
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("W1_S")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                                {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}},
                                {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("W1_N")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                                {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}},
                                {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("W1_W")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                                {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}},
                                {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}},
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("W1_E")}, {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                                {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("А")}}},
                                {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("Б")}}}}
                }},
                {QStringLiteral("openings"), QJsonArray{}},
                {QStringLiteral("rooms"), QJsonArray{
                    QJsonObject{{QStringLiteral("id"), QStringLiteral("R1")}, {QStringLiteral("number"), QStringLiteral("1")}, {QStringLiteral("name"), QStringLiteral("Зал")},
                                {QStringLiteral("level"), QStringLiteral("L1")}, {QStringLiteral("bounds_mm"), QJsonArray{200, 200, 9800, 7800}}, {QStringLiteral("area_m2"), 73.0}}
                }},
                {QStringLiteral("roof"), QJsonObject{
                    {QStringLiteral("type"), roofType},
                    {QStringLiteral("base_level"), QStringLiteral("L2")},
                    {QStringLiteral("ridge_elevation_mm"), 6200},
                    {QStringLiteral("slope_deg"), 30.0},
                    {QStringLiteral("overhang_mm"), 500},
                    {QStringLiteral("ridge_axis"), ridgeAxis}
                }}
            }}
        };
    };

    // 1. Gable roof along X emits arbitrary closed triangular profile + .GABLE_ROOF.
    const QString gableXPath = tmp.filePath(QStringLiteral("gable_x.ifc"));
    const QJsonObject gableXRes = svc.executeTool(
        QStringLiteral("build_ifc_from_twin"),
        QJsonObject{
            {QStringLiteral("twin_json"), makeHouseTwin(QStringLiteral("gable"), QStringLiteral("x"))},
            {QStringLiteral("output_path"), gableXPath},
            {QStringLiteral("schema"), QStringLiteral("IFC4")},
            {QStringLiteral("run_audit"), true}
        },
        trustedCtx);
    QVERIFY2(gableXRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(gableXRes).toJson(QJsonDocument::Compact))));
    {
        QFile f(gableXPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString step = QString::fromUtf8(f.readAll());
        QVERIFY(step.contains(QLatin1String(".GABLE_ROOF.")));
        QVERIFY(step.contains(QLatin1String("IFCARBITRARYCLOSEDPROFILEDEF")));
        QVERIFY(step.contains(QLatin1String("IFCPOLYLINE")));
    }

    // 2. Gable roof along Y also succeeds and preserves valid world AABB (zMin ~3.2 m, zMax ~6.2 m).
    const QString gableYPath = tmp.filePath(QStringLiteral("gable_y.ifc"));
    const QJsonObject gableYRes = svc.executeTool(
        QStringLiteral("build_ifc_from_twin"),
        QJsonObject{
            {QStringLiteral("twin_json"), makeHouseTwin(QStringLiteral("gable"), QStringLiteral("y"))},
            {QStringLiteral("output_path"), gableYPath},
            {QStringLiteral("schema"), QStringLiteral("IFC4")},
            {QStringLiteral("run_audit"), true}
        },
        trustedCtx);
    QVERIFY2(gableYRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(gableYRes).toJson(QJsonDocument::Compact))));

    // 3. Flat roof still emits .FLAT_ROOF. + rectangle extrusion (no regression).
    const QString flatPath = tmp.filePath(QStringLiteral("flat.ifc"));
    const QJsonObject flatRes = svc.executeTool(
        QStringLiteral("build_ifc_from_twin"),
        QJsonObject{
            {QStringLiteral("twin_json"), makeHouseTwin(QStringLiteral("flat"), QStringLiteral("x"))},
            {QStringLiteral("output_path"), flatPath},
            {QStringLiteral("schema"), QStringLiteral("IFC4")},
            {QStringLiteral("run_audit"), true}
        },
        trustedCtx);
    QVERIFY2(flatRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(flatRes).toJson(QJsonDocument::Compact))));
    {
        QFile f(flatPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString step = QString::fromUtf8(f.readAll());
        QVERIFY(step.contains(QLatin1String(".FLAT_ROOF.")));
        QVERIFY(!step.contains(QLatin1String("IFCARBITRARYCLOSEDPROFILEDEF")));
    }

    // 4. Verify geometry provider world AABB + 3D renderer triangular silhouette (gable vs flat differ in west view).
    auto checkRoofAabb = [](const QString &ifcFile) {
        const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcFile);
        QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));
        const AiIfcGeometryProviderReport geom = AiIfcGeometryProvider::extractFromIfcFile(ifcFile, idx);
        QVERIFY2(geom.ok, qPrintable(geom.errorMessage));
        bool foundRoof = false;
        for (const AiIfcIndexedElement &el : idx.elements()) {
            if (el.ifcClass == QLatin1String("IFCROOF")) {
                foundRoof = true;
                const AiIfcElementGeometry *optG = geom.findByStepId(el.address.stepId);
                QVERIFY(optG != nullptr && optG->worldBounds.valid);
                QVERIFY(qAbs(optG->worldBounds.min.z - 3.2) < 0.25);
                QVERIFY(qAbs(optG->worldBounds.max.z - 6.2) < 0.25);
                QVERIFY((optG->worldBounds.max.x - optG->worldBounds.min.x) > 10.5);
                QVERIFY((optG->worldBounds.max.y - optG->worldBounds.min.y) > 8.5);
            }
        }
        QVERIFY(foundRoof);
    };
    checkRoofAabb(gableXPath);
    checkRoofAabb(gableYPath);

    AiIfc3dScene gableScene, flatScene;
    QString err;
    QVERIFY2(gableScene.loadFromIfcFile(gableXPath, &err), qPrintable(err));
    QVERIFY2(flatScene.loadFromIfcFile(flatPath, &err), qPrintable(err));
    AiIfc3dRenderOptions opts;
    opts.widthPx = 640;
    opts.heightPx = 480;
    opts.camera = AiIfc3dCamera::fromPreset(QStringLiteral("west"));
    opts.showAxesAndLegend = false;
    opts.showWireframeEdges = true;
    const QImage gableWestImg = gableScene.render(opts);
    const QImage flatWestImg = flatScene.render(opts);
    QVERIFY(!gableWestImg.isNull() && !flatWestImg.isNull());
    QVERIFY2(gableWestImg != flatWestImg, "Gable 3D west view must differ from flat box roof!");
    // Also verify clipped Z section renders cleanly without crashing
    opts.clipZEnabled = true;
    opts.clipZMaxMeters = 4.7;
    const QImage clippedGableImg = gableScene.render(opts);
    QVERIFY(!clippedGableImg.isNull());
}

void tst_AiEng::testUniversal3dGeometryPrimitivesAndZeroHeuristicRenderer()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    AiAgentService svc;
    const AiToolExecutionContext trustedCtx = AiToolExecutionContext::makeTrustedProgrammatic();

    // Pure non-building Twin: ZERO walls, ZERO rooms, ZERO roof, EMPTY levels!
    const QJsonObject universalTwin{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("domain"), QStringLiteral("universal_3d_v1")},
        {QStringLiteral("project"), QJsonObject{
            {QStringLiteral("code"), QStringLiteral("UNI3D-01")},
            {QStringLiteral("name"), QStringLiteral("Universal 3D Assembly")},
            {QStringLiteral("units"), QStringLiteral("mm")}
        }},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("NODE_PRISM")},
                {QStringLiteral("kind"), QStringLiteral("bracket")},
                {QStringLiteral("name"), QStringLiteral("Кронштейн призматический")},
                {QStringLiteral("material"), QStringLiteral("Сталь 45")},
                {QStringLiteral("ifc_class"), QStringLiteral("IFCBUILDINGELEMENTPROXY")},
                {QStringLiteral("geometry_3d"), QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("extrude_polygon")},
                    {QStringLiteral("polygon"), QJsonArray{
                        QJsonArray{0, 0},
                        QJsonArray{2000, 0},
                        QJsonArray{2000, 800},
                        QJsonArray{1000, 1600},
                        QJsonArray{0, 800}
                    }},
                    {QStringLiteral("depth_mm"), 1500},
                    {QStringLiteral("origin_mm"), QJsonArray{0, 0, 0}},
                    {QStringLiteral("axis_z"), QJsonArray{1, 0, 0}},
                    {QStringLiteral("axis_x"), QJsonArray{0, 1, 0}}
                }}
            },
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("NODE_CYL")},
                {QStringLiteral("kind"), QStringLiteral("support")},
                {QStringLiteral("name"), QStringLiteral("Опора цилиндрическая")},
                {QStringLiteral("material"), QStringLiteral("Алюминий АМг6")},
                {QStringLiteral("ifc_class"), QStringLiteral("IFCCOLUMN")},
                {QStringLiteral("geometry_3d"), QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("cylinder")},
                    {QStringLiteral("radius_mm"), 600},
                    {QStringLiteral("depth_mm"), 2400},
                    {QStringLiteral("origin_mm"), QJsonArray{4000, 1000, 0}},
                    {QStringLiteral("axis_z"), QJsonArray{0, 0, 1}}
                }}
            },
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("NODE_PYRAMID")},
                {QStringLiteral("kind"), QStringLiteral("shell")},
                {QStringLiteral("name"), QStringLiteral("Шатровая оболочка (mesh)")},
                {QStringLiteral("material"), QStringLiteral("Бетон B25")},
                {QStringLiteral("ifc_class"), QStringLiteral("IFCBUILDINGELEMENTPROXY")},
                {QStringLiteral("geometry_3d"), QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("mesh")},
                    {QStringLiteral("vertices_mm"), QJsonArray{
                        QJsonArray{6000, 0, 0},
                        QJsonArray{8400, 0, 0},
                        QJsonArray{8400, 2400, 0},
                        QJsonArray{6000, 2400, 0},
                        QJsonArray{7200, 1200, 1800}
                    }},
                    {QStringLiteral("faces"), QJsonArray{
                        QJsonArray{0, 1, 4},
                        QJsonArray{1, 2, 4},
                        QJsonArray{2, 3, 4},
                        QJsonArray{3, 0, 4},
                        QJsonArray{0, 3, 2, 1}
                    }}
                }}
            },
            // Invalid geometry_3d entries must be gracefully skipped without crashing
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("NODE_BAD_KIND")},
                {QStringLiteral("geometry_3d"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("unknown_shape_xyz")}}}
            },
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("NODE_BAD_POLY")},
                {QStringLiteral("geometry_3d"), QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("extrude_polygon")},
                    {QStringLiteral("polygon"), QJsonArray{QJsonArray{0, 0}, QJsonArray{10, 0}}},
                    {QStringLiteral("depth_mm"), 100}
                }}
            }
        }}
    };

    const QString ifcPath = tmp.filePath(QStringLiteral("universal_3d.ifc"));
    const QJsonObject buildRes = svc.executeTool(
        QStringLiteral("build_ifc_from_twin"),
        QJsonObject{
            {QStringLiteral("twin_json"), universalTwin},
            {QStringLiteral("output_path"), ifcPath},
            {QStringLiteral("schema"), QStringLiteral("IFC4")},
            {QStringLiteral("fail_on_validation_errors"), false},
            {QStringLiteral("include_slabs_and_roof"), false},
            {QStringLiteral("run_audit"), true}
        },
        trustedCtx);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));
    QCOMPARE(buildRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("proxy_count")).toInt(0), 3);

    {
        QFile f(ifcPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString step = QString::fromUtf8(f.readAll());
        QVERIFY(step.contains(QLatin1String("IFCARBITRARYCLOSEDPROFILEDEF")));
        QVERIFY(step.contains(QLatin1String("IFCCIRCLEPROFILEDEF")));
        QVERIFY(step.contains(QLatin1String("IFCTRIANGULATEDFACESET")));
        QVERIFY(step.contains(QLatin1String("IFCCARTESIANPOINTLIST3D")));
        QVERIFY(!step.contains(QLatin1String("NODE_BAD_KIND")));
        QVERIFY(!step.contains(QLatin1String("NODE_BAD_POLY")));
    }

    // 2. Audit reports IFC4 with zero errors
    const QJsonObject audRes = AiBimEngine::auditIfcModel(QJsonObject{
        {QStringLiteral("file_path"), ifcPath},
        {QStringLiteral("expected_code"), QStringLiteral("UNI3D-01")}
    });
    QVERIFY2(audRes.value(QStringLiteral("ok")).toBool(false),
             qPrintable(QString::fromUtf8(QJsonDocument(audRes).toJson(QJsonDocument::Compact))));
    QCOMPARE(audRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("schema")).toString(),
             QStringLiteral("IFC4"));
    QCOMPARE(audRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("error_count")).toInt(-1), 0);

    // 3. Geometry provider extracts true surfaceFaces for all 3 universal primitives
    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcPath);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));
    const AiIfcGeometryProviderReport geom = AiIfcGeometryProvider::extractFromIfcFile(ifcPath, idx);
    QVERIFY2(geom.ok, qPrintable(geom.errorMessage));

    int prismFaces = 0, cylFaces = 0, pyrFaces = 0;
    for (const AiIfcIndexedElement &el : idx.elements()) {
        const AiIfcElementGeometry *g = geom.findByStepId(el.address.stepId);
        if (!g) continue;
        if (el.tag == QLatin1String("NODE_PRISM")) {
            prismFaces = g->surfaceFaces.size();
            QVERIFY(g->worldBounds.valid);
            QVERIFY(qAbs((g->worldBounds.max.x - g->worldBounds.min.x) - 1.5) < 0.05);
            QVERIFY(qAbs((g->worldBounds.max.y - g->worldBounds.min.y) - 2.0) < 0.05);
            QVERIFY(qAbs((g->worldBounds.max.z - g->worldBounds.min.z) - 1.6) < 0.05);
        } else if (el.tag == QLatin1String("NODE_CYL")) {
            cylFaces = g->surfaceFaces.size();
            QVERIFY(g->worldBounds.valid);
            QVERIFY(qAbs((g->worldBounds.max.x - g->worldBounds.min.x) - 1.2) < 0.05);
            QVERIFY(qAbs((g->worldBounds.max.y - g->worldBounds.min.y) - 1.2) < 0.05);
            QVERIFY(qAbs((g->worldBounds.max.z - g->worldBounds.min.z) - 2.4) < 0.05);
        } else if (el.tag == QLatin1String("NODE_PYRAMID")) {
            pyrFaces = g->surfaceFaces.size();
            QVERIFY(g->worldBounds.valid);
            QVERIFY(qAbs((g->worldBounds.max.x - g->worldBounds.min.x) - 2.4) < 0.05);
            QVERIFY(qAbs((g->worldBounds.max.y - g->worldBounds.min.y) - 2.4) < 0.05);
            QVERIFY(qAbs((g->worldBounds.max.z - g->worldBounds.min.z) - 1.8) < 0.05);
        }
    }
    QCOMPARE(prismFaces, 7); // 5 side quads + 2 pentagonal caps
    QVERIFY(cylFaces >= 18); // at least 16 side quads + 2 circular caps; larger circles are divided finer
    QCOMPARE(pyrFaces, 6);   // 4 triangular slopes + 2 triangles for base quad

    // 4. Zero-heuristic renderer draws all 3 shapes cleanly, supports Z clipping and hit-testing
    AiIfc3dScene scene;
    QString err;
    QVERIFY2(scene.loadFromIfcFile(ifcPath, &err), qPrintable(err));
    QCOMPARE(scene.elementCount(), 3);

    AiIfc3dRenderOptions opts;
    opts.widthPx = 640;
    opts.heightPx = 480;
    opts.camera = AiIfc3dCamera::fromPreset(QStringLiteral("iso_sw"));
    opts.showAxesAndLegend = false;
    opts.showWireframeEdges = true;
    const QImage isoImg = scene.render(opts);
    QVERIFY(!isoImg.isNull());

    opts.clipZEnabled = true;
    opts.clipZMaxMeters = 1.0;
    const QImage clippedImg = scene.render(opts);
    QVERIFY(!clippedImg.isNull());
    QVERIFY(clippedImg != isoImg);

    opts.clipZEnabled = false;
    bool hitAny = false;
    for (int y = 120; y <= 360 && !hitAny; y += 20) {
        for (int x = 120; x <= 520 && !hitAny; x += 20) {
            if (scene.hitTest(QPointF(x, y), opts).hit) {
                hitAny = true;
            }
        }
    }
    QVERIFY(hitAny);
}

void tst_AiEng::testZBufferOcclusionNoPopThroughAndExactHitTest()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // Build a synthetic IFC4 scene where a large horizontal slab spans beneath a front opaque wall
    // (centroid Painter's Algorithm frequently flipped them or let the slab pop through).
    const QJsonObject twin{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
        {QStringLiteral("project"), QJsonObject{{QStringLiteral("code"), QStringLiteral("ZBUF-01")}}},
        {QStringLiteral("datums"), QJsonObject{
            {QStringLiteral("x"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("1")}, {QStringLiteral("coord_mm"), 0}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("2")}, {QStringLiteral("coord_mm"), 10000}}
            }},
            {QStringLiteral("y"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("A")}, {QStringLiteral("coord_mm"), 0}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("B")}, {QStringLiteral("coord_mm"), 10000}}
            }},
            {QStringLiteral("z"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("L1")}, {QStringLiteral("coord_mm"), 0},
                            {QStringLiteral("meta"), QJsonObject{{QStringLiteral("clear_height_mm"), 3000}, {QStringLiteral("slab_thickness_mm"), 300}}}}
            }}
        }},
        {QStringLiteral("domain_data"), QJsonObject{
            {QStringLiteral("wall_types"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("WT_EXT")}, {QStringLiteral("thickness_mm"), 400}, {QStringLiteral("load_bearing"), true}}
            }},
            {QStringLiteral("walls"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W_FRONT")}, {QStringLiteral("level"), QStringLiteral("L1")},
                            {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                            {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("A")}}},
                            {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("A")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W_BACK")}, {QStringLiteral("level"), QStringLiteral("L1")},
                            {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                            {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("B")}}},
                            {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("2")}, {QStringLiteral("axis_y"), QStringLiteral("B")}}}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("W_WEST")}, {QStringLiteral("level"), QStringLiteral("L1")},
                            {QStringLiteral("type"), QStringLiteral("WT_EXT")},
                            {QStringLiteral("from"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("A")}}},
                            {QStringLiteral("to"), QJsonObject{{QStringLiteral("axis_x"), QStringLiteral("1")}, {QStringLiteral("axis_y"), QStringLiteral("B")}}}}
            }},
            {QStringLiteral("openings"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("WIN_1")}, {QStringLiteral("host_wall_id"), QStringLiteral("W_FRONT")},
                            {QStringLiteral("kind"), QStringLiteral("window")}, {QStringLiteral("offset_mm"), 4500},
                            {QStringLiteral("width_mm"), 1800}, {QStringLiteral("height_mm"), 1500}, {QStringLiteral("sill_mm"), 900}}
            }},
            {QStringLiteral("rooms"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("R1")}, {QStringLiteral("number"), QStringLiteral("1")},
                            {QStringLiteral("name"), QStringLiteral("Room")}, {QStringLiteral("level"), QStringLiteral("L1")},
                            {QStringLiteral("bounds_mm"), QJsonArray{200, 200, 9800, 9800}}, {QStringLiteral("area_m2"), 92.16}}
            }}
        }},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("SLAB_BIG")},
                        {QStringLiteral("kind"), QStringLiteral("slab")},
                        {QStringLiteral("ifc_class"), QStringLiteral("IFCSLAB")},
                        {QStringLiteral("geometry_3d"), QJsonObject{
                            {QStringLiteral("kind"), QStringLiteral("box")},
                            {QStringLiteral("origin_mm"), QJsonArray{0, 0, -300}},
                            {QStringLiteral("size_mm"), QJsonArray{10000, 10000, 300}}
                        }}}
        }}
    };
    const QString twinPath = tmp.filePath(QStringLiteral("zbuf_twin.json"));
    const QString ifcPath = tmp.filePath(QStringLiteral("zbuf_scene.ifc"));
    QFile tf(twinPath);
    QVERIFY(tf.open(QIODevice::WriteOnly | QIODevice::Truncate));
    tf.write(QJsonDocument(twin).toJson(QJsonDocument::Indented));
    tf.close();

    AiAgentService svc;
    const QJsonObject buildRes = svc.executeTool(QStringLiteral("build_ifc_from_twin"), QJsonObject{
        {QStringLiteral("file_path"), twinPath},
        {QStringLiteral("output_path"), ifcPath}
    });
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));

    AiIfc3dScene scene;
    QString err;
    QVERIFY2(scene.loadFromIfcFile(ifcPath, &err), qPrintable(err));

    // Render from south: the front opaque wall MUST occlude the slab and back wall deterministically
    AiIfc3dRenderOptions opts;
    opts.widthPx = 640;
    opts.heightPx = 480;
    opts.showAxesAndLegend = false;
    opts.showWireframeEdges = true;
    opts.camera = AiIfc3dCamera::fromPreset(QStringLiteral("south"));
    const QImage r1 = scene.render(opts);
    const QImage r2 = scene.render(opts);
    QVERIFY(!r1.isNull());
    QCOMPARE(r1, r2); // Deterministic, zero flicker

    // Hit-test across lower-center region of the south wall (avoiding the window) must hit IFCWALL, never IFCSLAB
    int wallHits = 0;
    for (int x = 180; x <= 260; x += 20) {
        const AiIfc3dHitResult h = scene.hitTest(QPointF(x, 260), opts);
        if (h.hit) {
            QVERIFY2(h.ifcClass.startsWith(QLatin1String("IFCWALL")),
                     qPrintable(QStringLiteral("Expected IFCWALL at (%1,260), got %2 (%3)").arg(x).arg(h.ifcClass, h.name)));
            ++wallHits;
        }
    }
    QVERIFY2(wallHits >= 3, qPrintable(QStringLiteral("Expected >=3 wall hits, got %1").arg(wallHits)));

    // Verify all 4 iso presets render cleanly and deterministically
    for (const QString &preset : {QStringLiteral("iso_sw"), QStringLiteral("iso_se"), QStringLiteral("iso_ne"), QStringLiteral("iso_nw")}) {
        opts.camera = AiIfc3dCamera::fromPreset(preset);
        const QImage imgA = scene.render(opts);
        const QImage imgB = scene.render(opts);
        QVERIFY(!imgA.isNull());
        QCOMPARE(imgA, imgB);
    }
}

void tst_AiEng::testIfc4IndexedPolyCurveConcaveSmallScaleAndStyledColors()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifcPath = tmp.filePath(QStringLiteral("knife_ifc4.ifc"));
    const QByteArray ifcData = R"(ISO-10303-21;
HEADER;
FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');
FILE_NAME('Knife_BIM.ifc','2026-12-20T00:00:00',('Designer'),('Design'),'IFC4','Concept model','');
FILE_SCHEMA(('IFC4'));
ENDSEC;
DATA;
#1=IFCCARTESIANPOINT((0.,0.,0.));
#2=IFCDIRECTION((0.,0.,1.));
#3=IFCDIRECTION((1.,0.,0.));
#4=IFCAXIS2PLACEMENT3D(#1,#2,#3);
#5=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,0.00001,#4,$);
#6=IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);
#7=IFCSIUNIT(*,.AREAUNIT.,$,.SQUARE_METRE.);
#8=IFCSIUNIT(*,.VOLUMEUNIT.,$,.CUBIC_METRE.);
#9=IFCUNITASSIGNMENT((#6,#7,#8));
#10=IFCPROJECT('1KniFe0000000000000001',$,'Hunting knife - concept',$,$,$,$,(#5),#9);
#11=IFCLOCALPLACEMENT($,#4);
#12=IFCSITE('1KniFe0000000000000002',$,'Model origin',$,$,#11,$,$,.ELEMENT.,$,$,$,$,$);
#13=IFCRELAGGREGATES('1KniFe0000000000000003',$,$,$,#10,(#12));
#14=IFCLOCALPLACEMENT(#11,#4);
#15=IFCELEMENTASSEMBLY('1KniFe0000000000000004',$,'Hunting knife 240 mm','Concept geometry','Hand tool',#14,$,'KN-01',.FACTORY.,.USERDEFINED.);
#16=IFCRELCONTAINEDINSPATIALSTRUCTURE('1KniFe0000000000000005',$,$,$,(#15),#12);
#17=IFCLOCALPLACEMENT(#14,#4);
#18=IFCDIRECTION((0.,-1.,0.));
#20=IFCCARTESIANPOINTLIST2D(((0.,12.),(10.,17.),(25.,21.),(45.,24.),(75.,26.),(115.,26.),(120.,25.),(120.,0.),(110.,0.),(83.,0.),(60.,1.),(40.,2.5),(25.,5.),(12.,8.),(0.,12.)));
#21=IFCINDEXEDPOLYCURVE(#20,$,.F.);
#22=IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,'Blade outline',#21);
#23=IFCCARTESIANPOINT((0.,1.5,0.));
#24=IFCAXIS2PLACEMENT3D(#23,#18,#3);
#25=IFCEXTRUDEDAREASOLID(#22,#24,#2,3.);
#26=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(#25));
#27=IFCPRODUCTDEFINITIONSHAPE($,$,(#26));
#28=IFCBUILDINGELEMENTPROXY('1KniFe0000000000000006',$,'Blade','Simplified solid','Blade',#17,#27,'01',.USERDEFINED.);
#30=IFCCARTESIANPOINTLIST2D(((120.,-5.),(124.,-7.),(128.,-5.),(128.,29.),(124.,31.),(120.,29.),(120.,-5.)));
#31=IFCINDEXEDPOLYCURVE(#30,$,.F.);
#32=IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,'Guard outline',#31);
#33=IFCCARTESIANPOINT((0.,11.,0.));
#34=IFCAXIS2PLACEMENT3D(#33,#18,#3);
#35=IFCEXTRUDEDAREASOLID(#32,#34,#2,22.);
#36=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(#35));
#37=IFCPRODUCTDEFINITIONSHAPE($,$,(#36));
#38=IFCBUILDINGELEMENTPROXY('1KniFe0000000000000007',$,'Guard',$,'Guard',#17,#37,'02',.USERDEFINED.);
#40=IFCCARTESIANPOINTLIST2D(((128.,25.),(145.,27.),(170.,28.),(200.,27.),(225.,25.),(237.,22.),(240.,17.),(240.,7.),(237.,2.),(229.,-1.),(210.,-2.),(190.,0.),(170.,2.),(150.,1.),(137.,-2.),(128.,0.),(128.,25.)));
#41=IFCINDEXEDPOLYCURVE(#40,$,.F.);
#42=IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,'Grip outline',#41);
#43=IFCCARTESIANPOINT((0.,13.,0.));
#44=IFCAXIS2PLACEMENT3D(#43,#18,#3);
#45=IFCEXTRUDEDAREASOLID(#42,#44,#2,26.);
#46=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(#45));
#47=IFCPRODUCTDEFINITIONSHAPE($,$,(#46));
#48=IFCBUILDINGELEMENTPROXY('1KniFe0000000000000008',$,'Grip','Simplified constant-width grip','Grip',#17,#47,'03',.USERDEFINED.);
#50=IFCRELAGGREGATES('1KniFe0000000000000009',$,$,$,#15,(#28,#38,#48));
#60=IFCCOLOURRGB($,0.68,0.75,0.82);
#61=IFCSURFACESTYLESHADING(#60,0.);
#62=IFCSURFACESTYLE('Steel',.BOTH.,(#61));
#63=IFCSTYLEDITEM(#25,(#62),$);
#64=IFCCOLOURRGB($,0.81,0.58,0.24);
#65=IFCSURFACESTYLESHADING(#64,0.);
#66=IFCSURFACESTYLE('Brass',.BOTH.,(#65));
#67=IFCSTYLEDITEM(#35,(#66),$);
#68=IFCCOLOURRGB($,0.48,0.23,0.10);
#69=IFCSURFACESTYLESHADING(#68,0.);
#70=IFCSURFACESTYLE('Wood',.BOTH.,(#69));
#71=IFCSTYLEDITEM(#45,(#70),$);
ENDSEC;
END-ISO-10303-21;
)";
    {
        QFile f(ifcPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(ifcData);
    }

    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcPath);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));
    const AiIfcGeometryProviderReport geom = AiIfcGeometryProvider::extractFromIfcFile(ifcPath, idx);
    QVERIFY2(geom.ok, qPrintable(geom.errorMessage));
    QCOMPARE(geom.exactCount, 3);
    QCOMPARE(geom.unsupportedCount, 0);

    int styledCount = 0;
    for (const AiIfcElementGeometry &g : geom.geometries) {
        if (g.ifcClass == QLatin1String("IFCELEMENTASSEMBLY")) continue;
        if (g.hasStyleColor) ++styledCount;
        QVERIFY2(g.surfaceFaces.size() >= 8,
                 qPrintable(QStringLiteral("Expected caps + sides for %1, got %2").arg(g.name).arg(g.surfaceFaces.size())));
    }
    QCOMPARE(styledCount, 3);

    const QString outDir = tmp.filePath(QStringLiteral("knife_views"));
    AiIfc3dRenderOptions opts;
    opts.darkBackground = false;
    const QJsonObject res = AiIfc3dScene::renderMultiViewPngs(
        ifcPath, outDir, {QStringLiteral("iso"), QStringLiteral("front"), QStringLiteral("top")}, 800, 500, opts);
    QVERIFY2(res.value(QStringLiteral("ok")).toBool(), qPrintable(res.value(QStringLiteral("error")).toString()));
    const QJsonObject rObj = res.value(QStringLiteral("result")).toObject();
    QCOMPARE(rObj.value(QStringLiteral("element_count")).toInt(), 3);
    QCOMPARE(rObj.value(QStringLiteral("rendered_count")).toInt(), 3);

    for (const QJsonValue &vv : rObj.value(QStringLiteral("views")).toArray()) {
        const QString pngPath = vv.toObject().value(QStringLiteral("png_path")).toString();
        QVERIFY(QFileInfo::exists(pngPath) && QFileInfo(pngPath).size() > 2048);
    }

    // Verify sub-meter framing fills viewport (>3% non-background pixels) and shows distinct Wood/Brass/Steel colors
    AiIfc3dScene scene;
    QString err;
    QVERIFY2(scene.loadFromIfcFile(ifcPath, &err), qPrintable(err));
    AiIfc3dRenderOptions pOpts;
    pOpts.widthPx = 640;
    pOpts.heightPx = 400;
    pOpts.showAxesAndLegend = false;
    pOpts.showWireframeEdges = false;
    pOpts.darkBackground = false;
    pOpts.camera = AiIfc3dCamera::fromPreset(QStringLiteral("front"));
    const QImage frontImg = scene.render(pOpts);
    int woodPx = 0, brassPx = 0, steelPx = 0, objPx = 0;
    for (int y = 0; y < frontImg.height(); ++y) {
        for (int x = 0; x < frontImg.width(); ++x) {
            const QRgb px = frontImg.pixel(x, y);
            const int r = qRed(px), g = qGreen(px), b = qBlue(px);
            // Background gradient is bright cool grey-blue (#f4f7fb..#e5ecf5)
            if (r > 220 && g > 225 && b > 235) continue;
            if (std::abs(r - g) < 18 && b - r > 5 && r > 180) continue; // grid line
            ++objPx;
            if (r > b + 35 && r > g + 20 && r < 170) ++woodPx;
            else if (r > b + 50 && g > b + 20 && r >= 130) ++brassPx;
            else if (b > r && r < 200) ++steelPx;
        }
    }
    const double coverage = double(objPx) / double(frontImg.width() * frontImg.height());
    QVERIFY2(coverage > 0.03, qPrintable(QStringLiteral("Sub-meter knife coverage too small: %1%").arg(coverage * 100.0)));
    QVERIFY2(woodPx > 20 && steelPx > 20,
             qPrintable(QStringLiteral("Expected distinct styled colors (wood=%1, brass=%2, steel=%3)").arg(woodPx).arg(brassPx).arg(steelPx)));

    // Negative check: malformed empty IFCINDEXEDPOLYCURVE fails cleanly with 0 3D elements
    const QString badPath = tmp.filePath(QStringLiteral("bad_curve.ifc"));
    const QByteArray badData = R"(ISO-10303-21;
HEADER;
FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');
FILE_NAME('Bad.ifc','2026-12-20T00:00:00',('D'),('D'),'IFC4','Test','');
FILE_SCHEMA(('IFC4'));
ENDSEC;
DATA;
#1=IFCCARTESIANPOINT((0.,0.,0.));
#2=IFCDIRECTION((0.,0.,1.));
#3=IFCDIRECTION((1.,0.,0.));
#4=IFCAXIS2PLACEMENT3D(#1,#2,#3);
#5=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,0.00001,#4,$);
#6=IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);
#9=IFCUNITASSIGNMENT((#6));
#10=IFCPROJECT('1Bad000000000000000001',$,'Bad',$,$,$,$,(#5),#9);
#11=IFCLOCALPLACEMENT($,#4);
#12=IFCSITE('1Bad000000000000000002',$,'S',$,$,#11,$,$,.ELEMENT.,$,$,$,$,$);
#13=IFCRELAGGREGATES('1Bad000000000000000003',$,$,$,#10,(#12));
#20=IFCCARTESIANPOINTLIST2D(());
#21=IFCINDEXEDPOLYCURVE(#20,$,.F.);
#22=IFCARBITRARYCLOSEDPROFILEDEF(.AREA.,'Empty',#21);
#25=IFCEXTRUDEDAREASOLID(#22,#4,#2,10.);
#26=IFCSHAPEREPRESENTATION(#5,'Body','SweptSolid',(#25));
#27=IFCPRODUCTDEFINITIONSHAPE($,$,(#26));
#28=IFCBUILDINGELEMENTPROXY('1Bad000000000000000004',$,'BadPart',$,$,#11,#27,'01',.USERDEFINED.);
#16=IFCRELCONTAINEDINSPATIALSTRUCTURE('1Bad000000000000000005',$,$,$,(#28),#12);
ENDSEC;
END-ISO-10303-21;
)";
    {
        QFile bf(badPath);
        QVERIFY(bf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        bf.write(badData);
    }
    AiIfc3dScene badScene;
    QString badErr;
    QVERIFY(!badScene.loadFromIfcFile(badPath, &badErr));
    QVERIFY(!badErr.isEmpty());
}

void tst_AiEng::testReadDocumentContentTextual3dFormats()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    auto writeBytes = [&](const QString &name, const QByteArray &data) {
        const QString p = tmp.filePath(name);
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return QString();
        f.write(data);
        f.close();
        return p;
    };

    const QString ifcPath = writeBytes(QStringLiteral("sample.ifc"),
        "ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n#1=IFCCARTESIANPOINT((0.,0.,0.));\nENDSEC;\nEND-ISO-10303-21;\n");
    const QString stepPath = writeBytes(QStringLiteral("sample.step"),
        "ISO-10303-21;\nHEADER;\nFILE_SCHEMA(('AUTOMOTIVE_DESIGN'));\nENDSEC;\nDATA;\nENDSEC;\nEND-ISO-10303-21;\n");
    const QString objPath = writeBytes(QStringLiteral("sample.obj"),
        "o Box\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
    const QString stlAsciiPath = writeBytes(QStringLiteral("sample_ascii.stl"),
        "solid tri\n  facet normal 0 0 1\n    outer loop\n      vertex 0 0 0\n      vertex 1 0 0\n      vertex 0 1 0\n    endloop\n  endfacet\nendsolid tri\n");
    QByteArray binStl(84 + 50, '\0');
    binStl[80] = 1; // 1 triangle, contains NUL bytes => binary
    const QString stlBinPath = writeBytes(QStringLiteral("sample_bin.stl"), binStl);

    AiAgentService svc;
    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly();

    for (const QString &p : {ifcPath, stepPath, objPath, stlAsciiPath}) {
        const QJsonObject res = svc.executeTool(
            QStringLiteral("read_document_content"),
            QJsonObject{{QStringLiteral("file_path"), p}, {QStringLiteral("max_chars"), 4000}},
            roCtx);
        QVERIFY2(res.value(QStringLiteral("ok")).toBool(), qPrintable(p + QStringLiteral(": ") + res.value(QStringLiteral("error")).toString()));
        QVERIFY(!res.value(QStringLiteral("result")).toObject().value(QStringLiteral("text")).toString().isEmpty());
    }

    const QJsonObject binRes = svc.executeTool(
        QStringLiteral("read_document_content"),
        QJsonObject{{QStringLiteral("file_path"), stlBinPath}, {QStringLiteral("max_chars"), 4000}},
        roCtx);
    QVERIFY(!binRes.value(QStringLiteral("ok")).toBool());
    QVERIFY(binRes.value(QStringLiteral("error")).toString().contains(QStringLiteral("бинар"), Qt::CaseInsensitive));
}

void tst_AiEng::testIfcPolygonalFaceSetAndCompactMechanicalSlicing()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ifcPath = tmp.filePath(QStringLiteral("compact_polyfaceset.ifc"));

    // 240 x 40 x 38 mm compact wedge/box assembly using IFCPOLYGONALFACESET + IFCTRIANGULATEDFACESET
    const QByteArray ifcData = R"(ISO-10303-21;
HEADER;
FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');
FILE_NAME('Compact.ifc','2026-12-20T00:00:00',('D'),('D'),'IFC4','Test','');
FILE_SCHEMA(('IFC4'));
ENDSEC;
DATA;
#1=IFCCARTESIANPOINT((0.,0.,0.));
#2=IFCDIRECTION((0.,0.,1.));
#3=IFCDIRECTION((1.,0.,0.));
#4=IFCAXIS2PLACEMENT3D(#1,#2,#3);
#5=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-05,#4,$);
#6=IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);
#7=IFCSIUNIT(*,.AREAUNIT.,$,.SQUARE_METRE.);
#8=IFCSIUNIT(*,.VOLUMEUNIT.,$,.CUBIC_METRE.);
#9=IFCUNITASSIGNMENT((#6,#7,#8));
#10=IFCPROJECT('1Poly00000000000000001',$,'CompactPart',$,$,$,$,(#5),#9);
#11=IFCLOCALPLACEMENT($,#4);
#12=IFCSITE('1Poly00000000000000002',$,'Site',$,$,#11,$,$,.ELEMENT.,$,$,$,$,$);
#13=IFCRELAGGREGATES('1Poly00000000000000003',$,$,$,#10,(#12));
#14=IFCBUILDING('1Poly00000000000000004',$,'Model',$,$,#11,$,$,.ELEMENT.,$,$,$);
#15=IFCRELAGGREGATES('1Poly00000000000000005',$,$,$,#12,(#14));
#16=IFCBUILDINGSTOREY('1Poly00000000000000006',$,'Level 0',$,$,#11,$,$,.ELEMENT.,0.);
#17=IFCRELAGGREGATES('1Poly00000000000000007',$,$,$,#14,(#16));
#20=IFCCARTESIANPOINTLIST3D(((0.,-10.,0.),(120.,-2.,0.),(120.,2.,0.),(0.,10.,0.),(0.,-10.,38.),(120.,-2.,20.),(120.,2.,20.),(0.,10.,38.)));
#21=IFCINDEXEDPOLYGONALFACE((1,4,3,2));
#22=IFCINDEXEDPOLYGONALFACE((5,6,7,8));
#23=IFCINDEXEDPOLYGONALFACE((1,2,6,5));
#24=IFCINDEXEDPOLYGONALFACE((2,3,7,6));
#25=IFCINDEXEDPOLYGONALFACE((3,4,8,7));
#26=IFCINDEXEDPOLYGONALFACE((4,1,5,8));
#27=IFCPOLYGONALFACESET(#20,.T.,(#21,#22,#23,#24,#25,#26),$);
#28=IFCCOLOURRGB('Steel',0.68,0.72,0.78);
#29=IFCSURFACESTYLERENDERING(#28,0.,$,$,$,$,$,$,.NOTDEFINED.);
#30=IFCSURFACESTYLE('Steel',.BOTH.,(#29));
#31=IFCSTYLEDITEM(#27,(#30),$);
#32=IFCSHAPEREPRESENTATION(#5,'Body','Tessellation',(#27));
#33=IFCPRODUCTDEFINITIONSHAPE($,$,(#32));
#34=IFCBUILDINGELEMENTPROXY('1Poly00000000000000008',$,'BladePoly',$,$,#11,#33,'01',.USERDEFINED.);
#40=IFCCARTESIANPOINTLIST3D(((120.,-13.,0.),(240.,-13.,0.),(240.,13.,0.),(120.,13.,0.),(120.,-13.,30.),(240.,-13.,30.),(240.,13.,30.),(120.,13.,30.)));
#41=IFCTRIANGULATEDFACESET(#40,$,.T.,((1,4,3),(1,3,2),(5,6,7),(5,7,8),(1,2,6),(1,6,5),(2,3,7),(2,7,6),(3,4,8),(3,8,7),(4,1,5),(4,5,8)),$);
#42=IFCCOLOURRGB('Wood',0.48,0.28,0.14);
#43=IFCSURFACESTYLERENDERING(#42,0.,$,$,$,$,$,$,.NOTDEFINED.);
#44=IFCSURFACESTYLE('Wood',.BOTH.,(#43));
#45=IFCSTYLEDITEM(#41,(#44),$);
#46=IFCSHAPEREPRESENTATION(#5,'Body','Tessellation',(#41));
#47=IFCPRODUCTDEFINITIONSHAPE($,$,(#46));
#48=IFCBUILDINGELEMENTPROXY('1Poly00000000000000009',$,'GripTfs',$,$,#11,#47,'02',.USERDEFINED.);
#50=IFCRELCONTAINEDINSPATIALSTRUCTURE('1Poly00000000000000010',$,$,$,(#34,#48),#16);
ENDSEC;
END-ISO-10303-21;
)";
    {
        QFile f(ifcPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(ifcData);
    }

    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(ifcPath);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));
    const AiIfcGeometryProviderReport gRep = AiIfcGeometryProvider::extractFromIfcFile(ifcPath, idx);
    QVERIFY2(gRep.ok, qPrintable(gRep.errorMessage));
    const AiIfcElementGeometry *polyGeom = gRep.findByGlobalId(QStringLiteral("1Poly00000000000000008"));
    QVERIFY(polyGeom != nullptr);
    QCOMPARE(polyGeom->surfaceFaces.size(), 6);
    QVERIFY(polyGeom->grossVolumeM3 > 1e-6);
    QVERIFY(polyGeom->hasStyleColor);

    AiIfc3dScene scene;
    QString err;
    QVERIFY2(scene.loadFromIfcFile(ifcPath, &err), qPrintable(err));
    QCOMPARE(scene.elementCount(), 2);

    // Slice compact 38mm part with engineering view aliases & 12 mm horizontal cut!
    AiAgentService svc;
    const AiToolExecutionContext pilotCtx = AiToolExecutionContext::makeLocalPilot(QStringLiteral("local_pilot"), true);
    const QString outDwg = tmp.filePath(QStringLiteral("compact_views.dwg"));
    const QJsonObject sliceRes = svc.executeTool(
        QStringLiteral("slice_ifc_to_dwg"),
        QJsonObject{
            {QStringLiteral("file_path"), ifcPath},
            {QStringLiteral("output_path"), outDwg},
            {QStringLiteral("views"), QJsonArray{QStringLiteral("front"), QStringLiteral("top"), QStringLiteral("right"), QStringLiteral("plan")}},
            {QStringLiteral("plan_cut_height_m"), 0.012},
            {QStringLiteral("layout_mode"), QStringLiteral("single_sheet")},
            {QStringLiteral("scale"), 1},
            {QStringLiteral("also_render_preview"), false}
        },
        pilotCtx);
    QVERIFY2(sliceRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(sliceRes).toJson(QJsonDocument::Compact))));
    const QJsonObject srObj = sliceRes.value(QStringLiteral("result")).toObject();
    QCOMPARE(srObj.value(QStringLiteral("sliced_plans_count")).toInt(), 2); // top + plan
    QCOMPARE(srObj.value(QStringLiteral("sliced_facades_count")).toInt(), 2); // front + right
    QVERIFY(srObj.value(QStringLiteral("total_sliced_elements")).toInt() >= 8);
    QVERIFY(QFileInfo::exists(outDwg) && QFileInfo(outDwg).size() > 2048);

    // Still rejects invalid view names
    const QJsonObject badSlice = svc.executeTool(
        QStringLiteral("slice_ifc_to_dwg"),
        QJsonObject{
            {QStringLiteral("file_path"), ifcPath},
            {QStringLiteral("output_path"), tmp.filePath(QStringLiteral("bad_views.dwg"))},
            {QStringLiteral("views"), QJsonArray{QStringLiteral("invalid_view")}}
        },
        pilotCtx);
    QVERIFY(!badSlice.value(QStringLiteral("ok")).toBool());
}

void tst_AiEng::testBuildCad3dParametricAndScriptAdapters()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Access policy descriptor & mode-aware effect checks
    QVERIFY(AiToolAccessPolicy::hasCoreDescriptor(QStringLiteral("build_cad_3d")));
    QCOMPARE(AiToolAccessPolicy::evaluateEffects(
                 QStringLiteral("build_cad_3d"),
                 QJsonObject{{QStringLiteral("mode"), QStringLiteral("capabilities")}}),
             AiToolEffects(AiToolEffect::None));
    const AiToolEffects paramEff = AiToolAccessPolicy::evaluateEffects(
        QStringLiteral("build_cad_3d"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("build_parametric")},
                    {QStringLiteral("parts"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("box")}}}}});
    QVERIFY(paramEff.testFlag(AiToolEffect::ExportFile));
    QVERIFY(!paramEff.testFlag(AiToolEffect::ExternalProcess));
    const AiToolEffects scriptEff = AiToolAccessPolicy::evaluateEffects(
        QStringLiteral("build_cad_3d"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("execute_script")},
                    {QStringLiteral("script"), QStringLiteral("RESULT_SHAPE = None")}});
    QVERIFY(scriptEff.testFlag(AiToolEffect::ExternalProcess));
    QVERIFY(scriptEff.testFlag(AiToolEffect::ExportFile));

    AiAgentService svc;
    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly();
    const AiToolExecutionContext trustedCtx = AiToolExecutionContext::makeTrustedProgrammatic();

    const QJsonObject roDenied = svc.executeTool(
        QStringLiteral("build_cad_3d"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("execute_script")},
                    {QStringLiteral("script"), QStringLiteral("RESULT_SHAPE = None")}},
        roCtx);
    QVERIFY(!roDenied.value(QStringLiteral("ok")).toBool());
    QVERIFY(roDenied.value(QStringLiteral("denied")).toBool());

    // capabilities succeeds under read-only
    const QJsonObject capsRes = svc.executeTool(
        QStringLiteral("build_cad_3d"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("capabilities")},
                    {QStringLiteral("adapter_cli_path"), QStringLiteral("__none__")},
                    {QStringLiteral("skip_system_discovery"), true}},
        roCtx);
    QVERIFY(capsRes.value(QStringLiteral("ok")).toBool());
    QVERIFY(capsRes.value(QStringLiteral("result")).toObject()
                .value(QStringLiteral("native_parametric_engine")).toObject()
                .value(QStringLiteral("available")).toBool());

    // 2. Parametric 3D build: loft (sharp edge apex) + extrude (fillet) + revolve + box (chamfer) + exports + sync DWG + PNGs
    const QString outDir = tmp.filePath(QStringLiteral("param_out"));
    const QJsonObject buildArgs{
        {QStringLiteral("mode"), QStringLiteral("build_parametric")},
        {QStringLiteral("name"), QStringLiteral("TestAssembly")},
        {QStringLiteral("output_dir"), outDir},
        {QStringLiteral("export_stl"), true},
        {QStringLiteral("export_obj"), true},
        {QStringLiteral("export_dwg"), true},
        {QStringLiteral("dwg_views"), QJsonArray{QStringLiteral("front"), QStringLiteral("top")}},
        {QStringLiteral("render_views"), QJsonArray{QStringLiteral("iso_sw"), QStringLiteral("front"), QStringLiteral("top")}},
        {QStringLiteral("parts"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("TaperBlade")},
                {QStringLiteral("type"), QStringLiteral("loft")},
                {QStringLiteral("axis"), QStringLiteral("x")},
                {QStringLiteral("material"), QStringLiteral("Steel")},
                {QStringLiteral("color"), QStringLiteral("#B0BAC4")},
                {QStringLiteral("sections"), QJsonArray{
                    QJsonObject{{QStringLiteral("offset"), 0.0},
                                {QStringLiteral("profile"), QJsonArray{
                                    QJsonArray{-2.5, 0.0}, QJsonArray{2.5, 0.0},
                                    QJsonArray{2.5, 22.0}, QJsonArray{0.0, 28.0}, QJsonArray{-2.5, 22.0}
                                }}},
                    QJsonObject{{QStringLiteral("offset"), 100.0},
                                {QStringLiteral("profile"), QJsonArray{
                                    QJsonArray{0.0, 14.0}, QJsonArray{0.0, 18.0}
                                }}}
                }}
            },
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Guard")},
                {QStringLiteral("type"), QStringLiteral("box")},
                {QStringLiteral("size"), QJsonArray{8.0, 24.0, 40.0}},
                {QStringLiteral("chamfer"), 1.5},
                {QStringLiteral("translate"), QJsonArray{100.0, -12.0, -6.0}},
                {QStringLiteral("material"), QStringLiteral("Brass")},
                {QStringLiteral("color"), QStringLiteral("#C8A24A")}
            },
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Handle")},
                {QStringLiteral("type"), QStringLiteral("extrude")},
                {QStringLiteral("axis"), QStringLiteral("x")},
                {QStringLiteral("height"), 110.0},
                {QStringLiteral("fillet_radius"), 3.0},
                {QStringLiteral("taper_scale"), 0.9},
                {QStringLiteral("translate"), QJsonArray{108.0, 0.0, 0.0}},
                {QStringLiteral("profile"), QJsonArray{
                    QJsonArray{-12.0, 0.0}, QJsonArray{12.0, 0.0},
                    QJsonArray{12.0, 28.0}, QJsonArray{-12.0, 28.0}
                }},
                {QStringLiteral("material"), QStringLiteral("Wood")},
                {QStringLiteral("color"), QStringLiteral("#6E4223")}
            },
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Pin")},
                {QStringLiteral("type"), QStringLiteral("revolve")},
                {QStringLiteral("segments"), 20},
                {QStringLiteral("rotate_deg"), QJsonArray{90.0, 0.0, 0.0}},
                {QStringLiteral("translate"), QJsonArray{160.0, 12.0, 14.0}},
                {QStringLiteral("profile"), QJsonArray{
                    QJsonArray{0.0, 0.0}, QJsonArray{3.0, 0.0},
                    QJsonArray{3.0, 24.0}, QJsonArray{0.0, 24.0}
                }},
                {QStringLiteral("material"), QStringLiteral("Brass")},
                {QStringLiteral("color"), QStringLiteral("#D4AF37")}
            }
        }}
    };

    const QJsonObject buildRes = svc.executeTool(QStringLiteral("build_cad_3d"), buildArgs, trustedCtx);
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildRes).toJson(QJsonDocument::Compact))));
    const QJsonObject br = buildRes.value(QStringLiteral("result")).toObject();
    QCOMPARE(br.value(QStringLiteral("parts_count")).toInt(), 4);
    QVERIFY(br.value(QStringLiteral("total_triangles")).toInt() > 100);
    QVERIFY(br.value(QStringLiteral("volume_mm3")).toDouble() > 1000.0);
    QVERIFY(br.value(QStringLiteral("synchronized_2d_from_3d")).toBool());

    const QString ifcOut = br.value(QStringLiteral("ifc_path")).toString();
    const QString stlOut = br.value(QStringLiteral("stl_path")).toString();
    const QString objOut = br.value(QStringLiteral("obj_path")).toString();
    const QString dwgOut = br.value(QStringLiteral("dwg_path")).toString();
    QVERIFY(QFileInfo::exists(ifcOut) && QFileInfo(ifcOut).size() > 500);
    QVERIFY(QFileInfo::exists(stlOut) && QFileInfo(stlOut).size() > 500);
    QVERIFY(QFileInfo::exists(objOut) && QFileInfo(objOut).size() > 500);
    QVERIFY(QFileInfo::exists(dwgOut) && QFileInfo(dwgOut).size() > 2048);
    QCOMPARE(br.value(QStringLiteral("views")).toArray().size(), 3);

    // Check IFC audit recognizes all 4 parts
    const QJsonObject auditRes = svc.executeTool(
        QStringLiteral("audit_ifc_model"),
        QJsonObject{{QStringLiteral("file_path"), ifcOut}},
        roCtx);
    QVERIFY(auditRes.value(QStringLiteral("ok")).toBool());
    QCOMPARE(auditRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("elements_count")).toInt(), 4);

    // Check DWG contains non-empty geometry
    const QJsonObject inspRes = AiDwgEngine::inspectDwg(QJsonObject{{QStringLiteral("file_path"), dwgOut}});
    QVERIFY(inspRes.value(QStringLiteral("ok")).toBool());
    QVERIFY(inspRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("total_entities")).toInt() > 10);

    // 3. Error inputs
    QVERIFY(!svc.executeTool(QStringLiteral("build_cad_3d"),
                             QJsonObject{{QStringLiteral("mode"), QStringLiteral("build_parametric")},
                                         {QStringLiteral("parts"), QJsonArray{}}},
                             trustedCtx).value(QStringLiteral("ok")).toBool());
    QVERIFY(!svc.executeTool(QStringLiteral("build_cad_3d"),
                             QJsonObject{{QStringLiteral("mode"), QStringLiteral("build_parametric")},
                                         {QStringLiteral("parts"), QJsonArray{QJsonObject{{QStringLiteral("type"), QStringLiteral("nonexistent_shape")}}}}},
                             trustedCtx).value(QStringLiteral("ok")).toBool());
    QVERIFY(!svc.executeTool(QStringLiteral("build_cad_3d"),
                             QJsonObject{{QStringLiteral("mode"), QStringLiteral("execute_script")},
                                         {QStringLiteral("script"), QStringLiteral("   ")}},
                             trustedCtx).value(QStringLiteral("ok")).toBool());

    // 4. execute_script unavailable guard + mock CLI execution + fail + timeout + cancel
    const QJsonObject unavail = svc.executeTool(
        QStringLiteral("build_cad_3d"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("execute_script")},
                    {QStringLiteral("script"), QStringLiteral("RESULT_SHAPE = 1")},
                    {QStringLiteral("adapter_cli_path"), QStringLiteral("__none__")},
                    {QStringLiteral("skip_system_discovery"), true}},
        trustedCtx);
    QVERIFY(!unavail.value(QStringLiteral("ok")).toBool());
    QCOMPARE(unavail.value(QStringLiteral("error_code")).toString(), QStringLiteral("adapter_unavailable"));

    auto writeExec = [&](const QString &baseName, const QByteArray &batBody, const QByteArray &shBody) -> QString {
#ifdef Q_OS_WIN
        const QString p = tmp.filePath(baseName + QStringLiteral(".cmd"));
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        f.write(batBody);
        f.close();
        return p;
#else
        const QString p = tmp.filePath(baseName + QStringLiteral(".sh"));
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        f.write(shBody);
        f.close();
        QFile::setPermissions(p, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                                     QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther | QFile::ExeOther);
        return p;
#endif
    };
    const QString mockOk = writeExec(
        QStringLiteral("mock_cad3d_ok"),
        QByteArrayLiteral("@echo off\r\n>\"%AICORE_MECH3D_RESULT%\" echo {\"ok\":true,\"solids_count\":1,\"volume_mm3\":123.4}\r\nexit /b 0\r\n"),
        QByteArrayLiteral("#!/bin/sh\nprintf '{\"ok\":true,\"solids_count\":1,\"volume_mm3\":123.4}\\n' > \"$AICORE_MECH3D_RESULT\"\n"));
    const QJsonObject mockOkRes = svc.executeTool(
        QStringLiteral("build_cad_3d"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("execute_script")},
                    {QStringLiteral("script"), QStringLiteral("RESULT_SHAPE = 1")},
                    {QStringLiteral("adapter_cli_path"), mockOk},
                    {QStringLiteral("skip_system_discovery"), true},
                    {QStringLiteral("export_dwg"), false},
                    {QStringLiteral("render_views"), QJsonArray{}}},
        trustedCtx);
    QVERIFY2(mockOkRes.value(QStringLiteral("ok")).toBool(), qPrintable(mockOkRes.value(QStringLiteral("error")).toString()));
    QCOMPARE(mockOkRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("solids_count")).toInt(), 1);

    const QString mockSlow = writeExec(
        QStringLiteral("mock_cad3d_slow"),
        QByteArrayLiteral("@echo off\r\nping -n 8 127.0.0.1 >nul 2>&1\r\n>\"%AICORE_MECH3D_RESULT%\" echo {\"ok\":true}\r\n"),
        QByteArrayLiteral("#!/bin/sh\nsleep 5\nprintf '{\"ok\":true}\\n' > \"$AICORE_MECH3D_RESULT\"\n"));
    const QJsonObject slowRes = svc.executeTool(
        QStringLiteral("build_cad_3d"),
        QJsonObject{{QStringLiteral("mode"), QStringLiteral("execute_script")},
                    {QStringLiteral("script"), QStringLiteral("RESULT_SHAPE = 1")},
                    {QStringLiteral("adapter_cli_path"), mockSlow},
                    {QStringLiteral("skip_system_discovery"), true},
                    {QStringLiteral("timeout_ms"), 350}},
        trustedCtx);
    QVERIFY(!slowRes.value(QStringLiteral("ok")).toBool());
    QCOMPARE(slowRes.value(QStringLiteral("error_code")).toString(), QStringLiteral("timeout"));

    {
        std::atomic_bool cancelFlag{true};
        const AiToolCancelScope cancelScope(&cancelFlag);
        const QJsonObject cancelRes = AiCadOfficeEngine::buildCad3d(QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("execute_script")},
            {QStringLiteral("script"), QStringLiteral("RESULT_SHAPE = 1")},
            {QStringLiteral("adapter_cli_path"), mockOk},
            {QStringLiteral("skip_system_discovery"), true}
        });
        QVERIFY(!cancelRes.value(QStringLiteral("ok")).toBool());
        QCOMPARE(cancelRes.value(QStringLiteral("error_code")).toString(), QStringLiteral("cancelled"));
    }

    // 5. Focused domain guide lookup
    const QJsonObject fullGuideRes = svc.executeTool(QStringLiteral("get_domain_guide"), QJsonObject{{QStringLiteral("topic"), QStringLiteral("all")}}, roCtx);
    QVERIFY(fullGuideRes.value(QStringLiteral("ok")).toBool());
    const QJsonObject ifcGuideRes = svc.executeTool(QStringLiteral("get_domain_guide"), QJsonObject{{QStringLiteral("topic"), QStringLiteral("ifc4")}}, roCtx);
    QVERIFY(ifcGuideRes.value(QStringLiteral("ok")).toBool());
    const QString fullText = fullGuideRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("guide")).toString();
    const QString ifcText = ifcGuideRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("guide")).toString();
    QVERIFY(ifcText.contains(QStringLiteral("IFCTRIANGULATEDFACESET")));
    QVERIFY(ifcText.contains(QStringLiteral("IFCBOOLEANRESULT")));
    QVERIFY(ifcText.contains(QStringLiteral("build_cad_3d")));
    QVERIFY(ifcText.size() < fullText.size());
}

void tst_AiEng::testW312EngineeringSolverLinearRootUnitsAndSandbox()
{
    // (a) Statically indeterminate 2-span continuous beam (equal spans L=6m, EI=const, q=10 kN/m)
    //     Two-node rotational stiffness system (fixed-pin-pin):
    //       At B (middle support): (4EI/L + 4EI/L)*thetaB + (2EI/L)*thetaC = qL^2/12 - qL^2/12 = 0
    //       At C (right pinned):   (2EI/L)*thetaB + (4EI/L)*thetaC = -qL^2/12
    //     Or classic 2-span pin-pin-pin with fixed left end (supports A-fixed, B-pin, C-pin):
    //       Three-moment / slope-deflection with uniform q=10, L=6 -> M_B = -qL^2/8 (for symmetric 2-span pin-pin-pin!)
    const QString beamScript = QStringLiteral(
        "let L = 6.0\n"
        "let q = 10.0\n"
        "let EI = 20000.0\n"
        "# Symmetric 2-span continuous beam A(pin)-B(pin)-C(pin): unknown rotations thetaA, thetaB, thetaC\n"
        "# Fixed-end moments: span AB = +/-qL^2/12, span BC = +/-qL^2/12\n"
        "let k = EI / L\n"
        "let fem = q * L^2 / 12.0\n"
        "let K = [[4*k, 2*k, 0], [2*k, 8*k, 2*k], [0, 2*k, 4*k]]\n"
        "let F = [fem, 0.0, -fem]\n"
        "let theta = solve_linear(K, F)\n"
        "let residual = K * theta\n"
        "let M_B = -(fem + 2*k*(2*theta[1] + theta[0]))\n"
        "output(\"M_B_kNm\", M_B)\n"
        "output(\"thetaB\", theta[1])\n"
        "assert(abs(M_B - (-q*L^2/8.0)) < 1e-6, \"Exact symmetric 2-span moment M_B = -qL^2/8\")\n"
        "assert(abs(theta[1]) < 1e-9, \"Symmetry: rotation at center support B = 0\")\n"
        "assert(norm([residual[0]-F[0], residual[1]-F[1], residual[2]-F[2]]) < 1e-8, \"Linear equilibrium K*theta == F\")\n"
    );
    const QJsonObject beamRep = AiEngineeringSolver::evaluateScript(beamScript);
    QVERIFY2(beamRep.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(beamRep).toJson(QJsonDocument::Compact)));
    QVERIFY2(beamRep.value(QStringLiteral("all_assertions_passed")).toBool(), qPrintable(QJsonDocument(beamRep).toJson(QJsonDocument::Compact)));
    const double mB = beamRep.value(QStringLiteral("results")).toObject().value(QStringLiteral("M_B_kNm")).toObject().value(QStringLiteral("value")).toDouble();
    QVERIFY(std::abs(mB - (-45.0)) < 1e-6);

    // (b) Implicit Colebrook-White Darcy friction factor solved via Brent's method
    const QString colebrookScript = QStringLiteral(
        "let eps = 0.00015\n"
        "let D = 0.25\n"
        "let Re = 120000.0\n"
        "let f = solve_root(fn(lam) => 1.0/sqrt(lam) + 2.0*log10(eps/(3.7*D) + 2.51/(Re*sqrt(lam))), 0.005, 0.1, 1e-12, 100)\n"
        "let res = 1.0/sqrt(f) + 2.0*log10(eps/(3.7*D) + 2.51/(Re*sqrt(f)))\n"
        "output(\"darcy_f\", f)\n"
        "output(\"residual\", res)\n"
        "assert(abs(res) < 1e-9, \"Colebrook-White residual < 1e-9\")\n"
        "assert(f > 0.015 && f < 0.025, \"Physical Darcy f range\")\n"
    );
    const QJsonObject cbRep = AiEngineeringSolver::evaluateScript(colebrookScript);
    QVERIFY2(cbRep.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(cbRep).toJson(QJsonDocument::Compact)));
    QVERIFY(cbRep.value(QStringLiteral("all_assertions_passed")).toBool());
    const double fRes = cbRep.value(QStringLiteral("results")).toObject().value(QStringLiteral("residual")).toObject().value(QStringLiteral("value")).toDouble();
    QVERIFY(std::abs(fRes) < 1e-9);

    // (c) SI dimensional algebra: valid multiplication/conversion & incompatible addition error
    const QString siOkScript = QStringLiteral(
        "let F = 12.5_kN\n"
        "let arm = 4200_mm\n"
        "let M = (F * arm).to(\"kN*m\")\n"
        "step(\"Bending moment\", M)\n"
        "output(\"M_kNm\", M)\n"
        "let area = 250_mm * 400_mm\n"
        "output(\"stress_MPa\", to(500_kN / area, \"MPa\"))\n"
        "assert(abs(value(M) - 52500.0) < 1e-6, \"SI value of moment is 52500 N*m\")\n"
    );
    const QJsonObject siOk = AiEngineeringSolver::evaluateScript(siOkScript);
    QVERIFY2(siOk.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(siOk).toJson(QJsonDocument::Compact)));
    QVERIFY(siOk.value(QStringLiteral("all_assertions_passed")).toBool());
    const QJsonObject mObj = siOk.value(QStringLiteral("results")).toObject().value(QStringLiteral("M_kNm")).toObject();
    QVERIFY(std::abs(mObj.value(QStringLiteral("value")).toDouble() - 52.5) < 1e-6);
    QCOMPARE(mObj.value(QStringLiteral("unit")).toString(), QStringLiteral("kN*m"));
    const double sigMpa = siOk.value(QStringLiteral("results")).toObject().value(QStringLiteral("stress_MPa")).toObject().value(QStringLiteral("value")).toDouble();
    QVERIFY(std::abs(sigMpa - 5.0) < 1e-6);

    const QString siBadScript = QStringLiteral(
        "let p = 10_kW\n"
        "let s = 5_MPa\n"
        "let bad = p + s\n"
    );
    const QJsonObject siBad = AiEngineeringSolver::evaluateScript(siBadScript);
    QVERIFY(!siBad.value(QStringLiteral("ok")).toBool());
    QCOMPARE(siBad.value(QStringLiteral("line")).toInt(), 3);
    QVERIFY(siBad.value(QStringLiteral("error")).toString().contains(QStringLiteral("размерност")));

    // (d) Sandbox limits & singular matrix guard
    AiEngineeringSolver::Limits tightLimits;
    tightLimits.maxSteps = 5000;
    tightLimits.maxTimeMs = 500;
    const QJsonObject infRep = AiEngineeringSolver::evaluateScript(QStringLiteral("let i = 0\nwhile (true) { i += 1 }\n"), {}, tightLimits);
    QVERIFY(!infRep.value(QStringLiteral("ok")).toBool());
    QVERIFY(infRep.value(QStringLiteral("error")).toString().contains(QStringLiteral("лимит"))
            || infRep.value(QStringLiteral("error")).toString().contains(QStringLiteral("таймаут")));

    const QJsonObject singRep = AiEngineeringSolver::evaluateScript(QStringLiteral("let x = solve_linear([[1,2],[2,4]], [3,6])\n"));
    QVERIFY(!singRep.value(QStringLiteral("ok")).toBool());
    QVERIFY(singRep.value(QStringLiteral("error")).toString().contains(QStringLiteral("вырождена")));

    // (e) End-to-end tool dispatch: solve_engineering_notebook & engineering_calc(mode="notebook")
    AiAgentService svc;
    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly();
    const QJsonObject toolRes = svc.executeTool(
        QStringLiteral("solve_engineering_notebook"),
        QJsonObject{
            {QStringLiteral("script"), QStringLiteral("output(\"R\", to(230_V / 16_A, \"Ohm\"))")},
        },
        roCtx);
    QVERIFY2(toolRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(toolRes).toJson(QJsonDocument::Compact)));
    const QJsonObject trObj = toolRes.value(QStringLiteral("result")).toObject();
    QVERIFY(std::abs(trObj.value(QStringLiteral("results")).toObject().value(QStringLiteral("R")).toObject().value(QStringLiteral("value")).toDouble() - 14.375) < 1e-6);
    QVERIFY(trObj.value(QStringLiteral("markdown_report")).toString().contains(QStringLiteral("R")));

    const QJsonObject ecRes = svc.executeTool(
        QStringLiteral("engineering_calc"),
        QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("notebook")},
            {QStringLiteral("inputs"), QJsonObject{{QStringLiteral("a"), 3.0}, {QStringLiteral("b"), 4.0}}},
            {QStringLiteral("script"), QStringLiteral("output(\"hyp\", sqrt(a^2 + b^2))")}
        },
        roCtx);
    QVERIFY2(ecRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(ecRes).toJson(QJsonDocument::Compact)));
    QVERIFY(std::abs(ecRes.value(QStringLiteral("result")).toObject().value(QStringLiteral("results")).toObject().value(QStringLiteral("hyp")).toObject().value(QStringLiteral("value")).toDouble() - 5.0) < 1e-9);
}

void tst_AiEng::testW313NormativeCalcsAndEngineeringToolWiring()
{
    // 1. voltage_drop with X0 reactance and conductor temperature correction
    const AiCalcResult vdBase = AiCalcRegistry::execute(
        QStringLiteral("voltage_drop"),
        QJsonObject{
            {QStringLiteral("L_m"), 60.0},
            {QStringLiteral("S_mm2"), 4.0},
            {QStringLiteral("I_a"), 18.0},
            {QStringLiteral("phases"), 3},
            {QStringLiteral("cos_phi"), 0.85}
        });
    const AiCalcResult vdHotX0 = AiCalcRegistry::execute(
        QStringLiteral("voltage_drop"),
        QJsonObject{
            {QStringLiteral("L_m"), 60.0},
            {QStringLiteral("S_mm2"), 4.0},
            {QStringLiteral("I_a"), 18.0},
            {QStringLiteral("phases"), 3},
            {QStringLiteral("cos_phi"), 0.85},
            {QStringLiteral("X0_ohm_per_km"), 0.12},
            {QStringLiteral("temp_c"), 70.0}
        });
    QVERIFY(vdBase.ok && vdHotX0.ok);
    QVERIFY(vdHotX0.outputs.value(QStringLiteral("dU_reactive_v")) > 0.05);
    QVERIFY(vdHotX0.outputs.value(QStringLiteral("dU_resistive_v")) > vdBase.outputs.value(QStringLiteral("dU_resistive_v")));
    QVERIFY(vdHotX0.outputs.value(QStringLiteral("dU_v")) > vdBase.outputs.value(QStringLiteral("dU_v")));

    // 2. electrical_groups_load_drop: Ib <= In <= Iz coordination (20 A load -> 25 A MCB on 2.5 mm2 Cu Iz=21 A)
    const QJsonObject uncoordGroup{
        {QStringLiteral("name"), QStringLiteral("Gr_Coord")},
        {QStringLiteral("P_kw"), 3.91}, // ~20 A at 230 V, cos_phi=0.85
        {QStringLiteral("L_m"), 15.0},
        {QStringLiteral("S_mm2"), 2.5},
        {QStringLiteral("phases"), 1},
        {QStringLiteral("cos_phi"), 0.85}
    };
    const AiCalcResult coordFail = AiCalcRegistry::execute(
        QStringLiteral("electrical_groups_load_drop"),
        QJsonObject{{QStringLiteral("groups"), QJsonArray{uncoordGroup}}});
    QVERIFY(coordFail.ok);
    QVERIFY(!coordFail.warnings.isEmpty());
    QVERIFY(!coordFail.details.value(QStringLiteral("all_groups_coordinated_ok")).toBool());
    const QJsonObject g0Fail = coordFail.details.value(QStringLiteral("groups")).toArray().first().toObject();
    QCOMPARE(g0Fail.value(QStringLiteral("recommended_mcb_a")).toInt(), 25);
    QCOMPARE(g0Fail.value(QStringLiteral("coordination_ok")).toBool(), false);
    QVERIFY(g0Fail.value(QStringLiteral("recommended_s_mm2")).toDouble() >= 4.0);
    QVERIFY(g0Fail.value(QStringLiteral("recommended_cable_iz_a")).toDouble() >= 25.0);

    const AiCalcResult coordAuto = AiCalcRegistry::execute(
        QStringLiteral("electrical_groups_load_drop"),
        QJsonObject{
            {QStringLiteral("groups"), QJsonArray{uncoordGroup}},
            {QStringLiteral("auto_upgrade_cable"), true}
        });
    QVERIFY(coordAuto.ok);
    QVERIFY(coordAuto.details.value(QStringLiteral("all_groups_coordinated_ok")).toBool());
    const QJsonObject g0Auto = coordAuto.details.value(QStringLiteral("groups")).toArray().first().toObject();
    QCOMPARE(g0Auto.value(QStringLiteral("effective_S_mm2")).toDouble(), 4.0);
    QCOMPARE(g0Auto.value(QStringLiteral("cable_upgraded")).toBool(), true);
    QCOMPARE(g0Auto.value(QStringLiteral("coordination_ok")).toBool(), true);

    // 3. short_circuit_phase_zero (pass, trip-fail, invalid)
    const AiCalcResult scOk = AiCalcRegistry::execute(
        QStringLiteral("short_circuit_phase_zero"),
        QJsonObject{
            {QStringLiteral("L_m"), 15.0},
            {QStringLiteral("S_mm2"), 4.0},
            {QStringLiteral("transformer_kva"), 400.0},
            {QStringLiteral("mcb_a"), 20.0},
            {QStringLiteral("mcb_curve"), QStringLiteral("C")}
        });
    QVERIFY(scOk.ok);
    QVERIFY(scOk.outputs.value(QStringLiteral("I_k1_a")) > 300.0);
    QVERIFY(scOk.outputs.value(QStringLiteral("I_k3_a")) > scOk.outputs.value(QStringLiteral("I_k1_a")));
    QCOMPARE(scOk.details.value(QStringLiteral("instantaneous_trip_ok")).toBool(), true);

    const AiCalcResult scTripFail = AiCalcRegistry::execute(
        QStringLiteral("short_circuit"),
        QJsonObject{
            {QStringLiteral("L_m"), 180.0},
            {QStringLiteral("S_mm2"), 1.5},
            {QStringLiteral("mcb_a"), 32.0},
            {QStringLiteral("mcb_curve"), QStringLiteral("D")}
        });
    QVERIFY(scTripFail.ok);
    QCOMPARE(scTripFail.details.value(QStringLiteral("instantaneous_trip_ok")).toBool(), false);
    QVERIFY(!scTripFail.warnings.isEmpty());

    const AiCalcResult scBad = AiCalcRegistry::execute(
        QStringLiteral("short_circuit_phase_zero"),
        QJsonObject{{QStringLiteral("L_m"), 20.0}, {QStringLiteral("S_mm2"), 2.5}, {QStringLiteral("mcb_curve"), QStringLiteral("Z")}});
    QVERIFY(!scBad.ok);
    QCOMPARE(scBad.status, AiCalcStatus::OutOfDomain);

    // 4. duct_aerodynamics_sizing (round, rectangular, invalid)
    const AiCalcResult ductRound = AiCalcRegistry::execute(
        QStringLiteral("duct_aerodynamics_sizing"),
        QJsonObject{
            {QStringLiteral("Q_m3h"), 1500.0},
            {QStringLiteral("L_m"), 25.0},
            {QStringLiteral("shape"), QStringLiteral("round")},
            {QStringLiteral("max_velocity_ms"), 6.0}
        });
    QVERIFY(ductRound.ok);
    QVERIFY(ductRound.outputs.value(QStringLiteral("selected_diameter_mm")) >= 250.0);
    QVERIFY(ductRound.outputs.value(QStringLiteral("velocity_ms")) <= 6.0);
    QVERIFY(ductRound.outputs.value(QStringLiteral("total_pressure_loss_pa")) > 0.0);

    const AiCalcResult ductRect = AiCalcRegistry::execute(
        QStringLiteral("duct_sizing"),
        QJsonObject{
            {QStringLiteral("Q_m3h"), 2200.0},
            {QStringLiteral("L_m"), 30.0},
            {QStringLiteral("shape"), QStringLiteral("rectangular")},
            {QStringLiteral("max_velocity_ms"), 6.0}
        });
    QVERIFY(ductRect.ok);
    QVERIFY(ductRect.outputs.value(QStringLiteral("selected_width_mm")) >= ductRect.outputs.value(QStringLiteral("selected_height_mm")));
    QVERIFY(ductRect.outputs.value(QStringLiteral("equivalent_diameter_mm")) > 0.0);

    const AiCalcResult ductBad = AiCalcRegistry::execute(
        QStringLiteral("duct_aerodynamics_sizing"),
        QJsonObject{{QStringLiteral("Q_m3h"), -50.0}, {QStringLiteral("L_m"), 10.0}});
    QVERIFY(!ductBad.ok);
    QCOMPARE(ductBad.status, AiCalcStatus::OutOfDomain);

    // 5. preliminary_structural_sizing beam: cantilever, fixed_fixed, multi_span (2 & 3), shear check
    const AiCalcResult beamSimple = AiCalcRegistry::execute(
        QStringLiteral("beam_sizing"),
        QJsonObject{{QStringLiteral("span_m"), 4.0}, {QStringLiteral("q_kn_m"), 10.0}, {QStringLiteral("support_condition"), QStringLiteral("simply_supported")}});
    const AiCalcResult beamCant = AiCalcRegistry::execute(
        QStringLiteral("beam_sizing"),
        QJsonObject{{QStringLiteral("span_m"), 4.0}, {QStringLiteral("q_kn_m"), 10.0}, {QStringLiteral("support_condition"), QStringLiteral("cantilever")}});
    const AiCalcResult beamFixed = AiCalcRegistry::execute(
        QStringLiteral("beam_sizing"),
        QJsonObject{{QStringLiteral("span_m"), 4.0}, {QStringLiteral("q_kn_m"), 10.0}, {QStringLiteral("support_condition"), QStringLiteral("fixed_fixed")}});
    const AiCalcResult beamMulti2 = AiCalcRegistry::execute(
        QStringLiteral("beam_sizing"),
        QJsonObject{{QStringLiteral("span_m"), 4.0}, {QStringLiteral("q_kn_m"), 10.0}, {QStringLiteral("support_condition"), QStringLiteral("multi_span")}, {QStringLiteral("span_count"), 2}});
    const AiCalcResult beamMulti3 = AiCalcRegistry::execute(
        QStringLiteral("beam_sizing"),
        QJsonObject{{QStringLiteral("span_m"), 4.0}, {QStringLiteral("q_kn_m"), 10.0}, {QStringLiteral("support_condition"), QStringLiteral("multi_span")}, {QStringLiteral("span_count"), 3}});
    QVERIFY(beamSimple.ok && beamCant.ok && beamFixed.ok && beamMulti2.ok && beamMulti3.ok);
    QVERIFY(beamCant.outputs.value(QStringLiteral("M_max_knm")) > beamSimple.outputs.value(QStringLiteral("M_max_knm")) * 3.9);
    QVERIFY(beamFixed.outputs.value(QStringLiteral("M_max_knm")) < beamSimple.outputs.value(QStringLiteral("M_max_knm")));
    QVERIFY(beamMulti2.outputs.value(QStringLiteral("Q_max_kn")) > beamSimple.outputs.value(QStringLiteral("Q_max_kn")));
    QVERIFY(beamMulti3.outputs.value(QStringLiteral("M_max_knm")) < beamMulti2.outputs.value(QStringLiteral("M_max_knm")));
    QVERIFY(beamCant.outputs.value(QStringLiteral("shear_utilization")) <= 1.0);
    QCOMPARE(beamMulti3.details.value(QStringLiteral("span_count")).toInt(), 3);
    const AiCalcResult beamBad = AiCalcRegistry::execute(
        QStringLiteral("beam_sizing"),
        QJsonObject{{QStringLiteral("span_m"), 4.0}, {QStringLiteral("q_kn_m"), 10.0}, {QStringLiteral("support_condition"), QStringLiteral("multi_span")}, {QStringLiteral("span_count"), 5}});
    QVERIFY(!beamBad.ok);
    QCOMPARE(beamBad.status, AiCalcStatus::OutOfDomain);

    // 6. Wired agent tools: detect_ifc_clashes (+ .bcfzip), diff_ifc_models (moved element), verify_mep_graph, link_cross_source_revisions
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    auto writeClashIfc = [&](const QString &path, double pipeY) {
        const QString content = QStringLiteral(
            "ISO-10303-21;\n"
            "HEADER;\n"
            "FILE_DESCRIPTION(('ViewDefinition [CoordinationView]'),'2;1');\n"
            "FILE_NAME('clash.ifc','2026-01-01T00:00:00',(''),(''),'AiCore','','');\n"
            "FILE_SCHEMA(('IFC4'));\n"
            "ENDSEC;\n"
            "DATA;\n"
            "#1=IFCPROJECT('0Proj00000000000000001',#2,'Proj',$,$,$,$,(#10),#11);\n"
            "#2=IFCOWNERHISTORY(#3,#4,$,.NOCHANGE.,$,$,$,0);\n"
            "#3=IFCPERSONANDORGANIZATION(#5,#6,$);\n"
            "#4=IFCAPPLICATION(#6,'1.0','AiCore','AiCore');\n"
            "#5=IFCPERSON($,'Eng',$,$,$,$,$,$);\n"
            "#6=IFCORGANIZATION($,'Org',$,$,$);\n"
            "#10=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-05,#12,$);\n"
            "#11=IFCUNITASSIGNMENT((#13));\n"
            "#12=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
            "#13=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
            "#14=IFCCARTESIANPOINT((0.,0.,0.));\n"
            "#15=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
            "#16=IFCLOCALPLACEMENT($,#15);\n"
            "#17=IFCSITE('0Site00000000000000001',#2,'Site',$,$,#16,$,$,.ELEMENT.,$,$,$,$,$);\n"
            "#18=IFCBUILDING('0Bldg00000000000000001',#2,'Bldg',$,$,#16,$,$,.ELEMENT.,$,$,$);\n"
            "#19=IFCBUILDINGSTOREY('0Stry00000000000000001',#2,'L1',$,$,#16,$,$,.ELEMENT.,0.);\n"
            "#20=IFCRELAGGREGATES('0Agg100000000000000001',#2,$,$,#1,(#17));\n"
            "#21=IFCRELAGGREGATES('0Agg200000000000000001',#2,$,$,#17,(#18));\n"
            "#22=IFCRELAGGREGATES('0Agg300000000000000001',#2,$,$,#18,(#19));\n"
            "#30=IFCCARTESIANPOINT((0.,0.,2.5));\n"
            "#31=IFCAXIS2PLACEMENT3D(#30,$,$);\n"
            "#32=IFCLOCALPLACEMENT(#16,#31);\n"
            "#33=IFCRECTANGLEPROFILEDEF(.AREA.,$,$,4.0,0.4);\n"
            "#34=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
            "#35=IFCDIRECTION((0.,0.,1.));\n"
            "#36=IFCEXTRUDEDAREASOLID(#33,#34,#35,0.5);\n"
            "#37=IFCSHAPEREPRESENTATION(#10,'Body','SweptSolid',(#36));\n"
            "#38=IFCPRODUCTDEFINITIONSHAPE($,$,(#37));\n"
            "#39=IFCBEAM('0Beam00000000000000001',#2,'B-1',$,$,#32,#38,'B-1');\n"
            "#40=IFCCARTESIANPOINT((0.,%1,2.6));\n"
            "#41=IFCAXIS2PLACEMENT3D(#40,$,$);\n"
            "#42=IFCLOCALPLACEMENT(#16,#41);\n"
            "#43=IFCRECTANGLEPROFILEDEF(.AREA.,$,$,0.2,4.0);\n"
            "#44=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
            "#45=IFCEXTRUDEDAREASOLID(#43,#44,#35,0.2);\n"
            "#46=IFCSHAPEREPRESENTATION(#10,'Body','SweptSolid',(#45));\n"
            "#47=IFCPRODUCTDEFINITIONSHAPE($,$,(#46));\n"
            "#48=IFCPIPESEGMENT('0Pipe00000000000000001',#2,'P-1',$,$,#42,#47,'P-1',.RIGIDSEGMENT.);\n"
            "#50=IFCRELCONTAINEDINSPATIALSTRUCTURE('0RelC00000000000000001',#2,$,$,(#39,#48),#19);\n"
            "ENDSEC;\n"
            "END-ISO-10303-21;\n").arg(pipeY, 0, 'f', 2);
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
        f.write(content.toUtf8());
        return true;
    };

    const QString ifc1 = tmp.filePath(QStringLiteral("rev1.ifc"));
    const QString ifc2 = tmp.filePath(QStringLiteral("rev2.ifc"));
    const QString bcfOut = tmp.filePath(QStringLiteral("clashes.bcfzip"));
    QVERIFY(writeClashIfc(ifc1, 0.0));
    QVERIFY(writeClashIfc(ifc2, 1.5));

    AiAgentService svc;
    const AiToolExecutionContext trustedCtx = AiToolExecutionContext::makeTrustedProgrammatic();

    const QJsonObject clashResp = svc.executeTool(
        QStringLiteral("detect_ifc_clashes"),
        QJsonObject{
            {QStringLiteral("file_path"), ifc1},
            {QStringLiteral("output_bcf_path"), bcfOut}
        },
        trustedCtx);
    QVERIFY2(clashResp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(clashResp).toJson(QJsonDocument::Compact)));
    const QJsonObject clashRes = clashResp.value(QStringLiteral("result")).toObject();
    QVERIFY(clashRes.value(QStringLiteral("confirmed_hard_clash_count")).toInt() >= 1);
    QString detVer, valErr;
    QStringList topicGuids, ifcGuids;
    QVERIFY2(AiBcfIssueExporter::validateBcfZip(bcfOut, &detVer, &topicGuids, &ifcGuids, &valErr), qPrintable(valErr));
    QCOMPARE(detVer, QStringLiteral("2.1"));
    QVERIFY(!topicGuids.isEmpty());

    const QJsonObject diffResp = svc.executeTool(
        QStringLiteral("diff_ifc_models"),
        QJsonObject{
            {QStringLiteral("file_path_old"), ifc1},
            {QStringLiteral("file_path_new"), ifc2}
        },
        trustedCtx);
    QVERIFY2(diffResp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(diffResp).toJson(QJsonDocument::Compact)));
    const QJsonObject diffRes = diffResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(diffRes.value(QStringLiteral("has_changes")).toBool(), true);
    QVERIFY(diffRes.value(QStringLiteral("moved_count")).toInt() >= 1);
    const QJsonObject moved0 = diffRes.value(QStringLiteral("moved")).toArray().first().toObject();
    QVERIFY(std::abs(moved0.value(QStringLiteral("move_distance_m")).toDouble() - 1.5) < 0.05);

    const QJsonObject mepBad = svc.executeTool(QStringLiteral("verify_mep_graph"), QJsonObject{}, trustedCtx);
    QVERIFY(!mepBad.value(QStringLiteral("ok")).toBool());

    const QJsonObject mepOk = svc.executeTool(
        QStringLiteral("verify_mep_graph"),
        QJsonObject{
            {QStringLiteral("segments"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("segment_id"), QStringLiteral("S1")},
                    {QStringLiteral("layer"), QStringLiteral("EOM")},
                    {QStringLiteral("start_m"), QJsonArray{0.0, 0.0, 0.0}},
                    {QStringLiteral("end_m"), QJsonArray{10.0, 0.0, 0.0}}
                }
            }}
        },
        trustedCtx);
    QVERIFY2(mepOk.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(mepOk).toJson(QJsonDocument::Compact)));
    QCOMPARE(mepOk.value(QStringLiteral("result")).toObject().value(QStringLiteral("graph")).toObject().value(QStringLiteral("components")).toArray().size(), 1);

    const QJsonObject linkBad = svc.executeTool(QStringLiteral("link_cross_source_revisions"), QJsonObject{}, trustedCtx);
    QVERIFY(!linkBad.value(QStringLiteral("ok")).toBool());

    const QJsonObject linkOk = svc.executeTool(
        QStringLiteral("link_cross_source_revisions"),
        QJsonObject{
            {QStringLiteral("records"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("source_kind"), QStringLiteral("dwg")},
                    {QStringLiteral("source_id"), QStringLiteral("plan.dwg")},
                    {QStringLiteral("revision_id"), QStringLiteral("r1")},
                    {QStringLiteral("instance_key"), QStringLiteral("V-1")},
                    {QStringLiteral("canonical_key"), QStringLiteral("VALVE_DN50")},
                    {QStringLiteral("quantity"), 4.0},
                    {QStringLiteral("unit"), QStringLiteral("pcs")}
                },
                QJsonObject{
                    {QStringLiteral("source_kind"), QStringLiteral("xlsx")},
                    {QStringLiteral("source_id"), QStringLiteral("spec.xlsx")},
                    {QStringLiteral("revision_id"), QStringLiteral("r1")},
                    {QStringLiteral("instance_key"), QStringLiteral("ROW-1")},
                    {QStringLiteral("canonical_key"), QStringLiteral("VALVE_DN50")},
                    {QStringLiteral("quantity"), 6.0},
                    {QStringLiteral("unit"), QStringLiteral("pcs")}
                }
            }}
        },
        trustedCtx);
    QVERIFY2(linkOk.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(linkOk).toJson(QJsonDocument::Compact)));
    QCOMPARE(linkOk.value(QStringLiteral("result")).toObject().value(QStringLiteral("reconciliation")).toObject().value(QStringLiteral("mismatch_count")).toInt(), 1);
}

void tst_AiEng::testW317Native3dCsgHlrSlabOpeningsAndHipRoof()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Negative CSG tests (invalid op, disjoint intersect, excessive shell thickness)
    {
        AiParametric3dModel badM;
        QString badErr;
        const QJsonObject badOpSpec{
            {QStringLiteral("name"), QStringLiteral("bad_op")},
            {QStringLiteral("parts"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("B1")},
                    {QStringLiteral("type"), QStringLiteral("boolean")},
                    {QStringLiteral("op"), QStringLiteral("xor_invalid")},
                    {QStringLiteral("base"), QJsonObject{{QStringLiteral("type"), QStringLiteral("box")}, {QStringLiteral("size"), QJsonArray{20, 20, 20}}}},
                    {QStringLiteral("tool"), QJsonObject{{QStringLiteral("type"), QStringLiteral("box")}, {QStringLiteral("size"), QJsonArray{10, 10, 10}}}}
                }
            }}
        };
        QVERIFY(!AiParametric3dEngine::buildFromJson(badOpSpec, badM, &badErr));
        QVERIFY(!badErr.isEmpty());

        badErr.clear();
        const QJsonObject disjointSpec{
            {QStringLiteral("name"), QStringLiteral("disjoint")},
            {QStringLiteral("parts"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("D1")},
                    {QStringLiteral("type"), QStringLiteral("intersect")},
                    {QStringLiteral("base"), QJsonObject{{QStringLiteral("type"), QStringLiteral("box")}, {QStringLiteral("size"), QJsonArray{10, 10, 10}}}},
                    {QStringLiteral("tool"), QJsonObject{{QStringLiteral("type"), QStringLiteral("box")}, {QStringLiteral("size"), QJsonArray{10, 10, 10}}, {QStringLiteral("translate"), QJsonArray{100, 0, 0}}}}
                }
            }}
        };
        QVERIFY(!AiParametric3dEngine::buildFromJson(disjointSpec, badM, &badErr));
        QVERIFY(badErr.contains(QLatin1String("empty"), Qt::CaseInsensitive));

        badErr.clear();
        const QJsonObject badShellSpec{
            {QStringLiteral("name"), QStringLiteral("bad_shell")},
            {QStringLiteral("parts"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("name"), QStringLiteral("S1")},
                    {QStringLiteral("type"), QStringLiteral("shell")},
                    {QStringLiteral("thickness"), 15.0},
                    {QStringLiteral("base"), QJsonObject{{QStringLiteral("type"), QStringLiteral("box")}, {QStringLiteral("size"), QJsonArray{20, 20, 20}}}}
                }
            }}
        };
        QVERIFY(!AiParametric3dEngine::buildFromJson(badShellSpec, badM, &badErr));
        QVERIFY(!badErr.isEmpty());
    }

    // 2. Flange with hub + central bore + 6 circular bolt holes via native CSG subtract/union/array_circular
    constexpr double kPi = 3.14159265358979323846;
    const double rFlange = 60.0, hFlange = 12.0;
    const double rHub = 30.0, hHub = 28.0; // hub extends z=[12..40]
    const double rBore = 16.0;
    const double rBolt = 5.0, rPcd = 45.0;
    const QJsonObject flangeSpec{
        {QStringLiteral("name"), QStringLiteral("flange_w317")},
        {QStringLiteral("parts"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("FlangeBody")},
                {QStringLiteral("type"), QStringLiteral("subtract")},
                {QStringLiteral("ifc_class"), QStringLiteral("IFCMECHANICALFASTENER")},
                {QStringLiteral("base"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("union")},
                    {QStringLiteral("base"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("cylinder")},
                        {QStringLiteral("radius"), rFlange},
                        {QStringLiteral("height"), hFlange},
                        {QStringLiteral("segments"), 20}
                    }},
                    {QStringLiteral("tool"), QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("cylinder")},
                        {QStringLiteral("radius"), rHub},
                        {QStringLiteral("height"), hHub},
                        {QStringLiteral("segments"), 18},
                        {QStringLiteral("translate"), QJsonArray{0.0, 0.0, hFlange}}
                    }}
                }},
                {QStringLiteral("tools"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("cylinder")},
                        {QStringLiteral("radius"), rBore},
                        {QStringLiteral("height"), hFlange + hHub + 10.0},
                        {QStringLiteral("segments"), 16},
                        {QStringLiteral("translate"), QJsonArray{0.0, 0.0, -5.0}}
                    },
                    QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("array_circular")},
                        {QStringLiteral("count"), 6},
                        {QStringLiteral("radius"), rPcd},
                        {QStringLiteral("source"), QJsonObject{
                            {QStringLiteral("type"), QStringLiteral("cylinder")},
                            {QStringLiteral("radius"), rBolt},
                            {QStringLiteral("height"), hFlange + 10.0},
                            {QStringLiteral("segments"), 12},
                            {QStringLiteral("translate"), QJsonArray{0.0, 0.0, -5.0}}
                        }}
                    }
                }}
            }
        }}
    };

    AiParametric3dModel flangeModel;
    QString err;
    QElapsedTimer tmr;
    tmr.start();
    QVERIFY2(AiParametric3dEngine::buildFromJson(flangeSpec, flangeModel, &err), qPrintable(err));
    QVERIFY2(tmr.elapsed() < 15000, qPrintable(QStringLiteral("Flange CSG took %1 ms").arg(tmr.elapsed())));
    QCOMPARE(flangeModel.parts.size(), 1);
    const AiParametric3dPartMesh &flange = flangeModel.parts.first();
    const double exactVol = kPi * rFlange * rFlange * hFlange
                          + kPi * rHub * rHub * hHub
                          - kPi * rBore * rBore * (hFlange + hHub)
                          - 6.0 * kPi * rBolt * rBolt * hFlange;
    // Allow small faceted cylinder approximation tolerance (<6%)
    QVERIFY2(std::abs(flange.volumeMm3 - exactVol) / exactVol < 0.06,
             qPrintable(QStringLiteral("vol=%1 expected=%2").arg(flange.volumeMm3).arg(exactVol)));
    QVERIFY2(flange.isManifold, "Flange CSG output must be a watertight manifold");

    // Inline holes[] + chamfer and shell sanity check
    const QJsonObject blockHoleSpec{
        {QStringLiteral("name"), QStringLiteral("block_hole")},
        {QStringLiteral("parts"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Block")},
                {QStringLiteral("type"), QStringLiteral("box")},
                {QStringLiteral("size"), QJsonArray{60.0, 40.0, 20.0}},
                {QStringLiteral("center"), true},
                {QStringLiteral("holes"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("center"), QJsonArray{0.0, 0.0, 0.0}},
                        {QStringLiteral("diameter"), 12.0},
                        {QStringLiteral("chamfer"), 1.5},
                        {QStringLiteral("segments"), 16}
                    }
                }}
            },
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("OpenBox")},
                {QStringLiteral("type"), QStringLiteral("shell")},
                {QStringLiteral("thickness"), 2.0},
                {QStringLiteral("open_face"), QStringLiteral("+z")},
                {QStringLiteral("base"), QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("box")},
                    {QStringLiteral("size"), QJsonArray{40.0, 30.0, 20.0}}
                }}
            }
        }}
    };
    AiParametric3dModel bhModel;
    QVERIFY2(AiParametric3dEngine::buildFromJson(blockHoleSpec, bhModel, &err), qPrintable(err));
    QCOMPARE(bhModel.parts.size(), 2);
    QVERIFY(bhModel.parts.at(0).volumeMm3 < 60.0 * 40.0 * 20.0 - 1500.0);
    QVERIFY(bhModel.parts.at(0).isManifold);
    const double expectedShellVol = 40.0 * 30.0 * 20.0 - 36.0 * 26.0 * 18.0;
    QVERIFY2(std::abs(bhModel.parts.at(1).volumeMm3 - expectedShellVol) < 50.0,
             qPrintable(QStringLiteral("shell vol=%1 expected=%2").arg(bhModel.parts.at(1).volumeMm3).arg(expectedShellVol)));

    // Export flange to IFC4 and slice 3 views with HLR on vs off
    const QString flangeIfc = QDir(tmp.path()).filePath(QStringLiteral("flange.ifc"));
    QVERIFY2(AiParametric3dEngine::exportIfc4(flangeModel, flangeIfc, &err), qPrintable(err));

    AiIfcSliceOptions hlrOnOpts;
    hlrOnOpts.views = {QStringLiteral("front"), QStringLiteral("top"), QStringLiteral("right")};
    hlrOnOpts.hasIncludeHiddenLines = true;
    hlrOnOpts.includeHiddenLines = true;
    hlrOnOpts.layoutMode = QStringLiteral("single_sheet");
    AiIfcSliceResult hlrOnRes;
    const QString hlrDwg = QDir(tmp.path()).filePath(QStringLiteral("flange_hlr.dwg"));
    QVERIFY2(AiIfc2dSlicer::sliceIfcToDwg(flangeIfc, hlrDwg, hlrOnOpts, hlrOnRes, false), qPrintable(hlrOnRes.error));
    QVERIFY(QFileInfo::exists(hlrDwg));

    int hiddenCountOn = 0;
    int dashedCountOn = 0;
    int visibleCountOn = 0;
    for (const AiTwinProjectedView &vs : hlrOnRes.bundle.views) {
        for (const AiLayoutSpecialElement2d &sp : vs.scene.specialElements) {
            if (sp.layer == QStringLiteral("IR_Невидимые")) {
                hiddenCountOn++;
                if (sp.props.value(QStringLiteral("linetype")).toString() == QLatin1String("DASHED")) {
                    dashedCountOn++;
                }
            } else {
                visibleCountOn++;
            }
        }
    }
    QVERIFY2(visibleCountOn > 20, qPrintable(QStringLiteral("visible=%1").arg(visibleCountOn)));
    QVERIFY2(hiddenCountOn > 0 && dashedCountOn == hiddenCountOn,
             qPrintable(QStringLiteral("hidden=%1 dashed=%2").arg(hiddenCountOn).arg(dashedCountOn)));

    AiIfcSliceOptions hlrOffOpts = hlrOnOpts;
    hlrOffOpts.hasIncludeHiddenLines = true;
    hlrOffOpts.includeHiddenLines = false;
    AiIfcSliceResult hlrOffRes;
    QVERIFY2(AiIfc2dSlicer::sliceIfcToBundle(flangeIfc, hlrOffOpts, hlrOffRes), qPrintable(hlrOffRes.error));
    int hiddenCountOff = 0;
    for (const AiTwinProjectedView &vs : hlrOffRes.bundle.views) {
        for (const AiLayoutSpecialElement2d &sp : vs.scene.specialElements) {
            if (sp.layer == QStringLiteral("IR_Невидимые")) hiddenCountOff++;
        }
    }
    QCOMPARE(hiddenCountOff, 0);

    // 3. 2-storey building IR with stair shaft opening in upper IFCSLAB + true 4-slope hip roof
    AiBuildingIr ir;
    ir.project.code = QStringLiteral("W317-HIP");
    ir.project.name = QStringLiteral("W317 Test House");
    ir.grid.x = {{QStringLiteral("1"), 0.0}, {QStringLiteral("2"), 8000.0}};
    ir.grid.y = {{QStringLiteral("A"), 0.0}, {QStringLiteral("B"), 6000.0}};
    AiBuildingLevel l1;
    l1.id = QStringLiteral("L1"); l1.elevationMm = 0.0; l1.clearHeightMm = 2800.0; l1.slabThicknessMm = 200.0;
    AiBuildingLevel l2;
    l2.id = QStringLiteral("L2"); l2.elevationMm = 3000.0; l2.clearHeightMm = 2800.0; l2.slabThicknessMm = 200.0;
    ir.levels = {l1, l2};
    AiWallType wtExt; wtExt.id = QStringLiteral("EXT"); wtExt.thicknessMm = 300.0; wtExt.loadBearing = true;
    AiWallType wtInt; wtInt.id = QStringLiteral("INT"); wtInt.thicknessMm = 200.0; wtInt.loadBearing = false;
    ir.wallTypes = {wtExt, wtInt};

    auto makeAnchor = [](const QString &ax, const QString &ay, double dx = 0.0, double dy = 0.0) {
        AiAxisAnchor a;
        a.axisX = ax; a.axisY = ay;
        if (dx != 0.0) { a.dxMm = dx; a.hasDx = true; }
        if (dy != 0.0) { a.dyMm = dy; a.hasDy = true; }
        return a;
    };
    AiBuildingWall w1; w1.id = QStringLiteral("W1"); w1.level = QStringLiteral("L1"); w1.type = QStringLiteral("EXT");
    w1.from = makeAnchor(QStringLiteral("1"), QStringLiteral("A")); w1.to = makeAnchor(QStringLiteral("2"), QStringLiteral("A"));
    AiBuildingWall w2 = w1; w2.id = QStringLiteral("W2"); w2.from = makeAnchor(QStringLiteral("2"), QStringLiteral("A")); w2.to = makeAnchor(QStringLiteral("2"), QStringLiteral("B"));
    AiBuildingWall w3 = w1; w3.id = QStringLiteral("W3"); w3.from = makeAnchor(QStringLiteral("2"), QStringLiteral("B")); w3.to = makeAnchor(QStringLiteral("1"), QStringLiteral("B"));
    AiBuildingWall w4 = w1; w4.id = QStringLiteral("W4"); w4.from = makeAnchor(QStringLiteral("1"), QStringLiteral("B")); w4.to = makeAnchor(QStringLiteral("1"), QStringLiteral("A"));
    // Angled interior wall with door opening (45 deg)
    AiBuildingWall wAng; wAng.id = QStringLiteral("W_ANG"); wAng.level = QStringLiteral("L1"); wAng.type = QStringLiteral("INT");
    wAng.from = makeAnchor(QStringLiteral("1"), QStringLiteral("A"), 1000.0, 1000.0);
    wAng.to = makeAnchor(QStringLiteral("1"), QStringLiteral("A"), 5000.0, 5000.0);
    ir.walls = {w1, w2, w3, w4, wAng};
    AiBuildingOpening opDoor;
    opDoor.id = QStringLiteral("D_ANG"); opDoor.hostWallId = QStringLiteral("W_ANG");
    opDoor.kind = QStringLiteral("door"); opDoor.offsetMm = 1500.0;
    opDoor.widthMm = 900.0; opDoor.heightMm = 2100.0; opDoor.sillMm = 0.0;
    ir.openings = {opDoor};
    AiBuildingWall wL2 = w1; wL2.id = QStringLiteral("W1_L2"); wL2.level = QStringLiteral("L2");
    AiBuildingWall wL2b = w2; wL2b.id = QStringLiteral("W2_L2"); wL2b.level = QStringLiteral("L2");
    AiBuildingWall wL2c = w3; wL2c.id = QStringLiteral("W3_L2"); wL2c.level = QStringLiteral("L2");
    AiBuildingWall wL2d = w4; wL2d.id = QStringLiteral("W4_L2"); wL2d.level = QStringLiteral("L2");
    ir.walls.append({wL2, wL2b, wL2c, wL2d});
    AiBuildingShaft stair;
    stair.id = QStringLiteral("STAIR1"); stair.kind = QStringLiteral("stair");
    stair.anchor = makeAnchor(QStringLiteral("1"), QStringLiteral("A"), 2000.0, 2000.0);
    stair.widthMm = 2000.0; stair.depthMm = 2500.0; // 2.0m x 2.5m = 5.0 m2
    stair.levels = {QStringLiteral("L1"), QStringLiteral("L2")};
    ir.shafts = {stair};
    ir.roof.present = true;
    ir.roof.baseLevel = QStringLiteral("L2");
    ir.roof.type = QStringLiteral("Hip");
    ir.roof.ridgeAxis = QStringLiteral("x");
    ir.roof.overhangMm = 500.0;
    ir.roof.ridgeElevationMm = 8000.0; // roofH = 2.0m above top of L2 walls (6.0m)

    const QString bldgIfc = QDir(tmp.path()).filePath(QStringLiteral("house_hip_w317.ifc"));
    AiIfcBuildOptions buildOpts;
    buildOpts.schema = QStringLiteral("IFC4");
    buildOpts.outputPath = bldgIfc;
    buildOpts.failOnValidationErrors = false;
    AiIfcBuildResult buildRes;
    QVERIFY2(AiIfcBuilder::buildFromBuildingIr(ir, buildOpts, buildRes), qPrintable(buildRes.error));
    QVERIFY(buildRes.openingVoidCount >= 2); // angled door + upper slab stair opening

    QFile rf(bldgIfc);
    QVERIFY(rf.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString stepText = QString::fromUtf8(rf.readAll());
    QVERIFY(stepText.contains(QLatin1String(".HIP_ROOF.")));
    QVERIFY(stepText.contains(QLatin1String("IFCTRIANGULATEDFACESET")));
    QVERIFY(stepText.contains(QLatin1String("SlabOpening")));

    // Check IFC geometry provider extracts both slab opening cut + surfaceFaces and hip roof faces
    const AiIfcModelIndex idx = AiIfcModelIndex::loadFromFile(bldgIfc);
    QVERIFY2(idx.isOk(), qPrintable(idx.diagnostics().errorMessage));
    const AiIfcGeometryProviderReport geomRep = AiIfcGeometryProvider::extractFromIfcFile(bldgIfc, idx);
    QVERIFY2(geomRep.ok, qPrintable(geomRep.errorMessage));
    bool foundVoidedSlab = false;
    bool foundHipRoofMesh = false;
    bool foundAngledWallOpeningFaces = false;
    for (const AiIfcElementGeometry &g : geomRep.geometries) {
        if (g.ifcClass == QLatin1String("IFCSLAB") && !g.openings.isEmpty()) {
            foundVoidedSlab = true;
            QVERIFY(!g.openings.first().surfaceFaces.isEmpty());
        }
        if (g.ifcClass == QLatin1String("IFCROOF") && g.surfaceFaces.size() >= 6) {
            foundHipRoofMesh = true;
        }
        if (g.ifcClass == QLatin1String("IFCWALL") && g.name.contains(QLatin1String("W_ANG")) && !g.openings.isEmpty()) {
            foundAngledWallOpeningFaces = !g.openings.first().surfaceFaces.isEmpty();
        }
    }
    QVERIFY(foundVoidedSlab);
    QVERIFY(foundHipRoofMesh);
    QVERIFY(foundAngledWallOpeningFaces);

    // Render 3D scene headlessly (exercises local-frame angled wall cut + slab opening cut)
    AiIfc3dScene scene;
    QVERIFY2(scene.loadFromIfcFile(bldgIfc, &err), qPrintable(err));
    AiIfc3dRenderOptions rOpts;
    rOpts.widthPx = 640;
    rOpts.heightPx = 480;
    rOpts.camera = AiIfc3dCamera::fromPreset(QStringLiteral("iso_sw"));
    const QImage img = scene.render(rOpts);
    QVERIFY(!img.isNull() && img.width() == 640 && img.height() == 480);
}

void tst_AiEng::testS301AutoZoomIssuesOnA1Sheet()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString a1Dwg = QDir(tmp.path()).filePath(QStringLiteral("s301_a1_sheet.dwg"));
    const QString modDwg = QDir(tmp.path()).filePath(QStringLiteral("s301_a1_sheet_mod.dwg"));

    // 1. Build an A1 sheet with deliberate text-on-line & text-on-text collisions
    const QJsonObject buildArgs{
        {QStringLiteral("output_path"), a1Dwg},
        {QStringLiteral("scale"), QStringLiteral("1:100")},
        {QStringLiteral("auto_resolve_overlaps"), false},
        {QStringLiteral("also_render_preview"), true},
        {QStringLiteral("gost_sheet"), QJsonObject{
            {QStringLiteral("format"), QStringLiteral("A1")},
            {QStringLiteral("orientation"), QStringLiteral("landscape")},
            {QStringLiteral("layout_name"), QStringLiteral("Лист_А1")},
            {QStringLiteral("scale"), QStringLiteral("1:100")}
        }},
        {QStringLiteral("layers"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("АР_Стены")}, {QStringLiteral("color"), 7}, {QStringLiteral("lineweight"), 0.35}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("АР_Тексты")}, {QStringLiteral("color"), 7}, {QStringLiteral("lineweight"), 0.18}}
        }},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("rect")}, {QStringLiteral("layer"), QStringLiteral("АР_Стены")}, {QStringLiteral("p1"), QJsonArray{0, 0}}, {QStringLiteral("p2"), QJsonArray{24000, 14000}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("АР_Стены")}, {QStringLiteral("p1"), QJsonArray{0, 7000}}, {QStringLiteral("p2"), QJsonArray{24000, 7000}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("layer"), QStringLiteral("АР_Тексты")}, {QStringLiteral("pos"), QJsonArray{4000, 6900}}, {QStringLiteral("height"), 250}, {QStringLiteral("text"), QStringLiteral("НАЕЗД_НА_СТЕНУ")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("layer"), QStringLiteral("АР_Тексты")}, {QStringLiteral("pos"), QJsonArray{16000, 3000}}, {QStringLiteral("height"), 250}, {QStringLiteral("text"), QStringLiteral("ПОДПИСЬ_ОДИН")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("layer"), QStringLiteral("АР_Тексты")}, {QStringLiteral("pos"), QJsonArray{16050, 3020}}, {QStringLiteral("height"), 250}, {QStringLiteral("text"), QStringLiteral("ПОДПИСЬ_ДВА")}}
        }}
    };

    const QJsonObject buildResp = AiDwgEngine::buildDwgDrawing(buildArgs);
    QVERIFY2(buildResp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(buildResp).toJson(QJsonDocument::Compact)));
    const QJsonObject buildRes = buildResp.value(QStringLiteral("result")).toObject();

    const QJsonArray visImgs = buildRes.value(QStringLiteral("_vision_images")).toArray();
    const QJsonArray autoZooms = buildRes.value(QStringLiteral("auto_zoom_issues")).toArray();
    QVERIFY2(autoZooms.size() >= 1 && autoZooms.size() <= 2, qPrintable(QJsonDocument(buildRes).toJson(QJsonDocument::Compact)));
    // Must contain overview PNG + zoomed issue crop(s) right after it
    QVERIFY2(visImgs.size() >= 1 + autoZooms.size(), qPrintable(QStringLiteral("Expected overview + auto-zoom crops in _vision_images")));
    QVERIFY(!visImgs.first().toObject().value(QStringLiteral("auto_zoom_issue")).toBool(false));
    bool foundAutoZoomVision = false;
    for (int i = 1; i < visImgs.size(); ++i) {
        const QJsonObject vi = visImgs.at(i).toObject();
        if (vi.value(QStringLiteral("auto_zoom_issue")).toBool(false)) {
            foundAutoZoomVision = true;
            QVERIFY(vi.value(QStringLiteral("label")).toString().contains(QStringLiteral("#HANDLE")));
            QVERIFY(!vi.value(QStringLiteral("data_url")).toString().isEmpty());
        }
    }
    QVERIFY(foundAutoZoomVision);

    for (const QJsonValue &azv : autoZooms) {
        const QJsonObject az = azv.toObject();
        QVERIFY(az.value(QStringLiteral("show_grid")).toBool(false));
        QVERIFY(az.value(QStringLiteral("show_handles")).toBool(false));
        QVERIFY(!az.value(QStringLiteral("handles")).toArray().isEmpty());
        QCOMPARE(az.value(QStringLiteral("bbox")).toArray().size(), 4);
        const QString imgPath = az.value(QStringLiteral("image_path")).toString();
        QVERIFY2(QFileInfo::exists(imgPath), qPrintable(imgPath));
        const QImage cropImg(imgPath);
        QVERIFY(!cropImg.isNull());
        const int maxDim = qMax(cropImg.width(), cropImg.height());
        QVERIFY2(maxDim >= 1000 && maxDim <= 1200, qPrintable(QStringLiteral("Unexpected crop dim: %1x%2").arg(cropImg.width()).arg(cropImg.height())));
    }

    // 2. Opt-out via auto_zoom_issues=false must suppress crops
    QJsonObject optOutArgs = buildArgs;
    optOutArgs.insert(QStringLiteral("output_path"), QDir(tmp.path()).filePath(QStringLiteral("s301_optout.dwg")));
    optOutArgs.insert(QStringLiteral("auto_zoom_issues"), false);
    const QJsonObject optOutResp = AiDwgEngine::buildDwgDrawing(optOutArgs);
    QVERIFY(optOutResp.value(QStringLiteral("ok")).toBool());
    QVERIFY(optOutResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("auto_zoom_issues")).toArray().isEmpty());

    // 3. auditDwg(deep=true, also_render_preview=true) must return overview + auto-zoom crops
    const QJsonObject auditResp = AiDwgEngine::auditDwg(QJsonObject{
        {QStringLiteral("file_path"), a1Dwg},
        {QStringLiteral("deep"), true},
        {QStringLiteral("also_render_preview"), true}
    });
    QVERIFY2(auditResp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(auditResp).toJson(QJsonDocument::Compact)));
    const QJsonObject auditRes = auditResp.value(QStringLiteral("result")).toObject();
    const QJsonArray auditAutoZoom = auditRes.value(QStringLiteral("auto_zoom_issues")).toArray();
    const QJsonArray auditVis = auditRes.value(QStringLiteral("_vision_images")).toArray();
    QVERIFY2(auditAutoZoom.size() >= 1 && auditAutoZoom.size() <= 2, qPrintable(QJsonDocument(auditRes).toJson(QJsonDocument::Compact)));
    QVERIFY(auditVis.size() >= 1 + auditAutoZoom.size());

    // 4. modifyDwgGeometry with also_render_preview=true must attach auto-zoom crops when collisions remain
    const QJsonObject modResp = AiDwgEngine::modifyDwgGeometry(QJsonObject{
        {QStringLiteral("file_path"), a1Dwg},
        {QStringLiteral("output_path"), modDwg},
        {QStringLiteral("also_render_preview"), true},
        {QStringLiteral("operations"), QJsonArray{
            QJsonObject{
                {QStringLiteral("action"), QStringLiteral("add")},
                {QStringLiteral("entities"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("type"), QStringLiteral("line")},
                        {QStringLiteral("layer"), QStringLiteral("АР_Стены")},
                        {QStringLiteral("p1"), QJsonArray{1000, 1000}},
                        {QStringLiteral("p2"), QJsonArray{3000, 1000}}
                    }
                }}
            }
        }}
    });
    QVERIFY2(modResp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(modResp).toJson(QJsonDocument::Compact)));
    const QJsonObject modRes = modResp.value(QStringLiteral("result")).toObject();
    QVERIFY(!modRes.value(QStringLiteral("auto_zoom_issues")).toArray().isEmpty());
}

void tst_AiEng::testS302DynamicBlockReconciliation()
{
    AiReconcileDwgInsert d1;
    d1.file = QStringLiteral("plan.dwg");
    d1.insertId = QStringLiteral("host:Model:101");
    d1.handle = QStringLiteral("101");
    d1.name = QStringLiteral("*U101");
    d1.blockName = QStringLiteral("*U101");
    d1.effectiveBlockName = QStringLiteral("Дверь_ДГ");
    d1.layer = QStringLiteral("АР_Двери");
    d1.layout = QStringLiteral("Model");
    d1.space = QStringLiteral("ModelSpace");
    d1.sourceKind = QStringLiteral("host");

    AiReconcileDwgInsert d2 = d1;
    d2.insertId = QStringLiteral("host:Model:102");
    d2.handle = QStringLiteral("102");

    AiReconcileDwgInsert qf;
    qf.file = QStringLiteral("plan.dwg");
    qf.insertId = QStringLiteral("host:Model:201");
    qf.handle = QStringLiteral("201");
    qf.name = QStringLiteral("*U202");
    qf.blockName = QStringLiteral("*U202");
    qf.attributes = QJsonObject{{QStringLiteral("effective_block_name"), QStringLiteral("QF_Breaker")}};
    qf.layer = QStringLiteral("ЭОМ_Щиты");
    qf.layout = QStringLiteral("Model");
    qf.space = QStringLiteral("ModelSpace");
    qf.sourceKind = QStringLiteral("host");

    AiReconcileSpecSource s1;
    s1.file = QStringLiteral("spec.xlsx");
    s1.sheet = QStringLiteral("Spec");
    s1.row = 2;
    s1.name = QStringLiteral("Дверь_ДГ");
    s1.mark = QStringLiteral("Дверь_ДГ");
    s1.qty = 2.0;
    s1.unit = QStringLiteral("шт");

    AiReconcileSpecSource s2;
    s2.file = QStringLiteral("spec.xlsx");
    s2.sheet = QStringLiteral("Spec");
    s2.row = 3;
    s2.name = QStringLiteral("QF_Breaker");
    s2.mark = QStringLiteral("QF_Breaker");
    s2.qty = 1.0;
    s2.unit = QStringLiteral("шт");

    AiReconciliationOptions opts;
    opts.countingScope = AiCountingScope::ModelOnly;
    const AiReconciliationResult rec = AiReconciliationEngine::reconcile({d1, d2, qf}, {s1, s2}, opts);
    QCOMPARE(rec.matchedCount, 2);
    QCOMPARE(rec.mismatchCount, 0);
    QCOMPARE(rec.onlyInDwgCount, 0);
    QCOMPARE(rec.onlyInSpecCount, 0);
    QCOMPARE(rec.excludedCount, 0);

    bool sawRawU101 = false;
    for (const AiReconciliationEntry &e : rec.items) {
        for (const QJsonValue &sv : e.dwgSources) {
            const QJsonObject so = sv.toObject();
            if (so.value(QStringLiteral("effective_block_name")).toString() == QStringLiteral("Дверь_ДГ") &&
                so.value(QStringLiteral("raw_block_name")).toString() == QStringLiteral("*U101")) {
                sawRawU101 = true;
            }
        }
    }
    QVERIFY(sawRawU101);
}

void tst_AiEng::testS304MaterialCatalogAndMassPropertiesInTitleBlock()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    // 1. Verify AiMaterialCatalog coverage & custom overrides
    AiMaterialSpec st45;
    QVERIFY(AiMaterialCatalog::lookup(QStringLiteral("Сталь 45"), st45));
    QCOMPARE(st45.densityKgM3, 7850.0);
    QVERIFY(st45.youngsModulusGpa > 190.0 && st45.yieldStrengthMpa > 300.0);

    AiMaterialSpec al6061;
    QVERIFY(AiMaterialCatalog::lookup(QStringLiteral("6061-T6"), al6061));
    QCOMPARE(al6061.densityKgM3, 2700.0);

    AiMaterialSpec tiVt6;
    QVERIFY(AiMaterialCatalog::lookup(QStringLiteral("ВТ6"), tiVt6));
    QCOMPARE(tiVt6.densityKgM3, 4430.0);

    AiMaterialSpec b25;
    QVERIFY(AiMaterialCatalog::lookup(QStringLiteral("B25"), b25));
    QCOMPARE(b25.densityKgM3, 2450.0);

    AiMaterialSpec absPoly;
    QVERIFY(AiMaterialCatalog::lookup(QStringLiteral("ABS"), absPoly));
    QCOMPARE(absPoly.densityKgM3, 1050.0);

    const AiMaterialSpec customMat = AiMaterialCatalog::resolveFromJson(QJsonObject{
        {QStringLiteral("material"), QStringLiteral("CustomAlloyX")},
        {QStringLiteral("density_kg_m3"), 5120.0},
        {QStringLiteral("E_gpa"), 140.0},
        {QStringLiteral("yield_mpa"), 420.0},
        {QStringLiteral("lambda_w_mk"), 22.5}
    });
    QCOMPARE(customMat.densityKgM3, 5120.0);
    QCOMPARE(customMat.youngsModulusGpa, 140.0);
    QCOMPARE(customMat.yieldStrengthMpa, 420.0);
    QCOMPARE(customMat.thermalConductivityWMk, 22.5);
    QVERIFY(customMat.isCustom);

    // 2. Build hollow steel cylinder with flange & 4 bolt holes (Сталь 45, 7850 kg/m3)
    // Flange: R=90, h=20 (z=0..20) with 4 bolt holes r=8 at PCD radius 72 mm
    // Sleeve: R=50, h=100 (z=20..120); central through-bore r=25 through both
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QJsonObject flangeWithHoles{
        {QStringLiteral("name"), QStringLiteral("Фланец")},
        {QStringLiteral("material"), QStringLiteral("Сталь 45")},
        {QStringLiteral("type"), QStringLiteral("subtract")},
        {QStringLiteral("base"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("cylinder")},
            {QStringLiteral("radius"), 90.0},
            {QStringLiteral("height"), 20.0},
            {QStringLiteral("segments"), 72}
        }},
        {QStringLiteral("tools"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 25.0}, {QStringLiteral("height"), 30.0}, {QStringLiteral("segments"), 72}, {QStringLiteral("translate"), QJsonArray{0.0, 0.0, -5.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 8.0}, {QStringLiteral("height"), 30.0}, {QStringLiteral("segments"), 36}, {QStringLiteral("translate"), QJsonArray{72.0, 0.0, -5.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 8.0}, {QStringLiteral("height"), 30.0}, {QStringLiteral("segments"), 36}, {QStringLiteral("translate"), QJsonArray{-72.0, 0.0, -5.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 8.0}, {QStringLiteral("height"), 30.0}, {QStringLiteral("segments"), 36}, {QStringLiteral("translate"), QJsonArray{0.0, 72.0, -5.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 8.0}, {QStringLiteral("height"), 30.0}, {QStringLiteral("segments"), 36}, {QStringLiteral("translate"), QJsonArray{0.0, -72.0, -5.0}}}
        }}
    };

    const QJsonObject sleeveHollow{
        {QStringLiteral("name"), QStringLiteral("Втулка")},
        {QStringLiteral("material"), QStringLiteral("Сталь 45")},
        {QStringLiteral("type"), QStringLiteral("subtract")},
        {QStringLiteral("base"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("cylinder")},
            {QStringLiteral("radius"), 50.0},
            {QStringLiteral("height"), 100.0},
            {QStringLiteral("segments"), 72},
            {QStringLiteral("translate"), QJsonArray{0.0, 0.0, 20.0}}
        }},
        {QStringLiteral("tool"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("cylinder")},
            {QStringLiteral("radius"), 25.0},
            {QStringLiteral("height"), 110.0},
            {QStringLiteral("segments"), 72},
            {QStringLiteral("translate"), QJsonArray{0.0, 0.0, 15.0}}
        }}
    };

    const QJsonObject cadArgs{
        {QStringLiteral("mode"), QStringLiteral("build_parametric")},
        {QStringLiteral("name"), QStringLiteral("Фланец_втулка_Ст45")},
        {QStringLiteral("project_code"), QStringLiteral("КМД-01.001")},
        {QStringLiteral("material"), QStringLiteral("Сталь 45")},
        {QStringLiteral("standards_profile"), QStringLiteral("RU_GOST")},
        {QStringLiteral("layout_mode"), QStringLiteral("single_sheet")},
        {QStringLiteral("output_dir"), tmp.path()},
        {QStringLiteral("export_stl"), false},
        {QStringLiteral("export_obj"), false},
        {QStringLiteral("export_dwg"), true},
        {QStringLiteral("dwg_views"), QJsonArray{QStringLiteral("front"), QStringLiteral("top")}},
        {QStringLiteral("render_views"), QJsonArray{}},
        {QStringLiteral("parts"), QJsonArray{flangeWithHoles, sleeveHollow}}
    };

    const QJsonObject resp = AiCadOfficeEngine::buildCad3d(cadArgs);
    QVERIFY2(resp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(resp).toJson(QJsonDocument::Compact))));
    const QJsonObject res = resp.value(QStringLiteral("result")).toObject();
    const QJsonObject mp = res.value(QStringLiteral("mass_properties")).toObject();
    QVERIFY2(!mp.isEmpty(), "build_cad_3d must return mass_properties");

    // Analytical reference values
    constexpr double pi = 3.14159265358979323846;
    const double vFlangeRing = pi * (90.0 * 90.0 - 25.0 * 25.0) * 20.0;
    const double vFourHoles = 4.0 * pi * (8.0 * 8.0) * 20.0;
    const double vFlange = vFlangeRing - vFourHoles;
    const double vBoss = pi * (50.0 * 50.0 - 25.0 * 25.0) * 100.0;
    const double vExpected = vFlange + vBoss;
    const double mExpectedKg = vExpected * 7850.0 * 1e-9;
    const double zcExpected = (vFlange * 10.0 + vBoss * 70.0) / vExpected;
    const double rho = 7850.0 * 1e-9;
    const double izzFlangeRing = 0.5 * (vFlangeRing * rho) * (90.0 * 90.0 + 25.0 * 25.0);
    const double izzFourHoles = 4.0 * ((pi * 64.0 * 20.0) * rho) * (0.5 * 64.0 + 72.0 * 72.0);
    const double izzBoss = 0.5 * (vBoss * rho) * (50.0 * 50.0 + 25.0 * 25.0);
    const double izzExpected = izzFlangeRing - izzFourHoles + izzBoss;

    const double gotMassKg = mp.value(QStringLiteral("mass_kg")).toDouble(0.0);
    const double massRelErr = std::abs(gotMassKg - mExpectedKg) / mExpectedKg;
    QVERIFY2(massRelErr < 0.005,
             qPrintable(QStringLiteral("Mass relative error %1%% >= 0.5%% (got=%2 kg, expected=%3 kg)")
                            .arg(massRelErr * 100.0, 0, 'f', 3).arg(gotMassKg, 0, 'f', 4).arg(mExpectedKg, 0, 'f', 4)));

    const QJsonArray com = mp.value(QStringLiteral("center_of_mass_mm")).toArray();
    QCOMPARE(com.size(), 3);
    QVERIFY2(std::abs(com.at(0).toDouble()) < 0.1 && std::abs(com.at(1).toDouble()) < 0.1 &&
             std::abs(com.at(2).toDouble() - zcExpected) < 0.25,
             qPrintable(QStringLiteral("Center of mass mismatch: got=[%1,%2,%3], expected=[0,0,%4]")
                            .arg(com.at(0).toDouble()).arg(com.at(1).toDouble()).arg(com.at(2).toDouble()).arg(zcExpected)));

    const QJsonObject inertia = mp.value(QStringLiteral("inertia_tensor_kg_mm2")).toObject();
    const double gotIzz = inertia.value(QStringLiteral("Izz")).toDouble(0.0);
    const double izzRelErr = std::abs(gotIzz - izzExpected) / izzExpected;
    QVERIFY2(izzRelErr < 0.01,
             qPrintable(QStringLiteral("Izz relative error %1%% >= 1%% (got=%2, expected=%3)")
                            .arg(izzRelErr * 100.0, 0, 'f', 3).arg(gotIzz).arg(izzExpected)));

    const QJsonArray pmom = mp.value(QStringLiteral("principal_moments_kg_mm2")).toArray();
    QCOMPARE(pmom.size(), 3);
    QVERIFY(pmom.at(0).toDouble() > 0.0 && pmom.at(0).toDouble() <= pmom.at(1).toDouble() &&
            pmom.at(1).toDouble() <= pmom.at(2).toDouble());

    // 3. Verify generated 2D DWG title block carries the GOST 2.109 rounded mass & material!
    const QString dwgPath = res.value(QStringLiteral("dwg_path")).toString();
    QVERIFY2(!dwgPath.isEmpty() && QFileInfo::exists(dwgPath), qPrintable(dwgPath));
    const QString expectedMassLabel = mp.value(QStringLiteral("mass_title_block_gost")).toString();
    QVERIFY(!expectedMassLabel.isEmpty());

    const QJsonObject insp = AiDwgEngine::inspectDwg(QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("include_blocks"), true},
        {QStringLiteral("max_block_samples"), 50}
    });
    QVERIFY(insp.value(QStringLiteral("ok")).toBool());
    const QJsonObject inspRes = insp.value(QStringLiteral("result")).toObject();
    const QString inspDump = QString::fromUtf8(QJsonDocument(inspRes).toJson(QJsonDocument::Compact));
    QVERIFY2(inspDump.contains(expectedMassLabel) && inspDump.contains(QStringLiteral("Сталь 45")),
             qPrintable(QStringLiteral("Generated DWG title block missing mass '%1' or material 'Сталь 45': %2")
                            .arg(expectedMassLabel, inspDump.left(1200))));
}

void tst_AiEng::testS305NativeStepAp214AndAssemblyMates()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Assemble 3 parts strictly via declarative mates[] (parts start offset far apart, mates snap them!)
    //    - BasePlate: 160 x 160 x 20 mm centered in XY at (0,0), z in [0, 20]
    //    - HubSleeve: cylinder R=40, H=80 starting displaced at (300, -250, -50) -> coaxial(axis_z) + coincident_plane(top/bottom) -> z in [20, 100], centered at (0,0)
    //    - TopCap: cylinder R=55, H=15 starting displaced at (-180, 120, 400) -> coaxial(axis_z) + distance(top/bottom, offset_mm=10) -> z in [110, 125], centered at (0,0)
    const QJsonObject asmArgs{
        {QStringLiteral("mode"), QStringLiteral("build_parametric")},
        {QStringLiteral("name"), QStringLiteral("Узел_подшипника_S305")},
        {QStringLiteral("material"), QStringLiteral("Сталь 45")},
        {QStringLiteral("output_dir"), tmp.path()},
        {QStringLiteral("export_step"), true},
        {QStringLiteral("export_stl"), false},
        {QStringLiteral("export_obj"), false},
        {QStringLiteral("export_dwg"), false},
        {QStringLiteral("render_views"), QJsonArray{}},
        {QStringLiteral("parts"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("BasePlate")},
                {QStringLiteral("material"), QStringLiteral("Ст3")},
                {QStringLiteral("color"), QStringLiteral("#7A8FA6")},
                {QStringLiteral("type"), QStringLiteral("box")},
                {QStringLiteral("size"), QJsonArray{160.0, 160.0, 20.0}},
                {QStringLiteral("translate"), QJsonArray{-80.0, -80.0, 0.0}}
            },
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("HubSleeve")},
                {QStringLiteral("material"), QStringLiteral("Сталь 45")},
                {QStringLiteral("color"), QStringLiteral("#5C7694")},
                {QStringLiteral("type"), QStringLiteral("cylinder")},
                {QStringLiteral("radius"), 40.0},
                {QStringLiteral("height"), 80.0},
                {QStringLiteral("segments"), 36},
                {QStringLiteral("translate"), QJsonArray{300.0, -250.0, -50.0}}
            },
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("TopCap")},
                {QStringLiteral("material"), QStringLiteral("Д16Т")},
                {QStringLiteral("color"), QStringLiteral("#C5D2DE")},
                {QStringLiteral("type"), QStringLiteral("cylinder")},
                {QStringLiteral("radius"), 55.0},
                {QStringLiteral("height"), 15.0},
                {QStringLiteral("segments"), 36},
                {QStringLiteral("translate"), QJsonArray{-180.0, 120.0, 400.0}}
            }
        }},
        {QStringLiteral("mates"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("coaxial")}, {QStringLiteral("target"), QStringLiteral("BasePlate")}, {QStringLiteral("part"), QStringLiteral("HubSleeve")}, {QStringLiteral("axis"), QStringLiteral("axis_z")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("coincident_plane")}, {QStringLiteral("target"), QStringLiteral("BasePlate")}, {QStringLiteral("target_face"), QStringLiteral("top")}, {QStringLiteral("part"), QStringLiteral("HubSleeve")}, {QStringLiteral("part_face"), QStringLiteral("bottom")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("coaxial")}, {QStringLiteral("target"), QStringLiteral("HubSleeve")}, {QStringLiteral("part"), QStringLiteral("TopCap")}, {QStringLiteral("axis"), QStringLiteral("axis_z")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("distance")}, {QStringLiteral("target"), QStringLiteral("HubSleeve")}, {QStringLiteral("target_face"), QStringLiteral("top")}, {QStringLiteral("part"), QStringLiteral("TopCap")}, {QStringLiteral("part_face"), QStringLiteral("bottom")}, {QStringLiteral("offset_mm"), 10.0}}
        }}
    };

    const QJsonObject buildResp = AiCadOfficeEngine::buildCad3d(asmArgs);
    QVERIFY2(buildResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(buildResp).toJson(QJsonDocument::Compact))));
    const QJsonObject buildRes = buildResp.value(QStringLiteral("result")).toObject();
    const QString stepPath = buildRes.value(QStringLiteral("step_path")).toString();
    QVERIFY2(!stepPath.isEmpty() && QFileInfo::exists(stepPath), "build_cad_3d(export_step=true) must create .step without FreeCAD");
    QCOMPARE(buildRes.value(QStringLiteral("mates_applied")).toArray().size(), 4);

    // Verify assembled bbox: X in [-80,80] (160), Y in [-80,80] (160), Z in [0, 125] (125)
    const QJsonArray builtBbox = buildRes.value(QStringLiteral("bbox_mm")).toArray();
    QCOMPARE(builtBbox.size(), 3);
    QVERIFY(std::abs(builtBbox.at(0).toDouble() - 160.0) < 0.1);
    QVERIFY(std::abs(builtBbox.at(1).toDouble() - 160.0) < 0.1);
    QVERIFY(std::abs(builtBbox.at(2).toDouble() - 125.0) < 0.1);

    // Verify STEP AP214 raw header & assembly entities
    {
        QFile sf(stepPath);
        QVERIFY(sf.open(QIODevice::ReadOnly));
        const QString stepTxt = QString::fromUtf8(sf.readAll());
        QVERIFY(stepTxt.contains(QLatin1String("ISO-10303-21;")));
        QVERIFY(stepTxt.contains(QLatin1String("AUTOMOTIVE_DESIGN")));
        QVERIFY(stepTxt.contains(QLatin1String("NEXT_ASSEMBLY_USAGE_OCCURRENCE")));
        QVERIFY(stepTxt.contains(QLatin1String("FACETED_BREP")));
        QVERIFY(stepTxt.contains(QLatin1String("CLOSED_SHELL")));
        QVERIFY(stepTxt.contains(QLatin1String("COLOUR_RGB")));
        QVERIFY(stepTxt.contains(QLatin1String("STYLED_ITEM")));
    }

    // 2. Native inspect_step_iges on clean machine without FreeCAD (adapter_cli_path="__none__", skip_system_discovery=true)
    const QJsonObject inspResp = AiCadOfficeEngine::inspectOrConvertStepIges(QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("inspect")},
        {QStringLiteral("file_path"), stepPath},
        {QStringLiteral("adapter_cli_path"), QStringLiteral("__none__")},
        {QStringLiteral("skip_system_discovery"), true}
    });
    QVERIFY2(inspResp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(inspResp).toJson(QJsonDocument::Compact))));
    const QJsonObject inspRes = inspResp.value(QStringLiteral("result")).toObject();
    QVERIFY(inspRes.value(QStringLiteral("native_step_engine")).toBool());
    QCOMPARE(inspRes.value(QStringLiteral("parts_count")).toInt(), 3);
    QCOMPARE(inspRes.value(QStringLiteral("solids_count")).toInt(), 3);
    QCOMPARE(inspRes.value(QStringLiteral("assembly_relations_count")).toInt(), 3);
    QCOMPARE(inspRes.value(QStringLiteral("faces_count")).toInt(), 6 + 38 + 38); // planar faces of a box and two 36-sided cylinders

    QStringList readPartNames;
    for (const QJsonValue &pv : inspRes.value(QStringLiteral("parts")).toArray()) {
        readPartNames.append(pv.toObject().value(QStringLiteral("name")).toString());
    }
    QVERIFY2(readPartNames.contains(QStringLiteral("BasePlate")) &&
             readPartNames.contains(QStringLiteral("HubSleeve")) &&
             readPartNames.contains(QStringLiteral("TopCap")),
             qPrintable(readPartNames.join(QStringLiteral(", "))));

    const QJsonArray stepSize = inspRes.value(QStringLiteral("bbox_mm")).toObject().value(QStringLiteral("size")).toArray();
    QCOMPARE(stepSize.size(), 3);
    QVERIFY(std::abs(stepSize.at(0).toDouble() - 160.0) < 0.2);
    QVERIFY(std::abs(stepSize.at(1).toDouble() - 160.0) < 0.2);
    QVERIFY(std::abs(stepSize.at(2).toDouble() - 125.0) < 0.2);

    // 3. Native conversion STEP -> STL & STEP -> IFC4 without FreeCAD
    const QString outStl = QDir(tmp.path()).filePath(QStringLiteral("from_step.stl"));
    const QJsonObject convStl = AiCadOfficeEngine::inspectOrConvertStepIges(QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("convert_to_stl")},
        {QStringLiteral("file_path"), stepPath},
        {QStringLiteral("output_path"), outStl},
        {QStringLiteral("adapter_cli_path"), QStringLiteral("__none__")},
        {QStringLiteral("skip_system_discovery"), true}
    });
    QVERIFY2(convStl.value(QStringLiteral("ok")).toBool(), qPrintable(convStl.value(QStringLiteral("error")).toString()));
    QVERIFY(QFileInfo(outStl).size() > 500);

    const QString outIfc = QDir(tmp.path()).filePath(QStringLiteral("from_step.ifc"));
    const QJsonObject convIfc = AiCadOfficeEngine::inspectOrConvertStepIges(QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("convert_to_ifc")},
        {QStringLiteral("file_path"), stepPath},
        {QStringLiteral("output_path"), outIfc},
        {QStringLiteral("adapter_cli_path"), QStringLiteral("__none__")},
        {QStringLiteral("skip_system_discovery"), true}
    });
    QVERIFY2(convIfc.value(QStringLiteral("ok")).toBool(), qPrintable(convIfc.value(QStringLiteral("error")).toString()));
    QVERIFY(QFileInfo(outIfc).size() > 500);

    // 4. Contradictory mates detection must fail cleanly with explicit diagnostic!
    QJsonObject badSpec = asmArgs;
    QJsonArray badMates = asmArgs.value(QStringLiteral("mates")).toArray();
    badMates.append(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("distance")},
        {QStringLiteral("target"), QStringLiteral("BasePlate")},
        {QStringLiteral("target_face"), QStringLiteral("top")},
        {QStringLiteral("part"), QStringLiteral("HubSleeve")},
        {QStringLiteral("part_face"), QStringLiteral("bottom")},
        {QStringLiteral("offset_mm"), 45.0} // contradicts coincident_plane(offset=0) on Z!
    });
    badSpec.insert(QStringLiteral("mates"), badMates);
    AiParametric3dModel badModel;
    QString conflictErr;
    QVERIFY(!AiParametric3dEngine::buildFromJson(badSpec, badModel, &conflictErr));
    QVERIFY2(conflictErr.contains(QLatin1String("Conflicting mate"), Qt::CaseInsensitive), qPrintable(conflictErr));
}

void tst_AiEng::testS306Mechanical2dSectionHatchCenterlinesAndZeroCollisions()
{
    QString exeErr, exe;
    QVERIFY2(AiTestFixtures::requireDwgCoreExe(exe, &exeErr), qPrintable(exeErr));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // Build a 2-part mechanical assembly with holes via mates[]:
    //  1) BaseFlange (Сталь 45): R=80, H=22 with central through-bore R=22 and 4 bolt holes R=7 at PCD=60
    //  2) UpperSleeve (Д16Т): R=48, H=65 with central through-bore R=22 + horizontal cross-bore R=10 along Y
    //     (so vertical section Y=0 cuts RIGHT through BOTH solid metal walls AND encircles the empty Y-bore cavity as a true island hole!)
    const QJsonObject baseFlange{
        {QStringLiteral("name"), QStringLiteral("BaseFlange")},
        {QStringLiteral("material"), QStringLiteral("Сталь 45")},
        {QStringLiteral("type"), QStringLiteral("subtract")},
        {QStringLiteral("base"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("cylinder")},
            {QStringLiteral("radius"), 80.0},
            {QStringLiteral("height"), 22.0},
            {QStringLiteral("segments"), 48}
        }},
        {QStringLiteral("tools"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 22.0}, {QStringLiteral("height"), 32.0}, {QStringLiteral("segments"), 48}, {QStringLiteral("translate"), QJsonArray{0.0, 0.0, -5.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 7.0}, {QStringLiteral("height"), 32.0}, {QStringLiteral("segments"), 24}, {QStringLiteral("translate"), QJsonArray{60.0, 0.0, -5.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 7.0}, {QStringLiteral("height"), 32.0}, {QStringLiteral("segments"), 24}, {QStringLiteral("translate"), QJsonArray{-60.0, 0.0, -5.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 7.0}, {QStringLiteral("height"), 32.0}, {QStringLiteral("segments"), 24}, {QStringLiteral("translate"), QJsonArray{0.0, 60.0, -5.0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("cylinder")}, {QStringLiteral("radius"), 7.0}, {QStringLiteral("height"), 32.0}, {QStringLiteral("segments"), 24}, {QStringLiteral("translate"), QJsonArray{0.0, -60.0, -5.0}}}
        }}
    };

    const QJsonObject upperSleeve{
        {QStringLiteral("name"), QStringLiteral("UpperSleeve")},
        {QStringLiteral("material"), QStringLiteral("Д16Т")},
        {QStringLiteral("type"), QStringLiteral("subtract")},
        {QStringLiteral("base"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("cylinder")},
            {QStringLiteral("radius"), 48.0},
            {QStringLiteral("height"), 65.0},
            {QStringLiteral("segments"), 48}
        }},
        {QStringLiteral("tool"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("cylinder")},
            {QStringLiteral("radius"), 22.0},
            {QStringLiteral("height"), 75.0},
            {QStringLiteral("segments"), 48},
            {QStringLiteral("translate"), QJsonArray{0.0, 0.0, -5.0}}
        }}
    };

    // Also include a solid housing plate with a through-bore along Y so the Y=0 section directly
    // has a closed outer polygon containing a closed inner hole island!
    const QJsonObject sideLug{
        {QStringLiteral("name"), QStringLiteral("SideLug")},
        {QStringLiteral("material"), QStringLiteral("Ст3")},
        {QStringLiteral("type"), QStringLiteral("subtract")},
        {QStringLiteral("base"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("box")},
            {QStringLiteral("size"), QJsonArray{50.0, 40.0, 50.0}},
            {QStringLiteral("translate"), QJsonArray{85.0, -20.0, 10.0}}
        }},
        {QStringLiteral("tool"), QJsonObject{
            {QStringLiteral("type"), QStringLiteral("cylinder")},
            {QStringLiteral("radius"), 10.0},
            {QStringLiteral("height"), 60.0},
            {QStringLiteral("segments"), 24},
            {QStringLiteral("rotate_deg"), QJsonArray{90.0, 0.0, 0.0}},
            {QStringLiteral("translate"), QJsonArray{110.0, 30.0, 35.0}}
        }}
    };

    const QJsonObject cadArgs{
        {QStringLiteral("mode"), QStringLiteral("build_parametric")},
        {QStringLiteral("name"), QStringLiteral("Корпус_фланцевый_S306")},
        {QStringLiteral("project_code"), QStringLiteral("ЕСКД-306.000СБ")},
        {QStringLiteral("standards_profile"), QStringLiteral("RU_GOST")},
        {QStringLiteral("layout_mode"), QStringLiteral("single_sheet")},
        {QStringLiteral("sheet_format"), QStringLiteral("A3")},
        {QStringLiteral("output_dir"), tmp.path()},
        {QStringLiteral("export_step"), true},
        {QStringLiteral("export_stl"), false},
        {QStringLiteral("export_obj"), false},
        {QStringLiteral("export_dwg"), true},
        {QStringLiteral("dwg_views"), QJsonArray{QStringLiteral("front"), QStringLiteral("top"), QStringLiteral("section")}},
        {QStringLiteral("render_views"), QJsonArray{}},
        {QStringLiteral("parts"), QJsonArray{baseFlange, upperSleeve, sideLug}},
        {QStringLiteral("mates"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("coaxial")}, {QStringLiteral("target"), QStringLiteral("BaseFlange")}, {QStringLiteral("part"), QStringLiteral("UpperSleeve")}, {QStringLiteral("axis"), QStringLiteral("axis_z")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("coincident_plane")}, {QStringLiteral("target"), QStringLiteral("BaseFlange")}, {QStringLiteral("target_face"), QStringLiteral("top")}, {QStringLiteral("part"), QStringLiteral("UpperSleeve")}, {QStringLiteral("part_face"), QStringLiteral("bottom")}}
        }}
    };

    const QJsonObject resp = AiCadOfficeEngine::buildCad3d(cadArgs);
    QVERIFY2(resp.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(resp).toJson(QJsonDocument::Compact))));
    const QJsonObject res = resp.value(QStringLiteral("result")).toObject();

    const QString stepPath = res.value(QStringLiteral("step_path")).toString();
    const QString ifcPath = res.value(QStringLiteral("ifc_path")).toString();
    const QString dwgPath = res.value(QStringLiteral("dwg_path")).toString();
    QVERIFY2(!stepPath.isEmpty() && QFileInfo::exists(stepPath), "S3-06 missing .step");
    QVERIFY2(!ifcPath.isEmpty() && QFileInfo::exists(ifcPath), "S3-06 missing .ifc");
    QVERIFY2(!dwgPath.isEmpty() && QFileInfo::exists(dwgPath), "S3-06 missing .dwg");

    // 1. Inspect DWG: verify Hatch entities exist in cut metal, centerlines exist on IR_Осевые, and mass is in title block!
    const QJsonObject insp = AiDwgEngine::inspectDwg(QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("include_blocks"), true},
        {QStringLiteral("max_block_samples"), 50}
    });
    QVERIFY(insp.value(QStringLiteral("ok")).toBool());
    const QJsonObject inspRes = insp.value(QStringLiteral("result")).toObject();
    bool hasCenterlineLayer = false;
    bool hasHatchLayer = false;
    int centerlineCount = 0;
    int hatchLayerCount = 0;
    for (const QJsonValue &lv : inspRes.value(QStringLiteral("layers")).toArray()) {
        const QJsonObject lo = lv.toObject();
        const QString ln = lo.value(QStringLiteral("name")).toString();
        const int ec = lo.value(QStringLiteral("entity_count")).toInt();
        if (ln == QStringLiteral("IR_Осевые")) {
            centerlineCount = ec;
            hasCenterlineLayer = (ec >= 4);
        }
        if (ln == QStringLiteral("IR_Штриховка")) {
            hatchLayerCount = ec;
            hasHatchLayer = (ec >= 3);
        }
    }
    QVERIFY2(hasCenterlineLayer,
             qPrintable(QStringLiteral("S3-06 expected dash-dot centerlines on IR_Осевые (>= 4), got %1 (hatchLayer=%2, layers=%3)")
                            .arg(centerlineCount).arg(hatchLayerCount)
                            .arg(QString::fromUtf8(QJsonDocument(inspRes.value(QStringLiteral("layers")).toArray()).toJson(QJsonDocument::Compact)))));
    QVERIFY2(hasHatchLayer,
             qPrintable(QStringLiteral("S3-06 expected ANSI31 section hatches on IR_Штриховка (>= 3), got %1").arg(hatchLayerCount)));

    // Verify title block carries computed GOST mass
    const QString expectedMass = res.value(QStringLiteral("mass_properties")).toObject()
                                     .value(QStringLiteral("mass_title_block_gost")).toString();
    const QString inspDump = QString::fromUtf8(QJsonDocument(inspRes).toJson(QJsonDocument::Compact));
    QVERIFY2(!expectedMass.isEmpty() && inspDump.contains(expectedMass),
             qPrintable(QStringLiteral("S3-06 title block missing computed mass '%1'").arg(expectedMass)));

    // 2. Verify actual Hatch entities & that empty bore/hole voids have NO solid hatch covering them
    const QJsonObject qHatches = AiDwgEngine::queryDwgSpatial(QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("mode"), QStringLiteral("list")},
        {QStringLiteral("layout"), QStringLiteral("Model")},
        {QStringLiteral("layers"), QJsonArray{QStringLiteral("IR_Штриховка")}},
        {QStringLiteral("limit"), 50}
    });
    QVERIFY2(qHatches.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(qHatches).toJson(QJsonDocument::Compact))));
    const QJsonArray hItems = qHatches.value(QStringLiteral("result")).toObject().value(QStringLiteral("items")).toArray();
    int hatchEntities = 0;
    for (const QJsonValue &hv : hItems) {
        if (hv.toObject().value(QStringLiteral("type")).toString().contains(QLatin1String("Hatch"), Qt::CaseInsensitive)) {
            hatchEntities++;
        }
    }
    QVERIFY2(hatchEntities >= 3,
             qPrintable(QStringLiteral("S3-06 expected >= 3 true Hatch entities, got %1 (items=%2)")
                            .arg(hatchEntities)
                            .arg(QString::fromUtf8(QJsonDocument(hItems).toJson(QJsonDocument::Compact)))));
    // In hollow BaseFlange + UpperSleeve (central bore X in [-22, +22]), the section cuts into separate left & right
    // wall hatches whose X spans do NOT bridge across the empty central bore [-18, +18]!
    int splitHollowWallHatches = 0;
    for (const QJsonValue &hv : hItems) {
        const QJsonArray bb = hv.toObject().value(QStringLiteral("bbox")).toArray();
        if (bb.size() == 4) {
            const double w = bb.at(2).toDouble() - bb.at(0).toDouble();
            const double h = bb.at(3).toDouble() - bb.at(1).toDouble();
            // Flange wall width is 80 - 22 = 58 mm (split into 2 walls), sleeve wall width is 48 - 22 = 26 mm!
            if (w > 15.0 && w < 70.0 && h > 15.0 && h < 70.0) {
                splitHollowWallHatches++;
            }
        }
    }
    QVERIFY2(splitHollowWallHatches >= 4,
             qPrintable(QStringLiteral("S3-06 expected >= 4 hollow-wall cut hatches (left & right walls around empty bore), got %1")
                            .arg(splitHollowWallHatches)));

    // 3. Deep quality audit: paper_space_collisions == 0 AND quality score >= 88!
    const QJsonObject aud = AiDwgEngine::auditDwg(QJsonObject{
        {QStringLiteral("file_path"), dwgPath},
        {QStringLiteral("deep"), true},
        {QStringLiteral("include_preview"), false}
    });
    QVERIFY2(aud.value(QStringLiteral("ok")).toBool(),
             qPrintable(QString::fromUtf8(QJsonDocument(aud).toJson(QJsonDocument::Compact))));
    const QJsonObject audRes = aud.value(QStringLiteral("result")).toObject();
    const QJsonObject qScore = audRes.value(QStringLiteral("quality_report")).toObject();
    const int score = qScore.value(QStringLiteral("score")).toInt(0);
    const int paperCollisions = qScore.value(QStringLiteral("paper_space_collisions")).toInt(-1);
    QVERIFY2(paperCollisions == 0,
             qPrintable(QStringLiteral("S3-06 expected paper_space_collisions == 0, got %1 (quality=%2)")
                            .arg(paperCollisions)
                            .arg(QString::fromUtf8(QJsonDocument(qScore).toJson(QJsonDocument::Compact)).left(1200))));
    QVERIFY2(score >= 88,
             qPrintable(QStringLiteral("S3-06 expected quality score >= 88, got %1 (quality=%2)")
                            .arg(score)
                            .arg(QString::fromUtf8(QJsonDocument(qScore).toJson(QJsonDocument::Compact)).left(1200))));
}

// Densities from the standards named in the catalogue; 7850 with found = false is the reported steel assumption.
void tst_AiEng::testMaterialNames_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<double>("density");
    QTest::addColumn<bool>("found");
    QTest::addColumn<bool>("warned");
    const auto row = [](const char *name, double density, bool found, bool warned) { QTest::newRow(name) << QString::fromUtf8(name) << density << found << warned; };
    row("Cт3", 7850, true, false); // Latin C
    row("Сталь 45 ГОСТ 1050-2013", 7850, true, false);
    row("Бетон B25 W6 F150", 2450, true, false);
    row("Лист алюминиевый", 2700, true, false);
    row("труба медная М2", 8940, true, true);
    row("Стальной лист", 7850, true, false);
    row("Сталь 65Г", 7850, true, true);
    row("Нержавеющая сталь 08Х13", 7920, true, true);
    row("Бетон B25, утеплитель минвата", 2450, true, true);
    row("Газобетон D400 ГОСТ 31360", 400, true, true);
    row("D600", 600, true, true);
    row("Керамзитобетон D1200", 1200, true, true);
    row("Органическое стекло", 1190, true, false);
    row("Керамзитобетон", 7850, false, true);
    row("Стекловата", 7850, false, true);
    row("Стеклопластик", 7850, false, true);
    row("Труба D16", 7850, false, true);
    row("Плита 45", 7850, false, true);
    row("Дуб", 7850, false, true);
}
void tst_AiEng::testMaterialNames()
{
    QFETCH(QString, name);
    QFETCH(double, density);
    QFETCH(bool, found);
    QFETCH(bool, warned);
    AiMaterialSpec s;
    QCOMPARE(AiMaterialCatalog::lookup(name, s), found);
    QCOMPARE(s.densityKgM3, density);
    QVERIFY2(s.warnings.isEmpty() != warned, qPrintable(s.warnings.join(QLatin1Char('|'))));
    QCOMPARE(s.resolvedFromCatalog, found);
}

void tst_AiEng::testMaterialOverridesAndMass()
{
    const auto density = [](const QJsonObject &o) { return AiMaterialCatalog::resolveFromJson(o); };
    const QString mat = QStringLiteral("material");
    AiMaterialSpec s = density({{mat, QStringLiteral("Медь")}, {QStringLiteral("density"), QStringLiteral("8,9 г/см3")}});
    QCOMPARE(s.densityKgM3, 8900.0);
    QVERIFY(s.warnings.isEmpty());
    s = density({{mat, QStringLiteral("Медь")}, {QStringLiteral("density_g_cm3"), 8.9}});
    QCOMPARE(s.densityKgM3, 8900.0);
    s = density({{mat, QStringLiteral("Дуб")}, {QStringLiteral("density"), 700}});
    QCOMPARE(s.densityKgM3, 700.0);
    QVERIFY(s.warnings.isEmpty());
    s = density({{mat, QStringLiteral("Минвата")}, {QStringLiteral("density"), 24}}); // a light wool, not 24 g/cm3
    QCOMPARE(s.densityKgM3, 24.0);
    s = density({{mat, QStringLiteral("Сталь")}, {QStringLiteral("density_kg_m3"), QStringLiteral("тяжёлая")}});
    QCOMPARE(s.densityKgM3, 7850.0);
    QCOMPARE(s.warnings.size(), 1);
    s = density({{mat, QStringLiteral("Сталь")}, {QStringLiteral("E_gpa"), QStringLiteral("206000 МПа")}});
    QCOMPARE(s.youngsModulusGpa, 206.0);
    s = density({{mat, 45}});
    QCOMPARE(s.id, QStringLiteral("steel_45"));
    s = density({{mat, QStringLiteral("S355JR")}});
    QCOMPARE(s.displayName, QStringLiteral("S355JR"));

    // GOST 2.109: comma, three decimals below 0.1 kg; a mass of grams keeps two digits.
    QCOMPARE(AiMaterialCatalog::formatMassForTitleBlock(0.00042, true), QStringLiteral("0,00042"));
    QCOMPARE(AiMaterialCatalog::formatMassForTitleBlock(0.0123, true), QStringLiteral("0,012"));
    QCOMPARE(AiMaterialCatalog::formatMassForTitleBlock(61.68, true), QStringLiteral("61,7"));

    AiParametric3dModel m;
    QString err;
    const QJsonObject box{{QStringLiteral("name"), QStringLiteral("b")}, {QStringLiteral("type"), QStringLiteral("box")}, {QStringLiteral("size"), QJsonArray{100, 100, 100}}};
    QVERIFY(AiParametric3dEngine::buildFromJson({{QStringLiteral("name"), QStringLiteral("t")}, {QStringLiteral("parts"), QJsonArray{box}}}, m, &err));
    QCOMPARE(m.toSummaryJson().value(QStringLiteral("warnings")).toArray().size(), 1); // steel was assumed
}

// key "" means that the call must be refused; a non-zero `warnings` asks for at least one warning.
void tst_AiEng::testSimpleCalcModes_data()
{
    QTest::addColumn<QString>("json");
    QTest::addColumn<QString>("key");
    QTest::addColumn<double>("expected");
    QTest::addColumn<bool>("warned");
    const auto ok = [](const char *json, const char *key, double v, bool warned = false) { QTest::newRow(json) << QString::fromUtf8(json) << QString::fromLatin1(key) << v << warned; };
    const auto refused = [](const char *json) { QTest::newRow(json) << QString::fromUtf8(json) << QString() << 0.0 << false; };

    // Expressions: names are case-sensitive, constants do not hide missing values.
    ok(R"~({"expression":"E*I/L^2","params":{"E":2.06e11,"I":1e-6,"L":2}})~", "value", 51500);
    ok(R"~({"expression":"a*x + 1e5","params":{"a":2,"x":3}})~", "value", 100006);
    ok(R"~({"expression":"сумма*2","params":{"сумма":4}})~", "value", 8);
    ok(R"~({"expression":"p*2","params":{"P":"2,5"}})~", "value", 5);
    ok(R"~({"expression":"a+1","params":{"a":1,"cosphi":0.5}})~", "value", 2, true);
    ok(R"~({"expression":"log(8,2)+lg(100)"})~", "value", 5);
    ok(R"~({"expression":"round(1234,-2)"})~", "value", 1200);
    ok(R"~({"expression":"1/3e7"})~", "value", 3.33333e-8);
    refused(R"~({"expression":"1e200*1e120"})~");
    refused(R"~({"expression":"E*2"})~");
    refused(R"~({"expression":"e*2","params":{"E":5}})~");
    refused(R"~({"expression":"a*2","params":{"a":"5 мм"}})~");
    refused(R"~({"expression":"1/(1e200*1e200)"})~");
    refused(R"~({"expression":"sum(3,5;2)"})~");
    refused(R"~({"expression":"max(1, acos(2))"})~");
    refused(R"~({"expression":"1+1","precision":"два"})~");

    // Units: 1 GPa = 1e9 Pa, 1 mbar = 100 Pa, Mt/m prefixes are read as written.
    ok(R"~({"mode":"convert","value":206,"from_unit":"ГПа","to_unit":"МПа"})~", "value", 206000);
    ok(R"~({"mode":"convert","value":"5 мВт","to_unit":"Вт"})~", "value", 0.005);
    ok(R"~({"mode":"convert","value":5,"from_unit":"МВт","to_unit":"кВт"})~", "value", 5000);
    refused(R"~({"mode":"convert","value":"5 мм","from_unit":"см","to_unit":"м"})~");
    refused(R"~({"mode":"convert","value":"1,250","from_unit":"мм","to_unit":"м"})~");
    refused(R"~({"mode":"convert","value":1,"from_unit":"gal","to_unit":"l","unit_profile":"metrc"})~");

    // Tables.
    ok(R"~({"mode":"table_sum","items":[{"qty":2,"unit_price":"1 234,50 руб."}]})~", "grand_total_with_vat", 2469);
    ok(R"~({"mode":"table_sum","items":[{"qty":2,"unit_price":10},{"qty":1,"unit_price":"—"}]})~", "grand_total_with_vat", 20, true);
    ok(R"~({"mode":"table_sum","items":[{"name":"Раздел 1"},{"qty":2,"unit_price":10}]})~", "total_qty", 2, true);
    ok(R"~({"mode":"table_sum","items":[{"unit_price":10}]})~", "total_qty", 1, true);
    ok(R"~({"mode":"table_sum","items":[{"qty":2,"unit_weight":"1,5 т"}]})~", "total_weight", 3000, true);
    refused(R"~({"mode":"table_sum","items":[{"qty":2,"unit_price":"по запросу"}]})~");
    refused(R"~({"mode":"table_sum","items":[{"qty":2,"unit_price":"5 тыс. руб"}]})~");
    refused(R"~({"mode":"table_sum","items":[{"qty":1,"unit_price":10}],"expected_total":"нет"})~");
    refused(R"~({"mode":"table_sum","vat_rate":0.2,"items":[{"qty":1,"unit_price":10}]})~");
    refused(R"~({"mode":"table_sum","vat_included":"да","items":[{"qty":1,"unit_price":10}]})~");

    // Formulas. I = 45000/(sqrt3*380*0.85) = 80.44 A; DN pipe area pi*0.05^2/4 at 1 m/s = 7.069 m3/h.
    ok(R"~({"mode":"formula","formula":"three_phase_current","params":{"P_kw":45}})~", "I_a", 80.44);
    ok(R"~({"mode":"formula","formula":"voltage_drop","params":{"I_a":20,"L_m":50,"S_mm2":4,"material":"алюминий"}})~", "dU_v", 10.379);
    ok(R"~({"mode":"formula","formula":"pipe_flow","params":{"d_mm":50,"v_ms":1}})~", "flow_m3h", 7.069);
    ok(R"~({"mode":"formula","formula":"steel_pipe_weight","params":{"D_outer_mm":108,"wall_mm":4,"L_m":"10 м"}})~", "total_weight_kg", 102.59);
    ok(R"~({"mode":"formula","formula":"steel_pipe_weight","params":{"D_outer_mm":108,"wall_mm":4}})~", "total_weight_kg", 10.259, true);
    ok(R"~({"mode":"formula","formula":"concrete_volume","params":{"length_m":2,"width_m":3,"height_m":0.5,"lenght":1}})~", "volume_m3", 3, true);
    refused(R"~({"mode":"formula","formula":"concrete_volume","params":{"length_m":2,"width_m":3,"height_m":0.5,"density":2.4}})~");
    refused(R"~({"mode":"formula","formula":"steel_pipe_weight","params":{"D_outer_mm":108,"wall_mm":4,"L_m":"много"}})~");
    refused(R"~({"mode":"formula","formula":"heat_power","params":{"G_m3h":10,"dT_c":20,"Q_kw":100}})~");
    refused(R"~({"mode":"formula","formula":"heat_power","params":{"G_m3h":10,"t1_c":95,"t2_c":70,"dT_c":20}})~");
}
void tst_AiEng::testSimpleCalcModes()
{
    QFETCH(QString, json);
    QFETCH(QString, key);
    QFETCH(double, expected);
    QFETCH(bool, warned);
    const QJsonObject args = QJsonDocument::fromJson(json.toUtf8()).object();
    QVERIFY(!args.isEmpty());
    const QJsonObject rep = AiEngineeringTools::engineeringCalc(args);
    const QByteArray text = QJsonDocument(rep).toJson(QJsonDocument::Compact);
    QVERIFY2(rep.value(QStringLiteral("ok")).toBool() == !key.isEmpty(), text.constData());
    if (key.isEmpty()) {
        QVERIFY(!rep.value(QStringLiteral("error")).toString().isEmpty());
        return;
    }
    const QJsonObject r = rep.value(QStringLiteral("result")).toObject();
    QVERIFY2(r.contains(key), text.constData());
    QVERIFY2(std::abs(r.value(key).toDouble() - expected) <= 1e-4 * std::max(1e-9, std::abs(expected)), text.constData());
    if (warned) QVERIFY2(!r.value(QStringLiteral("warnings")).toArray().isEmpty(), text.constData());
}

// Expected values: I = P/(sqrt(3) U cos), I = P/U, v = Q/A, Q = A dT/R, M = q L^2/8, bore of GOST 3262-75 DN32 = 42.3 - 2*3.2 mm.
void tst_AiEng::testRegistryInputReading_data()
{
    QTest::addColumn<QString>("procedure");
    QTest::addColumn<QString>("json");
    QTest::addColumn<QString>("key"); // empty: the call must be refused
    QTest::addColumn<double>("expected");
    QTest::addColumn<bool>("warned");
    const auto row = [](const char *tag, const char *proc, const char *json, const char *key, double v, bool warned = false) {
        QTest::newRow(tag) << QString::fromUtf8(proc) << QString::fromUtf8(json) << QString::fromUtf8(key) << v << warned;
    };
    row("plain", "three_phase_current", R"~({"P_kw":10,"cos_phi":0.8})~", "I_a", 18.04);
    row("text with units", "three_phase_current", R"~({"P_kw":"10 кВт","cos_phi":"0,8"})~", "I_a", 18.04);
    row("watts in a kW field", "three_phase_current", R"~({"P_kw":"10000 Вт","cos_phi":0.8})~", "I_a", 18.04);
    row("wrong unit", "three_phase_current", R"~({"P_kw":"10 м","cos_phi":0.8})~", "", 0);
    row("words", "three_phase_current", R"~({"P_kw":"десять","cos_phi":0.8})~", "", 0);
    row("ambiguous separator", "three_phase_current", R"~({"P_kw":"1,250","cos_phi":0.8})~", "", 0);
    row("unreadable optional value", "three_phase_current", R"~({"P_kw":10,"cos_phi":"высокий"})~", "", 0);
    row("unknown parameter", "three_phase_current", R"~({"P_kw":10,"cos_phi":0.8,"kosinus":0.5})~", "I_a", 18.04, true);

    row("groups on one phase", "electrical_groups_load_drop",
        R"~({"groups":[{"P_kw":5,"L_m":10,"S_mm2":4,"phases":1,"cos_phi":1,"phase":"A"},{"P_kw":5,"L_m":10,"S_mm2":4,"phases":1,"cos_phi":1,"phase":"A"},{"P_kw":5,"L_m":10,"S_mm2":4,"phases":1,"cos_phi":1,"phase":"A"}],"panel_phases":3})~",
        "recommended_main_mcb_a", 80);
    row("groups spread over phases", "electrical_groups_load_drop",
        R"~({"groups":[{"P_kw":5,"L_m":10,"S_mm2":4,"phases":1,"cos_phi":1},{"P_kw":5,"L_m":10,"S_mm2":4,"phases":1,"cos_phi":1},{"P_kw":5,"L_m":10,"S_mm2":4,"phases":1,"cos_phi":1}],"panel_phases":3})~",
        "recommended_main_mcb_a", 25);
    row("no breaker is large enough", "electrical_groups_load_drop", R"~({"groups":[{"P_kw":10000,"L_m":10,"S_mm2":185,"phases":3,"cos_phi":1}]})~", "", 0);
    row("unreadable group length", "electrical_groups_load_drop", R"~({"groups":[{"P_kw":5,"L_m":"по месту","S_mm2":4,"phases":1}]})~", "", 0);

    row("Y/Yn transformer", "short_circuit_phase_zero", R"~({"L_m":50,"S_mm2":10,"transformer_kva":630,"transformer_uk_pct":5.5,"transformer_connection":"Y/Yn"})~", "", 0);
    row("duct velocity", "duct_aerodynamics_sizing", R"~({"Q_m3h":1000,"L_m":10,"shape":"round","fixed_diameter_mm":200})~", "velocity_ms", 8.84);
    row("pipe velocity", "hydraulic_pipe_sizing", R"~({"Q_ls":1,"L_m":10,"pipe_material":"steel","fixed_dn_mm":32})~", "velocity_ms", 0.988);
    row("wall heat loss", "heat_loss_radiators", R"~({"wall_area_m2":10,"R_wall":2,"t_inside_c":20,"t_outside_c":-30})~", "transmission_loss_w", 250);
    row("beam moment", "preliminary_structural_sizing", R"~({"element_type":"beam","span_m":6,"q_kn_m":10})~", "M_max_knm", 45);
}

void tst_AiEng::testRegistryInputReading()
{
    QFETCH(QString, procedure);
    QFETCH(QString, json);
    QFETCH(QString, key);
    QFETCH(double, expected);
    QFETCH(bool, warned);
    const QJsonObject inputs = QJsonDocument::fromJson(json.toUtf8()).object();
    QVERIFY(!inputs.isEmpty());
    const AiCalcResult r = AiCalcRegistry::execute(procedure, inputs, QStringLiteral("gost_29322_2014"));
    const QByteArray text = QJsonDocument(r.toJson()).toJson(QJsonDocument::Compact);
    QVERIFY2(r.ok == !key.isEmpty(), text.constData());
    if (key.isEmpty()) {
        QVERIFY(!r.errorMessage.isEmpty());
        QVERIFY(r.outputs.isEmpty());
        return;
    }
    QVERIFY2(r.outputs.contains(key), text.constData());
    QVERIFY2(std::abs(r.outputs.value(key) - expected) <= 2e-3 * std::abs(expected), text.constData());
    if (warned) QVERIFY2(!r.warnings.isEmpty(), text.constData());
}

// Expected values are elementary algebra or definitions.
void tst_AiEng::testNotebookStrictness_data()
{
    QTest::addColumn<QString>("script");
    QTest::addColumn<bool>("accepted");
    QTest::addColumn<double>("value");
    QTest::addColumn<QString>("unit");
    const auto ok = [](const char *s, double v, const char *u = "") { QTest::newRow(s) << QString::fromUtf8(s) << true << v << QString::fromUtf8(u); };
    const auto refused = [](const char *s) { QTest::newRow(s) << QString::fromUtf8(s) << false << 0.0 << QString(); };

    // Statements, continuation lines, digit grouping.
    ok("output('x', (1 +\n 2) * 3)", 9);
    ok("a = 10\nb = a\n    - 4\n    * 2\noutput('x', b)", 2);
    ok("if (1 < 2) { y = 1 } else { y = 2 }\noutput('x', y)", 1);
    ok("output('x', 1_250_000 / 1_000)", 1250);
    ok("output('x', 1_500_mm, 'm')", 1.5, "m");
    refused("x = 5 mm");
    refused("x = 1_50");
    refused("x = 12_5");
    refused("y = 5; x = 2 y");

    // Rounding works in the displayed unit and is refused when there is none.
    ok("output('x', ceil(1234.4_mm))", 1235, "mm");
    ok("output('x', ceil(5_m / 4, 'mm'))", 1250, "mm");
    ok("output('x', floor(0.3_m / 0.1_m))", 3);
    ok("output('x', ceil(0.3_m / 0.1_m))", 3);
    ok("output('x', round(1234, -2))", 1200);
    ok("output('x', round(12.345_kN, 1))", 12.3, "kN");
    refused("a = 2_m * 3_m\noutput('x', ceil(a))");

    // The unit of the operands is kept.
    ok("output('x', 2_kN + 500_N)", 2.5, "kN");
    ok("output('x', max([3_kN, 5_kN]))", 5, "kN");
    ok("output('x', 5_pct * 200_kN)", 10, "kN");
    ok("output('x', 5_pct * 200)", 10);

    // Temperatures: a reading and a difference are different things.
    ok("output('x', kelvin(20_degC))", 293.15, "K");
    ok("output('x', celsius(300_K))", 26.85, "degC");
    ok("output('x', 60_degC - 40_degC)", 20, "K");
    ok("output('x', (60_degC + 40_degC) / 2)", 50, "degC");
    ok("output('x', 20_degC + 5_K)", 25, "degC");
    refused("output('x', to(293.15_K, 'degC'))");
    refused("output('x', 300_K - 20_degC)");
    refused("output('x', max(300_K, 20_degC))");
    refused("assert(300_K > 20_degC)");

    // Matrices keep dimensions: F = K u, det of [N/m] 2x2 is N^2/m^2, torque = F * L.
    ok("u = solve_linear([[2_kN/1_mm, 0], [0, 4_kN/1_mm]], [6_kN, 2_kN])\noutput('x', u[0], 'mm')", 3, "mm");
    // Cantilever tip: L = 2 m, EI = 1 (N m2), F = 3 N -> v = F L^3 / (3 EI) = 8 m. Mixed translation and rotation rows.
    ok("EI = 1_N*1_m2; L = 2_m\nK = [[12*EI/L^3, -6*EI/L^2], [-6*EI/L^2, 4*EI/L]]\nu = solve_linear(K, [3_N, 0])\noutput('x', u[0], 'm')", 8, "m");
    ok("output('x', det([[2_m, 0], [0, 3_m]]), 'm2')", 6, "m2");
    ok("p = [[2_kN, 1_kN]] * [3_m, 4_m]\noutput('x', p[0], 'kN*m')", 10, "kN*m");
    ok("output('x', transpose([[1_m, 2_m]])[1][0], 'm')", 2, "m");
    refused("x = norm([3_mm, 4_kN])");
    refused("x = dot([1_mm, 2], [3, 4])");
    refused("x = solve_linear([[1_m, 1_kg], [1_m, 1_s]], [1_m, 1_m])");
    // A tiny but regular matrix is solved, det(diag(1e-9)^2) is not zero.
    ok("output('x', solve_linear([[1e-15]], [2e-15])[0])", 2);
    ok("output('x', det([[1e-9, 0], [0, 1e-9]]) * 1e18)", 1);
    ok("output('x', det([[1, 2], [2, 4]]))", 0);

    // Roots.
    ok("output('x', solve_root(fn(x) => x^2, 0, 1))", 0);
    ok("output('x', solve_root(fn(x) => x - 1000000, 0, 2e6))", 1e6);
    ok("output('x', solve_root(fn(x) => 1e-200 * (x - 3), 0, 10))", 3);
    ok("output('x', solve_root(fn(x) => (x - 0.1) * 3, 0.1, 1))", 0.1);
    refused("fn f(x) { if (x < 0.3) { return -1 } return 1 }\noutput('x', solve_root(f, 0, 1))");
    refused("output('x', solve_root(fn(x) => (x - 1)^2 + 0.001, 0, 3))");

    // Comparisons.
    ok("output('x', 0)\nassert([1, [2, 3]] == [1, [2, 3]])", 0);
    ok("output('x', 0)\nassert(0.1 + 0.2 == 0.3)\nassert(10_kN - 4_kN == 6_kN)\nassert(1_mm4 != 2_mm4)", 0);
    refused("assert(5 == '5')");

    ok("output('x', log(8, 2))", 3);
    refused("output('x', log(100))");
    refused("output('x', (-8) ^ (1/3))");
    refused("x = 1e200\nx *= 1e200");
    refused("a = [1, 2]\na[0.5] = 3");
    refused("output('x', clamp(5, 10, 1))");
}
void tst_AiEng::testNotebookStrictness()
{
    QFETCH(QString, script);
    QFETCH(bool, accepted);
    QFETCH(double, value);
    QFETCH(QString, unit);
    const QJsonObject rep = AiEngineeringSolver::evaluateScript(script);
    QVERIFY2(rep.value(QStringLiteral("ok")).toBool() == accepted, qPrintable(QString::fromUtf8(QJsonDocument(rep).toJson())));
    if (!accepted) {
        QVERIFY(!rep.value(QStringLiteral("error")).toString().isEmpty());
        return;
    }
    QVERIFY(rep.value(QStringLiteral("all_assertions_passed")).toBool());
    const QJsonObject x = rep.value(QStringLiteral("results")).toObject().value(QStringLiteral("x")).toObject();
    QVERIFY2(std::abs(x.value(QStringLiteral("value")).toDouble() - value) <= 1e-9 * std::max(1.0, std::abs(value)),
             qPrintable(QString::number(x.value(QStringLiteral("value")).toDouble(), 'g', 15)));
    QCOMPARE(x.value(QStringLiteral("unit")).toString(), unit);
}

void tst_AiEng::testNotebookRecursionAndLimits()
{
    const auto run = [](const QString &script, const QJsonObject &inputs = {}) { return AiEngineeringSolver::evaluateScript(script, inputs); };
    // 40! / 39! = 40
    const QString factorial = QStringLiteral("fn f(n) { if (n <= 1) { return 1 } return n * f(n - 1) }\noutput('x', f(40) / f(39))");
    QVERIFY(std::abs(run(factorial).value(QStringLiteral("results")).toObject().value(QStringLiteral("x")).toObject()
                         .value(QStringLiteral("value")).toDouble() - 40.0) < 1e-9);
    // 1500 terms are summed; growth by self-copy is stopped.
    const QJsonObject longSum = run(QStringLiteral("output('x', 0") + QStringLiteral("+1").repeated(1500) + QLatin1Char(')'));
    QCOMPARE(longSum.value(QStringLiteral("results")).toObject().value(QStringLiteral("x")).toObject().value(QStringLiteral("value")).toDouble(), 1500.0);
    QVERIFY(!run(QStringLiteral("a = [1]\nfor (i = 0; i < 40; i += 1) { a = [a, a] }")).value(QStringLiteral("ok")).toBool());
    QVERIFY(!run(QStringLiteral("s = 'ab'\nfor (i = 0; i < 40; i += 1) { s = s + s }")).value(QStringLiteral("ok")).toBool());
    // An index expression may change the array it indexes.
    const QJsonObject self = run(QStringLiteral("a = [0, 0, 0]\na[push(a, 7) - 1] = 5\noutput('x', a)"));
    QCOMPARE(self.value(QStringLiteral("results")).toObject().value(QStringLiteral("x")).toArray(), (QJsonArray{0, 0, 0, 5}));

    // Lists are printed in one unit, and the unit is named.
    const QJsonObject list = run(QStringLiteral("output('x', [100_mm, 0.2_m, 0])"));
    QCOMPARE(list.value(QStringLiteral("results")).toObject().value(QStringLiteral("x")).toArray(), (QJsonArray{100, 200, 0}));
    QCOMPARE(list.value(QStringLiteral("result_units")).toObject().value(QStringLiteral("x")).toString(), QStringLiteral("mm"));
    QVERIFY(list.value(QStringLiteral("markdown_report")).toString().contains(QStringLiteral("[100,200,0] mm")));

    // Numeric text is read as a number and reported; unreadable values stop the calculation.
    const QJsonObject text = run(QStringLiteral("output('x', d + 1_kN)"), {{QStringLiteral("d"), QStringLiteral("12,5 kN")}});
    QCOMPARE(text.value(QStringLiteral("results")).toObject().value(QStringLiteral("x")).toObject().value(QStringLiteral("value")).toDouble(), 13.5);
    QCOMPARE(text.value(QStringLiteral("warnings")).toArray().size(), 1);
    QVERIFY(!run(QStringLiteral("x = d"), {{QStringLiteral("d"), QStringLiteral("1,250")}}).value(QStringLiteral("ok")).toBool());
    QVERIFY(!run(QStringLiteral("x = d"), {{QStringLiteral("d"), QJsonObject{{QStringLiteral("value"), QStringLiteral("n/a")}, {QStringLiteral("unit"), QStringLiteral("mm")}}}})
                 .value(QStringLiteral("ok")).toBool());
    QVERIFY(!AiEngineeringSolver::execute({{QStringLiteral("script"), QStringLiteral("x = 1")}, {QStringLiteral("inputs"), QStringLiteral("d=5")}})
                 .value(QStringLiteral("ok")).toBool());
    // °C in a product is a difference: say so.
    QCOMPARE(run(QStringLiteral("output('x', 12e-6/1_K * 10_m * 50_degC, 'mm')")).value(QStringLiteral("warnings")).toArray().size(), 1);
}

namespace {

QByteArray stepFixture(const QString &name)
{
    QFile f(AiTestFixtures::findTestFixturesDir() + QStringLiteral("/step/") + name);
    return f.open(QIODevice::ReadOnly) ? f.readAll().replace("\r\n", "\n") : QByteArray();
}

struct StepResult
{
    bool ok = false;
    QString error;
    AiParametric3dModel model;
    AiStepInspectSummary summary;
    QJsonObject json;
};

StepResult readStep(const QByteArray &text)
{
    StepResult r;
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("in.step"));
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return r;
    f.write(text);
    f.close();
    r.ok = AiStepExchange::importStep(path, r.model, &r.summary, &r.error);
    r.json = AiStepExchange::summaryJson(r.model, r.summary);
    return r;
}

} // namespace

// tests/fixtures/step is written by tests/independent/engines/make_step_fixtures.py: solids, volumes and sizes are OpenCascade's.
void tst_AiEng::testStepReaderAgreesWithOpenCascade_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QJsonObject>("expected");
    const QJsonObject all = QJsonDocument::fromJson(stepFixture(QStringLiteral("expected.json"))).object();
    QVERIFY2(all.size() >= 48, "tests/fixtures/step is missing");
    for (auto it = all.begin(); it != all.end(); ++it) QTest::newRow(qPrintable(it.key())) << it.key() << it.value().toObject();
}

void tst_AiEng::testStepReaderAgreesWithOpenCascade()
{
    QFETCH(QString, name);
    QFETCH(QJsonObject, expected);
    const StepResult r = readStep(stepFixture(name + QStringLiteral(".step")));
    QVERIFY2(r.ok, qPrintable(r.error));
    QVERIFY2(r.summary.complete, qPrintable(r.summary.warnings.join('\n')));
    QVERIFY(r.json.value(QStringLiteral("volume_known")).toBool());
    QCOMPARE(r.summary.solidsCount, expected.value(QStringLiteral("solids")).toInt());

    // The declared tolerance has to cover the difference and has to be useful.
    const double volume = r.json.value(QStringLiteral("volume_mm3")).toDouble();
    const double exact = expected.value(QStringLiteral("volume")).toDouble();
    const double tolerance = r.json.value(QStringLiteral("volume_tolerance_mm3")).toDouble();
    QVERIFY2(std::abs(volume - exact) <= 1.05 * tolerance + 1e-6 * exact + 0.02,
             qPrintable(QStringLiteral("%1, OpenCascade %2, tolerance %3").arg(volume).arg(exact).arg(tolerance)));
    QVERIFY2(tolerance <= 0.04 * exact, qPrintable(QString::number(tolerance / exact)));

    const QJsonObject box = r.json.value(QStringLiteral("bbox_mm")).toObject();
    double size = 0.0;
    for (int i = 0; i < 3; ++i)
        size = std::max(size, expected.value(QStringLiteral("max")).toArray().at(i).toDouble() - expected.value(QStringLiteral("min")).toArray().at(i).toDouble());
    for (const QString &side : {QStringLiteral("min"), QStringLiteral("max")})
        for (int i = 0; i < 3; ++i) {
            const double got = box.value(side).toArray().at(i).toDouble(), want = expected.value(side).toArray().at(i).toDouble();
            QVERIFY2(std::abs(got - want) <= 2e-3 * size, qPrintable(QStringLiteral("%1[%2]: %3, OpenCascade %4").arg(side).arg(i).arg(got).arg(want)));
        }
}

void tst_AiEng::testStepReaderSaysWhatItCouldNotRead_data()
{
    QTest::addColumn<QString>("file");
    QTest::addColumn<QString>("find");
    QTest::addColumn<QString>("replace");
    QTest::newRow("surface of an unknown kind") << "cylinder" << "CYLINDRICAL_SURFACE" << "UNHEARD_OF_SURFACE";
    QTest::newRow("curve of an unknown kind") << "cylinder" << "CIRCLE\\(" << "CLOTHOID(";
    QTest::newRow("references to nothing") << "cylinder" << "PLANE\\('',#\\d+" << "PLANE('',#999999";
    QTest::newRow("negative radius") << "sphere" << "(SPHERICAL_SURFACE\\('',#\\d+,)" << "\\1-";
    QTest::newRow("component that is not a product") << "assembly_nested" << "(NEXT_ASSEMBLY_USAGE_OCCURRENCE\\('7','','',#5),#35" << "\\1,#15";
    QTest::newRow("sphere turned inside out") << "sphere_drilled" << "(ADVANCED_FACE\\('',\\(#\\d+\\),#\\d+,)\\.T\\." << "\\1.F.";
    QTest::newRow("contour away from its cylinder") << "cylinder" << "(CYLINDRICAL_SURFACE\\('',#\\d+,)" << "\\1 1.";
    QTest::newRow("face missing from the shell") << "box" << "(CLOSED_SHELL\\('',\\(#\\d+),#\\d+" << "\\1";
    QTest::newRow("record without a bracket") << "box" << "(PLANE\\('',#\\d+)\\)" << "\\1";
    QTest::newRow("assembly that contains itself") << "assembly_nested" << "(NEXT_ASSEMBLY_USAGE_OCCURRENCE\\('\\d+','',''),(#\\d+),#\\d+" << "\\1,\\2,\\2";
}

void tst_AiEng::testStepReaderSaysWhatItCouldNotRead()
{
    QFETCH(QString, file);
    QFETCH(QString, find);
    QFETCH(QString, replace);
    QString text = QString::fromLatin1(stepFixture(file + QStringLiteral(".step")));
    const QString before = text;
    text.replace(QRegularExpression(find), replace);
    QVERIFY(text != before);
    const StepResult r = readStep(text.toLatin1());
    if (!r.ok) {
        QVERIFY(!r.error.isEmpty());
        return;
    }
    QVERIFY(!r.summary.complete);
    QVERIFY(!r.summary.warnings.isEmpty());
    QVERIFY(!r.json.value(QStringLiteral("complete")).toBool());
    if (r.model.parts.size() == 1) {
        QVERIFY(!r.json.value(QStringLiteral("volume_known")).toBool());
        QCOMPARE(r.json.value(QStringLiteral("volume_mm3")).toDouble(), 0.0);
        QCOMPARE(r.model.totalMassKg, 0.0);
    }
}

void tst_AiEng::testStepReaderReportsEveryCutFile()
{
    const QByteArray text = stepFixture(QStringLiteral("plate_countersunk.step"));
    QVERIFY(!text.isEmpty());
    const qsizetype end = text.lastIndexOf("ENDSEC;");
    for (int i = 1; i < 60; ++i) {
        const StepResult r = readStep(text.left(end * i / 60));
        QVERIFY2(!r.ok || (!r.summary.complete && !r.summary.warnings.isEmpty()), qPrintable(QString::number(i)));
    }
}

// The body is placed twice through MAPPED_ITEM: twice as large, and mirrored in Z.
void tst_AiEng::testStepReaderScalesAndMirrorsMappedBodies()
{
    QString text = QString::fromLatin1(stepFixture(QStringLiteral("cone_frustum.step")));
    const StepResult plain = readStep(text.toLatin1());
    QVERIFY(plain.ok);
    const QRegularExpression used(QStringLiteral("(SHAPE_DEFINITION_REPRESENTATION\\(#\\d+,)#(\\d+)\\)"));
    const QString rep = used.match(text).captured(2);
    QVERIFY(!rep.isEmpty());
    const QRegularExpressionMatch body = QRegularExpression(QStringLiteral("#%1\\s*=\\s*\\w+\\('[^']*',\\(#(\\d+),[^)]*\\),\\s*#(\\d+)\\)").arg(rep)).match(text);
    QVERIFY(body.hasMatch());
    text.replace(used, QStringLiteral("\\1#90001)"));
    text.insert(text.lastIndexOf(QStringLiteral("ENDSEC;")),
                 QStringLiteral("#90001=SHAPE_REPRESENTATION('',(#90010,#90011),#%1);\n#90002=REPRESENTATION_MAP(#%2,#%3);\n"
                                "#90003=CARTESIAN_POINT('',(1000.,0.,0.));\n#90004=CARTESIAN_POINT('',(0.,0.,0.));\n"
                                "#90005=DIRECTION('',(1.,0.,0.));\n#90006=DIRECTION('',(0.,1.,0.));\n#90007=DIRECTION('',(0.,0.,-1.));\n"
                                "#90008=CARTESIAN_TRANSFORMATION_OPERATOR_3D('',#90005,#90006,#90003,2.,$);\n"
                                "#90009=CARTESIAN_TRANSFORMATION_OPERATOR_3D('',#90005,#90006,#90004,1.,#90007);\n"
                                "#90010=MAPPED_ITEM('',#90002,#90008);\n#90011=MAPPED_ITEM('',#90002,#90009);\n")
                     .arg(body.captured(2), body.captured(1), rep));
    const StepResult r = readStep(text.toLatin1());
    QVERIFY2(r.ok && r.summary.complete, qPrintable(r.summary.warnings.join('\n')));
    QCOMPARE(r.summary.solidsCount, 2);
    const double volume = plain.model.totalVolumeMm3;
    QVERIFY(volume > 0.0);
    QVERIFY2(std::abs(r.model.totalVolumeMm3 - 9.0 * volume) <= 1e-6 * volume, qPrintable(QString::number(r.model.totalVolumeMm3 / volume)));
    QVERIFY(std::abs(r.model.bboxMin[2] + plain.model.bboxMax[2]) < 1e-6);
    QVERIFY(std::abs(r.model.bboxMax[2] - 2.0 * plain.model.bboxMax[2]) < 1e-6);
}

QTEST_MAIN(tst_AiEng)
#include "tst_AiEng.moc"
