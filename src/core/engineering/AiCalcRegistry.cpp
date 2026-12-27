#include "engineering/AiCalcRegistry.h"

#include "engineering/AiCalcInputReader.h"
#include "engineering/AiSystemSolvers.h"

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <numeric>
#include <tuple>
#include <vector>

namespace
{

constexpr double kPi = 3.14159265358979323846;

QString preliminaryStructuralDisclaimer()
{
    return QStringLiteral("предварительный подбор; требует проверки конструктором/МКЭ");
}

double roundDecimals(double value, int decimals)
{
    return AiCalcInput::roundKeepingSignificance(value, decimals);
}

// Inputs are normalised before a procedure runs, so a missing key means that the caller did not pass the value.
bool tryReadNumber(const QJsonObject& obj, const char* name, double* outVal)
{
    const QJsonValue v = obj.value(QLatin1String(name));
    if (!v.isDouble()) {
        return false;
    }
    *outVal = v.toDouble();
    return true;
}

QString readText(const QJsonObject& obj, const char* name, const QString& fallback = QString())
{
    return obj.value(QLatin1String(name)).toString(fallback).trimmed().toLower();
}

struct UsedInput
{
    const char* name;
    double value;
    const char* unit;
    const char* sourceWhenAbsent = "assumption"; // assumption | profile_default | derived
};

QList<AiCalcInputValue> describeInputs(const QJsonObject& inputs,
                                       const QMap<QString, QString>& sources,
                                       std::initializer_list<UsedInput> used)
{
    QList<AiCalcInputValue> out;
    for (const UsedInput& u : used) {
        const QString name = QString::fromLatin1(u.name);
        const bool provided = inputs.contains(name);
        out.append(AiCalcInputValue{name, u.value, QString::fromLatin1(u.unit),
                                    provided ? sources.value(name, QStringLiteral("manual")) : QString::fromLatin1(u.sourceWhenAbsent),
                                    provided});
    }
    return out;
}

AiCalcResult okResult(const AiCalcProcedureMeta& meta, const AiCalcProfile& profile, bool profileMatters)
{
    AiCalcResult r;
    r.ok = true;
    r.status = AiCalcStatus::Ok;
    r.procedureId = meta.id;
    r.procedureVersion = meta.version;
    r.calcProfileId = profile.id;
    r.methodologySource = profileMatters
        ? QStringLiteral("%1 (%2)").arg(meta.methodologySource, profile.standardRef)
        : meta.methodologySource;
    r.roundingRule = meta.roundingRule;
    return r;
}

void setOutput(AiCalcResult& r, const char* name, double value, const char* unit)
{
    r.outputs.insert(QString::fromLatin1(name), value);
    r.outputUnits.insert(QString::fromLatin1(name), QString::fromLatin1(unit));
}

// A breached limit is a warning for the reader and a failed check for automatic verification.
void addLimitViolation(AiCalcResult& r, const QString& text)
{
    r.warnings.append(text);
    r.limitViolations.append(text);
}

// Nominal phase voltage of a star network (IEC 60038, GOST 29322-2014, ANSI C84.1).
double phaseVoltageFor(double lineV)
{
    static constexpr std::array<std::array<double, 2>, 7> kNominal = {{
        {{208.0, 120.0}}, {{380.0, 220.0}}, {{400.0, 230.0}}, {{415.0, 240.0}}, {{480.0, 277.0}}, {{660.0, 380.0}}, {{690.0, 400.0}}
    }};
    for (const std::array<double, 2>& pair : kNominal) {
        if (std::fabs(lineV - pair[0]) < 0.5) {
            return pair[1];
        }
    }
    return lineV / std::sqrt(3.0);
}

// Insulation temperature limit of PVC cables: the resistance a loaded or short-circuited line really has.
constexpr double kHotConductorC = 70.0;
constexpr double kAlphaCu = 0.00393;
constexpr double kAlphaAl = 0.00403;

double conductorRho(const AiCalcProfile& profile, bool isCu)
{
    return isCu ? profile.rhoCuOhmMm2PerM : profile.rhoAlOhmMm2PerM;
}

double rhoAt(double rho20, double alphaPerK, double tempC)
{
    return rho20 * (1.0 + alphaPerK * (tempC - 20.0));
}

// Rated currents: IEC 60898-1 up to 125 A, IEC 60947-2 preferred ratings above.
// The design current gets a 10 % margin. Returns 0 when no rating is large enough.
int pickBreakerRating(double designA)
{
    static constexpr std::array<int, 30> kRatings = {
        6, 10, 13, 16, 20, 25, 32, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400,
        500, 630, 800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6300
    };
    for (int rating : kRatings) {
        if (rating >= designA * 1.1) {
            return rating;
        }
    }
    return 0;
}

// PUE, continuous current of one three-core wire or cable, conductor 65 C, air 25 C, no correction factors:
// 1.5..120 mm2 in a conduit (tables 1.3.4 copper, 1.3.5 aluminium), 150..185 mm2 in air (tables 1.3.6, 1.3.7).
struct AmpacityRow { double sMm2; double cuA; double alA; };
constexpr std::array<AmpacityRow, 14> kAmpacity = {{
    {1.5, 15.0, 0.0}, {2.5, 21.0, 16.0}, {4.0, 27.0, 21.0}, {6.0, 34.0, 26.0}, {10.0, 50.0, 38.0},
    {16.0, 70.0, 55.0}, {25.0, 85.0, 65.0}, {35.0, 100.0, 75.0}, {50.0, 135.0, 105.0}, {70.0, 175.0, 135.0},
    {95.0, 215.0, 165.0}, {120.0, 250.0, 190.0}, {150.0, 305.0, 235.0}, {185.0, 350.0, 270.0}
}};

QString ampacitySource()
{
    return QStringLiteral("ПУЭ, один трёхжильный кабель: 1,5–120 мм² в трубе (табл. 1.3.4 Cu, 1.3.5 Al), 150–185 мм² в воздухе (табл. 1.3.6, 1.3.7); жила 65 °C, воздух 25 °C, без поправочных коэффициентов");
}

// Current of the largest tabulated section that does not exceed sMm2; 0 when the table has no such section.
double ampacityOf(double sMm2, bool isCu)
{
    double limit = 0.0;
    for (const AmpacityRow& row : kAmpacity) {
        if (sMm2 >= row.sMm2 - 1e-6) {
            limit = isCu ? row.cuA : row.alA;
        }
    }
    return limit;
}

// Smallest tabulated section for the current; 0 when a single cable of the table is not enough.
double sectionForAmpacity(double minA, bool isCu)
{
    for (const AmpacityRow& row : kAmpacity) {
        if ((isCu ? row.cuA : row.alA) >= minA - 1e-9) {
            return row.sMm2;
        }
    }
    return 0.0;
}

int phaseIndex(const QString& text)
{
    const QString t = text.trimmed().toUpper();
    if (t == QLatin1String("A") || t == QStringLiteral("А") || t == QLatin1String("L1") || t == QLatin1String("1")) return 0;
    if (t == QLatin1String("B") || t == QStringLiteral("В") || t == QLatin1String("L2") || t == QLatin1String("2")) return 1;
    if (t == QLatin1String("C") || t == QStringLiteral("С") || t == QLatin1String("L3") || t == QLatin1String("3")) return 2;
    return -1;
}

AiCalcResult failResult(AiCalcStatus status,
                        const AiCalcProcedureMeta& meta,
                        const QString& profileId,
                        const QString& message,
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
    r.errorMessage = message;
    return r;
}

QList<AiCalcProcedureMeta> buildCatalog()
{
    return {
        AiCalcProcedureMeta{
            QStringLiteral("three_phase_current"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт тока трёхфазной нагрузки"),
            QStringLiteral("ПУЭ-7"),
            QStringLiteral("half_away_from_zero_2dp"),
            {QStringLiteral("P_kw")},
            {QStringLiteral("U_v"), QStringLiteral("cos_phi"), QStringLiteral("eta")},
            QStringLiteral("P_kw > 0; U_v > 0; 0 < cos_phi <= 1; 0 < eta <= 1")
        },
        AiCalcProcedureMeta{
            QStringLiteral("single_phase_current"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт тока однофазной нагрузки"),
            QStringLiteral("ПУЭ-7"),
            QStringLiteral("half_away_from_zero_2dp"),
            {QStringLiteral("P_kw")},
            {QStringLiteral("U_v"), QStringLiteral("cos_phi"), QStringLiteral("eta")},
            QStringLiteral("P_kw > 0; U_v > 0; 0 < cos_phi <= 1; 0 < eta <= 1")
        },
        AiCalcProcedureMeta{
            QStringLiteral("voltage_drop"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт потерь напряжения в линии (с учётом X0 и температуры жилы)"),
            QStringLiteral("ПУЭ-7 п. 1.3.10"),
            QStringLiteral("dU_v:3dp; dU_percent,I_a:2dp"),
            {QStringLiteral("L_m|L_mm"), QStringLiteral("S_mm2"), QStringLiteral("I_a|P_kw")},
            {QStringLiteral("phases"), QStringLiteral("U_v"), QStringLiteral("cos_phi"), QStringLiteral("eta"), QStringLiteral("material"), QStringLiteral("max_voltage_drop_pct"), QStringLiteral("X0_ohm_per_km"), QStringLiteral("temp_c"), QStringLiteral("alpha_per_k")},
            QStringLiteral("L_m > 0; S_mm2 > 0; phases in {1,3}; U_v > 0; 0 < cos_phi <= 1; material in {cu,al}; X0_ohm_per_km >= 0")
        },
        AiCalcProcedureMeta{
            QStringLiteral("pipe_flow"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт скорости и расхода в трубопроводе"),
            QStringLiteral("СП 30.13330 / неразрывность потока Q = A * V"),
            QStringLiteral("area_m2:6dp; V_ms,Q_m3h,Q_ls:3dp"),
            {QStringLiteral("D_mm|D_m"), QStringLiteral("V_ms|Q_m3h|Q_ls")},
            {},
            QStringLiteral("D_mm > 0; V_ms, Q_m3h, Q_ls >= 0")
        },
        AiCalcProcedureMeta{
            QStringLiteral("heat_loss_radiators"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт теплопотерь ограждающих конструкций и подбор мощности/секций радиаторов"),
            QStringLiteral("СП 50.13330.2012 / СП 60.13330.2020 / ГОСТ 31311"),
            QStringLiteral("watts,q_per_m2:1dp; sections,radiator_count:ceil_int"),
            {QStringLiteral("envelope_items|<wall,window,door,ceiling,roof,floor>_area_m2+R_*|U_*"), QStringLiteral("t_outside_c|delta_t_k")},
            {QStringLiteral("t_inside_c"), QStringLiteral("room_area_m2"), QStringLiteral("room_volume_m3"), QStringLiteral("ceiling_height_m"), QStringLiteral("air_changes_h"), QStringLiteral("reserve_coeff"), QStringLiteral("t_supply_c"), QStringLiteral("t_return_c"), QStringLiteral("delta_t_rad_k"), QStringLiteral("section_nominal_w"), QStringLiteral("nominal_delta_t_k"), QStringLiteral("radiator_exponent_n"), QStringLiteral("max_sections_per_radiator")},
            QStringLiteral("area_m2 > 0; R_m2kw > 0; U_w_m2k > 0; delta_t_k > 0; 1.0 <= reserve_coeff <= 1.5; t_supply_c > t_return_c > t_inside_c")
        },
        AiCalcProcedureMeta{
            QStringLiteral("electrical_groups_load_drop"),
            QStringLiteral("1.1.0"),
            QStringLiteral("Расчёт нагрузок, токов, координации защиты (Ib <= In <= Iz) и падения напряжения ЭОМ по группам"),
            QStringLiteral("СП 256.1325800.2016 / ПУЭ-7"),
            QStringLiteral("power,I_a,dU_percent:2dp; dU_v:3dp"),
            {QStringLiteral("groups")},
            {QStringLiteral("panel_simultaneity"), QStringLiteral("panel_U_v"), QStringLiteral("panel_phases"), QStringLiteral("feeder_L_m"), QStringLiteral("feeder_S_mm2"), QStringLiteral("feeder_material"), QStringLiteral("feeder_X0_ohm_per_km"), QStringLiteral("material"), QStringLiteral("X0_ohm_per_km"), QStringLiteral("temp_c"), QStringLiteral("alpha_per_k"), QStringLiteral("max_voltage_drop_pct"), QStringLiteral("auto_upgrade_cable")},
            QStringLiteral("groups non-empty; P_kw > 0; L_m > 0; S_mm2 > 0; phases in {1,3}; 0 < kd <= 1; 0 < cos_phi <= 1; groups[].phase A|B|C pins a single-phase group to a phase, otherwise groups are spread evenly; checks Ib <= In <= Iz; main breaker by the most loaded phase")
        },
        AiCalcProcedureMeta{
            QStringLiteral("short_circuit_phase_zero"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт токов КЗ (однофазный петли «фаза-нуль» и трёхфазный) и проверка кратности отсечки автомата"),
            QStringLiteral("ГОСТ Р 50571.3 / IEC 60909 / ПУЭ-7 п. 1.7.79"),
            QStringLiteral("impedance:4dp; I_k_a:1dp; trip_ratio:2dp"),
            {QStringLiteral("L_m|L_mm"), QStringLiteral("S_mm2")},
            {QStringLiteral("S_pe_mm2"), QStringLiteral("material"), QStringLiteral("pe_material"), QStringLiteral("U_phase_v"), QStringLiteral("U_line_v"), QStringLiteral("X0_ohm_per_km"), QStringLiteral("temp_c"), QStringLiteral("alpha_per_k"), QStringLiteral("transformer_kva"), QStringLiteral("transformer_uk_pct"), QStringLiteral("transformer_connection"), QStringLiteral("r_sys_mohm"), QStringLiteral("x_sys_mohm"), QStringLiteral("c_factor"), QStringLiteral("mcb_a"), QStringLiteral("mcb_curve")},
            QStringLiteral("L_m > 0; S_mm2 > 0; S_pe_mm2 > 0; mcb_curve in {B,C,D}; temp_c in [-40,250]. Without temp_c the trip check uses the conductor at 70 C (I_k1_min_a), I_k1_a stays at 20 C")
        },
        AiCalcProcedureMeta{
            QStringLiteral("hydraulic_pipe_sizing"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Гидравлический подбор стандартного диаметра трубопровода ОВ/ВК и расчёт потерь напора"),
            QStringLiteral("СП 30.13330.2020 / СП 60.13330.2020 (Дарси-Вейсбах / Альтшуль)"),
            QStringLiteral("DN_mm:int; flow,velocity:3dp; unit_loss,total_kpa,head_m:2dp"),
            {QStringLiteral("Q_ls|Q_m3h|Q_kw+delta_t_k"), QStringLiteral("L_m|L_mm")},
            {QStringLiteral("system_kind"), QStringLiteral("pipe_material"), QStringLiteral("roughness_mm"), QStringLiteral("fluid_temp_c"), QStringLiteral("max_velocity_ms"), QStringLiteral("max_unit_head_loss_pa_m"), QStringLiteral("local_loss_factor"), QStringLiteral("fixed_dn_mm")},
            QStringLiteral("flow > 0; L_m > 0; max_velocity_ms in (0,5]; max_unit_head_loss_pa_m > 0; local_loss_factor is a share added to friction (0.3 = +30 %); pipe catalog DN15..DN500")
        },
        AiCalcProcedureMeta{
            QStringLiteral("duct_aerodynamics_sizing"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Аэродинамический подбор круглого или прямоугольного воздуховода и расчёт потерь давления"),
            QStringLiteral("СП 60.13330.2020 / Альтшуль (Дарси-Вейсбах)"),
            QStringLiteral("dims_mm:int; velocity:2dp; dP_pa,unit_loss_pa_m:2dp"),
            {QStringLiteral("Q_m3h|Q_m3s|Q_ls"), QStringLiteral("L_m|L_mm")},
            {QStringLiteral("shape"), QStringLiteral("aspect_ratio"), QStringLiteral("fixed_diameter_mm"), QStringLiteral("fixed_width_mm"), QStringLiteral("fixed_height_mm"), QStringLiteral("max_velocity_ms"), QStringLiteral("max_unit_loss_pa_m"), QStringLiteral("roughness_mm"), QStringLiteral("air_temp_c"), QStringLiteral("local_loss_factor"), QStringLiteral("zeta_local")},
            QStringLiteral("flow > 0; L_m > 0; shape in {round,rectangular}; max_velocity_ms in (0,30]; max_unit_loss_pa_m > 0; local_loss_factor multiplies friction (1.3 = +30 %)")
        },
        AiCalcProcedureMeta{
            QStringLiteral("preliminary_structural_sizing"),
            QStringLiteral("1.1.0"),
            QStringLiteral("Предварительный подбор сечений балки (1..3 пролёта, консоль, защемление), стропила или фундамента"),
            QStringLiteral("СП 16.13330.2017 / СП 64.13330.2017 / СП 22.13330.2016"),
            QStringLiteral("section_mm:catalog_or_50mm; width_m:0.05m; stresses,utilization:3dp"),
            {QStringLiteral("element_type"), QStringLiteral("beam/rafter: span_m+load; foundation: soil_R_kpa+load")},
            {QStringLiteral("beam_material"), QStringLiteral("support_condition"), QStringLiteral("span_count"), QStringLiteral("q_kn_m"), QStringLiteral("P_point_kn"), QStringLiteral("deflection_limit_ratio"), QStringLiteral("ry_mpa"), QStringLiteral("rs_mpa"), QStringLiteral("gamma_c"), QStringLiteral("gamma_f"), QStringLiteral("roof_slope_deg"), QStringLiteral("snow_load_kpa"), QStringLiteral("dead_load_kpa"), QStringLiteral("total_load_kpa"), QStringLiteral("rafter_spacing_m"), QStringLiteral("foundation_kind"), QStringLiteral("linear_load_kn_m"), QStringLiteral("axial_load_kn"), QStringLiteral("foundation_depth_m")},
            QStringLiteral("предварительный подбор; требует проверки конструктором/МКЭ. element_type in {beam,rafter,foundation}; support_condition in {simply_supported,cantilever,fixed_fixed,fixed_pinned,multi_span}"),
            true,
            preliminaryStructuralDisclaimer()
        }
    };
}

} // namespace

QJsonObject AiCalcProfile::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("standard_ref"), standardRef},
        {QStringLiteral("three_phase_voltage_v"), threePhaseVoltageV},
        {QStringLiteral("single_phase_voltage_v"), singlePhaseVoltageV},
        {QStringLiteral("rho_cu_ohm_mm2_m"), rhoCuOhmMm2PerM},
        {QStringLiteral("rho_al_ohm_mm2_m"), rhoAlOhmMm2PerM},
        {QStringLiteral("default_cos_phi"), defaultCosPhi},
        {QStringLiteral("default_max_drop_pct"), defaultMaxDropPct}
    };
}

QString aiCalcStatusToString(AiCalcStatus status)
{
    switch (status) {
    case AiCalcStatus::Ok:
        return QStringLiteral("ok");
    case AiCalcStatus::IncompleteInputs:
        return QStringLiteral("incomplete_inputs");
    case AiCalcStatus::OutOfDomain:
        return QStringLiteral("out_of_domain");
    case AiCalcStatus::ContradictoryInputs:
        return QStringLiteral("contradictory_inputs");
    case AiCalcStatus::UnknownProcedure:
        return QStringLiteral("unknown_procedure");
    case AiCalcStatus::UnknownProfile:
        return QStringLiteral("unknown_profile");
    case AiCalcStatus::Cancelled:
        return QStringLiteral("cancelled");
    }
    return QStringLiteral("unknown");
}

QJsonObject AiCalcInputValue::toJson() const
{
    return QJsonObject{
        {QStringLiteral("name"), name},
        {QStringLiteral("value"), value},
        {QStringLiteral("unit"), unit},
        {QStringLiteral("source"), source},
        {QStringLiteral("provided"), provided}
    };
}

QJsonObject AiCalcProcedureMeta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("version"), version},
        {QStringLiteral("title"), title},
        {QStringLiteral("methodology_source"), methodologySource},
        {QStringLiteral("rounding_rule"), roundingRule},
        {QStringLiteral("required_inputs"), QJsonArray::fromStringList(requiredInputs)},
        {QStringLiteral("optional_inputs"), QJsonArray::fromStringList(optionalInputs)},
        {QStringLiteral("applicability_notes"), applicabilityNotes},
        {QStringLiteral("is_preliminary"), isPreliminary},
        {QStringLiteral("applicability_disclaimer"), applicabilityDisclaimer}
    };
}

QJsonObject AiCalcResult::toJson() const
{
    QJsonArray inputsArr;
    for (const AiCalcInputValue& inVal : resolvedInputs) {
        inputsArr.append(inVal.toJson());
    }
    QJsonObject outObj;
    for (auto it = outputs.cbegin(); it != outputs.cend(); ++it) {
        outObj.insert(it.key(), it.value());
    }
    QJsonObject unitObj;
    for (auto it = outputUnits.cbegin(); it != outputUnits.cend(); ++it) {
        unitObj.insert(it.key(), it.value());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("status"), aiCalcStatusToString(status)},
        {QStringLiteral("procedure_id"), procedureId},
        {QStringLiteral("procedure_version"), procedureVersion},
        {QStringLiteral("calc_profile_id"), calcProfileId},
        {QStringLiteral("methodology_source"), methodologySource},
        {QStringLiteral("rounding_rule"), roundingRule},
        {QStringLiteral("resolved_inputs"), inputsArr},
        {QStringLiteral("outputs"), outObj},
        {QStringLiteral("output_units"), unitObj},
        {QStringLiteral("details"), details},
        {QStringLiteral("is_preliminary"), isPreliminary},
        {QStringLiteral("applicability_disclaimer"), applicabilityDisclaimer},
        {QStringLiteral("missing_inputs"), QJsonArray::fromStringList(missingInputs)},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("limit_violations"), QJsonArray::fromStringList(limitViolations)},
        {QStringLiteral("error_message"), errorMessage}
    };
}

bool AiCalcRegistry::resolveProfile(const QString& profileId, AiCalcProfile* outProfile)
{
    if (!outProfile) {
        return false;
    }
    const QString norm = profileId.trimmed().isEmpty()
        ? QStringLiteral("gost_29322_2014")
        : profileId.trimmed().toLower();

    if (norm == QStringLiteral("gost_29322_2014") || norm == QStringLiteral("gost_29322") || norm == QStringLiteral("iec_60038")) {
        *outProfile = AiCalcProfile{
            QStringLiteral("gost_29322_2014"),
            QStringLiteral("ГОСТ 29322-2014 (IEC 60038) / ПУЭ-7"),
            400.0, 230.0, 0.0175, 0.0282, 0.85, 5.0
        };
        return true;
    }

    if (norm == QStringLiteral("gost_32144_2013") || norm == QStringLiteral("gost") || norm == QStringLiteral("ru_gost")) {
        *outProfile = AiCalcProfile{
            QStringLiteral("gost_32144_2013"),
            QStringLiteral("ГОСТ 32144-2013 п. 4.2.2 / ПУЭ-7"),
            380.0, 220.0, 0.0175, 0.0282, 0.85, 5.0
        };
        return true;
    }
    if (norm == QStringLiteral("pue_legacy_380") || norm == QStringLiteral("pue_380")) {
        *outProfile = AiCalcProfile{
            QStringLiteral("pue_legacy_380"),
            QStringLiteral("ПУЭ-7 (380/220В)"),
            380.0, 220.0, 0.0175, 0.0282, 0.85, 5.0
        };
        return true;
    }
    if (norm == QStringLiteral("nec_us_480") || norm == QStringLiteral("nec_480")) {
        *outProfile = AiCalcProfile{
            QStringLiteral("nec_us_480"),
            QStringLiteral("NEC / ANSI C84.1 (480/120V)"),
            480.0, 120.0, 0.0175, 0.0282, 0.85, 5.0
        };
        return true;
    }
    return false;
}

QStringList AiCalcRegistry::availableProfiles()
{
    return {
        QStringLiteral("gost_29322_2014"),
        QStringLiteral("gost_32144_2013"),
        QStringLiteral("pue_legacy_380"),
        QStringLiteral("nec_us_480")
    };
}

QList<AiCalcProcedureMeta> AiCalcRegistry::listProcedures()
{
    QList<AiCalcProcedureMeta> all = buildCatalog();
    all.append(AiSystemSolvers::procedureCatalog());
    return all;
}

namespace
{

struct Call
{
    const AiCalcProcedureMeta& meta;
    const AiCalcProfile& profile;
    const QJsonObject& inputs;
    const QMap<QString, QString>& sources;
    QString alias; // procedure name as requested

    bool has(const char* name) const { return inputs.contains(QLatin1String(name)); }
    double number(const char* name, double fallback) const
    {
        double v = fallback;
        tryReadNumber(inputs, name, &v);
        return v;
    }
    AiCalcResult fail(AiCalcStatus status, const QString& message, const QStringList& missing = {}) const
    {
        return failResult(status, meta, profile.id, message, missing);
    }
    AiCalcResult outOfDomain(const QString& message) const { return fail(AiCalcStatus::OutOfDomain, message); }
    AiCalcResult incomplete(const QStringList& missing) const
    {
        return fail(AiCalcStatus::IncompleteInputs,
                    QStringLiteral("Missing required input(s): %1.").arg(missing.join(QStringLiteral(", "))), missing);
    }
};

QString fixed(double value, int decimals)
{
    return QString::number(value, 'f', decimals);
}

QString compact(double value)
{
    return QString::number(value, 'g', 6);
}

bool differ(double a, double b, double relative)
{
    return std::fabs(a - b) > relative * std::max(std::fabs(a), std::fabs(b));
}

AiCalcResult loadCurrent(const Call& c, bool threePhase)
{
    if (!c.has("P_kw")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Missing required input P_kw."), {QStringLiteral("P_kw")});
    }
    const double pKw = c.number("P_kw", 0.0);
    const double uV = c.number("U_v", threePhase ? c.profile.threePhaseVoltageV : c.profile.singlePhaseVoltageV);
    const double cosPhi = c.number("cos_phi", threePhase ? c.profile.defaultCosPhi : 0.9);
    const double eta = c.number("eta", 1.0);
    if (pKw <= 0.0 || uV <= 0.0 || cosPhi <= 0.0 || cosPhi > 1.0 || eta <= 0.0 || eta > 1.0) {
        return c.outOfDomain(QStringLiteral("Inputs out of domain: require P_kw > 0, U_v > 0, 0 < cos_phi <= 1, 0 < eta <= 1."));
    }
    const double sKva = pKw / (cosPhi * eta);
    const double iA = sKva * 1000.0 / (threePhase ? std::sqrt(3.0) * uV : uV);

    AiCalcResult r = okResult(c.meta, c.profile, true);
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"P_kw", pKw, "kW"}, {"U_v", uV, "V", "profile_default"}, {"cos_phi", cosPhi, "1", "profile_default"}, {"eta", eta, "1"}});
    setOutput(r, "I_a", roundDecimals(iA, 2), "A");
    setOutput(r, "S_kva", roundDecimals(sKva, 2), "kVA");
    if (threePhase) {
        setOutput(r, "Q_kvar", roundDecimals(sKva * std::sqrt(std::max(0.0, 1.0 - cosPhi * cosPhi)), 2), "kvar");
    }
    return r;
}

AiCalcResult voltageDrop(const Call& c)
{
    QStringList missing;
    if (!c.has("L_m")) missing.append(QStringLiteral("L_m"));
    if (!c.has("S_mm2")) missing.append(QStringLiteral("S_mm2"));
    if (!c.has("I_a") && !c.has("P_kw")) missing.append(QStringLiteral("I_a|P_kw"));
    if (!missing.isEmpty()) {
        return c.incomplete(missing);
    }
    const double phases = c.number("phases", 3.0);
    if (phases != 1.0 && phases != 3.0) {
        return c.outOfDomain(QStringLiteral("phases must be 1 or 3."));
    }
    const bool threePhase = phases == 3.0;
    const bool isCu = readText(c.inputs, "material", QStringLiteral("cu")) == QLatin1String("cu");
    const double lM = c.number("L_m", 0.0);
    const double sMm2 = c.number("S_mm2", 0.0);
    const double uV = c.number("U_v", threePhase ? c.profile.threePhaseVoltageV : c.profile.singlePhaseVoltageV);
    const double cosPhi = c.number("cos_phi", c.profile.defaultCosPhi);
    const double eta = c.number("eta", 1.0);
    const double maxDropPct = c.number("max_voltage_drop_pct", c.profile.defaultMaxDropPct);
    const double x0 = c.number("X0_ohm_per_km", 0.0);
    const double tempC = c.number("temp_c", 20.0);
    const double alphaPerK = c.number("alpha_per_k", isCu ? kAlphaCu : kAlphaAl);
    if (lM <= 0.0 || sMm2 <= 0.0 || uV <= 0.0 || cosPhi <= 0.0 || cosPhi > 1.0 || eta <= 0.0 || eta > 1.0 || maxDropPct <= 0.0
        || x0 < 0.0 || tempC < -40.0 || tempC > 250.0 || alphaPerK < 0.0 || alphaPerK > 0.01) {
        return c.outOfDomain(QStringLiteral("Inputs out of domain: require L_m > 0, S_mm2 > 0, U_v > 0, 0 < cos_phi <= 1, 0 < eta <= 1, max_voltage_drop_pct > 0, X0_ohm_per_km >= 0, -40 <= temp_c <= 250, 0 <= alpha_per_k <= 0.01."));
    }

    double iA = c.number("I_a", 0.0);
    if (c.has("I_a") && iA <= 0.0) {
        return c.outOfDomain(QStringLiteral("I_a must be > 0."));
    }
    if (c.has("P_kw")) {
        const double pKw = c.number("P_kw", 0.0);
        if (pKw <= 0.0) {
            return c.outOfDomain(QStringLiteral("P_kw must be > 0."));
        }
        const double iFromP = pKw * 1000.0 / ((threePhase ? std::sqrt(3.0) : 1.0) * uV * cosPhi * eta);
        if (c.has("I_a") && differ(iFromP, iA, 0.05)) {
            return c.fail(AiCalcStatus::ContradictoryInputs,
                          QStringLiteral("Contradictory I_a (%1 A) and P_kw-derived current (%2 A).").arg(fixed(iA, 2), fixed(iFromP, 2)));
        }
        if (!c.has("I_a")) {
            iA = iFromP;
        }
    }

    const double rho20 = conductorRho(c.profile, isCu);
    const double sinPhi = std::sqrt(std::max(0.0, 1.0 - cosPhi * cosPhi));
    const double factor = threePhase ? std::sqrt(3.0) : 2.0;
    const auto resistiveDrop = [&](double conductorC) {
        return factor * iA * (rhoAt(rho20, alphaPerK, conductorC) * lM / sMm2) * cosPhi;
    };
    const double dUResV = resistiveDrop(tempC);
    const double dUReactV = factor * iA * (x0 / 1000.0) * lM * sinPhi;
    const double dUV = dUResV + dUReactV;
    const double dUPct = dUV / uV * 100.0;

    AiCalcResult r = okResult(c.meta, c.profile, true);
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"L_m", lM, "m"}, {"S_mm2", sMm2, "mm2"}, {"I_a", iA, "A", "derived"}, {"U_v", uV, "V", "profile_default"},
        {"phases", phases, "1", "profile_default"}, {"cos_phi", cosPhi, "1", "profile_default"}, {"eta", eta, "1"},
        {"max_voltage_drop_pct", maxDropPct, "%", "profile_default"}, {"X0_ohm_per_km", x0, "Ohm/km"},
        {"temp_c", tempC, "C"}, {"alpha_per_k", alphaPerK, "1/K"}});
    r.details = QJsonObject{{QStringLiteral("material"), isCu ? QStringLiteral("cu") : QStringLiteral("al")},
                            {QStringLiteral("material_assumed"), !c.has("material")}};
    setOutput(r, "I_a", roundDecimals(iA, 2), "A");
    setOutput(r, "dU_resistive_v", roundDecimals(dUResV, 3), "V");
    setOutput(r, "dU_reactive_v", roundDecimals(dUReactV, 3), "V");
    setOutput(r, "dU_v", roundDecimals(dUV, 3), "V");
    setOutput(r, "dU_percent", roundDecimals(dUPct, 2), "%");
    setOutput(r, "rho_ohm_mm2_m", roundDecimals(rhoAt(rho20, alphaPerK, tempC), 6), "Ohm*mm2/m");
    if (dUPct > maxDropPct) {
        addLimitViolation(r, QStringLiteral("Voltage drop %1% exceeds profile limit %2%.").arg(fixed(dUPct, 2), fixed(maxDropPct, 2)));
    }
    if (!c.has("temp_c")) {
        const double hotPct = (resistiveDrop(kHotConductorC) + dUReactV) / uV * 100.0;
        setOutput(r, "dU_percent_70c", roundDecimals(hotPct, 2), "%");
        if (hotPct > maxDropPct && dUPct <= maxDropPct) {
            r.warnings.append(QStringLiteral("При жиле 20 °C потеря %1% укладывается в %2%, но у нагруженной жилы 70 °C она составит %3%. Задайте temp_c.")
                                  .arg(fixed(dUPct, 2), fixed(maxDropPct, 2), fixed(hotPct, 2)));
        }
    }
    return r;
}

// Reads R and/or U of one enclosing element; on success *u is the heat transfer coefficient.
bool readTransmittance(const QJsonObject& obj, const char* rName, const char* uName, const QString& where, double* u,
                       AiCalcStatus* status, QString* error)
{
    double rVal = 0.0, uVal = 0.0;
    const bool hasR = tryReadNumber(obj, rName, &rVal);
    const bool hasU = tryReadNumber(obj, uName, &uVal);
    if (!hasR && !hasU) {
        *status = AiCalcStatus::IncompleteInputs;
        *error = QStringLiteral("Missing thermal resistance %1 or %2 for %3.").arg(QLatin1String(rName), QLatin1String(uName), where);
        return false;
    }
    if ((hasR && rVal <= 0.0) || (hasU && uVal <= 0.0)) {
        *status = AiCalcStatus::OutOfDomain;
        *error = QStringLiteral("%1 and %2 must be > 0 for %3.").arg(QLatin1String(rName), QLatin1String(uName), where);
        return false;
    }
    if (hasR && hasU && differ(1.0 / rVal, uVal, 0.02)) {
        *status = AiCalcStatus::ContradictoryInputs;
        *error = QStringLiteral("Contradictory %1 and %2 for %3.").arg(QLatin1String(rName), QLatin1String(uName), where);
        return false;
    }
    *u = hasU ? uVal : 1.0 / rVal;
    return true;
}

AiCalcResult heatLoss(const Call& c)
{
    const double tInsideC = c.number("t_inside_c", 20.0);
    if (tInsideC < -10.0 || tInsideC > 50.0) {
        return c.outOfDomain(QStringLiteral("t_inside_c must be within [-10, 50] C."));
    }
    const bool hasTOut = c.has("t_outside_c");
    const bool hasDeltaT = c.has("delta_t_k");
    if (!hasTOut && !hasDeltaT) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Missing required temperature input: t_outside_c or delta_t_k."),
                      {QStringLiteral("t_outside_c|delta_t_k")});
    }
    const double tOutsideC = c.number("t_outside_c", 0.0);
    const double deltaTK = c.number("delta_t_k", tInsideC - tOutsideC);
    if (hasTOut && hasDeltaT && std::fabs(tInsideC - tOutsideC - deltaTK) > 0.5) {
        return c.fail(AiCalcStatus::ContradictoryInputs,
                      QStringLiteral("Contradictory t_inside_c/t_outside_c (%1 K) and delta_t_k (%2 K).")
                          .arg(fixed(tInsideC - tOutsideC, 1), fixed(deltaTK, 1)));
    }
    if (deltaTK <= 0.0 || deltaTK > 120.0) {
        return c.outOfDomain(QStringLiteral("Design temperature difference delta_t_k must be in (0, 120] K."));
    }
    const double reserveCoeff = c.number("reserve_coeff", 1.10);
    if (reserveCoeff < 1.0 || reserveCoeff > 1.5) {
        return c.outOfDomain(QStringLiteral("reserve_coeff must be within [1.0, 1.5]."));
    }

    QStringList warnings;
    double qTransW = 0.0;
    QJsonArray envelopes;
    const auto addPiece = [&](const QString& name, double areaM2, double u, double n, double add) {
        const double qW = areaM2 * u * n * (1.0 + add) * deltaTK;
        qTransW += qW;
        envelopes.append(QJsonObject{
            {QStringLiteral("name"), name},
            {QStringLiteral("area_m2"), roundDecimals(areaM2, 2)},
            {QStringLiteral("U_w_m2k"), roundDecimals(u, 3)},
            {QStringLiteral("n_factor"), roundDecimals(n, 2)},
            {QStringLiteral("add_coeff"), roundDecimals(add, 2)},
            {QStringLiteral("q_w"), roundDecimals(qW, 1)}
        });
    };

    AiCalcStatus status = AiCalcStatus::Ok;
    QString error;
    const bool hasItems = c.has("envelope_items");
    if (hasItems) {
        const QJsonArray items = c.inputs.value(QStringLiteral("envelope_items")).toArray();
        if (items.isEmpty()) {
            return c.outOfDomain(QStringLiteral("envelope_items array must not be empty."));
        }
        for (int i = 0; i < items.size(); ++i) {
            const QJsonObject item = items.at(i).toObject();
            const QString where = QStringLiteral("envelope_items[%1]").arg(i);
            double areaM2 = 0.0;
            if (!tryReadNumber(item, "area_m2", &areaM2)) {
                return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("%1 missing area_m2.").arg(where), {where + QStringLiteral(".area_m2")});
            }
            double u = 0.0;
            if (!readTransmittance(item, "R_m2kw", "U_w_m2k", where, &u, &status, &error)) {
                return c.fail(status, error, status == AiCalcStatus::IncompleteInputs ? QStringList{where + QStringLiteral(".R_m2kw|U_w_m2k")} : QStringList());
            }
            double n = 1.0, add = 0.0;
            tryReadNumber(item, "n_factor", &n);
            tryReadNumber(item, "add_coeff", &add);
            if (areaM2 <= 0.0 || n <= 0.0 || n > 1.0 || add < 0.0 || add > 0.5) {
                return c.outOfDomain(QStringLiteral("%1: area_m2 must be > 0, n_factor in (0,1] and add_coeff in [0,0.5].").arg(where));
            }
            addPiece(item.value(QStringLiteral("name")).toString(QStringLiteral("envelope_%1").arg(i + 1)), areaM2, u, n, add);
        }
    }

    double roomAreaM2 = c.number("room_area_m2", 0.0);
    bool hasRoomArea = c.has("room_area_m2");
    QStringList flatBesideItems;
    for (const char* piece : {"wall", "window", "door", "ceiling", "roof", "floor"}) {
        const QString name = QString::fromLatin1(piece);
        const QByteArray areaKey = QByteArray(piece) + "_area_m2";
        const QByteArray rKey = QByteArray("R_") + piece;
        const QByteArray uKey = QByteArray("U_") + piece;
        const QByteArray nKey = QByteArray("n_") + piece;
        const bool hasRu = c.has(rKey.constData()) || c.has(uKey.constData());
        if (!c.has(areaKey.constData())) {
            if (hasRu || c.has(nKey.constData())) {
                warnings.append(QStringLiteral("Для «%1» заданы R/U/n, но нет %1_area_m2: ограждение не учтено.").arg(name));
            }
            continue;
        }
        const double areaM2 = c.number(areaKey.constData(), 0.0);
        if (areaM2 <= 0.0) {
            return c.outOfDomain(QStringLiteral("%1_area_m2 must be > 0.").arg(name));
        }
        if (name == QLatin1String("floor") && (!hasRoomArea || (hasItems && !hasRu))) {
            if (hasRoomArea && differ(roomAreaM2, areaM2, 0.005)) {
                return c.fail(AiCalcStatus::ContradictoryInputs,
                              QStringLiteral("Contradictory room_area_m2 (%1) and floor_area_m2 (%2).").arg(compact(roomAreaM2), compact(areaM2)));
            }
            roomAreaM2 = areaM2;
            hasRoomArea = true;
        }
        if (name == QLatin1String("floor") && hasItems && !hasRu) {
            continue; // the floor area only describes the room
        }
        double u = 0.0;
        if (!readTransmittance(c.inputs, rKey.constData(), uKey.constData(), QStringLiteral("%1_area_m2").arg(name), &u, &status, &error)) {
            return c.fail(status, error, status == AiCalcStatus::IncompleteInputs ? QStringList{QStringLiteral("R_%1|U_%1").arg(name)} : QStringList());
        }
        const double n = c.number(nKey.constData(), 1.0);
        if (n <= 0.0 || n > 1.0) {
            return c.outOfDomain(QStringLiteral("n_%1 must be in (0, 1].").arg(name));
        }
        addPiece(name, areaM2, u, n, 0.0);
        if (hasItems) {
            flatBesideItems.append(name);
        }
    }
    if (envelopes.isEmpty()) {
        return c.fail(AiCalcStatus::IncompleteInputs,
                      QStringLiteral("Missing envelope data: provide envelope_items or wall_area_m2 + R_wall|U_wall."),
                      {QStringLiteral("envelope_items|wall_area_m2")});
    }
    if (!flatBesideItems.isEmpty()) {
        warnings.append(QStringLiteral("К envelope_items добавлены ограждения, заданные отдельными полями: %1. Проверьте, что они не указаны дважды.")
                            .arg(flatBesideItems.join(QStringLiteral(", "))));
    }

    const double ach = c.number("air_changes_h", 0.0);
    const double ceilingM = c.number("ceiling_height_m", 0.0);
    if ((hasRoomArea && roomAreaM2 <= 0.0) || ach < 0.0 || ach > 20.0 || (c.has("room_volume_m3") && c.number("room_volume_m3", 0.0) <= 0.0)
        || (c.has("ceiling_height_m") && (ceilingM <= 0.0 || ceilingM > 30.0))) {
        return c.outOfDomain(QStringLiteral("Require room_area_m2 > 0, room_volume_m3 > 0, ceiling_height_m in (0, 30] and air_changes_h in [0, 20]."));
    }
    double roomVolumeM3 = c.number("room_volume_m3", 0.0);
    if (hasRoomArea && c.has("ceiling_height_m")) {
        const double fromHeight = roomAreaM2 * ceilingM;
        if (c.has("room_volume_m3") && differ(roomVolumeM3, fromHeight, 0.10)) {
            return c.fail(AiCalcStatus::ContradictoryInputs,
                          QStringLiteral("Contradictory room_volume_m3 (%1) and room area x ceiling_height_m (%2).").arg(compact(roomVolumeM3), compact(fromHeight)));
        }
        if (!c.has("room_volume_m3")) {
            roomVolumeM3 = fromHeight;
        }
    }
    if (ach > 0.0 && roomVolumeM3 <= 0.0) {
        return c.fail(AiCalcStatus::IncompleteInputs,
                      QStringLiteral("air_changes_h > 0 requires room_volume_m3 (or room_area_m2 + ceiling_height_m)."),
                      {QStringLiteral("room_volume_m3")});
    }
    if (!c.has("air_changes_h")) {
        warnings.append(QStringLiteral("Нагрев наружного воздуха (инфильтрация, вентиляция) не учтён: air_changes_h не задан."));
    }
    const double rhoAir = 353.0 / (273.15 + tInsideC);
    const double qInfilW = rhoAir * 1005.0 / 3600.0 * roomVolumeM3 * ach * deltaTK;
    const double qTotalW = (qTransW + qInfilW) * reserveCoeff;

    const double tSupplyC = c.number("t_supply_c", 75.0);
    const double tReturnC = c.number("t_return_c", 55.0);
    const bool hasCoolant = c.has("t_supply_c") || c.has("t_return_c");
    if (hasCoolant && (tSupplyC <= tReturnC || tReturnC <= tInsideC)) {
        return c.outOfDomain(QStringLiteral("Require t_supply_c > t_return_c > t_inside_c."));
    }
    const double coolantDt = 0.5 * (tSupplyC + tReturnC) - tInsideC;
    const double effRadDt = c.number("delta_t_rad_k", coolantDt);
    if (hasCoolant && std::fabs(effRadDt - coolantDt) > 0.5) {
        return c.fail(AiCalcStatus::ContradictoryInputs,
                      QStringLiteral("Contradictory t_supply_c/t_return_c head (%1 K) and delta_t_rad_k (%2 K).").arg(fixed(coolantDt, 1), fixed(effRadDt, 1)));
    }
    if (effRadDt <= 5.0 || effRadDt > 120.0) {
        return c.outOfDomain(QStringLiteral("Radiator temperature head delta_t_rad_k must be in (5, 120] K."));
    }
    const double secNomW = c.number("section_nominal_w", 180.0);
    const double nomDtK = c.number("nominal_delta_t_k", 70.0);
    const double radExpN = c.number("radiator_exponent_n", 1.30);
    const double maxSections = c.number("max_sections_per_radiator", 12.0);
    if (secNomW <= 10.0 || secNomW > 5000.0 || nomDtK < 20.0 || nomDtK > 90.0 || radExpN < 1.0 || radExpN > 1.6
        || maxSections < 2.0 || maxSections > 30.0 || maxSections != std::floor(maxSections)) {
        return c.outOfDomain(QStringLiteral("Invalid radiator parameters (section_nominal_w, nominal_delta_t_k, radiator_exponent_n, max_sections_per_radiator)."));
    }
    const double secActualW = secNomW * std::pow(effRadDt / nomDtK, radExpN);
    const double sections = std::max(1.0, std::ceil(qTotalW / secActualW));

    AiCalcResult r = okResult(c.meta, c.profile, false);
    r.warnings = warnings;
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"t_inside_c", tInsideC, "C", "profile_default"}, {"delta_t_k", deltaTK, "K", "derived"},
        {"reserve_coeff", reserveCoeff, "1", "profile_default"}, {"air_changes_h", ach, "1/h"},
        {"delta_t_rad_k", effRadDt, "K", hasCoolant ? "derived" : "assumption"}, {"t_supply_c", tSupplyC, "C"}, {"t_return_c", tReturnC, "C"},
        {"section_nominal_w", secNomW, "W"}, {"nominal_delta_t_k", nomDtK, "K"}, {"radiator_exponent_n", radExpN, "1"},
        {"max_sections_per_radiator", maxSections, "1"}});
    if (hasTOut) {
        r.resolvedInputs += describeInputs(c.inputs, c.sources, {{"t_outside_c", tOutsideC, "C"}});
    }
    setOutput(r, "transmission_loss_w", roundDecimals(qTransW, 1), "W");
    setOutput(r, "infiltration_loss_w", roundDecimals(qInfilW, 1), "W");
    setOutput(r, "total_heat_loss_w", roundDecimals(qTotalW, 1), "W");
    setOutput(r, "delta_t_k", roundDecimals(deltaTK, 1), "K");
    setOutput(r, "delta_t_rad_k", roundDecimals(effRadDt, 1), "K");
    setOutput(r, "section_power_w", roundDecimals(secActualW, 1), "W");
    setOutput(r, "sections_required", sections, "pcs");
    setOutput(r, "radiator_count", std::ceil(sections / maxSections), "pcs");
    setOutput(r, "installed_power_w", roundDecimals(sections * secActualW, 1), "W");
    if (hasRoomArea) {
        const double qPerM2 = qTotalW / roomAreaM2;
        setOutput(r, "q_per_m2_w", roundDecimals(qPerM2, 1), "W/m2");
        if (qPerM2 > 120.0) {
            r.warnings.append(QStringLiteral("Удельные теплопотери %1 Вт/м2 превышают 120 Вт/м2 — проверьте сопротивление теплопередаче ограждений по СП 50.13330.").arg(fixed(qPerM2, 1)));
        }
    }
    if (effRadDt < 25.0) {
        r.warnings.append(QStringLiteral("Низкотемпературный тепловой напор ΔT=%1 K существенно снижает теплоотдачу секции.").arg(fixed(effRadDt, 1)));
    }
    r.details = QJsonObject{
        {QStringLiteral("envelopes"), envelopes},
        {QStringLiteral("section_nominal_w"), secNomW},
        {QStringLiteral("nominal_delta_t_k"), nomDtK},
        {QStringLiteral("radiator_exponent_n"), radExpN},
        {QStringLiteral("max_sections_per_radiator"), maxSections}
    };
    return r;
}

struct PhaseLoads
{
    std::array<double, 3> pKw{{0.0, 0.0, 0.0}};
    std::array<double, 3> qKvar{{0.0, 0.0, 0.0}};
    double threePhaseP = 0.0;
    double threePhaseQ = 0.0;
};

AiCalcResult electricalGroups(const Call& c)
{
    const QJsonArray groups = c.inputs.value(QStringLiteral("groups")).toArray();
    if (!c.has("groups")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Missing required input: groups array."), {QStringLiteral("groups")});
    }
    if (groups.isEmpty()) {
        return c.outOfDomain(QStringLiteral("groups array must not be empty."));
    }
    const double panelPhases = c.number("panel_phases", 3.0);
    if (panelPhases != 1.0 && panelPhases != 3.0) {
        return c.outOfDomain(QStringLiteral("panel_phases must be 1 or 3."));
    }
    const bool threePhasePanel = panelPhases == 3.0;
    const double panelSim = c.number("panel_simultaneity", 1.0);
    const double panelUV = c.number("panel_U_v", threePhasePanel ? c.profile.threePhaseVoltageV : c.profile.singlePhaseVoltageV);
    const double maxDropPct = c.number("max_voltage_drop_pct", c.profile.defaultMaxDropPct);
    const double defaultX0 = c.number("X0_ohm_per_km", 0.0);
    const double feederX0 = c.number("feeder_X0_ohm_per_km", defaultX0);
    const double tempC = c.number("temp_c", 20.0);
    const double customAlpha = c.number("alpha_per_k", 0.0);
    if (panelSim <= 0.0 || panelSim > 1.0 || panelUV <= 0.0 || maxDropPct <= 0.0 || maxDropPct > 20.0 || defaultX0 < 0.0 || feederX0 < 0.0
        || tempC < -40.0 || tempC > 250.0 || customAlpha < 0.0 || customAlpha > 0.01) {
        return c.outOfDomain(QStringLiteral("Require panel_simultaneity in (0, 1], panel_U_v > 0, max_voltage_drop_pct in (0, 20], X0_ohm_per_km >= 0, temp_c in [-40, 250], alpha_per_k in [0, 0.01]."));
    }
    const bool hasFeeder = c.has("feeder_L_m");
    if (hasFeeder != c.has("feeder_S_mm2")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Feeder check requires both feeder_L_m and feeder_S_mm2."),
                      {hasFeeder ? QStringLiteral("feeder_S_mm2") : QStringLiteral("feeder_L_m")});
    }
    const double feederLM = c.number("feeder_L_m", 0.0);
    const double feederSMm2 = c.number("feeder_S_mm2", 0.0);
    if (hasFeeder && (feederLM <= 0.0 || feederSMm2 <= 0.0)) {
        return c.outOfDomain(QStringLiteral("feeder_L_m and feeder_S_mm2 must be > 0."));
    }
    const QString panelMaterial = readText(c.inputs, "material", QStringLiteral("cu"));
    const bool autoUpgrade = c.inputs.value(QStringLiteral("auto_upgrade_cable")).toBool(false);
    const auto alphaFor = [&](bool isCu) { return c.has("alpha_per_k") ? customAlpha : (isCu ? kAlphaCu : kAlphaAl); };
    const auto rhoFor = [&](bool isCu, double conductorC) { return rhoAt(conductorRho(c.profile, isCu), alphaFor(isCu), conductorC); };

    const double phaseV = !threePhasePanel ? panelUV
                        : c.has("panel_U_v") ? phaseVoltageFor(panelUV)
                                             : phaseVoltageFor(c.profile.threePhaseVoltageV);

    AiCalcResult r = okResult(c.meta, c.profile, true);
    double sumPInst = 0.0, sumPCalc = 0.0, sumQCalc = 0.0, maxGroupDropPct = 0.0;
    bool allCoordinated = true;
    QJsonArray groupDetails;
    PhaseLoads loads;
    struct SingleLoad { int index; double p; double q; };
    std::vector<SingleLoad> unassigned;

    for (int i = 0; i < groups.size(); ++i) {
        const QJsonObject g = groups.at(i).toObject();
        const QString name = g.value(QStringLiteral("name")).toString(g.value(QStringLiteral("id")).toString(QStringLiteral("Gr%1").arg(i + 1)));
        const auto number = [&](const char* key, double fallback) {
            double v = fallback;
            tryReadNumber(g, key, &v);
            return v;
        };
        const auto has = [&](const char* key) { return g.contains(QLatin1String(key)); };
        for (const char* key : {"P_kw", "L_m", "S_mm2"}) {
            if (!has(key)) {
                return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("groups[%1] (%2) missing %3.").arg(i).arg(name, QLatin1String(key)),
                              {QStringLiteral("groups[%1].%2").arg(i).arg(QLatin1String(key))});
            }
        }
        const double phases = number("phases", 1.0);
        if (phases != 1.0 && phases != 3.0) {
            return c.outOfDomain(QStringLiteral("groups[%1].phases must be 1 or 3.").arg(i));
        }
        const bool threePhase = phases == 3.0;
        if (threePhase && !threePhasePanel) {
            return c.fail(AiCalcStatus::ContradictoryInputs, QStringLiteral("groups[%1] (%2) is three-phase but panel_phases = 1.").arg(i).arg(name));
        }
        const double pKw = number("P_kw", 0.0);
        const double lM = number("L_m", 0.0);
        const double sMm2 = number("S_mm2", 0.0);
        const double kd = number("kd", 1.0);
        const double cosPhi = number("cos_phi", c.profile.defaultCosPhi);
        const double eta = number("eta", 1.0);
        const double defaultU = threePhase ? panelUV
                              : (c.has("panel_U_v") || !threePhasePanel) ? phaseV : c.profile.singlePhaseVoltageV;
        const double uV = number("U_v", defaultU);
        const double x0 = number("X0_ohm_per_km", defaultX0);
        if (pKw <= 0.0 || lM <= 0.0 || sMm2 <= 0.0 || uV <= 0.0 || x0 < 0.0 || kd <= 0.0 || kd > 1.0 || cosPhi <= 0.0 || cosPhi > 1.0
            || eta <= 0.0 || eta > 1.0) {
            return c.outOfDomain(QStringLiteral("groups[%1] (%2) parameters out of domain: P_kw, L_m, S_mm2, U_v > 0, X0 >= 0, kd, cos_phi and eta in (0, 1].").arg(i).arg(name));
        }
        const QString material = readText(g, "material", panelMaterial);
        const bool isCu = material == QLatin1String("cu");

        const double pCalc = pKw * kd / eta;
        const double sinPhi = std::sqrt(std::max(0.0, 1.0 - cosPhi * cosPhi));
        const double qCalc = pCalc * sinPhi / cosPhi;
        const double iA = pCalc * 1000.0 / ((threePhase ? std::sqrt(3.0) : 1.0) * uV * cosPhi);

        const double breakerA = has("mcb_a") ? number("mcb_a", 0.0) : pickBreakerRating(iA);
        if (breakerA <= 0.0) {
            return c.outOfDomain(QStringLiteral("groups[%1] (%2): no standard breaker rating up to 6300 A covers the design current %3 A with a 10% margin. Split the load.")
                                     .arg(i).arg(name, fixed(iA, 0)));
        }
        const double givenIz = ampacityOf(sMm2, isCu);
        const double tableS = sectionForAmpacity(std::max(iA, breakerA), isCu);
        const double recommendedS = tableS > 0.0 ? std::max(sMm2, tableS) : 0.0;
        const bool breakerCarriesLoad = iA <= breakerA + 1e-9;
        const bool givenOk = breakerCarriesLoad && breakerA <= givenIz + 1e-9;
        const bool upgraded = !givenOk && autoUpgrade && breakerCarriesLoad && recommendedS > sMm2 + 1e-9;
        const double effectiveS = upgraded ? recommendedS : sMm2;
        const double effectiveIz = ampacityOf(effectiveS, isCu);
        const bool coordinated = breakerCarriesLoad && breakerA <= effectiveIz + 1e-9;
        allCoordinated = allCoordinated && coordinated;

        const double factor = threePhase ? std::sqrt(3.0) : 2.0;
        const double dUResV = factor * iA * rhoFor(isCu, tempC) * lM / effectiveS * cosPhi;
        const double dUReactV = factor * iA * (x0 / 1000.0) * lM * sinPhi;
        const double dUV = dUResV + dUReactV;
        const double dUPct = dUV / uV * 100.0;
        const double hotPct = (factor * iA * rhoFor(isCu, kHotConductorC) * lM / effectiveS * cosPhi + dUReactV) / uV * 100.0;

        const QString recommendation = recommendedS > 0.0
            ? QStringLiteral("Рекомендуется сечение >= %1 мм2 (Iz=%2 А).").arg(compact(recommendedS), fixed(ampacityOf(recommendedS, isCu), 1))
            : QStringLiteral("Одного кабеля сечением до 185 мм2 недостаточно: нужны параллельные кабели или шинопровод.");
        const QString izText = effectiveIz > 0.0 ? QStringLiteral("%1 А").arg(fixed(effectiveIz, 1)) : QStringLiteral("нет в таблице");
        if (dUPct > maxDropPct) {
            addLimitViolation(r, QStringLiteral("Группа %1: потеря напряжения %2% превышает предел %3%.").arg(name, fixed(dUPct, 2), fixed(maxDropPct, 2)));
        } else if (!c.has("temp_c") && hotPct > maxDropPct) {
            r.warnings.append(QStringLiteral("Группа %1: потеря напряжения %2% при жиле 20 °C, но %3% при нагретой жиле 70 °C — выше предела %4%.")
                                  .arg(name, fixed(dUPct, 2), fixed(hotPct, 2), fixed(maxDropPct, 2)));
        }
        if (effectiveIz > 0.0 && iA > effectiveIz) {
            addLimitViolation(r, QStringLiteral("Группа %1: расчётный ток %2 А превышает ориентировочный длительно допустимый ток жилы %3 мм2 (%4 А).")
                                     .arg(name, fixed(iA, 2), compact(effectiveS), fixed(effectiveIz, 1)));
        }
        if (!breakerCarriesLoad) {
            addLimitViolation(r, QStringLiteral("Группа %1: номинал автомата %2 А меньше расчётного тока %3 А, условие Ib <= In не выполнено.")
                                     .arg(name, compact(breakerA), fixed(iA, 2)));
        }
        if (upgraded && coordinated) {
            r.warnings.append(QStringLiteral("Группа %1: сечение автоматически повышено с %2 до %3 мм2 (Iz=%4) для выполнения условия Ib(%5 А) <= In(%6 А) <= Iz.")
                                  .arg(name, compact(sMm2), compact(effectiveS), izText, fixed(iA, 2), compact(breakerA)));
        } else if (!coordinated) {
            addLimitViolation(r, QStringLiteral("Группа %1: нарушение координации защиты Ib <= In <= Iz (Ib=%2 А, In=%3 А, Iz(%4 мм2)=%5). %6")
                                     .arg(name, fixed(iA, 2), compact(breakerA), compact(effectiveS), izText, recommendation));
        }

        sumPInst += pKw;
        sumPCalc += pCalc;
        sumQCalc += qCalc;
        maxGroupDropPct = std::max(maxGroupDropPct, dUPct);

        QStringList assumed;
        for (const char* key : {"phases", "kd", "cos_phi", "U_v", "X0_ohm_per_km", "material", "mcb_a"}) {
            const bool fromPanel = (qstrcmp(key, "X0_ohm_per_km") == 0 && c.has("X0_ohm_per_km")) || (qstrcmp(key, "material") == 0 && c.has("material"));
            if (!has(key) && !fromPanel) {
                assumed.append(QString::fromLatin1(key));
            }
        }
        QJsonObject detail{
            {QStringLiteral("name"), name},
            {QStringLiteral("phases"), static_cast<int>(phases)},
            {QStringLiteral("material"), material},
            {QStringLiteral("U_v"), uV},
            {QStringLiteral("cos_phi"), cosPhi},
            {QStringLiteral("kd"), kd},
            {QStringLiteral("P_installed_kw"), roundDecimals(pKw, 2)},
            {QStringLiteral("P_calc_kw"), roundDecimals(pCalc, 2)},
            {QStringLiteral("Q_calc_kvar"), roundDecimals(qCalc, 2)},
            {QStringLiteral("I_a"), roundDecimals(iA, 2)},
            {QStringLiteral("S_mm2"), sMm2},
            {QStringLiteral("effective_S_mm2"), effectiveS},
            {QStringLiteral("L_m"), roundDecimals(lM, 2)},
            {QStringLiteral("dU_resistive_v"), roundDecimals(dUResV, 3)},
            {QStringLiteral("dU_reactive_v"), roundDecimals(dUReactV, 3)},
            {QStringLiteral("dU_v"), roundDecimals(dUV, 3)},
            {QStringLiteral("dU_percent"), roundDecimals(dUPct, 2)},
            {QStringLiteral("recommended_mcb_a"), breakerA},
            {QStringLiteral("cable_iz_a"), effectiveIz > 0.0 ? QJsonValue(roundDecimals(effectiveIz, 1)) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("recommended_s_mm2"), recommendedS > 0.0 ? QJsonValue(recommendedS) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("recommended_cable_iz_a"), recommendedS > 0.0 ? QJsonValue(roundDecimals(ampacityOf(recommendedS, isCu), 1)) : QJsonValue(QJsonValue::Null)},
            {QStringLiteral("ampacity_ok"), iA <= effectiveIz},
            {QStringLiteral("coordination_ok"), coordinated},
            {QStringLiteral("cable_upgraded"), upgraded},
            {QStringLiteral("drop_ok"), dUPct <= maxDropPct},
            {QStringLiteral("assumed_inputs"), QJsonArray::fromStringList(assumed)}
        };
        if (!c.has("temp_c")) {
            detail.insert(QStringLiteral("dU_percent_70c"), roundDecimals(hotPct, 2));
        }
        groupDetails.append(detail);

        if (threePhase) {
            loads.threePhaseP += pCalc;
            loads.threePhaseQ += qCalc;
        } else if (!threePhasePanel) {
            loads.pKw[0] += pCalc;
            loads.qKvar[0] += qCalc;
        } else if (has("phase")) {
            const int phase = phaseIndex(g.value(QStringLiteral("phase")).toString());
            if (phase < 0) {
                return c.outOfDomain(QStringLiteral("groups[%1].phase must be A, B or C (L1, L2, L3).").arg(i));
            }
            loads.pKw[static_cast<size_t>(phase)] += pCalc;
            loads.qKvar[static_cast<size_t>(phase)] += qCalc;
        } else {
            unassigned.push_back(SingleLoad{i, pCalc, qCalc});
        }
    }

    // Groups without a phase go to the least loaded phase, the largest first: the best balance a designer can expect.
    std::stable_sort(unassigned.begin(), unassigned.end(),
                     [](const SingleLoad& a, const SingleLoad& b) { return std::hypot(a.p, a.q) > std::hypot(b.p, b.q); });
    static const std::array<QString, 3> kPhaseNames = {QStringLiteral("A"), QStringLiteral("B"), QStringLiteral("C")};
    for (const SingleLoad& load : unassigned) {
        size_t best = 0;
        for (size_t k = 1; k < 3; ++k) {
            if (std::hypot(loads.pKw[k], loads.qKvar[k]) < std::hypot(loads.pKw[best], loads.qKvar[best]) - 1e-12) {
                best = k;
            }
        }
        loads.pKw[best] += load.p;
        loads.qKvar[best] += load.q;
        QJsonObject detail = groupDetails.at(load.index).toObject();
        detail.insert(QStringLiteral("assumed_phase"), kPhaseNames[best]);
        groupDetails[load.index] = detail;
    }

    const double panelP = sumPCalc * panelSim;
    const double panelQ = sumQCalc * panelSim;
    const double panelS = std::hypot(panelP, panelQ);
    const double cosWeighted = panelP / panelS;
    const double sinWeighted = std::sqrt(std::max(0.0, 1.0 - cosWeighted * cosWeighted));
    const double iBalanced = panelS * 1000.0 / (threePhasePanel ? std::sqrt(3.0) * panelUV : panelUV);
    std::array<double, 3> phaseA{{0.0, 0.0, 0.0}};
    const double threePhaseKva = std::sqrt(3.0) * panelUV / 1000.0;
    for (size_t k = 0; k < 3; ++k) {
        phaseA[k] = panelSim * std::hypot(loads.threePhaseP / threePhaseKva + loads.pKw[k] * 1000.0 / phaseV,
                                          loads.threePhaseQ / threePhaseKva + loads.qKvar[k] * 1000.0 / phaseV);
    }
    const double iMax = *std::max_element(phaseA.begin(), phaseA.end());
    const int mainBreakerA = pickBreakerRating(iMax);
    if (mainBreakerA <= 0) {
        return c.outOfDomain(QStringLiteral("No standard main breaker rating up to 6300 A covers the panel current %1 A with a 10% margin. Split the panel.").arg(fixed(iMax, 0)));
    }

    double feederDUPct = 0.0;
    QJsonObject feederDetails;
    if (hasFeeder) {
        const bool feederIsCu = readText(c.inputs, "feeder_material", panelMaterial) == QLatin1String("cu");
        const double zPerPhase = feederLM * (rhoFor(feederIsCu, tempC) / feederSMm2 * cosWeighted + feederX0 / 1000.0 * sinWeighted);
        // Drop of a phase = its own conductor plus the neutral, whose current is the vector sum of the phases.
        double worstCurrent = 2.0 * iMax;
        if (threePhasePanel) {
            const double sum = std::accumulate(phaseA.begin(), phaseA.end(), 0.0);
            worstCurrent = 2.5 * iMax - 0.5 * sum;
        }
        const double referenceV = threePhasePanel ? panelUV / std::sqrt(3.0) : panelUV;
        feederDUPct = worstCurrent * zPerPhase / referenceV * 100.0;
        const double feederIz = ampacityOf(feederSMm2, feederIsCu);
        const double tableS = sectionForAmpacity(std::max(iMax, static_cast<double>(mainBreakerA)), feederIsCu);
        const double recommendedS = tableS > 0.0 ? std::max(feederSMm2, tableS) : 0.0;
        const bool feederOk = mainBreakerA <= feederIz + 1e-9;
        if (!feederOk) {
            addLimitViolation(r, QStringLiteral("Вводной кабель: нарушение координации Ib(%1 А) <= In(%2 А) <= Iz(%3 мм2=%4). %5")
                                     .arg(fixed(iMax, 2)).arg(mainBreakerA)
                                     .arg(compact(feederSMm2),
                                          feederIz > 0.0 ? QStringLiteral("%1 А").arg(fixed(feederIz, 1)) : QStringLiteral("нет в таблице"),
                                          recommendedS > 0.0 ? QStringLiteral("Рекомендуется сечение >= %1 мм2.").arg(compact(recommendedS))
                                                             : QStringLiteral("Одного кабеля сечением до 185 мм2 недостаточно: нужны параллельные кабели или шинопровод.")));
        }
        feederDetails.insert(QStringLiteral("feeder_coordination_ok"), feederOk);
        feederDetails.insert(QStringLiteral("feeder_iz_a"), feederIz > 0.0 ? QJsonValue(roundDecimals(feederIz, 1)) : QJsonValue(QJsonValue::Null));
        feederDetails.insert(QStringLiteral("recommended_feeder_s_mm2"), recommendedS > 0.0 ? QJsonValue(recommendedS) : QJsonValue(QJsonValue::Null));
    }
    const double totalWorstDrop = feederDUPct + maxGroupDropPct;
    if (totalWorstDrop > maxDropPct && maxGroupDropPct <= maxDropPct) {
        addLimitViolation(r, QStringLiteral("Суммарное падение напряжения (питающая линия + группа) %1% превышает %2%.")
                                 .arg(fixed(totalWorstDrop, 2), fixed(maxDropPct, 2)));
    }

    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"panel_simultaneity", panelSim, "1", "profile_default"}, {"panel_U_v", panelUV, "V", "profile_default"},
        {"panel_phases", panelPhases, "1"}, {"max_voltage_drop_pct", maxDropPct, "%", "profile_default"},
        {"X0_ohm_per_km", defaultX0, "Ohm/km"}, {"temp_c", tempC, "C"}});
    setOutput(r, "P_installed_kw", roundDecimals(sumPInst, 2), "kW");
    setOutput(r, "P_calc_kw", roundDecimals(panelP, 2), "kW");
    setOutput(r, "Q_calc_kvar", roundDecimals(panelQ, 2), "kvar");
    setOutput(r, "S_calc_kva", roundDecimals(panelS, 2), "kVA");
    setOutput(r, "cos_phi_weighted", roundDecimals(cosWeighted, 3), "1");
    if (threePhasePanel) {
        setOutput(r, "I_panel_3ph_a", roundDecimals(iBalanced, 2), "A");
    }
    setOutput(r, "I_max_phase_a", roundDecimals(iMax, 2), "A");
    setOutput(r, "max_group_dU_percent", roundDecimals(maxGroupDropPct, 2), "%");
    setOutput(r, "feeder_dU_percent", roundDecimals(feederDUPct, 2), "%");
    setOutput(r, "total_worst_dU_percent", roundDecimals(totalWorstDrop, 2), "%");
    setOutput(r, "group_count", static_cast<double>(groups.size()), "pcs");
    setOutput(r, "recommended_main_mcb_a", static_cast<double>(mainBreakerA), "A");
    r.details = QJsonObject{
        {QStringLiteral("groups"), groupDetails},
        {QStringLiteral("all_groups_coordinated_ok"), allCoordinated},
        {QStringLiteral("temp_c"), tempC},
        {QStringLiteral("X0_ohm_per_km"), defaultX0},
        {QStringLiteral("ampacity_source"), ampacitySource()},
        {QStringLiteral("phase_distribution"), unassigned.empty() ? QStringLiteral("as_given") : QStringLiteral("assumed_balanced")}
    };
    if (threePhasePanel) {
        r.details.insert(QStringLiteral("phase_currents_a"),
                         QJsonArray{roundDecimals(phaseA[0], 2), roundDecimals(phaseA[1], 2), roundDecimals(phaseA[2], 2)});
    }
    for (auto it = feederDetails.constBegin(); it != feederDetails.constEnd(); ++it) {
        r.details.insert(it.key(), it.value());
    }
    return r;
}

AiCalcResult shortCircuit(const Call& c)
{
    QStringList missing;
    if (!c.has("L_m")) missing.append(QStringLiteral("L_m|L_mm"));
    if (!c.has("S_mm2")) missing.append(QStringLiteral("S_mm2"));
    if (!missing.isEmpty()) {
        return c.incomplete(missing);
    }
    const double lM = c.number("L_m", 0.0);
    const double sPhase = c.number("S_mm2", 0.0);
    const double sPe = c.number("S_pe_mm2", sPhase);
    const double uLine = c.has("U_line_v") ? c.number("U_line_v", 0.0)
                       : c.has("U_phase_v") ? c.number("U_phase_v", 0.0) * std::sqrt(3.0) : c.profile.threePhaseVoltageV;
    const double uPhase = c.number("U_phase_v", phaseVoltageFor(uLine));
    const double x0Km = c.number("X0_ohm_per_km", 0.08);
    const double tempC = c.number("temp_c", 20.0);
    const double tripTempC = c.number("temp_c", kHotConductorC);
    const double cFactor = c.number("c_factor", 0.95);
    const double mcbA = c.number("mcb_a", 0.0);
    const QString curve = c.inputs.value(QStringLiteral("mcb_curve")).toString(QStringLiteral("C"));
    const double kMag = curve == QLatin1String("B") ? 5.0 : (curve == QLatin1String("D") ? 20.0 : 10.0);
    const QString material = readText(c.inputs, "material", QStringLiteral("cu"));
    const bool phaseIsCu = material == QLatin1String("cu");
    const bool peIsCu = readText(c.inputs, "pe_material", material) == QLatin1String("cu");
    const double alphaPh = c.number("alpha_per_k", phaseIsCu ? kAlphaCu : kAlphaAl);
    const double alphaPe = c.number("alpha_per_k", peIsCu ? kAlphaCu : kAlphaAl);
    if (lM <= 0.0 || sPhase <= 0.0 || sPe <= 0.0 || uPhase <= 0.0 || uLine <= 0.0 || x0Km < 0.0 || tempC < -40.0 || tempC > 250.0
        || cFactor <= 0.5 || cFactor > 1.2 || alphaPh < 0.0 || alphaPh > 0.01) {
        return c.outOfDomain(QStringLiteral("Inputs out of domain: require L_m, S_mm2, S_pe_mm2, U_phase_v, U_line_v > 0, X0_ohm_per_km >= 0, temp_c in [-40, 250], c_factor in (0.5, 1.2], alpha_per_k in [0, 0.01]."));
    }
    if (c.has("U_line_v") && c.has("U_phase_v") && differ(uPhase * std::sqrt(3.0), uLine, 0.05)) {
        return c.fail(AiCalcStatus::ContradictoryInputs,
                      QStringLiteral("Contradictory U_phase_v (%1 V) and U_line_v (%2 V): a star network has U_line = 1.73 U_phase.").arg(compact(uPhase), compact(uLine)));
    }

    QStringList warnings;
    double rSysOhm = 0.015, xSysOhm = 0.025;
    QString sourceMode = QStringLiteral("default_upstream_impedance");
    const bool explicitSource = c.has("r_sys_mohm") && c.has("x_sys_mohm");
    if (c.has("transformer_kva")) {
        const double kva = c.number("transformer_kva", 0.0);
        const double ukPct = c.number("transformer_uk_pct", 4.5);
        if (kva <= 0.0 || ukPct <= 0.0 || ukPct > 20.0) {
            return c.outOfDomain(QStringLiteral("transformer_kva must be > 0 and transformer_uk_pct in (0, 20]."));
        }
        const QString connection = readText(c.inputs, "transformer_connection").remove(QLatin1Char('/')).remove(QLatin1Char('-')).remove(QLatin1Char(' '));
        const bool starStar = connection.startsWith(QStringLiteral("yy")) || connection.startsWith(QStringLiteral("уу")) || connection.startsWith(QStringLiteral("ystar"));
        const bool lowZeroSequence = connection.startsWith(QStringLiteral("dy")) || connection.startsWith(QStringLiteral("δy")) || connection.startsWith(QStringLiteral("δу"))
                                  || connection.startsWith(QStringLiteral("ду")) || connection.startsWith(QStringLiteral("yz")) || connection.startsWith(QStringLiteral("уz"));
        if (!explicitSource && starStar) {
            return c.outOfDomain(QStringLiteral("A Y/Yn transformer has a zero-sequence impedance several times higher than uk gives, so I_k1 cannot be found from transformer_uk_pct. Pass the loop impedance of the transformer as r_sys_mohm and x_sys_mohm."));
        }
        if (!connection.isEmpty() && !starStar && !lowZeroSequence) {
            return c.outOfDomain(QStringLiteral("Unsupported transformer_connection '%1' (expected D/yn, Y/zn or Y/yn).").arg(readText(c.inputs, "transformer_connection")));
        }
        if (!explicitSource && connection.isEmpty()) {
            warnings.append(QStringLiteral("Принят трансформатор со схемой Δ/Yн или Y/Zн. У Y/Yн ток однофазного КЗ в несколько раз меньше; задайте transformer_connection."));
        }
        const double zTr = ukPct / 100.0 * uLine * uLine / (kva * 1000.0);
        rSysOhm = zTr * 0.30;
        xSysOhm = zTr * std::sqrt(1.0 - 0.30 * 0.30);
        sourceMode = QStringLiteral("transformer_uk");
    }
    if (c.has("r_sys_mohm") || c.has("x_sys_mohm")) {
        if (c.number("r_sys_mohm", 0.0) < 0.0 || c.number("x_sys_mohm", 0.0) < 0.0) {
            return c.outOfDomain(QStringLiteral("r_sys_mohm and x_sys_mohm must be >= 0."));
        }
        rSysOhm = c.number("r_sys_mohm", rSysOhm * 1000.0) / 1000.0;
        xSysOhm = c.number("x_sys_mohm", xSysOhm * 1000.0) / 1000.0;
        if (!explicitSource) {
            warnings.append(QStringLiteral("Задана только одна составляющая сопротивления питающей сети; принято %1 + j%2 мОм.")
                                .arg(compact(rSysOhm * 1000.0), compact(xSysOhm * 1000.0)));
        }
        sourceMode = QStringLiteral("explicit_system_impedance");
    } else if (!c.has("transformer_kva")) {
        warnings.append(QStringLiteral("Сопротивление питающей сети не задано, принято 15 + j25 мОм. Токи КЗ ориентировочные: задайте transformer_kva или r_sys_mohm и x_sys_mohm."));
    }

    const double xCable = x0Km / 1000.0 * lM;
    const auto loopAt = [&](double conductorC) {
        const double rPhase = rhoAt(conductorRho(c.profile, phaseIsCu), alphaPh, conductorC) * lM / sPhase;
        const double rPe = rhoAt(conductorRho(c.profile, peIsCu), alphaPe, conductorC) * lM / sPe;
        return std::array<double, 2>{{rSysOhm + rPhase + rPe, rPhase}};
    };
    const std::array<double, 2> loop = loopAt(tempC);
    const double xLoop = xSysOhm + 2.0 * xCable;
    const double zLoop = std::hypot(loop[0], xLoop);
    const double iK1A = cFactor * uPhase / zLoop;
    const double iK1MinA = cFactor * uPhase / std::hypot(loopAt(tripTempC)[0], xLoop);
    const double iK3A = 1.05 * uLine / (std::sqrt(3.0) * std::hypot(rSysOhm + loop[1], xSysOhm + xCable));

    AiCalcResult r = okResult(c.meta, c.profile, true);
    r.warnings = warnings;
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"L_m", lM, "m"}, {"S_mm2", sPhase, "mm2"}, {"S_pe_mm2", sPe, "mm2"},
        {"U_phase_v", uPhase, "V", c.has("U_line_v") ? "derived" : "profile_default"},
        {"U_line_v", uLine, "V", c.has("U_phase_v") ? "derived" : "profile_default"},
        {"X0_ohm_per_km", x0Km, "Ohm/km"}, {"temp_c", tempC, "C"}, {"c_factor", cFactor, "1"},
        {"r_sys_mohm", roundDecimals(rSysOhm * 1000.0, 3), "mOhm", c.has("transformer_kva") ? "derived" : "assumption"},
        {"x_sys_mohm", roundDecimals(xSysOhm * 1000.0, 3), "mOhm", c.has("transformer_kva") ? "derived" : "assumption"}});
    if (c.has("transformer_kva")) {
        r.resolvedInputs += describeInputs(c.inputs, c.sources, {
            {"transformer_kva", c.number("transformer_kva", 0.0), "kVA"}, {"transformer_uk_pct", c.number("transformer_uk_pct", 4.5), "%"}});
    }
    setOutput(r, "R_loop_ohm", roundDecimals(loop[0], 4), "Ohm");
    setOutput(r, "X_loop_ohm", roundDecimals(xLoop, 4), "Ohm");
    setOutput(r, "Z_loop_ohm", roundDecimals(zLoop, 4), "Ohm");
    setOutput(r, "I_k1_a", roundDecimals(iK1A, 1), "A");
    setOutput(r, "I_k1_min_a", roundDecimals(iK1MinA, 1), "A");
    setOutput(r, "I_k3_a", roundDecimals(iK3A, 1), "A");
    r.details = QJsonObject{
        {QStringLiteral("source_impedance_mode"), sourceMode},
        {QStringLiteral("r_sys_ohm"), roundDecimals(rSysOhm, 4)},
        {QStringLiteral("x_sys_ohm"), roundDecimals(xSysOhm, 4)},
        {QStringLiteral("mcb_curve"), curve},
        {QStringLiteral("mcb_curve_assumed"), !c.has("mcb_curve")},
        {QStringLiteral("conductor_temp_c"), tempC},
        {QStringLiteral("trip_check_temp_c"), tripTempC}
    };
    if (mcbA > 0.0) {
        const double tripCurrentA = kMag * mcbA;
        const double minRequiredA = 1.1 * tripCurrentA;
        const bool tripOk = iK1MinA >= minRequiredA;
        setOutput(r, "trip_current_a", roundDecimals(tripCurrentA, 1), "A");
        setOutput(r, "trip_ratio", roundDecimals(iK1MinA / mcbA, 2), "1");
        r.details.insert(QStringLiteral("mcb_a"), mcbA);
        r.details.insert(QStringLiteral("instantaneous_trip_ok"), tripOk);
        r.details.insert(QStringLiteral("min_required_ik1_a"), roundDecimals(minRequiredA, 1));
        if (!tripOk) {
            addLimitViolation(r, QStringLiteral("Ток однофазного КЗ Ik1=%1 А (жила %2 °C) недостаточен для гарантированного срабатывания электромагнитного расцепителя %3%4 (нужно >= %5 А).")
                                     .arg(fixed(iK1MinA, 1), compact(tripTempC), curve, compact(mcbA), fixed(minRequiredA, 1)));
        }
    }
    return r;
}

struct WaterPoint { double tempC; double rho; double nu; };

// Saturated water, IAPWS-95 density and IAPWS 2008 viscosity.
constexpr std::array<WaterPoint, 18> kWater = {{
    {0.0, 999.8, 1.792e-6}, {5.0, 1000.0, 1.518e-6}, {10.0, 999.7, 1.306e-6}, {15.0, 999.1, 1.139e-6}, {20.0, 998.2, 1.003e-6},
    {30.0, 995.6, 0.801e-6}, {40.0, 992.2, 0.658e-6}, {50.0, 988.0, 0.553e-6}, {60.0, 983.2, 0.474e-6}, {70.0, 977.8, 0.413e-6},
    {80.0, 971.8, 0.364e-6}, {90.0, 965.3, 0.325e-6}, {100.0, 958.4, 0.294e-6}, {110.0, 951.0, 0.268e-6}, {120.0, 943.1, 0.246e-6},
    {130.0, 934.8, 0.228e-6}, {140.0, 926.1, 0.212e-6}, {150.0, 917.0, 0.199e-6}
}};

WaterPoint waterAt(double tempC)
{
    size_t i = 0;
    while (i + 2 < kWater.size() && tempC > kWater[i + 1].tempC) {
        ++i;
    }
    const WaterPoint& a = kWater[i];
    const WaterPoint& b = kWater[i + 1];
    const double f = (tempC - a.tempC) / (b.tempC - a.tempC);
    return WaterPoint{tempC, a.rho + f * (b.rho - a.rho), a.nu + f * (b.nu - a.nu)};
}

// Outer diameter and wall; the bore follows from them.
struct PipeSize { int dn; double outerMm; double wallMm; };

// GOST 3262-75, ordinary series, up to DN150; GOST 10704-91 with the walls usual for heating networks above.
const std::vector<PipeSize> kSteelPipes = {
    {15, 21.3, 2.8}, {20, 26.8, 2.8}, {25, 33.5, 3.2}, {32, 42.3, 3.2}, {40, 48.0, 3.5}, {50, 60.0, 3.5}, {65, 75.5, 4.0}, {80, 88.5, 4.0},
    {100, 114.0, 4.5}, {125, 140.0, 4.5}, {150, 165.0, 4.5}, {200, 219.0, 6.0}, {250, 273.0, 7.0}, {300, 325.0, 8.0}, {400, 426.0, 9.0}, {500, 530.0, 9.0}
};
// ISO 4065, SDR 7.4 (PN 20); dn is the outer diameter.
const std::vector<PipeSize> kPolymerPipes = {
    {16, 16.0, 2.2}, {20, 20.0, 2.8}, {25, 25.0, 3.5}, {32, 32.0, 4.4}, {40, 40.0, 5.5}, {50, 50.0, 6.9}, {63, 63.0, 8.6}, {75, 75.0, 10.3},
    {90, 90.0, 12.3}, {110, 110.0, 15.1}, {125, 125.0, 17.1}, {160, 160.0, 21.9}, {200, 200.0, 27.4}, {250, 250.0, 34.2}, {315, 315.0, 43.1}, {400, 400.0, 54.7}
};
// EN 1057.
const std::vector<PipeSize> kCopperPipes = {
    {12, 15.0, 1.0}, {15, 18.0, 1.0}, {20, 22.0, 1.0}, {25, 28.0, 1.5}, {32, 35.0, 1.5}, {40, 42.0, 1.5}, {50, 54.0, 2.0}, {65, 76.1, 2.0}, {80, 88.9, 2.0}, {100, 108.0, 2.5}
};

AiCalcResult hydraulicSizing(const Call& c)
{
    if (!c.has("L_m")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Missing required pipe length L_m or L_mm."), {QStringLiteral("L_m|L_mm")});
    }
    const double lM = c.number("L_m", 0.0);
    if (lM <= 0.0) {
        return c.outOfDomain(QStringLiteral("Pipe length L_m must be > 0."));
    }
    const QString sysKind = readText(c.inputs, "system_kind", QStringLiteral("heating"));
    const bool isHeating = sysKind == QLatin1String("heating") || sysKind == QLatin1String("hvac");
    if (!isHeating && sysKind != QLatin1String("cold_water") && sysKind != QLatin1String("hot_water") && sysKind != QLatin1String("water")) {
        return c.outOfDomain(QStringLiteral("Unsupported system_kind '%1' (expected heating, hvac, cold_water, hot_water, or water).").arg(sysKind));
    }
    const double fluidTempC = c.number("fluid_temp_c", isHeating ? 70.0 : (sysKind == QLatin1String("hot_water") ? 60.0 : 15.0));
    if (fluidTempC <= 0.0 || fluidTempC > 150.0) {
        return c.outOfDomain(QStringLiteral("fluid_temp_c must be within (0, 150] C."));
    }
    const WaterPoint water = waterAt(fluidTempC);

    if (c.has("Q_kw") && !c.has("delta_t_k")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Thermal load Q_kw requires coolant temperature drop delta_t_k."), {QStringLiteral("delta_t_k")});
    }
    struct Flow { const char* key; double m3s; };
    std::vector<Flow> flows;
    if (c.has("Q_ls")) flows.push_back(Flow{"Q_ls", c.number("Q_ls", 0.0) / 1000.0});
    if (c.has("Q_m3h")) flows.push_back(Flow{"Q_m3h", c.number("Q_m3h", 0.0) / 3600.0});
    if (c.has("Q_kw")) {
        const double deltaTK = c.number("delta_t_k", 0.0);
        flows.push_back(Flow{"Q_kw", deltaTK > 0.0 ? c.number("Q_kw", 0.0) / (4.187 * deltaTK) / water.rho : 0.0});
    }
    if (flows.empty()) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Missing flow rate: provide Q_ls, Q_m3h, or Q_kw + delta_t_k."),
                      {QStringLiteral("Q_ls|Q_m3h|Q_kw+delta_t_k")});
    }
    for (const Flow& flow : flows) {
        if (flow.m3s <= 0.0) {
            return c.outOfDomain(QStringLiteral("Flow rate, thermal load, and delta_t_k must be > 0."));
        }
        if (differ(flow.m3s, flows.front().m3s, 0.03)) {
            return c.fail(AiCalcStatus::ContradictoryInputs,
                          QStringLiteral("Contradictory flows: %1 gives %2 l/s, %3 gives %4 l/s.")
                              .arg(QLatin1String(flows.front().key), compact(flows.front().m3s * 1000.0), QLatin1String(flow.key), compact(flow.m3s * 1000.0)));
        }
    }
    const double qM3s = flows.front().m3s;

    const QString pipeMat = readText(c.inputs, "pipe_material", QStringLiteral("steel"));
    double defaultRough = 0.01;
    const std::vector<PipeSize>* catalog = nullptr;
    QString standard;
    if (pipeMat == QLatin1String("steel") || pipeMat == QStringLiteral("сталь") || pipeMat == QLatin1String("galvanized") || pipeMat == QStringLiteral("оцинкованная")) {
        const bool zinc = pipeMat == QLatin1String("galvanized") || pipeMat == QStringLiteral("оцинкованная");
        defaultRough = zinc ? 0.5 : 0.2;
        catalog = &kSteelPipes;
        standard = QStringLiteral("ГОСТ 3262-75 (обыкновенные) до DN150, ГОСТ 10704-91 от DN200");
    } else if (pipeMat == QLatin1String("ppr") || pipeMat == QLatin1String("pex") || pipeMat == QLatin1String("plastic") || pipeMat == QLatin1String("polypropylene")) {
        catalog = &kPolymerPipes;
        standard = QStringLiteral("SDR 7.4 (ISO 4065), DN = наружный диаметр");
    } else if (pipeMat == QLatin1String("cu") || pipeMat == QLatin1String("copper") || pipeMat == QStringLiteral("медь")) {
        catalog = &kCopperPipes;
        standard = QStringLiteral("EN 1057");
    } else {
        return c.outOfDomain(QStringLiteral("Unsupported pipe_material '%1'.").arg(pipeMat));
    }

    const double roughnessMm = c.number("roughness_mm", defaultRough);
    const double maxV = c.number("max_velocity_ms", isHeating ? 1.2 : 1.5);
    const double maxUnitLoss = c.number("max_unit_head_loss_pa_m", 250.0);
    const double localFactor = c.number("local_loss_factor", 0.30);
    if (roughnessMm < 0.0 || roughnessMm > 10.0 || maxV <= 0.0 || maxV > 5.0 || maxUnitLoss <= 0.0 || localFactor < 0.0 || localFactor > 5.0) {
        return c.outOfDomain(QStringLiteral("Hydraulic limits out of domain (roughness_mm, max_velocity_ms in (0,5], max_unit_head_loss_pa_m > 0, local_loss_factor in [0,5])."));
    }

    struct PipeState { double vel; double re; double lambda; double unitLoss; };
    const auto evaluate = [&](const PipeSize& pipe) {
        const double dM = (pipe.outerMm - 2.0 * pipe.wallMm) / 1000.0;
        PipeState s{};
        s.vel = qM3s / (kPi * dM * dM * 0.25);
        s.re = s.vel * dM / water.nu;
        s.lambda = s.re < 2320.0 ? 64.0 / s.re : 0.11 * std::pow(roughnessMm / 1000.0 / dM + 68.0 / s.re, 0.25);
        s.unitLoss = s.lambda / dM * water.rho * s.vel * s.vel * 0.5;
        return s;
    };

    const PipeSize* chosen = nullptr;
    if (c.has("fixed_dn_mm")) {
        const double fixedDn = c.number("fixed_dn_mm", 0.0);
        for (const PipeSize& pipe : *catalog) {
            if (static_cast<double>(pipe.dn) == fixedDn) {
                chosen = &pipe;
            }
        }
        if (!chosen) {
            QStringList available;
            for (const PipeSize& pipe : *catalog) {
                available.append(QString::number(pipe.dn));
            }
            return c.outOfDomain(QStringLiteral("Requested DN%1 is outside the catalog for %2 (%3).").arg(compact(fixedDn), pipeMat, available.join(QStringLiteral(", "))));
        }
    } else {
        for (const PipeSize& pipe : *catalog) {
            const PipeState s = evaluate(pipe);
            if (s.vel <= maxV && s.unitLoss <= maxUnitLoss) {
                chosen = &pipe;
                break;
            }
        }
        if (!chosen) {
            return c.outOfDomain(QStringLiteral("Flow exceeds largest catalog pipe DN%1 within max_velocity_ms (%2 m/s) and max_unit_head_loss_pa_m (%3 Pa/m).")
                                     .arg(catalog->back().dn).arg(fixed(maxV, 2), fixed(maxUnitLoss, 1)));
        }
    }
    const PipeState s = evaluate(*chosen);
    const double totalLossPa = s.unitLoss * lM * (1.0 + localFactor);

    AiCalcResult r = okResult(c.meta, c.profile, false);
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"L_m", lM, "m"}, {"Q_ls", qM3s * 1000.0, "l/s", "derived"}, {"fluid_temp_c", fluidTempC, "C"}, {"roughness_mm", roughnessMm, "mm"},
        {"max_velocity_ms", maxV, "m/s", "profile_default"}, {"max_unit_head_loss_pa_m", maxUnitLoss, "Pa/m", "profile_default"},
        {"local_loss_factor", localFactor, "1"}});
    setOutput(r, "selected_dn_mm", chosen->dn, "mm");
    setOutput(r, "d_inner_mm", roundDecimals(chosen->outerMm - 2.0 * chosen->wallMm, 1), "mm");
    setOutput(r, "flow_m3h", roundDecimals(qM3s * 3600.0, 3), "m3/h");
    setOutput(r, "flow_ls", roundDecimals(qM3s * 1000.0, 3), "l/s");
    setOutput(r, "velocity_ms", roundDecimals(s.vel, 3), "m/s");
    setOutput(r, "reynolds", roundDecimals(s.re, 0), "1");
    setOutput(r, "friction_factor", roundDecimals(s.lambda, 4), "1");
    setOutput(r, "unit_head_loss_pa_m", roundDecimals(s.unitLoss, 2), "Pa/m");
    setOutput(r, "total_head_loss_kpa", roundDecimals(totalLossPa / 1000.0, 2), "kPa");
    setOutput(r, "head_loss_m", roundDecimals(totalLossPa / (water.rho * 9.80665), 2), "m");
    if (s.vel > maxV) {
        addLimitViolation(r, QStringLiteral("Скорость %1 м/с превышает допустимую %2 м/с для принятого диаметра DN%3.").arg(fixed(s.vel, 3), fixed(maxV, 2)).arg(chosen->dn));
    }
    if (s.unitLoss > maxUnitLoss) {
        addLimitViolation(r, QStringLiteral("Удельные потери %1 Па/м превышают предел %2 Па/м для DN%3.").arg(fixed(s.unitLoss, 1), fixed(maxUnitLoss, 1)).arg(chosen->dn));
    }
    if (c.has("local_loss_factor") && localFactor >= 1.0) {
        r.warnings.append(QStringLiteral("local_loss_factor для труб — добавка к потерям по длине: %1 даёт потери ×%2. Если имелся в виду множитель, задайте %3.")
                              .arg(compact(localFactor), compact(1.0 + localFactor), compact(localFactor - 1.0)));
    }
    r.details = QJsonObject{
        {QStringLiteral("system_kind"), sysKind},
        {QStringLiteral("pipe_material"), pipeMat},
        {QStringLiteral("pipe_standard"), standard},
        {QStringLiteral("pipe_size"), QStringLiteral("%1x%2").arg(compact(chosen->outerMm), compact(chosen->wallMm))},
        {QStringLiteral("roughness_mm"), roughnessMm},
        {QStringLiteral("fluid_temp_c"), fluidTempC},
        {QStringLiteral("density_kg_m3"), roundDecimals(water.rho, 1)},
        {QStringLiteral("local_loss_factor"), localFactor}
    };
    return r;
}

// VSN 353-86: unified outer sizes of round and rectangular ducts.
constexpr std::array<int, 22> kRoundDucts = {
    100, 125, 160, 200, 250, 315, 355, 400, 450, 500, 560, 630, 710, 800, 900, 1000, 1120, 1250, 1400, 1600, 1800, 2000
};
struct RectDuct { int h; int w; };
constexpr std::array<RectDuct, 33> kRectDucts = {{
    {100, 150}, {150, 150}, {150, 250}, {150, 300}, {250, 250}, {250, 300}, {250, 400}, {250, 500}, {400, 400}, {400, 500}, {400, 600}, {400, 800},
    {500, 500}, {500, 600}, {500, 800}, {500, 1000}, {600, 600}, {600, 800}, {600, 1000}, {600, 1250}, {800, 800}, {800, 1000}, {800, 1250}, {800, 1600},
    {1000, 1000}, {1000, 1250}, {1000, 1600}, {1000, 2000}, {1250, 1250}, {1250, 1600}, {1250, 2000}, {1600, 1600}, {1600, 2000}
}};

AiCalcResult ductSizing(const Call& c)
{
    QStringList missing;
    if (!c.has("L_m")) missing.append(QStringLiteral("L_m|L_mm"));
    if (!c.has("Q_m3h")) missing.append(QStringLiteral("Q_m3h|Q_m3s|Q_ls"));
    if (!missing.isEmpty()) {
        return c.incomplete(missing);
    }
    const double lM = c.number("L_m", 0.0);
    const double flowM3s = c.number("Q_m3h", 0.0) / 3600.0;
    if (lM <= 0.0 || flowM3s <= 0.0) {
        return c.outOfDomain(QStringLiteral("Duct length L_m and airflow must be > 0."));
    }
    const bool hasSides = c.has("fixed_width_mm") || c.has("fixed_height_mm");
    const bool hasDiameter = c.has("fixed_diameter_mm");
    const QString shape = readText(c.inputs, "shape", hasSides ? QStringLiteral("rectangular") : QStringLiteral("round"));
    const bool isRound = shape == QLatin1String("round") || shape == QLatin1String("circular") || shape == QStringLiteral("круглый");
    if (!isRound && shape != QLatin1String("rectangular") && shape != QLatin1String("rect") && shape != QStringLiteral("прямоугольный")) {
        return c.outOfDomain(QStringLiteral("Unsupported duct shape '%1' (expected round or rectangular).").arg(shape));
    }
    if ((isRound && hasSides) || (!isRound && hasDiameter)) {
        return c.fail(AiCalcStatus::ContradictoryInputs,
                      QStringLiteral("A %1 duct cannot take %2.").arg(isRound ? QStringLiteral("round") : QStringLiteral("rectangular"),
                                                                     isRound ? QStringLiteral("fixed_width_mm/fixed_height_mm") : QStringLiteral("fixed_diameter_mm")));
    }
    if (hasSides && c.has("fixed_width_mm") != c.has("fixed_height_mm")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Rectangular fixed duct requires both fixed_width_mm and fixed_height_mm."),
                      {c.has("fixed_width_mm") ? QStringLiteral("fixed_height_mm") : QStringLiteral("fixed_width_mm")});
    }
    const double maxVel = c.number("max_velocity_ms", 6.0);
    const double maxUnitLoss = c.number("max_unit_loss_pa_m", 1.5);
    const double roughnessMm = c.number("roughness_mm", 0.1);
    const double airTempC = c.number("air_temp_c", 20.0);
    const double localFactor = c.number("local_loss_factor", c.has("zeta_local") ? 1.0 : 1.3);
    const double zetaLocal = c.number("zeta_local", 0.0);
    const double aspectRatio = c.number("aspect_ratio", 1.5);
    if (maxVel <= 0.0 || maxVel > 30.0 || maxUnitLoss <= 0.0 || roughnessMm < 0.0 || roughnessMm > 10.0 || airTempC < -40.0 || airTempC > 200.0
        || localFactor < 1.0 || localFactor > 10.0 || zetaLocal < 0.0 || aspectRatio < 1.0 || aspectRatio > 6.0) {
        return c.outOfDomain(QStringLiteral("Require max_velocity_ms in (0,30], max_unit_loss_pa_m > 0, roughness_mm in [0,10], air_temp_c in [-40,200], local_loss_factor in [1,10] (a multiplier), zeta_local >= 0, aspect_ratio in [1,6]."));
    }

    // Dry air: ideal gas density, Sutherland viscosity.
    const double tempK = 273.15 + airTempC;
    const double rhoAir = 353.0 / tempK;
    const double nuAir = 1.716e-5 * std::pow(tempK / 273.15, 1.5) * (273.15 + 110.4) / (tempK + 110.4) / rhoAir;

    struct DuctState { double widthMm; double heightMm; double areaM2; double dhM; double v; double re; double lambda; double unitLoss; double pd; };
    const auto evaluate = [&](double widthMm, double heightMm) { // heightMm = 0: a round duct of diameter widthMm
        DuctState d{};
        d.widthMm = widthMm;
        d.heightMm = heightMm;
        const double a = widthMm / 1000.0, b = heightMm / 1000.0;
        d.areaM2 = heightMm > 0.0 ? a * b : kPi * a * a * 0.25;
        d.dhM = heightMm > 0.0 ? 2.0 * a * b / (a + b) : a;
        d.v = flowM3s / d.areaM2;
        d.re = d.v * d.dhM / nuAir;
        d.lambda = d.re < 2300.0 ? 64.0 / d.re : 0.11 * std::pow(roughnessMm / 1000.0 / d.dhM + 68.0 / d.re, 0.25);
        d.pd = 0.5 * rhoAir * d.v * d.v;
        d.unitLoss = d.lambda / d.dhM * d.pd;
        return d;
    };
    const auto fits = [&](const DuctState& d) { return d.v <= maxVel && d.unitLoss <= maxUnitLoss; };

    DuctState selected{};
    bool standardSize = true;
    if (hasDiameter || hasSides) {
        const double w = hasDiameter ? c.number("fixed_diameter_mm", 0.0) : c.number("fixed_width_mm", 0.0);
        const double h = hasDiameter ? 0.0 : c.number("fixed_height_mm", 0.0);
        if (w <= 0.0 || (hasSides && h <= 0.0)) {
            return c.outOfDomain(QStringLiteral("Fixed duct dimensions must be > 0."));
        }
        selected = evaluate(w, h);
        standardSize = false;
    } else if (isRound) {
        for (int diameter : kRoundDucts) {
            selected = evaluate(diameter, 0.0);
            if (fits(selected)) {
                break;
            }
        }
    } else {
        selected = evaluate(kRectDucts.back().w, kRectDucts.back().h);
        for (const RectDuct& size : kRectDucts) {
            if (static_cast<double>(size.w) / size.h > aspectRatio * 1.25 + 1e-6) {
                continue;
            }
            const DuctState d = evaluate(size.w, size.h);
            if (fits(d) && (!fits(selected) || d.areaM2 < selected.areaM2)) {
                selected = d;
            }
        }
    }
    const bool constraintsMet = fits(selected);
    const double frictionLossPa = selected.unitLoss * lM;
    const double localLossPa = frictionLossPa * (localFactor - 1.0) + zetaLocal * selected.pd;

    AiCalcResult r = okResult(c.meta, c.profile, false);
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"Q_m3h", flowM3s * 3600.0, "m3/h"}, {"L_m", lM, "m"}, {"air_temp_c", airTempC, "C"}, {"roughness_mm", roughnessMm, "mm"},
        {"max_velocity_ms", maxVel, "m/s"}, {"max_unit_loss_pa_m", maxUnitLoss, "Pa/m"}, {"local_loss_factor", localFactor, "1"},
        {"zeta_local", zetaLocal, "1"}});
    if (isRound) {
        setOutput(r, "selected_diameter_mm", selected.widthMm, "mm");
    } else {
        const double a = selected.widthMm / 1000.0, b = selected.heightMm / 1000.0;
        setOutput(r, "selected_width_mm", selected.widthMm, "mm");
        setOutput(r, "selected_height_mm", selected.heightMm, "mm");
        setOutput(r, "equivalent_diameter_mm", roundDecimals(1300.0 * std::pow(a * b, 0.625) / std::pow(a + b, 0.25), 1), "mm");
        setOutput(r, "hydraulic_diameter_mm", roundDecimals(selected.dhM * 1000.0, 1), "mm");
    }
    setOutput(r, "area_m2", roundDecimals(selected.areaM2, 4), "m2");
    setOutput(r, "velocity_ms", roundDecimals(selected.v, 2), "m/s");
    setOutput(r, "reynolds", roundDecimals(selected.re, 0), "1");
    setOutput(r, "friction_factor", roundDecimals(selected.lambda, 4), "1");
    setOutput(r, "dynamic_pressure_pa", roundDecimals(selected.pd, 2), "Pa");
    setOutput(r, "unit_pressure_loss_pa_m", roundDecimals(selected.unitLoss, 2), "Pa/m");
    setOutput(r, "friction_loss_pa", roundDecimals(frictionLossPa, 2), "Pa");
    setOutput(r, "local_loss_pa", roundDecimals(localLossPa, 2), "Pa");
    setOutput(r, "total_pressure_loss_pa", roundDecimals(frictionLossPa + localLossPa, 2), "Pa");
    if (!constraintsMet) {
        addLimitViolation(r, QStringLiteral("Ограничения скорости (%1 м/с) или удельных потерь (%2 Па/м) превышены: %3 м/с, %4 Па/м.")
                                 .arg(fixed(maxVel, 1), fixed(maxUnitLoss, 2), fixed(selected.v, 2), fixed(selected.unitLoss, 2)));
    }
    r.details = QJsonObject{
        {QStringLiteral("shape"), isRound ? QStringLiteral("round") : QStringLiteral("rectangular")},
        {QStringLiteral("size_standard"), standardSize ? QStringLiteral("ВСН 353-86") : QStringLiteral("заданный размер")},
        {QStringLiteral("constraints_met"), constraintsMet},
        {QStringLiteral("air_density_kg_m3"), roundDecimals(rhoAir, 3)},
        {QStringLiteral("roughness_mm"), roughnessMm}
    };
    return r;
}

// GOST R 57837-2017, table of "B" beams, first size of every height. Every row was recomputed from h, b, s, t, r:
// A, I, W and S agree with the table within 0.1 %.
struct SteelBeam { const char16_t* name; double hMm; double bMm; double webMm; double kgM; double iCm4; double wCm3; double sCm3; };
constexpr std::array<SteelBeam, 14> kIBeams = {{
    {u"10Б1", 100.0, 55.0, 4.1, 8.1, 171.01, 34.2, 19.70}, {u"12Б1", 117.6, 64.0, 3.8, 8.7, 257.36, 43.8, 24.94},
    {u"14Б1", 137.4, 73.0, 3.8, 10.5, 434.86, 63.3, 35.80}, {u"16Б1", 157.0, 82.0, 4.0, 12.7, 689.28, 87.8, 49.55},
    {u"18Б1", 177.0, 91.0, 4.3, 15.4, 1062.74, 120.1, 67.66}, {u"20Б1", 200.0, 100.0, 5.5, 21.3, 1844.26, 184.4, 104.73},
    {u"25Б1", 248.0, 124.0, 5.0, 25.7, 3537.11, 285.3, 159.68}, {u"30Б1", 298.0, 149.0, 5.5, 32.0, 6318.22, 424.0, 237.53},
    {u"35Б1", 346.0, 174.0, 6.0, 41.4, 11094.49, 641.3, 358.09}, {u"40Б1", 396.0, 199.0, 7.0, 56.6, 20018.83, 1011.1, 563.93},
    {u"45Б1", 446.0, 199.0, 8.0, 66.2, 28697.35, 1286.9, 725.06}, {u"50Б1", 492.0, 199.0, 8.8, 72.5, 36841.89, 1497.6, 853.45},
    {u"55Б1", 543.0, 220.0, 9.5, 89.0, 55677.42, 2050.7, 1164.94}, {u"60Б1", 596.0, 199.0, 10.0, 94.6, 68715.90, 2305.9, 1325.36}
}};

// GOST 24454-80 sizes for softwood, by cross-section area.
struct TimberSize { int b; int h; };
constexpr std::array<TimberSize, 19> kTimber = {{
    {50, 150}, {50, 175}, {50, 200}, {50, 225}, {50, 250}, {75, 175}, {50, 275}, {75, 200}, {75, 225}, {75, 250},
    {100, 200}, {75, 275}, {100, 225}, {100, 250}, {100, 275}, {125, 250}, {150, 250}, {175, 250}, {200, 250}
}};

struct TimberChoice { bool found; TimberSize size; double wCm3; double iCm4; double shearMpa; };

TimberChoice pickTimber(double wReqCm3, double iReqCm4, double shearKn, double shearAllowMpa, int maxWidthMm)
{
    for (const TimberSize& size : kTimber) {
        const double w = size.b * std::pow(size.h, 2) / 6.0 / 1e3;
        const double i = size.b * std::pow(size.h, 3) / 12.0 / 1e4;
        const double tau = 1.5 * shearKn * 1000.0 / (size.b * size.h);
        if (size.b <= maxWidthMm && w >= wReqCm3 && i >= iReqCm4 && tau <= shearAllowMpa) {
            return TimberChoice{true, size, w, i, tau};
        }
    }
    return TimberChoice{false, TimberSize{0, 0}, 0.0, 0.0, 0.0};
}

AiCalcResult structuralResult(const Call& c, const QString& standards)
{
    AiCalcResult r = okResult(c.meta, c.profile, false);
    r.methodologySource = standards;
    r.isPreliminary = true;
    r.applicabilityDisclaimer = preliminaryStructuralDisclaimer();
    r.warnings.append(preliminaryStructuralDisclaimer());
    return r;
}

AiCalcResult beamSizing(const Call& c)
{
    if (!c.has("span_m")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Beam sizing requires span_m (or L_m)."), {QStringLiteral("span_m")});
    }
    if (!c.has("q_kn_m") && !c.has("P_point_kn")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Beam sizing requires q_kn_m or P_point_kn."), {QStringLiteral("q_kn_m|P_point_kn")});
    }
    const double spanM = c.number("span_m", 0.0);
    if (spanM <= 0.0 || spanM > 36.0) {
        return c.outOfDomain(QStringLiteral("Beam span_m must be in (0, 36] m."));
    }
    const double qKnM = c.number("q_kn_m", 0.0);
    const double pKn = c.number("P_point_kn", 0.0);
    if (qKnM < 0.0 || pKn < 0.0 || qKnM + pKn <= 0.0) {
        return c.outOfDomain(QStringLiteral("Beam loads q_kn_m and P_point_kn must be >= 0 with non-zero total load."));
    }
    const QString material = readText(c.inputs, "beam_material", QStringLiteral("steel"));
    const bool steel = material == QLatin1String("steel") || material == QStringLiteral("сталь");
    if (!steel && material != QLatin1String("timber") && material != QLatin1String("wood") && material != QStringLiteral("древесина")) {
        return c.outOfDomain(QStringLiteral("Unsupported beam_material '%1' (expected steel or timber).").arg(material));
    }
    const double defRatio = c.number("deflection_limit_ratio", 250.0);
    const double ryMpa = c.number("ry_mpa", steel ? 240.0 : 13.0);
    const double rsMpa = c.number("rs_mpa", steel ? 0.58 * ryMpa : 1.6);
    const double gammaC = c.number("gamma_c", 0.95);
    const double gammaF = c.number("gamma_f", 1.15);
    if (defRatio < 100.0 || defRatio > 1000.0 || ryMpa <= 0.0 || rsMpa <= 0.0 || gammaC <= 0.5 || gammaC > 1.1 || gammaF < 1.0 || gammaF > 1.5) {
        return c.outOfDomain(QStringLiteral("Beam design factors out of domain: deflection_limit_ratio in [100, 1000], ry_mpa and rs_mpa > 0, gamma_c in (0.5, 1.1], gamma_f in [1, 1.5]."));
    }

    // Coefficients of qL2, PL, qL, P, qL4/EI and PL3/EI for the extreme moment, shear and deflection.
    struct Scheme { QString id; double mq; double mp; double vq; double vp; double fq; double fp; };
    const QString support = readText(c.inputs, "support_condition", c.number("span_count", 1.0) > 1.0 ? QStringLiteral("multi_span") : QStringLiteral("simply_supported"));
    double spanCount = c.number("span_count", support == QLatin1String("multi_span") || support == QLatin1String("continuous") ? 2.0 : 1.0);
    Scheme scheme;
    if (support == QLatin1String("simply_supported") || support == QLatin1String("pinned")) {
        scheme = Scheme{QStringLiteral("simply_supported"), 1.0 / 8.0, 1.0 / 4.0, 0.5, 0.5, 5.0 / 384.0, 1.0 / 48.0};
    } else if (support == QLatin1String("cantilever")) {
        scheme = Scheme{QStringLiteral("cantilever"), 0.5, 1.0, 1.0, 1.0, 1.0 / 8.0, 1.0 / 3.0};
    } else if (support == QLatin1String("fixed_fixed") || support == QLatin1String("fixed")) {
        scheme = Scheme{QStringLiteral("fixed_fixed"), 1.0 / 12.0, 1.0 / 8.0, 0.5, 0.5, 1.0 / 384.0, 1.0 / 192.0};
    } else if (support == QLatin1String("fixed_pinned") || support == QLatin1String("propped_cantilever")) {
        scheme = Scheme{QStringLiteral("fixed_pinned"), 1.0 / 8.0, 3.0 / 16.0, 5.0 / 8.0, 11.0 / 16.0, 1.0 / 185.0, 1.0 / 107.0};
    } else if (support == QLatin1String("multi_span") || support == QLatin1String("continuous")) {
        if (spanCount == 2.0) {
            scheme = Scheme{QStringLiteral("multi_span"), 1.0 / 8.0, 3.0 / 16.0, 5.0 / 8.0, 11.0 / 16.0, 1.0 / 185.0, 0.015};
        } else if (spanCount == 3.0) {
            scheme = Scheme{QStringLiteral("multi_span"), 0.10, 0.175, 0.60, 0.675, 0.0069, 0.012};
        } else {
            return c.outOfDomain(QStringLiteral("multi_span beam requires span_count in {2, 3}."));
        }
    } else {
        return c.outOfDomain(QStringLiteral("Unsupported support_condition '%1' (expected simply_supported, cantilever, fixed_fixed, fixed_pinned, or multi_span).").arg(support));
    }
    if (scheme.id != QLatin1String("multi_span") && spanCount != 1.0) {
        return c.fail(AiCalcStatus::ContradictoryInputs, QStringLiteral("span_count = %1 contradicts support_condition '%2'.").arg(compact(spanCount), scheme.id));
    }

    const double mMaxKnm = scheme.mq * qKnM * spanM * spanM + scheme.mp * pKn * spanM;
    const double qMaxKn = scheme.vq * qKnM * spanM + scheme.vp * pKn;
    const double wReqCm3 = mMaxKnm * 1000.0 / (ryMpa * gammaC);
    const double ePa = steel ? 2.06e11 : 1.0e10;
    // Deflection is checked with the characteristic load, the design load divided by gamma_f.
    const double iReqCm4 = (scheme.fq * qKnM * std::pow(spanM, 4) + scheme.fp * pKn * std::pow(spanM, 3)) * 1000.0 / gammaF / ePa / (spanM / defRatio) * 1e8;
    const double shearAllowMpa = rsMpa * gammaC;

    QString designation, standard;
    double wCm3 = 0.0, iCm4 = 0.0, widthMm = 0.0, heightMm = 0.0, massKgM = 0.0, shearMpa = 0.0;
    if (steel) {
        standard = QStringLiteral("ГОСТ Р 57837-2017");
        for (const SteelBeam& b : kIBeams) {
            const double tau = qMaxKn * 1000.0 * b.sCm3 * 1e3 / (b.iCm4 * 1e4 * b.webMm); // Q S / (I s)
            if (b.wCm3 >= wReqCm3 && b.iCm4 >= iReqCm4 && tau <= shearAllowMpa) {
                designation = QString::fromUtf16(b.name);
                wCm3 = b.wCm3;
                iCm4 = b.iCm4;
                widthMm = b.bMm;
                heightMm = b.hMm;
                massKgM = b.kgM;
                shearMpa = tau;
                break;
            }
        }
    } else {
        standard = QStringLiteral("ГОСТ 24454-80");
        const TimberChoice t = pickTimber(wReqCm3, iReqCm4, qMaxKn, shearAllowMpa, 200);
        if (t.found) {
            designation = QStringLiteral("%1x%2").arg(t.size.b).arg(t.size.h);
            wCm3 = t.wCm3;
            iCm4 = t.iCm4;
            widthMm = t.size.b;
            heightMm = t.size.h;
            shearMpa = t.shearMpa;
        }
    }
    if (designation.isEmpty()) {
        return c.outOfDomain(QStringLiteral("Required beam section (W=%1 cm3, I=%2 cm4, Q=%3 kN) exceeds the largest catalog section %4 (%5).")
                                 .arg(fixed(wReqCm3, 1), fixed(iReqCm4, 0), fixed(qMaxKn, 1),
                                      steel ? QString::fromUtf16(kIBeams.back().name) : QStringLiteral("200x250 mm"), standard));
    }

    AiCalcResult r = structuralResult(c, QStringLiteral("СП 16.13330.2017 / СП 64.13330.2017 / СП 20.13330.2016"));
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"span_m", spanM, "m"}, {"q_kn_m", qKnM, "kN/m"}, {"P_point_kn", pKn, "kN"}, {"span_count", spanCount, "1"},
        {"deflection_limit_ratio", defRatio, "1"}, {"ry_mpa", ryMpa, "MPa"}, {"rs_mpa", rsMpa, "MPa", steel ? "derived" : "assumption"},
        {"gamma_c", gammaC, "1"}, {"gamma_f", gammaF, "1"}});
    setOutput(r, "M_max_knm", roundDecimals(mMaxKnm, 2), "kN*m");
    setOutput(r, "Q_max_kn", roundDecimals(qMaxKn, 2), "kN");
    setOutput(r, "W_required_cm3", roundDecimals(wReqCm3, 1), "cm3");
    setOutput(r, "I_required_cm4", roundDecimals(iReqCm4, 1), "cm4");
    setOutput(r, "section_width_mm", widthMm, "mm");
    setOutput(r, "section_height_mm", heightMm, "mm");
    setOutput(r, "strength_utilization", roundDecimals(wReqCm3 / wCm3, 3), "1");
    setOutput(r, "shear_stress_mpa", roundDecimals(shearMpa, 2), "MPa");
    setOutput(r, "shear_utilization", roundDecimals(shearMpa / shearAllowMpa, 3), "1");
    setOutput(r, "deflection_utilization", roundDecimals(iReqCm4 / iCm4, 3), "1");
    if (massKgM > 0.0) {
        setOutput(r, "section_mass_kg_m", massKgM, "kg/m");
    }
    r.details = QJsonObject{
        {QStringLiteral("element_type"), QStringLiteral("beam")},
        {QStringLiteral("beam_material"), steel ? QStringLiteral("steel") : QStringLiteral("timber")},
        {QStringLiteral("support_condition"), scheme.id},
        {QStringLiteral("span_count"), static_cast<int>(spanCount)},
        {QStringLiteral("profile_designation"), designation},
        {QStringLiteral("section_standard"), standard},
        {QStringLiteral("W_provided_cm3"), roundDecimals(wCm3, 1)},
        {QStringLiteral("I_provided_cm4"), roundDecimals(iCm4, 1)},
        {QStringLiteral("shear_ok"), true},
        {QStringLiteral("not_checked"), QStringLiteral("общая и местная устойчивость, опорные узлы, собственный вес балки")}
    };
    return r;
}

AiCalcResult rafterSizing(const Call& c)
{
    if (!c.has("span_m")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Rafter sizing requires horizontal projection span_m."), {QStringLiteral("span_m")});
    }
    const bool hasTotal = c.has("total_load_kpa");
    if (!c.has("snow_load_kpa") && !hasTotal) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Rafter sizing requires snow_load_kpa or total_load_kpa."), {QStringLiteral("snow_load_kpa|total_load_kpa")});
    }
    const double spanM = c.number("span_m", 0.0);
    const double snowKpa = c.number("snow_load_kpa", 0.0);
    const double deadKpa = c.number("dead_load_kpa", 0.50);
    const double totalKpa = c.number("total_load_kpa", 0.0);
    const double slopeDeg = c.number("roof_slope_deg", 30.0);
    const double spacingM = c.number("rafter_spacing_m", 0.60);
    const double ryMpa = c.number("ry_mpa", 13.0);
    const double eMpa = c.number("e_mpa", 10000.0);
    const double defRatio = c.number("deflection_limit_ratio", 200.0);
    const double gammaF = c.number("gamma_f", 1.2);
    if (spanM <= 0.0 || spanM > 12.0) {
        return c.outOfDomain(QStringLiteral("Rafter span_m must be in (0, 12] m."));
    }
    if (snowKpa < 0.0 || deadKpa < 0.0 || (hasTotal ? totalKpa <= 0.0 : snowKpa + deadKpa <= 0.0)) {
        return c.outOfDomain(QStringLiteral("Rafter roof loads must be non-negative and total > 0."));
    }
    if (slopeDeg < 1.0 || slopeDeg > 75.0 || spacingM <= 0.2 || spacingM > 1.5 || ryMpa <= 0.0 || eMpa <= 0.0 || defRatio < 100.0 || defRatio > 600.0
        || gammaF < 1.0 || gammaF > 1.5) {
        return c.outOfDomain(QStringLiteral("Rafter inputs out of domain: roof_slope_deg in [1, 75], rafter_spacing_m in (0.2, 1.5], ry_mpa and e_mpa > 0, deflection_limit_ratio in [100, 600], gamma_f in [1, 1.5]."));
    }

    const double cosA = std::cos(slopeDeg * kPi / 180.0);
    const double mu = slopeDeg <= 30.0 ? 1.0 : (slopeDeg >= 60.0 ? 0.0 : (60.0 - slopeDeg) / 30.0);
    const double fromParts = snowKpa * mu + deadKpa / cosA;
    if (hasTotal && c.has("snow_load_kpa") && c.has("dead_load_kpa") && differ(totalKpa, fromParts, 0.05)) {
        return c.fail(AiCalcStatus::ContradictoryInputs,
                      QStringLiteral("Contradictory total_load_kpa (%1) and snow_load_kpa*mu + dead_load_kpa/cos (%2).").arg(compact(totalKpa), compact(fromParts)));
    }
    const double qVertKpa = hasTotal ? totalKpa : fromParts;
    const double qDesignKnM = qVertKpa * spacingM * cosA * cosA;
    const double rafterLenM = spanM / cosA;
    const double mMaxKnm = qDesignKnM * rafterLenM * rafterLenM / 8.0;
    const double shearKn = qDesignKnM * rafterLenM / 2.0;
    const double wReqCm3 = mMaxKnm * 1000.0 / ryMpa;
    const double iReqCm4 = 5.0 * qDesignKnM / gammaF * 1000.0 * std::pow(rafterLenM, 3) / (384.0 * eMpa * 1e6) * defRatio * 1e8;
    const double shearAllowMpa = 1.6;
    const TimberChoice t = pickTimber(wReqCm3, iReqCm4, shearKn, shearAllowMpa, 150);
    if (!t.found) {
        return c.outOfDomain(QStringLiteral("Required rafter section (W=%1 cm3, I=%2 cm4) exceeds 150x250 mm, the largest catalog section (ГОСТ 24454-80).").arg(fixed(wReqCm3, 1), fixed(iReqCm4, 0)));
    }

    AiCalcResult r = structuralResult(c, QStringLiteral("СП 64.13330.2017 / СП 20.13330.2016"));
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {
        {"span_m", spanM, "m"}, {"roof_slope_deg", slopeDeg, "deg"}, {"rafter_spacing_m", spacingM, "m"}, {"ry_mpa", ryMpa, "MPa"},
        {"e_mpa", eMpa, "MPa"}, {"deflection_limit_ratio", defRatio, "1"}, {"gamma_f", gammaF, "1"}});
    if (hasTotal) {
        r.resolvedInputs += describeInputs(c.inputs, c.sources, {{"total_load_kpa", totalKpa, "kPa"}});
        if (c.has("snow_load_kpa") != c.has("dead_load_kpa")) {
            r.warnings.append(QStringLiteral("Расчёт выполнен по total_load_kpa; отдельно заданная снеговая или постоянная нагрузка не добавлена."));
        }
    } else {
        r.resolvedInputs += describeInputs(c.inputs, c.sources, {{"snow_load_kpa", snowKpa, "kPa"}, {"dead_load_kpa", deadKpa, "kPa"}});
    }
    setOutput(r, "rafter_length_m", roundDecimals(rafterLenM, 2), "m");
    setOutput(r, "M_max_knm", roundDecimals(mMaxKnm, 2), "kN*m");
    setOutput(r, "W_required_cm3", roundDecimals(wReqCm3, 1), "cm3");
    setOutput(r, "I_required_cm4", roundDecimals(iReqCm4, 1), "cm4");
    setOutput(r, "section_width_mm", t.size.b, "mm");
    setOutput(r, "section_height_mm", t.size.h, "mm");
    setOutput(r, "strength_utilization", roundDecimals(wReqCm3 / t.wCm3, 3), "1");
    setOutput(r, "shear_utilization", roundDecimals(t.shearMpa / shearAllowMpa, 3), "1");
    setOutput(r, "deflection_utilization", roundDecimals(iReqCm4 / t.iCm4, 3), "1");
    r.details = QJsonObject{
        {QStringLiteral("element_type"), QStringLiteral("rafter")},
        {QStringLiteral("snow_mu"), roundDecimals(mu, 2)},
        {QStringLiteral("section_standard"), QStringLiteral("ГОСТ 24454-80")},
        {QStringLiteral("profile_designation"), QStringLiteral("%1x%2").arg(t.size.b).arg(t.size.h)}
    };
    return r;
}

AiCalcResult foundationSizing(const Call& c)
{
    if (!c.has("soil_R_kpa")) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Foundation sizing requires soil_R_kpa."), {QStringLiteral("soil_R_kpa")});
    }
    const bool hasLin = c.has("linear_load_kn_m");
    const bool hasAxial = c.has("axial_load_kn");
    if (!hasLin && !hasAxial) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Foundation sizing requires linear_load_kn_m (strip) or axial_load_kn (pad)."),
                      {QStringLiteral("linear_load_kn_m|axial_load_kn")});
    }
    const double soilRKpa = c.number("soil_R_kpa", 0.0);
    const double linearKnM = c.number("linear_load_kn_m", 0.0);
    const double axialKn = c.number("axial_load_kn", 0.0);
    const double depthM = c.number("foundation_depth_m", 1.2);
    if (soilRKpa <= 0.0 || soilRKpa > 2000.0 || (hasLin && linearKnM <= 0.0) || (hasAxial && axialKn <= 0.0) || depthM < 0.3 || depthM > 6.0) {
        return c.outOfDomain(QStringLiteral("Require soil_R_kpa in (0, 2000] kPa, loads > 0 and foundation_depth_m in [0.3, 6.0] m."));
    }
    QString kind = readText(c.inputs, "foundation_kind");
    if (kind.isEmpty() && hasLin && hasAxial) {
        return c.fail(AiCalcStatus::ContradictoryInputs,
                      QStringLiteral("Both linear_load_kn_m (strip) and axial_load_kn (pad) are given: set foundation_kind and calculate the two foundations separately."));
    }
    if (kind.isEmpty()) {
        kind = hasLin ? QStringLiteral("strip") : QStringLiteral("pad");
    }
    const bool strip = kind == QLatin1String("strip");
    if (!strip && kind != QLatin1String("pad")) {
        return c.outOfDomain(QStringLiteral("Unsupported foundation_kind '%1' (expected strip or pad).").arg(kind));
    }
    if ((strip && !hasLin) || (!strip && !hasAxial)) {
        return c.fail(AiCalcStatus::ContradictoryInputs, QStringLiteral("foundation_kind '%1' does not match provided load parameter.").arg(kind));
    }
    const double overburdenKpa = 20.0 * depthM;
    const double netCapKpa = soilRKpa - overburdenKpa;
    if (netCapKpa <= 5.0) {
        return c.outOfDomain(QStringLiteral("Effective net soil capacity (soil_R_kpa - 20*depth_m = %1 kPa) is insufficient.").arg(fixed(netCapKpa, 1)));
    }
    const double reqWidthM = strip ? linearKnM / netCapKpa : std::sqrt(axialKn / netCapKpa);
    const double stepM = strip ? 0.05 : 0.10;
    const double selWidthM = std::max(strip ? 0.30 : 0.60, std::ceil(reqWidthM / stepM - 1e-9) * stepM);
    const double selAreaM2 = strip ? selWidthM : selWidthM * selWidthM; // a strip is sized per metre of length
    const double pressureKpa = (strip ? linearKnM : axialKn) / selAreaM2 + overburdenKpa;

    AiCalcResult r = structuralResult(c, QStringLiteral("СП 22.13330.2016 / СП 63.13330.2018"));
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {{"soil_R_kpa", soilRKpa, "kPa"}, {"foundation_depth_m", depthM, "m"}});
    r.resolvedInputs += strip ? describeInputs(c.inputs, c.sources, {{"linear_load_kn_m", linearKnM, "kN/m"}})
                              : describeInputs(c.inputs, c.sources, {{"axial_load_kn", axialKn, "kN"}});
    if (hasLin && hasAxial) {
        r.warnings.append(QStringLiteral("Рассчитан фундамент %1; параметр %2 относится к другому фундаменту и не учтён.")
                              .arg(kind, strip ? QStringLiteral("axial_load_kn") : QStringLiteral("linear_load_kn_m")));
    }
    setOutput(r, "required_width_m", roundDecimals(reqWidthM, 3), "m");
    setOutput(r, "selected_width_m", roundDecimals(selWidthM, 2), "m");
    setOutput(r, "selected_area_m2", roundDecimals(selAreaM2, 2), "m2");
    setOutput(r, "actual_pressure_kpa", roundDecimals(pressureKpa, 1), "kPa");
    setOutput(r, "pressure_utilization", roundDecimals(pressureKpa / soilRKpa, 3), "1");
    r.details = QJsonObject{
        {QStringLiteral("element_type"), QStringLiteral("foundation")},
        {QStringLiteral("foundation_kind"), kind},
        {QStringLiteral("overburden_kpa"), roundDecimals(overburdenKpa, 1)}
    };
    return r;
}

AiCalcResult structuralSizing(const Call& c)
{
    QString inferred;
    if (c.alias == QLatin1String("beam_sizing") || c.alias == QLatin1String("rafter_sizing") || c.alias == QLatin1String("foundation_sizing")) {
        inferred = c.alias.left(c.alias.size() - 7);
    }
    const QString element = readText(c.inputs, "element_type", inferred);
    if (element.isEmpty()) {
        return c.fail(AiCalcStatus::IncompleteInputs, QStringLiteral("Missing required input: element_type (beam | rafter | foundation)."), {QStringLiteral("element_type")});
    }
    if (!inferred.isEmpty() && element != inferred) {
        return c.fail(AiCalcStatus::ContradictoryInputs, QStringLiteral("Contradictory procedure alias '%1' and element_type '%2'.").arg(c.alias, element));
    }
    if (element == QLatin1String("beam")) return beamSizing(c);
    if (element == QLatin1String("rafter")) return rafterSizing(c);
    if (element == QLatin1String("foundation")) return foundationSizing(c);
    return c.outOfDomain(QStringLiteral("Unsupported element_type '%1' (expected beam, rafter, or foundation).").arg(element));
}

AiCalcResult pipeFlow(const Call& c)
{
    const bool hasV = c.has("V_ms");
    const bool hasQh = c.has("Q_m3h");
    const bool hasQl = c.has("Q_ls");
    QStringList missing;
    if (!c.has("D_mm")) missing.append(QStringLiteral("D_mm"));
    if (!hasV && !hasQh && !hasQl) missing.append(QStringLiteral("V_ms|Q_m3h|Q_ls"));
    if (!missing.isEmpty()) {
        return c.incomplete(missing);
    }
    const double dMm = c.number("D_mm", 0.0);
    const double vMs = c.number("V_ms", 0.0);
    const double qM3h = c.number("Q_m3h", 0.0);
    const double qLs = c.number("Q_ls", 0.0);
    if (dMm <= 0.0 || vMs < 0.0 || qM3h < 0.0 || qLs < 0.0) {
        return c.outOfDomain(QStringLiteral("Inputs out of domain: D_mm > 0 and flow/velocity >= 0."));
    }
    const double areaM2 = kPi * dMm * dMm / 4.0 / 1e6;
    if (hasV && hasQh && differ(areaM2 * vMs * 3600.0, qM3h, 0.02)) {
        return c.fail(AiCalcStatus::ContradictoryInputs, QStringLiteral("Contradictory V_ms and Q_m3h values."));
    }
    if (hasV && hasQl && differ(areaM2 * vMs * 1000.0, qLs, 0.02)) {
        return c.fail(AiCalcStatus::ContradictoryInputs, QStringLiteral("Contradictory V_ms and Q_ls values."));
    }
    if (hasQh && hasQl && differ(qM3h / 3.6, qLs, 0.02)) {
        return c.fail(AiCalcStatus::ContradictoryInputs, QStringLiteral("Contradictory Q_m3h and Q_ls values."));
    }
    const double flowM3s = hasV ? areaM2 * vMs : (hasQh ? qM3h / 3600.0 : qLs / 1000.0);

    AiCalcResult r = okResult(c.meta, c.profile, false);
    r.resolvedInputs = describeInputs(c.inputs, c.sources, {{"D_mm", dMm, "mm"}});
    if (hasV) r.resolvedInputs += describeInputs(c.inputs, c.sources, {{"V_ms", vMs, "m/s"}});
    if (hasQh) r.resolvedInputs += describeInputs(c.inputs, c.sources, {{"Q_m3h", qM3h, "m3/h"}});
    if (hasQl) r.resolvedInputs += describeInputs(c.inputs, c.sources, {{"Q_ls", qLs, "l/s"}});
    setOutput(r, "area_m2", roundDecimals(areaM2, 6), "m2");
    setOutput(r, "V_ms", roundDecimals(hasV ? vMs : flowM3s / areaM2, 3), "m/s");
    setOutput(r, "Q_m3h", roundDecimals(hasQh ? qM3h : flowM3s * 3600.0, 3), "m3/h");
    setOutput(r, "Q_ls", roundDecimals(hasQl ? qLs : flowM3s * 1000.0, 3), "l/s");
    return r;
}

AiCalcResult runProcedure(const Call& c)
{
    const QString& id = c.meta.id;
    if (id == QLatin1String("three_phase_current")) return loadCurrent(c, true);
    if (id == QLatin1String("single_phase_current")) return loadCurrent(c, false);
    if (id == QLatin1String("voltage_drop")) return voltageDrop(c);
    if (id == QLatin1String("pipe_flow")) return pipeFlow(c);
    if (id == QLatin1String("heat_loss_radiators")) return heatLoss(c);
    if (id == QLatin1String("electrical_groups_load_drop")) return electricalGroups(c);
    if (id == QLatin1String("short_circuit_phase_zero")) return shortCircuit(c);
    if (id == QLatin1String("hydraulic_pipe_sizing")) return hydraulicSizing(c);
    if (id == QLatin1String("duct_aerodynamics_sizing")) return ductSizing(c);
    return structuralSizing(c);
}

} // namespace

AiCalcResult AiCalcRegistry::execute(const QString& procedureId,
                                     const QJsonObject& inputs,
                                     const QString& profileId,
                                     const QMap<QString, QString>& inputSources)
{
    const QString rawProc = procedureId.trimmed().toLower();
    QString canonicalProc = rawProc;
    if (canonicalProc == QStringLiteral("3phase_current")) {
        canonicalProc = QStringLiteral("three_phase_current");
    } else if (canonicalProc == QStringLiteral("1phase_current")) {
        canonicalProc = QStringLiteral("single_phase_current");
    } else if (canonicalProc == QStringLiteral("heat_loss")
               || canonicalProc == QStringLiteral("radiator_sizing")
               || canonicalProc == QStringLiteral("heat_loss_and_radiators")) {
        canonicalProc = QStringLiteral("heat_loss_radiators");
    } else if (canonicalProc == QStringLiteral("eom_groups")
               || canonicalProc == QStringLiteral("electrical_panel_groups")
               || canonicalProc == QStringLiteral("electrical_groups")) {
        canonicalProc = QStringLiteral("electrical_groups_load_drop");
    } else if (canonicalProc == QStringLiteral("short_circuit")
               || canonicalProc == QStringLiteral("short_circuit_loop")
               || canonicalProc == QStringLiteral("phase_zero_loop")
               || canonicalProc == QStringLiteral("ik1")) {
        canonicalProc = QStringLiteral("short_circuit_phase_zero");
    } else if (canonicalProc == QStringLiteral("pipe_sizing")
               || canonicalProc == QStringLiteral("hvac_pipe_sizing")
               || canonicalProc == QStringLiteral("ov_vk_pipe_sizing")) {
        canonicalProc = QStringLiteral("hydraulic_pipe_sizing");
    } else if (canonicalProc == QStringLiteral("duct_sizing")
               || canonicalProc == QStringLiteral("hvac_duct_sizing")
               || canonicalProc == QStringLiteral("aerodynamic_duct_sizing")
               || canonicalProc == QStringLiteral("duct_aerodynamics")) {
        canonicalProc = QStringLiteral("duct_aerodynamics_sizing");
    } else if (canonicalProc == QStringLiteral("structural_sizing")
               || canonicalProc == QStringLiteral("beam_sizing")
               || canonicalProc == QStringLiteral("rafter_sizing")
               || canonicalProc == QStringLiteral("foundation_sizing")) {
        canonicalProc = QStringLiteral("preliminary_structural_sizing");
    } else {
        canonicalProc = AiSystemSolvers::resolveProcedureAlias(canonicalProc);
    }

    AiCalcProcedureMeta meta;
    bool foundMeta = false;
    for (const AiCalcProcedureMeta& m : listProcedures()) {
        if (m.id == canonicalProc) {
            meta = m;
            foundMeta = true;
            break;
        }
    }
    if (!foundMeta) {
        AiCalcResult r;
        r.ok = false;
        r.status = AiCalcStatus::UnknownProcedure;
        r.procedureId = procedureId;
        r.calcProfileId = profileId;
        r.errorMessage = QStringLiteral("Unknown calculation procedure '%1'.").arg(procedureId);
        return r;
    }

    AiCalcProfile profile;
    if (!resolveProfile(profileId, &profile)) {
        return failResult(AiCalcStatus::UnknownProfile, meta, profileId,
                          QStringLiteral("Unknown calculation profile '%1'.").arg(profileId));
    }

    if (AiSystemSolvers::handlesProcedure(canonicalProc)) {
        return AiSystemSolvers::execute(canonicalProc, inputs, profile, inputSources);
    }

    QString elementType = inputs.value(QStringLiteral("element_type")).toString().trimmed().toLower();
    if (elementType.isEmpty() && rawProc.endsWith(QStringLiteral("_sizing"))) {
        elementType = rawProc.left(rawProc.size() - 7); // beam_sizing, rafter_sizing, foundation_sizing
    }
    const AiCalcInput::NormalizedInputs normalized = AiCalcInput::normalizeProcedureInputs(canonicalProc, elementType, inputs, inputSources);
    AiCalcResult result = normalized.status != AiCalcStatus::Ok
        ? failResult(normalized.status, meta, profile.id, normalized.error)
        : runProcedure(Call{meta, profile, normalized.inputs, normalized.sources, rawProc});
    result.warnings += normalized.warnings;
    if (result.ok) {
        for (auto it = result.outputs.cbegin(); it != result.outputs.cend(); ++it) {
            if (!std::isfinite(it.value())) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Result '%1' is not a finite number: the inputs are far outside the range of the method.").arg(it.key()));
            }
        }
    }
    return result;
}
