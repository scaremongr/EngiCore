#include "AiPdfDocumentReader.h"

#include "AiToolCancellation.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QLibrary>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfSelection>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QtMath>
#include <algorithm>

namespace {

QString findTesseractExecutable()
{
    return QStandardPaths::findExecutable(QStringLiteral("tesseract"));
}

QString resolveTesseractLanguages(const QString &tesseractExe, const QString &requestedLangs)
{
    const QString req = requestedLangs.trimmed();
    if (!req.isEmpty()) return req;
    if (tesseractExe.isEmpty()) return QStringLiteral("eng");
    QProcess proc;
    proc.start(tesseractExe, {QStringLiteral("--list-langs")});
    if (!proc.waitForFinished(4000)) return QStringLiteral("eng");
    const QString out = QString::fromUtf8(proc.readAllStandardOutput() + "\n" + proc.readAllStandardError());
    const QStringList lines = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    bool hasEng = false, hasRus = false;
    for (const QString &ln : lines) {
        const QString t = ln.trimmed().toLower();
        if (t == QLatin1String("eng")) hasEng = true;
        else if (t == QLatin1String("rus")) hasRus = true;
    }
    if (hasRus && hasEng) return QStringLiteral("rus+eng");
    if (hasRus) return QStringLiteral("rus");
    return QStringLiteral("eng");
}

bool runTesseractCliOcr(const QString &tesseractExe,
                        const QImage &image,
                        const QString &requestedLangs,
                        QList<AiOcrTextBox> &boxesOut,
                        QString &langOut,
                        QString &errOut)
{
    boxesOut.clear();
    if (tesseractExe.isEmpty() || image.isNull()) {
        errOut = QStringLiteral("Tesseract CLI недоступен.");
        return false;
    }
    QTemporaryFile tmpPng;
    tmpPng.setFileTemplate(QStringLiteral("aicore_ocr_XXXXXX.png"));
    if (!tmpPng.open()) {
        errOut = QStringLiteral("Не удалось создать временный PNG для Tesseract.");
        return false;
    }
    const QString tmpPath = tmpPng.fileName();
    tmpPng.close();
    if (!image.save(tmpPath, "PNG")) {
        errOut = QStringLiteral("Не удалось сохранить временный PNG для Tesseract.");
        return false;
    }

    langOut = resolveTesseractLanguages(tesseractExe, requestedLangs);
    QProcess proc;
    proc.start(tesseractExe, {tmpPath, QStringLiteral("stdout"), QStringLiteral("-l"), langOut, QStringLiteral("--psm"), QStringLiteral("6"), QStringLiteral("tsv")});
    if (!proc.waitForFinished(25000)) {
        proc.kill();
        errOut = QStringLiteral("Таймаут вызова Tesseract CLI.");
        return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        errOut = QString::fromUtf8(proc.readAllStandardError()).trimmed();
        if (errOut.isEmpty()) errOut = QStringLiteral("Tesseract завершился с кодом %1.").arg(proc.exitCode());
        return false;
    }
    const QString tsv = QString::fromUtf8(proc.readAllStandardOutput());
    const QStringList lines = tsv.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (int i = 1; i < lines.size(); ++i) {
        const QStringList cols = lines.at(i).split(QLatin1Char('\t'));
        if (cols.size() < 12) continue;
        if (cols.at(0).trimmed() != QLatin1String("5")) continue; // word level
        const QString word = cols.at(11).trimmed();
        if (word.isEmpty()) continue;
        const int x = cols.at(6).toInt();
        const int y = cols.at(7).toInt();
        const int w = cols.at(8).toInt();
        const int h = cols.at(9).toInt();
        AiOcrTextBox b;
        b.text = word;
        b.pixelRect = QRectF(x, y, qMax(1, w), qMax(1, h));
        boxesOut.append(b);
    }
    return true;
}

QJsonArray reconstructTableRows(const QList<AiPdfTextFragment> &sortedFrags)
{
    QJsonArray rows;
    QJsonArray curRow;
    double curBandY = -1.0;
    double prevRightX = -1.0;
    QString curCell;
    auto flushCell = [&]() {
        const QString t = curCell.trimmed();
        if (!t.isEmpty()) curRow.append(t);
        curCell.clear();
    };
    auto flushRow = [&]() {
        flushCell();
        if (!curRow.isEmpty()) rows.append(curRow);
        curRow = QJsonArray{};
        prevRightX = -1.0;
    };
    for (const AiPdfTextFragment &f : sortedFrags) {
        const QString txt = f.text.trimmed();
        if (txt.isEmpty()) continue;
        const QRectF r = f.region.normalizedRect;
        if (curBandY < 0.0) {
            curBandY = r.top();
            curCell = txt;
            prevRightX = r.right();
            continue;
        }
        if (qAbs(r.top() - curBandY) > 0.012) {
            flushRow();
            curBandY = r.top();
            curCell = txt;
            prevRightX = r.right();
            continue;
        }
        const double xGap = r.left() - prevRightX;
        if (xGap > 0.018) {
            flushCell();
            curCell = txt;
        } else {
            curCell += QLatin1Char(' ') + txt;
        }
        prevRightX = qMax(prevRightX, r.right());
    }
    flushRow();
    return rows;
}

QRectF clampNormRect(const QRectF &r)
{
    if (!r.isValid() && (r.width() <= 0.0 || r.height() <= 0.0)) {
        return {};
    }
    const double x1 = qBound(0.0, r.left(), 1.0);
    const double y1 = qBound(0.0, r.top(), 1.0);
    const double x2 = qBound(0.0, r.right(), 1.0);
    const double y2 = qBound(0.0, r.bottom(), 1.0);
    if (x2 <= x1 || y2 <= y1) return {};
    return QRectF(x1, y1, x2 - x1, y2 - y1);
}

QImage compositeOnWhite(const QImage &src)
{
    if (src.isNull()) return src;
    QImage out(src.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(0, 0, src);
    p.end();
    return out;
}

double computeDarkPixelRatio(const QImage &rgbImg, const QList<QRect> &maskedPixelRects = {})
{
    if (rgbImg.isNull() || rgbImg.width() <= 0 || rgbImg.height() <= 0) return 0.0;
    const QImage img = (rgbImg.format() == QImage::Format_RGB32)
                           ? rgbImg
                           : rgbImg.convertToFormat(QImage::Format_RGB32);

    const int w = img.width();
    const int h = img.height();
    QImage maskedImg;
    if (!maskedPixelRects.isEmpty()) {
        maskedImg = img.copy();
        QPainter p(&maskedImg);
        p.setBrush(Qt::white);
        p.setPen(Qt::NoPen);
        for (const QRect &mr : maskedPixelRects) {
            const QRect clipped = mr.intersected(QRect(0, 0, w, h));
            if (!clipped.isEmpty()) {
                p.drawRect(clipped);
            }
        }
        p.end();
    }
    const QImage &target = maskedImg.isNull() ? img : maskedImg;

    qint64 darkPixels = 0;
    const qint64 totalPixels = static_cast<qint64>(w) * static_cast<qint64>(h);
    for (int y = 0; y < h; ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(target.constScanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb px = line[x];
            if (qRed(px) < 240 || qGreen(px) < 240 || qBlue(px) < 240) {
                ++darkPixels;
            }
        }
    }
    return static_cast<double>(darkPixels) / static_cast<double>(qMax<qint64>(1, totalPixels));
}

bool parseStrictPageRange(const QString &rangeStr,
                          int totalPages,
                          QList<int> &zeroBasedPagesOut,
                          QString *errOut)
{
    zeroBasedPagesOut.clear();
    if (totalPages <= 0) {
        if (errOut) *errOut = QStringLiteral("PDF не содержит страниц.");
        return false;
    }

    const QString trimmed = rangeStr.trimmed();
    if (trimmed.isEmpty()) {
        for (int i = 0; i < totalPages; ++i) {
            zeroBasedPagesOut.append(i);
        }
        return true;
    }

    static const QRegularExpression tokenRe(QStringLiteral("^(\\d+)(?:-(\\d+))?$"));
    const QStringList parts = trimmed.split(QRegularExpression(QStringLiteral("[,;\\s]+")),
                                            Qt::SkipEmptyParts);
    if (parts.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Некорректный диапазон страниц: '%1'.").arg(rangeStr);
        return false;
    }

    for (const QString &part : parts) {
        const auto m = tokenRe.match(part);
        if (!m.hasMatch()) {
            if (errOut) *errOut = QStringLiteral("Некорректный элемент диапазона страниц: '%1'.").arg(part);
            return false;
        }
        bool okA = false;
        const int a = m.captured(1).toInt(&okA);
        if (!okA || a < 1 || a > totalPages) {
            if (errOut) {
                *errOut = QStringLiteral("Номер страницы %1 выходит за пределы документа (1..%2).")
                              .arg(a).arg(totalPages);
            }
            return false;
        }
        if (m.captured(2).isEmpty()) {
            if (!zeroBasedPagesOut.contains(a - 1)) {
                zeroBasedPagesOut.append(a - 1);
            }
        } else {
            bool okB = false;
            const int b = m.captured(2).toInt(&okB);
            if (!okB || b < 1 || b > totalPages || b < a) {
                if (errOut) {
                    *errOut = QStringLiteral("Некорректный диапазон страниц '%1' для документа из %2 стр.")
                                  .arg(part).arg(totalPages);
                }
                return false;
            }
            for (int p = a; p <= b; ++p) {
                if (!zeroBasedPagesOut.contains(p - 1)) {
                    zeroBasedPagesOut.append(p - 1);
                }
            }
        }
    }

    if (zeroBasedPagesOut.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не выбрано ни одной страницы.");
        return false;
    }
    return true;
}

QString normalizeTextForDedup(const QString &s)
{
    QString out;
    out.reserve(s.size());
    bool lastSpace = true;
    for (const QChar &ch : s.toLower()) {
        if (ch.isLetterOrNumber()) {
            out.append(ch);
            lastSpace = false;
        } else if (ch.isSpace()) {
            if (!lastSpace) {
                out.append(QLatin1Char(' '));
                lastSpace = true;
            }
        }
    }
    return out.trimmed();
}

double rectIntersectionArea(const QRectF &a, const QRectF &b)
{
    const QRectF inter = a.intersected(b);
    if (inter.isEmpty() || inter.width() <= 0.0 || inter.height() <= 0.0) return 0.0;
    return inter.width() * inter.height();
}

double rectIoU(const QRectF &a, const QRectF &b)
{
    const double interArea = rectIntersectionArea(a, b);
    if (interArea <= 0.0) return 0.0;
    const double unionArea = a.width() * a.height() + b.width() * b.height() - interArea;
    if (unionArea <= 0.0) return 0.0;
    return interArea / unionArea;
}

bool isDuplicateOcrFragment(const QString &ocrText,
                            const QRectF &ocrNormRect,
                            const QList<AiPdfTextFragment> &textLayerFragments)
{
    const QString normOcr = normalizeTextForDedup(ocrText);
    const double ocrArea = ocrNormRect.isValid() ? (ocrNormRect.width() * ocrNormRect.height()) : 0.0;

    for (const AiPdfTextFragment &tl : textLayerFragments) {
        if (ocrArea > 0.0 && tl.region.normalizedRect.isValid()) {
            const double interArea = rectIntersectionArea(ocrNormRect, tl.region.normalizedRect);
            const double iou = rectIoU(ocrNormRect, tl.region.normalizedRect);
            if (iou >= 0.25 || (interArea / ocrArea) >= 0.60) {
                return true;
            }
        }
        const QString normTl = normalizeTextForDedup(tl.text);
        if (normOcr.size() >= 3 && !normTl.isEmpty()) {
            if (normTl == normOcr || normTl.contains(normOcr) || normOcr.contains(normTl)) {
                return true;
            }
        }
    }
    return false;
}

QPdfDocumentRenderOptions::Rotation toQtPdfRotation(int deg)
{
    switch (AiPdfDocumentReader::normalizeRotationDegrees(deg)) {
    case 90:
        return QPdfDocumentRenderOptions::Rotation::Clockwise90;
    case 180:
        return QPdfDocumentRenderOptions::Rotation::Clockwise180;
    case 270:
        return QPdfDocumentRenderOptions::Rotation::Clockwise270;
    default:
        return QPdfDocumentRenderOptions::Rotation::None;
    }
}

QRectF jsonRectObj(const QRectF &r)
{
    return r;
}

} // namespace

QJsonObject AiPdfRegionRef::toJson() const
{
    return QJsonObject{
        {QStringLiteral("document_sha256"), documentSha256},
        {QStringLiteral("page"), pageNumber},
        {QStringLiteral("rotation_degrees"), rotationDegrees},
        {QStringLiteral("page_width_pt"), pageWidthPt},
        {QStringLiteral("page_height_pt"), pageHeightPt},
        {QStringLiteral("normalized_rect"), QJsonObject{
            {QStringLiteral("x"), normalizedRect.x()},
            {QStringLiteral("y"), normalizedRect.y()},
            {QStringLiteral("width"), normalizedRect.width()},
            {QStringLiteral("height"), normalizedRect.height()}
        }}
    };
}

QJsonObject AiPdfTextFragment::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("text"), text},
        {QStringLiteral("source"), source},
        {QStringLiteral("uncertain"), uncertain},
        {QStringLiteral("region"), region.toJson()}
    };
    if (!uncertaintyReason.isEmpty()) {
        obj.insert(QStringLiteral("uncertainty_reason"), uncertaintyReason);
    }
    if (!ocrLanguage.isEmpty()) {
        obj.insert(QStringLiteral("ocr_language"), ocrLanguage);
    }
    return obj;
}

QJsonObject AiPdfPageContent::toJson() const
{
    QJsonArray fragArr;
    for (const AiPdfTextFragment &f : fragments) {
        fragArr.append(f.toJson());
    }
    QJsonObject obj{
        {QStringLiteral("page"), pageNumber},
        {QStringLiteral("page_width_pt"), pageWidthPt},
        {QStringLiteral("page_height_pt"), pageHeightPt},
        {QStringLiteral("rotation_degrees"), rotationDegrees},
        {QStringLiteral("content_kind"), contentKind},
        {QStringLiteral("has_text_layer"), hasTextLayer},
        {QStringLiteral("has_visual_ink"), hasVisualInk},
        {QStringLiteral("ocr_attempted"), ocrAttempted},
        {QStringLiteral("ocr_succeeded"), ocrSucceeded},
        {QStringLiteral("ocr_unavailable"), ocrUnavailable},
        {QStringLiteral("duplicate_ocr_fragments_dropped"), duplicateOcrFragmentsDropped},
        {QStringLiteral("fragments"), fragArr},
        {QStringLiteral("table_rows"), tableRows},
        {QStringLiteral("combined_text"), combinedText},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
    if (!ocrError.isEmpty()) obj.insert(QStringLiteral("ocr_error"), ocrError);
    if (!ocrLanguage.isEmpty()) obj.insert(QStringLiteral("ocr_language"), ocrLanguage);
    return obj;
}

QJsonObject AiPdfReadResult::toJson() const
{
    QJsonArray selArr;
    for (int p : selectedPages) selArr.append(p);
    QJsonArray pagesArr;
    for (const AiPdfPageContent &pc : pages) pagesArr.append(pc.toJson());
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("file_path"), filePath},
        {QStringLiteral("document_sha256"), documentSha256},
        {QStringLiteral("total_pages"), totalPages},
        {QStringLiteral("selected_pages"), selArr},
        {QStringLiteral("pages"), pagesArr},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
    if (!error.isEmpty()) obj.insert(QStringLiteral("error"), error);
    return obj;
}

int AiPdfDocumentReader::normalizeRotationDegrees(int deg)
{
    int m = deg % 360;
    if (m < 0) m += 360;
    if (m >= 45 && m < 135) return 90;
    if (m >= 135 && m < 225) return 180;
    if (m >= 225 && m < 315) return 270;
    return 0;
}

int AiPdfDocumentReader::detectPdfPageRotation(const QByteArray &rawPdfBytes, int pageIndex0)
{
    if (rawPdfBytes.isEmpty() || pageIndex0 < 0) return 0;
    const QString text = QString::fromLatin1(rawPdfBytes);
    static const QRegularExpression pageObjRe(QStringLiteral("/Type\\s*/Page\\b[^<>]*?/Rotate\\s+(-?\\d+)"));
    auto it = pageObjRe.globalMatch(text);
    int idx = 0;
    while (it.hasNext()) {
        const auto m = it.next();
        if (idx == pageIndex0) {
            return normalizeRotationDegrees(m.captured(1).toInt());
        }
        ++idx;
    }
    return 0;
}

QRectF AiPdfDocumentReader::pagePointToNormalized(const QRectF &ptRect, const QSizeF &pagePtSize)
{
    if (pagePtSize.width() <= 0.0 || pagePtSize.height() <= 0.0 || !ptRect.isValid()) {
        return {};
    }
    return clampNormRect(QRectF(
        ptRect.x() / pagePtSize.width(),
        ptRect.y() / pagePtSize.height(),
        ptRect.width() / pagePtSize.width(),
        ptRect.height() / pagePtSize.height()));
}

QRectF AiPdfDocumentReader::normalizedToPagePoint(const QRectF &normRect, const QSizeF &pagePtSize)
{
    const QRectF clamped = clampNormRect(normRect);
    if (clamped.isEmpty() || pagePtSize.width() <= 0.0 || pagePtSize.height() <= 0.0) {
        return {};
    }
    return QRectF(
        clamped.x() * pagePtSize.width(),
        clamped.y() * pagePtSize.height(),
        clamped.width() * pagePtSize.width(),
        clamped.height() * pagePtSize.height());
}

QSize AiPdfDocumentReader::computeRenderPixelSize(const QSizeF &pagePtSize, int dpi, int rotationDegrees)
{
    const int clampedDpi = qBound(72, dpi, 300);
    const int w = qMax(16, qRound(pagePtSize.width() * static_cast<double>(clampedDpi) / 72.0));
    const int h = qMax(16, qRound(pagePtSize.height() * static_cast<double>(clampedDpi) / 72.0));
    const int rot = normalizeRotationDegrees(rotationDegrees);
    if (rot == 90 || rot == 270) {
        return QSize(h, w);
    }
    return QSize(w, h);
}

QRectF AiPdfDocumentReader::normalizedToRenderedPixel(const QRectF &normRect,
                                                      const QSize &renderedSizePx,
                                                      int rotationDegrees)
{
    const QRectF c = clampNormRect(normRect);
    if (c.isEmpty() || renderedSizePx.width() <= 0 || renderedSizePx.height() <= 0) {
        return {};
    }
    QRectF rotatedNorm;
    switch (normalizeRotationDegrees(rotationDegrees)) {
    case 90:
        rotatedNorm = QRectF(1.0 - (c.y() + c.height()), c.x(), c.height(), c.width());
        break;
    case 180:
        rotatedNorm = QRectF(1.0 - (c.x() + c.width()), 1.0 - (c.y() + c.height()), c.width(), c.height());
        break;
    case 270:
        rotatedNorm = QRectF(c.y(), 1.0 - (c.x() + c.width()), c.height(), c.width());
        break;
    default:
        rotatedNorm = c;
        break;
    }
    return QRectF(
        rotatedNorm.x() * static_cast<double>(renderedSizePx.width()),
        rotatedNorm.y() * static_cast<double>(renderedSizePx.height()),
        rotatedNorm.width() * static_cast<double>(renderedSizePx.width()),
        rotatedNorm.height() * static_cast<double>(renderedSizePx.height()));
}

QRectF AiPdfDocumentReader::renderedPixelToNormalized(const QRectF &pxRect,
                                                      const QSize &renderedSizePx,
                                                      int rotationDegrees)
{
    if (!pxRect.isValid() || pxRect.width() <= 0.0 || pxRect.height() <= 0.0 ||
        renderedSizePx.width() <= 0 || renderedSizePx.height() <= 0) {
        return {};
    }
    const QRectF u(
        pxRect.x() / static_cast<double>(renderedSizePx.width()),
        pxRect.y() / static_cast<double>(renderedSizePx.height()),
        pxRect.width() / static_cast<double>(renderedSizePx.width()),
        pxRect.height() / static_cast<double>(renderedSizePx.height()));

    QRectF canonical;
    switch (normalizeRotationDegrees(rotationDegrees)) {
    case 90:
        // Inverse of 90 CW is 270 CW
        canonical = QRectF(u.y(), 1.0 - (u.x() + u.width()), u.height(), u.width());
        break;
    case 180:
        canonical = QRectF(1.0 - (u.x() + u.width()), 1.0 - (u.y() + u.height()), u.width(), u.height());
        break;
    case 270:
        // Inverse of 270 CW is 90 CW
        canonical = QRectF(1.0 - (u.y() + u.height()), u.x(), u.height(), u.width());
        break;
    default:
        canonical = u;
        break;
    }
    return clampNormRect(canonical);
}

bool AiPdfDocumentReader::readPdf(const AiPdfReadRequest &req, AiPdfReadResult &out)
{
    out = AiPdfReadResult{};
    out.filePath = req.filePath;

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Чтение PDF отменено пользователем.");
        out.complete = false;
        return false;
    }

    if (req.filePath.trimmed().isEmpty() || !QFileInfo::exists(req.filePath)) {
        out.error = QStringLiteral("PDF-файл не найден: %1").arg(req.filePath);
        out.complete = false;
        return false;
    }

    QFile rawFile(req.filePath);
    if (!rawFile.open(QIODevice::ReadOnly)) {
        out.error = QStringLiteral("Не удалось прочитать PDF-файл: %1").arg(req.filePath);
        out.complete = false;
        return false;
    }
    const QByteArray rawBytes = rawFile.readAll();
    rawFile.close();
    out.documentSha256 = QString::fromLatin1(
        QCryptographicHash::hash(rawBytes, QCryptographicHash::Sha256).toHex());

#ifdef _DEBUG
    const QString pdfDllName = QStringLiteral("Qt6Pdfd");
#else
    const QString pdfDllName = QStringLiteral("Qt6Pdf");
#endif
    QLibrary pdfLib(pdfDllName);
    if (!pdfLib.load()) {
        out.error = QStringLiteral("Для чтения PDF требуется библиотека %1.dll.").arg(pdfDllName);
        out.complete = false;
        return false;
    }

    QPdfDocument pdf;
    if (pdf.load(req.filePath) != QPdfDocument::Error::None) {
        out.error = QStringLiteral("Не удалось открыть PDF-документ: %1").arg(req.filePath);
        out.complete = false;
        return false;
    }

    out.totalPages = pdf.pageCount();
    QList<int> selectedIndices;
    QString rangeErr;
    if (!parseStrictPageRange(req.pageRange, out.totalPages, selectedIndices, &rangeErr)) {
        out.error = rangeErr;
        out.complete = false;
        return false;
    }

    const QRectF cropNorm = clampNormRect(req.cropNormalizedRect);
    const int renderDpi = qBound(72, req.renderDpi, 300);

    bool ocrAvailabilityChecked = false;
    bool systemOcrAvailable = false;

    for (const int pageIdx : selectedIndices) {
        if (AiToolCancellation::isCancelled()) {
            out.error = QStringLiteral("Чтение PDF отменено пользователем.");
            out.complete = false;
            return false;
        }

        const QSizeF ptSize = pdf.pagePointSize(pageIdx);
        // If explicit rotation requested, render-rotate by that angle; otherwise 0 since PDFium already applies intrinsic /Rotate.
        const int viewRotation = (req.rotationDegrees >= 0) ? normalizeRotationDegrees(req.rotationDegrees) : 0;

        AiPdfPageContent pc;
        pc.pageNumber = pageIdx + 1;
        pc.pageWidthPt = ptSize.width();
        pc.pageHeightPt = ptSize.height();
        pc.rotationDegrees = (req.rotationDegrees >= 0)
                                 ? viewRotation
                                 : detectPdfPageRotation(rawBytes, pageIdx);

        out.selectedPages.append(pc.pageNumber);

        // 1. Extract text layer line by line with point bounds -> canonical normalizedRect
        QList<AiPdfTextFragment> textLayerFrags;
        const QString fullText = pdf.getAllText(pageIdx).text();
        if (!fullText.trimmed().isEmpty()) {
            int pos = 0;
            while (pos < fullText.size()) {
                int nl = fullText.indexOf(QLatin1Char('\n'), pos);
                if (nl < 0) nl = fullText.size();
                const int rawLen = nl - pos;
                QString rawLine = fullText.mid(pos, rawLen);
                if (rawLine.endsWith(QLatin1Char('\r'))) rawLine.chop(1);

                // Trim whitespace offsets so boundingRectangle is exact around visible characters
                int lead = 0;
                while (lead < rawLine.size() && rawLine.at(lead).isSpace()) ++lead;
                int trail = rawLine.size();
                while (trail > lead && rawLine.at(trail - 1).isSpace()) --trail;

                if (trail > lead) {
                    const QString cleanLine = rawLine.mid(lead, trail - lead);
                    const QPdfSelection sel = pdf.getSelectionAtIndex(pageIdx, pos + lead, trail - lead);
                    QRectF norm = pagePointToNormalized(sel.boundingRectangle(), ptSize);
                    if (norm.isEmpty()) {
                        norm = QRectF(0.0, 0.0, 1.0, 1.0);
                    }
                    bool keep = true;
                    if (!cropNorm.isEmpty()) {
                        keep = !norm.intersected(cropNorm).isEmpty();
                    }
                    if (keep) {
                        AiPdfTextFragment f;
                        f.text = cleanLine;
                        f.source = QStringLiteral("text_layer");
                        f.uncertain = false;
                        f.region.documentSha256 = out.documentSha256;
                        f.region.pageNumber = pc.pageNumber;
                        f.region.rotationDegrees = pc.rotationDegrees;
                        f.region.pageWidthPt = ptSize.width();
                        f.region.pageHeightPt = ptSize.height();
                        f.region.normalizedRect = norm;
                        textLayerFrags.append(f);
                    }
                }
                pos = nl + 1;
            }
        }
        pc.hasTextLayer = !textLayerFrags.isEmpty();

        // 2. Render full page at requested DPI + viewRotation
        const QSize fullRenderSize = computeRenderPixelSize(ptSize, renderDpi, viewRotation);
        QPdfDocumentRenderOptions renderOpts;
        renderOpts.setRotation(toQtPdfRotation(viewRotation));
        QImage fullRendered = compositeOnWhite(pdf.render(pageIdx, fullRenderSize, renderOpts));

        // 3. Apply crop region if specified
        QRect cropPixelRect(0, 0, fullRendered.width(), fullRendered.height());
        QImage targetImg = fullRendered;
        if (!cropNorm.isEmpty() && !fullRendered.isNull()) {
            const QRectF cropPxF = normalizedToRenderedPixel(cropNorm, fullRendered.size(), viewRotation);
            const QRect bounded = cropPxF.toAlignedRect().intersected(QRect(0, 0, fullRendered.width(), fullRendered.height()));
            if (!bounded.isEmpty()) {
                cropPixelRect = bounded;
                targetImg = fullRendered.copy(cropPixelRect);
            }
        }

        // 4. Ink analysis on targetImg (with masked dilated text-layer rects for mixed-page detection)
        const double totalInkRatio = computeDarkPixelRatio(targetImg);
        pc.hasVisualInk = (totalInkRatio >= 0.0010);

        bool hasNonTextVisualInk = false;
        if (pc.hasTextLayer && pc.hasVisualInk) {
            QList<QRect> maskRects;
            const int pad = qMax(8, qRound(qMax(fullRendered.width(), fullRendered.height()) * 0.008));
            for (const AiPdfTextFragment &tl : textLayerFrags) {
                const QRectF pxF = normalizedToRenderedPixel(
                    tl.region.normalizedRect, fullRendered.size(), viewRotation);
                QRect r = pxF.toAlignedRect();
                r.translate(-cropPixelRect.topLeft());
                r.adjust(-pad, -pad, pad, pad);
                maskRects.append(r);
            }
            const double outsideInkRatio = computeDarkPixelRatio(targetImg, maskRects);
            hasNonTextVisualInk = (outsideInkRatio >= 0.0015);
        }

        if (!pc.hasTextLayer && !pc.hasVisualInk) {
            pc.contentKind = QStringLiteral("blank");
        } else if (pc.hasTextLayer && !hasNonTextVisualInk) {
            pc.contentKind = QStringLiteral("text");
        } else if (!pc.hasTextLayer && pc.hasVisualInk) {
            pc.contentKind = QStringLiteral("scan");
        } else {
            pc.contentKind = QStringLiteral("mixed");
        }

        // 5. Append text-layer fragments first
        for (const AiPdfTextFragment &tl : textLayerFrags) {
            pc.fragments.append(tl);
        }

        // 6. Run OCR when scan or mixed (and enabled)
        const bool needsOcr = req.enableOcr &&
                              (pc.contentKind == QLatin1String("scan") || pc.contentKind == QLatin1String("mixed"));
        if (needsOcr) {
            pc.ocrAttempted = true;
            bool available = false;
            bool useTesseract = false;
            QString tesseractExe;
            if (req.simulateOcrUnavailable) {
                available = false;
            } else if (req.customOcrCallback) {
                available = true;
            } else {
                if (!ocrAvailabilityChecked) {
                    ocrAvailabilityChecked = true;
                    systemOcrAvailable = AiWindowsOcr::isAvailable();
                }
                if (systemOcrAvailable) {
                    available = true;
                } else {
                    tesseractExe = findTesseractExecutable();
                    if (!tesseractExe.isEmpty()) {
                        available = true;
                        useTesseract = true;
                    }
                }
            }

            if (!available) {
                pc.ocrUnavailable = true;
                pc.ocrSucceeded = false;
                pc.ocrError = QStringLiteral("OCR недоступен на текущем устройстве; распознавание растровой области не выполнено.");
                pc.limitations.append(QStringLiteral("page_%1_ocr_unavailable").arg(pc.pageNumber));
                out.limitations.append(QStringLiteral("Страница %1 (%2): %3")
                                           .arg(pc.pageNumber)
                                           .arg(pc.contentKind, pc.ocrError));
                out.complete = false;
            } else {
                QList<AiOcrTextBox> boxes;
                QString lang;
                QString ocrErr;
                bool okOcr = false;
                if (req.customOcrCallback) {
                    okOcr = req.customOcrCallback(targetImg, boxes, lang, ocrErr);
                } else if (useTesseract) {
                    okOcr = runTesseractCliOcr(tesseractExe, targetImg, req.ocrLanguages, boxes, lang, ocrErr);
                } else {
                    QString unusedFull;
                    okOcr = AiWindowsOcr::recognizeImageDetailed(targetImg, boxes, unusedFull, &lang, &ocrErr);
                }
                if (!okOcr) {
                    pc.ocrSucceeded = false;
                    pc.ocrError = ocrErr.isEmpty()
                                      ? QStringLiteral("Ошибка OCR на странице %1.").arg(pc.pageNumber)
                                      : ocrErr;
                    pc.limitations.append(QStringLiteral("page_%1_ocr_failed").arg(pc.pageNumber));
                    out.limitations.append(QStringLiteral("Страница %1: %2").arg(pc.pageNumber).arg(pc.ocrError));
                    out.complete = false;
                } else {
                    pc.ocrSucceeded = true;
                    pc.ocrLanguage = lang;
                    for (const AiOcrTextBox &box : boxes) {
                        const QString trimmedBox = box.text.trimmed();
                        if (trimmedBox.isEmpty()) continue;

                        QRectF boxInFullPx = box.pixelRect;
                        boxInFullPx.translate(cropPixelRect.topLeft());
                        QRectF canonNorm = renderedPixelToNormalized(
                            boxInFullPx, fullRendered.size(), viewRotation);
                        if (canonNorm.isEmpty()) {
                            canonNorm = cropNorm.isEmpty() ? QRectF(0.0, 0.0, 1.0, 1.0) : cropNorm;
                        }

                        if (!cropNorm.isEmpty() && canonNorm.intersected(cropNorm).isEmpty()) {
                            continue;
                        }

                        if (pc.contentKind == QLatin1String("mixed") &&
                            isDuplicateOcrFragment(trimmedBox, canonNorm, textLayerFrags)) {
                            ++pc.duplicateOcrFragmentsDropped;
                            continue;
                        }

                        AiPdfTextFragment f;
                        f.text = trimmedBox;
                        f.source = QStringLiteral("ocr");
                        f.uncertain = true;
                        f.uncertaintyReason = QStringLiteral("ocr_recognized_requires_verification");
                        f.ocrLanguage = lang;
                        f.region.documentSha256 = out.documentSha256;
                        f.region.pageNumber = pc.pageNumber;
                        f.region.rotationDegrees = pc.rotationDegrees;
                        f.region.pageWidthPt = ptSize.width();
                        f.region.pageHeightPt = ptSize.height();
                        f.region.normalizedRect = canonNorm;
                        pc.fragments.append(f);
                    }
                }
            }
        }

        // 7. Sort fragments in canonical reading order (top-to-bottom, left-to-right)
        std::stable_sort(pc.fragments.begin(), pc.fragments.end(),
                         [](const AiPdfTextFragment &a, const AiPdfTextFragment &b) {
                             const double dy = a.region.normalizedRect.top() - b.region.normalizedRect.top();
                             if (qAbs(dy) > 0.01) return dy < 0.0;
                             return a.region.normalizedRect.left() < b.region.normalizedRect.left();
                         });

        pc.tableRows = reconstructTableRows(pc.fragments);

        if (req.includeVisionImages && !targetImg.isNull()) {
            QImage scaled = targetImg;
            if (scaled.width() > 1600 || scaled.height() > 1600) {
                scaled = scaled.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            QByteArray pngBytes;
            QBuffer buf(&pngBytes);
            buf.open(QIODevice::WriteOnly);
            if (scaled.save(&buf, "PNG") && !pngBytes.isEmpty()) {
                out.visionImages.append(QStringLiteral("data:image/png;base64,") +
                                        QString::fromLatin1(pngBytes.toBase64()));
            }
        }

        QStringList lines;
        for (const AiPdfTextFragment &f : pc.fragments) {
            if (!f.text.isEmpty()) lines.append(f.text);
        }
        pc.combinedText = lines.join(QChar('\n'));
        out.pages.append(pc);
    }

    out.ok = true;
    return true;
}
