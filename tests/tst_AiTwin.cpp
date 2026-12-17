#include "AiAgentService.h"
#include "AiTestFixtures.h"
#include "AiToolAccessPolicy.h"
#include "twin/AiAecBuildingDomainPack.h"
#include "twin/AiProjectTwin.h"
#include "twin/AiProjectTwinSync.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <memory>

class tst_AiTwin : public QObject
{
    Q_OBJECT

private slots:
    void testAecBuildingExampleLoadValidateAndResolve();
    void testAecBuildingValidatorDefects();
    void testAecBuildingDiffAxisBShiftAndSync();
    void testUniversalNonAecMechanicalTwin();
    void testSheetOverridesAndCompactDigestBothDomains();
    void testAgentServiceTwinToolsEndToEnd();
};

namespace {

QString findPilotTwinExamplePath()
{
    QStringList roots;
    roots << QDir::currentPath();
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        QDir d(appDir);
        for (int i = 0; i < 7; ++i) {
            const QString p = d.absolutePath();
            if (!roots.contains(p)) roots << p;
            if (!d.cdUp()) break;
        }
    }
    const QString rel = QStringLiteral("examples/house_2f_pilot/00_Brief/project_twin.example.json");
    for (const QString &base : roots) {
        const QString cand = QDir(base).filePath(rel);
        if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
            return QDir::cleanPath(QFileInfo(cand).absoluteFilePath());
        }
    }
    return {};
}

bool hasIssueCode(const AiTwinValidationReport &rep, int expectedRule, const QString &expectedCode)
{
    for (const AiTwinValidationIssue &iss : rep.errors) {
        if ((expectedRule <= 0 || iss.rule == expectedRule) && iss.code == expectedCode) {
            return true;
        }
    }
    return false;
}

bool writeTextFile(const QString &path, const QByteArray &content)
{
    const QFileInfo fi(path);
    if (!fi.absolutePath().isEmpty()) {
        QDir().mkpath(fi.absolutePath());
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return f.write(content) == content.size();
}

AiProjectTwin buildMechanicalGearboxTwin()
{
    AiProjectTwin twin;
    twin.schemaVersion = 1;
    twin.domain = QStringLiteral("mech_assembly_v1");
    twin.project.code = QStringLiteral("GBX-400");
    twin.project.name = QStringLiteral("Cylindrical Gearbox Stage 1");
    twin.project.stage = QStringLiteral("РКД");
    twin.project.units = QStringLiteral("mm");
    twin.project.standardsProfile = QStringLiteral("ISO_2768");
    twin.project.metrics = QJsonObject{
        {QStringLiteral("rated_torque_nm"), 420.0},
        {QStringLiteral("mass_kg"), 38.5}
    };

    twin.parameters.insert(QStringLiteral("module_mm"), AiTwinParameter{
        QStringLiteral("module_mm"), 2.5, QStringLiteral("mm"), QString(), QStringLiteral("Gear module")
    });
    twin.parameters.insert(QStringLiteral("gear_ratio"), AiTwinParameter{
        QStringLiteral("gear_ratio"), 4.0, QStringLiteral("ratio"), QString(), QStringLiteral("Transmission ratio")
    });
    twin.parameters.insert(QStringLiteral("oil_grade"), AiTwinParameter{
        QStringLiteral("oil_grade"), QStringLiteral("ISO VG 220"), QString(), QString(), QStringLiteral("Lubricant spec")
    });

    twin.datums.x = {
        AiDatumAxis{QStringLiteral("D_IN"), QStringLiteral("Input flange plane"), 0.0, {}},
        AiDatumAxis{QStringLiteral("D_MID"), QStringLiteral("Gear mesh plane"), 120.0, {}},
        AiDatumAxis{QStringLiteral("D_OUT"), QStringLiteral("Output cover plane"), 240.0, {}}
    };
    twin.datums.y = {
        AiDatumAxis{QStringLiteral("Y_CL"), QStringLiteral("Shaft centerline"), 0.0, {}},
        AiDatumAxis{QStringLiteral("Y_MNT"), QStringLiteral("Mounting foot axis"), 180.0, {}}
    };
    twin.datums.z = {
        AiDatumAxis{QStringLiteral("Z_BASE"), QStringLiteral("Base plate"), 0.0, {}},
        AiDatumAxis{QStringLiteral("Z_AXIS"), QStringLiteral("Main shaft elevation"), 110.0, {}},
        AiDatumAxis{QStringLiteral("Z_TOP"), QStringLiteral("Top inspection cover"), 260.0, {}}
    };

    twin.nodes = {
        AiTwinNode{QStringLiteral("HSG_BASE"), QStringLiteral("housing"), QString(), QString(),
                   QStringLiteral("z:Z_BASE"), QJsonObject{{QStringLiteral("casting"), QStringLiteral("EN-GJL-250")}},
                   QStringLiteral("Cast Iron"), QStringLiteral("IR_HOUSING")},
        AiTwinNode{QStringLiteral("SH_INPUT"), QStringLiteral("shaft_part"), QStringLiteral("HSG_BASE"), QStringLiteral("HSG_BASE"),
                   QStringLiteral("z:Z_AXIS"), QJsonObject{{QStringLiteral("diameter_mm"), 35.0}},
                   QStringLiteral("40Cr"), QStringLiteral("IR_SHAFTS")},
        AiTwinNode{QStringLiteral("GR_PINION"), QStringLiteral("gear"), QStringLiteral("SH_INPUT"), QStringLiteral("HSG_BASE"),
                   QStringLiteral("z:Z_AXIS"), QJsonObject{{QStringLiteral("teeth"), 21}},
                   QStringLiteral("18CrNiMo7-6"), QStringLiteral("IR_GEARS")},
        AiTwinNode{QStringLiteral("BRG_01"), QStringLiteral("bearing"), QStringLiteral("HSG_BASE"), QStringLiteral("HSG_BASE"),
                   QStringLiteral("z:Z_AXIS"), QJsonObject{{QStringLiteral("iso_code"), QStringLiteral("6207-2RS")}},
                   QStringLiteral("100Cr6"), QStringLiteral("IR_BEARINGS")}
    };

    twin.constraints = {
        AiTwinConstraint{QStringLiteral("C_MESH"), QStringLiteral("gear_mesh"),
                         QStringLiteral("SH_INPUT"), QStringLiteral("GR_PINION"),
                         QJsonObject{{QStringLiteral("center_distance_mm"), 112.5}}},
        AiTwinConstraint{QStringLiteral("C_ALIGN"), QStringLiteral("concentric"),
                         QStringLiteral("BRG_01"), QStringLiteral("SH_INPUT"),
                         QJsonObject{{QStringLiteral("clearance_mm"), 0.02}}}
    };

    twin.domainData = QJsonObject{
        {QStringLiteral("center_distance_mm"), 112.5},
        {QStringLiteral("lubrication_sump_l"), 1.8}
    };

    twin.artifacts = {
        AiTwinArtifact{QStringLiteral("PART_HSG_STEP"), QStringLiteral("3D/Housing.step"), QStringLiteral("step"),
                       QStringList{QStringLiteral("datums.x"), QStringLiteral("datums.z")}, QString(), QString(), QStringLiteral("missing")},
        AiTwinArtifact{QStringLiteral("CALC_GEARS_XLSX"), QStringLiteral("Calc/Gear_Calc.xlsx"), QStringLiteral("xlsx"),
                       QStringList{QStringLiteral("param:gear_ratio"), QStringLiteral("param:module_mm")}, QString(), QString(), QStringLiteral("missing")},
        AiTwinArtifact{QStringLiteral("DOC_OIL_DOCX"), QStringLiteral("Docs/Lubrication.docx"), QStringLiteral("docx"),
                       QStringList{QStringLiteral("param:oil_grade")}, QString(), QString(), QStringLiteral("missing")},
        AiTwinArtifact{QStringLiteral("ASSY_DRW_DWG"), QStringLiteral("2D/Gearbox_GA.dwg"), QStringLiteral("dwg"),
                       QStringList{QStringLiteral("PART_HSG_STEP"), QStringLiteral("CALC_GEARS_XLSX")}, QString(), QString(), QStringLiteral("missing")},
        AiTwinArtifact{QStringLiteral("RELEASE_PDF"), QStringLiteral("Release/Gearbox_Pack.pdf"), QStringLiteral("pdf"),
                       QStringList{QStringLiteral("ASSY_DRW_DWG"), QStringLiteral("DOC_OIL_DOCX")}, QString(), QString(), QStringLiteral("missing")}
    };

    return twin;
}

class TestMechAssemblyPack final : public IAiTwinDomainPack
{
public:
    QString domainId() const override
    {
        return QStringLiteral("mech_assembly_v1");
    }

    bool validate(const AiProjectTwin &twin, QStringList &errorsOut, QStringList &warningsOut) const override
    {
        Q_UNUSED(warningsOut);
        if (twin.parameters.contains(QStringLiteral("gear_ratio"))) {
            const double ratio = twin.parameters.value(QStringLiteral("gear_ratio")).value.toDouble(0.0);
            if (ratio < 1.0) {
                errorsOut.append(QStringLiteral("Gear ratio must be >= 1.0 for speed-reducing gearbox."));
            }
        }
        const double centerDist = twin.domainData.value(QStringLiteral("center_distance_mm")).toDouble(0.0);
        if (centerDist <= 0.0) {
            errorsOut.append(QStringLiteral("Mechanical center_distance_mm must be positive."));
        }
        return errorsOut.isEmpty();
    }

    QJsonArray computeDerivedDeltas(const AiProjectTwin &oldTwin, const AiProjectTwin &newTwin) const override
    {
        QJsonArray deltas;
        const double oldRatio = oldTwin.parameters.value(QStringLiteral("gear_ratio")).value.toDouble(0.0);
        const double newRatio = newTwin.parameters.value(QStringLiteral("gear_ratio")).value.toDouble(0.0);
        const double oldInputRpm = 1500.0;
        if (oldRatio > 0.0 && newRatio > 0.0 && std::abs(oldRatio - newRatio) > 1e-6) {
            deltas.append(QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("output_rpm")},
                {QStringLiteral("id"), QStringLiteral("mech:output_shaft")},
                {QStringLiteral("from"), std::round((oldInputRpm / oldRatio) * 100.0) / 100.0},
                {QStringLiteral("to"), std::round((oldInputRpm / newRatio) * 100.0) / 100.0},
                {QStringLiteral("unit"), QStringLiteral("rpm")}
            });
        }
        return deltas;
    }

    QString formatDomainDigest(const AiProjectTwin &twin) const override
    {
        const double cd = twin.domainData.value(QStringLiteral("center_distance_mm")).toDouble(0.0);
        const double sump = twin.domainData.value(QStringLiteral("lubrication_sump_l")).toDouble(0.0);
        return QStringLiteral("- Механика: межосевое=%1 мм, объём смазки=%2 л")
            .arg(cd, 0, 'f', 1)
            .arg(sump, 0, 'f', 1);
    }
};

} // namespace

void tst_AiTwin::testAecBuildingExampleLoadValidateAndResolve()
{
    const QString exPath = findPilotTwinExamplePath();
    QVERIFY2(!exPath.isEmpty(), "Missing examples/house_2f_pilot/00_Brief/project_twin.example.json");

    AiProjectTwin twin;
    QString err;
    QVERIFY2(AiProjectTwin::loadFromFile(exPath, twin, &err), qPrintable(err));
    QCOMPARE(twin.schemaVersion, 1);
    QCOMPARE(twin.domain, QStringLiteral("aec_building_v1"));
    QCOMPARE(twin.project.code, QStringLiteral("2026-ИЖС-01"));
    QCOMPARE(twin.project.standardsProfile, QStringLiteral("RU_GOST"));
    QVERIFY(std::abs(twin.project.metrics.value(QStringLiteral("total_area_m2")).toDouble() - 152.3) < 1e-6);
    QCOMPARE(twin.datums.x.size(), 4);
    QCOMPARE(twin.datums.y.size(), 3);
    QCOMPARE(twin.datums.z.size(), 4);
    QCOMPARE(twin.artifacts.size(), 8);
    QVERIFY(!twin.constraints.isEmpty());

    AiAecBuildingModel aec;
    QVERIFY2(AiAecBuildingModel::fromTwin(twin, aec, &err), qPrintable(err));
    QCOMPARE(aec.wallTypes.size(), 3);
    QCOMPARE(aec.walls.size(), 16);
    QCOMPARE(aec.openings.size(), 16);
    QCOMPARE(aec.shafts.size(), 2);
    QCOMPARE(aec.rooms.size(), 12);

    const AiTwinValidationReport report = twin.validate();
    QString errDump;
    if (!report.errors.isEmpty()) {
        errDump = QString::fromUtf8(QJsonDocument(report.toJson()).toJson(QJsonDocument::Compact));
    }
    QVERIFY2(report.ok && report.domainPackLoaded && report.errors.isEmpty(), qPrintable(errDump));

    // Coordinate resolver checks via universal datums + AEC domain model
    const AiAecWall *tamburWall = aec.findWall(QStringLiteral("W1_TAMBUR"));
    QVERIFY(tamburWall != nullptr);
    AiAecPoint2dMm pt;
    QVERIFY(AiAecBuildingModel::resolveAnchor(twin.datums, tamburWall->from, pt, &err));
    QVERIFY(std::abs(pt.xMm - 4200.0) < 1e-6);
    QVERIFY(std::abs(pt.yMm - 2160.0) < 1e-6);

    const AiAecWall *southWall = aec.findWall(QStringLiteral("W1_SOUTH"));
    QVERIFY(southWall != nullptr);
    AiAecResolvedWall rw;
    QVERIFY(aec.resolveWall(twin.datums, *southWall, rw, &err));
    QVERIFY(std::abs(rw.lengthMm - 10200.0) < 1e-6);
    QVERIFY(std::abs(rw.thicknessMm - 400.0) < 1e-6);
    QVERIFY(rw.loadBearing);

    const AiAecShaft *stair = aec.findShaft(QStringLiteral("SHAFT_STAIR"));
    QVERIFY(stair != nullptr);
    AiAecRectMm stairRect;
    QVERIFY(aec.resolveShaftBounds(twin.datums, *stair, stairRect, &err));
    QVERIFY(std::abs(stairRect.minX - 4325.0) < 1e-6);
    QVERIFY(std::abs(stairRect.minY - 4325.0) < 1e-6);
    QVERIFY(std::abs(stairRect.maxX - 7075.0) < 1e-6);
    QVERIFY(std::abs(stairRect.maxY - 8800.0) < 1e-6);

    // JSON round-trip preserves canonical model SHA-256; artifact hash stamps do not mutate model SHA-256
    const QString sha1 = twin.computeModelSha256();
    AiProjectTwin roundTrip;
    QVERIFY2(AiProjectTwin::fromJson(twin.toJson(true), roundTrip, &err), qPrintable(err));
    QCOMPARE(roundTrip.computeModelSha256(), sha1);

    roundTrip.artifacts[0].sourceIrSha256 = sha1;
    roundTrip.artifacts[0].fileSha256 = QStringLiteral("abcdef");
    QCOMPARE(roundTrip.computeModelSha256(), sha1);

    // Error handling on invalid inputs
    AiProjectTwin badTwin;
    QVERIFY(!AiProjectTwin::loadFromFile(QStringLiteral("/nonexistent/missing_twin_123.json"), badTwin, &err));
    QVERIFY(!err.isEmpty());

    QJsonObject badVerObj = twin.toJson(true);
    badVerObj.insert(QStringLiteral("schema_version"), 99);
    QVERIFY(!AiProjectTwin::fromJson(badVerObj, badTwin, &err));
    QVERIFY(!err.isEmpty());
}

void tst_AiTwin::testAecBuildingValidatorDefects()
{
    const QString exPath = findPilotTwinExamplePath();
    QVERIFY(!exPath.isEmpty());
    AiProjectTwin baseTwin;
    QString err;
    QVERIFY2(AiProjectTwin::loadFromFile(exPath, baseTwin, &err), qPrintable(err));
    AiAecBuildingModel baseAec;
    QVERIFY2(AiAecBuildingModel::fromTwin(baseTwin, baseAec, &err), qPrintable(err));

    // Universal Rule 1: duplicate case-insensitive ID in datums
    {
        AiProjectTwin t = baseTwin;
        t.datums.x[1].id = t.datums.x[0].id.toLower();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 1, QStringLiteral("duplicate_id")));
    }

    // Universal Rule 2a: non-monotonic X datums
    {
        AiProjectTwin t = baseTwin;
        t.datums.x[2].coordMm = 4200.0; // equal to axis "2"
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 2, QStringLiteral("non_monotonic_datums")));
    }

    // Universal Rule 2b: non-monotonic Y datums
    {
        AiProjectTwin t = baseTwin;
        t.datums.y[2].coordMm = 4000.0; // < axis "Б" (4200)
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 2, QStringLiteral("non_monotonic_datums")));
    }

    // AEC Rule 5a: duplicate case-insensitive ID in walls
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        m.walls[1].id = QStringLiteral("w1_south");
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 5, QStringLiteral("duplicate_id")));
    }

    // AEC Rule 5b: storey step < 2000 mm
    {
        AiProjectTwin t = baseTwin;
        t.datums.z[2].coordMm = 1800.0; // L1=0 -> L2=1800 (<2000)
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 5, QStringLiteral("level_step_too_small")));
    }

    // AEC Rule 5c: dangling host_wall_id reference
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        m.openings[0].hostWallId = QStringLiteral("W_DOES_NOT_EXIST");
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 5, QStringLiteral("invalid_host_wall_ref")));
    }

    // AEC Rule 6a: window extending outside host wall length
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        for (AiAecOpening &o : m.openings) {
            if (o.id == QLatin1String("WIN_1_S1")) {
                o.offsetMm = 9000.0; // 9000 + 1800 = 10800 > 10200
                break;
            }
        }
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 6, QStringLiteral("opening_out_of_wall_bounds")));
    }

    // AEC Rule 6b: two overlapping openings on the same wall
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        for (AiAecOpening &o : m.openings) {
            if (o.id == QLatin1String("WIN_1_S2")) {
                o.offsetMm = 2500.0; // overlaps WIN_1_S1 [1200..3000]
                break;
            }
        }
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 6, QStringLiteral("opening_overlap")));
    }

    // AEC Rule 6c: pier between adjacent openings < 100 mm
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        for (AiAecOpening &o : m.openings) {
            if (o.id == QLatin1String("WIN_1_S2")) {
                o.offsetMm = 3050.0; // 50 mm pier after WIN_1_S1 [1200..3000]
                break;
            }
        }
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 6, QStringLiteral("opening_pier_too_narrow")));
    }

    // AEC Rule 7a: load-bearing wall cutting stair shaft on L2
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        AiAecWall badWall;
        badWall.id = QStringLiteral("W2_BAD_STAIR_CUT");
        badWall.level = QStringLiteral("L2");
        badWall.type = QStringLiteral("WT_INT_250");
        badWall.from = AiAecAxisAnchor{QStringLiteral("2"), QStringLiteral("Б"), 0.0, 2000.0, false, true};
        badWall.to = AiAecAxisAnchor{QStringLiteral("3"), QStringLiteral("Б"), 0.0, 2000.0, false, true};
        m.walls.append(badWall);
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 7, QStringLiteral("shaft_cut_by_load_bearing_wall")));
    }

    // AEC Rule 7b: wet_mep shaft placed outside wet zone
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        for (AiAecShaft &s : m.shafts) {
            if (s.id == QLatin1String("SHAFT_WET_1")) {
                s.anchor.dxMm = -2000.0; // falls into dry hall R102 / R201
                break;
            }
        }
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 7, QStringLiteral("wet_shaft_outside_wet_zone")));
    }

    // AEC Rule 8a: total area mismatch > 5%
    {
        AiProjectTwin t = baseTwin;
        t.project.metrics.insert(QStringLiteral("total_area_m2"), 220.0);
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 8, QStringLiteral("project_total_area_mismatch")));
    }

    // AEC Rule 8b: breaker exceeds cable ampacity
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        m.mep.electricalPanels[0].groups[0].breaker = QStringLiteral("C32"); // 3x1.5 cable allows 19A
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 8, QStringLiteral("group_breaker_exceeds_cable_ampacity")));
    }

    // AEC Rule 8c: boiler underpowered
    {
        AiProjectTwin t = baseTwin;
        AiAecBuildingModel m = baseAec;
        m.mep.heating.boilerKw = 10.0; // < designHeatLossKw 14.5
        t.domainData = m.toDomainDataJson();
        const AiTwinValidationReport rep = t.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 8, QStringLiteral("boiler_underpowered")));
    }
}

void tst_AiTwin::testAecBuildingDiffAxisBShiftAndSync()
{
    const QString exPath = findPilotTwinExamplePath();
    QVERIFY(!exPath.isEmpty());
    AiProjectTwin oldTwin;
    QString err;
    QVERIFY2(AiProjectTwin::loadFromFile(exPath, oldTwin, &err), qPrintable(err));

    // Identical diff
    const AiTwinDiffReport noDiff = AiProjectTwinSync::diffProjectTwin(oldTwin, oldTwin);
    QVERIFY(noDiff.ok);
    QCOMPARE(noDiff.domain, QStringLiteral("aec_building_v1"));
    QVERIFY(!noDiff.hasChanges);
    QCOMPARE(noDiff.oldIrSha256, noDiff.newIrSha256);
    QVERIFY(noDiff.staleArtifacts.isEmpty());

    // Shift axis Б: 4200 -> 4600
    AiProjectTwin newTwin = oldTwin;
    bool shifted = false;
    for (AiDatumAxis &ax : newTwin.datums.y) {
        if (ax.id == QStringLiteral("Б")) {
            ax.coordMm = 4600.0;
            shifted = true;
            break;
        }
    }
    QVERIFY(shifted);

    const AiTwinDiffReport diff = AiProjectTwinSync::diffProjectTwin(oldTwin, newTwin);
    QVERIFY(diff.ok);
    QVERIFY(diff.hasChanges);
    QVERIFY(diff.oldIrSha256 != diff.newIrSha256);
    QCOMPARE(diff.datumsChanged.size(), 1);
    QCOMPARE(diff.datumsChanged.first().axis, QStringLiteral("y:Б"));
    QCOMPARE(diff.datumsChanged.first().fromMm, 4200.0);
    QCOMPARE(diff.datumsChanged.first().toMm, 4600.0);

    QVERIFY(diff.nodesModified.contains(QStringLiteral("wall:W1_AXIS_B")));
    QVERIFY(diff.nodesModified.contains(QStringLiteral("wall:W2_AXIS_B_WEST")));
    QVERIFY(diff.nodesModified.contains(QStringLiteral("wall:W2_AXIS_B_EAST")));
    QVERIFY(diff.nodesModified.contains(QStringLiteral("shaft:SHAFT_STAIR")));
    QVERIFY(diff.nodesModified.contains(QStringLiteral("shaft:SHAFT_WET_1")));
    QVERIFY(diff.constraintsChanged.contains(QStringLiteral("C_STAIR_ALIGN")));
    QVERIFY(diff.constraintsChanged.contains(QStringLiteral("C_MEP_WET")));

    // Topological stale propagation reaches every downstream artifact including album_pdf
    QCOMPARE(diff.staleArtifacts.size(), 8);
    QCOMPARE(diff.staleArtifacts.first(), QStringLiteral("01_AR/AR_01_Plan_1F.dwg"));
    QVERIFY(diff.staleArtifacts.contains(QStringLiteral("01_AR/AR_02_Plan_2F.dwg")));
    QVERIFY(diff.staleArtifacts.contains(QStringLiteral("03_MEP/EOM_01_Plan_and_Schematic.dwg")));
    QVERIFY(diff.staleArtifacts.contains(QStringLiteral("04_Docs/BOQ_House_2F.xlsx")));
    QVERIFY(diff.staleArtifacts.contains(QStringLiteral("04_Docs/PZ_House_2F.docx")));
    QCOMPARE(diff.staleArtifacts.last(), QStringLiteral("05_PDF/2026-IJS-01_Full_Album.pdf"));

    // Derived deltas for room area and panel electrical load
    AiProjectTwin areaPowerTwin = oldTwin;
    AiAecBuildingModel areaPowerModel;
    QVERIFY2(AiAecBuildingModel::fromTwin(areaPowerTwin, areaPowerModel, &err), qPrintable(err));
    for (AiAecRoom &r : areaPowerModel.rooms) {
        if (r.id == QLatin1String("R103")) {
            r.areaM2 = 35.1;
            break;
        }
    }
    areaPowerModel.mep.electricalPanels[0].groups[0].powerKw = 2.4;
    areaPowerTwin.domainData = areaPowerModel.toDomainDataJson();

    const AiTwinDiffReport deltaDiff = AiProjectTwinSync::diffProjectTwin(oldTwin, areaPowerTwin);
    QVERIFY(deltaDiff.ok);
    bool hasRoomDelta = false;
    bool hasPowerDelta = false;
    for (const QJsonValue &v : deltaDiff.derivedDeltas) {
        const QJsonObject d = v.toObject();
        const QString kind = d.value(QStringLiteral("kind")).toString();
        const QString id = d.value(QStringLiteral("id")).toString();
        const double fromV = d.value(QStringLiteral("from")).toDouble();
        const double toV = d.value(QStringLiteral("to")).toDouble();
        if (kind == QLatin1String("room_area") && id == QLatin1String("room:R103")) {
            hasRoomDelta = (std::abs(fromV - 32.6) < 1e-3 && std::abs(toV - 35.1) < 1e-3);
        }
        if (kind == QLatin1String("total_electrical_power")) {
            hasPowerDelta = (std::abs(fromV - 22.0) < 1e-3 && std::abs(toV - 23.2) < 1e-3);
        }
    }
    QVERIFY(hasRoomDelta);
    QVERIFY(hasPowerDelta);

    // Full artifact sync cycle on disk + cascade plan
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString projRoot = tmp.path();
    const QString twinPath = QDir(projRoot).filePath(QStringLiteral("00_Brief/project_twin.json"));
    AiProjectTwin diskTwin = oldTwin;

    for (const AiTwinArtifact &a : diskTwin.artifacts) {
        const QString p = QDir(projRoot).filePath(a.path);
        QVERIFY(writeTextFile(p, QByteArray("synthetic_v1_") + a.logicalId.toUtf8()));
        QVERIFY2(AiProjectTwinSync::stampArtifactSynced(diskTwin, a.logicalId, projRoot, &err), qPrintable(err));
    }
    QVERIFY2(diskTwin.saveToFile(twinPath, &err), qPrintable(err));

    const AiProjectSyncReport syncOk = AiProjectTwinSync::checkProjectSyncFromFile(twinPath);
    QVERIFY2(syncOk.ok, qPrintable(syncOk.error));
    QVERIFY(syncOk.inSync);
    QCOMPARE(syncOk.totalArtifacts, 8);
    QCOMPARE(syncOk.upToDateCount, 8);
    QCOMPARE(syncOk.staleCount, 0);
    QCOMPARE(syncOk.missingCount, 0);

    // Modify ar_plan_1f on disk -> ar_plan_1f modified_externally, downstream stale_dependency, siblings up_to_date
    const QString plan1fPath = QDir(projRoot).filePath(QStringLiteral("01_AR/AR_01_Plan_1F.dwg"));
    QVERIFY(writeTextFile(plan1fPath, QByteArray("modified_ar_plan_1f_bytes")));

    const AiProjectSyncReport syncDiskEdit = AiProjectTwinSync::checkProjectSyncFromFile(twinPath);
    QVERIFY(syncDiskEdit.ok);
    QVERIFY(!syncDiskEdit.inSync);
    auto stateFor = [&](const QString &logicalId) -> QString {
        for (const AiArtifactSyncStatus &s : syncDiskEdit.artifacts) {
            if (s.logicalId == logicalId) return s.state;
        }
        return {};
    };
    QCOMPARE(stateFor(QStringLiteral("ar_plan_1f")), QStringLiteral("modified_externally"));
    QCOMPARE(stateFor(QStringLiteral("ar_plan_2f")), QStringLiteral("stale_dependency"));
    QCOMPARE(stateFor(QStringLiteral("mep_eom")), QStringLiteral("stale_dependency"));
    QCOMPARE(stateFor(QStringLiteral("boq_xlsx")), QStringLiteral("stale_dependency"));
    QCOMPARE(stateFor(QStringLiteral("pz_docx")), QStringLiteral("stale_dependency"));
    QCOMPARE(stateFor(QStringLiteral("album_pdf")), QStringLiteral("stale_dependency"));
    QCOMPARE(stateFor(QStringLiteral("ar_sec_fac")), QStringLiteral("up_to_date"));
    QCOMPARE(stateFor(QStringLiteral("kr_main")), QStringLiteral("up_to_date"));

    // Restore file and shift axis Б in project_twin.json -> all 8 artifacts stale
    QVERIFY(writeTextFile(plan1fPath, QByteArray("synthetic_v1_ar_plan_1f")));
    for (AiDatumAxis &ax : diskTwin.datums.y) {
        if (ax.id == QStringLiteral("Б")) {
            ax.coordMm = 4600.0;
            break;
        }
    }
    QVERIFY2(diskTwin.saveToFile(twinPath, &err), qPrintable(err));

    const AiProjectSyncReport syncIrShifted = AiProjectTwinSync::checkProjectSyncFromFile(twinPath);
    QVERIFY(syncIrShifted.ok);
    QVERIFY(!syncIrShifted.inSync);
    QCOMPARE(syncIrShifted.staleCount, 8);
    QCOMPARE(syncIrShifted.staleArtifacts.size(), 8);

    const AiCascadePlan plan = AiProjectTwinSync::buildCascadePlan(diskTwin, syncIrShifted);
    QVERIFY(plan.ok);
    QVERIFY(plan.requiresUserApproval);
    QCOMPARE(plan.steps.size(), 8);
    QCOMPARE(plan.steps.first().logicalId, QStringLiteral("ar_plan_1f"));
    QVERIFY(plan.steps.first().preservesUserLayers);
    QCOMPARE(plan.steps.last().logicalId, QStringLiteral("album_pdf"));

    QVERIFY(AiProjectTwinSync::isIrManagedLayer(QStringLiteral("IR_Стены_Наруж")));
    QVERIFY(AiProjectTwinSync::isIrManagedLayer(QStringLiteral("ir_axes")));
    QVERIFY(!AiProjectTwinSync::isIrManagedLayer(QStringLiteral("USER_Заметки")));
}

void tst_AiTwin::testUniversalNonAecMechanicalTwin()
{
    const AiProjectTwin baseMech = buildMechanicalGearboxTwin();

    // Verify Layer 1 core operates independently with ZERO AEC fields and no pack registered
    AiTwinDomainRegistry::instance().unregisterPack(QStringLiteral("mech_assembly_v1"));
    const AiTwinValidationReport noPackReport = baseMech.validate();
    QVERIFY2(noPackReport.ok && noPackReport.errors.isEmpty(), "Expected universal mech_assembly_v1 twin to pass core rules");
    QCOMPARE(noPackReport.domain, QStringLiteral("mech_assembly_v1"));
    QVERIFY(!noPackReport.domainPackLoaded);

    // Universal datum XY resolver works without AEC walls/rooms
    double resolvedX = 0.0;
    double resolvedY = 0.0;
    QString err;
    QVERIFY(baseMech.datums.resolveXY(QStringLiteral("D_MID"), QStringLiteral("Y_MNT"), 15.0, -20.0, resolvedX, resolvedY, &err));
    QVERIFY(std::abs(resolvedX - 135.0) < 1e-6);
    QVERIFY(std::abs(resolvedY - 160.0) < 1e-6);

    // Inspect summary & JSON roundtrip work without AEC pack
    const QJsonObject summary = baseMech.buildInspectSummary(true);
    QCOMPARE(summary.value(QStringLiteral("domain")).toString(), QStringLiteral("mech_assembly_v1"));
    const QJsonObject summaryCounts = summary.value(QStringLiteral("counts")).toObject();
    QCOMPARE(summaryCounts.value(QStringLiteral("nodes")).toInt(), 4);
    QCOMPARE(summaryCounts.value(QStringLiteral("constraints")).toInt(), 2);

    AiProjectTwin roundTrip;
    QVERIFY2(AiProjectTwin::fromJson(baseMech.toJson(true), roundTrip, &err), qPrintable(err));
    QCOMPARE(roundTrip.computeModelSha256(), baseMech.computeModelSha256());

    // Universal Rules 1..4 defect checks on mech_assembly_v1
    {
        AiProjectTwin bad = baseMech;
        bad.nodes[2].id = QStringLiteral("sh_input");
        const AiTwinValidationReport rep = bad.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 1, QStringLiteral("duplicate_id")));
    }
    {
        AiProjectTwin bad = baseMech;
        bad.datums.z[2].coordMm = 110.0; // equal to Z_AXIS
        const AiTwinValidationReport rep = bad.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 2, QStringLiteral("non_monotonic_datums")));
    }
    {
        AiProjectTwin bad = baseMech;
        bad.nodes[1].parentId = QStringLiteral("SH_INPUT"); // self-parent
        bad.nodes[3].hostId = QStringLiteral("UNKNOWN_HOST");
        bad.nodes[2].datumRef = QStringLiteral("z:MISSING_Z");
        bad.constraints[0].targetId = QStringLiteral("MISSING_TARGET");
        const AiTwinValidationReport rep = bad.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 3, QStringLiteral("invalid_node_parent_ref")));
        QVERIFY(hasIssueCode(rep, 3, QStringLiteral("invalid_node_host_ref")));
        QVERIFY(hasIssueCode(rep, 3, QStringLiteral("invalid_datum_ref")));
        QVERIFY(hasIssueCode(rep, 3, QStringLiteral("invalid_constraint_ref")));
    }
    {
        AiProjectTwin bad = baseMech;
        bad.nodes[1].parentId = QStringLiteral("GR_PINION"); // SH_INPUT -> GR_PINION -> SH_INPUT
        const AiTwinValidationReport rep = bad.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 3, QStringLiteral("cyclic_node_parent")));
    }
    {
        AiProjectTwin bad = baseMech;
        bad.artifacts[0].dependsOn = QStringList{QStringLiteral("ASSY_DRW_DWG")}; // PART_HSG_STEP <-> ASSY_DRW_DWG cycle
        const AiTwinValidationReport rep = bad.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 4, QStringLiteral("cyclic_artifact_dependency")));
    }
    {
        AiProjectTwin bad = baseMech;
        bad.artifacts[0].dependsOn = QStringList{QStringLiteral("NONEXISTENT_DEP")};
        const AiTwinValidationReport rep = bad.validate();
        QVERIFY(!rep.ok);
        QVERIFY(hasIssueCode(rep, 4, QStringLiteral("invalid_artifact_dependency")));
    }

    // Surgical semantic diff on parameter edit: affects Calc -> Gearbox_GA -> PDF, NOT Housing STEP or Oil DOCX
    {
        AiProjectTwin tunedRatio = baseMech;
        tunedRatio.parameters[QStringLiteral("gear_ratio")].value = 4.5;
        const AiTwinDiffReport diff = AiProjectTwinSync::diffProjectTwin(baseMech, tunedRatio);
        QVERIFY(diff.ok);
        QVERIFY(diff.hasChanges);
        QCOMPARE(diff.parametersChanged.size(), 1);
        QCOMPARE(diff.parametersChanged.first().name, QStringLiteral("gear_ratio"));
        QCOMPARE(diff.parametersChanged.first().changeKind, QStringLiteral("modified"));
        QCOMPARE(diff.parametersChanged.first().fromValue.toDouble(), 4.0);
        QCOMPARE(diff.parametersChanged.first().toValue.toDouble(), 4.5);
        QVERIFY(diff.datumsChanged.isEmpty());

        QVERIFY(diff.staleArtifacts.contains(QStringLiteral("Calc/Gear_Calc.xlsx")));
        QVERIFY(diff.staleArtifacts.contains(QStringLiteral("2D/Gearbox_GA.dwg")));
        QVERIFY(diff.staleArtifacts.contains(QStringLiteral("Release/Gearbox_Pack.pdf")));
        QVERIFY(!diff.staleArtifacts.contains(QStringLiteral("3D/Housing.step")));
        QVERIFY(!diff.staleArtifacts.contains(QStringLiteral("Docs/Lubrication.docx")));
    }

    // Datum z shift: affects Z_AXIS-anchored nodes, C_MESH/C_ALIGN constraints, STEP -> DWG -> PDF, NOT XLSX or DOCX
    {
        AiProjectTwin raisedAxis = baseMech;
        raisedAxis.datums.z[1].coordMm = 130.0; // Z_AXIS 110 -> 130
        const AiTwinDiffReport diff = AiProjectTwinSync::diffProjectTwin(baseMech, raisedAxis);
        QVERIFY(diff.ok);
        QVERIFY(diff.hasChanges);
        QCOMPARE(diff.datumsChanged.size(), 1);
        QCOMPARE(diff.datumsChanged.first().axis, QStringLiteral("z:Z_AXIS"));
        QVERIFY(diff.nodesModified.contains(QStringLiteral("shaft_part:SH_INPUT")));
        QVERIFY(diff.nodesModified.contains(QStringLiteral("gear:GR_PINION")));
        QVERIFY(diff.nodesModified.contains(QStringLiteral("bearing:BRG_01")));
        QVERIFY(diff.constraintsChanged.contains(QStringLiteral("C_MESH")));
        QVERIFY(diff.constraintsChanged.contains(QStringLiteral("C_ALIGN")));

        QVERIFY(diff.staleArtifacts.contains(QStringLiteral("3D/Housing.step")));
        QVERIFY(diff.staleArtifacts.contains(QStringLiteral("2D/Gearbox_GA.dwg")));
        QVERIFY(diff.staleArtifacts.contains(QStringLiteral("Release/Gearbox_Pack.pdf")));
        QVERIFY(!diff.staleArtifacts.contains(QStringLiteral("Calc/Gear_Calc.xlsx")));
        QVERIFY(!diff.staleArtifacts.contains(QStringLiteral("Docs/Lubrication.docx")));
    }

    // Register pluggable custom IAiTwinDomainPack for mech_assembly_v1 and verify delegation + RAII cleanup
    struct ScopedDomainPackGuard
    {
        QString id;
        explicit ScopedDomainPackGuard(const std::shared_ptr<IAiTwinDomainPack> &pack)
            : id(pack ? pack->domainId() : QString())
        {
            if (pack) {
                AiTwinDomainRegistry::instance().registerPack(pack);
            }
        }
        ~ScopedDomainPackGuard()
        {
            if (!id.isEmpty()) {
                AiTwinDomainRegistry::instance().unregisterPack(id);
            }
        }
    };

    const ScopedDomainPackGuard mechPackGuard(std::make_shared<TestMechAssemblyPack>());
    const AiTwinValidationReport withPackOk = baseMech.validate();
    QVERIFY(withPackOk.ok);
    QVERIFY(withPackOk.domainPackLoaded);

    AiProjectTwin badRatio = baseMech;
    badRatio.parameters[QStringLiteral("gear_ratio")].value = 0.5;
    const AiTwinValidationReport withPackBad = badRatio.validate();
    QVERIFY(!withPackBad.ok);
    QVERIFY(withPackBad.domainPackLoaded);
    QVERIFY(!withPackBad.errors.isEmpty());

    AiProjectTwin higherRatio = baseMech;
    higherRatio.parameters[QStringLiteral("gear_ratio")].value = 5.0;
    const AiTwinDiffReport packDiff = AiProjectTwinSync::diffProjectTwin(baseMech, higherRatio);
    QCOMPARE(packDiff.derivedDeltas.size(), 1);
    QCOMPARE(packDiff.derivedDeltas.at(0).toObject().value(QStringLiteral("kind")).toString(),
             QStringLiteral("output_rpm"));
    QVERIFY(std::abs(packDiff.derivedDeltas.at(0).toObject().value(QStringLiteral("from")).toDouble() - 375.0) < 1e-6);
    QVERIFY(std::abs(packDiff.derivedDeltas.at(0).toObject().value(QStringLiteral("to")).toDouble() - 300.0) < 1e-6);

    // Cascade plan actions handle step / xlsx / docx / dwg / pdf
    const AiProjectSyncReport mechSync = AiProjectTwinSync::checkProjectSync(baseMech, QStringLiteral("/nonexistent/mech_root"));
    const AiCascadePlan mechPlan = AiProjectTwinSync::buildCascadePlan(baseMech, mechSync);
    QCOMPARE(mechPlan.steps.size(), 5);
    QCOMPARE(mechPlan.steps.first().action, QStringLiteral("regenerate_step"));

    const AiProjectDigest mechDigest = AiProjectTwinSync::generateProjectDigest(baseMech, &mechSync, 1800);
    QCOMPARE(mechDigest.domain, QStringLiteral("mech_assembly_v1"));
    QVERIFY(mechDigest.markdown.contains(QStringLiteral("GBX-400")));
    QVERIFY(mechDigest.markdown.contains(QStringLiteral("112.5")));
}

void tst_AiTwin::testSheetOverridesAndCompactDigestBothDomains()
{
    const QString exPath = findPilotTwinExamplePath();
    QVERIFY(!exPath.isEmpty());
    AiProjectTwin aecTwin;
    QString err;
    QVERIFY2(AiProjectTwin::loadFromFile(exPath, aecTwin, &err), qPrintable(err));

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString ovPath = QDir(tmp.path()).filePath(QStringLiteral("00_Brief/sheet_overrides.json"));

    AiSheetOverrides ov;
    ov.projectCode = aecTwin.project.code;
    ov.upsertOverride(AiSheetAnnotationOverride{
        QStringLiteral("dim:axis:1-2"), QStringLiteral("AR-1"), 0.0, 250.0, false, QString(), false, QStringLiteral("Сдвиг размерной цепи")
    });
    ov.upsertOverride(AiSheetAnnotationOverride{
        QStringLiteral("tag:room:103"), QStringLiteral("AR-1"), -150.0, 100.0, true, QStringLiteral("Гостиная 32.6"), false, QString()
    });
    ov.upsertOverride(AiSheetAnnotationOverride{
        QStringLiteral("callout:stair:SHAFT_STAIR"), QStringLiteral("AR-1"), 0.0, 0.0, false, QString(), true, QString()
    });
    ov.upsertOverride(AiSheetAnnotationOverride{
        QStringLiteral("tag:room:R999"), QStringLiteral("AR-1"), 10.0, 20.0, false, QString(), false, QString()
    });

    ov.upsertOverride(AiSheetAnnotationOverride{
        QStringLiteral("dim:axis:1-2"), QStringLiteral("AR-1"), 0.0, 320.0, false, QString(), false, QStringLiteral("Обновлённый сдвиг")
    });
    QCOMPARE(ov.overrides.size(), 4);

    QVERIFY2(ov.saveToFile(ovPath, &err), qPrintable(err));

    AiSheetOverrides loaded;
    QVERIFY2(AiSheetOverrides::loadFromFile(ovPath, loaded, &err), qPrintable(err));
    QCOMPARE(loaded.overrides.size(), 4);
    const AiSheetAnnotationOverride *dimOv = loaded.findOverride(QStringLiteral("dim:axis:1-2"), QStringLiteral("AR-1"));
    QVERIFY(dimOv != nullptr);
    QCOMPARE(dimOv->offsetDyMm, 320.0);

    const AiSheetAnnotationOverride *roomOv = loaded.findOverride(QStringLiteral("tag:room:103"), QStringLiteral("AR-1"));
    QVERIFY(roomOv != nullptr);
    QCOMPARE(roomOv->labelOverride, QStringLiteral("Гостиная 32.6"));

    const QStringList orphanedAec = loaded.findOrphanedSemanticIds(aecTwin);
    QCOMPARE(orphanedAec, QStringList{QStringLiteral("tag:room:R999")});

    // Compact digest generation for AEC
    const AiProjectSyncReport syncRep = AiProjectTwinSync::checkProjectSync(aecTwin, tmp.path(), &loaded);
    const AiProjectDigest digest = AiProjectTwinSync::generateProjectDigest(aecTwin, &syncRep, 1800);
    QVERIFY(!digest.truncated);
    QVERIFY(digest.estimatedTokens > 50);
    QVERIFY(digest.estimatedTokens <= 1800);
    QVERIFY(digest.markdown.contains(QStringLiteral("2026-ИЖС-01")));
    QVERIFY(digest.markdown.contains(QStringLiteral("4200")));
    QVERIFY(digest.markdown.contains(QStringLiteral("SHAFT_STAIR")));
    QVERIFY(digest.markdown.contains(QStringLiteral("152.3")));

    const AiProjectDigest tightDigest = AiProjectTwinSync::generateProjectDigest(aecTwin, &syncRep, 180);
    QVERIFY(tightDigest.truncated);
    QVERIFY(tightDigest.estimatedTokens <= 180);
    QVERIFY(!tightDigest.markdown.isEmpty());

    // Sheet overrides + compact digest for universal non-AEC twin
    const AiProjectTwin mechTwin = buildMechanicalGearboxTwin();
    AiSheetOverrides mechOv;
    mechOv.projectCode = mechTwin.project.code;
    mechOv.upsertOverride(AiSheetAnnotationOverride{
        QStringLiteral("dim:datum:D_IN-D_OUT"), QStringLiteral("GA-1"), 0.0, 20.0, false, QString(), false, QString()
    });
    mechOv.upsertOverride(AiSheetAnnotationOverride{
        QStringLiteral("tag:node:HSG_BASE"), QStringLiteral("GA-1"), 10.0, 10.0, false, QString(), false, QString()
    });
    mechOv.upsertOverride(AiSheetAnnotationOverride{
        QStringLiteral("callout:part:GHOST_PART"), QStringLiteral("GA-1"), 0.0, 0.0, false, QString(), false, QString()
    });
    const QStringList orphanedMech = mechOv.findOrphanedSemanticIds(mechTwin);
    QCOMPARE(orphanedMech, QStringList{QStringLiteral("callout:part:GHOST_PART")});

    const AiProjectDigest mechTight = AiProjectTwinSync::generateProjectDigest(mechTwin, nullptr, 140);
    QVERIFY(mechTight.estimatedTokens <= 140);
    QVERIFY(!mechTight.markdown.isEmpty());
}

void tst_AiTwin::testAgentServiceTwinToolsEndToEnd()
{
    const QString exPath = findPilotTwinExamplePath();
    QVERIFY(!exPath.isEmpty());

    const QJsonArray defs = AiAgentService::coreToolDefinitions();
    QStringList foundTools;
    for (const QJsonValue &v : defs) {
        const QJsonObject obj = v.toObject();
        const QString name = obj.value(QStringLiteral("name")).toString();
        if (name == QLatin1String("inspect_project_twin") ||
            name == QLatin1String("validate_project_twin") ||
            name == QLatin1String("diff_project_twin") ||
            name == QLatin1String("check_project_sync")) {
            foundTools.append(name);
            QCOMPARE(obj.value(QStringLiteral("readOnly")).toBool(false), true);
            QCOMPARE(obj.value(QStringLiteral("category")).toString(), QStringLiteral("bim"));
            QVERIFY(AiToolAccessPolicy::hasCoreDescriptor(name));
        }
    }
    QCOMPARE(foundTools.size(), 4);

    const QSet<QString> detectedGroups = AiAgentService::detectToolGroupsForContext(
        QStringLiteral("Проверь mech_assembly project_twin на синхронизацию"), {});
    QVERIFY(detectedGroups.contains(QStringLiteral("bim")));

    AiAgentService svc;
    QVERIFY(svc.isReadOnlyTool(QStringLiteral("inspect_project_twin")));
    QVERIFY(svc.isReadOnlyTool(QStringLiteral("validate_project_twin")));
    QVERIFY(svc.isReadOnlyTool(QStringLiteral("diff_project_twin")));
    QVERIFY(svc.isReadOnlyTool(QStringLiteral("check_project_sync")));

    const AiToolExecutionContext roCtx = AiToolExecutionContext::makeReadOnly();
    const AiToolExecutionContext pilotCtx = AiToolExecutionContext::makeLocalPilot();

    QString err;
    const QJsonObject inspResp = svc.executeTool(
        QStringLiteral("inspect_project_twin"),
        QJsonObject{{QStringLiteral("file_path"), exPath}},
        roCtx);
    QVERIFY2(AiTestFixtures::validateToolEnvelope(inspResp, true, &err), qPrintable(err));
    const QJsonObject inspRes = inspResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(inspRes.value(QStringLiteral("domain")).toString(), QStringLiteral("aec_building_v1"));
    QVERIFY(!inspRes.value(QStringLiteral("ir_sha256")).toString().isEmpty());
    QVERIFY(inspRes.value(QStringLiteral("digest")).toObject().value(QStringLiteral("estimated_tokens")).toInt() > 50);

    const QJsonObject valResp = svc.executeTool(
        QStringLiteral("validate_project_twin"),
        QJsonObject{{QStringLiteral("file_path"), exPath}},
        pilotCtx);
    QVERIFY2(AiTestFixtures::validateToolEnvelope(valResp, true, &err), qPrintable(err));
    const QJsonObject valRes = valResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(valRes.value(QStringLiteral("ok")).toBool(), true);
    QCOMPARE(valRes.value(QStringLiteral("domain_pack_loaded")).toBool(), true);
    QCOMPARE(valRes.value(QStringLiteral("error_count")).toInt(-1), 0);

    // Temp workspace for AEC diff_project_twin and check_project_sync
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    AiProjectTwin oldTwin;
    QVERIFY2(AiProjectTwin::loadFromFile(exPath, oldTwin, &err), qPrintable(err));
    AiProjectTwin newTwin = oldTwin;
    for (AiDatumAxis &ax : newTwin.datums.y) {
        if (ax.id == QStringLiteral("Б")) {
            ax.coordMm = 4600.0;
            break;
        }
    }
    const QString oldPath = QDir(tmp.path()).filePath(QStringLiteral("00_Brief/old_twin.json"));
    const QString newPath = QDir(tmp.path()).filePath(QStringLiteral("00_Brief/project_twin.json"));
    QVERIFY(oldTwin.saveToFile(oldPath, &err));
    QVERIFY(newTwin.saveToFile(newPath, &err));

    const QJsonObject diffResp = svc.executeTool(
        QStringLiteral("diff_project_twin"),
        QJsonObject{
            {QStringLiteral("file_path_old"), oldPath},
            {QStringLiteral("file_path_new"), newPath}
        },
        roCtx);
    QVERIFY2(AiTestFixtures::validateToolEnvelope(diffResp, true, &err), qPrintable(err));
    const QJsonObject diffRes = diffResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(diffRes.value(QStringLiteral("has_changes")).toBool(), true);
    QCOMPARE(diffRes.value(QStringLiteral("datums_changed")).toArray().size(), 1);
    QCOMPARE(diffRes.value(QStringLiteral("stale_artifacts")).toArray().size(), 8);

    const QJsonObject syncResp = svc.executeTool(
        QStringLiteral("check_project_sync"),
        QJsonObject{
            {QStringLiteral("folder_path"), tmp.path()},
            {QStringLiteral("include_cascade_plan"), true},
            {QStringLiteral("include_digest"), true}
        },
        roCtx);
    QVERIFY2(AiTestFixtures::validateToolEnvelope(syncResp, true, &err), qPrintable(err));
    const QJsonObject syncRes = syncResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(syncRes.value(QStringLiteral("in_sync")).toBool(), false);
    QCOMPARE(syncRes.value(QStringLiteral("missing_count")).toInt(), 8);
    QCOMPARE(syncRes.value(QStringLiteral("cascade_plan")).toObject().value(QStringLiteral("requires_user_approval")).toBool(), true);
    QVERIFY(!syncRes.value(QStringLiteral("digest")).toObject().value(QStringLiteral("markdown")).toString().isEmpty());

    // Inline + file-based end-to-end tool execution on non-AEC mech_assembly_v1
    const AiProjectTwin mechOld = buildMechanicalGearboxTwin();
    AiProjectTwin mechNew = mechOld;
    mechNew.parameters[QStringLiteral("gear_ratio")].value = 5.0;

    const QJsonObject mechValResp = svc.executeTool(
        QStringLiteral("validate_project_twin"),
        QJsonObject{{QStringLiteral("twin_json"), mechOld.toJson(true)}},
        roCtx);
    QVERIFY2(AiTestFixtures::validateToolEnvelope(mechValResp, true, &err), qPrintable(err));
    const QJsonObject mechValRes = mechValResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(mechValRes.value(QStringLiteral("ok")).toBool(), true);
    QCOMPARE(mechValRes.value(QStringLiteral("domain")).toString(), QStringLiteral("mech_assembly_v1"));
    QCOMPARE(mechValRes.value(QStringLiteral("error_count")).toInt(-1), 0);

    const QJsonObject mechDiffResp = svc.executeTool(
        QStringLiteral("diff_project_twin"),
        QJsonObject{
            {QStringLiteral("old_twin"), mechOld.toJson(true)},
            {QStringLiteral("new_twin"), mechNew.toJson(true)}
        },
        roCtx);
    QVERIFY2(AiTestFixtures::validateToolEnvelope(mechDiffResp, true, &err), qPrintable(err));
    const QJsonObject mechDiffRes = mechDiffResp.value(QStringLiteral("result")).toObject();
    QCOMPARE(mechDiffRes.value(QStringLiteral("domain")).toString(), QStringLiteral("mech_assembly_v1"));
    QCOMPARE(mechDiffRes.value(QStringLiteral("parameters_changed")).toArray().size(), 1);
    QCOMPARE(mechDiffRes.value(QStringLiteral("stale_artifacts")).toArray().size(), 3);

    // Error path when missing file
    const QJsonObject badResp = svc.executeTool(
        QStringLiteral("validate_project_twin"),
        QJsonObject{{QStringLiteral("file_path"), QDir(tmp.path()).filePath(QStringLiteral("missing.json"))}},
        roCtx);
    QVERIFY2(AiTestFixtures::validateToolEnvelope(badResp, false, &err), qPrintable(err));
}

QTEST_MAIN(tst_AiTwin)
#include "tst_AiTwin.moc"
