using System;
using System.Collections.Generic;
using System.Linq;
using ACadSharp.Entities;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Visible objects that the renderer could not draw, or drew only in part. Without it a sheet with
    /// missing content looks complete to the caller. Scopes nest: an inner scope also reports to the outer one.
    /// </summary>
    internal sealed class DrawReport : IDisposable
    {
        [ThreadStatic]
        private static DrawReport _active;

        private readonly DrawReport _prev;
        private readonly SortedDictionary<string, HashSet<ulong>> _items =
            new SortedDictionary<string, HashSet<ulong>>(StringComparer.Ordinal);

        public DrawReport()
        {
            _prev = _active;
            _active = this;
        }

        public void Dispose() => _active = _prev;

        public bool IsEmpty => _items.Count == 0;

        public static void Add(Entity ent, string reason)
        {
            string key = (ent is UnknownEntity u && !string.IsNullOrEmpty(u.DxfClass?.DxfName) ? u.DxfClass.DxfName
                : ent is ProxyEntity p && !string.IsNullOrEmpty(p.DxfClass?.DxfName) ? p.DxfClass.DxfName
                : ent.GetType().Name) + "|" + reason;
            for (var r = _active; r != null; r = r._prev)
            {
                if (!r._items.TryGetValue(key, out var set)) r._items[key] = set = new HashSet<ulong>();
                set.Add(ent.Handle);
            }
        }

        public JArray ToJson() => new JArray(_items.Select(kv =>
        {
            int bar = kv.Key.IndexOf('|');
            return new JObject
            {
                ["type"] = kv.Key.Substring(0, bar),
                ["reason"] = kv.Key.Substring(bar + 1),
                ["count"] = kv.Value.Count,
                ["handles"] = new JArray(kv.Value.OrderBy(h => h).Take(10).Select(DwgHelpers.FormatHandle))
            };
        }));

        public string Describe() => "не изображены или изображены не полностью: " +
            string.Join("; ", _items.Select(kv => $"{kv.Key.Replace("|", " (")}) - {kv.Value.Count} шт."));
    }
}
