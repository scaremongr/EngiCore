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
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTransform>
#include <QUuid>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>

namespace {

constexpr double kMmPerInch = 25.4;
constexpr double kPi = 3.14159265358979323846;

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
            if (!isInk && px < 52 && mean < 68.0) {
                isInk = true;
            }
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
double estimateDeskewAngleDeg(const std::vector<std::uint8_t> &mask,
                              int w,
                              int h,
                              double maxDeg,
                              double precisionDeg,
                              bool *cancelledOut = nullptr)
{
    if (cancelledOut) *cancelledOut = false;
    if (w < 16 || h < 16 || maxDeg <= 0.0) return 0.0;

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
        if (cols.at(0).trimmed() != QLatin1String("5")) continue;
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

/// Exact Meijster squared Euclidean distance transform O(W*H).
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

    for (int x = 0; x < w; ++x) {
        g[static_cast<std::size_t>(x)] = (mask[static_cast<std::size_t>(x)] == 0) ? 0 : 1;
        for (int y = 1; y < h; ++y) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            g[idx] = (mask[idx] == 0) ? 0 : (g[idx - static_cast<std::size_t>(w)] + 1);
        }
        const std::size_t lastIdx = static_cast<std::size_t>(h - 1) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
        if (mask[lastIdx] != 0) g[lastIdx] = qMin(g[lastIdx], 1);
        for (int y = h - 2; y >= 0; --y) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            const int below = g[idx + static_cast<std::size_t>(w)] + 1;
            if (below < g[idx]) g[idx] = below;
        }
    }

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
                const std::int64_t borderX = qMin(u + 1, w - u);
                d2 = qMin(d2, borderX * borderX);
                const float dist = std::sqrt(static_cast<float>(qMax<std::int64_t>(1, d2)));
                thicknessOut[idx] = qMax(1.0f, 2.0f * dist - 1.0f);
            }
        }
    }
}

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

// ============================================================================
// W5-2-02: Skeleton graph tracing, Douglas-Peucker, Kasa/Pratt circle & arc
// fitting, collinear/dashed merging, ortho regularization, junction snapping,
// and standard AC1021 UTF-8 DXF writer.
// ============================================================================

struct PixelChain
{
    QList<QPointF> pts;     // pixel coordinates (X right, Y down)
    bool closed = false;
    double thicknessPx = 1.0;
    int startNode = -1;     // junction/endpoint cluster at each end, -1 = none
    int endNode = -1;
};

int crossingNumber8(const std::vector<std::uint8_t> &skel, int w, int h, int x, int y)
{
    auto at = [&](int px, int py) -> std::uint8_t {
        if (px < 0 || px >= w || py < 0 || py >= h) return 0;
        return skel[static_cast<std::size_t>(py) * static_cast<std::size_t>(w) + static_cast<std::size_t>(px)];
    };
    const std::uint8_t n[8] = {
        at(x, y - 1), at(x + 1, y - 1), at(x + 1, y), at(x + 1, y + 1),
        at(x, y + 1), at(x - 1, y + 1), at(x - 1, y), at(x - 1, y - 1)
    };
    int transitions = 0;
    for (int i = 0; i < 8; ++i) {
        if (n[i] == 0 && n[(i + 1) & 7] == 1) ++transitions;
    }
    return transitions;
}

/// Traces a 1-pixel Zhang-Suen skeleton into open chains (between endpoints/junctions)
/// and pure closed loops. Collapses touching junction pixels to their centroid.
void traceSkeletonChains(const std::vector<std::uint8_t> &skel,
                         const std::vector<float> &thicknessMap,
                         int w,
                         int h,
                         QList<PixelChain> &chainsOut,
                         QList<QPointF> &clusterCentroids)
{
    chainsOut.clear();
    if (w <= 0 || h <= 0) return;

    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    // nodeType: 0 = bg, 1 = regular chain pixel (cn == 2), 2 = endpoint/junction (cn != 2)
    std::vector<std::uint8_t> nodeType(total, 0);
    for (int y = 0; y < h; ++y) {
        const std::size_t rowOff = static_cast<std::size_t>(y) * static_cast<std::size_t>(w);
        for (int x = 0; x < w; ++x) {
            const std::size_t idx = rowOff + static_cast<std::size_t>(x);
            if (!skel[idx]) continue;
            const int cn = crossingNumber8(skel, w, h, x, y);
            nodeType[idx] = (cn == 2) ? 1 : 2;
        }
    }
    // Two diagonal strokes can cross in a full 2x2 block where every pixel alone looks like a plain chain.
    for (int y = 1; y + 2 < h; ++y) {
        for (int x = 1; x + 2 < w; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x);
            const std::size_t below = i + static_cast<std::size_t>(w);
            if (!skel[i] || !skel[i + 1] || !skel[below] || !skel[below + 1]) continue;
            static const int kRing[12][2] = {{-1, -1}, {0, -1}, {1, -1}, {2, -1}, {2, 0}, {2, 1},
                                             {2, 2}, {1, 2}, {0, 2}, {-1, 2}, {-1, 1}, {-1, 0}};
            int branches = 0;
            for (int k = 0; k < 12; ++k) {
                auto set = [&](const int *o) { return skel[static_cast<std::size_t>(y + o[1]) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x + o[0])] != 0; };
                if (!set(kRing[k]) && set(kRing[(k + 1) % 12])) ++branches;
            }
            if (branches >= 3) nodeType[i] = nodeType[i + 1] = nodeType[below] = nodeType[below + 1] = 2;
        }
    }

    // Group 8-connected node pixels (nodeType == 2) into node clusters with centroid coordinates
    std::vector<int> nodeCluster(total, -1);
    clusterCentroids.clear();
    static const int kDx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    static const int kDy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};

    std::vector<int> stack;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int idx = y * w + x;
            if (nodeType[static_cast<std::size_t>(idx)] != 2 || nodeCluster[static_cast<std::size_t>(idx)] >= 0) continue;
            const int cid = clusterCentroids.size();
            double sumX = 0.0, sumY = 0.0;
            int cnt = 0;
            stack.clear();
            stack.push_back(idx);
            nodeCluster[static_cast<std::size_t>(idx)] = cid;
            while (!stack.empty()) {
                const int cur = stack.back();
                stack.pop_back();
                const int cx = cur % w;
                const int cy = cur / w;
                sumX += cx;
                sumY += cy;
                ++cnt;
                for (int d = 0; d < 8; ++d) {
                    const int nx = cx + kDx[d];
                    const int ny = cy + kDy[d];
                    if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                    const int nIdx = ny * w + nx;
                    if (nodeType[static_cast<std::size_t>(nIdx)] == 2 && nodeCluster[static_cast<std::size_t>(nIdx)] < 0) {
                        nodeCluster[static_cast<std::size_t>(nIdx)] = cid;
                        stack.push_back(nIdx);
                    }
                }
            }
            clusterCentroids.append(QPointF(sumX / cnt, sumY / cnt));
        }
    }

    std::vector<std::uint8_t> visitedRegular(total, 0);

    auto computeMedianThickness = [&](const std::vector<float> &vals) -> double {
        if (vals.empty()) return 1.0;
        std::vector<float> tmp = vals;
        const std::size_t mid = tmp.size() / 2;
        std::nth_element(tmp.begin(), tmp.begin() + static_cast<std::ptrdiff_t>(mid), tmp.end());
        return static_cast<double>(tmp[mid]);
    };

    // Pass 1: trace open chains departing from node clusters along regular pixels
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int startNodeIdx = y * w + x;
            if (nodeType[static_cast<std::size_t>(startNodeIdx)] != 2) continue;
            const int startCid = nodeCluster[static_cast<std::size_t>(startNodeIdx)];

            for (int d = 0; d < 8; ++d) {
                const int nx = x + kDx[d];
                const int ny = y + kDy[d];
                if (nx < 0 || nx >= w || ny < 0 || ny >= h) continue;
                const int firstReg = ny * w + nx;
                if (nodeType[static_cast<std::size_t>(firstReg)] != 1 || visitedRegular[static_cast<std::size_t>(firstReg)]) {
                    continue;
                }

                PixelChain ch;
                std::vector<float> thickSamples;
                ch.pts.append(clusterCentroids.at(startCid));
                ch.startNode = startCid;
                int prevIdx = startNodeIdx;
                int curIdx = firstReg;

                while (true) {
                    visitedRegular[static_cast<std::size_t>(curIdx)] = 1;
                    const int cx = curIdx % w;
                    const int cy = curIdx / w;
                    ch.pts.append(QPointF(cx, cy));
                    if (static_cast<std::size_t>(curIdx) < thicknessMap.size()) {
                        thickSamples.push_back(thicknessMap[static_cast<std::size_t>(curIdx)]);
                    }

                    // A chain ends at the first junction it touches: pixels of the crossing line lie right next to
                    // it, and stepping onto them would glue a circle to its centre line.
                    int nextReg = -1;
                    int nextNodeCid = -1;
                    static const int kOrder[8] = {0, 2, 4, 6, 1, 3, 5, 7};
                    for (int k = 0; k < 8 && nextNodeCid < 0; ++k) {
                        const int tx = cx + kDx[kOrder[k]];
                        const int ty = cy + kDy[kOrder[k]];
                        if (tx < 0 || tx >= w || ty < 0 || ty >= h) continue;
                        const std::size_t tIdx = static_cast<std::size_t>(ty * w + tx);
                        if (nodeType[tIdx] == 2 && (nodeCluster[tIdx] != startCid || ch.pts.size() >= 6)) {
                            nextNodeCid = nodeCluster[tIdx];
                        }
                    }
                    if (nextNodeCid >= 0) {
                        ch.pts.append(clusterCentroids.at(nextNodeCid));
                        ch.endNode = nextNodeCid;
                        ch.closed = nextNodeCid == startCid && ch.pts.size() >= 8;
                        break;
                    }
                    // Unvisited regular neighbour, 4-connected first, then diagonal
                    for (int k = 0; k < 8; ++k) {
                        const int tx = cx + kDx[kOrder[k]];
                        const int ty = cy + kDy[kOrder[k]];
                        if (tx < 0 || tx >= w || ty < 0 || ty >= h) continue;
                        const int tIdx = ty * w + tx;
                        if (tIdx == prevIdx) continue;
                        if (nodeType[static_cast<std::size_t>(tIdx)] == 1 && !visitedRegular[static_cast<std::size_t>(tIdx)]) {
                            nextReg = tIdx;
                            break;
                        }
                    }
                    if (nextReg < 0) break;
                    prevIdx = curIdx;
                    curIdx = nextReg;
                }

                if (ch.pts.size() >= 2) {
                    ch.thicknessPx = computeMedianThickness(thickSamples);
                    chainsOut.append(ch);
                }
            }
        }
    }

    // Pass 2: trace closed loops composed purely of regular (cn == 2) pixels
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int startIdx = y * w + x;
            if (nodeType[static_cast<std::size_t>(startIdx)] != 1 || visitedRegular[static_cast<std::size_t>(startIdx)]) {
                continue;
            }
            PixelChain ch;
            std::vector<float> thickSamples;
            int curIdx = startIdx;
            int prevIdx = -1;
            static const int kOrder[8] = {0, 2, 4, 6, 1, 3, 5, 7};

            while (true) {
                visitedRegular[static_cast<std::size_t>(curIdx)] = 1;
                const int cx = curIdx % w;
                const int cy = curIdx / w;
                ch.pts.append(QPointF(cx, cy));
                if (static_cast<std::size_t>(curIdx) < thicknessMap.size()) {
                    thickSamples.push_back(thicknessMap[static_cast<std::size_t>(curIdx)]);
                }
                int nextIdx = -1;
                for (int k = 0; k < 8; ++k) {
                    const int dir = kOrder[k];
                    const int tx = cx + kDx[dir];
                    const int ty = cy + kDy[dir];
                    if (tx < 0 || tx >= w || ty < 0 || ty >= h) continue;
                    const int tIdx = ty * w + tx;
                    if (tIdx == prevIdx) continue;
                    if (nodeType[static_cast<std::size_t>(tIdx)] == 1 && !visitedRegular[static_cast<std::size_t>(tIdx)]) {
                        nextIdx = tIdx;
                        break;
                    }
                }
                if (nextIdx >= 0) {
                    prevIdx = curIdx;
                    curIdx = nextIdx;
                } else {
                    break;
                }
            }

            if (ch.pts.size() >= 4) {
                const QPointF d = ch.pts.first() - ch.pts.last();
                if (std::hypot(d.x(), d.y()) <= 2.5) {
                    ch.closed = true;
                }
                ch.thicknessPx = computeMedianThickness(thickSamples);
                chainsOut.append(ch);
            }
        }
    }
}

double pointToSegmentDist(const QPointF &p, const QPointF &a, const QPointF &b)
{
    const double dx = b.x() - a.x();
    const double dy = b.y() - a.y();
    const double len2 = dx * dx + dy * dy;
    if (len2 < 1e-12) return std::hypot(p.x() - a.x(), p.y() - a.y());
    const double t = qBound(0.0, ((p.x() - a.x()) * dx + (p.y() - a.y()) * dy) / len2, 1.0);
    return std::hypot(p.x() - (a.x() + t * dx), p.y() - (a.y() + t * dy));
}

void douglasPeuckerRec(const QList<QPointF> &pts, int i0, int i1, double eps, std::vector<std::uint8_t> &keep)
{
    if (i1 <= i0 + 1) return;
    double maxDist = -1.0;
    int maxIdx = -1;
    const QPointF &a = pts.at(i0);
    const QPointF &b = pts.at(i1);
    for (int i = i0 + 1; i < i1; ++i) {
        const double d = pointToSegmentDist(pts.at(i), a, b);
        if (d > maxDist) {
            maxDist = d;
            maxIdx = i;
        }
    }
    if (maxDist > eps && maxIdx > i0 && maxIdx < i1) {
        keep[static_cast<std::size_t>(maxIdx)] = 1;
        douglasPeuckerRec(pts, i0, maxIdx, eps, keep);
        douglasPeuckerRec(pts, maxIdx, i1, eps, keep);
    }
}

QList<QPointF> simplifyOpenChain(const QList<QPointF> &pts, double eps)
{
    if (pts.size() <= 2) return pts;
    std::vector<std::uint8_t> keep(static_cast<std::size_t>(pts.size()), 0);
    keep.front() = 1;
    keep.back() = 1;
    douglasPeuckerRec(pts, 0, pts.size() - 1, eps, keep);
    QList<QPointF> out;
    out.reserve(pts.size());
    for (int i = 0; i < pts.size(); ++i) {
        if (keep[static_cast<std::size_t>(i)]) out.append(pts.at(i));
    }
    return out;
}

QList<QPointF> simplifyClosedChain(const QList<QPointF> &pts, double eps)
{
    if (pts.size() <= 3) return pts;
    // Find vertex farthest from pts[0], then vertex farthest from that one (picks opposite corners on rectangles!)
    auto farthestFrom = [&](int refIdx) -> int {
        double best = -1.0;
        int bestIdx = refIdx;
        const QPointF &ref = pts.at(refIdx);
        for (int i = 0; i < pts.size(); ++i) {
            const double d = std::hypot(pts.at(i).x() - ref.x(), pts.at(i).y() - ref.y());
            if (d > best) {
                best = d;
                bestIdx = i;
            }
        }
        return bestIdx;
    };
    const int a = farthestFrom(0);
    const int b = farthestFrom(a);
    if (a == b) return simplifyOpenChain(pts, eps);

    // Split into two open arcs a->b and b->a
    QList<QPointF> arc1, arc2;
    const int n = pts.size();
    for (int i = a; ; i = (i + 1) % n) {
        arc1.append(pts.at(i));
        if (i == b) break;
    }
    for (int i = b; ; i = (i + 1) % n) {
        arc2.append(pts.at(i));
        if (i == a) break;
    }
    const QList<QPointF> s1 = simplifyOpenChain(arc1, eps);
    const QList<QPointF> s2 = simplifyOpenChain(arc2, eps);
    QList<QPointF> out = s1;
    for (int i = 1; i + 1 < s2.size(); ++i) {
        out.append(s2.at(i));
    }
    return out;
}

struct FittedCirclePx
{
    bool valid = false;
    QPointF center;
    double radius = 0.0;
    double rmsErr = 0.0;
    double maxErr = 0.0;
};

/// Algebraic Kasa/Pratt initial circle fit followed by Gauss-Newton geometric radial refinement.
/// Works accurately for both full circles and partial circular arcs without small-arc bias.
FittedCirclePx fitCircleKasaPratt(const QList<QPointF> &pts)
{
    FittedCirclePx res;
    const int n = pts.size();
    if (n < 6) return res;

    double mx = 0.0, my = 0.0;
    for (const QPointF &p : pts) {
        mx += p.x();
        my += p.y();
    }
    mx /= n;
    my /= n;

    // Centered Kasa 3x3 normal equations (well-conditioned by mean subtraction)
    double suu = 0.0, suv = 0.0, svv = 0.0;
    double suuu = 0.0, svvv = 0.0, suvv = 0.0, svuu = 0.0;
    for (const QPointF &p : pts) {
        const double u = p.x() - mx;
        const double v = p.y() - my;
        const double u2 = u * u;
        const double v2 = v * v;
        suu += u2;
        suv += u * v;
        svv += v2;
        suuu += u2 * u;
        svvv += v2 * v;
        suvv += u * v2;
        svuu += v * u2;
    }

    const double det = suu * svv - suv * suv;
    if (std::fabs(det) < 1e-9) return res;

    const double rhs1 = 0.5 * (suuu + suvv);
    const double rhs2 = 0.5 * (svvv + svuu);
    double uc = (rhs1 * svv - rhs2 * suv) / det;
    double vc = (suu * rhs2 - suv * rhs1) / det;
    double cx = mx + uc;
    double cy = my + vc;
    double r = std::sqrt(qMax(1e-9, uc * uc + vc * vc + (suu + svv) / n));

    // 6 iterations of damped Gauss-Newton geometric refinement (eliminates Kasa partial-arc bias)
    for (int iter = 0; iter < 6; ++iter) {
        double h00 = 1e-6, h01 = 0.0, h02 = 0.0;
        double h11 = 1e-6, h12 = 0.0, h22 = 1e-6;
        double g0 = 0.0, g1 = 0.0, g2 = 0.0;
        for (const QPointF &p : pts) {
            const double dx = cx - p.x();
            const double dy = cy - p.y();
            const double d = std::hypot(dx, dy);
            if (d < 1e-9) continue;
            const double err = d - r;
            const double j0 = dx / d;
            const double j1 = dy / d;
            const double j2 = -1.0;
            h00 += j0 * j0; h01 += j0 * j1; h02 += j0 * j2;
            h11 += j1 * j1; h12 += j1 * j2;
            h22 += j2 * j2;
            g0 += j0 * err; g1 += j1 * err; g2 += j2 * err;
        }
        // Solve 3x3 symmetric system H * delta = -g
        const double c00 = h11 * h22 - h12 * h12;
        const double c01 = -(h01 * h22 - h12 * h02);
        const double c02 = h01 * h12 - h11 * h02;
        const double c11 = h00 * h22 - h02 * h02;
        const double c12 = -(h00 * h12 - h01 * h02);
        const double c22 = h00 * h11 - h01 * h01;
        const double detH = h00 * c00 + h01 * c01 + h02 * c02;
        if (std::fabs(detH) < 1e-12) break;
        const double dcx = -(c00 * g0 + c01 * g1 + c02 * g2) / detH;
        const double dcy = -(c01 * g0 + c11 * g1 + c12 * g2) / detH;
        const double dr  = -(c02 * g0 + c12 * g1 + c22 * g2) / detH;
        if (!std::isfinite(dcx) || !std::isfinite(dcy) || !std::isfinite(dr)) break;
        if (std::hypot(dcx, dcy) > r * 0.5) break;
        cx += dcx;
        cy += dcy;
        r = qMax(1.0, r + dr);
        if (std::hypot(dcx, dcy) < 1e-4 && std::fabs(dr) < 1e-4) break;
    }

    double sumSq = 0.0;
    double maxE = 0.0;
    for (const QPointF &p : pts) {
        const double e = std::fabs(std::hypot(p.x() - cx, p.y() - cy) - r);
        sumSq += e * e;
        maxE = qMax(maxE, e);
    }
    res.valid = std::isfinite(cx) && std::isfinite(cy) && std::isfinite(r) && r > 0.5;
    res.center = QPointF(cx, cy);
    res.radius = r;
    res.rmsErr = std::sqrt(sumSq / n);
    res.maxErr = maxE;
    return res;
}

double rmsToTwoSegments(const QList<QPointF> &pts)
{
    if (pts.size() < 3) return 0.0;
    const QPointF &a = pts.first();
    const QPointF &b = pts.last();
    double maxD = -1.0;
    int split = 1;
    for (int i = 1; i + 1 < pts.size(); ++i) {
        const double d = pointToSegmentDist(pts.at(i), a, b);
        if (d > maxD) {
            maxD = d;
            split = i;
        }
    }
    double sumSq = 0.0;
    const QPointF &mid = pts.at(split);
    for (int i = 0; i <= split; ++i) {
        const double d = pointToSegmentDist(pts.at(i), a, mid);
        sumSq += d * d;
    }
    for (int i = split + 1; i < pts.size(); ++i) {
        const double d = pointToSegmentDist(pts.at(i), mid, b);
        sumSq += d * d;
    }
    return std::sqrt(sumSq / pts.size());
}

/// Largest distance of the points from their common straight line (total least squares).
double maxLineDeviation(const QList<QPointF> &pts)
{
    QPointF mean;
    for (const QPointF &p : pts) mean += p;
    mean /= qMax<qsizetype>(1, pts.size());
    double xx = 0.0, xy = 0.0, yy = 0.0;
    for (const QPointF &p : pts) {
        const QPointF d = p - mean;
        xx += d.x() * d.x();
        xy += d.x() * d.y();
        yy += d.y() * d.y();
    }
    const double a = 0.5 * std::atan2(2.0 * xy, xx - yy);
    const QPointF n(-std::sin(a), std::cos(a));
    double worst = 0.0;
    for (const QPointF &p : pts) worst = qMax(worst, std::fabs(QPointF::dotProduct(p - mean, n)));
    return worst;
}

/// True if a polygon with few corners explains the chain clearly better than the fitted circle does.
/// A nut, a column or a chamfered plate must not turn into a circle.
bool looksLikePolygon(const QList<QPointF> &pts, bool closed, const FittedCirclePx &fit)
{
    if (fit.rmsErr <= 0.55) return false; // already within the noise of a skeleton
    const double eps = qMax(1.2, fit.radius * 0.02);
    const QList<QPointF> v = closed ? simplifyClosedChain(pts, eps) : simplifyOpenChain(pts, eps);
    if (v.size() < 3 || v.size() > 12) return false;
    double sumSq = 0.0;
    for (const QPointF &p : pts) {
        double best = std::numeric_limits<double>::infinity();
        for (int i = 0; i + (closed ? 0 : 1) < v.size(); ++i) {
            best = qMin(best, pointToSegmentDist(p, v.at(i), v.at((i + 1) % v.size())));
        }
        sumSq += best * best;
    }
    return std::sqrt(sumSq / pts.size()) < 0.6 * fit.rmsErr;
}

/// Skeleton tracing stops at every junction. Puts back together what one stroke of the pen drew: pieces that lie
/// on one straight line or on one circle across a junction. Everything else stays split there.
void joinChainsThroughJunctions(QList<PixelChain> &chains, const QList<QPointF> &nodes, double minCircleRadius, double maxCircleRadius)
{
    std::vector<int> degree(static_cast<std::size_t>(nodes.size()), 0);
    for (const PixelChain &c : std::as_const(chains)) {
        if (c.startNode >= 0) ++degree[static_cast<std::size_t>(c.startNode)];
        if (c.endNode >= 0) ++degree[static_cast<std::size_t>(c.endNode)];
    }
    // Two strokes often cross in a pair of junctions a few pixels apart: treat them as one.
    std::vector<int> parent(static_cast<std::size_t>(nodes.size()));
    for (std::size_t i = 0; i < parent.size(); ++i) parent[i] = static_cast<int>(i);
    auto root = [&](int n) {
        while (parent[static_cast<std::size_t>(n)] != n) {
            n = parent[static_cast<std::size_t>(n)] = parent[static_cast<std::size_t>(parent[static_cast<std::size_t>(n)])];
        }
        return n;
    };
    std::vector<std::uint8_t> dead(static_cast<std::size_t>(chains.size()), 0);
    for (int i = 0; i < chains.size(); ++i) {
        const PixelChain &c = chains.at(i);
        if (c.startNode < 0 || c.endNode < 0) continue;
        const int ds = degree[static_cast<std::size_t>(c.startNode)], de = degree[static_cast<std::size_t>(c.endNode)];
        const double span = std::hypot(c.pts.last().x() - c.pts.first().x(), c.pts.last().y() - c.pts.first().y());
        if (c.startNode != c.endNode && ds >= 3 && de >= 3 && c.pts.size() <= 12 && span <= 2.0 + c.thicknessPx) {
            parent[static_cast<std::size_t>(root(c.startNode))] = root(c.endNode);
            dead[static_cast<std::size_t>(i)] = 1;
        } else if (qMin(ds, de) == 1 && qMax(ds, de) >= 3 && c.pts.size() <= 4) {
            dead[static_cast<std::size_t>(i)] = 1; // whisker left by thinning
        }
    }

    QMap<int, QList<int>> at; // junction -> chains that end there
    for (int i = 0; i < chains.size(); ++i) {
        if (dead[static_cast<std::size_t>(i)]) continue;
        PixelChain &c = chains[i];
        if (c.startNode >= 0) c.startNode = root(c.startNode);
        if (c.endNode >= 0) c.endNode = root(c.endNode);
        if (c.closed) continue;
        if (c.startNode >= 0) at[c.startNode].append(i);
        if (c.endNode >= 0 && c.endNode != c.startNode) at[c.endNode].append(i);
    }

    // Points of a chain without the distorted ones next to the junction, at most 48 of them.
    auto sample = [&](const PixelChain &c, int node, QList<QPointF> &out) {
        const double skip = 1.5 + 0.5 * c.thicknessPx;
        const qsizetype step = qMax<qsizetype>(1, c.pts.size() / 48);
        const qsizetype before = out.size();
        for (qsizetype i = 0; i < c.pts.size(); i += step) {
            const QPointF d = c.pts.at(i) - nodes.at(node);
            if (std::hypot(d.x(), d.y()) > skip) out.append(c.pts.at(i));
        }
        return out.size() - before;
    };
    // 0 = perfect, 1 = the limit; anything above means "two different strokes".
    auto mismatch = [&](const PixelChain &a, const PixelChain *b, int node) {
        QList<QPointF> pts;
        const qsizetype na = sample(a, node, pts);
        if (na < 3 || (b && sample(*b, node, pts) < 3)) return 2.0;
        if (b && qMin(a.pts.size(), b->pts.size()) >= 10) {
            const double hi = qMax(a.thicknessPx, b->thicknessPx);
            if (std::fabs(a.thicknessPx - b->thicknessPx) > qMax(1.5, 0.35 * hi)) return 2.0;
        }
        double best = 2.0;
        const double bend = maxLineDeviation(pts);
        if (b) {
            // Both pieces must leave the junction in opposite directions.
            QPointF da, db;
            for (qsizetype i = 0; i < pts.size(); ++i) {
                const QPointF d = pts.at(i) - nodes.at(node);
                (i < na ? da : db) += d / qMax(1e-6, std::hypot(d.x(), d.y()));
            }
            if (QPointF::dotProduct(da, db) < 0.0) best = bend / 1.2;
        }
        if (bend >= 2.0) {
            const FittedCirclePx fit = fitCircleKasaPratt(pts);
            if (fit.valid && fit.radius >= minCircleRadius && fit.radius <= maxCircleRadius) {
                best = qMin(best, qMax(fit.maxErr / qMax(1.3, fit.radius * 0.02), fit.rmsErr / qMax(0.7, fit.radius * 0.01)));
            }
        }
        return best;
    };
    auto turn = [](PixelChain &c) {
        std::reverse(c.pts.begin(), c.pts.end());
        std::swap(c.startNode, c.endNode);
    };
    // Appends chain j to chain i across the node.
    auto join = [&](int i, int j, int node) {
        PixelChain &a = chains[i];
        PixelChain &b = chains[j];
        if (a.endNode != node) turn(a);
        if (b.startNode != node) turn(b);
        const double na = a.pts.size(), nb = b.pts.size();
        a.thicknessPx = (a.thicknessPx * na + b.thicknessPx * nb) / (na + nb);
        a.pts.append(b.pts);
        a.endNode = b.endNode;
        dead[static_cast<std::size_t>(j)] = 1;
        at[node].removeAll(j);
        if (a.startNode != node) at[node].removeAll(i);
        if (a.endNode >= 0 && a.endNode != node) {
            QList<int> &far = at[a.endNode];
            far.removeAll(j);
            if (!far.contains(i)) far.append(i);
        }
    };

    const QList<int> order = at.keys();
    for (const int node : order) {
        const bool corner = at.value(node).size() == 2;
        while (!AiToolCancellation::isCancelled()) {
            const QList<int> ends = at.value(node);
            if (ends.size() > 12) break; // a blot, not a crossing
            int bi = -1, bj = -1;
            double best = 1.0;
            for (int x = 0; x < ends.size(); ++x) {
                const PixelChain &a = chains.at(ends.at(x));
                if (a.startNode == a.endNode) {
                    const double m = a.pts.size() >= 14 ? mismatch(a, nullptr, node) : 2.0;
                    if (m < best) { best = m; bi = bj = ends.at(x); }
                    continue;
                }
                for (int y = x + 1; y < ends.size(); ++y) {
                    const PixelChain &b = chains.at(ends.at(y));
                    if (b.startNode == b.endNode) continue;
                    const double m = mismatch(a, &b, node);
                    if (m < best) { best = m; bi = ends.at(x); bj = ends.at(y); }
                }
            }
            if (bi < 0) break;
            if (bi == bj) {
                chains[bi].closed = true;
                at[node].removeAll(bi);
            } else {
                join(bi, bj, node);
            }
        }
        const QList<int> rest = at.value(node);
        for (const int i : rest) {
            if (chains.at(i).startNode == chains.at(i).endNode) chains[i].closed = chains.at(i).pts.size() >= 8;
        }
        // Only two strokes meet here: a corner, not a junction.
        if (corner && rest.size() == 2 && !chains.at(rest.at(0)).closed && !chains.at(rest.at(1)).closed) {
            join(rest.at(0), rest.at(1), node);
            PixelChain &c = chains[rest.at(0)];
            if (c.startNode == c.endNode) c.closed = c.pts.size() >= 8;
        }
    }

    QList<PixelChain> out;
    out.reserve(chains.size());
    for (int i = 0; i < chains.size(); ++i) {
        if (!dead[static_cast<std::size_t>(i)]) out.append(std::move(chains[i]));
    }
    chains = std::move(out);
}

double normAngleDeg360(double deg)
{
    double a = std::fmod(deg, 360.0);
    if (a < 0.0) a += 360.0;
    if (a >= 360.0 - 1e-9) a = 0.0;
    return a;
}

struct SegPx
{
    QPointF p1;
    QPointF p2;
    double thicknessPx = 1.0;
    bool dashed = false;
    bool consumed = false;

    double length() const { return std::hypot(p2.x() - p1.x(), p2.y() - p1.y()); }
    double angleDeg180() const
    {
        double a = qRadiansToDegrees(std::atan2(p2.y() - p1.y(), p2.x() - p1.x()));
        if (a < 0.0) a += 180.0;
        if (a >= 180.0 - 1e-9) a = 0.0;
        return a;
    }
};

double angleDiff180(double a, double b)
{
    double d = std::fabs(a - b);
    if (d > 90.0) d = 180.0 - d;
    return d;
}

/// Squares up lines that are off an axis only by scanning noise: an end may move by `maxShiftPx` at most.
/// A drain laid at 1-3 % keeps its slope.
void regularizeSegmentAngles(QList<SegPx> &segs, bool include30_45_60, double tolDeg, double maxShiftPx)
{
    QList<double> targets{0.0, 90.0};
    if (include30_45_60) {
        targets << 30.0 << 45.0 << 60.0 << 120.0 << 135.0 << 150.0;
    }
    // What deskewing left over, common to the whole sheet (length-weighted median of small deviations from the axes).
    QList<QPair<double, double>> small;
    double weight = 0.0;
    for (const SegPx &s : std::as_const(segs)) {
        const double a = std::remainder(s.angleDeg180(), 90.0);
        if (std::fabs(a) > 0.3) continue;
        small.append({a, s.length()});
        weight += s.length();
    }
    std::sort(small.begin(), small.end());
    double residual = 0.0, seen = 0.0;
    for (const auto &e : std::as_const(small)) {
        seen += e.second;
        if (seen >= 0.5 * weight) { residual = qBound(-0.15, e.first, 0.15); break; }
    }
    for (SegPx &s : segs) {
        const double len = s.length();
        if (len < 1e-6) continue;
        const double ang = s.angleDeg180();
        double bestTarget = -1.0;
        double bestDiff = tolDeg + 1.0;
        for (double t : targets) {
            const double d = angleDiff180(ang, t);
            const double shift = 0.5 * len * std::sin(qDegreesToRadians(d));
            const bool sheetSkew = std::fabs(std::remainder(ang - t - residual, 180.0)) <= 0.08;
            if (d <= tolDeg && d < bestDiff && (shift <= maxShiftPx || sheetSkew)) {
                bestDiff = d;
                bestTarget = t;
            }
        }
        if (bestTarget >= 0.0) {
            const QPointF mid = 0.5 * (s.p1 + s.p2);
            const double rad = qDegreesToRadians(bestTarget);
            const QPointF dir(std::cos(rad), std::sin(rad));
            // Preserve original endpoint ordering
            const double proj = (s.p2.x() - s.p1.x()) * dir.x() + (s.p2.y() - s.p1.y()) * dir.y();
            const double sign = (proj >= 0.0) ? 1.0 : -1.0;
            const QPointF half = dir * (0.5 * len * sign);
            s.p1 = mid - half;
            s.p2 = mid + half;
        }
    }
}

/// Merges collinear broken segments across scan micro-gaps and detects regular dashed/centerline chains.
QList<SegPx> mergeCollinearAndDetectDashed(QList<SegPx> segs,
                                           double maxGapPx,
                                           double angleTolDeg,
                                           int &dashedChainsOut)
{
    dashedChainsOut = 0;
    if (segs.size() <= 1) return segs;

    // Sort longest first so dominant lines seed collinear clusters cleanly
    std::sort(segs.begin(), segs.end(), [](const SegPx &a, const SegPx &b) {
        return a.length() > b.length();
    });

    const double dashedSearchGap = qMax(maxGapPx * 2.5, 28.0);
    QList<SegPx> merged;

    for (int i = 0; i < segs.size(); ++i) {
        if (segs[i].consumed) continue;
        segs[i].consumed = true;

        // Collect all segments collinear with segs[i]. One dash gives its angle only to a degree or so, which
        // misses the far dashes of a long sloping line: the direction is refined on the run found so far.
        QPointF origin = 0.5 * (segs[i].p1 + segs[i].p2);
        const double refAngle = segs[i].angleDeg180();
        QPointF dir(std::cos(qDegreesToRadians(refAngle)), std::sin(qDegreesToRadians(refAngle)));
        QPointF nrm(-dir.y(), dir.x());
        auto off = [&](const QPointF &p) { return QPointF::dotProduct(p - origin, nrm); };
        auto along = [&](const QPointF &p) { return QPointF::dotProduct(p - origin, dir); };

        QList<int> candidates;
        for (int j = i + 1; j < segs.size(); ++j) {
            if (segs[j].consumed) continue;
            const double noiseDeg = qRadiansToDegrees(1.5 / qMax(8.0, segs[j].length()));
            if (angleDiff180(segs[j].angleDeg180(), refAngle) > qMax(angleTolDeg, noiseDeg)) continue;
            const double mid = QPointF::dotProduct(0.5 * (segs[j].p1 + segs[j].p2) - origin, dir);
            if (std::fabs(off(segs[j].p1)) <= 6.0 + 0.05 * std::fabs(mid) + segs[j].thicknessPx) candidates.append(j);
        }
        QList<int> group{i};
        for (int round = 0; round < 12; ++round) {
            QList<int> next{i};
            for (const int j : std::as_const(candidates)) {
                const double maxPerp = qMax(2.5, 0.7 * qMax(segs[i].thicknessPx, segs[j].thicknessPx));
                if (std::fabs(off(segs[j].p1)) <= maxPerp && std::fabs(off(segs[j].p2)) <= maxPerp) next.append(j);
            }
            if (round > 0 && next == group) break;
            group = next;
            // The unbroken run around the seed
            double t0 = -0.5 * segs[i].length(), t1 = -t0;
            QList<int> run{i};
            for (bool grown = true; grown;) {
                grown = false;
                for (const int j : std::as_const(group)) {
                    if (run.contains(j)) continue;
                    const double a = qMin(along(segs[j].p1), along(segs[j].p2)), b = qMax(along(segs[j].p1), along(segs[j].p2));
                    if (a > t1 + dashedSearchGap || b < t0 - dashedSearchGap) continue;
                    t0 = qMin(t0, a);
                    t1 = qMax(t1, b);
                    run.append(j);
                    grown = true;
                }
            }
            if (run.size() == 1) break;
            QPointF mean;
            double w = 0.0;
            for (const int j : std::as_const(run)) {
                const double l = segs[j].length();
                mean += 0.5 * l * (segs[j].p1 + segs[j].p2);
                w += l;
            }
            mean /= qMax(1e-9, w);
            double xx = 0.0, xy = 0.0, yy = 0.0;
            for (const int j : std::as_const(run)) {
                for (const QPointF &p : {segs[j].p1, segs[j].p2}) {
                    const QPointF d = p - mean;
                    const double l = segs[j].length();
                    xx += l * d.x() * d.x();
                    xy += l * d.x() * d.y();
                    yy += l * d.y() * d.y();
                }
            }
            const double a = 0.5 * std::atan2(2.0 * xy, xx - yy);
            QPointF fitted(std::cos(a), std::sin(a));
            if (QPointF::dotProduct(fitted, dir) < 0.0) fitted = -fitted;
            dir = fitted;
            nrm = QPointF(-dir.y(), dir.x());
            origin = mean;
        }

        if (group.size() == 1) {
            merged.append(segs[i]);
            continue;
        }

        struct Span {
            int idx;
            double t0;
            double t1;
            double thick;
            double perpOffset;
        };
        QList<Span> spans;
        spans.reserve(group.size());
        for (int idx : group) {
            const SegPx &s = segs.at(idx);
            const double ta = (s.p1.x() - origin.x()) * dir.x() + (s.p1.y() - origin.y()) * dir.y();
            const double tb = (s.p2.x() - origin.x()) * dir.x() + (s.p2.y() - origin.y()) * dir.y();
            const QPointF mid = 0.5 * (s.p1 + s.p2);
            const double po = (mid.x() - origin.x()) * nrm.x() + (mid.y() - origin.y()) * nrm.y();
            spans.append(Span{idx, qMin(ta, tb), qMax(ta, tb), s.thicknessPx, po});
        }
        std::sort(spans.begin(), spans.end(), [](const Span &a, const Span &b) {
            return a.t0 < b.t0;
        });

        // Partition sorted spans into runs connected by gaps <= dashedSearchGap
        int runStart = 0;
        while (runStart < spans.size()) {
            int runEnd = runStart;
            double maxEndT = spans[runStart].t1;
            while (runEnd + 1 < spans.size() && (spans[runEnd + 1].t0 - maxEndT) <= dashedSearchGap) {
                ++runEnd;
                maxEndT = qMax(maxEndT, spans[runEnd].t1);
            }

            const int runLen = runEnd - runStart + 1;
            // Check if this run is a regular dashed / centerline chain (>= 3 separated dashes)
            bool isDashedChain = false;
            if (runLen >= 3) {
                QList<double> gaps;
                QList<double> lens;
                for (int k = runStart; k <= runEnd; ++k) {
                    lens.append(spans[k].t1 - spans[k].t0);
                    if (k > runStart) {
                        gaps.append(spans[k].t0 - spans[k - 1].t1);
                    }
                }
                int positiveGaps = 0;
                double gapSum = 0.0;
                double maxDash = 0.0;
                for (double g : gaps) {
                    if (g >= 2.5 && g <= dashedSearchGap) {
                        ++positiveGaps;
                        gapSum += g;
                    }
                }
                for (double l : lens) maxDash = qMax(maxDash, l);

                if (positiveGaps == gaps.size() && positiveGaps >= 2 && maxDash <= 65.0) {
                    const double meanGap = gapSum / positiveGaps;
                    double gapVar = 0.0;
                    for (double g : gaps) {
                        const double d = g - meanGap;
                        gapVar += d * d;
                    }
                    const double gapCv = std::sqrt(gapVar / positiveGaps) / qMax(1.0, meanGap);
                    if (gapCv <= 0.45) {
                        isDashedChain = true;
                    }
                }
            }

            if (isDashedChain) {
                double wSum = 0.0, perpSum = 0.0, thickSum = 0.0;
                double tMin = spans[runStart].t0;
                double tMax = spans[runStart].t1;
                for (int k = runStart; k <= runEnd; ++k) {
                    segs[spans[k].idx].consumed = true;
                    const double w = qMax(1.0, spans[k].t1 - spans[k].t0);
                    wSum += w;
                    perpSum += spans[k].perpOffset * w;
                    thickSum += spans[k].thick * w;
                    tMin = qMin(tMin, spans[k].t0);
                    tMax = qMax(tMax, spans[k].t1);
                }
                const double avgPerp = perpSum / wSum;
                SegPx out;
                out.p1 = origin + dir * tMin + nrm * avgPerp;
                out.p2 = origin + dir * tMax + nrm * avgPerp;
                out.thicknessPx = thickSum / wSum;
                out.dashed = true;
                merged.append(out);
                ++dashedChainsOut;
            } else {
                // Merge only micro-gaps <= maxGapPx into solid segments
                int s0 = runStart;
                while (s0 <= runEnd) {
                    int s1 = s0;
                    double curMaxT = spans[s0].t1;
                    while (s1 + 1 <= runEnd && (spans[s1 + 1].t0 - curMaxT) <= maxGapPx) {
                        ++s1;
                        curMaxT = qMax(curMaxT, spans[s1].t1);
                    }
                    double wSum = 0.0, perpSum = 0.0, thickSum = 0.0;
                    double tMin = spans[s0].t0;
                    double tMax = spans[s0].t1;
                    for (int k = s0; k <= s1; ++k) {
                        segs[spans[k].idx].consumed = true;
                        const double w = qMax(1.0, spans[k].t1 - spans[k].t0);
                        wSum += w;
                        perpSum += spans[k].perpOffset * w;
                        thickSum += spans[k].thick * w;
                        tMin = qMin(tMin, spans[k].t0);
                        tMax = qMax(tMax, spans[k].t1);
                    }
                    const double avgPerp = perpSum / wSum;
                    SegPx out;
                    out.p1 = origin + dir * tMin + nrm * avgPerp;
                    out.p2 = origin + dir * tMax + nrm * avgPerp;
                    out.thicknessPx = thickSum / wSum;
                    out.dashed = false;
                    merged.append(out);
                    s0 = s1 + 1;
                }
            }
            runStart = runEnd + 1;
        }
    }

    return merged;
}

/// Snaps corner intersections and T-junctions between segments within snapDistPx.
void snapCornersAndTJunctions(QList<SegPx> &segs, double snapDistPx)
{
    if (segs.size() < 2 || snapDistPx <= 0.0) return;

    auto lineIntersection = [](const QPointF &a1, const QPointF &a2,
                               const QPointF &b1, const QPointF &b2,
                               QPointF &outPt) -> bool {
        const double x1 = a1.x(), y1 = a1.y(), x2 = a2.x(), y2 = a2.y();
        const double x3 = b1.x(), y3 = b1.y(), x4 = b2.x(), y4 = b2.y();
        const double den = (x1 - x2) * (y3 - y4) - (y1 - y2) * (x3 - x4);
        if (std::fabs(den) < 1e-6) return false;
        const double px = ((x1 * y2 - y1 * x2) * (x3 - x4) - (x1 - x2) * (x3 * y4 - y3 * x4)) / den;
        const double py = ((x1 * y2 - y1 * x2) * (y3 - y4) - (y1 - y2) * (x3 * y4 - y3 * x4)) / den;
        outPt = QPointF(px, py);
        return std::isfinite(px) && std::isfinite(py);
    };

    // Pass 1: exact L-corner intersection snapping between non-parallel endpoints
    for (int i = 0; i < segs.size(); ++i) {
        for (int j = i + 1; j < segs.size(); ++j) {
            if (angleDiff180(segs[i].angleDeg180(), segs[j].angleDeg180()) < 15.0) continue;
            QPointF inter;
            if (!lineIntersection(segs[i].p1, segs[i].p2, segs[j].p1, segs[j].p2, inter)) continue;

            const double di1 = std::hypot(segs[i].p1.x() - inter.x(), segs[i].p1.y() - inter.y());
            const double di2 = std::hypot(segs[i].p2.x() - inter.x(), segs[i].p2.y() - inter.y());
            const double dj1 = std::hypot(segs[j].p1.x() - inter.x(), segs[j].p1.y() - inter.y());
            const double dj2 = std::hypot(segs[j].p2.x() - inter.x(), segs[j].p2.y() - inter.y());
            const double bestI = qMin(di1, di2);
            const double bestJ = qMin(dj1, dj2);

            if (bestI <= snapDistPx && bestJ <= snapDistPx) {
                if (di1 <= di2) segs[i].p1 = inter;
                else segs[i].p2 = inter;
                if (dj1 <= dj2) segs[j].p1 = inter;
                else segs[j].p2 = inter;
            }
        }
    }

    // Pass 2: T-junction endpoint snapping onto interior of another segment
    for (int i = 0; i < segs.size(); ++i) {
        auto snapEndpoint = [&](QPointF &ep) {
            double bestDist = snapDistPx + 1.0;
            QPointF bestProj = ep;
            for (int j = 0; j < segs.size(); ++j) {
                if (i == j) continue;
                if (angleDiff180(segs[i].angleDeg180(), segs[j].angleDeg180()) < 15.0) continue;
                const QPointF &a = segs[j].p1;
                const QPointF &b = segs[j].p2;
                const double dx = b.x() - a.x();
                const double dy = b.y() - a.y();
                const double len2 = dx * dx + dy * dy;
                if (len2 < 1e-6) continue;
                const double t = ((ep.x() - a.x()) * dx + (ep.y() - a.y()) * dy) / len2;
                if (t < 0.0 || t > 1.0) continue;
                const QPointF proj(a.x() + t * dx, a.y() + t * dy);
                const double d = std::hypot(ep.x() - proj.x(), ep.y() - proj.y());
                if (d > 1e-4 && d <= snapDistPx && d < bestDist) {
                    bestDist = d;
                    bestProj = proj;
                }
            }
            if (bestDist <= snapDistPx) {
                ep = bestProj;
            }
        };
        snapEndpoint(segs[i].p1);
        snapEndpoint(segs[i].p2);
    }
}

struct ArcCandidatePx
{
    QPointF center;
    double radius = 0.0;
    double startDegYUp = 0.0;
    double endDegYUp = 0.0;
    double rmsErr = 0.0;
    double thicknessPx = 1.0;
    bool consumed = false;
};

// ── DXF AC1021 (UTF-8) Writer ───────────────────────────────────────────────

QByteArray dxfNum(double v)
{
    if (std::fabs(v) < 5e-9) v = 0.0;
    return QByteArray::number(v, 'f', 6);
}

QByteArray dxfCleanString(const QString &s)
{
    QString clean;
    clean.reserve(s.size());
    for (const QChar ch : s) {
        if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) clean += QLatin1Char(' ');
        else if (ch.unicode() >= 32 && ch.unicode() != 127) clean += ch;
    }
    return clean.toUtf8();
}

int dxfLineweightCode(double mm)
{
    static const int codes[] = {0, 5, 9, 13, 15, 18, 20, 25, 30, 35, 40, 50, 53, 60, 70, 80, 90, 100, 106, 120, 140, 158, 200, 211};
    int best = 25;
    for (int c : codes) {
        if (std::fabs(c - mm * 100.0) < std::fabs(best - mm * 100.0)) best = c;
    }
    return best;
}

int layerColorAci(const QString &layer)
{
    if (layer == QLatin1String("SCAN_THICK")) return 7;
    if (layer == QLatin1String("SCAN_THIN")) return 8;
    if (layer == QLatin1String("SCAN_DASHED")) return 1;
    if (layer == QLatin1String("SCAN_CIRCLES")) return 5;
    if (layer == QLatin1String("SCAN_TEXT")) return 3;
    return 7;
}

class ScanDxfWriter
{
public:
    QByteArray write(const AiRasterVectorizeResult &res)
    {
        QStringList layers{
            QStringLiteral("0"),
            QStringLiteral("SCAN_THICK"),
            QStringLiteral("SCAN_THIN"),
            QStringLiteral("SCAN_DASHED"),
            QStringLiteral("SCAN_CIRCLES"),
            QStringLiteral("SCAN_TEXT")
        };
        QSet<QString> seen(layers.begin(), layers.end());
        auto ensureLayer = [&](const QString &l) {
            if (!l.isEmpty() && !seen.contains(l)) {
                seen.insert(l);
                layers.append(l);
            }
        };
        for (const auto &l : res.lines) ensureLayer(l.layer);
        for (const auto &pl : res.polylines) ensureLayer(pl.layer);
        for (const auto &c : res.circles) ensureLayer(c.layer);
        for (const auto &a : res.arcs) ensureLayer(a.layer);
        for (const auto &t : res.texts) ensureLayer(t.layer);

        const QRectF ext = res.modelExtentsMm.isValid() ? res.modelExtentsMm : QRectF(0.0, 0.0, 100.0, 100.0);

        g(0, "SECTION"); g(2, "HEADER");
        g(9, "$ACADVER"); g(1, "AC1021"); // AutoCAD 2007 UTF-8
        g(9, "$DWGCODEPAGE"); g(3, "ANSI_1252");
        g(9, "$INSBASE"); pt(10, QPointF(0.0, 0.0));
        g(9, "$EXTMIN"); pt(10, QPointF(ext.left(), ext.top()));
        g(9, "$EXTMAX"); pt(10, QPointF(ext.right(), ext.bottom()));
        g(9, "$INSUNITS"); g(70, "4");    // Millimetres
        g(9, "$MEASUREMENT"); g(70, "1"); // Metric
        g(9, "$LTSCALE"); g(40, dxfNum(qMax(1.0, res.drawingScale)));
        g(9, "$HANDSEED"); g(5, "FFFFFFF");
        g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "CLASSES"); g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "TABLES");
        table("VPORT", "8", 1);
        record("VPORT", "8", "AcDbViewportTableRecord", "*Active");
        g(70, "0"); g(10, "0.0"); g(20, "0.0"); g(11, "1.0"); g(21, "1.0");
        g(12, dxfNum(ext.center().x())); g(22, dxfNum(ext.center().y()));
        g(13, "0.0"); g(23, "0.0"); g(14, "10.0"); g(24, "10.0"); g(15, "10.0"); g(25, "10.0");
        g(16, "0.0"); g(26, "0.0"); g(36, "1.0"); g(17, "0.0"); g(27, "0.0"); g(37, "0.0");
        g(40, dxfNum(qMax(1.0, ext.height() * 1.1))); g(41, "1.5"); g(42, "50.0");
        g(43, "0.0"); g(44, "0.0"); g(50, "0.0"); g(51, "0.0");
        g(71, "0"); g(72, "100"); g(73, "1"); g(74, "3"); g(75, "0"); g(76, "0"); g(77, "0"); g(78, "0");
        g(0, "ENDTAB");

        table("LTYPE", "5", 4);
        for (const char *n : {"ByBlock", "ByLayer", "Continuous"}) {
            record("LTYPE", "5", "AcDbLinetypeTableRecord", n);
            g(70, "0"); g(3, ""); g(72, "65"); g(73, "0"); g(40, "0.0");
        }
        record("LTYPE", "5", "AcDbLinetypeTableRecord", "DASHED");
        g(70, "0"); g(3, "Dashed __ __ __"); g(72, "65"); g(73, "2"); g(40, "4.5");
        g(49, "3.0"); g(74, "0"); g(49, "-1.5"); g(74, "0");
        g(0, "ENDTAB");

        table("LAYER", "2", layers.size());
        for (const QString &l : layers) {
            record("LAYER", "2", "AcDbLayerTableRecord", dxfCleanString(l));
            g(70, "0");
            g(62, QByteArray::number(layerColorAci(l)));
            g(6, l == QLatin1String("SCAN_DASHED") ? "DASHED" : "Continuous");
            g(370, "-3");
            g(390, "F");
        }
        g(0, "ENDTAB");

        table("STYLE", "3", 1);
        record("STYLE", "3", "AcDbTextStyleTableRecord", "Standard");
        g(70, "0"); g(40, "0.0"); g(41, "1.0"); g(50, "0.0"); g(71, "0"); g(42, "2.5"); g(3, "arial.ttf"); g(4, "");
        g(0, "ENDTAB");

        table("VIEW", "6", 0); g(0, "ENDTAB");
        table("UCS", "7", 0); g(0, "ENDTAB");

        table("APPID", "9", 1);
        record("APPID", "9", "AcDbRegAppTableRecord", "ACAD");
        g(70, "0");
        g(0, "ENDTAB");

        g(0, "TABLE"); g(2, "DIMSTYLE"); g(5, "A"); g(330, "0"); g(100, "AcDbSymbolTable"); g(70, "0"); g(100, "AcDbDimStyleTable");
        g(0, "ENDTAB");

        table("BLOCK_RECORD", "1", 2);
        blockRecord("1F", "*Model_Space");
        blockRecord("1B", "*Paper_Space");
        g(0, "ENDTAB");
        g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "BLOCKS");
        block("1F", "*Model_Space", false);
        block("1B", "*Paper_Space", true);
        g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "ENTITIES");
        for (const auto &l : res.lines) writeLine(l);
        for (const auto &pl : res.polylines) writePolyline(pl);
        for (const auto &c : res.circles) writeCircle(c);
        for (const auto &a : res.arcs) writeArc(a);
        for (const auto &t : res.texts) writeText(t);
        g(0, "ENDSEC");

        g(0, "SECTION"); g(2, "OBJECTS");
        g(0, "DICTIONARY"); g(5, "C"); g(330, "0"); g(100, "AcDbDictionary"); g(281, "1");
        g(3, "ACAD_GROUP"); g(350, "D"); g(3, "ACAD_PLOTSTYLENAME"); g(350, "E");
        g(0, "DICTIONARY"); g(5, "D"); g(330, "C"); g(100, "AcDbDictionary"); g(281, "1");
        g(0, "ACDBDICTIONARYWDFLT"); g(5, "E"); g(330, "C"); g(100, "AcDbDictionary"); g(281, "1");
        g(3, "Normal"); g(350, "F"); g(100, "AcDbDictionaryWithDefault"); g(340, "F");
        g(0, "ACDBPLACEHOLDER"); g(5, "F"); g(330, "E");
        g(0, "ENDSEC");
        g(0, "EOF");
        return out;
    }

private:
    void g(int code, const QByteArray &v)
    {
        out += QByteArray::number(code).rightJustified(3, ' ') + "\r\n" + v + "\r\n";
    }
    void pt(int code, const QPointF &p)
    {
        g(code, dxfNum(p.x()));
        g(code + 10, dxfNum(p.y()));
        g(code + 20, "0.0");
    }
    QByteArray handle() { return QByteArray::number(nextHandle++, 16).toUpper(); }
    void table(const char *name, const char *h, qsizetype count)
    {
        g(0, "TABLE"); g(2, name); g(5, h); g(330, "0"); g(100, "AcDbSymbolTable"); g(70, QByteArray::number(count));
    }
    void record(const char *type, const char *owner, const char *sub, const QByteArray &name)
    {
        g(0, type); g(5, handle()); g(330, owner); g(100, "AcDbSymbolTableRecord"); g(100, sub); g(2, name);
    }
    void blockRecord(const char *h, const char *name)
    {
        g(0, "BLOCK_RECORD"); g(5, h); g(330, "1"); g(100, "AcDbSymbolTableRecord"); g(100, "AcDbBlockTableRecord"); g(2, name); g(340, "0");
    }
    void block(const char *owner, const char *name, bool paper)
    {
        g(0, "BLOCK"); g(5, handle()); g(330, owner); g(100, "AcDbEntity");
        if (paper) g(67, "1");
        g(8, "0"); g(100, "AcDbBlockBegin"); g(2, name); g(70, "0"); g(10, "0.0"); g(20, "0.0"); g(30, "0.0"); g(3, name); g(1, "");
        g(0, "ENDBLK"); g(5, handle()); g(330, owner); g(100, "AcDbEntity");
        if (paper) g(67, "1");
        g(8, "0"); g(100, "AcDbBlockEnd");
    }
    void entityHead(const char *type, const QString &layer, bool dashed, double lwMm, bool includeLw = true)
    {
        g(0, type); g(5, handle()); g(330, "1F"); g(100, "AcDbEntity");
        g(8, dxfCleanString(layer.isEmpty() ? QStringLiteral("0") : layer));
        if (dashed) g(6, "DASHED");
        g(62, QByteArray::number(layerColorAci(layer)));
        if (includeLw) g(370, QByteArray::number(dxfLineweightCode(lwMm)));
    }
    void writeLine(const AiRasterCadLine &l)
    {
        entityHead("LINE", l.layer, l.dashed, l.lineWeightMm);
        g(100, "AcDbLine");
        pt(10, l.p1);
        pt(11, l.p2);
    }
    void writePolyline(const AiRasterCadPolyline &pl)
    {
        if (pl.points.size() < 2) return;
        entityHead("LWPOLYLINE", pl.layer, false, pl.lineWeightMm);
        g(100, "AcDbPolyline");
        g(90, QByteArray::number(pl.points.size()));
        g(70, pl.closed ? "1" : "0");
        for (const QPointF &p : pl.points) {
            g(10, dxfNum(p.x()));
            g(20, dxfNum(p.y()));
        }
    }
    void writeCircle(const AiRasterCadCircle &c)
    {
        entityHead("CIRCLE", c.layer, false, c.lineWeightMm);
        g(100, "AcDbCircle");
        pt(10, c.center);
        g(40, dxfNum(c.radius));
    }
    void writeArc(const AiRasterCadArc &a)
    {
        entityHead("ARC", a.layer, false, a.lineWeightMm);
        g(100, "AcDbCircle");
        pt(10, a.center);
        g(40, dxfNum(a.radius));
        g(100, "AcDbArc");
        g(50, dxfNum(a.startAngleDeg));
        g(51, dxfNum(a.endAngleDeg));
    }
    void writeText(const AiRasterCadText &t)
    {
        if (t.isMtext) {
            entityHead("MTEXT", t.layer, false, 0.25, false);
            g(100, "AcDbMText");
            pt(10, t.position);
            g(40, dxfNum(qMax(0.1, t.heightMm)));
            g(41, dxfNum(qMax(1.0, t.boxWidthMm)));
            g(71, "7"); // bottom-left
            g(72, "1"); // left-to-right
            g(1, dxfCleanString(t.text));
            g(7, "Standard");
            g(50, dxfNum(t.rotationDeg));
        } else {
            entityHead("TEXT", t.layer, false, 0.25, false);
            g(100, "AcDbText");
            pt(10, t.position);
            g(40, dxfNum(qMax(0.1, t.heightMm)));
            g(1, dxfCleanString(t.text));
            g(50, dxfNum(t.rotationDeg));
            g(7, "Standard");
            g(100, "AcDbText");
        }
    }

    QByteArray out;
    quint32 nextHandle = 0x100;
};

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

    sauvolaBinarize(workGray, options.sauvolaWindow, options.sauvolaK, out.binaryMask, out.foregroundPixelsRaw);
    out.width = workGray.width();
    out.height = workGray.height();

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }

    if (options.enableSpeckleRemoval && options.maxSpeckleAreaPx > 0) {
        out.specklesRemoved = removeSpeckles(out.binaryMask, out.width, out.height, options.maxSpeckleAreaPx);
    }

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
            const QSize sheet = workGray.size();
            workGray = rotateGrayscaleWhiteBg(workGray, -skewDeg);
            out.deskewMarginPx = QPointF((workGray.width() - sheet.width()) / 2.0, (workGray.height() - sheet.height()) / 2.0);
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

    computeThicknessMapPx(out.binaryMask, out.width, out.height, out.thicknessMapPx);

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }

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

    const double mmPerPx = (options.referenceSpanPx > 0.0 && options.referenceLengthMm > 0.0)
        ? (options.referenceLengthMm / (options.referenceSpanPx * prep.scaleFactorFromInput))
        : ((kMmPerInch / prep.effectiveDpi) * options.drawingScale);
    out.mmPerPixel = mmPerPx;

    auto pxToMm = [&](const QPointF &p) -> QPointF {
        // The origin is the corner of the sheet, not of the larger picture made by deskewing.
        return QPointF((p.x() - prep.deskewMarginPx.x()) * mmPerPx, (prep.height - prep.deskewMarginPx.y() - p.y()) * mmPerPx);
    };

    // 1. Trace 1-px skeleton into open chains and closed loops
    const double maxCircleR = qMax(prep.width, prep.height) * 1.25;
    QList<PixelChain> chains;
    QList<QPointF> junctions;
    traceSkeletonChains(prep.skeletonMask, prep.thicknessMapPx, prep.width, prep.height, chains, junctions);
    joinChainsThroughJunctions(chains, junctions, options.minCircleRadiusPx, maxCircleR);

    if (AiToolCancellation::isCancelled()) {
        out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
        return false;
    }

    QList<SegPx> rawSegments;
    QList<QPair<QList<QPointF>, double>> freeformPolylines; // (px pts, thicknessPx)
    QList<ArcCandidatePx> arcCandidates;
    struct CirclePx {
        QPointF center;
        double radius;
        double rmsErr;
        double thicknessPx;
    };
    QList<CirclePx> circleCandidates;

    // 2. Classify each chain: CIRCLE, ARC, LINE segments, or freeform LWPOLYLINE
    for (const PixelChain &ch : chains) {
        if (AiToolCancellation::isCancelled()) {
            out.error = QStringLiteral("Векторизация растрового скана остановлена пользователем.");
            return false;
        }
        if (ch.pts.size() < 2) continue;

        bool matchedCurve = false;
        if (options.detectCirclesAndArcs && ch.pts.size() >= 14) {
            if (ch.closed) {
                const FittedCirclePx fit = fitCircleKasaPratt(ch.pts);
                if (fit.valid && fit.radius >= options.minCircleRadiusPx && fit.radius <= maxCircleR) {
                    const double rmsRatio = fit.rmsErr / fit.radius;
                    const double maxRatio = fit.maxErr / fit.radius;
                    // Check angular coverage across 12 sectors (30 deg each)
                    bool sectors[12] = {};
                    for (const QPointF &p : ch.pts) {
                        const double a = normAngleDeg360(qRadiansToDegrees(std::atan2(-(p.y() - fit.center.y()), p.x() - fit.center.x())));
                        sectors[qBound(0, static_cast<int>(a / 30.0), 11)] = true;
                    }
                    int covered = 0;
                    for (bool s : sectors) if (s) ++covered;

                    if (covered >= 10 && rmsRatio <= qMin(0.068, options.circleMaxRmsErrorRatio)
                        && maxRatio <= 0.16 && !looksLikePolygon(ch.pts, true, fit)) {
                        circleCandidates.append(CirclePx{fit.center, fit.radius, fit.rmsErr, ch.thicknessPx});
                        matchedCurve = true;
                    }
                }
            } else {
                // Open chain: first verify it actually curves away from its chord
                double maxChordDev = 0.0;
                for (int i = 1; i + 1 < ch.pts.size(); ++i) {
                    maxChordDev = qMax(maxChordDev, pointToSegmentDist(ch.pts.at(i), ch.pts.first(), ch.pts.last()));
                }
                if (maxChordDev >= qMax(2.2, options.douglasPeuckerEpsPx * 1.6)) {
                    const FittedCirclePx fit = fitCircleKasaPratt(ch.pts);
                    if (fit.valid && fit.radius >= options.minCircleRadiusPx && fit.radius <= maxCircleR) {
                        const double rmsRatio = fit.rmsErr / fit.radius;
                        const double maxRatio = fit.maxErr / fit.radius;
                        const double twoSegRms = rmsToTwoSegments(ch.pts);

                        if (rmsRatio <= qMin(0.06, options.circleMaxRmsErrorRatio)
                            && maxRatio <= 0.14
                            && fit.rmsErr <= 2.0
                            && fit.rmsErr < 0.65 * twoSegRms
                            && !looksLikePolygon(ch.pts, false, fit)) {
                            // Verify monotonic angular progression and sweep >= 35 deg
                            double totalSweep = 0.0;
                            double prevAng = std::atan2(-(ch.pts.first().y() - fit.center.y()),
                                                        ch.pts.first().x() - fit.center.x());
                            int posSteps = 0, negSteps = 0;
                            for (int i = 1; i < ch.pts.size(); ++i) {
                                const double curAng = std::atan2(-(ch.pts.at(i).y() - fit.center.y()),
                                                                 ch.pts.at(i).x() - fit.center.x());
                                double d = curAng - prevAng;
                                while (d > kPi) d -= 2.0 * kPi;
                                while (d < -kPi) d += 2.0 * kPi;
                                totalSweep += d;
                                if (d > 0.01) ++posSteps;
                                else if (d < -0.01) ++negSteps;
                                prevAng = curAng;
                            }
                            const double sweepDeg = std::fabs(qRadiansToDegrees(totalSweep));
                            const bool monotonic = (qMin(posSteps, negSteps) <= qMax(2, (posSteps + negSteps) / 6));
                            if (monotonic && sweepDeg >= 35.0) {
                                if (sweepDeg >= 330.0) {
                                    circleCandidates.append(CirclePx{fit.center, fit.radius, fit.rmsErr, ch.thicknessPx});
                                } else {
                                    const double aStart = normAngleDeg360(qRadiansToDegrees(
                                        std::atan2(-(ch.pts.first().y() - fit.center.y()),
                                                   ch.pts.first().x() - fit.center.x())));
                                    const double aEnd = normAngleDeg360(qRadiansToDegrees(
                                        std::atan2(-(ch.pts.last().y() - fit.center.y()),
                                                   ch.pts.last().x() - fit.center.x())));
                                    ArcCandidatePx ac;
                                    ac.center = fit.center;
                                    ac.radius = fit.radius;
                                    // DXF ARC is always counter-clockwise from startAngle to endAngle
                                    if (totalSweep >= 0.0) {
                                        ac.startDegYUp = aStart;
                                        ac.endDegYUp = aEnd;
                                    } else {
                                        ac.startDegYUp = aEnd;
                                        ac.endDegYUp = aStart;
                                    }
                                    ac.rmsErr = fit.rmsErr;
                                    ac.thicknessPx = ch.thicknessPx;
                                    arcCandidates.append(ac);
                                }
                                matchedCurve = true;
                            }
                        }
                    }
                }
            }
        }
        if (matchedCurve) continue;

        // Douglas-Peucker polyline simplification
        QList<QPointF> simp = ch.closed
            ? simplifyClosedChain(ch.pts, options.douglasPeuckerEpsPx)
            : simplifyOpenChain(ch.pts, options.douglasPeuckerEpsPx);
        // Bumps where other strokes cross do not make a straight line crooked.
        if (!ch.closed && simp.size() > 2 && maxLineDeviation(ch.pts) <= qMin(2.5, 0.02 * ch.pts.size())) {
            simp = {ch.pts.first(), ch.pts.last()};
        }

        if (simp.size() < 2) continue;

        // Detect freeform non-orthogonal multi-vertex smooth chains (>= 4 segments, mostly diagonal)
        bool isFreeformCurve = false;
        if (!ch.closed && simp.size() >= 5) {
            int nonOrtho = 0;
            for (int k = 0; k + 1 < simp.size(); ++k) {
                SegPx s{simp.at(k), simp.at(k + 1), ch.thicknessPx, false, false};
                const double a = s.angleDeg180();
                if (angleDiff180(a, 0.0) > 6.0 && angleDiff180(a, 90.0) > 6.0) ++nonOrtho;
            }
            if (nonOrtho * 2 >= (simp.size() - 1)) {
                isFreeformCurve = true;
            }
        }

        if (isFreeformCurve) {
            freeformPolylines.append({simp, ch.thicknessPx});
            continue;
        }

        auto sampleSegmentThickness = [&](const QPointF &a, const QPointF &b) -> double {
            const double len = std::hypot(b.x() - a.x(), b.y() - a.y());
            const int samples = qBound(3, static_cast<int>(std::ceil(len / 3.0)), 64);
            std::vector<float> vals;
            vals.reserve(static_cast<std::size_t>(samples));
            // Skip 10% near endpoints to avoid thick junction blobs biasing a thin touching line
            for (int si = 0; si < samples; ++si) {
                const double t = (samples == 1) ? 0.5 : (0.12 + 0.76 * (static_cast<double>(si) / (samples - 1)));
                const int px = qBound(0, static_cast<int>(std::lround(a.x() + t * (b.x() - a.x()))), prep.width - 1);
                const int py = qBound(0, static_cast<int>(std::lround(a.y() + t * (b.y() - a.y()))), prep.height - 1);
                float best = 0.0f;
                for (int dy = -1; dy <= 1; ++dy) {
                    const int ny = py + dy;
                    if (ny < 0 || ny >= prep.height) continue;
                    const std::size_t rOff = static_cast<std::size_t>(ny) * static_cast<std::size_t>(prep.width);
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int nx = px + dx;
                        if (nx < 0 || nx >= prep.width) continue;
                        best = qMax(best, prep.thicknessMapPx[rOff + static_cast<std::size_t>(nx)]);
                    }
                }
                if (best > 0.0f) vals.push_back(best);
            }
            if (vals.empty()) return ch.thicknessPx;
            const std::size_t mid = vals.size() / 2;
            std::nth_element(vals.begin(), vals.begin() + static_cast<std::ptrdiff_t>(mid), vals.end());
            return static_cast<double>(vals[mid]);
        };

        const int segCount = ch.closed ? simp.size() : (simp.size() - 1);
        for (int k = 0; k < segCount; ++k) {
            const QPointF &p1 = simp.at(k);
            const QPointF &p2 = simp.at((k + 1) % simp.size());
            const double len = std::hypot(p2.x() - p1.x(), p2.y() - p1.y());
            if (len >= options.minSegmentLengthPx || (ch.closed && len >= 2.0)) {
                const double segThick = sampleSegmentThickness(p1, p2);
                rawSegments.append(SegPx{p1, p2, segThick, false, false});
            }
        }
    }

    // 3. Merge concentric split arcs (e.g. circles crossed by centerlines) into full CIRCLEs
    for (int i = 0; i < arcCandidates.size(); ++i) {
        if (arcCandidates[i].consumed) continue;
        QList<int> cluster{i};
        const double tol = qMax(3.0, arcCandidates[i].radius * 0.09);
        for (int j = i + 1; j < arcCandidates.size(); ++j) {
            if (arcCandidates[j].consumed) continue;
            const double cd = std::hypot(arcCandidates[j].center.x() - arcCandidates[i].center.x(),
                                         arcCandidates[j].center.y() - arcCandidates[i].center.y());
            const double rd = std::fabs(arcCandidates[j].radius - arcCandidates[i].radius);
            if (cd <= tol && rd <= tol) {
                cluster.append(j);
            }
        }
        if (cluster.size() >= 2) {
            bool coveredDeg[36] = {};
            double sumCx = 0.0, sumCy = 0.0, sumR = 0.0, sumErr = 0.0, sumThick = 0.0;
            for (int idx : cluster) {
                const ArcCandidatePx &ac = arcCandidates.at(idx);
                sumCx += ac.center.x();
                sumCy += ac.center.y();
                sumR += ac.radius;
                sumErr += ac.rmsErr;
                sumThick += ac.thicknessPx;
                double span = ac.endDegYUp - ac.startDegYUp;
                if (span <= 0.0) span += 360.0;
                const int steps = qMax(2, static_cast<int>(std::ceil(span / 5.0)));
                for (int s = 0; s <= steps; ++s) {
                    const double deg = normAngleDeg360(ac.startDegYUp + span * (static_cast<double>(s) / steps));
                    coveredDeg[qBound(0, static_cast<int>(deg / 10.0), 35)] = true;
                }
            }
            int covCount = 0;
            for (bool b : coveredDeg) if (b) ++covCount;
            if (covCount >= 32) { // >= 320 degrees covered -> promote to full CIRCLE
                for (int idx : cluster) arcCandidates[idx].consumed = true;
                const double inv = 1.0 / cluster.size();
                circleCandidates.append(CirclePx{
                    QPointF(sumCx * inv, sumCy * inv),
                    sumR * inv,
                    sumErr * inv,
                    sumThick * inv
                });
            }
        }
    }

    // 4. Collinear merging across micro-breaks + dashed/centerline recognition
    QList<SegPx> finalSegments = rawSegments;
    if (options.mergeCollinearAndDashed && finalSegments.size() > 1) {
        finalSegments = mergeCollinearAndDetectDashed(finalSegments,
                                                      options.collinearMaxGapPx,
                                                      options.collinearAngleTolDeg,
                                                      out.dashedChainsDetected);
    }

    // 5. Orthogonal / angular regularization of whole lines: a short piece says little about the real angle
    if (options.regularizeAngles) {
        regularizeSegmentAngles(finalSegments, options.regularize30_45_60, options.angleSnapTolDeg, options.angleSnapMaxShiftPx);
    }

    // 6. Corner & T-junction snapping
    if (options.snapJunctions && finalSegments.size() > 1) {
        snapCornersAndTJunctions(finalSegments, options.junctionSnapDistPx);
    }

    // 7. Convert all primitives to calibrated model millimetres (Y up) & assign layers
    double minX = std::numeric_limits<double>::infinity();
    double minY = std::numeric_limits<double>::infinity();
    double maxX = -std::numeric_limits<double>::infinity();
    double maxY = -std::numeric_limits<double>::infinity();
    auto expandExt = [&](const QPointF &p) {
        minX = qMin(minX, p.x());
        minY = qMin(minY, p.y());
        maxX = qMax(maxX, p.x());
        maxY = qMax(maxY, p.y());
    };

    // Thinning eats the free ends of a stroke: they are followed to the edge of the ink.
    const double maxGrowPx = qMax(4.0, 0.8 * prep.effectiveDpi / kMmPerInch);
    const auto inkAt = [&](const QPointF &p) {
        const int x = static_cast<int>(std::floor(p.x())), y = static_cast<int>(std::floor(p.y()));
        return x >= 0 && y >= 0 && x < prep.width && y < prep.height &&
               prep.binaryMask[static_cast<size_t>(y) * static_cast<size_t>(prep.width) + static_cast<size_t>(x)] != 0;
    };
    const auto grownEnd = [&](const SegPx &s, const QPointF &end, const QPointF &dir) {
        const double reach = 3.0 + s.thicknessPx;
        for (const SegPx &t : finalSegments) {
            if (&t == &s) continue;
            const QPointF d = t.p2 - t.p1, e = end - t.p1;
            const double len2 = d.x() * d.x() + d.y() * d.y();
            const double u = len2 > 0.0 ? qBound(0.0, (e.x() * d.x() + e.y() * d.y()) / len2, 1.0) : 0.0;
            if (std::hypot(e.x() - u * d.x(), e.y() - u * d.y()) < reach) return end; // meets another line
        }
        const QPointF normal(-dir.y(), dir.x());
        const double side = 0.9 * s.thicknessPx + 1.5;
        double grown = 0.0;
        for (double t = 0.5; t <= maxGrowPx; t += 0.5) {
            const QPointF at = end + dir * t;
            if (!inkAt(at)) break;
            if (inkAt(at + normal * side) || inkAt(at - normal * side)) return end; // runs into something wider
            grown = t;
        }
        return end + dir * grown;
    };
    const bool growEnds = finalSegments.size() <= 6000;

    for (const SegPx &s : finalSegments) {
        if (s.length() < options.minSegmentLengthPx) continue;
        AiRasterCadLine l;
        QPointF a = s.p1, b = s.p2;
        if (growEnds && !s.dashed) {
            const QPointF dir = (s.p2 - s.p1) / s.length();
            a = grownEnd(s, s.p1, -dir);
            b = grownEnd(s, s.p2, dir);
        }
        l.p1 = pxToMm(a);
        l.p2 = pxToMm(b);
        l.thicknessPx = s.thicknessPx;
        l.dashed = s.dashed;
        if (s.dashed) {
            l.layer = QStringLiteral("SCAN_DASHED");
            l.lineWeightMm = 0.18;
        } else if (s.thicknessPx >= options.thickLineThresholdPx) {
            l.layer = QStringLiteral("SCAN_THICK");
            l.lineWeightMm = 0.50;
        } else {
            l.layer = QStringLiteral("SCAN_THIN");
            l.lineWeightMm = 0.25;
        }
        expandExt(l.p1);
        expandExt(l.p2);
        out.lines.append(l);
    }

    for (const auto &fp : freeformPolylines) {
        AiRasterCadPolyline pl;
        pl.thicknessPx = fp.second;
        pl.layer = (fp.second >= options.thickLineThresholdPx)
            ? QStringLiteral("SCAN_THICK")
            : QStringLiteral("SCAN_THIN");
        pl.lineWeightMm = (fp.second >= options.thickLineThresholdPx) ? 0.50 : 0.25;
        for (const QPointF &p : fp.first) {
            const QPointF mm = pxToMm(p);
            expandExt(mm);
            pl.points.append(mm);
        }
        if (pl.points.size() >= 2) out.polylines.append(pl);
    }

    for (const CirclePx &c : circleCandidates) {
        AiRasterCadCircle outC;
        outC.center = pxToMm(c.center);
        outC.radius = c.radius * mmPerPx;
        outC.rmsErrorMm = c.rmsErr * mmPerPx;
        outC.thicknessPx = c.thicknessPx;
        outC.lineWeightMm = (c.thicknessPx >= options.thickLineThresholdPx) ? 0.50 : 0.35;
        outC.layer = QStringLiteral("SCAN_CIRCLES");
        expandExt(QPointF(outC.center.x() - outC.radius, outC.center.y() - outC.radius));
        expandExt(QPointF(outC.center.x() + outC.radius, outC.center.y() + outC.radius));
        out.circles.append(outC);
    }

    for (const ArcCandidatePx &a : arcCandidates) {
        if (a.consumed) continue;
        AiRasterCadArc outA;
        outA.center = pxToMm(a.center);
        outA.radius = a.radius * mmPerPx;
        outA.startAngleDeg = a.startDegYUp;
        outA.endAngleDeg = a.endDegYUp;
        outA.rmsErrorMm = a.rmsErr * mmPerPx;
        outA.thicknessPx = a.thicknessPx;
        outA.lineWeightMm = (a.thicknessPx >= options.thickLineThresholdPx) ? 0.50 : 0.35;
        outA.layer = QStringLiteral("SCAN_CIRCLES");
        expandExt(QPointF(outA.center.x() - outA.radius, outA.center.y() - outA.radius));
        expandExt(QPointF(outA.center.x() + outA.radius, outA.center.y() + outA.radius));
        out.arcs.append(outA);
    }

    for (const AiOcrTextBox &tb : prep.ocrBoxes) {
        const QString cleanText = tb.text.trimmed();
        if (cleanText.isEmpty() || tb.pixelRect.isEmpty()) continue;
        AiRasterCadText t;
        t.text = cleanText;
        t.position = pxToMm(QPointF(tb.pixelRect.left(), tb.pixelRect.bottom()));
        t.heightMm = qMax(0.5, tb.pixelRect.height() * 0.72 * mmPerPx);
        t.boxWidthMm = qMax(1.0, tb.pixelRect.width() * mmPerPx);
        t.rotationDeg = 0.0;
        t.isMtext = options.useMtextForOcr;
        t.layer = QStringLiteral("SCAN_TEXT");
        expandExt(t.position);
        expandExt(QPointF(t.position.x() + t.boxWidthMm, t.position.y() + t.heightMm));
        out.texts.append(t);
    }

    if (std::isfinite(minX) && std::isfinite(minY) && maxX >= minX && maxY >= minY) {
        out.modelExtentsMm = QRectF(minX, minY, maxX - minX, maxY - minY);
    }

    out.ok = true;
    return true;
}

bool AiRasterToCadVectorizer::writeDxf(const AiRasterVectorizeResult &result,
                                       const QString &dxfPath,
                                       bool allowOverwrite,
                                       QString *errOut)
{
    auto fail = [&](const QString &msg) {
        if (errOut) *errOut = msg;
        return false;
    };
    if (!result.ok || !result.hasGeometry()) {
        return fail(QStringLiteral("Нет векторизованной геометрии для записи в DXF."));
    }
    if (dxfPath.trimmed().isEmpty()) {
        return fail(QStringLiteral("Не указан путь выходного DXF-файла."));
    }
    if (!allowOverwrite && QFileInfo::exists(dxfPath)) {
        return fail(QStringLiteral("Файл DXF уже существует: %1").arg(dxfPath));
    }
    const QString dir = QFileInfo(dxfPath).absolutePath();
    if (!QDir().mkpath(dir)) {
        return fail(QStringLiteral("Не удалось создать каталог для DXF: %1").arg(dir));
    }

    const QString staged = dir + QStringLiteral("/.aiscan_%1.dxf").arg(QUuid::createUuid().toString(QUuid::Id128).left(10));
    AiOwnedTempFile guard(staged);
    const QByteArray bytes = ScanDxfWriter().write(result);
    QFile f(staged);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.flush()) {
        f.close();
        return fail(QStringLiteral("Не удалось записать DXF: %1").arg(dxfPath));
    }
    f.close();

    QString replaceErr;
    if (!AiFileBoundaryPolicy::atomicReplaceFile(staged, dxfPath, allowOverwrite, &replaceErr)) {
        return fail(replaceErr);
    }
    guard.release();
    return true;
}

bool AiRasterToCadVectorizer::prepareSheetReader(QImageReader &reader, QString *errOut)
{
    auto fail = [&](const QString &e) {
        if (errOut) *errOut = e;
        return false;
    };
    if (!reader.canRead()) {
        const QString suffix = QFileInfo(reader.fileName()).suffix().toLower();
        const QByteArray format = suffix == QLatin1String("tif") ? QByteArrayLiteral("tiff") : suffix.toLatin1();
        if (!format.isEmpty() && !QImageReader::supportedImageFormats().contains(format)) {
            return fail(QStringLiteral("Формат .%1 недоступен: рядом с программой нет плагина Qt imageformats (для TIFF это qtiff). "
                                       "Сохраните скан в PNG или переустановите программу.").arg(suffix));
        }
        return true; // read() explains what is wrong with the file itself
    }
    const QSize size = reader.size();
    if (!size.isValid()) return true;
    const qint64 pixels = qint64(size.width()) * size.height();
    if (pixels > 400000000LL) {
        return fail(QStringLiteral("Изображение слишком велико (%1×%2 px) для безопасного декодирования.").arg(size.width()).arg(size.height()));
    }
    const int needMb = static_cast<int>(pixels * 8 / (1024 * 1024)) + 1; // up to 16 bits per channel
    const int limitMb = QImageReader::allocationLimit();
    if (limitMb > 0 && limitMb < needMb) QImageReader::setAllocationLimit(needMb);
    return true;
}

bool AiRasterToCadVectorizer::vectorizeImageFile(const QString &imagePath,
                                                 const QString &outDxfPath,
                                                 const AiRasterVectorizeOptions &options,
                                                 AiRasterVectorizeResult &resultOut)
{
    resultOut = AiRasterVectorizeResult{};
    if (AiToolCancellation::isCancelled()) {
        resultOut.error = QStringLiteral("Векторизация изображения остановлена пользователем.");
        return false;
    }
    if (!QFileInfo(imagePath).isFile()) {
        resultOut.error = QStringLiteral("Файл изображения не найден: %1").arg(imagePath);
        return false;
    }
    if (outDxfPath.trimmed().isEmpty()) {
        resultOut.error = QStringLiteral("Не указан выходной путь DXF.");
        return false;
    }
    if (!options.allowOverwrite && QFileInfo::exists(outDxfPath)) {
        resultOut.error = QStringLiteral("Файл DXF уже существует: %1").arg(outDxfPath);
        return false;
    }

    QImageReader reader(imagePath);
    reader.setAutoTransform(true);
    if (!prepareSheetReader(reader, &resultOut.error)) return false;
    const int pages = reader.imageCount();
    QImage img = reader.read();
    if (img.isNull()) {
        resultOut.error = QStringLiteral("Не удалось прочитать изображение «%1»: файл повреждён, пуст или это не изображение (%2).")
                              .arg(QFileInfo(imagePath).fileName(), reader.errorString());
        return false;
    }

    AiRasterVectorizeOptions opts = options;
    QStringList notes;
    if (pages > 1) notes << QStringLiteral("В файле %1 страниц, обработана только первая.").arg(pages);
    const bool calibrated = options.referenceSpanPx > 0.0 && options.referenceLengthMm > 0.0;
    if (!(options.dpi > 0.0)) {
        // Screen values such as 72 and 96 dpi are not a scan resolution.
        const double dx = img.dotsPerMeterX() * 0.0254, dy = img.dotsPerMeterY() * 0.0254;
        const bool trusted = qMax(dx, dy) >= 99.5 && qMax(dx, dy) <= 2400.5 && qMin(dx, dy) >= 48.0;
        opts.dpi = trusted ? qMax(dx, dy) : 0.0;
        if (trusted && std::fabs(dx - dy) > 0.01 * opts.dpi) {
            // Fax machines store non-square pixels (204 x 98)
            img = img.scaled(qRound(img.width() * opts.dpi / dx), qRound(img.height() * opts.dpi / dy),
                             Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
        if (!(opts.dpi > 0.0)) {
            opts.dpi = 300.0;
            if (!calibrated) {
                notes << QStringLiteral("В файле не указано разрешение, принято 300 dpi: сверьте любой размер с чертежом или задайте raster_dpi.");
            }
        }
    }
    if (!vectorizeImage(img, opts, resultOut)) {
        return false;
    }
    resultOut.limitations = notes + resultOut.limitations;
    if (!resultOut.hasGeometry()) {
        resultOut.ok = false;
        resultOut.error = QStringLiteral("На изображении не обнаружено векторной геометрии для экспорта в DXF.");
        return false;
    }
    QString writeErr;
    if (!writeDxf(resultOut, outDxfPath, options.allowOverwrite, &writeErr)) {
        resultOut.ok = false;
        resultOut.error = writeErr;
        return false;
    }
    return true;
}
