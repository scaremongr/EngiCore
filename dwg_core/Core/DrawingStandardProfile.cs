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
        public string StandardFamily { get; set; } = "RU_GOST";
        public string ProjectionAngle { get; set; } = "first_angle";
        public string UnitSystem { get; set; } = "metric_mm";
        public string TitleBlockStyle { get; set; } = "gost_form3";
        public string DefaultPaperFormat { get; set; } = "A3";
        public string DefaultSheetNamePrefix { get; set; } = "Лист";
        public bool IncludeSideArchiveStamp { get; set; } = true;
        public bool IncludeZoneGrid { get; set; } = false;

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

        private void AddStampField(string canonical, string dwgTag, params string[] aliases)
        {
            CanonicalToDwgTag[canonical] = dwgTag;
            var list = new List<string> { canonical };
            foreach (string a in aliases)
            {
                if (!list.Contains(a, StringComparer.OrdinalIgnoreCase))
                    list.Add(a);
            }
            if (!list.Contains(dwgTag, StringComparer.OrdinalIgnoreCase))
                list.Add(dwgTag);
            StampFieldAliases[canonical] = list;
        }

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

            p.AddStampField("document_code", "ШИФР", "code", "cipher", "шифр");
            p.AddStampField("project_name", "ОБЪЕКТ", "project_name", "object_name", "объект");
            p.AddStampField("building_name", "ЗДАНИЕ", "building_name", "complex_name", "здание", "name_top");
            p.AddStampField("drawing_title", "НАИМ", "drawing_title", "title", "name_bottom", "наименование");
            p.AddStampField("stage", "СТАДИЯ", "stage", "стадия");
            p.AddStampField("sheet_number", "ЛИСТ", "sheet", "sheet_number", "лист");
            p.AddStampField("total_sheets", "ЛИСТОВ", "total_sheets", "sheets_total", "листов");
            p.AddStampField("organization", "ОРГАНИЗАЦИЯ", "organization", "company", "организация");
            p.AddStampField("developer", "РАЗРАБ", "developer", "author", "разраб");
            p.AddStampField("checker", "ПРОВ", "checker", "checked_by", "пров");
            p.AddStampField("chief_engineer", "ГИП", "gip", "chief_engineer", "гип");
            p.AddStampField("norm_control", "НКОНТР", "norm_control", "n_kontr", "нконтр");
            p.AddStampField("issue_date", "ДАТА", "issue_date", "date", "дата");
            p.AddStampField("mass", "МАССА", "mass", "mass_text", "mass_kg", "масса", "weight");
            p.AddStampField("material", "МАТЕРИАЛ", "material", "материал");
            p.AddStampField("scale", "МАСШТАБ", "scale", "масштаб");

            return p;
        }

        public static DrawingStandardProfile CreateIso5457Default()
        {
            var p = CreateGostSpdsDefault();
            p.ProfileId = "iso_5457_7200";
            p.StandardFamily = "ISO_5457";
            p.ProjectionAngle = "first_angle";
            p.UnitSystem = "metric_mm";
            p.TitleBlockStyle = "iso_7200";
            p.DefaultPaperFormat = "A3";
            p.DefaultSheetNamePrefix = "Sheet";
            p.IncludeSideArchiveStamp = false;
            p.IncludeZoneGrid = true;

            p.MarginLeftMm = 20.0;
            p.MarginRightMm = 10.0;
            p.MarginTopMm = 10.0;
            p.MarginBottomMm = 10.0;

            p.StampThickLayer = "ISO_TitleBlock";
            p.StampThinLayer = "ISO_TitleBlock_Thin";
            p.ViewportLayer = "ISO_Viewport";
            p.TableLayer = "ISO_Table";
            p.TextStyleName = "ISO_3098";
            p.TitleBlockNamePrefix = "ISO7200_TitleBlock_";
            p.FormatCaptionPrefix = "ISO ";
            p.TranslateFormatCyrillicA = false;

            p.AddStampField("document_code", "DOC_NO", "code", "doc_no", "document_code", "cipher");
            p.AddStampField("project_name", "PROJECT", "project_name", "object_name");
            p.AddStampField("building_name", "BUILDING", "building_name", "complex_name", "name_top");
            p.AddStampField("drawing_title", "TITLE", "drawing_title", "title", "name_bottom");
            p.AddStampField("stage", "STAGE", "stage", "rev");
            p.AddStampField("sheet_number", "SHEET", "sheet", "sheet_number");
            p.AddStampField("total_sheets", "SHEETS", "total_sheets", "sheets_total");
            p.AddStampField("organization", "LEGAL_OWNER", "organization", "legal_owner", "company");
            p.AddStampField("developer", "DRAWN_BY", "developer", "drawn_by", "author");
            p.AddStampField("checker", "CHECKED_BY", "checker", "checked_by");
            p.AddStampField("chief_engineer", "APPROVED_BY", "gip", "chief_engineer", "approved_by", "approver");
            p.AddStampField("norm_control", "NORM_CONTROL", "norm_control", "n_kontr");
            p.AddStampField("issue_date", "DATE", "issue_date", "date");
            p.AddStampField("scale", "SCALE", "scale");
            p.AddStampField("revision", "REV", "rev", "revision", "stage");
            p.AddStampField("mass", "MASS", "mass", "mass_text", "mass_kg", "weight", "масса");
            p.AddStampField("material", "MATERIAL", "material", "материал");
            return p;
        }

        public static DrawingStandardProfile CreateAsmeY14Default(bool architecturalImperial = false)
        {
            var p = CreateGostSpdsDefault();
            p.ProfileId = "asme_y14_1";
            p.StandardFamily = "ASME_Y14";
            p.ProjectionAngle = "third_angle";
            p.UnitSystem = architecturalImperial ? "imperial_arch" : "imperial_dec";
            p.TitleBlockStyle = "asme_y14_1";
            p.DefaultPaperFormat = "ANSI_B";
            p.DefaultSheetNamePrefix = "Sheet";
            p.IncludeSideArchiveStamp = false;
            p.IncludeZoneGrid = true;

            p.MarginLeftMm = 12.7;
            p.MarginRightMm = 12.7;
            p.MarginTopMm = 12.7;
            p.MarginBottomMm = 12.7;

            p.StampThickLayer = "ASME_TitleBlock";
            p.StampThinLayer = "ASME_TitleBlock_Thin";
            p.ViewportLayer = "ASME_Viewport";
            p.TableLayer = "ASME_Table";
            p.TextStyleName = "ASME_Y14";
            p.TitleBlockNamePrefix = "ASME_Y14_TitleBlock_";
            p.FormatCaptionPrefix = "SIZE ";
            p.TranslateFormatCyrillicA = false;

            p.PaperFormats.Clear();
            foreach (string fmt in new[] { "ANSI_A", "ANSI_B", "ANSI_C", "ANSI_D", "ANSI_E", "ARCH_A", "ARCH_B", "ARCH_C", "ARCH_D", "ARCH_E" })
                p.PaperFormats[fmt] = GostStandards.ResolvePaperSize(fmt);

            p.AddStampField("document_code", "DWG_NO", "code", "dwg_no", "drawing_no", "document_code", "cipher");
            p.AddStampField("project_name", "PROJECT", "project_name", "object_name");
            p.AddStampField("building_name", "BUILDING", "building_name", "complex_name", "name_top");
            p.AddStampField("drawing_title", "TITLE", "drawing_title", "title", "name_bottom");
            p.AddStampField("stage", "STAGE", "stage", "rev");
            p.AddStampField("sheet_number", "SHEET", "sheet", "sheet_number");
            p.AddStampField("total_sheets", "SHEETS", "total_sheets", "sheets_total");
            p.AddStampField("organization", "COMPANY", "organization", "company");
            p.AddStampField("developer", "DRAWN_BY", "developer", "drawn_by", "author");
            p.AddStampField("checker", "CHECKED_BY", "checker", "checked_by");
            p.AddStampField("chief_engineer", "APPROVED_BY", "gip", "chief_engineer", "approved_by", "approver");
            p.AddStampField("norm_control", "NORM_CONTROL", "norm_control", "n_kontr");
            p.AddStampField("issue_date", "DATE", "issue_date", "date");
            p.AddStampField("scale", "SCALE", "scale");
            p.AddStampField("revision", "REV", "rev", "revision", "stage");
            p.AddStampField("mass", "MASS", "mass", "mass_text", "mass_kg", "weight", "масса");
            p.AddStampField("material", "MATERIAL", "material", "материал");
            return p;
        }

        public static DrawingStandardProfile CreateUniversalDefault()
        {
            var p = CreateGostSpdsDefault();
            p.ProfileId = "universal";
            p.StandardFamily = "UNIVERSAL";
            p.ProjectionAngle = "first_angle";
            p.UnitSystem = "metric_mm";
            p.TitleBlockStyle = "universal";
            p.DefaultPaperFormat = "A3";
            p.DefaultSheetNamePrefix = "Sheet";
            p.IncludeSideArchiveStamp = false;
            p.IncludeZoneGrid = false;

            p.MarginLeftMm = 20.0;
            p.MarginRightMm = 10.0;
            p.MarginTopMm = 10.0;
            p.MarginBottomMm = 10.0;

            p.StampThickLayer = "CAD_TitleBlock";
            p.StampThinLayer = "CAD_TitleBlock_Thin";
            p.ViewportLayer = "CAD_Viewport";
            p.TableLayer = "CAD_Table";
            p.TextStyleName = "STANDARD";
            p.TitleBlockNamePrefix = "UNIV_TitleBlock_";
            p.FormatCaptionPrefix = "Format ";
            p.TranslateFormatCyrillicA = false;

            p.AddStampField("document_code", "DOC_NO", "code", "doc_no", "document_code", "cipher");
            p.AddStampField("project_name", "PROJECT", "project_name", "object_name");
            p.AddStampField("building_name", "BUILDING", "building_name", "complex_name", "name_top");
            p.AddStampField("drawing_title", "TITLE", "drawing_title", "title", "name_bottom");
            p.AddStampField("stage", "STAGE", "stage", "rev");
            p.AddStampField("sheet_number", "SHEET", "sheet", "sheet_number");
            p.AddStampField("total_sheets", "SHEETS", "total_sheets", "sheets_total");
            p.AddStampField("organization", "LEGAL_OWNER", "organization", "company", "legal_owner");
            p.AddStampField("developer", "DRAWN_BY", "developer", "drawn_by", "author");
            p.AddStampField("checker", "CHECKED_BY", "checker", "checked_by");
            p.AddStampField("chief_engineer", "APPROVED_BY", "gip", "chief_engineer", "approved_by", "approver");
            p.AddStampField("norm_control", "NORM_CONTROL", "norm_control", "n_kontr");
            p.AddStampField("issue_date", "DATE", "issue_date", "date");
            p.AddStampField("scale", "SCALE", "scale");
            p.AddStampField("revision", "REV", "rev", "revision", "stage");
            return p;
        }

        private static bool TryResolveStandardKey(string rawKey, out DrawingStandardProfile profile)
        {
            profile = null;
            if (string.IsNullOrWhiteSpace(rawKey)) return false;
            string k = rawKey.Trim().ToUpperInvariant().Replace("-", "_").Replace(" ", "_");
            while (k.Contains("__")) k = k.Replace("__", "_");

            if (k == "RU_GOST" || k == "GOST" || k == "GOST_SPDS" || k == "GOST_SPDS_2020" || k == "SPDS")
            {
                profile = CreateGostSpdsDefault();
                return true;
            }
            if (k == "ISO_5457" || k == "ISO" || k == "ISO5457" || k == "ISO_7200" || k == "ISO_5457_7200" || k == "EN_ISO")
            {
                profile = CreateIso5457Default();
                return true;
            }
            if (k == "ASME_Y14" || k == "ASME" || k == "ASME_Y14_1" || k == "ANSI" || k == "ASME_Y14_DEC" || k == "IMPERIAL_DEC")
            {
                profile = CreateAsmeY14Default(false);
                return true;
            }
            if (k == "ASME_Y14_ARCH" || k == "IMPERIAL" || k == "IMPERIAL_ARCH" || k == "ASME_ARCH")
            {
                profile = CreateAsmeY14Default(true);
                return true;
            }
            if (k == "UNIVERSAL" || k == "NEUTRAL" || k == "GENERIC")
            {
                profile = CreateUniversalDefault();
                return true;
            }
            return false;
        }

        public static DrawingStandardProfile ResolveFromToken(JToken tok, bool strictString = true)
        {
            if (tok == null || tok.Type == JTokenType.Null || tok.Type == JTokenType.Undefined)
                return CreateGostSpdsDefault();

            if (tok is JObject obj)
            {
                DrawingStandardProfile seed = null;
                string fam = obj.Value<string>("standard_family") ?? "";
                string pid = obj.Value<string>("profile_id") ?? "";
                if (!string.IsNullOrWhiteSpace(fam))
                {
                    if (!TryResolveStandardKey(fam, out seed) && strictString)
                        throw new ArgumentException($"Unknown standard_family '{fam}'. Expected RU_GOST, ISO_5457, ASME_Y14, or UNIVERSAL.");
                }
                else if (!string.IsNullOrWhiteSpace(pid))
                {
                    TryResolveStandardKey(pid, out seed);
                }
                return FromJson(obj, seed);
            }

            if (tok.Type == JTokenType.String)
            {
                string s = tok.ToString().Trim();
                if (string.IsNullOrEmpty(s))
                    return CreateGostSpdsDefault();
                if (TryResolveStandardKey(s, out var resolved))
                    return resolved;
                if (strictString)
                    throw new ArgumentException($"Unknown standard_profile '{s}'. Expected RU_GOST, ISO_5457, ASME_Y14, or UNIVERSAL.");
                return CreateGostSpdsDefault();
            }

            if (strictString)
                throw new ArgumentException("Invalid standard_profile type; expected string identifier or JSON object.");
            return CreateGostSpdsDefault();
        }

        public static DrawingStandardProfile FromJson(JObject obj, DrawingStandardProfile baseProfile = null)
        {
            var p = baseProfile ?? CreateGostSpdsDefault();
            if (obj == null) return p;

            if (baseProfile == null)
            {
                string fam = obj.Value<string>("standard_family") ?? "";
                string pid = obj.Value<string>("profile_id") ?? "";
                if (TryResolveStandardKey(fam, out var seeded) || TryResolveStandardKey(pid, out seeded))
                    p = seeded;
            }

            if (!string.IsNullOrWhiteSpace(obj.Value<string>("profile_id")))
                p.ProfileId = obj.Value<string>("profile_id").Trim();
            if (!string.IsNullOrWhiteSpace(obj.Value<string>("standard_family")) &&
                TryResolveStandardKey(obj.Value<string>("standard_family"), out var famProf))
                p.StandardFamily = famProf.StandardFamily;
            if (!string.IsNullOrWhiteSpace(obj.Value<string>("projection_angle")))
                p.ProjectionAngle = obj.Value<string>("projection_angle").Trim().ToLowerInvariant();
            if (!string.IsNullOrWhiteSpace(obj.Value<string>("unit_system")))
                p.UnitSystem = obj.Value<string>("unit_system").Trim().ToLowerInvariant();
            if (!string.IsNullOrWhiteSpace(obj.Value<string>("title_block_style")))
                p.TitleBlockStyle = obj.Value<string>("title_block_style").Trim().ToLowerInvariant();
            if (obj["include_side_stamp"] != null && obj["include_side_stamp"].Type == JTokenType.Boolean)
                p.IncludeSideArchiveStamp = obj.Value<bool>("include_side_stamp");
            if (obj["include_zone_grid"] != null && obj["include_zone_grid"].Type == JTokenType.Boolean)
                p.IncludeZoneGrid = obj.Value<bool>("include_zone_grid");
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

        public JObject ToSummaryJson()
        {
            return new JObject
            {
                ["profile_id"] = ProfileId,
                ["standard_family"] = StandardFamily,
                ["projection_angle"] = ProjectionAngle,
                ["unit_system"] = UnitSystem,
                ["title_block_style"] = TitleBlockStyle,
                ["margins_mm"] = new JObject
                {
                    ["left"] = MarginLeftMm,
                    ["right"] = MarginRightMm,
                    ["top"] = MarginTopMm,
                    ["bottom"] = MarginBottomMm
                },
                ["include_zone_grid"] = IncludeZoneGrid,
                ["include_side_stamp"] = IncludeSideArchiveStamp
            };
        }

        public static bool IsTitleBlockName(string blockName)
        {
            if (string.IsNullOrWhiteSpace(blockName)) return false;
            return blockName.IndexOf("Штамп", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   blockName.IndexOf("Stamp", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   blockName.IndexOf("TitleBlock", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   blockName.IndexOf("Title_Block", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   blockName.IndexOf("ISO7200", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   blockName.IndexOf("ASME_Y14", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   blockName.IndexOf("UNIV_Title", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   blockName.StartsWith("TB_", StringComparison.OrdinalIgnoreCase);
        }

        public static bool IsStampOrFrameLayer(string layerName)
        {
            if (string.IsNullOrWhiteSpace(layerName)) return false;
            return layerName.IndexOf("Штамп", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Рамк", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Таблиц", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("TitleBlock", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Title_Block", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Stamp", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Border", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Frame", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Table", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Schedule", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("ISO_Title", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("ASME_Title", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("CAD_Title", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        public static bool IsWallLayer(string layerName)
        {
            if (string.IsNullOrWhiteSpace(layerName)) return false;
            return layerName.IndexOf("Стен", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("WALL", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("A-WALL", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Перегород", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("PARTIT", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Контур", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("ARCH_WALL", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("IR_WALL", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        public static bool IsLeaderOrCalloutLayer(string layerName)
        {
            if (string.IsNullOrWhiteSpace(layerName)) return false;
            return layerName.IndexOf("Выноск", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("LEADER", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("CALLOUT", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("ANNO", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("NOTE", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Оси", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("AXIS", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("GRID", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("Размеры", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("DIM", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        public static bool IsAxisLayer(string layerName)
        {
            if (string.IsNullOrWhiteSpace(layerName)) return false;
            return layerName.IndexOf("Оси", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("AXIS", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("GRID", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("S-GRID", StringComparison.OrdinalIgnoreCase) >= 0 ||
                   layerName.IndexOf("A-GRID", StringComparison.OrdinalIgnoreCase) >= 0;
        }

        public static bool IsScaleAttributeTag(string tag)
        {
            if (string.IsNullOrWhiteSpace(tag)) return false;
            string t = tag.Trim();
            return t.Equals("МАСШТАБ", StringComparison.OrdinalIgnoreCase) ||
                   t.Equals("SCALE", StringComparison.OrdinalIgnoreCase) ||
                   t.Equals("M", StringComparison.OrdinalIgnoreCase);
        }

        public static bool IsSheetNumberTag(string tag)
        {
            if (string.IsNullOrWhiteSpace(tag)) return false;
            string t = tag.Trim();
            return t.Equals("ЛИСТ", StringComparison.OrdinalIgnoreCase) ||
                   t.Equals("SHEET", StringComparison.OrdinalIgnoreCase) ||
                   t.Equals("SHEET_NO", StringComparison.OrdinalIgnoreCase);
        }

        public static bool IsTotalSheetsTag(string tag)
        {
            if (string.IsNullOrWhiteSpace(tag)) return false;
            string t = tag.Trim();
            return t.Equals("ЛИСТОВ", StringComparison.OrdinalIgnoreCase) ||
                   t.Equals("SHEETS", StringComparison.OrdinalIgnoreCase) ||
                   t.Equals("TOTAL_SHEETS", StringComparison.OrdinalIgnoreCase);
        }

        public static Dictionary<string, string> ReadCanonicalStampFields(CadDocument doc, DrawingStandardProfile profile = null)
        {
            var p = profile ?? CreateGostSpdsDefault();
            var result = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            if (doc == null) return result;

            var dwgTagToCanonical = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (var kv in p.CanonicalToDwgTag)
                dwgTagToCanonical[kv.Value] = kv.Key;
            if (profile == null)
            {
                foreach (var fallbackProf in new[] { CreateIso5457Default(), CreateAsmeY14Default() })
                {
                    foreach (var kv in fallbackProf.CanonicalToDwgTag)
                    {
                        if (!dwgTagToCanonical.ContainsKey(kv.Value))
                            dwgTagToCanonical[kv.Value] = kv.Key;
                    }
                }
            }

            foreach (var lay in doc.Layouts.Where(l => l.IsPaperSpace))
            {
                var inserts = lay.AssociatedBlock?.Entities?.OfType<Insert>() ?? Enumerable.Empty<Insert>();
                foreach (var ins in inserts)
                {
                    string blkName = ins.Block?.Name ?? "";
                    bool matchesPrefix = IsTitleBlockName(blkName) ||
                                         (!string.IsNullOrEmpty(p.TitleBlockNamePrefix) &&
                                          blkName.StartsWith(p.TitleBlockNamePrefix, StringComparison.OrdinalIgnoreCase));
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
