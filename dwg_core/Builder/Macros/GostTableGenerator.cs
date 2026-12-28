using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using ACadSharp.Tables;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder.Macros
{
    /// <summary>
    /// Builds native GOST tables (specifications GOST 21.110, room explications, BOQ, general notes)
    /// as both a semantic ACadSharp TableEntity (readable by inspect_dwg and AutoCAD) AND a pre-rendered
    /// GOST vector BlockRecord (*T_AIDWG_*) with word-wrapping, auto row heights, and thick/thin GOST borders.
    /// </summary>
    internal static class GostTableGenerator
    {
        private static int _tableSeq = 1;

        public static TableEntity BuildTable(CadDocument doc, JObject spec, double effScale = 1.0)
        {
            if (doc == null || spec == null) return null;
            if (!HasTableRows(spec)) return null;

            string rawKey = (spec.Value<string>("table_key") ?? "").Trim();
            string blkName;
            if (!string.IsNullOrEmpty(rawKey))
            {
                blkName = FormatTableKeyBlockName(rawKey);
            }
            else
            {
                blkName = $"*T_AIDWG_{_tableSeq++}_{Guid.NewGuid().ToString("N").Substring(0, 6)}";
                while (doc.BlockRecords.Any(b => b.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase)))
                    blkName = $"*T_AIDWG_{_tableSeq++}";
            }

            var blk = doc.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase));
            if (blk == null)
            {
                blk = new BlockRecord(blkName);
                doc.BlockRecords.Add(blk);
            }

            var tableStyle = doc.TableStyles.FirstOrDefault(s => s != null && s.Name.Equals("Standard", StringComparison.OrdinalIgnoreCase))
                             ?? doc.TableStyles.FirstOrDefault(s => s != null);
            var tbl = new TableEntity(blk)
            {
                HorizontalDirection = XYZ.AxisX,
                Style = tableStyle
            };
            PopulateTableAndBlock(doc, tbl, blk, spec, effScale);
            return tbl;
        }

        internal static TableEntity UpsertTable(
            CadDocument doc,
            BlockRecord targetBlock,
            string tableKey,
            JObject spec,
            double effScale = 1.0)
        {
            if (doc == null || targetBlock == null || spec == null) return null;
            if (string.IsNullOrWhiteSpace(tableKey))
                throw new ArgumentException("Параметр tableKey обязателен для UpsertTable.");

            string blkName = FormatTableKeyBlockName(tableKey);
            var existing = targetBlock.Entities
                .OfType<TableEntity>()
                .Where(t => t?.Block?.Name != null && t.Block.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase))
                .ToList();

            if (existing.Count > 1)
            {
                for (int i = 1; i < existing.Count; i++)
                    targetBlock.Entities.Remove(existing[i]);
            }

            if (existing.Count >= 1)
            {
                var tbl = existing[0];
                PopulateTableAndBlock(doc, tbl, tbl.Block, spec, effScale);
                return tbl;
            }

            var clonedSpec = (JObject)spec.DeepClone();
            clonedSpec["table_key"] = tableKey;
            var created = BuildTable(doc, clonedSpec, effScale);
            if (created != null)
                targetBlock.Entities.Add(created);
            return created;
        }

        internal static bool UpdateTableCell(
            CadDocument doc,
            TableEntity table,
            int row,
            int col,
            string newValue)
        {
            if (doc == null || table == null || table.Block == null)
                throw new ArgumentNullException(nameof(table));
            if (row < 0 || row >= table.Rows.Count)
                throw new ArgumentOutOfRangeException(nameof(row), $"Строка {row} вне диапазона таблицы [0..{table.Rows.Count - 1}].");
            if (col < 0 || col >= table.Columns.Count)
                throw new ArgumentOutOfRangeException(nameof(col), $"Столбец {col} вне диапазона таблицы [0..{table.Columns.Count - 1}].");

            var existingTitle = table.Block.Entities.OfType<TextEntity>().FirstOrDefault()?.Value ?? "";
            var colWidths = new JArray(table.Columns.Select(c => c?.Width ?? 25.0));
            var extractedGrid = DwgHelpers.ExtractTableContent(table, int.MaxValue, out string fbTitle);
            if (string.IsNullOrEmpty(existingTitle) && !string.IsNullOrEmpty(fbTitle))
                existingTitle = fbTitle;

            var rowsArr = new JArray();
            for (int r = 0; r < table.Rows.Count; r++)
            {
                var tr = table.Rows[r];
                var rowCells = new JArray();
                for (int c = 0; c < table.Columns.Count; c++)
                {
                    string val = "";
                    if (tr != null && c < tr.Cells.Count)
                        val = DwgHelpers.ExtractCellText(tr.Cells[c]);
                    if (string.IsNullOrEmpty(val) && r < extractedGrid.Count && c < extractedGrid[r].Count)
                        val = extractedGrid[r][c] ?? "";
                    if (r == row && c == col)
                        val = newValue ?? "";
                    rowCells.Add(val);
                }
                rowsArr.Add(rowCells);
            }

            var rebuiltSpec = new JObject
            {
                ["pos"] = new JArray(table.InsertPoint.X, table.InsertPoint.Y, table.InsertPoint.Z),
                ["raw_units"] = true,
                ["col_widths"] = colWidths,
                ["rows"] = rowsArr,
                ["layer"] = table.Layer?.Name ?? "СПДС_Таблицы"
            };
            if (!string.IsNullOrEmpty(existingTitle))
                rebuiltSpec["title"] = existingTitle;

            PopulateTableAndBlock(doc, table, table.Block, rebuiltSpec, 1.0);
            return true;
        }

        internal static int ApplyTableEdits(
            CadDocument doc,
            TableEntity table,
            JArray updates,
            JArray addRows,
            IList<int> deleteRows)
        {
            if (doc == null || table == null || table.Block == null)
                throw new ArgumentNullException(nameof(table));

            var existingTitle = table.Block.Entities.OfType<TextEntity>().FirstOrDefault()?.Value ?? "";
            var colWidths = new JArray(table.Columns.Select(c => c?.Width ?? 25.0));
            var extractedGrid = DwgHelpers.ExtractTableContent(table, int.MaxValue, out string fbTitle);
            if (string.IsNullOrEmpty(existingTitle) && !string.IsNullOrEmpty(fbTitle))
                existingTitle = fbTitle;

            int rowCount = Math.Max(table.Rows.Count, extractedGrid.Count);
            int colCount = table.Columns.Count;
            foreach (var er in extractedGrid)
                if (er != null && er.Count > colCount) colCount = er.Count;
            if (colWidths.Count < colCount)
            {
                while (colWidths.Count < colCount) colWidths.Add(30.0);
            }
            var grid = new List<List<string>>();
            for (int r = 0; r < rowCount; r++)
            {
                var row = new List<string>();
                for (int c = 0; c < colCount; c++)
                {
                    string val = "";
                    if (r < table.Rows.Count && table.Rows[r] != null && c < table.Rows[r].Cells.Count)
                        val = DwgHelpers.ExtractCellText(table.Rows[r].Cells[c]);
                    if (string.IsNullOrEmpty(val) && r < extractedGrid.Count && c < extractedGrid[r].Count)
                        val = extractedGrid[r][c] ?? "";
                    row.Add(val);
                }
                grid.Add(row);
            }

            int changes = 0;
            if (updates != null)
            {
                foreach (var u in updates.OfType<JObject>())
                {
                    int r = u.Value<int?>("row") ?? -1;
                    int c = u.Value<int?>("col") ?? -1;
                    if (r < 0 || r >= grid.Count)
                        throw new ArgumentOutOfRangeException(nameof(updates), $"Строка {r} вне диапазона таблицы [0..{grid.Count - 1}].");
                    if (c < 0 || c >= colCount)
                        throw new ArgumentOutOfRangeException(nameof(updates), $"Столбец {c} вне диапазона таблицы [0..{colCount - 1}].");
                    string newVal = u.Value<string>("value") ?? u.Value<string>("text") ?? "";
                    if (!string.Equals(grid[r][c], newVal, StringComparison.Ordinal))
                    {
                        grid[r][c] = newVal;
                        changes++;
                    }
                }
            }
            if (deleteRows != null && deleteRows.Count > 0)
            {
                foreach (int dr in deleteRows.Distinct().OrderByDescending(x => x))
                {
                    if (dr >= 0 && dr < grid.Count)
                    {
                        grid.RemoveAt(dr);
                        changes++;
                    }
                }
            }
            if (addRows != null)
            {
                foreach (var ar in addRows.OfType<JArray>())
                {
                    var newRow = new List<string>();
                    for (int c = 0; c < colCount; c++)
                        newRow.Add(c < ar.Count ? (ar[c]?.ToString() ?? "") : "");
                    grid.Add(newRow);
                    changes++;
                }
            }
            if (changes == 0) return 0;

            var rowsArr = new JArray();
            foreach (var r in grid) rowsArr.Add(new JArray(r));
            var rebuiltSpec = new JObject
            {
                ["pos"] = new JArray(table.InsertPoint.X, table.InsertPoint.Y, table.InsertPoint.Z),
                ["raw_units"] = true,
                ["col_widths"] = colWidths,
                ["rows"] = rowsArr,
                ["layer"] = table.Layer?.Name ?? "СПДС_Таблицы"
            };
            if (!string.IsNullOrEmpty(existingTitle))
                rebuiltSpec["title"] = existingTitle;

            PopulateTableAndBlock(doc, table, table.Block, rebuiltSpec, 1.0);
            return changes;
        }

        private static string FormatTableKeyBlockName(string tableKey)
        {
            var sb = new System.Text.StringBuilder("*T_AIDWG_KEY_");
            foreach (char ch in tableKey.Trim())
                sb.Append(char.IsLetterOrDigit(ch) || ch == '_' || ch == '-' ? ch : '_');
            return sb.ToString();
        }

        private static bool HasTableRows(JObject spec)
        {
            return ReadHeaders(spec).Count > 0 || ReadRows(spec).Any(r => r.Count > 0);
        }

        private static List<string> ReadHeaders(JObject spec)
        {
            return spec["headers"] is JArray list ? list.Select(h => h?.ToString() ?? "").ToList() : new List<string>();
        }

        /// <summary>
        /// Rows as lists of cells. A row may also be an object with the column names as keys, and a single row may come
        /// without its own brackets. What cannot be placed into columns is named, never dropped silently.
        /// </summary>
        private static List<List<string>> ReadRows(JObject spec)
        {
            var rows = new List<List<string>>();
            if (!(spec["rows"] is JArray list) || list.Count == 0) return rows;
            var headers = ReadHeaders(spec);
            string name = (spec.Value<string>("title") ?? "").Trim();
            string table = name.Length > 0 ? $"Таблица «{name}»" : "Таблица";

            if (list.All(t => t is JValue))
            {
                var cells = list.Select(t => t.ToString()).ToList();
                if (headers.Count == 1) rows.AddRange(cells.Select(c => new List<string> { c }));
                else if (headers.Count == 0 || cells.Count == headers.Count) rows.Add(cells);
                else Core.BuildNotes.Warn($"{table}: строки не выведены — в rows нужен список строк, а передан один список из {cells.Count} значений при {headers.Count} столбцах.");
                return rows;
            }

            int skipped = 0;
            var unknown = new List<string>();
            foreach (var item in list)
            {
                if (item is JArray cells)
                {
                    rows.Add(cells.Select(c => c?.ToString() ?? "").ToList());
                }
                else if (item is JObject o && (o["cells"] ?? o["values"]) is JArray own)
                {
                    rows.Add(own.Select(c => c?.ToString() ?? "").ToList());
                }
                else if (item is JObject named)
                {
                    var row = headers.Select(h => "").ToList();
                    foreach (var p in named.Properties())
                    {
                        int at = headers.FindIndex(h => h.Trim().Equals(p.Name.Trim(), StringComparison.OrdinalIgnoreCase));
                        if (at >= 0) row[at] = p.Value?.ToString() ?? "";
                        else if (!unknown.Contains(p.Name)) unknown.Add(p.Name);
                    }
                    if (row.Any(c => c.Length > 0)) rows.Add(row);
                    else skipped++;
                }
                else
                {
                    skipped++;
                }
            }
            if (skipped > 0) Core.BuildNotes.Warn($"{table}: не выведено строк: {skipped} из {list.Count} — их значения не удалось разложить по столбцам.");
            if (unknown.Count > 0) Core.BuildNotes.Warn($"{table}: нет столбцов для полей строк: {string.Join(", ", unknown.Take(10))}. Эти значения не выведены.");
            return rows;
        }

        private static void PopulateTableAndBlock(
            CadDocument doc,
            TableEntity tbl,
            BlockRecord blk,
            JObject spec,
            double effScale)
        {
            blk.Entities.Clear();
            tbl.Rows.Clear();
            tbl.Columns.Clear();

            var pos = PrimitiveBuilder.ParseXYZ(spec["pos"] ?? spec["origin"] ?? spec["insert_point"]);
            string title = (spec.Value<string>("title") ?? "").Trim();
            double scale = Math.Max(0.1, GostStandards.ParseScaleDenominator(spec["scale"], effScale));

            // Column headers & widths (in paper mm, scaled by effScale unless raw_units=true)
            bool rawUnits = spec.Value<bool?>("raw_units") ?? false;
            double unitMult = rawUnits ? 1.0 : scale;

            var headers = ReadHeaders(spec);
            var dataRows = ReadRows(spec);

            int colCount = Math.Max(headers.Count, dataRows.Count > 0 ? dataRows.Max(r => r.Count) : 0);
            if (colCount == 0) return;

            var colWidths = new double[colCount];
            if (spec["col_widths"] is JArray wArr && wArr.Count > 0)
            {
                // Auto-detect when an LLM already passed col_widths in pre-scaled ModelSpace mm (e.g. [700, 1600, 3400, 700])
                // instead of paper mm ([15, 35, 70, 15]): prevent multiplying by scale (which would make a 640-meter-wide table!).
                double rawSum = 0.0;
                for (int c = 0; c < colCount; c++)
                    rawSum += c < wArr.Count ? Math.Max(1.0, PrimitiveBuilder.ToDouble(wArr[c], 25.0)) : 25.0;

                bool looksPreScaled = !rawUnits && unitMult > 1.5 && rawSum > 450.0 && (rawSum / unitMult) >= 20.0;
                double colUnitMult = looksPreScaled ? 1.0 : unitMult;

                for (int c = 0; c < colCount; c++)
                {
                    double w = c < wArr.Count ? PrimitiveBuilder.ToDouble(wArr[c], 25.0) : 25.0;
                    colWidths[c] = Math.Max(6.0 * unitMult, w * colUnitMult);
                }
            }
            else if ((spec.Value<string>("preset") ?? "").Equals("gost_21_110", StringComparison.OrdinalIgnoreCase) && colCount == 9)
            {
                for (int c = 0; c < 9; c++) colWidths[c] = EquipmentSpecWidths[c] * unitMult;
            }
            else
            {
                for (int c = 0; c < colCount; c++)
                {
                    int maxChars = c < headers.Count ? headers[c].Length : 4;
                    foreach (var dr in dataRows)
                        if (c < dr.Count && dr[c].Length > maxChars) maxChars = dr[c].Length;
                    double estMm = Math.Max(14.0, Math.Min(95.0, maxChars * 2.2 + 5.0));
                    colWidths[c] = estMm * unitMult;
                }
            }

            double titleHeight = !string.IsNullOrEmpty(title) ? 9.0 * unitMult : 0.0;
            bool equipmentSpec = colCount == 9 && (spec.Value<string>("preset") ?? "").Equals("gost_21_110", StringComparison.OrdinalIgnoreCase);
            double headerBaseH = (spec.Value<double?>("header_height_mm") ?? (equipmentSpec ? EquipmentSpecHeader : 15.0)) * unitMult;
            double rowBaseH = (spec.Value<double?>("row_height_mm") ?? 8.0) * unitMult;
            double textH = (spec.Value<double?>("text_height_mm") ?? 2.5) * unitMult;
            double titleTextH = (spec.Value<double?>("title_height_mm") ?? 3.5) * unitMult;

            // Assemble unified grid of rows (optional header + data rows)
            var allGridRows = new List<(List<string> cells, bool isHeader)>();
            if (headers.Count > 0)
                allGridRows.Add((headers, true));
            foreach (var dr in dataRows)
                allGridRows.Add((dr, false));

            if (allGridRows.Count == 0) return;

            var lyrMain = GostStandards.EnsureLayer(doc, spec.Value<string>("layer") ?? "СПДС_Таблицы", 7, 0.45);
            var lyrThin = GostStandards.EnsureLayer(doc, "СПДС_Штамп_Тонкие", 7, 0.20);
            var textStyle = GostStandards.EnsureGostTextStyle(doc);
            double baseWf = textStyle != null && textStyle.Width > 0.05 && textStyle.Width <= 2.0
                ? textStyle.Width : TextMetrics.DefaultWidthFactor;

            tbl.InsertPoint = pos;
            tbl.Layer = lyrMain;

            for (int c = 0; c < colCount; c++)
            {
                tbl.Columns.Add(new TableEntity.Column
                {
                    Name = c < headers.Count ? headers[c] : $"Col{c + 1}",
                    Width = colWidths[c]
                });
            }

            double totalW = colWidths.Sum();
            double localY = 0.0;

            // Optional title caption above table border per GOST 2.316 / R 21.101
            if (!string.IsNullOrEmpty(title))
            {
                double effTitleH = titleTextH;
                double effTitleWf = baseWf;
                double maxTitleW = Math.Max(10.0 * unitMult, totalW - 2.0 * unitMult);
                double measuredTitleW = TextMetrics.MeasureLineWidth(title, effTitleH, effTitleWf);
                if (measuredTitleW > maxTitleW)
                {
                    double ratio = maxTitleW / measuredTitleW;
                    effTitleH = Math.Max(2.0 * unitMult, effTitleH * Math.Max(0.68, ratio));
                    measuredTitleW = TextMetrics.MeasureLineWidth(title, effTitleH, effTitleWf);
                    if (measuredTitleW > maxTitleW)
                        effTitleWf = Math.Max(0.55, effTitleWf * (maxTitleW / measuredTitleW));
                }

                double titleGapY = Math.Max(2.0 * unitMult, titleHeight * 0.28);
                blk.Entities.Add(new TextEntity(title)
                {
                    InsertPoint = new XYZ(totalW * 0.5, titleGapY, 0),
                    AlignmentPoint = new XYZ(totalW * 0.5, titleGapY, 0),
                    Height = effTitleH,
                    WidthFactor = effTitleWf,
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Bottom,
                    Style = textStyle,
                    Layer = lyrMain
                });
            }

            var rowHeights = new List<double>(allGridRows.Count);

            for (int rIdx = 0; rIdx < allGridRows.Count; rIdx++)
            {
                var (cells, isHdr) = allGridRows[rIdx];
                var fittedCells = new List<(List<string> lines, double cellTextH, double cellWf, double padX)>(colCount);
                double maxNeededH = isHdr ? headerBaseH : rowBaseH;

                for (int c = 0; c < colCount; c++)
                {
                    string raw = c < cells.Count ? (cells[c] ?? "") : "";
                    double cw = colWidths[c];
                    double padX = Math.Max(1.0 * unitMult, Math.Min(2.2 * unitMult, cw * 0.10));
                    double availW = Math.Max(2.5 * unitMult, cw - 2.0 * padX);

                    var (cellH, cellWf) = FitLongestWord(raw, availW, textH, baseWf);
                    var lines = WrapCellText(raw, availW, cellH, cellWf);

                    // If a line still exceeds availW,
                    // gently shrink height/widthFactor so every line fits cleanly inside [padX .. cw - padX].
                    double widest = lines.Count > 0 ? lines.Max(l => TextMetrics.MeasureLineWidth(l, cellH, cellWf)) : 0.0;
                    if (widest > availW && widest > 1e-6)
                    {
                        double shrink = availW / widest;
                        cellH = Math.Max(1.4 * unitMult, cellH * Math.Max(0.65, shrink));
                        lines = WrapCellText(raw, availW, cellH, cellWf);
                        widest = lines.Count > 0 ? lines.Max(l => TextMetrics.MeasureLineWidth(l, cellH, cellWf)) : 0.0;
                        if (widest > availW && widest > 1e-6)
                        {
                            cellWf = Math.Max(0.50, cellWf * (availW / widest) * 0.96);
                        }
                    }

                    double padY = Math.Max(1.1 * unitMult, cellH * 0.45);
                    double blockH = lines.Count > 0
                        ? cellH + Math.Max(0, lines.Count - 1) * cellH * TextMetrics.DefaultLineSpacing
                        : cellH;
                    double cellNeededH = blockH + 2.0 * padY;
                    if (cellNeededH > maxNeededH) maxNeededH = cellNeededH;

                    fittedCells.Add((lines, cellH, cellWf, padX));
                }

                double neededH = maxNeededH;
                rowHeights.Add(neededH);

                // Populate semantic TableEntity.Row
                var tRow = new TableEntity.Row { Height = neededH };
                for (int c = 0; c < colCount; c++)
                {
                    string raw = c < cells.Count ? (cells[c] ?? "") : "";
                    var cell = new TableEntity.Cell();
                    var content = new TableEntity.CellContent();
                    content.CadValue.SetValue(raw, CadValueType.String);
                    cell.Contents.Add(content);
                    tRow.Cells.Add(cell);
                }
                tbl.Rows.Add(tRow);

                // Draw cell texts in local block space (relative to table top-left (0,0))
                double curX = 0.0;
                for (int c = 0; c < colCount; c++)
                {
                    double cw = colWidths[c];
                    string rawCell = c < cells.Count ? (cells[c] ?? "") : "";
                    var (lines, cellH, cellWf, padX) = fittedCells[c];
                    if (lines.Count > 0 && lines.Any(l => !string.IsNullOrWhiteSpace(l)))
                    {
                        bool center = isHdr || c == 0 || cw <= 24.0 * unitMult || IsNumericLike(rawCell);
                        string joined = string.Join("\\P", lines);
                        // Embed explicit \W width-factor override when tightened below style default
                        string mtextVal = Math.Abs(cellWf - baseWf) > 0.02
                            ? $"{{\\W{cellWf.ToString("0.00", System.Globalization.CultureInfo.InvariantCulture)};{joined}}}"
                            : joined;

                        double availW = Math.Max(2.5 * unitMult, cw - 2.0 * padX);
                        blk.Entities.Add(new MText(mtextVal)
                        {
                            InsertPoint = center
                                ? new XYZ(curX + cw * 0.5, localY - neededH * 0.5, 0)
                                : new XYZ(curX + padX, localY - neededH * 0.5, 0),
                            Height = cellH,
                            RectangleWidth = availW,
                            AttachmentPoint = center ? AttachmentPointType.MiddleCenter : AttachmentPointType.MiddleLeft,
                            Style = textStyle,
                            Layer = lyrMain
                        });
                    }
                    curX += cw;
                }

                localY -= neededH;
                // Row bottom divider
                if (rIdx < allGridRows.Count - 1)
                {
                    blk.Entities.Add(new Line(new XYZ(0, localY, 0), new XYZ(totalW, localY, 0))
                    {
                        Layer = isHdr ? lyrMain : lyrThin,
                        LineWeight = GostStandards.MillimetersToLineWeight(isHdr ? 0.45 : 0.20)
                    });
                }
            }

            double totalH = Math.Abs(localY);

            // Outer thick GOST border
            var outer = new LwPolyline
            {
                IsClosed = true,
                Layer = lyrMain,
                LineWeight = GostStandards.MillimetersToLineWeight(0.50)
            };
            outer.Vertices.Add(new LwPolyline.Vertex(new XY(0, 0)));
            outer.Vertices.Add(new LwPolyline.Vertex(new XY(totalW, 0)));
            outer.Vertices.Add(new LwPolyline.Vertex(new XY(totalW, -totalH)));
            outer.Vertices.Add(new LwPolyline.Vertex(new XY(0, -totalH)));
            blk.Entities.Add(outer);

            // Vertical column dividers
            double vx = 0.0;
            for (int c = 0; c < colCount - 1; c++)
            {
                vx += colWidths[c];
                blk.Entities.Add(new Line(new XYZ(vx, 0, 0), new XYZ(vx, -totalH, 0))
                {
                    Layer = lyrThin,
                    LineWeight = GostStandards.MillimetersToLineWeight(0.22)
                });
            }
        }

        /// <summary>
        /// Splits an arbitrarily long GOST table (e.g. GOST 21.110-2013 Equipment Specification) cleanly across
        /// multiple Paper Space sheets: Page 1 gets the asked title block (form 3 by default) and Pages 2..N get GOST Form 6
        /// (15 mm title block), with repeated column headers and exact pre-measured row heights so ZERO rows ever
        /// collide with the title block!
        /// </summary>
        public static List<Layout> BuildPaginatedGostSpecSheets(
            CadDocument doc,
            JObject tableSpec,
            JObject sheetBaseSpec,
            int startSheetNum = 1)
        {
            var createdLayouts = new List<Layout>();
            if (doc == null || tableSpec == null) return createdLayouts;

            var headers = ReadHeaders(tableSpec);
            var allRows = ReadRows(tableSpec);

            int colCount = Math.Max(headers.Count, allRows.Count > 0 ? allRows.Max(r => r.Count) : 0);
            if (colCount == 0) return createdLayouts;

            string fmt = (sheetBaseSpec?.Value<string>("format") ?? "A3").Trim().ToUpperInvariant();
            bool landscape = sheetBaseSpec?.Value<bool?>("landscape") ?? (fmt != "A4");
            var paper = GostStandards.ResolvePaperSize(fmt, landscape);

            double textH = tableSpec.Value<double?>("text_height_mm") ?? 2.5;
            double headerBaseH = tableSpec.Value<double?>("header_height_mm") ?? (colCount == 9 ? EquipmentSpecHeader : 15.0);
            double rowBaseH = tableSpec.Value<double?>("row_height_mm") ?? 8.0;
            var textStyle = GostStandards.EnsureGostTextStyle(doc);
            double baseWf = textStyle != null && textStyle.Width > 0.05 && textStyle.Width <= 2.0
                ? textStyle.Width : TextMetrics.DefaultWidthFactor;

            // Compute exact column widths in paper mm
            double innerW = paper.WidthMm - 25.0; // Left 20 mm + Right 5 mm
            var colWidths = new double[colCount];
            if (tableSpec["col_widths"] is JArray wArr && wArr.Count > 0)
            {
                for (int c = 0; c < colCount; c++)
                    colWidths[c] = c < wArr.Count ? Math.Max(6.0, PrimitiveBuilder.ToDouble(wArr[c], 25.0)) : 25.0;
            }
            else if (colCount == 9)
            {
                EquipmentSpecWidths.CopyTo(colWidths, 0); // 395 mm, the frame of A3
            }
            else
            {
                for (int c = 0; c < colCount; c++)
                {
                    int maxChars = c < headers.Count ? headers[c].Length : 4;
                    foreach (var dr in allRows)
                        if (c < dr.Count && dr[c].Length > maxChars) maxChars = dr[c].Length;
                    colWidths[c] = Math.Max(14.0, Math.Min(95.0, maxChars * 2.2 + 5.0));
                }
            }
            double sumW = colWidths.Sum();
            if (sumW > innerW && sumW > 1e-6)
            {
                double shrink = innerW / sumW;
                if (shrink < 0.95)
                    BuildNotes.Warn($"Таблица «{tableSpec.Value<string>("title") ?? "без названия"}» шириной {sumW:0} мм не помещается на формате {paper.FormatName}: графы сужены до {shrink * 100:0} %. Возьмите формат шире.");
                for (int c = 0; c < colCount; c++) colWidths[c] = Math.Round(colWidths[c] * shrink, 2);
            }

            double EstimateRowHeight(List<string> cells, bool isHdr)
            {
                double maxH = isHdr ? headerBaseH : rowBaseH;
                for (int c = 0; c < colCount; c++)
                {
                    string raw = c < cells.Count ? (cells[c] ?? "") : "";
                    double cw = colWidths[c];
                    double padX = Math.Max(1.0, Math.Min(2.2, cw * 0.10));
                    double availW = Math.Max(2.5, cw - 2.0 * padX);
                    var (cellH, cellWf) = FitLongestWord(raw, availW, textH, baseWf);
                    var lines = WrapCellText(raw, availW, cellH, cellWf);
                    double widest = lines.Count > 0 ? lines.Max(l => TextMetrics.MeasureLineWidth(l, cellH, cellWf)) : 0.0;
                    if (widest > availW && widest > 1e-6)
                    {
                        cellH = Math.Max(1.4, cellH * Math.Max(0.65, availW / widest));
                        lines = WrapCellText(raw, availW, cellH, cellWf);
                    }
                    double padY = Math.Max(1.1, cellH * 0.45);
                    double blockH = lines.Count > 0
                        ? cellH + Math.Max(0, lines.Count - 1) * cellH * TextMetrics.DefaultLineSpacing
                        : cellH;
                    double need = blockH + 2.0 * padY;
                    if (need > maxH) maxH = need;
                }
                return maxH;
            }

            double measuredHdrH = headers.Count > 0 ? EstimateRowHeight(headers, true) : 0.0;
            bool hasTitle = !string.IsNullOrWhiteSpace(tableSpec.Value<string>("title"));
            double titleBand = hasTitle ? 10.0 : 0.0;

            // Available table heights:
            // Top frame = H - 5. Bottom frame = 5.
            // Page 1: table top = H - 5 - titleBand, bottom clearance = 5 + title block + 3 mm.
            // Pages 2+ (Form 6, 15 mm stamp): bottom clearance = 5 + 15 + 3 = 23 mm.
            // GOST 21.110-2013, clause 4.11: without a title page the first sheet has form 3, the next ones form 6.
            int firstForm = sheetBaseSpec?.Value<int?>("first_form") ?? sheetBaseSpec?.Value<int?>("stamp_form") ?? sheetBaseSpec?.Value<int?>("form") ?? 3;
            if (firstForm != 1 && (firstForm < 3 || firstForm > 6)) firstForm = 3;
            double firstStampH = GostTitleBlock.Height(firstForm);
            double page1AvailH = Math.Max(40.0, (paper.HeightMm - 5.0 - titleBand) - (5.0 + firstStampH + 3.0) - measuredHdrH);
            double pageNAvailH = Math.Max(40.0, (paper.HeightMm - 5.0 - titleBand) - (5.0 + 15.0 + 3.0) - measuredHdrH);

            // Partition rows greedily with exact measured heights
            var pages = new List<List<List<string>>>();
            var curPage = new List<List<string>>();
            double curUsedH = 0.0;
            double curLimitH = page1AvailH;

            foreach (var row in allRows)
            {
                double rh = EstimateRowHeight(row, false);
                if (curPage.Count > 0 && curUsedH + rh > curLimitH)
                {
                    pages.Add(curPage);
                    curPage = new List<List<string>>();
                    curUsedH = 0.0;
                    curLimitH = pageNAvailH;
                }
                curPage.Add(row);
                curUsedH += rh;
            }
            if (curPage.Count > 0 || pages.Count == 0)
                pages.Add(curPage);

            int totalPages = pages.Count;
            string baseName = (sheetBaseSpec?.Value<string>("name") ?? "Спецификация").Trim();
            string baseTitle = (tableSpec.Value<string>("title") ?? "").Trim();

            for (int pIdx = 0; pIdx < totalPages; pIdx++)
            {
                var sh = sheetBaseSpec != null ? (JObject)sheetBaseSpec.DeepClone() : new JObject();
                sh["format"] = fmt;
                sh["landscape"] = landscape;
                sh.Remove("stamp_form");
                sh["form"] = (pIdx == 0) ? firstForm : 6;
                sh["name"] = totalPages > 1 ? $"{baseName} л.{startSheetNum + pIdx}" : baseName;
                sh["sheet"] = (startSheetNum + pIdx).ToString(System.Globalization.CultureInfo.InvariantCulture);
                // Column 8 is filled on the first sheet only.
                if (pIdx == 0) sh["total_sheets"] = (startSheetNum + totalPages - 1).ToString(System.Globalization.CultureInfo.InvariantCulture);
                else foreach (string key in new[] { "total_sheets", "sheets_total", "листов" }) sh.Remove(key);
                sh["include_viewport"] = false;

                var layout = GostSheetGenerator.GenerateSheet(doc, sh, startSheetNum + pIdx, 1.0);
                if (layout == null) continue;

                var pageRows = new JArray();
                foreach (var r in pages[pIdx])
                    pageRows.Add(new JArray(r));

                double tableTopY = paper.HeightMm - 5.0 - (hasTitle ? 10.5 : 0.0);
                double tableLeftX = 20.0 + Math.Max(0.0, (innerW - colWidths.Sum()) * 0.5);

                var pageTblSpec = (JObject)tableSpec.DeepClone();
                pageTblSpec["pos"] = new JArray(tableLeftX, tableTopY);
                pageTblSpec["col_widths"] = new JArray(colWidths);
                pageTblSpec["rows"] = pageRows;
                pageTblSpec["header_height_mm"] = headerBaseH;
                if (totalPages > 1 && !string.IsNullOrEmpty(baseTitle))
                    pageTblSpec["title"] = pIdx == 0 ? baseTitle : $"{baseTitle} (продолжение, лист {startSheetNum + pIdx})";
                pageTblSpec.Remove("dock");
                pageTblSpec.Remove("layout");

                var tbl = BuildTable(doc, pageTblSpec, 1.0);
                if (tbl != null)
                    layout.AssociatedBlock.Entities.Add(tbl);

                createdLayouts.Add(layout);
            }

            return createdLayouts;
        }

        public static List<string> WrapCellText(string text, double availWidth, double capHeight, double widthFactor = TextMetrics.DefaultWidthFactor)
        {
            return TextMetrics.WrapTextToWidth(text, availWidth, capHeight, widthFactor);
        }

        /// <summary>A word a little wider than its cell is drawn narrower and lower instead of being torn in two.</summary>
        private static (double Height, double WidthFactor) FitLongestWord(string text, double availW, double textH, double wf)
        {
            double widest = 0.0;
            foreach (string word in (text ?? "").Split(new[] { ' ', '\t', '\r', '\n' }, StringSplitOptions.RemoveEmptyEntries))
                widest = Math.Max(widest, TextMetrics.MeasureLineWidth(word, textH, wf));
            double k = widest > availW ? availW / widest * 0.99 : 1.0;
            if (k >= 1.0 || k < 0.6) return (textH, wf); // a code longer than that is wrapped as before
            double narrow = Math.Max(k, 0.8);
            return (textH * k / narrow, wf * narrow);
        }

        /// <summary>GOST 21.110-2013, form 1: columns and the header row, mm.</summary>
        private static readonly double[] EquipmentSpecWidths = { 20, 130, 60, 35, 45, 20, 20, 25, 40 };
        private const double EquipmentSpecHeader = 32.0;

        private static bool IsNumericLike(string s)
        {
            if (string.IsNullOrWhiteSpace(s)) return false;
            string t = s.Trim();
            if (t.Length > 14) return false;
            int digits = 0;
            foreach (char ch in t)
            {
                if (char.IsDigit(ch)) { digits++; continue; }
                if (ch == '.' || ch == ',' || ch == '-' || ch == '+' || ch == '/' ||
                    ch == '%' || ch == '±' || ch == 'Ø' || ch == ' ' || ch == '—')
                    continue;
                // Any letters (e.g. "СП 60.13330", "СН-315-0.7") mean alphanumeric code/note, not pure number!
                return false;
            }
            return digits > 0;
        }
    }
}
