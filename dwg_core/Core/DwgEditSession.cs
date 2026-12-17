using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using System.Threading;
using ACadSharp;
using ACadSharp.IO;
using AiDwgCore.Builder;
using AiDwgCore.Spatial;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    internal sealed class SessionJournalEntry
    {
        public int Index;
        public List<string> Actions = new List<string>();
        public string Summary;
        public string BeforeSha256;
        public string AfterSha256;
        public List<string> AffectedHandles = new List<string>();
        public DateTime TimestampUtc;
    }

    internal sealed class SessionBatchResult
    {
        public bool Success;
        public bool NoEffectiveChanges;
        public bool Cancelled;
        public int FailedOperationIndex = -1;
        public string Error = "";
        public JObject Summary;
        public string StateSha256 = "";
    }

    /// <summary>
    /// CAD04 atomic DWG edit session with base revision pinning, proxy/unsupported-object guard,
    /// isolated working copies per batch, preview draft export, undo/redo stacks, and operation journal.
    /// Never modifies SourcePath in place.
    /// </summary>
    internal sealed class DwgEditSession
    {
        private readonly Stack<byte[]> _undoStack = new Stack<byte[]>();
        private readonly Stack<byte[]> _redoStack = new Stack<byte[]>();
        private readonly List<SessionJournalEntry> _journal = new List<SessionJournalEntry>();
        private byte[] _currentSnapshot;

        public string SourcePath { get; private set; }
        public string BaseSha256 { get; private set; }
        public string CurrentSha256 { get; private set; }
        public bool HasProxies { get; private set; }
        public bool AllowProxySave { get; private set; }
        public bool CanUndo => _undoStack.Count > 0;
        public bool CanRedo => _redoStack.Count > 0;
        public int UndoCount => _undoStack.Count;
        public int RedoCount => _redoStack.Count;
        public IReadOnlyList<SessionJournalEntry> Journal => _journal;

        private DwgEditSession() { }

        public static DwgEditSession Open(string sourcePath, bool allowProxySave = false)
        {
            if (string.IsNullOrWhiteSpace(sourcePath))
                throw new ArgumentException("Путь к исходному чертежу не задан.");
            string fullSrc = Path.GetFullPath(sourcePath);
            if (!File.Exists(fullSrc))
                throw new FileNotFoundException($"Файл чертежа не найден: {fullSrc}", fullSrc);

            string baseSha = SnapQueryService.ComputeFileSha256Hex(fullSrc);
            var warnings = new List<string>();
            CadDocument doc = DwgHelpers.LoadDocumentFromDisk(fullSrc, warnings);
            var proxies = DwgHelpers.DetectProxies(doc);
            if (proxies.HasProxies && !allowProxySave)
            {
                throw new InvalidOperationException(
                    $"needs_autocad_backend: в чертеже обнаружены прокси-объекты или неподдерживаемые таблицы " +
                    $"(proxies={proxies.ProxyEntityCount}, unknown={proxies.UnknownEntityCount}, complex_tables={proxies.ComplexTableCount}).");
            }

            byte[] snap = SerializeToBytes(doc);
            var session = new DwgEditSession
            {
                SourcePath = fullSrc,
                BaseSha256 = baseSha,
                CurrentSha256 = ComputeBytesSha256Hex(snap),
                HasProxies = proxies.HasProxies,
                AllowProxySave = allowProxySave,
                _currentSnapshot = snap
            };
            return session;
        }

        public SessionBatchResult ApplyBatch(JArray operations, CancellationToken ct = default)
        {
            if (operations == null || operations.Count == 0)
            {
                return new SessionBatchResult
                {
                    Success = false,
                    Error = "Укажите непустой массив operations.",
                    StateSha256 = CurrentSha256
                };
            }

            if (ct.IsCancellationRequested)
            {
                return new SessionBatchResult
                {
                    Success = false,
                    Cancelled = true,
                    FailedOperationIndex = 0,
                    Error = "Операция отменена пользователем.",
                    StateSha256 = CurrentSha256
                };
            }

            try
            {
                CadDocument workingDoc = DeserializeFromBytes(_currentSnapshot);
                var warnings = new List<string>();
                JObject summary = DwgGeometryModifier.ApplyOperationsToDocument(
                    workingDoc, operations, defaultScale: 0.0, ct: ct, warnings: warnings);

                if (summary.Value<bool>("no_effective_changes"))
                {
                    return new SessionBatchResult
                    {
                        Success = true,
                        NoEffectiveChanges = true,
                        Summary = summary,
                        StateSha256 = CurrentSha256
                    };
                }

                byte[] nextSnap = SerializeToBytes(workingDoc);
                string nextSha = ComputeBytesSha256Hex(nextSnap);
                string beforeSha = CurrentSha256;

                _undoStack.Push(_currentSnapshot);
                _redoStack.Clear();
                _currentSnapshot = nextSnap;
                CurrentSha256 = nextSha;

                var actions = new List<string>();
                foreach (var op in operations.OfType<JObject>())
                {
                    string act = (op.Value<string>("action") ?? op.Value<string>("op") ?? "").Trim();
                    if (!string.IsNullOrEmpty(act)) actions.Add(act);
                }
                var handles = new List<string>();
                if (summary["changed_handles"] is JArray chArr)
                {
                    foreach (var h in chArr)
                    {
                        string hs = h?.ToString();
                        if (!string.IsNullOrEmpty(hs)) handles.Add(hs);
                    }
                }

                _journal.Add(new SessionJournalEntry
                {
                    Index = _journal.Count,
                    Actions = actions,
                    Summary = $"ops={actions.Count}; added={summary.Value<int>("added_count")}; deleted={summary.Value<int>("deleted_count")}; transformed={summary.Value<int>("transformed_count")}",
                    BeforeSha256 = beforeSha,
                    AfterSha256 = nextSha,
                    AffectedHandles = handles,
                    TimestampUtc = DateTime.UtcNow
                });

                return new SessionBatchResult
                {
                    Success = true,
                    NoEffectiveChanges = false,
                    Summary = summary,
                    StateSha256 = nextSha
                };
            }
            catch (OperationCanceledException)
            {
                return new SessionBatchResult
                {
                    Success = false,
                    Cancelled = true,
                    FailedOperationIndex = -1,
                    Error = "Пакет правок отменён — изменения не применены.",
                    StateSha256 = CurrentSha256
                };
            }
            catch (Exception ex)
            {
                int idx = -1;
                if (ex.Data != null && ex.Data.Contains("FailedOperationIndex") && ex.Data["FailedOperationIndex"] is int fi)
                    idx = fi;
                else
                {
                    var m = Regex.Match(ex.Message ?? "", @"operations\[(\d+)\]");
                    if (m.Success && int.TryParse(m.Groups[1].Value, out int parsed))
                        idx = parsed;
                }

                return new SessionBatchResult
                {
                    Success = false,
                    Cancelled = false,
                    FailedOperationIndex = idx,
                    Error = ex.Message,
                    StateSha256 = CurrentSha256
                };
            }
        }

        public bool Undo()
        {
            if (_undoStack.Count == 0) return false;
            string beforeSha = CurrentSha256;
            byte[] prev = _undoStack.Pop();
            _redoStack.Push(_currentSnapshot);
            _currentSnapshot = prev;
            CurrentSha256 = ComputeBytesSha256Hex(_currentSnapshot);
            _journal.Add(new SessionJournalEntry
            {
                Index = _journal.Count,
                Actions = new List<string> { "undo" },
                Summary = "Откат предыдущего пакета операций",
                BeforeSha256 = beforeSha,
                AfterSha256 = CurrentSha256,
                TimestampUtc = DateTime.UtcNow
            });
            return true;
        }

        public bool Redo()
        {
            if (_redoStack.Count == 0) return false;
            string beforeSha = CurrentSha256;
            byte[] next = _redoStack.Pop();
            _undoStack.Push(_currentSnapshot);
            _currentSnapshot = next;
            CurrentSha256 = ComputeBytesSha256Hex(_currentSnapshot);
            _journal.Add(new SessionJournalEntry
            {
                Index = _journal.Count,
                Actions = new List<string> { "redo" },
                Summary = "Повтор отменённого пакета операций",
                BeforeSha256 = beforeSha,
                AfterSha256 = CurrentSha256,
                TimestampUtc = DateTime.UtcNow
            });
            return true;
        }

        public string ExportPreviewDraft(string draftPath, bool overwriteExisting = true)
        {
            return WriteSnapshotAtomic(draftPath, overwriteExisting, verifyBaseRevision: false);
        }

        public string CommitToCopy(string outputPath, bool overwriteExisting = false, bool verifyBaseRevision = true)
        {
            return WriteSnapshotAtomic(outputPath, overwriteExisting, verifyBaseRevision);
        }

        private string WriteSnapshotAtomic(string targetPath, bool overwriteExisting, bool verifyBaseRevision)
        {
            if (string.IsNullOrWhiteSpace(targetPath))
                throw new ArgumentException("Целевой путь записи не задан.");

            string fullOut = Path.GetFullPath(targetPath);
            if (string.Equals(fullOut, SourcePath, StringComparison.OrdinalIgnoreCase))
                throw new InvalidOperationException("Запись поверх исходного чертежа в сессии запрещена (требуется отдельная копия).");

            if (!overwriteExisting && File.Exists(fullOut))
                throw new IOException($"Целевой файл уже существует и перезапись запрещена: {fullOut}");

            if (verifyBaseRevision)
            {
                if (!File.Exists(SourcePath))
                    throw new FileNotFoundException($"Исходный чертёж удалён или перемещён: {SourcePath}", SourcePath);
                string currentSourceSha = SnapQueryService.ComputeFileSha256Hex(SourcePath);
                if (!string.Equals(currentSourceSha, BaseSha256, StringComparison.OrdinalIgnoreCase))
                {
                    throw new InvalidOperationException(
                        $"stale_revision: исходный чертёж изменился на диске (ожидалась ревизия '{BaseSha256}', фактическая '{currentSourceSha}').");
                }
            }

            string dir = Path.GetDirectoryName(fullOut);
            if (!string.IsNullOrEmpty(dir))
                Directory.CreateDirectory(dir);

            string ext = Path.GetExtension(fullOut);
            if (string.IsNullOrEmpty(ext)) ext = ".dwg";
            string tmpPath = Path.Combine(dir ?? Path.GetTempPath(), $".aidwg_session_tmp_{Guid.NewGuid():N}{ext}");
            try
            {
                File.WriteAllBytes(tmpPath, _currentSnapshot);
                var fi = new FileInfo(tmpPath);
                if (!fi.Exists || fi.Length <= 0)
                    throw new IOException("Записанный временный снимок DWG пуст.");

                if (!overwriteExisting && File.Exists(fullOut))
                    throw new IOException($"Целевой файл уже существует и перезапись запрещена: {fullOut}");
                if (overwriteExisting && File.Exists(fullOut))
                    File.Delete(fullOut);
                File.Move(tmpPath, fullOut);
                return fullOut;
            }
            finally
            {
                try { if (File.Exists(tmpPath)) File.Delete(tmpPath); } catch { }
            }
        }

        private static byte[] SerializeToBytes(CadDocument doc)
        {
            if (doc.Header.Version < ACadVersion.AC1015)
                doc.Header.Version = ACadVersion.AC1032;
            using (var ms = new MemoryStream())
            {
                using (var writer = new DwgWriter(ms, doc))
                    writer.Write();
                return ms.ToArray();
            }
        }

        private static CadDocument DeserializeFromBytes(byte[] bytes)
        {
            using (var ms = new MemoryStream(bytes, writable: false))
                return DwgReader.Read(ms, null);
        }

        private static string ComputeBytesSha256Hex(byte[] bytes)
        {
            if (bytes == null || bytes.Length == 0) return "";
            using (var sha = SHA256.Create())
                return BitConverter.ToString(sha.ComputeHash(bytes)).Replace("-", "").ToLowerInvariant();
        }
    }
}
