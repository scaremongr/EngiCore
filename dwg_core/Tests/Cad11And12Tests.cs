using System;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;
using static System.Math;

namespace AiDwgCore.Tests
{
    internal static class Cad11And12Tests
    {
        public static void CheckParametricSymbolsAndTables(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad11_" + Guid.NewGuid().ToString("N"))).FullName;
            string roundtrip = Path.Combine(dir, "cad11_roundtrip.dwg");

            var doc = new CadDocument();
            doc.Header.InsUnits = ACadSharp.Types.Units.UnitsType.Millimeters;

            // 1. Parametric symbol with coupled dimensions & anchors
            var sym = ParametricSymbolEngine.CreateEquipmentUnit(
                doc, doc.ModelSpace, "PUMP_UNIT", new XY(1000, 500), width: 1000, height: 500, flange: 100, scale: 50.0);
            check(Abs(sym.WidthDimension.Measurement - 1000.0) < 1e-6 &&
                  Abs(sym.HeightDimension.Measurement - 500.0) < 1e-6 &&
                  GeometryMath2D.Distance(sym.Anchors["LEFT_PORT"], new XY(400, 500)) < 1e-6 &&
                  GeometryMath2D.Distance(sym.Anchors["RIGHT_PORT"], new XY(1600, 500)) < 1e-6,
                "CAD11 initial parametric symbol dimensions/anchors mismatch");

            ParametricSymbolEngine.UpdateParameters(doc, sym, newWidth: 1600, newHeight: 800, newFlange: 150);
            check(Abs(sym.WidthDimension.Measurement - 1600.0) < 1e-6 &&
                  Abs(sym.HeightDimension.Measurement - 800.0) < 1e-6 &&
                  GeometryMath2D.Distance(sym.Anchors["LEFT_PORT"], new XY(50, 500)) < 1e-6 &&
                  GeometryMath2D.Distance(sym.Anchors["RIGHT_PORT"], new XY(1950, 500)) < 1e-6 &&
                  sym.BlockInsert.Attributes.Single(a => a.Tag == "WIDTH").Value == "1600",
                "CAD11 updated parametric symbol did not recompute dimensions, anchors, or attributes");

            // Explicit unsupported entity refusal (must NOT silently decompose into raw lines)
            var splineSupport = ParametricSymbolEngine.ValidateNativeEntitySupport(new Spline());
            check(!splineSupport.Supported && !string.IsNullOrEmpty(splineSupport.Reason),
                "CAD11 must explicitly refuse unsupported entity types");

            // 2. Idempotent UpsertTable + cell-addressable UpdateTableCell on PaperSpace
            var tblSpec = JObject.Parse(@"{
                'title': 'Спецификация оборудования',
                'pos': [30, 260],
                'headers': ['Поз.', 'Наименование', 'Кол.'],
                'rows': [['1', 'Насос КМ-80', '2'], ['2', 'Задвижка DN80', '4']],
                'raw_units': true,
                'col_widths': [20, 110, 25]
            }");
            var t1 = GostTableGenerator.UpsertTable(doc, doc.PaperSpace, "EQ_SPEC", tblSpec, 1.0);
            tblSpec["rows"] = JArray.Parse("[['1','Насос КМ-100','3'],['2','Задвижка DN100','6']]");
            var t2 = GostTableGenerator.UpsertTable(doc, doc.PaperSpace, "EQ_SPEC", tblSpec, 1.0);
            int paperTableCount = doc.PaperSpace.Entities.OfType<TableEntity>().Count();
            check(t1 != null && ReferenceEquals(t1, t2) && paperTableCount == 1,
                $"CAD11 UpsertTable duplicated table on second call (count={paperTableCount})");

            // Update cell row=1, col=2 ("3" -> "9")
            GostTableGenerator.UpdateTableCell(doc, t2, 1, 2, "9");

            // Save & reopen DWG and verify persisted dimensions, attributes, and table cell
            DwgHelpers.SaveDocument(doc, roundtrip, overwriteExisting: false);
            var reopened = DwgHelpers.LoadDocumentFromDisk(roundtrip, null);
            var dims = reopened.ModelSpace.Entities.OfType<DimensionAligned>().ToList();
            check(dims.Any(d => Abs(d.Measurement - 1600.0) < 1e-4) &&
                  dims.Any(d => Abs(d.Measurement - 800.0) < 1e-4),
                "CAD11 updated parametric dimensions lost on DWG roundtrip");

            var rTable = reopened.PaperSpace.Entities.OfType<TableEntity>().Single();
            var rGrid = DwgHelpers.ExtractTableContent(rTable, 100, out _);
            string cellVal = (rGrid.Count > 1 && rGrid[1].Count > 2) ? rGrid[1][2] : "";
            check(cellVal == "9" && reopened.PaperSpace.Entities.OfType<TableEntity>().Count() == 1,
                $"CAD11 table cell update lost after DWG roundtrip (got '{cellVal}')");

            // Also verify cell update works on a reopened DWG table whose semantic Contents may be empty
            GostTableGenerator.UpdateTableCell(reopened, rTable, 2, 2, "12");
            var rGrid2 = DwgHelpers.ExtractTableContent(rTable, 100, out _);
            check(rGrid2[2][2] == "12" && rGrid2[1][2] == "9",
                "CAD11 UpdateTableCell on reopened DWG table failed");
        }

        public static void CheckLayoutDensitiesOrientationsAndOverlaps(string root, Action<bool, string> check)
        {
            // 1. Two sheet orientations (A3 landscape & A4 portrait) over identical 12m x 6m physical model:
            //    Model geometry bbox MUST NEVER shrink to fit frame; sheet auto-scale adapts instead!
            double BuildOrientation(bool landscape, out double chosenScale)
            {
                var doc = new CadDocument();
                var pts = new[] { new XY(0, 0), new XY(12000, 0), new XY(12000, 6000), new XY(0, 6000) };
                var wall = new LwPolyline { IsClosed = true };
                foreach (var p in pts) wall.Vertices.Add(new LwPolyline.Vertex(p));
                doc.ModelSpace.Entities.Add(wall);

                var lay = GostSheetGenerator.GenerateSheet(doc, new JObject
                {
                    ["format"] = landscape ? "A3" : "A4",
                    ["landscape"] = landscape,
                    ["name"] = landscape ? "SheetLand" : "SheetPort",
                    ["auto_scale"] = true
                });
                var vp = lay.AssociatedBlock.Entities.OfType<Viewport>().First(v => !v.RepresentsPaper);
                double vpHeightPaper = vp.Height;
                double modelHeightPaper = vp.ViewHeight;
                chosenScale = modelHeightPaper / Math.Max(1e-6, vpHeightPaper);
                var b = GeometryMath2D.ComputeEntityBounds(doc.ModelSpace.Entities.OfType<LwPolyline>().Single(), Xform2D.Identity);
                return b.Width * b.Height;
            }

            double areaLand = BuildOrientation(landscape: true, out double scaleLand);
            double areaPort = BuildOrientation(landscape: false, out double scalePort);
            check(Abs(areaLand - 72000000.0) < 1.0 && Abs(areaPort - 72000000.0) < 1.0 && scalePort >= scaleLand,
                $"CAD12 sheet orientation test failed: areaLand={areaLand}, areaPort={areaPort}, scaleLand={scaleLand}, scalePort={scalePort}");

            // 2. Two density variants with AnnotationLayoutSolver.ResolveOverlapsDetailed:
            //    Variant A (normal): 2 overlapping free labels -> resolved completely (Complete == true)
            //    Variant B (dense impossible obstacle/label cluster): unresolved overlaps explicitly reported!
            var docNorm = new CadDocument();
            GostStandards.EnsureGostTextStyle(docNorm);
            docNorm.ModelSpace.Entities.Add(new MText("PUMP P-101") { InsertPoint = new XYZ(100, 100, 0), Height = 250 });
            docNorm.ModelSpace.Entities.Add(new MText("VALVE V-102") { InsertPoint = new XYZ(120, 105, 0), Height = 250 });
            var repNorm = AnnotationLayoutSolver.ResolveOverlapsDetailed(docNorm.ModelSpace);
            check(repNorm.MovedCount >= 1 && repNorm.Complete && repNorm.UnresolvedOverlaps.Count == 0,
                $"CAD12 normal density expected Complete=true & MovedCount>=1 (moved={repNorm.MovedCount}, unresolved={repNorm.UnresolvedOverlaps.Count})");

            var docDense = new CadDocument();
            GostStandards.EnsureGostTextStyle(docDense);
            // Large equipment table obstacle centered around a fixed label region + dense stacked labels
            var bigTblBlk = new BlockRecord("*T_AIDWG_DENSE_OBS");
            bigTblBlk.Entities.Add(new Line(new XYZ(-5000, -5000, 0), new XYZ(5000, 5000, 0)));
            docDense.BlockRecords.Add(bigTblBlk);
            var obsTbl = new TableEntity(bigTblBlk) { InsertPoint = new XYZ(0, 0, 0) };
            obsTbl.Columns.Add(new TableEntity.Column { Width = 10000 });
            obsTbl.Rows.Add(new TableEntity.Row { Height = 10000 });
            docDense.ModelSpace.Entities.Add(obsTbl);
            for (int k = 0; k < 24; k++)
            {
                docDense.ModelSpace.Entities.Add(new MText($"DENSE_TAG_{k}")
                {
                    InsertPoint = new XYZ(4500 + (k % 3) * 10, -4500 + (k / 3) * 10, 0),
                    Height = 200
                });
            }
            var repDense = AnnotationLayoutSolver.ResolveOverlapsDetailed(docDense.ModelSpace);
            check(!repDense.Complete && repDense.UnresolvedOverlaps.Count > 0,
                $"CAD12 dense crowded layout expected Complete=false with explicit UnresolvedOverlaps (got {repDense.UnresolvedOverlaps.Count})");
        }
    }
}
