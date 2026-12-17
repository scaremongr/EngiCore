using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Scripting;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class CadScriptBenchmarkTests
    {
        public static void CheckBenchmarkAndLimits(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad09_script_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "base.dwg");
            string failOut = Path.Combine(dir, "script_fail_never_created.dwg");

            var baseDoc = new CadDocument();
            baseDoc.ModelSpace.Entities.Add(new Line(XYZ.Zero, new XYZ(100, 0, 0)));
            DwgHelpers.SaveDocument(baseDoc, source, overwriteExisting: false);
            byte[] srcBytes = File.ReadAllBytes(source);

            // 1. Compatibility matrix: closures, arrow functions, loops, try/catch, arrays/objects, cad.geom.*
            string matrixScript = @"
                let scaleFactor = 2;
                const offset = (v) => v * scaleFactor;
                function makeCounter(start) {
                    let c = start;
                    return () => { c = c + 1; return c; };
                }
                let nextId = makeCounter(0);
                let items = [];
                for (let i = 0; i < 4; i++) {
                    items.push(offset(i * 10));
                }
                let p1 = { x: 0, y: 0 };
                let p2 = cad.geom.offsetPoint(p1.x, p1.y, items[3], 0);
                let hit = cad.geom.intersectLines(0, 0, 60, 60, 0, 20, 60, 20);
                let mid = cad.geom.midpoint(p1.x, p1.y, p2.x, p2.y);
                let d = cad.geom.dist(p1.x, p1.y, p2.x, p2.y);
                let ang = cad.geom.angle(p1.x, p1.y, hit.x, hit.y);
                let caught = 0;
                try { throw 'sentinel'; } catch (e) { caught = 1; }
                cad.layer('SCRIPT_OUT', 3);
                cad.line(p1.x, p1.y, p2.x, p2.y);
                cad.circle(hit.x, hit.y, d / 10);
                print('id=' + nextId() + ' d=' + d + ' ang=' + ang + ' caught=' + caught + ' midX=' + mid.x);
            ";

            var d1 = new CadDocument();
            var r1 = CadScriptEngine.Execute(d1, d1.ModelSpace, matrixScript, 50.0);
            var d2 = new CadDocument();
            var r2 = CadScriptEngine.Execute(d2, d2.ModelSpace, matrixScript, 50.0);
            check(r1.Success && r2.Success && r1.EntitiesCreated == 2 && r2.EntitiesCreated == 2 &&
                  r1.Logs.Count == 1 && r1.Logs[0] == r2.Logs[0] &&
                  r1.Logs[0].Contains("id=1 d=60 ang=45 caught=1 midX=30"),
                $"CAD09/CAD10 compatibility & determinism check failed: ok={r1.Success}, err={r1.Error}, logs={string.Join("|", r1.Logs)}");

            // Verify parallel intersection returns null
            var dPar = new CadDocument();
            var rPar = CadScriptEngine.Execute(dPar, dPar.ModelSpace,
                "let h = cad.geom.intersectLines(0,0,10,0, 0,5,10,5); print(h == null ? 'NULL' : 'NONNULL');", 1.0);
            check(rPar.Success && rPar.Logs.FirstOrDefault() == "NULL",
                $"CAD10 parallel intersectLines must return null: {rPar.Error}");

            // 2. Exact line diagnostic on syntax error & unsupported ES class construct
            var synDoc = new CadDocument();
            var synRes = CadScriptEngine.Execute(synDoc, synDoc.ModelSpace, "let a = 1;\nlet b = 2;\nlet bad = ;\n", 1.0);
            check(!synRes.Success && synRes.ErrorLine == 3,
                $"CAD10 expected syntax error on line 3, got line={synRes.ErrorLine}, err={synRes.Error}");

            var unsupDoc = new CadDocument();
            var unsupRes = CadScriptEngine.Execute(unsupDoc, unsupDoc.ModelSpace, "class UnsupportedEntity {}\n", 1.0);
            check(!unsupRes.Success && unsupRes.ErrorLine == 1,
                $"CAD09/CAD10 unsupported 'class' must fail explicitly with line diagnostic: line={unsupRes.ErrorLine}, err={unsupRes.Error}");

            // 3. Budget aborts: MaxOps, TimeoutMs, MaxCallDepth
            var opsDoc = new CadDocument();
            var opsRes = CadScriptEngine.Execute(opsDoc, opsDoc.ModelSpace, "while (true) { let x = 1; }", 1.0,
                maxOps: 150, timeoutMs: 2000);
            check(!opsRes.Success && opsRes.IsSandboxLimit,
                $"CAD09/CAD10 expected MaxOps IsSandboxLimit=true: {opsRes.Error}");

            var timeDoc = new CadDocument();
            var timeRes = CadScriptEngine.Execute(timeDoc, timeDoc.ModelSpace, "while (true) { let x = 1; }", 1.0,
                maxOps: int.MaxValue / 2, timeoutMs: 25);
            check(!timeRes.Success && timeRes.IsSandboxLimit,
                $"CAD09/CAD10 expected TimeoutMs IsSandboxLimit=true: {timeRes.Error}");

            var depthDoc = new CadDocument();
            var depthRes = CadScriptEngine.Execute(depthDoc, depthDoc.ModelSpace, "function rec(n) { return rec(n + 1); } rec(1);", 1.0,
                maxCallDepth: 12);
            check(!depthRes.Success && depthRes.IsSandboxLimit,
                $"CAD09/CAD10 expected MaxCallDepth IsSandboxLimit=true: {depthRes.Error}");

            // 4. Failed script inside DwgGeometryModifier mutates zero bytes on disk and creates no output DWG
            bool failedMod = false;
            try
            {
                DwgGeometryModifier.ModifyGeometry(new JObject
                {
                    ["file_path"] = source,
                    ["output_path"] = failOut,
                    ["overwrite_existing"] = false,
                    ["operations"] = new JArray(new JObject
                    {
                        ["action"] = "run_script",
                        ["code"] = "cad.circle(10, 10, 5); class UnsupportedInMidBatch {}"
                    })
                });
            }
            catch (ArgumentException) { failedMod = true; }
            check(failedMod && !File.Exists(failOut) && srcBytes.SequenceEqual(File.ReadAllBytes(source)),
                "CAD09/CAD10 script failure must not write output or mutate source DWG");
        }
    }
}
