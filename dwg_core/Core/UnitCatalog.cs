using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text.RegularExpressions;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    internal enum UnitProfile
    {
        StrictUnambiguous,
        MetricIso,
        ImperialUs,
        ImperialUk
    }

    internal static class UnitCatalog
    {
        private sealed class UnitDef
        {
            public readonly string CanonicalId;
            public readonly string Dimension;
            public readonly double ToBase;
            public readonly double Offset;
            public readonly bool IsAbsTemp;

            public UnitDef(string canonicalId, string dimension, double toBase, double offset = 0.0, bool isAbsTemp = false)
            {
                CanonicalId = canonicalId;
                Dimension = dimension;
                ToBase = toBase;
                Offset = offset;
                IsAbsTemp = isAbsTemp;
            }
        }

        private static readonly Dictionary<string, UnitDef> Defs = BuildDefs();
        private static readonly Dictionary<string, string> Aliases = BuildAliases();

        private static Dictionary<string, UnitDef> BuildDefs()
        {
            var list = new[]
            {
                new UnitDef("mm", "length", 1e-3),
                new UnitDef("cm", "length", 1e-2),
                new UnitDef("dm", "length", 0.1),
                new UnitDef("m", "length", 1.0),
                new UnitDef("km", "length", 1e3),
                new UnitDef("in", "length", 0.0254),
                new UnitDef("ft", "length", 0.3048),
                new UnitDef("yd", "length", 0.9144),
                new UnitDef("mi", "length", 1609.344),

                new UnitDef("mm2", "area", 1e-6),
                new UnitDef("cm2", "area", 1e-4),
                new UnitDef("m2", "area", 1.0),
                new UnitDef("sotka", "area", 100.0),
                new UnitDef("ha", "area", 1e4),
                new UnitDef("km2", "area", 1e6),
                new UnitDef("sq_in", "area", 0.00064516),
                new UnitDef("sq_ft", "area", 0.09290304),
                new UnitDef("sq_yd", "area", 0.83612736),
                new UnitDef("acre", "area", 4046.8564224),

                new UnitDef("mm3", "volume", 1e-9),
                new UnitDef("cm3", "volume", 1e-6),
                new UnitDef("dm3", "volume", 1e-3),
                new UnitDef("l", "volume", 1e-3),
                new UnitDef("m3", "volume", 1.0),
                new UnitDef("cu_in", "volume", 1.6387064e-5),
                new UnitDef("cu_ft", "volume", 0.028316846592),
                new UnitDef("gal_us", "volume", 0.003785411784),
                new UnitDef("gal_uk", "volume", 0.00454609),

                new UnitDef("mg", "mass", 1e-6),
                new UnitDef("g", "mass", 1e-3),
                new UnitDef("kg", "mass", 1.0),
                new UnitDef("centner", "mass", 100.0),
                new UnitDef("ton_metric", "mass", 1000.0),
                new UnitDef("ton_short", "mass", 907.18474),
                new UnitDef("ton_long", "mass", 1016.0469088),
                new UnitDef("lb", "mass", 0.45359237),
                new UnitDef("oz_avdp", "mass", 0.028349523125),
                new UnitDef("oz_troy", "mass", 0.0311034768),

                new UnitDef("W", "power", 1.0),
                new UnitDef("kW", "power", 1e3),
                new UnitDef("MW", "power", 1e6),
                new UnitDef("kcal_h", "power", 1.163),
                new UnitDef("gcal_h", "power", 1163000.0),
                new UnitDef("hp_metric", "power", 735.49875),
                new UnitDef("hp_mech", "power", 745.6998715822702),
                new UnitDef("hp_elec", "power", 746.0),
                new UnitDef("ton_refrig", "power", 3516.8528420667),
                new UnitDef("btu_h", "power", 0.2930710701722222),

                new UnitDef("m3_s", "flow_volumetric", 1.0),
                new UnitDef("m3_h", "flow_volumetric", 1.0 / 3600.0),
                new UnitDef("m3_d", "flow_volumetric", 1.0 / 86400.0),
                new UnitDef("l_s", "flow_volumetric", 1e-3),
                new UnitDef("l_min", "flow_volumetric", 1e-3 / 60.0),
                new UnitDef("l_h", "flow_volumetric", 1e-3 / 3600.0),
                new UnitDef("cfm", "flow_volumetric", 0.028316846592 / 60.0),
                new UnitDef("gpm_us", "flow_volumetric", 0.003785411784 / 60.0),
                new UnitDef("gpm_uk", "flow_volumetric", 0.00454609 / 60.0),

                new UnitDef("kg_s", "flow_mass", 1.0),
                new UnitDef("kg_h", "flow_mass", 1.0 / 3600.0),
                new UnitDef("t_h", "flow_mass", 1000.0 / 3600.0),
                new UnitDef("lb_h", "flow_mass", 0.45359237 / 3600.0),

                new UnitDef("K", "temperature_abs", 1.0, 0.0, true),
                new UnitDef("degC", "temperature_abs", 1.0, 273.15, true),
                new UnitDef("degF", "temperature_abs", 5.0 / 9.0, 255.3722222222222, true),
                new UnitDef("degR", "temperature_abs", 5.0 / 9.0, 0.0, true),

                new UnitDef("delta_K", "temperature_delta", 1.0),
                new UnitDef("delta_C", "temperature_delta", 1.0),
                new UnitDef("delta_F", "temperature_delta", 5.0 / 9.0),
                new UnitDef("delta_R", "temperature_delta", 5.0 / 9.0),

                new UnitDef("Pa", "pressure", 1.0),
                new UnitDef("kPa", "pressure", 1e3),
                new UnitDef("MPa", "pressure", 1e6),
                new UnitDef("bar", "pressure", 1e5),
                new UnitDef("atm", "pressure", 101325.0),
                new UnitDef("at", "pressure", 98066.5),
                new UnitDef("kgf_cm2", "pressure", 98066.5),
                new UnitDef("kgf_m2", "pressure", 9.80665),
                new UnitDef("mmH2O", "pressure", 9.80665),
                new UnitDef("mH2O", "pressure", 9806.65),
                new UnitDef("mmHg", "pressure", 133.322368),
                new UnitDef("psi", "pressure", 6894.757293168361),

                new UnitDef("N", "force", 1.0),
                new UnitDef("kN", "force", 1e3),
                new UnitDef("MN", "force", 1e6),
                new UnitDef("kgf", "force", 9.80665),
                new UnitDef("tf", "force", 9806.65),
                new UnitDef("lbf", "force", 4.4482216152605),

                new UnitDef("m_s", "velocity", 1.0),
                new UnitDef("km_h", "velocity", 1.0 / 3.6),
                new UnitDef("mm_s", "velocity", 1e-3),
                new UnitDef("ft_s", "velocity", 0.3048),
                new UnitDef("fpm", "velocity", 0.3048 / 60.0),

                new UnitDef("J", "energy", 1.0),
                new UnitDef("kJ", "energy", 1e3),
                new UnitDef("MJ", "energy", 1e6),
                new UnitDef("Wh", "energy", 3600.0),
                new UnitDef("kWh", "energy", 3.6e6),
                new UnitDef("MWh", "energy", 3.6e9),
                new UnitDef("kcal", "energy", 4186.8),
                new UnitDef("Gcal", "energy", 4.1868e9),
                new UnitDef("btu", "energy", 1055.05585262),

                new UnitDef("W_m2", "power_density", 1.0),
                new UnitDef("kW_m2", "power_density", 1e3),
                new UnitDef("btu_h_ft2", "power_density", 3.154590745063049),

                new UnitDef("W_mK", "thermal_conductivity", 1.0),
                new UnitDef("btu_h_ft_F", "thermal_conductivity", 1.73073466637139)
            };

            var dict = new Dictionary<string, UnitDef>(StringComparer.Ordinal);
            foreach (var d in list) dict[d.CanonicalId] = d;
            return dict;
        }

        private static Dictionary<string, string> BuildAliases()
        {
            return new Dictionary<string, string>(StringComparer.Ordinal)
            {
                ["мм"] = "mm", ["mm"] = "mm", ["millimeter"] = "mm", ["millimeters"] = "mm",
                ["см"] = "cm", ["cm"] = "cm", ["centimeter"] = "cm", ["centimeters"] = "cm",
                ["дм"] = "dm", ["dm"] = "dm",
                ["м"] = "m", ["m"] = "m", ["meter"] = "m", ["meters"] = "m", ["metre"] = "m",
                ["км"] = "km", ["km"] = "km",
                ["дюйм"] = "in", ["in"] = "in", ["inch"] = "in", ["inches"] = "in",
                ["фут"] = "ft", ["ft"] = "ft", ["foot"] = "ft", ["feet"] = "ft",
                ["ярд"] = "yd", ["yd"] = "yd", ["yard"] = "yd", ["yards"] = "yd",
                ["миля"] = "mi", ["mi"] = "mi", ["mile"] = "mi", ["miles"] = "mi",

                ["мм2"] = "mm2", ["mm2"] = "mm2",
                ["см2"] = "cm2", ["cm2"] = "cm2",
                ["м2"] = "m2", ["m2"] = "m2", ["квм"] = "m2", ["sqm"] = "m2",
                ["сотка"] = "sotka", ["sotka"] = "sotka",
                ["га"] = "ha", ["ha"] = "ha",
                ["км2"] = "km2", ["km2"] = "km2",
                ["sq_in"] = "sq_in", ["in2"] = "sq_in", ["sqin"] = "sq_in",
                ["sq_ft"] = "sq_ft", ["ft2"] = "sq_ft", ["sqft"] = "sq_ft",
                ["sq_yd"] = "sq_yd", ["yd2"] = "sq_yd",
                ["acre"] = "acre", ["acres"] = "acre",

                ["мм3"] = "mm3", ["mm3"] = "mm3",
                ["см3"] = "cm3", ["cm3"] = "cm3", ["мл"] = "cm3", ["ml"] = "cm3",
                ["дм3"] = "dm3", ["dm3"] = "dm3",
                ["л"] = "l", ["l"] = "l", ["liter"] = "l", ["litre"] = "l",
                ["м3"] = "m3", ["m3"] = "m3",
                ["cu_in"] = "cu_in", ["in3"] = "cu_in",
                ["cu_ft"] = "cu_ft", ["ft3"] = "cu_ft",
                ["gal_us"] = "gal_us", ["galus"] = "gal_us", ["us_gal"] = "gal_us",
                ["gal_uk"] = "gal_uk", ["galuk"] = "gal_uk", ["uk_gal"] = "gal_uk", ["imp_gal"] = "gal_uk",

                ["мг"] = "mg", ["mg"] = "mg",
                ["г"] = "g", ["g"] = "g",
                ["кг"] = "kg", ["kg"] = "kg",
                ["ц"] = "centner", ["centner"] = "centner",
                ["т"] = "ton_metric", ["t"] = "ton_metric", ["tonne"] = "ton_metric", ["ton_metric"] = "ton_metric", ["metric_ton"] = "ton_metric",
                ["ton_short"] = "ton_short", ["short_ton"] = "ton_short", ["ton_us"] = "ton_short",
                ["ton_long"] = "ton_long", ["long_ton"] = "ton_long", ["ton_uk"] = "ton_long",
                ["фунт"] = "lb", ["lb"] = "lb", ["lbs"] = "lb",
                ["oz_avdp"] = "oz_avdp", ["oz_troy"] = "oz_troy",

                ["вт"] = "W", ["w"] = "W", ["watt"] = "W",
                ["квт"] = "kW", ["kw"] = "kW",
                ["мвт"] = "MW", ["mw"] = "MW",
                ["ккал/ч"] = "kcal_h", ["kcal/h"] = "kcal_h", ["kcal_h"] = "kcal_h",
                ["гкал/ч"] = "gcal_h", ["gcal/h"] = "gcal_h", ["gcal_h"] = "gcal_h",
                ["лс"] = "hp_metric", ["ps"] = "hp_metric", ["cv"] = "hp_metric", ["hp_metric"] = "hp_metric",
                ["hp_mech"] = "hp_mech", ["bhp"] = "hp_mech",
                ["hp_elec"] = "hp_elec",
                ["ton_refrig"] = "ton_refrig", ["tr"] = "ton_refrig", ["rt"] = "ton_refrig",
                ["btu/h"] = "btu_h", ["btu_h"] = "btu_h",

                ["м3/с"] = "m3_s", ["m3/s"] = "m3_s", ["m3_s"] = "m3_s",
                ["м3/ч"] = "m3_h", ["m3/h"] = "m3_h", ["m3_h"] = "m3_h",
                ["м3/сут"] = "m3_d", ["m3/d"] = "m3_d", ["m3/day"] = "m3_d", ["m3_d"] = "m3_d",
                ["л/с"] = "l_s", ["l/s"] = "l_s", ["l_s"] = "l_s",
                ["л/мин"] = "l_min", ["l/min"] = "l_min", ["l_min"] = "l_min",
                ["л/ч"] = "l_h", ["l/h"] = "l_h", ["l_h"] = "l_h",
                ["cfm"] = "cfm", ["ft3/min"] = "cfm",
                ["gpm_us"] = "gpm_us", ["gpm_uk"] = "gpm_uk",

                ["kg/s"] = "kg_s", ["кг/с"] = "kg_s", ["kg_s"] = "kg_s",
                ["kg/h"] = "kg_h", ["кг/ч"] = "kg_h", ["kg_h"] = "kg_h",
                ["t/h"] = "t_h", ["т/ч"] = "t_h", ["t_h"] = "t_h",
                ["lb/h"] = "lb_h", ["lb_h"] = "lb_h",

                ["k"] = "K", ["к"] = "K", ["kelvin"] = "K",
                ["c"] = "degC", ["с"] = "degC", ["degc"] = "degC", ["celsius"] = "degC",
                ["f"] = "degF", ["degf"] = "degF", ["fahrenheit"] = "degF",
                ["r"] = "degR", ["degr"] = "degR", ["rankine"] = "degR",

                ["delta_k"] = "delta_K", ["dk"] = "delta_K",
                ["delta_c"] = "delta_C", ["dc"] = "delta_C", ["deltac"] = "delta_C",
                ["delta_f"] = "delta_F", ["df"] = "delta_F", ["deltaf"] = "delta_F",
                ["delta_r"] = "delta_R", ["dr"] = "delta_R",

                ["па"] = "Pa", ["pa"] = "Pa",
                ["кпа"] = "kPa", ["kpa"] = "kPa",
                ["мпа"] = "MPa", ["mpa"] = "MPa",
                ["бар"] = "bar", ["bar"] = "bar",
                ["атм"] = "atm", ["atm"] = "atm",
                ["ат"] = "at", ["at"] = "at",
                ["кгс/см2"] = "kgf_cm2", ["kgf/cm2"] = "kgf_cm2", ["kgf_cm2"] = "kgf_cm2",
                ["кгс/м2"] = "kgf_m2", ["kgf/m2"] = "kgf_m2", ["kgf_m2"] = "kgf_m2",
                ["ммводст"] = "mmH2O", ["ммвст"] = "mmH2O", ["mmh2o"] = "mmH2O",
                ["мводст"] = "mH2O", ["мвст"] = "mH2O", ["mh2o"] = "mH2O",
                ["ммртст"] = "mmHg", ["mmhg"] = "mmHg", ["torr"] = "mmHg",
                ["psi"] = "psi",

                ["н"] = "N", ["n"] = "N",
                ["кн"] = "kN", ["kn"] = "kN",
                ["мн"] = "MN", ["mn"] = "MN",
                ["кгс"] = "kgf", ["kgf"] = "kgf",
                ["тс"] = "tf", ["tf"] = "tf",
                ["lbf"] = "lbf",

                ["м/с"] = "m_s", ["m/s"] = "m_s", ["m_s"] = "m_s",
                ["км/ч"] = "km_h", ["km/h"] = "km_h", ["km_h"] = "km_h",
                ["мм/с"] = "mm_s", ["mm/s"] = "mm_s", ["mm_s"] = "mm_s",
                ["ft/s"] = "ft_s", ["ft_s"] = "ft_s",
                ["fpm"] = "fpm", ["ft/min"] = "fpm",

                ["дж"] = "J", ["j"] = "J",
                ["кдж"] = "kJ", ["kj"] = "kJ",
                ["мдж"] = "MJ", ["mj"] = "MJ",
                ["вт*ч"] = "Wh", ["wh"] = "Wh",
                ["квт*ч"] = "kWh", ["квтч"] = "kWh", ["kwh"] = "kWh",
                ["мвт*ч"] = "MWh", ["мвтч"] = "MWh", ["mwh"] = "MWh",
                ["ккал"] = "kcal", ["kcal"] = "kcal",
                ["гкал"] = "Gcal", ["gcal"] = "Gcal",
                ["btu"] = "btu",

                ["вт/м2"] = "W_m2", ["w/m2"] = "W_m2", ["w_m2"] = "W_m2",
                ["квт/м2"] = "kW_m2", ["kw/m2"] = "kW_m2", ["kw_m2"] = "kW_m2",
                ["btu/(h*ft2)"] = "btu_h_ft2", ["btu/h*ft2"] = "btu_h_ft2", ["btu_h_ft2"] = "btu_h_ft2",
                ["вт/(м*к)"] = "W_mK", ["w/(m*k)"] = "W_mK", ["w/mk"] = "W_mK", ["w_mk"] = "W_mK",
                ["btu/(h*ft*f)"] = "btu_h_ft_F", ["btu_h_ft_f"] = "btu_h_ft_F"
            };
        }

        private static string NormalizeKey(string s)
        {
            if (string.IsNullOrEmpty(s)) return "";
            s = s.Trim().ToLowerInvariant()
                .Replace("²", "2")
                .Replace("³", "3")
                .Replace("·", "*")
                .Replace("°", "")
                .Replace("δ", "delta_")
                .Replace(" ", "")
                .Replace(".", "");
            return s;
        }

        internal static UnitProfile ParseProfile(string raw)
        {
            string k = (raw ?? "").Trim().ToLowerInvariant();
            if (k == "metric" || k == "metric_iso" || k == "iso" || k == "si") return UnitProfile.MetricIso;
            if (k == "imperial_us" || k == "us") return UnitProfile.ImperialUs;
            if (k == "imperial_uk" || k == "uk") return UnitProfile.ImperialUk;
            return UnitProfile.StrictUnambiguous;
        }

        private static string[] AmbiguousCandidates(string key, UnitProfile profile, out string defCanon)
        {
            defCanon = null;
            if (key == "hp" || key == "horsepower")
            {
                defCanon = (profile == UnitProfile.ImperialUs || profile == UnitProfile.ImperialUk) ? "hp_mech" : "hp_metric";
                return new[] { "hp_metric", "hp_mech", "hp_elec" };
            }
            if (key == "ton" || key == "tons")
            {
                defCanon = profile == UnitProfile.ImperialUs ? "ton_short"
                    : (profile == UnitProfile.ImperialUk ? "ton_long" : "ton_metric");
                return new[] { "ton_metric", "ton_short", "ton_long", "ton_refrig" };
            }
            if (key == "gal" || key == "gallon" || key == "галлон")
            {
                defCanon = profile == UnitProfile.ImperialUk ? "gal_uk" : "gal_us";
                return new[] { "gal_us", "gal_uk" };
            }
            if (key == "gpm")
            {
                defCanon = profile == UnitProfile.ImperialUk ? "gpm_uk" : "gpm_us";
                return new[] { "gpm_us", "gpm_uk" };
            }
            if (key == "oz" || key == "унция")
            {
                defCanon = "oz_avdp";
                return new[] { "oz_avdp", "oz_troy" };
            }
            return null;
        }

        private static JObject ResolveUnit(string raw, UnitProfile profile, out UnitDef defOut)
        {
            defOut = null;
            string key = NormalizeKey(raw);
            if (string.IsNullOrEmpty(key) || key == "unitless" || key == "none" || key == "unspecified")
            {
                return new JObject
                {
                    ["ok"] = false,
                    ["ambiguous"] = false,
                    ["clarification_required"] = true,
                    ["canonical_id"] = "",
                    ["dimension"] = "unknown",
                    ["candidate_ids"] = new JArray("mm", "cm", "m", "in", "ft"),
                    ["message_code"] = MessageCatalog.CadErrorAmbiguousUnit,
                    ["error"] = "Единица измерения не задана; требуется уточнение."
                };
            }

            string[] cands = AmbiguousCandidates(key, profile, out string defCanon);
            if (cands != null)
            {
                if (profile == UnitProfile.StrictUnambiguous)
                {
                    return new JObject
                    {
                        ["ok"] = false,
                        ["ambiguous"] = true,
                        ["clarification_required"] = true,
                        ["canonical_id"] = "",
                        ["dimension"] = "unknown",
                        ["candidate_ids"] = new JArray(cands),
                        ["message_code"] = MessageCatalog.CadErrorAmbiguousUnit,
                        ["error"] = $"Неоднозначное обозначение единицы '{raw?.Trim()}'; уточните профиль или выберите из: {string.Join(", ", cands)}."
                    };
                }
                if (Defs.TryGetValue(defCanon, out defOut))
                {
                    return new JObject
                    {
                        ["ok"] = true,
                        ["ambiguous"] = false,
                        ["clarification_required"] = false,
                        ["canonical_id"] = defOut.CanonicalId,
                        ["dimension"] = defOut.Dimension,
                        ["message_code"] = MessageCatalog.CadOk,
                        ["candidate_ids"] = new JArray(cands)
                    };
                }
            }

            if (Aliases.TryGetValue(key, out string canon) && Defs.TryGetValue(canon, out defOut))
            {
                return new JObject
                {
                    ["ok"] = true,
                    ["ambiguous"] = false,
                    ["clarification_required"] = false,
                    ["canonical_id"] = defOut.CanonicalId,
                    ["dimension"] = defOut.Dimension,
                    ["message_code"] = MessageCatalog.CadOk,
                    ["candidate_ids"] = new JArray()
                };
            }

            return new JObject
            {
                ["ok"] = false,
                ["ambiguous"] = false,
                ["clarification_required"] = false,
                ["canonical_id"] = "",
                ["dimension"] = "unknown",
                ["candidate_ids"] = new JArray(),
                ["message_code"] = MessageCatalog.CadErrorUnknownUnit,
                ["error"] = $"Неизвестная единица измерения: '{raw?.Trim()}'."
            };
        }

        internal static bool ParseArchitecturalLength(string expr, out double meters, out string err)
        {
            meters = 0.0;
            err = "";
            string s = (expr ?? "").Trim().Replace("’", "'").Replace("″", "\"").Replace("“", "\"").Replace("”", "\"");
            if (string.IsNullOrEmpty(s)) { err = "Пустая архитектурная запись длины."; return false; }

            double sign = 1.0;
            if (s.StartsWith("-")) { sign = -1.0; s = s.Substring(1).Trim(); }
            else if (s.StartsWith("+")) { s = s.Substring(1).Trim(); }

            bool ParseFracOrNum(string tok, out double val)
            {
                val = 0.0;
                tok = tok.Trim();
                int sl = tok.IndexOf('/');
                if (sl > 0)
                {
                    if (!double.TryParse(tok.Substring(0, sl).Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out double a) ||
                        !double.TryParse(tok.Substring(sl + 1).Trim(), NumberStyles.Float, CultureInfo.InvariantCulture, out double b) ||
                        Math.Abs(b) <= 1e-12)
                        return false;
                    val = a / b;
                    return !double.IsNaN(val) && !double.IsInfinity(val);
                }
                return double.TryParse(tok, NumberStyles.Float, CultureInfo.InvariantCulture, out val) &&
                       !double.IsNaN(val) && !double.IsInfinity(val);
            }

            int ftPos = s.IndexOf('\'');
            double feet = 0.0;
            string inchPart = s;
            if (ftPos >= 0)
            {
                if (!ParseFracOrNum(s.Substring(0, ftPos), out feet) || feet < 0.0)
                {
                    err = $"Некорректная футовая часть длины: '{expr}'.";
                    return false;
                }
                inchPart = s.Substring(ftPos + 1).Trim();
                if (inchPart.StartsWith("-")) inchPart = inchPart.Substring(1).Trim();
            }

            double inches = 0.0;
            if (!string.IsNullOrEmpty(inchPart))
            {
                if (inchPart.EndsWith("\"")) inchPart = inchPart.Substring(0, inchPart.Length - 1).Trim();
                if (!string.IsNullOrEmpty(inchPart))
                {
                    foreach (string tok in Regex.Split(inchPart, @"\s+"))
                    {
                        if (string.IsNullOrEmpty(tok)) continue;
                        if (!ParseFracOrNum(tok, out double piece) || piece < 0.0)
                        {
                            err = $"Некорректная дюймовая часть длины: '{expr}'.";
                            return false;
                        }
                        inches += piece;
                    }
                }
            }
            else if (ftPos < 0)
            {
                err = $"Некорректная архитектурная запись длины: '{expr}'.";
                return false;
            }

            meters = sign * (feet * 0.3048 + inches * 0.0254);
            return true;
        }

        public static JObject HandleRequest(JObject req)
        {
            var profile = ParseProfile(req.Value<string>("profile") ?? req.Value<string>("unit_profile"));

            string insUnits = req.Value<string>("ins_units");
            if (insUnits != null)
            {
                var r = ResolveUnit(insUnits, profile, out _);
                return r;
            }

            string archExpr = req.Value<string>("architectural_length");
            if (!string.IsNullOrEmpty(archExpr))
            {
                if (!ParseArchitecturalLength(archExpr, out double meters, out string archErr))
                    throw new ArgumentException(archErr);

                string target = (req.Value<string>("to_unit") ?? "m").Trim();
                var rtObj = ResolveUnit(target, profile, out var rtDef);
                if (rtDef == null)
                    throw new ArgumentException(rtObj.Value<string>("error"));
                if (rtDef.Dimension != "length")
                    throw new ArgumentException($"Несовместимая целевая единица для длины: '{target}'.");

                return new JObject
                {
                    ["ok"] = true,
                    ["meters"] = meters,
                    ["value"] = meters / rtDef.ToBase,
                    ["to_canonical_id"] = rtDef.CanonicalId,
                    ["dimension"] = "length",
                    ["message_code"] = MessageCatalog.CadUnitConverted
                };
            }

            if (req["value"] == null)
                throw new ArgumentException("Параметр value (или architectural_length / ins_units) обязателен для convert_units.");
            double val = req["value"].Value<double>();
            if (double.IsNaN(val) || double.IsInfinity(val))
                throw new ArgumentException("Исходное значение не является конечным числом.");

            string fromU = req.Value<string>("from_unit") ?? "";
            string toU = req.Value<string>("to_unit") ?? "";
            var rfObj = ResolveUnit(fromU, profile, out var rfDef);
            if (rfDef == null) return rfObj;
            var rtObj2 = ResolveUnit(toU, profile, out var rtDef2);
            if (rtDef2 == null) return rtObj2;

            if (rfDef.Dimension != rtDef2.Dimension)
            {
                return new JObject
                {
                    ["ok"] = false,
                    ["ambiguous"] = false,
                    ["clarification_required"] = false,
                    ["dimension"] = rfDef.Dimension,
                    ["message_code"] = MessageCatalog.CadErrorIncompatibleDimension,
                    ["error"] = $"Несовместимые размерности: '{rfDef.CanonicalId}' ({rfDef.Dimension}) → '{rtDef2.CanonicalId}' ({rtDef2.Dimension})."
                };
            }

            double baseSi = val * rfDef.ToBase + rfDef.Offset;
            if (rfDef.IsAbsTemp && baseSi < -1e-9)
            {
                return new JObject
                {
                    ["ok"] = false,
                    ["message_code"] = MessageCatalog.CadErrorAbsoluteZeroViolation,
                    ["error"] = $"Абсолютная температура ниже 0 K недопустима ({baseSi} K)."
                };
            }
            double resultVal = (baseSi - rtDef2.Offset) / rtDef2.ToBase;
            return new JObject
            {
                ["ok"] = true,
                ["ambiguous"] = false,
                ["clarification_required"] = false,
                ["value"] = resultVal,
                ["from_canonical_id"] = rfDef.CanonicalId,
                ["to_canonical_id"] = rtDef2.CanonicalId,
                ["dimension"] = rfDef.Dimension,
                ["message_code"] = MessageCatalog.CadUnitConverted
            };
        }
    }
}
