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
        private static readonly double[] StandardBreakersA =
        {
            6, 10, 16, 20, 25, 32, 40, 50, 63, 80, 100, 125, 160, 200, 250, 315, 400, 500, 630, 800, 1000, 1250, 1600, 2000, 2500, 3200, 4000, 5000, 6300
        };
        private static readonly (double mm2, double maxCuA, double maxAlA)[] StandardCables =
        {
            // PUE-7, tables 1.3.4 and 1.3.5, three-core cable in a conduit: the same rows as ampacityOf in AiCalcRegistry.cpp.
            (1.5, 15, 0), (2.5, 21, 16), (4.0, 27, 21), (6.0, 34, 26), (10.0, 50, 38), (16.0, 70, 55), (25.0, 85, 65),
            (35.0, 100, 75), (50.0, 135, 105), (70.0, 175, 135), (95.0, 215, 165), (120.0, 250, 190), (150.0, 305, 235), (185.0, 350, 270)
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

        private sealed class NetTreeEdge
        {
            public int U;
            public int V;
            public double LengthM;
            public double FlowShare; // Cumulative fraction of root load flowing through this edge (0..1]
        }

        private sealed class SubBranchPath
        {
            public int LeafId;
            public double PathLengthM;
            public int BendCount;
            public int TeeCount;
            public double LeafShare;
            public List<NetTreeEdge> PathEdges = new List<NetTreeEdge>(); // ordered root -> leaf
        }

        private sealed class NetComponent
        {
            public int Id;
            public string Layer;
            public List<NetEdge> Edges = new List<NetEdge>();
            public double TotalLengthM;
            public double CriticalPathLengthM;
            public int BendCount;
            public int TeeCount;
            public XY MidPoint;
            public Box2D Bounds;
            public List<string> ConnectedBlocks = new List<string>();
            public List<SubBranchPath> SubBranches = new List<SubBranchPath>();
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
            double defaultUnitToM = BoqTakeoffEngine.ParseUnitToMeters(unitsStr) ?? 0.001;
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
            var assumptions = new List<string>();
            // An input that was not given is listed with the value taken for it.
            double Given(string key, double fallback, string what)
            {
                double? v = req.Value<double?>(key);
                if (v == null)
                {
                    assumptions.Add(FormattableString.Invariant($"{key} = {fallback:0.####}: {what} не задано, принято по умолчанию"));
                    return fallback;
                }
                if (!(v > 0)) throw new ArgumentException(FormattableString.Invariant($"{key} = {v}: нужно положительное число"));
                return v.Value;
            }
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

                XY? explicitRootPt = null;
                if (req["root_point"] is JArray rpArr && rpArr.Count >= 2)
                {
                    explicitRootPt = new XY(PrimitiveBuilder.ToDouble(rpArr[0]), PrimitiveBuilder.ToDouble(rpArr[1]));
                }
                var components = BuildNetworkComponents(edges, items, tree, snapTol, unitToM, explicitRootPt);

                // Run discipline-specific normative calculations (rooted-tree leaf-to-root flow & critical branch loss)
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
                    double defaultFlow = Given("flow_m3h", 1200.0, "расход воздуха");
                    double maxVel = Given("max_velocity_ms", 5.0, "допустимая скорость воздуха");
                    double airDensity = 1.2; // kg/m3
                    double kinVisc = 1.51e-5; // m2/s
                    double roughM = 0.00015; // galvanized steel

                    (int dMm, double vel, double lambda, double dynP) SizeDuct(double flowM3h)
                    {
                        double qM3s = Math.Max(1e-6, flowM3h) / 3600.0;
                        int dPick = StandardDuctsMm.Last();
                        double vPick = qM3s / (Math.PI * Math.Pow(dPick * 0.001, 2) * 0.25);
                        foreach (int dMm in StandardDuctsMm)
                        {
                            double area = Math.PI * Math.Pow(dMm * 0.001, 2) * 0.25;
                            double v = qM3s / area;
                            dPick = dMm;
                            vPick = v;
                            if (v <= maxVel) break;
                        }
                        double dM = dPick * 0.001;
                        double re = Math.Max(2300.0, vPick * dM / kinVisc);
                        double lam = 0.11 * Math.Pow(roughM / dM + 68.0 / re, 0.25);
                        double dp = 0.5 * airDensity * vPick * vPick;
                        return (dPick, vPick, lam, dp);
                    }

                    foreach (var comp in components)
                    {
                        double treeLenM = comp.TotalLengthM;
                        totalRawLengthM += treeLenM;
                        var trunkSized = SizeDuct(defaultFlow);
                        int chosenD = trunkSized.dMm;
                        double vel = trunkSized.vel;
                        double dpFriction = 0.0;
                        double dpLocal = 0.0;
                        double dpTotal = 0.0;
                        double critLenM = comp.CriticalPathLengthM > 1e-4 ? comp.CriticalPathLengthM : treeLenM;
                        var subBranchesJson = new JArray();

                        if (comp.SubBranches.Count > 0)
                        {
                            int sbIdx = 1;
                            foreach (var sb in comp.SubBranches)
                            {
                                double sbFric = 0.0;
                                double lastDynP = trunkSized.dynP;
                                foreach (var edge in sb.PathEdges)
                                {
                                    double eFlow = defaultFlow * Math.Max(0.01, edge.FlowShare);
                                    var es = SizeDuct(eFlow);
                                    double eLen = edge.LengthM * reserveFactor;
                                    sbFric += es.lambda * (eLen / (es.dMm * 0.001)) * es.dynP;
                                    lastDynP = es.dynP;
                                }
                                double sbZeta = sb.BendCount * 0.35 + sb.TeeCount * 1.1 + 1.5;
                                double sbLoc = sbZeta * (comp.SubBranches.Count == 1 ? trunkSized.dynP : 0.5 * (trunkSized.dynP + lastDynP));
                                double sbTot = sbFric + sbLoc;
                                subBranchesJson.Add(new JObject
                                {
                                    ["sub_branch_id"] = sbIdx++,
                                    ["path_length_m"] = Math.Round(sb.PathLengthM, 2),
                                    ["design_path_length_m"] = Math.Round(sb.PathLengthM * reserveFactor, 2),
                                    ["leaf_flow_m3h"] = Math.Round(defaultFlow * sb.LeafShare, 1),
                                    ["bends"] = sb.BendCount,
                                    ["tees"] = sb.TeeCount,
                                    ["pressure_drop_pa"] = Math.Round(sbTot, 1)
                                });
                                if (sbTot >= dpTotal)
                                {
                                    dpTotal = sbTot;
                                    dpFriction = sbFric;
                                    dpLocal = sbLoc;
                                    critLenM = sb.PathLengthM;
                                }
                            }
                        }
                        else
                        {
                            double lDesignFb = treeLenM * reserveFactor;
                            dpFriction = trunkSized.lambda * (lDesignFb / (chosenD * 0.001)) * trunkSized.dynP;
                            dpLocal = (comp.BendCount * 0.35 + comp.TeeCount * 1.1 + 1.5) * trunkSized.dynP;
                            dpTotal = dpFriction + dpLocal;
                            critLenM = treeLenM;
                        }

                        double lDesign = critLenM * reserveFactor;
                        totalDesignLengthM += lDesign;
                        bool velWarn = vel > maxVel * 1.05;
                        if (velWarn) warningsCount++;

                        string label = FormattableString.Invariant($"Ø{chosenD} L={lDesign:0.0}м v={vel:0.0}м/с ΔP={dpTotal:0}Па");
                        branchesJson.Add(new JObject
                        {
                            ["branch_id"] = comp.Id,
                            ["layer"] = comp.Layer,
                            ["raw_length_m"] = Math.Round(critLenM, 2),
                            ["total_tree_length_m"] = Math.Round(treeLenM, 2),
                            ["critical_path_length_m"] = Math.Round(critLenM, 2),
                            ["design_length_m"] = Math.Round(lDesign, 2),
                            ["sub_branches_count"] = Math.Max(1, comp.SubBranches.Count),
                            ["sub_branches"] = subBranchesJson,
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
                    double flowLs = Given("flow_ls", 1.5, "расход воды");
                    double maxVel = Given("max_velocity_ms", 1.5, "допустимая скорость воды");
                    bool isSewer = req.Value<bool?>("is_gravity_sewer") ?? false;
                    double roughM = 0.00005; // PPR/PE smooth pipe

                    (int dnMm, double vel, double lambda) SizePipe(double qLs)
                    {
                        double qM3s = Math.Max(1e-6, qLs) * 0.001;
                        int dnPick = isSewer ? 100 : StandardPipesDn.Last();
                        double vPick = 0;
                        foreach (int dn in StandardPipesDn)
                        {
                            if (isSewer && dn < 100) continue;
                            double area = Math.PI * Math.Pow(dn * 0.001, 2) * 0.25;
                            double v = qM3s / area;
                            if (v <= maxVel) { dnPick = dn; vPick = v; break; }
                            vPick = v;
                        }
                        double dM = dnPick * 0.001;
                        double re = Math.Max(2300.0, vPick * dM / 1.01e-6);
                        double lam = 0.11 * Math.Pow(roughM / dM + 68.0 / re, 0.25);
                        return (dnPick, vPick, lam);
                    }

                    foreach (var comp in components)
                    {
                        double treeLenM = comp.TotalLengthM;
                        totalRawLengthM += treeLenM;
                        var trunkPipe = SizePipe(flowLs);
                        int chosenDn = trunkPipe.dnMm;
                        double vel = trunkPipe.vel;
                        double headLossM = 0.0;
                        double critLenM = comp.CriticalPathLengthM > 1e-4 ? comp.CriticalPathLengthM : treeLenM;
                        var subBranchesJson = new JArray();

                        if (comp.SubBranches.Count > 0)
                        {
                            int sbIdx = 1;
                            foreach (var sb in comp.SubBranches)
                            {
                                double sbLoss = 0.0;
                                double lastV = trunkPipe.vel;
                                foreach (var edge in sb.PathEdges)
                                {
                                    double eQ = flowLs * Math.Max(0.01, edge.FlowShare);
                                    var ep = SizePipe(eQ);
                                    double eLen = edge.LengthM * reserveFactor;
                                    sbLoss += (ep.lambda * (eLen / (ep.dnMm * 0.001))) * (ep.vel * ep.vel) / (2.0 * 9.81);
                                    lastV = ep.vel;
                                }
                                double sbZeta = sb.BendCount * 0.5 + sb.TeeCount * 1.2 + 1.0;
                                double vEff = comp.SubBranches.Count == 1 ? trunkPipe.vel : 0.5 * (trunkPipe.vel + lastV);
                                sbLoss += sbZeta * (vEff * vEff) / (2.0 * 9.81);
                                subBranchesJson.Add(new JObject
                                {
                                    ["sub_branch_id"] = sbIdx++,
                                    ["path_length_m"] = Math.Round(sb.PathLengthM, 2),
                                    ["design_path_length_m"] = Math.Round(sb.PathLengthM * reserveFactor, 2),
                                    ["leaf_flow_ls"] = Math.Round(flowLs * sb.LeafShare, 3),
                                    ["bends"] = sb.BendCount,
                                    ["tees"] = sb.TeeCount,
                                    ["head_loss_m"] = Math.Round(sbLoss, 3)
                                });
                                if (sbLoss >= headLossM)
                                {
                                    headLossM = sbLoss;
                                    critLenM = sb.PathLengthM;
                                }
                            }
                        }
                        else
                        {
                            double lDesignFb = treeLenM * reserveFactor;
                            double zetaLocal = comp.BendCount * 0.5 + comp.TeeCount * 1.2 + 1.0;
                            headLossM = (trunkPipe.lambda * (lDesignFb / (chosenDn * 0.001)) + zetaLocal) * (vel * vel) / (2.0 * 9.81);
                            critLenM = treeLenM;
                        }

                        double lDesign = critLenM * reserveFactor;
                        totalDesignLengthM += lDesign;
                        double recSlope = chosenDn <= 100 ? 0.02 : (chosenDn <= 150 ? 0.008 : 0.007);

                        string label = isSewer
                            ? FormattableString.Invariant($"DN{chosenDn} L={lDesign:0.0}м i={recSlope:0.000}")
                            : FormattableString.Invariant($"DN{chosenDn} L={lDesign:0.0}м v={vel:0.00}м/с ΔH={headLossM:0.00}м");
                        branchesJson.Add(new JObject
                        {
                            ["branch_id"] = comp.Id,
                            ["layer"] = comp.Layer,
                            ["raw_length_m"] = Math.Round(critLenM, 2),
                            ["total_tree_length_m"] = Math.Round(treeLenM, 2),
                            ["critical_path_length_m"] = Math.Round(critLenM, 2),
                            ["design_length_m"] = Math.Round(lDesign, 2),
                            ["sub_branches_count"] = Math.Max(1, comp.SubBranches.Count),
                            ["sub_branches"] = subBranchesJson,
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
                    double phasesGiven = Given("phases", 1, "число фаз");
                    if (phasesGiven != 1 && phasesGiven != 3) throw new ArgumentException("phases: нужно 1 или 3");
                    int phases = (int)phasesGiven;
                    double voltageV = Given("voltage_v", phases == 3 ? calcProfile.ThreePhaseVoltageV : calcProfile.SinglePhaseVoltageV, "напряжение");
                    double cosPhi = Given("cos_phi", calcProfile.DefaultCosPhi, "коэффициент мощности");
                    if (cosPhi > 1.0) throw new ArgumentException("cos_phi: нужно число от 0 до 1");
                    double maxDropPct = Given("max_voltage_drop_pct", calcProfile.DefaultMaxDropPct, "допустимая потеря напряжения");
                    bool isAl = (req.Value<string>("conductor") ?? "Cu").Trim().Equals("Al", StringComparison.OrdinalIgnoreCase);
                    double rho = isAl ? calcProfile.RhoAlOhmMm2PerM : calcProfile.RhoCuOhmMm2PerM; // Ohm*mm2/m
                    resolvedVoltageV = voltageV;
                    resolvedRho = rho;
                    bool powerGiven = req.Value<double?>("power_kw") != null;
                    double defaultPowerKw = powerGiven ? Given("power_kw", 0, "") : 0.0;
                    double perUnitKw = req.Value<double?>("power_per_unit_kw") ?? 0.35;
                    if (!powerGiven)
                    {
                        assumptions.Add(FormattableString.Invariant($"power_kw не задано: мощность линии принята по числу подключённых блоков, {perUnitKw:0.###} кВт на блок, не меньше 0.5 кВт"));
                        tableHeaders[3] = "P, кВт (принято)";
                    }
                    else if (components.Count > 1)
                        assumptions.Add(FormattableString.Invariant($"power_kw = {defaultPowerKw:0.###} принято для каждой из {components.Count} линий"));
                    if (req.Value<string>("conductor") == null) assumptions.Add("conductor = Cu: материал жил не задан");
                    assumptions.Add("Длительный ток: ПУЭ-7, табл. 1.3.4 и 1.3.5, трёхжильный кабель в трубе; потери при температуре жил 20 °C");

                    foreach (var comp in components)
                    {
                        double treeLenM = comp.TotalLengthM;
                        totalRawLengthM += treeLenM;

                        int loads = Math.Max(1, comp.ConnectedBlocks.Count(b => b.IndexOf("PANEL", StringComparison.OrdinalIgnoreCase) < 0));
                        double pKw = defaultPowerKw > 0 ? defaultPowerKw : Math.Max(0.5, loads * perUnitKw);
                        double iCalc = phases == 3
                            ? (pKw * 1000.0) / (Math.Sqrt(3.0) * voltageV * cosPhi)
                            : (pKw * 1000.0) / (voltageV * cosPhi);

                        double breakerA = StandardBreakersA.FirstOrDefault(b => b >= iCalc * 1.1);
                        bool breakerOverflow = false;
                        if (breakerA <= 0)
                        {
                            breakerA = StandardBreakersA.Last();
                            breakerOverflow = true;
                        }

                        double kPhase = phases == 3 ? Math.Sqrt(3.0) : 2.0;
                        // Weighted effective length along worst root-to-leaf branch: sum(L_e * flowShare_e)
                        double effWeightedLenM = treeLenM;
                        double critLenM = treeLenM;
                        var subBranchesJson = new JArray();
                        if (comp.SubBranches.Count > 0)
                        {
                            double maxWeighted = -1.0;
                            int sbIdx = 1;
                            foreach (var sb in comp.SubBranches)
                            {
                                double wLen = 0.0;
                                foreach (var edge in sb.PathEdges)
                                    wLen += edge.LengthM * Math.Max(0.01, edge.FlowShare);
                                subBranchesJson.Add(new JObject
                                {
                                    ["sub_branch_id"] = sbIdx++,
                                    ["path_length_m"] = Math.Round(sb.PathLengthM, 2),
                                    ["design_path_length_m"] = Math.Round(sb.PathLengthM * reserveFactor, 2),
                                    ["effective_weighted_length_m"] = Math.Round(wLen * reserveFactor, 2),
                                    ["leaf_current_a"] = Math.Round(iCalc * sb.LeafShare, 2)
                                });
                                if (wLen > maxWeighted)
                                {
                                    maxWeighted = wLen;
                                    effWeightedLenM = wLen;
                                    critLenM = sb.PathLengthM;
                                }
                            }
                        }

                        double lDesign = critLenM * reserveFactor;
                        double lWeightedDesign = effWeightedLenM * reserveFactor;
                        totalDesignLengthM += lDesign;

                        double chosenMm2 = StandardCables.Last().mm2;
                        double actualDropPct = (kPhase * iCalc * lWeightedDesign * rho * cosPhi / chosenMm2) / voltageV * 100.0;
                        bool cableOverflow = true;
                        foreach (var c in StandardCables)
                        {
                            double ampacity = isAl ? c.maxAlA : c.maxCuA;
                            if (ampacity < breakerA) continue;
                            cableOverflow = false;
                            // Voltage drop along critical path with cumulative leaf-to-root current on each segment
                            double duV = kPhase * iCalc * lWeightedDesign * rho * cosPhi / c.mm2;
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
                            warnings.Add($"Линия #{comp.Id} (I={iCalc:0.0} А): ток/автомат больше, чем несёт один кабель до 185 мм² ({(isAl ? "Al" : "Cu")}): сечение не подобрано, нужны параллельные кабели или шинопровод.");
                        }
                        bool noCable = breakerOverflow || cableOverflow;
                        string cableMark = isAl
                            ? $"АВВГнг(А)-LS {(phases == 3 ? 5 : 3)}х{chosenMm2.ToString(CultureInfo.InvariantCulture)}"
                            : $"ВВГнг(А)-LS {(phases == 3 ? 5 : 3)}х{chosenMm2.ToString(CultureInfo.InvariantCulture)}";
                        if (noCable) cableMark = "кабель не подобран";
                        string label = noCable
                            ? FormattableString.Invariant($"{cableMark} L={lDesign:0.0}м I={iCalc:0.0}А")
                            : FormattableString.Invariant($"{cableMark} L={lDesign:0.0}м QF{breakerA:0}А ΔU={actualDropPct:0.00}%");

                        branchesJson.Add(new JObject
                        {
                            ["branch_id"] = comp.Id,
                            ["layer"] = comp.Layer,
                            ["raw_length_m"] = Math.Round(critLenM, 2),
                            ["total_tree_length_m"] = Math.Round(treeLenM, 2),
                            ["critical_path_length_m"] = Math.Round(critLenM, 2),
                            ["design_length_m"] = Math.Round(lDesign, 2),
                            ["sub_branches_count"] = Math.Max(1, comp.SubBranches.Count),
                            ["sub_branches"] = subBranchesJson,
                            ["power_kw"] = Math.Round(pKw, 2),
                            ["current_a"] = Math.Round(iCalc, 2),
                            ["recommended_breaker_a"] = breakerOverflow ? null : new JValue(breakerA),
                            ["recommended_cable"] = cableMark,
                            ["section_mm2"] = noCable ? null : new JValue(chosenMm2),
                            ["voltage_drop_pct"] = noCable ? null : new JValue(Math.Round(actualDropPct, 2)),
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
                            breakerOverflow ? cableMark : $"{cableMark} / {breakerA:0}А",
                            noCable ? "—" : actualDropPct.ToString("0.00", CultureInfo.InvariantCulture)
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
                    double paperMm = scaleDenom / (DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0);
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
                            ["landing"] = new JArray(comp.MidPoint.X + 7.0 * paperMm, comp.MidPoint.Y + 7.0 * paperMm),
                            ["text"] = topLine,
                            ["under_text"] = underLine,
                            ["arrow"] = "dot",
                            ["layer"] = calloutLayer.Name
                        };
                        var ldrEnts = PrimitiveBuilder.BuildGostLeader(doc, ldrSpec, paperMm);
                        foreach (var e in ldrEnts)
                        {
                            e.Layer = calloutLayer;
                            lay.Block.Entities.Add(e);
                        }
                    }

                    // Nudge newly added MEP branch callouts clear of room tags / equipment labels
                    var unresolvedOverlapsJson = new JArray();
                    if (components.Count > 0)
                    {
                        var ovRep = AnnotationLayoutSolver.ResolveOverlapsDetailed(lay.Block);
                        foreach (var u in ovRep.ToUnresolvedJson())
                            unresolvedOverlapsJson.Add(u);
                    }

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
                                // Shrink/shift single main Viewport left AND refit ViewCenter/ViewHeight/scale so nothing clips!
                                var mainVp = paperLay.Block.Entities.OfType<Viewport>()
                                    .FirstOrDefault(v => v != null && !v.RepresentsPaper && v.Width > 40);
                                if (mainVp != null)
                                {
                                    double vpRight = mainVp.Center.X + mainVp.Width * 0.5;
                                    if (vpRight > tx - 4.0)
                                    {
                                        double vpLeft = mainVp.Center.X - mainVp.Width * 0.5;
                                        double newW = Math.Max(80.0, (tx - 5.0) - vpLeft);
                                        double curDenom = mainVp.Height > 1e-4 && mainVp.ViewHeight > 1e-4
                                            ? (mainVp.ViewHeight / mainVp.Height)
                                            : scaleDenom;
                                        double needDenom = Math.Max(
                                            (modelBounds.Width * 1.08) / Math.Max(1.0, newW),
                                            (modelBounds.Height * 1.08) / Math.Max(1.0, mainVp.Height));
                                        double targetDenom = curDenom;
                                        if (needDenom > curDenom)
                                        {
                                            double[] stdScales = { 1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000 };
                                            targetDenom = stdScales.FirstOrDefault(sc => sc >= needDenom);
                                            if (targetDenom <= 0.0) targetDenom = Math.Ceiling(needDenom);
                                        }
                                        mainVp.Width = newW;
                                        mainVp.Center = new XYZ(vpLeft + newW * 0.5, mainVp.Center.Y, mainVp.Center.Z);
                                        mainVp.ViewHeight = mainVp.Height * targetDenom;
                                        mainVp.ViewCenter = new XY(modelBounds.Center.X, modelBounds.Center.Y);
                                    }
                                }
                            }
                        }
                        else
                        {
                            var tblSpec = new JObject
                            {
                                ["title"] = tableTitle,
                                ["origin"] = new JArray(modelBounds.MaxX + 18.0 * paperMm, modelBounds.MaxY),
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
                    if (unresolvedOverlapsJson.Count > 0)
                        warnings.Add($"Обнаружено {unresolvedOverlapsJson.Count} неразрешённых наложений выносок MEP.");
                }

                var disconnectedGaps = ComputeDisconnectedGaps(components, unitToM);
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
                    ["disconnected_gaps_count"] = disconnectedGaps.Count,
                    ["disconnected_gaps"] = disconnectedGaps,
                    ["annotated_dwg_path"] = savedAnnotatedPath,
                    ["resolved_xrefs"] = xrefCtx.ToSummaryJson(),
                    ["assumptions"] = new JArray(assumptions),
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

        private static JArray ComputeDisconnectedGaps(List<NetComponent> components, double unitToM)
        {
            var gaps = new JArray();
            if (components == null || components.Count < 2) return gaps;
            for (int i = 0; i < components.Count; i++)
            {
                for (int j = i + 1; j < components.Count; j++)
                {
                    var a = components[i];
                    var b = components[j];
                    if (!string.Equals(a.Layer, b.Layer, StringComparison.OrdinalIgnoreCase)) continue;
                    double bestD = double.PositiveInfinity;
                    XY bestP1 = default(XY);
                    XY bestP2 = default(XY);
                    foreach (var ea in a.Edges)
                    {
                        foreach (var eb in b.Edges)
                        {
                            double d1 = GeometryMath2D.DistancePointToSegment(ea.A, eb.A, eb.B, out XY c1);
                            if (d1 < bestD) { bestD = d1; bestP1 = ea.A; bestP2 = c1; }
                            double d2 = GeometryMath2D.DistancePointToSegment(ea.B, eb.A, eb.B, out XY c2);
                            if (d2 < bestD) { bestD = d2; bestP1 = ea.B; bestP2 = c2; }
                            double d3 = GeometryMath2D.DistancePointToSegment(eb.A, ea.A, ea.B, out XY c3);
                            if (d3 < bestD) { bestD = d3; bestP1 = c3; bestP2 = eb.A; }
                            double d4 = GeometryMath2D.DistancePointToSegment(eb.B, ea.A, ea.B, out XY c4);
                            if (d4 < bestD) { bestD = d4; bestP1 = c4; bestP2 = eb.B; }
                        }
                    }
                    if (!double.IsInfinity(bestD) && gaps.Count < 50)
                    {
                        gaps.Add(new JObject
                        {
                            ["component_a"] = a.Id,
                            ["component_b"] = b.Id,
                            ["layer"] = a.Layer,
                            ["p1"] = new JArray(Math.Round(bestP1.X, 2), Math.Round(bestP1.Y, 2)),
                            ["p2"] = new JArray(Math.Round(bestP2.X, 2), Math.Round(bestP2.Y, 2)),
                            ["gap_mm"] = Math.Round(bestD * unitToM * 1000.0, 2)
                        });
                    }
                }
            }
            return gaps;
        }

        private static List<NetComponent> BuildNetworkComponents(
            List<NetEdge> edges,
            List<SpatialItem> allItems,
            RTree2D<SpatialItem> tree,
            double snapTol,
            double unitToM,
            XY? explicitRootPt = null)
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
                var sourcePts = new List<XY>();
                var loadPts = new List<XY>();
                foreach (var hit in tree.Query(comp.Bounds.Inflate(snapTol * 4.0)))
                {
                    var it = hit.Value;
                    if (it.EntityType != "INSERT" || !string.IsNullOrEmpty(it.XrefName)) continue;
                    var bc = it.WorldBounds.Center;
                    if (grp.Any(e => GeometryMath2D.DistancePointToSegment(bc, e.A, e.B, out _) <= Math.Max(snapTol * 3.0, Math.Max(it.WorldBounds.Width, it.WorldBounds.Height) * 0.7)))
                    {
                        string desc = string.IsNullOrEmpty(it.TextValue) ? it.BlockName : $"{it.BlockName}({it.TextValue})";
                        foundBlocks.Add(desc);
                        if (IsSourceEquipmentLabel(desc) || IsSourceEquipmentLabel(it.BlockName))
                            sourcePts.Add(bc);
                        else
                            loadPts.Add(bc);
                    }
                }
                comp.ConnectedBlocks.AddRange(foundBlocks);
                PopulateRootedTreePaths(comp, snapTol, unitToM, explicitRootPt, sourcePts, loadPts);
                result.Add(comp);
            }
            return result;
        }

        private static bool IsSourceEquipmentLabel(string label)
        {
            if (string.IsNullOrEmpty(label)) return false;
            string u = label.ToUpperInvariant();
            return u.Contains("PANEL") || u.Contains("ЩР") || u.Contains("ЩО") || u.Contains("ВРУ") ||
                   u.Contains("AHU") || u.Contains("ПВ") || u.Contains("П1") || u.Contains("В1") ||
                   u.Contains("RISER") || u.Contains("СТОЯК") || u.Contains("PUMP") || u.Contains("ВВОД") ||
                   u.Contains("SOURCE") || u.Contains("НАСОС");
        }

        private static void PopulateRootedTreePaths(
            NetComponent comp,
            double snapTol,
            double unitToM,
            XY? explicitRootPt,
            List<XY> sourcePts,
            List<XY> loadPts)
        {
            if (comp == null || comp.Edges.Count == 0) return;

            // 1. Split edges at interior T-junctions & crossings so branch edges share exact graph vertices
            int ec = comp.Edges.Count;
            var cuts = new List<double>[ec];
            for (int i = 0; i < ec; i++) cuts[i] = new List<double> { 0.0, 1.0 };

            for (int i = 0; i < ec; i++)
            {
                var ea = comp.Edges[i];
                if (ea.LengthMm < 1e-6) continue;
                for (int j = i + 1; j < ec; j++)
                {
                    var eb = comp.Edges[j];
                    if (eb.LengthMm < 1e-6) continue;
                    if (GeometryMath2D.SegmentsIntersect(ea.A, ea.B, eb.A, eb.B, out XY ip, 1e-4))
                    {
                        double ta = GeometryMath2D.Distance(ea.A, ip) / ea.LengthMm;
                        double tb = GeometryMath2D.Distance(eb.A, ip) / eb.LengthMm;
                        if (ta > 1e-3 && ta < 1.0 - 1e-3) cuts[i].Add(ta);
                        if (tb > 1e-3 && tb < 1.0 - 1e-3) cuts[j].Add(tb);
                    }
                    else
                    {
                        void CheckT(XY pt, XY s1, XY s2, double sLen, List<double> target)
                        {
                            double d = GeometryMath2D.DistancePointToSegment(pt, s1, s2, out XY cl);
                            if (d <= snapTol)
                            {
                                double t = GeometryMath2D.Distance(s1, cl) / sLen;
                                if (t > 1e-3 && t < 1.0 - 1e-3) target.Add(t);
                            }
                        }
                        CheckT(eb.A, ea.A, ea.B, ea.LengthMm, cuts[i]);
                        CheckT(eb.B, ea.A, ea.B, ea.LengthMm, cuts[i]);
                        CheckT(ea.A, eb.A, eb.B, eb.LengthMm, cuts[j]);
                        CheckT(ea.B, eb.A, eb.B, eb.LengthMm, cuts[j]);
                    }
                }
            }

            // 2. Build clustered undirected graph
            var verts = new List<XY>();
            int GetVert(XY p)
            {
                for (int k = 0; k < verts.Count; k++)
                    if (GeometryMath2D.Distance(verts[k], p) <= snapTol)
                        return k;
                verts.Add(p);
                return verts.Count - 1;
            }

            var edgeSet = new HashSet<(int, int)>();
            var adj = new Dictionary<int, List<NetTreeEdge>>();
            var allTreeEdges = new List<NetTreeEdge>();
            for (int i = 0; i < ec; i++)
            {
                var e = comp.Edges[i];
                var ts = cuts[i];
                ts.Sort();
                double prev = 0.0;
                for (int k = 1; k < ts.Count; k++)
                {
                    if (ts[k] - prev < 1e-3) continue;
                    var p0 = new XY(e.A.X + (e.B.X - e.A.X) * prev, e.A.Y + (e.B.Y - e.A.Y) * prev);
                    var p1 = new XY(e.A.X + (e.B.X - e.A.X) * ts[k], e.A.Y + (e.B.Y - e.A.Y) * ts[k]);
                    int u = GetVert(p0);
                    int v = GetVert(p1);
                    prev = ts[k];
                    if (u == v) continue;
                    var key = u < v ? (u, v) : (v, u);
                    if (!edgeSet.Add(key)) continue;
                    double lenM = GeometryMath2D.Distance(verts[u], verts[v]) * unitToM;
                    if (lenM < 1e-5) continue;
                    var te = new NetTreeEdge { U = u, V = v, LengthM = lenM, FlowShare = 0.0 };
                    allTreeEdges.Add(te);
                    if (!adj.ContainsKey(u)) adj[u] = new List<NetTreeEdge>();
                    if (!adj.ContainsKey(v)) adj[v] = new List<NetTreeEdge>();
                    adj[u].Add(te);
                    adj[v].Add(te);
                }
            }

            if (verts.Count < 2 || allTreeEdges.Count == 0)
            {
                comp.CriticalPathLengthM = comp.TotalLengthM;
                return;
            }

            // 3. Select root vertex: explicit root_point -> nearest source block -> degree-1 end of longest edge
            int root = 0;
            if (explicitRootPt.HasValue)
            {
                double bestD = double.PositiveInfinity;
                for (int v = 0; v < verts.Count; v++)
                {
                    double d = GeometryMath2D.Distance(verts[v], explicitRootPt.Value);
                    if (d < bestD) { bestD = d; root = v; }
                }
            }
            else if (sourcePts != null && sourcePts.Count > 0)
            {
                double bestD = double.PositiveInfinity;
                for (int v = 0; v < verts.Count; v++)
                {
                    foreach (var sp in sourcePts)
                    {
                        double d = GeometryMath2D.Distance(verts[v], sp);
                        if (d < bestD) { bestD = d; root = v; }
                    }
                }
            }
            else
            {
                var deg1 = Enumerable.Range(0, verts.Count).Where(v => adj.ContainsKey(v) && adj[v].Count == 1).ToList();
                if (deg1.Count > 0)
                {
                    // Prefer degree-1 endpoint attached to the longest segment (trunk start), tie-break lowest X+Y
                    root = deg1
                        .OrderByDescending(v => adj[v][0].LengthM)
                        .ThenBy(v => verts[v].X + verts[v].Y)
                        .First();
                }
                else
                {
                    root = Enumerable.Range(0, verts.Count).OrderBy(v => verts[v].X + verts[v].Y).First();
                }
            }

            // 4. BFS spanning tree from root
            var parent = new int[verts.Count];
            var parentEdge = new NetTreeEdge[verts.Count];
            var children = new List<int>[verts.Count];
            for (int v = 0; v < verts.Count; v++) { parent[v] = -1; children[v] = new List<int>(); }
            var visited = new bool[verts.Count];
            var bfsOrder = new List<int>(verts.Count);
            var q = new Queue<int>();
            visited[root] = true;
            q.Enqueue(root);
            while (q.Count > 0)
            {
                int cur = q.Dequeue();
                bfsOrder.Add(cur);
                if (!adj.TryGetValue(cur, out var inc)) continue;
                foreach (var edge in inc)
                {
                    int nxt = edge.U == cur ? edge.V : edge.U;
                    if (visited[nxt]) continue;
                    visited[nxt] = true;
                    parent[nxt] = cur;
                    parentEdge[nxt] = edge;
                    children[cur].Add(nxt);
                    q.Enqueue(nxt);
                }
            }

            var leaves = bfsOrder.Where(v => v != root && children[v].Count == 0).ToList();
            if (leaves.Count == 0)
            {
                comp.CriticalPathLengthM = comp.TotalLengthM;
                return;
            }

            // 5. Assign leaf loads & propagate leaf -> root cumulative FlowShare
            var nodeLoad = new double[verts.Count];
            double totalWeight = 0.0;
            var leafWeights = new double[leaves.Count];
            for (int li = 0; li < leaves.Count; li++)
            {
                int lv = leaves[li];
                double w = 0.0;
                if (loadPts != null && loadPts.Count > 0)
                {
                    foreach (var lp in loadPts)
                    {
                        if (GeometryMath2D.Distance(verts[lv], lp) <= Math.Max(snapTol * 4.0, 0.5 / Math.Max(1e-6, unitToM)))
                            w += 1.0;
                    }
                }
                leafWeights[li] = w;
                totalWeight += w;
            }
            for (int li = 0; li < leaves.Count; li++)
            {
                double share = totalWeight > 0.0 ? (leafWeights[li] / totalWeight) : (1.0 / leaves.Count);
                if (share <= 0.0 && totalWeight > 0.0) share = 0.0;
                nodeLoad[leaves[li]] = share;
            }
            for (int idx = bfsOrder.Count - 1; idx >= 0; idx--)
            {
                int v = bfsOrder[idx];
                if (v == root || parent[v] < 0) continue;
                var pe = parentEdge[v];
                if (pe != null) pe.FlowShare = nodeLoad[v];
                nodeLoad[parent[v]] += nodeLoad[v];
            }

            // 6. Build root -> leaf SubBranchPath list with exact bends/tees along each path
            double maxPathLen = 0.0;
            foreach (int lv in leaves)
            {
                var revVerts = new List<int>();
                var revEdges = new List<NetTreeEdge>();
                int cur = lv;
                while (cur != root && parent[cur] >= 0)
                {
                    revVerts.Add(cur);
                    revEdges.Add(parentEdge[cur]);
                    cur = parent[cur];
                }
                revVerts.Add(root);
                revVerts.Reverse();
                revEdges.Reverse();

                var sb = new SubBranchPath
                {
                    LeafId = lv,
                    LeafShare = nodeLoad[lv],
                    PathEdges = revEdges,
                    PathLengthM = revEdges.Sum(x => x.LengthM)
                };
                for (int pi = 1; pi < revVerts.Count - 1; pi++)
                {
                    int vPrev = revVerts[pi - 1];
                    int vCur = revVerts[pi];
                    int vNext = revVerts[pi + 1];
                    int deg = adj.TryGetValue(vCur, out var inc) ? inc.Count : 0;
                    if (deg >= 3) sb.TeeCount++;
                    var d1 = new XY(verts[vCur].X - verts[vPrev].X, verts[vCur].Y - verts[vPrev].Y);
                    var d2 = new XY(verts[vNext].X - verts[vCur].X, verts[vNext].Y - verts[vCur].Y);
                    double l1 = Math.Sqrt(d1.X * d1.X + d1.Y * d1.Y);
                    double l2 = Math.Sqrt(d2.X * d2.X + d2.Y * d2.Y);
                    if (l1 > 1e-9 && l2 > 1e-9)
                    {
                        double dot = (d1.X * d2.X + d1.Y * d2.Y) / (l1 * l2);
                        if (dot < 0.94) sb.BendCount++;
                    }
                }
                comp.SubBranches.Add(sb);
                if (sb.PathLengthM > maxPathLen) maxPathLen = sb.PathLengthM;
            }
            comp.CriticalPathLengthM = maxPathLen > 1e-5 ? maxPathLen : comp.TotalLengthM;
        }
    }
}
