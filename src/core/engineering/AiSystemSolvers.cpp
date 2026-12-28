#include "engineering/AiSystemSolvers.h"

#include "engineering/AiEngineeringTables.h"
#include "engineering/AiIso286.h"

#include "AiToolCancellation.h"

#include <QJsonArray>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <utility>
#include <string_view>
#include <vector>

using namespace AiTables;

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

AiCalcResult makeOk(const AiCalcProcedureMeta& meta, const AiCalcProfile& profile)
{
    AiCalcResult r;
    r.ok = true;
    r.status = AiCalcStatus::Ok;
    r.procedureId = meta.id;
    r.procedureVersion = meta.version;
    r.calcProfileId = profile.id;
    r.methodologySource = meta.methodologySource;
    r.roundingRule = meta.roundingRule;
    return r;
}

// A result that is not finite stays so: the registry refuses it.
void setOut(AiCalcResult& r, const char* name, double value, int decimals, const char* unit)
{
    r.outputs.insert(QLatin1String(name), std::isfinite(value) ? roundDec(value, decimals) : value);
    r.outputUnits.insert(QLatin1String(name), QLatin1String(unit));
}

// A breached limit is a warning for the reader and a failed check for automatic verification.
void breach(AiCalcResult& r, const QString& text)
{
    r.warnings.append(text);
    r.limitViolations.append(text);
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
        QStringLiteral("nodes[]: id, x, y, z (m), support (fixed|pinned|roller) or fix_ux..fix_rz, kx_kn_m..krz_knm_rad (springs). members[]: id, start, end, type (frame|truss), profile (IPE 300, 30Б1) or section_shape with sizes or A_cm2+Iz_cm4+Wz_cm3, "
                       "release_i / release_j = true for a hinge at the start / end of the member. nodal_loads[]: node, Fx_kn, Fy_kn, Mz_knm. member_loads[]: member, qy_kn_m (minus is down) or P_kn (minus is down) at a_m, coord_system (local|global). "
                       "Checks global equilibrium sum(F)=0, sum(M)=0, rejects mechanisms and zero sections, outputs 21-point N/Qy/Qz/Mx/My/Mz diagrams and build_dwg cad_diagrams.")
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
        QStringLiteral("links[]: id, nominal_mm (0 allowed), direction (+1 increasing / -1 decreasing, required), then tolerance_class (H7), es_mm+ei_mm, pm_mm (plus-minus) or tolerance_mm (whole field T, taken as +-T/2), k_dist. "
                       "mode=inverse shares target_tolerance_mm between the links without a tolerance. ISO 286-1/2: fits and classes for nominal sizes the standard tabulates.")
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
        QStringLiteral("nodes[]: id, role (one source, junction, terminal), demand_ls|demand_m3h, elevation_m. branches[]: id, from, to, length_m, DN_mm (steel pipe) or diameter_mm (inner bore) or width_mm+height_mm (air), "
                       "roughness_mm, zeta_local, equipment_dp_pa. medium: water 0..150 C, air -40..200 C, ethylene_glycol / propylene_glycol 10..60 % by mass. Trees and rings; branches without a size are sized by the limits.")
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
        QStringLiteral("source: transformer_kva, uk_pct, transformer_connection (D/yn or Y/zn) or r_sys_mohm+x_sys_mohm, U_line_v. nodes[]: id, parent, kind (panel|load), P_kw, cos_phi, kd (load), ks (panel), phases (1|3), phase (A|B|C), "
                       "length_m, material (cu|al), S_mm2, mcb_a, mcb_curve. Checks Ib<=In<=Iz (PUE tables), cumulative dU%, breaker trip at Ik1, ratings in series; details.schematic_graph goes to build_dwg_drawing.")
    };
}

// ============================================================================
// PART 1: 2D/3D DIRECT STIFFNESS FEA SOLVER (frame_beam_2d_3d_fea)
// ============================================================================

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
    double Avy = 0.0;       // m^2, tau = Qy / Avy at the neutral axis; 0 when unknown
    double Avz = 0.0;       // m^2
    double gammaC = 1.0;
    double h = 0.0;         // m (section depth for thermal gradient)
    bool stressKnown = true;
    bool autoSection = false;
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

    // Utilization of the strength of this member with section t; forces in kN and kN*m, all taken as positive.
    double strengthRatio(const FeaMember& t, double n, double qy, double qz, double mx, double my, double mz) const
    {
        const double sigma = n / t.A + mz / t.Wz + my / t.Wy;
        const double tau = std::hypot(qy / t.Avy, qz / t.Avz) + mx / t.Wt;
        return std::sqrt(sigma * sigma + 3.0 * tau * tau) * 1000.0 / (RyPa * gammaC);
    }
};

// A hinged bar without transverse loads carries only an axial force.
bool isPlainBar(const FeaMember& m)
{
    return m.type == QLatin1String("truss") && m.pointLoads.empty()
        && std::fabs(m.q1y) + std::fabs(m.q2y) + std::fabs(m.q1z) + std::fabs(m.q2z) + std::fabs(m.deltaTGrad) < 1e-12;
}

void applySteelSection(FeaMember& m, const SteelSection& sec)
{
    const double h = sec.hMm * 1e-3, b = sec.bMm * 1e-3, s = sec.twMm * 1e-3, t = sec.tfMm * 1e-3;
    m.profileName = QString::fromUtf16(sec.designation);
    m.A = sec.areaCm2 * 1e-4;
    m.Iz = sec.izCm4 * 1e-8;
    m.Iy = sec.iyCm4 * 1e-8;
    m.Wz = sec.wzCm3 * 1e-6;
    m.Wy = sec.wyCm3 * 1e-6;
    m.J = sec.jCm4 * 1e-8;
    m.h = h;
    // Shear by Q S / (I s), torsion by Bredt for a closed tube and J / t for an open section.
    if (std::u16string_view(sec.family) == u"tube") {
        const double half = (b * h * h - (b - 2 * t) * (h - 2 * t) * (h - 2 * t)) / 8.0;
        m.Avy = m.Avz = m.Iz * 2.0 * t / half;
        m.Wt = 2.0 * t * ((b - t) * (h - t) - 2.25 * t * t * (4.0 - kPi));
    } else {
        const double hw = h - 2 * t;
        const double fillets = std::max(0.0, m.A - 2 * b * t - hw * s);
        const double half = b * t * (h - t) / 2.0 + s * hw * hw / 8.0 + fillets / 2.0 * (hw / 2.0 - 0.2234 * std::sqrt(fillets / (4.0 - kPi)));
        m.Avy = m.Iz * s / half;
        m.Avz = 2.0 * b * t / 1.5;
        m.Wt = m.J / t;
    }
}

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

        const bool pureTruss = isPlainBar(m);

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

        const bool pureTruss = isPlainBar(m);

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

            fEqLoc[1] += -6.0 * pl.mz * a * b / L3;
            fEqLoc[5] += pl.mz * b * (b - 2.0 * a) / L2;
            fEqLoc[7] += 6.0 * pl.mz * a * b / L3;
            fEqLoc[11] += pl.mz * a * (a - 2.0 * b) / L2;
            fEqLoc[2] += 6.0 * pl.my * a * b / L3;
            fEqLoc[4] += pl.my * b * (b - 2.0 * a) / L2;
            fEqLoc[8] += -6.0 * pl.my * a * b / L3;
            fEqLoc[10] += pl.my * a * (a - 2.0 * b) / L2;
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
    std::vector<std::array<double, 12>> memberLocalMoves;  // the same order, m and rad
    struct MemberMetrics
    {
        double nMax = 0.0, nMin = 0.0;
        double qyMax = 0.0, qyMin = 0.0;
        double qzMax = 0.0, qzMin = 0.0;
        double mxMax = 0.0, mxMin = 0.0;
        double myMax = 0.0, myMin = 0.0;
        double mzMax = 0.0, mzMin = 0.0;
        double maxDeflMm = 0.0;     // largest transverse displacement in space
        double spanLengthM = 0.0;   // straight line of members between supports or other members
        double spanDeflMm = 0.0;    // bending measured from the chord of that line
        double deflRatio = 0.0;
        double deflUtilY = 0.0, deflUtilZ = 0.0;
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

struct SectionForces { double N, Qy, Qz, Mx, My, Mz; }; // N, N*m

// Internal forces at x from the start of the member; a point load standing exactly at x counts when "after" is set.
SectionForces forcesAt(const FeaMember& m, const std::array<double, 12>& f, double x, bool after)
{
    const auto force = [&](double q1, double q2) { return q1 * x + 0.5 * (q2 - q1) * x * x / m.L; };
    const auto moment = [&](double q1, double q2) { return 0.5 * q1 * x * x + (q2 - q1) * x * x * x / (6.0 * m.L); };
    SectionForces s{-f[0] - force(m.q1x, m.q2x), f[1] + force(m.q1y, m.q2y), f[2] + force(m.q1z, m.q2z),
                    -f[3], -f[4] - f[2] * x - moment(m.q1z, m.q2z), -f[5] + f[1] * x + moment(m.q1y, m.q2y)};
    const double eps = 1e-9 * m.L;
    for (const FeaPointLoad& pl : m.pointLoads) {
        const double t = x - pl.a;
        if (t > eps || (after && t > -eps)) {
            s.N -= pl.px;
            s.Qy += pl.py;
            s.Qz += pl.pz;
            s.Mx -= pl.mx;
            s.Mz += pl.py * t - pl.mz;
            s.My -= pl.pz * t + pl.my;
        }
    }
    return s;
}

// Local transverse displacements at x: twice integrated moments, started from the displacement and rotation of the start node.
std::array<double, 2> bendingAt(const FeaMember& m, const std::array<double, 12>& f, const std::array<double, 12>& u, double x)
{
    const double part = x / m.L;
    std::array<double, 2> v = {u[1] + (u[7] - u[1]) * part, u[2] + (u[8] - u[2]) * part};
    if (isPlainBar(m)) return v;
    const double x2 = x * x, x3 = x2 * x;
    const auto spread = [&](double q1, double q2) { return q1 * x2 * x2 / 24.0 + (q2 - q1) * x2 * x3 / (120.0 * m.L); };
    double y = -f[5] * x2 / 2.0 + f[1] * x3 / 6.0 + spread(m.q1y, m.q2y);
    double z = f[4] * x2 / 2.0 + f[2] * x3 / 6.0 + spread(m.q1z, m.q2z);
    for (const FeaPointLoad& pl : m.pointLoads) {
        const double t = x - pl.a;
        if (t <= 0.0) continue;
        y += pl.py * t * t * t / 6.0 - pl.mz * t * t / 2.0;
        z += pl.pz * t * t * t / 6.0 + pl.my * t * t / 2.0;
    }
    if (m.Iz > 0.0) v[0] = u[1] + u[5] * x + y / (m.E * m.Iz) - (m.h > 0.0 ? m.alpha * m.deltaTGrad / m.h * x2 / 2.0 : 0.0);
    if (m.Iy > 0.0) v[1] = u[2] - u[4] * x + z / (m.E * m.Iy);
    return v;
}

// Even steps, both sides of every point load, and the points of zero shear, where the moment has its extremes.
std::vector<std::pair<double, bool>> samplePoints(const FeaMember& m, const std::array<double, 12>& f)
{
    constexpr int kSteps = 40;
    std::vector<std::pair<double, bool>> p;
    for (int k = 0; k <= kSteps; ++k) p.push_back({m.L * k / kSteps, k < kSteps});
    for (const FeaPointLoad& pl : m.pointLoads) {
        if (pl.a > 1e-9 * m.L) p.push_back({pl.a, false});
        if (pl.a < m.L * (1.0 - 1e-9)) p.push_back({pl.a, true});
    }
    std::sort(p.begin(), p.end());
    const size_t n = p.size();
    for (size_t i = 0; i + 1 < n; ++i) {
        for (double SectionForces::*q : {&SectionForces::Qy, &SectionForces::Qz}) {
            double a = p[i].first, b = p[i + 1].first;
            const double qa = forcesAt(m, f, a, true).*q;
            if (b - a < 1e-9 * m.L || qa * (forcesAt(m, f, b, false).*q) >= 0.0) continue;
            for (int k = 0; k < 50; ++k) {
                const double c = 0.5 * (a + b);
                (qa * (forcesAt(m, f, c, true).*q) > 0.0 ? a : b) = c;
            }
            p.push_back({0.5 * (a + b), true});
        }
    }
    std::sort(p.begin(), p.end());
    return p;
}

// Deflection check. Members on one straight line form one span until a support or another member holds the node.
// A span is measured from its chord, a free end from the end that is held.
void checkSpanDeflections(const std::vector<FeaNode>& nodes, const std::vector<FeaMember>& members, bool is3d, double limitRatio, FeaSolveOutput& out)
{
    std::vector<std::vector<int>> at(nodes.size());
    for (size_t mi = 0; mi < members.size(); ++mi) {
        at[members[mi].nodeI].push_back(static_cast<int>(mi));
        at[members[mi].nodeJ].push_back(static_cast<int>(mi));
    }
    const auto supported = [&](int n) {
        for (int d = 0; d < (is3d ? 3 : 2); ++d) if (nodes[n].fixed[d] || nodes[n].spring[d] > 0.0) return true;
        return false;
    };
    const auto next = [&](int n, int mi) {
        if (supported(n) || at[n].size() != 2) return -1;
        const int other = at[n][0] == mi ? at[n][1] : at[n][0];
        const FeaMember& a = members[mi];
        const FeaMember& b = members[other];
        if (other == mi || a.type == QLatin1String("truss") || b.type == QLatin1String("truss")) return -1;
        return std::fabs(a.ex[0] * b.ex[0] + a.ex[1] * b.ex[1] + a.ex[2] * b.ex[2]) > 0.9999 ? other : -1;
    };
    const int dpn = is3d ? 6 : 3;
    const auto nodeMove = [&](int n) {
        return std::array<double, 3>{out.uGlobal[n * dpn], out.uGlobal[n * dpn + 1], is3d ? out.uGlobal[n * dpn + 2] : 0.0};
    };
    std::vector<bool> done(members.size(), false);
    for (size_t first = 0; first < members.size(); ++first) {
        if (done[first]) continue;
        int mi = static_cast<int>(first), start = members[first].nodeI;
        for (int k = next(start, mi); k >= 0 && k != static_cast<int>(first); k = next(start, mi)) {
            mi = k;
            start = members[k].nodeI == start ? members[k].nodeJ : members[k].nodeI;
        }
        struct Piece { int member; bool reversed; double s0; };
        std::vector<Piece> line;
        double length = 0.0;
        int end = start;
        while (mi >= 0 && !done[mi]) {
            const FeaMember& m = members[mi];
            done[mi] = true;
            const bool reversed = m.nodeI != end;
            line.push_back({mi, reversed, length});
            length += m.L;
            end = reversed ? m.nodeI : m.nodeJ;
            mi = next(end, mi);
        }
        const bool holdA = supported(start) || at[start].size() > 1;
        const bool holdB = supported(end) || at[end].size() > 1;
        const std::array<double, 3> uA = nodeMove(start), uB = nodeMove(end);
        const FeaMember& axis = members[line.front().member];
        double most = 0.0, mostY = 0.0, mostZ = 0.0;
        for (const Piece& piece : line) {
            const FeaMember& m = members[piece.member];
            const std::array<double, 12>& u = out.memberLocalMoves[piece.member];
            for (const std::pair<double, bool>& p : samplePoints(m, out.memberLocalForces[piece.member])) {
                const double x = p.first;
                const std::array<double, 2> v = bendingAt(m, out.memberLocalForces[piece.member], u, x);
                const double along = u[0] + (u[6] - u[0]) * x / m.L;
                const double part = holdA == holdB ? (piece.s0 + (piece.reversed ? m.L - x : x)) / length : (holdA ? 0.0 : 1.0);
                double y = 0.0, z = 0.0;
                for (int d = 0; d < 3; ++d) {
                    const double move = m.ex[d] * along + m.ey[d] * v[0] + m.ez[d] * v[1] - uA[d] - (uB[d] - uA[d]) * part;
                    y += move * axis.ey[d];
                    z += move * axis.ez[d];
                }
                most = std::max(most, std::hypot(y, z));
                mostY = std::max(mostY, std::fabs(y));
                mostZ = std::max(mostZ, std::fabs(z));
            }
        }
        for (const Piece& piece : line) {
            FeaSolveOutput::MemberMetrics& mm = out.memberMetrics[piece.member];
            mm.spanLengthM = length;
            mm.spanDeflMm = most * 1000.0;
            mm.deflRatio = most / length;
            mm.deflUtil = most / length * limitRatio;
            mm.deflUtilY = mostY / length * limitRatio;
            mm.deflUtilZ = mostZ / length * limitRatio;
        }
    }
}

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
            const double M = m.L * m.L * (q1 + 2.0 * q2) / 6.0; // about the start node
            addForceAt(ni.x, ni.y, is3d ? ni.z : 0.0, W * axis[0], W * axis[1], W * axis[2],
                       M * (m.ex[1] * axis[2] - m.ex[2] * axis[1]), M * (m.ex[2] * axis[0] - m.ex[0] * axis[2]), M * (m.ex[0] * axis[1] - m.ex[1] * axis[0]));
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
    out.memberLocalMoves.resize(members.size());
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
        std::array<double, 12> u12 = {};
        for (int a = 0; a < nd; ++a) {
            static constexpr std::array<int, 6> kFlat = {0, 1, 5, 6, 7, 11};
            u12[is3d ? a : kFlat[a]] = uLoc[a];
        }
        out.memberLocalMoves[mi] = u12;

        auto& mm = out.memberMetrics[mi];
        mm.nMin = mm.qyMin = mm.qzMin = mm.mxMin = mm.myMin = mm.mzMin = std::numeric_limits<double>::infinity();
        mm.nMax = mm.qyMax = mm.qzMax = mm.mxMax = mm.myMax = mm.mzMax = -std::numeric_limits<double>::infinity();
        const auto widen = [](double v, double& lo, double& hi) {
            lo = std::min(lo, v / 1000.0);
            hi = std::max(hi, v / 1000.0);
        };
        for (const std::pair<double, bool>& p : samplePoints(m, f12)) {
            const SectionForces s = forcesAt(m, f12, p.first, p.second);
            widen(s.N, mm.nMin, mm.nMax);
            widen(s.Qy, mm.qyMin, mm.qyMax);
            widen(s.Qz, mm.qzMin, mm.qzMax);
            widen(s.Mx, mm.mxMin, mm.mxMax);
            widen(s.My, mm.myMin, mm.myMax);
            widen(s.Mz, mm.mzMin, mm.mzMax);
            const std::array<double, 2> v = bendingAt(m, f12, u12, p.first);
            mm.maxDeflMm = std::max(mm.maxDeflMm, std::hypot(v[0], v[1]) * 1000.0);

            // The largest normal and shear stress of one section are combined although they stand at different points of it.
            const double sigma = std::fabs(s.N) / m.A + (m.Wz > 0.0 ? std::fabs(s.Mz) / m.Wz : 0.0) + (m.Wy > 0.0 ? std::fabs(s.My) / m.Wy : 0.0);
            const double tau = std::hypot(m.Avy > 0.0 ? s.Qy / m.Avy : 0.0, m.Avz > 0.0 ? s.Qz / m.Avz : 0.0) + (m.Wt > 0.0 ? std::fabs(s.Mx) / m.Wt : 0.0);
            mm.sigmaMaxMpa = std::max(mm.sigmaMaxMpa, sigma / 1e6);
            mm.tauMaxMpa = std::max(mm.tauMaxMpa, tau / 1e6);
            mm.sigmaEqMaxMpa = std::max(mm.sigmaEqMaxMpa, std::sqrt(sigma * sigma + 3.0 * tau * tau) / 1e6);
        }
        mm.strengthUtil = mm.sigmaEqMaxMpa * 1e6 / (m.RyPa * m.gammaC);

        for (int k = 0; k <= 20; ++k) {
            const double x = m.L * k / 20.0;
            const SectionForces s = forcesAt(m, f12, x, k < 20);
            const std::array<double, 2> v = bendingAt(m, f12, u12, x);
            mm.diagramPoints.append(QJsonObject{
                {QStringLiteral("x_m"), roundDec(x, 4)},
                {QStringLiteral("xi"), roundDec(k / 20.0, 3)},
                {QStringLiteral("N_kn"), roundDec(s.N / 1000.0, 3)},
                {QStringLiteral("Qy_kn"), roundDec(s.Qy / 1000.0, 3)},
                {QStringLiteral("Qz_kn"), roundDec(s.Qz / 1000.0, 3)},
                {QStringLiteral("Mx_knm"), roundDec(s.Mx / 1000.0, 3)},
                {QStringLiteral("My_knm"), roundDec(s.My / 1000.0, 3)},
                {QStringLiteral("Mz_knm"), roundDec(s.Mz / 1000.0, 3)},
                {QStringLiteral("deflection_mm"), roundDec(std::hypot(v[0], v[1]) * 1000.0, 4)}
            });
        }
    }
    checkSpanDeflections(nodes, members, is3d, deflLimitRatio, out);

    out.ok = true;
    return out;
}

// Scheme and diagrams for build_dwg_drawing. Every size below is given on paper and multiplied by the scale of the sheet.
// A spatial frame is drawn in a cabinet projection.
QJsonObject buildCadDiagramsSpec(const std::vector<FeaNode>& nodes, const std::vector<FeaMember>& members, const FeaSolveOutput& sol)
{
    using P2 = std::array<double, 2>;
    using V3 = std::array<double, 3>;
    const auto project = [](double x, double y, double z) { return P2{(x - 0.35 * z) * 1000.0, (y - 0.35 * z) * 1000.0}; };
    double minX = 1e300, maxX = -1e300, minY = 1e300, maxY = -1e300;
    for (const FeaNode& n : nodes) {
        const P2 p = project(n.x, n.y, n.z);
        minX = std::min(minX, p[0]); maxX = std::max(maxX, p[0]);
        minY = std::min(minY, p[1]); maxY = std::max(maxY, p[1]);
    }

    struct Diagram { QString title, layer, unit; double SectionForces::*value; bool alongZ; double sign; double peak; };
    std::vector<Diagram> diagrams = {
        {QStringLiteral("Эпюра Mz"), QStringLiteral("КР_Эпюра_M"), QStringLiteral("кН·м"), &SectionForces::Mz, false, -1.0, 0.0}, // on the stretched side
        {QStringLiteral("Эпюра My"), QStringLiteral("КР_Эпюра_M"), QStringLiteral("кН·м"), &SectionForces::My, true, 1.0, 0.0},
        {QStringLiteral("Эпюра Qy"), QStringLiteral("КР_Эпюра_Q"), QStringLiteral("кН"), &SectionForces::Qy, false, 1.0, 0.0},
        {QStringLiteral("Эпюра Qz"), QStringLiteral("КР_Эпюра_Q"), QStringLiteral("кН"), &SectionForces::Qz, true, 1.0, 0.0},
        {QStringLiteral("Эпюра N"), QStringLiteral("КР_Эпюра_N"), QStringLiteral("кН"), &SectionForces::N, false, 1.0, 0.0}
    };
    for (Diagram& d : diagrams) {
        for (size_t mi = 0; mi < members.size(); ++mi) {
            for (const std::pair<double, bool>& p : samplePoints(members[mi], sol.memberLocalForces[mi])) {
                d.peak = std::max(d.peak, std::fabs(forcesAt(members[mi], sol.memberLocalForces[mi], p.first, p.second).*d.value) / 1000.0);
            }
        }
    }
    diagrams.erase(std::remove_if(diagrams.begin(), diagrams.end(), [](const Diagram& d) { return d.peak < 5e-4; }), diagrams.end());

    // A3 sheet with the result table on the right: 250 x 225 mm are left for the views.
    constexpr double kAmpMm = 14.0, kSideMm = 20.0, kUpMm = 30.0, kDownMm = 24.0;
    const int views = 1 + static_cast<int>(diagrams.size());
    double scale = 0.0;
    int columns = 1;
    for (double s : {5.0, 10.0, 20.0, 25.0, 40.0, 50.0, 75.0, 100.0, 200.0, 250.0, 400.0, 500.0, 1000.0, 2000.0}) {
        for (int c = 1; c <= 3 && scale == 0.0; ++c) {
            const int rows = (views + c - 1) / c;
            if (c * ((maxX - minX) / s + 2 * kSideMm) <= 255.0 && rows * ((maxY - minY) / s + kUpMm + kDownMm) <= 225.0) {
                scale = s;
                columns = c;
            }
        }
        if (scale > 0.0) break;
    }
    if (scale == 0.0) scale = std::ceil(std::max((maxX - minX) / 200.0, (maxY - minY) * views / 100.0) / 1000.0) * 1000.0;
    const double stepX = (maxX - minX) + 2 * kSideMm * scale;
    const double stepY = (maxY - minY) + (kUpMm + kDownMm) * scale;

    QJsonArray entities;
    P2 origin = {0.0, 0.0};
    const auto pt = [&](const P2& p) { return QJsonArray{roundDec(p[0] + origin[0], 1), roundDec(p[1] + origin[1], 1)}; };
    const auto line = [&](const P2& a, const P2& b, const QString& layer) {
        entities.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("line")}, {QStringLiteral("p1"), pt(a)}, {QStringLiteral("p2"), pt(b)}, {QStringLiteral("layer"), layer}});
    };
    const auto poly = [&](const std::vector<P2>& points, bool closed, const QString& layer) {
        QJsonArray a;
        for (const P2& p : points) a.append(pt(p));
        entities.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("polyline")}, {QStringLiteral("points"), a}, {QStringLiteral("closed"), closed}, {QStringLiteral("layer"), layer}});
    };
    const auto circle = [&](const P2& c, double radius, const QString& layer) {
        entities.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("circle")}, {QStringLiteral("center"), pt(c)}, {QStringLiteral("radius"), roundDec(radius, 1)}, {QStringLiteral("layer"), layer}});
    };
    struct Box { double x1, y1, x2, y2; };
    std::vector<Box> texts;
    const auto text = [&](const P2& p, const QString& value, double heightMm, const QString& align) {
        const double h = heightMm * scale, w = 0.75 * h * value.size();
        const double x = align == QLatin1String("middle_center") ? p[0] - w / 2 : align == QLatin1String("middle_right") ? p[0] - w : p[0];
        texts.push_back({x + origin[0], p[1] - h * 0.7 + origin[1], x + w + origin[0], p[1] + h * 0.7 + origin[1]});
        entities.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}, {QStringLiteral("pos"), pt(p)}, {QStringLiteral("text"), value}, {QStringLiteral("height"), roundDec(h, 1)},
                                    {QStringLiteral("align"), align}, {QStringLiteral("layer"), QStringLiteral("СПДС_Текст")}});
    };
    // Puts a label beside a point in the given direction, one step further for every label already there.
    const auto label = [&](const P2& p, P2 dir, double gapMm, const QString& value, double heightMm) {
        const double n = std::hypot(dir[0], dir[1]);
        dir = n > 1e-9 ? P2{dir[0] / n, dir[1] / n} : P2{0.0, 1.0};
        const QString align = dir[0] > 0.5 ? QStringLiteral("middle_left") : dir[0] < -0.5 ? QStringLiteral("middle_right") : QStringLiteral("middle_center");
        const double h = heightMm * scale, w = 0.75 * h * value.size();
        for (int k = 0;; ++k) {
            const double gap = (gapMm + k * heightMm * 0.8) * scale + (std::fabs(dir[0]) <= 0.5 ? h * 0.6 : 0.0);
            const P2 at = {p[0] + dir[0] * gap, p[1] + dir[1] * gap};
            const double x = origin[0] + (align == QLatin1String("middle_center") ? at[0] - w / 2 : align == QLatin1String("middle_right") ? at[0] - w : at[0]);
            const double y = origin[1] + at[1];
            const bool free = std::none_of(texts.begin(), texts.end(), [&](const Box& b) { return x < b.x2 && x + w > b.x1 && y - h * 0.7 < b.y2 && y + h * 0.7 > b.y1; });
            if (free || k == 6) {
                text(at, value, heightMm, align);
                return;
            }
        }
    };
    const auto arrow = [&](const P2& tip, const P2& dir, double lengthMm, const QString& layer) { // dir: from tail to tip, unit
        const P2 tail = {tip[0] - dir[0] * lengthMm * scale, tip[1] - dir[1] * lengthMm * scale};
        line(tail, tip, layer);
        const double a = 2.0 * scale, b = 0.6 * scale;
        poly({tip, {tip[0] - dir[0] * a - dir[1] * b, tip[1] - dir[1] * a + dir[0] * b}, {tip[0] - dir[0] * a + dir[1] * b, tip[1] - dir[1] * a - dir[0] * b}}, true, layer);
        return tail;
    };
    const auto number = [](double v) { return QString::number(roundDec(v, std::fabs(v) < 10.0 ? 2 : 1)); };
    const auto pointOn = [&](const FeaMember& m, double x) {
        const FeaNode& a = nodes[m.nodeI];
        return project(a.x + m.ex[0] * x, a.y + m.ex[1] * x, a.z + m.ex[2] * x);
    };
    const auto unit = [&](const V3& v) { // direction of a space vector on the sheet
        const P2 p = project(v[0], v[1], v[2]);
        const double n = std::hypot(p[0], p[1]);
        return n > 1e-9 ? P2{p[0] / n, p[1] / n} : P2{0.0, 1.0};
    };
    const auto title = [&](const QString& value) { text({minX, maxY + (kUpMm - 6.0) * scale}, value, 3.5, QStringLiteral("middle_left")); };
    const QString loads = QStringLiteral("КР_Нагрузки");

    // 1. Scheme: members, supports, loads
    title(QStringLiteral("Расчётная схема"));
    std::vector<P2> inward(nodes.size(), P2{0.0, 0.0}); // sum of the directions into the members
    for (const FeaMember& m : members) {
        const P2 a = pointOn(m, 0.0), b = pointOn(m, m.L);
        line(a, b, QStringLiteral("КР_Стержни"));
        const double n = std::hypot(b[0] - a[0], b[1] - a[1]);
        if (n < 1e-6) continue;
        const P2 d = {(b[0] - a[0]) / n, (b[1] - a[1]) / n};
        inward[m.nodeI][0] += d[0]; inward[m.nodeI][1] += d[1];
        inward[m.nodeJ][0] -= d[0]; inward[m.nodeJ][1] -= d[1];
    }
    const QString supportLayer = QStringLiteral("КР_Опоры");
    for (size_t i = 0; i < nodes.size(); ++i) {
        const FeaNode& n = nodes[i];
        const P2 c = project(n.x, n.y, n.z);
        const double u = scale;
        circle(c, 0.7 * u, QStringLiteral("КР_Узлы"));
        const bool sx = n.fixed[0], sy = n.fixed[1], sr = n.fixed[5];
        const bool spring = std::any_of(n.spring.begin(), n.spring.end(), [](double v) { return v > 0.0; });
        P2 out = {0.0, -1.0}; // away from the structure
        const auto ground = [&](const P2& at, double half) { // a line across "out" with ticks behind it
            const P2 t = {-out[1], out[0]};
            line({at[0] - t[0] * half, at[1] - t[1] * half}, {at[0] + t[0] * half, at[1] + t[1] * half}, supportLayer);
            for (int k = -2; k <= 2; ++k) {
                const P2 q = {at[0] + t[0] * half * k / 2.0, at[1] + t[1] * half * k / 2.0};
                line(q, {q[0] + (out[0] - 0.7 * t[0]) * 1.5 * u, q[1] + (out[1] - 0.7 * t[1]) * 1.5 * u}, supportLayer);
            }
        };
        const auto shifted = [&](double mm) { return P2{c[0] + out[0] * mm * u, c[1] + out[1] * mm * u}; };
        const auto triangle = [&] {
            const P2 t = {-out[1], out[0]}, base = shifted(4.0);
            poly({c, {base[0] - t[0] * 2.3 * u, base[1] - t[1] * 2.3 * u}, {base[0] + t[0] * 2.3 * u, base[1] + t[1] * 2.3 * u}}, true, supportLayer);
        };
        if (sx && sy && sr) {
            const double k = std::hypot(inward[i][0], inward[i][1]);
            if (k > 1e-6) out = {-inward[i][0] / k, -inward[i][1] / k};
            ground(c, 4.0 * u);
        } else if (sx && sy) {
            triangle();
            ground(shifted(4.0), 3.5 * u);
        } else if (sx || sy) {
            if (sx) out = {-1.0, 0.0};
            triangle();
            ground(shifted(5.2), 3.5 * u);
        } else if (std::any_of(n.fixed.begin(), n.fixed.end(), [](bool v) { return v; })) {
            poly({{c[0] - 1.5 * u, c[1] - 1.5 * u}, {c[0] + 1.5 * u, c[1] - 1.5 * u}, {c[0] + 1.5 * u, c[1] + 1.5 * u}, {c[0] - 1.5 * u, c[1] + 1.5 * u}}, true, supportLayer);
        }
        if (spring) {
            if (!(n.spring[1] > 0.0) && n.spring[0] > 0.0) out = {-1.0, 0.0};
            const P2 t = {-out[1], out[0]};
            std::vector<P2> zigzag = {c};
            for (int k = 1; k <= 5; ++k) {
                const P2 q = shifted(k * 1.2);
                const double side = k % 2 ? 1.3 * u : -1.3 * u;
                zigzag.push_back({q[0] + t[0] * side, q[1] + t[1] * side});
            }
            zigzag.push_back(shifted(7.0));
            poly(zigzag, false, supportLayer);
            ground(shifted(7.0), 3.0 * u);
        }
    }
    for (const FeaMember& m : members) {
        const P2 a = pointOn(m, 0.0), b = pointOn(m, m.L);
        const auto spread = [&](double q1, double q2, const V3& axis) {
            if (std::fabs(q1) + std::fabs(q2) < 1e-9) return;
            const P2 dir = unit(axis);
            const double most = std::max(std::fabs(q1), std::fabs(q2));
            const int count = std::clamp(static_cast<int>(std::hypot(b[0] - a[0], b[1] - a[1]) / (8.0 * scale)), 2, 24);
            std::vector<P2> tails;
            for (int k = 0; k <= count; ++k) {
                const double part = static_cast<double>(k) / count, q = q1 + (q2 - q1) * part;
                const P2 tip = {a[0] + (b[0] - a[0]) * part, a[1] + (b[1] - a[1]) * part};
                const double s = q < 0.0 ? -1.0 : 1.0;
                const double size = 6.0 * std::fabs(q) / most;
                tails.push_back({tip[0] - dir[0] * s * size * scale, tip[1] - dir[1] * s * size * scale});
                if (size > 2.0) arrow(tip, {dir[0] * s, dir[1] * s}, size, loads);
            }
            poly(tails, false, loads);
            const double s = q1 + q2 < 0.0 ? 1.0 : -1.0;
            label({(a[0] + b[0]) / 2 + dir[0] * s * 6.0 * scale, (a[1] + b[1]) / 2 + dir[1] * s * 6.0 * scale}, {dir[0] * s, dir[1] * s}, 0.8,
                  q1 == q2 ? QStringLiteral("q = %1 кН/м").arg(number(std::fabs(q1) / 1000.0))
                           : QStringLiteral("q = %1…%2 кН/м").arg(number(std::fabs(q1) / 1000.0), number(std::fabs(q2) / 1000.0)), 2.5);
        };
        spread(m.q1y, m.q2y, m.ey);
        spread(m.q1z, m.q2z, m.ez);
        if (std::fabs(m.q1x) + std::fabs(m.q2x) > 1e-9) {
            label({(a[0] + b[0]) / 2, (a[1] + b[1]) / 2}, unit(m.ey), 2.0, QStringLiteral("вдоль оси q = %1 кН/м").arg(number(std::fabs(m.q1x) / 1000.0)), 2.5);
        }
    }
    const auto force = [&](const P2& at, const V3& f) {
        for (int d = 0; d < 3; ++d) {
            if (std::fabs(f[d]) < 1e-9) continue;
            const V3 axis = {d == 0 ? f[d] : 0.0, d == 1 ? f[d] : 0.0, d == 2 ? f[d] : 0.0};
            const P2 dir = unit(axis);
            const P2 tail = arrow({at[0] - dir[0] * 0.9 * scale, at[1] - dir[1] * 0.9 * scale}, dir, 12.0, loads);
            label(tail, {-dir[0], -dir[1]}, 0.8, QStringLiteral("P = %1 кН").arg(number(std::fabs(f[d]) / 1000.0)), 2.5);
        }
    };
    const auto couple = [&](const P2& at, const V3& v) {
        static const std::array<QString, 3> kAxis = {QStringLiteral("Mx"), QStringLiteral("My"), QStringLiteral("Mz")};
        for (int d = 0; d < 3; ++d) {
            if (std::fabs(v[d]) < 1e-9) continue;
            std::vector<P2> arc;
            for (int k = 0; k <= 12; ++k) { // counter-clockwise when positive
                const double angle = (v[d] > 0.0 ? -60.0 + k * 20.0 : 240.0 - k * 20.0) * kPi / 180.0;
                arc.push_back({at[0] + 3.5 * scale * std::cos(angle), at[1] + 3.5 * scale * std::sin(angle)});
            }
            const P2 tip = arc.back(), before = arc[arc.size() - 2];
            const double n = std::hypot(tip[0] - before[0], tip[1] - before[1]);
            poly(arc, false, loads);
            arrow(tip, {(tip[0] - before[0]) / n, (tip[1] - before[1]) / n}, 0.1, loads);
            label(at, {0.0, 1.0}, 4.5, QStringLiteral("%1 = %2 кН·м").arg(kAxis[d], number(v[d] / 1000.0)), 2.5);
        }
    };
    for (const FeaNode& n : nodes) {
        const P2 at = project(n.x, n.y, n.z);
        force(at, {n.load[0], n.load[1], n.load[2]});
        couple(at, {n.load[3], n.load[4], n.load[5]});
    }
    for (const FeaMember& m : members) {
        for (const FeaPointLoad& pl : m.pointLoads) {
            const auto global = [&](double x, double y, double z) {
                return V3{x * m.ex[0] + y * m.ey[0] + z * m.ez[0], x * m.ex[1] + y * m.ey[1] + z * m.ez[1], x * m.ex[2] + y * m.ey[2] + z * m.ez[2]};
            };
            const P2 at = pointOn(m, pl.a);
            const V3 f = global(pl.px, pl.py, pl.pz);
            const double size = std::hypot(f[0], f[1], f[2]);
            if (size > 1e-9) {
                const P2 dir = unit(f);
                const P2 tail = arrow({at[0] - dir[0] * 0.4 * scale, at[1] - dir[1] * 0.4 * scale}, dir, 12.0, loads);
                label(tail, {-dir[0], -dir[1]}, 0.8, QStringLiteral("P = %1 кН").arg(number(size / 1000.0)), 2.5);
            }
            couple(at, global(pl.mx, pl.my, pl.mz));
        }
    }
    for (const FeaMember& m : members) {
        const P2 a = pointOn(m, 0.0), b = pointOn(m, m.L);
        P2 down = unit(m.ey);
        if (down[1] > 0.01 || (std::fabs(down[1]) <= 0.01 && down[0] < 0.0)) down = {-down[0], -down[1]};
        label({(a[0] + b[0]) / 2, (a[1] + b[1]) / 2}, down, 1.2, m.profileName.isEmpty() ? m.id : QStringLiteral("%1, %2").arg(m.id, m.profileName), 2.5);
    }
    for (size_t i = 0; i < nodes.size(); ++i) {
        const FeaNode& n = nodes[i];
        label(project(n.x, n.y, n.z), {0.6, 0.8}, 2.4, n.id, 2.5);
    }

    // 2. Diagrams
    for (size_t k = 0; k < diagrams.size(); ++k) {
        const Diagram& d = diagrams[k];
        const int place = static_cast<int>(k) + 1;
        origin = {(place % columns) * stepX, -(place / columns) * stepY};
        title(QStringLiteral("%1, %2").arg(d.title, d.unit));
        for (size_t mi = 0; mi < members.size(); ++mi) {
            const FeaMember& m = members[mi];
            const std::array<double, 12>& f = sol.memberLocalForces[mi];
            const P2 a = pointOn(m, 0.0), b = pointOn(m, m.L);
            line(a, b, QStringLiteral("КР_Стержни"));
            P2 side = unit(d.alongZ ? m.ez : m.ey);
            if (d.value == &SectionForces::N) { // compression outside the frame, so that opposite columns do not write over each other
                const double away = side[0] * (a[0] + b[0] - minX - maxX) + side[1] * (a[1] + b[1] - minY - maxY);
                if (away > 1.0) side = {-side[0], -side[1]};
            }
            const auto ordinate = [&](double x, double value) {
                const P2 p = pointOn(m, x);
                const double size = d.sign * value / d.peak * kAmpMm * scale;
                return P2{p[0] + side[0] * size, p[1] + side[1] * size};
            };
            struct Mark { double x, value; };
            std::vector<P2> curve = {a};
            std::vector<Mark> marks;
            const std::vector<std::pair<double, bool>> samples = samplePoints(m, f);
            Mark low{0.0, 0.0}, high{0.0, 0.0};
            for (size_t i = 0; i < samples.size(); ++i) {
                const double x = samples[i].first, value = forcesAt(m, f, x, samples[i].second).*d.value / 1000.0;
                curve.push_back(ordinate(x, value));
                if (i == 0 || i + 1 == samples.size()) marks.push_back({x, value});
                if (value < low.value - 1e-6) low = {x, value};
                if (value > high.value + 1e-6) high = {x, value};
            }
            curve.push_back(b);
            poly(curve, false, d.layer);
            {
                const bool level = std::all_of(samples.begin(), samples.end(), [&](const std::pair<double, bool>& p) {
                    return std::fabs(forcesAt(m, f, p.first, p.second).*d.value / 1000.0 - marks.front().value) < 0.01 * d.peak;
                });
                if (level) marks = {{m.L / 2.0, marks.front().value}}; // one value for a constant force
            }
            for (const Mark& extreme : {low, high}) {
                const bool known = std::any_of(marks.begin(), marks.end(), [&](const Mark& mark) { return std::fabs(mark.value - extreme.value) < 0.03 * d.peak; });
                if (!known) marks.push_back(extreme);
            }
            for (const Mark& mark : marks) {
                if (std::fabs(mark.value) < 0.02 * d.peak) continue;
                const double s = d.sign * mark.value < 0.0 ? -1.0 : 1.0;
                // The value stands a little inside the member, so that the ends of two members do not write over each other.
                const double x = std::clamp(mark.x, std::min(m.L / 2, 5e-3 * scale), std::max(m.L / 2, m.L - 5e-3 * scale));
                const P2 p = ordinate(mark.x, mark.value), base = pointOn(m, mark.x), moved = pointOn(m, x);
                label({p[0] + moved[0] - base[0], p[1] + moved[1] - base[1]}, {side[0] * s, side[1] * s}, 0.8, number(mark.value), 2.5);
            }
        }
    }

    QJsonArray rows;
    for (size_t mi = 0; mi < members.size(); ++mi) {
        const FeaMember& m = members[mi];
        const FeaSolveOutput::MemberMetrics& mm = sol.memberMetrics[mi];
        const auto most = [](double a, double b, double c = 0.0, double d = 0.0) {
            return QString::number(roundDec(std::max({std::fabs(a), std::fabs(b), std::fabs(c), std::fabs(d)}), 2));
        };
        rows.append(QJsonArray{
            m.id, m.profileName.isEmpty() ? QStringLiteral("по A, I") : m.profileName, most(mm.mzMax, mm.mzMin, mm.myMax, mm.myMin), most(mm.qyMax, mm.qyMin, mm.qzMax, mm.qzMin),
            most(mm.nMax, mm.nMin), QString::number(roundDec(mm.spanDeflMm, 2)), m.stressKnown ? QString::number(roundDec(mm.strengthUtil, 3)) : QStringLiteral("—")
        });
    }
    const auto layer = [](const char16_t* name, int color, double weight) {
        return QJsonObject{{QStringLiteral("name"), QString::fromUtf16(name)}, {QStringLiteral("color"), color}, {QStringLiteral("lineweight_mm"), weight}};
    };
    const QString scaleText = QStringLiteral("1:%1").arg(scale, 0, 'f', 0);
    return QJsonObject{
        {QStringLiteral("standard_profile"), QStringLiteral("RU_GOST")},
        {QStringLiteral("scale"), scaleText},
        {QStringLiteral("layers"), QJsonArray{layer(u"КР_Стержни", 7, 0.5), layer(u"КР_Узлы", 2, 0.25), layer(u"КР_Опоры", 3, 0.35), layer(u"КР_Нагрузки", 6, 0.25),
                                              layer(u"КР_Эпюра_M", 1, 0.35), layer(u"КР_Эпюра_Q", 5, 0.35), layer(u"КР_Эпюра_N", 4, 0.35)}},
        {QStringLiteral("entities"), entities},
        {QStringLiteral("tables"), QJsonArray{QJsonObject{
            {QStringLiteral("title"), QStringLiteral("Результаты расчёта стержней")},
            {QStringLiteral("layout"), QStringLiteral("Лист 1")},
            {QStringLiteral("dock"), QStringLiteral("top_right")},
            {QStringLiteral("headers"), QJsonArray{QStringLiteral("Элемент"), QStringLiteral("Профиль"), QStringLiteral("|M|, кН·м"), QStringLiteral("|Q|, кН"),
                                                   QStringLiteral("|N|, кН"), QStringLiteral("f, мм"), QStringLiteral("Кисп")}},
            {QStringLiteral("col_widths"), QJsonArray{18, 24, 18, 16, 16, 14, 14}},
            {QStringLiteral("rows"), rows}
        }}},
        {QStringLiteral("gost_sheet"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("Лист 1")},
            {QStringLiteral("format"), QStringLiteral("A3")},
            {QStringLiteral("orientation"), QStringLiteral("landscape")},
            {QStringLiteral("form"), 3},
            {QStringLiteral("scale"), scaleText},
            {QStringLiteral("drawing_title"), QStringLiteral("Расчётная схема и эпюры усилий")}
        }}
    };
}

// ============================================================================
// PART 2: ISO 286-1/2 (GOST 25346/25347) & LINEAR TOLERANCE CHAINS
// ============================================================================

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
    const auto refuse = [&](const QString& text) { return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, text); };
    const auto cancelled = [&] { return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled.")); };
    if (AiToolCancellation::isCancelled()) return cancelled();

    const QJsonArray nodesArr = inputs.value(QStringLiteral("nodes")).toArray();
    const QJsonArray membersArr = inputs.value(QStringLiteral("members")).toArray();
    const QJsonArray nodalLoadsArr = inputs.value(QStringLiteral("nodal_loads")).toArray();
    const QJsonArray memberLoadsArr = inputs.value(QStringLiteral("member_loads")).toArray();
    QStringList missing;
    if (nodesArr.size() < 2) missing.append(QStringLiteral("nodes (min 2)"));
    if (membersArr.isEmpty()) missing.append(QStringLiteral("members (min 1)"));
    if (!missing.isEmpty()) {
        return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                        QStringLiteral("frame_beam_2d_3d_fea requires at least 2 nodes and 1 member."), missing);
    }

    // A flat scheme becomes spatial by an explicit "3d" or by any coordinate or load out of its plane.
    const QString dimension = inputs.value(QStringLiteral("dimension")).toString().trimmed().toLower();
    if (!dimension.isEmpty() && dimension != QLatin1String("2d") && dimension != QLatin1String("3d")) {
        return refuse(QStringLiteral("Unknown dimension '%1' (expected 2d or 3d).").arg(dimension));
    }
    QString spatial;
    for (const QJsonArray& array : {nodesArr, membersArr, nodalLoadsArr, memberLoadsArr}) {
        for (const QJsonValue& v : array) {
            for (const char* key : {"z", "fz_kn", "mx_knm", "my_knm", "qz_kn_m", "pz_kn"}) {
                if (std::fabs(v.toObject().value(QLatin1String(key)).toDouble()) > 1e-12) spatial = QLatin1String(key);
            }
        }
    }
    if (dimension == QLatin1String("2d") && !spatial.isEmpty()) {
        return refuse(QStringLiteral("'%1' acts out of the plane of a 2d scheme. Pass dimension = 3d.").arg(spatial));
    }
    const bool is3d = dimension == QLatin1String("3d") || !spatial.isEmpty();
    const int dpn = is3d ? 6 : 3;
    if (nodesArr.size() * dpn > 2400) return refuse(QStringLiteral("The scheme is too large: %1 nodes, at most %2.").arg(nodesArr.size()).arg(2400 / dpn));

    QStringList assumptions, warnings;
    const auto addLoads = [](FeaNode& n, const QJsonObject& o) {
        static const std::array<QString, 6> kKeys = {QStringLiteral("fx_kn"), QStringLiteral("fy_kn"), QStringLiteral("fz_kn"),
                                                     QStringLiteral("mx_knm"), QStringLiteral("my_knm"), QStringLiteral("mz_knm")};
        for (int d = 0; d < 6; ++d) n.load[d] += o.value(kKeys[d]).toDouble() * 1000.0;
    };

    std::vector<FeaNode> nodes;
    QMap<QString, int> nodeIndex;
    for (int i = 0; i < nodesArr.size(); ++i) {
        const QJsonObject no = nodesArr.at(i).toObject();
        FeaNode n;
        n.id = no.value(QStringLiteral("id")).toString(QStringLiteral("N%1").arg(i + 1));
        if (nodeIndex.contains(n.id)) return refuse(QStringLiteral("Two nodes have the id '%1'.").arg(n.id));
        if (!no.contains(QStringLiteral("x")) || !no.contains(QStringLiteral("y"))) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id, QStringLiteral("Node '%1' needs both coordinates x and y.").arg(n.id),
                            {QStringLiteral("nodes[%1].x|y").arg(i)});
        }
        n.x = no.value(QStringLiteral("x")).toDouble();
        n.y = no.value(QStringLiteral("y")).toDouble();
        n.z = no.value(QStringLiteral("z")).toDouble();
        n.support = no.value(QStringLiteral("support")).toString().trimmed().toLower();
        const QString& s = n.support;
        if (s == QLatin1String("fixed") || s == QLatin1String("clamped") || s == QLatin1String("encastre") || s == QStringLiteral("заделка") || s == QStringLiteral("жёсткая") || s == QStringLiteral("жесткая")) {
            n.fixed = {true, true, true, true, true, true};
        } else if (s == QLatin1String("pinned") || s == QLatin1String("hinge") || s == QLatin1String("pin") || s == QStringLiteral("шарнир") || s == QStringLiteral("шарнирная")) {
            n.fixed = {true, true, true, false, false, false};
        } else if (s == QLatin1String("roller") || s == QLatin1String("roller_y") || s == QStringLiteral("каток") || s == QStringLiteral("подвижная")) {
            n.fixed = {false, true, true, false, false, false};
        } else if (s == QLatin1String("roller_x")) {
            n.fixed = {true, false, true, false, false, false};
        } else if (s == QLatin1String("roller_z")) {
            n.fixed = {false, false, true, false, false, false};
        } else if (!s.isEmpty() && s != QLatin1String("free") && s != QLatin1String("none")) {
            return refuse(QStringLiteral("Node '%1' has an unknown support '%2' (expected fixed, pinned, roller, roller_x, roller_z, free, or fix_ux..fix_rz).").arg(n.id, s));
        }
        static const std::array<QString, 6> kFix = {QStringLiteral("fix_ux"), QStringLiteral("fix_uy"), QStringLiteral("fix_uz"),
                                                    QStringLiteral("fix_rx"), QStringLiteral("fix_ry"), QStringLiteral("fix_rz")};
        static const std::array<QString, 6> kSpring = {QStringLiteral("kx_kn_m"), QStringLiteral("ky_kn_m"), QStringLiteral("kz_kn_m"),
                                                       QStringLiteral("krx_knm_rad"), QStringLiteral("kry_knm_rad"), QStringLiteral("krz_knm_rad")};
        for (int d = 0; d < 6; ++d) {
            if (no.contains(kFix[d])) n.fixed[d] = no.value(kFix[d]).toBool();
            n.spring[d] = no.value(kSpring[d]).toDouble() * 1000.0;
            if (n.spring[d] < 0.0) return refuse(QStringLiteral("Node '%1' has a negative stiffness %2.").arg(n.id, kSpring[d]));
        }
        addLoads(n, no);
        nodeIndex.insert(n.id, i);
        nodes.push_back(n);
    }
    for (const QJsonValue& v : nodalLoadsArr) {
        const QJsonObject lo = v.toObject();
        const QString id = lo.value(QStringLiteral("node")).toString();
        if (!nodeIndex.contains(id)) return refuse(QStringLiteral("Nodal load references unknown node '%1'.").arg(id));
        addLoads(nodes[nodeIndex.value(id)], lo);
    }

    const double deflLimitRatio = inputs.value(QStringLiteral("deflection_limit_ratio")).toDouble(250.0);
    if (deflLimitRatio <= 0.0) return refuse(QStringLiteral("deflection_limit_ratio must be > 0: 250 means L/250."));
    const bool autoSelect = inputs.value(QStringLiteral("auto_select_section")).toBool(false);
    const QString catalog = inputs.value(QStringLiteral("catalog")).toString(QStringLiteral("gost")).trimmed().toLower();
    const QString family = inputs.value(QStringLiteral("profile_family")).toString().trimmed().toLower();
    std::vector<const SteelSection*> candidates;
    for (const SteelSection& c : steelCatalog()) {
        if (catalog == QString::fromUtf16(c.catalog) && (family.isEmpty() || family == QString::fromUtf16(c.family))) candidates.push_back(&c);
    }
    if (candidates.empty()) {
        return refuse(QStringLiteral("No profiles in catalog '%1'%2 (catalogs gost, en, aisc; families i_beam, channel, tube, ipe, hea, heb, w).")
                          .arg(catalog, family.isEmpty() ? QString() : QStringLiteral(", profile_family '%1'").arg(family)));
    }
    std::sort(candidates.begin(), candidates.end(), [](const SteelSection* a, const SteelSection* b) { return a->massKgM < b->massKgM; });

    std::vector<FeaMember> members;
    QMap<QString, int> memberIndex;
    QStringList noModulus;
    for (int i = 0; i < membersArr.size(); ++i) {
        const QJsonObject mo = membersArr.at(i).toObject();
        const auto value = [&](const char* key) { return mo.value(QLatin1String(key)).toDouble(); };
        const auto has = [&](const char* key) { return mo.contains(QLatin1String(key)); };
        FeaMember m;
        m.id = mo.value(QStringLiteral("id")).toString(QStringLiteral("M%1").arg(i + 1));
        if (memberIndex.contains(m.id)) return refuse(QStringLiteral("Two members have the id '%1'.").arg(m.id));
        const QString start = mo.value(QStringLiteral("start")).toString(), end = mo.value(QStringLiteral("end")).toString();
        if (!nodeIndex.contains(start) || !nodeIndex.contains(end)) {
            return refuse(QStringLiteral("Member '%1' references unknown node(s) '%2' -> '%3'.").arg(m.id, start, end));
        }
        m.nodeI = nodeIndex.value(start);
        m.nodeJ = nodeIndex.value(end);
        if (m.nodeI == m.nodeJ) return refuse(QStringLiteral("Member '%1' has identical start and end node.").arg(m.id));
        buildMemberAxes(m, nodes[m.nodeI], nodes[m.nodeJ], is3d);
        if (m.L <= 1e-9) return refuse(QStringLiteral("Member '%1' has zero length.").arg(m.id));

        m.type = mo.value(QStringLiteral("type")).toString(QStringLiteral("frame")).trimmed().toLower();
        static const QStringList kTypes = {QStringLiteral("frame"), QStringLiteral("beam"), QStringLiteral("column"), QStringLiteral("shaft"), QStringLiteral("truss")};
        if (!kTypes.contains(m.type)) return refuse(QStringLiteral("Member '%1' has an unknown type '%2' (expected %3).").arg(m.id, m.type, kTypes.join(QStringLiteral(", "))));
        m.releaseI = mo.value(QStringLiteral("release_i")).toBool(false);
        m.releaseJ = mo.value(QStringLiteral("release_j")).toBool(false);
        if (has("alpha_per_c")) m.alpha = value("alpha_per_c");

        const QString profileText = mo.value(QStringLiteral("profile")).toString().trimmed();
        const QString shape = mo.value(QStringLiteral("section_shape")).toString().trimmed().toLower();
        QString sectionCatalog;
        if (!profileText.isEmpty()) {
            const SteelSection* section = findSteelSection(profileText);
            if (!section) {
                return refuse(QStringLiteral("Member '%1': profile '%2' is not in the catalogue. Give another profile, or A_cm2, Iz_cm4, Wz_cm3 of this one.").arg(m.id, profileText));
            }
            applySteelSection(m, *section);
            sectionCatalog = QString::fromUtf16(section->catalog);
            if (has("A_cm2") || has("Iz_cm4") || !shape.isEmpty()) {
                warnings.append(QStringLiteral("Стержень %1: взяты данные профиля %2 из каталога, другие заданные размеры сечения не учтены.").arg(m.id, m.profileName));
            }
        } else if (shape == QLatin1String("circle") || shape == QLatin1String("solid_shaft")) {
            const double d = value("diameter_mm") * 1e-3;
            if (d <= 0.0) return refuse(QStringLiteral("Member '%1' circular section requires diameter_mm > 0.").arg(m.id));
            m.A = kPi * d * d / 4.0;
            m.Iz = m.Iy = kPi * std::pow(d, 4) / 64.0;
            m.Wz = m.Wy = kPi * std::pow(d, 3) / 32.0;
            m.J = 2.0 * m.Iz;
            m.Wt = 2.0 * m.Wz;
            m.Avy = m.Avz = 0.75 * m.A;
            m.h = d;
            m.profileName = QStringLiteral("Ø%1").arg(roundDec(d * 1e3, 1));
        } else if (shape == QLatin1String("pipe") || shape == QLatin1String("hollow_shaft")) {
            const double D = value("diameter_mm") * 1e-3;
            const double d = has("wall_mm") ? D - 2e-3 * value("wall_mm") : value("inner_diameter_mm") * 1e-3;
            if (D <= 0.0 || d < 0.0 || d >= D || (!has("wall_mm") && !has("inner_diameter_mm"))) {
                return refuse(QStringLiteral("Member '%1' hollow section requires diameter_mm and wall_mm or inner_diameter_mm, D > d >= 0.").arg(m.id));
            }
            m.A = kPi * (D * D - d * d) / 4.0;
            m.Iz = m.Iy = kPi * (std::pow(D, 4) - std::pow(d, 4)) / 64.0;
            m.Wz = m.Wy = 2.0 * m.Iz / D;
            m.J = 2.0 * m.Iz;
            m.Wt = 2.0 * m.J / D;
            // tau = Q S / (I s) at the neutral axis, S = (D^3 - d^3) / 12, s = D - d
            m.Avy = m.Avz = m.Iz * (D - d) * 12.0 / (std::pow(D, 3) - std::pow(d, 3));
            m.h = D;
            m.profileName = QStringLiteral("Ø%1x%2").arg(roundDec(D * 1e3, 1)).arg(roundDec((D - d) * 500.0, 1));
        } else if (shape == QLatin1String("rect") || shape == QLatin1String("rectangle")) {
            const double b = value("width_mm") * 1e-3, h = value("height_mm") * 1e-3;
            if (b <= 0.0 || h <= 0.0) return refuse(QStringLiteral("Member '%1' rectangular section requires width_mm > 0 and height_mm > 0.").arg(m.id));
            m.A = b * h;
            m.Iz = b * h * h * h / 12.0;
            m.Wz = b * h * h / 6.0;
            m.Iy = h * b * b * b / 12.0;
            m.Wy = h * b * b / 6.0;
            const double most = std::max(b, h), least = std::min(b, h), r = least / most;
            m.J = most * least * least * least * (1.0 / 3.0 - 0.21 * r * (1.0 - std::pow(r, 4) / 12.0));
            m.Wt = most * least * least / (3.0 + 1.8 * r);
            m.Avy = m.Avz = m.A / 1.5;
            m.h = h;
            m.profileName = QStringLiteral("%1x%2").arg(roundDec(b * 1e3, 0)).arg(roundDec(h * 1e3, 0));
        } else if (!shape.isEmpty()) {
            return refuse(QStringLiteral("Member '%1' has an unknown section_shape '%2' (expected circle, pipe, rect).").arg(m.id, shape));
        } else if (has("A_cm2") || has("Iz_cm4")) {
            m.A = value("A_cm2") * 1e-4;
            m.Iz = value("Iz_cm4") * 1e-8;
            m.Iy = value("Iy_cm4") * 1e-8;
            m.J = value("J_cm4") * 1e-8;
            m.Wz = value("Wz_cm3") * 1e-6;
            m.Wy = value("Wy_cm3") * 1e-6;
            m.h = value("height_mm") * 1e-3;
            const bool bar = m.type == QLatin1String("truss");
            if (m.A <= 0.0 || (!bar && m.Iz <= 0.0)) return refuse(QStringLiteral("Member '%1' needs A_cm2 > 0%2.").arg(m.id, bar ? QString() : QStringLiteral(" and Iz_cm4 > 0")));
            if (is3d && !bar && (m.Iy <= 0.0 || m.J <= 0.0)) {
                return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id, QStringLiteral("Member '%1' of a spatial scheme also needs Iy_cm4 > 0 and J_cm4 > 0.").arg(m.id),
                                {QStringLiteral("Iy_cm4"), QStringLiteral("J_cm4")});
            }
            m.stressKnown = m.Wz > 0.0 && (!is3d || m.Wy > 0.0);
        } else if (autoSelect) {
            applySteelSection(m, *candidates[candidates.size() / 2]);
            sectionCatalog = catalog;
            m.autoSection = true;
        } else {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                            QStringLiteral("Member '%1' has no section: give profile, section_shape with sizes, A_cm2 + Iz_cm4, or auto_select_section = true.").arg(m.id),
                            {QStringLiteral("members[%1].profile").arg(i)});
        }

        const bool aisc = sectionCatalog == QLatin1String("aisc"), en = sectionCatalog == QLatin1String("en") || sectionCatalog.isEmpty();
        const auto material = [&](const char* key, double fallback) {
            const QString name = QLatin1String(key);
            return mo.contains(name) ? mo.value(name).toDouble() : inputs.value(name).toDouble(fallback);
        };
        m.E = material("E_gpa", aisc ? 200.0 : en ? 210.0 : 206.0) * 1e9;
        m.G = material("G_gpa", aisc ? 77.2 : en ? 81.0 : 79.0) * 1e9;
        m.RyPa = material("Ry_mpa", 240.0) * 1e6;
        m.gammaC = material("gamma_c", 0.95);
        if (m.E <= 0.0 || m.G <= 0.0 || m.RyPa <= 0.0 || m.gammaC <= 0.0) return refuse(QStringLiteral("Member '%1' requires positive E_gpa, G_gpa, Ry_mpa, gamma_c.").arg(m.id));
        const auto assume = [&](const QString& text) { if (!assumptions.contains(text)) assumptions.append(text); };
        const auto given = [&](const char* key) { return has(key) || inputs.contains(QLatin1String(key)); };
        if (!given("E_gpa")) assume(QStringLiteral("Модуль упругости принят E = %1 ГПа%2.").arg(m.E / 1e9).arg(sectionCatalog.isEmpty() ? QString() : QStringLiteral(" для каталога ") + sectionCatalog));
        if (!given("Ry_mpa")) assume(QStringLiteral("Расчётное сопротивление стали принято Ry = 240 МПа."));
        if (!given("gamma_c")) assume(QStringLiteral("Коэффициент условий работы принят γc = 0,95."));

        m.q1y = (value("qy_kn_m") + value("q1_y_kn_m")) * 1000.0;
        m.q2y = (value("qy_kn_m") + value("q2_y_kn_m")) * 1000.0;
        m.q1x = m.q2x = value("qx_kn_m") * 1000.0;
        m.q1z = m.q2z = value("qz_kn_m") * 1000.0;
        m.deltaT = value("delta_t_c");
        m.deltaTGrad = value("delta_t_grad_c");
        memberIndex.insert(m.id, i);
        members.push_back(m);
    }

    for (const QJsonValue& v : memberLoadsArr) {
        const QJsonObject lo = v.toObject();
        const auto value = [&](const char* key) { return lo.value(QLatin1String(key)).toDouble() * 1000.0; };
        const auto hasAny = [&](std::initializer_list<const char*> keys) {
            return std::any_of(keys.begin(), keys.end(), [&](const char* key) { return lo.contains(QLatin1String(key)); });
        };
        const QString id = lo.value(QStringLiteral("member")).toString();
        if (!memberIndex.contains(id)) return refuse(QStringLiteral("Member load references unknown member '%1'.").arg(id));
        FeaMember& m = members[memberIndex.value(id)];
        const QString axes = lo.value(QStringLiteral("coord_system")).toString(QStringLiteral("local")).trimmed().toLower();
        if (axes != QLatin1String("local") && axes != QLatin1String("global")) return refuse(QStringLiteral("Load on '%1' has unknown axes '%2' (expected local or global).").arg(id, axes));
        const auto local = [&](double x, double y, double z) {
            if (axes == QLatin1String("local")) return std::array<double, 3>{x, y, z};
            const auto along = [&](const std::array<double, 3>& e) { return x * e[0] + y * e[1] + z * e[2]; };
            return std::array<double, 3>{along(m.ex), along(m.ey), along(m.ez)};
        };
        const bool pointKeys = hasAny({"px_kn", "py_kn", "pz_kn", "mx_knm", "my_knm", "mz_knm", "a_m"});
        const bool spreadKeys = hasAny({"qx_kn_m", "qy_kn_m", "qz_kn_m", "q1_y_kn_m", "q2_y_kn_m"});
        const QString type = lo.value(QStringLiteral("type")).toString(pointKeys ? QStringLiteral("point") : QStringLiteral("distributed")).trimmed().toLower();
        if (type == QLatin1String("point") && !spreadKeys) {
            FeaPointLoad pl;
            pl.a = lo.value(QStringLiteral("a_m")).toDouble(-1.0);
            if (pl.a < 0.0 || pl.a > m.L * (1.0 + 1e-9)) {
                return refuse(QStringLiteral("Point load on '%1' needs a_m from its start within 0..%2 m.").arg(id).arg(roundDec(m.L, 4)));
            }
            pl.a = std::min(pl.a, m.L);
            const std::array<double, 3> p = local(value("px_kn"), value("py_kn"), value("pz_kn"));
            const std::array<double, 3> c = is3d ? local(value("mx_knm"), value("my_knm"), value("mz_knm")) : std::array<double, 3>{0.0, 0.0, value("mz_knm")};
            pl.px = p[0]; pl.py = p[1]; pl.pz = p[2];
            pl.mx = c[0]; pl.my = c[1]; pl.mz = c[2];
            m.pointLoads.push_back(pl);
        } else if ((type == QLatin1String("distributed") || type == QLatin1String("uniform") || type == QLatin1String("thermal")) && !pointKeys) {
            const double qy = value("qy_kn_m");
            const std::array<double, 3> q1 = local(value("qx_kn_m"), qy + value("q1_y_kn_m"), value("qz_kn_m"));
            const std::array<double, 3> q2 = local(value("qx_kn_m"), qy + value("q2_y_kn_m"), value("qz_kn_m"));
            m.q1x += q1[0]; m.q2x += q2[0];
            m.q1y += q1[1]; m.q2y += q2[1];
            m.q1z += q1[2]; m.q2z += q2[2];
            m.deltaT += lo.value(QStringLiteral("delta_t_c")).toDouble();
            m.deltaTGrad += lo.value(QStringLiteral("delta_t_grad_c")).toDouble();
        } else {
            return refuse(QStringLiteral("Load on '%1': type '%2' does not match its values. Use point with a_m, px/py/pz_kn, mx/my/mz_knm, or distributed with qx/qy/qz_kn_m "
                                         "over the whole member (split the member for a partial load), or thermal with delta_t_c.").arg(id, type));
        }
    }

    bool loaded = false;
    for (const FeaNode& n : nodes) loaded = loaded || std::any_of(n.load.begin(), n.load.end(), [](double v) { return v != 0.0; });
    for (FeaMember& m : members) {
        if (std::fabs(m.deltaTGrad) > 1e-12 && m.h <= 0.0) return refuse(QStringLiteral("Member '%1': a temperature gradient needs height_mm of the section.").arg(m.id));
        if (isPlainBar(m)) m.stressKnown = true; // axial force only
        if (!m.stressKnown) noModulus.append(m.id);
        loaded = loaded || !m.pointLoads.empty() || m.deltaT != 0.0 || m.deltaTGrad != 0.0
            || std::fabs(m.q1x) + std::fabs(m.q2x) + std::fabs(m.q1y) + std::fabs(m.q2y) + std::fabs(m.q1z) + std::fabs(m.q2z) > 0.0;
    }
    if (!loaded) warnings.append(QStringLiteral("Нагрузки не заданы: все усилия и перемещения равны нулю."));

    FeaSolveOutput sol = runFeaPass(nodes, members, is3d, deflLimitRatio);
    // Lightest profile that carries the forces of the last pass; from the fourth pass on a profile may only grow.
    std::vector<size_t> chosen(members.size(), candidates.size() / 2);
    QStringList noFit;
    for (int pass = 0; sol.ok && pass < 40 && std::any_of(members.begin(), members.end(), [](const FeaMember& m) { return m.autoSection; }); ++pass) {
        bool changed = false;
        noFit.clear();
        for (size_t mi = 0; mi < members.size(); ++mi) {
            FeaMember& m = members[mi];
            if (!m.autoSection) continue;
            const FeaSolveOutput::MemberMetrics& mm = sol.memberMetrics[mi];
            size_t pick = pass < 4 ? 0 : chosen[mi];
            for (; pick < candidates.size(); ++pick) {
                FeaMember t = m;
                applySteelSection(t, *candidates[pick]);
                // Extremes of different sections are added, which is on the safe side; the next pass gives the exact value.
                const double stress = m.strengthRatio(t, std::max(mm.nMax, -mm.nMin), std::max(mm.qyMax, -mm.qyMin), std::max(mm.qzMax, -mm.qzMin),
                                                      std::max(mm.mxMax, -mm.mxMin), std::max(mm.myMax, -mm.myMin), std::max(mm.mzMax, -mm.mzMin));
                const bool own = pick == chosen[mi];
                const double strength = own ? mm.strengthUtil : stress;
                const double bend = std::max(mm.deflUtilY * m.Iz / t.Iz, mm.deflUtilZ * m.Iy / t.Iy);
                if (strength <= 1.0 && bend <= 1.0 && (!own || mm.deflUtil <= 1.0)) break;
            }
            if (pick == candidates.size()) {
                noFit.append(m.id);
                pick = candidates.size() - 1;
            }
            if (pick != chosen[mi] || pass == 0) {
                changed = changed || pick != chosen[mi];
                chosen[mi] = pick;
                applySteelSection(m, *candidates[pick]);
            }
        }
        if (!changed) break;
        sol = runFeaPass(nodes, members, is3d, deflLimitRatio);
    }
    if (!sol.ok) return AiToolCancellation::isCancelled() ? cancelled() : refuse(sol.error);

    AiCalcResult r = makeOk(meta, profile);
    r.warnings = warnings;
    if (!noModulus.isEmpty()) {
        r.warnings.append(QStringLiteral("Стержни %1: не задан Wz_cm3%2, поэтому прочность не проверена.").arg(noModulus.join(QStringLiteral(", ")), is3d ? QStringLiteral(" или Wy_cm3") : QString()));
    }

    QJsonArray dispArr;
    QJsonArray reactArr;
    for (size_t i = 0; i < nodes.size(); ++i) {
        const FeaNode& n = nodes[i];
        const auto move = [&](int d) { return roundDec(sol.uGlobal[i * dpn + d] * 1000.0, 4); };
        const auto react = [&](int d) { return roundDec(sol.reactionsGlobal[i * dpn + d] / 1000.0, 3); };
        dispArr.append(is3d ? QJsonObject{{QStringLiteral("node"), n.id}, {QStringLiteral("ux_mm"), move(0)}, {QStringLiteral("uy_mm"), move(1)}, {QStringLiteral("uz_mm"), move(2)},
                                          {QStringLiteral("rx_mrad"), move(3)}, {QStringLiteral("ry_mrad"), move(4)}, {QStringLiteral("rz_mrad"), move(5)}}
                            : QJsonObject{{QStringLiteral("node"), n.id}, {QStringLiteral("ux_mm"), move(0)}, {QStringLiteral("uy_mm"), move(1)}, {QStringLiteral("rz_mrad"), move(2)}});
        bool held = false;
        for (int d = 0; d < 6; ++d) held = held || n.fixed[d] || n.spring[d] > 0.0;
        if (!held) continue;
        reactArr.append(is3d ? QJsonObject{{QStringLiteral("node"), n.id}, {QStringLiteral("support"), n.support}, {QStringLiteral("Rx_kn"), react(0)}, {QStringLiteral("Ry_kn"), react(1)},
                                           {QStringLiteral("Rz_kn"), react(2)}, {QStringLiteral("Mx_knm"), react(3)}, {QStringLiteral("My_knm"), react(4)}, {QStringLiteral("Mz_knm"), react(5)}}
                             : QJsonObject{{QStringLiteral("node"), n.id}, {QStringLiteral("support"), n.support}, {QStringLiteral("Rx_kn"), react(0)}, {QStringLiteral("Ry_kn"), react(1)},
                                           {QStringLiteral("Mz_knm"), react(2)}});
    }

    QJsonArray membersOut;
    double gM = 0.0, gQ = 0.0, gN = 0.0, gDefl = 0.0, gSigma = 0.0, gTau = 0.0, gEq = 0.0, gStrength = 0.0, gBend = 0.0;
    bool anyStress = false;
    QStringList squeezed;
    for (size_t mi = 0; mi < members.size(); ++mi) {
        const FeaMember& m = members[mi];
        const FeaSolveOutput::MemberMetrics& mm = sol.memberMetrics[mi];
        gM = std::max({gM, mm.mzMax, -mm.mzMin, mm.myMax, -mm.myMin});
        gQ = std::max({gQ, mm.qyMax, -mm.qyMin, mm.qzMax, -mm.qzMin});
        gN = std::max({gN, mm.nMax, -mm.nMin});
        gDefl = std::max(gDefl, mm.maxDeflMm);
        gBend = std::max(gBend, mm.deflUtil);
        if (m.stressKnown) {
            anyStress = true;
            gSigma = std::max(gSigma, mm.sigmaMaxMpa);
            gTau = std::max(gTau, mm.tauMaxMpa);
            gEq = std::max(gEq, mm.sigmaEqMaxMpa);
            gStrength = std::max(gStrength, mm.strengthUtil);
            if (mm.strengthUtil > 1.0 + 1e-9) {
                breach(r, QStringLiteral("Стержень %1 (%2): прочность не обеспечена, σэкв = %3 МПа больше Ry·γc = %4 МПа.")
                              .arg(m.id, m.profileName).arg(roundDec(mm.sigmaEqMaxMpa, 1)).arg(roundDec(m.RyPa * m.gammaC / 1e6, 1)));
            }
        }
        if (mm.deflUtil > 1.0 + 1e-9) {
            breach(r, QStringLiteral("Стержень %1 (%2): прогиб %3 мм больше предела L/%4 = %5 мм.")
                          .arg(m.id, m.profileName).arg(roundDec(mm.spanDeflMm, 2)).arg(deflLimitRatio).arg(roundDec(mm.spanLengthM * 1000.0 / deflLimitRatio, 2)));
        }
        double slenderness = 0.0;
        const double iMin = m.Iy > 0.0 ? std::min(m.Iy, m.Iz) : m.Iz;
        if (mm.nMin < -1e-3) {
            if (iMin > 0.0) slenderness = m.L / std::sqrt(iMin / m.A);
            squeezed.append(iMin > 0.0 ? QStringLiteral("%1 (N = %2 кН, λ = %3)").arg(m.id).arg(roundDec(mm.nMin, 1)).arg(roundDec(slenderness, 0))
                                       : QStringLiteral("%1 (N = %2 кН)").arg(m.id).arg(roundDec(mm.nMin, 1)));
        }
        const auto stress = [&](double v, int digits) { return m.stressKnown ? QJsonValue(roundDec(v, digits)) : QJsonValue(); };
        QJsonObject out{
            {QStringLiteral("id"), m.id},
            {QStringLiteral("length_m"), roundDec(m.L, 4)},
            {QStringLiteral("selected_profile"), m.profileName},
            {QStringLiteral("auto_selected"), m.autoSection},
            {QStringLiteral("N_max_kn"), roundDec(mm.nMax, 3)},
            {QStringLiteral("N_min_kn"), roundDec(mm.nMin, 3)},
            {QStringLiteral("Qy_max_kn"), roundDec(mm.qyMax, 3)},
            {QStringLiteral("Qy_min_kn"), roundDec(mm.qyMin, 3)},
            {QStringLiteral("Qz_max_kn"), roundDec(mm.qzMax, 3)},
            {QStringLiteral("Qz_min_kn"), roundDec(mm.qzMin, 3)},
            {QStringLiteral("Mx_max_knm"), roundDec(mm.mxMax, 3)},
            {QStringLiteral("Mx_min_knm"), roundDec(mm.mxMin, 3)},
            {QStringLiteral("My_max_knm"), roundDec(mm.myMax, 3)},
            {QStringLiteral("My_min_knm"), roundDec(mm.myMin, 3)},
            {QStringLiteral("Mz_max_knm"), roundDec(mm.mzMax, 3)},
            {QStringLiteral("Mz_min_knm"), roundDec(mm.mzMin, 3)},
            {QStringLiteral("max_deflection_mm"), roundDec(mm.maxDeflMm, 4)},
            {QStringLiteral("span_length_m"), roundDec(mm.spanLengthM, 4)},
            {QStringLiteral("span_deflection_mm"), roundDec(mm.spanDeflMm, 4)},
            {QStringLiteral("deflection_ratio"), roundDec(mm.deflRatio, 6)},
            {QStringLiteral("sigma_max_mpa"), stress(mm.sigmaMaxMpa, 2)},
            {QStringLiteral("tau_max_mpa"), stress(mm.tauMaxMpa, 2)},
            {QStringLiteral("sigma_eq_max_mpa"), stress(mm.sigmaEqMaxMpa, 2)},
            {QStringLiteral("strength_utilization"), stress(mm.strengthUtil, 3)},
            {QStringLiteral("deflection_utilization"), roundDec(mm.deflUtil, 3)},
            {QStringLiteral("diagram"), mm.diagramPoints}
        };
        if (slenderness > 0.0) out.insert(QStringLiteral("slenderness"), roundDec(slenderness, 1));
        membersOut.append(out);
    }
    if (!noFit.isEmpty()) {
        breach(r, QStringLiteral("Автоподбор: в каталоге %1 нет профиля, который проходит для стержней %2; показан самый тяжёлый.").arg(catalog, noFit.join(QStringLiteral(", "))));
    }
    if (!squeezed.isEmpty()) {
        r.warnings.append(QStringLiteral("Сжатые стержни: %1. Их устойчивость не проверена.").arg(squeezed.join(QStringLiteral("; "))));
    }

    setOut(r, "M_max_knm", gM, 3, "kN*m");
    setOut(r, "Q_max_kn", gQ, 3, "kN");
    setOut(r, "N_max_kn", gN, 3, "kN");
    setOut(r, "max_deflection_mm", gDefl, 4, "mm");
    if (anyStress) {
        setOut(r, "sigma_max_mpa", gSigma, 2, "MPa");
        setOut(r, "tau_max_mpa", gTau, 2, "MPa");
        setOut(r, "sigma_eq_max_mpa", gEq, 2, "MPa");
        setOut(r, "max_strength_utilization", gStrength, 3, "1");
    }
    setOut(r, "max_deflection_utilization", gBend, 3, "1");

    const bool balanced = sol.eqMaxResidual < 1e-3 * std::max(1.0, 1e-3 * (gQ + gN + gM));
    if (!balanced) breach(r, QStringLiteral("Равновесие не сошлось: остаток %1 кН. Результатом пользоваться нельзя.").arg(sol.eqMaxResidual));
    assumptions.append(QStringLiteral("Линейно-упругий расчёт по недеформированной схеме. Нагрузки взяты как заданы: собственный вес стержней и коэффициенты надёжности не добавлены."));
    assumptions.append(QStringLiteral("Прогиб пролёта сравнивается с L/%1 от его хорды; консоль — от закреплённого конца, с её вылетом.").arg(deflLimitRatio));
    assumptions.append(QStringLiteral("Нагрузка на стержень в глобальных осях задаётся на метр его длины, а не проекции."));
    r.details = QJsonObject{
        {QStringLiteral("dimension"), is3d ? QStringLiteral("3d") : QStringLiteral("2d")},
        {QStringLiteral("dof_count"), static_cast<int>(nodes.size()) * dpn},
        {QStringLiteral("assumptions"), QJsonArray::fromStringList(assumptions)},
        {QStringLiteral("not_checked"), QStringLiteral("устойчивость (общая, плоской формы изгиба, местная), узлы и соединения, расчёт второго порядка, усталость, "
                                                       "горизонтальные перемещения узлов рамы, прогиб фермы в целом")},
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

// ============================================================================
// PART 2 (public): tolerance chains
// ============================================================================

AiCalcResult AiSystemSolvers::solveMechanicalToleranceChain(const QJsonObject& inputs,
                                                            const AiCalcProfile& profile,
                                                            const QMap<QString, QString>& inputSources)
{
    Q_UNUSED(inputSources);
    const AiCalcProcedureMeta meta = metaMechanicalToleranceChain();
    if (AiToolCancellation::isCancelled()) {
        return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
    }

    // Mode A: ISO 286 limits and fits
    const auto refuse = [&](const QString& text) { return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, text); };
    const auto contradiction = [&](const QString& text) { return makeFail(AiCalcStatus::ContradictoryInputs, meta, profile.id, text); };
    const QJsonArray linksArr = inputs.value(QStringLiteral("links")).toArray();
    const QString fitStr = inputs.value(QStringLiteral("fit")).toString().trimmed();
    QString holeCls = inputs.value(QStringLiteral("hole_class")).toString().trimmed();
    QString shaftCls = inputs.value(QStringLiteral("shaft_class")).toString().trimmed();
    double nomMm = inputs.value(QStringLiteral("nominal_mm")).toDouble();
    const bool hasNom = inputs.contains(QStringLiteral("nominal_mm"));
    QStringList symmetric;

    if (linksArr.isEmpty() && (!fitStr.isEmpty() || !holeCls.isEmpty() || !shaftCls.isEmpty())) {
        if (!fitStr.isEmpty()) {
            double parsedNom = 0.0;
            QString parsedHole, parsedShaft;
            if (!parseFitString(fitStr, &parsedNom, &parsedHole, &parsedShaft)) {
                return refuse(QStringLiteral("Could not parse ISO 286 fit notation '%1' (expected e.g. 'Ø50 H7/g6').").arg(fitStr));
            }
            if ((hasNom && std::fabs(parsedNom - nomMm) > 1e-9) || (!holeCls.isEmpty() && !parsedHole.isEmpty() && holeCls != parsedHole)
                || (!shaftCls.isEmpty() && !parsedShaft.isEmpty() && shaftCls != parsedShaft)) {
                return contradiction(QStringLiteral("fit '%1' disagrees with nominal_mm, hole_class or shaft_class.").arg(fitStr));
            }
            nomMm = parsedNom;
            if (!parsedHole.isEmpty()) holeCls = parsedHole;
            if (!parsedShaft.isEmpty()) shaftCls = parsedShaft;
        } else if (!hasNom) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                            QStringLiteral("ISO 286 fit calculation requires nominal_mm (or fit string like 'Ø50 H7/g6')."),
                            {QStringLiteral("nominal_mm")});
        }
        if ((!holeCls.isEmpty() && !holeCls.at(0).isUpper()) || (!shaftCls.isEmpty() && !shaftCls.at(0).isLower())) {
            return refuse(QStringLiteral("A hole class is written with a capital letter (H7), a shaft class with a small one (h7): hole '%1', shaft '%2'.").arg(holeCls, shaftCls));
        }

        AiCalcResult r = makeOk(meta, profile);
        setOut(r, "nominal_mm", nomMm, 4, "mm");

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

    // Mode B: linear chain, direct (closing link from the links) or inverse (tolerances of the links from the closing link)
    if (linksArr.isEmpty()) {
        return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                        QStringLiteral("mechanical_tolerance_chain requires 'links' array or ISO 286 'fit' specification."),
                        {QStringLiteral("links|fit")});
    }
    if (!fitStr.isEmpty() || !holeCls.isEmpty() || !shaftCls.isEmpty()) {
        return contradiction(QStringLiteral("Both a fit and a chain of links are given: these are two calculations, run them separately."));
    }

    const QString mode = inputs.value(QStringLiteral("mode")).toString(QStringLiteral("direct")).trimmed().toLower();
    const bool inverse = mode == QLatin1String("inverse") || mode == QStringLiteral("обратная");
    if (!inverse && mode != QLatin1String("direct") && mode != QStringLiteral("прямая")) {
        return refuse(QStringLiteral("Unknown mode '%1' (expected direct or inverse).").arg(mode));
    }
    double tSigma = 3.0;
    const bool hasRisk = inputs.contains(QStringLiteral("risk_pct")), hasT = inputs.contains(QStringLiteral("t_sigma"));
    if (hasRisk) {
        const double risk = inputs.value(QStringLiteral("risk_pct")).toDouble();
        if (risk < 1e-6 || risk >= 50.0) return refuse(QStringLiteral("risk_pct must be in [0.000001, 50)."));
        double low = 0.0, high = 10.0; // P(|x| > t) = erfc(t / sqrt 2)
        for (int k = 0; k < 80; ++k) {
            tSigma = 0.5 * (low + high);
            (std::erfc(tSigma / std::sqrt(2.0)) * 100.0 > risk ? low : high) = tSigma;
        }
    }
    if (hasT) {
        const double t = inputs.value(QStringLiteral("t_sigma")).toDouble();
        if (t <= 0.0) return refuse(QStringLiteral("t_sigma must be > 0."));
        if (hasRisk && std::fabs(t - tSigma) > 0.02 * tSigma) {
            return contradiction(QStringLiteral("risk_pct corresponds to t = %1, but t_sigma = %2.").arg(roundDec(tSigma, 3)).arg(t));
        }
        tSigma = t;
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
    QSet<QString> ids;
    for (int i = 0; i < linksArr.size(); ++i) {
        const QJsonObject lo = linksArr.at(i).toObject();
        const auto has = [&](const char* key) { return lo.contains(QLatin1String(key)); };
        const auto value = [&](const char* key, double fallback = 0.0) { return lo.value(QLatin1String(key)).toDouble(fallback); };
        ChainLink lk;
        lk.id = lo.value(QStringLiteral("id")).toString(QStringLiteral("A%1").arg(i + 1));
        if (ids.contains(lk.id)) return refuse(QStringLiteral("Two links have the id '%1'.").arg(lk.id));
        ids.insert(lk.id);
        lk.nominalMm = value("nominal_mm", -1.0);
        if (lk.nominalMm < 0.0) return refuse(QStringLiteral("Link '%1' requires nominal_mm >= 0 (0 for a clearance or misalignment).").arg(lk.id));

        const QJsonValue dv = lo.value(QStringLiteral("direction"));
        const QString word = dv.isDouble() ? QString::number(dv.toDouble()) : dv.toString().trimmed().toLower();
        static const QStringList kUp = {QStringLiteral("1"), QStringLiteral("+1"), QStringLiteral("+"), QStringLiteral("increasing"), QStringLiteral("inc"), QStringLiteral("up"),
                                        QStringLiteral("увеличивающее"), QStringLiteral("увеличивающий")};
        static const QStringList kDown = {QStringLiteral("-1"), QStringLiteral("-"), QStringLiteral("decreasing"), QStringLiteral("dec"), QStringLiteral("reducing"), QStringLiteral("down"),
                                          QStringLiteral("уменьшающее"), QStringLiteral("уменьшающий")};
        if (!kUp.contains(word) && !kDown.contains(word)) {
            return refuse(QStringLiteral("Link '%1' requires direction: increasing (+1) or decreasing (-1).").arg(lk.id));
        }
        lk.dir = kUp.contains(word) ? 1 : -1;
        lk.kDist = value("k_dist", 1.0);
        if (lk.kDist <= 0.0) return refuse(QStringLiteral("Link '%1' requires k_dist > 0.").arg(lk.id));

        const auto take = [&](double es, double ei) { // every way to give the tolerance must agree with the others
            if (lk.hasTol && (std::fabs(es - lk.esMm) > 5e-4 || std::fabs(ei - lk.eiMm) > 5e-4)) return false;
            if (!lk.hasTol) {
                lk.esMm = es;
                lk.eiMm = ei;
            }
            lk.hasTol = true;
            return true;
        };
        bool agree = true;
        if (has("es_mm") != has("ei_mm")) return refuse(QStringLiteral("Link '%1' has only one of es_mm and ei_mm.").arg(lk.id));
        if (has("es_mm")) agree = take(value("es_mm"), value("ei_mm"));
        const QString cls = lo.value(QStringLiteral("tolerance_class")).toString().trimmed();
        if (!cls.isEmpty()) {
            const Iso286DeviationResult iso = computeIso286Class(lk.nominalMm, cls);
            if (!iso.ok) return refuse(QStringLiteral("Link '%1': %2").arg(lk.id, iso.error));
            agree = agree && take(iso.upperUm / 1000.0, iso.lowerUm / 1000.0);
        }
        if (has("pm_mm")) {
            if (value("pm_mm") < 0.0) return refuse(QStringLiteral("Link '%1' requires pm_mm >= 0.").arg(lk.id));
            agree = agree && take(value("pm_mm"), -value("pm_mm"));
        }
        if (has("tolerance_mm")) { // T = ES - EI; alone it is taken symmetric, +-T/2
            const double t = value("tolerance_mm");
            if (t < 0.0) return refuse(QStringLiteral("Link '%1' requires tolerance_mm >= 0.").arg(lk.id));
            if (lk.hasTol) agree = agree && std::fabs(lk.esMm - lk.eiMm - t) < 1e-3;
            else {
                take(t / 2.0, -t / 2.0);
                symmetric.append(lk.id);
            }
        }
        if (!agree) return contradiction(QStringLiteral("Link '%1': tolerance_class, es_mm/ei_mm, pm_mm and tolerance_mm do not agree.").arg(lk.id));
        if (lk.hasTol && lk.esMm < lk.eiMm - 1e-12) return contradiction(QStringLiteral("Link '%1' has upper deviation < lower deviation.").arg(lk.id));
        links.push_back(lk);
    }

    double closingNom = 0.0;
    for (const ChainLink& lk : links) closingNom += lk.dir * lk.nominalMm;
    QStringList assumptions = {QStringLiteral("Вероятностный способ: звенья независимы, поле допуска звена равно 6σ при k_dist = 1, t = %1 (риск %2 %).")
                                   .arg(roundDec(tSigma, 3)).arg(roundDec(std::erfc(tSigma / std::sqrt(2.0)) * 100.0, 3))};
    if (!symmetric.isEmpty()) assumptions.append(QStringLiteral("Звенья %1: tolerance_mm принят как всё поле допуска, симметрично ±T/2.").arg(symmetric.join(QStringLiteral(", "))));
    const double target = inputs.value(QStringLiteral("target_tolerance_mm")).toDouble();
    if (inputs.contains(QStringLiteral("target_tolerance_mm")) && target <= 0.0) return refuse(QStringLiteral("target_tolerance_mm must be > 0."));

    if (inverse) {
        if (target <= 0.0) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                            QStringLiteral("Inverse tolerance chain requires target_tolerance_mm > 0."),
                            {QStringLiteral("target_tolerance_mm")});
        }
        // One accuracy (the same number of tolerance units) for every link without a tolerance; given tolerances keep their share.
        double sumUnits = 0.0, sumSquares = 0.0, givenSum = 0.0, givenSquares = 0.0;
        for (const ChainLink& lk : links) {
            const double t = lk.esMm - lk.eiMm;
            if (lk.hasTol) {
                givenSum += t;
                givenSquares += lk.kDist * lk.kDist * t * t;
                continue;
            }
            const double unit = lk.nominalMm > 0.0 ? iso286ToleranceUnitUm(lk.nominalMm) / 1000.0 : 0.0;
            if (unit <= 0.0) return refuse(QStringLiteral("Link '%1' needs its own tolerance: ISO 286 has no tolerance unit for %2 mm.").arg(lk.id).arg(lk.nominalMm));
            sumUnits += unit;
            sumSquares += lk.kDist * lk.kDist * unit * unit;
        }
        if (sumUnits <= 0.0) return contradiction(QStringLiteral("Every link already has a tolerance, nothing is left to allocate. Use mode = direct."));
        const double leftSquares = std::pow(target * 3.0 / tSigma, 2) - givenSquares;
        if (givenSum >= target && leftSquares <= 0.0) {
            return refuse(QStringLiteral("The given tolerances (%1 mm in total) already use up target_tolerance_mm = %2 mm.").arg(roundDec(givenSum, 4)).arg(target));
        }
        const double aMaxMin = std::max(0.0, target - givenSum) / sumUnits;
        const double aRss = leftSquares > 0.0 ? std::sqrt(leftSquares / sumSquares) : 0.0;
        const auto grade = [](double nominal, double toleranceMm) { // the coarsest standard grade that is not larger
            int best = -2;
            for (int g = -1; g <= 18; ++g) {
                const double it = iso286StandardToleranceUm(nominal, g);
                if (it > 0.0 && it <= toleranceMm * 1000.0 + 1e-6) best = g;
            }
            return best == -2 ? QString() : best == -1 ? QStringLiteral("IT01") : QStringLiteral("IT%1").arg(best);
        };
        QJsonArray allocArr;
        for (const ChainLink& lk : links) {
            const double unit = lk.hasTol ? 0.0 : iso286ToleranceUnitUm(lk.nominalMm) / 1000.0;
            const double given = lk.esMm - lk.eiMm;
            QJsonObject o{
                {QStringLiteral("id"), lk.id},
                {QStringLiteral("nominal_mm"), roundDec(lk.nominalMm, 4)},
                {QStringLiteral("direction"), lk.dir},
                {QStringLiteral("given"), lk.hasTol},
                {QStringLiteral("max_min_tolerance_mm"), roundDec(lk.hasTol ? given : aMaxMin * unit, 4)},
                {QStringLiteral("rss_tolerance_mm"), roundDec(lk.hasTol ? given : aRss * unit, 4)}
            };
            if (!lk.hasTol) {
                o.insert(QStringLiteral("tolerance_unit_i_um"), roundDec(unit * 1000.0, 3));
                o.insert(QStringLiteral("max_min_grade"), grade(lk.nominalMm, aMaxMin * unit));
                o.insert(QStringLiteral("rss_grade"), grade(lk.nominalMm, aRss * unit));
            }
            allocArr.append(o);
        }

        AiCalcResult r = makeOk(meta, profile);
        if (givenSum >= target) breach(r, QStringLiteral("Способ максимума-минимума: заданные допуски (%1 мм) уже больше допуска замыкающего звена %2 мм.").arg(roundDec(givenSum, 4)).arg(target));
        if (leftSquares <= 0.0) breach(r, QStringLiteral("Вероятностный способ: заданные допуски уже исчерпали допуск замыкающего звена %1 мм.").arg(target));
        setOut(r, "closing_nominal_mm", closingNom, 4, "mm");
        setOut(r, "target_tolerance_mm", target, 4, "mm");
        setOut(r, "equal_precision_factor_max_min", aMaxMin, 2, "i");
        setOut(r, "equal_precision_factor_rss", aRss, 2, "i");
        assumptions.append(QStringLiteral("Способ допусков одной точности: одинаковое число единиц допуска ISO 286 у всех звеньев без заданного допуска."));
        r.details = QJsonObject{
            {QStringLiteral("mode"), QStringLiteral("inverse")},
            {QStringLiteral("t_sigma"), tSigma},
            {QStringLiteral("assumptions"), QJsonArray::fromStringList(assumptions)},
            {QStringLiteral("allocated_links"), allocArr}
        };
        return r;
    }

    double esDelta = 0.0, eiDelta = 0.0, sumT = 0.0, sumSqKT = 0.0;
    QJsonArray linksOut;
    for (const ChainLink& lk : links) {
        if (!lk.hasTol) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                            QStringLiteral("Direct chain link '%1' is missing deviations (es_mm/ei_mm or tolerance_class).").arg(lk.id),
                            {QStringLiteral("%1.es_mm|ei_mm|tolerance_class").arg(lk.id)});
        }
        const double T = lk.esMm - lk.eiMm;
        esDelta += lk.dir > 0 ? lk.esMm : -lk.eiMm;
        eiDelta += lk.dir > 0 ? lk.eiMm : -lk.esMm;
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

    AiCalcResult r = makeOk(meta, profile);
    setOut(r, "closing_nominal_mm", closingNom, 4, "mm");
    setOut(r, "max_min_ES_mm", esDelta, 4, "mm");
    setOut(r, "max_min_EI_mm", eiDelta, 4, "mm");
    setOut(r, "max_min_tolerance_mm", sumT, 4, "mm");
    setOut(r, "rss_ES_mm", emDelta + 0.5 * tRss, 4, "mm");
    setOut(r, "rss_EI_mm", emDelta - 0.5 * tRss, 4, "mm");
    setOut(r, "rss_tolerance_mm", tRss, 4, "mm");
    r.details = QJsonObject{
        {QStringLiteral("mode"), QStringLiteral("direct")},
        {QStringLiteral("t_sigma"), tSigma},
        {QStringLiteral("assumptions"), QJsonArray::fromStringList(assumptions)},
        {QStringLiteral("midpoint_deviation_mm"), roundDec(emDelta, 4)},
        {QStringLiteral("links"), linksOut}
    };
    if (target > 0.0) {
        r.details.insert(QStringLiteral("target_tolerance_mm"), target);
        if (sumT > target + 1e-9) breach(r, QStringLiteral("Способ максимума-минимума: допуск замыкающего звена %1 мм больше заданного %2 мм.").arg(roundDec(sumT, 4)).arg(target));
        if (tRss > target + 1e-9) breach(r, QStringLiteral("Вероятностный способ: допуск замыкающего звена %1 мм больше заданного %2 мм.").arg(roundDec(tRss, 4)).arg(target));
    }
    return r;
}

// ============================================================================
// PART 3: HYDRAULIC & VENTILATION NETWORK SOLVER (hydraulic_duct_network_solver)
// ============================================================================

namespace
{

struct NetNode
{
    QString id;
    QString role; // source | junction | terminal
    double demandM3s = 0.0;
    double elevationM = 0.0;
};

struct NetBranch
{
    QString id;
    int u = -1, v = -1;
    double lengthM = 0.0;
    bool rectangular = false;
    int dn = 0; // nominal bore of a steel pipe, 0 when the bore is given
    double dMm = 0.0, wMm = 0.0, hMm = 0.0;
    bool fixedSize = false;
    double zeta = 0.0, roughnessMm = 0.0, equipDpPa = 0.0;
    double flowM3s = 0.0; // positive from u to v

    double areaM2() const { return (rectangular ? wMm * hMm : kPi * dMm * dMm / 4.0) * 1e-6; }
    double dhM() const { return (rectangular ? 2.0 * wMm * hMm / (wMm + hMm) : dMm) * 1e-3; }
};

struct BranchFlow { double velocity = 0.0, lambda = 0.0, unitLoss = 0.0, dp = 0.0; };

// Darcy-Weisbach; laminar 64/Re up to Re = 2320, Altshul above, as in the pipe and duct procedures.
BranchFlow branchFlow(const NetBranch& b, double qM3s, double rho, double nu)
{
    BranchFlow f;
    f.velocity = std::fabs(qM3s) / b.areaM2();
    const double re = f.velocity * b.dhM() / nu;
    if (re < 1e-9) return f;
    f.lambda = re < 2320.0 ? 64.0 / re : 0.11 * std::pow(b.roughnessMm * 1e-3 / b.dhM() + 68.0 / re, 0.25);
    const double dynamic = 0.5 * rho * f.velocity * f.velocity;
    f.unitLoss = f.lambda / b.dhM() * dynamic;
    f.dp = f.unitLoss * b.lengthM + b.zeta * dynamic + b.equipDpPa;
    return f;
}

// Thin orifice in a straight pipe (Idelchik, diagram 4-15): share of the open area for the wanted resistance.
double orificeAreaRatio(double zeta)
{
    double low = 1e-6, high = 1.0;
    for (int k = 0; k < 60; ++k) {
        const double f = 0.5 * (low + high);
        const double z = std::pow((1.0 + 0.707 * std::sqrt(1.0 - f) - f) / f, 2);
        (z > zeta ? low : high) = f;
    }
    return low;
}

struct CycleEdge { int edge; int sign; }; // sign = +1 when the cycle passes the branch from u to v

} // namespace

AiCalcResult AiSystemSolvers::solveHydraulicDuctNetwork(const QJsonObject& inputs,
                                                        const AiCalcProfile& profile,
                                                        const QMap<QString, QString>& inputSources)
{
    Q_UNUSED(inputSources);
    const AiCalcProcedureMeta meta = metaHydraulicDuctNetwork();
    const auto refuse = [&](const QString& text) { return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, text); };
    const auto contradiction = [&](const QString& text) { return makeFail(AiCalcStatus::ContradictoryInputs, meta, profile.id, text); };
    const auto cancelled = [&] { return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled.")); };
    if (AiToolCancellation::isCancelled()) return cancelled();

    const QJsonArray nodesArr = inputs.value(QStringLiteral("nodes")).toArray();
    const QJsonArray branchesArr = inputs.value(QStringLiteral("branches")).toArray();
    QStringList missing;
    if (nodesArr.size() < 2) missing.append(QStringLiteral("nodes (min 2)"));
    if (branchesArr.isEmpty()) missing.append(QStringLiteral("branches (min 1)"));
    if (!missing.isEmpty()) {
        return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id,
                        QStringLiteral("hydraulic_duct_network_solver requires at least 2 nodes and 1 branch."), missing);
    }

    QStringList assumptions;
    const auto given = [&](const char* key) { return inputs.contains(QLatin1String(key)); };
    const auto value = [&](const char* key, double fallback) { return inputs.value(QLatin1String(key)).toDouble(fallback); };

    // Medium
    const QString medium = inputs.value(QStringLiteral("medium")).toString(QStringLiteral("water")).trimmed().toLower();
    const bool isAir = medium == QLatin1String("air") || medium == QLatin1String("ventilation") || medium == QStringLiteral("воздух");
    const bool propylene = medium == QLatin1String("propylene_glycol");
    const bool isGlycol = propylene || medium == QLatin1String("glycol") || medium == QLatin1String("ethylene_glycol");
    if (!isAir && !isGlycol && medium != QLatin1String("water") && medium != QStringLiteral("вода")) {
        return refuse(QStringLiteral("Unknown medium '%1' (expected water, air, ethylene_glycol or propylene_glycol).").arg(medium));
    }
    if (!given("medium")) assumptions.append(QStringLiteral("Среда не задана, принята вода."));
    const double tempC = value("fluid_temp_c", 20.0);
    if (!given("fluid_temp_c")) assumptions.append(QStringLiteral("Температура среды не задана, принято 20 °C."));
    double rho = 0.0, nu = 0.0;
    if (isGlycol) {
        const double pct = value("glycol_pct", 35.0);
        double freezeC = 0.0;
        if (!glycolAt(propylene, pct, tempC, &rho, &nu, &freezeC)) {
            return refuse(QStringLiteral("No properties for %1 % glycol at %2 °C: require 10..60 % by mass, above the freezing point and up to 100 °C.").arg(pct).arg(tempC));
        }
        if (!given("glycol_pct")) assumptions.append(QStringLiteral("Концентрация гликоля не задана, принято 35 %."));
        assumptions.append(QStringLiteral("%1, доля %2 % по массе, замерзание при %3 °C.")
                               .arg(propylene ? QStringLiteral("Пропиленгликоль") : QStringLiteral("Этиленгликоль")).arg(pct).arg(roundDec(freezeC, 1)));
    } else {
        const double minC = isAir ? -40.0 : 0.0, maxC = isAir ? 200.0 : 150.0;
        if (tempC < minC || tempC > maxC) {
            return refuse(QStringLiteral("fluid_temp_c = %1 is outside %2..%3 °C.").arg(tempC).arg(minC).arg(maxC));
        }
        const WaterPoint p = isAir ? airAt(tempC) : waterAt(tempC);
        rho = p.rho;
        nu = p.nu;
    }

    // Limits and the machine
    const bool autoSize = inputs.value(QStringLiteral("auto_size")).toBool(true);
    const double maxVel = value("max_velocity_ms", isAir ? 6.0 : 1.5);
    const double maxUnitLoss = value("max_unit_loss_pa_m", isAir ? 1.5 : 250.0);
    const double efficiency = value("pump_efficiency", isAir ? 0.65 : 0.70);
    const double reserve = value("reserve_head_factor", 1.0);
    if (maxVel <= 0.0 || maxUnitLoss <= 0.0 || efficiency <= 0.0 || efficiency > 1.0 || reserve < 1.0) {
        return refuse(QStringLiteral("Require max_velocity_ms > 0, max_unit_loss_pa_m > 0, 0 < pump_efficiency <= 1, reserve_head_factor >= 1."));
    }
    if (!given("max_velocity_ms")) assumptions.append(QStringLiteral("Предел скорости не задан, принято %1 м/с.").arg(maxVel));
    if (!given("max_unit_loss_pa_m")) assumptions.append(QStringLiteral("Предел удельных потерь не задан, принято %1 Па/м.").arg(maxUnitLoss));
    if (!given("pump_efficiency")) assumptions.append(QStringLiteral("КПД %1 не задан, принято %2.").arg(isAir ? QStringLiteral("вентилятора") : QStringLiteral("насоса")).arg(efficiency));

    // Nodes
    std::vector<NetNode> nodes;
    QMap<QString, int> nodeIdx;
    int sourceIdx = -1;
    double totalDemand = 0.0;
    bool hasElevation = false;
    for (int i = 0; i < nodesArr.size(); ++i) {
        const QJsonObject no = nodesArr.at(i).toObject();
        NetNode nd;
        nd.id = no.value(QStringLiteral("id")).toString(QStringLiteral("N%1").arg(i + 1)).trimmed();
        if (nodeIdx.contains(nd.id)) return contradiction(QStringLiteral("Two nodes have the id '%1'.").arg(nd.id));
        nd.demandM3s = no.value(QStringLiteral("demand_ls")).toDouble() / 1000.0;
        nd.role = no.value(QStringLiteral("role")).toString(nd.demandM3s > 0.0 ? QStringLiteral("terminal") : QStringLiteral("junction")).trimmed().toLower();
        nd.elevationM = no.value(QStringLiteral("elevation_m")).toDouble();
        if (nd.role != QLatin1String("source") && nd.role != QLatin1String("junction") && nd.role != QLatin1String("terminal")) {
            return refuse(QStringLiteral("Node '%1' has an unknown role '%2' (expected source, junction or terminal).").arg(nd.id, nd.role));
        }
        if (nd.demandM3s < 0.0) return refuse(QStringLiteral("Node '%1' has negative demand.").arg(nd.id));
        if (nd.role == QLatin1String("source")) {
            if (sourceIdx >= 0) return refuse(QStringLiteral("Two sources ('%1', '%2'): only one is supported.").arg(nodes[static_cast<size_t>(sourceIdx)].id, nd.id));
            if (nd.demandM3s > 0.0) return contradiction(QStringLiteral("Source '%1' has a demand: put it on a separate terminal.").arg(nd.id));
            sourceIdx = i;
        } else if (nd.role == QLatin1String("terminal") && nd.demandM3s <= 0.0) {
            return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id, QStringLiteral("Terminal '%1' requires demand_ls > 0.").arg(nd.id),
                            {QStringLiteral("%1.demand_ls").arg(nd.id)});
        }
        totalDemand += nd.demandM3s;
        nodeIdx.insert(nd.id, i);
        nodes.push_back(nd);
    }
    if (sourceIdx < 0) {
        return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id, QStringLiteral("One node must have role = source."), {QStringLiteral("nodes[].role = source")});
    }
    if (totalDemand <= 1e-12) return refuse(QStringLiteral("Total network demand must be > 0."));
    for (const NetNode& nd : nodes) hasElevation = hasElevation || std::fabs(nd.elevationM - nodes[static_cast<size_t>(sourceIdx)].elevationM) > 1e-9;

    // Branches
    std::vector<NetBranch> branches;
    std::vector<std::vector<std::pair<int, int>>> adj(nodes.size()); // (neighbour, branch)
    QSet<QString> branchIds;
    QStringList sized, roughAssumed;
    for (int i = 0; i < branchesArr.size(); ++i) {
        const QJsonObject bo = branchesArr.at(i).toObject();
        const auto has = [&](const char* key) { return bo.contains(QLatin1String(key)); };
        const auto num = [&](const char* key, double fallback = 0.0) { return bo.value(QLatin1String(key)).toDouble(fallback); };
        NetBranch b;
        b.id = bo.value(QStringLiteral("id")).toString(QStringLiteral("B%1").arg(i + 1)).trimmed();
        if (branchIds.contains(b.id)) return contradiction(QStringLiteral("Two branches have the id '%1'.").arg(b.id));
        branchIds.insert(b.id);
        const QString from = bo.value(QStringLiteral("from")).toString().trimmed(), to = bo.value(QStringLiteral("to")).toString().trimmed();
        if (!nodeIdx.contains(from) || !nodeIdx.contains(to)) {
            return refuse(QStringLiteral("Branch '%1' references unknown node(s) '%2' -> '%3'.").arg(b.id, from, to));
        }
        b.u = nodeIdx.value(from);
        b.v = nodeIdx.value(to);
        if (b.u == b.v) return refuse(QStringLiteral("Branch '%1' is a self-loop.").arg(b.id));
        b.lengthM = num("length_m");
        b.zeta = num("zeta_local");
        b.equipDpPa = num("equipment_dp_pa");
        b.roughnessMm = num("roughness_mm", isAir ? 0.1 : 0.2);
        if (b.lengthM <= 0.0) return refuse(QStringLiteral("Branch '%1' requires length_m > 0.").arg(b.id));
        if (b.zeta < 0.0 || b.equipDpPa < 0.0 || b.roughnessMm < 0.0) {
            return refuse(QStringLiteral("Branch '%1' requires zeta_local, equipment_dp_pa and roughness_mm >= 0.").arg(b.id));
        }
        if (!has("roughness_mm")) roughAssumed.append(b.id);

        const bool sides = has("width_mm") || has("height_mm"), bore = has("DN_mm") || has("diameter_mm");
        const QString shape = bo.value(QStringLiteral("shape")).toString(sides ? QStringLiteral("rectangular") : QStringLiteral("round")).trimmed().toLower();
        b.rectangular = shape == QLatin1String("rectangular") || shape == QLatin1String("rect") || shape == QStringLiteral("прямоугольный");
        if (!b.rectangular && shape != QLatin1String("round") && shape != QLatin1String("circular") && shape != QStringLiteral("круглый")) {
            return refuse(QStringLiteral("Branch '%1' has an unknown shape '%2' (expected round or rectangular).").arg(b.id, shape));
        }
        if (b.rectangular ? bore : sides) return contradiction(QStringLiteral("Branch '%1': the given sizes do not fit the shape '%2'.").arg(b.id, shape));
        if (b.rectangular && !isAir) return refuse(QStringLiteral("Branch '%1': a rectangular section is supported for air only.").arg(b.id));
        for (const char* key : {"DN_mm", "diameter_mm", "width_mm", "height_mm"}) {
            if (has(key) && num(key) <= 0.0) return refuse(QStringLiteral("Branch '%1' requires %2 > 0.").arg(b.id, QLatin1String(key)));
        }
        if (sides) {
            if (!has("width_mm") || !has("height_mm")) {
                return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id, QStringLiteral("Branch '%1' requires both width_mm and height_mm.").arg(b.id),
                                {QStringLiteral("%1.%2").arg(b.id, has("width_mm") ? QStringLiteral("height_mm") : QStringLiteral("width_mm"))});
            }
            b.wMm = num("width_mm");
            b.hMm = num("height_mm");
        } else if (bore) {
            b.dMm = num("diameter_mm");
            if (has("DN_mm")) {
                double inner = num("DN_mm");
                if (!isAir) {
                    const auto pipe = std::find_if(kSteelPipes.begin(), kSteelPipes.end(), [&](const PipeSize& p) { return std::fabs(p.dn - inner) < 0.01; });
                    if (pipe != kSteelPipes.end()) {
                        b.dn = pipe->dn;
                        inner = pipe->outerMm - 2.0 * pipe->wallMm;
                        if (!has("diameter_mm")) assumptions.append(QStringLiteral("Участок %1: DN %2 принят стальной трубой с внутренним диаметром %3 мм.").arg(b.id).arg(b.dn).arg(inner));
                    } else if (!has("diameter_mm")) {
                        assumptions.append(QStringLiteral("Участок %1: DN %2 нет в таблице стальных труб, принят внутренним диаметром.").arg(b.id).arg(inner));
                    }
                }
                if (!has("diameter_mm")) {
                    b.dMm = inner;
                } else if (std::fabs(b.dMm - inner) > 0.1 * inner) {
                    return contradiction(QStringLiteral("Branch '%1': DN_mm has a bore of %2 mm, but diameter_mm = %3.").arg(b.id).arg(inner).arg(b.dMm));
                }
            }
        }
        b.fixedSize = sides || bore;
        if (!b.fixedSize) {
            if (!autoSize) {
                return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id, QStringLiteral("Branch '%1' has no diameter/size and auto_size is false.").arg(b.id),
                                {QStringLiteral("%1.DN_mm|diameter_mm|width_mm+height_mm").arg(b.id)});
            }
            sized.append(b.id);
        }
        adj[static_cast<size_t>(b.u)].push_back({b.v, i});
        adj[static_cast<size_t>(b.v)].push_back({b.u, i});
        branches.push_back(b);
    }

    // Spanning tree from the source
    const int nN = static_cast<int>(nodes.size()), nB = static_cast<int>(branches.size());
    std::vector<int> parentNode(nN, -1), parentEdge(nN, -1), depth(nN, -1), order;
    std::vector<bool> isTreeEdge(nB, false);
    depth[sourceIdx] = 0;
    order.push_back(sourceIdx);
    for (size_t head = 0; head < order.size(); ++head) {
        const int cur = order[head];
        for (const auto& [next, edge] : adj[static_cast<size_t>(cur)]) {
            if (depth[next] >= 0) continue;
            depth[next] = depth[cur] + 1;
            parentNode[next] = cur;
            parentEdge[next] = edge;
            isTreeEdge[edge] = true;
            order.push_back(next);
        }
    }
    for (int i = 0; i < nN; ++i) {
        if (depth[i] < 0) {
            return refuse(QStringLiteral("Disconnected hydraulic/duct network: node '%1' is unreachable from source '%2'.").arg(nodes[i].id, nodes[sourceIdx].id));
        }
    }
    std::vector<double> below(nN, 0.0);
    for (int k = nN - 1; k >= 1; --k) {
        const int v = order[static_cast<size_t>(k)], p = parentNode[v];
        NetBranch& b = branches[static_cast<size_t>(parentEdge[v])];
        below[v] += nodes[v].demandM3s;
        b.flowM3s = b.u == p ? below[v] : -below[v];
        below[p] += below[v];
    }

    // Independent loops: a branch outside the tree plus the tree path between its ends
    std::vector<std::vector<CycleEdge>> loops;
    for (int e = 0; e < nB; ++e) {
        if (isTreeEdge[e]) continue;
        std::vector<CycleEdge> cycle{{e, 1}};
        int a = branches[e].v, b = branches[e].u;
        while (a != b) {
            int& deeper = depth[a] >= depth[b] ? a : b;
            const int pe = parentEdge[deeper];
            const bool upward = branches[pe].u == deeper; // the branch points to the source
            cycle.push_back({pe, (&deeper == &a) == upward ? 1 : -1});
            deeper = parentNode[deeper];
        }
        loops.push_back(std::move(cycle));
    }

    // Sizes: the smallest one of the shared tables that keeps both limits
    std::vector<RectDuct> rects(kRectDucts.begin(), kRectDucts.end());
    std::stable_sort(rects.begin(), rects.end(), [](const RectDuct& a, const RectDuct& b) { return a.w * a.h < b.w * b.h; });
    std::vector<size_t> sizeIdx(static_cast<size_t>(nB), 0);
    const auto sizeCount = [&](const NetBranch& b) { return b.rectangular ? rects.size() : isAir ? kRoundDucts.size() : kSteelPipes.size(); };
    const auto setSize = [&](NetBranch& b, size_t k) {
        if (b.rectangular) {
            b.wMm = rects[k].w;
            b.hMm = rects[k].h;
        } else if (isAir) {
            b.dMm = kRoundDucts[k];
        } else {
            b.dn = kSteelPipes[k].dn;
            b.dMm = kSteelPipes[k].outerMm - 2.0 * kSteelPipes[k].wallMm;
        }
    };
    const auto withinLimits = [&](const NetBranch& b, double q) {
        const BranchFlow f = branchFlow(b, q, rho, nu);
        return f.velocity <= maxVel && f.unitLoss <= maxUnitLoss;
    };
    const auto grow = [&](int e, double q) {
        NetBranch& b = branches[static_cast<size_t>(e)];
        size_t& k = sizeIdx[static_cast<size_t>(e)];
        const size_t before = k;
        while (!withinLimits(b, q) && k + 1 < sizeCount(b)) setSize(b, ++k);
        return k != before;
    };
    for (int e = 0; e < nB; ++e) {
        if (branches[e].fixedSize) continue;
        setSize(branches[e], 0);
        grow(e, loops.empty() ? branches[e].flowM3s : std::max(std::fabs(branches[e].flowM3s), 0.05 * totalDemand));
    }

    // Hardy-Cross; auto-sized branches of the loops grow until the found flows keep the limits
    const auto signedDp = [&](const NetBranch& b) {
        const double dp = branchFlow(b, b.flowM3s, rho, nu).dp;
        return b.flowM3s >= 0.0 ? dp : -dp;
    };
    int iterations = 0;
    double residualPa = 0.0;
    bool converged = true;
    for (bool resized = !loops.empty(); resized;) {
        converged = false;
        for (int iter = 0; iter < 5000 && !converged; ++iter, ++iterations) {
            if (AiToolCancellation::isCancelled()) return cancelled();
            const double damping = iter < 500 ? 1.0 : 0.5;
            for (const std::vector<CycleEdge>& cycle : loops) {
                double sum = 0.0, slope = 0.0;
                for (const CycleEdge& ce : cycle) {
                    const NetBranch& b = branches[static_cast<size_t>(ce.edge)];
                    const double q = std::max(std::fabs(b.flowM3s), 1e-6 * totalDemand);
                    sum += ce.sign * signedDp(b);
                    slope += 2.0 * (branchFlow(b, q, rho, nu).dp - b.equipDpPa) / q;
                }
                for (const CycleEdge& ce : cycle) branches[static_cast<size_t>(ce.edge)].flowM3s -= damping * ce.sign * sum / slope;
            }
            residualPa = 0.0;
            for (const std::vector<CycleEdge>& cycle : loops) {
                double sum = 0.0;
                for (const CycleEdge& ce : cycle) sum += ce.sign * signedDp(branches[static_cast<size_t>(ce.edge)]);
                residualPa = std::isfinite(sum) ? std::max(residualPa, std::fabs(sum)) : 1e300;
            }
            converged = residualPa < 1e-3;
        }
        if (!converged) {
            return refuse(QStringLiteral("Flows of the loops did not converge (residual %1 Pa). Check the sizes and equipment_dp_pa of the loop branches.").arg(residualPa));
        }
        resized = false;
        for (int e = 0; e < nB; ++e) {
            if (!branches[e].fixedSize && grow(e, branches[e].flowM3s)) resized = true;
        }
    }

    // Pressure from the source to every node
    std::vector<double> nodeDp(nN, 0.0), nodeStatic(nN, 0.0);
    int governing = -1;
    for (int k = 1; k < nN; ++k) {
        const int v = order[static_cast<size_t>(k)], p = parentNode[v];
        const NetBranch& b = branches[static_cast<size_t>(parentEdge[v])];
        nodeStatic[v] = isAir ? 0.0 : rho * 9.80665 * (nodes[v].elevationM - nodes[sourceIdx].elevationM);
        nodeDp[v] = nodeDp[p] + (b.u == p ? signedDp(b) : -signedDp(b)) + nodeStatic[v] - nodeStatic[p];
    }
    for (int i = 0; i < nN; ++i) {
        if (nodes[i].demandM3s > 0.0 && (governing < 0 || nodeDp[i] > nodeDp[governing])) governing = i;
    }
    for (const double dp : nodeDp) {
        if (!std::isfinite(dp)) return refuse(QStringLiteral("The pressure losses are not finite: check the flows and sizes."));
    }
    const double headPa = std::max(0.0, nodeDp[governing]);
    const double reqPa = headPa * reserve;

    AiCalcResult r = makeOk(meta, profile);
    QJsonArray balancing;
    for (int i = 0; i < nN; ++i) {
        if (nodes[i].demandM3s <= 0.0) continue;
        const double excess = std::max(0.0, headPa - nodeDp[i]);
        double kv = 0.0, zeta = 0.0, orificeMm = 0.0;
        if (excess > 1.0) {
            const double area = branches[static_cast<size_t>(parentEdge[i])].areaM2(), v = nodes[i].demandM3s / area;
            kv = nodes[i].demandM3s * 3600.0 / std::sqrt(excess / 1e5 / (rho / 1000.0));
            zeta = excess / (0.5 * rho * v * v);
            orificeMm = std::sqrt(4.0 * area * orificeAreaRatio(zeta) / kPi) * 1000.0;
        }
        balancing.append(QJsonObject{
            {QStringLiteral("terminal"), nodes[i].id},
            {QStringLiteral("demand_ls"), roundDec(nodes[i].demandM3s * 1000.0, 3)},
            {QStringLiteral("path_dp_pa"), roundDec(nodeDp[i], 1)},
            {QStringLiteral("static_dp_pa"), roundDec(nodeStatic[i], 1)},
            {QStringLiteral("excess_dp_pa"), roundDec(excess, 1)},
            {QStringLiteral("is_governing"), i == governing},
            {QStringLiteral("required_kv_m3h_bar"), roundDec(kv, 3)},
            {QStringLiteral("required_zeta"), roundDec(zeta, 2)},
            {QStringLiteral("orifice_diameter_mm"), roundDec(orificeMm, 1)}
        });
    }

    QJsonArray branchesOut;
    double maxVelocity = 0.0;
    for (const NetBranch& b : branches) {
        const BranchFlow f = branchFlow(b, b.flowM3s, rho, nu);
        maxVelocity = std::max(maxVelocity, f.velocity);
        QJsonObject bo{
            {QStringLiteral("id"), b.id},
            {QStringLiteral("from"), nodes[b.u].id},
            {QStringLiteral("to"), nodes[b.v].id},
            {QStringLiteral("length_m"), roundDec(b.lengthM, 2)},
            {QStringLiteral("shape"), b.rectangular ? QStringLiteral("rectangular") : QStringLiteral("round")},
            {QStringLiteral("flow_ls"), roundDec(b.flowM3s * 1000.0, 3)},
            {QStringLiteral("flow_m3h"), roundDec(b.flowM3s * 3600.0, 3)},
            {QStringLiteral("velocity_ms"), roundDec(f.velocity, 3)},
            {QStringLiteral("lambda"), roundDec(f.lambda, 4)},
            {QStringLiteral("unit_loss_pa_m"), roundDec(f.unitLoss, 2)},
            {QStringLiteral("dp_pa"), roundDec(f.dp, 1)}
        };
        if (b.rectangular) {
            bo.insert(QStringLiteral("width_mm"), roundDec(b.wMm, 1));
            bo.insert(QStringLiteral("height_mm"), roundDec(b.hMm, 1));
        } else {
            bo.insert(QStringLiteral("diameter_mm"), roundDec(b.dMm, 1));
            if (b.dn > 0) bo.insert(QStringLiteral("DN_mm"), b.dn);
        }
        branchesOut.append(bo);
        if (f.velocity > maxVel) breach(r, QStringLiteral("Участок %1: скорость %2 м/с больше предела %3 м/с.").arg(b.id).arg(roundDec(f.velocity, 2)).arg(maxVel));
        if (f.unitLoss > maxUnitLoss) breach(r, QStringLiteral("Участок %1: удельные потери %2 Па/м больше предела %3 Па/м.").arg(b.id).arg(roundDec(f.unitLoss, 1)).arg(maxUnitLoss));
        if (std::fabs(b.flowM3s) < 1e-9 * totalDemand) r.warnings.append(QStringLiteral("Участок %1: расхода нет.").arg(b.id));
    }

    if (!sized.isEmpty()) {
        assumptions.append(QStringLiteral("Размеры участков %1 подобраны по пределам скорости и удельных потерь: %2.")
                               .arg(sized.join(QStringLiteral(", ")), isAir ? QStringLiteral("воздуховоды по ВСН 353-86") : QStringLiteral("стальные трубы ГОСТ 3262-75 и ГОСТ 10704-91")));
    }
    if (!roughAssumed.isEmpty()) {
        assumptions.append(QStringLiteral("Шероховатость участков %1 не задана, принято %2 мм.").arg(roughAssumed.join(QStringLiteral(", "))).arg(isAir ? 0.1 : 0.2));
    }
    if (hasElevation) {
        assumptions.append(isAir ? QStringLiteral("Разность отметок для воздуха не учтена (естественное давление не считается).")
                                 : QStringLiteral("В напор насоса включена геометрическая высота подъёма (открытая система). Для замкнутого контура задайте одинаковые отметки."));
    }
    QString notChecked = isAir ? QStringLiteral("Не проверяются: динамическое давление на выходе, шум, характеристика вентилятора, утечки.")
                               : QStringLiteral("Не проверяются: свободный напор у потребителей (задайте equipment_dp_pa), обратная линия, если её участков нет в схеме, кавитация, характеристика насоса.");
    if (!loops.empty()) notChecked += QStringLiteral(" Кольцо рассчитано без аварийного отключения участка.");

    const double hydraulicKw = totalDemand * reqPa / 1000.0;
    setOut(r, "Q_sum_ls", totalDemand * 1000.0, 3, "l/s");
    setOut(r, "Q_sum_m3h", totalDemand * 3600.0, 3, "m3/h");
    setOut(r, "H_req_pa", reqPa, 1, "Pa");
    setOut(r, "H_req_kpa", reqPa / 1000.0, 3, "kPa");
    setOut(r, "H_req_m", reqPa / (rho * 9.80665), 3, "m");
    setOut(r, "P_hydraulic_kw", hydraulicKw, 4, "kW");
    setOut(r, "P_shaft_kw", hydraulicKw / efficiency, 4, "kW");
    setOut(r, "max_velocity_ms", maxVelocity, 3, "m/s");
    r.details = QJsonObject{
        {QStringLiteral("medium"), medium},
        {QStringLiteral("fluid_temp_c"), tempC},
        {QStringLiteral("density_kg_m3"), roundDec(rho, 3)},
        {QStringLiteral("viscosity_mm2_s"), roundDec(nu * 1e6, 4)},
        {QStringLiteral("assumptions"), QJsonArray::fromStringList(assumptions)},
        {QStringLiteral("not_checked"), notChecked},
        {QStringLiteral("loop_count"), static_cast<int>(loops.size())},
        {QStringLiteral("hardy_cross_converged"), converged},
        {QStringLiteral("hardy_cross_iterations"), iterations},
        {QStringLiteral("max_loop_residual_pa"), roundDec(residualPa, 4)},
        {QStringLiteral("governing_terminal"), nodes[governing].id},
        {QStringLiteral("branches"), branchesOut},
        {QStringLiteral("balancing"), balancing},
        {QStringLiteral("operating_point"), QJsonObject{
            {QStringLiteral("machine"), isAir ? QStringLiteral("fan") : QStringLiteral("pump")},
            {QStringLiteral("Q_m3h"), roundDec(totalDemand * 3600.0, 2)},
            {QStringLiteral("H_pa"), roundDec(reqPa, 1)},
            {QStringLiteral("H_m"), roundDec(reqPa / (rho * 9.80665), 2)},
            {QStringLiteral("P_shaft_kw"), roundDec(hydraulicKw / efficiency, 3)},
            {QStringLiteral("efficiency"), efficiency}
        }}
    };
    return r;
}

// ============================================================================
// PART 4: ELECTRICAL DISTRIBUTION TREE SOLVER (electrical_distribution_tree)
// ============================================================================

namespace
{

struct ElecNode
{
    QString id, parentId, kind, name; // kind: source | panel | load
    int parentIdx = -1;
    std::vector<int> children;

    double pRatedKw = 0.0, cosPhi = 0.85, kd = 1.0, ks = 1.0;
    int phases = 3;
    int phase = -1;     // phase of a one-phase node
    int shift = 0;      // assumed turn of the phases against the parent panel
    bool pinned = false; // a phase is named in the node or below it
    double lengthM = 0.0, x0OhmKm = 0.08;
    bool isCu = true, fixedSection = false, fixedBreaker = false;
    double sMm2 = 0.0, inA = 0.0;
    QString mcbCurve = QStringLiteral("C");

    // Loads: the three-phase part and the one-phase part of every phase
    double p3 = 0.0, q3 = 0.0;
    std::array<double, 3> p1{}, q1{};
    double pKw = 0.0, qKvar = 0.0, sKva = 0.0, effCosPhi = 1.0;
    std::array<double, 3> phaseA{};
    double ibA = 0.0, izA = 0.0, branchDuPct = 0.0, cumDuPct = 0.0;

    // Source and line: phase conductor at 20 C for the greatest current, loop at 70 C for the least one
    double r1 = 0.0, x1 = 0.0, rLoop = 0.0, xLoop = 0.0;
    double ik3Ka = 0.0, ik1Ka = 0.0;
    bool coordOk = true, dropOk = true, tripOk = true, selectivityOk = true;
    double selectivityRatio = 0.0;

    double tripA() const { return 1.1 * inA * (mcbCurve == QLatin1String("B") ? 5.0 : mcbCurve == QLatin1String("D") ? 20.0 : 10.0); }
    QString cable() const { return QStringLiteral("%1 %2×%3").arg(isCu ? QStringLiteral("Cu") : QStringLiteral("Al")).arg(phases == 3 ? 5 : 3).arg(roundDec(sMm2, 1)); }
};

} // namespace

AiCalcResult AiSystemSolvers::solveElectricalDistributionTree(const QJsonObject& inputs,
                                                              const AiCalcProfile& profile,
                                                              const QMap<QString, QString>& inputSources)
{
    Q_UNUSED(inputSources);
    const AiCalcProcedureMeta meta = metaElectricalDistributionTree();
    const auto refuse = [&](const QString& text) { return makeFail(AiCalcStatus::OutOfDomain, meta, profile.id, text); };
    const auto contradiction = [&](const QString& text) { return makeFail(AiCalcStatus::ContradictoryInputs, meta, profile.id, text); };
    const auto incomplete = [&](const QString& text, const QString& field) { return makeFail(AiCalcStatus::IncompleteInputs, meta, profile.id, text, {field}); };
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
    QStringList assumptions;
    const auto src = [&](const char* key) { return srcObj.value(QLatin1String(key)).toDouble(); };
    const auto srcHas = [&](const char* key) { return srcObj.contains(QLatin1String(key)); };

    // Source: voltages and impedance, the same rules as short_circuit_phase_zero
    const double uLineV = srcHas("U_line_v") ? src("U_line_v") : srcHas("U_phase_v") ? src("U_phase_v") * std::sqrt(3.0) : profile.threePhaseVoltageV;
    const double uPhaseV = srcHas("U_phase_v") ? src("U_phase_v") : phaseVoltageFor(uLineV);
    if (uLineV <= 0.0 || uPhaseV <= 0.0) return refuse(QStringLiteral("Source voltages must be > 0."));
    if (std::fabs(uPhaseV * std::sqrt(3.0) - uLineV) > 0.05 * uLineV) {
        return contradiction(QStringLiteral("Contradictory U_phase_v (%1 V) and U_line_v (%2 V): a star network has U_line = 1.73 U_phase.").arg(uPhaseV).arg(uLineV));
    }
    if (!srcHas("U_line_v") && !srcHas("U_phase_v")) assumptions.append(QStringLiteral("Напряжение не задано, принято %1/%2 В.").arg(uLineV).arg(uPhaseV));
    double rSrc = src("r_sys_mohm") / 1000.0, xSrc = src("x_sys_mohm") / 1000.0;
    if (rSrc < 0.0 || xSrc < 0.0) return refuse(QStringLiteral("r_sys_mohm and x_sys_mohm must be >= 0."));
    const bool explicitSource = rSrc > 0.0 || xSrc > 0.0;
    const double trKva = src("transformer_kva");
    if (trKva < 0.0) return refuse(QStringLiteral("transformer_kva must be > 0."));
    if (trKva > 0.0) {
        const double uk = srcHas("uk_pct") ? src("uk_pct") : 4.5;
        if (uk <= 0.0 || uk > 20.0) return refuse(QStringLiteral("uk_pct must be in (0, 20]."));
        if (!srcHas("uk_pct")) assumptions.append(QStringLiteral("uk трансформатора не задано, принято 4,5 %."));
        QString connection = srcObj.value(QStringLiteral("transformer_connection")).toString().toLower();
        connection.remove(QLatin1Char('/')).remove(QLatin1Char('-')).remove(QLatin1Char(' '));
        connection.replace(QStringLiteral("δ"), QStringLiteral("d")).replace(QStringLiteral("д"), QStringLiteral("d")).replace(QStringLiteral("у"), QStringLiteral("y"));
        if (connection.startsWith(QStringLiteral("yy")) || connection.startsWith(QStringLiteral("ystar"))) {
            return refuse(QStringLiteral("A Y/Yn transformer has a zero-sequence impedance several times higher than uk gives, so I_k1 cannot be found from uk_pct. "
                                         "Omit transformer_kva and pass the impedance of the source as r_sys_mohm and x_sys_mohm."));
        }
        if (connection.isEmpty()) {
            assumptions.append(QStringLiteral("Схема трансформатора не задана, принята Δ/Yн. У Y/Yн ток однофазного КЗ в несколько раз меньше: задайте transformer_connection."));
        } else if (!connection.startsWith(QStringLiteral("dy")) && !connection.startsWith(QStringLiteral("yz"))) {
            return refuse(QStringLiteral("Unsupported transformer_connection '%1' (expected D/yn or Y/zn).").arg(srcObj.value(QStringLiteral("transformer_connection")).toString()));
        }
        const double z = uk / 100.0 * uLineV * uLineV / (trKva * 1000.0);
        rSrc += 0.30 * z;
        xSrc += z * std::sqrt(1.0 - 0.30 * 0.30);
        assumptions.append(explicitSource ? QStringLiteral("Сопротивление трансформатора (R = 0,3 Z) сложено с заданным сопротивлением сети r_sys_mohm + j x_sys_mohm.")
                                          : QStringLiteral("Для трансформатора принято R = 0,3 Z; сопротивление сети выше трансформатора не учтено."));
    }
    if (std::hypot(rSrc, xSrc) <= 1e-9) {
        return refuse(QStringLiteral("Short-circuit calculation requires non-zero source/transformer impedance (transformer_kva + uk_pct or r_sys_mohm/x_sys_mohm)."));
    }

    const double maxDropPct = inputs.value(QStringLiteral("max_voltage_drop_pct")).toDouble(profile.defaultMaxDropPct);
    const bool tempGiven = inputs.contains(QStringLiteral("temp_c"));
    const double tempC = inputs.value(QStringLiteral("temp_c")).toDouble(kHotConductorC);
    if (maxDropPct <= 0.0 || maxDropPct > 20.0 || tempC < -40.0 || tempC > 250.0) {
        return refuse(QStringLiteral("Require max_voltage_drop_pct in (0, 20] and temp_c in [-40, 250]."));
    }
    if (!inputs.contains(QStringLiteral("max_voltage_drop_pct"))) {
        assumptions.append(QStringLiteral("Предел потери напряжения не задан, принято %1 % от источника до потребителя.").arg(maxDropPct));
    }

    // Nodes
    std::vector<ElecNode> tree(1);
    QMap<QString, int> idToIdx;
    tree[0].id = srcObj.value(QStringLiteral("id")).toString(QStringLiteral("TP1")).trimmed();
    tree[0].kind = QStringLiteral("source");
    tree[0].name = srcObj.value(QStringLiteral("name")).toString(tree[0].id);
    tree[0].r1 = tree[0].rLoop = rSrc;
    tree[0].x1 = tree[0].xLoop = xSrc;
    idToIdx.insert(tree[0].id, 0);
    QSet<QString> parents;
    for (const QJsonValue& v : nodesArr) parents.insert(v.toObject().value(QStringLiteral("parent")).toString(tree[0].id).trimmed());

    QStringList noCos, noPhases, unused;
    for (int i = 0; i < nodesArr.size(); ++i) {
        const QJsonObject no = nodesArr.at(i).toObject(), feeder = no.value(QStringLiteral("feeder")).toObject();
        ElecNode en;
        en.id = no.value(QStringLiteral("id")).toString(QStringLiteral("E%1").arg(i + 1)).trimmed();
        if (idToIdx.contains(en.id)) return contradiction(QStringLiteral("Duplicate electrical node id '%1'.").arg(en.id));
        QJsonObject line = no; // the line may be described in the node or in its 'feeder'
        for (auto it = feeder.constBegin(); it != feeder.constEnd(); ++it) {
            if (no.contains(it.key()) && no.value(it.key()) != it.value()) {
                return contradiction(QStringLiteral("Node '%1': '%2' differs from the same field of its feeder.").arg(en.id, it.key()));
            }
            line.insert(it.key(), it.value());
        }
        const auto has = [&](const char* key) { return line.contains(QLatin1String(key)); };
        const auto num = [&](const char* key, double fallback) { return line.value(QLatin1String(key)).toDouble(fallback); };

        const bool feeds = parents.contains(en.id);
        en.parentId = no.value(QStringLiteral("parent")).toString(tree[0].id).trimmed();
        en.name = no.value(QStringLiteral("name")).toString(en.id);
        en.kind = no.value(QStringLiteral("kind")).toString(feeds ? QStringLiteral("panel") : QStringLiteral("load")).trimmed().toLower();
        if (en.kind == QStringLiteral("щит")) en.kind = QStringLiteral("panel");
        if (en.kind == QStringLiteral("потребитель") || en.kind == QLatin1String("consumer")) en.kind = QStringLiteral("load");
        const bool isLoad = en.kind == QLatin1String("load");
        if (!isLoad && en.kind != QLatin1String("panel")) return refuse(QStringLiteral("Node '%1' has an unknown kind '%2' (expected panel or load).").arg(en.id, en.kind));
        if (isLoad && feeds) return refuse(QStringLiteral("Load '%1' cannot feed other nodes: describe it as a panel.").arg(en.id));

        en.pRatedKw = num("P_kw", 0.0);
        en.cosPhi = num("cos_phi", profile.defaultCosPhi);
        en.kd = num("kd", 1.0);
        en.ks = num("ks", 1.0);
        en.phases = static_cast<int>(num("phases", 3.0));
        if (feeds && has("P_kw")) {
            return contradiction(QStringLiteral("Panel '%1' has both consumers and its own P_kw: add the own load as a separate node.").arg(en.id));
        }
        if (!feeds && en.pRatedKw <= 0.0) {
            const QString text = QStringLiteral("%1 node '%2' requires P_kw > 0.").arg(isLoad ? QStringLiteral("Load") : QStringLiteral("Panel"), en.id);
            return has("P_kw") ? refuse(text) : incomplete(text, QStringLiteral("%1.P_kw").arg(en.id));
        }
        if (en.cosPhi <= 0.0 || en.cosPhi > 1.0 || en.kd <= 0.0 || en.kd > 1.0 || en.ks <= 0.0 || en.ks > 1.0) {
            return refuse(QStringLiteral("Node '%1' has out-of-domain cos_phi/kd/ks.").arg(en.id));
        }
        if (!feeds && !has("cos_phi")) noCos.append(en.id);
        if (!has("phases")) noPhases.append(en.id);
        for (const char* key : {"cos_phi", "kd"}) {
            if (feeds && has(key)) unused.append(QStringLiteral("%1.%2").arg(en.id, QLatin1String(key)));
        }
        if (!feeds && has("ks")) unused.append(en.id + QStringLiteral(".ks"));
        if (has("phase")) {
            en.phase = phaseIndex(line.value(QStringLiteral("phase")).toString());
            if (en.phase < 0) return refuse(QStringLiteral("Node '%1': phase must be A, B or C (L1, L2, L3).").arg(en.id));
            if (en.phases == 3) return contradiction(QStringLiteral("Node '%1' is three-phase, but one phase is named.").arg(en.id));
            en.pinned = true;
        }

        if (!has("length_m")) return incomplete(QStringLiteral("Node '%1' requires length_m of its supply line.").arg(en.id), QStringLiteral("%1.length_m").arg(en.id));
        en.lengthM = num("length_m", 0.0);
        en.x0OhmKm = num("X0_ohm_per_km", 0.08);
        en.sMm2 = num("S_mm2", 0.0);
        if (en.lengthM < 0.0 || en.x0OhmKm < 0.0 || (has("S_mm2") && en.sMm2 <= 0.0)) {
            return refuse(QStringLiteral("Node '%1' requires length_m >= 0, X0_ohm_per_km >= 0 and S_mm2 > 0.").arg(en.id));
        }
        en.fixedSection = has("S_mm2") && !line.value(QStringLiteral("auto_size")).toBool(false);
        if (!has("S_mm2") && !line.value(QStringLiteral("auto_size")).toBool(true)) {
            return incomplete(QStringLiteral("Node '%1' requires S_mm2 when auto_size is false.").arg(en.id), QStringLiteral("%1.S_mm2").arg(en.id));
        }
        en.isCu = line.value(QStringLiteral("material")).toString(QStringLiteral("cu")) == QLatin1String("cu");
        en.mcbCurve = line.value(QStringLiteral("mcb_curve")).toString(QStringLiteral("C"));
        en.fixedBreaker = has("mcb_a");
        en.inA = num("mcb_a", 0.0);
        idToIdx.insert(en.id, static_cast<int>(tree.size()));
        tree.push_back(en);
    }

    // Links, order from the source, cycles
    for (size_t i = 1; i < tree.size(); ++i) {
        if (!idToIdx.contains(tree[i].parentId)) return refuse(QStringLiteral("Node '%1' references unknown parent '%2'.").arg(tree[i].id, tree[i].parentId));
        tree[i].parentIdx = idToIdx.value(tree[i].parentId);
        ElecNode& par = tree[static_cast<size_t>(tree[i].parentIdx)];
        if (par.phases == 1 && tree[i].phases == 3) return contradiction(QStringLiteral("Three-phase node '%1' is fed by one-phase panel '%2'.").arg(tree[i].id, par.id));
        par.children.push_back(static_cast<int>(i));
    }
    std::vector<size_t> order{0};
    for (size_t h = 0; h < order.size(); ++h) {
        for (int ch : tree[order[h]].children) order.push_back(static_cast<size_t>(ch));
    }
    if (order.size() != tree.size()) return contradiction(QStringLiteral("Electrical distribution tree has a cycle: some nodes are not connected to the source."));

    // 1. Loads and breakers, from the consumers to the source
    bool phasesAssumed = false;
    const double threePhaseKva = std::sqrt(3.0) * uLineV / 1000.0;
    for (size_t k = order.size(); k-- > 0;) {
        ElecNode& en = tree[order[k]];
        if (en.children.empty()) {
            en.pKw = en.pRatedKw * en.kd;
            en.qKvar = en.pKw * std::sqrt(1.0 - en.cosPhi * en.cosPhi) / en.cosPhi;
            if (en.phases == 3) {
                en.p3 = en.pKw;
                en.q3 = en.qKvar;
            } else {
                en.p1[0] = en.pKw;
                en.q1[0] = en.qKvar;
            }
        } else {
            std::vector<int> movable;
            const auto put = [&](const ElecNode& ch, int shift) {
                for (size_t j = 0; j < 3; ++j) {
                    en.p1[(j + static_cast<size_t>(shift)) % 3] += ch.p1[j];
                    en.q1[(j + static_cast<size_t>(shift)) % 3] += ch.q1[j];
                }
            };
            for (int c : en.children) {
                ElecNode& ch = tree[static_cast<size_t>(c)];
                en.p3 += ch.p3;
                en.q3 += ch.q3;
                if (en.phases == 1) {
                    if (ch.phase >= 0 && en.phase >= 0 && ch.phase != en.phase) {
                        return contradiction(QStringLiteral("One-phase panel '%1' feeds nodes of different phases.").arg(en.id));
                    }
                    if (ch.phase >= 0) en.phase = ch.phase;
                    put(ch, 0);
                } else if (ch.phases == 1 && ch.phase >= 0) {
                    put(ch, ch.shift = ch.phase);
                } else if (ch.phases == 3 && ch.pinned) {
                    put(ch, 0);
                } else {
                    movable.push_back(c);
                }
                en.pinned = en.pinned || ch.pinned;
            }
            // Consumers without a named phase: the largest first, each to the least loaded phase.
            // A whole panel without named phases is turned the same way, by the smallest sum of squares.
            const auto oneKva = [&](int c) {
                const ElecNode& ch = tree[static_cast<size_t>(c)];
                return std::hypot(ch.p1[0] + ch.p1[1] + ch.p1[2], ch.q1[0] + ch.q1[1] + ch.q1[2]);
            };
            std::stable_sort(movable.begin(), movable.end(), [&](int a, int b) { return oneKva(a) > oneKva(b); });
            for (int c : movable) {
                ElecNode& ch = tree[static_cast<size_t>(c)];
                if (oneKva(c) <= 0.0) continue;
                phasesAssumed = true;
                double best = 0.0;
                for (int shift = 0; shift < 3; ++shift) {
                    double cost = 0.0;
                    for (size_t j = 0; j < 3; ++j) {
                        const size_t t = (j + static_cast<size_t>(shift)) % 3;
                        if (ch.phases == 3) cost += std::pow(en.p1[t] + ch.p1[j], 2) + std::pow(en.q1[t] + ch.q1[j], 2);
                        else if (j == 0) cost = std::hypot(en.p1[t], en.q1[t]);
                    }
                    if (shift == 0 || cost < best - 1e-12) {
                        best = cost;
                        ch.shift = shift;
                    }
                }
                put(ch, ch.shift);
            }
            en.p3 *= en.ks;
            en.q3 *= en.ks;
            for (size_t j = 0; j < 3; ++j) {
                en.p1[j] *= en.ks;
                en.q1[j] *= en.ks;
            }
            en.pKw = en.p3 + en.p1[0] + en.p1[1] + en.p1[2];
            en.qKvar = en.q3 + en.q1[0] + en.q1[1] + en.q1[2];
        }
        en.sKva = std::hypot(en.pKw, en.qKvar);
        en.effCosPhi = en.pKw / en.sKva;
        for (size_t j = 0; j < 3; ++j) {
            en.phaseA[j] = std::hypot(en.p3 / threePhaseKva + en.p1[j] * 1000.0 / uPhaseV, en.q3 / threePhaseKva + en.q1[j] * 1000.0 / uPhaseV);
        }
        en.ibA = *std::max_element(en.phaseA.begin(), en.phaseA.end());
        if (order[k] == 0 || en.fixedBreaker) continue;
        en.inA = pickBreakerRating(en.ibA);
        double childIn = 0.0;
        for (int c : en.children) childIn = std::max(childIn, tree[static_cast<size_t>(c)].inA);
        const double selective = pickBreakerRating(std::max(en.ibA, 1.6 * childIn / 1.1)); // one step above the breakers it feeds
        if (selective > 0.0 && (!en.fixedSection || selective <= ampacityOf(en.sMm2, en.isCu))) en.inA = selective;
        if (en.inA <= 0.0) {
            return refuse(QStringLiteral("Node '%1': no standard breaker rating up to 6300 A covers the design current %2 A with a 10% margin. Split the load.").arg(en.id).arg(roundDec(en.ibA, 0)));
        }
    }
    // Phases below a turned panel follow it
    for (size_t k = 1; k < order.size(); ++k) {
        ElecNode& en = tree[order[k]];
        const ElecNode& par = tree[static_cast<size_t>(en.parentIdx)];
        if (par.phases == 1) en.phase = par.phase;
        else en.shift = (en.shift + (par.phases == 3 ? par.shift : 0)) % 3;
        if (par.phases == 3 && en.phases == 1) en.phase = en.shift;
        if (en.phases == 3 && en.shift != 0) {
            const std::array<double, 3> own = en.phaseA;
            for (size_t j = 0; j < 3; ++j) en.phaseA[(j + static_cast<size_t>(en.shift)) % 3] = own[j];
        }
    }

    // 2. Cables, voltage drop, short circuit, selectivity, from the source to the consumers
    AiCalcResult r = makeOk(meta, profile);
    const auto setCurrents = [&](ElecNode& en) {
        en.ik3Ka = 1.05 * uLineV / (std::sqrt(3.0) * std::hypot(en.r1, en.x1)) / 1000.0;
        en.ik1Ka = 0.95 * uPhaseV / std::hypot(en.rLoop, en.xLoop) / 1000.0;
    };
    setCurrents(tree[0]);
    double maxCumDuPct = 0.0;
    bool allCoordinated = true, allSelective = true;
    for (size_t k = 1; k < order.size(); ++k) {
        if (AiToolCancellation::isCancelled()) {
            return makeFail(AiCalcStatus::Cancelled, meta, profile.id, QStringLiteral("Calculation cancelled."));
        }
        ElecNode& en = tree[order[k]];
        const ElecNode& par = tree[static_cast<size_t>(en.parentIdx)];
        const double rho20 = conductorRho(profile, en.isCu), alpha = en.isCu ? kAlphaCu : kAlphaAl;
        const double sinPhi = std::sqrt(std::max(0.0, 1.0 - en.effCosPhi * en.effCosPhi));
        // Drop of a phase = its own conductor plus the neutral, whose current is the vector sum of the phases
        const double lineCurrent = en.phases == 1 ? 2.0 * en.ibA : 2.5 * en.ibA - 0.5 * (en.phaseA[0] + en.phaseA[1] + en.phaseA[2]);
        const double referenceV = en.phases == 1 ? uPhaseV : uLineV / std::sqrt(3.0);
        const auto evaluate = [&](double sMm2) {
            const auto rAt = [&](double t) { return rhoAt(rho20, alpha, t) * en.lengthM / sMm2; };
            const double x = en.x0OhmKm / 1000.0 * en.lengthM;
            en.sMm2 = sMm2;
            en.izA = ampacityOf(sMm2, en.isCu);
            en.branchDuPct = lineCurrent * (rAt(tempC) * en.effCosPhi + x * sinPhi) / referenceV * 100.0;
            en.cumDuPct = par.cumDuPct + en.branchDuPct;
            en.r1 = par.r1 + rAt(tempGiven ? tempC : 20.0);
            en.x1 = par.x1 + x;
            en.rLoop = par.rLoop + 2.0 * rAt(tempGiven ? tempC : kHotConductorC);
            en.xLoop = par.xLoop + 2.0 * x;
            setCurrents(en);
            en.coordOk = en.ibA <= en.inA + 1e-6 && en.inA <= en.izA + 1e-6;
            en.dropOk = en.cumDuPct <= maxDropPct + 1e-6;
            en.tripOk = en.ik1Ka * 1000.0 >= en.tripA();
        };
        if (en.fixedSection) {
            evaluate(en.sMm2);
        } else {
            const double least = std::max(sectionForAmpacity(std::max(en.ibA, en.inA), en.isCu), en.kind == QLatin1String("panel") ? 4.0 : 1.5);
            const bool enough = sectionForAmpacity(std::max(en.ibA, en.inA), en.isCu) > 0.0;
            for (const AmpacityRow& row : kAmpacity) {
                if (enough && row.sMm2 < std::max(least, en.sMm2) - 1e-9) continue;
                evaluate(row.sMm2);
                if (enough && en.dropOk && en.tripOk) break;
            }
        }

        const bool behindBreaker = par.kind != QLatin1String("source");
        en.selectivityRatio = behindBreaker ? par.inA / en.inA : 0.0;
        en.selectivityOk = !behindBreaker || en.selectivityRatio >= 1.6 - 1e-6;
        maxCumDuPct = std::max(maxCumDuPct, en.cumDuPct);
        allCoordinated = allCoordinated && en.coordOk;
        allSelective = allSelective && en.selectivityOk;

        if (en.ibA > en.inA + 1e-6) {
            breach(r, QStringLiteral("%1: номинал автомата %2 А меньше расчётного тока %3 А.").arg(en.id).arg(en.inA).arg(roundDec(en.ibA, 1)));
        }
        if (en.inA > en.izA + 1e-6) {
            breach(r, QStringLiteral("%1: автомат %2 А не защищает кабель %3 мм², длительно допустимый ток %4.%5").arg(en.id).arg(en.inA).arg(en.sMm2)
                          .arg(en.izA > 0.0 ? QStringLiteral("%1 А").arg(en.izA) : QStringLiteral("не указан в таблице"),
                               sectionForAmpacity(en.inA, en.isCu) > 0.0 ? QString() : QStringLiteral(" Одного кабеля до 185 мм² недостаточно: нужны параллельные кабели или шинопровод.")));
        }
        if (!en.dropOk) breach(r, QStringLiteral("%1: потеря напряжения от источника %2 % больше предела %3 %.").arg(en.id).arg(roundDec(en.cumDuPct, 2)).arg(maxDropPct));
        if (!en.tripOk) {
            breach(r, QStringLiteral("%1: ток однофазного КЗ %2 А меньше %3 А, мгновенное отключение автоматом %4%5 не обеспечено.")
                          .arg(en.id).arg(roundDec(en.ik1Ka * 1000.0, 0)).arg(roundDec(en.tripA(), 0)).arg(en.mcbCurve).arg(en.inA));
        }
        if (!en.selectivityOk) {
            breach(r, QStringLiteral("%1: номинал автомата %2 А и вышестоящего %3 А отличаются меньше чем в 1,6 раза, селективность не подтверждена.").arg(en.id).arg(en.inA).arg(par.inA));
        }
    }
    if (trKva > 0.0 && tree[0].sKva > trKva) {
        breach(r, QStringLiteral("Расчётная нагрузка %1 кВА больше мощности трансформатора %2 кВА.").arg(roundDec(tree[0].sKva, 1)).arg(trKva));
    }
    if (!unused.isEmpty()) r.warnings.append(QStringLiteral("Не используются: %1 (щит с потребителями считается по ks, потребитель по kd).").arg(unused.join(QStringLiteral(", "))));

    const auto listed = [&](const QStringList& ids, const QString& text) {
        if (!ids.isEmpty()) assumptions.append(QStringLiteral("%1: %2").arg(ids.join(QStringLiteral(", ")), text));
    };
    listed(noCos, QStringLiteral("cos φ не задан, принято %1.").arg(profile.defaultCosPhi));
    listed(noPhases, QStringLiteral("число фаз не задано, принято 3."));
    if (phasesAssumed) assumptions.append(QStringLiteral("Однофазные потребители без указанной фазы распределены по фазам равномерно; ток щита взят по самой нагруженной фазе."));
    assumptions.append(QStringLiteral("Длительно допустимый ток: %1. Поправочные коэффициенты прокладки не применены.").arg(ampacitySource()));
    assumptions.append(QStringLiteral("Автомат выбран с запасом 10 % к току; без указанной характеристики принята C. Нулевой и защитный проводники того же сечения, что фазный."));
    assumptions.append(tempGiven ? QStringLiteral("Сопротивление жил при %1 °C.").arg(tempC)
                                 : QStringLiteral("Сопротивление жил: потеря напряжения и ток однофазного КЗ при 70 °C, ток трёхфазного КЗ при 20 °C."));

    // Result rows and the schematic for build_dwg_drawing
    static const std::array<QString, 3> kPhaseNames = {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")};
    QSet<QString> usedIds;
    const auto drawingId = [&](const QString& wanted) { // connections are written as node.port
        QString id = wanted;
        id.replace(QLatin1Char('.'), QLatin1Char('_'));
        while (usedIds.contains(id)) id += QLatin1Char('_');
        usedIds.insert(id);
        return id;
    };
    std::vector<QString> symbolId(tree.size());
    std::vector<int> level(tree.size(), 0);
    QJsonArray nodesOut, sgNodes, sgConns, sgRows;
    symbolId[0] = drawingId(tree[0].id);
    QJsonObject sourceSymbol{
        {QStringLiteral("id"), symbolId[0]},
        {QStringLiteral("symbol"), QStringLiteral("transformer")},
        {QStringLiteral("tag"), tree[0].id},
        {QStringLiteral("label"), tree[0].name == tree[0].id ? QString() : tree[0].name},
        {QStringLiteral("level"), 0}
    };
    if (trKva > 0.0) sourceSymbol.insert(QStringLiteral("rating"), QStringLiteral("%1 кВА").arg(roundDec(trKva, 1)));
    sgNodes.append(sourceSymbol);

    for (size_t k = 0; k < order.size(); ++k) {
        const size_t i = order[k];
        const ElecNode& en = tree[i];
        const bool isSource = i == 0;
        QJsonObject row{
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
            {QStringLiteral("In_a"), roundDec(en.inA, 1)},
            {QStringLiteral("mcb_curve"), isSource ? QString() : en.mcbCurve},
            {QStringLiteral("S_mm2"), roundDec(en.sMm2, 1)},
            {QStringLiteral("Iz_a"), roundDec(en.izA, 1)},
            {QStringLiteral("cable"), isSource ? QString() : en.cable()},
            {QStringLiteral("branch_dU_pct"), roundDec(en.branchDuPct, 2)},
            {QStringLiteral("cumulative_dU_pct"), roundDec(en.cumDuPct, 2)},
            {QStringLiteral("Ik3_ka"), roundDec(en.ik3Ka, 3)},
            {QStringLiteral("Ik1_ka"), roundDec(en.ik1Ka, 3)},
            {QStringLiteral("coordination_ok"), en.coordOk},
            {QStringLiteral("voltage_drop_ok"), en.dropOk},
            {QStringLiteral("short_circuit_trip_ok"), en.tripOk},
            {QStringLiteral("selectivity_ok"), en.selectivityOk},
            {QStringLiteral("selectivity_ratio"), roundDec(en.selectivityRatio, 2)}
        };
        if (en.phases == 3) {
            row.insert(QStringLiteral("phase_currents_a"), QJsonArray{roundDec(en.phaseA[0], 2), roundDec(en.phaseA[1], 2), roundDec(en.phaseA[2], 2)});
        } else if (en.phase >= 0) {
            row.insert(QStringLiteral("phase"), kPhaseNames[static_cast<size_t>(en.phase)]);
        }
        nodesOut.append(row);
        if (isSource) continue;

        const size_t parent = static_cast<size_t>(en.parentIdx);
        level[i] = level[parent] + 2;
        const bool isPanel = en.kind == QLatin1String("panel");
        // The tag already shows the id: a name is added only when there is one.
        const QString ownName = en.name == en.id ? QString() : en.name + QLatin1Char(' ');
        const QString breakerId = drawingId(QStringLiteral("QF_%1").arg(en.id));
        symbolId[i] = drawingId(isPanel ? QStringLiteral("BUS_%1").arg(en.id) : en.id);
        const QString breaker = QStringLiteral("%1%2А").arg(en.mcbCurve).arg(en.inA);
        sgNodes.append(QJsonObject{
            {QStringLiteral("id"), breakerId},
            {QStringLiteral("symbol"), QStringLiteral("breaker_qf")},
            {QStringLiteral("tag"), QStringLiteral("QF%1").arg(k)},
            {QStringLiteral("label"), breaker},
            {QStringLiteral("level"), level[i] - 1}
        });
        const std::vector<int>& siblings = tree[parent].children;
        const auto tap = std::find(siblings.begin(), siblings.end(), static_cast<int>(i)) - siblings.begin() + 1;
        sgConns.append(QJsonObject{
            {QStringLiteral("from"), QStringLiteral("%1.%2").arg(symbolId[parent], parent == 0 ? QStringLiteral("out") : QStringLiteral("tap_%1").arg(tap))},
            {QStringLiteral("to"), breakerId + QStringLiteral(".in")},
            {QStringLiteral("label"), QString()}
        });
        if (isPanel) {
            sgNodes.append(QJsonObject{
                {QStringLiteral("id"), symbolId[i]},
                {QStringLiteral("symbol"), QStringLiteral("busbar")},
                {QStringLiteral("tag"), en.id},
                {QStringLiteral("label"), QStringLiteral("%1(P=%2кВт, Iк3=%3кА)").arg(ownName).arg(roundDec(en.pKw, 1)).arg(roundDec(en.ik3Ka, 2))},
                {QStringLiteral("taps"), std::max(1, static_cast<int>(en.children.size()))},
                {QStringLiteral("level"), level[i]}
            });
        } else {
            bool isMotor = false;
            for (const QString& word : {QStringLiteral("Насос"), QStringLiteral("Вентил"), QStringLiteral("Двигат"), QStringLiteral("Motor")}) {
                isMotor = isMotor || en.name.contains(word, Qt::CaseInsensitive);
            }
            sgNodes.append(QJsonObject{
                {QStringLiteral("id"), symbolId[i]},
                {QStringLiteral("symbol"), isMotor ? QStringLiteral("motor") : QStringLiteral("load")},
                {QStringLiteral("tag"), en.id},
                {QStringLiteral("label"), QStringLiteral("%1(%2кВт, %3А)").arg(ownName).arg(roundDec(en.pKw, 1)).arg(roundDec(en.ibA, 1))},
                {QStringLiteral("level"), level[i]}
            });
        }
        sgConns.append(QJsonObject{
            {QStringLiteral("from"), breakerId + QStringLiteral(".out")},
            {QStringLiteral("to"), symbolId[i] + QStringLiteral(".in")},
            {QStringLiteral("label"), QStringLiteral("%1 L=%2м ΣΔU=%3%").arg(en.cable()).arg(roundDec(en.lengthM, 1)).arg(roundDec(en.cumDuPct, 2))}
        });
        sgRows.append(QJsonArray{
            QString::number(k),
            QStringLiteral("QF%1 / %2").arg(k).arg(en.id),
            en.name,
            QStringLiteral("%1, %2").arg(breaker, en.cable()),
            QStringLiteral("%1 кВт / %2 А").arg(roundDec(en.pKw, 1)).arg(roundDec(en.ibA, 1))
        });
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
            {QStringLiteral("rows"), sgRows}
        }}
    };

    const ElecNode& root = tree[0];
    setOut(r, "total_P_kw", root.pKw, 2, "kW");
    setOut(r, "total_Q_kvar", root.qKvar, 2, "kvar");
    setOut(r, "total_S_kva", root.sKva, 2, "kVA");
    setOut(r, "total_I_a", root.ibA, 2, "A");
    setOut(r, "total_cos_phi", root.effCosPhi, 3, "1");
    setOut(r, "source_Ik3_ka", root.ik3Ka, 3, "kA");
    setOut(r, "max_cumulative_dU_pct", maxCumDuPct, 2, "%");
    r.details = QJsonObject{
        {QStringLiteral("assumptions"), QJsonArray::fromStringList(assumptions)},
        {QStringLiteral("not_checked"), QStringLiteral("Не проверяются: отключающая способность автоматов (сравните её с Ik3), термическая стойкость кабелей, селективность по "
                                                       "время-токовым характеристикам (сравнены только номиналы, отношение не меньше 1,6), пусковые токи, УЗО.")},
        {QStringLiteral("all_coordinated"), allCoordinated},
        {QStringLiteral("all_selective"), allSelective},
        {QStringLiteral("max_voltage_drop_pct_limit"), maxDropPct},
        {QStringLiteral("nodes"), nodesOut},
        {QStringLiteral("schematic_graph"), schematicGraph}
    };
    return r;
}
