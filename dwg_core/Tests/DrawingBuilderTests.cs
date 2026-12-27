using System;
using System.IO;
using System.Linq;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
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

        /// <summary>
        /// The program chooses the scale or changes it: the texts must still be 2.5 mm high on paper, the smallest
        /// height for these drawings in ГОСТ 2.304-81.
        /// </summary>
        internal static void CheckPaperText(string dir, Action<bool, string> check)
        {
            JObject P(string json) => JObject.Parse(json.Replace('\'', '"'));
            const string walls = "{'walls':[{'from':[0,0],'to':[W,0],'thickness':380},{'from':[W,0],'to':[W,9000],'thickness':380}]," +
                "'openings':[{'type':'window','wall':0,'offset':2000,'width':1800,'mark':'ОК-1'}],'rooms':[{'num':'1','name':'Зал','rect':[300,300,5000,6000]}],'build_explication':true}";
            const string nodes = "{'col_spacing':60,'row_spacing':44,'nodes':[{'id':'QF1','symbol':'EOM_BREAKER','label':'QF1','params':'C25','col':0,'row':0}," +
                "{'id':'L1','symbol':'EOM_LUMINAIRE','label':'L1','params':'LED','col':COL,'row':1}],'connections':[{'from':'QF1','to':'L1'}]}";
            var cases = new (string Name, string Scale, string Key, string Body, double View)[]
            {
                // 18000 / 50 = 360 mm and a frame of 395 mm: the truss keeps 1:50 below its table.
                ("truss", "1:50", "steel_truss", "{'span_mm':18000,'height_mm':2000}", 50),
                ("truss_auto", null, "steel_truss", "{'span_mm':36000,'height_mm':3000}", 0),
                // (3000 + 6000) / 20 = 450 mm does not fit in 395 mm.
                ("slab", "1:20", "reinforcement", "{'mode':'slab','width_mm':3000,'height_mm':200,'length_mm':6000,'top_bars':{'diameter':10,'step_mm':200},'bottom_bars':{'diameter':12,'step_mm':200}}", 0),
                ("beam", null, "reinforcement", "{'mode':'beam','width_mm':400,'height_mm':600,'length_mm':6000}", 0),
                ("plan", null, "plan_elements", walls.Replace("W", "12000"), 0),
                ("plan_long", "1:50", "plan_elements", walls.Replace("W", "40000"), 0),
                ("node", null, "detail_assembly", "{'layers':[{'name':'Плита','thickness_mm':220,'hatch':'REINFORCED_CONCRETE'},{'name':'Минвата','thickness_mm':150,'hatch':'INSULATION'}]}", 0),
                ("facade", null, "detail_assembly", "{'kind':'facade'}", 0),
                ("cabinet", null, "equipment_view", "{'name':'ШР-1','width_mm':800,'height_mm':2000,'compartments':[{'label':'Вводной автоматический выключатель QF1 100А с независимым расцепителем','type':'ВА47-100','qty':1}]}", 0),
                ("axo", null, "axonometric", "{'risers':[{'id':'Ст1','x':0,'y':0,'z_start':0,'z_end':6600,'diameter':'Ø50','floors':[0,3300,6600]}],'nodes':[{'id':'N1','x':2000,'y':0,'z':0,'symbol':'OV_VALVE','label':'КШ1'}],'pipes':[{'from':'Ст1_bot','to':'N1','diameter':'Ø50'}]}", 0),
                ("road", null, "road_corridor", "{'name':'Дорога','centerline':[[0,0],[65000,0],[115000,42000]],'curve_radius':18000,'lanes':2,'lane_width':3500}", 0),
                ("scheme", null, "schematic", nodes.Replace("COL", "2"), 1),
                ("scheme_wide", null, "schematic", nodes.Replace("COL", "8"), 1), // 480 mm: the sheet grows, not the texts shrink
                ("profile", null, "profile", "{'h_scale':'1:500','v_scale':'1:100','stations':[{'well':'К-1','chainage_m':0,'ground_elev':144.2,'pipe_elev':142.3},{'well':'К-2','chainage_m':250,'ground_elev':143.6,'pipe_elev':141.7}]}", 1)
            };
            foreach (var c in cases)
            {
                var req = new JObject { [c.Key] = P(c.Body), ["gost_sheet"] = new JObject { ["name"] = "S" } };
                if (c.View != 1) req["gost_sheet"]["format"] = "A3";
                if (c.Scale != null) req["scale"] = c.Scale;
                var r = Build(dir, "paper_" + c.Name, req);
                var doc = DwgHelpers.LoadDocument(r.Value<string>("output_path"), new System.Collections.Generic.List<string>());
                var sheet = doc.Layouts.First(l => l.IsPaperSpace && l.AssociatedBlock.Entities.OfType<Viewport>().Any(v => !v.RepresentsPaper)).AssociatedBlock.Entities;
                var view = sheet.OfType<Viewport>().First(v => !v.RepresentsPaper);
                double scale = view.ViewHeight / view.Height;
                var model = doc.ModelSpace.Entities;
                var heights = model.OfType<TextEntity>().Select(t => (t.Value, t.Height))
                    .Concat(model.OfType<MText>().Select(t => (DwgHelpers.GetMTextPlain(t), t.Height)))
                    .Concat(model.OfType<Insert>().SelectMany(i => i.Attributes).Select(a => (a.Tag + " " + a.Value, a.Height)))
                    .Concat(model.OfType<Dimension>().Select(d => ("размер", d.Style.TextHeight * (d.Style.ScaleFactor > 0 ? d.Style.ScaleFactor : 1.0)))).ToList();
                check(heights.Count > 0, c.Name + ": no texts");
                var low = heights.OrderBy(h => h.Item2).First();
                check(low.Item2 / scale > 2.5 - 1e-3, $"{c.Name}: «{low.Item1}» is {low.Item2 / scale:0.00} mm high on paper at 1:{scale}");
                check(c.View == 0 || Math.Abs(scale - c.View) < 1e-6, $"{c.Name}: the view is 1:{scale}");
                if (c.Scale != null && c.View == 0)
                    check(r["builder_warnings"]?.ToString().Contains("не помещается") == true, c.Name + ": the change of the scale is not reported");

                foreach (var table in sheet.OfType<ACadSharp.Entities.TableEntity>())
                {
                    double w = table.Columns.Sum(x => x.Width), h = table.Rows.Sum(x => x.Height);
                    bool apart = view.Center.X + view.Width / 2 <= table.InsertPoint.X + 1e-6 || view.Center.X - view.Width / 2 >= table.InsertPoint.X + w - 1e-6 ||
                                 view.Center.Y + view.Height / 2 <= table.InsertPoint.Y - h + 1e-6 || view.Center.Y - view.Height / 2 >= table.InsertPoint.Y - 1e-6;
                    check(apart, c.Name + ": the view covers a table");
                }
            }
        }

        internal static void CheckTruss(string dir, Action<bool, string> check)
        {
            // Every member has its mirror image about midspan, for the default web and for an odd number of panels.
            foreach (var (bracing, panels) in new[] { ("warren_v", 0), ("warren_v", 9), ("warren", 7), ("pratt", 7), ("howe", 0) })
            {
                var truss = new JObject { ["span_mm"] = 18000, ["height_mm"] = 2000, ["bracing"] = bracing, ["gusset_plates"] = false };
                if (panels > 0) truss["panels"] = panels;
                var r = Build(dir, "truss_sym", new JObject { ["scale"] = "1:50", ["steel_truss"] = truss });
                var doc = DwgHelpers.LoadDocument(r.Value<string>("output_path"), new System.Collections.Generic.List<string>());
                check(r["builder_warnings"]?.ToString().Contains("не помещается") != true, "Truss: a sheet is mentioned in a drawing without one");
                var centres = doc.ModelSpace.Entities.OfType<LwPolyline>().Where(p => p.Layer.Name == "КМ_Стержни" && p.Vertices.Count == 4)
                    .Select(p => p.Vertices.Select(v => v.Location).ToList()).ToList();
                bool Same(System.Collections.Generic.List<CSMath.XY> a, System.Collections.Generic.List<CSMath.XY> b) =>
                    a.All(p => b.Any(q => Math.Abs(18000 - p.X - q.X) < 0.01 && Math.Abs(p.Y - q.Y) < 0.01));
                check(centres.Count > 20 && centres.All(a => centres.Any(b => Same(a, b))), $"Truss {bracing} {panels}: the web is not symmetric");
            }

            // ГОСТ 30245-2003, tables 1 and 2: mass of 1 m, kg.
            foreach (var (tube, mass) in new[] { ("80х80х3", 7.07), ("100х100х4", 11.73), ("120х120х5", 17.55), ("140х140х5", 20.69), ("140х100х4", 14.25), ("200х200х8", 46.51), ("300х300х12", 103.7) })
                check(Math.Abs(RoadAndTrussGenerator.EstimateProfileKgPerM("Гнз " + tube, 0) / mass - 1) < 0.004, "Tube " + tube + ": " + RoadAndTrussGenerator.EstimateProfileKgPerM("Гнз " + tube, 0));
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
