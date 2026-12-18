#include "engineering/AiCalcRegistry.h"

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
            QStringLiteral("Расчёт потерь напряжения в линии"),
            QStringLiteral("ПУЭ-7 п. 1.3.10 / ГОСТ 32144-2013"),
            QStringLiteral("dU_v:3dp; dU_percent,I_a:2dp"),
            {QStringLiteral("L_m|L_mm"), QStringLiteral("S_mm2"), QStringLiteral("I_a|P_kw")},
            {QStringLiteral("phases"), QStringLiteral("U_v"), QStringLiteral("cos_phi"), QStringLiteral("material"), QStringLiteral("max_voltage_drop_pct")},
            QStringLiteral("L_m > 0; S_mm2 > 0; phases in {1,3}; U_v > 0; 0 < cos_phi <= 1; material in {cu,al}")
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
            QStringLiteral("1.0.0"),
            QStringLiteral("Расчёт расчётных нагрузок, токов, номиналов аппаратов защиты и падения напряжения ЭОМ по группам"),
            QStringLiteral("СП 256.1325800.2016 / ПУЭ-7 / ГОСТ 32144-2013"),
            QStringLiteral("power,I_a,dU_percent:2dp; dU_v:3dp"),
            {QStringLiteral("groups")},
            {QStringLiteral("panel_simultaneity"), QStringLiteral("panel_U_v"), QStringLiteral("feeder_L_m"), QStringLiteral("feeder_S_mm2"), QStringLiteral("feeder_material"), QStringLiteral("material"), QStringLiteral("max_voltage_drop_pct")},
            QStringLiteral("groups non-empty; P_kw > 0; L_m > 0; S_mm2 > 0; phases in {1,3}; 0 < kd <= 1; 0 < cos_phi <= 1")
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
            QStringLiteral("preliminary_structural_sizing"),
            QStringLiteral("1.0.0"),
            QStringLiteral("Предварительный подбор сечений балки, деревянного стропила или подошвы фундамента"),
            QStringLiteral("СП 16.13330.2017 / СП 64.13330.2017 / СП 22.13330.2016"),
            QStringLiteral("section_mm:catalog_or_50mm; width_m:0.05m; stresses,utilization:3dp"),
            {QStringLiteral("element_type"), QStringLiteral("beam/rafter: span_m+load; foundation: soil_R_kpa+load")},
            {QStringLiteral("beam_material"), QStringLiteral("q_kn_m"), QStringLiteral("P_point_kn"), QStringLiteral("deflection_limit_ratio"), QStringLiteral("ry_mpa"), QStringLiteral("gamma_c"), QStringLiteral("gamma_f"), QStringLiteral("roof_slope_deg"), QStringLiteral("snow_load_kpa"), QStringLiteral("dead_load_kpa"), QStringLiteral("rafter_spacing_m"), QStringLiteral("foundation_kind"), QStringLiteral("linear_load_kn_m"), QStringLiteral("axial_load_kn"), QStringLiteral("foundation_depth_m")},
            QStringLiteral("предварительный подбор; требует проверки конструктором/МКЭ. element_type in {beam,rafter,foundation}"),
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
    return buildCatalog();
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
    } else if (canonicalProc == QStringLiteral("pipe_sizing")
               || canonicalProc == QStringLiteral("hvac_pipe_sizing")
               || canonicalProc == QStringLiteral("ov_vk_pipe_sizing")) {
        canonicalProc = QStringLiteral("hydraulic_pipe_sizing");
    } else if (canonicalProc == QStringLiteral("structural_sizing")
               || canonicalProc == QStringLiteral("beam_sizing")
               || canonicalProc == QStringLiteral("rafter_sizing")
               || canonicalProc == QStringLiteral("foundation_sizing")) {
        canonicalProc = QStringLiteral("preliminary_structural_sizing");
    }

    AiCalcProcedureMeta meta;
    bool foundMeta = false;
    for (const AiCalcProcedureMeta& m : buildCatalog()) {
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
        if (matRaw == QStringLiteral("cu") || matRaw == QStringLiteral("медь") || matRaw == QStringLiteral("copper")) {
            rho = profile.rhoCuOhmMm2PerM;
        } else if (matRaw == QStringLiteral("al") || matRaw == QStringLiteral("алюминий") || matRaw == QStringLiteral("aluminum")) {
            rho = profile.rhoAlOhmMm2PerM;
        } else {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Unsupported conductor material '%1' (expected cu or al).").arg(matRaw));
        }

        if (lM <= 0.0 || sMm2 <= 0.0 || uV <= 0.0 || cosPhi <= 0.0 || cosPhi > 1.0 || maxDropPct <= 0.0) {
            return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                              QStringLiteral("Inputs out of domain: require L_m > 0, S_mm2 > 0, U_v > 0, 0 < cos_phi <= 1."));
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

        const double factor = (phases == 3) ? std::sqrt(3.0) : 2.0;
        const double dUV = factor * iA * (rho * lM / sMm2) * cosPhi;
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
                                        : QStringLiteral("profile_default"), hasMaxDrop}
        };
        r.outputs.insert(QStringLiteral("I_a"), roundDecimals(iA, 2));
        r.outputUnits.insert(QStringLiteral("I_a"), QStringLiteral("A"));
        r.outputs.insert(QStringLiteral("dU_v"), roundDecimals(dUV, 3));
        r.outputUnits.insert(QStringLiteral("dU_v"), QStringLiteral("V"));
        r.outputs.insert(QStringLiteral("dU_percent"), roundDecimals(dUPct, 2));
        r.outputUnits.insert(QStringLiteral("dU_percent"), QStringLiteral("%"));
        r.outputs.insert(QStringLiteral("rho_ohm_mm2_m"), rho);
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
        double feederRho = tmpRho;
        if (hasFeederL) {
            if (feederLM <= 0.0 || feederSMm2 <= 0.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("feeder_L_m and feeder_S_mm2 must be > 0."));
            }
            const QString feederMat = inputs.value(QStringLiteral("feeder_material")).toString(defaultMatRaw).trimmed().toLower();
            if (!resolveRho(feederMat, &feederRho, nullptr)) {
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
        auto conservativeCableLimit = [](double sMm2, bool isCu) -> double {
            struct Row { double s; double cuA; };
            static constexpr std::array<Row, 11> kAmp = {{
                {1.5, 15.0}, {2.5, 21.0}, {4.0, 27.0}, {6.0, 34.0}, {10.0, 50.0},
                {16.0, 70.0}, {25.0, 85.0}, {35.0, 100.0}, {50.0, 135.0}, {70.0, 175.0}, {95.0, 215.0}
            }};
            double limit = 0.0;
            for (const Row& row : kAmp) {
                if (sMm2 >= row.s - 1e-6) {
                    limit = row.cuA;
                }
            }
            if (limit <= 0.0) {
                limit = sMm2 * 8.0;
            }
            return isCu ? limit : (limit * 0.78);
        };

        double sumPInst = 0.0, sumPCalc = 0.0, sumQCalc = 0.0, maxGroupDropPct = 0.0;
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
            const QString gMat = g.value(QStringLiteral("material")).toString(defaultMatRaw).trimmed().toLower();
            double rho = 0.0;
            bool isCu = true;
            if (!resolveRho(gMat, &rho, &isCu)) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Unsupported material '%1' in groups[%2].").arg(gMat).arg(i));
            }

            if (pKw <= 0.0 || lM <= 0.0 || sMm2 <= 0.0 || uV <= 0.0
                || kd <= 0.0 || kd > 1.0 || cosPhi <= 0.0 || cosPhi > 1.0) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("groups[%1] (%2) parameters out of domain.").arg(i).arg(gName));
            }

            const double pCalc = pKw * kd;
            const double tanPhi = std::tan(std::acos(std::clamp(cosPhi, 0.0, 1.0)));
            const double qCalc = pCalc * tanPhi;
            const double iA = (phases == 3)
                ? (pCalc * 1000.0) / (std::sqrt(3.0) * uV * cosPhi)
                : (pCalc * 1000.0) / (uV * cosPhi);
            const double factor = (phases == 3) ? std::sqrt(3.0) : 2.0;
            const double dUV = factor * iA * (rho * lM / sMm2) * cosPhi;
            const double dUPct = (dUV / uV) * 100.0;
            const int mcbA = pickMcbRating(iA);
            const double ampLimit = conservativeCableLimit(sMm2, isCu);

            if (dUPct > maxDropPct) {
                warnings.append(QStringLiteral("Группа %1: потеря напряжения %2% превышает предел %3%.")
                                    .arg(gName)
                                    .arg(roundDecimals(dUPct, 2), 0, 'f', 2)
                                    .arg(maxDropPct, 0, 'f', 2));
            }
            if (iA > ampLimit) {
                warnings.append(QStringLiteral("Группа %1: расчётный ток %2 А превышает ориентировочный длительно допустимый ток жилы %3 мм2 (%4 А).")
                                    .arg(gName)
                                    .arg(roundDecimals(iA, 2), 0, 'f', 2)
                                    .arg(sMm2, 0, 'g', 4)
                                    .arg(roundDecimals(ampLimit, 1), 0, 'f', 1));
            }

            sumPInst += pKw;
            sumPCalc += pCalc;
            sumQCalc += qCalc;
            maxGroupDropPct = std::max(maxGroupDropPct, dUPct);

            groupDetails.append(QJsonObject{
                {QStringLiteral("name"), gName},
                {QStringLiteral("phases"), phases},
                {QStringLiteral("material"), gMat},
                {QStringLiteral("P_installed_kw"), roundDecimals(pKw, 2)},
                {QStringLiteral("P_calc_kw"), roundDecimals(pCalc, 2)},
                {QStringLiteral("Q_calc_kvar"), roundDecimals(qCalc, 2)},
                {QStringLiteral("I_a"), roundDecimals(iA, 2)},
                {QStringLiteral("S_mm2"), sMm2},
                {QStringLiteral("L_m"), roundDecimals(lM, 2)},
                {QStringLiteral("dU_v"), roundDecimals(dUV, 3)},
                {QStringLiteral("dU_percent"), roundDecimals(dUPct, 2)},
                {QStringLiteral("recommended_mcb_a"), mcbA},
                {QStringLiteral("ampacity_ok"), iA <= ampLimit},
                {QStringLiteral("drop_ok"), dUPct <= maxDropPct}
            });
        }

        const double panelP = sumPCalc * panelSim;
        const double panelQ = sumQCalc * panelSim;
        const double panelS = std::hypot(panelP, panelQ);
        const double cosWeighted = (panelS > 1e-9) ? (panelP / panelS) : 1.0;
        const double iPanel3ph = (panelS * 1000.0) / (std::sqrt(3.0) * panelUV);
        double feederDUPct = 0.0;
        if (hasFeederL) {
            const double feederDUV = std::sqrt(3.0) * iPanel3ph * (feederRho * feederLM / feederSMm2) * cosWeighted;
            feederDUPct = (feederDUV / panelUV) * 100.0;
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
        r.outputs.insert(QStringLiteral("recommended_main_mcb_a"), static_cast<double>(pickMcbRating(iPanel3ph)));
        r.outputUnits.insert(QStringLiteral("recommended_main_mcb_a"), QStringLiteral("A"));
        r.warnings = warnings;
        r.details = QJsonObject{{QStringLiteral("groups"), groupDetails}};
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
            tryReadNumber(inputs, {QStringLiteral("deflection_limit_ratio")}, &defRatio);
            tryReadNumber(inputs, {QStringLiteral("ry_mpa")}, &ryMpa);
            tryReadNumber(inputs, {QStringLiteral("gamma_c")}, &gammaC);
            tryReadNumber(inputs, {QStringLiteral("gamma_f")}, &gammaF);
            if (defRatio < 100.0 || defRatio > 1000.0 || ryMpa <= 0.0 || gammaC <= 0.5 || gammaC > 1.1 || gammaF < 1.0 || gammaF > 1.5) {
                return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                  QStringLiteral("Beam design factors out of domain."));
            }

            const double eMpa = (bMat == QStringLiteral("steel")) ? 206000.0 : 10000.0;
            const double mMaxKnm = (qKnM * spanM * spanM / 8.0) + (pKn * spanM / 4.0);
            const double qMaxKn = (qKnM * spanM * 0.5) + (pKn * 0.5);
            const double wReqCm3 = (mMaxKnm * 1000.0) / (ryMpa * gammaC);
            const double qNormNm = (qKnM / gammaF) * 1000.0;
            const double pNormN = (pKn / gammaF) * 1000.0;
            const double ePa = eMpa * 1e6;
            const double fLimM = spanM / defRatio;
            const double deltaNumM4 = (5.0 * qNormNm * std::pow(spanM, 4) / (384.0 * ePa))
                                    + (pNormN * std::pow(spanM, 3) / (48.0 * ePa));
            const double iReqCm4 = (deltaNumM4 / fLimM) * 1e8;

            QString designation;
            double wxCm3 = 0.0, ixCm4 = 0.0, widthMm = 0.0, heightMm = 0.0, massKgM = 0.0;
            if (bMat == QStringLiteral("steel")) {
                struct SteelBeam { const char16_t* name; double wCm3; double iCm4; double hMm; double bMm; double kgM; };
                static constexpr std::array<SteelBeam, 14> kIBeams = {{
                    {u"10Б1", 34.2, 171.0, 100, 55, 8.1}, {u"12Б1", 51.3, 308.0, 120, 64, 10.4},
                    {u"14Б1", 72.1, 505.0, 140, 73, 12.9}, {u"16Б1", 98.7, 789.0, 160, 82, 15.8},
                    {u"18Б1", 131.0, 1180.0, 180, 91, 18.8}, {u"20Б1", 184.0, 1840.0, 200, 100, 21.3},
                    {u"23Б1", 252.0, 2900.0, 230, 110, 25.8}, {u"25Б1", 307.0, 3840.0, 248, 124, 25.7},
                    {u"30Б1", 464.0, 6950.0, 296, 149, 32.9}, {u"35Б1", 652.0, 11410.0, 346, 174, 41.2},
                    {u"40Б1", 894.0, 17870.0, 392, 199, 51.8}, {u"45Б1", 1182.0, 26590.0, 443, 199, 59.8},
                    {u"50Б1", 1545.0, 38620.0, 492, 200, 73.0}, {u"60Б1", 2425.0, 72740.0, 596, 199, 94.6}
                }};
                bool found = false;
                for (const SteelBeam& sb : kIBeams) {
                    if (sb.wCm3 >= wReqCm3 && sb.iCm4 >= iReqCm4) {
                        designation = QStringView(sb.name).toString();
                        wxCm3 = sb.wCm3;
                        ixCm4 = sb.iCm4;
                        heightMm = sb.hMm;
                        widthMm = sb.bMm;
                        massKgM = sb.kgM;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    return failResult(AiCalcStatus::OutOfDomain, meta, profile.id,
                                      QStringLiteral("Required beam section (W=%1 cm3, I=%2 cm4) exceeds 60B1 I-beam catalog.")
                                          .arg(wReqCm3, 0, 'f', 1).arg(iReqCm4, 0, 'f', 0));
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
                    if (w >= wReqCm3 && ix >= iReqCm4) {
                        designation = QStringLiteral("%1x%2").arg(static_cast<int>(rs.b)).arg(static_cast<int>(rs.h));
                        wxCm3 = w;
                        ixCm4 = ix;
                        widthMm = rs.b;
                        heightMm = rs.h;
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
            r.outputs.insert(QStringLiteral("deflection_utilization"), roundDecimals(iReqCm4 / ixCm4, 3));
            r.outputUnits.insert(QStringLiteral("deflection_utilization"), QStringLiteral("1"));
            if (massKgM > 0.0) {
                r.outputs.insert(QStringLiteral("section_mass_kg_m"), roundDecimals(massKgM, 1));
                r.outputUnits.insert(QStringLiteral("section_mass_kg_m"), QStringLiteral("kg/m"));
            }
            r.details = QJsonObject{
                {QStringLiteral("element_type"), QStringLiteral("beam")},
                {QStringLiteral("beam_material"), bMat},
                {QStringLiteral("profile_designation"), designation},
                {QStringLiteral("W_provided_cm3"), roundDecimals(wxCm3, 1)},
                {QStringLiteral("I_provided_cm4"), roundDecimals(ixCm4, 1)}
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
