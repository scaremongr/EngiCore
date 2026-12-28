#include "engineering/AiCalcInputReader.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{

enum class Kind { Number, Text, Bool, Phases, Breaker, Conductor, Curve, Groups, EnvelopeItems, Id, Items, Object, Raw };

struct Alias
{
    QString name;
    QString unit; // empty: same unit as the field
};

struct Field
{
    QString name;
    QString unit;
    Kind kind = Kind::Number;
    std::vector<Alias> aliases;
    double tolerance = 0.005; // relative difference allowed between two spellings of one quantity
    std::vector<Field> items = {}; // fields of the objects of Items and Object
};

Field number(const char* name, const char* unit, std::vector<Alias> aliases = {}, double tolerance = 0.005)
{
    return Field{QString::fromLatin1(name), QString::fromLatin1(unit), Kind::Number, std::move(aliases), tolerance};
}

Field other(const char* name, Kind kind, const std::vector<Alias>& aliases = {})
{
    return Field{QString::fromLatin1(name), QString(), kind, aliases, 0.0};
}

Field text(const char* name, std::vector<Alias> aliases = {}, Kind kind = Kind::Text)
{
    return Field{QString::fromLatin1(name), QString(), kind, std::move(aliases), 0.0};
}

Field items(const char* name, std::vector<Field> fields, std::vector<Alias> aliases = {}, Kind kind = Kind::Items)
{
    return Field{QString::fromLatin1(name), QString(), kind, std::move(aliases), 0.0, std::move(fields)};
}

Alias alias(const char* name, const char* unit = "")
{
    return Alias{QString::fromLatin1(name), QString::fromLatin1(unit)};
}

Field lengthField()
{
    return number("L_m", "m", {alias("length_m"), alias("L_mm", "mm"), alias("length_mm", "mm")});
}

std::vector<Field> conductorFields()
{
    return {
        number("X0_ohm_per_km", "Ohm/km", {alias("x0_ohm_km")}),
        number("temp_c", "C", {alias("conductor_temp_c")}),
        number("alpha_per_k", "1/K"),
        other("material", Kind::Conductor)
    };
}

void append(std::vector<Field>& to, std::vector<Field> from)
{
    to.insert(to.end(), from.begin(), from.end());
}

std::vector<Field> groupFields()
{
    return {
        number("P_kw", "kW", {alias("power_kw")}),
        lengthField(),
        number("S_mm2", "mm2", {alias("section_mm2")}),
        other("phases", Kind::Phases),
        other("phase", Kind::Text),
        number("kd", "1", {alias("demand_factor")}),
        number("cos_phi", "1"),
        number("eta", "1"),
        number("U_v", "V", {alias("voltage_v")}),
        number("X0_ohm_per_km", "Ohm/km", {alias("x0_ohm_km")}),
        other("material", Kind::Conductor),
        other("mcb_a", Kind::Breaker),
        other("mcb_curve", Kind::Curve)
    };
}

std::vector<Field> envelopeItemFields()
{
    return {
        number("area_m2", "m2", {alias("area")}),
        number("R_m2kw", "m2K/W", {alias("R")}),
        number("U_w_m2k", "W/m2K", {alias("U")}),
        number("n_factor", "1", {alias("n_temp_factor")}),
        number("add_coeff", "1", {alias("orient_coeff")})
    };
}

std::vector<Field> nodalLoadFields()
{
    return {
        number("fx_kn", "kN", {alias("Fx")}), number("fy_kn", "kN", {alias("Fy")}), number("fz_kn", "kN", {alias("Fz")}),
        number("mx_knm", "kN*m", {alias("Mx")}), number("my_knm", "kN*m", {alias("My")}), number("mz_knm", "kN*m", {alias("Mz")})
    };
}

std::vector<Field> memberLoadFields()
{
    return {
        number("qx_kn_m", "kN/m"), number("qy_kn_m", "kN/m", {alias("q_kn_m")}), number("qz_kn_m", "kN/m"),
        number("q1_y_kn_m", "kN/m", {alias("qy_start_kn_m"), alias("q1_kn_m")}), number("q2_y_kn_m", "kN/m", {alias("qy_end_kn_m"), alias("q2_kn_m")}),
        number("delta_t_c", "K"), number("delta_t_grad_c", "K")
    };
}

std::vector<Field> frameFields()
{
    const std::vector<Field> steel = {number("E_gpa", "GPa"), number("G_gpa", "GPa"), number("Ry_mpa", "MPa"), number("gamma_c", "1")};
    std::vector<Field> node = {
        text("id", {}, Kind::Id), number("x", "m", {alias("x_m"), alias("x_mm", "mm")}), number("y", "m", {alias("y_m"), alias("y_mm", "mm")}),
        number("z", "m", {alias("z_m"), alias("z_mm", "mm")}), text("support"),
        other("fix_ux", Kind::Bool), other("fix_uy", Kind::Bool), other("fix_uz", Kind::Bool),
        other("fix_rx", Kind::Bool), other("fix_ry", Kind::Bool), other("fix_rz", Kind::Bool),
        number("kx_kn_m", "kN/m"), number("ky_kn_m", "kN/m"), number("kz_kn_m", "kN/m"),
        number("krx_knm_rad", "kN*m/rad"), number("kry_knm_rad", "kN*m/rad"), number("krz_knm_rad", "kN*m/rad")
    };
    append(node, nodalLoadFields());
    std::vector<Field> member = {
        text("id", {}, Kind::Id), text("start", {alias("node_i"), alias("from")}, Kind::Id), text("end", {alias("node_j"), alias("to")}, Kind::Id),
        text("type"), text("profile", {alias("section")}), text("section_shape", {alias("shape")}),
        number("diameter_mm", "mm", {alias("d_mm"), alias("D_outer_mm")}), number("inner_diameter_mm", "mm", {alias("d_inner_mm")}), number("wall_mm", "mm"),
        number("width_mm", "mm", {alias("b_mm")}), number("height_mm", "mm", {alias("h_mm")}),
        number("A_cm2", "cm2"), number("Iz_cm4", "cm4", {alias("I_cm4")}), number("Iy_cm4", "cm4"), number("J_cm4", "cm4"),
        number("Wz_cm3", "cm3", {alias("W_cm3")}), number("Wy_cm3", "cm3"), number("alpha_per_c", "1/K"),
        other("release_i", Kind::Bool, {alias("release_start"), alias("hinge_start"), alias("hinge_i")}),
        other("release_j", Kind::Bool, {alias("release_end"), alias("hinge_end"), alias("hinge_j")})
    };
    append(member, steel);
    append(member, memberLoadFields());
    std::vector<Field> nodal = {text("node", {alias("node_id")}, Kind::Id)};
    append(nodal, nodalLoadFields());
    std::vector<Field> load = {
        text("member", {alias("member_id")}, Kind::Id), text("type"), text("coord_system", {alias("axes")}), number("a_m", "m", {alias("x_m"), alias("a_mm", "mm")}),
        number("px_kn", "kN"), number("py_kn", "kN", {alias("P_kn")}), number("pz_kn", "kN"),
        number("mx_knm", "kN*m"), number("my_knm", "kN*m"), number("mz_knm", "kN*m")
    };
    append(load, memberLoadFields());
    std::vector<Field> f = {
        text("dimension"), items("nodes", node), items("members", member), items("nodal_loads", nodal), items("member_loads", load),
        other("auto_select_section", Kind::Bool), text("catalog"), text("profile_family"), number("deflection_limit_ratio", "1")
    };
    append(f, steel);
    return f;
}

std::vector<Field> toleranceFields()
{
    const std::vector<Field> link = {
        text("id", {}, Kind::Id), number("nominal_mm", "mm", {alias("nominal")}), other("direction", Kind::Raw), number("k_dist", "1", {alias("k")}),
        text("tolerance_class", {alias("iso_class")}), number("es_mm", "mm", {alias("upper_dev_mm"), alias("es_um", "um"), alias("upper_dev_um", "um")}),
        number("ei_mm", "mm", {alias("lower_dev_mm"), alias("ei_um", "um"), alias("lower_dev_um", "um")}), number("tolerance_mm", "mm"), number("pm_mm", "mm")
    };
    return {
        items("links", link), text("fit"), number("nominal_mm", "mm", {alias("D_mm")}), text("hole_class"), text("shaft_class"), text("mode"),
        number("risk_pct", "%"), number("t_sigma", "1"), number("target_tolerance_mm", "mm", {alias("T_delta_mm")})
    };
}

std::vector<Field> networkFields()
{
    const std::vector<Field> node = {
        text("id", {}, Kind::Id), text("role"), number("demand_ls", "l/s", {alias("demand_m3h", "m3/h"), alias("demand_m3s", "m3/s")}),
        number("elevation_m", "m", {alias("z_m")})
    };
    const std::vector<Field> branch = {
        text("id", {}, Kind::Id), text("from", {}, Kind::Id), text("to", {}, Kind::Id), number("length_m", "m", {alias("L_m"), alias("length_mm", "mm")}),
        text("shape"), number("DN_mm", "mm", {alias("DN")}), number("diameter_mm", "mm", {alias("inner_diameter_mm"), alias("D_mm")}),
        number("width_mm", "mm", {alias("W_mm")}), number("height_mm", "mm", {alias("H_mm")}), number("roughness_mm", "mm"),
        number("zeta_local", "1", {alias("zeta")}), number("equipment_dp_pa", "Pa")
    };
    return {
        items("nodes", node), items("branches", branch, {alias("edges"), alias("pipes"), alias("ducts")}), text("medium"),
        number("fluid_temp_c", "C", {alias("temp_c"), alias("air_temp_c")}), number("glycol_pct", "%"), other("auto_size", Kind::Bool),
        number("max_velocity_ms", "m/s"), number("max_unit_loss_pa_m", "Pa/m", {alias("max_unit_head_loss_pa_m")}),
        number("pump_efficiency", "1", {alias("fan_efficiency"), alias("eta")}), number("reserve_head_factor", "1")
    };
}

std::vector<Field> distributionTreeFields()
{
    const std::vector<Field> feeder = {
        number("length_m", "m", {alias("L_m"), alias("length_mm", "mm")}), other("material", Kind::Conductor), number("S_mm2", "mm2", {alias("section_mm2")}),
        other("auto_size", Kind::Bool), other("mcb_curve", Kind::Curve), other("mcb_a", Kind::Breaker, {alias("In_a")}), number("X0_ohm_per_km", "Ohm/km")
    };
    std::vector<Field> node = {
        text("id", {}, Kind::Id), text("parent", {}, Kind::Id), text("kind"), number("P_kw", "kW", {alias("power_kw")}), number("cos_phi", "1"),
        number("kd", "1", {alias("demand_factor")}), number("ks", "1", {alias("simultaneity")}), other("phases", Kind::Phases), other("phase", Kind::Text),
        items("feeder", feeder, {}, Kind::Object)
    };
    append(node, feeder);
    const std::vector<Field> source = {
        text("id", {}, Kind::Id), number("U_line_v", "V", {alias("U_v")}), number("U_phase_v", "V"), number("transformer_kva", "kVA"),
        number("uk_pct", "%", {alias("transformer_uk_pct")}), text("transformer_connection", {alias("connection")}),
        number("r_sys_mohm", "mOhm"), number("x_sys_mohm", "mOhm")
    };
    return {
        items("source", source, {}, Kind::Object), items("nodes", node), number("max_voltage_drop_pct", "%"), number("temp_c", "C", {alias("conductor_temp_c")}),
        text("standard_profile")
    };
}

std::vector<Field> fieldsFor(const QString& proc, const QString& elementType)
{
    if (proc == QLatin1String("frame_beam_2d_3d_fea")) return frameFields();
    if (proc == QLatin1String("mechanical_tolerance_chain")) return toleranceFields();
    if (proc == QLatin1String("hydraulic_duct_network_solver")) return networkFields();
    if (proc == QLatin1String("electrical_distribution_tree")) return distributionTreeFields();
    if (proc == QLatin1String("three_phase_current") || proc == QLatin1String("single_phase_current")) {
        return {
            number("P_kw", "kW", {alias("power_kw")}),
            number("U_v", "V", {alias("voltage_v")}),
            number("cos_phi", "1"),
            number("eta", "1")
        };
    }
    if (proc == QLatin1String("voltage_drop")) {
        std::vector<Field> f = {
            lengthField(),
            number("S_mm2", "mm2", {alias("section_mm2")}),
            number("I_a", "A", {alias("current_a")}),
            number("P_kw", "kW", {alias("power_kw")}),
            other("phases", Kind::Phases),
            number("U_v", "V", {alias("voltage_v")}),
            number("cos_phi", "1"),
            number("eta", "1"),
            number("max_voltage_drop_pct", "%", {alias("max_drop_pct")})
        };
        append(f, conductorFields());
        return f;
    }
    if (proc == QLatin1String("pipe_flow")) {
        return {
            number("D_mm", "mm", {alias("diameter_mm"), alias("D_m", "m"), alias("diameter_m", "m")}),
            number("V_ms", "m/s", {alias("velocity_ms")}),
            number("Q_m3h", "m3/h", {alias("flow_m3h")}),
            number("Q_ls", "l/s", {alias("flow_ls")})
        };
    }
    if (proc == QLatin1String("heat_loss_radiators")) {
        std::vector<Field> f = {
            number("t_inside_c", "C", {alias("t_in_c")}),
            number("t_outside_c", "C", {alias("t_out_c")}),
            number("delta_t_k", "K", {alias("dT_k")}),
            number("reserve_coeff", "1"),
            other("envelope_items", Kind::EnvelopeItems),
            number("room_area_m2", "m2"),
            number("room_volume_m3", "m3", {alias("volume_m3")}),
            number("ceiling_height_m", "m", {alias("H_m")}),
            number("air_changes_h", "1/h", {alias("infiltration_ach"), alias("n_ach")}),
            number("t_supply_c", "C"),
            number("t_return_c", "C"),
            number("delta_t_rad_k", "K"),
            number("section_nominal_w", "W"),
            number("nominal_delta_t_k", "K"),
            number("radiator_exponent_n", "1"),
            number("max_sections_per_radiator", "1")
        };
        for (const char* piece : {"wall", "window", "door", "ceiling", "roof", "floor"}) {
            const QString p = QString::fromLatin1(piece);
            f.push_back(Field{p + QStringLiteral("_area_m2"), QStringLiteral("m2"), Kind::Number, {}, 0.005});
            f.push_back(Field{QStringLiteral("R_") + p, QStringLiteral("m2K/W"), Kind::Number, {Alias{p + QStringLiteral("_R"), QString()}}, 0.005});
            f.push_back(Field{QStringLiteral("U_") + p, QStringLiteral("W/m2K"), Kind::Number, {Alias{p + QStringLiteral("_U"), QString()}}, 0.005});
            f.push_back(Field{QStringLiteral("n_") + p, QStringLiteral("1"), Kind::Number, {}, 0.005});
        }
        return f;
    }
    if (proc == QLatin1String("electrical_groups_load_drop")) {
        std::vector<Field> f = {
            other("groups", Kind::Groups),
            number("panel_simultaneity", "1", {alias("panel_kd")}),
            number("panel_U_v", "V"),
            other("panel_phases", Kind::Phases),
            number("feeder_L_m", "m", {alias("feeder_L_mm", "mm")}),
            number("feeder_S_mm2", "mm2"),
            other("feeder_material", Kind::Conductor),
            number("feeder_X0_ohm_per_km", "Ohm/km"),
            number("max_voltage_drop_pct", "%", {alias("max_drop_pct")}),
            other("auto_upgrade_cable", Kind::Bool)
        };
        append(f, conductorFields());
        return f;
    }
    if (proc == QLatin1String("short_circuit_phase_zero")) {
        std::vector<Field> f = {
            lengthField(),
            number("S_mm2", "mm2", {alias("S_phase_mm2"), alias("section_mm2")}),
            number("S_pe_mm2", "mm2"),
            other("pe_material", Kind::Conductor),
            number("U_phase_v", "V"),
            number("U_line_v", "V"),
            number("transformer_kva", "kVA"),
            number("transformer_uk_pct", "%"),
            other("transformer_connection", Kind::Text),
            number("r_sys_mohm", "mOhm"),
            number("x_sys_mohm", "mOhm"),
            number("c_factor", "1"),
            other("mcb_a", Kind::Breaker),
            other("mcb_curve", Kind::Curve)
        };
        append(f, conductorFields());
        return f;
    }
    if (proc == QLatin1String("hydraulic_pipe_sizing")) {
        return {
            number("Q_ls", "l/s", {alias("flow_ls")}),
            number("Q_m3h", "m3/h", {alias("flow_m3h")}),
            number("Q_kw", "kW", {alias("heat_kw"), alias("thermal_kw")}),
            number("delta_t_k", "K", {alias("dT_k")}),
            lengthField(),
            other("system_kind", Kind::Text),
            other("pipe_material", Kind::Text),
            number("roughness_mm", "mm"),
            number("fluid_temp_c", "C"),
            number("max_velocity_ms", "m/s"),
            number("max_unit_head_loss_pa_m", "Pa/m"),
            number("local_loss_factor", "1"),
            number("fixed_dn_mm", "mm", {alias("DN_mm")})
        };
    }
    if (proc == QLatin1String("duct_aerodynamics_sizing")) {
        return {
            number("Q_m3h", "m3/h", {alias("flow_m3h"), alias("Q_m3s", "m3/s"), alias("Q_ls", "l/s"), alias("flow_ls", "l/s")}, 0.02),
            lengthField(),
            other("shape", Kind::Text),
            number("aspect_ratio", "1"),
            number("fixed_diameter_mm", "mm", {alias("D_mm")}),
            number("fixed_width_mm", "mm"),
            number("fixed_height_mm", "mm"),
            number("max_velocity_ms", "m/s"),
            number("max_unit_loss_pa_m", "Pa/m", {alias("max_unit_head_loss_pa_m")}),
            number("roughness_mm", "mm"),
            number("air_temp_c", "C"),
            number("local_loss_factor", "1"),
            number("zeta_local", "1")
        };
    }
    // preliminary_structural_sizing
    std::vector<Field> f = {other("element_type", Kind::Text)};
    if (elementType == QLatin1String("foundation")) {
        append(f, {
            number("soil_R_kpa", "kPa", {alias("soil_bearing_kpa")}),
            number("linear_load_kn_m", "kN/m", {alias("N_kn_m")}),
            number("axial_load_kn", "kN", {alias("N_kn")}),
            other("foundation_kind", Kind::Text),
            number("foundation_depth_m", "m")
        });
        return f;
    }
    append(f, {
        number("span_m", "m", {alias("L_m"), alias("L_mm", "mm")}),
        number("deflection_limit_ratio", "1"),
        number("ry_mpa", "MPa"),
        number("gamma_f", "1")
    });
    if (elementType == QLatin1String("rafter")) {
        append(f, {
            number("snow_load_kpa", "kPa"),
            number("dead_load_kpa", "kPa"),
            number("total_load_kpa", "kPa"),
            number("roof_slope_deg", "deg"),
            number("rafter_spacing_m", "m"),
            number("e_mpa", "MPa")
        });
        return f;
    }
    append(f, {
        number("q_kn_m", "kN/m", {alias("distributed_load_kn_m")}),
        number("P_point_kn", "kN", {alias("point_load_kn")}),
        other("beam_material", Kind::Text),
        other("support_condition", Kind::Text),
        number("span_count", "1"),
        number("rs_mpa", "MPa", {alias("shear_limit_mpa")}),
        number("gamma_c", "1")
    });
    return f;
}

// Keys that only name or describe an object.
bool isDescriptiveKey(const QString& squashed)
{
    static const QSet<QString> kKeys = {
        QStringLiteral("name"), QStringLiteral("id"), QStringLiteral("label"), QStringLiteral("title"),
        QStringLiteral("mark"), QStringLiteral("comment"), QStringLiteral("comments"), QStringLiteral("note"),
        QStringLiteral("notes"), QStringLiteral("description")
    };
    return kKeys.contains(squashed);
}

QString squashKey(const QString& key)
{
    QString out;
    for (const QChar c : key.toLower()) {
        if (c.isLetterOrNumber()) {
            out.append(c);
        }
    }
    return out;
}

int editDistance(const QString& a, const QString& b)
{
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());
    std::vector<int> prev(static_cast<size_t>(m) + 1), cur(static_cast<size_t>(m) + 1);
    for (int j = 0; j <= m; ++j) {
        prev[static_cast<size_t>(j)] = j;
    }
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const size_t k = static_cast<size_t>(j);
            const int subst = prev[k - 1] + (a.at(i - 1) == b.at(j - 1) ? 0 : 1);
            cur[k] = std::min({prev[k] + 1, cur[k - 1] + 1, subst});
        }
        std::swap(prev, cur);
    }
    return prev[static_cast<size_t>(m)];
}

QString describeValue(const QJsonValue& v)
{
    if (v.isString()) {
        return QStringLiteral("\"%1\"").arg(v.toString().left(60));
    }
    if (v.isBool()) {
        return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    }
    if (v.isDouble()) {
        return QString::number(v.toDouble(), 'g', 12);
    }
    return v.isArray() ? QStringLiteral("an array") : QStringLiteral("an object");
}

bool readPhases(const QJsonValue& v, double* out)
{
    if (v.isDouble()) {
        *out = v.toDouble();
        return true;
    }
    if (!v.isString()) {
        return false;
    }
    const QString t = v.toString().trimmed().toLower();
    static const QRegularExpression kDigit(QStringLiteral("^([0-9]+)\\s*-?\\s*(?:~|p|ph|phase|phases|ф|фаз|фаза|фазы|х?фазн\\p{L}*)?\\.?$"),
                                           QRegularExpression::UseUnicodePropertiesOption);
    const QRegularExpressionMatch m = kDigit.match(t);
    if (m.hasMatch()) {
        *out = m.captured(1).toDouble();
        return true;
    }
    if (t.startsWith(QStringLiteral("однофаз")) || t == QLatin1String("single") || t == QLatin1String("single-phase") || t == QLatin1String("single_phase")) {
        *out = 1.0;
        return true;
    }
    if (t.startsWith(QStringLiteral("трехфаз")) || t.startsWith(QStringLiteral("трёхфаз")) || t == QLatin1String("three") || t == QLatin1String("three-phase") || t == QLatin1String("three_phase")) {
        *out = 3.0;
        return true;
    }
    return false;
}

QString curveLetter(const QString& text)
{
    const QString t = text.trimmed().toUpper();
    if (t == QLatin1String("B") || t == QStringLiteral("В")) return QStringLiteral("B");
    if (t == QLatin1String("C") || t == QStringLiteral("С")) return QStringLiteral("C");
    if (t == QLatin1String("D") || t == QStringLiteral("Д")) return QStringLiteral("D");
    return QString();
}

// Reads 25, "25 A", "C25", "3P C25A"; the letter, when present, is the trip curve.
bool readBreaker(const QJsonValue& v, double* rating, QString* curve)
{
    if (v.isDouble()) {
        *rating = v.toDouble();
        return true;
    }
    if (!v.isString()) {
        return false;
    }
    static const QRegularExpression kRx(QStringLiteral("^(?:[1-4]\\s*[PpРрПп]\\s*)?([BCDbcdВСДвсд])?\\s*(-?\\d+(?:[.,]\\d+)?)\\s*[AaАа]?$"));
    const QRegularExpressionMatch m = kRx.match(v.toString().trimmed());
    if (!m.hasMatch()) {
        return false;
    }
    *curve = curveLetter(m.captured(1));
    *rating = m.captured(2).replace(QLatin1Char(','), QLatin1Char('.')).toDouble();
    return true;
}

bool readBool(const QJsonValue& v, bool* out)
{
    if (v.isBool()) {
        *out = v.toBool();
        return true;
    }
    if (v.isDouble() && (v.toDouble() == 0.0 || v.toDouble() == 1.0)) {
        *out = v.toDouble() == 1.0;
        return true;
    }
    const QString t = v.toString().trimmed().toLower();
    if (t == QLatin1String("true") || t == QLatin1String("yes") || t == QLatin1String("1") || t == QStringLiteral("да")) {
        *out = true;
        return true;
    }
    if (t == QLatin1String("false") || t == QLatin1String("no") || t == QLatin1String("0") || t == QStringLiteral("нет")) {
        *out = false;
        return true;
    }
    return false;
}

// Not a local type of readObject(): MSVC 14.44 stops with an internal error (C1001) on that.
struct Target { const Field* field; QString unit; };

struct Reader
{
    AiCalcInput::NormalizedInputs result;

    bool fail(AiCalcStatus status, const QString& message)
    {
        result.status = status;
        result.error = message;
        return false;
    }

    // Normalises one object; path is "" or "groups[2]." and prefixes every name in messages.
    bool readObject(const QJsonObject& in, const std::vector<Field>& fields, const QString& path,
                    const QMap<QString, QString>& sources, QJsonObject* out)
    {
        QMap<QString, Target> exact;
        QMap<QString, Target> loose;
        for (const Field& f : fields) {
            exact.insert(f.name, Target{&f, f.unit});
            loose.insert(squashKey(f.name), Target{&f, f.unit});
            for (const Alias& a : f.aliases) {
                const Target t{&f, a.unit.isEmpty() ? f.unit : a.unit};
                exact.insert(a.name, t);
                loose.insert(squashKey(a.name), t);
            }
        }

        QMap<QString, QString> usedKey; // canonical name -> key that supplied the value
        for (auto it = in.constBegin(); it != in.constEnd(); ++it) {
            const QString& key = it.key();
            const QJsonValue value = it.value();
            const QString squashed = squashKey(key);
            Target target{nullptr, QString()};
            if (exact.contains(key)) {
                target = exact.value(key);
            } else if (loose.contains(squashed)) {
                target = loose.value(squashed);
            }
            if (!target.field) {
                if (isDescriptiveKey(squashed) || value.isNull()) {
                    continue;
                }
                const QString suggestion = suggestionFor(squashed, loose.keys());
                if (!suggestion.isEmpty()) {
                    return fail(AiCalcStatus::OutOfDomain,
                                QStringLiteral("Unknown input '%1%2'. Did you mean '%3'?")
                                    .arg(path, key, loose.value(suggestion).field->name));
                }
                result.warnings.append(QStringLiteral("Параметр «%1%2» не используется в этом расчёте и не учтён.").arg(path, key));
                continue;
            }
            if (value.isNull() || value.isUndefined() || (value.isString() && value.toString().trimmed().isEmpty())) {
                continue;
            }

            const Field& f = *target.field;
            QJsonValue canonical;
            QString curve;
            if (!readValue(f, target.unit, path + key, value, &canonical, &curve)) {
                return false;
            }
            if (canonical.isUndefined()) {
                continue;
            }
            if (!store(f, path, key, canonical, &usedKey, out)) {
                return false;
            }
            if (!curve.isEmpty()) {
                const Field curveField = other("mcb_curve", Kind::Curve);
                if (!store(curveField, path, key, curve, &usedKey, out)) {
                    return false;
                }
            }
            if (path.isEmpty()) {
                if (sources.contains(key)) {
                    result.sources.insert(f.name, sources.value(key));
                } else if (sources.contains(f.name)) {
                    result.sources.insert(f.name, sources.value(f.name));
                }
            }
        }
        return true;
    }

    static QString suggestionFor(const QString& squashed, const QStringList& known)
    {
        if (squashed.size() < 4) {
            return QString();
        }
        QString best;
        int bestDistance = squashed.size() >= 8 ? 3 : 2; // accept strictly less
        for (const QString& k : known) {
            if (k.size() < 4) {
                continue;
            }
            const int d = editDistance(squashed, k);
            if (d < bestDistance) {
                bestDistance = d;
                best = k;
            }
        }
        return best;
    }

    bool readValue(const Field& f, const QString& unit, const QString& label, const QJsonValue& v, QJsonValue* out, QString* curve)
    {
        const auto unreadable = [&](const QString& expected) {
            return fail(AiCalcStatus::OutOfDomain,
                        QStringLiteral("Input '%1' is present but cannot be read: %2 (expected %3).").arg(label, describeValue(v), expected));
        };
        switch (f.kind) {
        case Kind::Number: {
            const AiCalcInput::ParsedNumber p = AiCalcInput::parseNumber(v);
            if (p.status == AiCalcInput::ParsedNumber::Ambiguous) {
                return fail(AiCalcStatus::OutOfDomain,
                            QStringLiteral("Input '%1' = %2 is ambiguous: the comma may separate decimals or thousands. Pass a JSON number.")
                                .arg(label, describeValue(v)));
            }
            const QString expected = unit == QLatin1String("1") ? QStringLiteral("a number") : QStringLiteral("a number in %1").arg(unit);
            double converted = 0.0;
            if (p.status != AiCalcInput::ParsedNumber::Ok || !AiCalcInput::convertUnitSuffix(p.value, p.suffix, unit, &converted)
                || !AiCalcInput::convertUnitSuffix(converted, unit == f.unit ? QString() : unit, f.unit, &converted)) {
                return unreadable(expected);
            }
            *out = converted;
            return true;
        }
        case Kind::Text:
            if (!v.isString()) {
                return unreadable(QStringLiteral("text"));
            }
            *out = v.toString().trimmed();
            return true;
        case Kind::Bool: {
            bool b = false;
            if (!readBool(v, &b)) {
                return unreadable(QStringLiteral("true or false"));
            }
            *out = b;
            return true;
        }
        case Kind::Phases: {
            double phases = 0.0;
            if (!readPhases(v, &phases)) {
                return unreadable(QStringLiteral("1 or 3"));
            }
            *out = phases;
            return true;
        }
        case Kind::Breaker: {
            double rating = 0.0;
            if (!readBreaker(v, &rating, curve)) {
                return unreadable(QStringLiteral("a rating such as 25 or \"C25\""));
            }
            if (rating < 0.0) {
                return fail(AiCalcStatus::OutOfDomain, QStringLiteral("Input '%1' must be >= 0 (0 = not chosen yet).").arg(label));
            }
            *out = rating > 0.0 ? QJsonValue(rating) : QJsonValue(QJsonValue::Undefined);
            return true;
        }
        case Kind::Curve: {
            const QString letter = curveLetter(v.toString());
            if (letter.isEmpty()) {
                return fail(AiCalcStatus::OutOfDomain,
                            QStringLiteral("Unsupported %1 %2 (expected B, C, or D).").arg(label, describeValue(v)));
            }
            *out = letter;
            return true;
        }
        case Kind::Conductor: {
            const QString id = v.isString() ? AiCalcInput::conductorMaterialId(v.toString()) : QString();
            if (id.isEmpty()) {
                return fail(AiCalcStatus::OutOfDomain,
                            QStringLiteral("Unsupported conductor material in '%1': %2 (expected cu or al).").arg(label, describeValue(v)));
            }
            *out = id;
            return true;
        }
        case Kind::Id:
            if (v.isDouble()) {
                *out = QString::number(v.toDouble(), 'g', 15);
                return true;
            }
            if (!v.isString()) {
                return unreadable(QStringLiteral("text"));
            }
            *out = v.toString().trimmed();
            return true;
        case Kind::Raw:
            *out = v;
            return true;
        case Kind::Items:
            return readArray(f.items, label, v, out);
        case Kind::Object: {
            if (!v.isObject()) {
                return fail(AiCalcStatus::OutOfDomain, QStringLiteral("%1 must be a JSON object.").arg(label));
            }
            QJsonObject item;
            if (!readObject(v.toObject(), f.items, label + QLatin1Char('.'), {}, &item)) {
                return false;
            }
            keepName(v.toObject(), &item);
            *out = item;
            return true;
        }
        case Kind::Groups:
            return readArray(groupFields(), label, v, out);
        case Kind::EnvelopeItems:
            return readArray(envelopeItemFields(), label, v, out);
        }
        return false;
    }

    static void keepName(const QJsonObject& raw, QJsonObject* item)
    {
        for (const QString& key : {QStringLiteral("name"), QStringLiteral("id")}) {
            const QJsonValue text = raw.value(key);
            if (text.isString() && !text.toString().trimmed().isEmpty()) {
                item->insert(key, text.toString().trimmed());
            } else if (text.isDouble()) {
                item->insert(key, QString::number(text.toDouble()));
            }
        }
    }

    bool readArray(const std::vector<Field>& itemFields, const QString& label, const QJsonValue& v, QJsonValue* out)
    {
        if (!v.isArray()) {
            return fail(AiCalcStatus::OutOfDomain, QStringLiteral("%1 must be a JSON array.").arg(label));
        }
        const QJsonArray in = v.toArray();
        QJsonArray items;
        for (int i = 0; i < in.size(); ++i) {
            if (!in.at(i).isObject()) {
                return fail(AiCalcStatus::OutOfDomain, QStringLiteral("%1[%2] must be a JSON object.").arg(label).arg(i));
            }
            const QJsonObject raw = in.at(i).toObject();
            QJsonObject item;
            if (!readObject(raw, itemFields, QStringLiteral("%1[%2].").arg(label).arg(i), {}, &item)) {
                return false;
            }
            keepName(raw, &item);
            items.append(item);
        }
        *out = items;
        return true;
    }

    bool store(const Field& f, const QString& path, const QString& key, const QJsonValue& value,
               QMap<QString, QString>* usedKey, QJsonObject* out)
    {
        if (!usedKey->contains(f.name)) {
            usedKey->insert(f.name, key);
            out->insert(f.name, value);
            return true;
        }
        const QJsonValue before = out->value(f.name);
        bool same = before == value;
        if (before.isDouble() && value.isDouble()) {
            const double a = before.toDouble();
            const double b = value.toDouble();
            same = std::fabs(a - b) <= f.tolerance * std::max(std::fabs(a), std::fabs(b));
        }
        if (same) {
            return true;
        }
        return fail(AiCalcStatus::ContradictoryInputs,
                    QStringLiteral("Contradictory inputs '%1%2' and '%1%3' for %4: %5 and %6%7.")
                        .arg(path, usedKey->value(f.name), key, f.name, describeValue(before), describeValue(value),
                             f.unit.isEmpty() || f.unit == QLatin1String("1") ? QString() : QStringLiteral(" ") + f.unit));
    }
};

QString normalizeUnitText(const QString& text)
{
    QString out;
    for (const QChar c : text.toLower()) {
        if (c.isSpace() || c == QLatin1Char('*') || c == QLatin1Char('^') || c == QChar(0x00B7) || c == QChar(0x22C5)) {
            continue;
        }
        if (c == QChar(0x00B2)) {
            out.append(QLatin1Char('2'));
        } else if (c == QChar(0x00B3)) {
            out.append(QLatin1Char('3'));
        } else {
            out.append(c);
        }
    }
    while (out.endsWith(QLatin1Char('.'))) {
        out.chop(1);
    }
    return out;
}

struct UnitSpelling { const char* fieldUnit; const char16_t* text; double factor; };

const UnitSpelling kUnitSpellings[] = {
    {"kW", u"kw", 1.0}, {"kW", u"квт", 1.0}, {"kW", u"w", 1e-3}, {"kW", u"вт", 1e-3},
    {"W", u"w", 1.0}, {"W", u"вт", 1.0}, {"W", u"kw", 1e3}, {"W", u"квт", 1e3},
    {"kVA", u"kva", 1.0}, {"kVA", u"ква", 1.0},
    {"V", u"v", 1.0}, {"V", u"в", 1.0}, {"V", u"kv", 1e3}, {"V", u"кв", 1e3},
    {"A", u"a", 1.0}, {"A", u"а", 1.0}, {"A", u"ka", 1e3}, {"A", u"ка", 1e3},
    {"m", u"m", 1.0}, {"m", u"м", 1.0}, {"m", u"mm", 1e-3}, {"m", u"мм", 1e-3}, {"m", u"cm", 1e-2}, {"m", u"см", 1e-2}, {"m", u"km", 1e3}, {"m", u"км", 1e3},
    {"mm", u"mm", 1.0}, {"mm", u"мм", 1.0}, {"mm", u"cm", 10.0}, {"mm", u"см", 10.0}, {"mm", u"m", 1e3}, {"mm", u"м", 1e3},
    {"mm2", u"mm2", 1.0}, {"mm2", u"мм2", 1.0}, {"mm2", u"мм.кв", 1.0}, {"mm2", u"кв.мм", 1.0}, {"mm2", u"sqmm", 1.0},
    {"m2", u"m2", 1.0}, {"m2", u"м2", 1.0}, {"m2", u"кв.м", 1.0},
    {"m3", u"m3", 1.0}, {"m3", u"м3", 1.0}, {"m3", u"куб.м", 1.0},
    {"C", u"c", 1.0}, {"C", u"с", 1.0}, {"C", u"°c", 1.0}, {"C", u"°с", 1.0}, {"C", u"degc", 1.0}, {"C", u"град", 1.0},
    {"K", u"k", 1.0}, {"K", u"к", 1.0}, {"K", u"c", 1.0}, {"K", u"с", 1.0}, {"K", u"°c", 1.0}, {"K", u"°с", 1.0}, {"K", u"град", 1.0},
    {"%", u"%", 1.0}, {"%", u"percent", 1.0},
    {"1", u"%", 1e-2}, {"1", u"шт", 1.0}, {"1", u"pcs", 1.0},
    {"1/h", u"1/h", 1.0}, {"1/h", u"1/ч", 1.0}, {"1/h", u"ч-1", 1.0}, {"1/h", u"/h", 1.0}, {"1/h", u"/ч", 1.0},
    {"1/K", u"1/k", 1.0}, {"1/K", u"1/к", 1.0},
    {"deg", u"deg", 1.0}, {"deg", u"°", 1.0}, {"deg", u"град", 1.0},
    {"kPa", u"kpa", 1.0}, {"kPa", u"кпа", 1.0}, {"kPa", u"pa", 1e-3}, {"kPa", u"па", 1e-3}, {"kPa", u"mpa", 1e3}, {"kPa", u"мпа", 1e3}, {"kPa", u"kn/m2", 1.0}, {"kPa", u"кн/м2", 1.0},
    {"MPa", u"mpa", 1.0}, {"MPa", u"мпа", 1.0}, {"MPa", u"gpa", 1e3}, {"MPa", u"гпа", 1e3}, {"MPa", u"n/mm2", 1.0}, {"MPa", u"н/мм2", 1.0},
    {"Pa/m", u"pa/m", 1.0}, {"Pa/m", u"па/м", 1.0}, {"Pa/m", u"kpa/m", 1e3}, {"Pa/m", u"кпа/м", 1e3},
    {"kN", u"kn", 1.0}, {"kN", u"кн", 1.0}, {"kN", u"n", 1e-3}, {"kN", u"н", 1e-3},
    {"kN/m", u"kn/m", 1.0}, {"kN/m", u"кн/м", 1.0}, {"kN/m", u"n/m", 1e-3}, {"kN/m", u"н/м", 1e-3},
    {"kN*m", u"knm", 1.0}, {"kN*m", u"кнм", 1.0}, {"kN*m", u"nm", 1e-3}, {"kN*m", u"нм", 1e-3},
    {"kN*m/rad", u"knm/rad", 1.0}, {"kN*m/rad", u"кнм/рад", 1.0}, {"kN/m", u"n/mm", 1.0}, {"kN/m", u"н/мм", 1.0}, {"kN/m", u"kn/mm", 1e3}, {"kN/m", u"кн/мм", 1e3},
    {"GPa", u"gpa", 1.0}, {"GPa", u"гпа", 1.0}, {"GPa", u"mpa", 1e-3}, {"GPa", u"мпа", 1e-3}, {"Pa", u"pa", 1.0}, {"Pa", u"па", 1.0}, {"Pa", u"kpa", 1e3}, {"Pa", u"кпа", 1e3},
    {"cm2", u"cm2", 1.0}, {"cm2", u"см2", 1.0}, {"cm2", u"mm2", 1e-2}, {"cm2", u"мм2", 1e-2}, {"cm3", u"cm3", 1.0}, {"cm3", u"см3", 1.0}, {"cm3", u"mm3", 1e-3}, {"cm3", u"мм3", 1e-3},
    {"cm4", u"cm4", 1.0}, {"cm4", u"см4", 1.0}, {"cm4", u"mm4", 1e-4}, {"cm4", u"мм4", 1e-4},
    {"mm", u"um", 1e-3}, {"mm", u"\u00B5m", 1e-3}, {"mm", u"\u03BCm", 1e-3}, {"mm", u"мкм", 1e-3}, {"um", u"um", 1.0}, {"um", u"\u00B5m", 1.0}, {"um", u"\u03BCm", 1.0}, {"um", u"мкм", 1.0}, {"um", u"mm", 1e3}, {"um", u"мм", 1e3},
    {"m/s", u"m/s", 1.0}, {"m/s", u"м/с", 1.0},
    {"l/s", u"l/s", 1.0}, {"l/s", u"л/с", 1.0}, {"l/s", u"m3/h", 1.0 / 3.6}, {"l/s", u"м3/ч", 1.0 / 3.6}, {"l/s", u"m3/s", 1e3}, {"l/s", u"м3/с", 1e3},
    {"m3/h", u"m3/h", 1.0}, {"m3/h", u"м3/ч", 1.0}, {"m3/h", u"l/s", 3.6}, {"m3/h", u"л/с", 3.6}, {"m3/h", u"m3/s", 3600.0}, {"m3/h", u"м3/с", 3600.0},
    {"m3/s", u"m3/s", 1.0}, {"m3/s", u"м3/с", 1.0}, {"m3/s", u"m3/h", 1.0 / 3600.0}, {"m3/s", u"м3/ч", 1.0 / 3600.0},
    {"mOhm", u"mohm", 1.0}, {"mOhm", u"мом", 1.0}, {"mOhm", u"ohm", 1e3}, {"mOhm", u"ом", 1e3},
    {"Ohm/km", u"ohm/km", 1.0}, {"Ohm/km", u"ом/км", 1.0}, {"Ohm/km", u"mohm/m", 1.0}, {"Ohm/km", u"мом/м", 1.0},
    {"m2K/W", u"m2k/w", 1.0}, {"m2K/W", u"м2к/вт", 1.0}, {"m2K/W", u"м2°с/вт", 1.0},
    {"W/m2K", u"w/m2k", 1.0}, {"W/m2K", u"вт/м2к", 1.0}, {"W/m2K", u"w/(m2k)", 1.0}, {"W/m2K", u"вт/(м2к)", 1.0}, {"W/m2K", u"вт/(м2°с)", 1.0}
};

} // namespace

namespace AiCalcInput
{

ParsedNumber parseNumberText(const QString& text)
{
    ParsedNumber result;
    QString t = text.trimmed();
    if (t.isEmpty()) {
        return result;
    }
    t.replace(QChar(0x2212), QLatin1Char('-'));
    for (const ushort space : {ushort(0x00A0), ushort(0x202F), ushort(0x2009)}) {
        t.replace(QChar(space), QLatin1Char(' '));
    }

    result.status = ParsedNumber::Unreadable;
    static const QRegularExpression kRx(
        QStringLiteral("^([+-]?)((?:[0-9]+(?:[ '.,][0-9]+)*)|(?:[.,][0-9]+))([.,]?)(?:[eE]([+-]?[0-9]+)(?![0-9\\p{L}]))?\\s*(.*)$"),
        QRegularExpression::UseUnicodePropertiesOption);
    const QRegularExpressionMatch m = kRx.match(t);
    if (!m.hasMatch()) {
        return result;
    }
    const QString body = m.captured(2);
    const QString suffix = m.captured(5).trimmed();
    // "2,5-3" or "1,2,3 4": what follows is not a unit but more digits.
    if (!suffix.isEmpty() && (suffix.at(0) == QLatin1Char('-') || suffix.at(0) == QLatin1Char('+') || suffix.at(0) == QLatin1Char(',')
                              || suffix.at(0) == QLatin1Char('.'))) {
        return result;
    }

    const int commas = static_cast<int>(body.count(QLatin1Char(',')));
    const int dots = static_cast<int>(body.count(QLatin1Char('.')));
    const bool spaced = body.contains(QLatin1Char(' ')) || body.contains(QLatin1Char('\''));
    QChar decimal;
    if (commas > 0 && dots > 0) {
        decimal = body.lastIndexOf(QLatin1Char(',')) > body.lastIndexOf(QLatin1Char('.')) ? QLatin1Char(',') : QLatin1Char('.');
        if (body.count(decimal) != 1) {
            return result;
        }
    } else if (commas == 1 || dots == 1) {
        decimal = commas == 1 ? QLatin1Char(',') : QLatin1Char('.');
    }

    QString whole = body;
    QString fraction;
    if (!decimal.isNull()) {
        const int at = static_cast<int>(body.lastIndexOf(decimal));
        whole = body.left(at);
        fraction = body.mid(at + 1);
        if (fraction.contains(QLatin1Char(' ')) || fraction.contains(QLatin1Char('\''))) {
            return result;
        }
    }
    static const QRegularExpression kSeparators(QStringLiteral("[ '.,]"));
    const QStringList parts = whole.split(kSeparators);
    for (int i = 0; i < parts.size() && parts.size() > 1; ++i) {
        const bool okSize = i == 0 ? (parts.at(i).size() >= 1 && parts.at(i).size() <= 3) : parts.at(i).size() == 3;
        if (!okSize) {
            return result;
        }
    }
    if (decimal == QLatin1Char(',') && dots == 0 && !spaced && fraction.size() == 3 && whole.size() <= 3
        && !whole.isEmpty() && whole != QLatin1String("0")) {
        result.status = ParsedNumber::Ambiguous;
        return result;
    }

    QString plain = m.captured(1) + (parts.join(QString()).isEmpty() ? QStringLiteral("0") : parts.join(QString()));
    if (!fraction.isEmpty()) {
        plain += QLatin1Char('.') + fraction;
    }
    if (!m.captured(4).isEmpty()) {
        plain += QLatin1Char('e') + m.captured(4);
    }
    bool ok = false;
    const double value = plain.toDouble(&ok);
    if (!ok || !std::isfinite(value)) {
        return result;
    }
    result.status = ParsedNumber::Ok;
    result.value = value;
    result.suffix = suffix;
    return result;
}

ParsedNumber parseNumber(const QJsonValue& value)
{
    ParsedNumber result;
    if (value.isNull() || value.isUndefined()) {
        return result;
    }
    if (value.isString()) {
        return parseNumberText(value.toString());
    }
    if (value.isDouble() && std::isfinite(value.toDouble())) {
        result.status = ParsedNumber::Ok;
        result.value = value.toDouble();
        return result;
    }
    result.status = ParsedNumber::Unreadable;
    return result;
}

bool convertUnitSuffix(double value, const QString& suffix, const QString& fieldUnit, double* out)
{
    if (suffix.trimmed().isEmpty()) {
        *out = value;
        return true;
    }
    // Case decides between milli and mega in "мВт"/"МВт", which the table below cannot tell apart.
    const QString exact = suffix.trimmed();
    if (fieldUnit == QLatin1String("kW") && (exact == QLatin1String("MW") || exact == QStringLiteral("МВт"))) {
        *out = value * 1e3;
        return true;
    }
    const QString text = normalizeUnitText(suffix);
    for (const UnitSpelling& u : kUnitSpellings) {
        if (fieldUnit == QLatin1String(u.fieldUnit) && text == QString::fromUtf16(u.text)) {
            *out = value * u.factor;
            return true;
        }
    }
    return false;
}

QString conductorMaterialId(const QString& text)
{
    const QString t = text.trimmed().toLower();
    if (t == QLatin1String("cu") || t == QLatin1String("copper") || t == QStringLiteral("медь") || t == QStringLiteral("медный") || t == QStringLiteral("медная")) {
        return QStringLiteral("cu");
    }
    if (t == QLatin1String("al") || t == QLatin1String("aluminum") || t == QLatin1String("aluminium") || t == QStringLiteral("алюминий")
        || t == QStringLiteral("алюминиевый") || t == QStringLiteral("алюминиевая")) {
        return QStringLiteral("al");
    }
    return QString();
}

double roundKeepingSignificance(double value, int decimals)
{
    if (value == 0.0 || !std::isfinite(value)) {
        return value;
    }
    const int needed = 2 - static_cast<int>(std::floor(std::log10(std::fabs(value))));
    const double p = std::pow(10.0, std::max(decimals, std::min(needed, 300)));
    const double scaled = value * p;
    return std::isfinite(scaled) ? std::round(scaled) / p : value;
}

NormalizedInputs normalizeProcedureInputs(const QString& procedureId, const QString& elementType, const QJsonObject& inputs,
                                          const QMap<QString, QString>& inputSources)
{
    Reader reader;
    QJsonObject out;
    if (reader.readObject(inputs, fieldsFor(procedureId, elementType), QString(), inputSources, &out)) {
        reader.result.inputs = out;
    }
    return reader.result;
}

} // namespace AiCalcInput
