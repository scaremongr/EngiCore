#ifndef AIPDFDOCUMENTREADER_H
#define AIPDFDOCUMENTREADER_H

#include "AiCore_global.h"
#include "AiWindowsOcr.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <functional>

struct AICORE_EXPORT AiPdfRegionRef
{
    QString documentSha256;
    int pageNumber = 0;       // 1-based page number
    int rotationDegrees = 0;  // 0, 90, 180, 270
    double pageWidthPt = 0.0;
    double pageHeightPt = 0.0;
    QRectF normalizedRect;    // Canonical unrotated [0..1]x[0..1], top-left origin

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPdfTextFragment
{
    QString text;
    QString source;            // "text_layer" | "ocr"
    bool uncertain = false;    // false for text_layer, true for ocr
    QString uncertaintyReason; // empty for text_layer, non-empty for ocr
    QString ocrLanguage;
    AiPdfRegionRef region;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPdfPageContent
{
    int pageNumber = 0;
    double pageWidthPt = 0.0;
    double pageHeightPt = 0.0;
    int rotationDegrees = 0;
    QString contentKind; // "text" | "scan" | "mixed" | "blank"
    bool hasTextLayer = false;
    bool hasVisualInk = false;
    bool ocrAttempted = false;
    bool ocrSucceeded = false;
    bool ocrUnavailable = false;
    QString ocrError;
    QString ocrLanguage;
    int duplicateOcrFragmentsDropped = 0;
    QList<AiPdfTextFragment> fragments;
    QJsonArray tableRows;
    QString combinedText;
    QStringList limitations;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPdfReadRequest
{
    QString filePath;
    QString pageRange;             // e.g. "1-2,4"; empty = all pages
    QRectF cropNormalizedRect;     // Optional canonical [0..1]x[0..1] region
    int renderDpi = 150;           // Clamped 72..300
    int rotationDegrees = -1;      // -1 = auto, or explicit 0|90|180|270
    bool enableOcr = true;
    bool includeVisionImages = false;
    QString ocrLanguages;          // Optional e.g. "eng", "rus+eng"; empty = auto
    bool simulateOcrUnavailable = false;
    std::function<bool(const QImage &image,
                       QList<AiOcrTextBox> &boxesOut,
                       QString &langOut,
                       QString &errOut)> customOcrCallback;
};

struct AICORE_EXPORT AiPdfReadResult
{
    bool ok = false;
    QString filePath;
    QString documentSha256;
    int totalPages = 0;
    QList<int> selectedPages;
    QList<AiPdfPageContent> pages;
    QJsonArray visionImages;
    bool complete = true;
    QStringList limitations;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiPdfDocumentReader
{
public:
    static int normalizeRotationDegrees(int deg);
    static int detectPdfPageRotation(const QByteArray &rawPdfBytes, int pageIndex0);

    static QRectF pagePointToNormalized(const QRectF &ptRect, const QSizeF &pagePtSize);
    static QRectF normalizedToPagePoint(const QRectF &normRect, const QSizeF &pagePtSize);

    static QSize computeRenderPixelSize(const QSizeF &pagePtSize, int dpi, int rotationDegrees);
    static QRectF normalizedToRenderedPixel(const QRectF &normRect,
                                            const QSize &renderedSizePx,
                                            int rotationDegrees);
    static QRectF renderedPixelToNormalized(const QRectF &pxRect,
                                            const QSize &renderedSizePx,
                                            int rotationDegrees);

    static bool readPdf(const AiPdfReadRequest &req, AiPdfReadResult &out);
};

#endif // AIPDFDOCUMENTREADER_H
