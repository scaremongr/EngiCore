using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.IO;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class W1CadTests
    {
        internal static void CheckSafeWrite(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "w1_cad01_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "ellipse.dwg");
            string existingTarget = Path.Combine(dir, "existing.dwg");
            string newTarget = Path.Combine(dir, "new_out.dwg");

            var srcDoc = new CadDocument();
            srcDoc.ModelSpace.Entities.Add(new Ellipse
            {
                Center = new XYZ(30, 20, 0),
                MajorAxisEndPoint = new XYZ(12, 0, 0),
                RadiusRatio = 0.4,
                StartParameter = 0,
                EndParameter = 2 * Math.PI
            });
            DwgHelpers.SaveDocumentVerified(srcDoc, source, overwriteExisting: false, validateGeometry: true);
            byte[] srcBytes = File.ReadAllBytes(source);

            var tgtDoc = new CadDocument();
            tgtDoc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
            DwgHelpers.SaveDocumentVerified(tgtDoc, existingTarget, overwriteExisting: false, validateGeometry: true);
            byte[] tgtBytes = File.ReadAllBytes(existingTarget);

            // 1. Critical vs non-fatal writer warning classification
            check(DwgHelpers.IsCriticalWriterNotification(NotificationType.Error, "anything"),
                "NotificationType.Error must be critical");
            check(DwgHelpers.IsCriticalWriterNotification(NotificationType.Warning, "Invalid entity ACadSharp.Entities.Ellipse with handle 71"),
                "Invalid entity warning must be critical");
            check(DwgHelpers.IsCriticalWriterNotification(NotificationType.Warning, "Object dropped during write"),
                "Dropped object warning must be critical");
            check(!DwgHelpers.IsCriticalWriterNotification(NotificationType.Warning, "Minor header metadata defaulted"),
                "Harmless metadata warning must NOT be fatal");
            check(!DwgHelpers.IsCriticalWriterNotification(NotificationType.None, "Invalid entity info"),
                "Informational notification must NOT be fatal");

            // 2. Corrupt NaN normal on Ellipse must be rejected without modifying source, existing target, or cache
            var cache = new DocumentSessionCache(4);
            var prevCache = DwgHelpers.ActiveCache;
            DwgHelpers.ActiveCache = cache;
            try
            {
                // Populate cache for existingTarget
                DwgHelpers.LoadDocument(existingTarget, null, forMutation: false);
                check(cache.Count == 1, "Cache should hold existingTarget before failed save");

                var badDoc = DwgHelpers.LoadDocument(source, null, forMutation: true);
                var badEl = badDoc.ModelSpace.Entities.OfType<Ellipse>().Single();
                badEl.Normal = new XYZ(double.NaN, double.NaN, double.NaN);

                bool blockedOverwrite = false;
                try
                {
                    DwgHelpers.SaveDocumentVerified(badDoc, existingTarget, overwriteExisting: true, validateGeometry: true);
                }
                catch (InvalidOperationException)
                {
                    blockedOverwrite = true;
                }
                check(blockedOverwrite, "NaN-normal Ellipse must be blocked before overwriting existingTarget");
                check(tgtBytes.SequenceEqual(File.ReadAllBytes(existingTarget)),
                    "Pre-existing target file was modified on failed save");
                check(cache.Count == 1,
                    "Cache entry was invalidated on failed save");

                // Also verify that even with pre-write geometry check bypassed (simulating ACadSharp writer dropping an entity),
                // critical writer notification + readback count check STILL blocks publishing!
                bool blockedReadback = false;
                var warnList = new List<string>();
                try
                {
                    DwgHelpers.SaveDocumentVerified(badDoc, newTarget, warnList, overwriteExisting: false, validateGeometry: false);
                }
                catch (InvalidOperationException ex)
                {
                    blockedReadback = ex.Message.Contains("заблокирована") || ex.Message.Contains("Invalid entity");
                }
                check(blockedReadback && !File.Exists(newTarget),
                    "Writer drop (Invalid entity) must block creation of newTarget");

                // Atomic overwrite of valid document succeeds and replaces existingTarget cleanly
                var validDoc = new CadDocument();
                validDoc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(5, 5, 0), Radius = 3 });
                validDoc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 10, 0)));
                DwgHelpers.SaveDocumentVerified(validDoc, existingTarget, overwriteExisting: true, validateGeometry: true);
                var reopened = DwgHelpers.LoadDocumentFromDisk(existingTarget, null);
                check(reopened.ModelSpace.Entities.Count == 2 &&
                      reopened.ModelSpace.Entities.OfType<Circle>().Count() == 1 &&
                      reopened.ModelSpace.Entities.OfType<Line>().Count() == 1,
                    "Atomic overwrite must preserve all written entities after readback");
                check(srcBytes.SequenceEqual(File.ReadAllBytes(source)),
                    "Source file must remain unchanged");
            }
            finally
            {
                DwgHelpers.ActiveCache = prevCache;
            }
        }

        internal static void CheckRotations(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(Path.Combine(root, "w1_cad02_" + Guid.NewGuid().ToString("N"))).FullName;
            bool Near(double a, double b, double eps = 1e-6) => Math.Abs(a - b) <= eps;
            bool NearPt2(XYZ p, double x, double y, double eps = 1e-6) => Near(p.X, x, eps) && Near(p.Y, y, eps);
            bool NearPt3(XYZ p, XYZ q, double eps = 1e-6) => Near(p.X, q.X, eps) && Near(p.Y, q.Y, eps) && Near(p.Z, q.Z, eps);
            double Dot3(XYZ a, XYZ b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;
            XYZ Scale3(XYZ v, double s) => new XYZ(v.X * s, v.Y * s, v.Z * s);
            XYZ Add3(XYZ a, XYZ b) => new XYZ(a.X + b.X, a.Y + b.Y, a.Z + b.Z);

            XYZ ArcWorldPt(Arc a, double angle)
            {
                ProceduralGeometry.GetArbitraryAxisBasis(a.Normal, out var ax, out var ay, out var az);
                XYZ c = Add3(Add3(Scale3(ax, a.Center.X), Scale3(ay, a.Center.Y)), Scale3(az, a.Center.Z));
                return Add3(c, Add3(Scale3(ax, a.Radius * Math.Cos(angle)), Scale3(ay, a.Radius * Math.Sin(angle))));
            }
            XYZ RotWorldPt(XYZ p, double cx, double cy, double deg)
            {
                double r = deg * Math.PI / 180.0, c = Math.Cos(r), s = Math.Sin(r);
                double ox = p.X - cx, oy = p.Y - cy;
                return new XYZ(cx + ox * c - oy * s, cy + ox * s + oy * c, p.Z);
            }
            XYZ RotWorldVec(XYZ v, double deg)
            {
                double r = deg * Math.PI / 180.0, c = Math.Cos(r), s = Math.Sin(r);
                return new XYZ(v.X * c - v.Y * s, v.X * s + v.Y * c, v.Z);
            }

            // 1. Control matrix: 5 types x 13 angles via ModifyGeometry + DWG readback
            double[] angles = { 1, 15, 30, 45, 60, 89, 90, 91, 120, 180, 270, -45, -90 };
            foreach (double deg in angles)
            {
                string src = Path.Combine(dir, $"m_{deg}.dwg");
                string dst = Path.Combine(dir, $"m_{deg}_out.dwg");
                var doc = new CadDocument();
                doc.ModelSpace.Entities.Add(new Ellipse
                {
                    Center = new XYZ(30, 20, 0),
                    MajorAxisEndPoint = new XYZ(12, 0, 0),
                    RadiusRatio = 0.4,
                    StartParameter = 0,
                    EndParameter = 2 * Math.PI
                });
                doc.ModelSpace.Entities.Add(new Arc { Center = new XYZ(30, 20, 0), Radius = 12, StartAngle = 0, EndAngle = Math.PI });
                doc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(30, 20, 0), Radius = 12 });
                doc.ModelSpace.Entities.Add(new Line(new XYZ(10, 10, 0), new XYZ(50, 10, 0)));
                var lp = new LwPolyline();
                lp.Vertices.Add(new LwPolyline.Vertex(new XY(10, 10)) { Bulge = 0.25 });
                lp.Vertices.Add(new LwPolyline.Vertex(new XY(50, 10)));
                lp.Vertices.Add(new LwPolyline.Vertex(new XY(50, 40)));
                doc.ModelSpace.Entities.Add(lp);
                // Control neighboring entity on another layer (must stay untouched!)
                var untouched = new Line(new XYZ(-50, -50, 0), new XYZ(-20, -50, 0));
                var stayLayer = new ACadSharp.Tables.Layer("STAY");
                doc.Layers.Add(stayLayer);
                untouched.Layer = stayLayer;
                doc.ModelSpace.Entities.Add(untouched);

                DwgHelpers.SaveDocumentVerified(doc, src, overwriteExisting: false, validateGeometry: true);
                var res = DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = src,
                    ["output_path"] = dst,
                    ["overwrite_existing"] = false,
                    ["operations"] = new JArray(new JObject
                    {
                        ["action"] = "rotate",
                        ["filter_layer"] = "0",
                        ["base_point"] = new JArray(0, 0),
                        ["angle_deg"] = deg
                    })
                });
                check(res.Value<bool>("saved") && res.Value<bool>("save_verified") && res.Value<bool>("complete"),
                    $"Rotate {deg}° must save verified and complete");

                var after = DwgHelpers.LoadDocumentFromDisk(dst, null).ModelSpace.Entities;
                check(after.Count == 6, $"Rotate {deg}° lost entities: {after.Count}/6");
                double rad = deg * Math.PI / 180.0;

                var el = after.OfType<Ellipse>().Single();
                XYZ expC = RotWorldPt(new XYZ(30, 20, 0), 0, 0, deg);
                XYZ expMaj = RotWorldVec(new XYZ(12, 0, 0), deg);
                bool axisOk = NearPt2(el.MajorAxisEndPoint, expMaj.X, expMaj.Y) ||
                              NearPt2(el.MajorAxisEndPoint, -expMaj.X, -expMaj.Y);
                check(NearPt2(el.Center, expC.X, expC.Y) && axisOk &&
                      NearPt3(el.Normal, XYZ.AxisZ) && Near(el.RadiusRatio, 0.4),
                    $"Ellipse {deg}° mismatch: C={el.Center}, Maj={el.MajorAxisEndPoint}, N={el.Normal}");

                var arc = after.OfType<Arc>().Single();
                check(NearPt2(arc.Center, expC.X, expC.Y) && Near(arc.Radius, 12) && NearPt3(arc.Normal, XYZ.AxisZ) &&
                      Math.Abs(Math.Sin((arc.StartAngle - rad) / 2.0)) < 1e-6 &&
                      Math.Abs(Math.Sin((arc.EndAngle - Math.PI - rad) / 2.0)) < 1e-6,
                    $"Arc {deg}° mismatch: C={arc.Center}, S={arc.StartAngle}, E={arc.EndAngle}, N={arc.Normal}");
                if (Near(deg, 90))
                {
                    // Explicit control arc check: (30,20) R=12 0..180° + 90° -> (-20,30) left semicircle 90..270°
                    check(NearPt2(arc.Center, -20, 30), "Arc +90 center must be (-20,30)");
                    check(NearPt2(ArcWorldPt(arc, arc.StartAngle), -20, 42), "Arc +90 start must be (-20,42)");
                    check(NearPt2(ArcWorldPt(arc, arc.StartAngle + Math.PI / 2.0), -32, 30), "Arc +90 mid must be (-32,30)");
                    check(NearPt2(ArcWorldPt(arc, arc.EndAngle), -20, 18), "Arc +90 end must be (-20,18)");
                }

                var cir = after.OfType<Circle>().Single(c => !(c is Arc));
                check(NearPt2(cir.Center, expC.X, expC.Y) && Near(cir.Radius, 12),
                    $"Circle {deg}° mismatch: C={cir.Center}, R={cir.Radius}");

                var rotLn = after.OfType<Line>().Single(l => l.Layer.Name == "0");
                XYZ expA = RotWorldPt(new XYZ(10, 10, 0), 0, 0, deg);
                XYZ expB = RotWorldPt(new XYZ(50, 10, 0), 0, 0, deg);
                check(NearPt2(rotLn.StartPoint, expA.X, expA.Y) && NearPt2(rotLn.EndPoint, expB.X, expB.Y),
                    $"Line {deg}° mismatch");

                var stayLn = after.OfType<Line>().Single(l => l.Layer.Name == "STAY");
                check(NearPt2(stayLn.StartPoint, -50, -50) && NearPt2(stayLn.EndPoint, -20, -50),
                    $"Control neighbor entity moved during rotate {deg}°");

                var lpOut = after.OfType<LwPolyline>().Single();
                XYZ lp0 = RotWorldPt(new XYZ(10, 10, 0), 0, 0, deg);
                check(Near(lpOut.Vertices[0].Location.X, lp0.X) && Near(lpOut.Vertices[0].Location.Y, lp0.Y) &&
                      Near(lpOut.Vertices[0].Bulge, 0.25),
                    $"Bulge polyline {deg}° mismatch");
            }

            // 2. Offset base point + inverse rotation (+37° then -37°)
            {
                string src = Path.Combine(dir, "inv_src.dwg");
                string mid = Path.Combine(dir, "inv_mid.dwg");
                string back = Path.Combine(dir, "inv_back.dwg");
                var doc = new CadDocument();
                var origArc = new Arc { Center = new XYZ(30, 20, 5), Radius = 12, StartAngle = 0.2, EndAngle = 2.1 };
                var origEl = new Ellipse { Center = new XYZ(45, -10, 3), MajorAxisEndPoint = new XYZ(10, 5, 0), RadiusRatio = 0.5, StartParameter = 0.3, EndParameter = 4.0 };
                doc.ModelSpace.Entities.Add(origArc);
                doc.ModelSpace.Entities.Add(origEl);
                DwgHelpers.SaveDocumentVerified(doc, src, overwriteExisting: false, validateGeometry: true);

                DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = src,
                    ["output_path"] = mid,
                    ["operations"] = new JArray(new JObject
                    {
                        ["action"] = "rotate", ["select_all"] = true,
                        ["base_point"] = new JArray(15, -25), ["angle_deg"] = 37
                    })
                });
                var midDoc = DwgHelpers.LoadDocumentFromDisk(mid, null);
                var midArc = midDoc.ModelSpace.Entities.OfType<Arc>().Single();
                check(NearPt3(midArc.Center, RotWorldPt(new XYZ(30, 20, 5), 15, -25, 37)),
                    $"Offset-base rotation center mismatch: {midArc.Center}");

                DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = mid,
                    ["output_path"] = back,
                    ["operations"] = new JArray(new JObject
                    {
                        ["action"] = "rotate", ["select_all"] = true,
                        ["base_point"] = new JArray(15, -25), ["angle_deg"] = -37
                    })
                });
                var backDoc = DwgHelpers.LoadDocumentFromDisk(back, null);
                var backArc = backDoc.ModelSpace.Entities.OfType<Arc>().Single();
                var backEl = backDoc.ModelSpace.Entities.OfType<Ellipse>().Single();
                check(NearPt3(backArc.Center, new XYZ(30, 20, 5)) && Near(backArc.StartAngle, 0.2) && Near(backArc.EndAngle, 2.1),
                    $"Inverse Arc rotation failed: C={backArc.Center}, S={backArc.StartAngle}, E={backArc.EndAngle}");
                check(NearPt3(backEl.Center, new XYZ(45, -10, 3)) && NearPt3(backEl.MajorAxisEndPoint, new XYZ(10, 5, 0)) &&
                      NearPt3(backEl.Normal, XYZ.AxisZ) && Near(backEl.RadiusRatio, 0.5),
                    $"Inverse Ellipse rotation failed: C={backEl.Center}, Maj={backEl.MajorAxisEndPoint}, N={backEl.Normal}");
            }

            // 3. Tilted normal (OCS != +Z) and -Z normal rotation round-trip
            {
                string src = Path.Combine(dir, "tilted_src.dwg");
                string out90 = Path.Combine(dir, "tilted_90.dwg");
                var tiltedN = new XYZ(0.6, 0, 0.8);
                var doc = new CadDocument();
                var tArc = new Arc { Center = new XYZ(30, 20, 5), Radius = 12, StartAngle = 0.0, EndAngle = Math.PI / 2.0, Normal = tiltedN };
                var tCir = new Circle { Center = new XYZ(30, 20, 5), Radius = 12, Normal = tiltedN };
                var tEl = new Ellipse { Center = new XYZ(30, 20, 5), MajorAxisEndPoint = new XYZ(0, 12, 0), RadiusRatio = 0.4, Normal = tiltedN, StartParameter = 0, EndParameter = 2 * Math.PI };
                var tLw = new LwPolyline { Normal = tiltedN, Elevation = 5 };
                tLw.Vertices.Add(new LwPolyline.Vertex(new XY(10, 10)) { Bulge = 0.25 });
                tLw.Vertices.Add(new LwPolyline.Vertex(new XY(50, 10)));
                doc.ModelSpace.Entities.Add(tArc);
                doc.ModelSpace.Entities.Add(tCir);
                doc.ModelSpace.Entities.Add(tEl);
                doc.ModelSpace.Entities.Add(tLw);
                var negArc = new Arc { Center = new XYZ(30, 20, 5), Radius = 12, StartAngle = 0.0, EndAngle = Math.PI, Normal = new XYZ(0, 0, -1) };
                doc.ModelSpace.Entities.Add(negArc);
                DwgHelpers.SaveDocumentVerified(doc, src, overwriteExisting: false, validateGeometry: true);

                var srcDoc = DwgHelpers.LoadDocumentFromDisk(src, null);
                var sArc = srcDoc.ModelSpace.Entities.OfType<Arc>().Single(a => a.Normal.X > 0.1);
                XYZ sStartWcs = ArcWorldPt(sArc, sArc.StartAngle);
                XYZ sEndWcs = ArcWorldPt(sArc, sArc.EndAngle);
                var sNegArc = srcDoc.ModelSpace.Entities.OfType<Arc>().Single(a => a.Normal.Z < -0.5);
                XYZ nStartWcs = ArcWorldPt(sNegArc, sNegArc.StartAngle);
                XYZ nMidWcs = ArcWorldPt(sNegArc, sNegArc.StartAngle + Math.PI / 2.0);
                var sLw = srcDoc.ModelSpace.Entities.OfType<LwPolyline>().Single();
                ProceduralGeometry.GetArbitraryAxisBasis(sLw.Normal, out var lax, out var lay, out var laz);
                XYZ lw0Wcs = Add3(Add3(Scale3(lax, sLw.Vertices[0].Location.X), Scale3(lay, sLw.Vertices[0].Location.Y)), Scale3(laz, sLw.Elevation));

                DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = src,
                    ["output_path"] = out90,
                    ["operations"] = new JArray(new JObject
                    {
                        ["action"] = "rotate", ["select_all"] = true,
                        ["base_point"] = new JArray(0, 0), ["angle_deg"] = 90
                    })
                });

                var after = DwgHelpers.LoadDocumentFromDisk(out90, null).ModelSpace.Entities;
                var aArc = after.OfType<Arc>().Single(a => a.Normal.Y > 0.1);
                check(Near(aArc.Radius, 12) && NearPt3(aArc.Normal, new XYZ(0, 0.6, 0.8)) &&
                      NearPt3(ArcWorldPt(aArc, aArc.StartAngle), RotWorldPt(sStartWcs, 0, 0, 90)) &&
                      NearPt3(ArcWorldPt(aArc, aArc.EndAngle), RotWorldPt(sEndWcs, 0, 0, 90)),
                    $"Tilted Arc +90° mismatch: N={aArc.Normal}, R={aArc.Radius}");

                var aCir = after.OfType<Circle>().Single(c => !(c is Arc));
                check(Near(aCir.Radius, 12) && NearPt3(aCir.Normal, new XYZ(0, 0.6, 0.8)),
                    $"Tilted Circle +90° corrupted radius={aCir.Radius} or normal={aCir.Normal}");

                var aEl = after.OfType<Ellipse>().Single();
                check(NearPt3(aEl.Center, new XYZ(-20, 30, 5)) &&
                      NearPt3(aEl.MajorAxisEndPoint, new XYZ(-12, 0, 0)) &&
                      NearPt3(aEl.Normal, new XYZ(0, 0.6, 0.8)) &&
                      Math.Abs(Dot3(aEl.MajorAxisEndPoint, aEl.Normal)) < 1e-6,
                    $"Tilted Ellipse +90° mismatch: C={aEl.Center}, Maj={aEl.MajorAxisEndPoint}, N={aEl.Normal}");

                var aLw = after.OfType<LwPolyline>().Single();
                ProceduralGeometry.GetArbitraryAxisBasis(aLw.Normal, out var alax, out var alay, out var alaz);
                XYZ lw0After = Add3(Add3(Scale3(alax, aLw.Vertices[0].Location.X), Scale3(alay, aLw.Vertices[0].Location.Y)), Scale3(alaz, aLw.Elevation));
                check(NearPt3(aLw.Normal, new XYZ(0, 0.6, 0.8)) &&
                      NearPt3(lw0After, RotWorldPt(lw0Wcs, 0, 0, 90)) &&
                      Near(aLw.Vertices[0].Bulge, 0.25),
                    $"Tilted LwPolyline +90° mismatch: N={aLw.Normal}, v0={lw0After}");

                var aNegArc = after.OfType<Arc>().Single(a => a.Normal.Z < -0.5);
                check(NearPt3(ArcWorldPt(aNegArc, aNegArc.StartAngle), RotWorldPt(nStartWcs, 0, 0, 90)) &&
                      NearPt3(ArcWorldPt(aNegArc, aNegArc.StartAngle + Math.PI / 2.0), RotWorldPt(nMidWcs, 0, 0, 90)),
                    $"Minus-Z Arc +90° mismatch: S={aNegArc.StartAngle}, E={aNegArc.EndAngle}");
            }

            // 4. Unsupported tilted TextEntity must be rejected BEFORE mutating anything
            {
                string src = Path.Combine(dir, "unsupported_text.dwg");
                string outBad = Path.Combine(dir, "unsupported_text_out.dwg");
                var doc = new CadDocument();
                doc.ModelSpace.Entities.Add(new Line(new XYZ(0, 0, 0), new XYZ(10, 0, 0)));
                doc.ModelSpace.Entities.Add(new TextEntity { InsertPoint = new XYZ(5, 5, 0), Height = 2, Value = "T", Normal = new XYZ(0.6, 0, 0.8) });
                DwgHelpers.SaveDocumentVerified(doc, src, overwriteExisting: false, validateGeometry: false);
                bool rejected = false;
                try
                {
                    DwgGeometryModifier.ModifyGeometry(new JObject
                    {
                        ["file_path"] = src,
                        ["output_path"] = outBad,
                        ["overwrite_existing"] = false,
                        ["operations"] = new JArray(new JObject
                        {
                            ["action"] = "rotate", ["select_all"] = true,
                            ["base_point"] = new JArray(0, 0), ["angle_deg"] = 90
                        })
                    });
                }
                catch (ArgumentException ex)
                {
                    rejected = ex.Message.Contains("нормалью");
                }
                check(rejected && !File.Exists(outBad), "Tilted TextEntity rotation must fail cleanly before writing");
            }
        }
    }
}
