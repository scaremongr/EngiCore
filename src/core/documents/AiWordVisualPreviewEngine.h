#ifndef AIWORDVISUALPREVIEWENGINE_H
#define AIWORDVISUALPREVIEWENGINE_H

#include "AiCore_global.h"

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QStringList>
#include <functional>

struct AICORE_EXPORT AiWordVisualRemarkAnchor
{
    QString remarkId;
    QString title;
    int pageNumber = 1; // 1-based page number
    QRectF normalizedRect;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordVisualPreviewRequest
{
    QString beforePath; // .docx or .pdf
    QString afterPath;  // .docx or .pdf
    int startPage = 1;
    int maxPages = 5;
    double zoomScale = 1.0;
    QRectF cropNormalizedRect;
    QString expectedRenderer;
    QString expectedFontProfile;
    bool forceNativeRenderer = false;
    bool simulateEditorsUnavailable = false;
    std::function<bool(const QString &srcDocPath,
                       const QString &outPdfPath,
                       QString &rendererUsedOut,
                       QString &fontProfileOut,
                       QString &errOut)> customToPdfConverter;
};

struct AICORE_EXPORT AiWordVisualPageDiff
{
    int pageNumber = 0; // 1-based page number
    QImage beforeImage;
    QImage afterImage;
    QImage overlayImage;
    double pixelDiffRatio = 0.0;
    QSizeF beforePageSizePt;
    QSizeF afterPageSizePt;
    bool paginationShifted = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordVisualPreviewResult
{
    bool ok = false;
    QString rendererUsed;
    QString fontProfileObserved;
    QStringList environmentDiagnostics;
    int beforeTotalPages = 0;
    int afterTotalPages = 0;
    bool paginationShiftDetected = false;
    QList<AiWordVisualPageDiff> pages;
    bool cancelled = false;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiWordVisualPreviewEngine
{
public:
    static bool renderCompare(const AiWordVisualPreviewRequest &req,
                              AiWordVisualPreviewResult &resOut);
};

#endif // AIWORDVISUALPREVIEWENGINE_H
