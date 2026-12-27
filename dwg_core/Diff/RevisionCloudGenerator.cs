using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Diff
{
    /// <summary>
    /// Automatically draws GOST revision clouds (LwPolyline with outward arc bulges + SPDS_REV_TRIANGLE)
    /// around either automatically detected diff clusters (file_old vs file_new) or explicit zones/bboxes,
    /// and optionally fills the revision row in the GOST title block. (op: "add_revision_clouds")
    /// </summary>
    internal static class RevisionCloudGenerator
    {
        public static JObject AddRevisionClouds(JObject req)
        {
            string targetPath = (req.Value<string>("file_path") ?? req.Value<string>("file_new") ?? "").Trim();
            string oldPath = (req.Value<string>("file_old") ?? req.Value<string>("file_path_old") ?? "").Trim();
            string outputPath = (req.Value<string>("output_path") ?? "").Trim();
            string layoutName = (req.Value<string>("layout") ?? "").Trim();
            string revNumber = (req.Value<string>("rev_number") ?? req.Value<string>("rev") ?? "1").Trim();
            string layerName = (req.Value<string>("layer") ?? "СПДС_Изменения").Trim();
            bool force = req.Value<bool?>("force") ?? false;
            double? tol = req.Value<double?>("tolerance"); // mm, null = default
            double clusterMargin = req.Value<double?>("cluster_margin") ?? -1.0;

            if (string.IsNullOrEmpty(targetPath))
                throw new ArgumentException("Параметр file_path (или file_new) обязателен для add_revision_clouds.");
            if (string.IsNullOrEmpty(outputPath))
            {
                string dir = System.IO.Path.GetDirectoryName(System.IO.Path.GetFullPath(targetPath)) ?? System.IO.Path.GetTempPath();
                string baseNm = System.IO.Path.GetFileNameWithoutExtension(targetPath);
                string ext = System.IO.Path.GetExtension(targetPath);
                if (string.IsNullOrEmpty(ext)) ext = ".dwg";
                outputPath = System.IO.Path.Combine(dir, $"{baseNm}_revcloud{ext}");
            }

            var zoneBoxes = new List<(Box2D box, string rev)>();

            // Mode A: Explicit zones / bboxes provided
            if (req["zones"] is JArray zArr && zArr.Count > 0)
            {
                foreach (var zt in zArr.OfType<JObject>())
                {
                    if (zt["bbox"] is JArray bb && bb.Count >= 4)
                    {
                        var box = new Box2D(
                            Math.Min(bb[0].Value<double>(), bb[2].Value<double>()),
                            Math.Min(bb[1].Value<double>(), bb[3].Value<double>()),
                            Math.Max(bb[0].Value<double>(), bb[2].Value<double>()),
                            Math.Max(bb[1].Value<double>(), bb[3].Value<double>()));
                        zoneBoxes.Add((box, (zt.Value<string>("rev_number") ?? revNumber).Trim()));
                    }
                }
            }
            // Mode B: Auto-detect from file_old vs targetPath via DwgDiffer
            // Never draw a revision cloud around the GOST Title Block itself!
            int skippedStampZones = 0;
            if (zoneBoxes.Count == 0 && !string.IsNullOrEmpty(oldPath))
            {
                var diff = DwgDiffer.ComputeDiff(oldPath, targetPath, layoutName, tol, clusterMargin);
                foreach (var cl in diff.Clusters)
                {
                    bool onlyTitleBlock = cl.Changes.Count > 0 && cl.Changes.All(ch =>
                    {
                        string bn = (ch.NewInfo?.BlockName ?? ch.OldInfo?.BlockName ?? "");
                        string lyr = (ch.NewInfo?.Layer ?? ch.OldInfo?.Layer ?? "");
                        return bn.IndexOf("Штамп", StringComparison.OrdinalIgnoreCase) >= 0 ||
                               lyr.IndexOf("Штамп", StringComparison.OrdinalIgnoreCase) >= 0;
                    });
                    if (onlyTitleBlock)
                    {
                        skippedStampZones++;
                        continue;
                    }
                    zoneBoxes.Add((cl.Bounds, revNumber));
                }
            }
            else if (zoneBoxes.Count == 0)
            {
                throw new ArgumentException("Укажите либо file_old (для автопоиска зон изменений), либо массив zones.");
            }

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(targetPath, warnings, forMutation: true);
            var proxies = DwgHelpers.DetectProxies(doc);

            if (proxies.HasProxies && !force)
            {
                return new JObject
                {
                    ["saved"] = false,
                    ["needs_autocad_backend"] = true,
                    ["has_proxies"] = true,
                    ["proxy_entity_count"] = proxies.ProxyEntityCount,
                    ["message"] = "Чертёж содержит прокси-объекты/спецэлементы. Расстановка облаков изменений остановлена (force=true или AutoCAD Core Console)."
                };
            }

            var lay = SpatialIndexer.ResolveLayout(doc, layoutName);
            var cloudLayer = GostStandards.EnsureLayer(doc, layerName);
            double scaleDenom = GostStandards.ParseScaleDenominator(req["scale_denominator"] ?? req["scale"], lay.IsPaperSpace ? 1.0 : 100.0);
            double effScale = Math.Max(1.0, scaleDenom);

            double pad = req.Value<double?>("padding") ?? (4.5 * effScale);
            double arcLen = req.Value<double?>("arc_length") ?? (8.0 * effScale);

            var createdHandles = new JArray();
            var cloudsInfo = new JArray();

            foreach (var (rawBox, rev) in zoneBoxes)
            {
                var padded = rawBox.Inflate(pad);
                if (padded.Width < 12 * effScale)
                    padded = padded.Inflate((12 * effScale - padded.Width) * 0.5, 0);
                if (padded.Height < 12 * effScale)
                    padded = padded.Inflate(0, (12 * effScale - padded.Height) * 0.5);

                var spec = new JObject
                {
                    ["bbox"] = new JArray(padded.MinX, padded.MinY, padded.MaxX, padded.MaxY),
                    ["arc_length"] = arcLen,
                    ["rev_number"] = rev,
                    ["layer"] = layerName
                };

                var ents = PrimitiveBuilder.BuildRevisionCloud(doc, spec, effScale);
                foreach (var e in ents)
                {
                    e.Layer = cloudLayer;
                    lay.Block.Entities.Add(e);
                    if (e.Handle > 0)
                        createdHandles.Add(DwgHelpers.FormatHandle(e.Handle));
                }

                cloudsInfo.Add(new JObject
                {
                    ["rev_number"] = rev,
                    ["bbox"] = new JArray(
                        Math.Round(padded.MinX, 2), Math.Round(padded.MinY, 2),
                        Math.Round(padded.MaxX, 2), Math.Round(padded.MaxY, 2)),
                    ["entities_added"] = ents.Count
                });
            }

            // Optional title block revision update (if update_stamp=true): target Paper Space Title Blocks ONLY
            // (NEVER match SPDS_REV_TRIANGLE in ModelSpace!) and populate the first empty GOST revision row
            // (ИЗМ_1..4, КОЛУЧ_1..4, ЛИСТ_ИЗМ_1..4, ДОК_1..4, ДАТА_ИЗМ_1..4) or legacy IZM/NDOK/REV_DATE tags.
            int stampUpdated = 0;
            if (req.Value<bool?>("update_stamp") ?? false)
            {
                string revDoc = (req.Value<string>("rev_doc") ?? $"Изм.{revNumber}").Trim();
                string revDate = (req.Value<string>("rev_date") ?? DateTime.Now.ToString("MM.yy")).Trim();
                string revCountStr = cloudsInfo.Count.ToString(System.Globalization.CultureInfo.InvariantCulture);
                var paperLayouts = DwgHelpers.GetLayouts(doc).Where(l => l.IsPaperSpace).ToList();
                var targetLayouts = paperLayouts.Count > 0 ? paperLayouts : DwgHelpers.GetLayouts(doc);

                foreach (var l in targetLayouts)
                {
                    foreach (var ins in l.Block.Entities.OfType<Insert>())
                    {
                        if (ins.Attributes == null || ins.Attributes.Count == 0) continue;
                        string bName = (ins.Block?.Name ?? "").ToUpperInvariant();
                        if (bName.Contains("REV_TRIANGLE") || bName.Contains("AXIS") || bName.Contains("ROOM_TAG"))
                            continue;

                        // 1. Prefer structured GOST revision rows (ИЗМ_1 .. ИЗМ_4):
                        //    Idempotent by rev_number — if a row with the same revNumber already exists, update it in place
                        //    instead of creating duplicate ИЗМ_2 rows on repeated diff/cloud passes!
                        int targetRow = -1;
                        for (int rr = 1; rr <= 4; rr++)
                        {
                            var aIzm = ins.Attributes.FirstOrDefault(a => string.Equals(a?.Tag, $"ИЗМ_{rr}", StringComparison.OrdinalIgnoreCase));
                            if (aIzm == null) continue;
                            if (string.Equals((aIzm.Value ?? "").Trim(), revNumber, StringComparison.OrdinalIgnoreCase))
                            {
                                targetRow = rr;
                                break;
                            }
                            if (targetRow < 0 && string.IsNullOrWhiteSpace(aIzm.Value))
                                targetRow = rr;
                        }
                        if (targetRow > 0)
                        {
                            var aIzm = ins.Attributes.FirstOrDefault(a => string.Equals(a?.Tag, $"ИЗМ_{targetRow}", StringComparison.OrdinalIgnoreCase));
                            if (aIzm != null) { aIzm.Value = revNumber; stampUpdated++; }
                            var aKol = ins.Attributes.FirstOrDefault(a => string.Equals(a?.Tag, $"КОЛУЧ_{targetRow}", StringComparison.OrdinalIgnoreCase));
                            if (aKol != null && cloudsInfo.Count > 0) { aKol.Value = revCountStr; stampUpdated++; }
                            var aLst = ins.Attributes.FirstOrDefault(a => string.Equals(a?.Tag, $"ЛИСТ_ИЗМ_{targetRow}", StringComparison.OrdinalIgnoreCase));
                            if (aLst != null) { aLst.Value = "Зам."; stampUpdated++; }
                            var aDok = ins.Attributes.FirstOrDefault(a => string.Equals(a?.Tag, $"ДОК_{targetRow}", StringComparison.OrdinalIgnoreCase));
                            if (aDok != null) { aDok.Value = revDoc; stampUpdated++; }
                            var aDat = ins.Attributes.FirstOrDefault(a => string.Equals(a?.Tag, $"ДАТА_ИЗМ_{targetRow}", StringComparison.OrdinalIgnoreCase));
                            if (aDat != null) { aDat.Value = revDate; stampUpdated++; }
                            continue;
                        }

                        // 2. Fallback for third-party corporate stamps with single IZM/ИЗМ/NDOK/REV_DATE attributes
                        bool updatedIzm = false, updatedDoc = false, updatedDate = false;
                        foreach (var a in ins.Attributes)
                        {
                            string tag = (a.Tag ?? "").ToUpperInvariant();
                            if (!updatedIzm && (tag == "IZM" || tag == "ИЗМ"))
                            {
                                a.Value = revNumber;
                                stampUpdated++;
                                updatedIzm = true;
                            }
                            else if (!updatedDoc && (tag == "NDOK" || tag == "ДОК" || tag == "REV_DOC"))
                            {
                                a.Value = revDoc;
                                stampUpdated++;
                                updatedDoc = true;
                            }
                            else if (!updatedDate && (tag == "REV_DATE" || tag == "ДАТА_ИЗМ"))
                            {
                                a.Value = revDate;
                                stampUpdated++;
                                updatedDate = true;
                            }
                        }
                    }
                }
            }

            DwgHelpers.SaveDocument(doc, outputPath, warnings);

            return new JObject
            {
                ["saved"] = true,
                ["output_path"] = outputPath,
                ["layout"] = lay.Name,
                ["layer"] = layerName,
                ["rev_number"] = revNumber,
                ["clouds_added"] = cloudsInfo.Count,
                ["skipped_stamp_zones"] = skippedStampZones,
                ["stamp_attributes_updated"] = stampUpdated,
                ["clouds"] = cloudsInfo,
                ["parser_warnings"] = new JArray(warnings)
            };
        }
    }
}
