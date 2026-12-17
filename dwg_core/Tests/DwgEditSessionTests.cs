using System;
using System.IO;
using System.Linq;
using System.Threading;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Diff;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class DwgEditSessionTests
    {
        public static void CheckAtomicAndUndo(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad04_session_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "base.dwg");
            string failedPreview = Path.Combine(dir, "failed_preview.dwg");
            string step1Preview = Path.Combine(dir, "step1_preview.dwg");
            string undoAllOut = Path.Combine(dir, "undo_all.dwg");
            string redo1Out = Path.Combine(dir, "redo1.dwg");
            string existingTarget = Path.Combine(dir, "existing.dwg");
            string commitOut = Path.Combine(dir, "committed.dwg");

            var doc = new CadDocument();
            var line = new Line(new XYZ(0, 0, 0), new XYZ(100, 0, 0));
            var circle = new Circle { Center = new XYZ(50, 50, 0), Radius = 15 };
            doc.ModelSpace.Entities.Add(line);
            doc.ModelSpace.Entities.Add(circle);
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);
            byte[] srcBytes = File.ReadAllBytes(source);
            string hLine = DwgHelpers.FormatHandle(line.Handle);

            File.WriteAllText(existingTarget, "DO_NOT_OVERWRITE");
            byte[] existingSentinel = File.ReadAllBytes(existingTarget);

            var session = DwgEditSession.Open(source);
            string initSha = session.CurrentSha256;

            // 1. Atomic rollback when op[1] fails after valid op[0]
            var badBatch = new JArray(
                new JObject { ["action"] = "move", ["handle"] = hLine, ["delta"] = new JArray(25, 0) },
                new JObject { ["action"] = "unknown_cad04_op" }
            );
            var badRes = session.ApplyBatch(badBatch);
            check(!badRes.Success && badRes.FailedOperationIndex == 1 && session.CurrentSha256 == initSha && !session.CanUndo,
                $"CAD04 expected atomic failure at index 1: success={badRes.Success}, idx={badRes.FailedOperationIndex}, err={badRes.Error}");
            session.ExportPreviewDraft(failedPreview);
            var diffFailed = DwgDiffer.DiffDrawings(new JObject
            {
                ["file_old"] = source,
                ["file_new"] = failedPreview,
                ["render_diff_png"] = false
            });
            check(diffFailed.Value<bool>("identical") && diffFailed.Value<int>("total_changes") == 0,
                $"CAD04 failed batch leaked mutation into preview draft: {diffFailed}");

            // 2. Cancellation rollback
            using (var cts = new CancellationTokenSource())
            {
                cts.Cancel();
                var cancelRes = session.ApplyBatch(new JArray(
                    new JObject { ["action"] = "move", ["handle"] = hLine, ["delta"] = new JArray(10, 0) }), cts.Token);
                check(!cancelRes.Success && cancelRes.Cancelled && session.CurrentSha256 == initSha,
                    "CAD04 expected pre-cancelled batch to roll back without changing session state");
            }

            // 3. Apply batch 1 -> export preview -> apply batch 2 -> Undo twice -> Redo once
            var batch1 = new JArray(
                new JObject { ["action"] = "move", ["handle"] = hLine, ["delta"] = new JArray(20, 10) }
            );
            var r1 = session.ApplyBatch(batch1);
            check(r1.Success && !r1.NoEffectiveChanges && session.CanUndo && !session.CanRedo,
                $"CAD04 batch 1 failed: {r1.Error}");
            session.ExportPreviewDraft(step1Preview);

            var batch2 = new JArray(
                new JObject
                {
                    ["action"] = "add",
                    ["entities"] = new JArray(new JObject { ["type"] = "circle", ["center"] = new JArray(200, 50), ["radius"] = 12 })
                }
            );
            var r2 = session.ApplyBatch(batch2);
            check(r2.Success && session.UndoCount == 2 && session.Journal.Count == 2,
                $"CAD04 batch 2 failed: {r2.Error}");

            check(session.Undo() && session.Undo() && !session.CanUndo && session.RedoCount == 2,
                "CAD04 undo twice failed");
            session.ExportPreviewDraft(undoAllOut);
            var diffUndoAll = DwgDiffer.DiffDrawings(new JObject
            {
                ["file_old"] = source,
                ["file_new"] = undoAllOut,
                ["tolerance"] = 0.05,
                ["render_diff_png"] = false
            });
            check(diffUndoAll.Value<bool>("identical") && diffUndoAll.Value<int>("total_changes") == 0,
                $"CAD04 double undo did not return equivalent geometry to base: {diffUndoAll}");

            check(session.Redo() && session.CanUndo && session.CanRedo, "CAD04 redo failed");
            session.ExportPreviewDraft(redo1Out);
            var diffRedo1 = DwgDiffer.DiffDrawings(new JObject
            {
                ["file_old"] = step1Preview,
                ["file_new"] = redo1Out,
                ["tolerance"] = 0.05,
                ["render_diff_png"] = false
            });
            check(diffRedo1.Value<bool>("identical") && diffRedo1.Value<int>("total_changes") == 0,
                $"CAD04 redo geometry mismatch vs step1 preview: {diffRedo1}");

            // 4. Guards: cannot overwrite source or existing target when overwriteExisting=false
            bool srcOverwriteBlocked = false;
            try { session.CommitToCopy(source, overwriteExisting: true); }
            catch (InvalidOperationException) { srcOverwriteBlocked = true; }
            check(srcOverwriteBlocked, "CAD04 session allowed overwriting SourcePath");

            bool existingBlocked = false;
            try { session.CommitToCopy(existingTarget, overwriteExisting: false); }
            catch (IOException) { existingBlocked = true; }
            check(existingBlocked && existingSentinel.SequenceEqual(File.ReadAllBytes(existingTarget)),
                "CAD04 session breached overwriteExisting=false");

            string committed = session.CommitToCopy(commitOut, overwriteExisting: false, verifyBaseRevision: true);
            check(File.Exists(committed) && srcBytes.SequenceEqual(File.ReadAllBytes(source)),
                "CAD04 commit failed or mutated source file");
        }

        public static void CheckRevisionAndProxy(string root, Action<bool, string> check)
        {
            string dir = Directory.CreateDirectory(
                Path.Combine(root, "cad04_revproxy_" + Guid.NewGuid().ToString("N"))).FullName;
            string source = Path.Combine(dir, "rev_src.dwg");
            string staleOut = Path.Combine(dir, "stale_out.dwg");
            string proxyDwg = Path.Combine(dir, "proxy_table.dwg");

            // 1. Stale revision detection
            var doc = new CadDocument();
            var ln = new Line(XYZ.Zero, new XYZ(40, 0, 0));
            doc.ModelSpace.Entities.Add(ln);
            DwgHelpers.SaveDocument(doc, source, overwriteExisting: false);

            var session = DwgEditSession.Open(source);
            var batch = new JArray(new JObject
            {
                ["action"] = "move",
                ["handle"] = DwgHelpers.FormatHandle(ln.Handle),
                ["delta"] = new JArray(5, 5)
            });
            check(session.ApplyBatch(batch).Success, "CAD04 expected valid batch to apply");

            // External modification alters source SHA-256 on disk
            var extDoc = DwgHelpers.LoadDocumentFromDisk(source, null);
            extDoc.ModelSpace.Entities.Add(new Circle { Center = new XYZ(10, 10, 0), Radius = 3 });
            DwgHelpers.SaveDocument(extDoc, source, overwriteExisting: true);

            bool staleRejected = false;
            try { session.CommitToCopy(staleOut, overwriteExisting: false, verifyBaseRevision: true); }
            catch (InvalidOperationException ex) { staleRejected = ex.Message.Contains("stale_revision"); }
            check(staleRejected && !File.Exists(staleOut),
                "CAD04 CommitToCopy must reject stale base revision without creating output file");

            // 2. Proxy / unsupported complex-table guard
            var pDoc = new CadDocument();
            var customTblBlk = new BlockRecord("*CUSTOM_VENDOR_TBL");
            customTblBlk.Entities.Add(new Line(XYZ.Zero, new XYZ(10, 0, 0)));
            pDoc.BlockRecords.Add(customTblBlk);
            var tbl = new TableEntity(customTblBlk);
            pDoc.ModelSpace.Entities.Add(tbl);
            DwgHelpers.SaveDocument(pDoc, proxyDwg, overwriteExisting: false);
            byte[] proxySrcBytes = File.ReadAllBytes(proxyDwg);

            bool proxyBlocked = false;
            try { DwgEditSession.Open(proxyDwg, allowProxySave: false); }
            catch (InvalidOperationException ex) { proxyBlocked = ex.Message.Contains("needs_autocad_backend"); }
            check(proxyBlocked, "CAD04 Open must refuse proxy/complex table drawing when allowProxySave=false");

            var allowedSession = DwgEditSession.Open(proxyDwg, allowProxySave: true);
            check(allowedSession.HasProxies && allowedSession.AllowProxySave &&
                  proxySrcBytes.SequenceEqual(File.ReadAllBytes(proxyDwg)),
                "CAD04 Open with allowProxySave=true failed or altered source");
        }
    }
}
