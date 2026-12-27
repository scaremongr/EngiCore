#include <QtTest/QtTest>

#include "AiToolCancellation.h"
#include "engineering/AiCalcRegistry.h"
#include "engineering/AiSystemSolvers.h"

#include <QJsonArray>
#include <QJsonObject>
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

QTEST_MAIN(TestAiSystemSolversAndSchematics)
#include "tst_AiSystemSolversAndSchematics.moc"
