#ifndef AIRASTERTOCAD_VECTORIZER_H
#define AIRASTERTOCAD_VECTORIZER_H

#include "AiCore_global.h"
#include "AiWindowsOcr.h"

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <cstdint>
#include <functional>
#include <vector>

class QImageReader;

struct AICORE_EXPORT AiRasterVectorizeOptions
{
    // Guard against OOM on huge scans while allowing up to 10000x10000 px.
    int maxDimensionPx = 10000;
    qint64 maxPixels = 100000000LL; // 100 MP

    // Preprocessing: Sauvola adaptive binarization on integral images O(W*H)
    int sauvolaWindow = 31;
    double sauvolaK = 0.25;
    bool enableSpeckleRemoval = true;
    int maxSpeckleAreaPx = 4;

    // Deskew (-7..+7 deg, 0.05 deg resolution)
    bool enableDeskew = true;
    double maxDeskewDeg = 7.0;
    double deskewPrecisionDeg = 0.05;

    // Optional OCR text extraction and masking into SCAN_TEXT
    bool enableOcr = true;
    QString ocrLanguages; // empty = auto ("rus+eng" / "eng")
    std::function<bool(const QImage &image,
                       QList<AiOcrTextBox> &boxesOut,
                       QString &langOut,
                       QString &errOut)> customOcrCallback;

    // Vectorization & regularization (W5-2-02)
    double douglasPeuckerEpsPx = 1.35;
    double minSegmentLengthPx = 4.0;
    bool detectCirclesAndArcs = true;
    double circleMaxRmsErrorRatio = 0.085; // RMS radial error / radius
    double minCircleRadiusPx = 6.0;
    bool mergeCollinearAndDashed = true;
    double collinearMaxGapPx = 10.0;
    double collinearAngleTolDeg = 2.5;
    bool regularizeAngles = true;
    bool regularize30_45_60 = false;
    double angleSnapTolDeg = 2.5;
    double angleSnapMaxShiftPx = 1.25; // Snapping may move an end by this much; real slopes stay as drawn
    bool snapJunctions = true;
    double junctionSnapDistPx = 6.0;
    double thickLineThresholdPx = 4.2; // >= threshold -> SCAN_THICK, else SCAN_THIN

    // Scale calibration to model millimetres
    double dpi = 300.0;               // Used if referenceSpanPx <= 0; for files <= 0 = as stored in the file
    double drawingScale = 1.0;        // e.g. 100.0 for 1:100
    double referenceSpanPx = 0.0;     // Optional explicit calibration span in pixels
    double referenceLengthMm = 0.0;   // Known real-world length of referenceSpanPx in mm

    // Output control
    bool allowOverwrite = true;
    bool useMtextForOcr = false;      // false -> TEXT, true -> MTEXT
};

struct AICORE_EXPORT AiRasterPreprocessResult
{
    bool ok = false;
    int width = 0;
    int height = 0;
    double effectiveDpi = 300.0;
    double scaleFactorFromInput = 1.0;
    double detectedDeskewDeg = 0.0;
    QPointF deskewMarginPx;                  // Border added on the left and top by deskewing
    int foregroundPixelsRaw = 0;
    int specklesRemoved = 0;
    int ocrMaskedBoxes = 0;
    int skeletonPixels = 0;
    QImage deskewedGray;
    std::vector<std::uint8_t> binaryMask;    // 0/1, size width*height
    std::vector<std::uint8_t> skeletonMask;  // 0/1, size width*height
    std::vector<float> thicknessMapPx;       // stroke width in px, size width*height
    QList<AiOcrTextBox> ocrBoxes;
    QString ocrLanguage;
    QStringList limitations;
    QString error;
};

struct AICORE_EXPORT AiRasterCadLine
{
    QPointF p1;              // Model mm, Y up
    QPointF p2;              // Model mm, Y up
    double thicknessPx = 1.0;
    double lineWeightMm = 0.25;
    bool dashed = false;
    QString layer;           // SCAN_THICK | SCAN_THIN | SCAN_DASHED
};

struct AICORE_EXPORT AiRasterCadPolyline
{
    QList<QPointF> points;   // Model mm, Y up
    bool closed = false;
    double thicknessPx = 1.0;
    double lineWeightMm = 0.25;
    QString layer;
};

struct AICORE_EXPORT AiRasterCadCircle
{
    QPointF center;          // Model mm, Y up
    double radius = 0.0;     // Model mm
    double rmsErrorMm = 0.0;
    double thicknessPx = 1.0;
    double lineWeightMm = 0.35;
    QString layer = QStringLiteral("SCAN_CIRCLES");
};

struct AICORE_EXPORT AiRasterCadArc
{
    QPointF center;          // Model mm, Y up
    double radius = 0.0;     // Model mm
    double startAngleDeg = 0.0; // CCW [0, 360)
    double endAngleDeg = 0.0;   // CCW [0, 360)
    double rmsErrorMm = 0.0;
    double thicknessPx = 1.0;
    double lineWeightMm = 0.35;
    QString layer = QStringLiteral("SCAN_CIRCLES");
};

struct AICORE_EXPORT AiRasterCadText
{
    QPointF position;        // Model mm, Y up (bottom-left insertion)
    QString text;
    double heightMm = 2.5;
    double boxWidthMm = 0.0;
    double rotationDeg = 0.0;
    bool isMtext = false;
    QString layer = QStringLiteral("SCAN_TEXT");
};

struct AICORE_EXPORT AiRasterVectorizeResult
{
    bool ok = false;
    int widthPx = 0;
    int heightPx = 0;
    double effectiveDpi = 300.0;
    double drawingScale = 1.0;
    double mmPerPixel = 0.0;
    double detectedDeskewDeg = 0.0;
    int specklesRemoved = 0;
    int skeletonPixels = 0;
    int dashedChainsDetected = 0;
    QList<AiRasterCadLine> lines;
    QList<AiRasterCadPolyline> polylines;
    QList<AiRasterCadCircle> circles;
    QList<AiRasterCadArc> arcs;
    QList<AiRasterCadText> texts;
    QRectF modelExtentsMm;
    QString ocrLanguage;
    QStringList limitations;
    QString error;

    bool hasGeometry() const
    {
        return !lines.isEmpty() || !polylines.isEmpty() || !circles.isEmpty() ||
               !arcs.isEmpty() || !texts.isEmpty();
    }

    QJsonObject statsJson() const;
};

/// Pure C++20/Qt6 raster engineering scan & drawing vectorizer to editable UTF-8 DXF (AC1021).
class AICORE_EXPORT AiRasterToCadVectorizer
{
public:
    /// Stage 1 (W5-2-01): Sauvola adaptive binarization, speckle removal, deskew, OCR text masking,
    /// distance-transform thickness estimation, and Zhang-Suen thinning.
    static bool preprocessImage(const QImage &input,
                                const AiRasterVectorizeOptions &options,
                                AiRasterPreprocessResult &out);

    /// Full vectorization pipeline (W5-2-01 + W5-2-02) from QImage to geometric primitives.
    static bool vectorizeImage(const QImage &input,
                               const AiRasterVectorizeOptions &options,
                               AiRasterVectorizeResult &out);

    /// Writes vectorized primitives to a valid AutoCAD 2007 UTF-8 DXF (AC1021) in millimetres.
    static bool writeDxf(const AiRasterVectorizeResult &result,
                         const QString &dxfPath,
                         bool allowOverwrite = true,
                         QString *errOut = nullptr);

    /// Lets Qt decode a full-size sheet: its default limit (256 MB per image) refuses an A1 colour scan at 300 dpi.
    /// Fails for images over 400 megapixels and names the missing plugin when the format itself is not supported.
    static bool prepareSheetReader(QImageReader &reader, QString *errOut = nullptr);

    /// Direct file entry point: loads PNG/JPG/TIF/BMP, vectorizes, and writes DXF.
    /// options.dpi <= 0 means "take the resolution from the file"; without one 300 dpi is assumed and reported.
    static bool vectorizeImageFile(const QString &imagePath,
                                   const QString &outDxfPath,
                                   const AiRasterVectorizeOptions &options,
                                   AiRasterVectorizeResult &resultOut);
};

#endif // AIRASTERTOCAD_VECTORIZER_H
