#ifndef AIVOLUMERELEASEASSEMBLER_H
#define AIVOLUMERELEASEASSEMBLER_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QList>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <functional>

struct AICORE_EXPORT AiVolumeRemarkInput
{
    QString remarkId;
    QString sourceArtifactId;
    QString sourcePartPath;
    QString sourceBlockPath;
    int sourcePageNumber = 1; // 1-based within source artifact
    QRectF normalizedRect;
    QString summary;
};

struct AICORE_EXPORT AiVolumeMappedRemark
{
    QString remarkId;
    QString sourceArtifactId;
    QString sourcePartPath;
    QString sourceBlockPath;
    int sourcePageNumber = 1;
    int outputPdfPageNumber = 1; // 1-based within assembled volume PDF
    QRectF normalizedRect;
    QString summary;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiVolumeArtifactEntry
{
    QString artifactId;
    QString kind; // "docx" | "xlsx" | "pdf"
    QString title;
    QString sectionCode;
    QString sourcePath;
    int expectedPageCount = 0; // 0 = >= 1 page; >0 = strict page count check
};

/// Optional title page, table of contents and running page numbers of a volume.
struct AICORE_EXPORT AiVolumeFrontMatterOptions
{
    bool titlePage = false;
    bool tableOfContents = false;
    bool stampPageNumbers = false;     // The title page is counted but carries no number
    QString pageNumberCorner;          // top_left | top_right | bottom_left | bottom_right; empty = profile default
    QString standardsProfile = QStringLiteral("RU_GOST"); // RU_GOST | ISO_5457 | ASME_Y14 | UNIVERSAL
    // Title page lines; an empty value is simply not printed.
    QString volumeTitle;
    QString organization;
    QString stage;
    QString chiefEngineer;
    QString releaseYear;

    bool any() const { return titlePage || tableOfContents || stampPageNumbers; }
    /// Checks the profile and the corner and replaces them with canonical values.
    bool normalize(QString *errOut);
};

struct AICORE_EXPORT AiVolumeReleaseRequest
{
    QString volumeCode;
    QString projectName;
    QString outputDir;
    QString volumeBaseName;
    QList<AiVolumeArtifactEntry> entries;
    QList<AiVolumeRemarkInput> remarks;
    bool overwriteDest = false;
    AiVolumeFrontMatterOptions frontMatter;
    std::function<bool(const AiVolumeArtifactEntry &entry,
                       const QString &outPdfPath,
                       QString &errOut)> customDocumentToPdf;
};

struct AICORE_EXPORT AiVolumeSheetIndexEntry
{
    QString artifactId;
    QString sectionCode;
    QString title;
    QString kind;
    int startPage = 0; // 1-based
    int endPage = 0;   // 1-based
    int pageCount = 0;
    QString sourceSha256;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiVolumeBookmarkEntry
{
    QString title;
    QString sectionCode;
    QString artifactId;
    int targetPageNumber = 0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiVolumeUntouchedPartRecord
{
    QString artifactId;
    QString partPath;
    QString sha256;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiVolumeReleaseResult
{
    bool ok = false;
    bool complete = false;
    bool published = false;
    QString volumePdfPath;
    QString manifestJsonPath;
    QString structureFingerprintSha256;
    int totalPages = 0;
    int titlePages = 0;
    int tocPages = 0;
    QJsonObject frontMatter;   // Empty when no title page, contents or numbering was requested
    QStringList warnings;
    QList<AiVolumeSheetIndexEntry> sheetIndex;
    QList<AiVolumeBookmarkEntry> bookmarks;
    QList<AiVolumeMappedRemark> mappedRemarks;
    QList<AiVolumeUntouchedPartRecord> untouchedPartsProtocol;
    QStringList missingOrCorruptItems;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiVolumeReleaseAssembler
{
public:
    static bool assembleVolume(const AiVolumeReleaseRequest &req,
                               AiVolumeReleaseResult &resOut);

    /// Draws the title page and the contents into `outPdf` and shifts the pages of `index`
    /// (given as if the first document started on page 1) by the number of pages added in front.
    static bool renderFrontMatter(const AiVolumeFrontMatterOptions &options,
                                  const QString &volumeCode,
                                  const QString &projectName,
                                  QList<AiVolumeSheetIndexEntry> &index,
                                  const QString &outPdf,
                                  int &titlePagesOut,
                                  int &tocPagesOut,
                                  QString *errOut = nullptr);

    /// Numbers the pages of an assembled volume; page content stays vector.
    static bool stampVolumePages(const AiVolumeFrontMatterOptions &options,
                                 int titlePages,
                                 const QString &inPdf,
                                 const QString &outPdf,
                                 QString *errOut = nullptr);
};

#endif // AIVOLUMERELEASEASSEMBLER_H
