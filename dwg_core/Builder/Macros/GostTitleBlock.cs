using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using CSMath;

namespace AiDwgCore.Builder.Macros
{
    /// <summary>
    /// Geometry of the title blocks of GOST R 21.101 (forms 3-6) and GOST 2.104 (form 1), in mm from the lower left corner.
    /// The lines, the attributes and the fitting of texts all take the cells from here.
    /// </summary>
    internal static class GostTitleBlock
    {
        public const double Width = 185.0;

        public static double Height(int form) => form == 5 ? 40.0 : (form == 6 ? 15.0 : 55.0);

        internal sealed class Cell
        {
            public string Tag, Default = "";
            public double X, Y, W, H, TextH;
            public bool Left, Multiline;
        }

        /// <summary>Columns of the changes table and of the signatures below it.</summary>
        private static readonly double[] ChangeColumns = { 10, 20, 30, 40, 55, 65 }, SignColumns = { 20, 40, 55, 65 }, SignColumnsEskd = { 17, 40, 55, 65 };

        public static IReadOnlyList<Cell> Cells(int form)
        {
            var c = new List<Cell>();
            void Add(string tag, double x, double y, double w, double h, double textH, bool multi = false, string def = "") =>
                c.Add(new Cell { Tag = tag, X = x, Y = y, W = w, H = h, TextH = textH, Multiline = multi, Default = def });
            void Sign(string tag, double y) =>
                c.Add(new Cell { Tag = tag, X = form == 1 ? 17 : 20, Y = y, W = form == 1 ? 23 : 20, H = 5, TextH = 2.1, Left = true });

            if (form == 6)
            {
                Add("ШИФР", 65, 0, 110, 15, 3.5);
                Add("ЛИСТ", 175, 0, 10, 8, 3.0, def: "2");
            }
            else if (form == 1 || form == 4)
            {
                double massX = 150, scaleX = form == 1 ? 167 : 165;
                Add("ШИФР", 65, 40, 120, 15, 3.8);
                Add("НАИМ", 65, 15, 70, 25, 3.2, true);
                Add("МАТЕРИАЛ", 65, 0, 70, 15, 2.8, true);
                Add("СТАДИЯ", 135, 20, 15, 15, 2.8);
                Add("МАССА", massX, 20, scaleX - massX, 15, 2.8);
                Add("МАСШТАБ", scaleX, 20, 185 - scaleX, 15, 2.8);
                Add("ЛИСТ", 146, 15, 9, 5, 2.3, def: "1");
                Add("ЛИСТОВ", 171, 15, 14, 5, 2.3, def: "1");
                Add("ОРГАНИЗАЦИЯ", 135, 0, 50, 15, 2.8, true);
            }
            else
            {
                double top = Height(form);
                if (form == 5)
                {
                    Add("ШИФР", 65, 25, 120, 15, 3.5);
                    Add("НАИМ", 65, 0, 70, 25, 3.0, true);
                }
                else
                {
                    Add("ШИФР", 65, 45, 120, 10, 3.5);
                    Add("ОБЪЕКТ", 65, 30, 120, 15, 2.6, true);
                    Add("ЗДАНИЕ", 65, 15, 70, 15, 2.5, true);
                    Add("НАИМ", 65, 0, 70, 15, 2.8, true);
                }
                double h = form == 5 ? 5 : 10;
                Add("СТАДИЯ", 135, 15, 15, h, 3.0);
                Add("ЛИСТ", 150, 15, 15, h, 3.0, def: "1");
                Add("ЛИСТОВ", 165, 15, 20, h, 3.0, def: "1");
                Add("ОРГАНИЗАЦИЯ", 135, 0, 50, 15, 2.8, true);
            }

            if (form != 6)
            {
                double first = form == 5 ? 15 : 25;
                Sign("РАЗРАБ", first);
                Sign("ПРОВ", first - 5);
                Sign("ГИП", form == 1 ? 0 : (form == 5 ? 0 : 10));
                Sign("НКОНТР", form == 1 || form == 5 ? 5 : 0);
                Add("ДАТА", 55, first, 10, 5, 1.9);
            }
            if (form != 1)
            {
                // RevisionCloudGenerator fills these rows, the lowest one first.
                double bottom = form == 6 ? 5 : (form == 5 ? 25 : 35);
                int rows = form == 6 ? 2 : (form == 5 ? 3 : 4);
                for (int r = 1; r <= rows; r++)
                {
                    double y = bottom + (r - 1) * 5.0;
                    Add($"ИЗМ_{r}", 0, y, 10, 5, 1.8);
                    Add($"КОЛУЧ_{r}", 10, y, 10, 5, 1.8);
                    Add($"ЛИСТ_ИЗМ_{r}", 20, y, 10, 5, 1.8);
                    Add($"ДОК_{r}", 30, y, 10, 5, 1.7);
                    Add($"ДАТА_ИЗМ_{r}", 55, y, 10, 5, 1.7);
                }
            }
            return c;
        }

        public static BlockRecord EnsureDefinition(CadDocument doc, int form, string blockPrefix, string thickLayerName, string thinLayerName)
        {
            string blkName = $"{blockPrefix}{form}";
            var existing = doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(blkName, StringComparison.OrdinalIgnoreCase));
            if (existing != null) return existing;

            var blk = new BlockRecord(blkName);
            var thick = GostStandards.EnsureLayer(doc, thickLayerName, 7, 0.60);
            var thin = GostStandards.EnsureLayer(doc, thinLayerName, 7, 0.20);
            var ts = GostStandards.EnsureGostTextStyle(doc);
            double height = Height(form);

            void H(double x1, double x2, double y, bool t = true) =>
                blk.Entities.Add(new Line(new XYZ(x1, y, 0), new XYZ(x2, y, 0)) { Layer = t ? thick : thin });
            void V(double x, double y1, double y2, bool t = true) =>
                blk.Entities.Add(new Line(new XYZ(x, y1, 0), new XYZ(x, y2, 0)) { Layer = t ? thick : thin });
            // A caption in the cell x, y, w, h; captions of the signature rows start at the left side.
            void Caption(string text, double x, double y, double w, double h, double textH = 1.8, bool left = false)
            {
                double wf = 0.78, max = w - (left ? 1.8 : 1.4), width = TextMetrics.MeasureLineWidth(text, textH, wf);
                if (width > max)
                {
                    textH = Math.Max(1.35, textH * Math.Max(0.75, max / width));
                    width = TextMetrics.MeasureLineWidth(text, textH, wf);
                    if (width > max) wf = Math.Max(0.55, wf * (max / width) * 0.96);
                }
                var at = new XYZ(left ? x + 1.2 : x + w * 0.5, y + h * 0.5, 0);
                blk.Entities.Add(new TextEntity(text)
                {
                    InsertPoint = at,
                    AlignmentPoint = at,
                    Height = textH,
                    WidthFactor = wf,
                    HorizontalAlignment = left ? TextHorizontalAlignment.Left : TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = thin
                });
            }

            blk.Entities.Add(GostSheetGenerator.MakeRect(0, 0, Width, height, thick, 0.60));

            // Left part: the changes, their header row and the signatures.
            double headerY = form == 6 ? 0 : (form == 5 ? 20 : 30);
            var changes = form == 1 ? new double[] { 7, 17, 40, 55, 65 } : ChangeColumns;
            foreach (double x in changes) V(x, x == 65 ? 0 : headerY, height, x == 65);
            if (headerY > 0)
                foreach (double x in form == 1 ? SignColumnsEskd : SignColumns)
                    if (x < 65) V(x, 0, headerY, false);
            for (double y = 5; y < height; y += 5) H(0, 65, y, headerY > 0 && (y == headerY || y == headerY + 5));

            var heads = form == 1 ? new[] { "Изм.", "Лист", "№ докум.", "Подп.", "Дата" } : new[] { "Изм.", "Кол.уч.", "Лист", "№ док.", "Подп.", "Дата" };
            for (int i = 0; i < heads.Length; i++)
            {
                double x0 = i == 0 ? 0 : changes[i - 1];
                Caption(heads[i], x0, headerY, changes[i] - x0, 5);
            }
            var roles = form == 1 ? new[] { "Разраб.", "Пров.", "Т.контр.", "", "Н.контр.", "Утв." }
                : form == 5 ? new[] { "Разраб.", "Пров.", "Н.контр.", "ГИП" }
                : form == 6 ? new string[0] : new[] { "Разраб.", "Пров.", "Т.контр.", "ГИП", "", "Н.контр." };
            for (int i = 0; i < roles.Length; i++)
                if (roles[i].Length > 0) Caption(roles[i], 0, headerY - 5 * (i + 1), form == 1 ? 17 : 20, 5, 1.85, true);

            // Right part.
            if (form == 6)
            {
                V(175, 0, 15);
                H(175, 185, 8);
                Caption("Лист", 175, 8, 10, 7, 1.9);
            }
            else if (form == 1 || form == 4)
            {
                double scaleX = form == 1 ? 167 : 165;
                H(65, 185, 40);
                H(65, 185, 15);
                H(135, 185, 35);
                H(135, 185, 20);
                V(135, 0, 40);
                V(150, 20, 40);
                V(scaleX, 20, 40);
                V(155, 15, 20);
                Caption(form == 1 ? "Лит." : "Стадия", 135, 35, 15, 5, 1.85);
                Caption("Масса", 150, 35, scaleX - 150, 5, 1.85);
                Caption("Масштаб", scaleX, 35, 185 - scaleX, 5, 1.85);
                Caption("Лист", 135, 15, 11, 5, 1.8);
                Caption("Листов", 155, 15, 16, 5, 1.8);
            }
            else
            {
                double codeY = form == 5 ? 25 : 45;
                H(65, 185, codeY);
                if (form == 3)
                {
                    H(65, 185, 30);
                    H(65, 135, 15);
                }
                double headY = form == 5 ? 20 : 25, topY = form == 5 ? 25 : 30;
                H(135, 185, 15);
                H(135, 185, headY);
                V(135, 0, topY);
                V(150, 15, topY);
                V(165, 15, topY);
                Caption("Стадия", 135, headY, 15, 5, 1.85);
                Caption("Лист", 150, headY, 15, 5, 1.85);
                Caption("Листов", 165, headY, 20, 5, 1.85);
            }

            foreach (var c in Cells(form))
            {
                var at = new XYZ(c.Left ? c.X + 1.2 : c.X + c.W * 0.5, c.Y + c.H * 0.5, 0);
                blk.Entities.Add(new AttributeDefinition
                {
                    Tag = c.Tag,
                    Prompt = c.Tag,
                    Value = c.Default,
                    InsertPoint = at,
                    AlignmentPoint = at,
                    Height = c.TextH,
                    WidthFactor = 0.82,
                    HorizontalAlignment = c.Left ? TextHorizontalAlignment.Left : TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = thick
                });
            }
            doc.BlockRecords.Add(blk);
            return blk;
        }

        /// <summary>
        /// Additional columns in the binding margin: 12 mm wide, 85 mm high (GOST R 21.101) or 145 mm (GOST 2.104),
        /// and the table of approvals above them on the first sheet of a construction document.
        /// </summary>
        public static void DrawAdditionalColumns(BlockRecord paper, int form, double frameX, double frameY, double sheetH, Layer thick, Layer thin, TextStyle ts)
        {
            void Rect(double x, double y, double w, double h) =>
                paper.Entities.Add(GostSheetGenerator.MakeRect(x, y, w, h, thick, 0.50));
            void Ln(double x1, double y1, double x2, double y2, Layer l) =>
                paper.Entities.Add(new Line(new XYZ(x1, y1, 0), new XYZ(x2, y2, 0)) { Layer = l });
            void Vertical(string text, double x, double y, double h, double textH)
            {
                double w = TextMetrics.MeasureLineWidth(text, textH, 0.78);
                if (w > h - 2.0) textH *= (h - 2.0) / w;
                paper.Entities.Add(new TextEntity(text)
                {
                    InsertPoint = new XYZ(x + 2.5, y + h * 0.5, 0),
                    AlignmentPoint = new XYZ(x + 2.5, y + h * 0.5, 0),
                    Height = textH,
                    WidthFactor = 0.78,
                    Rotation = Math.PI * 0.5,
                    HorizontalAlignment = TextHorizontalAlignment.Center,
                    VerticalAlignment = TextVerticalAlignmentType.Middle,
                    Style = ts,
                    Layer = thin
                });
            }

            var rows = new List<(string Name, double H)> { ("Инв. № подл.", 25), ("Подп. и дата", 35), ("Взам. инв. №", 25) };
            if (form == 1) rows.AddRange(new[] { ("Инв. № дубл.", 25.0), ("Подп. и дата", 35.0) });
            double total = rows.Sum(r => r.H), x0 = frameX - 12.0, at = frameY;
            if (sheetH < frameY + total + 5.0) return;
            Rect(x0, frameY, 12.0, total);
            Ln(x0 + 5.0, frameY, x0 + 5.0, frameY + total, thin);
            foreach (var r in rows)
            {
                if (at > frameY) Ln(x0, at, frameX, at, thick);
                Vertical(r.Name, x0, at, r.H, 1.85);
                at += r.H;
            }

            const double approvalsH = 65.0;
            if (form == 1 || form == 6 || sheetH < at + approvalsH + 5.0) return;
            double ax = frameX - 15.0;
            Rect(ax, at, 15.0, approvalsH);
            Ln(ax + 5.0, at, ax + 5.0, at + approvalsH, thin);
            Ln(ax + 10.0, at, ax + 10.0, at + approvalsH, thin);
            foreach (double dy in new[] { 20.0, 40.0, 55.0 }) Ln(ax + 5.0, at + dy, frameX, at + dy, thin);
            Vertical("Согласовано", ax, at, approvalsH, 1.85);
        }
    }
}
