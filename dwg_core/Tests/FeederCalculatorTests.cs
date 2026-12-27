using System;
using System.IO;
using System.Linq;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class FeederCalculatorTests
    {
        public static void CheckCableMarks(Action<bool, string> check)
        {
            void Mark(string text, int parallel, int cores, double section, bool? aluminium)
            {
                var m = CableMark.Parse(text);
                check(m.Parallel == parallel && m.Cores == cores && Math.Abs(m.SectionMm2 - section) < 1e-9 && m.Aluminium == aluminium,
                    $"Cable '{text}': {m.Parallel} x {m.Cores} x {m.SectionMm2}, Al={m.Aluminium}, {m.Problem}");
            }

            Mark("ВВГнг(А)-LS 5×2,5", 1, 5, 2.5, false);
            Mark("ВВГнг(А)-LSLTx 3х1,5", 1, 3, 1.5, false);
            Mark("NYM-J 5G2.5", 1, 5, 2.5, false);
            Mark("КГ3*4", 1, 3, 4, false);
            Mark("АВВГ 4х95", 1, 4, 95, true);
            Mark("АсВВГнг(А)-LS 5х16", 1, 5, 16, true);
            Mark("AВБбШв 4x50", 1, 4, 50, true); // Latin A
            Mark("АПвПу 3х(1х95)", 1, 3, 95, true);
            Mark("СИП-2 3х35+1х54,6", 1, 4, 35, true);
            Mark("NAYY-J 4x150", 1, 4, 150, true);
            Mark("ВВГнг 3х50+1х25", 1, 4, 50, false);
            Mark("ВВГнг(А)-LS 2х(4х95)", 2, 4, 95, false);
            Mark("2(АВБШв 4х185)", 2, 4, 185, true);
            Mark("2хВВГ 4х95", 2, 4, 95, false);
            Mark("5(ПуГВ 1х25)", 1, 5, 25, false);
            Mark("ВВГнг 2х4х95", 2, 4, 95, false);
            Mark("3х2,5 мм2", 1, 3, 2.5, null);
            check(CableMark.Parse("ВВГнг 5х10").Phases == 3 && CableMark.Parse("ВВГ 3х10").Phases == 1 && CableMark.Parse("ПуГВ 1х25").Phases == 0,
                "Phases by the number of conductors");
            foreach (string bad in new[] { "", "ВВГнг", "ВВГ 3х2,5 / 5х4", "ВВГ 3х2,55" })
            {
                var m = CableMark.Parse(bad);
                check(m.SectionMm2 == 0 && !string.IsNullOrEmpty(m.Problem), $"Cable '{bad}' must not be read as {m.SectionMm2}");
            }
        }

        public static void CheckFeederRows(Action<bool, string> check)
        {
            var profile = EngineeringCalcProfile.Resolve(null); // 400/230 V, as in the C++ registry
            FeederRow Row(JObject g) => FeederRow.Calculate(g, profile);
            void Near(double? actual, double expected, string what) =>
                check(actual != null && Math.Abs(actual.Value - expected) <= 5e-4 * expected, $"{what}: {actual} instead of {expected}");

            // I = 7500/(sqrt3*400*0.85) = 12.736 A; dU = sqrt3*I*0.0175*20/4*0.85 = 1.6406 V = 0.4102 %
            var r = Row(JObject.Parse("{cable:'ВВГнг(А)-LS 5х4',length_m:20,power_kw:7.5,cos_phi:0.85}"));
            Near(r.CurrentA, 12.736, "three-phase current");
            Near(r.DropPct, 0.41016, "three-phase drop");
            check(r.Warnings.Count == 0, string.Join("; ", r.Warnings));

            // Single-phase: I = 3500/(230*0.9) = 16.908 A; dU = 2*I*0.0282*30/6*0.9/230 = 1.8658 %
            r = Row(JObject.Parse("{cable:'АВВГ 3х6',length_m:'30 м',power_kw:'3,5 кВт',cos_phi:'0,9'}"));
            Near(r.CurrentA, 16.908, "single-phase current");
            Near(r.DropPct, 1.8658, "aluminium drop");

            // Two parallel cables halve the drop.
            var one = Row(JObject.Parse("{cable:'ВВГ 4х95',length_m:100,current_a:300,cos_phi:0.9}"));
            var two = Row(JObject.Parse("{cable:'ВВГ 2х(4х95)',length_m:100,current_a:300,cos_phi:0.9}"));
            Near(two.DropPct, one.DropPct.Value / 2, "parallel cables");

            // Nothing is invented for an empty row.
            r = Row(JObject.Parse("{group:'Гр.1'}"));
            check(r.Cable == "" && r.LengthM == null && r.PowerKw == null && r.CosPhi == null && r.CurrentA == null && r.DropPct == null && r.Warnings.Count > 0,
                "An empty group must stay empty and be reported");

            // Assumed cos, wrong cos, unreadable numbers, unknown phases, contradiction with the given current.
            r = Row(JObject.Parse("{cable:'ВВГ 3х2,5',length_m:10,power_kw:2}"));
            check(r.CosPhi == 0.85 && r.Warnings.Any(w => w.Contains("принят 0,85")), "Assumed cos must be reported");
            r = Row(JObject.Parse("{cable:'ВВГ 3х2,5',length_m:10,power_kw:2,cos_phi:95}"));
            check(r.CosPhi == null && r.CurrentA == null && r.Warnings.Count > 0, "cos 95 must not be clamped");
            r = Row(JObject.Parse("{cable:'ВВГ 3х2,5',length_m:'по месту',power_kw:2,cos_phi:0.9}"));
            check(r.LengthM == null && r.DropPct == null && r.CurrentA != null, "Unreadable length must not become a default");
            r = Row(JObject.Parse("{cable:'ПуГВ 1х25',length_m:10,power_kw:20,cos_phi:0.9}"));
            check(r.CurrentA == null && r.Warnings.Any(w => w.Contains("число фаз")), "Unknown phases must be reported");
            r = Row(JObject.Parse("{cable:'ВВГ 5х2,5',length_m:10,power_kw:7.5,cos_phi:0.85,current_a:32}"));
            check(r.CurrentA == 32 && r.Warnings.Any(w => w.Contains("не соответствует мощности")), "Contradictory current must be reported");
            r = Row(JObject.Parse("{cable:'ВВГ 5х2,5',length_m:500,power_kw:7.5,cos_phi:0.85}"));
            check(r.Warnings.Any(w => w.Contains("больше допустимых")), "Excessive drop must be reported");
        }

        public static void CheckFeederTableDrawing(string dir, Action<bool, string> check)
        {
            string path = Path.Combine(dir, "feeder_table_missing_data.dwg");
            var res = DwgBuilder.BuildDrawing(JObject.Parse(@"{
                schematic: {
                    nodes: [{id:'QF1',symbol:'EOM_BREAKER',label:'QF1',pos:[0,100]},{id:'QF2',symbol:'EOM_BREAKER',label:'QF2',pos:[60,100]}],
                    groups: [{node_id:'QF1',group:'Гр.1',cable:'ВВГнг(А)-LS 5G4',length_m:20,power_kw:7.5,cos_phi:0.85,consumer:'Вентиляция'},
                             {node_id:'QF2',group:'Гр.2'}]
                } }").With("output_path", path));
            var warnings = res["builder_warnings"] as JArray;
            check(warnings != null && warnings.Any(w => w.ToString().Contains("Гр.2")), "Missing feeder data must reach builder_warnings");
            var texts = DwgHelpers.LoadDocument(path, new System.Collections.Generic.List<string>()).ModelSpace.Entities
                .OfType<ACadSharp.Entities.MText>().Select(t => t.Value).ToList();
            check(texts.Contains("12,7") && texts.Contains("0,41"), "Feeder table must show the calculated current and drop");
            check(texts.Count(t => t == "—") == 7, $"Seven empty cells expected, got {texts.Count(t => t == "—")}");
        }

        private static JObject With(this JObject o, string key, JToken value)
        {
            o[key] = value;
            return o;
        }
    }
}
