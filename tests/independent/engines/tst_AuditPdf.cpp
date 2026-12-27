// Independent audit of the PDF engine: reading, tables, revision comparison, PDF to DXF/DWG, merging, volumes, scans.
//
// Every input PDF is written by the small writer below from known coordinates, so the expected value is the number that
// went into the file (1 pt = 25.4/72 mm, ISO 32000-1 8.3.2). Results are read back with QtPdf (PDFium) or with the plain
// DXF reader below, not with the engine. The same cases were first run on files of PyMuPDF, pikepdf and reportlab
// (docs/audit/PDF.md); this file keeps the ones that matter without any Python dependency.
#include "AiCadOfficeEngine.h"
#include "AiDeliverableEngine.h"
#include "AiDwgEngine.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiPdfVectorExtractor.h"
#include "documents/AiPdfVisualDiffEngine.h"
#include "documents/AiRasterToCadVectorizer.h"
#include "documents/AiVolumeReleaseAssembler.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPdfBookmarkModel>
#include <QPdfDocument>
#include <QPdfSelection>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

namespace {

constexpr double kMm = 72.0 / 25.4;

QByteArray n(double v) { return QByteArray::number(v, 'f', 4); }

/// Minimal PDF 1.7 file with a classic cross-reference table.
struct Pdf
{
    QList<QByteArray> objs{QByteArray(), QByteArray()}; // 1 = catalog, 2 = page tree
    QList<int> pages;
    QByteArray catalog;
    int add(const QByteArray &body) { objs.append(body); return int(objs.size()); }
    static QByteArray streamOf(const QByteArray &dict, const QByteArray &data)
    {
        return "<< " + dict + " /Length " + QByteArray::number(data.size()) + " >>\nstream\n" + data + "\nendstream";
    }
    /// Size in millimetres. `extra` goes into the page dictionary, `res` into its resources.
    int page(double wMm, double hMm, const QByteArray &content, const QByteArray &extra = {}, const QByteArray &res = {})
    {
        const int c = add(streamOf({}, content));
        const int p = add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + n(wMm * kMm) + ' ' + n(hMm * kMm) + "] /Contents " + ref(c) +
                          " /Resources << /Font << /F1 << /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >> >> " +
                          res + " >> " + extra + " >>");
        pages.append(p);
        return p;
    }
    static QByteArray ref(int id) { return QByteArray::number(id) + " 0 R"; }
    QByteArray data()
    {
        objs[0] = "<< /Type /Catalog /Pages 2 0 R " + catalog + " >>";
        QByteArray kids;
        for (int p : pages) kids += ref(p) + ' ';
        objs[1] = "<< /Type /Pages /Kids [" + kids + "] /Count " + QByteArray::number(pages.size()) + " >>";
        QByteArray d("%PDF-1.7\n%\xE2\xE3\xCF\xD3\n"), table;
        for (int i = 0; i < objs.size(); ++i) {
            table += QByteArray::number(d.size()).rightJustified(10, '0') + " 00000 n \n";
            d += QByteArray::number(i + 1) + " 0 obj\n" + objs.at(i) + "\nendobj\n";
        }
        const QByteArray at = QByteArray::number(d.size()), size = QByteArray::number(objs.size() + 1);
        return d + "xref\n0 " + size + "\n0000000000 65535 f \n" + table + "trailer\n<< /Size " + size + " /Root 1 0 R " + trailer +
               ">>\nstartxref\n" + at + "\n%%EOF\n";
    }
    QByteArray trailer;
    QString save(const QString &path)
    {
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) qFatal("cannot write %s", qPrintable(path));
        f.write(data());
        return path;
    }
};

// Content helpers, millimetres, origin in the lower left corner.
QByteArray P(double x, double y) { return n(x * kMm) + ' ' + n(y * kMm) + ' '; }
QByteArray width(double mm) { return n(mm * kMm) + " w\n"; }
QByteArray line(double x0, double y0, double x1, double y1) { return P(x0, y0) + "m " + P(x1, y1) + "l S\n"; }
QByteArray text(double x, double y, double sizePt, const QByteArray &s) { return "BT /F1 " + n(sizePt) + " Tf " + P(x, y) + "Td (" + s + ") Tj ET\n"; }
QByteArray textUp(double x, double y, double sizePt, const QByteArray &s)
{
    return "BT /F1 " + n(sizePt) + " Tf 0 1 -1 0 " + P(x, y) + "Tm (" + s + ") Tj ET\n";
}
QByteArray circle(double x, double y, double r)
{
    const double k = 0.5522847498 * r;
    return P(x + r, y) + "m " + P(x + r, y + k) + P(x + k, y + r) + P(x, y + r) + "c " + P(x - k, y + r) + P(x - r, y + k) + P(x - r, y) + "c " +
           P(x - r, y - k) + P(x - k, y - r) + P(x, y - r) + "c " + P(x + k, y - r) + P(x + r, y - k) + P(x + r, y) + "c h ";
}

/// A digit drawn as strokes, the way plotters write SHX text: seven segments, height h.
QByteArray strokeDigits(double x, double y, double h, const QByteArray &digits)
{
    static const char *const seg[10] = {"abcdef", "bc", "abged", "abgcd", "fgbc", "afgcd", "afgedc", "abc", "abcdefg", "abcdfg"};
    const double w = 0.55 * h;
    QByteArray c = width(0.1 * h) + "1 J\n";
    for (char d : digits) {
        for (const char *s = seg[d - '0']; *s; ++s) {
            switch (*s) {
            case 'a': c += line(x, y + h, x + w, y + h); break;
            case 'b': c += line(x + w, y + h / 2, x + w, y + h); break;
            case 'c': c += line(x + w, y, x + w, y + h / 2); break;
            case 'd': c += line(x, y, x + w, y); break;
            case 'e': c += line(x, y, x, y + h / 2); break;
            case 'f': c += line(x, y + h / 2, x, y + h); break;
            case 'g': c += line(x, y + h / 2, x + w, y + h / 2); break;
            }
        }
        x += 0.85 * h;
    }
    return c;
}

/// Frame, axes and a title block border: the unchanged part of a drawing sheet.
QByteArray sheet(double w, double h)
{
    QByteArray c = width(0.5) + line(20, 5, w - 5, 5) + line(w - 5, 5, w - 5, h - 5) + line(w - 5, h - 5, 20, h - 5) + line(20, h - 5, 20, 5) +
                   line(w - 125, 60, w - 5, 60) + line(w - 125, 5, w - 125, 60) + width(0.13);
    for (int i = 0; i < 4; ++i) c += line(50 + 30 * i, h - 20, 50 + 30 * i, h - 120);
    return c + width(0.35) + line(50, h - 60, 140, h - 60);
}

struct DxfItem
{
    QString type, layer;
    QMultiMap<int, QString> g;
    double num(int code) const { return g.value(code).toDouble(); }
};

/// Entities of an ASCII DXF as raw groups.
QList<DxfItem> readDxf(const QString &path)
{
    QFile f(path);
    QList<DxfItem> out;
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QStringList l = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    bool in = false;
    for (int i = 0; i + 1 < l.size(); i += 2) {
        const int code = l.at(i).trimmed().toInt();
        const QString v = l.at(i + 1).trimmed();
        if (code == 2 && v == QLatin1String("ENTITIES")) { in = true; continue; }
        if (!in) continue;
        if (code == 0) {
            if (v == QLatin1String("ENDSEC")) break;
            out.append(DxfItem{v, {}, {}});
        } else if (!out.isEmpty()) {
            if (code == 8) out.last().layer = v;
            out.last().g.insert(code, v);
        }
    }
    return out;
}

int countOf(const QList<DxfItem> &items, const QString &type)
{
    return int(std::count_if(items.begin(), items.end(), [&](const DxfItem &e) { return e.type == type; }));
}

const DxfItem *findText(const QList<DxfItem> &items, const QString &t)
{
    for (const DxfItem &e : items) if ((e.type == QLatin1String("TEXT") || e.type == QLatin1String("MTEXT")) && e.g.value(1) == t) return &e;
    return nullptr;
}

/// A line with these end points in either direction, within 0.05.
const DxfItem *findLine(const QList<DxfItem> &items, double x0, double y0, double x1, double y1)
{
    for (const DxfItem &e : items) {
        if (e.type != QLatin1String("LINE")) continue;
        const auto d = [&](double ax, double ay, double bx, double by) {
            return qAbs(e.num(10) - ax) < 0.05 && qAbs(e.num(20) - ay) < 0.05 && qAbs(e.num(11) - bx) < 0.05 && qAbs(e.num(21) - by) < 0.05;
        };
        if (d(x0, y0, x1, y1) || d(x1, y1, x0, y0)) return &e;
    }
    return nullptr;
}

QByteArray pageText(QPdfDocument &d, int page) { return d.getAllText(page).text().simplified().toUtf8(); }
QByteArray fileBytes(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
QString joined(const QStringList &l) { return l.join(QLatin1Char('|')); }

} // namespace

class TstAuditPdf : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir mDir;
    int mSeq = 0;
    QString path(const QString &name) { return mDir.filePath(QStringLiteral("%1_%2").arg(++mSeq).arg(name)); }

    QString onePage(const QByteArray &content, double w = 210, double h = 297, const QByteArray &extra = {}, const QByteArray &res = {})
    {
        Pdf p;
        p.page(w, h, content, extra, res);
        return p.save(path(QStringLiteral("p.pdf")));
    }

    AiPdfDiffResult diff(const QString &a, const QString &b)
    {
        AiPdfDiffRequest r;
        r.oldPdfPath = a;
        r.newPdfPath = b;
        r.includeImages = false;
        AiPdfDiffResult out;
        if (!AiPdfVisualDiffEngine::comparePdf(r, out)) qWarning("%s", qPrintable(out.error));
        return out;
    }

    AiPdfReadResult read(const QString &file)
    {
        AiPdfReadRequest r;
        r.filePath = file;
        r.simulateOcrUnavailable = true; // the answer must not depend on installed OCR languages
        AiPdfReadResult out;
        AiPdfDocumentReader::readPdf(r, out);
        return out;
    }

    /// All table rows of the first page; cells joined with '|'.
    QStringList tableRows(const AiPdfReadResult &r)
    {
        QStringList rows;
        for (const QJsonValue &t : r.pages.value(0).structuredTables) {
            for (const QJsonValue &row : t.toObject().value(QStringLiteral("rows")).toArray()) rows.append(joined(row.toVariant().toStringList()));
        }
        return rows;
    }

    QList<DxfItem> dxf(const QString &pdf, AiPdfVectorPage *pageOut = nullptr, const QString &layerMode = QStringLiteral("kind"))
    {
        AiPdfVectorRequest r;
        r.pdfPath = pdf;
        r.layerMode = layerMode;
        AiPdfVectorPage page;
        const QString out = path(QStringLiteral("o.dxf"));
        QString err;
        if (!AiPdfVectorExtractor::extractPage(r, page) || !AiPdfVectorExtractor::writeDxf(page, out, true, &err)) {
            qWarning("%s %s", qPrintable(page.error), qPrintable(err));
        }
        if (pageOut) *pageOut = page;
        return readDxf(out);
    }

    /// The PDF to DWG tool, asked for a DXF file so that it can be read back here.
    QList<DxfItem> viaDwgTool(const QString &pdf, QJsonObject *result = nullptr)
    {
        const QString out = path(QStringLiteral("t.dxf"));
        const QJsonObject r = AiDwgEngine::convertCadBim(QJsonObject{{"file_path", pdf}, {"mode", "pdf_to_dwg"}, {"output_path", out},
                                                                    {"scale_denominator", 1.0}, {"also_render_preview", false}});
        if (!r.value("ok").toBool()) qWarning("%s", qPrintable(r.value("error").toString()));
        if (result) *result = r.value("result").toObject();
        return readDxf(out);
    }

    QJsonObject merge(const QStringList &files, const QString &out)
    {
        QJsonArray s;
        for (const QString &f : files) s.append(QJsonObject{{"file_path", f}, {"label", QFileInfo(f).fileName()}});
        return AiCadOfficeEngine::mergePdfFiles(QJsonObject{{"sources", s}, {"output_path", out}});
    }

    /// Two pages with a link from the first to the second, an external link, a comment and a nested outline.
    QString linkedSource()
    {
        Pdf p;
        const int second = 8; // page object ids are fixed by the order of the calls below
        const int a1 = p.add("<< /Type /Annot /Subtype /Link /Rect [40 700 200 730] /Border [0 0 0] /Dest [" + Pdf::ref(second) + " /XYZ 0 800 0] >>");
        const int a2 = p.add("<< /Type /Annot /Subtype /Link /Rect [40 600 200 630] /Border [0 0 0] /A << /S /URI /URI (https://example.org/norm) >> >>");
        p.page(210, 297, text(20, 250, 14, "FIRST"), "/Annots [" + Pdf::ref(a1) + ' ' + Pdf::ref(a2) + "]");
        p.page(210, 297, text(20, 250, 14, "SECOND"));
        if (p.pages.at(1) != second) qFatal("fixture ids moved");
        const int root = int(p.objs.size()) + 1;
        p.add("<< /Type /Outlines /First " + Pdf::ref(root + 1) + " /Last " + Pdf::ref(root + 1) + " /Count 2 >>");
        p.add("<< /Title (Chapter 1) /Parent " + Pdf::ref(root) + " /Dest [" + Pdf::ref(p.pages.at(0)) + " /Fit] /First " + Pdf::ref(root + 2) +
              " /Last " + Pdf::ref(root + 2) + " /Count 1 >>");
        p.add("<< /Title (Section 1.1) /Parent " + Pdf::ref(root + 1) + " /Dest [" + Pdf::ref(second) + " /Fit] >>");
        p.catalog = "/Outlines " + Pdf::ref(root);
        return p.save(path(QStringLiteral("linked.pdf")));
    }

    /// A visible line at y = 100 and a line at y = 200 in a layer that is switched off (ISO 32000-1 8.11.4.3).
    QString hiddenLayerSource()
    {
        Pdf p;
        const int oc = p.add("<< /Type /OCG /Name (DRAFT) >>");
        p.page(210, 297, width(2) + line(20, 100, 120, 100) + "/OC /L0 BDC\n" + line(20, 200, 120, 200) + text(20, 210, 20, "DRAFT") + "EMC\n", {},
               "/Properties << /L0 " + Pdf::ref(oc) + " >>");
        p.catalog = "/OCProperties << /OCGs [" + Pdf::ref(oc) + "] /D << /OFF [" + Pdf::ref(oc) + "] /Order [" + Pdf::ref(oc) + "] >> >>";
        return p.save(path(QStringLiteral("layers.pdf")));
    }

    static QImage scanOf(const QByteArray &digits, int seed)
    {
        // A4 at 200 dpi: a frame and a 2.5 mm number, with camera noise.
        QImage img(1654, 2339, QImage::Format_Grayscale8);
        img.fill(255);
        {
            QPainter q(&img);
            q.setPen(QPen(Qt::black, 4));
            q.drawRect(100, 100, 1450, 2100);
            q.setPen(QPen(Qt::black, 2, Qt::SolidLine, Qt::SquareCap));
            static const char *const seg[10] = {"abcdef", "bc", "abged", "abgcd", "fgbc", "afgcd", "afgedc", "abc", "abcdefg", "abcdfg"};
            int x = 700;
            for (char d : digits) {
                for (const char *s = seg[d - '0']; *s; ++s) {
                    if (*s == 'a') q.drawLine(x, 1000, x + 11, 1000);
                    if (*s == 'b') q.drawLine(x + 11, 1000, x + 11, 1010);
                    if (*s == 'c') q.drawLine(x + 11, 1010, x + 11, 1020);
                    if (*s == 'd') q.drawLine(x, 1020, x + 11, 1020);
                    if (*s == 'e') q.drawLine(x, 1010, x, 1020);
                    if (*s == 'f') q.drawLine(x, 1000, x, 1010);
                    if (*s == 'g') q.drawLine(x, 1010, x + 11, 1010);
                }
                x += 17;
            }
        }
        QRandomGenerator rnd(seed);
        for (int y = 0; y < img.height(); ++y) {
            uchar *l = img.scanLine(y);
            for (int i = 0; i < img.width(); ++i) l[i] = uchar(qBound(0, int(l[i]) + rnd.bounded(41) - 20, 255));
        }
        return img;
    }

    QString scanPdf(const QImage &g, const QByteArray &extraContent = {})
    {
        Pdf p;
        QByteArray raw;
        for (int y = 0; y < g.height(); ++y) raw += QByteArray(reinterpret_cast<const char *>(g.constScanLine(y)), g.width());
        const int im = p.add(Pdf::streamOf("/Type /XObject /Subtype /Image /Width " + QByteArray::number(g.width()) + " /Height " + QByteArray::number(g.height()) +
                                           " /ColorSpace /DeviceGray /BitsPerComponent 8 /Filter /FlateDecode", qCompress(raw).mid(4)));
        p.page(210, 297, "q " + n(210 * kMm) + " 0 0 " + n(297 * kMm) + " 0 0 cm /Im0 Do Q\n" + extraContent, {}, "/XObject << /Im0 " + Pdf::ref(im) + " >>");
        return p.save(path(QStringLiteral("scan.pdf")));
    }

private slots:
    void initTestCase() { QVERIFY(mDir.isValid()); }

    // ── Revision comparison ────────────────────────────────────────────────
    void diffFindsOneDigitInDrawnText_data()
    {
        QTest::addColumn<double>("w");
        QTest::addColumn<double>("h");
        QTest::addColumn<QByteArray>("was");
        QTest::addColumn<QByteArray>("now");
        const QList<QPair<const char *, QSizeF>> sizes{{"A4", {297, 210}}, {"A2", {594, 420}}, {"A1", {841, 594}}, {"A0", {1189, 841}}};
        for (const auto &s : sizes) {
            QTest::newRow(QByteArray(s.first) + " 3-8") << s.second.width() << s.second.height() << QByteArray("4300") << QByteArray("4800");
            QTest::newRow(QByteArray(s.first) + " 6-8") << s.second.width() << s.second.height() << QByteArray("4600") << QByteArray("4800");
        }
    }
    void diffFindsOneDigitInDrawnText()
    {
        // GOST 2.304 text of 2.5 mm written as strokes: one digit became 8, there is no text layer to rely on.
        QFETCH(double, w);
        QFETCH(double, h);
        QFETCH(QByteArray, was);
        QFETCH(QByteArray, now);
        const AiPdfDiffResult r = diff(onePage(sheet(w, h) + strokeDigits(60, h - 58, 2.5, was), w, h),
                                       onePage(sheet(w, h) + strokeDigits(60, h - 58, 2.5, now), w, h));
        QVERIFY(r.ok);
        QVERIFY2(!r.identical, "one digit of a dimension changed");
        QCOMPARE(r.pages.value(0).regionsTotal, 1);
        // The digit stands at x = 62.1 .. 63.5 mm, 58 mm below the top edge.
        const QRectF at = r.pages.value(0).regions.value(0).rectMm;
        QVERIFY2(at.left() < 62.2 && at.right() > 62.1 && at.top() < 57 && at.bottom() > 56 && at.width() < 12, qPrintable(QStringLiteral("%1 %2 %3 %4").arg(at.x()).arg(at.y()).arg(at.width()).arg(at.height())));
    }
    void diffFindsOneDigitInScan()
    {
        // The scans carry different noise: the digit 3 -> 8 is a change, the noise is not.
        const QString a = scanPdf(scanOf("4300", 1)), same = scanPdf(scanOf("4300", 2)), b = scanPdf(scanOf("4800", 3));
        QVERIFY(diff(a, same).identical);
        QVERIFY(!diff(a, b).identical);
    }
    void diffFindsLightColouredLine()
    {
        // A yellow line (1 1 0) has luminance 0.93 and is printed in colour.
        const QByteArray s = sheet(297, 210);
        QVERIFY(!diff(onePage(s, 297, 210), onePage(s + "1 1 0 RG\n" + width(0.35) + line(60, 60, 140, 60), 297, 210)).identical);
    }
    void diffFindsColourChange()
    {
        const QByteArray s = sheet(297, 210), l = width(0.35) + line(60, 60, 140, 60);
        const AiPdfDiffResult r = diff(onePage(s + l, 297, 210), onePage(s + "1 0 0 RG\n" + l, 297, 210));
        QVERIFY2(!r.identical, "black line became red");
    }
    void diffFindsLineWidthChange()
    {
        // 0.35 -> 0.7 mm: from visible outline to section outline (GOST 2.303).
        const QByteArray s = sheet(297, 210), l = line(60, 60, 140, 60);
        QVERIFY(!diff(onePage(s + width(0.35) + l, 297, 210), onePage(s + width(0.7) + l, 297, 210)).identical);
    }
    void diffFindsAnnotation()
    {
        // A redline comment is visible in every viewer; it is an annotation with an appearance stream, not page content.
        const auto make = [&](bool with) {
            Pdf p;
            const int ap = p.add(Pdf::streamOf("/Type /XObject /Subtype /Form /BBox [0 0 200 40]", "1 0 0 RG 3 w 5 5 m 195 35 l S"));
            const int an = p.add("<< /Type /Annot /Subtype /Line /F 4 /Rect [200 300 400 340] /L [205 305 395 335] /AP << /N " + Pdf::ref(ap) + " >> >>");
            p.page(297, 210, sheet(297, 210), with ? "/Annots [" + Pdf::ref(an) + "]" : QByteArray());
            return p.save(path(QStringLiteral("an.pdf")));
        };
        QVERIFY(!diff(make(false), make(true)).identical);
    }
    void diffNamesSheetShift()
    {
        // Everything moved by 2 mm: compensated, but the sheets are not identical and the shift has to be told.
        const QByteArray s = sheet(297, 210);
        const AiPdfDiffResult r = diff(onePage(s, 297, 210), onePage("1 0 0 1 " + P(2, 0) + "cm\n" + s, 297, 210));
        QVERIFY(r.ok);
        QVERIFY2(!r.identical || joined(r.limitations).contains(QStringLiteral("мещ")), "a shifted sheet is reported as identical without a word");
    }
    void diffKeepsEqualSheetsEqual()
    {
        // The same drawing written in another order and with other operators.
        const QByteArray a = width(0.35) + line(50, 50, 150, 50) + line(50, 60, 150, 60) + text(50, 100, 10, "BEAM B1 4500"),
                         b = "q " + width(0.35) + text(50, 100, 10, "BEAM B1 4500") + P(50, 60) + "m " + P(150, 60) + "l " + P(50, 50) + "m " + P(150, 50) + "l S Q\n";
        const AiPdfDiffResult r = diff(onePage(a), onePage(b));
        QVERIFY2(r.identical, qPrintable(joined(r.pages.value(0).addedText)));
    }
    void diffFindsInsertedRemovedAndResizedSheets()
    {
        const auto book = [&](const QList<int> &ids) {
            Pdf p;
            for (int i : ids) p.page(i == 9 ? 420 : 297, i == 9 ? 297 : 210, sheet(i == 9 ? 420 : 297, i == 9 ? 297 : 210) + text(60, 40, 14, "PLAN OF LEVEL " + QByteArray::number(i)) + strokeDigits(30 + 20 * i, 80, 10, QByteArray::number(i)));
            return p.save(path(QStringLiteral("book.pdf")));
        };
        const auto state = [](const AiPdfDiffResult &r) {
            QStringList s;
            for (const AiPdfPageDiff &p : r.pages) if (p.status != QLatin1String("unchanged")) s.append(QStringLiteral("%1>%2 %3").arg(p.oldPage).arg(p.newPage).arg(p.status));
            return joined(s);
        };
        QCOMPARE(state(diff(book({1, 2, 3}), book({1, 9, 2, 3}))), QStringLiteral("0>2 added"));
        QCOMPARE(state(diff(book({1, 2, 3, 4}), book({1, 2, 4}))), QStringLiteral("3>0 removed"));
        const QByteArray s = sheet(297, 210);
        QVERIFY(!diff(onePage(s, 297, 210), onePage(s, 420, 297)).identical);
    }

    // ── Reading ────────────────────────────────────────────────────────────
    void readFormFieldsAndComments()
    {
        // Values typed into a form and reviewer comments are content of the document (ISO 32000-1 12.5, 12.7).
        Pdf p;
        const int f = p.add("<< /Type /Annot /Subtype /Widget /FT /Tx /T (flow) /V (48,5 m3/h) /F 4 /Rect [60 700 260 720] >>");
        const int c = p.add("<< /Type /Annot /Subtype /Text /T (Checker) /Contents (Check axis B) /Rect [300 700 320 720] >>");
        p.page(210, 297, text(20, 270, 12, "REQUEST FORM"), "/Annots [" + Pdf::ref(f) + ' ' + Pdf::ref(c) + "]");
        p.catalog = "/AcroForm << /Fields [" + Pdf::ref(f) + "] >>";
        const AiPdfReadResult r = read(p.save(path(QStringLiteral("form.pdf"))));
        QVERIFY(r.ok);
        const QString all = QString::fromUtf8(QJsonDocument(r.toJson()).toJson());
        QVERIFY2(all.contains(QStringLiteral("48,5 m3/h")), "form value is missing");
        QVERIFY2(all.contains(QStringLiteral("Check axis B")), "comment is missing");
    }
    void readUnmappedFontIsNotCalledText()
    {
        // Type 3 glyphs named g1.. without ToUnicode: codes say nothing about the characters (ISO 32000-1 9.10.2).
        Pdf p;
        const int g = p.add(Pdf::streamOf({}, "600 0 0 0 500 700 d1 50 0 400 700 re f"));
        const QByteArray font = "/Font << /F1 << /Type /Font /Subtype /Type3 /FontBBox [0 0 600 700] /FontMatrix [0.001 0 0 0.001 0 0] /FirstChar 65 /LastChar 67 "
                                "/Widths [600 600 600] /CharProcs << /g1 " + Pdf::ref(g) + " /g2 " + Pdf::ref(g) + " /g3 " + Pdf::ref(g) +
                                " >> /Encoding << /Type /Encoding /Differences [65 /g1 /g2 /g3] >> >> >>";
        const int c = p.add(Pdf::streamOf({}, "BT /F1 12 Tf 60 700 Td (ABCABCABC) Tj 0 -20 Td (CBACBACBA) Tj ET"));
        p.pages.append(p.add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Contents " + Pdf::ref(c) + " /Resources << " + font + " >> >>"));
        const AiPdfReadResult r = read(p.save(path(QStringLiteral("t3.pdf"))));
        QVERIFY2(!r.ok || !r.complete, "text of a font without character codes is delivered as complete");
        QVERIFY(!r.limitations.isEmpty());
    }
    void readSmallNoteOnScanIsNotBlank()
    {
        // One 25 mm line of 0.25 mm on an A4 scan: 0.01 % of the area, but not an empty page.
        QImage g(1654, 2339, QImage::Format_Grayscale8);
        g.fill(255);
        for (int y = 300; y < 302; ++y) for (int x = 300; x < 500; ++x) g.scanLine(y)[x] = 0;
        const AiPdfReadResult r = read(scanPdf(g));
        QVERIFY(r.ok);
        QCOMPARE(r.pages.value(0).contentKind, QStringLiteral("scan"));
        QVERIFY2(!r.complete, "an unread scan is reported as completely read");
        g.fill(255);
        QCOMPARE(read(scanPdf(g)).pages.value(0).contentKind, QStringLiteral("blank"));
    }
    void readLockedFileIsRefused()
    {
        // Standard security handler, random /U: no password opens it.
        Pdf p;
        p.page(210, 297, text(20, 250, 12, "SECRET"));
        const QByteArray key(64, 'A');
        p.trailer = "/ID [<00> <00>] /Encrypt << /Filter /Standard /V 1 /R 2 /P -4 /O <" + key + "> /U <" + key + "> >> ";
        const QString f = p.save(path(QStringLiteral("locked.pdf")));
        QVERIFY(!read(f).ok);
        const QJsonObject r = AiCadOfficeEngine::readDocumentContent(QJsonObject{{"file_path", f}});
        QVERIFY2(!r.value("ok").toBool(), "a locked file is read as an empty document");
        QVERIFY2(r.value("error").toString().contains(QStringLiteral("парол")) || r.value("error").toString().contains(QStringLiteral("зашифр")), qPrintable(r.value("error").toString()));
    }
    void readColumnsInReadingOrder()
    {
        QByteArray c = text(20, 270, 14, "HEADING ACROSS THE WHOLE SHEET");
        for (int i = 1; i <= 8; ++i) {
            c += text(20, 260 - 6 * i, 10, "Left column line " + QByteArray::number(i) + " of the note text");
            c += text(110, 260 - 6 * i, 10, "Right column line " + QByteArray::number(i) + " of the note text");
        }
        const AiPdfReadResult r = read(onePage(c));
        const QString t = r.pages.value(0).combinedText;
        QVERIFY2(t.indexOf(QStringLiteral("Left column line 8")) < t.indexOf(QStringLiteral("Right column line 1")), qPrintable(t.left(200)));
        QVERIFY(t.startsWith(QStringLiteral("HEADING")));
    }
    void readStackedFractionIsNotJoined()
    {
        // "L8x8x" followed by 3 above 4 must never become 43. Beside it a plain 43.
        const QByteArray c = textUp(30, 100, 16, "L8x8x") + textUp(27.5, 115.1, 11.2, "3") + textUp(31.25, 115.2, 11.2, "4") + textUp(30, 117.4, 16, "t") + text(120, 200, 10, "x43");
        const QString f = onePage(c);
        const QString doc = QString::fromUtf8(QJsonDocument(AiCadOfficeEngine::readDocumentContent(QJsonObject{{"file_path", f}})).toJson());
        for (const QString &t : {read(f).pages.value(0).combinedText, doc}) {
            QVERIFY2(t.contains(QStringLiteral("x43")), qPrintable(t.left(900)));
            QVERIFY2(!t.contains(QStringLiteral("8x43")) && !t.contains(QStringLiteral("8x34")), qPrintable(t.left(900)));
        }
    }
    void readVerticalNoteStaysTogether()
    {
        const AiPdfReadResult r = read(onePage(textUp(10, 100, 9, "Inventory No 1234 signed") + text(20, 130, 10, "First line") + text(20, 120, 10, "Second line") + text(20, 110, 10, "Third line")));
        const QString t = r.pages.value(0).combinedText;
        QVERIFY2(t.contains(QStringLiteral("Inventory No 1234 signed")), qPrintable(t));
        QVERIFY2(t.contains(QStringLiteral("First line\nSecond line\nThird line")), qPrintable(t));
    }
    void readRotatedAndCroppedPages()
    {
        // Text 20 mm from the left and 40 mm from the top of the displayed sheet, for every /Rotate and a shifted box.
        for (int rot : {0, 90, 180, 270}) {
            Pdf p;
            const double w = 200, h = 100; // unrotated box
            QByteArray m;
            const double x = 20 * kMm, y = 40 * kMm, bx = 30 * kMm, by = 50 * kMm, W = w * kMm, H = h * kMm;
            if (rot == 0) m = "1 0 0 1 " + n(bx + x) + ' ' + n(by + H - y);
            if (rot == 90) m = "0 1 -1 0 " + n(bx + y) + ' ' + n(by + x);
            if (rot == 180) m = "-1 0 0 -1 " + n(bx + W - x) + ' ' + n(by + y);
            if (rot == 270) m = "0 -1 1 0 " + n(bx + W - y) + ' ' + n(by + H - x);
            p.page(300, 300, "BT /F1 12 Tf " + m + " Tm (AXIS 12) Tj ET", "/Rotate " + QByteArray::number(rot) + " /CropBox [" + n(bx) + ' ' + n(by) + ' ' + n(bx + W) + ' ' + n(by + H) + "]");
            const AiPdfReadResult r = read(p.save(path(QStringLiteral("rot.pdf"))));
            QCOMPARE(r.pages.value(0).combinedText, QStringLiteral("AXIS 12"));
            const AiPdfRegionRef g = r.pages.value(0).fragments.value(0).region;
            QVERIFY2(qAbs(g.normalizedRect.left() * g.pageWidthPt / kMm - 20) < 1.0 && qAbs(g.normalizedRect.bottom() * g.pageHeightPt / kMm - 40) < 1.0,
                     qPrintable(QStringLiteral("rotate %1").arg(rot)));
        }
    }

    // ── Tables ─────────────────────────────────────────────────────────────
    void tableDrawnSidewaysKeepsItsRows()
    {
        // The table is drawn turned by 90 degrees on an upright sheet, as in long specifications.
        const QStringList rows{QStringLiteral("Pos|Name|Qty|Mass"), QStringLiteral("1|Pipe 57x3,5|1 250|4,62"), QStringLiteral("2|Bend 90|4|0,75"), QStringLiteral("3|Valve DN50|12|7,30")};
        const double at[4] = {30, 60, 140, 180};
        QByteArray c;
        for (int i = 0; i < rows.size(); ++i) {
            const QStringList cells = rows.at(i).split(QLatin1Char('|'));
            for (int k = 0; k < 4; ++k) c += textUp(40 + 8 * i, at[k], 10, cells.at(k).toLatin1());
        }
        const AiPdfReadResult r = read(onePage(c));
        QCOMPARE(tableRows(r), rows);
    }
    void unruledTableKeepsWrappedCells()
    {
        // No lines at all; wrapped cells are centred, so their lines stand above and below the rest of the row.
        const auto row = [](double y, const QByteArray &a, const QByteArray &flow, const QByteArray &len) {
            return text(22, y, 8, a) + (flow.isEmpty() ? QByteArray() : text(62, y, 8, flow)) + text(102, y, 8, len);
        };
        QByteArray c = row(240, "Section", "", "Length, m") + text(62, 241.8, 8, "Flow,") + text(62, 238.2, 8, "m3/h");
        c += row(233, "1-2", "1 250", "12,5") + row(226, "2-3", "980,5", "4,1") + row(217, "3-4", "duct along", "7,25");
        c += text(62, 220.6, 8, "return air") + text(62, 213.4, 8, "axis B") + row(206, "4-5", "310", "2,75");
        QCOMPARE(tableRows(read(onePage(c))), (QStringList{QStringLiteral("Section|Flow, m3/h|Length, m"), QStringLiteral("1-2|1 250|12,5"),
            QStringLiteral("2-3|980,5|4,1"), QStringLiteral("3-4|return air duct along axis B|7,25"), QStringLiteral("4-5|310|2,75")}));
    }
    void ruledTableKeepsWrappedCells()
    {
        // The heading "Flow, m3/h" is wrapped inside its cell; no quantity column.
        QByteArray c = width(0.25);
        const double x[4] = {20, 60, 100, 140}, y[5] = {250, 238, 230, 222, 214};
        for (double v : x) c += line(v, 250, v, 214);
        for (double v : y) c += line(20, v, 140, v);
        const char *const cells[4][3] = {{"Section", "", "Length, m"}, {"1-2", "1 250", "12,5"}, {"2-3", "980,5", ""}, {"3-4", "", "7,25"}};
        for (int i = 0; i < 4; ++i) for (int k = 0; k < 3; ++k) if (cells[i][k][0]) c += text(x[k] + 2, (y[i] + y[i + 1]) / 2 - 1.2, 9, cells[i][k]);
        c += text(62, 245, 9, "Flow,") + text(62, 240.5, 9, "m3/h");
        QCOMPARE(tableRows(read(onePage(c))), (QStringList{QStringLiteral("Section|Flow, m3/h|Length, m"), QStringLiteral("1-2|1 250|12,5"), QStringLiteral("2-3|980,5|"), QStringLiteral("3-4||7,25")}));
    }
    void tableWithoutLinesKeepsEmptyCells()
    {
        const QStringList rows{QStringLiteral("Pos|Name|Unit|Qty|Mass"), QStringLiteral("1|Pipe 57x3,5|m|1 250|4,62"), QStringLiteral("2|Bend 90||4|"), QStringLiteral("3|Valve DN50|pcs||7,30"), QStringLiteral("4|Paint|kg|0,5|")};
        const double at[5] = {20, 40, 110, 130, 160};
        QByteArray c;
        for (int i = 0; i < rows.size(); ++i) {
            const QStringList cells = rows.at(i).split(QLatin1Char('|'));
            for (int k = 0; k < 5; ++k) if (!cells.at(k).isEmpty()) c += text(at[k], 250 - 7 * i, 10, cells.at(k).toLatin1());
        }
        QCOMPARE(tableRows(read(onePage(c))), rows);
    }

    // ── PDF to DXF and DWG ─────────────────────────────────────────────────
    void dxfKeepsCircleAndArc()
    {
        const double k = 0.5522847498 * 30;
        const QList<DxfItem> d = dxf(onePage(width(0.35) + circle(100, 150, 25) + "S\n" + P(50, 40) + "m " + P(50, 40 + k) + P(20 + k, 70) + P(20, 70) + "c S\n"));
        QCOMPARE(countOf(d, QStringLiteral("CIRCLE")), 1);
        QCOMPARE(countOf(d, QStringLiteral("ARC")), 1);
        for (const DxfItem &e : d) {
            if (e.type == QLatin1String("CIRCLE")) QVERIFY(qAbs(e.num(10) - 100) < 0.02 && qAbs(e.num(20) - 150) < 0.02 && qAbs(e.num(40) - 25) < 0.02);
            if (e.type == QLatin1String("ARC")) QVERIFY(qAbs(e.num(10) - 20) < 0.05 && qAbs(e.num(20) - 40) < 0.05 && qAbs(e.num(40) - 30) < 0.05 && qAbs(e.num(50)) < 0.2 && qAbs(e.num(51) - 90) < 0.2);
        }
    }
    void dxfLeavesOutHiddenLayer()
    {
        // A layer that is off by default is neither displayed nor printed: not in the drawing, but named.
        AiPdfVectorPage page;
        const QList<DxfItem> d = dxf(hiddenLayerSource(), &page);
        QVERIFY(findLine(d, 20, 100, 120, 100));
        QVERIFY2(!findLine(d, 20, 200, 120, 200), "line of a hidden layer became part of the drawing");
        QVERIFY2(joined(page.limitations).contains(QStringLiteral("DRAFT")), "hidden layer is not named");
    }
    void dxfClipsToCircle()
    {
        // A line y = 100 through a round detail view, centre (100, 100), radius 20: only 80..120 is visible.
        const QList<DxfItem> d = dxf(onePage("q " + circle(100, 100, 20) + "W n " + width(0.35) + line(10, 100, 200, 100) + "Q\n"));
        QCOMPARE(countOf(d, QStringLiteral("LINE")), 1);
        QVERIFY(findLine(d, 80, 100, 120, 100));
    }
    void dxfNamesWhatItLeavesOut()
    {
        Pdf p;
        const int im = p.add(Pdf::streamOf("/Type /XObject /Subtype /Image /Width 1 /Height 1 /ColorSpace /DeviceGray /BitsPerComponent 8", "\x40"));
        p.page(210, 297, line(10, 10, 110, 10) + "q " + n(200) + " 0 0 " + n(200) + " 100 300 cm /Im0 Do Q\n", {}, "/XObject << /Im0 " + Pdf::ref(im) + " >>");
        AiPdfVectorPage page;
        dxf(p.save(path(QStringLiteral("img.pdf"))), &page);
        QCOMPARE(page.rasterImagesCount, 1);
        QVERIFY2(!page.limitations.isEmpty(), "an image was left out without a word");
    }
    void dxfKeepsAnnotationGraphics()
    {
        Pdf p;
        const int ap = p.add(Pdf::streamOf("/Type /XObject /Subtype /Form /BBox [0 0 100 100]", "0 0 m 100 0 l S"));
        const int an = p.add("<< /Type /Annot /Subtype /Line /F 4 /Rect [" + P(50, 100) + P(150, 200) + "] /AP << /N " + Pdf::ref(ap) + " >> >>");
        p.page(210, 297, line(10, 10, 110, 10), "/Annots [" + Pdf::ref(an) + "]");
        // BBox 100 x 100 is mapped onto the 100 mm wide rectangle (ISO 32000-1 12.5.5).
        QVERIFY(findLine(dxf(p.save(path(QStringLiteral("ann.pdf")))), 50, 100, 150, 100));
    }
    void dxfKeepsNarrowText()
    {
        // GOST 2.304 narrow lettering through the text matrix: 50 % width, a space stays a space.
        const QList<DxfItem> d = dxf(onePage("BT /F1 14 Tf 0.5 0 0 1 " + P(50, 100) + "Tm (NARROW TEXT 12) Tj ET\n"));
        const DxfItem *t = findText(d, QStringLiteral("NARROW TEXT 12"));
        QVERIFY(t);
        QVERIFY2(qAbs(t->num(41) - 0.5) < 0.02, "width factor");
    }
    void dxfTrueScale()
    {
        // Lengths, positions and the text height (cap height of Helvetica 0.718 em) with UserUnit 2 and /Rotate 90.
        const QList<DxfItem> d = dxf(onePage(width(0.5) + line(10, 20, 110, 20) + text(30, 50, 20, "D 45"), 200, 100, "/UserUnit 2 /Rotate 90"));
        // Unrotated (x, y) is shown at (y, width - x); everything is twice as large.
        QVERIFY(findLine(d, 40, 380, 40, 180));
        const DxfItem *t = findText(d, QStringLiteral("D 45"));
        QVERIFY(t);
        QVERIFY(qAbs(t->num(10) - 100) < 0.1 && qAbs(t->num(20) - 340) < 0.1);
        QVERIFY(qAbs(t->num(40) - 2 * 20 * 0.718 / kMm) < 0.2);
    }
    void dwgToolHonoursRotationAndUserUnit_data()
    {
        QTest::addColumn<int>("rot");
        for (int r : {0, 90, 180, 270}) QTest::newRow(qPrintable(QString::number(r))) << r;
    }
    void dwgToolHonoursRotationAndUserUnit()
    {
        QFETCH(int, rot);
        QJsonObject res;
        const QList<DxfItem> d = viaDwgTool(onePage(width(0.5) + line(10, 20, 110, 20) + text(30, 50, 20, "SIZE 4500"), 200, 100, "/UserUnit 2 /Rotate " + QByteArray::number(rot)), &res);
        const auto shown = [&](double x, double y) {
            if (rot == 90) return QPointF(2 * y, 2 * (200 - x));
            if (rot == 180) return QPointF(2 * (200 - x), 2 * (100 - y));
            if (rot == 270) return QPointF(2 * (100 - y), 2 * x);
            return QPointF(2 * x, 2 * y);
        };
        const QPointF a = shown(10, 20), b = shown(110, 20), t = shown(30, 50);
        QVERIFY2(findLine(d, a.x(), a.y(), b.x(), b.y()), "line is not where the sheet shows it");
        const DxfItem *e = findText(d, QStringLiteral("SIZE 4500"));
        QVERIFY2(e, "dimension text is broken");
        QVERIFY(qAbs(e->num(10) - t.x()) < 0.2 && qAbs(e->num(20) - t.y()) < 0.2);
        QCOMPARE(res.value("page_width_mm").toDouble(), rot % 180 ? 200.0 : 400.0);
    }
    void dwgToolClipsAndLeavesOutHiddenLayer()
    {
        QJsonObject res;
        QList<DxfItem> d = viaDwgTool(hiddenLayerSource(), &res);
        QVERIFY(findLine(d, 20, 100, 120, 100));
        QVERIFY2(!findLine(d, 20, 200, 120, 200), "hidden layer");
        QVERIFY(QString::fromUtf8(QJsonDocument(res).toJson()).contains(QStringLiteral("DRAFT")));
        // A detail window: 50..100 mm of a line that runs to 200.
        d = viaDwgTool(onePage("q " + P(50, 50) + P(50, 50) + "re W n " + line(10, 75, 200, 75) + "Q\n"));
        QVERIFY2(findLine(d, 50, 75, 100, 75), "line runs out of its window");
    }

    // ── Merging and volumes ────────────────────────────────────────────────
    void mergeKeepsLinksAndOutline()
    {
        const QString out = path(QStringLiteral("m.pdf"));
        const QJsonObject r = merge({onePage(text(20, 250, 14, "COVER")), linkedSource()}, out);
        QVERIFY2(r.value("ok").toBool(), qPrintable(r.value("error").toString()));
        QPdfDocument d;
        QCOMPARE(d.load(out), QPdfDocument::Error::None);
        QCOMPARE(d.pageCount(), 3);
        // Link annotations of the second page in the raw file: the target must be the copied third page.
        const QByteArray raw = fileBytes(out);
        QVERIFY2(raw.contains("https://example.org/norm"), "external link is lost");
        const QRegularExpressionMatch dest = QRegularExpression(QStringLiteral("(?=<<[^>]*/Subtype\\s*/Link)<<[^>]*/Dest\\s*\\[\\s*(\\d+) 0 R")).match(QString::fromLatin1(raw));
        QVERIFY2(dest.hasMatch(), "internal link is lost");
        const auto object = [&](const QString &id) {
            const QString t = QString::fromLatin1(raw);
            const qsizetype at = t.indexOf(QRegularExpression(QStringLiteral("\\n%1 0 obj").arg(id)));
            return at < 0 ? QString() : t.mid(at, t.indexOf(QStringLiteral("endobj"), at) - at);
        };
        const QString contents = QRegularExpression(QStringLiteral("/Contents\\s*(\\d+) 0 R")).match(object(dest.captured(1))).captured(1);
        QVERIFY2(object(contents).contains(QStringLiteral("SECOND")), "internal link points to another page");
        QPdfBookmarkModel toc;
        toc.setDocument(&d);
        QStringList marks;
        const std::function<void(const QModelIndex &, int)> walk = [&](const QModelIndex &p, int depth) {
            for (int i = 0; i < toc.rowCount(p); ++i) {
                const QModelIndex x = toc.index(i, 0, p);
                marks.append(QStringLiteral("%1:%2:%3").arg(depth).arg(x.data(int(QPdfBookmarkModel::Role::Title)).toString().section(QLatin1Char('_'), -1)).arg(x.data(int(QPdfBookmarkModel::Role::Page)).toInt()));
                walk(x, depth + 1);
            }
        };
        walk({}, 0);
        QCOMPARE(joined(marks), QStringLiteral("0:p.pdf:0|0:linked.pdf:1|1:Chapter 1:1|2:Section 1.1:2"));
    }
    void mergeKeepsHiddenLayerHidden()
    {
        const QString src = hiddenLayerSource(), out = path(QStringLiteral("m.pdf"));
        QVERIFY(merge({src}, out).value("ok").toBool());
        QPdfDocument a, b;
        QCOMPARE(a.load(src), QPdfDocument::Error::None);
        QCOMPARE(b.load(out), QPdfDocument::Error::None);
        QCOMPARE(b.render(0, QSize(595, 842)), a.render(0, QSize(595, 842)));
    }
    void mergeKeepsScanSize_data()
    {
        QTest::addColumn<QString>("ext");
        for (const char *e : {"png", "jpg", "tif"}) QTest::newRow(e) << QString::fromLatin1(e);
    }
    void mergeKeepsScanSize()
    {
        // An A3 landscape scan at 150 dpi: 420 x 297 mm on paper, whatever the file type.
        QFETCH(QString, ext);
        QImage img(qRound(420 / 25.4 * 150), qRound(297 / 25.4 * 150), QImage::Format_RGB32);
        img.fill(Qt::white);
        QPainter(&img).fillRect(100, 100, 400, 300, Qt::black);
        img.setDotsPerMeterX(5906);
        img.setDotsPerMeterY(5906);
        const QString src = path(QStringLiteral("scan.") + ext), out = path(QStringLiteral("m.pdf"));
        if (!img.save(src)) QSKIP("no writer for this image type");
        const QJsonObject r = merge({src}, out);
        QVERIFY2(r.value("ok").toBool(), qPrintable(r.value("error").toString()));
        QPdfDocument d;
        QCOMPARE(d.load(out), QPdfDocument::Error::None);
        QCOMPARE(d.pageCount(), 1);
        const QSizeF mm = d.pagePointSize(0) / kMm;
        QVERIFY2(qAbs(mm.width() - 420) < 1 && qAbs(mm.height() - 297) < 1, qPrintable(QStringLiteral("%1 x %2 mm").arg(mm.width()).arg(mm.height())));
    }
    void mergeKeepsOrderAndSizes()
    {
        Pdf p;
        const QList<QSize> sizes{{210, 297}, {1189, 841}, {420, 297}, {297, 630}};
        for (int i = 0; i < sizes.size(); ++i) p.page(sizes.at(i).width(), sizes.at(i).height(), text(20, 100, 12, "SHEET " + QByteArray::number(i + 1)));
        const QString src = p.save(path(QStringLiteral("sizes.pdf"))), out = path(QStringLiteral("m.pdf"));
        const QJsonObject r = AiCadOfficeEngine::mergePdfFiles(QJsonObject{{"sources", QJsonArray{QJsonObject{{"file_path", src}, {"page_range", "4,2-3,1"}}}}, {"output_path", out}});
        QVERIFY2(r.value("ok").toBool(), qPrintable(r.value("error").toString()));
        QPdfDocument d;
        QCOMPARE(d.load(out), QPdfDocument::Error::None);
        const QList<int> order{3, 1, 2, 0};
        QCOMPARE(d.pageCount(), 4);
        for (int i = 0; i < 4; ++i) {
            QCOMPARE(pageText(d, i), "SHEET " + QByteArray::number(order.at(i) + 1));
            const QSizeF mm = d.pagePointSize(i) / kMm;
            QVERIFY(qAbs(mm.width() - sizes.at(order.at(i)).width()) < 0.3 && qAbs(mm.height() - sizes.at(order.at(i)).height()) < 0.3);
        }
    }
    void volumeKeepsVectorPages()
    {
        // No front matter was asked for: the volume still has to carry text and vector pages, or say that it does not.
        AiVolumeReleaseRequest q;
        q.volumeCode = QStringLiteral("V1");
        q.outputDir = mDir.filePath(QStringLiteral("vol"));
        q.volumeBaseName = QStringLiteral("plain");
        q.entries = {AiVolumeArtifactEntry()};
        q.entries[0].artifactId = QStringLiteral("a");
        q.entries[0].kind = QStringLiteral("pdf");
        q.entries[0].title = QStringLiteral("Note");
        q.entries[0].sourcePath = linkedSource();
        AiVolumeReleaseResult r;
        QVERIFY2(AiVolumeReleaseAssembler::assembleVolume(q, r), qPrintable(r.error));
        QPdfDocument d;
        QCOMPARE(d.load(r.volumePdfPath), QPdfDocument::Error::None);
        QCOMPARE(d.pageCount(), 2);
        QCOMPARE(pageText(d, 1), QByteArray("SECOND"));
        QPdfBookmarkModel toc;
        toc.setDocument(&d);
        QVERIFY2(toc.rowCount(QModelIndex()) > 0, "bookmarks are listed in the result but missing in the file");
    }
    void volumeOfProtectedFileSaysWhatIsLost()
    {
        // Opens without a password, 40-bit RC4: algorithms 2 and 4 of ISO 32000-1, 7.6.3.
        const auto rc4 = [](const QByteArray &key, QByteArray d) {
            uchar st[256];
            for (int i = 0; i < 256; ++i) st[i] = uchar(i);
            for (int i = 0, j = 0; i < 256; ++i) { j = (j + st[i] + uchar(key.at(i % key.size()))) & 255; std::swap(st[i], st[j]); }
            for (int i = 0, j = 0, k = 0; k < d.size(); ++k) {
                i = (i + 1) & 255; j = (j + st[i]) & 255; std::swap(st[i], st[j]);
                d[k] = char(uchar(d.at(k)) ^ st[(st[i] + st[j]) & 255]);
            }
            return d;
        };
        const auto md5 = [](const QByteArray &d) { return QCryptographicHash::hash(d, QCryptographicHash::Md5); };
        const QByteArray pad = QByteArray::fromHex("28BF4E5E4E758A4164004E56FFFA01082E2E00B6D0683E802F0CA9FE6453697A");
        const QByteArray owner(32, 'O'), id(16, 'i');
        const QByteArray key = md5(pad + owner + QByteArray::fromHex("C4FFFFFF") + id).left(5); // /P -60
        Pdf p;
        const int content = int(p.objs.size()) + 1;
        const QByteArray obj = key + char(content) + QByteArray(4, '\0');
        p.page(210, 297, rc4(md5(obj).left(10), text(20, 250, 12, "PROTECTED")));
        p.trailer = "/ID [<" + id.toHex() + "> <" + id.toHex() + ">] /Encrypt << /Filter /Standard /V 1 /R 2 /P -60 /O <" + owner.toHex() +
                    "> /U <" + rc4(key, pad).toHex() + "> >> ";
        const QString src = p.save(path(QStringLiteral("owner.pdf")));
        QPdfDocument d;
        QCOMPARE(d.load(src), QPdfDocument::Error::None);
        QCOMPARE(pageText(d, 0), QByteArray("PROTECTED"));

        const QString out = path(QStringLiteral("m.pdf"));
        const QJsonObject m = merge({src}, out);
        QVERIFY(!m.value("ok").toBool() && !QFileInfo::exists(out));
        QVERIFY2(m.value("error").toString().contains(QStringLiteral("зашифр")), qPrintable(m.value("error").toString()));

        AiVolumeReleaseRequest q;
        q.volumeCode = QStringLiteral("V3");
        q.outputDir = mDir.filePath(QStringLiteral("vol"));
        q.volumeBaseName = QStringLiteral("owner");
        AiVolumeArtifactEntry e;
        e.artifactId = QStringLiteral("a");
        e.kind = QStringLiteral("pdf");
        e.sourcePath = src;
        q.entries = {e};
        AiVolumeReleaseResult r;
        QVERIFY2(AiVolumeReleaseAssembler::assembleVolume(q, r), qPrintable(r.error));
        QVERIFY2(r.warnings.join(QLatin1Char(' ')).contains(QStringLiteral("растром")), "the lost text layer is not mentioned");
    }
    void volumeContentsPointToRealPages()
    {
        // Title page, contents, then 2 + 3 pages: the documents start on pages 3 and 5.
        AiVolumeReleaseRequest q;
        q.volumeCode = QStringLiteral("V2");
        q.projectName = QStringLiteral("Pump house");
        q.outputDir = mDir.filePath(QStringLiteral("vol"));
        q.volumeBaseName = QStringLiteral("front");
        q.frontMatter.titlePage = q.frontMatter.tableOfContents = q.frontMatter.stampPageNumbers = true;
        for (int i = 0; i < 2; ++i) {
            Pdf p;
            for (int k = 0; k < 2 + i; ++k) p.page(i ? 420 : 210, 297, text(20, 200, 12, "DOC" + QByteArray::number(i + 1) + "PAGE" + QByteArray::number(k + 1)));
            AiVolumeArtifactEntry e;
            e.artifactId = QString::number(i);
            e.kind = QStringLiteral("pdf");
            e.title = QStringLiteral("Document %1").arg(i + 1);
            e.sourcePath = p.save(path(QStringLiteral("d.pdf")));
            q.entries.append(e);
        }
        AiVolumeReleaseResult r;
        QVERIFY2(AiVolumeReleaseAssembler::assembleVolume(q, r), qPrintable(r.error));
        QPdfDocument d;
        QCOMPARE(d.load(r.volumePdfPath), QPdfDocument::Error::None);
        QCOMPARE(d.pageCount(), 7);
        const int start[2] = {3, 5};
        for (int i = 0; i < 2; ++i) {
            QCOMPARE(r.sheetIndex.at(i).startPage, start[i]);
            const QByteArray t = pageText(d, start[i] - 1);
            QVERIFY2(t.contains("DOC" + QByteArray::number(i + 1) + "PAGE1") && t.contains(QByteArray::number(start[i])), t.constData());
            QFile f(q.entries.at(i).sourcePath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(r.sheetIndex.at(i).sourceSha256.toLatin1(), QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
        }
        QVERIFY(pageText(d, 1).contains("3"));
        QVERIFY(qAbs(d.pagePointSize(4).width() / kMm - 420) < 0.3);
    }
    void bookletWithoutADocumentIsNotReady()
    {
        // A source that cannot go into the volume makes the volume incomplete: that is a blocker, not a remark.
        const QString odd = path(QStringLiteral("model.step"));
        QFile f(odd);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("ISO-10303-21;");
        f.close();
        const QJsonObject r = AiDeliverableEngine::assembleExpertiseBooklet(QJsonObject{{"sources", QJsonArray{onePage(text(20, 200, 12, "NOTE NUMBER ONE OF THE VOLUME")), odd}},
            {"cipher", "V3"}, {"output_dir", mDir.filePath(QStringLiteral("exp"))}, {"generate_iul", false}});
        QVERIFY2(r.value("ok").toBool(), qPrintable(r.value("error").toString()));
        QCOMPARE(r.value("result").toObject().value("traffic_light").toString(), QStringLiteral("red"));
    }
    void bookletChecksumsMatchTheFile()
    {
        const QJsonObject r = AiDeliverableEngine::assembleExpertiseBooklet(QJsonObject{{"sources", QJsonArray{onePage(text(20, 200, 12, "NOTE NUMBER ONE OF THE VOLUME"))}},
            {"cipher", "V4"}, {"output_dir", mDir.filePath(QStringLiteral("exp4"))}});
        const QJsonObject o = r.value("result").toObject();
        QFile f(o.value("booklet_pdf_path").toString());
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray d = f.readAll();
        const QString sums = QString::fromUtf8(QJsonDocument(QJsonObject{{"c", o.value("iul_checksums")}}).toJson()).toLower();
        QVERIFY2(sums.contains(QString::fromLatin1(QCryptographicHash::hash(d, QCryptographicHash::Md5).toHex())), qPrintable(sums));
        quint32 crc = 0xFFFFFFFFu; // ISO 3309, reflected polynomial 0xEDB88320
        for (char ch : d) {
            crc ^= uchar(ch);
            for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (crc & 1 ? 0xEDB88320u : 0u);
        }
        QVERIFY2(sums.contains(QString::number(~crc, 16).rightJustified(8, QLatin1Char('0'))), qPrintable(sums));
    }
    void bookletInspectionTellsTextFromBlank()
    {
        // "NOTES" alone on a sheet, a thin drawing without text, an empty page.
        Pdf p;
        p.page(210, 297, text(90, 150, 12, "NOTES"));
        p.page(210, 297, width(0.1) + line(20, 20, 190, 20) + line(20, 20, 20, 270));
        p.page(210, 297, "");
        const QJsonObject r = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{{"file_path", p.save(path(QStringLiteral("b.pdf")))}}).value("result").toObject();
        QCOMPARE(r.value("blank_pages").toArray(), QJsonArray{3});
        QCOMPARE(r.value("pages").toArray().at(0).toObject().value("content_type").toString(), QStringLiteral("text"));
        QVERIFY2(r.value("pages").toArray().at(1).toObject().value("content_type").toString() != QLatin1String("scan"), "a vector drawing is called a scan");
    }

    // ── Raster to CAD ──────────────────────────────────────────────────────
    void scanVectorizedToScale_data()
    {
        QTest::addColumn<int>("dpi");
        for (int d : {150, 300, 600}) QTest::newRow(qPrintable(QString::number(d))) << d;
    }
    void scanVectorizedToScale()
    {
        // Lines and a circle with known centres: 0.5 mm is two line widths of a scan.
        QFETCH(int, dpi);
        const double k = dpi / 25.4;
        QImage img(qRound(210 * k), qRound(148 * k), QImage::Format_Grayscale8);
        img.fill(255);
        {
            QPainter q(&img);
            q.setRenderHint(QPainter::Antialiasing);
            q.setPen(QPen(Qt::black, 0.35 * k, Qt::SolidLine, Qt::FlatCap));
            q.drawLine(QPointF(30, 30) * k, QPointF(180, 30) * k);
            q.drawLine(QPointF(30, 45) * k, QPointF(100, 120) * k);
            q.drawEllipse(QPointF(150, 90) * k, 20 * k, 20 * k);
        }
        AiRasterVectorizeOptions o;
        o.dpi = dpi;
        o.enableOcr = false;
        AiRasterVectorizeResult r;
        QVERIFY2(AiRasterToCadVectorizer::vectorizeImage(img, o, r), qPrintable(r.error));
        QCOMPARE(int(r.circles.size()), 1);
        const auto &c = r.circles.first();
        QVERIFY(std::hypot(c.center.x() - 150, c.center.y() - (148 - 90)) < 0.3 && qAbs(c.radius - 20) < 0.3);
        const auto has = [&](QPointF a, QPointF b) {
            for (const auto &l : r.lines) {
                const auto d = [](QPointF p, QPointF q) { return std::hypot(p.x() - q.x(), p.y() - q.y()); };
                if (qMin(qMax(d(l.p1, a), d(l.p2, b)), qMax(d(l.p1, b), d(l.p2, a))) < 0.5) return true;
            }
            return false;
        };
        QString seen;
        for (const auto &l : r.lines) seen += QStringLiteral("(%1 %2 - %3 %4) ").arg(l.p1.x()).arg(l.p1.y()).arg(l.p2.x()).arg(l.p2.y());
        QVERIFY2(has({30, 118}, {180, 118}), qPrintable(seen));
        QVERIFY2(has({30, 103}, {100, 28}), qPrintable(seen));
    }
};

QTEST_MAIN(TstAuditPdf)
#include "tst_AuditPdf.moc"
