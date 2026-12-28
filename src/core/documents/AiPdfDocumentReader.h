#ifndef AIPDFDOCUMENTREADER_H
#define AIPDFDOCUMENTREADER_H

#include "AiCore_global.h"
#include "AiWindowsOcr.h"

#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <functional>

class QPdfDocument;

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
    QJsonArray tableRows;        // Legacy flat rows; rows of a structured table keep "" for empty cells
    QJsonArray structuredTables; // [{bbox, column_count, header_row_index, columns[], rows[][]}]
    QJsonObject titleBlockFields; // code, title, sheet, sheets_total, scale, stage, organization, revision
    QRectF titleBlockRect;       // Normalized bounds of the detected title block (empty when none)
    QStringList titleBlockInferredFields; // Fields found by pattern rather than by their printed label
    QString combinedText;
    QJsonArray annotations;      // Comments of reviewers: [{type, author, text, rect}]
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

struct AiPdfPageGeometry;

class AICORE_EXPORT AiPdfDocumentReader
{
public:
    /// Checks that QPdfDocument can be used. QtPdf is linked at build time, so only the
    /// Windows build (delay-loaded DLL) can fail; the message names the actual host app.
    static bool ensurePdfRuntime(QString *errOut = nullptr);

    /// `sidewaysOut`: 90 when most of the text reads upwards, -90 downwards, 0 otherwise.
    /// Text layer of one page as positioned cells in reading order (no rendering, no OCR).
    /// `geometry` (AiPdfVectorExtractor::readPageGeometry) is needed for pages with /Rotate or a
    /// shifted page box: some QtPdf versions report text there in unrotated user space.
    static QList<AiPdfTextFragment> extractTextLayer(QPdfDocument &pdf,
                                                     int pageIndex0,
                                                     const QString &documentSha256 = QString(),
                                                     int rotationDegrees = 0,
                                                     bool *approximateOut = nullptr,
                                                     const AiPdfPageGeometry *geometry = nullptr,
                                                     int *sidewaysOut = nullptr);

    /// Rebuilds tables from positioned fragments: columns come from the fullest row, and a
    /// cell missing in the source stays "" in its own column.
    static QJsonArray reconstructTables(const QList<AiPdfTextFragment> &fragments);

    /// Finds a GOST / ISO 7200 / ASME title block in the lower right corner of the sheet.
    static QJsonObject detectTitleBlock(const QList<AiPdfTextFragment> &fragments,
                                        const QSizeF &pagePtSize,
                                        QRectF *normRectOut = nullptr,
                                        QStringList *inferredFieldsOut = nullptr);

    /// Page text with stacked fractions written as 3/4: QtPdf joins their digits into 43.
    static QString pageText(QPdfDocument &pdf, int pageIndex0, bool *incompleteOut = nullptr);

    /// True when the picture has marks longer than about 2 mm: a note, not dust on the glass.
    static bool hasInkMarks(const QImage &onWhite, double pxPerMm);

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

    /// Page as displayed, on white, with its annotations and form fields (QtPdf leaves both out by default).
    /// `clip` in pixels of the full sheet returns only that part; what lies outside of the sheet is white.
    static QImage renderPage(QPdfDocument &pdf, int pageIndex0, const QSize &sheetPx, int rotationDegrees = 0, const QRect &clip = QRect());

    static bool readPdf(const AiPdfReadRequest &req, AiPdfReadResult &out);
};

#endif // AIPDFDOCUMENTREADER_H
