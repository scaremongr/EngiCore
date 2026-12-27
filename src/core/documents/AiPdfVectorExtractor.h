#ifndef AIPDFVECTOREXTRACTOR_H
#define AIPDFVECTOREXTRACTOR_H

#include "AiCore_global.h"
#include "AiRasterToCadVectorizer.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QRgb>
#include <QSizeF>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiPdfVectorRequest
{
    QString pdfPath;
    int pageNumber = 1;              // 1-based
    double drawingScale = 1.0;       // 100 for a 1:100 sheet: model mm = paper mm * scale
    double chordToleranceMm = 0.02;  // Largest curve deviation, measured on paper
    QString layerMode = QStringLiteral("kind"); // "kind" | "color" | "source" (PDF optional content)
    bool includeText = true;
    bool vectorizeRasterScans = false; // Optional fallback: vectorize raster-only scan pages via AiRasterToCadVectorizer
    int rasterVectorizeDpi = 300;    // Render DPI used when vectorizeRasterScans is true
    AiRasterVectorizeOptions rasterOptions; // Optional tuning / OCR callback for raster fallback
};

struct AICORE_EXPORT AiPdfVectorEntity
{
    enum class Kind { Line, Polyline, Text, Circle, Arc };

    Kind kind = Kind::Line;
    QList<QPointF> points;           // Model mm, Y up; insertion point of a text, centre of a circle or an arc
    bool closed = false;
    bool filled = false;
    bool dashed = false;
    double lineWidthMm = 0.0;        // On paper
    QRgb color = 0xFF000000;
    QString text;
    double textHeight = 0.0;         // Cap height, model mm
    double rotationDeg = 0.0;
    double widthFactor = 1.0;        // Text: glyph width relative to its height
    double radius = 0.0;             // Circle, Arc: model mm
    double startDeg = 0.0, endDeg = 0.0; // Arc: counter-clockwise from start to end
    QString sourceLayer;             // Optional content group name when the PDF has layers
    QString layer;
};

struct AICORE_EXPORT AiPdfVectorPage
{
    bool ok = false;
    int pageNumber = 0;
    int pageCount = 0;
    QSizeF pageMm;                   // As displayed (after /Rotate)
    int rotationDegrees = 0;
    double drawingScale = 1.0;
    int vectorPathsCount = 0;
    int rasterImagesCount = 0;
    int curvesFlattened = 0;
    int whiteFillsSkipped = 0;
    int whiteInkCount = 0;           // White lines and texts, kept on the layer PDF_WHITE
    int fillsCount = 0;              // Solid fills, delivered as outlines
    int annotationsDrawn = 0;
    QStringList hiddenLayers;        // Layers switched off in the PDF: left out
    bool isRasterOnlyScan = false;
    bool rasterVectorized = false;
    AiRasterVectorizeResult rasterVectorization;
    QString textSource;              // "content_stream" | "qpdf_text_layer" | "raster_ocr" | "none"
    QList<AiPdfVectorEntity> entities;
    QRectF modelExtents;             // left/top are the minimum X/Y in model mm
    QStringList limitations;
    QString error;

    QJsonObject statsJson() const;
};

struct AICORE_EXPORT AiPdfPageGeometry
{
    QRectF box;                      // CropBox in user space units
    int rotationDegrees = 0;
    double userUnit = 1.0;
};

struct AICORE_EXPORT AiPdfPageNumberOptions
{
    QString corner = QStringLiteral("top_right"); // top_left | top_right | bottom_left | bottom_right
    int firstNumberedPage = 1;       // Earlier pages (a title page) are counted but not marked
    double insetXmm = 8.0;           // From the sheet edge to the number
    double insetYmm = 7.0;
    double digitHeightMm = 3.0;
};

/// Reads vector geometry from a PDF page without external libraries and writes it as an
/// AutoCAD R2000 ASCII DXF in real millimetres.
class AICORE_EXPORT AiPdfVectorExtractor
{
public:
    static bool extractPage(const AiPdfVectorRequest &req, AiPdfVectorPage &out);
    static bool writeDxf(const AiPdfVectorPage &page, const QString &dxfPath,
                         bool allowOverwrite, QString *errOut = nullptr);

    /// Page boxes and /Rotate for every page; empty when the file cannot be parsed.
    static QList<AiPdfPageGeometry> readPageGeometry(const QString &pdfPath);
    static QList<AiPdfPageGeometry> readPageGeometry(const QByteArray &pdfData);

    /// Writes the running page number on every page as an extra text object appended to the file:
    /// the original page content is not re-encoded. Files with a cross-reference stream are refused.
    static bool stampPageNumbers(const QString &inPdf, const QString &outPdf,
                                 const AiPdfPageNumberOptions &options, QString *errOut = nullptr);
    static bool isPageNumberCorner(const QString &corner);

    /// Accepts "1:100", "1/50", "2:1", "100" or a number; false for anything else.
    static bool parseDrawingScale(const QString &text, double &scaleOut);
};

#endif // AIPDFVECTOREXTRACTOR_H
