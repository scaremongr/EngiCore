using System;
using Newtonsoft.Json.Linq;
using System.Collections.Generic;

namespace AiDwgCore.Core
{
    /// <summary>
    /// What the caller of a drawing operation must be told: warnings, values the engine chose itself, and input that
    /// could not be read. Bound to the thread of the operation, so generators need no extra parameters.
    /// </summary>
    internal static class BuildNotes
    {
        [ThreadStatic] private static List<string> _warnings;
        [ThreadStatic] private static List<string> _assumptions;
        [ThreadStatic] private static List<string> _badInput;

        private sealed class Restore : IDisposable
        {
            private readonly List<string> _w = _warnings, _a = _assumptions, _b = _badInput;
            public void Dispose() { _warnings = _w; _assumptions = _a; _badInput = _b; }
        }

        /// <summary>What the sheets of one pass need. BuildDrawing repeats the pass until the drawing is made for that scale.</summary>
        internal sealed class SheetFit
        {
            public double Scale;
            public string Format;
            public bool ChangeFormat;
        }

        /// <summary>Set only while the drawing can still be made again at another scale.</summary>
        [ThreadStatic] internal static SheetFit Fit;

        internal static IDisposable Scope(List<string> warnings, List<string> assumptions = null)
        {
            var restore = new Restore();
            _warnings = warnings;
            _assumptions = assumptions;
            _badInput = null;
            return restore;
        }

        internal static void Warn(string text) => AddOnce(_warnings, text);

        /// <summary>A value drawn on the sheet that the request did not give.</summary>
        internal static void Assume(string text) => AddOnce(_assumptions ?? _warnings, text);

        /// <summary>Collects unreadable input of one object instead of reporting it at once.</summary>
        internal static IDisposable CollectBadInput(out List<string> collected)
        {
            var restore = new Restore();
            collected = _badInput = new List<string>();
            return restore;
        }

        internal static void Unreadable(string raw)
        {
            string shown = raw != null && raw.Length > 40 ? raw.Substring(0, 40) + "…" : raw;
            if (_badInput != null) AddOnce(_badInput, $"«{shown}» не число и не точка");
            else Warn($"Значение «{shown}» не число и не точка, вместо него взято значение по умолчанию.");
        }

        /// <summary>Only objects described field by field require a point; generators have their own defaults.</summary>
        internal static void Missing(string what) => AddOnce(_badInput, what);

        /// <summary>A positive size from the first given key, or the default, which is then listed as an assumption.</summary>
        internal static double Size(JObject o, double fallback, string what, params string[] keys)
        {
            foreach (var key in keys)
            {
                var t = o?[key];
                if (t == null || t.Type == JTokenType.Null) continue;
                double v = Builder.PrimitiveBuilder.ToDouble(t, double.NaN);
                if (v > 0) return v;
                Warn($"{what}: «{t}» не положительное число, взято {Show(fallback)}.");
                return fallback;
            }
            Assume($"{what}: {Show(fallback)}, в запросе не задано");
            return fallback;
        }

        internal static string Text(JObject o, string fallback, string what, params string[] keys)
        {
            foreach (var key in keys)
            {
                string s = o?.Value<string>(key);
                if (!string.IsNullOrWhiteSpace(s)) return s.Trim();
            }
            Assume($"{what}: {fallback}, в запросе не задано");
            return fallback;
        }

        private static string Show(double v) => v.ToString("0.###", System.Globalization.CultureInfo.InvariantCulture).Replace('.', ',');

        private static void AddOnce(List<string> list, string text)
        {
            if (list != null && !list.Contains(text)) list.Add(text);
        }
    }
}
