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
        private readonly List<JObject> _checkpoints = new List<JObject>();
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
        public IReadOnlyList<JObject> Checkpoints => _checkpoints;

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

        public JObject Checkpoint(string label = null)
        {
            string lbl = string.IsNullOrWhiteSpace(label) ? ("cp_" + (_checkpoints.Count + 1)) : label.Trim();
            var cp = new JObject
            {
                ["label"] = lbl,
                ["sha256"] = CurrentSha256,
                ["undo_depth"] = _undoStack.Count,
                ["journal_index"] = _journal.Count,
                ["timestamp_utc"] = DateTime.UtcNow.ToString("o")
            };
            _checkpoints.Add(cp);
            _journal.Add(new SessionJournalEntry
            {
                Index = _journal.Count,
                Actions = new List<string> { "checkpoint" },
                Summary = "checkpoint: " + lbl,
                BeforeSha256 = CurrentSha256,
                AfterSha256 = CurrentSha256,
                TimestampUtc = DateTime.UtcNow
            });
            return cp;
        }

        public JObject BuildHistoryJson(string sessionId = null)
        {
            var jArr = new JArray();
            foreach (var e in _journal)
            {
                jArr.Add(new JObject
                {
                    ["index"] = e.Index,
                    ["actions"] = new JArray(e.Actions),
                    ["summary"] = e.Summary ?? "",
                    ["before_sha256"] = e.BeforeSha256 ?? "",
                    ["after_sha256"] = e.AfterSha256 ?? "",
                    ["affected_handles"] = new JArray(e.AffectedHandles),
                    ["timestamp_utc"] = e.TimestampUtc.ToString("o")
                });
            }
            return new JObject
            {
                ["session_id"] = sessionId ?? "",
                ["source_path"] = SourcePath ?? "",
                ["base_sha256"] = BaseSha256 ?? "",
                ["current_sha256"] = CurrentSha256 ?? "",
                ["can_undo"] = CanUndo,
                ["can_redo"] = CanRedo,
                ["undo_count"] = UndoCount,
                ["redo_count"] = RedoCount,
                ["checkpoints"] = new JArray(_checkpoints),
                ["history"] = jArr
            };
        }

        public SessionBatchResult ApplyBatch(JArray operations, CancellationToken ct = default)
        {
            return ApplyBatch(operations, defaultScale: 0.0, reqContext: null, ct: ct);
        }

        public SessionBatchResult ApplyBatch(JArray operations, double defaultScale, JObject reqContext, CancellationToken ct = default)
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
                    workingDoc, operations, defaultScale: defaultScale, ct: ct, warnings: warnings);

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
                    File.Replace(tmpPath, fullOut, null, ignoreMetadataErrors: true);
                else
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

    /// <summary>
    /// Thread-safe bounded LRU store of active DwgEditSession instances keyed by session_id (W3-09).
    /// Supports checkpoint, undo, redo, session_history, close, and stateful operations batches.
    /// </summary>
    internal static class DwgEditSessionStore
    {
        private const int MaxSessions = 16;
        private static readonly object Gate = new object();
        private static readonly Dictionary<string, DwgEditSession> Sessions =
            new Dictionary<string, DwgEditSession>(StringComparer.Ordinal);
        private static readonly LinkedList<string> LruOrder = new LinkedList<string>();

        public static void Clear()
        {
            lock (Gate)
            {
                Sessions.Clear();
                LruOrder.Clear();
            }
        }

        private static void TouchUnlocked(string id)
        {
            LruOrder.Remove(id);
            LruOrder.AddFirst(id);
        }

        private static DwgEditSession GetOrOpen(string sessionId, string filePath, bool allowProxySave, out bool created)
        {
            created = false;
            lock (Gate)
            {
                DwgEditSession existing;
                if (Sessions.TryGetValue(sessionId, out existing))
                {
                    TouchUnlocked(sessionId);
                    return existing;
                }
            }

            if (string.IsNullOrWhiteSpace(filePath))
                throw new ArgumentException("Сессия '" + sessionId + "' не найдена; укажите file_path для открытия новой сессии.");

            var opened = DwgEditSession.Open(filePath, allowProxySave);
            lock (Gate)
            {
                DwgEditSession race;
                if (Sessions.TryGetValue(sessionId, out race))
                {
                    TouchUnlocked(sessionId);
                    return race;
                }
                while (Sessions.Count >= MaxSessions && LruOrder.Last != null)
                {
                    string evict = LruOrder.Last.Value;
                    LruOrder.RemoveLast();
                    Sessions.Remove(evict);
                }
                Sessions[sessionId] = opened;
                LruOrder.AddFirst(sessionId);
                created = true;
                return opened;
            }
        }

        public static JObject HandleModifyRequest(JObject req)
        {
            string sessionId = (req.Value<string>("session_id") ?? "").Trim();
            string sessionAction = (req.Value<string>("session_action") ?? req.Value<string>("action") ?? "").Trim().ToLowerInvariant();
            string filePath = (req.Value<string>("file_path") ?? "").Trim();
            string outPath = (req.Value<string>("output_path") ?? "").Trim();
            bool allowProxySave = req.Value<bool?>("allow_proxy_save") ?? false;
            bool overwriteExisting = req.Value<bool?>("overwrite_existing") ?? true;

            if (sessionAction == "close" || sessionAction == "session_close")
            {
                bool removed;
                lock (Gate)
                {
                    removed = Sessions.Remove(sessionId);
                    LruOrder.Remove(sessionId);
                }
                return new JObject
                {
                    ["session_id"] = sessionId,
                    ["session_action"] = "close",
                    ["closed"] = removed,
                    ["saved"] = false
                };
            }

            bool created;
            var session = GetOrOpen(sessionId, filePath, allowProxySave, out created);

            if (sessionAction == "checkpoint")
            {
                string label = req.Value<string>("checkpoint_label") ?? req.Value<string>("label");
                JObject cp;
                JObject hist;
                lock (Gate)
                {
                    cp = session.Checkpoint(label);
                    hist = session.BuildHistoryJson(sessionId);
                }
                hist["session_action"] = "checkpoint";
                hist["checkpoint"] = cp;
                hist["saved"] = false;
                hist["session_created"] = created;
                return hist;
            }

            if (sessionAction == "session_history" || sessionAction == "history")
            {
                JObject hist;
                lock (Gate)
                {
                    hist = session.BuildHistoryJson(sessionId);
                }
                hist["session_action"] = "session_history";
                hist["saved"] = false;
                hist["session_created"] = created;
                return hist;
            }

            if (sessionAction == "undo" || sessionAction == "redo")
            {
                bool ok;
                JObject hist;
                string exported = "";
                lock (Gate)
                {
                    ok = (sessionAction == "undo") ? session.Undo() : session.Redo();
                    if (!ok)
                    {
                        throw new InvalidOperationException(
                            sessionAction == "undo"
                                ? "Нечего откатывать: стек undo сессии '" + sessionId + "' пуст."
                                : "Нечего повторять: стек redo сессии '" + sessionId + "' пуст.");
                    }
                    if (!string.IsNullOrEmpty(outPath))
                    {
                        exported = session.ExportPreviewDraft(outPath, overwriteExisting);
                        AiDwgCore.Spatial.SpatialIndexer.ClearCache();
                    }
                    hist = session.BuildHistoryJson(sessionId);
                }
                hist["session_action"] = sessionAction;
                hist["ok"] = true;
                hist["saved"] = !string.IsNullOrEmpty(exported);
                if (!string.IsNullOrEmpty(exported))
                    hist["output_path"] = exported;
                return hist;
            }

            var ops = req["operations"] as JArray;
            if (ops == null || ops.Count == 0)
            {
                throw new ArgumentException("Укажите operations или session_action ('checkpoint'|'undo'|'redo'|'session_history'|'close').");
            }

            double defaultScale = GostStandards.ParseScaleDenominator(req["scale"], 0.0);
            SessionBatchResult batch;
            string savedPath = "";
            JObject history;
            lock (Gate)
            {
                batch = session.ApplyBatch(ops, defaultScale, req, CancellationToken.None);
                if (!batch.Success)
                    throw new InvalidOperationException(batch.Error);
                if (!batch.NoEffectiveChanges && !string.IsNullOrEmpty(outPath))
                {
                    savedPath = session.ExportPreviewDraft(outPath, overwriteExisting);
                    AiDwgCore.Spatial.SpatialIndexer.ClearCache();
                }
                history = session.BuildHistoryJson(sessionId);
            }

            var res = batch.Summary != null ? (JObject)batch.Summary.DeepClone() : new JObject();
            res["session_id"] = sessionId;
            res["session_created"] = created;
            res["current_sha256"] = batch.StateSha256;
            res["undo_count"] = history["undo_count"];
            res["redo_count"] = history["redo_count"];
            res["can_undo"] = history["can_undo"];
            res["can_redo"] = history["can_redo"];
            res["saved"] = !string.IsNullOrEmpty(savedPath);
            if (!string.IsNullOrEmpty(savedPath))
                res["output_path"] = savedPath;
            return res;
        }
    }
}
