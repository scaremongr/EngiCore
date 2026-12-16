#include "AiVolumeReleaseAssembler.h"

#include "AiOfficeConversionAdapter.h"
#include "AiOoxmlPackage.h"
#include "AiToolCancellation.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLibrary>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QTemporaryDir>
#include <QtMath>
#include <algorithm>

namespace {

QString computeFileSha256Hex(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
}

QImage compositePdfWhite(const QImage &src)
{
    if (src.isNull()) return {};
    QImage out(src.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(0, 0, src);
    p.end();
    return out;
}

QPageLayout makeExactPageLayoutPt(const QSizeF &ptSize)
{
    const double w = qMax(72.0, ptSize.width());
    const double h = qMax(72.0, ptSize.height());
    if (w > h + 0.5) {
        QPageSize ps(QSizeF(h, w), QPageSize::Point, QString(), QPageSize::ExactMatch);
        return QPageLayout(ps, QPageLayout::Landscape, QMarginsF(0, 0, 0, 0), QPageLayout::Point);
    }
    QPageSize ps(QSizeF(w, h), QPageSize::Point, QString(), QPageSize::ExactMatch);
    return QPageLayout(ps, QPageLayout::Portrait, QMarginsF(0, 0, 0, 0), QPageLayout::Point);
}

} // namespace

QJsonObject AiVolumeMappedRemark::toJson() const
{
    return QJsonObject{
        {QStringLiteral("remark_id"), remarkId},
        {QStringLiteral("source_artifact_id"), sourceArtifactId},
        {QStringLiteral("source_part_path"), sourcePartPath},
        {QStringLiteral("source_block_path"), sourceBlockPath},
        {QStringLiteral("source_page_number"), sourcePageNumber},
        {QStringLiteral("output_pdf_page_number"), outputPdfPageNumber},
        {QStringLiteral("normalized_rect"), QJsonObject{
            {QStringLiteral("x"), normalizedRect.x()},
            {QStringLiteral("y"), normalizedRect.y()},
            {QStringLiteral("width"), normalizedRect.width()},
            {QStringLiteral("height"), normalizedRect.height()}
        }},
        {QStringLiteral("summary"), summary}
    };
}

QJsonObject AiVolumeSheetIndexEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("artifact_id"), artifactId},
        {QStringLiteral("section_code"), sectionCode},
        {QStringLiteral("title"), title},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("start_page"), startPage},
        {QStringLiteral("end_page"), endPage},
        {QStringLiteral("page_count"), pageCount},
        {QStringLiteral("source_sha256"), sourceSha256}
    };
}

QJsonObject AiVolumeBookmarkEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("title"), title},
        {QStringLiteral("section_code"), sectionCode},
        {QStringLiteral("artifact_id"), artifactId},
        {QStringLiteral("target_page_number"), targetPageNumber}
    };
}

QJsonObject AiVolumeUntouchedPartRecord::toJson() const
{
    return QJsonObject{
        {QStringLiteral("artifact_id"), artifactId},
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("sha256"), sha256}
    };
}

QJsonObject AiVolumeReleaseResult::toJson() const
{
    QJsonArray siArr, bmArr, rmArr, upArr;
    for (const AiVolumeSheetIndexEntry &s : sheetIndex) siArr.append(s.toJson());
    for (const AiVolumeBookmarkEntry &b : bookmarks) bmArr.append(b.toJson());
    for (const AiVolumeMappedRemark &r : mappedRemarks) rmArr.append(r.toJson());
    for (const AiVolumeUntouchedPartRecord &u : untouchedPartsProtocol) upArr.append(u.toJson());

    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("published"), published},
        {QStringLiteral("volume_pdf_path"), volumePdfPath},
        {QStringLiteral("manifest_json_path"), manifestJsonPath},
        {QStringLiteral("structure_fingerprint_sha256"), structureFingerprintSha256},
        {QStringLiteral("total_pages"), totalPages},
        {QStringLiteral("sheet_index"), siArr},
        {QStringLiteral("bookmarks"), bmArr},
        {QStringLiteral("mapped_remarks"), rmArr},
        {QStringLiteral("untouched_parts_protocol"), upArr},
        {QStringLiteral("missing_or_corrupt_items"), QJsonArray::fromStringList(missingOrCorruptItems)}
    };
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

bool AiVolumeReleaseAssembler::assembleVolume(const AiVolumeReleaseRequest &req,
                                              AiVolumeReleaseResult &resOut)
{
    resOut = AiVolumeReleaseResult{};

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Сборка выпуска тома отменена пользователем.");
        return false;
    }

    if (req.outputDir.trimmed().isEmpty() || req.volumeBaseName.trimmed().isEmpty()) {
        resOut.error = QStringLiteral("Не указан outputDir или volumeBaseName.");
        return false;
    }
    if (req.entries.isEmpty()) {
        resOut.error = QStringLiteral("Список вложений тома пуст.");
        return false;
    }

    const QString cleanDir = QDir::cleanPath(req.outputDir);
    const QString finalPdfPath = cleanDir + QLatin1Char('/') + req.volumeBaseName.trimmed() + QStringLiteral(".pdf");
    const QString finalManifestPath = cleanDir + QLatin1Char('/') + req.volumeBaseName.trimmed() + QStringLiteral("_manifest.json");
    resOut.volumePdfPath = finalPdfPath;
    resOut.manifestJsonPath = finalManifestPath;

    if (!req.overwriteDest && (QFileInfo::exists(finalPdfPath) || QFileInfo::exists(finalManifestPath))) {
        resOut.error = QStringLiteral("Выходные файлы тома уже существуют и overwriteDest=false.");
        return false;
    }

#ifdef _DEBUG
    const QString pdfDllName = QStringLiteral("Qt6Pdfd");
#else
    const QString pdfDllName = QStringLiteral("Qt6Pdf");
#endif
    QLibrary pdfLib(pdfDllName);
    if (!pdfLib.load()) {
        resOut.error = QStringLiteral("Для сборки PDF-тома требуется библиотека %1.dll.").arg(pdfDllName);
        return false;
    }

    QTemporaryDir stageDir;
    if (!stageDir.isValid()) {
        resOut.error = QStringLiteral("Не удалось создать временный каталог сборки тома.");
        return false;
    }

    struct ResolvedEntry {
        AiVolumeArtifactEntry entry;
        QString pdfPath;
        int pageCount = 0;
        QString sourceSha256;
    };
    QList<ResolvedEntry> resolved;
    QHash<QString, AiVolumeSheetIndexEntry> indexByArtifactId;

    int runningPage1 = 1;

    // 1. Strict integrity validation of every attachment + OOXML untouched-parts protocol
    for (int i = 0; i < req.entries.size(); ++i) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Сборка выпуска тома отменена пользователем.");
            return false;
        }
        const AiVolumeArtifactEntry &e = req.entries.at(i);
        const QString kind = e.kind.trimmed().toLower();
        if (e.sourcePath.trimmed().isEmpty() || !QFileInfo::exists(e.sourcePath)) {
            resOut.missingOrCorruptItems.append(QStringLiteral("%1: missing_file (%2)").arg(e.artifactId, e.sourcePath));
            resOut.error = QStringLiteral("Отсутствует вложение '%1': %2").arg(e.artifactId, e.sourcePath);
            return false;
        }

        const QString srcSha = computeFileSha256Hex(e.sourcePath);
        if (kind == QLatin1String("docx") || kind == QLatin1String("xlsx")) {
            AiOoxmlPackage pkg;
            QString openErr;
            if (!pkg.open(e.sourcePath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr) || !pkg.audit().ok) {
                const QString msg = QStringLiteral("%1: corrupt_ooxml (%2)").arg(e.artifactId, openErr);
                resOut.missingOrCorruptItems.append(msg);
                resOut.error = QStringLiteral("Повреждён OOXML-пакет '%1': %2").arg(e.artifactId, openErr);
                return false;
            }
            QStringList sortedParts = pkg.partPaths();
            std::sort(sortedParts.begin(), sortedParts.end());
            for (const QString &pp : sortedParts) {
                AiVolumeUntouchedPartRecord rec;
                rec.artifactId = e.artifactId;
                rec.partPath = pp;
                rec.sha256 = QString::fromLatin1(pkg.partSha256(pp).toHex());
                resOut.untouchedPartsProtocol.append(rec);
            }
        } else if (kind != QLatin1String("pdf")) {
            resOut.missingOrCorruptItems.append(QStringLiteral("%1: unsupported_kind (%2)").arg(e.artifactId, e.kind));
            resOut.error = QStringLiteral("Неподдерживаемый тип вложения '%1': %2").arg(e.artifactId, e.kind);
            return false;
        }

        QString entryPdfPath = e.sourcePath;
        if (kind != QLatin1String("pdf")) {
            entryPdfPath = stageDir.filePath(QStringLiteral("entry_%1.pdf").arg(i));
            if (req.customDocumentToPdf) {
                QString convErr;
                if (!req.customDocumentToPdf(e, entryPdfPath, convErr) || !QFileInfo::exists(entryPdfPath)) {
                    const QString msg = QStringLiteral("%1: conversion_failed (%2)").arg(e.artifactId, convErr);
                    resOut.missingOrCorruptItems.append(msg);
                    resOut.error = msg;
                    return false;
                }
            } else {
                AiOfficeConversionRequest creq;
                creq.sourcePath = e.sourcePath;
                creq.outputPath = entryPdfPath;
                creq.targetFormat = QStringLiteral("pdf");
                creq.overwriteDest = true;
                AiOfficeConversionResult cres;
                if (!AiOfficeConversionAdapter::convertDocument(creq, cres)) {
                    const QString msg = QStringLiteral("%1: conversion_failed (%2)").arg(e.artifactId, cres.error);
                    resOut.missingOrCorruptItems.append(msg);
                    resOut.error = msg;
                    return false;
                }
            }
        }

        QPdfDocument pdf;
        if (pdf.load(entryPdfPath) != QPdfDocument::Error::None || pdf.pageCount() <= 0) {
            const QString msg = QStringLiteral("%1: corrupt_or_empty_pdf (%2)").arg(e.artifactId, entryPdfPath);
            resOut.missingOrCorruptItems.append(msg);
            resOut.error = QStringLiteral("Повреждён или пуст PDF-компонент '%1'.").arg(e.artifactId);
            return false;
        }
        const int actualPages = pdf.pageCount();
        if (e.expectedPageCount > 0 && actualPages != e.expectedPageCount) {
            const QString msg = QStringLiteral("%1: page_count_mismatch expected=%2 actual=%3")
                                    .arg(e.artifactId).arg(e.expectedPageCount).arg(actualPages);
            resOut.missingOrCorruptItems.append(msg);
            resOut.error = QStringLiteral("Несовпадение числа страниц во вложении '%1': ожидалось %2, фактически %3.")
                               .arg(e.artifactId).arg(e.expectedPageCount).arg(actualPages);
            return false;
        }

        AiVolumeSheetIndexEntry sie;
        sie.artifactId = e.artifactId;
        sie.sectionCode = e.sectionCode;
        sie.title = e.title;
        sie.kind = kind;
        sie.startPage = runningPage1;
        sie.endPage = runningPage1 + actualPages - 1;
        sie.pageCount = actualPages;
        sie.sourceSha256 = srcSha;
        resOut.sheetIndex.append(sie);
        indexByArtifactId.insert(e.artifactId, sie);

        AiVolumeBookmarkEntry bm;
        bm.title = e.title;
        bm.sectionCode = e.sectionCode;
        bm.artifactId = e.artifactId;
        bm.targetPageNumber = runningPage1;
        resOut.bookmarks.append(bm);

        resolved.append(ResolvedEntry{e, entryPdfPath, actualPages, srcSha});
        runningPage1 += actualPages;
    }

    resOut.totalPages = runningPage1 - 1;

    // 2. Map source remarks -> output volume PDF pages keeping canonical locators intact
    for (const AiVolumeRemarkInput &rm : req.remarks) {
        if (!indexByArtifactId.contains(rm.sourceArtifactId)) {
            const QString msg = QStringLiteral("remark '%1' targets unknown artifact '%2'")
                                    .arg(rm.remarkId, rm.sourceArtifactId);
            resOut.missingOrCorruptItems.append(msg);
            resOut.error = msg;
            return false;
        }
        const AiVolumeSheetIndexEntry &sie = indexByArtifactId.value(rm.sourceArtifactId);
        if (rm.sourcePageNumber < 1 || rm.sourcePageNumber > sie.pageCount) {
            const QString msg = QStringLiteral("remark '%1' sourcePage=%2 exceeds artifact '%3' pageCount=%4")
                                    .arg(rm.remarkId).arg(rm.sourcePageNumber).arg(rm.sourceArtifactId).arg(sie.pageCount);
            resOut.missingOrCorruptItems.append(msg);
            resOut.error = msg;
            return false;
        }
        AiVolumeMappedRemark mapped;
        mapped.remarkId = rm.remarkId;
        mapped.sourceArtifactId = rm.sourceArtifactId;
        mapped.sourcePartPath = rm.sourcePartPath;
        mapped.sourceBlockPath = rm.sourceBlockPath;
        mapped.sourcePageNumber = rm.sourcePageNumber;
        mapped.outputPdfPageNumber = sie.startPage + (rm.sourcePageNumber - 1);
        mapped.normalizedRect = rm.normalizedRect;
        mapped.summary = rm.summary;
        resOut.mappedRemarks.append(mapped);
    }

    // 3. Render merged volume PDF into staging file first
    const QString stagedPdf = stageDir.filePath(QStringLiteral("volume_staged.pdf"));
    {
        QPdfWriter writer(stagedPdf);
        writer.setResolution(150);
        writer.setTitle(req.volumeCode + QStringLiteral(" ") + req.projectName);
        QPainter painter;
        bool painterActive = false;

        for (const ResolvedEntry &re : resolved) {
            QPdfDocument srcPdf;
            if (srcPdf.load(re.pdfPath) != QPdfDocument::Error::None) {
                resOut.missingOrCorruptItems.append(QStringLiteral("%1: reopen_pdf_failed").arg(re.entry.artifactId));
                resOut.error = QStringLiteral("Не удалось повторно открыть PDF для сборки: %1").arg(re.pdfPath);
                return false;
            }
            for (int p = 0; p < re.pageCount; ++p) {
                if (AiToolCancellation::isCancelled()) {
                    if (painterActive) painter.end();
                    resOut.error = QStringLiteral("Сборка PDF-тома отменена пользователем.");
                    return false;
                }
                const QSizeF ptSize = srcPdf.pagePointSize(p);
                writer.setPageLayout(makeExactPageLayoutPt(ptSize));
                if (!painterActive) {
                    if (!painter.begin(&writer)) {
                        resOut.error = QStringLiteral("Не удалось инициализировать QPdfWriter для сборки тома.");
                        return false;
                    }
                    painterActive = true;
                } else {
                    if (!writer.newPage()) {
                        painter.end();
                        resOut.error = QStringLiteral("Не удалось добавить страницу в собираемый PDF-том.");
                        return false;
                    }
                }
                const QSize renderPx(qMax(16, qRound(ptSize.width() * 150.0 / 72.0)),
                                     qMax(16, qRound(ptSize.height() * 150.0 / 72.0)));
                const QImage pageImg = compositePdfWhite(srcPdf.render(p, renderPx));
                const QRect pagePaintRect = writer.pageLayout().paintRectPixels(writer.resolution());
                painter.drawImage(pagePaintRect, pageImg);
            }
        }
        if (painterActive) painter.end();
    }

    // 4. Post-merge verification on staged PDF before publishing
    {
        QPdfDocument verifyPdf;
        if (verifyPdf.load(stagedPdf) != QPdfDocument::Error::None ||
            verifyPdf.pageCount() != resOut.totalPages) {
            resOut.missingOrCorruptItems.append(
                QStringLiteral("merged_pdf_page_count_mismatch expected=%1 actual=%2")
                    .arg(resOut.totalPages).arg(verifyPdf.pageCount()));
            resOut.error = QStringLiteral("Итоговый PDF тома неполный: ожидалось %1 стр., получено %2.")
                               .arg(resOut.totalPages).arg(verifyPdf.pageCount());
            return false;
        }
    }

    // 5. Compute deterministic structure fingerprint SHA-256 (zero timestamps/output paths!)
    {
        QJsonArray siArr, bmArr, rmArr, upArr;
        for (const AiVolumeSheetIndexEntry &s : resOut.sheetIndex) siArr.append(s.toJson());
        for (const AiVolumeBookmarkEntry &b : resOut.bookmarks) bmArr.append(b.toJson());
        for (const AiVolumeMappedRemark &r : resOut.mappedRemarks) rmArr.append(r.toJson());
        for (const AiVolumeUntouchedPartRecord &u : resOut.untouchedPartsProtocol) upArr.append(u.toJson());
        const QJsonObject canonical{
            {QStringLiteral("volume_code"), req.volumeCode},
            {QStringLiteral("project_name"), req.projectName},
            {QStringLiteral("total_pages"), resOut.totalPages},
            {QStringLiteral("sheet_index"), siArr},
            {QStringLiteral("bookmarks"), bmArr},
            {QStringLiteral("mapped_remarks"), rmArr},
            {QStringLiteral("untouched_parts_protocol"), upArr}
        };
        const QByteArray bytes = QJsonDocument(canonical).toJson(QJsonDocument::Compact);
        resOut.structureFingerprintSha256 = QString::fromLatin1(
            QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    }

    // 6. Publish PDF and manifest atomically into outputDir
    QDir().mkpath(cleanDir);
    if (req.overwriteDest) {
        QFile::remove(finalPdfPath);
        QFile::remove(finalManifestPath);
    }
    if (!QFile::copy(stagedPdf, finalPdfPath)) {
        resOut.error = QStringLiteral("Не удалось опубликовать PDF-том: %1").arg(finalPdfPath);
        return false;
    }

    resOut.complete = true;
    resOut.published = true;
    resOut.ok = true;

    QFile mf(finalManifestPath);
    if (!mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QFile::remove(finalPdfPath);
        resOut.complete = false;
        resOut.published = false;
        resOut.ok = false;
        resOut.error = QStringLiteral("Не удалось записать манифест тома: %1").arg(finalManifestPath);
        return false;
    }
    mf.write(QJsonDocument(resOut.toJson()).toJson(QJsonDocument::Indented));
    mf.close();

    return true;
}
