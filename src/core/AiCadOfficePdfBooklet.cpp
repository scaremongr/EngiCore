#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiToolCancellation.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiPdfVectorExtractor.h"
#include "documents/AiPdfVisualDiffEngine.h"
#include "documents/AiRasterToCadVectorizer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonObject>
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

bool tryParseStrictPositiveInt(const QString &s, int &valOut)
{
    valOut = 0;
    if (s.isEmpty()) return false;
    for (const QChar ch : s) {
        if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) return false;
    }
    bool ok = false;
    const int v = s.toInt(&ok);
    if (!ok || v < 1) return false;
    valOut = v;
    return true;
}

bool parsePageRangeListStrict(const QString &rangeStr,
                              int totalPages,
                              int sourceIndex1,
                              QList<int> &outZeroBased,
                              QString *errOut)
{
    outZeroBased.clear();
    if (totalPages <= 0) {
        if (errOut) *errOut = QStringLiteral("Источник #%1: документ не содержит страниц.").arg(sourceIndex1);
        return false;
    }
    const QString trimmed = rangeStr.trimmed();
    if (trimmed.isEmpty()) {
        outZeroBased.reserve(totalPages);
        for (int i = 0; i < totalPages; ++i) outZeroBased.append(i);
        return true;
    }

    const QStringList rawParts = trimmed.split(QRegularExpression(QStringLiteral("[,;]")), Qt::SkipEmptyParts);
    for (const QString &rawPart : rawParts) {
        const QString part = rawPart.trimmed();
        if (part.isEmpty()) continue;

        const int dash = part.indexOf(QLatin1Char('-'));
        if (dash >= 0) {
            if (part.indexOf(QLatin1Char('-'), dash + 1) >= 0) {
                if (errOut) {
                    *errOut = QStringLiteral("Источник #%1: некорректный диапазон страниц '%2' в page_range='%3'.")
                                  .arg(sourceIndex1).arg(part, trimmed);
                }
                return false;
            }
            int a = 0, b = 0;
            if (!tryParseStrictPositiveInt(part.left(dash).trimmed(), a) ||
                !tryParseStrictPositiveInt(part.mid(dash + 1).trimmed(), b)) {
                if (errOut) {
                    *errOut = QStringLiteral("Источник #%1: некорректный диапазон страниц '%2' в page_range='%3'.")
                                  .arg(sourceIndex1).arg(part, trimmed);
                }
                return false;
            }
            if (a > totalPages || b > totalPages) {
                if (errOut) {
                    *errOut = QStringLiteral("Источник #%1: диапазон '%2' выходит за пределы документа (всего страниц: %3).")
                                  .arg(sourceIndex1).arg(part).arg(totalPages);
                }
                return false;
            }
            if (a <= b) {
                for (int p = a; p <= b; ++p) outZeroBased.append(p - 1);
            } else {
                for (int p = a; p >= b; --p) outZeroBased.append(p - 1);
            }
        } else {
            int p = 0;
            if (!tryParseStrictPositiveInt(part, p)) {
                if (errOut) {
                    *errOut = QStringLiteral("Источник #%1: некорректный номер страницы '%2' в page_range='%3'.")
                                  .arg(sourceIndex1).arg(part, trimmed);
                }
                return false;
            }
            if (p > totalPages) {
                if (errOut) {
                    *errOut = QStringLiteral("Источник #%1: страница %2 выходит за пределы документа (всего страниц: %3).")
                                  .arg(sourceIndex1).arg(p).arg(totalPages);
                }
                return false;
            }
            outZeroBased.append(p - 1);
        }
    }

    if (outZeroBased.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("Источник #%1: page_range='%2' не содержит ни одного допустимого номера страницы.")
                          .arg(sourceIndex1).arg(trimmed);
        }
        return false;
    }
    return true;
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

/// Checks an optional path argument against the caller's boundary metadata. The shared policy
/// extracts paths by field name and does not know these fields, so the engine enforces the
/// same roots itself instead of trusting that somebody else has done it.
bool boundaryAllows(const QJsonObject &args, const char *field, const QString &path, bool isWrite, QString *errOut)
{
    if (args.value(QStringLiteral("_block_network_paths")).toBool(false) && AiFileBoundaryPolicy::isNetworkOrUncPath(path)) {
        *errOut = QStringLiteral("Сетевой или UNC-путь в поле «%1» запрещён: %2").arg(QLatin1String(field), path);
        return false;
    }
    const QString key = isWrite ? QStringLiteral("_allowed_write_roots") : QStringLiteral("_allowed_read_roots");
    if (!args.contains(key)) return true;
    const QStringList roots = args.value(key).toVariant().toStringList();
    const QString canon = AiFileBoundaryPolicy::resolveCanonicalPath(path, false);
    if (canon.isEmpty() || roots.isEmpty() || !AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, roots)) {
        *errOut = QStringLiteral("Путь «%1» (поле «%2») выходит за пределы разрешённых папок.").arg(path, QLatin1String(field));
        return false;
    }
    return true;
}

/// Relative output names land in the workspace output folder, not in the process directory.
QString resolveOutputArg(const QJsonObject &args, const char *field, const QString &fallbackDir)
{
    const QString raw = args.value(QLatin1String(field)).toString().trimmed();
    if (raw.isEmpty() || !QDir::isRelativePath(raw)) return raw;
    return QDir::cleanPath(AiFileBoundaryPolicy::resolveDefaultOutputDir(args, fallbackDir) + raw);
}

bool overwriteAllowed(const QJsonObject &args)
{
    if (args.contains(QStringLiteral("_allowed_write_roots"))) {
        return args.value(QStringLiteral("_allow_overwrite_existing")).toBool(false);
    }
    return args.value(QStringLiteral("overwrite_dest")).toBool(false);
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

    const QString inExt = QFileInfo(filePath).suffix().trimmed().toLower();
    const bool isRasterImageInput = (inExt == QLatin1String("png") || inExt == QLatin1String("jpg") ||
                                     inExt == QLatin1String("jpeg") || inExt == QLatin1String("tif") ||
                                     inExt == QLatin1String("tiff") || inExt == QLatin1String("bmp"));
    if (isRasterImageInput) {
        const QString dxfPath = resolveOutputArg(args, "export_dxf_path", defaultTempDir());
        if (dxfPath.isEmpty()) {
            cleanup();
            return makeError(QStringLiteral("Для растрового чертежа (%1) укажите export_dxf_path (.dxf) для векторизации.").arg(QFileInfo(filePath).fileName()));
        }
        QString err;
        AiRasterVectorizeOptions rOpts;
        rOpts.dpi = args.value(QStringLiteral("raster_dpi")).toDouble(0.0); // 0 = as stored in the file
        if (args.contains(QStringLiteral("raster_dpi")) && !(rOpts.dpi >= 50.0 && rOpts.dpi <= 2400.0)) {
            cleanup();
            return makeError(QStringLiteral("Некорректный raster_dpi: ожидается разрешение скана от 50 до 2400."));
        }
        rOpts.allowOverwrite = overwriteAllowed(args);
        const QJsonValue scale = args.value(QStringLiteral("drawing_scale"));
        const QString scaleText = scale.isDouble() ? QString::number(scale.toDouble()) : scale.toString();
        if (!scaleText.trimmed().isEmpty() && !AiPdfVectorExtractor::parseDrawingScale(scaleText, rOpts.drawingScale)) {
            cleanup();
            return makeError(QStringLiteral("Некорректный drawing_scale «%1»: ожидается, например, 1:100.").arg(scaleText));
        }
        if (QFileInfo(dxfPath).suffix().compare(QLatin1String("dxf"), Qt::CaseInsensitive) != 0) {
            cleanup();
            return makeError(QStringLiteral("export_dxf_path должен указывать на файл .dxf: %1").arg(dxfPath));
        }
        if (!boundaryAllows(args, "export_dxf_path", dxfPath, true, &err)) {
            cleanup();
            return makeError(err);
        }
        AiRasterVectorizeResult rRes;
        if (!AiRasterToCadVectorizer::vectorizeImageFile(filePath, dxfPath, rOpts, rRes) || !rRes.ok) {
            cleanup();
            return makeError(rRes.error.isEmpty() ? QStringLiteral("Ошибка векторизации растрового чертежа.") : rRes.error);
        }
        cleanup();
        QJsonObject stats = rRes.statsJson();
        stats.insert(QStringLiteral("dxf_created"), true);
        stats.insert(QStringLiteral("raster_vectorized"), true);
        stats.insert(QStringLiteral("dxf_path"), QDir::toNativeSeparators(dxfPath));
        return makeOk(QJsonObject{
            {QStringLiteral("title"), docTitle.isEmpty() ? QFileInfo(filePath).fileName() : docTitle},
            {QStringLiteral("total_pages"), 1},
            {QStringLiteral("scanned_pages_count"), 1},
            {QStringLiteral("vector_export"), stats}
        });
    }

    QString runtimeErr;
    if (!AiPdfDocumentReader::ensurePdfRuntime(&runtimeErr)) {
        cleanup();
        return makeError(runtimeErr);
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

    QJsonObject extras;
    const QString comparePath = args.value(QStringLiteral("compare_with_path")).toString().trimmed();
    if (!comparePath.isEmpty()) {
        AiPdfDiffRequest dreq;
        dreq.oldPdfPath = comparePath;
        dreq.newPdfPath = filePath;
        dreq.outputDiffPdf = resolveOutputArg(args, "output_diff_pdf", defaultTempDir());
        dreq.includeImages = args.value(QStringLiteral("include_diff_images")).toBool(true);
        dreq.maxImages = args.value(QStringLiteral("max_diff_images")).toInt(4);
        dreq.overwriteOutput = overwriteAllowed(args);
        QString err;
        if (!boundaryAllows(args, "compare_with_path", comparePath, false, &err) ||
            (!dreq.outputDiffPdf.isEmpty() && !boundaryAllows(args, "output_diff_pdf", dreq.outputDiffPdf, true, &err))) {
            cleanup();
            return makeError(err);
        }
        AiPdfDiffResult diff;
        if (!AiPdfVisualDiffEngine::comparePdf(dreq, diff)) {
            cleanup();
            return makeError(diff.error);
        }
        extras.insert(QStringLiteral("diff_summary"), diff.summaryJson());
        extras.insert(QStringLiteral("changed_pages"), diff.changedPagesJson());
        extras.insert(QStringLiteral("changed_regions"), diff.changedRegionsJson());
        if (!diff.visionImages.isEmpty()) extras.insert(QStringLiteral("_vision_images"), diff.visionImages);
    }
    const QString dxfPath = resolveOutputArg(args, "export_dxf_path", defaultTempDir());
    if (!dxfPath.isEmpty()) {
        QString err;
        AiPdfVectorRequest vreq;
        vreq.pdfPath = filePath;
        vreq.pageNumber = args.value(QStringLiteral("export_page")).toInt(1);
        vreq.layerMode = args.value(QStringLiteral("dxf_layer_mode")).toString(QStringLiteral("kind"));
        vreq.vectorizeRasterScans = args.value(QStringLiteral("vectorize_raster_scan")).toBool(false);
        if (args.contains(QStringLiteral("raster_dpi"))) {
            vreq.rasterVectorizeDpi = qBound(150, args.value(QStringLiteral("raster_dpi")).toInt(300), 600);
        }
        const QJsonValue scale = args.value(QStringLiteral("drawing_scale"));
        const QString scaleText = scale.isDouble() ? QString::number(scale.toDouble()) : scale.toString();
        if (!scaleText.trimmed().isEmpty() && !AiPdfVectorExtractor::parseDrawingScale(scaleText, vreq.drawingScale)) {
            err = QStringLiteral("Некорректный drawing_scale «%1»: ожидается, например, 1:100.").arg(scaleText);
        } else if (QFileInfo(dxfPath).suffix().compare(QLatin1String("dxf"), Qt::CaseInsensitive) != 0) {
            err = QStringLiteral("export_dxf_path должен указывать на файл .dxf: %1").arg(dxfPath);
        } else {
            boundaryAllows(args, "export_dxf_path", dxfPath, true, &err);
        }
        AiPdfVectorPage vec;
        if (err.isEmpty() && !AiPdfVectorExtractor::extractPage(vreq, vec)) err = vec.error;
        bool written = false;
        if (err.isEmpty() && (!vec.entities.isEmpty() || vec.rasterVectorized)) {
            written = AiPdfVectorExtractor::writeDxf(vec, dxfPath, overwriteAllowed(args), &err);
        }
        if (!err.isEmpty()) {
            cleanup();
            return makeError(err);
        }
        QJsonObject stats = vec.statsJson();
        stats.insert(QStringLiteral("dxf_created"), written);
        if (written) stats.insert(QStringLiteral("dxf_path"), QDir::toNativeSeparators(dxfPath));
        extras.insert(QStringLiteral("vector_export"), stats);
        if (!written) {
            warnings.append(vec.isRasterOnlyScan
                                ? QStringLiteral("DXF не создан: страница %1 — растровый скан без векторной геометрии.").arg(vreq.pageNumber)
                                : QStringLiteral("DXF не создан: на странице %1 нет векторной геометрии.").arg(vreq.pageNumber));
        }
    }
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

    QJsonObject res{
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
    };
    for (auto it = extras.constBegin(); it != extras.constEnd(); ++it) res.insert(it.key(), it.value());
    return makeOk(res);
}

QJsonObject AiCadOfficeEngine::mergePdfFiles(const QJsonObject &args)
{
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Сшивка PDF-тома остановлена пользователем."));
    }

    const QJsonArray sources = args.value("sources").toArray();
    if (sources.isEmpty()) {
        return makeError(QStringLiteral("Укажите непустой массив sources ([{file_path или plot_id, page_range?}])."));
    }

    // Pre-validate source entries before calling any writer or external process (never touch output_path on failure)
    for (int i = 0; i < sources.size(); ++i) {
        QString srcPath;
        if (sources.at(i).isString()) {
            srcPath = sources.at(i).toString().trimmed();
        } else if (sources.at(i).isObject()) {
            srcPath = sources.at(i).toObject().value("file_path").toString().trimmed();
        } else {
            return makeError(QStringLiteral("Источник #%1: ожидалась строка пути или объект с file_path.").arg(i + 1));
        }
        if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) {
            return makeError(QStringLiteral("Источник #%1 не найден: %2").arg(i + 1).arg(srcPath));
        }
    }

    const int dpi = qBound(96, args.value("dpi").toInt(180), 300);
    const QString title = args.value("title").toString(QStringLiteral("Сшитый PDF-том")).trimmed();

    QString outPath = args.value("output_path").toString().trimmed();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
    if (outPath.isEmpty()) {
        outPath = defaultTempDir() + QStringLiteral("merged_booklet_%1.pdf").arg(uid);
    }
    const QString outDir = QFileInfo(outPath).absolutePath();
    QDir().mkpath(outDir);

    // Primary path: lossless vector & text-layer-preserving merge via AiDwgCore (PdfPig PdfDocumentBuilder)
    // Required by Russian Order 783/pr so Word/Excel/DWG PDFs keep vectors & selectable Cyrillic text!
    // Never silently fall back to raster QPdfWriter when AiDwgCore returned an error (prevents clobbering output_path).
    if (!args.value(QStringLiteral("force_raster_merge")).toBool(false) && !AiDwgEngine::findDwgCoreExe().isEmpty()) {
        QJsonObject losslessReq{
            {"sources", sources},
            {"title", title},
            {"dpi", dpi},
            {"add_bookmarks", args.value(QStringLiteral("add_bookmarks")).toBool(true)},
            {"output_path", QDir::toNativeSeparators(outPath)}
        };
        if (AiToolCancellation::isCancelled()) {
            return makeError(QStringLiteral("Сшивка PDF-тома остановлена пользователем."));
        }
        const QJsonObject losslessRes = AiDwgEngine::mergePdfLossless(losslessReq);
        if (losslessRes.value("ok").toBool() && QFileInfo::exists(outPath)) {
            return losslessRes;
        }
        const QString errMsg = losslessRes.value("error").toString().trimmed();
        return makeError(errMsg.isEmpty()
                             ? QStringLiteral("Сшивка PDF завершилась с ошибкой без формирования выходного файла.")
                             : errMsg);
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

    QString runtimeErr;
    if (hasPdfSource && !AiPdfDocumentReader::ensurePdfRuntime(&runtimeErr)) {
        return makeError(runtimeErr);
    }

    // Pre-validate every source & strict page_range BEFORE opening any output writer
    struct PlannedSource {
        QString srcPath;
        QString label;
        bool isPdf = false;
        QList<int> pageIndices; // 0-based for PDF
    };
    QList<PlannedSource> plan;
    plan.reserve(sources.size());
    for (int sIdx = 0; sIdx < sources.size(); ++sIdx) {
        if (AiToolCancellation::isCancelled()) {
            return makeError(QStringLiteral("Сшивка PDF-тома остановлена пользователем."));
        }
        PlannedSource ps;
        QString pageRange;
        if (sources.at(sIdx).isString()) {
            ps.srcPath = sources.at(sIdx).toString().trimmed();
            ps.label = QFileInfo(ps.srcPath).fileName();
        } else {
            const QJsonObject so = sources.at(sIdx).toObject();
            ps.srcPath = so.value("file_path").toString().trimmed();
            pageRange = so.value("page_range").toString().trimmed();
            ps.label = so.value("label").toString(QFileInfo(ps.srcPath).fileName());
        }
        const QString ext = QFileInfo(ps.srcPath).suffix().toLower();
        if (ext == QStringLiteral("pdf")) {
            ps.isPdf = true;
            QPdfDocument pdf;
            if (pdf.load(ps.srcPath) != QPdfDocument::Error::None) {
                return makeError(QStringLiteral("Источник #%1 (%2): не удалось открыть исходный PDF.").arg(sIdx + 1).arg(ps.label));
            }
            QString rangeErr;
            if (!parsePageRangeListStrict(pageRange, pdf.pageCount(), sIdx + 1, ps.pageIndices, &rangeErr)) {
                pdf.close();
                return makeError(rangeErr);
            }
            pdf.close();
        } else {
            ps.isPdf = false;
            QList<int> dummy;
            QString rangeErr;
            if (!parsePageRangeListStrict(pageRange, 1, sIdx + 1, dummy, &rangeErr)) {
                return makeError(rangeErr);
            }
        }
        plan.append(ps);
    }

    // Write to an isolated temp sibling file (never open/truncate outPath directly!)
    const QString tmpOutPath = outDir + QStringLiteral("/.aipdf_tmp_%1.pdf").arg(uid);
    auto removeTmpOut = [&]() {
        if (QFileInfo::exists(tmpOutPath)) QFile::remove(tmpOutPath);
    };

    QPdfWriter writer(tmpOutPath);
    writer.setResolution(dpi);
    writer.setCreator(AiHostRegistry::identity().httpTitle);
    writer.setTitle(title);

    QPainter painter;
    bool painterStarted = false;
    int totalPagesWritten = 0;
    QJsonArray mergedSourcesInfo;
    QList<QSizeF> expectedPtSizes;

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

    for (int sIdx = 0; sIdx < plan.size(); ++sIdx) {
        if (AiToolCancellation::isCancelled()) {
            if (painterStarted) painter.end();
            removeTmpOut();
            return makeError(QStringLiteral("Сшивка PDF-тома остановлена пользователем."));
        }
        const PlannedSource &ps = plan.at(sIdx);
        if (ps.isPdf) {
            QPdfDocument pdf;
            if (pdf.load(ps.srcPath) != QPdfDocument::Error::None) {
                if (painterStarted) painter.end();
                removeTmpOut();
                return makeError(QStringLiteral("Источник #%1 (%2): не удалось открыть исходный PDF.").arg(sIdx + 1).arg(ps.label));
            }
            int pagesFromSource = 0;
            for (int pgIdx : ps.pageIndices) {
                if (AiToolCancellation::isCancelled()) {
                    pdf.close();
                    if (painterStarted) painter.end();
                    removeTmpOut();
                    return makeError(QStringLiteral("Сшивка PDF-тома остановлена пользователем."));
                }
                const QSizeF ptSize = pdf.pagePointSize(pgIdx);
                if (!startOrNextPage(ptSize)) {
                    pdf.close();
                    if (painterStarted) painter.end();
                    removeTmpOut();
                    return makeError(QStringLiteral("Источник #%1 (%2): ошибка записи страницы %3 в выходной PDF.")
                                         .arg(sIdx + 1).arg(ps.label).arg(pgIdx + 1));
                }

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
                expectedPtSizes.append(ptSize);
                ++totalPagesWritten;
                ++pagesFromSource;
            }
            pdf.close();
            mergedSourcesInfo.append(QJsonObject{
                {"source", ps.label},
                {"type", QStringLiteral("pdf")},
                {"pages_added", pagesFromSource}
            });
        } else {
            QImageReader reader(ps.srcPath);
            reader.setAutoTransform(true);
            QString readerErr;
            if (!AiRasterToCadVectorizer::prepareSheetReader(reader, &readerErr)) {
                if (painterStarted) painter.end();
                removeTmpOut();
                return makeError(QStringLiteral("Источник #%1 (%2): %3").arg(sIdx + 1).arg(ps.label, readerErr));
            }
            const QImage img = reader.read();
            if (img.isNull()) {
                if (painterStarted) painter.end();
                removeTmpOut();
                return makeError(QStringLiteral("Источник #%1 (%2): не удалось прочитать изображение/документ (поддерживаются PDF и растровые сканы PNG/JPG/TIF/BMP).")
                                     .arg(sIdx + 1).arg(ps.label));
            }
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
                ptSize = (img.width() > img.height())
                    ? QSizeF(841.89, 595.28)
                    : QSizeF(595.28, 841.89);
            }

            if (!startOrNextPage(ptSize)) {
                if (painterStarted) painter.end();
                removeTmpOut();
                return makeError(QStringLiteral("Источник #%1 (%2): ошибка записи изображения в выходной PDF.")
                                     .arg(sIdx + 1).arg(ps.label));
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
            expectedPtSizes.append(ptSize);
            ++totalPagesWritten;
            mergedSourcesInfo.append(QJsonObject{
                {"source", ps.label},
                {"type", QStringLiteral("image")},
                {"pages_added", 1}
            });
        }
    }

    if (painterStarted) {
        painter.end();
    }
    if (totalPagesWritten == 0) {
        removeTmpOut();
        return makeError(QStringLiteral("Ни одной страницы не было добавлено в выходной PDF."));
    }

    // Post-write readback verification before publishing
    if (hasPdfSource) {
        QPdfDocument verifyDoc;
        if (verifyDoc.load(tmpOutPath) != QPdfDocument::Error::None ||
            verifyDoc.pageCount() != totalPagesWritten) {
            const int gotPages = verifyDoc.pageCount();
            verifyDoc.close();
            removeTmpOut();
            return makeError(QStringLiteral("Проверка собранного PDF не пройдена: ожидалось %1 стр., фактически %2.")
                                 .arg(totalPagesWritten).arg(gotPages));
        }
        for (int pi = 0; pi < totalPagesWritten; ++pi) {
            const QSizeF got = verifyDoc.pagePointSize(pi);
            const QSizeF exp = expectedPtSizes.at(pi);
            if (qAbs(got.width() - exp.width()) > 4.0 || qAbs(got.height() - exp.height()) > 4.0) {
                verifyDoc.close();
                removeTmpOut();
                return makeError(QStringLiteral("Проверка собранного PDF не пройдена на стр. %1.").arg(pi + 1));
            }
        }
        verifyDoc.close();
    }

    if (AiToolCancellation::isCancelled()) {
        removeTmpOut();
        return makeError(QStringLiteral("Сшивка PDF-тома остановлена пользователем перед публикацией."));
    }

    // Atomic-style replace with backup rollback (preserves pre-existing target on error)
    if (QFileInfo::exists(outPath)) {
        const QString backupPath = outDir + QStringLiteral("/.aipdf_bak_%1.pdf").arg(uid);
        if (!QFile::rename(outPath, backupPath)) {
            removeTmpOut();
            return makeError(QStringLiteral("Не удалось безопасно заменить существующий PDF: %1").arg(outPath));
        }
        if (!QFile::rename(tmpOutPath, outPath)) {
            QFile::rename(backupPath, outPath);
            removeTmpOut();
            return makeError(QStringLiteral("Не удалось опубликовать собранный PDF: %1").arg(outPath));
        }
        QFile::remove(backupPath);
    } else if (!QFile::rename(tmpOutPath, outPath)) {
        removeTmpOut();
        return makeError(QStringLiteral("Не удалось опубликовать собранный PDF: %1").arg(outPath));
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
