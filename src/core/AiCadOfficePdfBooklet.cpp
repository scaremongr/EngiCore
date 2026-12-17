#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiHostBridge.h"
#include "AiToolCancellation.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonObject>
#include <QLibrary>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QRectF>
#include <QSizeF>
#include <QUuid>
#include <QtMath>

namespace {

int countNonWhitespace(const QString &s)
{
    int c = 0;
    for (const QChar &ch : s) {
        if (!ch.isSpace()) ++c;
    }
    return c;
}

QString classifyGostPaperFormat(double widthMm, double heightMm, bool *isStandardOut = nullptr)
{
    const double sMin = qMin(widthMm, heightMm);
    const double sMax = qMax(widthMm, heightMm);
    struct Fmt { const char *name; double w; double h; };
    static const Fmt kFormats[] = {
        {"A4",   210.0,  297.0},
        {"A3",   297.0,  420.0},
        {"A2",   420.0,  594.0},
        {"A1",   594.0,  841.0},
        {"A0",   841.0, 1189.0},
        {"A4x3", 297.0,  630.0},
        {"A4x4", 297.0,  841.0},
        {"A3x3", 420.0,  891.0},
        {"A3x4", 420.0, 1189.0},
        {"A2x3", 594.0, 1261.0},
        {"A1x3", 841.0, 1783.0}
    };
    constexpr double kTolMm = 8.0;
    for (const auto &f : kFormats) {
        if (qAbs(sMin - f.w) <= kTolMm && qAbs(sMax - f.h) <= kTolMm) {
            if (isStandardOut) *isStandardOut = true;
            return QString::fromLatin1(f.name);
        }
    }
    if (isStandardOut) *isStandardOut = false;
    return QStringLiteral("Нестандарт (%1×%2 мм)").arg(qRound(widthMm)).arg(qRound(heightMm));
}

bool isImageMostlyBlank(const QImage &img)
{
    if (img.isNull() || img.width() <= 0 || img.height() <= 0) return true;
    QImage rgb;
    if (img.hasAlphaChannel()) {
        // Composite onto white paper first so transparent PDF backgrounds are never miscounted as black ink!
        rgb = QImage(img.size(), QImage::Format_RGB32);
        rgb.fill(Qt::white);
        QPainter p(&rgb);
        p.drawImage(0, 0, img);
        p.end();
    } else {
        rgb = (img.format() == QImage::Format_RGB32) ? img : img.convertToFormat(QImage::Format_RGB32);
    }
    const int total = rgb.width() * rgb.height();
    int darkPixels = 0;
    for (int y = 0; y < rgb.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        for (int x = 0; x < rgb.width(); ++x) {
            const QRgb px = line[x];
            if (qRed(px) < 240 || qGreen(px) < 240 || qBlue(px) < 240) {
                ++darkPixels;
            }
        }
    }
    return (static_cast<double>(darkPixels) / static_cast<double>(qMax(1, total))) < 0.0025;
}

QList<int> parsePageRangeList(const QString &rangeStr, int totalPages)
{
    QList<int> out;
    if (totalPages <= 0) return out;
    const QString trimmed = rangeStr.trimmed();
    if (trimmed.isEmpty()) {
        out.reserve(totalPages);
        for (int i = 0; i < totalPages; ++i) out.append(i);
        return out;
    }
    const QStringList parts = trimmed.split(QRegularExpression(QStringLiteral("[,;\\s]+")), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        const int dash = part.indexOf(QChar('-'));
        if (dash > 0) {
            bool okA = false, okB = false;
            int a = part.left(dash).toInt(&okA);
            int b = part.mid(dash + 1).toInt(&okB);
            if (okA && okB) {
                a = qBound(1, a, totalPages);
                b = qBound(1, b, totalPages);
                if (a <= b) {
                    for (int p = a; p <= b; ++p) out.append(p - 1);
                } else {
                    for (int p = a; p >= b; --p) out.append(p - 1);
                }
            }
        } else {
            bool ok = false;
            const int p = part.toInt(&ok);
            if (ok && p >= 1 && p <= totalPages) {
                out.append(p - 1);
            }
        }
    }
    return out;
}

QPageLayout makeExactPointPageLayout(const QSizeF &ptSize)
{
    const double w = qMax(36.0, ptSize.width());
    const double h = qMax(36.0, ptSize.height());
    if (w > h + 0.5) {
        // Qt QPageSize stores portrait dimensions when combined with Landscape orientation
        QPageSize ps(QSizeF(h, w), QPageSize::Point, QString(), QPageSize::ExactMatch);
        return QPageLayout(ps, QPageLayout::Landscape, QMarginsF(0, 0, 0, 0), QPageLayout::Point);
    }
    QPageSize ps(QSizeF(w, h), QPageSize::Point, QString(), QPageSize::ExactMatch);
    return QPageLayout(ps, QPageLayout::Portrait, QMarginsF(0, 0, 0, 0), QPageLayout::Point);
}

} // namespace

QJsonObject AiCadOfficeEngine::inspectPdfBooklet(const QJsonObject &args)
{
    const int origPlotId = args.value("_orig_plot_id").toInt(0);
    const int plotId = args.value("plot_id").toInt(0);
    const int reportedPlotId = origPlotId > 0 ? origPlotId : plotId;
    QString filePath = args.value("file_path").toString().trimmed();
    QString docTitle = args.value("_doc_title").toString();
    bool cleanupFile = false;

    if (filePath.isEmpty() && plotId > 0) {
        auto *host = AiHostRegistry::host();
        if (!host->isHostReady()) {
            return makeError(QStringLiteral("Недоступно хранилище проектов для загрузки plot_id %1. Укажите локальный file_path.").arg(plotId));
        }
        AiHostDocumentInfo docInfo;
        if (!host->getDocumentInfo(plotId, docInfo)) {
            return makeError(QStringLiteral("Документ plot_id=%1 не найден.").arg(plotId));
        }
        docTitle = docInfo.displayTitle.isEmpty()
            ? (docInfo.nameTop + (docInfo.name.isEmpty() ? QString() : (QStringLiteral(" / ") + docInfo.name)))
            : docInfo.displayTitle;
        QString ext = docInfo.extension.trimmed().toLower();
        if (ext.isEmpty()) ext = QStringLiteral("pdf");
        const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
        filePath = defaultTempDir() + QStringLiteral("pdf_inspect_%1_%2.%3").arg(plotId).arg(uid, ext);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, filePath, &dlErr) || !QFileInfo::exists(filePath)) {
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать PDF #%1 из хранилища.").arg(plotId) : dlErr);
        }
        cleanupFile = true;
    }

    auto cleanup = [&]() {
        if (cleanupFile && !filePath.isEmpty()) QFile::remove(filePath);
    };

    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        cleanup();
        return makeError(QStringLiteral("PDF-файл не найден: %1").arg(filePath));
    }

#ifdef _DEBUG
    const QString pdfDllName = QStringLiteral("Qt6Pdfd");
#else
    const QString pdfDllName = QStringLiteral("Qt6Pdf");
#endif
    QLibrary pdfLib(pdfDllName);
    if (!pdfLib.load()) {
        cleanup();
        return makeError(QStringLiteral("Для проверки PDF-тома требуется библиотека %1.dll рядом с VProject.exe.").arg(pdfDllName));
    }

    QPdfDocument pdf;
    if (pdf.load(filePath) != QPdfDocument::Error::None) {
        cleanup();
        return makeError(QStringLiteral("Не удалось открыть PDF-документ: %1").arg(QFileInfo(filePath).fileName()));
    }

    const int totalPages = pdf.pageCount();
    const int maxDetail = qBound(1, args.value("max_pages_detail").toInt(200), 1000);
    const qint64 fileSizeBytes = QFileInfo(filePath).size();

    QMap<QString, int> formatCounts;
    QJsonArray pagesArr;
    QJsonArray blankPages;
    QJsonArray scannedPages;
    QJsonArray nonStandardPages;
    QJsonArray warnings;

    int textPagesCount = 0;
    int scannedPagesCount = 0;
    int blankPagesCount = 0;
    int a4PortraitCount = 0;
    int a4LandscapeCount = 0;
    QString prevA4Orient;
    int a4OrientSwitches = 0;

    for (int i = 0; i < totalPages; ++i) {
        if (AiToolCancellation::isCancelled()) {
            pdf.close();
            cleanup();
            return makeError(QStringLiteral("Проверка PDF-тома остановлена пользователем."));
        }
        const QSizeF pt = pdf.pagePointSize(i);
        const double wMm = pt.width() * 25.4 / 72.0;
        const double hMm = pt.height() * 25.4 / 72.0;
        const QString orient = (wMm > hMm + 1.0)
            ? QStringLiteral("landscape")
            : ((hMm > wMm + 1.0) ? QStringLiteral("portrait") : QStringLiteral("square"));

        bool isStd = false;
        const QString fmt = classifyGostPaperFormat(wMm, hMm, &isStd);
        const QString fmtKey = fmt + QStringLiteral(" ") + orient;
        formatCounts[fmtKey]++;

        if (!isStd) nonStandardPages.append(i + 1);
        if (fmt == QStringLiteral("A4")) {
            if (orient == QStringLiteral("portrait")) ++a4PortraitCount;
            else if (orient == QStringLiteral("landscape")) ++a4LandscapeCount;
            if (!prevA4Orient.isEmpty() && prevA4Orient != orient) {
                ++a4OrientSwitches;
            }
            prevA4Orient = orient;
        }

        const QString txt = pdf.getAllText(i).text().trimmed();
        const int nonWs = countNonWhitespace(txt);
        QString contentType = QStringLiteral("text");
        if (nonWs >= 20) {
            ++textPagesCount;
        } else {
            const QImage thumb = pdf.render(i, QSize(120, 120));
            if (isImageMostlyBlank(thumb)) {
                contentType = QStringLiteral("blank");
                ++blankPagesCount;
                blankPages.append(i + 1);
            } else {
                contentType = QStringLiteral("scan");
                ++scannedPagesCount;
                scannedPages.append(i + 1);
            }
        }

        if (i < maxDetail) {
            QJsonObject po{
                {"page", i + 1},
                {"format", fmt},
                {"orientation", orient},
                {"width_mm", qRound(wMm * 10.0) / 10.0},
                {"height_mm", qRound(hMm * 10.0) / 10.0},
                {"is_standard_gost", isStd},
                {"content_type", contentType},
                {"text_chars", nonWs}
            };
            if (nonWs > 0) {
                QString preview = txt.left(120);
                preview.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
                po.insert("text_preview", preview.trimmed());
            }
            pagesArr.append(po);
        }
    }

    pdf.close();
    cleanup();

    if (blankPagesCount > 0) {
        warnings.append(QStringLiteral("Обнаружены пустые страницы (%1 шт.) — проверьте перед сдачей в экспертизу.").arg(blankPagesCount));
    }
    if (!nonStandardPages.isEmpty()) {
        warnings.append(QStringLiteral("Страницы нестандартного формата (не ГОСТ 2.301): %1 шт.").arg(nonStandardPages.size()));
    }
    if (a4PortraitCount > 0 && a4LandscapeCount > 0 && a4OrientSwitches >= 2) {
        warnings.append(QStringLiteral("Смешанная ориентация листов A4 (книжных: %1, альбомных: %2, переключений: %3) — проверьте, нет ли перевёрнутых страниц.")
                            .arg(a4PortraitCount).arg(a4LandscapeCount).arg(a4OrientSwitches));
    }
    if (scannedPagesCount > 0 && textPagesCount > 0) {
        warnings.append(QStringLiteral("Том комбинированный: %1 векторных страниц с текстом и %2 страниц-сканов без текстового слоя (для МГЭ желателен OCR).")
                            .arg(textPagesCount).arg(scannedPagesCount));
    } else if (scannedPagesCount == totalPages && totalPages > 0) {
        warnings.append(QStringLiteral("Весь том является сканом без текстового слоя (%1 стр.).").arg(totalPages));
    }

    QJsonObject breakdownObj;
    for (auto it = formatCounts.cbegin(); it != formatCounts.cend(); ++it) {
        breakdownObj.insert(it.key(), it.value());
    }

    return makeOk(QJsonObject{
        {"plot_id", reportedPlotId},
        {"title", docTitle.isEmpty() ? QFileInfo(filePath).fileName() : docTitle},
        {"file_size_bytes", fileSizeBytes},
        {"total_pages", totalPages},
        {"text_pages_count", textPagesCount},
        {"scanned_pages_count", scannedPagesCount},
        {"blank_pages_count", blankPagesCount},
        {"blank_pages", blankPages},
        {"scanned_pages", scannedPages},
        {"non_standard_pages", nonStandardPages},
        {"formats_breakdown", breakdownObj},
        {"warnings_count", warnings.size()},
        {"warnings", warnings},
        {"pages_truncated", totalPages > maxDetail},
        {"pages", pagesArr}
    });
}

QJsonObject AiCadOfficeEngine::mergePdfFiles(const QJsonObject &args)
{
    const QJsonArray sources = args.value("sources").toArray();
    if (sources.isEmpty()) {
        return makeError(QStringLiteral("Укажите непустой массив sources ([{file_path или plot_id, page_range?}])."));
    }

    const int dpi = qBound(96, args.value("dpi").toInt(180), 300);
    const QString title = args.value("title").toString(QStringLiteral("Сшитый PDF-том")).trimmed();

    QString outPath = args.value("output_path").toString().trimmed();
    if (outPath.isEmpty()) {
        const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
        outPath = defaultTempDir() + QStringLiteral("merged_booklet_%1.pdf").arg(uid);
    }
    QDir().mkpath(QFileInfo(outPath).absolutePath());

    // Primary path: lossless vector & text-layer-preserving merge via AiDwgCore (PdfPig PdfDocumentBuilder)
    // Required by Russian Order 783/pr so Word/Excel/DWG PDFs keep vectors & selectable Cyrillic text!
    if (!args.value(QStringLiteral("force_raster_merge")).toBool(false) && !AiDwgEngine::findDwgCoreExe().isEmpty()) {
        QJsonObject losslessReq{
            {"sources", sources},
            {"title", title},
            {"dpi", dpi},
            {"add_bookmarks", args.value(QStringLiteral("add_bookmarks")).toBool(true)},
            {"output_path", QDir::toNativeSeparators(outPath)}
        };
        const QJsonObject losslessRes = AiDwgEngine::mergePdfLossless(losslessReq);
        if (losslessRes.value("ok").toBool() && QFileInfo::exists(outPath)) {
            return losslessRes;
        }
    }

    // Pre-check Qt6Pdf availability if any source is a PDF
    bool hasPdfSource = false;
    for (const QJsonValue &sv : sources) {
        const QString p = sv.isString() ? sv.toString() : sv.toObject().value("file_path").toString();
        if (QFileInfo(p).suffix().toLower() == QStringLiteral("pdf")) {
            hasPdfSource = true;
            break;
        }
    }

#ifdef _DEBUG
    const QString pdfDllName = QStringLiteral("Qt6Pdfd");
#else
    const QString pdfDllName = QStringLiteral("Qt6Pdf");
#endif
    QLibrary pdfLib(pdfDllName);
    if (hasPdfSource && !pdfLib.load()) {
        return makeError(QStringLiteral("Для сшивки PDF-файлов требуется библиотека %1.dll рядом с VProject.exe.").arg(pdfDllName));
    }

    QPdfWriter writer(outPath);
    writer.setResolution(dpi);
    writer.setCreator(QStringLiteral("VProject AI Engineer"));
    writer.setTitle(title);

    QPainter painter;
    bool painterStarted = false;
    int totalPagesWritten = 0;
    QJsonArray mergedSourcesInfo;

    auto startOrNextPage = [&](const QSizeF &ptSize) -> bool {
        const QPageLayout layout = makeExactPointPageLayout(ptSize);
        if (!painterStarted) {
            writer.setPageLayout(layout);
            if (!painter.begin(&writer)) {
                return false;
            }
            painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
            painterStarted = true;
            return true;
        }
        writer.setPageLayout(layout);
        return writer.newPage();
    };

    for (int sIdx = 0; sIdx < sources.size(); ++sIdx) {
        if (AiToolCancellation::isCancelled()) {
            if (painterStarted) painter.end();
            QFile::remove(outPath);
            return makeError(QStringLiteral("Сшивка PDF-тома остановлена пользователем."));
        }

        QString srcPath;
        QString pageRange;
        QString label;
        if (sources.at(sIdx).isString()) {
            srcPath = sources.at(sIdx).toString().trimmed();
            label = QFileInfo(srcPath).fileName();
        } else {
            const QJsonObject so = sources.at(sIdx).toObject();
            srcPath = so.value("file_path").toString().trimmed();
            pageRange = so.value("page_range").toString().trimmed();
            label = so.value("label").toString(QFileInfo(srcPath).fileName());
        }

        if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) {
            if (painterStarted) painter.end();
            QFile::remove(outPath);
            return makeError(QStringLiteral("Источник #%1 не найден: %2").arg(sIdx + 1).arg(srcPath));
        }

        const QString ext = QFileInfo(srcPath).suffix().toLower();
        if (ext == QStringLiteral("pdf")) {
            QPdfDocument pdf;
            if (pdf.load(srcPath) != QPdfDocument::Error::None) {
                if (painterStarted) painter.end();
                QFile::remove(outPath);
                return makeError(QStringLiteral("Не удалось открыть исходный PDF #%1: %2").arg(sIdx + 1).arg(label));
            }
            const QList<int> pageIndices = parsePageRangeList(pageRange, pdf.pageCount());
            int pagesFromSource = 0;
            for (int pgIdx : pageIndices) {
                if (AiToolCancellation::isCancelled()) {
                    pdf.close();
                    if (painterStarted) painter.end();
                    QFile::remove(outPath);
                    return makeError(QStringLiteral("Сшивка PDF-тома остановлена пользователем."));
                }
                const QSizeF ptSize = pdf.pagePointSize(pgIdx);
                if (!startOrNextPage(ptSize)) {
                    pdf.close();
                    if (painterStarted) painter.end();
                    QFile::remove(outPath);
                    return makeError(QStringLiteral("Ошибка записи страницы %1 из %2 в выходной PDF.").arg(pgIdx + 1).arg(label));
                }

                // Render crisp page image capped to 4200px max dimension to prevent OOM on A0
                int pxW = qMax(100, qRound(ptSize.width() * dpi / 72.0));
                int pxH = qMax(100, qRound(ptSize.height() * dpi / 72.0));
                const int maxDim = qMax(pxW, pxH);
                if (maxDim > 4200) {
                    const double scale = 4200.0 / static_cast<double>(maxDim);
                    pxW = qMax(100, qRound(pxW * scale));
                    pxH = qMax(100, qRound(pxH * scale));
                }
                const QImage rendered = pdf.render(pgIdx, QSize(pxW, pxH));
                painter.fillRect(QRectF(0, 0, writer.width(), writer.height()), Qt::white);
                if (!rendered.isNull()) {
                    painter.drawImage(QRectF(0, 0, writer.width(), writer.height()), rendered);
                }
                ++totalPagesWritten;
                ++pagesFromSource;
            }
            pdf.close();
            mergedSourcesInfo.append(QJsonObject{
                {"source", label},
                {"type", QStringLiteral("pdf")},
                {"pages_added", pagesFromSource}
            });
        } else {
            // Raster image (.png, .jpg, .tif, .bmp, .webp)
            QImageReader reader(srcPath);
            reader.setAutoTransform(true);
            const QImage img = reader.read();
            if (img.isNull()) {
                if (painterStarted) painter.end();
                QFile::remove(outPath);
                return makeError(QStringLiteral("Не удалось прочитать изображение/документ #%1 (%2): поддерживаются PDF и растровые сканы (PNG/JPG/TIF/BMP).")
                                     .arg(sIdx + 1).arg(label));
            }
            // Compute physical size in points: preserve DPI-derived size ONLY if it matches a standard GOST format
            // (e.g. a 300-DPI A3/A2 scan); otherwise fit cleanly onto standard GOST A4 (portrait or landscape)
            // so screenshots/phone scans never create non-standard page sizes in an MGE booklet!
            QSizeF ptSize;
            const double dpmX = img.dotsPerMeterX();
            const double dpmY = img.dotsPerMeterY();
            const double dpiX = dpmX > 0 ? (dpmX * 0.0254) : 0.0;
            const double dpiY = dpmY > 0 ? (dpmY * 0.0254) : 0.0;
            if (dpiX >= 100.0 && dpiX <= 600.0 && dpiY >= 100.0 && dpiY <= 600.0) {
                const double wMm = img.width() * 25.4 / dpiX;
                const double hMm = img.height() * 25.4 / dpiY;
                bool isStd = false;
                classifyGostPaperFormat(wMm, hMm, &isStd);
                if (isStd) {
                    ptSize = QSizeF(wMm * 72.0 / 25.4, hMm * 72.0 / 25.4);
                }
            }
            if (ptSize.isEmpty()) {
                // Standard GOST A4 portrait (595.28 x 841.89 pt) or A4 landscape if wider than tall
                ptSize = (img.width() > img.height())
                    ? QSizeF(841.89, 595.28)
                    : QSizeF(595.28, 841.89);
            }

            if (!startOrNextPage(ptSize)) {
                if (painterStarted) painter.end();
                QFile::remove(outPath);
                return makeError(QStringLiteral("Ошибка записи изображения %1 в выходной PDF.").arg(label));
            }
            const QRectF pageRect(0, 0, writer.width(), writer.height());
            painter.fillRect(pageRect, Qt::white);
            QSizeF targetSize = img.size();
            targetSize.scale(pageRect.size(), Qt::KeepAspectRatio);
            const QRectF drawRect(
                (pageRect.width() - targetSize.width()) / 2.0,
                (pageRect.height() - targetSize.height()) / 2.0,
                targetSize.width(),
                targetSize.height());
            painter.drawImage(drawRect, img);
            ++totalPagesWritten;
            mergedSourcesInfo.append(QJsonObject{
                {"source", label},
                {"type", QStringLiteral("image")},
                {"pages_added", 1}
            });
        }
    }

    if (painterStarted) {
        painter.end();
    }
    if (totalPagesWritten == 0) {
        QFile::remove(outPath);
        return makeError(QStringLiteral("Ни одной страницы не было добавлено в выходной PDF."));
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"total_pages", totalPagesWritten},
        {"sources_merged", mergedSourcesInfo.size()},
        {"sources_detail", mergedSourcesInfo},
        {"dpi", dpi},
        {"file_size_bytes", QFileInfo(outPath).size()},
        {"generated", true}
    };

    QJsonObject upArgs = args;
    if (!upArgs.contains("project_id") && upArgs.value("upload_project_id").toInt(0) > 0) {
        upArgs.insert("project_id", upArgs.value("upload_project_id").toInt());
    }
    if (upArgs.value("name").toString().trimmed().isEmpty() && !upArgs.value("name_bottom").toString().trimmed().isEmpty()) {
        upArgs.insert("name", upArgs.value("name_bottom").toString().trimmed());
    }
    const QJsonObject uploadInfo = uploadAndApplyMetadata(outPath, upArgs);
    for (auto it = uploadInfo.constBegin(); it != uploadInfo.constEnd(); ++it) {
        res.insert(it.key(), it.value());
    }
    return makeOk(res);
}
