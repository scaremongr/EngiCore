using System;
using System.IO;
using System.Linq;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    /// <summary>Scripts, sheets, takeoff and score: what was asked is drawn, what is not is said.</summary>
    internal static class DrawingBuilderTests
    {
        private static JObject Build(string dir, string name, JObject req)
        {
            req["output_path"] = Path.Combine(dir, name + ".dxf");
            return DwgBuilder.BuildDrawing(req);
        }

        private static JObject Script(string dir, string code) =>
            Build(dir, "script_" + Guid.NewGuid().ToString("N").Substring(0, 8), new JObject { ["scale"] = "1:1", ["cad_script"] = code });

        internal static void CheckScript(string dir, Action<bool, string> check)
        {
            foreach (var bad in new[]
            {
                "cad.line(0,0,100);", "cad.circle(0,0,'abc');", "let p={}; cad.line(0,0,p.w,1);", "cad.polygon(null);", "cad.rect(0,0,1/0,5);",
                "let i=cad.circle(10,0,2); cad.arrayPolar(i,0,0,4);", "let i=cad.circle(10,0,2); cad.offset(i,3);", "cad.line([0,0],[5]);"
            })
            {
                var r = Script(dir, bad);
                check(!string.IsNullOrEmpty(r.Value<string>("script_error")), "Script: no error for " + bad);
            }
            foreach (var good in new[]
            {
                "cad.line([0,0],[5,5]); cad.circle([1,1],2); cad.rect(0,0,'12,5',5);",
                "let i=cad.line(0,0,5,5); cad.mirror(i,[0,0],[0,9]); cad.mirror(i,0,0,0,9,true); cad.move([],1,1);",
                "cad.text(0,0,'A'); cad.text(0,9,'B',5,{layer:'T'}); cad.leader(0,0,5,5,'x'); cad.dim(0,0,9,0); cad.dimChain([[0,0],[5,0],[9,0]],-8);",
                "cad.fillet([[0,0],[9,0],[9,9]],2); cad.fillet([0,20],[9,20],[9,29],2); cad.hatch([[0,0],[9,0],[9,9]],'ANSI31',1,45); cad.scaleEnt(cad.circle(0,0,1),0,0,[2,2]);"
            })
            {
                var r = Script(dir, good);
                check(string.IsNullOrEmpty(r.Value<string>("script_error")), "Script: " + r.Value<string>("script_error") + " in " + good);
            }
        }

        internal static void CheckSheets(string dir, Action<bool, string> check)
        {
            JObject Rect(double w, double h) => new JObject { ["type"] = "rect", ["pos"] = new JArray(0, 0), ["width"] = w, ["height"] = h };
            var kept = Build(dir, "sheet_scale", new JObject { ["scale"] = "1:10", ["entities"] = new JArray(Rect(1000, 1000)), ["gost_sheet"] = new JObject { ["name"] = "S", ["format"] = "A3" } });
            var doc = DwgHelpers.LoadDocument(kept.Value<string>("output_path"), new System.Collections.Generic.List<string>());
            var view = doc.Layouts.Where(l => l.IsPaperSpace).SelectMany(l => l.AssociatedBlock.Entities).OfType<Viewport>().First(v => !v.RepresentsPaper);
            check(Math.Abs(view.ViewHeight / view.Height - 10) < 1e-6, "Sheet: the view is not at the scale of the drawing");

            var big = Build(dir, "sheet_big", new JObject { ["scale"] = "1:10", ["entities"] = new JArray(Rect(20000, 9000)), ["gost_sheet"] = new JObject { ["name"] = "S", ["format"] = "A3" } });
            check(big["builder_warnings"].ToString().Contains("не помещается"), "Sheet: a drawing that does not fit is not reported");

            // A 120 mm slab is 120 mm, 1000 mm wide with cover 20 and step 200: ceil(960 / 200) + 1 = 6 bars.
            var slab = Build(dir, "slab", new JObject
            {
                ["scale"] = "1:20",
                ["reinforcement"] = new JObject
                {
                    ["mode"] = "slab", ["width_mm"] = 1000, ["height_mm"] = 120, ["length_mm"] = 3000, ["cover_mm"] = 20,
                    ["top_bars"] = new JObject { ["diameter"] = 6, ["step_mm"] = 200 }, ["bottom_bars"] = new JObject { ["diameter"] = 10, ["count"] = 5 }
                }
            });
            doc = DwgHelpers.LoadDocument(slab.Value<string>("output_path"), new System.Collections.Generic.List<string>());
            var texts = string.Join("|", doc.ModelSpace.Entities.OfType<MText>().Select(DwgHelpers.GetMTextPlain).Concat(doc.ModelSpace.Entities.OfType<TextEntity>().Select(t => t.Value)));
            check(texts.Contains("6Ø6") && texts.Contains("5Ø10"), "Slab: bars " + texts);
            check(doc.ModelSpace.Entities.OfType<DimensionLinear>().Any(d => Math.Abs(d.Measurement - 120) < 1e-6), "Slab: the thickness is not 120");
            check(slab["assumptions"].ToString().Contains("B25"), "Slab: the concrete class is not listed as an assumption");
        }

        internal static void CheckTakeoffAndScore(string dir, Action<bool, string> check)
        {
            JObject Line(double x, double y, double z, string layer) => new JObject
            { ["type"] = "line", ["p1"] = new JArray(0, 0, 0), ["p2"] = new JArray(x, y, z), ["layer"] = layer };
            var r = Build(dir, "riser", new JObject { ["scale"] = "1:50", ["entities"] = new JArray(Line(3000, 0, 4000, "PIPE"), Line(0, 5, 0, "SHORT")) });
            var boq = BoqTakeoffEngine.ExtractBoqTakeoff(new JObject { ["file_path"] = r.Value<string>("output_path") });
            JToken Net(string layer) => boq["linear_networks"].First(n => n.Value<string>("layer") == layer);
            check(Math.Abs(Net("PIPE").Value<double>("raw_length_m") - 5.0) < 1e-9, "Takeoff: a 3-4-5 pipe is " + Net("PIPE"));
            check(Net("SHORT").Value<int>("segments_count") == 1, "Takeoff: a 5 mm line is lost");

            JObject Dim(string text) => new JObject
            { ["type"] = "dimension", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(3000, 0), ["offset"] = -500, ["text"] = text };
            JToken False(string text) => Build(dir, "dim", new JObject { ["scale"] = "1:50", ["entities"] = new JArray(Dim(text)) })["quality_report"]["false_dimensions"];
            check(False("300").Value<int>() == 1, "Score: 300 on a length of 3000 is accepted");
            foreach (var fine in new[] { "3000", "3 000", "3,000", "3000 мм", "L", "<>" })
                check(False(fine).Value<int>() == 0, "Score: a correct dimension is rejected: " + fine);
        }
    }
}
