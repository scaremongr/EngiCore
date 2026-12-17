#include "AiBimEngine.h"
#include "AiDwgEngine.h"
#include "AiTestFixtures.h"
#include "engineering/AiIfcModelIndex.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

class tst_AiEng : public QObject
{
    Q_OBJECT

private slots:
    void testEng01SyntheticIfc2x3Ifc4ParitySchemaGuardAndDefects();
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

QTEST_MAIN(tst_AiEng)
#include "tst_AiEng.moc"
