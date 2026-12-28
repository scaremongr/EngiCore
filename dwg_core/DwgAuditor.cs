using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using Newtonsoft.Json.Linq;

namespace AiDwgCore
{
    internal static class DwgAuditor
    {
        private static readonly Regex NormRefRegex = new Regex(
            @"(?:\b(?:ГОСТ\s*Р?|СП|СНиП|СанПиН|ПУЭ|РД|ТУ)\s*[\d\.\-–]+(?:\s*[-–]\s*\d{2,4})?|\b(?:ISO|EN|IEC|ASME|ASTM|ANSI|DIN|BS)\s*[A-Z]?\d[\d\.\-–]*(?:\s*[-–:]\s*\d{2,4})?)",
            RegexOptions.IgnoreCase | RegexOptions.Compiled);

        private static readonly (Regex Pattern, string Message)[] OutdatedNorms =
        {
            (new Regex(@"ГОСТ\s*Р?\s*21\.1101[\-–]2009", RegexOptions.IgnoreCase | RegexOptions.Compiled),
                "Устаревшая ссылка на ГОСТ Р 21.1101-2009 (с 01.04.2026 действует ГОСТ Р 21.101-2026)."),
            (new Regex(@"ГОСТ\s*Р?\s*21\.1101[\-–]2013", RegexOptions.IgnoreCase | RegexOptions.Compiled),
                "Устаревшая ссылка на ГОСТ Р 21.1101-2013 (с 01.04.2026 действует ГОСТ Р 21.101-2026)."),
            (new Regex(@"ГОСТ\s*21\.101[\-–]97", RegexOptions.IgnoreCase | RegexOptions.Compiled),
                "Устаревшая ссылка на ГОСТ 21.101-97 (с 01.04.2026 действует ГОСТ Р 21.101-2026)."),
            (new Regex(@"ГОСТ\s*Р?\s*21\.101[\-–]2020", RegexOptions.IgnoreCase | RegexOptions.Compiled),
                "ГОСТ Р 21.101-2020 заменён: с 01.04.2026 действует ГОСТ Р 21.101-2026. Проверьте, по какой редакции выполняется проект."),
            (new Regex(@"\bСНиП\s+\d", RegexOptions.IgnoreCase | RegexOptions.Compiled),
                "Упоминание устаревшего СНиП — проверьте актуальный актуализированный СП.")
        };

        private static readonly string[] SuspiciousPlaceholders =
        {
            "xxx", "ххх", "???", "фамилия", "шифр", "наименование", "дата", "подпись", "todo", "tbd"
        };

        public static JObject Audit(JObject req)
        {
            var profile = DrawingStandardProfile.ResolveFromToken(req["standard_profile"], strictString: true);
            var path = req.Value<string>("file_path") ?? "";
            var expectedCode = (req.Value<string>("expected_code") ?? "").Trim();
            var expectedSheet = (req.Value<string>("expected_sheet") ?? "").Trim();
            var expectedStage = (req.Value<string>("expected_stage") ?? "").Trim();
            var expectedName = (req.Value<string>("expected_name") ?? "").Trim();

            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings);
            var proxies = DwgHelpers.DetectProxies(doc);
            var layouts = DwgHelpers.GetLayouts(doc);

            var issues = new JArray();
            int errorCount = 0, warningCount = 0, infoCount = 0;

            void AddIssue(string severity, string rule, string layout, string layer, string handle, string detail)
            {
                if (severity == "error") errorCount++;
                else if (severity == "warning") warningCount++;
                else infoCount++;
                if (issues.Count >= 180) return;
                issues.Add(new JObject
                {
                    ["severity"] = severity,
                    ["rule"] = rule,
                    ["layout"] = layout ?? "",
                    ["layer"] = layer ?? "",
                    ["handle"] = handle ?? "",
                    ["detail"] = detail
                });
            }

            // 1. Proxy / vertical objects notice
            if (proxies.HasProxies)
            {
                string gfxInfo = proxies.TotalGraphicsCheckedProxies > 0
                    ? $"с валидной PROXYGRAPHICS-геометрией: {proxies.ProxiesWithGraphicsCount}/{proxies.TotalGraphicsCheckedProxies} ({Math.Round(proxies.ProxyGraphicsRatio * 100.0, 1)}%), пустых прокси: {proxies.EmptyProxiesCount}. "
                    : "";
                string advice = proxies.EmptyProxiesCount == 0 && proxies.ProxiesWithGraphicsCount > 0
                    ? "Чтение и печать/рендер безопасны нативно; для редактирования без потери спецсвойств используйте allow_proxy_save или run_autocad_script."
                    : "Для безопасного редактирования и полного отображения пустых прокси рекомендуется run_autocad_script (AutoCAD Core Console).";
                AddIssue("info", "proxy_objects_present", "", "", "",
                    $"В чертеже обнаружены прокси-объекты/спецэлементы (прокси: {proxies.ProxyEntityCount}, неизвестных: {proxies.UnknownEntityCount}, таблиц: {proxies.ComplexTableCount}; {gfxInfo}" +
                    (proxies.ProxyClasses.Count > 0 ? "классы: " + string.Join(", ", proxies.ProxyClasses.Take(8)) + "). " : "). ") +
                    advice);
            }

            // 2. XRefs check
            foreach (var br in doc.BlockRecords)
            {
                if (br == null) continue;
                bool isXref = br.Flags.HasFlag(BlockTypeFlags.XRef) || br.Flags.HasFlag(BlockTypeFlags.XRefOverlay);
                var xp = br.BlockEntity?.XRefPath ?? "";
                if (!isXref && string.IsNullOrWhiteSpace(xp)) continue;

                if (br.IsUnloaded)
                {
                    AddIssue("warning", "xref_unloaded", "", "", DwgHelpers.FormatHandle(br.Handle),
                        $"Внешняя ссылка «{br.Name}» выгружена (unloaded). Путь: {xp}");
                }
                if (!string.IsNullOrWhiteSpace(xp) && (Path.IsPathRooted(xp) || xp.StartsWith("\\\\")))
                {
                    AddIssue("warning", "xref_absolute_path", "", "", DwgHelpers.FormatHandle(br.Handle),
                        $"Внешняя ссылка «{br.Name}» использует абсолютный путь «{xp}» — на другом ПК или при передаче заказчику ссылка сломается.");
                }
            }

            // 2b. Check host-supplied outdated XRef underlay metadata (supports generic xrefs_meta and legacy _vproject_xrefs_meta)
            var vpXrefs = req["xrefs_meta"] as JArray ?? req["_vproject_xrefs_meta"] as JArray;
            if (vpXrefs != null)
            {
                foreach (var xObj in vpXrefs.OfType<JObject>())
                {
                    if (xObj.Value<bool?>("is_outdated") ?? false)
                    {
                        string bn = xObj.Value<string>("block_name") ?? "";
                        int xPlotId = xObj.Value<int?>("xref_plot_id") ?? 0;
                        int linkedVer = xObj.Value<int?>("linked_version") ?? 0;
                        int latestVer = xObj.Value<int?>("latest_version") ?? 0;
                        AddIssue("warning", "xref_outdated_in_vproject", "", "", "",
                            $"Внешняя ссылка (подоснова) «{bn}» (документ #{xPlotId}) устарела! Чертёж ссылается на v{linkedVer}, а в Базе проектов уже есть рабочая v{latestVer}.");
                    }
                }
            }

            // 3. Scan entities across all layouts
            int onLayer0 = 0;
            int onDefpoints = 0;
            int nonByLayerColor = 0;
            int nonByLayerLw = 0;
            int tinyTextCount = 0;
            int overriddenDimCount = 0;
            int emptyTitleAttrs = 0;
            int checkedEntities = 0;

            var referencedNorms = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            var allTitleAttrValues = new List<string>();

            void InspectTextForNorms(string text, string layName, string layerName, string handle)
            {
                if (string.IsNullOrWhiteSpace(text)) return;
                foreach (Match m in NormRefRegex.Matches(text))
                {
                    var norm = Regex.Replace(m.Value.Trim(), @"\s+", " ").TrimEnd('.', ',', ';', ':', ')');
                    if (norm.Length >= 4) referencedNorms.Add(norm);
                }
                foreach (var (pat, msg) in OutdatedNorms)
                {
                    var m = pat.Match(text);
                    if (m.Success)
                    {
                        AddIssue("warning", "outdated_norm", layName, layerName, handle,
                            $"{msg} Найдено: «{m.Value}».");
                    }
                }
            }

            foreach (var lay in layouts)
            {
                foreach (var ent in lay.Block.Entities)
                {
                    if (ent == null) continue;
                    checkedEntities++;
                    var layer = ent.Layer;
                    string layerName = layer?.Name ?? "0";
                    string h = DwgHelpers.FormatHandle(ent.Handle);

                    if (layerName.Equals("0", StringComparison.OrdinalIgnoreCase) && !(ent is Viewport))
                        onLayer0++;
                    if (layerName.Equals("Defpoints", StringComparison.OrdinalIgnoreCase) && !(ent is Viewport))
                        onDefpoints++;

                    if (!ent.Color.IsByLayer && !ent.Color.IsByBlock)
                        nonByLayerColor++;
                    if (ent.LineWeight != LineWeightType.ByLayer && ent.LineWeight != LineWeightType.ByBlock && ent.LineWeight != LineWeightType.Default)
                        nonByLayerLw++;

                    // Non-plottable / off layer containing text or title block
                    if (layer != null && (!layer.PlotFlag || !layer.IsOn) &&
                        !layerName.Equals("Defpoints", StringComparison.OrdinalIgnoreCase) &&
                        (ent is TextEntity || ent is MText || (ent is Insert ins0 && ins0.Attributes.Count > 0)))
                    {
                        AddIssue("warning", "text_on_nonplot_or_off_layer", lay.Name, layerName, h,
                            $"Текст или блок со штампом находится на {(layer.IsOn ? "непечатаемом" : "выключенном")} слое «{layerName}» — он пропадёт при печати!");
                    }

                    if (ent is Dimension dim)
                    {
                        if (DwgHelpers.IsDimensionOverriddenMismatch(dim, out var ovTxt, out var parsedOv))
                        {
                            overriddenDimCount++;
                            AddIssue("error", "overridden_dimension", lay.Name, layerName, h,
                                $"Перебитый вручную размер! Геометрия = {Math.Round(dim.Measurement, 2)}, вписано вручную = «{ovTxt}» ({Math.Round(parsedOv, 2)}).");
                        }
                    }
                    else if (ent is MText mt)
                    {
                        var txt = DwgHelpers.GetMTextPlain(mt);
                        InspectTextForNorms(txt, lay.Name, layerName, h);
                        if (mt.Height > 0 && mt.Height < 1.5 && lay.IsPaperSpace)
                            tinyTextCount++;
                    }
                    else if (ent is TextEntity te)
                    {
                        var txt = (te.Value ?? "").Trim();
                        InspectTextForNorms(txt, lay.Name, layerName, h);
                        if (te.Height > 0 && te.Height < 1.5 && lay.IsPaperSpace)
                            tinyTextCount++;
                    }
                    else if (ent is MultiLeader ml)
                    {
                        var txt = DwgHelpers.CleanMText(ml.ContextData?.TextLabel ?? "");
                        InspectTextForNorms(txt, lay.Name, layerName, h);
                    }
                    else if (ent is TableEntity tbl)
                    {
                        var extractedRows = DwgHelpers.ExtractTableContent(tbl, 200, out string tblTitle);
                        if (!string.IsNullOrEmpty(tblTitle))
                            InspectTextForNorms(tblTitle, lay.Name, layerName, h);
                        foreach (var r in extractedRows)
                        {
                            foreach (var cellTxt in r)
                                InspectTextForNorms(cellTxt, lay.Name, layerName, h);
                        }
                    }
                    else if (ent is Insert ins && ins.Attributes != null && ins.Attributes.Count > 0)
                    {
                        string bName = ins.Block?.Name ?? "";
                        foreach (var att in ins.Attributes)
                        {
                            if (att == null) continue;
                            string tag = (att.Tag ?? "").Trim();
                            string val = (att.Value ?? "").Trim();
                            if (!string.IsNullOrEmpty(val))
                            {
                                allTitleAttrValues.Add(val);
                                InspectTextForNorms(val, lay.Name, layerName, DwgHelpers.FormatHandle(att.Handle));
                                foreach (var ph in SuspiciousPlaceholders)
                                {
                                    if (val.Equals(ph, StringComparison.OrdinalIgnoreCase) ||
                                        val.IndexOf("XXX", StringComparison.OrdinalIgnoreCase) >= 0 ||
                                        val.Contains("???"))
                                    {
                                        AddIssue("error", "placeholder_in_attribute", lay.Name, layerName,
                                            DwgHelpers.FormatHandle(att.Handle),
                                            $"Незаменённая заглушка в атрибуте блока «{bName}» [{tag}] = «{val}».");
                                        break;
                                    }
                                }
                            }
                            else if (IsKeyTitleTag(tag))
                            {
                                emptyTitleAttrs++;
                                AddIssue("warning", "empty_title_attribute", lay.Name, layerName,
                                    DwgHelpers.FormatHandle(att.Handle),
                                    $"Пустой важный атрибут штампа в блоке «{bName}»: тег [{tag}].");
                            }
                        }
                    }
                }
            }

            // 4. Cross-check title block attributes against VProject card (if provided)
            if (allTitleAttrValues.Count > 0)
            {
                string joinedAttrs = string.Join(" | ", allTitleAttrValues);
                if (!string.IsNullOrEmpty(expectedCode) &&
                    !ContainsCode(joinedAttrs, expectedCode))
                {
                    AddIssue("error", "code_mismatch_with_vproject", "", "", "",
                        $"Шифр из карточки Базы проектов («{expectedCode}») не найден в атрибутах штампов чертежа.");
                }
                if (!string.IsNullOrEmpty(expectedSheet) &&
                    !allTitleAttrValues.Any(v => v.Equals(expectedSheet, StringComparison.OrdinalIgnoreCase) ||
                                                 v.EndsWith(" " + expectedSheet, StringComparison.OrdinalIgnoreCase)))
                {
                    AddIssue("warning", "sheet_mismatch_with_vproject", "", "", "",
                        $"Номер листа из карточки Базы проектов («{expectedSheet}») не найден в атрибутах штампов чертежа.");
                }
                if (!string.IsNullOrEmpty(expectedStage) &&
                    !allTitleAttrValues.Any(v => v.Equals(expectedStage, StringComparison.OrdinalIgnoreCase)))
                {
                    AddIssue("info", "stage_mismatch_with_vproject", "", "", "",
                        $"Стадия из карточки Базы проектов («{expectedStage}») не найдена точным совпадением в атрибутах штампов.");
                }
            }

            // 5. Aggregated layer & style findings
            if (onLayer0 > 0)
            {
                AddIssue("warning", "entities_on_layer_0", "", "0", "",
                    $"На служебном слое «0» размещено {onLayer0} объектов (рекомендуется перенести на тематические слои).");
            }
            if (onDefpoints > 0)
            {
                AddIssue("error", "entities_on_defpoints", "", "Defpoints", "",
                    $"На непечатаемом слое «Defpoints» размещено {onDefpoints} объектов (кроме видовых экранов) — они не выйдут на печать!");
            }
            if (nonByLayerColor > 5)
            {
                AddIssue("info", "color_not_bylayer", "", "", "",
                    $"У {nonByLayerColor} объектов цвет задан вручную вместо «ПоСлою» (ByLayer).");
            }
            if (nonByLayerLw > 5)
            {
                AddIssue("info", "lineweight_not_bylayer", "", "", "",
                    $"У {nonByLayerLw} объектов вес линии задан вручную вместо «ПоСлою» (ByLayer).");
            }
            if (tinyTextCount > 0)
            {
                AddIssue("warning", "tiny_text_height", "", "", "",
                    $"Обнаружено {tinyTextCount} текстовых элементов на листах с высотой шрифта < 1.5 мм (ниже минимума ГОСТ 1.8 / 2.5 мм).");
            }

            // Unused empty layers count
            int unusedLayers = 0;
            var usedLayers = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var br in doc.BlockRecords)
            {
                if (br?.Entities == null) continue;
                foreach (var e in br.Entities)
                    if (e?.Layer?.Name != null) usedLayers.Add(e.Layer.Name);
            }
            foreach (var lyr in doc.Layers)
            {
                if (lyr == null) continue;
                if (!lyr.Name.Equals("0", StringComparison.OrdinalIgnoreCase) &&
                    !lyr.Name.Equals("Defpoints", StringComparison.OrdinalIgnoreCase) &&
                    !usedLayers.Contains(lyr.Name))
                    unusedLayers++;
            }
            if (unusedLayers >= 5)
            {
                AddIssue("info", "unused_layers", "", "", "",
                    $"В чертеже {unusedLayers} пустых неиспользуемых слоёв (рекомендуется очистка PURGE).");
            }

            return new JObject
            {
                ["engine"] = "AiDwgCore (ACadSharp)",
                ["dwg_version"] = doc.Header.Version.ToString(),
                ["checked_entities"] = checkedEntities,
                ["has_proxies"] = proxies.HasProxies,
                ["proxy_entity_count"] = proxies.ProxyEntityCount,
                ["unknown_entity_count"] = proxies.UnknownEntityCount,
                ["proxies_with_graphics_count"] = proxies.ProxiesWithGraphicsCount,
                ["empty_proxies_count"] = proxies.EmptyProxiesCount,
                ["proxy_graphics_ratio"] = Math.Round(proxies.ProxyGraphicsRatio, 3),
                ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                ["proxy_summary"] = proxies.ToSummaryJson(),
                ["error_count"] = errorCount,
                ["warning_count"] = warningCount,
                ["info_count"] = infoCount,
                ["overridden_dimensions_count"] = overriddenDimCount,
                ["entities_on_layer_0"] = onLayer0,
                ["entities_on_defpoints"] = onDefpoints,
                ["unused_layers_count"] = unusedLayers,
                ["empty_title_attrs_count"] = emptyTitleAttrs,
                ["standard_profile"] = profile.ToSummaryJson(),
                ["referenced_norms"] = new JArray(referencedNorms.OrderBy(n => n).Take(60)),
                ["issues"] = issues,
                ["parser_warnings"] = new JArray(warnings)
            };
        }

        /// <summary>The code as a whole word ("2024-15" is not in "2024-150"); Latin look-alike letters count as Cyrillic.</summary>
        private static bool ContainsCode(string text, string code)
        {
            string t = FoldCode(text), c = FoldCode(code);
            for (int at = t.IndexOf(c, StringComparison.Ordinal); at >= 0; at = t.IndexOf(c, at + 1, StringComparison.Ordinal))
            {
                int end = at + c.Length;
                if ((at == 0 || !char.IsLetterOrDigit(t[at - 1])) && (end >= t.Length || !char.IsLetterOrDigit(t[end])))
                    return true;
            }
            return false;
        }

        private static string FoldCode(string s)
        {
            const string latin = "ABCEHKMOPTXY", cyrillic = "АВСЕНКМОРТХУ";
            var chars = DwgHelpers.DecodeAutoCadUnicodeEscapes(s).ToUpperInvariant().ToCharArray();
            for (int i = 0; i < chars.Length; i++)
            {
                int k = latin.IndexOf(chars[i]);
                if (k >= 0) chars[i] = cyrillic[k];
                else if (chars[i] >= '\u2010' && chars[i] <= '\u2014') chars[i] = '-';
            }
            return new string(chars);
        }

        private static bool IsKeyTitleTag(string tag)
        {
            if (string.IsNullOrWhiteSpace(tag)) return false;
            var t = tag.ToUpperInvariant();
            return t.Contains("ШИФР") || t.Contains("ОБОЗН") || t.Contains("CODE") || t.Contains("CIPHER") ||
                   t.Contains("DOC_NO") || t.Contains("DWG_NO") || t.Contains("PROJECT") ||
                   t.Contains("LEGAL_OWNER") || t.Contains("COMPANY") ||
                   t.Contains("ЛИСТ") || t.Contains("SHEET") || t.Contains("СТАД") || t.Contains("STAGE") ||
                   t.Contains("НАИМ") || t.Contains("TITLE") || t.Contains("NAME") ||
                   t.Contains("DRAWN") || t.Contains("CHECKED") || t.Contains("APPROVED") ||
                   t.Contains("SCALE") || t.Contains("REV") || t.Contains("SIZE") ||
                   t.Contains("ГИП") || t.Contains("GIP");
        }
    }
}
