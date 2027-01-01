#include "AiPdfVisualDiffEngine.h"
#include "AiPdfVectorExtractor.h"

#include "AiFileBoundaryPolicy.h"
#include "AiPdfDocumentReader.h"
#include "AiToolCancellation.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QSet>
#include <QUuid>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace {

constexpr double kMmPerPt = 25.4 / 72.0;
constexpr QRgb kCommon = qRgb(0x94, 0xA3, 0xB8);
constexpr QRgb kRemoved = qRgb(0xDC, 0x26, 0x26);
constexpr QRgb kAdded = qRgb(0x16, 0xA3, 0x4A);
constexpr QRgb kFrame = qRgb(0x25, 0x63, 0xEB);
constexpr int kThumb = 32;

struct SheetInfo
{
    QSizeF sizePt;
    QString code;
    QString sheet;
    QList<AiPdfTextFragment> fragments;
    QSet<QString> words;
    std::vector<float> thumb; // normalized ink density grid
};

QImage renderOnWhite(QPdfDocument &pdf, int page, const QSize &px)
{
    return AiPdfDocumentReader::renderPage(pdf, page, px);
}

bool loadSheet(QPdfDocument &pdf, int page, const QList<AiPdfPageGeometry> &geometry, SheetInfo &out)
{
    out.sizePt = pdf.pagePointSize(page);
    out.fragments = AiPdfDocumentReader::extractTextLayer(pdf, page, {}, 0, nullptr,
                                                          geometry.size() == pdf.pageCount() ? &geometry.at(page) : nullptr);
    const QJsonObject tb = AiPdfDocumentReader::detectTitleBlock(out.fragments, out.sizePt);
    out.code = tb.value(QStringLiteral("code")).toString().simplified().toUpper();
    out.sheet = tb.value(QStringLiteral("sheet")).toString();
    for (const AiPdfTextFragment &f : std::as_const(out.fragments)) {
        for (const QString &w : f.text.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts)) out.words.insert(w);
    }
    const QImage img = renderOnWhite(pdf, page, QSize(kThumb * 8, kThumb * 8));
    if (img.isNull()) return false;
    out.thumb.assign(kThumb * kThumb, 0.0f);
    double norm = 0.0;
    for (int y = 0; y < img.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        for (int x = 0; x < img.width(); ++x) out.thumb[(y / 8) * kThumb + x / 8] += 255 - qGray(line[x]);
    }
    for (float v : out.thumb) norm += double(v) * v;
    norm = std::sqrt(norm);
    if (norm > 0.0) {
        for (float &v : out.thumb) v = float(v / norm);
    }
    return true;
}

/// 0..1: words shared by both sheets plus the similarity of a coarse ink map.
double sheetSimilarity(const SheetInfo &a, const SheetInfo &b)
{
    double thumb = 0.0, inkA = 0.0, inkB = 0.0;
    for (size_t i = 0; i < a.thumb.size(); ++i) {
        thumb += double(a.thumb[i]) * b.thumb[i];
        inkA += a.thumb[i];
        inkB += b.thumb[i];
    }
    if (inkA == 0.0 && inkB == 0.0) thumb = 1.0;
    const bool sameSize = qAbs(a.sizePt.width() - b.sizePt.width()) < 6.0 &&
                          qAbs(a.sizePt.height() - b.sizePt.height()) < 6.0;
    double s = thumb;
    if (!a.words.isEmpty() || !b.words.isEmpty()) {
        const QSet<QString> &fewer = a.words.size() < b.words.size() ? a.words : b.words;
        const QSet<QString> &more = a.words.size() < b.words.size() ? b.words : a.words;
        int common = 0;
        for (const QString &w : fewer) common += more.contains(w) ? 1 : 0;
        const double jaccard = double(common) / qMax<qsizetype>(1, a.words.size() + b.words.size() - common);
        s = 0.6 * jaccard + 0.4 * thumb;
    }
    return sameSize ? s : 0.8 * s;
}

/// The code alone is shared by every sheet of a set, so the sheet number has to agree too.
bool sameSheetKey(const SheetInfo &a, const SheetInfo &b)
{
    return !a.code.isEmpty() && a.code == b.code && a.sheet == b.sheet;
}

struct Pair
{
    int oldIdx = -1;
    int newIdx = -1;
    double similarity = 0.0;
    QString by;
};

QList<Pair> pairSheets(const QList<SheetInfo> &olds, const QList<SheetInfo> &news)
{
    constexpr double kMinContent = 0.45;
    const int n = olds.size(), m = news.size();
    std::vector<double> sim(size_t(n) * m, 0.0), gain(size_t(n) * m, 0.0);
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < m; ++j) {
            const double s = sheetSimilarity(olds.at(i), news.at(j));
            sim[size_t(i) * m + j] = s;
            const bool key = sameSheetKey(olds.at(i), news.at(j));
            // Renumbering after an insertion moves the key to a neighbour: content decides first.
            if (key && s >= 0.2) gain[size_t(i) * m + j] = s + 0.15;
            else if (s >= kMinContent) gain[size_t(i) * m + j] = s;
        }
    }
    std::vector<double> dp(size_t(n + 1) * (m + 1), 0.0);
    auto at = [&](int i, int j) -> double & { return dp[size_t(i) * (m + 1) + j]; };
    for (int i = 1; i <= n; ++i) {
        for (int j = 1; j <= m; ++j) {
            const double g = gain[size_t(i - 1) * m + (j - 1)];
            at(i, j) = qMax(at(i - 1, j), at(i, j - 1));
            if (g > 0.0) at(i, j) = qMax(at(i, j), at(i - 1, j - 1) + g);
        }
    }
    QList<int> oldTo(n, -1);
    QList<bool> moved(n, false), newUsed(m, false);
    for (int i = n, j = m; i > 0 && j > 0;) {
        const double g = gain[size_t(i - 1) * m + (j - 1)];
        if (g > 0.0 && at(i, j) == at(i - 1, j - 1) + g) {
            oldTo[i - 1] = j - 1;
            newUsed[j - 1] = true;
            --i;
            --j;
        } else if (at(i, j) == at(i - 1, j)) {
            --i;
        } else {
            --j;
        }
    }
    // Sheets that changed places cannot be found by an ordered alignment.
    for (int i = 0; i < n; ++i) {
        if (oldTo.at(i) >= 0) continue;
        int best = -1;
        for (int j = 0; j < m; ++j) {
            if (newUsed.at(j) || sim[size_t(i) * m + j] < 0.8) continue;
            if (best < 0 || sim[size_t(i) * m + j] > sim[size_t(i) * m + best]) best = j;
        }
        if (best >= 0) {
            oldTo[i] = best;
            newUsed[best] = true;
            moved[i] = true;
        }
    }
    QList<Pair> out;
    for (int i = 0; i < n; ++i) {
        const int j = oldTo.at(i);
        if (j < 0) {
            out.append(Pair{i, -1, 0.0, {}});
            continue;
        }
        const QString by = moved.at(i) ? QStringLiteral("moved")
                         : sameSheetKey(olds.at(i), news.at(j)) ? QStringLiteral("sheet_code")
                                                                : QStringLiteral("content");
        out.append(Pair{i, j, sim[size_t(i) * m + j], by});
    }
    for (int j = 0; j < m; ++j) {
        if (!newUsed.at(j)) out.append(Pair{-1, j, 0.0, {}});
    }
    std::stable_sort(out.begin(), out.end(), [](const Pair &a, const Pair &b) {
        const double ka = a.newIdx >= 0 ? a.newIdx : a.oldIdx - 0.5;
        const double kb = b.newIdx >= 0 ? b.newIdx : b.oldIdx - 0.5;
        return ka < kb;
    });
    return out;
}

// ── Pixel comparison ────────────────────────────────────────────────────────
struct InkMask
{
    int w = 0;
    int h = 0;
    std::vector<quint8> px;

    bool at(int x, int y) const { return x >= 0 && y >= 0 && x < w && y < h && px[size_t(y) * w + x]; }
};

InkMask inkOf(const QImage &img)
{
    InkMask m;
    m.w = img.width();
    m.h = img.height();
    m.px.assign(size_t(m.w) * m.h, 0);
    for (int y = 0; y < m.h; ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(img.constScanLine(y));
        for (int x = 0; x < m.w; ++x) m.px[size_t(y) * m.w + x] = qGray(line[x]) < 190 ? 1 : 0;
    }
    return m;
}

/// Offset of the whole sheet (another plotter margin), found on row or column ink profiles.
int profileShift(const std::vector<int> &a, const std::vector<int> &b, int maxShift)
{
    const int n = int(qMin(a.size(), b.size()));
    auto cost = [&](int s) {
        double c = 0.0;
        for (int i = maxShift; i < n - maxShift; ++i) c += qAbs(a[size_t(i)] - b[size_t(i + s)]);
        return c;
    };
    const double base = cost(0);
    int best = 0;
    double bestCost = base;
    for (int s = -maxShift; s <= maxShift; ++s) {
        const double c = cost(s);
        if (c < bestCost) {
            bestCost = c;
            best = s;
        }
    }
    // A local edit also moves the optimum a little; only a clear win is a sheet offset.
    return bestCost < 0.35 * base ? best : 0;
}

void profiles(const InkMask &m, std::vector<int> &rows, std::vector<int> &cols)
{
    rows.assign(size_t(m.h), 0);
    cols.assign(size_t(m.w), 0);
    for (int y = 0; y < m.h; ++y) {
        for (int x = 0; x < m.w; ++x) {
            if (!m.px[size_t(y) * m.w + x]) continue;
            ++rows[size_t(y)];
            ++cols[size_t(x)];
        }
    }
}

struct Cluster
{
    QRect box;
    int added = 0;
    int removed = 0;
};

/// Pixel comparison of two sheets at a resolution where the counters of 2.5 mm lettering stay open.
///
/// A pixel differs when its colour lies outside the colours around the same place of the other sheet and the local mean
/// differs as well. The first test forgives an edge moved by up to one pixel, the second one a thin line whose
/// anti-aliasing is spread over other pixels.
struct PageCompare
{
    static constexpr double kDpi = 200.0;
    static constexpr int kMaxCompareDim = 4400;
    static constexpr int kColour = 48;      // Of 255, per channel
    static constexpr int kMean = 20;        // Mean of a 5 x 5 square
    static constexpr int kMargin = 3;       // Rows read around a band
    static constexpr qint64 kBandPixels = 4000000;

    int w = 0, h = 0;
    std::vector<quint8> diff;               // 1 = ink added, 2 = ink removed, 3 = other colour
    qint64 changed = 0, ink = 0;

    static double effectiveDpi(const QSizeF &ptA, const QSizeF &ptB)
    {
        const double maxPt = qMax(qMax(ptA.width(), ptA.height()), qMax(ptB.width(), ptB.height()));
        if (maxPt <= 0.0) return kDpi;
        return qMax(16.0, qMin(kDpi, double(kMaxCompareDim) * 72.0 / maxPt));
    }

    static QSize sizeOf(QPdfDocument &pdf, int page, double dpi = kDpi)
    {
        const QSizeF pt = pdf.pagePointSize(page);
        return QSize(qMax(16, qRound(pt.width() * dpi / 72.0)), qMax(16, qRound(pt.height() * dpi / 72.0)));
    }

    /// Rows [y, y + rows) of the sheet; rows outside of the sheet stay white.
    static QImage band(QPdfDocument &pdf, int page, const QSize &size, int y, int rows)
    {
        return AiPdfDocumentReader::renderPage(pdf, page, size, 0, QRect(0, y, size.width(), rows));
    }

    /// Offset between the sheets at this resolution, near the offset found on a small image.
    static QPoint fineShift(QPdfDocument &a, int pa, const QSize &sa, QPdfDocument &b, int pb, const QSize &sb, QPoint guess)
    {
        std::vector<int> prof[2][2];
        const int rows = int(qMax<qint64>(64, kBandPixels / qMax(1, qMax(sa.width(), sb.width()))));
        for (int side = 0; side < 2; ++side) {
            const QSize sz = side ? sb : sa;
            prof[side][0].assign(size_t(sz.width()), 0);
            prof[side][1].assign(size_t(sz.height()), 0);
            int *profX = prof[side][0].data();
            int *profY = prof[side][1].data();
            for (int y0 = 0; y0 < sz.height(); y0 += rows) {
                if (AiToolCancellation::isCancelled()) return QPoint();
                const QImage img = side ? band(b, pb, sz, y0, qMin(rows, sz.height() - y0)) : band(a, pa, sz, y0, qMin(rows, sz.height() - y0));
                if (img.isNull()) return QPoint();
                const int ih = img.height();
                const int iw = img.width();
                for (int y = 0; y < ih; ++y) {
                    if ((y & 63) == 0 && AiToolCancellation::isCancelled()) return QPoint();
                    const QRgb *line = reinterpret_cast<const QRgb *>(img.constScanLine(y));
                    int rowSum = 0;
                    for (int x = 0; x < iw; ++x) {
                        const int d = 255 - qGray(line[x]);
                        profX[x] += d;
                        rowSum += d;
                    }
                    profY[y0 + y] += rowSum;
                }
            }
        }
        const auto best = [](const std::vector<int> &u, const std::vector<int> &v, int around) {
            const int n = int(qMin(u.size(), v.size()));
            const int *uPtr = u.data();
            const int *vPtr = v.data();
            double bestCost = 1e300;
            int at = around;
            for (int s = around - 4; s <= around + 4; ++s) {
                double c = 0.0;
                for (int i = qAbs(s); i < n - qAbs(s); ++i) c += qAbs(double(uPtr[i]) - vPtr[i + s]);
                if (c < bestCost) { bestCost = c; at = s; }
            }
            return at;
        };
        return QPoint(guess.x() ? best(prof[0][0], prof[1][0], guess.x()) : 0, guess.y() ? best(prof[0][1], prof[1][1], guess.y()) : 0);
    }

    bool run(QPdfDocument &a, int pa, QPdfDocument &b, int pb, QPoint shift, double dpi = kDpi)
    {
        const QSize sa = sizeOf(a, pa, dpi), sb = sizeOf(b, pb, dpi);
        w = qMax(sa.width(), sb.width());
        h = qMax(sa.height(), sb.height());
        diff.assign(size_t(w) * h, 0);
        const int rows = int(qMax<qint64>(64, kBandPixels / qMax(1, w)));
        for (int y0 = 0; y0 < h; y0 += rows) {
            if (AiToolCancellation::isCancelled()) return false;
            const int n = qMin(rows, h - y0);
            const QImage ia = band(a, pa, sa, y0 - shift.y() - kMargin, n + 2 * kMargin);
            const QImage ib = band(b, pb, sb, y0 - kMargin, n + 2 * kMargin);
            if (ia.isNull() || ib.isNull()) return false;
            if (!compareBand(ia, ib, shift.x(), y0, n)) return false;
        }
        return true;
    }

private:
    bool compareBand(const QImage &ia, const QImage &ib, int sx, int y0, int n)
    {
        constexpr QRgb white = 0xFFFFFFFF;
        // Both bands on one grid with a white border, so that no bounds have to be checked below.
        const int gw = w + 2 * kMargin, gh = n + 2 * kMargin;
        std::vector<QRgb> ga(size_t(gw) * gh, white), gb(size_t(gw) * gh, white);
        QRgb *gaPtr = ga.data();
        QRgb *gbPtr = gb.data();
        quint8 *diffPtr = diff.data();
        const auto put = [&](const QImage &src, QRgb *dst, int dx) {
            const int hLim = qMin(gh, src.height());
            const int sw = src.width();
            const int from = qMax(0, -(dx + kMargin)), to = qMin(sw, gw - dx - kMargin);
            if (to <= from) return;
            for (int y = 0; y < hLim; ++y) {
                const QRgb *line = reinterpret_cast<const QRgb *>(src.constScanLine(y));
                std::copy(line + from, line + to, dst + size_t(y) * gw + from + dx + kMargin);
            }
        };
        put(ia, gaPtr, sx);
        put(ib, gbPtr, 0);

        // O(1) 5 x 5 local mean difference via 3-channel 2D summed-area tables of (ga - gb).
        const int sw = gw + 1;
        const size_t satSize = size_t(sw) * size_t(gh + 1);
        std::vector<qint64> satR(satSize, 0), satG(satSize, 0), satB(satSize, 0);
        qint64 *satRPtr = satR.data();
        qint64 *satGPtr = satG.data();
        qint64 *satBPtr = satB.data();
        for (int gy = 0; gy < gh; ++gy) {
            if ((gy & 63) == 0 && AiToolCancellation::isCancelled()) return false;
            const size_t rowBase = size_t(gy) * size_t(gw);
            const size_t prevRow = size_t(gy) * size_t(sw);
            const size_t curRow = size_t(gy + 1) * size_t(sw);
            qint64 runR = 0, runG = 0, runB = 0;
            for (int gx = 0; gx < gw; ++gx) {
                const QRgb pa = gaPtr[rowBase + size_t(gx)];
                const QRgb pb = gbPtr[rowBase + size_t(gx)];
                runR += qint64(qRed(pa)) - qint64(qRed(pb));
                runG += qint64(qGreen(pa)) - qint64(qGreen(pb));
                runB += qint64(qBlue(pa)) - qint64(qBlue(pb));
                const size_t dst = curRow + size_t(gx + 1);
                const size_t above = prevRow + size_t(gx + 1);
                satRPtr[dst] = satRPtr[above] + runR;
                satGPtr[dst] = satGPtr[above] + runG;
                satBPtr[dst] = satBPtr[above] + runB;
            }
        }

        const auto meanDiffers = [&](int gx, int gy) {
            const int x0 = gx - 2, x1 = gx + 3;
            const int y0s = gy - 2, y1s = gy + 3;
            const size_t r0 = size_t(y0s) * size_t(sw);
            const size_t r1 = size_t(y1s) * size_t(sw);
            const qint64 sr = satRPtr[r1 + size_t(x1)] - satRPtr[r0 + size_t(x1)] - satRPtr[r1 + size_t(x0)] + satRPtr[r0 + size_t(x0)];
            if (qAbs(sr) > 25 * kMean) return true;
            const qint64 sg = satGPtr[r1 + size_t(x1)] - satGPtr[r0 + size_t(x1)] - satGPtr[r1 + size_t(x0)] + satGPtr[r0 + size_t(x0)];
            if (qAbs(sg) > 25 * kMean) return true;
            const qint64 sb = satBPtr[r1 + size_t(x1)] - satBPtr[r0 + size_t(x1)] - satBPtr[r1 + size_t(x0)] + satBPtr[r0 + size_t(x0)];
            return qAbs(sb) > 25 * kMean;
        };
        const auto outside = [&](const QRgb *p, const QRgb *q, size_t k) {
            const QRgb pk = p[k];
            for (int c = 0; c < 24; c += 8) {
                int lo = 255, hi = 0;
                for (int dy = -1; dy <= 1; ++dy) {
                    const QRgb *qr = q + k + qsizetype(dy) * gw;
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int v = (qr[dx] >> c) & 255;
                        lo = qMin(lo, v);
                        hi = qMax(hi, v);
                    }
                }
                const int v = (pk >> c) & 255;
                if (v < lo - kColour || v > hi + kColour) return true;
            }
            return false;
        };
        for (int y = 0; y < n; ++y) {
            if ((y & 63) == 0 && AiToolCancellation::isCancelled()) return false;
            const int gy = y + kMargin;
            const size_t gRow = size_t(gy) * size_t(gw);
            const size_t dRow = size_t(y0 + y) * size_t(w);
            for (int x = 0; x < w; ++x) {
                const int gx = x + kMargin;
                const size_t k = gRow + size_t(gx);
                const QRgb pa = gaPtr[k];
                const QRgb pb = gbPtr[k];
                const int va = qGray(pa), vb = qGray(pb);
                if (va < 250 || vb < 250) ++ink;
                if (pa == pb) continue;
                if (!meanDiffers(gx, gy) || !(outside(gaPtr, gbPtr, k) || outside(gbPtr, gaPtr, k))) continue;
                const bool light = qMin(va, vb) >= 190;
                const quint8 kind = !light && qMax(va, vb) < 190 ? 3 : (pa & 0xFFFFFF) == 0xFFFFFF || vb < va ? 1 : 2;
                diffPtr[dRow + size_t(x)] = kind;
                ++changed;
            }
        }
        return true;
    }
};

/// Morphological closing on a coarse grid followed by connected components.
QList<Cluster> clusterChanges(const std::vector<quint8> &diff, int w, int h, double pxPerMm)
{
    const quint8 *diffPtr = diff.data();
    const int cell = qMax(2, qRound(1.5 * pxPerMm));
    const int gw = (w + cell - 1) / cell, gh = (h + cell - 1) / cell;
    std::vector<int> count(size_t(gw) * gh, 0);
    int *countPtr = count.data();
    for (int y = 0; y < h; ++y) {
        if ((y & 127) == 0 && AiToolCancellation::isCancelled()) return {};
        const quint8 *row = diffPtr + size_t(y) * size_t(w);
        int *cRow = countPtr + size_t(y / cell) * size_t(gw);
        for (int x = 0; x < w; ++x) {
            if (row[x]) ++cRow[x / cell];
        }
    }
    std::vector<int> label(size_t(gw) * gh, -1);
    int *labelPtr = label.data();
    QList<Cluster> out;
    std::vector<int> stack;
    constexpr int kReach = 2;
    for (int start = 0; start < gw * gh; ++start) {
        if (countPtr[start] == 0 || labelPtr[start] >= 0) continue;
        const int id = out.size();
        out.append(Cluster{});
        labelPtr[start] = id;
        stack.assign(1, start);
        while (!stack.empty()) {
            const int c = stack.back();
            stack.pop_back();
            const int cx = c % gw, cy = c / gw;
            for (int dy = -kReach; dy <= kReach; ++dy) {
                for (int dx = -kReach; dx <= kReach; ++dx) {
                    const int nx = cx + dx, ny = cy + dy;
                    if (nx < 0 || ny < 0 || nx >= gw || ny >= gh) continue;
                    const int k = ny * gw + nx;
                    if (countPtr[k] == 0 || labelPtr[k] >= 0) continue;
                    labelPtr[k] = id;
                    stack.push_back(k);
                }
            }
        }
    }
    for (int y = 0; y < h; ++y) {
        if ((y & 127) == 0 && AiToolCancellation::isCancelled()) return {};
        const quint8 *row = diffPtr + size_t(y) * size_t(w);
        const int *lRow = labelPtr + size_t(y / cell) * size_t(gw);
        for (int x = 0; x < w; ++x) {
            const quint8 d = row[x];
            if (!d) continue;
            Cluster &c = out[lRow[x / cell]];
            c.box = c.box.isNull() ? QRect(x, y, 1, 1) : c.box.united(QRect(x, y, 1, 1));
            if (d != 2) ++c.added;
            if (d != 1) ++c.removed;
        }
    }
    constexpr int kMinPixels = 4; // 0.06 mm2 at 200 dpi: a decimal comma of 2.5 mm lettering is larger
    out.erase(std::remove_if(out.begin(), out.end(),
                             [&](const Cluster &c) { return c.added + c.removed < kMinPixels; }), out.end());
    std::stable_sort(out.begin(), out.end(), [](const Cluster &a, const Cluster &b) {
        return a.added + a.removed > b.added + b.removed;
    });
    return out;
}

/// "#12" in a small bitmap font: QPainter::drawText needs QGuiApplication, which CLI hosts lack.
void drawTag(QImage &img, int x, int bottom, int number, int scale)
{
    static const char *const digitRows[10] = {
        "111101101101111", "010110010010111", "111001111100111", "111001111001111", "101101111001001",
        "111100111001111", "111100111101111", "111001001001001", "111101111101111", "111101111001111"};
    static const char hash[] = "0101011111010101111101010";
    const QString digits = QString::number(number);
    const int width = (8 + 4 * int(digits.size())) * scale, height = 7 * scale;
    x = qBound(0, x, qMax(0, img.width() - width));
    const int y = qBound(0, bottom - height, qMax(0, img.height() - height));
    QPainter p(&img);
    p.fillRect(QRect(x, y, width, height), QColor::fromRgb(kFrame));
    auto glyph = [&](const char *bits, int cols, int col0) {
        for (int i = 0; i < cols * 5; ++i) {
            if (bits[i] == '1') p.fillRect(QRect(x + (col0 + i % cols) * scale, y + (1 + i / cols) * scale, scale, scale), Qt::white);
        }
    };
    glyph(hash, 5, 1);
    for (int c = 0; c < digits.size(); ++c) glyph(digitRows[digits.at(c).digitValue()], 3, 7 + c * 4);
}

QImage solidInk(const InkMask &m, QRgb color)
{
    QImage img(m.w, m.h, QImage::Format_RGB32);
    img.fill(Qt::white);
    for (int y = 0; y < m.h; ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < m.w; ++x) {
            if (m.px[size_t(y) * m.w + x]) line[x] = color;
        }
    }
    return img;
}

/// Compares two sheets and draws the redline at the resolution of the two small images.
bool comparePixels(QPdfDocument &oldPdf, int oldPage, QPdfDocument &newPdf, int newPage, const QImage &oldImg, const QImage &newImg,
                   double pxPerMm, int maxRegions, AiPdfPageDiff &pd, QImage &redline)
{
    const InkMask a = inkOf(oldImg), b = inkOf(newImg);
    std::vector<int> ra, ca, rb, cb;
    profiles(a, ra, ca);
    profiles(b, rb, cb);
    const int maxShift = qMax(2, qRound(4.0 * pxPerMm));
    int sx = 0, sy = 0;
    if (a.w == b.w && a.h == b.h && a.w > 4 * maxShift && a.h > 4 * maxShift) {
        sx = profileShift(ca, cb, maxShift);
        sy = profileShift(ra, rb, maxShift);
    }
    const double cmpDpi = PageCompare::effectiveDpi(oldPdf.pagePointSize(oldPage), newPdf.pagePointSize(newPage));
    const double finePerMm = cmpDpi / 25.4;
    QPoint fine;
    if (sx || sy) {
        const double up = finePerMm / pxPerMm;
        fine = PageCompare::fineShift(oldPdf, oldPage, PageCompare::sizeOf(oldPdf, oldPage, cmpDpi), newPdf, newPage,
                                      PageCompare::sizeOf(newPdf, newPage, cmpDpi), QPoint(qRound(sx * up), qRound(sy * up)));
        if (AiToolCancellation::isCancelled()) return false;
    }
    pd.shiftXmm = fine.x() / finePerMm;
    pd.shiftYmm = fine.y() / finePerMm;
    PageCompare cmp;
    if (!cmp.run(oldPdf, oldPage, newPdf, newPage, fine, cmpDpi)) return false;
    const QList<Cluster> clusters = clusterChanges(cmp.diff, cmp.w, cmp.h, finePerMm);
    if (AiToolCancellation::isCancelled()) return false;
    pd.regionsTotal = clusters.size();
    pd.changedPixelRatio = clusters.isEmpty() ? 0.0 : double(cmp.changed) / double(qMax<qint64>(1, cmp.ink));
    if (clusters.isEmpty()) return true;

    const int w = qMax(a.w, b.w), h = qMax(a.h, b.h);
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(Qt::white);
    for (int y = 0; y < h; ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(y));
        for (int x = 0; x < w; ++x) if (a.at(x - sx, y - sy) || b.at(x, y)) line[x] = kCommon;
    }
    for (int y = 0; y < cmp.h; ++y) {
        const int iy = qMin(h - 1, int(qint64(y) * h / cmp.h));
        QRgb *line = reinterpret_cast<QRgb *>(img.scanLine(iy));
        for (int x = 0; x < cmp.w; ++x) {
            const quint8 d = cmp.diff[size_t(y) * cmp.w + x];
            if (d) line[qMin(w - 1, int(qint64(x) * w / cmp.w))] = d == 2 ? kRemoved : kAdded;
        }
    }

    const int tag = qMax(2, qRound(0.7 * pxPerMm));
    const double pad = 2.0 * finePerMm; // keeps the frame clear of the changed glyph
    for (int i = 0; i < clusters.size() && i < maxRegions; ++i) {
        const Cluster &c = clusters.at(i);
        const QRectF box = QRectF(c.box).adjusted(-pad, -pad, pad, pad).intersected(QRectF(0, 0, cmp.w, cmp.h));
        AiPdfDiffRegion r;
        r.number = i + 1;
        r.normalizedRect = QRectF(box.x() / cmp.w, box.y() / cmp.h, box.width() / cmp.w, box.height() / cmp.h);
        r.rectMm = QRectF(box.x() / finePerMm, box.y() / finePerMm, box.width() / finePerMm, box.height() / finePerMm);
        r.changedPixelRatio = double(qMax(c.added, c.removed)) / (box.width() * box.height());
        r.kind = c.removed * 20 < c.added ? QStringLiteral("added")
               : c.added * 20 < c.removed ? QStringLiteral("removed") : QStringLiteral("modified");
        pd.regions.append(r);
        const QRect shown = QRectF(r.normalizedRect.x() * w, r.normalizedRect.y() * h, r.normalizedRect.width() * w,
                                   r.normalizedRect.height() * h).toAlignedRect().intersected(QRect(0, 0, w, h));
        QPainter p(&img);
        p.setPen(QPen(QColor::fromRgb(kFrame), qMax(1, qRound(0.35 * pxPerMm))));
        p.drawRect(shown.adjusted(0, 0, -1, -1));
        p.end();
        drawTag(img, shown.x(), shown.y(), r.number, tag);
    }
    redline = img;
    return true;
}

// ── Text and tables ─────────────────────────────────────────────────────────
void compareText(const SheetInfo &a, const SheetInfo &b, AiPdfPageDiff &pd)
{
    // Producers cut the same line into pieces differently and store the same sign under
    // different codes (soft hyphen, minus, ligature), so the text is equal when its visible signs are.
    const auto signsOf = [](const SheetInfo &s) {
        QString all;
        for (const AiPdfTextFragment &f : s.fragments) all += f.text;
        all = all.normalized(QString::NormalizationForm_KC);
        QString out;
        out.reserve(all.size());
        for (QChar c : std::as_const(all)) {
            const ushort u = c.unicode();
            if (c.isSpace() || u == 0x200B || u == 0xFEFF) continue;
            out += (u == 0x00AD || u == 0xFFFE || (u >= 0x2010 && u <= 0x2015) || u == 0x2212) ? QLatin1Char('-') : c;
        }
        std::sort(out.begin(), out.end());
        return out;
    };
    QHash<QString, int> balance;
    if (pd.regionsTotal == 0 && signsOf(a) == signsOf(b)) return;
    const auto wordsOf = [](const SheetInfo &s) {
        QStringList w;
        for (const AiPdfTextFragment &f : s.fragments) w += f.text.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        w.sort();
        return w;
    };
    if (wordsOf(a) == wordsOf(b)) return;
    for (const AiPdfTextFragment &f : a.fragments) ++balance[f.text];
    for (const AiPdfTextFragment &f : b.fragments) {
        if (balance.value(f.text) > 0) --balance[f.text];
        else pd.addedText.append(f.text);
    }
    for (const AiPdfTextFragment &f : a.fragments) {
        if (balance.value(f.text) <= 0) continue;
        --balance[f.text];
        pd.removedText.append(f.text);
    }

    const QJsonArray ta = AiPdfDocumentReader::reconstructTables(a.fragments);
    const QJsonArray tb = AiPdfDocumentReader::reconstructTables(b.fragments);
    for (int t = 0; t < tb.size(); ++t) {
        const QJsonObject nt = tb.at(t).toObject();
        const int hdr = nt.value(QStringLiteral("header_row_index")).toInt(-1);
        if (hdr < 0) continue;
        const QJsonArray newRows = nt.value(QStringLiteral("rows")).toArray();
        const QStringList header = newRows.at(hdr).toVariant().toStringList();
        QJsonArray oldRows;
        for (const QJsonValue &ov : ta) {
            const QJsonObject ot = ov.toObject();
            const int oh = ot.value(QStringLiteral("header_row_index")).toInt(-1);
            const QJsonArray rows = ot.value(QStringLiteral("rows")).toArray();
            if (oh >= 0 && rows.at(oh).toVariant().toStringList() == header) {
                oldRows = rows;
                break;
            }
        }
        if (oldRows.isEmpty()) continue;
        auto keyed = [](const QJsonArray &rows, QStringList &order) {
            QHash<QString, QStringList> m;
            QHash<QString, int> seen;
            for (const QJsonValue &rv : rows) {
                const QStringList cells = rv.toVariant().toStringList();
                QString key = cells.value(0);
                if (key.isEmpty()) continue;
                const int k = seen[key]++;
                if (k > 0) key += QStringLiteral(" (%1)").arg(k + 1);
                m.insert(key, cells);
                order.append(key);
            }
            return m;
        };
        QStringList oldOrder, newOrder;
        const auto om = keyed(oldRows, oldOrder), nm = keyed(newRows, newOrder);
        for (const QString &k : std::as_const(newOrder)) {
            if (!om.contains(k)) {
                pd.tableChanges.append(QJsonObject{{QStringLiteral("table"), t}, {QStringLiteral("row_key"), k},
                    {QStringLiteral("change"), QStringLiteral("row_added")},
                    {QStringLiteral("new"), QJsonArray::fromStringList(nm.value(k))}});
                continue;
            }
            for (int c = 0; c < header.size(); ++c) {
                const QString ov = om.value(k).value(c), nv = nm.value(k).value(c);
                if (ov == nv) continue;
                pd.tableChanges.append(QJsonObject{{QStringLiteral("table"), t}, {QStringLiteral("row_key"), k},
                    {QStringLiteral("change"), QStringLiteral("cell_changed")},
                    {QStringLiteral("column"), header.at(c)}, {QStringLiteral("old"), ov}, {QStringLiteral("new"), nv}});
            }
        }
        for (const QString &k : std::as_const(oldOrder)) {
            if (nm.contains(k)) continue;
            pd.tableChanges.append(QJsonObject{{QStringLiteral("table"), t}, {QStringLiteral("row_key"), k},
                {QStringLiteral("change"), QStringLiteral("row_removed")},
                {QStringLiteral("old"), QJsonArray::fromStringList(om.value(k))}});
        }
    }
}

QString pngDataUrl(QImage img)
{
    if (img.width() > 1600 || img.height() > 1600) {
        img = img.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "PNG")) return {};
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
}

QPageLayout pageLayoutPt(const QSizeF &pt)
{
    const bool land = pt.width() > pt.height();
    return QPageLayout(QPageSize(land ? pt.transposed() : pt, QPageSize::Point, QString(), QPageSize::ExactMatch),
                       land ? QPageLayout::Landscape : QPageLayout::Portrait, QMarginsF(), QPageLayout::Point);
}

QJsonObject rectJson(const QRectF &r)
{
    return QJsonObject{{QStringLiteral("x"), r.x()}, {QStringLiteral("y"), r.y()},
                       {QStringLiteral("width"), r.width()}, {QStringLiteral("height"), r.height()}};
}

double round2(double v) { return std::round(v * 100.0) / 100.0; }

} // namespace

QJsonObject AiPdfDiffRegion::toJson(int oldPage, int newPage) const
{
    return QJsonObject{
        {QStringLiteral("region"), number},
        {QStringLiteral("old_page"), oldPage},
        {QStringLiteral("new_page"), newPage},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("normalized_rect"), rectJson(normalizedRect)},
        {QStringLiteral("rect_mm"), QJsonArray{round2(rectMm.x()), round2(rectMm.y()), round2(rectMm.width()), round2(rectMm.height())}},
        {QStringLiteral("changed_pixel_ratio"), changedPixelRatio}
    };
}

QJsonObject AiPdfPageDiff::toJson() const
{
    constexpr int kMaxTexts = 60;
    QJsonObject o{
        {QStringLiteral("old_page"), oldPage},
        {QStringLiteral("new_page"), newPage},
        {QStringLiteral("status"), status},
        {QStringLiteral("changed_pixel_ratio"), changedPixelRatio},
        {QStringLiteral("regions_total"), regionsTotal},
        {QStringLiteral("regions_reported"), int(regions.size())},
        {QStringLiteral("removed_text"), QJsonArray::fromStringList(removedText.mid(0, kMaxTexts))},
        {QStringLiteral("added_text"), QJsonArray::fromStringList(addedText.mid(0, kMaxTexts))},
        {QStringLiteral("text_truncated"), removedText.size() > kMaxTexts || addedText.size() > kMaxTexts},
        {QStringLiteral("table_changes"), tableChanges}
    };
    if (!sheetCode.isEmpty()) o.insert(QStringLiteral("sheet_code"), sheetCode);
    if (!matchedBy.isEmpty()) {
        o.insert(QStringLiteral("matched_by"), matchedBy);
        o.insert(QStringLiteral("similarity"), round2(similarity));
    }
    if (shiftXmm != 0.0 || shiftYmm != 0.0) {
        o.insert(QStringLiteral("sheet_shift_mm"), QJsonArray{round2(shiftXmm), round2(shiftYmm)});
    }
    return o;
}

QJsonObject AiPdfDiffResult::summaryJson() const
{
    int changed = 0, unchanged = 0, added = 0, removed = 0, moved = 0, regions = 0;
    for (const AiPdfPageDiff &p : pages) {
        if (p.status == QLatin1String("changed")) ++changed;
        else if (p.status == QLatin1String("added")) ++added;
        else if (p.status == QLatin1String("removed")) ++removed;
        else ++unchanged;
        if (p.matchedBy == QLatin1String("moved")) ++moved;
        regions += p.regionsTotal;
    }
    QJsonObject o{
        {QStringLiteral("identical"), identical},
        {QStringLiteral("old_page_count"), oldPageCount},
        {QStringLiteral("new_page_count"), newPageCount},
        {QStringLiteral("changed_pages"), changed},
        {QStringLiteral("unchanged_pages"), unchanged},
        {QStringLiteral("added_pages"), added},
        {QStringLiteral("removed_pages"), removed},
        {QStringLiteral("moved_pages"), moved},
        {QStringLiteral("changed_regions"), regions},
        {QStringLiteral("position_tolerance_mm"), round2(25.4 / PageCompare::kDpi)},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
    if (!outputDiffPdf.isEmpty()) o.insert(QStringLiteral("output_diff_pdf"), QDir::toNativeSeparators(outputDiffPdf));
    return o;
}

QJsonArray AiPdfDiffResult::changedPagesJson() const
{
    QJsonArray a;
    for (const AiPdfPageDiff &p : pages) {
        if (p.status != QLatin1String("unchanged") || p.matchedBy == QLatin1String("moved")) a.append(p.toJson());
    }
    return a;
}

QJsonArray AiPdfDiffResult::changedRegionsJson() const
{
    QJsonArray a;
    for (const AiPdfPageDiff &p : pages) {
        for (const AiPdfDiffRegion &r : p.regions) a.append(r.toJson(p.oldPage, p.newPage));
    }
    return a;
}

bool AiPdfVisualDiffEngine::comparePdf(const AiPdfDiffRequest &req, AiPdfDiffResult &out)
{
    out = AiPdfDiffResult{};
    const QString cancelled = QStringLiteral("Сравнение PDF остановлено пользователем.");
    if (!AiPdfDocumentReader::ensurePdfRuntime(&out.error)) return false;

    QPdfDocument oldPdf, newPdf;
    struct Input { QPdfDocument &pdf; const QString &path; const char *role; };
    for (const Input &in : {Input{oldPdf, req.oldPdfPath, "старой ревизии"}, Input{newPdf, req.newPdfPath, "новой ревизии"}}) {
        if (in.path.trimmed().isEmpty() || !QFileInfo(in.path).isFile()) {
            out.error = QStringLiteral("PDF %1 не найден: %2").arg(QString::fromUtf8(in.role), in.path);
            return false;
        }
        if (in.pdf.load(in.path) != QPdfDocument::Error::None || in.pdf.pageCount() <= 0) {
            out.error = QStringLiteral("Не удалось открыть PDF %1: %2").arg(QString::fromUtf8(in.role), QFileInfo(in.path).fileName());
            return false;
        }
    }
    const QString outPdf = req.outputDiffPdf.trimmed();
    if (!outPdf.isEmpty()) {
        if (AiFileBoundaryPolicy::areSameCanonicalPath(outPdf, req.oldPdfPath) ||
            AiFileBoundaryPolicy::areSameCanonicalPath(outPdf, req.newPdfPath)) {
            out.error = QStringLiteral("output_diff_pdf совпадает с исходным PDF: перезапись ревизии запрещена.");
            return false;
        }
        if (!req.overwriteOutput && QFileInfo::exists(outPdf)) {
            out.error = QStringLiteral("Файл output_diff_pdf уже существует: %1").arg(outPdf);
            return false;
        }
    }
    out.oldPageCount = oldPdf.pageCount();
    out.newPageCount = newPdf.pageCount();

    QList<SheetInfo> olds, news;
    struct Side { QPdfDocument &pdf; QList<SheetInfo> &list; QString path; };
    for (const Side &side : {Side{oldPdf, olds, req.oldPdfPath}, Side{newPdf, news, req.newPdfPath}}) {
        const QList<AiPdfPageGeometry> geometry = AiPdfVectorExtractor::readPageGeometry(side.path);
        for (int i = 0; i < side.pdf.pageCount(); ++i) {
            if (AiToolCancellation::isCancelled()) {
                out.error = cancelled;
                return false;
            }
            SheetInfo s;
            if (!loadSheet(side.pdf, i, geometry, s)) {
                out.error = QStringLiteral("Не удалось отрисовать страницу %1 для сравнения.").arg(i + 1);
                return false;
            }
            side.list.append(s);
        }
    }

    const QString stagedPdf = outPdf.isEmpty() ? QString()
        : QFileInfo(outPdf).absolutePath() + QStringLiteral("/.aipdf_diff_%1.pdf").arg(QUuid::createUuid().toString(QUuid::Id128).left(10));
    if (!outPdf.isEmpty()) QDir().mkpath(QFileInfo(outPdf).absolutePath());
    AiOwnedTempFile stagedGuard(stagedPdf, !stagedPdf.isEmpty());
    std::unique_ptr<QPdfWriter> writer;
    QPainter painter;
    int redlinePages = 0;

    struct Ranked { double weight; int order; QString image; };
    QList<Ranked> ranked;
    const int maxImages = qBound(1, req.maxImages, 12);
    const int maxRegions = qBound(1, req.maxRegionsPerPage, 200);

    const QList<Pair> pairs = pairSheets(olds, news);
    for (const Pair &pr : pairs) {
        if (AiToolCancellation::isCancelled()) {
            if (painter.isActive()) painter.end();
            out.error = cancelled;
            return false;
        }
        AiPdfPageDiff pd;
        pd.oldPage = pr.oldIdx + 1;
        pd.newPage = pr.newIdx + 1;
        pd.matchedBy = pr.by;
        pd.similarity = pr.similarity;
        const SheetInfo &ref = pr.newIdx >= 0 ? news.at(pr.newIdx) : olds.at(pr.oldIdx);
        pd.sheetCode = ref.code;
        pd.pageMm = QRectF(0, 0, ref.sizePt.width() * kMmPerPt, ref.sizePt.height() * kMmPerPt);

        // One scale for both sheets: a changed format must show up as a change, not be stretched away.
        QSizeF maxPt = ref.sizePt;
        if (pr.oldIdx >= 0) maxPt = maxPt.expandedTo(olds.at(pr.oldIdx).sizePt);
        const double dpi = qMin<double>(qBound(72, req.renderDpi, 200), 3400.0 * 72.0 / qMax(maxPt.width(), maxPt.height()));
        const double pxPerMm = dpi / 25.4;
        auto render = [&](QPdfDocument &pdf, int idx) {
            const QSizeF pt = pdf.pagePointSize(idx);
            return renderOnWhite(pdf, idx, QSize(qMax(16, qRound(pt.width() * dpi / 72.0)), qMax(16, qRound(pt.height() * dpi / 72.0))));
        };
        const QImage oldImg = pr.oldIdx >= 0 ? render(oldPdf, pr.oldIdx) : QImage();
        const QImage newImg = pr.newIdx >= 0 ? render(newPdf, pr.newIdx) : QImage();
        if ((pr.oldIdx >= 0 && oldImg.isNull()) || (pr.newIdx >= 0 && newImg.isNull())) {
            if (painter.isActive()) painter.end();
            out.error = QStringLiteral("Не удалось отрисовать страницу %1 для сравнения.").arg(qMax(pd.newPage, pd.oldPage));
            return false;
        }

        QImage redline;
        if (pr.oldIdx >= 0 && pr.newIdx >= 0) {
            if (!comparePixels(oldPdf, pr.oldIdx, newPdf, pr.newIdx, oldImg, newImg, pxPerMm, maxRegions, pd, redline)) {
                if (painter.isActive()) painter.end();
                out.error = AiToolCancellation::isCancelled() ? cancelled
                    : QStringLiteral("Не удалось сравнить страницы %1 и %2.").arg(pd.oldPage).arg(pd.newPage);
                return false;
            }
            compareText(olds.at(pr.oldIdx), news.at(pr.newIdx), pd);
            const QSizeF a = olds.at(pr.oldIdx).sizePt, b = news.at(pr.newIdx).sizePt;
            const bool resized = qAbs(a.width() - b.width()) > 2.0 || qAbs(a.height() - b.height()) > 2.0;
            const bool same = pd.regionsTotal == 0 && pd.addedText.isEmpty() && pd.removedText.isEmpty() && !resized;
            pd.status = same ? QStringLiteral("unchanged") : QStringLiteral("changed");
            if (redline.isNull()) redline = newImg; // only text without a visible trace changed
            if (resized) {
                out.limitations.append(QStringLiteral("Формат листа изменён (стр. %1 → %2); листы совмещены по левому верхнему углу.")
                                           .arg(pd.oldPage).arg(pd.newPage));
            }
            if (pd.shiftXmm != 0.0 || pd.shiftYmm != 0.0) {
                out.limitations.append(QStringLiteral("Стр. %1 → %2: весь лист смещён на (%3; %4) мм, сравнение выполнено с учётом смещения.")
                                           .arg(pd.oldPage).arg(pd.newPage).arg(round2(pd.shiftXmm)).arg(round2(pd.shiftYmm)));
            }
            if (pd.regionsTotal > pd.regions.size()) {
                out.limitations.append(QStringLiteral("Стр. %1: показаны %2 крупнейших областей из %3.")
                                           .arg(pd.newPage).arg(pd.regions.size()).arg(pd.regionsTotal));
            }
        } else {
            const bool added = pr.newIdx >= 0;
            pd.status = added ? QStringLiteral("added") : QStringLiteral("removed");
            pd.changedPixelRatio = 1.0;
            pd.regionsTotal = 1;
            AiPdfDiffRegion r;
            r.number = 1;
            r.normalizedRect = QRectF(0, 0, 1, 1);
            r.rectMm = pd.pageMm;
            r.changedPixelRatio = 1.0;
            r.kind = pd.status;
            pd.regions.append(r);
            redline = solidInk(inkOf(added ? newImg : oldImg), added ? kAdded : kRemoved);
        }

        if (pd.status != QLatin1String("unchanged")) {
            if (req.includeImages) {
                // Edited sheets are more useful to look at than whole added or removed ones.
                const double w = pd.status == QLatin1String("changed") ? 1.0 + pd.changedPixelRatio : 0.5;
                auto pos = std::find_if(ranked.begin(), ranked.end(), [&](const Ranked &r) { return w > r.weight; });
                if (ranked.size() < maxImages || pos != ranked.end()) {
                    ranked.insert(pos, Ranked{w, int(out.pages.size()), pngDataUrl(redline)});
                    if (ranked.size() > maxImages) ranked.removeLast();
                }
            }
            if (!stagedPdf.isEmpty()) {
                const QSizeF pt(redline.width() * 72.0 / dpi, redline.height() * 72.0 / dpi);
                bool okPage = true;
                if (!writer) {
                    writer = std::make_unique<QPdfWriter>(stagedPdf);
                    writer->setResolution(qRound(dpi));
                    writer->setTitle(QStringLiteral("Redline: %1 → %2").arg(QFileInfo(req.oldPdfPath).fileName(),
                                                                          QFileInfo(req.newPdfPath).fileName()));
                    writer->setPageLayout(pageLayoutPt(pt));
                    okPage = painter.begin(writer.get());
                } else {
                    writer->setPageLayout(pageLayoutPt(pt));
                    okPage = writer->newPage();
                }
                if (!okPage) {
                    if (painter.isActive()) painter.end();
                    out.error = QStringLiteral("Не удалось записать Redline PDF: %1").arg(outPdf);
                    return false;
                }
                painter.drawImage(QRectF(0, 0, writer->width(), writer->height()), redline);
                ++redlinePages;
            }
        }
        out.pages.append(pd);
    }
    if (painter.isActive()) painter.end();
    writer.reset();

    out.identical = std::all_of(out.pages.cbegin(), out.pages.cend(), [](const AiPdfPageDiff &p) {
        return p.status == QLatin1String("unchanged") && p.matchedBy != QLatin1String("moved");
    });
    for (const Ranked &r : std::as_const(ranked)) {
        if (!r.image.isEmpty()) out.visionImages.append(r.image);
    }

    if (redlinePages > 0) {
        {
            // QPdfDocument::close() keeps the file open, and Windows then refuses to move it.
            QPdfDocument check;
            if (check.load(stagedPdf) != QPdfDocument::Error::None || check.pageCount() != redlinePages) {
                out.error = QStringLiteral("Проверка Redline PDF не пройдена: ожидалось %1 стр.").arg(redlinePages);
                return false;
            }
        }
        QString moveErr;
        if (!AiFileBoundaryPolicy::atomicReplaceFile(stagedPdf, outPdf, req.overwriteOutput, &moveErr)) {
            out.error = moveErr;
            return false;
        }
        out.outputDiffPdf = outPdf;
    } else if (!outPdf.isEmpty()) {
        out.limitations.append(QStringLiteral("Изменений нет, Redline PDF не создан."));
    }
    out.ok = true;
    return true;
}
