using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Diff;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class Cad05TitleBlockAndDiffTests
    {
        public static void CheckDiffGeometryAndRenumbering(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad05_diff_" + Guid.NewGuid().ToString("N"))).FullName;

            // 1. Subtly modified geometries sharing identical BBox, Center, KeyPoints, and ScalarMetric:
            //    - LwPolyline with swapped bulges (+0.5, -0.5) vs (-0.5, +0.5)
            //    - LwPolyline closed (4 verts) vs open with explicit 5th closing vertex (4+1 vs 4 -> handled; or 3-vert triangle open/closed with same endpoints? Actually test 4-vert closed vs open duplicate)
            //    - Arc (0..1.6*PI) vs (0.2*PI..1.8*PI): both span [-10,10]x[-10,10], same center & radius
            //    - Ellipse (0..1.7*PI) vs (0.1*PI..1.8*PI): both span all 4 extrema [-10,10]x[-5,5]
            //    - Insert rotated 0 vs PI/2 (and mirrored XScale=-1) of a symmetric-bbox block
            string geomA = Path.Combine(dir, "geom_a.dwg");
            string geomB = Path.Combine(dir, "geom_b.dwg");

            void BuildGeomDoc(string outPath, bool variantB)
            {
                var doc = new CadDocument();
                var symBlk = new BlockRecord("SYM_BLK");
                symBlk.Entities.Add(new Line(new XYZ(-5, -5, 0), new XYZ(5, -5, 0)));
                symBlk.Entities.Add(new Line(new XYZ(5, -5, 0), new XYZ(5, 5, 0)));
                symBlk.Entities.Add(new Line(new XYZ(5, 5, 0), new XYZ(-5, 5, 0)));
                symBlk.Entities.Add(new Line(new XYZ(-5, 5, 0), new XYZ(-5, -5, 0)));
                symBlk.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(5, 0, 0)));
                doc.BlockRecords.Add(symBlk);

                var lwp = new LwPolyline { IsClosed = false };
                lwp.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)) { Bulge = variantB ? -0.5 : 0.5 });
                lwp.Vertices.Add(new LwPolyline.Vertex(new XY(10, 0)) { Bulge = variantB ? 0.5 : -0.5 });
                lwp.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)) { Bulge = 0.0 });
                doc.ModelSpace.Entities.Add(lwp);

                doc.ModelSpace.Entities.Add(new Arc
                {
                    Center = new XYZ(50, 0, 0),
                    Radius = 10.0,
                    StartAngle = variantB ? -0.1 * Math.PI : -0.2 * Math.PI,
                    EndAngle = variantB ? 1.7 * Math.PI : 1.6 * Math.PI
                });

                doc.ModelSpace.Entities.Add(new Ellipse
                {
                    Center = new XYZ(100, 0, 0),
                    MajorAxisEndPoint = new XYZ(10, 0, 0),
                    RadiusRatio = 0.5,
                    StartParameter = variantB ? -0.1 * Math.PI : -0.2 * Math.PI,
                    EndParameter = variantB ? 1.7 * Math.PI : 1.6 * Math.PI
                });

                var ins = new Insert(symBlk)
                {
                    InsertPoint = new XYZ(150, 0, 0),
                    Rotation = variantB ? Math.PI * 0.5 : 0.0,
                    XScale = variantB ? -1.0 : 1.0,
                    YScale = 1.0,
                    ZScale = 1.0
                };
                doc.ModelSpace.Entities.Add(ins);

                DwgHelpers.SaveDocument(doc, outPath, overwriteExisting: false);
            }

            BuildGeomDoc(geomA, variantB: false);
            BuildGeomDoc(geomB, variantB: true);

            var diffGeom = DwgDiffer.DiffDrawings(new JObject
            {
                ["file_old"] = geomA,
                ["file_new"] = geomB,
                ["tolerance"] = 0.1,
                ["render_diff_png"] = false
            });

            check(diffGeom.Value<bool>("identical") == false,
                $"CAD05 differ must detect subtle bulge/arc/ellipse/insert geometry changes: {diffGeom}");
            check(diffGeom.Value<int>("modified_geometry_count") == 4 &&
                  diffGeom.Value<int>("unchanged_count") == 0,
                $"CAD05 expected all 4 entities flagged as modified_geometry (got modified={diffGeom["modified_geometry_count"]}, unchanged={diffGeom["unchanged_count"]}): {diffGeom}");

            // 2. Identical geometry with renumbered handles (entities inserted in reversed order)
            string renA = Path.Combine(dir, "ren_a.dwg");
            string renB = Path.Combine(dir, "ren_b.dwg");

            List<Entity> MakeSampleEntities()
            {
                var poly = new LwPolyline { IsClosed = true };
                poly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)) { Bulge = 0.25 });
                poly.Vertices.Add(new LwPolyline.Vertex(new XY(20, 0)));
                poly.Vertices.Add(new LwPolyline.Vertex(new XY(20, 10)));
                poly.Vertices.Add(new LwPolyline.Vertex(new XY(0, 10)));

                return new List<Entity>
                {
                    new Line(new XYZ(-50, 0, 0), new XYZ(-10, 0, 0)),
                    poly,
                    new Arc { Center = new XYZ(40, 0, 0), Radius = 8, StartAngle = 0.1, EndAngle = 1.9 },
                    new Ellipse { Center = new XYZ(70, 0, 0), MajorAxisEndPoint = new XYZ(12, 0, 0), RadiusRatio = 0.4, StartParameter = 0, EndParameter = Math.PI },
                    new Circle { Center = new XYZ(110, 0, 0), Radius = 6 }
                };
            }

            var docRenA = new CadDocument();
            foreach (var e in MakeSampleEntities())
                docRenA.ModelSpace.Entities.Add(e);
            DwgHelpers.SaveDocument(docRenA, renA, overwriteExisting: false);

            var docRenB = new CadDocument();
            var entsRev = MakeSampleEntities();
            entsRev.Reverse();
            // Add dummy handle offset in PaperSpace? Model order reversal already swaps every entity handle!
            foreach (var e in entsRev)
                docRenB.ModelSpace.Entities.Add(e);
            DwgHelpers.SaveDocument(docRenB, renB, overwriteExisting: false);

            var diffRen = DwgDiffer.DiffDrawings(new JObject
            {
                ["file_old"] = renA,
                ["file_new"] = renB,
                ["tolerance"] = 0.1,
                ["render_diff_png"] = false
            });

            check(diffRen.Value<bool>("identical") == true && diffRen.Value<int>("total_changes") == 0,
                $"CAD05 renumbered handles must yield identical geometry: {diffRen}");
            check(diffRen.Value<int>("unchanged_count") == 5,
                $"CAD05 expected 5 unchanged entities, got {diffRen["unchanged_count"]}");
            check(diffRen.Value<int>("renumbered_handles_count") > 0,
                $"CAD05 expected renumbered_handles_count > 0 when entity creation order reversed: {diffRen}");
        }

        public static void CheckD02TitleBlockRoundtrip(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad05_d02_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "title_multi.dwg");
            string edited = Path.Combine(dir, "title_multi_rev1.dwg");
            string noOpOut = Path.Combine(dir, "title_multi_noop.dwg");
            string badLayOut = Path.Combine(dir, "title_multi_bad_layout.dwg");

            var doc = new CadDocument();
            PrimitiveBuilder.BuildCustomBlockDefinition(doc, JObject.Parse(@"{
                'name':'STAMP_GOST',
                'attributes':[
                    {'tag':'DOC_NO','default':'EOM-01','pos':[0,10]},
                    {'tag':'REV','default':'0','pos':[0,5]},
                    {'tag':'AUTHOR','default':'IVANOV','pos':[0,0]}
                ]
            }"), 1.0);

            // Model geometry that must remain untouched
            doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(1000, 0, 0)));
            doc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(500, 250, 0), Radius = 120 });

            // Layout1 (default PaperSpace) + Layout2
            var lay1 = doc.Layouts.First(l => l.IsPaperSpace);
            lay1.AssociatedBlock.Entities.Add(PrimitiveBuilder.BuildInsert(doc, JObject.Parse(@"{
                'block':'STAMP_GOST','pos':[200,20],
                'attributes':{'DOC_NO':'EOM-01','REV':'0','AUTHOR':'IVANOV'}
            }"), 1.0));

            var lay2 = new Layout("Layout2", "*Paper_Space1") { TabOrder = doc.Layouts.Count() };
            doc.Layouts.Add(lay2);
            lay2.UpdatePaperViewport();
            lay2.AssociatedBlock.Entities.Add(PrimitiveBuilder.BuildInsert(doc, JObject.Parse(@"{
                'block':'STAMP_GOST','pos':[200,20],
                'attributes':{'DOC_NO':'EOM-02','REV':'0','AUTHOR':'PETROV'}
            }"), 1.0));

            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            byte[] sourceBytes = File.ReadAllBytes(source);

            // 1. Missing layout must block release without writing output
            bool missingLayRejected = false;
            try
            {
                DwgEditor.EditAttributes(new JObject
                {
                    ["file_path"] = source,
                    ["output_path"] = badLayOut,
                    ["overwrite_existing"] = false,
                    ["updates"] = new JArray(new JObject
                    {
                        ["layout"] = "NoSuchSheet",
                        ["tag"] = "REV",
                        ["new_value"] = "1"
                    })
                });
            }
            catch (ArgumentException ex)
            {
                missingLayRejected = ex.Message.Contains("NoSuchSheet");
            }
            check(missingLayRejected && !File.Exists(badLayOut),
                "CAD05 D02 EditAttributes must throw ArgumentException on nonexistent layout and create no output");

            // 2. Edit REV on Layout1 only
            var editRes = DwgEditor.EditAttributes(new JObject
            {
                ["file_path"] = source,
                ["output_path"] = edited,
                ["overwrite_existing"] = false,
                ["updates"] = new JArray(new JObject
                {
                    ["layout"] = lay1.Name,
                    ["tag"] = "REV",
                    ["new_value"] = "1"
                })
            });
            check(editRes.Value<bool>("saved") && editRes.Value<int>("changes_count") == 1,
                $"CAD05 D02 expected saved=true and changes_count=1: {editRes}");
            check(File.Exists(edited), "CAD05 D02 edited file missing");

            // Reopen and verify Model, Layout1, Layout2
            var reopened = ACadSharp.IO.DwgReader.Read(edited);
            var rLay1 = reopened.Layouts.First(l => l.Name.Equals(lay1.Name, StringComparison.OrdinalIgnoreCase));
            var rLay2 = reopened.Layouts.First(l => l.Name.Equals("Layout2", StringComparison.OrdinalIgnoreCase));
            var ins1 = rLay1.AssociatedBlock.Entities.OfType<Insert>().Single(i => i.Block?.Name == "STAMP_GOST");
            var ins2 = rLay2.AssociatedBlock.Entities.OfType<Insert>().Single(i => i.Block?.Name == "STAMP_GOST");

            check(ins1.Attributes.Single(a => a.Tag == "REV").Value == "1" &&
                  ins1.Attributes.Single(a => a.Tag == "DOC_NO").Value == "EOM-01" &&
                  ins1.Attributes.Single(a => a.Tag == "AUTHOR").Value == "IVANOV",
                "CAD05 D02 Layout1 attributes mismatch after reopen");
            check(ins2.Attributes.Single(a => a.Tag == "REV").Value == "0" &&
                  ins2.Attributes.Single(a => a.Tag == "DOC_NO").Value == "EOM-02" &&
                  ins2.Attributes.Single(a => a.Tag == "AUTHOR").Value == "PETROV",
                "CAD05 D02 Layout2 must remain untouched");

            var diffModel = DwgDiffer.DiffDrawings(new JObject
            {
                ["file_old"] = source,
                ["file_new"] = edited,
                ["layout"] = "Model",
                ["render_diff_png"] = false
            });
            check(diffModel.Value<int>("total_changes") == 0,
                $"CAD05 D02 ModelSpace must be unchanged: {diffModel}");

            var diffLay1 = DwgDiffer.DiffDrawings(new JObject
            {
                ["file_old"] = source,
                ["file_new"] = edited,
                ["layout"] = lay1.Name,
                ["render_diff_png"] = false
            });
            check(diffLay1.Value<int>("total_changes") == 1 &&
                  diffLay1.Value<int>("modified_text_or_attr_count") == 1,
                $"CAD05 D02 Layout1 diff must report exactly 1 modified attribute: {diffLay1}");

            var diffLay2 = DwgDiffer.DiffDrawings(new JObject
            {
                ["file_old"] = source,
                ["file_new"] = edited,
                ["layout"] = "Layout2",
                ["render_diff_png"] = false
            });
            check(diffLay2.Value<bool>("identical") == true && diffLay2.Value<int>("total_changes") == 0,
                $"CAD05 D02 Layout2 diff must report identical=true: {diffLay2}");

            // 3. Repeat identical edit -> no effective changes, no output written
            var repeatRes = DwgEditor.EditAttributes(new JObject
            {
                ["file_path"] = edited,
                ["output_path"] = noOpOut,
                ["overwrite_existing"] = false,
                ["updates"] = new JArray(new JObject
                {
                    ["layout"] = lay1.Name,
                    ["tag"] = "REV",
                    ["new_value"] = "1"
                })
            });
            check(repeatRes.Value<bool>("saved") == false &&
                  repeatRes.Value<bool>("no_effective_changes") == true &&
                  !File.Exists(noOpOut),
                $"CAD05 D02 repeated identical edit must be no-op: {repeatRes}");

            check(sourceBytes.SequenceEqual(File.ReadAllBytes(source)),
                "CAD05 D02 source DWG bytes changed");
        }
    }
}
