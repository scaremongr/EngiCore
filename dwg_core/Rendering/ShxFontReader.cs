using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using ACadSharp.Entities;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// W1-09..W1-11: Native AutoCAD compiled shape/font (.shx) binary parser and vector stroke renderer.
    /// Supports AutoCAD-86 shapes 1.0/1.1, unifont 1.0, and bigfont 1.0 with full vector opcode
    /// interpretation (pen down/up, scale div/mul, stack push/pop, subshapes, XY/poly-XY,
    /// octant/fractional/bulge arcs, 16-direction vectors, and CP1251 fallback for legacy Cyrillic SHX).
    /// </summary>
    internal sealed class ShxFont
    {
        public string SourcePath { get; private set; }
        public string FormatKind { get; private set; } // shapes | unifont | bigfont
        public double Above { get; private set; } = 6.0;
        public double Below { get; private set; } = 2.0;
        public bool IsUnicode { get; private set; }
        public bool HasFontHeader { get; private set; }

        private readonly Dictionary<int, byte[]> _rawGlyphs = new Dictionary<int, byte[]>();
        private readonly Dictionary<string, int> _shapeCodeByName = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
        private readonly ConcurrentDictionary<int, ShxGlyph> _compiledCache = new ConcurrentDictionary<int, ShxGlyph>();

        private static readonly ConcurrentDictionary<string, ShxFont> FileCache =
            new ConcurrentDictionary<string, ShxFont>(StringComparer.OrdinalIgnoreCase);

        // Standard AutoCAD 16 compass vector directions (unit dx, dy for length = 1)
        private static readonly double[] DirX =
        {
             1.0,  1.0,  1.0,  0.5,  0.0, -0.5, -1.0, -1.0,
            -1.0, -1.0, -1.0, -0.5,  0.0,  0.5,  1.0,  1.0
        };
        private static readonly double[] DirY =
        {
             0.0,  0.5,  1.0,  1.0,  1.0,  1.0,  1.0,  0.5,
             0.0, -0.5, -1.0, -1.0, -1.0, -1.0, -1.0, -0.5
        };

        internal sealed class ShxGlyph
        {
            public readonly List<List<XY>> Polylines = new List<List<XY>>();
            public double AdvanceX;
            public double MinX;
            public double MaxX;
        }

        private static string NormalizeShxFilename(string fontFilename)
        {
            if (string.IsNullOrWhiteSpace(fontFilename)) return null;
            string req = fontFilename.Trim();
            string ext = Path.GetExtension(req);
            if (string.Equals(ext, ".ttf", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(ext, ".ttc", StringComparison.OrdinalIgnoreCase) ||
                string.Equals(ext, ".otf", StringComparison.OrdinalIgnoreCase))
                return null;
            if (!req.EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                req += ".shx";
            return req;
        }

        public static ShxFont TryResolve(string shxFilename)
        {
            string req = NormalizeShxFilename(shxFilename);
            if (string.IsNullOrEmpty(req)) return null;

            string resolvedPath = LocateShxFile(req);
            if (string.IsNullOrEmpty(resolvedPath)) return null;

            return FileCache.GetOrAdd(resolvedPath, p =>
            {
                try { return LoadFromFile(p); }
                catch { return null; }
            });
        }

        private static string LocateShxFile(string shxName)
        {
            var cache = TrueTypeFontData.ActiveSearchCache;
            if (cache == null) return FindShxFile(shxName);
            if (!cache.ShxPaths.TryGetValue(shxName, out string path))
                cache.ShxPaths[shxName] = path = FindShxFile(shxName);
            return path;
        }

        private static string FindShxFile(string shxName)
        {
            if (Path.IsPathRooted(shxName) && File.Exists(shxName))
                return Path.GetFullPath(shxName);

            string baseName = Path.GetFileName(shxName);
            var dirs = new List<string>();
            var extraDirs = TrueTypeFontData.GetActiveExtraFontDirs();
            if (extraDirs != null) dirs.AddRange(extraDirs);

            string envDirs = Environment.GetEnvironmentVariable("AICORE_SHX_DIRS");
            if (!string.IsNullOrWhiteSpace(envDirs))
            {
                // ':' separates folders only where it is not part of a drive name (C:\Fonts).
                char[] separators = Path.PathSeparator == ';' ? new[] { ';' } : new[] { ';', ':' };
                foreach (var part in envDirs.Split(separators, StringSplitOptions.RemoveEmptyEntries))
                {
                    string d = part.Trim();
                    if (!string.IsNullOrEmpty(d) && Directory.Exists(d)) dirs.Add(d);
                }
            }

            try
            {
                string pf = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles);
                if (!string.IsNullOrEmpty(pf))
                {
                    string adsk = Path.Combine(pf, "Autodesk");
                    if (Directory.Exists(adsk))
                    {
                        foreach (var sub in Directory.EnumerateDirectories(adsk, "AutoCAD*"))
                        {
                            string fd = Path.Combine(sub, "Fonts");
                            if (Directory.Exists(fd)) dirs.Add(fd);
                        }
                    }
                }
            }
            catch { }

            foreach (var dir in dirs)
            {
                try
                {
                    string direct = Path.Combine(dir, baseName);
                    if (File.Exists(direct)) return Path.GetFullPath(direct);
                    // Case-insensitive lookup on Linux/macOS
                    if (Directory.Exists(dir))
                    {
                        foreach (var f in Directory.EnumerateFiles(dir, "*.shx"))
                        {
                            if (string.Equals(Path.GetFileName(f), baseName, StringComparison.OrdinalIgnoreCase))
                                return Path.GetFullPath(f);
                        }
                    }
                }
                catch { }
            }
            return null;
        }

        public static ShxFont LoadFromFile(string path)
        {
            if (string.IsNullOrWhiteSpace(path) || !File.Exists(path)) return null;
            return Parse(File.ReadAllBytes(path), Path.GetFullPath(path));
        }

        public static ShxFont Parse(byte[] data, string sourcePath = "")
        {
            if (data == null || data.Length < 24) return null;

            // Find header terminator 0x1A
            int eofIdx = -1;
            int maxScan = Math.Min(data.Length, 128);
            for (int i = 0; i < maxScan; i++)
            {
                if (data[i] == 0x1A) { eofIdx = i; break; }
            }
            if (eofIdx < 10) return null;

            string header = Encoding.ASCII.GetString(data, 0, eofIdx).Trim();
            int pos = eofIdx + 1;

            var font = new ShxFont { SourcePath = sourcePath };
            if (header.IndexOf("unifont", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                font.FormatKind = "unifont";
                font.IsUnicode = true;
                if (!ParseUnifont(data, pos, font)) return null;
            }
            else if (header.IndexOf("bigfont", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                font.FormatKind = "bigfont";
                font.IsUnicode = false;
                if (!ParseBigfont(data, pos, font)) return null;
            }
            else if (header.IndexOf("shapes", StringComparison.OrdinalIgnoreCase) >= 0)
            {
                font.FormatKind = "shapes";
                font.IsUnicode = false;
                if (!ParseShapes(data, pos, font)) return null;
            }
            else
            {
                return null;
            }

            if (font.Above <= 0.5) font.Above = 6.0;
            return font._rawGlyphs.Count > 0 ? font : null;
        }

        private static ushort ReadU16(byte[] b, int o) => (ushort)(b[o] | (b[o + 1] << 8));
        private static int ReadI32(byte[] b, int o) => b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24);
        private static uint ReadU32(byte[] b, int o) => unchecked((uint)ReadI32(b, o));

        private static byte[] StripLeadingName(byte[] payload, out string shapeName)
        {
            shapeName = null;
            if (payload == null || payload.Length == 0) return Array.Empty<byte>();
            int z = Array.IndexOf(payload, (byte)0);
            if (z < 0 || z + 1 >= payload.Length) return payload;
            if (z > 0)
            {
                try { shapeName = Encoding.ASCII.GetString(payload, 0, z).Trim(); }
                catch { shapeName = null; }
            }
            var res = new byte[payload.Length - (z + 1)];
            Buffer.BlockCopy(payload, z + 1, res, 0, res.Length);
            return res;
        }

        private static bool ParseUnifont(byte[] b, int pos, ShxFont font)
        {
            if (pos + 6 > b.Length) return false;
            int totalShapes = ReadI32(b, pos); pos += 4;
            int headerLen = ReadU16(b, pos); pos += 2;
            if (totalShapes <= 0 || totalShapes > 65536 || headerLen <= 0 || pos + headerLen > b.Length)
                return false;

            // Header payload: null-terminated description string + above(1) + below(1) + modes(1) + encoding(1) + type(1)
            font.HasFontHeader = true;
            int z = Array.IndexOf(b, (byte)0, pos, headerLen);
            if (z >= pos && z + 2 < pos + headerLen)
            {
                font.Above = Math.Max(1, (int)b[z + 1]);
                font.Below = b[z + 2];
            }
            pos += headerLen;

            for (int i = 0; i < totalShapes && pos + 4 <= b.Length; i++)
            {
                ushort code = ReadU16(b, pos); pos += 2;
                ushort len = ReadU16(b, pos); pos += 2;
                if (len == 0 || pos + len > b.Length) break;
                var raw = new byte[len];
                Buffer.BlockCopy(b, pos, raw, 0, len);
                pos += len;
                font._rawGlyphs[code] = StripLeadingName(raw, out string sName);
                if (!string.IsNullOrEmpty(sName) && !font._shapeCodeByName.ContainsKey(sName))
                    font._shapeCodeByName[sName] = code;
            }
            return true;
        }

        private static bool ParseShapes(byte[] b, int pos, ShxFont font)
        {
            if (pos + 6 > b.Length) return false;
            pos += 4; // firstCode, lastCode
            int itemCount = ReadU16(b, pos); pos += 2;
            if (itemCount <= 0 || itemCount > 16384 || pos + itemCount * 4 > b.Length)
                return false;

            var entries = new List<(ushort code, ushort len)>(itemCount);
            for (int i = 0; i < itemCount; i++)
            {
                ushort code = ReadU16(b, pos); pos += 2;
                ushort len = ReadU16(b, pos); pos += 2;
                entries.Add((code, len));
            }

            foreach (var (code, len) in entries)
            {
                if (len == 0 || pos + len > b.Length) break;
                var raw = new byte[len];
                Buffer.BlockCopy(b, pos, raw, 0, len);
                pos += len;
                if (code == 0)
                {
                    font.HasFontHeader = true;
                    int z = Array.IndexOf(raw, (byte)0);
                    if (z >= 0 && z + 2 < raw.Length)
                    {
                        font.Above = Math.Max(1, (int)raw[z + 1]);
                        font.Below = raw[z + 2];
                    }
                }
                else
                {
                    font._rawGlyphs[code] = StripLeadingName(raw, out string sName);
                    if (!string.IsNullOrEmpty(sName) && !font._shapeCodeByName.ContainsKey(sName))
                        font._shapeCodeByName[sName] = code;
                }
            }
            return true;
        }

        private static bool ParseBigfont(byte[] b, int pos, ShxFont font)
        {
            if (pos + 4 > b.Length) return false;
            int itemCount = ReadU16(b, pos); pos += 2;
            int rangeCount = ReadU16(b, pos); pos += 2;
            pos += rangeCount * 4; // lead-byte ranges
            if (itemCount <= 0 || itemCount > 65536 || pos + itemCount * 8 > b.Length)
                return false;

            for (int i = 0; i < itemCount; i++)
            {
                ushort code = ReadU16(b, pos); pos += 2;
                ushort len = ReadU16(b, pos); pos += 2;
                uint off = ReadU32(b, pos); pos += 4;
                if (len == 0 || off + len > (uint)b.Length) continue;
                var raw = new byte[len];
                Buffer.BlockCopy(b, (int)off, raw, 0, len);
                if (code == 0)
                {
                    font.HasFontHeader = true;
                    int z = Array.IndexOf(raw, (byte)0);
                    if (z >= 0 && z + 2 < raw.Length)
                    {
                        font.Above = Math.Max(1, (int)raw[z + 1]);
                        font.Below = raw[z + 2];
                    }
                }
                else
                {
                    font._rawGlyphs[code] = StripLeadingName(raw, out string sName);
                    if (!string.IsNullOrEmpty(sName) && !font._shapeCodeByName.ContainsKey(sName))
                        font._shapeCodeByName[sName] = code;
                }
            }
            return true;
        }

        public bool TryResolveCode(char ch, out int code)
        {
            int u = ch;
            if (_rawGlyphs.ContainsKey(u))
            {
                code = u;
                return true;
            }
            // Cross-fallback diameter symbols Ø (U+00D8) <-> ∅ (U+2205)
            if (u == 0x00D8 && _rawGlyphs.ContainsKey(0x2205))
            {
                code = 0x2205;
                return true;
            }
            if (u == 0x2205 && _rawGlyphs.ContainsKey(0x00D8))
            {
                code = 0x00D8;
                return true;
            }
            // Legacy 8-bit AutoCAD SHX (Shapes 1.0/1.1) special slots & CP1251 Cyrillic
            if (!IsUnicode && u >= 0x80)
            {
                if (ch == '°')
                {
                    if (_rawGlyphs.ContainsKey(127)) { code = 127; return true; }
                    if (_rawGlyphs.ContainsKey(176)) { code = 176; return true; }
                }
                else if (ch == '±')
                {
                    if (_rawGlyphs.ContainsKey(128)) { code = 128; return true; }
                    if (_rawGlyphs.ContainsKey(177)) { code = 177; return true; }
                }
                else if (ch == 'Ø' || ch == '∅')
                {
                    if (_rawGlyphs.ContainsKey(129)) { code = 129; return true; }
                    if (_rawGlyphs.ContainsKey(216)) { code = 216; return true; }
                }
                try
                {
                    var bytes = Encoding.GetEncoding(1251).GetBytes(new[] { ch });
                    // Guard: Encoding.GetEncoding(1251) maps unmappable characters to '?' (0x3F)
                    if (bytes.Length == 1 && (bytes[0] != 0x3F || ch == '?') && _rawGlyphs.ContainsKey(bytes[0]))
                    {
                        code = bytes[0];
                        return true;
                    }
                }
                catch { }
            }
            code = 0;
            return false;
        }

        public bool SupportsText(string text)
        {
            if (string.IsNullOrEmpty(text)) return true;
            int checkedChars = 0;
            int foundChars = 0;
            foreach (char ch in text)
            {
                if (char.IsWhiteSpace(ch)) continue;
                checkedChars++;
                if (TryResolveCode(ch, out _)) foundChars++;
            }
            return checkedChars == 0 || (foundChars * 100 >= checkedChars * 75);
        }

        public ShxGlyph GetGlyph(int code)
        {
            return _compiledCache.GetOrAdd(code, c => CompileGlyph(c));
        }

        private ShxGlyph CompileGlyph(int code)
        {
            var g = new ShxGlyph();
            if (!_rawGlyphs.TryGetValue(code, out var ops) || ops == null || ops.Length == 0)
            {
                g.AdvanceX = 0.6;
                return g;
            }

            double x = 0.0, y = 0.0;
            double scale = 1.0 / Above; // normalize so cap height == 1.0
            bool penDown = true;
            var posStack = new Stack<XY>();
            List<XY> curPoly = null;

            void EndPoly()
            {
                if (curPoly != null && curPoly.Count >= 2)
                    g.Polylines.Add(curPoly);
                curPoly = null;
            }

            void MoveTo(double nx, double ny)
            {
                if (penDown)
                {
                    if (curPoly == null)
                    {
                        curPoly = new List<XY> { new XY(x, y), new XY(nx, ny) };
                    }
                    else
                    {
                        curPoly.Add(new XY(nx, ny));
                    }
                }
                else
                {
                    EndPoly();
                }
                x = nx;
                y = ny;
            }

            void Exec(byte[] codeBytes, int depth)
            {
                if (codeBytes == null || depth > 8) return;
                int ip = 0;
                bool skipNext = false;

                while (ip < codeBytes.Length)
                {
                    byte op = codeBytes[ip++];
                    if (op == 0) break;

                    if (skipNext)
                    {
                        skipNext = false;
                        // Consume operands of skipped opcode
                        if (op == 3 || op == 4) { ip += 1; }
                        else if (op == 7) { ip += IsUnicode ? 2 : 1; }
                        else if (op == 8) { ip += 2; }
                        else if (op == 9)
                        {
                            while (ip + 1 < codeBytes.Length && !(codeBytes[ip] == 0 && codeBytes[ip + 1] == 0)) ip += 2;
                            ip += 2;
                        }
                        else if (op == 10) { ip += 2; }
                        else if (op == 11) { ip += 5; }
                        else if (op == 12) { ip += 3; }
                        else if (op == 13)
                        {
                            while (ip + 1 < codeBytes.Length && !(codeBytes[ip] == 0 && codeBytes[ip + 1] == 0)) ip += 3;
                            ip += 2;
                        }
                        continue;
                    }

                    switch (op)
                    {
                        case 1: // Pen down
                            penDown = true;
                            break;
                        case 2: // Pen up
                            penDown = false;
                            EndPoly();
                            break;
                        case 3: // Divide vector lengths
                            if (ip < codeBytes.Length && codeBytes[ip] > 0) scale /= codeBytes[ip];
                            ip++;
                            break;
                        case 4: // Multiply vector lengths
                            if (ip < codeBytes.Length && codeBytes[ip] > 0) scale *= codeBytes[ip];
                            ip++;
                            break;
                        case 5: // Push position
                            if (posStack.Count < 16) posStack.Push(new XY(x, y));
                            break;
                        case 6: // Pop position
                            if (posStack.Count > 0)
                            {
                                EndPoly();
                                var p = posStack.Pop();
                                x = p.X;
                                y = p.Y;
                            }
                            break;
                        case 7: // Subshape call
                            {
                                int subCode;
                                if (IsUnicode)
                                {
                                    if (ip + 1 >= codeBytes.Length) { ip = codeBytes.Length; break; }
                                    subCode = ReadU16(codeBytes, ip);
                                    ip += 2;
                                }
                                else
                                {
                                    if (ip >= codeBytes.Length) break;
                                    subCode = codeBytes[ip++];
                                }
                                if (_rawGlyphs.TryGetValue(subCode, out var subOps))
                                    Exec(subOps, depth + 1);
                            }
                            break;
                        case 8: // Single XY delta
                            if (ip + 1 < codeBytes.Length)
                            {
                                double dx = (sbyte)codeBytes[ip++] * scale;
                                double dy = (sbyte)codeBytes[ip++] * scale;
                                MoveTo(x + dx, y + dy);
                            }
                            break;
                        case 9: // Poly-XY deltas until (0, 0)
                            while (ip + 1 < codeBytes.Length)
                            {
                                sbyte sdx = (sbyte)codeBytes[ip++];
                                sbyte sdy = (sbyte)codeBytes[ip++];
                                if (sdx == 0 && sdy == 0) break;
                                MoveTo(x + sdx * scale, y + sdy * scale);
                            }
                            break;
                        case 10: // Octant arc
                            if (ip + 1 < codeBytes.Length)
                            {
                                double r = codeBytes[ip++] * scale;
                                sbyte spec = (sbyte)codeBytes[ip++];
                                DrawOctantArc(r, spec, 0, 0, MoveTo, ref x, ref y);
                            }
                            break;
                        case 11: // Fractional arc
                            if (ip + 4 < codeBytes.Length)
                            {
                                byte startOff = codeBytes[ip++];
                                byte endOff = codeBytes[ip++];
                                int highR = codeBytes[ip++];
                                int lowR = codeBytes[ip++];
                                sbyte spec = (sbyte)codeBytes[ip++];
                                double r = (highR * 256 + lowR) * scale;
                                DrawOctantArc(r, spec, startOff, endOff, MoveTo, ref x, ref y);
                            }
                            break;
                        case 12: // Bulge arc
                            if (ip + 2 < codeBytes.Length)
                            {
                                double dx = (sbyte)codeBytes[ip++] * scale;
                                double dy = (sbyte)codeBytes[ip++] * scale;
                                double bulge = (sbyte)codeBytes[ip++] / 127.0;
                                DrawBulgeArc(dx, dy, bulge, MoveTo, ref x, ref y);
                            }
                            break;
                        case 13: // Poly-bulge arcs until (0, 0)
                            while (ip + 1 < codeBytes.Length)
                            {
                                sbyte sdx = (sbyte)codeBytes[ip++];
                                sbyte sdy = (sbyte)codeBytes[ip++];
                                if (sdx == 0 && sdy == 0) break;
                                double bulge = ip < codeBytes.Length ? (sbyte)codeBytes[ip++] / 127.0 : 0.0;
                                DrawBulgeArc(sdx * scale, sdy * scale, bulge, MoveTo, ref x, ref y);
                            }
                            break;
                        case 14: // Vertical-only flag (skip next opcode for horizontal text)
                            skipNext = true;
                            break;
                        case 15:
                            break;
                        default:
                            {
                                int len = op >> 4;
                                int dir = op & 0x0F;
                                MoveTo(x + DirX[dir] * len * scale, y + DirY[dir] * len * scale);
                            }
                            break;
                    }
                }
            }

            Exec(ops, 0);
            EndPoly();

            double minX = double.MaxValue, maxX = double.MinValue;
            foreach (var pl in g.Polylines)
            {
                foreach (var pt in pl)
                {
                    if (pt.X < minX) minX = pt.X;
                    if (pt.X > maxX) maxX = pt.X;
                }
            }
            g.MinX = minX < double.MaxValue ? minX : 0.0;
            g.MaxX = maxX > double.MinValue ? maxX : 0.0;
            g.AdvanceX = x > 0.05 ? x : (g.MaxX > 0.05 ? g.MaxX + 0.18 : 0.6);
            return g;
        }

        private static void DrawOctantArc(
            double radius, sbyte spec, byte startOffset, byte endOffset,
            Action<double, double> moveTo, ref double curX, ref double curY)
        {
            if (radius <= 1e-9) return;
            bool ccw = spec >= 0;
            int absSpec = Math.Abs((int)spec);
            int startOct = (absSpec >> 4) & 0x07;
            int spanOct = absSpec & 0x07;
            if (spanOct == 0) spanOct = 8;

            const double OctRad = Math.PI * 0.25;
            double startFrac = startOffset / 256.0;
            double endFrac = endOffset / 256.0;
            double aStart = startOct * OctRad + (ccw ? 1.0 : -1.0) * startFrac * OctRad;
            double sweep;
            if (endOffset > 0)
            {
                double baseSpanOct = (spanOct == 8) ? 7.0 : (spanOct - 1.0);
                sweep = (baseSpanOct + endFrac - startFrac) * OctRad;
                while (sweep <= 1e-4) sweep += 2.0 * Math.PI;
            }
            else
            {
                sweep = spanOct * OctRad - startFrac * OctRad;
                if (sweep <= 1e-4) sweep = 2.0 * Math.PI;
            }

            double cx = curX - radius * Math.Cos(aStart);
            double cy = curY - radius * Math.Sin(aStart);

            int segs = CurveFlattening.ArcSteps(radius, sweep, GlyphTolerance);
            for (int i = 1; i <= segs; i++)
            {
                double a = ccw ? (aStart + sweep * i / segs) : (aStart - sweep * i / segs);
                moveTo(cx + radius * Math.Cos(a), cy + radius * Math.Sin(a));
            }
        }

        // Glyphs are kept for a cap height of 1 and shared by texts of any size: 0.01 mm for a text of 3.5 mm.
        private const double GlyphTolerance = 0.003;

        private static void DrawBulgeArc(
            double dx, double dy, double bulge,
            Action<double, double> moveTo, ref double curX, ref double curY)
        {
            var a = new XY(curX, curY);
            var b = new XY(curX + dx, curY + dy);
            if (Math.Abs(bulge) < 1e-5)
            {
                moveTo(b.X, b.Y);
                return;
            }
            var pts = CurveFlattening.Bulge(a, b, bulge, GlyphTolerance);
            for (int i = 1; i < pts.Count; i++)
                moveTo(pts[i].X, pts[i].Y);
        }

        public double MeasureLineWidth(string line, double capHeight, double widthFactor)
        {
            if (string.IsNullOrEmpty(line) || capHeight <= 1e-9) return 0.0;
            double wf = Math.Max(0.10, Math.Min(5.0, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor));
            double sum = 0.0;
            foreach (char ch in line)
            {
                if (ch == ' ')
                {
                    sum += TryResolveCode(' ', out int spCode) ? GetGlyph(spCode).AdvanceX : 0.55;
                }
                else if (TryResolveCode(ch, out int c))
                {
                    sum += GetGlyph(c).AdvanceX;
                }
                else
                {
                    sum += 0.65;
                }
            }
            return sum * capHeight * wf;
        }

        /// <summary>
        /// Attempts to render text using a native .shx vector font on any ICanvas2D (PDF, SVG, Skia).
        /// Returns true if rendered natively via SHX; returns false to fall back to TrueType rendering.
        /// </summary>
        public static bool TryDrawText(
            ICanvas2D canvas,
            string text,
            XY worldAnchor,
            double worldCapHeight,
            double rotationRad,
            RgbColor color,
            AttachmentPointType attachment,
            double widthFactor,
            bool backgroundMask,
            TextRenderStyle? textStyle)
        {
            if (canvas == null || string.IsNullOrWhiteSpace(text) || !textStyle.HasValue)
                return false;
            string fn = NormalizeShxFilename(textStyle.Value.FontFilename);
            if (string.IsNullOrEmpty(fn))
                return false;

            var shx = TryResolve(fn);
            if (shx == null || !shx.SupportsText(text))
                return false;

            double wf = Math.Max(0.10, Math.Min(5.0, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor));
            double trk = textStyle.Value.Tracking > 0.05
                ? Math.Max(0.5, Math.Min(2.5, textStyle.Value.Tracking))
                : 1.0;
            double lsFactor = textStyle.Value.LineSpacingFactor > 0.25
                ? textStyle.Value.LineSpacingFactor
                : TextMetrics.DefaultLineSpacing;

            double shear = 0.0;
            if (Math.Abs(textStyle.Value.ObliqueAngleRad) > 1e-4)
            {
                double clampedOb = Math.Max(-1.05, Math.Min(1.05, textStyle.Value.ObliqueAngleRad));
                shear = Math.Max(-0.85, Math.Min(0.85, Math.Tan(clampedOb)));
            }
            else if (textStyle.Value.Italic)
            {
                shear = 0.2126;
            }

            var lines = text.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');
            double lineStep = worldCapHeight * lsFactor;
            double totalH = worldCapHeight + Math.Max(0, lines.Length - 1) * lineStep;

            double cos = Math.Cos(rotationRad);
            double sin = Math.Sin(rotationRad);
            double strokeMm = Math.Max(0.12, Math.Min(0.80, (worldCapHeight / Math.Max(1e-6, canvas.UnitsPerMm)) * (textStyle.Value.Bold ? 0.14 : 0.085)));

            XY LocalToWorld(double lx, double ly)
            {
                return new XY(worldAnchor.X + lx * cos - ly * sin, worldAnchor.Y + lx * sin + ly * cos);
            }

            for (int li = 0; li < lines.Length; li++)
            {
                string line = lines[li];
                if (string.IsNullOrWhiteSpace(line)) continue;
                double lineW = shx.MeasureLineWidth(line, worldCapHeight, wf) * trk;

                double baseX = 0.0;
                if (attachment == AttachmentPointType.TopCenter ||
                    attachment == AttachmentPointType.MiddleCenter ||
                    attachment == AttachmentPointType.BottomCenter)
                    baseX = -lineW * 0.5;
                else if (attachment == AttachmentPointType.TopRight ||
                         attachment == AttachmentPointType.MiddleRight ||
                         attachment == AttachmentPointType.BottomRight)
                    baseX = -lineW;

                double baseY;
                if (attachment == AttachmentPointType.TopLeft ||
                    attachment == AttachmentPointType.TopCenter ||
                    attachment == AttachmentPointType.TopRight)
                    baseY = -worldCapHeight - li * lineStep;
                else if (attachment == AttachmentPointType.MiddleLeft ||
                         attachment == AttachmentPointType.MiddleCenter ||
                         attachment == AttachmentPointType.MiddleRight)
                    baseY = (totalH * 0.5 - worldCapHeight) - li * lineStep;
                else
                    baseY = (lines.Length - 1 - li) * lineStep;

                if (backgroundMask)
                {
                    double pad = worldCapHeight * 0.18;
                    canvas.FillPolygon(new[]
                    {
                        LocalToWorld(baseX - pad, baseY - pad),
                        LocalToWorld(baseX + lineW + pad, baseY - pad),
                        LocalToWorld(baseX + lineW + pad, baseY + worldCapHeight + pad),
                        LocalToWorld(baseX - pad, baseY + worldCapHeight + pad)
                    }, null, RgbColor.White);
                }

                double penX = baseX;
                foreach (char ch in line)
                {
                    if (ch == ' ')
                    {
                        double spAdv = shx.TryResolveCode(' ', out int spCode) ? shx.GetGlyph(spCode).AdvanceX : 0.55;
                        penX += spAdv * worldCapHeight * wf * trk;
                        continue;
                    }
                    if (!shx.TryResolveCode(ch, out int gCode))
                    {
                        penX += 0.65 * worldCapHeight * wf * trk;
                        continue;
                    }
                    var glyph = shx.GetGlyph(gCode);
                    foreach (var pl in glyph.Polylines)
                    {
                        if (pl.Count < 2) continue;
                        var worldPts = new List<XY>(pl.Count);
                        for (int pi = 0; pi < pl.Count; pi++)
                        {
                            double gx = pl[pi].X * worldCapHeight * wf;
                            double gy = pl[pi].Y * worldCapHeight;
                            double lx = penX + gx + gy * shear;
                            double ly = baseY + gy;
                            worldPts.Add(LocalToWorld(lx, ly));
                        }
                        canvas.DrawPolyline(worldPts, false, color, strokeMm);
                    }
                    penX += glyph.AdvanceX * worldCapHeight * wf * trk;
                }
            }
            return true;
        }

        public bool TryGetShapeCodeByName(string shapeName, out int code)
        {
            code = 0;
            if (string.IsNullOrWhiteSpace(shapeName)) return false;
            return _shapeCodeByName.TryGetValue(shapeName.Trim(), out code);
        }

        public bool TryDrawShape(
            ICanvas2D canvas,
            int code,
            XY worldPos,
            double worldScale,
            double rotationRad,
            double relXScale,
            double obliqueRad,
            RgbColor color,
            double strokeMm)
        {
            if (canvas == null || !_rawGlyphs.ContainsKey(code))
                return false;

            var glyph = GetGlyph(code);
            if (glyph == null || glyph.Polylines.Count == 0)
                return false;

            // GetGlyph normalizes coordinates by 1/Above. For pure shape files (without code==0 font header),
            // undo that normalization so worldScale matches raw AutoCAD shape units directly.
            double unitScale = HasFontHeader ? worldScale : (worldScale * Above);
            double xFactor = Math.Max(0.05, relXScale > 1e-4 ? relXScale : 1.0);
            double shear = Math.Abs(obliqueRad) > 1e-4
                ? Math.Max(-0.85, Math.Min(0.85, Math.Tan(Math.Max(-1.05, Math.Min(1.05, obliqueRad)))))
                : 0.0;
            double cos = Math.Cos(rotationRad);
            double sin = Math.Sin(rotationRad);

            bool drewAny = false;
            foreach (var pl in glyph.Polylines)
            {
                if (pl.Count < 2) continue;
                var worldPts = new List<XY>(pl.Count);
                for (int i = 0; i < pl.Count; i++)
                {
                    double gx = pl[i].X * unitScale * xFactor;
                    double gy = pl[i].Y * unitScale;
                    double lx = gx + gy * shear;
                    double ly = gy;
                    worldPts.Add(new XY(worldPos.X + lx * cos - ly * sin, worldPos.Y + lx * sin + ly * cos));
                }
                canvas.DrawPolyline(worldPts, false, color, Math.Max(0.10, strokeMm));
                drewAny = true;
            }
            return drewAny;
        }

        public bool TryDrawShapeByName(
            ICanvas2D canvas,
            string shapeName,
            XY worldPos,
            double worldScale,
            double rotationRad,
            double relXScale,
            double obliqueRad,
            RgbColor color,
            double strokeMm)
        {
            if (TryGetShapeCodeByName(shapeName, out int code))
                return TryDrawShape(canvas, code, worldPos, worldScale, rotationRad, relXScale, obliqueRad, color, strokeMm);
            if (_rawGlyphs.Count == 1)
            {
                int only = _rawGlyphs.Keys.First();
                return TryDrawShape(canvas, only, worldPos, worldScale, rotationRad, relXScale, obliqueRad, color, strokeMm);
            }
            return false;
        }
    }
}
