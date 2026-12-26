#include "AiRasterToCadVectorizer.h"

#include "AiFileBoundaryPolicy.h"
#include "AiToolCancellation.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QMap>
#include <QPainter>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTransform>
#include <QUuid>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>

namespace {

constexpr double kMmPerInch = 25.4;

QImage toWhiteCompositedGrayscale(const QImage &src)
{
    if (src.isNull()) return {};
    if (src.format() == QImage::Format_Grayscale8 && !src.hasAlphaChannel()) {
        return src;
    }
    if (src.hasAlphaChannel()) {
        QImage rgb(src.size(), QImage::Format_RGB32);
        rgb.fill(Qt::white);
        QPainter p(&rgb);
        p.drawImage(0, 0, src);
        p.end();
        return rgb.convertToFormat(QImage::Format_Grayscale8);
    }
    return src.convertToFormat(QImage::Format_Grayscale8);
}

/// Adaptive Sauvola binarization using exact uint64_t integral images in O(W*H) time,
/// independent of window size. Foreground ink = 1, paper background = 0.
void sauvolaBinarize(const QImage &gray,
                     int windowSize,
                     double k,
                     std::vector<std::uint8_t> &maskOut,
                     int &fgCountOut)
{
    const int w = gray.width();
    const int h = gray.height();
    maskOut.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 0);
    fgCountOut = 0;
    if (w <= 0 || h <= 0) return;

    const int win = qMax(3, windowSize | 1);
    const int half = win / 2;
    const double kk = qBound(0.02, k, 0.8);

    const std::size_t stride = static_cast<std::size_t>(w) + 1;
    std::vector<std::uint64_t> intSum(stride * (static_cast<std::size_t>(h) + 1), 0);
    std::vector<std::uint64_t> intSq(stride * (static_cast<std::size_t>(h) + 1), 0);

    for (int y = 0; y < h; ++y) {
        const uchar *row = gray.constScanLine(y);
        std::uint64_t rowSum = 0;
        std::uint64_t rowSq = 0;
        const std::size_t curOff = static_cast<std::size_t>(y + 1) * stride;
        const std::size_t prevOff = static_cast<std::size_t>(y) * stride;
        for (int x = 0; x < w; ++x) {
            const std::uint64_t v = row[x];
            rowSum += v;
            rowSq += v * v;
            intSum[curOff + static_cast<std::size_t>(x + 1)] =
                intSum[prevOff + static_cast<std::size_t>(x + 1)] + rowSum;
            intSq[curOff + static_cast<std::size_t>(x + 1)] =
                intSq[prevOff + static_cast<std::size_t>(x + 1)] + rowSq;
        }
    }

    int fg = 0;
    for (int y = 0; y < h; ++y) {
        const uchar *row = gray.constScanLine(y);
        const int y0 = qMax(0, y - half);
        const int y1 = qMin(h - 1, y + half);
        const std::size_t r0 = static_cast<std::size_t>(y0) * stride;
        const std::size_t r1 = static_cast<std::size_t>(y1 + 1) * stride;
        const std::size_t outRow = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);

        for (int x = 0; x < w; ++x) {
            const int x0 = qMax(0, x - half);
            const int x1 = qMin(w - 1, x + half);
            const double area = static_cast<double>((x1 - x0 + 1) * (y1 - y0 + 1));

            const std::uint64_t s =
                intSum[r1 + static_cast<std::size_t>(x1 + 1)]
                - intSum[r0 + static_cast<std::size_t>(x1 + 1)]
                - intSum[r1 + static_cast<std::size_t>(x0)]
                + intSum[r0 + static_cast<std::size_t>(x0)];
            const std::uint64_t sq =
                intSq[r1 + static_cast<std::size_t>(x1 + 1)]
                - intSq[r0 + static_cast<std::size_t>(x1 + 1)]
                - intSq[r1 + static_cast<std::size_t>(x0)]
                + intSq[r0 + static_cast<std::size_t>(x0)];

            const double mean = static_cast<double>(s) / area;
            const double var = qMax(0.0, static_cast<double>(sq) / area - mean * mean);
            const double stddev = std::sqrt(var);
            const double thresh = mean * (1.0 + kk * (stddev / 128.0 - 1.0));

            const int px = row[x];
            bool isInk = static_cast<double>(px) < thresh;
            // Solid dark filled interiors wider than the Sauvola window have mean ~= px ~= 0.
            if (!isInk && px < 52 && mean < 68.0) {
                isInk = true;
            }
            // Prevent bright white uniform paper from triggering on tiny 1-level compression noise.
            if (isInk && px > 235 && (mean - static_cast<double>(px)) < 10.0) {
                isInk = false;
            }
            if (isInk) {
                maskOut[outRow + static_cast<std::size_t>(x)] = 1;
                ++fg;
            }
        }
    }
    fgCountOut = fg;
}

/// Removes small isolated salt-noise connected components (area <= maxAreaPx)
/// using 8-connected flood fill while preserving thin 1-px CAD strokes.
int removeSpeckles(std::vector<std::uint8_t> &mask, int w, int h, int maxAreaPx)
{
    if (w <= 0 || h <= 0 || maxAreaPx <= 0) return 0;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> visited(total, 0);
    std::vector<int> component;
    component.reserve(static_cast<std::size_t>(maxAreaPx) + 16);
    std::vector<int> stack;
    stack.reserve(64);

    int removedCount = 0;
    for (int y = 0; y < h; ++y) {
        const int rowOff = y * w;
        for (int x = 0; x < w; ++x) {
            const int startIdx = rowOff + x;
            if (!mask[static_cast<std::size_t>(startIdx)] || visited[static_cast<std::size_t>(startIdx)]) {
                continue;
            }
            component.clear();
            stack.clear();
            stack.push_back(startIdx);
            visited[static_cast<std::size_t>(startIdx)] = 1;

            bool exceedsMax = false;
            while (!stack.empty()) {
                const int cur = stack.back();
                stack.pop_back();
                if (!exceedsMax) {
                    component.push_back(cur);
                    if (static_cast<int>(component.size()) > maxAreaPx) {
                        exceedsMax = true;
                        component.clear();
                    }
                }
                const int cx = cur % w;
                const int cy = cur / w;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = cy + dy;
                    if (ny < 0 || ny >= h) continue;
                    const int nRow = ny * w;
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) continue;
                        const int nx = cx + dx;
                        if (nx < 0 || nx >= w) continue;
                        const int nIdx = nRow + nx;
                        if (mask[static_cast<std::size_t>(nIdx)] && !visited[static_cast<std::size_t>(nIdx)]) {
                            visited[static_cast<std::size_t>(nIdx)] = 1;
                            stack.push_back(nIdx);
                        }
                    }
                }
            }
            if (!exceedsMax) {
                for (int idx : component) {
                    mask[static_cast<std::size_t>(idx)] = 0;
                }
                ++removedCount;
            }
        }
    }
    return removedCount;
}

/// Estimates small scan skew angle in [-maxDeg, +maxDeg] using coarse-to-fine
/// horizontal + vertical projection-profile variance maximization (precision <= 0.05 deg).
/// Positive angle means the scan is tilted clockwise (so rotating by -angle straightens it).
double estimateDeskewAngleDeg(const std::vector<std::uint8_t> &mask,
                              int w,
                              int h,
                              double maxDeg,
                              double precisionDeg,
                              bool *cancelledOut = nullptr)
{
    if (cancelledOut) *cancelledOut = false;
    if (w < 16 || h < 16 || maxDeg <= 0.0) return 0.0;

    // Collect foreground pixels, subsampling uniformly if very dense so deskew stays < 30 ms.
    int fgTotal = 0;
    for (std::uint8_t v : mask) {
        if (v) ++fgTotal;
    }
    if (fgTotal < 40) return 0.0;

    constexpr int kMaxSamplePts = 45000;
    const int step = qMax(1, fgTotal / kMaxSamplePts);
    struct Pt { float x; float y; };
    std::vector<Pt> pts;
    pts.reserve(static_cast<std::size_t>(qMin(fgTotal, kMaxSamplePts + 1024)));
    const float cx = 0.5f * static_cast<float>(w);
    const float cy = 0.5f * static_cast<float>(h);

    int seen = 0;
    for (int y = 0; y < h; ++y) {
        const std::size_t rowOff = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            if (mask[rowOff + static_cast<std::size_t>(x)]) {
                if (seen % step == 0) {
                    pts.push_back(Pt{static_cast<float>(x) - cx, static_cast<float>(y) - cy});
                }
                ++seen;
            }
        }
    }
    if (pts.size() < 40) return 0.0;

    const int diag = static_cast<int>(std::ceil(std::hypot(static_cast<double>(w), static_cast<double>(h)))) + 4;
    const int halfDiag = diag / 2 + 2;
    const int binCount = diag + 6;
    std::vector<int> histX(static_cast<std::size_t>(binCount), 0);
    std::vector<int> histY(static_cast<std::size_t>(binCount), 0);

    auto scoreAngle = [&](double angleDeg) -> double {
        std::fill(histX.begin(), histX.end(), 0);
        std::fill(histY.begin(), histY.end(), 0);
        const double rad = qDegreesToRadians(angleDeg);
        const float c = static_cast<float>(std::cos(rad));
        const float s = static_cast<float>(std::sin(rad));
        for (const Pt &p : pts) {
            // Rotating by -angleDeg maps a line tilted by +angleDeg onto constant v or u.
            const int bu = static_cast<int>(std::lround(p.x * c + p.y * s)) + halfDiag;
            const int bv = static_cast<int>(std::lround(-p.x * s + p.y * c)) + halfDiag;
            if (bu >= 0 && bu < binCount) ++histX[static_cast<std::size_t>(bu)];
            if (bv >= 0 && bv < binCount) ++histY[static_cast<std::size_t>(bv)];
        }
        double energy = 0.0;
        for (int i = 0; i < binCount; ++i) {
            const double vx = static_cast<double>(histX[static_cast<std::size_t>(i)]);
            const double vy = static_cast<double>(histY[static_cast<std::size_t>(i)]);
            energy += vx * vx + vy * vy;
        }
        return energy;
    };

    const double clampedMax = qBound(0.5, maxDeg, 15.0);
    const double zeroScore = scoreAngle(0.0);

    // Stage 1: coarse 0.5 deg grid
    double bestAngle = 0.0;
    double bestScore = zeroScore;
    for (double a = -clampedMax; a <= clampedMax + 1e-9; a += 0.5) {
        if (AiToolCancellation::isCancelled()) {
            if (cancelledOut) *cancelledOut = true;
            return 0.0;
        }
        const double sc = scoreAngle(a);
        if (sc > bestScore) {
            bestScore = sc;
            bestAngle = a;
        }
    }

    // Stage 2: medium 0.1 deg grid around best
    const double medStart = qMax(-clampedMax, bestAngle - 0.6);
    const double medEnd = qMin(clampedMax, bestAngle + 0.6);
    for (double a = medStart; a <= medEnd + 1e-9; a += 0.1) {
        if (AiToolCancellation::isCancelled()) {
            if (cancelledOut) *cancelledOut = true;
            return 0.0;
        }
        const double sc = scoreAngle(a);
        if (sc > bestScore) {
            bestScore = sc;
            bestAngle = a;
        }
    }

    // Stage 3: fine step (precisionDeg / 2, default 0.025 deg)
    const double fineStep = qBound(0.01, precisionDeg * 0.5, 0.05);
    const double fineStart = qMax(-clampedMax, bestAngle - 0.15);
    const double fineEnd = qMin(clampedMax, bestAngle + 0.15);
    for (double a = fineStart; a <= fineEnd + 1e-9; a += fineStep) {
        if (AiToolCancellation::isCancelled()) {
            if (cancelledOut) *cancelledOut = true;
            return 0.0;
        }
        const double sc = scoreAngle(a);
        if (sc > bestScore) {
            bestScore = sc;
            bestAngle = a;
        }
    }

    // Parabolic sub-step refinement
    if (bestAngle - fineStep >= -clampedMax && bestAngle + fineStep <= clampedMax) {
        const double sL = scoreAngle(bestAngle - fineStep);
        const double sC = bestScore;
        const double sR = scoreAngle(bestAngle + fineStep);
        const double denom = (sL - 2.0 * sC + sR);
        if (denom < -1e-9) {
            const double delta = 0.5 * (sL - sR) / denom;
            if (std::fabs(delta) <= 1.0) {
                bestAngle += delta * fineStep;
                const double refinedScore = scoreAngle(bestAngle);
                if (refinedScore > bestScore) bestScore = refinedScore;
            }
        }
    }

    // Require clear improvement over 0 deg so pure-circle or already-level drawings are untouched.
    if (std::fabs(bestAngle) < 0.05 || bestScore <= zeroScore * 1.03) {
        return 0.0;
    }
    return bestAngle;
}

QImage rotateGrayscaleWhiteBg(const QImage &gray, double angleDeg)
{
    if (gray.isNull() || std::fabs(angleDeg) < 1e-4) return gray;
    const QTransform rot = QTransform().rotate(angleDeg);
    const QRectF mapped = rot.mapRect(QRectF(0.0, 0.0, gray.width(), gray.height()));
    const int outW = qMax(1, static_cast<int>(std::ceil(mapped.width())));
    const int outH = qMax(1, static_cast<int>(std::ceil(mapped.height())));

    QImage out(outW, outH, QImage::Format_RGB32);
    out.fill(Qt::white);
    QPainter p(&out);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.translate(-mapped.left(), -mapped.top());
    p.rotate(angleDeg);
    p.drawImage(0, 0, gray);
    p.end();
    return out.convertToFormat(QImage::Format_Grayscale8);
}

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
    tmpPng.setFileTemplate(QDir::tempPath() + QStringLiteral("/aicore_scan_ocr_XXXXXX.png"));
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
    proc.start(tesseractExe, {tmpPath, QStringLiteral("stdout"),
                              QStringLiteral("-l"), langOut,
                              QStringLiteral("--psm"), QStringLiteral("6"),
                              QStringLiteral("tsv")});
    const AiProcWaitResult wr = AiToolCancellation::waitForProcess(proc, 25000);
    if (wr == AiProcWaitResult::Cancelled) {
        errOut = QStringLiteral("OCR остановлен пользователем.");
        return false;
    }
    if (wr == AiProcWaitResult::TimedOut) {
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
        const int bw = cols.at(8).toInt();
        const int bh = cols.at(9).toInt();
        const double conf = cols.at(10).toDouble();
        AiOcrTextBox b;
        b.text = word;
        b.pixelRect = QRectF(x, y, qMax(1, bw), qMax(1, bh));
        b.confidence = conf;
        boxesOut.append(b);
    }
    return true;
}

/// Masks OCR text bounding boxes out of the binary mask so glyphs do not turn into
/// spiderweb vectors. Clears exact box pixels and small stray glyph components touching the box.
int maskOcrBoxesFromBinary(std::vector<std::uint8_t> &mask,
                           int w,
                           int h,
                           const QList<AiOcrTextBox> &boxes)
{
    int maskedCount = 0;
    for (const AiOcrTextBox &box : boxes) {
        if (box.text.trimmed().isEmpty() || box.pixelRect.isEmpty()) continue;
        const int x0 = qBound(0, static_cast<int>(std::floor(box.pixelRect.left())), w - 1);
        const int y0 = qBound(0, static_cast<int>(std::floor(box.pixelRect.top())), h - 1);
        const int x1 = qBound(0, static_cast<int>(std::ceil(box.pixelRect.right())), w - 1);
        const int y1 = qBound(0, static_cast<int>(std::ceil(box.pixelRect.bottom())), h - 1);
        if (x1 < x0 || y1 < y0) continue;

        for (int y = y0; y <= y1; ++y) {
            const std::size_t rowOff = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
            for (int x = x0; x <= x1; ++x) {
                mask[rowOff + static_cast<std::size_t>(x)] = 0;
            }
        }
        ++maskedCount;
    }
    return maskedCount;
}

/// Exact Meijster squared Euclidean distance transform O(W*H) from foreground (1) to nearest background (0).
/// Outputs estimated local stroke thickness in pixels: ~ 2*sqrt(d^2) - 1 for foreground pixels, 0 for background.
void computeThicknessMapPx(const std::vector<std::uint8_t> &mask,
                           int w,
                           int h,
                           std::vector<float> &thicknessOut)
{
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    thicknessOut.assign(total, 0.0f);
    if (w <= 0 || h <= 0) return;

    const int inf = w + h + 1;
    std::vector<int> g(total, inf);

    // Phase 1: vertical 1D distance transform per column (border outside image is treated as background)
    for (int x = 0; x < w; ++x) {
        // Top-down
        if (mask[static_cast<std::size_t>(x)] == 0) {
            g[static_cast<std::size_t>(x)] = 0;
        } else {
            g[static_cast<std::size_t>(x)] = 1;
        }
        for (int y = 1; y < h; ++y) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            if (mask[idx] == 0) {
                g[idx] = 0;
            } else {
                g[idx] = g[idx - static_cast<std::size_t>(w)] + 1;
            }
        }
        // Bottom-up
        const std::size_t lastIdx = static_cast<std::size_t>(h - 1) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
        if (mask[lastIdx] != 0) {
            g[lastIdx] = qMin(g[lastIdx], 1);
        }
        for (int y = h - 2; y >= 0; --y) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            const int below = g[idx + static_cast<std::size_t>(w)] + 1;
            if (below < g[idx]) g[idx] = below;
        }
    }

    // Phase 2: horizontal lower envelope of parabolas (Meijster)
    std::vector<int> s(static_cast<std::size_t>(w), 0);
    std::vector<int> t(static_cast<std::size_t>(w), 0);

    auto f = [](int x, int i, int gi) -> std::int64_t {
        const std::int64_t dx = static_cast<std::int64_t>(x - i);
        const std::int64_t g64 = static_cast<std::int64_t>(gi);
        return dx * dx + g64 * g64;
    };
    auto sep = [](int i, int u, int gi, int gu) -> int {
        const std::int64_t num = static_cast<std::int64_t>(u) * u - static_cast<std::int64_t>(i) * i
                               + static_cast<std::int64_t>(gu) * gu - static_cast<std::int64_t>(gi) * gi;
        const std::int64_t den = 2LL * static_cast<std::int64_t>(u - i);
        // Floor division
        std::int64_t q = num / den;
        if ((num ^ den) < 0 && (num % den) != 0) --q;
        return static_cast<int>(q);
    };

    for (int y = 0; y < h; ++y) {
        const std::size_t rowOff = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        int q = 0;
        s[0] = 0;
        t[0] = 0;
        for (int u = 1; u < w; ++u) {
            const int gu = g[rowOff + static_cast<std::size_t>(u)];
            while (q >= 0 && f(t[static_cast<std::size_t>(q)], s[static_cast<std::size_t>(q)],
                               g[rowOff + static_cast<std::size_t>(s[static_cast<std::size_t>(q)])])
                             > f(t[static_cast<std::size_t>(q)], u, gu)) {
                --q;
            }
            if (q < 0) {
                q = 0;
                s[0] = u;
            } else {
                const int wSep = 1 + sep(s[static_cast<std::size_t>(q)], u,
                                         g[rowOff + static_cast<std::size_t>(s[static_cast<std::size_t>(q)])], gu);
                if (wSep < w) {
                    ++q;
                    s[static_cast<std::size_t>(q)] = u;
                    t[static_cast<std::size_t>(q)] = wSep;
                }
            }
        }
        for (int u = w - 1; u >= 0; --u) {
            while (q > 0 && u < t[static_cast<std::size_t>(q)]) {
                --q;
            }
            const std::size_t idx = rowOff + static_cast<std::size_t>(u);
            if (mask[idx]) {
                std::int64_t d2 = f(u, s[static_cast<std::size_t>(q)],
                                    g[rowOff + static_cast<std::size_t>(s[static_cast<std::size_t>(q)])]);
                // Also account for image left/right border distance
                const std::int64_t borderX = qMin(u + 1, w - u);
                d2 = qMin(d2, borderX * borderX);
                const float dist = std::sqrt(static_cast<float>(qMax<std::int64_t>(1, d2)));
                thicknessOut[idx] = qMax(1.0f, 2.0f * dist - 1.0f);
            }
        }
    }
}

/// Topologically sound Zhang-Suen thinning to 1-pixel medial axis skeleton.
/// Maintains an active list of foreground indices so sparse CAD sheets thin rapidly.
bool zhangSuenThin(const std::vector<std::uint8_t> &binary,
                   int w,
                   int h,
                   std::vector<std::uint8_t> &skelOut,
                   int &skelCountOut,
                   bool *cancelledOut = nullptr)
{
    if (cancelledOut) *cancelledOut = false;
    skelOut = binary;
    skelCountOut = 0;
    if (w < 3 || h < 3) {
        for (std::uint8_t v : skelOut) {
            if (v) ++skelCountOut;
        }
        return true;
    }

    // Active interior foreground pixels (1..w-2, 1..h-2)
    std::vector<int> active;
    active.reserve(binary.size() / 16 + 64);
    for (int y = 1; y < h - 1; ++y) {
        const int rowOff = y * w;
        for (int x = 1; x < w - 1; ++x) {
            if (skelOut[static_cast<std::size_t>(rowOff + x)]) {
                active.push_back(rowOff + x);
            }
        }
    }

    std::vector<int> toRemove;
    toRemove.reserve(active.size() / 4 + 64);
    std::vector<int> nextActive;
    nextActive.reserve(active.size());

    const int maxIters = qMax(w, h) + 8;
    for (int iter = 0; iter < maxIters; ++iter) {
        if (AiToolCancellation::isCancelled()) {
            if (cancelledOut) *cancelledOut = true;
            return false;
        }
        bool changedAny = false;
        for (int pass = 0; pass < 2; ++pass) {
            toRemove.clear();
            nextActive.clear();
            for (int idx : active) {
                if (!skelOut[static_cast<std::size_t>(idx)]) continue;
                const std::uint8_t p2 = skelOut[static_cast<std::size_t>(idx - w)];
                const std::uint8_t p3 = skelOut[static_cast<std::size_t>(idx - w + 1)];
                const std::uint8_t p4 = skelOut[static_cast<std::size_t>(idx + 1)];
                const std::uint8_t p5 = skelOut[static_cast<std::size_t>(idx + w + 1)];
                const std::uint8_t p6 = skelOut[static_cast<std::size_t>(idx + w)];
                const std::uint8_t p7 = skelOut[static_cast<std::size_t>(idx + w - 1)];
                const std::uint8_t p8 = skelOut[static_cast<std::size_t>(idx - 1)];
                const std::uint8_t p9 = skelOut[static_cast<std::size_t>(idx - w - 1)];

                const int b = p2 + p3 + p4 + p5 + p6 + p7 + p8 + p9;
                if (b < 2 || b > 6) {
                    nextActive.push_back(idx);
                    continue;
                }
                const int a = (p2 == 0 && p3 == 1) + (p3 == 0 && p4 == 1)
                            + (p4 == 0 && p5 == 1) + (p5 == 0 && p6 == 1)
                            + (p6 == 0 && p7 == 1) + (p7 == 0 && p8 == 1)
                            + (p8 == 0 && p9 == 1) + (p9 == 0 && p2 == 1);
                if (a != 1) {
                    nextActive.push_back(idx);
                    continue;
                }
                const bool cond = (pass == 0)
                    ? ((p2 * p4 * p6 == 0) && (p4 * p6 * p8 == 0))
                    : ((p2 * p4 * p8 == 0) && (p2 * p6 * p8 == 0));
                if (cond) {
                    toRemove.push_back(idx);
                } else {
                    nextActive.push_back(idx);
                }
            }
            if (!toRemove.empty()) {
                changedAny = true;
                for (int idx : toRemove) {
                    skelOut[static_cast<std::size_t>(idx)] = 0;
                }
            }
            active.swap(nextActive);
        }
        if (!changedAny) break;
    }

    int count = 0;
    for (std::uint8_t v : skelOut) {
        if (v) ++count;
    }
    skelCountOut = count;
    return true;
}

} // namespace

QJsonObject AiRasterVectorizeResult::statsJson() const
{
    QMap<QString, int> layers;
    for (const auto &l : lines) ++layers[l.layer];
    for (const auto &pl : polylines) ++layers[pl.layer];
    for (const auto &c : circles) ++layers[c.layer];
    for (const auto &a : arcs) ++layers[a.layer];
    for (const auto &t : texts) ++layers[t.layer];

    QJsonObject layerObj;
    for (auto it = layers.cbegin(); it != layers.cend(); ++it) {
        layerObj.insert(it.key(), it.value());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("width_px"), widthPx},
        {QStringLiteral("height_px"), heightPx},
        {QStringLiteral("effective_dpi"), effectiveDpi},
        {QStringLiteral("drawing_scale"), drawingScale},
        {QStringLiteral("mm_per_pixel"), mmPerPixel},
        {QStringLiteral("deskew_deg"), detectedDeskewDeg},
        {QStringLiteral("speckles_removed"), specklesRemoved},
        {QStringLiteral("skeleton_pixels"), skeletonPixels},
        {QStringLiteral("dashed_chains"), dashedChainsDetected},
        {QStringLiteral("lines"), lines.size()},
        {QStringLiteral("polylines"), polylines.size()},
        {QStringLiteral("circles"), circles.size()},
        {QStringLiteral("arcs"), arcs.size()},
        {QStringLiteral("ocr_texts"), texts.size()},
        {QStringLiteral("ocr_language"), ocrLanguage},
        {QStringLiteral("layers"), layerObj},
        {QStringLiteral("extents_mm"), QJsonArray{
             modelExtentsMm.left(), modelExtentsMm.top(),
             modelExtentsMm.right(), modelExtentsMm.bottom()}},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
}

bool AiRasterToCadVectorizer::preprocessImage(const QImage &input,
                                              const AiRasterVectorizeOptions &options,
                                              AiRasterPreprocessResult &out)
{
    out = AiRasterPreprocessResult{};
    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }
    if (input.isNull() || input.width() <= 0 || input.height() <= 0) {
        out.error = QStringLiteral("Пустое или некорректное входное изображение для векторизации.");
        return false;
    }
    if (!(options.dpi > 0.0) || !(options.drawingScale > 0.0)) {
        out.error = QStringLiteral("Параметры dpi и drawingScale должны быть больше нуля.");
        return false;
    }

    const int maxDim = qBound(64, options.maxDimensionPx, 10000);
    const qint64 maxPx = qBound<qint64>(4096, options.maxPixels, 100000000LL);

    QImage workGray = toWhiteCompositedGrayscale(input);
    out.effectiveDpi = options.dpi;
    out.scaleFactorFromInput = 1.0;

    // OOM guard: downscale gracefully if image exceeds maxDimensionPx or maxPixels
    const qint64 inPixels = static_cast<qint64>(workGray.width()) * static_cast<qint64>(workGray.height());
    double shrink = 1.0;
    if (workGray.width() > maxDim || workGray.height() > maxDim) {
        shrink = qMin(shrink, static_cast<double>(maxDim) / static_cast<double>(qMax(workGray.width(), workGray.height())));
    }
    if (inPixels > maxPx) {
        shrink = qMin(shrink, std::sqrt(static_cast<double>(maxPx) / static_cast<double>(inPixels)));
    }
    if (shrink < 0.9999) {
        const int newW = qMax(1, static_cast<int>(std::lround(workGray.width() * shrink)));
        const int newH = qMax(1, static_cast<int>(std::lround(workGray.height() * shrink)));
        workGray = workGray.scaled(newW, newH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                       .convertToFormat(QImage::Format_Grayscale8);
        out.scaleFactorFromInput = shrink;
        out.effectiveDpi = options.dpi * shrink;
        out.limitations.append(QStringLiteral("Изображение масштабировано до %1×%2 px (коэффициент %3) для защиты памяти.")
                                   .arg(newW).arg(newH).arg(shrink, 0, 'f', 3));
    }

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }

    // Step 1: Sauvola adaptive binarization (O(W*H))
    sauvolaBinarize(workGray, options.sauvolaWindow, options.sauvolaK, out.binaryMask, out.foregroundPixelsRaw);
    out.width = workGray.width();
    out.height = workGray.height();

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }

    // Step 2: Speckle removal
    if (options.enableSpeckleRemoval && options.maxSpeckleAreaPx > 0) {
        out.specklesRemoved = removeSpeckles(out.binaryMask, out.width, out.height, options.maxSpeckleAreaPx);
    }

    // Step 3: Automatic Deskew (-7..+7 deg, 0.05 deg precision)
    if (options.enableDeskew && options.maxDeskewDeg > 0.0) {
        bool cancelled = false;
        const double skewDeg = estimateDeskewAngleDeg(out.binaryMask, out.width, out.height,
                                                      options.maxDeskewDeg, options.deskewPrecisionDeg,
                                                      &cancelled);
        if (cancelled) {
            out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
            return false;
        }
        out.detectedDeskewDeg = skewDeg;
        if (std::fabs(skewDeg) >= 0.05) {
            workGray = rotateGrayscaleWhiteBg(workGray, -skewDeg);
            out.width = workGray.width();
            out.height = workGray.height();
            int rawAfter = 0;
            sauvolaBinarize(workGray, options.sauvolaWindow, options.sauvolaK, out.binaryMask, rawAfter);
            if (options.enableSpeckleRemoval && options.maxSpeckleAreaPx > 0) {
                out.specklesRemoved += removeSpeckles(out.binaryMask, out.width, out.height, options.maxSpeckleAreaPx);
            }
        }
    }
    out.deskewedGray = workGray;

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }

    // Step 4: Optional OCR extraction and masking into SCAN_TEXT
    if (options.enableOcr) {
        QList<AiOcrTextBox> boxes;
        QString lang;
        QString ocrErr;
        bool ocrOk = false;
        if (options.customOcrCallback) {
            ocrOk = options.customOcrCallback(workGray, boxes, lang, ocrErr);
        } else {
#ifdef Q_OS_WIN
            if (AiWindowsOcr::isAvailable()) {
                QString fullText;
                ocrOk = AiWindowsOcr::recognizeImageDetailed(workGray, boxes, fullText, &lang, &ocrErr);
            }
#endif
            if (!ocrOk && boxes.isEmpty()) {
                const QString tess = findTesseractExecutable();
                if (!tess.isEmpty()) {
                    ocrOk = runTesseractCliOcr(tess, workGray, options.ocrLanguages, boxes, lang, ocrErr);
                } else if (ocrErr.isEmpty()) {
                    ocrErr = QStringLiteral("OCR-движок (Windows OCR / tesseract) недоступен в окружении.");
                }
            }
        }
        if (AiToolCancellation::isCancelled()) {
            out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
            return false;
        }
        if (ocrOk) {
            out.ocrBoxes = boxes;
            out.ocrLanguage = lang;
            out.ocrMaskedBoxes = maskOcrBoxesFromBinary(out.binaryMask, out.width, out.height, boxes);
        } else if (!ocrErr.isEmpty()) {
            out.limitations.append(QStringLiteral("OCR пропущен: %1").arg(ocrErr));
        }
    }

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }

    // Step 5: Exact Euclidean distance transform -> local stroke thickness map
    computeThicknessMapPx(out.binaryMask, out.width, out.height, out.thicknessMapPx);

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }

    // Step 6: Zhang-Suen thinning to 1-pixel medial axis skeleton
    bool thinCancelled = false;
    if (!zhangSuenThin(out.binaryMask, out.width, out.height, out.skeletonMask, out.skeletonPixels, &thinCancelled)) {
        out.error = thinCancelled
            ? QStringLiteral("Векторизация растрового скана остановлена пользователем.")
            : QStringLiteral("Ошибка скелетизации изображения.");
        return false;
    }

    out.ok = true;
    return true;
}

bool AiRasterToCadVectorizer::vectorizeImage(const QImage &input,
                                             const AiRasterVectorizeOptions &options,
                                             AiRasterVectorizeResult &out)
{
    out = AiRasterVectorizeResult{};
    AiRasterPreprocessResult prep;
    if (!preprocessImage(input, options, prep)) {
        out.error = prep.error;
        return false;
    }
    out.widthPx = prep.width;
    out.heightPx = prep.height;
    out.effectiveDpi = prep.effectiveDpi;
    out.drawingScale = options.drawingScale;
    out.detectedDeskewDeg = prep.detectedDeskewDeg;
    out.specklesRemoved = prep.specklesRemoved;
    out.skeletonPixels = prep.skeletonPixels;
    out.ocrLanguage = prep.ocrLanguage;
    out.limitations = prep.limitations;
    out.mmPerPixel = (options.referenceSpanPx > 0.0 && options.referenceLengthMm > 0.0)
        ? (options.referenceLengthMm / (options.referenceSpanPx * prep.scaleFactorFromInput))
        : ((kMmPerInch / prep.effectiveDpi) * options.drawingScale);
    out.ok = true;
    return true;
}

bool AiRasterToCadVectorizer::writeDxf(const AiRasterVectorizeResult &result,
                                       const QString &dxfPath,
                                       bool allowOverwrite,
                                       QString *errOut)
{
    Q_UNUSED(result)
    Q_UNUSED(dxfPath)
    Q_UNUSED(allowOverwrite)
    if (errOut) *errOut = QStringLiteral("Экспорт DXF будет реализован в W5-2-02.");
    return false;
}

bool AiRasterToCadVectorizer::vectorizeImageFile(const QString &imagePath,
                                                 const QString &outDxfPath,
                                                 const AiRasterVectorizeOptions &options,
                                                 AiRasterVectorizeResult &resultOut)
{
    Q_UNUSED(imagePath)
    Q_UNUSED(outDxfPath)
    Q_UNUSED(options)
    resultOut = AiRasterVectorizeResult{};
    resultOut.error = QStringLiteral("Прямой экспорт файла будет реализован в W5-2-03.");
    return false;
}
