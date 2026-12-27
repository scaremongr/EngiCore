using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Audit;
using AiDwgCore.Builder;
using AiDwgCore.Core;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Tests
{
    internal static class PortSchematicAndTemplateTests
    {
        public static void RunPortSchematicTests(string outDir, Action<bool, string> assert)
        {
            string testDir = Path.Combine(outDir, "w6_port_schematics");
            Directory.CreateDirectory(testDir);

            // 1. Electrical single-line diagram: 12-group distribution board (RU_GOST)
            {
                var nodes = new JArray
                {
                    new JObject { ["id"] = "TR1", ["symbol"] = "transformer", ["tag"] = "Т1", ["label"] = "630 кВА", ["level"] = 0 },
                    new JObject { ["id"] = "QF0", ["symbol"] = "breaker_qf", ["tag"] = "QF0", ["label"] = "Ввод 250А", ["level"] = 1 },
                    new JObject { ["id"] = "TA1", ["symbol"] = "ct_ta", ["tag"] = "TA1", ["label"] = "300/5", ["level"] = 2 },
                    new JObject { ["id"] = "WH1", ["symbol"] = "meter_wh", ["tag"] = "Wh1", ["label"] = "Счётчик", ["level"] = 2 },
                    new JObject { ["id"] = "BUS1", ["symbol"] = "busbar", ["tag"] = "ГРЩ-0.4кВ", ["label"] = "Сборные шины 0.4 кВ", ["taps"] = 12, ["level"] = 3 }
                };
                var conns = new JArray
                {
                    new JObject { ["from"] = "TR1.out", ["to"] = "QF0.in", ["label"] = "ВВГнг 5х95" },
                    new JObject { ["from"] = "QF0.out", ["to"] = "TA1.in" },
                    new JObject { ["from"] = "TA1.ctrl", ["to"] = "WH1.in" },
                    new JObject { ["from"] = "TA1.out", ["to"] = "BUS1.in" }
                };

                for (int g = 1; g <= 12; g++)
                {
                    string qfId = $"QF{g}";
                    string ldId = $"LD{g}";
                    string qfSym = (g % 4 == 0) ? "rcd_qfd" : (g % 5 == 0 ? "contactor_km" : "breaker_qf");
                    string ldSym = (g <= 4) ? "motor" : (g <= 8 ? "lamp" : (g <= 10 ? "socket" : "load"));
                    nodes.Add(new JObject { ["id"] = qfId, ["symbol"] = qfSym, ["tag"] = qfId, ["label"] = $"C{16 + (g % 3) * 9}А", ["level"] = 4 });
                    nodes.Add(new JObject { ["id"] = ldId, ["symbol"] = ldSym, ["tag"] = $"Гр.{g}", ["label"] = $"{1.5 + g * 0.5:F1}кВт", ["level"] = 5 });
                    conns.Add(new JObject { ["from"] = $"BUS1.tap_{g}", ["to"] = $"{qfId}.in" });
                    conns.Add(new JObject { ["from"] = $"{qfId}.out", ["to"] = $"{ldId}.in", ["label"] = $"3х{((g <= 4) ? "4" : "2.5")}" });
                }

                string eomDwg = Path.Combine(testDir, "eom_12_groups_port_schematic.dwg");
                var res = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = eomDwg,
                    ["standard_profile"] = "RU_GOST",
                    ["scale"] = "1:1",
                    ["schematic_graph"] = new JObject
                    {
                        ["discipline"] = "electrical",
                        ["layout_mode"] = "bus_tree",
                        ["title"] = "Однолинейная схема ГРЩ (12 групп)",
                        ["nodes"] = nodes,
                        ["connections"] = conns
                    },
                    ["gost_sheet"] = new JObject
                    {
                        ["name"] = "Лист 1",
                        ["format"] = "A2",
                        ["orientation"] = "landscape",
                        ["form"] = 3,
                        ["drawing_title"] = "Однолинейная схема ГРЩ (12 групп)"
                    }
                });

                assert(res.Value<bool>("created") && File.Exists(eomDwg), $"W6-2-03 EOM 12-group DWG not created: {res}");
                var sgMeta = res["schematic_graph_summary"] as JObject;
                assert(sgMeta != null && sgMeta.Value<int>("nodes_placed") == 29 && sgMeta.Value<int>("connections_routed") == 28,
                    $"W6-2-03 EOM summary invalid: {sgMeta}");
                assert(sgMeta.Value<int>("wire_symbol_intersections") == 0,
                    $"W6-2-03 EOM has wire-through-UGO collisions: {sgMeta}");

                var warnings = new List<string>();
                var doc = DwgHelpers.LoadDocument(eomDwg, warnings);
                var qRep = DrawingQualityScorer.EvaluateDocument(doc, DrawingStandardProfile.ResolveFromToken("RU_GOST"));
                int score = qRep.Value<int>("score");
                int paperCol = qRep.Value<int>("paper_space_collisions");
                int textOv = qRep.Value<int>("text_overlaps");
                assert(score >= 80 && paperCol == 0 && textOv == 0,
                    $"W6-2-03 EOM quality check failed: score={score}, paperCol={paperCol}, textOv={textOv}, report={qRep}");
            }

            // 2. P&ID Pump & Heat-Exchanger Skid (15 elements, ISO_5457, with deliberate crossing for bridge arc test)
            {
                var pidNodes = new JArray
                {
                    new JObject { ["id"] = "TK1", ["symbol"] = "tank", ["tag"] = "Е-1", ["label"] = "Бак 5м3", ["col"] = 0, ["row"] = 0 },
                    new JObject { ["id"] = "V1",  ["symbol"] = "valve_gate", ["tag"] = "ЗД-1", ["label"] = "Ду80", ["col"] = 1, ["row"] = 0 },
                    new JObject { ["id"] = "F1",  ["symbol"] = "filter", ["tag"] = "Ф-1", ["label"] = "ФС-80", ["col"] = 2, ["row"] = 0 },
                    new JObject { ["id"] = "P1",  ["symbol"] = "pump", ["tag"] = "Н-1", ["label"] = "Насос осн.", ["col"] = 3, ["row"] = 0 },
                    new JObject { ["id"] = "CV1", ["symbol"] = "check_valve", ["tag"] = "КО-1", ["label"] = "Ду80", ["col"] = 4, ["row"] = 0 },
                    new JObject { ["id"] = "RV1", ["symbol"] = "control_valve", ["tag"] = "КР-1", ["label"] = "Kv=25", ["col"] = 5, ["row"] = 0 },
                    new JObject { ["id"] = "HX1", ["symbol"] = "heat_exchanger", ["tag"] = "ТО-1", ["label"] = "150 кВт", ["col"] = 6, ["row"] = 0 },
                    new JObject { ["id"] = "V2",  ["symbol"] = "valve_gate", ["tag"] = "ЗД-2", ["label"] = "Ду80", ["col"] = 7, ["row"] = 0 },
                    new JObject { ["id"] = "P2",  ["symbol"] = "pump", ["tag"] = "Н-2", ["label"] = "Насос рез.", ["col"] = 3, ["row"] = 1 },
                    new JObject { ["id"] = "CV2", ["symbol"] = "check_valve", ["tag"] = "КО-2", ["label"] = "Ду80", ["col"] = 4, ["row"] = 1 },
                    new JObject { ["id"] = "BV1", ["symbol"] = "balancing_valve", ["tag"] = "КБ-1", ["label"] = "Ду65", ["col"] = 5, ["row"] = 1 },
                    new JObject { ["id"] = "PI1", ["symbol"] = "pi", ["tag"] = "PI-1", ["label"] = "0-10 бар", ["col"] = 3, ["row"] = -1 },
                    new JObject { ["id"] = "TI1", ["symbol"] = "ti", ["tag"] = "TI-1", ["label"] = "0-120 °C", ["col"] = 6, ["row"] = -1 },
                    new JObject { ["id"] = "FI1", ["symbol"] = "fi", ["tag"] = "FI-1", ["label"] = "м3/ч", ["col"] = 5, ["row"] = -1 },
                    new JObject { ["id"] = "PDT1",["symbol"] = "pdt", ["tag"] = "PDT-1", ["label"] = "ΔP", ["col"] = 2, ["row"] = -1 }
                };
                var pidConns = new JArray
                {
                    new JObject { ["from"] = "TK1.out", ["to"] = "V1.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "V1.out", ["to"] = "F1.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "F1.out", ["to"] = "P1.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "P1.out", ["to"] = "CV1.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "CV1.out", ["to"] = "RV1.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "RV1.out", ["to"] = "HX1.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "HX1.out", ["to"] = "V2.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "F1.bottom", ["to"] = "P2.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "P2.out", ["to"] = "CV2.in", ["label"] = "Ду80" },
                    new JObject { ["from"] = "CV2.out", ["to"] = "BV1.in", ["label"] = "Ду65" },
                    new JObject { ["from"] = "BV1.out", ["to"] = "HX1.bottom", ["label"] = "Ду65" },
                    new JObject { ["from"] = "P1.top", ["to"] = "PI1.in" },
                    new JObject { ["from"] = "HX1.top", ["to"] = "TI1.in" },
                    new JObject { ["from"] = "RV1.ctrl", ["to"] = "FI1.in" },
                    new JObject { ["from"] = "F1.top", ["to"] = "PDT1.in" },
                    // Deliberate crossing from PI1 to BV1 to verify bridge jumper / obstacle avoidance
                    new JObject { ["from"] = "P2.top", ["to"] = "FI1.left" }
                };

                string pidDwg = Path.Combine(testDir, "pid_15_elements_skid.dwg");
                var resPid = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = pidDwg,
                    ["standard_profile"] = "ISO_5457",
                    ["scale"] = "1:1",
                    ["schematic_graph"] = new JObject
                    {
                        ["discipline"] = "pid",
                        ["layout_mode"] = "left_right",
                        ["title"] = "P&ID Pumping & Heat Exchange Skid",
                        ["nodes"] = pidNodes,
                        ["connections"] = pidConns
                    },
                    ["sheet"] = new JObject
                    {
                        ["name"] = "Sheet 1",
                        ["format"] = "A2",
                        ["orientation"] = "landscape",
                        ["drawing_title"] = "P&ID Pumping Skid"
                    }
                });

                assert(resPid.Value<bool>("created") && File.Exists(pidDwg), $"W6-2-03 P&ID DWG not created: {resPid}");
                var pidMeta = resPid["schematic_graph_summary"] as JObject;
                assert(pidMeta != null && pidMeta.Value<int>("nodes_placed") == 15 && pidMeta.Value<int>("connections_routed") == 16,
                    $"W6-2-03 P&ID summary invalid: {pidMeta}");
                assert(pidMeta.Value<int>("wire_symbol_intersections") == 0,
                    $"W6-2-03 P&ID has wire-through-UGO collisions: {pidMeta}");

                var warnings = new List<string>();
                var docPid = DwgHelpers.LoadDocument(pidDwg, warnings);
                var qPid = DrawingQualityScorer.EvaluateDocument(docPid, DrawingStandardProfile.ResolveFromToken("ISO_5457"));
                int scorePid = qPid.Value<int>("score");
                int paperColPid = qPid.Value<int>("paper_space_collisions");
                int textOvPid = qPid.Value<int>("text_overlaps");
                assert(scorePid >= 80 && paperColPid == 0 && textOvPid == 0,
                    $"W6-2-03 P&ID quality check failed: score={scorePid}, paperCol={paperColPid}, textOv={textOvPid}, report={qPid}");
            }

            // 3. Pneumatic circuit + custom template block with auto-detected ports (ASME_Y14)
            {
                string tplDwg = Path.Combine(testDir, "custom_ugo_library.dwg");
                DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = tplDwg,
                    ["blocks"] = new JArray
                    {
                        new JObject
                        {
                            ["name"] = "CORP_PRESSURE_REG",
                            ["entities"] = new JArray
                            {
                                new JObject { ["type"] = "rect", ["p1"] = new JArray(-6, -4), ["p2"] = new JArray(6, 4) },
                                new JObject { ["type"] = "line", ["p1"] = new JArray(-10, 0), ["p2"] = new JArray(-6, 0) },
                                new JObject { ["type"] = "line", ["p1"] = new JArray(6, 0), ["p2"] = new JArray(10, 0) }
                            }
                        }
                    },
                    ["entities"] = new JArray
                    {
                        new JObject { ["type"] = "insert", ["name"] = "CORP_PRESSURE_REG", ["pos"] = new JArray(0, 0) }
                    }
                });

                string pneuDwg = Path.Combine(testDir, "pneumatic_custom_block.dwg");
                var resPneu = DwgBuilder.BuildDrawing(new JObject
                {
                    ["output_path"] = pneuDwg,
                    ["standard_profile"] = "ASME_Y14",
                    ["scale"] = "1:1",
                    ["schematic_graph"] = new JObject
                    {
                        ["discipline"] = "pneumatic",
                        ["layout_mode"] = "left_right",
                        ["template_dwg_path"] = tplDwg,
                        ["title"] = "Pneumatic Actuator Control",
                        ["nodes"] = new JArray
                        {
                            new JObject { ["id"] = "PR1", ["symbol"] = "CORP_PRESSURE_REG", ["tag"] = "PR-1", ["label"] = "6 bar" },
                            new JObject { ["id"] = "DV1", ["symbol"] = "directional_valve", ["tag"] = "5/2", ["label"] = "24VDC" },
                            new JObject { ["id"] = "TH1", ["symbol"] = "throttle", ["tag"] = "DR-1", ["label"] = "Flow" },
                            new JObject { ["id"] = "CYL1", ["symbol"] = "cylinder", ["tag"] = "CYL-1", ["label"] = "D50x200" }
                        },
                        ["connections"] = new JArray
                        {
                            new JObject { ["from"] = "PR1.out", ["to"] = "DV1.in", ["label"] = "P" },
                            new JObject { ["from"] = "DV1.out", ["to"] = "TH1.in", ["label"] = "A" },
                            new JObject { ["from"] = "TH1.out", ["to"] = "CYL1.in", ["label"] = "A1" }
                        }
                    }
                });

                assert(resPneu.Value<bool>("created") && File.Exists(pneuDwg), $"W6-2-03 Pneumatic DWG not created: {resPneu}");
                var pMeta = resPneu["schematic_graph_summary"] as JObject;
                assert(pMeta != null && pMeta.Value<int>("nodes_placed") == 4 && pMeta.Value<int>("custom_template_blocks_used") >= 1,
                    $"W6-2-03 Pneumatic custom template block not used: {pMeta}");
            }
        }

        public static void RunTemplateExtractorTests(string outDir, Action<bool, string> assert)
        {
            string testDir = Path.Combine(outDir, "w6_template_extractor");
            Directory.CreateDirectory(testDir);

            // Build 2 sample corporate DWG drawings with custom layers, title block, and applied UGO blocks
            string sample1 = Path.Combine(testDir, "corp_sample_1.dwg");
            DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = sample1,
                ["standard_profile"] = "RU_GOST",
                ["layers"] = new JArray
                {
                    new JObject { ["name"] = "КБ_Стены", ["color"] = 7, ["lineweight_mm"] = 0.50, ["linetype"] = "Continuous" },
                    new JObject { ["name"] = "КБ_Оборудование", ["color"] = 5, ["lineweight_mm"] = 0.35, ["linetype"] = "Continuous" },
                    new JObject { ["name"] = "КБ_Текст", ["color"] = 2, ["lineweight_mm"] = 0.25, ["linetype"] = "Continuous" }
                },
                ["blocks"] = new JArray
                {
                    new JObject
                    {
                        ["name"] = "КБ_УГО_Насос",
                        ["entities"] = new JArray
                        {
                            new JObject { ["type"] = "circle", ["center"] = new JArray(0, 0), ["radius"] = 5 },
                            new JObject { ["type"] = "line", ["p1"] = new JArray(-8, 0), ["p2"] = new JArray(-5, 0) },
                            new JObject { ["type"] = "line", ["p1"] = new JArray(5, 0), ["p2"] = new JArray(8, 0) }
                        }
                    }
                },
                ["entities"] = new JArray
                {
                    new JObject { ["type"] = "line", ["layer"] = "КБ_Стены", ["p1"] = new JArray(0, 0), ["p2"] = new JArray(100, 0) },
                    new JObject { ["type"] = "text", ["layer"] = "КБ_Текст", ["pos"] = new JArray(50, 20), ["text"] = "Насосная", ["height"] = 3.5 },
                    new JObject { ["type"] = "insert", ["layer"] = "КБ_Оборудование", ["name"] = "КБ_УГО_Насос", ["pos"] = new JArray(50, 0) }
                },
                ["gost_sheet"] = new JObject
                {
                    ["name"] = "Лист 1",
                    ["format"] = "A3",
                    ["orientation"] = "landscape",
                    ["form"] = 3,
                    ["organization"] = "АО «НИИ Проектинжиниринг»",
                    ["code"] = "КБ-2026-ОВ-01",
                    ["drawing_title"] = "Эталонный лист"
                }
            });

            string sample2 = Path.Combine(testDir, "corp_sample_2.dwg");
            DwgBuilder.BuildDrawing(new JObject
            {
                ["output_path"] = sample2,
                ["standard_profile"] = "RU_GOST",
                ["layers"] = new JArray
                {
                    new JObject { ["name"] = "КБ_Стены", ["color"] = 7, ["lineweight_mm"] = 0.50 },
                    new JObject { ["name"] = "КБ_Оси", ["color"] = 1, ["lineweight_mm"] = 0.18, ["linetype"] = "CENTER" }
                },
                ["entities"] = new JArray
                {
                    new JObject { ["type"] = "line", ["layer"] = "КБ_Оси", ["p1"] = new JArray(0, -10), ["p2"] = new JArray(0, 100) }
                }
            });

            var res = DwgTemplateExtractor.ExtractTemplate(new JObject
            {
                ["file_paths"] = new JArray(sample1, sample2)
            });

            assert(res.Value<int>("files_analyzed") == 2, $"W6-2-04 expected 2 files analyzed: {res}");
            var layers = res["layers"] as JArray;
            assert(layers != null && layers.OfType<JObject>().Any(l => l.Value<string>("name") == "КБ_Стены") &&
                   layers.OfType<JObject>().Any(l => l.Value<string>("name") == "КБ_Оси"),
                $"W6-2-04 missing corporate layers: {layers}");

            var kbText = layers.OfType<JObject>().FirstOrDefault(l => l.Value<string>("name") == "КБ_Текст");
            assert(kbText != null && kbText.Value<string>("inferred_role") == "text",
                $"W6-2-04 expected inferred_role='text' on КБ_Текст: {kbText}");

            var tStyles = res["text_styles"] as JArray;
            var dStyles = res["dim_styles"] as JArray;
            assert(tStyles != null && tStyles.Count >= 1 && dStyles != null && dStyles.Count >= 1,
                $"W6-2-04 missing text/dim styles: {res}");

            var titleBlocks = res["title_blocks"] as JArray;
            assert(titleBlocks != null && titleBlocks.Count >= 1,
                $"W6-2-04 expected detected title block with attribute map: {titleBlocks}");
            var tb0 = titleBlocks[0] as JObject;
            assert(tb0 != null && tb0["attribute_tags"] is JArray tbAttrs && tbAttrs.Count >= 3,
                $"W6-2-04 title block missing attribute_tags: {tb0}");

            var symBlocks = res["symbol_blocks"] as JArray;
            var pumpBlk = symBlocks?.OfType<JObject>().FirstOrDefault(b => b.Value<string>("name") == "КБ_УГО_Насос");
            assert(pumpBlk != null, $"W6-2-04 missing UGO symbol block КБ_УГО_Насос: {symBlocks}");
            var ports = pumpBlk["port_candidates"] as JArray;
            assert(ports != null && ports.Count >= 2 &&
                   Math.Abs(pumpBlk.Value<double>("width") - 16.0) < 0.5,
                $"W6-2-04 expected width~16 and >=2 port_candidates on КБ_УГО_Насос: {pumpBlk}");
        }
    }
}
