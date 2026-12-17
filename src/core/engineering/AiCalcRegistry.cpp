#include "engineering/AiCalcRegistry.h"

#include "intl/AiUnitCatalog.h"

#include <QJsonArray>
#include <QJsonValue>

#include <cmath>

namespace
{

constexpr double kPi = 3.14159265358979323846;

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
        {QStringLiteral("applicability_notes"), applicabilityNotes}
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
    QString canonicalProc = procedureId.trimmed().toLower();
    if (canonicalProc == QStringLiteral("3phase_current")) {
        canonicalProc = QStringLiteral("three_phase_current");
    } else if (canonicalProc == QStringLiteral("1phase_current")) {
        canonicalProc = QStringLiteral("single_phase_current");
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
