#pragma once

/// Helpers for WordprocessingML shared by the merge and redline engines. Internal: not part of the exported interface.

#include "AiOoxmlPackage.h"

#include <QDomDocument>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

namespace AiWordXml {

inline QString mpLocalTag(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int c = t.indexOf(QLatin1Char(':'));
    return c >= 0 ? t.mid(c + 1) : t;
}

inline QString mpAttrLocal(const QDomElement &el, const QString &localName)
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

inline void mpSetAttrLocal(QDomElement &el, const QString &localName, const QString &defaultQualified, const QString &value)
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

inline QByteArray serializeMpDomUtf8(const QDomDocument &dom)
{
    QByteArray raw = dom.toByteArray(-1);
    if (!raw.trimmed().startsWith("<?xml")) {
        raw.prepend("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n");
    }
    return raw;
}

inline bool parseMpDomStrict(const QByteArray &xmlBytes, QDomDocument &domOut, QString *errOut)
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

inline int scanMaxRid(const QDomDocument &relsDom)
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

inline QString tagPrefix(const QDomElement &root)
{
    const int c = root.tagName().indexOf(QLatin1Char(':'));
    return c > 0 ? root.tagName().left(c + 1) : QString();
}

inline QDomElement childByLocal(const QDomElement &parent, const QString &local)
{
    for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) == local) return ch;
    }
    return {};
}

inline void collectByLocal(const QDomElement &el, const QString &local, QList<QDomElement> &out)
{
    if (mpLocalTag(el) == local) out.append(el);
    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) collectByLocal(ch, local, out);
}

/// Declares on the base root the namespaces of the second one; returns those that clash and must go on each copied element.
inline QList<QPair<QString, QString>> uniteRoots(QDomElement baseRoot, const QDomElement &secRoot)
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

inline QDomElement importElement(QDomDocument &target, const QDomElement &el, const QList<QPair<QString, QString>> &ns)
{
    QDomElement c = target.importNode(el, true).toElement();
    for (const auto &n : ns) if (!c.hasAttribute(n.first)) c.setAttribute(n.first, n.second);
    return c;
}

inline QString relsPathFor(const QString &part)
{
    const int cut = part.lastIndexOf(QLatin1Char('/'));
    return part.left(cut + 1) + QStringLiteral("_rels/") + part.mid(cut + 1) + QStringLiteral(".rels");
}

/// The part that the given relationship of the main part names, or an empty string.
inline QString partByRelType(const AiOoxmlPackage &pkg, const AiOoxmlPackageAudit &audit, const QString &typeSuffix)
{
    for (const AiOoxmlRelationship &r : audit.relationshipsBySource.value(pkg.mainDocumentPartPath())) {
        if (!r.isExternal && r.type.endsWith(QLatin1Char('/') + typeSuffix) && pkg.hasPart(r.resolvedPartPath)) return r.resolvedPartPath;
    }
    return {};
}

/// Order of the paragraph and run properties used when defaults of the second document are written into its styles.
inline int schemaPlace(const QString &tag, bool run)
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

inline void insertInSchemaOrder(QDomElement &props, const QDomElement &child, bool run)
{
    const int place = schemaPlace(mpLocalTag(child), run);
    for (QDomElement ch = props.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (schemaPlace(mpLocalTag(ch), run) > place) { props.insertBefore(child, ch); return; }
    }
    props.appendChild(child);
}

} // namespace AiWordXml
