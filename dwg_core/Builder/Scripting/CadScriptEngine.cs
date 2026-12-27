using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using ACadSharp;
using ACadSharp.Blocks;
using ACadSharp.Entities;
using ACadSharp.Tables;
using AiDwgCore.Core;
using AiDwgCore.Spatial;
using CSMath;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder.Scripting
{
    internal sealed class CadScriptResult
    {
        public bool Success;
        public string Error;
        public int ErrorLine;
        public bool IsSandboxLimit;
        public int EntitiesCreated;
        public int EntitiesRemoved;
        public int EntitiesModified;
        public int OpsExecuted;
        public long ElapsedMs;
        public List<string> Logs = new List<string>();
        public List<Entity> CreatedEntities = new List<Entity>();
    }

    /// <summary>
    /// Sandboxed CAD Script Engine ("cad_script"): binds a rich imperative & procedural `cad.*` API
    /// directly to ACadSharp CadDocument/BlockRecord with strict op/depth/time/entity limits.
    /// Zero external dependencies (.NET Framework 4.8).
    /// </summary>
    internal static class CadScriptEngine
    {
        public const int MaxEntitiesPerScript = 25000;

        public static CadScriptResult Execute(
            CadDocument doc,
            BlockRecord targetBlock,
            string code,
            double modelScale,
            JObject scriptParams = null,
            List<JObject> outPaperTables = null,
            string defaultPaperLayout = null,
            List<string> warnings = null,
            int maxOps = 300000,
            int maxCallDepth = 64,
            int timeoutMs = 3000)
        {
            var res = new CadScriptResult();
            if (doc == null || targetBlock == null)
            {
                res.Error = "Внутренняя ошибка: не задан документ или целевой блок.";
                return res;
            }
            if (string.IsNullOrWhiteSpace(code))
            {
                res.Success = true;
                return res;
            }

            try
            {
                var lexer = new CadScriptLexer(code);
                var tokens = lexer.Tokenize();
                var parser = new CadScriptParser(tokens, lexer);
                var program = parser.ParseProgram();

                var eval = new CadScriptEvaluator(lexer)
                {
                    MaxOps = Math.Max(10, maxOps),
                    MaxCallDepth = Math.Max(2, maxCallDepth),
                    TimeoutMs = Math.Max(10, timeoutMs)
                };

                var env = new ScriptEnv();
                CadScriptEvaluator.PopulateStandardLibrary(env);

                var ctx = new CadScriptContext(
                    doc, targetBlock, modelScale, eval, res, outPaperTables, defaultPaperLayout, warnings);

                env.Define("cad", ctx.BuildCadObject());
                env.Define("scale", modelScale);
                env.Define("params", scriptParams != null ? CadScriptEvaluator.FromJToken(scriptParams) : new Dictionary<string, object>());

                var logFn = (NativeScriptFunc)(args =>
                {
                    ctx.Log(args);
                    return null;
                });
                env.Define("print", logFn);
                env.Define("console", new Dictionary<string, object>(StringComparer.Ordinal) { ["log"] = logFn, ["warn"] = logFn });

                eval.Execute(program, env);

                res.Success = true;
                res.EntitiesCreated = res.CreatedEntities.Count;
                res.OpsExecuted = eval.OpsExecuted;
                res.ElapsedMs = eval.ElapsedMs;
                return res;
            }
            catch (CadScriptException ex)
            {
                res.Success = false;
                res.Error = ex.Message;
                res.ErrorLine = ex.Line;
                res.IsSandboxLimit = ex.IsSandboxLimit;
                res.EntitiesCreated = res.CreatedEntities.Count;
                return res;
            }
            catch (Exception ex)
            {
                res.Success = false;
                res.Error = "Ошибка выполнения cad_script: " + ex.Message;
                res.EntitiesCreated = res.CreatedEntities.Count;
                return res;
            }
        }

        private sealed class CadScriptContext
        {
            private readonly CadDocument _doc;
            private BlockRecord _targetBlock;
            private double _effScale;
            private readonly CadScriptEvaluator _eval;
            private readonly CadScriptResult _result;
            private readonly List<JObject> _outPaperTables;
            private readonly string _defaultPaperLayout;
            private readonly List<string> _warnings;
            private readonly bool _toBuildNotes;
            private readonly HashSet<string> _ownBlocks = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            private readonly double _mmPerUnit;

            /// <summary>One millimetre of paper in drawing units.</summary>
            private double PaperMm => _effScale / _mmPerUnit;

            private string _currentLayer = "0";
            private Color _currentColor = Color.ByLayer;
            private string _currentLinetype = null;
            private double? _currentLineweightMm = null;

            private readonly List<Entity> _registry = new List<Entity>();
            private readonly Dictionary<Entity, int> _entityToIdx = new Dictionary<Entity, int>();
            private readonly Stack<List<int>> _groupStack = new Stack<List<int>>();

            public CadScriptContext(
                CadDocument doc,
                BlockRecord targetBlock,
                double modelScale,
                CadScriptEvaluator eval,
                CadScriptResult result,
                List<JObject> outPaperTables,
                string defaultPaperLayout,
                List<string> warnings)
            {
                _doc = doc;
                _targetBlock = targetBlock;
                bool isPaper = targetBlock.Name.StartsWith("*Paper_Space", StringComparison.OrdinalIgnoreCase);
                _effScale = isPaper ? 1.0 : Math.Max(0.1, modelScale);
                _eval = eval;
                _result = result;
                _outPaperTables = outPaperTables;
                _defaultPaperLayout = defaultPaperLayout;
                _toBuildNotes = warnings == null;
                _warnings = warnings ?? new List<string>();
                _mmPerUnit = isPaper ? 1.0 : DwgHelpers.GetUnitToMetersFromHeader(doc) * 1000.0;
            }

            private void Warn(string message)
            {
                if (_toBuildNotes) BuildNotes.Warn(message);
                else if (!_warnings.Contains(message)) _warnings.Add(message);
            }

            private static readonly HashSet<string> NotChecked = new HashSet<string>(StringComparer.Ordinal)
            {
                "layer", "setLayer", "setColor", "setLinetype", "setLineweight", "log", "setProps", "query"
            };

            /// <summary>Arguments (from, to) that have to be numbers. A list or an object as the first one means the point form.</summary>
            private static readonly Dictionary<string, (int from, int to)> NumbersOf = new Dictionary<string, (int, int)>(StringComparer.Ordinal)
            {
                ["line"] = (0, 3), ["centerline"] = (0, 3), ["breakLine"] = (0, 3), ["rect"] = (0, 3), ["circle"] = (0, 2), ["arc"] = (0, 4),
                ["ellipse"] = (0, 3), ["regularPolygon"] = (0, 3), ["hatchCircle"] = (0, 2), ["windowRow"] = (0, 4),
                ["rectPoly"] = (0, 3), ["circlePoly"] = (0, 2), ["ellipsePoly"] = (0, 3), ["slotPoly"] = (0, 4),
                ["steelProfile"] = (1, 4), ["steelProfilePoly"] = (1, 4), ["insert"] = (1, 2), ["symbol"] = (1, 2),
                ["text"] = (0, 1), ["mtext"] = (0, 1), ["dim"] = (0, 3), ["dimAligned"] = (0, 3), ["dimRadius"] = (0, 2), ["dimDiameter"] = (0, 2),
                ["leader"] = (0, 3), ["levelMark"] = (0, 1), ["axisBubble"] = (0, 1),
                ["translate"] = (1, 2), ["move"] = (1, 2), ["copy"] = (1, 2), ["rotate"] = (1, 3), ["scaleEnt"] = (1, 3),
                ["mirror"] = (1, 4), ["mirrorX"] = (1, 1), ["mirrorY"] = (1, 1), ["withMirrorX"] = (0, 0), ["withMirrorY"] = (0, 0), ["withMirror"] = (0, 3),
                ["arrayLinear"] = (1, 3), ["arrayGrid"] = (1, 4), ["arrayPolar"] = (1, 3),
                ["offset"] = (1, 1), ["offsetPoints"] = (1, 1), ["fillet"] = (1, 1), ["chamfer"] = (1, 1), ["doubleLine"] = (1, 1),
                ["curvePoint"] = (1, 1), ["divideCurve"] = (1, 1),
                ["dist"] = (0, 3), ["angle"] = (0, 3), ["lerp"] = (0, 4), ["midpoint"] = (0, 3), ["offsetPoint"] = (0, 3)
            };

            /// <summary>Calls whose first argument is a list of points, and how many points they need.</summary>
            private static readonly Dictionary<string, int> PointsOf = new Dictionary<string, int>(StringComparer.Ordinal)
            {
                ["polyline"] = 2, ["polygon"] = 3, ["spline"] = 2, ["hatch"] = 2, ["hatchWithHoles"] = 2, ["doubleLine"] = 2, ["dimChain"] = 2,
                ["offset"] = 2, ["offsetPoints"] = 2, ["fillet"] = 2, ["chamfer"] = 2, ["curveLength"] = 1, ["curvePoint"] = 1, ["divideCurve"] = 1,
                ["polyArea"] = 0, ["polyCentroid"] = 1, ["truss"] = 2, ["slopeTicks"] = 2, ["stationTicks"] = 2
            };

            private static readonly HashSet<string> TakesObjects = new HashSet<string>(StringComparer.Ordinal)
            {
                "translate", "move", "copy", "rotate", "scaleEnt", "mirror", "mirrorX", "mirrorY", "arrayLinear", "arrayGrid", "arrayPolar"
            };

            private NativeScriptFunc Checked(string name, NativeScriptFunc fn, bool drawing) => a =>
            {
                string outer = CadScriptEvaluator.StrictCall;
                CadScriptEvaluator.StrictCall = "cad." + name;
                try
                {
                    CheckArguments(name, a);
                    object res = fn(a);
                    if (drawing && res is double d && d == -1.0)
                        Warn($"cad.{name}: ничего не построено (нулевой размер или недостаточно точек).");
                    return res;
                }
                finally { CadScriptEvaluator.StrictCall = outer; }
            };

            private void CheckArguments(string name, List<object> a)
            {
                object first = a.ElementAtOrDefault(0);
                if (PointsOf.TryGetValue(name, out int need) && !(first is List<object> pts && pts.Count >= need))
                {
                    string hint = first is double ? " Для готового объекта возьмите точки из cad.entityInfo(id)."
                        : first is Dictionary<string, object> dict && dict.ContainsKey("outers") ? " Результат булевой операции содержит контуры в outers и holes: берите outers[0]." : "";
                    throw new CadScriptException($"cad.{name}: первый аргумент должен быть списком точек [[x, y], …], точек не меньше {need}.{hint}");
                }
                if (TakesObjects.Contains(name))
                {
                    if (first == null) throw new CadScriptException($"cad.{name}: не заданы объекты (первый аргумент пустой).");
                    if (!(first is List<object> none && none.Count == 0) && !ExtractEntityIndices(first).Any(i => i >= 0 && i < _registry.Count))
                        throw new CadScriptException($"cad.{name}: объекты не найдены.");
                }
                if (!NumbersOf.TryGetValue(name, out var range)) return;
                if (IsPointArg(a.ElementAtOrDefault(range.from))) return; // the form with points
                for (int i = range.from; i <= range.to; i++)
                {
                    if (a.ElementAtOrDefault(i) == null)
                        throw new CadScriptException($"cad.{name}: не задан аргумент {i + 1}, нужно число.");
                    if (name == "scaleEnt" && i == 3) return;
                    CadScriptEvaluator.ToNumber(a[i]);
                }
            }

            private static int CopyCount(string name, object value, int max, Action<string> warn)
            {
                double n = CadScriptEvaluator.ToNumber(value);
                if (n < 1 || Math.Abs(n - Math.Round(n)) > 1e-9)
                    throw new CadScriptException($"cad.{name}: число элементов должно быть целым и не меньше 1, получено {n.ToString(CultureInfo.InvariantCulture)}. Порядок: arrayLinear(ids, count, dx, dy), arrayGrid(ids, cols, rows, dx, dy), arrayPolar(ids, count, cx, cy).");
                if (n > max) warn($"cad.{name}: {n} элементов больше предела {max}, построено {max}.");
                return (int)Math.Min(max, Math.Round(n));
            }

            public void Log(List<object> args)
            {
                if (_result.Logs.Count >= 100) return;
                _result.Logs.Add(string.Join(" ", args.Select(CadScriptEvaluator.ToScriptString)));
            }

            private int RegisterEntity(Entity e, Dictionary<string, object> opts = null, string fallbackLayer = null)
            {
                if (e == null) return -1;
                if (_registry.Count >= MaxEntitiesPerScript)
                    throw new CadScriptException($"Превышен лимит создаваемых примитивов в одном скрипте ({MaxEntitiesPerScript})", isSandboxLimit: true);

                string lyrName = GetOptStr(opts, "layer", null)
                                 ?? (_currentLayer != "0" ? _currentLayer : (string.IsNullOrEmpty(fallbackLayer) ? "0" : fallbackLayer));
                e.Layer = GostStandards.EnsureLayer(_doc, lyrName);

                string colRaw = GetOptStr(opts, "color", null);
                if (!string.IsNullOrEmpty(colRaw))
                    e.Color = PrimitiveBuilder.ParseNamedColor(colRaw);
                else if (opts != null && opts.TryGetValue("color", out object colObj) && colObj is double ci)
                    e.Color = new Color((short)Math.Max(1, Math.Min(255, (int)ci)));
                else if (!_currentColor.IsByLayer)
                    e.Color = _currentColor;

                string lt = GetOptStr(opts, "linetype", GetOptStr(opts, "line_type", _currentLinetype));
                if (!string.IsNullOrEmpty(lt) && !lt.Equals("ByLayer", StringComparison.OrdinalIgnoreCase))
                {
                    var resolved = GostStandards.ResolveLineType(_doc, lt);
                    if (resolved != null) e.LineType = resolved;
                }

                double? ltScale = GetOptDoubleNullable(opts, "linetype_scale", GetOptDoubleNullable(opts, "lt_scale", null));
                if (ltScale.HasValue && ltScale.Value > 1e-4)
                    e.LineTypeScale = ltScale.Value;

                double? lw = GetOptDoubleNullable(opts, "lineweight", GetOptDoubleNullable(opts, "lineweight_mm", _currentLineweightMm));
                if (lw.HasValue && lw.Value > 0)
                    e.LineWeight = GostStandards.MillimetersToLineWeight(lw.Value);

                _targetBlock.Entities.Add(e);
                int idx = _registry.Count;
                _registry.Add(e);
                _entityToIdx[e] = idx;
                if (_targetBlock == _doc.ModelSpace || _targetBlock.Name.StartsWith("*Paper_Space", StringComparison.OrdinalIgnoreCase))
                    _result.CreatedEntities.Add(e);

                foreach (var g in _groupStack)
                    g.Add(idx);

                return idx;
            }

            private int EnsureExistingRegistered(Entity e)
            {
                if (e == null) return -1;
                int existingIdx;
                if (_entityToIdx.TryGetValue(e, out existingIdx)) return existingIdx;
                int idx = _registry.Count;
                _registry.Add(e);
                _entityToIdx[e] = idx;
                return idx;
            }

            /// <summary>The copy is in the drawing before it is transformed: dimensions need that.</summary>
            private Entity CopyOf(Entity source, out int id)
            {
                id = -1;
                var copy = ProceduralGeometry.CloneEntitySafe(source);
                if (copy == null) Warn($"Объект {source?.GetType().Name} не копируется и пропущен.");
                else id = RegisterClonedEntity(copy);
                return copy;
            }

            private int RegisterClonedEntity(Entity clone)
            {
                if (clone == null) return -1;
                if (_registry.Count >= MaxEntitiesPerScript)
                    throw new CadScriptException($"Превышен лимит создаваемых примитивов в одном скрипте ({MaxEntitiesPerScript})", isSandboxLimit: true);

                _targetBlock.Entities.Add(clone);
                int idx = _registry.Count;
                _registry.Add(clone);
                _entityToIdx[clone] = idx;
                if (_targetBlock == _doc.ModelSpace || _targetBlock.Name.StartsWith("*Paper_Space", StringComparison.OrdinalIgnoreCase))
                    _result.CreatedEntities.Add(clone);

                foreach (var g in _groupStack)
                    g.Add(idx);

                return idx;
            }

            public Dictionary<string, object> BuildCadObject()
            {
                var table = CadFunctions();
                foreach (var name in table.Keys.ToList())
                {
                    if (table[name] is NativeScriptFunc fn && !NotChecked.Contains(name)) table[name] = Checked(name, fn, true);
                    else if (table[name] is Dictionary<string, object> space)
                        foreach (var inner in space.Keys.ToList())
                            if (space[inner] is NativeScriptFunc g) space[inner] = Checked(inner, g, false);
                }
                return table;
            }

            private Dictionary<string, object> CadFunctions()
            {
                return new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    // ---- State & Layers ----
                    ["layer"] = (NativeScriptFunc)FnLayer,
                    ["setLayer"] = (NativeScriptFunc)(a => { _currentLayer = a.Count > 0 ? CadScriptEvaluator.ToScriptString(a[0]) : "0"; GostStandards.EnsureLayer(_doc, _currentLayer); return _currentLayer; }),
                    ["setColor"] = (NativeScriptFunc)FnSetColor,
                    ["setLinetype"] = (NativeScriptFunc)(a => { _currentLinetype = (a.Count > 0 && a[0] != null) ? CadScriptEvaluator.ToScriptString(a[0]) : null; return _currentLinetype; }),
                    ["setLineweight"] = (NativeScriptFunc)(a => { _currentLineweightMm = (a.Count > 0 && a[0] != null) ? (double?)CadScriptEvaluator.ToNumber(a[0]) : null; return _currentLineweightMm; }),
                    ["setScale"] = (NativeScriptFunc)(a => { if (a.Count > 0) _effScale = Math.Max(0.1, CadScriptEvaluator.ToNumber(a[0], _effScale)); return _effScale; }),
                    ["getScale"] = (NativeScriptFunc)(a => _effScale),
                    ["log"] = (NativeScriptFunc)(a => { Log(a); return null; }),

                    // ---- Basic & Smooth Geometry ----
                    ["line"] = (NativeScriptFunc)FnLine,
                    ["centerline"] = (NativeScriptFunc)FnCenterline,
                    ["breakLine"] = (NativeScriptFunc)FnBreakLine,
                    ["rect"] = (NativeScriptFunc)FnRect,
                    ["circle"] = (NativeScriptFunc)FnCircle,
                    ["arc"] = (NativeScriptFunc)FnArc,
                    ["ellipse"] = (NativeScriptFunc)FnEllipse,
                    ["polyline"] = (NativeScriptFunc)FnPolyline,
                    ["polygon"] = (NativeScriptFunc)FnPolygon,
                    ["regularPolygon"] = (NativeScriptFunc)FnRegularPolygon,
                    ["spline"] = (NativeScriptFunc)FnSpline,
                    ["bezier"] = (NativeScriptFunc)FnBezier,
                    ["quadBezier"] = (NativeScriptFunc)FnQuadBezier,
                    ["parabola"] = (NativeScriptFunc)FnParabola,
                    ["catenary"] = (NativeScriptFunc)FnCatenary,
                    ["arch"] = (NativeScriptFunc)FnArch,
                    ["hatch"] = (NativeScriptFunc)FnHatch,
                    ["hatchWithHoles"] = (NativeScriptFunc)FnHatchWithHoles,
                    ["hatchCircle"] = (NativeScriptFunc)FnHatchCircle,
                    ["solid"] = (NativeScriptFunc)FnSolid,

                    // ---- 2D Boolean CSG & Parametric Profiles ----
                    ["booleanUnion"] = (NativeScriptFunc)(a => FnBooleanDraw(a, PolyBoolOp.Union)),
                    ["union"] = (NativeScriptFunc)(a => FnBooleanDraw(a, PolyBoolOp.Union)),
                    ["booleanSubtract"] = (NativeScriptFunc)(a => FnBooleanDraw(a, PolyBoolOp.Subtract)),
                    ["subtract"] = (NativeScriptFunc)(a => FnBooleanDraw(a, PolyBoolOp.Subtract)),
                    ["booleanIntersect"] = (NativeScriptFunc)(a => FnBooleanDraw(a, PolyBoolOp.Intersect)),
                    ["intersect"] = (NativeScriptFunc)(a => FnBooleanDraw(a, PolyBoolOp.Intersect)),
                    ["booleanXor"] = (NativeScriptFunc)(a => FnBooleanDraw(a, PolyBoolOp.Xor)),
                    ["xor"] = (NativeScriptFunc)(a => FnBooleanDraw(a, PolyBoolOp.Xor)),
                    ["polyUnion"] = (NativeScriptFunc)(a => FnBooleanPure(a, PolyBoolOp.Union)),
                    ["polySubtract"] = (NativeScriptFunc)(a => FnBooleanPure(a, PolyBoolOp.Subtract)),
                    ["polyIntersect"] = (NativeScriptFunc)(a => FnBooleanPure(a, PolyBoolOp.Intersect)),
                    ["polyXor"] = (NativeScriptFunc)(a => FnBooleanPure(a, PolyBoolOp.Xor)),
                    ["polyArea"] = (NativeScriptFunc)(a => Math.Abs(PolygonBoolean2D.SignedArea(ToXYList(a.ElementAtOrDefault(0))))),
                    ["polyCentroid"] = (NativeScriptFunc)(a => { var c = PolygonBoolean2D.Centroid(ToXYList(a.ElementAtOrDefault(0))); return new List<object> { c.X, c.Y }; }),
                    ["pointInPoly"] = (NativeScriptFunc)(a => PolygonBoolean2D.PointInPolySet(ToXY(a.ElementAtOrDefault(0)), ToPolySet(a.ElementAtOrDefault(1)))),
                    ["intersectLines"] = (NativeScriptFunc)FnIntersectLines,
                    ["clipLines"] = (NativeScriptFunc)FnClipLines,
                    ["rectPoly"] = (NativeScriptFunc)FnRectPoly,
                    ["circlePoly"] = (NativeScriptFunc)FnCirclePoly,
                    ["ellipsePoly"] = (NativeScriptFunc)FnEllipsePoly,
                    ["slotPoly"] = (NativeScriptFunc)FnSlotPoly,
                    ["steelProfilePoly"] = (NativeScriptFunc)FnSteelProfilePoly,
                    ["steelProfile"] = (NativeScriptFunc)FnSteelProfileDraw,
                    ["doubleLine"] = (NativeScriptFunc)FnDoubleLine,
                    ["windowRow"] = (NativeScriptFunc)FnWindowRow,

                    // ---- Pure & Procedural Geometry Operators ----
                    ["bezierPoints"] = (NativeScriptFunc)FnBezierPoints,
                    ["quadBezierPoints"] = (NativeScriptFunc)FnQuadBezierPoints,
                    ["parabolaPoints"] = (NativeScriptFunc)FnParabolaPoints,
                    ["offsetPoints"] = (NativeScriptFunc)FnOffsetPoints,
                    ["offset"] = (NativeScriptFunc)FnOffset,
                    ["fillet"] = (NativeScriptFunc)FnFillet,
                    ["chamfer"] = (NativeScriptFunc)FnChamfer,
                    ["curveLength"] = (NativeScriptFunc)FnCurveLength,
                    ["curvePoint"] = (NativeScriptFunc)FnCurvePoint,
                    ["divideCurve"] = (NativeScriptFunc)FnDivideCurve,
                    ["truss"] = (NativeScriptFunc)FnTruss,
                    ["slopeTicks"] = (NativeScriptFunc)FnSlopeTicks,
                    ["stationTicks"] = (NativeScriptFunc)FnStationTicks,

                    // ---- Groups, Symmetry, Transforms & Arrays ----
                    ["beginGroup"] = (NativeScriptFunc)(a => { _groupStack.Push(new List<int>()); return null; }),
                    ["endGroup"] = (NativeScriptFunc)(a =>
                    {
                        if (_groupStack.Count == 0) return new List<object>();
                        return _groupStack.Pop().Select(i => (object)(double)i).ToList();
                    }),
                    ["group"] = (NativeScriptFunc)FnGroup,
                    ["withMirrorX"] = (NativeScriptFunc)FnWithMirrorX,
                    ["withMirrorY"] = (NativeScriptFunc)FnWithMirrorY,
                    ["withMirror"] = (NativeScriptFunc)FnWithMirror,
                    ["mirrorX"] = (NativeScriptFunc)FnMirrorX,
                    ["mirrorY"] = (NativeScriptFunc)FnMirrorY,
                    ["mirror"] = (NativeScriptFunc)FnMirror,
                    ["translate"] = (NativeScriptFunc)FnTranslate,
                    ["move"] = (NativeScriptFunc)(a => FnTranslateImpl(a, forceCopy: false)),
                    ["copy"] = (NativeScriptFunc)(a => FnTranslateImpl(a, forceCopy: true)),
                    ["rotate"] = (NativeScriptFunc)FnRotate,
                    ["scaleEnt"] = (NativeScriptFunc)FnScaleEnt,
                    ["arrayLinear"] = (NativeScriptFunc)FnArrayLinear,
                    ["arrayGrid"] = (NativeScriptFunc)FnArrayGrid,
                    ["arrayPolar"] = (NativeScriptFunc)FnArrayPolar,

                    // ---- Blocks & GOST Symbols ----
                    ["blockDef"] = (NativeScriptFunc)FnBlockDef,
                    ["insert"] = (NativeScriptFunc)(a => FnInsertImpl(a, isGostSymbolHint: false)),
                    ["symbol"] = (NativeScriptFunc)(a => FnInsertImpl(a, isGostSymbolHint: true)),
                    ["listBlocks"] = (NativeScriptFunc)FnListBlocks,
                    ["blockEntities"] = (NativeScriptFunc)FnBlockEntities,
                    ["editBlock"] = (NativeScriptFunc)FnEditBlock,
                    ["cloneBlock"] = (NativeScriptFunc)FnCloneBlock,
                    ["explode"] = (NativeScriptFunc)FnExplode,

                    // ---- Annotations, Dimensions & Tables ----
                    ["text"] = (NativeScriptFunc)FnText,
                    ["mtext"] = (NativeScriptFunc)FnMText,
                    ["dim"] = (NativeScriptFunc)FnDim,
                    ["dimAligned"] = (NativeScriptFunc)FnDimAligned,
                    ["dimRadius"] = (NativeScriptFunc)FnDimRadius,
                    ["dimDiameter"] = (NativeScriptFunc)FnDimDiameter,
                    ["dimChain"] = (NativeScriptFunc)FnDimChain,
                    ["leader"] = (NativeScriptFunc)FnLeader,
                    ["levelMark"] = (NativeScriptFunc)FnLevelMark,
                    ["axisBubble"] = (NativeScriptFunc)FnAxisBubble,
                    ["addPaperTable"] = (NativeScriptFunc)FnAddPaperTable,
                    ["bounds"] = (NativeScriptFunc)FnBounds,

                    // ---- Live-Scene Query & Surgical Mutation (Blender-style scene access!) ----
                    ["query"] = (NativeScriptFunc)FnQuery,
                    ["entityInfo"] = (NativeScriptFunc)FnEntityInfo,
                    ["entityBounds"] = (NativeScriptFunc)FnEntityBounds,
                    ["remove"] = (NativeScriptFunc)FnRemove,
                    ["setProps"] = (NativeScriptFunc)FnSetProps,
                    ["listLayers"] = (NativeScriptFunc)(a => _doc.Layers.Select(l => (object)l.Name).ToList()),
                    ["clearLayer"] = (NativeScriptFunc)FnClearLayer,
                    ["autoDimensions"] = (NativeScriptFunc)FnAutoDimensions,
                    ["pt"] = (NativeScriptFunc)FnResolvePoint,
                    ["anchor"] = (NativeScriptFunc)FnResolvePoint,
                    ["axisX"] = (NativeScriptFunc)FnAxisX,
                    ["axisY"] = (NativeScriptFunc)FnAxisY,
                    ["doubleSegment"] = (NativeScriptFunc)FnDoubleSegment,
                    ["wall"] = (NativeScriptFunc)FnWall,
                    ["openingInWall"] = (NativeScriptFunc)FnOpeningInWall,
                    ["doorInWall"] = (NativeScriptFunc)FnDoorInWall,
                    ["windowInWall"] = (NativeScriptFunc)FnWindowInWall,
                    ["zoneTag"] = (NativeScriptFunc)FnZoneTag,
                    ["roomTag"] = (NativeScriptFunc)FnZoneTag,
                    ["hatchAtPoint"] = (NativeScriptFunc)FnHatchAtPoint,
                    ["mleader"] = (NativeScriptFunc)FnMLeader,
                    ["geom"] = BuildGeomNamespace()
                };
            }

            private static Dictionary<string, object> BuildGeomNamespace()
            {
                return new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    ["dist"] = (NativeScriptFunc)(a =>
                    {
                        double x1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                        double y1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                        double x2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                        double y2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                        return (object)GeometryMath2D.Distance(new XY(x1, y1), new XY(x2, y2));
                    }),
                    ["angle"] = (NativeScriptFunc)(a =>
                    {
                        double x1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                        double y1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                        double x2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                        double y2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                        return (object)(Math.Atan2(y2 - y1, x2 - x1) * 180.0 / Math.PI);
                    }),
                    ["lerp"] = (NativeScriptFunc)(a =>
                    {
                        double x1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                        double y1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                        double x2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                        double y2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                        double t = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4));
                        return new Dictionary<string, object>(StringComparer.Ordinal)
                        {
                            ["x"] = x1 + t * (x2 - x1),
                            ["y"] = y1 + t * (y2 - y1)
                        };
                    }),
                    ["midpoint"] = (NativeScriptFunc)(a =>
                    {
                        double x1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                        double y1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                        double x2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                        double y2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                        return new Dictionary<string, object>(StringComparer.Ordinal)
                        {
                            ["x"] = 0.5 * (x1 + x2),
                            ["y"] = 0.5 * (y1 + y2)
                        };
                    }),
                    ["offsetPoint"] = (NativeScriptFunc)(a =>
                    {
                        double x = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                        double y = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                        double d = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                        double deg = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                        double rad = deg * Math.PI / 180.0;
                        return new Dictionary<string, object>(StringComparer.Ordinal)
                        {
                            ["x"] = x + d * Math.Cos(rad),
                            ["y"] = y + d * Math.Sin(rad)
                        };
                    }),
                    ["intersectLines"] = (NativeScriptFunc)(a =>
                    {
                        double x1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                        double y1 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                        double x2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                        double y2 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                        double x3 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4));
                        double y3 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(5));
                        double x4 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(6));
                        double y4 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(7));
                        if (!PolygonBoolean2D.LineLineIntersection(new XY(x1, y1), new XY(x2, y2), new XY(x3, y3), new XY(x4, y4), out var pt))
                            return null;
                        return new Dictionary<string, object>(StringComparer.Ordinal)
                        {
                            ["x"] = pt.X,
                            ["y"] = pt.Y
                        };
                    })
                };
            }

            // ===================== STATE =====================

            private object FnLayer(List<object> a)
            {
                string name = a.Count > 0 ? CadScriptEvaluator.ToScriptString(a[0]).Trim() : "0";
                if (string.IsNullOrEmpty(name)) name = "0";

                Color parsedColor = new Color(7);
                double lw = 0.25;
                string lt = "Continuous";
                bool plottable = true;

                static Color ResolveSafeColor(object rawVal)
                {
                    if (rawVal == null) return new Color(7);
                    if (rawVal is double d)
                        return new Color((short)Math.Max(1, Math.Min(255, (int)Math.Round(d))));
                    if (rawVal is int iv)
                        return new Color((short)Math.Max(1, Math.Min(255, iv)));
                    if (rawVal is long lv)
                        return new Color((short)Math.Max(1, Math.Min(255, (int)lv)));
                    string s = CadScriptEvaluator.ToScriptString(rawVal).Trim();
                    return GostStandards.SanitizeLayerColor(PrimitiveBuilder.ParseNamedColor(s), 7);
                }

                // Support both positional cad.layer(name, color, lw, lt) AND options object cad.layer(name, {color, lineweight, linetype})
                if (a.Count > 1 && a[1] is Dictionary<string, object> opts)
                {
                    if (opts.TryGetValue("color", out var colObj) || opts.TryGetValue("color_index", out colObj))
                        parsedColor = ResolveSafeColor(colObj);
                    if (opts.TryGetValue("lineweight", out var lwObj) || opts.TryGetValue("lineweight_mm", out lwObj) || opts.TryGetValue("lw", out lwObj))
                        lw = CadScriptEvaluator.ToNumber(lwObj, 0.25);
                    if (opts.TryGetValue("linetype", out var ltObj) || opts.TryGetValue("lt", out ltObj))
                        lt = CadScriptEvaluator.ToScriptString(ltObj);
                    if (opts.TryGetValue("plottable", out var plObj))
                        plottable = CadScriptEvaluator.IsTruthy(plObj);
                }
                else
                {
                    if (a.Count > 1 && a[1] != null)
                        parsedColor = ResolveSafeColor(a[1]);
                    if (a.Count > 2 && a[2] != null)
                        lw = CadScriptEvaluator.ToNumber(a[2], 0.25);
                    if (a.Count > 3 && a[3] != null)
                        lt = CadScriptEvaluator.ToScriptString(a[3]);
                }

                parsedColor = GostStandards.SanitizeLayerColor(parsedColor, 7);
                short initIdx = (!parsedColor.IsTrueColor && parsedColor.Index >= 1 && parsedColor.Index <= 255)
                    ? parsedColor.Index : (short)7;
                var lyr = GostStandards.EnsureLayer(_doc, name, initIdx, lw, lt, plottable);
                lyr.Color = parsedColor;
                lyr.LineWeight = GostStandards.MillimetersToLineWeight(lw);
                lyr.LineType = GostStandards.ResolveLineType(_doc, lt);
                lyr.PlotFlag = plottable;
                return name;
            }

            private object FnSetColor(List<object> a)
            {
                if (a.Count == 0 || a[0] == null) { _currentColor = Color.ByLayer; return null; }
                if (a[0] is double d) _currentColor = new Color((short)Math.Max(1, Math.Min(255, (int)d)));
                else _currentColor = PrimitiveBuilder.ParseNamedColor(CadScriptEvaluator.ToScriptString(a[0]));
                return a[0];
            }

            // ===================== BASIC GEOMETRY =====================

            private static bool IsPointArg(object v)
            {
                if (v is List<object>) return true;
                if (v is Dictionary<string, object> d)
                    return d.ContainsKey("x") || d.ContainsKey("y") || d.ContainsKey("ref") || d.ContainsKey("anchor");
                if (v is string s)
                    return CoordinateAnchorResolver.IsSymbolicString(s);
                return false;
            }

            private object FnLine(List<object> a)
            {
                XY p1, p2;
                Dictionary<string, object> opts = null;
                if (a.Count >= 2 && IsPointArg(a[0]) && IsPointArg(a[1]))
                {
                    p1 = ToXY(a[0]);
                    p2 = ToXY(a[1]);
                    opts = AsOpts(a.ElementAtOrDefault(2));
                }
                else
                {
                    p1 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)));
                    p2 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)));
                    opts = AsOpts(a.ElementAtOrDefault(4));
                }
                if (GeometryMath2D.Distance(p1, p2) < 1e-7) return -1.0;
                return (double)RegisterEntity(new Line(new XYZ(p1.X, p1.Y, 0), new XYZ(p2.X, p2.Y, 0)), opts);
            }

            private object FnCenterline(List<object> a)
            {
                XY p1, p2;
                Dictionary<string, object> opts = null;
                if (a.Count >= 2 && IsPointArg(a[0]) && IsPointArg(a[1]))
                {
                    p1 = ToXY(a[0]); p2 = ToXY(a[1]); opts = AsOpts(a.ElementAtOrDefault(2));
                }
                else
                {
                    p1 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)));
                    p2 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)));
                    opts = AsOpts(a.ElementAtOrDefault(4));
                }
                var ln = new Line(new XYZ(p1.X, p1.Y, 0), new XYZ(p2.X, p2.Y, 0))
                {
                    LineType = GostStandards.ResolveLineType(_doc, "CENTER"),
                    LineTypeScale = PaperMm,
                    LineWeight = GostStandards.MillimetersToLineWeight(0.18)
                };
                return (double)RegisterEntity(ln, opts, "СПДС_Оси");
            }

            private object FnBreakLine(List<object> a)
            {
                XY p1 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)));
                XY p2 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)));
                var opts = AsOpts(a.ElementAtOrDefault(4));
                var spec = new JObject
                {
                    ["type"] = "break_line",
                    ["p1"] = new JArray(p1.X, p1.Y),
                    ["p2"] = new JArray(p2.X, p2.Y)
                };
                var built = PrimitiveBuilder.BuildAndAddPrimitive(_doc, _targetBlock, spec, _effScale, _warnings);
                var ids = new List<object>();
                foreach (var e in built) ids.Add((double)TrackPreAddedEntity(e, opts));
                return ids;
            }

            private object FnRect(List<object> a)
            {
                double x = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double y = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double w = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                double h = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                var opts = AsOpts(a.ElementAtOrDefault(4));
                var pts = new List<XY>
                {
                    new XY(x, y), new XY(x + w, y), new XY(x + w, y + h), new XY(x, y + h)
                };
                double filletR = GetOptDouble(opts, "fillet", GetOptDouble(opts, "radius", 0.0));
                double cw = GetOptDouble(opts, "width", 0.0);
                var pl = filletR > 1e-6
                    ? ProceduralGeometry.BuildFilletedPolyline(pts, filletR, true, null, cw)
                    : ProceduralGeometry.MakeLwPolyline(pts, true, cw);
                int id = RegisterEntity(pl, opts);
                MaybeAddHatch(pl, opts);
                return (double)id;
            }

            private object FnCircle(List<object> a)
            {
                double cx, cy, r;
                Dictionary<string, object> opts;
                if (a.Count >= 2 && IsPointArg(a[0]))
                {
                    XY cp = ToXY(a[0]);
                    cx = cp.X;
                    cy = cp.Y;
                    r = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)));
                    opts = AsOpts(a.ElementAtOrDefault(2));
                }
                else
                {
                    cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                    cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                    r = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)));
                    opts = AsOpts(a.ElementAtOrDefault(3));
                }
                if (r < 1e-6) return -1.0;
                var c = new Circle { Center = new XYZ(cx, cy, 0), Radius = r };
                int id = RegisterEntity(c, opts);
                string hatchMat = GetOptStr(opts, "hatch", null);
                if (!string.IsNullOrEmpty(hatchMat))
                {
                    var hh = PrimitiveBuilder.BuildHatchFromRings(PrimitiveBuilder.CircleRing(cx, cy, r), null, hatchMat, GetOptDouble(opts, "hatch_scale", PaperMm));
                    if (hh != null) RegisterEntity(hh, opts, "АР_Штриховка");
                }
                return (double)id;
            }

            private object FnArc(List<object> a)
            {
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double r = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)));
                double sDeg = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                double eDeg = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4));
                var opts = AsOpts(a.ElementAtOrDefault(5));
                if (r < 1e-6) return -1.0;
                var arc = new Arc
                {
                    Center = new XYZ(cx, cy, 0),
                    Radius = r,
                    StartAngle = GeometryMath2D.DegToRad(sDeg),
                    EndAngle = GeometryMath2D.DegToRad(eDeg)
                };
                return (double)RegisterEntity(arc, opts);
            }

            private object FnEllipse(List<object> a)
            {
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double rx = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)));
                double ry = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)));
                double rotDeg = (a.Count > 4 && !(a[4] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[4]) : 0.0;
                var opts = AsOpts(a.Count > 4 && a[4] is Dictionary<string, object> ? a[4] : a.ElementAtOrDefault(5));
                if (rx < 1e-6 || ry < 1e-6) return -1.0;

                double major = Math.Max(rx, ry);
                double minor = Math.Min(rx, ry);
                double rotRad = GeometryMath2D.DegToRad(rotDeg + (ry > rx ? 90.0 : 0.0));
                var ell = new Ellipse
                {
                    Center = new XYZ(cx, cy, 0),
                    MajorAxisEndPoint = new XYZ(major * Math.Cos(rotRad), major * Math.Sin(rotRad), 0),
                    RadiusRatio = Math.Max(1e-4, minor / major),
                    StartParameter = 0.0,
                    EndParameter = 2.0 * Math.PI
                };
                return (double)RegisterEntity(ell, opts);
            }

            private object FnPolyline(List<object> a)
            {
                var pts = ToPointListWithBulge(a.ElementAtOrDefault(0));
                if (pts.Count < 2) return -1.0;
                bool closed = false;
                Dictionary<string, object> opts = null;
                if (a.Count >= 2)
                {
                    if (a[1] is Dictionary<string, object> o) { opts = o; closed = GetOptBool(o, "closed", false); }
                    else { closed = CadScriptEvaluator.IsTruthy(a[1]); opts = AsOpts(a.ElementAtOrDefault(2)); }
                }
                var pl = new LwPolyline { IsClosed = closed, ConstantWidth = GetOptDouble(opts, "width", 0.0) };
                foreach (var v in pts) pl.Vertices.Add(v);
                int id = RegisterEntity(pl, opts);
                if (closed) MaybeAddHatch(pl, opts);
                return (double)id;
            }

            private object FnPolygon(List<object> a)
            {
                var pts = ToPointListWithBulge(a.ElementAtOrDefault(0));
                if (pts.Count < 3) return -1.0;
                var opts = AsOpts(a.ElementAtOrDefault(1));
                var pl = new LwPolyline { IsClosed = true, ConstantWidth = GetOptDouble(opts, "width", 0.0) };
                foreach (var v in pts) pl.Vertices.Add(v);
                int id = RegisterEntity(pl, opts);
                MaybeAddHatch(pl, opts);
                return (double)id;
            }

            private object FnRegularPolygon(List<object> a)
            {
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double r = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)));
                int sides = Math.Max(3, Math.Min(128, (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3), 6)));
                double rotDeg = (a.Count > 4 && !(a[4] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[4]) : 0.0;
                var opts = AsOpts(a.Count > 4 && a[4] is Dictionary<string, object> ? a[4] : a.ElementAtOrDefault(5));
                var pts = new List<XY>(sides);
                for (int i = 0; i < sides; i++)
                {
                    double ang = GeometryMath2D.DegToRad(rotDeg + 360.0 * i / sides);
                    pts.Add(new XY(cx + r * Math.Cos(ang), cy + r * Math.Sin(ang)));
                }
                var pl = ProceduralGeometry.MakeLwPolyline(pts, true, GetOptDouble(opts, "width", 0.0));
                int id = RegisterEntity(pl, opts);
                MaybeAddHatch(pl, opts);
                return (double)id;
            }

            private object FnSpline(List<object> a)
            {
                var pts = ToXYList(a.ElementAtOrDefault(0));
                if (pts.Count < 2) return -1.0;
                bool closed = false;
                Dictionary<string, object> opts = null;
                if (a.Count >= 2)
                {
                    if (a[1] is Dictionary<string, object> o) { opts = o; closed = GetOptBool(o, "closed", false); }
                    else { closed = CadScriptEvaluator.IsTruthy(a[1]); opts = AsOpts(a.ElementAtOrDefault(2)); }
                }
                var spec = new JObject
                {
                    ["fit_points"] = new JArray(pts.Select(p => new JArray(p.X, p.Y))),
                    ["closed"] = closed
                };
                var spl = PrimitiveBuilder.BuildSpline(spec);
                return (double)RegisterEntity(spl, opts);
            }

            private object FnBezier(List<object> a)
            {
                XY p0 = ToXY(a.ElementAtOrDefault(0)), p1 = ToXY(a.ElementAtOrDefault(1)),
                   p2 = ToXY(a.ElementAtOrDefault(2)), p3 = ToXY(a.ElementAtOrDefault(3));
                int segs = (a.Count > 4 && !(a[4] is Dictionary<string, object>)) ? (int)CadScriptEvaluator.ToNumber(a[4], 24) : 24;
                var opts = AsOpts(a.Count > 4 && a[4] is Dictionary<string, object> ? a[4] : a.ElementAtOrDefault(5));
                var pts = ProceduralGeometry.SampleCubicBezier(p0, p1, p2, p3, segs);
                RegisterEntity(ProceduralGeometry.MakeLwPolyline(pts, false, GetOptDouble(opts, "width", 0.0)), opts);
                return FromXYList(pts);
            }

            private object FnQuadBezier(List<object> a)
            {
                XY p0 = ToXY(a.ElementAtOrDefault(0)), p1 = ToXY(a.ElementAtOrDefault(1)), p2 = ToXY(a.ElementAtOrDefault(2));
                int segs = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? (int)CadScriptEvaluator.ToNumber(a[3], 20) : 20;
                var opts = AsOpts(a.Count > 3 && a[3] is Dictionary<string, object> ? a[3] : a.ElementAtOrDefault(4));
                var pts = ProceduralGeometry.SampleQuadraticBezier(p0, p1, p2, segs);
                RegisterEntity(ProceduralGeometry.MakeLwPolyline(pts, false, GetOptDouble(opts, "width", 0.0)), opts);
                return FromXYList(pts);
            }

            private object FnParabola(List<object> a)
            {
                XY p1, p2;
                double sag;
                int segs = 24;
                Dictionary<string, object> opts = null;
                if (a.Count >= 3 && a[0] is List<object> && a[1] is List<object>)
                {
                    p1 = ToXY(a[0]); p2 = ToXY(a[1]); sag = CadScriptEvaluator.ToNumber(a[2]);
                    if (a.Count > 3 && !(a[3] is Dictionary<string, object>)) { segs = (int)CadScriptEvaluator.ToNumber(a[3], 24); opts = AsOpts(a.ElementAtOrDefault(4)); }
                    else opts = AsOpts(a.ElementAtOrDefault(3));
                }
                else
                {
                    p1 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)));
                    p2 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)));
                    sag = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4));
                    if (a.Count > 5 && !(a[5] is Dictionary<string, object>)) { segs = (int)CadScriptEvaluator.ToNumber(a[5], 24); opts = AsOpts(a.ElementAtOrDefault(6)); }
                    else opts = AsOpts(a.ElementAtOrDefault(5));
                }
                var pts = ProceduralGeometry.SampleParabola(p1, p2, sag, segs);
                RegisterEntity(ProceduralGeometry.MakeLwPolyline(pts, false, GetOptDouble(opts, "width", 0.0)), opts);
                return FromXYList(pts);
            }

            private object FnCatenary(List<object> a)
            {
                XY p1 = ToXY(a.ElementAtOrDefault(0)), p2 = ToXY(a.ElementAtOrDefault(1));
                double sag = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                int segs = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? (int)CadScriptEvaluator.ToNumber(a[3], 24) : 24;
                var opts = AsOpts(a.Count > 3 && a[3] is Dictionary<string, object> ? a[3] : a.ElementAtOrDefault(4));
                var pts = ProceduralGeometry.SampleCatenary(p1, p2, sag, segs);
                RegisterEntity(ProceduralGeometry.MakeLwPolyline(pts, false, GetOptDouble(opts, "width", 0.0)), opts);
                return FromXYList(pts);
            }

            private object FnArch(List<object> a) => FnParabola(a);

            private object FnHatch(List<object> a)
            {
                var pts = ToRing(a[0]);
                string pat = a.Count > 1 && a[1] != null ? CadScriptEvaluator.ToScriptString(a[1]) : "ANSI31";
                double sc = (a.Count > 2 && !(a[2] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[2], PaperMm) : PaperMm;
                var opts = OptsIn(a, 2);
                var hh = PrimitiveBuilder.BuildHatchFromRings(pts, null, pat, sc, HatchAngle(a.ElementAtOrDefault(3), opts));
                return (double)RegisterEntity(hh, opts, "АР_Штриховка");
            }

            /// <summary>Points as x, y and bulge.</summary>
            private static List<XYZ> ToRing(object val) =>
                ToPointListWithBulge(val).Select(v => new XYZ(v.Location.X, v.Location.Y, v.Bulge)).ToList();

            private static Dictionary<string, object> OptsIn(List<object> a, int from) =>
                a.Skip(from).OfType<Dictionary<string, object>>().FirstOrDefault();

            private static double HatchAngle(object arg, Dictionary<string, object> opts) =>
                arg is double d ? d : GetOptDouble(opts, "angle", GetOptDouble(opts, "angle_deg", 0.0));

            private object FnHatchWithHoles(List<object> a)
            {
                var outer = ToRing(a[0]);
                var holes = a.ElementAtOrDefault(1) is List<object> hl && hl.Count > 0 && !(hl[0] is List<object> p0 && p0.Count > 0 && p0[0] is double)
                    && !hl.Any(h => h is Dictionary<string, object>)
                    ? hl.Select(ToRing).ToList()
                    : ToPolySet(a.ElementAtOrDefault(1)).Select(h => h.Select(p => new XYZ(p.X, p.Y, 0)).ToList()).ToList();
                string pat = a.Count > 2 && a[2] != null ? CadScriptEvaluator.ToScriptString(a[2]) : "ANSI31";
                double sc = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[3], PaperMm) : PaperMm;
                var opts = OptsIn(a, 3);
                var hh = PrimitiveBuilder.BuildHatchFromRings(outer, holes, pat, sc, HatchAngle(a.ElementAtOrDefault(4), opts));
                return (double)RegisterEntity(hh, opts, "АР_Штриховка");
            }

            // ===================== 2D BOOLEAN CSG & PARAMETRIC PROFILES =====================

            private void ParseBoolArgs(List<object> a, PolyBoolOp op, out List<List<XY>> setA, out List<List<XY>> setB, out Dictionary<string, object> opts)
            {
                setA = ToPolySet(a.ElementAtOrDefault(0));
                setB = new List<List<XY>>();
                opts = null;

                if (a.Count >= 2)
                {
                    if (a[1] is Dictionary<string, object> d && !d.ContainsKey("outers") && !d.ContainsKey("x"))
                    {
                        opts = d;
                    }
                    else if (a[1] != null)
                    {
                        setB = ToPolySet(a[1]);
                        opts = AsOpts(a.ElementAtOrDefault(2));
                    }
                }

                // Convenience: cad.union([p1, p2, p3], opts?) with 1 array argument unions all items together!
                if (op == PolyBoolOp.Union && setB.Count == 0 && setA.Count >= 2)
                {
                    setB = setA.Skip(1).ToList();
                    setA = new List<List<XY>> { setA[0] };
                }
            }

            private object FnBooleanPure(List<object> a, PolyBoolOp op)
            {
                List<List<XY>> setA, setB;
                Dictionary<string, object> opts;
                ParseBoolArgs(a, op, out setA, out setB, out opts);

                PolyBoolResult br;
                if (op == PolyBoolOp.Union && setB.Count > 1)
                {
                    // Fold multiple polygons sequentially for clean multi-union
                    var acc = new List<List<XY>>(setA);
                    br = new PolyBoolResult { Outers = new List<List<XY>>(setA) };
                    foreach (var nextP in setB)
                    {
                        br = PolygonBoolean2D.Execute(acc, new List<List<XY>> { nextP }, PolyBoolOp.Union);
                        acc = new List<List<XY>>(br.Outers);
                        acc.AddRange(br.Holes);
                    }
                }
                else
                {
                    br = PolygonBoolean2D.Execute(setA, setB, op);
                }

                return new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    ["outers"] = br.Outers.Select(r => (object)FromXYList(r)).ToList(),
                    ["holes"] = br.Holes.Select(r => (object)FromXYList(r)).ToList(),
                    ["area"] = br.TotalArea
                };
            }

            private object FnBooleanDraw(List<object> a, PolyBoolOp op)
            {
                List<List<XY>> setA, setB;
                Dictionary<string, object> opts;
                ParseBoolArgs(a, op, out setA, out setB, out opts);

                PolyBoolResult br;
                if (op == PolyBoolOp.Union && setB.Count > 1)
                {
                    var acc = new List<List<XY>>(setA);
                    br = new PolyBoolResult { Outers = new List<List<XY>>(setA) };
                    foreach (var nextP in setB)
                    {
                        br = PolygonBoolean2D.Execute(acc, new List<List<XY>> { nextP }, PolyBoolOp.Union);
                        acc = new List<List<XY>>(br.Outers);
                        acc.AddRange(br.Holes);
                    }
                }
                else
                {
                    br = PolygonBoolean2D.Execute(setA, setB, op);
                }

                var ids = new List<object>();
                double cw = GetOptDouble(opts, "width", 0.0);
                double filletR = GetOptDouble(opts, "fillet", 0.0);
                string hatchMat = GetOptStr(opts, "hatch", null);
                double hatchScale = GetOptDouble(opts, "hatch_scale", PaperMm);

                foreach (var outer in br.Outers)
                {
                    var pl = filletR > 1e-4
                        ? ProceduralGeometry.BuildFilletedPolyline(outer, filletR, true, null, cw)
                        : ProceduralGeometry.MakeLwPolyline(outer, true, cw);
                    ids.Add((double)RegisterEntity(pl, opts));
                }
                foreach (var hole in br.Holes)
                {
                    var pl = ProceduralGeometry.MakeLwPolyline(hole, true, cw);
                    ids.Add((double)RegisterEntity(pl, opts));
                }

                // Hole-aware GOST hatch! Assign each hole strictly to its enclosing outer ring.
                if (!string.IsNullOrEmpty(hatchMat))
                {
                    foreach (var outer in br.Outers)
                    {
                        var myHoles = br.Holes.Where(h => h.Count > 0 && PolygonBoolean2D.PointInRing(h[0], outer)).ToList();
                        var hh = PrimitiveBuilder.BuildHatchFromRings(outer, myHoles, hatchMat, hatchScale);
                        if (hh != null) ids.Add((double)RegisterEntity(hh, opts, "АР_Штриховка"));
                    }
                }

                return new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    ["outers"] = br.Outers.Select(r => (object)FromXYList(r)).ToList(),
                    ["holes"] = br.Holes.Select(r => (object)FromXYList(r)).ToList(),
                    ["area"] = br.TotalArea,
                    ["ids"] = ids
                };
            }

            private object FnIntersectLines(List<object> a)
            {
                XY hit;
                if (PolygonBoolean2D.LineLineIntersection(
                    ToXY(a.ElementAtOrDefault(0)), ToXY(a.ElementAtOrDefault(1)),
                    ToXY(a.ElementAtOrDefault(2)), ToXY(a.ElementAtOrDefault(3)), out hit))
                {
                    return new List<object> { hit.X, hit.Y };
                }
                return null;
            }

            private object FnClipLines(List<object> a)
            {
                var rawSegs = a.ElementAtOrDefault(0) as List<object>;
                var clipPolys = ToPolySet(a.ElementAtOrDefault(1));
                bool keepInside = true;
                Dictionary<string, object> opts = null;
                if (a.Count >= 3)
                {
                    if (a[2] is Dictionary<string, object> o) opts = o;
                    else { keepInside = CadScriptEvaluator.IsTruthy(a[2]); opts = AsOpts(a.ElementAtOrDefault(3)); }
                }
                bool doDraw = GetOptBool(opts, "draw", true);
                var resultSegs = new List<object>();
                if (rawSegs == null) return resultSegs;

                foreach (var item in rawSegs)
                {
                    if (!(item is List<object> seg) || seg.Count < 2) continue;
                    XY p1 = ToXY(seg[0]);
                    XY p2 = ToXY(seg[1]);
                    var clipped = PolygonBoolean2D.ClipSegmentToPolygons(p1, p2, clipPolys, keepInside);
                    foreach (var c in clipped)
                    {
                        if (doDraw)
                            RegisterEntity(new Line(new XYZ(c.Item1.X, c.Item1.Y, 0), new XYZ(c.Item2.X, c.Item2.Y, 0)), opts);
                        resultSegs.Add(new List<object>
                        {
                            new List<object> { c.Item1.X, c.Item1.Y },
                            new List<object> { c.Item2.X, c.Item2.Y }
                        });
                    }
                }
                return resultSegs;
            }

            private object FnRectPoly(List<object> a) =>
                FromXYList(PolygonBoolean2D.RectPoly(
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4), 0.0)));

            private object FnCirclePoly(List<object> a) =>
                FromXYList(PolygonBoolean2D.CirclePoly(
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)),
                    Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2))),
                    (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3), 144)));

            private object FnEllipsePoly(List<object> a) =>
                FromXYList(PolygonBoolean2D.EllipsePoly(
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)),
                    Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2))),
                    Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3))),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4), 0.0),
                    (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(5), 144)));

            private object FnSlotPoly(List<object> a) =>
                FromXYList(PolygonBoolean2D.SlotPoly(
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)),
                    CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)),
                    Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4), 20.0)),
                    (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(5), 72)));

            private object FnSteelProfilePoly(List<object> a)
            {
                string kind = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(0));
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                double h = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3), 200.0);
                double w = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4), h * 0.55);
                double tw = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(5), Math.Max(6.0, h * 0.04));
                double tf = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(6), Math.Max(8.0, h * 0.06));
                return FromXYList(PolygonBoolean2D.SteelProfilePoly(kind, cx, cy, h, w, tw, tf));
            }

            private object FnSteelProfileDraw(List<object> a)
            {
                string kind = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(0));
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                double h = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3), 200.0);
                double w = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4), h * 0.55);
                double tw = (a.Count > 5 && !(a[5] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[5], Math.Max(6.0, h * 0.04)) : Math.Max(6.0, h * 0.04);
                double tf = (a.Count > 6 && !(a[6] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[6], Math.Max(8.0, h * 0.06)) : Math.Max(8.0, h * 0.06);
                var opts = AsOpts(a.FirstOrDefault(x0 => x0 is Dictionary<string, object>));

                if (kind.Equals("box", StringComparison.OrdinalIgnoreCase) || kind.Equals("tube", StringComparison.OrdinalIgnoreCase))
                {
                    var outer = PolygonBoolean2D.RectPoly(cx - w * 0.5, cy - h * 0.5, w, h);
                    var inner = PolygonBoolean2D.RectPoly(cx - w * 0.5 + tw, cy - h * 0.5 + tw, Math.Max(1.0, w - 2 * tw), Math.Max(1.0, h - 2 * tw));
                    var id1 = RegisterEntity(ProceduralGeometry.MakeLwPolyline(outer, true), opts, "КМ_Стержни");
                    var id2 = RegisterEntity(ProceduralGeometry.MakeLwPolyline(inner, true), opts, "КМ_Стержни");
                    string hm = GetOptStr(opts, "hatch", null);
                    if (!string.IsNullOrEmpty(hm))
                    {
                        var hh = PrimitiveBuilder.BuildHatchFromRings(outer, new List<List<XY>> { inner }, hm, GetOptDouble(opts, "hatch_scale", PaperMm));
                        if (hh != null) RegisterEntity(hh, opts, "АР_Штриховка");
                    }
                    return new List<object> { (double)id1, (double)id2 };
                }

                var pts = PolygonBoolean2D.SteelProfilePoly(kind, cx, cy, h, w, tw, tf);
                var pl = ProceduralGeometry.MakeLwPolyline(pts, true);
                int id = RegisterEntity(pl, opts, "КМ_Стержни");
                MaybeAddHatch(pl, opts);
                return (double)id;
            }

            /// <summary>
            /// Draws a mitered thick double-line wall/rib/arch ring along 'pts' of thickness 'thick',
            /// capped cleanly into a closed polygon (for open paths) or outer+inner rings (for closed paths),
            /// with optional GOST material hatch!
            /// </summary>
            private object FnDoubleLine(List<object> a)
            {
                var pts = ToXYList(a.ElementAtOrDefault(0));
                double thick = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1), 200.0));
                bool closed = false;
                Dictionary<string, object> opts = null;
                if (a.Count >= 3)
                {
                    if (a[2] is Dictionary<string, object> o) { opts = o; closed = GetOptBool(o, "closed", false); }
                    else { closed = CadScriptEvaluator.IsTruthy(a[2]); opts = AsOpts(a.ElementAtOrDefault(3)); }
                }
                if (pts.Count < 2 || thick < 1e-5) return new List<object>();

                double half = thick * 0.5;
                var leftPts = ProceduralGeometry.OffsetPolyline(pts, +half, closed);
                var rightPts = ProceduralGeometry.OffsetPolyline(pts, -half, closed);
                var ids = new List<object>();
                string hm = GetOptStr(opts, "hatch", null);
                double hsc = GetOptDouble(opts, "hatch_scale", PaperMm);

                if (!closed)
                {
                    // Stitch left forward + right reversed into 1 watertight closed polygon!
                    var ring = new List<XY>(leftPts.Count + rightPts.Count);
                    ring.AddRange(leftPts);
                    for (int i = rightPts.Count - 1; i >= 0; i--) ring.Add(rightPts[i]);
                    var pl = ProceduralGeometry.MakeLwPolyline(ring, true);
                    ids.Add((double)RegisterEntity(pl, opts));
                    if (!string.IsNullOrEmpty(hm))
                    {
                        var hh = PrimitiveBuilder.BuildHatchFromPolyline(pl, hm, hsc);
                        if (hh != null) ids.Add((double)RegisterEntity(hh, opts, "АР_Штриховка"));
                    }
                }
                else
                {
                    var plL = ProceduralGeometry.MakeLwPolyline(leftPts, true);
                    var plR = ProceduralGeometry.MakeLwPolyline(rightPts, true);
                    ids.Add((double)RegisterEntity(plL, opts));
                    ids.Add((double)RegisterEntity(plR, opts));
                    if (!string.IsNullOrEmpty(hm))
                    {
                        bool lIsOuter = Math.Abs(PolygonBoolean2D.SignedArea(leftPts)) >= Math.Abs(PolygonBoolean2D.SignedArea(rightPts));
                        var hh = PrimitiveBuilder.BuildHatchFromRings(
                            lIsOuter ? leftPts : rightPts,
                            new List<List<XY>> { lIsOuter ? rightPts : leftPts },
                            hm, hsc);
                        if (hh != null) ids.Add((double)RegisterEntity(hh, opts, "АР_Штриховка"));
                    }
                }
                return ids;
            }

            /// <summary>
            /// Architectural helper: draws a uniform row of 'count' window/arch bays spanning [x..x+totalW, y..y+h]
            /// with frames, vertical/horizontal mullions, sill line, and optional semicircular top arches!
            /// </summary>
            private object FnWindowRow(List<object> a)
            {
                double x = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double y = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double totalW = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2), 6000.0));
                double h = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3), 1800.0));
                int count = Math.Max(1, Math.Min(100, (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4), 4)));
                double gap = (a.Count > 5 && !(a[5] is Dictionary<string, object>)) ? Math.Max(0.0, CadScriptEvaluator.ToNumber(a[5], totalW / (count * 4.0))) : totalW / (count * 4.0);
                bool arched = a.Count > 6 && !(a[6] is Dictionary<string, object>) && CadScriptEvaluator.IsTruthy(a[6]);
                var opts = AsOpts(a.FirstOrDefault(x0 => x0 is Dictionary<string, object>));

                double winW = (totalW - gap * (count - 1)) / count;
                if (winW <= 1e-3) return new List<object>();
                double frameT = Math.Min(winW * 0.08, h * 0.06);
                var ids = new List<object>();

                for (int i = 0; i < count; i++)
                {
                    double wx = x + i * (winW + gap);
                    if (arched && h > winW * 0.55)
                    {
                        double r = winW * 0.5;
                        double springY = y + h - r;
                        ids.Add((double)RegisterEntity(new Line(new XYZ(wx, y, 0), new XYZ(wx + winW, y, 0)), opts, "АР_Окна"));
                        ids.Add((double)RegisterEntity(new Line(new XYZ(wx, y, 0), new XYZ(wx, springY, 0)), opts, "АР_Окна"));
                        ids.Add((double)RegisterEntity(new Line(new XYZ(wx + winW, y, 0), new XYZ(wx + winW, springY, 0)), opts, "АР_Окна"));
                        ids.Add((double)RegisterEntity(new Arc { Center = new XYZ(wx + r, springY, 0), Radius = r, StartAngle = 0, EndAngle = Math.PI }, opts, "АР_Окна"));
                        // Center mullion & transom bar
                        ids.Add((double)RegisterEntity(new Line(new XYZ(wx + r, y, 0), new XYZ(wx + r, springY, 0)), opts, "АР_Окна"));
                        ids.Add((double)RegisterEntity(new Line(new XYZ(wx, springY, 0), new XYZ(wx + winW, springY, 0)), opts, "АР_Окна"));
                    }
                    else
                    {
                        // Outer frame + inner sash + center mullion + upper transom + sill
                        ids.Add((double)RegisterEntity(ProceduralGeometry.MakeLwPolyline(PolygonBoolean2D.RectPoly(wx, y, winW, h), true), opts, "АР_Окна"));
                        ids.Add((double)RegisterEntity(ProceduralGeometry.MakeLwPolyline(PolygonBoolean2D.RectPoly(wx + frameT, y + frameT, winW - 2 * frameT, h - 2 * frameT), true), opts, "АР_Окна"));
                        ids.Add((double)RegisterEntity(new Line(new XYZ(wx + winW * 0.5, y + frameT, 0), new XYZ(wx + winW * 0.5, y + h - frameT, 0)), opts, "АР_Окна"));
                        ids.Add((double)RegisterEntity(new Line(new XYZ(wx + frameT, y + h * 0.68, 0), new XYZ(wx + winW - frameT, y + h * 0.68, 0)), opts, "АР_Окна"));
                        ids.Add((double)RegisterEntity(new Line(new XYZ(wx - frameT * 1.2, y - frameT * 0.5, 0), new XYZ(wx + winW + frameT * 1.2, y - frameT * 0.5, 0)), opts, "АР_Окна"));
                    }
                }
                return ids;
            }

            private object FnHatchCircle(List<object> a)
            {
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double r = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)));
                string pat = a.Count > 3 && a[3] != null ? CadScriptEvaluator.ToScriptString(a[3]) : "SOLID";
                double sc = (a.Count > 4 && !(a[4] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[4], PaperMm) : PaperMm;
                var opts = AsOpts(a.Count > 4 && a[4] is Dictionary<string, object> ? a[4] : a.ElementAtOrDefault(5));
                if (r < 1e-9) return -1.0;
                var hh = PrimitiveBuilder.BuildHatchFromRings(PrimitiveBuilder.CircleRing(cx, cy, r), null, pat, sc);
                return (double)RegisterEntity(hh, opts, "АР_Штриховка");
            }

            private object FnSolid(List<object> a)
            {
                XY p1 = ToXY(a.ElementAtOrDefault(0));
                XY p2 = ToXY(a.ElementAtOrDefault(1));
                XY p3 = ToXY(a.ElementAtOrDefault(2));
                bool has4 = a.Count > 3 && a[3] is List<object>;
                XY p4 = has4 ? ToXY(a[3]) : p3;
                var opts = AsOpts(has4 ? a.ElementAtOrDefault(4) : a.ElementAtOrDefault(3));
                var s = new Solid
                {
                    FirstCorner = new XYZ(p1.X, p1.Y, 0),
                    SecondCorner = new XYZ(p2.X, p2.Y, 0),
                    ThirdCorner = new XYZ(p3.X, p3.Y, 0),
                    FourthCorner = new XYZ(p4.X, p4.Y, 0)
                };
                return (double)RegisterEntity(s, opts);
            }

            // ===================== PROCEDURAL OPERATORS =====================

            private object FnBezierPoints(List<object> a)
            {
                int segs = (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4), 24);
                return FromXYList(ProceduralGeometry.SampleCubicBezier(ToXY(a.ElementAtOrDefault(0)), ToXY(a.ElementAtOrDefault(1)), ToXY(a.ElementAtOrDefault(2)), ToXY(a.ElementAtOrDefault(3)), segs));
            }

            private object FnQuadBezierPoints(List<object> a)
            {
                int segs = (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3), 20);
                return FromXYList(ProceduralGeometry.SampleQuadraticBezier(ToXY(a.ElementAtOrDefault(0)), ToXY(a.ElementAtOrDefault(1)), ToXY(a.ElementAtOrDefault(2)), segs));
            }

            private object FnParabolaPoints(List<object> a)
            {
                int segs = (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3), 24);
                return FromXYList(ProceduralGeometry.SampleParabola(ToXY(a.ElementAtOrDefault(0)), ToXY(a.ElementAtOrDefault(1)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)), segs));
            }

            private object FnOffsetPoints(List<object> a)
            {
                var pts = ToXYList(a.ElementAtOrDefault(0));
                double d = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                bool closed = CadScriptEvaluator.IsTruthy(a.ElementAtOrDefault(2));
                return FromXYList(ProceduralGeometry.OffsetPolyline(pts, d, closed));
            }

            private object FnOffset(List<object> a)
            {
                var pts = ToXYList(a.ElementAtOrDefault(0));
                double d = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                bool closed = false;
                Dictionary<string, object> opts = null;
                if (a.Count >= 3)
                {
                    if (a[2] is Dictionary<string, object> o) { opts = o; closed = GetOptBool(o, "closed", false); }
                    else { closed = CadScriptEvaluator.IsTruthy(a[2]); opts = AsOpts(a.ElementAtOrDefault(3)); }
                }
                var off = ProceduralGeometry.OffsetPolyline(pts, d, closed);
                if (off.Count >= 2)
                    RegisterEntity(ProceduralGeometry.MakeLwPolyline(off, closed, GetOptDouble(opts, "width", 0.0)), opts);
                return FromXYList(off);
            }

            /// <summary>(p1, corner, p2, size) instead of (points, size).</summary>
            private static bool IsCornerForm(List<object> a) =>
                a.Count > 3 && a[0] is List<object> p && p.Count == 2 && p[0] is double && a[1] is List<object> && a[2] is List<object>;

            private object FnFillet(List<object> a)
            {
                if (IsCornerForm(a))
                {
                    a = new List<object> { new List<object> { a[0], a[1], a[2] }, a[3], false, OptsIn(a, 4) };
                }
                var pts = ToXYList(a.ElementAtOrDefault(0));
                double r = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                bool closed = false;
                Dictionary<string, object> opts = null;
                if (a.Count >= 3)
                {
                    if (a[2] is Dictionary<string, object> o) { opts = o; closed = GetOptBool(o, "closed", false); }
                    else { closed = CadScriptEvaluator.IsTruthy(a[2]); opts = AsOpts(a.ElementAtOrDefault(3)); }
                }
                var pl = ProceduralGeometry.BuildFilletedPolyline(pts, r, closed, null, GetOptDouble(opts, "width", 0.0));
                if (pl == null) return new List<object>();
                RegisterEntity(pl, opts);
                if (closed) MaybeAddHatch(pl, opts);
                return FromXYList(ProceduralGeometry.SampleLwPolyline(pl, 5.0));
            }

            private object FnChamfer(List<object> a)
            {
                if (IsCornerForm(a))
                {
                    if (a.Count > 4 && a[4] is double d2 && Math.Abs(d2 - CadScriptEvaluator.ToNumber(a[3])) > 1e-9)
                        throw new CadScriptException("cad.chamfer: фаска с разными катетами не поддерживается, постройте её линиями.");
                    a = new List<object> { new List<object> { a[0], a[1], a[2] }, a[3], false, OptsIn(a, 4) };
                }
                var pts = ToXYList(a.ElementAtOrDefault(0));
                double d = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                bool closed = false;
                Dictionary<string, object> opts = null;
                if (a.Count >= 3)
                {
                    if (a[2] is Dictionary<string, object> o) { opts = o; closed = GetOptBool(o, "closed", false); }
                    else { closed = CadScriptEvaluator.IsTruthy(a[2]); opts = AsOpts(a.ElementAtOrDefault(3)); }
                }
                var pl = ProceduralGeometry.BuildChamferedPolyline(pts, d, closed, GetOptDouble(opts, "width", 0.0));
                if (pl == null) return new List<object>();
                RegisterEntity(pl, opts);
                return FromXYList(pl.Vertices.Select(v => v.Location).ToList());
            }

            private object FnCurveLength(List<object> a) =>
                ProceduralGeometry.PolylineLength(ToXYList(a.ElementAtOrDefault(0)), CadScriptEvaluator.IsTruthy(a.ElementAtOrDefault(1)));

            private object FnCurvePoint(List<object> a)
            {
                var pts = ToXYList(a.ElementAtOrDefault(0));
                double d = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                bool closed = CadScriptEvaluator.IsTruthy(a.ElementAtOrDefault(2));
                XY pt, tan, norm;
                ProceduralGeometry.SamplePointAtDistance(pts, d, closed, out pt, out tan, out norm);
                return new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    ["x"] = pt.X,
                    ["y"] = pt.Y,
                    ["tx"] = tan.X,
                    ["ty"] = tan.Y,
                    ["nx"] = norm.X,
                    ["ny"] = norm.Y,
                    ["angleDeg"] = GeometryMath2D.RadToDeg(Math.Atan2(tan.Y, tan.X))
                };
            }

            private object FnDivideCurve(List<object> a)
            {
                var pts = ToXYList(a.ElementAtOrDefault(0));
                int count = Math.Max(1, (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1), 4));
                bool closed = CadScriptEvaluator.IsTruthy(a.ElementAtOrDefault(2));
                return FromXYList(ProceduralGeometry.DividePolyline(pts, count, closed));
            }

            private object FnTruss(List<object> a)
            {
                var topPts = ToXYList(a.ElementAtOrDefault(0));
                var botPts = ToXYList(a.ElementAtOrDefault(1));
                int panels = Math.Max(1, (int)CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2), 6));
                string style = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? CadScriptEvaluator.ToScriptString(a[3]) : "warren";
                var opts = AsOpts(a.Count > 3 && a[3] is Dictionary<string, object> ? a[3] : a.ElementAtOrDefault(4));
                bool drawChords = GetOptBool(opts, "draw_chords", GetOptBool(opts, "chords", true));
                bool drawVerts = GetOptBool(opts, "draw_verticals", GetOptBool(opts, "verticals", true));
                var lyr = GostStandards.EnsureLayer(_doc, GetOptStr(opts, "layer", _currentLayer != "0" ? _currentLayer : "КМ_Стержни"));
                var ents = ProceduralGeometry.BuildTrussLattice(topPts, botPts, panels, style, lyr, lyr, drawChords, drawVerts);
                var ids = new List<object>(ents.Count);
                foreach (var e in ents) ids.Add((double)RegisterEntity(e, opts, lyr.Name));
                return ids;
            }

            private object FnSlopeTicks(List<object> a)
            {
                var topPts = ToXYList(a.ElementAtOrDefault(0));
                var botPts = ToXYList(a.ElementAtOrDefault(1));
                double spacing = (a.Count > 2 && !(a[2] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[2], 2.5 * PaperMm) : 2.5 * PaperMm;
                var opts = AsOpts(a.Count > 2 && a[2] is Dictionary<string, object> ? a[2] : a.ElementAtOrDefault(3));
                var lyr = GostStandards.EnsureLayer(_doc, GetOptStr(opts, "layer", "ГП_Рельеф"));
                var ents = ProceduralGeometry.BuildSlopeHachures(topPts, botPts, spacing, lyr);
                var ids = new List<object>(ents.Count);
                foreach (var e in ents) ids.Add((double)RegisterEntity(e, opts, lyr.Name));
                return ids;
            }

            private object FnStationTicks(List<object> a)
            {
                var cl = ToXYList(a.ElementAtOrDefault(0));
                double step = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1), 50000.0);
                double startM = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2), 0.0);
                double upm = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3), 1000.0);
                var opts = AsOpts(a.ElementAtOrDefault(4));
                var lyr = GostStandards.EnsureLayer(_doc, GetOptStr(opts, "layer", "СПДС_Оси"));
                var ents = ProceduralGeometry.BuildStationTicks(_doc, cl, step, startM, upm, PaperMm, lyr);
                var ids = new List<object>(ents.Count);
                foreach (var e in ents) ids.Add((double)RegisterEntity(e, opts, lyr.Name));
                return ids;
            }

            // ===================== GROUPS, SYMMETRY & ARRAYS =====================

            private List<int> CaptureGroup(object fn)
            {
                var grp = new List<int>();
                _groupStack.Push(grp);
                try { _eval.InvokeCallback(fn, new List<object>()); }
                finally { _groupStack.Pop(); }
                return grp;
            }

            private object FnGroup(List<object> a)
            {
                if (a.Count == 0) return new List<object>();
                return CaptureGroup(a[0]).Select(i => (object)(double)i).ToList();
            }

            private object FnWithMirrorX(List<object> a)
            {
                double x0 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                object fn = a.ElementAtOrDefault(1);
                var orig = CaptureGroup(fn);
                var mirrored = MirrorIndices(orig, new XY(x0, 0), new XY(x0, 1000), keepOriginal: true);
                var all = new List<object>(orig.Count + mirrored.Count);
                foreach (var i in orig) all.Add((double)i);
                foreach (var i in mirrored) all.Add((double)i);
                return all;
            }

            private object FnWithMirrorY(List<object> a)
            {
                double y0 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                object fn = a.ElementAtOrDefault(1);
                var orig = CaptureGroup(fn);
                var mirrored = MirrorIndices(orig, new XY(0, y0), new XY(1000, y0), keepOriginal: true);
                var all = new List<object>(orig.Count + mirrored.Count);
                foreach (var i in orig) all.Add((double)i);
                foreach (var i in mirrored) all.Add((double)i);
                return all;
            }

            /// <summary>The axis as x1, y1, x2, y2 or as two points.</summary>
            private void MirrorAxis(List<object> a, int from, out XY p1, out XY p2, out int next)
            {
                if (IsPointArg(a.ElementAtOrDefault(from)))
                {
                    p1 = ToXY(a[from]); p2 = ToXY(a.ElementAtOrDefault(from + 1)); next = from + 2;
                }
                else
                {
                    double N(int i) => CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(from + i));
                    p1 = new XY(N(0), N(1)); p2 = new XY(N(2), N(3)); next = from + 4;
                }
                if (GeometryMath2D.Distance(p1, p2) < 1e-9)
                    throw new CadScriptException("Ось отражения задана двумя одинаковыми точками.");
            }

            private object FnWithMirror(List<object> a)
            {
                MirrorAxis(a, 0, out XY p1, out XY p2, out int next);
                object fn = a.ElementAtOrDefault(next);
                var orig = CaptureGroup(fn);
                var mirrored = MirrorIndices(orig, p1, p2, keepOriginal: true);
                var all = new List<object>(orig.Count + mirrored.Count);
                foreach (var i in orig) all.Add((double)i);
                foreach (var i in mirrored) all.Add((double)i);
                return all;
            }

            private object FnMirrorX(List<object> a)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                double x0 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                bool keep = a.Count < 3 || CadScriptEvaluator.IsTruthy(a[2]);
                return MirrorIndices(ids, new XY(x0, 0), new XY(x0, 1000), keep).Select(i => (object)(double)i).ToList();
            }

            private object FnMirrorY(List<object> a)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                double y0 = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                bool keep = a.Count < 3 || CadScriptEvaluator.IsTruthy(a[2]);
                return MirrorIndices(ids, new XY(0, y0), new XY(1000, y0), keep).Select(i => (object)(double)i).ToList();
            }

            private object FnMirror(List<object> a)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                MirrorAxis(a, 1, out XY p1, out XY p2, out int next);
                bool keep = a.Count <= next || CadScriptEvaluator.IsTruthy(a[next]);
                return MirrorIndices(ids, p1, p2, keep).Select(i => (object)(double)i).ToList();
            }

            private List<int> MirrorIndices(List<int> ids, XY p1, XY p2, bool keepOriginal)
            {
                var res = new List<int>();
                foreach (int idx in ids)
                {
                    if (idx < 0 || idx >= _registry.Count) continue;
                    var ent = _registry[idx];
                    if (!ProceduralGeometry.CanMirrorEntity2D(ent))
                    {
                        Warn($"Отражение: объект {ent.GetType().Name} не отражается и пропущен.");
                        continue;
                    }
                    if (keepOriginal)
                    {
                        var clone = CopyOf(ent, out int cloneId);
                        if (clone == null) continue;
                        ProceduralGeometry.MirrorEntity2D(clone, p1, p2);
                        res.Add(cloneId);
                    }
                    else
                    {
                        ProceduralGeometry.MirrorEntity2D(ent, p1, p2);
                        _result.EntitiesModified++;
                        res.Add(idx);
                    }
                }
                return res;
            }

            private object FnTranslate(List<object> a) =>
                FnTranslateImpl(a, forceCopy: a.Count >= 4 && CadScriptEvaluator.IsTruthy(a[3]));

            private object FnTranslateImpl(List<object> a, bool forceCopy)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                double dx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double dy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                var res = new List<object>();
                foreach (int idx in ids)
                {
                    if (idx < 0 || idx >= _registry.Count) continue;
                    if (forceCopy)
                    {
                        var cl = CopyOf(_registry[idx], out int copyId);
                        if (cl == null) continue;
                        ProceduralGeometry.TranslateEntity2D(cl, dx, dy);
                        res.Add((double)copyId);
                    }
                    else
                    {
                        ProceduralGeometry.TranslateEntity2D(_registry[idx], dx, dy);
                        _result.EntitiesModified++;
                        res.Add((double)idx);
                    }
                }
                return res;
            }

            private object FnRotate(List<object> a)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                double angDeg = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                bool copy = a.Count >= 5 && CadScriptEvaluator.IsTruthy(a[4]);
                var res = new List<object>();
                foreach (int idx in ids)
                {
                    if (idx < 0 || idx >= _registry.Count) continue;
                    if (copy)
                    {
                        var cl = CopyOf(_registry[idx], out int copyId);
                        if (cl == null) continue;
                        ProceduralGeometry.RotateEntity2D(cl, cx, cy, angDeg);
                        res.Add((double)copyId);
                    }
                    else
                    {
                        ProceduralGeometry.RotateEntity2D(_registry[idx], cx, cy, angDeg);
                        _result.EntitiesModified++;
                        res.Add((double)idx);
                    }
                }
                return res;
            }

            private object FnScaleEnt(List<object> a)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                double fx = 1.0, fy = 1.0;
                bool copy = false;
                var arg3 = a.ElementAtOrDefault(3);
                if (arg3 is List<object> sList && sList.Count >= 2)
                {
                    fx = CadScriptEvaluator.ToNumber(sList[0], 1.0);
                    fy = CadScriptEvaluator.ToNumber(sList[1], fx);
                    copy = a.Count >= 5 && CadScriptEvaluator.IsTruthy(a[4]);
                }
                else if (arg3 is Dictionary<string, object> sDict)
                {
                    object vx = sDict.ContainsKey("x") ? sDict["x"]
                        : (sDict.ContainsKey("sx") ? sDict["sx"]
                        : (sDict.ContainsKey("x_scale") ? sDict["x_scale"]
                        : (sDict.ContainsKey("scale_x") ? sDict["scale_x"]
                        : (sDict.ContainsKey("xscale") ? sDict["xscale"] : null))));
                    object vy = sDict.ContainsKey("y") ? sDict["y"]
                        : (sDict.ContainsKey("sy") ? sDict["sy"]
                        : (sDict.ContainsKey("y_scale") ? sDict["y_scale"]
                        : (sDict.ContainsKey("scale_y") ? sDict["scale_y"]
                        : (sDict.ContainsKey("yscale") ? sDict["yscale"] : null))));
                    fx = vx != null ? CadScriptEvaluator.ToNumber(vx, 1.0) : 1.0;
                    fy = vy != null ? CadScriptEvaluator.ToNumber(vy, fx) : fx;
                    copy = a.Count >= 5 && CadScriptEvaluator.IsTruthy(a[4]);
                }
                else if (a.Count >= 5 && (a[4] is double || a[4] is int || a[4] is long))
                {
                    fx = CadScriptEvaluator.ToNumber(arg3, 1.0);
                    fy = CadScriptEvaluator.ToNumber(a[4], fx);
                    copy = a.Count >= 6 && CadScriptEvaluator.IsTruthy(a[5]);
                }
                else
                {
                    fx = fy = CadScriptEvaluator.ToNumber(arg3, 1.0);
                    copy = a.Count >= 5 && CadScriptEvaluator.IsTruthy(a[4]);
                }
                var res = new List<object>();
                foreach (int idx in ids)
                {
                    if (idx < 0 || idx >= _registry.Count) continue;
                    if (copy)
                    {
                        var cl = CopyOf(_registry[idx], out int copyId);
                        if (cl == null) continue;
                        ProceduralGeometry.ScaleEntity2D(cl, cx, cy, fx, fy);
                        res.Add((double)copyId);
                    }
                    else
                    {
                        ProceduralGeometry.ScaleEntity2D(_registry[idx], cx, cy, fx, fy);
                        _result.EntitiesModified++;
                        res.Add((double)idx);
                    }
                }
                return res;
            }

            private object FnArrayLinear(List<object> a)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                int count = CopyCount("arrayLinear", a[1], 500, Warn);
                double dx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                double dy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                if (count > 1 && dx == 0 && dy == 0)
                    throw new CadScriptException("cad.arrayLinear: шаг 0, все копии легли бы на исходный объект.");
                var res = new List<object>();
                for (int i = 1; i < count; i++)
                {
                    foreach (int idx in ids)
                    {
                        if (idx < 0 || idx >= _registry.Count) continue;
                        var cl = CopyOf(_registry[idx], out int copyId);
                        if (cl == null) continue;
                        ProceduralGeometry.TranslateEntity2D(cl, dx * i, dy * i);
                        res.Add((double)copyId);
                    }
                }
                return res;
            }

            private object FnArrayGrid(List<object> a)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                int cols = CopyCount("arrayGrid", a[1], 200, Warn);
                int rows = CopyCount("arrayGrid", a[2], 200, Warn);
                double dx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                double dy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(4));
                var res = new List<object>();
                for (int r = 0; r < rows; r++)
                {
                    for (int c = 0; c < cols; c++)
                    {
                        if (r == 0 && c == 0) continue;
                        foreach (int idx in ids)
                        {
                            if (idx < 0 || idx >= _registry.Count) continue;
                            var cl = CopyOf(_registry[idx], out int copyId);
                            if (cl == null) continue;
                            ProceduralGeometry.TranslateEntity2D(cl, c * dx, r * dy);
                            res.Add((double)copyId);
                        }
                    }
                }
                return res;
            }

            private object FnArrayPolar(List<object> a)
            {
                var ids = ExtractEntityIndices(a.ElementAtOrDefault(0));
                int count = CopyCount("arrayPolar", a[1], 360, Warn);
                double cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                double cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                double totalDeg = a.Count > 4 && a[4] != null ? CadScriptEvaluator.ToNumber(a[4], 360.0) : 360.0;
                bool rotItems = a.Count < 6 || CadScriptEvaluator.IsTruthy(a[5]);
                double stepDeg = (Math.Abs(totalDeg - 360.0) < 1e-3) ? (360.0 / count) : (count > 1 ? totalDeg / (count - 1) : 0.0);

                var res = new List<object>();
                for (int i = 1; i < count; i++)
                {
                    double angDeg = stepDeg * i;
                    foreach (int idx in ids)
                    {
                        if (idx < 0 || idx >= _registry.Count) continue;
                        var cl = CopyOf(_registry[idx], out int copyId);
                        if (cl == null) continue;
                        if (rotItems)
                        {
                            ProceduralGeometry.RotateEntity2D(cl, cx, cy, angDeg);
                        }
                        else
                        {
                            var b = GeometryMath2D.ComputeEntityBounds(cl, Xform2D.Identity);
                            if (b.IsValid)
                            {
                                double ox = b.Center.X - cx, oy = b.Center.Y - cy;
                                double rad = GeometryMath2D.DegToRad(angDeg);
                                double nx = ox * Math.Cos(rad) - oy * Math.Sin(rad);
                                double ny = ox * Math.Sin(rad) + oy * Math.Cos(rad);
                                ProceduralGeometry.TranslateEntity2D(cl, nx - ox, ny - oy);
                            }
                        }
                        res.Add((double)copyId);
                    }
                }
                return res;
            }

            // ===================== BLOCKS & SYMBOLS =====================

            private object FnBlockDef(List<object> a)
            {
                string name = a.Count > 0 ? CadScriptEvaluator.ToScriptString(a[0]).Trim() : "";
                object fn = a.ElementAtOrDefault(1);
                if (string.IsNullOrEmpty(name) || fn == null) return null;

                var existing = _doc.BlockRecords.FirstOrDefault(b => b.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                if (existing != null)
                {
                    Warn($"cad.blockDef: блок '{name}' уже есть в чертеже, использовано прежнее определение. Для нового содержимого возьмите другое имя или cad.editBlock.");
                    return name;
                }

                var blk = new BlockRecord(name);
                _doc.BlockRecords.Add(blk);
                _ownBlocks.Add(name);
                var prevTarget = _targetBlock;
                var prevLayer = _currentLayer;
                _targetBlock = blk;
                _currentLayer = "0";
                try
                {
                    _eval.InvokeCallback(fn, new List<object>());
                }
                finally
                {
                    _targetBlock = prevTarget;
                    _currentLayer = prevLayer;
                }
                return name;
            }

            private object FnInsertImpl(List<object> a, bool isGostSymbolHint)
            {
                string name = a.Count > 0 ? CadScriptEvaluator.ToScriptString(a[0]).Trim() : "";
                double x = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double y = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                if (name.Equals(_targetBlock.Name, StringComparison.OrdinalIgnoreCase))
                    throw new CadScriptException($"cad.insert: блок '{name}' не может содержать сам себя.");

                // insert(name, x, y, {scale, rotation, attributes, layer})
                if (a.ElementAtOrDefault(3) is Dictionary<string, object> io &&
                    new[] { "scale", "rotation", "rotation_deg", "angle", "attributes", "attrs", "layer", "color" }.Any(io.ContainsKey))
                {
                    object Of(params string[] keys) => keys.Where(k => io.ContainsKey(k) && io[k] != null).Select(k => io[k]).FirstOrDefault();
                    a = new List<object>
                    {
                        a[0], a[1], a[2], Of("scale"),
                        a.ElementAtOrDefault(4) ?? Of("rotation", "rotation_deg", "angle"),
                        a.ElementAtOrDefault(5) ?? Of("attributes", "attrs"), io
                    };
                }

                // Custom blocks (defined via blockDef/blocks[]) are already in model units -> default scale 1.0;
                // Built-in normalized GOST UGO symbols (EOM_*, OV_*, AR_*, SPDS_*) -> default scale PaperMm!
                bool isExistingCustomBlock = !isGostSymbolHint && (_ownBlocks.Contains(name) || !GostSymbols.IsSymbolName(name)) &&
                    _doc.BlockRecords.Any(b => b.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                double defaultSc = isExistingCustomBlock ? 1.0 : PaperMm;

                double sx = defaultSc;
                double sy = defaultSc;
                if (a.Count > 3 && a[3] != null)
                {
                    if (a[3] is List<object> sList && sList.Count >= 2)
                    {
                        sx = CadScriptEvaluator.ToNumber(sList[0], defaultSc);
                        sy = CadScriptEvaluator.ToNumber(sList[1], sx);
                    }
                    else if (a[3] is Dictionary<string, object> sDict)
                    {
                        object vx = sDict.ContainsKey("x") ? sDict["x"]
                            : (sDict.ContainsKey("sx") ? sDict["sx"]
                            : (sDict.ContainsKey("x_scale") ? sDict["x_scale"]
                            : (sDict.ContainsKey("scale_x") ? sDict["scale_x"]
                            : (sDict.ContainsKey("xscale") ? sDict["xscale"] : null))));
                        object vy = sDict.ContainsKey("y") ? sDict["y"]
                            : (sDict.ContainsKey("sy") ? sDict["sy"]
                            : (sDict.ContainsKey("y_scale") ? sDict["y_scale"]
                            : (sDict.ContainsKey("scale_y") ? sDict["scale_y"]
                            : (sDict.ContainsKey("yscale") ? sDict["yscale"] : null))));
                        sx = vx != null ? CadScriptEvaluator.ToNumber(vx, defaultSc) : defaultSc;
                        sy = vy != null ? CadScriptEvaluator.ToNumber(vy, sx) : sx;
                    }
                    else
                    {
                        sx = sy = CadScriptEvaluator.ToNumber(a[3], defaultSc);
                    }
                }
                double rotDeg = a.Count > 4 && a[4] != null ? CadScriptEvaluator.ToNumber(a[4], 0.0) : 0.0;
                var attrsDict = a.ElementAtOrDefault(5) as Dictionary<string, object>;
                var opts = AsOpts(a.ElementAtOrDefault(6));

                // If caller passed `{ layer: ... }` as 6th arg without separate attrs, recognize opts keys
                if (opts == null && attrsDict != null &&
                    (attrsDict.ContainsKey("layer") || attrsDict.ContainsKey("color") || attrsDict.ContainsKey("linetype") ||
                     attrsDict.ContainsKey("xScale") || attrsDict.ContainsKey("yScale") ||
                     attrsDict.ContainsKey("x_scale") || attrsDict.ContainsKey("y_scale") ||
                     attrsDict.ContainsKey("scaleX") || attrsDict.ContainsKey("scaleY") ||
                     attrsDict.ContainsKey("scale_x") || attrsDict.ContainsKey("scale_y") ||
                     attrsDict.ContainsKey("xscale") || attrsDict.ContainsKey("yscale")))
                {
                    opts = attrsDict;
                    attrsDict = null;
                }
                if (opts != null)
                {
                    foreach (var k in new[] { "xScale", "x_scale", "scaleX", "scale_x", "xscale", "sx" })
                        if (opts.TryGetValue(k, out var ovx) && ovx != null) { sx = CadScriptEvaluator.ToNumber(ovx, sx); break; }
                    foreach (var k in new[] { "yScale", "y_scale", "scaleY", "scale_y", "yscale", "sy" })
                        if (opts.TryGetValue(k, out var ovy) && ovy != null) { sy = CadScriptEvaluator.ToNumber(ovy, sy); break; }
                }

                var spec = new JObject
                {
                    ["block"] = name,
                    ["pos"] = new JArray(x, y),
                    ["scale"] = sx,
                    ["x_scale"] = sx,
                    ["y_scale"] = sy,
                    ["rotation_deg"] = rotDeg,
                    ["layer"] = GetOptStr(opts, "layer", _currentLayer)
                };
                if (attrsDict != null && attrsDict.Count > 0)
                {
                    var jo = new JObject();
                    foreach (var kv in attrsDict) jo[kv.Key] = CadScriptEvaluator.ToScriptString(kv.Value);
                    spec["attributes"] = jo;
                }
                var ins = PrimitiveBuilder.BuildInsert(_doc, spec, PaperMm, _warnings);
                return (double)RegisterEntity(ins, opts);
            }

            private object FnListBlocks(List<object> a)
            {
                return _doc.BlockRecords
                    .Where(b => b != null && !string.IsNullOrEmpty(b.Name) && !b.Name.StartsWith("*", StringComparison.Ordinal))
                    .Select(b => (object)b.Name)
                    .ToList();
            }

            private object FnBlockEntities(List<object> a)
            {
                string name = a.Count > 0 ? CadScriptEvaluator.ToScriptString(a[0]).Trim() : "";
                if (string.IsNullOrEmpty(name)) return new List<object>();
                var blk = _doc.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                if (blk == null) return new List<object>();

                var results = new List<object>();
                foreach (var ent in blk.Entities.ToList())
                {
                    if (ent == null) continue;
                    int id = EnsureExistingRegistered(ent);
                    var eb = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                    var info = new Dictionary<string, object>(StringComparer.Ordinal)
                    {
                        ["id"] = (double)id,
                        ["handle"] = DwgHelpers.FormatHandle(ent.Handle),
                        ["type"] = ent.GetType().Name,
                        ["layer"] = ent.Layer?.Name ?? "0",
                        ["minX"] = eb.IsValid ? eb.MinX : 0.0,
                        ["minY"] = eb.IsValid ? eb.MinY : 0.0,
                        ["maxX"] = eb.IsValid ? eb.MaxX : 0.0,
                        ["maxY"] = eb.IsValid ? eb.MaxY : 0.0,
                        ["cx"] = eb.IsValid ? eb.Center.X : 0.0,
                        ["cy"] = eb.IsValid ? eb.Center.Y : 0.0,
                        ["width"] = eb.IsValid ? eb.Width : 0.0,
                        ["height"] = eb.IsValid ? eb.Height : 0.0,
                        ["text"] = ExtractPlainText(ent)
                    };
                    if (ent is Insert ins) info["block"] = ins.Block?.Name ?? "";
                    results.Add(info);
                }
                return results;
            }

            private object FnEditBlock(List<object> a)
            {
                string name = a.Count > 0 ? CadScriptEvaluator.ToScriptString(a[0]).Trim() : "";
                object fn = a.ElementAtOrDefault(1);
                if (string.IsNullOrEmpty(name) || fn == null) return false;

                var blk = _doc.BlockRecords.FirstOrDefault(b => b != null && b.Name.Equals(name, StringComparison.OrdinalIgnoreCase));
                if (blk == null)
                    throw new CadScriptException($"editBlock: блок '{name}' не найден в чертеже.");
                if (blk.Name.StartsWith("*", StringComparison.Ordinal))
                    throw new CadScriptException($"editBlock: системный блок '{name}' нельзя редактировать напрямую.");

                var prevTarget = _targetBlock;
                var prevLayer = _currentLayer;
                int beforeCount = blk.Entities.Count;
                _targetBlock = blk;
                _currentLayer = "0";
                try
                {
                    _eval.InvokeCallback(fn, new List<object>());
                }
                finally
                {
                    _targetBlock = prevTarget;
                    _currentLayer = prevLayer;
                }
                _result.EntitiesModified++;
                return true;
            }

            private object FnCloneBlock(List<object> a)
            {
                var ents = ResolveScriptTargets(a.ElementAtOrDefault(0));
                var ins = ents.OfType<Insert>().FirstOrDefault();
                if (ins == null || ins.Block == null)
                    throw new CadScriptException("cloneBlock: укажите id или #HANDLE существующей вставки блока (Insert).");

                string baseName = a.Count > 1 && a[1] != null
                    ? CadScriptEvaluator.ToScriptString(a[1]).Trim()
                    : (ins.Block.Name + "_edited");
                if (string.IsNullOrEmpty(baseName)) baseName = "Block_edited";

                string newName = baseName;
                int suffix = 2;
                while (_doc.BlockRecords.Any(b => b != null && b.Name.Equals(newName, StringComparison.OrdinalIgnoreCase)))
                {
                    newName = $"{baseName}_{suffix++}";
                }

                var clonedBlk = new BlockRecord(newName);
                foreach (var child in ins.Block.Entities)
                {
                    if (child == null) continue;
                    if (child.Clone() is Entity cl)
                        clonedBlk.Entities.Add(cl);
                }
                _doc.BlockRecords.Add(clonedBlk);

                // ACadSharp's Insert.Block is read-only: replace the insert in-place preserving all transforms & traits
                var newIns = new Insert(clonedBlk)
                {
                    InsertPoint = ins.InsertPoint,
                    XScale = ins.XScale,
                    YScale = ins.YScale,
                    ZScale = ins.ZScale,
                    Rotation = ins.Rotation,
                    Layer = ins.Layer ?? _doc.Layers["0"],
                    Color = ins.Color,
                    LineType = ins.LineType,
                    LineWeight = ins.LineWeight,
                    LineTypeScale = ins.LineTypeScale
                };
                if (ins.Attributes != null)
                {
                    foreach (var att in ins.Attributes)
                    {
                        if (att != null && att.Clone() is AttributeEntity clAtt)
                            newIns.Attributes.Add(clAtt);
                    }
                }
                _targetBlock.Entities.Remove(ins);
                _targetBlock.Entities.Add(newIns);
                if (_entityToIdx.TryGetValue(ins, out int oldIdx))
                {
                    _registry[oldIdx] = newIns;
                    _entityToIdx.Remove(ins);
                    _entityToIdx[newIns] = oldIdx;
                }
                else
                {
                    EnsureExistingRegistered(newIns);
                }
                _result.EntitiesModified++;
                return newName;
            }

            private object FnExplode(List<object> a)
            {
                var ents = ResolveScriptTargets(a.ElementAtOrDefault(0));
                var opts = AsOpts(a.ElementAtOrDefault(1));
                bool keepSource = GetOptBool(opts, "keep_source", false);
                bool recursive = GetOptBool(opts, "recursive", false);
                var createdIds = new List<object>();

                void ExplodeOne(Insert ins, int depth)
                {
                    if (ins?.Block?.Entities == null || depth > 3) return;
                    double sx = Math.Abs(ins.XScale) > 1e-6 ? ins.XScale : 1.0;
                    double sy = Math.Abs(ins.YScale) > 1e-6 ? ins.YScale : 1.0;
                    double rotDeg = GeometryMath2D.RadToDeg(ins.Rotation);
                    double tx = ins.InsertPoint.X;
                    double ty = ins.InsertPoint.Y;
                    var insLayer = ins.Layer ?? _doc.Layers["0"];
                    var insColor = ins.Color;

                    foreach (var child in ins.Block.Entities.ToList())
                    {
                        if (child == null) continue;
                        if (!(child.Clone() is Entity cl)) continue;

                        // AutoCAD block inheritance: entities on layer "0" inherit Insert layer; ByBlock color inherits Insert color
                        if (cl.Layer == null || cl.Layer.Name.Equals("0", StringComparison.OrdinalIgnoreCase))
                            cl.Layer = insLayer;
                        if (cl.Color.IsByBlock)
                            cl.Color = insColor;

                        if (sx < 0) ProceduralGeometry.MirrorEntity2D(cl, new XY(0, 0), new XY(0, 1));
                        if (sy < 0) ProceduralGeometry.MirrorEntity2D(cl, new XY(0, 0), new XY(1, 0));

                        double asx = Math.Abs(sx), asy = Math.Abs(sy);
                        if (Math.Abs(asx - asy) <= 1e-4)
                        {
                            if (Math.Abs(asx - 1.0) > 1e-6)
                                ProceduralGeometry.ScaleEntity2D(cl, 0, 0, asx);
                        }
                        else
                        {
                            if (cl is Line ln)
                            {
                                ln.StartPoint = new XYZ(ln.StartPoint.X * asx, ln.StartPoint.Y * asy, ln.StartPoint.Z);
                                ln.EndPoint = new XYZ(ln.EndPoint.X * asx, ln.EndPoint.Y * asy, ln.EndPoint.Z);
                            }
                            else if (cl is LwPolyline pl && pl.Vertices != null)
                            {
                                foreach (var v in pl.Vertices)
                                    v.Location = new XY(v.Location.X * asx, v.Location.Y * asy);
                            }
                            else
                            {
                                ProceduralGeometry.ScaleEntity2D(cl, 0, 0, Math.Sqrt(asx * asy));
                            }
                        }

                        if (Math.Abs(rotDeg) > 1e-6)
                            ProceduralGeometry.RotateEntity2D(cl, 0, 0, rotDeg);
                        if (Math.Abs(tx) > 1e-9 || Math.Abs(ty) > 1e-9)
                            ProceduralGeometry.TranslateEntity2D(cl, tx, ty);

                        if (recursive && cl is Insert nestedIns && depth < 3)
                        {
                            ExplodeOne(nestedIns, depth + 1);
                            continue;
                        }

                        int newId = RegisterClonedEntity(cl);
                        if (newId >= 0) createdIds.Add((double)newId);
                    }
                }

                foreach (var ins in ents.OfType<Insert>().Distinct().ToList())
                {
                    ExplodeOne(ins, 0);
                    if (!keepSource && _targetBlock.Entities.Remove(ins))
                        _result.EntitiesRemoved++;
                }
                return createdIds;
            }

            // ===================== ANNOTATIONS, DIMENSIONS & TABLES =====================

            private object FnText(List<object> a)
            {
                double x = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double y = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                string txt = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(2));
                var opts = AsOpts(a.Count > 3 && a[3] is Dictionary<string, object> ? a[3] : a.ElementAtOrDefault(4));

                var spec = new JObject
                {
                    ["pos"] = new JArray(x, y),
                    ["text"] = txt,
                    ["align"] = GetOptStr(opts, "align", "left"),
                    ["rotation_deg"] = GetOptDouble(opts, "rotation_deg", GetOptDouble(opts, "angle_deg", 0.0))
                };
                if (a.Count > 3 && !(a[3] is Dictionary<string, object>))
                    spec["height"] = CadScriptEvaluator.ToNumber(a[3], 2.5 * PaperMm);
                var te = PrimitiveBuilder.BuildTextEntity(_doc, spec, _effScale,
                    _targetBlock.Name.StartsWith("*Paper_Space", StringComparison.OrdinalIgnoreCase));
                return (double)RegisterEntity(te, opts, "СПДС_Текст");
            }

            private object FnMText(List<object> a)
            {
                double x = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double y = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                string txt = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(2));
                double w = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[3], 0.0) : 0.0;
                var opts = AsOpts(a.FirstOrDefault(x0 => x0 is Dictionary<string, object>));

                var spec = new JObject
                {
                    ["pos"] = new JArray(x, y),
                    ["text"] = txt,
                    ["width"] = w,
                    ["align"] = GetOptStr(opts, "align", GetOptStr(opts, "anchor", "top_left")),
                    ["background_mask"] = GetOptBool(opts, "background_mask", false)
                };
                if (a.Count > 4 && !(a[4] is Dictionary<string, object>))
                    spec["height"] = CadScriptEvaluator.ToNumber(a[4], 2.5 * PaperMm);
                var mt = PrimitiveBuilder.BuildMTextEntity(_doc, spec, _effScale,
                    _targetBlock.Name.StartsWith("*Paper_Space", StringComparison.OrdinalIgnoreCase));
                return (double)RegisterEntity(mt, opts, "СПДС_Текст");
            }

            private object FnDim(List<object> a) => BuildDimHelper(a, "linear");
            private object FnDimAligned(List<object> a) => BuildDimHelper(a, "aligned");

            private object BuildDimHelper(List<object> a, string defaultKind)
            {
                XY p1, p2;
                double offset;
                Dictionary<string, object> opts = null;
                if (a.Count >= 2 && a[0] is List<object> && a[1] is List<object>)
                {
                    p1 = ToXY(a[0]); p2 = ToXY(a[1]);
                    offset = (a.Count > 2 && !(a[2] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[2], 8.0 * PaperMm) : 8.0 * PaperMm;
                    opts = AsOpts(a.Count > 2 && a[2] is Dictionary<string, object> ? a[2] : a.ElementAtOrDefault(3));
                }
                else
                {
                    p1 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)));
                    p2 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)));
                    offset = (a.Count > 4 && !(a[4] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[4], 8.0 * PaperMm) : 8.0 * PaperMm;
                    opts = AsOpts(a.Count > 4 && a[4] is Dictionary<string, object> ? a[4] : a.ElementAtOrDefault(5));
                }

                var spec = new JObject
                {
                    ["kind"] = GetOptStr(opts, "kind", defaultKind),
                    ["p1"] = new JArray(p1.X, p1.Y),
                    ["p2"] = new JArray(p2.X, p2.Y),
                    ["offset"] = offset
                };
                string ov = GetOptStr(opts, "text", GetOptStr(opts, "text_override", null));
                if (!string.IsNullOrEmpty(ov)) spec["text_override"] = ov;
                string pre = GetOptStr(opts, "prefix", null);
                if (!string.IsNullOrEmpty(pre)) spec["prefix"] = pre;
                string suf = GetOptStr(opts, "suffix", null);
                if (!string.IsNullOrEmpty(suf)) spec["suffix"] = suf;

                var dim = PrimitiveBuilder.BuildDimension(_doc, spec, _effScale);
                return (double)RegisterEntity(dim, opts, "СПДС_Размеры");
            }

            private object FnDimRadius(List<object> a)
            {
                double cx, cy, r, angDeg = 45.0;
                Dictionary<string, object> opts = null;
                if (a.Count >= 2 && a[0] is List<object> && a[1] is List<object>)
                {
                    // 2-point form: dimRadius([cx, cy], [px, py], opts?)
                    var cPt = ToXY(a[0]);
                    var pPt = ToXY(a[1]);
                    cx = cPt.X; cy = cPt.Y;
                    r = Math.Sqrt((pPt.X - cx) * (pPt.X - cx) + (pPt.Y - cy) * (pPt.Y - cy));
                    angDeg = Math.Atan2(pPt.Y - cy, pPt.X - cx) * 180.0 / Math.PI;
                    opts = AsOpts(a.ElementAtOrDefault(2));
                }
                else if (a.Count >= 2 && a[0] is List<object>)
                {
                    // Point + radius form: dimRadius([cx, cy], r, angDeg?, opts?)
                    var cPt = ToXY(a[0]);
                    cx = cPt.X; cy = cPt.Y;
                    r = Math.Abs(CadScriptEvaluator.ToNumber(a[1]));
                    angDeg = (a.Count > 2 && !(a[2] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[2], 45.0) : 45.0;
                    opts = AsOpts(a.Count > 2 && a[2] is Dictionary<string, object> ? a[2] : a.ElementAtOrDefault(3));
                }
                else
                {
                    // Scalar form: dimRadius(cx, cy, r, angDeg?, opts?)
                    cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                    cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                    r = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)));
                    angDeg = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[3], 45.0) : 45.0;
                    opts = AsOpts(a.Count > 3 && a[3] is Dictionary<string, object> ? a[3] : a.ElementAtOrDefault(4));
                }
                var spec = new JObject
                {
                    ["kind"] = "radius",
                    ["center"] = new JArray(cx, cy),
                    ["radius"] = r,
                    ["angle_deg"] = angDeg
                };
                string ov = GetOptStr(opts, "text", GetOptStr(opts, "text_override", null));
                if (!string.IsNullOrEmpty(ov)) spec["text_override"] = ov;
                string pre = GetOptStr(opts, "prefix", null);
                if (!string.IsNullOrEmpty(pre)) spec["prefix"] = pre;
                string suf = GetOptStr(opts, "suffix", null);
                if (!string.IsNullOrEmpty(suf)) spec["suffix"] = suf;
                var dim = PrimitiveBuilder.BuildDimension(_doc, spec, _effScale);
                return (double)RegisterEntity(dim, opts, "СПДС_Размеры");
            }

            private object FnDimDiameter(List<object> a)
            {
                double cx, cy, d, angDeg = 45.0;
                Dictionary<string, object> opts = null;
                if (a.Count >= 2 && a[0] is List<object> && a[1] is List<object>)
                {
                    // 2-point opposite-chord form: dimDiameter([p1x, p1y], [p2x, p2y], opts?)
                    var p1 = ToXY(a[0]);
                    var p2 = ToXY(a[1]);
                    cx = 0.5 * (p1.X + p2.X);
                    cy = 0.5 * (p1.Y + p2.Y);
                    d = Math.Sqrt((p2.X - p1.X) * (p2.X - p1.X) + (p2.Y - p1.Y) * (p2.Y - p1.Y));
                    angDeg = Math.Atan2(p2.Y - p1.Y, p2.X - p1.X) * 180.0 / Math.PI;
                    opts = AsOpts(a.ElementAtOrDefault(2));
                }
                else if (a.Count >= 2 && a[0] is List<object>)
                {
                    // Point + diameter form: dimDiameter([cx, cy], d, angDeg?, opts?)
                    var cPt = ToXY(a[0]);
                    cx = cPt.X; cy = cPt.Y;
                    d = Math.Abs(CadScriptEvaluator.ToNumber(a[1]));
                    angDeg = (a.Count > 2 && !(a[2] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[2], 45.0) : 45.0;
                    opts = AsOpts(a.Count > 2 && a[2] is Dictionary<string, object> ? a[2] : a.ElementAtOrDefault(3));
                }
                else
                {
                    // Scalar form: dimDiameter(cx, cy, d, angDeg?, opts?)
                    cx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                    cy = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                    d = Math.Abs(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)));
                    angDeg = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[3], 45.0) : 45.0;
                    opts = AsOpts(a.Count > 3 && a[3] is Dictionary<string, object> ? a[3] : a.ElementAtOrDefault(4));
                }
                var spec = new JObject
                {
                    ["kind"] = "diameter",
                    ["center"] = new JArray(cx, cy),
                    ["diameter"] = d,
                    ["angle_deg"] = angDeg
                };
                string ov = GetOptStr(opts, "text", GetOptStr(opts, "text_override", null));
                if (!string.IsNullOrEmpty(ov)) spec["text_override"] = ov;
                string pre = GetOptStr(opts, "prefix", null);
                if (!string.IsNullOrEmpty(pre)) spec["prefix"] = pre;
                string suf = GetOptStr(opts, "suffix", null);
                if (!string.IsNullOrEmpty(suf)) spec["suffix"] = suf;
                var dim = PrimitiveBuilder.BuildDimension(_doc, spec, _effScale);
                return (double)RegisterEntity(dim, opts, "СПДС_Размеры");
            }

            private object FnDimChain(List<object> a)
            {
                var pts = ToXYList(a.ElementAtOrDefault(0));
                double offset = (a.Count > 1 && !(a[1] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[1], 8.0 * PaperMm) : 8.0 * PaperMm;
                bool vertical = a.Count > 2 && !(a[2] is Dictionary<string, object>) && CadScriptEvaluator.IsTruthy(a[2]);
                var opts = AsOpts(a.FirstOrDefault(x0 => x0 is Dictionary<string, object>));
                var ids = new List<object>();
                for (int i = 0; i < pts.Count - 1; i++)
                {
                    var spec = new JObject
                    {
                        ["kind"] = "linear",
                        ["p1"] = new JArray(pts[i].X, pts[i].Y),
                        ["p2"] = new JArray(pts[i + 1].X, pts[i + 1].Y),
                        ["offset"] = offset,
                        ["angle_deg"] = vertical ? 90.0 : 0.0
                    };
                    var dim = PrimitiveBuilder.BuildDimension(_doc, spec, _effScale);
                    ids.Add((double)RegisterEntity(dim, opts, "СПДС_Размеры"));
                }
                return ids;
            }

            private object FnLeader(List<object> a)
            {
                if (a.ElementAtOrDefault(0) is List<object> path && path.Count > 0 && path[0] is List<object>)
                {
                    // leader([[target], [landing]], text, opts?)
                    if (path.Count != 2) throw new CadScriptException("cad.leader: нужны две точки: цель и полка.");
                    XY t0 = ToXY(path[0]), l0 = ToXY(path[1]);
                    a = new List<object> { t0.X, t0.Y, l0.X, l0.Y }.Concat(a.Skip(1)).ToList();
                }
                double tx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double ty = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                double lx = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2));
                double ly = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3));
                string topText = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(4));
                string underText = (a.Count > 5 && !(a[5] is Dictionary<string, object>)) ? CadScriptEvaluator.ToScriptString(a[5]) : "";
                var opts = AsOpts(a.Count > 5 && a[5] is Dictionary<string, object> ? a[5] : a.ElementAtOrDefault(6));

                var ents = PrimitiveBuilder.BuildGostLeader(_doc, new JObject
                {
                    ["target"] = new JArray(tx, ty),
                    ["landing"] = new JArray(lx, ly),
                    ["text"] = topText,
                    ["under_text"] = underText
                }, PaperMm);
                var ids = new List<object>();
                foreach (var e in ents) ids.Add((double)RegisterEntity(e, opts, "СПДС_Выноски"));
                return ids;
            }

            private object FnLevelMark(List<object> a)
            {
                double x = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double y = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                string elev = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(2));
                double sc = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[3], PaperMm) : PaperMm;
                var opts = AsOpts(a.FirstOrDefault(x0 => x0 is Dictionary<string, object>));
                var blk = GostSymbols.EnsureSymbolBlock(_doc, "SPDS_LEVEL_MARK");
                var lyr = GostStandards.EnsureLayer(_doc, GetOptStr(opts, "layer", "СПДС_Отметки"));
                var ins = GostSymbols.CreateBlockInsert(blk, new XYZ(x, y, 0), lyr, sc, sc, 0.0,
                    new Dictionary<string, string> { ["LEVEL"] = elev });
                return (double)RegisterEntity(ins, opts, "СПДС_Отметки");
            }

            private object FnAxisBubble(List<object> a)
            {
                double x = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0));
                double y = CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1));
                string lbl = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(2));
                double sc = (a.Count > 3 && !(a[3] is Dictionary<string, object>)) ? CadScriptEvaluator.ToNumber(a[3], PaperMm) : PaperMm;
                var opts = AsOpts(a.FirstOrDefault(x0 => x0 is Dictionary<string, object>));
                var blk = GostSymbols.EnsureSymbolBlock(_doc, "SPDS_AXIS_BUBBLE");
                var lyr = GostStandards.EnsureLayer(_doc, GetOptStr(opts, "layer", "СПДС_Оси"));
                var ins = GostSymbols.CreateBlockInsert(blk, new XYZ(x, y, 0), lyr, sc, sc, 0.0,
                    new Dictionary<string, string> { ["AXIS"] = lbl });
                return (double)RegisterEntity(ins, opts, "СПДС_Оси");
            }

            private object FnAddPaperTable(List<object> a)
            {
                if (_outPaperTables == null)
                {
                    Warn("cad.addPaperTable: таблица на лист добавляется только при построении чертежа (build), здесь она пропущена.");
                    return false;
                }
                if (a.ElementAtOrDefault(0) is List<object>)
                {
                    // addPaperTable(headers, rows, {title, col_widths, dock}?)
                    var o = AsOpts(a.ElementAtOrDefault(2));
                    object Of(params string[] keys) => o == null ? null : keys.Where(o.ContainsKey).Select(k => o[k]).FirstOrDefault();
                    a = new List<object> { Of("title") ?? "", a[0], a.ElementAtOrDefault(1), Of("col_widths", "colWidths"), Of("dock") };
                }
                if (!(a.ElementAtOrDefault(1) is List<object>) || !(a.ElementAtOrDefault(2) is List<object>))
                    throw new CadScriptException("cad.addPaperTable: нужны списки заголовков и строк: addPaperTable(title, headers, rows, colWidths?, dock?).");
                string title = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(0));
                var headers = CadScriptEvaluator.ToJToken(a.ElementAtOrDefault(1)) as JArray ?? new JArray();
                var rows = CadScriptEvaluator.ToJToken(a.ElementAtOrDefault(2)) as JArray ?? new JArray();
                var colWidths = a.Count > 3 && a[3] != null ? CadScriptEvaluator.ToJToken(a[3]) as JArray : null;
                string dock = a.Count > 4 && a[4] != null ? CadScriptEvaluator.ToScriptString(a[4]) : "top_right";

                var tblObj = new JObject
                {
                    ["title"] = title,
                    ["headers"] = headers,
                    ["rows"] = rows,
                    ["dock"] = dock
                };
                if (colWidths != null && colWidths.Count > 0)
                    tblObj["col_widths"] = colWidths;
                if (!string.IsNullOrEmpty(_defaultPaperLayout))
                    tblObj["layout"] = _defaultPaperLayout;

                _outPaperTables.Add(tblObj);
                return true;
            }

            private object FnBounds(List<object> a)
            {
                var box = Box2D.Empty;
                int count = 0;
                foreach (var e in _targetBlock.Entities)
                {
                    var eb = GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity);
                    if (eb.IsValid) { box.Include(eb); count++; }
                }
                if (!box.IsValid)
                {
                    return new Dictionary<string, object>(StringComparer.Ordinal)
                    {
                        ["minX"] = 0.0, ["minY"] = 0.0, ["maxX"] = 0.0, ["maxY"] = 0.0,
                        ["width"] = 0.0, ["height"] = 0.0, ["cx"] = 0.0, ["cy"] = 0.0, ["count"] = 0.0
                    };
                }
                return new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    ["minX"] = box.MinX, ["minY"] = box.MinY, ["maxX"] = box.MaxX, ["maxY"] = box.MaxY,
                    ["width"] = box.Width, ["height"] = box.Height,
                    ["cx"] = box.Center.X, ["cy"] = box.Center.Y, ["count"] = (double)count
                };
            }

            // ===================== LIVE-SCENE QUERY & SURGICAL MUTATION =====================

            private List<Entity> ResolveScriptTargets(object token)
            {
                var res = new List<Entity>();
                if (token == null) return res;
                if (token is double d)
                {
                    int idx = (int)d;
                    if (idx >= 0 && idx < _registry.Count && _registry[idx] != null)
                        res.Add(_registry[idx]);
                }
                else if (token is string hStr)
                {
                    ulong h;
                    if (DwgHelpers.TryParseHandle(hStr, out h))
                    {
                        var found = _targetBlock.Entities.FirstOrDefault(e => e != null && e.Handle == h);
                        if (found != null) { EnsureExistingRegistered(found); res.Add(found); }
                    }
                }
                else if (token is Dictionary<string, object> obj)
                {
                    object idVal;
                    if (obj.TryGetValue("id", out idVal) && idVal is double idd)
                        res.AddRange(ResolveScriptTargets(idd));
                    else if (obj.TryGetValue("handle", out object hv))
                        res.AddRange(ResolveScriptTargets(hv));
                    else if (obj.TryGetValue("ids", out object idsVal))
                        res.AddRange(ResolveScriptTargets(idsVal));
                }
                else if (token is List<object> list)
                {
                    foreach (var item in list) res.AddRange(ResolveScriptTargets(item));
                }
                return res;
            }

            private object FnQuery(List<object> a)
            {
                var filter = AsOpts(a.ElementAtOrDefault(0));
                string layerF = GetOptStr(filter, "layer", null);
                string typeF = GetOptStr(filter, "type", null);
                string textF = GetOptStr(filter, "text", null);
                string blockF = GetOptStr(filter, "block", null);
                string handleF = GetOptStr(filter, "handle", null);
                ulong handleVal = 0;
                bool hasHandle = !string.IsNullOrEmpty(handleF) && DwgHelpers.TryParseHandle(handleF, out handleVal);

                bool hasBbox = false;
                Box2D bboxF = Box2D.Empty;
                if (filter != null && filter.TryGetValue("bbox", out object bbObj) && bbObj is List<object> bb && bb.Count >= 4)
                {
                    double x1 = CadScriptEvaluator.ToNumber(bb[0]), y1 = CadScriptEvaluator.ToNumber(bb[1]);
                    double x2 = CadScriptEvaluator.ToNumber(bb[2]), y2 = CadScriptEvaluator.ToNumber(bb[3]);
                    bboxF = new Box2D(Math.Min(x1, x2), Math.Min(y1, y2), Math.Max(x1, x2), Math.Max(y1, y2));
                    hasBbox = true;
                }

                var results = new List<object>();
                foreach (var ent in _targetBlock.Entities.ToList())
                {
                    if (ent == null || (ent is Viewport vp && vp.RepresentsPaper)) continue;
                    if (hasHandle && ent.Handle != handleVal) continue;
                    if (!string.IsNullOrEmpty(layerF) && !string.Equals(ent.Layer?.Name ?? "0", layerF, StringComparison.OrdinalIgnoreCase)) continue;

                    string eType = ent.GetType().Name;
                    if (!string.IsNullOrEmpty(typeF) && eType.IndexOf(typeF, StringComparison.OrdinalIgnoreCase) < 0) continue;

                    if (!string.IsNullOrEmpty(blockF))
                    {
                        if (!(ent is Insert bi) || (bi.Block?.Name ?? "").IndexOf(blockF, StringComparison.OrdinalIgnoreCase) < 0)
                            continue;
                    }

                    string eTxt = ExtractPlainText(ent);
                    if (!string.IsNullOrEmpty(textF) && (string.IsNullOrEmpty(eTxt) || eTxt.IndexOf(textF, StringComparison.OrdinalIgnoreCase) < 0)) continue;

                    var eb = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                    if (hasBbox && (!eb.IsValid || !bboxF.Intersects(eb))) continue;

                    int id = EnsureExistingRegistered(ent);
                    var info = new Dictionary<string, object>(StringComparer.Ordinal)
                    {
                        ["id"] = (double)id,
                        ["handle"] = DwgHelpers.FormatHandle(ent.Handle),
                        ["type"] = eType,
                        ["layer"] = ent.Layer?.Name ?? "0",
                        ["minX"] = eb.IsValid ? eb.MinX : 0.0,
                        ["minY"] = eb.IsValid ? eb.MinY : 0.0,
                        ["maxX"] = eb.IsValid ? eb.MaxX : 0.0,
                        ["maxY"] = eb.IsValid ? eb.MaxY : 0.0,
                        ["cx"] = eb.IsValid ? eb.Center.X : 0.0,
                        ["cy"] = eb.IsValid ? eb.Center.Y : 0.0,
                        ["width"] = eb.IsValid ? eb.Width : 0.0,
                        ["height"] = eb.IsValid ? eb.Height : 0.0,
                        ["text"] = eTxt
                    };
                    if (ent is Insert qIns) info["block"] = qIns.Block?.Name ?? "";
                    results.Add(info);
                }
                return results;
            }

            private object FnEntityInfo(List<object> a)
            {
                var ents = ResolveScriptTargets(a.ElementAtOrDefault(0));
                if (ents.Count == 0) return null;
                var ent = ents[0];
                int id = EnsureExistingRegistered(ent);
                var eb = GeometryMath2D.ComputeEntityBounds(ent, Xform2D.Identity);
                var d = new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    ["id"] = (double)id,
                    ["handle"] = DwgHelpers.FormatHandle(ent.Handle),
                    ["type"] = ent.GetType().Name,
                    ["layer"] = ent.Layer?.Name ?? "0",
                    ["minX"] = eb.IsValid ? eb.MinX : 0.0,
                    ["minY"] = eb.IsValid ? eb.MinY : 0.0,
                    ["maxX"] = eb.IsValid ? eb.MaxX : 0.0,
                    ["maxY"] = eb.IsValid ? eb.MaxY : 0.0,
                    ["width"] = eb.IsValid ? eb.Width : 0.0,
                    ["height"] = eb.IsValid ? eb.Height : 0.0,
                    ["text"] = ExtractPlainText(ent)
                };
                if (ent is Line ln)
                {
                    d["p1"] = new List<object> { ln.StartPoint.X, ln.StartPoint.Y };
                    d["p2"] = new List<object> { ln.EndPoint.X, ln.EndPoint.Y };
                }
                else if (ent is Circle cir)
                {
                    d["center"] = new List<object> { cir.Center.X, cir.Center.Y };
                    d["radius"] = cir.Radius;
                }
                else if (ent is Arc arc)
                {
                    d["center"] = new List<object> { arc.Center.X, arc.Center.Y };
                    d["radius"] = arc.Radius;
                    d["startDeg"] = GeometryMath2D.RadToDeg(arc.StartAngle);
                    d["endDeg"] = GeometryMath2D.RadToDeg(arc.EndAngle);
                }
                else if (ent is LwPolyline pl && pl.Vertices != null)
                {
                    d["closed"] = pl.IsClosed;
                    d["points"] = pl.Vertices.Select(v => (object)new List<object> { v.Location.X, v.Location.Y }).ToList();
                }
                else if (ent is Insert ins)
                {
                    d["block"] = ins.Block?.Name ?? "";
                    d["pos"] = new List<object> { ins.InsertPoint.X, ins.InsertPoint.Y };
                    d["rotationDeg"] = GeometryMath2D.RadToDeg(ins.Rotation);
                    d["xScale"] = ins.XScale;
                    d["yScale"] = ins.YScale;
                }
                return d;
            }

            private object FnEntityBounds(List<object> a)
            {
                var ents = ResolveScriptTargets(a.ElementAtOrDefault(0));
                var box = Box2D.Empty;
                foreach (var e in ents)
                {
                    var eb = GeometryMath2D.ComputeEntityBounds(e, Xform2D.Identity);
                    if (eb.IsValid) box.Include(eb);
                }
                if (!box.IsValid)
                    return new Dictionary<string, object>(StringComparer.Ordinal) { ["minX"] = 0.0, ["minY"] = 0.0, ["maxX"] = 0.0, ["maxY"] = 0.0, ["width"] = 0.0, ["height"] = 0.0, ["cx"] = 0.0, ["cy"] = 0.0 };
                return new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    ["minX"] = box.MinX, ["minY"] = box.MinY, ["maxX"] = box.MaxX, ["maxY"] = box.MaxY,
                    ["width"] = box.Width, ["height"] = box.Height, ["cx"] = box.Center.X, ["cy"] = box.Center.Y
                };
            }

            private object FnRemove(List<object> a)
            {
                var ents = ResolveScriptTargets(a.ElementAtOrDefault(0));
                int removed = 0;
                foreach (var e in ents.Distinct())
                {
                    if (_targetBlock.Entities.Remove(e))
                    {
                        removed++;
                        _result.EntitiesRemoved++;
                    }
                }
                return (double)removed;
            }

            private object FnSetProps(List<object> a)
            {
                var ents = ResolveScriptTargets(a.ElementAtOrDefault(0));
                var opts = AsOpts(a.ElementAtOrDefault(1));
                if (opts == null) return 0.0;
                int changed = 0;
                foreach (var e in ents.Distinct())
                {
                    string lyr = GetOptStr(opts, "layer", null);
                    if (!string.IsNullOrEmpty(lyr)) e.Layer = GostStandards.EnsureLayer(_doc, lyr);
                    string col = GetOptStr(opts, "color", null);
                    if (!string.IsNullOrEmpty(col)) e.Color = PrimitiveBuilder.ParseNamedColor(col);
                    else if (opts.TryGetValue("color", out object co) && co is double ci) e.Color = new Color((short)Math.Max(1, Math.Min(255, (int)ci)));
                    string lt = GetOptStr(opts, "linetype", null);
                    if (!string.IsNullOrEmpty(lt)) { var rlt = GostStandards.ResolveLineType(_doc, lt); if (rlt != null) e.LineType = rlt; }
                    double? lw = GetOptDoubleNullable(opts, "lineweight", GetOptDoubleNullable(opts, "lineweight_mm", null));
                    if (lw.HasValue && lw.Value > 0) e.LineWeight = GostStandards.MillimetersToLineWeight(lw.Value);
                    string txt = GetOptStr(opts, "text", null);
                    if (txt != null)
                    {
                        if (e is TextEntity te) te.Value = txt;
                        else if (e is MText mt) mt.Value = txt.Replace("\n", "\\P");
                        else if (e is Dimension dm) dm.Text = txt;
                    }
                    changed++;
                    _result.EntitiesModified++;
                }
                return (double)changed;
            }

            private object FnClearLayer(List<object> a)
            {
                string layerName = CadScriptEvaluator.ToScriptString(a.ElementAtOrDefault(0)).Trim();
                if (string.IsNullOrEmpty(layerName)) return 0.0;
                var toDel = _targetBlock.Entities
                    .Where(e => e != null && string.Equals(e.Layer?.Name ?? "0", layerName, StringComparison.OrdinalIgnoreCase))
                    .ToList();
                int removed = 0;
                foreach (var e in toDel)
                {
                    if (_targetBlock.Entities.Remove(e)) { removed++; _result.EntitiesRemoved++; }
                }
                return (double)removed;
            }

            private object FnAutoDimensions(List<object> a)
            {
                bool bothSides = a.Count > 0 && CadScriptEvaluator.IsTruthy(a[0]);
                int before = _doc.ModelSpace.Entities.Count;
                AutoDimensionEngine.ApplyToDocument(_doc, new JObject
                {
                    ["add_dimensions"] = true,
                    ["auto_sheet"] = false,
                    ["scale"] = GostStandards.FormatScaleLabel(_effScale),
                    ["both_sides"] = bothSides
                });
                int added = Math.Max(0, _doc.ModelSpace.Entities.Count - before);
                for (int i = before; i < _doc.ModelSpace.Entities.Count; i++)
                {
                    var e = _doc.ModelSpace.Entities[i];
                    EnsureExistingRegistered(e);
                    _result.CreatedEntities.Add(e);
                }
                return (double)added;
            }

            private static string ExtractPlainText(Entity ent)
            {
                if (ent is TextEntity te) return te.Value ?? "";
                if (ent is MText mt) return DwgHelpers.GetMTextPlain(mt);
                if (ent is Dimension dm) return dm.Text ?? "";
                if (ent is Insert ins && ins.Attributes != null)
                    return string.Join(" ", ins.Attributes.Where(x => x != null).Select(x => x.Value ?? ""));
                return "";
            }

            // ===================== HELPERS =====================

            private int TrackPreAddedEntity(Entity e, Dictionary<string, object> opts)
            {
                if (e == null) return -1;
                string lyr = GetOptStr(opts, "layer", null);
                if (string.IsNullOrEmpty(lyr) && _currentLayer != "0") lyr = _currentLayer;
                if (!string.IsNullOrEmpty(lyr)) e.Layer = GostStandards.EnsureLayer(_doc, lyr);
                int idx = _registry.Count;
                _registry.Add(e);
                _result.CreatedEntities.Add(e);
                foreach (var g in _groupStack) g.Add(idx);
                return idx;
            }

            private void MaybeAddHatch(LwPolyline pl, Dictionary<string, object> opts)
            {
                string hatchMat = GetOptStr(opts, "hatch", null);
                if (string.IsNullOrEmpty(hatchMat) || pl == null || !pl.IsClosed) return;
                var hh = PrimitiveBuilder.BuildHatchFromPolyline(pl, hatchMat, GetOptDouble(opts, "hatch_scale", PaperMm));
                if (hh != null) RegisterEntity(hh, opts, "АР_Штриховка");
            }

            private List<int> ExtractEntityIndices(object val)
            {
                var ids = new List<int>();
                if (val is double d) { int i = (int)d; if (i >= 0) ids.Add(i); }
                else if (val is string hStr)
                {
                    ulong h;
                    if (DwgHelpers.TryParseHandle(hStr, out h))
                    {
                        var found = _targetBlock.Entities.FirstOrDefault(e => e != null && e.Handle == h);
                        if (found != null) ids.Add(EnsureExistingRegistered(found));
                    }
                }
                else if (val is Dictionary<string, object> dict)
                {
                    object idVal;
                    if (dict.TryGetValue("id", out idVal) && idVal is double idd && (int)idd >= 0)
                        ids.Add((int)idd);
                    else if (dict.TryGetValue("ids", out object idsVal))
                        ids.AddRange(ExtractEntityIndices(idsVal));
                }
                else if (val is List<object> list)
                {
                    foreach (var item in list)
                        ids.AddRange(ExtractEntityIndices(item));
                }
                return ids;
            }

            private static JToken ScriptValueToJToken(object val)
            {
                if (val == null) return JValue.CreateNull();
                if (val is JToken jt) return jt;
                if (val is string s) return new JValue(s);
                if (val is bool b) return new JValue(b);
                if (val is int i) return new JValue(i);
                if (val is long l) return new JValue(l);
                if (val is double d) return new JValue(d);
                if (val is float f) return new JValue((double)f);
                if (val is List<object> list)
                {
                    var arr = new JArray();
                    foreach (var item in list) arr.Add(ScriptValueToJToken(item));
                    return arr;
                }
                if (val is Dictionary<string, object> dict)
                {
                    var obj = new JObject();
                    foreach (var kv in dict) obj[kv.Key] = ScriptValueToJToken(kv.Value);
                    return obj;
                }
                return new JValue(val.ToString());
            }

            private object FnResolvePoint(List<object> a)
            {
                if (a == null || a.Count == 0)
                    return new Dictionary<string, object>(StringComparer.Ordinal) { ["x"] = 0.0, ["y"] = 0.0 };

                JToken tok = (a.Count >= 2)
                    ? (JToken)new JArray(ScriptValueToJToken(a[0]), ScriptValueToJToken(a[1]))
                    : ScriptValueToJToken(a[0]);

                var resolver = CoordinateAnchorResolver.Current;
                if (resolver != null)
                {
                    XYZ pt;
                    string err;
                    if (!resolver.TryResolvePoint(tok, out pt, out err))
                        throw new InvalidOperationException(err ?? ("Не удалось разрешить координатную привязку: " + tok));
                    return new Dictionary<string, object>(StringComparer.Ordinal)
                    {
                        ["x"] = pt.X,
                        ["y"] = pt.Y
                    };
                }
                var xy = PrimitiveBuilder.ParseXY(tok);
                return new Dictionary<string, object>(StringComparer.Ordinal)
                {
                    ["x"] = xy.X,
                    ["y"] = xy.Y
                };
            }

            private object FnAxisX(List<object> a)
            {
                string name = a != null && a.Count > 0 ? Convert.ToString(a[0], CultureInfo.InvariantCulture) : "";
                var resolver = CoordinateAnchorResolver.Current;
                double val;
                if (resolver != null && resolver.TryGetXAxis(name, out val))
                    return val;
                throw new InvalidOperationException("Ось/база X '" + name + "' не найдена.");
            }

            private object FnAxisY(List<object> a)
            {
                string name = a != null && a.Count > 0 ? Convert.ToString(a[0], CultureInfo.InvariantCulture) : "";
                var resolver = CoordinateAnchorResolver.Current;
                double val;
                if (resolver != null && resolver.TryGetYAxis(name, out val))
                    return val;
                throw new InvalidOperationException("Ось/база Y '" + name + "' не найдена.");
            }

            // ===================== W3-10: TOPOLOGICAL MACROS & NATIVE MLEADER =====================

            private sealed class ScriptWallRecord
            {
                public int Id;
                public XY A;
                public XY B;
                public double Thickness;
                public string Layer;
                public List<int> EntityIds = new List<int>();
                public List<Tuple<double, double>> Openings = new List<Tuple<double, double>>();
            }

            private readonly Dictionary<int, ScriptWallRecord> _walls = new Dictionary<int, ScriptWallRecord>();
            private int _nextWallId = 1;

            private object FnDoubleSegment(List<object> a)
            {
                return FnWall(a);
            }

            private object FnWall(List<object> a)
            {
                if (a == null || a.Count < 2)
                    throw new ArgumentException("cad.wall(p1, p2, thickness?, opts?) требует минимум 2 аргумента.");

                // Polyline form: cad.wall([[x,y], ...], thickness, opts?)
                if (a[0] is List<object> ptsList && ptsList.Count >= 2 && IsPointArg(ptsList[0]))
                {
                    double thPoly = a.Count >= 2 ? Math.Abs(CadScriptEvaluator.ToNumber(a[1])) : 200.0;
                    if (thPoly < 1e-3) thPoly = 200.0;
                    var optsPoly = AsOpts(a.ElementAtOrDefault(2));
                    bool closed = GetOptBool(optsPoly, "closed", false);
                    var wallIds = new List<object>();
                    int segCount = closed ? ptsList.Count : ptsList.Count - 1;
                    for (int i = 0; i < segCount; i++)
                    {
                        var pa = ptsList[i];
                        var pb = ptsList[(i + 1) % ptsList.Count];
                        wallIds.Add(CreateSingleWall(ToXY(pa), ToXY(pb), thPoly, optsPoly));
                    }
                    return wallIds;
                }

                // Single segment form: cad.wall(p1, p2, thickness?, opts?) OR (x1, y1, x2, y2, thickness?, opts?)
                XY p1, p2;
                double th;
                Dictionary<string, object> opts;
                if (IsPointArg(a[0]) && IsPointArg(a[1]))
                {
                    p1 = ToXY(a[0]);
                    p2 = ToXY(a[1]);
                    th = a.Count >= 3 && !(a[2] is Dictionary<string, object>) ? Math.Abs(CadScriptEvaluator.ToNumber(a[2])) : 200.0;
                    opts = a.Count >= 3 && a[2] is Dictionary<string, object> d2 ? d2 : AsOpts(a.ElementAtOrDefault(3));
                }
                else
                {
                    p1 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(0)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(1)));
                    p2 = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)));
                    th = a.Count >= 5 && !(a[4] is Dictionary<string, object>) ? Math.Abs(CadScriptEvaluator.ToNumber(a[4])) : 200.0;
                    opts = a.Count >= 5 && a[4] is Dictionary<string, object> d4 ? d4 : AsOpts(a.ElementAtOrDefault(5));
                }
                if (th < 1e-3) th = 200.0;
                return CreateSingleWall(p1, p2, th, opts);
            }

            private double CreateSingleWall(XY p1, XY p2, double thickness, Dictionary<string, object> opts)
            {
                double dx = p2.X - p1.X;
                double dy = p2.Y - p1.Y;
                double len = Math.Sqrt(dx * dx + dy * dy);
                if (len < 1e-6) return -1.0;

                string lay = GetOptStr(opts, "layer", "АР_Стены");
                int wid = _nextWallId++;
                var rec = new ScriptWallRecord
                {
                    Id = wid,
                    A = p1,
                    B = p2,
                    Thickness = thickness,
                    Layer = lay
                };
                RebuildWallEntities(rec, opts);
                _walls[wid] = rec;
                return wid;
            }

            private void RebuildWallEntities(ScriptWallRecord rec, Dictionary<string, object> opts)
            {
                // Remove previous entities for this wall if rebuilding after opening cut
                foreach (int oldId in rec.EntityIds)
                {
                    if (oldId >= 0 && oldId < _registry.Count && _registry[oldId] != null)
                    {
                        var oldEnt = _registry[oldId];
                        _targetBlock.Entities.Remove(oldEnt);
                        _entityToIdx.Remove(oldEnt);
                        _registry[oldId] = null;
                    }
                }
                rec.EntityIds.Clear();

                double dx = rec.B.X - rec.A.X;
                double dy = rec.B.Y - rec.A.Y;
                double len = Math.Sqrt(dx * dx + dy * dy);
                if (len < 1e-6) return;
                double ux = dx / len, uy = dy / len;
                double nx = -uy * (rec.Thickness * 0.5), ny = ux * (rec.Thickness * 0.5);

                // Merge overlapping openings and compute solid spans
                var merged = new List<Tuple<double, double>>();
                foreach (var op in rec.Openings.OrderBy(o => o.Item1))
                {
                    double s = Math.Max(0.0, op.Item1);
                    double e = Math.Min(len, op.Item2);
                    if (e - s < 1e-3) continue;
                    if (merged.Count > 0 && s <= merged[merged.Count - 1].Item2 + 1e-3)
                    {
                        var prev = merged[merged.Count - 1];
                        merged[merged.Count - 1] = Tuple.Create(prev.Item1, Math.Max(prev.Item2, e));
                    }
                    else
                    {
                        merged.Add(Tuple.Create(s, e));
                    }
                }

                var spans = new List<Tuple<double, double>>();
                double cur = 0.0;
                foreach (var m in merged)
                {
                    if (m.Item1 - cur > 1e-2) spans.Add(Tuple.Create(cur, m.Item1));
                    cur = Math.Max(cur, m.Item2);
                }
                if (len - cur > 1e-2) spans.Add(Tuple.Create(cur, len));

                var wallOpts = opts != null ? new Dictionary<string, object>(opts, StringComparer.Ordinal) : new Dictionary<string, object>(StringComparer.Ordinal);
                if (!wallOpts.ContainsKey("layer")) wallOpts["layer"] = rec.Layer;

                foreach (var sp in spans)
                {
                    XY sa = new XY(rec.A.X + ux * sp.Item1, rec.A.Y + uy * sp.Item1);
                    XY sb = new XY(rec.A.X + ux * sp.Item2, rec.A.Y + uy * sp.Item2);
                    var quad = new List<XY>
                    {
                        new XY(sa.X + nx, sa.Y + ny),
                        new XY(sb.X + nx, sb.Y + ny),
                        new XY(sb.X - nx, sb.Y - ny),
                        new XY(sa.X - nx, sa.Y - ny)
                    };
                    var pl = ProceduralGeometry.MakeLwPolyline(quad, closed: true, constantWidth: 0.0);
                    int eid = RegisterEntity(pl, wallOpts, rec.Layer);
                    rec.EntityIds.Add(eid);
                    string pat = GetOptStr(wallOpts, "hatch", null);
                    if (!string.IsNullOrWhiteSpace(pat))
                    {
                        double hScale = GetOptDouble(wallOpts, "hatchScale", PaperMm);
                        var h = PrimitiveBuilder.BuildHatchFromRings(quad, null, pat, hScale);
                        if (h != null)
                        {
                            int hid = RegisterEntity(h, new Dictionary<string, object> { ["layer"] = "АР_Штриховка" }, "АР_Штриховка");
                            rec.EntityIds.Add(hid);
                        }
                    }
                }
            }

            private object FnDoorInWall(List<object> a)
            {
                var args = a != null ? new List<object>(a) : new List<object>();
                var opts = args.Count >= 4 && args[3] is Dictionary<string, object> d
                    ? new Dictionary<string, object>(d, StringComparer.Ordinal)
                    : new Dictionary<string, object>(StringComparer.Ordinal);
                if (!opts.ContainsKey("kind")) opts["kind"] = "door";
                if (args.Count < 4) args.Add(opts);
                else args[3] = opts;
                return FnOpeningInWall(args);
            }

            private object FnWindowInWall(List<object> a)
            {
                var args = a != null ? new List<object>(a) : new List<object>();
                var opts = args.Count >= 4 && args[3] is Dictionary<string, object> d
                    ? new Dictionary<string, object>(d, StringComparer.Ordinal)
                    : new Dictionary<string, object>(StringComparer.Ordinal);
                if (!opts.ContainsKey("kind")) opts["kind"] = "window";
                if (args.Count < 4) args.Add(opts);
                else args[3] = opts;
                return FnOpeningInWall(args);
            }

            private object FnOpeningInWall(List<object> a)
            {
                if (a == null || a.Count < 3)
                    throw new ArgumentException("cad.openingInWall(wallId, offset, width, opts?) требует 3 аргумента.");
                int wid = (int)Math.Round(CadScriptEvaluator.ToNumber(a[0]));
                ScriptWallRecord rec;
                if (!_walls.TryGetValue(wid, out rec))
                    throw new ArgumentException("cad.openingInWall: стена id=" + wid + " не найдена.");

                double offset = Math.Max(0.0, CadScriptEvaluator.ToNumber(a[1]));
                double width = Math.Max(1.0, CadScriptEvaluator.ToNumber(a[2]));
                var opts = AsOpts(a.ElementAtOrDefault(3));
                string kind = (GetOptStr(opts, "kind", "opening") ?? "opening").Trim().ToLowerInvariant();

                rec.Openings.Add(Tuple.Create(offset, offset + width));
                RebuildWallEntities(rec, null);

                double dx = rec.B.X - rec.A.X;
                double dy = rec.B.Y - rec.A.Y;
                double len = Math.Sqrt(dx * dx + dy * dy);
                double ux = dx / len, uy = dy / len;
                double rot = Math.Atan2(dy, dx);
                double cx = rec.A.X + ux * offset;
                double cy = rec.A.Y + uy * offset;

                if (kind == "door" || kind == "door_single" || kind == "door_double")
                {
                    string sym = (kind == "door_double" || GetOptBool(opts, "double", false)) ? "AR_DOOR_DOUBLE" : "AR_DOOR_SINGLE";
                    var blk = GostSymbols.EnsureSymbolBlock(_doc, sym);
                    var ins = GostSymbols.CreateBlockInsert(blk, new XYZ(cx, cy, 0), _doc.Layers["0"], width, width, rot, null);
                    return (double)RegisterEntity(ins, opts, "АР_Двери");
                }
                if (kind == "window")
                {
                    var blk = GostSymbols.EnsureSymbolBlock(_doc, "AR_WINDOW");
                    var ins = GostSymbols.CreateBlockInsert(blk, new XYZ(cx, cy, 0), _doc.Layers["0"], width, rec.Thickness, rot, null);
                    return (double)RegisterEntity(ins, opts, "АР_Окна");
                }
                return (double)wid;
            }

            private object FnZoneTag(List<object> a)
            {
                if (a == null || a.Count < 3)
                    throw new ArgumentException("cad.zoneTag/roomTag(posOrX, yOrNum, numOrName, nameOrArea?, area?, opts?)");
                XY pos;
                string num, name, areaStr;
                Dictionary<string, object> opts;
                if (IsPointArg(a[0]))
                {
                    pos = ToXY(a[0]);
                    num = Convert.ToString(a.ElementAtOrDefault(1) ?? "", CultureInfo.InvariantCulture);
                    name = Convert.ToString(a.ElementAtOrDefault(2) ?? "", CultureInfo.InvariantCulture);
                    areaStr = a.Count >= 4 && !(a[3] is Dictionary<string, object>)
                        ? Convert.ToString(a[3], CultureInfo.InvariantCulture)
                        : "";
                    opts = a.Count >= 4 && a[3] is Dictionary<string, object> d3 ? d3 : AsOpts(a.ElementAtOrDefault(4));
                }
                else
                {
                    pos = new XY(CadScriptEvaluator.ToNumber(a[0]), CadScriptEvaluator.ToNumber(a[1]));
                    num = Convert.ToString(a.ElementAtOrDefault(2) ?? "", CultureInfo.InvariantCulture);
                    name = Convert.ToString(a.ElementAtOrDefault(3) ?? "", CultureInfo.InvariantCulture);
                    areaStr = a.Count >= 5 && !(a[4] is Dictionary<string, object>)
                        ? Convert.ToString(a[4], CultureInfo.InvariantCulture)
                        : "";
                    opts = a.Count >= 5 && a[4] is Dictionary<string, object> d4 ? d4 : AsOpts(a.ElementAtOrDefault(5));
                }
                var blk = GostSymbols.EnsureSymbolBlock(_doc, "SPDS_ROOM_TAG");
                var attrs = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase)
                {
                    ["NUM"] = num,
                    ["NAME"] = name,
                    ["AREA"] = areaStr
                };
                var ins = GostSymbols.CreateBlockInsert(blk, new XYZ(pos.X, pos.Y, 0), _doc.Layers["0"], PaperMm, PaperMm, 0.0, attrs);
                return (double)RegisterEntity(ins, opts, "СПДС_Текст");
            }

            private object FnHatchAtPoint(List<object> a)
            {
                if (a == null || a.Count < 2)
                    throw new ArgumentException("cad.hatchAtPoint(x, y, pattern?, scale?, opts?)");
                XY seed;
                int optBase;
                if (IsPointArg(a[0]))
                {
                    seed = ToXY(a[0]);
                    optBase = 1;
                }
                else
                {
                    seed = new XY(CadScriptEvaluator.ToNumber(a[0]), CadScriptEvaluator.ToNumber(a[1]));
                    optBase = 2;
                }
                string pattern = a.Count > optBase ? (Convert.ToString(a[optBase], CultureInfo.InvariantCulture) ?? "SOLID") : "SOLID";
                double sc = a.Count > optBase + 1 && !(a[optBase + 1] is Dictionary<string, object>)
                    ? CadScriptEvaluator.ToNumber(a[optBase + 1])
                    : PaperMm;
                var opts = a.Count > optBase + 1 && a[optBase + 1] is Dictionary<string, object> d1
                    ? d1
                    : AsOpts(a.ElementAtOrDefault(optBase + 2));

                var rawSegs = new List<(XY a, XY b)>();
                foreach (var ent in _targetBlock.Entities)
                {
                    if (ent == null || ent.IsInvisible) continue;
                    var segs = SpatialIndexer.ExtractEntitySegments(ent, Xform2D.Identity);
                    foreach (var s in segs)
                        rawSegs.Add((s.A, s.B));
                }
                if (rawSegs.Count < 3)
                {
                    _warnings.Add("cad.hatchAtPoint: недостаточно границ для поиска замкнутого контура.");
                    return -1.0;
                }

                List<TopologyEngine.DetectedRoom> smallIslands;
                var topoWarnings = new List<string>();
                var faces = TopologyEngine.ExtractMinimalFaces(
                    rawSegs, snapTol: Math.Max(0.5, PaperMm * 0.1), unitToM: 0.001,
                    minAreaM2: 1e-6, maxAreaM2: 1e8, warnings: topoWarnings, out smallIslands);
                var allCandidates = new List<TopologyEngine.DetectedRoom>();
                if (faces != null) allCandidates.AddRange(faces);
                if (smallIslands != null) allCandidates.AddRange(smallIslands);

                TopologyEngine.DetectedRoom best = null;
                double bestArea = double.MaxValue;
                foreach (var f in allCandidates)
                {
                    if (f?.Polygon == null || f.Polygon.Count < 3) continue;
                    if (!PolygonBoolean2D.PointInPolySet(seed, new List<List<XY>> { f.Polygon })) continue;
                    double area = Math.Abs(PolygonBoolean2D.SignedArea(f.Polygon));
                    if (area > 1e-6 && area < bestArea)
                    {
                        bestArea = area;
                        best = f;
                    }
                }
                if (best == null)
                {
                    _warnings.Add($"cad.hatchAtPoint: точка ({seed.X:F1}, {seed.Y:F1}) не находится внутри замкнутого контура.");
                    return -1.0;
                }
                var hatch = PrimitiveBuilder.BuildHatchFromRings(best.Polygon, null, pattern, sc <= 0 ? PaperMm : sc);
                if (hatch == null) return -1.0;
                return (double)RegisterEntity(hatch, opts, "АР_Штриховка");
            }

            private object FnMLeader(List<object> a)
            {
                if (a == null || a.Count < 3)
                    throw new ArgumentException("cad.mleader(targetPt, textPt, text, opts?)");
                XY targetPt, textPt;
                string text;
                Dictionary<string, object> opts;
                if (IsPointArg(a[0]) && IsPointArg(a[1]))
                {
                    targetPt = ToXY(a[0]);
                    textPt = ToXY(a[1]);
                    text = Convert.ToString(a[2] ?? "", CultureInfo.InvariantCulture);
                    opts = AsOpts(a.ElementAtOrDefault(3));
                }
                else
                {
                    targetPt = new XY(CadScriptEvaluator.ToNumber(a[0]), CadScriptEvaluator.ToNumber(a[1]));
                    textPt = new XY(CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(2)), CadScriptEvaluator.ToNumber(a.ElementAtOrDefault(3)));
                    text = Convert.ToString(a.ElementAtOrDefault(4) ?? "", CultureInfo.InvariantCulture);
                    opts = AsOpts(a.ElementAtOrDefault(5));
                }

                double textH = GetOptDouble(opts, "height", 2.5 * PaperMm);
                double arrowSz = GetOptDouble(opts, "arrowSize", 2.5 * PaperMm);
                double landingDist = GetOptDouble(opts, "landing", 4.0 * PaperMm);
                bool rightSide = textPt.X >= targetPt.X;
                var ml = new MultiLeader
                {
                    EnableLanding = true,
                    PathType = MultiLeaderPathType.StraightLineSegments
                };
                ml.ContextData.HasTextContents = true;
                ml.ContextData.TextLabel = text;
                ml.ContextData.TextHeight = textH;
                ml.ContextData.TextLocation = new XYZ(textPt.X, textPt.Y, 0);
                ml.ContextData.TextAttachmentPoint = rightSide ? TextAttachmentPointType.Left : TextAttachmentPointType.Right;
                ml.ContextData.ArrowheadSize = arrowSz;
                var mlRoot = new ACadSharp.Objects.MultiLeaderObjectContextData.LeaderRoot
                {
                    ConnectionPoint = new XYZ(textPt.X + (rightSide ? -landingDist : landingDist), textPt.Y, 0),
                    Direction = new XYZ(rightSide ? 1 : -1, 0, 0),
                    LandingDistance = landingDist
                };
                var mlLine = new ACadSharp.Objects.MultiLeaderObjectContextData.LeaderLine
                {
                    PathType = MultiLeaderPathType.StraightLineSegments
                };
                mlLine.Points.Add(new XYZ(targetPt.X, targetPt.Y, 0));
                mlRoot.Lines.Add(mlLine);
                ml.ContextData.LeaderRoots.Add(mlRoot);
                return (double)RegisterEntity(ml, opts, "СПДС_Текст");
            }

            private static XY ToXY(object val)
            {
                var resolver = CoordinateAnchorResolver.Current;
                if (resolver != null && val != null)
                {
                    if (val is string s && CoordinateAnchorResolver.IsSymbolicString(s))
                    {
                        XYZ pt;
                        string err;
                        if (resolver.TryResolvePoint(new JValue(s), out pt, out err))
                            return new XY(pt.X, pt.Y);
                        throw new CadScriptException("Привязка точки не найдена: " + err);
                    }
                    if (val is Dictionary<string, object> dr && (dr.ContainsKey("ref") || dr.ContainsKey("anchor")))
                    {
                        XYZ pt;
                        string err;
                        if (resolver.TryResolvePoint(ScriptValueToJToken(dr), out pt, out err))
                            return new XY(pt.X, pt.Y);
                        throw new CadScriptException("Привязка точки не найдена: " + err);
                    }
                    if (val is List<object> lr && lr.Count >= 2 && (lr[0] is string || lr[1] is string))
                    {
                        XYZ pt;
                        string err;
                        if (resolver.TryResolvePoint(ScriptValueToJToken(lr), out pt, out err))
                            return new XY(pt.X, pt.Y);
                        throw new CadScriptException("Привязка точки не найдена: " + err);
                    }
                }
                if (val is List<object> list && list.Count >= 2)
                    return new XY(Coordinate(list[0]), Coordinate(list[1]));
                if (val is Dictionary<string, object> d)
                {
                    object xv = null, yv = null;
                    d.TryGetValue("x", out xv);
                    d.TryGetValue("y", out yv);
                    return new XY(Coordinate(xv), Coordinate(yv));
                }
                throw new CadScriptException((CadScriptEvaluator.StrictCall ?? "cad") + ": вместо точки [x, y] получено: " + (val == null ? "пусто" : CadScriptEvaluator.ToScriptString(val)));
            }

            private static double Coordinate(object v) =>
                v != null ? CadScriptEvaluator.ToNumber(v)
                    : throw new CadScriptException((CadScriptEvaluator.StrictCall ?? "cad") + ": у точки не задана координата.");

            private static List<XY> ToXYList(object val)
            {
                var res = new List<XY>();
                if (val is List<object> list)
                {
                    foreach (var item in list) res.Add(ToXY(item));
                }
                return res;
            }

            /// <summary>
            /// Accepts a single polygon [[x,y],...], a list of polygons [[[x,y],...], ...],
            /// or a boolean result object { outers: [...], holes: [...] }.
            /// </summary>
            private static List<List<XY>> ToPolySet(object val)
            {
                var res = new List<List<XY>>();
                if (val == null) return res;
                if (val is Dictionary<string, object> dict)
                {
                    if (dict.TryGetValue("outers", out object outObj)) res.AddRange(ToPolySet(outObj));
                    if (dict.TryGetValue("holes", out object holeObj)) res.AddRange(ToPolySet(holeObj));
                    return res;
                }
                if (val is List<object> list && list.Count > 0)
                {
                    // Detect single polygon (first item is a point [num, num] or {x,y}) vs array of polygons (first item is a list of points or boolean result)
                    var first = list[0];
                    if (first is Dictionary<string, object> fd && fd.ContainsKey("x"))
                    {
                        res.Add(ToXYList(list));
                    }
                    else if (first is List<object> fl && fl.Count >= 2 && (fl[0] is double || fl[0] is int || fl[0] is string))
                    {
                        res.Add(ToXYList(list));
                    }
                    else
                    {
                        foreach (var item in list) res.AddRange(ToPolySet(item));
                    }
                }
                return res;
            }

            private static List<LwPolyline.Vertex> ToPointListWithBulge(object val)
            {
                var res = new List<LwPolyline.Vertex>();
                if (val is List<object> list)
                {
                    foreach (var item in list)
                    {
                        if (item is List<object> pt && pt.Count >= 2)
                        {
                            var v = new LwPolyline.Vertex(ToXY(pt));
                            if (pt.Count >= 3) v.Bulge = CadScriptEvaluator.ToNumber(pt[2]);
                            res.Add(v);
                        }
                        else if (item is Dictionary<string, object> d)
                        {
                            var v = new LwPolyline.Vertex(ToXY(d));
                            object bv;
                            if (d.TryGetValue("bulge", out bv)) v.Bulge = CadScriptEvaluator.ToNumber(bv);
                            res.Add(v);
                        }
                        else res.Add(new LwPolyline.Vertex(ToXY(item)));
                    }
                }
                return res;
            }

            private static List<object> FromXYList(IList<XY> pts)
            {
                var list = new List<object>(pts.Count);
                foreach (var p in pts) list.Add(new List<object> { p.X, p.Y });
                return list;
            }

            private static Dictionary<string, object> AsOpts(object val) =>
                val is string layer && layer.Length > 0 ? new Dictionary<string, object> { ["layer"] = layer } : val as Dictionary<string, object>;

            private static string GetOptStr(Dictionary<string, object> opts, string key, string fallback)
            {
                if (opts != null && opts.TryGetValue(key, out object v) && v != null)
                    return CadScriptEvaluator.ToScriptString(v);
                return fallback;
            }

            private static double GetOptDouble(Dictionary<string, object> opts, string key, double fallback)
            {
                if (opts != null && opts.TryGetValue(key, out object v) && v != null)
                    return CadScriptEvaluator.ToNumber(v, fallback);
                return fallback;
            }

            private static double? GetOptDoubleNullable(Dictionary<string, object> opts, string key, double? fallback)
            {
                if (opts != null && opts.TryGetValue(key, out object v) && v != null)
                    return CadScriptEvaluator.ToNumber(v);
                return fallback;
            }

            private static bool GetOptBool(Dictionary<string, object> opts, string key, bool fallback)
            {
                if (opts != null && opts.TryGetValue(key, out object v) && v != null)
                    return CadScriptEvaluator.IsTruthy(v);
                return fallback;
            }
        }
    }
}
