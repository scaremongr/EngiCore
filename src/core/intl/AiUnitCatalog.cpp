#include "AiUnitCatalog.h"

#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <cmath>

namespace {

struct UnitDef
{
    const char *canonicalId;
    AiUnitDimension dim;
    double toBase;
    double offset; // SI Kelvin = value * toBase + offset for absolute temperature
    bool isAbsTemp;
};

const UnitDef *findDefByCanonical(const QString &id)
{
    static const UnitDef kDefs[] = {
        // Length (base: m)
        {"mm", AiUnitDimension::Length, 1e-3, 0.0, false},
        {"cm", AiUnitDimension::Length, 1e-2, 0.0, false},
        {"dm", AiUnitDimension::Length, 0.1, 0.0, false},
        {"m", AiUnitDimension::Length, 1.0, 0.0, false},
        {"km", AiUnitDimension::Length, 1e3, 0.0, false},
        {"in", AiUnitDimension::Length, 0.0254, 0.0, false},
        {"ft", AiUnitDimension::Length, 0.3048, 0.0, false},
        {"yd", AiUnitDimension::Length, 0.9144, 0.0, false},
        {"mi", AiUnitDimension::Length, 1609.344, 0.0, false},

        // Area (base: m2)
        {"mm2", AiUnitDimension::Area, 1e-6, 0.0, false},
        {"cm2", AiUnitDimension::Area, 1e-4, 0.0, false},
        {"m2", AiUnitDimension::Area, 1.0, 0.0, false},
        {"sotka", AiUnitDimension::Area, 100.0, 0.0, false},
        {"ha", AiUnitDimension::Area, 1e4, 0.0, false},
        {"km2", AiUnitDimension::Area, 1e6, 0.0, false},
        {"sq_in", AiUnitDimension::Area, 0.00064516, 0.0, false},
        {"sq_ft", AiUnitDimension::Area, 0.09290304, 0.0, false},
        {"sq_yd", AiUnitDimension::Area, 0.83612736, 0.0, false},
        {"acre", AiUnitDimension::Area, 4046.8564224, 0.0, false},

        // Volume (base: m3)
        {"mm3", AiUnitDimension::Volume, 1e-9, 0.0, false},
        {"cm3", AiUnitDimension::Volume, 1e-6, 0.0, false},
        {"dm3", AiUnitDimension::Volume, 1e-3, 0.0, false},
        {"l", AiUnitDimension::Volume, 1e-3, 0.0, false},
        {"m3", AiUnitDimension::Volume, 1.0, 0.0, false},
        {"cu_in", AiUnitDimension::Volume, 1.6387064e-5, 0.0, false},
        {"cu_ft", AiUnitDimension::Volume, 0.028316846592, 0.0, false},
        {"gal_us", AiUnitDimension::Volume, 0.003785411784, 0.0, false},
        {"gal_uk", AiUnitDimension::Volume, 0.00454609, 0.0, false},

        // Mass (base: kg)
        {"mg", AiUnitDimension::Mass, 1e-6, 0.0, false},
        {"g", AiUnitDimension::Mass, 1e-3, 0.0, false},
        {"kg", AiUnitDimension::Mass, 1.0, 0.0, false},
        {"centner", AiUnitDimension::Mass, 100.0, 0.0, false},
        {"ton_metric", AiUnitDimension::Mass, 1000.0, 0.0, false},
        {"ton_short", AiUnitDimension::Mass, 907.18474, 0.0, false},
        {"ton_long", AiUnitDimension::Mass, 1016.0469088, 0.0, false},
        {"lb", AiUnitDimension::Mass, 0.45359237, 0.0, false},
        {"oz_avdp", AiUnitDimension::Mass, 0.028349523125, 0.0, false},
        {"oz_troy", AiUnitDimension::Mass, 0.0311034768, 0.0, false},

        // Power (base: W)
        {"mW", AiUnitDimension::Power, 1e-3, 0.0, false},
        {"W", AiUnitDimension::Power, 1.0, 0.0, false},
        {"kW", AiUnitDimension::Power, 1e3, 0.0, false},
        {"MW", AiUnitDimension::Power, 1e6, 0.0, false},
        {"kcal_h", AiUnitDimension::Power, 1.163, 0.0, false},
        {"gcal_h", AiUnitDimension::Power, 1163000.0, 0.0, false},
        {"hp_metric", AiUnitDimension::Power, 735.49875, 0.0, false},
        {"hp_mech", AiUnitDimension::Power, 745.6998715822702, 0.0, false},
        {"hp_elec", AiUnitDimension::Power, 746.0, 0.0, false},
        {"ton_refrig", AiUnitDimension::Power, 3516.8528420667, 0.0, false},
        {"btu_h", AiUnitDimension::Power, 0.2930710701722222, 0.0, false},

        // Volumetric flow (base: m3/s)
        {"m3_s", AiUnitDimension::FlowVolumetric, 1.0, 0.0, false},
        {"m3_h", AiUnitDimension::FlowVolumetric, 1.0 / 3600.0, 0.0, false},
        {"m3_d", AiUnitDimension::FlowVolumetric, 1.0 / 86400.0, 0.0, false},
        {"l_s", AiUnitDimension::FlowVolumetric, 1e-3, 0.0, false},
        {"l_min", AiUnitDimension::FlowVolumetric, 1e-3 / 60.0, 0.0, false},
        {"l_h", AiUnitDimension::FlowVolumetric, 1e-3 / 3600.0, 0.0, false},
        {"cfm", AiUnitDimension::FlowVolumetric, 0.028316846592 / 60.0, 0.0, false},
        {"gpm_us", AiUnitDimension::FlowVolumetric, 0.003785411784 / 60.0, 0.0, false},
        {"gpm_uk", AiUnitDimension::FlowVolumetric, 0.00454609 / 60.0, 0.0, false},

        // Mass flow (base: kg/s)
        {"kg_s", AiUnitDimension::FlowMass, 1.0, 0.0, false},
        {"kg_h", AiUnitDimension::FlowMass, 1.0 / 3600.0, 0.0, false},
        {"t_h", AiUnitDimension::FlowMass, 1000.0 / 3600.0, 0.0, false},
        {"lb_h", AiUnitDimension::FlowMass, 0.45359237 / 3600.0, 0.0, false},

        // Absolute temperature (base: K)
        {"K", AiUnitDimension::TemperatureAbs, 1.0, 0.0, true},
        {"degC", AiUnitDimension::TemperatureAbs, 1.0, 273.15, true},
        {"degF", AiUnitDimension::TemperatureAbs, 5.0 / 9.0, 255.3722222222222, true}, // (F - 32)*5/9 + 273.15 = F*5/9 + 255.3722222...
        {"degR", AiUnitDimension::TemperatureAbs, 5.0 / 9.0, 0.0, true},

        // Relative temperature difference (base: delta_K)
        {"delta_K", AiUnitDimension::TemperatureDelta, 1.0, 0.0, false},
        {"delta_C", AiUnitDimension::TemperatureDelta, 1.0, 0.0, false},
        {"delta_F", AiUnitDimension::TemperatureDelta, 5.0 / 9.0, 0.0, false},
        {"delta_R", AiUnitDimension::TemperatureDelta, 5.0 / 9.0, 0.0, false},

        // Pressure (base: Pa)
        {"mPa", AiUnitDimension::Pressure, 1e-3, 0.0, false},
        {"Pa", AiUnitDimension::Pressure, 1.0, 0.0, false},
        {"kPa", AiUnitDimension::Pressure, 1e3, 0.0, false},
        {"MPa", AiUnitDimension::Pressure, 1e6, 0.0, false},
        {"GPa", AiUnitDimension::Pressure, 1e9, 0.0, false},
        {"mbar", AiUnitDimension::Pressure, 1e2, 0.0, false},
        {"bar", AiUnitDimension::Pressure, 1e5, 0.0, false},
        {"atm", AiUnitDimension::Pressure, 101325.0, 0.0, false},
        {"at", AiUnitDimension::Pressure, 98066.5, 0.0, false},
        {"kgf_cm2", AiUnitDimension::Pressure, 98066.5, 0.0, false},
        {"kgf_m2", AiUnitDimension::Pressure, 9.80665, 0.0, false},
        {"mmH2O", AiUnitDimension::Pressure, 9.80665, 0.0, false},
        {"mH2O", AiUnitDimension::Pressure, 9806.65, 0.0, false},
        {"mmHg", AiUnitDimension::Pressure, 133.322368, 0.0, false},
        {"psi", AiUnitDimension::Pressure, 6894.757293168361, 0.0, false},

        // Force (base: N)
        {"mN", AiUnitDimension::Force, 1e-3, 0.0, false},
        {"N", AiUnitDimension::Force, 1.0, 0.0, false},
        {"kN", AiUnitDimension::Force, 1e3, 0.0, false},
        {"MN", AiUnitDimension::Force, 1e6, 0.0, false},
        {"kgf", AiUnitDimension::Force, 9.80665, 0.0, false},
        {"tf", AiUnitDimension::Force, 9806.65, 0.0, false},
        {"lbf", AiUnitDimension::Force, 4.4482216152605, 0.0, false},

        // Velocity (base: m/s)
        {"m_s", AiUnitDimension::Velocity, 1.0, 0.0, false},
        {"km_h", AiUnitDimension::Velocity, 1.0 / 3.6, 0.0, false},
        {"mm_s", AiUnitDimension::Velocity, 1e-3, 0.0, false},
        {"ft_s", AiUnitDimension::Velocity, 0.3048, 0.0, false},
        {"fpm", AiUnitDimension::Velocity, 0.3048 / 60.0, 0.0, false},

        // Energy (base: J)
        {"mJ", AiUnitDimension::Energy, 1e-3, 0.0, false},
        {"J", AiUnitDimension::Energy, 1.0, 0.0, false},
        {"kJ", AiUnitDimension::Energy, 1e3, 0.0, false},
        {"MJ", AiUnitDimension::Energy, 1e6, 0.0, false},
        {"mWh", AiUnitDimension::Energy, 3.6, 0.0, false},
        {"Wh", AiUnitDimension::Energy, 3600.0, 0.0, false},
        {"kWh", AiUnitDimension::Energy, 3.6e6, 0.0, false},
        {"MWh", AiUnitDimension::Energy, 3.6e9, 0.0, false},
        {"kcal", AiUnitDimension::Energy, 4186.8, 0.0, false},
        {"Gcal", AiUnitDimension::Energy, 4.1868e9, 0.0, false},
        {"btu", AiUnitDimension::Energy, 1055.05585262, 0.0, false},

        // Compound: PowerDensity (base: W/m2)
        {"W_m2", AiUnitDimension::PowerDensity, 1.0, 0.0, false},
        {"kW_m2", AiUnitDimension::PowerDensity, 1e3, 0.0, false},
        {"btu_h_ft2", AiUnitDimension::PowerDensity, 3.154590745063049, 0.0, false},

        // Compound: ThermalConductivity (base: W/(m*K))
        {"W_mK", AiUnitDimension::ThermalConductivity, 1.0, 0.0, false},
        {"btu_h_ft_F", AiUnitDimension::ThermalConductivity, 1.73073466637139, 0.0, false}
    };

    for (const auto &d : kDefs) {
        if (id == QLatin1String(d.canonicalId)) return &d;
    }
    return nullptr;
}

QString normalizeKey(QString s, bool keepCase = false)
{
    s = s.trimmed();
    if (!keepCase) s = s.toLower();
    s.replace(QStringLiteral("²"), QStringLiteral("2"));
    s.replace(QStringLiteral("³"), QStringLiteral("3"));
    s.replace(QStringLiteral("·"), QStringLiteral("*"));
    s.replace(QStringLiteral("°"), QString());
    s.replace(QStringLiteral("δ"), QStringLiteral("delta_"));
    s.replace(QStringLiteral("Δ"), QStringLiteral("delta_"));
    s.remove(QChar(' '));
    s.remove(QChar('.'));
    return s;
}

struct PrefixPair
{
    const char *milli;
    const char *mega;
};

// Units whose spelling differs only by the case of the prefix, m = 1e-3 and M = 1e6 (SI Brochure, table 7).
const PrefixPair *prefixPairFor(const QString &lowerKey)
{
    static const PrefixPair kPairs[] = {{"mW", "MW"}, {"mPa", "MPa"}, {"mN", "MN"}, {"mJ", "MJ"}, {"mWh", "MWh"}, {"mg", "ton_metric"}};
    static const QHash<QString, int> kKeys = {
        {QStringLiteral("mw"), 0}, {QStringLiteral("мвт"), 0}, {QStringLiteral("mpa"), 1}, {QStringLiteral("мпа"), 1},
        {QStringLiteral("mn"), 2}, {QStringLiteral("мн"), 2}, {QStringLiteral("mj"), 3}, {QStringLiteral("мдж"), 3},
        {QStringLiteral("mwh"), 4}, {QStringLiteral("мвт*ч"), 4}, {QStringLiteral("мвтч"), 4}, {QStringLiteral("mg"), 5}, {QStringLiteral("мг"), 5}};
    const auto it = kKeys.constFind(lowerKey);
    return it == kKeys.constEnd() ? nullptr : &kPairs[it.value()];
}

// Canonical id decided by the letter case: "mW" and "MW" are read as written. An all-lower-case "mw" or "mpa" is a careless
// spelling: mega by engineering habit, a question in the strict profile. "mg" is always the milligram.
QString resolvePrefixCase(const QString &rawUnit, AiUnitProfile profile, QStringList *candidates)
{
    const QString lower = normalizeKey(rawUnit);
    const PrefixPair *pair = prefixPairFor(lower);
    if (!pair) return {};
    const QString exact = normalizeKey(rawUnit, true);
    const QString milli = QString::fromLatin1(pair->milli);
    const QString mega = QString::fromLatin1(pair->mega);
    if (exact.at(0).isUpper()) return exact == exact.toUpper() && milli == QLatin1String("mg") ? milli : mega;
    if (exact != lower || milli == QLatin1String("mg")) return milli;
    if (profile == AiUnitProfile::StrictUnambiguous) *candidates = {milli, mega};
    return mega;
}

QString resolveAliasCanonical(const QString &key)
{
    static const QHash<QString, QString> kAliases = {
        // Length
        {QStringLiteral("мм"), QStringLiteral("mm")},
        {QStringLiteral("mm"), QStringLiteral("mm")},
        {QStringLiteral("millimeter"), QStringLiteral("mm")},
        {QStringLiteral("millimeters"), QStringLiteral("mm")},
        {QStringLiteral("см"), QStringLiteral("cm")},
        {QStringLiteral("cm"), QStringLiteral("cm")},
        {QStringLiteral("centimeter"), QStringLiteral("cm")},
        {QStringLiteral("centimeters"), QStringLiteral("cm")},
        {QStringLiteral("дм"), QStringLiteral("dm")},
        {QStringLiteral("dm"), QStringLiteral("dm")},
        {QStringLiteral("м"), QStringLiteral("m")},
        {QStringLiteral("m"), QStringLiteral("m")},
        {QStringLiteral("meter"), QStringLiteral("m")},
        {QStringLiteral("meters"), QStringLiteral("m")},
        {QStringLiteral("metre"), QStringLiteral("m")},
        {QStringLiteral("км"), QStringLiteral("km")},
        {QStringLiteral("km"), QStringLiteral("km")},
        {QStringLiteral("дюйм"), QStringLiteral("in")},
        {QStringLiteral("in"), QStringLiteral("in")},
        {QStringLiteral("inch"), QStringLiteral("in")},
        {QStringLiteral("inches"), QStringLiteral("in")},
        {QStringLiteral("фут"), QStringLiteral("ft")},
        {QStringLiteral("ft"), QStringLiteral("ft")},
        {QStringLiteral("foot"), QStringLiteral("ft")},
        {QStringLiteral("feet"), QStringLiteral("ft")},
        {QStringLiteral("ярд"), QStringLiteral("yd")},
        {QStringLiteral("yd"), QStringLiteral("yd")},
        {QStringLiteral("yard"), QStringLiteral("yd")},
        {QStringLiteral("yards"), QStringLiteral("yd")},
        {QStringLiteral("миля"), QStringLiteral("mi")},
        {QStringLiteral("mi"), QStringLiteral("mi")},
        {QStringLiteral("mile"), QStringLiteral("mi")},
        {QStringLiteral("miles"), QStringLiteral("mi")},

        // Area
        {QStringLiteral("мм2"), QStringLiteral("mm2")},
        {QStringLiteral("mm2"), QStringLiteral("mm2")},
        {QStringLiteral("см2"), QStringLiteral("cm2")},
        {QStringLiteral("cm2"), QStringLiteral("cm2")},
        {QStringLiteral("м2"), QStringLiteral("m2")},
        {QStringLiteral("m2"), QStringLiteral("m2")},
        {QStringLiteral("квм"), QStringLiteral("m2")},
        {QStringLiteral("sqm"), QStringLiteral("m2")},
        {QStringLiteral("сотка"), QStringLiteral("sotka")},
        {QStringLiteral("sotka"), QStringLiteral("sotka")},
        {QStringLiteral("га"), QStringLiteral("ha")},
        {QStringLiteral("ha"), QStringLiteral("ha")},
        {QStringLiteral("км2"), QStringLiteral("km2")},
        {QStringLiteral("km2"), QStringLiteral("km2")},
        {QStringLiteral("sq_in"), QStringLiteral("sq_in")},
        {QStringLiteral("in2"), QStringLiteral("sq_in")},
        {QStringLiteral("sqin"), QStringLiteral("sq_in")},
        {QStringLiteral("sq_ft"), QStringLiteral("sq_ft")},
        {QStringLiteral("ft2"), QStringLiteral("sq_ft")},
        {QStringLiteral("sqft"), QStringLiteral("sq_ft")},
        {QStringLiteral("sq_yd"), QStringLiteral("sq_yd")},
        {QStringLiteral("yd2"), QStringLiteral("sq_yd")},
        {QStringLiteral("acre"), QStringLiteral("acre")},
        {QStringLiteral("acres"), QStringLiteral("acre")},

        // Volume
        {QStringLiteral("мм3"), QStringLiteral("mm3")},
        {QStringLiteral("mm3"), QStringLiteral("mm3")},
        {QStringLiteral("см3"), QStringLiteral("cm3")},
        {QStringLiteral("cm3"), QStringLiteral("cm3")},
        {QStringLiteral("мл"), QStringLiteral("cm3")},
        {QStringLiteral("ml"), QStringLiteral("cm3")},
        {QStringLiteral("дм3"), QStringLiteral("dm3")},
        {QStringLiteral("dm3"), QStringLiteral("dm3")},
        {QStringLiteral("л"), QStringLiteral("l")},
        {QStringLiteral("l"), QStringLiteral("l")},
        {QStringLiteral("liter"), QStringLiteral("l")},
        {QStringLiteral("litre"), QStringLiteral("l")},
        {QStringLiteral("м3"), QStringLiteral("m3")},
        {QStringLiteral("m3"), QStringLiteral("m3")},
        {QStringLiteral("cu_in"), QStringLiteral("cu_in")},
        {QStringLiteral("in3"), QStringLiteral("cu_in")},
        {QStringLiteral("cu_ft"), QStringLiteral("cu_ft")},
        {QStringLiteral("ft3"), QStringLiteral("cu_ft")},
        {QStringLiteral("gal_us"), QStringLiteral("gal_us")},
        {QStringLiteral("galus"), QStringLiteral("gal_us")},
        {QStringLiteral("us_gal"), QStringLiteral("gal_us")},
        {QStringLiteral("gal_uk"), QStringLiteral("gal_uk")},
        {QStringLiteral("galuk"), QStringLiteral("gal_uk")},
        {QStringLiteral("uk_gal"), QStringLiteral("gal_uk")},
        {QStringLiteral("imp_gal"), QStringLiteral("gal_uk")},

        // Mass
        {QStringLiteral("мг"), QStringLiteral("mg")},
        {QStringLiteral("mg"), QStringLiteral("mg")},
        {QStringLiteral("г"), QStringLiteral("g")},
        {QStringLiteral("g"), QStringLiteral("g")},
        {QStringLiteral("кг"), QStringLiteral("kg")},
        {QStringLiteral("kg"), QStringLiteral("kg")},
        {QStringLiteral("ц"), QStringLiteral("centner")},
        {QStringLiteral("centner"), QStringLiteral("centner")},
        {QStringLiteral("т"), QStringLiteral("ton_metric")},
        {QStringLiteral("t"), QStringLiteral("ton_metric")},
        {QStringLiteral("tonne"), QStringLiteral("ton_metric")},
        {QStringLiteral("ton_metric"), QStringLiteral("ton_metric")},
        {QStringLiteral("metric_ton"), QStringLiteral("ton_metric")},
        {QStringLiteral("ton_short"), QStringLiteral("ton_short")},
        {QStringLiteral("short_ton"), QStringLiteral("ton_short")},
        {QStringLiteral("ton_us"), QStringLiteral("ton_short")},
        {QStringLiteral("ton_long"), QStringLiteral("ton_long")},
        {QStringLiteral("long_ton"), QStringLiteral("ton_long")},
        {QStringLiteral("ton_uk"), QStringLiteral("ton_long")},
        {QStringLiteral("фунт"), QStringLiteral("lb")},
        {QStringLiteral("lb"), QStringLiteral("lb")},
        {QStringLiteral("lbs"), QStringLiteral("lb")},
        {QStringLiteral("oz_avdp"), QStringLiteral("oz_avdp")},
        {QStringLiteral("oz_troy"), QStringLiteral("oz_troy")},

        // Power
        {QStringLiteral("вт"), QStringLiteral("W")},
        {QStringLiteral("w"), QStringLiteral("W")},
        {QStringLiteral("watt"), QStringLiteral("W")},
        {QStringLiteral("квт"), QStringLiteral("kW")},
        {QStringLiteral("kw"), QStringLiteral("kW")},
        {QStringLiteral("мвт"), QStringLiteral("MW")},
        {QStringLiteral("mw"), QStringLiteral("MW")},
        {QStringLiteral("ккал/ч"), QStringLiteral("kcal_h")},
        {QStringLiteral("kcal/h"), QStringLiteral("kcal_h")},
        {QStringLiteral("kcal_h"), QStringLiteral("kcal_h")},
        {QStringLiteral("гкал/ч"), QStringLiteral("gcal_h")},
        {QStringLiteral("gcal/h"), QStringLiteral("gcal_h")},
        {QStringLiteral("gcal_h"), QStringLiteral("gcal_h")},
        {QStringLiteral("лс"), QStringLiteral("hp_metric")},
        {QStringLiteral("ps"), QStringLiteral("hp_metric")},
        {QStringLiteral("cv"), QStringLiteral("hp_metric")},
        {QStringLiteral("hp_metric"), QStringLiteral("hp_metric")},
        {QStringLiteral("hp_mech"), QStringLiteral("hp_mech")},
        {QStringLiteral("bhp"), QStringLiteral("hp_mech")},
        {QStringLiteral("hp_elec"), QStringLiteral("hp_elec")},
        {QStringLiteral("ton_refrig"), QStringLiteral("ton_refrig")},
        {QStringLiteral("tr"), QStringLiteral("ton_refrig")},
        {QStringLiteral("rt"), QStringLiteral("ton_refrig")},
        {QStringLiteral("btu/h"), QStringLiteral("btu_h")},
        {QStringLiteral("btu_h"), QStringLiteral("btu_h")},

        // Volumetric flow
        {QStringLiteral("м3/с"), QStringLiteral("m3_s")},
        {QStringLiteral("m3/s"), QStringLiteral("m3_s")},
        {QStringLiteral("m3_s"), QStringLiteral("m3_s")},
        {QStringLiteral("м3/ч"), QStringLiteral("m3_h")},
        {QStringLiteral("m3/h"), QStringLiteral("m3_h")},
        {QStringLiteral("m3_h"), QStringLiteral("m3_h")},
        {QStringLiteral("м3/сут"), QStringLiteral("m3_d")},
        {QStringLiteral("m3/d"), QStringLiteral("m3_d")},
        {QStringLiteral("m3/day"), QStringLiteral("m3_d")},
        {QStringLiteral("m3_d"), QStringLiteral("m3_d")},
        {QStringLiteral("л/с"), QStringLiteral("l_s")},
        {QStringLiteral("l/s"), QStringLiteral("l_s")},
        {QStringLiteral("l_s"), QStringLiteral("l_s")},
        {QStringLiteral("л/мин"), QStringLiteral("l_min")},
        {QStringLiteral("l/min"), QStringLiteral("l_min")},
        {QStringLiteral("l_min"), QStringLiteral("l_min")},
        {QStringLiteral("л/ч"), QStringLiteral("l_h")},
        {QStringLiteral("l/h"), QStringLiteral("l_h")},
        {QStringLiteral("l_h"), QStringLiteral("l_h")},
        {QStringLiteral("cfm"), QStringLiteral("cfm")},
        {QStringLiteral("ft3/min"), QStringLiteral("cfm")},
        {QStringLiteral("gpm_us"), QStringLiteral("gpm_us")},
        {QStringLiteral("gpm_uk"), QStringLiteral("gpm_uk")},

        // Mass flow
        {QStringLiteral("kg/s"), QStringLiteral("kg_s")},
        {QStringLiteral("кг/с"), QStringLiteral("kg_s")},
        {QStringLiteral("kg_s"), QStringLiteral("kg_s")},
        {QStringLiteral("kg/h"), QStringLiteral("kg_h")},
        {QStringLiteral("кг/ч"), QStringLiteral("kg_h")},
        {QStringLiteral("kg_h"), QStringLiteral("kg_h")},
        {QStringLiteral("t/h"), QStringLiteral("t_h")},
        {QStringLiteral("т/ч"), QStringLiteral("t_h")},
        {QStringLiteral("t_h"), QStringLiteral("t_h")},
        {QStringLiteral("lb/h"), QStringLiteral("lb_h")},
        {QStringLiteral("lb_h"), QStringLiteral("lb_h")},

        // Absolute temperature
        {QStringLiteral("k"), QStringLiteral("K")},
        {QStringLiteral("к"), QStringLiteral("K")},
        {QStringLiteral("kelvin"), QStringLiteral("K")},
        {QStringLiteral("c"), QStringLiteral("degC")},
        {QStringLiteral("с"), QStringLiteral("degC")},
        {QStringLiteral("degc"), QStringLiteral("degC")},
        {QStringLiteral("celsius"), QStringLiteral("degC")},
        {QStringLiteral("f"), QStringLiteral("degF")},
        {QStringLiteral("degf"), QStringLiteral("degF")},
        {QStringLiteral("fahrenheit"), QStringLiteral("degF")},
        {QStringLiteral("r"), QStringLiteral("degR")},
        {QStringLiteral("degr"), QStringLiteral("degR")},
        {QStringLiteral("rankine"), QStringLiteral("degR")},

        // Relative temperature delta
        {QStringLiteral("delta_k"), QStringLiteral("delta_K")},
        {QStringLiteral("dk"), QStringLiteral("delta_K")},
        {QStringLiteral("delta_c"), QStringLiteral("delta_C")},
        {QStringLiteral("dc"), QStringLiteral("delta_C")},
        {QStringLiteral("deltac"), QStringLiteral("delta_C")},
        {QStringLiteral("delta_f"), QStringLiteral("delta_F")},
        {QStringLiteral("df"), QStringLiteral("delta_F")},
        {QStringLiteral("deltaf"), QStringLiteral("delta_F")},
        {QStringLiteral("delta_r"), QStringLiteral("delta_R")},
        {QStringLiteral("dr"), QStringLiteral("delta_R")},

        // Pressure
        {QStringLiteral("па"), QStringLiteral("Pa")},
        {QStringLiteral("pa"), QStringLiteral("Pa")},
        {QStringLiteral("кпа"), QStringLiteral("kPa")},
        {QStringLiteral("kpa"), QStringLiteral("kPa")},
        {QStringLiteral("мпа"), QStringLiteral("MPa")},
        {QStringLiteral("mpa"), QStringLiteral("MPa")},
        {QStringLiteral("гпа"), QStringLiteral("GPa")},
        {QStringLiteral("gpa"), QStringLiteral("GPa")},
        {QStringLiteral("мбар"), QStringLiteral("mbar")},
        {QStringLiteral("mbar"), QStringLiteral("mbar")},
        {QStringLiteral("бар"), QStringLiteral("bar")},
        {QStringLiteral("bar"), QStringLiteral("bar")},
        {QStringLiteral("атм"), QStringLiteral("atm")},
        {QStringLiteral("atm"), QStringLiteral("atm")},
        {QStringLiteral("ат"), QStringLiteral("at")},
        {QStringLiteral("at"), QStringLiteral("at")},
        {QStringLiteral("кгс/см2"), QStringLiteral("kgf_cm2")},
        {QStringLiteral("kgf/cm2"), QStringLiteral("kgf_cm2")},
        {QStringLiteral("kgf_cm2"), QStringLiteral("kgf_cm2")},
        {QStringLiteral("кгс/м2"), QStringLiteral("kgf_m2")},
        {QStringLiteral("kgf/m2"), QStringLiteral("kgf_m2")},
        {QStringLiteral("kgf_m2"), QStringLiteral("kgf_m2")},
        {QStringLiteral("ммводст"), QStringLiteral("mmH2O")},
        {QStringLiteral("ммвст"), QStringLiteral("mmH2O")},
        {QStringLiteral("mmh2o"), QStringLiteral("mmH2O")},
        {QStringLiteral("мводст"), QStringLiteral("mH2O")},
        {QStringLiteral("мвст"), QStringLiteral("mH2O")},
        {QStringLiteral("mh2o"), QStringLiteral("mH2O")},
        {QStringLiteral("ммртст"), QStringLiteral("mmHg")},
        {QStringLiteral("mmhg"), QStringLiteral("mmHg")},
        {QStringLiteral("torr"), QStringLiteral("mmHg")},
        {QStringLiteral("psi"), QStringLiteral("psi")},

        // Force
        {QStringLiteral("н"), QStringLiteral("N")},
        {QStringLiteral("n"), QStringLiteral("N")},
        {QStringLiteral("кн"), QStringLiteral("kN")},
        {QStringLiteral("kn"), QStringLiteral("kN")},
        {QStringLiteral("мн"), QStringLiteral("MN")},
        {QStringLiteral("mn"), QStringLiteral("MN")},
        {QStringLiteral("кгс"), QStringLiteral("kgf")},
        {QStringLiteral("kgf"), QStringLiteral("kgf")},
        {QStringLiteral("тс"), QStringLiteral("tf")},
        {QStringLiteral("tf"), QStringLiteral("tf")},
        {QStringLiteral("lbf"), QStringLiteral("lbf")},

        // Velocity
        {QStringLiteral("м/с"), QStringLiteral("m_s")},
        {QStringLiteral("m/s"), QStringLiteral("m_s")},
        {QStringLiteral("m_s"), QStringLiteral("m_s")},
        {QStringLiteral("км/ч"), QStringLiteral("km_h")},
        {QStringLiteral("km/h"), QStringLiteral("km_h")},
        {QStringLiteral("km_h"), QStringLiteral("km_h")},
        {QStringLiteral("мм/с"), QStringLiteral("mm_s")},
        {QStringLiteral("mm/s"), QStringLiteral("mm_s")},
        {QStringLiteral("mm_s"), QStringLiteral("mm_s")},
        {QStringLiteral("ft/s"), QStringLiteral("ft_s")},
        {QStringLiteral("ft_s"), QStringLiteral("ft_s")},
        {QStringLiteral("fpm"), QStringLiteral("fpm")},
        {QStringLiteral("ft/min"), QStringLiteral("fpm")},

        // Energy
        {QStringLiteral("дж"), QStringLiteral("J")},
        {QStringLiteral("j"), QStringLiteral("J")},
        {QStringLiteral("кдж"), QStringLiteral("kJ")},
        {QStringLiteral("kj"), QStringLiteral("kJ")},
        {QStringLiteral("мдж"), QStringLiteral("MJ")},
        {QStringLiteral("mj"), QStringLiteral("MJ")},
        {QStringLiteral("вт*ч"), QStringLiteral("Wh")},
        {QStringLiteral("wh"), QStringLiteral("Wh")},
        {QStringLiteral("квт*ч"), QStringLiteral("kWh")},
        {QStringLiteral("квтч"), QStringLiteral("kWh")},
        {QStringLiteral("kwh"), QStringLiteral("kWh")},
        {QStringLiteral("мвт*ч"), QStringLiteral("MWh")},
        {QStringLiteral("мвтч"), QStringLiteral("MWh")},
        {QStringLiteral("mwh"), QStringLiteral("MWh")},
        {QStringLiteral("ккал"), QStringLiteral("kcal")},
        {QStringLiteral("kcal"), QStringLiteral("kcal")},
        {QStringLiteral("гкал"), QStringLiteral("Gcal")},
        {QStringLiteral("gcal"), QStringLiteral("Gcal")},
        {QStringLiteral("btu"), QStringLiteral("btu")},

        // Compound
        {QStringLiteral("вт/м2"), QStringLiteral("W_m2")},
        {QStringLiteral("w/m2"), QStringLiteral("W_m2")},
        {QStringLiteral("w_m2"), QStringLiteral("W_m2")},
        {QStringLiteral("квт/м2"), QStringLiteral("kW_m2")},
        {QStringLiteral("kw/m2"), QStringLiteral("kW_m2")},
        {QStringLiteral("kw_m2"), QStringLiteral("kW_m2")},
        {QStringLiteral("btu/(h*ft2)"), QStringLiteral("btu_h_ft2")},
        {QStringLiteral("btu/h*ft2"), QStringLiteral("btu_h_ft2")},
        {QStringLiteral("btu_h_ft2"), QStringLiteral("btu_h_ft2")},
        {QStringLiteral("вт/(м*к)"), QStringLiteral("W_mK")},
        {QStringLiteral("w/(m*k)"), QStringLiteral("W_mK")},
        {QStringLiteral("w/mk"), QStringLiteral("W_mK")},
        {QStringLiteral("w_mk"), QStringLiteral("W_mK")},
        {QStringLiteral("btu/(h*ft*f)"), QStringLiteral("btu_h_ft_F")},
        {QStringLiteral("btu_h_ft_f"), QStringLiteral("btu_h_ft_F")}
    };
    return kAliases.value(key);
}

QStringList ambiguousCandidatesFor(const QString &key, AiUnitProfile profile, QString *defaultCanonical)
{
    if (key == QLatin1String("hp") || key == QLatin1String("horsepower")) {
        if (defaultCanonical) {
            *defaultCanonical = (profile == AiUnitProfile::ImperialUs || profile == AiUnitProfile::ImperialUk)
                ? QStringLiteral("hp_mech")
                : QStringLiteral("hp_metric");
        }
        return {QStringLiteral("hp_metric"), QStringLiteral("hp_mech"), QStringLiteral("hp_elec")};
    }
    if (key == QLatin1String("ton") || key == QLatin1String("tons")) {
        if (defaultCanonical) {
            if (profile == AiUnitProfile::ImperialUs) *defaultCanonical = QStringLiteral("ton_short");
            else if (profile == AiUnitProfile::ImperialUk) *defaultCanonical = QStringLiteral("ton_long");
            else *defaultCanonical = QStringLiteral("ton_metric");
        }
        return {QStringLiteral("ton_metric"), QStringLiteral("ton_short"), QStringLiteral("ton_long"), QStringLiteral("ton_refrig")};
    }
    if (key == QLatin1String("gal") || key == QLatin1String("gallon") || key == QLatin1String("галлон")) {
        if (defaultCanonical) {
            *defaultCanonical = (profile == AiUnitProfile::ImperialUk) ? QStringLiteral("gal_uk") : QStringLiteral("gal_us");
        }
        return {QStringLiteral("gal_us"), QStringLiteral("gal_uk")};
    }
    if (key == QLatin1String("gpm")) {
        if (defaultCanonical) {
            *defaultCanonical = (profile == AiUnitProfile::ImperialUk) ? QStringLiteral("gpm_uk") : QStringLiteral("gpm_us");
        }
        return {QStringLiteral("gpm_us"), QStringLiteral("gpm_uk")};
    }
    if (key == QLatin1String("oz") || key == QLatin1String("унция")) {
        if (defaultCanonical) *defaultCanonical = QStringLiteral("oz_avdp");
        return {QStringLiteral("oz_avdp"), QStringLiteral("oz_troy")};
    }
    return {};
}

bool parseFractionOrNumber(const QString &s, double *out)
{
    const QString t = s.trimmed();
    if (t.isEmpty()) return false;
    const int slash = t.indexOf(QLatin1Char('/'));
    if (slash > 0) {
        bool okA = false, okB = false;
        const double num = t.left(slash).trimmed().toDouble(&okA);
        const double den = t.mid(slash + 1).trimmed().toDouble(&okB);
        if (!okA || !okB || std::abs(den) <= 1e-12) return false;
        *out = num / den;
        return true;
    }
    bool ok = false;
    const double v = t.toDouble(&ok);
    if (!ok || !std::isfinite(v)) return false;
    *out = v;
    return true;
}

} // namespace

QJsonObject AiUnitResolution::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("ambiguous"), ambiguous},
        {QStringLiteral("clarification_required"), clarificationRequired},
        {QStringLiteral("canonical_id"), canonicalId},
        {QStringLiteral("dimension"), dimensionId},
        {QStringLiteral("to_base_scale"), toBaseScale},
        {QStringLiteral("base_offset"), baseOffset},
        {QStringLiteral("candidate_ids"), QJsonArray::fromStringList(candidateIds)},
        {QStringLiteral("error"), error}
    };
}

QJsonObject AiUnitConversionResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("ambiguous"), ambiguous},
        {QStringLiteral("clarification_required"), clarificationRequired},
        {QStringLiteral("value"), value},
        {QStringLiteral("from_canonical_id"), fromCanonicalId},
        {QStringLiteral("to_canonical_id"), toCanonicalId},
        {QStringLiteral("dimension"), dimensionId},
        {QStringLiteral("candidate_ids"), QJsonArray::fromStringList(candidateIds)},
        {QStringLiteral("error"), error}
    };
}

QString AiUnitCatalog::profileName(AiUnitProfile profile)
{
    switch (profile) {
    case AiUnitProfile::StrictUnambiguous: return QStringLiteral("strict_unambiguous");
    case AiUnitProfile::MetricIso: return QStringLiteral("metric_iso");
    case AiUnitProfile::ImperialUs: return QStringLiteral("imperial_us");
    case AiUnitProfile::ImperialUk: return QStringLiteral("imperial_uk");
    }
    return QStringLiteral("strict_unambiguous");
}

AiUnitProfile AiUnitCatalog::parseProfile(const QString &name, bool *ok)
{
    const QString k = name.trimmed().toLower();
    if (k.isEmpty() || k == QLatin1String("strict") || k == QLatin1String("strict_unambiguous")) {
        if (ok) *ok = true;
        return AiUnitProfile::StrictUnambiguous;
    }
    if (k == QLatin1String("metric") || k == QLatin1String("metric_iso") || k == QLatin1String("iso") || k == QLatin1String("si")) {
        if (ok) *ok = true;
        return AiUnitProfile::MetricIso;
    }
    if (k == QLatin1String("imperial_us") || k == QLatin1String("us")) {
        if (ok) *ok = true;
        return AiUnitProfile::ImperialUs;
    }
    if (k == QLatin1String("imperial_uk") || k == QLatin1String("uk")) {
        if (ok) *ok = true;
        return AiUnitProfile::ImperialUk;
    }
    if (ok) *ok = false;
    return AiUnitProfile::StrictUnambiguous;
}

QString AiUnitCatalog::dimensionName(AiUnitDimension dim)
{
    switch (dim) {
    case AiUnitDimension::Length: return QStringLiteral("length");
    case AiUnitDimension::Area: return QStringLiteral("area");
    case AiUnitDimension::Volume: return QStringLiteral("volume");
    case AiUnitDimension::Mass: return QStringLiteral("mass");
    case AiUnitDimension::Power: return QStringLiteral("power");
    case AiUnitDimension::FlowVolumetric: return QStringLiteral("flow_volumetric");
    case AiUnitDimension::FlowMass: return QStringLiteral("flow_mass");
    case AiUnitDimension::TemperatureAbs: return QStringLiteral("temperature_abs");
    case AiUnitDimension::TemperatureDelta: return QStringLiteral("temperature_delta");
    case AiUnitDimension::Pressure: return QStringLiteral("pressure");
    case AiUnitDimension::Force: return QStringLiteral("force");
    case AiUnitDimension::Velocity: return QStringLiteral("velocity");
    case AiUnitDimension::Energy: return QStringLiteral("energy");
    case AiUnitDimension::PowerDensity: return QStringLiteral("power_density");
    case AiUnitDimension::ThermalConductivity: return QStringLiteral("thermal_conductivity");
    default: return QStringLiteral("unknown");
    }
}

AiUnitResolution AiUnitCatalog::resolve(const QString &rawUnit, AiUnitProfile profile)
{
    AiUnitResolution res;
    const QString key = normalizeKey(rawUnit);
    if (key.isEmpty() || key == QLatin1String("unitless") || key == QLatin1String("none") || key == QLatin1String("unspecified")) {
        res.clarificationRequired = true;
        res.candidateIds = {QStringLiteral("mm"), QStringLiteral("cm"), QStringLiteral("m"), QStringLiteral("in"), QStringLiteral("ft")};
        res.error = QStringLiteral("Единица измерения не задана; требуется уточнение.");
        return res;
    }

    QString defaultCanon;
    QStringList candidates = ambiguousCandidatesFor(key, profile, &defaultCanon);
    const QString prefixCanon = resolvePrefixCase(rawUnit, profile, &candidates);
    if (!candidates.isEmpty()) {
        if (profile == AiUnitProfile::StrictUnambiguous) {
            res.ambiguous = true;
            res.clarificationRequired = true;
            res.candidateIds = candidates;
            res.error = QStringLiteral("Неоднозначное обозначение единицы '%1'; уточните профиль или выберите из: %2.")
                            .arg(rawUnit.trimmed(), candidates.join(QStringLiteral(", ")));
            return res;
        }
        if (const UnitDef *def = findDefByCanonical(defaultCanon)) {
            res.ok = true;
            res.canonicalId = QString::fromLatin1(def->canonicalId);
            res.dimension = def->dim;
            res.dimensionId = dimensionName(def->dim);
            res.toBaseScale = def->toBase;
            res.baseOffset = def->offset;
            res.isAffineTemperature = def->isAbsTemp;
            res.candidateIds = candidates;
            return res;
        }
    }

    const QString canon = prefixCanon.isEmpty() ? resolveAliasCanonical(key) : prefixCanon;
    const UnitDef *def = canon.isEmpty() ? nullptr : findDefByCanonical(canon);
    if (!def) {
        res.error = QStringLiteral("Неизвестная единица измерения: '%1'.").arg(rawUnit.trimmed());
        return res;
    }
    res.ok = true;
    res.canonicalId = QString::fromLatin1(def->canonicalId);
    res.dimension = def->dim;
    res.dimensionId = dimensionName(def->dim);
    res.toBaseScale = def->toBase;
    res.baseOffset = def->offset;
    res.isAffineTemperature = def->isAbsTemp;
    return res;
}

AiUnitConversionResult AiUnitCatalog::convert(double value,
                                              const QString &fromUnit,
                                              const QString &toUnit,
                                              AiUnitProfile profile)
{
    AiUnitConversionResult out;
    if (!std::isfinite(value)) {
        out.error = QStringLiteral("Исходное значение не является конечным числом.");
        return out;
    }

    const AiUnitResolution rf = resolve(fromUnit, profile);
    if (!rf.ok) {
        out.ambiguous = rf.ambiguous;
        out.clarificationRequired = rf.clarificationRequired;
        out.candidateIds = rf.candidateIds;
        out.error = rf.error;
        return out;
    }
    const AiUnitResolution rt = resolve(toUnit, profile);
    if (!rt.ok) {
        out.ambiguous = rt.ambiguous;
        out.clarificationRequired = rt.clarificationRequired;
        out.candidateIds = rt.candidateIds;
        out.error = rt.error;
        return out;
    }
    if (rf.dimension != rt.dimension) {
        out.error = QStringLiteral("Несовместимые размерности: '%1' (%2) → '%3' (%4).")
                        .arg(rf.canonicalId, rf.dimensionId, rt.canonicalId, rt.dimensionId);
        return out;
    }

    const double baseSi = value * rf.toBaseScale + rf.baseOffset;
    if (rf.isAffineTemperature && baseSi < -1e-9) {
        out.error = QStringLiteral("Абсолютная температура ниже 0 K недопустима (%1 K).").arg(baseSi);
        return out;
    }
    const double targetVal = (baseSi - rt.baseOffset) / rt.toBaseScale;

    out.ok = true;
    out.value = targetVal;
    out.fromCanonicalId = rf.canonicalId;
    out.toCanonicalId = rt.canonicalId;
    out.dimensionId = rf.dimensionId;
    return out;
}

bool AiUnitCatalog::parseArchitecturalLength(const QString &expr,
                                             double *metersOut,
                                             QString *errOut)
{
    QString s = expr.trimmed();
    s.replace(QStringLiteral("’"), QStringLiteral("'"));
    s.replace(QStringLiteral("″"), QStringLiteral("\""));
    s.replace(QStringLiteral("“"), QStringLiteral("\""));
    s.replace(QStringLiteral("”"), QStringLiteral("\""));
    if (s.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Пустая архитектурная запись длины.");
        return false;
    }

    double sign = 1.0;
    if (s.startsWith(QLatin1Char('-'))) {
        sign = -1.0;
        s = s.mid(1).trimmed();
    } else if (s.startsWith(QLatin1Char('+'))) {
        s = s.mid(1).trimmed();
    }

    const int ftPos = s.indexOf(QLatin1Char('\''));
    double feet = 0.0;
    QString inchPart = s;
    if (ftPos >= 0) {
        const QString ftStr = s.left(ftPos).trimmed();
        if (!parseFractionOrNumber(ftStr, &feet) || feet < 0.0) {
            if (errOut) *errOut = QStringLiteral("Некорректная футовая часть длины: '%1'.").arg(expr);
            return false;
        }
        inchPart = s.mid(ftPos + 1).trimmed();
        if (inchPart.startsWith(QLatin1Char('-'))) {
            inchPart = inchPart.mid(1).trimmed();
        }
    }

    double inches = 0.0;
    if (!inchPart.isEmpty()) {
        if (inchPart.endsWith(QLatin1Char('"'))) {
            inchPart.chop(1);
            inchPart = inchPart.trimmed();
        }
        if (!inchPart.isEmpty()) {
            const QStringList tokens = inchPart.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
            for (const QString &tok : tokens) {
                double piece = 0.0;
                if (!parseFractionOrNumber(tok, &piece) || piece < 0.0) {
                    if (errOut) *errOut = QStringLiteral("Некорректная дюймовая часть длины: '%1'.").arg(expr);
                    return false;
                }
                inches += piece;
            }
        }
    } else if (ftPos < 0) {
        if (errOut) *errOut = QStringLiteral("Некорректная архитектурная запись длины: '%1'.").arg(expr);
        return false;
    }

    if (metersOut) {
        *metersOut = sign * (feet * 0.3048 + inches * 0.0254);
    }
    return true;
}

AiUnitResolution AiUnitCatalog::resolveCadInsUnits(const QString &insUnitsName, AiUnitProfile profile)
{
    const QString k = insUnitsName.trimmed().toLower();
    if (k.isEmpty() || k == QLatin1String("unitless") || k == QLatin1String("unspecified")) {
        AiUnitResolution r;
        r.clarificationRequired = true;
        r.candidateIds = {QStringLiteral("mm"), QStringLiteral("cm"), QStringLiteral("m"), QStringLiteral("in"), QStringLiteral("ft")};
        r.error = QStringLiteral("Единицы чертежа DWG ($INSUNITS=Unitless) не заданы; требуется уточнение пользователя.");
        return r;
    }
    return resolve(insUnitsName, profile);
}

AiUnitResolution AiUnitCatalog::resolveIfcUnit(const QString &ifcUnitName,
                                               const QString &prefix,
                                               AiUnitProfile profile)
{
    const auto enumValue = [](QString s) { return s.remove(QLatin1Char('.')).trimmed().toUpper(); };
    const QString u = enumValue(ifcUnitName);
    const QString p = enumValue(prefix);

    struct SiName { const char *name; const char *symbol; int power; };
    static const SiName kNames[] = {{"METRE", "m", 1}, {"SQUARE_METRE", "m2", 2}, {"CUBIC_METRE", "m3", 3}, {"GRAM", "g", 1}, {"WATT", "W", 1},
                                    {"PASCAL", "Pa", 1}, {"NEWTON", "N", 1}, {"JOULE", "J", 1}, {"KELVIN", "K", 1}, {"DEGREE_CELSIUS", "degC", 1}};
    struct SiPrefix { const char *name; const char *symbol; double factor; };
    static const SiPrefix kPrefixes[] = {{"MILLI", "m", 1e-3}, {"CENTI", "c", 1e-2}, {"DECI", "d", 1e-1}, {"KILO", "k", 1e3}, {"MEGA", "M", 1e6}, {"GIGA", "G", 1e9}};

    for (const SiName &unit : kNames) {
        if (u != QLatin1String(unit.name)) continue;
        AiUnitResolution base = resolve(QLatin1String(unit.symbol), profile);
        if (p.isEmpty()) return base;
        for (const SiPrefix &known : kPrefixes) {
            if (p != QLatin1String(known.name) || base.isAffineTemperature) continue;
            // The prefix belongs to the metre, so MILLI SQUARE_METRE is mm2.
            AiUnitResolution scaled = resolve(QLatin1String(known.symbol) + QLatin1String(unit.symbol), profile);
            const double expected = base.toBaseScale * std::pow(known.factor, unit.power);
            if (scaled.ok && scaled.dimension == base.dimension && std::abs(scaled.toBaseScale - expected) <= 1e-9 * expected) return scaled;
        }
        AiUnitResolution unsupported;
        unsupported.error = QStringLiteral("Единица IFC '%1' с приставкой '%2' не поддерживается.").arg(u, p);
        return unsupported;
    }
    if (!p.isEmpty()) {
        AiUnitResolution unsupported;
        unsupported.error = QStringLiteral("Единица IFC '%1' с приставкой '%2' не поддерживается.").arg(u, p);
        return unsupported;
    }
    return resolve(ifcUnitName, profile);
}

QStringList AiUnitCatalog::canonicalIdsForDimension(AiUnitDimension dim)
{
    switch (dim) {
    case AiUnitDimension::Length: return {"mm", "cm", "dm", "m", "km", "in", "ft", "yd", "mi"};
    case AiUnitDimension::Area: return {"mm2", "cm2", "m2", "sotka", "ha", "km2", "sq_in", "sq_ft", "sq_yd", "acre"};
    case AiUnitDimension::Volume: return {"mm3", "cm3", "dm3", "l", "m3", "cu_in", "cu_ft", "gal_us", "gal_uk"};
    case AiUnitDimension::Mass: return {"mg", "g", "kg", "centner", "ton_metric", "ton_short", "ton_long", "lb", "oz_avdp", "oz_troy"};
    case AiUnitDimension::Power: return {"mW", "W", "kW", "MW", "kcal_h", "gcal_h", "hp_metric", "hp_mech", "hp_elec", "ton_refrig", "btu_h"};
    case AiUnitDimension::FlowVolumetric: return {"m3_s", "m3_h", "m3_d", "l_s", "l_min", "l_h", "cfm", "gpm_us", "gpm_uk"};
    case AiUnitDimension::FlowMass: return {"kg_s", "kg_h", "t_h", "lb_h"};
    case AiUnitDimension::TemperatureAbs: return {"K", "degC", "degF", "degR"};
    case AiUnitDimension::TemperatureDelta: return {"delta_K", "delta_C", "delta_F", "delta_R"};
    case AiUnitDimension::Pressure: return {"mPa", "Pa", "kPa", "MPa", "GPa", "mbar", "bar", "atm", "at", "kgf_cm2", "kgf_m2", "mmH2O", "mH2O", "mmHg", "psi"};
    case AiUnitDimension::Force: return {"mN", "N", "kN", "MN", "kgf", "tf", "lbf"};
    case AiUnitDimension::Velocity: return {"m_s", "km_h", "mm_s", "ft_s", "fpm"};
    case AiUnitDimension::Energy: return {"mJ", "J", "kJ", "MJ", "mWh", "Wh", "kWh", "MWh", "kcal", "Gcal", "btu"};
    case AiUnitDimension::PowerDensity: return {"W_m2", "kW_m2", "btu_h_ft2"};
    case AiUnitDimension::ThermalConductivity: return {"W_mK", "btu_h_ft_F"};
    default: return {};
    }
}
