using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class Cad14BoqLoopTests
    {
        private sealed class BoqSpecItem
        {
            public string Pos;
            public string Name;
            public int Qty;
        }

        private sealed class BoqVariationResult
        {
            public bool ReleaseApproved;
            public int IterationsUsed;
            public int MissingItemsCount;
            public int ExtraItemsCount;
            public int UnresolvedOverlapsCount;
            public int ReopenedVerifiedQty;
        }

        public static void CheckBoqCritiqueLoop(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad14_boq_" + Guid.NewGuid().ToString("N"))).FullName;

            BoqVariationResult RunVariation(
                int varIdx,
                List<BoqSpecItem> boq,
                bool injectMissing,
                bool injectExtra,
                bool injectUnresolvableOverlap)
            {
                var doc = new CadDocument();
                var lay = GostSheetGenerator.GenerateSheet(doc, new JObject
                {
                    ["format"] = "A3",
                    ["landscape"] = true,
                    ["name"] = $"BOQ_Sheet_{varIdx}"
                });
                var blk = new BlockRecord("BOQ_EQUIP");
                blk.Entities.Add(new Line(new XYZ(-50, -50, 0), new XYZ(50, -50, 0)));
                blk.Entities.Add(new Line(new XYZ(50, -50, 0), new XYZ(50, 50, 0)));
                blk.Entities.Add(new Line(new XYZ(50, 50, 0), new XYZ(-50, 50, 0)));
                blk.Entities.Add(new Line(new XYZ(-50, 50, 0), new XYZ(-50, -50, 0)));
                doc.BlockRecords.Add(blk);

                // Populate initial schematic (possibly with injected defects to test critique loop!)
                int cursorX = 500;
                for (int bi = 0; bi < boq.Count; bi++)
                {
                    var item = boq[bi];
                    int spawnCount = (injectMissing && bi == 0) ? Math.Max(0, item.Qty - 1) : item.Qty;
                    for (int k = 0; k < spawnCount; k++)
                    {
                        var ins = new Insert(blk) { InsertPoint = new XYZ(cursorX, 1000, 0) };
                        ins.Attributes.Add(new AttributeEntity { Tag = "POS", Value = item.Pos });
                        doc.ModelSpace.Entities.Add(ins);
                        doc.ModelSpace.Entities.Add(new MText($"{item.Pos}")
                        {
                            InsertPoint = new XYZ(cursorX, 1120, 0),
                            Height = 80
                        });
                        cursorX += 300;
                    }
                }
                if (injectExtra)
                {
                    var extra = new Insert(blk) { InsertPoint = new XYZ(cursorX, 1000, 0) };
                    extra.Attributes.Add(new AttributeEntity { Tag = "POS", Value = "GHOST_X" });
                    doc.ModelSpace.Entities.Add(extra);
                }

                // Giant fixed obstacle surrounding a dense label cluster when testing unresolvable overlap block
                if (injectUnresolvableOverlap)
                {
                    var trapBlk = new BlockRecord("*T_AIDWG_TRAP");
                    trapBlk.Entities.Add(new Line(new XYZ(-20000, -20000, 0), new XYZ(20000, 20000, 0)));
                    doc.BlockRecords.Add(trapBlk);
                    var trap = new TableEntity(trapBlk) { InsertPoint = new XYZ(5000, 5000, 0) };
                    trap.Columns.Add(new TableEntity.Column { Width = 40000 });
                    trap.Rows.Add(new TableEntity.Row { Height = 40000 });
                    doc.ModelSpace.Entities.Add(trap);
                    for (int k = 0; k < 20; k++)
                    {
                        doc.ModelSpace.Entities.Add(new MText($"TRAPPED_NOTE_{k}")
                        {
                            InsertPoint = new XYZ(5000 + (k % 3) * 10, 5000 + (k / 3) * 10, 0),
                            Height = 200
                        });
                    }
                }

                var result = new BoqVariationResult();
                const int maxIterations = 3;
                for (int iter = 1; iter <= maxIterations; iter++)
                {
                    result.IterationsUsed = iter;

                    // 1. Audit schematic counts vs BOQ (exclude TableEntity which inherits Insert)
                    var actualCounts = doc.ModelSpace.Entities.OfType<Insert>()
                        .Where(i => !(i is TableEntity))
                        .Select(i => i.Attributes.FirstOrDefault(a => a.Tag == "POS")?.Value ?? "")
                        .Where(p => !string.IsNullOrEmpty(p))
                        .GroupBy(p => p, StringComparer.OrdinalIgnoreCase)
                        .ToDictionary(g => g.Key, g => g.Count(), StringComparer.OrdinalIgnoreCase);

                    int missing = 0;
                    foreach (var item in boq)
                    {
                        actualCounts.TryGetValue(item.Pos, out int have);
                        if (have < item.Qty) missing += (item.Qty - have);
                    }
                    int extraCnt = 0;
                    foreach (var kv in actualCounts)
                    {
                        var exp = boq.FirstOrDefault(b => b.Pos.Equals(kv.Key, StringComparison.OrdinalIgnoreCase));
                        int expQ = exp?.Qty ?? 0;
                        if (kv.Value > expQ) extraCnt += (kv.Value - expQ);
                    }

                    // 2. Sync specification table cleanly without duplication
                    var rowsJson = new JArray();
                    foreach (var item in boq)
                    {
                        actualCounts.TryGetValue(item.Pos, out int have);
                        rowsJson.Add(new JArray(item.Pos, item.Name, have.ToString()));
                    }
                    GostTableGenerator.UpsertTable(doc, lay.AssociatedBlock, $"BOQ_TBL_{varIdx}", new JObject
                    {
                        ["title"] = $"Спецификация {varIdx}",
                        ["pos"] = new JArray(30, 260),
                        ["headers"] = new JArray("Поз.", "Наименование", "Кол."),
                        ["rows"] = rowsJson,
                        ["raw_units"] = true,
                        ["col_widths"] = new JArray(25, 110, 25)
                    }, 1.0);

                    // 3. Sheet & model overlap check
                    var modelLayReport = AnnotationLayoutSolver.ResolveOverlapsDetailed(doc.ModelSpace);
                    var paperLayReport = AnnotationLayoutSolver.ResolveOverlapsDetailed(lay.AssociatedBlock);

                    result.MissingItemsCount = missing;
                    result.ExtraItemsCount = extraCnt;
                    result.UnresolvedOverlapsCount = modelLayReport.UnresolvedOverlaps.Count + paperLayReport.UnresolvedOverlaps.Count;

                    if (missing == 0 && extraCnt == 0 && result.UnresolvedOverlapsCount == 0)
                    {
                        result.ReleaseApproved = true;
                        break;
                    }

                    // Critique auto-fix pass: add missing inserts, remove extra inserts
                    foreach (var item in boq)
                    {
                        actualCounts.TryGetValue(item.Pos, out int have);
                        while (have < item.Qty)
                        {
                            var ins = new Insert(blk) { InsertPoint = new XYZ(cursorX, 1000, 0) };
                            ins.Attributes.Add(new AttributeEntity { Tag = "POS", Value = item.Pos });
                            doc.ModelSpace.Entities.Add(ins);
                            cursorX += 300;
                            have++;
                        }
                    }
                    foreach (var extraIns in doc.ModelSpace.Entities.OfType<Insert>().Where(i => !(i is TableEntity)).ToList())
                    {
                        string pos = extraIns.Attributes.FirstOrDefault(a => a.Tag == "POS")?.Value ?? "";
                        var exp = boq.FirstOrDefault(b => b.Pos.Equals(pos, StringComparison.OrdinalIgnoreCase));
                        int cur = doc.ModelSpace.Entities.OfType<Insert>().Where(i => !(i is TableEntity)).Count(i =>
                            (i.Attributes.FirstOrDefault(a => a.Tag == "POS")?.Value ?? "").Equals(pos, StringComparison.OrdinalIgnoreCase));
                        if (exp == null || cur > exp.Qty)
                            doc.ModelSpace.Entities.Remove(extraIns);
                    }
                }

                string dwgOut = Path.Combine(dir, $"boq_{varIdx}.dwg");
                DwgHelpers.SaveDocument(doc, dwgOut, overwriteExisting: false);
                var reopened = DwgHelpers.LoadDocumentFromDisk(dwgOut, null);
                result.ReopenedVerifiedQty = reopened.ModelSpace.Entities.OfType<Insert>().Count(i => !(i is TableEntity));

                // Ensure UpsertTable never duplicated tables
                var rLay = reopened.Layouts.First(l => l.IsPaperSpace);
                check(rLay.AssociatedBlock.Entities.OfType<TableEntity>().Count() == 1,
                    $"CAD14 variation {varIdx} duplicated specification table");

                return result;
            }

            // 10 synthetic BOQ variations: 8 fixable variants + 2 unresolvable variants blocked from auto-release
            for (int v = 0; v < 10; v++)
            {
                var boq = new List<BoqSpecItem>
                {
                    new BoqSpecItem { Pos = "QF1", Name = $"Breaker {v+1}", Qty = (v % 3) + 1 },
                    new BoqSpecItem { Pos = "KM1", Name = $"Contactor {v+1}", Qty = (v % 2) + 2 }
                };
                int expectedTotal = boq.Sum(b => b.Qty);

                bool injectMissing = (v % 2 == 1);
                bool injectExtra = (v % 3 == 1);
                bool unresolvable = (v >= 8);

                var res = RunVariation(v, boq, injectMissing, injectExtra, unresolvable);
                if (unresolvable)
                {
                    check(!res.ReleaseApproved && res.UnresolvedOverlapsCount > 0 && res.IterationsUsed == 3,
                        $"CAD14 unresolvable variation {v} must block release after 3 iterations (approved={res.ReleaseApproved}, overlaps={res.UnresolvedOverlapsCount}, iters={res.IterationsUsed})");
                }
                else
                {
                    check(res.ReleaseApproved && res.MissingItemsCount == 0 && res.ExtraItemsCount == 0 &&
                          res.UnresolvedOverlapsCount == 0 && res.ReopenedVerifiedQty == expectedTotal &&
                          res.IterationsUsed <= 3,
                        $"CAD14 variation {v} failed convergence or reopen count check (qty={res.ReopenedVerifiedQty}/{expectedTotal})");
                }
            }
        }
    }
}
