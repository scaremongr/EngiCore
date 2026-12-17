using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// Declarative engineering drawing profile (INT04) extracted from hardcoded GOST/SPDS defaults:
    /// margins, layer names, title block prefix, scale list, paper formats, hatch presets,
    /// and explicit aliases between canonical stamp fields and legacy input/DWG attribute tags.
    /// </summary>
    internal sealed class DrawingStandardProfile
    {
        public string ProfileId { get; set; } = "gost_spds_2020";
        public string OrganizationName { get; set; } = "";
        public double MarginLeftMm { get; set; } = 20.0;
        public double MarginRightMm { get; set; } = 5.0;
        public double MarginTopMm { get; set; } = 5.0;
        public double MarginBottomMm { get; set; } = 5.0;

        public string StampThickLayer { get; set; } = "СПДС_Штамп";
        public string StampThinLayer { get; set; } = "СПДС_Штамп_Тонкие";
        public string ViewportLayer { get; set; } = "СПДС_ВидовыеЭкраны";
        public string TableLayer { get; set; } = "СПДС_Таблицы";

        public string TextStyleName { get; set; } = "GOST_2304";
        public string TitleBlockNamePrefix { get; set; } = "Штамп_ГОСТ_Форма_";
        public string FormatCaptionPrefix { get; set; } = "Формат ";
        public bool TranslateFormatCyrillicA { get; set; } = true;

        public List<double> StandardScales { get; } = new List<double>();
        public Dictionary<string, PaperSizeMm> PaperFormats { get; } = new Dictionary<string, PaperSizeMm>(StringComparer.OrdinalIgnoreCase);
        public Dictionary<string, string> HatchPresets { get; } = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

        /// <summary>
        /// Maps canonical field ID (e.g. "document_code") -> ordered input JSON aliases + DWG attribute tag.
        /// </summary>
        public Dictionary<string, List<string>> StampFieldAliases { get; } = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);

        /// <summary>
        /// Maps canonical field ID (e.g. "document_code") -> DWG block attribute tag (e.g. "ШИФР").
        /// </summary>
        public Dictionary<string, string> CanonicalToDwgTag { get; } = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

        public static DrawingStandardProfile CreateGostSpdsDefault()
        {
            var p = new DrawingStandardProfile();
            p.StandardScales.AddRange(new[] { 1.0, 2.0, 5.0, 10.0, 20.0, 25.0, 50.0, 100.0, 200.0, 500.0, 1000.0 });

            p.PaperFormats["A4"] = new PaperSizeMm { FormatName = "A4", WidthMm = 210, HeightMm = 297, IsLandscape = false };
            p.PaperFormats["A3"] = new PaperSizeMm { FormatName = "A3", WidthMm = 420, HeightMm = 297, IsLandscape = true };
            p.PaperFormats["A2"] = new PaperSizeMm { FormatName = "A2", WidthMm = 594, HeightMm = 420, IsLandscape = true };
            p.PaperFormats["A1"] = new PaperSizeMm { FormatName = "A1", WidthMm = 841, HeightMm = 594, IsLandscape = true };
            p.PaperFormats["A0"] = new PaperSizeMm { FormatName = "A0", WidthMm = 1189, HeightMm = 841, IsLandscape = true };

            p.HatchPresets["concrete"] = "AR-CONC";
            p.HatchPresets["reinforced_concrete"] = "ANSI31";
            p.HatchPresets["brick"] = "ANSI31";
            p.HatchPresets["metal"] = "ANSI31";
            p.HatchPresets["insulation"] = "HONEY";
            p.HatchPresets["earth"] = "EARTH";

            void AddField(string canonical, string dwgTag, params string[] aliases)
            {
                p.CanonicalToDwgTag[canonical] = dwgTag;
                var list = new List<string> { canonical };
                foreach (string a in aliases)
                {
                    if (!list.Contains(a, StringComparer.OrdinalIgnoreCase))
                        list.Add(a);
                }
                if (!list.Contains(dwgTag, StringComparer.OrdinalIgnoreCase))
                    list.Add(dwgTag);
                p.StampFieldAliases[canonical] = list;
            }

            AddField("document_code", "ШИФР", "code", "cipher", "шифр");
            AddField("project_name", "ОБЪЕКТ", "project_name", "object_name", "объект");
            AddField("building_name", "ЗДАНИЕ", "building_name", "complex_name", "здание", "name_top");
            AddField("drawing_title", "НАИМ", "drawing_title", "title", "name_bottom", "наименование");
            AddField("stage", "СТАДИЯ", "stage", "стадия");
            AddField("sheet_number", "ЛИСТ", "sheet", "sheet_number", "лист");
            AddField("total_sheets", "ЛИСТОВ", "total_sheets", "sheets_total", "листов");
            AddField("organization", "ОРГАНИЗАЦИЯ", "organization", "company", "организация");
            AddField("developer", "РАЗРАБ", "developer", "author", "разраб");
            AddField("checker", "ПРОВ", "checker", "checked_by", "пров");
            AddField("chief_engineer", "ГИП", "gip", "chief_engineer", "гип");
            AddField("norm_control", "НКОНТР", "norm_control", "n_kontr", "нконтр");
            AddField("issue_date", "ДАТА", "issue_date", "date", "дата");

            return p;
        }

        public static DrawingStandardProfile FromJson(JObject obj, DrawingStandardProfile baseProfile = null)
        {
            var p = baseProfile ?? CreateGostSpdsDefault();
            if (obj == null) return p;

            if (!string.IsNullOrWhiteSpace(obj.Value<string>("profile_id")))
                p.ProfileId = obj.Value<string>("profile_id").Trim();
            if (obj["organization_name"] != null && obj["organization_name"].Type == JTokenType.String)
                p.OrganizationName = obj.Value<string>("organization_name").Trim();

            if (obj["margins_mm"] is JObject m)
            {
                if (m["left"] != null) p.MarginLeftMm = m.Value<double>("left");
                if (m["right"] != null) p.MarginRightMm = m.Value<double>("right");
                if (m["top"] != null) p.MarginTopMm = m.Value<double>("top");
                if (m["bottom"] != null) p.MarginBottomMm = m.Value<double>("bottom");
            }

            if (obj["layers"] is JObject lyrs)
            {
                if (!string.IsNullOrWhiteSpace(lyrs.Value<string>("stamp_thick")))
                    p.StampThickLayer = lyrs.Value<string>("stamp_thick").Trim();
                if (!string.IsNullOrWhiteSpace(lyrs.Value<string>("stamp_thin")))
                    p.StampThinLayer = lyrs.Value<string>("stamp_thin").Trim();
                if (!string.IsNullOrWhiteSpace(lyrs.Value<string>("viewport")))
                    p.ViewportLayer = lyrs.Value<string>("viewport").Trim();
                if (!string.IsNullOrWhiteSpace(lyrs.Value<string>("table")))
                    p.TableLayer = lyrs.Value<string>("table").Trim();
            }

            if (!string.IsNullOrWhiteSpace(obj.Value<string>("text_style")))
                p.TextStyleName = obj.Value<string>("text_style").Trim();
            if (!string.IsNullOrWhiteSpace(obj.Value<string>("title_block_prefix")))
                p.TitleBlockNamePrefix = obj.Value<string>("title_block_prefix").Trim();
            if (obj["format_caption_prefix"] != null && obj["format_caption_prefix"].Type == JTokenType.String)
                p.FormatCaptionPrefix = obj.Value<string>("format_caption_prefix");
            if (obj["translate_format_cyrillic_a"] != null)
                p.TranslateFormatCyrillicA = obj.Value<bool>("translate_format_cyrillic_a");

            if (obj["scales"] is JArray scalesArr && scalesArr.Count > 0)
            {
                p.StandardScales.Clear();
                foreach (var tok in scalesArr)
                {
                    if (double.TryParse(tok.ToString().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double s) && s > 0)
                        p.StandardScales.Add(s);
                }
            }

            if (obj["hatch_presets"] is JObject hp)
            {
                foreach (var prop in hp.Properties())
                {
                    string v = prop.Value?.ToString()?.Trim();
                    if (!string.IsNullOrEmpty(v))
                        p.HatchPresets[prop.Name] = v;
                }
            }

            if (obj["stamp_field_aliases"] is JObject aliasObj)
            {
                foreach (var prop in aliasObj.Properties())
                {
                    if (!(prop.Value is JArray arr)) continue;
                    if (!p.StampFieldAliases.TryGetValue(prop.Name, out var list))
                    {
                        list = new List<string> { prop.Name };
                        p.StampFieldAliases[prop.Name] = list;
                    }
                    // Prepend custom aliases so explicit org fields win cleanly without breaking legacy ones
                    var custom = new List<string>();
                    foreach (var tok in arr)
                    {
                        string a = tok?.ToString()?.Trim();
                        if (!string.IsNullOrEmpty(a) && !custom.Contains(a, StringComparer.OrdinalIgnoreCase))
                            custom.Add(a);
                    }
                    foreach (string existing in list)
                    {
                        if (!custom.Contains(existing, StringComparer.OrdinalIgnoreCase))
                            custom.Add(existing);
                    }
                    p.StampFieldAliases[prop.Name] = custom;
                }
            }

            return p;
        }

        public Dictionary<string, string> ResolveStampValues(JObject spec, int sheetSeq, out List<string> usedAliases)
        {
            usedAliases = new List<string>();
            var dwgTags = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (spec == null) return dwgTags;

            var stampObj = (spec["title_block"] as JObject) ?? (spec["stamp"] as JObject) ?? spec;

            foreach (var kv in CanonicalToDwgTag)
            {
                string canonical = kv.Key;
                string dwgTag = kv.Value;
                string val = "";

                if (StampFieldAliases.TryGetValue(canonical, out var aliases))
                {
                    foreach (string alias in aliases)
                    {
                        var tok = stampObj[alias] ?? spec[alias];
                        string s = (tok != null && tok.Type != JTokenType.Null && tok.Type != JTokenType.Object && tok.Type != JTokenType.Array)
                            ? tok.ToString().Trim()
                            : null;
                        if (!string.IsNullOrEmpty(s))
                        {
                            val = s;
                            usedAliases.Add($"{canonical}<-{alias}");
                            break;
                        }
                    }
                }

                if (string.IsNullOrEmpty(val))
                {
                    if (canonical.Equals("sheet_number", StringComparison.OrdinalIgnoreCase))
                        val = sheetSeq.ToString(CultureInfo.InvariantCulture);
                    else if (canonical.Equals("organization", StringComparison.OrdinalIgnoreCase) && !string.IsNullOrWhiteSpace(OrganizationName))
                        val = OrganizationName;
                    else if (canonical.Equals("issue_date", StringComparison.OrdinalIgnoreCase))
                        val = DateTime.Now.ToString("MM.yy", CultureInfo.InvariantCulture);
                }

                dwgTags[dwgTag] = val;
            }

            return dwgTags;
        }

        public static Dictionary<string, string> ReadCanonicalStampFields(CadDocument doc, DrawingStandardProfile profile = null)
        {
            var p = profile ?? CreateGostSpdsDefault();
            var result = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (doc == null) return result;

            var dwgTagToCanonical = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (var kv in p.CanonicalToDwgTag)
                dwgTagToCanonical[kv.Value] = kv.Key;

            foreach (var lay in doc.Layouts.Where(l => l.IsPaperSpace))
            {
                var inserts = lay.AssociatedBlock?.Entities?.OfType<Insert>() ?? Enumerable.Empty<Insert>();
                foreach (var ins in inserts)
                {
                    string blkName = ins.Block?.Name ?? "";
                    bool matchesPrefix = !string.IsNullOrEmpty(p.TitleBlockNamePrefix) &&
                                         blkName.StartsWith(p.TitleBlockNamePrefix, StringComparison.OrdinalIgnoreCase);
                    bool hasKnownTag = ins.Attributes != null && ins.Attributes.Any(a => dwgTagToCanonical.ContainsKey(a.Tag ?? ""));
                    if (!matchesPrefix && !hasKnownTag) continue;

                    foreach (var attr in ins.Attributes)
                    {
                        string tag = attr.Tag?.Trim() ?? "";
                        if (dwgTagToCanonical.TryGetValue(tag, out string canonical) && !string.IsNullOrWhiteSpace(attr.Value))
                        {
                            result[canonical] = attr.Value.Trim();
                        }
                    }
                    if (result.Count > 0)
                        return result;
                }
            }

            return result;
        }
    }
}
