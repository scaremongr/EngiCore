using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using AiDwgCore.Builder;
using AiDwgCore.Builder.Macros;
using AiDwgCore.Core;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Spatial
{
    /// <summary>
    /// Geometry-closed MEP Engineering Calculator (op: "analyze_mep_network").
    /// Traces real connected cable/pipe/duct graphs directly from DWG geometry (including rooms from XRef),
    /// computes exact branch lengths, bend/tee counts, and connected equipment, then runs deterministic
    /// RF normative sizing calculations:
    /// - mode="electrical": PUE-7 / GOST 32144 current, breaker selection, Cu/Al cable cross-section & voltage drop dU%.
    /// - mode="hvac": SP 60.13330 air velocity, standard GOST duct diameter, Darcy-Weisbach/Altshul pressure drop dP (Pa).
    /// - mode="plumbing": SP 30/32.13330 water/sewer velocity, DN sizing, head loss dH (m H2O) & gravity slope.
    /// Optionally writes GOST callout leaders + calculation schedule table directly back into an output DWG!
    /// </summary>
    internal static class MepNetworkAnalyzer
    {
        private static readonly double[] StandardBreakersA = { 6, 10, 16, 20, 25, 32, 40, 50, 63, 80, 100, 125, 160, 200, 250 };
        private static readonly (double mm2, double maxCuA, double maxAlA)[] StandardCables =
        {
            (1.5, 19, 0), (2.5, 27, 20), (4.0, 38, 28), (6.0, 46, 36), (10.0, 70, 50),
            (16.0, 85, 65), (25.0, 115, 85), (35.0, 135, 105), (50.0, 175, 135),
            (70.0, 215, 165), (95.0, 260, 200), (120.0, 300, 230)
        };
        private static readonly int[] StandardDuctsMm = { 100, 125, 160, 200, 250, 315, 355, 400, 450, 500, 560, 630, 710, 800, 900, 1000 };
        private static readonly int[] StandardPipesDn = { 15, 20, 25, 32, 40, 50, 65, 80, 100, 125, 150, 200, 250, 300 };

        private sealed class NetEdge
        {
            public XY A;
            public XY B;
            public double LengthMm;
            public string Layer;
        }

        private sealed class NetComponent
        {
            public int Id;
            public string Layer;
            public List<NetEdge> Edges = new List<NetEdge>();
            public double TotalLengthM;
            public int BendCount;
            public int TeeCount;
            public XY MidPoint;
            public Box2D Bounds;
            public List<string> ConnectedBlocks = new List<string>();
        }

        public static JObject AnalyzeMepNetwork(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            string layoutName = (req.Value<string>("layout") ?? "Model").Trim();
            string explicitMode = (req.Value<string>("mode") ?? req.Value<string>("discipline") ?? "").Trim().ToLowerInvariant();
            var explicitLayers = SpatialIndexer.ParseStringSet(req["network_layers"] ?? req["layers"]);
            // Auto-infer MEP discipline from requested layer names when caller omitted mode/discipline!
            string mode = explicitMode;
            if (string.IsNullOrEmpty(mode) && explicitLayers.Count > 0)
            {
                string joined = string.Join(" ", explicitLayers).ToUpperInvariant();
                if (joined.Contains("ВОЗДУХ") || joined.Contains("DUCT") || joined.Contains("HVAC") ||
                    System.Text.RegularExpressions.Regex.IsMatch(joined, @"(^|[^А-ЯЁA-Z0-9])(ОВ|ОВИК|ОВК|П\d|В\d)($|[^А-ЯЁA-Z0-9])"))
                    mode = "hvac";
                else if (joined.Contains("ТРУБ") || joined.Contains("PIPE") || joined.Contains("КАНАЛ") || joined.Contains("ВОДОПР") ||
                         System.Text.RegularExpressions.Regex.IsMatch(joined, @"(^|[^А-ЯЁA-Z0-9])(ВК|НВК|ХВС|ГВС|К1|К2|ТС)($|[^А-ЯЁA-Z0-9])"))
                    mode = "plumbing";
                else
                    mode = "electrical";
            }
            if (string.IsNullOrEmpty(mode)) mode = "electrical";

            string unitsStr = (req.Value<string>("units") ?? "").Trim().ToLowerInvariant();
            bool hasExplicitUnits = !string.IsNullOrEmpty(unitsStr) || req["unit_to_meters"] != null;
            double defaultUnitToM = (unitsStr == "m" || unitsStr == "meters") ? 1.0 : 0.001;
            double reserveFactor = Math.Max(1.0, req.Value<double?>("reserve_factor") ?? (mode == "electrical" ? 1.10 : 1.05));
            string annotateOutPath = (req.Value<string>("annotate_output_path") ?? req.Value<string>("output_annotated_dwg") ?? req.Value<string>("output_path") ?? "").Trim();
            bool allowProxySave = req.Value<bool?>("allow_proxy_save") ?? false;

            if (explicitLayers.Count == 0)
            {
                if (mode == "electrical" || mode == "eom")
                    explicitLayers = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "ЭОМ_Кабели", "ЭОМ_Сети", "ЭОМ", "CABLE", "НЭС" };
                else if (mode == "hvac" || mode == "ov")
                    explicitLayers = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "ОВ_Воздуховоды", "ОВ_Сети", "ОВ", "HVAC", "DUCT" };
                else if (mode == "plumbing" || mode == "vk")
                    explicitLayers = new HashSet<string>(StringComparer.OrdinalIgnoreCase) { "ВК_Трубы", "ВК_Сети", "НВК", "ВК", "PIPE", "Трасса_ВК" };
            }

            var warnings = new List<string>();
            using (var xrefCtx = XrefResolver.BeginScope(path, req))
            {
                var doc = DwgHelpers.LoadDocument(path, warnings, forMutation: !string.IsNullOrEmpty(annotateOutPath));
                double unitToM = req.Value<double?>("unit_to_meters")
                    ?? (hasExplicitUnits ? defaultUnitToM : DwgHelpers.GetUnitToMetersFromHeader(doc, 0.001));
                double defaultSnap = 0.045 / Math.Max(1e-6, unitToM); // 45 mm in drawing units (0.045 in meters)
                double minSnap = 0.005 / Math.Max(1e-6, unitToM);     // 5 mm in drawing units (0.005 in meters)
                double snapTol = Math.Max(minSnap, req.Value<double?>("snap_tolerance") ?? defaultSnap);
                double minEdgeLen = 0.001 / Math.Max(1e-6, unitToM);  // 1 mm in drawing units

                if (!string.IsNullOrEmpty(annotateOutPath))
                {
                    var proxies = DwgHelpers.DetectProxies(doc);
                    if (proxies.HasProxies && !allowProxySave)
                    {
                        warnings.Add($"Пропуск записи аннотированного DWG: в чертеже обнаружены прокси-объекты ({proxies.ProxyEntityCount + proxies.UnknownEntityCount} шт.). Укажите allow_proxy_save=true для сохранения.");
                        annotateOutPath = "";
                    }
                }
                var lay = SpatialIndexer.ResolveLayout(doc, layoutName);
                var tree = SpatialIndexer.BuildIndex(lay, expandBlocks: false, extractSegments: true, out var items, expandXrefs: true);

                // Extract all edges belonging to target MEP layers (prefer host entities, fallback to all)
                var edges = new List<NetEdge>();
                foreach (var it in items)
                {
                    if (!string.IsNullOrEmpty(it.XrefName)) continue; // analyze active drawing's networks
                    if (it.Segments == null || it.Segments.Count == 0) continue;
                    bool match = explicitLayers.Count == 0 ||
                                 explicitLayers.Any(l => it.LayerName.IndexOf(l, StringComparison.OrdinalIgnoreCase) >= 0);
                    if (!match) continue;
                    if (it.Entity is Insert) continue;

                    foreach (var s in it.Segments)
                    {
                        double d = GeometryMath2D.Distance(s.A, s.B);
                        if (d > minEdgeLen)
                            edges.Add(new NetEdge { A = s.A, B = s.B, LengthMm = d, Layer = it.LayerName });
                    }
                }

                var components = BuildNetworkComponents(edges, items, tree, snapTol, unitToM);

                // Run discipline-specific normative calculations
                var branchesJson = new JArray();
                var tableRows = new List<string[]>();
                string[] tableHeaders;
                string tableTitle;
                double totalRawLengthM = 0;
                double totalDesignLengthM = 0;
                int warningsCount = 0;
                string calcProfileId = "";
                double? resolvedVoltageV = null;
                double? resolvedRho = null;

                if (mode == "hvac" || mode == "ov")
                {
                    tableTitle = "Расчётная ведомость воздуховодов (СП 60.13330)";
                    tableHeaders = new[] { "Ветка", "Слой", "L расч., м", "Расход, м³/ч", "Сечение, мм", "v, м/с", "ΔP, Па" };
                    double defaultFlow = Math.Max(50.0, req.Value<double?>("flow_m3h") ?? 1200.0);
                    double maxVel = Math.Max(1.0, req.Value<double?>("max_velocity_ms") ?? 5.0);
                    double airDensity = 1.2; // kg/m3
                    double kinVisc = 1.51e-5; // m2/s
                    double roughM = 0.00015; // galvanized steel

                    foreach (var comp in components)
                    {
                        double lDesign = comp.TotalLengthM * reserveFactor;
                        totalRawLengthM += comp.TotalLengthM;
                        totalDesignLengthM += lDesign;

                        double qM3s = defaultFlow / 3600.0;
                        int chosenD = StandardDuctsMm.Last();
                        double vel = qM3s / (Math.PI * Math.Pow(chosenD * 0.001, 2) * 0.25);
                        foreach (int dMm in StandardDuctsMm)
                        {
                            double area = Math.PI * Math.Pow(dMm * 0.001, 2) * 0.25;
                            double v = qM3s / area;
                            chosenD = dMm;
                            vel = v;
                            if (v <= maxVel) break;
                        }
                        double dM = chosenD * 0.001;
                        double re = Math.Max(2300.0, vel * dM / kinVisc);
                        double lambda = 0.11 * Math.Pow(roughM / dM + 68.0 / re, 0.25);
                        double dynP = 0.5 * airDensity * vel * vel;
                        double dpFriction = lambda * (lDesign / dM) * dynP;
                        double zetaLocal = comp.BendCount * 0.35 + comp.TeeCount * 1.1 + 1.5;
                        double dpLocal = zetaLocal * dynP;
                        double dpTotal = dpFriction + dpLocal;
                        bool velWarn = vel > maxVel * 1.05;
                        if (velWarn) warningsCount++;

                        string label = FormattableString.Invariant($"Ø{chosenD} L={lDesign:0.0}м v={vel:0.0}м/с ΔP={dpTotal:0}Па");
                        branchesJson.Add(new JObject
                        {
                            ["branch_id"] = comp.Id,
                            ["layer"] = comp.Layer,
                            ["raw_length_m"] = Math.Round(comp.TotalLengthM, 2),
                            ["design_length_m"] = Math.Round(lDesign, 2),
                            ["bends"] = comp.BendCount,
                            ["tees"] = comp.TeeCount,
                            ["flow_m3h"] = Math.Round(defaultFlow, 1),
                            ["recommended_diameter_mm"] = chosenD,
                            ["velocity_ms"] = Math.Round(vel, 2),
                            ["pressure_drop_friction_pa"] = Math.Round(dpFriction, 1),
                            ["pressure_drop_local_pa"] = Math.Round(dpLocal, 1),
                            ["pressure_drop_total_pa"] = Math.Round(dpTotal, 1),
                            ["status"] = velWarn ? "warning_high_velocity" : "ok",
                            ["callout_text"] = label,
                            ["connected_blocks"] = new JArray(comp.ConnectedBlocks)
                        });
                        tableRows.Add(new[]
                        {
                            $"В-{comp.Id}", comp.Layer,
                            lDesign.ToString("0.0", CultureInfo.InvariantCulture),
                            defaultFlow.ToString("0", CultureInfo.InvariantCulture),
                            $"Ø{chosenD}",
                            vel.ToString("0.00", CultureInfo.InvariantCulture),
                            dpTotal.ToString("0.0", CultureInfo.InvariantCulture)
                        });
                    }
                }
                else if (mode == "plumbing" || mode == "vk")
                {
                    tableTitle = "Гидравлический расчёт трубопроводов (СП 30/32.13330)";
                    tableHeaders = new[] { "Участок", "Слой", "L расч., м", "Расход, л/с", "DN, мм", "v, м/с", "ΔH, м / i" };
                    double flowLs = Math.Max(0.05, req.Value<double?>("flow_ls") ?? 1.5);
                    double maxVel = Math.Max(0.3, req.Value<double?>("max_velocity_ms") ?? 1.5);
                    bool isSewer = req.Value<bool?>("is_gravity_sewer") ?? false;
                    double roughM = 0.00005; // PPR/PE smooth pipe

                    foreach (var comp in components)
                    {
                        double lDesign = comp.TotalLengthM * reserveFactor;
                        totalRawLengthM += comp.TotalLengthM;
                        totalDesignLengthM += lDesign;

                        double qM3s = flowLs * 0.001;
                        int chosenDn = isSewer ? 100 : StandardPipesDn.Last();
                        double vel = 0;
                        foreach (int dn in StandardPipesDn)
                        {
                            if (isSewer && dn < 100) continue;
                            double area = Math.PI * Math.Pow(dn * 0.001, 2) * 0.25;
                            double v = qM3s / area;
                            if (v <= maxVel) { chosenDn = dn; vel = v; break; }
                            vel = v;
                        }
                        double dM = chosenDn * 0.001;
                        double re = Math.Max(2300.0, vel * dM / 1.01e-6);
                        double lambda = 0.11 * Math.Pow(roughM / dM + 68.0 / re, 0.25);
                        double zetaLocal = comp.BendCount * 0.5 + comp.TeeCount * 1.2 + 1.0;
                        double headLossM = (lambda * (lDesign / dM) + zetaLocal) * (vel * vel) / (2.0 * 9.81);
                        double recSlope = chosenDn <= 100 ? 0.02 : (chosenDn <= 150 ? 0.008 : 0.007);

                        string label = isSewer
                            ? FormattableString.Invariant($"DN{chosenDn} L={lDesign:0.0}м i={recSlope:0.000}")
                            : FormattableString.Invariant($"DN{chosenDn} L={lDesign:0.0}м v={vel:0.00}м/с ΔH={headLossM:0.00}м");
                        branchesJson.Add(new JObject
                        {
                            ["branch_id"] = comp.Id,
                            ["layer"] = comp.Layer,
                            ["raw_length_m"] = Math.Round(comp.TotalLengthM, 2),
                            ["design_length_m"] = Math.Round(lDesign, 2),
                            ["bends"] = comp.BendCount,
                            ["tees"] = comp.TeeCount,
                            ["flow_ls"] = Math.Round(flowLs, 3),
                            ["recommended_dn_mm"] = chosenDn,
                            ["velocity_ms"] = Math.Round(vel, 2),
                            ["head_loss_m"] = Math.Round(headLossM, 3),
                            ["pressure_drop_kpa"] = Math.Round(headLossM * 9.81, 2),
                            ["recommended_gravity_slope"] = isSewer ? recSlope : 0.0,
                            ["status"] = vel > maxVel * 1.05 ? "warning_high_velocity" : "ok",
                            ["callout_text"] = label,
                            ["connected_blocks"] = new JArray(comp.ConnectedBlocks)
                        });
                        tableRows.Add(new[]
                        {
                            $"Т-{comp.Id}", comp.Layer,
                            lDesign.ToString("0.0", CultureInfo.InvariantCulture),
                            flowLs.ToString("0.00", CultureInfo.InvariantCulture),
                            $"DN{chosenDn}",
                            vel.ToString("0.00", CultureInfo.InvariantCulture),
                            isSewer ? FormattableString.Invariant($"i={recSlope:0.000}") : FormattableString.Invariant($"{headLossM:0.00} м")
                        });
                    }
                }
                else // electrical (default)
                {
                    var calcProfile = AiDwgCore.Core.EngineeringCalcProfile.Resolve(req.Value<string>("calc_profile"));
                    calcProfileId = calcProfile.Id;
                    tableTitle = "Кабельный журнал и расчёт потерь ΔU (ПУЭ-7 / ГОСТ 32144)";
                    tableHeaders = new[] { "Линия", "Слой", "L расч., м", "P, кВт", "I, А", "Кабель / Автомат", "ΔU, %" };
                    int phases = req.Value<int?>("phases") ?? 1;
                    double voltageV = req.Value<double?>("voltage_v")
                        ?? (phases == 3 ? calcProfile.ThreePhaseVoltageV : calcProfile.SinglePhaseVoltageV);
                    double cosPhi = Math.Max(0.5, Math.Min(1.0, req.Value<double?>("cos_phi") ?? calcProfile.DefaultCosPhi));
                    double maxDropPct = Math.Max(1.0, req.Value<double?>("max_voltage_drop_pct") ?? calcProfile.DefaultMaxDropPct);
                    bool isAl = (req.Value<string>("conductor") ?? "Cu").Trim().Equals("Al", StringComparison.OrdinalIgnoreCase);
                    double rho = isAl ? calcProfile.RhoAlOhmMm2PerM : calcProfile.RhoCuOhmMm2PerM; // Ohm*mm2/m
                    resolvedVoltageV = voltageV;
                    resolvedRho = rho;
                    double defaultPowerKw = req.Value<double?>("power_kw") ?? 0.0;
                    double perUnitKw = req.Value<double?>("power_per_unit_kw") ?? 0.35;

                    foreach (var comp in components)
                    {
                        double lDesign = comp.TotalLengthM * reserveFactor;
                        totalRawLengthM += comp.TotalLengthM;
                        totalDesignLengthM += lDesign;

                        int loads = Math.Max(1, comp.ConnectedBlocks.Count(b => b.IndexOf("PANEL", StringComparison.OrdinalIgnoreCase) < 0));
                        double pKw = defaultPowerKw > 0 ? defaultPowerKw : Math.Max(0.5, loads * perUnitKw);
                        double iCalc = phases == 3
                            ? (pKw * 1000.0) / (Math.Sqrt(3.0) * voltageV * cosPhi)
                            : (pKw * 1000.0) / (voltageV * cosPhi);

                        double breakerA = StandardBreakersA.FirstOrDefault(b => b >= iCalc * 1.15);
                        bool breakerOverflow = false;
                        if (breakerA <= 0)
                        {
                            breakerA = StandardBreakersA.Last();
                            breakerOverflow = true;
                        }

                        double kPhase = phases == 3 ? Math.Sqrt(3.0) : 2.0;
                        double chosenMm2 = StandardCables.Last().mm2;
                        double actualDropPct = (kPhase * iCalc * lDesign * rho * cosPhi / chosenMm2) / voltageV * 100.0;
                        bool cableOverflow = true;
                        foreach (var c in StandardCables)
                        {
                            double ampacity = isAl ? c.maxAlA : c.maxCuA;
                            if (ampacity < breakerA) continue;
                            cableOverflow = false;
                            // Voltage drop formula: 1-ph: 2 * I * L * rho / S; 3-ph: sqrt(3) * I * L * rho / S
                            double duV = kPhase * iCalc * lDesign * rho * cosPhi / c.mm2;
                            double duPct = (duV / voltageV) * 100.0;
                            chosenMm2 = c.mm2;
                            actualDropPct = duPct;
                            if (duPct <= maxDropPct) break;
                        }

                        bool dropWarn = actualDropPct > maxDropPct || breakerOverflow || cableOverflow;
                        if (dropWarn) warningsCount++;
                        string statusStr = (breakerOverflow || cableOverflow)
                            ? "warning_exceeds_catalog"
                            : (actualDropPct > maxDropPct ? "warning_high_voltage_drop" : "ok");
                        if (breakerOverflow || cableOverflow)
                        {
                            warnings.Add($"Линия #{comp.Id} (I={iCalc:0.0} А): ток/автомат превышает стандартный каталог до 250А/120мм² ({(isAl ? "Al" : "Cu")}) — требуется ручной расчёт параллельных кабелей или шинопровода.");
                        }
                        string cableMark = isAl
                            ? $"АВВГнг(А)-LS {(phases == 3 ? 5 : 3)}х{chosenMm2.ToString(CultureInfo.InvariantCulture)}"
                            : $"ВВГнг(А)-LS {(phases == 3 ? 5 : 3)}х{chosenMm2.ToString(CultureInfo.InvariantCulture)}";
                        string label = FormattableString.Invariant($"{cableMark} L={lDesign:0.0}м QF{breakerA:0}А ΔU={actualDropPct:0.00}%");

                        branchesJson.Add(new JObject
                        {
                            ["branch_id"] = comp.Id,
                            ["layer"] = comp.Layer,
                            ["raw_length_m"] = Math.Round(comp.TotalLengthM, 2),
                            ["design_length_m"] = Math.Round(lDesign, 2),
                            ["power_kw"] = Math.Round(pKw, 2),
                            ["current_a"] = Math.Round(iCalc, 2),
                            ["recommended_breaker_a"] = breakerA,
                            ["recommended_cable"] = cableMark,
                            ["section_mm2"] = chosenMm2,
                            ["voltage_drop_pct"] = Math.Round(actualDropPct, 2),
                            ["calc_profile"] = calcProfileId,
                            ["voltage_v"] = voltageV,
                            ["rho_ohm_mm2_m"] = rho,
                            ["status"] = statusStr,
                            ["callout_text"] = label,
                            ["connected_blocks"] = new JArray(comp.ConnectedBlocks)
                        });
                        tableRows.Add(new[]
                        {
                            $"Гр.{comp.Id}", comp.Layer,
                            lDesign.ToString("0.0", CultureInfo.InvariantCulture),
                            pKw.ToString("0.00", CultureInfo.InvariantCulture),
                            iCalc.ToString("0.0", CultureInfo.InvariantCulture),
                            $"{cableMark} / {breakerA:0}А",
                            actualDropPct.ToString("0.00", CultureInfo.InvariantCulture)
                        });
                    }
                }

                // Optional write-back into DWG: callout leaders + GOST calculation schedule table!
                string savedAnnotatedPath = "";
                if (!string.IsNullOrEmpty(annotateOutPath) && components.Count > 0)
                {
                    bool allowProxyAnnotSave = req.Value<bool?>("allow_proxy_save") ?? false;
                    var proxies = DwgHelpers.DetectProxies(doc);
                    if (proxies.HasProxies && !allowProxyAnnotSave)
                    {
                        return new JObject
                        {
                            ["needs_autocad_backend"] = true,
                            ["has_proxies"] = true,
                            ["proxy_entity_count"] = proxies.ProxyEntityCount,
                            ["unknown_entity_count"] = proxies.UnknownEntityCount,
                            ["complex_table_count"] = proxies.ComplexTableCount,
                            ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                            ["reason"] = "В чертеже обнаружены прокси-объекты (СПДС/Civil 3D/MagiCAD) — запись расчётных выносок и таблицы в DWG заблокирована для защиты прокси (укажите allow_proxy_save=true или уберите annotate_output_path)."
                        };
                    }

                    double scaleDenom = req.Value<double?>("scale_denominator") ?? 100.0;
                    var calloutLayer = GostStandards.EnsureLayer(doc, "СПДС_Расчёт_Выноски", 5, 0.25, "Continuous", true);
                    // Include full layout + XRef extents so the calculation schedule table never overlaps the plan!
                    var modelBounds = Box2D.Empty;
                    foreach (var it in items)
                        if (it.WorldBounds.IsValid) modelBounds.Include(it.WorldBounds);

                    for (int i = 0; i < components.Count; i++)
                    {
                        var comp = components[i];
                        modelBounds.Include(comp.Bounds);
                        string txt = branchesJson[i].Value<string>("callout_text");
                        string topLine = txt;
                        string underLine = "";
                        int splitIdx = txt.IndexOf(" L=", StringComparison.Ordinal);
                        if (splitIdx > 0)
                        {
                            topLine = txt.Substring(0, splitIdx).Trim();
                            underLine = txt.Substring(splitIdx + 1).Trim();
                        }
                        var ldrSpec = new JObject
                        {
                            ["target"] = new JArray(comp.MidPoint.X, comp.MidPoint.Y),
                            ["landing"] = new JArray(comp.MidPoint.X + 7.0 * scaleDenom, comp.MidPoint.Y + 7.0 * scaleDenom),
                            ["text"] = topLine,
                            ["under_text"] = underLine,
                            ["arrow"] = "dot",
                            ["layer"] = calloutLayer.Name
                        };
                        var ldrEnts = PrimitiveBuilder.BuildGostLeader(doc, ldrSpec, scaleDenom);
                        foreach (var e in ldrEnts)
                        {
                            e.Layer = calloutLayer;
                            lay.Block.Entities.Add(e);
                        }
                    }

                    // Nudge newly added MEP branch callouts clear of room tags / equipment labels
                    if (components.Count > 0)
                        AnnotationLayoutSolver.ResolveOverlaps(lay.Block);

                    if (tableRows.Count > 0 && modelBounds.IsValid)
                    {
                        // Prefer docking the calculation schedule neatly onto Paper Space (top_right inside sheet frame)
                        // when a GOST Paper Space layout exists — avoids chopping 80% of the table outside the Viewport!
                        var paperLay = DwgHelpers.GetLayouts(doc)
                            .FirstOrDefault(l => l.IsPaperSpace &&
                                l.Block.Entities.Count(e => e != null && !(e is Viewport vp && vp.RepresentsPaper)) >= 2);
                        if (paperLay != null)
                        {
                            double pW = paperLay.LayoutObj?.MaxLimits.X > 150 ? paperLay.LayoutObj.MaxLimits.X : 420.0;
                            double pH = paperLay.LayoutObj?.MaxLimits.Y > 150 ? paperLay.LayoutObj.MaxLimits.Y : 297.0;
                            double[] colW = { 13, 22, 16, 15, 20, 34, 16 }; // 136 mm total; wide "Сечение, мм" header avoids wrap
                            double totalTblW = colW.Sum();
                            double tx = Math.Max(24.0, pW - 8.0 - totalTblW);
                            double ty = pH - 16.0;
                            var tblSpec = new JObject
                            {
                                ["title"] = tableTitle,
                                ["origin"] = new JArray(tx, ty),
                                ["headers"] = new JArray(tableHeaders),
                                ["col_widths"] = new JArray(colW),
                                ["rows"] = new JArray(tableRows.Select(r => new JArray(r))),
                                ["layer"] = "СПДС_Таблицы"
                            };
                            var tbl = GostTableGenerator.BuildTable(doc, tblSpec, 1.0);
                            if (tbl != null)
                            {
                                paperLay.Block.Entities.Add(tbl);
                                // Shrink/shift single main Viewport left if it overlaps the newly docked table
                                var mainVp = paperLay.Block.Entities.OfType<Viewport>()
                                    .FirstOrDefault(v => v != null && !v.RepresentsPaper && v.Width > 40);
                                if (mainVp != null)
                                {
                                    double vpRight = mainVp.Center.X + mainVp.Width * 0.5;
                                    if (vpRight > tx - 4.0)
                                    {
                                        double vpLeft = mainVp.Center.X - mainVp.Width * 0.5;
                                        double newW = Math.Max(80.0, (tx - 5.0) - vpLeft);
                                        mainVp.Width = newW;
                                        mainVp.Center = new XYZ(vpLeft + newW * 0.5, mainVp.Center.Y, mainVp.Center.Z);
                                    }
                                }
                            }
                        }
                        else
                        {
                            var tblSpec = new JObject
                            {
                                ["title"] = tableTitle,
                                ["origin"] = new JArray(modelBounds.MaxX + 18.0 * scaleDenom, modelBounds.MaxY),
                                ["headers"] = new JArray(tableHeaders),
                                ["col_widths"] = new JArray(16, 28, 18, 18, 18, 38, 18),
                                ["rows"] = new JArray(tableRows.Select(r => new JArray(r))),
                                ["layer"] = "СПДС_Таблицы"
                            };
                            var tbl = GostTableGenerator.BuildTable(doc, tblSpec, scaleDenom);
                            if (tbl != null) lay.Block.Entities.Add(tbl);
                        }
                    }

                    DwgHelpers.SaveDocument(doc, annotateOutPath, warnings);
                    savedAnnotatedPath = annotateOutPath;
                }

                var summaryObj = new JObject
                {
                    ["engine"] = "AiDwgCore Geometry-Linked MEP Calculator",
                    ["mode"] = mode,
                    ["layout"] = lay.Name,
                    ["branches_count"] = components.Count,
                    ["total_raw_length_m"] = Math.Round(totalRawLengthM, 2),
                    ["total_design_length_m"] = Math.Round(totalDesignLengthM, 2),
                    ["reserve_factor"] = reserveFactor,
                    ["warnings_count"] = warningsCount,
                    ["branches"] = branchesJson,
                    ["annotated_dwg_path"] = savedAnnotatedPath,
                    ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                    ["parser_warnings"] = new JArray(warnings)
                };
                if (!string.IsNullOrEmpty(calcProfileId))
                {
                    summaryObj["calc_profile"] = calcProfileId;
                    summaryObj["voltage_v"] = resolvedVoltageV.Value;
                    summaryObj["rho_ohm_mm2_m"] = resolvedRho.Value;
                }
                return summaryObj;
            }
        }

        private static List<NetComponent> BuildNetworkComponents(
            List<NetEdge> edges,
            List<SpatialItem> allItems,
            RTree2D<SpatialItem> tree,
            double snapTol,
            double unitToM)
        {
            var result = new List<NetComponent>();
            if (edges.Count == 0) return result;

            int n = edges.Count;
            int[] parent = Enumerable.Range(0, n).ToArray();
            int Find(int x) { while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; } return x; }
            void Union(int a, int b) { int ra = Find(a), rb = Find(b); if (ra != rb) parent[ra] = rb; }

            // Connect edges sharing endpoints (or T-junctions) within snapTol on compatible layers using R-tree (avoids O(N^2))
            var edgeEntries = new List<RTreeEntry<int>>(n);
            for (int i = 0; i < n; i++)
            {
                var eb = Box2D.Empty;
                eb.Include(edges[i].A);
                eb.Include(edges[i].B);
                edgeEntries.Add(new RTreeEntry<int>(eb, i));
            }
            var edgeTree = RTree2D<int>.BuildFrom(edgeEntries);

            for (int i = 0; i < n; i++)
            {
                var qBox = edgeEntries[i].Bounds.Inflate(snapTol + 1e-4);
                foreach (var hit in edgeTree.Query(qBox))
                {
                    int j = hit.Value;
                    if (j <= i) continue;
                    // Keep distinct MEP layers separate unless identical (case-insensitive)
                    if (!string.Equals(edges[i].Layer, edges[j].Layer, StringComparison.OrdinalIgnoreCase))
                        continue;
                    bool touch =
                        GeometryMath2D.Distance(edges[i].A, edges[j].A) <= snapTol ||
                        GeometryMath2D.Distance(edges[i].A, edges[j].B) <= snapTol ||
                        GeometryMath2D.Distance(edges[i].B, edges[j].A) <= snapTol ||
                        GeometryMath2D.Distance(edges[i].B, edges[j].B) <= snapTol ||
                        GeometryMath2D.DistancePointToSegment(edges[i].A, edges[j].A, edges[j].B, out _) <= snapTol ||
                        GeometryMath2D.DistancePointToSegment(edges[i].B, edges[j].A, edges[j].B, out _) <= snapTol ||
                        GeometryMath2D.DistancePointToSegment(edges[j].A, edges[i].A, edges[i].B, out _) <= snapTol ||
                        GeometryMath2D.DistancePointToSegment(edges[j].B, edges[i].A, edges[i].B, out _) <= snapTol;
                    if (touch) Union(i, j);
                }
            }

            var groups = new Dictionary<int, List<NetEdge>>();
            for (int i = 0; i < n; i++)
            {
                int r = Find(i);
                if (!groups.TryGetValue(r, out var lst)) groups[r] = lst = new List<NetEdge>();
                lst.Add(edges[i]);
            }

            int cid = 1;
            foreach (var grp in groups.Values.OrderByDescending(g => g.Sum(e => e.LengthMm)))
            {
                var comp = new NetComponent
                {
                    Id = cid++,
                    Layer = grp[0].Layer,
                    Edges = grp,
                    TotalLengthM = grp.Sum(e => e.LengthMm) * unitToM,
                    Bounds = Box2D.Empty
                };

                // Count degree & deflection angles of snapped graph vertices:
                // only count a bend at deg==2 if the turn angle exceeds 20 deg (ignores collinear/arc tessellation!)
                var nodePts = new List<XY>();
                var nodeDirs = new List<List<XY>>();
                int AddNode(XY p, XY otherEnd)
                {
                    double vx = otherEnd.X - p.X, vy = otherEnd.Y - p.Y;
                    double vl = Math.Sqrt(vx * vx + vy * vy);
                    var dir = vl > 1e-9 ? new XY(vx / vl, vy / vl) : new XY(1, 0);
                    for (int k = 0; k < nodePts.Count; k++)
                        if (GeometryMath2D.Distance(nodePts[k], p) <= snapTol)
                        {
                            nodeDirs[k].Add(dir);
                            return k;
                        }
                    nodePts.Add(p);
                    nodeDirs.Add(new List<XY> { dir });
                    return nodePts.Count - 1;
                }

                foreach (var e in grp)
                {
                    comp.Bounds.Include(e.A);
                    comp.Bounds.Include(e.B);
                    AddNode(e.A, e.B);
                    AddNode(e.B, e.A);
                }

                // T-junction interior detection: if a branch endpoint touches the INTERIOR of a continuous trunk edge
                // (not its endpoints), add the trunk's two opposing directions so deg becomes 3 -> exact TeeCount!
                double endClearTol = Math.Max(snapTol * 1.5, 1e-3);
                for (int k = 0; k < nodePts.Count; k++)
                {
                    var p = nodePts[k];
                    foreach (var e in grp)
                    {
                        if (GeometryMath2D.Distance(p, e.A) <= endClearTol ||
                            GeometryMath2D.Distance(p, e.B) <= endClearTol)
                            continue;
                        if (GeometryMath2D.DistancePointToSegment(p, e.A, e.B, out _) <= snapTol)
                        {
                            double dx = e.B.X - e.A.X, dy = e.B.Y - e.A.Y;
                            double el = Math.Sqrt(dx * dx + dy * dy);
                            if (el > 1e-9)
                            {
                                nodeDirs[k].Add(new XY(dx / el, dy / el));
                                nodeDirs[k].Add(new XY(-dx / el, -dy / el));
                            }
                        }
                    }
                }

                for (int k = 0; k < nodeDirs.Count; k++)
                {
                    int deg = nodeDirs[k].Count;
                    if (deg == 2)
                    {
                        // Outgoing directions d0 and d1: straight line has dot == -1, 90° bend has dot == 0
                        double dot = nodeDirs[k][0].X * nodeDirs[k][1].X + nodeDirs[k][0].Y * nodeDirs[k][1].Y;
                        if (dot > -0.94) // deflection > ~20 degrees
                            comp.BendCount++;
                    }
                    else if (deg >= 3) comp.TeeCount++;
                }

                var longest = grp.OrderByDescending(e => e.LengthMm).First();
                comp.MidPoint = new XY((longest.A.X + longest.B.X) * 0.5, (longest.A.Y + longest.B.Y) * 0.5);

                // Discover connected equipment Insert blocks touching any edge of this branch
                var foundBlocks = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (var hit in tree.Query(comp.Bounds.Inflate(snapTol * 4.0)))
                {
                    var it = hit.Value;
                    if (it.EntityType != "INSERT" || !string.IsNullOrEmpty(it.XrefName)) continue;
                    var bc = it.WorldBounds.Center;
                    if (grp.Any(e => GeometryMath2D.DistancePointToSegment(bc, e.A, e.B, out _) <= Math.Max(snapTol * 3.0, Math.Max(it.WorldBounds.Width, it.WorldBounds.Height) * 0.7)))
                    {
                        string desc = string.IsNullOrEmpty(it.TextValue) ? it.BlockName : $"{it.BlockName}({it.TextValue})";
                        foundBlocks.Add(desc);
                    }
                }
                comp.ConnectedBlocks.AddRange(foundBlocks);
                result.Add(comp);
            }
            return result;
        }
    }
}
