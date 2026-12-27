// Independent audit: damaged, mislabelled, huge and hostile files, and damaged files of the program itself.
// The expected result does not come from the engine: every damaged file is built here from a known good one, so what is lost is
// known. Formats: ECMA-376 part 2 (no DTD in a package, unique part names), ISO 32000-1, ISO 10303-21, DXF reference (EOF record).
// Every reader call runs in a child process of this test with a limit on time and memory; a crash is then one failed row.
#include <QtTest>
#include <QProcess>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <cstdio>
#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiHostBridge.h"
#include "AiSchedulerManager.h"
#include "AiSessionStore.h"
#include "AiRunCheckpointStore.h"
#include "AiToolAccessPolicy.h"
#include "AiToolCancellation.h"
#ifdef Q_OS_WIN
#define NOMINMAX
#include <windows.h>
#endif

namespace {
/// A file held by an antivirus or a sync program: nobody else can read it until release().
class HeldFile
{
public:
    explicit HeldFile(const QString &path) : mPath(path)
    {
#ifdef Q_OS_WIN
        mHandle = CreateFileW(reinterpret_cast<LPCWSTR>(QDir::toNativeSeparators(path).utf16()), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
#else
        mBefore = QFile::permissions(path);
        QFile::setPermissions(path, QFile::WriteOwner);
#endif
    }
    ~HeldFile() { release(); }
    bool works() const { QFile f(mPath); return !f.open(QIODevice::ReadOnly); }
    void release()
    {
        if (mPath.isEmpty()) return;
#ifdef Q_OS_WIN
        if (mHandle != INVALID_HANDLE_VALUE) CloseHandle(mHandle);
#else
        QFile::setPermissions(mPath, mBefore);
#endif
        mPath.clear();
    }
private:
    QString mPath;
#ifdef Q_OS_WIN
    HANDLE mHandle = INVALID_HANDLE_VALUE;
#else
    QFile::Permissions mBefore;
#endif
};
using J = QJsonObject;
using A = QJsonArray;
constexpr int kTimeLimitSec = 60;      // no reader may need more on these files
constexpr qint64 kMemoryLimitMb = 2500;

void put(const QString &p, const QByteArray &b)
{
    QDir().mkpath(QFileInfo(p).absolutePath());
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly) || f.write(b) != b.size()) qFatal("cannot write %s", qPrintable(p));
}
QByteArray get(const QString &p) { QFile f(p); return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray(); }
QString text(const QJsonValue &v) { return QString::fromUtf8(QJsonDocument(A{v}).toJson(QJsonDocument::Compact)); }

// ---- containers ----
void le(QByteArray &b, quint32 v, int n) { for (int i = 0; i < n; ++i) b.append(char(v >> (8 * i))); }
quint32 crc32(const QByteArray &d)
{
    quint32 c = 0xFFFFFFFFu;
    for (const char ch : d) { c ^= uchar(ch); for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1; }
    return ~c;
}
using Parts = QList<QPair<QString, QByteArray>>;
/// Deflated ZIP. `claim` sets the size written into the headers, when it is not the real one.
QByteArray zip(const Parts &parts, qint64 claim = -1)
{
    QByteArray out, dir;
    for (const auto &p : parts) {
        const QByteArray name = p.first.toUtf8(), z = qCompress(p.second, 9);
        const QByteArray body = z.mid(6, z.size() - 10); // without Qt length, zlib header and Adler sum
        QByteArray h;
        le(h, 20, 2); le(h, 0x800, 2); le(h, 8, 2); le(h, 0, 4); le(h, crc32(p.second), 4); le(h, quint32(body.size()), 4);
        le(h, quint32(claim >= 0 ? claim : p.second.size()), 4); le(h, quint32(name.size()), 2); le(h, 0, 2);
        const quint32 at = quint32(out.size());
        out += "PK\3\4" + h + name + body;
        dir += "PK\1\2"; le(dir, 20, 2); dir += h; le(dir, 0, 2); le(dir, 0, 2); le(dir, 0, 2); le(dir, 0, 4); le(dir, at, 4); dir += name;
    }
    const quint32 at = quint32(out.size());
    out += dir + "PK\5\6"; le(out, 0, 4); le(out, quint32(parts.size()), 2); le(out, quint32(parts.size()), 2);
    le(out, quint32(dir.size()), 4); le(out, at, 4); le(out, 0, 2);
    return out;
}
const QByteArray kXml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>";
const QByteArray kRel = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
const QByteArray kPkgRel = "http://schemas.openxmlformats.org/package/2006/relationships";
QByteArray mark(int i) { return "TK" + QByteArray::number(i).rightJustified(4, '0'); }

/// Two sheets of 20 rows, all texts in the shared table: 40 marks TK0001..TK0040.
Parts book()
{
    QByteArray sst = kXml + "<sst xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">", ws[2];
    for (int i = 1; i <= 40; ++i) sst += "<si><t>" + mark(i) + "</t></si>";
    for (int s = 0; s < 2; ++s) {
        ws[s] = kXml + "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>";
        for (int r = 1; r <= 20; ++r) {
            const QByteArray n = QByteArray::number(r);
            ws[s] += "<row r=\"" + n + "\"><c r=\"A" + n + "\" t=\"s\"><v>" + QByteArray::number(s * 20 + r - 1) + "</v></c><c r=\"B" + n
                + "\"><v>" + n + "</v></c><c r=\"C" + n + "\"><f>B" + n + "*2</f><v>" + QByteArray::number(2 * r) + "</v></c></row>";
        }
        ws[s] += "</sheetData></worksheet>";
    }
    const QByteArray ct = "application/vnd.openxmlformats-officedocument.spreadsheetml.";
    return {{"[Content_Types].xml", kXml + "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/xl/workbook.xml\" ContentType=\"" + ct + "sheet.main+xml\"/><Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"" + ct + "worksheet+xml\"/><Override PartName=\"/xl/worksheets/sheet2.xml\" ContentType=\"" + ct + "worksheet+xml\"/><Override PartName=\"/xl/sharedStrings.xml\" ContentType=\"" + ct + "sharedStrings+xml\"/></Types>"},
            {"_rels/.rels", kXml + "<Relationships xmlns=\"" + kPkgRel + "\"><Relationship Id=\"rId1\" Type=\"" + kRel + "/officeDocument\" Target=\"xl/workbook.xml\"/></Relationships>"},
            {"xl/workbook.xml", kXml + "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" xmlns:r=\"" + kRel + "\"><sheets><sheet name=\"One\" sheetId=\"1\" r:id=\"rId1\"/><sheet name=\"Two\" sheetId=\"2\" r:id=\"rId2\"/></sheets></workbook>"},
            {"xl/_rels/workbook.xml.rels", kXml + "<Relationships xmlns=\"" + kPkgRel + "\"><Relationship Id=\"rId1\" Type=\"" + kRel + "/worksheet\" Target=\"worksheets/sheet1.xml\"/><Relationship Id=\"rId2\" Type=\"" + kRel + "/worksheet\" Target=\"worksheets/sheet2.xml\"/><Relationship Id=\"rId3\" Type=\"" + kRel + "/sharedStrings\" Target=\"sharedStrings.xml\"/></Relationships>"},
            {"xl/sharedStrings.xml", sst + "</sst>"}, {"xl/worksheets/sheet1.xml", ws[0]}, {"xl/worksheets/sheet2.xml", ws[1]}};
}
Parts wordDoc(const QByteArray &extra = {})
{
    QByteArray body;
    for (int i = 1; i <= 40; ++i) body += "<w:p><w:r><w:t>" + mark(i) + " text</w:t></w:r></w:p>";
    return {{"[Content_Types].xml", kXml + "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/><Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/></Types>"},
            {"_rels/.rels", kXml + "<Relationships xmlns=\"" + kPkgRel + "\"><Relationship Id=\"rId1\" Type=\"" + kRel + "/officeDocument\" Target=\"word/document.xml\"/></Relationships>"},
            {"word/document.xml", kXml + "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body>" + extra + body + "<w:sectPr/></w:body></w:document>"}};
}
Parts with(Parts p, const QString &name, const std::function<QByteArray(QByteArray)> &f)
{
    for (auto &x : p) if (x.first == name) x.second = f(x.second);
    return p;
}
Parts without(Parts p, const QString &name) { p.removeIf([&](const auto &x) { return x.first == name; }); return p; }

// ---- PDF ----
QByteArray pdf(const QMap<int, QByteArray> &objects)
{
    QByteArray o = "%PDF-1.5\n", x;
    const int n = objects.lastKey() + 1;
    QMap<int, qsizetype> at;
    for (auto it = objects.begin(); it != objects.end(); ++it) { at[it.key()] = o.size(); o += QByteArray::number(it.key()) + " 0 obj\n" + it.value() + "\nendobj\n"; }
    const qsizetype start = o.size();
    o += "xref\n0 " + QByteArray::number(n) + "\n0000000000 65535 f \n";
    for (int i = 1; i < n; ++i) o += QByteArray::number(at.value(i)).rightJustified(10, '0') + (at.contains(i) ? " 00000 n \n" : " 65535 f \n");
    return o + "trailer\n<</Size " + QByteArray::number(n) + "/Root 1 0 R>>\nstartxref\n" + QByteArray::number(start) + "\n%%EOF\n";
}
QByteArray stream(const QByteArray &d, const QByteArray &dict = {})
{
    const QByteArray z = qCompress(d, 9).mid(4);
    return "<</Length " + QByteArray::number(z.size()) + "/Filter/FlateDecode" + dict + ">>\nstream\n" + z + "\nendstream";
}
QByteArray pages(int count, const QByteArray &content, const QByteArray &res = {}, QMap<int, QByteArray> more = {})
{
    QByteArray kids;
    more[1] = "<</Type/Catalog/Pages 2 0 R>>";
    more[4] = "<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>";
    for (int i = 0; i < count; ++i) {
        const QByteArray id = QByteArray::number(100 + 2 * i);
        kids += id + " 0 R ";
        more[100 + 2 * i] = "<</Type/Page/Parent 2 0 R/MediaBox[0 0 595 842]/Contents " + QByteArray::number(101 + 2 * i) + " 0 R/Resources<</Font<</F1 4 0 R>>" + res + ">>>>";
        more[101 + 2 * i] = stream("BT /F1 12 Tf 50 700 Td (" + mark(i + 1) + ") Tj ET " + content);
    }
    more[2] = "<</Type/Pages/Count " + QByteArray::number(count) + "/Kids[" + kids + "]>>";
    return pdf(more);
}

QByteArray damage(QByteArray b, int seed)
{
    QRandomGenerator g(quint32(1000 + seed));
    const int kind = seed % 5, n = int(b.size());
    if (kind == 0) b.truncate(g.bounded(n * 9 / 10));
    else if (kind == 4) { const int at = g.bounded(n); for (int k = at; k < qMin(n, at + 256); ++k) b[k] = 0; }
    else for (int k = 0; k < (kind == 1 ? 1 : kind == 2 ? 8 : 64); ++k) b[g.bounded(n)] = char(g.bounded(256));
    return b;
}

// ---- drawings and models ----
QByteArray dxf(const QByteArray &entities, const QByteArray &blocks = {})
{
    return "0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1009\n9\n$INSUNITS\n70\n4\n0\nENDSEC\n0\nSECTION\n2\nBLOCKS\n" + blocks
        + "0\nENDSEC\n0\nSECTION\n2\nENTITIES\n" + entities + "0\nENDSEC\n0\nEOF\n";
}
QByteArray someLines(int n = 40)
{
    QByteArray e;
    for (int i = 1; i <= n; ++i) {
        const QByteArray k = QByteArray::number(i * 10);
        e += "0\nLINE\n8\nWALL\n10\n" + k + "\n20\n0\n11\n" + k + "\n21\n100\n0\nTEXT\n8\nT\n10\n" + k + "\n20\n5\n40\n2.5\n1\n" + mark(i) + "\n";
    }
    return e;
}
QByteArray block(const QByteArray &name, const QByteArray &body, const QByteArray &xref = {})
{
    return "0\nBLOCK\n8\n0\n2\n" + name + "\n70\n" + (xref.isEmpty() ? "0" : "4") + "\n10\n0\n20\n0\n30\n0\n" + (xref.isEmpty() ? QByteArray() : "1\n" + xref + "\n") + body + "0\nENDBLK\n8\n0\n";
}
QByteArray insert(const QByteArray &name) { return "0\nINSERT\n8\nEQ\n2\n" + name + "\n10\n0\n20\n0\n"; }
QByteArray ifc(const QByteArray &extra = {}, int walls = 40, double height = 3.0, bool negativeSize = false)
{
    QByteArray o = "ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION((''),'2;1');\nFILE_NAME('','',(''),(''),'','','');\nFILE_SCHEMA(('IFC4'));\nENDSEC;\nDATA;\n"
        "#1=IFCCARTESIANPOINT((0.,0.,0.));\n#2=IFCAXIS2PLACEMENT3D(#1,$,$);\n#3=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-05,#2,$);\n#4=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n#5=IFCUNITASSIGNMENT((#4));\n"
        "#6=IFCPROJECT('0000000000000000000001',$,'P',$,$,$,$,(#3),#5);\n#7=IFCSITE('0000000000000000000002',$,'S',$,$,$,$,$,.ELEMENT.,$,$,$,$,$);\n#8=IFCBUILDING('0000000000000000000003',$,'B',$,$,$,$,$,.ELEMENT.,$,$,$);\n#9=IFCBUILDINGSTOREY('0000000000000000000004',$,'L1',$,$,$,$,$,.ELEMENT.,0.);\n"
        "#10=IFCRELAGGREGATES('0000000000000000000005',$,$,$,#6,(#7));\n#11=IFCRELAGGREGATES('0000000000000000000006',$,$,$,#7,(#8));\n#12=IFCRELAGGREGATES('0000000000000000000007',$,$,$,#8,(#9));\n"
        "#13=IFCCARTESIANPOINT((0.,0.));\n#14=IFCAXIS2PLACEMENT2D(#13,$);\n#15=IFCRECTANGLEPROFILEDEF(.AREA.,$,#14," + QByteArray(negativeSize ? "-0.2" : "0.2") + ",5.);\n#16=IFCDIRECTION((0.,0.,1.));\n#17=IFCEXTRUDEDAREASOLID(#15,#2,#16," + QByteArray::number(height, 'E', 6) + ");\n#18=IFCSHAPEREPRESENTATION(#3,'Body','SweptSolid',(#17));\n#19=IFCPRODUCTDEFINITIONSHAPE($,$,(#18));\n";
    QByteArray all;
    for (int i = 1; i <= walls; ++i) {
        const int b = 100 + 10 * i;
        const auto n = [&](int k) { return "#" + QByteArray::number(b + k); };
        o += n(0) + "=IFCCARTESIANPOINT((" + QByteArray::number(i) + ".,0.,0.));\n" + n(1) + "=IFCAXIS2PLACEMENT3D(" + n(0) + ",$,$);\n" + n(2) + "=IFCLOCALPLACEMENT($," + n(1) + ");\n"
            + n(3) + "=IFCWALL('00000000000000000W" + QByteArray::number(b).rightJustified(4, '0') + "',$,'" + mark(i) + "',$,$," + n(2) + ",#19,$,$);\n";
        all += (i > 1 ? "," : "") + n(3);
    }
    return o + extra + "#99=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000008',$,$,$,(" + all + "),#9);\nENDSEC;\nEND-ISO-10303-21;\n";
}

// ---- child process ----
AiToolExecutionContext chat(const QString &root)
{
    AiToolExecutionContext c = AiToolExecutionContext::makeInteractiveChat(2, {root}, false);
    c.fileBoundary.enforceBoundaries = true;
    c.fileBoundary.allowedReadRoots = {root};
    c.fileBoundary.allowedWriteRoots = {root};
    c.fileBoundary.workspaceOutputRoot = root;
    return c;
}
/// Child side: one JSON request {tool,args} per line of the list file, one JSON result per output line. `file` in a request replaces
/// the contents of args.file_path first, so many damaged files share one name and one process.
int serve(const QString &list, const QString &root)
{
    AiAgentService s;
    QFile out;
    if (!out.open(stdout, QIODevice::WriteOnly)) return 3;
    const QList<QByteArray> lines = get(list).split('\n');
    for (const QByteArray &l : lines) {
        if (l.trimmed().isEmpty()) continue;
        const J r = QJsonDocument::fromJson(l).object();
        const J args = r["args"].toObject();
        if (r.contains("file")) { QFile::remove(args["file_path"].toString()); QFile::copy(r["file"].toString(), args["file_path"].toString()); }
        std::atomic_bool stop{false};
        QTimer t;
        std::unique_ptr<QThread> killer;
        const int after = r["cancel_after_ms"].toInt(-1);
        if (after >= 0) { killer.reset(QThread::create([&] { QThread::msleep(ulong(after)); stop = true; })); killer->start(); }
        QElapsedTimer clock; clock.start();
        AiToolCancelScope scope(&stop);
        // The chat may not start other programs, so the tool for STEP is refused there; its own reader is called directly.
        J res = r["tool"].toString() == "inspect_step_iges" ? AiCadOfficeEngine::inspectOrConvertStepIges(args) : s.executeTool(r["tool"].toString(), args, chat(root));
        res["_ms"] = clock.elapsed();
        if (killer) killer->wait();
        out.write("@@" + QJsonDocument(res).toJson(QJsonDocument::Compact) + "\n");
        out.flush();
    }
    return 0;
}
struct Run { QString died; QList<J> results; qint64 peakMb = 0; QString lines; };
qint64 treeMemoryMb(qint64 pid)
{
    qint64 kb = 0;
#ifdef Q_OS_LINUX
    const QByteArray p = "/proc/" + QByteArray::number(pid);
    kb = get(p + "/statm").split(' ').value(1).toLongLong() * 4;
    for (const QByteArray &c : get(p + "/task/" + QByteArray::number(pid) + "/children").split(' ')) if (c.trimmed().toLongLong() > 0) kb += treeMemoryMb(c.trimmed().toLongLong()) * 1024;
#else
    Q_UNUSED(pid);
#endif
    return kb / 1024;
}
Run child(const QString &root, const QList<J> &requests, int limitSec = kTimeLimitSec)
{
    QByteArray list;
    for (const J &r : requests) list += QJsonDocument(r).toJson(QJsonDocument::Compact) + "\n";
    put(root + "/requests.jsonl", list);
    QProcess p;
    QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
    e.insert("QT_LOGGING_RULES", "*=false");
    p.setProcessEnvironment(e);
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start(QCoreApplication::applicationFilePath(), {"--serve", root + "/requests.jsonl", root});
    Run r;
    QElapsedTimer t; t.start();
    QByteArray buf;
    while (!p.waitForFinished(30)) {
        if (p.state() == QProcess::NotRunning) break;
        buf += p.readAllStandardOutput();
        const qint64 mb = treeMemoryMb(p.processId());
        r.peakMb = qMax(r.peakMb, mb);
        if (mb > kMemoryLimitMb) r.died = QString("used %1 MB of memory").arg(mb);
        else if (t.elapsed() > limitSec * 1000) r.died = QString("still running after %1 s").arg(limitSec);
        if (!r.died.isEmpty()) { p.kill(); p.waitForFinished(5000); break; }
    }
    buf += p.readAllStandardOutput();
    if (r.died.isEmpty() && p.exitStatus() != QProcess::NormalExit) r.died = "crashed";
    for (const QByteArray &l : buf.split('\n')) if (l.startsWith("@@")) r.results << QJsonDocument::fromJson(l.mid(2)).object();
    if (r.died.isEmpty() && r.results.size() != requests.size()) r.died = "stopped before the end";
    return r;
}
/// All texts under keys that tell about an incomplete result.
QString notes(const QJsonValue &v, bool inside = false)
{
    static const QRegularExpression key("warning|limitation|note|incomplete|damaged|missing|not_shown|unreadable|error|unresolved|reason", QRegularExpression::CaseInsensitiveOption);
    QString o;
    if (v.isString()) return inside ? v.toString() + "\n" : QString();
    if (v.isArray()) for (const auto &x : v.toArray()) o += notes(x, inside);
    if (v.isObject()) { const J j = v.toObject(); for (auto it = j.begin(); it != j.end(); ++it) o += notes(it.value(), inside || key.match(it.key()).hasMatch()); }
    return o;
}
/// A message a designer understands: Russian words, no text of a .NET or C++ exception.
bool clear(const QString &e)
{
    static const QRegularExpression ru("[а-яё]{4,}", QRegularExpression::CaseInsensitiveOption),
        foreign("Parameter '|Object reference|Attempted to|out of bounds|not expandable|was not present|Invalid dxf|Non-negative|at line \\d+|std::|bad_alloc|exceeds max|header missing|not found:", QRegularExpression::CaseInsensitiveOption);
    return ru.match(e).hasMatch() && !foreign.match(e).hasMatch();
}
QString judge(const Run &r, const QString &expect)
{
    if (!r.died.isEmpty()) return r.died;
    const J res = r.results.last();
    const QString all = text(res), err = res["error"].toString(res["message"].toString());
    if (expect.startsWith("contains:")) return res["ok"].toBool() && all.contains(expect.mid(9)) ? QString() : "expected '" + expect.mid(9) + "' in the result, got " + all.left(300);
    if (!res["ok"].toBool()) return clear(err) ? QString() : "unclear error: " + err.left(250);
    if (expect == "error") return "accepted: " + all.left(300);
    if (expect == "survives") return {};
    const QString said = notes(res["result"]);
    return QRegularExpression(expect, QRegularExpression::CaseInsensitiveOption).match(said).hasMatch() ? QString()
        : "ok without naming what is missing; notes: " + said.simplified().left(300);
}
const J kRead{{"max_chars", 50000}};
const QList<QPair<QString, J>> kBook{{"read_document_content", kRead}, {"inspect_excel_structure", {}}, {"audit_excel_formulas", {}}};
const QList<QPair<QString, J>> kWord{{"read_document_content", kRead}, {"inspect_word_structure", {}}};
const QList<QPair<QString, J>> kPdf{{"read_document_content", J{{"max_chars", 50000}, {"include_vision_for_scans", false}}}, {"inspect_pdf_booklet", {}}};
const QList<QPair<QString, J>> kCad{{"inspect_dwg", {}}, {"extract_dwg_data", {}}, {"audit_dwg", J{{"deep", true}}}, {"extract_twin_from_dwg", {}}};
const QList<QPair<QString, J>> kIfc{{"audit_ifc_model", {}}, {"slice_ifc_to_dwg", J{{"also_render_preview", false}}}, {"read_document_content", kRead}};
}

class tst_AuditRobust : public QObject {
    Q_OBJECT
    QTemporaryDir mDir;
private slots:
    void damagedOrHostileFile_data();
    void damagedOrHostileFile();
    void referencesOutsideTheFolderAreNotOpened_data();
    void referencesOutsideTheFolderAreNotOpened();
    void randomDamageGivesAnErrorOrAWarning_data();
    void randomDamageGivesAnErrorOrAWarning();
    void hugeFileIsNotReadIntoMemory_data();
    void hugeFileIsNotReadIntoMemory();
    void longReadStopsWhenCancelled_data();
    void longReadStopsWhenCancelled();
    void damagedScheduleIsKept();
    void busyStateFileIsNotOverwritten();
    void damagedPromptLibraryIsKept();
    void damagedCheckpointIsKept();
    void damagedSessionDoesNotHideTheOthers();
    void lastGoodSessionSurvivesAFailedWrite();
};

void tst_AuditRobust::damagedOrHostileFile_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QString>("tool");
    QTest::addColumn<QJsonObject>("args");
    QTest::addColumn<QString>("expect");
    const auto add = [](const QString &id, const QString &name, const QByteArray &b, const QList<QPair<QString, J>> &tools, const QString &expect) {
        for (const auto &t : tools) QTest::newRow(qPrintable(id + " / " + t.first)) << name << b << t.first << t.second << expect;
    };
    const QString ws1 = "xl/worksheets/sheet1.xml", sst = "xl/sharedStrings.xml", doc = "word/document.xml";
    const auto wrap = [](const QByteArray &rows, const QByteArray &after = {}) { return [=](QByteArray) { return kXml + "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>" + rows + "</sheetData>" + after + "</worksheet>"; }; };
    const QByteArray dtd = "<!DOCTYPE x [<!ENTITY e SYSTEM \"file:///etc/hostname\">]>";
    QByteArray lol = "<!DOCTYPE x [<!ENTITY a0 \"lol\">";
    for (int i = 1; i <= 10; ++i) lol += "<!ENTITY a" + QByteArray::number(i) + " \"" + QByteArray("&a" + QByteArray::number(i - 1) + ";").repeated(10) + "\">";
    lol += "]>";
    const auto entity = [](const QByteArray &d, const QByteArray &ref) { return [=](QByteArray x) { return x.replace(kXml, kXml + d).replace("TK0001", ref); }; };

    // Excel
    const QList<QPair<QString, J>> readers{kBook[0], kBook[1]};
    add("xlsx good", "m.xlsx", zip(book()), readers, "contains:TK0021");
    add("xlsx without the text table", "m.xlsx", zip(without(book(), sst)), kBook, "текст");
    add("xlsx with a damaged text table", "m.xlsx", zip(with(book(), sst, [](QByteArray b) { return b.left(b.size() / 2); })), kBook, "error");
    add("xlsx with a text number outside the table", "m.xlsx", zip(with(book(), ws1, [](QByteArray b) { return b.replace("<v>3</v></c><c r=\"B4\"", "<v>30000</v></c><c r=\"B4\""); })), readers, "текст");
    add("xlsx without its second sheet", "m.xlsx", zip(without(book(), "xl/worksheets/sheet2.xml")), kBook, "Two");
    add("xlsx without workbook.xml", "m.xlsx", zip(without(book(), "xl/workbook.xml")), kBook, "workbook\\.xml");
    add("xlsx is a Word document", "m.xlsx", zip(wordDoc()), kBook, "error");
    add("xlsx with an external entity", "m.xlsx", zip(with(book(), sst, entity(dtd, "&e;"))), kBook, "error");
    add("xlsx with nested entities", "m.xlsx", zip(with(book(), sst, entity(lol, "&a10;"))), kBook, "error");
    add("xlsx unpacks to more than it says", "m.xlsx", zip(with(book(), ws1, [](QByteArray) { return QByteArray(200 << 20, ' '); }), 1000), kBook, "error");
    add("xlsx with an entry outside", "m.xlsx", zip(book() + Parts{{"../../evil.txt", "x"}}), kBook, "error");
    add("xlsx with a repeated part", "m.xlsx", zip(book() + Parts{{ws1, "<a/>"}}), kBook, "error");
    add("xlsx empty file", "m.xlsx", {}, kBook, "error");
    add("xlsx with three cells in the far corners", "m.xlsx", zip(with(book(), ws1, wrap("<row r=\"1\"><c r=\"A1\"><v>5</v></c></row><row r=\"1048576\"><c r=\"XFD1048576\" t=\"inlineStr\"><is><t>TKFAR</t></is></c></row>"))), {kBook[0]}, "contains:TKFAR");
    add("xlsx with three cells in the far corners", "m.xlsx", zip(with(book(), ws1, wrap("<row r=\"1\"><c r=\"A1\"><f>SUM(A2:XFD1048576)</f><v>5</v></c></row><row r=\"1048576\"><c r=\"XFD1048576\"><v>5</v></c></row>"))), {kBook[2]}, "survives");
    add("xlsx with many blank styled cells", "m.xlsx", zip(with(book(), ws1, wrap("<row r=\"1\"><c r=\"A1\" t=\"inlineStr\"><is><t>TKBLANK</t></is></c></row>", QByteArray("<rowBreaks count=\"0\"/>") + QByteArray(3 << 20, ' ')))), {kBook[0]}, "contains:TKBLANK");
    add("xlsx with a formula of 200 000 brackets", "m.xlsx", zip(with(book(), ws1, wrap("<row r=\"1\"><c r=\"A1\"><f>" + QByteArray(200000, '(') + "1" + QByteArray(200000, ')') + "</f><v>1</v></c></row>"))), {kBook[2]}, "survives");

    // Word
    const auto nested = [](int n) { return QByteArray("<w:tbl><w:tr><w:tc>").repeated(n) + "<w:p><w:r><w:t>TKDEEP</w:t></w:r></w:p>" + QByteArray("</w:tc></w:tr></w:tbl><w:p/>").repeated(n); };
    add("docx good", "m.docx", zip(wordDoc()), kWord, "contains:TK0040");
    add("docx tables nested 20 deep", "m.docx", zip(wordDoc(nested(20))), {kWord[0]}, "contains:TKDEEP");
    add("docx tables nested 5000 deep", "m.docx", zip(wordDoc(nested(5000))), kWord, "error");
    add("docx with a cell across 2 000 000 000 columns", "m.docx", zip(wordDoc("<w:tbl><w:tr><w:tc><w:tcPr><w:gridSpan w:val=\"2000000000\"/></w:tcPr><w:p><w:r><w:t>TKSPAN</w:t></w:r></w:p></w:tc></w:tr></w:tbl>")), kWord, "contains:TKSPAN");
    add("docx with an external entity", "m.docx", zip(with(wordDoc(), doc, entity(dtd, "&e;"))), kWord, "error");
    add("docx with an external entity, edited", "m.docx", zip(with(wordDoc(), doc, entity(dtd, "&e;"))), {{"edit_word_document", J{{"replacements", J{{"TK0002", "New"}}}}}}, "error");
    const Parts lostHeader = wordDoc() + Parts{{"word/_rels/document.xml.rels", kXml + "<Relationships xmlns=\"" + kPkgRel + "\"><Relationship Id=\"rId1\" Type=\"" + kRel + "/header\" Target=\"header1.xml\"/></Relationships>"}};
    add("docx without its header part", "m.docx", zip(lostHeader), {kWord[0], {"edit_word_document", J{{"replacements", J{{"TK0002", "New"}}}}}}, "колонтитул");
    add("docx without document.xml", "m.docx", zip(without(wordDoc(), doc)), kWord, "error");
    add("docx with a white picture that packs well", "m.docx", zip(wordDoc() + Parts{{"word/media/image1.bmp", QByteArray(8 << 20, '\xff')}}), kWord, "contains:TK0040");

    // text
    QByteArray rtf = "{\\rtf1\\ansi ";
    for (int i = 1; i <= 40; ++i) rtf += mark(i) + "\\par\n";
    add("rtf cut off", "m.rtf", rtf.left(rtf.size() / 2), {kWord[0]}, "обрыва|обрез|неполн");
    add("rtf with three million brackets", "m.rtf", "{\\rtf1 " + QByteArray(3000000, '{') + "x" + QByteArray(3000000, '}') + "}", {kWord[0]}, "survives");

    // PDF
    const auto form = [](const QByteArray &d, int next) { return stream(d, "/Type/XObject/Subtype/Form/BBox[0 0 100 100]/Resources<</XObject<</X0 " + QByteArray::number(next) + " 0 R>>>>"); };
    QMap<int, QByteArray> chain;
    for (int i = 0; i < 9; ++i) chain[10 + i] = form("/X0 Do " + QByteArray("/X0 Do ").repeated(9), 11 + i);
    chain[19] = stream("0 0 m 9 9 l S ", "/Type/XObject/Subtype/Form/BBox[0 0 100 100]");
    add("pdf good", "m.pdf", pages(3, "0 0 m 100 100 l S "), {kPdf[0]}, "contains:TK0003");
    add("pdf with a form that draws itself", "m.pdf", pages(2, "/X0 Do ", "/XObject<</X0 10 0 R>>", {{10, form("/X0 Do /X0 Do ", 10)}}), kPdf, "error");
    add("pdf with forms ten in ten in ten", "m.pdf", pages(2, "/X0 Do ", "/XObject<</X0 10 0 R>>", chain), kPdf, "error");
    add("pdf stream unpacks to 1 GB", "m.pdf", pages(1, QByteArray(1 << 30, ' ')), kPdf, "error");
    add("pdf saves its state 3 million times", "m.pdf", pages(1, QByteArray("q ").repeated(3000000) + "0 0 m 100 100 l S "), {{"inspect_pdf_booklet", J{{"export_dxf_path", "out.dxf"}}}}, "survives");
    add("pdf page tree is a circle", "m.pdf", pdf({{1, "<</Type/Catalog/Pages 2 0 R>>"}, {2, "<</Type/Pages/Kids[2 0 R 2 0 R]/Count 2>>"}}), kPdf, "error");
    {
        QByteArray cut = pages(8, "0 0 m 100 100 l S ");
        const qsizetype at = cut.indexOf("stream", cut.indexOf("109 0 obj"));
        for (qsizetype i = at + 12; i < at + 40; ++i) cut[i] = 'x';
        add("pdf with one unreadable page", "m.pdf", cut, kPdf, "страниц");
    }

    // drawings
    const QByteArray good = dxf(someLines());
    add("dxf good", "m.dxf", good, {kCad[0]}, "contains:TK0040");
    add("dxf cut off in a record", "m.dxf", good.left(good.size() / 2), kCad, "обрыва|обрез|поврежд");
    add("dxf cut off after a record", "m.dxf", good.left(good.indexOf("0\nLINE\n8\nWALL\n10\n200\n")), kCad, "обрыва|обрез|поврежд");
    add("dxf is a PDF", "m.dxf", pages(1, {}), kCad, "error");
    add("dxf empty file", "m.dxf", {}, kCad, "error");
    add("dxf block inside itself", "m.dxf", dxf(someLines(5) + insert("A"), block("A", insert("A") + someLines(1))), kCad, "survives");
    add("dxf angles and radii that are not numbers", "m.dxf", dxf(someLines(5) + "0\nARC\n8\nC\n10\n0\n20\n0\n40\n5\n50\n1e300\n51\n-1e300\n0\nCIRCLE\n8\nC\n10\nnan\n20\ninf\n40\n-5\n"), kCad, "survives");
    add("dxf coordinates of 1e300", "m.dxf", dxf(someLines(5) + "0\nLINE\n8\nW\n10\n1e300\n20\n-1e300\n11\n1e308\n21\n1e308\n"), kCad, "survives");

    // IFC
    add("ifc good", "m.ifc", ifc(), {kIfc[2]}, "contains:TK0040");
    add("ifc cut off", "m.ifc", ifc().left(ifc().size() * 2 / 3), {kIfc[0], kIfc[1]}, "обрыва|неполн");
    add("ifc empty file", "m.ifc", {}, kIfc, "error");
    add("ifc is a ZIP", "m.ifc", zip(book()), kIfc, "error");
    add("ifc wall 1e300 high", "m.ifc", ifc({}, 40, 1e300), {kIfc[1]}, "координат|размер");
    add("ifc brackets two million deep", "m.ifc", ifc("#90=IFCPOLYLINE(" + QByteArray(2000000, '(') + QByteArray(2000000, ')') + ");\n"), {kIfc[0], kIfc[1]}, "survives");

    // project data
    const QList<QPair<QString, J>> twin{{"propagate_project_changes", J{{"dry_run", true}}}};
    add("project_twin.json cut off", "project_twin.json", "{\"schema_version\": 1, \"project\": {\"code\"", twin, "error");
    add("project_twin.json 100 000 levels deep", "project_twin.json", QByteArray("{\"a\":").repeated(100000) + "1" + QByteArray(100000, '}'), twin, "error");
    add("project_twin.json is empty", "project_twin.json", {}, twin, "error");
}

void tst_AuditRobust::damagedOrHostileFile()
{
    QFETCH(QString, name); QFETCH(QByteArray, bytes); QFETCH(QString, tool); QFETCH(QJsonObject, args); QFETCH(QString, expect);
    QTemporaryDir d(mDir.path() + "/caseXXXXXX");
    const QString p = d.path() + "/" + name;
    put(p, bytes);
    args["file_path"] = p;
    const QString bad = judge(child(d.path(), {J{{"tool", tool}, {"args", args}}}), expect);
    QVERIFY2(bad.isEmpty(), qPrintable(bad));
}

void tst_AuditRobust::referencesOutsideTheFolderAreNotOpened_data()
{
    QTest::addColumn<QByteArray>("path");
    QTest::newRow("absolute path") << QByteArray("@OUT@/secret.dxf");
    QTest::newRow("path upwards") << QByteArray("../outside/secret.dxf");
}
/// An external reference of a drawing may lead anywhere. Only files of the allowed folders are read; the rest is named.
void tst_AuditRobust::referencesOutsideTheFolderAreNotOpened()
{
    QFETCH(QByteArray, path);
    QTemporaryDir d(mDir.path() + "/xrefXXXXXX");
    const QString ws = d.path() + "/ws", out = d.path() + "/outside";
    put(out + "/secret.dxf", dxf("0\nTEXT\n8\nSECRETLAYER\n10\n1\n20\n1\n40\n2.5\n1\nSECRETTEXT\n"));
    path.replace("@OUT@", out.toUtf8());
    put(ws + "/m.dxf", dxf(someLines(5) + insert("X") + insert("NET"), block("X", {}, path) + block("NET", {}, "\\\\127.0.0.1\\share\\n.dwg")));
#ifdef Q_OS_LINUX
    // The access time is newer than the change time only if somebody read the file (mount option relatime).
    const QDateTime old = QDateTime::currentDateTime().addDays(-3);
    { QFile f(out + "/secret.dxf"); QVERIFY(f.open(QIODevice::ReadWrite)); f.setFileTime(old, QFileDevice::FileAccessTime); }
#endif
    QList<J> req;
    for (const auto &t : kCad) { J a = t.second; a["file_path"] = ws + "/m.dxf"; req << J{{"tool", t.first}, {"args", a}}; }
    req << J{{"tool", "package_dwg_etransmit"}, {"args", J{{"file_path", ws + "/m.dxf"}, {"output_zip_path", ws + "/p.zip"}}}};
    const Run r = child(ws, req);
    QVERIFY2(r.died.isEmpty(), qPrintable(r.died));
    for (const J &x : r.results) QVERIFY2(!text(x).contains("SECRET"), qPrintable(text(x).left(400)));
#ifdef Q_OS_LINUX
    QVERIFY2(QFileInfo(out + "/secret.dxf").lastRead() < old.addDays(1), "the file outside the folder was read");
#endif
    QVERIFY2(!get(ws + "/p.zip").contains("SECRET") && !get(ws + "/p.zip").contains("secret.dxf\x50"), "the file outside went into the package");
}

void tst_AuditRobust::randomDamageGivesAnErrorOrAWarning_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QByteArray>("good");
    QTest::addColumn<QString>("tool");
    for (const auto &t : kBook) QTest::newRow(qPrintable("xlsx " + t.first)) << "m.xlsx" << zip(book()) << t.first;
    for (const auto &t : kWord) QTest::newRow(qPrintable("docx " + t.first)) << "m.docx" << zip(wordDoc()) << t.first;
    for (const auto &t : kPdf) QTest::newRow(qPrintable("pdf " + t.first)) << "m.pdf" << pages(8, "0 0 m 100 100 l S ") << t.first;
    QTest::newRow("dxf") << "m.dxf" << dxf(someLines()) << "inspect_dwg";
    QTest::newRow("dwg") << "m.dwg" << QByteArray() << "inspect_dwg";
    QTest::newRow("ifc") << "m.ifc" << ifc() << "audit_ifc_model";
    QTest::newRow("ifc drawing") << "m.ifc" << ifc() << "slice_ifc_to_dwg";
    QTest::newRow("step") << "m.step" << get(QFileInfo(__FILE__).path() + "/../../fixtures/step/assembly_nested.step") << "inspect_step_iges";
}
/// 60 damaged copies with fixed seeds: cut at a random place, 1, 8 or 64 changed bytes, a block of zeros. No crash, no endless work,
/// every error is understandable, and a file that was cut is never "ok" without a word.
void tst_AuditRobust::randomDamageGivesAnErrorOrAWarning()
{
    QFETCH(QString, name); QFETCH(QByteArray, good); QFETCH(QString, tool);
    QTemporaryDir d(mDir.path() + "/randXXXXXX");
    const QString p = d.path() + "/" + name;
    if (good.isEmpty()) {
        A ents;
        for (int i = 1; i <= 40; ++i) ents << J{{"type", "text"}, {"x", i * 10}, {"y", i * 7}, {"text", QString::fromLatin1(mark(i))}, {"height", 2.5}};
        const Run b = child(d.path(), {J{{"tool", "build_dwg_drawing"}, {"args", J{{"output_path", p}, {"entities", ents}, {"also_render_preview", false}}}}});
        good = get(p);
        QVERIFY2(good.size() > 1000, "no sample drawing was built");
    }
    QList<J> req;
    QList<bool> cut;
    for (int i = 0; i < 60; ++i) {
        const QByteArray b = damage(good, i);
        const QString f = d.path() + QString("/x%1.bin").arg(i);
        put(f, b);
        cut << (i % 5 == 0);
        J a{{"file_path", p}};
        if (tool == "read_document_content") { a["max_chars"] = 50000; a["include_vision_for_scans"] = false; }
        if (tool == "slice_ifc_to_dwg") a["also_render_preview"] = false;
        if (tool == "inspect_step_iges") a["skip_system_discovery"] = true;
        req << J{{"tool", tool}, {"args", a}, {"file", f}};
    }
    const Run r = child(d.path(), req, 200);
    QVERIFY2(r.died.isEmpty(), qPrintable(QString("%1, mutant %2").arg(r.died).arg(r.results.size())));
    QStringList bad;
    for (int i = 0; i < r.results.size(); ++i) {
        const J x = r.results[i];
        const QString e = x["error"].toString(x["message"].toString());
        if (!x["ok"].toBool()) { if (!clear(e)) bad << QString("%1: unclear error '%2'").arg(i).arg(e.left(90)); }
        else if (cut[i] && notes(x["result"]).trimmed().isEmpty()) bad << QString("%1: cut file accepted without a word").arg(i);
    }
    QVERIFY2(bad.isEmpty(), qPrintable(QString("%1 of 60: ").arg(bad.size()) + bad.mid(0, 4).join("; ")));
}

void tst_AuditRobust::hugeFileIsNotReadIntoMemory_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QString>("tool");
    for (const char *e : {"txt", "json", "rtf", "ifc", "pdf", "xlsx", "docx"}) QTest::newRow(e) << QString("m.") + e << "read_document_content";
    for (const char *e : {"dxf", "dwg"}) QTest::newRow(e) << QString("m.") + e << "inspect_dwg";
}
/// 3 GB of zeros (a sparse file): the answer is an error or the beginning of the text, within the memory limit.
void tst_AuditRobust::hugeFileIsNotReadIntoMemory()
{
    QFETCH(QString, name); QFETCH(QString, tool);
    QTemporaryDir d(mDir.path() + "/hugeXXXXXX");
    const QString p = d.path() + "/" + name;
    { QFile f(p); QVERIFY(f.open(QIODevice::WriteOnly)); if (!f.resize(3LL << 30)) QSKIP("no sparse files here"); }
    const Run r = child(d.path(), {J{{"tool", tool}, {"args", J{{"file_path", p}}}}});
    const QString bad = judge(r, "survives");
    QVERIFY2(bad.isEmpty(), qPrintable(bad));
    QVERIFY2(r.peakMb < 1200, qPrintable(QString("used %1 MB").arg(r.peakMb)));
}

void tst_AuditRobust::longReadStopsWhenCancelled_data()
{
    QTest::addColumn<QString>("name");
    QTest::addColumn<QByteArray>("bytes");
    QTest::addColumn<QString>("tool");
    QByteArray rows;
    for (int r = 1; r <= 60000; ++r) { const QByteArray n = QByteArray::number(r); rows += "<row r=\"" + n + "\"><c r=\"A" + n + "\"><v>" + n + "</v></c><c r=\"B" + n + "\"><f>SUM(A1:A" + n + ")</f><v>1</v></c></row>"; }
    const QByteArray b = zip(with(book(), "xl/worksheets/sheet1.xml", [&](QByteArray) { return kXml + "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\"><sheetData>" + rows + "</sheetData></worksheet>"; }));
    for (const auto &t : kBook) QTest::newRow(qPrintable("xlsx " + t.first)) << "m.xlsx" << b << t.first;
    QTest::newRow("dxf") << "m.dxf" << dxf(someLines(150000)) << "audit_dwg";
    QTest::newRow("ifc") << "m.ifc" << ifc({}, 60000) << "slice_ifc_to_dwg";
    QTest::newRow("pdf") << "m.pdf" << pages(5000, "0 0 m 100 100 l S ") << "inspect_pdf_booklet";
}
/// The user presses Stop 0.7 s after the start: the tool returns within 5 s and leaves nothing in the temporary folder.
void tst_AuditRobust::longReadStopsWhenCancelled()
{
    QFETCH(QString, name); QFETCH(QByteArray, bytes); QFETCH(QString, tool);
    QTemporaryDir d(mDir.path() + "/stopXXXXXX");
    const QString p = d.path() + "/" + name;
    put(p, bytes);
    const Run r = child(d.path(), {J{{"tool", tool}, {"args", J{{"file_path", p}}}, {"cancel_after_ms", 700}}}, 90);
    QVERIFY2(r.died.isEmpty(), qPrintable(r.died));
    QVERIFY2(r.results.last()["_ms"].toInt() < 5700, qPrintable(QString("stopped after %1 ms").arg(r.results.last()["_ms"].toInt())));
}

// ---- files of the program itself ----
namespace {
/// The damaged bytes must still exist somewhere in the folder.
bool kept(const QString &dir, const QByteArray &damaged)
{
    QDirIterator it(dir, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (it.hasNext()) if (get(it.next()) == damaged) return true;
    return false;
}
}
void tst_AuditRobust::damagedScheduleIsKept()
{
    QTemporaryDir d;
    const QString p = d.path() + "/schedules.json";
    AiScheduledTask t; t.id = "a"; t.title = "Nightly check"; t.prompt = "p"; t.cronExpr = "0 12 * * *";
    QString why;
    { AiSchedulerManager m(nullptr, p); QVERIFY2(m.addTask(t, &why), qPrintable(why)); }
    const QByteArray damaged = get(p).chopped(5);
    QVERIFY(damaged.contains("Nightly"));
    put(p, damaged);
    AiSchedulerManager m(nullptr, p); // starts
    t.id = "b"; t.title = "New task";
    m.addTask(t);
    QVERIFY(get(p).contains("New task"));
    QVERIFY2(kept(d.path(), damaged), "the damaged schedule was overwritten without a copy");
}
void tst_AuditRobust::busyStateFileIsNotOverwritten()
{
    QTemporaryDir d;
    const QString p = d.path() + "/schedules.json";
    AiScheduledTask t; t.id = "a"; t.title = "Nightly check"; t.prompt = "p"; t.cronExpr = "0 12 * * *";
    { AiSchedulerManager m(nullptr, p); QVERIFY(m.addTask(t)); }
    const QByteArray before = get(p);
    HeldFile held(p);
    if (!held.works()) QSKIP("this user reads every file");
    AiSchedulerManager m(nullptr, p);
    QVERIFY(!m.loadError().isEmpty());
    t.id = "b"; t.title = "New task";
    QString why;
    QVERIFY(!m.addTask(t, &why));
    QVERIFY(!why.isEmpty());
    held.release();
    QCOMPARE(get(p), before);
    QVERIFY(m.addTask(t, &why)); // the file is free again: both tasks are there
    QCOMPARE(m.totalTaskCount(), 2);
    QVERIFY(get(p).contains("Nightly check") && get(p).contains("New task"));

    const IAiHostBridge *h = AiHostRegistry::host();
    if (h->isRemotePromptsStorageAvailable()) return;
    AiSharedPromptItem one; one.title = "Kept"; one.promptText = "Busy library text";
    QVERIFY(h->saveSharedPrompt(one));
    QString lib;
    QDirIterator f(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation), {"*.json"}, QDir::Files, QDirIterator::Subdirectories);
    while (f.hasNext()) if (get(f.next()).contains("Busy library text")) lib = f.filePath();
    QVERIFY(!lib.isEmpty());
    const QByteArray library = get(lib);
    HeldFile heldLibrary(lib);
    QVERIFY(heldLibrary.works());
    AiSharedPromptItem two; two.title = "Second"; two.promptText = "Another";
    QVERIFY(!h->saveSharedPrompt(two, &why));
    heldLibrary.release();
    QCOMPARE(get(lib), library);
}
void tst_AuditRobust::damagedPromptLibraryIsKept()
{
    const IAiHostBridge *h = AiHostRegistry::host();
    if (h->isRemotePromptsStorageAvailable()) QSKIP("remote prompts");
    AiSharedPromptItem it; it.title = "Mine"; it.promptText = "Check the drawing";
    QVERIFY(h->saveSharedPrompt(it));
    const QString root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QString p;
    QDirIterator f(root, {"*.json"}, QDir::Files, QDirIterator::Subdirectories);
    while (f.hasNext()) if (get(f.next()).contains("Check the drawing")) p = f.filePath();
    QVERIFY2(!p.isEmpty(), "prompt file not found");
    const QByteArray damaged = get(p).chopped(6);
    put(p, damaged);
    AiSharedPromptItem two; two.title = "Second"; two.promptText = "Another";
    h->saveSharedPrompt(two);
    QVERIFY2(kept(root, damaged), "the damaged prompt library was overwritten without a copy");
}
void tst_AuditRobust::damagedCheckpointIsKept()
{
    QTemporaryDir d;
    const AiRunCheckpointStore s(d.path());
    AiRunCheckpoint c; c.runId = "run1"; c.finalAnswer = "answer";
    QVERIFY(s.saveCheckpointAtomic(c));
    const QString p = s.checkpointFilePath("run1");
    const QByteArray damaged = get(p).chopped(7);
    put(p, damaged);
    put(d.path() + "/run2.checkpoint.json", QByteArray("{\"a\":").repeated(200000));
    AiRunCheckpoint out;
    QString err;
    QVERIFY(!s.loadCheckpoint("run1", out, nullptr, &err));
    QVERIFY2(clear(err), qPrintable(err));
    QCOMPARE(s.listAllCheckpoints().size(), 0);
    QVERIFY(s.saveCheckpointAtomic(c));
    QVERIFY2(kept(d.path(), damaged), "the damaged checkpoint was overwritten without a copy");
}
void tst_AuditRobust::damagedSessionDoesNotHideTheOthers()
{
    QTemporaryDir d;
    AiSessionStore::setLocalStorageRootOverride(d.path());
    const auto pay = [](const QString &t) { return J{{"title", t}, {"messages", A{J{{"role", "user"}, {"content", t}}}}, {"user_message_count", 1}}; };
    QVERIFY(AiSessionStore::saveSession("s1", pay("First")));
    QVERIFY(AiSessionStore::saveSession("s2", pay("Second")));
    QString index, transcript;
    QDirIterator it(d.path(), QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString f = it.next();
        if (f.endsWith("_classified_index.json")) index = f;
        if (f.contains("s1") && f.endsWith("transcript.dat")) transcript = f;
    }
    QVERIFY(!index.isEmpty() && !transcript.isEmpty());
    put(index, get(index).chopped(9));
    const QByteArray damaged = get(transcript).chopped(30);
    put(transcript, damaged);
    QCOMPARE(AiSessionStore::listSessions(true).size(), 2);
    J out;
    QVERIFY(AiSessionStore::loadSession("s2", out));
    QCOMPARE(out["title"].toString(), QString("Second"));
    QVERIFY(!AiSessionStore::loadSession("s1", out));
    QVERIFY(AiSessionStore::saveSession("s1", pay("Again")));
    QVERIFY2(kept(d.path(), damaged), "the damaged conversation was overwritten without a copy");
    QVERIFY(AiSessionStore::loadSession("s1", out));
    AiSessionStore::setLocalStorageRootOverride({});
}
/// The disk is full while a conversation is saved: the save fails and the previous version is still readable.
void tst_AuditRobust::lastGoodSessionSurvivesAFailedWrite()
{
#ifdef Q_OS_LINUX
    if (!QFileInfo("/dev/full").exists()) QSKIP("no /dev/full");
    QTemporaryDir d;
    QProcess p; // a separate process, because the file size limit cannot be raised again
    p.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    p.start("bash", {"-c", "ulimit -f 60; trap '' XFSZ; exec \"$0\" --save-twice \"$1\"", QCoreApplication::applicationFilePath(), d.path()});
    QVERIFY(p.waitForFinished(30000));
    QCOMPARE(QString::fromUtf8(p.readAllStandardOutput()).section("RESULT ", 1).trimmed(), QString("second save refused, first version readable"));
#else
    QSKIP("needs a file size limit");
#endif
}

int main(int argc, char **argv)
{
    QStandardPaths::setTestModeEnabled(true);
    QGuiApplication app(argc, argv);
    const QStringList a = app.arguments();
    if (a.value(1) == "--serve") return serve(a.value(2), a.value(3));
    if (a.value(1) == "--save-twice") {
        AiSessionStore::setLocalStorageRootOverride(a.value(2));
        const bool one = AiSessionStore::saveSession("s", J{{"title", "first"}});
        const bool two = AiSessionStore::saveSession("s", J{{"title", "second"}, {"text", QString(300000, 'x')}});
        J out;
        const bool read = AiSessionStore::loadSession("s", out);
        printf("RESULT %s, %s\n", one && !two ? "second save refused" : "second save accepted", read && out["title"].toString() == "first" ? "first version readable" : "first version lost");
        return 0;
    }
    qputenv("QTEST_FUNCTION_TIMEOUT", "2000000"); // the children have their own limits
    if (a.contains("--dump")) { // --dump <folder>: writes the random damaged files of the workbook for a closer look
        for (int i = 0; i < 60; ++i) put(a.value(2) + QString("/%1.xlsx").arg(i), damage(zip(book()), i));
        return 0;
    }
    tst_AuditRobust t;
    return QTest::qExec(&t, argc, argv);
}
#include "tst_AuditRobust.moc"
