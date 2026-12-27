using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using ACadSharp.Types.Units;
using AiDwgCore.Core;
using AiDwgCore.Diff;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    /// <summary>Regressions found on the public v1.0.0 build: false "identical", wrong take-off, package escape.</summary>
    internal static class Stabilization101Tests
    {
        /// <summary>Runs every check and reports all failures at once.</summary>
        public static void Run(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "v101_" + Guid.NewGuid().ToString("N"))).FullName;
            var failures = new List<string>();
            foreach (var test in new Action<string, Action<bool, string>>[]
                     {
                         DiffHonoursDrawingUnits, DiffReadsShortDxf, DiffReportsSheetChanges, TakeoffHonoursDrawingUnits,
                         TakeoffCountsBlockArrays, HatchAreaIsExact, PackageStaysInsideItsFolder
                     })
            {
                try
                {
                    test(dir, (ok, message) => { if (!ok) failures.Add(test.Method.Name + ": " + message); });
                }
                catch (Exception ex)
                {
                    failures.Add(test.Method.Name + ": " + ex.GetType().Name + ": " + ex.Message);
                }
            }
            check(failures.Count == 0, "v1.0.1 regressions:\n  " + string.Join("\n  ", failures));
        }

        private static string Save(string dir, string name, UnitsType units, Action<CadDocument> fill)
        {
            var doc = new CadDocument();
            doc.Header.InsUnits = units;
            fill(doc);
            string path = Path.Combine(dir, name + ".dwg");
            DwgHelpers.SaveDocument(doc, path);
            return path;
        }

        private static Line Segment(double x1, double y1, double x2, double y2) =>
            new Line(new XYZ(x1, y1, 0), new XYZ(x2, y2, 0));

        private static JObject Diff(string a, string b, double? tolerance = null)
        {
            var req = new JObject { ["file_old"] = a, ["file_new"] = b, ["render_diff_png"] = false };
            if (tolerance.HasValue) req["tolerance"] = tolerance.Value;
            return DwgDiffer.DiffDrawings(req);
        }

        private static void DiffHonoursDrawingUnits(string dir, Action<bool, string> check)
        {
            foreach (var (units, perMetre) in new[] { (UnitsType.Meters, 1.0), (UnitsType.Centimeters, 100.0), (UnitsType.Millimeters, 1000.0) })
            {
                string Pipes(string name, double shiftM) => Save(dir, "units_" + units + name, units, doc =>
                {
                    doc.ModelSpace.Entities.Add(Segment(0, shiftM * perMetre, 100 * perMetre, shiftM * perMetre));
                    doc.ModelSpace.Entities.Add(Segment(0, 50 * perMetre, 100 * perMetre, 50 * perMetre));
                });
                string old = Pipes("_old", 0), moved = Pipes("_moved", 1.5), noise = Pipes("_noise", 0.001);

                var d = Diff(old, moved);
                check(!d.Value<bool>("identical") && d.Value<int>("geometric_changes_count") == 1,
                    $"{units}: a pipe moved by 1.5 m must be reported: {d["identical"]}/{d["geometric_changes_count"]}");
                check(d["changes"].ToString().Contains("1500"), $"{units}: the shift must be given in mm: {d["changes"]}");
                check(Diff(old, noise).Value<bool>("identical"), $"{units}: 1 mm is inside the 2 mm tolerance");
                check(!Diff(old, noise, 0.5).Value<bool>("identical"), $"{units}: 1 mm is outside a 0.5 mm tolerance");
            }

            string mm = Save(dir, "scale_mm", UnitsType.Millimeters, doc => doc.ModelSpace.Entities.Add(Segment(0, 0, 100, 0)));
            string m = Save(dir, "scale_m", UnitsType.Meters, doc => doc.ModelSpace.Entities.Add(Segment(0, 0, 100, 0)));
            var u = Diff(mm, m);
            check(!u.Value<bool>("identical") && u.Value<bool?>("units_changed") == true,
                "100 mm and 100 m lines are not identical: " + u["identical"]);
        }

        private static void DiffReadsShortDxf(string dir, Action<bool, string> check)
        {
            // Scripts, GIS and CAM exports: entities only, no class markers, any version in the header or none at all.
            foreach (string version in new[] { "AC1009", "AC1015", "AC1027", null })
            {
                string Write(string name, string x2)
                {
                    string path = Path.Combine(dir, name);
                    var header = version == null
                        ? new string[0]
                        : new[] { "0", "SECTION", "2", "HEADER", "9", "$ACADVER", "1", version, "9", "$INSUNITS", "70", "6", "0", "ENDSEC" };
                    File.WriteAllText(path, string.Join("\n", header.Concat(new[]
                    {
                        "0", "SECTION", "2", "ENTITIES", "0", "LINE", "8", "0", "10", "0.0", "20", "0.0", "30", "0.0",
                        "11", x2, "21", "0.0", "31", "0.0", "0", "ENDSEC", "0", "EOF", ""
                    })));
                    return path;
                }
                string old = Write("short_old.dxf", "6.0");
                var diff = Diff(old, Write("short_new.dxf", version == null ? "506.0" : "6.5"));
                check(diff["identical"]?.Type == JTokenType.Boolean && !diff.Value<bool>("identical"),
                    (version ?? "no header") + ": a line longer by 0.5 m must be reported");
                check(Diff(old, Write("short_same.dxf", "6.0")).Value<bool>("identical"), (version ?? "no header") + ": equal files");
            }
        }

        private static void DiffReportsSheetChanges(string dir, Action<bool, string> check)
        {
            string Sheet(string name, Action<BlockRecord> extra = null, Action<CadDocument> docExtra = null) =>
                Save(dir, "sheet_" + name, UnitsType.Millimeters, doc =>
                {
                    doc.ModelSpace.Entities.Add(Segment(0, 0, 1000, 0));
                    doc.PaperSpace.Entities.Add(Segment(0, 0, 100, 0));
                    doc.PaperSpace.Entities.Add(new TextEntity { InsertPoint = new XYZ(10, 10, 0), Height = 5, Value = "NOTE 1" });
                    extra?.Invoke(doc.PaperSpace);
                    docExtra?.Invoke(doc);
                });
            string baseline = Sheet("base");

            check(Diff(baseline, Sheet("copy")).Value<bool>("identical"), "equal sheets must stay identical");

            var added = Diff(baseline, Sheet("added", ps =>
            {
                ps.Entities.Add(Segment(0, 50, 300, 50));
                ps.Entities.Add(new TextEntity { InsertPoint = new XYZ(20, 60, 0), Height = 5, Value = "NOTE 5 ADDED" });
            }));
            check(!added.Value<bool>("identical") && added.Value<int>("paper_space_changes_count") == 2,
                $"line and note added to the sheet: {added["identical"]}/{added["paper_space_changes_count"]}");
            check(added["added_texts"].ToString().Contains("NOTE 5 ADDED"), "the added sheet note must be listed");

            var removed = Diff(Sheet("added2", ps => ps.Entities.Add(Segment(0, 50, 300, 50))), baseline);
            check(!removed.Value<bool>("identical") && removed["paper_space_changes"].ToString().Contains("deleted"),
                "a line removed from the sheet: " + removed["paper_space_changes"]);

            string movedFile = Save(dir, "sheet_moved", UnitsType.Millimeters, doc =>
            {
                doc.ModelSpace.Entities.Add(Segment(0, 0, 1000, 0));
                doc.PaperSpace.Entities.Add(Segment(0, 1.5, 100, 1.5));
                doc.PaperSpace.Entities.Add(new TextEntity { InsertPoint = new XYZ(10, 10, 0), Height = 5, Value = "NOTE 1" });
            });
            check(!Diff(baseline, movedFile).Value<bool>("identical"), "1.5 mm is a visible move on a sheet");

            var sheets = Diff(baseline, Sheet("new_layout", null, doc =>
            {
                var layout = new ACadSharp.Objects.Layout("EXTRA");
                doc.Layouts.Add(layout);
                layout.AssociatedBlock.Entities.Add(Segment(0, 0, 50, 50));
            }));
            check(!sheets.Value<bool>("identical") && sheets["paper_space_changes"].ToString().Contains("EXTRA"),
                "a new sheet must be reported: " + sheets["paper_space_changes"]);
        }

        private static JObject Boq(string path, Action<JObject> tune = null)
        {
            var req = new JObject { ["file_path"] = path };
            tune?.Invoke(req);
            return BoqTakeoffEngine.ExtractBoqTakeoff(req);
        }

        private static void TakeoffHonoursDrawingUnits(string dir, Action<bool, string> check)
        {
            foreach (var (units, perMetre) in new[]
                     { (UnitsType.Meters, 1.0), (UnitsType.Millimeters, 1000.0), (UnitsType.Unitless, 1000.0), (UnitsType.Feet, 1 / 0.3048) })
            {
                string path = Save(dir, "boq_" + units, units, doc =>
                {
                    var layer = new Layer("PIPE");
                    doc.Layers.Add(layer);
                    doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(100 * perMetre, 0, 0)) { Layer = layer });
                    doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 5 * perMetre, 0), new XYZ(8 * perMetre, 5 * perMetre, 0)));
                });
                var lengths = (JArray)Boq(path)["linear_networks"];
                double Raw(string layer) => lengths.OfType<JObject>().Where(o => o.Value<string>("layer") == layer)
                    .Sum(o => o.Value<double?>("raw_length_m") ?? 0);
                check(Math.Abs(Raw("PIPE") - 100) < 0.01 && Math.Abs(Raw("0") - 8) < 0.01,
                    $"{units}: expected 100 m and 8 m, got {Raw("PIPE")} and {Raw("0")}");
            }

            string metres = Path.Combine(dir, "boq_" + UnitsType.Meters + ".dwg");
            check(Math.Abs(Boq(metres, r => r["units"] = "mm").Value<double>("total_linear_length_m") -
                           Boq(metres).Value<double>("total_linear_length_m") / 1000) < 0.02,
                "an explicit units argument must still win");
        }

        private static void TakeoffCountsBlockArrays(string dir, Action<bool, string> check)
        {
            string path = Save(dir, "array", UnitsType.Millimeters, doc =>
            {
                var socket = new BlockRecord("SOCKET");
                socket.Entities.Add(new Circle { Center = XYZ.Zero, Radius = 50 });
                doc.BlockRecords.Add(socket);
                doc.ModelSpace.Entities.Add(new Insert(socket) { RowCount = 5, RowSpacing = 500, ColumnCount = 10, ColumnSpacing = 500 });
                doc.ModelSpace.Entities.Add(new Insert(socket) { InsertPoint = new XYZ(20000, 0, 0) });
            });
            check(Boq(path).Value<int>("equipment_total_units") == 51, "5x10 array plus one socket: " + Boq(path)["equipment_total_units"]);

            var blocks = (JArray)DwgInspector.Inspect(new JObject { ["file_path"] = path })["blocks"];
            var row = blocks.OfType<JObject>().Single(b => b.Value<string>("name") == "SOCKET");
            check(row.Value<int>("count") == 51 && ((JArray)row["insert_handles"]).Count == 2, "inspect must count array cells: " + row);
        }

        private static Hatch Region(params Hatch.BoundaryPath.Edge[] edges)
        {
            var hatch = new Hatch { IsSolid = true, Pattern = HatchPattern.Solid };
            var path = new Hatch.BoundaryPath();
            foreach (var edge in edges) path.Edges.Add(edge);
            hatch.Paths.Add(path);
            return hatch;
        }

        private static void HatchAreaIsExact(string dir, Action<bool, string> check)
        {
            var corner = new[] { (0, 0), (10000, 0), (10000, 2000), (2000, 2000), (2000, 10000), (0, 10000) };
            string path = Save(dir, "hatch", UnitsType.Millimeters, doc =>
            {
                var l = new Layer("FLOOR_L");
                var c = new Layer("FLOOR_C");
                doc.Layers.Add(l);
                doc.Layers.Add(c);
                var polygon = Region(new Hatch.BoundaryPath.Polyline(corner.Select(p => new XYZ(p.Item1, p.Item2, 0))) { IsClosed = true });
                polygon.Layer = l;
                var disc = Region(new Hatch.BoundaryPath.Arc
                {
                    Center = new XY(50000, 0), Radius = 1000, StartAngle = 0, EndAngle = 2 * Math.PI, CounterClockWise = true
                });
                disc.Layer = c;
                doc.ModelSpace.Entities.Add(polygon);
                doc.ModelSpace.Entities.Add(disc);
            });

            var rows = ((JArray)DwgDataExtractor.Extract(new JObject { ["file_path"] = path })["rows"]).OfType<JObject>().ToList();
            double Extracted(string layer) => rows.Where(r => r.Value<string>("layer") == layer).Sum(r => r.Value<double>("area")) / 1e6;
            check(Math.Abs(Extracted("FLOOR_L") - 36) < 0.01, "L-shaped hatch is 36 m2, extract_data gave " + Extracted("FLOOR_L"));
            check(Math.Abs(Extracted("FLOOR_C") - Math.PI) < 0.03, "disc hatch is 3.14 m2, extract_data gave " + Extracted("FLOOR_C"));

            var areas = (JArray)Boq(path)["areas"];
            double Taken(string layer) => areas.OfType<JObject>().Where(r => r.Value<string>("layer") == layer).Sum(r => r.Value<double>("raw_area_m2"));
            check(Math.Abs(Taken("FLOOR_L") - 36) < 0.01 && Math.Abs(Taken("FLOOR_C") - Math.PI) < 0.03,
                $"take-off areas: {Taken("FLOOR_L")} and {Taken("FLOOR_C")}");
        }

        private static void PackageStaysInsideItsFolder(string dir, Action<bool, string> check)
        {
            string drawing = Save(dir, "pack", UnitsType.Millimeters, doc => doc.ModelSpace.Entities.Add(Segment(0, 0, 1, 1)));
            string payload = Path.Combine(dir, "payload.txt");
            File.WriteAllText(payload, "payload");
            string outside = Directory.CreateDirectory(Path.Combine(dir, "outside")).FullName;
            string victim = Path.Combine(outside, "existing.txt");
            File.WriteAllText(victim, "ORIGINAL");

            JObject Pack(string target, string zip) => DwgEtransmitPackager.Package(new JObject
            {
                ["file_path"] = drawing,
                ["output_zip_path"] = zip,
                ["include_files"] = new JArray(new JObject { ["file_path"] = payload, ["target_path"] = target })
            });

            int n = 0;
            foreach (string target in new[] { victim, "../../escaped.txt", "docs/../../escaped.txt" })
            {
                string zip = Path.Combine(dir, $"bad{n++}.zip");
                bool rejected = false;
                try { Pack(target, zip); }
                catch (ArgumentException) { rejected = true; }
                check(rejected && !File.Exists(zip), "target_path must be rejected: " + target);
            }
            check(File.ReadAllText(victim) == "ORIGINAL", "a file outside the package was overwritten");
            // Drive-relative and root-relative forms are checked without running the packager.
            foreach (string target in new[] { "C:x.txt", @"\x.txt", "/x.txt", @"\\host\share\x.txt", "a/ .. /x.txt", "", "." })
            {
                bool rejected = false;
                try { DwgEtransmitPackager.StagedPath(outside, target); }
                catch (ArgumentException) { rejected = true; }
                check(rejected, "unsafe package path accepted: " + target);
            }

            string good = Path.Combine(dir, "good.zip");
            Pack("docs/note.txt", good);
            using (var stream = File.OpenRead(good))
            using (var archive = new System.IO.Compression.ZipArchive(stream, System.IO.Compression.ZipArchiveMode.Read))
                check(archive.Entries.Any(e => e.FullName.Replace('\\', '/').EndsWith("docs/note.txt")), "a relative target_path must keep working");
        }
    }
}
