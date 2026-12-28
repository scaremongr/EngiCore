// Independent audit of the Word engine: reading, editing, redline, review, merging and generated documents.
// Expected values come from ECMA-376 Part 1 (WordprocessingML), GOST R 21.101-2020 and from the small accept/reject
// oracle below, which reads the packages with QXmlStreamReader and shares no code with the engine.
#include <QtTest>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QXmlStreamReader>
#include <functional>
#include <memory>
#include <vector>
#include "AiCadOfficeEngine.h"
#include "AiDeliverableEngine.h"
#include "AiEngineeringTools.h"
#include "AiOoxmlArchive.h"
#include "AiWordProEngine.h"
#include "documents/AiWordDiffRedlineEngine.h"
#include "documents/AiWordReviewEngine.h"

namespace {
using J = QJsonObject;
using A = QJsonArray;
const QString kRelT = QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/");
const QString kNs = QStringLiteral(
    "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
    "xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\" xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
    "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\" "
    "xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\" xmlns:wps=\"http://schemas.microsoft.com/office/word/2010/wordprocessingShape\" xmlns:v=\"urn:schemas-microsoft-com:vml\"");

// ---------- XML tree and oracle ----------
struct N {
    QString tag;                 // local name, empty for text
    QString text;
    QMap<QString, QString> at;   // by qualified name
    std::vector<std::unique_ptr<N>> kids;
    N *up = nullptr;
    const N *kid(const char *t) const { for (const auto &k : kids) if (k->tag == QLatin1String(t)) return k.get(); return nullptr; }
    N *kid(const char *t) { for (auto &k : kids) if (k->tag == QLatin1String(t)) return k.get(); return nullptr; }
    size_t index() const { for (size_t i = 0; i < up->kids.size(); ++i) if (up->kids[i].get() == this) return i; return 0; }
    void walk(const std::function<void(N *)> &f) { f(this); for (size_t i = 0; i < kids.size(); ++i) kids[i]->walk(f); }
    QString content() const { QString s = text; for (const auto &k : kids) s += k->content(); return s; }
};
using Tree = std::unique_ptr<N>;

Tree parse(const QByteArray &xml, QString *err = nullptr)
{
    QXmlStreamReader r(xml);
    Tree root;
    N *cur = nullptr;
    while (!r.atEnd()) {
        const auto t = r.readNext();
        if (t == QXmlStreamReader::StartElement) {
            auto n = std::make_unique<N>();
            n->tag = r.name().toString();
            for (const auto &a : r.attributes()) n->at.insert(a.qualifiedName().toString(), a.value().toString());
            n->up = cur;
            N *raw = n.get();
            if (cur) cur->kids.push_back(std::move(n)); else root = std::move(n);
            cur = raw;
        } else if (t == QXmlStreamReader::EndElement) {
            cur = cur->up;
        } else if (t == QXmlStreamReader::Characters && cur) {
            auto n = std::make_unique<N>();
            n->text = r.text().toString();
            n->up = cur;
            cur->kids.push_back(std::move(n));
        }
    }
    if (r.hasError()) { if (err) *err = r.errorString(); return nullptr; }
    return root;
}
QByteArray part(const QString &file, const QString &name)
{
    AiOoxmlArchive a;
    QByteArray b;
    if (!a.open(file) || !a.readPart(name, b)) return {};
    return b;
}
QStringList partNames(const QString &file) { AiOoxmlArchive a; return a.open(file) ? a.partNames() : QStringList(); }

Tree detach(N *n) { N *p = n->up; const size_t i = n->index(); Tree t = std::move(p->kids[i]); p->kids.erase(p->kids.begin() + long(i)); t->up = nullptr; return t; }
void unwrap(N *n)
{
    N *p = n->up;
    size_t i = n->index();
    Tree t = detach(n);
    for (auto &k : t->kids) { k->up = p; p->kids.insert(p->kids.begin() + long(i++), std::move(k)); }
}
std::vector<N *> all(N *root, const QStringList &tags) { std::vector<N *> v; root->walk([&](N *n) { if (tags.contains(n->tag)) v.push_back(n); }); return v; }

/// Accepts or rejects every revision (ECMA-376 17.13.5): content, paragraph marks, rows, formatting.
void resolve(N *root, bool accept)
{
    const QString keep = accept ? "ins" : "del", drop = accept ? "del" : "ins", mk = accept ? "moveTo" : "moveFrom", md = accept ? "moveFrom" : "moveTo";
    for (N *tr : all(root, {"tr"})) {
        N *pr = tr->kid("trPr");
        if (!pr) continue;
        if (pr->kid(drop.toLatin1())) { detach(tr).reset(); continue; }
        if (N *k = pr->kid(keep.toLatin1())) detach(k);
        if (pr->kids.empty()) detach(pr);
    }
    for (N *t : all(root, {"tbl"})) if (all(t, {"tr"}).empty()) detach(t);
    std::vector<N *> gone;
    for (N *p : all(root, {"p"})) {
        N *ppr = p->kid("pPr");
        N *rpr = ppr ? ppr->kid("rPr") : nullptr;
        if (!rpr) continue;
        if (rpr->kid(drop.toLatin1()) || rpr->kid(md.toLatin1())) gone.push_back(p);
        for (const QString &t : {keep, drop, mk, md}) if (N *k = rpr->kid(t.toLatin1())) detach(k);
        if (rpr->kids.empty()) detach(rpr);
        if (ppr->kids.empty()) detach(ppr);
    }
    for (;;) { auto v = all(root, {drop, md}); if (v.empty()) break; detach(v.front()); }
    for (;;) { auto v = all(root, {keep, mk}); if (v.empty()) break; unwrap(v.front()); }
    for (;;) { // a link whose text is gone is not displayed
        N *empty = nullptr;
        for (N *h : all(root, {"hyperlink"})) if (h->kids.empty()) empty = h;
        if (!empty) break;
        detach(empty);
    }
    for (N *n : all(root, {"delText"})) n->tag = "t";
    for (N *n : all(root, {"delInstrText"})) n->tag = "instrText";
    for (;;) {
        auto v = all(root, {"rPrChange", "pPrChange", "tblPrChange", "trPrChange", "tcPrChange", "sectPrChange", "tblGridChange"});
        if (v.empty()) break;
        N *host = v.front()->up;
        Tree c = detach(v.front());
        if (accept) continue;
        const bool para = c->tag == "pPrChange";
        for (size_t i = host->kids.size(); i-- > 0;) if (!para || (host->kids[i]->tag != "rPr" && host->kids[i]->tag != "sectPr")) host->kids.erase(host->kids.begin() + long(i));
        size_t at = 0;
        for (auto &old : c->kids) for (auto &k : old->kids) { k->up = host; host->kids.insert(host->kids.begin() + long(at++), std::move(k)); }
    }
    for (N *p : gone) {
        size_t i = p->index();
        N *next = nullptr;
        for (size_t k = i + 1; k < p->up->kids.size() && !next; ++k) if (p->up->kids[k]->tag == "p" || p->up->kids[k]->tag == "tbl") next = p->up->kids[k].get();
        std::vector<Tree> body;
        for (;;) { N *c = nullptr; for (auto &k : p->kids) if (k->tag != "pPr") { c = k.get(); break; } if (!c) break; body.push_back(detach(c)); }
        if (next && next->tag == "p") {
            size_t pos = next->kid("pPr") ? next->kid("pPr")->index() + 1 : 0;
            for (auto &c : body) { c->up = next; next->kids.insert(next->kids.begin() + long(pos++), std::move(c)); }
            detach(p);
        } else if (body.empty()) detach(p);
        else for (auto &c : body) { c->up = p; p->kids.push_back(std::move(c)); }
    }
}
QString paraText(const N *p, bool formats)
{
    QString o, open;
    auto close = [&]() { if (!open.isEmpty()) o += "</>"; open.clear(); };
    if (formats) if (const N *ppr = p->kid("pPr")) if (const N *jc = ppr->kid("jc")) o += "<<" + jc->at.value("w:val") + ">>";
    std::function<void(const N *, const QString &)> w = [&](const N *e, const QString &fmt) {
        for (const auto &c : e->kids) {
            const QString &t = c->tag;
            if (t == "pPr" || t == "rPr" || t == "delText" || t == "instrText" || t == "txbxContent" || t == "Fallback") continue;
            if (t == "t" && c->content().isEmpty()) continue;
            if (t != "r" && (t != "t" || fmt != open)) close();
            if (t == "t") { if (formats && open.isEmpty() && !fmt.isEmpty()) { o += "<" + fmt + ">"; open = fmt; } o += c->content(); }
            else if (t == "hyperlink" && c->content().isEmpty() && all(const_cast<N *>(c.get()), {"drawing", "tab"}).empty()) continue; // nothing is left to see
            else if (t == "tab") o += "\t";
            else if (t == "br" || t == "cr") o += "\n";
            else if (t == "sym") o += "[sym" + c->at.value("w:char") + "]";
            else if (t == "footnoteReference" || t == "endnoteReference") o += "[fn" + c->at.value("w:id") + "]";
            else if (t == "drawing" || t == "pict") o += "[img]";
            else if (t == "hyperlink") { o += "[link " + c->at.value("w:anchor") + c->at.value("r:id") + ":"; w(c.get(), fmt); close(); o += "]"; }
            else if (t == "r") {
                QString f;
                if (const N *rp = c->kid("rPr")) for (const auto &k : rp->kids) if (k->tag == "b" || k->tag == "i" || k->tag == "vertAlign") f += k->tag + k->at.value("w:val");
                w(c.get(), f);
            } else w(c.get(), fmt);
        }
    };
    w(p, {});
    close();
    return o;
}
void blocks(const N *e, QStringList &out, bool formats)
{
    for (const auto &c : e->kids) {
        if (c->tag == "p") out << paraText(c.get(), formats);
        else if (c->tag == "tbl") {
            QStringList rows;
            std::function<void(const N *)> r = [&](const N *x) {
                for (const auto &tr : x->kids) {
                    if (tr->tag == "sdt" || tr->tag == "sdtContent") r(tr.get());
                    if (tr->tag != "tr") continue;
                    QStringList cells;
                    std::function<void(const N *)> d = [&](const N *y) {
                        for (const auto &tc : y->kids) {
                            if (tc->tag == "sdt" || tc->tag == "sdtContent") d(tc.get());
                            if (tc->tag == "tc") { QStringList l; blocks(tc.get(), l, formats); cells << l.join("/"); }
                        }
                    };
                    d(tr.get());
                    rows << cells.join("|");
                }
            };
            r(c.get());
            out << "{" + rows.join(";") + "}";
        } else if (c->tag == "sdt" || c->tag == "sdtContent" || c->tag == "customXml") blocks(c.get(), out, formats);
    }
}
enum View { AsIs, Accepted, Rejected };
QStringList lines(const QString &file, View v = AsIs, bool formats = false, const QString &name = "word/document.xml")
{
    Tree t = parse(part(file, name));
    if (!t) return {"<unreadable " + name + ">"};
    if (v != AsIs) resolve(t.get(), v == Accepted);
    QStringList out;
    const N *b = t->kid("body");
    if (b) { blocks(b, out, formats); return out; }
    for (const auto &n : t->kids) if (n->tag == "footnote" || n->tag == "endnote" || n->tag == "comment") { QStringList l; blocks(n.get(), l, formats); out << n->at.value("w:id") + "=" + l.join("/"); }
    if (out.isEmpty()) blocks(t.get(), out, formats);
    return out;
}
QString joined(const QString &file, View v = AsIs, const QString &name = "word/document.xml") { return lines(file, v, false, name).join("¦"); }

/// Rules every written package must meet: well-formed parts, resolved relationships, unique ids, no dangling references.
QString damage(const QString &file)
{
    const QStringList names = partNames(file);
    if (names.isEmpty()) return "package cannot be opened";
    QSet<QString> set(names.begin(), names.end());
    if (set.size() != names.size()) return "duplicate part names";
    auto noteIds = [&](const QString &p, const QStringList &tags) { QSet<QString> s; const Tree t = parse(part(file, p)); if (t) for (N *n : all(t.get(), tags)) s << n->at.value("w:id"); return s; };
    for (const QString &n : names) {
        if (!n.endsWith(".xml") && !n.endsWith(".rels")) continue;
        QString e;
        const Tree t = parse(part(file, n), &e);
        if (!t) return n + ": " + e;
        if (n.endsWith(".rels")) {
            QString dir = n.section('/', 0, -3);
            for (const auto &r : t->kids) {
                if (r->tag != "Relationship" || r->at.value("TargetMode") == "External") continue;
                QString target = r->at.value("Target");
                target = target.startsWith('/') ? target.mid(1) : QDir::cleanPath(dir.isEmpty() ? target : dir + "/" + target);
                if (!set.contains(target)) return n + ": target missing " + target;
            }
            continue;
        }
        if (!n.startsWith("word/")) continue;
        QSet<QString> ids;
        const Tree rels = parse(part(file, n.section('/', 0, -2) + "/_rels/" + n.section('/', -1) + ".rels"));
        if (rels) for (const auto &r : rels->kids) ids << r->at.value("Id");
        QString bad;
        QSet<QString> marks, bookmarks;
        t->walk([&](N *x) {
            for (const char *k : {"r:id", "r:embed", "r:link"}) if (x->at.contains(k) && !x->at.value(k).isEmpty() && !ids.contains(x->at.value(k))) bad = n + ": dangling " + x->at.value(k) + " in " + x->tag;
            if (x->tag == "bookmarkStart") { const QString b = x->at.value("w:name"); if (bookmarks.contains(b)) bad = n + ": bookmark twice " + b; bookmarks << b; }
            if (QStringList{"ins", "del", "moveFrom", "moveTo", "rPrChange", "pPrChange"}.contains(x->tag) && x->at.contains("w:id")) { const QString i = x->at.value("w:id"); if (marks.contains(i)) bad = n + ": revision id twice " + i; marks << i; }
            if (x->tag == "tc" && (x->kids.empty() || x->kids.back()->tag != "p")) bad = n + ": cell does not end with a paragraph";
        });
        if (!bad.isEmpty()) return bad;
        if (n == "word/document.xml") {
            const QList<std::tuple<const char *, const char *, const char *>> refs{{"footnoteReference", "word/footnotes.xml", "footnote"}, {"endnoteReference", "word/endnotes.xml", "endnote"}, {"commentReference", "word/comments.xml", "comment"}};
            for (const auto &r : refs) {
                const auto have = noteIds(std::get<1>(r), {std::get<2>(r)});
                for (N *x : all(t.get(), {std::get<0>(r)})) if (!have.contains(x->at.value("w:id"))) return QString("no %1 with id %2").arg(std::get<2>(r), x->at.value("w:id"));
            }
        }
    }
    return {};
}

// ---------- document maker ----------
struct Part { QString name, xml, kind; }; // kind: styles, numbering, header, footer, footnotes, endnotes, comments, settings or "" for raw
struct Rel { QString id, type, target; bool external = false; };
struct Extra { QList<Part> parts; QList<Rel> rels; QString sect; QString main = "word/document.xml"; };

QString R(const QString &t, const QString &rpr = {}) { return "<w:r>" + (rpr.isEmpty() ? QString() : "<w:rPr>" + rpr + "</w:rPr>") + "<w:t xml:space=\"preserve\">" + t.toHtmlEscaped() + "</w:t></w:r>"; }
QString P(const QString &runs, const QString &ppr = {}) { return "<w:p>" + (ppr.isEmpty() ? QString() : "<w:pPr>" + ppr + "</w:pPr>") + runs + "</w:p>"; }
QString PT(const QString &t, const QString &ppr = {}) { return P(R(t), ppr); }
QString TC(const QString &x, const QString &pr = {}) { return "<w:tc><w:tcPr>" + pr + "</w:tcPr>" + (x.startsWith('<') ? x : P(x.isEmpty() ? QString() : R(x))) + "</w:tc>"; }
QString TR(const QStringList &c, const QString &pr = {}) { return "<w:tr>" + (pr.isEmpty() ? QString() : "<w:trPr>" + pr + "</w:trPr>") + c.join(QString()) + "</w:tr>"; }
QString row(const QStringList &t) { QStringList c; for (const auto &x : t) c << TC(x); return TR(c); }
QString T(const QStringList &rows, int n = 2) { return "<w:tbl><w:tblPr/><w:tblGrid>" + QString("<w:gridCol w:w=\"2000\"/>").repeated(n) + "</w:tblGrid>" + rows.join(QString()) + "</w:tbl>"; }
QString sdt(const QString &x) { return "<w:sdt><w:sdtPr/><w:sdtContent>" + x + "</w:sdtContent></w:sdt>"; }
QString rev(const QString &tag, int id, const QString &x) { return QString("<w:%1 w:id=\"%2\" w:author=\"A\" w:date=\"2026-01-01T00:00:00Z\"").arg(tag).arg(id) + (x.isEmpty() ? "/>" : ">" + x + "</w:" + tag + ">"); }
QString fnRef(int id) { return QString("<w:r><w:footnoteReference w:id=\"%1\"/></w:r>").arg(id); }
QString pic(int id, const QString &rid = {}) { return QString("<w:r><w:drawing><wp:inline><wp:extent cx=\"1\" cy=\"1\"/><wp:docPr id=\"%1\" name=\"n\"/><a:graphic><a:graphicData uri=\"u\">").arg(id) + (rid.isEmpty() ? QString() : "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"" + QString::number(id) + "\" name=\"n\"/></pic:nvPicPr><pic:blipFill><a:blip r:embed=\"" + rid + "\"/></pic:blipFill></pic:pic>") + "</a:graphicData></a:graphic></wp:inline></w:drawing></w:r>"; }
QString shape(const QString &t)
{
    const QString box = "<w:txbxContent>" + PT(t) + "</w:txbxContent>";
    return "<w:r><mc:AlternateContent><mc:Choice Requires=\"wps\"><w:drawing><wp:inline><wp:extent cx=\"1\" cy=\"1\"/><wp:docPr id=\"1\" name=\"n\"/><a:graphic><a:graphicData uri=\"u\"><wps:wsp><wps:txbx>" + box +
           "</wps:txbx></wps:wsp></a:graphicData></a:graphic></wp:inline></w:drawing></mc:Choice><mc:Fallback><w:pict><v:shape><v:textbox>" + box + "</v:textbox></v:shape></w:pict></mc:Fallback></mc:AlternateContent></w:r>";
}
QString field(const QString &instr, const QString &result) { return "<w:r><w:fldChar w:fldCharType=\"begin\"/></w:r><w:r><w:instrText xml:space=\"preserve\"> " + instr + " </w:instrText></w:r><w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>" + R(result) + "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r>"; }
QString root(const char *tag, const QString &x) { return QString("<w:%1 %2>%3</w:%1>").arg(QLatin1String(tag), kNs, x); }
Part header(const QString &x, const QString &name = "header1.xml") { return {name, root("hdr", x), "header"}; }
Part notes(const QString &t, const QString &kind = "footnote", int id = 2) { return {kind + "s.xml", root((kind + "s").toLatin1(), QString("<w:%1 w:id=\"%2\">").arg(kind).arg(id) + PT(t) + "</w:" + kind + ">"), kind + "s"}; }
Part numbering(const QString &levels) { return {"numbering.xml", root("numbering", "<w:abstractNum w:abstractNumId=\"0\">" + levels + "</w:abstractNum><w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num>"), "numbering"}; }
QString lvl(int i, const QString &text, const QString &fmt = "decimal", int start = 1) { return QString("<w:lvl w:ilvl=\"%1\"><w:start w:val=\"%2\"/><w:numFmt w:val=\"%3\"/><w:lvlText w:val=\"%4\"/></w:lvl>").arg(i).arg(start).arg(fmt, text); }
QString numPr(int l) { return QString("<w:numPr><w:ilvl w:val=\"%1\"/><w:numId w:val=\"1\"/></w:numPr>").arg(l); }
QString sup(const QString &t) { return R(t, "<w:vertAlign w:val=\"superscript\"/>"); }
bool ok(const J &r) { return r.value("ok").toBool(); }
J res(const J &r) { return r.value("result").toObject(); }
QString text(const J &r) { return QString::fromUtf8(QJsonDocument(r).toJson(QJsonDocument::Compact)); }
}

#define SAME(actual, expected) \
    do { const QString a_ = (actual), e_ = (expected); QVERIFY2(a_ == e_, qPrintable("\n  actual   " + a_ + "\n  expected " + e_)); } while (0)
#define SOUND(file) do { const QString d_ = damage(file); QVERIFY2(d_.isEmpty(), qPrintable(d_)); } while (0)
#define HAS(where, what) do { const QString t_ = (where), w_ = (what); QVERIFY2(t_.contains(w_), qPrintable("no \"" + w_ + "\" in " + t_.left(1500))); } while (0)
#define HASNOT(where, what) do { const QString t_ = (where), w_ = (what); QVERIFY2(!t_.contains(w_), qPrintable("\"" + w_ + "\" in " + t_.left(1500))); } while (0)

class TstAuditWord : public QObject
{
    Q_OBJECT
    QTemporaryDir m_dir;
    int m_n = 0;
    QString path(const QString &ext = ".docx") { return m_dir.filePath(QString("f%1%2").arg(++m_n).arg(ext)); }
    QString doc(const QString &body, const Extra &x = {})
    {
        const QString base = "application/vnd.openxmlformats-officedocument.wordprocessingml.";
        const QString decl = "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n";
        QString ct = "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"><Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/><Default Extension=\"png\" ContentType=\"image/png\"/><Default Extension=\"xlsx\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet\"/><Override PartName=\"/" + x.main + "\" ContentType=\"" + base + "document.main+xml\"/>";
        QString rels = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">";
        for (const Rel &r : x.rels) rels += "<Relationship Id=\"" + r.id + "\" Type=\"" + kRelT + r.type + "\" Target=\"" + r.target + "\"" + (r.external ? " TargetMode=\"External\"" : "") + "/>";
        QList<QPair<QString, QByteArray>> z;
        int n = 100;
        for (const Part &p : x.parts) {
            if (!p.kind.isEmpty()) {
                ct += "<Override PartName=\"/word/" + p.name + "\" ContentType=\"" + base + p.kind + "+xml\"/>";
                bool known = false;
                for (const Rel &r : x.rels) known |= r.target == p.name;
                if (!known) rels += QString("<Relationship Id=\"rId%1\" Type=\"").arg(n++) + kRelT + p.kind + "\" Target=\"" + p.name + "\"/>";
            }
            z.append({"word/" + p.name, (p.name.endsWith(".png") ? p.xml : decl + p.xml).toUtf8()});
        }
        z.prepend({x.main, (decl + root("document", "<w:body>" + body + (x.sect.isEmpty() ? "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>" : x.sect) + "</w:body>")).toUtf8()});
        z.prepend({"_rels/.rels", (decl + "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" + kRelT + "officeDocument\" Target=\"" + x.main + "\"/></Relationships>").toUtf8()});
        z.prepend({"[Content_Types].xml", (decl + ct + "</Types>").toUtf8()});
        z.append({"word/_rels/" + x.main.section('/', -1) + ".rels", (decl + rels + "</Relationships>").toUtf8()});
        const QString f = path();
        return AiCadOfficeEngine::writeStoreZip(f, z) ? f : QString();
    }
    J read(const QString &body, const Extra &x = {}) { return AiCadOfficeEngine::readDocumentContent({{"file_path", doc(body, x)}}); }
    struct Out { QString src, file; J r; };
    Out edit(const QString &body, J args, const Extra &x = {}, bool review = false)
    {
        Out o{doc(body, x), path(), {}};
        args.insert("file_path", o.src);
        args.insert("output_path", o.file);
        o.r = review ? AiWordProEngine::reviewWordDocument(args) : AiCadOfficeEngine::editWordDocument(args);
        return o;
    }
    Out ops(const QString &body, const A &list, const Extra &x = {}) { return edit(body, {{"review_ops", list}}, x, true); }
    struct Red { QString o, n, file; AiWordRedlineResult r; };
    Red red(const QString &oldBody, const QString &newBody, const Extra &ox = {}, const Extra &nx = {})
    {
        Red x{doc(oldBody, ox), doc(newBody, nx), path(), {}};
        AiWordRedlineRequest q;
        q.oldDocxPath = x.o; q.newDocxPath = x.n; q.outputRedlinePath = x.file;
        AiWordDiffRedlineEngine::generateRedlineDocx(q, x.r);
        return x;
    }
    /// Empty when accepting gives the new and rejecting gives the old document; otherwise what differs.
    static QString redlineError(const Red &x)
    {
        if (!x.r.ok) return "refused: " + x.r.error;
        const QString d = damage(x.file);
        if (!d.isEmpty()) return d;
        const QString acc = lines(x.file, Accepted, true).join("¦"), neu = lines(x.n, AsIs, true).join("¦");
        const QString rej = lines(x.file, Rejected, true).join("¦"), old = lines(x.o, AsIs, true).join("¦");
        if (acc != neu) return "accept all gives\n  " + acc + "\n  new is\n  " + neu;
        if (rej != old) return "reject all gives\n  " + rej + "\n  old is\n  " + old;
        if (partNames(x.file).isEmpty()) return {};
        for (int way = 0; way < 4; ++way) { // the product resolves its own redline: everything at once, and one by one in another order
            AiWordReviewRequest q;
            q.sourcePath = x.file;
            q.outputPath = x.file + QString("_%1.docx").arg(way);
            QStringList ids = way < 2 ? QStringList{"*"} : x.r.createdRevisionIds;
            if (way == 3) std::reverse(ids.begin(), ids.end());
            const bool accept = way % 2 == 0;
            for (const QString &id : ids) { AiWordReviewOp o; o.kind = accept ? AiWordReviewOp::Kind::AcceptRevision : AiWordReviewOp::Kind::RejectRevision; o.revisionId = id; q.ops << o; }
            AiWordReviewResult r;
            if (!AiWordReviewEngine::applyReviewOps(q, r)) return "the product cannot resolve its redline: " + r.error;
            const QString got = lines(q.outputPath, AsIs, true).join("¦");
            if (got != (accept ? neu : old)) return QString("product, way %1, gives\n  ").arg(way) + got + "\n  expected\n  " + (accept ? neu : old);
            if (lines(q.outputPath, Rejected, true).join("¦") != got) return QString("product, way %1, leaves revisions").arg(way);
            const QString w = damage(q.outputPath);
            if (!w.isEmpty()) return "after resolving: " + w;
        }
        return {};
    }
    J merge(const QStringList &files, QString *out, const J &secondOptions = {})
    {
        A s;
        for (int i = 0; i < files.size(); ++i) { J o{{"file_path", files.at(i)}}; if (i) for (auto it = secondOptions.begin(); it != secondOptions.end(); ++it) o.insert(it.key(), it.value()); s.append(o); }
        *out = path();
        return AiWordProEngine::mergeWordDocuments({{"sources", s}, {"output_path", *out}});
    }
    QString fullDoc(const QString &k, int sz)
    {
        Extra x;
        x.parts << Part{"styles.xml", root("styles", QString("<w:docDefaults><w:rPrDefault><w:rPr><w:sz w:val=\"%1\"/></w:rPr></w:rPrDefault></w:docDefaults><w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style><w:style w:type=\"paragraph\" w:styleId=\"L\"><w:name w:val=\"L\"/><w:pPr><w:numPr><w:numId w:val=\"1\"/></w:numPr></w:pPr><w:rPr><w:sz w:val=\"%1\"/></w:rPr></w:style>").arg(sz)), "styles"}
                << numbering(lvl(0, k + "%1")) << notes("сноска " + k, "footnote", 1) << notes("концевая " + k, "endnote", 1)
                << Part{"comments.xml", root("comments", "<w:comment w:id=\"0\" w:author=\"И\">" + PT("комм " + k) + "</w:comment>"), "comments"}
                << header(P(R("шапка " + k) + pic(9, "rId1"))) << Part{"media/image1.png", "PNG" + k, ""}
                << Part{"_rels/header1.xml.rels", "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" + kRelT + "image\" Target=\"media/image1.png\"/></Relationships>", ""};
        x.rels << Rel{"rId5", "image", "media/image1.png"} << Rel{"rId8", "header", "header1.xml"};
        x.sect = "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rId8\"/><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>";
        return doc(PT("Глава " + k) + PT("список стиля " + k, "<w:pStyle w:val=\"L\"/>") + PT("пункт " + k, numPr(0)) +
                       P(R("сн") + fnRef(1) + "<w:r><w:endnoteReference w:id=\"1\"/></w:r>") +
                       P("<w:commentRangeStart w:id=\"0\"/>" + R("ком") + "<w:commentRangeEnd w:id=\"0\"/><w:r><w:commentReference w:id=\"0\"/></w:r>") +
                       P("<w:bookmarkStart w:id=\"0\" w:name=\"tab1\"/>" + R("таблица " + k) + "<w:bookmarkEnd w:id=\"0\"/>") + P(field("REF tab1 \\h", "см. " + k)) + P(pic(9, "rId5")), x);
    }

private slots:
    void initTestCase() { QVERIFY(m_dir.isValid()); }
    // reading
    void readDeliversText_data();
    void readDeliversText();
    void readKeepsPowersApartFromDigits();
    void readShowsFractionAsDivision();
    void readShowsDisplayedNumbering();
    void readMarksMergedCells();
    void readDeliversTableRowsInsideContentControls();
    void readDeliversCommentTextAndHeaderWithAnyName();
    void readMarksHiddenTextLinksAndFootnotePlaces();
    void readMentionsEmbeddedDocument();
    // editing
    void editReplaces_data();
    void editReplaces();
    void editNeverWritesInvalidXml();
    void editWorksWhenMainPartHasAnotherName();
    void editCountsTextBoxOnce();
    void editRefreshesOnlyTheNamedProperty();
    void trackedReplacementIsReversible_data();
    void trackedReplacementIsReversible();
    void reviewReplacementReachesHeader();
    void rowOperationsUseOriginalIndices();
    void rowOperationsReportWhatWasNotDone();
    void deletingFirstRowOfVerticalMergeKeepsItValid();
    void cellEditCountsRowsInsideContentControls();
    void elementIndicesAgreeWithInspect();
    void addingCommentKeepsOldComments();
    void editLeavesOtherPartsUntouched();
    // redline
    void editReportsTextThatWasNotFound();
    void readShowsNumberFormats();
    void readShowsFormulas_data();
    void readShowsFormulas();
    void compareSeesNotesAndPictures();
    void editRandomDocuments_data();
    void editRandomDocuments();
    void editRandomTables_data();
    void editRandomTables();
    void redlineAcceptIsNewRejectIsOld_data();
    void redlineAcceptIsNewRejectIsOld();
    void redlineRandomDocuments_data();
    void redlineRandomDocuments();
    void redlineNeverCallsDifferentDocumentsIdentical_data();
    void redlineNeverCallsDifferentDocumentsIdentical();
    void compareSeesPowersAndSmartTags();
    // review operations
    void resolvingParagraphMarkRemovesParagraph();
    void reviewUsesBlockPathAndRefusesAmbiguousTarget();
    void reviewKeepsBreaksAndNotes();
    void reviewReportsUnknownOperationAndMissingRevision();
    // merging
    void mergeKeepsEveryPartOfBothDocuments();
    void mergeKeepsEndnotesAndBookmarks();
    void mergeWithChartKeepsNotesOrRefuses();
    void mergeHonoursPageBreakOption();
    void mergeCopiesChartWithItsWorkbook();
    void mergeKeepsLookOfUnstyledText();
    // generated documents
    void stampColumnsFollowStandard();
    void stampPageAndRows();
    void iulLeavesUnknownFactsEmpty();
    void iulChecksums();
    void expertiseWarnsAboutMissingAnswer();
};

// ===================== reading =====================
void TstAuditWord::readDeliversText_data()
{
    QTest::addColumn<QString>("body");
    QTest::addColumn<QString>("expected");
    QTest::newRow("plain") << PT("обычный") << "обычный";
    QTest::newRow("text box") << P(shape("В НАДПИСИ")) << "В НАДПИСИ";
    QTest::newRow("moved here") << P(rev("moveTo", 6, R("перенесено"))) << "перенесено";
    QTest::newRow("smart tag") << P("<w:smartTag w:uri=\"x\" w:element=\"y\">" + R("смарттег") + "</w:smartTag>") << "смарттег";
    QTest::newRow("inline customXml") << P("<w:customXml w:element=\"y\">" + R("кастом") + "</w:customXml>") << "кастом";
    QTest::newRow("block customXml") << "<w:customXml w:element=\"y\">" + PT("блок") + "</w:customXml>" << "блок";
    QTest::newRow("ruby base") << P("<w:r><w:ruby><w:rubyPr/><w:rt>" + R("x") + "</w:rt><w:rubyBase>" + R("база") + "</w:rubyBase></w:ruby></w:r>") << "база";
    QTest::newRow("symbol alpha") << P("<w:r><w:sym w:font=\"Symbol\" w:char=\"F061\"/></w:r>" + R("=30")) << "α=30";
    QTest::newRow("symbol diameter") << P("<w:r><w:sym w:font=\"Symbol\" w:char=\"F0C6\"/></w:r>" + R("20")) << "20";
    QTest::newRow("field result") << P(R("см. ") + field("REF x", "рис. 5")) << "см. рис. 5";
    QTest::newRow("nested table") << T({TR({TC(T({row({"влож1", "влож2"})}) + "<w:p/>"), TC("z")})}) << "влож2";
    QTest::newRow("inserted") << P(rev("ins", 1, R("вставка"))) << "вставка";
}
void TstAuditWord::readDeliversText()
{
    QFETCH(QString, body);
    QFETCH(QString, expected);
    const J r = read(body);
    QVERIFY(ok(r));
    HAS(text(r), expected);
}
void TstAuditWord::readKeepsPowersApartFromDigits()
{
    // 10 with a superscript 5 is 100000, not 105 (ECMA-376 17.3.2.42 vertAlign)
    const QString t = text(read(P(R("p=10") + sup("5") + R(" Па, R") + R("y", "<w:vertAlign w:val=\"subscript\"/>"))));
    HASNOT(t, "105");
    HASNOT(t, "Ry");
}
void TstAuditWord::readShowsFractionAsDivision()
{
    auto mr = [](const QString &t) { return "<m:r><m:t>" + t + "</m:t></m:r>"; };
    const QString t = text(read(P("<m:oMath>" + mr("M=") + "<m:f><m:num>" + mr("q") + "</m:num><m:den>" + mr("8") + "</m:den></m:f><m:sSup><m:e>" + mr("l") + "</m:e><m:sup>" + mr("2") + "</m:sup></m:sSup></m:oMath>")));
    HASNOT(t, "q8l2");
    HAS(t, "/");
    HAS(t, "^");
}
void TstAuditWord::readShowsDisplayedNumbering()
{
    Extra x;
    x.parts << numbering(lvl(0, "%1.") + lvl(1, "%1.%2") + lvl(2, "%1.%2.%3"));
    const QString t = text(read(PT("Раздел", numPr(0)) + PT("Подраздел", numPr(1)) + PT("Второй", numPr(1)) + PT("Пункт", numPr(2)) + PT("Другой", numPr(0)) + PT("Новый", numPr(1)), x));
    for (const char *s : {"\"1.1\"", "\"1.2\"", "\"1.2.1\"", "\"2.1\""}) HAS(t, QString::fromLatin1(s));
}
void TstAuditWord::readMarksMergedCells()
{
    const J r = read(T({row({"A", "B", "C"}), TR({TC("шир", "<w:gridSpan w:val=\"2\"/>"), TC("c2")}), TR({TC("в", "<w:vMerge w:val=\"restart\"/>"), TC("b3"), TC("c3")}), TR({TC("", "<w:vMerge/>"), TC("b4"), TC("c4")})}, 3));
    const A blocks = res(r).value("ordered_blocks").toArray();
    const A merged = blocks.first().toObject().value("merged_cells").toArray();
    QCOMPARE(merged.size(), 2); // one wide and one tall cell; columns are counted on the table grid
    const J wide = merged.at(0).toObject(), tall = merged.at(1).toObject();
    QCOMPARE(wide.value("row").toInt(), 1); QCOMPARE(wide.value("grid_col").toInt(), 0); QCOMPARE(wide.value("col_span").toInt(), 2);
    QCOMPARE(tall.value("row").toInt(), 2); QCOMPARE(tall.value("row_span").toInt(), 2);
}
void TstAuditWord::readDeliversTableRowsInsideContentControls()
{
    const QString t = text(read(T({sdt(row({"строка в SDT", "2"})), TR({TC("обычная"), sdt(TC("ячейка SDT"))})})));
    HAS(t, "строка в SDT");
    HAS(t, "ячейка SDT");
}
void TstAuditWord::readDeliversCommentTextAndHeaderWithAnyName()
{
    Extra x;
    x.parts << Part{"comments.xml", root("comments", "<w:comment w:id=\"0\" w:author=\"Иванов\">" + PT("Уточнить класс") + "</w:comment>"), "comments"}
            << header(PT("ИНОЕ ИМЯ"), "topper.xml") << header(PT("ОБЫЧНОЕ"));
    const QString t = text(read(P("<w:commentRangeStart w:id=\"0\"/>" + R("бетон") + "<w:commentRangeEnd w:id=\"0\"/><w:r><w:commentReference w:id=\"0\"/></w:r>"), x));
    HAS(t, "Уточнить класс");
    HAS(t, "ОБЫЧНОЕ");
    HAS(t, "ИНОЕ ИМЯ");
}
void TstAuditWord::readMarksHiddenTextLinksAndFootnotePlaces()
{
    Extra x;
    x.parts << notes("сноска");
    x.rels << Rel{"rId7", "hyperlink", "https://example.org/a", true};
    const J r = read(P(R("скрыто", "<w:vanish/>") + R("видимо") + fnRef(2)) + P("<w:hyperlink r:id=\"rId7\">" + R("ссылка") + "</w:hyperlink>"), x);
    const QString t = text(r);
    HAS(t, "https://example.org/a");
    HAS(t, "сноска");
    QVERIFY2(t.contains("скрыт") && t.contains("hidden"), "hidden text must be marked");
    HAS(res(r).value("paragraphs").toArray().at(0).toString(), "видимо[сноска 1]"); // Word shows the first note as 1, whatever its id is
    QCOMPARE(res(r).value("footnotes").toArray().at(0).toObject().value("number").toInt(), 1);
}
void TstAuditWord::readMentionsEmbeddedDocument()
{
    Extra x;
    x.parts << Part{"afchunk.xml", "<x/>", ""};
    x.rels << Rel{"rId50", "aFChunk", "afchunk.xml"};
    HAS(text(read(PT("a") + "<w:altChunk r:id=\"rId50\"/>", x)), "alt_chunk");
}

// ===================== editing =====================
void TstAuditWord::editReplaces_data()
{
    QTest::addColumn<QString>("body");
    QTest::addColumn<QJsonObject>("map");
    QTest::addColumn<QString>("expected");
    QTest::addColumn<int>("count");
    const J b25{{"B25", "B30"}};
    QTest::newRow("split over runs") << P(R("Бетон B") + R("25") + R(" F100")) << b25 << "Бетон B30 F100" << 1;
    QTest::newRow("longest key first") << P(R("Насос К") + R("-100 и Насос")) << J{{"Насос", "Помпа"}, {"Насос К-100", "Агрегат"}} << "Агрегат и Помпа" << 2;
    QTest::newRow("whole and split") << P(R("B25 и B") + R("25")) << b25 << "B30 и B30" << 2;
    QTest::newRow("tab is not nothing") << P("<w:r><w:t>1</w:t><w:tab/><w:t>2</w:t></w:r>") << J{{"12", "99"}} << "1\t2" << 0;
    QTest::newRow("break is not nothing") << P("<w:r><w:t>1</w:t><w:br/><w:t>2</w:t></w:r>") << J{{"12", "99"}} << "1\n2" << 0;
    QTest::newRow("new line") << P(R("X")) << J{{"X", "a\nb"}} << "a\nb" << 1;
    QTest::newRow("inside insertion") << P(rev("ins", 3, R("B25"))) << b25 << "B30" << 1;
    QTest::newRow("smart tag") << P("<w:smartTag w:uri=\"x\" w:element=\"y\">" + R("B25") + "</w:smartTag>") << b25 << "B30" << 1;
    QTest::newRow("content control") << sdt(P(R("B2") + sdt(R("5")))) << b25 << "B30" << 1;
    QTest::newRow("hyperlink") << P("<w:hyperlink w:anchor=\"q\">" + R("B25") + "</w:hyperlink>") << b25 << "[link q:B30]" << 1;
    QTest::newRow("table cell") << T({row({"B25", "x"}), TR({TC(PT("B25") + PT("B25")), TC("y")})}) << b25 << "{B30|x;B30/B30|y}" << 3;
    QTest::newRow("no second pass") << PT("a b") << J{{"a", "b"}, {"b", "c"}} << "b c" << 2;
    QTest::newRow("format kept") << P(R("B", "<w:b/>") + R("25 F")) << b25 << "B30 F" << 1;
}
void TstAuditWord::editReplaces()
{
    QFETCH(QString, body);
    QFETCH(QJsonObject, map);
    QFETCH(QString, expected);
    QFETCH(int, count);
    const Out o = edit(body, {{"replacements", map}});
    if (count == 0) {
        if (ok(o.r) && QFile::exists(o.file)) SAME(joined(o.file), expected);
        return;
    }
    QVERIFY2(ok(o.r), qPrintable(text(o.r)));
    SAME(joined(o.file), expected);
    QCOMPARE(res(o.r).value("replacements_applied").toInt(), count);
    SOUND(o.file);
}
void TstAuditWord::editNeverWritesInvalidXml()
{
    // U+0001 is not a Char of XML 1.0
    const Out o = edit(PT("X"), {{"replacements", J{{"X", QString("a") + QChar(1) + "b"}}}});
    if (ok(o.r)) SOUND(o.file);
}
void TstAuditWord::editWorksWhenMainPartHasAnotherName()
{
    Extra x;
    x.main = "word/document2.xml"; // Word for the web writes this name; the part is found through _rels/.rels
    const Out o = edit(PT("B25"), {{"replacements", J{{"B25", "B30"}}}}, x);
    QVERIFY2(ok(o.r), qPrintable(text(o.r)));
    SAME(joined(o.file, AsIs, "word/document2.xml"), "B30");
}
void TstAuditWord::editCountsTextBoxOnce()
{
    const Out o = edit(P(shape("B25")), {{"replacements", J{{"B25", "B30"}}}});
    QVERIFY(ok(o.r));
    QCOMPARE(QString::fromUtf8(part(o.file, "word/document.xml")).count("B30"), 2); // Choice and Fallback
    QCOMPARE(res(o.r).value("replacements_applied").toInt(), 1);
}
void TstAuditWord::editRefreshesOnlyTheNamedProperty()
{
    const Out o = edit(P(field("DOCPROPERTY Шифр", "100")) + P(field("DOCPROPERTY \"ШифрТома\" \\* MERGEFORMAT", "7")) + P("<w:fldSimple w:instr=\" DOCPROPERTY ШифрТома \">" + R("8") + "</w:fldSimple>") + P("<w:fldSimple w:instr=\" DOCPROPERTY Шифр \">" + R("9") + "</w:fldSimple>"),
                       {{"doc_properties", J{{"Шифр", "200"}}}});
    QVERIFY(ok(o.r));
    SAME(joined(o.file), "200¦7¦8¦200");
    SOUND(o.file);
}
void TstAuditWord::trackedReplacementIsReversible_data()
{
    QTest::addColumn<QString>("body");
    QTest::newRow("split") << P(R("Бетон B") + R("25", "<w:b/>") + R(" F100"));
    QTest::newRow("run with break") << P("<w:r><w:t>B25</w:t><w:br/><w:t>след</w:t></w:r>");
    QTest::newRow("run with tab and note") << P("<w:r><w:tab/><w:t>B25</w:t><w:tab/></w:r>" + R("a"));
    QTest::newRow("hyperlink") << P("<w:hyperlink w:anchor=\"q\">" + R("см. B25") + "</w:hyperlink>");
    QTest::newRow("content control") << P(sdt(R("B25")));
    QTest::newRow("twice in one run") << P(R("B25 и B25"));
}
void TstAuditWord::trackedReplacementIsReversible()
{
    QFETCH(QString, body);
    const Out o = edit(body, {{"replacements", J{{"B25", "B30"}}}, {"track_changes", true}});
    QVERIFY2(ok(o.r), qPrintable(text(o.r)));
    SAME(joined(o.file, Rejected), joined(o.src));
    SAME(joined(o.file, Accepted), joined(o.src).replace("B25", "B30"));
    SOUND(o.file);
}
void TstAuditWord::reviewReplacementReachesHeader()
{
    Extra x;
    x.parts << header(PT("шифр B25"));
    const Out o = edit(PT("x"), {{"replacements", J{{"B25", "B30"}}}}, x, true);
    QVERIFY2(ok(o.r), qPrintable(text(o.r)));
    SAME(joined(o.file, Accepted, "word/header1.xml"), "шифр B30");
    SAME(joined(o.file, Rejected, "word/header1.xml"), "шифр B25");
}
void TstAuditWord::rowOperationsUseOriginalIndices()
{
    const QString t = T({row({"r0", "v0"}), row({"r1", "v1"}), row({"r2", "v2"}), row({"r3", "v3"})});
    Out o = edit(t, {{"insert_table_rows", A{J{{"table_index", 0}, {"before_row", 1}, {"rows", A{QJsonValue(A{"new", "n"})}}}}}, {"delete_table_rows", A{J{{"table_index", 0}, {"rows", A{2}}}}}});
    QVERIFY(ok(o.r));
    SAME(joined(o.file), "{r0|v0;new|n;r1|v1;r3|v3}");
    o = edit(t, {{"insert_table_rows", A{J{{"table_index", 0}, {"before_row", 1}, {"rows", A{QJsonValue(A{"n1", "n"})}}}, J{{"table_index", 0}, {"before_row", 3}, {"rows", A{QJsonValue(A{"n3", "n"})}}}}}});
    SAME(joined(o.file), "{r0|v0;n1|n;r1|v1;r2|v2;n3|n;r3|v3}");
}
void TstAuditWord::rowOperationsReportWhatWasNotDone()
{
    const QString t = T({row({"r0", "v0"}), row({"r1", "v1"})}) + PT("q");
    const J keep{{"q", "w"}};
    const QList<QPair<QString, J>> cases{
        {"extra value", {{"insert_table_rows", A{J{{"table_index", 0}, {"before_row", 1}, {"rows", A{QJsonValue(A{"a", "b", "лишнее"})}}}}}}},
        {"no such table", {{"insert_table_rows", A{J{{"table_index", 5}, {"before_row", 1}, {"rows", A{QJsonValue(A{"a", "b"})}}}}}}},
        {"no such row", {{"delete_table_rows", A{J{{"table_index", 0}, {"rows", A{77}}}}}}},
        {"no such cell", {{"edit_table_cells", A{J{{"table_index", 0}, {"row", 0}, {"col", 9}, {"text", "z"}}}}}},
        {"no such element", {{"delete_elements", J{{"indices", A{99}}}}}},
        {"no such text", {{"delete_elements", J{{"matching_text", A{"нет такого"}}}}}}};
    for (const auto &c : cases) {
        J a = c.second;
        a.insert("replacements", keep);
        const Out o = edit(t, a);
        QVERIFY2(!ok(o.r) || !res(o.r).value("warnings").toArray().isEmpty(), qPrintable(c.first + ": " + text(o.r)));
    }
}
void TstAuditWord::deletingFirstRowOfVerticalMergeKeepsItValid()
{
    const Out o = edit(T({TR({TC("г1", "<w:vMerge w:val=\"restart\"/>"), TC("a")}), TR({TC("", "<w:vMerge/>"), TC("b")}), TR({TC("г2"), TC("c")})}), {{"delete_table_rows", A{J{{"table_index", 0}, {"rows", A{0}}}}}});
    QVERIFY(ok(o.r));
    SAME(joined(o.file), "{г1|b;г2|c}"); // the merged label belongs to both rows, the remaining one keeps it
    const Tree d = parse(part(o.file, "word/document.xml"));
    const auto first = all(all(d.get(), {"tr"}).front(), {"vMerge"});
    QVERIFY(first.empty() || first.front()->at.value("w:val") == "restart");
}
void TstAuditWord::cellEditCountsRowsInsideContentControls()
{
    const Out o = edit(T({sdt(row({"s0", "s1"})), row({"r1", "v1"})}), {{"edit_table_cells", A{J{{"table_index", 0}, {"row", 0}, {"col", 0}, {"text", "X"}}}}});
    QVERIFY(ok(o.r));
    SAME(joined(o.file), "{X|s1;r1|v1}");
}
void TstAuditWord::elementIndicesAgreeWithInspect()
{
    const QString body = PT("p0") + "<w:bookmarkStart w:id=\"1\" w:name=\"b\"/><w:bookmarkEnd w:id=\"1\"/>" + PT("p1") + PT("p2");
    const J ins = AiWordProEngine::inspectWordStructure({{"file_path", doc(body)}});
    const Out o = edit(body, {{"delete_elements", J{{"indices", A{1}}}}});
    QVERIFY2(ok(o.r) && ok(ins), qPrintable(text(ins)));
    SAME(joined(o.file), "p0¦p2");
    QCOMPARE(QString::fromUtf8(part(o.file, "word/document.xml")).count("bookmarkStart"), 1);
}
void TstAuditWord::addingCommentKeepsOldComments()
{
    Extra x;
    x.parts << Part{"comments.xml", root("comments", "<w:comment w:id=\"0\" w:author=\"И\">" + P(R("класс") + R(" ") + R("бетона")) + "</w:comment>"), "comments"};
    const Out o = edit(PT("Бетон") + PT("Бетон 2"), {{"comments", A{J{{"paragraph_match", "Бетон 2"}, {"text", "новый"}}}}}, x, true);
    QVERIFY(ok(o.r));
    const QStringList c = lines(o.file, AsIs, false, "word/comments.xml");
    QCOMPARE(c.size(), 2);
    SAME(c.first(), "0=класс бетона");
    SOUND(o.file);
}
void TstAuditWord::editLeavesOtherPartsUntouched()
{
    Extra x;
    x.parts << header(PT("шапка")) << notes("сноска") << Part{"theme/theme1.xml", "<a:theme xmlns:a=\"q\"><a:x>  </a:x></a:theme>", ""};
    const Out o = edit(PT("B25") + P(R("a") + R(" ") + R("b") + fnRef(2)), {{"replacements", J{{"B25", "B30"}}}}, x);
    QVERIFY(ok(o.r));
    SAME(joined(o.file), "B30¦a b[fn2]");
    for (const char *n : {"word/header1.xml", "word/footnotes.xml", "word/theme/theme1.xml"}) QCOMPARE(part(o.file, n), part(o.src, n));
}

void TstAuditWord::editReportsTextThatWasNotFound()
{
    for (const bool track : {false, true}) {
        const Out o = edit(PT("B25"), {{"replacements", J{{"B25", "B30"}, {"К-100", "К-200"}}}, {"track_changes", track}});
        QVERIFY(ok(o.r));
        HAS(text(o.r), "К-100");
    }
    const Out o = edit(PT("B25"), {{"replacements", J{{"B25", "B30"}}}});
    QVERIFY(!res(o.r).contains("warnings"));
}
void TstAuditWord::readShowsNumberFormats()
{
    // ECMA-376 17.9: levels restart after a higher one, letters of russianLower leave out "ё" and "й", a style brings its list
    Extra x;
    x.parts << Part{"numbering.xml", root("numbering", "<w:abstractNum w:abstractNumId=\"0\">" + lvl(0, "%1)", "russianLower", 9) + lvl(1, "%1%2-%3", "upperRoman") + lvl(2, "[%2.%3]", "decimalZero") + "</w:abstractNum>"
                    "<w:abstractNum w:abstractNumId=\"1\"><w:lvl w:ilvl=\"0\"><w:start w:val=\"4\"/><w:numFmt w:val=\"decimal\"/><w:pStyle w:val=\"H\"/><w:lvlText w:val=\"Раздел %1\"/></w:lvl></w:abstractNum>"
                    "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num><w:num w:numId=\"2\"><w:abstractNumId w:val=\"0\"/><w:lvlOverride w:ilvl=\"0\"><w:startOverride w:val=\"1\"/></w:lvlOverride></w:num><w:num w:numId=\"3\"><w:abstractNumId w:val=\"1\"/></w:num>"), "numbering"}
            << Part{"styles.xml", root("styles", "<w:style w:type=\"paragraph\" w:styleId=\"H\"><w:name w:val=\"H\"/><w:pPr><w:numPr><w:numId w:val=\"3\"/></w:numPr></w:pPr></w:style><w:style w:type=\"paragraph\" w:styleId=\"H2\"><w:name w:val=\"H2\"/><w:basedOn w:val=\"H\"/></w:style>"), "styles"};
    auto n = [](int l, int num) { return QString("<w:numPr><w:ilvl w:val=\"%1\"/><w:numId w:val=\"%2\"/></w:numPr>").arg(l).arg(num); };
    const QString body = PT("a", n(0, 1)) + PT("b", n(0, 1)) + PT("c", n(1, 1)) + PT("d", n(1, 1)) + PT("e", n(2, 1)) + PT("f", n(0, 2)) + PT("g", n(1, 2)) + PT("h", "<w:pStyle w:val=\"H\"/>") + PT("i", "<w:pStyle w:val=\"H2\"/>") + PT("j", "<w:pStyle w:val=\"H\"/><w:numPr><w:numId w:val=\"0\"/></w:numPr>") + T({TR({TC(PT("", n(0, 3))), TC("насос")})});
    QStringList got;
    const J r = read(body, x);
    for (const auto &b : res(r).value("ordered_blocks").toArray()) got << b.toObject().value("number").toString();
    SAME(got.mid(0, 10).join("|"), "и)|к)|кI-01|кII-01|[II.01]|а)|аI-01|Раздел 4|Раздел 5|");
    HAS(text(r), "Раздел 6"); // a numbered cell without text of its own
}
void TstAuditWord::readShowsFormulas_data()
{
    QTest::addColumn<QString>("math");
    QTest::addColumn<QString>("expected");
    auto r = [](const QString &t) { return "<m:r><m:t>" + t + "</m:t></m:r>"; };
    auto e = [](const char *tag, const QString &in) { return QString("<m:%1>%2</m:%1>").arg(QLatin1String(tag), in); };
    QTest::newRow("fraction") << r("σ=") + e("f", e("num", r("N+1")) + e("den", r("2A"))) << "σ=(N+1)/(2A)";
    QTest::newRow("fraction inside a fraction") << e("f", e("num", r("a")) + e("den", e("f", e("num", r("b")) + e("den", r("c"))))) << "a/(b/c)";
    QTest::newRow("power of a sum") << e("sSup", e("e", r("a+b")) + e("sup", r("2"))) << "(a+b)^2";
    QTest::newRow("indices") << e("sSubSup", e("e", r("R")) + e("sub", r("bt")) + e("sup", r("n"))) << "R_{bt}^n";
    QTest::newRow("root") << e("rad", e("radPr", "<m:degHide m:val=\"1\"/>") + e("deg", {}) + e("e", r("x+1"))) << "√(x+1)";
    QTest::newRow("cube root") << e("rad", e("deg", r("3")) + e("e", r("x"))) << "корень степени 3 из (x)";
    QTest::newRow("sum") << e("nary", e("naryPr", "<m:chr m:val=\"∑\"/>") + e("sub", r("i=1")) + e("sup", r("n")) + e("e", r("x"))) << "∑_{i=1}^n x";
    QTest::newRow("brackets") << e("d", e("dPr", "<m:begChr m:val=\"[\"/><m:endChr m:val=\"]\"/>") + e("e", r("x"))) << "[x]";
    QTest::newRow("matrix") << e("m", e("mr", e("e", r("1")) + e("e", r("2"))) + e("mr", e("e", r("3")) + e("e", r("4")))) << "[1, 2; 3, 4]";
    QTest::newRow("function") << e("func", e("fName", r("sin")) + e("e", r("α"))) << "sin(α)";
}
void TstAuditWord::readShowsFormulas()
{
    QFETCH(QString, math);
    QFETCH(QString, expected);
    SAME(res(read(P("<m:oMath>" + math + "</m:oMath>"))).value("paragraphs").toArray().at(0).toString(), expected);
}
void TstAuditWord::compareSeesNotesAndPictures()
{
    auto cmp = [&](const Extra &a, const Extra &b, const QString &body) { return res(AiEngineeringTools::compareDocumentVersions({{"file_path_old", doc(body, a)}, {"file_path_new", doc(body, b)}})).value("identical"); };
    Extra a, b;
    a.parts << notes("100 кПа"); b.parts << notes("200 кПа");
    const QString n = P(R("a") + fnRef(2));
    QVERIFY(cmp(a, a, n).toBool());
    QVERIFY(!cmp(a, b, n).toBool(true));
    Extra p, q;
    for (Extra *x : {&p, &q}) x->rels << Rel{"rId9", "image", "media/image1.png"};
    p.parts << Part{"media/image1.png", "PNG1", ""}; q.parts << Part{"media/image1.png", "PNG2", ""};
    QVERIFY(!cmp(p, q, P(pic(1, "rId9"))+PT("a")).toBool(true));
}
void TstAuditWord::editRandomDocuments_data()
{
    QTest::addColumn<int>("seed");
    for (int i = 0; i < 150; ++i) QTest::addRow("%d", i) << i;
}
void TstAuditWord::editRandomDocuments()
{
    // the reference is a regular expression over the visible text of each paragraph: leftmost, then longest, each place once
    QFETCH(int, seed);
    QRandomGenerator g{quint32(seed * 6151 + 11)};
    const QStringList keys{"B2", "B25", "25 ", "а", "аб", "5\t1", "б\nа", "$1", "(", "1"}, values{"B30", "", "аа", "x\ny", "B25", "\t", "<&>"};
    QJsonObject map;
    for (int i = 0, n = g.bounded(1, 5); i < n; ++i) map.insert(keys.at(g.bounded(int(keys.size()))), values.at(g.bounded(int(values.size()))));
    QStringList alt = map.keys();
    std::sort(alt.begin(), alt.end(), [](const QString &a, const QString &b) { return a.size() > b.size(); });
    for (QString &a : alt) a = QRegularExpression::escape(a);
    const QRegularExpression re(alt.join('|'));
    const QString alphabet = "B25 аб1$(2";
    QString body;
    for (int p = 0, n = g.bounded(1, 5); p < n; ++p) {
        QString s;
        for (int r = 0, m = g.bounded(1, 7); r < m; ++r) {
            QString inner;
            for (int k = 0, q = g.bounded(1, 4); k < q; ++k) {
                QString t;
                for (int c = 0, len = g.bounded(1, 5); c < len; ++c) t += alphabet.at(g.bounded(int(alphabet.size())));
                const int kind = g.bounded(8);
                inner += kind == 0 ? QString("<w:tab/>") : kind == 1 ? QString("<w:br/>") : kind == 2 ? QString("<w:footnoteReference w:id=\"2\"/>") : "<w:t xml:space=\"preserve\">" + t + "</w:t>";
            }
            const QString run = QString("<w:r>") + (g.bounded(3) ? "" : "<w:rPr><w:b/></w:rPr>") + inner + "</w:r>";
            const int box = g.bounded(9);
            s += box == 0 ? sdt(run) : box == 1 ? "<w:smartTag w:uri=\"x\" w:element=\"y\">" + run + "</w:smartTag>" : box == 2 ? run + "<w:proofErr w:type=\"spellStart\"/>" : run;
        }
        body += g.bounded(4) ? P(s) : T({TR({TC(P(s)), TC(PT("B25"))})});
    }
    Extra x;
    x.parts << notes("N");
    int count = 0;
    auto replaced = [&](const QString &src) {
        QString out;
        qsizetype at = 0;
        for (auto it = re.globalMatch(src); it.hasNext();) { const auto m = it.next(); out += src.mid(at, m.capturedStart() - at) + map.value(m.captured()).toString(); at = m.capturedEnd(); if (map.value(m.captured()).toString() != m.captured()) ++count; }
        return out + src.mid(at);
    };
    const QString plain = joined(doc(body, x));
    QString want; // table signs of the oracle stand between texts and are never part of a key
    want = replaced(plain);
    const int hits = count;
    for (const bool track : {false, true}) {
        const Out o = edit(body, {{"replacements", map}, {"track_changes", track}}, x);
        QVERIFY2(ok(o.r), qPrintable(text(o.r)));
        if (hits == 0) continue;
        SAME(joined(o.file, Accepted), want);
        if (track) SAME(lines(o.file, Rejected, true).join("¦"), lines(o.src, AsIs, true).join("¦"));
        QCOMPARE(res(o.r).value(track ? "tracked_changes_applied" : "replacements_applied").toInt(), hits);
        SOUND(o.file);
    }
}
void TstAuditWord::editRandomTables_data()
{
    QTest::addColumn<int>("seed");
    for (int i = 0; i < 100; ++i) QTest::addRow("%d", i) << i;
}
void TstAuditWord::editRandomTables()
{
    // every number in one call means the table as it was before the call
    QFETCH(int, seed);
    QRandomGenerator g{quint32(seed * 3571 + 5)};
    const int n = g.bounded(3, 8);
    QStringList rows;
    QList<QStringList> model;
    for (int r = 0; r < n; ++r) { const QStringList v{QString("a%1").arg(r), QString("b%1").arg(r)}; model << v; rows << (g.bounded(5) ? row({v[0], v[1]}) : sdt(row({v[0], v[1]}))); }
    J ops;
    A cells, inserts, dels;
    QMap<int, QList<QStringList>> before;
    for (int i = 0, k = g.bounded(1, 4); i < k; ++i) {
        const int r = g.bounded(n), c = g.bounded(2);
        const QString v = QString("c%1").arg(i);
        cells << J{{"table_index", 1}, {"row", r}, {"col", c}, {"text", v}};
        model[r][c] = v;
    }
    for (int i = 0, k = g.bounded(1, 3); i < k; ++i) {
        const int r = g.bounded(n);
        const QStringList v{QString("n%1").arg(i), "x\ny"};
        inserts << J{{"table_index", 1}, {"before_row", r}, {"rows", A{QJsonValue(A{v[0], v[1]})}}};
        before[r] << QStringList{v[0], "x/y"};
    }
    QSet<int> gone;
    for (int i = 0, k = g.bounded(1, 3); i < k; ++i) { const int r = g.bounded(n); if (!gone.contains(r) && gone.size() < n - 1) { gone << r; dels << r; } }
    QStringList want;
    for (int r = 0; r < n; ++r) {
        for (const QStringList &v : before.value(r)) want << v.join('|');
        if (!gone.contains(r)) want << model[r].join('|');
    }
    const Out o = edit(T({row({"0"})}) + PT("м") + T(rows), {{"edit_table_cells", cells}, {"insert_table_rows", inserts}, {"delete_table_rows", A{J{{"table_index", 1}, {"rows", dels}}}}});
    QVERIFY2(ok(o.r), qPrintable(text(o.r)));
    SAME(joined(o.file), "{0}¦м¦{" + want.join(";") + "}");
    SOUND(o.file);
}

// ===================== redline =====================
void TstAuditWord::redlineAcceptIsNewRejectIsOld_data()
{
    QTest::addColumn<QString>("a");
    QTest::addColumn<QString>("b");
    const QString p1 = PT("Альфа"), p2 = PT("Бета раз два"), p3 = PT("Гамма"), p4 = PT("Дельта");
    QTest::newRow("word changed") << p1 + p2 + p3 << p1 + PT("Бета раз три") + p3;
    QTest::newRow("paragraph deleted") << p1 + p2 + p3 << p1 + p3;
    QTest::newRow("paragraphs inserted") << p1 + p3 << p1 + p2 + PT("Вторая вставка") + p3;
    QTest::newRow("last paragraph deleted") << p1 + p2 << p1;
    QTest::newRow("last paragraph inserted") << p1 << p1 + p2;
    QTest::newRow("moved") << p1 + p2 + p3 + p4 << p2 + p3 + p1 + p4;
    QTest::newRow("moved and new") << p1 + p2 + p3 << PT("новое") + p3 + p2;
    QTest::newRow("picture in changed paragraph") << P(R("Рис ") + pic(1) + R("до")) << P(R("Рис ") + pic(1) + R("после"));
    QTest::newRow("bold start kept") << P(R("Ж ", "<w:b/>") + R("обычный")) << P(R("Ж ", "<w:b/>") + R("обычный дополнен"));
    QTest::newRow("bold added") << PT("Важно") << P(R("Важно", "<w:b/>"));
    QTest::newRow("power") << P(R("10") + sup("5")) << P(R("10") + sup("6"));
    QTest::newRow("tabs") << P(R("a") + "<w:r><w:tab/></w:r>" + R("b")) << P(R("a") + "<w:r><w:tab/></w:r>" + R("c"));
    QTest::newRow("hyperlink kept") << P(R("см. ") + "<w:hyperlink w:anchor=\"z\">" + R("рис 1") + "</w:hyperlink>") << P(R("смотри ") + "<w:hyperlink w:anchor=\"z\">" + R("рис 1") + "</w:hyperlink>");
    QTest::newRow("cell") << T({row({"Насос", "5"})}) << T({row({"Насос", "6"})});
    QTest::newRow("cell with two paragraphs") << T({TR({TC(PT("стр1") + PT("стр2")), TC("5")})}) << T({TR({TC(PT("стр1") + PT("стр3")), TC("5")})});
    QTest::newRow("cell paragraph added") << T({row({"a", "5"})}) << T({TR({TC(PT("a") + PT("b")), TC("5")})});
    QTest::newRow("row inserted") << T({row({"Насос", "5"}), row({"Кран", "7"})}) << T({row({"Насос", "5"}), row({"Клапан", "1"}), row({"Кран", "7"})});
    QTest::newRow("row deleted") << T({row({"Насос", "5"}), row({"Клапан", "1"}), row({"Кран", "7"})}) << T({row({"Насос", "5"}), row({"Кран", "7"})});
    QTest::newRow("wide cell") << T({TR({TC("Насос", "<w:gridSpan w:val=\"2\"/>")}), row({"a", "5"})}) << T({TR({TC("Насос", "<w:gridSpan w:val=\"2\"/>")}), row({"a", "6"})});
    QTest::newRow("table inserted") << p1 + p3 << p1 + T({row({"a", "b"})}) + p3;
    QTest::newRow("table deleted") << p1 + T({row({"a", "b"})}) + p3 << p1 + p3;
    QTest::newRow("block content control") << sdt(PT("100 кПа")) + p3 << sdt(PT("200 кПа")) + p3;
    QTest::newRow("inline content control") << P(R("q=") + sdt(R("100"))) << P(R("q=") + sdt(R("200")));
    QTest::newRow("simple field") << P("<w:fldSimple w:instr=\"X\">" + R("100") + "</w:fldSimple>") << P("<w:fldSimple w:instr=\"X\">" + R("200") + "</w:fldSimple>");
    QTest::newRow("nested table") << T({TR({TC(T({row({"1", "2"})}) + "<w:p/>"), TC("z")})}) << T({TR({TC(T({row({"1", "3"})}) + "<w:p/>"), TC("z")})});
    QTest::newRow("empty paragraph") << p1 + "<w:p/>" + p3 << p1 + p3;
}
void TstAuditWord::redlineAcceptIsNewRejectIsOld()
{
    QFETCH(QString, a);
    QFETCH(QString, b);
    const QString e = redlineError(red(a, b));
    QVERIFY2(e.isEmpty(), qPrintable(e));
}
void TstAuditWord::redlineRandomDocuments_data()
{
    QTest::addColumn<int>("seed");
    for (int i = 0; i < 200; ++i) QTest::addRow("%d", i) << i;
}
void TstAuditWord::redlineRandomDocuments()
{
    QFETCH(int, seed);
    QRandomGenerator g{quint32(seed * 7919 + 3)};
    const QStringList words{"бетон", "B25", "кПа", "5,5", "насос", "и", "по", "ГОСТ", "лист", "<", "№"};
    auto para = [&]() {
        QString s;
        for (int i = 0, n = g.bounded(1, 6); i < n; ++i) {
            QStringList w;
            for (int k = 0, m = g.bounded(1, 5); k < m; ++k) w << words.at(g.bounded(int(words.size())));
            const int f = g.bounded(10);
            s += f == 8 ? "<w:hyperlink w:anchor=\"z\">" + R(w.join(' ') + " ") + "</w:hyperlink>" : f == 9 ? field("REF q", w.join(' ')) : f == 0 ? R(w.join(' ') + " ", "<w:b/>") : f == 1 ? sup("2") : f == 2 ? pic(1) : f == 3 ? QString("<w:r><w:tab/></w:r>") : R(w.join(' ') + " ");
        }
        return s;
    };
    auto whole = [&]() { const int k = g.bounded(8); return k == 0 ? QString("<w:p/>") : k == 1 ? P(para(), "<w:jc w:val=\"center\"/>") : P(para()); };
    using Block = QStringList; // one item: a paragraph; more: table rows
    auto table = [&]() { Block b{"T"}; for (int i = 0, n = g.bounded(1, 4); i < n; ++i) b << TR({TC(P(para())), TC(g.bounded(4) ? P(para()) : P(para()) + P(para()))}); return b; };
    QList<Block> v;
    for (int i = 0, n = g.bounded(2, 9); i < n; ++i) v << (g.bounded(4) ? Block{whole()} : table());
    const bool fixedEnd = g.bounded(2);
    auto make = [&](const QList<Block> &l) { QString s; for (const Block &b : l) s += b.size() == 1 ? b.first() : T(b.mid(1)); return s + (fixedEnd || l.isEmpty() || l.last().size() > 1 ? PT("конец") : QString()); };
    const QString before = make(v);
    for (int i = 0, n = g.bounded(1, 5); i < n; ++i) {
        if (v.isEmpty()) break;
        const int at = g.bounded(int(v.size()));
        switch (g.bounded(5)) {
        case 0: v.removeAt(at); break;
        case 1: v.insert(at, g.bounded(3) ? Block{whole()} : table()); break;
        case 2: v.move(at, g.bounded(int(v.size()))); break;
        case 3: if (v[at].size() > 2) v[at].removeAt(g.bounded(1, int(v[at].size()))); else if (v[at].size() == 1) v[at][0] = v[at][0].replace("</w:p>", para() + "</w:p>"); break;
        default: if (v[at].size() == 1) v[at][0] = whole(); else v[at].insert(g.bounded(1, int(v[at].size()) + 1), TR({TC(P(para())), TC(P(para()))})); break;
        }
    }
    const Red x = red(before, make(v));
    const QString e = redlineError(x);
    QVERIFY2(e.isEmpty(), qPrintable(e));
    if (lines(x.o, AsIs, true) != lines(x.n, AsIs, true)) QVERIFY(!x.r.diffReport.identical);
}
void TstAuditWord::redlineNeverCallsDifferentDocumentsIdentical_data()
{
    QTest::addColumn<QString>("a");
    QTest::addColumn<QString>("b");
    QTest::addColumn<QString>("partA");
    QTest::addColumn<QString>("partB");
    QTest::addColumn<QString>("kind");
    const QString x = PT("x"), n = P(R("a") + fnRef(2));
    auto symb = [](const char *c) { return P(QString("<w:r><w:sym w:font=\"Symbol\" w:char=\"%1\"/></w:r>").arg(QLatin1String(c)) + R("=1")); };
    QTest::newRow("header") << x << x << "Шифр 1" << "Шифр 2" << "header";
    QTest::newRow("footnote text") << n << n << "100 кПа" << "200 кПа" << "footnotes";
    QTest::newRow("power against digit") << P(R("10") + sup("5")) << PT("105") << "" << "" << "";
    QTest::newRow("symbol") << symb("F061") << symb("F062") << "" << "" << "";
    QTest::newRow("alignment") << PT("a") << PT("a", "<w:jc w:val=\"center\"/>") << "" << "" << "";
    QTest::newRow("text box") << P(shape("1")) << P(shape("2")) << "" << "" << "";
    QTest::newRow("bold") << PT("a") << P(R("a", "<w:b/>")) << "" << "" << "";
    QTest::newRow("equation") << P("<m:oMath><m:r><m:t>1</m:t></m:r></m:oMath>") << P("<m:oMath><m:r><m:t>2</m:t></m:r></m:oMath>") << "" << "" << "";
    QTest::newRow("same") << x << x << "" << "" << "";
}
void TstAuditWord::redlineNeverCallsDifferentDocumentsIdentical()
{
    QFETCH(QString, a);
    QFETCH(QString, b);
    QFETCH(QString, partA);
    QFETCH(QString, partB);
    QFETCH(QString, kind);
    Extra xa, xb;
    if (kind == "header") {
        xa.parts << header(PT(partA)); xb.parts << header(PT(partB));
        xa.rels << Rel{"rId8", "header", "header1.xml"};
        xa.sect = "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rId8\"/></w:sectPr>";
        xb.rels = xa.rels; xb.sect = xa.sect;
    }
    if (kind == "footnotes") { xa.parts << notes(partA); xb.parts << notes(partB); }
    const Red r = red(a, b, xa, xb);
    if (!r.r.ok) QSKIP("refused, not claimed identical");
    QCOMPARE(r.r.diffReport.identical, a == b && partA == partB);
    const QString inPart = kind == "header" ? "word/header1.xml" : kind == "footnotes" ? "word/footnotes.xml" : QString();
    if (inPart.isEmpty()) return;
    SAME(joined(r.file, Accepted, inPart), joined(r.n, AsIs, inPart));
    SAME(joined(r.file, Rejected, inPart), joined(r.o, AsIs, inPart));
}
void TstAuditWord::compareSeesPowersAndSmartTags()
{
    auto cmp = [&](const QString &a, const QString &b) { return AiEngineeringTools::compareDocumentVersions({{"file_path_old", doc(a)}, {"file_path_new", doc(b)}}); };
    auto smart = [](const QString &t) { return P("<w:smartTag w:uri=\"x\" w:element=\"y\">" + R(t) + "</w:smartTag>"); };
    HAS(text(cmp(PT("a"), PT("a"))), "\"identical\":true");
    HASNOT(text(cmp(PT("a"), PT("b"))), "\"identical\":true");
    HASNOT(text(cmp(P(R("10") + sup("5")), PT("105"))), "\"identical\":true");
    HASNOT(text(cmp(smart("B25"), smart("B30"))), "\"identical\":true");
}

// ===================== review operations =====================
void TstAuditWord::resolvingParagraphMarkRemovesParagraph()
{
    const QString ins = PT("A") + P(rev("ins", 2, R("новый")), "<w:rPr>" + rev("ins", 1, {}) + "</w:rPr>") + PT("C");
    Out o = ops(ins, A{J{{"kind", "reject_revision"}, {"revision_id", "1"}}, J{{"kind", "reject_revision"}, {"revision_id", "2"}}});
    if (ok(o.r)) SAME(joined(o.file), "A¦C");
    const QString del = PT("A") + P(rev("del", 2, "<w:r><w:delText>старый</w:delText></w:r>"), "<w:rPr>" + rev("del", 1, {}) + "</w:rPr>") + PT("C");
    o = ops(del, A{J{{"kind", "accept_revision"}, {"revision_id", "1"}}, J{{"kind", "accept_revision"}, {"revision_id", "2"}}});
    if (ok(o.r)) SAME(joined(o.file), "A¦C");
}
void TstAuditWord::reviewUsesBlockPathAndRefusesAmbiguousTarget()
{
    const J op{{"kind", "add_tracked_replacement"}, {"target_substring", "B25"}, {"replacement_text", "B30"}};
    J at = op;
    at.insert("block_path", "body/p[1]");
    Out o = ops(PT("B25") + PT("B25"), A{at});
    QVERIFY2(ok(o.r), qPrintable(text(o.r)));
    SAME(joined(o.file, Accepted), "B25¦B30");
    o = ops(PT("B25") + PT("B25"), A{op});
    QVERIFY2(!ok(o.r) || !res(o.r).value("warnings").toArray().isEmpty(), "an ambiguous target needs an error or a warning");
}
void TstAuditWord::reviewKeepsBreaksAndNotes()
{
    Extra x;
    x.parts << notes("сноска");
    const Out o = ops(P("<w:r><w:t>B25 и</w:t><w:br/><w:t>след</w:t><w:footnoteReference w:id=\"2\"/></w:r>"), A{J{{"kind", "add_tracked_replacement"}, {"target_substring", "B25"}, {"replacement_text", "B30"}}}, x);
    QVERIFY2(ok(o.r), qPrintable(text(o.r)));
    SAME(joined(o.file, Accepted), "B30 и\nслед[fn2]");
    SAME(joined(o.file, Rejected), joined(o.src));
}
void TstAuditWord::reviewReportsUnknownOperationAndMissingRevision()
{
    Out o = ops(PT("B25"), A{J{{"kind", "нет_такой"}}, J{{"kind", "add_tracked_replacement"}, {"target_substring", "B25"}, {"replacement_text", "B30"}}});
    QVERIFY2(!ok(o.r) || !res(o.r).value("warnings").toArray().isEmpty(), qPrintable(text(o.r)));
    o = ops(PT("B25"), A{J{{"kind", "accept_revision"}, {"revision_id", "77"}}});
    QVERIFY2(!ok(o.r) || !res(o.r).value("warnings").toArray().isEmpty(), qPrintable(text(o.r)));
}

// ===================== merging =====================
void TstAuditWord::mergeKeepsEveryPartOfBothDocuments()
{
    QString out;
    const J r = merge({fullDoc("A", 20), fullDoc("B", 28)}, &out);
    QVERIFY2(ok(r), qPrintable(text(r)));
    SOUND(out);
    const Tree d = parse(part(out, "word/document.xml"));
    auto noteOf = [&](const char *ref, const char *file) {
        const auto refs = all(d.get(), {ref});
        QStringList out2;
        const QStringList l = lines(out, AsIs, false, file);
        for (N *x : refs) for (const QString &s : l) if (s.startsWith(x->at.value("w:id") + "=")) out2 << s.section('=', 1);
        return out2.join(";");
    };
    SAME(noteOf("footnoteReference", "word/footnotes.xml"), "сноска A;сноска B");
    SAME(noteOf("endnoteReference", "word/endnotes.xml"), "концевая A;концевая B");
    SAME(noteOf("commentReference", "word/comments.xml"), "комм A;комм B");
    // numbering: the item of B must use the list of B
    const Tree num = parse(part(out, "word/numbering.xml"));
    auto listText = [&](const QString &numId) {
        QString abs;
        for (N *n : all(num.get(), {"num"})) if (n->at.value("w:numId") == numId) abs = n->kid("abstractNumId")->at.value("w:val");
        for (N *n : all(num.get(), {"abstractNum"})) if (n->at.value("w:abstractNumId") == abs) return all(n, {"lvlText"}).front()->at.value("w:val");
        return QString("none");
    };
    const Tree sty = parse(part(out, "word/styles.xml"));
    QStringList direct, viaStyle;
    for (N *p : all(d.get(), {"p"})) {
        const QString t = paraText(p, false);
        if (t.startsWith("пункт")) direct << listText(all(p, {"numId"}).front()->at.value("w:val"));
        if (t.startsWith("список")) for (N *s : all(sty.get(), {"style"})) if (s->at.value("w:styleId") == all(p, {"pStyle"}).front()->at.value("w:val")) viaStyle << listText(all(s, {"numId"}).front()->at.value("w:val"));
    }
    SAME(direct.join(";"), "A%1;B%1");
    SAME(viaStyle.join(";"), "A%1;B%1");
    // headers with pictures, each section with its own
    const auto sect = all(d.get(), {"sectPr"});
    QCOMPARE(int(sect.size()), 2);
    const Tree rels = parse(part(out, "word/_rels/document.xml.rels"));
    QStringList heads;
    for (N *s : sect) for (const auto &rel : rels->kids) if (s->kid("headerReference") && rel->at.value("Id") == s->kid("headerReference")->at.value("r:id")) {
        const QString h = rel->at.value("Target").section('/', -1);
        const Tree hr = parse(part(out, "word/_rels/" + h + ".rels"));
        QString img = "no picture";
        if (hr) for (const auto &q : hr->kids) img = QString::fromUtf8(part(out, "word/" + q->at.value("Target")));
        heads << joined(out, AsIs, "word/" + h) + img;
    }
    SAME(heads.join(";"), "шапка A[img]PNGA;шапка B[img]PNGB");
}
void TstAuditWord::mergeKeepsEndnotesAndBookmarks()
{
    auto one = [&](const QString &k) {
        Extra x;
        x.parts << notes("концевая " + k, "endnote", 1);
        return doc(P(R(k) + "<w:r><w:endnoteReference w:id=\"1\"/></w:r>") + P("<w:bookmarkStart w:id=\"0\" w:name=\"t\"/>" + R("цель " + k) + "<w:bookmarkEnd w:id=\"0\"/>") + P(field("REF t \\h", "цель " + k)) + P("<w:hyperlink w:anchor=\"t\">" + R("переход") + "</w:hyperlink>"), x);
    };
    QString out;
    const J r = merge({one("A"), one("B")}, &out);
    QVERIFY2(ok(r), qPrintable(text(r)));
    SOUND(out); // includes unique bookmark names
    const Tree d = parse(part(out, "word/document.xml"));
    const auto marks = all(d.get(), {"bookmarkStart"});
    const auto instr = all(d.get(), {"instrText"});
    const auto links = all(d.get(), {"hyperlink"});
    QCOMPARE(int(marks.size()), 2);
    for (size_t i = 0; i < 2; ++i) {
        HAS(instr[i]->content(), " " + marks[i]->at.value("w:name") + " ");
        SAME(links[i]->at.value("w:anchor"), marks[i]->at.value("w:name"));
    }
    HAS(joined(out, AsIs, "word/endnotes.xml"), "концевая A");
    HAS(joined(out, AsIs, "word/endnotes.xml"), "концевая B");
}
void TstAuditWord::mergeWithChartKeepsNotesOrRefuses()
{
    Extra a, b;
    a.parts << notes("из первого", "footnote", 1);
    b.parts << notes("из графика", "footnote", 1) << Part{"charts/chart1.xml", "<x/>", ""};
    b.rels << Rel{"rId9", "chart", "charts/chart1.xml"};
    QString out;
    const J r = merge({doc(P(R("a") + fnRef(1)), a), doc(P(R("b") + fnRef(1)), b)}, &out);
    if (!ok(r)) return; // an honest refusal is acceptable
    SOUND(out);
    const Tree d = parse(part(out, "word/document.xml"));
    const auto refs = all(d.get(), {"footnoteReference"});
    HAS(joined(out, AsIs, "word/footnotes.xml"), refs.back()->at.value("w:id") + "=из графика");
}
void TstAuditWord::mergeHonoursPageBreakOption()
{
    QString out;
    const J r = merge({doc(PT("a")), doc(PT("b"))}, &out, {{"page_break_before", false}});
    QVERIFY(ok(r));
    const Tree d = parse(part(out, "word/document.xml"));
    int breaks = 0;
    for (N *b : all(d.get(), {"br"})) breaks += b->at.value("w:type") == "page";
    for (N *p : all(d.get(), {"p"})) if (!all(p, {"sectPr"}).empty()) { const auto t = all(p, {"type"}); breaks += t.empty() || t.front()->at.value("w:val") != "continuous"; }
    const auto last = all(d->kid("body")->kid("sectPr"), {"type"});
    if (!all(d.get(), {"p"}).empty() && all(d.get(), {"sectPr"}).size() > 1) QVERIFY(!last.empty() && last.front()->at.value("w:val") == "continuous");
    else QCOMPARE(breaks, 0);
}

void TstAuditWord::mergeCopiesChartWithItsWorkbook()
{
    auto one = [&](const QString &k) {
        Extra x;
        x.parts << Part{"charts/chart1.xml", "<c:chart xmlns:c=\"q\" name=\"" + k + "\"/>", ""} << Part{"embeddings/book1.xlsx", "BOOK" + k, ""}
                << Part{"charts/_rels/chart1.xml.rels", "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"rId1\" Type=\"" + kRelT + "package\" Target=\"../embeddings/book1.xlsx\"/></Relationships>", ""};
        x.rels << Rel{"rId9", "chart", "charts/chart1.xml"};
        return doc(P(R(k) + "<w:r><w:drawing><wp:inline><wp:docPr id=\"1\" name=\"n\"/><a:graphic><a:graphicData uri=\"u\"><c:chart xmlns:c=\"q\" r:id=\"rId9\"/></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>"), x);
    };
    QString out;
    const J r = merge({one("A"), one("B")}, &out);
    QVERIFY2(ok(r), qPrintable(text(r)));
    SOUND(out);
    const Tree d = parse(part(out, "word/document.xml")), rels = parse(part(out, "word/_rels/document.xml.rels"));
    QStringList got;
    for (N *c : all(d.get(), {"chart"})) for (const auto &q : rels->kids) if (q->at.value("Id") == c->at.value("r:id")) {
        const QString t = "word/" + q->at.value("Target");
        const Tree cr = parse(part(out, t.section('/', 0, -2) + "/_rels/" + t.section('/', -1) + ".rels"));
        const QString book = QDir::cleanPath(t.section('/', 0, -2) + "/" + cr->kids.front()->at.value("Target"));
        got << parse(part(out, t))->at.value("name") + "=" + QString::fromUtf8(part(out, book)).section("BOOK", 1);
    }
    SAME(got.join(";"), "A=A;B=B");
}
void TstAuditWord::mergeKeepsLookOfUnstyledText()
{
    auto one = [&](const QString &k, const QString &rpr, const QString &ppr) {
        Extra x;
        x.parts << Part{"styles.xml", root("styles", "<w:docDefaults><w:rPrDefault><w:rPr>" + rpr + "</w:rPr></w:rPrDefault><w:pPrDefault><w:pPr>" + ppr + "</w:pPr></w:pPrDefault></w:docDefaults><w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"a\"><w:name w:val=\"Normal\"/></w:style><w:style w:type=\"paragraph\" w:styleId=\"1\"><w:name w:val=\"heading 1\"/><w:basedOn w:val=\"a\"/><w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr></w:style>"), "styles"};
        return doc(PT("текст " + k) + PT("глава " + k, "<w:pStyle w:val=\"1\"/>"), x);
    };
    const QString space = "<w:spacing w:after=\"160\"/>";
    QString out;
    QVERIFY(ok(merge({one("A", "<w:sz w:val=\"20\"/>", space), one("B", "<w:sz w:val=\"28\"/>", "")}, &out)));
    SOUND(out);
    const Tree d = parse(part(out, "word/document.xml")), st = parse(part(out, "word/styles.xml"));
    /// style chain, then the document defaults (ECMA-376 17.7.2)
    auto look = [&](N *p, const char *box, const char *tag, const char *attr) {
        const auto ps = all(p, {"pStyle"});
        QString id = ps.empty() ? QString() : ps.front()->at.value("w:val");
        for (int depth = 0; depth < 9; ++depth) {
            N *s = nullptr;
            for (N *x : all(st.get(), {"style"})) if (id.isEmpty() ? x->at.value("w:default") == "1" : x->at.value("w:styleId") == id) s = x;
            if (!s) break;
            if (N *b = s->kid(box)) if (N *v = b->kid(tag)) if (v->at.contains(attr)) return v->at.value(attr);
            if (!s->kid("basedOn")) break;
            id = s->kid("basedOn")->at.value("w:val");
        }
        for (N *x : all(st->kid("docDefaults"), {tag})) return x->at.value(attr);
        return QString();
    };
    QStringList got;
    for (N *p : all(d.get(), {"p"})) if (!paraText(p, false).isEmpty()) got << look(p, "rPr", "sz", "w:val") + "/" + look(p, "pPr", "spacing", "w:after");
    SAME(got.join(" "), "20/160 20/160 28/0 28/0");
    const J same = merge({one("A", "<w:sz w:val=\"20\"/>", space), one("B", "<w:sz w:val=\"20\"/>", space)}, &out);
    QCOMPARE(res(same).value("remapped_styles_count").toInt(), 0); // one template: the same styles serve both documents
    QCOMPARE(int(all(parse(part(out, "word/styles.xml")).get(), {"style"}).size()), 2);
}

// ===================== generated documents =====================
void TstAuditWord::stampColumnsFollowStandard()
{
    // GOST R 21.101-2020, forms 5 and 6: columns 14-19 are 10, 10, 10, 10, 15, 10 mm; the rest is 120 mm
    const QString f = path();
    const J r = AiCadOfficeEngine::buildGostDocx({{"output_path", f}, {"title", "ПЗ"}, {"code", "01-ПЗ"}, {"blocks", A{J{{"type", "paragraph"}, {"text", "a"}}}}});
    QVERIFY2(ok(r), qPrintable(text(r)));
    int stamps = 0;
    for (const QString &n : partNames(f)) {
        if (!n.startsWith("word/footer")) continue;
        const Tree t = parse(part(f, n));
        for (N *tbl : all(t.get(), {"tbl"})) {
            QList<int> w;
            for (N *g : all(tbl, {"gridCol"})) w << qRound(g->at.value("w:w").toDouble() / 56.693);
            if (w.size() < 7) continue;
            ++stamps;
            QCOMPARE(w.mid(0, 6), (QList<int>{10, 10, 10, 10, 15, 10}));
            int sum = 0;
            for (int x : w) sum += x;
            QCOMPARE(sum, 185);
        }
    }
    QVERIFY(stamps >= 2);
}
void TstAuditWord::stampPageAndRows()
{
    const QString f = path();
    QVERIFY(ok(AiCadOfficeEngine::buildGostDocx({{"output_path", f}, {"title", "ПЗ"}, {"code", "01-ПЗ"}, {"blocks", A{J{{"type", "paragraph"}, {"text", "Объём 3*4*5 = 60"}}}}})));
    SOUND(f);
    HAS(joined(f), "3*4*5 = 60");
    const Tree d = parse(part(f, "word/document.xml"));
    const N *pg = all(d.get(), {"pgSz"}).front();
    QCOMPARE(pg->at.value("w:w").toInt(), 11906); QCOMPARE(pg->at.value("w:h").toInt(), 16838); // A4
    QList<int> rows;
    for (const QString &n : partNames(f)) if (n.startsWith("word/footer")) { const Tree t = parse(part(f, n)); int s = 0; for (N *h : all(t.get(), {"trHeight"})) s += h->at.value("w:val").toInt(); if (s) rows << qRound(s / 56.693); }
    QVERIFY2(rows.contains(15), "form 6, the following sheets: 3 x 5 mm = 15 mm");
    QVERIFY2(rows.contains(40), "form 5, the first sheet of a text document: 8 x 5 mm = 40 mm");
}
void TstAuditWord::iulLeavesUnknownFactsEmpty()
{
    QFile a(m_dir.filePath("лист_1.pdf"));
    QVERIFY(a.open(QIODevice::WriteOnly));
    a.write("%PDF abc");
    a.close();
    const QString f = path();
    const J r = AiDeliverableEngine::generateIulDocx({{"files", A{a.fileName()}}, {"output_path", f}});
    QVERIFY2(ok(r), qPrintable(text(r)));
    // The signing date is written by the person who signs; today's date would state a signature that does not exist.
    const QString t = joined(f);
    for (const char *fmt : {"dd.MM.yyyy", "dd.MM.yy"}) HASNOT(t.section("Подпис", 1), QDate::currentDate().toString(fmt));
    HAS(text(r), "warnings");
}
void TstAuditWord::iulChecksums()
{
    QFile a(m_dir.filePath("л_a.pdf"));
    QVERIFY(a.open(QIODevice::WriteOnly));
    a.write("123456789");
    a.close();
    const QString f = path();
    QVERIFY(ok(AiDeliverableEngine::generateIulDocx({{"files", A{a.fileName()}}, {"output_path", f}})));
    const QString t = joined(f).toUpper();
    HAS(t, "CBF43926");                         // CRC-32 check value
    HAS(t, "25F9E794323B453885F5181F1B624D0B"); // MD5 of the same nine digits
}
void TstAuditWord::expertiseWarnsAboutMissingAnswer()
{
    const QString f = path();
    const J r = AiCadOfficeEngine::buildExpertiseResponseDocx({{"output_path", f}, {"remarks", A{J{{"remark_num", 1}, {"remark_text", "замечание"}, {"response_text", "ответ"}}, J{{"remark_num", 17}, {"remark_text", "без ответа"}}}}});
    QVERIFY2(ok(r), qPrintable(text(r)));
    SOUND(f);
    HAS(joined(f), "без ответа");
    HAS(res(r).value("warnings").toArray().at(0).toString(), "17");
}

QTEST_GUILESS_MAIN(TstAuditWord)
#include "tst_AuditWord.moc"
