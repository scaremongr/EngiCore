using System;
using System.Collections.Generic;
using System.IO;
using ACadSharp;

namespace AiDwgCore.Core
{
    internal sealed class CachedCadEntry
    {
        public string FullPath;
        public DateTime LastWriteUtc;
        public long FileLength;
        public CadDocument Document;
        public List<string> Warnings;
        public DateTime LastAccessUtc;
        public long EstimatedBytes;
    }

    /// <summary>
    /// In-memory LRU cache of parsed CadDocument instances for --server and batch pipelines,
    /// eliminating repeated disk decompression and DWG parsing across multi-step AI agent loops,
    /// bounded by both entry count AND approximate RAM budget (default 384 MB).
    /// </summary>
    internal sealed class DocumentSessionCache
    {
        private readonly int _maxEntries;
        private readonly long _maxMemoryBytes;
        private readonly Dictionary<string, CachedCadEntry> _map =
            new Dictionary<string, CachedCadEntry>(StringComparer.OrdinalIgnoreCase);

        public int CacheHits { get; private set; }
        public int CacheMisses { get; private set; }
        public int Count => _map.Count;
        public long EstimatedMemoryBytes
        {
            get
            {
                long sum = 0;
                foreach (var kv in _map.Values) sum += kv.EstimatedBytes;
                return sum;
            }
        }

        public DocumentSessionCache(int maxEntries = 10, long maxMemoryBytes = 384L * 1024L * 1024L)
        {
            _maxEntries = Math.Max(2, maxEntries);
            _maxMemoryBytes = Math.Max(32L * 1024L * 1024L, maxMemoryBytes);
        }

        public void Clear()
        {
            _map.Clear();
        }

        public void Invalidate(string path)
        {
            if (string.IsNullOrWhiteSpace(path)) return;
            string full = NormalizePath(path);
            _map.Remove(full);
        }

        public void Put(string path, CadDocument doc, List<string> warnings = null)
        {
            if (string.IsNullOrWhiteSpace(path) || doc == null) return;
            string full = NormalizePath(path);
            if (!File.Exists(full)) return;

            var fi = new FileInfo(full);
            long estBytes = EstimateDocumentMemoryBytes(doc, fi.Length);
            EvictIfNeeded(full, estBytes);
            _map[full] = new CachedCadEntry
            {
                FullPath = full,
                LastWriteUtc = fi.LastWriteTimeUtc,
                FileLength = fi.Length,
                Document = doc,
                Warnings = warnings != null ? new List<string>(warnings) : new List<string>(),
                LastAccessUtc = DateTime.UtcNow,
                EstimatedBytes = estBytes
            };
        }

        /// <summary>
        /// Loads a document for read-only inspection/rendering/spatial queries from cache if fresh.
        /// For mutating operations, set forMutation=true so an independent fresh load is returned
        /// (or updated into cache after save).
        /// </summary>
        public CadDocument GetOrLoad(string path, List<string> warningsOut, bool forMutation = false)
        {
            if (string.IsNullOrWhiteSpace(path))
                throw new ArgumentException("Путь к файлу чертежа не указан.");

            string full = NormalizePath(path);
            if (!File.Exists(full))
                throw new FileNotFoundException("Файл чертежа не найден.", full);

            if (!forMutation && _map.TryGetValue(full, out var entry))
            {
                var fi = new FileInfo(full);
                if (fi.LastWriteTimeUtc == entry.LastWriteUtc && fi.Length == entry.FileLength && entry.Document != null)
                {
                    entry.LastAccessUtc = DateTime.UtcNow;
                    CacheHits++;
                    if (warningsOut != null && entry.Warnings != null)
                        warningsOut.AddRange(entry.Warnings);
                    return entry.Document;
                }
                _map.Remove(full);
            }

            CacheMisses++;
            var loadWarnings = new List<string>();
            var doc = DwgHelpers.LoadDocumentFromDisk(full, loadWarnings);
            if (warningsOut != null)
                warningsOut.AddRange(loadWarnings);

            if (!forMutation)
            {
                Put(full, doc, loadWarnings);
            }
            return doc;
        }

        private void EvictIfNeeded(string incomingKey, long incomingEstBytes)
        {
            _map.Remove(incomingKey);

            // Evict least-recently-used entries until both entry-count AND RAM-budget constraints hold
            while (_map.Count > 0 && (_map.Count >= _maxEntries || (EstimatedMemoryBytes + incomingEstBytes > _maxMemoryBytes)))
            {
                string oldestKey = null;
                DateTime oldestTime = DateTime.MaxValue;
                foreach (var kv in _map)
                {
                    if (kv.Value.LastAccessUtc < oldestTime)
                    {
                        oldestTime = kv.Value.LastAccessUtc;
                        oldestKey = kv.Key;
                    }
                }
                if (oldestKey == null) break;
                _map.Remove(oldestKey);
            }
        }

        private static long EstimateDocumentMemoryBytes(CadDocument doc, long fileLenBytes)
        {
            long entityCount = 0;
            if (doc?.BlockRecords != null)
            {
                foreach (var br in doc.BlockRecords)
                {
                    if (br?.Entities != null)
                        entityCount += br.Entities.Count;
                }
            }
            // Empirical ACadSharp managed heap footprint: ~1.2 KB per CAD entity + 4x compressed DWG size base
            long byEntities = entityCount * 1200L + 512L * 1024L;
            long byFile = Math.Max(fileLenBytes * 4L, 512L * 1024L);
            return Math.Max(byEntities, byFile);
        }

        private static string NormalizePath(string path)
        {
            try { return Path.GetFullPath(path); }
            catch { return path.Trim(); }
        }
    }
}
