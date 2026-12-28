#include "AiPdfDocumentReader.h"
#include "AiPdfPreflight.h"
#include "AiPdfVectorExtractor.h"

#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiToolCancellation.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QLibrary>
#include <QPainter>
#include <QPdfDocument>
#include <QPdfDocumentRenderOptions>
#include <QPdfSelection>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QtMath>
#include <algorithm>
#include <initializer_list>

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

// ── Text geometry ───────────────────────────────────────────────────────────
struct PdfWord
{
    QString text;
    int start = 0;
    int line = 0;
    QRectF rect; // page points, top-left origin
};

QRectF unitedRect(const QRectF &a, const QRectF &b)
{
    if (a.isNull()) return b;
    if (b.isNull()) return a;
    return QRectF(QPointF(qMin(a.left(), b.left()), qMin(a.top(), b.top())),
                  QPointF(qMax(a.right(), b.right()), qMax(a.bottom(), b.bottom())));
}

/// Every QPdfDocument::getSelectionAtIndex() call reloads the page, so asking for each
/// character separately takes minutes on a dense drawing. PDFium already returns one
/// rectangle per text object: a single call for the whole page is enough when the
/// rectangles match characters or words one to one, and only ambiguous ranges are split.
/// Whether this QtPdf build reports text rectangles on the displayed sheet. Older versions
/// ignore /Rotate and the page box origin. Measured once on a page with a known answer.
bool qtPdfReportsDisplayedText()
{
    static const bool displayed = [] {
        const QByteArray body("BT /F1 10 Tf 0 1 -1 0 150 100 Tm (PROBE) Tj ET");
        const QList<QByteArray> objects = {
            "<< /Type /Catalog /Pages 2 0 R >>",
            "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
            "<< /Type /Page /Parent 2 0 R /Rotate 90 /MediaBox [50 50 350 650] /Contents 4 0 R "
            "/Resources << /Font << /F1 5 0 R >> >> >>",
            "<< /Length " + QByteArray::number(body.size()) + " >>\nstream\n" + body + "\nendstream",
            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"};
        QByteArray data("%PDF-1.4\n"), table;
        for (int i = 0; i < objects.size(); ++i) {
            table += QByteArray::number(data.size()).rightJustified(10, '0') + " 00000 n \n";
            data += QByteArray::number(i + 1) + " 0 obj\n" + objects.at(i) + "\nendobj\n";
        }
        const QByteArray start = QByteArray::number(data.size());
        data += "xref\n0 6\n0000000000 65535 f \n" + table + "trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n" + start + "\n%%EOF\n";
        QBuffer buffer(&data);
        QPdfDocument pdf;
        if (!buffer.open(QIODevice::ReadOnly)) return false;
        pdf.load(&buffer);
        if (pdf.pageCount() != 1) return false;
        // On the displayed 600 x 300 sheet the word starts 50 pt from the left, 100 pt from the top.
        // Newer versions map the corners through /Rotate and leave the rectangle with a negative size.
        const QRectF r = pdf.getAllText(0).boundingRectangle().normalized();
        return r.width() > r.height() && qAbs(r.left() - 50) < 5 && qAbs(r.bottom() - 100) < 5;
    }();
    return displayed;
}

QTransform textToDisplay(const AiPdfPageGeometry *g, const QSizeF &pagePt)
{
    if (!g || g->box.isEmpty() || pagePt.isEmpty()) return {};
    if (g->rotationDegrees == 0 && qAbs(g->box.left()) < 0.01 && qAbs(g->box.top()) < 0.01) return {};
    if (qtPdfReportsDisplayedText()) return {};
    const double w = g->box.width(), h = g->box.height();
    // Reported rectangle -> user space relative to the page box (Y up) -> displayed sheet (Y down).
    const QTransform user(1, 0, 0, -1, -g->box.left(), pagePt.height() - g->box.top());
    QTransform view(1, 0, 0, -1, 0, h);
    if (g->rotationDegrees == 90) view = QTransform(0, 1, 1, 0, 0, 0);
    else if (g->rotationDegrees == 180) view = QTransform(-1, 0, 0, 1, w, 0);
    else if (g->rotationDegrees == 270) view = QTransform(0, -1, -1, 0, h, w);
    const double shownW = g->rotationDegrees % 180 ? h : w;
    const double k = pagePt.width() / shownW;
    return user * view * QTransform::fromScale(k, k);
}

class PdfWordLocator
{
public:
    PdfWordLocator(QPdfDocument &pdf, int page, const QTransform &toDisplay)
        : mPdf(pdf), mPage(page), mToDisplay(toDisplay) { mClock.start(); }

    QList<PdfWord> locate(const QPdfSelection &all)
    {
        mText = all.text();
        int line = 0;
        for (int i = 0; i < mText.size();) {
            if (mText.at(i).isSpace()) {
                if (mText.at(i) == QLatin1Char('\n')) ++line;
                ++i;
                continue;
            }
            int e = i;
            // U+FFFE is a hyphen at the end of a line: the rest of the word is on the next one.
            while (e < mText.size() && !mText.at(e).isSpace() && (e == i || mText.at(e - 1).unicode() != 0xFFFE)) ++e;
            mWords.append(PdfWord{mText.mid(i, e - i).replace(QChar(0xFFFE), QLatin1Char('-')), i, line, {}});
            if (mText.at(e - 1).unicode() == 0xFFFE) ++line;
            i = e;
        }
        if (!mWords.isEmpty() && !assign(0, mWords.size(), rectsOf(all))) {
            split(0, mWords.size());
        }
        return mWords;
    }

    bool approximate() const { return mApproximate; }

private:
    static constexpr qint64 kBudgetMs = 6000;

    QList<QRectF> rectsOf(const QPdfSelection &sel) const
    {
        QList<QRectF> out;
        const QList<QPolygonF> polys = sel.bounds();
        out.reserve(polys.size());
        for (const QPolygonF &p : polys) out.append(mToDisplay.mapRect(p.boundingRect()));
        return out;
    }

    static bool plausible(const QRectF &r, int chars, double fontH)
    {
        const double h = qMax(fontH, qMin(r.width(), r.height()));
        return qMax(r.width(), r.height()) <= 1.9 * h * qMax(1, chars) + h;
    }

    bool assign(int a, int b, const QList<QRectF> &rects)
    {
        if (rects.isEmpty()) return false;
        if (b - a == 1) {
            QRectF u;
            for (const QRectF &r : rects) u = unitedRect(u, r);
            mWords[a].rect = u;
            return true;
        }
        int chars = 0;
        for (int i = a; i < b; ++i) chars += mWords.at(i).text.size();
        const bool perChar = rects.size() == chars;
        if (!perChar && rects.size() != b - a) return false;

        QList<double> heights;
        for (const QRectF &r : rects) heights.append(r.height());
        std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
        const double fontH = heights.at(heights.size() / 2);

        QList<QRectF> found;
        int k = 0;
        for (int i = a; i < b; ++i) {
            QRectF u = rects.at(k++);
            const int len = mWords.at(i).text.size();
            if (perChar) {
                for (int c = 1; c < len; ++c) u = unitedRect(u, rects.at(k++));
            }
            if (!plausible(u, len, fontH)) return false;
            found.append(u);
        }
        for (int i = a; i < b; ++i) mWords[i].rect = found.at(i - a);
        return true;
    }

    void query(int a, int b)
    {
        const int start = mWords.at(a).start;
        const int end = mWords.at(b - 1).start + mWords.at(b - 1).text.size();
        const QPdfSelection sel = mPdf.getSelectionAtIndex(mPage, start, end - start);
        const QList<QRectF> rects = rectsOf(sel);
        if (assign(a, b, rects)) return;
        if (b - a == 1) return;
        if (mClock.elapsed() > kBudgetMs) {
            interpolate(a, b, mToDisplay.mapRect(sel.boundingRectangle().normalized()));
            return;
        }
        split(a, b);
    }

    void split(int a, int b)
    {
        if (b - a <= 1) {
            query(a, b);
            return;
        }
        // Prefer line boundaries: text objects rarely cross them.
        if (mWords.at(a).line != mWords.at(b - 1).line) {
            for (int i = a; i < b;) {
                int e = i + 1;
                while (e < b && mWords.at(e).line == mWords.at(i).line) ++e;
                query(i, e);
                i = e;
            }
            return;
        }
        const int mid = a + (b - a) / 2;
        query(a, mid);
        query(mid, b);
    }

    void interpolate(int a, int b, const QRectF &r)
    {
        mApproximate = true;
        const int start = mWords.at(a).start;
        const int end = mWords.at(b - 1).start + mWords.at(b - 1).text.size();
        const double step = r.width() / qMax(1, end - start);
        for (int i = a; i < b; ++i) {
            const PdfWord &w = mWords.at(i);
            mWords[i].rect = QRectF(r.left() + step * (w.start - start), r.top(),
                                    step * w.text.size(), r.height());
        }
    }

    QPdfDocument &mPdf;
    int mPage;
    QTransform mToDisplay;
    QString mText;
    QList<PdfWord> mWords;
    QElapsedTimer mClock;
    bool mApproximate = false;
};

// ── Rows, cells, tables ─────────────────────────────────────────────────────
struct LayoutCell
{
    QString text;
    QRectF rect;
    int len = 0;
};
using LayoutRow = QList<LayoutCell>;

bool isVerticalText(const LayoutCell &c)
{
    return c.text.size() >= 3 && c.rect.height() > 1.6 * c.rect.width();
}

QTransform sidewaysFrame(int direction, const QSizeF &page);

/// A word whose digits stand one above the other, written with a slash; empty when there is no fraction.
/// `sideways` is the reading direction of the word: 0, 90 (up) or -90 (down).
QString stackedFraction(QPdfDocument &pdf, int page, const QTransform &toDisplay, int start, const QString &word, int sideways)
{
    if (word.size() > 40) return {};
    QList<QRectF> box; // in the reading frame, Y down
    for (int i = 0; i < word.size(); ++i) {
        const QRectF r = toDisplay.mapRect(pdf.getSelectionAtIndex(page, start + i, 1).boundingRectangle().normalized());
        box.append(sideways == 0 ? r : sidewaysFrame(sideways, QSizeF()).mapRect(r));
    }
    const auto group = [&](int a, int b) {
        QRectF u;
        for (int i = a; i < b; ++i) u = unitedRect(u, box.at(i));
        return u;
    };
    for (int a = 0; a < word.size(); ++a) {
        if (!word.at(a).isDigit()) continue;
        int end = a;
        while (end < word.size() && word.at(end).isDigit()) ++end;
        for (int b = end; b >= a + 2; --b) {
            for (int k = a + 1; k < b; ++k) {
                const QRectF p = group(a, k), q = group(k, b);
                const double h = qMin(p.height(), q.height());
                const double shared = qMin(p.right(), q.right()) - qMax(p.left(), q.left());
                if (h <= 0.0 || qMax(p.height(), q.height()) > 1.6 * h) continue;
                if (qAbs(p.center().y() - q.center().y()) < 0.9 * h || shared < 0.5 * qMin(p.width(), q.width())) continue;
                const QString first = word.mid(a, k - a), second = word.mid(k, b - k);
                const bool firstAbove = p.center().y() < q.center().y();
                const QString before = word.left(a), gap = a > 0 && before.back().isDigit() ? QStringLiteral(" ") : QString();
                return before + gap + (firstAbove ? first + QLatin1Char('/') + second : second + QLatin1Char('/') + first) + word.mid(b);
            }
        }
    }
    return {};
}

bool mayHoldFraction(const QString &word, const QRectF &r)
{
    static const QRegularExpression digits(QStringLiteral("\\d\\d"));
    const double cross = qMin(r.width(), r.height()), along = qMax(r.width(), r.height());
    // One line of glyphs is about 1.3 times higher than one advance; two lines are twice that.
    return word.contains(digits) && (word.size() <= 4 || cross > 1.7 * along / word.size());
}

/// Turns a page whose text reads upwards (90) or downwards (-90) so that it reads from left to right.
QTransform sidewaysFrame(int direction, const QSizeF &page)
{
    if (direction == 90) return QTransform(0, 1, -1, 0, page.height(), 0);
    if (direction == -90) return QTransform(0, -1, 1, 0, 0, page.width());
    return {};
}

QRectF rowBand(const LayoutRow &row)
{
    QRectF u;
    for (const LayoutCell &c : row) u = unitedRect(u, c.rect);
    return u;
}

/// Groups cells into visual rows (top to bottom, left to right). Glyph boxes are tight, so
/// rows are matched by vertical overlap instead of equal tops.
QList<LayoutRow> groupRows(QList<LayoutCell> cells)
{
    std::sort(cells.begin(), cells.end(), [](const LayoutCell &a, const LayoutCell &b) {
        const double ca = a.rect.center().y(), cb = b.rect.center().y();
        return ca != cb ? ca < cb : a.rect.left() < b.rect.left();
    });
    struct Band { double top; double bottom; LayoutRow cells; };
    QList<Band> bands;
    for (const LayoutCell &c : cells) {
        int best = -1;
        double bestOverlap = 0.0;
        for (int i = bands.size() - 1; i >= 0 && i >= bands.size() - 5; --i) {
            const Band &bd = bands.at(i);
            const double ov = qMin(bd.bottom, c.rect.bottom()) - qMax(bd.top, c.rect.top());
            const double minH = qMin(bd.bottom - bd.top, c.rect.height());
            if (ov >= 0.5 * minH && ov > bestOverlap) {
                bestOverlap = ov;
                best = i;
            }
        }
        if (best < 0) {
            bands.append(Band{c.rect.top(), c.rect.bottom(), LayoutRow{c}});
            continue;
        }
        Band &bd = bands[best];
        bd.cells.append(c);
        // A dash or a dot must not define the band; a normal glyph replaces it.
        if (c.rect.height() > bd.bottom - bd.top && c.rect.height() < 2.5 * qMax(1e-9, bd.bottom - bd.top)) {
            bd.top = c.rect.top();
            bd.bottom = c.rect.bottom();
        }
    }
    std::stable_sort(bands.begin(), bands.end(), [](const Band &a, const Band &b) {
        return a.top + a.bottom < b.top + b.bottom;
    });
    QList<LayoutRow> rows;
    for (Band &bd : bands) {
        std::stable_sort(bd.cells.begin(), bd.cells.end(), [](const LayoutCell &a, const LayoutCell &b) {
            return a.rect.left() < b.rect.left();
        });
        rows.append(bd.cells);
    }
    return rows;
}

/// Joins neighbouring words of a row; a gap above 1.3 character widths starts a new cell.
LayoutRow mergeRowWords(const LayoutRow &words)
{
    LayoutRow out;
    for (const LayoutCell &w : words) {
        if (!out.isEmpty()) {
            LayoutCell &p = out.last();
            const double h = qMax(p.rect.height(), w.rect.height());
            const double cw = qMax(0.45 * h, (p.rect.width() + w.rect.width()) / qMax(1, p.len + w.len));
            const bool vertical = isVerticalText(p) || isVerticalText(w);
            if (!vertical && w.rect.left() - p.rect.right() <= 1.3 * cw) {
                p.text += QLatin1Char(' ') + w.text;
                p.rect = unitedRect(p.rect, w.rect);
                p.len += w.len + 1;
                continue;
            }
        }
        out.append(w);
    }
    return out;
}

/// Text set in columns: every region is read column by column. Returns the reading order of the
/// cells and the cells that belong to columns. A table is not a column text: its cells do not
/// fill their width line after line.
QList<QList<int>> columnBlocks(const QList<LayoutCell> &cells, QRectF &region)
{
    QList<int> prose;
    for (int i = 0; i < cells.size(); ++i) if (cells.at(i).text.size() >= 15) prose.append(i);
    if (prose.size() < 10) return {};
    std::sort(prose.begin(), prose.end(), [&](int a, int b) { return cells.at(a).rect.left() < cells.at(b).rect.left(); });
    QList<QList<int>> groups;
    double edge = -1e9;
    for (int i : prose) {
        const QRectF &r = cells.at(i).rect;
        if (groups.isEmpty() || r.left() - edge > 1.2 * r.height()) { groups.append(QList<int>()); edge = r.left(); }
        groups.last().append(i);
    }
    QList<QList<int>> cols;
    QList<QRectF> boxes;
    for (QList<int> g : std::as_const(groups)) {
        // A heading across the sheet starts at the same edge as the first column.
        QList<double> widths;
        for (int i : std::as_const(g)) widths.append(cells.at(i).rect.width());
        std::nth_element(widths.begin(), widths.begin() + widths.size() / 2, widths.end());
        const double usual = widths.at(widths.size() / 2);
        g.removeIf([&](int i) { return cells.at(i).rect.width() > 1.25 * usual; });
        if (g.size() < 5) continue;
        QRectF box;
        for (int i : g) box = unitedRect(box, cells.at(i).rect);
        int full = 0;
        for (int i : g) full += cells.at(i).rect.width() >= 0.75 * box.width();
        if (full * 10 < g.size() * 7) continue;
        cols.append(g);
        boxes.append(box);
    }
    if (cols.size() < 2) return {};
    double top = -1e9, bottom = 1e9;
    region = QRectF();
    for (int c = 0; c < cols.size(); ++c) {
        if (c > 0 && boxes.at(c).left() <= boxes.at(c - 1).right()) return {};
        top = qMax(top, boxes.at(c).top());
        bottom = qMin(bottom, boxes.at(c).bottom());
        region = unitedRect(region, boxes.at(c));
    }
    if (bottom - top < 0.6 * region.height()) return {};
    // Short last lines and paragraph starts join the column they stand in; anything else spoils it.
    QList<QList<int>> out;
    for (int c = 0; c < cols.size(); ++c) out.append(QList<int>());
    for (int i = 0; i < cells.size(); ++i) {
        const QRectF &r = cells.at(i).rect;
        if (r.center().y() < region.top() || r.center().y() > region.bottom()) continue;
        int home = -1;
        for (int c = 0; c < boxes.size(); ++c) {
            if (r.left() >= boxes.at(c).left() - r.height() && r.right() <= boxes.at(c).right() + r.height()) home = c;
        }
        if (home < 0) return {};
        out[home].append(i);
    }
    return out;
}

struct LayoutTable
{
    QRectF bbox;
    int headerRow = -1;
    QList<QPair<double, double>> columns;
    QList<QStringList> rows;
    int firstRow = 0;
    int lastRow = 0;
};

/// Assigns row cells to columns in left-to-right order with the smallest total distance.
QList<int> assignColumns(const LayoutRow &row, const QList<QPair<double, double>> &cols)
{
    const int n = row.size(), m = cols.size();
    if (n == m) {
        QList<int> id;
        for (int i = 0; i < n; ++i) id.append(i);
        return id;
    }
    const double inf = 1e18;
    auto cost = [&](int i, int j) {
        const QRectF &r = row.at(i).rect;
        const double gap = qMax(r.left(), cols.at(j).first) - qMin(r.right(), cols.at(j).second);
        const double centre = qAbs(r.center().x() - 0.5 * (cols.at(j).first + cols.at(j).second));
        return (gap > 0.0 ? gap * 10.0 : 0.0) + centre;
    };
    QList<QList<double>> dp(n + 1, QList<double>(m + 1, inf));
    for (int j = 0; j <= m; ++j) dp[0][j] = 0.0;
    for (int i = 1; i <= n; ++i) {
        for (int j = i; j <= m; ++j) {
            dp[i][j] = qMin(dp[i][j - 1], dp[i - 1][j - 1] + cost(i - 1, j - 1));
        }
    }
    if (n <= 0) return {};
    QList<int> res(n, 0);
    int j = m;
    for (int i = n; i >= 1; --i) {
        while (j > i && dp[i][j] == dp[i][j - 1]) --j;
        res[i - 1] = --j;
    }
    return res;
}

LayoutTable buildTable(const QList<LayoutRow> &rows, int from, int to)
{
    LayoutTable t;
    t.firstRow = from;
    t.lastRow = to;
    int anchor = from;
    for (int i = from; i <= to; ++i) {
        t.bbox = unitedRect(t.bbox, rowBand(rows.at(i)));
        if (rows.at(i).size() > rows.at(anchor).size()) anchor = i;
    }
    for (const LayoutCell &c : rows.at(anchor)) t.columns.append({c.rect.left(), c.rect.right()});

    // Full rows map one to one and show the real extent of each column first.
    for (int i = from; i <= to; ++i) {
        const LayoutRow &row = rows.at(i);
        if (row.size() != t.columns.size()) continue;
        bool aligned = true;
        for (int k = 0; k < row.size() && aligned; ++k) {
            const double prevR = k > 0 ? t.columns.at(k - 1).second : -1e18;
            const double nextL = k + 1 < row.size() ? t.columns.at(k + 1).first : 1e18;
            aligned = row.at(k).rect.right() > prevR && row.at(k).rect.left() < nextL;
        }
        if (!aligned) continue;
        for (int k = 0; k < row.size(); ++k) {
            t.columns[k].first = qMin(t.columns[k].first, row.at(k).rect.left());
            t.columns[k].second = qMax(t.columns[k].second, row.at(k).rect.right());
        }
    }
    for (int i = from; i <= to; ++i) {
        QStringList line;
        for (int k = 0; k < t.columns.size(); ++k) line.append(QString());
        const QList<int> map = assignColumns(rows.at(i), t.columns);
        for (int k = 0; k < map.size(); ++k) line[map.at(k)] = rows.at(i).at(k).text;
        t.rows.append(line);
    }
    // A line that only continues cells of the line above, set closer than the rows of the table, is a wrap.
    QList<double> pitches;
    for (int i = from + 1; i <= to; ++i) pitches.append(rowBand(rows.at(i)).center().y() - rowBand(rows.at(i - 1)).center().y());
    if (pitches.size() >= 3) {
        QList<double> sorted = pitches;
        std::sort(sorted.begin(), sorted.end());
        const double usual = sorted.at(sorted.size() / 2);
        for (qsizetype i = t.rows.size() - 2; i >= 1; --i) {
            if (pitches.at(i) > 0.8 * usual || pitches.at(i) >= 0.8 * pitches.at(i - 1)) continue;
            const QStringList line = t.rows.at(i), below = t.rows.at(i + 1);
            bool wrap = line.first().isEmpty() && !below.first().isEmpty();
            for (int k = 0; k < line.size(); ++k) wrap = wrap && (line.at(k).isEmpty() || !below.at(k).isEmpty());
            if (!wrap) continue;
            for (int k = 0; k < line.size(); ++k) {
                if (!line.at(k).isEmpty()) t.rows[i + 1][k] = line.at(k) + QLatin1Char(' ') + below.at(k);
            }
            t.rows.removeAt(i);
            pitches[i - 1] += pitches.at(i);
            pitches.removeAt(i);
            if (from + i < anchor) --anchor;
        }
        for (qsizetype i = t.rows.size() - 1; i >= 1; --i) {
            if (pitches.at(i - 1) > 0.8 * usual) continue;
            const QStringList line = t.rows.at(i), above = t.rows.at(i - 1);
            // The first line of a centred cell stands closer to the row below it than to the row above.
            if (i < pitches.size() && i + 1 < t.rows.size() && pitches.at(i) < 0.8 * pitches.at(i - 1)) continue;
            bool wrap = line.first().isEmpty();
            for (int k = 0; k < line.size(); ++k) wrap = wrap && (line.at(k).isEmpty() || !above.at(k).isEmpty() || i == 1);
            if (!wrap) continue;
            for (int k = 0; k < line.size(); ++k) {
                if (!line.at(k).isEmpty()) t.rows[i - 1][k] = (above.at(k) + QLatin1Char(' ') + line.at(k)).trimmed();
            }
            t.rows.removeAt(i);
            if (i < pitches.size()) pitches[i - 1] += pitches.at(i);
            pitches.removeAt(qMin(i, pitches.size() - 1));
            if (from + i <= anchor) --anchor;
        }
    }
    int alpha = 0;
    for (const LayoutCell &c : rows.at(anchor)) {
        for (const QChar ch : c.text) {
            if (ch.isLetter()) { ++alpha; break; }
        }
    }
    if (anchor - from <= 2 && alpha * 2 > rows.at(anchor).size()) t.headerRow = anchor - from;
    return t;
}

/// Cells centred in their row put wrapped lines half a line above and below the rest of the row. Such lines
/// overlap the row in height, which lines of different rows never do, so they are joined to it.
QList<LayoutRow> joinCentredWraps(const QList<LayoutRow> &rows)
{
    const auto shift = [](const LayoutRow &a, const LayoutRow &b) {
        double h = 1e18;
        for (const LayoutCell &c : a + b) h = qMin(h, c.rect.height());
        return qAbs(rowBand(a).center().y() - rowBand(b).center().y()) / qMax(0.1, h);
    };
    const auto absorb = [](LayoutRow &row, const LayoutRow &line, bool above) {
        for (const LayoutCell &c : line) {
            int hit = -1;
            for (int k = 0; k < row.size() && hit < 0; ++k) {
                const QRectF &r = row.at(k).rect;
                if (qMin(r.right(), c.rect.right()) > qMax(r.left(), c.rect.left())) hit = k;
            }
            if (hit < 0) {
                int at = 0;
                while (at < row.size() && row.at(at).rect.left() < c.rect.left()) ++at;
                row.insert(at, c);
                continue;
            }
            LayoutCell &to = row[hit];
            to.text = above ? c.text + QLatin1Char(' ') + to.text : to.text + QLatin1Char(' ') + c.text;
            to.rect = to.rect.united(c.rect);
            to.len = to.text.size();
        }
    };
    QList<LayoutRow> out;
    for (int i = 0; i < rows.size(); ++i) {
        LayoutRow row = rows.at(i);
        const bool anchor = row.size() >= 2;
        const bool up = anchor && !out.isEmpty() && i > 0 && out.last().size() < row.size() &&
                        out.last().size() == rows.at(i - 1).size() && shift(rows.at(i - 1), row) < 1.1;
        const bool down = anchor && i + 1 < rows.size() && rows.at(i + 1).size() < row.size() && shift(row, rows.at(i + 1)) < 1.1;
        if (up) absorb(row, out.takeLast(), true);
        if (down) absorb(row, rows.at(++i), false);
        out.append(row);
    }
    return out;
}

QList<LayoutTable> findTables(const QList<LayoutRow> &source)
{
    QList<LayoutTable> out;
    const QList<LayoutRow> rows = joinCentredWraps(source);
    QList<double> pitches;
    for (int i = 1; i < rows.size(); ++i) {
        if (rows.at(i).size() >= 2 && rows.at(i - 1).size() >= 2) {
            pitches.append(rowBand(rows.at(i)).center().y() - rowBand(rows.at(i - 1)).center().y());
        }
    }
    if (pitches.isEmpty()) return out;
    std::nth_element(pitches.begin(), pitches.begin() + pitches.size() / 2, pitches.end());
    const double maxGap = 2.6 * pitches.at(pitches.size() / 2);

    for (int i = 0; i < rows.size();) {
        if (rows.at(i).size() < 2) { ++i; continue; }
        int last = i, multi = 1, widest = rows.at(i).size();
        for (int k = i + 1; k < rows.size() && k - last <= 2; ++k) {
            if (rowBand(rows.at(k)).center().y() - rowBand(rows.at(k - 1)).center().y() > maxGap) break;
            if (rows.at(k).size() >= 2) {
                last = k;
                ++multi;
                widest = qMax(widest, int(rows.at(k).size()));
            }
        }
        // Trailing one-cell rows (a position that has only a name) still belong to the table.
        while (last + 1 < rows.size() && multi >= 2 && rows.at(last + 1).size() == 1 && widest >= 3 &&
               rowBand(rows.at(last + 1)).center().y() - rowBand(rows.at(last)).center().y() <= 0.6 * maxGap) {
            ++last;
        }
        if (multi >= 3 || (multi >= 2 && widest >= 3)) out.append(buildTable(rows, i, last));
        i = last + 1;
    }
    return out;
}

QList<LayoutRow> layoutRows(const QList<AiPdfTextFragment> &fragments)
{
    QList<LayoutCell> cells;
    for (const AiPdfTextFragment &f : fragments) {
        const QString t = f.text.simplified();
        if (t.isEmpty() || f.region.normalizedRect.isEmpty()) continue;
        // Work in points: normalized axes have different scales on a non-square page.
        const double w = f.region.pageWidthPt > 0 ? f.region.pageWidthPt : 1.0;
        const double h = f.region.pageHeightPt > 0 ? f.region.pageHeightPt : 1.0;
        const QRectF n = f.region.normalizedRect;
        cells.append(LayoutCell{t, QRectF(n.x() * w, n.y() * h, n.width() * w, n.height() * h), int(t.size())});
    }
    QList<LayoutRow> rows;
    for (const LayoutRow &r : groupRows(cells)) rows.append(mergeRowWords(r));
    return rows;
}

QJsonObject normRectJson(const QRectF &ptRect, double w, double h)
{
    return QJsonObject{
        {QStringLiteral("x"), ptRect.x() / w},
        {QStringLiteral("y"), ptRect.y() / h},
        {QStringLiteral("width"), ptRect.width() / w},
        {QStringLiteral("height"), ptRect.height() / h}
    };
}

// ── Ruled specifications ────────────────────────────────────────────────────
/// Horizontal and vertical ruling lines of a page in displayed millimetres, Y down.
struct Rulings
{
    QList<QLineF> h, v; // dx >= 0, dy >= 0

    explicit Rulings(const AiPdfVectorPage &page)
    {
        const auto add = [&](QPointF a, QPointF b) {
            a.setY(page.pageMm.height() - a.y());
            b.setY(page.pageMm.height() - b.y());
            if (qAbs(a.y() - b.y()) < 0.15 && qAbs(a.x() - b.x()) >= 2.0) h.append(QLineF(qMin(a.x(), b.x()), a.y(), qMax(a.x(), b.x()), a.y()));
            else if (qAbs(a.x() - b.x()) < 0.15 && qAbs(a.y() - b.y()) >= 2.0) v.append(QLineF(a.x(), qMin(a.y(), b.y()), a.x(), qMax(a.y(), b.y())));
        };
        for (const AiPdfVectorEntity &e : page.entities) {
            if (e.kind == AiPdfVectorEntity::Kind::Text || e.points.size() < 2) continue;
            for (int i = 1; i < e.points.size(); ++i) add(e.points.at(i - 1), e.points.at(i));
            if (e.closed) add(e.points.last(), e.points.first());
        }
    }

    /// The cell around a point; empty when it is not closed on all four sides.
    QRectF cellAt(const QPointF &p) const
    {
        constexpr double tol = 0.4;
        double l = -1e9, r = 1e9, t = -1e9, b = 1e9;
        for (const QLineF &s : v) {
            if (p.y() < s.y1() - tol || p.y() > s.y2() + tol) continue;
            if (s.x1() <= p.x()) l = qMax(l, s.x1());
            else r = qMin(r, s.x1());
        }
        for (const QLineF &s : h) {
            if (p.x() < s.x1() - tol || p.x() > s.x2() + tol) continue;
            if (s.y1() <= p.y()) t = qMax(t, s.y1());
            else b = qMin(b, s.y1());
        }
        if (l < -1e8 || r > 1e8 || t < -1e8 || b > 1e8) return {};
        return QRectF(QPointF(l, t), QPointF(r, b));
    }
};

/// Specification tables with ruling lines, read cell by cell: a value wrapped inside its cell stays
/// one value. Fragments that went into a table are removed from `body`.
QJsonArray readRuledSpecTables(const QString &path, int pageNumber, QList<AiPdfTextFragment> &body, int sideways)
{
    QJsonArray out;
    const auto maybeQuantity = [](const QString &t) {
        const QString s = t.toLower();
        return s.startsWith(QStringLiteral("кол")) || s.startsWith(QLatin1String("qty")) || s.startsWith(QLatin1String("quant"));
    };
    if (!std::any_of(body.begin(), body.end(), [&](const AiPdfTextFragment &f) { return maybeQuantity(f.text); }) &&
        findTables(layoutRows(body)).isEmpty()) return out;
    AiPdfVectorRequest req;
    req.pdfPath = path;
    req.pageNumber = pageNumber;
    req.includeText = false;
    AiPdfVectorPage page;
    if (!AiPdfVectorExtractor::extractPage(req, page) || page.pageMm.isEmpty()) return out;
    if (sideways != 0) {
        const double w = page.pageMm.width(), h = page.pageMm.height();
        for (AiPdfVectorEntity &e : page.entities) {
            for (QPointF &p : e.points) p = sideways > 0 ? QPointF(p.y(), w - p.x()) : QPointF(h - p.y(), p.x());
        }
        page.pageMm.transpose();
    }
    const Rulings lines(page);
    if (lines.h.size() < 3 || lines.v.size() < 2) return out;

    struct Piece { QString text; QRectF mm; int source; };
    QList<Piece> pieces;
    for (int i = 0; i < body.size(); ++i) {
        const QRectF n = body.at(i).region.normalizedRect;
        pieces.append(Piece{body.at(i).text.simplified(), QRectF(n.x() * page.pageMm.width(), n.y() * page.pageMm.height(),
                                                                n.width() * page.pageMm.width(), n.height() * page.pageMm.height()), i});
    }
    QSet<int> used;
    const auto cellText = [&](const QRectF &cell, const QList<int> &among) {
        QList<LayoutCell> in;
        for (int i : among) {
            if (cell.contains(pieces.at(i).mm.center())) in.append(LayoutCell{pieces.at(i).text, pieces.at(i).mm, 1});
        }
        QStringList t;
        for (const LayoutRow &row : groupRows(in)) for (const LayoutCell &c : row) t.append(c.text);
        return t.join(QLatin1Char(' '));
    };
    QList<int> all; // top to bottom, so that a table is found by its header
    for (int i = 0; i < pieces.size(); ++i) all.append(i);
    std::stable_sort(all.begin(), all.end(), [&](int a, int b) { return pieces.at(a).mm.top() < pieces.at(b).mm.top(); });

    // Reads the cells between the header `head` and the row `bands` and takes their text out of the body.
    const auto readGrid = [&](const QList<QRectF> &head, const QList<QRectF> &bands) {
        const QRectF box(bands.first().topLeft(), bands.last().bottomRight());
        QList<int> inside;
        const int before = int(pieces.size());
        for (int k = 0; k < before; ++k) {
            if (!box.contains(pieces.at(k).mm.center())) continue;
            used.insert(pieces.at(k).source);
            // Neighbouring short values can come as one fragment ("шт. 4"): cut it at the ruling line.
            Piece rest = pieces.at(k);
            for (const QRectF &c : head) {
                const double cut = c.right() - rest.mm.left();
                if (cut < 1.0 || rest.mm.right() - c.right() < 1.0) continue;
                const double at = cut / rest.mm.width() * rest.text.size();
                int space = -1;
                for (int s = int(rest.text.indexOf(QLatin1Char(' '))); s >= 0; s = int(rest.text.indexOf(QLatin1Char(' '), s + 1))) {
                    if (space < 0 || qAbs(s - at) < qAbs(space - at)) space = s;
                }
                if (space < 0) break;
                pieces.append(Piece{rest.text.left(space), QRectF(rest.mm.topLeft(), QPointF(c.right() - 0.01, rest.mm.bottom())), rest.source});
                inside.append(int(pieces.size()) - 1);
                rest.text = rest.text.mid(space + 1);
                rest.mm.setLeft(c.right() + 0.01);
            }
            pieces.append(rest);
            inside.append(int(pieces.size()) - 1);
        }
        QJsonArray rows;
        for (const QRectF &band : bands) {
            QList<int> mine;
            for (int k : inside) {
                const double cy = pieces.at(k).mm.center().y();
                if (cy >= band.top() && cy < band.bottom()) mine.append(k);
            }
            if (mine.isEmpty()) continue;
            QJsonArray row;
            for (const QRectF &c : head) row.append(cellText(QRectF(c.left(), band.top(), c.width(), band.height()), mine));
            rows.append(row);
        }
        QJsonArray cols;
        for (int c = 0; c < head.size(); ++c) {
            cols.append(QJsonObject{{QStringLiteral("index"), c},
                                    {QStringLiteral("x0"), head.at(c).left() / page.pageMm.width()},
                                    {QStringLiteral("x1"), head.at(c).right() / page.pageMm.width()},
                                    {QStringLiteral("header"), rows.first().toArray().at(c)}});
        }
        out.append(QJsonObject{{QStringLiteral("bbox"), normRectJson(box, page.pageMm.width(), page.pageMm.height())},
                               {QStringLiteral("column_count"), int(head.size())},
                               {QStringLiteral("row_count"), int(rows.size())},
                               {QStringLiteral("header_row_index"), 0},
                               {QStringLiteral("ruled"), true},
                               {QStringLiteral("columns"), cols},
                               {QStringLiteral("rows"), rows}});
    };

    for (int i : std::as_const(all)) {
        if (used.contains(pieces.at(i).source) || !maybeQuantity(pieces.at(i).text)) continue;
        const QRectF qty = lines.cellAt(pieces.at(i).mm.center());
        if (qty.isEmpty()) continue;
        const auto role = [&](const QRectF &cell) { return AiExcelProEngine::classifySpecHeader(cellText(cell, all).toLower()); };
        if (role(qty) != QLatin1String("qty")) continue;
        // Header cells to both sides of the quantity cell.
        QList<QRectF> head{qty};
        for (int side : {-1, 1}) {
            for (int guard = 0; guard < 64; ++guard) {
                const QRectF edge = side < 0 ? head.first() : head.last();
                const QRectF next = lines.cellAt(QPointF(side < 0 ? edge.left() - 0.6 : edge.right() + 0.6, qty.center().y()));
                if (next.width() < 2.0 || qAbs(next.bottom() - qty.bottom()) > 1.0) break;
                if (side < 0) head.prepend(next); else head.append(next);
            }
        }
        QRectF name;
        for (const QRectF &c : head) {
            const QString r = role(c);
            if (r == QLatin1String("name") || (r == QLatin1String("mark") && name.isEmpty())) name = c;
        }
        if (name.isEmpty()) continue;

        // Rows go down while the name and quantity cells keep their sides.
        QList<QRectF> bands{QRectF(head.first().left(), qty.top(), head.last().right() - head.first().left(), qty.height())};
        while (bands.size() < 5000) {
            const double y = bands.last().bottom() + 0.6;
            const QRectF n = lines.cellAt(QPointF(name.center().x(), y)), q = lines.cellAt(QPointF(qty.center().x(), y));
            if (n.isEmpty() || q.isEmpty() || qAbs(n.bottom() - q.bottom()) > 0.6 || qAbs(q.left() - qty.left()) > 0.6 ||
                qAbs(q.right() - qty.right()) > 0.6 || qAbs(n.left() - name.left()) > 0.6 || qAbs(n.right() - name.right()) > 0.6 ||
                n.bottom() <= y) {
                break;
            }
            bands.append(QRectF(bands.first().left(), bands.last().bottom(), bands.first().width(), n.bottom() - bands.last().bottom()));
        }
        if (bands.size() < 2) continue;

        readGrid(head, bands);
    }

    // Any other ruled table: a grid of at least 3 columns and 3 rows without merged cells, mostly filled.
    for (int i : std::as_const(all)) {
        if (used.contains(pieces.at(i).source)) continue;
        const QRectF first = lines.cellAt(pieces.at(i).mm.center());
        if (first.isEmpty()) continue;
        QList<QRectF> head{first};
        for (int side : {-1, 1}) {
            for (int guard = 0; guard < 64; ++guard) {
                const QRectF edge = side < 0 ? head.first() : head.last();
                const QRectF next = lines.cellAt(QPointF(side < 0 ? edge.left() - 0.6 : edge.right() + 0.6, first.center().y()));
                if (next.width() < 2.0 || qAbs(next.bottom() - first.bottom()) > 0.6 || qAbs(next.top() - first.top()) > 0.6) break;
                if (side < 0) head.prepend(next); else head.append(next);
            }
        }
        if (head.size() < 3) continue;
        QList<QRectF> bands{QRectF(head.first().left(), first.top(), head.last().right() - head.first().left(), first.height())};
        while (bands.size() < 5000) {
            const double y = bands.last().bottom() + 0.6;
            double bottom = 0.0;
            bool same = true;
            for (const QRectF &h : std::as_const(head)) {
                const QRectF cell = lines.cellAt(QPointF(h.center().x(), y));
                if (bottom <= 0.0) bottom = cell.bottom();
                same = same && !cell.isEmpty() && qAbs(cell.left() - h.left()) < 0.6 && qAbs(cell.right() - h.right()) < 0.6 &&
                       qAbs(cell.bottom() - bottom) < 0.6;
                if (!same) break;
            }
            if (!same || bottom <= y) break;
            bands.append(QRectF(bands.first().left(), bands.last().bottom(), bands.first().width(), bottom - bands.last().bottom()));
        }
        if (bands.size() < 3) continue;
        int filled = 0, headed = 0;
        for (qsizetype b = 0; b < bands.size() && b < 40; ++b) {
            for (const QRectF &h : std::as_const(head)) {
                const bool text = !cellText(QRectF(h.left(), bands.at(b).top(), h.width(), bands.at(b).height()), all).isEmpty();
                filled += text;
                headed += text && b == 0;
            }
        }
        if (headed * 10 < head.size() * 6 || filled * 10 < head.size() * qMin<qsizetype>(40, bands.size()) * 4) continue;
        readGrid(head, bands);
    }
    if (!used.isEmpty()) {
        QList<AiPdfTextFragment> rest;
        for (int i = 0; i < body.size(); ++i) if (!used.contains(i)) rest.append(body.at(i));
        body = rest;
    }
    return out;
}

// ── Title block ─────────────────────────────────────────────────────────────
QString titleLabelField(const QString &text)
{
    static const QHash<QString, QString> map = [] {
        QHash<QString, QString> m;
        auto add = [&m](const char *field, std::initializer_list<const char *> labels) {
            for (const char *l : labels) m.insert(QString::fromUtf8(l), QLatin1String(field));
        };
        add("code", {"обозначение", "шифр", "номер документа", "номер чертежа", "document number", "document no",
                     "doc no", "drawing number", "drawing no", "dwg no", "dwg number", "drg no",
                     "identification number"});
        add("title", {"наименование", "title", "drawing title", "document title", "название"});
        add("sheet", {"лист", "sheet", "sheet no", "sheet number"});
        add("sheets_total", {"листов", "sheets", "number of sheets", "no of sheets", "total sheets"});
        add("scale", {"масштаб", "scale"});
        add("stage", {"стадия", "лит", "литера", "stage", "phase", "document status", "status"});
        add("organization", {"организация", "company", "legal owner", "owner", "organization", "organisation"});
        add("revision", {"rev", "revision", "revision index", "ревизия"});
        return m;
    }();
    QString k = text.toLower().simplified();
    k.remove(QLatin1Char('.'));
    while (!k.isEmpty() && (k.endsWith(QLatin1Char(':')) || k.endsWith(QLatin1Char(' ')))) k.chop(1);
    return map.value(k);
}

bool titleValueFits(const QString &field, const QString &v)
{
    static const QRegularExpression num(QStringLiteral("^\\d{1,4}(?:\\.\\d{1,3})?$"));
    static const QRegularExpression scale(QStringLiteral("^(?:\\d+(?:[.,]\\d+)?\\s*[:/]\\s*\\d+(?:[.,]\\d+)?|NTS|N\\.T\\.S\\.?|FULL|б/м|-|—)$"),
                                          QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression digit(QStringLiteral("\\d"));
    static const QRegularExpression letter(QStringLiteral("\\p{L}"));
    static const QRegularExpression ratio(QStringLiteral("^\\d{1,4}\\s*/\\s*\\d{1,4}$"));
    if (field == QLatin1String("sheet")) return num.match(v).hasMatch() || ratio.match(v).hasMatch();
    if (field == QLatin1String("sheets_total")) return num.match(v).hasMatch();
    if (field == QLatin1String("scale")) return scale.match(v).hasMatch();
    if (field == QLatin1String("stage")) return v.size() <= 24 && letter.match(v).hasMatch();
    if (field == QLatin1String("revision")) return v.size() <= 6;
    if (field == QLatin1String("code")) return v.size() >= 3 && digit.match(v).hasMatch();
    return v.size() >= 3 && letter.match(v).hasMatch();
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

QString unmappedFontWarning(int page, const AiPdfPageNotes &n)
{
    return QStringLiteral("Страница %1: %2 из %3 знаков набраны шрифтом без таблицы символов — прочитанный текст может не совпадать "
                          "с напечатанным, сверьте его с изображением страницы.").arg(page).arg(n.unmappedGlyphs).arg(n.glyphs);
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
        {QStringLiteral("structured_tables"), structuredTables},
        {QStringLiteral("title_block_fields"), titleBlockFields},
        {QStringLiteral("combined_text"), combinedText},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)}
    };
    if (!titleBlockFields.isEmpty()) {
        obj.insert(QStringLiteral("title_block_rect"), normRectJson(titleBlockRect, 1.0, 1.0));
        obj.insert(QStringLiteral("title_block_inferred_fields"), QJsonArray::fromStringList(titleBlockInferredFields));
    }
    if (!annotations.isEmpty()) obj.insert(QStringLiteral("annotations"), annotations);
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

bool AiPdfDocumentReader::ensurePdfRuntime(QString *errOut)
{
#ifdef Q_OS_WIN
#ifdef _DEBUG
    const QString dll = QStringLiteral("Qt6Pdfd");
#else
    const QString dll = QStringLiteral("Qt6Pdf");
#endif
    QLibrary lib(dll);
    if (!lib.load()) {
        if (errOut) {
            const QString app = AiHostRegistry::host()->appIdentity().hostExecutableName;
            *errOut = QStringLiteral("Для работы с PDF требуется библиотека %1.dll рядом с %2.")
                          .arg(dll, app.isEmpty() ? QCoreApplication::applicationName() : app);
        }
        return false;
    }
#else
    // Qt6::Pdf is an ordinary link dependency here: without it the process would not start.
    Q_UNUSED(errOut);
#endif
    return true;
}

QList<AiPdfTextFragment> AiPdfDocumentReader::extractTextLayer(QPdfDocument &pdf,
                                                               int pageIndex0,
                                                               const QString &documentSha256,
                                                               int rotationDegrees,
                                                               bool *approximateOut,
                                                               const AiPdfPageGeometry *geometry,
                                                               int *sidewaysOut)
{
    if (sidewaysOut) *sidewaysOut = 0;
    QList<AiPdfTextFragment> out;
    const QSizeF ptSize = pdf.pagePointSize(pageIndex0);
    const QPdfSelection allText = pdf.getAllText(pageIndex0);
    if (allText.text().trimmed().isEmpty()) return out;
    const QTransform toDisplay = textToDisplay(geometry, ptSize);
    PdfWordLocator locator(pdf, pageIndex0, toDisplay);
    QList<LayoutCell> words;
    const QList<PdfWord> located = locator.locate(allText);
    for (const PdfWord &w : located) {
        QRectF r = w.rect;
        if (r.width() <= 0.0) r.setWidth(0.1);
        if (r.height() <= 0.0) r.setHeight(0.1);
        words.append(LayoutCell{w.text, r, int(w.text.size())});
    }
    if (approximateOut) *approximateOut = locator.approximate();

    // Words written along the vertical: whole sheets drawn sideways, notes beside the frame.
    QList<bool> upright(words.size(), true);
    int turnedChars = 0, plainChars = 0, longest = -1;
    for (int i = 0; i < words.size(); ++i) {
        const LayoutCell &c = words.at(i);
        if (isVerticalText(c)) {
            upright[i] = false;
            turnedChars += c.len;
            if (longest < 0 || c.len > words.at(longest).len) longest = i;
        } else if (c.len >= 3) {
            plainChars += c.len;
        }
    }
    int direction = 0;
    if (longest >= 0) {
        const auto charAt = [&](int at) {
            return toDisplay.mapRect(pdf.getSelectionAtIndex(pageIndex0, at, 1).boundingRectangle().normalized()).center().y();
        };
        const PdfWord &w = located.at(longest);
        direction = charAt(w.start) >= charAt(w.start + int(w.text.size()) - 1) ? 90 : -90;
    }
    const bool sideways = turnedChars >= 10 && turnedChars > 3 * plainChars;
    if (sidewaysOut && sideways) *sidewaysOut = direction;
    if (sideways) {
        upright.fill(false);
    } else if (longest >= 0) {
        // Short words ("12", "of") follow the turned word they continue.
        for (bool grown = true; grown;) {
            grown = false;
            for (int i = 0; i < words.size(); ++i) {
                if (!upright.at(i) || words.at(i).len >= 3) continue;
                const QRectF &r = words.at(i).rect;
                for (int k = 0; k < words.size(); ++k) {
                    if (upright.at(k)) continue;
                    const QRectF &q = words.at(k).rect;
                    const double shared = qMin(r.right(), q.right()) - qMax(r.left(), q.left());
                    const double gap = qMax(r.top(), q.top()) - qMin(r.bottom(), q.bottom());
                    if (shared < 0.6 * r.width() || r.width() > 1.3 * q.width() || gap < 0.0 || gap > 0.7 * q.width()) continue;
                    upright[i] = false;
                    grown = true;
                    break;
                }
            }
        }
    }
    const QTransform frame = sidewaysFrame(direction, ptSize), back = frame.inverted();
    QElapsedTimer clock;
    clock.start();
    for (int i = 0; i < words.size() && clock.elapsed() < 3000; ++i) {
        const QRectF r = upright.at(i) ? words.at(i).rect : frame.mapRect(words.at(i).rect);
        if (!mayHoldFraction(words.at(i).text, r) || r.height() < 1.2 * r.width() / words.at(i).len) continue;
        const QString f = stackedFraction(pdf, pageIndex0, toDisplay, located.at(i).start, words.at(i).text, upright.at(i) ? 0 : direction);
        if (!f.isEmpty()) words[i].text = f;
    }
    QList<LayoutCell> plain, turned;
    for (int i = 0; i < words.size(); ++i) {
        if (upright.at(i)) { plain.append(words.at(i)); continue; }
        turned.append(LayoutCell{words.at(i).text, frame.mapRect(words.at(i).rect), words.at(i).len});
    }
    QList<LayoutRow> merged;
    for (const LayoutRow &row : groupRows(plain)) merged.append(mergeRowWords(row));
    for (const LayoutRow &row : groupRows(turned)) {
        LayoutRow line = mergeRowWords(row);
        for (LayoutCell &c : line) c.rect = back.mapRect(c.rect);
        merged.append(line);
    }
    for (const LayoutRow &row : std::as_const(merged)) {
        for (const LayoutCell &cell : row) {
            AiPdfTextFragment f;
            f.text = cell.text;
            f.source = QStringLiteral("text_layer");
            f.region.documentSha256 = documentSha256;
            f.region.pageNumber = pageIndex0 + 1;
            f.region.rotationDegrees = rotationDegrees;
            f.region.pageWidthPt = ptSize.width();
            f.region.pageHeightPt = ptSize.height();
            f.region.normalizedRect = pagePointToNormalized(cell.rect, ptSize);
            if (f.region.normalizedRect.isEmpty()) f.region.normalizedRect = QRectF(0.0, 0.0, 1.0, 1.0);
            out.append(f);
        }
    }
    return out;
}

QJsonArray AiPdfDocumentReader::reconstructTables(const QList<AiPdfTextFragment> &fragments)
{
    QJsonArray out;
    if (fragments.isEmpty()) return out;
    const double pw = qMax(1.0, fragments.first().region.pageWidthPt);
    const double ph = qMax(1.0, fragments.first().region.pageHeightPt);
    const QList<LayoutTable> tables = findTables(layoutRows(fragments));
    for (const LayoutTable &t : tables) {
        QJsonArray cols;
        for (int c = 0; c < t.columns.size(); ++c) {
            cols.append(QJsonObject{
                {QStringLiteral("index"), c},
                {QStringLiteral("x0"), t.columns.at(c).first / pw},
                {QStringLiteral("x1"), t.columns.at(c).second / pw},
                {QStringLiteral("header"), t.headerRow >= 0 ? t.rows.at(t.headerRow).at(c) : QString()}
            });
        }
        QJsonArray rows;
        for (const QStringList &r : t.rows) rows.append(QJsonArray::fromStringList(r));
        out.append(QJsonObject{
            {QStringLiteral("index"), out.size()},
            {QStringLiteral("bbox"), normRectJson(t.bbox, pw, ph)},
            {QStringLiteral("column_count"), int(t.columns.size())},
            {QStringLiteral("row_count"), int(t.rows.size())},
            {QStringLiteral("header_row_index"), t.headerRow},
            {QStringLiteral("columns"), cols},
            {QStringLiteral("rows"), rows}
        });
    }
    return out;
}

QJsonObject AiPdfDocumentReader::detectTitleBlock(const QList<AiPdfTextFragment> &fragments,
                                                  const QSizeF &pagePtSize,
                                                  QRectF *normRectOut,
                                                  QStringList *inferredFieldsOut)
{
    if (normRectOut) *normRectOut = QRectF();
    if (inferredFieldsOut) inferredFieldsOut->clear();
    const double pw = pagePtSize.width(), ph = pagePtSize.height();
    if (fragments.isEmpty() || pw <= 0.0 || ph <= 0.0) return {};

    // GOST 2.104 (185x55 mm), ISO 7200 (180 mm wide) and the ASME Y14.1 blocks all fit here.
    constexpr double kPtPerMm = 72.0 / 25.4;
    const QRectF zone(qMax(0.0, pw - 205.0 * kPtPerMm), qMax(ph * 0.5, ph - 85.0 * kPtPerMm), pw, ph);
    LayoutRow cells;
    for (const LayoutRow &row : layoutRows(fragments)) {
        for (const LayoutCell &c : row) {
            if (zone.contains(c.rect.center())) cells.append(c);
        }
    }
    if (cells.isEmpty()) return {};

    QHash<QString, QString> found;
    QHash<QString, double> score;
    QRectF bounds;
    int labelHits = 0;
    QList<bool> used(cells.size(), false);
    auto offer = [&](const QString &field, const QString &value, double s, const QRectF &r) {
        if (!titleValueFits(field, value) || s <= score.value(field, 0.0)) return;
        found.insert(field, value);
        score.insert(field, s);
        bounds = unitedRect(bounds, r);
    };

    QStringList labels;
    for (const LayoutCell &c : cells) labels.append(titleLabelField(c.text));

    // "SHEET 1 OF 3", "Лист 1 из 5", "Sheet 2/7"
    static const QRegularExpression ofRe(
        QStringLiteral("^(?:sheet|лист|page)\\s*[:№]?\\s*(\\d+)\\s*(?:of|из|/)\\s*(\\d+)$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression inlineRe(QStringLiteral("^([\\p{L} .]{2,24}?)\\s*[:№]\\s*(\\S.*)$"),
                                             QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression inlineNumRe(QStringLiteral("^(\\p{L}+)\\s+(\\d\\S*)$"),
                                                QRegularExpression::UseUnicodePropertiesOption);

    for (int i = 0; i < cells.size(); ++i) {
        const LayoutCell &c = cells.at(i);
        const auto mo = ofRe.match(c.text);
        if (mo.hasMatch()) {
            offer(QStringLiteral("sheet"), mo.captured(1), 9.0, c.rect);
            offer(QStringLiteral("sheets_total"), mo.captured(2), 9.0, c.rect);
            used[i] = true;
            ++labelHits;
            continue;
        }
        if (labels.at(i).isEmpty()) {
            for (const QRegularExpression *re : {&inlineRe, &inlineNumRe}) {
                const auto m = re->match(c.text);
                const QString field = m.hasMatch() ? titleLabelField(m.captured(1)) : QString();
                if (field.isEmpty()) continue;
                offer(field, m.captured(2).trimmed(), 8.0, c.rect);
                used[i] = true;
                ++labelHits;
                break;
            }
            continue;
        }

        used[i] = true;
        // "Лист" is also a heading of the change table; the real one shares a row with its peers.
        int peers = 0;
        for (int k = 0; k < cells.size(); ++k) {
            if (k == i || labels.at(k).isEmpty() || labels.at(k) == labels.at(i)) continue;
            if (qAbs(cells.at(k).rect.center().y() - c.rect.center().y()) <= c.rect.height()) ++peers;
        }
        int bestIdx = -1;
        double bestScore = 0.0;
        for (int k = 0; k < cells.size(); ++k) {
            if (k == i || !labels.at(k).isEmpty() || !titleValueFits(labels.at(i), cells.at(k).text)) continue;
            const QRectF &v = cells.at(k).rect;
            const double h = qMax(c.rect.height(), 5.0);
            const double dy = v.center().y() - c.rect.center().y();
            const double overlap = qMin(v.right(), c.rect.right()) - qMax(v.left(), c.rect.left());
            double s = 0.0;
            if (dy > 0.4 * h && v.top() - c.rect.bottom() <= 12.0 * kPtPerMm &&
                overlap > -0.6 * qMin(v.width(), c.rect.width())) {
                s = 6.0 - (v.top() - c.rect.bottom()) / (12.0 * kPtPerMm) * 3.0 + (overlap > 0 ? 1.0 : 0.0);
            } else if (qAbs(dy) <= 0.6 * h && v.left() >= c.rect.right() - 1.0 &&
                       v.left() - c.rect.right() <= 25.0 * kPtPerMm) {
                bool blocked = false;
                for (int q = 0; q < cells.size() && !blocked; ++q) {
                    const QRectF &o = cells.at(q).rect;
                    blocked = q != i && q != k && qAbs(o.center().y() - c.rect.center().y()) <= 0.6 * h &&
                              o.left() > c.rect.right() - 1.0 && o.right() < v.left() + 1.0;
                }
                if (!blocked) s = 4.0 - (v.left() - c.rect.right()) / (25.0 * kPtPerMm) * 2.0;
            }
            if (s > bestScore) {
                bestScore = s;
                bestIdx = k;
            }
        }
        if (bestIdx >= 0) {
            ++labelHits;
            offer(labels.at(i), cells.at(bestIdx).text, bestScore + 0.5 * qMin(peers, 3),
                  unitedRect(c.rect, cells.at(bestIdx).rect));
        }
    }

    const QStringList ratio = found.value(QStringLiteral("sheet")).split(QLatin1Char('/'));
    if (ratio.size() == 2) {
        found.insert(QStringLiteral("sheet"), ratio.at(0).trimmed());
        if (!found.contains(QStringLiteral("sheets_total"))) {
            found.insert(QStringLiteral("sheets_total"), ratio.at(1).trimmed());
        }
    }

    // GOST 21.101 prints neither "шифр" nor "наименование": recognize them by their form.
    static const QRegularExpression codeRe(
        QStringLiteral("^(?=.*\\d)[\\p{Lu}\\d]+(?:[-./][\\p{L}\\d]+)+$"),
        QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression dateRe(QStringLiteral("^\\d{1,4}[./-]\\d{1,2}(?:[./-]\\d{1,4})?$"));
    static const QRegularExpression scaleRe(QStringLiteral("^\\d{1,3}\\s*:\\s*\\d{1,5}$"));
    static const QRegularExpression orgRe(
        QStringLiteral("(?:^|[\\s\"«])(?:ООО|ОАО|ПАО|ЗАО|АО|ИП|ГУП|МУП|ФГУП|НИИ|LLC|Ltd|Inc|GmbH|Corp|Co|S\\.A|B\\.V)(?:[\\s\"«.,]|$)"),
        QRegularExpression::UseUnicodePropertiesOption);
    auto infer = [&](const QString &field, int idx) {
        if (idx < 0) return;
        found.insert(field, cells.at(idx).text);
        used[idx] = true;
        bounds = unitedRect(bounds, cells.at(idx).rect);
        if (inferredFieldsOut) inferredFieldsOut->append(field);
    };
    for (int i = 0; i < cells.size(); ++i) {
        for (auto it = found.constBegin(); it != found.constEnd(); ++it) {
            if (it.value() == cells.at(i).text) used[i] = true;
        }
    }
    auto tallest = [&](auto accept) {
        int best = -1;
        for (int i = 0; i < cells.size(); ++i) {
            if (used.at(i) || isVerticalText(cells.at(i)) || !accept(cells.at(i).text)) continue;
            if (best < 0 || cells.at(i).rect.height() > cells.at(best).rect.height() * 1.05) best = i;
        }
        return best;
    };
    if (labelHits >= 1 && !found.contains(QStringLiteral("code"))) {
        infer(QStringLiteral("code"), tallest([&](const QString &t) {
            return t.size() >= 4 && codeRe.match(t).hasMatch() && !dateRe.match(t).hasMatch();
        }));
    }
    if (labelHits < 2 && !(labelHits == 1 && found.contains(QStringLiteral("code")))) {
        if (inferredFieldsOut) inferredFieldsOut->clear();
        return {};
    }
    if (!found.contains(QStringLiteral("scale"))) {
        infer(QStringLiteral("scale"), tallest([&](const QString &t) { return scaleRe.match(t).hasMatch(); }));
    }
    if (!found.contains(QStringLiteral("organization"))) {
        infer(QStringLiteral("organization"), tallest([&](const QString &t) { return orgRe.match(t).hasMatch(); }));
    }
    if (!found.contains(QStringLiteral("title"))) {
        infer(QStringLiteral("title"), tallest([&](const QString &t) {
            int letters = 0;
            for (const QChar ch : t) letters += ch.isLetter() ? 1 : 0;
            return letters >= 8 && t.contains(QLatin1Char(' '));
        }));
    }

    QJsonObject out;
    for (auto it = found.constBegin(); it != found.constEnd(); ++it) out.insert(it.key(), it.value());
    if (normRectOut) {
        *normRectOut = QRectF(bounds.x() / pw, bounds.y() / ph, bounds.width() / pw, bounds.height() / ph);
    }
    return out;
}

QString AiPdfDocumentReader::pageText(QPdfDocument &pdf, int pageIndex0, bool *incompleteOut)
{
    if (incompleteOut) *incompleteOut = false;
    QString text = pdf.getAllText(pageIndex0).text();
    static const QRegularExpression candidate(QStringLiteral("\\S*\\d\\d\\S*"));
    QElapsedTimer clock;
    clock.start();
    QList<QPair<QPair<int, int>, QString>> fixes;
    auto it = candidate.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        if (clock.elapsed() > 1500) {
            if (incompleteOut) *incompleteOut = !fixes.isEmpty();
            break;
        }
        const int start = int(m.capturedStart());
        const QRectF r = pdf.getSelectionAtIndex(pageIndex0, start, int(m.capturedLength())).boundingRectangle().normalized();
        if (!mayHoldFraction(m.captured(), r)) continue;
        // One glyph tells the reading direction: digits are higher than wide.
        QString fixed;
        for (int direction : {0, 90, -90}) {
            const QTransform frame = sidewaysFrame(direction, QSizeF());
            int upright = 0;
            for (int i = 0; i < m.capturedLength(); ++i) {
                const QChar ch = m.captured().at(i);
                if (!ch.isDigit() || ch == QLatin1Char('1')) continue;
                const QRectF g = frame.mapRect(pdf.getSelectionAtIndex(pageIndex0, start + i, 1).boundingRectangle().normalized());
                upright += g.height() > g.width() ? 1 : -1;
            }
            if (upright <= 0) continue;
            if (direction != 0) {
                // Up or down: letters of the word, or of the line around it, run that way.
                const QRectF a = pdf.getSelectionAtIndex(pageIndex0, qMax(0, start - 6), 1).boundingRectangle().normalized();
                const QRectF b = pdf.getSelectionAtIndex(pageIndex0, start + int(m.capturedLength()) - 1, 1).boundingRectangle().normalized();
                if ((a.center().y() >= b.center().y()) != (direction == 90)) continue;
            }
            fixed = stackedFraction(pdf, pageIndex0, QTransform(), start, m.captured(), direction);
            break;
        }
        if (!fixed.isEmpty()) fixes.append({{start, int(m.capturedLength())}, fixed});
    }
    for (qsizetype i = fixes.size() - 1; i >= 0; --i) text.replace(fixes.at(i).first.first, fixes.at(i).first.second, fixes.at(i).second);
    return text;
}

bool AiPdfDocumentReader::hasInkMarks(const QImage &onWhite, double pxPerMm)
{
    if (onWhite.isNull() || pxPerMm <= 0.0) return false;
    const QImage g = onWhite.convertToFormat(QImage::Format_Grayscale8);
    // Cells of 1 mm that hold ink; three in touch are a mark.
    const int cell = qMax(1, qRound(pxPerMm));
    const int cols = g.width() / cell + 1, rows = g.height() / cell + 1;
    QList<int> ink(qsizetype(cols) * rows, 0);
    for (int y = 0; y < g.height(); ++y) {
        const uchar *l = g.constScanLine(y);
        int *row = ink.data() + qsizetype(y / cell) * cols;
        for (int x = 0; x < g.width(); ++x) if (l[x] < 215) ++row[x / cell];
    }
    QList<bool> seen(ink.size(), false);
    for (qsizetype i = 0; i < ink.size(); ++i) {
        if (seen.at(i) || ink.at(i) < 2) continue;
        QList<qsizetype> stack{i};
        seen[i] = true;
        int size = 0;
        while (!stack.isEmpty()) {
            const qsizetype at = stack.takeLast();
            if (++size >= 3) return true;
            const int cx = int(at % cols), cy = int(at / cols);
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = cx + dx, ny = cy + dy;
                    if (nx < 0 || ny < 0 || nx >= cols || ny >= rows) continue;
                    const qsizetype to = qsizetype(ny) * cols + nx;
                    if (seen.at(to) || ink.at(to) < 2) continue;
                    seen[to] = true;
                    stack.append(to);
                }
            }
        }
    }
    return false;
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

QImage AiPdfDocumentReader::renderPage(QPdfDocument &pdf, int pageIndex0, const QSize &sheetPx, int rotationDegrees, const QRect &clip)
{
    QPdfDocumentRenderOptions options;
    options.setRenderFlags(QPdfDocumentRenderOptions::RenderFlag::Annotations);
    options.setRotation(toQtPdfRotation(rotationDegrees));
    const QRect sheet(QPoint(0, 0), sheetPx);
    if (clip.isNull() || clip == sheet) return compositeOnWhite(pdf.render(pageIndex0, sheetPx, options));
    QImage out(clip.size(), QImage::Format_RGB32);
    out.fill(Qt::white);
    const QRect part = clip.intersected(sheet);
    if (part.isEmpty()) return out;
    options.setScaledSize(sheetPx);
    options.setScaledClipRect(part);
    const QImage img = pdf.render(pageIndex0, part.size(), options);
    if (img.isNull()) return {};
    QPainter p(&out);
    p.drawImage(part.topLeft() - clip.topLeft(), img);
    p.end();
    return out;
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

    if (!ensurePdfRuntime(&out.error)) {
        out.complete = false;
        return false;
    }

    const AiPdfPreflight preflight = AiPdfPreflight::check(req.filePath);
    if (!preflight.fatal.isEmpty()) {
        out.error = preflight.fatal;
        out.complete = false;
        return false;
    }
    out.limitations += preflight.warnings;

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

    const QList<AiPdfPageGeometry> geometry = AiPdfVectorExtractor::readPageGeometry(rawBytes);

    const QHash<int, AiPdfPageNotes> notes = AiPdfVectorExtractor::readPageNotes(rawBytes, selectedIndices);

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

        const AiPdfPageGeometry *geo = geometry.size() == out.totalPages ? &geometry.at(pageIdx) : nullptr;
        AiPdfPageContent pc;
        pc.pageNumber = pageIdx + 1;
        pc.pageWidthPt = ptSize.width();
        pc.pageHeightPt = ptSize.height();
        pc.rotationDegrees = (req.rotationDegrees >= 0)
                                 ? viewRotation
                                 : geo ? geo->rotationDegrees : detectPdfPageRotation(rawBytes, pageIdx);

        out.selectedPages.append(pc.pageNumber);

        // 1. Text layer: locate words, group them into rows and split rows into cells by gaps
        QList<AiPdfTextFragment> textLayerFrags;
        bool approximate = false;
        int sideways = 0;
        for (const AiPdfTextFragment &f : extractTextLayer(pdf, pageIdx, out.documentSha256, pc.rotationDegrees, &approximate, geo, &sideways)) {
            if (cropNorm.isEmpty() || !f.region.normalizedRect.intersected(cropNorm).isEmpty()) textLayerFrags.append(f);
        }
        const AiPdfPageNotes extra = notes.value(pageIdx);
        QStringList comments;
        for (const AiPdfPageNotes::Note &n : extra.notes) {
            if (!cropNorm.isEmpty() && n.normalizedRect.intersected(cropNorm).isEmpty()) continue;
            if (n.kind == QLatin1String("form_field") && !n.normalizedRect.isEmpty()) {
                AiPdfTextFragment f;
                f.text = n.text;
                f.source = n.kind;
                f.region.documentSha256 = out.documentSha256;
                f.region.pageNumber = pc.pageNumber;
                f.region.rotationDegrees = pc.rotationDegrees;
                f.region.pageWidthPt = ptSize.width();
                f.region.pageHeightPt = ptSize.height();
                f.region.normalizedRect = n.normalizedRect;
                textLayerFrags.append(f);
                continue;
            }
            pc.annotations.append(QJsonObject{{QStringLiteral("type"), n.kind}, {QStringLiteral("author"), n.title},
                                              {QStringLiteral("text"), n.text}, {QStringLiteral("rect"), normRectJson(n.normalizedRect, 1.0, 1.0)}});
            comments.append(QStringLiteral("[Примечание%1] %2").arg(n.title.isEmpty() ? QString() : QStringLiteral(", ") + n.title, n.text));
        }
        if (extra.unmappedGlyphs > 0) {
            pc.limitations.append(QStringLiteral("page_%1_font_without_character_codes").arg(pc.pageNumber));
            out.limitations.append(unmappedFontWarning(pc.pageNumber, extra));
            out.complete = false;
        }
        if (approximate) {
            pc.limitations.append(QStringLiteral("page_%1_word_positions_approximate").arg(pc.pageNumber));
            out.limitations.append(QStringLiteral("Страница %1: положение части слов оценено приближённо; "
                                                  "границы столбцов проверьте по изображению.").arg(pc.pageNumber));
        }
        pc.hasTextLayer = !textLayerFrags.isEmpty();

        // 2. Render full page at requested DPI + viewRotation
        const QSize fullRenderSize = computeRenderPixelSize(ptSize, renderDpi, viewRotation);
        QImage fullRendered = renderPage(pdf, pageIdx, fullRenderSize, viewRotation);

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
        pc.hasVisualInk = totalInkRatio >= 0.0010 || (totalInkRatio > 0.0 && hasInkMarks(targetImg, renderDpi / 25.4));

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

        // 7. Canonical reading order. Rows are clustered first: a "nearly equal y" comparator
        // is not a strict weak ordering and must not be passed to std::sort.
        // A sheet drawn sideways is laid out in its own reading frame and turned back at the end.
        const QTransform frame = sidewaysFrame(sideways, ptSize);
        const QSizeF flow = sideways != 0 ? ptSize.transposed() : ptSize;
        const auto turnNorm = [](const QTransform &m, const QRectF &n, const QSizeF &from, const QSizeF &to) {
            const QRectF r = m.mapRect(QRectF(n.x() * from.width(), n.y() * from.height(), n.width() * from.width(), n.height() * from.height()));
            return QRectF(r.x() / to.width(), r.y() / to.height(), r.width() / to.width(), r.height() / to.height());
        };
        if (sideways != 0) {
            for (AiPdfTextFragment &f : pc.fragments) {
                f.region.normalizedRect = turnNorm(frame, f.region.normalizedRect, ptSize, flow);
                std::swap(f.region.pageWidthPt, f.region.pageHeightPt);
            }
        }
        QStringList lines;
        QSet<int> columnFragments; // indices into the ordered pc.fragments
        {
            QList<LayoutCell> cells, turned; // `len` carries the fragment index
            for (int i = 0; i < pc.fragments.size(); ++i) {
                const AiPdfTextFragment &f = pc.fragments.at(i);
                const QRectF n = f.region.normalizedRect;
                const LayoutCell c{f.text, QRectF(n.x() * flow.width(), n.y() * flow.height(),
                                                  n.width() * flow.width(), n.height() * flow.height()), i};
                if (isVerticalText(c)) turned.append(c); else cells.append(c);
            }
            QList<AiPdfTextFragment> ordered;
            const auto take = [&](const QList<LayoutCell> &part, bool column) {
                for (const LayoutRow &row : groupRows(part)) {
                    QStringList line;
                    for (const LayoutCell &c : row) {
                        if (column) columnFragments.insert(int(ordered.size()));
                        ordered.append(pc.fragments.at(c.len));
                        if (!ordered.last().text.isEmpty()) line.append(ordered.last().text);
                    }
                    if (!line.isEmpty()) lines.append(line.join(QLatin1Char(' ')));
                }
            };
            QRectF region;
            const QList<QList<int>> columns = columnBlocks(cells, region);
            if (columns.isEmpty()) {
                take(cells, false);
            } else {
                QList<LayoutCell> above, below;
                for (const LayoutCell &c : std::as_const(cells)) {
                    if (c.rect.center().y() < region.top()) above.append(c);
                    else if (c.rect.center().y() > region.bottom()) below.append(c);
                }
                take(above, false);
                for (const QList<int> &col : columns) {
                    QList<LayoutCell> part;
                    for (int i : col) part.append(cells.at(i));
                    take(part, true);
                }
                take(below, false);
            }
            // Notes written along the vertical come after the text they stand beside.
            std::stable_sort(turned.begin(), turned.end(), [](const LayoutCell &a, const LayoutCell &b) { return a.rect.left() < b.rect.left(); });
            for (const LayoutCell &c : std::as_const(turned)) take({c}, false);
            pc.fragments = ordered;
        }

        // 8. Title block first: its cells must not leak into the columns of a table above it
        pc.titleBlockFields = detectTitleBlock(pc.fragments, flow, &pc.titleBlockRect, &pc.titleBlockInferredFields);
        QList<AiPdfTextFragment> body;
        double textLeft = 1.0, textRight = 0.0; // of horizontal text: turned notes outside it are not table cells
        const auto isTurned = [](const AiPdfTextFragment &f) {
            const QRectF n = f.region.normalizedRect;
            return isVerticalText(LayoutCell{f.text, QRectF(0, 0, n.width() * f.region.pageWidthPt, n.height() * f.region.pageHeightPt), 0});
        };
        for (const AiPdfTextFragment &f : std::as_const(pc.fragments)) {
            if (isTurned(f)) continue;
            textLeft = qMin(textLeft, f.region.normalizedRect.left());
            textRight = qMax(textRight, f.region.normalizedRect.right());
        }
        for (int i = 0; i < pc.fragments.size(); ++i) {
            const AiPdfTextFragment &f = pc.fragments.at(i);
            if (columnFragments.contains(i)) continue;
            if (isTurned(f) && (f.region.normalizedRect.right() <= textLeft || f.region.normalizedRect.left() >= textRight)) continue;
            const QPointF c = f.region.normalizedRect.center();
            const bool inBlock = !pc.titleBlockRect.isEmpty() && c.y() >= pc.titleBlockRect.top() - 0.002 &&
                                 c.x() * flow.width() >= flow.width() - 205.0 * 72.0 / 25.4;
            if (!inBlock) body.append(f);
        }
        const QJsonArray ruled = pc.hasTextLayer ? readRuledSpecTables(req.filePath, pc.pageNumber, body, sideways) : QJsonArray();
        QList<QJsonObject> tables;
        for (const QJsonArray &group : {ruled, reconstructTables(body)}) {
            for (const QJsonValue &t : group) tables.append(t.toObject());
        }
        std::stable_sort(tables.begin(), tables.end(), [](const QJsonObject &a, const QJsonObject &b) {
            return a.value(QStringLiteral("bbox")).toObject().value(QStringLiteral("y")).toDouble() <
                   b.value(QStringLiteral("bbox")).toObject().value(QStringLiteral("y")).toDouble();
        });
        for (QJsonObject t : tables) {
            t.insert(QStringLiteral("index"), pc.structuredTables.size());
            pc.structuredTables.append(t);
        }
        QList<bool> emitted(pc.structuredTables.size(), false);
        for (const LayoutRow &row : layoutRows(pc.fragments)) {
            const double cy = rowBand(row).center().y() / qMax(1.0, flow.height());
            int tableIdx = -1;
            for (int t = 0; t < pc.structuredTables.size(); ++t) {
                const QJsonObject bb = pc.structuredTables.at(t).toObject().value(QStringLiteral("bbox")).toObject();
                const double top = bb.value(QStringLiteral("y")).toDouble();
                if (cy >= top && cy <= top + bb.value(QStringLiteral("height")).toDouble()) tableIdx = t;
            }
            if (tableIdx < 0) {
                QJsonArray flat;
                for (const LayoutCell &c : row) flat.append(c.text);
                pc.tableRows.append(flat);
            } else if (!emitted.at(tableIdx)) {
                emitted[tableIdx] = true;
                const QJsonArray rows = pc.structuredTables.at(tableIdx).toObject().value(QStringLiteral("rows")).toArray();
                for (const QJsonValue &rv : rows) pc.tableRows.append(rv);
            }
        }

        if (sideways != 0) {
            const QTransform back = frame.inverted();
            for (AiPdfTextFragment &f : pc.fragments) {
                f.region.normalizedRect = turnNorm(back, f.region.normalizedRect, flow, ptSize);
                std::swap(f.region.pageWidthPt, f.region.pageHeightPt);
            }
            if (!pc.titleBlockRect.isEmpty()) pc.titleBlockRect = turnNorm(back, pc.titleBlockRect, flow, ptSize);
            for (int t = 0; t < pc.structuredTables.size(); ++t) {
                QJsonObject table = pc.structuredTables.at(t).toObject();
                const QJsonObject b = table.value(QStringLiteral("bbox")).toObject();
                const QRectF shown = turnNorm(back, QRectF(b.value(QStringLiteral("x")).toDouble(), b.value(QStringLiteral("y")).toDouble(),
                                                           b.value(QStringLiteral("width")).toDouble(), b.value(QStringLiteral("height")).toDouble()), flow, ptSize);
                table.insert(QStringLiteral("bbox"), normRectJson(shown, 1.0, 1.0));
                table.insert(QStringLiteral("reading_direction"), sideways > 0 ? QStringLiteral("up") : QStringLiteral("down"));
                pc.structuredTables.replace(t, table);
            }
        }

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

        lines += comments;
        pc.combinedText = lines.join(QChar('\n'));
        out.pages.append(pc);
    }

    out.ok = true;
    return true;
}
