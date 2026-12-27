#include "engineering/AiSystemSolvers.h"

#include "AiToolCancellation.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace
{

constexpr double kPi = 3.14159265358979323846;

double roundDec(double v, int dec)
{
    if (!std::isfinite(v)) return 0.0;
    const double p = std::pow(10.0, dec);
    const double r = std::round(v * p) / p;
    return (std::fabs(r) < 1e-12) ? 0.0 : r;
}

bool readNum(const QJsonObject& obj, const QStringList& keys, double* out)
{
    for (const QString& k : keys) {
        if (!obj.contains(k)) continue;
        const QJsonValue v = obj.value(k);
        if (v.isDouble()) {
            const double d = v.toDouble();
            if (std::isfinite(d)) {
                *out = d;
                return true;
            }
        } else if (v.isString()) {
            bool ok = false;
            const double d = v.toString().trimmed().replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
            if (ok && std::isfinite(d)) {
                *out = d;
                return true;
            }
        }
    }
    return false;
}

AiCalcResult makeFail(AiCalcStatus status,
                      const AiCalcProcedureMeta& meta,
                      const QString& profileId,
                      const QString& msg,
                      const QStringList& missing = {})
{
    AiCalcResult r;
    r.ok = false;
    r.status = status;
    r.procedureId = meta.id;
    r.procedureVersion = meta.version;
    r.calcProfileId = profileId;
    r.methodologySource = meta.methodologySource;
    r.roundingRule = meta.roundingRule;
    r.isPreliminary = meta.isPreliminary;
    r.applicabilityDisclaimer = meta.applicabilityDisclaimer;
    r.missingInputs = missing;
    r.errorMessage = msg;
    if (status == AiCalcStatus::Cancelled) {
        r.details.insert(QStringLiteral("cancelled"), true);
    }
    return r;
}

AiCalcProcedureMeta metaFrameBeamFea()
{
    return AiCalcProcedureMeta{
        QStringLiteral("frame_beam_2d_3d_fea"),
        QStringLiteral("1.0.0"),
        QStringLiteral("2D/3D стержневой МКЭ (рамы, неразрезные балки, фермы, ступенчатые валы) с автоподбором профиля и эпюрами N, Q, M"),
        QStringLiteral("Метод перемещений (МКЭ Эйлера-Бернулли, 3/6 DOF на узел), СП 16.13330 / EN 1993 / AISC 360"),
        QStringLiteral("forces_kn:3dp; moments_knm:3dp; disp_mm:4dp; stress_mpa:2dp; util:3dp"),
        {QStringLiteral("nodes"), QStringLiteral("members")},
        {QStringLiteral("dimension"), QStringLiteral("nodal_loads"), QStringLiteral("member_loads"),
         QStringLiteral("auto_select_section"), QStringLiteral("catalog"), QStringLiteral("profile_family"),
         QStringLiteral("deflection_limit_ratio"), QStringLiteral("Ry_mpa"), QStringLiteral("E_gpa"), QStringLiteral("G_gpa")},
        QStringLiteral("Checks global equilibrium sum(F)=0, sum(M)=0, rejects mechanisms and zero sections, outputs 21-point N/Qy/Qz/Mx/My/Mz diagrams and build_dwg cad_diagrams.")
    };
}

AiCalcProcedureMeta metaMechanicalToleranceChain()
{
    return AiCalcProcedureMeta{
        QStringLiteral("mechanical_tolerance_chain"),
        QStringLiteral("1.0.0"),
        QStringLiteral("Расчёт линейных размерных цепей (max-min и RSS 3σ, прямая/обратная задачи) и допусков/посадок ISO 286 / ГОСТ 25346-25347"),
        QStringLiteral("ГОСТ 16319 / РД 50-635-87 / ISO 286-1:2010 / ISO 286-2:2010 / ГОСТ 25346-2013 / ГОСТ 25347-2013"),
        QStringLiteral("deviations_um:1dp; mm:4dp"),
        {QStringLiteral("links|fit|nominal_mm+hole_class/shaft_class")},
        {QStringLiteral("mode"), QStringLiteral("risk_pct"), QStringLiteral("t_sigma"), QStringLiteral("target_tolerance_mm"),
         QStringLiteral("nominal_mm"), QStringLiteral("hole_class"), QStringLiteral("shaft_class"), QStringLiteral("fit")},
        QStringLiteral("ISO 286-1/2 nominal range [1, 3150] mm, grades IT01..IT18, fundamental deviations A..ZC and a..zc.")
    };
}

AiCalcProcedureMeta metaHydraulicDuctNetwork()
{
    return AiCalcProcedureMeta{
        QStringLiteral("hydraulic_duct_network_solver"),
        QStringLiteral("1.0.0"),
        QStringLiteral("Сетевой гидравлический/аэродинамический расчёт разветвлённых и кольцевых сетей (Дарси-Вейсбах, Харди-Кросс, балансировка, рабочая точка насоса/вентилятора)"),
        QStringLiteral("СП 30.13330 / СП 60.13330 (Дарси-Вейсбах / Альтшуль / Харди-Кросс)"),
        QStringLiteral("flow:3dp; velocity:3dp; dp_pa:1dp; power_kw:3dp"),
        {QStringLiteral("nodes"), QStringLiteral("branches")},
        {QStringLiteral("medium"), QStringLiteral("fluid_temp_c"), QStringLiteral("glycol_pct"), QStringLiteral("auto_size"),
         QStringLiteral("max_velocity_ms"), QStringLiteral("max_unit_loss_pa_m"), QStringLiteral("pump_efficiency"), QStringLiteral("reserve_head_factor")},
        QStringLiteral("Supports branched trees & looped rings (Hardy-Cross convergence), water/glycol/air, round/rectangular ducts, balancing valve Kv & orifice zeta, pump/fan operating point.")
    };
}

AiCalcProcedureMeta metaElectricalDistributionTree()
{
    return AiCalcProcedureMeta{
        QStringLiteral("electrical_distribution_tree"),
        QStringLiteral("1.0.0"),
        QStringLiteral("Многоуровневый расчёт дерева электроснабжения (ТП → ГРЩ → щиты → потребители: P/Q/S/Ib, ΔU%, Ik3/Ik1, селективность, schematic_graph)"),
        QStringLiteral("СП 256.1325800 / ПУЭ-7 / ГОСТ Р 50571 / IEC 60909"),
        QStringLiteral("power:2dp; current_a:2dp; ik_ka:3dp; dU_pct:2dp"),
        {QStringLiteral("source"), QStringLiteral("nodes")},
        {QStringLiteral("max_voltage_drop_pct"), QStringLiteral("temp_c"), QStringLiteral("standard_profile")},
        QStringLiteral("Aggregates loads bottom-up with kd/ks, checks Ib<=In<=Iz, cumulative dU%, Ik3/Ik1 trip sensitivity, upstream-downstream selectivity, emits build_dwg schematic_graph.")
    };
}

// ============================================================================
// PART 1: 2D/3D DIRECT STIFFNESS FEA SOLVER (frame_beam_2d_3d_fea)
// ============================================================================

struct SteelSection
{
    QString designation;
    QString catalog; // gost | en | aisc
    QString family;  // i_beam | channel | tube | ipe | hea | heb | w
    double hMm = 0.0;
    double bMm = 0.0;
    double twMm = 0.0;
    double tfMm = 0.0;
    double areaCm2 = 0.0;
    double izCm4 = 0.0;
    double wzCm3 = 0.0;
    double iyCm4 = 0.0;
    double wyCm3 = 0.0;
    double jCm4 = 0.0;
    double awCm2 = 0.0;
    double massKgM = 0.0;
};

const std::vector<SteelSection>& steelCatalog()
{
    static const std::vector<SteelSection> cat = {
        // GOST I-beams (СТО АСЧМ 20-93 / ГОСТ Р 57837)
        {QStringLiteral("10Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 100, 55, 4.1, 5.7, 10.3, 171, 34.2, 15.9, 5.8, 1.0, 4.1, 8.1},
        {QStringLiteral("12Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 117.6, 64, 3.8, 5.1, 11.0, 257, 43.8, 22.4, 7.0, 0.9, 4.5, 8.7},
        {QStringLiteral("14Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 137.4, 73, 3.8, 5.6, 13.4, 435, 63.3, 36.4, 10.0, 1.3, 5.2, 10.5},
        {QStringLiteral("16Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 157, 82, 4.0, 5.9, 16.2, 689, 87.8, 54.4, 13.3, 1.8, 6.3, 12.7},
        {QStringLiteral("18Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 177, 91, 4.3, 6.5, 19.6, 1063, 120.1, 81.9, 18.0, 2.7, 7.6, 15.4},
        {QStringLiteral("20Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 200, 100, 5.6, 8.0, 27.2, 1844, 184.4, 134, 26.8, 5.6, 11.2, 21.3},
        {QStringLiteral("23Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 230, 110, 5.6, 9.0, 32.9, 2970, 258, 200, 36.4, 8.3, 12.9, 25.8},
        {QStringLiteral("25Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 248, 124, 5.0, 8.0, 32.7, 3453, 278.5, 255, 41.1, 6.9, 12.4, 25.7},
        {QStringLiteral("25Б2"), QStringLiteral("gost"), QStringLiteral("i_beam"), 250, 125, 6.0, 9.0, 37.7, 3980, 318.4, 293, 46.9, 10.1, 15.0, 29.6},
        {QStringLiteral("30Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 296, 149, 5.5, 8.0, 41.9, 6320, 427, 442, 59.3, 9.5, 16.3, 32.9},
        {QStringLiteral("30Б2"), QStringLiteral("gost"), QStringLiteral("i_beam"), 299, 149, 6.0, 9.5, 46.8, 7200, 481.6, 524, 70.3, 13.7, 17.9, 36.7},
        {QStringLiteral("35Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 346, 174, 6.0, 9.0, 52.7, 11120, 642.8, 792, 91.0, 14.3, 20.8, 41.4},
        {QStringLiteral("35Б2"), QStringLiteral("gost"), QStringLiteral("i_beam"), 350, 175, 7.0, 11.0, 63.1, 13560, 774.9, 984, 112.5, 24.5, 24.5, 49.6},
        {QStringLiteral("40Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 396, 199, 7.0, 11.0, 72.2, 20020, 1011, 1447, 145.4, 29.0, 27.7, 56.6},
        {QStringLiteral("40Б2"), QStringLiteral("gost"), QStringLiteral("i_beam"), 400, 200, 8.0, 13.0, 84.1, 23720, 1186, 1736, 173.6, 46.2, 32.0, 66.0},
        {QStringLiteral("45Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 446, 199, 8.0, 12.0, 84.3, 28700, 1287, 1580, 158.8, 39.5, 35.7, 66.2},
        {QStringLiteral("50Б1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 496, 199, 9.0, 14.0, 93.0, 39727, 1602, 1844, 185.3, 58.0, 44.6, 73.0},
        {QStringLiteral("50Б2"), QStringLiteral("gost"), QStringLiteral("i_beam"), 500, 200, 10.0, 16.0, 103.4, 44780, 1791, 2140, 214.0, 82.0, 50.0, 81.2},
        // GOST Wide-flange (Ш)
        {QStringLiteral("20Ш1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 193, 150, 6.0, 9.0, 39.0, 2652, 274.8, 507, 67.6, 11.2, 11.6, 30.6},
        {QStringLiteral("25Ш1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 244, 175, 7.0, 11.0, 56.2, 6040, 495.1, 984, 112.5, 23.0, 17.1, 44.1},
        {QStringLiteral("30Ш1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 294, 200, 8.0, 12.0, 72.3, 11300, 768.7, 1600, 160.0, 35.0, 23.5, 56.8},
        {QStringLiteral("35Ш1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 338, 250, 9.0, 13.0, 95.7, 19660, 1163, 3387, 271.0, 55.0, 30.4, 75.1},
        {QStringLiteral("40Ш1"), QStringLiteral("gost"), QStringLiteral("i_beam"), 388, 300, 9.5, 14.0, 122.4, 33700, 1737, 6300, 420.0, 82.0, 36.9, 96.1},
        // GOST Channels (ГОСТ 8240)
        {QStringLiteral("10П"), QStringLiteral("gost"), QStringLiteral("channel"), 100, 46, 4.5, 7.6, 10.9, 174, 34.8, 20.4, 6.5, 1.9, 4.5, 8.59},
        {QStringLiteral("12П"), QStringLiteral("gost"), QStringLiteral("channel"), 120, 52, 4.8, 7.8, 13.3, 304, 50.6, 31.2, 8.5, 2.4, 5.8, 10.4},
        {QStringLiteral("14П"), QStringLiteral("gost"), QStringLiteral("channel"), 140, 58, 4.9, 8.1, 15.6, 491, 70.2, 45.4, 11.0, 3.0, 6.9, 12.3},
        {QStringLiteral("16П"), QStringLiteral("gost"), QStringLiteral("channel"), 160, 64, 5.0, 8.4, 18.1, 747, 93.4, 63.3, 13.8, 3.8, 8.0, 14.2},
        {QStringLiteral("18П"), QStringLiteral("gost"), QStringLiteral("channel"), 180, 70, 5.1, 8.7, 20.7, 1090, 121, 86.0, 17.0, 4.6, 9.2, 16.3},
        {QStringLiteral("20П"), QStringLiteral("gost"), QStringLiteral("channel"), 200, 76, 5.2, 9.0, 23.4, 1520, 152, 113, 20.5, 5.7, 10.4, 18.4},
        {QStringLiteral("24П"), QStringLiteral("gost"), QStringLiteral("channel"), 240, 90, 5.6, 10.0, 30.6, 2900, 242, 208, 31.6, 9.0, 13.4, 24.0},
        {QStringLiteral("30П"), QStringLiteral("gost"), QStringLiteral("channel"), 300, 100, 6.5, 11.0, 40.5, 5810, 387, 327, 43.6, 14.5, 19.5, 31.8},
        // GOST Square Tubes (ГОСТ 30245)
        {QStringLiteral("60x4"), QStringLiteral("gost"), QStringLiteral("tube"), 60, 60, 4.0, 4.0, 8.96, 47.4, 15.8, 47.4, 15.8, 72.0, 4.8, 7.03},
        {QStringLiteral("80x4"), QStringLiteral("gost"), QStringLiteral("tube"), 80, 80, 4.0, 4.0, 12.16, 117.0, 29.2, 117.0, 29.2, 176.0, 6.4, 9.55},
        {QStringLiteral("100x5"), QStringLiteral("gost"), QStringLiteral("tube"), 100, 100, 5.0, 5.0, 18.9, 286.0, 57.2, 286.0, 57.2, 430.0, 10.0, 14.8},
        {QStringLiteral("120x5"), QStringLiteral("gost"), QStringLiteral("tube"), 120, 120, 5.0, 5.0, 22.9, 506.0, 84.3, 506.0, 84.3, 760.0, 12.0, 18.0},
        {QStringLiteral("140x6"), QStringLiteral("gost"), QStringLiteral("tube"), 140, 140, 6.0, 6.0, 32.1, 962.0, 137.4, 962.0, 137.4, 1445.0, 16.8, 25.2},
        {QStringLiteral("160x6"), QStringLiteral("gost"), QStringLiteral("tube"), 160, 160, 6.0, 6.0, 36.9, 1456.0, 182.0, 1456.0, 182.0, 2180.0, 19.2, 29.0},
        {QStringLiteral("200x8"), QStringLiteral("gost"), QStringLiteral("tube"), 200, 200, 8.0, 8.0, 61.3, 3770.0, 377.0, 3770.0, 377.0, 5650.0, 32.0, 48.1},
        // EN IPE (EN 10365)
        {QStringLiteral("IPE 100"), QStringLiteral("en"), QStringLiteral("ipe"), 100, 55, 4.1, 5.7, 10.3, 171, 34.2, 15.9, 5.79, 1.2, 5.08, 8.1},
        {QStringLiteral("IPE 120"), QStringLiteral("en"), QStringLiteral("ipe"), 120, 64, 4.4, 6.3, 13.2, 318, 53.0, 27.7, 8.65, 1.74, 6.31, 10.4},
        {QStringLiteral("IPE 140"), QStringLiteral("en"), QStringLiteral("ipe"), 140, 73, 4.7, 6.9, 16.4, 541, 77.3, 44.9, 12.3, 2.45, 7.64, 12.9},
        {QStringLiteral("IPE 160"), QStringLiteral("en"), QStringLiteral("ipe"), 160, 82, 5.0, 7.4, 20.1, 869, 109, 68.3, 16.7, 3.60, 9.66, 15.8},
        {QStringLiteral("IPE 180"), QStringLiteral("en"), QStringLiteral("ipe"), 180, 91, 5.3, 8.0, 23.9, 1317, 146, 101, 22.2, 4.79, 11.3, 18.8},
        {QStringLiteral("IPE 200"), QStringLiteral("en"), QStringLiteral("ipe"), 200, 100, 5.6, 8.5, 28.5, 1943, 194, 142, 28.5, 6.98, 14.0, 22.4},
        {QStringLiteral("IPE 220"), QStringLiteral("en"), QStringLiteral("ipe"), 220, 110, 5.9, 9.2, 33.4, 2772, 252, 205, 37.3, 9.07, 15.9, 26.2},
        {QStringLiteral("IPE 240"), QStringLiteral("en"), QStringLiteral("ipe"), 240, 120, 6.2, 9.8, 39.1, 3892, 324, 284, 47.3, 12.9, 19.1, 30.7},
        {QStringLiteral("IPE 270"), QStringLiteral("en"), QStringLiteral("ipe"), 270, 135, 6.6, 10.2, 45.9, 5790, 429, 420, 62.2, 15.9, 22.1, 36.1},
        {QStringLiteral("IPE 300"), QStringLiteral("en"), QStringLiteral("ipe"), 300, 150, 7.1, 10.7, 53.8, 8356, 557, 604, 80.5, 20.1, 25.7, 42.2},
        {QStringLiteral("IPE 330"), QStringLiteral("en"), QStringLiteral("ipe"), 330, 160, 7.5, 11.5, 62.6, 11770, 713, 788, 98.5, 28.2, 30.8, 49.1},
        {QStringLiteral("IPE 360"), QStringLiteral("en"), QStringLiteral("ipe"), 360, 170, 8.0, 12.7, 72.7, 16270, 904, 1043, 123, 37.3, 35.1, 57.1},
        {QStringLiteral("IPE 400"), QStringLiteral("en"), QStringLiteral("ipe"), 400, 180, 8.6, 13.5, 84.5, 23130, 1156, 1318, 146, 51.1, 42.7, 66.3},
        {QStringLiteral("IPE 450"), QStringLiteral("en"), QStringLiteral("ipe"), 450, 190, 9.4, 14.6, 98.8, 33740, 1500, 1676, 176, 66.9, 50.9, 77.6},
        {QStringLiteral("IPE 500"), QStringLiteral("en"), QStringLiteral("ipe"), 500, 200, 10.2, 16.0, 116, 48200, 1928, 2142, 214, 89.3, 59.9, 90.7},
        {QStringLiteral("IPE 550"), QStringLiteral("en"), QStringLiteral("ipe"), 550, 210, 11.1, 17.2, 134, 67120, 2441, 2668, 254, 123.0, 72.3, 106},
        {QStringLiteral("IPE 600"), QStringLiteral("en"), QStringLiteral("ipe"), 600, 220, 12.0, 19.0, 156, 92080, 3069, 3387, 308, 165.0, 83.8, 122},
        // EN HEA / HEB
        {QStringLiteral("HEA 140"), QStringLiteral("en"), QStringLiteral("hea"), 133, 140, 5.5, 8.5, 31.4, 1033, 155, 389, 55.6, 8.1, 10.1, 24.7},
        {QStringLiteral("HEA 200"), QStringLiteral("en"), QStringLiteral("hea"), 190, 200, 6.5, 10.0, 53.8, 3692, 389, 1336, 134, 21.0, 18.1, 42.3},
        {QStringLiteral("HEA 240"), QStringLiteral("en"), QStringLiteral("hea"), 230, 240, 7.5, 12.0, 76.8, 7763, 675, 2769, 231, 41.6, 25.2, 60.3},
        {QStringLiteral("HEA 300"), QStringLiteral("en"), QStringLiteral("hea"), 290, 300, 8.5, 14.0, 112.5, 18260, 1260, 6310, 421, 85.2, 37.3, 88.3},
        {QStringLiteral("HEB 160"), QStringLiteral("en"), QStringLiteral("heb"), 160, 160, 8.0, 13.0, 54.3, 2492, 311, 889, 111, 31.2, 17.6, 42.6},
        {QStringLiteral("HEB 200"), QStringLiteral("en"), QStringLiteral("heb"), 200, 200, 9.0, 15.0, 78.1, 5696, 570, 2003, 200, 59.3, 24.8, 61.3},
        {QStringLiteral("HEB 240"), QStringLiteral("en"), QStringLiteral("heb"), 240, 240, 10.0, 17.0, 106, 11260, 938, 3923, 327, 102.7, 33.2, 83.2},
        {QStringLiteral("HEB 300"), QStringLiteral("en"), QStringLiteral("heb"), 300, 300, 11.0, 19.0, 149, 25170, 1678, 8563, 571, 185.0, 47.4, 117},
        // AISC W-shapes (metric equivalents)
        {QStringLiteral("W8x18"), QStringLiteral("aisc"), QStringLiteral("w"), 207, 133, 5.8, 8.4, 33.9, 2580, 249, 332, 49.8, 7.2, 12.0, 26.8},
        {QStringLiteral("W10x22"), QStringLiteral("aisc"), QStringLiteral("w"), 259, 146, 6.1, 9.1, 41.9, 4910, 379, 474, 65.0, 9.9, 15.8, 32.7},
        {QStringLiteral("W12x26"), QStringLiteral("aisc"), QStringLiteral("w"), 310, 165, 5.8, 9.7, 49.4, 8490, 548, 720, 87.3, 12.5, 18.0, 38.7},
        {QStringLiteral("W12x40"), QStringLiteral("aisc"), QStringLiteral("w"), 302, 203, 7.5, 13.1, 75.5, 12900, 854, 1835, 181, 39.5, 22.7, 59.5},
        {QStringLiteral("W14x30"), QStringLiteral("aisc"), QStringLiteral("w"), 351, 171, 6.9, 9.8, 57.1, 12100, 689, 816, 95.4, 15.8, 24.2, 44.6},
        {QStringLiteral("W16x36"), QStringLiteral("aisc"), QStringLiteral("w"), 404, 178, 7.5, 10.9, 68.4, 18650, 924, 1020, 115, 22.7, 30.3, 53.6},
        {QStringLiteral("W16x57"), QStringLiteral("aisc"), QStringLiteral("w"), 417, 181, 10.9, 18.2, 108.4, 31550, 1514, 1794, 198, 92.4, 45.4, 84.8},
        {QStringLiteral("W18x40"), QStringLiteral("aisc"), QStringLiteral("w"), 455, 153, 8.0, 13.3, 76.1, 25470, 1120, 795, 104, 33.7, 36.4, 59.5},
        {QStringLiteral("W18x65"), QStringLiteral("aisc"), QStringLiteral("w"), 466, 193, 11.4, 19.1, 123.2, 44540, 1911, 2281, 236, 114.0, 53.1, 96.7},
        {QStringLiteral("W21x50"), QStringLiteral("aisc"), QStringLiteral("w"), 528, 166, 9.7, 13.6, 94.8, 40960, 1551, 1036, 125, 47.4, 51.2, 74.4},
        {QStringLiteral("W24x62"), QStringLiteral("aisc"), QStringLiteral("w"), 603, 179, 10.9, 15.0, 117.4, 64520, 2140, 1436, 160, 71.2, 65.7, 92.3},
        {QStringLiteral("W24x84"), QStringLiteral("aisc"), QStringLiteral("w"), 612, 229, 11.9, 19.6, 159.4, 98650, 3224, 3929, 343, 154.0, 72.8, 125.0}
    };
    return cat;
}

QString normalizeProfileKey(const QString& s)
{
    QString out = s.trimmed().toUpper();
    out.remove(QLatin1Char(' '));
    out.remove(QLatin1Char('-'));
    return out;
}

bool lookupSteelSection(const QString& name, SteelSection* out)
{
    const QString key = normalizeProfileKey(name);
    if (key.isEmpty()) return false;
    for (const SteelSection& sec : steelCatalog()) {
        if (normalizeProfileKey(sec.designation) == key) {
            *out = sec;
            return true;
        }
    }
    return false;
}

// Solve linear system A * x = b using Gaussian elimination with partial pivoting.
// Returns false if singular / mechanism detected.
bool solveLinearSystem(std::vector<std::vector<double>> A,
                       std::vector<double> b,
                       std::vector<double>* xOut,
                       QString* errOut = nullptr)
{
    const int n = static_cast<int>(b.size());
    if (n == 0) {
        xOut->clear();
        return true;
    }
    double maxDiag = 0.0;
    for (int i = 0; i < n; ++i) {
        maxDiag = std::max(maxDiag, std::fabs(A[i][i]));
    }
    if (maxDiag <= 0.0 || !std::isfinite(maxDiag)) {
        if (errOut) *errOut = QStringLiteral("Stiffness matrix has zero diagonal (unrestrained mechanism).");
        return false;
    }
    // Row scaling for better numerical conditioning across translational & rotational DOFs
    std::vector<double> rowScale(n, 1.0);
    for (int i = 0; i < n; ++i) {
        double rm = 0.0;
        for (int j = 0; j < n; ++j) rm = std::max(rm, std::fabs(A[i][j]));
        if (rm <= 1e-18) {
            if (errOut) *errOut = QStringLiteral("Structure is a mechanism / geometrically unstable (zero stiffness row %1).").arg(i);
            return false;
        }
        rowScale[i] = 1.0 / rm;
    }

    for (int col = 0; col < n; ++col) {
        if (AiToolCancellation::isCancelled()) {
            if (errOut) *errOut = QStringLiteral("Cancelled");
            return false;
        }
        int pivot = col;
        double best = std::fabs(A[col][col]) * rowScale[col];
        for (int row = col + 1; row < n; ++row) {
            const double val = std::fabs(A[row][col]) * rowScale[row];
            if (val > best) {
                best = val;
                pivot = row;
            }
        }
        if (!std::isfinite(best) || best < 1e-11) {
            if (errOut) {
                *errOut = QStringLiteral("Structure is a mechanism / geometrically unstable (singular stiffness matrix at DOF %1).").arg(col);
            }
            return false;
        }
        if (pivot != col) {
            std::swap(A[col], A[pivot]);
            std::swap(b[col], b[pivot]);
            std::swap(rowScale[col], rowScale[pivot]);
        }
        const double diag = A[col][col];
        for (int row = col + 1; row < n; ++row) {
            const double factor = A[row][col] / diag;
            if (std::fabs(factor) < 1e-18) continue;
            A[row][col] = 0.0;
            for (int j = col + 1; j < n; ++j) {
                A[row][j] -= factor * A[col][j];
            }
            b[row] -= factor * b[col];
        }
    }

    std::vector<double> x(n, 0.0);
    for (int i = n - 1; i >= 0; --i) {
        double sum = b[i];
        for (int j = i + 1; j < n; ++j) {
            sum -= A[i][j] * x[j];
        }
        x[i] = sum / A[i][i];
        if (!std::isfinite(x[i])) {
            if (errOut) *errOut = QStringLiteral("Numerical instability (non-finite displacement) — structure may be a mechanism.");
            return false;
        }
    }
    *xOut = std::move(x);
    return true;
}

struct FeaNode
{
    QString id;
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    QString support;
    std::array<bool, 6> fixed = {false, false, false, false, false, false};
    std::array<double, 6> spring = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0}; // N/m or N*m/rad
    std::array<double, 6> load = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};   // N or N*m
};

struct FeaPointLoad
{
    double a = 0.0; // m from start node
    double px = 0.0; // N (local)
    double py = 0.0; // N (local)
    double pz = 0.0; // N (local)
    double mx = 0.0; // N*m (local)
    double my = 0.0; // N*m (local)
    double mz = 0.0; // N*m (local)
};

struct FeaMember
{
    QString id;
    int nodeI = -1;
    int nodeJ = -1;
    QString type = QStringLiteral("frame"); // frame | beam | truss | shaft
    QString profileName;
    double E = 210e9;       // Pa
    double G = 81e9;        // Pa
    double alpha = 1.2e-5;  // 1/K
    double RyPa = 240e6;    // Pa
    double A = 0.0;         // m^2
    double Iz = 0.0;        // m^4
    double Iy = 0.0;        // m^4
    double Wz = 0.0;        // m^3
    double Wy = 0.0;        // m^3
    double J = 0.0;         // m^4
    double Wt = 0.0;        // m^3 (torsional section modulus)
    double Aw = 0.0;        // m^2 (shear area)
    double h = 0.2;         // m (section depth for thermal gradient)
    bool releaseI = false;
    bool releaseJ = false;

    // Local distributed loads (N/m): linear from q1 at x=0 to q2 at x=L
    double q1x = 0.0, q2x = 0.0;
    double q1y = 0.0, q2y = 0.0;
    double q1z = 0.0, q2z = 0.0;
    double deltaT = 0.0;     // uniform temperature change (C)
    double deltaTGrad = 0.0; // top - bottom temperature gradient (C)
    std::vector<FeaPointLoad> pointLoads;

    // Computed geometry
    double L = 0.0;
    std::array<double, 3> ex = {1, 0, 0};
    std::array<double, 3> ey = {0, 1, 0};
    std::array<double, 3> ez = {0, 0, 1};
};

void buildMemberAxes(FeaMember& m, const FeaNode& ni, const FeaNode& nj, bool is3d)
{
    const double dx = nj.x - ni.x;
    const double dy = nj.y - ni.y;
    const double dz = is3d ? (nj.z - ni.z) : 0.0;
    m.L = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (m.L <= 1e-12) return;
    m.ex = {dx / m.L, dy / m.L, dz / m.L};
    if (!is3d) {
        m.ey = {-m.ex[1], m.ex[0], 0.0};
        m.ez = {0.0, 0.0, 1.0};
        return;
    }
    // Right-handed 3D local basis: choose ref = global +Y unless member is nearly vertical along Y
    std::array<double, 3> ref = {0.0, 1.0, 0.0};
    if (std::fabs(m.ex[1]) > 0.99) {
        ref = {0.0, 0.0, 1.0};
    }
    // ez = normalize(ex x ref)
    std::array<double, 3> cz = {
        m.ex[1] * ref[2] - m.ex[2] * ref[1],
        m.ex[2] * ref[0] - m.ex[0] * ref[2],
        m.ex[0] * ref[1] - m.ex[1] * ref[0]
    };
    const double nz = std::sqrt(cz[0] * cz[0] + cz[1] * cz[1] + cz[2] * cz[2]);
    m.ez = {cz[0] / nz, cz[1] / nz, cz[2] / nz};
    // ey = ez x ex
    m.ey = {
        m.ez[1] * m.ex[2] - m.ez[2] * m.ex[1],
        m.ez[2] * m.ex[0] - m.ez[0] * m.ex[2],
        m.ez[0] * m.ex[1] - m.ez[1] * m.ex[0]
    };
}

// Local 2D (6x6) or 3D (12x12) element stiffness matrix & fixed-end equivalent nodal load vector
// Convention: f_eq is the equivalent nodal load vector added to RHS of K * u = F.
// Element end forces on member are f_local = k_local * u_local - f_eq.
void buildLocalElement(const FeaMember& m,
                       bool is3d,
                       std::vector<std::vector<double>>& kLoc,
                       std::vector<double>& fEqLoc,
                       std::vector<int>& releasedIdx)
{
    const int nd = is3d ? 12 : 6;
    kLoc.assign(nd, std::vector<double>(nd, 0.0));
    fEqLoc.assign(nd, 0.0);
    releasedIdx.clear();

    const double L = m.L;
    const double L2 = L * L;
    const double L3 = L2 * L;
    const double eaL = m.E * m.A / L;

    if (!is3d) {
        // 2D DOFs: 0:uxi, 1:uyi, 2:rzi, 3:uxj, 4:uyj, 5:rzj
        kLoc[0][0] = eaL;  kLoc[0][3] = -eaL;
        kLoc[3][0] = -eaL; kLoc[3][3] = eaL;

        const bool pureTruss = (m.type == QStringLiteral("truss"))
            && std::fabs(m.q1y) < 1e-12 && std::fabs(m.q2y) < 1e-12 && m.pointLoads.empty()
            && std::fabs(m.deltaTGrad) < 1e-12;

        if (!pureTruss && m.Iz > 0.0) {
            const double ei = m.E * m.Iz;
            const double c1 = 12.0 * ei / L3;
            const double c2 = 6.0 * ei / L2;
            const double c3 = 4.0 * ei / L;
            const double c4 = 2.0 * ei / L;

            kLoc[1][1] = c1;  kLoc[1][2] = c2;  kLoc[1][4] = -c1; kLoc[1][5] = c2;
            kLoc[2][1] = c2;  kLoc[2][2] = c3;  kLoc[2][4] = -c2; kLoc[2][5] = c4;
            kLoc[4][1] = -c1; kLoc[4][2] = -c2; kLoc[4][4] = c1;  kLoc[4][5] = -c2;
            kLoc[5][1] = c2;  kLoc[5][2] = c4;  kLoc[5][4] = -c2; kLoc[5][5] = c3;

            if (m.releaseI || m.type == QStringLiteral("truss")) releasedIdx.push_back(2);
            if (m.releaseJ || m.type == QStringLiteral("truss")) releasedIdx.push_back(5);
        }

        // Distributed loads (local X & Y)
        fEqLoc[0] += L * (2.0 * m.q1x + m.q2x) / 6.0;
        fEqLoc[3] += L * (m.q1x + 2.0 * m.q2x) / 6.0;
        fEqLoc[1] += L * (7.0 * m.q1y + 3.0 * m.q2y) / 20.0;
        fEqLoc[2] += L2 * (3.0 * m.q1y + 2.0 * m.q2y) / 60.0;
        fEqLoc[4] += L * (3.0 * m.q1y + 7.0 * m.q2y) / 20.0;
        fEqLoc[5] += -L2 * (2.0 * m.q1y + 3.0 * m.q2y) / 60.0;

        // Point loads along member
        for (const FeaPointLoad& pl : m.pointLoads) {
            const double a = std::clamp(pl.a, 0.0, L);
            const double b = L - a;
            fEqLoc[0] += pl.px * (b / L);
            fEqLoc[3] += pl.px * (a / L);
            fEqLoc[1] += pl.py * (b * b * (3.0 * a + b)) / L3;
            fEqLoc[2] += pl.py * (a * b * b) / L2;
            fEqLoc[4] += pl.py * (a * a * (a + 3.0 * b)) / L3;
            fEqLoc[5] += -pl.py * (a * a * b) / L2;
            // Point moment mz
            fEqLoc[1] += -6.0 * pl.mz * a * b / L3;
            fEqLoc[2] += pl.mz * b * (b - 2.0 * a) / L2;
            fEqLoc[4] += 6.0 * pl.mz * a * b / L3;
            fEqLoc[5] += pl.mz * a * (a - 2.0 * b) / L2;
        }

        // Thermal uniform + gradient
        if (std::fabs(m.deltaT) > 1e-12) {
            const double nTh = m.E * m.A * m.alpha * m.deltaT;
            fEqLoc[0] += -nTh;
            fEqLoc[3] += nTh;
        }
        if (std::fabs(m.deltaTGrad) > 1e-12 && m.h > 1e-6 && m.Iz > 0.0) {
            const double mTh = m.E * m.Iz * m.alpha * m.deltaTGrad / m.h;
            fEqLoc[2] += mTh;
            fEqLoc[5] += -mTh;
        }
    } else {
        // 3D DOFs: 0:uxi,1:uyi,2:uzi,3:rxi,4:ryi,5:rzi, 6:uxj,7:uyj,8:uzj,9:rxj,10:ryj,11:rzj
        kLoc[0][0] = eaL;  kLoc[0][6] = -eaL;
        kLoc[6][0] = -eaL; kLoc[6][6] = eaL;

        const bool pureTruss = (m.type == QStringLiteral("truss"))
            && std::fabs(m.q1y) < 1e-12 && std::fabs(m.q2y) < 1e-12
            && std::fabs(m.q1z) < 1e-12 && std::fabs(m.q2z) < 1e-12
            && m.pointLoads.empty();

        if (!pureTruss) {
            // Torsion (rx)
            const double gjL = m.G * std::max(m.J, 1e-12) / L;
            kLoc[3][3] = gjL;  kLoc[3][9] = -gjL;
            kLoc[9][3] = -gjL; kLoc[9][9] = gjL;

            // Bending in XY plane (uy, rz) using Iz
            if (m.Iz > 0.0) {
                const double eiz = m.E * m.Iz;
                const double c1 = 12.0 * eiz / L3;
                const double c2 = 6.0 * eiz / L2;
                const double c3 = 4.0 * eiz / L;
                const double c4 = 2.0 * eiz / L;
                kLoc[1][1] = c1;  kLoc[1][5] = c2;  kLoc[1][7] = -c1; kLoc[1][11] = c2;
                kLoc[5][1] = c2;  kLoc[5][5] = c3;  kLoc[5][7] = -c2; kLoc[5][11] = c4;
                kLoc[7][1] = -c1; kLoc[7][5] = -c2; kLoc[7][7] = c1;  kLoc[7][11] = -c2;
                kLoc[11][1] = c2; kLoc[11][5] = c4; kLoc[11][7] = -c2; kLoc[11][11] = c3;
            }
            // Bending in XZ plane (uz, ry) using Iy (slope duz/dx = -ry)
            if (m.Iy > 0.0) {
                const double eiy = m.E * m.Iy;
                const double d1 = 12.0 * eiy / L3;
                const double d2 = 6.0 * eiy / L2;
                const double d3 = 4.0 * eiy / L;
                const double d4 = 2.0 * eiy / L;
                kLoc[2][2] = d1;   kLoc[2][4] = -d2;  kLoc[2][8] = -d1;  kLoc[2][10] = -d2;
                kLoc[4][2] = -d2;  kLoc[4][4] = d3;   kLoc[4][8] = d2;   kLoc[4][10] = d4;
                kLoc[8][2] = -d1;  kLoc[8][4] = d2;   kLoc[8][8] = d1;   kLoc[8][10] = d2;
                kLoc[10][2] = -d2; kLoc[10][4] = d4;  kLoc[10][8] = d2;  kLoc[10][10] = d3;
            }
            if (m.releaseI || m.type == QStringLiteral("truss")) {
                releasedIdx.push_back(4);
                releasedIdx.push_back(5);
            }
            if (m.releaseJ || m.type == QStringLiteral("truss")) {
                releasedIdx.push_back(10);
                releasedIdx.push_back(11);
            }
        }

        // Distributed loads
        fEqLoc[0] += L * (2.0 * m.q1x + m.q2x) / 6.0;
        fEqLoc[6] += L * (m.q1x + 2.0 * m.q2x) / 6.0;
        fEqLoc[1] += L * (7.0 * m.q1y + 3.0 * m.q2y) / 20.0;
        fEqLoc[5] += L2 * (3.0 * m.q1y + 2.0 * m.q2y) / 60.0;
        fEqLoc[7] += L * (3.0 * m.q1y + 7.0 * m.q2y) / 20.0;
        fEqLoc[11] += -L2 * (2.0 * m.q1y + 3.0 * m.q2y) / 60.0;

        fEqLoc[2] += L * (7.0 * m.q1z + 3.0 * m.q2z) / 20.0;
        fEqLoc[4] += -L2 * (3.0 * m.q1z + 2.0 * m.q2z) / 60.0;
        fEqLoc[8] += L * (3.0 * m.q1z + 7.0 * m.q2z) / 20.0;
        fEqLoc[10] += L2 * (2.0 * m.q1z + 3.0 * m.q2z) / 60.0;

        for (const FeaPointLoad& pl : m.pointLoads) {
            const double a = std::clamp(pl.a, 0.0, L);
            const double b = L - a;
            fEqLoc[0] += pl.px * (b / L);
            fEqLoc[6] += pl.px * (a / L);
            fEqLoc[3] += pl.mx * (b / L);
            fEqLoc[9] += pl.mx * (a / L);

            fEqLoc[1] += pl.py * (b * b * (3.0 * a + b)) / L3;
            fEqLoc[5] += pl.py * (a * b * b) / L2;
            fEqLoc[7] += pl.py * (a * a * (a + 3.0 * b)) / L3;
            fEqLoc[11] += -pl.py * (a * a * b) / L2;

            fEqLoc[2] += pl.pz * (b * b * (3.0 * a + b)) / L3;
            fEqLoc[4] += -pl.pz * (a * b * b) / L2;
            fEqLoc[8] += pl.pz * (a * a * (a + 3.0 * b)) / L3;
            fEqLoc[10] += pl.pz * (a * a * b) / L2;
        }

        if (std::fabs(m.deltaT) > 1e-12) {
            const double nTh = m.E * m.A * m.alpha * m.deltaT;
            fEqLoc[0] += -nTh;
            fEqLoc[6] += nTh;
        }
        if (std::fabs(m.deltaTGrad) > 1e-12 && m.h > 1e-6 && m.Iz > 0.0) {
            const double mTh = m.E * m.Iz * m.alpha * m.deltaTGrad / m.h;
            fEqLoc[5] += mTh;
            fEqLoc[11] += -mTh;
        }
    }
}

// Static condensation of released DOFs on kLoc and fEqLoc
void condenseReleasedDofs(const std::vector<std::vector<double>>& kOrig,
                          const std::vector<double>& fOrig,
                          const std::vector<int>& releasedIdx,
                          std::vector<std::vector<double>>& kCond,
                          std::vector<double>& fCond)
{
    kCond = kOrig;
    fCond = fOrig;
    if (releasedIdx.empty()) return;

    const int n = static_cast<int>(fOrig.size());
    std::vector<bool> isRel(n, false);
    for (int idx : releasedIdx) isRel[idx] = true;
    std::vector<int> kept;
    for (int i = 0; i < n; ++i) {
        if (!isRel[i]) kept.push_back(i);
    }
    const int nr = static_cast<int>(releasedIdx.size());
    const int nc = static_cast<int>(kept.size());
    std::vector<std::vector<double>> kRR(nr, std::vector<double>(nr, 0.0));
    std::vector<double> fR(nr, 0.0);
    for (int a = 0; a < nr; ++a) {
        fR[a] = fOrig[releasedIdx[a]];
        for (int b = 0; b < nr; ++b) {
            kRR[a][b] = kOrig[releasedIdx[a]][releasedIdx[b]];
        }
    }

    // Solve kRR * solF = fR
    std::vector<double> solF;
    if (!solveLinearSystem(kRR, fR, &solF)) return;

    // Solve kRR * col_j = kRC[:, j] for each kept column j
    std::vector<std::vector<double>> invKrc(nc);
    for (int j = 0; j < nc; ++j) {
        std::vector<double> rhs(nr, 0.0);
        for (int a = 0; a < nr; ++a) rhs[a] = kOrig[releasedIdx[a]][kept[j]];
        if (!solveLinearSystem(kRR, rhs, &invKrc[j])) return;
    }

    kCond.assign(n, std::vector<double>(n, 0.0));
    fCond.assign(n, 0.0);
    for (int i = 0; i < nc; ++i) {
        const int ki = kept[i];
        double fVal = fOrig[ki];
        for (int a = 0; a < nr; ++a) {
            fVal -= kOrig[ki][releasedIdx[a]] * solF[a];
        }
        fCond[ki] = fVal;
        for (int j = 0; j < nc; ++j) {
            const int kj = kept[j];
            double kVal = kOrig[ki][kj];
            for (int a = 0; a < nr; ++a) {
                kVal -= kOrig[ki][releasedIdx[a]] * invKrc[j][a];
            }
            kCond[ki][kj] = kVal;
        }
    }
}

std::vector<std::vector<double>> buildTransformMatrix(const FeaMember& m, bool is3d)
{
    const int nd = is3d ? 12 : 6;
    std::vector<std::vector<double>> T(nd, std::vector<double>(nd, 0.0));
    if (!is3d) {
        const double c = m.ex[0];
        const double s = m.ex[1];
        for (int blk = 0; blk < 2; ++blk) {
            const int o = blk * 3;
            T[o + 0][o + 0] = c;  T[o + 0][o + 1] = s;
            T[o + 1][o + 0] = -s; T[o + 1][o + 1] = c;
            T[o + 2][o + 2] = 1.0;
        }
    } else {
        for (int blk = 0; blk < 4; ++blk) {
            const int o = blk * 3;
            for (int j = 0; j < 3; ++j) {
                T[o + 0][o + j] = m.ex[j];
                T[o + 1][o + j] = m.ey[j];
                T[o + 2][o + j] = m.ez[j];
            }
        }
    }
    return T;
}

struct FeaSolveOutput
{
    bool ok = false;
    QString error;
    std::vector<double> uGlobal;
    std::vector<double> reactionsGlobal;
    std::vector<std::array<double, 12>> memberLocalForces; // start(6), end(6)
    struct MemberMetrics
    {
        double nMax = 0.0, nMin = 0.0;
        double qyMax = 0.0, qyMin = 0.0;
        double qzMax = 0.0, qzMin = 0.0;
        double mxMax = 0.0, mxMin = 0.0;
        double myMax = 0.0, myMin = 0.0;
        double mzMax = 0.0, mzMin = 0.0;
        double maxDeflMm = 0.0;
        double deflRatio = 0.0;
        double sigmaMaxMpa = 0.0;
        double tauMaxMpa = 0.0;
        double sigmaEqMaxMpa = 0.0;
        double strengthUtil = 0.0;
        double deflUtil = 0.0;
        QJsonArray diagramPoints;
    };
    std::vector<MemberMetrics> memberMetrics;
    double eqSumFxKn = 0.0, eqSumFyKn = 0.0, eqSumFzKn = 0.0;
    double eqSumMxKnm = 0.0, eqSumMyKnm = 0.0, eqSumMzKnm = 0.0;
    double eqMaxResidual = 0.0;
};

FeaSolveOutput runFeaPass(const std::vector<FeaNode>& nodes,
                          const std::vector<FeaMember>& members,
                          bool is3d,
                          double deflLimitRatio)
{
    FeaSolveOutput out;
    const int dpn = is3d ? 6 : 3;
    const int nNodes = static_cast<int>(nodes.size());
    const int nDof = nNodes * dpn;

    std::vector<std::vector<double>> K(nDof, std::vector<double>(nDof, 0.0));
    std::vector<double> F(nDof, 0.0);

    // Nodal external loads
    for (int i = 0; i < nNodes; ++i) {
        if (!is3d) {
            F[i * 3 + 0] += nodes[i].load[0];
            F[i * 3 + 1] += nodes[i].load[1];
            F[i * 3 + 2] += nodes[i].load[5];
        } else {
            for (int d = 0; d < 6; ++d) F[i * 6 + d] += nodes[i].load[d];
        }
    }

    // Track per-member local matrices for post-processing
    struct ElemCache
    {
        std::vector<std::vector<double>> kOrig;
        std::vector<double> fOrig;
        std::vector<int> releasedIdx;
        std::vector<std::vector<double>> T;
    };
    std::vector<ElemCache> elemCaches(members.size());

    // Assemble members
    for (size_t mi = 0; mi < members.size(); ++mi) {
        if (AiToolCancellation::isCancelled()) {
            out.error = QStringLiteral("Cancelled");
            return out;
        }
        const FeaMember& m = members[mi];
        auto& ec = elemCaches[mi];
        buildLocalElement(m, is3d, ec.kOrig, ec.fOrig, ec.releasedIdx);
        std::vector<std::vector<double>> kCond;
        std::vector<double> fCond;
        condenseReleasedDofs(ec.kOrig, ec.fOrig, ec.releasedIdx, kCond, fCond);
        ec.T = buildTransformMatrix(m, is3d);

        const int nd = is3d ? 12 : 6;
        // kGlob = T^T * kCond * T, fGlob = T^T * fCond
        std::vector<std::vector<double>> tmp(nd, std::vector<double>(nd, 0.0));
        for (int a = 0; a < nd; ++a) {
            for (int c = 0; c < nd; ++c) {
                if (std::fabs(kCond[a][c]) < 1e-24) continue;
                for (int b = 0; b < nd; ++b) {
                    tmp[a][b] += kCond[a][c] * ec.T[c][b];
                }
            }
        }
        std::vector<std::vector<double>> kGlob(nd, std::vector<double>(nd, 0.0));
        for (int a = 0; a < nd; ++a) {
            for (int c = 0; c < nd; ++c) {
                if (std::fabs(ec.T[c][a]) < 1e-24) continue;
                for (int b = 0; b < nd; ++b) {
                    kGlob[a][b] += ec.T[c][a] * tmp[c][b];
                }
            }
        }
        std::vector<double> fGlob(nd, 0.0);
        for (int a = 0; a < nd; ++a) {
            for (int c = 0; c < nd; ++c) {
                fGlob[a] += ec.T[c][a] * fCond[c];
            }
        }

        std::vector<int> dofMap(nd);
        for (int d = 0; d < dpn; ++d) {
            dofMap[d] = m.nodeI * dpn + d;
            dofMap[dpn + d] = m.nodeJ * dpn + d;
        }
        for (int a = 0; a < nd; ++a) {
            F[dofMap[a]] += fGlob[a];
            for (int b = 0; b < nd; ++b) {
                K[dofMap[a]][dofMap[b]] += kGlob[a][b];
            }
        }
    }

    // Keep un-restrained K_struct and F_struct for exact reaction recovery
    const auto K_struct = K;
    const auto F_struct = F;

    // Add elastic spring stiffnesses to diagonal
    for (int i = 0; i < nNodes; ++i) {
        if (!is3d) {
            K[i * 3 + 0][i * 3 + 0] += nodes[i].spring[0];
            K[i * 3 + 1][i * 3 + 1] += nodes[i].spring[1];
            K[i * 3 + 2][i * 3 + 2] += nodes[i].spring[5];
        } else {
            for (int d = 0; d < 6; ++d) K[i * 6 + d][i * 6 + d] += nodes[i].spring[d];
        }
    }

    // Build restrained DOF mask (supports + auto-restrain uncoupled rotational DOFs at pure truss joints)
    std::vector<bool> restrained(nDof, false);
    for (int i = 0; i < nNodes; ++i) {
        if (!is3d) {
            restrained[i * 3 + 0] = nodes[i].fixed[0];
            restrained[i * 3 + 1] = nodes[i].fixed[1];
            restrained[i * 3 + 2] = nodes[i].fixed[5];
            // If rotational diagonal is zero (e.g. pure truss joint), restrain it automatically
            if (std::fabs(K[i * 3 + 2][i * 3 + 2]) < 1e-12 && std::fabs(F[i * 3 + 2]) < 1e-12) {
                restrained[i * 3 + 2] = true;
            }
        } else {
            for (int d = 0; d < 6; ++d) {
                restrained[i * 6 + d] = nodes[i].fixed[d];
                if (d >= 3 && std::fabs(K[i * 6 + d][i * 6 + d]) < 1e-12 && std::fabs(F[i * 6 + d]) < 1e-12) {
                    restrained[i * 6 + d] = true;
                }
            }
        }
    }

    std::vector<int> freeDofs;
    for (int i = 0; i < nDof; ++i) {
        if (!restrained[i]) freeDofs.push_back(i);
    }

    const int nFree = static_cast<int>(freeDofs.size());
    std::vector<std::vector<double>> Kff(nFree, std::vector<double>(nFree, 0.0));
    std::vector<double> Ff(nFree, 0.0);
    for (int i = 0; i < nFree; ++i) {
        Ff[i] = F[freeDofs[i]];
        for (int j = 0; j < nFree; ++j) {
            Kff[i][j] = K[freeDofs[i]][freeDofs[j]];
        }
    }

    std::vector<double> uFree;
    QString solveErr;
    if (!solveLinearSystem(Kff, Ff, &uFree, &solveErr)) {
        out.error = solveErr;
        return out;
    }

    out.uGlobal.assign(nDof, 0.0);
    for (int i = 0; i < nFree; ++i) {
        out.uGlobal[freeDofs[i]] = uFree[i];
    }

    // Reactions: R = K_struct * u - F_struct (includes both rigid support reactions and elastic spring reactions -k_s * u!)
    out.reactionsGlobal.assign(nDof, 0.0);
    for (int i = 0; i < nDof; ++i) {
        double ku = 0.0;
        for (int j = 0; j < nDof; ++j) ku += K_struct[i][j] * out.uGlobal[j];
        const double r = ku - F_struct[i];
        // Only keep meaningful reactions at fixed or spring DOFs
        const int ni = i / dpn;
        const int di = i % dpn;
        const int d6 = (!is3d && di == 2) ? 5 : di;
        if (nodes[ni].fixed[d6] || nodes[ni].spring[d6] > 0.0) {
            out.reactionsGlobal[i] = r;
        }
    }

    // Global equilibrium check: sum(external nodal loads + integrated member loads + reactions) == 0
    double sFx = 0.0, sFy = 0.0, sFz = 0.0;
    double sMx = 0.0, sMy = 0.0, sMz = 0.0;
    auto addForceAt = [&](double x, double y, double z, double fx, double fy, double fz, double mx, double my, double mz) {
        sFx += fx; sFy += fy; sFz += fz;
        sMx += mx + (y * fz - z * fy);
        sMy += my + (z * fx - x * fz);
        sMz += mz + (x * fy - y * fx);
    };
    for (int i = 0; i < nNodes; ++i) {
        const auto& nd = nodes[i];
        addForceAt(nd.x, nd.y, is3d ? nd.z : 0.0,
                   nd.load[0], nd.load[1], is3d ? nd.load[2] : 0.0,
                   is3d ? nd.load[3] : 0.0, is3d ? nd.load[4] : 0.0, nd.load[5]);
        if (!is3d) {
            addForceAt(nd.x, nd.y, 0.0,
                       out.reactionsGlobal[i * 3 + 0], out.reactionsGlobal[i * 3 + 1], 0.0,
                       0.0, 0.0, out.reactionsGlobal[i * 3 + 2]);
        } else {
            addForceAt(nd.x, nd.y, nd.z,
                       out.reactionsGlobal[i * 6 + 0], out.reactionsGlobal[i * 6 + 1], out.reactionsGlobal[i * 6 + 2],
                       out.reactionsGlobal[i * 6 + 3], out.reactionsGlobal[i * 6 + 4], out.reactionsGlobal[i * 6 + 5]);
        }
    }
    // Add member distributed & point loads directly in global coordinates
    for (const FeaMember& m : members) {
        const auto& ni = nodes[m.nodeI];
        const auto addLocalDist = [&](double q1, double q2, const std::array<double, 3>& axis) {
            const double W = 0.5 * (q1 + q2) * m.L;
            if (std::fabs(W) < 1e-12) return;
            const double xc = m.L * (q1 + 2.0 * q2) / (3.0 * (q1 + q2));
            const double gx = ni.x + m.ex[0] * xc;
            const double gy = ni.y + m.ex[1] * xc;
            const double gz = (is3d ? ni.z : 0.0) + m.ex[2] * xc;
            addForceAt(gx, gy, gz, W * axis[0], W * axis[1], W * axis[2], 0.0, 0.0, 0.0);
        };
        addLocalDist(m.q1x, m.q2x, m.ex);
        addLocalDist(m.q1y, m.q2y, m.ey);
        if (is3d) addLocalDist(m.q1z, m.q2z, m.ez);
        for (const FeaPointLoad& pl : m.pointLoads) {
            const double gx = ni.x + m.ex[0] * pl.a;
            const double gy = ni.y + m.ex[1] * pl.a;
            const double gz = (is3d ? ni.z : 0.0) + m.ex[2] * pl.a;
            const double fx = pl.px * m.ex[0] + pl.py * m.ey[0] + pl.pz * m.ez[0];
            const double fy = pl.px * m.ex[1] + pl.py * m.ey[1] + pl.pz * m.ez[1];
            const double fz = is3d ? (pl.px * m.ex[2] + pl.py * m.ey[2] + pl.pz * m.ez[2]) : 0.0;
            const double mx = is3d ? (pl.mx * m.ex[0] + pl.my * m.ey[0] + pl.mz * m.ez[0]) : 0.0;
            const double my = is3d ? (pl.mx * m.ex[1] + pl.my * m.ey[1] + pl.mz * m.ez[1]) : 0.0;
            const double mz = pl.mx * m.ex[2] + pl.my * m.ey[2] + pl.mz * m.ez[2];
            addForceAt(gx, gy, gz, fx, fy, fz, mx, my, mz);
        }
    }
    out.eqSumFxKn = sFx / 1000.0;
    out.eqSumFyKn = sFy / 1000.0;
    out.eqSumFzKn = sFz / 1000.0;
    out.eqSumMxKnm = sMx / 1000.0;
    out.eqSumMyKnm = sMy / 1000.0;
    out.eqSumMzKnm = sMz / 1000.0;
    out.eqMaxResidual = std::max({
        std::fabs(out.eqSumFxKn), std::fabs(out.eqSumFyKn), std::fabs(out.eqSumFzKn),
        std::fabs(out.eqSumMxKnm), std::fabs(out.eqSumMyKnm), std::fabs(out.eqSumMzKnm)
    });

    // Post-process each member: end forces, 21-point diagrams, exact deflection, stresses
    out.memberLocalForces.resize(members.size());
    out.memberMetrics.resize(members.size());

    for (size_t mi = 0; mi < members.size(); ++mi) {
        const FeaMember& m = members[mi];
        const auto& ec = elemCaches[mi];
        const int nd = is3d ? 12 : 6;

        std::vector<double> uElemGlob(nd, 0.0);
        for (int d = 0; d < dpn; ++d) {
            uElemGlob[d] = out.uGlobal[m.nodeI * dpn + d];
            uElemGlob[dpn + d] = out.uGlobal[m.nodeJ * dpn + d];
        }
        std::vector<double> uLoc(nd, 0.0);
        for (int a = 0; a < nd; ++a) {
            for (int b = 0; b < nd; ++b) uLoc[a] += ec.T[a][b] * uElemGlob[b];
        }
        // Recover released local rotational DOFs so end moments are exact zero at hinges
        if (!ec.releasedIdx.empty()) {
            const int nr = static_cast<int>(ec.releasedIdx.size());
            std::vector<bool> isRel(nd, false);
            for (int idx : ec.releasedIdx) isRel[idx] = true;
            std::vector<std::vector<double>> kRR(nr, std::vector<double>(nr, 0.0));
            std::vector<double> rhs(nr, 0.0);
            for (int a = 0; a < nr; ++a) {
                const int ra = ec.releasedIdx[a];
                rhs[a] = ec.fOrig[ra];
                for (int b = 0; b < nd; ++b) {
                    if (!isRel[b]) rhs[a] -= ec.kOrig[ra][b] * uLoc[b];
                }
                for (int b = 0; b < nr; ++b) {
                    kRR[a][b] = ec.kOrig[ra][ec.releasedIdx[b]];
                }
            }
            std::vector<double> uRel;
            if (solveLinearSystem(kRR, rhs, &uRel)) {
                for (int a = 0; a < nr; ++a) uLoc[ec.releasedIdx[a]] = uRel[a];
            }
        }

        // Local member end forces: fLoc = kOrig * uLoc - fOrig
        std::vector<double> fLoc(nd, 0.0);
        for (int a = 0; a < nd; ++a) {
            double s = -ec.fOrig[a];
            for (int b = 0; b < nd; ++b) s += ec.kOrig[a][b] * uLoc[b];
            fLoc[a] = s;
        }

        std::array<double, 12> f12 = {};
        if (!is3d) {
            f12[0] = fLoc[0]; f12[1] = fLoc[1]; f12[5] = fLoc[2];
            f12[6] = fLoc[3]; f12[7] = fLoc[4]; f12[11] = fLoc[5];
        } else {
            for (int a = 0; a < 12; ++a) f12[a] = fLoc[a];
        }
        out.memberLocalForces[mi] = f12;

        // 21-point diagrams along x in [0, L]
        auto& mm = out.memberMetrics[mi];
        mm.nMin = mm.qyMin = mm.qzMin = mm.mxMin = mm.myMin = mm.mzMin = std::numeric_limits<double>::infinity();
        mm.nMax = mm.qyMax = mm.qzMax = mm.mxMax = mm.myMax = mm.mzMax = -std::numeric_limits<double>::infinity();

        const double L = m.L;
        const double uyi = is3d ? uLoc[1] : uLoc[1];
        const double rzi = is3d ? uLoc[5] : uLoc[2];
        const double uyj = is3d ? uLoc[7] : uLoc[4];
        const double rzj = is3d ? uLoc[11] : uLoc[5];
        const double uzi = is3d ? uLoc[2] : 0.0;
        const double ryi = is3d ? uLoc[4] : 0.0;
        const double uzj = is3d ? uLoc[8] : 0.0;
        const double ryj = is3d ? uLoc[10] : 0.0;

        for (int k = 0; k <= 20; ++k) {
            const double xi = static_cast<double>(k) / 20.0;
            const double x = xi * L;

            // Integrals of linear load q(s) = q1 + (q2-q1)*s/L from 0 to x
            auto intQ = [&](double q1, double q2) {
                return q1 * x + 0.5 * (q2 - q1) * x * x / L;
            };
            auto intMomentQ = [&](double q1, double q2) {
                // integral_0^x (x - s) * (q1 + (q2-q1)*s/L) ds
                return 0.5 * q1 * x * x + (q2 - q1) * x * x * x / (6.0 * L);
            };

            double N = -f12[0] - intQ(m.q1x, m.q2x);
            double Qy = f12[1] + intQ(m.q1y, m.q2y);
            double Qz = f12[2] + intQ(m.q1z, m.q2z);
            double Mx = -f12[3];
            double Mz = -f12[5] + f12[1] * x + intMomentQ(m.q1y, m.q2y);
            double My = -f12[4] - f12[2] * x - intMomentQ(m.q1z, m.q2z);

            for (const FeaPointLoad& pl : m.pointLoads) {
                if (x > pl.a + 1e-9 || (k == 20 && std::fabs(pl.a - L) < 1e-9)) {
                    N -= pl.px;
                    Qy += pl.py;
                    Qz += pl.pz;
                    Mx -= pl.mx;
                    Mz += pl.py * (x - pl.a) - pl.mz;
                    My += -pl.pz * (x - pl.a) - pl.my;
                }
            }

            // Deflection v_y(x) and v_z(x): Hermite + particular fixed-end beam deflection for distributed loads
            const double h1 = 1.0 - 3.0 * xi * xi + 2.0 * xi * xi * xi;
            const double h2 = L * (xi - 2.0 * xi * xi + xi * xi * xi);
            const double h3 = 3.0 * xi * xi - 2.0 * xi * xi * xi;
            const double h4 = L * (-xi * xi + xi * xi * xi);

            double vy = h1 * uyi + h2 * rzi + h3 * uyj + h4 * rzj;
            if (m.Iz > 0.0 && m.E > 0.0) {
                const double eiz = m.E * m.Iz;
                // Fixed-end particular deflection for uniform q1 + triangular (q2-q1)*x/L:
                // uniform: q1 * x^2 * (L-x)^2 / (24 EI)
                // triangular: (q2-q1) * x^2 * (L-x)^2 * (2L + x) / (120 L EI) ... check sign: positive qy -> positive vy!
                const double omx = L - x;
                const double vpU = m.q1y * x * x * omx * omx / (24.0 * eiz);
                const double vpT = (m.q2y - m.q1y) * x * x * omx * omx * (2.0 * L + x) / (120.0 * L * eiz);
                vy += vpU + vpT;
                // Particular fixed-end deflection for point load py at a
                for (const FeaPointLoad& pl : m.pointLoads) {
                    if (std::fabs(pl.py) < 1e-12) continue;
                    const double a = std::clamp(pl.a, 0.0, L);
                    const double b = L - a;
                    double vpP = 0.0;
                    if (x <= a) {
                        vpP = pl.py * b * b * x * x * (3.0 * a * L - (3.0 * a + b) * x) / (6.0 * L * L * L * eiz);
                    } else {
                        const double xr = L - x;
                        vpP = pl.py * a * a * xr * xr * (3.0 * b * L - (3.0 * b + a) * xr) / (6.0 * L * L * L * eiz);
                    }
                    vy += vpP;
                }
            }
            double vz = 0.0;
            if (is3d) {
                // For XZ plane, duz/dx = -ry so slope terms have minus signs
                vz = h1 * uzi - h2 * ryi + h3 * uzj - h4 * ryj;
                if (m.Iy > 0.0 && m.E > 0.0) {
                    const double eiy = m.E * m.Iy;
                    const double omx = L - x;
                    vz += m.q1z * x * x * omx * omx / (24.0 * eiy)
                        + (m.q2z - m.q1z) * x * x * omx * omx * (2.0 * L + x) / (120.0 * L * eiy);
                }
            }
            const double deflMm = std::sqrt(vy * vy + vz * vz) * 1000.0;
            mm.maxDeflMm = std::max(mm.maxDeflMm, deflMm);

            const double nKn = N / 1000.0;
            const double qyKn = Qy / 1000.0;
            const double qzKn = Qz / 1000.0;
            const double mxKnm = Mx / 1000.0;
            const double myKnm = My / 1000.0;
            const double mzKnm = Mz / 1000.0;

            mm.nMin = std::min(mm.nMin, nKn);   mm.nMax = std::max(mm.nMax, nKn);
            mm.qyMin = std::min(mm.qyMin, qyKn); mm.qyMax = std::max(mm.qyMax, qyKn);
            mm.qzMin = std::min(mm.qzMin, qzKn); mm.qzMax = std::max(mm.qzMax, qzKn);
            mm.mxMin = std::min(mm.mxMin, mxKnm); mm.mxMax = std::max(mm.mxMax, mxKnm);
            mm.myMin = std::min(mm.myMin, myKnm); mm.myMax = std::max(mm.myMax, myKnm);
            mm.mzMin = std::min(mm.mzMin, mzKnm); mm.mzMax = std::max(mm.mzMax, mzKnm);

            const double sigmaAxial = (m.A > 0.0) ? std::fabs(N) / m.A : 0.0;
            const double sigmaBendZ = (m.Wz > 0.0) ? std::fabs(Mz) / m.Wz : 0.0;
            const double sigmaBendY = (m.Wy > 0.0) ? std::fabs(My) / m.Wy : 0.0;
            const double sigmaPa = sigmaAxial + sigmaBendZ + sigmaBendY;
            const double shearArea = (m.Aw > 0.0) ? m.Aw : (m.A * 0.5);
            const double tauShear = (shearArea > 0.0) ? std::sqrt(Qy * Qy + Qz * Qz) / shearArea : 0.0;
            const double tauTors = (m.Wt > 0.0) ? std::fabs(Mx) / m.Wt : 0.0;
            const double tauPa = tauShear + tauTors;
            const double sigmaEqPa = std::sqrt(sigmaPa * sigmaPa + 3.0 * tauPa * tauPa);

            mm.sigmaMaxMpa = std::max(mm.sigmaMaxMpa, sigmaPa / 1e6);
            mm.tauMaxMpa = std::max(mm.tauMaxMpa, tauPa / 1e6);
            mm.sigmaEqMaxMpa = std::max(mm.sigmaEqMaxMpa, sigmaEqPa / 1e6);

            mm.diagramPoints.append(QJsonObject{
                {QStringLiteral("x_m"), roundDec(x, 4)},
                {QStringLiteral("xi"), roundDec(xi, 3)},
                {QStringLiteral("N_kn"), roundDec(nKn, 3)},
                {QStringLiteral("Qy_kn"), roundDec(qyKn, 3)},
                {QStringLiteral("Qz_kn"), roundDec(qzKn, 3)},
                {QStringLiteral("Mx_knm"), roundDec(mxKnm, 3)},
                {QStringLiteral("My_knm"), roundDec(myKnm, 3)},
                {QStringLiteral("Mz_knm"), roundDec(mzKnm, 3)},
                {QStringLiteral("deflection_mm"), roundDec(deflMm, 4)}
            });
        }

        mm.deflRatio = (m.L > 0.0) ? (mm.maxDeflMm / 1000.0) / m.L : 0.0;
        const double ryMpa = m.RyPa / 1e6;
        mm.strengthUtil = (ryMpa > 0.0) ? (mm.sigmaEqMaxMpa / ryMpa) : 0.0;
        const double allowDeflRatio = (deflLimitRatio > 0.0) ? (1.0 / deflLimitRatio) : (1.0 / 250.0);
        mm.deflUtil = (allowDeflRatio > 0.0) ? (mm.deflRatio / allowDeflRatio) : 0.0;
    }

    out.ok = true;
    return out;
}

QJsonObject buildCadDiagramsSpec(const std::vector<FeaNode>& nodes,
                                 const std::vector<FeaMember>& members,
                                 const FeaSolveOutput& sol)
{
    QJsonArray entities;
    // Scale meters -> mm (1000x) in ModelSpace for clean 1:50 / 1:100 CAD sheets
    double minX = 1e9, maxX = -1e9, minY = 1e9, maxY = -1e9;
    for (const FeaNode& n : nodes) {
        minX = std::min(minX, n.x * 1000.0);
        maxX = std::max(maxX, n.x * 1000.0);
        minY = std::min(minY, n.y * 1000.0);
        maxY = std::max(maxY, n.y * 1000.0);
    }
    const double spanMm = std::max(2000.0, maxX - minX);
    const double heightMm = std::max(1500.0, maxY - minY);
    const double textH = std::clamp(spanMm * 0.032, 120.0, 260.0);
    const double diagAmp = std::clamp(spanMm * 0.16, 450.0, 1200.0);

    // 1. Structural geometry scheme at Y = 0 offset
    entities.append(QJsonObject{
        {QStringLiteral("type"), QStringLiteral("text")},
        {QStringLiteral("pos"), QJsonArray{roundDec(minX, 1), roundDec(maxY + textH * 2.2, 1)}},
        {QStringLiteral("text"), QStringLiteral("РАСЧЁТНАЯ СХЕМА (МКЭ)")},
        {QStringLiteral("height"), roundDec(textH * 1.2, 1)},
        {QStringLiteral("layer"), QStringLiteral("СПДС_Текст")}
    });

    for (size_t mi = 0; mi < members.size(); ++mi) {
        const auto& m = members[mi];
        const auto& ni = nodes[m.nodeI];
        const auto& nj = nodes[m.nodeJ];
        const double x1 = ni.x * 1000.0, y1 = ni.y * 1000.0;
        const double x2 = nj.x * 1000.0, y2 = nj.y * 1000.0;
        entities.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("line")},
            {QStringLiteral("p1"), QJsonArray{roundDec(x1, 1), roundDec(y1, 1)}},
            {QStringLiteral("p2"), QJsonArray{roundDec(x2, 1), roundDec(y2, 1)}},
            {QStringLiteral("layer"), QStringLiteral("КР_Стержни")}
        });
        const QString lbl = m.profileName.isEmpty() ? m.id : QStringLiteral("%1 (%2)").arg(m.id, m.profileName);
        entities.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("text")},
            {QStringLiteral("pos"), QJsonArray{roundDec(0.5 * (x1 + x2), 1), roundDec(0.5 * (y1 + y2) + textH * 0.8, 1)}},
            {QStringLiteral("text"), lbl},
            {QStringLiteral("height"), roundDec(textH * 0.85, 1)},
            {QStringLiteral("layer"), QStringLiteral("СПДС_Текст")}
        });
    }

    // Nodes & supports
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& n = nodes[i];
        const double x = n.x * 1000.0, y = n.y * 1000.0;
        entities.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("circle")},
            {QStringLiteral("center"), QJsonArray{roundDec(x, 1), roundDec(y, 1)}},
            {QStringLiteral("radius"), roundDec(textH * 0.35, 1)},
            {QStringLiteral("layer"), QStringLiteral("КР_Узлы")}
        });
        if (!n.support.isEmpty()) {
            const double s = textH * 1.1;
            entities.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("polyline")},
                {QStringLiteral("points"), QJsonArray{
                    QJsonArray{roundDec(x, 1), roundDec(y, 1)},
                    QJsonArray{roundDec(x - s * 0.7, 1), roundDec(y - s, 1)},
                    QJsonArray{roundDec(x + s * 0.7, 1), roundDec(y - s, 1)}
                }},
                {QStringLiteral("closed"), true},
                {QStringLiteral("layer"), QStringLiteral("КР_Опоры")}
            });
        }
    }

    // 2. Mz, Qy, N diagrams stacked below the structural scheme
    auto emitDiagramBand = [&](const QString& title, const QString& field, const QString& unit,
                               const QString& layer, double yOffset, double peakAbs) {
        entities.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("text")},
            {QStringLiteral("pos"), QJsonArray{roundDec(minX, 1), roundDec(yOffset + maxY + diagAmp + textH * 0.6, 1)}},
            {QStringLiteral("text"), QStringLiteral("%1 (max = %2 %3)").arg(title).arg(roundDec(peakAbs, 2)).arg(unit)},
            {QStringLiteral("height"), roundDec(textH, 1)},
            {QStringLiteral("layer"), QStringLiteral("СПДС_Текст")}
        });
        const double scaleVal = (peakAbs > 1e-6) ? (diagAmp / peakAbs) : 0.0;
        for (size_t mi = 0; mi < members.size(); ++mi) {
            const auto& m = members[mi];
            const auto& ni = nodes[m.nodeI];
            const auto& nj = nodes[m.nodeJ];
            const double x1 = ni.x * 1000.0, y1 = ni.y * 1000.0 + yOffset;
            const double x2 = nj.x * 1000.0, y2 = nj.y * 1000.0 + yOffset;
            entities.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("line")},
                {QStringLiteral("p1"), QJsonArray{roundDec(x1, 1), roundDec(y1, 1)}},
                {QStringLiteral("p2"), QJsonArray{roundDec(x2, 1), roundDec(y2, 1)}},
                {QStringLiteral("layer"), QStringLiteral("КР_Стержни")}
            });
            const double nx = -m.ex[1];
            const double ny = m.ex[0];
            QJsonArray polyPts;
            polyPts.append(QJsonArray{roundDec(x1, 1), roundDec(y1, 1)});
            const QJsonArray& pts = sol.memberMetrics[mi].diagramPoints;
            double bestVal = 0.0;
            double bestPx = x1, bestPy = y1;
            for (const QJsonValue& pv : pts) {
                const QJsonObject po = pv.toObject();
                const double xi = po.value(QStringLiteral("xi")).toDouble();
                const double val = po.value(field).toDouble();
                const double bx = x1 + (x2 - x1) * xi;
                const double by = y1 + (y2 - y1) * xi;
                const double px = bx + nx * val * scaleVal;
                const double py = by + ny * val * scaleVal;
                polyPts.append(QJsonArray{roundDec(px, 1), roundDec(py, 1)});
                if (std::fabs(val) > std::fabs(bestVal)) {
                    bestVal = val;
                    bestPx = px;
                    bestPy = py;
                }
            }
            polyPts.append(QJsonArray{roundDec(x2, 1), roundDec(y2, 1)});
            entities.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("polyline")},
                {QStringLiteral("points"), polyPts},
                {QStringLiteral("closed"), false},
                {QStringLiteral("layer"), layer}
            });
            if (std::fabs(bestVal) > 1e-3) {
                entities.append(QJsonObject{
                    {QStringLiteral("type"), QStringLiteral("text")},
                    {QStringLiteral("pos"), QJsonArray{roundDec(bestPx, 1), roundDec(bestPy + textH * 0.4, 1)}},
                    {QStringLiteral("text"), QString::number(roundDec(bestVal, 2))},
                    {QStringLiteral("height"), roundDec(textH * 0.75, 1)},
                    {QStringLiteral("layer"), QStringLiteral("СПДС_Текст")}
                });
            }
        }
    };

    double maxM = 0.0, maxQ = 0.0, maxN = 0.0;
    for (const auto& mm : sol.memberMetrics) {
        maxM = std::max({maxM, std::fabs(mm.mzMax), std::fabs(mm.mzMin)});
        maxQ = std::max({maxQ, std::fabs(mm.qyMax), std::fabs(mm.qyMin)});
        maxN = std::max({maxN, std::fabs(mm.nMax), std::fabs(mm.nMin)});
    }
    const double bandStep = heightMm + diagAmp * 2.6 + textH * 4.0;
    emitDiagramBand(QStringLiteral("ЭПЮРА Mz"), QStringLiteral("Mz_knm"), QStringLiteral("кН*м"),
                    QStringLiteral("КР_Эпюра_M"), -bandStep, maxM);
    emitDiagramBand(QStringLiteral("ЭПЮРА Qy"), QStringLiteral("Qy_kn"), QStringLiteral("кН"),
                    QStringLiteral("КР_Эпюра_Q"), -bandStep * 2.0, maxQ);
    emitDiagramBand(QStringLiteral("ЭПЮРА N"), QStringLiteral("N_kn"), QStringLiteral("кН"),
                    QStringLiteral("КР_Эпюра_N"), -bandStep * 3.0, maxN);

    // Summary table for Paper Space
    QJsonArray rows;
    for (size_t mi = 0; mi < members.size(); ++mi) {
        const auto& m = members[mi];
        const auto& mm = sol.memberMetrics[mi];
        rows.append(QJsonArray{
            m.id,
            m.profileName.isEmpty() ? QStringLiteral("Задано") : m.profileName,
            QString::number(roundDec(std::max(std::fabs(mm.mzMax), std::fabs(mm.mzMin)), 2)),
            QString::number(roundDec(std::max(std::fabs(mm.qyMax), std::fabs(mm.qyMin)), 2)),
            QString::number(roundDec(mm.maxDeflMm, 2)),
            QString::number(roundDec(mm.strengthUtil, 3))
        });
    }

    return QJsonObject{
        {QStringLiteral("standard_profile"), QStringLiteral("RU_GOST")},
        {QStringLiteral("scale"), QStringLiteral("1:50")},
        {QStringLiteral("layers"), QJsonArray{
            QJsonObject{{QStringLiteral("name"), QStringLiteral("КР_Стержни")}, {QStringLiteral("color"), 7}, {QStringLiteral("lineweight_mm"), 0.5}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("КР_Узлы")}, {QStringLiteral("color"), 2}, {QStringLiteral("lineweight_mm"), 0.25}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("КР_Опоры")}, {QStringLiteral("color"), 3}, {QStringLiteral("lineweight_mm"), 0.35}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("КР_Эпюра_M")}, {QStringLiteral("color"), 1}, {QStringLiteral("lineweight_mm"), 0.35}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("КР_Эпюра_Q")}, {QStringLiteral("color"), 5}, {QStringLiteral("lineweight_mm"), 0.35}},
            QJsonObject{{QStringLiteral("name"), QStringLiteral("КР_Эпюра_N")}, {QStringLiteral("color"), 4}, {QStringLiteral("lineweight_mm"), 0.35}}
        }},
        {QStringLiteral("entities"), entities},
        {QStringLiteral("tables"), QJsonArray{
            QJsonObject{
                {QStringLiteral("title"), QStringLiteral("Результаты стержневого МКЭ")},
                {QStringLiteral("layout"), QStringLiteral("Лист 1")},
                {QStringLiteral("dock"), QStringLiteral("top_right")},
                {QStringLiteral("headers"), QJsonArray{
                    QStringLiteral("Элемент"), QStringLiteral("Профиль"), QStringLiteral("|M|max, кН*м"),
                    QStringLiteral("|Q|max, кН"), QStringLiteral("f, мм"), QStringLiteral("Кисп")
                }},
                {QStringLiteral("col_widths"), QJsonArray{18, 28, 22, 20, 16, 16}},
                {QStringLiteral("rows"), rows}
            }
        }},
        {QStringLiteral("gost_sheet"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("Лист 1")},
            {QStringLiteral("format"), QStringLiteral("A3")},
            {QStringLiteral("orientation"), QStringLiteral("landscape")},
            {QStringLiteral("form"), 3},
            {QStringLiteral("drawing_title"), QStringLiteral("Расчётная схема и эпюры усилий N, Q, M")}
        }}
    };
}

// ============================================================================
// PART 2: ISO 286-1/2 (GOST 25346/25347) & LINEAR TOLERANCE CHAINS
// ============================================================================

struct Iso286DeviationResult
{
    bool ok = false;
    QString error;
    double nominalMm = 0.0;
    bool isHole = false;
    QString letter;
    int grade = 0; // -1 = IT01, 0 = IT0, 1..18 = IT1..IT18
    double itUm = 0.0;
    double upperUm = 0.0; // ES (hole) or es (shaft)
    double lowerUm = 0.0; // EI (hole) or ei (shaft)
};

// 21 standard ISO 286 nominal diameter step upper bounds (mm)
constexpr std::array<double, 21> kIso286Steps = {
    3, 6, 10, 18, 30, 50, 80, 120, 180, 250, 315, 400, 500,
    630, 800, 1000, 1250, 1600, 2000, 2500, 3150
};

int iso286StepIndex(double dMm)
{
    if (dMm <= 0.0 || dMm > 3150.0) return -1;
    for (int i = 0; i < static_cast<int>(kIso286Steps.size()); ++i) {
        if (dMm <= kIso286Steps[i] + 1e-9) return i;
    }
    return -1;
}

// Exact ISO 286-1:2010 / ГОСТ 25346-2013 Table 1 standard tolerance values (in um)
// gradeIdx: 0=IT01, 1=IT0, 2=IT1, ..., 19=IT18
double iso286StandardToleranceUm(double dMm, int grade)
{
    const int s = iso286StepIndex(dMm);
    if (s < 0) return -1.0;

    // Columns: 21 steps (<=3 ... <=3150). Values in um.
    // For IT01..IT4 above 500 mm ISO 286-1 leaves undefined; use formula extrapolation only if requested, else standard table
    static const double kIT[20][21] = {
        // IT01
        {0.3, 0.4, 0.4, 0.5, 0.6, 0.6, 0.8, 1.0, 1.2, 2.0, 2.5, 3.0, 4.0, 4.5, 5.0, 6.0, 7.0, 8.0, 10.0, 12.0, 15.0},
        // IT0
        {0.5, 0.6, 0.6, 0.8, 1.0, 1.0, 1.2, 1.5, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 11.0, 13.0, 16.0, 19.0, 23.0},
        // IT1
        {0.8, 1.0, 1.0, 1.2, 1.5, 1.5, 2.0, 2.5, 3.5, 4.5, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 13.0, 15.0, 18.0, 22.0, 26.0},
        // IT2
        {1.2, 1.5, 1.5, 2.0, 2.5, 2.5, 3.0, 4.0, 5.0, 7.0, 8.0, 9.0, 10.0, 11.0, 13.0, 15.0, 18.0, 21.0, 25.0, 30.0, 36.0},
        // IT3
        {2.0, 2.5, 2.5, 3.0, 4.0, 4.0, 5.0, 6.0, 8.0, 10.0, 12.0, 13.0, 15.0, 16.0, 18.0, 20.0, 24.0, 29.0, 35.0, 42.0, 50.0},
        // IT4
        {3.0, 4.0, 4.0, 5.0, 6.0, 7.0, 8.0, 10.0, 12.0, 14.0, 16.0, 18.0, 20.0, 22.0, 25.0, 28.0, 33.0, 39.0, 46.0, 55.0, 68.0},
        // IT5
        {4.0, 5.0, 6.0, 8.0, 9.0, 11.0, 13.0, 15.0, 18.0, 20.0, 23.0, 25.0, 27.0, 32.0, 36.0, 40.0, 47.0, 55.0, 65.0, 78.0, 96.0},
        // IT6
        {6.0, 8.0, 9.0, 11.0, 13.0, 16.0, 19.0, 22.0, 25.0, 29.0, 32.0, 36.0, 40.0, 44.0, 50.0, 56.0, 66.0, 78.0, 92.0, 110.0, 135.0},
        // IT7
        {10.0, 12.0, 15.0, 18.0, 21.0, 25.0, 30.0, 35.0, 40.0, 46.0, 52.0, 57.0, 63.0, 70.0, 80.0, 90.0, 105.0, 125.0, 150.0, 175.0, 210.0},
        // IT8
        {14.0, 18.0, 22.0, 27.0, 33.0, 39.0, 46.0, 54.0, 63.0, 72.0, 81.0, 89.0, 97.0, 110.0, 125.0, 140.0, 165.0, 195.0, 230.0, 280.0, 330.0},
        // IT9
        {25.0, 30.0, 36.0, 43.0, 52.0, 62.0, 74.0, 87.0, 100.0, 115.0, 130.0, 140.0, 155.0, 175.0, 200.0, 230.0, 260.0, 310.0, 370.0, 440.0, 540.0},
        // IT10
        {40.0, 48.0, 58.0, 70.0, 84.0, 100.0, 120.0, 140.0, 160.0, 185.0, 210.0, 230.0, 250.0, 280.0, 320.0, 360.0, 420.0, 500.0, 600.0, 700.0, 860.0},
        // IT11
        {60.0, 75.0, 90.0, 110.0, 130.0, 160.0, 190.0, 220.0, 250.0, 290.0, 320.0, 360.0, 400.0, 440.0, 500.0, 560.0, 660.0, 780.0, 920.0, 1100.0, 1350.0},
        // IT12
        {100.0, 120.0, 150.0, 180.0, 210.0, 250.0, 300.0, 350.0, 400.0, 460.0, 520.0, 570.0, 630.0, 700.0, 800.0, 900.0, 1050.0, 1250.0, 1500.0, 1750.0, 2100.0},
        // IT13
        {140.0, 180.0, 220.0, 270.0, 330.0, 390.0, 460.0, 540.0, 630.0, 720.0, 810.0, 890.0, 970.0, 1100.0, 1250.0, 1400.0, 1650.0, 1950.0, 2300.0, 2800.0, 3300.0},
        // IT14
        {250.0, 300.0, 360.0, 430.0, 520.0, 620.0, 740.0, 870.0, 1000.0, 1150.0, 1300.0, 1400.0, 1550.0, 1750.0, 2000.0, 2300.0, 2600.0, 3100.0, 3700.0, 4400.0, 5400.0},
        // IT15
        {400.0, 480.0, 580.0, 700.0, 840.0, 1000.0, 1200.0, 1400.0, 1600.0, 1850.0, 2100.0, 2300.0, 2500.0, 2800.0, 3200.0, 3600.0, 4200.0, 5000.0, 6000.0, 7000.0, 8600.0},
        // IT16
        {600.0, 750.0, 900.0, 1100.0, 1300.0, 1600.0, 1900.0, 2200.0, 2500.0, 2900.0, 3200.0, 3600.0, 4000.0, 4400.0, 5000.0, 5600.0, 6600.0, 7800.0, 9200.0, 11000.0, 13500.0},
        // IT17
        {1000.0, 1200.0, 1500.0, 1800.0, 2100.0, 2500.0, 3000.0, 3500.0, 4000.0, 4600.0, 5200.0, 5700.0, 6300.0, 7000.0, 8000.0, 9000.0, 10500.0, 12500.0, 15000.0, 17500.0, 21000.0},
        // IT18
        {1400.0, 1800.0, 2200.0, 2700.0, 3300.0, 3900.0, 4600.0, 5400.0, 6300.0, 7200.0, 8100.0, 8900.0, 9700.0, 11000.0, 12500.0, 14000.0, 16500.0, 19500.0, 23000.0, 28000.0, 33000.0}
    };

    const int row = grade + 1; // -1 -> 0, 0 -> 1, 1 -> 2, ..., 18 -> 19
    if (row < 0 || row > 19) return -1.0;
    return kIT[row][s];
}

// Fine sub-steps for shaft fundamental deviations (up to 500 mm: 25 sub-steps; >500..3150: 8 steps -> 33 total)
constexpr std::array<double, 33> kIsoSubSteps = {
    3, 6, 10, 14, 18, 24, 30, 40, 50, 65, 80, 100, 120,
    140, 160, 180, 200, 225, 250, 280, 315, 355, 400, 450, 500,
    630, 800, 1000, 1250, 1600, 2000, 2500, 3150
};

int isoSubStepIndex(double dMm)
{
    if (dMm <= 0.0 || dMm > 3150.0) return -1;
    for (int i = 0; i < static_cast<int>(kIsoSubSteps.size()); ++i) {
        if (dMm <= kIsoSubSteps[i] + 1e-9) return i;
    }
    return -1;
}

// Returns fundamental shaft deviation in um (es for a..h, ei for k..zc).
// Uses exact ISO 286-1 Table 2 values across all sub-steps and ISO 286-1 Annex A formulas for rare letters (cd, ef, fg, za, zb, zc).
bool shaftFundamentalDeviationUm(double dMm, const QString& letterLower, int grade, double* outDevUm, bool* isUpperOut)
{
    const int sub = isoSubStepIndex(dMm);
    const int step = iso286StepIndex(dMm);
    if (sub < 0 || step < 0) return false;

    const double dLow = (sub == 0) ? 1.0 : kIsoSubSteps[sub - 1];
    const double dHigh = kIsoSubSteps[sub];
    const double D = std::sqrt(dLow * dHigh);

    // Upper deviation es <= 0 for letters a..h
    if (letterLower == QStringLiteral("h")) { *outDevUm = 0.0; *isUpperOut = true; return true; }
    if (letterLower == QStringLiteral("js")) { *outDevUm = 0.0; *isUpperOut = false; return true; } // handled specially

    // Exact ISO 286-1 Table 2 for common shaft deviations across 21 main steps (0..12 <=500, 13..20 >500..3150)
    // and sub-steps where ISO 286 splits steps (a,b,c,r,s,t,u,v,x,y,z)
    static const double kG[21] = {
        -2, -4, -5, -6, -7, -9, -10, -12, -14, -15, -17, -18, -20,
        -22, -24, -26, -28, -30, -32, -34, -36
    };
    static const double kF[21] = {
        -6, -10, -13, -16, -20, -25, -30, -36, -43, -50, -56, -62, -68,
        -76, -80, -86, -98, -110, -120, -130, -145
    };
    static const double kE[21] = {
        -14, -20, -25, -32, -40, -50, -60, -72, -85, -100, -110, -125, -135,
        -145, -160, -170, -195, -220, -240, -260, -290
    };
    static const double kD[21] = {
        -20, -30, -40, -50, -65, -80, -100, -120, -145, -170, -190, -210, -230,
        -260, -290, -320, -350, -390, -430, -480, -520
    };
    static const double kC[25] = {
        -60, -70, -80, -95, -95, -110, -110, -120, -130, -140, -150, -170, -180,
        -200, -210, -230, -240, -260, -280, -300, -330, -360, -400, -440, -480
    };
    static const double kB[25] = {
        -140, -140, -150, -150, -150, -160, -160, -170, -180, -190, -200, -220, -240,
        -260, -280, -310, -340, -380, -420, -480, -540, -600, -680, -760, -840
    };
    static const double kA[25] = {
        -270, -270, -280, -290, -290, -300, -300, -310, -320, -340, -360, -380, -410,
        -460, -520, -580, -660, -740, -820, -920, -1050, -1200, -1350, -1500, -1650
    };

    if (letterLower == QStringLiteral("g")) { *outDevUm = kG[step]; *isUpperOut = true; return true; }
    if (letterLower == QStringLiteral("f")) { *outDevUm = kF[step]; *isUpperOut = true; return true; }
    if (letterLower == QStringLiteral("e")) { *outDevUm = kE[step]; *isUpperOut = true; return true; }
    if (letterLower == QStringLiteral("d")) { *outDevUm = kD[step]; *isUpperOut = true; return true; }
    if (letterLower == QStringLiteral("c")) {
        *outDevUm = (sub < 25) ? kC[sub] : -std::round(95.0 * std::pow(D, 0.333));
        *isUpperOut = true; return true;
    }
    if (letterLower == QStringLiteral("b")) {
        *outDevUm = (sub < 25) ? kB[sub] : -std::round(140.0 + 1.8 * D);
        *isUpperOut = true; return true;
    }
    if (letterLower == QStringLiteral("a")) {
        *outDevUm = (sub < 25) ? kA[sub] : -std::round(265.0 + 3.5 * D);
        *isUpperOut = true; return true;
    }
    if (letterLower == QStringLiteral("cd")) {
        const double cVal = (sub < 25) ? kC[sub] : -std::round(95.0 * std::pow(D, 0.333));
        *outDevUm = -std::round(std::sqrt(std::fabs(cVal * kD[step])));
        *isUpperOut = true; return true;
    }
    if (letterLower == QStringLiteral("ef")) {
        *outDevUm = -std::round(std::sqrt(std::fabs(kE[step] * kF[step])));
        *isUpperOut = true; return true;
    }
    if (letterLower == QStringLiteral("fg")) {
        *outDevUm = -std::round(std::sqrt(std::fabs(kF[step] * kG[step])));
        *isUpperOut = true; return true;
    }

    // Lower deviation ei for j..zc
    if (letterLower == QStringLiteral("j")) {
        // ISO 286-1 Table 2 for j5/j6, j7, j8 (<=500 mm)
        static const double kJ56[13] = {-2, -2, -2, -3, -4, -5, -7, -9, -11, -13, -16, -18, -20};
        static const double kJ7[13]  = {-4, -4, -5, -6, -8, -10, -12, -15, -18, -21, -26, -28, -32};
        static const double kJ8[13]  = {-6, -7, -9, -11, -13, -16, -20, -25, -29, -35, -40, -45, -50};
        const int s13 = std::min(step, 12);
        if (grade <= 6) *outDevUm = kJ56[s13];
        else if (grade == 7) *outDevUm = kJ7[s13];
        else *outDevUm = kJ8[s13];
        *isUpperOut = false;
        return true;
    }
    if (letterLower == QStringLiteral("k")) {
        static const double kK47[21] = {
            0, 1, 1, 1, 2, 2, 2, 3, 3, 4, 4, 4, 5,
            0, 0, 0, 0, 0, 0, 0, 0
        };
        *outDevUm = (grade >= 4 && grade <= 7) ? kK47[step] : 0.0;
        *isUpperOut = false;
        return true;
    }
    if (letterLower == QStringLiteral("m")) {
        static const double kM[21] = {
            2, 4, 6, 7, 8, 9, 11, 13, 15, 17, 20, 21, 23,
            26, 30, 34, 40, 48, 58, 68, 80
        };
        *outDevUm = kM[step]; *isUpperOut = false; return true;
    }
    if (letterLower == QStringLiteral("n")) {
        static const double kN[21] = {
            4, 8, 10, 12, 15, 17, 20, 23, 27, 31, 34, 37, 40,
            44, 50, 56, 66, 78, 92, 110, 135
        };
        *outDevUm = kN[step]; *isUpperOut = false; return true;
    }
    if (letterLower == QStringLiteral("p")) {
        static const double kP[21] = {
            6, 12, 15, 18, 22, 26, 32, 37, 43, 50, 56, 62, 68,
            78, 88, 100, 120, 140, 170, 195, 240
        };
        *outDevUm = kP[step]; *isUpperOut = false; return true;
    }
    if (letterLower == QStringLiteral("r")) {
        static const double kR[33] = {
            10, 15, 19, 23, 23, 28, 28, 34, 34, 41, 43, 51, 54,
            63, 65, 68, 77, 80, 84, 94, 98, 108, 114, 126, 132,
            150, 175, 210, 250, 300, 370, 440, 550
        };
        *outDevUm = kR[sub]; *isUpperOut = false; return true;
    }
    if (letterLower == QStringLiteral("s")) {
        static const double kS[33] = {
            14, 19, 23, 28, 28, 35, 35, 43, 43, 53, 59, 71, 79,
            92, 100, 108, 122, 130, 140, 158, 170, 190, 208, 232, 252,
            280, 340, 430, 520, 640, 780, 960, 1180
        };
        *outDevUm = kS[sub]; *isUpperOut = false; return true;
    }
    if (letterLower == QStringLiteral("t")) {
        static const double kT[33] = {
            14, 19, 23, 28, 28, 41, 41, 48, 54, 66, 75, 91, 104,
            122, 134, 146, 166, 180, 196, 218, 240, 268, 294, 330, 360,
            400, 480, 600, 740, 920, 1150, 1450, 1800
        };
        *outDevUm = kT[sub]; *isUpperOut = false; return true;
    }
    if (letterLower == QStringLiteral("u")) {
        static const double kU[33] = {
            18, 23, 28, 33, 33, 41, 48, 60, 70, 87, 102, 124, 144,
            170, 190, 210, 236, 258, 284, 315, 350, 390, 435, 490, 540,
            600, 740, 940, 1150, 1450, 1800, 2250, 2800
        };
        *outDevUm = kU[sub]; *isUpperOut = false; return true;
    }

    // Higher interference letters v, x, y, z, za, zb, zc via ISO 286-1 Annex A formulas
    const double it7 = iso286StandardToleranceUm(dMm, 7);
    if (letterLower == QStringLiteral("v"))  { *outDevUm = std::round(it7 + 1.25 * D); *isUpperOut = false; return true; }
    if (letterLower == QStringLiteral("x"))  { *outDevUm = std::round(it7 + 1.60 * D); *isUpperOut = false; return true; }
    if (letterLower == QStringLiteral("y"))  { *outDevUm = std::round(it7 + 2.00 * D); *isUpperOut = false; return true; }
    if (letterLower == QStringLiteral("z"))  { *outDevUm = std::round(it7 + 2.50 * D); *isUpperOut = false; return true; }
    if (letterLower == QStringLiteral("za")) { *outDevUm = std::round(iso286StandardToleranceUm(dMm, 8) + 3.15 * D); *isUpperOut = false; return true; }
    if (letterLower == QStringLiteral("zb")) { *outDevUm = std::round(iso286StandardToleranceUm(dMm, 9) + 4.00 * D); *isUpperOut = false; return true; }
    if (letterLower == QStringLiteral("zc")) { *outDevUm = std::round(iso286StandardToleranceUm(dMm, 10) + 5.00 * D); *isUpperOut = false; return true; }

    return false;
}

Iso286DeviationResult computeIso286Class(double dMm, const QString& rawClass)
{
    Iso286DeviationResult r;
    r.nominalMm = dMm;
    if (dMm < 1.0 - 1e-9 || dMm > 3150.0 + 1e-9) {
        r.error = QStringLiteral("ISO 286 nominal diameter %1 mm is out of supported range [1, 3150] mm.").arg(dMm);
        return r;
    }
    const QString cls = rawClass.trimmed();
    static const QRegularExpression re(QStringLiteral("^([A-Za-z]{1,2})(01|0|[1-9]|1[0-8])$"));
    const QRegularExpressionMatch m = re.match(cls);
    if (!m.hasMatch()) {
        r.error = QStringLiteral("Invalid ISO 286 tolerance class '%1' (expected e.g. H7, g6, js7, p6).").arg(rawClass);
        return r;
    }
    const QString letter = m.captured(1);
    const QString gradeStr = m.captured(2);
    int grade = 0;
    if (gradeStr == QStringLiteral("01")) grade = -1;
    else grade = gradeStr.toInt();

    const bool isHole = letter.at(0).isUpper();
    const QString lowerLetter = letter.toLower();
    const double itUm = iso286StandardToleranceUm(dMm, grade);
    if (itUm <= 0.0) {
        r.error = QStringLiteral("Unsupported ISO 286 grade IT%1 for diameter %2 mm.").arg(gradeStr).arg(dMm);
        return r;
    }

    r.isHole = isHole;
    r.letter = letter;
    r.grade = grade;
    r.itUm = itUm;

    if (lowerLetter == QStringLiteral("js")) {
        // Symmetric ±IT/2 (for odd IT in grades 7..11, ISO 286 rounds down to integer; for <=6 keeps 0.5)
        double half = itUm * 0.5;
        if (grade >= 7 && std::fabs(half - std::floor(half)) > 1e-6) {
            half = std::floor(half);
        }
        r.upperUm = half;
        r.lowerUm = -half;
        r.ok = true;
        return r;
    }

    double shaftDev = 0.0;
    bool isUpper = true;
    if (!shaftFundamentalDeviationUm(dMm, lowerLetter, grade, &shaftDev, &isUpper)) {
        r.error = QStringLiteral("Unsupported ISO 286 fundamental deviation '%1'.").arg(letter);
        return r;
    }

    if (!isHole) {
        if (isUpper) {
            r.upperUm = shaftDev;
            r.lowerUm = shaftDev - itUm;
        } else {
            r.lowerUm = shaftDev;
            r.upperUm = shaftDev + itUm;
        }
    } else {
        // Hole mirror rules per ISO 286-1 Table 3
        if (lowerLetter == QStringLiteral("h")) {
            r.lowerUm = 0.0;
            r.upperUm = itUm;
        } else if (isUpper) {
            // A..G: EI = -es, ES = EI + IT
            r.lowerUm = -shaftDev;
            r.upperUm = r.lowerUm + itUm;
        } else if (lowerLetter == QStringLiteral("j")) {
            // J6, J7, J8: ES = -ei_shaft + IT_hole? ISO 286-1 Table 3 gives exact J6/J7/J8 ES values
            const int s13 = std::min(iso286StepIndex(dMm), 12);
            static const double kJ6Es[13] = {2, 5, 5, 6, 8, 10, 13, 16, 18, 22, 25, 29, 33};
            static const double kJ7Es[13] = {4, 6, 8, 10, 12, 14, 18, 22, 26, 30, 36, 39, 43};
            static const double kJ8Es[13] = {6, 10, 12, 15, 20, 24, 28, 34, 41, 47, 55, 60, 66};
            double esVal = (grade <= 6) ? kJ6Es[s13] : (grade == 7 ? kJ7Es[s13] : kJ8Es[s13]);
            r.upperUm = esVal;
            r.lowerUm = esVal - itUm;
        } else {
            // K..ZC: ES = -ei + Delta (for d <= 500 and grade <= 8; for K/M/N with grade <= 8; N>8 has ES=0)
            double delta = 0.0;
            const bool applyDelta = (dMm <= 500.0 + 1e-9) && (grade >= 3 && grade <= 8);
            if (applyDelta && (lowerLetter != QStringLiteral("k") || grade <= 8)) {
                const double itPrev = iso286StandardToleranceUm(dMm, grade - 1);
                if (itPrev > 0.0) delta = itUm - itPrev;
            }
            if (lowerLetter == QStringLiteral("k") && grade > 8) {
                r.upperUm = 0.0;
                r.lowerUm = -itUm;
            } else if (lowerLetter == QStringLiteral("n") && grade > 8 && dMm <= 500.0 + 1e-9) {
                r.upperUm = 0.0;
                r.lowerUm = -itUm;
            } else {
                r.upperUm = -shaftDev + delta;
                r.lowerUm = r.upperUm - itUm;
            }
        }
    }

    r.ok = true;
    return r;
}

bool parseFitString(const QString& fitStr, double* nominalOut, QString* holeOut, QString* shaftOut)
{
    QString s = fitStr.trimmed();
    s.remove(QChar(0x00D8)); // Ø
    s.remove(QChar(0x00F8)); // ø
    s.remove(QChar(0x2300)); // ⌀
    s = s.trimmed();

    // Pattern: "<nominal> <hole>/<shaft>" or "<nominal><hole>/<shaft>"
    static const QRegularExpression reFit(
        QStringLiteral("^([0-9]+(?:[.,][0-9]+)?)\\s*([A-Z]{1,2}(?:01|0|[1-9]|1[0-8]))\\s*/\\s*([a-z]{1,2}(?:01|0|[1-9]|1[0-8]))$"));
    const QRegularExpressionMatch m = reFit.match(s);
    if (m.hasMatch()) {
        bool ok = false;
        const double nom = m.captured(1).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
        if (!ok) return false;
        *nominalOut = nom;
        *holeOut = m.captured(2);
        *shaftOut = m.captured(3);
        return true;
    }
    // Single class pattern: "<nominal> <class>"
    static const QRegularExpression reSingle(
        QStringLiteral("^([0-9]+(?:[.,][0-9]+)?)\\s*([A-Za-z]{1,2}(?:01|0|[1-9]|1[0-8]))$"));
    const QRegularExpressionMatch ms = reSingle.match(s);
    if (ms.hasMatch()) {
        bool ok = false;
        const double nom = ms.captured(1).replace(QLatin1Char(','), QLatin1Char('.')).toDouble(&ok);
        if (!ok) return false;
        *nominalOut = nom;
        const QString cls = ms.captured(2);
        if (cls.at(0).isUpper()) {
            *holeOut = cls;
            shaftOut->clear();
        } else {
            holeOut->clear();
            *shaftOut = cls;
        }
        return true;
    }
    return false;
}

} // namespace

// ============================================================================
// PUBLIC AiSystemSolvers API
// ============================================================================

QList<AiCalcProcedureMeta> AiSystemSolvers::procedureCatalog()
{
    return {
        metaFrameBeamFea(),
        metaMechanicalToleranceChain(),
        metaHydraulicDuctNetwork(),
        metaElectricalDistributionTree()
    };
}

QString AiSystemSolvers::resolveProcedureAlias(const QString& rawProcedureId)
{
    const QString s = rawProcedureId.trimmed().toLower();
    if (s == QStringLiteral("frame_fea") || s == QStringLiteral("beam_fea")
        || s == QStringLiteral("truss_fea") || s == QStringLiteral("shaft_fea")
        || s == QStringLiteral("frame_2d_3d_fea") || s == QStringLiteral("structural_fea")) {
        return QStringLiteral("frame_beam_2d_3d_fea");
    }
    if (s == QStringLiteral("tolerance_chain") || s == QStringLiteral("iso286")
        || s == QStringLiteral("iso_286") || s == QStringLiteral("fits_and_tolerances")
        || s == QStringLiteral("gost_25346") || s == QStringLiteral("gost_25347")) {
        return QStringLiteral("mechanical_tolerance_chain");
    }
    if (s == QStringLiteral("hydraulic_network") || s == QStringLiteral("duct_network")
        || s == QStringLiteral("pipe_network") || s == QStringLiteral("hardy_cross")
        || s == QStringLiteral("hvac_network_solver")) {
        return QStringLiteral("hydraulic_duct_network_solver");
    }
    if (s == QStringLiteral("electrical_tree") || s == QStringLiteral("power_distribution_tree")
        || s == QStringLiteral("eom_tree") || s == QStringLiteral("single_line_calc")) {
        return QStringLiteral("electrical_distribution_tree");
    }
    return s;
}

bool AiSystemSolvers::handlesProcedure(const QString& canonicalProcedureId)
{
    return canonicalProcedureId == QStringLiteral("frame_beam_2d_3d_fea")
        || canonicalProcedureId == QStringLiteral("mechanical_tolerance_chain")
        || canonicalProcedureId == QStringLiteral("hydraulic_duct_network_solver")
        || canonicalProcedureId == QStringLiteral("electrical_distribution_tree");
}

AiCalcResult AiSystemSolvers::execute(const QString& canonicalProcedureId,
                                      const QJsonObject& inputs,
                                      const AiCalcProfile& profile,
                                      const QMap<QString, QString>& inputSources)
{
    if (canonicalProcedureId == QStringLiteral("frame_beam_2d_3d_fea")) {
        return solveFrameBeamFea(inputs, profile, inputSources);
    }
    if (canonicalProcedureId == QStringLiteral("mechanical_tolerance_chain")) {
        return solveMechanicalToleranceChain(inputs, profile, inputSources);
    }
    if (canonicalProcedureId == QStringLiteral("hydraulic_duct_network_solver")) {
        return solveHydraulicDuctNetwork(inputs, profile, inputSources);
    }
    if (canonicalProcedureId == QStringLiteral("electrical_distribution_tree")) {
        return solveElectricalDistributionTree(inputs, profile, inputSources);
    }
    AiCalcResult r;
    r.ok = false;
    r.status = AiCalcStatus::UnknownProcedure;
    r.procedureId = canonicalProcedureId;
    r.calcProfileId = profile.id;
    r.errorMessage = QStringLiteral("Unknown system solver '%1'.").arg(canonicalProcedureId);
    return r;
}

AiCalcResult AiSystemSolvers::solveFrameBeamFea(const QJsonObject& inputs,
                                                const AiCalcProfile& profile,
                                                const QMap<QString, QString>& inputSources)
{
    Q_UNUSED(inputSources);
    const AiCalcProcedureMeta meta = metaFrameBeamFea();
    if (AiToolCancellation::isCancelled()) {
        return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
    }

    const QJsonArray nodesArr = inputs.value(QStringLiteral("nodes")).toArray();
    const QJsonArray membersArr = inputs.value(QStringLiteral("members")).toArray();
    QStringList missing;
    if (nodesArr.size() < 2) missing.append(QStringLiteral("nodes (min 2)"));
    if (membersArr.isEmpty()) missing.append(QStringLiteral("members (min 1)"));
    if (!missing.isEmpty()) {
        return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                        QStringLiteral("frame_beam_2d_3d_fea requires at least 2 nodes and 1 member."), missing);
    }

    const QString dimRaw = inputs.value(QStringLiteral("dimension")).toString().trimmed().toLower();
    bool is3d = (dimRaw == QStringLiteral("3d"));

    std::vector<FeaNode> nodes;
    QMap<QString, int> nodeIndex;
    nodes.reserve(nodesArr.size());

    for (int i = 0; i < nodesArr.size(); ++i) {
        const QJsonObject no = nodesArr.at(i).toObject();
        FeaNode n;
        n.id = no.value(QStringLiteral("id")).toString(QStringLiteral("N%1").arg(i + 1)).trimmed();
        readNum(no, {QStringLiteral("x"), QStringLiteral("x_m")}, &n.x);
        readNum(no, {QStringLiteral("y"), QStringLiteral("y_m")}, &n.y);
        if (readNum(no, {QStringLiteral("z"), QStringLiteral("z_m")}, &n.z) && std::fabs(n.z) > 1e-9) {
            if (dimRaw.isEmpty()) is3d = true;
        }
        n.support = no.value(QStringLiteral("support")).toString().trimmed().toLower();
        if (n.support == QStringLiteral("fixed") || n.support == QStringLiteral("clamped") || n.support == QStringLiteral("encastre")) {
            n.fixed = {true, true, true, true, true, true};
        } else if (n.support == QStringLiteral("pinned") || n.support == QStringLiteral("hinge") || n.support == QStringLiteral("pin")) {
            n.fixed = {true, true, true, false, false, false};
        } else if (n.support == QStringLiteral("roller") || n.support == QStringLiteral("roller_y")) {
            n.fixed = {false, true, true, false, false, false};
        } else if (n.support == QStringLiteral("roller_x")) {
            n.fixed = {true, false, true, false, false, false};
        } else if (n.support == QStringLiteral("roller_z")) {
            n.fixed = {false, false, true, false, false, false};
        }
        // Custom DOF restraint overrides
        const std::array<QString, 6> fixKeys = {
            QStringLiteral("fix_ux"), QStringLiteral("fix_uy"), QStringLiteral("fix_uz"),
            QStringLiteral("fix_rx"), QStringLiteral("fix_ry"), QStringLiteral("fix_rz")
        };
        for (int d = 0; d < 6; ++d) {
            if (no.contains(fixKeys[d])) n.fixed[d] = no.value(fixKeys[d]).toBool();
        }
        // Elastic springs (kN/m -> N/m, kN*m/rad -> N*m/rad)
        double sv = 0.0;
        if (readNum(no, {QStringLiteral("kx_kn_m")}, &sv) && sv > 0.0) n.spring[0] = sv * 1000.0;
        if (readNum(no, {QStringLiteral("ky_kn_m")}, &sv) && sv > 0.0) n.spring[1] = sv * 1000.0;
        if (readNum(no, {QStringLiteral("kz_kn_m")}, &sv) && sv > 0.0) n.spring[2] = sv * 1000.0;
        if (readNum(no, {QStringLiteral("krx_knm_rad")}, &sv) && sv > 0.0) n.spring[3] = sv * 1000.0;
        if (readNum(no, {QStringLiteral("kry_knm_rad")}, &sv) && sv > 0.0) n.spring[4] = sv * 1000.0;
        if (readNum(no, {QStringLiteral("krz_knm_rad")}, &sv) && sv > 0.0) n.spring[5] = sv * 1000.0;

        // Inline nodal loads if specified directly on node
        double lv = 0.0;
        if (readNum(no, {QStringLiteral("fx_kn"), QStringLiteral("Fx")}, &lv)) n.load[0] += lv * 1000.0;
        if (readNum(no, {QStringLiteral("fy_kn"), QStringLiteral("Fy")}, &lv)) n.load[1] += lv * 1000.0;
        if (readNum(no, {QStringLiteral("fz_kn"), QStringLiteral("Fz")}, &lv)) { n.load[2] += lv * 1000.0; if (dimRaw.isEmpty() && std::fabs(lv) > 1e-9) is3d = true; }
        if (readNum(no, {QStringLiteral("mx_knm"), QStringLiteral("Mx")}, &lv)) { n.load[3] += lv * 1000.0; if (dimRaw.isEmpty() && std::fabs(lv) > 1e-9) is3d = true; }
        if (readNum(no, {QStringLiteral("my_knm"), QStringLiteral("My")}, &lv)) { n.load[4] += lv * 1000.0; if (dimRaw.isEmpty() && std::fabs(lv) > 1e-9) is3d = true; }
        if (readNum(no, {QStringLiteral("mz_knm"), QStringLiteral("Mz")}, &lv)) n.load[5] += lv * 1000.0;

        nodeIndex.insert(n.id, i);
        nodes.push_back(n);
    }

    // Separate nodal_loads array
    const QJsonArray nodalLoadsArr = inputs.value(QStringLiteral("nodal_loads")).toArray();
    for (const QJsonValue& nv : nodalLoadsArr) {
        const QJsonObject lo = nv.toObject();
        const QString nid = lo.value(QStringLiteral("node")).toString(lo.value(QStringLiteral("node_id")).toString()).trimmed();
        if (!nodeIndex.contains(nid)) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Nodal load references unknown node '%1'.").arg(nid));
        }
        FeaNode& n = nodes[nodeIndex.value(nid)];
        double lv = 0.0;
        if (readNum(lo, {QStringLiteral("fx_kn"), QStringLiteral("Fx")}, &lv)) n.load[0] += lv * 1000.0;
        if (readNum(lo, {QStringLiteral("fy_kn"), QStringLiteral("Fy")}, &lv)) n.load[1] += lv * 1000.0;
        if (readNum(lo, {QStringLiteral("fz_kn"), QStringLiteral("Fz")}, &lv)) { n.load[2] += lv * 1000.0; if (dimRaw.isEmpty() && std::fabs(lv) > 1e-9) is3d = true; }
        if (readNum(lo, {QStringLiteral("mx_knm"), QStringLiteral("Mx")}, &lv)) { n.load[3] += lv * 1000.0; if (dimRaw.isEmpty() && std::fabs(lv) > 1e-9) is3d = true; }
        if (readNum(lo, {QStringLiteral("my_knm"), QStringLiteral("My")}, &lv)) { n.load[4] += lv * 1000.0; if (dimRaw.isEmpty() && std::fabs(lv) > 1e-9) is3d = true; }
        if (readNum(lo, {QStringLiteral("mz_knm"), QStringLiteral("Mz")}, &lv)) n.load[5] += lv * 1000.0;
    }

    double defaultEGpa = 210.0;
    double defaultGGpa = 81.0;
    double defaultRyMpa = 240.0;
    double deflLimitRatio = 250.0;
    readNum(inputs, {QStringLiteral("E_gpa")}, &defaultEGpa);
    readNum(inputs, {QStringLiteral("G_gpa")}, &defaultGGpa);
    readNum(inputs, {QStringLiteral("Ry_mpa")}, &defaultRyMpa);
    readNum(inputs, {QStringLiteral("deflection_limit_ratio")}, &deflLimitRatio);

    const bool autoSelect = inputs.value(QStringLiteral("auto_select_section")).toBool(false);
    const QString reqCatalog = inputs.value(QStringLiteral("catalog")).toString(QStringLiteral("gost")).trimmed().toLower();
    const QString reqFamily = inputs.value(QStringLiteral("profile_family")).toString().trimmed().toLower();

    auto applySteelSection = [](FeaMember& m, const SteelSection& sec) {
        m.profileName = sec.designation;
        m.A = sec.areaCm2 * 1e-4;
        m.Iz = sec.izCm4 * 1e-8;
        m.Iy = sec.iyCm4 * 1e-8;
        m.Wz = sec.wzCm3 * 1e-6;
        m.Wy = sec.wyCm3 * 1e-6;
        m.J = sec.jCm4 * 1e-8;
        m.Wt = (sec.tfMm > 0.0) ? (m.J / (sec.tfMm * 1e-3)) : (m.Wz * 0.5);
        m.Aw = sec.awCm2 * 1e-4;
        m.h = sec.hMm * 1e-3;
    };

    std::vector<FeaMember> members;
    QMap<QString, int> memberIndex;
    members.reserve(membersArr.size());

    for (int i = 0; i < membersArr.size(); ++i) {
        const QJsonObject mo = membersArr.at(i).toObject();
        FeaMember m;
        m.id = mo.value(QStringLiteral("id")).toString(QStringLiteral("M%1").arg(i + 1)).trimmed();
        const QString sId = mo.value(QStringLiteral("start")).toString(mo.value(QStringLiteral("node_i")).toString()).trimmed();
        const QString eId = mo.value(QStringLiteral("end")).toString(mo.value(QStringLiteral("node_j")).toString()).trimmed();
        if (!nodeIndex.contains(sId) || !nodeIndex.contains(eId)) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Member '%1' references unknown node(s) '%2' -> '%3'.").arg(m.id, sId, eId));
        }
        m.nodeI = nodeIndex.value(sId);
        m.nodeJ = nodeIndex.value(eId);
        if (m.nodeI == m.nodeJ) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Member '%1' has identical start and end node.").arg(m.id));
        }
        buildMemberAxes(m, nodes[m.nodeI], nodes[m.nodeJ], is3d);
        if (m.L <= 1e-9) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Member '%1' has zero length.").arg(m.id));
        }

        m.type = mo.value(QStringLiteral("type")).toString(QStringLiteral("frame")).trimmed().toLower();
        m.releaseI = mo.value(QStringLiteral("release_i")).toBool(false);
        m.releaseJ = mo.value(QStringLiteral("release_j")).toBool(false);

        double eGpa = defaultEGpa, gGpa = defaultGGpa, ryMpa = defaultRyMpa;
        readNum(mo, {QStringLiteral("E_gpa")}, &eGpa);
        readNum(mo, {QStringLiteral("G_gpa")}, &gGpa);
        readNum(mo, {QStringLiteral("Ry_mpa")}, &ryMpa);
        if (eGpa <= 0.0 || gGpa <= 0.0 || ryMpa <= 0.0) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Member '%1' requires positive E_gpa, G_gpa, Ry_mpa.").arg(m.id));
        }
        m.E = eGpa * 1e9;
        m.G = gGpa * 1e9;
        m.RyPa = ryMpa * 1e6;
        readNum(mo, {QStringLiteral("alpha_per_c")}, &m.alpha);

        // Section resolution: profile catalog | section_shape | explicit properties | auto_select seed
        const QString profStr = mo.value(QStringLiteral("profile")).toString().trimmed();
        const QString shapeStr = mo.value(QStringLiteral("section_shape")).toString().trimmed().toLower();
        SteelSection sec;
        if (!profStr.isEmpty() && lookupSteelSection(profStr, &sec)) {
            applySteelSection(m, sec);
        } else if (shapeStr == QStringLiteral("circle") || shapeStr == QStringLiteral("solid_shaft")) {
            double dMm = 0.0;
            readNum(mo, {QStringLiteral("diameter_mm"), QStringLiteral("d_mm")}, &dMm);
            if (dMm <= 0.0) {
                return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                                QStringLiteral("Member '%1' circular section requires diameter_mm > 0.").arg(m.id));
            }
            const double d = dMm * 1e-3;
            m.A = kPi * d * d / 4.0;
            m.Iz = m.Iy = kPi * std::pow(d, 4) / 64.0;
            m.Wz = m.Wy = kPi * std::pow(d, 3) / 32.0;
            m.J = kPi * std::pow(d, 4) / 32.0;
            m.Wt = kPi * std::pow(d, 3) / 16.0;
            m.Aw = 0.9 * m.A;
            m.h = d;
            m.profileName = QStringLiteral("Ø%1").arg(roundDec(dMm, 1));
        } else if (shapeStr == QStringLiteral("pipe") || shapeStr == QStringLiteral("hollow_shaft")) {
            double dOutMm = 0.0, wallMm = 0.0, dInMm = 0.0;
            readNum(mo, {QStringLiteral("diameter_mm"), QStringLiteral("D_outer_mm")}, &dOutMm);
            if (readNum(mo, {QStringLiteral("wall_mm")}, &wallMm)) {
                dInMm = dOutMm - 2.0 * wallMm;
            } else {
                readNum(mo, {QStringLiteral("inner_diameter_mm"), QStringLiteral("d_inner_mm")}, &dInMm);
            }
            if (dOutMm <= 0.0 || dInMm < 0.0 || dInMm >= dOutMm) {
                return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                                QStringLiteral("Member '%1' hollow shaft/pipe requires D_outer > d_inner >= 0.").arg(m.id));
            }
            const double D = dOutMm * 1e-3, d = dInMm * 1e-3;
            m.A = kPi * (D * D - d * d) / 4.0;
            m.Iz = m.Iy = kPi * (std::pow(D, 4) - std::pow(d, 4)) / 64.0;
            m.Wz = m.Wy = 2.0 * m.Iz / D;
            m.J = 2.0 * m.Iz;
            m.Wt = 2.0 * m.J / D;
            m.Aw = 0.5 * m.A;
            m.h = D;
            m.profileName = QStringLiteral("Ø%1x%2").arg(roundDec(dOutMm, 1)).arg(roundDec((dOutMm - dInMm) * 0.5, 1));
        } else if (shapeStr == QStringLiteral("rect") || shapeStr == QStringLiteral("rectangle")) {
            double bMm = 0.0, hMm = 0.0;
            readNum(mo, {QStringLiteral("width_mm"), QStringLiteral("b_mm")}, &bMm);
            readNum(mo, {QStringLiteral("height_mm"), QStringLiteral("h_mm")}, &hMm);
            if (bMm <= 0.0 || hMm <= 0.0) {
                return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                                QStringLiteral("Member '%1' rectangular section requires width_mm > 0 and height_mm > 0.").arg(m.id));
            }
            const double b = bMm * 1e-3, h = hMm * 1e-3;
            m.A = b * h;
            m.Iz = b * h * h * h / 12.0;
            m.Wz = b * h * h / 6.0;
            m.Iy = h * b * b * b / 12.0;
            m.Wy = h * b * b / 6.0;
            const double aMax = std::max(b, h), bMin = std::min(b, h);
            const double r = bMin / aMax;
            m.J = aMax * bMin * bMin * bMin * (1.0 / 3.0 - 0.21 * r * (1.0 - std::pow(r, 4) / 12.0));
            m.Wt = m.J / bMin;
            m.Aw = (5.0 / 6.0) * m.A;
            m.h = h;
            m.profileName = QStringLiteral("%1x%2").arg(roundDec(bMm, 0)).arg(roundDec(hMm, 0));
        } else {
            double aCm2 = 0.0, izCm4 = 0.0, iyCm4 = 0.0, wzCm3 = 0.0, wyCm3 = 0.0, jCm4 = 0.0;
            const bool hasA = readNum(mo, {QStringLiteral("A_cm2")}, &aCm2);
            const bool hasIz = readNum(mo, {QStringLiteral("Iz_cm4"), QStringLiteral("I_cm4")}, &izCm4);
            if (!hasA && !hasIz && autoSelect) {
                // Seed with mid-range catalog profile before iterative auto-selection
                for (const auto& cand : steelCatalog()) {
                    if (cand.catalog == reqCatalog && (reqFamily.isEmpty() || cand.family == reqFamily)) {
                        applySteelSection(m, cand);
                        break;
                    }
                }
            } else {
                if (hasA) m.A = aCm2 * 1e-4;
                if (hasIz) m.Iz = izCm4 * 1e-8;
                if (readNum(mo, {QStringLiteral("Iy_cm4")}, &iyCm4)) m.Iy = iyCm4 * 1e-8; else m.Iy = m.Iz * 0.2;
                if (readNum(mo, {QStringLiteral("Wz_cm3"), QStringLiteral("W_cm3")}, &wzCm3)) m.Wz = wzCm3 * 1e-6;
                else if (m.Iz > 0.0) m.Wz = m.Iz / 0.1;
                if (readNum(mo, {QStringLiteral("Wy_cm3")}, &wyCm3)) m.Wy = wyCm3 * 1e-6;
                else if (m.Iy > 0.0) m.Wy = m.Iy / 0.05;
                if (readNum(mo, {QStringLiteral("J_cm4")}, &jCm4)) m.J = jCm4 * 1e-8; else m.J = (m.Iz + m.Iy) * 0.05;
                m.Wt = (m.Wz > 0.0) ? m.Wz : 1e-6;
                m.Aw = m.A * 0.45;
            }
        }

        if (m.A <= 0.0 || (m.type != QStringLiteral("truss") && m.Iz <= 0.0)) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Member '%1' has zero or negative section properties (A=%2, Iz=%3).")
                                .arg(m.id).arg(m.A).arg(m.Iz));
        }

        // Inline member distributed & thermal loads
        double qv = 0.0;
        if (readNum(mo, {QStringLiteral("qy_kn_m"), QStringLiteral("q_kn_m")}, &qv)) {
            m.q1y += qv * 1000.0; m.q2y += qv * 1000.0;
        }
        if (readNum(mo, {QStringLiteral("q1_y_kn_m"), QStringLiteral("qy_start_kn_m")}, &qv)) m.q1y += qv * 1000.0;
        if (readNum(mo, {QStringLiteral("q2_y_kn_m"), QStringLiteral("qy_end_kn_m")}, &qv)) m.q2y += qv * 1000.0;
        if (readNum(mo, {QStringLiteral("qx_kn_m")}, &qv)) { m.q1x += qv * 1000.0; m.q2x += qv * 1000.0; }
        if (readNum(mo, {QStringLiteral("qz_kn_m")}, &qv)) { m.q1z += qv * 1000.0; m.q2z += qv * 1000.0; }
        readNum(mo, {QStringLiteral("delta_t_c")}, &m.deltaT);
        readNum(mo, {QStringLiteral("delta_t_grad_c")}, &m.deltaTGrad);

        memberIndex.insert(m.id, i);
        members.push_back(m);
    }

    // Separate member_loads array
    const QJsonArray memberLoadsArr = inputs.value(QStringLiteral("member_loads")).toArray();
    for (const QJsonValue& mv : memberLoadsArr) {
        const QJsonObject lo = mv.toObject();
        const QString mid = lo.value(QStringLiteral("member")).toString(lo.value(QStringLiteral("member_id")).toString()).trimmed();
        if (!memberIndex.contains(mid)) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Member load references unknown member '%1'.").arg(mid));
        }
        FeaMember& m = members[memberIndex.value(mid)];
        const QString ltype = lo.value(QStringLiteral("type")).toString(QStringLiteral("distributed")).trimmed().toLower();
        if (ltype == QStringLiteral("point")) {
            FeaPointLoad pl;
            readNum(lo, {QStringLiteral("a_m"), QStringLiteral("x_m")}, &pl.a);
            double v = 0.0;
            if (readNum(lo, {QStringLiteral("px_kn"), QStringLiteral("Px_kn")}, &v)) pl.px = v * 1000.0;
            if (readNum(lo, {QStringLiteral("py_kn"), QStringLiteral("Py_kn"), QStringLiteral("P_kn")}, &v)) pl.py = v * 1000.0;
            if (readNum(lo, {QStringLiteral("pz_kn"), QStringLiteral("Pz_kn")}, &v)) pl.pz = v * 1000.0;
            if (readNum(lo, {QStringLiteral("mx_knm"), QStringLiteral("Mx_knm")}, &v)) pl.mx = v * 1000.0;
            if (readNum(lo, {QStringLiteral("my_knm"), QStringLiteral("My_knm")}, &v)) pl.my = v * 1000.0;
            if (readNum(lo, {QStringLiteral("mz_knm"), QStringLiteral("Mz_knm")}, &v)) pl.mz = v * 1000.0;
            m.pointLoads.push_back(pl);
        } else if (ltype == QStringLiteral("thermal")) {
            double dt = 0.0;
            if (readNum(lo, {QStringLiteral("delta_t_c")}, &dt)) m.deltaT += dt;
            if (readNum(lo, {QStringLiteral("delta_t_grad_c")}, &dt)) m.deltaTGrad += dt;
        } else {
            double q1 = 0.0, q2 = 0.0;
            const bool isGlobal = (lo.value(QStringLiteral("coord_system")).toString().trimmed().toLower() == QStringLiteral("global"));
            if (readNum(lo, {QStringLiteral("qy_kn_m"), QStringLiteral("q_kn_m")}, &q1)) {
                q2 = q1;
            } else {
                readNum(lo, {QStringLiteral("q1_y_kn_m"), QStringLiteral("q1_kn_m")}, &q1);
                readNum(lo, {QStringLiteral("q2_y_kn_m"), QStringLiteral("q2_kn_m")}, &q2);
            }
            if (isGlobal) {
                // Project global Y load onto local X and local Y
                m.q1x += q1 * 1000.0 * m.ex[1];
                m.q2x += q2 * 1000.0 * m.ex[1];
                m.q1y += q1 * 1000.0 * m.ey[1];
                m.q2y += q2 * 1000.0 * m.ey[1];
            } else {
                m.q1y += q1 * 1000.0;
                m.q2y += q2 * 1000.0;
            }
            double qx = 0.0, qz = 0.0;
            if (readNum(lo, {QStringLiteral("qx_kn_m")}, &qx)) { m.q1x += qx * 1000.0; m.q2x += qx * 1000.0; }
            if (readNum(lo, {QStringLiteral("qz_kn_m")}, &qz)) { m.q1z += qz * 1000.0; m.q2z += qz * 1000.0; }
        }
    }

    // Solve (with iterative optimal profile selection if auto_select_section is enabled)
    FeaSolveOutput sol = runFeaPass(nodes, members, is3d, deflLimitRatio);
    if (!sol.ok) {
        if (AiToolCancellation::isCancelled()) {
            return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
        }
        return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, sol.error);
    }

    if (autoSelect) {
        std::vector<SteelSection> candidates;
        for (const SteelSection& sec : steelCatalog()) {
            if (sec.catalog == reqCatalog && (reqFamily.isEmpty() || sec.family == reqFamily)) {
                candidates.push_back(sec);
            }
        }
        std::sort(candidates.begin(), candidates.end(), [](const SteelSection& a, const SteelSection& b) {
            return a.massKgM < b.massKgM;
        });

        for (int iter = 0; iter < 6 && !candidates.empty(); ++iter) {
            if (AiToolCancellation::isCancelled()) {
                return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
            }
            bool changed = false;
            for (size_t mi = 0; mi < members.size(); ++mi) {
                const auto& mm = sol.memberMetrics[mi];
                const double reqM = std::max(std::fabs(mm.mzMax), std::fabs(mm.mzMin)) * 1000.0; // N*m
                const double reqN = std::max(std::fabs(mm.nMax), std::fabs(mm.nMin)) * 1000.0;   // N
                const double reqQ = std::max(std::fabs(mm.qyMax), std::fabs(mm.qyMin)) * 1000.0; // N
                const double reqW = reqM / members[mi].RyPa;
                const double curIz = members[mi].Iz;
                const double reqIz = (mm.deflUtil > 1e-6) ? (curIz * mm.deflUtil * 1.02) : 0.0;

                const SteelSection* chosen = &candidates.back();
                for (const SteelSection& c : candidates) {
                    const double cA = c.areaCm2 * 1e-4;
                    const double cW = c.wzCm3 * 1e-6;
                    const double cIz = c.izCm4 * 1e-8;
                    const double cAw = c.awCm2 * 1e-4;
                    const double sig = (cA > 0 ? reqN / cA : 0.0) + (cW > 0 ? reqM / cW : 0.0);
                    const double tau = (cAw > 0 ? reqQ / cAw : 0.0);
                    const double seq = std::sqrt(sig * sig + 3.0 * tau * tau);
                    if (seq <= members[mi].RyPa * 0.99 && cW >= reqW * 0.99 && cIz >= reqIz) {
                        chosen = &c;
                        break;
                    }
                }
                if (members[mi].profileName != chosen->designation) {
                    applySteelSection(members[mi], *chosen);
                    changed = true;
                }
            }
            if (!changed) break;
            sol = runFeaPass(nodes, members, is3d, deflLimitRatio);
            if (!sol.ok) {
                return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, sol.error);
            }
        }
    }

    // Build structured result
    AiCalcResult r;
    r.ok = true;
    r.status = AiCalcStatus::Ok;
    r.procedureId = meta.id;
    r.procedureVersion = meta.version;
    r.calcProfileId = profile.id;
    r.methodologySource = meta.methodologySource;
    r.roundingRule = meta.roundingRule;

    const int dpn = is3d ? 6 : 3;
    QJsonArray dispArr;
    QJsonArray reactArr;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const auto& n = nodes[i];
        QJsonObject uObj{{QStringLiteral("node"), n.id}};
        if (!is3d) {
            uObj.insert(QStringLiteral("ux_mm"), roundDec(sol.uGlobal[i * 3 + 0] * 1000.0, 4));
            uObj.insert(QStringLiteral("uy_mm"), roundDec(sol.uGlobal[i * 3 + 1] * 1000.0, 4));
            uObj.insert(QStringLiteral("rz_mrad"), roundDec(sol.uGlobal[i * 3 + 2] * 1000.0, 4));
        } else {
            uObj.insert(QStringLiteral("ux_mm"), roundDec(sol.uGlobal[i * 6 + 0] * 1000.0, 4));
            uObj.insert(QStringLiteral("uy_mm"), roundDec(sol.uGlobal[i * 6 + 1] * 1000.0, 4));
            uObj.insert(QStringLiteral("uz_mm"), roundDec(sol.uGlobal[i * 6 + 2] * 1000.0, 4));
            uObj.insert(QStringLiteral("rx_mrad"), roundDec(sol.uGlobal[i * 6 + 3] * 1000.0, 4));
            uObj.insert(QStringLiteral("ry_mrad"), roundDec(sol.uGlobal[i * 6 + 4] * 1000.0, 4));
            uObj.insert(QStringLiteral("rz_mrad"), roundDec(sol.uGlobal[i * 6 + 5] * 1000.0, 4));
        }
        dispArr.append(uObj);

        bool hasSupport = false;
        for (int d = 0; d < 6; ++d) {
            if (n.fixed[d] || n.spring[d] > 0.0) hasSupport = true;
        }
        if (hasSupport) {
            QJsonObject rObj{{QStringLiteral("node"), n.id}, {QStringLiteral("support"), n.support}};
            if (!is3d) {
                rObj.insert(QStringLiteral("Rx_kn"), roundDec(sol.reactionsGlobal[i * 3 + 0] / 1000.0, 3));
                rObj.insert(QStringLiteral("Ry_kn"), roundDec(sol.reactionsGlobal[i * 3 + 1] / 1000.0, 3));
                rObj.insert(QStringLiteral("Mz_knm"), roundDec(sol.reactionsGlobal[i * 3 + 2] / 1000.0, 3));
            } else {
                rObj.insert(QStringLiteral("Rx_kn"), roundDec(sol.reactionsGlobal[i * 6 + 0] / 1000.0, 3));
                rObj.insert(QStringLiteral("Ry_kn"), roundDec(sol.reactionsGlobal[i * 6 + 1] / 1000.0, 3));
                rObj.insert(QStringLiteral("Rz_kn"), roundDec(sol.reactionsGlobal[i * 6 + 2] / 1000.0, 3));
                rObj.insert(QStringLiteral("Mx_knm"), roundDec(sol.reactionsGlobal[i * 6 + 3] / 1000.0, 3));
                rObj.insert(QStringLiteral("My_knm"), roundDec(sol.reactionsGlobal[i * 6 + 4] / 1000.0, 3));
                rObj.insert(QStringLiteral("Mz_knm"), roundDec(sol.reactionsGlobal[i * 6 + 5] / 1000.0, 3));
            }
            reactArr.append(rObj);
        }
    }

    QJsonArray membersOut;
    double gMmax = 0.0, gQmax = 0.0, gNmax = 0.0, gDeflMax = 0.0;
    double gSigMax = 0.0, gTauMax = 0.0, gSigEqMax = 0.0;
    double gStrUtilMax = 0.0, gDeflUtilMax = 0.0;

    for (size_t mi = 0; mi < members.size(); ++mi) {
        const auto& m = members[mi];
        const auto& mm = sol.memberMetrics[mi];
        const double mAbs = std::max({std::fabs(mm.mzMax), std::fabs(mm.mzMin), std::fabs(mm.myMax), std::fabs(mm.myMin)});
        const double qAbs = std::max({std::fabs(mm.qyMax), std::fabs(mm.qyMin), std::fabs(mm.qzMax), std::fabs(mm.qzMin)});
        const double nAbs = std::max(std::fabs(mm.nMax), std::fabs(mm.nMin));
        gMmax = std::max(gMmax, mAbs);
        gQmax = std::max(gQmax, qAbs);
        gNmax = std::max(gNmax, nAbs);
        gDeflMax = std::max(gDeflMax, mm.maxDeflMm);
        gSigMax = std::max(gSigMax, mm.sigmaMaxMpa);
        gTauMax = std::max(gTauMax, mm.tauMaxMpa);
        gSigEqMax = std::max(gSigEqMax, mm.sigmaEqMaxMpa);
        gStrUtilMax = std::max(gStrUtilMax, mm.strengthUtil);
        gDeflUtilMax = std::max(gDeflUtilMax, mm.deflUtil);

        membersOut.append(QJsonObject{
            {QStringLiteral("id"), m.id},
            {QStringLiteral("length_m"), roundDec(m.L, 4)},
            {QStringLiteral("selected_profile"), m.profileName},
            {QStringLiteral("N_max_kn"), roundDec(mm.nMax, 3)},
            {QStringLiteral("N_min_kn"), roundDec(mm.nMin, 3)},
            {QStringLiteral("Qy_max_kn"), roundDec(mm.qyMax, 3)},
            {QStringLiteral("Qy_min_kn"), roundDec(mm.qyMin, 3)},
            {QStringLiteral("Qz_max_kn"), roundDec(mm.qzMax, 3)},
            {QStringLiteral("Qz_min_kn"), roundDec(mm.qzMin, 3)},
            {QStringLiteral("Mx_max_knm"), roundDec(mm.mxMax, 3)},
            {QStringLiteral("My_max_knm"), roundDec(mm.myMax, 3)},
            {QStringLiteral("Mz_max_knm"), roundDec(mm.mzMax, 3)},
            {QStringLiteral("Mz_min_knm"), roundDec(mm.mzMin, 3)},
            {QStringLiteral("max_deflection_mm"), roundDec(mm.maxDeflMm, 4)},
            {QStringLiteral("deflection_ratio"), roundDec(mm.deflRatio, 6)},
            {QStringLiteral("sigma_max_mpa"), roundDec(mm.sigmaMaxMpa, 2)},
            {QStringLiteral("tau_max_mpa"), roundDec(mm.tauMaxMpa, 2)},
            {QStringLiteral("sigma_eq_max_mpa"), roundDec(mm.sigmaEqMaxMpa, 2)},
            {QStringLiteral("strength_utilization"), roundDec(mm.strengthUtil, 3)},
            {QStringLiteral("deflection_utilization"), roundDec(mm.deflUtil, 3)},
            {QStringLiteral("diagram"), mm.diagramPoints}
        });
    }

    r.outputs.insert(QStringLiteral("M_max_knm"), roundDec(gMmax, 3));
    r.outputUnits.insert(QStringLiteral("M_max_knm"), QStringLiteral("kN*m"));
    r.outputs.insert(QStringLiteral("Q_max_kn"), roundDec(gQmax, 3));
    r.outputUnits.insert(QStringLiteral("Q_max_kn"), QStringLiteral("kN"));
    r.outputs.insert(QStringLiteral("N_max_kn"), roundDec(gNmax, 3));
    r.outputUnits.insert(QStringLiteral("N_max_kn"), QStringLiteral("kN"));
    r.outputs.insert(QStringLiteral("max_deflection_mm"), roundDec(gDeflMax, 4));
    r.outputUnits.insert(QStringLiteral("max_deflection_mm"), QStringLiteral("mm"));
    r.outputs.insert(QStringLiteral("sigma_max_mpa"), roundDec(gSigMax, 2));
    r.outputUnits.insert(QStringLiteral("sigma_max_mpa"), QStringLiteral("MPa"));
    r.outputs.insert(QStringLiteral("tau_max_mpa"), roundDec(gTauMax, 2));
    r.outputUnits.insert(QStringLiteral("tau_max_mpa"), QStringLiteral("MPa"));
    r.outputs.insert(QStringLiteral("sigma_eq_max_mpa"), roundDec(gSigEqMax, 2));
    r.outputUnits.insert(QStringLiteral("sigma_eq_max_mpa"), QStringLiteral("MPa"));
    r.outputs.insert(QStringLiteral("max_strength_utilization"), roundDec(gStrUtilMax, 3));
    r.outputUnits.insert(QStringLiteral("max_strength_utilization"), QStringLiteral("1"));
    r.outputs.insert(QStringLiteral("max_deflection_utilization"), roundDec(gDeflUtilMax, 3));
    r.outputUnits.insert(QStringLiteral("max_deflection_utilization"), QStringLiteral("1"));

    const bool balanced = (sol.eqMaxResidual < 1e-3);
    r.details = QJsonObject{
        {QStringLiteral("dimension"), is3d ? QStringLiteral("3d") : QStringLiteral("2d")},
        {QStringLiteral("dof_count"), static_cast<int>(nodes.size()) * dpn},
        {QStringLiteral("displacements"), dispArr},
        {QStringLiteral("reactions"), reactArr},
        {QStringLiteral("members"), membersOut},
        {QStringLiteral("equilibrium_check"), QJsonObject{
            {QStringLiteral("sum_fx_kn"), roundDec(sol.eqSumFxKn, 6)},
            {QStringLiteral("sum_fy_kn"), roundDec(sol.eqSumFyKn, 6)},
            {QStringLiteral("sum_fz_kn"), roundDec(sol.eqSumFzKn, 6)},
            {QStringLiteral("sum_mx_knm"), roundDec(sol.eqSumMxKnm, 6)},
            {QStringLiteral("sum_my_knm"), roundDec(sol.eqSumMyKnm, 6)},
            {QStringLiteral("sum_mz_knm"), roundDec(sol.eqSumMzKnm, 6)},
            {QStringLiteral("max_residual"), roundDec(sol.eqMaxResidual, 6)},
            {QStringLiteral("balanced"), balanced}
        }},
        {QStringLiteral("cad_diagrams"), buildCadDiagramsSpec(nodes, members, sol)}
    };
    return r;
}

AiCalcResult AiSystemSolvers::solveMechanicalToleranceChain(const QJsonObject& inputs,
                                                            const AiCalcProfile& profile,
                                                            const QMap<QString, QString>& inputSources)
{
    Q_UNUSED(inputSources);
    const AiCalcProcedureMeta meta = metaMechanicalToleranceChain();
    if (AiToolCancellation::isCancelled()) {
        return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
    }

    // Mode A: ISO 286 fit / tolerance lookup if "fit" or "hole_class"/"shaft_class" provided without "links"
    const QJsonArray linksArr = inputs.value(QStringLiteral("links")).toArray();
    const QString fitStr = inputs.value(QStringLiteral("fit")).toString().trimmed();
    QString holeCls = inputs.value(QStringLiteral("hole_class")).toString().trimmed();
    QString shaftCls = inputs.value(QStringLiteral("shaft_class")).toString().trimmed();
    double nomMm = 0.0;
    const bool hasNom = readNum(inputs, {QStringLiteral("nominal_mm"), QStringLiteral("D_mm")}, &nomMm);

    if (linksArr.isEmpty() && (!fitStr.isEmpty() || !holeCls.isEmpty() || !shaftCls.isEmpty())) {
        if (!fitStr.isEmpty()) {
            double parsedNom = 0.0;
            QString parsedHole, parsedShaft;
            if (!parseFitString(fitStr, &parsedNom, &parsedHole, &parsedShaft)) {
                return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                                QStringLiteral("Could not parse ISO 286 fit notation '%1' (expected e.g. 'Ø50 H7/g6').").arg(fitStr));
            }
            nomMm = parsedNom;
            if (!parsedHole.isEmpty()) holeCls = parsedHole;
            if (!parsedShaft.isEmpty()) shaftCls = parsedShaft;
        } else if (!hasNom) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                            QStringLiteral("ISO 286 fit calculation requires nominal_mm (or fit string like 'Ø50 H7/g6')."),
                            {QStringLiteral("nominal_mm")});
        }

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = meta.methodologySource;
        r.roundingRule = meta.roundingRule;
        r.outputs.insert(QStringLiteral("nominal_mm"), roundDec(nomMm, 4));
        r.outputUnits.insert(QStringLiteral("nominal_mm"), QStringLiteral("mm"));

        Iso286DeviationResult hRes, sRes;
        if (!holeCls.isEmpty()) {
            hRes = computeIso286Class(nomMm, holeCls);
            if (!hRes.ok) return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, hRes.error);
            r.outputs.insert(QStringLiteral("hole_ES_um"), roundDec(hRes.upperUm, 1));
            r.outputUnits.insert(QStringLiteral("hole_ES_um"), QStringLiteral("um"));
            r.outputs.insert(QStringLiteral("hole_EI_um"), roundDec(hRes.lowerUm, 1));
            r.outputUnits.insert(QStringLiteral("hole_EI_um"), QStringLiteral("um"));
            r.outputs.insert(QStringLiteral("hole_IT_um"), roundDec(hRes.itUm, 1));
            r.outputUnits.insert(QStringLiteral("hole_IT_um"), QStringLiteral("um"));
            r.outputs.insert(QStringLiteral("hole_ES_mm"), roundDec(hRes.upperUm / 1000.0, 4));
            r.outputUnits.insert(QStringLiteral("hole_ES_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("hole_EI_mm"), roundDec(hRes.lowerUm / 1000.0, 4));
            r.outputUnits.insert(QStringLiteral("hole_EI_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("hole_max_mm"), roundDec(nomMm + hRes.upperUm / 1000.0, 4));
            r.outputUnits.insert(QStringLiteral("hole_max_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("hole_min_mm"), roundDec(nomMm + hRes.lowerUm / 1000.0, 4));
            r.outputUnits.insert(QStringLiteral("hole_min_mm"), QStringLiteral("mm"));
        }
        if (!shaftCls.isEmpty()) {
            sRes = computeIso286Class(nomMm, shaftCls);
            if (!sRes.ok) return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, sRes.error);
            r.outputs.insert(QStringLiteral("shaft_es_um"), roundDec(sRes.upperUm, 1));
            r.outputUnits.insert(QStringLiteral("shaft_es_um"), QStringLiteral("um"));
            r.outputs.insert(QStringLiteral("shaft_ei_um"), roundDec(sRes.lowerUm, 1));
            r.outputUnits.insert(QStringLiteral("shaft_ei_um"), QStringLiteral("um"));
            r.outputs.insert(QStringLiteral("shaft_IT_um"), roundDec(sRes.itUm, 1));
            r.outputUnits.insert(QStringLiteral("shaft_IT_um"), QStringLiteral("um"));
            r.outputs.insert(QStringLiteral("shaft_es_mm"), roundDec(sRes.upperUm / 1000.0, 4));
            r.outputUnits.insert(QStringLiteral("shaft_es_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("shaft_ei_mm"), roundDec(sRes.lowerUm / 1000.0, 4));
            r.outputUnits.insert(QStringLiteral("shaft_ei_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("shaft_max_mm"), roundDec(nomMm + sRes.upperUm / 1000.0, 4));
            r.outputUnits.insert(QStringLiteral("shaft_max_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("shaft_min_mm"), roundDec(nomMm + sRes.lowerUm / 1000.0, 4));
            r.outputUnits.insert(QStringLiteral("shaft_min_mm"), QStringLiteral("mm"));
        }

        QJsonObject det{
            {QStringLiteral("nominal_mm"), nomMm},
            {QStringLiteral("hole_class"), holeCls},
            {QStringLiteral("shaft_class"), shaftCls}
        };

        if (hRes.ok && sRes.ok) {
            // Clearance S = D_hole - d_shaft
            const double sMaxUm = hRes.upperUm - sRes.lowerUm;
            const double sMinUm = hRes.lowerUm - sRes.upperUm;
            QString fitType;
            if (sMinUm >= 0.0) {
                fitType = QStringLiteral("clearance");
                r.outputs.insert(QStringLiteral("min_clearance_um"), roundDec(sMinUm, 1));
                r.outputUnits.insert(QStringLiteral("min_clearance_um"), QStringLiteral("um"));
                r.outputs.insert(QStringLiteral("max_clearance_um"), roundDec(sMaxUm, 1));
                r.outputUnits.insert(QStringLiteral("max_clearance_um"), QStringLiteral("um"));
            } else if (sMaxUm <= 0.0) {
                fitType = QStringLiteral("interference");
                r.outputs.insert(QStringLiteral("min_interference_um"), roundDec(-sMaxUm, 1));
                r.outputUnits.insert(QStringLiteral("min_interference_um"), QStringLiteral("um"));
                r.outputs.insert(QStringLiteral("max_interference_um"), roundDec(-sMinUm, 1));
                r.outputUnits.insert(QStringLiteral("max_interference_um"), QStringLiteral("um"));
            } else {
                fitType = QStringLiteral("transition");
                r.outputs.insert(QStringLiteral("max_clearance_um"), roundDec(sMaxUm, 1));
                r.outputUnits.insert(QStringLiteral("max_clearance_um"), QStringLiteral("um"));
                r.outputs.insert(QStringLiteral("max_interference_um"), roundDec(-sMinUm, 1));
                r.outputUnits.insert(QStringLiteral("max_interference_um"), QStringLiteral("um"));
            }
            r.outputs.insert(QStringLiteral("fit_tolerance_um"), roundDec(hRes.itUm + sRes.itUm, 1));
            r.outputUnits.insert(QStringLiteral("fit_tolerance_um"), QStringLiteral("um"));
            det.insert(QStringLiteral("fit_type"), fitType);
            det.insert(QStringLiteral("designation"), QStringLiteral("Ø%1 %2/%3").arg(roundDec(nomMm, 3)).arg(holeCls, shaftCls));
        }
        r.details = det;
        return r;
    }

    // Mode B: Linear Tolerance Chain (direct or inverse)
    if (linksArr.isEmpty()) {
        return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                        QStringLiteral("mechanical_tolerance_chain requires 'links' array or ISO 286 'fit' specification."),
                        {QStringLiteral("links|fit")});
    }

    const QString mode = inputs.value(QStringLiteral("mode")).toString(QStringLiteral("direct")).trimmed().toLower();
    double tSigma = 3.0;
    double riskPct = 0.27;
    if (readNum(inputs, {QStringLiteral("t_sigma")}, &tSigma)) {
        if (tSigma <= 0.0) return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("t_sigma must be > 0."));
    } else if (readNum(inputs, {QStringLiteral("risk_pct")}, &riskPct)) {
        if (riskPct <= 0.0 || riskPct >= 50.0) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("risk_pct must be in (0, 50)."));
        }
        if (riskPct <= 0.15) tSigma = 3.29;
        else if (riskPct <= 0.35) tSigma = 3.0;
        else if (riskPct <= 1.2) tSigma = 2.58;
        else if (riskPct <= 5.0) tSigma = 2.0;
        else tSigma = 1.645;
    }

    struct ChainLink
    {
        QString id;
        double nominalMm = 0.0;
        int dir = 1; // +1 increasing, -1 decreasing
        double esMm = 0.0;
        double eiMm = 0.0;
        double kDist = 1.0;
        bool hasTol = false;
    };
    std::vector<ChainLink> links;
    links.reserve(linksArr.size());

    for (int i = 0; i < linksArr.size(); ++i) {
        const QJsonObject lo = linksArr.at(i).toObject();
        ChainLink lk;
        lk.id = lo.value(QStringLiteral("id")).toString(QStringLiteral("A%1").arg(i + 1));
        if (!readNum(lo, {QStringLiteral("nominal_mm"), QStringLiteral("nominal")}, &lk.nominalMm) || lk.nominalMm <= 0.0) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Link '%1' requires nominal_mm > 0.").arg(lk.id));
        }
        const QJsonValue dv = lo.value(QStringLiteral("direction"));
        if (dv.isString()) {
            const QString ds = dv.toString().trimmed().toLower();
            lk.dir = (ds.startsWith(QLatin1String("dec")) || ds == QStringLiteral("-1") || ds == QStringLiteral("-")) ? -1 : 1;
        } else {
            lk.dir = (dv.toDouble(1.0) < 0.0) ? -1 : 1;
        }
        readNum(lo, {QStringLiteral("k_dist"), QStringLiteral("k")}, &lk.kDist);
        if (lk.kDist <= 0.0) lk.kDist = 1.0;

        const QString clsStr = lo.value(QStringLiteral("tolerance_class")).toString(lo.value(QStringLiteral("iso_class")).toString()).trimmed();
        double esVal = 0.0, eiVal = 0.0;
        if (!clsStr.isEmpty()) {
            const Iso286DeviationResult iso = computeIso286Class(lk.nominalMm, clsStr);
            if (!iso.ok) return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, iso.error);
            lk.esMm = iso.upperUm / 1000.0;
            lk.eiMm = iso.lowerUm / 1000.0;
            lk.hasTol = true;
        } else if (readNum(lo, {QStringLiteral("es_mm"), QStringLiteral("upper_dev_mm")}, &esVal)
                   && readNum(lo, {QStringLiteral("ei_mm"), QStringLiteral("lower_dev_mm")}, &eiVal)) {
            lk.esMm = esVal;
            lk.eiMm = eiVal;
            lk.hasTol = true;
        } else if (readNum(lo, {QStringLiteral("es_um"), QStringLiteral("upper_dev_um")}, &esVal)
                   && readNum(lo, {QStringLiteral("ei_um"), QStringLiteral("lower_dev_um")}, &eiVal)) {
            lk.esMm = esVal / 1000.0;
            lk.eiMm = eiVal / 1000.0;
            lk.hasTol = true;
        } else if (readNum(lo, {QStringLiteral("tolerance_mm"), QStringLiteral("pm_mm")}, &esVal)) {
            lk.esMm = std::fabs(esVal);
            lk.eiMm = -std::fabs(esVal);
            lk.hasTol = true;
        }
        if (lk.hasTol && lk.esMm < lk.eiMm - 1e-12) {
            return makeFail(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                            QStringLiteral("Link '%1' has upper deviation < lower deviation.").arg(lk.id));
        }
        links.push_back(lk);
    }

    double closingNom = 0.0;
    for (const auto& lk : links) closingNom += lk.dir * lk.nominalMm;

    if (mode == QStringLiteral("inverse")) {
        double targetTolMm = 0.0;
        if (!readNum(inputs, {QStringLiteral("target_tolerance_mm"), QStringLiteral("T_delta_mm")}, &targetTolMm) || targetTolMm <= 0.0) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                            QStringLiteral("Inverse tolerance chain requires target_tolerance_mm > 0."),
                            {QStringLiteral("target_tolerance_mm")});
        }
        // Equal-precision (ISO 286 tolerance unit i = 0.45 * D^(1/3) + 0.001 * D in um)
        std::vector<double> unitI(links.size(), 0.0);
        double sumI = 0.0;
        double sumSqKI = 0.0;
        for (size_t k = 0; k < links.size(); ++k) {
            const double D = links[k].nominalMm;
            unitI[k] = (0.45 * std::cbrt(D) + 0.001 * D) / 1000.0; // mm
            sumI += unitI[k];
            sumSqKI += (links[k].kDist * unitI[k]) * (links[k].kDist * unitI[k]);
        }
        const double aMaxMin = targetTolMm / sumI;
        const double aRss = targetTolMm / ((tSigma / 3.0) * std::sqrt(sumSqKI));

        QJsonArray allocArr;
        for (size_t k = 0; k < links.size(); ++k) {
            const double tMM = aMaxMin * unitI[k];
            const double tRss = aRss * unitI[k];
            allocArr.append(QJsonObject{
                {QStringLiteral("id"), links[k].id},
                {QStringLiteral("nominal_mm"), roundDec(links[k].nominalMm, 4)},
                {QStringLiteral("direction"), links[k].dir},
                {QStringLiteral("tolerance_unit_i_um"), roundDec(unitI[k] * 1000.0, 3)},
                {QStringLiteral("max_min_tolerance_mm"), roundDec(tMM, 4)},
                {QStringLiteral("rss_tolerance_mm"), roundDec(tRss, 4)}
            });
        }

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = meta.methodologySource;
        r.roundingRule = meta.roundingRule;
        r.outputs.insert(QStringLiteral("closing_nominal_mm"), roundDec(closingNom, 4));
        r.outputUnits.insert(QStringLiteral("closing_nominal_mm"), QStringLiteral("mm"));
        r.outputs.insert(QStringLiteral("target_tolerance_mm"), roundDec(targetTolMm, 4));
        r.outputUnits.insert(QStringLiteral("target_tolerance_mm"), QStringLiteral("mm"));
        r.outputs.insert(QStringLiteral("equal_precision_factor_max_min"), roundDec(aMaxMin, 2));
        r.outputUnits.insert(QStringLiteral("equal_precision_factor_max_min"), QStringLiteral("i"));
        r.outputs.insert(QStringLiteral("equal_precision_factor_rss"), roundDec(aRss, 2));
        r.outputUnits.insert(QStringLiteral("equal_precision_factor_rss"), QStringLiteral("i"));
        r.details = QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inverse")},
            {QStringLiteral("t_sigma"), tSigma},
            {QStringLiteral("allocated_links"), allocArr}
        };
        return r;
    }

    // Direct chain calculation
    double esDelta = 0.0, eiDelta = 0.0, sumT = 0.0, sumSqKT = 0.0;
    QJsonArray linksOut;
    for (const auto& lk : links) {
        if (!lk.hasTol) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                            QStringLiteral("Direct chain link '%1' is missing deviations (es_mm/ei_mm or tolerance_class).").arg(lk.id));
        }
        const double T = lk.esMm - lk.eiMm;
        if (lk.dir > 0) {
            esDelta += lk.esMm;
            eiDelta += lk.eiMm;
        } else {
            esDelta -= lk.eiMm;
            eiDelta -= lk.esMm;
        }
        sumT += T;
        sumSqKT += (lk.kDist * T) * (lk.kDist * T);
        linksOut.append(QJsonObject{
            {QStringLiteral("id"), lk.id},
            {QStringLiteral("nominal_mm"), roundDec(lk.nominalMm, 4)},
            {QStringLiteral("direction"), lk.dir},
            {QStringLiteral("es_mm"), roundDec(lk.esMm, 4)},
            {QStringLiteral("ei_mm"), roundDec(lk.eiMm, 4)},
            {QStringLiteral("tolerance_mm"), roundDec(T, 4)}
        });
    }

    const double emDelta = 0.5 * (esDelta + eiDelta);
    const double tRss = (tSigma / 3.0) * std::sqrt(sumSqKT);
    const double rssEs = emDelta + 0.5 * tRss;
    const double rssEi = emDelta - 0.5 * tRss;

    AiCalcResult r;
    r.ok = true;
    r.status = AiCalcStatus::Ok;
    r.procedureId = meta.id;
    r.procedureVersion = meta.version;
    r.calcProfileId = profile.id;
    r.methodologySource = meta.methodologySource;
    r.roundingRule = meta.roundingRule;
    r.outputs.insert(QStringLiteral("closing_nominal_mm"), roundDec(closingNom, 4));
    r.outputUnits.insert(QStringLiteral("closing_nominal_mm"), QStringLiteral("mm"));
    r.outputs.insert(QStringLiteral("max_min_ES_mm"), roundDec(esDelta, 4));
    r.outputUnits.insert(QStringLiteral("max_min_ES_mm"), QStringLiteral("mm"));
    r.outputs.insert(QStringLiteral("max_min_EI_mm"), roundDec(eiDelta, 4));
    r.outputUnits.insert(QStringLiteral("max_min_EI_mm"), QStringLiteral("mm"));
    r.outputs.insert(QStringLiteral("max_min_tolerance_mm"), roundDec(sumT, 4));
    r.outputUnits.insert(QStringLiteral("max_min_tolerance_mm"), QStringLiteral("mm"));
    r.outputs.insert(QStringLiteral("rss_ES_mm"), roundDec(rssEs, 4));
    r.outputUnits.insert(QStringLiteral("rss_ES_mm"), QStringLiteral("mm"));
    r.outputs.insert(QStringLiteral("rss_EI_mm"), roundDec(rssEi, 4));
    r.outputUnits.insert(QStringLiteral("rss_EI_mm"), QStringLiteral("mm"));
    r.outputs.insert(QStringLiteral("rss_tolerance_mm"), roundDec(tRss, 4));
    r.outputUnits.insert(QStringLiteral("rss_tolerance_mm"), QStringLiteral("mm"));
    r.details = QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("direct")},
        {QStringLiteral("t_sigma"), tSigma},
        {QStringLiteral("midpoint_deviation_mm"), roundDec(emDelta, 4)},
        {QStringLiteral("links"), linksOut}
    };
    return r;
}

// ============================================================================
// PART 3: HYDRAULIC & VENTILATION NETWORK SOLVER (hydraulic_duct_network_solver)
// ============================================================================

AiCalcResult AiSystemSolvers::solveHydraulicDuctNetwork(const QJsonObject& inputs,
                                                        const AiCalcProfile& profile,
                                                        const QMap<QString, QString>& inputSources)
{
    Q_UNUSED(inputSources);
    const AiCalcProcedureMeta meta = metaHydraulicDuctNetwork();
    if (AiToolCancellation::isCancelled()) {
        return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
    }

    const QJsonArray nodesArr = inputs.value(QStringLiteral("nodes")).toArray();
    QJsonArray branchesArr = inputs.value(QStringLiteral("branches")).toArray();
    if (branchesArr.isEmpty()) branchesArr = inputs.value(QStringLiteral("edges")).toArray();
    if (branchesArr.isEmpty()) branchesArr = inputs.value(QStringLiteral("pipes")).toArray();
    if (branchesArr.isEmpty()) branchesArr = inputs.value(QStringLiteral("ducts")).toArray();

    QStringList missing;
    if (nodesArr.size() < 2) missing.append(QStringLiteral("nodes (min 2)"));
    if (branchesArr.isEmpty()) missing.append(QStringLiteral("branches (min 1)"));
    if (!missing.isEmpty()) {
        return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                        QStringLiteral("hydraulic_duct_network_solver requires at least 2 nodes and 1 branch."), missing);
    }

    const QString medium = inputs.value(QStringLiteral("medium")).toString(QStringLiteral("water")).trimmed().toLower();
    const bool isAir = (medium == QStringLiteral("air") || medium == QStringLiteral("ventilation"));
    const bool isGlycol = (medium == QStringLiteral("glycol") || medium == QStringLiteral("ethylene_glycol") || medium == QStringLiteral("propylene_glycol"));

    double tempC = isAir ? 20.0 : 20.0;
    readNum(inputs, {QStringLiteral("fluid_temp_c"), QStringLiteral("temp_c"), QStringLiteral("air_temp_c")}, &tempC);
    double glycolPct = 35.0;
    readNum(inputs, {QStringLiteral("glycol_pct")}, &glycolPct);

    double rho = 998.0;
    double nu = 1.004e-6;
    if (isAir) {
        rho = 1.293 * (273.15 / (273.15 + tempC));
        nu = 1.328e-5 * std::pow((273.15 + tempC) / 273.15, 1.75);
    } else if (isGlycol) {
        const double f = std::clamp(glycolPct / 100.0, 0.1, 0.6);
        rho = 1000.0 + 135.0 * f - 0.45 * std::max(0.0, tempC - 20.0);
        nu = (1.0e-6 + 6.5e-6 * f) * std::exp(-0.025 * (tempC - 20.0));
    } else {
        rho = std::max(900.0, 1000.0 - 0.0178 * std::pow(std::fabs(tempC - 4.0), 1.7));
        nu = 1.787e-6 / (1.0 + 0.03368 * tempC + 0.000221 * tempC * tempC);
    }

    const bool autoSizeGlobal = inputs.value(QStringLiteral("auto_size")).toBool(true);
    double maxVel = isAir ? 6.0 : 1.5;
    double maxUnitLoss = isAir ? 1.5 : 250.0;
    double pumpEff = isAir ? 0.65 : 0.70;
    double reserveFactor = 1.0;
    readNum(inputs, {QStringLiteral("max_velocity_ms")}, &maxVel);
    readNum(inputs, {QStringLiteral("max_unit_loss_pa_m"), QStringLiteral("max_unit_head_loss_pa_m")}, &maxUnitLoss);
    readNum(inputs, {QStringLiteral("pump_efficiency"), QStringLiteral("fan_efficiency"), QStringLiteral("eta")}, &pumpEff);
    readNum(inputs, {QStringLiteral("reserve_head_factor")}, &reserveFactor);
    if (maxVel <= 0.0 || maxUnitLoss <= 0.0 || pumpEff <= 0.0 || pumpEff > 1.0 || reserveFactor <= 0.0) {
        return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                        QStringLiteral("Invalid hydraulic constraints (require positive velocity, unit loss, reserve, and 0 < eta <= 1)."));
    }

    struct NetNode
    {
        QString id;
        QString role; // source | junction | terminal
        double demandM3s = 0.0;
        double elevationM = 0.0;
    };
    std::vector<NetNode> nodes;
    QMap<QString, int> nodeIdx;
    int sourceIdx = -1;

    for (int i = 0; i < nodesArr.size(); ++i) {
        const QJsonObject no = nodesArr.at(i).toObject();
        NetNode nd;
        nd.id = no.value(QStringLiteral("id")).toString(QStringLiteral("N%1").arg(i + 1)).trimmed();
        nd.role = no.value(QStringLiteral("role")).toString(QStringLiteral("junction")).trimmed().toLower();
        double qv = 0.0;
        if (readNum(no, {QStringLiteral("demand_m3s")}, &qv)) nd.demandM3s = qv;
        else if (readNum(no, {QStringLiteral("demand_ls")}, &qv)) nd.demandM3s = qv / 1000.0;
        else if (readNum(no, {QStringLiteral("demand_m3h")}, &qv)) nd.demandM3s = qv / 3600.0;
        if (nd.demandM3s < -1e-12) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Node '%1' has negative demand.").arg(nd.id));
        }
        readNum(no, {QStringLiteral("elevation_m"), QStringLiteral("z_m")}, &nd.elevationM);
        if (nd.role == QStringLiteral("source") && sourceIdx < 0) sourceIdx = i;
        nodeIdx.insert(nd.id, i);
        nodes.push_back(nd);
    }
    if (sourceIdx < 0) sourceIdx = 0;

    struct NetBranch
    {
        QString id;
        int u = -1;
        int v = -1;
        double lengthM = 0.0;
        QString shape = QStringLiteral("round"); // round | rectangular
        double dMm = 0.0;
        double wMm = 0.0;
        double hMm = 0.0;
        bool fixedSize = false;
        double zeta = 0.0;
        double roughnessMm = 0.1;
        double equipDpPa = 0.0;
        double flowM3s = 0.0; // signed: positive from u -> v

        double areaM2() const
        {
            if (shape == QStringLiteral("rectangular")) return (wMm * 1e-3) * (hMm * 1e-3);
            const double d = dMm * 1e-3;
            return kPi * d * d / 4.0;
        }
        double dhM() const
        {
            if (shape == QStringLiteral("rectangular")) {
                const double w = wMm * 1e-3, h = hMm * 1e-3;
                return (w + h > 0.0) ? (2.0 * w * h / (w + h)) : 0.0;
            }
            return dMm * 1e-3;
        }
    };

    std::vector<NetBranch> branches;
    branches.reserve(branchesArr.size());
    std::vector<std::vector<std::pair<int, int>>> adj(nodes.size()); // (neighborNode, branchIdx)

    for (int i = 0; i < branchesArr.size(); ++i) {
        const QJsonObject bo = branchesArr.at(i).toObject();
        NetBranch b;
        b.id = bo.value(QStringLiteral("id")).toString(QStringLiteral("B%1").arg(i + 1)).trimmed();
        const QString fId = bo.value(QStringLiteral("from")).toString().trimmed();
        const QString tId = bo.value(QStringLiteral("to")).toString().trimmed();
        if (!nodeIdx.contains(fId) || !nodeIdx.contains(tId)) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Branch '%1' references unknown node(s) '%2' -> '%3'.").arg(b.id, fId, tId));
        }
        b.u = nodeIdx.value(fId);
        b.v = nodeIdx.value(tId);
        if (b.u == b.v) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Branch '%1' is a self-loop.").arg(b.id));
        }
        if (!readNum(bo, {QStringLiteral("length_m"), QStringLiteral("L_m")}, &b.lengthM) || b.lengthM <= 0.0) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Branch '%1' requires length_m > 0.").arg(b.id));
        }
        b.shape = bo.value(QStringLiteral("shape")).toString(QStringLiteral("round")).trimmed().toLower();
        b.roughnessMm = isAir ? 0.15 : 0.10;
        readNum(bo, {QStringLiteral("roughness_mm")}, &b.roughnessMm);
        readNum(bo, {QStringLiteral("zeta_local"), QStringLiteral("zeta")}, &b.zeta);
        readNum(bo, {QStringLiteral("equipment_dp_pa")}, &b.equipDpPa);

        if (b.shape == QStringLiteral("rectangular")) {
            const bool hasW = readNum(bo, {QStringLiteral("width_mm"), QStringLiteral("W_mm")}, &b.wMm);
            const bool hasH = readNum(bo, {QStringLiteral("height_mm"), QStringLiteral("H_mm")}, &b.hMm);
            if (hasW && hasH && b.wMm > 0.0 && b.hMm > 0.0) b.fixedSize = true;
        } else {
            if (readNum(bo, {QStringLiteral("DN_mm"), QStringLiteral("diameter_mm"), QStringLiteral("D_mm")}, &b.dMm) && b.dMm > 0.0) {
                b.fixedSize = true;
            }
        }
        if (!b.fixedSize && !autoSizeGlobal) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                            QStringLiteral("Branch '%1' has no diameter/size and auto_size is false.").arg(b.id));
        }
        adj[b.u].push_back({b.v, i});
        adj[b.v].push_back({b.u, i});
        branches.push_back(b);
    }

    // Check connectivity from source and build BFS spanning tree
    const int nN = static_cast<int>(nodes.size());
    const int nB = static_cast<int>(branches.size());
    std::vector<int> parentNode(nN, -1);
    std::vector<int> parentEdge(nN, -1);
    std::vector<int> depth(nN, -1);
    std::vector<int> bfsOrder;
    std::vector<bool> isTreeEdge(nB, false);

    depth[sourceIdx] = 0;
    bfsOrder.push_back(sourceIdx);
    for (size_t head = 0; head < bfsOrder.size(); ++head) {
        const int cur = bfsOrder[head];
        for (const auto& [nxt, ei] : adj[cur]) {
            if (depth[nxt] < 0) {
                depth[nxt] = depth[cur] + 1;
                parentNode[nxt] = cur;
                parentEdge[nxt] = ei;
                isTreeEdge[ei] = true;
                bfsOrder.push_back(nxt);
            }
        }
    }
    for (int i = 0; i < nN; ++i) {
        if (depth[i] < 0) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Disconnected hydraulic/duct network: node '%1' is unreachable from source '%2'.")
                                .arg(nodes[i].id, nodes[sourceIdx].id));
        }
    }

    double totalDemandM3s = 0.0;
    for (int i = 0; i < nN; ++i) {
        if (i != sourceIdx) totalDemandM3s += nodes[i].demandM3s;
    }
    if (totalDemandM3s <= 1e-12) {
        return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                        QStringLiteral("Total network demand must be > 0."));
    }

    // Initialize spanning-tree flows (bottom-up exact continuity)
    std::vector<double> subDemand(nN, 0.0);
    for (int i = 0; i < nN; ++i) {
        subDemand[i] = (i == sourceIdx) ? 0.0 : nodes[i].demandM3s;
    }
    for (int idx = static_cast<int>(bfsOrder.size()) - 1; idx >= 1; --idx) {
        const int v = bfsOrder[idx];
        const int p = parentNode[v];
        const int ei = parentEdge[v];
        const double q = subDemand[v];
        // Branch orientation: positive u -> v
        branches[ei].flowM3s = (branches[ei].u == p) ? q : -q;
        subDemand[p] += q;
    }

    // Helper: Darcy-Weisbach + local head loss for branch at given flow Q (m3/s)
    auto calcBranchDp = [&](const NetBranch& b, double qM3s, double* velOut = nullptr, double* lambdaOut = nullptr, double* unitLossOut = nullptr) -> double {
        const double A = b.areaM2();
        const double dh = b.dhM();
        if (A <= 1e-12 || dh <= 1e-12) return 0.0;
        const double v = std::fabs(qM3s) / A;
        if (velOut) *velOut = v;
        if (v < 1e-10) {
            if (lambdaOut) *lambdaOut = 0.02;
            if (unitLossOut) *unitLossOut = 0.0;
            return 0.0;
        }
        const double re = v * dh / nu;
        double lam = 0.02;
        if (re < 2300.0) {
            lam = std::max(0.01, 64.0 / std::max(re, 1.0));
        } else {
            const double ke = (b.roughnessMm * 1e-3) / dh;
            lam = 0.11 * std::pow(ke + 68.0 / re, 0.25);
        }
        const double dyn = 0.5 * rho * v * v;
        const double dpFric = lam * (b.lengthM / dh) * dyn;
        const double dpLoc = b.zeta * dyn;
        if (lambdaOut) *lambdaOut = lam;
        if (unitLossOut) *unitLossOut = (b.lengthM > 0.0) ? (dpFric / b.lengthM) : 0.0;
        const double mag = dpFric + dpLoc + (std::fabs(qM3s) > 1e-9 ? b.equipDpPa : 0.0);
        return (qM3s >= 0.0) ? mag : -mag;
    };

    // Auto-size unsized branches from standard pipe / duct catalogs
    static const std::vector<double> kPipeDn = {15, 20, 25, 32, 40, 50, 65, 80, 100, 125, 150, 200, 250, 300, 350, 400, 450, 500};
    static const std::vector<double> kRoundDuct = {100, 125, 140, 160, 180, 200, 224, 250, 280, 315, 355, 400, 450, 500, 560, 630, 710, 800, 900, 1000, 1120, 1250};
    static const std::vector<std::pair<double, double>> kRectDuct = {
        {150, 100}, {200, 100}, {200, 150}, {250, 150}, {250, 200}, {300, 150}, {300, 200},
        {350, 200}, {400, 200}, {400, 250}, {450, 250}, {500, 250}, {500, 300}, {600, 300},
        {600, 400}, {700, 400}, {800, 400}, {800, 500}, {1000, 500}, {1000, 600}, {1200, 600}, {1400, 700}, {1600, 800}
    };

    auto autoSizeBranch = [&](NetBranch& b, double designQ) {
        if (b.fixedSize) return;
        const double qAbs = std::max(std::fabs(designQ), totalDemandM3s * 0.05);
        if (b.shape == QStringLiteral("rectangular")) {
            b.wMm = kRectDuct.back().first;
            b.hMm = kRectDuct.back().second;
            for (const auto& [w, h] : kRectDuct) {
                b.wMm = w; b.hMm = h;
                double vel = 0.0, ul = 0.0;
                calcBranchDp(b, qAbs, &vel, nullptr, &ul);
                if (vel <= maxVel && ul <= maxUnitLoss) break;
            }
        } else {
            const auto& cat = isAir ? kRoundDuct : kPipeDn;
            b.dMm = cat.back();
            for (double d : cat) {
                b.dMm = d;
                double vel = 0.0, ul = 0.0;
                calcBranchDp(b, qAbs, &vel, nullptr, &ul);
                if (vel <= maxVel && ul <= maxUnitLoss) break;
            }
        }
    };

    for (NetBranch& b : branches) {
        autoSizeBranch(b, b.flowM3s);
    }

    // Build fundamental cycles for non-tree edges (chords)
    struct CycleEdge { int edgeIdx; int sign; }; // sign = +1 if cycle traverses u->v, -1 if v->u
    std::vector<std::vector<CycleEdge>> loops;

    for (int ei = 0; ei < nB; ++ei) {
        if (isTreeEdge[ei]) continue;
        // Cycle: chord u -> v, then tree path v -> LCA -> u
        std::vector<CycleEdge> cyc;
        cyc.push_back({ei, +1});
        int a = branches[ei].v;
        int bNode = branches[ei].u;
        std::vector<CycleEdge> pathA, pathB;
        while (depth[a] > depth[bNode]) {
            const int pe = parentEdge[a];
            const int pn = parentNode[a];
            // Moving a -> pn: if branch is pn->a then reversed (-1), else +1
            pathA.push_back({pe, (branches[pe].u == a) ? +1 : -1});
            a = pn;
        }
        while (depth[bNode] > depth[a]) {
            const int pe = parentEdge[bNode];
            const int pn = parentNode[bNode];
            // Later reversed (pn -> bNode): if branch is pn->bNode then +1, else -1
            pathB.push_back({pe, (branches[pe].u == pn) ? +1 : -1});
            bNode = pn;
        }
        while (a != bNode) {
            const int pea = parentEdge[a], pna = parentNode[a];
            pathA.push_back({pea, (branches[pea].u == a) ? +1 : -1});
            a = pna;
            const int peb = parentEdge[bNode], pnb = parentNode[bNode];
            pathB.push_back({peb, (branches[peb].u == pnb) ? +1 : -1});
            bNode = pnb;
        }
        for (const auto& ce : pathA) cyc.push_back(ce);
        for (int k = static_cast<int>(pathB.size()) - 1; k >= 0; --k) cyc.push_back(pathB[k]);
        loops.push_back(std::move(cyc));
    }

    bool hcConverged = true;
    int hcIterations = 0;
    double maxLoopResidPa = 0.0;

    if (!loops.empty()) {
        hcConverged = false;
        for (int iter = 1; iter <= 250; ++iter) {
            if (AiToolCancellation::isCancelled()) {
                return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
            }
            hcIterations = iter;
            maxLoopResidPa = 0.0;
            for (const auto& cyc : loops) {
                double sumH = 0.0;
                double sumD = 0.0;
                for (const auto& ce : cyc) {
                    const NetBranch& br = branches[ce.edgeIdx];
                    const double q = br.flowM3s;
                    const double h = calcBranchDp(br, q);
                    sumH += ce.sign * h;
                    const double dq = std::max(1e-7, std::fabs(q) * 1e-4);
                    const double dhDq = (calcBranchDp(br, q + dq) - calcBranchDp(br, q - dq)) / (2.0 * dq);
                    sumD += std::max(1e-3, std::fabs(dhDq));
                }
                maxLoopResidPa = std::max(maxLoopResidPa, std::fabs(sumH));
                if (sumD > 1e-9) {
                    const double deltaQ = -0.85 * (sumH / sumD);
                    for (const auto& ce : cyc) {
                        branches[ce.edgeIdx].flowM3s += ce.sign * deltaQ;
                    }
                }
            }
            if (maxLoopResidPa < 1e-2) {
                hcConverged = true;
                break;
            }
        }
        // Final residual recomputation after last update
        maxLoopResidPa = 0.0;
        for (const auto& cyc : loops) {
            double sumH = 0.0;
            for (const auto& ce : cyc) sumH += ce.sign * calcBranchDp(branches[ce.edgeIdx], branches[ce.edgeIdx].flowM3s);
            maxLoopResidPa = std::max(maxLoopResidPa, std::fabs(sumH));
        }
        if (maxLoopResidPa < 1.0) hcConverged = true;
    }

    // Compute cumulative pressure drop from source to every node along the spanning tree
    // (In a converged looped network, all paths have identical dP within maxLoopResidPa!)
    std::vector<double> nodeDpPa(nN, 0.0);
    for (size_t idx = 1; idx < bfsOrder.size(); ++idx) {
        const int v = bfsOrder[idx];
        const int p = parentNode[v];
        const int ei = parentEdge[v];
        const double dpSigned = calcBranchDp(branches[ei], branches[ei].flowM3s);
        // If branch is p->v, flow p->v loses dpSigned; if branch is v->p, moving p->v loses -dpSigned
        const double stepDp = (branches[ei].u == p) ? dpSigned : -dpSigned;
        const double hydroDp = isAir ? 0.0 : (rho * 9.80665 * (nodes[v].elevationM - nodes[p].elevationM));
        nodeDpPa[v] = nodeDpPa[p] + stepDp + hydroDp;
    }

    // Identify terminals and governing path
    int govNodeIdx = -1;
    double govDpPa = -1.0;
    std::vector<int> terminalIndices;
    for (int i = 0; i < nN; ++i) {
        if (i != sourceIdx && (nodes[i].role == QStringLiteral("terminal") || nodes[i].demandM3s > 1e-12)) {
            terminalIndices.push_back(i);
            if (nodeDpPa[i] > govDpPa) {
                govDpPa = nodeDpPa[i];
                govNodeIdx = i;
            }
        }
    }
    if (govDpPa < 0.0) govDpPa = 0.0;

    // Build balancing report for all terminals
    QJsonArray balArr;
    for (int ti : terminalIndices) {
        const double pathDp = std::max(0.0, nodeDpPa[ti]);
        const double excessPa = std::max(0.0, govDpPa - pathDp);
        const bool isGov = (ti == govNodeIdx);
        const double qM3h = nodes[ti].demandM3s * 3600.0;
        double kv = 0.0;
        double reqZeta = 0.0;
        double orificeMm = 0.0;
        if (!isGov && excessPa > 1.0 && nodes[ti].demandM3s > 1e-12) {
            const double dpBar = excessPa / 1e5;
            const double sg = std::max(0.001, rho / 1000.0);
            kv = qM3h / std::sqrt(dpBar / sg);
            const int pe = parentEdge[ti];
            if (pe >= 0) {
                const double vel = std::fabs(branches[pe].flowM3s) / std::max(1e-9, branches[pe].areaM2());
                const double dyn = 0.5 * rho * vel * vel;
                if (dyn > 1e-6) {
                    reqZeta = excessPa / dyn;
                    const double dhMm = branches[pe].dhM() * 1000.0;
                    orificeMm = std::clamp(dhMm / std::sqrt(1.0 + std::sqrt(reqZeta / 1.5)), dhMm * 0.25, dhMm * 0.95);
                }
            }
        }
        balArr.append(QJsonObject{
            {QStringLiteral("terminal"), nodes[ti].id},
            {QStringLiteral("demand_ls"), roundDec(nodes[ti].demandM3s * 1000.0, 3)},
            {QStringLiteral("path_dp_pa"), roundDec(pathDp, 1)},
            {QStringLiteral("excess_dp_pa"), roundDec(excessPa, 1)},
            {QStringLiteral("is_governing"), isGov},
            {QStringLiteral("required_kv_m3h_bar"), roundDec(kv, 3)},
            {QStringLiteral("required_zeta"), roundDec(reqZeta, 2)},
            {QStringLiteral("orifice_diameter_mm"), roundDec(orificeMm, 1)}
        });
    }

    // Build branch results
    QJsonArray branchesOut;
    double maxVelObserved = 0.0;
    for (const NetBranch& b : branches) {
        double vel = 0.0, lam = 0.0, ul = 0.0;
        const double dp = calcBranchDp(b, b.flowM3s, &vel, &lam, &ul);
        maxVelObserved = std::max(maxVelObserved, vel);
        QJsonObject bo{
            {QStringLiteral("id"), b.id},
            {QStringLiteral("from"), nodes[b.u].id},
            {QStringLiteral("to"), nodes[b.v].id},
            {QStringLiteral("length_m"), roundDec(b.lengthM, 2)},
            {QStringLiteral("shape"), b.shape},
            {QStringLiteral("flow_ls"), roundDec(b.flowM3s * 1000.0, 3)},
            {QStringLiteral("flow_m3h"), roundDec(b.flowM3s * 3600.0, 3)},
            {QStringLiteral("velocity_ms"), roundDec(vel, 3)},
            {QStringLiteral("lambda"), roundDec(lam, 4)},
            {QStringLiteral("unit_loss_pa_m"), roundDec(ul, 2)},
            {QStringLiteral("dp_pa"), roundDec(std::fabs(dp), 1)}
        };
        if (b.shape == QStringLiteral("rectangular")) {
            bo.insert(QStringLiteral("width_mm"), roundDec(b.wMm, 0));
            bo.insert(QStringLiteral("height_mm"), roundDec(b.hMm, 0));
        } else {
            bo.insert(QStringLiteral("diameter_mm"), roundDec(b.dMm, 0));
        }
        branchesOut.append(bo);
    }

    const double hReqPa = govDpPa * reserveFactor;
    const double hReqKpa = hReqPa / 1000.0;
    const double hReqM = hReqPa / (rho * 9.80665);
    const double pHydKw = (totalDemandM3s * hReqPa) / 1000.0;
    const double pShaftKw = pHydKw / pumpEff;

    AiCalcResult r;
    r.ok = true;
    r.status = AiCalcStatus::Ok;
    r.procedureId = meta.id;
    r.procedureVersion = meta.version;
    r.calcProfileId = profile.id;
    r.methodologySource = meta.methodologySource;
    r.roundingRule = meta.roundingRule;

    r.outputs.insert(QStringLiteral("Q_sum_ls"), roundDec(totalDemandM3s * 1000.0, 3));
    r.outputUnits.insert(QStringLiteral("Q_sum_ls"), QStringLiteral("l/s"));
    r.outputs.insert(QStringLiteral("Q_sum_m3h"), roundDec(totalDemandM3s * 3600.0, 3));
    r.outputUnits.insert(QStringLiteral("Q_sum_m3h"), QStringLiteral("m3/h"));
    r.outputs.insert(QStringLiteral("H_req_pa"), roundDec(hReqPa, 1));
    r.outputUnits.insert(QStringLiteral("H_req_pa"), QStringLiteral("Pa"));
    r.outputs.insert(QStringLiteral("H_req_kpa"), roundDec(hReqKpa, 3));
    r.outputUnits.insert(QStringLiteral("H_req_kpa"), QStringLiteral("kPa"));
    r.outputs.insert(QStringLiteral("H_req_m"), roundDec(hReqM, 3));
    r.outputUnits.insert(QStringLiteral("H_req_m"), QStringLiteral("m"));
    r.outputs.insert(QStringLiteral("P_hydraulic_kw"), roundDec(pHydKw, 4));
    r.outputUnits.insert(QStringLiteral("P_hydraulic_kw"), QStringLiteral("kW"));
    r.outputs.insert(QStringLiteral("P_shaft_kw"), roundDec(pShaftKw, 4));
    r.outputUnits.insert(QStringLiteral("P_shaft_kw"), QStringLiteral("kW"));
    r.outputs.insert(QStringLiteral("max_velocity_ms"), roundDec(maxVelObserved, 3));
    r.outputUnits.insert(QStringLiteral("max_velocity_ms"), QStringLiteral("m/s"));

    r.details = QJsonObject{
        {QStringLiteral("medium"), medium},
        {QStringLiteral("density_kg_m3"), roundDec(rho, 3)},
        {QStringLiteral("loop_count"), static_cast<int>(loops.size())},
        {QStringLiteral("hardy_cross_converged"), hcConverged},
        {QStringLiteral("hardy_cross_iterations"), hcIterations},
        {QStringLiteral("max_loop_residual_pa"), roundDec(maxLoopResidPa, 4)},
        {QStringLiteral("governing_terminal"), govNodeIdx >= 0 ? nodes[govNodeIdx].id : QString()},
        {QStringLiteral("branches"), branchesOut},
        {QStringLiteral("balancing"), balArr},
        {QStringLiteral("operating_point"), QJsonObject{
            {QStringLiteral("machine"), isAir ? QStringLiteral("fan") : QStringLiteral("pump")},
            {QStringLiteral("Q_m3h"), roundDec(totalDemandM3s * 3600.0, 2)},
            {QStringLiteral("H_pa"), roundDec(hReqPa, 1)},
            {QStringLiteral("H_m"), roundDec(hReqM, 2)},
            {QStringLiteral("P_shaft_kw"), roundDec(pShaftKw, 3)},
            {QStringLiteral("efficiency"), pumpEff}
        }}
    };
    return r;
}

// ============================================================================
// PART 4: ELECTRICAL DISTRIBUTION TREE SOLVER (electrical_distribution_tree)
// ============================================================================

AiCalcResult AiSystemSolvers::solveElectricalDistributionTree(const QJsonObject& inputs,
                                                              const AiCalcProfile& profile,
                                                              const QMap<QString, QString>& inputSources)
{
    Q_UNUSED(inputSources);
    const AiCalcProcedureMeta meta = metaElectricalDistributionTree();
    if (AiToolCancellation::isCancelled()) {
        return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
    }

    const QJsonObject srcObj = inputs.value(QStringLiteral("source")).toObject();
    const QJsonArray nodesArr = inputs.value(QStringLiteral("nodes")).toArray();
    if (srcObj.isEmpty() || nodesArr.isEmpty()) {
        return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                        QStringLiteral("electrical_distribution_tree requires 'source' object and non-empty 'nodes' array."),
                        {QStringLiteral("source"), QStringLiteral("nodes")});
    }

    double uLineV = profile.threePhaseVoltageV;
    double uPhaseV = profile.singlePhaseVoltageV;
    readNum(srcObj, {QStringLiteral("U_line_v"), QStringLiteral("U_v")}, &uLineV);
    readNum(srcObj, {QStringLiteral("U_phase_v")}, &uPhaseV);
    if (uLineV <= 0.0 || uPhaseV <= 0.0) {
        return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("Source voltages must be > 0."));
    }

    double trKva = 0.0, trUkPct = 0.0, rSysMohm = 0.0, xSysMohm = 0.0;
    readNum(srcObj, {QStringLiteral("transformer_kva")}, &trKva);
    readNum(srcObj, {QStringLiteral("uk_pct"), QStringLiteral("transformer_uk_pct")}, &trUkPct);
    readNum(srcObj, {QStringLiteral("r_sys_mohm")}, &rSysMohm);
    readNum(srcObj, {QStringLiteral("x_sys_mohm")}, &xSysMohm);

    double rSrcOhm = rSysMohm / 1000.0;
    double xSrcOhm = xSysMohm / 1000.0;
    if (trKva > 0.0 && trUkPct > 0.0) {
        const double zTr = (trUkPct / 100.0) * (uLineV * uLineV) / (trKva * 1000.0);
        const double rTr = 0.25 * zTr;
        const double xTr = std::sqrt(std::max(0.0, zTr * zTr - rTr * rTr));
        rSrcOhm += rTr;
        xSrcOhm += xTr;
    }
    const double zSrcOhm = std::hypot(rSrcOhm, xSrcOhm);
    if (zSrcOhm <= 1e-9) {
        return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                        QStringLiteral("Short-circuit calculation requires non-zero source/transformer impedance (transformer_kva + uk_pct or r_sys_mohm/x_sys_mohm)."));
    }

    double maxDropPct = profile.defaultMaxDropPct;
    double tempC = 70.0;
    readNum(inputs, {QStringLiteral("max_voltage_drop_pct")}, &maxDropPct);
    readNum(inputs, {QStringLiteral("temp_c")}, &tempC);

    struct ElecNode
    {
        QString id;
        QString parentId;
        int parentIdx = -1;
        QString kind; // source | panel | load
        QString name;
        std::vector<int> children;

        // Inputs
        double pRatedKw = 0.0;
        double cosPhi = 0.85;
        double kd = 1.0;
        double ks = 1.0;
        int phases = 3;
        double lengthM = 0.0;
        QString material = QStringLiteral("cu");
        double sMm2 = 0.0;
        bool autoSize = true;
        QString mcbCurve = QStringLiteral("C");
        double inFixedA = 0.0;

        // Computed
        double pKw = 0.0;
        double qKvar = 0.0;
        double sKva = 0.0;
        double effCosPhi = 0.85;
        double ibA = 0.0;
        double inA = 0.0;
        double izA = 0.0;
        double branchDuPct = 0.0;
        double cumDuPct = 0.0;
        double r1Ohm = 0.0;
        double x1Ohm = 0.0;
        double rLoopOhm = 0.0;
        double xLoopOhm = 0.0;
        double ik3Ka = 0.0;
        double ik1Ka = 0.0;
        bool coordOk = true;
        bool dropOk = true;
        bool tripOk = true;
        bool selectivityOk = true;
        double selectivityRatio = 0.0;
        QString cableSpec;
    };

    std::vector<ElecNode> tree;
    QMap<QString, int> idToIdx;

    // Index 0 = source
    ElecNode srcNode;
    srcNode.id = srcObj.value(QStringLiteral("id")).toString(QStringLiteral("TP1")).trimmed();
    srcNode.kind = QStringLiteral("source");
    srcNode.name = srcObj.value(QStringLiteral("name")).toString(srcNode.id);
    srcNode.r1Ohm = rSrcOhm;
    srcNode.x1Ohm = xSrcOhm;
    srcNode.rLoopOhm = rSrcOhm;
    srcNode.xLoopOhm = xSrcOhm;
    idToIdx.insert(srcNode.id, 0);
    tree.push_back(srcNode);

    for (int i = 0; i < nodesArr.size(); ++i) {
        const QJsonObject no = nodesArr.at(i).toObject();
        ElecNode en;
        en.id = no.value(QStringLiteral("id")).toString(QStringLiteral("E%1").arg(i + 1)).trimmed();
        if (idToIdx.contains(en.id)) {
            return makeFail(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                            QStringLiteral("Duplicate electrical node id '%1'.").arg(en.id));
        }
        en.parentId = no.value(QStringLiteral("parent")).toString(srcNode.id).trimmed();
        en.kind = no.value(QStringLiteral("kind")).toString(QStringLiteral("load")).trimmed().toLower();
        en.name = no.value(QStringLiteral("name")).toString(en.id);
        readNum(no, {QStringLiteral("P_kw"), QStringLiteral("p_kw")}, &en.pRatedKw);
        readNum(no, {QStringLiteral("cos_phi")}, &en.cosPhi);
        readNum(no, {QStringLiteral("kd")}, &en.kd);
        readNum(no, {QStringLiteral("ks"), QStringLiteral("simultaneity")}, &en.ks);
        en.phases = no.value(QStringLiteral("phases")).toInt(3);
        if (en.phases != 1 && en.phases != 3) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Node '%1' phases must be 1 or 3.").arg(en.id));
        }
        const QJsonObject fObj = no.contains(QStringLiteral("feeder")) ? no.value(QStringLiteral("feeder")).toObject() : no;
        readNum(fObj, {QStringLiteral("length_m"), QStringLiteral("L_m")}, &en.lengthM);
        en.material = fObj.value(QStringLiteral("material")).toString(QStringLiteral("cu")).trimmed().toLower();
        const bool hasS = readNum(fObj, {QStringLiteral("S_mm2"), QStringLiteral("s_mm2")}, &en.sMm2);
        en.autoSize = fObj.value(QStringLiteral("auto_size")).toBool(!hasS);
        if (!en.autoSize && en.sMm2 <= 0.0) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Node '%1' requires positive S_mm2 when auto_size is false.").arg(en.id));
        }
        en.mcbCurve = fObj.value(QStringLiteral("mcb_curve")).toString(QStringLiteral("C")).trimmed().toUpper();
        readNum(fObj, {QStringLiteral("In_a"), QStringLiteral("mcb_a")}, &en.inFixedA);

        if (en.cosPhi <= 0.0 || en.cosPhi > 1.0 || en.kd <= 0.0 || en.kd > 1.0 || en.ks <= 0.0 || en.ks > 1.0) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Node '%1' has out-of-domain cos_phi/kd/ks.").arg(en.id));
        }
        if (en.kind == QStringLiteral("load") && en.pRatedKw <= 0.0) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Load node '%1' requires P_kw > 0.").arg(en.id));
        }
        idToIdx.insert(en.id, static_cast<int>(tree.size()));
        tree.push_back(en);
    }

    // Link parents & validate acyclic tree
    for (size_t i = 1; i < tree.size(); ++i) {
        if (!idToIdx.contains(tree[i].parentId)) {
            return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                            QStringLiteral("Node '%1' references unknown parent '%2'.").arg(tree[i].id, tree[i].parentId));
        }
        const int pIdx = idToIdx.value(tree[i].parentId);
        tree[i].parentIdx = pIdx;
        tree[pIdx].children.push_back(static_cast<int>(i));
    }

    // BFS order from source (detects cycles / disconnected subgraphs)
    std::vector<int> bfs;
    std::vector<bool> vis(tree.size(), false);
    bfs.push_back(0);
    vis[0] = true;
    for (size_t h = 0; h < bfs.size(); ++h) {
        for (int ch : tree[bfs[h]].children) {
            if (vis[ch]) {
                return makeFail(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                                QStringLiteral("Electrical distribution graph contains a cycle."));
            }
            vis[ch] = true;
            bfs.push_back(ch);
        }
    }
    if (bfs.size() != tree.size()) {
        return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id,
                        QStringLiteral("Electrical distribution tree has disconnected nodes."));
    }

    // Standard tables (ПУЭ-7 / IEC 60364)
    static const std::array<double, 15> kSections = {1.5, 2.5, 4, 6, 10, 16, 25, 35, 50, 70, 95, 120, 150, 185, 240};
    static const std::array<double, 15> kIzCu = {19, 27, 38, 46, 70, 85, 115, 135, 175, 215, 260, 300, 340, 385, 445};
    static const std::array<double, 15> kIzAl = {14, 20, 28, 36, 50, 65, 85, 105, 135, 165, 200, 230, 265, 300, 350};
    static const std::vector<double> kBreakers = {6, 10, 16, 20, 25, 32, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800, 1000, 1250, 1600};

    auto ampacityFor = [&](double sMm2, const QString& mat) -> double {
        const auto& tbl = (mat == QStringLiteral("al")) ? kIzAl : kIzCu;
        double best = tbl.front();
        for (size_t k = 0; k < kSections.size(); ++k) {
            if (sMm2 >= kSections[k] - 1e-6) best = tbl[k];
        }
        return best;
    };
    auto pickBreaker = [&](double minRating) -> double {
        for (double b : kBreakers) {
            if (b >= minRating - 1e-6) return b;
        }
        return kBreakers.back();
    };
    auto tripFactor = [](const QString& curve) -> double {
        if (curve == QStringLiteral("B")) return 5.0;
        if (curve == QStringLiteral("D")) return 20.0;
        return 10.0; // C or MCCB
    };

    // 1. Bottom-up load & preliminary breaker aggregation
    for (int bi = static_cast<int>(bfs.size()) - 1; bi >= 0; --bi) {
        ElecNode& en = tree[bfs[bi]];
        if (en.kind == QStringLiteral("load") || en.children.empty()) {
            en.pKw = en.pRatedKw * en.kd;
            const double tanPhi = std::sqrt(std::max(0.0, 1.0 - en.cosPhi * en.cosPhi)) / en.cosPhi;
            en.qKvar = en.pKw * tanPhi;
            en.sKva = std::hypot(en.pKw, en.qKvar);
            en.effCosPhi = (en.sKva > 1e-9) ? (en.pKw / en.sKva) : 1.0;
        } else {
            double sumP = 0.0, sumQ = 0.0;
            for (int ch : en.children) {
                sumP += tree[ch].pKw;
                sumQ += tree[ch].qKvar;
            }
            en.pKw = sumP * en.ks;
            en.qKvar = sumQ * en.ks;
            en.sKva = std::hypot(en.pKw, en.qKvar);
            en.effCosPhi = (en.sKva > 1e-9) ? (en.pKw / en.sKva) : 1.0;
        }
        en.ibA = (en.phases == 3)
            ? (en.sKva * 1000.0) / (std::sqrt(3.0) * uLineV)
            : (en.sKva * 1000.0) / uPhaseV;

        if (bi > 0) {
            double minIn = en.ibA;
            if (en.autoSize && !en.children.empty()) {
                double maxChildIn = 0.0;
                for (int ch : en.children) maxChildIn = std::max(maxChildIn, tree[ch].inA);
                minIn = std::max(minIn, maxChildIn * 1.6); // guarantee upstream-downstream selectivity
            }
            en.inA = (en.inFixedA > 0.0) ? en.inFixedA : pickBreaker(minIn);
        }
    }

    // 2. Top-down impedance, cable sizing, voltage drop, short-circuit & selectivity checks
    // Source SC currents
    tree[0].ik3Ka = (1.05 * uLineV) / (std::sqrt(3.0) * zSrcOhm) / 1000.0;
    tree[0].ik1Ka = (0.95 * uPhaseV) / zSrcOhm / 1000.0;

    double maxCumDuPct = 0.0;
    bool allCoordinated = true;
    bool allSelective = true;

    for (size_t bi = 1; bi < bfs.size(); ++bi) {
        if (AiToolCancellation::isCancelled()) {
            return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
        }
        ElecNode& en = tree[bfs[bi]];
        const ElecNode& par = tree[en.parentIdx];
        const double rho20 = (en.material == QStringLiteral("al")) ? profile.rhoAlOhmMm2PerM : profile.rhoCuOhmMm2PerM;
        const double alpha = (en.material == QStringLiteral("al")) ? 0.00403 : 0.00393;
        const double rhoEff = rho20 * (1.0 + alpha * (tempC - 20.0));
        const double x0PerM = 0.08 / 1000.0; // Ohm/m
        const double sinPhi = std::sqrt(std::max(0.0, 1.0 - en.effCosPhi * en.effCosPhi));
        const double kTrip = tripFactor(en.mcbCurve);

        auto evalCable = [&](double sMm2) {
            const double rBranch = (en.lengthM > 0.0) ? (rhoEff * en.lengthM / sMm2) : 0.0;
            const double xBranch = x0PerM * en.lengthM;
            const double duV = (en.phases == 3)
                ? (std::sqrt(3.0) * en.ibA * (rBranch * en.effCosPhi + xBranch * sinPhi))
                : (2.0 * en.ibA * (rBranch * en.effCosPhi + xBranch * sinPhi));
            const double uRef = (en.phases == 3) ? uLineV : uPhaseV;
            const double bDuPct = (duV / uRef) * 100.0;
            const double cDuPct = par.cumDuPct + bDuPct;

            const double r1 = par.r1Ohm + rBranch;
            const double x1 = par.x1Ohm + xBranch;
            const double rLoop = par.rLoopOhm + 2.0 * rBranch;
            const double xLoop = par.xLoopOhm + 2.0 * xBranch;
            const double ik3 = (1.05 * uLineV) / (std::sqrt(3.0) * std::hypot(r1, x1)) / 1000.0;
            const double ik1 = (0.95 * uPhaseV) / std::hypot(rLoop, xLoop) / 1000.0;
            const double iz = ampacityFor(sMm2, en.material);

            en.sMm2 = sMm2;
            en.izA = iz;
            en.branchDuPct = bDuPct;
            en.cumDuPct = cDuPct;
            en.r1Ohm = r1;
            en.x1Ohm = x1;
            en.rLoopOhm = rLoop;
            en.xLoopOhm = xLoop;
            en.ik3Ka = ik3;
            en.ik1Ka = ik1;
            en.coordOk = (en.ibA <= en.inA + 1e-6) && (en.inA <= iz + 1e-6);
            en.dropOk = (cDuPct <= maxDropPct + 1e-6);
            en.tripOk = (ik1 * 1000.0 >= kTrip * en.inA);
        };

        if (en.autoSize) {
            // Pick smallest standard section meeting Iz >= In, cumulative dU% <= limit, and Ik1 trip sensitivity
            bool chosen = false;
            const double minSec = (en.kind == QStringLiteral("panel")) ? 4.0 : 1.5;
            for (double s : kSections) {
                if (s < minSec) continue;
                evalCable(s);
                if (en.coordOk && en.dropOk && en.tripOk) {
                    chosen = true;
                    break;
                }
            }
            if (!chosen) evalCable(kSections.back());
        } else {
            evalCable(en.sMm2);
        }

        if (par.kind != QStringLiteral("source") && par.inA > 0.0 && en.inA > 0.0) {
            en.selectivityRatio = par.inA / en.inA;
            en.selectivityOk = (en.selectivityRatio >= 1.6 - 1e-6);
        } else {
            en.selectivityRatio = 0.0;
            en.selectivityOk = true;
        }

        const int cores = (en.phases == 3) ? 5 : 3;
        const QString cabPrefix = (en.material == QStringLiteral("al")) ? QStringLiteral("АВВГнг(А)-LS") : QStringLiteral("ВВГнг(А)-LS");
        en.cableSpec = QStringLiteral("%1 %2х%3").arg(cabPrefix).arg(cores).arg(roundDec(en.sMm2, 1));

        maxCumDuPct = std::max(maxCumDuPct, en.cumDuPct);
        if (!en.coordOk) allCoordinated = false;
        if (!en.selectivityOk) allSelective = false;
    }

    // Build detailed node array and ready-to-build schematic_graph for PortSchematicEngine / build_dwg
    QJsonArray nodesOut;
    QJsonArray sgNodes;
    QJsonArray sgConns;
    QJsonArray sgTableRows;

    // Source transformer node in schematic_graph
    sgNodes.append(QJsonObject{
        {QStringLiteral("id"), tree[0].id},
        {QStringLiteral("symbol"), QStringLiteral("transformer")},
        {QStringLiteral("tag"), tree[0].id},
        {QStringLiteral("label"), tree[0].name},
        {QStringLiteral("rating"), QStringLiteral("%1 кВА").arg(roundDec(trKva, 0))},
        {QStringLiteral("level"), 0}
    });

    int posNum = 1;
    for (size_t i = 0; i < tree.size(); ++i) {
        const ElecNode& en = tree[i];
        nodesOut.append(QJsonObject{
            {QStringLiteral("id"), en.id},
            {QStringLiteral("parent"), en.parentId},
            {QStringLiteral("kind"), en.kind},
            {QStringLiteral("name"), en.name},
            {QStringLiteral("phases"), en.phases},
            {QStringLiteral("P_kw"), roundDec(en.pKw, 2)},
            {QStringLiteral("Q_kvar"), roundDec(en.qKvar, 2)},
            {QStringLiteral("S_kva"), roundDec(en.sKva, 2)},
            {QStringLiteral("cos_phi"), roundDec(en.effCosPhi, 3)},
            {QStringLiteral("Ib_a"), roundDec(en.ibA, 2)},
            {QStringLiteral("In_a"), roundDec(en.inA, 0)},
            {QStringLiteral("mcb_curve"), en.mcbCurve},
            {QStringLiteral("S_mm2"), roundDec(en.sMm2, 1)},
            {QStringLiteral("Iz_a"), roundDec(en.izA, 1)},
            {QStringLiteral("cable"), en.cableSpec},
            {QStringLiteral("branch_dU_pct"), roundDec(en.branchDuPct, 2)},
            {QStringLiteral("cumulative_dU_pct"), roundDec(en.cumDuPct, 2)},
            {QStringLiteral("Ik3_ka"), roundDec(en.ik3Ka, 3)},
            {QStringLiteral("Ik1_ka"), roundDec(en.ik1Ka, 3)},
            {QStringLiteral("coordination_ok"), en.coordOk},
            {QStringLiteral("voltage_drop_ok"), en.dropOk},
            {QStringLiteral("short_circuit_trip_ok"), en.tripOk},
            {QStringLiteral("selectivity_ok"), en.selectivityOk},
            {QStringLiteral("selectivity_ratio"), roundDec(en.selectivityRatio, 2)}
        });

        if (i == 0) continue;

        // Determine depth level for bus_tree auto-layout
        int lvl = 0;
        for (int p = en.parentIdx; p >= 0; p = tree[p].parentIdx) lvl++;

        const QString qfId = QStringLiteral("QF_%1").arg(en.id);
        sgNodes.append(QJsonObject{
            {QStringLiteral("id"), qfId},
            {QStringLiteral("symbol"), QStringLiteral("breaker_qf")},
            {QStringLiteral("tag"), QStringLiteral("QF%1").arg(posNum)},
            {QStringLiteral("label"), QStringLiteral("%1%2А").arg(en.mcbCurve).arg(static_cast<int>(en.inA))},
            {QStringLiteral("level"), lvl * 2 - 1}
        });

        // Connect parent output port -> QF.in
        const ElecNode& par = tree[en.parentIdx];
        QString parentNodeRef = par.id;
        QString parentPort = QStringLiteral("out");
        if (par.kind == QStringLiteral("panel")) {
            parentNodeRef = QStringLiteral("BUS_%1").arg(par.id);
            int tapIdx = 1;
            for (int ch : par.children) {
                if (ch == static_cast<int>(i)) break;
                tapIdx++;
            }
            parentPort = QStringLiteral("tap_%1").arg(tapIdx);
        }

        sgConns.append(QJsonObject{
            {QStringLiteral("from"), QStringLiteral("%1.%2").arg(parentNodeRef, parentPort)},
            {QStringLiteral("to"), QStringLiteral("%1.in").arg(qfId)},
            {QStringLiteral("label"), QString()}
        });

        if (en.kind == QStringLiteral("panel")) {
            const QString busId = QStringLiteral("BUS_%1").arg(en.id);
            sgNodes.append(QJsonObject{
                {QStringLiteral("id"), busId},
                {QStringLiteral("symbol"), QStringLiteral("busbar")},
                {QStringLiteral("tag"), en.id},
                {QStringLiteral("label"), QStringLiteral("%1 (P=%2кВт, Iк3=%3кА)").arg(en.name).arg(roundDec(en.pKw, 1)).arg(roundDec(en.ik3Ka, 2))},
                {QStringLiteral("taps"), std::max(1, static_cast<int>(en.children.size()))},
                {QStringLiteral("level"), lvl * 2}
            });
            sgConns.append(QJsonObject{
                {QStringLiteral("from"), QStringLiteral("%1.out").arg(qfId)},
                {QStringLiteral("to"), QStringLiteral("%1.in").arg(busId)},
                {QStringLiteral("label"), QStringLiteral("%1 L=%2м ΔU=%3%").arg(en.cableSpec).arg(roundDec(en.lengthM, 0)).arg(roundDec(en.cumDuPct, 2))}
            });
        } else {
            const bool isMotor = en.name.contains(QStringLiteral("Насос"), Qt::CaseInsensitive)
                || en.name.contains(QStringLiteral("Вентил"), Qt::CaseInsensitive)
                || en.name.contains(QStringLiteral("Двигат"), Qt::CaseInsensitive)
                || en.name.contains(QStringLiteral("Motor"), Qt::CaseInsensitive);
            sgNodes.append(QJsonObject{
                {QStringLiteral("id"), en.id},
                {QStringLiteral("symbol"), isMotor ? QStringLiteral("motor") : QStringLiteral("load")},
                {QStringLiteral("tag"), en.id},
                {QStringLiteral("label"), QStringLiteral("%1 (%2кВт, %3А)").arg(en.name).arg(roundDec(en.pKw, 1)).arg(roundDec(en.ibA, 1))},
                {QStringLiteral("level"), lvl * 2}
            });
            sgConns.append(QJsonObject{
                {QStringLiteral("from"), QStringLiteral("%1.out").arg(qfId)},
                {QStringLiteral("to"), QStringLiteral("%1.in").arg(en.id)},
                {QStringLiteral("label"), QStringLiteral("%1 L=%2м ΔU=%3%").arg(en.cableSpec).arg(roundDec(en.lengthM, 0)).arg(roundDec(en.cumDuPct, 2))}
            });
        }

        sgTableRows.append(QJsonArray{
            QString::number(posNum),
            QStringLiteral("QF%1 / %2").arg(posNum).arg(en.id),
            en.name,
            QStringLiteral("%1%2А, %3").arg(en.mcbCurve).arg(static_cast<int>(en.inA)).arg(en.cableSpec),
            QStringLiteral("%1 кВт / %2 А").arg(roundDec(en.pKw, 1)).arg(roundDec(en.ibA, 1))
        });
        posNum++;
    }

    const QJsonObject schematicGraph{
        {QStringLiteral("discipline"), QStringLiteral("electrical")},
        {QStringLiteral("layout_mode"), QStringLiteral("bus_tree")},
        {QStringLiteral("title"), QStringLiteral("Однолинейная расчётная схема электроснабжения (%1)").arg(tree[0].name)},
        {QStringLiteral("standard_profile"), inputs.value(QStringLiteral("standard_profile")).toString(QStringLiteral("RU_GOST"))},
        {QStringLiteral("nodes"), sgNodes},
        {QStringLiteral("connections"), sgConns},
        {QStringLiteral("equipment_table"), QJsonObject{
            {QStringLiteral("title"), QStringLiteral("Перечень аппаратов защиты и кабельных линий")},
            {QStringLiteral("headers"), QJsonArray{
                QStringLiteral("Поз."), QStringLiteral("Обозн."), QStringLiteral("Наименование"),
                QStringLiteral("Аппарат / Кабель"), QStringLiteral("P / Ib")
            }},
            {QStringLiteral("col_widths"), QJsonArray{12, 26, 46, 52, 28}},
            {QStringLiteral("rows"), sgTableRows}
        }}
    };

    AiCalcResult r;
    r.ok = true;
    r.status = AiCalcStatus::Ok;
    r.procedureId = meta.id;
    r.procedureVersion = meta.version;
    r.calcProfileId = profile.id;
    r.methodologySource = meta.methodologySource;
    r.roundingRule = meta.roundingRule;

    r.outputs.insert(QStringLiteral("total_P_kw"), roundDec(tree[0].pKw, 2));
    r.outputUnits.insert(QStringLiteral("total_P_kw"), QStringLiteral("kW"));
    r.outputs.insert(QStringLiteral("total_Q_kvar"), roundDec(tree[0].qKvar, 2));
    r.outputUnits.insert(QStringLiteral("total_Q_kvar"), QStringLiteral("kvar"));
    r.outputs.insert(QStringLiteral("total_S_kva"), roundDec(tree[0].sKva, 2));
    r.outputUnits.insert(QStringLiteral("total_S_kva"), QStringLiteral("kVA"));
    r.outputs.insert(QStringLiteral("total_I_a"), roundDec(tree[0].ibA, 2));
    r.outputUnits.insert(QStringLiteral("total_I_a"), QStringLiteral("A"));
    r.outputs.insert(QStringLiteral("total_cos_phi"), roundDec(tree[0].effCosPhi, 3));
    r.outputUnits.insert(QStringLiteral("total_cos_phi"), QStringLiteral("1"));
    r.outputs.insert(QStringLiteral("source_Ik3_ka"), roundDec(tree[0].ik3Ka, 3));
    r.outputUnits.insert(QStringLiteral("source_Ik3_ka"), QStringLiteral("kA"));
    r.outputs.insert(QStringLiteral("max_cumulative_dU_pct"), roundDec(maxCumDuPct, 2));
    r.outputUnits.insert(QStringLiteral("max_cumulative_dU_pct"), QStringLiteral("%"));

    r.details = QJsonObject{
        {QStringLiteral("all_coordinated"), allCoordinated},
        {QStringLiteral("all_selective"), allSelective},
        {QStringLiteral("max_voltage_drop_pct_limit"), maxDropPct},
        {QStringLiteral("nodes"), nodesOut},
        {QStringLiteral("schematic_graph"), schematicGraph}
    };
    return r;
}
