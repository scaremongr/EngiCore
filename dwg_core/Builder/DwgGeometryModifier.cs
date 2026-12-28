using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Builder.Scripting;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder
{
    /// <summary>
    /// Surgical geometric editor for existing DWG/DXF drawings (op: "modify_geometry").
    /// Supports adding primitives/macros, deleting, moving, rotating, scaling, mirroring,
    /// copying/arraying, changing properties by handle or spatial/layer filter, and resolving annotation overlaps.
    /// Preserves the hybrid proxy-safety contract (needs_autocad_backend when proxies exist and allow_proxy_save=false).
    /// </summary>
    internal static class DwgGeometryModifier
    {
        private enum GeometryAction
        {
            Add, Delete, Move, Rotate, Scale, Mirror, Copy, SetProperties, Stretch, Offset,
            ClipToPolygon, MatchProperties, ResolveOverlaps, AttachXref, BindXref, DetachXref,
            FixXrefPaths, RunScript, Explode, Burst, Join, Fillet, Chamfer, Trim, Extend, Align,
            InsertVertex, MoveVertex, DeleteVertex, SetBulge, Break, BooleanContours, EditDataTable
        }

        // F05 capabilities and CAD01 preflight must accept exactly the same vocabulary.
        private static readonly Dictionary<string, GeometryAction> Actions =
            new Dictionary<string, GeometryAction>(StringComparer.OrdinalIgnoreCase)
            {
                { "add", GeometryAction.Add },
                { "delete", GeometryAction.Delete },
                { "erase", GeometryAction.Delete },
                { "remove", GeometryAction.Delete },
                { "move", GeometryAction.Move },
                { "translate", GeometryAction.Move },
                { "rotate", GeometryAction.Rotate },
                { "scale", GeometryAction.Scale },
                { "mirror", GeometryAction.Mirror },
                { "copy", GeometryAction.Copy },
                { "array", GeometryAction.Copy },
                { "set_properties", GeometryAction.SetProperties },
                { "change_properties", GeometryAction.SetProperties },
                { "stretch", GeometryAction.Stretch },
                { "offset", GeometryAction.Offset },
                { "clip_to_polygon", GeometryAction.ClipToPolygon },
                { "trim_to_polygon", GeometryAction.ClipToPolygon },
                { "clip", GeometryAction.ClipToPolygon },
                { "match_properties", GeometryAction.MatchProperties },
                { "clone_style", GeometryAction.MatchProperties },
                { "resolve_overlaps", GeometryAction.ResolveOverlaps },
                { "attach_xref", GeometryAction.AttachXref },
                { "bind_xref", GeometryAction.BindXref },
                { "detach_xref", GeometryAction.DetachXref },
                { "fix_xref_paths", GeometryAction.FixXrefPaths },
                { "run_script", GeometryAction.RunScript },
                { "cad_script", GeometryAction.RunScript },
                { "script", GeometryAction.RunScript },
                { "explode", GeometryAction.Explode },
                { "burst", GeometryAction.Burst },
                { "join", GeometryAction.Join },
                { "pedit_join", GeometryAction.Join },
                { "fillet", GeometryAction.Fillet },
                { "chamfer", GeometryAction.Chamfer },
                { "trim", GeometryAction.Trim },
                { "extend", GeometryAction.Extend },
                { "align", GeometryAction.Align },
                { "insert_vertex", GeometryAction.InsertVertex },
                { "move_vertex", GeometryAction.MoveVertex },
                { "delete_vertex", GeometryAction.DeleteVertex },
                { "set_bulge", GeometryAction.SetBulge },
                { "break", GeometryAction.Break },
                { "boolean_contours", GeometryAction.BooleanContours },
                { "edit_data_table", GeometryAction.EditDataTable },
                { "edit_table", GeometryAction.EditDataTable },
                { "edit_table_cell", GeometryAction.EditDataTable },
                { "update_table_cell", GeometryAction.EditDataTable },
            };

        internal static string[] ActionNames() => Actions.Keys.ToArray();

        private static (GeometryAction action, JObject spec, string value) ReadAction(JToken item, int index)
        {
            if (!(item is JObject raw))
                throw new ArgumentException($"operations[{index}]: ожидается объект с полем action.");

            var spec = NormalizeOperationKeys(raw, index);
            var token = spec["action"];
            if (token == null || token.Type == JTokenType.Null) token = spec["op"];
            if (token?.Type != JTokenType.String || string.IsNullOrWhiteSpace((string)token))
                throw new ArgumentException($"operations[{index}]: требуется непустая строка action (или op).");

            string value = ((string)token).Trim();
            if (!Actions.TryGetValue(value, out var action))
                throw new ArgumentException($"operations[{index}]: Несовместимое действие записи modify_geometry: '{value}'.");
            return (action, spec, value);
        }

        internal static void ValidateActionNames(JArray ops)
        {
            for (int i = 0; i < ops.Count; i++)
                ReadAction(ops[i], i);
        }

        // Resolve the entire batch before loading a mutable drawing, importing libraries or running scripts.
        private static List<(GeometryAction action, JObject spec, HashSet<ulong> handles)> ValidateOperations(JArray ops)
        {
            var result = new List<(GeometryAction, JObject, HashSet<ulong>)>(ops.Count);
            for (int i = 0; i < ops.Count; i++)
            {
                var (action, spec, value) = ReadAction(ops[i], i);
                HashSet<ulong> handles = null;
                string context = $"operations[{i}] {value}";
                ValidateGeometryArguments(action, spec, context);
                if (action is GeometryAction.Delete or GeometryAction.Move or GeometryAction.Rotate
                    or GeometryAction.Scale or GeometryAction.Mirror or GeometryAction.Copy
                    or GeometryAction.SetProperties or GeometryAction.Stretch or GeometryAction.Offset
                    or GeometryAction.ClipToPolygon or GeometryAction.MatchProperties
                    or GeometryAction.Explode or GeometryAction.Burst or GeometryAction.Join
                    or GeometryAction.Fillet or GeometryAction.Chamfer
                    or GeometryAction.Trim or GeometryAction.Extend or GeometryAction.Align
                    or GeometryAction.InsertVertex or GeometryAction.MoveVertex or GeometryAction.DeleteVertex
                    or GeometryAction.SetBulge or GeometryAction.Break or GeometryAction.EditDataTable)
                {
                    handles = ValidateTargetFilter(spec, context);
                }
                result.Add((action, spec, handles));
            }
            return result;
        }

        private static bool ValidPoint(JToken p)
        {
            if (p is JArray pair)
                return pair.Count >= 2 && pair.Take(3).All(t => IsFiniteNumber(t) || (t.Type == JTokenType.String && CoordinateAnchorResolver.IsSymbolicString(t.Value<string>())));
            if (p != null && p.Type == JTokenType.String)
                return CoordinateAnchorResolver.IsSymbolicString(p.Value<string>());
            if (!(p is JObject obj)) return false;
            if (CoordinateAnchorResolver.LooksLikePointToken(obj)) return true;
            var z = obj["z"] ?? obj["Z"];
            return IsFiniteNumber(obj["x"] ?? obj["X"]) && IsFiniteNumber(obj["y"] ?? obj["Y"]) &&
                (z == null || IsFiniteNumber(z));
        }

        private static bool ValidDisplacement(JToken token)
        {
            if (!(token is JObject obj)) return ValidPoint(token);
            // ParseXYZ treats omitted displacement components as zero.
            var components = new[] { obj["x"] ?? obj["X"], obj["y"] ?? obj["Y"], obj["z"] ?? obj["Z"] };
            return components.Any(v => v != null) && components.All(v => v == null || IsFiniteNumber(v));
        }

        private static void ValidateGeometryArguments(GeometryAction action, JObject spec, string context)
        {
            void Require(bool valid, string key)
            {
                if (!valid) throw new ArgumentException($"{context}: некорректный параметр {key}.");
            }

            void Numbers(params string[] keys)
            {
                foreach (string key in keys)
                    if (spec[key] != null) Require(IsFiniteNumber(spec[key]), key);
            }

            if (action is GeometryAction.Move or GeometryAction.Stretch or GeometryAction.Copy)
            {
                Numbers("dx", "dy", "dz");
                var delta = spec["delta"] ?? spec["offset"];
                if (delta != null) Require(ValidDisplacement(delta), "delta/offset");
            }
            if (action is GeometryAction.Scale or GeometryAction.Rotate)
            {
                var pivot = spec["base_point"] ?? spec["center"];
                if (pivot != null) Require(ValidPoint(pivot), "base_point/center");
            }

            switch (action)
            {
                case GeometryAction.Scale:
                {
                    var factor = spec["factor"] ?? spec["scale"];
                    var fxTok = spec["factor_x"] ?? spec["scale_x"] ?? spec["x_scale"] ?? spec["xscale"];
                    var fyTok = spec["factor_y"] ?? spec["scale_y"] ?? spec["y_scale"] ?? spec["yscale"];
                    bool hasAxis = fxTok != null || fyTok != null;
                    if (factor is JArray fa)
                    {
                        Require(fa.Count >= 2 && IsFiniteNumber(fa[0]) && IsFiniteNumber(fa[1]) &&
                                PrimitiveBuilder.ToDouble(fa[0]) >= 1e-4 && PrimitiveBuilder.ToDouble(fa[1]) >= 1e-4,
                                "factor/scale ([fx, fy] >= 0.0001)");
                    }
                    else if (factor is JObject fo)
                    {
                        var xT = fo["x"] ?? fo["sx"] ?? fo["x_scale"] ?? fo["scale_x"] ?? fo["xscale"];
                        var yT = fo["y"] ?? fo["sy"] ?? fo["y_scale"] ?? fo["scale_y"] ?? fo["yscale"];
                        Require(IsFiniteNumber(xT) && IsFiniteNumber(yT) &&
                                PrimitiveBuilder.ToDouble(xT) >= 1e-4 && PrimitiveBuilder.ToDouble(yT) >= 1e-4,
                                "factor/scale ({x, y} >= 0.0001)");
                    }
                    else if (hasAxis)
                    {
                        if (fxTok != null) Require(IsFiniteNumber(fxTok) && PrimitiveBuilder.ToDouble(fxTok) >= 1e-4, "scale_x (>= 0.0001)");
                        if (fyTok != null) Require(IsFiniteNumber(fyTok) && PrimitiveBuilder.ToDouble(fyTok) >= 1e-4, "scale_y (>= 0.0001)");
                    }
                    else
                    {
                        Require(IsFiniteNumber(factor) && PrimitiveBuilder.ToDouble(factor) >= 1e-4, "factor/scale (>= 0.0001)");
                    }
                    break;
                }
                case GeometryAction.Rotate:
                    Require(IsFiniteNumber(spec["angle_deg"] ?? spec["angle"]), "angle_deg/angle");
                    break;
                case GeometryAction.Copy:
                    Numbers("col_spacing", "row_spacing");
                    if (spec["deltas"] != null)
                        Require(spec["deltas"] is JArray deltas && deltas.All(ValidDisplacement), "deltas");
                    break;
                case GeometryAction.Mirror:
                    var a = spec["p1"] ?? spec["axis_start"];
                    var b = spec["p2"] ?? spec["axis_end"];
                    if (a != null) Require(ValidPoint(a), "p1/axis_start");
                    if (b != null) Require(ValidPoint(b) &&
                        GeometryMath2D.Distance(PrimitiveBuilder.ParseXY(a), PrimitiveBuilder.ParseXY(b)) > 1e-9, "p2/axis_end");
                    break;
                case GeometryAction.Stretch:
                    var polygon = spec["polygon"] ?? spec["window_polygon"] ?? spec["vertices"];
                    var window = spec["window"] ?? spec["bbox"] ?? spec["filter_bbox"];
                    if (polygon != null)
                        Require(polygon is JArray points && points.All(ValidPoint) &&
                            PolygonBoolean2D.IsSimpleRing(ProceduralGeometry.CleanPolylinePoints(ParsePolygonXY(points), true, 1e-5)), "polygon/window_polygon");
                    else
                        Require(window is JArray bounds && bounds.Count >= 4 && bounds.Take(4).All(IsFiniteNumber), "window");
                    break;
                case GeometryAction.Offset:
                    Require(IsFiniteNumber(spec["distance"] ?? spec["dist"] ?? spec["offset"]), "distance");
                    if (spec["side_point"] != null) Require(ValidPoint(spec["side_point"]), "side_point");
                    var vertices = spec["vertices"] ?? spec["points"];
                    if (vertices != null) Require(vertices is JArray path && path.Count >= 2 && path.All(ValidPoint) &&
                        ParsePolygonXY(path).Count >= 2, "vertices/points");
                    break;
                case GeometryAction.ClipToPolygon:
                    ValidateClip(spec, context);
                    break;
                case GeometryAction.MatchProperties:
                    if (spec["properties"] != null)
                        Require(spec["properties"] is JArray properties && properties.All(p =>
                            p.ToString().Trim().ToLowerInvariant() is "layer" or "color" or "linetype" or
                            "linetype_scale" or "lineweight" or "height"), "properties");
                    break;
                case GeometryAction.Explode:
                case GeometryAction.Burst:
                    Numbers("tolerance_mm", "tolerance");
                    if (spec["recursive"] != null)
                        Require(spec["recursive"].Type == JTokenType.Boolean || spec["recursive"].Type == JTokenType.String, "recursive");
                    break;
                case GeometryAction.Join:
                    Numbers("tolerance_mm", "tolerance");
                    if (spec["tolerance_mm"] != null)
                        Require(PrimitiveBuilder.ToDouble(spec["tolerance_mm"], -1) >= 0, "tolerance_mm (>= 0)");
                    break;
                case GeometryAction.Fillet:
                case GeometryAction.Chamfer:
                    Numbers("radius", "dist1", "dist2", "distance", "dist", "tolerance_mm");
                    if (action == GeometryAction.Fillet && spec["radius"] != null)
                        Require(PrimitiveBuilder.ToDouble(spec["radius"], -1) >= 0, "radius (>= 0)");
                    if (action == GeometryAction.Chamfer)
                    {
                        if (spec["dist1"] != null) Require(PrimitiveBuilder.ToDouble(spec["dist1"], -1) >= 0, "dist1 (>= 0)");
                        if (spec["dist2"] != null) Require(PrimitiveBuilder.ToDouble(spec["dist2"], -1) >= 0, "dist2 (>= 0)");
                    }
                    if (spec["pick_point"] != null) Require(ValidPoint(spec["pick_point"]), "pick_point");
                    if (spec["pick_points"] is JArray fpArr) Require(fpArr.All(ValidPoint), "pick_points");
                    ValidateTargetFilter(spec, context);
                    if (spec["handles"] == null && spec["target_handles"] == null &&
                        spec["handle1"] == null && spec["handle2"] == null &&
                        spec["handle_a"] == null && spec["handle_b"] == null)
                        throw new ArgumentException($"{context}: fillet/chamfer требуют handles: [h1, h2] (или один handle полилинии + vertex_index/pick_point).");
                    break;
                case GeometryAction.Trim:
                case GeometryAction.Extend:
                    Numbers("tolerance_mm", "tolerance");
                    if (spec["pick_point"] != null) Require(ValidPoint(spec["pick_point"]), "pick_point");
                    if (spec["pick_points"] is JArray tpArr) Require(tpArr.All(ValidPoint), "pick_points");
                    var boundary = spec["boundary_handles"] ?? spec["cutting_handles"] ?? spec["boundary"] ?? spec["edges"];
                    Require(boundary is JArray bArr && bArr.Count > 0, "boundary_handles (непустой массив)");
                    if (boundary is JArray bArr2)
                        foreach (var bh in bArr2)
                            Require(DwgHelpers.TryParseHandle(bh?.ToString(), out ulong bhv) && bhv != 0, "boundary_handles");
                    break;
                case GeometryAction.Align:
                    Require(ValidPoint(spec["src1"] ?? spec["source1"]), "src1");
                    Require(ValidPoint(spec["dst1"] ?? spec["target1"]), "dst1");
                    Require(ValidPoint(spec["src2"] ?? spec["source2"]), "src2");
                    Require(ValidPoint(spec["dst2"] ?? spec["target2"]), "dst2");
                    Require(GeometryMath2D.Distance(
                        PrimitiveBuilder.ParseXY(spec["src1"] ?? spec["source1"]),
                        PrimitiveBuilder.ParseXY(spec["src2"] ?? spec["source2"])) > 1e-9, "src1/src2 (вырожденный вектор)");
                    Require(GeometryMath2D.Distance(
                        PrimitiveBuilder.ParseXY(spec["dst1"] ?? spec["target1"]),
                        PrimitiveBuilder.ParseXY(spec["dst2"] ?? spec["target2"])) > 1e-9, "dst1/dst2 (вырожденный вектор)");
                    break;
            }
        }

        private static void ValidateClip(JObject spec, string context)
        {
            var mode = spec["mode"];
            if (mode != null && mode.ToString().Trim().ToLowerInvariant() is not
                ("inside" or "outside" or "cut_inside" or "erase_inside"))
                throw new ArgumentException($"{context}: неизвестный режим mode.");

            var clipMode = spec["clip_mode"] ?? spec["selection_mode"];
            if (clipMode != null && clipMode.ToString().Trim().ToLowerInvariant() is not
                ("geometry" or "center" or "by_center"))
                throw new ArgumentException($"{context}: неизвестный режим clip_mode (допустимо: 'geometry', 'center', 'by_center').");

            var boundary = spec["polygon"] ?? spec["vertices"] ?? spec["boundary"];
            if (!(boundary is JArray array) || array.Count < 3 || !array.All(ValidPoint) ||
                !PolygonBoolean2D.IsSimpleRing(ProceduralGeometry.CleanPolylinePoints(ParsePolygonXY(array), true, 1e-5)))
                throw new ArgumentException($"{context}: требуется невырожденный несамопересекающийся polygon с конечными координатами.");
        }

        // Dropping a malformed handle or window would widen the selection to the remaining filters.
        private static HashSet<ulong> ValidateTargetFilter(JObject spec, string context)
        {
            var handles = new HashSet<ulong>();
            void AddHandle(string field, string text)
            {
                if (!DwgHelpers.TryParseHandle(text, out ulong handle) || handle == 0)
                    throw new ArgumentException($"{context}: некорректный идентификатор в {field}.");
                handles.Add(handle);
            }

            if (spec["handle"] != null)
                AddHandle("handle", spec["handle"].ToString());
            string key = spec["handles"] != null ? "handles" : "target_handles";
            if (spec[key] is JArray array && array.Count > 0)
            {
                foreach (var item in array) AddHandle(key, item.ToString());
            }
            else if (spec[key] is JValue scalar && scalar.Value != null)
            {
                var parts = scalar.ToString().Split(new[] { ',', ';', ' ' }, StringSplitOptions.RemoveEmptyEntries);
                if (parts.Length == 0) throw new ArgumentException($"{context}: пустой список {key}.");
                foreach (string part in parts) AddHandle(key, part);
            }
            else if (spec[key] != null)
                throw new ArgumentException($"{context}: требуется непустой список {key}.");

            if (spec["filter_bbox"] != null && (!(spec["filter_bbox"] is JArray box) || box.Count < 4 ||
                box.Take(4).Any(v => !IsFiniteNumber(v))))
                throw new ArgumentException($"{context}: filter_bbox требует четыре конечные координаты.");
            return handles;
        }

        private static bool IsFiniteNumber(JToken token)
        {
            double number = PrimitiveBuilder.ToDouble(token, double.NaN);
            return !double.IsInfinity(number) && !double.IsNaN(number);
        }

        public static JObject ModifyGeometry(JObject req)
        {
            string path = (req.Value<string>("file_path") ?? "").Trim();
            string outPath = (req.Value<string>("output_path") ?? "").Trim();
            bool allowProxySave = req.Value<bool?>("allow_proxy_save") ?? false;
            string explicitScaleStr = (req["scale"]?.ToString() ?? "").Trim();
            var boundaryGuard = FileBoundaryGuard.FromRequest(req);
            if (!boundaryGuard.IsReadAllowed(path, "", out string srcBoundaryErr))
                throw new UnauthorizedAccessException(srcBoundaryErr);

            var ops = req["operations"] as JArray;
            if (ops == null || ops.Count == 0)
                throw new ArgumentException("Укажите непустой массив operations для modify_geometry.");
            var operations = ValidateOperations(ops);

            var warnings = new List<string>();
            var builderWarnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocument(path, warnings, forMutation: true);
            // If caller omitted `scale`, inherit the drawing's existing Paper Space viewport / DimStyle scale
            // instead of blindly defaulting to 1:100 (which makes dims 20x too large on 1:5 details!).
            double defaultScale = !string.IsNullOrEmpty(explicitScaleStr)
                ? GostStandards.ParseScaleDenominator(explicitScaleStr, 100.0)
                : DetectExistingDrawingScale(doc, 100.0);
            var proxies = DwgHelpers.DetectProxies(doc);

            if (proxies.HasProxies && !allowProxySave)
            {
                return new JObject
                {
                    ["needs_autocad_backend"] = true,
                    ["has_proxies"] = true,
                    ["proxy_entity_count"] = proxies.ProxyEntityCount,
                    ["unknown_entity_count"] = proxies.UnknownEntityCount,
                    ["complex_table_count"] = proxies.ComplexTableCount,
                    ["proxy_classes"] = new JArray(proxies.ProxyClasses),
                    ["reason"] = "В чертеже обнаружены прокси-объекты (СПДС/Civil 3D/таблицы) — для геометрического сохранения через автономное ядро укажите allow_proxy_save=true."
                };
            }

            // Import optional block libraries before running operations.

            string libPath = (req.Value<string>("library_path") ?? "").Trim();
            if (!string.IsNullOrEmpty(libPath))
            {
                if (!boundaryGuard.IsReadAllowed(libPath, "", out string libErr))
                    throw new UnauthorizedAccessException(libErr);
                if (File.Exists(libPath))
                    BlockLibraryImporter.ImportBlocksFromLibrary(doc, libPath);
            }
            if (req["library_paths"] is JArray libPathsArr)
            {
                foreach (var lp in libPathsArr)
                {
                    string p = lp?.ToString()?.Trim();
                    if (!string.IsNullOrEmpty(p))
                    {
                        if (!boundaryGuard.IsReadAllowed(p, "", out string libsErr))
                            throw new UnauthorizedAccessException(libsErr);
                        if (File.Exists(p))
                            BlockLibraryImporter.ImportBlocksFromLibrary(doc, p);
                    }
                }
            }

            if (string.IsNullOrEmpty(outPath))
                outPath = Path.Combine(Path.GetTempPath(), $"dwg_mod_{Guid.NewGuid():N}.dwg");

            var execRes = ExecuteValidatedOperations(
                doc,
                operations,
                defaultScale,
                path,
                outPath,
                req,
                boundaryGuard,
                req.Value<bool?>("auto_resolve_overlaps") ?? false,
                req.Value<bool?>("refit_viewports"),
                warnings,
                builderWarnings,
                CancellationToken.None,
                out _);

            if (execRes.Value<bool>("no_effective_changes"))
            {
                execRes["has_proxies"] = proxies.HasProxies;
                return execRes;
            }

            bool overwriteExisting = req.Value<bool?>("overwrite_existing") ?? true;
            DwgHelpers.SaveDocumentVerified(doc, outPath, warnings, overwriteExisting, validateGeometry: true);

            execRes["saved"] = true;
            execRes["save_verified"] = true;
            execRes["no_effective_changes"] = false;
            execRes["output_path"] = outPath;
            execRes["has_proxies"] = proxies.HasProxies;
            execRes["parser_warnings"] = new JArray(warnings);
            return execRes;
        }

        internal static JObject ApplyOperationsToDocument(
            CadDocument doc,
            JArray ops,
            double defaultScale = 0.0,
            CancellationToken ct = default,
            bool autoResolveOverlaps = false,
            bool? explicitRefit = null,
            List<string> warnings = null)
        {
            ct.ThrowIfCancellationRequested();
            if (ops == null || ops.Count == 0)
                throw new ArgumentException("Укажите непустой массив operations.");

            var operations = ValidateOperations(ops);
            double effScale = defaultScale > 1e-6 ? defaultScale : DetectExistingDrawingScale(doc, 100.0);
            warnings = warnings ?? new List<string>();
            var builderWarnings = new List<string>();
            var res = ExecuteValidatedOperations(
                doc, operations, effScale, "", "", new JObject(), FileBoundaryGuard.FromRequest(new JObject()),
                autoResolveOverlaps, explicitRefit, warnings, builderWarnings, ct, out int failedIdx);
            res["failed_operation_index"] = failedIdx;
            res["parser_warnings"] = new JArray(warnings);
            return res;
        }

        private static JObject ExecuteValidatedOperations(
            CadDocument doc,
            List<(GeometryAction action, JObject spec, HashSet<ulong> handles)> operations,
            double defaultScale,
            string sourcePathContext,
            string outPathContext,
            JObject reqContext,
            FileBoundaryGuard boundaryGuard,
            bool autoResolveOverlaps,
            bool? explicitRefit,
            List<string> warnings,
            List<string> builderWarnings,
            CancellationToken ct,
            out int currentOpIndex)
        {
            currentOpIndex = -1;
            var layouts = DwgHelpers.GetLayouts(doc);
            var targetBlocks = new BlockRecord[operations.Count];
            for (int i = 0; i < operations.Count; i++)
            {
                ct.ThrowIfCancellationRequested();
                var op = operations[i];
                string layout = op.spec.Value<string>("layout")?.Trim();
                targetBlocks[i] = string.IsNullOrEmpty(layout) || layout.Equals("Model", StringComparison.OrdinalIgnoreCase)
                    ? doc.ModelSpace
                    : layouts.FirstOrDefault(l => string.Equals(l.Name, layout, StringComparison.OrdinalIgnoreCase))?.Block;
                if (targetBlocks[i] == null)
                    throw new ArgumentException($"operations[{i}] {op.action}: не найден лист '{layout}'.");
            }

            // Snapshot pre-edit ModelSpace bounds BEFORE mutations so RefitSingleMainViewportsIfClipped
            // only refits sheets where the ENTIRE model previously fit inside the viewport (never destroying
            // an engineer's intentional cropped detail/fragment viewport on a real production masterplan!).
            bool checkViewportRefit = explicitRefit ?? true;
            Box2D preEditModelBounds = (checkViewportRefit && explicitRefit != true)
                ? ComputeModelSpaceBoundsFast(doc)
                : Box2D.Empty;

            int addedCount = 0;
            int deletedCount = 0;
            int transformedCount = 0;
            int copiedCount = 0;
            int propsChangedCount = 0;
            int overlapsResolved = 0;
            var unresolvedOverlapsJson = new JArray();
            var addedHandles = new JArray();
            var scriptLogs = new JArray();

            var preEditHandles = new HashSet<ulong>();
            foreach (var lay in layouts)
            {
                if (lay?.Block?.Entities == null) continue;
                foreach (var e in lay.Block.Entities)
                    if (e != null && e.Handle != 0) preEditHandles.Add(e.Handle);
            }
            var changedHandleSet = new HashSet<ulong>();
            var addedEntitiesTrack = new List<Entity>();
            bool trackLimitReported = false;

            void TrackAdded(Entity ce)
            {
                if (ce == null) return;
                if (ce.Handle != 0)
                {
                    changedHandleSet.Add(ce.Handle);
                    if (addedHandles.Count < 100) addedHandles.Add(DwgHelpers.FormatHandle(ce.Handle));
                }
                CoordinateAnchorResolver.Current?.IndexEntity(ce);
                if (ce.Owner != doc.ModelSpace) return;
                if (addedEntitiesTrack.Count < 400) addedEntitiesTrack.Add(ce);
                else if (!trackLimitReported)
                {
                    builderWarnings.Add("new_intersections: проверка ограничена первыми 400 добавленными объектами.");
                    trackLimitReported = true;
                }
            }
            void TrackChanged(Entity ce)
            {
                if (ce != null && ce.Handle != 0) changedHandleSet.Add(ce.Handle);
            }

            var anchorResolver = new CoordinateAnchorResolver();
            if (reqContext != null && reqContext["datums"] != null)
                anchorResolver.RegisterFromDatumsSpec(reqContext["datums"]);
            anchorResolver.IndexDocument(doc, doc.ModelSpace);

            var handleRemap = new Dictionary<ulong, ulong>();
            ulong ResolveRemapped(ulong h)
            {
                ulong cur = h;
                for (int guard = 0; guard < 16; guard++)
                {
                    ulong next;
                    if (!handleRemap.TryGetValue(cur, out next) || next == 0 || next == cur) break;
                    cur = next;
                }
                return cur;
            }
            void MergeRemap(Dictionary<ulong, ulong> stepMap)
            {
                if (stepMap == null || stepMap.Count == 0) return;
                foreach (var kv in stepMap)
                {
                    if (kv.Key == 0 || kv.Value == 0 || kv.Key == kv.Value) continue;
                    handleRemap[kv.Key] = kv.Value;
                }
            }
            string RewriteHandleStr(string raw)
            {
                ulong h;
                if (!DwgHelpers.TryParseHandle(raw, out h)) return raw;
                ulong mapped = ResolveRemapped(h);
                return mapped != h ? DwgHelpers.FormatHandle(mapped) : raw;
            }
            JObject RewriteOpHandles(JObject orig)
            {
                if (orig == null || handleRemap.Count == 0) return orig;
                var clone = (JObject)orig.DeepClone();
                string[] singleKeys = { "handle", "source_handle", "handle_a", "handle_b", "table_handle" };
                foreach (var k in singleKeys)
                {
                    if (clone[k] != null && clone[k].Type == JTokenType.String)
                        clone[k] = RewriteHandleStr(clone[k].Value<string>());
                }
                string[] arrayKeys = { "handles", "target_handles", "boundary_handles", "cutting_handles", "boundary", "edges" };
                foreach (var k in arrayKeys)
                {
                    if (clone[k] is JArray arr)
                    {
                        for (int ai = 0; ai < arr.Count; ai++)
                        {
                            if (arr[ai] != null && arr[ai].Type == JTokenType.String)
                                arr[ai] = RewriteHandleStr(arr[ai].Value<string>());
                        }
                    }
                }
                return clone;
            }

            using (BuildNotes.Scope(builderWarnings))
            using (CoordinateAnchorResolver.PushScope(anchorResolver))
            {
            for (int i = 0; i < operations.Count; i++)
            {
                ct.ThrowIfCancellationRequested();
                currentOpIndex = i;
                var (action, rawOpObj, rawHandles) = operations[i];
                var opObj = RewriteOpHandles(rawOpObj);
                var handles = (rawHandles != null && handleRemap.Count > 0)
                    ? new HashSet<ulong>(rawHandles.Select(ResolveRemapped))
                    : rawHandles;
                var targetBlk = targetBlocks[i];

                switch (action)
                {
                    case GeometryAction.Add:
                    {
                        if (opObj["entities"] is JArray addEnts)
                        {
                            foreach (var es in addEnts.OfType<JObject>())
                            {
                                foreach (var ce in PrimitiveBuilder.BuildAndAddPrimitive(doc, targetBlk, es, defaultScale, builderWarnings))
                                {
                                    addedCount++;
                                    TrackAdded(ce);
                                }
                            }
                        }
                        else if (opObj["macro"] != null)
                        {
                            int beforeN = targetBlk.Entities.Count;
                            addedCount += DwgBuilder.ExecuteMacro(
                                doc, targetBlk, opObj.Value<string>("macro").Trim().ToLowerInvariant(), opObj, defaultScale, null, builderWarnings);
                            for (int mi = beforeN; mi < targetBlk.Entities.Count; mi++)
                                TrackAdded(targetBlk.Entities[mi]);
                        }
                        else if (opObj["entity"] is JObject singleEnt)
                        {
                            foreach (var ce in PrimitiveBuilder.BuildAndAddPrimitive(doc, targetBlk, singleEnt, defaultScale, builderWarnings))
                            {
                                addedCount++;
                                TrackAdded(ce);
                            }
                        }
                        else if (opObj["type"] != null || opObj["block_name"] != null || opObj["symbol"] != null)
                        {
                            var normalizedEnt = (JObject)opObj.DeepClone();
                            if (normalizedEnt["type"] == null && (normalizedEnt["block_name"] != null || normalizedEnt["symbol"] != null))
                                normalizedEnt["type"] = "insert";
                            if (normalizedEnt["symbol"] == null && normalizedEnt["block_name"] != null)
                                normalizedEnt["symbol"] = normalizedEnt["block_name"];
                            if (normalizedEnt["pos"] == null && normalizedEnt["position"] != null)
                                normalizedEnt["pos"] = normalizedEnt["position"];
                            if (normalizedEnt["attributes"] is JArray attrArr)
                            {
                                var attrObj = new JObject();
                                foreach (var a in attrArr.OfType<JObject>())
                                {
                                    string t = (a.Value<string>("tag") ?? "").Trim();
                                    if (!string.IsNullOrEmpty(t))
                                        attrObj[t] = (a["value"] ?? a["new_value"])?.ToString() ?? "";
                                }
                                normalizedEnt["attributes"] = attrObj;
                            }
                            foreach (var ce in PrimitiveBuilder.BuildAndAddPrimitive(doc, targetBlk, normalizedEnt, defaultScale, builderWarnings))
                            {
                                addedCount++;
                                TrackAdded(ce);
                            }
                        }
                        break;
                    }

                    case GeometryAction.Delete:
                    {
                        var matched = SelectTargetEntities(doc, opObj, handles);
                        if (matched.Count == 0)
                            builderWarnings.Add($"delete: не найдено объектов по фильтру (ключи: {string.Join(", ", opObj.Properties().Select(p => p.Name))}).");
                        foreach (var (blk, ent) in matched)
                        {
                            if (blk.Entities.Remove(ent))
                                deletedCount++;
                        }
                        break;
                    }

                    case GeometryAction.Move:
                    {
                        var deltaTok = opObj["delta"] ?? opObj["offset"] ?? opObj["delta_mm"] ?? opObj["offset_mm"];
                        XYZ delta = deltaTok != null
                            ? PrimitiveBuilder.ParseXYZ(deltaTok)
                            : new XYZ(
                                PrimitiveBuilder.ToDouble(opObj["dx"] ?? opObj["delta_x"] ?? opObj["offset_x"]),
                                PrimitiveBuilder.ToDouble(opObj["dy"] ?? opObj["delta_y"] ?? opObj["offset_y"]),
                                PrimitiveBuilder.ToDouble(opObj["dz"] ?? opObj["delta_z"] ?? opObj["offset_z"]));
                        if (Math.Abs(delta.X) < 1e-9 && Math.Abs(delta.Y) < 1e-9 && Math.Abs(delta.Z) < 1e-9)
                        {
                            builderWarnings.Add("move: смещение равно (0, 0, 0) — укажите delta:[dx,dy] или dx/dy.");
                            break;
                        }
                        bool moveCompanionHatches = opObj.Value<bool?>("move_companion_hatches") ?? true;
                        var selected = SelectTargetEntities(doc, opObj, handles, modelOnly: true);
                        if (selected.Count == 0)
                            builderWarnings.Add($"move: не найдено объектов по фильтру (укажите handles:[...], block_name, filter_layer или filter_bbox; получены ключи: {string.Join(", ", opObj.Properties().Select(p => p.Name))}).");
                        int companions = 0;
                        var movedSet = new HashSet<Entity>(selected.Select(s => s.entity));
                        // Precompute hatch bounds ONCE per block (O(H) instead of O(M*H)) for companion hatch moves
                        Dictionary<BlockRecord, List<(Hatch hatch, Box2D bounds)>> hatchCacheByBlk = null;
                        if (moveCompanionHatches && selected.Count > 0)
                        {
                            hatchCacheByBlk = new Dictionary<BlockRecord, List<(Hatch, Box2D)>>();
                        }
                        foreach (var (blk, ent) in selected)
                        {
                            // Capture original bounds BEFORE moving so co-located column/wall fill hatches move together!
                            Box2D preBounds = (moveCompanionHatches && (ent is LwPolyline || ent is Circle))
                                ? GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity)
                                : Box2D.Empty;
                            ProceduralGeometry.TranslateEntity(ent, delta);
                            transformedCount++;
                            TrackChanged(ent);

                            if (preBounds.IsValid && blk?.Entities != null && hatchCacheByBlk != null)
                            {
                                if (!hatchCacheByBlk.TryGetValue(blk, out var blkHatches))
                                {
                                    blkHatches = new List<(Hatch, Box2D)>();
                                    foreach (var h in blk.Entities.OfType<Hatch>())
                                    {
                                        if (movedSet.Contains(h)) continue;
                                        var hb = GeometryMath2D.ComputeEntityBounds(h, Xform2D.Identity);
                                        if (hb.IsValid) blkHatches.Add((h, hb));
                                    }
                                    hatchCacheByBlk[blk] = blkHatches;
                                }
                                // The fill of a closed outline has the same extents.
                                double same = 0.005 * Math.Max(preBounds.Width, preBounds.Height);
                                foreach (var (h, hb) in blkHatches)
                                {
                                    if (movedSet.Contains(h)) continue;
                                    if (Math.Abs(hb.MinX - preBounds.MinX) <= same &&
                                        Math.Abs(hb.MaxX - preBounds.MaxX) <= same &&
                                        Math.Abs(hb.MinY - preBounds.MinY) <= same &&
                                        Math.Abs(hb.MaxY - preBounds.MaxY) <= same)
                                    {
                                        if (IsLayerLocked(h)) continue;
                                        ProceduralGeometry.TranslateEntity(h, delta);
                                        movedSet.Add(h);
                                        transformedCount++;
                                        TrackChanged(h);
                                        companions++;
                                    }
                                }
                            }
                        }
                        if (companions > 0)
                            builderWarnings.Add($"move: вместе с контурами перенесены их штриховки ({companions}). Чтобы оставить их, задайте move_companion_hatches=false.");
                        break;
                    }

                    case GeometryAction.Rotate:
                    {
                        bool hasExplicitBase = opObj["base_point"] != null || opObj["center"] != null;
                        bool aroundEach = (opObj.Value<bool?>("around_each_center") ?? opObj.Value<bool?>("per_entity") ?? false) || !hasExplicitBase;
                        var basePt = hasExplicitBase ? PrimitiveBuilder.ParseXYZ(opObj["base_point"] ?? opObj["center"]) : XYZ.Zero;
                        double angleDeg = PrimitiveBuilder.ToDouble(opObj["angle_deg"] ?? opObj["angle"]);
                        if (Math.Abs(angleDeg % 360.0) < 1e-12) break;

                        var matched = SelectTargetEntities(doc, opObj, handles, modelOnly: true);
                        if (matched.Count == 0)
                            builderWarnings.Add($"rotate: не найдено объектов по фильтру (ключи: {string.Join(", ", opObj.Properties().Select(p => p.Name))}).");
                        // Preflight validate every matched entity before mutating any of them.
                        foreach (var (_, ent) in matched)
                            ProceduralGeometry.ValidateCanRotateEntity2D(ent);
                        foreach (var (_, ent) in matched)
                        {
                            double cx = basePt.X, cy = basePt.Y;
                            if (aroundEach)
                            {
                                var c = ResolveEntityPivot2D(ent);
                                cx = c.X; cy = c.Y;
                            }
                            ProceduralGeometry.RotateEntity2D(ent, cx, cy, angleDeg);
                            transformedCount++;
                            TrackChanged(ent);
                        }
                        break;
                    }

                    case GeometryAction.Scale:
                    {
                        bool hasExplicitBase = opObj["base_point"] != null || opObj["center"] != null;
                        bool aroundEach = (opObj.Value<bool?>("around_each_center") ?? opObj.Value<bool?>("per_entity") ?? false) || !hasExplicitBase;
                        var basePt = hasExplicitBase ? PrimitiveBuilder.ParseXYZ(opObj["base_point"] ?? opObj["center"]) : XYZ.Zero;
                        double factorX = 1.0, factorY = 1.0;
                        var factorTok = opObj["factor"] ?? opObj["scale"];
                        if (factorTok is JArray fa && fa.Count >= 2)
                        {
                            factorX = PrimitiveBuilder.ToDouble(fa[0], 1.0);
                            factorY = PrimitiveBuilder.ToDouble(fa[1], factorX);
                        }
                        else if (factorTok is JObject fo)
                        {
                            factorX = PrimitiveBuilder.ToDouble(fo["x"] ?? fo["sx"] ?? fo["x_scale"] ?? fo["scale_x"] ?? fo["xscale"], 1.0);
                            factorY = PrimitiveBuilder.ToDouble(fo["y"] ?? fo["sy"] ?? fo["y_scale"] ?? fo["scale_y"] ?? fo["yscale"], factorX);
                        }
                        else if (factorTok != null)
                        {
                            factorX = factorY = PrimitiveBuilder.ToDouble(factorTok, 1.0);
                        }
                        var fxTok = opObj["factor_x"] ?? opObj["scale_x"] ?? opObj["x_scale"] ?? opObj["xscale"];
                        var fyTok = opObj["factor_y"] ?? opObj["scale_y"] ?? opObj["y_scale"] ?? opObj["yscale"];
                        if (fxTok != null) factorX = PrimitiveBuilder.ToDouble(fxTok, factorX);
                        if (fyTok != null) factorY = PrimitiveBuilder.ToDouble(fyTok, factorY);
                        if (Math.Abs(factorX - 1.0) < 1e-12 && Math.Abs(factorY - 1.0) < 1e-12) break;

                        var matched = SelectTargetEntities(doc, opObj, handles, modelOnly: true);
                        if (matched.Count == 0)
                            builderWarnings.Add($"scale: не найдено объектов по фильтру (укажите handles:[...], block_name, filter_layer или filter_bbox; получены ключи: {string.Join(", ", opObj.Properties().Select(p => p.Name))}).");
                        if (factorX <= 1e-6 || factorY <= 1e-6)
                            throw new ArgumentException($"scale: коэффициент должен быть больше нуля, получено {factorX}, {factorY}. Для отражения используйте mirror.");
                        bool unequal = Math.Abs(factorX - factorY) > 1e-12;
                        if (unequal)
                        {
                            var refused = matched.Select(m => (m.entity, why: PlanarTransform.WhyNotUnequal(m.entity))).Where(m => m.why != null).ToList();
                            if (refused.Count > 0)
                                throw new ArgumentException("scale: разный масштаб по X и Y не поддерживается для " +
                                    string.Join("; ", refused.Take(5).Select(m => $"{m.entity.ObjectName} #{DwgHelpers.FormatHandle(m.entity.Handle)} ({m.why})")) +
                                    (refused.Count > 5 ? $" и ещё {refused.Count - 5}" : "") + ". Чертёж не изменён.");
                        }
                        foreach (var (blk, ent) in matched)
                        {
                            double cx = basePt.X, cy = basePt.Y;
                            if (aroundEach)
                            {
                                var c = ResolveEntityPivot2D(ent);
                                cx = c.X; cy = c.Y;
                            }
                            if (unequal && ent is Circle round)
                            {
                                var ellipse = PlanarTransform.ToEllipse(round, cx, cy, factorX, factorY);
                                blk.Entities.Add(ellipse);
                                blk.Entities.Remove(ent);
                                MergeRemap(new Dictionary<ulong, ulong> { [ent.Handle] = ellipse.Handle });
                                transformedCount++;
                                TrackAdded(ellipse);
                                continue;
                            }
                            ProceduralGeometry.ScaleEntity2D(ent, cx, cy, factorX, factorY);
                            transformedCount++;
                            TrackChanged(ent);
                        }
                        break;
                    }

                    case GeometryAction.Mirror:
                    {
                        var p1 = PrimitiveBuilder.ParseXY(opObj["p1"] ?? opObj["axis_start"]);
                        var p2 = PrimitiveBuilder.ParseXY(opObj["p2"] ?? opObj["axis_end"], new XY(p1.X, p1.Y + 100.0));
                        bool deleteSource = opObj.Value<bool?>("delete_source") ?? false;

                        foreach (var (blk, ent) in SelectTargetEntities(doc, opObj, handles, modelOnly: true))
                        {
                            if (!CanMirrorEntity2D(ent))
                            {
                                builderWarnings.Add($"mirror: тип сущности '{ent.GetType().Name}' (#{DwgHelpers.FormatHandle(ent.Handle)}) не поддерживает 2D-зеркалирование и пропущен.");
                                continue;
                            }
                            Entity target = ent;
                            if (!deleteSource)
                            {
                                target = ent.Clone() as Entity;
                                if (target == null) continue;
                                blk.Entities.Add(target);
                                copiedCount++;
                            }
                            MirrorEntity2D(target, p1, p2);
                            transformedCount++;
                            if (!deleteSource) TrackAdded(target);
                            else TrackChanged(target);
                        }
                        break;
                    }

                    case GeometryAction.Copy:
                    {
                        var deltas = new List<XYZ>();
                        if (opObj["deltas"] is JArray dArr)
                        {
                            foreach (var dt in dArr)
                                deltas.Add(PrimitiveBuilder.ParseXYZ(dt));
                        }
                        else if (opObj["rows"] != null || opObj["cols"] != null)
                        {
                            int rows = Math.Max(1, Math.Min(200, opObj.Value<int?>("rows") ?? 1));
                            int cols = Math.Max(1, Math.Min(200, opObj.Value<int?>("cols") ?? 1));
                            double dx = PrimitiveBuilder.ToDouble(opObj["col_spacing"] ?? opObj["dx"]);
                            double dy = PrimitiveBuilder.ToDouble(opObj["row_spacing"] ?? opObj["dy"]);
                            for (int r = 0; r < rows; r++)
                                for (int c = 0; c < cols; c++)
                                    if (r != 0 || c != 0)
                                        deltas.Add(new XYZ(c * dx, r * dy, 0));
                        }
                        else if (opObj["delta"] != null || opObj["offset"] != null || opObj["delta_mm"] != null || opObj["offset_mm"] != null)
                        {
                            deltas.Add(PrimitiveBuilder.ParseXYZ(opObj["delta"] ?? opObj["offset"] ?? opObj["delta_mm"] ?? opObj["offset_mm"]));
                        }
                        else if (opObj["dx"] != null || opObj["dy"] != null || opObj["dz"] != null ||
                                 opObj["delta_x"] != null || opObj["delta_y"] != null || opObj["delta_z"] != null ||
                                 opObj["offset_x"] != null || opObj["offset_y"] != null || opObj["offset_z"] != null)
                        {
                            deltas.Add(new XYZ(
                                PrimitiveBuilder.ToDouble(opObj["dx"] ?? opObj["delta_x"] ?? opObj["offset_x"]),
                                PrimitiveBuilder.ToDouble(opObj["dy"] ?? opObj["delta_y"] ?? opObj["offset_y"]),
                                PrimitiveBuilder.ToDouble(opObj["dz"] ?? opObj["delta_z"] ?? opObj["offset_z"])));
                        }

                        var sources = SelectTargetEntities(doc, opObj, handles, modelOnly: true);
                        foreach (var (blk, ent) in sources)
                        {
                            foreach (var d in deltas)
                            {
                                if (ent.Clone() is Entity clone)
                                {
                                    blk.Entities.Add(clone);
                                    ProceduralGeometry.TranslateEntity(clone, d);
                                    copiedCount++;
                                    TrackAdded(clone);
                                }
                            }
                        }
                        break;
                    }

                    case GeometryAction.SetProperties:
                    {
                        foreach (var (_, ent) in SelectTargetEntities(doc, opObj, handles))
                        {
                            var before = EditableTraits(ent);
                            bool attributesChanged = false;
                            PrimitiveBuilder.ApplyCommonTraits(doc, ent, opObj, ent.Layer?.Name ?? "0");
                            if (opObj["text"] != null)
                            {
                                string newTxt = opObj.Value<string>("text") ?? "";
                                if (ent is TextEntity te) te.Value = newTxt;
                                else if (ent is MText mt) mt.Value = newTxt.Replace("\n", "\\P");
                                else if (ent is MultiLeader ml && ml.ContextData != null) ml.ContextData.TextLabel = newTxt;
                                else if (ent is Dimension dm && dm.Text != newTxt)
                                {
                                    dm.Text = newTxt;
                                    PlanarTransform.Redraw(dm);
                                }
                            }
                            if (ent is Insert insProp && insProp.Attributes != null && opObj["attributes"] is JObject attrUpd)
                            {
                                foreach (var prop in attrUpd.Properties())
                                {
                                    var att = insProp.Attributes.FirstOrDefault(a =>
                                        a != null && string.Equals(a.Tag ?? "", prop.Name, StringComparison.OrdinalIgnoreCase));
                                    if (att == null)
                                    {
                                        builderWarnings.Add($"set_properties: атрибут {prop.Name} не найден у #{DwgHelpers.FormatHandle(ent.Handle)}.");
                                        continue;
                                    }
                                    string value = prop.Value?.ToString() ?? "";
                                    if (att.Value == value) continue;
                                    att.Value = value;
                                    attributesChanged = true;
                                }
                            }
                            if (!attributesChanged && before.Equals(EditableTraits(ent))) continue;
                            propsChangedCount++;
                            TrackChanged(ent);
                        }
                        break;
                    }

                    case GeometryAction.Stretch:
                    {
                        XYZ delta = (opObj["delta"] != null || opObj["offset"] != null)
                            ? PrimitiveBuilder.ParseXYZ(opObj["delta"] ?? opObj["offset"])
                            : new XYZ(PrimitiveBuilder.ToDouble(opObj["dx"]), PrimitiveBuilder.ToDouble(opObj["dy"]), PrimitiveBuilder.ToDouble(opObj["dz"]));
                        if (Math.Abs(delta.X) < 1e-9 && Math.Abs(delta.Y) < 1e-9 && Math.Abs(delta.Z) < 1e-9)
                        {
                            builderWarnings.Add("stretch: смещение равно (0, 0) — укажите delta:[dx,dy] или dx/dy.");
                            break;
                        }

                        var stretchPoly = ParsePolygonXY(opObj["polygon"] ?? opObj["window_polygon"] ?? opObj["vertices"]);
                        Box2D stretchBox = Box2D.Empty;
                        bool hasWindow = false;
                        if (stretchPoly != null && stretchPoly.Count >= 3)
                        {
                            foreach (var pt in stretchPoly) stretchBox.Include(pt);
                            hasWindow = stretchBox.IsValid;
                        }
                        else if ((opObj["window"] ?? opObj["bbox"] ?? opObj["filter_bbox"]) is JArray wb && wb.Count >= 4)
                        {
                            double x1 = PrimitiveBuilder.ToDouble(wb[0]), y1 = PrimitiveBuilder.ToDouble(wb[1]);
                            double x2 = PrimitiveBuilder.ToDouble(wb[2]), y2 = PrimitiveBuilder.ToDouble(wb[3]);
                            stretchBox = new Box2D(Math.Min(x1, x2), Math.Min(y1, y2), Math.Max(x1, x2), Math.Max(y1, y2));
                            hasWindow = stretchBox.IsValid;
                        }
                        if (!hasWindow)
                        {
                            builderWarnings.Add("stretch: укажите область захвата вершин window:[minX,minY,maxX,maxY] или polygon:[[x,y],...].");
                            break;
                        }

                        bool PointInStretchZone(double px, double py)
                        {
                            if (!stretchBox.Contains(px, py)) return false;
                            return stretchPoly == null || PolygonBoolean2D.PointInRing(new XY(px, py), stretchPoly);
                        }

                        // Use explicit entity filter if provided, otherwise select all intersecting entities in stretchBox
                        var stretchTargets = SelectTargetEntities(doc, opObj, handles, modelOnly: true);
                        if (stretchTargets.Count == 0 && !HasExplicitEntityFilter(opObj))
                        {
                            var autoSpec = (JObject)opObj.DeepClone();
                            autoSpec["filter_bbox"] = new JArray(stretchBox.MinX, stretchBox.MinY, stretchBox.MaxX, stretchBox.MaxY);
                            stretchTargets = SelectTargetEntities(doc, autoSpec, handles, modelOnly: true);
                        }

                        var notStretched = new HashSet<string>();
                        foreach (var (_, ent) in stretchTargets)
                        {
                            bool modified = false;
                            if (ent is Line ln)
                            {
                                if (PointInStretchZone(ln.StartPoint.X, ln.StartPoint.Y))
                                {
                                    ln.StartPoint = new XYZ(ln.StartPoint.X + delta.X, ln.StartPoint.Y + delta.Y, ln.StartPoint.Z + delta.Z);
                                    modified = true;
                                }
                                if (PointInStretchZone(ln.EndPoint.X, ln.EndPoint.Y))
                                {
                                    ln.EndPoint = new XYZ(ln.EndPoint.X + delta.X, ln.EndPoint.Y + delta.Y, ln.EndPoint.Z + delta.Z);
                                    modified = true;
                                }
                            }
                            else if (ent is LwPolyline lwp && lwp.Vertices != null)
                            {
                                foreach (var v in lwp.Vertices)
                                {
                                    if (PointInStretchZone(v.Location.X, v.Location.Y))
                                    {
                                        v.Location = new XY(v.Location.X + delta.X, v.Location.Y + delta.Y);
                                        modified = true;
                                    }
                                }
                            }
                            else if (ent is Polyline2D p2 && p2.Vertices != null)
                            {
                                foreach (var v in p2.Vertices)
                                {
                                    if (PointInStretchZone(v.Location.X, v.Location.Y))
                                    {
                                        v.Location = new XYZ(v.Location.X + delta.X, v.Location.Y + delta.Y, v.Location.Z + delta.Z);
                                        modified = true;
                                    }
                                }
                            }
                            else if (ent is Polyline3D p3 && p3.Vertices != null)
                            {
                                foreach (var v in p3.Vertices)
                                {
                                    if (PointInStretchZone(v.Location.X, v.Location.Y))
                                    {
                                        v.Location = new XYZ(v.Location.X + delta.X, v.Location.Y + delta.Y, v.Location.Z + delta.Z);
                                        modified = true;
                                    }
                                }
                            }
                            else if (ent is Insert ins && PointInStretchZone(ins.InsertPoint.X, ins.InsertPoint.Y))
                            {
                                ProceduralGeometry.TranslateEntity(ins, delta);
                                modified = true;
                            }
                            else if (ent is TextEntity te && PointInStretchZone(te.InsertPoint.X, te.InsertPoint.Y))
                            {
                                ProceduralGeometry.TranslateEntity(te, delta);
                                modified = true;
                            }
                            else if (ent is MText mt && PointInStretchZone(mt.InsertPoint.X, mt.InsertPoint.Y))
                            {
                                ProceduralGeometry.TranslateEntity(mt, delta);
                                modified = true;
                            }
                            else if (ent is Circle cir && PointInStretchZone(cir.Center.X, cir.Center.Y))
                            {
                                ProceduralGeometry.TranslateEntity(cir, delta);
                                modified = true;
                            }
                            else if (ent is Arc arc && PointInStretchZone(arc.Center.X, arc.Center.Y))
                            {
                                ProceduralGeometry.TranslateEntity(arc, delta);
                                modified = true;
                            }
                            else if (ent is DimensionLinear dl)
                            {
                                bool m1 = PointInStretchZone(dl.FirstPoint.X, dl.FirstPoint.Y);
                                bool m2 = PointInStretchZone(dl.SecondPoint.X, dl.SecondPoint.Y);
                                bool md = PointInStretchZone(dl.DefinitionPoint.X, dl.DefinitionPoint.Y);
                                bool mTxt = PointInStretchZone(dl.TextMiddlePoint.X, dl.TextMiddlePoint.Y);
                                if (m1) dl.FirstPoint = new XYZ(dl.FirstPoint.X + delta.X, dl.FirstPoint.Y + delta.Y, dl.FirstPoint.Z);
                                if (m2) dl.SecondPoint = new XYZ(dl.SecondPoint.X + delta.X, dl.SecondPoint.Y + delta.Y, dl.SecondPoint.Z);
                                if (md) dl.DefinitionPoint = new XYZ(dl.DefinitionPoint.X + delta.X, dl.DefinitionPoint.Y + delta.Y, dl.DefinitionPoint.Z);
                                if (mTxt) dl.TextMiddlePoint = new XYZ(dl.TextMiddlePoint.X + delta.X, dl.TextMiddlePoint.Y + delta.Y, dl.TextMiddlePoint.Z);
                                else if (m1 ^ m2) dl.TextMiddlePoint = new XYZ(dl.TextMiddlePoint.X + delta.X * 0.5, dl.TextMiddlePoint.Y + delta.Y * 0.5, dl.TextMiddlePoint.Z);
                                if (m1 || m2 || md || mTxt)
                                {
                                    modified = true;
                                }
                            }
                            else if (ent is DimensionAligned da)
                            {
                                bool m1 = PointInStretchZone(da.FirstPoint.X, da.FirstPoint.Y);
                                bool m2 = PointInStretchZone(da.SecondPoint.X, da.SecondPoint.Y);
                                bool md = PointInStretchZone(da.DefinitionPoint.X, da.DefinitionPoint.Y);
                                bool mTxt = PointInStretchZone(da.TextMiddlePoint.X, da.TextMiddlePoint.Y);
                                if (m1) da.FirstPoint = new XYZ(da.FirstPoint.X + delta.X, da.FirstPoint.Y + delta.Y, da.FirstPoint.Z);
                                if (m2) da.SecondPoint = new XYZ(da.SecondPoint.X + delta.X, da.SecondPoint.Y + delta.Y, da.SecondPoint.Z);
                                if (md) da.DefinitionPoint = new XYZ(da.DefinitionPoint.X + delta.X, da.DefinitionPoint.Y + delta.Y, da.DefinitionPoint.Z);
                                if (mTxt) da.TextMiddlePoint = new XYZ(da.TextMiddlePoint.X + delta.X, da.TextMiddlePoint.Y + delta.Y, da.TextMiddlePoint.Z);
                                else if (m1 ^ m2) da.TextMiddlePoint = new XYZ(da.TextMiddlePoint.X + delta.X * 0.5, da.TextMiddlePoint.Y + delta.Y * 0.5, da.TextMiddlePoint.Z);
                                if (m1 || m2 || md || mTxt)
                                {
                                    modified = true;
                                }
                            }
                            else if (ent is DimensionRadius dr)
                            {
                                bool ma = PointInStretchZone(dr.AngleVertex.X, dr.AngleVertex.Y);
                                bool md = PointInStretchZone(dr.DefinitionPoint.X, dr.DefinitionPoint.Y);
                                if (ma) dr.AngleVertex = new XYZ(dr.AngleVertex.X + delta.X, dr.AngleVertex.Y + delta.Y, dr.AngleVertex.Z);
                                if (md) dr.DefinitionPoint = new XYZ(dr.DefinitionPoint.X + delta.X, dr.DefinitionPoint.Y + delta.Y, dr.DefinitionPoint.Z);
                                if (ma || md)
                                {
                                    modified = true;
                                }
                            }
                            else if (ent is DimensionDiameter dd)
                            {
                                bool ma = PointInStretchZone(dd.AngleVertex.X, dd.AngleVertex.Y);
                                bool md = PointInStretchZone(dd.DefinitionPoint.X, dd.DefinitionPoint.Y);
                                if (ma) dd.AngleVertex = new XYZ(dd.AngleVertex.X + delta.X, dd.AngleVertex.Y + delta.Y, dd.AngleVertex.Z);
                                if (md) dd.DefinitionPoint = new XYZ(dd.DefinitionPoint.X + delta.X, dd.DefinitionPoint.Y + delta.Y, dd.DefinitionPoint.Z);
                                if (ma || md)
                                {
                                    modified = true;
                                }
                            }

                            else if (!(ent is Line || ent is LwPolyline || ent is Polyline2D || ent is Polyline3D || ent is Insert ||
                                       ent is TextEntity || ent is MText || ent is Circle))
                            {
                                notStretched.Add(ent.ObjectName);
                            }

                            if (modified && ent is Dimension redraw) PlanarTransform.Redraw(redraw);
                            if (modified)
                            {
                                transformedCount++;
                                TrackChanged(ent);
                            }
                        }
                        if (notStretched.Count > 0)
                            builderWarnings.Add($"stretch: объекты типов {string.Join(", ", notStretched)} не растягиваются и остались на месте.");
                        break;
                    }

                    case GeometryAction.Offset:
                    {
                        double dist = PrimitiveBuilder.ToDouble(opObj["distance"] ?? opObj["dist"] ?? opObj["offset"]);
                        if (Math.Abs(dist) < 1e-6)
                        {
                            builderWarnings.Add("offset: укажите ненулевое смещение distance (>0 наружу для замкнутых контуров, <0 внутрь).");
                            break;
                        }
                        bool keepOriginal = opObj.Value<bool?>("keep_original") ?? true;
                        XY? sidePt = opObj["side_point"] != null ? PrimitiveBuilder.ParseXY(opObj["side_point"]) : (XY?)null;

                        var rawVerts = ParsePolygonXY(opObj["vertices"] ?? opObj["points"]);
                        if (rawVerts != null && rawVerts.Count >= 2)
                        {
                            bool isClosed = opObj.Value<bool?>("closed") ?? (rawVerts.Count >= 3);
                            var offPts = OffsetPolyline2D(rawVerts, isClosed, dist, sidePt);
                            if (offPts != null && offPts.Count >= 2)
                            {
                                var pl = new LwPolyline { IsClosed = isClosed };
                                foreach (var pt in offPts) pl.Vertices.Add(new LwPolyline.Vertex(pt));
                                PrimitiveBuilder.ApplyCommonTraits(doc, pl, opObj, opObj.Value<string>("layer") ?? "0");
                                targetBlk.Entities.Add(pl);
                                addedCount++;
                                TrackAdded(pl);
                            }
                            else
                            {
                                builderWarnings.Add("offset: не удалось построить эквидистанту (контур выродился при сжатии внутрь).");
                            }
                            break;
                        }

                        var sources = SelectTargetEntities(doc, opObj, handles);
                        if (sources.Count == 0)
                        {
                            builderWarnings.Add("offset: не найдено объектов по фильтру (укажите handles:[...] или vertices:[[x,y],...]).");
                            break;
                        }
                        foreach (var (blk, ent) in sources)
                        {
                            Entity created = null;
                            if (HasCurvedSegments(ent))
                                throw new ArgumentException($"operations[{i}] offset: дуговые сегменты полилинии #{DwgHelpers.FormatHandle(ent.Handle)} не поддерживаются.");
                            if (ent is Line ln)
                            {
                                var pts = new List<XY> { new XY(ln.StartPoint.X, ln.StartPoint.Y), new XY(ln.EndPoint.X, ln.EndPoint.Y) };
                                var off = OffsetPolyline2D(pts, false, dist, sidePt);
                                if (off != null && off.Count == 2)
                                    created = new Line(new XYZ(off[0].X, off[0].Y, ln.StartPoint.Z), new XYZ(off[1].X, off[1].Y, ln.EndPoint.Z));
                            }
                            else if (ent is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count >= 2)
                            {
                                var pts = lwp.Vertices.Select(v => v.Location).ToList();
                                var off = OffsetPolyline2D(pts, lwp.IsClosed, dist, sidePt);
                                if (off != null && off.Count >= 2)
                                {
                                    var nl = new LwPolyline { IsClosed = lwp.IsClosed, Elevation = lwp.Elevation };
                                    foreach (var pt in off) nl.Vertices.Add(new LwPolyline.Vertex(pt));
                                    created = nl;
                                }
                            }
                            else if (ent is Polyline2D p2 && p2.Vertices != null && p2.Vertices.Count >= 2)
                            {
                                var pts = p2.Vertices.Select(v => new XY(v.Location.X, v.Location.Y)).ToList();
                                var off = OffsetPolyline2D(pts, p2.IsClosed, dist, sidePt);
                                if (off != null && off.Count >= 2)
                                {
                                    var nl = new LwPolyline { IsClosed = p2.IsClosed };
                                    foreach (var pt in off) nl.Vertices.Add(new LwPolyline.Vertex(pt));
                                    created = nl;
                                }
                            }
                            else if (ent is Circle cir)
                            {
                                // Arc derives from Circle. Preserve the actual type, angles and object plane.
                                double nr = cir.Radius + dist;
                                if (nr > 1e-4)
                                {
                                    var curve = (Circle)cir.Clone();
                                    curve.Radius = nr;
                                    created = curve;
                                }
                            }

                            if (created == null)
                            {
                                builderWarnings.Add($"offset: #{DwgHelpers.FormatHandle(ent.Handle)} — неподдерживаемый тип или вырожденная эквидистанта.");
                                continue;
                            }
                            CopyEntityTraits(ent, created, null);
                            if (opObj["layer"] != null || opObj["color"] != null || opObj["linetype"] != null || opObj["lineweight"] != null)
                                PrimitiveBuilder.ApplyCommonTraits(doc, created, opObj, ent.Layer?.Name ?? "0");
                            blk.Entities.Add(created);
                            addedCount++;
                            TrackAdded(created);
                            if (!keepOriginal && blk.Entities.Remove(ent))
                                deletedCount++;
                        }
                        break;
                    }

                    case GeometryAction.ClipToPolygon:
                    {
                        var clipPoly = ParsePolygonXY(opObj["polygon"] ?? opObj["vertices"] ?? opObj["boundary"]);
                        if (clipPoly == null || clipPoly.Count < 3)
                        {
                            builderWarnings.Add("clip_to_polygon: укажите замкнутый контур polygon:[[x,y],...] (минимум 3 вершины).");
                            break;
                        }
                        string modeStr = (opObj.Value<string>("mode") ?? "inside").Trim().ToLowerInvariant();
                        bool keepInside = modeStr != "outside" && modeStr != "cut_inside" && modeStr != "erase_inside";
                        string clipModeStr = (opObj.Value<string>("clip_mode") ?? opObj.Value<string>("selection_mode") ?? "geometry")
                            .Trim().ToLowerInvariant();
                        bool byCenter = clipModeStr == "center" || clipModeStr == "by_center";

                        var clipBox = Box2D.Empty;
                        foreach (var pt in clipPoly) clipBox.Include(pt);
                        var clipRings = new List<List<XY>> { clipPoly };

                        var clipTargets = SelectTargetEntities(doc, opObj, handles);
                        if (clipTargets.Count == 0 && !HasExplicitEntityFilter(opObj))
                        {
                            var autoSpec = (JObject)opObj.DeepClone();
                            autoSpec["filter_bbox"] = new JArray(clipBox.MinX, clipBox.MinY, clipBox.MaxX, clipBox.MaxY);
                            clipTargets = SelectTargetEntities(doc, autoSpec, handles);
                        }

                        foreach (var (blk, ent) in clipTargets)
                        {
                            if (byCenter)
                            {
                                XY centerPt = ResolveClipCenter2D(ent);
                                bool isIn = PolygonBoolean2D.PointInRing(centerPt, clipPoly);
                                if (isIn != keepInside)
                                {
                                    if (blk.Entities.Remove(ent)) deletedCount++;
                                }
                                continue;
                            }

                            if (HasCurvedSegments(ent))
                                throw new ArgumentException($"operations[{i}] clip_to_polygon: дуговые сегменты полилинии #{DwgHelpers.FormatHandle(ent.Handle)} не поддерживаются.");
                            if (ent is Line ln)
                            {
                                var a = new XY(ln.StartPoint.X, ln.StartPoint.Y);
                                var b = new XY(ln.EndPoint.X, ln.EndPoint.Y);
                                double dx = b.X - a.X, dy = b.Y - a.Y;
                                if (GeometryMath2D.Distance(a, b) < 1e-7)
                                {
                                    builderWarnings.Add($"clip_to_polygon: #{DwgHelpers.FormatHandle(ln.Handle)} — вырожденная проекция XY.");
                                    continue;
                                }
                                XYZ Lift(XY point)
                                {
                                    double t = Math.Abs(dx) >= Math.Abs(dy) ? (point.X - a.X) / dx : (point.Y - a.Y) / dy;
                                    return new XYZ(point.X, point.Y, ln.StartPoint.Z + t * (ln.EndPoint.Z - ln.StartPoint.Z));
                                }
                                var clipped = PolygonBoolean2D.ClipSegmentToPolygons(a, b, clipRings, keepInside);
                                bool unchanged = clipped.Count == 1 &&
                                    GeometryMath2D.Distance(clipped[0].Item1, a) < 1e-4 &&
                                    GeometryMath2D.Distance(clipped[0].Item2, b) < 1e-4;
                                if (unchanged) continue;

                                if (blk.Entities.Remove(ln)) deletedCount++;
                                foreach (var seg in clipped)
                                {
                                    if (GeometryMath2D.Distance(seg.Item1, seg.Item2) < 1e-4) continue;
                                    var nl = new Line(Lift(seg.Item1), Lift(seg.Item2));
                                    CopyEntityTraits(ln, nl, null);
                                    blk.Entities.Add(nl);
                                    addedCount++;
                                    TrackAdded(nl);
                                }
                            }
                            else if (ent is LwPolyline lwp && lwp.Vertices != null && lwp.Vertices.Count >= 2)
                            {
                                var pts = lwp.Vertices.Select(v => v.Location).ToList();
                                if (lwp.IsClosed && pts.Count >= 3)
                                {
                                    var boolRes = PolygonBoolean2D.Execute(
                                        new List<List<XY>> { pts },
                                        clipRings,
                                        keepInside ? PolyBoolOp.Intersect : PolyBoolOp.Subtract);
                                    if (boolRes.Holes.Count != 0)
                                        throw new ArgumentException($"operations[{i}] clip_to_polygon: результат для #{DwgHelpers.FormatHandle(ent.Handle)} содержит отверстия, не представимые одной полилинией.");
                                    double origArea = Math.Abs(PolygonBoolean2D.SignedArea(pts));
                                    if (boolRes.Outers.Count == 1 && Math.Abs(boolRes.TotalArea - origArea) <= Math.Max(1e-3, origArea * 1e-4))
                                        continue;

                                    if (blk.Entities.Remove(lwp)) deletedCount++;
                                    foreach (var ring in boolRes.Outers)
                                    {
                                        if (ring.Count < 3) continue;
                                        var nl = new LwPolyline { IsClosed = true, Elevation = lwp.Elevation };
                                        foreach (var p in ring) nl.Vertices.Add(new LwPolyline.Vertex(p));
                                        CopyEntityTraits(lwp, nl, null);
                                        blk.Entities.Add(nl);
                                        addedCount++;
                                        TrackAdded(nl);
                                    }
                                }
                                else
                                {
                                    var clippedSegs = new List<Tuple<XY, XY>>();
                                    bool anyChanged = false;
                                    for (int si = 0; si < pts.Count - 1; si++)
                                    {
                                        var sub = PolygonBoolean2D.ClipSegmentToPolygons(pts[si], pts[si + 1], clipRings, keepInside);
                                        if (sub.Count != 1 ||
                                            GeometryMath2D.Distance(sub[0].Item1, pts[si]) > 1e-4 ||
                                            GeometryMath2D.Distance(sub[0].Item2, pts[si + 1]) > 1e-4)
                                            anyChanged = true;
                                        clippedSegs.AddRange(sub);
                                    }
                                    if (!anyChanged) continue;

                                    if (blk.Entities.Remove(lwp)) deletedCount++;
                                    // Chain contiguous sub-segments back into clean polylines
                                    var chain = new List<XY>();
                                    void FlushChain()
                                    {
                                        if (chain.Count < 2) { chain.Clear(); return; }
                                        var nl = new LwPolyline { IsClosed = false, Elevation = lwp.Elevation };
                                        foreach (var p in chain) nl.Vertices.Add(new LwPolyline.Vertex(p));
                                        CopyEntityTraits(lwp, nl, null);
                                        blk.Entities.Add(nl);
                                        addedCount++;
                                        TrackAdded(nl);
                                        chain.Clear();
                                    }
                                    foreach (var seg in clippedSegs)
                                    {
                                        if (GeometryMath2D.Distance(seg.Item1, seg.Item2) < 1e-4) continue;
                                        if (chain.Count == 0)
                                        {
                                            chain.Add(seg.Item1);
                                            chain.Add(seg.Item2);
                                        }
                                        else if (GeometryMath2D.Distance(chain[chain.Count - 1], seg.Item1) < 1e-3)
                                        {
                                            chain.Add(seg.Item2);
                                        }
                                        else
                                        {
                                            FlushChain();
                                            chain.Add(seg.Item1);
                                            chain.Add(seg.Item2);
                                        }
                                    }
                                    FlushChain();
                                }
                            }
                            else if (ent is Circle cir)
                            {
                                var clipArcs = ClipCircleOrArcToPolygon(cir, clipPoly, keepInside, i, out bool arcUnchanged);
                                if (arcUnchanged) continue;
                                if (blk.Entities.Remove(cir)) deletedCount++;
                                foreach (var na in clipArcs)
                                {
                                    CopyEntityTraits(cir, na, null);
                                    blk.Entities.Add(na);
                                    addedCount++;
                                    TrackAdded(na);
                                }
                            }
                            else if (ent is Insert || ent is TextEntity || ent is MText)
                            {
                                var piv = ResolveEntityPivot2D(ent);
                                bool isIn = PolygonBoolean2D.PointInRing(piv, clipPoly);
                                if (isIn != keepInside)
                                {
                                    if (blk.Entities.Remove(ent)) deletedCount++;
                                }
                            }
                            else
                            {
                                throw new ArgumentException(
                                    $"operations[{i}] clip_to_polygon: геометрическое отсечение для типа '{ent.GetType().Name}' (#{DwgHelpers.FormatHandle(ent.Handle)}) не поддерживается (укажите clip_mode:'center' для отбора по центру).");
                            }
                        }
                        break;
                    }

                    case GeometryAction.MatchProperties:
                    {
                        string srcHandleStr = (opObj.Value<string>("source_handle") ?? opObj.Value<string>("from_handle") ?? "").Trim();
                        if (!DwgHelpers.TryParseHandle(srcHandleStr, out ulong srcH))
                        {
                            builderWarnings.Add("match_properties: укажите корректный source_handle эталонного объекта.");
                            break;
                        }
                        Entity srcEnt = null;
                        foreach (var lay in DwgHelpers.GetLayouts(doc))
                        {
                            srcEnt = lay.Block?.Entities?.FirstOrDefault(e => e != null && e.Handle == srcH);
                            if (srcEnt != null) break;
                        }
                        if (srcEnt == null)
                        {
                            builderWarnings.Add($"match_properties: эталонный объект #{srcHandleStr} не найден в чертеже.");
                            break;
                        }
                        HashSet<string> propFilter = null;
                        if (opObj["properties"] is JArray propArr && propArr.Count > 0)
                        {
                            propFilter = new HashSet<string>(
                                propArr.Select(p => (p?.ToString() ?? "").Trim().ToLowerInvariant()),
                                StringComparer.OrdinalIgnoreCase);
                        }
                        var targets = SelectTargetEntities(doc, opObj, handles);
                        if (targets.Count == 0)
                            builderWarnings.Add("match_properties: не найдено целевых объектов по фильтру (укажите handles / target_handles / filter_layer / filter_bbox).");
                        foreach (var (_, ent) in targets)
                        {
                            if (ent == srcEnt) continue;
                            var before = EditableTraits(ent);
                            CopyEntityTraits(srcEnt, ent, propFilter);
                            if (before.Equals(EditableTraits(ent))) continue;
                            propsChangedCount++;
                            TrackChanged(ent);
                        }
                        break;
                    }

                    case GeometryAction.ResolveOverlaps:
                    {
                        var ovRep = AnnotationLayoutSolver.ResolveOverlapsDetailed(targetBlk);
                        overlapsResolved += ovRep.MovedCount;
                        string layName = targetBlk == doc.ModelSpace
                            ? "Model"
                            : (layouts.FirstOrDefault(l => l.Block == targetBlk)?.Name ?? "");
                        foreach (var u in ovRep.ToUnresolvedJson())
                        {
                            u["layout"] = layName;
                            unresolvedOverlapsJson.Add(u);
                        }
                        break;
                    }

                    case GeometryAction.AttachXref:
                    {
                        var xrIns = XrefManager.AttachXref(doc, targetBlk, opObj, string.IsNullOrEmpty(outPathContext) ? sourcePathContext : outPathContext, null, boundaryGuard);
                        if (xrIns != null)
                        {
                            addedCount++;
                            if (addedHandles.Count < 100) addedHandles.Add(DwgHelpers.FormatHandle(xrIns.Handle));
                        }
                        break;
                    }

                    case GeometryAction.BindXref:
                    {
                        string xName = (opObj.Value<string>("name") ?? opObj.Value<string>("xref_name") ?? "").Trim();
                        bool insMode = opObj.Value<bool?>("insert_mode") ?? false;
                        int bound = XrefManager.BindXref(doc, xName, insMode, sourcePathContext, reqContext);
                        addedCount += bound;
                        break;
                    }

                    case GeometryAction.DetachXref:
                    {
                        string xName = (opObj.Value<string>("name") ?? opObj.Value<string>("xref_name") ?? "").Trim();
                        deletedCount += XrefManager.DetachXref(doc, xName);
                        break;
                    }

                    case GeometryAction.FixXrefPaths:
                    {
                        propsChangedCount += XrefManager.FixXrefPaths(doc, string.IsNullOrEmpty(outPathContext) ? sourcePathContext : outPathContext, opObj);
                        break;
                    }

                    case GeometryAction.RunScript:
                    {
                        string scCode = opObj.Value<string>("code") ?? opObj.Value<string>("cad_script") ?? opObj.Value<string>("script") ?? "";
                        var sr = CadScriptEngine.Execute(doc, targetBlk, scCode, defaultScale, opObj["params"] as JObject, null, null, builderWarnings);
                        if (!sr.Success)
                            throw new ArgumentException("run_script error: " + sr.Error);
                        addedCount += sr.EntitiesCreated;
                        deletedCount += sr.EntitiesRemoved;
                        propsChangedCount += sr.EntitiesModified;
                        foreach (var l in sr.Logs) scriptLogs.Add(l);
                        foreach (var ce in sr.CreatedEntities)
                        {
                            TrackAdded(ce);
                            // Auto-scale dashed/centerline linetypes on new ModelSpace script entities
                            if (targetBlk == doc.ModelSpace && defaultScale > 1.5 && ce != null &&
                                !(ce is Insert || ce is TextEntity || ce is MText || ce is Hatch))
                            {
                                var lt = ce.LineType;
                                if (lt == null || lt.Name.Equals("ByLayer", StringComparison.OrdinalIgnoreCase))
                                    lt = ce.Layer?.LineType;
                                if (lt != null && !lt.Name.Equals("Continuous", StringComparison.OrdinalIgnoreCase) &&
                                    !lt.Name.Equals("ByLayer", StringComparison.OrdinalIgnoreCase) &&
                                    !lt.Name.Equals("ByBlock", StringComparison.OrdinalIgnoreCase) &&
                                    ce.LineTypeScale <= 1.01)
                                {
                                    ce.LineTypeScale = defaultScale;
                                }
                            }
                        }
                        break;
                    }

                    case GeometryAction.Explode:
                    case GeometryAction.Burst:
                    {
                        var targets = SelectTargetEntities(doc, opObj, handles);
                        if (targets.Count == 0)
                        {
                            builderWarnings.Add((action == GeometryAction.Burst ? "burst" : "explode") +
                                ": не найдено целевых объектов (укажите handles / фильтр).");
                            break;
                        }
                        bool recursive = opObj.Value<bool?>("recursive") ?? false;
                        double tol = opObj["tolerance_mm"] != null
                            ? PrimitiveBuilder.ToDouble(opObj["tolerance_mm"], 1e-6) : 1e-6;
                        var er = DwgEditCommands2D.ExplodeTargets(targets, action == GeometryAction.Burst,
                            recursive, tol, builderWarnings);
                        addedCount += er.AddedCount;
                        deletedCount += er.DeletedCount;
                        transformedCount += er.TransformedCount;
                        MergeRemap(er.HandleRemap);
                        foreach (var ce in er.Created) TrackAdded(ce);
                        break;
                    }

                    case GeometryAction.Join:
                    {
                        var targets = SelectTargetEntities(doc, opObj, handles);
                        if (targets.Count < 2)
                        {
                            builderWarnings.Add("join: требуется минимум два объекта (handles / фильтр).");
                            break;
                        }
                        double tol = opObj["tolerance_mm"] != null
                            ? PrimitiveBuilder.ToDouble(opObj["tolerance_mm"], 0.5) : 0.5;
                        bool? closeOverride = opObj["close"] != null ? opObj.Value<bool?>("close") : (bool?)null;
                        var jr = DwgEditCommands2D.JoinTargets(targets, tol, closeOverride, builderWarnings);
                        addedCount += jr.AddedCount;
                        deletedCount += jr.DeletedCount;
                        transformedCount += jr.TransformedCount;
                        MergeRemap(jr.HandleRemap);
                        foreach (var ce in jr.Created) TrackAdded(ce);
                        break;
                    }

                    case GeometryAction.Fillet:
                    case GeometryAction.Chamfer:
                    {
                        var fr = DwgEditCommands2D.FilletChamfer(doc, opObj, action == GeometryAction.Chamfer,
                            builderWarnings);
                        addedCount += fr.AddedCount;
                        deletedCount += fr.DeletedCount;
                        transformedCount += fr.TransformedCount;
                        MergeRemap(fr.HandleRemap);
                        foreach (var ce in fr.Created) TrackAdded(ce);
                        break;
                    }

                    case GeometryAction.Trim:
                    case GeometryAction.Extend:
                    {
                        var targets = SelectTargetEntities(doc, opObj, handles);
                        if (targets.Count == 0)
                        {
                            builderWarnings.Add((action == GeometryAction.Trim ? "trim" : "extend") +
                                ": не найдено целевых объектов (укажите handles / фильтр).");
                            break;
                        }
                        var tr = DwgEditCommands2D.TrimExtend(doc, targets, opObj,
                            action == GeometryAction.Extend, builderWarnings);
                        addedCount += tr.AddedCount;
                        deletedCount += tr.DeletedCount;
                        transformedCount += tr.TransformedCount;
                        MergeRemap(tr.HandleRemap);
                        foreach (var ce in tr.Created) TrackAdded(ce);
                        break;
                    }

                    case GeometryAction.Align:
                    {
                        var targets = SelectTargetEntities(doc, opObj, handles);
                        if (targets.Count == 0)
                        {
                            builderWarnings.Add("align: не найдено целевых объектов (укажите handles / фильтр).");
                            break;
                        }
                        XY src1 = PrimitiveBuilder.ParseXY(opObj["src1"] ?? opObj["source1"]);
                        XY dst1 = PrimitiveBuilder.ParseXY(opObj["dst1"] ?? opObj["target1"]);
                        XY src2 = PrimitiveBuilder.ParseXY(opObj["src2"] ?? opObj["source2"]);
                        XY dst2 = PrimitiveBuilder.ParseXY(opObj["dst2"] ?? opObj["target2"]);
                        bool scale = opObj.Value<bool?>("scale") ?? false;
                        var ar = DwgEditCommands2D.AlignTargets(targets, src1, dst1, src2, dst2, scale, builderWarnings);
                        addedCount += ar.AddedCount;
                        deletedCount += ar.DeletedCount;
                        transformedCount += ar.TransformedCount;
                        MergeRemap(ar.HandleRemap);
                        foreach (var ce in ar.Created) TrackAdded(ce);
                        break;
                    }

                    case GeometryAction.InsertVertex:
                    case GeometryAction.MoveVertex:
                    case GeometryAction.DeleteVertex:
                    case GeometryAction.SetBulge:
                    {
                        var targets = SelectTargetEntities(doc, opObj, handles);
                        if (targets.Count == 0)
                        {
                            builderWarnings.Add(action + ": не найдена целевая полилиния (укажите handles / фильтр).");
                            break;
                        }
                        int idx = opObj.Value<int?>("vertex_index") ?? opObj.Value<int?>("segment_index") ?? 0;
                        double tol = opObj["tolerance_mm"] != null ? PrimitiveBuilder.ToDouble(opObj["tolerance_mm"], 1e-6) : 1e-6;
                        foreach (var (owner, ent) in targets.ToList())
                        {
                            var pl = ent as LwPolyline;
                            if (pl == null || owner?.Entities == null)
                            {
                                builderWarnings.Add($"{action}: #{DwgHelpers.FormatHandle(ent?.Handle ?? 0)} не является LwPolyline.");
                                continue;
                            }
                            CurveEditing2D.PolylineEditResult pr;
                            if (action == GeometryAction.InsertVertex)
                                pr = PolylineEditing2D.InsertVertex(pl, idx, PrimitiveBuilder.ParseXY(opObj["point"] ?? opObj["pos"]), tol);
                            else if (action == GeometryAction.MoveVertex)
                                pr = PolylineEditing2D.MoveVertex(pl, idx, PrimitiveBuilder.ParseXY(opObj["point"] ?? opObj["new_location"] ?? opObj["pos"]));
                            else if (action == GeometryAction.DeleteVertex)
                                pr = PolylineEditing2D.DeleteVertex(pl, idx);
                            else
                                pr = PolylineEditing2D.SetSegmentBulge(pl, idx, PrimitiveBuilder.ToDouble(opObj["bulge"], 0.0));
                            if (!pr.Success || pr.Polyline == null)
                            {
                                builderWarnings.Add($"{action}: {pr.Error}");
                                continue;
                            }
                            ulong oldH = pl.Handle;
                            if (owner.Entities.Remove(pl))
                            {
                                owner.Entities.Add(pr.Polyline);
                                if (oldH != 0 && pr.Polyline.Handle != 0 && oldH != pr.Polyline.Handle)
                                    handleRemap[oldH] = pr.Polyline.Handle;
                                transformedCount++;
                                TrackAdded(pr.Polyline);
                            }
                        }
                        break;
                    }

                    case GeometryAction.Break:
                    {
                        var targets = SelectTargetEntities(doc, opObj, handles);
                        if (targets.Count == 0)
                        {
                            builderWarnings.Add("break: не найдено целевых объектов.");
                            break;
                        }
                        XY p1 = PrimitiveBuilder.ParseXY(opObj["p1"] ?? opObj["point"]);
                        XY? p2 = opObj["p2"] != null ? (XY?)PrimitiveBuilder.ParseXY(opObj["p2"]) : null;
                        bool removeGap = opObj.Value<bool?>("remove_gap") ?? (p2.HasValue);
                        double tol = opObj["tolerance_mm"] != null ? PrimitiveBuilder.ToDouble(opObj["tolerance_mm"], 1e-6) : 1e-6;
                        foreach (var (owner, ent) in targets.ToList())
                        {
                            if (owner?.Entities == null || ent == null) continue;
                            var br = PolylineEditing2D.Break(ent, p1, p2, removeGap, tol);
                            if (!br.Success || br.Pieces == null || br.Pieces.Count == 0)
                            {
                                builderWarnings.Add("break: " + br.Error);
                                continue;
                            }
                            ulong oldH = ent.Handle;
                            if (owner.Entities.Remove(ent))
                            {
                                deletedCount++;
                                bool mappedFirst = false;
                                foreach (var pieceEnt in br.Pieces)
                                {
                                    owner.Entities.Add(pieceEnt);
                                    addedCount++;
                                    if (!mappedFirst && oldH != 0 && pieceEnt.Handle != 0 && oldH != pieceEnt.Handle)
                                    {
                                        handleRemap[oldH] = pieceEnt.Handle;
                                        mappedFirst = true;
                                    }
                                    TrackAdded(pieceEnt);
                                }
                            }
                        }
                        break;
                    }

                    case GeometryAction.BooleanContours:
                    {
                        ulong hA = 0, hB = 0;
                        if (opObj["handle_a"] != null) DwgHelpers.TryParseHandle(opObj.Value<string>("handle_a"), out hA);
                        if (opObj["handle_b"] != null) DwgHelpers.TryParseHandle(opObj.Value<string>("handle_b"), out hB);
                        if ((hA == 0 || hB == 0) && opObj["handles"] is JArray hArr && hArr.Count >= 2)
                        {
                            DwgHelpers.TryParseHandle(hArr[0]?.ToString(), out hA);
                            DwgHelpers.TryParseHandle(hArr[1]?.ToString(), out hB);
                        }
                        if (hA == 0 || hB == 0)
                            throw new ArgumentException("boolean_contours: укажите handle_a и handle_b (или handles из 2 элементов).");
                        string bop = (opObj.Value<string>("boolean_op") ?? opObj.Value<string>("mode") ?? "union").Trim().ToLowerInvariant();
                        PolyBoolOp polyOp = PolyBoolOp.Union;
                        if (bop == "subtract" || bop == "difference" || bop == "diff") polyOp = PolyBoolOp.Subtract;
                        else if (bop == "intersect" || bop == "intersection") polyOp = PolyBoolOp.Intersect;
                        else if (bop == "xor") polyOp = PolyBoolOp.Xor;
                        var bRes = PolylineEditing2D.BooleanContoursByHandle(targetBlk, hA, hB, polyOp);
                        if (!bRes.Success)
                        {
                            builderWarnings.Add("boolean_contours: " + bRes.Error);
                            break;
                        }
                        bool keepSrc = opObj.Value<bool?>("keep_sources") ?? false;
                        if (!keepSrc)
                        {
                            foreach (var eRm in targetBlk.Entities.Where(e => e != null && (e.Handle == hA || e.Handle == hB)).ToList())
                            {
                                targetBlk.Entities.Remove(eRm);
                                deletedCount++;
                            }
                        }
                        string layerName = opObj.Value<string>("layer");
                        Layer outLayer = !string.IsNullOrEmpty(layerName) ? GostStandards.EnsureLayer(doc, layerName) : null;
                        foreach (var ring in bRes.Outers.Concat(bRes.Holes))
                        {
                            if (outLayer != null) ring.Layer = outLayer;
                            targetBlk.Entities.Add(ring);
                            addedCount++;
                            TrackAdded(ring);
                        }
                        break;
                    }

                    case GeometryAction.EditDataTable:
                    {
                        var targets = SelectTargetEntities(doc, opObj, handles);
                        TableEntity targetTbl = targets.Select(t => t.entity).OfType<TableEntity>().FirstOrDefault();
                        if (targetTbl == null && opObj["table_handle"] != null &&
                            DwgHelpers.TryParseHandle(opObj.Value<string>("table_handle"), out ulong th))
                        {
                            targetTbl = doc.ModelSpace.Entities.OfType<TableEntity>().FirstOrDefault(t => t.Handle == th)
                                ?? layouts.SelectMany(l => l.Block.Entities).OfType<TableEntity>().FirstOrDefault(t => t.Handle == th);
                        }
                        if (targetTbl == null)
                        {
                            builderWarnings.Add("edit_data_table: целевой TableEntity не найден.");
                            break;
                        }
                        var updates = opObj["updates"] as JArray;
                        if (updates == null && opObj["row"] != null && opObj["col"] != null)
                        {
                            updates = new JArray
                            {
                                new JObject
                                {
                                    ["row"] = opObj["row"],
                                    ["col"] = opObj["col"],
                                    ["value"] = opObj["value"] ?? opObj["text"] ?? ""
                                }
                            };
                        }
                        var addRows = opObj["add_rows"] as JArray;
                        List<int> delRows = null;
                        if (opObj["delete_rows"] is JArray drArr)
                        {
                            delRows = drArr.Select(v => v.Value<int>()).ToList();
                        }
                        int tblChanged = Macros.GostTableGenerator.ApplyTableEdits(doc, targetTbl, updates, addRows, delRows);
                        if (tblChanged > 0)
                        {
                            propsChangedCount += tblChanged;
                            TrackChanged(targetTbl);
                        }
                        break;
                    }
                    default:
                        throw new InvalidOperationException($"Не реализовано действие {action}.");
                }
            }

            } // using CoordinateAnchorResolver.PushScope

            if (anchorResolver.UnresolvedErrors.Count > 0)
            {
                foreach (var ue in anchorResolver.UnresolvedErrors)
                    builderWarnings.Add(ue);
                if (reqContext != null && (reqContext.Value<bool?>("strict_anchors") ?? false))
                    throw new ArgumentException("Ошибка координатных привязок: " + string.Join("; ", anchorResolver.UnresolvedErrors));
            }

            if (autoResolveOverlaps)
            {
                var ovRep = AnnotationLayoutSolver.ResolveOverlapsDetailed(doc.ModelSpace);
                overlapsResolved += ovRep.MovedCount;
                foreach (var u in ovRep.ToUnresolvedJson())
                {
                    u["layout"] = "Model";
                    unresolvedOverlapsJson.Add(u);
                }
            }

            int totalEffect = addedCount + deletedCount + transformedCount + copiedCount + propsChangedCount + overlapsResolved;
            if (totalEffect == 0)
            {
                var noOpRes = new JObject
                {
                    ["saved"] = false,
                    ["engine"] = "AiDwgCore Geometry Modifier v2 (ACadSharp)",
                    ["output_path"] = "",
                    ["added_count"] = 0,
                    ["deleted_count"] = 0,
                    ["transformed_count"] = 0,
                    ["copied_count"] = 0,
                    ["properties_changed_count"] = 0,
                    ["overlaps_resolved"] = 0,
                    ["added_handles"] = addedHandles,
                    ["no_effective_changes"] = true,
                    ["warning"] = "ВНИМАНИЕ: modify_geometry выполнил 0 фактических изменений (файл не сохранён и не поставлен в план ревью; проверьте handles/block_name/фильтры, delta:[dx,dy] для move, entities:[...] для add).",
                    ["parser_warnings"] = new JArray(warnings)
                };
                if (builderWarnings.Count > 0)
                    noOpRes["builder_warnings"] = new JArray(builderWarnings);
                if (scriptLogs.Count > 0)
                    noOpRes["script_log"] = scriptLogs;
                if (unresolvedOverlapsJson.Count > 0)
                    noOpRes["unresolved_overlaps"] = unresolvedOverlapsJson;
                return noOpRes;
            }

            if (checkViewportRefit && (addedCount > 0 || transformedCount > 0))
            {
                RefitSingleMainViewportsIfClipped(doc, preEditModelBounds, forceEvenIfPreviouslyCropped: explicitRefit == true);
            }

            DrawingStandardProfile activeProfile = null;
            if (reqContext != null)
            {
                var profTok = reqContext["standard_profile"] ?? reqContext["standards_profile"];
                if (profTok != null)
                    activeProfile = DrawingStandardProfile.ResolveFromToken(profTok, strictString: false);
            }
            var qualityReport = Audit.DrawingQualityScorer.EvaluateDocument(doc, activeProfile);
            var changedHandlesArr = new JArray();
            var changedBBox = Box2D.Empty;
            foreach (ulong ch in changedHandleSet)
            {
                if (changedHandlesArr.Count < 100) changedHandlesArr.Add(DwgHelpers.FormatHandle(ch));
            }
            string changedLayoutName = null;
            bool multipleChangedLayouts = false;
            void RecordChangedLayout(BlockRecord blk)
            {
                if (blk == null) return;
                string layName = blk == doc.ModelSpace
                    ? "Model"
                    : layouts.FirstOrDefault(l => l.Block == blk)?.Name;
                if (string.IsNullOrEmpty(layName)) return;
                if (changedLayoutName == null) changedLayoutName = layName;
                else if (!string.Equals(changedLayoutName, layName, StringComparison.OrdinalIgnoreCase))
                    multipleChangedLayouts = true;
            }
            if (changedHandleSet.Count > 0)
            {
                foreach (var lay in layouts)
                {
                    if (lay?.Block?.Entities == null) continue;
                    foreach (var e in lay.Block.Entities)
                    {
                        if (e != null && changedHandleSet.Contains(e.Handle))
                        {
                            RecordChangedLayout(lay.Block);
                            var eb = GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity);
                            if (eb.IsValid) changedBBox.Include(eb);
                        }
                    }
                }
            }
            var newIntersections = DetectNewEntityIntersections(doc.ModelSpace, addedEntitiesTrack, preEditHandles,
                changedHandleSet, builderWarnings);

            var resObj = new JObject
            {
                ["saved"] = false,
                ["no_effective_changes"] = false,
                ["complete"] = builderWarnings.Count == 0,
                ["engine"] = "AiDwgCore Geometry Modifier v2 (ACadSharp)",
                ["added_count"] = addedCount,
                ["deleted_count"] = deletedCount,
                ["transformed_count"] = transformedCount,
                ["copied_count"] = copiedCount,
                ["properties_changed_count"] = propsChangedCount,
                ["overlaps_resolved"] = overlapsResolved,
                ["added_handles"] = addedHandles,
                ["changed_handles"] = changedHandlesArr,
                ["quality_report"] = qualityReport,
                ["parser_warnings"] = new JArray(warnings)
            };
            if (unresolvedOverlapsJson.Count > 0)
                resObj["unresolved_overlaps"] = unresolvedOverlapsJson;
            if (!multipleChangedLayouts && !string.IsNullOrEmpty(changedLayoutName))
                resObj["changed_layout"] = changedLayoutName;
            if (anchorResolver.XAxisCount > 0 || anchorResolver.YAxisCount > 0 || anchorResolver.DatumPointCount > 0)
                resObj["anchor_summary"] = anchorResolver.BuildSummaryJson();
            if (handleRemap.Count > 0)
            {
                var remapJson = new JObject();
                foreach (var kv in handleRemap)
                {
                    remapJson[DwgHelpers.FormatHandle(kv.Key)] = DwgHelpers.FormatHandle(ResolveRemapped(kv.Key));
                }
                resObj["handle_remap"] = remapJson;
            }
            if (changedBBox.IsValid)
            {
                resObj["changed_bbox"] = new JArray(
                    Math.Round(changedBBox.MinX, 3), Math.Round(changedBBox.MinY, 3),
                    Math.Round(changedBBox.MaxX, 3), Math.Round(changedBBox.MaxY, 3));
            }
            if (newIntersections.Count > 0)
            {
                resObj["new_intersections_count"] = newIntersections.Count;
                resObj["new_intersections"] = newIntersections;
            }
            if (builderWarnings.Count > 0)
                resObj["builder_warnings"] = new JArray(builderWarnings);
            if (scriptLogs.Count > 0)
                resObj["script_log"] = scriptLogs;
            return resObj;
        }

        private static JObject NormalizeOperationKeys(JObject raw, int index)
        {
            if (raw == null) return new JObject();
            bool needsClean = false;
            foreach (var prop in raw.Properties())
            {
                string cleaned = CleanKeyName(prop.Name);
                if (!string.Equals(cleaned, prop.Name, StringComparison.Ordinal))
                {
                    needsClean = true;
                    break;
                }
            }
            if (!needsClean) return raw;

            var normalized = new JObject();
            foreach (var prop in raw.Properties())
            {
                string key = CleanKeyName(prop.Name);
                if (string.IsNullOrEmpty(key)) continue;
                if (normalized[key] != null && !JToken.DeepEquals(normalized[key], prop.Value))
                    throw new ArgumentException($"operations[{index}]: неоднозначное поле {key} после нормализации.");
                if (normalized[key] == null) normalized[key] = prop.Value.DeepClone();
            }
            return normalized;
        }

        private static string CleanKeyName(string name)
        {
            if (string.IsNullOrEmpty(name)) return "";
            return name.Trim().TrimEnd('[', ']', ':', '=', ' ', '\t');
        }

        private static double NormAngle2Pi(double rad)
        {
            const double twoPi = 2.0 * Math.PI;
            double a = rad % twoPi;
            if (a < 0) a += twoPi;
            return a;
        }

        private static XY ResolveClipCenter2D(Entity ent)
        {
            if (ent is Circle cir)
            {
                if (Math.Abs(cir.Normal.X) > 1e-9 || Math.Abs(cir.Normal.Y) > 1e-9 || cir.Normal.Z < 0)
                {
                    ProceduralGeometry.GetArbitraryAxisBasis(cir.Normal, out var ax, out var ay, out var az);
                    double wx = ax.X * cir.Center.X + ay.X * cir.Center.Y + az.X * cir.Center.Z;
                    double wy = ax.Y * cir.Center.X + ay.Y * cir.Center.Y + az.Y * cir.Center.Z;
                    return new XY(wx, wy);
                }
                return new XY(cir.Center.X, cir.Center.Y);
            }
            if (ent is Ellipse el)
                return new XY(el.Center.X, el.Center.Y);
            return ResolveEntityPivot2D(ent);
        }

        private static List<Arc> ClipCircleOrArcToPolygon(
            Circle entity,
            IList<XY> clipPoly,
            bool keepInside,
            int opIndex,
            out bool unchanged)
        {
            unchanged = false;
            var result = new List<Arc>();
            if (Math.Abs(entity.Normal.X) > 1e-9 || Math.Abs(entity.Normal.Y) > 1e-9 || Math.Abs(entity.Normal.Z) < 1e-9)
            {
                throw new ArgumentException(
                    $"operations[{opIndex}] clip_to_polygon: наклонная плоскость объекта #{DwgHelpers.FormatHandle(entity.Handle)} не поддерживается (укажите clip_mode:'center' для отбора по центру).");
            }
            if (!DwgHelpers.TryValidateEntityGeometry(entity, out string reason))
            {
                throw new ArgumentException(
                    $"operations[{opIndex}] clip_to_polygon: некорректная геометрия объекта #{DwgHelpers.FormatHandle(entity.Handle)}: {reason}");
            }

            bool negZ = entity.Normal.Z < 0;
            XYZ cWcs = negZ
                ? new XYZ(-entity.Center.X, entity.Center.Y, -entity.Center.Z)
                : entity.Center;
            XY center = new XY(cWcs.X, cWcs.Y);
            double r = entity.Radius;

            bool isFull = !(entity is Arc);
            double start = 0.0;
            double sweep = 2.0 * Math.PI;
            if (entity is Arc srcArc)
            {
                sweep = GeometryMath2D.ArcSweep(srcArc);
                if (sweep >= 2.0 * Math.PI - 1e-9)
                {
                    isFull = true;
                    start = 0.0;
                    sweep = 2.0 * Math.PI;
                }
                else
                {
                    start = negZ ? NormAngle2Pi(Math.PI - srcArc.EndAngle) : NormAngle2Pi(srcArc.StartAngle);
                }
            }

            var curve = new CurvePiece2D(center, r, start, sweep);
            double epsT = Math.Min(1e-4, Math.Max(1e-10, 1e-6 / Math.Max(r, 1.0))) / sweep;
            var cuts = new List<double> { 0.0, 1.0 };

            void AddCutAngle(double angle)
            {
                double delta = NormAngle2Pi(angle - start);
                double t = delta / sweep;
                if (t > epsT && t < 1.0 - epsT)
                    cuts.Add(t);
            }

            int n = clipPoly.Count;
            for (int i = 0, j = n - 1; i < n; j = i++)
            {
                var edge = new CurvePiece2D(clipPoly[j], clipPoly[i]);
                var contacts = CurveIntersections2D.Find(curve, edge);
                for (int k = 0; k < contacts.Count; k++)
                {
                    XY pt = contacts.PointAt(k);
                    AddCutAngle(Math.Atan2(pt.Y - center.Y, pt.X - center.X));
                }
            }

            cuts.Sort();
            var dedup = new List<double>(cuts.Count) { cuts[0] };
            for (int k = 1; k < cuts.Count; k++)
            {
                if (cuts[k] - dedup[dedup.Count - 1] > epsT)
                    dedup.Add(cuts[k]);
            }
            if (dedup[dedup.Count - 1] < 1.0)
                dedup[dedup.Count - 1] = 1.0;

            var spans = new List<(double t0, double t1)>();
            for (int k = 0; k < dedup.Count - 1; k++)
            {
                double t0 = dedup[k], t1 = dedup[k + 1];
                if (t1 - t0 <= epsT) continue;
                double tMid = 0.5 * (t0 + t1);
                XY midPt = curve.AtAngle(start + tMid * sweep);
                bool isIn = PolygonBoolean2D.PointInRing(midPt, clipPoly);
                if (isIn != keepInside) continue;
                if (spans.Count > 0 && Math.Abs(spans[spans.Count - 1].t1 - t0) <= epsT)
                    spans[spans.Count - 1] = (spans[spans.Count - 1].t0, t1);
                else
                    spans.Add((t0, t1));
            }

            // Merge full-circle wrap-around across t=1 -> t=0 so a single chord cut yields one clean Arc.
            if (isFull && spans.Count > 1 && spans[0].t0 <= epsT && spans[spans.Count - 1].t1 >= 1.0 - epsT)
            {
                spans[0] = (spans[spans.Count - 1].t0 - 1.0, spans[0].t1);
                spans.RemoveAt(spans.Count - 1);
            }

            if (spans.Count == 1 && (spans[0].t1 - spans[0].t0) >= 1.0 - epsT)
            {
                unchanged = true;
                return result;
            }

            foreach (var (t0, t1) in spans)
            {
                double spanSweep = (t1 - t0) * sweep;
                if (r * spanSweep < 1e-4) continue;
                double wcsStart = NormAngle2Pi(start + t0 * sweep);
                double wcsEnd = NormAngle2Pi(start + t1 * sweep);
                if (negZ)
                {
                    result.Add(new Arc
                    {
                        Center = entity.Center,
                        Radius = r,
                        Normal = new XYZ(0, 0, -1),
                        StartAngle = NormAngle2Pi(Math.PI - wcsEnd),
                        EndAngle = NormAngle2Pi(Math.PI - wcsStart)
                    });
                }
                else
                {
                    result.Add(new Arc
                    {
                        Center = cWcs,
                        Radius = r,
                        Normal = XYZ.AxisZ,
                        StartAngle = wcsStart,
                        EndAngle = wcsEnd
                    });
                }
            }
            return result;
        }

        private static XY ResolveEntityPivot2D(Entity ent)
        {
            if (ent == null) return XY.Zero;
            var b = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
            if (b.IsValid) return b.Center;
            if (ent is Insert ins) return new XY(ins.InsertPoint.X, ins.InsertPoint.Y);
            if (ent is Circle c) return new XY(c.Center.X, c.Center.Y);
            if (ent is TextEntity te) return new XY(te.InsertPoint.X, te.InsertPoint.Y);
            if (ent is MText mt) return new XY(mt.InsertPoint.X, mt.InsertPoint.Y);
            return XY.Zero;
        }

        private static List<(BlockRecord block, Entity entity)> SelectTargetEntities(
            CadDocument doc, JObject filterSpec, HashSet<ulong> handleSet, bool modelOnly = false)
        {
            var matches = new List<(BlockRecord, Entity)>();
            string layoutFilter = (filterSpec.Value<string>("layout") ?? "").Trim();
            string layerFilter = (filterSpec.Value<string>("filter_layer") ?? "").Trim();
            string typeFilter = (filterSpec.Value<string>("filter_type") ?? "").Trim().ToUpperInvariant();
            string textFilter = (filterSpec.Value<string>("filter_text") ?? "").Trim();
            string blockFilter = (filterSpec.Value<string>("filter_block")
                                  ?? filterSpec.Value<string>("block_name")
                                  ?? filterSpec.Value<string>("block") ?? "").Trim();

            Box2D bboxFilter = Box2D.Empty;
            bool hasBbox = false;
            if (filterSpec["filter_bbox"] is JArray bb && bb.Count >= 4)
            {
                double x1 = PrimitiveBuilder.ToDouble(bb[0]), y1 = PrimitiveBuilder.ToDouble(bb[1]);
                double x2 = PrimitiveBuilder.ToDouble(bb[2]), y2 = PrimitiveBuilder.ToDouble(bb[3]);
                bboxFilter = new Box2D(Math.Min(x1, x2), Math.Min(y1, y2), Math.Max(x1, x2), Math.Max(y1, y2));
                hasBbox = true;
            }

            // Safety guard: never allow an unfiltered mass selection on delete/transform unless select_all=true
            bool hasAnyCriterion = handleSet.Count > 0 || !string.IsNullOrEmpty(layerFilter) ||
                                   !string.IsNullOrEmpty(typeFilter) || !string.IsNullOrEmpty(textFilter) ||
                                   !string.IsNullOrEmpty(blockFilter) ||
                                   hasBbox || (filterSpec.Value<bool?>("select_all") ?? false);
            if (!hasAnyCriterion)
                return matches;

            bool withLocked = filterSpec.Value<bool?>("include_locked") ?? false;
            bool withFrozen = handleSet.Count > 0 || (filterSpec.Value<bool?>("include_frozen") ?? false);
            var locked = new SortedDictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var frozen = new SortedDictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            var onSheets = new SortedDictionary<string, int>(StringComparer.OrdinalIgnoreCase);
            void Count(SortedDictionary<string, int> counts, string key) =>
                counts[key] = counts.TryGetValue(key, out int n) ? n + 1 : 1;

            foreach (var lay in DwgHelpers.GetLayouts(doc))
            {
                if (!string.IsNullOrEmpty(layoutFilter) && layoutFilter != "*" &&
                    !lay.Name.Equals(layoutFilter, StringComparison.OrdinalIgnoreCase))
                    continue;

                // Snapshot ToList() so caller can safely add/remove from lay.Block.Entities!
                foreach (var ent in lay.Block.Entities.ToList())
                {
                    if (ent == null || (ent is Viewport vp && vp.RepresentsPaper))
                        continue;

                    if (handleSet.Count > 0 && !handleSet.Contains(ent.Handle))
                        continue;

                    if (!string.IsNullOrEmpty(blockFilter))
                    {
                        if (!(ent is Insert insEnt) || insEnt.Block == null ||
                            !insEnt.Block.Name.Equals(blockFilter, StringComparison.OrdinalIgnoreCase))
                            continue;
                    }

                    if (!string.IsNullOrEmpty(layerFilter))
                    {
                        string ln = ent.Layer?.Name ?? "0";
                        if (!ln.Equals(layerFilter, StringComparison.OrdinalIgnoreCase))
                            continue;
                    }

                    if (!string.IsNullOrEmpty(typeFilter))
                    {
                        string en = (ent.ObjectName ?? ent.GetType().Name).ToUpperInvariant();
                        if (!MatchesType(en, ent, typeFilter))
                            continue;
                    }

                    if (!string.IsNullOrEmpty(textFilter))
                    {
                        string txt = ExtractEntityText(ent);
                        if (string.IsNullOrEmpty(txt) || txt.IndexOf(textFilter, StringComparison.OrdinalIgnoreCase) < 0)
                            continue;
                    }

                    if (hasBbox)
                    {
                        var eb = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                        if (!eb.IsValid || !bboxFilter.Intersects(eb))
                            continue;
                    }

                    string layerName = ent.Layer?.Name ?? "0";
                    if (modelOnly && lay.IsPaperSpace && string.IsNullOrEmpty(layoutFilter) && handleSet.Count == 0)
                    {
                        Count(onSheets, lay.Name);
                        continue;
                    }
                    if (!withLocked && IsLayerLocked(ent)) { Count(locked, layerName); continue; }
                    if (!withFrozen && ent.Layer != null && ent.Layer.Flags.HasFlag(LayerFlags.Frozen)) { Count(frozen, layerName); continue; }
                    matches.Add((lay.Block, ent));
                }
            }

            string List(SortedDictionary<string, int> counts) => string.Join(", ", counts.Select(c => $"«{c.Key}» ({c.Value})"));
            if (locked.Count > 0)
                BuildNotes.Warn($"Объекты на заблокированных слоях не изменены: {List(locked)}. Разблокируйте слой или задайте include_locked=true.");
            if (frozen.Count > 0)
                BuildNotes.Warn($"Объекты на замороженных слоях не изменены: {List(frozen)}. Чтобы изменить их, задайте include_frozen=true.");
            if (onSheets.Count > 0)
                BuildNotes.Warn($"Изменена только модель, на листах под фильтр подходят: {List(onSheets)}. Чтобы изменить их, задайте layout с именем листа или \"*\".");
            return matches;
        }

        private static bool IsLayerLocked(Entity ent) => ent.Layer != null && ent.Layer.Flags.HasFlag(LayerFlags.Locked);

        /// <summary>
        /// The filter is a whole type name or a list: LINE does not match LWPOLYLINE. POLYLINE means polylines of every
        /// kind, TEXT means both kinds of text.
        /// </summary>
        private static bool MatchesType(string objectName, Entity ent, string filter)
        {
            string className = ent.GetType().Name.ToUpperInvariant();
            foreach (string raw in filter.Split(new[] { ',', ';', '|', ' ' }, StringSplitOptions.RemoveEmptyEntries))
            {
                string name = raw.StartsWith("ACDB", StringComparison.Ordinal) ? raw.Substring(4) : raw;
                if (name.EndsWith("*", StringComparison.Ordinal))
                {
                    string start = name.TrimEnd('*');
                    if (objectName.StartsWith(start, StringComparison.Ordinal) || className.StartsWith(start, StringComparison.Ordinal)) return true;
                    continue;
                }
                if (name == objectName || name == className) return true;
                switch (name)
                {
                    case "POLYLINE": case "PLINE": if (ent is LwPolyline || ent is Polyline2D || ent is Polyline3D) return true; break;
                    case "TEXT": if (ent is TextEntity || ent is MText) return true; break;
                    case "BLOCK": case "BLOCKREFERENCE": if (ent is Insert) return true; break;
                    case "DIM": case "DIMENSION": if (ent is Dimension) return true; break;
                    case "TABLE": if (ent is TableEntity) return true; break;
                    case "LEADER": case "MLEADER": case "MULTILEADER": if (ent is Leader || ent is MultiLeader) return true; break;
                }
            }
            return false;
        }

        private static string ExtractEntityText(Entity ent)
        {
            if (ent is TextEntity te) return te.Value ?? "";
            if (ent is MText mt) return DwgHelpers.GetMTextPlain(mt);
            if (ent is MultiLeader ml) return ml.ContextData?.TextLabel ?? "";
            if (ent is Dimension dm) return dm.Text ?? "";
            if (ent is Insert ins && ins.Attributes != null)
                return string.Join(" ", ins.Attributes.Where(a => a != null).Select(a => a.Value ?? ""));
            return "";
        }

        private static bool CanMirrorEntity2D(Entity ent) => ProceduralGeometry.CanMirrorEntity2D(ent);

        private static void MirrorEntity2D(Entity ent, XY axisA, XY axisB) => ProceduralGeometry.MirrorEntity2D(ent, axisA, axisB);

        private static Box2D ComputeModelSpaceBoundsFast(CadDocument doc)
        {
            var mb = Box2D.Empty;
            if (doc?.ModelSpace?.Entities == null) return mb;
            foreach (var e in doc.ModelSpace.Entities)
            {
                if (e == null || e.IsInvisible) continue;
                var eb = GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity);
                if (eb.IsValid) mb.Include(eb);
            }
            return mb;
        }

        /// <summary>
        /// When iterative live-scene editing expands ModelSpace geometry (e.g. adding roof, axes, dims),
        /// automatically refits any single-main-viewport Paper Space sheet whose ViewCenter/ViewHeight
        /// previously contained the whole model and would now clip newly added geometry.
        /// Intentional cropped-fragment sheets (where the original model was already wider than the viewport)
        /// and multi-viewport detail sheets are preserved untouched unless `refit_viewports=true` is explicit.
        /// </summary>
        private static void RefitSingleMainViewportsIfClipped(
            CadDocument doc,
            Box2D preEditModelBounds,
            bool forceEvenIfPreviouslyCropped)
        {
            if (doc?.ModelSpace?.Entities == null || doc.Layouts == null) return;
            var mb = ComputeModelSpaceBoundsFast(doc);
            if (!mb.IsValid || mb.Width < 1e-3 || mb.Height < 1e-3) return;

            foreach (var lay in doc.Layouts)
            {
                if (lay == null || !lay.IsPaperSpace || lay.AssociatedBlock?.Entities == null) continue;
                var modelVps = lay.AssociatedBlock.Entities
                    .OfType<Viewport>()
                    .Where(v => !v.RepresentsPaper && v.Width > 1e-3 && v.Height > 1e-3)
                    .ToList();
                if (modelVps.Count != 1) continue; // Only auto-refit single-main-viewport sheets!

                var vp = modelVps[0];
                double vpAspect = vp.Width / vp.Height;
                double curH = vp.ViewHeight > 1e-3 ? vp.ViewHeight : mb.Height * 1.15;
                double curW = curH * vpAspect;
                double curMinX = vp.ViewCenter.X - curW * 0.5;
                double curMaxX = vp.ViewCenter.X + curW * 0.5;
                double curMinY = vp.ViewCenter.Y - curH * 0.5;
                double curMaxY = vp.ViewCenter.Y + curH * 0.5;

                // Protect intentional cropped detail/plan viewports on production drawings:
                // if the pre-edit model already extended outside this viewport, do NOT overwrite ViewCenter/ViewHeight!
                if (!forceEvenIfPreviouslyCropped && preEditModelBounds.IsValid)
                {
                    double tolX = curW * 0.03;
                    double tolY = curH * 0.03;
                    bool alreadyCropped =
                        preEditModelBounds.MinX < curMinX - tolX || preEditModelBounds.MaxX > curMaxX + tolX ||
                        preEditModelBounds.MinY < curMinY - tolY || preEditModelBounds.MaxY > curMaxY + tolY;
                    if (alreadyCropped)
                        continue;
                }

                // Only refit if new ModelSpace bounds stick outside the existing viewport window!
                bool clipped = mb.MinX < curMinX || mb.MaxX > curMaxX || mb.MinY < curMinY || mb.MaxY > curMaxY;
                if (!clipped) continue;

                double neededH = Math.Max(mb.Height, mb.Width / vpAspect) * 1.14;
                vp.ViewCenter = new XY(mb.Center.X, mb.Center.Y);
                vp.ViewHeight = neededH;
                vp.ViewTarget = XYZ.Zero;
            }
        }

        /// <summary>
        /// Infers the dominant GOST drawing scale denominator from existing Paper Space viewports
        /// (or existing dimension styles when ModelSpace-only), so modify_geometry without explicit `scale`
        /// adds dimensions & annotations at the exact scale of the host drawing.
        /// </summary>
        private static double DetectExistingDrawingScale(CadDocument doc, double fallback = 100.0)
        {
            if (doc == null) return fallback;

            static double SnapGostScale(double raw)
            {
                if (raw <= 0.05 || double.IsNaN(raw) || double.IsInfinity(raw)) return 100.0;
                double[] std = { 1, 2, 2.5, 4, 5, 10, 15, 20, 25, 40, 50, 75, 100, 150, 200, 250, 400, 500, 1000, 2000 };
                foreach (double s in std)
                {
                    if (Math.Abs(raw - s) / s <= 0.12)
                        return s;
                }
                return Math.Max(0.5, Math.Min(5000.0, raw));
            }

            if (doc.Layouts != null)
            {
                double bestArea = -1.0;
                double bestScale = -1.0;
                foreach (var lay in doc.Layouts)
                {
                    if (lay == null || !lay.IsPaperSpace || lay.AssociatedBlock?.Entities == null) continue;
                    foreach (var vp in lay.AssociatedBlock.Entities.OfType<Viewport>())
                    {
                        if (vp.RepresentsPaper || vp.Height <= 1e-3 || vp.Width <= 1e-3 || vp.ViewHeight <= 1e-3) continue;
                        double area = vp.Width * vp.Height;
                        double sc = vp.ViewHeight / vp.Height;
                        if (sc >= 0.2 && sc <= 10000.0 && area > bestArea)
                        {
                            bestArea = area;
                            bestScale = sc;
                        }
                    }
                }
                if (bestScale > 0)
                    return SnapGostScale(bestScale);
            }

            if (doc.ModelSpace?.Entities != null)
            {
                foreach (var dim in doc.ModelSpace.Entities.OfType<Dimension>())
                {
                    if (dim.Style != null && dim.Style.ScaleFactor >= 0.2 && dim.Style.ScaleFactor <= 10000.0)
                        return SnapGostScale(dim.Style.ScaleFactor);
                }
            }

            return fallback;
        }

        private static bool HasExplicitEntityFilter(JObject spec)
        {
            if (spec == null) return false;
            return spec["handle"] != null || spec["handles"] != null || spec["target_handles"] != null ||
                   !string.IsNullOrWhiteSpace(spec.Value<string>("filter_layer")) ||
                   !string.IsNullOrWhiteSpace(spec.Value<string>("filter_type")) ||
                   !string.IsNullOrWhiteSpace(spec.Value<string>("filter_text")) ||
                   !string.IsNullOrWhiteSpace(spec.Value<string>("filter_block")) ||
                   !string.IsNullOrWhiteSpace(spec.Value<string>("block_name")) ||
                   !string.IsNullOrWhiteSpace(spec.Value<string>("block")) ||
                   spec["filter_bbox"] is JArray ||
                   (spec.Value<bool?>("select_all") ?? false);
        }

        private static bool HasCurvedSegments(Entity entity)
        {
            if (entity is LwPolyline lw)
                return lw.Vertices.Take(lw.Vertices.Count - (lw.IsClosed ? 0 : 1)).Any(v => v.Bulge != 0);
            if (entity is Polyline2D pl)
                return pl.Vertices.Take(pl.Vertices.Count - (pl.IsClosed ? 0 : 1)).Any(v => v.Bulge != 0);
            return false;
        }

        private static List<XY> ParsePolygonXY(JToken tok)
        {
            if (!(tok is JArray arr) || arr.Count < 2) return null;
            var pts = new List<XY>(arr.Count);
            foreach (var item in arr)
            {
                var p = PrimitiveBuilder.ParseXY(item);
                if (pts.Count == 0 || GeometryMath2D.Distance(pts[pts.Count - 1], p) > 1e-6)
                    pts.Add(p);
            }
            if (pts.Count >= 3 && GeometryMath2D.Distance(pts[0], pts[pts.Count - 1]) < 1e-6)
                pts.RemoveAt(pts.Count - 1);
            return pts;
        }

        // Snapshot the scalar values that set_properties and match_properties can actually change.
        private static (string layer, Color color, string lineType, double scale, int weight,
            string text, double height, string style) EditableTraits(Entity ent)
        {
            string text = null, style = null;
            double height = 0;
            if (ent is TextEntity te)
            {
                text = te.Value;
                height = te.Height;
                style = te.Style?.Name;
            }
            else if (ent is MText mt)
            {
                text = mt.Value;
                height = mt.Height;
                style = mt.Style?.Name;
            }
            else if (ent is MultiLeader ml) text = ml.ContextData?.TextLabel;
            else if (ent is Dimension dim) text = dim.Text;
            return (ent.Layer?.Name, ent.Color, ent.LineType?.Name, ent.LineTypeScale, (int)ent.LineWeight,
                text, height, style);
        }

        private static void CopyEntityTraits(Entity src, Entity dst, HashSet<string> propFilter)
        {
            if (src == null || dst == null) return;
            bool Want(string key) => propFilter == null || propFilter.Count == 0 || propFilter.Contains(key);
            if (Want("layer") && src.Layer != null) dst.Layer = src.Layer;
            if (Want("color")) dst.Color = src.Color;
            if (Want("linetype") && src.LineType != null) dst.LineType = src.LineType;
            if (Want("linetype_scale")) dst.LineTypeScale = src.LineTypeScale;
            if (Want("lineweight")) dst.LineWeight = src.LineWeight;
            if (Want("height") || propFilter == null)
            {
                if (src is TextEntity st && dst is TextEntity dt)
                {
                    dt.Height = st.Height;
                    if (st.Style != null) dt.Style = st.Style;
                }
                else if (src is MText sm && dst is MText dm)
                {
                    dm.Height = sm.Height;
                    if (sm.Style != null) dm.Style = sm.Style;
                }
            }
        }

        /// <summary>
        /// Clean 2D polyline / polygon offset with miter-join intersection and miter-limit bevel protection.
        /// For closed contours, distance &gt; 0 ALWAYS expands outward and distance &lt; 0 shrinks inward
        /// regardless of CCW/CW vertex winding.
        /// </summary>
        internal static List<XY> OffsetPolyline2D(IList<XY> rawPts, bool closed, double distance, XY? sidePoint = null)
        {
            if (rawPts == null || rawPts.Count < 2 || Math.Abs(distance) < 1e-9) return null;
            var pts = new List<XY>();
            foreach (var p in rawPts)
            {
                if (pts.Count == 0 || GeometryMath2D.Distance(pts[pts.Count - 1], p) > 1e-6)
                    pts.Add(p);
            }
            if (closed && pts.Count >= 3 && GeometryMath2D.Distance(pts[0], pts[pts.Count - 1]) < 1e-6)
                pts.RemoveAt(pts.Count - 1);
            if (pts.Count < (closed ? 3 : 2)) return null;

            double signedDist = distance;
            if (closed)
            {
                // For CCW polygon, outward normal of edge (a->b) is right-hand normal (dy, -dx)/len.
                // For CW polygon, outward normal is left-hand normal (-dy, dx)/len.
                double area = PolygonBoolean2D.SignedArea(pts);
                if (Math.Abs(area) < 1e-7) return null;
                signedDist = area > 0 ? -distance : distance; // left-normal sign: positive distance => outward!
                if (sidePoint.HasValue)
                {
                    bool spIn = PolygonBoolean2D.PointInRing(sidePoint.Value, pts);
                    double mag = Math.Abs(distance);
                    double outward = spIn ? -mag : mag;
                    signedDist = area > 0 ? -outward : outward;
                }
            }
            else if (sidePoint.HasValue)
            {
                // Pick sign matching side_point relative to first non-degenerate segment
                double dx0 = pts[1].X - pts[0].X, dy0 = pts[1].Y - pts[0].Y;
                double cross = dx0 * (sidePoint.Value.Y - pts[0].Y) - dy0 * (sidePoint.Value.X - pts[0].X);
                if (Math.Abs(cross) > 1e-9)
                    signedDist = cross >= 0 ? Math.Abs(distance) : -Math.Abs(distance);
            }

            int n = pts.Count;
            int edgeCount = closed ? n : (n - 1);
            var offA = new XY[edgeCount];
            var offB = new XY[edgeCount];
            for (int i = 0; i < edgeCount; i++)
            {
                XY a = pts[i], b = pts[(i + 1) % n];
                double dx = b.X - a.X, dy = b.Y - a.Y;
                double len = Math.Sqrt(dx * dx + dy * dy);
                if (len < 1e-9) return null;
                double nx = -dy / len, ny = dx / len; // Left-hand unit normal
                offA[i] = new XY(a.X + nx * signedDist, a.Y + ny * signedDist);
                offB[i] = new XY(b.X + nx * signedDist, b.Y + ny * signedDist);
            }

            double miterLimit = Math.Abs(signedDist) * 4.0;
            var result = new List<XY>(n + 4);

            if (!closed)
            {
                result.Add(offA[0]);
                for (int i = 1; i < n - 1; i++)
                {
                    if (PolygonBoolean2D.LineLineIntersection(offA[i - 1], offB[i - 1], offA[i], offB[i], out XY hit) &&
                        GeometryMath2D.Distance(hit, pts[i]) <= miterLimit)
                    {
                        result.Add(hit);
                    }
                    else
                    {
                        result.Add(offB[i - 1]);
                        result.Add(offA[i]);
                    }
                }
                result.Add(offB[edgeCount - 1]);
                return result;
            }

            // An inward offset can pass through a collapsed state and recover the same winding
            // (e.g. a square past its inradius). Every surviving edge must still run forwards.
            double origAreaSign = Math.Sign(PolygonBoolean2D.SignedArea(pts));
            bool inward = signedDist * origAreaSign > 0;
            bool Advances(int edge, XY from, XY to)
            {
                XY a = pts[edge], b = pts[(edge + 1) % n];
                return (to.X - from.X) * (b.X - a.X) + (to.Y - from.Y) * (b.Y - a.Y) > 0;
            }
            for (int i = 0; i < n; i++)
            {
                int prev = (i + n - 1) % n;
                int join = result.Count;
                if (PolygonBoolean2D.LineLineIntersection(offA[prev], offB[prev], offA[i], offB[i], out XY hit) &&
                    GeometryMath2D.Distance(hit, pts[i]) <= miterLimit)
                {
                    result.Add(hit);
                }
                else
                {
                    result.Add(offB[prev]);
                    result.Add(offA[i]);
                }
                if (inward && i > 0 && !Advances(prev, result[join - 1], result[join])) return null;
            }
            if (inward && !Advances(n - 1, result[result.Count - 1], result[0])) return null;

            // Reject inverted / collapsed inner offsets
            double newArea = PolygonBoolean2D.SignedArea(result);
            if (Math.Abs(newArea) < 1e-5 || Math.Sign(newArea) != origAreaSign)
                return null;
            return result;
        }

        /// <summary>
        /// Fast post-edit self-check: detects strict interior crossings between newly created planar curves
        /// and pre-existing drawing entities (ignoring legitimate endpoint snaps/T-corners) as well as overlaps
        /// over existing text labels. Gives the AI agent immediate spatial feedback to self-correct.
        /// </summary>
        private static JArray DetectNewEntityIntersections(
            BlockRecord modelSpace,
            List<Entity> addedEntities,
            HashSet<ulong> preEditHandles,
            HashSet<ulong> changedHandles,
            List<string> warnings)
        {
            var outArr = new JArray();
            if (modelSpace?.Entities == null || addedEntities == null || addedEntities.Count == 0)
                return outArr;

            var newSegs = new List<(string handle, VisibleCurve2D piece, Box2D box)>();
            void WarnUnsupported()
            {
                const string message = "new_intersections: неполная проверка, не удалось вычислить пересечения эллиптической дуги.";
                if (!warnings.Contains(message)) warnings.Add(message);
            }
            var newUnion = Box2D.Empty;
            const int maxPieces = 300;
            bool partial = false;
            foreach (var ent in addedEntities)
            {
                if (ent == null || ent.Handle == 0 || ent.IsInvisible || ent.Owner != modelSpace) continue;
                if ((ent is LwPolyline || ent is Polyline2D) && new PolylinePath2D(ent).Segments > maxPieces)
                {
                    partial = true;
                    continue;
                }
                var pieces = VisibleCurve2D.Extract(ent, Xform2D.Identity);
                if (pieces == null)
                {
                    if (ent is Ellipse) WarnUnsupported();
                    continue;
                }
                string handle = DwgHelpers.FormatHandle(ent.Handle);
                foreach (var piece in pieces)
                {
                    if (newSegs.Count == maxPieces) { partial = true; break; }
                    var box = piece.Bounds;
                    if (!box.IsValid || piece.ParameterScale <= 1e-4) continue;
                    newSegs.Add((handle, piece, box));
                    newUnion.Include(box);
                }
            }
            if (partial) warnings.Add("new_intersections: неполная проверка, лимит 300 новых сегментов.");
            if (newSegs.Count == 0 || !newUnion.IsValid) return outArr;

            // Relative endpoint exclusion is local to each piece, regardless of the batch extent.
            const double endpointTol = 1e-3;
            var queryZone = newUnion.Inflate(endpointTol * 2.0);
            var seenPairs = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            bool skippedLong = false;

            foreach (var ex in modelSpace.Entities)
            {
                if (outArr.Count >= 20) break;
                if (ex == null || ex.IsInvisible || ex.Handle == 0) continue;
                if (!preEditHandles.Contains(ex.Handle) || changedHandles.Contains(ex.Handle)) continue;
                if (ex is Hatch || ex is Viewport) continue;

                var exBox = GeometryMath2D.ComputeEntityBounds(ex, Xform2D.Identity);
                if (!exBox.IsValid || !exBox.Intersects(queryZone)) continue;

                string exHandle = DwgHelpers.FormatHandle(ex.Handle);
                string exType = SpatialIndexer.NormalizeEntityType(ex);
                string exLayer = ex.Layer?.Name ?? "0";

                if (ex is TextEntity || ex is MText)
                {
                    foreach (var ns in newSegs)
                    {
                        if (outArr.Count >= 20) break;
                        if (!ns.box.Intersects(exBox) || !ns.piece.IntersectsRectangle(exBox)) continue;
                        string pairKey = ns.handle + "|" + exHandle;
                        if (!seenPairs.Add(pairKey)) continue;
                        outArr.Add(new JObject
                        {
                            ["kind"] = "text_overlap",
                            ["new_handle"] = ns.handle,
                            ["existing_handle"] = exHandle,
                            ["existing_type"] = exType,
                            ["existing_layer"] = exLayer,
                            ["point"] = new JArray(Math.Round(exBox.Center.X, 3), Math.Round(exBox.Center.Y, 3))
                        });
                    }
                    continue;
                }

                if ((ex is LwPolyline || ex is Polyline2D) && new PolylinePath2D(ex).Segments > 120)
                {
                    skippedLong = true;
                    continue;
                }
                var existing = VisibleCurve2D.Extract(ex, Xform2D.Identity);
                if (existing == null)
                {
                    if (ex is Ellipse) { WarnUnsupported(); continue; }
                    var sampled = SpatialIndexer.ExtractEntitySegments(ex, Xform2D.Identity);
                    if (sampled.Count > 120) { skippedLong = true; continue; }
                    existing = sampled.Select(s => new VisibleCurve2D(new CurvePiece2D(s.A, s.B))).ToArray();
                }

                foreach (var ns in newSegs)
                {
                    if (outArr.Count >= 20) break;
                    if (!ns.box.Intersects(exBox)) continue;
                    string pairKey = ns.handle + "|" + exHandle;
                    if (seenPairs.Contains(pairKey)) continue;

                    foreach (var piece in existing)
                    {
                        if (!VisibleCurve2D.TryContacts(ns.piece, piece, out var contacts))
                        {
                            WarnUnsupported();
                            continue;
                        }
                        if (contacts.Overlap) continue;
                        XY hit = default;
                        int k = 0;
                        for (; k < contacts.Count; k++)
                        {
                            if (contacts.IsTangent(k)) continue;
                            hit = contacts.PointAt(k);
                            if (ns.piece.Interior(hit, endpointTol) && piece.Interior(hit, endpointTol)) break;
                        }
                        if (k == contacts.Count) continue;
                        seenPairs.Add(pairKey);
                        outArr.Add(new JObject
                        {
                            ["kind"] = "crossing",
                            ["new_handle"] = ns.handle,
                            ["existing_handle"] = exHandle,
                            ["existing_type"] = exType,
                            ["existing_layer"] = exLayer,
                            ["point"] = new JArray(Math.Round(hit.X, 3), Math.Round(hit.Y, 3))
                        });
                        break;
                    }
                }
            }
            if (skippedLong) warnings.Add("new_intersections: пропущены объекты длиннее 120 сегментов.");
            if (outArr.Count == 20) warnings.Add("new_intersections: достигнут лимит 20 результатов.");

            return outArr;
        }
    }
}
