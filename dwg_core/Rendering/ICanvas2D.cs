using System;
using System.Collections.Generic;
using ACadSharp.Entities;
using AiDwgCore.Spatial;
using CSMath;

namespace AiDwgCore.Rendering
{
    public struct RgbColor
    {
        public byte R;
        public byte G;
        public byte B;
        public byte A;

        public RgbColor(byte r, byte g, byte b, byte a = 255)
        {
            R = r;
            G = g;
            B = b;
            A = a;
        }

        public static RgbColor Black => new RgbColor(25, 28, 34);
        public static RgbColor White => new RgbColor(255, 255, 255);
        public static RgbColor Gray(byte v) => new RgbColor(v, v, v);
    }

    internal struct TextRenderStyle
    {
        public string FontFamily;
        public string FontFilename;
        public bool Bold;
        public bool Italic;
        public double ObliqueAngleRad;
        public double LineSpacingFactor;
        public double Tracking;

        public static TextRenderStyle Default => new TextRenderStyle
        {
            FontFamily = null,
            FontFilename = null,
            Bold = false,
            Italic = false,
            ObliqueAngleRad = 0.0,
            LineSpacingFactor = 0.0,
            Tracking = 1.0
        };
    }

    /// <summary>
    /// Unified 2D drawing target operating in Y-up world/sheet coordinates.
    /// Implemented by SkiaCanvas (PNG/BMP), SvgVectorCanvas (SVG 1.1), and PdfVectorCanvas (PDF 1.4).
    /// </summary>
    internal interface ICanvas2D : IDisposable
    {
        Box2D ViewBounds { get; }
        double UnitsPerMm { get; }
        /// <summary>Largest distance of chords from a curve, in world units: 0.01 mm on paper or 0.1 pixel.</summary>
        double CurveTolerance { get; }

        void BeginLayer(string layerName);
        void EndLayer();

        void PushClipRect(Box2D worldClipRect);
        void PushClipPolygon(IList<XY> worldPolygon);
        void PopClip();

        void DrawRasterImage(
            string imagePath,
            XY worldOriginBL,
            XY worldTopLeft,
            XY worldTopRight,
            double fade = 0.0);

        void DrawPolyline(
            IList<XY> worldPoints,
            bool closed,
            RgbColor color,
            double lineWeightMm,
            double[] dashPatternWorld = null);

        void FillPolygon(
            IList<XY> outerWorldRing,
            IList<IList<XY>> innerHolesWorld,
            RgbColor fillColor);

        void DrawText(
            string text,
            XY worldAnchor,
            double worldCapHeight,
            double rotationRad,
            RgbColor color,
            AttachmentPointType attachment = AttachmentPointType.BottomLeft,
            double widthFactor = 0.85,
            bool backgroundMask = false,
            TextRenderStyle? textStyle = null);
    }
}
