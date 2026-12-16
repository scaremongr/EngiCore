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

struct AICORE_EXPORT AiVolumeReleaseRequest
{
    QString volumeCode;
    QString projectName;
    QString outputDir;
    QString volumeBaseName;
    QList<AiVolumeArtifactEntry> entries;
    QList<AiVolumeRemarkInput> remarks;
    bool overwriteDest = false;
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
};

#endif // AIVOLUMERELEASEASSEMBLER_H
