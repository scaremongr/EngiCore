using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder.Macros
{
    /// <summary>
    /// Generates complete Paper Space GOST R 21.101-2020 engineering sheets:
    /// - Any GOST 2.301 format (A4..A0 and multiples A4x3, A3x3, etc., portrait/landscape);
    /// - Outer paper cut border + inner 0.6 mm frame with 20 / 5 / 5 / 5 mm margins;
    /// - Left-margin additional archive & approval stamp block (Инв. № подл. / Согласовано);
    /// - Main attributed title blocks Form 3 (185x55), Form 4 (185x130), Form 5 (185x40), Form 6 (185x15);
    /// - Configured Paper Space Viewport centered on ModelSpace at an exact GOST 2.302 scale;
    /// - Optional general notes / specification tables directly on the sheet.
    /// </summary>
    internal static class GostSheetGenerator
    {
        public static Layout GenerateSheet(
            CadDocument doc,
            JObject spec,
            int sheetSequenceIndex = 1,
            double defaultModelScale = 100.0,
            IList<JObject> dockedTables = null)
        {
            if (doc == null || spec == null) return null;

            var profile = DrawingStandardProfile.ResolveFromToken(spec["standard_profile"], strictString: true);
            string defaultPrefix = string.IsNullOrWhiteSpace(profile.DefaultSheetNamePrefix)
                ? "Лист"
                : profile.DefaultSheetNamePrefix;
            string layoutName = (spec.Value<string>("name") ?? spec.Value<string>("layout") ?? $"{defaultPrefix} {sheetSequenceIndex}").Trim();
            string formatSpec = spec.Value<string>("format") ?? spec.Value<string>("paper_format") ?? profile.DefaultPaperFormat ?? "A3";
            bool? landOv = null;
            if (spec["landscape"] != null)
                landOv = spec.Value<bool>("landscape");
            else if (!string.IsNullOrEmpty(spec.Value<string>("orientation")))
                landOv = !spec.Value<string>("orientation").Trim().Equals("portrait", StringComparison.OrdinalIgnoreCase);

            var paper = GostStandards.ResolvePaperSize(
                formatSpec,
                landOv,
                PrimitiveBuilder.ToDouble(spec["width_mm"]),
                PrimitiveBuilder.ToDouble(spec["height_mm"]));

            int? explicitForm = spec.Value<int?>("stamp_form") ?? spec.Value<int?>("form");
            bool hasMassSpec = !string.IsNullOrWhiteSpace(spec.Value<string>("mass")) ||
                               !string.IsNullOrWhiteSpace((spec["title_block"] as JObject)?.Value<string>("mass"));
            if (explicitForm.HasValue && (explicitForm < 1 || explicitForm > 6))
            {
                BuildNotes.Warn($"Форма основной надписи {explicitForm} не поддерживается (есть 1–6), взята форма 3.");
                explicitForm = 3;
            }
            int formNum = explicitForm ?? (hasMassSpec ? 1 : 3); // Form 1 (ESKD 185x55 with Mass/Material), Form 3 (SPDS 185x55)
            if (formNum != 1 && (formNum < 3 || formNum > 6)) formNum = 3;

            bool overwriteLayout = spec.Value<bool?>("overwrite_layout") ?? false;
            Layout layout = AcquireOrCreatePaperLayout(doc, layoutName, sheetSequenceIndex, overwriteLayout);
            ConfigureLayoutPageSetup(layout, paper);

            var pBlock = layout.AssociatedBlock;

            bool preserveUserLayers = spec.Value<bool?>("preserve_user_layers") ?? false;
            var toClear = pBlock.Entities.Where(e =>
            {
                if (e is Viewport vp && vp.RepresentsPaper) return false;
                if (!preserveUserLayers) return true;
                if (e is Viewport || e is TableEntity) return true;
                if (e is Insert ins && DrawingStandardProfile.IsTitleBlockName(ins.Block?.Name))
                    return true;
                string elyr = (e.Layer?.Name ?? "").Trim();
                if (elyr.StartsWith("IR_", StringComparison.OrdinalIgnoreCase) ||
                    DrawingStandardProfile.IsStampOrFrameLayer(elyr) ||
                    elyr.StartsWith("ГОСТ_", StringComparison.OrdinalIgnoreCase) ||
                    elyr.StartsWith("GOST_", StringComparison.OrdinalIgnoreCase) ||
                    elyr.StartsWith("SPDS_", StringComparison.OrdinalIgnoreCase) ||
                    elyr.StartsWith("СПДС_", StringComparison.OrdinalIgnoreCase) ||
                    elyr.Equals("Видовые_Экраны", StringComparison.OrdinalIgnoreCase) ||
                    elyr.Equals("VIEWPORT", StringComparison.OrdinalIgnoreCase) ||
                    elyr.Equals(profile.StampThickLayer, StringComparison.OrdinalIgnoreCase) ||
                    elyr.Equals(profile.StampThinLayer, StringComparison.OrdinalIgnoreCase) ||
                    elyr.Equals(profile.ViewportLayer, StringComparison.OrdinalIgnoreCase))
                    return true;
                return false;
            }).ToList();
            foreach (var old in toClear)
                pBlock.Entities.Remove(old);

            var lyrThick = GostStandards.EnsureLayer(doc, profile.StampThickLayer, 7, 0.60);
            var lyrThin = GostStandards.EnsureLayer(doc, profile.StampThinLayer, 7, 0.20);
            var lyrVp = GostStandards.EnsureLayer(doc, profile.ViewportLayer, 8, 0.09, "Continuous", plottable: false);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);

            double W = paper.WidthMm;
            double H = paper.HeightMm;
            double mmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;

            // Texts and dimensions are sized for the scale of the drawing: the view keeps it while the drawing fits.
            double SheetScale(Box2D box, double margin, double vpW, double vpH)
            {
                double w = box.Width * mmPerUnit, h = box.Height * mmPerUnit;
                double current = defaultModelScale;
                bool given = spec.Value<bool?>("_drawing_scale_given") ?? false, paperSized = spec.Value<bool?>("_paper_sized") ?? false;
                bool fits = w <= vpW * current && h <= vpH * current;
                double fit = PickAutoGostScale(w * margin, h * margin, vpW, vpH, current);
                if (fits && (given || paperSized)) fit = current;
                else if (given) fit = PickAutoGostScale(w * 1.02, h * 1.02, vpW, vpH, current);
                var ask = BuildNotes.Fit;
                string larger = fits ? null : FormatFor(w / current, h / current, vpW, vpH);
                if (paperSized)
                {
                    if (fits) return current;
                    if (ask != null && larger != null && spec["format"] == null && spec["paper_format"] == null)
                    {
                        ask.Format = larger;
                        ask.ChangeFormat = true;
                        return fit;
                    }
                }
                else if (ask != null)
                {
                    ask.Scale = Math.Max(ask.Scale, fit);
                    if (!fits) ask.Format = larger;
                    return fit;
                }
                if (!fits && (given || paperSized))
                    BuildNotes.Warn($"Лист «{layoutName}»: чертёж не помещается на формате {paper.FormatName}, вид уменьшен в {(fit / current).ToString("0.##", System.Globalization.CultureInfo.GetCultureInfo("ru-RU"))} раза, тексты и размеры на бумаге мельче 2,5 мм." +
                                    (larger != null ? $" Возьмите формат {larger}." : " Разделите чертёж на несколько листов."));
                return fit;
            }
            // The smallest format that leaves enough room, with the same tables and title block.
            string FormatFor(double paperW, double paperH, double vpW, double vpH)
            {
                foreach (var name in new[] { "A3", "A2", "A1", "A0" })
                {
                    var p = GostStandards.ResolvePaperSize(name, true);
                    if (p.WidthMm > paper.WidthMm && paperW <= vpW + p.WidthMm - paper.WidthMm && paperH <= vpH + p.HeightMm - paper.HeightMm) return name;
                }
                return null;
            }
            // Places taken by tables, notes, the title block and the entities of the sheet.
            var occupied = new List<Box2D>();
            void WarnIfCut(Box2D box, double scale, double vpW, double vpH)
            {
                double w = box.Width * mmPerUnit / scale, h = box.Height * mmPerUnit / scale;
                if (w > vpW * 1.005 || h > vpH * 1.005)
                    BuildNotes.Warn(FormattableString.Invariant($"Лист «{layoutName}»: в масштабе {GostStandards.FormatScaleLabel(scale)} чертёж занимает {w:0}×{h:0} мм, а вид {vpW:0}×{vpH:0} мм. Чертёж обрезан: возьмите другой масштаб или формат."));
            }

            // 1. Outer paper cut boundary (thin 0.2 mm)
            pBlock.Entities.Add(MakeRect(0, 0, W, H, lyrThin, 0.18));

            // 2. Inner drawing frame (left/right/top/bottom margins from active profile)
            double LeftM = profile.MarginLeftMm, RightM = profile.MarginRightMm, TopM = profile.MarginTopMm, BotM = profile.MarginBottomMm;
            double innerW = W - LeftM - RightM;
            double innerH = H - TopM - BotM;
            pBlock.Entities.Add(MakeRect(LeftM, BotM, innerW, innerH, lyrThick, 0.60));

            // 2b. Optional ISO 5457 / ASME Y14.1 zone reference grid strictly outside inner frame
            if (spec.Value<bool?>("include_zone_grid") ?? profile.IncludeZoneGrid)
            {
                DrawZoneReferenceGrid(pBlock, W, H, LeftM, RightM, TopM, BotM, lyrThin, textStyle);
            }

            // 3. Left-margin archive table (GOST R 21.101-2020 Form 3/5 side block: 12 x 145 mm at bottom-left)
            if ((spec.Value<bool?>("include_side_stamp") ?? profile.IncludeSideArchiveStamp) && H >= 165.0)
            {
                DrawLeftSideArchiveBlock(pBlock, LeftM, BotM, lyrThick, lyrThin, textStyle);
            }

            // 4. Main attributed Title Block anchored at bottom-right (W - RightM - stampW, BotM)
            string tbStyle = (profile.TitleBlockStyle ?? "gost_form3").Trim().ToLowerInvariant();
            double stampW;
            double stampH;
            BlockRecord stampBlock;
            if (tbStyle == "iso_7200" || tbStyle == "universal")
            {
                stampW = 180.0;
                stampH = 36.0;
                stampBlock = EnsureIso7200TitleBlockDefinition(doc, profile);
            }
            else if (tbStyle == "asme_y14_1")
            {
                stampW = 178.0;
                stampH = 44.0;
                stampBlock = EnsureAsmeY14TitleBlockDefinition(doc, profile);
            }
            else
            {
                stampW = 185.0;
                stampH = formNum == 4 ? 130.0 : (formNum == 5 ? 40.0 : (formNum == 6 ? 15.0 : 55.0));
                stampBlock = EnsureGostTitleBlockDefinition(
                    doc, formNum, profile.TitleBlockNamePrefix, profile.StampThickLayer, profile.StampThinLayer);
            }

            double stampX = W - RightM - stampW;
            double stampY = BotM;
            var stampValues = profile.ResolveStampValues(spec, sheetSequenceIndex, out _);
            if ((!stampValues.ContainsKey("SCALE") || string.IsNullOrWhiteSpace(stampValues["SCALE"])) ||
                (!stampValues.ContainsKey("МАСШТАБ") || string.IsNullOrWhiteSpace(stampValues["МАСШТАБ"])))
            {
                string vpScaleSpec = (spec["viewports"] as JArray)?.OfType<JObject>().FirstOrDefault()?.Value<string>("scale")
                                     ?? spec.Value<string>("scale");
                double resolvedSc = !string.IsNullOrWhiteSpace(vpScaleSpec)
                    ? GostStandards.ParseScaleDenominator(vpScaleSpec, defaultModelScale)
                    : defaultModelScale;
                string scLabel = GostStandards.FormatScaleLabel(resolvedSc);
                if (stampBlock.Entities.OfType<AttributeDefinition>().Any(ad => ad.Tag.Equals("SCALE", StringComparison.OrdinalIgnoreCase)) &&
                    (!stampValues.ContainsKey("SCALE") || string.IsNullOrWhiteSpace(stampValues["SCALE"])))
                    stampValues["SCALE"] = scLabel;
                if (stampBlock.Entities.OfType<AttributeDefinition>().Any(ad => ad.Tag.Equals("МАСШТАБ", StringComparison.OrdinalIgnoreCase)) &&
                    (!stampValues.ContainsKey("МАСШТАБ") || string.IsNullOrWhiteSpace(stampValues["МАСШТАБ"])))
                    stampValues["МАСШТАБ"] = scLabel;
            }
            if (tbStyle == "asme_y14_1" && (!stampValues.ContainsKey("SIZE") || string.IsNullOrWhiteSpace(stampValues["SIZE"])))
            {
                stampValues["SIZE"] = paper.FormatName.Replace("ANSI_", "").Replace("ARCH_", "");
            }

            var stampIns = GostSymbols.CreateBlockInsert(
                stampBlock,
                new XYZ(stampX, stampY, 0),
                lyrThick,
                1.0, 1.0, 0.0,
                stampValues);
            FitStampAttributesToCells(stampIns, formNum, profile);
            pBlock.Entities.Add(stampIns);

            // 5. Format designation caption under bottom-right corner
            string fmtCaption = profile.TranslateFormatCyrillicA
                ? paper.FormatName.Replace('A', 'А')
                : paper.FormatName.Replace("_", " ");
            pBlock.Entities.Add(new TextEntity(profile.FormatCaptionPrefix + fmtCaption)
            {
                InsertPoint = new XYZ(W - RightM - 2.0, 1.4, 0),
                AlignmentPoint = new XYZ(W - RightM - 2.0, 1.4, 0),
                Height = 2.2,
                WidthFactor = 0.85,
                HorizontalAlignment = TextHorizontalAlignment.Right,
                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                Style = textStyle,
                Layer = lyrThin
            });

            // 6 & 7. Unified Paper-Space Layout Solver: place docked tables & "Общие указания"
            // in strictly non-overlapping zones BEFORE Viewports so notes, tables, stamp, and VPs NEVER collide!
            var sheetTablesToPlace = new List<JObject>();
            if (spec["tables"] is JArray inlineTables)
                sheetTablesToPlace.AddRange(inlineTables.OfType<JObject>());
            if (dockedTables != null)
                sheetTablesToPlace.AddRange(dockedTables);

            double tableReserveRightX = W - RightM - 3.0;
            double tableReserveLeftX = LeftM + 3.0;
            double topSafeY = H - TopM - 3.0;
            double stampClearY = BotM + stampH + 4.0;
            double nextDockTopRightY = topSafeY;
            double nextDockTopLeftY = topSafeY;
            double rightOverflowColumnX = W - RightM - 3.0;
            bool hasTopRightTable = false;

            foreach (var tOrig in sheetTablesToPlace)
            {
                var tSpec = (JObject)tOrig.DeepClone();
                bool hasExplicitPos = tSpec["pos"] != null || tSpec["origin"] != null || tSpec["insert_point"] != null;
                string dock = (tSpec.Value<string>("dock") ?? (hasExplicitPos ? "" : "top_right")).Trim().ToLowerInvariant();

                var tbl = GostTableGenerator.BuildTable(doc, tSpec, 1.0);
                if (tbl == null) continue;

                double tblW = tbl.Columns.Sum(c => c.Width);
                double tblH = tbl.Rows.Sum(r => r.Height);
                bool hasTitle = !string.IsNullOrWhiteSpace(tSpec.Value<string>("title"));
                double titlePad = hasTitle ? 8.5 : 0.0;

                if (!string.IsNullOrEmpty(dock))
                {
                    if (dock == "top_left")
                    {
                        double tx = LeftM + 3.0;
                        double ty = nextDockTopLeftY - titlePad;
                        tbl.InsertPoint = new XYZ(tx, ty, 0);
                        nextDockTopLeftY -= (tblH + titlePad + 5.0);
                        if (tblW < innerW * 0.55)
                            tableReserveLeftX = Math.Max(tableReserveLeftX, tx + tblW + 5.0);
                    }
                    else if (dock == "above_stamp")
                    {
                        double tx = Math.Max(LeftM + 3.0, W - RightM - tblW);
                        double ty = Math.Min(topSafeY - titlePad, stampClearY + tblH);
                        tbl.InsertPoint = new XYZ(tx, ty, 0);
                        nextDockTopRightY = Math.Min(nextDockTopRightY, ty - tblH - 5.0);
                        if (tx > LeftM + innerW * 0.30)
                        {
                            tableReserveRightX = Math.Min(tableReserveRightX, tx - 5.0);
                            hasTopRightTable = true;
                        }
                    }
                    else // "top_right" (default GOST spec/explication placement)
                    {
                        double tx = Math.Max(LeftM + 3.0, W - RightM - tblW);
                        double ty = nextDockTopRightY - titlePad;
                        // Guard against crashing into the title block below: if table bottom < stampClearY,
                        // shift left into an adjacent non-overlapping column when sheet width allows!
                        if (ty - tblH < stampClearY && tx - tblW - 6.0 > LeftM + 60.0)
                        {
                            tx = Math.Min(rightOverflowColumnX, tx) - tblW - 5.0;
                            ty = topSafeY - titlePad;
                            rightOverflowColumnX = tx;
                        }
                        else
                        {
                            nextDockTopRightY -= (tblH + titlePad + 5.0);
                        }
                        tbl.InsertPoint = new XYZ(tx, ty, 0);
                        if (tx > LeftM + innerW * 0.25)
                        {
                            tableReserveRightX = Math.Min(tableReserveRightX, tx - 5.0);
                            hasTopRightTable = true;
                        }
                    }
                }
                else
                {
                    // Explicit pos: clamp inside GOST inner frame so title never pokes out top border,
                    // and reserve right column away from Viewport when table sits in right half of sheet!
                    double maxAllowedY = topSafeY - titlePad;
                    double minAllowedX = LeftM + 2.0;
                    double maxAllowedX = Math.Max(minAllowedX, W - RightM - tblW);
                    double clampedX = Math.Max(minAllowedX, Math.Min(maxAllowedX, tbl.InsertPoint.X));
                    double clampedY = Math.Min(maxAllowedY, tbl.InsertPoint.Y);
                    if (clampedY - tblH < stampClearY && clampedX + tblW > stampX - 2.0)
                        clampedY = Math.Min(maxAllowedY, stampClearY + tblH + 2.0);
                    tbl.InsertPoint = new XYZ(clampedX, clampedY, 0);

                    if (clampedX > LeftM + innerW * 0.35 && tblW < innerW * 0.65)
                    {
                        tableReserveRightX = Math.Min(tableReserveRightX, clampedX - 5.0);
                        hasTopRightTable = true;
                    }
                }

                pBlock.Entities.Add(tbl);
                occupied.Add(new Box2D(tbl.InsertPoint.X, tbl.InsertPoint.Y - tblH, tbl.InsertPoint.X + tblW, tbl.InsertPoint.Y + titlePad));
            }

            // Place optional general notes ("Общие указания") strictly BELOW any top_right tables and ABOVE title block,
            // reserving its right column away from Viewports so 3-way collisions (Notes x VP x Table) are impossible!
            double rightReserveW = 0.0;
            double topNotesBottomY = topSafeY;
            if (spec["notes"] != null)
            {
                string notesText = "";
                if (spec["notes"] is JArray nArr)
                {
                    var formattedNotes = new List<string>();
                    int nIdx = 1;
                    foreach (var t in nArr)
                    {
                        string s = (t?.ToString() ?? "").Trim();
                        if (string.IsNullOrEmpty(s)) continue;
                        // Guard against double-numbering ("1. 1. Все размеры...") when LLM already prefixes items!
                        bool alreadyNumbered = System.Text.RegularExpressions.Regex.IsMatch(s, @"^\d+[\.\)]\s+");
                        formattedNotes.Add(alreadyNumbered ? s : $"{nIdx}. {s}");
                        nIdx++;
                    }
                    notesText = string.Join("\n", formattedNotes);
                }
                else
                {
                    notesText = spec.Value<string>("notes") ?? "";
                }

                if (!string.IsNullOrWhiteSpace(notesText))
                {
                    double notesColW = Math.Min(stampW, Math.Max(110.0, innerW - 6.0));
                    double notesX = W - RightM - notesColW;
                    double notesFontH = 2.5;
                    double notesTitleH = W < 380.0 ? 2.8 : 3.5;

                    // Compute exact wrapped line count using shared TextMetrics
                    var wrappedLines = new List<string>();
                    foreach (var para in notesText.Replace("\r\n", "\n").Split('\n'))
                        wrappedLines.AddRange(TextMetrics.WrapTextToWidth(para, notesColW - 4.0, notesFontH, 0.85));
                    double lineStep = notesFontH * TextMetrics.DefaultLineSpacing;
                    double notesBodyH = Math.Max(notesFontH, wrappedLines.Count * lineStep);
                    double notesH = notesTitleH + 5.0 + notesBodyH;

                    double availRightColH = nextDockTopRightY - stampClearY;
                    double notesTopY;
                    bool placedInRightCol = false;

                    if (W >= 380.0 && notesH <= availRightColH)
                    {
                        // Fits cleanly below any top_right tables and strictly above the title block!
                        notesTopY = nextDockTopRightY - notesTitleH - 2.0;
                        placedInRightCol = true;
                        tableReserveRightX = Math.Min(tableReserveRightX, notesX - 5.0);
                        rightReserveW = notesColW + 5.0;
                    }
                    else if (W >= 380.0 && !hasTopRightTable)
                    {
                        // Long general notes column on the right
                        notesTopY = topSafeY - notesTitleH - 2.0;
                        placedInRightCol = true;
                        tableReserveRightX = Math.Min(tableReserveRightX, notesX - 5.0);
                        rightReserveW = notesColW + 5.0;
                    }
                    else if (W < 380.0)
                    {
                        // A4 sheet: place compact notes cleanly right above the title block and shrink Viewport top/bottom
                        notesTopY = Math.Min(topSafeY - notesTitleH - 2.0, stampClearY + notesH);
                        topNotesBottomY = Math.Min(topNotesBottomY, notesTopY - notesBodyH - 4.0);
                        // Also push viewport above notes on A4 portrait
                        stampClearY = Math.Max(stampClearY, notesTopY + notesTitleH + 4.0);
                    }
                    else
                    {
                        // Right column full of tables: shift notes into an adjacent column left of tables
                        notesX = Math.Max(LeftM + 4.0, tableReserveRightX - notesColW);
                        notesTopY = topSafeY - notesTitleH - 2.0;
                        if (notesX > LeftM + innerW * 0.25)
                        {
                            tableReserveRightX = Math.Min(tableReserveRightX, notesX - 5.0);
                            rightReserveW = (W - RightM) - tableReserveRightX;
                            placedInRightCol = true;
                        }
                    }

                    string notesHdr = profile.StandardFamily.Equals("RU_GOST", StringComparison.OrdinalIgnoreCase)
                        ? "Общие указания"
                        : "NOTES:";
                    pBlock.Entities.Add(new TextEntity(notesHdr)
                    {
                        InsertPoint = new XYZ(notesX + notesColW * 0.5, notesTopY + 1.5, 0),
                        AlignmentPoint = new XYZ(notesX + notesColW * 0.5, notesTopY + 1.5, 0),
                        Height = notesTitleH,
                        WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Bottom,
                        Style = textStyle,
                        Layer = lyrThick
                    });
                    pBlock.Entities.Add(new MText(string.Join("\\P", wrappedLines))
                    {
                        InsertPoint = new XYZ(notesX + 2.0, notesTopY - 1.0, 0),
                        Height = notesFontH,
                        RectangleWidth = notesColW - 4.0,
                        AttachmentPoint = AttachmentPointType.TopLeft,
                        Style = textStyle,
                        Layer = lyrThick
                    });

                    occupied.Add(new Box2D(notesX, notesTopY - notesBodyH - 1.0, notesX + notesColW, notesTopY + notesTitleH + 2.0));
                    if (!placedInRightCol && !hasTopRightTable && notesH <= (H - TopM - BotM - stampH) * 0.35)
                        topNotesBottomY = Math.Min(topNotesBottomY, notesTopY - notesBodyH - 4.0);
                }
            }

            if (spec["sheet_entities"] is JArray sheetEnts)
            {
                int before = pBlock.Entities.Count;
                foreach (var se in sheetEnts.OfType<JObject>())
                    PrimitiveBuilder.BuildAndAddPrimitive(doc, pBlock, se, 1.0);
                foreach (var se in pBlock.Entities.Skip(before))
                {
                    var b = GeometryMath2D.ComputeEntityBounds(se, Xform2D.Identity);
                    if (b.IsValid) occupied.Add(b);
                }
            }

            // 8. Create and configure Paper Space Viewport(s) projecting ModelSpace!
            var multiVps = spec["viewports"] as JArray;
            bool createVp = spec.Value<bool?>("include_viewport") ??
                            ((multiVps != null && multiVps.Count > 0) || doc.ModelSpace.Entities.Count > 0 || spec["model_bbox"] != null);
            if (createVp)
            {
                Box2D fullModelBox = Box2D.Empty;
                foreach (var me in doc.ModelSpace.Entities)
                {
                    if (me != null && !me.IsInvisible)
                        fullModelBox.Include(GeometryMath2D.ComputeEntityBounds(me, Xform2D.Identity));
                }

                // Compute clean working Viewport zone (strictly avoiding left/right-docked tables, notes, & title block!)
                double workLeft = tableReserveLeftX;
                double workRight = Math.Max(workLeft + 60.0, tableReserveRightX);
                bool rightSideCleared = workRight < (W - RightM - 40.0);
                double workBot = (workRight <= stampX - 2.0)
                    ? (BotM + 4.0)
                    : Math.Max(BotM + stampH + 4.0, stampClearY);
                double workTop = (rightReserveW > 0 || rightSideCleared) ? topSafeY : topNotesBottomY;

                if (multiVps != null && multiVps.Count > 0)
                {
                    var vpSpecs = multiVps.OfType<JObject>().ToList();
                    var autoRects = ComputeAutoViewportRects(vpSpecs.Count, workLeft, workBot, workRight, workTop);

                    for (int vi = 0; vi < vpSpecs.Count; vi++)
                    {
                        var vs = vpSpecs[vi];
                        Box2D mBox = fullModelBox;
                        if (vs["model_bbox"] is JArray vmb && vmb.Count >= 4)
                        {
                            double x1 = PrimitiveBuilder.ToDouble(vmb[0]), y1 = PrimitiveBuilder.ToDouble(vmb[1]);
                            double x2 = PrimitiveBuilder.ToDouble(vmb[2]), y2 = PrimitiveBuilder.ToDouble(vmb[3]);
                            mBox = new Box2D(Math.Min(x1, x2), Math.Min(y1, y2), Math.Max(x1, x2), Math.Max(y1, y2));
                        }
                        if (!mBox.IsValid) continue;

                        Box2D pRect = autoRects[vi];
                        if (vs["paper_rect"] is JArray pr && pr.Count >= 4)
                        {
                            pRect = new Box2D(
                                PrimitiveBuilder.ToDouble(pr[0]), PrimitiveBuilder.ToDouble(pr[1]),
                                PrimitiveBuilder.ToDouble(pr[2]), PrimitiveBuilder.ToDouble(pr[3]));
                        }

                        string vpTitle = (vs.Value<string>("title") ?? "").Trim();
                        double titleReserve = string.IsNullOrEmpty(vpTitle) ? 0.0 : 9.0;
                        double vpW = Math.Max(30.0, pRect.Width);
                        double vpH = Math.Max(30.0, pRect.Height - titleReserve);
                        double vpCy = pRect.MinY + vpH * 0.5;

                        double scDenom = vs["scale"] != null
                            ? GostStandards.ParseScaleDenominator(vs["scale"].ToString(), defaultModelScale)
                            : SheetScale(mBox, 1.08, vpW, vpH);
                        WarnIfCut(mBox, scDenom, vpW, vpH);

                        layout.AddViewport(CreateConfiguredViewport(lyrVp, pRect.Center.X, vpCy, vpW, vpH, mBox.Center, scDenom, mmPerUnit));

                        if (vs.Value<bool?>("show_border") ?? false)
                            pBlock.Entities.Add(MakeRect(pRect.MinX, pRect.MinY, vpW, vpH, lyrThin, 0.18));

                        if (!string.IsNullOrEmpty(vpTitle))
                        {
                            double ty = pRect.MinY + vpH + 2.2;
                            var titleEnt = new TextEntity(vpTitle)
                            {
                                InsertPoint = new XYZ(pRect.Center.X, ty, 0),
                                AlignmentPoint = new XYZ(pRect.Center.X, ty, 0),
                                Height = 3.5,
                                WidthFactor = 0.85,
                                HorizontalAlignment = TextHorizontalAlignment.Center,
                                VerticalAlignment = TextVerticalAlignmentType.Bottom,
                                Style = textStyle,
                                Layer = lyrThick
                            };
                            pBlock.Entities.Add(titleEnt);
                            double tw = TextMetrics.MeasureLineWidth(vpTitle, 3.5, 0.85);
                            pBlock.Entities.Add(new Line(
                                new XYZ(pRect.Center.X - tw * 0.52, ty - 0.8, 0),
                                new XYZ(pRect.Center.X + tw * 0.52, ty - 0.8, 0))
                            {
                                Layer = lyrThin,
                                LineWeight = GostStandards.MillimetersToLineWeight(0.25)
                            });
                        }
                    }
                }
                else
                {
                    Box2D modelBox = fullModelBox;
                    if (spec["model_bbox"] is JArray mb && mb.Count >= 4)
                    {
                        double x1 = PrimitiveBuilder.ToDouble(mb[0]), y1 = PrimitiveBuilder.ToDouble(mb[1]);
                        double x2 = PrimitiveBuilder.ToDouble(mb[2]), y2 = PrimitiveBuilder.ToDouble(mb[3]);
                        modelBox = new Box2D(Math.Min(x1, x2), Math.Min(y1, y2), Math.Max(x1, x2), Math.Max(y1, y2));
                    }

                    if (modelBox.IsValid)
                    {
                        double vpLeft = workLeft;
                        double vpRight = workRight;
                        double vpBot = workBot;
                        double vpTop = workTop;

                        if (spec["viewport_rect"] is JArray vr && vr.Count >= 4)
                        {
                            vpLeft = PrimitiveBuilder.ToDouble(vr[0]);
                            vpBot = PrimitiveBuilder.ToDouble(vr[1]);
                            vpRight = PrimitiveBuilder.ToDouble(vr[2]);
                            vpTop = PrimitiveBuilder.ToDouble(vr[3]);
                        }

                        double vpW = Math.Max(40.0, vpRight - vpLeft);
                        double vpH = Math.Max(40.0, vpTop - vpBot);

                        double fixedScale = spec["scale"] != null
                            ? GostStandards.ParseScaleDenominator(spec["scale"].ToString(), defaultModelScale)
                            : (spec.Value<bool?>("_drawing_scale_given") ?? false) || (spec.Value<bool?>("_paper_sized") ?? false) ? defaultModelScale : 0.0;

                        // The area beside the tables is taken first. If the drawing does not fit there at its scale,
                        // the free places below and beside tables and above the title block are tried.
                        if (spec["viewport_rect"] == null)
                        {
                            double drawW = modelBox.Width * mmPerUnit, drawH = modelBox.Height * mmPerUnit;
                            double Needed(Box2D r) => Math.Max(drawW / r.Width, drawH / r.Height);
                            double ScaleIn(Box2D r) => fixedScale > 0.0
                                ? Math.Max(fixedScale, Needed(r))
                                : PickAutoGostScale(drawW * 1.06, drawH * 1.06, r.Width, r.Height, defaultModelScale);
                            occupied.Add(new Box2D(stampX, BotM, stampX + stampW, BotM + stampH));
                            var best = new Box2D(vpLeft, vpBot, vpLeft + vpW, vpBot + vpH);
                            double bestScale = ScaleIn(best);
                            bool moved = false;
                            foreach (var r in FreeAreas(new Box2D(LeftM + 4.0, BotM + 4.0, W - RightM - 3.0, H - TopM - 3.0), occupied, 4.0))
                            {
                                if (r.Width < 40.0 || r.Height < 40.0) continue;
                                double s = ScaleIn(r);
                                if (s < bestScale - 1e-9 || (moved && s <= bestScale + 1e-9 && r.Width * r.Height > best.Width * best.Height))
                                {
                                    best = r;
                                    bestScale = s;
                                    moved = true;
                                }
                            }
                            vpLeft = best.MinX; vpBot = best.MinY; vpRight = best.MaxX; vpTop = best.MaxY;
                            vpW = best.Width; vpH = best.Height;
                        }

                        double scaleDenom = spec["scale"] != null ? fixedScale : SheetScale(modelBox, 1.06, vpW, vpH);

                        WarnIfCut(modelBox, scaleDenom, vpW, vpH);
                        layout.AddViewport(CreateConfiguredViewport(
                            lyrVp, (vpLeft + vpRight) * 0.5, (vpBot + vpTop) * 0.5, vpW, vpH, modelBox.Center, scaleDenom, mmPerUnit));
                        if (spec["scale"] == null && stampIns?.Attributes != null)
                        {
                            var scAtt = stampIns.Attributes.FirstOrDefault(a => DrawingStandardProfile.IsScaleAttributeTag(a.Tag));
                            if (scAtt != null)
                            {
                                scAtt.Value = GostStandards.FormatScaleLabel(scaleDenom);
                                FitStampAttributesToCells(stampIns, formNum, profile);
                            }
                        }
                    }
                }
            }

            return layout;
        }

        /// <summary>
        /// Generates a complete GOST R 21.101-2020 "Общие данные" (General Data) Paper Space sheet:
        /// - Form 1: Ведомость рабочих чертежей основного комплекта (left column, 185 mm);
        /// - Form 2: Ведомость ссылочных и прилагаемых документов (below Form 1, 185 mm);
        /// - Optional Form 2b: Ведомость спецификаций / основных комплектов;
        /// - Structured "Общие указания" multi-paragraph engineering notes (right column, strictly clear of stamp!).
        /// </summary>
        public static Layout GenerateGeneralDataSheet(CadDocument doc, JObject gdSpec, int sheetSeq = 1)
        {
            if (doc == null || gdSpec == null) return null;

            string fmt = (gdSpec.Value<string>("format") ?? "A2").Trim().ToUpperInvariant();
            bool landscape = gdSpec.Value<bool?>("landscape") ?? (fmt != "A4");
            var paper = GostStandards.ResolvePaperSize(fmt, landscape);

            var sheetSpec = (JObject)gdSpec.DeepClone();
            sheetSpec["format"] = fmt;
            sheetSpec["landscape"] = landscape;
            sheetSpec["form"] = gdSpec.Value<int?>("form") ?? 3;
            sheetSpec["name"] = (gdSpec.Value<string>("name") ?? gdSpec.Value<string>("layout") ?? "Общие данные").Trim();
            sheetSpec["drawing_title"] = (gdSpec.Value<string>("drawing_title") ?? "Общие данные").Trim();
            sheetSpec["include_viewport"] = false;
            sheetSpec.Remove("notes"); // General Data renders structured notes itself across the right half of the sheet

            var layout = GenerateSheet(doc, sheetSpec, sheetSeq, 1.0);
            if (layout == null) return null;

            var pBlock = layout.AssociatedBlock;
            var lyrThick = GostStandards.EnsureLayer(doc, "СПДС_Штамп", 7, 0.50);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);

            double W = paper.WidthMm;
            double H = paper.HeightMm;
            double mmPerUnit = DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            const double LeftM = 20.0, RightM = 5.0, TopM = 5.0, BotM = 5.0;
            int formNum = sheetSpec.Value<int?>("form") ?? 3;
            double stampH = formNum == 4 ? 130.0 : (formNum == 5 ? 40.0 : (formNum == 6 ? 15.0 : 55.0));

            double leftColX = LeftM + 4.0;
            double leftColW = Math.Min(185.0, W - LeftM - RightM - 8.0);
            double curLeftY = H - TopM - 12.0;

            void PlaceLeftTable(string title, string[] headers, double[] rawColW, JArray rowsArr)
            {
                if (rowsArr == null || rowsArr.Count == 0) return;
                double sum = rawColW.Sum();
                double k = leftColW / sum;
                var scaledW = rawColW.Select(w => Math.Round(w * k, 1)).ToArray();

                var tblSpec = new JObject
                {
                    ["title"] = title,
                    ["pos"] = new JArray(leftColX, curLeftY),
                    ["headers"] = new JArray(headers),
                    ["col_widths"] = new JArray(scaledW),
                    ["rows"] = rowsArr,
                    ["layer"] = "СПДС_Таблицы"
                };
                var tbl = GostTableGenerator.BuildTable(doc, tblSpec, 1.0);
                if (tbl != null)
                {
                    pBlock.Entities.Add(tbl);
                    double tblH = tbl.Rows.Sum(r => r.Height);
                    curLeftY -= (tblH + 16.0);
                }
            }

            // 1. Form 1: Ведомость рабочих чертежей основного комплекта (GOST R 21.101-2020: 15 + 140 + 30 = 185 mm)
            if (gdSpec["sheets_list"] is JArray slArr && slArr.Count > 0)
            {
                var rows = new JArray();
                int idx = 1;
                foreach (var it in slArr)
                {
                    if (it is JObject o)
                        rows.Add(new JArray(o.Value<string>("sheet") ?? idx.ToString(CultureInfo.InvariantCulture), o.Value<string>("name") ?? o.Value<string>("title") ?? "", o.Value<string>("note") ?? ""));
                    else if (it is JArray a && a.Count >= 2)
                        rows.Add(new JArray(a[0]?.ToString() ?? "", a[1]?.ToString() ?? "", a.Count > 2 ? a[2]?.ToString() ?? "" : ""));
                    idx++;
                }
                PlaceLeftTable("Ведомость рабочих чертежей основного комплекта", new[] { "Лист", "Наименование", "Примечание" }, new[] { 15.0, 140.0, 30.0 }, rows);
            }

            // 2. Form 2: Ведомость ссылочных и прилагаемых документов (45 + 110 + 30 = 185 mm)
            if (gdSpec["reference_docs"] is JArray refArr && refArr.Count > 0)
            {
                var rows = new JArray();
                foreach (var it in refArr)
                {
                    if (it is JObject o)
                        rows.Add(new JArray(o.Value<string>("designation") ?? o.Value<string>("code") ?? "", o.Value<string>("name") ?? o.Value<string>("title") ?? "", o.Value<string>("note") ?? ""));
                    else if (it is JArray a && a.Count >= 2)
                        rows.Add(new JArray(a[0]?.ToString() ?? "", a[1]?.ToString() ?? "", a.Count > 2 ? a[2]?.ToString() ?? "" : ""));
                }
                PlaceLeftTable("Ведомость ссылочных и прилагаемых документов", new[] { "Обозначение", "Наименование", "Примечание" }, new[] { 45.0, 110.0, 30.0 }, rows);
            }

            // 3. Optional Form 2b: Ведомость основных комплектов / спецификаций
            if (gdSpec["specs_list"] is JArray spArr && spArr.Count > 0)
            {
                var rows = new JArray();
                foreach (var it in spArr)
                {
                    if (it is JObject o)
                        rows.Add(new JArray(o.Value<string>("designation") ?? o.Value<string>("sheet") ?? "", o.Value<string>("name") ?? "", o.Value<string>("note") ?? ""));
                    else if (it is JArray a && a.Count >= 2)
                        rows.Add(new JArray(a[0]?.ToString() ?? "", a[1]?.ToString() ?? "", a.Count > 2 ? a[2]?.ToString() ?? "" : ""));
                }
                PlaceLeftTable("Ведомость спецификаций и основных комплектов", new[] { "Обозначение", "Наименование", "Примечание" }, new[] { 45.0, 110.0, 30.0 }, rows);
            }

            // 4. Structured "Общие указания" placed cleanly to the right of Form 1/2 (or below on A4 portrait), strictly above Title Block!
            var rawNotes = new List<string>();
            var notesTok = gdSpec["general_notes"] ?? gdSpec["notes"];
            if (notesTok is JArray na)
            {
                int nIdx = 1;
                foreach (var t in na)
                {
                    string s = t?.ToString()?.Trim() ?? "";
                    if (string.IsNullOrEmpty(s)) continue;
                    bool alreadyNumbered = char.IsDigit(s[0]) && s.Length > 2 && (s[1] == '.' || (char.IsDigit(s[1]) && s.Length > 3 && s[2] == '.'));
                    rawNotes.Add(alreadyNumbered ? s : $"{nIdx}. {s}");
                    nIdx++;
                }
            }
            else if (notesTok != null && notesTok.Type == JTokenType.String)
            {
                rawNotes.AddRange(notesTok.ToString().Replace("\r\n", "\n").Split('\n'));
            }

            if (rawNotes.Count > 0)
            {
                bool twoColLayout = (W - LeftM - RightM) >= 340.0; // A3 landscape (395mm) & A2+ (569mm)
                double colStartX = twoColLayout ? (leftColX + leftColW + 10.0) : leftColX;
                double availW = (W - RightM - 4.0) - colStartX;
                double startTopY = twoColLayout ? (H - TopM - 8.0) : (curLeftY + 4.0);
                double safeBottomY = BotM + stampH + 6.0;

                // Split into 2 balanced text columns on A2/A1 when availW >= 320 mm
                int textCols = (twoColLayout && availW >= 320.0) ? 2 : 1;
                double singleColW = (availW - (textCols - 1) * 10.0) / textCols;
                double fontH = 2.6;
                double lineStep = fontH * TextMetrics.DefaultLineSpacing;

                var wrappedAll = new List<string>();
                foreach (var para in rawNotes)
                {
                    wrappedAll.AddRange(TextMetrics.WrapTextToWidth(para, singleColW - 2.0, fontH, 0.85));
                    wrappedAll.Add(""); // crisp paragraph spacing
                }
                while (wrappedAll.Count > 0 && string.IsNullOrEmpty(wrappedAll[wrappedAll.Count - 1]))
                    wrappedAll.RemoveAt(wrappedAll.Count - 1);

                pBlock.Entities.Add(new TextEntity("Общие указания")
                {
                    InsertPoint = new XYZ(colStartX + availW * 0.5, startTopY, 0),
                    AlignmentPoint = new XYZ(colStartX + availW * 0.5, startTopY, 0),
                    Height = 3.8,
                    WidthFactor = 0.85,
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Bottom,
                    Style = textStyle,
                    Layer = lyrThick
                });

                double bodyTopY = startTopY - 4.0;
                int maxLinesPerCol = Math.Max(8, (int)Math.Floor((bodyTopY - safeBottomY) / lineStep));

                // Shrink slightly if total lines exceed capacity across textCols
                while (wrappedAll.Count > maxLinesPerCol * textCols && fontH > 1.7)
                {
                    fontH *= 0.88;
                    lineStep = fontH * TextMetrics.DefaultLineSpacing;
                    wrappedAll.Clear();
                    foreach (var para in rawNotes)
                        wrappedAll.AddRange(TextMetrics.WrapTextToWidth(para, singleColW - 2.0, fontH, 0.85));
                    maxLinesPerCol = Math.Max(8, (int)Math.Floor((bodyTopY - safeBottomY) / lineStep));
                }

                for (int tc = 0; tc < textCols; tc++)
                {
                    int startIdx = tc * maxLinesPerCol;
                    if (startIdx >= wrappedAll.Count) break;
                    var slice = wrappedAll.Skip(startIdx).Take(maxLinesPerCol).ToList();
                    double cx = colStartX + tc * (singleColW + 10.0);
                    pBlock.Entities.Add(new MText(string.Join("\\P", slice))
                    {
                        InsertPoint = new XYZ(cx, bodyTopY, 0),
                        Height = fontH,
                        RectangleWidth = singleColW,
                        AttachmentPoint = AttachmentPointType.TopLeft,
                        Style = textStyle,
                        Layer = lyrThick
                    });
                }
            }

            return layout;
        }

        private static Viewport CreateConfiguredViewport(
            Layer lyrVp, double cx, double cy, double vpW, double vpH, XY viewCenter, double scaleDenom, double mmPerUnit = 1.0)
        {
            return new Viewport
            {
                Layer = lyrVp,
                Center = new XYZ(cx, cy, 0),
                Width = vpW,
                Height = vpH,
                ViewTarget = XYZ.Zero,
                ViewCenter = viewCenter,
                ViewHeight = vpH * Math.Max(0.1, scaleDenom) / Math.Max(1e-6, mmPerUnit),
                ViewDirection = new XYZ(0, 0, 1),
                Status = ViewportStatusFlags.AdaptiveGridDisplay |
                         ViewportStatusFlags.DisplayGridBeyondDrawingLimits |
                         ViewportStatusFlags.CurrentlyAlwaysEnabled |
                         ViewportStatusFlags.ViewportZoomLocking
            };
        }

        private static List<Box2D> ComputeAutoViewportRects(int count, double left, double bot, double right, double top)
        {
            var res = new List<Box2D>();
            double w = Math.Max(40.0, right - left);
            double h = Math.Max(40.0, top - bot);
            const double gap = 10.0;

            if (count <= 1)
            {
                res.Add(new Box2D(left, bot, right, top));
            }
            else if (count == 2)
            {
                double splitX = left + w * 0.60;
                res.Add(new Box2D(left, bot, splitX - gap * 0.5, top));
                res.Add(new Box2D(splitX + gap * 0.5, bot, right, top));
            }
            else if (count == 3)
            {
                double splitX = left + w * 0.56;
                double midY = bot + h * 0.5;
                res.Add(new Box2D(left, bot, splitX - gap * 0.5, top));
                res.Add(new Box2D(splitX + gap * 0.5, midY + gap * 0.5, right, top));
                res.Add(new Box2D(splitX + gap * 0.5, bot, right, midY - gap * 0.5));
            }
            else
            {
                int cols = (int)Math.Ceiling(Math.Sqrt(count));
                int rows = (int)Math.Ceiling(count / (double)cols);
                double cw = (w - (cols - 1) * gap) / cols;
                double ch = (h - (rows - 1) * gap) / rows;
                for (int i = 0; i < count; i++)
                {
                    int r = i / cols;
                    int c = i % cols;
                    double x0 = left + c * (cw + gap);
                    double y1 = top - r * (ch + gap);
                    res.Add(new Box2D(x0, y1 - ch, x0 + cw, y1));
                }
            }
            return res;
        }

        /// <summary>Free rectangles of the frame whose sides touch the frame or an occupied place.</summary>
        private static IEnumerable<Box2D> FreeAreas(Box2D frame, List<Box2D> occupied, double gap)
        {
            var taken = occupied.Select(o => new Box2D(o.MinX - gap, o.MinY - gap, o.MaxX + gap, o.MaxY + gap)).ToList();
            if (taken.Count > 14) yield break; // the usual area is kept on a crowded sheet
            var xs = taken.SelectMany(o => new[] { o.MinX, o.MaxX }).Concat(new[] { frame.MinX, frame.MaxX })
                .Where(x => x >= frame.MinX && x <= frame.MaxX).Distinct().OrderBy(x => x).ToList();
            var ys = taken.SelectMany(o => new[] { o.MinY, o.MaxY }).Concat(new[] { frame.MinY, frame.MaxY })
                .Where(y => y >= frame.MinY && y <= frame.MaxY).Distinct().OrderBy(y => y).ToList();
            for (int x1 = 0; x1 < xs.Count; x1++)
                for (int x2 = x1 + 1; x2 < xs.Count; x2++)
                    for (int y1 = 0; y1 < ys.Count; y1++)
                        for (int y2 = y1 + 1; y2 < ys.Count; y2++)
                            if (!taken.Any(o => o.MinX < xs[x2] - 1e-6 && o.MaxX > xs[x1] + 1e-6 && o.MinY < ys[y2] - 1e-6 && o.MaxY > ys[y1] + 1e-6))
                                yield return new Box2D(xs[x1], ys[y1], xs[x2], ys[y2]);
        }

        private static double PickAutoGostScale(double modelW, double modelH, double vpW, double vpH, double fallback)
        {
            double[] standardGostScales = { 1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 400, 500, 1000, 2000, 5000 };
            double needed = Math.Max(modelW / Math.Max(1.0, vpW), modelH / Math.Max(1.0, vpH));
            if (needed <= 1e-6) return fallback;

            foreach (double s in standardGostScales)
            {
                if (s >= needed * 0.98)
                    return s;
            }
            return Math.Ceiling(needed / 100.0) * 100.0;
        }

        private static Layout AcquireOrCreatePaperLayout(CadDocument doc, string layoutName, int seqIndex, bool overwriteExisting = false)
        {
            var exact = doc.Layouts.FirstOrDefault(l => l.IsPaperSpace && l.Name.Equals(layoutName, StringComparison.OrdinalIgnoreCase));
            if (exact != null)
            {
                bool hasContent = exact.AssociatedBlock != null &&
                                  exact.AssociatedBlock.Entities.Any(e => !(e is Viewport vp && vp.RepresentsPaper));
                if (!hasContent || overwriteExisting)
                    return exact;

                // Protect populated user-template layouts from accidental wipe: allocate a unique sibling layout name
                int copyNum = 2;
                string uniqueName = $"{layoutName} ({copyNum})";
                while (doc.Layouts.Any(l => l.Name.Equals(uniqueName, StringComparison.OrdinalIgnoreCase)))
                {
                    copyNum++;
                    uniqueName = $"{layoutName} ({copyNum})";
                }
                layoutName = uniqueName;
            }

            // Reuse untouched default Layout1 for the first generated sheet
            if (seqIndex == 1)
            {
                var defLay1 = doc.Layouts.FirstOrDefault(l =>
                    l.IsPaperSpace &&
                    (l.Name.Equals("Layout1", StringComparison.OrdinalIgnoreCase) || l.Name.Equals("Лист1", StringComparison.OrdinalIgnoreCase)) &&
                    l.AssociatedBlock.Entities.Count(e => !(e is Viewport vp && vp.RepresentsPaper)) == 0);
                if (defLay1 != null)
                {
                    defLay1.Name = layoutName;
                    return defLay1;
                }
            }

            int pIdx = 0;
            while (doc.BlockRecords.Any(b => b.Name.Equals($"*Paper_Space{pIdx}", StringComparison.OrdinalIgnoreCase)))
                pIdx++;

            var newLay = new Layout(layoutName, $"*Paper_Space{pIdx}")
            {
                TabOrder = doc.Layouts.Count()
            };
            doc.Layouts.Add(newLay);
            newLay.UpdatePaperViewport();
            return newLay;
        }

        private static void ConfigureLayoutPageSetup(Layout layout, PaperSizeMm paper)
        {
            if (layout == null) return;
            layout.MinLimits = new XY(0, 0);
            layout.MaxLimits = new XY(paper.WidthMm, paper.HeightMm);
            layout.MinExtents = new XYZ(0, 0, 0);
            layout.MaxExtents = new XYZ(paper.WidthMm, paper.HeightMm, 0);

            // Sync native AutoCAD PlotSettings & overall Paper Space Viewport (Id=1) to actual sheet dimensions!
            layout.PaperWidth = paper.WidthMm;
            layout.PaperHeight = paper.HeightMm;
            layout.PaperUnits = PlotPaperUnits.Millimeters;
            layout.PaperRotation = PlotRotation.NoRotation;
            layout.PlotType = PlotType.LayoutInformation;
            layout.PaperSize = string.Format(
                CultureInfo.InvariantCulture,
                "ISO_{0}_({1:0.00}_x_{2:0.00}_MM)",
                paper.FormatName, paper.WidthMm, paper.HeightMm);

            var pvp = layout.PaperViewport
                      ?? layout.AssociatedBlock?.Entities?.OfType<Viewport>().FirstOrDefault(v => v != null && v.RepresentsPaper);
            if (pvp != null)
            {
                pvp.Width = paper.WidthMm;
                pvp.Height = paper.HeightMm;
                pvp.Center = new XYZ(paper.WidthMm * 0.5, paper.HeightMm * 0.5, 0);
                pvp.ViewHeight = paper.HeightMm;
                pvp.ViewCenter = new XY(paper.WidthMm * 0.5, paper.HeightMm * 0.5);
            }
        }

        private static Dictionary<string, string> ExtractStampValues(JObject spec, int sheetSeq)
        {
            var stampObj = (spec["title_block"] as JObject) ?? (spec["stamp"] as JObject) ?? spec;

            string Get(params string[] keys)
            {
                foreach (var k in keys)
                {
                    var tok = stampObj[k] ?? spec[k];
                    string v = (tok != null && tok.Type != JTokenType.Null && tok.Type != JTokenType.Object && tok.Type != JTokenType.Array)
                        ? tok.ToString()
                        : null;
                    if (!string.IsNullOrWhiteSpace(v)) return v.Trim();
                }
                return "";
            }

            return new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
            {
                ["ШИФР"] = Get("code", "cipher", "шифр"),
                ["ОБЪЕКТ"] = Get("project_name", "object_name", "объект"),
                ["ЗДАНИЕ"] = Get("building_name", "complex_name", "здание", "name_top"),
                ["НАИМ"] = Get("drawing_title", "title", "name_bottom", "наименование"),
                ["СТАДИЯ"] = Get("stage", "стадия"),
                ["ЛИСТ"] = Get("sheet", "лист") != "" ? Get("sheet", "лист") : sheetSeq.ToString(CultureInfo.InvariantCulture),
                ["ЛИСТОВ"] = Get("total_sheets", "sheets_total", "листов"),
                ["ОРГАНИЗАЦИЯ"] = Get("organization", "company", "организация"),
                ["РАЗРАБ"] = Get("developer", "author", "разраб"),
                ["ПРОВ"] = Get("checker", "checked_by", "пров"),
                ["ГИП"] = Get("gip", "chief_engineer", "гип"),
                ["НКОНТР"] = Get("norm_control", "n_kontr", "нконтр"),
                ["ДАТА"] = Get("date", "дата") != "" ? Get("date", "дата") : DateTime.Now.ToString("MM.yy", CultureInfo.InvariantCulture)
            };
        }

        private static BlockRecord EnsureGostTitleBlockDefinition(
            CadDocument doc,
            int formNum,
            string blockPrefix = "Штамп_ГОСТ_Форма_",
            string thickLayerName = "СПДС_Штамп",
            string thinLayerName = "СПДС_Штамп_Тонкие")
        {
            string blkName = $"{blockPrefix}{formNum}";
            var existing = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var blk = new BlockRecord(blkName);
            var lyrThick = GostStandards.EnsureLayer(doc, thickLayerName, 7, 0.60);
            var lyrThin = GostStandards.EnsureLayer(doc, thinLayerName, 7, 0.20);
            var ts = GostStandards.EnsureGostTextStyle(doc);

            void HLine(double x1, double x2, double y, bool thick = true) =>
                blk.Entities.Add(new Line(new XYZ(x1, y, 0), new XYZ(x2, y, 0)) { Layer = thick ? lyrThick : lyrThin });

            void VLine(double x, double y1, double y2, bool thick = true) =>
                blk.Entities.Add(new Line(new XYZ(x, y1, 0), new XYZ(x, y2, 0)) { Layer = thick ? lyrThick : lyrThin });

            void StaticTxt(string txt, double x, double y, double h = 2.2, bool center = true, double cellMaxW = 0.0)
            {
                double effH = h;
                double effWf = 0.78;
                if (cellMaxW > 1.0)
                {
                    double w = TextMetrics.MeasureLineWidth(txt, effH, effWf);
                    if (w > cellMaxW)
                    {
                        double ratio = cellMaxW / w;
                        effH = Math.Max(1.35, effH * Math.Max(0.75, ratio));
                        w = TextMetrics.MeasureLineWidth(txt, effH, effWf);
                        if (w > cellMaxW)
                            effWf = Math.Max(0.55, effWf * (cellMaxW / w) * 0.96);
                    }
                }

                blk.Entities.Add(new TextEntity(txt)
                {
                    InsertPoint = new XYZ(x, y, 0),
                    AlignmentPoint = new XYZ(x, y, 0),
                    Height = effH,
                    WidthFactor = effWf,
                    HorizontalAlignment = center ? TextHorizontalAlignment.Center : TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrThin
                });
            }

            void Attr(string tag, string def, double x, double y, double h, bool center = true)
            {
                blk.Entities.Add(new AttributeDefinition
                {
                    Tag = tag,
                    Prompt = tag,
                    Value = def,
                    InsertPoint = new XYZ(x, y, 0),
                    AlignmentPoint = new XYZ(x, y, 0),
                    Height = h,
                    WidthFactor = 0.82,
                    HorizontalAlignment = center ? TextHorizontalAlignment.Center : TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrThick
                });
            }

            if (formNum == 1)
            {
                // GOST 2.104-2006 Form 1 (185 x 55 mm — ESKD mechanical/assembly drawing title block with Mass & Material)
                blk.Entities.Add(MakeRect(0, 0, 185, 55, lyrThick, 0.60));
                VLine(65, 0, 55, true);
                // Left 65 mm column: top 4 rows revision (7, 10, 23, 15, 10) + bottom 6 rows signatures
                double[] revCols = { 7, 17, 40, 55 };
                foreach (double x in revCols) VLine(x, 30, 55, false);
                VLine(17, 0, 30, false);
                VLine(40, 0, 30, false);
                VLine(55, 0, 30, false);
                for (int r = 1; r < 11; r++)
                    HLine(0, 65, r * 5.0, r == 6 || r == 7);

                // Right 120 mm area (x = 65..185):
                HLine(65, 185, 40, true);  // Top: Designation (ШИФР) y=40..55
                HLine(65, 185, 15, true);  // Bottom: Material (65..135) & Organization (135..185) y=0..15
                VLine(135, 0, 40, true);   // Divider between Name/Material (65..135) and Lit/Mass/Scale/Sheet/Org (135..185)
                HLine(135, 185, 35, true); // Header row for Лит. / Масса / Масштаб (y=35..40)
                HLine(135, 185, 20, true); // Divider above Лист / Листов (y=15..20)
                VLine(150, 20, 40, true);  // Лит. (135..150) | Масса (150..167)
                VLine(167, 20, 40, true);  // Масса (150..167) | Масштаб (167..185)
                VLine(155, 15, 20, true);  // Лист (135..155) | Листов (155..185)

                StaticTxt("Изм.", 3.5, 32.5, 1.7, true, 6.4);
                StaticTxt("Лист", 12.0, 32.5, 1.7, true, 9.0);
                StaticTxt("№ докум.", 28.5, 32.5, 1.7, true, 21.0);
                StaticTxt("Подп.", 47.5, 32.5, 1.7, true, 13.0);
                StaticTxt("Дата", 60.0, 32.5, 1.7, true, 8.6);

                StaticTxt("Разраб.", 1.2, 27.5, 1.85, false, 15.0);
                StaticTxt("Пров.", 1.2, 22.5, 1.85, false, 15.0);
                StaticTxt("Т.контр.", 1.2, 17.5, 1.85, false, 15.0);
                StaticTxt("Н.контр.", 1.2, 7.5, 1.85, false, 15.0);
                StaticTxt("Утв.", 1.2, 2.5, 1.85, false, 15.0);

                StaticTxt("Лит.", 142.5, 37.5, 1.85, true, 13.4);
                StaticTxt("Масса", 158.5, 37.5, 1.85, true, 15.4);
                StaticTxt("Масштаб", 176.0, 37.5, 1.85, true, 16.4);
                StaticTxt("Лист", 141.0, 17.5, 1.75, true, 10.0);
                StaticTxt("Листов", 163.0, 17.5, 1.75, true, 14.0);

                Attr("ШИФР", "", 125.0, 47.5, 3.8, true);
                Attr("НАИМ", "", 100.0, 27.5, 3.2, true);
                Attr("МАТЕРИАЛ", "", 100.0, 7.5, 2.8, true);
                Attr("СТАДИЯ", "", 142.5, 27.5, 2.8, true);
                Attr("МАССА", "", 158.5, 27.5, 2.8, true);
                Attr("МАСШТАБ", "", 176.0, 27.5, 2.8, true);
                Attr("ЛИСТ", "1", 150.5, 17.5, 2.3, true);
                Attr("ЛИСТОВ", "1", 178.0, 17.5, 2.3, true);
                Attr("ОРГАНИЗАЦИЯ", "", 160.0, 7.5, 2.8, true);

                Attr("РАЗРАБ", "", 18.2, 27.5, 2.1, false);
                Attr("ПРОВ", "", 18.2, 22.5, 2.1, false);
                Attr("НКОНТР", "", 18.2, 7.5, 2.1, false);
                Attr("ГИП", "", 18.2, 2.5, 2.1, false);
                Attr("ДАТА", "", 60.0, 27.5, 1.9, true);
            }
            else if (formNum == 6)
            {
                // GOST R 21.101-2020 Form 6 (185 x 15 mm subsequent sheet title block)
                blk.Entities.Add(MakeRect(0, 0, 185, 15, lyrThick, 0.60));
                // Left changes grid: 10 + 10 + 10 + 10 + 15 + 10 = 65 mm; Cipher: 65..175 (110 mm); Sheet: 175..185 (10 mm)
                double[] vx = { 10, 20, 30, 40, 55, 65, 175 };
                foreach (double x in vx) VLine(x, 0, 15, x == 65 || x == 175);
                HLine(0, 65, 5, false);
                HLine(0, 65, 10, false);
                HLine(175, 185, 8, true);

                StaticTxt("Изм.", 5, 2.5, 1.8, true, 8.6);
                StaticTxt("Кол.уч.", 15, 2.5, 1.7, true, 8.6);
                StaticTxt("Лист", 25, 2.5, 1.8, true, 8.6);
                StaticTxt("№ док.", 35, 2.5, 1.7, true, 8.6);
                StaticTxt("Подп.", 47.5, 2.5, 1.8, true, 13.0);
                StaticTxt("Дата", 60, 2.5, 1.8, true, 8.6);
                StaticTxt("Лист", 180, 11.5, 1.9, true, 8.6);

                Attr("ШИФР", "", 120.0, 7.5, 3.5, center: true);
                Attr("ЛИСТ", "2", 180.0, 4.0, 3.0, center: true);
                // Revision row attributes (2 rows: y=7.5, y=12.5)
                for (int rr = 1; rr <= 2; rr++)
                {
                    double ry = 5.0 + (rr - 1) * 5.0 + 2.5;
                    Attr($"ИЗМ_{rr}", "", 5.0, ry, 1.8, true);
                    Attr($"КОЛУЧ_{rr}", "", 15.0, ry, 1.8, true);
                    Attr($"ЛИСТ_ИЗМ_{rr}", "", 25.0, ry, 1.8, true);
                    Attr($"ДОК_{rr}", "", 35.0, ry, 1.7, true);
                    Attr($"ДАТА_ИЗМ_{rr}", "", 60.0, ry, 1.7, true);
                }
            }
            else if (formNum == 5)
            {
                // GOST R 21.101-2020 Form 5 (185 x 40 mm first sheet for text / schematics / specs)
                blk.Entities.Add(MakeRect(0, 0, 185, 40, lyrThick, 0.60));
                VLine(65, 0, 40, true);
                double[] leftCols = { 10, 20, 30, 40, 55 };
                foreach (double x in leftCols) VLine(x, 20, 40, false);
                // Exact GOST R 21.101-2020 signature widths: 15 (role) + 25 (surname) + 15 (sign) + 10 (date) = 65 mm
                VLine(15, 0, 20, false);
                VLine(40, 0, 20, false);
                VLine(55, 0, 20, false);
                for (int r = 1; r < 8; r++)
                    HLine(0, 65, r * 5.0, r == 4);

                // Form 5 right side: x=65..185, y=30..40 is Cipher; x=65..135, y=0..30 is undivided Title box;
                // x=135..185, y=15..30 is Stage(15)/Sheet(15)/Sheets(20) per GOST R 21.101-2020; x=135..185, y=0..15 is Organization.
                HLine(135, 185, 15, true);
                HLine(65, 185, 30, true);
                VLine(135, 0, 30, true);
                HLine(135, 185, 22, true);
                VLine(150, 15, 30, true);
                VLine(165, 15, 30, true);

                StaticTxt("Изм.", 5, 22.5, 1.8, true, 8.6);
                StaticTxt("Кол.уч.", 15, 22.5, 1.7, true, 8.6);
                StaticTxt("Лист", 25, 22.5, 1.8, true, 8.6);
                StaticTxt("№ док.", 35, 22.5, 1.7, true, 8.6);
                StaticTxt("Подп.", 47.5, 22.5, 1.8, true, 13.0);
                StaticTxt("Дата", 60, 22.5, 1.8, true, 8.6);

                StaticTxt("Разраб.", 1.2, 17.5, 1.85, false, 13.0);
                StaticTxt("Пров.", 1.2, 12.5, 1.85, false, 13.0);
                StaticTxt("Н.контр.", 1.2, 7.5, 1.85, false, 13.0);
                StaticTxt("ГИП", 1.2, 2.5, 1.85, false, 13.0);

                StaticTxt("Стадия", 142.5, 26.0, 1.9, true, 13.4);
                StaticTxt("Лист", 157.5, 26.0, 1.9, true, 13.4);
                StaticTxt("Листов", 175.0, 26.0, 1.9, true, 18.0);

                Attr("ШИФР", "", 125.0, 35.0, 3.5, true);
                Attr("НАИМ", "", 100.0, 15.0, 3.0, true);
                Attr("СТАДИЯ", "П", 142.5, 18.5, 3.0, true);
                Attr("ЛИСТ", "1", 157.5, 18.5, 3.0, true);
                Attr("ЛИСТОВ", "1", 175.0, 18.5, 3.0, true);
                Attr("ОРГАНИЗАЦИЯ", "", 160.0, 7.5, 2.8, true);
                Attr("РАЗРАБ", "", 16.2, 17.5, 2.2, false);
                Attr("ПРОВ", "", 16.2, 12.5, 2.2, false);
                Attr("НКОНТР", "", 16.2, 7.5, 2.2, false);
                Attr("ГИП", "", 16.2, 2.5, 2.2, false);
                Attr("ДАТА", "", 60.0, 17.5, 2.0, true);

                // Revision row attributes (3 rows: y=27.5, 32.5, 37.5)
                for (int rr = 1; rr <= 3; rr++)
                {
                    double ry = 25.0 + (rr - 1) * 5.0 + 2.5;
                    Attr($"ИЗМ_{rr}", "", 5.0, ry, 1.8, true);
                    Attr($"КОЛУЧ_{rr}", "", 15.0, ry, 1.8, true);
                    Attr($"ЛИСТ_ИЗМ_{rr}", "", 25.0, ry, 1.8, true);
                    Attr($"ДОК_{rr}", "", 35.0, ry, 1.7, true);
                    Attr($"ДАТА_ИЗМ_{rr}", "", 60.0, ry, 1.7, true);
                }
            }
            else
            {
                // GOST R 21.101-2020 Form 3 (185 x 55 mm — primary construction working drawing title block)
                // Form 4 extends upward with standard approval/reconciliation rows (185 x 130 mm)
                double totalH = formNum == 4 ? 130.0 : 55.0;
                blk.Entities.Add(MakeRect(0, 0, 185, totalH, lyrThick, 0.60));

                // Left 65 mm column (11 rows x 5 mm = 55 mm)
                VLine(65, 0, 55, true);
                // Top 4 rows (y = 35..55): revision table (10, 10, 10, 10, 15, 10)
                double[] revCols = { 10, 20, 30, 40, 55 };
                foreach (double x in revCols) VLine(x, 30, 55, false);
                // Exact GOST R 21.101-2020 signature widths (y = 0..30): 15 (role) + 25 (surname) + 15 (sign) + 10 (date)
                VLine(15, 0, 30, false);
                VLine(40, 0, 30, false);
                VLine(55, 0, 30, false);

                for (int r = 1; r < 11; r++)
                    HLine(0, 65, r * 5.0, r == 6 || r == 7);

                // Right 120 mm area (x = 65..185):
                HLine(65, 185, 45, true);
                HLine(65, 185, 30, true);
                HLine(65, 185, 15, true);
                VLine(135, 0, 30, true);
                HLine(135, 185, 25, true);
                // GOST R 21.101-2020 Form 3 widths: Стадия=15 (135..150), Лист=15 (150..165), Листов=20 (165..185)
                VLine(150, 15, 30, true);
                VLine(165, 15, 30, true);

                if (formNum == 4)
                {
                    // GOST R 21.101-2020 Form 4 upper approval/signature extension (y = 55..130, 15 rows x 5 mm)
                    HLine(0, 185, 55, true);
                    for (int r = 1; r < 15; r++)
                        HLine(0, 185, 55.0 + r * 5.0, r == 14);
                    VLine(40, 55, 130, false);
                    VLine(95, 55, 130, false);
                    VLine(135, 55, 130, false);
                    VLine(165, 55, 130, false);
                    StaticTxt("Должность", 20.0, 127.5, 1.9, true, 36.0);
                    StaticTxt("Организация / Отдел", 67.5, 127.5, 1.9, true, 52.0);
                    StaticTxt("Фамилия", 115.0, 127.5, 1.9, true, 36.0);
                    StaticTxt("Подп.", 150.0, 127.5, 1.9, true, 26.0);
                    StaticTxt("Дата", 175.0, 127.5, 1.9, true, 16.0);
                }

                // Static labels
                StaticTxt("Изм.", 5, 32.5, 1.8, true, 8.6);
                StaticTxt("Кол.уч.", 15, 32.5, 1.7, true, 8.6);
                StaticTxt("Лист", 25, 32.5, 1.8, true, 8.6);
                StaticTxt("№ док.", 35, 32.5, 1.7, true, 8.6);
                StaticTxt("Подп.", 47.5, 32.5, 1.8, true, 13.0);
                StaticTxt("Дата", 60, 32.5, 1.8, true, 8.6);

                StaticTxt("Разраб.", 1.2, 27.5, 1.85, false, 13.0);
                StaticTxt("Пров.", 1.2, 22.5, 1.85, false, 13.0);
                StaticTxt("Т.контр.", 1.2, 17.5, 1.85, false, 13.0);
                StaticTxt("ГИП", 1.2, 12.5, 1.85, false, 13.0);
                StaticTxt("Н.контр.", 1.2, 2.5, 1.85, false, 13.0);

                StaticTxt("Стадия", 142.5, 27.5, 1.85, true, 13.4);
                StaticTxt("Лист", 157.5, 27.5, 1.85, true, 13.4);
                StaticTxt("Листов", 175.0, 27.5, 1.85, true, 18.0);

                // Dynamic attributes
                Attr("ШИФР", "", 125.0, 50.0, 3.5, true);
                Attr("ОБЪЕКТ", "", 125.0, 37.5, 2.6, true);
                Attr("ЗДАНИЕ", "", 100.0, 22.5, 2.5, true);
                Attr("НАИМ", "", 100.0, 7.5, 2.8, true);
                Attr("СТАДИЯ", "Р", 142.5, 20.0, 3.0, true);
                Attr("ЛИСТ", "1", 157.5, 20.0, 3.0, true);
                Attr("ЛИСТОВ", "1", 175.0, 20.0, 3.0, true);
                Attr("ОРГАНИЗАЦИЯ", "", 160.0, 7.5, 2.8, true);

                Attr("РАЗРАБ", "", 16.2, 27.5, 2.1, false);
                Attr("ПРОВ", "", 16.2, 22.5, 2.1, false);
                Attr("ГИП", "", 16.2, 12.5, 2.1, false);
                Attr("НКОНТР", "", 16.2, 2.5, 2.1, false);
                Attr("ДАТА", "", 60.0, 27.5, 1.9, true);

                // Revision row attributes (4 rows: y=37.5, 42.5, 47.5, 52.5) so RevisionCloudGenerator fills the real stamp!
                for (int rr = 1; rr <= 4; rr++)
                {
                    double ry = 35.0 + (rr - 1) * 5.0 + 2.5;
                    Attr($"ИЗМ_{rr}", "", 5.0, ry, 1.8, true);
                    Attr($"КОЛУЧ_{rr}", "", 15.0, ry, 1.8, true);
                    Attr($"ЛИСТ_ИЗМ_{rr}", "", 25.0, ry, 1.8, true);
                    Attr($"ДОК_{rr}", "", 35.0, ry, 1.7, true);
                    Attr($"ДАТА_ИЗМ_{rr}", "", 60.0, ry, 1.7, true);
                }
            }

            doc.BlockRecords.Add(blk);
            return blk;
        }

        private static BlockRecord EnsureIso7200TitleBlockDefinition(
            CadDocument doc,
            DrawingStandardProfile profile)
        {
            string blkPrefix = string.IsNullOrWhiteSpace(profile?.TitleBlockNamePrefix)
                ? "ISO7200_TitleBlock_"
                : profile.TitleBlockNamePrefix;
            string blkName = $"{blkPrefix}{(profile?.TitleBlockStyle == "universal" ? "UNIV" : "180x36")}";
            var existing = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var blk = new BlockRecord(blkName);
            var lyrThick = GostStandards.EnsureLayer(doc, profile?.StampThickLayer ?? "ISO_TitleBlock", 7, 0.50);
            var lyrThin = GostStandards.EnsureLayer(doc, profile?.StampThinLayer ?? "ISO_TitleBlock_Thin", 7, 0.20);
            var ts = GostStandards.EnsureGostTextStyle(doc);

            void HLine(double x1, double x2, double y, bool thick = true) =>
                blk.Entities.Add(new Line(new XYZ(x1, y, 0), new XYZ(x2, y, 0)) { Layer = thick ? lyrThick : lyrThin });
            void VLine(double x, double y1, double y2, bool thick = true) =>
                blk.Entities.Add(new Line(new XYZ(x, y1, 0), new XYZ(x, y2, 0)) { Layer = thick ? lyrThick : lyrThin });
            void Label(string txt, double x, double y, double h = 1.6) =>
                blk.Entities.Add(new TextEntity(txt)
                {
                    InsertPoint = new XYZ(x, y, 0),
                    AlignmentPoint = new XYZ(x, y, 0),
                    Height = h,
                    WidthFactor = 0.80,
                    HorizontalAlignment = TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrThin
                });
            void Attr(string tag, string def, double x, double y, double h, bool center = true) =>
                blk.Entities.Add(new AttributeDefinition
                {
                    Tag = tag,
                    Prompt = tag,
                    Value = def,
                    InsertPoint = new XYZ(x, y, 0),
                    AlignmentPoint = new XYZ(x, y, 0),
                    Height = h,
                    WidthFactor = 0.85,
                    HorizontalAlignment = center ? TextHorizontalAlignment.Center : TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrThick
                });

            // 180 x 36 mm ISO 7200 layout
            blk.Entities.Add(MakeRect(0, 0, 180, 36, lyrThick, 0.50));
            VLine(36, 0, 36, true);
            VLine(132, 0, 36, true);
            HLine(0, 180, 18, true);
            HLine(132, 180, 27, false);
            HLine(36, 180, 9, false);
            VLine(104, 9, 18, false);
            VLine(84, 0, 9, false);
            VLine(108, 0, 9, false);
            VLine(156, 9, 27, false);
            VLine(148, 0, 9, false);
            VLine(162, 0, 9, false);
            VLine(171, 0, 9, false);

            Label("LEGAL OWNER", 1.5, 34.0);
            Label("TITLE", 37.5, 34.0);
            Label("PROJECT", 37.5, 16.2);
            Label("MASS", 105.5, 16.2);
            Label("BUILDING", 37.5, 7.3);
            Label("STAGE", 85.5, 7.3);
            Label("MATERIAL", 109.2, 7.3);
            Label("DOC. NO.", 133.5, 34.0);
            Label("DRAWN", 133.5, 25.0);
            Label("CHECKED", 157.5, 25.0);
            Label("APPROVED", 133.5, 16.0);
            Label("DATE", 157.5, 16.0);
            Label("SCALE", 133.2, 7.3);
            Label("REV", 149.2, 7.3);
            Label("SHEET", 163.0, 7.3);
            Label("OF", 172.5, 7.3);

            // ISO 5456-2 First-Angle Projection symbol in [0..36, 0..18]
            // Truncated cone on left (x=7..15) + concentric circles on right (cx=24, cy=8.5)
            blk.Entities.Add(new Line(new XYZ(7.0, 4.5, 0), new XYZ(7.0, 12.5, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(15.0, 6.5, 0), new XYZ(15.0, 10.5, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(7.0, 12.5, 0), new XYZ(15.0, 10.5, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(7.0, 4.5, 0), new XYZ(15.0, 6.5, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Circle(new XYZ(24.0, 8.5, 0), 2.0) { Layer = lyrThin });
            blk.Entities.Add(new Circle(new XYZ(24.0, 8.5, 0), 4.0) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(5.0, 8.5, 0), new XYZ(30.0, 8.5, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(24.0, 3.0, 0), new XYZ(24.0, 14.0, 0)) { Layer = lyrThin });
            if ((profile?.ProjectionAngle ?? "first_angle") == "first_angle")
                Label("FIRST ANGLE", 6.0, 15.8, 1.45);

            Attr("LEGAL_OWNER", "", 18.0, 25.0, 2.4, true);
            Attr("TITLE", "", 84.0, 25.5, 2.8, true);
            Attr("PROJECT", "", 70.0, 11.8, 2.3, true);
            Attr("MASS", "", 118.0, 11.8, 2.2, true);
            Attr("BUILDING", "", 60.0, 3.2, 2.1, true);
            Attr("STAGE", "", 96.0, 3.2, 2.0, true);
            Attr("MATERIAL", "", 120.0, 3.2, 2.0, true);
            Attr("DOC_NO", "", 156.0, 30.0, 2.5, true);
            Attr("DRAWN_BY", "", 144.0, 20.8, 2.0, true);
            Attr("CHECKED_BY", "", 168.0, 20.8, 2.0, true);
            Attr("APPROVED_BY", "", 144.0, 11.8, 2.0, true);
            Attr("DATE", "", 168.0, 11.8, 2.0, true);
            Attr("SCALE", "", 140.0, 3.2, 2.0, true);
            Attr("REV", "A", 155.0, 3.2, 2.0, true);
            Attr("SHEET", "1", 166.5, 3.2, 2.0, true);
            Attr("SHEETS", "1", 175.5, 3.2, 2.0, true);

            doc.BlockRecords.Add(blk);
            return blk;
        }

        private static BlockRecord EnsureAsmeY14TitleBlockDefinition(
            CadDocument doc,
            DrawingStandardProfile profile)
        {
            string blkPrefix = string.IsNullOrWhiteSpace(profile?.TitleBlockNamePrefix)
                ? "ASME_Y14_TitleBlock_"
                : profile.TitleBlockNamePrefix;
            string blkName = $"{blkPrefix}178x44";
            var existing = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var blk = new BlockRecord(blkName);
            var lyrThick = GostStandards.EnsureLayer(doc, profile?.StampThickLayer ?? "ASME_TitleBlock", 7, 0.50);
            var lyrThin = GostStandards.EnsureLayer(doc, profile?.StampThinLayer ?? "ASME_TitleBlock_Thin", 7, 0.20);
            var ts = GostStandards.EnsureGostTextStyle(doc);

            void HLine(double x1, double x2, double y, bool thick = true) =>
                blk.Entities.Add(new Line(new XYZ(x1, y, 0), new XYZ(x2, y, 0)) { Layer = thick ? lyrThick : lyrThin });
            void VLine(double x, double y1, double y2, bool thick = true) =>
                blk.Entities.Add(new Line(new XYZ(x, y1, 0), new XYZ(x, y2, 0)) { Layer = thick ? lyrThick : lyrThin });
            void Label(string txt, double x, double y, double h = 1.6) =>
                blk.Entities.Add(new TextEntity(txt)
                {
                    InsertPoint = new XYZ(x, y, 0),
                    AlignmentPoint = new XYZ(x, y, 0),
                    Height = h,
                    WidthFactor = 0.80,
                    HorizontalAlignment = TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrThin
                });
            void Attr(string tag, string def, double x, double y, double h, bool center = true) =>
                blk.Entities.Add(new AttributeDefinition
                {
                    Tag = tag,
                    Prompt = tag,
                    Value = def,
                    InsertPoint = new XYZ(x, y, 0),
                    AlignmentPoint = new XYZ(x, y, 0),
                    Height = h,
                    WidthFactor = 0.85,
                    HorizontalAlignment = center ? TextHorizontalAlignment.Center : TextHorizontalAlignment.Left,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrThick
                });

            // 178 x 44 mm ASME Y14.1 layout
            blk.Entities.Add(MakeRect(0, 0, 178, 44, lyrThick, 0.50));
            VLine(66, 0, 44, true);
            HLine(0, 66, 22, true);
            HLine(0, 66, 33, false);
            VLine(33, 22, 44, false);
            VLine(40, 0, 22, false);
            HLine(40, 66, 11, false);

            VLine(122, 30, 44, false);
            HLine(66, 178, 30, true);
            HLine(66, 178, 12, true);
            VLine(82, 0, 12, false);
            VLine(138, 0, 12, false);
            VLine(152, 0, 12, false);
            VLine(166, 0, 12, false);
            VLine(172, 0, 8, false);

            Label("DRAWN", 1.5, 42.2);
            Label("CHECKED", 34.5, 42.2);
            Label("APPROVED", 1.5, 31.2);
            Label("DATE", 34.5, 31.2);
            Label("THIRD ANGLE PROJECTION", 2.0, 19.6, 1.45);
            Label("STAGE", 41.5, 20.2);
            Label("BUILDING", 41.5, 9.2);

            Label("COMPANY", 67.5, 42.2);
            Label("PROJECT", 123.5, 42.2);
            Label("TITLE", 67.5, 28.2);
            Label("SIZE", 67.2, 10.2);
            Label("DWG. NO.", 83.5, 10.2);
            Label("REV", 139.2, 10.2);
            Label("SCALE", 153.2, 10.2);
            Label("SHEET", 167.2, 10.2);

            // ASME Y14.3 Third-Angle Projection symbol in [0..40, 0..22]:
            // Concentric circles on left (cx=11, cy=9), truncated cone on right (x=21..30) narrow end facing left
            blk.Entities.Add(new Circle(new XYZ(11.0, 9.0, 0), 2.0) { Layer = lyrThin });
            blk.Entities.Add(new Circle(new XYZ(11.0, 9.0, 0), 4.0) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(21.0, 7.0, 0), new XYZ(21.0, 11.0, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(30.0, 5.0, 0), new XYZ(30.0, 13.0, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(21.0, 11.0, 0), new XYZ(30.0, 13.0, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(21.0, 7.0, 0), new XYZ(30.0, 5.0, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(5.5, 9.0, 0), new XYZ(32.5, 9.0, 0)) { Layer = lyrThin });
            blk.Entities.Add(new Line(new XYZ(11.0, 3.5, 0), new XYZ(11.0, 14.5, 0)) { Layer = lyrThin });

            Attr("DRAWN_BY", "", 16.5, 36.8, 2.0, true);
            Attr("CHECKED_BY", "", 49.5, 36.8, 2.0, true);
            Attr("APPROVED_BY", "", 16.5, 25.8, 2.0, true);
            Attr("DATE", "", 49.5, 25.8, 2.0, true);
            Attr("STAGE", "", 53.0, 14.8, 2.0, true);
            Attr("BUILDING", "", 53.0, 4.2, 2.0, true);

            Attr("COMPANY", "", 94.0, 35.5, 2.5, true);
            Attr("PROJECT", "", 150.0, 35.5, 2.4, true);
            Attr("TITLE", "", 122.0, 19.5, 2.8, true);
            Attr("SIZE", "B", 74.0, 4.2, 2.6, true);
            Attr("DWG_NO", "", 110.0, 4.2, 2.6, true);
            Attr("REV", "0", 145.0, 4.2, 2.2, true);
            Attr("SCALE", "", 159.0, 4.2, 2.0, true);
            Attr("SHEET", "1", 169.0, 4.0, 2.0, true);
            Attr("SHEETS", "1", 175.0, 4.0, 2.0, true);

            doc.BlockRecords.Add(blk);
            return blk;
        }

        private static void DrawZoneReferenceGrid(
            BlockRecord pBlock,
            double W, double H,
            double leftM, double rightM, double topM, double botM,
            Layer lyrThin, TextStyle ts)
        {
            double x0 = leftM;
            double x1 = W - rightM;
            double y0 = botM;
            double y1 = H - topM;
            double innerW = x1 - x0;
            double innerH = y1 - y0;
            if (innerW < 100.0 || innerH < 100.0) return;

            double band = Math.Min(5.0, Math.Min(leftM - 1.0, Math.Min(rightM - 1.0, Math.Min(topM - 1.0, botM - 1.0))));
            if (band < 2.5) return;

            // Outer reference grid border strictly outside inner frame
            pBlock.Entities.Add(MakeRect(x0 - band, y0 - band, innerW + 2.0 * band, innerH + 2.0 * band, lyrThin, 0.20));

            int nCols = innerW >= 700.0 ? 12 : (innerW >= 480.0 ? 8 : (innerW >= 340.0 ? 6 : 4));
            double colW = innerW / nCols;
            for (int c = 0; c < nCols; c++)
            {
                if (c > 0)
                {
                    double vx = x0 + c * colW;
                    pBlock.Entities.Add(new Line(new XYZ(vx, y1, 0), new XYZ(vx, y1 + band, 0)) { Layer = lyrThin });
                    pBlock.Entities.Add(new Line(new XYZ(vx, y0 - band, 0), new XYZ(vx, y0, 0)) { Layer = lyrThin });
                }
                string colLbl = (nCols - c).ToString(System.Globalization.CultureInfo.InvariantCulture);
                double cx = x0 + (c + 0.5) * colW;
                foreach (double cy in new[] { y1 + band * 0.5, y0 - band * 0.5 })
                {
                    pBlock.Entities.Add(new TextEntity(colLbl)
                    {
                        InsertPoint = new XYZ(cx, cy, 0),
                        AlignmentPoint = new XYZ(cx, cy, 0),
                        Height = Math.Min(2.4, band * 0.52),
                        WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle,
                        Style = ts,
                        Layer = lyrThin
                    });
                }
            }

            string[] rowLetters = { "A", "B", "C", "D", "E", "F", "G", "H", "J", "K", "L", "M" };
            int nRows = Math.Min(rowLetters.Length, innerH >= 500.0 ? 8 : (innerH >= 320.0 ? 6 : 4));
            double rowH = innerH / nRows;
            for (int r = 0; r < nRows; r++)
            {
                if (r > 0)
                {
                    double hy = y0 + r * rowH;
                    pBlock.Entities.Add(new Line(new XYZ(x0 - band, hy, 0), new XYZ(x0, hy, 0)) { Layer = lyrThin });
                    pBlock.Entities.Add(new Line(new XYZ(x1, hy, 0), new XYZ(x1 + band, hy, 0)) { Layer = lyrThin });
                }
                string rowLbl = rowLetters[nRows - 1 - r];
                double ry = y0 + (r + 0.5) * rowH;
                foreach (double rx in new[] { x0 - band * 0.5, x1 + band * 0.5 })
                {
                    pBlock.Entities.Add(new TextEntity(rowLbl)
                    {
                        InsertPoint = new XYZ(rx, ry, 0),
                        AlignmentPoint = new XYZ(rx, ry, 0),
                        Height = Math.Min(2.4, band * 0.52),
                        WidthFactor = 0.85,
                        HorizontalAlignment = TextHorizontalAlignment.Center,
                        VerticalAlignment = TextVerticalAlignmentType.Middle,
                        Style = ts,
                        Layer = lyrThin
                    });
                }
            }
        }

        private static void DrawLeftSideArchiveBlock(
            BlockRecord pBlock, double leftFrameX, double botFrameY,
            Layer lyrThick, Layer lyrThin, TextStyle ts)
        {
            // GOST R 21.101-2020 left-margin archive & approval table (12 x 145 mm: 25+35+25 + 25+35)
            // Every label sits strictly inside the 5 mm left header column (x0..xMid), never floating outside!
            double x0 = leftFrameX - 12.0;
            double xMid = leftFrameX - 7.0;
            double x1 = leftFrameX;
            double y0 = botFrameY;
            double totalH = 145.0;

            pBlock.Entities.Add(MakeRect(x0, y0, 12.0, totalH, lyrThick, 0.50));
            pBlock.Entities.Add(new Line(new XYZ(xMid, y0, 0), new XYZ(xMid, y0 + totalH, 0)) { Layer = lyrThin });

            double[] rowTops = { 25.0, 60.0, 85.0, 110.0, 145.0 };
            string[] labels = { "Инв. № подл.", "Подп. и дата", "Взам. инв. №", "Согласовано", "Подп. и дата" };

            double prevY = 0.0;
            for (int i = 0; i < rowTops.Length; i++)
            {
                double ry = y0 + rowTops[i];
                if (i < rowTops.Length - 1)
                    pBlock.Entities.Add(new Line(new XYZ(x0, ry, 0), new XYZ(x1, ry, 0)) { Layer = lyrThick });
                pBlock.Entities.Add(new TextEntity(labels[i])
                {
                    InsertPoint = new XYZ((x0 + xMid) * 0.5, y0 + (prevY + rowTops[i]) * 0.5, 0),
                    AlignmentPoint = new XYZ((x0 + xMid) * 0.5, y0 + (prevY + rowTops[i]) * 0.5, 0),
                    Height = 1.85,
                    WidthFactor = 0.78,
                    Rotation = Math.PI * 0.5,
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = lyrThin
                });
                prevY = rowTops[i];
            }
        }

        /// <summary>
        /// Fits every dynamic stamp attribute strictly inside its title block cell rectangle.
        /// </summary>
        private static void FitStampAttributesToCells(Insert stampIns, int formNum, DrawingStandardProfile profile = null)
        {
            if (stampIns?.Attributes == null) return;
            string tbStyle = (profile?.TitleBlockStyle ?? "gost_form3").Trim().ToLowerInvariant();
            foreach (var att in stampIns.Attributes)
            {
                if (att == null || string.IsNullOrWhiteSpace(att.Value)) continue;
                string tag = (att.Tag ?? "").ToUpperInvariant();

                double cellW = 0.0, cellH = 0.0;
                bool allowMultiline = false;
                bool isLeftAligned = att.HorizontalAlignment == TextHorizontalAlignment.Left;

                if (tbStyle == "iso_7200" || tbStyle == "universal")
                {
                    if (tag == "LEGAL_OWNER") { cellW = 36.0; cellH = 14.0; allowMultiline = true; }
                    else if (tag == "TITLE") { cellW = 96.0; cellH = 14.0; allowMultiline = true; }
                    else if (tag == "PROJECT") { cellW = 68.0; cellH = 6.5; }
                    else if (tag == "MASS") { cellW = 28.0; cellH = 6.5; }
                    else if (tag == "BUILDING") { cellW = 48.0; cellH = 6.5; }
                    else if (tag == "STAGE" || tag == "MATERIAL") { cellW = 24.0; cellH = 6.5; }
                    else if (tag == "DOC_NO") { cellW = 48.0; cellH = 6.5; }
                    else if (tag == "DRAWN_BY" || tag == "CHECKED_BY" || tag == "APPROVED_BY" || tag == "DATE") { cellW = 24.0; cellH = 6.5; }
                    else if (tag == "SCALE") { cellW = 16.0; cellH = 6.5; }
                    else if (tag == "REV") { cellW = 14.0; cellH = 6.5; }
                    else if (tag == "SHEET" || tag == "SHEETS") { cellW = 9.0; cellH = 6.5; }
                }
                else if (tbStyle == "asme_y14_1")
                {
                    if (tag == "COMPANY" || tag == "PROJECT") { cellW = 56.0; cellH = 11.0; allowMultiline = true; }
                    else if (tag == "TITLE") { cellW = 112.0; cellH = 14.0; allowMultiline = true; }
                    else if (tag == "DWG_NO") { cellW = 56.0; cellH = 8.5; }
                    else if (tag == "SIZE") { cellW = 16.0; cellH = 8.5; }
                    else if (tag == "REV" || tag == "SCALE") { cellW = 14.0; cellH = 8.5; }
                    else if (tag == "SHEET" || tag == "SHEETS") { cellW = 6.0; cellH = 7.5; }
                    else if (tag == "DRAWN_BY" || tag == "CHECKED_BY" || tag == "APPROVED_BY" || tag == "DATE") { cellW = 33.0; cellH = 8.0; }
                    else if (tag == "STAGE" || tag == "BUILDING" || tag == "MASS" || tag == "MATERIAL") { cellW = 26.0; cellH = 8.0; }
                }
                else if (formNum == 1)
                {
                    if (tag == "ШИФР") { cellW = 120.0; cellH = 15.0; }
                    else if (tag == "НАИМ") { cellW = 70.0; cellH = 25.0; allowMultiline = true; }
                    else if (tag == "МАТЕРИАЛ") { cellW = 70.0; cellH = 15.0; allowMultiline = true; }
                    else if (tag == "СТАДИЯ") { cellW = 15.0; cellH = 15.0; }
                    else if (tag == "МАССА") { cellW = 17.0; cellH = 15.0; }
                    else if (tag == "МАСШТАБ") { cellW = 18.0; cellH = 15.0; }
                    else if (tag == "ЛИСТ") { cellW = 8.0; cellH = 5.0; }
                    else if (tag == "ЛИСТОВ") { cellW = 10.0; cellH = 5.0; }
                    else if (tag == "ОРГАНИЗАЦИЯ") { cellW = 50.0; cellH = 15.0; allowMultiline = true; }
                    else if (tag == "РАЗРАБ" || tag == "ПРОВ" || tag == "ГИП" || tag == "НКОНТР") { cellW = 23.0; cellH = 5.0; }
                    else if (tag == "ДАТА") { cellW = 10.0; cellH = 5.0; }
                }
                else if (formNum == 6)
                {
                    if (tag == "ШИФР") { cellW = 110.0; cellH = 15.0; }
                    else if (tag == "ЛИСТ") { cellW = 10.0; cellH = 8.0; }
                }
                else if (formNum == 5)
                {
                    if (tag == "ШИФР") { cellW = 120.0; cellH = 10.0; }
                    else if (tag == "НАИМ") { cellW = 70.0; cellH = 30.0; allowMultiline = true; }
                    else if (tag == "СТАДИЯ") { cellW = 15.0; cellH = 7.0; }
                    else if (tag == "ЛИСТ") { cellW = 15.0; cellH = 7.0; }
                    else if (tag == "ЛИСТОВ") { cellW = 20.0; cellH = 7.0; }
                    else if (tag == "ОРГАНИЗАЦИЯ") { cellW = 50.0; cellH = 15.0; allowMultiline = true; }
                    else if (tag == "РАЗРАБ" || tag == "ПРОВ" || tag == "ГИП" || tag == "НКОНТР") { cellW = 25.0; cellH = 5.0; }
                    else if (tag == "ДАТА") { cellW = 10.0; cellH = 5.0; }
                }
                else // Form 3 / Form 4
                {
                    if (tag == "ШИФР") { cellW = 120.0; cellH = 10.0; }
                    else if (tag == "ОБЪЕКТ") { cellW = 120.0; cellH = 15.0; allowMultiline = true; }
                    else if (tag == "ЗДАНИЕ") { cellW = 70.0; cellH = 15.0; allowMultiline = true; }
                    else if (tag == "НАИМ") { cellW = 70.0; cellH = 15.0; allowMultiline = true; }
                    else if (tag == "СТАДИЯ") { cellW = 15.0; cellH = 10.0; }
                    else if (tag == "ЛИСТ") { cellW = 15.0; cellH = 10.0; }
                    else if (tag == "ЛИСТОВ") { cellW = 20.0; cellH = 10.0; }
                    else if (tag == "ОРГАНИЗАЦИЯ") { cellW = 50.0; cellH = 15.0; allowMultiline = true; }
                    else if (tag == "РАЗРАБ" || tag == "ПРОВ" || tag == "ГИП" || tag == "НКОНТР") { cellW = 25.0; cellH = 5.0; }
                    else if (tag == "ДАТА") { cellW = 10.0; cellH = 5.0; }
                }

                if (cellW <= 0.0 || cellH <= 0.0) continue;

                // Left-aligned role surnames start 1.2 mm from left edge, so reserve 2.2 mm total
                double availW = isLeftAligned
                    ? Math.Max(3.0, cellW - 2.2)
                    : Math.Max(3.0, cellW - Math.Min(3.0, cellW * 0.14));
                double availH = Math.Max(2.0, cellH - Math.Min(2.4, cellH * 0.24));

                double wf = att.WidthFactor > 0.05 ? att.WidthFactor : 0.82;
                double h = Math.Min(att.Height, availH);
                string rawVal = att.Value.Replace("\r\n", "\n").Replace("\r", "\n").Trim();

                // Never allow raw \n in single-line cells; for multiline cells ALWAYS attach native AutoCAD MText payload!
                if (!allowMultiline && rawVal.Contains("\n"))
                {
                    rawVal = rawVal.Replace("\n", " ");
                    att.Value = rawVal;
                }

                bool hasExplicitNewline = rawVal.Contains("\n");

                // 1. Try single-line fit first (ONLY if no explicit newline)
                double estW = TextMetrics.MeasureLineWidth(rawVal, h, wf);
                if (!hasExplicitNewline && estW <= availW)
                {
                    att.Height = h;
                    att.WidthFactor = wf;
                    continue;
                }

                // 2. For tall title cells (15-30 mm high), wrap into clean 2-3 lines with native AutoCAD MultiLine MText!
                if (allowMultiline && cellH >= 12.0 && (hasExplicitNewline || rawVal.Contains(" ")))
                {
                    double tryH = Math.Min(h, 2.6);
                    bool wrappedOk = false;
                    for (int pass = 0; pass < 7; pass++)
                    {
                        var lines = new List<string>();
                        foreach (var part in rawVal.Split('\n'))
                            lines.AddRange(TextMetrics.WrapTextToWidth(part.Trim(), availW, tryH, wf));
                        lines = lines.Where(l => !string.IsNullOrWhiteSpace(l)).ToList();
                        double blockH = tryH + Math.Max(0, lines.Count - 1) * tryH * TextMetrics.DefaultLineSpacing;
                        double blockW = lines.Count > 0 ? lines.Max(l => TextMetrics.MeasureLineWidth(l, tryH, wf)) : 0.0;
                        if (blockH <= availH && blockW <= availW)
                        {
                            att.Value = string.Join("\n", lines);
                            att.Height = tryH;
                            att.WidthFactor = wf;
                            if (lines.Count > 1)
                            {
                                att.AttributeType = AttributeType.MultiLine;
                                att.MText = new MText(string.Join("\\P", lines))
                                {
                                    InsertPoint = att.AlignmentPoint,
                                    Height = tryH,
                                    RectangleWidth = availW,
                                    AttachmentPoint = AttachmentPointType.MiddleCenter,
                                    Style = att.Style,
                                    Layer = att.Layer
                                };
                            }
                            wrappedOk = true;
                            break;
                        }
                        tryH *= 0.86;
                        if (tryH < 1.35) break;
                    }
                    if (wrappedOk) continue;
                    // Fallback: flatten to single line before shrinking so no raw \n ever sits in a single-line ATTRIB
                    rawVal = rawVal.Replace("\n", " ");
                    att.Value = rawVal;
                    estW = TextMetrics.MeasureLineWidth(rawVal, h, wf);
                }

                // 3. Deterministic shrink-to-fit (height first, then widthFactor) guaranteeing strict containment
                double ratio = availW / estW;
                h = Math.Max(1.35, h * Math.Max(0.62, ratio));
                estW = TextMetrics.MeasureLineWidth(rawVal, h, wf);
                if (estW > availW)
                {
                    wf = Math.Max(0.45, wf * (availW / estW) * 0.96);
                    estW = TextMetrics.MeasureLineWidth(rawVal, h, wf);
                    if (estW > availW)
                    {
                        h = Math.Max(1.0, h * (availW / estW) * 0.96);
                    }
                }
                att.Height = h;
                att.WidthFactor = wf;
            }
        }

        private static LwPolyline MakeRect(double x, double y, double w, double h, Layer layer, double lwMm)
        {
            var pl = new LwPolyline
            {
                IsClosed = true,
                Layer = layer,
                LineWeight = GostStandards.MillimetersToLineWeight(lwMm)
            };
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x + w, y)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x + w, y + h)));
            pl.Vertices.Add(new LwPolyline.Vertex(new XY(x, y + h)));
            return pl;
        }
    }
}
