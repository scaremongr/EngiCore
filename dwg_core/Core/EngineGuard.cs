using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using ACadSharp;
using ACadSharp.Entities;
using CSMath;

namespace AiDwgCore.Core
{
    /// <summary>What a damaged or hostile drawing must not be able to do to the engine process.</summary>
    internal static class EngineGuard
    {
        private const long MaxMemoryBytes = 4L * 1024 * 1024 * 1024;

        /// <summary>
        /// Stops the process before it takes the memory of the whole computer. <paramref name="reply"/> gets the error text
        /// and must send it to the caller; the caller starts a new process for the next request.
        /// </summary>
        public static void WatchMemory(Action<string> reply)
        {
            var thread = new Thread(() =>
            {
                while (true)
                {
                    Thread.Sleep(300);
                    using (var self = Process.GetCurrentProcess())
                    {
                        if (self.WorkingSet64 < MaxMemoryBytes) continue;
                        try
                        {
                            reply("Чертёж требует больше 4 ГБ памяти, обработка остановлена. Файл повреждён или слишком сложен: " +
                                  "проверьте его в CAD-программе (проверка и очистка) или разделите на части.");
                        }
                        catch (IOException) { }
                        self.Kill();
                    }
                }
            }) { IsBackground = true };
            thread.Start();
        }

        /// <summary>Text for the user: our own messages as they are, messages of .NET and libraries with an explanation.</summary>
        public static string UserMessage(Exception ex)
        {
            string text = ex.Message ?? "";
            if (Regex.IsMatch(text, "[а-яё]{3}", RegexOptions.IgnoreCase)) return text;
            return "Операция с чертежом не выполнена: в файле или в параметрах недопустимые данные. " +
                   $"Техническая причина: {ex.GetType().Name}: {text}";
        }

        /// <summary>A text DXF ends with EOF; everything after a cut is lost, and the reader says nothing.</summary>
        public static void WarnIfDxfIsCut(string path, List<string> warnings)
        {
            if (warnings == null) return;
            using (var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            {
                var head = new byte[22];
                int got = fs.Read(head, 0, head.Length);
                if (Encoding.ASCII.GetString(head, 0, got).StartsWith("AutoCAD Binary DXF", StringComparison.Ordinal)) return;
                fs.Seek(-Math.Min(4096, fs.Length), SeekOrigin.End);
                var tail = new byte[4096];
                got = fs.Read(tail, 0, tail.Length);
                var last = Encoding.ASCII.GetString(tail, 0, got).Split('\r', '\n').Select(s => s.Trim(' ', '\t', '\0', '\u001a')).LastOrDefault(s => s.Length > 0);
                if (!string.Equals(last, "EOF", StringComparison.OrdinalIgnoreCase))
                    warnings.Insert(0, "Файл DXF обрывается: в конце нет отметки EOF, часть объектов отсутствует.");
            }
        }

        /// <summary>
        /// Objects with NaN or infinite numbers cannot be drawn or measured and stop every calculation that meets them.
        /// A huge angle is brought into one turn: loops that subtract a turn at a time would never end.
        /// </summary>
        public static void RemoveImpossibleNumbers(CadDocument doc, List<string> warnings)
        {
            int removed = 0;
            foreach (var block in doc.BlockRecords)
            {
                foreach (var e in block.Entities.ToList())
                {
                    if (e is Arc arc)
                    {
                        arc.StartAngle = OneTurn(arc.StartAngle);
                        arc.EndAngle = OneTurn(arc.EndAngle);
                    }
                    else if (e is Ellipse el)
                    {
                        el.StartParameter = OneTurn(el.StartParameter);
                        el.EndParameter = OneTurn(el.EndParameter);
                    }
                    else if (e is Insert ins) ins.Rotation = OneTurn(ins.Rotation);
                    if (IsFinite(e)) continue;
                    block.Entities.Remove(e);
                    removed++;
                }
            }
            if (removed > 0)
                warnings?.Insert(0, $"Файл повреждён: {removed} объектов с недопустимыми числами вместо координат не прочитаны.");
        }

        private static double OneTurn(double a) => Math.Abs(a) > 1e4 && Good(a) ? Math.IEEERemainder(a, 2 * Math.PI) : a;

        private static bool IsFinite(Entity e)
        {
            switch (e)
            {
                case Arc a: return Good(a.Center) && Good(a.Radius) && Good(a.StartAngle) && Good(a.EndAngle);
                case Circle c: return Good(c.Center) && Good(c.Radius);
                case Line l: return Good(l.StartPoint) && Good(l.EndPoint);
                case Point p: return Good(p.Location);
                case Ellipse el: return Good(el.Center) && Good(el.MajorAxisEndPoint) && Good(el.RadiusRatio) && Good(el.StartParameter) && Good(el.EndParameter);
                case LwPolyline pl: return pl.Vertices.All(v => Good(v.Location.X) && Good(v.Location.Y) && Good(v.Bulge));
                case Insert i: return Good(i.InsertPoint) && Good(i.XScale) && Good(i.YScale) && Good(i.ZScale) && Good(i.Rotation);
                case TextEntity t: return Good(t.InsertPoint) && Good(t.Height) && Good(t.Rotation);
                case MText m: return Good(m.InsertPoint) && Good(m.Height);
                default: return true;
            }
        }

        private static bool Good(double v) => !double.IsNaN(v) && !double.IsInfinity(v);
        private static bool Good(XYZ p) => Good(p.X) && Good(p.Y) && Good(p.Z);
    }
}
