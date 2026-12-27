using System;
using System.Collections.Generic;
using System.Linq;
using UglyToad.PdfPig.Content;
using UglyToad.PdfPig.Core;
using UglyToad.PdfPig.Graphics;
using UglyToad.PdfPig.Graphics.Operations;
using UglyToad.PdfPig.Graphics.Operations.General;
using UglyToad.PdfPig.Graphics.Operations.PathPainting;
using UglyToad.PdfPig.Graphics.Operations.SpecialGraphicsState;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Line widths of page paths in points. PdfPig scales the path coordinates by the current matrix but leaves the
    /// width as written, and AutoCAD plots in tiny units under a matrix, so lines would come out many times too thick.
    /// </summary>
    internal static class PdfStrokeWidths
    {
        internal static Func<PdfPath, double> For(Page page)
        {
            var stroked = page.ExperimentalAccess.Paths.Where(p => p.IsStroked).ToList();
            var widths = new List<double>(stroked.Count);
            double scale = 1, width = 1, lastScale = 1;
            var stack = new Stack<(double scale, double width)>();
            foreach (IGraphicsStateOperation op in page.Operations)
            {
                switch (op)
                {
                    case Push _: stack.Push((scale, width)); break;
                    case Pop _: if (stack.Count > 0) (scale, width) = stack.Pop(); break;
                    case ModifyCurrentTransformationMatrix cm when cm.Value.Length >= 4:
                        scale *= Math.Sqrt(Math.Abs(cm.Value[0] * cm.Value[3] - cm.Value[1] * cm.Value[2]));
                        break;
                    case SetLineWidth w: width = w.Width; break;
                    case StrokePath _:
                    case CloseAndStrokePath _:
                    case FillPathNonZeroWindingAndStroke _:
                    case FillPathEvenOddRuleAndStroke _:
                    case CloseFillPathNonZeroWindingAndStroke _:
                    case CloseFillPathEvenOddRuleAndStroke _:
                        widths.Add(width * scale);
                        lastScale = scale;
                        break;
                }
            }
            // Forms (XObjects) add paths of their own; then only the scale of the page content is known.
            if (widths.Count != stroked.Count) return p => p.LineWidth * lastScale;
            var map = new Dictionary<PdfPath, double>(ReferenceComparer.Instance);
            for (int i = 0; i < stroked.Count; i++) map[stroked[i]] = widths[i];
            return p => map.TryGetValue(p, out double w) ? w : p.LineWidth * lastScale;
        }

        private sealed class ReferenceComparer : IEqualityComparer<PdfPath>
        {
            internal static readonly ReferenceComparer Instance = new ReferenceComparer();
            public bool Equals(PdfPath x, PdfPath y) => ReferenceEquals(x, y);
            public int GetHashCode(PdfPath obj) => System.Runtime.CompilerServices.RuntimeHelpers.GetHashCode(obj);
        }
    }
}
