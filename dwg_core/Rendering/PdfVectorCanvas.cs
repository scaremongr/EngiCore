using System;
using System.Collections.Concurrent;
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
    /// Pure-C# TrueType (.ttf) parser for PDF Type0 / CIDFontType2 embedding:
    /// reads 'head' (unitsPerEm, bbox, macStyle), 'hhea' (numberOfHMetrics, ascender, descender),
    /// 'OS/2' (fsSelection bold/italic, sCapHeight), 'name' (family/subfamily/full/PostScript names),
    /// 'hmtx' (advanceWidth per glyphId), and 'cmap' Format 4 (Unicode BMP -> glyphId).
    /// Also maintains a cached system/user/CAD font catalog for accurate per-style font resolution.
    /// </summary>
    internal sealed class TrueTypeFontData
    {
        public byte[] RawBytes;
        public string SourcePath = "";
        public string FamilyName = "";
        public string SubfamilyName = "";
        public string FullName = "";
        public string PostScriptName = "ArialMT";
        public bool IsBold;
        public bool IsItalic;
        public int UnitsPerEm = 2048;
        public short XMin = -500, YMin = -300, XMax = 2000, YMax = 1900;
        public short Ascender = 1854, Descender = -434, CapHeight = 1467;
        public ushort[] GlyphAdvances;
        private readonly Dictionary<int, ushort> _charToGid = new Dictionary<int, ushort>();

        public double CapToEmRatio
        {
            get
            {
                if (CapHeight > 100 && UnitsPerEm > 100)
                    return Math.Max(1.15, Math.Min(1.65, (double)UnitsPerEm / CapHeight));
                return 1.38;
            }
        }

        [ThreadStatic]
        private static List<string> _activeExtraFontDirs;

        internal static IReadOnlyList<string> GetActiveExtraFontDirs() => _activeExtraFontDirs;

        internal sealed class FontSearchScope : IDisposable
        {
            private readonly List<string> _prev;
            private readonly SearchCache _prevCache;

            public FontSearchScope(string drawingPath, IEnumerable<string> extraDirs = null)
            {
                _prev = _activeExtraFontDirs;
                _prevCache = _searchCache;
                var dirs = new List<string>();
                if (!string.IsNullOrWhiteSpace(drawingPath))
                {
                    try
                    {
                        string d = Path.GetDirectoryName(Path.GetFullPath(drawingPath));
                        AddDirIfExists(dirs, d);
                        if (!string.IsNullOrEmpty(d))
                        {
                            AddDirIfExists(dirs, Path.Combine(d, "Fonts"));
                            AddDirIfExists(dirs, Path.Combine(d, "fonts"));
                            AddDirIfExists(dirs, Path.Combine(d, "Шрифты"));
                        }
                    }
                    catch { }
                }
                if (extraDirs != null)
                {
                    foreach (var ed in extraDirs)
                        AddDirIfExists(dirs, ed);
                }
                _activeExtraFontDirs = dirs.Count > 0 ? dirs : _prev;
                _searchCache = new SearchCache();
            }

            public void Dispose()
            {
                _activeExtraFontDirs = _prev;
                _searchCache = _prevCache;
            }
        }

        /// <summary>
        /// Results of one operation: text is measured thousands of times, the font folders of the drawing
        /// (often on a network drive) are read once.
        /// </summary>
        internal sealed class SearchCache
        {
            public readonly Dictionary<string, KeyValuePair<TrueTypeFontData, bool>> Fonts =
                new Dictionary<string, KeyValuePair<TrueTypeFontData, bool>>(StringComparer.Ordinal);
            public List<FontCatalogEntry> LocalCatalog;
            public readonly Dictionary<string, string> ShxPaths = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        }

        [ThreadStatic]
        private static SearchCache _searchCache;

        internal static SearchCache ActiveSearchCache => _searchCache;

        internal sealed class FontCatalogEntry
        {
            public string FilePath;
            public string FileStem;
            public string FamilyName;
            public string SubfamilyName;
            public string FullName;
            public string NormFileStem;
            public string NormFamily;
            public string NormFull;
            public bool IsBold;
            public bool IsItalic;
        }

        private static readonly ConcurrentDictionary<string, TrueTypeFontData> ParsedFontCache =
            new ConcurrentDictionary<string, TrueTypeFontData>(StringComparer.OrdinalIgnoreCase);

        private static readonly ConcurrentDictionary<string, TrueTypeFontData> ResolvedQueryCache =
            new ConcurrentDictionary<string, TrueTypeFontData>(StringComparer.OrdinalIgnoreCase);

        private static readonly Lazy<List<FontCatalogEntry>> SystemCatalog =
            new Lazy<List<FontCatalogEntry>>(BuildSystemCatalog);

        private static readonly Lazy<TrueTypeFontData> DefaultSystemFont =
            new Lazy<TrueTypeFontData>(TryLoadSystemFontInternal);

        private static readonly Dictionary<string, string[]> FontAliases =
            new Dictionary<string, string[]>(StringComparer.OrdinalIgnoreCase)
            {
                // Russian GOST / ESKD / SPDS TrueType & SHX mappings
                ["gosttypea"] = new[] { "gosttypea", "gosta", "gost2304typea", "csgost2304", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["gosta"] = new[] { "gosttypea", "gosta", "gost2304typea", "csgost2304", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["gosttypeb"] = new[] { "gosttypeb", "gostb", "gost2304typeb", "gosttypea", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["gostb"] = new[] { "gosttypeb", "gostb", "gost2304typeb", "gosttypea", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["gostcommon"] = new[] { "gostcommon", "gosttypea", "csgost2304", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["gost2304"] = new[] { "gosttypea", "gost2304", "csgost2304", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["csgost2304"] = new[] { "csgost2304", "gosttypea", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["mipgost"] = new[] { "mipgost", "gosttypea", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["spds"] = new[] { "spds", "gosttypea", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["eskd"] = new[] { "eskd", "gosttypea", "gostcommon", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["gost"] = new[] { "gosttypea", "gostcommon", "csgost2304", "isocpeur", "arialnarrow", "arial", "liberationsans" },
                ["isocpeur"] = new[] { "isocpeur", "gostcommon", "gosttypea", "arialnarrow", "arial", "liberationsans", "dejavusans" },
                ["isocp"] = new[] { "isocpeur", "gostcommon", "gosttypea", "arialnarrow", "arial", "liberationsans" },
                ["isocp2"] = new[] { "isocpeur", "gostcommon", "gosttypea", "arialnarrow", "arial", "liberationsans" },
                ["isocp3"] = new[] { "isocpeur", "gostcommon", "gosttypea", "arialnarrow", "arial", "liberationsans" },
                ["simplex"] = new[] { "isocpeur", "gostcommon", "arialnarrow", "arial", "liberationsans" },
                ["romans"] = new[] { "isocpeur", "gostcommon", "arialnarrow", "arial", "liberationsans" },
                ["txt"] = new[] { "isocpeur", "arialnarrow", "arial", "liberationsans" },
                // Standard TrueType families (Windows <-> Linux Liberation/Free/DejaVu equivalents)
                ["timesnewroman"] = new[] { "timesnewroman", "times", "liberationserif", "freeserif", "dejavuserif" },
                ["times"] = new[] { "timesnewroman", "times", "liberationserif", "freeserif", "dejavuserif" },
                ["timesbd"] = new[] { "timesnewroman", "timesbd", "liberationserif", "freeserif" },
                ["timesi"] = new[] { "timesnewroman", "timesi", "liberationserif", "freeserif" },
                ["timesbi"] = new[] { "timesnewroman", "timesbi", "liberationserif", "freeserif" },
                ["arial"] = new[] { "arial", "liberationsans", "freesans", "dejavusans", "notosans" },
                ["arialbd"] = new[] { "arial", "arialbd", "liberationsans", "freesans" },
                ["ariali"] = new[] { "arial", "ariali", "liberationsans", "freesans" },
                ["arialbi"] = new[] { "arial", "arialbi", "liberationsans", "freesans" },
                ["arialnarrow"] = new[] { "arialnarrow", "arialn", "liberationsansnarrow", "isocpeur", "arial", "liberationsans" },
                ["arialn"] = new[] { "arialnarrow", "arialn", "liberationsansnarrow", "isocpeur", "arial", "liberationsans" },
                ["helvetica"] = new[] { "arial", "liberationsans", "freesans", "dejavusans" },
                ["couriernew"] = new[] { "couriernew", "cour", "liberationmono", "freemono", "dejavusansmono" },
                ["cour"] = new[] { "couriernew", "cour", "liberationmono", "freemono", "dejavusansmono" },
                ["consolas"] = new[] { "consolas", "consola", "liberationmono", "dejavusansmono", "freemono" },
                ["consola"] = new[] { "consolas", "consola", "liberationmono", "dejavusansmono", "freemono" },
                ["calibri"] = new[] { "calibri", "carlito", "arial", "liberationsans", "dejavusans" },
                ["cambria"] = new[] { "cambria", "caladea", "timesnewroman", "liberationserif", "freeserif" },
                ["tahoma"] = new[] { "tahoma", "arial", "liberationsans", "dejavusans" },
                ["verdana"] = new[] { "verdana", "dejavusans", "arial", "liberationsans" },
                ["georgia"] = new[] { "georgia", "timesnewroman", "liberationserif", "freeserif" },
                ["segoeui"] = new[] { "segoeui", "arial", "liberationsans", "dejavusans" },
                ["centurygothic"] = new[] { "centurygothic", "gothic", "arial", "liberationsans" }
            };

        private static string NormalizeKey(string raw)
        {
            if (string.IsNullOrWhiteSpace(raw)) return "";
            string s = raw.Trim();
            if (s.EndsWith(".ttf", StringComparison.OrdinalIgnoreCase) ||
                s.EndsWith(".otf", StringComparison.OrdinalIgnoreCase) ||
                s.EndsWith(".shx", StringComparison.OrdinalIgnoreCase) ||
                s.EndsWith(".ttc", StringComparison.OrdinalIgnoreCase))
            {
                s = Path.GetFileNameWithoutExtension(s);
            }
            var sb = new StringBuilder(s.Length);
            foreach (char ch in s)
            {
                if (char.IsLetterOrDigit(ch))
                    sb.Append(char.ToLowerInvariant(ch));
            }
            return sb.ToString();
        }

        private static bool IsAcceptableFont(TrueTypeFontData parsed, bool requireCyrillic = true)
        {
            if (parsed == null || parsed._charToGid.Count <= 30 || parsed.GetGlyphId('A') == 0)
                return false;
            if (requireCyrillic && parsed.GetGlyphId('\u0410') == 0)
                return false;
            return true;
        }

        public bool SupportsText(string text)
        {
            if (string.IsNullOrEmpty(text)) return true;
            foreach (char ch in text)
            {
                if (char.IsWhiteSpace(ch) || char.IsControl(ch)) continue;
                if (char.IsLetterOrDigit(ch) && GetGlyphId(ch) == 0)
                    return false;
            }
            return true;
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

        private static List<string> CollectSystemFontDirs()
        {
            var dirs = new List<string>();
            // Windows per-user installed fonts (Windows 10/11 — GOST/SPDS/corporate fonts installed without admin!)
            try
            {
                string localApp = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
                if (!string.IsNullOrWhiteSpace(localApp))
                    AddDirIfExists(dirs, Path.Combine(localApp, "Microsoft", "Windows", "Fonts"));
            }
            catch { }
            try { AddDirIfExists(dirs, Environment.GetFolderPath(Environment.SpecialFolder.Fonts)); } catch { }
            // AutoCAD installed font folders on Windows
            try
            {
                string progFiles = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles);
                if (!string.IsNullOrWhiteSpace(progFiles))
                {
                    string adsk = Path.Combine(progFiles, "Autodesk");
                    if (Directory.Exists(adsk))
                    {
                        foreach (var sub in Directory.EnumerateDirectories(adsk, "AutoCAD*"))
                            AddDirIfExists(dirs, Path.Combine(sub, "Fonts"));
                    }
                }
            }
            catch { }
            AddDirIfExists(dirs, "/usr/share/fonts/truetype/liberation");
            AddDirIfExists(dirs, "/usr/share/fonts/truetype/dejavu");
            AddDirIfExists(dirs, "/usr/share/fonts/truetype/freefont");
            AddDirIfExists(dirs, "/usr/share/fonts/truetype/noto");
            AddDirIfExists(dirs, "/usr/share/fonts");
            AddDirIfExists(dirs, "/usr/local/share/fonts");
            try
            {
                string home = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
                if (!string.IsNullOrWhiteSpace(home))
                    AddDirIfExists(dirs, Path.Combine(home, ".local", "share", "fonts"));
            }
            catch { }
            AddDirIfExists(dirs, "/System/Library/Fonts/Supplemental");
            AddDirIfExists(dirs, "/Library/Fonts");
            return dirs;
        }

        private static List<FontCatalogEntry> BuildSystemCatalog()
        {
            var entries = new List<FontCatalogEntry>();
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var dir in CollectSystemFontDirs())
                IndexFontDirRecursive(dir, 0, 3, entries, seen);
            return entries;
        }

        private static void IndexFontDirRecursive(
            string dir, int depth, int maxDepth,
            List<FontCatalogEntry> entries, HashSet<string> seen)
        {
            try
            {
                foreach (var file in Directory.EnumerateFiles(dir, "*.ttf"))
                {
                    string full = Path.GetFullPath(file);
                    if (!seen.Add(full)) continue;
                    string fn = Path.GetFileName(full) ?? "";
                    if (fn.IndexOf("emoji", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        fn.IndexOf("symbol", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        fn.IndexOf("wingding", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        fn.IndexOf("webding", StringComparison.OrdinalIgnoreCase) >= 0 ||
                        fn.IndexOf("math", StringComparison.OrdinalIgnoreCase) >= 0)
                        continue;

                    var entry = TryReadCatalogMetadata(full);
                    if (entry != null)
                        entries.Add(entry);
                }
                if (depth < maxDepth)
                {
                    foreach (var sub in Directory.EnumerateDirectories(dir))
                        IndexFontDirRecursive(sub, depth + 1, maxDepth, entries, seen);
                }
            }
            catch { }
        }

        private static FontCatalogEntry TryReadCatalogMetadata(string fullPath)
        {
            try
            {
                using (var fs = new FileStream(fullPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
                {
                    if (fs.Length < 64) return null;
                    byte[] hdr = new byte[12];
                    if (fs.Read(hdr, 0, 12) < 12) return null;
                    uint sfnt = ReadU32(hdr, 0);
                    if (sfnt != 0x00010000 && sfnt != 0x74727565) return null;

                    ushort numTables = ReadU16(hdr, 4);
                    if (numTables == 0 || numTables > 128) return null;
                    byte[] dirBuf = new byte[numTables * 16];
                    if (fs.Read(dirBuf, 0, dirBuf.Length) < dirBuf.Length) return null;

                    int nameOff = -1, nameLen = 0;
                    int os2Off = -1, os2Len = 0;
                    int headOff = -1, headLen = 0;
                    bool hasCmap = false, hasHmtx = false;
                    for (int i = 0; i < numTables; i++)
                    {
                        int pos = i * 16;
                        string tag = Encoding.ASCII.GetString(dirBuf, pos, 4);
                        int off = (int)ReadU32(dirBuf, pos + 8);
                        int len = (int)ReadU32(dirBuf, pos + 12);
                        if (off <= 0 || len <= 0 || off + (long)len > fs.Length) continue;
                        if (tag == "name") { nameOff = off; nameLen = len; }
                        else if (tag == "OS/2") { os2Off = off; os2Len = len; }
                        else if (tag == "head") { headOff = off; headLen = len; }
                        else if (tag == "cmap") hasCmap = true;
                        else if (tag == "hmtx") hasHmtx = true;
                    }
                    if (!hasCmap || !hasHmtx) return null;

                    string stem = Path.GetFileNameWithoutExtension(fullPath) ?? "";
                    string fam = stem, sub = "", fullName = stem;
                    bool bold = false, italic = false;

                    if (headOff > 0 && headLen >= 46)
                    {
                        fs.Seek(headOff + 44, SeekOrigin.Begin);
                        byte[] mb = new byte[2];
                        if (fs.Read(mb, 0, 2) == 2)
                        {
                            ushort macStyle = ReadU16(mb, 0);
                            bold |= (macStyle & 1) != 0;
                            italic |= (macStyle & 2) != 0;
                        }
                    }
                    if (os2Off > 0 && os2Len >= 64)
                    {
                        fs.Seek(os2Off + 62, SeekOrigin.Begin);
                        byte[] fb = new byte[2];
                        if (fs.Read(fb, 0, 2) == 2)
                        {
                            ushort fsSel = ReadU16(fb, 0);
                            italic |= (fsSel & 0x01) != 0;
                            bold |= (fsSel & 0x20) != 0;
                        }
                    }
                    if (nameOff > 0 && nameLen >= 18 && nameLen <= 512 * 1024)
                    {
                        fs.Seek(nameOff, SeekOrigin.Begin);
                        byte[] nb = new byte[nameLen];
                        if (fs.Read(nb, 0, nameLen) == nameLen)
                        {
                            ParseNameTable(nb, 0, nameLen, out string f1, out string f16, out string s2, out string s17, out string fn4, out _);
                            fam = !string.IsNullOrWhiteSpace(f16) ? f16 : (!string.IsNullOrWhiteSpace(f1) ? f1 : stem);
                            sub = !string.IsNullOrWhiteSpace(s17) ? s17 : (s2 ?? "");
                            fullName = !string.IsNullOrWhiteSpace(fn4) ? fn4 : fam;
                        }
                    }

                    // Filename / subfamily hints when OS/2 bits aren't set on custom CAD TTFs
                    string hint = (sub + " " + stem).ToLowerInvariant();
                    if (!bold && (hint.Contains("bold") || stem.EndsWith("bd", StringComparison.OrdinalIgnoreCase) || stem.EndsWith("bi", StringComparison.OrdinalIgnoreCase)))
                        bold = true;
                    if (!italic && (hint.Contains("italic") || hint.Contains("oblique") || hint.Contains("kursiv") ||
                                    stem.EndsWith("bi", StringComparison.OrdinalIgnoreCase) ||
                                    (stem.EndsWith("i", StringComparison.OrdinalIgnoreCase) && (stem.StartsWith("arial", StringComparison.OrdinalIgnoreCase) || stem.StartsWith("times", StringComparison.OrdinalIgnoreCase) || stem.StartsWith("cour", StringComparison.OrdinalIgnoreCase) || stem.StartsWith("calibri", StringComparison.OrdinalIgnoreCase)))))
                        italic = true;

                    return new FontCatalogEntry
                    {
                        FilePath = fullPath,
                        FileStem = stem,
                        FamilyName = fam,
                        SubfamilyName = sub,
                        FullName = fullName,
                        NormFileStem = NormalizeKey(stem),
                        NormFamily = NormalizeKey(fam),
                        NormFull = NormalizeKey(fullName),
                        IsBold = bold,
                        IsItalic = italic
                    };
                }
            }
            catch
            {
                return null;
            }
        }

        private static TrueTypeFontData TryLoadParsedFileCached(string fullPath, bool requireCyrillic = true)
        {
            if (string.IsNullOrWhiteSpace(fullPath)) return null;
            try
            {
                string key = Path.GetFullPath(fullPath);
                if (ParsedFontCache.TryGetValue(key, out var cached))
                    return IsAcceptableFont(cached, requireCyrillic) ? cached : null;
                if (!File.Exists(key)) return null;
                var bytes = File.ReadAllBytes(key);
                var parsed = Parse(bytes, Path.GetFileNameWithoutExtension(key));
                if (parsed != null)
                {
                    parsed.SourcePath = key;
                    ParsedFontCache[key] = parsed;
                    return IsAcceptableFont(parsed, requireCyrillic) ? parsed : null;
                }
            }
            catch { }
            return null;
        }

        private static TrueTypeFontData TryParseFontFile(string fullPath)
        {
            return TryLoadParsedFileCached(fullPath, requireCyrillic: true);
        }

        public static TrueTypeFontData TryLoadSystemFont()
        {
            return DefaultSystemFont.Value;
        }

        private static TrueTypeFontData TryLoadSystemFontInternal()
        {
            var dirs = CollectSystemFontDirs();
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

        /// <summary>
        /// Resolves the best matching TrueType font for a CAD TextStyle / MText inline override.
        /// Searches drawing-local font directories first, then user & system font catalogs,
        /// honoring exact family/filename matches, Bold/Italic variants, CAD/GOST aliases, and
        /// glyph coverage for the rendered text.
        /// </summary>
        public static TrueTypeFontData ResolveFont(
            string fontFamily,
            string fontFilename,
            bool bold,
            bool italic,
            out bool matchedRequested,
            string sampleText = null)
        {
            matchedRequested = false;
            string reqFamily = (fontFamily ?? "").Trim();
            string reqFile = (fontFilename ?? "").Trim();
            ApplyFileNameStyle(ref reqFile, ref bold, ref italic);
            if (string.IsNullOrEmpty(reqFamily) && string.IsNullOrEmpty(reqFile))
                return TryLoadSystemFont();

            bool needsCyrillic = HasCyrillic(sampleText);
            var extraDirs = _activeExtraFontDirs;
            bool hasExtraDirs = extraDirs != null && extraDirs.Count > 0;
            string cacheKey = $"{reqFamily}|{reqFile}|{(bold ? 1 : 0)}|{(italic ? 1 : 0)}|{(needsCyrillic ? 1 : 0)}";
            if (!hasExtraDirs && ResolvedQueryCache.TryGetValue(cacheKey, out var cachedFont))
            {
                matchedRequested = cachedFont != null && cachedFont != DefaultSystemFont.Value;
                return cachedFont ?? TryLoadSystemFont();
            }

            var scope = _searchCache;
            if (hasExtraDirs && scope != null)
            {
                if (scope.Fonts.TryGetValue(cacheKey, out var hit) && (hit.Key == null || hit.Key.SupportsText(sampleText)))
                {
                    matchedRequested = hit.Value;
                    return hit.Key ?? TryLoadSystemFont();
                }
                var found = SearchFont(extraDirs, scope, reqFamily, reqFile, bold, italic, needsCyrillic, sampleText, out matchedRequested);
                scope.Fonts[cacheKey] = new KeyValuePair<TrueTypeFontData, bool>(found, matchedRequested);
                return found;
            }
            var res = SearchFont(extraDirs, null, reqFamily, reqFile, bold, italic, needsCyrillic, sampleText, out matchedRequested);
            if (!hasExtraDirs && res != null) ResolvedQueryCache[cacheKey] = res;
            return res;
        }

        /// <summary>File names that carry the style, also when a drawing asks for them with the .shx extension.</summary>
        private static readonly Dictionary<string, string> StyledFileNames = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
        {
            ["arialbd"] = "arial|b", ["ariali"] = "arial|i", ["arialbi"] = "arial|bi", ["ariblk"] = "arial|b",
            ["timesbd"] = "times|b", ["timesi"] = "times|i", ["timesbi"] = "times|bi",
            ["courbd"] = "cour|b", ["couri"] = "cour|i", ["courbi"] = "cour|bi",
            ["calibrib"] = "calibri|b", ["calibrii"] = "calibri|i", ["calibriz"] = "calibri|bi",
            ["verdanab"] = "verdana|b", ["verdanai"] = "verdana|i", ["verdanaz"] = "verdana|bi", ["tahomabd"] = "tahoma|b"
        };

        private static void ApplyFileNameStyle(ref string file, ref bool bold, ref bool italic)
        {
            if (file.Length == 0) return;
            string stem;
            try { stem = Path.GetFileNameWithoutExtension(file); }
            catch (ArgumentException) { return; }
            if (!StyledFileNames.TryGetValue(stem, out string spec)) return;
            string style = spec.Substring(spec.IndexOf('|') + 1);
            bold |= style.IndexOf('b') >= 0;
            italic |= style.IndexOf('i') >= 0;
            if (file.EndsWith(".shx", StringComparison.OrdinalIgnoreCase))
                file = spec.Substring(0, spec.IndexOf('|')) + ".shx";
        }

        private static TrueTypeFontData SearchFont(
            List<string> extraDirs,
            SearchCache scope,
            string reqFamily,
            string reqFile,
            bool bold,
            bool italic,
            bool needsCyrillic,
            string sampleText,
            out bool matchedRequested)
        {
            matchedRequested = false;
            bool hasExtraDirs = extraDirs != null && extraDirs.Count > 0;

            // 1. Direct file match in drawing-local / extra directories (e.g. custom corporate TTF next to DWG)
            if (hasExtraDirs)
            {
                if (!string.IsNullOrEmpty(reqFile) && reqFile.EndsWith(".ttf", StringComparison.OrdinalIgnoreCase))
                {
                    string baseFn = Path.GetFileName(reqFile);
                    foreach (var d in extraDirs)
                    {
                        var direct = TryLoadParsedFileCached(Path.Combine(d, baseFn), needsCyrillic);
                        if (direct != null && direct.SupportsText(sampleText))
                        {
                            matchedRequested = true;
                            return direct;
                        }
                    }
                }
                var localEntries = scope?.LocalCatalog;
                if (localEntries == null)
                {
                    localEntries = new List<FontCatalogEntry>();
                    var localSeen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                    foreach (var d in extraDirs)
                        IndexFontDirRecursive(d, 0, 1, localEntries, localSeen);
                    if (scope != null) scope.LocalCatalog = localEntries;
                }
                var localBest = MatchFromCatalog(localEntries, reqFamily, reqFile, bold, italic, needsCyrillic, sampleText, out bool localExact);
                if (localBest != null)
                {
                    matchedRequested = localExact;
                    return localBest;
                }
            }

            // 2. Match against system + user + AutoCAD TrueType catalog
            var sysBest = MatchFromCatalog(SystemCatalog.Value, reqFamily, reqFile, bold, italic, needsCyrillic, sampleText, out bool sysExact);
            if (sysBest != null)
            {
                matchedRequested = sysExact;
                return sysBest;
            }

            return TryLoadSystemFont();
        }

        private static bool HasCyrillic(string text)
        {
            if (string.IsNullOrEmpty(text)) return false;
            foreach (char ch in text)
                if (ch >= '\u0400' && ch <= '\u04FF')
                    return true;
            return false;
        }

        private static TrueTypeFontData MatchFromCatalog(
            List<FontCatalogEntry> catalog,
            string reqFamily,
            string reqFile,
            bool wantBold,
            bool wantItalic,
            bool needsCyrillic,
            string sampleText,
            out bool matchedExact)
        {
            matchedExact = false;
            if (catalog == null || catalog.Count == 0) return null;

            string normFamily = NormalizeKey(reqFamily);
            string normFile = NormalizeKey(reqFile);
            bool isShxFile = !string.IsNullOrEmpty(reqFile) && reqFile.EndsWith(".shx", StringComparison.OrdinalIgnoreCase);

            // Build ordered search keys: exact family, exact filename stem, then alias list
            var primaryKeys = new List<string>();
            if (!string.IsNullOrEmpty(normFamily)) primaryKeys.Add(normFamily);
            if (!string.IsNullOrEmpty(normFile) && !isShxFile && !primaryKeys.Contains(normFile)) primaryKeys.Add(normFile);
            if (isShxFile && !string.IsNullOrEmpty(normFile) && !primaryKeys.Contains(normFile)) primaryKeys.Add(normFile);

            var aliasKeys = new List<string>();
            foreach (var pk in primaryKeys)
            {
                if (FontAliases.TryGetValue(pk, out var al))
                {
                    foreach (var a in al)
                        if (!aliasKeys.Contains(a)) aliasKeys.Add(a);
                }
            }
            // Substring alias detection for common Russian GOST/SPDS font names like "GOST_2.304_A.shx" or "MIPGOST_italic"
            foreach (var pk in primaryKeys)
            {
                if (pk.Contains("gost") || pk.Contains("spds") || pk.Contains("eskd"))
                {
                    foreach (var a in FontAliases["gost"])
                        if (!aliasKeys.Contains(a)) aliasKeys.Add(a);
                }
                else if (pk.Contains("times"))
                {
                    foreach (var a in FontAliases["times"])
                        if (!aliasKeys.Contains(a)) aliasKeys.Add(a);
                }
                else if (pk.Contains("courier") || pk.Contains("consola"))
                {
                    foreach (var a in FontAliases["couriernew"])
                        if (!aliasKeys.Contains(a)) aliasKeys.Add(a);
                }
            }

            // Score all catalog entries
            var scored = new List<(FontCatalogEntry entry, int score, bool exact)>();
            foreach (var e in catalog)
            {
                int bestScore = 0;
                bool isExact = false;

                // Exact file stem match (e.g. "timesbd.ttf" or "gost_a.ttf")
                if (!string.IsNullOrEmpty(normFile) && !isShxFile && e.NormFileStem == normFile)
                {
                    bestScore = Math.Max(bestScore, 1000);
                    isExact = true;
                }
                // Exact family or full name match
                if (!string.IsNullOrEmpty(normFamily))
                {
                    if (e.NormFamily == normFamily || e.NormFull == normFamily)
                    {
                        bestScore = Math.Max(bestScore, 950);
                        isExact = true;
                    }
                    else if (e.NormFamily.StartsWith(normFamily, StringComparison.Ordinal) ||
                             normFamily.StartsWith(e.NormFamily, StringComparison.Ordinal))
                    {
                        if (e.NormFamily.Length >= 4 && normFamily.Length >= 4)
                        {
                            bestScore = Math.Max(bestScore, 750);
                            isExact = true;
                        }
                    }
                }
                // Alias list matches (ordered by priority)
                if (bestScore == 0 && aliasKeys.Count > 0)
                {
                    for (int ai = 0; ai < aliasKeys.Count; ai++)
                    {
                        string ak = aliasKeys[ai];
                        if (e.NormFamily == ak || e.NormFileStem == ak || e.NormFull == ak)
                        {
                            int s = 600 - ai * 20;
                            if (s > bestScore)
                            {
                                bestScore = s;
                                isExact = (ai == 0 && !isShxFile);
                            }
                            break;
                        }
                    }
                }

                if (bestScore <= 0) continue;

                // Style affinity bonus/penalty (Bold & Italic matching)
                if (e.IsBold == wantBold) bestScore += 45;
                else bestScore -= 30;
                if (e.IsItalic == wantItalic) bestScore += 40;
                else bestScore -= 25;

                scored.Add((e, bestScore, isExact));
            }

            if (scored.Count == 0) return null;

            foreach (var cand in scored.OrderByDescending(x => x.score))
            {
                var loaded = TryLoadParsedFileCached(cand.entry.FilePath, needsCyrillic);
                if (loaded != null && (string.IsNullOrEmpty(sampleText) || loaded.SupportsText(sampleText)))
                {
                    matchedExact = cand.exact;
                    return loaded;
                }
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

        /// <summary>
        /// Character with the same drawing meaning that ordinary fonts contain. AutoCAD writes the diameter sign
        /// as U+2205 or U+2300, which are missing in most text fonts.
        /// </summary>
        internal static char SameLookingChar(char ch)
        {
            switch (ch)
            {
                case '\u2205': case '\u2300': return '\u00D8';
                case '\u2212': case '\u2010': case '\u2011': return '-';
                case '\u00A0': case '\u2007': case '\u2009': case '\u202F': return ' ';
                default: return ch;
            }
        }

        /// <summary>The text with missing characters replaced as in <see cref="GetGlyphId"/>.</summary>
        internal string Displayable(string text)
        {
            StringBuilder sb = null;
            for (int i = 0; i < text.Length; i++)
            {
                char ch = text[i], same = SameLookingChar(ch);
                if (same == ch || _charToGid.ContainsKey(ch)) continue;
                if (sb == null) sb = new StringBuilder(text);
                sb[i] = same;
            }
            return sb == null ? text : sb.ToString();
        }

        public ushort GetGlyphId(char ch)
        {
            if (_charToGid.TryGetValue(ch, out ushort gid)) return gid;
            char same = SameLookingChar(ch);
            return same != ch && _charToGid.TryGetValue(same, out gid) ? gid : (ushort)0;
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

        private static void ParseNameTable(
            byte[] b, int nameOff, int nameLen,
            out string fam1, out string fam16,
            out string sub2, out string sub17,
            out string full4, out string ps6)
        {
            fam1 = fam16 = sub2 = sub17 = full4 = ps6 = null;
            if (nameLen < 6 || nameOff + nameLen > b.Length) return;
            ushort count = ReadU16(b, nameOff + 2);
            ushort strStorageOff = ReadU16(b, nameOff + 4);
            int storageBase = nameOff + strStorageOff;

            for (int i = 0; i < count; i++)
            {
                int rec = nameOff + 6 + i * 12;
                if (rec + 12 > nameOff + nameLen) break;
                ushort plat = ReadU16(b, rec);
                ushort enc = ReadU16(b, rec + 2);
                ushort lang = ReadU16(b, rec + 4);
                ushort nameId = ReadU16(b, rec + 6);
                ushort len = ReadU16(b, rec + 8);
                ushort off = ReadU16(b, rec + 10);
                if (nameId != 1 && nameId != 2 && nameId != 4 && nameId != 6 && nameId != 16 && nameId != 17)
                    continue;
                int sOff = storageBase + off;
                if (sOff < nameOff || sOff + len > nameOff + nameLen || len == 0) continue;

                string val = null;
                bool preferred = false;
                if (plat == 3 && (enc == 1 || enc == 10))
                {
                    val = Encoding.BigEndianUnicode.GetString(b, sOff, len);
                    preferred = (lang == 0x0409); // en-US preferred
                }
                else if (plat == 1 && enc == 0)
                {
                    val = Encoding.ASCII.GetString(b, sOff, len);
                }
                if (string.IsNullOrWhiteSpace(val)) continue;
                val = val.Trim('\0', ' ');

                switch (nameId)
                {
                    case 1: if (fam1 == null || preferred) fam1 = val; break;
                    case 2: if (sub2 == null || preferred) sub2 = val; break;
                    case 4: if (full4 == null || preferred) full4 = val; break;
                    case 6: if (ps6 == null || preferred) ps6 = val; break;
                    case 16: if (fam16 == null || preferred) fam16 = val; break;
                    case 17: if (sub17 == null || preferred) sub17 = val; break;
                }
            }
        }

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
                FamilyName = fallbackName ?? "Font",
                FullName = fallbackName ?? "Font",
                PostScriptName = "AiDwg" + RegexSafeName(fallbackName)
            };

            int headOff = tables["head"].offset;
            f.UnitsPerEm = Math.Max(64, (int)ReadU16(b, headOff + 18));
            f.XMin = ReadS16(b, headOff + 36);
            f.YMin = ReadS16(b, headOff + 38);
            f.XMax = ReadS16(b, headOff + 40);
            f.YMax = ReadS16(b, headOff + 42);
            if (tables["head"].length >= 46)
            {
                ushort macStyle = ReadU16(b, headOff + 44);
                f.IsBold |= (macStyle & 1) != 0;
                f.IsItalic |= (macStyle & 2) != 0;
            }
            f.CapHeight = (short)Math.Round(f.UnitsPerEm * 0.72);
            bool hasOs2CapHeight = false;

            if (tables.TryGetValue("OS/2", out var os2Tab) && os2Tab.length >= 64)
            {
                ushort os2Ver = ReadU16(b, os2Tab.offset);
                ushort fsSel = ReadU16(b, os2Tab.offset + 62);
                f.IsItalic |= (fsSel & 0x01) != 0;
                f.IsBold |= (fsSel & 0x20) != 0;
                if (os2Ver >= 2 && os2Tab.length >= 90)
                {
                    short sCap = ReadS16(b, os2Tab.offset + 88);
                    if (sCap > f.UnitsPerEm * 0.35 && sCap < f.UnitsPerEm * 1.1)
                    {
                        f.CapHeight = sCap;
                        hasOs2CapHeight = true;
                    }
                }
            }

            if (tables.TryGetValue("name", out var nameTab))
            {
                ParseNameTable(b, nameTab.offset, nameTab.length,
                    out string f1, out string f16, out string s2, out string s17, out string fn4, out string ps6);
                if (!string.IsNullOrWhiteSpace(f16)) f.FamilyName = f16;
                else if (!string.IsNullOrWhiteSpace(f1)) f.FamilyName = f1;
                f.SubfamilyName = !string.IsNullOrWhiteSpace(s17) ? s17 : (s2 ?? "");
                if (!string.IsNullOrWhiteSpace(fn4)) f.FullName = fn4;
                if (!string.IsNullOrWhiteSpace(ps6)) f.PostScriptName = "AiDwg" + RegexSafeName(ps6);
            }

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

            // When OS/2 version < 2 lacks sCapHeight (e.g. ISOCPEUR / isocpeui.ttf / legacy CAD TTFs),
            // measure the actual capital letter 'H' (fallback 'X'/'M') yMax from loca+glyf to match AutoCAD's exact em-size.
            if (!hasOs2CapHeight)
            {
                short measuredCap = 0;
                if (headOff + 52 <= b.Length &&
                    tables.TryGetValue("loca", out var locaTab) &&
                    tables.TryGetValue("glyf", out var glyfTab))
                {
                    short indexToLocFormat = ReadS16(b, headOff + 50);
                    foreach (char capCh in new[] { 'H', 'X', 'M', 'I' })
                    {
                        if (!f._charToGid.TryGetValue(capCh, out ushort gid)) continue;
                        int gStart = -1, gEnd = -1;
                        if (indexToLocFormat == 0)
                        {
                            int p0 = locaTab.offset + gid * 2;
                            if (p0 + 4 <= b.Length && (gid + 1) * 2 <= locaTab.length)
                            {
                                gStart = ReadU16(b, p0) * 2;
                                gEnd = ReadU16(b, p0 + 2) * 2;
                            }
                        }
                        else if (indexToLocFormat == 1)
                        {
                            int p0 = locaTab.offset + gid * 4;
                            if (p0 + 8 <= b.Length && (gid + 1) * 4 <= locaTab.length)
                            {
                                gStart = (int)ReadU32(b, p0);
                                gEnd = (int)ReadU32(b, p0 + 4);
                            }
                        }
                        if (gStart >= 0 && gEnd > gStart && glyfTab.offset + gStart + 10 <= b.Length)
                        {
                            short yMax = ReadS16(b, glyfTab.offset + gStart + 8);
                            if (yMax > f.UnitsPerEm * 0.35 && yMax < f.UnitsPerEm * 1.1)
                            {
                                measuredCap = yMax;
                                break;
                            }
                        }
                    }
                }
                if (measuredCap > 0)
                    f.CapHeight = measuredCap;
                else if (f.Ascender > f.UnitsPerEm * 0.45 && f.Ascender < f.UnitsPerEm * 0.90)
                    f.CapHeight = f.Ascender;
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
    /// exact GOST 2.301 page sizes in points, FlateDecode compression, and multi-font embedded TrueType support.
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

        internal sealed class PdfFontSlot
        {
            public string ResourceTag;
            public TrueTypeFontData FontData;
            public readonly Dictionary<ushort, char> UsedGids = new Dictionary<ushort, char>();

            public ushort EncodeChar(char ch)
            {
                var f = FontData;
                if (f == null) return 0;
                ushort gid = f.GetGlyphId(ch);
                if (gid == 0 && ch != ' ')
                    gid = f.GetGlyphId('?');
                if (gid != 0 && !UsedGids.ContainsKey(gid))
                    UsedGids[gid] = ch;
                return gid;
            }
        }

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
        private readonly List<PdfFontSlot> _fontSlots = new List<PdfFontSlot>();
        private readonly Dictionary<string, PdfFontSlot> _fontSlotsByKey =
            new Dictionary<string, PdfFontSlot>(StringComparer.OrdinalIgnoreCase);

        public TrueTypeFontData Font => TrueTypeFontData.TryLoadSystemFont();
        public string DocumentTitle { get; set; }
        public int PageCount => _pages.Count;
        public int EmbeddedFontCount => _fontSlots.Count(s => s.FontData != null && s.FontData.RawBytes != null);

        public PdfFontSlot EnsureDefaultFontSlot()
        {
            return RegisterFont(Font);
        }

        public PdfFontSlot RegisterFont(TrueTypeFontData fontData)
        {
            string key = fontData != null
                ? (!string.IsNullOrEmpty(fontData.SourcePath) ? fontData.SourcePath : fontData.PostScriptName)
                : "__fallback_helvetica__";
            if (_fontSlotsByKey.TryGetValue(key, out var existing))
                return existing;

            var slot = new PdfFontSlot
            {
                ResourceTag = $"F{_fontSlots.Count + 1}",
                FontData = fontData
            };
            _fontSlots.Add(slot);
            _fontSlotsByKey[key] = slot;
            return slot;
        }

        public PdfFontSlot ResolveAndRegisterFont(TextRenderStyle? style, string text)
        {
            const int MaxCompactFontBytes = 4 * 1024 * 1024;
            TrueTypeFontData PickCompactIfMegaFont(TrueTypeFontData candidate, bool bold, bool italic)
            {
                if (candidate == null || candidate.RawBytes == null || candidate.RawBytes.Length <= MaxCompactFontBytes)
                    return candidate;
                var compact = TrueTypeFontData.ResolveFont("Arial", "arial.ttf", bold, italic, out _, text);
                if (compact != null && compact.RawBytes != null && compact.RawBytes.Length <= MaxCompactFontBytes && compact.SupportsText(text))
                    return compact;
                var sysDef = Font;
                if (sysDef != null && sysDef.RawBytes != null && sysDef.RawBytes.Length <= MaxCompactFontBytes && sysDef.SupportsText(text))
                    return sysDef;
                return candidate;
            }

            if (style.HasValue && (!string.IsNullOrWhiteSpace(style.Value.FontFamily) || !string.IsNullOrWhiteSpace(style.Value.FontFilename)))
            {
                var resolved = TrueTypeFontData.ResolveFont(
                    style.Value.FontFamily,
                    style.Value.FontFilename,
                    style.Value.Bold,
                    style.Value.Italic,
                    out _,
                    text);
                if (resolved != null)
                    return RegisterFont(PickCompactIfMegaFont(resolved, style.Value.Bold, style.Value.Italic));
            }
            else if (style.HasValue && (style.Value.Bold || style.Value.Italic))
            {
                var def = Font;
                if (def != null && (!string.IsNullOrWhiteSpace(def.FamilyName)))
                {
                    var styled = TrueTypeFontData.ResolveFont(def.FamilyName, null, style.Value.Bold, style.Value.Italic, out _, text);
                    if (styled != null)
                        return RegisterFont(PickCompactIfMegaFont(styled, style.Value.Bold, style.Value.Italic));
                }
            }
            return EnsureDefaultFontSlot();
        }

        private readonly Dictionary<byte, string> _alphaGsTags = new Dictionary<byte, string>();

        public string RegisterAlphaState(byte alpha)
        {
            if (alpha >= 255) return null;
            if (!_alphaGsTags.TryGetValue(alpha, out string tag))
            {
                tag = $"GSa{alpha}";
                _alphaGsTags[alpha] = tag;
            }
            return tag;
        }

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
            return EnsureDefaultFontSlot().EncodeChar(ch);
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
            if (_fontSlots.Count == 0)
                EnsureDefaultFontSlot();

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
                // Next: All registered Font objects (1..N embedded TrueType fonts)
                // Next: Raster Image XObjects
                // Next: ExtGState alpha objects
                // Next: Page & Content objects
                int nextId = 3;
                var layerObjIds = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
                foreach (var kv in _layerResourceTags)
                    layerObjIds[kv.Key] = nextId++;

                var fontObjIdTuples = new List<(PdfFontSlot slot, bool hasTtf, int fontObjId, int cidFontId, int fontDescId, int fontFileId, int toUnicodeId)>(_fontSlots.Count);
                foreach (var slot in _fontSlots)
                {
                    bool hasTtf = slot.FontData != null && slot.FontData.RawBytes != null;
                    int fontObjId = nextId++;
                    int cidFontId = hasTtf ? nextId++ : 0;
                    int fontDescId = hasTtf ? nextId++ : 0;
                    int fontFileId = hasTtf ? nextId++ : 0;
                    int toUnicodeId = hasTtf ? nextId++ : 0;
                    fontObjIdTuples.Add((slot, hasTtf, fontObjId, cidFontId, fontDescId, fontFileId, toUnicodeId));
                }

                var imageObjIds = new Dictionary<string, int>(StringComparer.OrdinalIgnoreCase);
                foreach (var kv in _imageResources)
                    imageObjIds[kv.Value.ResourceTag] = nextId++;

                var alphaGsObjIds = new Dictionary<byte, int>();
                foreach (var kv in _alphaGsTags.OrderBy(k => k.Key))
                    alphaGsObjIds[kv.Key] = nextId++;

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

                // Font objects (all embedded TrueType fonts used across the drawing)
                foreach (var ft in fontObjIdTuples)
                {
                    if (ft.hasTtf)
                    {
                        var f = ft.slot.FontData;
                        string psUnique = $"{f.PostScriptName}_{ft.slot.ResourceTag}";
                        // Type0 root font
                        BeginObj(ft.fontObjId);
                        WriteAscii($"<< /Type /Font /Subtype /Type0 /BaseFont /{psUnique} /Encoding /Identity-H /DescendantFonts [ {ft.cidFontId} 0 R ] /ToUnicode {ft.toUnicodeId} 0 R >>");
                        EndObj();

                        // CIDFontType2
                        BeginObj(ft.cidFontId);
                        var wSb = new StringBuilder();
                        foreach (ushort gid in ft.slot.UsedGids.Keys.OrderBy(k => k))
                            wSb.Append(gid).Append(" [").Append(f.GetPdfWidth1000(gid)).Append("] ");
                        WriteAscii($"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /{psUnique} /CIDSystemInfo << /Registry (Adobe) /Ordering (Identity) /Supplement 0 >> /FontDescriptor {ft.fontDescId} 0 R /DW 600 /W [ {wSb}] /CIDToGIDMap /Identity >>");
                        EndObj();

                        // FontDescriptor
                        int descFlags = 32 | (f.IsItalic ? 64 : 0);
                        int italicAng = f.IsItalic ? -12 : 0;
                        int stemV = f.IsBold ? 120 : 80;
                        BeginObj(ft.fontDescId);
                        WriteAscii($"<< /Type /FontDescriptor /FontName /{psUnique} /Flags {descFlags} /FontBBox [ {f.Scale1000(f.XMin)} {f.Scale1000(f.YMin)} {f.Scale1000(f.XMax)} {f.Scale1000(f.YMax)} ] /ItalicAngle {italicAng} /Ascent {f.Scale1000(f.Ascender)} /Descent {f.Scale1000(f.Descender)} /CapHeight {f.Scale1000(f.CapHeight)} /StemV {stemV} /FontFile2 {ft.fontFileId} 0 R >>");
                        EndObj();

                        // Embedded TrueType FontFile2
                        BeginObj(ft.fontFileId);
                        WriteStreamObj($"/Length1 {f.RawBytes.Length}", f.RawBytes, compress: true);

                        // /ToUnicode CMap for 100% accurate Cyrillic text extraction & search
                        BeginObj(ft.toUnicodeId);
                        byte[] cmapBytes = Encoding.ASCII.GetBytes(BuildToUnicodeCMap(ft.slot.UsedGids));
                        WriteStreamObj("", cmapBytes, compress: true);
                    }
                    else
                    {
                        BeginObj(ft.fontObjId);
                        WriteAscii("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>");
                        EndObj();
                    }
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

                // ExtGState alpha dictionaries (/ca fill alpha, /CA stroke alpha)
                foreach (var kv in alphaGsObjIds)
                {
                    BeginObj(kv.Value);
                    string op = (kv.Key / 255.0).ToString("0.###", CultureInfo.InvariantCulture);
                    WriteAscii($"<< /Type /ExtGState /ca {op} /CA {op} >>");
                    EndObj();
                }

                // Shared /Font, /Properties (OCG layers), /XObject (raster images), and /ExtGState dictionaries
                var fontDictSb = new StringBuilder("<< ");
                foreach (var ft in fontObjIdTuples)
                    fontDictSb.Append('/').Append(ft.slot.ResourceTag).Append(' ').Append(ft.fontObjId).Append(" 0 R ");
                fontDictSb.Append(">>");
                string fontDict = fontDictSb.ToString();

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
                string extGsDict = "";
                if (alphaGsObjIds.Count > 0)
                {
                    var gSb = new StringBuilder(" /ExtGState << ");
                    foreach (var kv in alphaGsObjIds)
                        gSb.Append('/').Append(_alphaGsTags[kv.Key]).Append(' ').Append(kv.Value).Append(" 0 R ");
                    gSb.Append(">>");
                    extGsDict = gSb.ToString();
                }

                // Pages & Content streams
                for (int i = 0; i < _pages.Count; i++)
                {
                    var pg = _pages[i];
                    BeginObj(pageObjIds[i]);
                    string wStr = pg.WidthPt.ToString("0.###", CultureInfo.InvariantCulture);
                    string hStr = pg.HeightPt.ToString("0.###", CultureInfo.InvariantCulture);
                    WriteAscii($"<< /Type /Page /Parent 2 0 R /MediaBox [ 0 0 {wStr} {hStr} ] /Resources << /Font {fontDict}{propsDict}{xobjDict}{extGsDict} >> /Contents {contentObjIds[i]} 0 R >>");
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
        private readonly double _cameraOriginX;
        private readonly double _cameraOriginY;
        private readonly double _centerPtX;
        private readonly double _centerPtY;
        private readonly double _unitsPerMm;
        private readonly StringBuilder _stream = new StringBuilder(32768);

        private bool _inLayerBdc;
        private int _clipDepth;
        private readonly bool _hasRotationWrapper;
        private readonly int _contentRotationDeg;

        public Box2D ViewBounds => _viewBounds;
        public double UnitsPerMm => _unitsPerMm;
        public double CurveTolerance => 0.01 * MmToPt / Math.Max(1e-300, _scaleToPt);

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

            double worldW = Math.Max(1e-6, viewBounds.Width);
            double worldH = Math.Max(1e-6, viewBounds.Height);
            double sx = _widthPt / worldW;
            double sy = _heightPt / worldH;
            _scaleToPt = Math.Min(sx, sy);
            // Double-precision camera origin shift at view center preserves sub-mm accuracy at geodetic coords (> 10^9).
            _cameraOriginX = viewBounds.MinX + worldW * 0.5;
            _cameraOriginY = viewBounds.MinY + worldH * 0.5;
            _centerPtX = _widthPt * 0.5;
            _centerPtY = _heightPt * 0.5;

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
            // PDF coordinate system is Y-up, matching CAD; subtract double camera origin before scaling!
            double x = _centerPtX + (world.X - _cameraOriginX) * _scaleToPt;
            double y = _centerPtY + (world.Y - _cameraOriginY) * _scaleToPt;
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

            string gsTag = color.A < 255 ? _docBuilder.RegisterAlphaState(color.A) : null;
            if (gsTag != null) _stream.AppendLine($"q /{gsTag} gs");

            double lwPt = Math.Max(0.18, Math.Min(6.0, lineWeightMm * MmToPt));
            _stream.AppendLine($"{F(color.R / 255.0)} {F(color.G / 255.0)} {F(color.B / 255.0)} RG");
            _stream.AppendLine($"{F(lwPt)} w");

            // A pattern shorter than 0.15 mm on paper is a solid line for any printer.
            if (dashPatternWorld != null && dashPatternWorld.Length >= 2 && dashPatternWorld.Sum(q => Math.Abs(q)) * _scaleToPt > 0.4)
            {
                var dParts = new string[dashPatternWorld.Length];
                for (int i = 0; i < dashPatternWorld.Length; i++)
                    dParts[i] = F(Math.Abs(dashPatternWorld[i]) * _scaleToPt);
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
            if (gsTag != null) _stream.AppendLine("Q");
        }

        public void FillPolygon(
            IList<XY> outerWorldRing,
            IList<IList<XY>> innerHolesWorld,
            RgbColor fillColor)
        {
            if (outerWorldRing == null || outerWorldRing.Count < 3) return;

            string gsTag = fillColor.A < 255 ? _docBuilder.RegisterAlphaState(fillColor.A) : null;
            if (gsTag != null) _stream.AppendLine($"q /{gsTag} gs");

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
            if (gsTag != null) _stream.AppendLine("Q");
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
            bool backgroundMask = false,
            TextRenderStyle? textStyle = null)
        {
            if (string.IsNullOrWhiteSpace(text)) return;
            double capPt = worldCapHeight * _scaleToPt;
            if (capPt < 0.01) return;

            if (ShxFont.TryDrawText(this, text, worldAnchor, worldCapHeight, rotationRad, color, attachment, widthFactor, backgroundMask, textStyle))
                return;

            var slot = _docBuilder.ResolveAndRegisterFont(textStyle, text);
            double capRatio = slot.FontData != null ? slot.FontData.CapToEmRatio : TextMetrics.CapToEmRatio;

            // Exact TrueType font em-size from this font's OS/2 sCapHeight metric ratio
            double fontSizePt = capPt * capRatio;
            double wf = Math.Max(0.10, Math.Min(5.0, widthFactor > 0.05 ? widthFactor : TextMetrics.DefaultWidthFactor));
            var anchorPt = ToPdfPt(worldAnchor);

            var lines = text.Replace("\r\n", "\n").Replace("\r", "\n").Split('\n');
            double lsFactor = (textStyle.HasValue && textStyle.Value.LineSpacingFactor > 0.25)
                ? textStyle.Value.LineSpacingFactor
                : TextMetrics.DefaultLineSpacing;
            double lineStepPt = capPt * lsFactor;
            double totalBlockHeightPt = capPt + Math.Max(0, lines.Length - 1) * lineStepPt;

            double cos = Math.Cos(rotationRad);
            double sin = Math.Sin(rotationRad);

            // Compute oblique/italic slant shear: honor explicit CAD ObliqueAngleRad,
            // or synthesize italic slant when Italic is requested and resolved TTF is upright.
            double shear = 0.0;
            if (textStyle.HasValue)
            {
                double obRad = textStyle.Value.ObliqueAngleRad;
                if (Math.Abs(obRad) > 1e-4)
                {
                    double clampedOb = Math.Max(-1.05, Math.Min(1.05, obRad));
                    shear = Math.Max(-0.85, Math.Min(0.85, Math.Tan(clampedOb)));
                }
                else if (textStyle.Value.Italic && (slot.FontData == null || !slot.FontData.IsItalic))
                {
                    shear = 0.2126; // ~12 deg synthetic italic
                }
            }

            string gsTag = color.A < 255 ? _docBuilder.RegisterAlphaState(color.A) : null;

            double trk = (textStyle.HasValue && textStyle.Value.Tracking > 0.05)
                ? Math.Max(0.5, Math.Min(2.5, textStyle.Value.Tracking))
                : 1.0;

            for (int li = 0; li < lines.Length; li++)
            {
                string line = lines[li];
                if (string.IsNullOrWhiteSpace(line)) continue;

                double unscaledLinePt = MeasureLinePt(line, fontSizePt, slot.FontData);
                double lineWidthPt = unscaledLinePt * wf * trk;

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

                double a = cos * wf;
                double b = sin * wf;
                double c = -sin + shear * cos;
                double d = cos + shear * sin;

                if (gsTag != null) _stream.AppendLine($"q /{gsTag} gs");
                _stream.AppendLine("BT");
                _stream.AppendLine($"{F(color.R / 255.0)} {F(color.G / 255.0)} {F(color.B / 255.0)} rg");
                _stream.AppendLine($"/{slot.ResourceTag} {F(fontSizePt)} Tf");
                _stream.AppendLine($"{F(a)} {F(b)} {F(c)} {F(d)} {F(tx)} {F(ty)} Tm");
                bool emitTc = Math.Abs(trk - 1.0) > 1e-3 && line.Length > 0;
                if (emitTc)
                {
                    double tcPt = (trk - 1.0) * (unscaledLinePt / line.Length);
                    _stream.AppendLine($"{F(tcPt)} Tc");
                }
                _stream.Append(EncodePdfStringLiteral(line, slot)).AppendLine(" Tj");
                if (emitTc)
                {
                    _stream.AppendLine("0 Tc");
                }
                _stream.AppendLine("ET");
                if (gsTag != null) _stream.AppendLine("Q");
            }
        }

        private double MeasureLinePt(string line, double fontSizePt, TrueTypeFontData fontData = null)
        {
            var f = fontData ?? _docBuilder.Font;
            if (f == null) return line.Length * fontSizePt * 0.52;
            double sum1000 = 0;
            foreach (char ch in line)
            {
                ushort gid = f.GetGlyphId(ch);
                if (gid == 0 && ch != ' ')
                    gid = f.GetGlyphId('?');
                sum1000 += f.GetPdfWidth1000(gid);
            }
            return sum1000 * fontSizePt / 1000.0;
        }

        private string EncodePdfStringLiteral(string line, PdfDocumentBuilder.PdfFontSlot slot = null)
        {
            var activeSlot = slot ?? _docBuilder.EnsureDefaultFontSlot();
            if (activeSlot?.FontData != null)
            {
                var sb = new StringBuilder(line.Length * 4 + 2);
                sb.Append('<');
                foreach (char ch in line)
                {
                    ushort gid = activeSlot.EncodeChar(ch);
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

            var stampSlot = _docBuilder.EnsureDefaultFontSlot();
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
            double mainW = MeasureLinePt(mainText, mainFs, stampSlot.FontData);
            if (mainW > stampW - 10.0 && mainW > 1.0)
            {
                mainFs *= (stampW - 10.0) / mainW;
                mainW = MeasureLinePt(mainText, mainFs, stampSlot.FontData);
            }
            double tx = x0 + (stampW - mainW) * 0.5;
            double ty = string.IsNullOrWhiteSpace(subText)
                ? y0 + (stampH - mainFs * 0.75) * 0.5
                : y0 + stampH - mainFs - 7.5;

            _stream.AppendLine("BT");
            _stream.AppendLine($"{F(r)} {F(g)} {F(b)} rg");
            _stream.AppendLine($"/{stampSlot.ResourceTag} {F(mainFs)} Tf");
            _stream.AppendLine($"1 0 0 1 {F(tx)} {F(ty)} Tm");
            _stream.Append(EncodePdfStringLiteral(mainText, stampSlot)).AppendLine(" Tj");
            _stream.AppendLine("ET");

            if (!string.IsNullOrWhiteSpace(subText))
            {
                double subFs = 7.5;
                double subW = MeasureLinePt(subText, subFs, stampSlot.FontData);
                if (subW > stampW - 10.0 && subW > 1.0)
                {
                    subFs *= (stampW - 10.0) / subW;
                    subW = MeasureLinePt(subText, subFs, stampSlot.FontData);
                }
                double sx = x0 + (stampW - subW) * 0.5;
                double sy = y0 + 6.0;
                _stream.AppendLine("BT");
                _stream.AppendLine($"{F(r)} {F(g)} {F(b)} rg");
                _stream.AppendLine($"/{stampSlot.ResourceTag} {F(subFs)} Tf");
                _stream.AppendLine($"1 0 0 1 {F(sx)} {F(sy)} Tm");
                _stream.Append(EncodePdfStringLiteral(subText, stampSlot)).AppendLine(" Tj");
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
