using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// Enforces C++-forwarded file read boundaries and UNC/network path blocking inside AiDwgCore
    /// when loading templates, block libraries, XRef underlays, or external operations.
    /// </summary>
    internal sealed class FileBoundaryGuard
    {
        private static readonly bool IsWindows = RuntimeInformation.IsOSPlatform(OSPlatform.Windows);
        private static readonly StringComparison PathComparison =
            IsWindows ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;

        public bool HasReadRoots { get; }
        public bool BlockNetworkPaths { get; }
        public IReadOnlyList<string> AllowedReadRoots { get; }

        private FileBoundaryGuard(bool hasReadRoots, bool blockNetworkPaths, List<string> allowedReadRoots)
        {
            HasReadRoots = hasReadRoots;
            BlockNetworkPaths = blockNetworkPaths;
            AllowedReadRoots = allowedReadRoots;
        }

        public static FileBoundaryGuard FromRequest(JObject req)
        {
            if (req == null)
                return new FileBoundaryGuard(false, false, new List<string>());

            bool blockNet = req.Value<bool?>("_block_network_paths") ?? false;
            var arr = req["_allowed_read_roots"] as JArray;
            bool hasRoots = arr != null;
            var roots = new List<string>();
            if (arr != null)
            {
                foreach (var tok in arr)
                {
                    string raw = tok?.ToString()?.Trim();
                    if (string.IsNullOrWhiteSpace(raw) || IsNetworkOrUncPath(raw))
                        continue;
                    string canon = ResolveCanonicalPath(raw);
                    if (!string.IsNullOrWhiteSpace(canon) &&
                        !roots.Exists(x => string.Equals(x, canon, PathComparison)))
                    {
                        roots.Add(canon);
                    }
                }
            }
            return new FileBoundaryGuard(hasRoots, blockNet, roots);
        }

        public static bool IsNetworkOrUncPath(string rawPath)
        {
            if (string.IsNullOrWhiteSpace(rawPath)) return false;
            string t = rawPath.Trim();

            if (t.StartsWith("file://", StringComparison.OrdinalIgnoreCase))
            {
                if (Uri.TryCreate(t, UriKind.Absolute, out Uri uri) && uri.IsFile)
                {
                    if (!string.IsNullOrWhiteSpace(uri.Host) &&
                        !string.Equals(uri.Host, "localhost", StringComparison.OrdinalIgnoreCase))
                        return true;
                    return IsNetworkOrUncPath(uri.LocalPath);
                }
                return true;
            }

            string back = t.Replace('/', '\\');
            if (back.StartsWith(@"\\?\UNC\", StringComparison.OrdinalIgnoreCase))
                return true;

            if (back.StartsWith(@"\\?\") || back.StartsWith(@"\\.\"))
            {
                if (back.StartsWith(@"\\?\") && back.Length >= 6 &&
                    char.IsLetter(back[4]) && back[5] == ':')
                {
                    return false;
                }
                return true;
            }

            return back.StartsWith(@"\\");
        }

        public bool IsReadAllowed(string rawPath, string relativeBaseDir, out string reason)
        {
            reason = null;
            if (string.IsNullOrWhiteSpace(rawPath))
            {
                reason = "Путь к файлу пуст.";
                return false;
            }

            if (BlockNetworkPaths && IsNetworkOrUncPath(rawPath))
            {
                reason = $"Сетевой или UNC-путь запрещён политикой безопасности: {rawPath}";
                return false;
            }

            if (!HasReadRoots)
                return true;

            if (AllowedReadRoots.Count == 0)
            {
                reason = $"Чтение файла «{rawPath}» запрещено: список разрешённых источников пуст.";
                return false;
            }

            string candidate = rawPath.Trim();
            if (!IsWindows)
                candidate = candidate.Replace('\\', '/');
            if (!Path.IsPathRooted(candidate) && !string.IsNullOrWhiteSpace(relativeBaseDir))
                candidate = Path.Combine(relativeBaseDir, candidate);

            if (IsNetworkOrUncPath(candidate))
            {
                reason = $"Сетевой или UNC-путь запрещён политикой границ: {rawPath}";
                return false;
            }

            string canon = ResolveCanonicalPath(candidate);
            if (string.IsNullOrWhiteSpace(canon))
            {
                reason = $"Не удалось канонизировать путь: {rawPath}";
                return false;
            }

            string sep = Path.DirectorySeparatorChar.ToString();
            foreach (string root in AllowedReadRoots)
            {
                if (string.Equals(canon, root, PathComparison))
                    return true;
                string prefix = root.EndsWith(sep, StringComparison.Ordinal) ? root : (root + sep);
                if (canon.StartsWith(prefix, PathComparison))
                    return true;
            }

            reason = $"Доступ к внешнему источнику «{rawPath}» запрещён: путь выходит за пределы разрешённой области чтения.";
            return false;
        }

        public static string ResolveCanonicalPath(string rawPath)
        {
            if (string.IsNullOrWhiteSpace(rawPath)) return "";
            string t = rawPath.Trim();
            if (IsNetworkOrUncPath(t)) return "";

            if (t.StartsWith("file://", StringComparison.OrdinalIgnoreCase) &&
                Uri.TryCreate(t, UriKind.Absolute, out Uri uri) && uri.IsFile)
            {
                t = uri.LocalPath;
            }
            if (IsWindows && t.StartsWith(@"\\?\") && t.Length >= 6 && char.IsLetter(t[4]) && t[5] == ':')
                t = t.Substring(4);
            if (!IsWindows)
                t = t.Replace('\\', '/');

            string full = NormalizeClean(Path.GetFullPath(t));
            if (File.Exists(full) || Directory.Exists(full))
                return CanonicalizeExisting(full);

            // Walk up to nearest existing ancestor so directory junctions / symlinks are still resolved
            var tail = new List<string>();
            string cur = full;
            while (!string.IsNullOrEmpty(cur))
            {
                if (File.Exists(cur) || Directory.Exists(cur))
                {
                    string baseCanon = CanonicalizeExisting(cur);
                    for (int i = tail.Count - 1; i >= 0; i--)
                        baseCanon = Path.Combine(baseCanon, tail[i]);
                    return NormalizeClean(baseCanon);
                }
                string name = Path.GetFileName(cur);
                string parent = Path.GetDirectoryName(cur);
                if (string.IsNullOrEmpty(name) || string.IsNullOrEmpty(parent) ||
                    string.Equals(parent, cur, PathComparison))
                {
                    break;
                }
                tail.Add(name);
                cur = NormalizeClean(parent);
            }
            return full;
        }

        private static string NormalizeClean(string path)
        {
            if (string.IsNullOrWhiteSpace(path)) return "";
            if (!IsWindows)
            {
                string p = path.Replace('\\', '/').Trim();
                while (p.Length > 1 && p.EndsWith("/", StringComparison.Ordinal))
                    p = p.Substring(0, p.Length - 1);
                return p;
            }
            else
            {
                string p = path.Replace('/', '\\').Trim();
                if (p.StartsWith(@"\\?\") && p.Length >= 6 && char.IsLetter(p[4]) && p[5] == ':')
                    p = p.Substring(4);
                while (p.Length > 3 && p.EndsWith("\\", StringComparison.Ordinal))
                    p = p.Substring(0, p.Length - 1);
                return p;
            }
        }

        private static string CanonicalizeExisting(string fullPath)
        {
            if (!IsWindows)
            {
#if NET8_0_OR_GREATER
                return CanonicalizeUnixExisting(fullPath, 0);
#else
                return NormalizeClean(fullPath);
#endif
            }

            const uint FILE_SHARE_ALL = 0x00000001 | 0x00000002 | 0x00000004;
            const uint OPEN_EXISTING = 3;
            const uint FILE_FLAG_BACKUP_SEMANTICS = 0x02000000;
            const uint FILE_NAME_NORMALIZED = 0x0;

            IntPtr h = CreateFileW(fullPath, 0, FILE_SHARE_ALL, IntPtr.Zero, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, IntPtr.Zero);
            if (h != IntPtr.Zero && h != new IntPtr(-1))
            {
                try
                {
                    var sb = new StringBuilder(32768);
                    uint len = GetFinalPathNameByHandleW(h, sb, (uint)sb.Capacity, FILE_NAME_NORMALIZED);
                    if (len > 0 && len < (uint)sb.Capacity)
                    {
                        string res = sb.ToString(0, (int)len);
                        if (!IsNetworkOrUncPath(res))
                            return NormalizeClean(res);
                    }
                }
                finally
                {
                    CloseHandle(h);
                }
            }
            return NormalizeClean(fullPath);
        }

#if NET8_0_OR_GREATER
        private static string CanonicalizeUnixExisting(string fullPath, int depth)
        {
            string norm = NormalizeClean(fullPath);
            if (depth > 16 || string.IsNullOrEmpty(norm))
                return norm;

            try
            {
                FileSystemInfo target = Directory.Exists(norm)
                    ? (FileSystemInfo)Directory.ResolveLinkTarget(norm, returnFinalTarget: true)
                    : File.ResolveLinkTarget(norm, returnFinalTarget: true);
                if (target != null)
                {
                    string resolved = Path.GetFullPath(target.FullName);
                    if (!string.Equals(NormalizeClean(resolved), norm, StringComparison.Ordinal))
                        return CanonicalizeUnixExisting(resolved, depth + 1);
                }
            }
            catch { }

            string parent = Path.GetDirectoryName(norm);
            string name = Path.GetFileName(norm);
            if (!string.IsNullOrEmpty(parent) && !string.IsNullOrEmpty(name))
            {
                string canonParent = CanonicalizeUnixExisting(parent, depth + 1);
                return NormalizeClean(Path.Combine(canonParent, name));
            }
            return norm;
        }
#endif

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr CreateFileW(
            string lpFileName,
            uint dwDesiredAccess,
            uint dwShareMode,
            IntPtr lpSecurityAttributes,
            uint dwCreationDisposition,
            uint dwFlagsAndAttributes,
            IntPtr hTemplateFile);

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern uint GetFinalPathNameByHandleW(
            IntPtr hFile,
            StringBuilder lpszFilePath,
            uint cchFilePath,
            uint dwFlags);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr hObject);
    }
}
