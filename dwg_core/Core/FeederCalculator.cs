using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// One row of the feeder table (GOST 21.613). A value that was not given and cannot be calculated stays null and is
    /// printed as a dash. Currents and voltage drop use the same formulas and profiles as the C++ calculation registry
    /// (electrical_groups_load_drop with kd = eta = 1 and conductors at 20 °C).
    /// </summary>
    public sealed class FeederRow
    {
        public string Cable { get; private set; } = "";
        public double? LengthM { get; private set; }
        public double? PowerKw { get; private set; }
        public double? CosPhi { get; private set; }
        public double? CurrentA { get; private set; }
        public double? DropPct { get; private set; }
        public List<string> Warnings { get; } = new List<string>();

        public static FeederRow Calculate(JObject g, EngineeringCalcProfile profile)
        {
            var row = new FeederRow { Cable = Text(g, "cable", "cable_mark") };
            row.LengthM = row.Positive(g, "м|m", "length_m", "length");
            row.PowerKw = row.Positive(g, "квт|kw", "power_kw", "p_kw", "p");
            row.CurrentA = row.Positive(g, "а|a", "current_a", "i_a");
            double? drop = row.Positive(g, "%", "delta_u_pct", "du_pct");
            double? sectionGiven = row.Positive(g, "мм2|мм²|mm2", "section_mm2");
            double? cosGiven = row.Positive(g, "", "cos_phi");
            if (cosGiven > 1.0)
            {
                row.Warnings.Add($"cos φ = {Num(cosGiven.Value)} больше 1, ток и потери не рассчитаны");
                cosGiven = null;
            }
            bool cosUnusable = cosGiven == null && Present(g, "cos_phi") != null;

            CableMark mark = CableMark.Parse(row.Cable);
            double section = sectionGiven ?? mark.SectionMm2;
            if (sectionGiven != null && mark.SectionMm2 > 0 && Math.Abs(sectionGiven.Value - mark.SectionMm2) > 1e-6)
                row.Warnings.Add($"section_mm2 = {Num(sectionGiven.Value)} не совпадает с маркой '{row.Cable}', принято section_mm2");

            int phases = row.ReadPhases(g, mark);
            double voltage = phases == 3 ? profile.ThreePhaseVoltageV : profile.SinglePhaseVoltageV;
            bool needCurrent = row.CurrentA == null && row.PowerKw != null;
            bool needDrop = drop == null;

            row.CosPhi = cosGiven;
            if (cosGiven == null && !cosUnusable && row.PowerKw != null && (needCurrent || needDrop))
            {
                row.CosPhi = profile.DefaultCosPhi;
                row.Warnings.Add($"cos φ не задан, принят {Num(profile.DefaultCosPhi)}");
            }

            if (phases == 0)
            {
                if (needCurrent || needDrop) row.Warnings.Add("число фаз не задано и не определяется по кабелю: Iр и ΔU не рассчитаны");
            }
            else if (row.PowerKw != null && row.CosPhi != null)
            {
                double fromPower = row.PowerKw.Value * 1000.0 / ((phases == 3 ? Math.Sqrt(3.0) : 1.0) * voltage * row.CosPhi.Value);
                if (row.CurrentA == null) row.CurrentA = fromPower;
                else if (Math.Abs(row.CurrentA.Value - fromPower) > 0.05 * Math.Max(row.CurrentA.Value, fromPower))
                    row.Warnings.Add($"заданный ток {Num(row.CurrentA.Value)} А не соответствует мощности (расчёт даёт {Num(Math.Round(fromPower, 1))} А)");
            }

            row.DropPct = drop;
            if (needDrop && phases != 0 && row.CurrentA != null && row.CosPhi != null)
            {
                if (section <= 0) row.Warnings.Add($"ΔU не рассчитана: {mark.Problem ?? "сечение не задано"}");
                else if (row.LengthM == null) row.Warnings.Add("ΔU не рассчитана: длина не задана");
                else
                {
                    bool? aluminium = CableMark.MaterialFromWord(Text(g, "material")) ?? mark.Aluminium;
                    if (aluminium == null) row.Warnings.Add("материал жил не определён по марке, принята медь");
                    double rho = aluminium == true ? profile.RhoAlOhmMm2PerM : profile.RhoCuOhmMm2PerM;
                    row.DropPct = EngineeringCalcProfile.ComputeVoltageDrop(
                        row.CurrentA.Value, row.LengthM.Value, section * mark.Parallel, voltage, phases, row.CosPhi.Value, rho).DeltaUPct;
                    if (row.DropPct > profile.DefaultMaxDropPct)
                        row.Warnings.Add($"ΔU = {Num(Math.Round(row.DropPct.Value, 2))} % больше допустимых {Num(profile.DefaultMaxDropPct)} %");
                }
            }

            var missing = new List<string>();
            if (row.Cable.Length == 0) missing.Add("марка кабеля");
            if (row.LengthM == null) missing.Add("длина");
            if (row.PowerKw == null) missing.Add("мощность");
            if (missing.Count > 0) row.Warnings.Add($"не задано: {string.Join(", ", missing)} (в таблице прочерк)");
            return row;
        }

        private int ReadPhases(JObject g, CableMark mark)
        {
            JToken tok = Present(g, "phases");
            if (tok != null)
            {
                Match m = Regex.Match(tok.ToString().Trim(), @"^([13])(?:\s*(?:ф|ph|p|фаз)\S*)?$", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
                if (m.Success) return m.Groups[1].Value == "3" ? 3 : 1;
                Warnings.Add($"phases = '{tok}' не прочитано (нужно 1 или 3)");
            }
            return mark.Phases;
        }

        /// <summary>First present key as a positive number; the unit in the text must be the expected one.</summary>
        private double? Positive(JObject g, string units, params string[] keys)
        {
            JToken tok = Present(g, keys);
            if (tok == null) return null;
            double value;
            if (tok.Type == JTokenType.Integer || tok.Type == JTokenType.Float)
            {
                value = tok.Value<double>();
            }
            else
            {
                string s = tok.ToString().Trim();
                if (units.Length > 0) s = Regex.Replace(s, $@"\s*(?:{units})\.?$", "", RegexOptions.IgnoreCase | RegexOptions.CultureInvariant);
                s = Regex.Replace(s, @"(?<=\d)[\s\u00A0\u202F](?=\d{3}(?:\D|$))", "");
                // "1,250" may be 1.25 or 1250.
                bool ambiguous = Regex.IsMatch(s, @"^[1-9]\d{0,2},\d{3}$", RegexOptions.CultureInvariant);
                if (ambiguous || !double.TryParse(s.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out value)) value = double.NaN;
            }
            if (value > 0.0 && !double.IsInfinity(value)) return value;
            Warnings.Add($"{keys[0]} = '{tok}' не прочитано как положительное число");
            return null;
        }

        private static JToken Present(JObject g, params string[] keys)
        {
            foreach (string key in keys)
            {
                JToken tok = g[key];
                if (tok == null || tok.Type == JTokenType.Null) continue;
                string s = tok.ToString().Trim();
                if (s.Length == 0 || s == "-" || s == "–" || s == "—") continue;
                return tok;
            }
            return null;
        }

        private static string Text(JObject g, params string[] keys)
        {
            return Present(g, keys)?.ToString().Trim() ?? "";
        }

        private static string Num(double v) => v.ToString("0.####", CultureInfo.InvariantCulture).Replace('.', ',');
    }
}
