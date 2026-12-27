using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;

namespace AiDwgCore.Core
{
    /// <summary>
    /// Reads a cable designation such as "АсВВГнг(А)-LS 5×2,5", "NYM 5G2.5", "СИП-2 3х35+1х54,6" or "2х(4х95)".
    /// Nothing is guessed: what cannot be read stays empty and <see cref="Problem"/> says why.
    /// </summary>
    public sealed class CableMark
    {
        /// <summary>Phase conductor section, mm2; 0 when it was not recognised.</summary>
        public double SectionMm2 { get; private set; }
        /// <summary>Conductors of one cable, including the ones after "+"; 0 when not recognised.</summary>
        public int Cores { get; private set; }
        /// <summary>Number of cables laid in parallel.</summary>
        public int Parallel { get; private set; } = 1;
        /// <summary>True for aluminium, false for copper, null when the text has no cable mark.</summary>
        public bool? Aluminium { get; private set; }
        public string Problem { get; private set; }

        /// <summary>Four or five conductors, or three with a reduced fourth, are a three-phase line; two or three are single-phase.</summary>
        public int Phases => Cores >= 4 ? 3 : (Cores >= 2 ? 1 : 0);

        // IEC 60228 / GOST 22483, plus the 54.6 mm2 messenger of overhead insulated wires.
        private static readonly double[] Sections =
        {
            0.35, 0.5, 0.75, 1, 1.2, 1.5, 2, 2.5, 3, 4, 5, 6, 8, 10, 16, 25, 35, 50, 54.6, 70, 95, 120, 150, 185, 240, 300, 400, 500, 625, 630, 800, 1000
        };

        private const string Num = @"(\d+(?:\.\d+)?)";
        private static readonly Regex Grouped = new Regex(@"(?<![\d.])(\d+)\s*x?\s*\(\s*(\d+)\s*[xG]\s*" + Num, RegexOptions.CultureInvariant);
        private static readonly Regex Triple = new Regex(@"(?<![\d.])(\d+)\s*x\s*(\d+)\s*x\s*" + Num, RegexOptions.CultureInvariant);
        private static readonly Regex Pair = new Regex(@"(?<![\d.])(\d+)\s*[xG]\s*" + Num, RegexOptions.CultureInvariant);
        private static readonly Regex Leading = new Regex(@"^\s*(\d{1,2})\s*[хxХX×*]?\s*\(?\s*(?=\p{L}{2})", RegexOptions.CultureInvariant);
        private static readonly Regex Words = new Regex(@"\p{L}+", RegexOptions.CultureInvariant);

        public static CableMark Parse(string text)
        {
            var mark = new CableMark();
            string s = (text ?? "").Trim();
            if (s.Length == 0)
            {
                mark.Problem = "марка кабеля не задана";
                return mark;
            }
            mark.Aluminium = MaterialOf(s);

            // One sign for "times" (Cyrillic and Latin x, ×, *) and a point as the decimal separator.
            s = Regex.Replace(s, @"(?<=[\d)(\s])[хХxX×*](?=[\s(]*\d|\s*\()", "x");
            s = Regex.Replace(s, @"(?<=\d),(?=\d)", ".");
            s = Regex.Replace(s, @"(?<=\d\s*)g(?=\s*\d)", "G");

            int parallel = 1, cores;
            double section;
            int end;
            Match m = Grouped.Match(s);
            if (!m.Success) m = Triple.Match(s);
            if (m.Success)
            {
                int outer = int.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture);
                int inner = int.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture);
                // 3х(1х95) is one circuit of three single-core cables; 2х(4х95) is two cables in parallel.
                if (inner == 1) cores = outer;
                else { parallel = outer; cores = inner; }
                section = double.Parse(m.Groups[3].Value, CultureInfo.InvariantCulture);
                end = m.Index + m.Length;
            }
            else
            {
                m = Pair.Match(s);
                if (!m.Success)
                {
                    mark.Problem = "в марке нет числа жил и сечения вида 5х2,5";
                    return mark;
                }
                cores = int.Parse(m.Groups[1].Value, CultureInfo.InvariantCulture);
                section = double.Parse(m.Groups[2].Value, CultureInfo.InvariantCulture);
                end = m.Index + m.Length;
            }

            // Further groups: "+1х25" adds conductors to the same cable, anything else is another cable.
            string rest = s.Substring(end);
            foreach (Match extra in Pair.Matches(rest))
            {
                if (Regex.IsMatch(rest.Substring(0, extra.Index), @"\+\s*$"))
                {
                    cores += int.Parse(extra.Groups[1].Value, CultureInfo.InvariantCulture);
                }
                else
                {
                    mark.Problem = "в марке несколько разных сечений";
                    return mark;
                }
            }
            // "2(АВБШв 4х185)" and "2хВВГ 4х95" count whole cables; "5(ПуГВ 1х25)" is one circuit of five wires.
            Match lead = Leading.Match(text);
            if (lead.Success && parallel == 1)
            {
                int count = int.Parse(lead.Groups[1].Value, CultureInfo.InvariantCulture);
                if (cores == 1) cores = count;
                else parallel = count;
            }
            if (parallel < 1 || parallel > 20 || cores < 1 || cores > 61 || !Sections.Any(v => Math.Abs(v - section) < 1e-9))
            {
                mark.Problem = $"сечение {section.ToString("0.###", CultureInfo.InvariantCulture)} мм2 не входит в стандартный ряд";
                return mark;
            }
            mark.Parallel = parallel;
            mark.Cores = cores;
            mark.SectionMm2 = section;
            return mark;
        }

        /// <summary>Conductor material given in words: "Al", "алюминий", "Cu", "медь"; null when unknown.</summary>
        public static bool? MaterialFromWord(string word)
        {
            string w = (word ?? "").Trim().ToLowerInvariant();
            if (w == "al" || w == "aluminum" || w == "aluminium" || w.StartsWith("алюмин", StringComparison.Ordinal)) return true;
            if (w == "cu" || w == "copper" || w.StartsWith("мед", StringComparison.Ordinal)) return false;
            return null;
        }

        private static bool? MaterialOf(string text)
        {
            var words = Words.Matches(text).Cast<Match>().Select(m => m.Value).ToList();
            foreach (string word in words)
            {
                bool? named = MaterialFromWord(word);
                if (named != null) return named;
            }
            bool anyMark = false;
            foreach (string word in words)
            {
                // "А" typed in Latin looks the same; compare in one alphabet.
                string w = word.ToUpperInvariant().Replace('A', 'А').Replace('B', 'В').Replace('C', 'С').Replace('P', 'Р').Replace('K', 'К').Replace('H', 'Н');
                if (w == "КАБЕЛЬ" || w == "ПРОВОД" || w == "ММ" || w == "КВ") continue;
                // Domestic marks start with "А" for aluminium conductors (АВВГ, АсВВГ, АПвПу, ААБл); СИП is always aluminium.
                if (w == "СИП" || (w.Length >= 3 && w[0] == 'А' && "ВПАСКШНБ".IndexOf(w[1]) >= 0)) return true;
                // DIN marks: NAYY, NAYCWY, NA2XY; Polish AsXSn is covered by "АС".
                if (w.StartsWith("N\u0410Y", StringComparison.Ordinal) || (w == "N\u0410" && text.IndexOf("NA2", StringComparison.OrdinalIgnoreCase) >= 0)) return true;
                if (w.Length >= 2) anyMark = true;
            }
            return anyMark ? false : (bool?)null;
        }
    }
}
