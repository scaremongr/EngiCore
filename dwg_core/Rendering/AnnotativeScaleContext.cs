using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// W3-02: AutoCAD annotative scaling engine (CANNOSCALE, ANNOALLVISIBLE, ACDB_ANNOTATIONSCALES).
    /// Evaluates per-viewport visibility and scale multiplier for annotative objects without affecting
    /// standard non-annotative entities.
    /// </summary>
    internal static class AnnotativeScaleContext
    {
        internal sealed class Scope : IDisposable
        {
            private readonly Scope _prev;
            public readonly Scale ActiveScale;
            public readonly bool AnnoAllVisible;

            internal Scope(Scale activeScale, bool annoAllVisible, Scope prev)
            {
                ActiveScale = activeScale;
                AnnoAllVisible = annoAllVisible;
                _prev = prev;
            }

            public void Dispose()
            {
                _current = _prev;
            }
        }

        [ThreadStatic]
        private static Scope _current;

        public static Scale ActiveScale => _current?.ActiveScale;
        public static bool ActiveAnnoAllVisible => _current?.AnnoAllVisible ?? true;
        public static bool HasActiveScope => _current != null;

        public static Scope EnterScope(Scale activeScale, bool annoAllVisible)
        {
            var s = new Scope(activeScale, annoAllVisible, _current);
            _current = s;
            return s;
        }

        private static string GetDictionaryVariable(CadDocument doc, string varName)
        {
            if (doc == null || string.IsNullOrWhiteSpace(varName)) return null;
            try
            {
                if (doc.DictionaryVariables != null)
                {
                    foreach (var dv in doc.DictionaryVariables)
                    {
                        if (dv != null && string.Equals(dv.Name, varName, StringComparison.OrdinalIgnoreCase))
                            return dv.Value;
                    }
                }
                if (doc.RootDictionary != null &&
                    doc.RootDictionary.TryGetEntry("AcDbVariableDictionary", out CadDictionary vd) &&
                    vd != null &&
                    vd.TryGetEntry(varName, out DictionaryVariable dvar) &&
                    dvar != null)
                {
                    return dvar.Value;
                }
            }
            catch { }
            return null;
        }

        public static bool ResolveAnnoAllVisible(CadDocument doc)
        {
            string val = GetDictionaryVariable(doc, "ANNOALLVISIBLE");
            if (string.IsNullOrWhiteSpace(val)) return true; // default: keep objects visible if variable not explicitly set to 0
            string t = val.Trim();
            if (t == "0" || string.Equals(t, "false", StringComparison.OrdinalIgnoreCase))
                return false;
            return true;
        }

        public static Scale ResolveModelAnnotationScale(CadDocument doc)
        {
            if (doc == null) return null;
            string name = GetDictionaryVariable(doc, "CANNOSCALE");
            if (!string.IsNullOrWhiteSpace(name) && doc.Scales != null)
            {
                string trimmed = name.Trim();
                foreach (var sc in doc.Scales)
                {
                    if (sc != null && string.Equals(sc.Name, trimmed, StringComparison.OrdinalIgnoreCase))
                        return sc;
                }
            }
            if (doc.Scales != null)
            {
                var unit = doc.Scales.FirstOrDefault(s => s != null && s.IsUnitScale);
                if (unit != null) return unit;
                var any = doc.Scales.FirstOrDefault(s => s != null && s.ScaleFactor > 1e-6);
                if (any != null) return any;
            }
            return null;
        }

        public static Scale ResolveViewportAnnotationScale(Viewport vp, CadDocument doc)
        {
            if (vp == null) return ResolveModelAnnotationScale(doc);
            if (vp.Scale != null && vp.Scale.ScaleFactor > 1e-6)
                return vp.Scale;

            double vpFactor = vp.ScaleFactor;
            if (vpFactor <= 1e-6 && vp.Height > 1e-6 && vp.ViewHeight > 1e-6)
                vpFactor = vp.Height / vp.ViewHeight;

            if (vpFactor > 1e-6 && doc?.Scales != null)
            {
                foreach (var sc in doc.Scales)
                {
                    if (sc == null || sc.ScaleFactor <= 1e-6) continue;
                    double relErr = Math.Abs(sc.ScaleFactor - vpFactor) / vpFactor;
                    if (relErr <= 0.02)
                        return sc;
                }
            }
            if (vpFactor > 1e-6)
            {
                return new Scale
                {
                    Name = $"1:{Math.Round(1.0 / vpFactor, 2)}",
                    PaperUnits = vpFactor,
                    DrawingUnits = 1.0
                };
            }
            return ResolveModelAnnotationScale(doc);
        }

        private static bool ScalesMatch(Scale a, Scale b)
        {
            if (a == null || b == null) return false;
            if (!string.IsNullOrWhiteSpace(a.Name) && !string.IsNullOrWhiteSpace(b.Name) &&
                string.Equals(a.Name.Trim(), b.Name.Trim(), StringComparison.OrdinalIgnoreCase))
                return true;
            double fa = a.ScaleFactor, fb = b.ScaleFactor;
            if (fa <= 1e-8 || fb <= 1e-8) return false;
            return Math.Abs(fa - fb) / Math.Max(fa, fb) <= 0.02;
        }

        private static List<AnnotScaleObjectContextData> GetAnnotativeContexts(Entity ent)
        {
            if (ent?.XDictionary == null) return null;
            if (!ent.XDictionary.TryGetEntry("ACDB_CONTEXTDATA_MANAGER", out CadDictionary mgr) || mgr == null)
                return null;
            if (!mgr.TryGetEntry("ACDB_ANNOTATIONSCALES", out CadDictionary scaleDict) || scaleDict == null)
                return null;

            List<AnnotScaleObjectContextData> list = null;
            foreach (var obj in scaleDict)
            {
                if (obj is AnnotScaleObjectContextData ctx)
                {
                    if (list == null) list = new List<AnnotScaleObjectContextData>();
                    list.Add(ctx);
                }
            }
            return list;
        }

        public static void EvaluateEntity(
            Entity ent,
            out bool visible,
            out double textHeightMultiplier,
            out Xform2D? blockOverrideXf,
            out XY? mtextOverridePos,
            out double? mtextOverrideRot)
        {
            visible = true;
            textHeightMultiplier = 1.0;
            blockOverrideXf = null;
            mtextOverridePos = null;
            mtextOverrideRot = null;

            var scope = _current;
            if (scope == null || scope.ActiveScale == null || ent == null)
                return;

            var contexts = GetAnnotativeContexts(ent);
            if (contexts == null || contexts.Count == 0)
                return; // non-annotative entity: untouched!

            AnnotScaleObjectContextData matched = null;
            AnnotScaleObjectContextData defaultCtx = null;
            foreach (var ctx in contexts)
            {
                if (ctx.Default && defaultCtx == null) defaultCtx = ctx;
                if (ctx.Scale != null && ScalesMatch(ctx.Scale, scope.ActiveScale))
                    matched = ctx;
            }
            if (defaultCtx == null) defaultCtx = contexts[0];

            if (matched != null)
            {
                visible = true;
                if (matched is BlockReferenceObjectContextData brCtx)
                {
                    double sx = Math.Abs(brCtx.XScale) > 1e-6 ? brCtx.XScale : 1.0;
                    double sy = Math.Abs(brCtx.YScale) > 1e-6 ? brCtx.YScale : 1.0;
                    double cos = Math.Cos(brCtx.Rotation), sin = Math.Sin(brCtx.Rotation);
                    blockOverrideXf = new Xform2D
                    {
                        M11 = cos * sx,
                        M12 = -sin * sy,
                        M21 = sin * sx,
                        M22 = cos * sy,
                        Dx = brCtx.InsertionPoint.X,
                        Dy = brCtx.InsertionPoint.Y
                    };
                }
                else if (matched is MTextAttributeObjectContextData mtCtx)
                {
                    mtextOverridePos = new XY(mtCtx.InsertPoint.X, mtCtx.InsertPoint.Y);
                    mtextOverrideRot = mtCtx.Rotation;
                }

                // Scale height relative to default annotative representation so paper-space height stays constant
                if (defaultCtx?.Scale != null && defaultCtx.Scale.ScaleFactor > 1e-6 && scope.ActiveScale.ScaleFactor > 1e-6)
                {
                    double ratio = defaultCtx.Scale.ScaleFactor / scope.ActiveScale.ScaleFactor;
                    if (ratio > 0.05 && ratio < 20.0 && Math.Abs(ratio - 1.0) > 0.01)
                        textHeightMultiplier = ratio;
                }
            }
            else
            {
                // Entity is annotative and does NOT support active scale
                visible = scope.AnnoAllVisible;
                textHeightMultiplier = 1.0;
            }
        }
    }
}
