using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// W1-06..W1-08: Full multi-run AutoCAD MText parser and unified ICanvas2D renderer.
    /// Supports nested {...} formatting stacks, per-run fonts (\f/\F), heights (\H abs & relative x),
    /// colors (\C ACI & \c TrueColor), width factors (\W), tracking (\T), oblique angles (\Q),
    /// underline/overline/strikethrough (\L/\O/\K), stacked fractions & GOST tolerances (\S^, \S/, \S#),
    /// paragraph alignment (\pxql/\pxqc/\pxqr), word wrapping across mixed-font runs, and colored background masks.
    /// </summary>
    internal static class MTextRichRenderer
    {
        internal enum ParagraphAlign
        {
            Inherit = 0,
            Left = 1,
            Center = 2,
            Right = 3
        }

        private struct RunState
        {
            public string FontFamily;
            public string FontFilename;
            public bool Bold;
            public bool Italic;
            public double ObliqueRad;
            public double CapHeight;
            public double WidthFactor;
            public double Tracking;
            public RgbColor Color;
            public bool Underline;
            public bool Overline;
            public bool Strikethrough;
            public int StackAlign; // 0=bottom, 1=center, 2=top
        }

        internal sealed class MTextRun
        {
            public string Text;
            public bool IsFraction;
            public bool IsTab;
            public string Numerator;
            public string Denominator;
            public char FractionKind; // '^' tolerance, '/' horizontal bar, '#' diagonal slash
            public int FractionAlign;
            public double CapHeight;
            public double WidthFactor;
            public double Tracking;
            public RgbColor Color;
            public bool Underline;
            public bool Overline;
            public bool Strikethrough;
            public TextRenderStyle Style;
            public TrueTypeFontData ResolvedFont;
            public double MeasuredWidth;
        }

        internal sealed class MTextParagraph
        {
            public ParagraphAlign Align = ParagraphAlign.Inherit;
            /// <summary>Indents and tab stops from the left edge of the text box, in drawing units (\pi, l, r, t).</summary>
            public double FirstIndent, LeftIndent, RightIndent;
            public double[] Tabs = Array.Empty<double>();
            /// <summary>\ps: multiple of the normal line pitch (m) or a fixed pitch in drawing units (e, a).</summary>
            public double LineMultiple = 1.0, LinePitch;
            public double SpaceBefore, SpaceAfter;
            /// <summary>Text height in effect at the end of the paragraph: the height of an empty line.</summary>
            public double CapHeight;
            public readonly List<MTextRun> Runs = new List<MTextRun>();

            public MTextParagraph Next() => new MTextParagraph
            {
                Align = Align, FirstIndent = FirstIndent, LeftIndent = LeftIndent, RightIndent = RightIndent, Tabs = Tabs,
                LineMultiple = LineMultiple, LinePitch = LinePitch, SpaceBefore = SpaceBefore, SpaceAfter = SpaceAfter
            };
        }

        private sealed class VisualLine
        {
            public ParagraphAlign Align = ParagraphAlign.Inherit;
            public readonly List<MTextRun> Runs = new List<MTextRun>();
            public double Width;
            public double MaxCapHeight;
            /// <summary>Start of the line and the space kept free on the right, from the edges of the text box.</summary>
            public double X0, RightIndent;
            public double LineMultiple = 1.0, LinePitch;
            /// <summary>Additional distance to the next line (space between paragraphs).</summary>
            public double ExtraAfter;
        }

        /// <summary>
        /// Fast check for whether an MText value requires the multi-run rich renderer
        /// (inline stacks, colors, underlines/overlines/strikethrough, mixed fonts/heights, or paragraph alignment).
        /// </summary>
        public static bool NeedsRichRenderer(MText mt)
        {
            if (mt == null) return false;
            string raw = mt.Value ?? "";
            if (string.IsNullOrEmpty(raw)) return false;

            // Colored background mask (beyond simple white wipeout) uses rich renderer
            if (mt.BackgroundFillFlags.HasFlag(BackgroundFillFlags.UseBackgroundFillColor) &&
                !mt.BackgroundFillFlags.HasFlag(BackgroundFillFlags.UseDrawingWindowColor))
                return true;

            if (raw.IndexOf('\t') >= 0 || raw.IndexOf("^I", StringComparison.Ordinal) >= 0) return true;

            int fontSwitches = 0;
            int heightSwitches = 0;
            for (int i = 0; i < raw.Length - 1; i++)
            {
                if (raw[i] == '%' && i + 2 < raw.Length && raw[i + 1] == '%')
                {
                    char code = char.ToLowerInvariant(raw[i + 2]);
                    if (code == 'u' || code == 'o') return true;
                }
                if (raw[i] != '\\') continue;
                char next = raw[i + 1];
                if (next == '\\' || next == '{' || next == '}') { i++; continue; }
                switch (next)
                {
                    case 'S':
                    case 'C':
                    case 'c':
                    case 'L':
                    case 'l':
                    case 'O':
                    case 'o':
                    case 'K':
                    case 'k':
                    case 'p':
                    case 'W':
                    case 'w':
                    case 'T':
                    case 't':
                    case 'Q':
                    case 'q':
                        return true;
                    case 'f':
                    case 'F':
                        fontSwitches++;
                        if (fontSwitches > 1 || i > 2) return true;
                        break;
                    case 'H':
                    case 'h':
                        heightSwitches++;
                        if (heightSwitches > 1 || i > 2) return true;
                        break;
                }
            }
            // Nested groups with formatting inside mid-text
            if (raw.IndexOf('{', 1) >= 0 && raw.IndexOf('\\') >= 0)
                return true;
            return false;
        }

        public static List<MTextParagraph> Parse(
            string raw,
            TextStyle baseTextStyle,
            double baseCapHeight,
            double baseWidthFactor,
            RgbColor baseColor,
            bool monochrome,
            bool darkBackground,
            RgbColor? layerColor = null)
        {
            RgbColor effLayerColor = layerColor ?? baseColor;
            var baseStyle = TextMetrics.ResolveCadTextStyle(baseTextStyle, null, 0.0);
            var state = new RunState
            {
                FontFamily = baseStyle.FontFamily,
                FontFilename = baseStyle.FontFilename,
                Bold = baseStyle.Bold,
                Italic = baseStyle.Italic,
                ObliqueRad = baseStyle.ObliqueAngleRad,
                CapHeight = baseCapHeight > 1e-9 ? baseCapHeight : 2.5,
                WidthFactor = baseWidthFactor > 0.05 ? baseWidthFactor : TextMetrics.DefaultWidthFactor,
                Tracking = 1.0,
                Color = baseColor,
                Underline = false,
                Overline = false,
                Strikethrough = false,
                StackAlign = 1
            };

            var stack = new Stack<RunState>();
            var paragraphs = new List<MTextParagraph>();
            var curPara = new MTextParagraph();
            paragraphs.Add(curPara);
            var buf = new StringBuilder();
            // Paragraph distances are multiples of the text height after an "x" (\pxi-3,l3;), drawing units otherwise.
            double paraUnit = 1.0;

            void NewParagraph()
            {
                FlushBuf();
                curPara.CapHeight = state.CapHeight;
                curPara = curPara.Next();
                paragraphs.Add(curPara);
            }

            void AddTab()
            {
                FlushBuf();
                curPara.Runs.Add(new MTextRun
                {
                    IsTab = true, Text = "", CapHeight = state.CapHeight, WidthFactor = state.WidthFactor, Tracking = 1.0,
                    Color = state.Color, Underline = state.Underline, Overline = state.Overline, Strikethrough = state.Strikethrough
                });
            }

            void FlushBuf()
            {
                if (buf.Length == 0) return;
                string txt = buf.ToString();
                buf.Clear();
                var st = new TextRenderStyle
                {
                    FontFamily = state.FontFamily,
                    FontFilename = state.FontFilename,
                    Bold = state.Bold,
                    Italic = state.Italic,
                    ObliqueAngleRad = state.ObliqueRad,
                    LineSpacingFactor = 0.0,
                    Tracking = state.Tracking
                };
                var font = TrueTypeFontData.ResolveFont(st.FontFamily, st.FontFilename, st.Bold, st.Italic, out _, txt);
                curPara.Runs.Add(new MTextRun
                {
                    Text = txt,
                    CapHeight = state.CapHeight,
                    WidthFactor = state.WidthFactor,
                    Tracking = state.Tracking,
                    Color = state.Color,
                    Underline = state.Underline,
                    Overline = state.Overline,
                    Strikethrough = state.Strikethrough,
                    Style = st,
                    ResolvedFont = font
                });
            }

            string s = (raw ?? "").Replace("\r\n", "\n").Replace("\r", "\n");
            int i = 0;
            while (i < s.Length)
            {
                char ch = s[i];
                if (ch == '\n')
                {
                    NewParagraph();
                    i++;
                    continue;
                }
                if (ch == '{')
                {
                    FlushBuf();
                    stack.Push(state);
                    i++;
                    continue;
                }
                if (ch == '}')
                {
                    FlushBuf();
                    if (stack.Count > 0)
                        state = stack.Pop();
                    i++;
                    continue;
                }
                if (ch == '^' && i + 1 < s.Length)
                {
                    char cNext = s[i + 1];
                    if (cNext == 'I' || cNext == 'i')
                    {
                        AddTab();
                        i += 2;
                        continue;
                    }
                    if (cNext == 'J' || cNext == 'j' || cNext == 'M' || cNext == 'm')
                    {
                        NewParagraph();
                        i += 2;
                        continue;
                    }
                }
                if (ch == '\t')
                {
                    AddTab();
                    i++;
                    continue;
                }
                if (ch == '%' && i + 2 < s.Length && s[i + 1] == '%')
                {
                    char c2 = char.ToLowerInvariant(s[i + 2]);
                    if (c2 == 'c') { buf.Append('Ø'); i += 3; continue; }
                    if (c2 == 'd') { buf.Append('°'); i += 3; continue; }
                    if (c2 == 'p') { buf.Append('±'); i += 3; continue; }
                    if (c2 == '%') { buf.Append('%'); i += 3; continue; }
                    if (c2 == 'u') { FlushBuf(); state.Underline = !state.Underline; i += 3; continue; }
                    if (c2 == 'o') { FlushBuf(); state.Overline = !state.Overline; i += 3; continue; }
                    if (c2 == 'k') { FlushBuf(); state.Strikethrough = !state.Strikethrough; i += 3; continue; }
                    if (i + 4 < s.Length && char.IsDigit(s[i + 2]) && char.IsDigit(s[i + 3]) && char.IsDigit(s[i + 4]))
                    {
                        string numStr = s.Substring(i + 2, 3);
                        if (int.TryParse(numStr, NumberStyles.Integer, CultureInfo.InvariantCulture, out int code))
                        {
                            if (code == 127 || code == 176) buf.Append('°');
                            else if (code == 128 || code == 177) buf.Append('±');
                            else if (code == 129 || code == 216) buf.Append('Ø');
                            else if (code >= 32 && code <= 126) buf.Append((char)code);
                            else if (code >= 160 && code <= 255)
                            {
                                try { buf.Append(System.Text.Encoding.GetEncoding(1251).GetString(new[] { (byte)code })); }
                                catch { buf.Append((char)code); }
                            }
                            i += 5;
                            continue;
                        }
                    }
                }
                if (ch == '\\' && i + 1 < s.Length)
                {
                    char cmd = s[i + 1];
                    if (cmd == '\\' || cmd == '{' || cmd == '}')
                    {
                        buf.Append(cmd);
                        i += 2;
                        continue;
                    }
                    if (cmd == '~')
                    {
                        buf.Append(' ');
                        i += 2;
                        continue;
                    }
                    if (cmd == 'P' || cmd == 'N')
                    {
                        NewParagraph();
                        i += 2;
                        continue;
                    }
                    if (cmd == 'L' || cmd == 'l') { FlushBuf(); state.Underline = (cmd == 'L'); i += 2; continue; }
                    if (cmd == 'O' || cmd == 'o') { FlushBuf(); state.Overline = (cmd == 'O'); i += 2; continue; }
                    if (cmd == 'K' || cmd == 'k') { FlushBuf(); state.Strikethrough = (cmd == 'K'); i += 2; continue; }
                    if (cmd == 'U' && i + 6 < s.Length && s[i + 2] == '+')
                    {
                        string hex = s.Substring(i + 3, 4);
                        if (int.TryParse(hex, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out int codePt))
                        {
                            buf.Append((char)codePt);
                            i += 7;
                            continue;
                        }
                    }

                    int semi = s.IndexOf(';', i + 2);
                    if (semi > i + 1)
                    {
                        string payload = s.Substring(i + 2, semi - (i + 2));
                        switch (cmd)
                        {
                            case 'f':
                            case 'F':
                                FlushBuf();
                                ApplyFontSwitch(ref state, payload, cmd == 'F');
                                i = semi + 1;
                                continue;
                            case 'H':
                            case 'h':
                                FlushBuf();
                                ApplyHeightSwitch(ref state, payload);
                                i = semi + 1;
                                continue;
                            case 'W':
                            case 'w':
                                FlushBuf();
                                ApplyWidthSwitch(ref state, payload);
                                i = semi + 1;
                                continue;
                            case 'T':
                            case 't':
                                FlushBuf();
                                if (double.TryParse(payload.Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double trk) && trk >= 0.5 && trk <= 4.0)
                                    state.Tracking = trk;
                                i = semi + 1;
                                continue;
                            case 'Q':
                            case 'q':
                                FlushBuf();
                                if (double.TryParse(payload.Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double qDeg))
                                    state.ObliqueRad = qDeg * Math.PI / 180.0;
                                i = semi + 1;
                                continue;
                            case 'C':
                                FlushBuf();
                                if (int.TryParse(payload.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out int aci))
                                    state.Color = ResolveInlineAciColor(aci, baseColor, effLayerColor, monochrome, darkBackground);
                                i = semi + 1;
                                continue;
                            case 'c':
                                FlushBuf();
                                if (int.TryParse(payload.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out int bgr))
                                    state.Color = ResolveInlineTrueColor(bgr, baseColor, monochrome, darkBackground);
                                i = semi + 1;
                                continue;
                            case 'A':
                                if (int.TryParse(payload.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture, out int sa))
                                    state.StackAlign = Math.Max(0, Math.Min(2, sa));
                                i = semi + 1;
                                continue;
                            case 'S':
                                FlushBuf();
                                EmitStackedFraction(curPara, state, payload);
                                i = semi + 1;
                                continue;
                            case 'p':
                                ApplyParagraphFormatting(curPara, payload, baseCapHeight, ref paraUnit);
                                i = semi + 1;
                                continue;
                            default:
                                // Unknown semicolon-terminated formatting code (\px..., \m..., etc.) — skip cleanly
                                i = semi + 1;
                                continue;
                        }
                    }
                }

                buf.Append(ch);
                i++;
            }
            FlushBuf();
            curPara.CapHeight = state.CapHeight;
            return paragraphs;
        }

        private static void ApplyFontSwitch(ref RunState state, string payload, bool isFilenameForm)
        {
            if (string.IsNullOrWhiteSpace(payload)) return;
            var parts = payload.Split('|');
            string main = parts[0].Trim();
            if (!string.IsNullOrEmpty(main))
            {
                if (isFilenameForm || main.EndsWith(".ttf", StringComparison.OrdinalIgnoreCase) ||
                    main.EndsWith(".otf", StringComparison.OrdinalIgnoreCase) ||
                    main.EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                {
                    state.FontFilename = main;
                    if (!main.EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                        state.FontFamily = System.IO.Path.GetFileNameWithoutExtension(main);
                }
                else
                {
                    state.FontFamily = main;
                    state.FontFilename = null;
                }
            }
            for (int k = 1; k < parts.Length; k++)
            {
                string p = parts[k].Trim();
                if (p.Length >= 2 && (p[0] == 'b' || p[0] == 'B'))
                    state.Bold = p[1] == '1';
                else if (p.Length >= 2 && (p[0] == 'i' || p[0] == 'I'))
                    state.Italic = p[1] == '1';
            }
        }

        private static void ApplyHeightSwitch(ref RunState state, string payload)
        {
            string t = (payload ?? "").Trim();
            if (string.IsNullOrEmpty(t)) return;
            bool rel = t.EndsWith("x", StringComparison.OrdinalIgnoreCase);
            if (rel) t = t.Substring(0, t.Length - 1).Trim();
            if (double.TryParse(t.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double v) && v > 1e-9)
            {
                state.CapHeight = rel ? state.CapHeight * v : v;
            }
        }

        private static void ApplyWidthSwitch(ref RunState state, string payload)
        {
            string t = (payload ?? "").Trim();
            if (string.IsNullOrEmpty(t)) return;
            bool rel = t.EndsWith("x", StringComparison.OrdinalIgnoreCase);
            if (rel) t = t.Substring(0, t.Length - 1).Trim();
            if (double.TryParse(t.Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double v) && v > 0.05)
            {
                double nw = rel ? (state.WidthFactor * v) : v;
                state.WidthFactor = Math.Max(0.10, Math.Min(5.0, nw));
            }
        }

        private static RgbColor ResolveInlineAciColor(int aci, RgbColor baseColor, RgbColor layerColor, bool monochrome, bool darkBackground)
        {
            if (monochrome) return baseColor;
            // In AutoCAD MText, \C256; means ByLayer and \C0; means ByBlock.
            if (aci == 256) return layerColor;
            if (aci <= 0 || aci > 256) return baseColor;
            if (aci == 7) return darkBackground ? new RgbColor(255, 255, 255, baseColor.A) : new RgbColor(24, 27, 33, baseColor.A);
            if (aci >= 10 && aci <= 255)
            {
                var rgb = ACadSharp.Color.GetIndexRGB((byte)aci);
                if (!darkBackground && rgb[0] == 255 && rgb[1] == 255 && rgb[2] == 255)
                    return new RgbColor(28, 30, 36, baseColor.A);
                return new RgbColor(rgb[0], rgb[1], rgb[2], baseColor.A);
            }
            switch (aci)
            {
                case 1: return new RgbColor(195, 28, 28, baseColor.A);
                case 2: return new RgbColor(165, 112, 0, baseColor.A);
                case 3: return new RgbColor(18, 130, 48, baseColor.A);
                case 4: return new RgbColor(0, 128, 152, baseColor.A);
                case 5: return new RgbColor(24, 68, 185, baseColor.A);
                case 6: return new RgbColor(152, 32, 142, baseColor.A);
                case 8: return new RgbColor(108, 114, 124, baseColor.A);
                case 9: return new RgbColor(148, 154, 164, baseColor.A);
                default: return baseColor;
            }
        }

        private static RgbColor ResolveInlineTrueColor(int bgr, RgbColor baseColor, bool monochrome, bool darkBackground)
        {
            if (monochrome) return baseColor;
            byte r = (byte)(bgr & 0xFF);
            byte g = (byte)((bgr >> 8) & 0xFF);
            byte b = (byte)((bgr >> 16) & 0xFF);
            if (!darkBackground && r > 225 && g > 225 && b > 225)
                return new RgbColor(28, 30, 36, baseColor.A);
            if (darkBackground && r < 30 && g < 30 && b < 30)
                return new RgbColor(255, 255, 255, baseColor.A);
            return new RgbColor(r, g, b, baseColor.A);
        }

        private static void EmitStackedFraction(MTextParagraph para, RunState state, string payload)
        {
            if (string.IsNullOrEmpty(payload)) return;
            char kind = '^';
            int sepIdx = payload.IndexOf('/');
            if (sepIdx >= 0) kind = '/';
            else
            {
                sepIdx = payload.IndexOf('#');
                if (sepIdx >= 0) kind = '#';
                else
                {
                    sepIdx = payload.IndexOf('^');
                    if (sepIdx >= 0) kind = '^';
                }
            }
            string num = sepIdx >= 0 ? payload.Substring(0, sepIdx).Trim() : payload.Trim();
            string den = sepIdx >= 0 ? payload.Substring(sepIdx + 1).Trim() : "";
            var st = new TextRenderStyle
            {
                FontFamily = state.FontFamily,
                FontFilename = state.FontFilename,
                Bold = state.Bold,
                Italic = state.Italic,
                ObliqueAngleRad = state.ObliqueRad,
                LineSpacingFactor = 0.0,
                Tracking = state.Tracking
            };
            var font = TrueTypeFontData.ResolveFont(st.FontFamily, st.FontFilename, st.Bold, st.Italic, out _, num + den);
            para.Runs.Add(new MTextRun
            {
                IsFraction = true,
                Numerator = num,
                Denominator = den,
                FractionKind = kind,
                FractionAlign = state.StackAlign,
                Text = num + kind + den,
                CapHeight = state.CapHeight,
                WidthFactor = state.WidthFactor,
                Tracking = state.Tracking,
                Color = state.Color,
                Underline = state.Underline,
                Overline = state.Overline,
                Strikethrough = state.Strikethrough,
                Style = st,
                ResolvedFont = font
            });
        }

        private static void ApplyParagraphFormatting(MTextParagraph para, string payload, double textHeight, ref double unit)
        {
            if (string.IsNullOrEmpty(payload)) return;
            List<double> tabs = null;
            foreach (string part in payload.Split(','))
            {
                string p = part.Trim();
                if (p.StartsWith("x", StringComparison.Ordinal))
                {
                    unit = textHeight;
                    p = p.Substring(1);
                }
                if (p.Length == 0) continue;
                double Value(int from, double reset) =>
                    double.TryParse(p.Substring(from), NumberStyles.Float, CultureInfo.InvariantCulture, out double v) ? v : reset;

                char c = p[0];
                if (tabs != null && (char.IsDigit(c) || c == '.' || c == '-' || c == 'c'))
                {
                    double t = Value(char.IsLetter(c) ? 1 : 0, 0.0) * unit;
                    if (t > 0) tabs.Add(t);
                    continue;
                }
                switch (c)
                {
                    case 'q':
                        if (p.Length < 2) break;
                        switch (p[1])
                        {
                            case 'c': para.Align = ParagraphAlign.Center; break;
                            case 'r': para.Align = ParagraphAlign.Right; break;
                            case 'l': case 'j': case 'd': para.Align = ParagraphAlign.Left; break;
                            case '*': para.Align = ParagraphAlign.Inherit; break;
                        }
                        break;
                    case 'i': para.FirstIndent = Value(1, 0.0) * unit; break;
                    case 'l': para.LeftIndent = Value(1, 0.0) * unit; break;
                    case 'r': para.RightIndent = Math.Max(0.0, Value(1, 0.0) * unit); break;
                    case 'b': para.SpaceBefore = Math.Max(0.0, Value(1, 0.0) * unit); break;
                    case 'a': para.SpaceAfter = Math.Max(0.0, Value(1, 0.0) * unit); break;
                    case 's':
                        para.LineMultiple = 1.0;
                        para.LinePitch = 0.0;
                        if (p.Length > 2 && p[1] == 'm') para.LineMultiple = Math.Max(0.1, Value(2, 1.0));
                        else if (p.Length > 2 && (p[1] == 'e' || p[1] == 'a')) para.LinePitch = Math.Max(0.0, Value(2, 0.0) * unit);
                        break;
                    case 't':
                    {
                        tabs = new List<double>();
                        string rest = p.Substring(1);
                        int digit = rest.Length > 0 && char.IsLetter(rest[0]) ? 2 : 1; // tc3, tr3, td3: stop with its own alignment
                        double t = Value(digit, 0.0) * unit;
                        if (t > 0) tabs.Add(t);
                        break;
                    }
                }
            }
            if (tabs != null) para.Tabs = tabs.OrderBy(t => t).ToArray();
        }

        /// <summary>Position of the text after a tab: next stop, the left indent, or the default grid of 4 text heights.</summary>
        private static double NextTab(MTextParagraph para, double x, double textHeight)
        {
            double eps = textHeight * 0.05;
            foreach (double t in para.Tabs)
                if (t > x + eps) return para.LeftIndent > x + eps ? Math.Min(t, para.LeftIndent) : t;
            if (para.LeftIndent > x + eps) return para.LeftIndent;
            double step = textHeight * 4.0;
            return (Math.Floor((x + eps) / step) + 1.0) * step;
        }

        private static double MeasureTextWidth(
            string text,
            double capHeight,
            double widthFactor,
            TextRenderStyle style,
            TrueTypeFontData resolvedFont)
        {
            if (string.IsNullOrEmpty(text)) return 0.0;
            var shx = ShxFont.TryResolve(style.FontFilename);
            if (shx != null && shx.SupportsText(text))
                return shx.MeasureLineWidth(text, capHeight, widthFactor);
            return TextMetrics.MeasureLineWidth(text, capHeight, widthFactor, resolvedFont, includeSafetyMargin: false);
        }

        /// <summary>
        /// AutoCAD writes stacked text with the current height. The usual 70 % is stored in the text itself (\H0.7x;\S1/2;).
        /// </summary>
        private const double StackTextRatio = 1.0;

        private static double MeasureRunWidth(MTextRun run)
        {
            if (run.IsFraction)
            {
                double subH = run.CapHeight * StackTextRatio;
                double nw = string.IsNullOrEmpty(run.Numerator)
                    ? 0.0
                    : MeasureTextWidth(run.Numerator, subH, run.WidthFactor, run.Style, run.ResolvedFont);
                double dw = string.IsNullOrEmpty(run.Denominator)
                    ? 0.0
                    : MeasureTextWidth(run.Denominator, subH, run.WidthFactor, run.Style, run.ResolvedFont);
                if (run.FractionKind == '#')
                    return nw + dw + run.CapHeight * 0.35;
                return Math.Max(nw, dw) + run.CapHeight * 0.14;
            }
            if (string.IsNullOrEmpty(run.Text)) return 0.0;
            double w = MeasureTextWidth(run.Text, run.CapHeight, run.WidthFactor, run.Style, run.ResolvedFont);
            return w * ClampTracking(run.Tracking);
        }

        private static MTextRun CloneRunWithText(MTextRun src, string text)
        {
            var r = new MTextRun
            {
                Text = text,
                CapHeight = src.CapHeight,
                WidthFactor = src.WidthFactor,
                Tracking = src.Tracking,
                Color = src.Color,
                Underline = src.Underline,
                Overline = src.Overline,
                Strikethrough = src.Strikethrough,
                Style = src.Style,
                ResolvedFont = src.ResolvedFont
            };
            r.MeasuredWidth = MeasureRunWidth(r);
            return r;
        }

        private static List<VisualLine> LayoutParagraphs(List<MTextParagraph> paragraphs, double wrapWidth, double defaultCapH)
        {
            var lines = new List<VisualLine>();
            bool doWrap = wrapWidth > defaultCapH * 1.1;

            foreach (var para in paragraphs)
            {
                double limit = doWrap ? Math.Max(defaultCapH, wrapWidth * 1.04 - para.RightIndent) : double.MaxValue;
                VisualLine cur = null;
                void NewLine()
                {
                    cur = new VisualLine
                    {
                        Align = para.Align, RightIndent = para.RightIndent,
                        X0 = Math.Max(0.0, para.LeftIndent + (cur == null ? para.FirstIndent : 0.0)),
                        LineMultiple = para.LineMultiple, LinePitch = para.LinePitch
                    };
                    lines.Add(cur);
                }
                void Put(MTextRun run)
                {
                    cur.Runs.Add(run);
                    cur.Width += run.MeasuredWidth;
                    if (run.CapHeight > cur.MaxCapHeight) cur.MaxCapHeight = run.CapHeight;
                }
                bool Fits(double w) => cur.X0 + cur.Width + w <= limit;

                NewLine();
                int first = lines.Count - 1;
                foreach (var run in para.Runs)
                {
                    if (run.IsTab)
                    {
                        double x = cur.X0 + cur.Width, next = NextTab(para, x, defaultCapH);
                        if (next > limit && cur.Runs.Count > 0)
                        {
                            NewLine();
                            continue;
                        }
                        run.MeasuredWidth = next - x;
                        Put(run);
                        continue;
                    }
                    run.MeasuredWidth = MeasureRunWidth(run);
                    if (Fits(run.MeasuredWidth))
                    {
                        Put(run);
                        continue;
                    }
                    if (run.IsFraction)
                    {
                        if (cur.Runs.Count > 0) NewLine();
                        Put(run);
                        continue;
                    }

                    // Lines break at spaces only: a word longer than the box sticks out, as in AutoCAD.
                    var chunk = new StringBuilder();
                    void PutChunk(bool trim)
                    {
                        string text = trim ? chunk.ToString().TrimEnd() : chunk.ToString();
                        chunk.Clear();
                        if (text.Length > 0) Put(CloneRunWithText(run, text));
                    }
                    foreach (string tok in SplitKeepSpaces(run.Text))
                    {
                        bool space = string.IsNullOrWhiteSpace(tok);
                        double candW = MeasureTextWidth(chunk + tok, run.CapHeight, run.WidthFactor, run.Style, run.ResolvedFont) * ClampTracking(run.Tracking);
                        bool empty = chunk.Length == 0 && cur.Runs.All(q => q.IsTab);
                        if (space || empty || Fits(candW))
                        {
                            chunk.Append(tok);
                            continue;
                        }
                        PutChunk(trim: true);
                        NewLine();
                        chunk.Append(tok);
                    }
                    if (chunk.Length > 0) PutChunk(trim: false);
                }

                for (int i = first; i < lines.Count; i++)
                    if (lines[i].MaxCapHeight <= 0) lines[i].MaxCapHeight = para.CapHeight > 0 ? para.CapHeight : defaultCapH;
                lines[lines.Count - 1].ExtraAfter += para.SpaceAfter;
                if (first > 0) lines[first - 1].ExtraAfter += para.SpaceBefore;
            }
            return lines;
        }

        private static double ClampTracking(double t) => Math.Max(0.5, Math.Min(4.0, t));

        private static List<string> SplitKeepSpaces(string text)
        {
            var tokens = new List<string>();
            if (string.IsNullOrEmpty(text)) return tokens;
            int pos = 0;
            while (pos < text.Length)
            {
                int start = pos;
                bool ws = char.IsWhiteSpace(text[pos]);
                while (pos < text.Length && char.IsWhiteSpace(text[pos]) == ws)
                    pos++;
                tokens.Add(text.Substring(start, pos - start));
            }
            return tokens;
        }

        public static void DrawRichMText(
            MText mt,
            TextStyle fallbackTextStyle,
            ICanvas2D canvas,
            Xform2D xf,
            RgbColor baseColor,
            bool monochrome,
            Box2D viewFilter,
            ref int drawn,
            double? explicitBaseWidthFactor = null,
            double maxFitHeight = 0.0,
            RgbColor? layerColor = null)
        {
            if (mt == null || string.IsNullOrWhiteSpace(mt.Value)) return;

            double sx = Math.Sqrt(xf.M11 * xf.M11 + xf.M21 * xf.M21);
            double sy = Math.Sqrt(xf.M12 * xf.M12 + xf.M22 * xf.M22);
            if (sx < 1e-9) sx = xf.ScaleApprox;
            if (sy < 1e-9) sy = xf.ScaleApprox;
            double aspect = sy > 1e-9 ? (sx / sy) : 1.0;

            double baseH = mt.Height > 1e-4
                ? mt.Height
                : ((mt.Style ?? fallbackTextStyle)?.Height > 1e-4 ? (mt.Style ?? fallbackTextStyle).Height : 2.5);
            TextStyle effStyleObj = mt.Style ?? fallbackTextStyle;
            double baseWf = (effStyleObj?.Width > 0.05 && effStyleObj.Width <= 5.0)
                ? effStyleObj.Width
                : TextMetrics.DefaultWidthFactor;
            if (explicitBaseWidthFactor.HasValue && explicitBaseWidthFactor.Value > 0.05 && explicitBaseWidthFactor.Value <= 5.0)
            {
                bool fbExplicit = Math.Abs(explicitBaseWidthFactor.Value - 1.0) > 1e-3;
                bool styleExplicit = effStyleObj != null && effStyleObj.Width > 0.05 && Math.Abs(effStyleObj.Width - 1.0) > 1e-3;
                if (fbExplicit || !styleExplicit)
                    baseWf = explicitBaseWidthFactor.Value;
            }
            double wrapW = mt.RectangleWidth > 1e-4
                ? mt.RectangleWidth
                : (mt.ColumnData != null && mt.ColumnData.Width > 1e-4 ? mt.ColumnData.Width : 0.0);

            bool darkBg = canvas is SkiaCanvas sc && sc.HasDarkBackground;
            var paragraphs = Parse(mt.Value, effStyleObj, baseH, baseWf, baseColor, monochrome, darkBg, layerColor);

            // AutoCAD single-line fidelity: if the drawing had no explicit line breaks and AutoCAD recorded
            // a single-line VerticalHeight (<= 1.65 * baseH), compress WidthFactor modestly instead of
            // wrapping into 2 narrow lines due to slight substitute-font metric differences.
            if (paragraphs.Count == 1 && wrapW > baseH * 1.1 &&
                mt.VerticalHeight >= baseH * 0.55 && mt.VerticalHeight <= baseH * 1.65)
            {
                double singleLineW = 0.0;
                foreach (var run in paragraphs[0].Runs)
                    singleLineW += MeasureRunWidth(run);
                if (singleLineW > wrapW * 1.02)
                {
                    double targetW = (mt.HorizontalWidth >= baseH * 0.8 && mt.HorizontalWidth <= wrapW * 1.06)
                        ? Math.Min(wrapW, mt.HorizontalWidth * 1.02)
                        : wrapW;
                    double scale = targetW / singleLineW;
                    if (scale >= 0.35 && scale < 1.0)
                    {
                        foreach (var run in paragraphs[0].Runs)
                        {
                            run.WidthFactor = Math.Max(0.10, run.WidthFactor * scale);
                            run.MeasuredWidth = MeasureRunWidth(run);
                        }
                    }
                }
            }

            var vLines = LayoutParagraphs(paragraphs, wrapW, baseH);
            if (vLines.Count == 0) return;

            double lsFactor = mt.LineSpacing > 0.25
                ? TextMetrics.DefaultLineSpacing * mt.LineSpacing
                : TextMetrics.DefaultLineSpacing;

            double Pitch(VisualLine l) =>
                (l.LinePitch > 0 ? l.LinePitch : l.MaxCapHeight * lsFactor * l.LineMultiple) + l.ExtraAfter;

            double ComputeTotalH(List<VisualLine> list)
            {
                double h = 0.0;
                for (int i = 0; i < list.Count; i++)
                    h += (i < list.Count - 1) ? Pitch(list[i]) : list[i].MaxCapHeight;
                return h;
            }

            double totalH = ComputeTotalH(vLines);
            if (maxFitHeight > 1e-4 && totalH > maxFitHeight * 1.02)
            {
                // First try modest horizontal WidthFactor compression to avoid extra wrap lines while preserving height
                if (wrapW > baseH * 1.1)
                {
                    double[] wfSteps = { 0.85, 0.70 / 0.85 };
                    foreach (double stepMul in wfSteps)
                    {
                        foreach (var p in paragraphs)
                        {
                            foreach (var r in p.Runs)
                            {
                                r.WidthFactor = Math.Max(0.15, r.WidthFactor * stepMul);
                                r.MeasuredWidth = MeasureRunWidth(r);
                            }
                        }
                        vLines = LayoutParagraphs(paragraphs, wrapW, baseH);
                        totalH = ComputeTotalH(vLines);
                        if (totalH <= maxFitHeight * 1.02) break;
                    }
                }
                // If still taller than the cell, proportionally scale down CapHeight so text never bleeds outside borders
                if (totalH > maxFitHeight * 1.02 && totalH > 1e-6)
                {
                    double hScale = Math.Max(0.45, (maxFitHeight / totalH) * 0.95);
                    double effBaseH = baseH * hScale;
                    foreach (var p in paragraphs)
                    {
                        foreach (var r in p.Runs)
                        {
                            r.CapHeight *= hScale;
                            r.MeasuredWidth = MeasureRunWidth(r);
                        }
                    }
                    vLines = LayoutParagraphs(paragraphs, wrapW, effBaseH);
                    if (vLines.Count == 0) return;
                }
            }

            double maxLineW = 0.0;
            totalH = 0.0;
            var lineTopOffsets = new double[vLines.Count];
            for (int li = 0; li < vLines.Count; li++)
            {
                maxLineW = Math.Max(maxLineW, vLines[li].X0 + vLines[li].Width + vLines[li].RightIndent);
                lineTopOffsets[li] = totalH;
                totalH += (li < vLines.Count - 1) ? Pitch(vLines[li]) : vLines[li].MaxCapHeight;
            }
            double boxW = Math.Max(maxLineW, wrapW > baseH * 1.1 ? wrapW : maxLineW);
            if (boxW < 1e-6 || totalH < 1e-6) return;

            var anchorWorld = xf.Apply(mt.InsertPoint.X, mt.InsertPoint.Y);
            double rot = xf.ApplyAngle(mt.Rotation);
            double cos = Math.Cos(rot), sin = Math.Sin(rot);

            // Local-to-world point helper (local X scaled by sx, local Y scaled by sy)
            XY LocalToWorld(double lx, double ly)
            {
                double wx = lx * sx;
                double wy = ly * sy;
                return new XY(anchorWorld.X + wx * cos - wy * sin, anchorWorld.Y + wx * sin + wy * cos);
            }

            // Compute block vertical offset (yTop in local MText space)
            double yTop;
            switch (mt.AttachmentPoint)
            {
                case AttachmentPointType.TopLeft:
                case AttachmentPointType.TopCenter:
                case AttachmentPointType.TopRight:
                    yTop = 0.0;
                    break;
                case AttachmentPointType.MiddleLeft:
                case AttachmentPointType.MiddleCenter:
                case AttachmentPointType.MiddleRight:
                    yTop = totalH * 0.5;
                    break;
                default:
                    yTop = totalH;
                    break;
            }

            // Compute block horizontal anchor reference
            double blockLeftX;
            switch (mt.AttachmentPoint)
            {
                case AttachmentPointType.TopCenter:
                case AttachmentPointType.MiddleCenter:
                case AttachmentPointType.BottomCenter:
                    blockLeftX = -boxW * 0.5;
                    break;
                case AttachmentPointType.TopRight:
                case AttachmentPointType.MiddleRight:
                case AttachmentPointType.BottomRight:
                    blockLeftX = -boxW;
                    break;
                default:
                    blockLeftX = 0.0;
                    break;
            }

            // Frustum culling check
            if (viewFilter.IsValid)
            {
                var bb = Box2D.Empty;
                bb.Include(LocalToWorld(blockLeftX, yTop));
                bb.Include(LocalToWorld(blockLeftX + boxW, yTop));
                bb.Include(LocalToWorld(blockLeftX + boxW, yTop - totalH));
                bb.Include(LocalToWorld(blockLeftX, yTop - totalH));
                if (bb.IsValid && !bb.Intersects(viewFilter, Math.Max(baseH * sy, 2.0)))
                    return;
            }

            // Background mask (white or custom BackgroundColor, scaled by BackgroundScale)
            if (mt.BackgroundFillFlags != BackgroundFillFlags.None)
            {
                double padScale = mt.BackgroundScale >= 1.0 && mt.BackgroundScale <= 5.0
                    ? (mt.BackgroundScale - 1.0) * 0.5
                    : 0.25;
                double pad = Math.Max(0.2 * baseH, baseH * padScale);
                RgbColor maskCol = darkBg ? new RgbColor(24, 27, 33) : RgbColor.White;
                if (!monochrome && mt.BackgroundFillFlags.HasFlag(BackgroundFillFlags.UseBackgroundFillColor) &&
                    !mt.BackgroundFillFlags.HasFlag(BackgroundFillFlags.UseDrawingWindowColor))
                {
                    var bc = mt.BackgroundColor;
                    if (bc.IsTrueColor) maskCol = new RgbColor(bc.R, bc.G, bc.B);
                    else if (bc.Index >= 1 && bc.Index <= 255)
                    {
                        var rgb = ACadSharp.Color.GetIndexRGB((byte)bc.Index);
                        maskCol = new RgbColor(rgb[0], rgb[1], rgb[2]);
                    }
                }
                var maskQuad = new List<XY>
                {
                    LocalToWorld(blockLeftX - pad, yTop + pad),
                    LocalToWorld(blockLeftX + boxW + pad, yTop + pad),
                    LocalToWorld(blockLeftX + boxW + pad, yTop - totalH - pad),
                    LocalToWorld(blockLeftX - pad, yTop - totalH - pad)
                };
                canvas.FillPolygon(maskQuad, null, maskCol);
            }

            // Draw each line and each styled run
            for (int li = 0; li < vLines.Count; li++)
            {
                var vl = vLines[li];
                if (vl.Runs.Count == 0) continue;

                // Determine horizontal alignment for this line
                double lineStartX;
                ParagraphAlign effAlign = vl.Align;
                if (effAlign == ParagraphAlign.Inherit)
                {
                    if (mt.AttachmentPoint == AttachmentPointType.TopCenter ||
                        mt.AttachmentPoint == AttachmentPointType.MiddleCenter ||
                        mt.AttachmentPoint == AttachmentPointType.BottomCenter)
                        effAlign = ParagraphAlign.Center;
                    else if (mt.AttachmentPoint == AttachmentPointType.TopRight ||
                             mt.AttachmentPoint == AttachmentPointType.MiddleRight ||
                             mt.AttachmentPoint == AttachmentPointType.BottomRight)
                        effAlign = ParagraphAlign.Right;
                    else
                        effAlign = ParagraphAlign.Left;
                }

                if (effAlign == ParagraphAlign.Center)
                    lineStartX = blockLeftX + vl.X0 + (boxW - vl.X0 - vl.RightIndent - vl.Width) * 0.5;
                else if (effAlign == ParagraphAlign.Right)
                    lineStartX = blockLeftX + (boxW - vl.RightIndent - vl.Width);
                else
                    lineStartX = blockLeftX + vl.X0;

                double lineBaseY = yTop - lineTopOffsets[li] - vl.MaxCapHeight;
                double curX = lineStartX;

                foreach (var run in vl.Runs)
                {
                    double runWorldH = run.CapHeight * sy;
                    double runWorldWf = run.WidthFactor * aspect;
                    double decoLw = Math.Max(0.10, Math.Min(0.45, runWorldH * 0.06 / Math.Max(1e-6, canvas.UnitsPerMm)));

                    if (run.IsFraction)
                    {
                        double subH = run.CapHeight * StackTextRatio;
                        double subWorldH = subH * sy;
                        // \A0 stands on the base line, \A1 is centred on the height of the line, \A2 hangs from its top.
                        double stackGap = subH * (run.FractionKind == '/' ? 0.25 : 0.12);
                        double stackMid = run.FractionAlign == 0 ? subH + stackGap
                            : run.FractionAlign == 2 ? vl.MaxCapHeight - subH - stackGap
                            : vl.MaxCapHeight * 0.5;
                        double nw = string.IsNullOrEmpty(run.Numerator)
                            ? 0.0
                            : TextMetrics.MeasureLineWidth(run.Numerator, subH, run.WidthFactor, run.ResolvedFont, includeSafetyMargin: false);
                        double dw = string.IsNullOrEmpty(run.Denominator)
                            ? 0.0
                            : TextMetrics.MeasureLineWidth(run.Denominator, subH, run.WidthFactor, run.ResolvedFont, includeSafetyMargin: false);

                        if (run.FractionKind == '#')
                        {
                            // Diagonal slash fraction: numerator upper-left, slash center, denominator lower-right
                            if (!string.IsNullOrEmpty(run.Numerator))
                                canvas.DrawText(run.Numerator, LocalToWorld(curX, lineBaseY + stackMid), subWorldH, rot, run.Color, AttachmentPointType.BottomLeft, runWorldWf, false, run.Style);
                            double slashX0 = curX + nw + run.CapHeight * 0.04;
                            double slashX1 = slashX0 + run.CapHeight * 0.24;
                            canvas.DrawPolyline(
                                new[] { LocalToWorld(slashX0, lineBaseY), LocalToWorld(slashX1, lineBaseY + stackMid + subH) },
                                false, run.Color, decoLw);
                            if (!string.IsNullOrEmpty(run.Denominator))
                                canvas.DrawText(run.Denominator, LocalToWorld(slashX1 + run.CapHeight * 0.04, lineBaseY), subWorldH, rot, run.Color, AttachmentPointType.BottomLeft, runWorldWf, false, run.Style);
                        }
                        else
                        {
                            // Stacked tolerance ('^', no bar) or horizontal fraction ('/', with bar)
                            double midX = curX + run.MeasuredWidth * 0.5;
                            if (!string.IsNullOrEmpty(run.Numerator))
                                canvas.DrawText(run.Numerator, LocalToWorld(midX, lineBaseY + stackMid + stackGap), subWorldH, rot, run.Color, AttachmentPointType.BottomCenter, runWorldWf, false, run.Style);
                            if (run.FractionKind == '/')
                            {
                                double barHalf = Math.Max(nw, dw) * 0.52;
                                canvas.DrawPolyline(
                                    new[] { LocalToWorld(midX - barHalf, lineBaseY + stackMid), LocalToWorld(midX + barHalf, lineBaseY + stackMid) },
                                    false, run.Color, decoLw);
                            }
                            if (!string.IsNullOrEmpty(run.Denominator))
                                canvas.DrawText(run.Denominator, LocalToWorld(midX, lineBaseY + stackMid - stackGap - subH), subWorldH, rot, run.Color, AttachmentPointType.BottomCenter, runWorldWf, false, run.Style);
                        }
                    }
                    else if (!run.IsTab && !string.IsNullOrWhiteSpace(run.Text))
                    {
                        canvas.DrawText(
                            run.Text,
                            LocalToWorld(curX, lineBaseY),
                            runWorldH,
                            rot,
                            run.Color,
                            AttachmentPointType.BottomLeft,
                            runWorldWf,
                            false,
                            run.Style);
                    }

                    if (run.Underline && run.MeasuredWidth > 1e-4)
                    {
                        double uy = lineBaseY - run.CapHeight * 0.14;
                        canvas.DrawPolyline(new[] { LocalToWorld(curX, uy), LocalToWorld(curX + run.MeasuredWidth, uy) }, false, run.Color, decoLw);
                    }
                    if (run.Overline && run.MeasuredWidth > 1e-4)
                    {
                        double oy = lineBaseY + run.CapHeight * 1.16;
                        canvas.DrawPolyline(new[] { LocalToWorld(curX, oy), LocalToWorld(curX + run.MeasuredWidth, oy) }, false, run.Color, decoLw);
                    }
                    if (run.Strikethrough && run.MeasuredWidth > 1e-4)
                    {
                        double ky = lineBaseY + run.CapHeight * 0.46;
                        canvas.DrawPolyline(new[] { LocalToWorld(curX, ky), LocalToWorld(curX + run.MeasuredWidth, ky) }, false, run.Color, decoLw);
                    }

                    curX += run.MeasuredWidth;
                }
            }
            drawn++;
        }
    }
}
