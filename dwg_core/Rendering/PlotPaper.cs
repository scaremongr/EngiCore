using System;
using ACadSharp.Objects;

namespace AiDwgCore.Rendering
{
    /// <summary>
    /// Sheet geometry saved with a layout, in millimetres and in the orientation of the plotted sheet.
    /// DWG/DXF PLOTSETTINGS keeps paper size, margins and plot offset in millimetres on the unrotated paper,
    /// whatever the paper unit is. The unit (inch or mm) only defines the plot scale.
    /// </summary>
    internal struct PlotPaper
    {
        public double WidthMm, HeightMm;
        public double RawWidthMm, RawHeightMm;
        public double MarginLeftMm, MarginBottomMm, MarginRightMm, MarginTopMm;
        /// <summary>Offset of the plot from the lower left corner of the printable area.</summary>
        public double OriginXmm, OriginYmm;
        public int RotationDeg;
        /// <summary>Millimetres in one paper unit (25.4 for inch layouts): "1 paper unit = N drawing units".</summary>
        public double MmPerPaperUnit;
        /// <summary>The file stores inches where the format requires millimetres (written by third-party software).</summary>
        public bool StoredInInches;
        public bool IsValid;

        public static PlotPaper FromLayout(PlotSettings ps)
        {
            var p = new PlotPaper();
            if (ps == null) return p;

            bool inches = ps.PaperUnits == PlotPaperUnits.Inches;
            p.MmPerPaperUnit = inches ? 25.4 : 1.0;
            // 34 x 44 mm is not a sheet, 34 x 44 inch is: some writers put inches into the millimetre fields.
            p.StoredInInches = inches && ps.PaperWidth > 4.0 && ps.PaperHeight > 4.0 &&
                               Math.Min(ps.PaperWidth, ps.PaperHeight) < 50.0 && Math.Max(ps.PaperWidth, ps.PaperHeight) < 100.0;
            double k = p.StoredInInches ? 25.4 : 1.0;

            p.RawWidthMm = ps.PaperWidth * k;
            p.RawHeightMm = ps.PaperHeight * k;
            double left = Math.Max(0.0, ps.UnprintableMargin.Left * k);
            double bottom = Math.Max(0.0, ps.UnprintableMargin.Bottom * k);
            double right = Math.Max(0.0, ps.UnprintableMargin.Right * k);
            double top = Math.Max(0.0, ps.UnprintableMargin.Top * k);
            double ox = ps.PlotOriginX * k, oy = ps.PlotOriginY * k;

            switch (ps.PaperRotation)
            {
                // The plot is turned counterclockwise on the paper: the left side of the drawing lies on the bottom edge.
                case PlotRotation.Degrees90:
                    p.RotationDeg = 90;
                    p.MarginLeftMm = bottom; p.MarginBottomMm = right; p.MarginRightMm = top; p.MarginTopMm = left;
                    break;
                case PlotRotation.Degrees180:
                    p.RotationDeg = 180;
                    p.MarginLeftMm = right; p.MarginBottomMm = top; p.MarginRightMm = left; p.MarginTopMm = bottom;
                    break;
                case PlotRotation.Degrees270:
                    p.RotationDeg = 270;
                    p.MarginLeftMm = top; p.MarginBottomMm = left; p.MarginRightMm = bottom; p.MarginTopMm = right;
                    break;
                default:
                    p.MarginLeftMm = left; p.MarginBottomMm = bottom; p.MarginRightMm = right; p.MarginTopMm = top;
                    break;
            }

            bool swapped = p.RotationDeg == 90 || p.RotationDeg == 270;
            p.WidthMm = swapped ? p.RawHeightMm : p.RawWidthMm;
            p.HeightMm = swapped ? p.RawWidthMm : p.RawHeightMm;
            p.OriginXmm = swapped ? oy : ox;
            p.OriginYmm = swapped ? ox : oy;
            p.IsValid = ps.PaperUnits != PlotPaperUnits.Pixels &&
                        p.WidthMm >= 50.0 && p.WidthMm <= 50000.0 &&
                        p.HeightMm >= 50.0 && p.HeightMm <= 50000.0;
            return p;
        }
    }
}
