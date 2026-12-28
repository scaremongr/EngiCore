#include <QCoreApplication>
#include <QCryptographicHash>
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
#include <QtMath>
#include <QtTest/QtTest>
#include <atomic>
#include <functional>

#include "AiCadOfficeEngine.h"
#include "AiDeliverableEngine.h"
#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiReconciliationEngine.h"
#include "AiToolCancellation.h"
#include "documents/AiExcelFormulaEvaluator.h"
#include "documents/AiExcelWorkbookModel.h"
#include "documents/AiOoxmlPackage.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiPdfVectorExtractor.h"
#include "documents/AiVolumeReleaseAssembler.h"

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

// ── Synthetic workbook ──────────────────────────────────────────────────────
const char kXl[] = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
const char kMainNs[] = "xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
                       "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"";
const char kRelType[] = "http://schemas.openxmlformats.org/officeDocument/2006/relationships/";

QByteArray relsXml(const QList<QPair<QByteArray, QByteArray>> &typeTarget)
{
    QByteArray x = QByteArray(kXl) + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
    for (int i = 0; i < typeTarget.size(); ++i) {
        x += "<Relationship Id=\"rId" + QByteArray::number(i + 1) + "\" Type=\"" + kRelType + typeTarget.at(i).first +
             "\" Target=\"" + typeTarget.at(i).second + "\"/>";
    }
    return x + "</Relationships>";
}

/// "=..." is a formula, "{=...}" an array formula, digits are numbers, the rest is text.
QByteArray cellXml(const QString &ref, const QString &v)
{
    const QByteArray open = "<c r=\"" + ref.toUtf8() + "\"";
    if (v.startsWith(QLatin1Char('='))) return open + "><f>" + v.mid(1).toHtmlEscaped().toUtf8() + "</f></c>";
    if (v.startsWith(QLatin1String("{="))) {
        return open + "><f t=\"array\" ref=\"" + ref.toUtf8() + "\">" + v.mid(2, v.size() - 3).toHtmlEscaped().toUtf8() + "</f></c>";
    }
    bool num = false;
    v.toDouble(&num);
    if (num) return open + "><v>" + v.toUtf8() + "</v></c>";
    return open + " t=\"inlineStr\"><is><t>" + v.toHtmlEscaped().toUtf8() + "</t></is></c>";
}

QByteArray sheetXml(const QList<QStringList> &rows, const QByteArray &tail = {})
{
    QByteArray x = QByteArray(kXl) + "<worksheet " + kMainNs + "><sheetData>";
    for (int r = 0; r < rows.size(); ++r) {
        x += "<row r=\"" + QByteArray::number(r + 1) + "\">";
        for (int c = 0; c < rows.at(r).size(); ++c) {
            if (!rows.at(r).at(c).isEmpty()) x += cellXml(QChar('A' + c) + QString::number(r + 1), rows.at(r).at(c));
        }
        x += "</row>";
    }
    return x + "</sheetData>" + tail + "</worksheet>";
}

/// Sheet "Спец" holds the table "Ведомость" (A1:E6 with a totals row), a chart, list validation
/// and conditional formatting; sheet "Расчёт" holds the given formulas in column B.
bool writeTableWorkbook(const QString &path, const QStringList &formulas)
{
    const QList<QStringList> spec = {
        {"Поз.", "Марка", "Кол.", "Масса", "Итого"},
        {"1", "Б1", "2", "10.5", "=Ведомость[[#This Row],[Кол.]]*Ведомость[[#This Row],[Масса]]"},
        {"2", "К1", "4", "8", "=Ведомость[[#This Row],[Кол.]]*Ведомость[[#This Row],[Масса]]"},
        {"3", "Б1", "6", "12", "=[@[Кол.]]*[@Масса]"},
        {"4", "П1", "1", "30", "=Ведомость[[#This Row],[Кол.]]*Ведомость[[#This Row],[Масса]]"},
        {"Всего", "", "=SUBTOTAL(109,Ведомость[Кол.])", "", ""}};
    QList<QStringList> calc;
    for (int i = 0; i < formulas.size(); ++i) calc.append({QString::number(i + 1), formulas.at(i)});
    const QByteArray table = QByteArray(kXl) + "<table " + kMainNs +
        " id=\"1\" name=\"Ведомость\" displayName=\"Ведомость\" ref=\"A1:E6\" totalsRowCount=\"1\"><autoFilter ref=\"A1:E5\"/>"
        "<tableColumns count=\"5\"><tableColumn id=\"1\" name=\"Поз.\"/><tableColumn id=\"2\" name=\"Марка\"/>"
        "<tableColumn id=\"3\" name=\"Кол.\" totalsRowFunction=\"sum\"/><tableColumn id=\"4\" name=\"Масса\"/>"
        "<tableColumn id=\"5\" name=\"Итого\"/></tableColumns><tableStyleInfo name=\"TableStyleMedium2\"/></table>";
    const QByteArray tail =
        "<conditionalFormatting sqref=\"D2:D5\"><cfRule type=\"expression\" dxfId=\"0\" priority=\"1\"><formula>$D2&gt;10</formula></cfRule></conditionalFormatting>"
        "<dataValidations count=\"1\"><dataValidation type=\"list\" allowBlank=\"1\" sqref=\"B2:B5 G9\"><formula1>$G$3:$G$8</formula1></dataValidation></dataValidations>"
        "<drawing r:id=\"rId2\"/><tableParts count=\"1\"><tablePart r:id=\"rId1\"/></tableParts>"
        "<extLst><ext uri=\"{CCE6A557-97BC-4b89-ADB6-D9C93CAAB3DF}\" xmlns:x14=\"http://schemas.microsoft.com/office/spreadsheetml/2009/9/main\">"
        "<x14:dataValidations xmlns:xm=\"http://schemas.microsoft.com/office/excel/2006/main\" count=\"1\"><x14:dataValidation type=\"decimal\">"
        "<x14:formula1><xm:f>Расчёт!$A$1</xm:f></x14:formula1><xm:sqref>C2:C5</xm:sqref></x14:dataValidation></x14:dataValidations></ext></extLst>";
    const QByteArray calcTail =
        "<conditionalFormatting sqref=\"A1:A9\"><cfRule type=\"expression\" priority=\"1\"><formula>Спец!$C$5&gt;A1</formula></cfRule></conditionalFormatting>";
    const QByteArray workbook = QByteArray(kXl) + "<workbook " + kMainNs +
        "><sheets><sheet name=\"Спец\" sheetId=\"1\" r:id=\"rId1\"/><sheet name=\"Расчёт\" sheetId=\"2\" r:id=\"rId2\"/></sheets>"
        "<definedNames><definedName name=\"Количества\">Ведомость[Кол.]</definedName><definedName name=\"Коэф\">1</definedName>"
        "<definedName name=\"Коэф\" localSheetId=\"0\">2</definedName><definedName name=\"Коэф\" localSheetId=\"1\">1.5</definedName>"
        "<definedName name=\"Масса_всего\">Спец!$D$2:$D$5</definedName>"
        "<definedName name=\"Петля_А\">Петля_Б</definedName><definedName name=\"Петля_Б\">Петля_А</definedName></definedNames></workbook>";
    const QByteArray chart = QByteArray(kXl) +
        "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\"><c:chart><c:plotArea><c:barChart><c:ser><c:idx val=\"0\"/>"
        "<c:val><c:numRef><c:f>Спец!$C$2:$C$5</c:f><c:numCache><c:ptCount val=\"4\"/></c:numCache></c:numRef></c:val></c:ser></c:barChart></c:plotArea></c:chart></c:chartSpace>";
    const QByteArray drawing = QByteArray(kXl) +
        "<xdr:wsDr xmlns:xdr=\"http://schemas.openxmlformats.org/drawingml/2006/spreadsheetDrawing\"><xdr:twoCellAnchor><xdr:from><xdr:col>7</xdr:col>"
        "<xdr:colOff>0</xdr:colOff><xdr:row>1</xdr:row><xdr:rowOff>0</xdr:rowOff></xdr:from><xdr:to><xdr:col>12</xdr:col><xdr:colOff>0</xdr:colOff><xdr:row>15</xdr:row>"
        "<xdr:rowOff>0</xdr:rowOff></xdr:to><xdr:graphicFrame><a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\"><a:graphicData "
        "uri=\"http://schemas.openxmlformats.org/drawingml/2006/chart\"><c:chart xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" r:id=\"rId1\"/></a:graphicData></a:graphic></xdr:graphicFrame></xdr:twoCellAnchor></xdr:wsDr>";
    const QByteArray styles = QByteArray(kXl) + "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><dxfs count=\"1\"><dxf><font><b/></font></dxf></dxfs></styleSheet>";
    QByteArray types = QByteArray(kXl) + "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>";
    for (const auto &t : QList<QPair<QByteArray, QByteArray>>{{"workbook", "spreadsheetml.sheet.main"}, {"worksheets/sheet1", "spreadsheetml.worksheet"},
             {"worksheets/sheet2", "spreadsheetml.worksheet"}, {"tables/table1", "spreadsheetml.table"}, {"styles", "spreadsheetml.styles"},
             {"drawings/drawing1", "drawing"}, {"charts/chart1", "drawingml.chart"}}) {
        types += "<Override PartName=\"/xl/" + t.first + ".xml\" ContentType=\"application/vnd.openxmlformats-officedocument." + t.second + "+xml\"/>";
    }
    return AiCadOfficeEngine::writeStoreZip(path, {
        {"[Content_Types].xml", types + "</Types>"},
        {"_rels/.rels", relsXml({{"officeDocument", "xl/workbook.xml"}})},
        {"xl/workbook.xml", workbook},
        {"xl/_rels/workbook.xml.rels", relsXml({{"worksheet", "worksheets/sheet1.xml"}, {"worksheet", "worksheets/sheet2.xml"}, {"styles", "styles.xml"}})},
        {"xl/worksheets/sheet1.xml", sheetXml(spec, tail)},
        {"xl/worksheets/sheet2.xml", sheetXml(calc, calcTail)},
        {"xl/worksheets/_rels/sheet1.xml.rels", relsXml({{"table", "../tables/table1.xml"}, {"drawing", "../drawings/drawing1.xml"}})},
        {"xl/tables/table1.xml", table},
        {"xl/drawings/drawing1.xml", drawing},
        {"xl/drawings/_rels/drawing1.xml.rels", relsXml({{"chart", "../charts/chart1.xml"}})},
        {"xl/charts/chart1.xml", chart},
        {"xl/styles.xml", styles}});
}

QByteArray partOf(const QString &xlsx, const char *part)
{
    AiOoxmlPackage pkg;
    QString err;
    if (!pkg.open(xlsx, AiOoxmlArchive::effectiveDefaultLimits(), &err)) return "OPEN FAILED: " + err.toUtf8();
    return pkg.partBytes(QLatin1String(part));
}

QString sha256Of(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
}

/// Fragment of the page whose whole text equals `text`, as a rectangle in displayed millimetres.
QRectF textRectMm(const QString &path, int page, const QString &text)
{
    const QJsonObject o = readPage(path, page);
    const double w = o.value(QStringLiteral("page_width_pt")).toDouble() * 25.4 / 72, h = o.value(QStringLiteral("page_height_pt")).toDouble() * 25.4 / 72;
    for (const QJsonValue &v : o.value(QStringLiteral("fragments")).toArray()) {
        if (v.toObject().value(QStringLiteral("text")).toString() != text) continue;
        const QJsonObject r = v.toObject().value(QStringLiteral("region")).toObject().value(QStringLiteral("normalized_rect")).toObject();
        return QRectF(r.value(QStringLiteral("x")).toDouble() * w, r.value(QStringLiteral("y")).toDouble() * h,
                      r.value(QStringLiteral("width")).toDouble() * w, r.value(QStringLiteral("height")).toDouble() * h);
    }
    return {};
}

int vectorPaths(const QString &path, int page)
{
    AiPdfVectorRequest req;
    req.pdfPath = path;
    req.pageNumber = page;
    AiPdfVectorPage out;
    return AiPdfVectorExtractor::extractPage(req, out) ? out.vectorPathsCount : -1;
}

/// Rows of a ruled table with columns 8 mm high; the widths are in millimetres.
void drawTable(MmPdf &p, double x0, double y0, const QList<double> &w, const QList<QStringList> &rows)
{
    double y = y0;
    for (const QStringList &row : rows) {
        double x = x0;
        for (int c = 0; c < w.size(); ++c) {
            if (!row.value(c).isEmpty()) p.text(x + 1.5, y + 5.5, row.value(c), 2.5);
            p.rect(x, y, w.at(c), 8);
            x += w.at(c);
        }
        y += 8;
    }
}

QJsonObject writeBlockPlan(const QString &path, int breakers, int sockets)
{
    QJsonArray entities;
    for (int i = 0; i < breakers; ++i) entities.append(QJsonObject{{"type", "insert"}, {"block", "EOM_BREAKER"}, {"pos", QJsonArray{100 + i * 60, 100}}});
    for (int i = 0; i < sockets; ++i) entities.append(QJsonObject{{"type", "insert"}, {"block", "EOM_SOCKET"}, {"pos", QJsonArray{100 + i * 60, 200}}});
    return AiDwgEngine::buildDwgDrawing(QJsonObject{
        {"output_path", path}, {"also_render_preview", false}, {"also_export_pdf", false}, {"entities", entities}});
}

bool writeSpecWorkbook(const QString &path, const QList<QStringList> &rows)
{
    return AiCadOfficeEngine::writeStoreZip(path, {
        {"[Content_Types].xml", QByteArray(kXl) + "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
            "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
            "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
            "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/></Types>"},
        {"_rels/.rels", relsXml({{"officeDocument", "xl/workbook.xml"}})},
        {"xl/workbook.xml", QByteArray(kXl) + "<workbook " + kMainNs + "><sheets><sheet name=\"ВОР\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>"},
        {"xl/_rels/workbook.xml.rels", relsXml({{"worksheet", "worksheets/sheet1.xml"}})},
        {"xl/worksheets/sheet1.xml", sheetXml(rows)}});
}

/// Three documents of a volume: an A3 plan, an 11-page A4 note and a page stored with /Rotate 90.
QList<AiVolumeArtifactEntry> writeVolumeParts(const QTemporaryDir &tmp)
{
    const QString plan = tmp.filePath(QStringLiteral("plan.pdf")), note = tmp.filePath(QStringLiteral("note.pdf")),
                  turned = tmp.filePath(QStringLiteral("turned.pdf"));
    { MmPdf p(plan, QSizeF(420, 297)); drawPlanSheet(p, 1, QStringLiteral("30000"), 100, 1); }
    {
        MmPdf p(note, QSizeF(210, 297));
        for (int i = 1; i <= 11; ++i) {
            if (i > 1) p.newPage(QSizeF(210, 297));
            p.text(30, 40, QStringLiteral("Пояснительная записка, раздел %1").arg(i));
        }
    }
    writeRawPdf(turned, {"<< /Type /Catalog /Pages 2 0 R >>",
                         "<< /Type /Pages /Kids [3 0 R] /Count 1 /Rotate 90 /MediaBox [0 0 595 842] /Resources << /Font << /F1 5 0 R >> >> >>",
                         "<< /Type /Page /Parent 2 0 R /Contents 4 0 R >>",
                         streamObj("1 0 0 1 50 50 cm 0 0 m 300 0 l S BT /F1 12 Tf 0 1 -1 0 100 100 Tm (SCHEME) Tj ET"),
                         "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"});
    const auto entry = [](const QString &id, const QString &title, const QString &code, const QString &path) {
        AiVolumeArtifactEntry e;
        e.artifactId = id;
        e.kind = QStringLiteral("pdf");
        e.title = title;
        e.sectionCode = code;
        e.sourcePath = path;
        return e;
    };
    return {entry("a", "План этажа", "2027-15-АР1", plan), entry("b", "Пояснительная записка", "2027-15-ПЗ", note),
            entry("c", "Схема щита", "2027-15-ЭОМ", turned)};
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
    void testS504NamesTablesAndFunctions();
    void testS504RowInsertKeepsTableValidationAndChart();
    void testS504RowDeleteAndRefusals();
    void testNightExcelFormulaRules();
    void testNightExcelSharedFormulaAndEmptyEdit();
    void testNightExcelSpecRowsAreNotLost();
    void testS505VolumeTitleContentsAndNumbers();
    void testS505VolumeProfilesErrorsAndFallback();
    void testS505ExpertiseBookletContents();
    void testS505PdfSpecificationRows();
    void testS505PdfSpecAgainstDwgAndExcel();
    void testS506ReleasedVolumeFeedsEveryOtherTool();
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
    // Not QCOMPARE: it prints the enum through QPdfDocument::staticMetaObject, and importing data from a
    // delay-loaded Qt6Pdf.dll is a link error in MSVC (LNK1194).
    QVERIFY(check.load(out) == QPdfDocument::Error::None);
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
    QCOMPARE(st.value(QStringLiteral("polylines_count")).toInt(), 1); // the frame
    QCOMPARE(st.value(QStringLiteral("circles_count")).toInt(), 1);   // four Bezier quarters are one circle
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

void tst_AiPdfExcelPro::testS504NamesTablesAndFunctions()
{
    struct Case { const char *formula; const char *expected; }; // "?" = needs Excel, otherwise the shown value
    const QList<Case> cases = {
        {"=SUM(Ведомость[Кол.])", "13"},
        {"=SUMPRODUCT(Ведомость[Кол.],Ведомость[Масса])", "155"},
        {"=COUNTIFS(Ведомость[Марка],\"Б1\",Ведомость[Кол.],\">2\")", "1"},
        {"=SUMPRODUCT((Ведомость[Марка]=\"Б1\")*Ведомость[Кол.]*Ведомость[Масса])", "93"},
        {"=SUMPRODUCT(--(Ведомость[Масса]>9),ROUND(Ведомость[Масса],0))", "53"},
        {"=INDEX(Ведомость,MATCH(\"П1\",Ведомость[Марка],0),MATCH(\"Масса\",Ведомость[#Headers],0))", "30"},
        {"=SUM(INDEX(Ведомость,0,3))", "13"},
        {"=SUM(INDEX(Ведомость[[Кол.]:[Масса]],2,0))", "12"},
        {"=SUM(INDEX(Спец!A2:D5,,3))", "13"},
        {"=MATCH(12,INDEX(Спец!A2:D5,0,4),0)", "3"},
        {"=INDEX(Спец!A2:D5,5,1)", "#REF!"},
        {"=SUM(Количества)", "13"},
        {"=Коэф", "1.5"},
        {"=Спец!Коэф*10", "20"},
        {"=AVERAGE(Масса_всего)", "15.125"},
        {"=Петля_А", "?"},
        {"=Ведомость[[#Totals],[Кол.]]", "13"},
        {"=SUM(Ведомость[Итого])", "155"},
        {"=Ведомость[Нет такого]", "?"},
        {"=ROUND(COS(RADIANS(60)),10)", "0.5"},
        {"=ROUND(DEGREES(ASIN(1)),10)", "90"},
        {"=ROUND(DEGREES(ACOS(0.5)),10)", "60"},
        {"=ASIN(2)", "#NUM!"},
        {"=SIGN(-3)&\"/\"&TRUNC(-2.79,1)", "-1/-2.7"},
        {"=_xlfn.IFS(SUM(Количества)>20,\"много\",SUM(Количества)>10,\"средне\",TRUE,\"мало\")", "средне"},
        {"=_xlfn.IFS(FALSE,1)", "#N/A"},
        {"=_xlfn.SWITCH(2,1,\"а\",2,\"б\",\"в\")", "б"},
        {"=_xlfn.SWITCH(9,1,\"а\",2,\"б\",\"в\")", "в"},
        {"=CHOOSE(2,10,20,30)", "20"},
        {"=SUM(CHOOSE(1,Спец!C2:C3,Спец!C4:C5))", "6"},
        {"=CHOOSE(4,1,2,3)", "#VALUE!"},
        {"=_xlfn.XOR(TRUE,TRUE,TRUE)", "TRUE"},
        {"=VALUE(\"12.5%\")", "0.125"},
        {"=VALUE(\"12,5\")", "?"},
        {"=VALUE(\"труба\")", "#VALUE!"},
        {"=LEN(1/0)", "#DIV/0!"},
        {"=ROUND(SUMPRODUCT(1/COUNTIF(Ведомость[Марка],Ведомость[Марка])),10)", "3"},
        {"{=SUM(Спец!C2:C5*Спец!D2:D5)}", "155"},
        {"=SUM(Спец!C2:INDEX(Спец!C2:C5,2))", "?"},
        {"=SUMPRODUCT(Спец!A2:A5*Спец!C2:C4)", "#N/A"},
        {"=MOD(-7,3)+POWER(2,3)+INT(-1.5)+EXP(0)+SQRT(16)", "13"},
        {"=UPPER(LEFT(\"балка\",3))&MID(\"абвг\",2,2)&RIGHT(\"12345\",2)&LOWER(\"Ё\")&TRIM(\"  а  б \")&LEN(\"абв\")", "БАЛбв45ёа б3"},
    };
    QStringList formulas;
    for (const Case &c : cases) formulas << QString::fromUtf8(c.formula);
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("book.xlsx"));
    QVERIFY(writeTableWorkbook(path, formulas));

    AiExcelWorkbookModel model;
    QString err;
    QVERIFY2(AiExcelWorkbookModel::loadFromFile(path, model, &err), qPrintable(err));
    QCOMPARE(model.tables.size(), 1);
    QCOMPARE(model.tables.first().columns.size(), 5);
    QCOMPARE(model.definedNames.size(), 7);

    AiExcelWorkbookEvalReport rep;
    QVERIFY(AiExcelFormulaEvaluator::evaluateWorkbook(model, rep));
    QStringList bad;
    for (int i = 0; i < cases.size(); ++i) {
        const AiExcelEvalCellResult r = rep.cellsByAddress.value(QStringLiteral("Расчёт!B%1").arg(i + 1));
        const QString got = r.status == QLatin1String("requires_external_recalc") ? QStringLiteral("?") : r.computed.toDisplayString();
        if (got != QString::fromUtf8(cases.at(i).expected))
            bad << QStringLiteral("%1 -> %2 (%3), ожидалось %4").arg(formulas.at(i), got, r.reason, QString::fromUtf8(cases.at(i).expected));
    }
    QVERIFY2(bad.isEmpty(), qPrintable(bad.join(QLatin1Char('\n'))));
    QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Спец!E4")).computed.numberValue, 72.0);
}

void tst_AiPdfExcelPro::testS504RowInsertKeepsTableValidationAndChart()
{
    QTemporaryDir tmp;
    const QString src = tmp.filePath(QStringLiteral("src.xlsx")), dst = tmp.filePath(QStringLiteral("dst.xlsx"));
    QVERIFY(writeTableWorkbook(src, {"=SUM(Ведомость[Кол.])", "=Спец!C5", "=SUM(Масса_всего)"}));
    const QJsonObject res = AiCadOfficeEngine::editExcelDocument(QJsonObject{
        {"file_path", src}, {"output_path", dst},
        {"insert_rows", QJsonArray{QJsonObject{{"sheet", "Спец"}, {"before_row", 4}, {"rows", QJsonArray{QJsonValue(QJsonArray{9, "Б2", 10, 1})}}}}}});
    QVERIFY2(res.value("ok").toBool(), qPrintable(compact(res)));
    QCOMPARE(res.value("result").toObject().value("rows_inserted").toInt(), 1);

    const QString table = QString::fromUtf8(partOf(dst, "xl/tables/table1.xml"));
    QVERIFY2(table.contains("ref=\"A1:E7\"") && table.contains("<autoFilter ref=\"A1:E6\""), qPrintable(table));
    const QString sheet = QString::fromUtf8(partOf(dst, "xl/worksheets/sheet1.xml").replace("&gt;", ">"));
    QVERIFY2(sheet.contains("sqref=\"D2:D6\"") && sheet.contains("$D2>10"), qPrintable(sheet));
    QVERIFY2(sheet.contains("sqref=\"B2:B6 G10\"") && sheet.contains("$G$3:$G$9"), qPrintable(sheet));
    QVERIFY2(sheet.contains("<xm:sqref>C2:C6</xm:sqref>") && sheet.contains("Расчёт!$A$1<"), qPrintable(sheet));
    QVERIFY(sheet.contains("<tablePart ") && sheet.contains("<drawing "));
    QVERIFY(QString::fromUtf8(partOf(dst, "xl/worksheets/sheet2.xml").replace("&gt;", ">")).contains(QStringLiteral("Спец!$C$6>A1")));
    QVERIFY(QString::fromUtf8(partOf(dst, "xl/charts/chart1.xml")).contains(QStringLiteral("Спец!$C$2:$C$6")));
    // The chart covers rows 2-16 and, like in Excel, grows with a row inserted inside of it (ECMA-376 20.5.2.33, twoCellAnchor).
    const QByteArray drawing = partOf(dst, "xl/drawings/drawing1.xml");
    QVERIFY2(drawing.contains("<xdr:row>1</xdr:row>") && drawing.contains("<xdr:row>16</xdr:row>"), drawing.constData());
    for (const char *same : {"xl/drawings/_rels/drawing1.xml.rels", "xl/worksheets/_rels/sheet1.xml.rels", "xl/styles.xml"})
        QVERIFY2(partOf(dst, same) == partOf(src, same) && !partOf(src, same).isEmpty(), same);

    AiExcelWorkbookEvalReport rep;
    QString err;
    QVERIFY2(AiExcelFormulaEvaluator::evaluateFile(dst, rep, &err), qPrintable(err));
    QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Расчёт!B1")).computed.numberValue, 23.0);
    QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Расчёт!B2")).computed.numberValue, 1.0);
    QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Расчёт!B3")).computed.numberValue, 61.5);
    QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Спец!C7")).computed.numberValue, 23.0);
}

void tst_AiPdfExcelPro::testS504RowDeleteAndRefusals()
{
    QTemporaryDir tmp;
    const QString src = tmp.filePath(QStringLiteral("src.xlsx"));
    QVERIFY(writeTableWorkbook(src, {"=SUM(Ведомость[Кол.])"}));
    const auto drop = [&](const QString &dst, const QJsonArray &rows) {
        return AiCadOfficeEngine::editExcelDocument(QJsonObject{{"file_path", src}, {"output_path", dst},
            {"delete_rows", QJsonArray{QJsonObject{{"sheet", "Спец"}, {"rows", rows}}}}});
    };
    const QString dst = tmp.filePath(QStringLiteral("dst.xlsx"));
    const QJsonObject ok = drop(dst, {2, 3});
    QVERIFY2(ok.value("ok").toBool(), qPrintable(compact(ok)));
    QVERIFY(partOf(dst, "xl/tables/table1.xml").contains("ref=\"A1:E4\""));
    const QString sheet = QString::fromUtf8(partOf(dst, "xl/worksheets/sheet1.xml").replace("&gt;", ">"));
    // The first cell of the rule was deleted: the rule still tests its own row.
    QVERIFY2(sheet.contains("sqref=\"D2:D3\"") && sheet.contains("$D2>10") && !sheet.contains("#REF!"), qPrintable(sheet));
    QVERIFY2(sheet.contains("sqref=\"B2:B3 G7\""), qPrintable(sheet));
    AiExcelWorkbookEvalReport rep;
    QVERIFY(AiExcelFormulaEvaluator::evaluateFile(dst, rep));
    QCOMPARE(rep.cellsByAddress.value(QStringLiteral("Расчёт!B1")).computed.numberValue, 7.0);

    // The header, the totals row and the whole data body cannot be removed from a table.
    int n = 0;
    for (const QJsonArray &rows : {QJsonArray{1}, QJsonArray{6}, QJsonArray{2, 3, 4, 5}}) {
        const QString out = tmp.filePath(QStringLiteral("bad%1.xlsx").arg(++n));
        const QJsonObject r = drop(out, rows);
        QVERIFY2(compact(r).contains(QStringLiteral("Структурная правка отклонена")), qPrintable(compact(r)));
        QVERIFY(!QFileInfo::exists(out) || partOf(out, "xl/tables/table1.xml") == partOf(src, "xl/tables/table1.xml"));
    }
}

/// A one-sheet workbook ("ВОР") with the given sheet XML.
bool writeRawSheet(const QString &path, const QString &sheetData)
{
    if (!writeSpecWorkbook(path, {{"x"}})) return false;
    AiOoxmlPackage pkg;
    QString err;
    if (!pkg.open(path, AiOoxmlArchive::effectiveDefaultLimits(), &err)) return false;
    QList<QPair<QString, QByteArray>> parts;
    for (const char *part : {"[Content_Types].xml", "_rels/.rels", "xl/workbook.xml", "xl/_rels/workbook.xml.rels"})
        parts.append({QLatin1String(part), pkg.partBytes(QLatin1String(part))});
    parts.append({QStringLiteral("xl/worksheets/sheet1.xml"), QByteArray(kXl) + "<worksheet " + kMainNs + ">" + sheetData.toUtf8() + "</worksheet>"});
    return AiCadOfficeEngine::writeStoreZip(path, parts);
}

// Expected values are computed by hand from the documented rules of Excel.
void tst_AiPdfExcelPro::testNightExcelFormulaRules()
{
    const QList<QPair<QString, QString>> cases = {
        {"2^3^2", "64"},                   // left to right
        {"-2^2", "4"},                     // the sign binds stronger than ^
        {"SUBTOTAL(9,A1:A3)", "30"},       // A3 is itself a SUBTOTAL and is not counted twice
        {"ROUND(1.005,2)", "1.01"},        // decimal rounding
        {"COUNTIF(A1:A2,\"&gt;10\")", "1"},
        {"IF(\"9\"&gt;10,1,2)", "1"},      // any text is greater than any number
        {"A9+1", "1"},                     // a blank cell is 0
    };
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("f.xlsx"));
    QString rows = QStringLiteral("<row r=\"1\"><c r=\"A1\"><v>10</v></c></row><row r=\"2\"><c r=\"A2\"><v>20</v></c></row>"
                                  "<row r=\"3\"><c r=\"A3\"><f>SUBTOTAL(9,A1:A2)</f></c></row>");
    for (int i = 0; i < cases.size(); ++i)
        rows += QStringLiteral("<row r=\"%1\"><c r=\"B%1\"><f>%2</f></c></row>").arg(QString::number(20 + i), cases.at(i).first);
    QVERIFY(writeRawSheet(path, QStringLiteral("<sheetData>%1</sheetData>").arg(rows)));
    AiExcelWorkbookEvalReport rep;
    QVERIFY(AiExcelFormulaEvaluator::evaluateFile(path, rep));
    for (int i = 0; i < cases.size(); ++i) {
        const QString got = rep.cellsByAddress.value(QStringLiteral("ВОР!B%1").arg(20 + i)).computed.toDisplayString();
        QVERIFY2(got == cases.at(i).second, qPrintable(cases.at(i).first + " = " + got + ", expected " + cases.at(i).second));
    }
}

void tst_AiPdfExcelPro::testNightExcelSharedFormulaAndEmptyEdit()
{
    QTemporaryDir tmp;
    const QString src = tmp.filePath(QStringLiteral("src.xlsx")), dst = tmp.filePath(QStringLiteral("dst.xlsx"));
    QVERIFY(writeRawSheet(src, QStringLiteral("<sheetData>"
        "<row r=\"1\"><c r=\"A1\"><v>1</v></c><c r=\"B1\"><f t=\"shared\" ref=\"B1:B3\" si=\"0\">A1*10</f><v>10</v></c></row>"
        "<row r=\"2\"><c r=\"A2\"><v>2</v></c><c r=\"B2\"><f t=\"shared\" si=\"0\"/><v>20</v></c></row>"
        "<row r=\"3\"><c r=\"A3\"><v>3</v></c><c r=\"B3\"><f t=\"shared\" si=\"0\"/><v>30</v></c></row>"
        "<row r=\"4\"><c r=\"B4\"><f>SUM(B1:B3)</f><v>60</v></c></row></sheetData>")));
    const auto edit = [&](const QJsonObject &cell) {
        return AiCadOfficeEngine::editExcelDocument(QJsonObject{{"file_path", src}, {"output_path", dst}, {"edit_cells", QJsonArray{cell}}});
    };
    // The first cell holds the text of the shared formula: replacing it must not break the other two.
    QVERIFY(edit({{"cell", "B1"}, {"value", 5}}).value("ok").toBool());
    AiExcelWorkbookEvalReport rep;
    QVERIFY(AiExcelFormulaEvaluator::evaluateFile(dst, rep));
    QCOMPARE(rep.cellsByAddress.value(QStringLiteral("ВОР!B2")).computed.numberValue, 20.0);
    QCOMPARE(rep.cellsByAddress.value(QStringLiteral("ВОР!B4")).computed.numberValue, 55.0); // 5 + 20 + 30
}

void tst_AiPdfExcelPro::testNightExcelSpecRowsAreNotLost()
{
    QTemporaryDir tmp;
    const QString path = tmp.filePath(QStringLiteral("spec.xlsx"));
    QVERIFY(writeSpecWorkbook(path, {{"Поз.", "Наименование", "Марка", "Ед. изм.", "Кол-во", "Примечание"},
        {"1", "Клапан", "К1", "шт", "3", "всего на объект"},
        {"2", "Кабель", "ВВГ", "м", "около 50", ""},
        {"", "Итого", "", "", "53", ""},
        {"Поз.", "Наименование", "Кол-во", "", "", ""},
        {"1", "Лоток", "7", "", "", ""}}));
    AiExcelSpecExtractResult r;
    QString err;
    QVERIFY2(AiExcelProEngine::extractSpecificationItems(path, {}, r, &err), qPrintable(err));
    QHash<QString, double> qty;
    for (const AiExcelSpecItem &i : r.items) if (i.hasReliableQty) qty[i.name] += i.qty;
    QCOMPARE(qty.value(QStringLiteral("Клапан")), 3.0); // the remark is not a total
    QCOMPARE(qty.value(QStringLiteral("Лоток")), 7.0);  // the second table has other columns
    QVERIFY(!qty.contains(QStringLiteral("Кабель")) && !qty.contains(QStringLiteral("Итого")));
    QCOMPARE(r.uncertainItems.size(), 1);
    QCOMPARE(r.uncertainItems.first().name, QStringLiteral("Кабель"));
    QVERIFY(r.hasUncertainQuantities);
}

void tst_AiPdfExcelPro::testS505VolumeTitleContentsAndNumbers()
{
    QTemporaryDir tmp;
    AiVolumeReleaseRequest req;
    req.volumeCode = QStringLiteral("2027-15-АР");
    req.projectName = QStringLiteral("Жилой дом по ул. Лесной");
    req.outputDir = tmp.filePath(QStringLiteral("out"));
    req.volumeBaseName = QStringLiteral("vol");
    req.entries = writeVolumeParts(tmp);
    AiVolumeRemarkInput remark;
    remark.remarkId = QStringLiteral("r1");
    remark.sourceArtifactId = QStringLiteral("b");
    remark.sourcePageNumber = 3;
    req.remarks = {remark};
    req.frontMatter.titlePage = req.frontMatter.tableOfContents = req.frontMatter.stampPageNumbers = true;
    req.frontMatter.volumeTitle = QStringLiteral("Том 3. Архитектурные решения");
    req.frontMatter.organization = QStringLiteral("ООО Проект");
    AiVolumeReleaseResult res;
    QVERIFY2(AiVolumeReleaseAssembler::assembleVolume(req, res), qPrintable(res.error));
    QVERIFY2(res.warnings.isEmpty(), qPrintable(res.warnings.join('\n')));
    QCOMPARE(res.totalPages, 15); // title, contents, 1 + 11 + 1
    QCOMPARE(res.sheetIndex.at(1).startPage, 4);
    QCOMPARE(res.sheetIndex.at(1).endPage, 14);
    QCOMPARE(res.mappedRemarks.first().outputPdfPageNumber, 6);
    QCOMPARE(res.frontMatter.value("page_content").toString(), QStringLiteral("vector"));

    const QString title = readPage(res.volumePdfPath, 1).value("combined_text").toString();
    for (const char *t : {"ООО Проект", "Жилой дом по ул. Лесной", "Том 3. Архитектурные решения", "2027-15-АР"}) {
        QVERIFY2(title.contains(QString::fromUtf8(t)), qPrintable(title));
    }
    // What is printed in the contents is what the volume really holds.
    const QJsonObject toc = readPage(res.volumePdfPath, 2);
    const QString tocText = toc.value("combined_text").toString();
    const QJsonArray rows = toc.value("structured_tables").toArray().first().toObject().value("rows").toArray();
    QCOMPARE(rowOf(rows, "1").mid(1, 4), QStringList({"2027-15-АР1", "План этажа", "3", "1"}));
    QCOMPARE(rowOf(rows, "2").mid(1, 4), QStringList({"2027-15-ПЗ", "Пояснительная записка", "4–14", "11"}));
    QCOMPARE(rowOf(rows, "3").mid(1, 4), QStringList({"2027-15-ЭОМ", "Схема щита", "15", "1"}));
    QVERIFY2(tocText.contains("Всего страниц в томе: 15"), qPrintable(tocText));
    const QString sha = sha256Of(req.entries.first().sourcePath);
    QCOMPARE(rowOf(rows, "1").value(5).remove(QLatin1Char(' ')), sha);
    QVERIFY(readPage(res.volumePdfPath, 4).value("combined_text").toString().contains("раздел 1"));
    QVERIFY(readPage(res.volumePdfPath, 14).value("combined_text").toString().contains("раздел 11"));

    // Numbers stand in the upper right corner of the displayed sheet, also on the rotated page.
    QVERIFY(textRectMm(res.volumePdfPath, 1, "1").isEmpty());
    const QList<AiPdfPageGeometry> geometry = AiPdfVectorExtractor::readPageGeometry(res.volumePdfPath);
    QCOMPARE(geometry.size(), 15);
    for (int page : {2, 3, 9, 14, 15}) {
        const QRectF r = textRectMm(res.volumePdfPath, page, QString::number(page));
        const double width = page == 3 ? 420.0 : page == 15 ? 297.0 : 210.0;
        QVERIFY2(!r.isEmpty() && qAbs(width - 8.0 - r.right()) < 1.0 && r.top() > 4.0 && r.bottom() < 12.5,
                 qPrintable(QStringLiteral("p%1: %2 %3 %4 %5").arg(page).arg(r.left()).arg(r.top()).arg(r.right()).arg(r.bottom())));
    }
    // The drawing is still a drawing.
    QCOMPARE(vectorPaths(res.volumePdfPath, 3), vectorPaths(req.entries.first().sourcePath, 1));
    QVERIFY(vectorPaths(res.volumePdfPath, 3) > 10);

    // The same request gives the same structure fingerprint; another layout gives another one.
    AiVolumeReleaseResult again, plain;
    req.overwriteDest = true;
    QVERIFY(AiVolumeReleaseAssembler::assembleVolume(req, again));
    QCOMPARE(again.structureFingerprintSha256, res.structureFingerprintSha256);
    req.frontMatter = AiVolumeFrontMatterOptions{};
    QVERIFY(AiVolumeReleaseAssembler::assembleVolume(req, plain));
    QVERIFY(plain.structureFingerprintSha256 != res.structureFingerprintSha256);
    QCOMPARE(plain.totalPages, 13);
    QVERIFY(!plain.toJson().contains("front_matter") && !plain.toJson().contains("warnings"));
}

void tst_AiPdfExcelPro::testS505VolumeProfilesErrorsAndFallback()
{
    QTemporaryDir tmp;
    AiVolumeReleaseRequest req;
    req.volumeCode = QStringLiteral("P-100");
    req.projectName = QStringLiteral("Pump station");
    req.outputDir = tmp.filePath(QStringLiteral("out"));
    req.volumeBaseName = QStringLiteral("vol");
    req.overwriteDest = true;
    const QList<AiVolumeArtifactEntry> parts = writeVolumeParts(tmp);
    req.entries = {parts.first()};
    AiVolumeReleaseResult res;

    // 60 documents need several contents pages, and the page numbers allow for them.
    for (int i = 0; i < 59; ++i) {
        AiVolumeArtifactEntry e = parts.first();
        e.artifactId = QStringLiteral("x%1").arg(i);
        e.title = QStringLiteral("Drawing %1").arg(i + 2);
        req.entries.append(e);
    }
    struct { const char *profile, *heading; double w; } const cases[] = {
        {"ISO_5457", "TABLE OF CONTENTS", 210.0}, {"ASME_Y14", "TABLE OF CONTENTS", 215.9}, {"UNIVERSAL", "СОДЕРЖАНИЕ / CONTENTS", 210.0}};
    for (const auto &c : cases) {
        req.frontMatter = AiVolumeFrontMatterOptions{};
        req.frontMatter.tableOfContents = req.frontMatter.stampPageNumbers = true;
        req.frontMatter.standardsProfile = QLatin1String(c.profile);
        QVERIFY2(AiVolumeReleaseAssembler::assembleVolume(req, res), qPrintable(res.error));
        QVERIFY(res.tocPages >= 2);
        QCOMPARE(res.totalPages, res.tocPages + 60);
        QCOMPARE(res.sheetIndex.first().startPage, res.tocPages + 1);
        const QJsonObject first = readPage(res.volumePdfPath, 1);
        QVERIFY2(first.value("combined_text").toString().contains(QString::fromUtf8(c.heading)), c.profile);
        QVERIFY(qAbs(first.value("page_width_pt").toDouble() * 25.4 / 72 - c.w) < 0.5);
        const QRectF num = textRectMm(res.volumePdfPath, 1, "1"); // The document in row 1 also has the text "1"
        QVERIFY(!num.isEmpty());
        const QRectF last = textRectMm(res.volumePdfPath, res.totalPages, QString::number(res.totalPages));
        QVERIFY2(last.left() > 380 && last.top() > 285, c.profile);
    }

    req.entries = {parts.first()};
    req.frontMatter.pageNumberCorner = QStringLiteral("middle");
    QVERIFY(!AiVolumeReleaseAssembler::assembleVolume(req, res) && res.error.contains("middle"));
    req.frontMatter.pageNumberCorner = QStringLiteral("bottom_left");
    req.frontMatter.standardsProfile = QStringLiteral("DIN_9999");
    QVERIFY(!AiVolumeReleaseAssembler::assembleVolume(req, res) && res.error.contains("DIN_9999"));
    req.frontMatter.standardsProfile = QStringLiteral("RU_GOST");
    AiPdfPageNumberOptions num;
    QString err;
    const QString modern = tmp.filePath(QStringLiteral("modern.pdf")), stamped = tmp.filePath(QStringLiteral("stamped.pdf"));
    QVERIFY(writeModernPdf(modern, {"<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                                    "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>", streamObj("0 0 m 9 9 l S")}));
    QVERIFY(!AiPdfVectorExtractor::stampPageNumbers(modern, stamped, num, &err) && !err.isEmpty() && !QFileInfo::exists(stamped));

    // Pages are copied by the C++ merger, so a missing AiDwgCore no longer costs the volume its vectors.
    const QByteArray core = qgetenv("AICORE_DWG_CORE");
    const QString dummy = tmp.filePath(QStringLiteral("not_a_program.txt"));
    { QFile f(dummy); QVERIFY(f.open(QIODevice::WriteOnly)); f.write("x"); }
    qputenv("AICORE_DWG_CORE", dummy.toLocal8Bit());
    qputenv("VPROJECT_AI_DWG_DISABLE_SERVER", "1");
    const bool ok = AiVolumeReleaseAssembler::assembleVolume(req, res);
    qunsetenv("VPROJECT_AI_DWG_DISABLE_SERVER");
    if (core.isEmpty()) qunsetenv("AICORE_DWG_CORE"); else qputenv("AICORE_DWG_CORE", core);
    QVERIFY2(ok, qPrintable(res.error));
    QCOMPARE(res.frontMatter.value("page_content").toString(), QStringLiteral("vector"));
    QVERIFY(!res.warnings.join(' ').contains("растром"));
    const QRectF left = textRectMm(res.volumePdfPath, 2, "2");
    QVERIFY(!left.isEmpty() && left.left() < 10 && left.top() > 280);

    std::atomic_bool cancel{true};
    AiToolCancelScope scope(&cancel);
    QVERIFY(!AiVolumeReleaseAssembler::assembleVolume(req, res) && !res.published);
}

void tst_AiPdfExcelPro::testS505ExpertiseBookletContents()
{
    QTemporaryDir tmp;
    const QList<AiVolumeArtifactEntry> parts = writeVolumeParts(tmp);
    const QString scan = tmp.filePath(QStringLiteral("scan.png"));
    QImage img(600, 800, QImage::Format_RGB32);
    img.fill(Qt::lightGray);
    QVERIFY(img.save(scan));
    QJsonArray sources;
    for (const AiVolumeArtifactEntry &e : parts) {
        sources.append(QJsonObject{{"file_path", e.sourcePath}, {"label", e.title}, {"designation", e.sectionCode}});
    }
    sources.append(QJsonObject{{"file_path", scan}, {"label", "Скан письма"}});
    const QString pdf = tmp.filePath(QStringLiteral("volume.pdf"));
    QJsonObject args{{"sources", sources}, {"title", "Том 3"}, {"cipher", "2027-15-АР"}, {"output_dir", tmp.filePath("o")},
                     {"output_pdf", pdf}, {"title_page", true}, {"table_of_contents", true}, {"stamp_page_numbers", true}};
    const QJsonObject res = AiDeliverableEngine::assembleExpertiseBooklet(args);
    QVERIFY2(res.value("ok").toBool(), qPrintable(compact(res)));
    const QJsonObject out = res.value("result").toObject();
    QCOMPARE(out.value("front_matter").toObject().value("page_content").toString(), QStringLiteral("vector"));
    QCOMPARE(out.value("booklet_inspection").toObject().value("total_pages").toInt(), 16);
    const QJsonArray contents = out.value("volume_contents").toArray();
    QCOMPARE(contents.at(3).toObject().value("start_page").toInt(), 16);
    QCOMPARE(contents.at(3).toObject().value("source_sha256").toString(), sha256Of(scan));
    const QJsonArray rows = readPage(pdf, 2).value("structured_tables").toArray().first().toObject().value("rows").toArray();
    QCOMPARE(rowOf(rows, "2").value(3), QStringLiteral("4–14"));
    QVERIFY(!textRectMm(pdf, 9, "9").isEmpty());

    args.insert("merge_pdf", false);
    QVERIFY(!AiDeliverableEngine::assembleExpertiseBooklet(args).value("ok").toBool());
}

void tst_AiPdfExcelPro::testS505PdfSpecificationRows()
{
    const auto table = [](const QList<QStringList> &rows) {
        QJsonArray a;
        for (const QStringList &r : rows) a.append(QJsonArray::fromStringList(r));
        return QJsonArray{QJsonObject{{"rows", a}}};
    };
    const auto read = [&](const QList<QJsonArray> &pages) {
        QJsonArray a;
        for (int i = 0; i < pages.size(); ++i) a.append(QJsonObject{{"page_number", i + 1}, {"structured_tables", pages.at(i)}});
        return AiReconciliationEngine::specSourcesFromPdfTables("s.pdf", "sha", a);
    };
    const auto text = [](const AiPdfSpecExtraction &x) {
        QStringList s;
        for (const AiReconcileSpecSource &i : x.items) {
            s << QStringLiteral("%1|%2|%3|%4").arg(i.name, i.mark, QString::number(i.qty, 'g', 10), i.unit);
        }
        return s;
    };
    // GOST 21.110 with a two-line header, column numbers, a section heading, wrapped names, totals and a continuation page.
    const AiPdfSpecExtraction gost = read({
        table({{"Поз.", "Наименование и", "Тип, марка", "Ед.", "Кол."},
               {"", "техническая характеристика", "", "изм.", ""},
               {"1", "2", "3", "4", "5"},
               {"", "Отопление", "", "", ""},
               {"1", "Кран шаровой", "КШ-50", "шт.", "4"},
               {"", "фланцевый, DN50", "", "", ""},
               {"", "Труба стальная", "", "", ""},
               {"2", "", "", "м", "1 250,5"},
               {"", "DN50", "", "", ""},
               {"3", "Изоляция", "", "м²", "по проекту"},
               {"4", "Фильтр", "ФС-1", "", "2 компл."},
               {"", "Итого", "", "", "1258"}}),
        table({{"5", "Насос", "НЦ-3", "шт.", "2"}})});
    QCOMPARE(text(gost), QStringList({"Кран шаровой фланцевый, DN50|КШ-50|4|шт.", "Труба стальная DN50||1250.5|м",
                                      "Фильтр|ФС-1|2|компл.", "Насос|НЦ-3|2|шт."}));
    QCOMPARE(gost.items.last().address, QStringLiteral("стр.2:T1:R1"));
    QCOMPARE(gost.uncertainItems.size(), 1);
    QVERIFY(gost.uncertainItems.first().toObject().value("reason").toString().contains("по проекту"));

    // An English BOM: Item is a position number, the comma separates thousands.
    QCOMPARE(text(read({table({{"Item", "Description", "Qty", "Unit"}, {"1", "Gate valve", "1,250", "pcs"}, {"2", "Pipe", "12.5", "m"}})})),
             QStringList({"Gate valve||1250|pcs", "Pipe||12.5|m"}));
    // The same digits in a Russian table are a decimal fraction.
    QCOMPARE(text(read({table({{"Поз.", "Наименование конструкций", "Кол.", "Ед."}, {"1", "Сталь", "1,250", "т"}})})), QStringList("Сталь||1.25|т"));
    // Not specifications: contents with page counts, a revision block.
    QCOMPARE(read({table({{"№", "Наименование", "Кол-во страниц"}, {"1", "План", "3"}}),
                   table({{"Изм.", "Кол.уч", "Лист"}, {"1", "2", "3"}})}).specTables, 0);

    // Units of one kind are brought together, units of different kinds are not compared.
    const auto src = [](const char *name, double qty, const char *unit) {
        AiReconcileSpecSource s;
        s.name = QString::fromUtf8(name);
        s.qty = qty;
        s.unit = QString::fromUtf8(unit);
        return s;
    };
    const QJsonObject rec = AiReconciliationEngine::reconcileSpecifications(
        {src("Труба", 1500, "мм"), src("Труба", 0.5, "м"), src("Кабель", 10, "м"), src("Сталь", 2, "т"), src("Лоток", 3, "шт")},
        {src("Труба", 2, "м"), src("Кабель", 10, "шт"), src("Сталь", 1900, "кг"), src("Муфта", 1, "шт")});
    QStringList types;
    for (const QJsonValue &v : rec.value("items").toArray()) {
        const QJsonObject o = v.toObject();
        types << o.value("left").toObject().value("item").toString() + o.value("right").toObject().value("item").toString() + ":" + o.value("result_type").toString();
    }
    types.sort();
    QCOMPARE(types, QStringList({"КабельКабель:unit_mismatch", "Лоток:only_in_left", "Муфта:only_in_right",
                                 "СтальСталь:quantity_mismatch", "ТрубаТруба:matched"}));
    for (const QJsonValue &v : rec.value("items").toArray()) {
        const QJsonObject l = v.toObject().value("left").toObject();
        if (l.value("item").toString() == QStringLiteral("Труба")) QCOMPARE(QString("%1 %2").arg(l.value("qty").toDouble()).arg(l.value("unit").toString()), QStringLiteral("2 m"));
        if (l.value("item").toString() == QStringLiteral("Сталь")) QCOMPARE(QString("%1 %2").arg(l.value("qty").toDouble()).arg(l.value("unit").toString()), QStringLiteral("2 т"));
    }
}

void tst_AiPdfExcelPro::testS505PdfSpecAgainstDwgAndExcel()
{
    QTemporaryDir tmp;
    const QString dwg = tmp.filePath(QStringLiteral("plan.dxf")), pdf = tmp.filePath(QStringLiteral("spec.pdf")),
                  xlsx = tmp.filePath(QStringLiteral("vor.xlsx"));
    const QJsonObject built = writeBlockPlan(dwg, 4, 2);
    QVERIFY2(built.value("ok").toBool(), qPrintable(compact(built)));
    {
        MmPdf p(pdf, QSizeF(297, 210));
        drawTable(p, 20, 20, {12, 90, 45, 20, 20},
                  {{"Поз.", "Наименование", "Тип, марка", "Ед. изм.", "Кол."},
                   {"1", "Выключатель", "EOM_BREAKER", "шт.", "4"},
                   {"2", "Розетка", "EOM_SOCKET", "шт.", "3"},
                   {"3", "Кабель ВВГнг 3х2,5", "", "м", "120"}});
    }
    {
        // A name wrapped inside its cell with the quantity in the middle, tight columns, a frame around the table.
        const QString wrapped = tmp.filePath(QStringLiteral("wrapped.pdf"));
        {
            MmPdf p(wrapped, QSizeF(297, 210));
            p.rect(20, 5, 272, 200, 0.5);
            const double x[] = {20, 30, 80, 92, 102};
            for (double v : x) p.line(v, 20, v, 60);
            for (double h : {20.0, 28.0, 44.0, 60.0}) p.line(20, h, 102, h);
            p.text(21, 25, "Поз.", 2.5); p.text(35, 25, "Наименование", 2.5); p.text(81, 25, "Ед.", 2.5); p.text(93, 25, "Кол.", 2.5);
            p.text(31, 32.5, "Кран шаровой", 2.5); p.text(31, 37, "Фланцевый стальной", 2.5); p.text(31, 41.5, "DN50 PN16", 2.5);
            p.text(23, 37, "1", 2.5); p.text(83, 37, "шт.", 2.5); p.text(94, 37, "4", 2.5);
            p.text(31, 53, "Задвижка", 2.5); p.text(23, 53, "2", 2.5); p.text(94, 53, "2", 2.5);
        }
        const QJsonObject table = readPage(wrapped).value("structured_tables").toArray().first().toObject();
        QVERIFY(table.value("ruled").toBool());
        QCOMPARE(compact(table.value("rows")), QStringLiteral("[[\"Поз.\",\"Наименование\",\"Ед.\",\"Кол.\"],[\"1\",\"Кран шаровой Фланцевый стальной DN50 PN16\",\"шт.\",\"4\"],[\"2\",\"Задвижка\",\"\",\"2\"]]"));
    }
    const auto audit = [&](const QStringList &files) {
        return AiDeliverableEngine::auditCrossDocumentConsistency(
                   QJsonObject{{"files", QJsonArray::fromStringList(files)}, {"check_norms", false}}).value("result").toObject();
    };
    const auto qtyOf = [](const QJsonObject &r, const QString &item) {
        for (const QJsonValue &v : r.value("cross_matches").toArray()) {
            const QJsonObject o = v.toObject();
            if (o.value("spec_item").toString() == item) {
                return QStringLiteral("%1:%2/%3").arg(o.value("result_type").toString()).arg(o.value("dwg_qty").toDouble()).arg(o.value("spec_qty").toDouble());
            }
        }
        return QString();
    };
    const QJsonObject a = audit({dwg, pdf});
    QVERIFY2(a.value("cross_check").toObject().value("executed").toBool(), qPrintable(compact(a)));
    QCOMPARE(a.value("cross_check").toObject().value("spec_source").toString(), QStringLiteral("pdf"));
    QCOMPARE(qtyOf(a, "EOM_BREAKER"), QStringLiteral("matched:4/4"));
    QCOMPARE(qtyOf(a, "EOM_SOCKET"), QStringLiteral("quantity_mismatch:2/3"));
    QVERIFY(compact(a.value("findings")).contains("стр.1:T1:R3"));

    // The same specification in Excel: the PDF copy is not added to the Excel quantities.
    QVERIFY(writeSpecWorkbook(xlsx, {{"Поз.", "Наименование", "Марка", "Ед. изм.", "Кол."},
                                     {"1", "Выключатель", "EOM_BREAKER", "шт.", "4"},
                                     {"2", "Розетка", "EOM_SOCKET", "шт.", "2"},
                                     {"3", "Кабель ВВГнг 3х2,5", "", "км", "0.12"}}));
    const QJsonObject b = audit({dwg, pdf, xlsx});
    QCOMPARE(b.value("cross_check").toObject().value("spec_source").toString(), QStringLiteral("excel"));
    QCOMPARE(qtyOf(b, "EOM_BREAKER"), QStringLiteral("matched:4/4"));
    QCOMPARE(qtyOf(b, "EOM_SOCKET"), QStringLiteral("matched:2/2"));
    const QJsonObject px = b.value("cross_check_pdf_excel").toObject();
    QVERIFY2(px.value("executed").toBool(), qPrintable(compact(px)));
    QCOMPARE(px.value("counts").toObject().value("matched").toInt(), 2);
    QCOMPARE(px.value("counts").toObject().value("quantity_mismatch").toInt(), 1);

    // PDF and Excel without a drawing are compared as well.
    QVERIFY(audit({pdf, xlsx}).value("cross_check_pdf_excel").toObject().value("executed").toBool());

    // An unreadable quantity makes the audit incomplete instead of silently dropping the row.
    const QString bad = tmp.filePath(QStringLiteral("bad.pdf"));
    { MmPdf p(bad, QSizeF(297, 210)); drawSpecTable(p, 20, 20, true); }
    const QJsonObject c = audit({dwg, bad});
    QVERIFY(c.value("incomplete").toBool());
    QCOMPARE(c.value("cross_check").toObject().value("status").toString(), QStringLiteral("partial"));
}

/// One kit in two revisions: a released volume is compared, exported to DXF and reconciled as is.
void tst_AiPdfExcelPro::testS506ReleasedVolumeFeedsEveryOtherTool()
{
    QTemporaryDir tmp;
    const QString dwg = tmp.filePath(QStringLiteral("eom.dxf")), xlsx = tmp.filePath(QStringLiteral("vor.xlsx"));
    const QJsonObject built = writeBlockPlan(dwg, 4, 2);
    QVERIFY2(built.value("ok").toBool(), qPrintable(compact(built)));
    QVERIFY(writeSpecWorkbook(xlsx, {{"Поз.", "Наименование", "Марка", "Ед.", "Кол."},
                                     {"1", "Выключатель", "EOM_BREAKER", "шт.", "4"}, {"2", "Розетка", "EOM_SOCKET", "шт.", "2"}}));

    const auto release = [&](int rev, const QString &dimension, double nodeX, const QString &sockets, bool titlePage) {
        const QString plan = tmp.filePath(QStringLiteral("plan%1.pdf").arg(rev)), spec = tmp.filePath(QStringLiteral("spec%1.pdf").arg(rev));
        { MmPdf p(plan, QSizeF(420, 297)); drawPlanSheet(p, 1, dimension, nodeX, 2); }
        {
            MmPdf p(spec, QSizeF(210, 297));
            drawTable(p, 20, 30, {12, 60, 40, 15, 20}, {{"Поз.", "Наименование", "Тип, марка", "Ед.", "Кол."},
                                                       {"1", "Выключатель", "EOM_BREAKER", "шт.", "4"},
                                                       {"2", "Розетка", "EOM_SOCKET", "шт.", sockets}});
            drawGostStamp(p, 210, 297);
        }
        AiVolumeReleaseRequest req;
        req.volumeCode = QStringLiteral("2027-15-ЭОМ");
        req.projectName = QStringLiteral("Жилой дом");
        req.outputDir = tmp.filePath(QStringLiteral("rev%1").arg(rev));
        req.volumeBaseName = QStringLiteral("volume");
        for (const QString &path : {plan, spec}) {
            AiVolumeArtifactEntry e;
            e.artifactId = QFileInfo(path).completeBaseName();
            e.kind = QStringLiteral("pdf");
            e.title = path == plan ? QStringLiteral("План") : QStringLiteral("Спецификация");
            e.sourcePath = path;
            req.entries.append(e);
        }
        req.frontMatter.titlePage = titlePage;
        req.frontMatter.tableOfContents = req.frontMatter.stampPageNumbers = true;
        AiVolumeReleaseResult res;
        if (!AiVolumeReleaseAssembler::assembleVolume(req, res)) qWarning("%s", qPrintable(res.error));
        return res;
    };
    const AiVolumeReleaseResult v1 = release(1, QStringLiteral("30000"), 100, QStringLiteral("3"), false);
    const AiVolumeReleaseResult v2 = release(2, QStringLiteral("31500"), 130, QStringLiteral("2"), true);
    QVERIFY(v1.ok && v2.ok);
    QCOMPARE(v1.totalPages, 3);
    QCOMPARE(v2.totalPages, 4);

    // 1. The title page shifts every number, yet the plan is still compared with the plan.
    const QString redline = tmp.filePath(QStringLiteral("redline.pdf"));
    const QJsonObject diff = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{
        {"file_path", v2.volumePdfPath}, {"compare_with_path", v1.volumePdfPath}, {"output_diff_pdf", redline}}).value("result").toObject();
    QVERIFY(QFileInfo::exists(redline) && !diff.value("_vision_images").toArray().isEmpty());
    bool dimensionFound = false, nodeFound = false;
    for (const QJsonValue &v : diff.value("changed_regions").toArray()) {
        const QJsonObject o = v.toObject();
        if (o.value("new_page").toInt() != 3) continue;
        QCOMPARE(o.value("old_page").toInt(), 2);
        const QJsonArray mm = o.value("rect_mm").toArray();
        const QRectF r(mm.at(0).toDouble(), mm.at(1).toDouble(), mm.at(2).toDouble(), mm.at(3).toDouble());
        dimensionFound = dimensionFound || r.intersects(QRectF(130, 31, 18, 6));
        nodeFound = nodeFound || r.intersects(QRectF(92, 192, 46, 16));
        QVERIFY2(r.width() < 80 && r.height() < 40, qPrintable(compact(o)));
    }
    QVERIFY2(dimensionFound && nodeFound, qPrintable(compact(diff.value("changed_regions"))));

    // 2. The numbered drawing page of the volume is still a vector drawing in real size.
    const QString dxf = tmp.filePath(QStringLiteral("plan.dxf"));
    const QJsonObject exported = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{
        {"file_path", v2.volumePdfPath}, {"export_dxf_path", dxf}, {"export_page", 3}, {"drawing_scale", "1:50"}});
    QVERIFY2(exported.value("ok").toBool(), qPrintable(compact(exported)));
    const QJsonObject cad = inspectDxf(dxf);
    const double thin = layerLength(cad, "PDF_LINES");
    QVERIFY2(qAbs(thin - (7 * 120 + 5 * 180) * 50) < 5.0, qPrintable(QString::number(thin)));
    QVERIFY(compact(cad.value("texts")).contains("31500"));

    // 3. Only the specification inside the volume is reconciled, not its table of contents.
    const auto audit = [&](const QString &volume) {
        return AiDeliverableEngine::auditCrossDocumentConsistency(QJsonObject{
            {"files", QJsonArray{dwg, volume, xlsx}}, {"check_norms", false}}).value("result").toObject();
    };
    const QJsonObject good = audit(v2.volumePdfPath), stale = audit(v1.volumePdfPath);
    const QJsonObject goodPair = good.value("cross_check_pdf_excel").toObject(), stalePair = stale.value("cross_check_pdf_excel").toObject();
    QCOMPARE(goodPair.value("pdf_spec_tables").toInt(), 1);
    QCOMPARE(goodPair.value("counts").toObject().value("matched").toInt(), 2);
    QCOMPARE(stalePair.value("counts").toObject().value("quantity_mismatch").toInt(), 1);
    QCOMPARE(good.value("critical_count").toInt(), stale.value("critical_count").toInt() - 1);
    QVERIFY(compact(stale.value("findings")).contains("стр.3:T1:R3"));
}

QTEST_MAIN(tst_AiPdfExcelPro)
#include "tst_AiPdfExcelPro.moc"
