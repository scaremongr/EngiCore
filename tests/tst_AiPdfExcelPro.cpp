#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPdfWriter>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <atomic>
#include <functional>

#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiHostBridge.h"
#include "AiToolCancellation.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiPdfVectorExtractor.h"

// Wave 4 Stream 5: PDF intelligence, vector PDF -> DXF, Excel and volume deliverables.
// Every input is synthesized here; no external files, OCR or MS Office are needed.

namespace {

/// Draws one or more pages in millimetres with a top-left origin.
class MmPdf
{
public:
    MmPdf(const QString &path, const QSizeF &sizeMm) : mWriter(path)
    {
        mWriter.setResolution(600);
        setPage(sizeMm);
        mPainter.begin(&mWriter);
        applyScale();
    }
    ~MmPdf() { mPainter.end(); }

    void newPage(const QSizeF &sizeMm)
    {
        setPage(sizeMm);
        mWriter.newPage();
        applyScale();
    }
    void line(double x1, double y1, double x2, double y2, double w = 0.25, const QColor &c = Qt::black)
    {
        mPainter.setPen(QPen(c, w));
        mPainter.drawLine(QPointF(x1, y1), QPointF(x2, y2));
    }
    void rect(double x, double y, double w, double h, double pen = 0.25)
    {
        mPainter.setPen(QPen(Qt::black, pen));
        mPainter.setBrush(Qt::NoBrush);
        mPainter.drawRect(QRectF(x, y, w, h));
    }
    void text(double x, double baselineY, const QString &s, double sizeMm = 3.0)
    {
        // The font is set in device pixels, so the millimetre scale is lifted while drawing.
        const double k = 600.0 / 25.4;
        mPainter.save();
        mPainter.resetTransform();
        QFont f(QStringLiteral("DejaVu Sans"));
        f.setPixelSize(qRound(sizeMm * 1.35 * k));
        mPainter.setFont(f);
        mPainter.setPen(Qt::black);
        mPainter.drawText(QPointF(x * k, baselineY * k), s);
        mPainter.restore();
    }
    QPainter &painter() { return mPainter; }

private:
    void setPage(const QSizeF &mm)
    {
        const bool land = mm.width() > mm.height();
        const QSizeF portrait = land ? mm.transposed() : mm;
        mWriter.setPageLayout(QPageLayout(QPageSize(portrait, QPageSize::Millimeter, QString(), QPageSize::ExactMatch),
                                          land ? QPageLayout::Landscape : QPageLayout::Portrait, QMarginsF()));
    }
    void applyScale()
    {
        mPainter.resetTransform();
        mPainter.scale(600.0 / 25.4, 600.0 / 25.4);
    }
    QPdfWriter mWriter;
    QPainter mPainter;
};

/// Writes a minimal PDF from raw objects (object 1 must be the catalog).
bool writeRawPdf(const QString &path, const QList<QByteArray> &objects)
{
    QByteArray pdf("%PDF-1.4\n");
    QList<qint64> offsets;
    for (int i = 0; i < objects.size(); ++i) {
        offsets << pdf.size();
        pdf += QByteArray::number(i + 1) + " 0 obj\n" + objects.at(i) + "\nendobj\n";
    }
    const qint64 xref = pdf.size();
    pdf += "xref\n0 " + QByteArray::number(objects.size() + 1) + "\n0000000000 65535 f \n";
    for (qint64 o : offsets) pdf += QByteArray::number(o).rightJustified(10, '0') + " 00000 n \n";
    pdf += "trailer\n<< /Size " + QByteArray::number(objects.size() + 1) + " /Root 1 0 R >>\nstartxref\n" +
           QByteArray::number(xref) + "\n%%EOF\n";
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(pdf) == pdf.size();
}

QByteArray streamObj(const QByteArray &body, const QByteArray &dict = {})
{
    return "<< " + dict + " /Length " + QByteArray::number(body.size()) + " >>\nstream\n" + body + "\nendstream";
}

/// Same objects as writeRawPdf, stored the way CAD plotters do since PDF 1.5: dictionaries in
/// an object stream and a cross-reference stream with a PNG "Up" predictor.
bool writeModernPdf(const QString &path, const QList<QByteArray> &objects)
{
    const auto deflate = [](const QByteArray &d) { return qCompress(d).mid(4); };
    const int objStm = objects.size() + 1, xrefObj = objects.size() + 2;
    QByteArray pdf("%PDF-1.5\n%\xE2\xE3\xCF\xD3\n"), index, packed;
    QList<QByteArray> rows(xrefObj + 1);
    const auto row = [](int type, quint32 a, quint16 b) {
        QByteArray r;
        r.append(char(type));
        for (int s = 24; s >= 0; s -= 8) r.append(char((a >> s) & 0xFF));
        r.append(char(b >> 8)).append(char(b & 0xFF));
        return r;
    };
    rows[0] = row(0, 0, 65535);
    int packedCount = 0;
    for (int i = 0; i < objects.size(); ++i) {
        if (objects.at(i).contains("\nstream\n")) {
            rows[i + 1] = row(1, quint32(pdf.size()), 0);
            pdf += QByteArray::number(i + 1) + " 0 obj\n" + objects.at(i) + "\nendobj\n";
        } else {
            rows[i + 1] = row(2, quint32(objStm), quint16(packedCount++));
            index += QByteArray::number(i + 1) + ' ' + QByteArray::number(packed.size()) + ' ';
            packed += objects.at(i) + '\n';
        }
    }
    rows[objStm] = row(1, quint32(pdf.size()), 0);
    pdf += QByteArray::number(objStm) + " 0 obj\n" +
           streamObj(deflate(index + packed), "/Type /ObjStm /N " + QByteArray::number(packedCount) + " /First " +
                                                  QByteArray::number(index.size()) + " /Filter /FlateDecode") + "\nendobj\n";
    const qint64 xref = pdf.size();
    rows[xrefObj] = row(1, quint32(xref), 0);
    QByteArray table, prev(7, '\0');
    for (const QByteArray &r : rows) {
        table.append(char(2));
        for (int i = 0; i < 7; ++i) table.append(char(uchar(r.at(i)) - uchar(prev.at(i))));
        prev = r;
    }
    pdf += QByteArray::number(xrefObj) + " 0 obj\n" +
           streamObj(deflate(table), "/Type /XRef /Root 1 0 R /W [1 4 2] /Size " + QByteArray::number(xrefObj + 1) +
                                         " /Filter /FlateDecode /DecodeParms << /Predictor 12 /Columns 7 >>") +
           "\nendobj\nstartxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(pdf) == pdf.size();
}

QJsonObject inspectDxf(const QString &dxf)
{
    const QJsonObject res = AiDwgEngine::inspectDwg(QJsonObject{
        {QStringLiteral("file_path"), dxf}, {QStringLiteral("include_quantities"), true}});
    return res.value(QStringLiteral("ok")).toBool() ? res.value(QStringLiteral("result")).toObject() : res;
}

double layerLength(const QJsonObject &inspection, const char *layer)
{
    for (const QJsonValue &l : inspection.value(QStringLiteral("layers")).toArray()) {
        if (l.toObject().value(QStringLiteral("name")).toString() == QLatin1String(layer))
            return l.toObject().value(QStringLiteral("total_length")).toDouble();
    }
    return -1.0;
}

QString compact(const QJsonValue &v)
{
    return QString::fromUtf8(v.isArray() ? QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact)
                                         : QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
}

QJsonObject readPage(const QString &path, int page = 1)
{
    AiPdfReadRequest req;
    req.filePath = path;
    req.pageRange = QString::number(page);
    req.enableOcr = false;
    AiPdfReadResult res;
    if (!AiPdfDocumentReader::readPdf(req, res)) return QJsonObject{{QStringLiteral("error"), res.error}};
    return res.pages.first().toJson();
}

QStringList rowOf(const QJsonArray &rows, const QString &firstCell)
{
    for (const QJsonValue &r : rows) {
        const QStringList cells = r.toVariant().toStringList();
        if (!cells.isEmpty() && cells.first() == firstCell) return cells;
    }
    return {};
}

/// GOST 2.106-like specification: centred headers over left-aligned values, empty cells.
void drawSpecTable(MmPdf &p, double x0, double y0, bool ruled)
{
    const QList<double> w = {10, 60, 65, 12, 18};
    const QList<QStringList> rows = {
        {"Поз.", "Обозначение", "Наименование", "Кол.", "Масса"},
        {"1", "АБВ.301.001", "Плита опорная", "1", "12.5"},
        {"2", "", "Болт М12х40 ГОСТ 7798-70", "8", "0.05"},
        {"3", "", "Шайба 12", "8", ""},
        {"4", "АБВ.301.004", "Втулка", "", "0.8"},
        {"5", "", "Гайка М12", "8", "0.02"},
    };
    double y = y0;
    for (int r = 0; r < rows.size(); ++r, y += 8) {
        double x = x0;
        for (int c = 0; c < w.size(); ++c) {
            const QString t = rows.at(r).at(c);
            const double approx = t.size() * 1.9;
            if (!t.isEmpty()) p.text(r == 0 ? x + (w.at(c) - approx) / 2 : x + 1.5, y + 5.5, t, 2.5);
            if (ruled) p.rect(x, y, w.at(c), 8);
            x += w.at(c);
        }
    }
}

void drawGostStamp(MmPdf &p, double pageW, double pageH)
{
    const double x = pageW - 5 - 185, y = pageH - 5 - 55;
    p.rect(x, y, 185, 55, 0.5);
    p.text(x + 1, y + 24, "Изм.", 1.8);
    p.text(x + 11, y + 24, "Кол.уч", 1.8);
    p.text(x + 22, y + 24, "Лист", 1.8);
    p.text(x + 32, y + 24, "№ док.", 1.8);
    p.text(x + 45, y + 24, "Подп.", 1.8);
    p.text(x + 57, y + 24, "Дата", 1.8);
    p.text(x + 95, y + 8, "2027-15-АР.С1", 5.0);
    p.text(x + 70, y + 20, "Жилой дом по ул. Лесной", 2.5);
    p.text(x + 137, y + 24, "Стадия", 1.8);
    p.text(x + 153, y + 24, "Лист", 1.8);
    p.text(x + 169, y + 24, "Листов", 1.8);
    p.text(x + 141, y + 33, "Р", 2.5);
    p.text(x + 157, y + 33, "3", 2.5);
    p.text(x + 172, y + 33, "12", 2.5);
    p.text(x + 137, y + 48, "ООО Проект", 2.5);
    p.text(x + 70, y + 35, "План этажа", 2.5);
    p.text(x + 100, y + 48, "1:100", 2.5);
}

/// One A3 sheet of a plan. The size text and the circular node differ between revisions.
void drawPlanSheet(MmPdf &p, int sheet, const QString &dimension, double nodeX, int sheetsTotal)
{
    p.rect(20, 5, 395, 287, 0.5);
    for (int i = 0; i <= 6; ++i) p.line(50 + i * 30, 40, 50 + i * 30, 160, 0.35);
    for (int i = 0; i <= 4; ++i) p.line(50, 40 + i * 30, 230, 40 + i * 30, 0.35);
    p.text(130, 36, dimension, 3.5);
    p.painter().setPen(QPen(Qt::black, 0.5));
    p.painter().setBrush(Qt::NoBrush);
    p.painter().drawEllipse(QPointF(nodeX, 200), 8, 8);
    p.text(60, 230, QStringLiteral("Лист чертежа номер %1, участок %2").arg(sheet).arg(sheet * 7), 3.0);
    p.text(60, 240 + sheet * 4, QStringLiteral("Примечание к участку %1").arg(QChar(0x0410 + sheet)), 3.0);
    const double x = 415 - 185, y = 292 - 55;
    p.rect(x, y, 185, 55, 0.5);
    p.text(x + 95, y + 8, "2027-15-АР.С1", 5.0);
    p.text(x + 137, y + 24, "Стадия", 1.8);
    p.text(x + 153, y + 24, "Лист", 1.8);
    p.text(x + 169, y + 24, "Листов", 1.8);
    p.text(x + 141, y + 33, "Р", 2.5);
    p.text(x + 157, y + 33, QString::number(sheet), 2.5);
    p.text(x + 172, y + 33, QString::number(sheetsTotal), 2.5);
}

} // namespace

class tst_AiPdfExcelPro : public QObject
{
    Q_OBJECT
private slots:
    void testS501RuntimeErrorNamesHostNotVProject();
    void testS501SpecTableKeepsEmptyCellsInTheirColumns();
    void testS501SingleTextObjectLineSplitsIntoColumns();
    void testS501TitleBlockGostIsoAsme();
    void testS501DenseDrawingIsReadInSeconds();
    void testS502InsertedSheetDoesNotShiftThePairs();
    void testS502RegionsRedlineAndTableChanges();
    void testS502BoundariesErrorsAndCancel();
    void testS503PlotterSheetBecomesDxfInRealSize();
    void testS503OperatorsFormsClipAndModernXref();
    void testS503RotatedPageMatchesTheDisplayedSheet();
    void testS503ScanScaleBoundariesAndCancel();
};

void tst_AiPdfExcelPro::testS501RuntimeErrorNamesHostNotVProject()
{
    // The old check asked QLibrary for "Qt6Pdf", which fails without the -dev symlink even
    // though QtPdf is already linked, and then blamed a missing file next to VProject.exe.
    const QDir root(QFileInfo(QStringLiteral(__FILE__)).absolutePath() + QStringLiteral("/.."));
    for (const char *rel : {"src/core/AiCadOfficePdfBooklet.cpp", "src/core/documents/AiVolumeReleaseAssembler.cpp",
                            "src/core/documents/AiPdfDocumentReader.cpp"}) {
        QFile f(root.filePath(QLatin1String(rel)));
        QVERIFY2(f.open(QIODevice::ReadOnly), rel);
        const QByteArray src = f.readAll();
        QVERIFY2(!src.contains("VProject.exe"), rel);
    }
    QTemporaryDir tmp;
    const QString pdf = tmp.filePath(QStringLiteral("one.pdf"));
    { MmPdf p(pdf, QSizeF(210, 297)); p.text(30, 30, QStringLiteral("Проверка чтения текста без внешних библиотек")); }
    const QJsonObject res = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{{QStringLiteral("file_path"), pdf}});
    QVERIFY2(res.value(QStringLiteral("ok")).toBool(), qPrintable(compact(res)));
}

void tst_AiPdfExcelPro::testS501SpecTableKeepsEmptyCellsInTheirColumns()
{
    QTemporaryDir tmp;
    for (const bool ruled : {false, true}) {
        const QString pdf = tmp.filePath(ruled ? QStringLiteral("ruled.pdf") : QStringLiteral("plain.pdf"));
        {
            MmPdf p(pdf, QSizeF(210, 297));
            p.text(60, 15, QStringLiteral("Спецификация изделия"), 4.0);
            drawSpecTable(p, 20, 30, ruled);
            drawGostStamp(p, 210, 297);
        }
        const QJsonObject page = readPage(pdf);
        const QJsonArray tables = page.value(QStringLiteral("structured_tables")).toArray();
        QVERIFY2(tables.size() == 1, qPrintable(compact(tables) + compact(page.value(QStringLiteral("table_rows")))));
        const QJsonObject t = tables.first().toObject();
        QCOMPARE(t.value(QStringLiteral("column_count")).toInt(), 5);
        QCOMPARE(t.value(QStringLiteral("header_row_index")).toInt(), 0);
        const QJsonArray rows = t.value(QStringLiteral("rows")).toArray();
        QCOMPARE(rows.size(), 6);
        QCOMPARE(rowOf(rows, QStringLiteral("Поз.")),
                 (QStringList{"Поз.", "Обозначение", "Наименование", "Кол.", "Масса"}));
        QCOMPARE(rowOf(rows, QStringLiteral("1")), (QStringList{"1", "АБВ.301.001", "Плита опорная", "1", "12.5"}));
        QCOMPARE(rowOf(rows, QStringLiteral("2")), (QStringList{"2", "", "Болт М12х40 ГОСТ 7798-70", "8", "0.05"}));
        QCOMPARE(rowOf(rows, QStringLiteral("3")), (QStringList{"3", "", "Шайба 12", "8", ""}));
        QCOMPARE(rowOf(rows, QStringLiteral("4")), (QStringList{"4", "АБВ.301.004", "Втулка", "", "0.8"}));
        QCOMPARE(rowOf(rows, QStringLiteral("5")), (QStringList{"5", "", "Гайка М12", "8", "0.02"}));
        // Legacy flat rows carry the same aligned cells.
        QCOMPARE(rowOf(page.value(QStringLiteral("table_rows")).toArray(), QStringLiteral("3")),
                 (QStringList{"3", "", "Шайба 12", "8", ""}));
        QCOMPARE(page.value(QStringLiteral("title_block_fields")).toObject().value(QStringLiteral("sheet")).toString(),
                 QStringLiteral("3"));
    }
}

void tst_AiPdfExcelPro::testS501SingleTextObjectLineSplitsIntoColumns()
{
    // Report generators emit a whole table line as one Tj with padding spaces or as one TJ
    // with large kerning: PDFium then returns a single rectangle for several columns.
    QTemporaryDir tmp;
    const QString pdf = tmp.filePath(QStringLiteral("mono.pdf"));
    const QByteArray body =
        "BT /F1 10 Tf 60 700 Td (Pos   Code         Name            Qty) Tj "
        "0 -16 Td (1     AB-100       Base plate      2) Tj "
        "0 -16 Td (2                  Washer          16) Tj "
        "0 -16 Td (3     AB-300       Sleeve          4) Tj ET\n"
        "BT /F2 10 Tf 60 400 Td [(Item) -6000 (Total) -6000 (Unit)] TJ "
        "0 -16 Td [(Pipe) -6300 (25) -7500 (m)] TJ 0 -16 Td [(Valve) -5900 (4) -7900 (pcs)] TJ ET\n";
    QVERIFY(writeRawPdf(pdf, {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595 842] /Resources << /Font << /F1 5 0 R /F2 6 0 R >> >> /Contents 4 0 R >>",
        streamObj(body),
        "<< /Type /Font /Subtype /Type1 /BaseFont /Courier >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"
    }));
    const QJsonObject page = readPage(pdf);
    const QJsonArray tables = page.value(QStringLiteral("structured_tables")).toArray();
    QVERIFY2(tables.size() == 2, qPrintable(compact(page)));
    const QJsonArray a = tables.at(0).toObject().value(QStringLiteral("rows")).toArray();
    QCOMPARE(rowOf(a, QStringLiteral("Pos")), (QStringList{"Pos", "Code", "Name", "Qty"}));
    QCOMPARE(rowOf(a, QStringLiteral("1")), (QStringList{"1", "AB-100", "Base plate", "2"}));
    QCOMPARE(rowOf(a, QStringLiteral("2")), (QStringList{"2", "", "Washer", "16"}));
    const QJsonArray b = tables.at(1).toObject().value(QStringLiteral("rows")).toArray();
    QCOMPARE(rowOf(b, QStringLiteral("Item")), (QStringList{"Item", "Total", "Unit"}));
    QCOMPARE(rowOf(b, QStringLiteral("Pipe")), (QStringList{"Pipe", "25", "m"}));
    QCOMPARE(rowOf(b, QStringLiteral("Valve")), (QStringList{"Valve", "4", "pcs"}));
}

void tst_AiPdfExcelPro::testS501TitleBlockGostIsoAsme()
{
    QTemporaryDir tmp;
    const auto fields = [&](const char *name, const QSizeF &mm, const std::function<void(MmPdf &)> &draw) {
        const QString pdf = tmp.filePath(QLatin1String(name));
        { MmPdf p(pdf, mm); draw(p); }
        return readPage(pdf).value(QStringLiteral("title_block_fields")).toObject();
    };

    const QJsonObject gost = fields("gost.pdf", QSizeF(420, 297), [](MmPdf &p) { drawGostStamp(p, 420, 297); });
    QVERIFY2(gost.value("code").toString() == "2027-15-АР.С1", qPrintable(compact(gost)));
    QCOMPARE(gost.value("sheet").toString(), QStringLiteral("3"));
    QCOMPARE(gost.value("sheets_total").toString(), QStringLiteral("12"));
    QCOMPARE(gost.value("stage").toString(), QStringLiteral("Р"));
    QCOMPARE(gost.value("scale").toString(), QStringLiteral("1:100"));
    QCOMPARE(gost.value("organization").toString(), QStringLiteral("ООО Проект"));
    QVERIFY(!gost.value("title").toString().isEmpty());

    const QJsonObject iso = fields("iso.pdf", QSizeF(420, 297), [](MmPdf &p) {
        const double x = 420 - 10 - 180, y = 297 - 10 - 40;
        p.rect(x, y, 180, 40, 0.5);
        p.text(x + 2, y + 4, "Legal owner", 1.8);      p.text(x + 2, y + 10, "Nordic Machines GmbH", 3.0);
        p.text(x + 70, y + 4, "Title", 1.8);           p.text(x + 70, y + 10, "Gear housing", 3.0);
        p.text(x + 70, y + 20, "Document number", 1.8); p.text(x + 70, y + 27, "NM-4410-02", 3.5);
        p.text(x + 130, y + 20, "Rev.", 1.8);          p.text(x + 130, y + 27, "B", 3.0);
        p.text(x + 150, y + 20, "Sheet", 1.8);         p.text(x + 150, y + 27, "2/7", 3.0);
        p.text(x + 2, y + 20, "Scale", 1.8);           p.text(x + 2, y + 27, "1:5", 3.0);
    });
    QVERIFY2(iso.value("code").toString() == "NM-4410-02", qPrintable(compact(iso)));
    QCOMPARE(iso.value("title").toString(), QStringLiteral("Gear housing"));
    QCOMPARE(iso.value("organization").toString(), QStringLiteral("Nordic Machines GmbH"));
    QCOMPARE(iso.value("revision").toString(), QStringLiteral("B"));
    QCOMPARE(iso.value("scale").toString(), QStringLiteral("1:5"));
    QCOMPARE(iso.value("sheet").toString(), QStringLiteral("2"));
    QCOMPARE(iso.value("sheets_total").toString(), QStringLiteral("7"));

    const QJsonObject asme = fields("asme.pdf", QSizeF(431.8, 279.4), [](MmPdf &p) {
        const double x = 431.8 - 10 - 160, y = 279.4 - 10 - 50;
        p.rect(x, y, 160, 50, 0.5);
        p.text(x + 40, y + 5, "ACME Tooling Inc.", 3.5);
        p.text(x + 40, y + 15, "TITLE", 1.8);          p.text(x + 40, y + 22, "SUPPORT BRACKET", 3.5);
        p.text(x + 40, y + 30, "SIZE", 1.8);           p.text(x + 41, y + 37, "B", 3.5);
        p.text(x + 60, y + 30, "DWG. NO.", 1.8);       p.text(x + 60, y + 37, "70-2218", 3.5);
        p.text(x + 140, y + 30, "REV", 1.8);           p.text(x + 141, y + 37, "C", 3.5);
        p.text(x + 40, y + 46, "SCALE: 1/4", 2.2);     p.text(x + 125, y + 46, "SHEET 1 OF 3", 2.2);
    });
    QVERIFY2(asme.value("code").toString() == "70-2218", qPrintable(compact(asme)));
    QCOMPARE(asme.value("title").toString(), QStringLiteral("SUPPORT BRACKET"));
    QCOMPARE(asme.value("revision").toString(), QStringLiteral("C"));
    QCOMPARE(asme.value("scale").toString(), QStringLiteral("1/4"));
    QCOMPARE(asme.value("sheet").toString(), QStringLiteral("1"));
    QCOMPARE(asme.value("sheets_total").toString(), QStringLiteral("3"));

    // Negative case: ordinary text in the corner is not a title block.
    const QJsonObject none = fields("letter.pdf", QSizeF(210, 297), [](MmPdf &p) {
        for (int i = 0; i < 12; ++i) p.text(30, 200 + i * 6, "Обычный текст письма без основной надписи");
    });
    QVERIFY2(none.isEmpty(), qPrintable(compact(none)));
}

void tst_AiPdfExcelPro::testS501DenseDrawingIsReadInSeconds()
{
    // One getSelectionAtIndex() per character reloads the page every time and needs minutes here.
    QTemporaryDir tmp;
    const QString pdf = tmp.filePath(QStringLiteral("dense.pdf"));
    {
        MmPdf p(pdf, QSizeF(841, 594));
        for (int i = 0; i < 20000; ++i) p.line(10 + (i % 400) * 2, 10 + (i / 400) * 8, 11 + (i % 400) * 2, 12 + (i / 400) * 8);
        for (int r = 0; r < 100; ++r) {
            for (int c = 0; c < 20; ++c) p.text(12 + c * 40, 14 + r * 5, QStringLiteral("R%1C%2 x").arg(r).arg(c), 2.0);
        }
    }
    QElapsedTimer clock;
    clock.start();
    const QJsonObject page = readPage(pdf);
    const qint64 ms = clock.elapsed();
    QVERIFY2(ms < 20000, qPrintable(QStringLiteral("%1 ms").arg(ms)));
    const QJsonArray tables = page.value(QStringLiteral("structured_tables")).toArray();
    QVERIFY(!tables.isEmpty());
    QCOMPARE(tables.first().toObject().value(QStringLiteral("column_count")).toInt(), 20);
    qInfo("dense page: %lld ms", static_cast<long long>(ms));
}

void tst_AiPdfExcelPro::testS502InsertedSheetDoesNotShiftThePairs()
{
    QTemporaryDir tmp;
    const QString r1 = tmp.filePath(QStringLiteral("Rev1.pdf")), r2 = tmp.filePath(QStringLiteral("Rev2.pdf"));
    {
        MmPdf p(r1, QSizeF(420, 297));
        for (int i = 1; i <= 4; ++i) {
            if (i > 1) p.newPage(QSizeF(420, 297));
            drawPlanSheet(p, i, QStringLiteral("6000"), 300, 4);
        }
    }
    {
        MmPdf p(r2, QSizeF(210, 297));
        p.text(60, 120, QStringLiteral("ПРОЕКТНАЯ ДОКУМЕНТАЦИЯ"), 5.0);
        p.text(60, 140, QStringLiteral("Титульный лист тома"), 4.0);
        for (int i = 1; i <= 4; ++i) {
            p.newPage(QSizeF(420, 297));
            drawPlanSheet(p, i, i == 3 ? QStringLiteral("6300") : QStringLiteral("6000"), i == 3 ? 320 : 300, 4);
        }
    }
    const QString out = tmp.filePath(QStringLiteral("redline.pdf"));
    const QJsonObject res = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{
        {QStringLiteral("file_path"), r2}, {QStringLiteral("compare_with_path"), r1}, {QStringLiteral("output_diff_pdf"), out}});
    QVERIFY2(res.value("ok").toBool(), qPrintable(compact(res)));
    const QJsonObject o = res.value("result").toObject();
    const QJsonObject sum = o.value("diff_summary").toObject();
    QCOMPARE(sum.value("identical").toBool(true), false);
    QVERIFY2(sum.value("added_pages").toInt() == 1, qPrintable(compact(sum) + compact(o.value("changed_pages"))));
    QCOMPARE(sum.value("removed_pages").toInt(), 0);
    QCOMPARE(sum.value("changed_pages").toInt(), 1);
    QCOMPARE(sum.value("unchanged_pages").toInt(), 3);

    const QJsonArray pages = o.value("changed_pages").toArray();
    QCOMPARE(pages.size(), 2);
    QCOMPARE(pages.at(0).toObject().value("status").toString(), QStringLiteral("added"));
    QCOMPARE(pages.at(0).toObject().value("new_page").toInt(), 1);
    const QJsonObject ch = pages.at(1).toObject();
    QCOMPARE(ch.value("old_page").toInt(), 3);
    QCOMPARE(ch.value("new_page").toInt(), 4);
    QCOMPARE(ch.value("removed_text").toArray(), (QJsonArray{QStringLiteral("6000")}));
    QCOMPARE(ch.value("added_text").toArray(), (QJsonArray{QStringLiteral("6300")}));

    // The size text sits at (130..145, 32..37) mm, the node moved from x=300 to x=320 at y=200.
    bool dim = false, node = false;
    for (const QJsonValue &v : o.value("changed_regions").toArray()) {
        if (v.toObject().value("new_page").toInt() != 4) continue;
        const QJsonArray mm = v.toObject().value("rect_mm").toArray();
        const QRectF r(mm.at(0).toDouble(), mm.at(1).toDouble(), mm.at(2).toDouble(), mm.at(3).toDouble());
        dim = dim || (r.top() > 28 && r.bottom() < 40 && r.left() > 126 && r.right() < 150);
        node = node || (r.contains(QPointF(328, 200)) && r.top() > 188 && r.bottom() < 212);
    }
    QVERIFY2(dim && node, qPrintable(compact(o.value("changed_regions"))));

    QPdfDocument check;
    QCOMPARE(check.load(out), QPdfDocument::Error::None);
    QCOMPARE(check.pageCount(), 2);
    QVERIFY(qAbs(check.pagePointSize(1).width() - 420 * 72 / 25.4) < 3.0);

    // Same file against itself: identical, no Redline file, no images.
    const QString noOut = tmp.filePath(QStringLiteral("none.pdf"));
    const QJsonObject same = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{
        {QStringLiteral("file_path"), r2}, {QStringLiteral("compare_with_path"), r2}, {QStringLiteral("output_diff_pdf"), noOut}});
    QVERIFY(same.value("result").toObject().value("diff_summary").toObject().value("identical").toBool());
    QVERIFY(!same.value("result").toObject().contains(QStringLiteral("_vision_images")));
    QVERIFY(!QFileInfo::exists(noOut));
}

void tst_AiPdfExcelPro::testS502RegionsRedlineAndTableChanges()
{
    QTemporaryDir tmp;
    const auto make = [&](const char *name, const QString &qty, double shift) {
        const QString path = tmp.filePath(QLatin1String(name));
        MmPdf p(path, QSizeF(210, 297));
        p.painter().translate(shift, 0);
        const QList<QStringList> rows = {{"Поз.", "Наименование", "Кол."}, {"1", "Плита", "4"}, {"2", "Болт", qty}, {"3", "Гайка", "8"}};
        for (int r = 0; r < rows.size(); ++r) {
            p.text(30 + shift, 50 + r * 8, rows.at(r).at(0));
            p.text(50 + shift, 50 + r * 8, rows.at(r).at(1));
            p.text(120 + shift, 50 + r * 8, rows.at(r).at(2));
            p.line(28, 52 + r * 8, 140, 52 + r * 8);
        }
        p.rect(30, 150, 120, 60, 0.7);
        return path;
    };
    const QString a = make("a.pdf", QStringLiteral("8"), 0.0), b = make("b.pdf", QStringLiteral("16"), 0.0);
    const QString shifted = make("c.pdf", QStringLiteral("8"), 1.5);

    const QJsonObject o = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{
        {QStringLiteral("file_path"), b}, {QStringLiteral("compare_with_path"), a}}).value("result").toObject();
    const QJsonArray tc = o.value("changed_pages").toArray().at(0).toObject().value("table_changes").toArray();
    QVERIFY2(tc.size() == 1, qPrintable(compact(o.value("changed_pages"))));
    QCOMPARE(tc.at(0).toObject().value("row_key").toString(), QStringLiteral("2"));
    QCOMPARE(tc.at(0).toObject().value("column").toString(), QStringLiteral("Кол."));
    QCOMPARE(tc.at(0).toObject().value("old").toString(), QStringLiteral("8"));
    QCOMPARE(tc.at(0).toObject().value("new").toString(), QStringLiteral("16"));
    QCOMPARE(o.value("changed_regions").toArray().size(), 1);

    // The Redline image keeps the legend colours: unchanged, removed, added.
    const QString url = o.value("_vision_images").toArray().at(0).toString();
    QVERIFY(url.startsWith(QStringLiteral("data:image/png;base64,")));
    const QImage img = QImage::fromData(QByteArray::fromBase64(url.mid(22).toLatin1())).convertToFormat(QImage::Format_RGB32);
    int common = 0, added = 0, removed = 0;
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            const QRgb c = img.pixel(x, y);
            common += c == qRgb(0x94, 0xA3, 0xB8);
            added += c == qRgb(0x16, 0xA3, 0x4A);
            removed += c == qRgb(0xDC, 0x26, 0x26);
        }
    }
    QVERIFY2(common > 500 && added > 5 && removed > 5, qPrintable(QStringLiteral("%1 %2 %3").arg(common).arg(added).arg(removed)));

    // A sheet printed with another margin is not a sheet full of changes.
    const QJsonObject s = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{
        {QStringLiteral("file_path"), shifted}, {QStringLiteral("compare_with_path"), a}}).value("result").toObject();
    QVERIFY2(s.value("changed_regions").toArray().isEmpty(), qPrintable(compact(s.value("changed_regions"))));
}

void tst_AiPdfExcelPro::testS502BoundariesErrorsAndCancel()
{
    QTemporaryDir tmp, outside;
    const QString a = tmp.filePath(QStringLiteral("a.pdf")), b = tmp.filePath(QStringLiteral("b.pdf"));
    { MmPdf p(a, QSizeF(210, 297)); p.text(30, 30, QStringLiteral("Версия один")); }
    { MmPdf p(b, QSizeF(210, 297)); p.text(30, 30, QStringLiteral("Версия два")); }
    const auto run = [&](QJsonObject extra) {
        extra.insert(QStringLiteral("file_path"), b);
        if (!extra.contains(QStringLiteral("compare_with_path"))) extra.insert(QStringLiteral("compare_with_path"), a);
        return AiCadOfficeEngine::inspectPdfBooklet(extra);
    };
    const QJsonArray roots{QFileInfo(tmp.path()).canonicalFilePath()};
    const QString evil = outside.filePath(QStringLiteral("x.pdf"));

    QVERIFY(!run({{"output_diff_pdf", evil}, {"_allowed_write_roots", roots}, {"_allowed_read_roots", roots}}).value("ok").toBool());
    QVERIFY(!QFileInfo::exists(evil));
    QVERIFY(QFile::copy(a, evil));
    QVERIFY(!run({{"compare_with_path", evil}, {"_allowed_read_roots", roots}}).value("ok").toBool());
    QVERIFY(!run({{"compare_with_path", tmp.filePath("missing.pdf")}}).value("ok").toBool());

    // Neither a source revision nor an existing file may be replaced silently.
    QFile fa(a);
    QVERIFY(fa.open(QIODevice::ReadOnly));
    const QByteArray before = fa.readAll();
    fa.close();
    QVERIFY(!run({{"output_diff_pdf", a}, {"overwrite_dest", true}}).value("ok").toBool());
    const QString busy = tmp.filePath(QStringLiteral("busy.pdf"));
    { QFile f(busy); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("keep"); }
    QVERIFY(!run({{"output_diff_pdf", busy}}).value("ok").toBool());
    { QFile f(busy); QVERIFY(f.open(QIODevice::ReadOnly)); QCOMPARE(f.readAll(), QByteArray("keep")); }
    QVERIFY(run({{"output_diff_pdf", busy}, {"overwrite_dest", true}}).value("ok").toBool());
    QVERIFY(fa.open(QIODevice::ReadOnly));
    QCOMPARE(fa.readAll(), before);

    std::atomic_bool cancel{true};
    AiToolCancelScope scope(&cancel);
    QVERIFY(!run({{"output_diff_pdf", tmp.filePath("c.pdf")}}).value("ok").toBool());
    QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("c.pdf"))));
    QVERIFY(QDir(tmp.path()).entryList({QStringLiteral(".aipdf*")}, QDir::Files | QDir::Hidden).isEmpty());
}

void tst_AiPdfExcelPro::testS503PlotterSheetBecomesDxfInRealSize()
{
    QTemporaryDir tmp;
    const QString pdf = tmp.filePath(QStringLiteral("plan.pdf")), dxf = tmp.filePath(QStringLiteral("plan.dxf"));
    {
        MmPdf p(pdf, QSizeF(420, 297));
        p.rect(20, 5, 395, 287, 0.5);
        p.line(50, 40, 170, 40, 0.25);
        p.line(50, 40, 50, 100, 0.25);
        p.painter().setPen(QPen(Qt::black, 0.25));
        p.painter().drawEllipse(QPointF(300, 150), 20, 20);
        p.text(60, 230, QStringLiteral("План этажа Ø20 М 1:50"), 5.0);
    }
    const QJsonObject res = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{
        {QStringLiteral("file_path"), pdf}, {QStringLiteral("export_dxf_path"), dxf},
        {QStringLiteral("export_page"), 1}, {QStringLiteral("drawing_scale"), QStringLiteral("1:50")}});
    QVERIFY2(res.value(QStringLiteral("ok")).toBool(), qPrintable(compact(res)));
    const QJsonObject st = res.value(QStringLiteral("result")).toObject().value(QStringLiteral("vector_export")).toObject();
    QVERIFY2(st.value(QStringLiteral("dxf_created")).toBool(), qPrintable(compact(st)));
    QCOMPARE(st.value(QStringLiteral("lines_count")).toInt(), 2);
    QCOMPARE(st.value(QStringLiteral("polylines_count")).toInt(), 2);
    QVERIFY(st.value(QStringLiteral("texts_count")).toInt() >= 1);
    QVERIFY(!st.value(QStringLiteral("is_raster_only_scan")).toBool());

    // AiDwgCore opens the file natively and measures model millimetres.
    const QJsonObject cad = inspectDxf(dxf);
    const QJsonArray ext = cad.value(QStringLiteral("model_extents")).toArray();
    QVERIFY2(ext.size() == 4, qPrintable(compact(cad)));
    QVERIFY2(qAbs(ext.at(2).toDouble() - ext.at(0).toDouble() - 395 * 50) < 2.0, qPrintable(compact(ext)));
    QVERIFY2(qAbs(ext.at(3).toDouble() - ext.at(1).toDouble() - 287 * 50) < 2.0, qPrintable(compact(ext)));
    const double thick = layerLength(cad, "PDF_THICK"), thin = layerLength(cad, "PDF_LINES");
    QVERIFY2(qAbs(thick - 2 * (395 + 287) * 50) < 4.0, qPrintable(QString::number(thick)));
    QVERIFY2(qAbs(thin - (180 + 2 * M_PI * 20) * 50) < 12.0, qPrintable(QString::number(thin)));
    QVERIFY2(compact(cad.value(QStringLiteral("texts"))).contains(QStringLiteral("План этажа Ø20 М 1:50")),
             qPrintable(compact(cad.value(QStringLiteral("texts")))));
}

void tst_AiPdfExcelPro::testS503OperatorsFormsClipAndModernXref()
{
    QTemporaryDir tmp;
    const QByteArray body =
        "2.834645669 0 0 2.834645669 0 0 cm 1 g 0 0 210 297 re f 0 g\n"
        "0.25 w 10 20 m 110 20 l S\n"
        "0.7 w 10 30 50 40 re S\n"
        "q [3 1] 0 d 0.25 w 10 100 m 60 100 l S Q\n"
        "q 1 0 0 1 100 100 cm /Fm1 Do Q\n"
        "0.5 g 10 200 20 10 re f\n"
        "q 0.25 w 0 250 50 20 re W n 0 260 m 100 260 l S Q\n"
        "0.25 w 160 50 m 160 55.5228475 155.5228475 60 150 60 c 144.4771525 60 140 55.5228475 140 50 c S\n"
        "BT /F1 5 Tf 0 1 -1 0 190 40 Tm (AXIS-7) Tj ET\n";
    const QList<QByteArray> objects = {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595.2756 841.8898] /Resources << /Font << /F1 5 0 R >> "
        "/XObject << /Fm1 6 0 R >> >> /Contents 4 0 R >>",
        streamObj(qCompress(body).mid(4), "/Filter /FlateDecode"),
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>",
        streamObj("0.1 w 0 0 m 10 0 l 10 10 l S", "/Type /XObject /Subtype /Form /BBox [-1 -1 20 20] /Matrix [2 0 0 2 0 0]")
    };
    const QString classic = tmp.filePath(QStringLiteral("classic.pdf")), modern = tmp.filePath(QStringLiteral("modern.pdf"));
    QVERIFY(writeRawPdf(classic, objects));
    QVERIFY(writeModernPdf(modern, objects));
    for (const QString &pdf : {classic, modern}) {
        AiPdfVectorRequest req;
        req.pdfPath = pdf;
        req.drawingScale = 10.0;
        AiPdfVectorPage page;
        QVERIFY2(AiPdfVectorExtractor::extractPage(req, page), qPrintable(pdf + page.error));
        QVERIFY2(page.limitations.isEmpty(), qPrintable(page.limitations.join(QLatin1Char('\n'))));
        QCOMPARE(page.whiteFillsSkipped, 1);
        const QString dxf = pdf + QStringLiteral(".dxf");
        QString err;
        QVERIFY2(AiPdfVectorExtractor::writeDxf(page, dxf, false, &err), qPrintable(err));
        const QJsonObject cad = inspectDxf(dxf);
        const double thin = layerLength(cad, "PDF_LINES");
        // 100 + 50 inside the clip + 40 in the scaled form + a half circle of radius 10.
        QVERIFY2(qAbs(thin - (190 + M_PI * 10) * 10) < 1.0, qPrintable(QString::number(thin) + compact(cad)));
        QVERIFY(qAbs(layerLength(cad, "PDF_THICK") - 1800) < 0.05);
        QVERIFY(qAbs(layerLength(cad, "PDF_DASHED") - 500) < 0.05);
        const AiPdfVectorEntity *fill = nullptr, *label = nullptr;
        for (const AiPdfVectorEntity &e : page.entities) {
            if (e.layer == QLatin1String("PDF_HATCH_FILL")) fill = &e;
            if (e.kind == AiPdfVectorEntity::Kind::Text) label = &e;
        }
        QVERIFY(fill && fill->closed && fill->filled);
        QVERIFY(label);
        QCOMPARE(label->text, QStringLiteral("AXIS-7"));
        QVERIFY(qAbs(label->rotationDeg - 90) < 0.01);
        QVERIFY(qAbs(label->points.first().x() - 1900) < 0.05 && qAbs(label->points.first().y() - 400) < 0.05);
    }
}

void tst_AiPdfExcelPro::testS503RotatedPageMatchesTheDisplayedSheet()
{
    QTemporaryDir tmp;
    const QString pdf = tmp.filePath(QStringLiteral("rot.pdf"));
    // A landscape sheet stored as portrait with /Rotate 90 and a box that does not start at 0.
    QVERIFY(writeRawPdf(pdf, {
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R] /Count 1 /Rotate 90 /MediaBox [100 50 695.2756 891.8898] >>",
        "<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
        streamObj("2.834645669 0 0 2.834645669 100 50 cm 0.25 w 10 20 m 10 120 l S\n"
                  "BT /F1 5 Tf 0 1 -1 0 30 40 Tm (LEVEL) Tj ET"),
        "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"
    }));
    AiPdfVectorRequest req;
    req.pdfPath = pdf;
    AiPdfVectorPage page;
    QVERIFY2(AiPdfVectorExtractor::extractPage(req, page), qPrintable(page.error));
    QVERIFY(qAbs(page.pageMm.width() - 297) < 0.01 && qAbs(page.pageMm.height() - 210) < 0.01);
    bool lineOk = false, textOk = false;
    for (const AiPdfVectorEntity &e : page.entities) {
        if (e.kind == AiPdfVectorEntity::Kind::Line) {
            lineOk = qAbs(e.points.at(0).y() - 200) < 0.01 && qAbs(e.points.at(1).y() - 200) < 0.01 &&
                     qAbs(qAbs(e.points.at(0).x() - e.points.at(1).x()) - 100) < 0.01;
        }
        if (e.kind == AiPdfVectorEntity::Kind::Text) textOk = e.text == QLatin1String("LEVEL") && qAbs(e.rotationDeg) < 0.01;
    }
    QVERIFY(lineOk);
    QVERIFY(textOk);
    // The text layer uses the same displayed sheet, otherwise stamps on such pages are lost.
    const QJsonObject read = readPage(pdf);
    const QJsonObject rect = read.value(QStringLiteral("fragments")).toArray().at(0).toObject().value(QStringLiteral("region"))
                                 .toObject().value(QStringLiteral("normalized_rect")).toObject();
    QVERIFY2(qAbs(rect.value(QStringLiteral("x")).toDouble() - 40.0 / 297) < 0.01, qPrintable(compact(read)));
    QVERIFY2(qAbs(rect.value(QStringLiteral("y")).toDouble() + rect.value(QStringLiteral("height")).toDouble() - 30.0 / 210) < 0.01,
             qPrintable(compact(read)));
    QCOMPARE(read.value(QStringLiteral("rotation_degrees")).toInt(), 90);
}

void tst_AiPdfExcelPro::testS503ScanScaleBoundariesAndCancel()
{
    QTemporaryDir tmp, outside;
    const QString scan = tmp.filePath(QStringLiteral("scan.pdf")), plan = tmp.filePath(QStringLiteral("plan.pdf"));
    {
        QImage img(400, 300, QImage::Format_RGB32);
        for (int y = 0; y < 300; ++y) for (int x = 0; x < 400; ++x) img.setPixel(x, y, qRgb(x % 256, y % 256, (x * y) % 256));
        MmPdf p(scan, QSizeF(297, 210));
        p.painter().drawImage(QRectF(0, 0, 297, 210), img);
    }
    { MmPdf p(plan, QSizeF(297, 210)); p.line(10, 10, 110, 10); }
    const auto run = [&](const QString &src, const QString &dxf, QJsonObject extra = {}) {
        extra.insert(QStringLiteral("file_path"), src);
        extra.insert(QStringLiteral("export_dxf_path"), dxf);
        return AiCadOfficeEngine::inspectPdfBooklet(extra);
    };
    const QString out = tmp.filePath(QStringLiteral("o.dxf"));

    // A scan is reported as a scan and never becomes an empty drawing.
    const QJsonObject s = run(scan, out);
    const QJsonObject st = s.value(QStringLiteral("result")).toObject().value(QStringLiteral("vector_export")).toObject();
    QVERIFY2(st.value(QStringLiteral("is_raster_only_scan")).toBool(), qPrintable(compact(s)));
    QCOMPARE(st.value(QStringLiteral("vector_paths_count")).toInt(), 0);
    QVERIFY(st.value(QStringLiteral("raster_images_count")).toInt() > 0);
    QVERIFY(!st.value(QStringLiteral("dxf_created")).toBool() && !QFileInfo::exists(out));

    double k = 0;
    QVERIFY(AiPdfVectorExtractor::parseDrawingScale(QStringLiteral("М 1:100"), k) && qFuzzyCompare(k, 100.0));
    QVERIFY(AiPdfVectorExtractor::parseDrawingScale(QStringLiteral("2:1"), k) && qFuzzyCompare(k, 0.5));
    for (const char *bad : {"1:0", "0", "abc", "-5", "1:"}) QVERIFY2(!AiPdfVectorExtractor::parseDrawingScale(QLatin1String(bad), k), bad);
    QVERIFY(!run(plan, out, {{"drawing_scale", "1:0"}}).value("ok").toBool());
    QVERIFY(!run(plan, out, {{"export_page", 9}}).value("ok").toBool());
    QVERIFY(!run(plan, tmp.filePath("o.dwg")).value("ok").toBool());
    const QString evil = outside.filePath(QStringLiteral("x.dxf"));
    const QJsonArray roots{QFileInfo(tmp.path()).canonicalFilePath()};
    QVERIFY(!run(plan, evil, {{"_allowed_write_roots", roots}, {"_allowed_read_roots", roots}}).value("ok").toBool());
    QVERIFY(!QFileInfo::exists(evil) && !QFileInfo::exists(out));

    QVERIFY(run(plan, out).value("ok").toBool());
    QVERIFY(!run(plan, out).value("ok").toBool());
    QVERIFY(run(plan, out, {{"overwrite_dest", true}}).value("ok").toBool());

    // A damaged file ends with an error or a stated limitation, not with a crash or a silent result.
    QFile f(plan);
    QVERIFY(f.open(QIODevice::ReadOnly));
    const QByteArray good = f.readAll();
    for (int cut = 100; cut < good.size(); cut += qMax<int>(1, good.size() / 23)) {
        const QString broken = tmp.filePath(QStringLiteral("broken.pdf"));
        { QFile b(broken); QVERIFY(b.open(QIODevice::WriteOnly)); b.write(good.left(cut)); }
        AiPdfVectorRequest req;
        req.pdfPath = broken;
        AiPdfVectorPage page;
        if (!AiPdfVectorExtractor::extractPage(req, page)) QVERIFY(!page.error.isEmpty());
        else QVERIFY(page.vectorPathsCount > 0 || !page.limitations.isEmpty());
    }

    std::atomic_bool cancel{true};
    AiToolCancelScope scope(&cancel);
    AiPdfVectorRequest req;
    req.pdfPath = plan;
    AiPdfVectorPage page;
    QVERIFY(!AiPdfVectorExtractor::extractPage(req, page));
    QVERIFY(!page.error.isEmpty());
}

QTEST_MAIN(tst_AiPdfExcelPro)
#include "tst_AiPdfExcelPro.moc"
