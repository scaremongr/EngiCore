#include "AiWordVisualPreviewEngine.h"

#include "AiNativeOfficeRenderer.h"
#include "AiOfficeConversionAdapter.h"
#include "AiPdfDocumentReader.h"
#include "AiToolCancellation.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QLibrary>
#include <QPainter>
#include <QPdfDocument>
#include <QTemporaryDir>
#include <QtMath>

namespace {

QImage compositeWhiteRgb(const QImage &src)
{
    if (src.isNull()) return {};
    QImage out(src.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(0, 0, src);
    p.end();
    return out;
}

bool ensurePdfForPath(const QString &srcPath,
                      const QString &stagedPdfPath,
                      const AiWordVisualPreviewRequest &req,
                      QString &pdfPathOut,
                      QString &rendererOut,
                      QString &fontOut,
                      QString &errOut)
{
    const QString ext = QFileInfo(srcPath).suffix().trimmed().toLower();
    if (ext == QLatin1String("pdf")) {
        pdfPathOut = srcPath;
        if (rendererOut.isEmpty()) rendererOut = QStringLiteral("Qt6Pdf");
        if (fontOut.isEmpty()) fontOut = QStringLiteral("embedded_pdf_fonts");
        return true;
    }

    if (req.customToPdfConverter) {
        if (!req.customToPdfConverter(srcPath, stagedPdfPath, rendererOut, fontOut, errOut)) {
            if (errOut.isEmpty()) errOut = QStringLiteral("Ошибка конвертации документа в PDF для визуального просмотра.");
            return false;
        }
        pdfPathOut = stagedPdfPath;
        return QFileInfo::exists(pdfPathOut);
    }

    AiOfficeConversionRequest creq;
    creq.sourcePath = srcPath;
    creq.outputPath = stagedPdfPath;
    creq.targetFormat = QStringLiteral("pdf");
    creq.overwriteDest = true;
    creq.allowNativeFallback = true;
    creq.simulateEditorsUnavailable = req.simulateEditorsUnavailable;
    if (req.forceNativeRenderer) {
        creq.preferredBackend = QStringLiteral("native_qt");
    }
    AiOfficeConversionResult cres;
    if (!AiOfficeConversionAdapter::convertDocument(creq, cres)) {
        errOut = cres.error;
        return false;
    }
    rendererOut = cres.backendUsed;
    fontOut = (cres.backendUsed == QLatin1String("native_qt"))
        ? QStringLiteral("native_qt_fonts")
        : QStringLiteral("host_system_fonts");
    pdfPathOut = stagedPdfPath;
    return true;
}

QImage computeOverlayDiffImage(const QImage &beforeImg,
                               const QImage &afterImg,
                               double &diffRatioOut)
{
    const int w = qMax(beforeImg.isNull() ? 0 : beforeImg.width(),
                     afterImg.isNull() ? 0 : afterImg.width());
    const int h = qMax(beforeImg.isNull() ? 0 : beforeImg.height(),
                     afterImg.isNull() ? 0 : afterImg.height());
    if (w <= 0 || h <= 0) {
        diffRatioOut = 0.0;
        return {};
    }

    QImage bNorm(w, h, QImage::Format_RGB32);
    bNorm.fill(Qt::white);
    if (!beforeImg.isNull()) {
        QPainter p(&bNorm);
        p.drawImage(0, 0, beforeImg);
        p.end();
    }

    QImage aNorm(w, h, QImage::Format_RGB32);
    aNorm.fill(Qt::white);
    if (!afterImg.isNull()) {
        QPainter p(&aNorm);
        p.drawImage(0, 0, afterImg);
        p.end();
    }

    QImage overlay(w, h, QImage::Format_RGB32);
    overlay.fill(Qt::white);

    qint64 changedPixels = 0;
    const qint64 totalPixels = static_cast<qint64>(w) * static_cast<qint64>(h);

    for (int y = 0; y < h; ++y) {
        const QRgb *bLine = reinterpret_cast<const QRgb *>(bNorm.constScanLine(y));
        const QRgb *aLine = reinterpret_cast<const QRgb *>(aNorm.constScanLine(y));
        QRgb *oLine = reinterpret_cast<QRgb *>(overlay.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb bp = bLine[x];
            const QRgb ap = aLine[x];
            const int bLum = (qRed(bp) + qGreen(bp) + qBlue(bp)) / 3;
            const int aLum = (qRed(ap) + qGreen(ap) + qBlue(ap)) / 3;
            const int delta = qAbs(bLum - aLum);
            if (delta > 28) {
                ++changedPixels;
                if (bLum < aLum) {
                    // Ink was in Before only -> highlight red
                    oLine[x] = qRgb(220, 48, 48);
                } else {
                    // Ink added in After -> highlight green
                    oLine[x] = qRgb(22, 163, 74);
                }
            } else {
                // Faded grayscale context
                const int muted = qMin(255, 195 + (aLum / 5));
                oLine[x] = qRgb(muted, muted, muted);
            }
        }
    }

    diffRatioOut = static_cast<double>(changedPixels) / static_cast<double>(qMax<qint64>(1, totalPixels));
    return overlay;
}

QImage cropImageByNormRect(const QImage &fullImg, const QRectF &normRect)
{
    if (fullImg.isNull() || !normRect.isValid() || normRect.width() <= 0.0 || normRect.height() <= 0.0) {
        return fullImg;
    }
    const QRectF clamped = QRectF(
        qBound(0.0, normRect.x(), 1.0),
        qBound(0.0, normRect.y(), 1.0),
        qBound(0.0, normRect.width(), 1.0 - qBound(0.0, normRect.x(), 1.0)),
        qBound(0.0, normRect.height(), 1.0 - qBound(0.0, normRect.y(), 1.0)));
    if (clamped.width() <= 0.0 || clamped.height() <= 0.0) return fullImg;
    const QRect pxRect = QRect(
        qRound(clamped.x() * fullImg.width()),
        qRound(clamped.y() * fullImg.height()),
        qMax(1, qRound(clamped.width() * fullImg.width())),
        qMax(1, qRound(clamped.height() * fullImg.height())))
        .intersected(QRect(0, 0, fullImg.width(), fullImg.height()));
    return pxRect.isEmpty() ? fullImg : fullImg.copy(pxRect);
}

} // namespace

QJsonObject AiWordVisualRemarkAnchor::toJson() const
{
    return QJsonObject{
        {QStringLiteral("remark_id"), remarkId},
        {QStringLiteral("title"), title},
        {QStringLiteral("page"), pageNumber},
        {QStringLiteral("normalized_rect"), QJsonObject{
            {QStringLiteral("x"), normalizedRect.x()},
            {QStringLiteral("y"), normalizedRect.y()},
            {QStringLiteral("width"), normalizedRect.width()},
            {QStringLiteral("height"), normalizedRect.height()}
        }}
    };
}

QJsonObject AiWordVisualPageDiff::toJson() const
{
    return QJsonObject{
        {QStringLiteral("page"), pageNumber},
        {QStringLiteral("pixel_diff_ratio"), pixelDiffRatio},
        {QStringLiteral("pagination_shifted"), paginationShifted},
        {QStringLiteral("before_width_pt"), beforePageSizePt.width()},
        {QStringLiteral("before_height_pt"), beforePageSizePt.height()},
        {QStringLiteral("after_width_pt"), afterPageSizePt.width()},
        {QStringLiteral("after_height_pt"), afterPageSizePt.height()}
    };
}

QJsonObject AiWordVisualPreviewResult::toJson() const
{
    QJsonArray pArr;
    for (const AiWordVisualPageDiff &p : pages) pArr.append(p.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("renderer_used"), rendererUsed},
        {QStringLiteral("font_profile_observed"), fontProfileObserved},
        {QStringLiteral("environment_diagnostics"), QJsonArray::fromStringList(environmentDiagnostics)},
        {QStringLiteral("before_total_pages"), beforeTotalPages},
        {QStringLiteral("after_total_pages"), afterTotalPages},
        {QStringLiteral("pagination_shift_detected"), paginationShiftDetected},
        {QStringLiteral("pages"), pArr},
        {QStringLiteral("cancelled"), cancelled},
        {QStringLiteral("error"), error}
    };
}

bool AiWordVisualPreviewEngine::renderCompare(const AiWordVisualPreviewRequest &req,
                                              AiWordVisualPreviewResult &resOut)
{
    resOut = AiWordVisualPreviewResult{};

    if (AiToolCancellation::isCancelled()) {
        resOut.cancelled = true;
        resOut.error = QStringLiteral("Визуальное сравнение остановлено пользователем.");
        return false;
    }

    if (req.afterPath.trimmed().isEmpty() || !QFileInfo::exists(req.afterPath)) {
        resOut.error = QStringLiteral("Целевой файл для визуального просмотра не найден: %1").arg(req.afterPath);
        return false;
    }
    const bool hasBefore = !req.beforePath.trimmed().isEmpty() && QFileInfo::exists(req.beforePath);

    QTemporaryDir stageDir;
    if (!stageDir.isValid()) {
        resOut.error = QStringLiteral("Не удалось создать временный каталог визуального просмотра.");
        return false;
    }

    QString rendererAfter, fontAfter, pdfAfter, err;
    if (!ensurePdfForPath(req.afterPath, stageDir.filePath(QStringLiteral("after.pdf")),
                          req, pdfAfter, rendererAfter, fontAfter, err)) {
        resOut.error = err;
        return false;
    }

    QString rendererBefore, fontBefore, pdfBefore;
    if (hasBefore) {
        if (!ensurePdfForPath(req.beforePath, stageDir.filePath(QStringLiteral("before.pdf")),
                              req, pdfBefore, rendererBefore, fontBefore, err)) {
            resOut.error = err;
            return false;
        }
    }

    resOut.rendererUsed = !rendererAfter.isEmpty() ? rendererAfter : rendererBefore;
    resOut.fontProfileObserved = !fontAfter.isEmpty() ? fontAfter : fontBefore;

    if (!req.expectedRenderer.trimmed().isEmpty() &&
        resOut.rendererUsed.compare(req.expectedRenderer.trimmed(), Qt::CaseInsensitive) != 0) {
        resOut.environmentDiagnostics.append(
            QStringLiteral("Смена рендерера: ожидался '%1', использован '%2'.")
                .arg(req.expectedRenderer.trimmed(), resOut.rendererUsed));
    }
    if (!req.expectedFontProfile.trimmed().isEmpty() &&
        resOut.fontProfileObserved.compare(req.expectedFontProfile.trimmed(), Qt::CaseInsensitive) != 0) {
        resOut.environmentDiagnostics.append(
            QStringLiteral("Смена набора шрифтов: ожидался '%1', обнаружен '%2'.")
                .arg(req.expectedFontProfile.trimmed(), resOut.fontProfileObserved));
    }
    if (hasBefore && !fontBefore.isEmpty() && !fontAfter.isEmpty() &&
        fontBefore.compare(fontAfter, Qt::CaseInsensitive) != 0) {
        resOut.environmentDiagnostics.append(
            QStringLiteral("Различие шрифтов между исходным и новым листом: '%1' vs '%2'.")
                .arg(fontBefore, fontAfter));
    }

    bool hasQtPdf = true;
#ifdef Q_OS_WIN
#ifdef _DEBUG
    const QString pdfDllName = QStringLiteral("Qt6Pdfd");
#else
    const QString pdfDllName = QStringLiteral("Qt6Pdf");
#endif
    QLibrary pdfLib(pdfDllName);
    hasQtPdf = pdfLib.load();
#endif

    if (!hasQtPdf) {
        if (AiNativeOfficeRenderer::supportsExtension(req.afterPath) &&
            (!hasBefore || AiNativeOfficeRenderer::supportsExtension(req.beforePath))) {
            AiNativeOfficeRenderOptions nOpts;
            nOpts.dpi = qBound(72, qRound(96.0 * qBound(0.5, req.zoomScale, 3.0)), 300);
            nOpts.maxPages = qBound(1, req.startPage + req.maxPages, 60);
            QList<QImage> afterPages, beforePages;
            AiNativeOfficeRenderResult afterRes, beforeRes;
            if (!AiNativeOfficeRenderer::renderToImages(req.afterPath, afterPages, afterRes, nOpts)) {
                resOut.error = afterRes.error;
                return false;
            }
            if (hasBefore && !AiNativeOfficeRenderer::renderToImages(req.beforePath, beforePages, beforeRes, nOpts)) {
                resOut.error = beforeRes.error;
                return false;
            }
            resOut.rendererUsed = QStringLiteral("native_qt");
            resOut.fontProfileObserved = QStringLiteral("native_qt_fonts");
            resOut.afterTotalPages = afterPages.size();
            resOut.beforeTotalPages = beforePages.size();
            if (hasBefore && resOut.beforeTotalPages != resOut.afterTotalPages) {
                resOut.paginationShiftDetected = true;
            }
            const int maxTotal = qMax(resOut.afterTotalPages, resOut.beforeTotalPages);
            const int start1 = qBound(1, req.startPage, qMax(1, maxTotal));
            const int end1 = qMin(maxTotal, start1 + qBound(1, req.maxPages, 50) - 1);
            for (int page1 = start1; page1 <= end1; ++page1) {
                const int idx0 = page1 - 1;
                AiWordVisualPageDiff pd;
                pd.pageNumber = page1;
                if (idx0 < afterPages.size()) {
                    pd.afterImage = cropImageByNormRect(afterPages.at(idx0), req.cropNormalizedRect);
                    pd.afterPageSizePt = QSizeF(afterPages.at(idx0).width() * 72.0 / nOpts.dpi,
                                                afterPages.at(idx0).height() * 72.0 / nOpts.dpi);
                }
                if (idx0 < beforePages.size()) {
                    pd.beforeImage = cropImageByNormRect(beforePages.at(idx0), req.cropNormalizedRect);
                    pd.beforePageSizePt = QSizeF(beforePages.at(idx0).width() * 72.0 / nOpts.dpi,
                                                 beforePages.at(idx0).height() * 72.0 / nOpts.dpi);
                }
                pd.overlayImage = computeOverlayDiffImage(pd.beforeImage, pd.afterImage, pd.pixelDiffRatio);
                resOut.pages.append(pd);
            }
            resOut.ok = true;
            return true;
        }
        resOut.error = QStringLiteral("Для визуального сравнения требуется Qt6Pdf.");
        return false;
    }

    QPdfDocument docAfter;
    if (docAfter.load(pdfAfter) != QPdfDocument::Error::None) {
        resOut.error = QStringLiteral("Не удалось открыть PDF результата: %1").arg(pdfAfter);
        return false;
    }
    resOut.afterTotalPages = docAfter.pageCount();

    QPdfDocument docBefore;
    if (hasBefore) {
        if (docBefore.load(pdfBefore) != QPdfDocument::Error::None) {
            resOut.error = QStringLiteral("Не удалось открыть исходный PDF: %1").arg(pdfBefore);
            return false;
        }
        resOut.beforeTotalPages = docBefore.pageCount();
    }

    if (hasBefore && resOut.beforeTotalPages != resOut.afterTotalPages) {
        resOut.paginationShiftDetected = true;
        resOut.environmentDiagnostics.append(
            QStringLiteral("Обнаружен сдвиг пагинации: %1 -> %2 стр.")
                .arg(resOut.beforeTotalPages).arg(resOut.afterTotalPages));
    }

    const int maxTotal = qMax(resOut.afterTotalPages, resOut.beforeTotalPages);
    const int start1 = qBound(1, req.startPage, qMax(1, maxTotal));
    const int limit = qBound(1, req.maxPages, 50);
    const int end1 = qMin(maxTotal, start1 + limit - 1);
    const int dpi = qBound(72, qRound(96.0 * qBound(0.5, req.zoomScale, 3.0)), 300);

    for (int page1 = start1; page1 <= end1; ++page1) {
        if (AiToolCancellation::isCancelled()) {
            resOut.cancelled = true;
            resOut.error = QStringLiteral("Визуальное сравнение остановлено пользователем.");
            return false;
        }

        const int idx0 = page1 - 1;
        AiWordVisualPageDiff pd;
        pd.pageNumber = page1;

        if (idx0 < resOut.afterTotalPages) {
            pd.afterPageSizePt = docAfter.pagePointSize(idx0);
            const QSize pxSz(qMax(16, qRound(pd.afterPageSizePt.width() * dpi / 72.0)),
                             qMax(16, qRound(pd.afterPageSizePt.height() * dpi / 72.0)));
            pd.afterImage = cropImageByNormRect(compositeWhiteRgb(docAfter.render(idx0, pxSz)), req.cropNormalizedRect);
        }

        if (hasBefore && idx0 < resOut.beforeTotalPages) {
            pd.beforePageSizePt = docBefore.pagePointSize(idx0);
            const QSize pxSz(qMax(16, qRound(pd.beforePageSizePt.width() * dpi / 72.0)),
                             qMax(16, qRound(pd.beforePageSizePt.height() * dpi / 72.0)));
            pd.beforeImage = cropImageByNormRect(compositeWhiteRgb(docBefore.render(idx0, pxSz)), req.cropNormalizedRect);
        }

        if (hasBefore && (resOut.paginationShiftDetected ||
                          (idx0 < resOut.beforeTotalPages && idx0 < resOut.afterTotalPages &&
                           (qAbs(pd.beforePageSizePt.width() - pd.afterPageSizePt.width()) > 1.0 ||
                            qAbs(pd.beforePageSizePt.height() - pd.afterPageSizePt.height()) > 1.0)))) {
            pd.paginationShifted = true;
            resOut.paginationShiftDetected = true;
        }

        pd.overlayImage = computeOverlayDiffImage(pd.beforeImage, pd.afterImage, pd.pixelDiffRatio);
        resOut.pages.append(pd);
    }

    resOut.ok = true;
    return true;
}
