#include "engineering/AiCalcRegistry.h"
#include "engineering/AiSystemSolvers.h"

#include "intl/AiUnitCatalog.h"

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

namespace
{

constexpr double kPi = 3.14159265358979323846;

QString preliminaryStructuralDisclaimer()
{
    return QStringLiteral("предварительный подбор; требует проверки конструктором/МКЭ");
}

double roundDecimals(double value, int decimals)
{
    const double p = std::pow(10.0, decimals);
    return std::round(value * p) / p;
}

bool tryReadNumber(const QJsonObject& obj, const QStringList& keys, double* outVal, QString* matchedKey = nullptr)
{
    for (const QString& k : keys) {
        if (!obj.contains(k)) {
            continue;
        }
        const QJsonValue v = obj.value(k);
        if (v.isDouble()) {
            const double d = v.toDouble();
            if (std::isfinite(d)) {
                *outVal = d;
                if (matchedKey) *matchedKey = k;
                return true;
            }
        } else if (v.isString()) {
            bool ok = false;
            const double d = v.toString().trimmed().toDouble(&ok);
            if (ok && std::isfinite(d)) {
                *outVal = d;
                if (matchedKey) *matchedKey = k;
                return true;
            }
        }
    }
    return false;
}

QString resolveSource(const QMap<QString, QString>& inputSources,
                      const QString& canonicalName,
                      const QString& matchedKey,
                      const QString& fallbackSource)
{
    if (inputSources.contains(canonicalName)) {
        return inputSources.value(canonicalName);
    }
    if (!matchedKey.isEmpty() && inputSources.contains(matchedKey)) {
        return inputSources.value(matchedKey);
    }
    return fallbackSource;
}

bool tryResolveLengthMeters(const QJsonObject& inputs,
                            double* outMeters,
                            QString* outMatchedKey,
                            AiCalcResult* errOut)
{
    double val = 0.0;
    if (tryReadNumber(inputs, {QStringLiteral("L_m"), QStringLiteral("l_m")}, &val, outMatchedKey)) {
        *outMeters = val;
        return true;
    }
    if (tryReadNumber(inputs, {QStringLiteral("L_mm"), QStringLiteral("l_mm")}, &val, outMatchedKey)) {
        const AiUnitConversionResult conv = AiUnitCatalog::convert(
            val, QStringLiteral("mm"), QStringLiteral("m"), AiUnitProfile::MetricIso);
        if (!conv.ok) {
            errOut->ok = false;
            errOut->status = AiCalcStatus::OutOfDomain;
            errOut->errorMessage = QStringLiteral("Unit conversion failed for L_mm: %1").arg(conv.error);
            return false;
        }
        *outMeters = conv.value;
        return true;
    }
    return false;
}

bool tryResolveDiameterMm(const QJsonObject& inputs,
                          double* outMm,
                          QString* outMatchedKey,
                          AiCalcResult* errOut)
{
    double val = 0.0;
    if (tryReadNumber(inputs, {QStringLiteral("D_mm"), QStringLiteral("d_mm")}, &val, outMatchedKey)) {
        *outMm = val;
        return true;
    }
    if (tryReadNumber(inputs, {QStringLiteral("D_m"), QStringLiteral("d_m")}, &val, outMatchedKey)) {
        const AiUnitConversionResult conv = AiUnitCatalog::convert(
            val, QStringLiteral("m"), QStringLiteral("mm"), AiUnitProfile::MetricIso);
        if (!conv.ok) {
            errOut->ok = false;
            errOut->status = AiCalcStatus::OutOfDomain;
            errOut->errorMessage = QStringLiteral("Unit conversion failed for D_m: %1").arg(conv.error);
            return false;
        }
        *outMm = conv.value;
        return true;
    }
    return false;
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
            QStringLiteral("ПУЭ-7 / ГОСТ 32144-2013"),
            QStringLiteral("half_away_from_zero_2dp"),
            {QStringLiteral("P_kw")},
            {QStringLiteral("U_v"), QStringLiteral("cos_phi"), QStringLiteral("eta")},
            QStringLiteral("P_kw > 0; U_v > 0; 0 < cos_phi <= 1; 0 < eta <= 1")
        },
        AiCalcProcedureMeta{
            QStringLiteral("single_phase_current"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт тока однофазной нагрузки"),
            QStringLiteral("ПУЭ-7 / ГОСТ 32144-2013"),
            QStringLiteral("half_away_from_zero_2dp"),
            {QStringLiteral("P_kw")},
            {QStringLiteral("U_v"), QStringLiteral("cos_phi"), QStringLiteral("eta")},
            QStringLiteral("P_kw > 0; U_v > 0; 0 < cos_phi <= 1; 0 < eta <= 1")
        },
        AiCalcProcedureMeta{
            QStringLiteral("voltage_drop"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт потерь напряжения в линии (с учётом X0 и температуры жилы)"),
            QStringLiteral("ПУЭ-7 п. 1.3.10 / ГОСТ 32144-2013"),
            QStringLiteral("dU_v:3dp; dU_percent,I_a:2dp"),
            {QStringLiteral("L_m|L_mm"), QStringLiteral("S_mm2"), QStringLiteral("I_a|P_kw")},
            {QStringLiteral("phases"), QStringLiteral("U_v"), QStringLiteral("cos_phi"), QStringLiteral("material"), QStringLiteral("max_voltage_drop_pct"), QStringLiteral("X0_ohm_per_km"), QStringLiteral("temp_c"), QStringLiteral("alpha_per_k")},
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
            {QStringLiteral("envelope_items|wall_area_m2+R_wall|U_wall"), QStringLiteral("t_outside_c|delta_t_k")},
            {QStringLiteral("t_inside_c"), QStringLiteral("room_area_m2"), QStringLiteral("room_volume_m3"), QStringLiteral("air_changes_h"), QStringLiteral("reserve_coeff"), QStringLiteral("t_supply_c"), QStringLiteral("t_return_c"), QStringLiteral("delta_t_rad_k"), QStringLiteral("section_nominal_w"), QStringLiteral("nominal_delta_t_k"), QStringLiteral("radiator_exponent_n"), QStringLiteral("max_sections_per_radiator")},
            QStringLiteral("area_m2 > 0; R_m2kw > 0; U_w_m2k > 0; delta_t_k > 0; 1.0 <= reserve_coeff <= 1.5; t_supply_c > t_return_c > t_inside_c")
        },
        AiCalcProcedureMeta{
            QStringLiteral("electrical_groups_load_drop"),
            QStringLiteral("1.1.0"),
            QStringLiteral("Расчёт нагрузок, токов, координации защиты (Ib <= In <= Iz) и падения напряжения ЭОМ по группам"),
            QStringLiteral("СП 256.1325800.2016 / ПУЭ-7 / ГОСТ 32144-2013"),
            QStringLiteral("power,I_a,dU_percent:2dp; dU_v:3dp"),
            {QStringLiteral("groups")},
            {QStringLiteral("panel_simultaneity"), QStringLiteral("panel_U_v"), QStringLiteral("feeder_L_m"), QStringLiteral("feeder_S_mm2"), QStringLiteral("feeder_material"), QStringLiteral("feeder_X0_ohm_per_km"), QStringLiteral("material"), QStringLiteral("X0_ohm_per_km"), QStringLiteral("temp_c"), QStringLiteral("alpha_per_k"), QStringLiteral("max_voltage_drop_pct"), QStringLiteral("auto_upgrade_cable")},
            QStringLiteral("groups non-empty; P_kw > 0; L_m > 0; S_mm2 > 0; phases in {1,3}; 0 < kd <= 1; 0 < cos_phi <= 1; checks Ib <= In <= Iz")
        },
        AiCalcProcedureMeta{
            QStringLiteral("short_circuit_phase_zero"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт токов КЗ (однофазный петли «фаза-нуль» и трёхфазный) и проверка кратности отсечки автомата"),
            QStringLiteral("ГОСТ Р 50571.3 / IEC 60909 / ПУЭ-7 п. 1.7.79"),
            QStringLiteral("impedance:4dp; I_k_a:1dp; trip_ratio:2dp"),
            {QStringLiteral("L_m|L_mm"), QStringLiteral("S_mm2")},
            {QStringLiteral("S_pe_mm2"), QStringLiteral("material"), QStringLiteral("pe_material"), QStringLiteral("U_phase_v"), QStringLiteral("U_line_v"), QStringLiteral("X0_ohm_per_km"), QStringLiteral("temp_c"), QStringLiteral("alpha_per_k"), QStringLiteral("transformer_kva"), QStringLiteral("transformer_uk_pct"), QStringLiteral("r_sys_mohm"), QStringLiteral("x_sys_mohm"), QStringLiteral("c_factor"), QStringLiteral("mcb_a"), QStringLiteral("mcb_curve")},
            QStringLiteral("L_m > 0; S_mm2 > 0; S_pe_mm2 > 0; mcb_curve in {B,C,D}; temp_c in [-40,250]")
        },
        AiCalcProcedureMeta{
            QStringLiteral("hydraulic_pipe_sizing"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Гидравлический подбор стандартного диаметра трубопровода ОВ/ВК и расчёт потерь напора"),
            QStringLiteral("СП 30.13330.2020 / СП 60.13330.2020 (Дарси-Вейсбах / Альтшуль)"),
            QStringLiteral("DN_mm:int; flow,velocity:3dp; unit_loss,total_kpa,head_m:2dp"),
            {QStringLiteral("Q_ls|Q_m3h|Q_kw+delta_t_k"), QStringLiteral("L_m|L_mm")},
            {QStringLiteral("system_kind"), QStringLiteral("pipe_material"), QStringLiteral("roughness_mm"), QStringLiteral("fluid_temp_c"), QStringLiteral("max_velocity_ms"), QStringLiteral("max_unit_head_loss_pa_m"), QStringLiteral("local_loss_factor"), QStringLiteral("fixed_dn_mm")},
            QStringLiteral("flow > 0; L_m > 0; max_velocity_ms in (0,5]; max_unit_head_loss_pa_m > 0; pipe catalog DN15..DN500")
        },
        AiCalcProcedureMeta{
            QStringLiteral("duct_aerodynamics_sizing"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Аэродинамический подбор круглого или прямоугольного воздуховода и расчёт потерь давления"),
            QStringLiteral("СП 60.13330.2020 / Альтшуль (Дарси-Вейсбах)"),
            QStringLiteral("dims_mm:int; velocity:2dp; dP_pa,unit_loss_pa_m:2dp"),
            {QStringLiteral("Q_m3h|Q_m3s|Q_ls"), QStringLiteral("L_m|L_mm")},
            {QStringLiteral("shape"), QStringLiteral("aspect_ratio"), QStringLiteral("fixed_diameter_mm"), QStringLiteral("fixed_width_mm"), QStringLiteral("fixed_height_mm"), QStringLiteral("max_velocity_ms"), QStringLiteral("max_unit_loss_pa_m"), QStringLiteral("roughness_mm"), QStringLiteral("air_temp_c"), QStringLiteral("local_loss_factor"), QStringLiteral("zeta_local")},
            QStringLiteral("flow > 0; L_m > 0; shape in {round,rectangular}; max_velocity_ms in (0,30]; max_unit_loss_pa_m > 0")
        },
        AiCalcProcedureMeta{
            QStringLiteral("preliminary_structural_sizing"),
            QStringLiteral("1.1.0"),
            QStringLiteral("Предварительный подбор сечений балки (1..3 пролёта, консоль, защемление), стропила или фундамента"),
            QStringLiteral("СП 16.13330.2017 / СП 64.13330.2017 / СП 22.13330.2016"),
            QStringLiteral("section_mm:catalog_or_50mm; width_m:0.05m; stresses,utilization:3dp"),
            {QStringLiteral("element_type"), QStringLiteral("beam/rafter: span_m+load; foundation: soil_R_kpa+load")},
            {QStringLiteral("beam_material"), QStringLiteral("support_condition"), QStringLiteral("span_count"), QStringLiteral("q_kn_m"), QStringLiteral("P_point_kn"), QStringLiteral("deflection_limit_ratio"), QStringLiteral("ry_mpa"), QStringLiteral("rs_mpa"), QStringLiteral("gamma_c"), QStringLiteral("gamma_f"), QStringLiteral("roof_slope_deg"), QStringLiteral("snow_load_kpa"), QStringLiteral("dead_load_kpa"), QStringLiteral("rafter_spacing_m"), QStringLiteral("foundation_kind"), QStringLiteral("linear_load_kn_m"), QStringLiteral("axial_load_kn"), QStringLiteral("foundation_depth_m")},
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
        {QStringLiteral("error_message"), errorMessage}
    };
}

bool AiCalcRegistry::resolveProfile(const QString& profileId, AiCalcProfile* outProfile)
{
    if (!outProfile) {
        return false;
    }
    const QString norm = profileId.trimmed().isEmpty()
        ? QStringLiteral("gost_32144_2013")
        : profileId.trimmed().toLower();

    if (norm == QStringLiteral("gost_32144_2013") || norm == QStringLiteral("gost") || norm == QStringLiteral("ru_gost")) {
        *outProfile = AiCalcProfile{
            QStringLiteral("gost_32144_2013"),
            QStringLiteral("ГОСТ 32144-2013 / ПУЭ-7"),
            400.0, 230.0, 0.0175, 0.0282, 0.85, 5.0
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

    if (canonicalProc == QStringLiteral("three_phase_current") ||
        canonicalProc == QStringLiteral("single_phase_current")) {
        const bool isThreePhase = (canonicalProc == QStringLiteral("three_phase_current"));
        double pKw = 0.0;
        QString pKey;
        if (!tryReadNumber(inputs, {QStringLiteral("P_kw"), QStringLiteral("p_kw")}, &pKw, &pKey)) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing required input P_kw."), {QStringLiteral("P_kw")});
        }

        double uV = isThreePhase ? profile.threePhaseVoltageV : profile.singlePhaseVoltageV;
        QString uKey;
        const bool hasU = tryReadNumber(inputs, {QStringLiteral("U_v"), QStringLiteral("u_v")}, &uV, &uKey);

        double cosPhi = isThreePhase ? profile.defaultCosPhi : 0.9;
        QString cosKey;
        const bool hasCos = tryReadNumber(inputs, {QStringLiteral("cos_phi")}, &cosPhi, &cosKey);

        double eta = 1.0;
        QString etaKey;
        const bool hasEta = tryReadNumber(inputs, {QStringLiteral("eta")}, &eta, &etaKey);

        if (pKw <= 0.0 || uV <= 0.0 || cosPhi <= 0.0 || cosPhi > 1.0 || eta <= 0.0 || eta > 1.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Inputs out of domain: require P_kw > 0, U_v > 0, 0 < cos_phi <= 1, 0 < eta <= 1."));
        }

        const double denom = isThreePhase ? (std::sqrt(3.0) * uV * cosPhi * eta) : (uV * cosPhi * eta);
        const double iA = (pKw * 1000.0) / denom;
        const double sKva = pKw / (cosPhi * eta);

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = QStringLiteral("%1 (%2)").arg(meta.methodologySource, profile.standardRef);
        r.roundingRule = meta.roundingRule;
        r.resolvedInputs = {
            AiCalcInputValue{QStringLiteral("P_kw"), pKw, QStringLiteral("kW"),
                             resolveSource(inputSources, QStringLiteral("P_kw"), pKey, QStringLiteral("manual")), true},
            AiCalcInputValue{QStringLiteral("U_v"), uV, QStringLiteral("V"),
                             hasU ? resolveSource(inputSources, QStringLiteral("U_v"), uKey, QStringLiteral("manual"))
                                  : QStringLiteral("profile_default"), hasU},
            AiCalcInputValue{QStringLiteral("cos_phi"), cosPhi, QStringLiteral("1"),
                             hasCos ? resolveSource(inputSources, QStringLiteral("cos_phi"), cosKey, QStringLiteral("manual"))
                                    : QStringLiteral("profile_default"), hasCos},
            AiCalcInputValue{QStringLiteral("eta"), eta, QStringLiteral("1"),
                             hasEta ? resolveSource(inputSources, QStringLiteral("eta"), etaKey, QStringLiteral("manual"))
                                    : QStringLiteral("assumption"), hasEta}
        };
        r.outputs.insert(QStringLiteral("I_a"), roundDecimals(iA, 2));
        r.outputUnits.insert(QStringLiteral("I_a"), QStringLiteral("A"));
        r.outputs.insert(QStringLiteral("S_kva"), roundDecimals(sKva, 2));
        r.outputUnits.insert(QStringLiteral("S_kva"), QStringLiteral("kVA"));
        if (isThreePhase) {
            const double qKvar = sKva * std::sqrt(std::max(0.0, 1.0 - cosPhi * cosPhi));
            r.outputs.insert(QStringLiteral("Q_kvar"), roundDecimals(qKvar, 2));
            r.outputUnits.insert(QStringLiteral("Q_kvar"), QStringLiteral("kvar"));
        }
        return r;
    }

    if (canonicalProc == QStringLiteral("voltage_drop")) {
        double lM = 0.0;
        QString lKey;
        AiCalcResult convErr;
        const bool hasL = tryResolveLengthMeters(inputs, &lM, &lKey, &convErr);
        if (!hasL && convErr.status == AiCalcStatus::OutOfDomain) {
            convErr.procedureId = meta.id;
            convErr.procedureVersion = meta.version;
            convErr.calcProfileId = profile.id;
            return convErr;
        }

        double sMm2 = 0.0;
        QString sKey;
        const bool hasS = tryReadNumber(inputs, {QStringLiteral("S_mm2"), QStringLiteral("s_mm2")}, &sMm2, &sKey);

        double iAIn = 0.0;
        QString iKey;
        const bool hasI = tryReadNumber(inputs, {QStringLiteral("I_a"), QStringLiteral("i_a")}, &iAIn, &iKey);

        double pKwIn = 0.0;
        QString pKey;
        const bool hasP = tryReadNumber(inputs, {QStringLiteral("P_kw"), QStringLiteral("p_kw")}, &pKwIn, &pKey);

        QStringList missing;
        if (!hasL) missing.append(QStringLiteral("L_m"));
        if (!hasS) missing.append(QStringLiteral("S_mm2"));
        if (!hasI && !hasP) missing.append(QStringLiteral("I_a|P_kw"));
        if (!missing.isEmpty()) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing required input(s): %1.").arg(missing.join(QStringLiteral(", "))),
                              missing);
        }

        double phasesVal = 3.0;
        QString phKey;
        const bool hasPhases = tryReadNumber(inputs, {QStringLiteral("phases")}, &phasesVal, &phKey);
        const int phases = static_cast<int>(std::llround(phasesVal));
        if (std::fabs(phasesVal - phases) > 1e-9 || (phases != 1 && phases != 3)) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("phases must be 1 or 3."));
        }

        double uV = (phases == 3) ? profile.threePhaseVoltageV : profile.singlePhaseVoltageV;
        QString uKey;
        const bool hasU = tryReadNumber(inputs, {QStringLiteral("U_v"), QStringLiteral("u_v")}, &uV, &uKey);

        double cosPhi = profile.defaultCosPhi;
        QString cosKey;
        const bool hasCos = tryReadNumber(inputs, {QStringLiteral("cos_phi")}, &cosPhi, &cosKey);

        double maxDropPct = profile.defaultMaxDropPct;
        QString maxDropKey;
        const bool hasMaxDrop = tryReadNumber(inputs, {QStringLiteral("max_voltage_drop_pct")}, &maxDropPct, &maxDropKey);

        const QString matRaw = inputs.value(QStringLiteral("material")).toString(QStringLiteral("cu")).trimmed().toLower();
        double rho = 0.0;
        double defaultAlpha = 0.00393;
        if (matRaw == QStringLiteral("cu") || matRaw == QStringLiteral("медь") || matRaw == QStringLiteral("copper")) {
            rho = profile.rhoCuOhmMm2PerM;
            defaultAlpha = 0.00393;
        } else if (matRaw == QStringLiteral("al") || matRaw == QStringLiteral("алюминий") || matRaw == QStringLiteral("aluminum")) {
            rho = profile.rhoAlOhmMm2PerM;
            defaultAlpha = 0.00403;
        } else {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported conductor material '%1' (expected cu or al).").arg(matRaw));
        }

        double x0OhmPerKm = 0.0;
        QString x0Key;
        const bool hasX0 = tryReadNumber(inputs, {QStringLiteral("X0_ohm_per_km"), QStringLiteral("x0_ohm_per_km"), QStringLiteral("x0_ohm_km")}, &x0OhmPerKm, &x0Key);
        double tempC = 20.0;
        QString tempKey;
        const bool hasTemp = tryReadNumber(inputs, {QStringLiteral("temp_c"), QStringLiteral("conductor_temp_c")}, &tempC, &tempKey);
        double alphaPerK = defaultAlpha;
        QString alphaKey;
        const bool hasAlpha = tryReadNumber(inputs, {QStringLiteral("alpha_per_k")}, &alphaPerK, &alphaKey);

        if (lM <= 0.0 || sMm2 <= 0.0 || uV <= 0.0 || cosPhi <= 0.0 || cosPhi > 1.0 || maxDropPct <= 0.0
            || x0OhmPerKm < 0.0 || tempC < -40.0 || tempC > 250.0 || alphaPerK < 0.0 || alphaPerK > 0.01) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Inputs out of domain: require L_m > 0, S_mm2 > 0, U_v > 0, 0 < cos_phi <= 1, X0_ohm_per_km >= 0, -40 <= temp_c <= 250."));
        }

        double iA = iAIn;
        if (hasP) {
            if (pKwIn <= 0.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("P_kw must be > 0."));
            }
            const double iFromP = (phases == 3)
                ? (pKwIn * 1000.0) / (std::sqrt(3.0) * uV * cosPhi)
                : (pKwIn * 1000.0) / (uV * cosPhi);
            if (hasI) {
                if (iAIn <= 0.0) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("I_a must be > 0."));
                }
                const double relDiff = std::fabs(iFromP - iAIn) / std::max(iFromP, iAIn);
                if (relDiff > 0.05) {
                    return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                                      QStringLiteral("Contradictory I_a (%1 A) and P_kw-derived current (%2 A).")
                                          .arg(iAIn, 0, 'f', 2)
                                          .arg(iFromP, 0, 'f', 2));
                }
            } else {
                iA = iFromP;
            }
        } else if (iA <= 0.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("I_a must be > 0."));
        }

        const double rhoEff = rho * (1.0 + alphaPerK * (tempC - 20.0));
        const double sinPhi = std::sqrt(std::max(0.0, 1.0 - cosPhi * cosPhi));
        const double factor = (phases == 3) ? std::sqrt(3.0) : 2.0;
        const double dUResV = factor * iA * (rhoEff * lM / sMm2) * cosPhi;
        const double dUReactV = factor * iA * ((x0OhmPerKm / 1000.0) * lM) * sinPhi;
        const double dUV = dUResV + dUReactV;
        const double dUPct = (dUV / uV) * 100.0;

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = QStringLiteral("%1 (%2)").arg(meta.methodologySource, profile.standardRef);
        r.roundingRule = meta.roundingRule;
        r.resolvedInputs = {
            AiCalcInputValue{QStringLiteral("L_m"), lM, QStringLiteral("m"),
                             resolveSource(inputSources, QStringLiteral("L_m"), lKey, QStringLiteral("manual")), true},
            AiCalcInputValue{QStringLiteral("S_mm2"), sMm2, QStringLiteral("mm2"),
                             resolveSource(inputSources, QStringLiteral("S_mm2"), sKey, QStringLiteral("manual")), true},
            AiCalcInputValue{QStringLiteral("I_a"), iA, QStringLiteral("A"),
                             hasI ? resolveSource(inputSources, QStringLiteral("I_a"), iKey, QStringLiteral("manual"))
                                  : QStringLiteral("derived"), hasI},
            AiCalcInputValue{QStringLiteral("U_v"), uV, QStringLiteral("V"),
                             hasU ? resolveSource(inputSources, QStringLiteral("U_v"), uKey, QStringLiteral("manual"))
                                  : QStringLiteral("profile_default"), hasU},
            AiCalcInputValue{QStringLiteral("phases"), static_cast<double>(phases), QStringLiteral("1"),
                             hasPhases ? resolveSource(inputSources, QStringLiteral("phases"), phKey, QStringLiteral("manual"))
                                       : QStringLiteral("profile_default"), hasPhases},
            AiCalcInputValue{QStringLiteral("cos_phi"), cosPhi, QStringLiteral("1"),
                             hasCos ? resolveSource(inputSources, QStringLiteral("cos_phi"), cosKey, QStringLiteral("manual"))
                                    : QStringLiteral("profile_default"), hasCos},
            AiCalcInputValue{QStringLiteral("max_voltage_drop_pct"), maxDropPct, QStringLiteral("%"),
                             hasMaxDrop ? resolveSource(inputSources, QStringLiteral("max_voltage_drop_pct"), maxDropKey, QStringLiteral("manual"))
                                        : QStringLiteral("profile_default"), hasMaxDrop},
            AiCalcInputValue{QStringLiteral("X0_ohm_per_km"), x0OhmPerKm, QStringLiteral("Ohm/km"),
                             hasX0 ? resolveSource(inputSources, QStringLiteral("X0_ohm_per_km"), x0Key, QStringLiteral("manual"))
                                   : QStringLiteral("assumption"), hasX0},
            AiCalcInputValue{QStringLiteral("temp_c"), tempC, QStringLiteral("C"),
                             hasTemp ? resolveSource(inputSources, QStringLiteral("temp_c"), tempKey, QStringLiteral("manual"))
                                     : QStringLiteral("assumption"), hasTemp}
        };
        if (hasAlpha) {
            r.resolvedInputs.append(AiCalcInputValue{QStringLiteral("alpha_per_k"), alphaPerK, QStringLiteral("1/K"),
                resolveSource(inputSources, QStringLiteral("alpha_per_k"), alphaKey, QStringLiteral("manual")), true});
        }
        r.outputs.insert(QStringLiteral("I_a"), roundDecimals(iA, 2));
        r.outputUnits.insert(QStringLiteral("I_a"), QStringLiteral("A"));
        r.outputs.insert(QStringLiteral("dU_resistive_v"), roundDecimals(dUResV, 3));
        r.outputUnits.insert(QStringLiteral("dU_resistive_v"), QStringLiteral("V"));
        r.outputs.insert(QStringLiteral("dU_reactive_v"), roundDecimals(dUReactV, 3));
        r.outputUnits.insert(QStringLiteral("dU_reactive_v"), QStringLiteral("V"));
        r.outputs.insert(QStringLiteral("dU_v"), roundDecimals(dUV, 3));
        r.outputUnits.insert(QStringLiteral("dU_v"), QStringLiteral("V"));
        r.outputs.insert(QStringLiteral("dU_percent"), roundDecimals(dUPct, 2));
        r.outputUnits.insert(QStringLiteral("dU_percent"), QStringLiteral("%"));
        r.outputs.insert(QStringLiteral("rho_ohm_mm2_m"), roundDecimals(rhoEff, 6));
        r.outputUnits.insert(QStringLiteral("rho_ohm_mm2_m"), QStringLiteral("Ohm*mm2/m"));
        if (dUPct > maxDropPct) {
            r.warnings.append(QStringLiteral("Voltage drop %1% exceeds profile limit %2%.")
                                  .arg(roundDecimals(dUPct, 2), 0, 'f', 2)
                                  .arg(maxDropPct, 0, 'f', 2));
        }
        return r;
    }

    if (canonicalProc == QStringLiteral("heat_loss_radiators")) {
        double tInsideC = 20.0;
        QString tInKey;
        const bool hasTIn = tryReadNumber(inputs, {QStringLiteral("t_inside_c"), QStringLiteral("t_in_c")}, &tInsideC, &tInKey);
        if (tInsideC < -10.0 || tInsideC > 50.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("t_inside_c must be within [-10, 50] C."));
        }

        double tOutsideC = 0.0;
        QString tOutKey;
        const bool hasTOut = tryReadNumber(inputs, {QStringLiteral("t_outside_c"), QStringLiteral("t_out_c")}, &tOutsideC, &tOutKey);

        double deltaTK = 0.0;
        QString dTKey;
        const bool hasDeltaT = tryReadNumber(inputs, {QStringLiteral("delta_t_k"), QStringLiteral("dT_k")}, &deltaTK, &dTKey);

        if (!hasTOut && !hasDeltaT) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing required temperature input: t_outside_c or delta_t_k."),
                              {QStringLiteral("t_outside_c|delta_t_k")});
        }
        if (hasTOut && hasDeltaT) {
            const double expectedDt = tInsideC - tOutsideC;
            if (std::fabs(expectedDt - deltaTK) > 0.5) {
                return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                                  QStringLiteral("Contradictory t_inside_c/t_outside_c (%1 K) and delta_t_k (%2 K).")
                                      .arg(expectedDt, 0, 'f', 1)
                                      .arg(deltaTK, 0, 'f', 1));
            }
        }
        if (!hasDeltaT) {
            deltaTK = tInsideC - tOutsideC;
        }
        if (deltaTK <= 0.0 || deltaTK > 120.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Design temperature difference delta_t_k must be in (0, 120] K."));
        }

        double reserveCoeff = 1.10;
        QString resKey;
        const bool hasRes = tryReadNumber(inputs, {QStringLiteral("reserve_coeff")}, &reserveCoeff, &resKey);
        if (reserveCoeff < 1.0 || reserveCoeff > 1.5) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("reserve_coeff must be within [1.0, 1.5]."));
        }

        struct EnvelopePiece
        {
            QString name;
            double areaM2 = 0.0;
            double uWm2K = 0.0;
            double nFactor = 1.0;
            double addCoeff = 0.0;
            double qW = 0.0;
        };
        QList<EnvelopePiece> pieces;

        if (inputs.contains(QStringLiteral("envelope_items"))) {
            if (!inputs.value(QStringLiteral("envelope_items")).isArray()) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("envelope_items must be a JSON array."));
            }
            const QJsonArray arr = inputs.value(QStringLiteral("envelope_items")).toArray();
            if (arr.isEmpty()) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("envelope_items array must not be empty."));
            }
            for (int i = 0; i < arr.size(); ++i) {
                if (!arr.at(i).isObject()) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("envelope_items[%1] must be an object.").arg(i));
                }
                const QJsonObject item = arr.at(i).toObject();
                const QString name = item.value(QStringLiteral("name")).toString(QStringLiteral("envelope_%1").arg(i + 1)).trimmed();
                double areaM2 = 0.0;
                if (!tryReadNumber(item, {QStringLiteral("area_m2"), QStringLiteral("area")}, &areaM2)) {
                    return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                      QStringLiteral("envelope_items[%1] missing area_m2.").arg(i),
                                      {QStringLiteral("envelope_items[%1].area_m2").arg(i)});
                }
                if (areaM2 <= 0.0) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("envelope_items[%1].area_m2 must be > 0.").arg(i));
                }
                double rVal = 0.0, uVal = 0.0;
                const bool hasR = tryReadNumber(item, {QStringLiteral("R_m2kw"), QStringLiteral("r_m2kw"), QStringLiteral("R")}, &rVal);
                const bool hasU = tryReadNumber(item, {QStringLiteral("U_w_m2k"), QStringLiteral("u_w_m2k"), QStringLiteral("U")}, &uVal);
                if (!hasR && !hasU) {
                    return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                      QStringLiteral("envelope_items[%1] missing R_m2kw or U_w_m2k.").arg(i),
                                      {QStringLiteral("envelope_items[%1].R_m2kw|U_w_m2k").arg(i)});
                }
                if ((hasR && rVal <= 0.0) || (hasU && uVal <= 0.0)) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("Thermal resistance R and U-value must be > 0."));
                }
                if (hasR && hasU) {
                    const double uFromR = 1.0 / rVal;
                    if (std::fabs(uFromR - uVal) / std::max(uFromR, uVal) > 0.02) {
                        return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                                          QStringLiteral("Contradictory R_m2kw and U_w_m2k in envelope_items[%1].").arg(i));
                    }
                }
                double nFac = 1.0;
                tryReadNumber(item, {QStringLiteral("n_factor"), QStringLiteral("n_temp_factor")}, &nFac);
                double addC = 0.0;
                tryReadNumber(item, {QStringLiteral("add_coeff"), QStringLiteral("orient_coeff")}, &addC);
                if (nFac <= 0.0 || nFac > 1.0 || addC < 0.0 || addC > 0.5) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("envelope_items[%1] n_factor must be in (0,1] and add_coeff in [0,0.5].").arg(i));
                }
                const double uEff = hasU ? uVal : (1.0 / rVal);
                const double qW = areaM2 * uEff * nFac * (1.0 + addC) * deltaTK;
                pieces.append(EnvelopePiece{name, areaM2, uEff, nFac, addC, qW});
            }
        } else {
            struct FlatSpec { QString prefix; QString title; };
            const QList<FlatSpec> flatSpecs = {
                {QStringLiteral("wall"), QStringLiteral("wall")},
                {QStringLiteral("window"), QStringLiteral("window")},
                {QStringLiteral("roof"), QStringLiteral("roof")},
                {QStringLiteral("floor"), QStringLiteral("floor")}
            };
            for (const FlatSpec& fs : flatSpecs) {
                double areaM2 = 0.0;
                if (!tryReadNumber(inputs, {QStringLiteral("%1_area_m2").arg(fs.prefix)}, &areaM2)) {
                    continue;
                }
                if (areaM2 <= 0.0) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("%1_area_m2 must be > 0.").arg(fs.prefix));
                }
                double rVal = 0.0, uVal = 0.0;
                const bool hasR = tryReadNumber(inputs, {QStringLiteral("R_%1").arg(fs.prefix), QStringLiteral("%1_R").arg(fs.prefix)}, &rVal);
                const bool hasU = tryReadNumber(inputs, {QStringLiteral("U_%1").arg(fs.prefix), QStringLiteral("%1_U").arg(fs.prefix)}, &uVal);
                if (!hasR && !hasU) {
                    return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                      QStringLiteral("Missing thermal resistance R_%1 or U_%1 for %1_area_m2.").arg(fs.prefix),
                                      {QStringLiteral("R_%1|U_%1").arg(fs.prefix)});
                }
                if ((hasR && rVal <= 0.0) || (hasU && uVal <= 0.0)) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("R_%1 and U_%1 must be > 0.").arg(fs.prefix));
                }
                if (hasR && hasU) {
                    const double uFromR = 1.0 / rVal;
                    if (std::fabs(uFromR - uVal) / std::max(uFromR, uVal) > 0.02) {
                        return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                                          QStringLiteral("Contradictory R_%1 and U_%1.").arg(fs.prefix));
                    }
                }
                double nFac = 1.0;
                tryReadNumber(inputs, {QStringLiteral("n_%1").arg(fs.prefix)}, &nFac);
                if (nFac <= 0.0 || nFac > 1.0) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("n_%1 must be in (0, 1].").arg(fs.prefix));
                }
                const double uEff = hasU ? uVal : (1.0 / rVal);
                const double qW = areaM2 * uEff * nFac * deltaTK;
                pieces.append(EnvelopePiece{fs.title, areaM2, uEff, nFac, 0.0, qW});
            }
            if (pieces.isEmpty()) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("Missing envelope data: provide envelope_items or wall_area_m2 + R_wall|U_wall."),
                                  {QStringLiteral("envelope_items|wall_area_m2")});
            }
        }

        double qTransW = 0.0;
        QJsonArray envDetails;
        for (const EnvelopePiece& p : pieces) {
            qTransW += p.qW;
            envDetails.append(QJsonObject{
                {QStringLiteral("name"), p.name},
                {QStringLiteral("area_m2"), roundDecimals(p.areaM2, 2)},
                {QStringLiteral("U_w_m2k"), roundDecimals(p.uWm2K, 3)},
                {QStringLiteral("n_factor"), roundDecimals(p.nFactor, 2)},
                {QStringLiteral("q_w"), roundDecimals(p.qW, 1)}
            });
        }

        double roomAreaM2 = 0.0;
        QString roomAreaKey;
        const bool hasRoomArea = tryReadNumber(inputs, {QStringLiteral("room_area_m2"), QStringLiteral("floor_area_m2")}, &roomAreaM2, &roomAreaKey);
        if (hasRoomArea && roomAreaM2 <= 0.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("room_area_m2 must be > 0."));
        }

        double ach = 0.0;
        QString achKey;
        const bool hasAch = tryReadNumber(inputs, {QStringLiteral("air_changes_h"), QStringLiteral("infiltration_ach"), QStringLiteral("n_ach")}, &ach, &achKey);
        if (hasAch && (ach < 0.0 || ach > 20.0)) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("air_changes_h must be within [0, 20] 1/h."));
        }

        double roomVolumeM3 = 0.0;
        QString volKey;
        bool hasVol = tryReadNumber(inputs, {QStringLiteral("room_volume_m3"), QStringLiteral("volume_m3")}, &roomVolumeM3, &volKey);
        if (hasVol && roomVolumeM3 <= 0.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("room_volume_m3 must be > 0."));
        }
        if (!hasVol && hasRoomArea) {
            double ceilH = 0.0;
            if (tryReadNumber(inputs, {QStringLiteral("ceiling_height_m"), QStringLiteral("H_m")}, &ceilH)) {
                if (ceilH <= 0.0 || ceilH > 30.0) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("ceiling_height_m must be in (0, 30] m."));
                }
                roomVolumeM3 = roomAreaM2 * ceilH;
                hasVol = true;
                volKey = QStringLiteral("derived");
            }
        }
        if (hasAch && ach > 0.0 && !hasVol) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("air_changes_h > 0 requires room_volume_m3 (or room_area_m2 + ceiling_height_m)."),
                              {QStringLiteral("room_volume_m3")});
        }

        double qInfilW = 0.0;
        if (hasAch && ach > 0.0) {
            const double rhoAir = 353.0 / (273.15 + tInsideC);
            qInfilW = (rhoAir * 1005.0 / 3600.0) * roomVolumeM3 * ach * deltaTK;
        }
        const double qTotalW = (qTransW + qInfilW) * reserveCoeff;

        double tSupplyC = 75.0, tReturnC = 55.0;
        const bool hasSup = tryReadNumber(inputs, {QStringLiteral("t_supply_c")}, &tSupplyC);
        const bool hasRet = tryReadNumber(inputs, {QStringLiteral("t_return_c")}, &tReturnC);
        double radDtK = 0.0;
        QString radDtKey;
        const bool hasRadDt = tryReadNumber(inputs, {QStringLiteral("delta_t_rad_k")}, &radDtK, &radDtKey);
        if (hasSup || hasRet) {
            if (tSupplyC <= tReturnC || 0.5 * (tSupplyC + tReturnC) <= tInsideC) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Require t_supply_c > t_return_c and mean coolant temp > t_inside_c."));
            }
        }
        const double computedRadDt = 0.5 * (tSupplyC + tReturnC) - tInsideC;
        if (hasRadDt && (hasSup || hasRet) && std::fabs(radDtK - computedRadDt) > 0.5) {
            return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                              QStringLiteral("Contradictory t_supply_c/t_return_c head (%1 K) and delta_t_rad_k (%2 K).")
                                  .arg(computedRadDt, 0, 'f', 1)
                                  .arg(radDtK, 0, 'f', 1));
        }
        const double effRadDt = hasRadDt ? radDtK : computedRadDt;
        if (effRadDt <= 5.0 || effRadDt > 120.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Radiator temperature head delta_t_rad_k must be in (5, 120] K."));
        }

        double secNomW = 180.0, nomDtK = 70.0, radExpN = 1.30, maxSecVal = 12.0;
        tryReadNumber(inputs, {QStringLiteral("section_nominal_w")}, &secNomW);
        tryReadNumber(inputs, {QStringLiteral("nominal_delta_t_k")}, &nomDtK);
        tryReadNumber(inputs, {QStringLiteral("radiator_exponent_n")}, &radExpN);
        tryReadNumber(inputs, {QStringLiteral("max_sections_per_radiator")}, &maxSecVal);
        const int maxSecPerRad = static_cast<int>(std::llround(maxSecVal));
        if (secNomW <= 10.0 || secNomW > 5000.0 || nomDtK < 20.0 || nomDtK > 90.0
            || radExpN < 1.0 || radExpN > 1.6 || maxSecPerRad < 2 || maxSecPerRad > 30
            || std::fabs(maxSecVal - maxSecPerRad) > 1e-9) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Invalid radiator parameters (section_nominal_w, nominal_delta_t_k, radiator_exponent_n, max_sections_per_radiator)."));
        }

        const double secActualW = secNomW * std::pow(effRadDt / nomDtK, radExpN);
        const int sectionsReq = std::max(1, static_cast<int>(std::ceil(qTotalW / secActualW)));
        const int radiatorCount = (sectionsReq + maxSecPerRad - 1) / maxSecPerRad;
        const double installedPowerW = sectionsReq * secActualW;

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = meta.methodologySource;
        r.roundingRule = meta.roundingRule;
        r.resolvedInputs = {
            AiCalcInputValue{QStringLiteral("t_inside_c"), tInsideC, QStringLiteral("C"),
                             hasTIn ? resolveSource(inputSources, QStringLiteral("t_inside_c"), tInKey, QStringLiteral("manual"))
                                    : QStringLiteral("profile_default"), hasTIn},
            AiCalcInputValue{QStringLiteral("delta_t_k"), deltaTK, QStringLiteral("K"),
                             hasDeltaT ? resolveSource(inputSources, QStringLiteral("delta_t_k"), dTKey, QStringLiteral("manual"))
                                       : QStringLiteral("derived"), true},
            AiCalcInputValue{QStringLiteral("reserve_coeff"), reserveCoeff, QStringLiteral("1"),
                             hasRes ? resolveSource(inputSources, QStringLiteral("reserve_coeff"), resKey, QStringLiteral("manual"))
                                    : QStringLiteral("profile_default"), hasRes},
            AiCalcInputValue{QStringLiteral("delta_t_rad_k"), effRadDt, QStringLiteral("K"),
                             hasRadDt ? resolveSource(inputSources, QStringLiteral("delta_t_rad_k"), radDtKey, QStringLiteral("manual"))
                                      : QStringLiteral("derived"), hasRadDt || hasSup || hasRet}
        };
        if (hasTOut) {
            r.resolvedInputs.append(AiCalcInputValue{QStringLiteral("t_outside_c"), tOutsideC, QStringLiteral("C"),
                resolveSource(inputSources, QStringLiteral("t_outside_c"), tOutKey, QStringLiteral("manual")), true});
        }
        r.outputs.insert(QStringLiteral("transmission_loss_w"), roundDecimals(qTransW, 1));
        r.outputUnits.insert(QStringLiteral("transmission_loss_w"), QStringLiteral("W"));
        r.outputs.insert(QStringLiteral("infiltration_loss_w"), roundDecimals(qInfilW, 1));
        r.outputUnits.insert(QStringLiteral("infiltration_loss_w"), QStringLiteral("W"));
        r.outputs.insert(QStringLiteral("total_heat_loss_w"), roundDecimals(qTotalW, 1));
        r.outputUnits.insert(QStringLiteral("total_heat_loss_w"), QStringLiteral("W"));
        r.outputs.insert(QStringLiteral("delta_t_k"), roundDecimals(deltaTK, 1));
        r.outputUnits.insert(QStringLiteral("delta_t_k"), QStringLiteral("K"));
        r.outputs.insert(QStringLiteral("delta_t_rad_k"), roundDecimals(effRadDt, 1));
        r.outputUnits.insert(QStringLiteral("delta_t_rad_k"), QStringLiteral("K"));
        r.outputs.insert(QStringLiteral("section_power_w"), roundDecimals(secActualW, 1));
        r.outputUnits.insert(QStringLiteral("section_power_w"), QStringLiteral("W"));
        r.outputs.insert(QStringLiteral("sections_required"), static_cast<double>(sectionsReq));
        r.outputUnits.insert(QStringLiteral("sections_required"), QStringLiteral("pcs"));
        r.outputs.insert(QStringLiteral("radiator_count"), static_cast<double>(radiatorCount));
        r.outputUnits.insert(QStringLiteral("radiator_count"), QStringLiteral("pcs"));
        r.outputs.insert(QStringLiteral("installed_power_w"), roundDecimals(installedPowerW, 1));
        r.outputUnits.insert(QStringLiteral("installed_power_w"), QStringLiteral("W"));
        if (hasRoomArea) {
            const double qPerM2 = qTotalW / roomAreaM2;
            r.outputs.insert(QStringLiteral("q_per_m2_w"), roundDecimals(qPerM2, 1));
            r.outputUnits.insert(QStringLiteral("q_per_m2_w"), QStringLiteral("W/m2"));
            if (qPerM2 > 120.0) {
                r.warnings.append(QStringLiteral("Удельные теплопотери %1 Вт/м2 превышают 120 Вт/м2 — проверьте сопротивление теплопередаче ограждений по СП 50.13330.")
                                      .arg(roundDecimals(qPerM2, 1), 0, 'f', 1));
            }
        }
        if (effRadDt < 25.0) {
            r.warnings.append(QStringLiteral("Низкотемпературный тепловой напор ΔT=%1 K существенно снижает теплоотдачу секции.")
                                  .arg(roundDecimals(effRadDt, 1), 0, 'f', 1));
        }
        r.details = QJsonObject{
            {QStringLiteral("envelopes"), envDetails},
            {QStringLiteral("section_nominal_w"), secNomW},
            {QStringLiteral("nominal_delta_t_k"), nomDtK},
            {QStringLiteral("radiator_exponent_n"), radExpN},
            {QStringLiteral("max_sections_per_radiator"), maxSecPerRad}
        };
        return r;
    }

    if (canonicalProc == QStringLiteral("electrical_groups_load_drop")) {
        if (!inputs.contains(QStringLiteral("groups"))) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing required input: groups array."),
                              {QStringLiteral("groups")});
        }
        if (!inputs.value(QStringLiteral("groups")).isArray()) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("groups must be a JSON array."));
        }
        const QJsonArray groupsArr = inputs.value(QStringLiteral("groups")).toArray();
        if (groupsArr.isEmpty()) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("groups array must not be empty."));
        }

        double panelSim = 1.0;
        QString simKey;
        const bool hasSim = tryReadNumber(inputs, {QStringLiteral("panel_simultaneity"), QStringLiteral("panel_kd")}, &panelSim, &simKey);
        if (panelSim <= 0.0 || panelSim > 1.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("panel_simultaneity must be in (0, 1]."));
        }

        double panelUV = profile.threePhaseVoltageV;
        QString panelUKey;
        const bool hasPanelU = tryReadNumber(inputs, {QStringLiteral("panel_U_v")}, &panelUV, &panelUKey);
        if (panelUV <= 0.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("panel_U_v must be > 0."));
        }

        double maxDropPct = profile.defaultMaxDropPct;
        QString maxDropKey;
        const bool hasMaxDrop = tryReadNumber(inputs, {QStringLiteral("max_voltage_drop_pct")}, &maxDropPct, &maxDropKey);
        if (maxDropPct <= 0.0 || maxDropPct > 20.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("max_voltage_drop_pct must be in (0, 20]."));
        }

        const QString defaultMatRaw = inputs.value(QStringLiteral("material")).toString(QStringLiteral("cu")).trimmed().toLower();
        auto resolveRho = [&](const QString& m, double* outRho, bool* outIsCu) -> bool {
            if (m == QStringLiteral("cu") || m == QStringLiteral("медь") || m == QStringLiteral("copper")) {
                *outRho = profile.rhoCuOhmMm2PerM;
                if (outIsCu) *outIsCu = true;
                return true;
            }
            if (m == QStringLiteral("al") || m == QStringLiteral("алюминий") || m == QStringLiteral("aluminum")) {
                *outRho = profile.rhoAlOhmMm2PerM;
                if (outIsCu) *outIsCu = false;
                return true;
            }
            return false;
        };
        double tmpRho = 0.0;
        if (!resolveRho(defaultMatRaw, &tmpRho, nullptr)) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported material '%1' (expected cu or al).").arg(defaultMatRaw));
        }

        double feederLM = 0.0, feederSMm2 = 0.0;
        const bool hasFeederL = tryReadNumber(inputs, {QStringLiteral("feeder_L_m")}, &feederLM);
        const bool hasFeederS = tryReadNumber(inputs, {QStringLiteral("feeder_S_mm2")}, &feederSMm2);
        if (hasFeederL != hasFeederS) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Feeder check requires both feeder_L_m and feeder_S_mm2."),
                              {hasFeederL ? QStringLiteral("feeder_S_mm2") : QStringLiteral("feeder_L_m")});
        }
        double defaultX0 = 0.0;
        tryReadNumber(inputs, {QStringLiteral("X0_ohm_per_km"), QStringLiteral("x0_ohm_per_km")}, &defaultX0);
        double feederX0 = defaultX0;
        tryReadNumber(inputs, {QStringLiteral("feeder_X0_ohm_per_km"), QStringLiteral("feeder_x0_ohm_per_km")}, &feederX0);
        double tempC = 20.0;
        tryReadNumber(inputs, {QStringLiteral("temp_c"), QStringLiteral("conductor_temp_c")}, &tempC);
        const bool autoUpgradeCable = inputs.value(QStringLiteral("auto_upgrade_cable")).toBool(false);
        double customAlpha = -1.0;
        const bool hasCustomAlpha = tryReadNumber(inputs, {QStringLiteral("alpha_per_k")}, &customAlpha);
        if (defaultX0 < 0.0 || feederX0 < 0.0 || tempC < -40.0 || tempC > 250.0 || (hasCustomAlpha && (customAlpha < 0.0 || customAlpha > 0.01))) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("X0_ohm_per_km >= 0 and temp_c in [-40, 250] required."));
        }
        auto alphaFor = [&](bool isCu) -> double {
            return hasCustomAlpha ? customAlpha : (isCu ? 0.00393 : 0.00403);
        };

        double feederRho = tmpRho;
        bool feederIsCu = true;
        if (hasFeederL) {
            if (feederLM <= 0.0 || feederSMm2 <= 0.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("feeder_L_m and feeder_S_mm2 must be > 0."));
            }
            const QString feederMat = inputs.value(QStringLiteral("feeder_material")).toString(defaultMatRaw).trimmed().toLower();
            if (!resolveRho(feederMat, &feederRho, &feederIsCu)) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Unsupported feeder_material '%1'.").arg(feederMat));
            }
        }

        auto pickMcbRating = [](double iDesign) -> int {
            static constexpr std::array<int, 16> kMcb = {6, 10, 16, 20, 25, 32, 40, 50, 63, 80, 100, 125, 160, 200, 250, 400};
            const double target = iDesign * 1.1;
            for (int rVal : kMcb) {
                if (static_cast<double>(rVal) >= target) {
                    return rVal;
                }
            }
            return 400;
        };
        struct CableAmpRow { double s; double cuA; };
        static constexpr std::array<CableAmpRow, 15> kCableAmpTable = {{
            {1.5, 15.0}, {2.5, 21.0}, {4.0, 27.0}, {6.0, 34.0}, {10.0, 50.0},
            {16.0, 70.0}, {25.0, 85.0}, {35.0, 100.0}, {50.0, 135.0}, {70.0, 175.0},
            {95.0, 215.0}, {120.0, 245.0}, {150.0, 280.0}, {185.0, 320.0}, {240.0, 370.0}
        }};
        auto conservativeCableLimit = [](double sMm2, bool isCu) -> double {
            double limit = 0.0;
            for (const CableAmpRow& row : kCableAmpTable) {
                if (sMm2 >= row.s - 1e-6) {
                    limit = row.cuA;
                }
            }
            if (limit <= 0.0) {
                limit = sMm2 * 8.0;
            }
            return isCu ? limit : (limit * 0.78);
        };
        auto pickCableSectionForAmpacity = [](double minA, bool isCu) -> double {
            for (const CableAmpRow& row : kCableAmpTable) {
                const double iz = isCu ? row.cuA : (row.cuA * 0.78);
                if (iz >= minA - 1e-9) {
                    return row.s;
                }
            }
            return 240.0;
        };

        double sumPInst = 0.0, sumPCalc = 0.0, sumQCalc = 0.0, maxGroupDropPct = 0.0;
        bool allGroupsCoordinatedOk = true;
        QStringList warnings;
        QJsonArray groupDetails;

        for (int i = 0; i < groupsArr.size(); ++i) {
            if (!groupsArr.at(i).isObject()) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("groups[%1] must be a JSON object.").arg(i));
            }
            const QJsonObject g = groupsArr.at(i).toObject();
            const QString gName = g.value(QStringLiteral("name")).toString(
                g.value(QStringLiteral("id")).toString(QStringLiteral("Gr%1").arg(i + 1))).trimmed();

            double pKw = 0.0;
            if (!tryReadNumber(g, {QStringLiteral("P_kw"), QStringLiteral("p_kw")}, &pKw)) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("groups[%1] (%2) missing P_kw.").arg(i).arg(gName),
                                  {QStringLiteral("groups[%1].P_kw").arg(i)});
            }
            double lM = 0.0;
            QString lKey;
            AiCalcResult lErr;
            const bool hasL = tryResolveLengthMeters(g, &lM, &lKey, &lErr);
            if (!hasL && lErr.status == AiCalcStatus::OutOfDomain) {
                lErr.procedureId = meta.id;
                lErr.procedureVersion = meta.version;
                lErr.calcProfileId = profile.id;
                return lErr;
            }
            if (!hasL) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("groups[%1] (%2) missing L_m.").arg(i).arg(gName),
                                  {QStringLiteral("groups[%1].L_m").arg(i)});
            }
            double sMm2 = 0.0;
            if (!tryReadNumber(g, {QStringLiteral("S_mm2"), QStringLiteral("s_mm2")}, &sMm2)) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("groups[%1] (%2) missing S_mm2.").arg(i).arg(gName),
                                  {QStringLiteral("groups[%1].S_mm2").arg(i)});
            }

            double phasesVal = 1.0;
            tryReadNumber(g, {QStringLiteral("phases")}, &phasesVal);
            const int phases = static_cast<int>(std::llround(phasesVal));
            if (std::fabs(phasesVal - phases) > 1e-9 || (phases != 1 && phases != 3)) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("groups[%1].phases must be 1 or 3.").arg(i));
            }

            double kd = 1.0;
            tryReadNumber(g, {QStringLiteral("kd"), QStringLiteral("demand_factor")}, &kd);
            double cosPhi = profile.defaultCosPhi;
            tryReadNumber(g, {QStringLiteral("cos_phi")}, &cosPhi);
            double uV = (phases == 3) ? profile.threePhaseVoltageV : profile.singlePhaseVoltageV;
            tryReadNumber(g, {QStringLiteral("U_v"), QStringLiteral("u_v")}, &uV);
            double gX0 = defaultX0;
            tryReadNumber(g, {QStringLiteral("X0_ohm_per_km"), QStringLiteral("x0_ohm_per_km")}, &gX0);
            const QString gMat = g.value(QStringLiteral("material")).toString(defaultMatRaw).trimmed().toLower();
            double rho = 0.0;
            bool isCu = true;
            if (!resolveRho(gMat, &rho, &isCu)) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Unsupported material '%1' in groups[%2].").arg(gMat).arg(i));
            }

            if (pKw <= 0.0 || lM <= 0.0 || sMm2 <= 0.0 || uV <= 0.0 || gX0 < 0.0
                || kd <= 0.0 || kd > 1.0 || cosPhi <= 0.0 || cosPhi > 1.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("groups[%1] (%2) parameters out of domain.").arg(i).arg(gName));
            }

            const double pCalc = pKw * kd;
            const double sinPhi = std::sqrt(std::max(0.0, 1.0 - cosPhi * cosPhi));
            const double tanPhi = (cosPhi > 1e-9) ? (sinPhi / cosPhi) : 0.0;
            const double qCalc = pCalc * tanPhi;
            const double iA = (phases == 3)
                ? (pCalc * 1000.0) / (std::sqrt(3.0) * uV * cosPhi)
                : (pCalc * 1000.0) / (uV * cosPhi);

            double mcbOverride = 0.0;
            const bool hasMcbOverride = tryReadNumber(g, {QStringLiteral("mcb_a")}, &mcbOverride);
            const int mcbA = (hasMcbOverride && mcbOverride > 0.0)
                ? static_cast<int>(std::llround(mcbOverride))
                : pickMcbRating(iA);
            const double origAmpLimit = conservativeCableLimit(sMm2, isCu);
            const double requiredAmpForCoord = std::max(iA, static_cast<double>(mcbA));
            const double recSMm2 = std::max(sMm2, pickCableSectionForAmpacity(requiredAmpForCoord, isCu));
            const double recAmpLimit = conservativeCableLimit(recSMm2, isCu);

            const bool origCoordOk = (iA <= static_cast<double>(mcbA) + 1e-9)
                                  && (static_cast<double>(mcbA) <= origAmpLimit + 1e-9);
            bool cableUpgraded = false;
            double effSMm2 = sMm2;
            double effAmpLimit = origAmpLimit;
            bool coordOk = origCoordOk;
            if (!origCoordOk && autoUpgradeCable && iA <= static_cast<double>(mcbA) + 1e-9) {
                effSMm2 = recSMm2;
                effAmpLimit = recAmpLimit;
                cableUpgraded = (effSMm2 > sMm2 + 1e-9);
                coordOk = (static_cast<double>(mcbA) <= effAmpLimit + 1e-9);
            }
            if (!coordOk) {
                allGroupsCoordinatedOk = false;
            }

            const double rhoEff = rho * (1.0 + alphaFor(isCu) * (tempC - 20.0));
            const double factor = (phases == 3) ? std::sqrt(3.0) : 2.0;
            const double dUResV = factor * iA * (rhoEff * lM / effSMm2) * cosPhi;
            const double dUReactV = factor * iA * ((gX0 / 1000.0) * lM) * sinPhi;
            const double dUV = dUResV + dUReactV;
            const double dUPct = (dUV / uV) * 100.0;

            if (dUPct > maxDropPct) {
                warnings.append(QStringLiteral("Группа %1: потеря напряжения %2% превышает предел %3%.")
                                    .arg(gName)
                                    .arg(roundDecimals(dUPct, 2), 0, 'f', 2)
                                    .arg(maxDropPct, 0, 'f', 2));
            }
            if (iA > effAmpLimit) {
                warnings.append(QStringLiteral("Группа %1: расчётный ток %2 А превышает ориентировочный длительно допустимый ток жилы %3 мм2 (%4 А).")
                                    .arg(gName)
                                    .arg(roundDecimals(iA, 2), 0, 'f', 2)
                                    .arg(effSMm2, 0, 'g', 4)
                                    .arg(roundDecimals(effAmpLimit, 1), 0, 'f', 1));
            }
            if (!origCoordOk) {
                if (cableUpgraded) {
                    warnings.append(QStringLiteral("Группа %1: сечение автоматически повышено с %2 до %3 мм2 (Iz=%4 А) для выполнения условия Ib(%5 А) <= In(%6 А) <= Iz.")
                                        .arg(gName)
                                        .arg(sMm2, 0, 'g', 4)
                                        .arg(effSMm2, 0, 'g', 4)
                                        .arg(roundDecimals(effAmpLimit, 1), 0, 'f', 1)
                                        .arg(roundDecimals(iA, 2), 0, 'f', 2)
                                        .arg(mcbA));
                } else {
                    warnings.append(QStringLiteral("Группа %1: нарушение координации защиты Ib <= In <= Iz (Ib=%2 А, In=%3 А, Iz(%4 мм2)=%5 А). Рекомендуется сечение >= %6 мм2 (Iz=%7 А).")
                                        .arg(gName)
                                        .arg(roundDecimals(iA, 2), 0, 'f', 2)
                                        .arg(mcbA)
                                        .arg(sMm2, 0, 'g', 4)
                                        .arg(roundDecimals(origAmpLimit, 1), 0, 'f', 1)
                                        .arg(recSMm2, 0, 'g', 4)
                                        .arg(roundDecimals(recAmpLimit, 1), 0, 'f', 1));
                }
            }

            sumPInst += pKw;
            sumPCalc += pCalc;
            sumQCalc += qCalc;
            maxGroupDropPct = std::max(maxGroupDropPct, dUPct);

            QJsonObject gd{
                {QStringLiteral("name"), gName},
                {QStringLiteral("phases"), phases},
                {QStringLiteral("material"), gMat},
                {QStringLiteral("P_installed_kw"), roundDecimals(pKw, 2)},
                {QStringLiteral("P_calc_kw"), roundDecimals(pCalc, 2)},
                {QStringLiteral("Q_calc_kvar"), roundDecimals(qCalc, 2)},
                {QStringLiteral("I_a"), roundDecimals(iA, 2)},
                {QStringLiteral("S_mm2"), sMm2},
                {QStringLiteral("effective_S_mm2"), effSMm2},
                {QStringLiteral("L_m"), roundDecimals(lM, 2)},
                {QStringLiteral("dU_resistive_v"), roundDecimals(dUResV, 3)},
                {QStringLiteral("dU_reactive_v"), roundDecimals(dUReactV, 3)},
                {QStringLiteral("dU_v"), roundDecimals(dUV, 3)},
                {QStringLiteral("dU_percent"), roundDecimals(dUPct, 2)},
                {QStringLiteral("recommended_mcb_a"), mcbA},
                {QStringLiteral("cable_iz_a"), roundDecimals(effAmpLimit, 1)},
                {QStringLiteral("recommended_s_mm2"), recSMm2},
                {QStringLiteral("recommended_cable_iz_a"), roundDecimals(recAmpLimit, 1)},
                {QStringLiteral("ampacity_ok"), iA <= effAmpLimit},
                {QStringLiteral("coordination_ok"), coordOk},
                {QStringLiteral("cable_upgraded"), cableUpgraded},
                {QStringLiteral("drop_ok"), dUPct <= maxDropPct}
            };
            groupDetails.append(gd);
        }

        const double panelP = sumPCalc * panelSim;
        const double panelQ = sumQCalc * panelSim;
        const double panelS = std::hypot(panelP, panelQ);
        const double cosWeighted = (panelS > 1e-9) ? (panelP / panelS) : 1.0;
        const double sinWeighted = std::sqrt(std::max(0.0, 1.0 - cosWeighted * cosWeighted));
        const double iPanel3ph = (panelS * 1000.0) / (std::sqrt(3.0) * panelUV);
        const int mainMcbA = pickMcbRating(iPanel3ph);
        double feederDUPct = 0.0;
        bool feederCoordOk = true;
        double feederIz = 0.0;
        double recFeederS = feederSMm2;
        if (hasFeederL) {
            const double feederRhoEff = feederRho * (1.0 + alphaFor(feederIsCu) * (tempC - 20.0));
            const double feederDUV = std::sqrt(3.0) * iPanel3ph * feederLM
                * ((feederRhoEff / feederSMm2) * cosWeighted + (feederX0 / 1000.0) * sinWeighted);
            feederDUPct = (feederDUV / panelUV) * 100.0;
            feederIz = conservativeCableLimit(feederSMm2, feederIsCu);
            recFeederS = std::max(feederSMm2, pickCableSectionForAmpacity(std::max(iPanel3ph, static_cast<double>(mainMcbA)), feederIsCu));
            feederCoordOk = (iPanel3ph <= static_cast<double>(mainMcbA) + 1e-9)
                         && (static_cast<double>(mainMcbA) <= feederIz + 1e-9);
            if (!feederCoordOk) {
                warnings.append(QStringLiteral("Вводной кабель: нарушение координации Ib(%1 А) <= In(%2 А) <= Iz(%3 мм2=%4 А). Рекомендуется сечение >= %5 мм2.")
                                    .arg(roundDecimals(iPanel3ph, 2), 0, 'f', 2)
                                    .arg(mainMcbA)
                                    .arg(feederSMm2, 0, 'g', 4)
                                    .arg(roundDecimals(feederIz, 1), 0, 'f', 1)
                                    .arg(recFeederS, 0, 'g', 4));
            }
        }
        const double totalWorstDrop = feederDUPct + maxGroupDropPct;
        if (totalWorstDrop > maxDropPct && maxGroupDropPct <= maxDropPct) {
            warnings.append(QStringLiteral("Суммарное падение напряжения (питающая линия + группа) %1% превышает %2%.")
                                .arg(roundDecimals(totalWorstDrop, 2), 0, 'f', 2)
                                .arg(maxDropPct, 0, 'f', 2));
        }

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = QStringLiteral("%1 (%2)").arg(meta.methodologySource, profile.standardRef);
        r.roundingRule = meta.roundingRule;
        r.resolvedInputs = {
            AiCalcInputValue{QStringLiteral("panel_simultaneity"), panelSim, QStringLiteral("1"),
                             hasSim ? resolveSource(inputSources, QStringLiteral("panel_simultaneity"), simKey, QStringLiteral("manual"))
                                    : QStringLiteral("profile_default"), hasSim},
            AiCalcInputValue{QStringLiteral("panel_U_v"), panelUV, QStringLiteral("V"),
                             hasPanelU ? resolveSource(inputSources, QStringLiteral("panel_U_v"), panelUKey, QStringLiteral("manual"))
                                       : QStringLiteral("profile_default"), hasPanelU},
            AiCalcInputValue{QStringLiteral("max_voltage_drop_pct"), maxDropPct, QStringLiteral("%"),
                             hasMaxDrop ? resolveSource(inputSources, QStringLiteral("max_voltage_drop_pct"), maxDropKey, QStringLiteral("manual"))
                                        : QStringLiteral("profile_default"), hasMaxDrop}
        };
        r.outputs.insert(QStringLiteral("P_installed_kw"), roundDecimals(sumPInst, 2));
        r.outputUnits.insert(QStringLiteral("P_installed_kw"), QStringLiteral("kW"));
        r.outputs.insert(QStringLiteral("P_calc_kw"), roundDecimals(panelP, 2));
        r.outputUnits.insert(QStringLiteral("P_calc_kw"), QStringLiteral("kW"));
        r.outputs.insert(QStringLiteral("Q_calc_kvar"), roundDecimals(panelQ, 2));
        r.outputUnits.insert(QStringLiteral("Q_calc_kvar"), QStringLiteral("kvar"));
        r.outputs.insert(QStringLiteral("S_calc_kva"), roundDecimals(panelS, 2));
        r.outputUnits.insert(QStringLiteral("S_calc_kva"), QStringLiteral("kVA"));
        r.outputs.insert(QStringLiteral("cos_phi_weighted"), roundDecimals(cosWeighted, 3));
        r.outputUnits.insert(QStringLiteral("cos_phi_weighted"), QStringLiteral("1"));
        r.outputs.insert(QStringLiteral("I_panel_3ph_a"), roundDecimals(iPanel3ph, 2));
        r.outputUnits.insert(QStringLiteral("I_panel_3ph_a"), QStringLiteral("A"));
        r.outputs.insert(QStringLiteral("max_group_dU_percent"), roundDecimals(maxGroupDropPct, 2));
        r.outputUnits.insert(QStringLiteral("max_group_dU_percent"), QStringLiteral("%"));
        r.outputs.insert(QStringLiteral("feeder_dU_percent"), roundDecimals(feederDUPct, 2));
        r.outputUnits.insert(QStringLiteral("feeder_dU_percent"), QStringLiteral("%"));
        r.outputs.insert(QStringLiteral("total_worst_dU_percent"), roundDecimals(totalWorstDrop, 2));
        r.outputUnits.insert(QStringLiteral("total_worst_dU_percent"), QStringLiteral("%"));
        r.outputs.insert(QStringLiteral("group_count"), static_cast<double>(groupsArr.size()));
        r.outputUnits.insert(QStringLiteral("group_count"), QStringLiteral("pcs"));
        r.outputs.insert(QStringLiteral("recommended_main_mcb_a"), static_cast<double>(mainMcbA));
        r.outputUnits.insert(QStringLiteral("recommended_main_mcb_a"), QStringLiteral("A"));
        r.warnings = warnings;
        QJsonObject detailsObj{
            {QStringLiteral("groups"), groupDetails},
            {QStringLiteral("all_groups_coordinated_ok"), allGroupsCoordinatedOk},
            {QStringLiteral("temp_c"), tempC},
            {QStringLiteral("X0_ohm_per_km"), defaultX0}
        };
        if (hasFeederL) {
            detailsObj.insert(QStringLiteral("feeder_coordination_ok"), feederCoordOk);
            detailsObj.insert(QStringLiteral("feeder_iz_a"), roundDecimals(feederIz, 1));
            detailsObj.insert(QStringLiteral("recommended_feeder_s_mm2"), recFeederS);
        }
        r.details = detailsObj;
        return r;
    }

    if (canonicalProc == QStringLiteral("short_circuit_phase_zero")) {
        double lM = 0.0;
        QString lKey;
        AiCalcResult convErr;
        const bool hasL = tryResolveLengthMeters(inputs, &lM, &lKey, &convErr);
        if (!hasL && convErr.status == AiCalcStatus::OutOfDomain) {
            convErr.procedureId = meta.id;
            convErr.procedureVersion = meta.version;
            convErr.calcProfileId = profile.id;
            return convErr;
        }
        double sPhase = 0.0;
        QString sKey;
        const bool hasS = tryReadNumber(inputs, {QStringLiteral("S_mm2"), QStringLiteral("s_mm2"), QStringLiteral("S_phase_mm2")}, &sPhase, &sKey);
        QStringList missing;
        if (!hasL) missing.append(QStringLiteral("L_m|L_mm"));
        if (!hasS) missing.append(QStringLiteral("S_mm2"));
        if (!missing.isEmpty()) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing required input(s): %1.").arg(missing.join(QStringLiteral(", "))),
                              missing);
        }

        double sPe = sPhase;
        tryReadNumber(inputs, {QStringLiteral("S_pe_mm2"), QStringLiteral("s_pe_mm2")}, &sPe);
        double uPhase = profile.singlePhaseVoltageV;
        tryReadNumber(inputs, {QStringLiteral("U_phase_v"), QStringLiteral("u_phase_v")}, &uPhase);
        double uLine = profile.threePhaseVoltageV;
        tryReadNumber(inputs, {QStringLiteral("U_line_v"), QStringLiteral("u_line_v")}, &uLine);
        double x0Km = 0.08;
        tryReadNumber(inputs, {QStringLiteral("X0_ohm_per_km"), QStringLiteral("x0_ohm_per_km")}, &x0Km);
        double tempC = 20.0;
        tryReadNumber(inputs, {QStringLiteral("temp_c"), QStringLiteral("conductor_temp_c")}, &tempC);
        double cFactor = 0.95;
        tryReadNumber(inputs, {QStringLiteral("c_factor")}, &cFactor);
        double mcbA = 0.0;
        tryReadNumber(inputs, {QStringLiteral("mcb_a")}, &mcbA);
        const QString curveRaw = inputs.value(QStringLiteral("mcb_curve")).toString(QStringLiteral("C")).trimmed().toUpper();
        double kMag = 10.0;
        if (curveRaw == QStringLiteral("B")) {
            kMag = 5.0;
        } else if (curveRaw == QStringLiteral("C")) {
            kMag = 10.0;
        } else if (curveRaw == QStringLiteral("D")) {
            kMag = 20.0;
        } else {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported mcb_curve '%1' (expected B, C, or D).").arg(curveRaw));
        }

        auto resolveScMat = [&](const QString& mat, double* outRho, double* outAlpha) -> bool {
            const QString m = mat.trimmed().toLower();
            if (m == QStringLiteral("cu") || m == QStringLiteral("copper") || m == QStringLiteral("медь")) {
                *outRho = profile.rhoCuOhmMm2PerM;
                *outAlpha = 0.00393;
                return true;
            }
            if (m == QStringLiteral("al") || m == QStringLiteral("aluminum") || m == QStringLiteral("алюминий")) {
                *outRho = profile.rhoAlOhmMm2PerM;
                *outAlpha = 0.00403;
                return true;
            }
            return false;
        };

        const QString matRaw = inputs.value(QStringLiteral("material")).toString(QStringLiteral("cu"));
        const QString peMatRaw = inputs.value(QStringLiteral("pe_material")).toString(matRaw);
        double rhoPh = 0.0, alphaPh = 0.0, rhoPe = 0.0, alphaPe = 0.0;
        if (!resolveScMat(matRaw, &rhoPh, &alphaPh) || !resolveScMat(peMatRaw, &rhoPe, &alphaPe)) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported conductor material (expected cu or al)."));
        }
        double customAlpha = 0.0;
        if (tryReadNumber(inputs, {QStringLiteral("alpha_per_k")}, &customAlpha)) {
            if (customAlpha < 0.0 || customAlpha > 0.01) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("alpha_per_k must be in [0, 0.01]."));
            }
            alphaPh = customAlpha;
            alphaPe = customAlpha;
        }

        if (lM <= 0.0 || sPhase <= 0.0 || sPe <= 0.0 || uPhase <= 0.0 || uLine <= 0.0
            || x0Km < 0.0 || tempC < -40.0 || tempC > 250.0 || cFactor <= 0.5 || cFactor > 1.2 || mcbA < 0.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("short_circuit_phase_zero inputs out of domain."));
        }

        double rSysOhm = 0.015, xSysOhm = 0.025;
        double trKva = 0.0, trUkPct = 4.5;
        const bool hasTr = tryReadNumber(inputs, {QStringLiteral("transformer_kva")}, &trKva);
        tryReadNumber(inputs, {QStringLiteral("transformer_uk_pct")}, &trUkPct);
        QString sourceMode = QStringLiteral("default_upstream_impedance");
        if (hasTr) {
            if (trKva <= 0.0 || trUkPct <= 0.0 || trUkPct > 20.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("transformer_kva must be > 0 and transformer_uk_pct in (0, 20]."));
            }
            const double zTr = (trUkPct / 100.0) * (uLine * uLine) / (trKva * 1000.0);
            rSysOhm = zTr * 0.30;
            xSysOhm = zTr * std::sqrt(std::max(0.0, 1.0 - 0.30 * 0.30));
            sourceMode = QStringLiteral("transformer_uk");
        }
        double rSysMohm = 0.0, xSysMohm = 0.0;
        if (tryReadNumber(inputs, {QStringLiteral("r_sys_mohm")}, &rSysMohm)) {
            if (rSysMohm < 0.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("r_sys_mohm must be >= 0."));
            }
            rSysOhm = rSysMohm / 1000.0;
            sourceMode = QStringLiteral("explicit_system_impedance");
        }
        if (tryReadNumber(inputs, {QStringLiteral("x_sys_mohm")}, &xSysMohm)) {
            if (xSysMohm < 0.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("x_sys_mohm must be >= 0."));
            }
            xSysOhm = xSysMohm / 1000.0;
            sourceMode = QStringLiteral("explicit_system_impedance");
        }

        const double rhoPhEff = rhoPh * (1.0 + alphaPh * (tempC - 20.0));
        const double rhoPeEff = rhoPe * (1.0 + alphaPe * (tempC - 20.0));
        const double rPhase = rhoPhEff * lM / sPhase;
        const double rPe = rhoPeEff * lM / sPe;
        const double xCable = (x0Km / 1000.0) * lM;

        // Single-phase loop (phase + PE/N) and three-phase per-phase impedance
        const double rLoop = rSysOhm + rPhase + rPe;
        const double xLoop = xSysOhm + 2.0 * xCable;
        const double zLoop = std::hypot(rLoop, xLoop);
        const double iK1A = (zLoop > 1e-9) ? (cFactor * uPhase / zLoop) : 0.0;

        const double r3ph = rSysOhm + rPhase;
        const double x3ph = xSysOhm + xCable;
        const double z3ph = std::hypot(r3ph, x3ph);
        const double iK3A = (z3ph > 1e-9) ? (1.05 * uLine / (std::sqrt(3.0) * z3ph)) : 0.0;

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = QStringLiteral("%1 (%2)").arg(meta.methodologySource, profile.standardRef);
        r.roundingRule = meta.roundingRule;
        r.resolvedInputs = {
            AiCalcInputValue{QStringLiteral("L_m"), lM, QStringLiteral("m"),
                             resolveSource(inputSources, QStringLiteral("L_m"), lKey, QStringLiteral("manual")), true},
            AiCalcInputValue{QStringLiteral("S_mm2"), sPhase, QStringLiteral("mm2"),
                             resolveSource(inputSources, QStringLiteral("S_mm2"), sKey, QStringLiteral("manual")), true},
            AiCalcInputValue{QStringLiteral("S_pe_mm2"), sPe, QStringLiteral("mm2"), QStringLiteral("manual"), true},
            AiCalcInputValue{QStringLiteral("temp_c"), tempC, QStringLiteral("C"), QStringLiteral("assumption"), true}
        };
        r.outputs.insert(QStringLiteral("R_loop_ohm"), roundDecimals(rLoop, 4));
        r.outputUnits.insert(QStringLiteral("R_loop_ohm"), QStringLiteral("Ohm"));
        r.outputs.insert(QStringLiteral("X_loop_ohm"), roundDecimals(xLoop, 4));
        r.outputUnits.insert(QStringLiteral("X_loop_ohm"), QStringLiteral("Ohm"));
        r.outputs.insert(QStringLiteral("Z_loop_ohm"), roundDecimals(zLoop, 4));
        r.outputUnits.insert(QStringLiteral("Z_loop_ohm"), QStringLiteral("Ohm"));
        r.outputs.insert(QStringLiteral("I_k1_a"), roundDecimals(iK1A, 1));
        r.outputUnits.insert(QStringLiteral("I_k1_a"), QStringLiteral("A"));
        r.outputs.insert(QStringLiteral("I_k3_a"), roundDecimals(iK3A, 1));
        r.outputUnits.insert(QStringLiteral("I_k3_a"), QStringLiteral("A"));

        QJsonObject detailsObj{
            {QStringLiteral("source_impedance_mode"), sourceMode},
            {QStringLiteral("r_sys_ohm"), roundDecimals(rSysOhm, 4)},
            {QStringLiteral("x_sys_ohm"), roundDecimals(xSysOhm, 4)},
            {QStringLiteral("mcb_curve"), curveRaw}
        };
        if (mcbA > 0.0) {
            const double tripCurrentA = kMag * mcbA;
            const double minRequiredIk1A = 1.1 * tripCurrentA;
            const double tripRatio = iK1A / mcbA;
            const bool tripOk = (iK1A >= minRequiredIk1A);
            r.outputs.insert(QStringLiteral("trip_current_a"), roundDecimals(tripCurrentA, 1));
            r.outputUnits.insert(QStringLiteral("trip_current_a"), QStringLiteral("A"));
            r.outputs.insert(QStringLiteral("trip_ratio"), roundDecimals(tripRatio, 2));
            r.outputUnits.insert(QStringLiteral("trip_ratio"), QStringLiteral("1"));
            detailsObj.insert(QStringLiteral("mcb_a"), mcbA);
            detailsObj.insert(QStringLiteral("instantaneous_trip_ok"), tripOk);
            detailsObj.insert(QStringLiteral("min_required_ik1_a"), roundDecimals(minRequiredIk1A, 1));
            if (!tripOk) {
                r.warnings.append(QStringLiteral("Ток однофазного КЗ Ik1=%1 А недостаточен для гарантированного срабатывания электромагнитного расцепителя %2%3 (требуется >= %4 А).")
                                      .arg(roundDecimals(iK1A, 1), 0, 'f', 1)
                                      .arg(curveRaw)
                                      .arg(mcbA, 0, 'g', 4)
                                      .arg(roundDecimals(minRequiredIk1A, 1), 0, 'f', 1));
            }
        }
        r.details = detailsObj;
        return r;
    }

    if (canonicalProc == QStringLiteral("hydraulic_pipe_sizing")) {
        double lM = 0.0;
        QString lKey;
        AiCalcResult convErr;
        const bool hasL = tryResolveLengthMeters(inputs, &lM, &lKey, &convErr);
        if (!hasL && convErr.status == AiCalcStatus::OutOfDomain) {
            convErr.procedureId = meta.id;
            convErr.procedureVersion = meta.version;
            convErr.calcProfileId = profile.id;
            return convErr;
        }
        if (!hasL) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing required pipe length L_m or L_mm."),
                              {QStringLiteral("L_m|L_mm")});
        }
        if (lM <= 0.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Pipe length L_m must be > 0."));
        }

        const QString sysKind = inputs.value(QStringLiteral("system_kind")).toString(QStringLiteral("heating")).trimmed().toLower();
        const bool isHeating = (sysKind == QStringLiteral("heating") || sysKind == QStringLiteral("hvac"));
        const bool isWater = (sysKind == QStringLiteral("cold_water") || sysKind == QStringLiteral("hot_water") || sysKind == QStringLiteral("water"));
        if (!isHeating && !isWater) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported system_kind '%1' (expected heating, hvac, cold_water, hot_water, or water).").arg(sysKind));
        }

        double fluidTempC = isHeating ? 70.0 : ((sysKind == QStringLiteral("hot_water")) ? 60.0 : 15.0);
        tryReadNumber(inputs, {QStringLiteral("fluid_temp_c")}, &fluidTempC);
        if (fluidTempC <= 0.0 || fluidTempC > 150.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("fluid_temp_c must be within (0, 150] C."));
        }

        struct WaterPt { double t; double rho; double nu; };
        static constexpr std::array<WaterPt, 8> kWaterProps = {{
            {5.0, 999.9, 1.519e-6}, {15.0, 999.1, 1.139e-6}, {40.0, 992.2, 0.658e-6},
            {60.0, 983.2, 0.474e-6}, {70.0, 977.8, 0.413e-6}, {80.0, 971.8, 0.365e-6},
            {95.0, 961.9, 0.310e-6}, {120.0, 943.4, 0.250e-6}
        }};
        double rho = kWaterProps.back().rho;
        double nu = kWaterProps.back().nu;
        if (fluidTempC <= kWaterProps.front().t) {
            rho = kWaterProps.front().rho;
            nu = kWaterProps.front().nu;
        } else {
            for (size_t idx = 0; idx + 1 < kWaterProps.size(); ++idx) {
                const WaterPt& a = kWaterProps[idx];
                const WaterPt& b = kWaterProps[idx + 1];
                if (fluidTempC >= a.t && fluidTempC <= b.t) {
                    const double f = (fluidTempC - a.t) / (b.t - a.t);
                    rho = a.rho + f * (b.rho - a.rho);
                    nu = a.nu + f * (b.nu - a.nu);
                    break;
                }
            }
        }

        double qLs = 0.0, qM3h = 0.0, qKw = 0.0, deltaTK = 0.0;
        QString qlKey, qhKey, qkwKey, dtKey;
        const bool hasQl = tryReadNumber(inputs, {QStringLiteral("Q_ls"), QStringLiteral("q_ls"), QStringLiteral("flow_ls")}, &qLs, &qlKey);
        const bool hasQh = tryReadNumber(inputs, {QStringLiteral("Q_m3h"), QStringLiteral("q_m3h"), QStringLiteral("flow_m3h")}, &qM3h, &qhKey);
        const bool hasQkw = tryReadNumber(inputs, {QStringLiteral("Q_kw"), QStringLiteral("heat_kw"), QStringLiteral("thermal_kw")}, &qKw, &qkwKey);
        const bool hasDt = tryReadNumber(inputs, {QStringLiteral("delta_t_k"), QStringLiteral("dT_k")}, &deltaTK, &dtKey);

        if (hasQkw && !hasDt) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Thermal load Q_kw requires coolant temperature drop delta_t_k."),
                              {QStringLiteral("delta_t_k")});
        }
        if (!hasQl && !hasQh && !hasQkw) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing flow rate: provide Q_ls, Q_m3h, or Q_kw + delta_t_k."),
                              {QStringLiteral("Q_ls|Q_m3h|Q_kw+delta_t_k")});
        }
        if ((hasQl && qLs <= 0.0) || (hasQh && qM3h <= 0.0) || (hasQkw && (qKw <= 0.0 || deltaTK <= 0.0))) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Flow rate, thermal load, and delta_t_k must be > 0."));
        }

        double qM3s = 0.0;
        if (hasQl) {
            qM3s = qLs / 1000.0;
        } else if (hasQh) {
            qM3s = qM3h / 3600.0;
        } else {
            qM3s = (qKw / (4.187 * deltaTK)) / rho;
        }
        if (hasQl && hasQh) {
            const double fromH = qM3h / 3600.0;
            const double fromL = qLs / 1000.0;
            if (std::fabs(fromH - fromL) / std::max(fromH, fromL) > 0.02) {
                return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                                  QStringLiteral("Contradictory Q_ls and Q_m3h values."));
            }
        }
        if (hasQkw && (hasQl || hasQh)) {
            const double fromKw = (qKw / (4.187 * deltaTK)) / rho;
            if (std::fabs(fromKw - qM3s) / std::max(fromKw, qM3s) > 0.03) {
                return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                                  QStringLiteral("Contradictory volumetric flow and Q_kw/(cp*delta_t_k)."));
            }
        }

        const QString pipeMat = inputs.value(QStringLiteral("pipe_material")).toString(QStringLiteral("steel")).trimmed().toLower();
        double defaultRough = 0.2;
        bool polymerSchedule = false;
        if (pipeMat == QStringLiteral("steel") || pipeMat == QStringLiteral("сталь")) {
            defaultRough = 0.2;
        } else if (pipeMat == QStringLiteral("galvanized") || pipeMat == QStringLiteral("оцинкованная")) {
            defaultRough = 0.5;
        } else if (pipeMat == QStringLiteral("ppr") || pipeMat == QStringLiteral("pex")
                   || pipeMat == QStringLiteral("plastic") || pipeMat == QStringLiteral("polypropylene")) {
            defaultRough = 0.01;
            polymerSchedule = true;
        } else if (pipeMat == QStringLiteral("cu") || pipeMat == QStringLiteral("copper") || pipeMat == QStringLiteral("медь")) {
            defaultRough = 0.01;
        } else {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported pipe_material '%1'.").arg(pipeMat));
        }

        double roughnessMm = defaultRough;
        tryReadNumber(inputs, {QStringLiteral("roughness_mm")}, &roughnessMm);
        double maxV = isHeating ? 1.2 : 1.5;
        QString maxVKey;
        const bool hasMaxV = tryReadNumber(inputs, {QStringLiteral("max_velocity_ms")}, &maxV, &maxVKey);
        double maxUnitLoss = 250.0;
        QString maxRKey;
        const bool hasMaxR = tryReadNumber(inputs, {QStringLiteral("max_unit_head_loss_pa_m")}, &maxUnitLoss, &maxRKey);
        double localFactor = 0.30;
        tryReadNumber(inputs, {QStringLiteral("local_loss_factor")}, &localFactor);
        if (roughnessMm < 0.0 || roughnessMm > 10.0 || maxV <= 0.0 || maxV > 5.0
            || maxUnitLoss <= 0.0 || localFactor < 0.0 || localFactor > 5.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Hydraulic limits out of domain (roughness_mm, max_velocity_ms in (0,5], max_unit_head_loss_pa_m > 0, local_loss_factor in [0,5])."));
        }

        struct PipeEntry { int dn; double innerMm; };
        static constexpr std::array<PipeEntry, 16> kSteelCatalog = {{
            {15, 16.0}, {20, 21.2}, {25, 27.1}, {32, 35.9}, {40, 41.2}, {50, 53.0},
            {65, 68.8}, {80, 80.7}, {100, 100.8}, {125, 125.0}, {150, 150.0},
            {200, 202.7}, {250, 254.0}, {300, 305.0}, {400, 402.0}, {500, 508.0}
        }};
        static constexpr std::array<PipeEntry, 16> kPolymerCatalog = {{
            {16, 11.6}, {20, 14.4}, {25, 18.0}, {32, 23.2}, {40, 29.0}, {50, 36.2},
            {63, 45.8}, {75, 54.4}, {90, 65.4}, {110, 79.8}, {125, 90.8},
            {160, 116.2}, {200, 145.2}, {250, 181.8}, {315, 229.0}, {400, 290.8}
        }};
        const auto& catalog = polymerSchedule ? kPolymerCatalog : kSteelCatalog;

        auto evalPipe = [&](const PipeEntry& pe) {
            const double dM = pe.innerMm / 1000.0;
            const double area = kPi * dM * dM * 0.25;
            const double vel = qM3s / area;
            const double re = vel * dM / nu;
            const double relK = (roughnessMm / 1000.0) / dM;
            const double lambda = (re < 2320.0)
                ? (64.0 / std::max(1.0, re))
                : (0.11 * std::pow(relK + 68.0 / re, 0.25));
            const double unitLoss = (lambda / dM) * (rho * vel * vel * 0.5);
            return std::tuple<double, double, double, double>{vel, re, lambda, unitLoss};
        };

        double fixedDnVal = 0.0;
        const bool hasFixedDn = tryReadNumber(inputs, {QStringLiteral("fixed_dn_mm"), QStringLiteral("DN_mm")}, &fixedDnVal);
        int selectedIdx = -1;
        if (hasFixedDn) {
            const int fixedDn = static_cast<int>(std::llround(fixedDnVal));
            if (std::fabs(fixedDnVal - fixedDn) > 1e-9 || fixedDn <= 0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("fixed_dn_mm must be a positive integer diameter."));
            }
            for (int idx = 0; idx < static_cast<int>(catalog.size()); ++idx) {
                if (catalog[static_cast<size_t>(idx)].dn == fixedDn) {
                    selectedIdx = idx;
                    break;
                }
            }
            if (selectedIdx < 0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Requested DN%1 is outside standard catalog.").arg(fixedDn));
            }
        } else {
            for (int idx = 0; idx < static_cast<int>(catalog.size()); ++idx) {
                const auto [vel, re, lam, uLoss] = evalPipe(catalog[static_cast<size_t>(idx)]);
                Q_UNUSED(re);
                Q_UNUSED(lam);
                if (vel <= maxV && uLoss <= maxUnitLoss) {
                    selectedIdx = idx;
                    break;
                }
            }
            if (selectedIdx < 0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Flow exceeds largest catalog pipe DN%1 within max_velocity_ms (%2 m/s) and max_unit_head_loss_pa_m (%3 Pa/m).")
                                      .arg(catalog.back().dn)
                                      .arg(maxV, 0, 'f', 2)
                                      .arg(maxUnitLoss, 0, 'f', 1));
            }
        }

        const PipeEntry chosen = catalog[static_cast<size_t>(selectedIdx)];
        const auto [vel, reynolds, lambda, unitLoss] = evalPipe(chosen);
        const double totalLossPa = unitLoss * lM * (1.0 + localFactor);
        const double totalLossKpa = totalLossPa / 1000.0;
        const double headLossM = totalLossPa / (rho * 9.80665);

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = meta.methodologySource;
        r.roundingRule = meta.roundingRule;
        r.resolvedInputs = {
            AiCalcInputValue{QStringLiteral("L_m"), lM, QStringLiteral("m"),
                             resolveSource(inputSources, QStringLiteral("L_m"), lKey, QStringLiteral("manual")), true},
            AiCalcInputValue{QStringLiteral("Q_ls"), qM3s * 1000.0, QStringLiteral("l/s"),
                             hasQl ? resolveSource(inputSources, QStringLiteral("Q_ls"), qlKey, QStringLiteral("manual"))
                                   : QStringLiteral("derived"), true},
            AiCalcInputValue{QStringLiteral("max_velocity_ms"), maxV, QStringLiteral("m/s"),
                             hasMaxV ? resolveSource(inputSources, QStringLiteral("max_velocity_ms"), maxVKey, QStringLiteral("manual"))
                                     : QStringLiteral("profile_default"), hasMaxV},
            AiCalcInputValue{QStringLiteral("max_unit_head_loss_pa_m"), maxUnitLoss, QStringLiteral("Pa/m"),
                             hasMaxR ? resolveSource(inputSources, QStringLiteral("max_unit_head_loss_pa_m"), maxRKey, QStringLiteral("manual"))
                                     : QStringLiteral("profile_default"), hasMaxR}
        };
        r.outputs.insert(QStringLiteral("selected_dn_mm"), static_cast<double>(chosen.dn));
        r.outputUnits.insert(QStringLiteral("selected_dn_mm"), QStringLiteral("mm"));
        r.outputs.insert(QStringLiteral("d_inner_mm"), roundDecimals(chosen.innerMm, 1));
        r.outputUnits.insert(QStringLiteral("d_inner_mm"), QStringLiteral("mm"));
        r.outputs.insert(QStringLiteral("flow_m3h"), roundDecimals(qM3s * 3600.0, 3));
        r.outputUnits.insert(QStringLiteral("flow_m3h"), QStringLiteral("m3/h"));
        r.outputs.insert(QStringLiteral("flow_ls"), roundDecimals(qM3s * 1000.0, 3));
        r.outputUnits.insert(QStringLiteral("flow_ls"), QStringLiteral("l/s"));
        r.outputs.insert(QStringLiteral("velocity_ms"), roundDecimals(vel, 3));
        r.outputUnits.insert(QStringLiteral("velocity_ms"), QStringLiteral("m/s"));
        r.outputs.insert(QStringLiteral("reynolds"), roundDecimals(reynolds, 0));
        r.outputUnits.insert(QStringLiteral("reynolds"), QStringLiteral("1"));
        r.outputs.insert(QStringLiteral("friction_factor"), roundDecimals(lambda, 4));
        r.outputUnits.insert(QStringLiteral("friction_factor"), QStringLiteral("1"));
        r.outputs.insert(QStringLiteral("unit_head_loss_pa_m"), roundDecimals(unitLoss, 2));
        r.outputUnits.insert(QStringLiteral("unit_head_loss_pa_m"), QStringLiteral("Pa/m"));
        r.outputs.insert(QStringLiteral("total_head_loss_kpa"), roundDecimals(totalLossKpa, 2));
        r.outputUnits.insert(QStringLiteral("total_head_loss_kpa"), QStringLiteral("kPa"));
        r.outputs.insert(QStringLiteral("head_loss_m"), roundDecimals(headLossM, 2));
        r.outputUnits.insert(QStringLiteral("head_loss_m"), QStringLiteral("m"));

        if (vel > maxV) {
            r.warnings.append(QStringLiteral("Скорость %1 м/с превышает допустимую %2 м/с для принятого диаметра DN%3.")
                                  .arg(roundDecimals(vel, 3), 0, 'f', 3)
                                  .arg(maxV, 0, 'f', 2)
                                  .arg(chosen.dn));
        }
        if (unitLoss > maxUnitLoss) {
            r.warnings.append(QStringLiteral("Удельные потери %1 Па/м превышают предел %2 Па/м для DN%3.")
                                  .arg(roundDecimals(unitLoss, 1), 0, 'f', 1)
                                  .arg(maxUnitLoss, 0, 'f', 1)
                                  .arg(chosen.dn));
        }
        r.details = QJsonObject{
            {QStringLiteral("system_kind"), sysKind},
            {QStringLiteral("pipe_material"), pipeMat},
            {QStringLiteral("roughness_mm"), roughnessMm},
            {QStringLiteral("fluid_temp_c"), fluidTempC},
            {QStringLiteral("density_kg_m3"), roundDecimals(rho, 1)},
            {QStringLiteral("local_loss_factor"), localFactor}
        };
        return r;
    }

    if (canonicalProc == QStringLiteral("duct_aerodynamics_sizing")) {
        double lM = 0.0;
        QString lKey;
        AiCalcResult convErr;
        const bool hasL = tryResolveLengthMeters(inputs, &lM, &lKey, &convErr);
        if (!hasL && convErr.status == AiCalcStatus::OutOfDomain) {
            convErr.procedureId = meta.id;
            convErr.procedureVersion = meta.version;
            convErr.calcProfileId = profile.id;
            return convErr;
        }
        double qM3h = 0.0, qM3s = 0.0, qLs = 0.0;
        QString qKey;
        const bool hasQh = tryReadNumber(inputs, {QStringLiteral("Q_m3h"), QStringLiteral("q_m3h")}, &qM3h, &qKey);
        const bool hasQs = tryReadNumber(inputs, {QStringLiteral("Q_m3s"), QStringLiteral("q_m3s")}, &qM3s, &qKey);
        const bool hasQl = tryReadNumber(inputs, {QStringLiteral("Q_ls"), QStringLiteral("q_ls")}, &qLs, &qKey);
        QStringList missing;
        if (!hasL) missing.append(QStringLiteral("L_m|L_mm"));
        if (!hasQh && !hasQs && !hasQl) missing.append(QStringLiteral("Q_m3h|Q_m3s|Q_ls"));
        if (!missing.isEmpty()) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing required input(s): %1.").arg(missing.join(QStringLiteral(", "))),
                              missing);
        }
        const double flowM3s = hasQs ? qM3s : (hasQh ? (qM3h / 3600.0) : (qLs / 1000.0));
        if (lM <= 0.0 || flowM3s <= 0.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Duct length L_m and airflow must be > 0."));
        }

        const QString shapeRaw = inputs.value(QStringLiteral("shape")).toString(QStringLiteral("round")).trimmed().toLower();
        const bool isRound = (shapeRaw == QStringLiteral("round") || shapeRaw == QStringLiteral("circular") || shapeRaw == QStringLiteral("круглый"));
        const bool isRect = (shapeRaw == QStringLiteral("rectangular") || shapeRaw == QStringLiteral("rect") || shapeRaw == QStringLiteral("прямоугольный"));
        if (!isRound && !isRect) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported duct shape '%1' (expected round or rectangular).").arg(shapeRaw));
        }

        double maxVel = 6.0, maxUnitLoss = 1.5, roughnessMm = 0.1, airTempC = 20.0;
        double localFactor = 1.3, zetaLocal = 0.0, aspectRatio = 1.5;
        tryReadNumber(inputs, {QStringLiteral("max_velocity_ms")}, &maxVel);
        tryReadNumber(inputs, {QStringLiteral("max_unit_loss_pa_m"), QStringLiteral("max_unit_head_loss_pa_m")}, &maxUnitLoss);
        tryReadNumber(inputs, {QStringLiteral("roughness_mm")}, &roughnessMm);
        tryReadNumber(inputs, {QStringLiteral("air_temp_c")}, &airTempC);
        const bool hasLocalFactor = tryReadNumber(inputs, {QStringLiteral("local_loss_factor")}, &localFactor);
        const bool hasZeta = tryReadNumber(inputs, {QStringLiteral("zeta_local")}, &zetaLocal);
        tryReadNumber(inputs, {QStringLiteral("aspect_ratio")}, &aspectRatio);
        if (maxVel <= 0.0 || maxVel > 30.0 || maxUnitLoss <= 0.0 || roughnessMm < 0.0 || roughnessMm > 10.0
            || airTempC < -40.0 || airTempC > 200.0 || localFactor < 1.0 || localFactor > 10.0
            || zetaLocal < 0.0 || aspectRatio < 1.0 || aspectRatio > 6.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("duct_aerodynamics_sizing parameters out of domain."));
        }

        // Ideal gas dry air density & Sutherland/linear kinematic viscosity approximation
        const double tempK = 273.15 + airTempC;
        const double rhoAir = 353.0 / tempK;
        const double muAir = 1.716e-5 * std::pow(tempK / 273.15, 1.5) * (273.15 + 110.4) / (tempK + 110.4);
        const double nuAir = muAir / rhoAir;

        auto evalDuct = [&](double areaM2, double dhM, double* outV, double* outRe, double* outLambda, double* outR, double* outPd) {
            const double v = flowM3s / areaM2;
            const double re = (v * dhM) / std::max(1e-12, nuAir);
            const double relRough = (roughnessMm / 1000.0) / std::max(1e-6, dhM);
            const double lam = (re < 2300.0)
                ? (64.0 / std::max(1.0, re))
                : (0.11 * std::pow(relRough + 68.0 / re, 0.25));
            const double pd = 0.5 * rhoAir * v * v;
            const double unitLoss = (lam / std::max(1e-6, dhM)) * pd;
            *outV = v; *outRe = re; *outLambda = lam; *outR = unitLoss; *outPd = pd;
        };

        double selAreaM2 = 0.0, selDhM = 0.0, selDeqM = 0.0;
        double selDMm = 0.0, selWMm = 0.0, selHMm = 0.0;
        double vMs = 0.0, reNum = 0.0, lam = 0.0, unitLossPaM = 0.0, dynPressPa = 0.0;
        bool constraintsMet = true;

        if (isRound) {
            double fixedDMm = 0.0;
            const bool hasFixedD = tryReadNumber(inputs, {QStringLiteral("fixed_diameter_mm"), QStringLiteral("D_mm")}, &fixedDMm);
            if (hasFixedD) {
                if (fixedDMm <= 0.0) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id, QStringLiteral("fixed_diameter_mm must be > 0."));
                }
                selDMm = fixedDMm;
                selDhM = selDMm / 1000.0;
                selDeqM = selDhM;
                selAreaM2 = kPi * selDhM * selDhM * 0.25;
                evalDuct(selAreaM2, selDhM, &vMs, &reNum, &lam, &unitLossPaM, &dynPressPa);
                constraintsMet = (vMs <= maxVel && unitLossPaM <= maxUnitLoss);
            } else {
                static constexpr std::array<int, 22> kRoundDucts = {
                    100, 125, 160, 200, 250, 315, 355, 400, 450, 500, 560,
                    630, 710, 800, 900, 1000, 1120, 1250, 1400, 1600, 1800, 2000
                };
                bool found = false;
                for (int dMm : kRoundDucts) {
                    const double dM = static_cast<double>(dMm) / 1000.0;
                    const double area = kPi * dM * dM * 0.25;
                    double v = 0, re = 0, l = 0, rLoss = 0, pd = 0;
                    evalDuct(area, dM, &v, &re, &l, &rLoss, &pd);
                    selDMm = dMm; selDhM = dM; selDeqM = dM; selAreaM2 = area;
                    vMs = v; reNum = re; lam = l; unitLossPaM = rLoss; dynPressPa = pd;
                    if (v <= maxVel && rLoss <= maxUnitLoss) {
                        found = true;
                        break;
                    }
                }
                constraintsMet = found;
            }
        } else {
            double fixedW = 0.0, fixedH = 0.0;
            const bool hasFixedW = tryReadNumber(inputs, {QStringLiteral("fixed_width_mm")}, &fixedW);
            const bool hasFixedH = tryReadNumber(inputs, {QStringLiteral("fixed_height_mm")}, &fixedH);
            if (hasFixedW != hasFixedH) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("Rectangular fixed duct requires both fixed_width_mm and fixed_height_mm."),
                                  {hasFixedW ? QStringLiteral("fixed_height_mm") : QStringLiteral("fixed_width_mm")});
            }
            if (hasFixedW) {
                if (fixedW <= 0.0 || fixedH <= 0.0) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("fixed_width_mm and fixed_height_mm must be > 0."));
                }
                selWMm = fixedW; selHMm = fixedH;
                const double aM = selWMm / 1000.0, bM = selHMm / 1000.0;
                selAreaM2 = aM * bM;
                selDhM = (2.0 * aM * bM) / (aM + bM);
                selDeqM = 1.30 * std::pow(aM * bM, 0.625) / std::pow(aM + bM, 0.25);
                evalDuct(selAreaM2, selDhM, &vMs, &reNum, &lam, &unitLossPaM, &dynPressPa);
                constraintsMet = (vMs <= maxVel && unitLossPaM <= maxUnitLoss);
            } else {
                static constexpr std::array<int, 19> kRectSides = {
                    100, 150, 200, 250, 300, 350, 400, 500, 600, 700, 800, 900, 1000, 1100, 1200, 1400, 1600, 1800, 2000
                };
                double bestArea = 1e18;
                bool found = false;
                for (int hMm : kRectSides) {
                    for (int wMm : kRectSides) {
                        if (wMm < hMm) continue;
                        const double ratio = static_cast<double>(wMm) / static_cast<double>(hMm);
                        if (ratio > aspectRatio * 1.25 + 1e-6) continue;
                        const double aM = static_cast<double>(wMm) / 1000.0;
                        const double bM = static_cast<double>(hMm) / 1000.0;
                        const double area = aM * bM;
                        if (area >= bestArea) continue;
                        const double dh = (2.0 * aM * bM) / (aM + bM);
                        double v = 0, re = 0, l = 0, rLoss = 0, pd = 0;
                        evalDuct(area, dh, &v, &re, &l, &rLoss, &pd);
                        if (v <= maxVel && rLoss <= maxUnitLoss) {
                            bestArea = area;
                            selWMm = wMm; selHMm = hMm; selAreaM2 = area; selDhM = dh;
                            selDeqM = 1.30 * std::pow(aM * bM, 0.625) / std::pow(aM + bM, 0.25);
                            vMs = v; reNum = re; lam = l; unitLossPaM = rLoss; dynPressPa = pd;
                            found = true;
                        }
                    }
                }
                if (!found) {
                    const double aM = 2.0, bM = 2.0;
                    selWMm = 2000.0; selHMm = 2000.0; selAreaM2 = aM * bM;
                    selDhM = 2.0; selDeqM = 1.30 * std::pow(aM * bM, 0.625) / std::pow(aM + bM, 0.25);
                    evalDuct(selAreaM2, selDhM, &vMs, &reNum, &lam, &unitLossPaM, &dynPressPa);
                }
                constraintsMet = found;
            }
        }

        const double frictionLossPa = unitLossPaM * lM;
        const double localLossPa = (hasZeta && !hasLocalFactor)
            ? (zetaLocal * dynPressPa)
            : (frictionLossPa * (localFactor - 1.0) + zetaLocal * dynPressPa);
        const double totalLossPa = frictionLossPa + localLossPa;

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.methodologySource = meta.methodologySource;
        r.roundingRule = meta.roundingRule;
        r.resolvedInputs = {
            AiCalcInputValue{QStringLiteral("Q_m3h"), flowM3s * 3600.0, QStringLiteral("m3/h"), QStringLiteral("manual"), true},
            AiCalcInputValue{QStringLiteral("L_m"), lM, QStringLiteral("m"),
                             resolveSource(inputSources, QStringLiteral("L_m"), lKey, QStringLiteral("manual")), true},
            AiCalcInputValue{QStringLiteral("air_temp_c"), airTempC, QStringLiteral("C"), QStringLiteral("assumption"), true}
        };
        if (isRound) {
            r.outputs.insert(QStringLiteral("selected_diameter_mm"), selDMm);
            r.outputUnits.insert(QStringLiteral("selected_diameter_mm"), QStringLiteral("mm"));
        } else {
            r.outputs.insert(QStringLiteral("selected_width_mm"), selWMm);
            r.outputUnits.insert(QStringLiteral("selected_width_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("selected_height_mm"), selHMm);
            r.outputUnits.insert(QStringLiteral("selected_height_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("equivalent_diameter_mm"), roundDecimals(selDeqM * 1000.0, 1));
            r.outputUnits.insert(QStringLiteral("equivalent_diameter_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("hydraulic_diameter_mm"), roundDecimals(selDhM * 1000.0, 1));
            r.outputUnits.insert(QStringLiteral("hydraulic_diameter_mm"), QStringLiteral("mm"));
        }
        r.outputs.insert(QStringLiteral("area_m2"), roundDecimals(selAreaM2, 4));
        r.outputUnits.insert(QStringLiteral("area_m2"), QStringLiteral("m2"));
        r.outputs.insert(QStringLiteral("velocity_ms"), roundDecimals(vMs, 2));
        r.outputUnits.insert(QStringLiteral("velocity_ms"), QStringLiteral("m/s"));
        r.outputs.insert(QStringLiteral("reynolds"), roundDecimals(reNum, 0));
        r.outputUnits.insert(QStringLiteral("reynolds"), QStringLiteral("1"));
        r.outputs.insert(QStringLiteral("friction_factor"), roundDecimals(lam, 4));
        r.outputUnits.insert(QStringLiteral("friction_factor"), QStringLiteral("1"));
        r.outputs.insert(QStringLiteral("dynamic_pressure_pa"), roundDecimals(dynPressPa, 2));
        r.outputUnits.insert(QStringLiteral("dynamic_pressure_pa"), QStringLiteral("Pa"));
        r.outputs.insert(QStringLiteral("unit_pressure_loss_pa_m"), roundDecimals(unitLossPaM, 2));
        r.outputUnits.insert(QStringLiteral("unit_pressure_loss_pa_m"), QStringLiteral("Pa/m"));
        r.outputs.insert(QStringLiteral("friction_loss_pa"), roundDecimals(frictionLossPa, 2));
        r.outputUnits.insert(QStringLiteral("friction_loss_pa"), QStringLiteral("Pa"));
        r.outputs.insert(QStringLiteral("local_loss_pa"), roundDecimals(localLossPa, 2));
        r.outputUnits.insert(QStringLiteral("local_loss_pa"), QStringLiteral("Pa"));
        r.outputs.insert(QStringLiteral("total_pressure_loss_pa"), roundDecimals(totalLossPa, 2));
        r.outputUnits.insert(QStringLiteral("total_pressure_loss_pa"), QStringLiteral("Pa"));
        if (!constraintsMet) {
            r.warnings.append(QStringLiteral("Ограничения скорости (%1 м/с) или удельных потерь (%2 Па/м) превышены.")
                                  .arg(maxVel, 0, 'f', 1).arg(maxUnitLoss, 0, 'f', 2));
        }
        r.details = QJsonObject{
            {QStringLiteral("shape"), isRound ? QStringLiteral("round") : QStringLiteral("rectangular")},
            {QStringLiteral("constraints_met"), constraintsMet},
            {QStringLiteral("air_density_kg_m3"), roundDecimals(rhoAir, 3)},
            {QStringLiteral("roughness_mm"), roughnessMm}
        };
        return r;
    }

    if (canonicalProc == QStringLiteral("preliminary_structural_sizing")) {
        const QString elemArg = inputs.value(QStringLiteral("element_type")).toString().trimmed().toLower();
        QString inferredElem;
        if (rawProc == QStringLiteral("beam_sizing")) {
            inferredElem = QStringLiteral("beam");
        } else if (rawProc == QStringLiteral("rafter_sizing")) {
            inferredElem = QStringLiteral("rafter");
        } else if (rawProc == QStringLiteral("foundation_sizing")) {
            inferredElem = QStringLiteral("foundation");
        }
        if (!elemArg.isEmpty() && !inferredElem.isEmpty() && elemArg != inferredElem) {
            return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                              QStringLiteral("Contradictory procedure alias '%1' and element_type '%2'.").arg(rawProc, elemArg));
        }
        const QString elemType = elemArg.isEmpty() ? inferredElem : elemArg;
        if (elemType.isEmpty()) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Missing required input: element_type (beam | rafter | foundation)."),
                              {QStringLiteral("element_type")});
        }
        if (elemType != QStringLiteral("beam")
            && elemType != QStringLiteral("rafter")
            && elemType != QStringLiteral("foundation")) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported element_type '%1' (expected beam, rafter, or foundation).").arg(elemType));
        }

        AiCalcResult r;
        r.ok = true;
        r.status = AiCalcStatus::Ok;
        r.procedureId = meta.id;
        r.procedureVersion = meta.version;
        r.calcProfileId = profile.id;
        r.roundingRule = meta.roundingRule;
        r.isPreliminary = true;
        r.applicabilityDisclaimer = preliminaryStructuralDisclaimer();
        r.warnings.append(preliminaryStructuralDisclaimer());

        if (elemType == QStringLiteral("beam")) {
            r.methodologySource = QStringLiteral("СП 16.13330.2017 / СП 64.13330.2017 / СП 20.13330.2016");
            double spanM = 0.0;
            QString spanKey;
            AiCalcResult spanErr;
            bool hasSpan = tryReadNumber(inputs, {QStringLiteral("span_m")}, &spanM, &spanKey);
            if (!hasSpan) {
                hasSpan = tryResolveLengthMeters(inputs, &spanM, &spanKey, &spanErr);
                if (!hasSpan && spanErr.status == AiCalcStatus::OutOfDomain) {
                    spanErr.procedureId = meta.id;
                    spanErr.procedureVersion = meta.version;
                    spanErr.calcProfileId = profile.id;
                    spanErr.isPreliminary = true;
                    spanErr.applicabilityDisclaimer = preliminaryStructuralDisclaimer();
                    return spanErr;
                }
            }
            if (!hasSpan) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("Beam sizing requires span_m (or L_m)."),
                                  {QStringLiteral("span_m")});
            }
            if (spanM <= 0.0 || spanM > 36.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Beam span_m must be in (0, 36] m."));
            }

            double qKnM = 0.0, pKn = 0.0;
            const bool hasQ = tryReadNumber(inputs, {QStringLiteral("q_kn_m"), QStringLiteral("distributed_load_kn_m")}, &qKnM);
            const bool hasP = tryReadNumber(inputs, {QStringLiteral("P_point_kn"), QStringLiteral("point_load_kn")}, &pKn);
            if (!hasQ && !hasP) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("Beam sizing requires q_kn_m or P_point_kn."),
                                  {QStringLiteral("q_kn_m|P_point_kn")});
            }
            if (qKnM < 0.0 || pKn < 0.0 || (qKnM + pKn) <= 0.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Beam loads q_kn_m and P_point_kn must be >= 0 with non-zero total load."));
            }

            const QString bMat = inputs.value(QStringLiteral("beam_material")).toString(QStringLiteral("steel")).trimmed().toLower();
            if (bMat != QStringLiteral("steel") && bMat != QStringLiteral("timber")) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Unsupported beam_material '%1' (expected steel or timber).").arg(bMat));
            }
            double defRatio = 250.0, gammaC = 0.95, gammaF = 1.15;
            double ryMpa = (bMat == QStringLiteral("steel")) ? 240.0 : 13.0;
            double rsMpa = (bMat == QStringLiteral("steel")) ? (0.58 * ryMpa) : 1.6;
            tryReadNumber(inputs, {QStringLiteral("deflection_limit_ratio")}, &defRatio);
            tryReadNumber(inputs, {QStringLiteral("ry_mpa")}, &ryMpa);
            tryReadNumber(inputs, {QStringLiteral("rs_mpa"), QStringLiteral("shear_limit_mpa")}, &rsMpa);
            tryReadNumber(inputs, {QStringLiteral("gamma_c")}, &gammaC);
            tryReadNumber(inputs, {QStringLiteral("gamma_f")}, &gammaF);
            if (defRatio < 100.0 || defRatio > 1000.0 || ryMpa <= 0.0 || rsMpa <= 0.0 || gammaC <= 0.5 || gammaC > 1.1 || gammaF < 1.0 || gammaF > 1.5) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Beam design factors out of domain."));
            }

            const QString supportRaw = inputs.value(QStringLiteral("support_condition")).toString(QStringLiteral("simply_supported")).trimmed().toLower();
            int spanCount = 1;
            double spanCountVal = (supportRaw == QStringLiteral("multi_span")) ? 2.0 : 1.0;
            tryReadNumber(inputs, {QStringLiteral("span_count")}, &spanCountVal);
            spanCount = static_cast<int>(std::llround(spanCountVal));

            double cMq = 1.0 / 8.0, cMp = 1.0 / 4.0;
            double cQq = 0.5, cQp = 0.5;
            double cFq = 5.0 / 384.0, cFp = 1.0 / 48.0;
            QString canonicalSupport = supportRaw;
            if (supportRaw == QStringLiteral("simply_supported") || supportRaw == QStringLiteral("pinned")) {
                canonicalSupport = QStringLiteral("simply_supported");
                spanCount = 1;
            } else if (supportRaw == QStringLiteral("cantilever")) {
                canonicalSupport = QStringLiteral("cantilever");
                spanCount = 1;
                cMq = 0.5; cMp = 1.0;
                cQq = 1.0; cQp = 1.0;
                cFq = 1.0 / 8.0; cFp = 1.0 / 3.0;
            } else if (supportRaw == QStringLiteral("fixed_fixed") || supportRaw == QStringLiteral("fixed")) {
                canonicalSupport = QStringLiteral("fixed_fixed");
                spanCount = 1;
                cMq = 1.0 / 12.0; cMp = 1.0 / 8.0;
                cQq = 0.5; cQp = 0.5;
                cFq = 1.0 / 384.0; cFp = 1.0 / 192.0;
            } else if (supportRaw == QStringLiteral("fixed_pinned") || supportRaw == QStringLiteral("propped_cantilever")) {
                canonicalSupport = QStringLiteral("fixed_pinned");
                spanCount = 1;
                cMq = 1.0 / 8.0; cMp = 3.0 / 16.0;
                cQq = 5.0 / 8.0; cQp = 11.0 / 16.0;
                cFq = 1.0 / 185.0; cFp = 1.0 / 107.0;
            } else if (supportRaw == QStringLiteral("multi_span") || supportRaw == QStringLiteral("continuous")) {
                canonicalSupport = QStringLiteral("multi_span");
                if (spanCount != 2 && spanCount != 3) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("multi_span beam requires span_count in {2, 3}."));
                }
                if (spanCount == 2) {
                    cMq = 1.0 / 8.0; cMp = 3.0 / 16.0;
                    cQq = 5.0 / 8.0; cQp = 11.0 / 16.0;
                    cFq = 1.0 / 185.0; cFp = 0.015;
                } else {
                    cMq = 0.10; cMp = 0.175;
                    cQq = 0.60; cQp = 0.675;
                    cFq = 0.0069; cFp = 0.012;
                }
            } else {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Unsupported support_condition '%1' (expected simply_supported, cantilever, fixed_fixed, fixed_pinned, or multi_span).").arg(supportRaw));
            }

            const double eMpa = (bMat == QStringLiteral("steel")) ? 206000.0 : 10000.0;
            const double mMaxKnm = (cMq * qKnM * spanM * spanM) + (cMp * pKn * spanM);
            const double qMaxKn = (cQq * qKnM * spanM) + (cQp * pKn);
            const double wReqCm3 = (mMaxKnm * 1000.0) / (ryMpa * gammaC);
            const double qNormNm = (qKnM / gammaF) * 1000.0;
            const double pNormN = (pKn / gammaF) * 1000.0;
            const double ePa = eMpa * 1e6;
            const double fLimM = spanM / defRatio;
            const double deltaNumM4 = (cFq * qNormNm * std::pow(spanM, 4) / ePa)
                                    + (cFp * pNormN * std::pow(spanM, 3) / ePa);
            const double iReqCm4 = (deltaNumM4 / fLimM) * 1e8;

            QString designation;
            double wxCm3 = 0.0, ixCm4 = 0.0, widthMm = 0.0, heightMm = 0.0, massKgM = 0.0;
            double shearStressMpa = 0.0;
            const double shearAllowMpa = rsMpa * gammaC;
            if (bMat == QStringLiteral("steel")) {
                struct SteelBeam { const char16_t* name; double wCm3; double iCm4; double hMm; double bMm; double twMm; double kgM; };
                static constexpr std::array<SteelBeam, 14> kIBeams = {{
                    {u"10Б1", 34.2, 171.0, 100, 55, 4.1, 8.1}, {u"12Б1", 51.3, 308.0, 120, 64, 4.4, 10.4},
                    {u"14Б1", 72.1, 505.0, 140, 73, 4.7, 12.9}, {u"16Б1", 98.7, 789.0, 160, 82, 5.0, 15.8},
                    {u"18Б1", 131.0, 1180.0, 180, 91, 5.3, 18.8}, {u"20Б1", 184.0, 1840.0, 200, 100, 5.6, 21.3},
                    {u"23Б1", 252.0, 2900.0, 230, 110, 5.8, 25.8}, {u"25Б1", 307.0, 3840.0, 248, 124, 5.0, 25.7},
                    {u"30Б1", 464.0, 6950.0, 296, 149, 5.5, 32.9}, {u"35Б1", 652.0, 11410.0, 346, 174, 6.0, 41.2},
                    {u"40Б1", 894.0, 17870.0, 392, 199, 6.5, 51.8}, {u"45Б1", 1182.0, 26590.0, 443, 199, 7.6, 59.8},
                    {u"50Б1", 1545.0, 38620.0, 492, 200, 8.8, 73.0}, {u"60Б1", 2425.0, 72740.0, 596, 199, 10.6, 94.6}
                }};
                bool found = false;
                for (const SteelBeam& sb : kIBeams) {
                    const double tauMpa = (qMaxKn * 1000.0) / (sb.hMm * sb.twMm);
                    if (sb.wCm3 >= wReqCm3 && sb.iCm4 >= iReqCm4 && tauMpa <= shearAllowMpa) {
                        designation = QStringView(sb.name).toString();
                        wxCm3 = sb.wCm3;
                        ixCm4 = sb.iCm4;
                        heightMm = sb.hMm;
                        widthMm = sb.bMm;
                        massKgM = sb.kgM;
                        shearStressMpa = tauMpa;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("Required beam section (W=%1 cm3, I=%2 cm4, Q=%3 kN) exceeds 60B1 I-beam catalog.")
                                          .arg(wReqCm3, 0, 'f', 1).arg(iReqCm4, 0, 'f', 0).arg(qMaxKn, 0, 'f', 1));
                }
            } else {
                struct RectSec { double b; double h; };
                static constexpr std::array<RectSec, 11> kTimberBeams = {{
                    {50, 150}, {50, 200}, {75, 200}, {50, 250}, {75, 250},
                    {100, 200}, {100, 250}, {100, 300}, {150, 250}, {150, 300}, {200, 300}
                }};
                bool found = false;
                for (const RectSec& rs : kTimberBeams) {
                    const double w = (rs.b * rs.h * rs.h / 6.0) / 1000.0;
                    const double ix = (rs.b * rs.h * rs.h * rs.h / 12.0) / 10000.0;
                    const double tauMpa = 1.5 * (qMaxKn * 1000.0) / (rs.b * rs.h);
                    if (w >= wReqCm3 && ix >= iReqCm4 && tauMpa <= shearAllowMpa) {
                        designation = QStringLiteral("%1x%2").arg(static_cast<int>(rs.b)).arg(static_cast<int>(rs.h));
                        wxCm3 = w;
                        ixCm4 = ix;
                        widthMm = rs.b;
                        heightMm = rs.h;
                        shearStressMpa = tauMpa;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("Required timber section exceeds 200x300 mm catalog."));
                }
            }

            r.resolvedInputs = {
                AiCalcInputValue{QStringLiteral("span_m"), spanM, QStringLiteral("m"),
                                 resolveSource(inputSources, QStringLiteral("span_m"), spanKey, QStringLiteral("manual")), true},
                AiCalcInputValue{QStringLiteral("q_kn_m"), qKnM, QStringLiteral("kN/m"), QStringLiteral("manual"), hasQ},
                AiCalcInputValue{QStringLiteral("P_point_kn"), pKn, QStringLiteral("kN"), QStringLiteral("manual"), hasP}
            };
            r.outputs.insert(QStringLiteral("M_max_knm"), roundDecimals(mMaxKnm, 2));
            r.outputUnits.insert(QStringLiteral("M_max_knm"), QStringLiteral("kN*m"));
            r.outputs.insert(QStringLiteral("Q_max_kn"), roundDecimals(qMaxKn, 2));
            r.outputUnits.insert(QStringLiteral("Q_max_kn"), QStringLiteral("kN"));
            r.outputs.insert(QStringLiteral("W_required_cm3"), roundDecimals(wReqCm3, 1));
            r.outputUnits.insert(QStringLiteral("W_required_cm3"), QStringLiteral("cm3"));
            r.outputs.insert(QStringLiteral("I_required_cm4"), roundDecimals(iReqCm4, 1));
            r.outputUnits.insert(QStringLiteral("I_required_cm4"), QStringLiteral("cm4"));
            r.outputs.insert(QStringLiteral("section_width_mm"), widthMm);
            r.outputUnits.insert(QStringLiteral("section_width_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("section_height_mm"), heightMm);
            r.outputUnits.insert(QStringLiteral("section_height_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("strength_utilization"), roundDecimals(wReqCm3 / wxCm3, 3));
            r.outputUnits.insert(QStringLiteral("strength_utilization"), QStringLiteral("1"));
            r.outputs.insert(QStringLiteral("shear_stress_mpa"), roundDecimals(shearStressMpa, 2));
            r.outputUnits.insert(QStringLiteral("shear_stress_mpa"), QStringLiteral("MPa"));
            r.outputs.insert(QStringLiteral("shear_utilization"), roundDecimals(shearStressMpa / shearAllowMpa, 3));
            r.outputUnits.insert(QStringLiteral("shear_utilization"), QStringLiteral("1"));
            r.outputs.insert(QStringLiteral("deflection_utilization"), roundDecimals(iReqCm4 / ixCm4, 3));
            r.outputUnits.insert(QStringLiteral("deflection_utilization"), QStringLiteral("1"));
            if (massKgM > 0.0) {
                r.outputs.insert(QStringLiteral("section_mass_kg_m"), roundDecimals(massKgM, 1));
                r.outputUnits.insert(QStringLiteral("section_mass_kg_m"), QStringLiteral("kg/m"));
            }
            r.details = QJsonObject{
                {QStringLiteral("element_type"), QStringLiteral("beam")},
                {QStringLiteral("beam_material"), bMat},
                {QStringLiteral("support_condition"), canonicalSupport},
                {QStringLiteral("span_count"), spanCount},
                {QStringLiteral("profile_designation"), designation},
                {QStringLiteral("W_provided_cm3"), roundDecimals(wxCm3, 1)},
                {QStringLiteral("I_provided_cm4"), roundDecimals(ixCm4, 1)},
                {QStringLiteral("shear_ok"), shearStressMpa <= shearAllowMpa}
            };
            return r;
        }

        if (elemType == QStringLiteral("rafter")) {
            r.methodologySource = QStringLiteral("СП 64.13330.2017 / СП 20.13330.2016");
            double spanM = 0.0;
            QString spanKey;
            AiCalcResult spanErr;
            bool hasSpan = tryReadNumber(inputs, {QStringLiteral("span_m")}, &spanM, &spanKey);
            if (!hasSpan) {
                hasSpan = tryResolveLengthMeters(inputs, &spanM, &spanKey, &spanErr);
            }
            if (!hasSpan) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("Rafter sizing requires horizontal projection span_m."),
                                  {QStringLiteral("span_m")});
            }
            if (spanM <= 0.0 || spanM > 12.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Rafter span_m must be in (0, 12] m."));
            }

            double snowKpa = 0.0, totalKpa = 0.0, deadKpa = 0.50;
            const bool hasSnow = tryReadNumber(inputs, {QStringLiteral("snow_load_kpa")}, &snowKpa);
            const bool hasTotal = tryReadNumber(inputs, {QStringLiteral("total_load_kpa")}, &totalKpa);
            tryReadNumber(inputs, {QStringLiteral("dead_load_kpa")}, &deadKpa);
            if (!hasSnow && !hasTotal) {
                return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                                  QStringLiteral("Rafter sizing requires snow_load_kpa or total_load_kpa."),
                                  {QStringLiteral("snow_load_kpa|total_load_kpa")});
            }
            if (snowKpa < 0.0 || totalKpa < 0.0 || deadKpa < 0.0 || (hasTotal && totalKpa <= 0.0) || (!hasTotal && (snowKpa + deadKpa) <= 0.0)) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Rafter roof loads must be non-negative and total > 0."));
            }

            double slopeDeg = 30.0, spacingM = 0.60, ryMpa = 13.0, eMpa = 10000.0, defRatio = 200.0, gammaF = 1.2;
            tryReadNumber(inputs, {QStringLiteral("roof_slope_deg")}, &slopeDeg);
            tryReadNumber(inputs, {QStringLiteral("rafter_spacing_m")}, &spacingM);
            tryReadNumber(inputs, {QStringLiteral("ry_mpa")}, &ryMpa);
            tryReadNumber(inputs, {QStringLiteral("e_mpa")}, &eMpa);
            tryReadNumber(inputs, {QStringLiteral("deflection_limit_ratio")}, &defRatio);
            tryReadNumber(inputs, {QStringLiteral("gamma_f")}, &gammaF);
            if (slopeDeg < 1.0 || slopeDeg > 75.0 || spacingM <= 0.2 || spacingM > 1.5
                || ryMpa <= 0.0 || eMpa <= 0.0 || defRatio < 100.0 || defRatio > 600.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Rafter geometry or timber material inputs out of domain."));
            }

            const double alphaRad = slopeDeg * kPi / 180.0;
            const double cosA = std::cos(alphaRad);
            const double mu = (slopeDeg <= 30.0) ? 1.0 : ((slopeDeg >= 60.0) ? 0.0 : (60.0 - slopeDeg) / 30.0);
            const double qVertKpa = hasTotal ? totalKpa : (snowKpa * mu + deadKpa / cosA);
            const double qDesignKnM = qVertKpa * spacingM * cosA * cosA;
            const double rafterLenM = spanM / cosA;
            const double mMaxKnm = qDesignKnM * rafterLenM * rafterLenM / 8.0;
            const double wReqCm3 = (mMaxKnm * 1000.0) / ryMpa;
            const double qNormNm = ((qDesignKnM / gammaF) * 1000.0);
            const double ePa = eMpa * 1e6;
            const double deltaNumM4 = 5.0 * qNormNm * std::pow(rafterLenM, 4) / (384.0 * ePa);
            const double iReqCm4 = (deltaNumM4 / (rafterLenM / defRatio)) * 1e8;

            struct RectSec { double b; double h; };
            static constexpr std::array<RectSec, 9> kRafters = {{
                {50, 150}, {50, 200}, {50, 250}, {75, 200}, {75, 250}, {100, 200}, {100, 250}, {100, 300}, {150, 300}
            }};
            double widthMm = 0.0, heightMm = 0.0, wxCm3 = 0.0, ixCm4 = 0.0;
            bool found = false;
            for (const RectSec& rs : kRafters) {
                const double w = (rs.b * rs.h * rs.h / 6.0) / 1000.0;
                const double ix = (rs.b * rs.h * rs.h * rs.h / 12.0) / 10000.0;
                if (w >= wReqCm3 && ix >= iReqCm4) {
                    widthMm = rs.b;
                    heightMm = rs.h;
                    wxCm3 = w;
                    ixCm4 = ix;
                    found = true;
                    break;
                }
            }
            if (!found) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Required rafter section exceeds 150x300 mm timber catalog."));
            }

            r.resolvedInputs = {
                AiCalcInputValue{QStringLiteral("span_m"), spanM, QStringLiteral("m"), QStringLiteral("manual"), true},
                AiCalcInputValue{QStringLiteral("roof_slope_deg"), slopeDeg, QStringLiteral("deg"), QStringLiteral("manual"), true},
                AiCalcInputValue{QStringLiteral("rafter_spacing_m"), spacingM, QStringLiteral("m"), QStringLiteral("manual"), true}
            };
            r.outputs.insert(QStringLiteral("rafter_length_m"), roundDecimals(rafterLenM, 2));
            r.outputUnits.insert(QStringLiteral("rafter_length_m"), QStringLiteral("m"));
            r.outputs.insert(QStringLiteral("M_max_knm"), roundDecimals(mMaxKnm, 2));
            r.outputUnits.insert(QStringLiteral("M_max_knm"), QStringLiteral("kN*m"));
            r.outputs.insert(QStringLiteral("W_required_cm3"), roundDecimals(wReqCm3, 1));
            r.outputUnits.insert(QStringLiteral("W_required_cm3"), QStringLiteral("cm3"));
            r.outputs.insert(QStringLiteral("I_required_cm4"), roundDecimals(iReqCm4, 1));
            r.outputUnits.insert(QStringLiteral("I_required_cm4"), QStringLiteral("cm4"));
            r.outputs.insert(QStringLiteral("section_width_mm"), widthMm);
            r.outputUnits.insert(QStringLiteral("section_width_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("section_height_mm"), heightMm);
            r.outputUnits.insert(QStringLiteral("section_height_mm"), QStringLiteral("mm"));
            r.outputs.insert(QStringLiteral("strength_utilization"), roundDecimals(wReqCm3 / wxCm3, 3));
            r.outputUnits.insert(QStringLiteral("strength_utilization"), QStringLiteral("1"));
            r.outputs.insert(QStringLiteral("deflection_utilization"), roundDecimals(iReqCm4 / ixCm4, 3));
            r.outputUnits.insert(QStringLiteral("deflection_utilization"), QStringLiteral("1"));
            r.details = QJsonObject{
                {QStringLiteral("element_type"), QStringLiteral("rafter")},
                {QStringLiteral("snow_mu"), roundDecimals(mu, 2)},
                {QStringLiteral("profile_designation"), QStringLiteral("%1x%2").arg(static_cast<int>(widthMm)).arg(static_cast<int>(heightMm))}
            };
            return r;
        }

        // elemType == "foundation"
        r.methodologySource = QStringLiteral("СП 22.13330.2016 / СП 63.13330.2018");
        double soilRKpa = 0.0;
        if (!tryReadNumber(inputs, {QStringLiteral("soil_R_kpa"), QStringLiteral("soil_bearing_kpa")}, &soilRKpa)) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Foundation sizing requires soil_R_kpa."),
                              {QStringLiteral("soil_R_kpa")});
        }
        if (soilRKpa <= 0.0 || soilRKpa > 2000.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("soil_R_kpa must be in (0, 2000] kPa."));
        }

        double linearKnM = 0.0, axialKn = 0.0;
        const bool hasLin = tryReadNumber(inputs, {QStringLiteral("linear_load_kn_m"), QStringLiteral("N_kn_m")}, &linearKnM);
        const bool hasAxial = tryReadNumber(inputs, {QStringLiteral("axial_load_kn"), QStringLiteral("N_kn")}, &axialKn);
        const QString fKindRaw = inputs.value(QStringLiteral("foundation_kind")).toString().trimmed().toLower();
        if (!hasLin && !hasAxial) {
            return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                              QStringLiteral("Foundation sizing requires linear_load_kn_m (strip) or axial_load_kn (pad)."),
                              {QStringLiteral("linear_load_kn_m|axial_load_kn")});
        }
        if ((hasLin && linearKnM <= 0.0) || (hasAxial && axialKn <= 0.0)) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Foundation loads must be > 0."));
        }
        const QString fKind = !fKindRaw.isEmpty() ? fKindRaw : (hasLin ? QStringLiteral("strip") : QStringLiteral("pad"));
        if (fKind != QStringLiteral("strip") && fKind != QStringLiteral("pad")) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported foundation_kind '%1' (expected strip or pad).").arg(fKind));
        }
        if ((fKind == QStringLiteral("strip") && !hasLin) || (fKind == QStringLiteral("pad") && !hasAxial)) {
            return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                              QStringLiteral("foundation_kind '%1' does not match provided load parameter.").arg(fKind));
        }

        double depthM = 1.2;
        tryReadNumber(inputs, {QStringLiteral("foundation_depth_m")}, &depthM);
        if (depthM < 0.3 || depthM > 6.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("foundation_depth_m must be within [0.3, 6.0] m."));
        }
        const double overburdenKpa = 20.0 * depthM;
        const double netCapKpa = soilRKpa - overburdenKpa;
        if (netCapKpa <= 5.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Effective net soil capacity (soil_R_kpa - 20*depth_m = %1 kPa) is insufficient.").arg(netCapKpa, 0, 'f', 1));
        }

        double reqWidthM = 0.0, selWidthM = 0.0, selAreaM2 = 0.0, actualPressureKpa = 0.0;
        if (fKind == QStringLiteral("strip")) {
            reqWidthM = linearKnM / netCapKpa;
            selWidthM = std::max(0.30, std::ceil(reqWidthM / 0.05 - 1e-9) * 0.05);
            selAreaM2 = selWidthM; // per 1 m length
            actualPressureKpa = linearKnM / selWidthM + overburdenKpa;
        } else {
            const double reqAreaM2 = axialKn / netCapKpa;
            reqWidthM = std::sqrt(reqAreaM2);
            selWidthM = std::max(0.60, std::ceil(reqWidthM / 0.10 - 1e-9) * 0.10);
            selAreaM2 = selWidthM * selWidthM;
            actualPressureKpa = axialKn / selAreaM2 + overburdenKpa;
        }

        r.resolvedInputs = {
            AiCalcInputValue{QStringLiteral("soil_R_kpa"), soilRKpa, QStringLiteral("kPa"), QStringLiteral("manual"), true},
            AiCalcInputValue{QStringLiteral("foundation_depth_m"), depthM, QStringLiteral("m"), QStringLiteral("manual"), true}
        };
        r.outputs.insert(QStringLiteral("required_width_m"), roundDecimals(reqWidthM, 3));
        r.outputUnits.insert(QStringLiteral("required_width_m"), QStringLiteral("m"));
        r.outputs.insert(QStringLiteral("selected_width_m"), roundDecimals(selWidthM, 2));
        r.outputUnits.insert(QStringLiteral("selected_width_m"), QStringLiteral("m"));
        r.outputs.insert(QStringLiteral("selected_area_m2"), roundDecimals(selAreaM2, 2));
        r.outputUnits.insert(QStringLiteral("selected_area_m2"), QStringLiteral("m2"));
        r.outputs.insert(QStringLiteral("actual_pressure_kpa"), roundDecimals(actualPressureKpa, 1));
        r.outputUnits.insert(QStringLiteral("actual_pressure_kpa"), QStringLiteral("kPa"));
        r.outputs.insert(QStringLiteral("pressure_utilization"), roundDecimals(actualPressureKpa / soilRKpa, 3));
        r.outputUnits.insert(QStringLiteral("pressure_utilization"), QStringLiteral("1"));
        r.details = QJsonObject{
            {QStringLiteral("element_type"), QStringLiteral("foundation")},
            {QStringLiteral("foundation_kind"), fKind},
            {QStringLiteral("overburden_kpa"), roundDecimals(overburdenKpa, 1)}
        };
        return r;
    }

    // pipe_flow
    double dMm = 0.0;
    QString dKey;
    AiCalcResult convErr;
    const bool hasD = tryResolveDiameterMm(inputs, &dMm, &dKey, &convErr);
    if (!hasD && convErr.status == AiCalcStatus::OutOfDomain) {
        convErr.procedureId = meta.id;
        convErr.procedureVersion = meta.version;
        convErr.calcProfileId = profile.id;
        return convErr;
    }

    double vMs = 0.0, qM3h = 0.0, qLs = 0.0;
    QString vKey, qhKey, qlKey;
    const bool hasV = tryReadNumber(inputs, {QStringLiteral("V_ms"), QStringLiteral("v_ms")}, &vMs, &vKey);
    const bool hasQh = tryReadNumber(inputs, {QStringLiteral("Q_m3h"), QStringLiteral("q_m3h")}, &qM3h, &qhKey);
    const bool hasQl = tryReadNumber(inputs, {QStringLiteral("Q_ls"), QStringLiteral("q_ls")}, &qLs, &qlKey);

    QStringList missing;
    if (!hasD) missing.append(QStringLiteral("D_mm"));
    if (!hasV && !hasQh && !hasQl) missing.append(QStringLiteral("V_ms|Q_m3h|Q_ls"));
    if (!missing.isEmpty()) {
        return failResult(AiCalcStatus::IncompleteInputs, meta, profile.id,
                          QStringLiteral("Missing required input(s): %1.").arg(missing.join(QStringLiteral(", "))),
                          missing);
    }
    if (dMm <= 0.0 || (hasV && vMs < 0.0) || (hasQh && qM3h < 0.0) || (hasQl && qLs < 0.0)) {
        return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                          QStringLiteral("Inputs out of domain: D_mm > 0 and flow/velocity >= 0."));
    }

    const double dM = dMm / 1000.0;
    const double areaM2 = kPi * dM * dM / 4.0;

    double refM3s = 0.0;
    if (hasV) {
        refM3s = areaM2 * vMs;
    } else if (hasQh) {
        refM3s = qM3h / 3600.0;
    } else {
        refM3s = qLs / 1000.0;
    }

    if (hasV && hasQh) {
        const double qFromV = areaM2 * vMs * 3600.0;
        const double scale = std::max(1e-9, std::max(qFromV, qM3h));
        if (std::fabs(qFromV - qM3h) / scale > 0.02) {
            return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                              QStringLiteral("Contradictory V_ms and Q_m3h values."));
        }
    }
    if (hasQh && hasQl) {
        const double qLsFromH = qM3h * (1000.0 / 3600.0);
        const double scale = std::max(1e-9, std::max(qLsFromH, qLs));
        if (std::fabs(qLsFromH - qLs) / scale > 0.02) {
            return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                              QStringLiteral("Contradictory Q_m3h and Q_ls values."));
        }
    }
    if (hasV && hasQl) {
        const double qLsFromV = areaM2 * vMs * 1000.0;
        const double scale = std::max(1e-9, std::max(qLsFromV, qLs));
        if (std::fabs(qLsFromV - qLs) / scale > 0.02) {
            return failResult(AiCalcStatus::ContradictoryInputs, meta, profile.id,
                              QStringLiteral("Contradictory V_ms and Q_ls values."));
        }
    }

    const double outV = hasV ? vMs : (refM3s / areaM2);
    const double outQh = hasQh ? qM3h : (refM3s * 3600.0);
    const double outQl = hasQl ? qLs : (refM3s * 1000.0);

    AiCalcResult r;
    r.ok = true;
    r.status = AiCalcStatus::Ok;
    r.procedureId = meta.id;
    r.procedureVersion = meta.version;
    r.calcProfileId = profile.id;
    r.methodologySource = meta.methodologySource;
    r.roundingRule = meta.roundingRule;
    r.resolvedInputs = {
        AiCalcInputValue{QStringLiteral("D_mm"), dMm, QStringLiteral("mm"),
                         resolveSource(inputSources, QStringLiteral("D_mm"), dKey, QStringLiteral("manual")), true}
    };
    if (hasV) {
        r.resolvedInputs.append(AiCalcInputValue{QStringLiteral("V_ms"), vMs, QStringLiteral("m/s"),
            resolveSource(inputSources, QStringLiteral("V_ms"), vKey, QStringLiteral("manual")), true});
    }
    if (hasQh) {
        r.resolvedInputs.append(AiCalcInputValue{QStringLiteral("Q_m3h"), qM3h, QStringLiteral("m3/h"),
            resolveSource(inputSources, QStringLiteral("Q_m3h"), qhKey, QStringLiteral("manual")), true});
    }
    if (hasQl) {
        r.resolvedInputs.append(AiCalcInputValue{QStringLiteral("Q_ls"), qLs, QStringLiteral("l/s"),
            resolveSource(inputSources, QStringLiteral("Q_ls"), qlKey, QStringLiteral("manual")), true});
    }
    r.outputs.insert(QStringLiteral("area_m2"), roundDecimals(areaM2, 6));
    r.outputUnits.insert(QStringLiteral("area_m2"), QStringLiteral("m2"));
    r.outputs.insert(QStringLiteral("V_ms"), roundDecimals(outV, 3));
    r.outputUnits.insert(QStringLiteral("V_ms"), QStringLiteral("m/s"));
    r.outputs.insert(QStringLiteral("Q_m3h"), roundDecimals(outQh, 3));
    r.outputUnits.insert(QStringLiteral("Q_m3h"), QStringLiteral("m3/h"));
    r.outputs.insert(QStringLiteral("Q_ls"), roundDecimals(outQl, 3));
    r.outputUnits.insert(QStringLiteral("Q_ls"), QStringLiteral("l/s"));
    return r;
}
