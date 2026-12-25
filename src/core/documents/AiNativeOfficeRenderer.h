#ifndef AINATIVEOFFICERENDERER_H
#define AINATIVEOFFICERENDERER_H

#include "AiCore_global.h"

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiNativeOfficeRenderOptions
{
    int dpi = 150;
    int maxPages = 60;
    bool highlightTrackChanges = true;
    bool drawGostFrameAndStamp = true;
    QString defaultFontFamily; // empty -> cross-platform sans/serif default
};

struct AICORE_EXPORT AiNativeOfficeRenderResult
{
    bool ok = false;
    QString format; // "docx" | "xlsx"
    int pageCount = 0;
    int tablesRendered = 0;
    int imagesRendered = 0;
    int trackChangesHighlighted = 0;
    int formulasRendered = 0;
    bool gostStampRendered = false;
    QStringList warnings;
    QString error;

    QJsonObject toJson() const;
};

/// Pure C++20/Qt6 (QPdfWriter + QPainter) visual renderer for .docx and .xlsx documents.
/// Works 100% autonomously on Windows/Linux/macOS without Microsoft Office or LibreOffice.
class AICORE_EXPORT AiNativeOfficeRenderer
{
public:
    static bool supportsExtension(const QString &pathOrExt);

    static bool renderToPdf(const QString &sourcePath,
                            const QString &outputPdfPath,
                            AiNativeOfficeRenderResult &resOut,
                            const AiNativeOfficeRenderOptions &opts = {});

    static bool renderToImages(const QString &sourcePath,
                               QList<QImage> &pagesOut,
                               AiNativeOfficeRenderResult &resOut,
                               const AiNativeOfficeRenderOptions &opts = {});

    static bool renderToPngFiles(const QString &sourcePath,
                                 const QString &outputDir,
                                 QStringList &pngPathsOut,
                                 AiNativeOfficeRenderResult &resOut,
                                 const AiNativeOfficeRenderOptions &opts = {});
};

#endif // AINATIVEOFFICERENDERER_H
