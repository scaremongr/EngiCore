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
    }
}
