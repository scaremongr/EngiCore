using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using ACadSharp;
using ACadSharp.Entities;
using ACadSharp.Objects;
using AiDwgCore.Rendering;
using AiDwgCore.Spatial;

namespace AiDwgCore.Core
{
    /// <summary>
    /// W3-03: Dynamic AutoCAD FIELD evaluator supporting ACAD_FIELD dictionaries and raw
    /// %<\AcVar ...>%, %<\AcObjProp ...>%, and %<\AcExpr ...>% expressions with precision,
    /// unit conversion (%ct8[...]), prefix/suffix (%ps[...]), and decimal separator (%ds...).
    /// </summary>
    internal static class DwgFieldEvaluator
    {
        private static readonly Regex FieldExprRegex = new Regex(
            @"%<\\([^%]+?)>%",
            RegexOptions.Compiled);

        private static readonly Regex FormatSwitchRegex = new Regex(
            @"\\f\s*""([^""]*)""",
            RegexOptions.IgnoreCase | RegexOptions.Compiled);

        private static readonly Regex ObjIdRegex = new Regex(
            @"Object\(\s*%<\\_ObjId\s+(\d+)>%\s*\)\.([A-Za-z0-9_]+)",
            RegexOptions.IgnoreCase | RegexOptions.Compiled);

        public static string ResolveEntityText(
            Entity ent,
            string rawText,
            CadDocument doc = null,
            string activeLayoutName = null)
        {
            string input = rawText ?? string.Empty;
            bool hasFieldTag = input.IndexOf("%<\\", StringComparison.Ordinal) >= 0;
            bool isPlaceholder = input == "----" || input == "####" || string.IsNullOrWhiteSpace(input);
            bool hasFieldDict = ent?.XDictionary != null &&
                                ent.XDictionary.TryGetEntry("ACAD_FIELD", out CadDictionary _);

            if (!hasFieldTag && !hasFieldDict)
                return input;

            CadDocument effDoc = doc ?? ent?.Document;

            if (hasFieldDict && ent.XDictionary.TryGetEntry("ACAD_FIELD", out CadDictionary fieldDict) && fieldDict != null)
            {
                Field rootField = null;
                if (fieldDict.TryGetEntry("TEXT", out Field textField) && textField != null)
                    rootField = textField;
                else
                    rootField = fieldDict.OfType<Field>().FirstOrDefault();

                if (rootField != null)
                {
                    bool needsEval = hasFieldTag || isPlaceholder ||
                                     (!rootField.FieldStateFlags.HasFlag(FieldStateFlags.Evaluated) &&
                                      !rootField.FieldStateFlags.HasFlag(FieldStateFlags.Cached));
                    if (needsEval)
                    {
                        string eval = EvaluateFieldObject(rootField, effDoc, activeLayoutName, 0);
                        if (!string.IsNullOrEmpty(eval) && eval.IndexOf("%<\\", StringComparison.Ordinal) < 0)
                            return eval;
                    }
                }
            }

            if (hasFieldTag)
            {
                string eval = EvaluateFieldString(input, null, effDoc, activeLayoutName, 0);
                if (!string.IsNullOrEmpty(eval))
                    return eval;
            }

            return input;
        }

        private static string EvaluateFieldObject(Field field, CadDocument doc, string activeLayoutName, int depth)
        {
            if (field == null || depth > 8) return string.Empty;
            string code = field.FieldCode ?? string.Empty;
            if (!string.IsNullOrWhiteSpace(code))
            {
                string evaluated = EvaluateFieldString(code, field, doc, activeLayoutName, depth + 1);
                if (!string.IsNullOrEmpty(evaluated) && evaluated.IndexOf("%<\\", StringComparison.Ordinal) < 0)
                    return evaluated;
            }

            // Fallback to cached Field.Value if available
            try
            {
                if (field.Value != null)
                {
                    if (!string.IsNullOrEmpty(field.Value.FormattedValue))
                        return field.Value.FormattedValue;
                    if (field.Value.Value != null)
                        return field.Value.Value.ToString();
                }
            }
            catch { }

            return string.Empty;
        }

        internal static string EvaluateFieldString(
            string expr,
            Field fieldObj,
            CadDocument doc,
            string activeLayoutName,
            int depth)
        {
            if (string.IsNullOrEmpty(expr) || depth > 8) return expr ?? string.Empty;

            // Evaluate innermost %<\...>% expressions iteratively to support nested \AcExpr(\AcObjProp)
            string cur = expr;
            for (int pass = 0; pass < 8; pass++)
            {
                int start = FindInnermostFieldToken(cur, out int end);
                if (start < 0) break;
                string body = cur.Substring(start + 2, end - start - 4); // strip %< and >%
                string replacement = EvaluateSingleFieldBody(body, fieldObj, doc, activeLayoutName, depth + 1);
                if (replacement == null)
                    break;
                cur = cur.Substring(0, start) + replacement + cur.Substring(end);
            }
            return cur;
        }

        private static int FindInnermostFieldToken(string s, out int endExclusive)
        {
            endExclusive = -1;
            var stack = new Stack<int>();
            for (int i = 0; i < s.Length - 1; i++)
            {
                if (s[i] == '%' && s[i + 1] == '<')
                {
                    stack.Push(i);
                    i++;
                }
                else if (s[i] == '>' && s[i + 1] == '%' && stack.Count > 0)
                {
                    int open = stack.Pop();
                    int close = i + 2;
                    string inner = s.Substring(open + 2, close - open - 4).TrimStart();
                    if (inner.StartsWith("\\_ObjId ", StringComparison.OrdinalIgnoreCase))
                        continue;
                    endExclusive = close;
                    return open;
                }
            }
            return -1;
        }

        private static string EvaluateSingleFieldBody(
            string body,
            Field fieldObj,
            CadDocument doc,
            string activeLayoutName,
            int depth)
        {
            if (string.IsNullOrWhiteSpace(body)) return string.Empty;
            string trimmed = body.Trim();
            if (trimmed.StartsWith("\\", StringComparison.Ordinal))
                trimmed = trimmed.Substring(1);

            string fmt = string.Empty;
            var fm = FormatSwitchRegex.Match(trimmed);
            if (fm.Success)
            {
                fmt = fm.Groups[1].Value;
                trimmed = trimmed.Remove(fm.Index, fm.Length).Trim();
            }

            // 1. \AcVar <varName>
            if (trimmed.StartsWith("AcVar ", StringComparison.OrdinalIgnoreCase))
            {
                string varName = trimmed.Substring(6).Trim();
                return EvaluateAcVar(varName, fmt, doc, activeLayoutName);
            }

            // 2. \AcObjProp Object(...).Property  OR  \AcObjProp <Property> (using fieldObj.CadObjects)
            if (trimmed.StartsWith("AcObjProp ", StringComparison.OrdinalIgnoreCase))
            {
                string rest = trimmed.Substring(10).Trim();
                return EvaluateAcObjProp(rest, fmt, fieldObj, doc);
            }

            // 3. \AcExpr (<arith>)
            if (trimmed.StartsWith("AcExpr ", StringComparison.OrdinalIgnoreCase))
            {
                string exprText = trimmed.Substring(7).Trim();
                if (exprText.StartsWith("(") && exprText.EndsWith(")"))
                    exprText = exprText.Substring(1, exprText.Length - 2).Trim();
                if (TryEvalArithmetic(exprText, out double val))
                    return FormatNumericValue(val, fmt);
                return exprText;
            }

            // 4. Child placeholder reference (\_FldIdx N)
            if (trimmed.StartsWith("_FldIdx ", StringComparison.OrdinalIgnoreCase) && fieldObj?.Children != null)
            {
                if (int.TryParse(trimmed.Substring(8).Trim(), out int idx))
                {
                    var childList = fieldObj.Children.ToList();
                    if (idx >= 0 && idx < childList.Count)
                        return EvaluateFieldObject(childList[idx], doc, activeLayoutName, depth + 1);
                }
            }

            // 5. Internal ObjId token (preserved verbatim until parent \AcObjProp consumes it)
            if (trimmed.StartsWith("_ObjId ", StringComparison.OrdinalIgnoreCase))
                return "%<\\" + trimmed + ">%";

            return null;
        }

        private static string EvaluateAcVar(string varName, string fmt, CadDocument doc, string activeLayoutName)
        {
            if (string.IsNullOrWhiteSpace(varName)) return string.Empty;
            string v = varName.Trim();
            string vUpper = v.ToUpperInvariant();

            switch (vUpper)
            {
                case "CTAB":
                    return !string.IsNullOrWhiteSpace(activeLayoutName) ? activeLayoutName : "Model";

                case "CANNOSCALE":
                    return AnnotativeScaleContext.ActiveScale?.Name ??
                           AnnotativeScaleContext.ResolveModelAnnotationScale(doc)?.Name ??
                           "1:1";

                case "FILENAME":
                    {
                        string path = doc?.SummaryInfo?.HyperlinkBase ?? string.Empty;
                        if (string.IsNullOrEmpty(path)) return string.Empty;
                        bool wantPath = fmt.IndexOf("fn1", StringComparison.OrdinalIgnoreCase) >= 0 || fmt.IndexOf("fn3", StringComparison.OrdinalIgnoreCase) >= 0 || fmt.IndexOf("fn7", StringComparison.OrdinalIgnoreCase) >= 0;
                        bool wantName = fmt.IndexOf("fn2", StringComparison.OrdinalIgnoreCase) >= 0 || fmt.IndexOf("fn3", StringComparison.OrdinalIgnoreCase) >= 0 || fmt.IndexOf("fn6", StringComparison.OrdinalIgnoreCase) >= 0 || fmt.IndexOf("fn7", StringComparison.OrdinalIgnoreCase) >= 0;
                        bool wantExt = fmt.IndexOf("fn4", StringComparison.OrdinalIgnoreCase) >= 0 || fmt.IndexOf("fn6", StringComparison.OrdinalIgnoreCase) >= 0 || fmt.IndexOf("fn7", StringComparison.OrdinalIgnoreCase) >= 0;
                        if (!wantPath && !wantName && !wantExt) return Path.GetFileName(path);
                        string dir = wantPath ? (Path.GetDirectoryName(path) ?? "") : "";
                        string name = wantName ? Path.GetFileNameWithoutExtension(path) : "";
                        string ext = wantExt ? Path.GetExtension(path) : "";
                        return Path.Combine(dir, name + ext);
                    }

                case "DATE":
                case "PLOTDATE":
                    return FormatDateValue(DateTime.Now, fmt);
                case "SAVEDATE":
                    return FormatDateValue(doc?.Header?.UpdateDateTime ?? DateTime.Now, fmt);
                case "CREATEDATE":
                    return FormatDateValue(doc?.Header?.CreateDateTime ?? DateTime.Now, fmt);

                case "TITLE":
                    return doc?.SummaryInfo?.Title ?? string.Empty;
                case "AUTHOR":
                    return doc?.SummaryInfo?.Author ?? string.Empty;
                case "SUBJECT":
                    return doc?.SummaryInfo?.Subject ?? string.Empty;
                case "COMMENTS":
                    return doc?.SummaryInfo?.Comments ?? string.Empty;
                case "KEYWORDS":
                    return doc?.SummaryInfo?.Keywords ?? string.Empty;
                case "LASTSAVEDBY":
                    return doc?.SummaryInfo?.LastSavedBy ?? string.Empty;

                case "LTSCALE":
                    return FormatNumericValue(doc?.Header?.LineTypeScale ?? 1.0, fmt);
                case "DIMSCALE":
                    return FormatNumericValue(doc?.Header?.DimensionScaleFactor ?? 1.0, fmt);
                case "INSUNITS":
                    return doc?.Header?.InsUnits.ToString() ?? string.Empty;
            }

            if (v.StartsWith("CustomProperty.", StringComparison.OrdinalIgnoreCase) && doc?.SummaryInfo?.Properties != null)
            {
                string key = v.Substring("CustomProperty.".Length).Trim();
                if (doc.SummaryInfo.Properties.TryGetValue(key, out var pval))
                    return pval ?? string.Empty;
            }

            return string.Empty;
        }

        private static string EvaluateAcObjProp(string rest, string fmt, Field fieldObj, CadDocument doc)
        {
            Entity target = null;
            string propName = rest;

            var m = ObjIdRegex.Match(rest);
            if (m.Success)
            {
                string idStr = m.Groups[1].Value;
                propName = m.Groups[2].Value;
                if (ulong.TryParse(idStr, NumberStyles.Integer, CultureInfo.InvariantCulture, out ulong decHandle))
                    target = FindEntityByHandle(doc, decHandle);
                if (target == null && ulong.TryParse(idStr, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out ulong hexHandle))
                    target = FindEntityByHandle(doc, hexHandle);
            }
            else if (rest.Contains("."))
            {
                int dot = rest.LastIndexOf('.');
                propName = rest.Substring(dot + 1).Trim();
            }

            if (target == null && fieldObj?.CadObjects != null)
                target = fieldObj.CadObjects.OfType<Entity>().FirstOrDefault();

            if (target == null)
                return null;

            string pUpper = propName.ToUpperInvariant();
            switch (pUpper)
            {
                case "AREA":
                    if (TryComputeEntityArea(target, out double area))
                        return FormatNumericValue(area, fmt);
                    break;
                case "LENGTH":
                case "CIRCUMFERENCE":
                case "ARCLENGTH":
                    if (TryComputeEntityLength(target, out double len))
                        return FormatNumericValue(len, fmt);
                    break;
                case "RADIUS":
                    if (target is Circle cr) return FormatNumericValue(cr.Radius, fmt);
                    if (target is Arc ar) return FormatNumericValue(ar.Radius, fmt);
                    break;
                case "DIAMETER":
                    if (target is Circle cd) return FormatNumericValue(cd.Radius * 2.0, fmt);
                    if (target is Arc ad) return FormatNumericValue(ad.Radius * 2.0, fmt);
                    break;
                case "LAYER":
                    return target.Layer?.Name ?? "0";
                case "NAME":
                    if (target is Insert ins) return ins.Block?.Name ?? "";
                    return target.ObjectName ?? "";
                case "TEXTSTRING":
                    if (target is TextEntity te) return te.Value ?? "";
                    if (target is MText mt) return DwgHelpers.CleanMText(mt.Value);
                    break;
            }
            return null;
        }

        private static Entity FindEntityByHandle(CadDocument doc, ulong handle)
        {
            if (doc == null || handle == 0) return null;
            if (doc.ModelSpace?.Entities != null)
            {
                foreach (var e in doc.ModelSpace.Entities)
                    if (e != null && e.Handle == handle) return e;
            }
            foreach (var br in doc.BlockRecords)
            {
                if (br?.Entities == null) continue;
                foreach (var e in br.Entities)
                    if (e != null && e.Handle == handle) return e;
            }
            return null;
        }

        private static bool TryComputeEntityArea(Entity ent, out double area)
        {
            area = 0.0;
            if (ent is LwPolyline lwp)
            {
                area = GeometryMath2D.ComputeExactLwPolylineArea(lwp);
                return true;
            }
            if (ent is Circle cir)
            {
                area = Math.PI * cir.Radius * cir.Radius;
                return true;
            }
            if (ent is Ellipse el)
            {
                double a = Math.Sqrt(el.MajorAxisEndPoint.X * el.MajorAxisEndPoint.X + el.MajorAxisEndPoint.Y * el.MajorAxisEndPoint.Y);
                double b = a * el.RadiusRatio;
                area = Math.PI * a * b;
                return true;
            }
            return false;
        }

        private static bool TryComputeEntityLength(Entity ent, out double len)
        {
            len = 0.0;
            if (ent is Line ln)
            {
                double dx = ln.EndPoint.X - ln.StartPoint.X;
                double dy = ln.EndPoint.Y - ln.StartPoint.Y;
                double dz = ln.EndPoint.Z - ln.StartPoint.Z;
                len = Math.Sqrt(dx * dx + dy * dy + dz * dz);
                return true;
            }
            if (ent is LwPolyline lwp)
            {
                len = GeometryMath2D.ComputeExactLwPolylineLength(lwp);
                return true;
            }
            if (ent is Circle cir)
            {
                len = 2.0 * Math.PI * cir.Radius;
                return true;
            }
            if (ent is Arc arc)
            {
                double sweep = arc.EndAngle - arc.StartAngle;
                while (sweep <= 0) sweep += 2.0 * Math.PI;
                len = arc.Radius * sweep;
                return true;
            }
            return false;
        }

        private static string FormatDateValue(DateTime dt, string fmt)
        {
            if (string.IsNullOrWhiteSpace(fmt))
                return dt.ToString("dd.MM.yyyy", CultureInfo.InvariantCulture);
            // Convert common AutoCAD date tokens to .NET format
            string netFmt = fmt.Replace("YYYY", "yyyy").Replace("YY", "yy").Replace("DD", "dd");
            try { return dt.ToString(netFmt, CultureInfo.InvariantCulture); }
            catch { return dt.ToString("dd.MM.yyyy", CultureInfo.InvariantCulture); }
        }

        internal static string FormatNumericValue(double value, string fmt)
        {
            double v = value;
            int precision = -1;
            string prefix = string.Empty;
            string suffix = string.Empty;
            string decSep = ".";

            if (!string.IsNullOrEmpty(fmt))
            {
                var ct8 = Regex.Match(fmt, @"%ct8\[([^\]]+)\]", RegexOptions.IgnoreCase);
                if (ct8.Success && double.TryParse(ct8.Groups[1].Value, NumberStyles.Float, CultureInfo.InvariantCulture, out double factor))
                    v *= factor;

                var pr = Regex.Match(fmt, @"%pr(\d+)", RegexOptions.IgnoreCase);
                if (pr.Success && int.TryParse(pr.Groups[1].Value, out int p))
                    precision = Math.Max(0, Math.Min(8, p));

                var ps = Regex.Match(fmt, @"%ps\[([^,\]]*),([^\]]*)\]", RegexOptions.IgnoreCase);
                if (ps.Success)
                {
                    prefix = ps.Groups[1].Value;
                    suffix = ps.Groups[2].Value;
                }

                var ds = Regex.Match(fmt, @"%ds([^\\%]+)");
                if (ds.Success && ds.Groups[1].Value.Length == 1)
                    decSep = ds.Groups[1].Value;
            }

            string numStr = precision >= 0
                ? v.ToString("F" + precision, CultureInfo.InvariantCulture)
                : v.ToString("G6", CultureInfo.InvariantCulture);
            if (decSep != ".") numStr = numStr.Replace(".", decSep);
            return prefix + numStr + suffix;
        }

        private static bool TryEvalArithmetic(string expr, out double result)
        {
            result = 0.0;
            if (string.IsNullOrWhiteSpace(expr)) return false;
            string s = expr.Replace(",", ".").Replace("pi", Math.PI.ToString(CultureInfo.InvariantCulture));
            int pos = 0;

            void SkipWs() { while (pos < s.Length && char.IsWhiteSpace(s[pos])) pos++; }

            double ParseExpr()
            {
                double x = ParseTerm();
                while (true)
                {
                    SkipWs();
                    if (pos < s.Length && s[pos] == '+') { pos++; x += ParseTerm(); }
                    else if (pos < s.Length && s[pos] == '-') { pos++; x -= ParseTerm(); }
                    else break;
                }
                return x;
            }

            double ParseTerm()
            {
                double x = ParseFactor();
                while (true)
                {
                    SkipWs();
                    if (pos < s.Length && s[pos] == '*') { pos++; x *= ParseFactor(); }
                    else if (pos < s.Length && s[pos] == '/')
                    {
                        pos++;
                        double d = ParseFactor();
                        x = Math.Abs(d) > 1e-12 ? (x / d) : double.NaN;
                    }
                    else break;
                }
                return x;
            }

            double ParseFactor()
            {
                SkipWs();
                if (pos < s.Length && s[pos] == '+') { pos++; return ParseFactor(); }
                if (pos < s.Length && s[pos] == '-') { pos++; return -ParseFactor(); }
                if (pos < s.Length && s[pos] == '(')
                {
                    pos++;
                    double x = ParseExpr();
                    SkipWs();
                    if (pos < s.Length && s[pos] == ')') pos++;
                    return x;
                }
                int start = pos;
                while (pos < s.Length && (char.IsDigit(s[pos]) || s[pos] == '.' || s[pos] == 'e' || s[pos] == 'E' ||
                       ((s[pos] == '+' || s[pos] == '-') && pos > start && (s[pos - 1] == 'e' || s[pos - 1] == 'E'))))
                    pos++;
                if (pos == start) return double.NaN;
                string tok = s.Substring(start, pos - start);
                return double.TryParse(tok, NumberStyles.Float, CultureInfo.InvariantCulture, out double v) ? v : double.NaN;
            }

            double val = ParseExpr();
            SkipWs();
            if (pos != s.Length || double.IsNaN(val) || double.IsInfinity(val))
                return false;
            result = val;
            return true;
        }
    }
}
