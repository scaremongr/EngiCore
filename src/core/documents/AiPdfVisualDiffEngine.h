#ifndef AIPDFVISUALDIFFENGINE_H
#define AIPDFVISUALDIFFENGINE_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QRectF>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiPdfDiffRequest
{
    QString oldPdfPath;
    QString newPdfPath;
    QString outputDiffPdf;       // Optional multi-page Redline PDF (changed sheets only)
    bool includeImages = true;   // Redline PNG data URLs of the most changed sheets
    int maxImages = 4;           // Clamped 1..12
    int renderDpi = 110;         // Clamped 72..200, lowered automatically for large sheets
    int maxRegionsPerPage = 40;  // Clamped 1..200
    bool overwriteOutput = false;
};

struct AICORE_EXPORT AiPdfDiffRegion
{
    int number = 0;              // #N on the Redline image
    QRectF normalizedRect;       // [0..1] of the new sheet (old sheet for removed pages)
    QRectF rectMm;               // Same area in millimetres from the top left corner
    double changedPixelRatio = 0.0;
    QString kind;                // "added" | "removed" | "modified"

    QJsonObject toJson(int oldPage, int newPage) const;
};

struct AICORE_EXPORT AiPdfPageDiff
{
    int oldPage = 0;             // 1-based; 0 = the sheet has no counterpart
    int newPage = 0;
    QString status;              // "unchanged" | "changed" | "added" | "removed"
    QString sheetCode;
    QString matchedBy;           // "sheet_code" | "content" | "moved"
    double similarity = 0.0;
    double changedPixelRatio = 0.0;
    QRectF pageMm;
    double shiftXmm = 0.0;       // Whole-sheet offset compensated before the comparison
    double shiftYmm = 0.0;
    int regionsTotal = 0;
    QList<AiPdfDiffRegion> regions;
    QStringList removedText;
    QStringList addedText;
    QJsonArray tableChanges;     // [{table, row_key, column, old, new}]

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPdfDiffResult
{
    bool ok = false;
    bool identical = false;
    int oldPageCount = 0;
    int newPageCount = 0;
    QList<AiPdfPageDiff> pages;
    QJsonArray visionImages;
    QString outputDiffPdf;
    QStringList limitations;
    QString error;

    QJsonObject summaryJson() const;
    QJsonArray changedPagesJson() const;
    QJsonArray changedRegionsJson() const;
};

/// Compares two revisions of a PDF drawing set. Sheets are paired by title block code and
/// content first, so a sheet inserted at the front does not mark the rest as changed.
class AICORE_EXPORT AiPdfVisualDiffEngine
{
public:
    static bool comparePdf(const AiPdfDiffRequest &req, AiPdfDiffResult &out);
};

#endif // AIPDFVISUALDIFFENGINE_H
