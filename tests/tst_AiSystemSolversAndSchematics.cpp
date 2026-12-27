#include <QtTest/QtTest>

#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "AiToolCancellation.h"
#include "engineering/AiCalcRegistry.h"
#include "engineering/AiSystemSolvers.h"
#include "intl/AiOrgTemplateExtractor.h"
#include "intl/AiStandardsPackManager.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <atomic>
#include <cmath>

class TestAiSystemSolversAndSchematics : public QObject
{
    Q_OBJECT

private slots:
    void testRegistryExposesSystemSolvers();
    void testFeaSimplySupportedBeamExactBenchmark();
    void testFeaTwoSpanContinuousBeamExactBenchmark();
    void testFeaPortalFrameEquilibriumAndDiagrams();
    void testFeaTrussAxialForces();
    void testFea3dSteppedShaftSpringAndThermal();
    void testFeaAutoSectionSelectionGostEnAisc();
    void testFeaRejectsMechanismZeroSectionAndCancel();
    void testToleranceIso286FitsGost25347();
    void testToleranceChainDirectAndInverse();
    void testHydraulicBranchedPipeNetworkBalancingAndPumpPoint();
    void testHydraulicLoopedNetworkHardyCross();
    void testVentilationDuctNetworkRoundAndRect();
    void testElectricalDistributionTreeFullHierarchyAndSchematicGraph();
    void testNetworkAndElectricalFailureCasesAndCancel();
    void testOrgTemplateExtractorAndAuditCycle();
    void testEndToEndElectricalCalcToDwgSchematicAndPreview();
    void testEndToEndFeaCalcToDwgDiagramsAndPreview();
    void testEndToEndPidSchematicToDwgAndOrgStandardAudit();
};

void TestAiSystemSolversAndSchematics::testRegistryExposesSystemSolvers()
{
    const QList<AiCalcProcedureMeta> procs = AiCalcRegistry::listProcedures();
    QStringList ids;
    for (const auto& p : procs) {
        ids.append(p.id);
    }
    QVERIFY2(ids.contains(QStringLiteral("frame_beam_2d_3d_fea")), qPrintable(ids.join(", ")));
    QVERIFY2(ids.contains(QStringLiteral("mechanical_tolerance_chain")), qPrintable(ids.join(", ")));
    QVERIFY2(ids.contains(QStringLiteral("hydraulic_duct_network_solver")), qPrintable(ids.join(", ")));
    QVERIFY2(ids.contains(QStringLiteral("electrical_distribution_tree")), qPrintable(ids.join(", ")));
}

void TestAiSystemSolversAndSchematics::testFeaSimplySupportedBeamExactBenchmark()
{
    // Simply supported beam L = 6 m, E = 210 GPa, I = 8356 cm4 (IPE 300), A = 53.8 cm2, W = 557 cm3
    // Uniform downward load q = -10 kN/m
    // Exact: Ra = Rb = 30 kN, Mmax = qL^2/8 = 45 kN*m, fmax = 5*q*L^4/(384*E*I) = 9.619 mm
    const QJsonObject inputs{
        {QStringLiteral("dimension"), QStringLiteral("2d")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("pinned")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("x"), 6.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("roller")}}
        }},
        {QStringLiteral("members"), QJsonArray{
            QJsonObject{
                {QStringLiteral("id"), QStringLiteral("M1")},
                {QStringLiteral("start"), QStringLiteral("N1")},
                {QStringLiteral("end"), QStringLiteral("N2")},
                {QStringLiteral("E_gpa"), 210.0},
                {QStringLiteral("A_cm2"), 53.8},
                {QStringLiteral("Iz_cm4"), 8356.0},
                {QStringLiteral("Wz_cm3"), 557.0},
                {QStringLiteral("Ry_mpa"), 240.0},
                {QStringLiteral("qy_kn_m"), -10.0}
            }
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    QCOMPARE(res.status, AiCalcStatus::Ok);

    // Check reactions
    const QJsonArray reactions = res.details.value(QStringLiteral("reactions")).toArray();
    QCOMPARE(reactions.size(), 2);
    QVERIFY(std::fabs(reactions.at(0).toObject().value(QStringLiteral("Ry_kn")).toDouble() - 30.0) < 0.05);
    QVERIFY(std::fabs(reactions.at(1).toObject().value(QStringLiteral("Ry_kn")).toDouble() - 30.0) < 0.05);

    // Check equilibrium self-check
    const QJsonObject eq = res.details.value(QStringLiteral("equilibrium_check")).toObject();
    QVERIFY(eq.value(QStringLiteral("balanced")).toBool());
    QVERIFY(eq.value(QStringLiteral("max_residual")).toDouble() < 1e-4);

    // Check Mmax = 45.0 kN*m and Qmax = 30.0 kN
    QVERIFY2(std::fabs(res.outputs.value(QStringLiteral("M_max_knm")) - 45.0) < 0.1,
             qPrintable(QString::number(res.outputs.value(QStringLiteral("M_max_knm")))));
    QVERIFY2(std::fabs(res.outputs.value(QStringLiteral("Q_max_kn")) - 30.0) < 0.1,
             qPrintable(QString::number(res.outputs.value(QStringLiteral("Q_max_kn")))));

    // Exact midspan deflection: 5 * 10e3 * 6^4 / (384 * 210e9 * 8356e-8) = 0.0096191 m = 9.619 mm
    const double exactDeflMm = 5.0 * 10000.0 * std::pow(6.0, 4) / (384.0 * 210e9 * 8356e-8) * 1000.0;
    const double gotDeflMm = res.outputs.value(QStringLiteral("max_deflection_mm"));
    QVERIFY2(std::fabs(gotDeflMm - exactDeflMm) / exactDeflMm < 0.01,
             qPrintable(QStringLiteral("got=%1 expected=%2").arg(gotDeflMm).arg(exactDeflMm)));

    // 21 diagram points per member
    const QJsonArray members = res.details.value(QStringLiteral("members")).toArray();
    QCOMPARE(members.size(), 1);
    const QJsonArray diag = members.at(0).toObject().value(QStringLiteral("diagram")).toArray();
    QCOMPARE(diag.size(), 21);
    // Midpoint (index 10) moment should be +45 kN*m
    QVERIFY(std::fabs(diag.at(10).toObject().value(QStringLiteral("Mz_knm")).toDouble() - 45.0) < 0.1);

    // Ready CAD diagrams fragment
    const QJsonObject cad = res.details.value(QStringLiteral("cad_diagrams")).toObject();
    QVERIFY(!cad.value(QStringLiteral("entities")).toArray().isEmpty());
}

void TestAiSystemSolversAndSchematics::testFeaTwoSpanContinuousBeamExactBenchmark()
{
    // Two equal spans L = 4 m each, uniform downward load q = -12 kN/m
    // Exact Clapeyron 3-moment solution:
    // M_B = -q*L^2/8 = -24 kN*m
    // R_A = R_C = 3/8 * q * L = 18 kN
    // R_B = 10/8 * q * L = 60 kN
    const QJsonObject inputs{
        {QStringLiteral("dimension"), QStringLiteral("2d")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("A")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("pinned")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("B")}, {QStringLiteral("x"), 4.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("roller")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("C")}, {QStringLiteral("x"), 8.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("roller")}}
        }},
        {QStringLiteral("members"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("S1")}, {QStringLiteral("start"), QStringLiteral("A")}, {QStringLiteral("end"), QStringLiteral("B")},
                        {QStringLiteral("profile"), QStringLiteral("IPE 240")}, {QStringLiteral("qy_kn_m"), -12.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("S2")}, {QStringLiteral("start"), QStringLiteral("B")}, {QStringLiteral("end"), QStringLiteral("C")},
                        {QStringLiteral("profile"), QStringLiteral("IPE 240")}, {QStringLiteral("qy_kn_m"), -12.0}}
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));

    const QJsonArray reactions = res.details.value(QStringLiteral("reactions")).toArray();
    QCOMPARE(reactions.size(), 3);
    QVERIFY(std::fabs(reactions.at(0).toObject().value(QStringLiteral("Ry_kn")).toDouble() - 18.0) < 0.05);
    QVERIFY(std::fabs(reactions.at(1).toObject().value(QStringLiteral("Ry_kn")).toDouble() - 60.0) < 0.05);
    QVERIFY(std::fabs(reactions.at(2).toObject().value(QStringLiteral("Ry_kn")).toDouble() - 18.0) < 0.05);

    // Support B hogging moment = -24 kN*m (at end of S1, index 20)
    const QJsonArray diagS1 = res.details.value(QStringLiteral("members")).toArray().at(0).toObject().value(QStringLiteral("diagram")).toArray();
    QCOMPARE(diagS1.size(), 21);
    QVERIFY(std::fabs(diagS1.at(20).toObject().value(QStringLiteral("Mz_knm")).toDouble() - (-24.0)) < 0.1);
}

void TestAiSystemSolversAndSchematics::testFeaPortalFrameEquilibriumAndDiagrams()
{
    // Portal frame: columns 4 m high, beam 6 m wide, fixed bases, horizontal wind 20 kN at top-left + gravity -15 kN/m on beam
    const QJsonObject inputs{
        {QStringLiteral("dimension"), QStringLiteral("2d")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("fixed")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 4.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N3")}, {QStringLiteral("x"), 6.0}, {QStringLiteral("y"), 4.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N4")}, {QStringLiteral("x"), 6.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("fixed")}}
        }},
        {QStringLiteral("members"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("C1")}, {QStringLiteral("start"), QStringLiteral("N1")}, {QStringLiteral("end"), QStringLiteral("N2")}, {QStringLiteral("profile"), QStringLiteral("20Ш1")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("B1")}, {QStringLiteral("start"), QStringLiteral("N2")}, {QStringLiteral("end"), QStringLiteral("N3")}, {QStringLiteral("profile"), QStringLiteral("25Б1")}, {QStringLiteral("qy_kn_m"), -15.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("C2")}, {QStringLiteral("start"), QStringLiteral("N3")}, {QStringLiteral("end"), QStringLiteral("N4")}, {QStringLiteral("profile"), QStringLiteral("20Ш1")}}
        }},
        {QStringLiteral("nodal_loads"), QJsonArray{
            QJsonObject{{QStringLiteral("node"), QStringLiteral("N2")}, {QStringLiteral("fx_kn"), 20.0}}
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    const QJsonObject eq = res.details.value(QStringLiteral("equilibrium_check")).toObject();
    QVERIFY(eq.value(QStringLiteral("balanced")).toBool());
    QVERIFY(eq.value(QStringLiteral("max_residual")).toDouble() < 1e-4);

    // Sum of horizontal reactions must equal -20 kN, sum of vertical reactions must equal +90 kN
    const QJsonArray reactions = res.details.value(QStringLiteral("reactions")).toArray();
    double sumRx = 0.0, sumRy = 0.0;
    for (const auto& rv : reactions) {
        sumRx += rv.toObject().value(QStringLiteral("Rx_kn")).toDouble();
        sumRy += rv.toObject().value(QStringLiteral("Ry_kn")).toDouble();
    }
    QVERIFY(std::fabs(sumRx - (-20.0)) < 0.05);
    QVERIFY(std::fabs(sumRy - 90.0) < 0.05);
}

void TestAiSystemSolversAndSchematics::testFeaTrussAxialForces()
{
    // Symmetric triangular truss: base 6 m (N1 at 0,0 pinned; N2 at 6,0 roller), apex N3 at (3, 4), vertical load Fy = -80 kN at N3
    // Exact: R1y = R2y = 40 kN; leg length = 5 m, sin(theta)=4/5, cos(theta)=3/5
    // Diagonal bars N = -40 / (4/5) = -50 kN (compression); bottom chord N = +50 * (3/5) = +30 kN (tension)
    const QJsonObject inputs{
        {QStringLiteral("dimension"), QStringLiteral("2d")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("pinned")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("x"), 6.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("roller")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N3")}, {QStringLiteral("x"), 3.0}, {QStringLiteral("y"), 4.0}}
        }},
        {QStringLiteral("members"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("BOT")}, {QStringLiteral("start"), QStringLiteral("N1")}, {QStringLiteral("end"), QStringLiteral("N2")}, {QStringLiteral("type"), QStringLiteral("truss")}, {QStringLiteral("A_cm2"), 20.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("L1")}, {QStringLiteral("start"), QStringLiteral("N1")}, {QStringLiteral("end"), QStringLiteral("N3")}, {QStringLiteral("type"), QStringLiteral("truss")}, {QStringLiteral("A_cm2"), 20.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("L2")}, {QStringLiteral("start"), QStringLiteral("N2")}, {QStringLiteral("end"), QStringLiteral("N3")}, {QStringLiteral("type"), QStringLiteral("truss")}, {QStringLiteral("A_cm2"), 20.0}}
        }},
        {QStringLiteral("nodal_loads"), QJsonArray{
            QJsonObject{{QStringLiteral("node"), QStringLiteral("N3")}, {QStringLiteral("fy_kn"), -80.0}}
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    const QJsonArray members = res.details.value(QStringLiteral("members")).toArray();
    QCOMPARE(members.size(), 3);
    // BOT = +30 kN tension, L1 = L2 = -50 kN compression
    QVERIFY(std::fabs(members.at(0).toObject().value(QStringLiteral("diagram")).toArray().at(10).toObject().value(QStringLiteral("N_kn")).toDouble() - 30.0) < 0.05);
    QVERIFY(std::fabs(members.at(1).toObject().value(QStringLiteral("diagram")).toArray().at(10).toObject().value(QStringLiteral("N_kn")).toDouble() - (-50.0)) < 0.05);
    QVERIFY(std::fabs(members.at(2).toObject().value(QStringLiteral("diagram")).toArray().at(10).toObject().value(QStringLiteral("N_kn")).toDouble() - (-50.0)) < 0.05);
}

void TestAiSystemSolversAndSchematics::testFea3dSteppedShaftSpringAndThermal()
{
    // 3D cantilever stepped shaft: fixed at N1 (0,0,0), N2 (0.5,0,0), N3 (1.0,0,0)
    // Segment 1: d = 60 mm, Segment 2: d = 40 mm, E = 210 GPa, G = 81 GPa
    // Tip load at N3: Fy = -2 kN, Fz = +1 kN, torque Mx = 0.5 kN*m, plus uniform delta_t_c = +40 C
    const QJsonObject inputs{
        {QStringLiteral("dimension"), QStringLiteral("3d")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("z"), 0.0}, {QStringLiteral("support"), QStringLiteral("fixed")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("x"), 0.5}, {QStringLiteral("y"), 0.0}, {QStringLiteral("z"), 0.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N3")}, {QStringLiteral("x"), 1.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("z"), 0.0}}
        }},
        {QStringLiteral("members"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("SH1")}, {QStringLiteral("start"), QStringLiteral("N1")}, {QStringLiteral("end"), QStringLiteral("N2")},
                        {QStringLiteral("section_shape"), QStringLiteral("circle")}, {QStringLiteral("diameter_mm"), 60.0},
                        {QStringLiteral("E_gpa"), 210.0}, {QStringLiteral("G_gpa"), 81.0}, {QStringLiteral("delta_t_c"), 40.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("SH2")}, {QStringLiteral("start"), QStringLiteral("N2")}, {QStringLiteral("end"), QStringLiteral("N3")},
                        {QStringLiteral("section_shape"), QStringLiteral("circle")}, {QStringLiteral("diameter_mm"), 40.0},
                        {QStringLiteral("E_gpa"), 210.0}, {QStringLiteral("G_gpa"), 81.0}, {QStringLiteral("delta_t_c"), 40.0}}
        }},
        {QStringLiteral("nodal_loads"), QJsonArray{
            QJsonObject{{QStringLiteral("node"), QStringLiteral("N3")}, {QStringLiteral("fy_kn"), -2.0}, {QStringLiteral("fz_kn"), 1.0}, {QStringLiteral("mx_knm"), 0.5}}
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    const QJsonObject eq = res.details.value(QStringLiteral("equilibrium_check")).toObject();
    QVERIFY(eq.value(QStringLiteral("balanced")).toBool());

    // Reaction at fixed base N1: Ry = +2 kN, Rz = -1 kN, Mx = -0.5 kN*m, Mz = +2.0 kN*m, My = +1.0 kN*m
    const QJsonObject r1 = res.details.value(QStringLiteral("reactions")).toArray().at(0).toObject();
    QVERIFY(std::fabs(r1.value(QStringLiteral("Ry_kn")).toDouble() - 2.0) < 0.02);
    QVERIFY(std::fabs(r1.value(QStringLiteral("Rz_kn")).toDouble() - (-1.0)) < 0.02);
    QVERIFY(std::fabs(r1.value(QStringLiteral("Mx_knm")).toDouble() - (-0.5)) < 0.02);

    // Thermal axial elongation of free tip N3: dL = alpha * dT * L = 1.2e-5 * 40 * 1000 = 0.48 mm
    const QJsonObject u3 = res.details.value(QStringLiteral("displacements")).toArray().at(2).toObject();
    QVERIFY2(std::fabs(u3.value(QStringLiteral("ux_mm")).toDouble() - 0.48) < 0.02,
             qPrintable(QString::number(u3.value(QStringLiteral("ux_mm")).toDouble())));

    // Von Mises equivalent stress must be computed and positive
    QVERIFY(res.outputs.value(QStringLiteral("sigma_eq_max_mpa")) > 50.0);
}

void TestAiSystemSolversAndSchematics::testFeaAutoSectionSelectionGostEnAisc()
{
    for (const QString& catalog : {QStringLiteral("gost"), QStringLiteral("en"), QStringLiteral("aisc")}) {
        const QJsonObject inputs{
            {QStringLiteral("dimension"), QStringLiteral("2d")},
            {QStringLiteral("auto_select_section"), true},
            {QStringLiteral("catalog"), catalog},
            {QStringLiteral("deflection_limit_ratio"), 250.0},
            {QStringLiteral("nodes"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("pinned")}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("x"), 6.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("roller")}}
            }},
            {QStringLiteral("members"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("B1")}, {QStringLiteral("start"), QStringLiteral("N1")}, {QStringLiteral("end"), QStringLiteral("N2")},
                            {QStringLiteral("Ry_mpa"), 240.0}, {QStringLiteral("qy_kn_m"), -20.0}}
            }}
        };

        const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), inputs);
        QVERIFY2(res.ok, qPrintable(catalog + ": " + res.errorMessage));
        const QJsonObject m0 = res.details.value(QStringLiteral("members")).toArray().at(0).toObject();
        QVERIFY2(!m0.value(QStringLiteral("selected_profile")).toString().isEmpty(), qPrintable(catalog));
        QVERIFY(res.outputs.value(QStringLiteral("max_strength_utilization")) <= 1.0);
        QVERIFY(res.outputs.value(QStringLiteral("max_deflection_utilization")) <= 1.0);
    }
}

void TestAiSystemSolversAndSchematics::testFeaRejectsMechanismZeroSectionAndCancel()
{
    // 1. Mechanism (no supports)
    const QJsonObject mechanismInputs{
        {QStringLiteral("dimension"), QStringLiteral("2d")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("x"), 4.0}, {QStringLiteral("y"), 0.0}}
        }},
        {QStringLiteral("members"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("M1")}, {QStringLiteral("start"), QStringLiteral("N1")}, {QStringLiteral("end"), QStringLiteral("N2")}, {QStringLiteral("profile"), QStringLiteral("IPE 200")}, {QStringLiteral("qy_kn_m"), -5.0}}
        }}
    };
    const AiCalcResult mechRes = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), mechanismInputs);
    QVERIFY(!mechRes.ok);
    QCOMPARE(mechRes.status, AiCalcStatus::OutOfDomain);

    // 2. Zero section area/inertia
    const QJsonObject zeroSecInputs{
        {QStringLiteral("dimension"), QStringLiteral("2d")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("fixed")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("x"), 4.0}, {QStringLiteral("y"), 0.0}}
        }},
        {QStringLiteral("members"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("M1")}, {QStringLiteral("start"), QStringLiteral("N1")}, {QStringLiteral("end"), QStringLiteral("N2")}, {QStringLiteral("A_cm2"), 0.0}, {QStringLiteral("Iz_cm4"), 0.0}}
        }}
    };
    const AiCalcResult zeroRes = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), zeroSecInputs);
    QVERIFY(!zeroRes.ok);

    // 3. Cancellation via AiToolCancelScope
    std::atomic_bool cancelFlag{true};
    AiToolCancelScope scope(&cancelFlag);
    const AiCalcResult cancelRes = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), mechanismInputs);
    QVERIFY(!cancelRes.ok);
    QCOMPARE(cancelRes.status, AiCalcStatus::Cancelled);
}

void TestAiSystemSolversAndSchematics::testToleranceIso286FitsGost25347()
{
    // Benchmark 1: Ø50 H7/g6 -> hole +25/0 um, shaft -9/-25 um, clearance min +9 um, max +50 um
    const AiCalcResult r1 = AiCalcRegistry::execute(QStringLiteral("mechanical_tolerance_chain"), QJsonObject{
        {QStringLiteral("fit"), QStringLiteral("Ø50 H7/g6")}
    });
    QVERIFY2(r1.ok, qPrintable(r1.errorMessage));
    QCOMPARE(r1.outputs.value(QStringLiteral("hole_ES_um")), 25.0);
    QCOMPARE(r1.outputs.value(QStringLiteral("hole_EI_um")), 0.0);
    QCOMPARE(r1.outputs.value(QStringLiteral("shaft_es_um")), -9.0);
    QCOMPARE(r1.outputs.value(QStringLiteral("shaft_ei_um")), -25.0);
    QCOMPARE(r1.outputs.value(QStringLiteral("min_clearance_um")), 9.0);
    QCOMPARE(r1.outputs.value(QStringLiteral("max_clearance_um")), 50.0);
    QCOMPARE(r1.details.value(QStringLiteral("fit_type")).toString(), QStringLiteral("clearance"));

    // Benchmark 2: Ø80 H7/p6 -> hole +30/0 um, shaft +51/+32 um, interference min 2 um, max 51 um
    const AiCalcResult r2 = AiCalcRegistry::execute(QStringLiteral("mechanical_tolerance_chain"), QJsonObject{
        {QStringLiteral("nominal_mm"), 80.0},
        {QStringLiteral("hole_class"), QStringLiteral("H7")},
        {QStringLiteral("shaft_class"), QStringLiteral("p6")}
    });
    QVERIFY2(r2.ok, qPrintable(r2.errorMessage));
    QCOMPARE(r2.outputs.value(QStringLiteral("hole_ES_um")), 30.0);
    QCOMPARE(r2.outputs.value(QStringLiteral("hole_EI_um")), 0.0);
    QCOMPARE(r2.outputs.value(QStringLiteral("shaft_es_um")), 51.0);
    QCOMPARE(r2.outputs.value(QStringLiteral("shaft_ei_um")), 32.0);
    QCOMPARE(r2.outputs.value(QStringLiteral("min_interference_um")), 2.0);
    QCOMPARE(r2.outputs.value(QStringLiteral("max_interference_um")), 51.0);
    QCOMPARE(r2.details.value(QStringLiteral("fit_type")).toString(), QStringLiteral("interference"));

    // Benchmark 3: Ø50 H7/k6 -> transition fit
    const AiCalcResult r3 = AiCalcRegistry::execute(QStringLiteral("mechanical_tolerance_chain"), QJsonObject{
        {QStringLiteral("fit"), QStringLiteral("50 H7/k6")}
    });
    QVERIFY2(r3.ok, qPrintable(r3.errorMessage));
    QCOMPARE(r3.details.value(QStringLiteral("fit_type")).toString(), QStringLiteral("transition"));

    // Benchmark 4: Large nominal Ø1000 H7/g6 (500..3150 mm range)
    // ISO 286-1 >800..1000: IT7 = 90 um, IT6 = 56 um, g es = -26 um -> ei = -82 um
    const AiCalcResult r4 = AiCalcRegistry::execute(QStringLiteral("mechanical_tolerance_chain"), QJsonObject{
        {QStringLiteral("fit"), QStringLiteral("1000 H7/g6")}
    });
    QVERIFY2(r4.ok, qPrintable(r4.errorMessage));
    QCOMPARE(r4.outputs.value(QStringLiteral("hole_ES_um")), 90.0);
    QCOMPARE(r4.outputs.value(QStringLiteral("hole_EI_um")), 0.0);
    QCOMPARE(r4.outputs.value(QStringLiteral("shaft_es_um")), -26.0);
    QCOMPARE(r4.outputs.value(QStringLiteral("shaft_ei_um")), -82.0);
}

void TestAiSystemSolversAndSchematics::testToleranceChainDirectAndInverse()
{
    // Direct chain: A1 = 100 (+0.10 / -0.05) increasing, A2 = 40 (+0.04 / -0.04) decreasing, A3 = 58 (+0.03 / -0.03) decreasing
    // Closing link A_delta = 100 - 40 - 58 = 2.0 mm
    // Max-Min: ES = +0.10 - (-0.04) - (-0.03) = +0.17 mm; EI = -0.05 - 0.04 - 0.03 = -0.12 mm; T_mm = 0.29 mm
    // RSS (3-sigma, k=1): T_rss = sqrt(0.15^2 + 0.08^2 + 0.06^2) = sqrt(0.0225 + 0.0064 + 0.0036) = sqrt(0.0325) = 0.18028 mm
    const QJsonObject directInputs{
        {QStringLiteral("mode"), QStringLiteral("direct")},
        {QStringLiteral("links"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("A1")}, {QStringLiteral("nominal_mm"), 100.0}, {QStringLiteral("direction"), 1}, {QStringLiteral("es_mm"), 0.10}, {QStringLiteral("ei_mm"), -0.05}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("A2")}, {QStringLiteral("nominal_mm"), 40.0}, {QStringLiteral("direction"), -1}, {QStringLiteral("es_mm"), 0.04}, {QStringLiteral("ei_mm"), -0.04}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("A3")}, {QStringLiteral("nominal_mm"), 58.0}, {QStringLiteral("direction"), -1}, {QStringLiteral("es_mm"), 0.03}, {QStringLiteral("ei_mm"), -0.03}}
        }}
    };
    const AiCalcResult rDirect = AiCalcRegistry::execute(QStringLiteral("mechanical_tolerance_chain"), directInputs);
    QVERIFY2(rDirect.ok, qPrintable(rDirect.errorMessage));
    QVERIFY(std::fabs(rDirect.outputs.value(QStringLiteral("closing_nominal_mm")) - 2.0) < 1e-6);
    QVERIFY(std::fabs(rDirect.outputs.value(QStringLiteral("max_min_ES_mm")) - 0.17) < 1e-5);
    QVERIFY(std::fabs(rDirect.outputs.value(QStringLiteral("max_min_EI_mm")) - (-0.12)) < 1e-5);
    QVERIFY(std::fabs(rDirect.outputs.value(QStringLiteral("max_min_tolerance_mm")) - 0.29) < 1e-5);
    QVERIFY(std::fabs(rDirect.outputs.value(QStringLiteral("rss_tolerance_mm")) - std::sqrt(0.0325)) < 1e-4);

    // Inverse allocation: target closing tolerance = 0.18 mm across 3 links
    const QJsonObject invInputs{
        {QStringLiteral("mode"), QStringLiteral("inverse")},
        {QStringLiteral("target_tolerance_mm"), 0.18},
        {QStringLiteral("links"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("A1")}, {QStringLiteral("nominal_mm"), 100.0}, {QStringLiteral("direction"), 1}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("A2")}, {QStringLiteral("nominal_mm"), 40.0}, {QStringLiteral("direction"), -1}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("A3")}, {QStringLiteral("nominal_mm"), 58.0}, {QStringLiteral("direction"), -1}}
        }}
    };
    const AiCalcResult rInv = AiCalcRegistry::execute(QStringLiteral("mechanical_tolerance_chain"), invInputs);
    QVERIFY2(rInv.ok, qPrintable(rInv.errorMessage));
    const QJsonArray allocLinks = rInv.details.value(QStringLiteral("allocated_links")).toArray();
    QCOMPARE(allocLinks.size(), 3);
    double sumMaxMin = 0.0;
    for (const auto& lv : allocLinks) {
        sumMaxMin += lv.toObject().value(QStringLiteral("max_min_tolerance_mm")).toDouble();
    }
    QVERIFY(std::fabs(sumMaxMin - 0.18) < 1e-3);
}

void TestAiSystemSolversAndSchematics::testHydraulicBranchedPipeNetworkBalancingAndPumpPoint()
{
    // Source S0 -> J1 (main 20 m) -> 3 parallel risers:
    //   T1: 10 m, 0.5 l/s (short branch -> needs throttling/balancing)
    //   T2: 60 m, 0.8 l/s, zeta=8 (governing longest branch)
    //   T3: 15 m, 0.4 l/s (short branch -> needs throttling/balancing)
    const QJsonObject inputs{
        {QStringLiteral("medium"), QStringLiteral("water")},
        {QStringLiteral("fluid_temp_c"), 70.0},
        {QStringLiteral("auto_size"), true},
        {QStringLiteral("max_velocity_ms"), 1.2},
        {QStringLiteral("max_unit_loss_pa_m"), 250.0},
        {QStringLiteral("pump_efficiency"), 0.70},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("S0")}, {QStringLiteral("role"), QStringLiteral("source")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("J1")}, {QStringLiteral("role"), QStringLiteral("junction")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("T1")}, {QStringLiteral("role"), QStringLiteral("terminal")}, {QStringLiteral("demand_ls"), 0.5}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("T2")}, {QStringLiteral("role"), QStringLiteral("terminal")}, {QStringLiteral("demand_ls"), 0.8}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("T3")}, {QStringLiteral("role"), QStringLiteral("terminal")}, {QStringLiteral("demand_ls"), 0.4}}
        }},
        {QStringLiteral("branches"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("MAIN")}, {QStringLiteral("from"), QStringLiteral("S0")}, {QStringLiteral("to"), QStringLiteral("J1")}, {QStringLiteral("length_m"), 20.0}, {QStringLiteral("zeta_local"), 3.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("B1")}, {QStringLiteral("from"), QStringLiteral("J1")}, {QStringLiteral("to"), QStringLiteral("T1")}, {QStringLiteral("length_m"), 10.0}, {QStringLiteral("zeta_local"), 2.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("B2")}, {QStringLiteral("from"), QStringLiteral("J1")}, {QStringLiteral("to"), QStringLiteral("T2")}, {QStringLiteral("length_m"), 60.0}, {QStringLiteral("zeta_local"), 8.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("B3")}, {QStringLiteral("from"), QStringLiteral("J1")}, {QStringLiteral("to"), QStringLiteral("T3")}, {QStringLiteral("length_m"), 15.0}, {QStringLiteral("zeta_local"), 2.0}}
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("hydraulic_duct_network_solver"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    // Total flow = 0.5 + 0.8 + 0.4 = 1.7 l/s = 6.12 m3/h
    QVERIFY(std::fabs(res.outputs.value(QStringLiteral("Q_sum_ls")) - 1.7) < 0.01);
    QVERIFY(std::fabs(res.outputs.value(QStringLiteral("Q_sum_m3h")) - 6.12) < 0.05);
    QVERIFY(res.outputs.value(QStringLiteral("H_req_pa")) > 1000.0);
    QVERIFY(res.outputs.value(QStringLiteral("P_shaft_kw")) > 0.0);

    // Governing terminal must be T2
    QCOMPARE(res.details.value(QStringLiteral("governing_terminal")).toString(), QStringLiteral("T2"));

    // Balancing valves required on T1 and T3 with positive excess pressure & Kv
    const QJsonArray bal = res.details.value(QStringLiteral("balancing")).toArray();
    QCOMPARE(bal.size(), 3);
    int balancedCount = 0;
    for (const auto& bv : bal) {
        const QJsonObject bo = bv.toObject();
        if (bo.value(QStringLiteral("terminal")).toString() == QStringLiteral("T2")) {
            QVERIFY(bo.value(QStringLiteral("is_governing")).toBool());
            QVERIFY(std::fabs(bo.value(QStringLiteral("excess_dp_pa")).toDouble()) < 1.0);
        } else {
            QVERIFY(!bo.value(QStringLiteral("is_governing")).toBool());
            QVERIFY(bo.value(QStringLiteral("excess_dp_pa")).toDouble() > 500.0);
            QVERIFY(bo.value(QStringLiteral("required_kv_m3h_bar")).toDouble() > 0.0);
            QVERIFY(bo.value(QStringLiteral("required_zeta")).toDouble() > 0.0);
            balancedCount++;
        }
    }
    QCOMPARE(balancedCount, 2);
}

void TestAiSystemSolversAndSchematics::testHydraulicLoopedNetworkHardyCross()
{
    // Closed ring loop: S0 -> J1 -> J2 -> J3 -> S0, with outflow 2.0 l/s at J2 (symmetric opposite corner)
    // Top path S0->J1->J2 (DN50, 50m + 50m) vs Bottom path S0->J3->J2 (DN50, 50m + 50m)
    // Symmetry guarantees equal split: 1.0 l/s each path, and loop head-loss closure == 0!
    const QJsonObject inputs{
        {QStringLiteral("medium"), QStringLiteral("water")},
        {QStringLiteral("auto_size"), false},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("S0")}, {QStringLiteral("role"), QStringLiteral("source")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("J1")}, {QStringLiteral("role"), QStringLiteral("junction")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("J2")}, {QStringLiteral("role"), QStringLiteral("terminal")}, {QStringLiteral("demand_ls"), 2.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("J3")}, {QStringLiteral("role"), QStringLiteral("junction")}}
        }},
        {QStringLiteral("branches"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("P1")}, {QStringLiteral("from"), QStringLiteral("S0")}, {QStringLiteral("to"), QStringLiteral("J1")}, {QStringLiteral("length_m"), 50.0}, {QStringLiteral("DN_mm"), 50.0}, {QStringLiteral("zeta_local"), 2.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("P2")}, {QStringLiteral("from"), QStringLiteral("J1")}, {QStringLiteral("to"), QStringLiteral("J2")}, {QStringLiteral("length_m"), 50.0}, {QStringLiteral("DN_mm"), 50.0}, {QStringLiteral("zeta_local"), 2.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("P3")}, {QStringLiteral("from"), QStringLiteral("S0")}, {QStringLiteral("to"), QStringLiteral("J3")}, {QStringLiteral("length_m"), 50.0}, {QStringLiteral("DN_mm"), 50.0}, {QStringLiteral("zeta_local"), 2.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("P4")}, {QStringLiteral("from"), QStringLiteral("J3")}, {QStringLiteral("to"), QStringLiteral("J2")}, {QStringLiteral("length_m"), 50.0}, {QStringLiteral("DN_mm"), 50.0}, {QStringLiteral("zeta_local"), 2.0}}
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("hydraulic_duct_network_solver"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    QCOMPARE(res.details.value(QStringLiteral("loop_count")).toInt(), 1);
    QVERIFY(res.details.value(QStringLiteral("hardy_cross_converged")).toBool());
    QVERIFY(res.details.value(QStringLiteral("max_loop_residual_pa")).toDouble() < 1.0);

    // Every branch in the symmetric loop must carry ~1.0 l/s
    const QJsonArray brs = res.details.value(QStringLiteral("branches")).toArray();
    QCOMPARE(brs.size(), 4);
    for (const auto& bv : brs) {
        const double q = std::fabs(bv.toObject().value(QStringLiteral("flow_ls")).toDouble());
        QVERIFY2(std::fabs(q - 1.0) < 0.02, qPrintable(QString::number(q)));
    }
}

void TestAiSystemSolversAndSchematics::testVentilationDuctNetworkRoundAndRect()
{
    const QJsonObject inputs{
        {QStringLiteral("medium"), QStringLiteral("air")},
        {QStringLiteral("fluid_temp_c"), 20.0},
        {QStringLiteral("auto_size"), true},
        {QStringLiteral("max_velocity_ms"), 6.0},
        {QStringLiteral("max_unit_loss_pa_m"), 1.5},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("AHU")}, {QStringLiteral("role"), QStringLiteral("source")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("D1")}, {QStringLiteral("role"), QStringLiteral("junction")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("G1")}, {QStringLiteral("role"), QStringLiteral("terminal")}, {QStringLiteral("demand_m3h"), 1200.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("G2")}, {QStringLiteral("role"), QStringLiteral("terminal")}, {QStringLiteral("demand_m3h"), 800.0}}
        }},
        {QStringLiteral("branches"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("TRUNK")}, {QStringLiteral("from"), QStringLiteral("AHU")}, {QStringLiteral("to"), QStringLiteral("D1")}, {QStringLiteral("length_m"), 18.0}, {QStringLiteral("shape"), QStringLiteral("rectangular")}, {QStringLiteral("zeta_local"), 2.5}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("BR1")}, {QStringLiteral("from"), QStringLiteral("D1")}, {QStringLiteral("to"), QStringLiteral("G1")}, {QStringLiteral("length_m"), 12.0}, {QStringLiteral("shape"), QStringLiteral("round")}, {QStringLiteral("zeta_local"), 3.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("BR2")}, {QStringLiteral("from"), QStringLiteral("D1")}, {QStringLiteral("to"), QStringLiteral("G2")}, {QStringLiteral("length_m"), 25.0}, {QStringLiteral("shape"), QStringLiteral("round")}, {QStringLiteral("zeta_local"), 4.0}}
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("hydraulic_duct_network_solver"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    QVERIFY(std::fabs(res.outputs.value(QStringLiteral("Q_sum_m3h")) - 2000.0) < 1.0);
    QVERIFY(res.outputs.value(QStringLiteral("H_req_pa")) > 10.0);
    const QJsonArray brs = res.details.value(QStringLiteral("branches")).toArray();
    QCOMPARE(brs.size(), 3);
    QVERIFY(brs.at(0).toObject().value(QStringLiteral("width_mm")).toDouble() >= 200.0);
    QVERIFY(brs.at(0).toObject().value(QStringLiteral("height_mm")).toDouble() >= 150.0);
    QVERIFY(brs.at(1).toObject().value(QStringLiteral("diameter_mm")).toDouble() >= 160.0);
}

void TestAiSystemSolversAndSchematics::testElectricalDistributionTreeFullHierarchyAndSchematicGraph()
{
    // TP-1 (630 kVA, uk=5.5%) -> GRSH (20 m Cu) -> ShO-1 (35 m Cu) & ShS-1 (40 m Cu) -> 6 final circuits
    const QJsonObject inputs{
        {QStringLiteral("source"), QJsonObject{
            {QStringLiteral("id"), QStringLiteral("TP1")},
            {QStringLiteral("name"), QStringLiteral("ТП-1 630 кВА")},
            {QStringLiteral("transformer_kva"), 630.0},
            {QStringLiteral("uk_pct"), 5.5},
            {QStringLiteral("U_line_v"), 400.0},
            {QStringLiteral("U_phase_v"), 230.0}
        }},
        {QStringLiteral("max_voltage_drop_pct"), 5.0},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("GRSH")}, {QStringLiteral("parent"), QStringLiteral("TP1")}, {QStringLiteral("kind"), QStringLiteral("panel")},
                        {QStringLiteral("name"), QStringLiteral("ГРЩ-0.4кВ")}, {QStringLiteral("ks"), 0.85},
                        {QStringLiteral("length_m"), 20.0}, {QStringLiteral("material"), QStringLiteral("cu")}, {QStringLiteral("phases"), 3}, {QStringLiteral("auto_size"), true}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("SHO1")}, {QStringLiteral("parent"), QStringLiteral("GRSH")}, {QStringLiteral("kind"), QStringLiteral("panel")},
                        {QStringLiteral("name"), QStringLiteral("ЩО-1")}, {QStringLiteral("ks"), 0.90},
                        {QStringLiteral("length_m"), 35.0}, {QStringLiteral("material"), QStringLiteral("cu")}, {QStringLiteral("phases"), 3}, {QStringLiteral("auto_size"), true}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("SHS1")}, {QStringLiteral("parent"), QStringLiteral("GRSH")}, {QStringLiteral("kind"), QStringLiteral("panel")},
                        {QStringLiteral("name"), QStringLiteral("ЩС-1")}, {QStringLiteral("ks"), 0.80},
                        {QStringLiteral("length_m"), 40.0}, {QStringLiteral("material"), QStringLiteral("cu")}, {QStringLiteral("phases"), 3}, {QStringLiteral("auto_size"), true}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("L1")}, {QStringLiteral("parent"), QStringLiteral("SHO1")}, {QStringLiteral("kind"), QStringLiteral("load")},
                        {QStringLiteral("name"), QStringLiteral("Освещение 1 эт.")}, {QStringLiteral("P_kw"), 3.2}, {QStringLiteral("cos_phi"), 0.95}, {QStringLiteral("kd"), 0.9},
                        {QStringLiteral("phases"), 1}, {QStringLiteral("length_m"), 30.0}, {QStringLiteral("material"), QStringLiteral("cu")}, {QStringLiteral("mcb_curve"), QStringLiteral("B")}, {QStringLiteral("auto_size"), true}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("L2")}, {QStringLiteral("parent"), QStringLiteral("SHO1")}, {QStringLiteral("kind"), QStringLiteral("load")},
                        {QStringLiteral("name"), QStringLiteral("Розетки офис")}, {QStringLiteral("P_kw"), 4.5}, {QStringLiteral("cos_phi"), 0.90}, {QStringLiteral("kd"), 0.8},
                        {QStringLiteral("phases"), 1}, {QStringLiteral("length_m"), 25.0}, {QStringLiteral("material"), QStringLiteral("cu")}, {QStringLiteral("mcb_curve"), QStringLiteral("C")}, {QStringLiteral("auto_size"), true}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("M1")}, {QStringLiteral("parent"), QStringLiteral("SHS1")}, {QStringLiteral("kind"), QStringLiteral("load")},
                        {QStringLiteral("name"), QStringLiteral("Насос Н1")}, {QStringLiteral("P_kw"), 15.0}, {QStringLiteral("cos_phi"), 0.85}, {QStringLiteral("kd"), 0.85},
                        {QStringLiteral("phases"), 3}, {QStringLiteral("length_m"), 45.0}, {QStringLiteral("material"), QStringLiteral("cu")}, {QStringLiteral("mcb_curve"), QStringLiteral("C")}, {QStringLiteral("auto_size"), true}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("M2")}, {QStringLiteral("parent"), QStringLiteral("SHS1")}, {QStringLiteral("kind"), QStringLiteral("load")},
                        {QStringLiteral("name"), QStringLiteral("Вентилятор В1")}, {QStringLiteral("P_kw"), 11.0}, {QStringLiteral("cos_phi"), 0.85}, {QStringLiteral("kd"), 0.85},
                        {QStringLiteral("phases"), 3}, {QStringLiteral("length_m"), 50.0}, {QStringLiteral("material"), QStringLiteral("cu")}, {QStringLiteral("mcb_curve"), QStringLiteral("C")}, {QStringLiteral("auto_size"), true}}
        }}
    };

    const AiCalcResult res = AiCalcRegistry::execute(QStringLiteral("electrical_distribution_tree"), inputs);
    QVERIFY2(res.ok, qPrintable(res.errorMessage));
    // Exact bottom-up check:
    // SHO1 = (3.2*0.9 + 4.5*0.8)*0.9 = 5.832 kW; SHS1 = (15*0.85 + 11*0.85)*0.8 = 17.68 kW
    // GRSH = (5.832 + 17.68)*0.85 = 19.9852 kW
    QVERIFY2(std::fabs(res.outputs.value(QStringLiteral("total_P_kw")) - 19.99) < 0.05,
             qPrintable(QString::number(res.outputs.value(QStringLiteral("total_P_kw")))));
    QVERIFY(res.outputs.value(QStringLiteral("total_S_kva")) >= res.outputs.value(QStringLiteral("total_P_kw")));
    QVERIFY(res.outputs.value(QStringLiteral("source_Ik3_ka")) > 5.0);
    QVERIFY(res.outputs.value(QStringLiteral("max_cumulative_dU_pct")) > 0.0);
    QVERIFY(res.outputs.value(QStringLiteral("max_cumulative_dU_pct")) <= 5.0);

    // Every node has Ik3, Ik1, Ib <= In <= Iz coordination, and selectivity check
    const QJsonArray nodesOut = res.details.value(QStringLiteral("nodes")).toArray();
    QVERIFY(nodesOut.size() >= 7);
    for (const auto& nv : nodesOut) {
        const QJsonObject no = nv.toObject();
        QVERIFY(no.value(QStringLiteral("Ik3_ka")).toDouble() > 0.0);
        QVERIFY(no.value(QStringLiteral("Ik1_ka")).toDouble() > 0.0);
        if (no.value(QStringLiteral("kind")).toString() != QStringLiteral("source")) {
            QVERIFY2(no.value(QStringLiteral("coordination_ok")).toBool(), qPrintable(no.value(QStringLiteral("id")).toString()));
            QVERIFY2(no.value(QStringLiteral("short_circuit_trip_ok")).toBool(), qPrintable(no.value(QStringLiteral("id")).toString()));
        }
    }

    // Ready-to-build schematic_graph for PortSchematicEngine / build_dwg
    const QJsonObject sg = res.details.value(QStringLiteral("schematic_graph")).toObject();
    QCOMPARE(sg.value(QStringLiteral("discipline")).toString(), QStringLiteral("electrical"));
    QVERIFY(sg.value(QStringLiteral("nodes")).toArray().size() >= 8);
    QVERIFY(sg.value(QStringLiteral("connections")).toArray().size() >= 7);
}

void TestAiSystemSolversAndSchematics::testNetworkAndElectricalFailureCasesAndCancel()
{
    // 1. Disconnected hydraulic network rejected
    const QJsonObject disconn{
        {QStringLiteral("medium"), QStringLiteral("water")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("S0")}, {QStringLiteral("role"), QStringLiteral("source")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("T1")}, {QStringLiteral("role"), QStringLiteral("terminal")}, {QStringLiteral("demand_ls"), 0.5}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("ORPHAN")}, {QStringLiteral("role"), QStringLiteral("terminal")}, {QStringLiteral("demand_ls"), 0.5}}
        }},
        {QStringLiteral("branches"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("B1")}, {QStringLiteral("from"), QStringLiteral("S0")}, {QStringLiteral("to"), QStringLiteral("T1")}, {QStringLiteral("length_m"), 10.0}}
        }}
    };
    const AiCalcResult rDisc = AiCalcRegistry::execute(QStringLiteral("hydraulic_duct_network_solver"), disconn);
    QVERIFY(!rDisc.ok);
    QCOMPARE(rDisc.status, AiCalcStatus::OutOfDomain);

    // 2. Electrical short circuit with zero source impedance rejected
    const QJsonObject zeroImp{
        {QStringLiteral("source"), QJsonObject{
            {QStringLiteral("id"), QStringLiteral("TP1")}, {QStringLiteral("transformer_kva"), 0.0},
            {QStringLiteral("uk_pct"), 0.0}, {QStringLiteral("r_sys_mohm"), 0.0}, {QStringLiteral("x_sys_mohm"), 0.0}
        }},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("L1")}, {QStringLiteral("parent"), QStringLiteral("TP1")}, {QStringLiteral("kind"), QStringLiteral("load")},
                        {QStringLiteral("P_kw"), 5.0}, {QStringLiteral("length_m"), 10.0}, {QStringLiteral("S_mm2"), 4.0}}
        }}
    };
    const AiCalcResult rZeroImp = AiCalcRegistry::execute(QStringLiteral("electrical_distribution_tree"), zeroImp);
    QVERIFY(!rZeroImp.ok);
    QCOMPARE(rZeroImp.status, AiCalcStatus::OutOfDomain);

    // 3. Cancellation honored
    std::atomic_bool cancelFlag{true};
    AiToolCancelScope scope(&cancelFlag);
    const AiCalcResult rCan1 = AiCalcRegistry::execute(QStringLiteral("hydraulic_duct_network_solver"), disconn);
    QCOMPARE(rCan1.status, AiCalcStatus::Cancelled);
    const AiCalcResult rCan2 = AiCalcRegistry::execute(QStringLiteral("electrical_distribution_tree"), zeroImp);
    QCOMPARE(rCan2.status, AiCalcStatus::Cancelled);
}

void TestAiSystemSolversAndSchematics::testOrgTemplateExtractorAndAuditCycle()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    // 1. Create reference DWG, DOCX, and XLSX corporate sample files
    const QString refDwg = tmp.filePath(QStringLiteral("ref_org.dwg"));
    const QJsonObject dwgBuild = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), refDwg},
        {QStringLiteral("standard_profile"), QStringLiteral("RU_GOST")},
        {QStringLiteral("render_preview"), false},
        {QStringLiteral("layers"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("КБ_Стены")}, {QStringLiteral("color"), 7}, {QStringLiteral("lineweight_mm"), 0.50}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("КБ_Текст")}, {QStringLiteral("color"), 2}, {QStringLiteral("lineweight_mm"), 0.25}}
        }},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("КБ_Стены")},
                        {QStringLiteral("p1"), QJsonArray{0, 0}}, {QStringLiteral("p2"), QJsonArray{120, 0}}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("layer"), QStringLiteral("КБ_Текст")},
                        {QStringLiteral("pos"), QJsonArray{40, 20}}, {QStringLiteral("text"), QStringLiteral("Эталон")}, {QStringLiteral("height"), 3.5}}
        }},
        {QStringLiteral("gost_sheet"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("Лист 1")},
            {QStringLiteral("format"), QStringLiteral("A3")},
            {QStringLiteral("orientation"), QStringLiteral("landscape")},
            {QStringLiteral("form"), 3},
            {QStringLiteral("organization"), QStringLiteral("АО «КБ Промстрой»")},
            {QStringLiteral("code"), QStringLiteral("КБ-01-ОВ")},
            {QStringLiteral("drawing_title"), QStringLiteral("Эталонная схема")}
        }}
    });
    QVERIFY2(dwgBuild.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(dwgBuild).toJson()));
    QVERIFY(QFileInfo::exists(refDwg));

    const QString refDocx = tmp.filePath(QStringLiteral("ref_org.docx"));
    const QJsonObject docxBuild = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {QStringLiteral("output_path"), refDocx},
        {QStringLiteral("title"), QStringLiteral("Пояснительная записка (Эталон)")},
        {QStringLiteral("organization"), QStringLiteral("АО «КБ Промстрой»")},
        {QStringLiteral("code"), QStringLiteral("КБ-01-ПЗ")},
        {QStringLiteral("blocks"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("heading")}, {QStringLiteral("level"), 1}, {QStringLiteral("text"), QStringLiteral("1. Общие положения")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Эталонный текст пояснительной записки по ГОСТ 21.101.")}}
        }}
    });
    QVERIFY2(docxBuild.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(docxBuild).toJson()));
    QVERIFY(QFileInfo::exists(refDocx));

    const QString refXlsx = tmp.filePath(QStringLiteral("ref_org.xlsx"));
    const QJsonObject xlsxBuild = AiExcelProEngine::buildExcelPro(QJsonObject{
        {QStringLiteral("output_path"), refXlsx},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Спецификация")},
                {QStringLiteral("headers"), QJsonArray{
                    QStringLiteral("Поз."), QStringLiteral("Наименование"), QStringLiteral("Тип, марка"),
                    QStringLiteral("Ед. изм."), QStringLiteral("Кол.")
                }},
                {QStringLiteral("rows"), QJsonArray{
                    QJsonArray{1, QStringLiteral("Насос циркуляционный"), QStringLiteral("UPS 32-80"), QStringLiteral("шт."), 2}
                }}
            }
        }}
    });
    QVERIFY2(xlsxBuild.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(xlsxBuild).toJson()));
    QVERIFY(QFileInfo::exists(refXlsx));

    // 2. Extract corporate standard pack from all 3 reference files and activate snapshot
    const QString repoRoot = tmp.filePath(QStringLiteral("standards_repo"));
    AiOrgTemplateExtractRequest req;
    req.packId = QStringLiteral("org.kb-promstroy");
    req.version = QStringLiteral("1.0.0");
    req.organizationName = QStringLiteral("АО «КБ Промстрой»");
    req.region = QStringLiteral("RU");
    req.dwgSamples = {refDwg};
    req.docxSamples = {refDocx};
    req.xlsxSamples = {refXlsx};
    req.repositoryRoot = repoRoot;
    req.activateSnapshot = true;

    const AiOrgTemplateExtractResult extRes = AiOrgTemplateExtractor::extractAndBuildPack(req);
    QVERIFY2(extRes.ok, qPrintable(extRes.errorMessage));
    QVERIFY2(extRes.validation.ok, qPrintable(extRes.validation.errorMessage));
    QVERIFY2(extRes.activation.ok, qPrintable(extRes.activation.errorMessage));

    // Independently validate via AiStandardsPackManager
    AiStandardsPackManager mgr(repoRoot);
    const AiStandardsPackValidationResult vCheck = AiStandardsPackManager::validatePackDirectory(extRes.packDirectory);
    QVERIFY2(vCheck.ok, qPrintable(vCheck.errorMessage));
    const AiStandardsSnapshotLoadResult snap = mgr.openRuntimeSnapshot();
    QVERIFY2(snap.ok && snap.snapshot.containsPack(QStringLiteral("org.kb-promstroy")), qPrintable(snap.errorMessage));

    // 3. Audit conforming files -> compliant == true
    const AiOrgAuditResult audDwgOk = AiOrgTemplateExtractor::auditAgainstOrgPack(refDwg, vCheck.descriptor);
    QVERIFY2(audDwgOk.ok && audDwgOk.compliant, qPrintable(QJsonDocument(audDwgOk.toJson()).toJson()));

    const AiOrgAuditResult audDocxOk = AiOrgTemplateExtractor::auditAgainstOrgPack(refDocx, vCheck.descriptor);
    QVERIFY2(audDocxOk.ok && audDocxOk.compliant, qPrintable(QJsonDocument(audDocxOk.toJson()).toJson()));

    const AiOrgAuditResult audXlsxOk = AiOrgTemplateExtractor::auditAgainstOrgPack(refXlsx, vCheck.descriptor);
    QVERIFY2(audXlsxOk.ok && audXlsxOk.compliant, qPrintable(QJsonDocument(audXlsxOk.toJson()).toJson()));

    // 4. Audit violating DWG (rogue layer + missing title block) -> compliant == false with specific violation codes
    const QString badDwg = tmp.filePath(QStringLiteral("bad_org.dwg"));
    const QJsonObject badDwgBuild = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), badDwg},
        {QStringLiteral("render_preview"), false},
        {QStringLiteral("layers"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("ROGUE_UNAPPROVED_LAYER")}, {QStringLiteral("color"), 1}}
        }},
        {QStringLiteral("entities"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("layer"), QStringLiteral("ROGUE_UNAPPROVED_LAYER")},
                        {QStringLiteral("p1"), QJsonArray{0, 0}}, {QStringLiteral("p2"), QJsonArray{50, 0}}}
        }}
    });
    QVERIFY(badDwgBuild.value(QStringLiteral("ok")).toBool());

    const AiOrgAuditResult audDwgBad = AiOrgTemplateExtractor::auditAgainstOrgPack(badDwg, vCheck.descriptor);
    QVERIFY(audDwgBad.ok);
    QVERIFY(!audDwgBad.compliant);
    bool foundLayerViol = false;
    bool foundTbViol = false;
    for (const auto& v : audDwgBad.violations) {
        if (v.code == QStringLiteral("unauthorized_layer")) foundLayerViol = true;
        if (v.code == QStringLiteral("missing_title_block")) foundTbViol = true;
    }
    QVERIFY2(foundLayerViol, qPrintable(QJsonDocument(audDwgBad.toJson()).toJson()));
    QVERIFY2(foundTbViol, qPrintable(QJsonDocument(audDwgBad.toJson()).toJson()));

    // 5. Audit violating XLSX (missing required corporate specification columns) -> compliant == false
    const QString badXlsx = tmp.filePath(QStringLiteral("bad_org.xlsx"));
    const QJsonObject badXlsxBuild = AiExcelProEngine::buildExcelPro(QJsonObject{
        {QStringLiteral("output_path"), badXlsx},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), QStringLiteral("Черновик")},
                {QStringLiteral("headers"), QJsonArray{QStringLiteral("Заметка"), QStringLiteral("Сумма")}},
                {QStringLiteral("rows"), QJsonArray{QJsonArray{QStringLiteral("Тест"), 42}}}
            }
        }}
    });
    QVERIFY(badXlsxBuild.value(QStringLiteral("ok")).toBool());

    const AiOrgAuditResult audXlsxBad = AiOrgTemplateExtractor::auditAgainstOrgPack(badXlsx, vCheck.descriptor);
    QVERIFY(audXlsxBad.ok);
    QVERIFY(!audXlsxBad.compliant);
    bool foundColViol = false;
    for (const auto& v : audXlsxBad.violations) {
        if (v.code == QStringLiteral("missing_required_column")) foundColViol = true;
    }
    QVERIFY2(foundColViol, qPrintable(QJsonDocument(audXlsxBad.toJson()).toJson()));
}

void TestAiSystemSolversAndSchematics::testEndToEndElectricalCalcToDwgSchematicAndPreview()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const AiCalcResult calc = AiCalcRegistry::execute(QStringLiteral("electrical_distribution_tree"), QJsonObject{
        {QStringLiteral("source"), QJsonObject{
            {QStringLiteral("id"), QStringLiteral("TP1")},
            {QStringLiteral("name"), QStringLiteral("ТП-1 400 кВА")},
            {QStringLiteral("transformer_kva"), 400.0},
            {QStringLiteral("uk_pct"), 4.5}
        }},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("GRSH")}, {QStringLiteral("parent"), QStringLiteral("TP1")}, {QStringLiteral("kind"), QStringLiteral("panel")},
                        {QStringLiteral("name"), QStringLiteral("ГРЩ")}, {QStringLiteral("ks"), 0.85}, {QStringLiteral("length_m"), 15.0}, {QStringLiteral("phases"), 3}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("G1")}, {QStringLiteral("parent"), QStringLiteral("GRSH")}, {QStringLiteral("kind"), QStringLiteral("load")},
                        {QStringLiteral("name"), QStringLiteral("Освещение")}, {QStringLiteral("P_kw"), 4.0}, {QStringLiteral("phases"), 1}, {QStringLiteral("length_m"), 25.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("G2")}, {QStringLiteral("parent"), QStringLiteral("GRSH")}, {QStringLiteral("kind"), QStringLiteral("load")},
                        {QStringLiteral("name"), QStringLiteral("Насос Н1")}, {QStringLiteral("P_kw"), 11.0}, {QStringLiteral("phases"), 3}, {QStringLiteral("length_m"), 30.0}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("G3")}, {QStringLiteral("parent"), QStringLiteral("GRSH")}, {QStringLiteral("kind"), QStringLiteral("load")},
                        {QStringLiteral("name"), QStringLiteral("Вентилятор В1")}, {QStringLiteral("P_kw"), 7.5}, {QStringLiteral("phases"), 3}, {QStringLiteral("length_m"), 35.0}}
        }}
    });
    QVERIFY2(calc.ok, qPrintable(calc.errorMessage));

    // Pass schematic_graph DIRECTLY into AiDwgEngine::buildDwgDrawing with NO manual JSON editing!
    const QString outDwg = tmp.filePath(QStringLiteral("eom_from_calc.dwg"));
    const QJsonObject buildRes = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), outDwg},
        {QStringLiteral("schematic_graph"), calc.details.value(QStringLiteral("schematic_graph")).toObject()},
        {QStringLiteral("render_preview"), true}
    });
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(buildRes).toJson()));
    QVERIFY(QFileInfo::exists(outDwg));

    const QJsonObject rObj = buildRes.value(QStringLiteral("result")).toObject();
    const QJsonObject sgSum = rObj.value(QStringLiteral("schematic_graph_summary")).toObject();
    QVERIFY(sgSum.value(QStringLiteral("nodes_placed")).toInt() >= 6);
    QCOMPARE(sgSum.value(QStringLiteral("wire_symbol_intersections")).toInt(), 0);
    // Verify PNG preview was generated
    const QJsonArray imgs = rObj.value(QStringLiteral("rendered_images")).toArray();
    QVERIFY2(!imgs.isEmpty(), qPrintable(QJsonDocument(rObj).toJson()));
    const QString pngPath = imgs.at(0).toObject().value(QStringLiteral("image_path")).toString();
    QVERIFY2(!pngPath.isEmpty() && QFileInfo::exists(pngPath), qPrintable(QJsonDocument(imgs).toJson()));

    // Re-read generated DWG through AiDwgEngine::inspectDwg
    const QJsonObject insp = AiDwgEngine::inspectDwg(QJsonObject{{QStringLiteral("file_path"), outDwg}});
    QVERIFY2(insp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(insp).toJson()));
    QVERIFY(insp.value(QStringLiteral("result")).toObject().value(QStringLiteral("texts")).toArray().size() >= 6);
}

void TestAiSystemSolversAndSchematics::testEndToEndFeaCalcToDwgDiagramsAndPreview()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const AiCalcResult fea = AiCalcRegistry::execute(QStringLiteral("frame_beam_2d_3d_fea"), QJsonObject{
        {QStringLiteral("dimension"), QStringLiteral("2d")},
        {QStringLiteral("nodes"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N1")}, {QStringLiteral("x"), 0.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("pinned")}},
            QJsonObject{{QStringLiteral("id"), QStringLiteral("N2")}, {QStringLiteral("x"), 6.0}, {QStringLiteral("y"), 0.0}, {QStringLiteral("support"), QStringLiteral("roller")}}
        }},
        {QStringLiteral("members"), QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("B1")}, {QStringLiteral("start"), QStringLiteral("N1")}, {QStringLiteral("end"), QStringLiteral("N2")},
                        {QStringLiteral("profile"), QStringLiteral("IPE 300")}, {QStringLiteral("qy_kn_m"), -12.0}}
        }}
    });
    QVERIFY2(fea.ok, qPrintable(fea.errorMessage));

    // Pass cad_diagrams DIRECTLY into AiDwgEngine::buildDwgDrawing with NO manual JSON editing!
    const QString outDwg = tmp.filePath(QStringLiteral("fea_diagrams.dwg"));
    const QJsonObject buildRes = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), outDwg},
        {QStringLiteral("cad_diagrams"), fea.details.value(QStringLiteral("cad_diagrams")).toObject()},
        {QStringLiteral("render_preview"), true}
    });
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(buildRes).toJson()));
    QVERIFY(QFileInfo::exists(outDwg));

    const QJsonObject rObj = buildRes.value(QStringLiteral("result")).toObject();
    const QJsonArray imgs = rObj.value(QStringLiteral("rendered_images")).toArray();
    QVERIFY2(!imgs.isEmpty(), qPrintable(QJsonDocument(rObj).toJson()));
    const QString pngPath = imgs.at(0).toObject().value(QStringLiteral("image_path")).toString();
    QVERIFY2(!pngPath.isEmpty() && QFileInfo::exists(pngPath), qPrintable(QJsonDocument(imgs).toJson()));

    // Re-read generated DWG through AiDwgEngine::inspectDwg and verify structural diagram layers exist
    const QJsonObject insp = AiDwgEngine::inspectDwg(QJsonObject{{QStringLiteral("file_path"), outDwg}});
    QVERIFY2(insp.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(insp).toJson()));
    const QJsonArray layers = insp.value(QStringLiteral("result")).toObject().value(QStringLiteral("layers")).toArray();
    bool hasMomentLayer = false;
    for (const auto& lv : layers) {
        if (lv.toObject().value(QStringLiteral("name")).toString() == QStringLiteral("КР_Эпюра_M")) {
            hasMomentLayer = true;
        }
    }
    QVERIFY2(hasMomentLayer, qPrintable(QJsonDocument(layers).toJson()));
}

void TestAiSystemSolversAndSchematics::testEndToEndPidSchematicToDwgAndOrgStandardAudit()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());

    const QString pidDwg = tmp.filePath(QStringLiteral("pid_station.dwg"));
    const QJsonObject buildRes = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), pidDwg},
        {QStringLiteral("standard_profile"), QStringLiteral("RU_GOST")},
        {QStringLiteral("scale"), QStringLiteral("1:1")},
        {QStringLiteral("render_preview"), false},
        {QStringLiteral("schematic_graph"), QJsonObject{
            {QStringLiteral("discipline"), QStringLiteral("pid")},
            {QStringLiteral("layout_mode"), QStringLiteral("left_right")},
            {QStringLiteral("title"), QStringLiteral("Технологическая схема насосной станции")},
            {QStringLiteral("nodes"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("T1")}, {QStringLiteral("symbol"), QStringLiteral("tank")}, {QStringLiteral("tag"), QStringLiteral("Е-1")}, {QStringLiteral("label"), QStringLiteral("10м3")}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("V1")}, {QStringLiteral("symbol"), QStringLiteral("valve_gate")}, {QStringLiteral("tag"), QStringLiteral("ЗД-1")}, {QStringLiteral("label"), QStringLiteral("Ду100")}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("F1")}, {QStringLiteral("symbol"), QStringLiteral("filter")}, {QStringLiteral("tag"), QStringLiteral("Ф-1")}, {QStringLiteral("label"), QStringLiteral("ФС-100")}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("P1")}, {QStringLiteral("symbol"), QStringLiteral("pump")}, {QStringLiteral("tag"), QStringLiteral("Н-1")}, {QStringLiteral("label"), QStringLiteral("Q=25м3/ч")}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("CV1")}, {QStringLiteral("symbol"), QStringLiteral("check_valve")}, {QStringLiteral("tag"), QStringLiteral("КО-1")}, {QStringLiteral("label"), QStringLiteral("Ду100")}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("HX1")}, {QStringLiteral("symbol"), QStringLiteral("heat_exchanger")}, {QStringLiteral("tag"), QStringLiteral("ТО-1")}, {QStringLiteral("label"), QStringLiteral("200кВт")}}
            }},
            {QStringLiteral("connections"), QJsonArray{
                QJsonObject{{QStringLiteral("from"), QStringLiteral("T1.out")}, {QStringLiteral("to"), QStringLiteral("V1.in")}, {QStringLiteral("label"), QStringLiteral("Ду100")}},
                QJsonObject{{QStringLiteral("from"), QStringLiteral("V1.out")}, {QStringLiteral("to"), QStringLiteral("F1.in")}, {QStringLiteral("label"), QStringLiteral("Ду100")}},
                QJsonObject{{QStringLiteral("from"), QStringLiteral("F1.out")}, {QStringLiteral("to"), QStringLiteral("P1.in")}, {QStringLiteral("label"), QStringLiteral("Ду100")}},
                QJsonObject{{QStringLiteral("from"), QStringLiteral("P1.out")}, {QStringLiteral("to"), QStringLiteral("CV1.in")}, {QStringLiteral("label"), QStringLiteral("Ду100")}},
                QJsonObject{{QStringLiteral("from"), QStringLiteral("CV1.out")}, {QStringLiteral("to"), QStringLiteral("HX1.in")}, {QStringLiteral("label"), QStringLiteral("Ду100")}}
            }}
        }},
        {QStringLiteral("gost_sheet"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("Лист 1")},
            {QStringLiteral("format"), QStringLiteral("A3")},
            {QStringLiteral("orientation"), QStringLiteral("landscape")},
            {QStringLiteral("form"), 3},
            {QStringLiteral("organization"), QStringLiteral("АО «Теплоэнергопроект»")},
            {QStringLiteral("code"), QStringLiteral("ТЭП-2026-ТМ-01")},
            {QStringLiteral("drawing_title"), QStringLiteral("Схема насосной станции")}
        }}
    });
    QVERIFY2(buildRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(buildRes).toJson()));

    // Quality check via AiDwgEngine::evaluateDrawingQuality
    const QJsonObject qRes = AiDwgEngine::evaluateDrawingQuality(pidDwg);
    QVERIFY2(qRes.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(qRes).toJson()));
    const QJsonObject qObj = qRes.value(QStringLiteral("result")).toObject();
    QVERIFY2(qObj.value(QStringLiteral("score")).toInt() >= 80, qPrintable(QJsonDocument(qObj).toJson()));
    QCOMPARE(qObj.value(QStringLiteral("text_overlaps")).toInt(), 0);
    QCOMPARE(qObj.value(QStringLiteral("paper_space_collisions")).toInt(), 0);

    // Extract corporate standard pack from the reference P&ID sheet & audit
    AiOrgTemplateExtractRequest extReq;
    extReq.packId = QStringLiteral("org.teploenergoproekt");
    extReq.version = QStringLiteral("1.0.0");
    extReq.organizationName = QStringLiteral("АО «Теплоэнергопроект»");
    extReq.dwgSamples = {pidDwg};
    extReq.repositoryRoot = tmp.filePath(QStringLiteral("pid_repo"));
    extReq.activateSnapshot = true;

    const AiOrgTemplateExtractResult ext = AiOrgTemplateExtractor::extractAndBuildPack(extReq);
    QVERIFY2(ext.ok && ext.validation.ok && ext.activation.ok, qPrintable(ext.errorMessage));

    const AiOrgAuditResult okAud = AiOrgTemplateExtractor::auditAgainstOrgPack(pidDwg, ext.validation.descriptor);
    QVERIFY2(okAud.ok && okAud.compliant, qPrintable(QJsonDocument(okAud.toJson()).toJson()));
}

QTEST_MAIN(TestAiSystemSolversAndSchematics)
#include "tst_AiSystemSolversAndSchematics.moc"
