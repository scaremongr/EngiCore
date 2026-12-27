#include "AiWordPackageMerger.h"
#include "AiOoxmlPackage.h"

#include "AiCadOfficeEngine.h"
#include "AiToolCancellation.h"
#include "AiWordSchemaAndIds.h"

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <functional>
#include <functional>

namespace {

QString mpLocalTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int c = t.indexOf(QLatin1Char(':'));
    return c >= 0 ? t.mid(c + 1) : t;
}

QString mpAttrLocal(const QDomElement &el, const QString &localName)
{
    if (el.isNull()) return {};
    const QDomNamedNodeMap attrs = el.attributes();
    for (int i = 0; i < attrs.count(); ++i) {
        const QDomAttr a = attrs.item(i).toAttr();
        const QString n = a.name();
        const int c = n.indexOf(QLatin1Char(':'));
        const QString loc = (c >= 0) ? n.mid(c + 1) : n;
        if (loc == localName) return a.value();
    }
    return {};
}

void mpSetAttrLocal(QDomElement &el, const QString &localName, const QString &defaultQualified, const QString &value)
{
    const QDomNamedNodeMap attrs = el.attributes();
    for (int i = 0; i < attrs.count(); ++i) {
        const QDomAttr a = attrs.item(i).toAttr();
        const QString n = a.name();
        const int c = n.indexOf(QLatin1Char(':'));
        const QString loc = (c >= 0) ? n.mid(c + 1) : n;
        if (loc == localName) {
            el.setAttribute(n, value);
            return;
        }
    }
    el.setAttribute(defaultQualified, value);
}

QByteArray serializeMpDomUtf8(const QDomDocument &dom)
{
    QByteArray raw = dom.toByteArray(-1);
    if (!raw.trimmed().startsWith("<?xml")) {
        raw.prepend("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
    }
    return raw;
}

bool parseMpDomStrict(const QByteArray &xmlBytes, QDomDocument &domOut, QString *errOut)
{
    QString xmlErr; int xmlLine = 0; int xmlCol = 0;
    const bool ok = AiOoxmlPackage::setDomContentPreserveSpaces(domOut, xmlBytes, &xmlErr, &xmlLine, &xmlCol);
    if (!ok) {
        if (errOut) {
            *errOut = QStringLiteral("Ошибка разбора XML (%1:%2): %3")
                          .arg(xmlLine).arg(xmlCol).arg(xmlErr);
        }
        return false;
    }
    return !domOut.documentElement().isNull();
}

bool ensureCtDefaultExt(QDomDocument &ctDom, const QString &ext, const QString &contentType)
{
    if (ext.isEmpty()) return false;
    QDomElement root = ctDom.documentElement();
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) == QLatin1String("Default") &&
            ch.attribute(QStringLiteral("Extension")).compare(ext, Qt::CaseInsensitive) == 0) {
            return false;
        }
    }
    QDomElement def = ctDom.createElement(QStringLiteral("Default"));
    def.setAttribute(QStringLiteral("Extension"), ext);
    def.setAttribute(QStringLiteral("ContentType"), contentType);
    root.appendChild(def);
    return true;
}

bool ensureCtOverride(QDomDocument &ctDom, const QString &partName, const QString &contentType, bool overwriteExisting = false)
{
    QDomElement root = ctDom.documentElement();
    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) == QLatin1String("Override") &&
            ch.attribute(QStringLiteral("PartName")).compare(partName, Qt::CaseInsensitive) == 0) {
            if (overwriteExisting) ch.setAttribute(QStringLiteral("ContentType"), contentType);
            return false;
        }
    }
    QDomElement ov = ctDom.createElement(QStringLiteral("Override"));
    ov.setAttribute(QStringLiteral("PartName"), partName);
    ov.setAttribute(QStringLiteral("ContentType"), contentType);
    root.appendChild(ov);
    return true;
}

QString allocateNextRid(QDomDocument &relsDom, int &maxRid)
{
    Q_UNUSED(relsDom);
    return QStringLiteral("rId%1").arg(++maxRid);
}

int scanMaxRid(const QDomDocument &relsDom)
{
    int m = 0;
    for (QDomElement ch = relsDom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) != QLatin1String("Relationship")) continue;
        const QString id = ch.attribute(QStringLiteral("Id"));
        if (id.startsWith(QLatin1String("rId"))) {
            bool ok = false;
            const int v = id.mid(3).toInt(&ok);
            if (ok && v > m) m = v;
        }
    }
    return m;
}

bool hasDocRelType(const QDomDocument &relsDom, const QString &relType)
{
    for (QDomElement ch = relsDom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) == QLatin1String("Relationship") &&
            ch.attribute(QStringLiteral("Type")) == relType) {
            return true;
        }
    }
    return false;
}

void ensureSingletonDocRel(QDomDocument &relsDom, int &maxRid, const QString &relType, const QString &target)
{
    if (hasDocRelType(relsDom, relType)) return;
    QDomElement rel = relsDom.createElement(QStringLiteral("Relationship"));
    rel.setAttribute(QStringLiteral("Id"), allocateNextRid(relsDom, maxRid));
    rel.setAttribute(QStringLiteral("Type"), relType);
    rel.setAttribute(QStringLiteral("Target"), target);
    relsDom.documentElement().appendChild(rel);
}

bool isSingletonRelType(const QString &type)
{
    return type.endsWith(QLatin1String("/styles")) ||
           type.endsWith(QLatin1String("/numbering")) ||
           type.endsWith(QLatin1String("/footnotes")) ||
           type.endsWith(QLatin1String("/endnotes")) ||
           type.endsWith(QLatin1String("/comments")) ||
           type.endsWith(QLatin1String("/commentsExtended")) ||
           type.endsWith(QLatin1String("/settings")) ||
           type.endsWith(QLatin1String("/fontTable")) ||
           type.endsWith(QLatin1String("/webSettings")) ||
           type.endsWith(QLatin1String("/theme")) ||
           type.endsWith(QLatin1String("/stylesWithEffects")) ||
           type.endsWith(QLatin1String("/commentsIds")) ||
           type.endsWith(QLatin1String("/commentsExtensible")) ||
           type.endsWith(QLatin1String("/people")) ||
           type.endsWith(QLatin1String("/glossaryDocument")) ||
           type.endsWith(QLatin1String("/vbaProject"));
}

QString mainContentTypeForKind(const QString &kind)
{
    if (kind == QLatin1String("docm")) {
        return QStringLiteral("application/vnd.ms-word.document.macroEnabled.main+xml");
    }
    if (kind == QLatin1String("dotx")) {
        return QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.template.main+xml");
    }
    if (kind == QLatin1String("dotm")) {
        return QStringLiteral("application/vnd.ms-word.template.macroEnabled.main+xml");
    }
    return QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml");
}

struct RemapMaps {
    QHash<QString, QString> relIds;
    QHash<QString, QString> styleIds;
    QHash<QString, QString> numIds;
    QHash<QString, QString> abstractNumIds;
    QHash<QString, QString> picBulletIds;
    QHash<QString, QString> footnoteIds;
    QHash<QString, QString> endnoteIds;
    QHash<QString, QString> commentIds;
    QHash<QString, QString> bookmarkIds;
    QHash<QString, QString> bookmarkNames;
    QString defaultParagraphStyle; ///< set on paragraphs without a style when the default styles differ
    QString prefix = QStringLiteral("w:");
    AiOoxmlIdAllocator *idAlloc = nullptr;
    int remappedDrawings = 0;
};

QString tagPrefix(const QDomElement &root)
{
    const int c = root.tagName().indexOf(QLatin1Char(':'));
    return c > 0 ? root.tagName().left(c + 1) : QString();
}

QDomElement childByLocal(const QDomElement &parent, const QString &local)
{
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) == local) return ch;
    }
    return {};
}

void collectByLocal(const QDomElement &el, const QString &local, QList<QDomElement> &out)
{
    if (mpLocalTag(el) == local) out.append(el);
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) collectByLocal(ch, local, out);
}

void setElementText(QDomElement el, const QString &text)
{
    while (el.hasChildNodes()) el.removeChild(el.firstChild());
    el.appendChild(el.ownerDocument().createTextNode(text));
}

/// Replaces renamed bookmarks in a field code such as "REF t \\h" or "HYPERLINK \\l \"t\"".
QString remapFieldCode(const QString &code, const QHash<QString, QString> &names)
{
    static const QRegularExpression refField(QStringLiteral("^\\s*(REF|PAGEREF|NOTEREF|HYPERLINK|ASK|SET|TOC|=)"),
                                             QRegularExpression::CaseInsensitiveOption);
    if (names.isEmpty() || !refField.match(code).hasMatch()) return code;
    // The address of a hyperlink is not a bookmark, only what follows \\l is
    int from = refField.match(code).capturedEnd();
    if (code.trimmed().startsWith(QLatin1String("HYPERLINK"), Qt::CaseInsensitive)) {
        from = code.indexOf(QLatin1String("\\l"), from, Qt::CaseInsensitive);
        if (from < 0) return code;
        from += 2;
    }
    QString out = code.left(from);
    QString word;
    auto flush = [&]() { out += names.value(word, word); word.clear(); };
    for (const QChar &c : code.mid(from)) {
        if (c.isLetterOrNumber() || c == QLatin1Char('_')) word += c;
        else { flush(); out += c; }
    }
    flush();
    return out;
}

/// Field codes may be split over several w:instrText; the code is joined only when a name spans the pieces.
void remapFieldCodes(const QDomElement &paragraph, const QHash<QString, QString> &names)
{
    if (names.isEmpty()) return;
    QList<QDomElement> run;
    auto finish = [&]() {
        if (run.isEmpty()) return;
        QString whole;
        for (const QDomElement &e : run) whole += e.text();
        const QString mapped = remapFieldCode(whole, names);
        if (mapped != whole) {
            setElementText(run.first(), mapped);
            for (int i = 1; i < run.size(); ++i) setElementText(run[i], QString());
        }
        run.clear();
    };
    std::function<void(const QDomElement &)> walk = [&](const QDomElement &el) {
        for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const QString lt = mpLocalTag(ch);
            if (lt == QLatin1String("p")) continue; // paragraphs of text boxes are handled on their own
            if (lt == QLatin1String("fldChar")) finish();
            else if (lt == QLatin1String("instrText") || lt == QLatin1String("delInstrText")) run.append(ch);
            else walk(ch);
        }
    };
    walk(paragraph);
    finish();
}

void remapElementTree(QDomElement &el, RemapMaps &maps)
{
    if (el.isNull()) return;
    const QString lt = mpLocalTag(el);

    // 1. Remap r:* relationship attributes on any element (blip r:embed, hyperlink r:id, headerReference r:id, etc.)
    if (!maps.relIds.isEmpty()) {
        const QDomNamedNodeMap attrs = el.attributes();
        QList<QPair<QString, QString>> updates;
        for (int i = 0; i < attrs.count(); ++i) {
            const QDomAttr a = attrs.item(i).toAttr();
            const QString n = a.name();
            if ((n.startsWith(QLatin1String("r:")) || n == QLatin1String("o:relid")) && maps.relIds.contains(a.value())) {
                updates.append({n, maps.relIds.value(a.value())});
            }
        }
        for (const auto &u : updates) el.setAttribute(u.first, u.second);
    }

    auto remapAttr = [&](const QString &attr, const QHash<QString, QString> &map) {
        const QString v = mpAttrLocal(el, attr);
        if (map.contains(v)) mpSetAttrLocal(el, attr, maps.prefix + attr, map.value(v));
    };

    // 2. Styles, numbering, notes, comments
    static const QSet<QString> kStyleRefs{QStringLiteral("pStyle"), QStringLiteral("rStyle"), QStringLiteral("tblStyle"),
                                          QStringLiteral("basedOn"), QStringLiteral("next"), QStringLiteral("link"),
                                          QStringLiteral("styleLink"), QStringLiteral("numStyleLink")};
    static const QSet<QString> kCommentRefs{QStringLiteral("commentRangeStart"), QStringLiteral("commentRangeEnd"),
                                            QStringLiteral("commentReference"), QStringLiteral("comment")};
    static const QSet<QString> kRevisions{QStringLiteral("ins"), QStringLiteral("del"), QStringLiteral("moveFrom"),
                                          QStringLiteral("moveTo"), QStringLiteral("rPrChange"), QStringLiteral("pPrChange"),
                                          QStringLiteral("tblPrChange"), QStringLiteral("trPrChange"), QStringLiteral("tcPrChange"),
                                          QStringLiteral("sectPrChange"), QStringLiteral("tblGridChange"), QStringLiteral("tblPrExChange"),
                                          QStringLiteral("numberingChange"), QStringLiteral("cellIns"), QStringLiteral("cellDel"),
                                          QStringLiteral("cellMerge")};
    static const QSet<QString> kRanges{QStringLiteral("bookmarkStart"), QStringLiteral("bookmarkEnd"),
                                       QStringLiteral("moveFromRangeStart"), QStringLiteral("moveFromRangeEnd"),
                                       QStringLiteral("moveToRangeStart"), QStringLiteral("moveToRangeEnd"),
                                       QStringLiteral("customXmlInsRangeStart"), QStringLiteral("customXmlInsRangeEnd"),
                                       QStringLiteral("customXmlDelRangeStart"), QStringLiteral("customXmlDelRangeEnd")};
    if (kStyleRefs.contains(lt)) remapAttr(QStringLiteral("val"), maps.styleIds);
    else if (lt == QLatin1String("numId")) remapAttr(QStringLiteral("val"), maps.numIds);
    else if (lt == QLatin1String("abstractNumId")) remapAttr(QStringLiteral("val"), maps.abstractNumIds);
    else if (lt == QLatin1String("lvlPicBulletId")) remapAttr(QStringLiteral("val"), maps.picBulletIds);
    else if (lt == QLatin1String("footnoteReference")) remapAttr(QStringLiteral("id"), maps.footnoteIds);
    else if (lt == QLatin1String("endnoteReference")) remapAttr(QStringLiteral("id"), maps.endnoteIds);
    else if (kCommentRefs.contains(lt)) remapAttr(QStringLiteral("id"), maps.commentIds);
    else if (kRevisions.contains(lt) && maps.idAlloc) {
        mpSetAttrLocal(el, QStringLiteral("id"), maps.prefix + QStringLiteral("id"), QString::number(maps.idAlloc->nextRevisionId()));
    } else if ((lt == QLatin1String("docPr") || lt == QLatin1String("cNvPr")) && maps.idAlloc) {
        el.setAttribute(QStringLiteral("id"), QString::number(maps.idAlloc->nextDrawingId()));
        if (lt == QLatin1String("docPr")) ++maps.remappedDrawings;
    } else if (kRanges.contains(lt) && maps.idAlloc) {
        const QString oldId = mpAttrLocal(el, QStringLiteral("id"));
        if (!oldId.isEmpty()) {
            if (!maps.bookmarkIds.contains(oldId)) {
                maps.bookmarkIds.insert(oldId, QString::number(maps.idAlloc->nextBookmarkId()));
            }
            mpSetAttrLocal(el, QStringLiteral("id"), maps.prefix + QStringLiteral("id"), maps.bookmarkIds.value(oldId));
        }
        if (lt == QLatin1String("bookmarkStart")) remapAttr(QStringLiteral("name"), maps.bookmarkNames);
    }

    // 3. References to renamed bookmarks
    if (lt == QLatin1String("hyperlink")) remapAttr(QStringLiteral("anchor"), maps.bookmarkNames);
    if (lt == QLatin1String("fldSimple") && !maps.bookmarkNames.isEmpty()) {
        const QString code = mpAttrLocal(el, QStringLiteral("instr"));
        mpSetAttrLocal(el, QStringLiteral("instr"), maps.prefix + QStringLiteral("instr"), remapFieldCode(code, maps.bookmarkNames));
    }
    if (lt == QLatin1String("p")) {
        remapFieldCodes(el, maps.bookmarkNames);
        if (!maps.defaultParagraphStyle.isEmpty() && el.tagName() == maps.prefix + QLatin1String("p")) {
            QDomElement ppr = childByLocal(el, QStringLiteral("pPr"));
            if (ppr.isNull()) {
                ppr = el.ownerDocument().createElement(maps.prefix + QStringLiteral("pPr"));
                el.insertBefore(ppr, el.firstChild());
            }
            if (childByLocal(ppr, QStringLiteral("pStyle")).isNull()) {
                QDomElement ps = el.ownerDocument().createElement(maps.prefix + QStringLiteral("pStyle"));
                ps.setAttribute(maps.prefix + QStringLiteral("val"), maps.defaultParagraphStyle);
                ppr.insertBefore(ps, ppr.firstChild());
                for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                    if (ch != ppr) remapElementTree(ch, maps);
                }
                for (QDomElement ch = ps.nextSiblingElement(); !ch.isNull(); ch = ch.nextSiblingElement()) remapElementTree(ch, maps);
                return;
            }
        }
    }

    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        remapElementTree(ch, maps);
    }
}

/// Declares on the base root the namespaces of the second one; returns those that clash and must go on each copied element.
QList<QPair<QString, QString>> uniteRoots(QDomElement baseRoot, const QDomElement &secRoot)
{
    QList<QPair<QString, QString>> perElement;
    QString secIgnorable;
    const QDomNamedNodeMap attrs = secRoot.attributes();
    for (int i = 0; i < attrs.count(); ++i) {
        const QDomAttr a = attrs.item(i).toAttr();
        const QString n = a.name();
        if (n == QLatin1String("xmlns")) {
            if (baseRoot.attribute(n) != a.value()) perElement.append({n, a.value()});
        } else if (n.startsWith(QLatin1String("xmlns:"))) {
            if (!baseRoot.hasAttribute(n)) baseRoot.setAttribute(n, a.value());
            else if (baseRoot.attribute(n) != a.value()) perElement.append({n, a.value()});
        } else if (n == QLatin1String("mc:Ignorable")) {
            secIgnorable = a.value();
        }
    }
    if (!secIgnorable.isEmpty()) {
        QStringList have = baseRoot.attribute(QStringLiteral("mc:Ignorable")).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (const QString &p : secIgnorable.split(QLatin1Char(' '), Qt::SkipEmptyParts)) if (!have.contains(p)) have.append(p);
        baseRoot.setAttribute(QStringLiteral("mc:Ignorable"), have.join(QLatin1Char(' ')));
    }
    return perElement;
}

QDomElement importElement(QDomDocument &target, const QDomElement &el, const QList<QPair<QString, QString>> &ns)
{
    QDomElement c = target.importNode(el, true).toElement();
    for (const auto &n : ns) if (!c.hasAttribute(n.first)) c.setAttribute(n.first, n.second);
    return c;
}

QString relsPathFor(const QString &part)
{
    const int cut = part.lastIndexOf(QLatin1Char('/'));
    return part.left(cut + 1) + QStringLiteral("_rels/") + part.mid(cut + 1) + QStringLiteral(".rels");
}

/// The part that the given relationship of the main part names, or an empty string.
QString partByRelType(const AiOoxmlPackage &pkg, const AiOoxmlPackageAudit &audit, const QString &typeSuffix)
{
    for (const AiOoxmlRelationship &r : audit.relationshipsBySource.value(pkg.mainDocumentPartPath())) {
        if (!r.isExternal && r.type.endsWith(QLatin1Char('/') + typeSuffix) && pkg.hasPart(r.resolvedPartPath)) return r.resolvedPartPath;
    }
    return {};
}

/// Charts, diagrams and embedded objects can be copied only through relationships; an unreferenced one cannot be placed.
bool hasUnreachableComplexObject(const AiOoxmlPackage &pkg, const AiOoxmlPackageAudit &audit, QString &reasonOut)
{
    QSet<QString> reached;
    for (auto it = audit.relationshipsBySource.cbegin(); it != audit.relationshipsBySource.cend(); ++it) {
        for (const AiOoxmlRelationship &r : it.value()) reached.insert(r.resolvedPartPath.toLower());
    }
    for (const QString &p : pkg.partPaths()) {
        const QString low = p.toLower();
        if (reached.contains(low) || low.endsWith(QLatin1String(".rels"))) continue;
        if (low.startsWith(QLatin1String("word/charts/")) || low.startsWith(QLatin1String("word/diagrams/")) ||
            low.startsWith(QLatin1String("word/embeddings/"))) {
            reasonOut = p;
            return true;
        }
    }
    return false;
}

QString styleFingerprint(const QDomElement &style)
{
    QDomDocument d;
    QDomElement c = d.importNode(style, true).toElement();
    std::function<void(QDomElement)> strip = [&](QDomElement e) {
        for (QDomElement ch = e.firstChildElement(); !ch.isNull();) {
            const QDomElement next = ch.nextSiblingElement();
            if (mpLocalTag(ch) == QLatin1String("rsid")) e.removeChild(ch); else strip(ch);
            ch = next;
        }
    };
    strip(c);
    // QDom does not keep the attribute order, so the text is built with sorted attributes
    QString out;
    std::function<void(const QDomElement &)> print = [&](const QDomElement &e) {
        QStringList a;
        const QDomNamedNodeMap attrs = e.attributes();
        for (int i = 0; i < attrs.count(); ++i) a << attrs.item(i).toAttr().name() + QLatin1Char('=') + attrs.item(i).toAttr().value();
        a.sort();
        out += mpLocalTag(e) + QLatin1Char('[') + a.join(QLatin1Char(',')) + QLatin1Char(']') + QLatin1Char('{');
        for (QDomElement ch = e.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) print(ch);
        out += QLatin1Char('}');
    };
    if (!c.isNull()) print(c);
    return out;
}

/// Order of the paragraph and run properties used when defaults of the second document are written into its styles.
int schemaPlace(const QString &tag, bool run)
{
    static const QStringList p{QStringLiteral("pStyle"), QStringLiteral("keepNext"), QStringLiteral("keepLines"), QStringLiteral("pageBreakBefore"),
                               QStringLiteral("framePr"), QStringLiteral("widowControl"), QStringLiteral("numPr"), QStringLiteral("suppressLineNumbers"),
                               QStringLiteral("pBdr"), QStringLiteral("shd"), QStringLiteral("tabs"), QStringLiteral("suppressAutoHyphens"),
                               QStringLiteral("kinsoku"), QStringLiteral("wordWrap"), QStringLiteral("overflowPunct"), QStringLiteral("topLinePunct"),
                               QStringLiteral("autoSpaceDE"), QStringLiteral("autoSpaceDN"), QStringLiteral("bidi"), QStringLiteral("adjustRightInd"),
                               QStringLiteral("snapToGrid"), QStringLiteral("spacing"), QStringLiteral("ind"), QStringLiteral("contextualSpacing"),
                               QStringLiteral("mirrorIndents"), QStringLiteral("suppressOverlap"), QStringLiteral("jc"), QStringLiteral("textDirection"),
                               QStringLiteral("textAlignment"), QStringLiteral("textboxTightWrap"), QStringLiteral("outlineLvl"), QStringLiteral("divId"),
                               QStringLiteral("cnfStyle"), QStringLiteral("rPr"), QStringLiteral("sectPr"), QStringLiteral("pPrChange")};
    static const QStringList r{QStringLiteral("rStyle"), QStringLiteral("rFonts"), QStringLiteral("b"), QStringLiteral("bCs"), QStringLiteral("i"),
                               QStringLiteral("iCs"), QStringLiteral("caps"), QStringLiteral("smallCaps"), QStringLiteral("strike"), QStringLiteral("dstrike"),
                               QStringLiteral("outline"), QStringLiteral("shadow"), QStringLiteral("emboss"), QStringLiteral("imprint"), QStringLiteral("noProof"),
                               QStringLiteral("snapToGrid"), QStringLiteral("vanish"), QStringLiteral("webHidden"), QStringLiteral("color"), QStringLiteral("spacing"),
                               QStringLiteral("w"), QStringLiteral("kern"), QStringLiteral("position"), QStringLiteral("sz"), QStringLiteral("szCs"),
                               QStringLiteral("highlight"), QStringLiteral("u"), QStringLiteral("effect"), QStringLiteral("bdr"), QStringLiteral("shd"),
                               QStringLiteral("fitText"), QStringLiteral("vertAlign"), QStringLiteral("rtl"), QStringLiteral("cs"), QStringLiteral("em"),
                               QStringLiteral("lang"), QStringLiteral("eastAsianLayout"), QStringLiteral("specVanish"), QStringLiteral("oMath"), QStringLiteral("rPrChange")};
    const int i = (run ? r : p).indexOf(tag);
    return i < 0 ? 1000 : i;
}

void insertInSchemaOrder(QDomElement &props, const QDomElement &child, bool run)
{
    const int place = schemaPlace(mpLocalTag(child), run);
    for (QDomElement ch = props.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (schemaPlace(mpLocalTag(ch), run) > place) { props.insertBefore(child, ch); return; }
    }
    props.appendChild(child);
}

/// Child element of the style in schema order: name ... pPr, rPr, tblPr ...
QDomElement styleProps(QDomElement style, bool run, const QString &prefix)
{
    const QString local = run ? QStringLiteral("rPr") : QStringLiteral("pPr");
    QDomElement el = childByLocal(style, local);
    if (!el.isNull()) return el;
    el = style.ownerDocument().createElement(prefix + local);
    static const QSet<QString> afterP{QStringLiteral("rPr"), QStringLiteral("tblPr"), QStringLiteral("trPr"), QStringLiteral("tcPr"), QStringLiteral("tblStylePr")};
    for (QDomElement ch = style.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = mpLocalTag(ch);
        if (afterP.contains(lt) && !(run && lt == QLatin1String("rPr"))) { style.insertBefore(el, ch); return el; }
    }
    style.appendChild(el);
    return el;
}

/// A style without basedOn takes the document defaults. After merging those are the defaults of the first document, so the
/// second document's own defaults are written into the style, and values only the first one sets are returned to neutral.
void writeDefaultsIntoStyle(QDomElement style, const QDomElement &ownDefaults, const QDomElement &baseDefaults, const QString &prefix)
{
    for (const bool run : {false, true}) {
        auto props = [&](const QDomElement &d) {
            return childByLocal(childByLocal(d, run ? QStringLiteral("rPrDefault") : QStringLiteral("pPrDefault")), run ? QStringLiteral("rPr") : QStringLiteral("pPr"));
        };
        const QDomElement own = props(ownDefaults), base = props(baseDefaults);
        QDomElement target;
        auto add = [&](const QDomElement &source) {
            if (target.isNull()) target = styleProps(style, run, prefix);
            QDomElement have = childByLocal(target, mpLocalTag(source));
            if (have.isNull()) {
                insertInSchemaOrder(target, style.ownerDocument().importNode(source, true).toElement(), run);
                return;
            }
            const QDomNamedNodeMap attrs = source.attributes();
            for (int i = 0; i < attrs.count(); ++i) if (!have.hasAttribute(attrs.item(i).toAttr().name())) have.setAttribute(attrs.item(i).toAttr().name(), attrs.item(i).toAttr().value());
        };
        for (QDomElement ch = own.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) add(ch);
        QDomDocument d;
        auto neutral = [&](const char *tag, const QList<QPair<QString, QString>> &attrs) {
            const QString t = QString::fromLatin1(tag);
            const QDomElement b = childByLocal(base, t);
            if (b.isNull()) return;
            QDomElement n = d.createElement(prefix + t);
            for (const auto &a : attrs) if (b.hasAttribute(prefix + a.first) || a.first == QLatin1String("val")) n.setAttribute(prefix + a.first, a.second);
            if (n.attributes().count() > 0) add(n);
        };
        if (run) {
            neutral("sz", {{QStringLiteral("val"), QStringLiteral("20")}});
            neutral("szCs", {{QStringLiteral("val"), QStringLiteral("20")}});
            if (childByLocal(own, QStringLiteral("rFonts")).isNull()) {
                neutral("rFonts", {{QStringLiteral("ascii"), QStringLiteral("Times New Roman")}, {QStringLiteral("hAnsi"), QStringLiteral("Times New Roman")},
                                   {QStringLiteral("cs"), QStringLiteral("Times New Roman")}, {QStringLiteral("eastAsia"), QStringLiteral("Times New Roman")}});
            }
        } else {
            neutral("spacing", {{QStringLiteral("before"), QStringLiteral("0")}, {QStringLiteral("after"), QStringLiteral("0")},
                                {QStringLiteral("line"), QStringLiteral("240")}, {QStringLiteral("lineRule"), QStringLiteral("auto")}});
            neutral("jc", {{QStringLiteral("val"), QStringLiteral("left")}});
        }
    }
}

} // namespace

QJsonObject AiWordMergeResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("detected_output_kind"), detectedOutputKind},
        {QStringLiteral("source_kinds"), QJsonArray::fromStringList(sourceKinds)},
        {QStringLiteral("remapped_media_count"), remappedMediaCount},
        {QStringLiteral("remapped_styles_count"), remappedStylesCount},
        {QStringLiteral("remapped_numbering_count"), remappedNumberingCount},
        {QStringLiteral("remapped_footnotes_count"), remappedFootnotesCount},
        {QStringLiteral("remapped_comments_count"), remappedCommentsCount},
        {QStringLiteral("remapped_drawings_count"), remappedDrawingsCount},
        {QStringLiteral("package_audit"), packageAudit.toJson()},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("error"), error}
    };
}

QString AiWordPackageMerger::classifyWordPackageKind(const AiOoxmlPackage &pkg)
{
    if (!pkg.isOpen()) return QStringLiteral("unknown");
    const QString mainPath = pkg.mainDocumentPartPath();
    const QString mainCt = pkg.contentTypes().contentTypeForPart(mainPath).toLower();
    const bool isTemplate = mainCt.contains(QLatin1String("template"));
    const bool isMacro = mainCt.contains(QLatin1String("macroenabled")) ||
                         pkg.hasPart(QStringLiteral("word/vbaProject.bin")) ||
                         pkg.audit().hasMacros;
    if (isTemplate) {
        return isMacro ? QStringLiteral("dotm") : QStringLiteral("dotx");
    }
    return isMacro ? QStringLiteral("docm") : QStringLiteral("docx");
}

bool AiWordPackageMerger::mergePackages(const AiWordMergeRequest &req, AiWordMergeResult &resOut)
{
    resOut = AiWordMergeResult{};
    resOut.outputPath = req.outputPath;

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Слияние документов Word отменено пользователем.");
        return false;
    }
    if (req.inputPaths.size() < 2) {
        resOut.error = QStringLiteral("Для слияния требуется не менее 2 входных документов Word.");
        return false;
    }
    if (req.outputPath.trimmed().isEmpty()) {
        resOut.error = QStringLiteral("Не указан outputPath для объединённого документа.");
        return false;
    }
    if (QFileInfo::exists(req.outputPath) && !req.overwriteDest) {
        resOut.error = QStringLiteral("Целевой файл уже существует и overwriteDest=false: %1").arg(req.outputPath);
        return false;
    }

    const QString outExt = QFileInfo(req.outputPath).suffix().trimmed().toLower();
    if (outExt != QLatin1String("docx") && outExt != QLatin1String("docm") &&
        outExt != QLatin1String("dotx") && outExt != QLatin1String("dotm")) {
        resOut.error = QStringLiteral("Неподдерживаемое расширение результата '%1' (разрешены docx, docm, dotx, dotm).").arg(outExt);
        return false;
    }

    // 1. Open, audit and pre-validate all input packages BEFORE emitting anything
    QList<AiOoxmlPackage> inputs;
    inputs.reserve(req.inputPaths.size());
    int macroProjectSources = 0;

    for (int i = 0; i < req.inputPaths.size(); ++i) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Слияние отменено пользователем.");
            return false;
        }
        AiOoxmlPackage pkg;
        QString err;
        if (!pkg.open(req.inputPaths.at(i), AiOoxmlArchive::effectiveDefaultLimits(), &err)) {
            resOut.error = err;
            return false;
        }
        const AiOoxmlPackageAudit aud = pkg.audit();
        if (!aud.ok) {
            resOut.error = QStringLiteral("Входной пакет '%1' не прошёл аудит: %2")
                               .arg(req.inputPaths.at(i), aud.errors.join(QStringLiteral("; ")));
            return false;
        }
        if (aud.hasDigitalSignatures && !req.allowDropSignatures) {
            resOut.error = QStringLiteral("Пакет '%1' содержит цифровую подпись; слияние запрещено без allowDropSignatures.")
                               .arg(req.inputPaths.at(i));
            return false;
        }
        const QString kind = classifyWordPackageKind(pkg);
        resOut.sourceKinds.append(kind);
        if (kind == QLatin1String("docm") || kind == QLatin1String("dotm") ||
            pkg.hasPart(QStringLiteral("word/vbaProject.bin"))) {
            ++macroProjectSources;
        }
        if (i >= 1) {
            QString complexReason;
            if (hasUnreachableComplexObject(pkg, aud, complexReason)) {
                resOut.error = QStringLiteral("Слияние остановлено до записи: в документе '%1' есть объект %2, на который ничто не ссылается, поэтому его место неизвестно.")
                                   .arg(req.inputPaths.at(i), complexReason);
                return false;
            }
        }
        inputs.append(pkg);
    }

    if (macroProjectSources > 1) {
        resOut.error = QStringLiteral("Слияние двух проектов макросов VBA (vbaProject.bin) не поддерживается; операция остановлена до записи.");
        return false;
    }
    if (macroProjectSources >= 1 && (outExt == QLatin1String("docx") || outExt == QLatin1String("dotx"))) {
        resOut.error = QStringLiteral("Макросодержащий документ нельзя сохранить с расширением '.%1'; используйте '.docm' или '.dotm'.")
                           .arg(outExt);
        return false;
    }
    resOut.detectedOutputKind = outExt;

    // 2. Load the first document: its parts stay as they are and receive the content of the others
    const AiOoxmlPackage &basePkg = inputs.first();
    const AiOoxmlPackageAudit baseAudit = basePkg.audit();
    const QString mainPart = basePkg.mainDocumentPartPath();
    const QString mainDir = mainPart.left(mainPart.lastIndexOf(QLatin1Char('/')) + 1);
    QHash<QString, QByteArray> partMap;
    for (const QString &p : basePkg.partPaths()) {
        partMap.insert(p, basePkg.partBytes(p));
    }

    QString domErr;
    QDomDocument ctDom, baseDocDom;
    if (!parseMpDomStrict(partMap.value(QStringLiteral("[Content_Types].xml")), ctDom, &domErr) ||
        !parseMpDomStrict(partMap.value(mainPart), baseDocDom, &domErr)) {
        resOut.error = domErr;
        return false;
    }
    const QString emptyRels = QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                             "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>");
    const QString w = tagPrefix(baseDocDom.documentElement());
    const QString wordNs = baseDocDom.documentElement().attribute(w.isEmpty() ? QStringLiteral("xmlns") : QStringLiteral("xmlns:") + w.chopped(1));

    /// A part that exists once per document (styles, notes ...), with its own relationships.
    struct Shared {
        QString type, rootTag, path;
        QDomDocument dom, rels;
        int maxRid = 0;
        bool dirty = false, relsDirty = false;
    };
    QHash<QString, Shared> shared;
    for (const auto &d : {std::pair{QStringLiteral("styles"), QStringLiteral("styles")}, std::pair{QStringLiteral("numbering"), QStringLiteral("numbering")},
                          std::pair{QStringLiteral("footnotes"), QStringLiteral("footnotes")}, std::pair{QStringLiteral("endnotes"), QStringLiteral("endnotes")},
                          std::pair{QStringLiteral("comments"), QStringLiteral("comments")}}) {
        Shared sh;
        sh.type = d.first;
        sh.rootTag = d.second;
        sh.path = partByRelType(basePkg, baseAudit, d.first);
        const bool exists = !sh.path.isEmpty();
        if (!exists) sh.path = mainDir + d.first + QStringLiteral(".xml");
        while (!exists && partMap.contains(sh.path)) sh.path = mainDir + QStringLiteral("merged_") + QFileInfo(sh.path).fileName();
        const QString fresh = QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?><w:%1 xmlns:w=\"%2\"/>").arg(d.second, wordNs);
        if (!parseMpDomStrict(exists ? partMap.value(sh.path) : fresh.toUtf8(), sh.dom, &domErr) ||
            !parseMpDomStrict(partMap.contains(relsPathFor(sh.path)) ? partMap.value(relsPathFor(sh.path)) : emptyRels.toUtf8(), sh.rels, &domErr)) {
            resOut.error = domErr;
            return false;
        }
        sh.maxRid = scanMaxRid(sh.rels);
        shared.insert(sh.type, sh);
    }
    QDomDocument baseRelsDom;
    if (!parseMpDomStrict(partMap.contains(relsPathFor(mainPart)) ? partMap.value(relsPathFor(mainPart)) : emptyRels.toUtf8(), baseRelsDom, &domErr)) {
        resOut.error = domErr;
        return false;
    }

    AiOoxmlIdAllocator idAlloc;
    idAlloc.scanPackage(basePkg);
    int maxRid = scanMaxRid(baseRelsDom);

    QHash<QString, QDomElement> baseStyles;
    QSet<QString> usedStyleNames;
    QDomElement baseDefaults = childByLocal(shared[QStringLiteral("styles")].dom.documentElement(), QStringLiteral("docDefaults"));
    for (QDomElement ch = shared[QStringLiteral("styles")].dom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) != QLatin1String("style")) continue;
        baseStyles.insert(mpAttrLocal(ch, QStringLiteral("styleId")), ch);
        usedStyleNames.insert(mpAttrLocal(childByLocal(ch, QStringLiteral("name")), QStringLiteral("val")).toLower());
    }
    auto maxIdOf = [&](const QString &type, const QString &tag, const QString &attr) {
        int m = 0;
        for (QDomElement ch = shared[type].dom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (mpLocalTag(ch) == tag) m = qMax(m, mpAttrLocal(ch, attr).toInt());
        }
        return m;
    };
    int maxAbsNumId = maxIdOf(QStringLiteral("numbering"), QStringLiteral("abstractNum"), QStringLiteral("abstractNumId"));
    int maxNumId = maxIdOf(QStringLiteral("numbering"), QStringLiteral("num"), QStringLiteral("numId"));
    int maxPicBullet = maxIdOf(QStringLiteral("numbering"), QStringLiteral("numPicBullet"), QStringLiteral("numPicBulletId"));
    QHash<QString, int> maxNoteId{{QStringLiteral("footnotes"), maxIdOf(QStringLiteral("footnotes"), QStringLiteral("footnote"), QStringLiteral("id"))},
                                  {QStringLiteral("endnotes"), maxIdOf(QStringLiteral("endnotes"), QStringLiteral("endnote"), QStringLiteral("id"))}};

    QSet<QString> usedBookmarks;
    static const QRegularExpression storyPart(QStringLiteral("wordprocessingml\\.(document|header|footer|footnotes|endnotes|comments)|\\.main\\+xml"));
    auto storyDoms = [&](const AiOoxmlPackage &pkg, const std::function<void(const QDomDocument &)> &f) {
        for (const QString &p : pkg.partPaths()) {
            if (!p.endsWith(QLatin1String(".xml"), Qt::CaseInsensitive) || !storyPart.match(pkg.contentTypes().contentTypeForPart(p)).hasMatch()) continue;
            QDomDocument d;
            if (parseMpDomStrict(pkg.partBytes(p), d, nullptr)) f(d);
        }
    };
    auto bookmarkNames = [&](const QDomDocument &d, QStringList &out) {
        QList<QDomElement> marks;
        collectByLocal(d.documentElement(), QStringLiteral("bookmarkStart"), marks);
        for (const QDomElement &m : marks) out.append(mpAttrLocal(m, QStringLiteral("name")));
    };
    {
        QStringList names;
        storyDoms(basePkg, [&](const QDomDocument &d) { bookmarkNames(d, names); });
        usedBookmarks = QSet<QString>(names.cbegin(), names.cend());
    }

    QDomElement baseBody = childByLocal(baseDocDom.documentElement(), QStringLiteral("body"));
    if (baseBody.isNull()) {
        resOut.error = QStringLiteral("В базовом документе отсутствует w:body.");
        return false;
    }

    // Ensure main content-type matches requested target kind (.docx/.docm/.dotx/.dotm)
    ensureCtOverride(ctDom, QLatin1Char('/') + mainPart, mainContentTypeForKind(outExt), true);

    auto themeFonts = [](const AiOoxmlPackage &pkg, const AiOoxmlPackageAudit &audit) {
        QDomDocument d;
        QStringList out;
        const QString path = partByRelType(pkg, audit, QStringLiteral("theme"));
        if (path.isEmpty() || !parseMpDomStrict(pkg.partBytes(path), d, nullptr)) return out;
        QList<QDomElement> latin;
        collectByLocal(d.documentElement(), QStringLiteral("latin"), latin);
        for (const QDomElement &l : latin) out.append(l.attribute(QStringLiteral("typeface")));
        return out;
    };
    auto usesEvenHeaders = [](const AiOoxmlPackage &pkg, const AiOoxmlPackageAudit &audit) {
        const QString path = partByRelType(pkg, audit, QStringLiteral("settings"));
        QDomDocument d;
        if (path.isEmpty() || !parseMpDomStrict(pkg.partBytes(path), d, nullptr)) return false;
        const QDomElement e = childByLocal(d.documentElement(), QStringLiteral("evenAndOddHeaders"));
        const QString v = mpAttrLocal(e, QStringLiteral("val"));
        return !e.isNull() && v != QLatin1String("0") && v != QLatin1String("false") && v != QLatin1String("off");
    };

    // 3. Append each further document (k = 1..N-1)
    for (int k = 1; k < inputs.size(); ++k) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Слияние отменено пользователем.");
            return false;
        }
        const AiOoxmlPackage &secPkg = inputs.at(k);
        const AiOoxmlPackageAudit secAudit = secPkg.audit();
        const QString secMain = secPkg.mainDocumentPartPath();
        const QString docName = QFileInfo(req.inputPaths.at(k)).fileName();
        QDomDocument secDocDom;
        if (!parseMpDomStrict(secPkg.partBytes(secMain), secDocDom, &domErr)) {
            resOut.error = domErr;
            return false;
        }
        const QString sp = tagPrefix(secDocDom.documentElement());
        if (secDocDom.documentElement().attribute(sp.isEmpty() ? QStringLiteral("xmlns") : QStringLiteral("xmlns:") + sp.chopped(1)) != wordNs) {
            resOut.error = QStringLiteral("Документ '%1' сохранён в другом варианте формата (Strict Open XML). Пересохраните его в Word как обычный .docx и повторите слияние.").arg(docName);
            return false;
        }
        QDomElement secBody = childByLocal(secDocDom.documentElement(), QStringLiteral("body"));
        if (secBody.isNull()) {
            resOut.error = QStringLiteral("В документе '%1' отсутствует w:body.").arg(docName);
            return false;
        }

        RemapMaps maps;
        maps.idAlloc = &idAlloc;
        maps.prefix = sp;

        // 3a. Decide every new identifier first: styles, lists and text refer to each other
        QHash<QString, QDomDocument> secParts;
        for (const QString &t : {QStringLiteral("styles"), QStringLiteral("numbering"), QStringLiteral("footnotes"), QStringLiteral("endnotes"), QStringLiteral("comments")}) {
            const QString path = partByRelType(secPkg, secAudit, t);
            if (path.isEmpty()) continue;
            QDomDocument d;
            if (!parseMpDomStrict(secPkg.partBytes(path), d, &domErr)) {
                resOut.error = QStringLiteral("%1, %2: %3").arg(docName, path, domErr);
                return false;
            }
            secParts.insert(t, d);
        }
        auto each = [&](const QString &type, const QString &tag, const std::function<void(QDomElement)> &f) {
            for (QDomElement ch = secParts.value(type).documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) if (mpLocalTag(ch) == tag) f(ch);
        };
        each(QStringLiteral("numbering"), QStringLiteral("numPicBullet"), [&](const QDomElement &e) { maps.picBulletIds.insert(mpAttrLocal(e, QStringLiteral("numPicBulletId")), QString::number(++maxPicBullet)); });
        each(QStringLiteral("numbering"), QStringLiteral("abstractNum"), [&](const QDomElement &e) { maps.abstractNumIds.insert(mpAttrLocal(e, QStringLiteral("abstractNumId")), QString::number(++maxAbsNumId)); });
        each(QStringLiteral("numbering"), QStringLiteral("num"), [&](const QDomElement &e) { maps.numIds.insert(mpAttrLocal(e, QStringLiteral("numId")), QString::number(++maxNumId)); ++resOut.remappedNumberingCount; });
        auto isSeparator = [](const QDomElement &e) {
            const QString t = mpAttrLocal(e, QStringLiteral("type"));
            return (!t.isEmpty() && t != QLatin1String("normal")) || mpAttrLocal(e, QStringLiteral("id")).toInt() < 0;
        };
        each(QStringLiteral("footnotes"), QStringLiteral("footnote"), [&](const QDomElement &e) { if (!isSeparator(e)) { maps.footnoteIds.insert(mpAttrLocal(e, QStringLiteral("id")), QString::number(++maxNoteId[QStringLiteral("footnotes")])); ++resOut.remappedFootnotesCount; } });
        each(QStringLiteral("endnotes"), QStringLiteral("endnote"), [&](const QDomElement &e) { if (!isSeparator(e)) maps.endnoteIds.insert(mpAttrLocal(e, QStringLiteral("id")), QString::number(++maxNoteId[QStringLiteral("endnotes")])); });
        each(QStringLiteral("comments"), QStringLiteral("comment"), [&](const QDomElement &e) { maps.commentIds.insert(mpAttrLocal(e, QStringLiteral("id")), QString::number(idAlloc.nextCommentId())); ++resOut.remappedCommentsCount; });
        {
            QStringList names;
            storyDoms(secPkg, [&](const QDomDocument &d) { bookmarkNames(d, names); });
            const QSet<QString> own(names.cbegin(), names.cend());
            for (const QString &n : own) {
                QString fresh = n;
                for (int i = k + 1; usedBookmarks.contains(fresh) || (fresh != n && own.contains(fresh)); ++i) {
                    const QString tail = QStringLiteral("_%1").arg(i);
                    fresh = n.left(40 - tail.size()) + tail; // Word allows 40 characters
                }
                if (fresh != n) maps.bookmarkNames.insert(n, fresh);
                usedBookmarks.insert(fresh);
            }
        }

        // Styles: an equal style with an equal ancestry is reused, any other clashing style is imported under a new name
        const QDomElement secStylesRoot = secParts.value(QStringLiteral("styles")).documentElement();
        const QDomElement secDefaults = childByLocal(secStylesRoot, QStringLiteral("docDefaults"));
        const bool sameDefaults = styleFingerprint(secDefaults) == styleFingerprint(baseDefaults);
        QHash<QString, QDomElement> same;
        QString secDefaultParagraph;
        each(QStringLiteral("styles"), QStringLiteral("style"), [&](const QDomElement &e) {
            const QString id = mpAttrLocal(e, QStringLiteral("styleId"));
            const QString def = mpAttrLocal(e, QStringLiteral("default"));
            if ((def == QLatin1String("1") || def == QLatin1String("true")) && mpAttrLocal(e, QStringLiteral("type")) == QLatin1String("paragraph")) secDefaultParagraph = id;
            QList<QDomElement> num;
            collectByLocal(e, QStringLiteral("numPr"), num);
            if (sameDefaults && num.isEmpty() && baseStyles.contains(id) && styleFingerprint(baseStyles.value(id)) == styleFingerprint(e)) same.insert(id, e);
        });
        for (bool changed = true; changed;) {
            changed = false;
            for (const QString &id : same.keys()) {
                for (const QString &ref : {QStringLiteral("basedOn"), QStringLiteral("next"), QStringLiteral("link")}) {
                    const QString t = mpAttrLocal(childByLocal(same.value(id), ref), QStringLiteral("val"));
                    if (!t.isEmpty() && t != id && !same.contains(t)) { same.remove(id); changed = true; break; }
                }
            }
        }
        QList<QDomElement> importedStyles;
        each(QStringLiteral("styles"), QStringLiteral("style"), [&](const QDomElement &e) {
            const QString id = mpAttrLocal(e, QStringLiteral("styleId"));
            if (id.isEmpty() || same.contains(id)) return;
            importedStyles.append(e);
            if (!baseStyles.contains(id)) return;
            QString fresh = QStringLiteral("m%1_%2").arg(k).arg(id);
            while (baseStyles.contains(fresh)) fresh.append(QLatin1Char('x'));
            maps.styleIds.insert(id, fresh);
            ++resOut.remappedStylesCount;
        });
        if (!secDefaultParagraph.isEmpty() && !same.contains(secDefaultParagraph)) {
            maps.defaultParagraphStyle = maps.styleIds.value(secDefaultParagraph, secDefaultParagraph);
        }

        // 3b. Copy a part together with everything its relationships lead to
        QHash<QString, QString> copied;
        auto typeOf = [&](const QString &p) { return secPkg.contentTypes().contentTypeForPart(p); };
        auto relativeTarget = [](const QString &fromPart, const QString &toPart) {
            const QString dir = fromPart.left(fromPart.lastIndexOf(QLatin1Char('/')) + 1);
            return QDir(QLatin1Char('/') + dir).relativeFilePath(QLatin1Char('/') + toPart);
        };
        std::function<QString(const QString &)> copyPart = [&](const QString &src) -> QString {
            if (copied.contains(src)) return copied.value(src);
            const QFileInfo fi(src);
            const QString dir = src.left(src.lastIndexOf(QLatin1Char('/')) + 1);
            QString dst = QStringLiteral("%1m%2_%3").arg(dir).arg(k).arg(fi.fileName());
            for (int n = 2; partMap.contains(dst); ++n) dst = QStringLiteral("%1m%2_%3_%4").arg(dir).arg(k).arg(n).arg(fi.fileName());
            copied.insert(src, dst);
            QByteArray bytes = secPkg.partBytes(src);
            const QString ct = typeOf(src);
            const QString ext = fi.suffix().toLower();
            if (dir.endsWith(QLatin1String("media/")) ) {
                ++resOut.remappedMediaCount;
                ensureCtDefaultExt(ctDom, ext, !ct.isEmpty() ? ct : ext == QLatin1String("png") ? QStringLiteral("image/png") : ext == QLatin1String("jpg") || ext == QLatin1String("jpeg") ? QStringLiteral("image/jpeg") : QStringLiteral("application/octet-stream"));
            } else if (!ct.isEmpty()) {
                ensureCtOverride(ctDom, QLatin1Char('/') + dst, ct);
            }
            if (ct.endsWith(QLatin1String("wordprocessingml.header+xml")) || ct.endsWith(QLatin1String("wordprocessingml.footer+xml"))) {
                QDomDocument d;
                if (parseMpDomStrict(bytes, d, nullptr)) {
                    const QHash<QString, QString> saved = maps.relIds;
                    const QString savedPrefix = maps.prefix;
                    maps.relIds.clear(); // the part keeps its own relationship ids
                    QDomElement r = d.documentElement();
                    maps.prefix = tagPrefix(r);
                    remapElementTree(r, maps);
                    maps.relIds = saved;
                    maps.prefix = savedPrefix;
                    bytes = serializeMpDomUtf8(d);
                }
            }
            partMap.insert(dst, bytes);
            const QString srcRels = relsPathFor(src);
            QDomDocument rd;
            if (secPkg.hasPart(srcRels) && parseMpDomStrict(secPkg.partBytes(srcRels), rd, nullptr)) {
                for (const AiOoxmlRelationship &r : secAudit.relationshipsBySource.value(src)) {
                    if (r.isExternal || !secPkg.hasPart(r.resolvedPartPath)) continue;
                    const QString to = relativeTarget(dst, copyPart(r.resolvedPartPath));
                    for (QDomElement ch = rd.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                        if (ch.attribute(QStringLiteral("Id")) == r.id) ch.setAttribute(QStringLiteral("Target"), to);
                    }
                }
                partMap.insert(relsPathFor(dst), serializeMpDomUtf8(rd));
            }
            return dst;
        };
        auto addRels = [&](const QString &srcPart, const QString &dstPart, QDomDocument &rels, int &lastRid) {
            QHash<QString, QString> ids;
            for (const AiOoxmlRelationship &r : secAudit.relationshipsBySource.value(srcPart)) {
                if (srcPart == secMain && r.type.endsWith(QLatin1String("/vbaProject")) && secPkg.hasPart(r.resolvedPartPath)) {
                    partMap.insert(QStringLiteral("word/vbaProject.bin"), secPkg.partBytes(r.resolvedPartPath));
                    ensureCtDefaultExt(ctDom, QStringLiteral("bin"), QStringLiteral("application/vnd.ms-office.vbaProject"));
                    ensureSingletonDocRel(baseRelsDom, maxRid, r.type, QStringLiteral("vbaProject.bin"));
                    continue;
                }
                if (srcPart == secMain && isSingletonRelType(r.type)) continue;
                QString target = r.target;
                if (!r.isExternal && secPkg.hasPart(r.resolvedPartPath)) target = relativeTarget(dstPart, copyPart(r.resolvedPartPath));
                const QString fresh = allocateNextRid(rels, lastRid);
                ids.insert(r.id, fresh);
                QDomElement rel = rels.createElement(QStringLiteral("Relationship"));
                rel.setAttribute(QStringLiteral("Id"), fresh);
                rel.setAttribute(QStringLiteral("Type"), r.type);
                rel.setAttribute(QStringLiteral("Target"), target);
                if (r.isExternal) rel.setAttribute(QStringLiteral("TargetMode"), QStringLiteral("External"));
                rels.documentElement().appendChild(rel);
            }
            return ids;
        };

        // 3c. Styles
        if (!importedStyles.isEmpty()) {
            Shared &sh = shared[QStringLiteral("styles")];
            const QString pfx = tagPrefix(secStylesRoot);
            const auto ns = uniteRoots(sh.dom.documentElement(), secStylesRoot);
            maps.prefix = pfx;
            const QString defaultPara = maps.defaultParagraphStyle;
            maps.defaultParagraphStyle.clear();
            for (const QDomElement &st : std::as_const(importedStyles)) {
                QDomElement cloned = importElement(sh.dom, st, ns);
                const QString oldId = mpAttrLocal(cloned, QStringLiteral("styleId"));
                const QString newId = maps.styleIds.value(oldId, oldId);
                mpSetAttrLocal(cloned, QStringLiteral("styleId"), pfx + QStringLiteral("styleId"), newId);
                cloned.removeAttribute(pfx + QStringLiteral("default"));
                QDomElement nameEl = childByLocal(cloned, QStringLiteral("name"));
                const QString name = mpAttrLocal(nameEl, QStringLiteral("val"));
                QString freshName = name;
                for (int n = k + 1; !name.isEmpty() && usedStyleNames.contains(freshName.toLower()); ++n) freshName = QStringLiteral("%1 (%2)").arg(name).arg(n);
                if (freshName != name) mpSetAttrLocal(nameEl, QStringLiteral("val"), pfx + QStringLiteral("val"), freshName);
                usedStyleNames.insert(freshName.toLower());
                remapElementTree(cloned, maps);
                const QString type = mpAttrLocal(cloned, QStringLiteral("type"));
                if (type == QLatin1String("paragraph")) {
                    static const QRegularExpression heading(QStringLiteral("^heading ([1-9])$"), QRegularExpression::CaseInsensitiveOption);
                    const auto m = heading.match(name);
                    if (freshName != name && m.hasMatch()) { // a renamed built-in heading keeps its place in the outline
                        QDomElement ppr = styleProps(cloned, false, pfx);
                        if (childByLocal(ppr, QStringLiteral("outlineLvl")).isNull()) {
                            QDomElement o = sh.dom.createElement(pfx + QStringLiteral("outlineLvl"));
                            o.setAttribute(pfx + QStringLiteral("val"), QString::number(m.captured(1).toInt() - 1));
                            insertInSchemaOrder(ppr, o, false);
                        }
                    }
                    if (!sameDefaults && childByLocal(cloned, QStringLiteral("basedOn")).isNull()) writeDefaultsIntoStyle(cloned, secDefaults, baseDefaults, pfx);
                }
                sh.dom.documentElement().appendChild(cloned);
                baseStyles.insert(newId, cloned);
                sh.dirty = true;
            }
            maps.defaultParagraphStyle = defaultPara;
            maps.prefix = sp;
        }

        // 3d. Lists: pictures of bullets, then abstractNum, then num (the order of the schema)
        if (secParts.contains(QStringLiteral("numbering"))) {
            Shared &sh = shared[QStringLiteral("numbering")];
            const QDomElement secRoot = secParts.value(QStringLiteral("numbering")).documentElement();
            const QString pfx = tagPrefix(secRoot);
            const auto ns = uniteRoots(sh.dom.documentElement(), secRoot);
            RemapMaps own = maps;
            own.prefix = pfx;
            own.defaultParagraphStyle.clear();
            own.relIds = addRels(partByRelType(secPkg, secAudit, QStringLiteral("numbering")), sh.path, sh.rels, sh.maxRid);
            sh.relsDirty |= !own.relIds.isEmpty();
            QDomElement root = sh.dom.documentElement();
            const QStringList order{QStringLiteral("numPicBullet"), QStringLiteral("abstractNum"), QStringLiteral("num"), QStringLiteral("numIdMacAtCleanup")};
            for (const auto &t : {std::pair{order.at(0), QStringLiteral("numPicBulletId")}, std::pair{order.at(1), QStringLiteral("abstractNumId")}, std::pair{order.at(2), QStringLiteral("numId")}}) {
                const QHash<QString, QString> &ids = t.first == order.at(0) ? maps.picBulletIds : t.first == order.at(1) ? maps.abstractNumIds : maps.numIds;
                each(QStringLiteral("numbering"), t.first, [&](const QDomElement &e) {
                    QDomElement cloned = importElement(sh.dom, e, ns);
                    remapElementTree(cloned, own);
                    mpSetAttrLocal(cloned, t.second, pfx + t.second, ids.value(mpAttrLocal(e, t.second)));
                    QDomElement nsid = childByLocal(cloned, QStringLiteral("nsid"));
                    if (!nsid.isNull()) { // lists with one nsid are continued by Word as the same list
                        mpSetAttrLocal(nsid, QStringLiteral("val"), pfx + QStringLiteral("val"), QStringLiteral("%1").arg(0x40000000 + maps.abstractNumIds.value(mpAttrLocal(e, t.second)).toInt(), 8, 16, QLatin1Char('0')).toUpper());
                    }
                    QDomElement before;
                    for (QDomElement ch = root.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                        if (order.indexOf(mpLocalTag(ch)) > order.indexOf(t.first)) { before = ch; break; }
                    }
                    if (before.isNull()) root.appendChild(cloned); else root.insertBefore(cloned, before);
                    sh.dirty = true;
                });
            }
        }

        // 3e. Footnotes, endnotes and comments with their own relationships
        for (const auto &t : {std::pair{QStringLiteral("footnotes"), QStringLiteral("footnote")}, std::pair{QStringLiteral("endnotes"), QStringLiteral("endnote")}, std::pair{QStringLiteral("comments"), QStringLiteral("comment")}}) {
            if (!secParts.contains(t.first)) continue;
            Shared &sh = shared[t.first];
            const QDomElement secRoot = secParts.value(t.first).documentElement();
            const auto ns = uniteRoots(sh.dom.documentElement(), secRoot);
            const QHash<QString, QString> bodyRels = maps.relIds;
            maps.relIds = addRels(partByRelType(secPkg, secAudit, t.first), sh.path, sh.rels, sh.maxRid);
            sh.relsDirty |= !maps.relIds.isEmpty();
            maps.prefix = tagPrefix(secRoot);
            const QHash<QString, QString> &ids = t.first == QLatin1String("footnotes") ? maps.footnoteIds : maps.endnoteIds;
            each(t.first, t.second, [&](const QDomElement &e) {
                const QString oldId = mpAttrLocal(e, QStringLiteral("id"));
                if (t.first != QLatin1String("comments") && !ids.contains(oldId)) return; // separators
                QDomElement cloned = importElement(sh.dom, e, ns);
                remapElementTree(cloned, maps);
                if (t.first != QLatin1String("comments")) mpSetAttrLocal(cloned, QStringLiteral("id"), maps.prefix + QStringLiteral("id"), ids.value(oldId));
                sh.dom.documentElement().appendChild(cloned);
                sh.dirty = true;
            });
            maps.relIds = bodyRels;
            maps.prefix = sp;
        }

        // 3f. Relationships of the text, then the text itself
        maps.relIds = addRels(secMain, mainPart, baseRelsDom, maxRid);
        const auto ns = uniteRoots(baseDocDom.documentElement(), secDocDom.documentElement());
        const bool pageBreak = req.pageBreakBefore.value(k, true);
        QDomElement baseSect;
        for (QDomElement ch = baseBody.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (mpLocalTag(ch) == QLatin1String("sectPr")) baseSect = ch;
        }
        QList<QDomElement> secSections;
        collectByLocal(secBody, QStringLiteral("sectPr"), secSections);
        const bool ownSection = req.insertSectionBreakBetweenDocs && !baseSect.isNull();
        if (ownSection) {
            // The section of the previous text ends with its last paragraph; an extra paragraph could add an empty page
            baseBody.removeChild(baseSect);
            QDomElement last = baseBody.lastChildElement();
            QDomElement ppr = childByLocal(last, QStringLiteral("pPr"));
            if (last.tagName() != w + QLatin1String("p") || !childByLocal(ppr, QStringLiteral("sectPr")).isNull()) {
                last = baseDocDom.createElement(w + QStringLiteral("p"));
                baseBody.appendChild(last);
                ppr = QDomElement();
            }
            if (ppr.isNull()) {
                ppr = baseDocDom.createElement(w + QStringLiteral("pPr"));
                last.insertBefore(ppr, last.firstChild());
            }
            const QDomElement change = childByLocal(ppr, QStringLiteral("pPrChange"));
            if (change.isNull()) ppr.appendChild(baseSect); else ppr.insertBefore(baseSect, change);
        } else if (pageBreak) {
            QDomElement p = baseDocDom.createElement(w + QStringLiteral("p"));
            QDomElement r = baseDocDom.createElement(w + QStringLiteral("r"));
            QDomElement br = baseDocDom.createElement(w + QStringLiteral("br"));
            br.setAttribute(w + QStringLiteral("type"), QStringLiteral("page"));
            r.appendChild(br);
            p.appendChild(r);
            if (baseSect.isNull()) baseBody.appendChild(p); else baseBody.insertBefore(p, baseSect);
        }
        if (ownSection) {
            QDomElement first = secSections.isEmpty() ? QDomElement() : secSections.first();
            if (first.isNull()) {
                first = secDocDom.createElement(sp + QStringLiteral("sectPr"));
                secBody.appendChild(first);
                secSections.append(first);
            }
            QDomElement type = childByLocal(first, QStringLiteral("type"));
            const bool continuous = mpAttrLocal(type, QStringLiteral("val")) == QLatin1String("continuous");
            if (pageBreak ? continuous : !continuous) {
                if (type.isNull()) {
                    type = secDocDom.createElement(sp + QStringLiteral("type"));
                    QDomElement before;
                    static const QSet<QString> earlier{QStringLiteral("headerReference"), QStringLiteral("footerReference"), QStringLiteral("footnotePr"), QStringLiteral("endnotePr")};
                    for (QDomElement ch = first.firstChildElement(); !ch.isNull() && before.isNull(); ch = ch.nextSiblingElement()) if (!earlier.contains(mpLocalTag(ch))) before = ch;
                    if (before.isNull()) first.appendChild(type); else first.insertBefore(type, before);
                }
                mpSetAttrLocal(type, QStringLiteral("val"), sp + QStringLiteral("val"), pageBreak ? QStringLiteral("nextPage") : QStringLiteral("continuous"));
            }
            QList<QDomElement> refs, baseRefs;
            for (const char *t : {"headerReference", "footerReference"}) {
                collectByLocal(first, QLatin1String(t), refs);
                collectByLocal(baseBody, QLatin1String(t), baseRefs);
            }
            if (refs.isEmpty() && !baseRefs.isEmpty()) {
                resOut.warnings.append(QStringLiteral("У документа '%1' нет своих колонтитулов: на его листах действуют колонтитулы предыдущего документа.").arg(docName));
            }
        }

        for (QDomElement ch = secBody.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (!ownSection && !baseSect.isNull() && mpLocalTag(ch) == QLatin1String("sectPr")) continue; // the first document's page stays
            QDomElement cloned = importElement(baseDocDom, ch, ns);
            remapElementTree(cloned, maps);
            if (!ownSection && !baseSect.isNull()) baseBody.insertBefore(cloned, baseSect); else baseBody.appendChild(cloned);
        }
        resOut.remappedDrawingsCount += maps.remappedDrawings;

        // 3g. What cannot be carried over is said
        const QStringList fontsA = themeFonts(basePkg, baseAudit), fontsB = themeFonts(secPkg, secAudit);
        if (!fontsB.isEmpty() && fontsA != fontsB) resOut.warnings.append(QStringLiteral("Шрифты темы документа '%1' отличаются от первого документа: текст со шрифтом темы изменит вид.").arg(docName));
        if (usesEvenHeaders(basePkg, baseAudit) != usesEvenHeaders(secPkg, secAudit)) resOut.warnings.append(QStringLiteral("Разные колонтитулы чётных и нечётных страниц включены не во всех документах; действует настройка первого, проверьте '%1'.").arg(docName));
        if (!partByRelType(secPkg, secAudit, QStringLiteral("commentsExtended")).isEmpty()) resOut.warnings.append(QStringLiteral("Примечания документа '%1' перенесены без признаков «ответ» и «решено».").arg(docName));
    }

    // 4. Finalize updated XML parts into partMap
    partMap.insert(mainPart, serializeMpDomUtf8(baseDocDom));
    for (Shared &sh : shared) {
        if (!sh.dirty) continue;
        partMap.insert(sh.path, serializeMpDomUtf8(sh.dom));
        if (sh.relsDirty) partMap.insert(relsPathFor(sh.path), serializeMpDomUtf8(sh.rels));
        ensureCtOverride(ctDom, QLatin1Char('/') + sh.path, QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.%1+xml").arg(sh.type));
        ensureSingletonDocRel(baseRelsDom, maxRid, QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/") + sh.type, QFileInfo(sh.path).fileName());
    }
    partMap.insert(relsPathFor(mainPart), serializeMpDomUtf8(baseRelsDom));
    partMap.insert(QStringLiteral("[Content_Types].xml"), serializeMpDomUtf8(ctDom));

    QList<QPair<QString, QByteArray>> zipEntries;
    zipEntries.reserve(partMap.size());
    zipEntries.append({QStringLiteral("[Content_Types].xml"), partMap.take(QStringLiteral("[Content_Types].xml"))});
    for (auto it = partMap.constBegin(); it != partMap.constEnd(); ++it) {
        zipEntries.append({it.key(), it.value()});
    }

    // 5. Write beside the target, verify, and only then replace it
    QDir().mkpath(QFileInfo(req.outputPath).absolutePath());
    const QString draft = req.outputPath + QStringLiteral(".merge.tmp.") + outExt;
    QFile::remove(draft);
    auto fail = [&](const QString &message) {
        QFile::remove(draft);
        resOut.error = message;
        return false;
    };
    if (!AiCadOfficeEngine::writeStoreZip(draft, zipEntries)) {
        return fail(QStringLiteral("Не удалось записать объединённый Word-файл: %1").arg(req.outputPath));
    }
    {
        AiOoxmlPackage outPkg;
        QString openErr;
        if (!outPkg.open(draft, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) return fail(openErr);
        resOut.packageAudit = outPkg.audit();
        if (!resOut.packageAudit.ok) {
            return fail(QStringLiteral("Объединённый пакет не прошёл аудит связей: %1").arg(resOut.packageAudit.errors.join(QStringLiteral("; "))));
        }
        // Repeated drawing ids are normal in Word files; comments and bookmarks must be unique unless a source already broke this
        auto structural = [](const AiOoxmlPackage &pkg) {
            AiOoxmlIdAllocator a;
            a.scanPackage(pkg);
            int n = 0;
            for (const auto &c : a.collisions()) n += c.scope == AiOoxmlIdAllocator::Scope::Comment || c.scope == AiOoxmlIdAllocator::Scope::Bookmark;
            return n;
        };
        int before = 0;
        for (const AiOoxmlPackage &p : inputs) before += structural(p);
        if (structural(outPkg) > before) return fail(QStringLiteral("После слияния обнаружены повторяющиеся номера примечаний или закладок."));
    }
    if (QFileInfo::exists(req.outputPath) && !QFile::remove(req.outputPath)) {
        return fail(QStringLiteral("Не удалось заменить файл %1: возможно, он открыт в другой программе.").arg(req.outputPath));
    }
    if (!QFile::rename(draft, req.outputPath)) return fail(QStringLiteral("Не удалось записать объединённый Word-файл: %1").arg(req.outputPath));

    resOut.ok = true;
    return true;
}
