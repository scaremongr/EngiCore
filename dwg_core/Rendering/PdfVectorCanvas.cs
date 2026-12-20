using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using ACadSharp.Entities;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using SkiaSharp;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Minimal pure-C# TrueType (.ttf) parser for PDF Type0 / CIDFontType2 embedding:
    /// reads 'head' (unitsPerEm, bbox), 'hhea' (numberOfHMetrics, ascender, descender),
    /// 'hmtx' (advanceWidth per glyphId), and 'cmap' Format 4 (Unicode BMP -> glyphId).
    /// </summary>
    internal sealed class TrueTypeFontData
    {
        public byte[] RawBytes;
        public string PostScriptName = "ArialMT";
        public int UnitsPerEm = 2048;
        public short XMin = -500, YMin = -300, XMax = 2000, YMax = 1900;
        public short Ascender = 1854, Descender = -434, CapHeight = 1467;
        public ushort[] GlyphAdvances;
        private readonly Dictionary<int, ushort> _charToGid = new Dictionary<int, ushort>();

        private static bool IsAcceptableFont(TrueTypeFontData parsed)
        {
            return parsed != null &&
                   parsed._charToGid.Count > 50 &&
                   parsed.GetGlyphId('A') != 0 &&
                   parsed.GetGlyphId('\u0410') != 0;
        }

        private static void AddDirIfExists(List<string> dirs, string path)
        {
            if (string.IsNullOrWhiteSpace(path)) return;
            try
            {
                if (Directory.Exists(path) && !dirs.Contains(path, StringComparer.OrdinalIgnoreCase))
                    dirs.Add(path);
            }
            catch { }
        }

        private static TrueTypeFontData TryParseFontFile(string fullPath)
        {
            try
            {
                if (!File.Exists(fullPath)) return null;
                var bytes = File.ReadAllBytes(fullPath);
                var parsed = Parse(bytes, Path.GetFileNameWithoutExtension(fullPath));
                return IsAcceptableFont(parsed) ? parsed : null;
            }
            catch
            {
                return null;
            }
        }

        public static TrueTypeFontData TryLoadSystemFont()
        {
            var dirs = new List<string>();
            try { AddDirIfExists(dirs, Environment.GetFolderPath(Environment.SpecialFolder.Fonts)); } catch { }
            AddDirIfExists(dirs, "/usr/share/fonts/truetype/liberation");
            AddDirIfExists(dirs, "/usr/share/fonts/truetype/dejavu");
            AddDirIfExists(dirs, "/usr/share/fonts/truetype/freefont");
            AddDirIfExists(dirs, "/usr/share/fonts/truetype/noto");
            AddDirIfExists(dirs, "/usr/share/fonts");
            AddDirIfExists(dirs, "/usr/local/share/fonts");
            AddDirIfExists(dirs, "/System/Library/Fonts/Supplemental");
            AddDirIfExists(dirs, "/Library/Fonts");

            string[] candidates =
            {
                "isocpeur.ttf",
                "ISOCPEUR.TTF",
                "arial.ttf",
                "ARIAL.TTF",
                "LiberationSans-Regular.ttf",
                "DejaVuSans.ttf",
                "FreeSans.ttf",
                "NotoSans-Regular.ttf",
                "calibri.ttf",
                "segoeui.ttf",
                "tahoma.ttf"
            };

            foreach (var dir in dirs)
            {
                foreach (var fn in candidates)
                {
                    var parsed = TryParseFontFile(Path.Combine(dir, fn));
                    if (parsed != null)
                        return parsed;
                }
            }

            // Fallback: bounded scan of .ttf files in font directories (skipping Emoji/Symbol/Math fonts)
            foreach (var dir in dirs)
            {
                var found = ScanTtfRecursive(dir, 0, 3);
                if (found != null)
                    return found;
            }
            return null;
        }

        private static TrueTypeFontData ScanTtfRecursive(string dir, int depth, int maxDepth)
        {
            try
            {
                foreach (var file in Directory.EnumerateFiles(dir, "*.ttf"))
                {
                    string name = Path.GetFileName(file) ?? "";
                    if (name.IndexOf("emoji", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        name.IndexOf("symbol", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        name.IndexOf("math", StringComparison.OrdinalIgnoreCase) >= 0)
                        continue;
                    var parsed = TryParseFontFile(file);
                    if (parsed != null)
                        return parsed;
                }
                if (depth < maxDepth)
                {
                    foreach (var sub in Directory.EnumerateDirectories(dir))
                    {
                        var parsed = ScanTtfRecursive(sub, depth + 1, maxDepth);
                        if (parsed != null)
                            return parsed;
                    }
                }
            }
            catch { }
            return null;
        }

        public ushort GetGlyphId(char ch)
        {
            return _charToGid.TryGetValue(ch, out ushort gid) ? gid : (ushort)0;
        }

        public int GetPdfWidth1000(ushort gid)
        {
            if (GlyphAdvances == null || GlyphAdvances.Length == 0) return 600;
            ushort adv = gid < GlyphAdvances.Length ? GlyphAdvances[gid] : GlyphAdvances[GlyphAdvances.Length - 1];
            return (int)Math.Round(adv * 1000.0 / Math.Max(1, UnitsPerEm));
        }

        public int Scale1000(int fontUnits) =>
            (int)Math.Round(fontUnits * 1000.0 / Math.Max(1, UnitsPerEm));

        private static ushort ReadU16(byte[] b, int o) => (ushort)((b[o] << 8) | b[o + 1]);
        private static short ReadS16(byte[] b, int o) => (short)((b[o] << 8) | b[o + 1]);
        private static uint ReadU32(byte[] b, int o) =>
            ((uint)b[o] << 24) | ((uint)b[o + 1] << 16) | ((uint)b[o + 2] << 8) | b[o + 3];

        private static TrueTypeFontData Parse(byte[] b, string fallbackName)
        {
            if (b == null || b.Length < 64) return null;
            uint sfnt = ReadU32(b, 0);
            if (sfnt != 0x00010000 && sfnt != 0x74727565) return null; // Only standard TrueType outlines

            ushort numTables = ReadU16(b, 4);
            var tables = new Dictionary<string, (int offset, int length)>();
            int dirPos = 12;
            for (int i = 0; i < numTables && dirPos + 16 <= b.Length; i++, dirPos += 16)
            {
                string tag = Encoding.ASCII.GetString(b, dirPos, 4);
                int off = (int)ReadU32(b, dirPos + 8);
                int len = (int)ReadU32(b, dirPos + 12);
                if (off > 0 && off + len <= b.Length)
                    tables[tag] = (off, len);
            }

            if (!tables.ContainsKey("head") || !tables.ContainsKey("hhea") ||
                !tables.ContainsKey("maxp") || !tables.ContainsKey("hmtx") ||
                !tables.ContainsKey("cmap"))
                return null;

            var f = new TrueTypeFontData
            {
                RawBytes = b,
                PostScriptName = "AiDwg" + RegexSafeName(fallbackName)
            };

            int headOff = tables["head"].offset;
            f.UnitsPerEm = Math.Max(64, (int)ReadU16(b, headOff + 18));
            f.XMin = ReadS16(b, headOff + 36);
            f.YMin = ReadS16(b, headOff + 38);
            f.XMax = ReadS16(b, headOff + 40);
            f.YMax = ReadS16(b, headOff + 42);
            f.CapHeight = (short)Math.Round(f.UnitsPerEm * 0.72);

            int hheaOff = tables["hhea"].offset;
            f.Ascender = ReadS16(b, hheaOff + 4);
            f.Descender = ReadS16(b, hheaOff + 6);
            int numHMetrics = Math.Max(1, (int)ReadU16(b, hheaOff + 34));

            int maxpOff = tables["maxp"].offset;
            int numGlyphs = Math.Max(numHMetrics, (int)ReadU16(b, maxpOff + 4));

            int hmtxOff = tables["hmtx"].offset;
            f.GlyphAdvances = new ushort[numGlyphs];
            ushort lastAdv = (ushort)Math.Round(f.UnitsPerEm * 0.6);
            for (int g = 0; g < numGlyphs; g++)
            {
                if (g < numHMetrics && hmtxOff + g * 4 + 2 <= b.Length)
                    lastAdv = ReadU16(b, hmtxOff + g * 4);
                f.GlyphAdvances[g] = lastAdv;
            }

            // Parse 'cmap' Format 4 (Windows Unicode BMP: platform 3 encoding 1, or Unicode platform 0)
            int cmapOff = tables["cmap"].offset;
            ushort numSub = ReadU16(b, cmapOff + 2);
            int fmt4Off = -1;
            for (int i = 0; i < numSub; i++)
            {
                int rec = cmapOff + 4 + i * 8;
                ushort plat = ReadU16(b, rec);
                ushort enc = ReadU16(b, rec + 2);
                int subOff = cmapOff + (int)ReadU32(b, rec + 4);
                if (subOff + 14 > b.Length) continue;
                ushort fmt = ReadU16(b, subOff);
                if (fmt == 4 && ((plat == 3 && enc == 1) || plat == 0))
                {
                    fmt4Off = subOff;
                    if (plat == 3 && enc == 1) break;
                }
            }

            if (fmt4Off < 0) return null;

            int segCount = ReadU16(b, fmt4Off + 6) / 2;
            int endCodesOff = fmt4Off + 14;
            int startCodesOff = endCodesOff + segCount * 2 + 2;
            int idDeltaOff = startCodesOff + segCount * 2;
            int idRangeOff = idDeltaOff + segCount * 2;

            for (int s = 0; s < segCount; s++)
            {
                ushort endCode = ReadU16(b, endCodesOff + s * 2);
                ushort startCode = ReadU16(b, startCodesOff + s * 2);
                short idDelta = ReadS16(b, idDeltaOff + s * 2);
                ushort rangeOffset = ReadU16(b, idRangeOff + s * 2);
                if (startCode == 0xFFFF) break;

                for (int c = startCode; c <= endCode; c++)
                {
                    ushort gid;
                    if (rangeOffset == 0)
                    {
                        gid = (ushort)((c + idDelta) & 0xFFFF);
                    }
                    else
                    {
                        int glyphIdxAddr = idRangeOff + s * 2 + rangeOffset + (c - startCode) * 2;
                        if (glyphIdxAddr + 2 > b.Length) continue;
                        gid = ReadU16(b, glyphIdxAddr);
                        if (gid != 0)
                            gid = (ushort)((gid + idDelta) & 0xFFFF);
                    }
                    if (gid != 0 && gid < numGlyphs)
                        f._charToGid[c] = gid;
                }
            }

            return f;
        }

        private static string RegexSafeName(string s)
        {
            var sb = new StringBuilder();
            foreach (char ch in s ?? "Font")
                if (char.IsLetterOrDigit(ch)) sb.Append(ch);
            return sb.Length > 0 ? sb.ToString() : "Font";
        }
    }

    /// <summary>
    /// Multi-page pure-C# Vector PDF 1.4 document builder with Optional Content Groups (CAD Layers),
    /// exact GOST 2.301 page sizes in points, FlateDecode compression, and embedded Cyrillic TrueType font.
    /// </summary>
    internal sealed class PdfDocumentBuilder
    {
        private sealed class PageData
        {
            public string Title;
            public double WidthPt;
            public double HeightPt;
            public byte[] ContentBytes;
        }

        private static readonly Lazy<TrueTypeFontData> SharedFont =
            new Lazy<TrueTypeFontData>(TrueTypeFontData.TryLoadSystemFont);

        private sealed class PdfImageEntry
        {
            public string ResourceTag;
            public int WidthPx;
            public int HeightPx;
            public byte[] JpegBytes;
        }

        private readonly List<PageData> _pages = new List<PageData>();
        private readonly Dictionary<string, string> _layerResourceTags =
            new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<string, PdfImageEntry> _imageResources =
            new Dictionary<string, PdfImageEntry>(StringComparer.OrdinalIgnoreCase);
        private readonly Dictionary<ushort, char> _usedGids = new Dictionary<ushort, char>();

        public TrueTypeFontData Font => SharedFont.Value;
        public string DocumentTitle { get; set; }
        public int PageCount => _pages.Count;

        public string RegisterLayer(string layerName)
        {
            string clean = string.IsNullOrWhiteSpace(layerName) ? "0" : layerName.Trim();
            if (!_layerResourceTags.TryGetValue(clean, out string tag))
            {
                tag = $"L{_layerResourceTags.Count + 1}";
                _layerResourceTags[clean] = tag;
            }
            return tag;
        }

        public string RegisterJpegImage(string imagePath, double fade = 0.0)
        {
            if (string.IsNullOrWhiteSpace(imagePath) || !File.Exists(imagePath)) return null;
            string cacheKey = $"{Path.GetFullPath(imagePath)}|{Math.Round(fade, 2):0.00}";
            if (_imageResources.TryGetValue(cacheKey, out var existing))
                return existing.ResourceTag;

            try
            {
                using (var src = SKBitmap.Decode(imagePath))
                {
                    if (src == null || src.Width <= 0 || src.Height <= 0) return null;
                    int maxDim = 2400;
                    double scale = Math.Min(1.0, (double)maxDim / Math.Max(1, Math.Max(src.Width, src.Height)));
                    int w = Math.Max(1, (int)Math.Round(src.Width * scale));
                    int h = Math.Max(1, (int)Math.Round(src.Height * scale));
                    using (var bmp = new SKBitmap(new SKImageInfo(w, h, SKColorType.Rgba8888, SKAlphaType.Opaque)))
                    using (var canvas = new SKCanvas(bmp))
                    using (var srcImg = SKImage.FromBitmap(src))
                    {
                        canvas.Clear(SKColors.White);
                        var sampling = new SKSamplingOptions(SKCubicResampler.CatmullRom);
                        float f = (float)Math.Max(0.0, Math.Min(0.9, fade));
                        if (f > 0.01f)
                        {
                            float k = 1.0f - f;
                            var cm = new float[]
                            {
                                k, 0, 0, 0, f,
                                0, k, 0, 0, f,
                                0, 0, k, 0, f,
                                0, 0, 0, 1f, 0
                            };
                            using (var cf = SKColorFilter.CreateColorMatrix(cm))
                            using (var paint = new SKPaint { ColorFilter = cf })
                            {
                                canvas.DrawImage(srcImg, new SKRect(0, 0, w, h), sampling, paint);
                            }
                        }
                        else
                        {
                            canvas.DrawImage(srcImg, new SKRect(0, 0, w, h), sampling);
                        }

                        using (var outImg = SKImage.FromBitmap(bmp))
                        using (var data = outImg.Encode(SKEncodedImageFormat.Jpeg, 85))
                        {
                            if (data == null) return null;
                            string tag = $"Im{_imageResources.Count + 1}";
                            _imageResources[cacheKey] = new PdfImageEntry
                            {
                                ResourceTag = tag,
                                WidthPx = w,
                                HeightPx = h,
                                JpegBytes = data.ToArray()
                            };
                            return tag;
                        }
                    }
                }
            }
            catch
            {
                return null;
            }
        }

        public ushort EncodeChar(char ch)
        {
            var f = Font;
            if (f == null) return 0;
            ushort gid = f.GetGlyphId(ch);
            if (gid == 0 && ch != ' ')
                gid = f.GetGlyphId('?');
            if (gid != 0 && !_usedGids.ContainsKey(gid))
                _usedGids[gid] = ch;
            return gid;
        }

        public void AddPage(string title, double widthMm, double heightMm, byte[] uncompressedContent)
        {
            const double MmToPt = 72.0 / 25.4;
            _pages.Add(new PageData
            {
                Title = title ?? $"Page {_pages.Count + 1}",
                WidthPt = Math.Max(20.0, widthMm * MmToPt),
                HeightPt = Math.Max(20.0, heightMm * MmToPt),
                ContentBytes = uncompressedContent ?? Array.Empty<byte>()
            });
        }

        public void Save(string outputPath)
        {
            string fullOut = Path.GetFullPath(outputPath);
            var dir = Path.GetDirectoryName(fullOut);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);
            string tmpPath = Path.Combine(dir ?? Path.GetTempPath(),
                $".aidwg_pdf_{Guid.NewGuid():N}.pdf");

            try
            {
            var offsets = new List<long> { 0 }; // 1-based PDF object IDs
            using (var fs = new FileStream(tmpPath, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                void WriteAscii(string s)
                {
                    var bytes = Encoding.ASCII.GetBytes(s);
                    fs.Write(bytes, 0, bytes.Length);
                }

                int BeginObj(int expectedId = -1)
                {
                    int id = offsets.Count;
                    if (expectedId > 0 && id != expectedId)
                        throw new InvalidOperationException($"PDF object ID mismatch ({id} vs {expectedId}).");
                    offsets.Add(fs.Position);
                    WriteAscii($"{id} 0 obj\n");
                    return id;
                }

                void EndObj() => WriteAscii("\nendobj\n");

                void WriteStreamObj(string extraDictEntries, byte[] rawData, bool compress = true)
                {
                    byte[] payload = compress ? ZlibCompress(rawData) : rawData;
                    string filter = compress ? " /Filter /FlateDecode" : "";
                    WriteAscii($"<< /Length {payload.Length}{filter}{(string.IsNullOrEmpty(extraDictEntries) ? "" : " " + extraDictEntries)} >>\nstream\n");
                    fs.Write(payload, 0, payload.Length);
                    WriteAscii("\nendstream");
                    EndObj();
                }

                // PDF Header with binary comment marker
                WriteAscii("%PDF-1.4\n");
                fs.Write(new byte[] { (byte)'%', 0xE2, 0xE3, 0xCF, 0xD3, (byte)'\n' }, 0, 6);

                // Pre-allocate fixed IDs:
                // 1 = Catalog, 2 = Pages
                // Next: OCG Layer objects
                // Next: Font objects
                // Next: Page & Content objects
                int nextId = 3;
                var layerObjIds = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
                foreach (var kv in _layerResourceTags)
                    layerObjIds[kv.Key] = nextId++;

                bool hasTtf = Font != null && Font.RawBytes != null;
                int fontObjId = nextId++;
                int cidFontId = hasTtf ? nextId++ : 0;
                int fontDescId = hasTtf ? nextId++ : 0;
                int fontFileId = hasTtf ? nextId++ : 0;
                int toUnicodeId = hasTtf ? nextId++ : 0;

                var imageObjIds = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
                foreach (var kv in _imageResources)
                    imageObjIds[kv.Value.ResourceTag] = nextId++;

                int firstPageObjId = nextId;
                var pageObjIds = new List<int>(_pages.Count);
                var contentObjIds = new List<int>(_pages.Count);
                for (int i = 0; i < _pages.Count; i++)
                {
                    pageObjIds.Add(nextId++);
                    contentObjIds.Add(nextId++);
                }

                bool hasOutlines = _pages.Count > 1;
                int outlinesRootId = hasOutlines ? nextId++ : 0;
                var outlineItemIds = new List<int>(hasOutlines ? _pages.Count : 0);
                if (hasOutlines)
                {
                    for (int i = 0; i < _pages.Count; i++)
                        outlineItemIds.Add(nextId++);
                }
                int infoObjId = nextId++;

                // Object 1: Catalog (with /OCProperties and /Outlines bookmarks)
                BeginObj(1);
                var catSb = new StringBuilder("<< /Type /Catalog /Pages 2 0 R");
                if (hasOutlines)
                    catSb.Append($" /Outlines {outlinesRootId} 0 R /PageMode /UseOutlines");
                if (layerObjIds.Count > 0)
                {
                    string ocgRefs = string.Join(" ", layerObjIds.Values.Select(id => $"{id} 0 R"));
                    catSb.Append($" /OCProperties << /OCGs [ {ocgRefs} ] /D << /ON [ {ocgRefs} ] /Order [ {ocgRefs} ] >> >>");
                }
                catSb.Append(" >>");
                WriteAscii(catSb.ToString());
                EndObj();

                // Object 2: Pages
                BeginObj(2);
                string kidsRefs = string.Join(" ", pageObjIds.Select(id => $"{id} 0 R"));
                WriteAscii($"<< /Type /Pages /Kids [ {kidsRefs} ] /Count {_pages.Count} >>");
                EndObj();

                // OCG Layer dictionaries
                foreach (var kv in _layerResourceTags)
                {
                    BeginObj(layerObjIds[kv.Key]);
                    WriteAscii($"<< /Type /OCG /Name {EncodePdfUtf16Hex(kv.Key)} >>");
                    EndObj();
                }

                // Font objects
                if (hasTtf)
                {
                    var f = Font;
                    // Type0 root font
                    BeginObj(fontObjId);
                    WriteAscii($"<< /Type /Font /Subtype /Type0 /BaseFont /{f.PostScriptName} /Encoding /Identity-H /DescendantFonts [ {cidFontId} 0 R ] /ToUnicode {toUnicodeId} 0 R >>");
                    EndObj();

                    // CIDFontType2
                    BeginObj(cidFontId);
                    var wSb = new StringBuilder();
                    foreach (ushort gid in _usedGids.Keys.OrderBy(k => k))
                        wSb.Append(gid).Append(" [").Append(f.GetPdfWidth1000(gid)).Append("] ");
                    WriteAscii($"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /{f.PostScriptName} /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /FontDescriptor {fontDescId} 0 R /DW 600 /W [ {wSb}] /CIDToGIDMap /Identity >>");
                    EndObj();

                    // FontDescriptor
                    BeginObj(fontDescId);
                    WriteAscii($"<< /Type /FontDescriptor /FontName /{f.PostScriptName} /Flags 32 /FontBBox [ {f.Scale1000(f.XMin)} {f.Scale1000(f.YMin)} {f.Scale1000(f.XMax)} {f.Scale1000(f.YMax)} ] /ItalicAngle 0 /Ascent {f.Scale1000(f.Ascender)} /Descent {f.Scale1000(f.Descender)} /CapHeight {f.Scale1000(f.CapHeight)} /StemV 80 /FontFile2 {fontFileId} 0 R >>");
                    EndObj();

                    // Embedded TrueType FontFile2
                    BeginObj(fontFileId);
                    WriteStreamObj($"/Length1 {f.RawBytes.Length}", f.RawBytes, compress: true);

                    // /ToUnicode CMap for 100% accurate Cyrillic text extraction & search
                    BeginObj(toUnicodeId);
                    byte[] cmapBytes = Encoding.ASCII.GetBytes(BuildToUnicodeCMap(_usedGids));
                    WriteStreamObj("", cmapBytes, compress: true);
                }
                else
                {
                    BeginObj(fontObjId);
                    WriteAscii("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
                    EndObj();
                }

                // Embedded JPEG Raster Image XObjects (/Subtype /Image /Filter /DCTDecode)
                foreach (var img in _imageResources.Values)
                {
                    BeginObj(imageObjIds[img.ResourceTag]);
                    WriteStreamObj(
                        $"/Type /XObject /Subtype /Image /Width {img.WidthPx} /Height {img.HeightPx} /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode",
                        img.JpegBytes,
                        compress: false);
                }

                // Shared /Properties dictionary for OCG layers & /XObject dictionary for embedded raster images
                string propsDict = "";
                if (_layerResourceTags.Count > 0)
                {
                    var pSb = new StringBuilder(" /Properties << ");
                    foreach (var kv in _layerResourceTags)
                        pSb.Append('/').Append(kv.Value).Append(' ').Append(layerObjIds[kv.Key]).Append(" 0 R ");
                    pSb.Append(">>");
                    propsDict = pSb.ToString();
                }
                string xobjDict = "";
                if (_imageResources.Count > 0)
                {
                    var xSb = new StringBuilder(" /XObject << ");
                    foreach (var img in _imageResources.Values)
                        xSb.Append('/').Append(img.ResourceTag).Append(' ').Append(imageObjIds[img.ResourceTag]).Append(" 0 R ");
                    xSb.Append(">>");
                    xobjDict = xSb.ToString();
                }

                // Pages & Content streams
                for (int i = 0; i < _pages.Count; i++)
                {
                    var pg = _pages[i];
                    BeginObj(pageObjIds[i]);
                    string wStr = pg.WidthPt.ToString("0.###", CultureInfo.InvariantCulture);
                    string hStr = pg.HeightPt.ToString("0.###", CultureInfo.InvariantCulture);
                    WriteAscii($"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 {wStr} {hStr} ] /Resources << /Font << /F1 {fontObjId} 0 R >>{propsDict}{xobjDict} >> /Contents {contentObjIds[i]} 0 R >>");
                    EndObj();

                    BeginObj(contentObjIds[i]);
                    WriteStreamObj("", pg.ContentBytes, compress: true);
                }

                // Outlines (clickable Cyrillic bookmarks per sheet)
                if (hasOutlines)
                {
                    BeginObj(outlinesRootId);
                    WriteAscii($"<< /Type /Outlines /First {outlineItemIds[0]} 0 R /Last {outlineItemIds[outlineItemIds.Count - 1]} 0 R /Count {_pages.Count} >>");
                    EndObj();

                    for (int i = 0; i < _pages.Count; i++)
                    {
                        BeginObj(outlineItemIds[i]);
                        var ob = new StringBuilder();
                        ob.Append($"<< /Title {EncodePdfUtf16Hex(_pages[i].Title)} /Parent {outlinesRootId} 0 R");
                        if (i > 0) ob.Append($" /Prev {outlineItemIds[i - 1]} 0 R");
                        if (i + 1 < _pages.Count) ob.Append($" /Next {outlineItemIds[i + 1]} 0 R");
                        ob.Append($" /Dest [ {pageObjIds[i]} 0 R /Fit ] >>");
                        WriteAscii(ob.ToString());
                        EndObj();
                    }
                }

                // Document Info dictionary
                BeginObj(infoObjId);
                string docTitle = string.IsNullOrWhiteSpace(DocumentTitle) ? "Альбом чертежей ГОСТ (AiDwgCore)" : DocumentTitle;
                WriteAscii($"<< /Title {EncodePdfUtf16Hex(docTitle)} /Creator {EncodePdfUtf16Hex("AiDwgCore Vector PDF Engine")} /Producer {EncodePdfUtf16Hex("AiDwgCore 2.0 (.NET 4.8)")} >>");
                EndObj();

                // XRef table
                long xrefPos = fs.Position;
                WriteAscii($"xref\n0 {offsets.Count}\n");
                WriteAscii("0000000000 65535 f \n");
                for (int i = 1; i < offsets.Count; i++)
                {
                    WriteAscii($"{offsets[i]:D10} 00000 n \n");
                }
                WriteAscii($"trailer\n<< /Size {offsets.Count} /Root 1 0 R /Info {infoObjId} 0 R >>\nstartxref\n{xrefPos}\n%%EOF\n");
            }

            if (File.Exists(fullOut))
            {
                try
                {
                    File.Replace(tmpPath, fullOut, null, ignoreMetadataErrors: true);
                }
                catch (PlatformNotSupportedException)
                {
                    string bak = Path.Combine(dir ?? Path.GetTempPath(), $".aidwg_pdf_bak_{Guid.NewGuid():N}.pdf");
                    File.Move(fullOut, bak);
                    try { File.Move(tmpPath, fullOut); }
                    catch
                    {
                        try { if (File.Exists(bak) && !File.Exists(fullOut)) File.Move(bak, fullOut); } catch { }
                        throw;
                    }
                    try { File.Delete(bak); } catch { }
                }
            }
            else
            {
                File.Move(tmpPath, fullOut);
            }
            }
            finally
            {
                try { if (File.Exists(tmpPath)) File.Delete(tmpPath); } catch { }
            }
        }

        private static string EncodePdfUtf16Hex(string s)
        {
            var sb = new StringBuilder("<FEFF");
            foreach (char ch in s ?? "")
                sb.Append(((int)ch).ToString("X4", CultureInfo.InvariantCulture));
            sb.Append('>');
            return sb.ToString();
        }

        private static string BuildToUnicodeCMap(Dictionary<ushort, char> gidToChar)
        {
            var sb = new StringBuilder();
            sb.AppendLine("/CIDInit /ProcSet findresource begin");
            sb.AppendLine("12 dict begin");
            sb.AppendLine("begincmap");
            sb.AppendLine("/CIDSystemInfo << /Registry (Adobe) /Ordering (UCS) /Supplement 0 >> def");
            sb.AppendLine("/CMapName /Adobe-Identity-UCS def");
            sb.AppendLine("/CMapType 2 def");
            sb.AppendLine("1 begincodespacerange");
            sb.AppendLine("<0000> <FFFF>");
            sb.AppendLine("endcodespacerange");

            var entries = gidToChar.OrderBy(kv => kv.Key).ToList();
            for (int i = 0; i < entries.Count; i += 100)
            {
                int count = Math.Min(100, entries.Count - i);
                sb.Append(count).AppendLine(" beginbfchar");
                for (int j = 0; j < count; j++)
                {
                    var kv = entries[i + j];
                    sb.AppendFormat(CultureInfo.InvariantCulture, "<{0:X4}> <{1:X4}>\n", kv.Key, (int)kv.Value);
                }
                sb.AppendLine("endbfchar");
            }

            sb.AppendLine("endcmap");
            sb.AppendLine("CMapName currentdict /CMap defineresource pop");
            sb.AppendLine("end");
            sb.AppendLine("end");
            return sb.ToString();
        }

        private static byte[] ZlibCompress(byte[] input)
        {
            using (var ms = new MemoryStream())
            {
                // RFC 1950 Zlib header (CMF=0x78, FLG=0x9C)
                ms.WriteByte(0x78);
                ms.WriteByte(0x9C);
                using (var deflate = new DeflateStream(ms, CompressionLevel.Optimal, leaveOpen: true))
                {
                    if (input != null && input.Length > 0)
                        deflate.Write(input, 0, input.Length);
                }
                // Adler-32 checksum (big-endian)
                uint s1 = 1, s2 = 0;
                if (input != null)
                {
                    const uint ModAdler = 65521;
                    for (int i = 0; i < input.Length; i++)
                    {
                        s1 = (s1 + input[i]) % ModAdler;
                        s2 = (s2 + s1) % ModAdler;
                    }
                }
                uint adler = (s2 << 16) | s1;
                ms.WriteByte((byte)((adler >> 24) & 0xFF));
                ms.WriteByte((byte)((adler >> 16) & 0xFF));
                ms.WriteByte((byte)((adler >> 8) & 0xFF));
                ms.WriteByte((byte)(adler & 0xFF));
                return ms.ToArray();
            }
        }
    }

    /// <summary>
    /// Single-page ICanvas2D writing PDF 1.4 vector content stream operators in exact GOST points.
    /// </summary>
    internal sealed class PdfVectorCanvas : ICanvas2D
    {
        private const double MmToPt = 72.0 / 25.4;

        private readonly PdfDocumentBuilder _docBuilder;
        private readonly Box2D _viewBounds;
        private readonly double _widthPt;
        private readonly double _heightPt;
        private readonly double _scaleToPt;
        private readonly double _unitsPerMm;
        private readonly StringBuilder _stream = new StringBuilder(32768);

        private bool _inLayerBdc;
        private int _clipDepth;
        private readonly bool _hasRotationWrapper;
        private readonly int _contentRotationDeg;

        public Box2D ViewBounds => _viewBounds;
        public double UnitsPerMm => _unitsPerMm;

        public PdfVectorCanvas(
            PdfDocumentBuilder docBuilder,
            Box2D viewBounds,
            double pageWidthMm,
            double pageHeightMm,
            double unitsPerMm = 1.0,
            int contentRotationDeg = 0)
        {
            _docBuilder = docBuilder;
            _viewBounds = viewBounds;
            double finalW = Math.Max(20.0, pageWidthMm * MmToPt);
            double finalH = Math.Max(20.0, pageHeightMm * MmToPt);
            int rot = ((contentRotationDeg % 360) + 360) % 360;
            if (rot != 0 && rot != 90 && rot != 180 && rot != 270) rot = 0;
            _contentRotationDeg = rot;

            bool swapCanvas = (rot == 90 || rot == 270);
            _widthPt = swapCanvas ? finalH : finalW;
            _heightPt = swapCanvas ? finalW : finalH;
            _unitsPerMm = unitsPerMm > 1e-6 ? unitsPerMm : 1.0;

            double sx = _widthPt / Math.Max(1e-6, viewBounds.Width);
            double sy = _heightPt / Math.Max(1e-6, viewBounds.Height);
            _scaleToPt = Math.Min(sx, sy);

            if (rot == 90)
            {
                _stream.AppendLine($"q 0 1 -1 0 {F(finalW)} 0 cm");
                _hasRotationWrapper = true;
            }
            else if (rot == 180)
            {
                _stream.AppendLine($"q -1 0 0 -1 {F(finalW)} {F(finalH)} cm");
                _hasRotationWrapper = true;
            }
            else if (rot == 270)
            {
                _stream.AppendLine($"q 0 -1 1 0 0 {F(finalH)} cm");
                _hasRotationWrapper = true;
            }

            // Round line joins and caps per engineering drawing aesthetics
            _stream.AppendLine("1 J 1 j");
        }

        private XY ToPdfPt(XY world)
        {
            double ox = (_widthPt - _viewBounds.Width * _scaleToPt) * 0.5;
            double oy = (_heightPt - _viewBounds.Height * _scaleToPt) * 0.5;
            // PDF coordinate system is Y-up, matching CAD!
            double x = ox + (world.X - _viewBounds.MinX) * _scaleToPt;
            double y = oy + (world.Y - _viewBounds.MinY) * _scaleToPt;
            return new XY(x, y);
        }

        private static string F(double v) => v.ToString("0.###", CultureInfo.InvariantCulture);

        public void BeginLayer(string layerName)
        {
            EndLayer();
            string tag = _docBuilder.RegisterLayer(layerName);
            _stream.AppendLine($"/OC /{tag} BDC");
            _inLayerBdc = true;
        }

        public void EndLayer()
        {
            if (_inLayerBdc)
            {
                _stream.AppendLine("EMC");
                _inLayerBdc = false;
            }
        }

        public void PushClipRect(Box2D worldClipRect)
        {
            EndLayer();
            _stream.AppendLine("q");
            _clipDepth++;
            if (worldClipRect.IsValid)
            {
                var bl = ToPdfPt(new XY(worldClipRect.MinX, worldClipRect.MinY));
                var tr = ToPdfPt(new XY(worldClipRect.MaxX, worldClipRect.MaxY));
                double x = Math.Min(bl.X, tr.X);
                double y = Math.Min(bl.Y, tr.Y);
                double w = Math.Max(0.2, Math.Abs(tr.X - bl.X));
                double h = Math.Max(0.2, Math.Abs(tr.Y - bl.Y));
                _stream.AppendLine($"{F(x)} {F(y)} {F(w)} {F(h)} re W n");
            }
        }

        public void PushClipPolygon(IList<XY> worldPolygon)
        {
            EndLayer();
            _stream.AppendLine("q");
            _clipDepth++;
            if (worldPolygon != null && worldPolygon.Count >= 3)
            {
                for (int i = 0; i < worldPolygon.Count; i++)
                {
                    var p = ToPdfPt(worldPolygon[i]);
                    _stream.AppendLine($"{F(p.X)} {F(p.Y)} {(i == 0 ? "m" : "l")}");
                }
                _stream.AppendLine("h W n");
            }
        }

        public void PopClip()
        {
            EndLayer();
            if (_clipDepth > 0)
            {
                _clipDepth--;
                _stream.AppendLine("Q");
            }
        }

        public void DrawRasterImage(
            string imagePath,
            XY worldOriginBL,
            XY worldTopLeft,
            XY worldTopRight,
            double fade = 0.0)
        {
            var worldBR = new XY(worldOriginBL.X + (worldTopRight.X - worldTopLeft.X),
                                 worldOriginBL.Y + (worldTopRight.Y - worldTopLeft.Y));
            string imgTag = _docBuilder.RegisterJpegImage(imagePath, fade);
            if (!string.IsNullOrEmpty(imgTag))
            {
                var pBL = ToPdfPt(worldOriginBL);
                var pBR = ToPdfPt(worldBR);
                var pTL = ToPdfPt(worldTopLeft);
                double a = pBR.X - pBL.X;
                double b = pBR.Y - pBL.Y;
                double c = pTL.X - pBL.X;
                double d = pTL.Y - pBL.Y;
                _stream.AppendLine($"q {F(a)} {F(b)} {F(c)} {F(d)} {F(pBL.X)} {F(pBL.Y)} cm /{imgTag} Do Q");
            }
            else
            {
                DrawPolyline(new[] { worldOriginBL, worldBR, worldTopRight, worldTopLeft }, true, new RgbColor(175, 185, 195), 0.13);
            }
        }

        public void DrawPolyline(
            IList<XY> worldPoints,
            bool closed,
            RgbColor color,
            double lineWeightMm,
            double[] dashPatternWorld = null)
        {
            if (worldPoints == null || worldPoints.Count < 2) return;

            double lwPt = Math.Max(0.18, Math.Min(6.0, lineWeightMm * MmToPt));
            _stream.AppendLine($"{F(color.R / 255.0)} {F(color.G / 255.0)} {F(color.B / 255.0)} RG");
            _stream.AppendLine($"{F(lwPt)} w");

            if (dashPatternWorld != null && dashPatternWorld.Length >= 2)
            {
                var dParts = new string[dashPatternWorld.Length];
                for (int i = 0; i < dashPatternWorld.Length; i++)
                    dParts[i] = F(Math.Max(0.4, Math.Abs(dashPatternWorld[i]) * _scaleToPt));
                _stream.AppendLine($"[ {string.Join(" ", dParts)} ] 0 d");
            }
            else
            {
                _stream.AppendLine("[] 0 d");
            }

            var p0 = ToPdfPt(worldPoints[0]);
            _stream.Append(F(p0.X)).Append(' ').Append(F(p0.Y)).AppendLine(" m");
            for (int i = 1; i < worldPoints.Count; i++)
            {
                var p = ToPdfPt(worldPoints[i]);
                _stream.Append(F(p.X)).Append(' ').Append(F(p.Y)).AppendLine(" l");
            }
            _stream.AppendLine(closed && worldPoints.Count >= 3 ? "s" : "S");
        }

        public void FillPolygon(
            IList<XY> outerWorldRing,
            IList<IList<XY>> innerHolesWorld,
            RgbColor fillColor)
        {
            if (outerWorldRing == null || outerWorldRing.Count < 3) return;

            _stream.AppendLine($"{F(fillColor.R / 255.0)} {F(fillColor.G / 255.0)} {F(fillColor.B / 255.0)} rg");
            AppendRing(outerWorldRing);
            if (innerHolesWorld != null)
            {
                foreach (var hole in innerHolesWorld)
                    if (hole != null && hole.Count >= 3)
                        AppendRing(hole);
            }
            // f* = even-odd fill rule (punches inner holes cleanly!)
            _stream.AppendLine("f*");
        }

        private void AppendRing(IList<XY> ring)
        {
            var p0 = ToPdfPt(ring[0]);
            _stream.Append(F(p0.X)).Append(' ').Append(F(p0.Y)).AppendLine(" m");
            for (int i = 1; i < ring.Count; i++)
            {
                var p = ToPdfPt(ring[i]);
                _stream.Append(F(p.X)).Append(' ').Append(F(p.Y)).AppendLine(" l");
            }
            _stream.AppendLine("h");
        }

        public void DrawText(
            string text,
            XY worldAnchor,
            double worldCapHeight,
            double rotationRad,
            RgbColor color,
            AttachmentPointType attachment = AttachmentPointType.BottomLeft,
            double widthFactor = 0.85,
            bool backgroundMask = false)
        {
            if (string.IsNullOrWhiteSpace(text)) return;
            double capPt = worldCapHeight * _scaleToPt;
            if (capPt < 0.8) return;

            // Exact TrueType font em-size from shared cap-height metric ratio
            double fontSizePt = capPt * TextMetrics.CapToEmRatio;
            double wf = Math.Max(0.45, Math.Min(1.5, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor));
            var anchorPt = ToPdfPt(worldAnchor);

            var lines = text.Replace("\r\n", "\n").Split('\n');
            double lineStepPt = capPt * 1.45;
            double totalBlockHeightPt = capPt + Math.Max(0, lines.Length - 1) * lineStepPt;

            double cos = Math.Cos(rotationRad);
            double sin = Math.Sin(rotationRad);

            for (int li = 0; li < lines.Length; li++)
            {
                string line = lines[li];
                if (string.IsNullOrWhiteSpace(line)) continue;

                double lineWidthPt = MeasureLinePt(line, fontSizePt) * wf;

                double localX = 0.0;
                if (attachment == AttachmentPointType.TopCenter ||
                    attachment == AttachmentPointType.MiddleCenter ||
                    attachment == AttachmentPointType.BottomCenter)
                    localX = -lineWidthPt * 0.5;
                else if (attachment == AttachmentPointType.TopRight ||
                         attachment == AttachmentPointType.MiddleRight ||
                         attachment == AttachmentPointType.BottomRight)
                    localX = -lineWidthPt;

                double localY;
                if (attachment == AttachmentPointType.TopLeft ||
                    attachment == AttachmentPointType.TopCenter ||
                    attachment == AttachmentPointType.TopRight)
                    localY = -capPt - li * lineStepPt;
                else if (attachment == AttachmentPointType.MiddleLeft ||
                         attachment == AttachmentPointType.MiddleCenter ||
                         attachment == AttachmentPointType.MiddleRight)
                    localY = (totalBlockHeightPt * 0.5 - capPt) - li * lineStepPt;
                else
                    localY = (lines.Length - 1 - li) * lineStepPt;

                double tx = anchorPt.X + localX * cos - localY * sin;
                double ty = anchorPt.Y + localX * sin + localY * cos;

                if (backgroundMask)
                {
                    var m0 = new XY(tx - 1.0 * cos + 1.5 * sin, ty - 1.0 * sin - 1.5 * cos);
                    var m1 = new XY(m0.X + (lineWidthPt + 2.0) * cos, m0.Y + (lineWidthPt + 2.0) * sin);
                    var m2 = new XY(m1.X - (capPt + 3.0) * sin, m1.Y + (capPt + 3.0) * cos);
                    var m3 = new XY(m0.X - (capPt + 3.0) * sin, m0.Y + (capPt + 3.0) * cos);
                    _stream.AppendLine("1 1 1 rg");
                    _stream.AppendLine($"{F(m0.X)} {F(m0.Y)} m {F(m1.X)} {F(m1.Y)} l {F(m2.X)} {F(m2.Y)} l {F(m3.X)} {F(m3.Y)} l h f");
                }

                // Keep font slant consistent with SkiaCanvas & SvgVectorCanvas: upright when Arial fallback,
                // natural ISOCPEUR glyphs when ISOCPEUR TTF is embedded.
                double shear = 0.0;

                double a = cos * wf;
                double b = sin * wf;
                double c = -sin + shear * cos;
                double d = cos + shear * sin;

                _stream.AppendLine("BT");
                _stream.AppendLine($"{F(color.R / 255.0)} {F(color.G / 255.0)} {F(color.B / 255.0)} rg");
                _stream.AppendLine($"/F1 {F(fontSizePt)} Tf");
                _stream.AppendLine($"{F(a)} {F(b)} {F(c)} {F(d)} {F(tx)} {F(ty)} Tm");
                _stream.Append(EncodePdfStringLiteral(line)).AppendLine(" Tj");
                _stream.AppendLine("ET");
            }
        }

        private double MeasureLinePt(string line, double fontSizePt)
        {
            var f = _docBuilder.Font;
            if (f == null) return line.Length * fontSizePt * 0.52;
            double sum1000 = 0;
            foreach (char ch in line)
            {
                ushort gid = f.GetGlyphId(ch);
                sum1000 += f.GetPdfWidth1000(gid);
            }
            return sum1000 * fontSizePt / 1000.0;
        }

        private string EncodePdfStringLiteral(string line)
        {
            if (_docBuilder.Font != null)
            {
                var sb = new StringBuilder(line.Length * 4 + 2);
                sb.Append('<');
                foreach (char ch in line)
                {
                    ushort gid = _docBuilder.EncodeChar(ch);
                    sb.Append(gid.ToString("X4", CultureInfo.InvariantCulture));
                }
                sb.Append('>');
                return sb.ToString();
            }

            // Fallback ASCII / Latin-1 literal
            var fb = new StringBuilder("(");
            foreach (char ch in line)
            {
                if (ch == '(' || ch == ')' || ch == '\\') fb.Append('\\').Append(ch);
                else if (ch >= 32 && ch <= 126) fb.Append(ch);
                else fb.Append('?');
            }
            fb.Append(')');
            return fb.ToString();
        }

        /// <summary>
        /// Draws a crisp GOST/production blue/red stamp frame (e.g. "В ПРОИЗВОДСТВО РАБОТ" + date)
        /// in the standard Russian design institute free zone: bottom-left beside the Title Block
        /// (never colliding with top-right specs, notes, or Form 1 Sheet List headers!).
        /// </summary>
        public void DrawProductionStamp(string mainText, string subText = null, bool isRed = false)
        {
            if (string.IsNullOrWhiteSpace(mainText)) return;
            EndLayer();
            while (_clipDepth > 0) PopClip();

            const double MmToPt = 72.0 / 25.4;
            double stampW = 68.0 * MmToPt;
            double stampH = (string.IsNullOrWhiteSpace(subText) ? 14.0 : 20.0) * MmToPt;
            // On A4L/A3/A2/A1/A0 (width >= 270 mm), bottom-left beside the 185 mm Title Block (x=24..92 mm, y=9..29 mm)
            // is clear of tables/headers; on narrow A4 portrait (width < 270 mm), place just above the Form 3/5 Title Block left side.
            double x0 = 24.0 * MmToPt;
            double y0 = (_widthPt >= 270.0 * MmToPt)
                ? 9.0 * MmToPt
                : 62.0 * MmToPt;

            double r = isRed ? 0.78 : 0.08;
            double g = isRed ? 0.12 : 0.25;
            double b = isRed ? 0.12 : 0.68;

            _stream.AppendLine("q");
            // White background mask + double blue/red stamp frame
            _stream.AppendLine("1 1 1 rg");
            _stream.AppendLine($"{F(x0)} {F(y0)} {F(stampW)} {F(stampH)} re f");
            _stream.AppendLine($"{F(r)} {F(g)} {F(b)} RG");
            _stream.AppendLine("1.4 w [] 0 d");
            _stream.AppendLine($"{F(x0)} {F(y0)} {F(stampW)} {F(stampH)} re S");
            _stream.AppendLine("0.6 w");
            _stream.AppendLine($"{F(x0 + 2.2)} {F(y0 + 2.2)} {F(stampW - 4.4)} {F(stampH - 4.4)} re S");

            // Main stamp text centered
            double mainFs = 9.5;
            double mainW = MeasureLinePt(mainText, mainFs);
            if (mainW > stampW - 10.0 && mainW > 1.0)
            {
                mainFs *= (stampW - 10.0) / mainW;
                mainW = MeasureLinePt(mainText, mainFs);
            }
            double tx = x0 + (stampW - mainW) * 0.5;
            double ty = string.IsNullOrWhiteSpace(subText)
                ? y0 + (stampH - mainFs * 0.75) * 0.5
                : y0 + stampH - mainFs - 7.5;

            _stream.AppendLine("BT");
            _stream.AppendLine($"{F(r)} {F(g)} {F(b)} rg");
            _stream.AppendLine($"/F1 {F(mainFs)} Tf");
            _stream.AppendLine($"1 0 0 1 {F(tx)} {F(ty)} Tm");
            _stream.Append(EncodePdfStringLiteral(mainText)).AppendLine(" Tj");
            _stream.AppendLine("ET");

            if (!string.IsNullOrWhiteSpace(subText))
            {
                double subFs = 7.5;
                double subW = MeasureLinePt(subText, subFs);
                if (subW > stampW - 10.0 && subW > 1.0)
                {
                    subFs *= (stampW - 10.0) / subW;
                    subW = MeasureLinePt(subText, subFs);
                }
                double sx = x0 + (stampW - subW) * 0.5;
                double sy = y0 + 6.0;
                _stream.AppendLine("BT");
                _stream.AppendLine($"{F(r)} {F(g)} {F(b)} rg");
                _stream.AppendLine($"/F1 {F(subFs)} Tf");
                _stream.AppendLine($"1 0 0 1 {F(sx)} {F(sy)} Tm");
                _stream.Append(EncodePdfStringLiteral(subText)).AppendLine(" Tj");
                _stream.AppendLine("ET");
            }
            _stream.AppendLine("Q");
        }

        public byte[] BuildContentBytes()
        {
            EndLayer();
            while (_clipDepth > 0) PopClip();
            if (_hasRotationWrapper) _stream.AppendLine("Q");
            return Encoding.ASCII.GetBytes(_stream.ToString());
        }

        public void Dispose() { }
    }
}
