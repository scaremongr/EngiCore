#include "AiWordProEngine.h"
#include "documents/AiOoxmlPackage.h"
#include "AiCadOfficeEngine.h"
#include "AiHostBridge.h"
#include "AiOoxmlArchive.h"
#include "AiToolCancellation.h"
#include "documents/AiWordDocumentModel.h"
#include "documents/AiWordEditEngine.h"
#include "documents/AiWordPackageMerger.h"
#include "documents/AiWordReviewEngine.h"
#include "documents/AiWordSchemaAndIds.h"
#include "documents/AiWordStructureEditor.h"

#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace {

QString extractElemText(const QDomElement &elem)
{
    QString out;
    const QDomNodeList tNodes = elem.elementsByTagName(QStringLiteral("w:t"));
    for (int i = 0; i < tNodes.count(); ++i) {
        out += tNodes.at(i).toElement().text();
    }
    return out;
}

int detectHeadingLevel(const QDomElement &pElem, const QHash<QString, int> *hostStyleLevels = nullptr)
{
    const QDomElement pPr = pElem.firstChildElement(QStringLiteral("w:pPr"));
    if (!pPr.isNull()) {
        const QDomElement pStyle = pPr.firstChildElement(QStringLiteral("w:pStyle"));
        if (!pStyle.isNull()) {
            const QString val = pStyle.attribute(QStringLiteral("w:val")).trimmed();
            if (hostStyleLevels && hostStyleLevels->contains(val)) {
                return hostStyleLevels->value(val);
            }
            static const QRegularExpression reStyle(QStringLiteral("^(?:Heading|Заголовок|Title)\\s*(\\d)?$"),
                                                    QRegularExpression::CaseInsensitiveOption);
            const auto m = reStyle.match(val);
            if (m.hasMatch()) {
                return m.captured(1).isEmpty() ? 1 : qBound(1, m.captured(1).toInt(), 6);
            }
        }
        const QDomElement outLvl = pPr.firstChildElement(QStringLiteral("w:outlineLvl"));
        if (!outLvl.isNull()) {
            bool ok = false;
            const int lvl = outLvl.attribute(QStringLiteral("w:val")).toInt(&ok);
            if (ok && lvl >= 0 && lvl <= 5) return lvl + 1;
        }
    }

    // Heuristic for unstyled GOST headings: short bold centered/numbered single-line paragraph
    const QString txt = extractElemText(pElem).trimmed();
    if (txt.isEmpty() || txt.size() > 140 || txt.endsWith('.')) return 0;
    const QDomNodeList rList = pElem.elementsByTagName(QStringLiteral("w:r"));
    bool hasBold = false;
    for (int i = 0; i < rList.count(); ++i) {
        const QDomElement rPr = rList.at(i).toElement().firstChildElement(QStringLiteral("w:rPr"));
        if (!rPr.isNull() && !rPr.firstChildElement(QStringLiteral("w:b")).isNull()) {
            hasBold = true;
            break;
        }
    }
    if (!hasBold) return 0;
    static const QRegularExpression reNum3(QStringLiteral("^\\d+\\.\\d+\\.\\d+\\.?\\s+\\S"));
    static const QRegularExpression reNum2(QStringLiteral("^\\d+\\.\\d+\\.?\\s+\\S"));
    static const QRegularExpression reNum1(QStringLiteral("^\\d+\\.\\s+\\S"));
    if (reNum3.match(txt).hasMatch()) return 3;
    if (reNum2.match(txt).hasMatch()) return 2;
    if (reNum1.match(txt).hasMatch()) return 1;
    // Centered bold short title
    if (!pPr.isNull()) {
        const QDomElement jc = pPr.firstChildElement(QStringLiteral("w:jc"));
        if (jc.attribute(QStringLiteral("w:val")) == QStringLiteral("center") && txt.size() <= 90) {
            return 1;
        }
    }
    return 0;
}

struct HostHeadingStyles {
    QHash<int, QString> levelToStyleId; // 1..6 -> host w:styleId
    QHash<QString, int> styleIdToLevel; // host w:styleId -> 1..6
};

HostHeadingStyles loadHostHeadingStyles(const QString &workDir)
{
    HostHeadingStyles hs;
    QFile sf(workDir + QStringLiteral("/word/styles.xml"));
    QDomDocument sdom;
    if (!sf.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContentPreserveSpaces(sdom, &sf)) {
        return hs;
    }
    static const QRegularExpression reName(QStringLiteral("^(?:heading|заголовок)\\s*(\\d)$"),
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reId(QStringLiteral("^(?:Heading|Заголовок)\\s*(\\d)$"),
                                         QRegularExpression::CaseInsensitiveOption);
    const QDomNodeList styles = sdom.elementsByTagName(QStringLiteral("w:style"));
    for (int i = 0; i < styles.count(); ++i) {
        const QDomElement st = styles.at(i).toElement();
        if (st.attribute(QStringLiteral("w:type")) != QStringLiteral("paragraph")) continue;
        const QString styleId = st.attribute(QStringLiteral("w:styleId")).trimmed();
        if (styleId.isEmpty()) continue;
        int lvl = 0;
        const QDomElement nameEl = st.firstChildElement(QStringLiteral("w:name"));
        if (!nameEl.isNull()) {
            const auto mn = reName.match(nameEl.attribute(QStringLiteral("w:val")).trimmed());
            if (mn.hasMatch()) lvl = qBound(1, mn.captured(1).toInt(), 6);
        }
        if (lvl == 0) {
            const auto mi = reId.match(styleId);
            if (mi.hasMatch()) lvl = qBound(1, mi.captured(1).toInt(), 6);
        }
        if (lvl == 0) {
            const QDomElement ol = st.firstChildElement(QStringLiteral("w:pPr")).firstChildElement(QStringLiteral("w:outlineLvl"));
            if (!ol.isNull()) {
                bool ok = false;
                const int ov = ol.attribute(QStringLiteral("w:val")).toInt(&ok);
                if (ok && ov >= 0 && ov <= 5) lvl = ov + 1;
            }
        }
        if (lvl > 0) {
            hs.styleIdToLevel.insert(styleId, lvl);
            if (!hs.levelToStyleId.contains(lvl)) {
                hs.levelToStyleId.insert(lvl, styleId);
            }
        }
    }
    return hs;
}

void remapInsertedHeadingStyles(const QList<QDomNode> &nodes, const HostHeadingStyles &hs)
{
    if (hs.levelToStyleId.isEmpty()) return;
    static const QRegularExpression reHeading(QStringLiteral("^Heading(\\d)$"), QRegularExpression::CaseInsensitiveOption);
    for (const QDomNode &n : nodes) {
        if (!n.isElement()) continue;
        const QDomElement el = n.toElement();
        if (el.tagName() != QStringLiteral("w:p")) continue;
        QDomElement pStyle = el.firstChildElement(QStringLiteral("w:pPr")).firstChildElement(QStringLiteral("w:pStyle"));
        if (pStyle.isNull()) continue;
        const auto m = reHeading.match(pStyle.attribute(QStringLiteral("w:val")).trimmed());
        if (!m.hasMatch()) continue;
        const int lvl = m.captured(1).toInt();
        const QString hostId = hs.levelToStyleId.value(lvl);
        if (!hostId.isEmpty()) {
            pStyle.setAttribute(QStringLiteral("w:val"), hostId);
        }
    }
}

int cellGridSpan(const QDomElement &tc)
{
    const QDomElement gs = tc.firstChildElement(QStringLiteral("w:tcPr")).firstChildElement(QStringLiteral("w:gridSpan"));
    if (gs.isNull()) return 1;
    bool ok = false;
    const int val = gs.attribute(QStringLiteral("w:val")).toInt(&ok);
    return (ok && val > 1) ? val : 1;
}

bool isVMergeContinuation(const QDomElement &tc)
{
    const QDomElement vm = tc.firstChildElement(QStringLiteral("w:tcPr")).firstChildElement(QStringLiteral("w:vMerge"));
    if (vm.isNull()) return false;
    return vm.attribute(QStringLiteral("w:val")).compare(QStringLiteral("restart"), Qt::CaseInsensitive) != 0;
}

QDomElement findCellAtVisualCol(const QDomElement &tr, int targetCol, bool *wasVMergeContOut = nullptr)
{
    if (wasVMergeContOut) *wasVMergeContOut = false;
    int visCol = 0;
    for (QDomElement tc = tr.firstChildElement(QStringLiteral("w:tc")); !tc.isNull(); tc = tc.nextSiblingElement(QStringLiteral("w:tc"))) {
        const int span = cellGridSpan(tc);
        if (targetCol >= visCol && targetCol < visCol + span) {
            if (wasVMergeContOut) *wasVMergeContOut = isVMergeContinuation(tc);
            return tc;
        }
        visCol += span;
    }
    return QDomElement();
}

QList<QDomElement> directBodyElements(const QDomElement &body)
{
    QList<QDomElement> elems;
    for (QDomElement ch = body.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (ch.tagName() == QStringLiteral("w:sectPr")) continue;
        elems.append(ch);
    }
    return elems;
}

// Identifies body element indices belonging to a Table of Contents field (between fldChar begin TOC and fldChar end)
QSet<int> findTocElementIndices(const QList<QDomElement> &elems)
{
    QSet<int> tocIdx;
    bool inToc = false;
    for (int i = 0; i < elems.size(); ++i) {
        const QDomElement &el = elems[i];
        if (el.tagName() != QStringLiteral("w:p")) continue;
        const QDomNodeList instrs = el.elementsByTagName(QStringLiteral("w:instrText"));
        for (int k = 0; k < instrs.count(); ++k) {
            if (instrs.at(k).toElement().text().contains(QStringLiteral("TOC"), Qt::CaseInsensitive)) {
                inToc = true;
                break;
            }
        }
        if (inToc) tocIdx.insert(i);
        const QDomNodeList fcs = el.elementsByTagName(QStringLiteral("w:fldChar"));
        for (int k = 0; k < fcs.count(); ++k) {
            if (fcs.at(k).toElement().attribute(QStringLiteral("w:fldCharType")) == QStringLiteral("end")) {
                inToc = false;
            }
        }
    }
    return tocIdx;
}

int findHeadingElementIndex(const QList<QDomElement> &elems,
                            const QString &headingMatch,
                            int *outLevel = nullptr,
                            const QHash<QString, int> *hostStyleLevels = nullptr)
{
    const QSet<int> tocIndices = findTocElementIndices(elems);
    auto elemHeadingLevel = [&](const QDomElement &el) -> int {
        if (el.tagName() == QStringLiteral("w:p")) return detectHeadingLevel(el, hostStyleLevels);
        if (el.tagName() == QStringLiteral("w:sdt")) {
            const QDomElement sdtContent = el.firstChildElement(QStringLiteral("w:sdtContent"));
            const QDomElement firstP = sdtContent.firstChildElement(QStringLiteral("w:p"));
            if (!firstP.isNull()) return detectHeadingLevel(firstP, hostStyleLevels);
        }
        return 0;
    };
    // Pass 1: real headings (detectHeadingLevel > 0) outside TOC
    for (int i = 0; i < elems.size(); ++i) {
        if (tocIndices.contains(i)) continue;
        const QString tag = elems[i].tagName();
        if (tag != QStringLiteral("w:p") && tag != QStringLiteral("w:sdt")) continue;
        const int lvl = elemHeadingLevel(elems[i]);
        if (lvl > 0 && extractElemText(elems[i]).contains(headingMatch, Qt::CaseInsensitive)) {
            if (outLevel) *outLevel = lvl;
            return i;
        }
    }
    // Pass 2: fallback to any non-TOC paragraph/SDT matching the text
    for (int i = 0; i < elems.size(); ++i) {
        if (tocIndices.contains(i)) continue;
        const QString tag = elems[i].tagName();
        if (tag != QStringLiteral("w:p") && tag != QStringLiteral("w:sdt")) continue;
        if (extractElemText(elems[i]).contains(headingMatch, Qt::CaseInsensitive)) {
            if (outLevel) *outLevel = qMax(1, elemHeadingLevel(elems[i]));
            return i;
        }
    }
    return -1;
}

void ensureDocumentNamespaces(QDomElement &docRoot)
{
    if (docRoot.isNull()) return;
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:w")))
        docRoot.setAttribute(QStringLiteral("xmlns:w"), QStringLiteral("http://schemas.openxmlformats.org/wordprocessingml/2006/main"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:r")))
        docRoot.setAttribute(QStringLiteral("xmlns:r"), QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:wp")))
        docRoot.setAttribute(QStringLiteral("xmlns:wp"), QStringLiteral("http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:m")))
        docRoot.setAttribute(QStringLiteral("xmlns:m"), QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/math"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:a")))
        docRoot.setAttribute(QStringLiteral("xmlns:a"), QStringLiteral("http://schemas.openxmlformats.org/drawingml/2006/main"));
    if (!docRoot.hasAttribute(QStringLiteral("xmlns:pic")))
        docRoot.setAttribute(QStringLiteral("xmlns:pic"), QStringLiteral("http://schemas.openxmlformats.org/drawingml/2006/picture"));
}

QList<QDomNode> parseFragmentNodes(QDomDocument &targetDom, const QString &fragmentXml)
{
    QList<QDomNode> out;
    if (fragmentXml.trimmed().isEmpty()) return out;
    const QString wrapped = QStringLiteral(
        "<w:root xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">") +
        fragmentXml + QStringLiteral("</w:root>");
    QDomDocument tmp;
    if (!AiOoxmlPackage::setDomContentPreserveSpaces(tmp, wrapped)) return out;
    const QDomElement root = tmp.documentElement();
    for (QDomNode n = root.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (n.isElement()) out.append(targetDom.importNode(n, true));
    }
    return out;
}

void setCellTextPreservingStyle(QDomDocument &dom, QDomElement &tc, const QString &newText)
{
    const QStringList lines = newText.split('\n');
    QList<QDomElement> existingPs;
    for (QDomElement p = tc.firstChildElement(QStringLiteral("w:p")); !p.isNull(); p = p.nextSiblingElement(QStringLiteral("w:p"))) {
        existingPs.append(p);
    }
    QDomElement templatePPr;
    QDomElement templateRPr;
    if (!existingPs.isEmpty()) {
        templatePPr = existingPs.first().firstChildElement(QStringLiteral("w:pPr")).cloneNode(true).toElement();
        const QDomElement firstR = existingPs.first().firstChildElement(QStringLiteral("w:r"));
        if (!firstR.isNull()) templateRPr = firstR.firstChildElement(QStringLiteral("w:rPr")).cloneNode(true).toElement();
    }

    auto setSingleParaText = [&](QDomElement &p, const QString &ln) {
        // Keep <w:pPr>, <w:bookmarkStart>, <w:bookmarkEnd>, <w:fldSimple>, etc. intact; update existing text runs in place.
        const QDomNodeList tNodes = p.elementsByTagName(QStringLiteral("w:t"));
        if (tNodes.count() > 0) {
            QDomElement t0 = tNodes.at(0).toElement();
            t0.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
            while (t0.hasChildNodes()) t0.removeChild(t0.firstChild());
            t0.appendChild(dom.createTextNode(ln));
            for (int k = 1; k < tNodes.count(); ++k) {
                QDomElement ex = tNodes.at(k).toElement();
                while (ex.hasChildNodes()) ex.removeChild(ex.firstChild());
            }
            return;
        }
        QDomElement r = dom.createElement(QStringLiteral("w:r"));
        if (!templateRPr.isNull()) r.appendChild(templateRPr.cloneNode(true));
        QDomElement t = dom.createElement(QStringLiteral("w:t"));
        t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        t.appendChild(dom.createTextNode(ln));
        r.appendChild(t);
        p.appendChild(r);
    };

    for (int i = 0; i < lines.size(); ++i) {
        if (i < existingPs.size()) {
            setSingleParaText(existingPs[i], lines[i]);
        } else {
            QDomElement p = dom.createElement(QStringLiteral("w:p"));
            if (!templatePPr.isNull()) p.appendChild(templatePPr.cloneNode(true));
            setSingleParaText(p, lines[i]);
            tc.appendChild(p);
        }
    }
    // Only remove surplus trailing paragraphs if they carry no bookmarks/fields
    for (int i = lines.size(); i < existingPs.size(); ++i) {
        QDomElement p = existingPs[i];
        const bool hasKeepNodes = !p.elementsByTagName(QStringLiteral("w:bookmarkStart")).isEmpty()
                               || !p.elementsByTagName(QStringLiteral("w:bookmarkEnd")).isEmpty()
                               || !p.elementsByTagName(QStringLiteral("w:fldChar")).isEmpty()
                               || !p.elementsByTagName(QStringLiteral("w:fldSimple")).isEmpty();
        if (hasKeepNodes) {
            setSingleParaText(p, QString());
        } else {
            tc.removeChild(p);
        }
    }
}

void ensureContentTypeOverride(const QString &workDir, const QString &partName, const QString &contentType)
{
    const QString ctPath = workDir + QStringLiteral("/[Content_Types].xml");
    QDomDocument dom;
    {
        QFile f(ctPath);
        if (!f.open(QIODevice::ReadOnly) || !dom.setContent(&f)) return;
    }
    QDomElement root = dom.documentElement();
    const QDomNodeList overrides = root.elementsByTagName(QStringLiteral("Override"));
    for (int i = 0; i < overrides.count(); ++i) {
        if (overrides.at(i).toElement().attribute(QStringLiteral("PartName")).compare(partName, Qt::CaseInsensitive) == 0) {
            return;
        }
    }
    QDomElement ov = dom.createElement(QStringLiteral("Override"));
    ov.setAttribute(QStringLiteral("PartName"), partName);
    ov.setAttribute(QStringLiteral("ContentType"), contentType);
    root.appendChild(ov);
    QFile f(ctPath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(dom.toByteArray(-1));
    }
}

void ensureContentTypeDefault(const QString &workDir, const QString &ext, const QString &contentType)
{
    const QString ctPath = workDir + QStringLiteral("/[Content_Types].xml");
    QDomDocument dom;
    {
        QFile f(ctPath);
        if (!f.open(QIODevice::ReadOnly) || !dom.setContent(&f)) return;
    }
    QDomElement root = dom.documentElement();
    const QDomNodeList defs = root.elementsByTagName(QStringLiteral("Default"));
    for (int i = 0; i < defs.count(); ++i) {
        if (defs.at(i).toElement().attribute(QStringLiteral("Extension")).compare(ext, Qt::CaseInsensitive) == 0) {
            return;
        }
    }
    QDomElement d = dom.createElement(QStringLiteral("Default"));
    d.setAttribute(QStringLiteral("Extension"), ext);
    d.setAttribute(QStringLiteral("ContentType"), contentType);
    root.insertBefore(d, root.firstChild());
    QFile f(ctPath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(dom.toByteArray(-1));
    }
}

QString ensureRelationship(const QString &relsPath, const QString &relType, const QString &target)
{
    QDir().mkpath(QFileInfo(relsPath).absolutePath());
    QDomDocument dom;
    if (QFileInfo::exists(relsPath)) {
        QFile f(relsPath);
        if (f.open(QIODevice::ReadOnly)) dom.setContent(&f);
    }
    if (dom.documentElement().isNull()) {
        dom.setContent(QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>"));
    }
    QDomElement root = dom.documentElement();
    const QDomNodeList rels = root.elementsByTagName(QStringLiteral("Relationship"));
    int maxId = 10;
    static const QRegularExpression reId(QStringLiteral("^rId(\\d+)$"));
    for (int i = 0; i < rels.count(); ++i) {
        const QDomElement el = rels.at(i).toElement();
        if (el.attribute(QStringLiteral("Type")) == relType &&
            el.attribute(QStringLiteral("Target")).compare(target, Qt::CaseInsensitive) == 0) {
            return el.attribute(QStringLiteral("Id"));
        }
        const auto m = reId.match(el.attribute(QStringLiteral("Id")));
        if (m.hasMatch()) maxId = qMax(maxId, m.captured(1).toInt() + 1);
    }
    const QString newId = QStringLiteral("rId%1").arg(maxId);
    QDomElement rel = dom.createElement(QStringLiteral("Relationship"));
    rel.setAttribute(QStringLiteral("Id"), newId);
    rel.setAttribute(QStringLiteral("Type"), relType);
    rel.setAttribute(QStringLiteral("Target"), target);
    root.appendChild(rel);
    QFile f(relsPath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(dom.toByteArray(-1));
    }
    return newId;
}

// ---------- Universal OOXML Formatting Helpers (ECMA-376 strict child order) ----------

QString normColorHex(QString s, bool treatWhiteAsEmpty = false)
{
    s = s.trimmed();
    if (s.startsWith(QChar('#'))) s.remove(0, 1);
    const QString low = s.toLower();
    if (low.isEmpty() || low == QStringLiteral("none") || low == QStringLiteral("transparent") ||
        (treatWhiteAsEmpty && (low == QStringLiteral("white") || low == QStringLiteral("ffffff") ||
                               low == QStringLiteral("fff") || low == QStringLiteral("белый")))) {
        return QString();
    }
    if (low == QStringLiteral("auto")) return QStringLiteral("auto");
    static const QHash<QString, QString> kColors = {
        {QStringLiteral("black"), QStringLiteral("000000")},
        {QStringLiteral("черный"), QStringLiteral("000000")},
        {QStringLiteral("чёрный"), QStringLiteral("000000")},
        {QStringLiteral("white"), QStringLiteral("FFFFFF")},
        {QStringLiteral("белый"), QStringLiteral("FFFFFF")},
        {QStringLiteral("red"), QStringLiteral("FF0000")},
        {QStringLiteral("красный"), QStringLiteral("FF0000")},
        {QStringLiteral("darkred"), QStringLiteral("C00000")},
        {QStringLiteral("dark_red"), QStringLiteral("C00000")},
        {QStringLiteral("dark-red"), QStringLiteral("C00000")},
        {QStringLiteral("темно-красный"), QStringLiteral("C00000")},
        {QStringLiteral("тёмно-красный"), QStringLiteral("C00000")},
        {QStringLiteral("green"), QStringLiteral("008000")},
        {QStringLiteral("зеленый"), QStringLiteral("008000")},
        {QStringLiteral("зелёный"), QStringLiteral("008000")},
        {QStringLiteral("darkgreen"), QStringLiteral("006400")},
        {QStringLiteral("dark_green"), QStringLiteral("006400")},
        {QStringLiteral("dark-green"), QStringLiteral("006400")},
        {QStringLiteral("темно-зеленый"), QStringLiteral("006400")},
        {QStringLiteral("тёмно-зелёный"), QStringLiteral("006400")},
        {QStringLiteral("blue"), QStringLiteral("0000FF")},
        {QStringLiteral("синий"), QStringLiteral("0000FF")},
        {QStringLiteral("darkblue"), QStringLiteral("1F4E79")},
        {QStringLiteral("dark_blue"), QStringLiteral("1F4E79")},
        {QStringLiteral("dark-blue"), QStringLiteral("1F4E79")},
        {QStringLiteral("navy"), QStringLiteral("1F4E79")},
        {QStringLiteral("темно-синий"), QStringLiteral("1F4E79")},
        {QStringLiteral("тёмно-синий"), QStringLiteral("1F4E79")},
        {QStringLiteral("cyan"), QStringLiteral("00B0F0")},
        {QStringLiteral("aqua"), QStringLiteral("00B0F0")},
        {QStringLiteral("голубой"), QStringLiteral("00B0F0")},
        {QStringLiteral("yellow"), QStringLiteral("FFFF00")},
        {QStringLiteral("желтый"), QStringLiteral("FFFF00")},
        {QStringLiteral("жёлтый"), QStringLiteral("FFFF00")},
        {QStringLiteral("orange"), QStringLiteral("ED7D31")},
        {QStringLiteral("оранжевый"), QStringLiteral("ED7D31")},
        {QStringLiteral("purple"), QStringLiteral("7030A0")},
        {QStringLiteral("violet"), QStringLiteral("7030A0")},
        {QStringLiteral("фиолетовый"), QStringLiteral("7030A0")},
        {QStringLiteral("magenta"), QStringLiteral("FF00FF")},
        {QStringLiteral("pink"), QStringLiteral("FF00FF")},
        {QStringLiteral("розовый"), QStringLiteral("FF00FF")},
        {QStringLiteral("пурпурный"), QStringLiteral("FF00FF")},
        {QStringLiteral("gray"), QStringLiteral("808080")},
        {QStringLiteral("grey"), QStringLiteral("808080")},
        {QStringLiteral("серый"), QStringLiteral("808080")},
        {QStringLiteral("lightgray"), QStringLiteral("D9D9D9")},
        {QStringLiteral("lightgrey"), QStringLiteral("D9D9D9")},
        {QStringLiteral("light_gray"), QStringLiteral("D9D9D9")},
        {QStringLiteral("light-gray"), QStringLiteral("D9D9D9")},
        {QStringLiteral("светло-серый"), QStringLiteral("D9D9D9")},
        {QStringLiteral("darkgray"), QStringLiteral("595959")},
        {QStringLiteral("darkgrey"), QStringLiteral("595959")},
        {QStringLiteral("dark_gray"), QStringLiteral("595959")},
        {QStringLiteral("dark-gray"), QStringLiteral("595959")},
        {QStringLiteral("темно-серый"), QStringLiteral("595959")},
        {QStringLiteral("тёмно-серый"), QStringLiteral("595959")}
    };
    const auto it = kColors.constFind(low);
    if (it != kColors.constEnd()) return it.value();
    static const QRegularExpression hex3Re(QStringLiteral("^[0-9A-Fa-f]{3}$"));
    if (hex3Re.match(s).hasMatch()) {
        return QStringLiteral("%1%1%2%2%3%3").arg(s[0]).arg(s[1]).arg(s[2]).toUpper();
    }
    static const QRegularExpression hex6Re(QStringLiteral("^[0-9A-Fa-f]{6}$"));
    return hex6Re.match(s).hasMatch() ? s.toUpper() : QString();
}

QString normHighlightVal(const QString &raw, QString &fallbackShadingHexOut)
{
    fallbackShadingHexOut.clear();
    const QString s = raw.trimmed();
    const QString low = s.toLower();
    if (low.isEmpty()) return QString();
    static const QHash<QString, QString> kHl = {
        {QStringLiteral("yellow"), QStringLiteral("yellow")},
        {QStringLiteral("желтый"), QStringLiteral("yellow")},
        {QStringLiteral("жёлтый"), QStringLiteral("yellow")},
        {QStringLiteral("green"), QStringLiteral("green")},
        {QStringLiteral("зеленый"), QStringLiteral("green")},
        {QStringLiteral("зелёный"), QStringLiteral("green")},
        {QStringLiteral("cyan"), QStringLiteral("cyan")},
        {QStringLiteral("aqua"), QStringLiteral("cyan")},
        {QStringLiteral("голубой"), QStringLiteral("cyan")},
        {QStringLiteral("бирюзовый"), QStringLiteral("cyan")},
        {QStringLiteral("magenta"), QStringLiteral("magenta")},
        {QStringLiteral("pink"), QStringLiteral("magenta")},
        {QStringLiteral("розовый"), QStringLiteral("magenta")},
        {QStringLiteral("пурпурный"), QStringLiteral("magenta")},
        {QStringLiteral("blue"), QStringLiteral("blue")},
        {QStringLiteral("синий"), QStringLiteral("blue")},
        {QStringLiteral("red"), QStringLiteral("red")},
        {QStringLiteral("красный"), QStringLiteral("red")},
        {QStringLiteral("darkblue"), QStringLiteral("darkBlue")},
        {QStringLiteral("dark_blue"), QStringLiteral("darkBlue")},
        {QStringLiteral("dark-blue"), QStringLiteral("darkBlue")},
        {QStringLiteral("navy"), QStringLiteral("darkBlue")},
        {QStringLiteral("темно-синий"), QStringLiteral("darkBlue")},
        {QStringLiteral("тёмно-синий"), QStringLiteral("darkBlue")},
        {QStringLiteral("darkcyan"), QStringLiteral("darkCyan")},
        {QStringLiteral("dark_cyan"), QStringLiteral("darkCyan")},
        {QStringLiteral("dark-cyan"), QStringLiteral("darkCyan")},
        {QStringLiteral("teal"), QStringLiteral("darkCyan")},
        {QStringLiteral("darkgreen"), QStringLiteral("darkGreen")},
        {QStringLiteral("dark_green"), QStringLiteral("darkGreen")},
        {QStringLiteral("dark-green"), QStringLiteral("darkGreen")},
        {QStringLiteral("темно-зеленый"), QStringLiteral("darkGreen")},
        {QStringLiteral("тёмно-зелёный"), QStringLiteral("darkGreen")},
        {QStringLiteral("darkmagenta"), QStringLiteral("darkMagenta")},
        {QStringLiteral("dark_magenta"), QStringLiteral("darkMagenta")},
        {QStringLiteral("dark-magenta"), QStringLiteral("darkMagenta")},
        {QStringLiteral("purple"), QStringLiteral("darkMagenta")},
        {QStringLiteral("фиолетовый"), QStringLiteral("darkMagenta")},
        {QStringLiteral("darkred"), QStringLiteral("darkRed")},
        {QStringLiteral("dark_red"), QStringLiteral("darkRed")},
        {QStringLiteral("dark-red"), QStringLiteral("darkRed")},
        {QStringLiteral("темно-красный"), QStringLiteral("darkRed")},
        {QStringLiteral("тёмно-красный"), QStringLiteral("darkRed")},
        {QStringLiteral("darkyellow"), QStringLiteral("darkYellow")},
        {QStringLiteral("dark_yellow"), QStringLiteral("darkYellow")},
        {QStringLiteral("dark-yellow"), QStringLiteral("darkYellow")},
        {QStringLiteral("darkgray"), QStringLiteral("darkGray")},
        {QStringLiteral("darkgrey"), QStringLiteral("darkGray")},
        {QStringLiteral("dark_gray"), QStringLiteral("darkGray")},
        {QStringLiteral("dark-gray"), QStringLiteral("darkGray")},
        {QStringLiteral("темно-серый"), QStringLiteral("darkGray")},
        {QStringLiteral("тёмно-серый"), QStringLiteral("darkGray")},
        {QStringLiteral("lightgray"), QStringLiteral("lightGray")},
        {QStringLiteral("lightgrey"), QStringLiteral("lightGray")},
        {QStringLiteral("light_gray"), QStringLiteral("lightGray")},
        {QStringLiteral("light-gray"), QStringLiteral("lightGray")},
        {QStringLiteral("gray"), QStringLiteral("lightGray")},
        {QStringLiteral("grey"), QStringLiteral("lightGray")},
        {QStringLiteral("серый"), QStringLiteral("lightGray")},
        {QStringLiteral("светло-серый"), QStringLiteral("lightGray")},
        {QStringLiteral("black"), QStringLiteral("black")},
        {QStringLiteral("черный"), QStringLiteral("black")},
        {QStringLiteral("чёрный"), QStringLiteral("black")},
        {QStringLiteral("white"), QStringLiteral("white")},
        {QStringLiteral("белый"), QStringLiteral("white")},
        {QStringLiteral("none"), QStringLiteral("none")},
        {QStringLiteral("transparent"), QStringLiteral("none")},
        {QStringLiteral("нет"), QStringLiteral("none")},
        {QStringLiteral("снять"), QStringLiteral("none")}
    };
    const auto it = kHl.constFind(low);
    if (it != kHl.constEnd()) return it.value();
    const QString hx = normColorHex(s, false);
    if (!hx.isEmpty() && hx != QStringLiteral("auto")) fallbackShadingHexOut = hx;
    return QString();
}

QString normUnderline(const QJsonValue &v)
{
    if (v.isBool()) return v.toBool() ? QStringLiteral("single") : QStringLiteral("none");
    const QString s = v.toString().trimmed().toLower();
    if (s.isEmpty()) return QString();
    if (s == QStringLiteral("true") || s == QStringLiteral("1") || s == QStringLiteral("yes") ||
        s == QStringLiteral("single") || s == QStringLiteral("underline")) return QStringLiteral("single");
    if (s == QStringLiteral("false") || s == QStringLiteral("0") || s == QStringLiteral("no") ||
        s == QStringLiteral("none")) return QStringLiteral("none");
    if (s == QStringLiteral("double") || s == QStringLiteral("dotted") || s == QStringLiteral("dash") ||
        s == QStringLiteral("dashed") || s == QStringLiteral("wave") || s == QStringLiteral("thick") ||
        s == QStringLiteral("words")) return (s == QStringLiteral("dashed")) ? QStringLiteral("dash") : s;
    return QString();
}

QString normBorderStyleStr(const QString &raw, const QString &fallback = QStringLiteral("single"))
{
    const QString s = raw.trimmed().toLower();
    if (s == QStringLiteral("none") || s == QStringLiteral("nil")) return QStringLiteral("none");
    if (s == QStringLiteral("single") || s == QStringLiteral("solid")) return QStringLiteral("single");
    if (s == QStringLiteral("double")) return QStringLiteral("double");
    if (s == QStringLiteral("dashed") || s == QStringLiteral("dash")) return QStringLiteral("dashed");
    if (s == QStringLiteral("dotted") || s == QStringLiteral("dot")) return QStringLiteral("dotted");
    if (s == QStringLiteral("thick")) return QStringLiteral("thick");
    return fallback;
}

QString normParaAlign(const QString &raw, const QString &fallback = QStringLiteral("left"))
{
    const QString a = raw.trimmed().toLower();
    if (a == QStringLiteral("left") || a == QStringLiteral("start")) return QStringLiteral("left");
    if (a == QStringLiteral("right") || a == QStringLiteral("end")) return QStringLiteral("right");
    if (a == QStringLiteral("center") || a == QStringLiteral("centre")) return QStringLiteral("center");
    if (a == QStringLiteral("both") || a == QStringLiteral("justify") || a == QStringLiteral("justified")) return QStringLiteral("both");
    return fallback;
}

int mmToDxa(double mm) { return qRound(mm * 1440.0 / 25.4); }
int ptToDxa(double pt) { return qRound(pt * 20.0); }

int orderIndexOf(const QStringList &order, const QString &tag)
{
    return order.indexOf(tag);
}

void removeChildTag(QDomElement &parent, const QString &tagName)
{
    if (parent.isNull()) return;
    QDomElement el = parent.firstChildElement(tagName);
    while (!el.isNull()) {
        QDomElement next = el.nextSiblingElement(tagName);
        parent.removeChild(el);
        el = next;
    }
}

QDomElement upsertOrderedChild(QDomDocument &dom, QDomElement &parent, const QString &tagName, const QStringList &order)
{
    QDomElement existing = parent.firstChildElement(tagName);
    if (!existing.isNull()) return existing;
    QDomElement created = dom.createElement(tagName);
    const int targetIdx = orderIndexOf(order, tagName);
    if (targetIdx >= 0) {
        for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const int chIdx = orderIndexOf(order, ch.tagName());
            if (chIdx > targetIdx) {
                parent.insertBefore(created, ch);
                return created;
            }
        }
    }
    parent.appendChild(created);
    return created;
}

QDomElement ensureFirstChildElement(QDomDocument &dom, QDomElement &parent, const QString &tagName)
{
    QDomElement el = parent.firstChildElement(tagName);
    if (!el.isNull()) return el;
    el = dom.createElement(tagName);
    if (!parent.firstChild().isNull()) parent.insertBefore(el, parent.firstChild());
    else parent.appendChild(el);
    return el;
}

const QStringList &kRPrOrder()
{
    static const QStringList o = {
        QStringLiteral("w:rStyle"), QStringLiteral("w:rFonts"), QStringLiteral("w:b"), QStringLiteral("w:bCs"),
        QStringLiteral("w:i"), QStringLiteral("w:iCs"), QStringLiteral("w:caps"), QStringLiteral("w:smallCaps"),
        QStringLiteral("w:strike"), QStringLiteral("w:dstrike"), QStringLiteral("w:outline"), QStringLiteral("w:shadow"),
        QStringLiteral("w:emboss"), QStringLiteral("w:imprint"), QStringLiteral("w:noProof"), QStringLiteral("w:snapToGrid"),
        QStringLiteral("w:vanish"), QStringLiteral("w:webHidden"), QStringLiteral("w:color"), QStringLiteral("w:spacing"),
        QStringLiteral("w:w"), QStringLiteral("w:kern"), QStringLiteral("w:position"), QStringLiteral("w:sz"),
        QStringLiteral("w:szCs"), QStringLiteral("w:highlight"), QStringLiteral("w:u"), QStringLiteral("w:effect"),
        QStringLiteral("w:bdr"), QStringLiteral("w:shd"), QStringLiteral("w:fitText"), QStringLiteral("w:vertAlign"),
        QStringLiteral("w:rtl"), QStringLiteral("w:cs"), QStringLiteral("w:em"), QStringLiteral("w:lang"),
        QStringLiteral("w:eastAsianLayout"), QStringLiteral("w:specVanish"), QStringLiteral("w:oMath")
    };
    return o;
}

const QStringList &kPPrOrder()
{
    static const QStringList o = {
        QStringLiteral("w:pStyle"), QStringLiteral("w:keepNext"), QStringLiteral("w:keepLines"),
        QStringLiteral("w:pageBreakBefore"), QStringLiteral("w:framePr"), QStringLiteral("w:widowControl"),
        QStringLiteral("w:numPr"), QStringLiteral("w:suppressLineNumbers"), QStringLiteral("w:pBdr"),
        QStringLiteral("w:shd"), QStringLiteral("w:tabs"), QStringLiteral("w:suppressAutoHyphens"),
        QStringLiteral("w:kinsoku"), QStringLiteral("w:wordWrap"), QStringLiteral("w:overflowPunct"),
        QStringLiteral("w:topLinePunct"), QStringLiteral("w:autoSpaceDE"), QStringLiteral("w:autoSpaceDN"),
        QStringLiteral("w:bidi"), QStringLiteral("w:adjustRightInd"), QStringLiteral("w:snapToGrid"),
        QStringLiteral("w:spacing"), QStringLiteral("w:ind"), QStringLiteral("w:contextualSpacing"),
        QStringLiteral("w:mirrorIndents"), QStringLiteral("w:suppressOverlap"), QStringLiteral("w:jc"),
        QStringLiteral("w:textDirection"), QStringLiteral("w:textAlignment"), QStringLiteral("w:textboxTightWrap"),
        QStringLiteral("w:outlineLvl"), QStringLiteral("w:divId"), QStringLiteral("w:cnfStyle"),
        QStringLiteral("w:rPr"), QStringLiteral("w:sectPr")
    };
    return o;
}

const QStringList &kTcPrOrder()
{
    static const QStringList o = {
        QStringLiteral("w:cnfStyle"), QStringLiteral("w:tcW"), QStringLiteral("w:gridSpan"),
        QStringLiteral("w:hMerge"), QStringLiteral("w:vMerge"), QStringLiteral("w:tcBorders"),
        QStringLiteral("w:shd"), QStringLiteral("w:noWrap"), QStringLiteral("w:tcMar"),
        QStringLiteral("w:textDirection"), QStringLiteral("w:tcFitText"), QStringLiteral("w:vAlign"),
        QStringLiteral("w:hideMark")
    };
    return o;
}

const QStringList &kTblPrOrder()
{
    static const QStringList o = {
        QStringLiteral("w:tblStyle"), QStringLiteral("w:tblpPr"), QStringLiteral("w:tblOverlap"),
        QStringLiteral("w:bidiVisual"), QStringLiteral("w:tblStyleRowBandSize"), QStringLiteral("w:tblStyleColBandSize"),
        QStringLiteral("w:tblW"), QStringLiteral("w:jc"), QStringLiteral("w:tblCellSpacing"),
        QStringLiteral("w:tblInd"), QStringLiteral("w:tblBorders"), QStringLiteral("w:shd"),
        QStringLiteral("w:tblLayout"), QStringLiteral("w:tblCellMar"), QStringLiteral("w:tblLook"),
        QStringLiteral("w:tblCaption"), QStringLiteral("w:tblDescription")
    };
    return o;
}

const QStringList &kSectPrOrder()
{
    static const QStringList o = {
        QStringLiteral("w:headerReference"), QStringLiteral("w:footerReference"),
        QStringLiteral("w:footnotePr"), QStringLiteral("w:endnotePr"), QStringLiteral("w:type"),
        QStringLiteral("w:pgSz"), QStringLiteral("w:pgMar"), QStringLiteral("w:paperSrc"),
        QStringLiteral("w:pgBorders"), QStringLiteral("w:lnNumType"), QStringLiteral("w:pgNumType"),
        QStringLiteral("w:cols"), QStringLiteral("w:formProt"), QStringLiteral("w:vAlign"),
        QStringLiteral("w:noEndnote"), QStringLiteral("w:titlePg"), QStringLiteral("w:textDirection"),
        QStringLiteral("w:bidi"), QStringLiteral("w:rtlGutter"), QStringLiteral("w:docGrid")
    };
    return o;
}

bool hasRunStyleKeys(const QJsonObject &obj)
{
    static const char *kKeys[] = {
        "font_name", "font", "font_size_pt", "bold", "italic", "underline",
        "strike", "all_caps", "small_caps", "color", "text_color",
        "highlight", "shading", "bg_color", "vert_align", "clear_formatting"
    };
    for (const char *k : kKeys) {
        if (obj.contains(QLatin1String(k))) return true;
    }
    return false;
}

bool hasCellStyleKeys(const QJsonObject &obj)
{
    if (hasRunStyleKeys(obj)) return true;
    static const char *kKeys[] = {"fill", "align", "v_align", "borders"};
    for (const char *k : kKeys) {
        if (obj.contains(QLatin1String(k))) return true;
    }
    return false;
}

bool hasParagraphStyleKeys(const QJsonObject &obj)
{
    static const char *kKeys[] = {
        "align", "style", "line_spacing", "space_before_pt", "space_after_pt",
        "indent_left_mm", "indent_right_mm", "indent_first_line_mm", "hanging_indent_mm",
        "shading", "fill", "border", "keep_next", "keep_lines", "page_break_before"
    };
    for (const char *k : kKeys) {
        if (obj.contains(QLatin1String(k))) return true;
    }
    return false;
}

bool applyRunStylePatchToRun(QDomDocument &dom, QDomElement &rElem, const QJsonObject &styleObj)
{
    if (rElem.isNull() || !hasRunStyleKeys(styleObj)) return false;
    QDomElement rPr = ensureFirstChildElement(dom, rElem, QStringLiteral("w:rPr"));
    bool changed = false;

    if (styleObj.value(QStringLiteral("clear_formatting")).toBool(false)) {
        while (rPr.hasChildNodes()) rPr.removeChild(rPr.firstChild());
        changed = true;
    }

    const QString fontName = styleObj.contains(QStringLiteral("font_name"))
        ? styleObj.value(QStringLiteral("font_name")).toString().trimmed()
        : styleObj.value(QStringLiteral("font")).toString().trimmed();
    if (!fontName.isEmpty()) {
        QDomElement rf = upsertOrderedChild(dom, rPr, QStringLiteral("w:rFonts"), kRPrOrder());
        rf.setAttribute(QStringLiteral("w:ascii"), fontName);
        rf.setAttribute(QStringLiteral("w:hAnsi"), fontName);
        rf.setAttribute(QStringLiteral("w:cs"), fontName);
        rf.removeAttribute(QStringLiteral("w:asciiTheme"));
        rf.removeAttribute(QStringLiteral("w:hAnsiTheme"));
        rf.removeAttribute(QStringLiteral("w:cstheme"));
        changed = true;
    }

    auto applyBoolPair = [&](const char *key, const QString &tag, const QString &csTag) {
        const QString k = QLatin1String(key);
        if (!styleObj.contains(k) || !styleObj.value(k).isBool()) return;
        const bool val = styleObj.value(k).toBool();
        QDomElement el = upsertOrderedChild(dom, rPr, tag, kRPrOrder());
        if (val) el.removeAttribute(QStringLiteral("w:val"));
        else el.setAttribute(QStringLiteral("w:val"), QStringLiteral("0"));
        if (!csTag.isEmpty()) {
            QDomElement cel = upsertOrderedChild(dom, rPr, csTag, kRPrOrder());
            if (val) cel.removeAttribute(QStringLiteral("w:val"));
            else cel.setAttribute(QStringLiteral("w:val"), QStringLiteral("0"));
        }
        changed = true;
    };
    applyBoolPair("bold", QStringLiteral("w:b"), QStringLiteral("w:bCs"));
    applyBoolPair("italic", QStringLiteral("w:i"), QStringLiteral("w:iCs"));
    applyBoolPair("all_caps", QStringLiteral("w:caps"), QString());
    applyBoolPair("small_caps", QStringLiteral("w:smallCaps"), QString());
    applyBoolPair("strike", QStringLiteral("w:strike"), QString());

    const QString rawColor = styleObj.contains(QStringLiteral("color"))
        ? styleObj.value(QStringLiteral("color")).toString()
        : styleObj.value(QStringLiteral("text_color")).toString();
    if (!rawColor.trimmed().isEmpty()) {
        const QString c = normColorHex(rawColor, false);
        if (!c.isEmpty()) {
            QDomElement col = upsertOrderedChild(dom, rPr, QStringLiteral("w:color"), kRPrOrder());
            col.setAttribute(QStringLiteral("w:val"), c);
            col.removeAttribute(QStringLiteral("w:themeColor"));
            col.removeAttribute(QStringLiteral("w:themeTint"));
            col.removeAttribute(QStringLiteral("w:themeShade"));
            changed = true;
        }
    }

    if (styleObj.contains(QStringLiteral("font_size_pt")) && styleObj.value(QStringLiteral("font_size_pt")).isDouble()) {
        const int halfPt = qBound(10, qRound(styleObj.value(QStringLiteral("font_size_pt")).toDouble(12.0) * 2.0), 144);
        QDomElement sz = upsertOrderedChild(dom, rPr, QStringLiteral("w:sz"), kRPrOrder());
        sz.setAttribute(QStringLiteral("w:val"), QString::number(halfPt));
        QDomElement szCs = upsertOrderedChild(dom, rPr, QStringLiteral("w:szCs"), kRPrOrder());
        szCs.setAttribute(QStringLiteral("w:val"), QString::number(halfPt));
        changed = true;
    }

    if (styleObj.contains(QStringLiteral("highlight"))) {
        QString fallbackShd;
        const QString hl = normHighlightVal(styleObj.value(QStringLiteral("highlight")).toString(), fallbackShd);
        if (hl == QStringLiteral("none")) {
            removeChildTag(rPr, QStringLiteral("w:highlight"));
            changed = true;
        } else if (!hl.isEmpty()) {
            QDomElement hEl = upsertOrderedChild(dom, rPr, QStringLiteral("w:highlight"), kRPrOrder());
            hEl.setAttribute(QStringLiteral("w:val"), hl);
            changed = true;
        } else if (!fallbackShd.isEmpty()) {
            removeChildTag(rPr, QStringLiteral("w:highlight"));
            QDomElement shd = upsertOrderedChild(dom, rPr, QStringLiteral("w:shd"), kRPrOrder());
            shd.setAttribute(QStringLiteral("w:val"), QStringLiteral("clear"));
            shd.setAttribute(QStringLiteral("w:color"), QStringLiteral("auto"));
            shd.setAttribute(QStringLiteral("w:fill"), fallbackShd);
            changed = true;
        }
    }

    if (styleObj.contains(QStringLiteral("underline"))) {
        const QString u = normUnderline(styleObj.value(QStringLiteral("underline")));
        if (!u.isEmpty()) {
            QDomElement uEl = upsertOrderedChild(dom, rPr, QStringLiteral("w:u"), kRPrOrder());
            uEl.setAttribute(QStringLiteral("w:val"), u);
            changed = true;
        }
    }

    const QString rawShd = styleObj.contains(QStringLiteral("shading"))
        ? styleObj.value(QStringLiteral("shading")).toString()
        : styleObj.value(QStringLiteral("bg_color")).toString();
    if (!rawShd.trimmed().isEmpty()) {
        const QString lowShd = rawShd.trimmed().toLower();
        if (lowShd == QStringLiteral("none") || lowShd == QStringLiteral("transparent")) {
            removeChildTag(rPr, QStringLiteral("w:shd"));
            changed = true;
        } else {
            const QString hx = normColorHex(rawShd, false);
            if (!hx.isEmpty() && hx != QStringLiteral("auto")) {
                QDomElement shd = upsertOrderedChild(dom, rPr, QStringLiteral("w:shd"), kRPrOrder());
                shd.setAttribute(QStringLiteral("w:val"), QStringLiteral("clear"));
                shd.setAttribute(QStringLiteral("w:color"), QStringLiteral("auto"));
                shd.setAttribute(QStringLiteral("w:fill"), hx);
                changed = true;
            }
        }
    }

    if (styleObj.contains(QStringLiteral("vert_align"))) {
        const QString va = styleObj.value(QStringLiteral("vert_align")).toString().trimmed().toLower();
        if (va == QStringLiteral("baseline") || va == QStringLiteral("none")) {
            removeChildTag(rPr, QStringLiteral("w:vertAlign"));
            changed = true;
        } else if (va == QStringLiteral("superscript") || va == QStringLiteral("sup")) {
            upsertOrderedChild(dom, rPr, QStringLiteral("w:vertAlign"), kRPrOrder())
                .setAttribute(QStringLiteral("w:val"), QStringLiteral("superscript"));
            changed = true;
        } else if (va == QStringLiteral("subscript") || va == QStringLiteral("sub")) {
            upsertOrderedChild(dom, rPr, QStringLiteral("w:vertAlign"), kRPrOrder())
                .setAttribute(QStringLiteral("w:val"), QStringLiteral("subscript"));
            changed = true;
        }
    }

    return changed;
}

bool applyBordersToParent(QDomDocument &dom,
                          QDomElement &parent,
                          const QString &bordersTag,
                          const QJsonValue &borderVal,
                          const QStringList &parentOrder,
                          bool isTable)
{
    if (borderVal.isNull() || borderVal.isUndefined()) return false;
    QString style = QStringLiteral("single");
    QString color = QStringLiteral("000000");
    int sz = isTable ? 6 : 6;
    int space = isTable ? 0 : 4;
    bool top = false, bottom = false, left = false, right = false, insideH = false, insideV = false;
    bool clearAll = false;

    if (borderVal.isString()) {
        const QString b = borderVal.toString().trimmed().toLower();
        if (b == QStringLiteral("none") || b == QStringLiteral("nil")) {
            clearAll = true;
        } else if (b == QStringLiteral("box") || b == QStringLiteral("all")) {
            top = bottom = left = right = true;
            if (isTable) insideH = insideV = true;
        } else if (b == QStringLiteral("left")) {
            left = true;
            sz = 18;
            space = isTable ? 0 : 8;
        } else if (b == QStringLiteral("bottom")) {
            bottom = true;
        } else if (b == QStringLiteral("top")) {
            top = true;
        } else if (b == QStringLiteral("right")) {
            right = true;
        } else {
            style = normBorderStyleStr(b, QStringLiteral("single"));
            top = bottom = left = right = true;
            if (isTable) insideH = insideV = true;
        }
    } else if (borderVal.isObject()) {
        const QJsonObject bo = borderVal.toObject();
        style = normBorderStyleStr(bo.value(QStringLiteral("style")).toString(), QStringLiteral("single"));
        if (style == QStringLiteral("none")) clearAll = true;
        const QString c = normColorHex(bo.value(QStringLiteral("color")).toString(), false);
        if (!c.isEmpty() && c != QStringLiteral("auto")) color = c;
        if (bo.contains(QStringLiteral("size_pt"))) {
            sz = qBound(2, qRound(bo.value(QStringLiteral("size_pt")).toDouble(0.75) * 8.0), 96);
        }
        if (bo.contains(QStringLiteral("space_pt"))) {
            space = qBound(0, qRound(bo.value(QStringLiteral("space_pt")).toDouble(isTable ? 0.0 : 4.0)), 31);
        }
        const QJsonValue sv = bo.value(QStringLiteral("sides"));
        if (sv.isArray()) {
            for (const QJsonValue &item : sv.toArray()) {
                const QString s = item.toString().trimmed().toLower();
                if (s == QStringLiteral("top")) top = true;
                else if (s == QStringLiteral("bottom")) bottom = true;
                else if (s == QStringLiteral("left")) left = true;
                else if (s == QStringLiteral("right")) right = true;
                else if (s == QStringLiteral("all") || s == QStringLiteral("box")) {
                    top = bottom = left = right = true;
                    if (isTable) insideH = insideV = true;
                }
            }
        } else if (sv.isString()) {
            const QString s = sv.toString().trimmed().toLower();
            if (s == QStringLiteral("top")) top = true;
            else if (s == QStringLiteral("bottom")) bottom = true;
            else if (s == QStringLiteral("left")) left = true;
            else if (s == QStringLiteral("right")) right = true;
            else {
                top = bottom = left = right = true;
                if (isTable) insideH = insideV = true;
            }
        } else {
            top = bottom = left = right = true;
            if (isTable) insideH = insideV = true;
        }
    } else {
        return false;
    }

    QDomElement bdr = upsertOrderedChild(dom, parent, bordersTag, parentOrder);
    while (bdr.hasChildNodes()) bdr.removeChild(bdr.firstChild());
    auto addEdge = [&](const QString &edgeTag, const QString &val, int edgeSz) {
        QDomElement e = dom.createElement(edgeTag);
        e.setAttribute(QStringLiteral("w:val"), val);
        e.setAttribute(QStringLiteral("w:sz"), QString::number(val == QStringLiteral("none") ? 0 : edgeSz));
        e.setAttribute(QStringLiteral("w:space"), QString::number(val == QStringLiteral("none") ? 0 : space));
        e.setAttribute(QStringLiteral("w:color"), val == QStringLiteral("none") ? QStringLiteral("auto") : color);
        bdr.appendChild(e);
    };
    if (clearAll) {
        for (const QString &t : {QStringLiteral("w:top"), QStringLiteral("w:left"), QStringLiteral("w:bottom"), QStringLiteral("w:right")}) {
            addEdge(t, QStringLiteral("none"), 0);
        }
        if (isTable) {
            addEdge(QStringLiteral("w:insideH"), QStringLiteral("none"), 0);
            addEdge(QStringLiteral("w:insideV"), QStringLiteral("none"), 0);
        }
        return true;
    }
    if (top) addEdge(QStringLiteral("w:top"), style, sz);
    if (left) addEdge(QStringLiteral("w:left"), style, sz);
    if (bottom) addEdge(QStringLiteral("w:bottom"), style, sz);
    if (right) addEdge(QStringLiteral("w:right"), style, sz);
    if (insideH) addEdge(QStringLiteral("w:insideH"), style, qMax(2, sz / 2));
    if (insideV) addEdge(QStringLiteral("w:insideV"), style, qMax(2, sz / 2));
    return top || left || bottom || right || insideH || insideV;
}

bool applyParagraphStylePatch(QDomDocument &dom,
                              QDomElement &pElem,
                              const QJsonObject &styleObj,
                              const HostHeadingStyles &hostStyles)
{
    if (pElem.isNull()) return false;
    bool changed = false;

    if (hasParagraphStyleKeys(styleObj)) {
        QDomElement pPr = ensureFirstChildElement(dom, pElem, QStringLiteral("w:pPr"));
        if (styleObj.contains(QStringLiteral("style"))) {
            QString stId = styleObj.value(QStringLiteral("style")).toString().trimmed();
            static const QRegularExpression reH(QStringLiteral("^Heading(\\d)$"), QRegularExpression::CaseInsensitiveOption);
            const auto mh = reH.match(stId);
            if (mh.hasMatch()) {
                const QString mapped = hostStyles.levelToStyleId.value(mh.captured(1).toInt());
                if (!mapped.isEmpty()) stId = mapped;
            }
            if (!stId.isEmpty()) {
                upsertOrderedChild(dom, pPr, QStringLiteral("w:pStyle"), kPPrOrder())
                    .setAttribute(QStringLiteral("w:val"), stId);
                changed = true;
            }
        }
        auto applyPBool = [&](const char *key, const QString &tag) {
            const QString k = QLatin1String(key);
            if (!styleObj.contains(k) || !styleObj.value(k).isBool()) return;
            if (styleObj.value(k).toBool()) {
                upsertOrderedChild(dom, pPr, tag, kPPrOrder()).removeAttribute(QStringLiteral("w:val"));
            } else {
                removeChildTag(pPr, tag);
            }
            changed = true;
        };
        applyPBool("keep_next", QStringLiteral("w:keepNext"));
        applyPBool("keep_lines", QStringLiteral("w:keepLines"));
        applyPBool("page_break_before", QStringLiteral("w:pageBreakBefore"));

        if (styleObj.contains(QStringLiteral("border"))) {
            if (applyBordersToParent(dom, pPr, QStringLiteral("w:pBdr"), styleObj.value(QStringLiteral("border")), kPPrOrder(), false)) {
                changed = true;
            }
        }
        const QString rawShd = styleObj.contains(QStringLiteral("shading"))
            ? styleObj.value(QStringLiteral("shading")).toString()
            : styleObj.value(QStringLiteral("fill")).toString();
        if (!rawShd.trimmed().isEmpty()) {
            const QString lowShd = rawShd.trimmed().toLower();
            if (lowShd == QStringLiteral("none") || lowShd == QStringLiteral("transparent")) {
                removeChildTag(pPr, QStringLiteral("w:shd"));
                changed = true;
            } else {
                const QString hx = normColorHex(rawShd, false);
                if (!hx.isEmpty() && hx != QStringLiteral("auto")) {
                    QDomElement shd = upsertOrderedChild(dom, pPr, QStringLiteral("w:shd"), kPPrOrder());
                    shd.setAttribute(QStringLiteral("w:val"), QStringLiteral("clear"));
                    shd.setAttribute(QStringLiteral("w:color"), QStringLiteral("auto"));
                    shd.setAttribute(QStringLiteral("w:fill"), hx);
                    changed = true;
                }
            }
        }
        if (styleObj.contains(QStringLiteral("space_before_pt")) ||
            styleObj.contains(QStringLiteral("space_after_pt")) ||
            styleObj.contains(QStringLiteral("line_spacing"))) {
            QDomElement sp = upsertOrderedChild(dom, pPr, QStringLiteral("w:spacing"), kPPrOrder());
            if (styleObj.contains(QStringLiteral("space_before_pt"))) {
                sp.setAttribute(QStringLiteral("w:before"), QString::number(qMax(0, ptToDxa(styleObj.value(QStringLiteral("space_before_pt")).toDouble(0.0)))));
            }
            if (styleObj.contains(QStringLiteral("space_after_pt"))) {
                sp.setAttribute(QStringLiteral("w:after"), QString::number(qMax(0, ptToDxa(styleObj.value(QStringLiteral("space_after_pt")).toDouble(0.0)))));
            }
            if (styleObj.contains(QStringLiteral("line_spacing"))) {
                const int lineTw = qBound(160, qRound(styleObj.value(QStringLiteral("line_spacing")).toDouble(1.15) * 240.0), 720);
                sp.setAttribute(QStringLiteral("w:line"), QString::number(lineTw));
                sp.setAttribute(QStringLiteral("w:lineRule"), QStringLiteral("auto"));
            }
            changed = true;
        }
        if (styleObj.contains(QStringLiteral("indent_left_mm")) ||
            styleObj.contains(QStringLiteral("indent_right_mm")) ||
            styleObj.contains(QStringLiteral("indent_first_line_mm")) ||
            styleObj.contains(QStringLiteral("hanging_indent_mm"))) {
            QDomElement ind = upsertOrderedChild(dom, pPr, QStringLiteral("w:ind"), kPPrOrder());
            if (styleObj.contains(QStringLiteral("indent_left_mm"))) {
                ind.setAttribute(QStringLiteral("w:left"), QString::number(qMax(0, mmToDxa(styleObj.value(QStringLiteral("indent_left_mm")).toDouble(0.0)))));
            }
            if (styleObj.contains(QStringLiteral("indent_right_mm"))) {
                ind.setAttribute(QStringLiteral("w:right"), QString::number(qMax(0, mmToDxa(styleObj.value(QStringLiteral("indent_right_mm")).toDouble(0.0)))));
            }
            if (styleObj.contains(QStringLiteral("hanging_indent_mm"))) {
                ind.removeAttribute(QStringLiteral("w:firstLine"));
                ind.setAttribute(QStringLiteral("w:hanging"), QString::number(qMax(0, mmToDxa(styleObj.value(QStringLiteral("hanging_indent_mm")).toDouble(0.0)))));
            } else if (styleObj.contains(QStringLiteral("indent_first_line_mm"))) {
                ind.removeAttribute(QStringLiteral("w:hanging"));
                ind.setAttribute(QStringLiteral("w:firstLine"), QString::number(qMax(0, mmToDxa(styleObj.value(QStringLiteral("indent_first_line_mm")).toDouble(0.0)))));
            }
            changed = true;
        }
        if (styleObj.contains(QStringLiteral("align"))) {
            upsertOrderedChild(dom, pPr, QStringLiteral("w:jc"), kPPrOrder())
                .setAttribute(QStringLiteral("w:val"), normParaAlign(styleObj.value(QStringLiteral("align")).toString()));
            changed = true;
        }
    }

    // Apply run-level style keys to all text runs inside paragraph when supplied on format_paragraphs
    if (hasRunStyleKeys(styleObj)) {
        // Avoid duplicating paragraph-level shading onto every run when shading/fill was meant for paragraph background
        QJsonObject runPatch = styleObj;
        if (hasParagraphStyleKeys(styleObj)) {
            runPatch.remove(QStringLiteral("shading"));
            runPatch.remove(QStringLiteral("bg_color"));
        }
        if (hasRunStyleKeys(runPatch)) {
            const QDomNodeList runs = pElem.elementsByTagName(QStringLiteral("w:r"));
            for (int ri = 0; ri < runs.count(); ++ri) {
                QDomElement r = runs.at(ri).toElement();
                const QString pTag = r.parentNode().toElement().tagName();
                if (pTag == QStringLiteral("w:del")) continue;
                if (!r.firstChildElement(QStringLiteral("w:t")).isNull()) {
                    if (applyRunStylePatchToRun(dom, r, runPatch)) changed = true;
                }
            }
        }
    }
    return changed;
}

bool isPureTextRunSimple(const QDomElement &r, QDomElement &tOut)
{
    tOut = QDomElement();
    int tCount = 0;
    for (QDomElement ch = r.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString tag = ch.tagName();
        if (tag == QStringLiteral("w:rPr")) continue;
        if (tag == QStringLiteral("w:t")) {
            tOut = ch;
            ++tCount;
        } else {
            return false;
        }
    }
    return tCount == 1;
}

int formatTextInParagraph(QDomDocument &dom, QDomElement &pElem, const QJsonObject &rule, QStringList &warnings)
{
    if (pElem.isNull() || !hasRunStyleKeys(rule)) return 0;
    const QString matchStr = rule.value(QStringLiteral("match")).toString();
    const bool useRegex = rule.value(QStringLiteral("regex")).toBool(false);
    const bool caseSensitive = rule.value(QStringLiteral("case_sensitive")).toBool(false);
    const QJsonValue occVal = rule.value(QStringLiteral("occurrence"));
    int occIndex = -1; // -1 = all, >= 1 = 1-based match index
    if (occVal.isDouble()) occIndex = qMax(1, occVal.toInt(1));
    else if (occVal.isString() && occVal.toString().trimmed().compare(QStringLiteral("first"), Qt::CaseInsensitive) == 0) occIndex = 1;

    int formatted = 0;

    auto makeSplitRun = [&](const QDomElement &origRPr, const QString &text) {
        QDomElement r = dom.createElement(QStringLiteral("w:r"));
        if (!origRPr.isNull()) r.appendChild(origRPr.cloneNode(true));
        QDomElement t = dom.createElement(QStringLiteral("w:t"));
        t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        t.appendChild(dom.createTextNode(text));
        r.appendChild(t);
        return r;
    };

    // Format every pure text run inside container if matchStr is empty
    if (matchStr.isEmpty()) {
        const QDomNodeList rList = pElem.elementsByTagName(QStringLiteral("w:r"));
        for (int i = 0; i < rList.count(); ++i) {
            QDomElement r = rList.at(i).toElement();
            if (r.parentNode().toElement().tagName() == QStringLiteral("w:del")) continue;
            QDomElement t;
            if (!isPureTextRunSimple(r, t)) continue;
            if (applyRunStylePatchToRun(dom, r, rule)) formatted++;
        }
        return formatted;
    }

    QRegularExpression rx;
    if (useRegex) {
        QRegularExpression::PatternOptions opts = caseSensitive ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption;
        rx = QRegularExpression(matchStr, opts);
        if (!rx.isValid()) {
            warnings.append(QStringLiteral("format_text: некорректное регулярное выражение «%1»: %2").arg(matchStr, rx.errorString()));
            return 0;
        }
    }

    int globalMatchCounter = 0;
    auto processContainer = [&](QDomElement container) {
        // Group contiguous pure-text runs (never crossing w:del, m:oMath, w:fldChar, w:drawing, etc.)
        QList<QList<QDomElement>> groups;
        QList<QDomElement> cur;
        for (QDomElement ch = container.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            QDomElement t;
            if (ch.tagName() == QStringLiteral("w:r") && isPureTextRunSimple(ch, t)) {
                cur.append(ch);
            } else {
                if (!cur.isEmpty()) {
                    groups.append(cur);
                    cur.clear();
                }
            }
        }
        if (!cur.isEmpty()) groups.append(cur);

        for (const QList<QDomElement> &grp : groups) {
            struct Slice {
                QDomElement r;
                QString text;
                int startOff = 0;
                int endOff = 0;
            };
            QList<Slice> slices;
            QString combined;
            for (const QDomElement &r : grp) {
                const QString txt = r.firstChildElement(QStringLiteral("w:t")).text();
                const int sOff = static_cast<int>(combined.size());
                combined += txt;
                slices.append({r, txt, sOff, static_cast<int>(combined.size())});
            }
            if (combined.isEmpty()) continue;

            QList<QPair<int, int>> matches; // [start, end)
            if (useRegex) {
                auto it = rx.globalMatch(combined);
                while (it.hasNext()) {
                    const auto m = it.next();
                    if (m.capturedLength() <= 0) continue;
                    globalMatchCounter++;
                    if (occIndex > 0 && globalMatchCounter != occIndex) continue;
                    matches.append({static_cast<int>(m.capturedStart()), static_cast<int>(m.capturedEnd())});
                }
            } else {
                const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
                int pos = 0;
                while (pos < combined.size()) {
                    const int found = combined.indexOf(matchStr, pos, cs);
                    if (found < 0) break;
                    globalMatchCounter++;
                    if (occIndex < 0 || globalMatchCounter == occIndex) {
                        matches.append({found, found + matchStr.size()});
                    }
                    pos = found + qMax(1, matchStr.size());
                }
            }
            if (matches.isEmpty()) continue;

            // Process matches in reverse order so earlier slices and offsets stay intact
            for (int mi = matches.size() - 1; mi >= 0; --mi) {
                const int mStart = matches[mi].first;
                const int mEnd = matches[mi].second;
                int firstIdx = -1, lastIdx = -1;
                for (int si = 0; si < slices.size(); ++si) {
                    if (slices[si].endOff > mStart && slices[si].startOff < mEnd) {
                        if (firstIdx < 0) firstIdx = si;
                        lastIdx = si;
                    }
                }
                if (firstIdx < 0 || lastIdx < 0) continue;

                const QDomElement anchor = slices[firstIdx].r;
                const QDomElement firstRPr = slices[firstIdx].r.firstChildElement(QStringLiteral("w:rPr"));
                const QDomElement lastRPr = slices[lastIdx].r.firstChildElement(QStringLiteral("w:rPr"));

                const int prefixLen = mStart - slices[firstIdx].startOff;
                const int suffixStartInLast = mEnd - slices[lastIdx].startOff;
                const QString prefix = prefixLen > 0 ? slices[firstIdx].text.left(prefixLen) : QString();
                const QString suffix = suffixStartInLast < slices[lastIdx].text.size()
                    ? slices[lastIdx].text.mid(suffixStartInLast)
                    : QString();

                QDomElement newPrefixRun;
                if (!prefix.isEmpty()) {
                    newPrefixRun = makeSplitRun(firstRPr, prefix);
                    container.insertBefore(newPrefixRun, anchor);
                }

                // Styled run piece(s) preserving each spanned run's original rPr!
                for (int si = firstIdx; si <= lastIdx; ++si) {
                    const int segStart = (si == firstIdx) ? prefixLen : 0;
                    const int segEnd = (si == lastIdx) ? suffixStartInLast : slices[si].text.size();
                    const QString segText = slices[si].text.mid(segStart, segEnd - segStart);
                    if (segText.isEmpty()) continue;
                    const QDomElement segRPr = slices[si].r.firstChildElement(QStringLiteral("w:rPr"));
                    QDomElement segRun = makeSplitRun(segRPr, segText);
                    if (applyRunStylePatchToRun(dom, segRun, rule)) formatted++;
                    container.insertBefore(segRun, anchor);
                }

                if (!suffix.isEmpty()) {
                    container.insertBefore(makeSplitRun(lastRPr, suffix), anchor);
                }
                for (int si = firstIdx; si <= lastIdx; ++si) {
                    container.removeChild(slices[si].r);
                }

                if (!prefix.isEmpty()) {
                    slices[firstIdx].r = newPrefixRun;
                    slices[firstIdx].text = prefix;
                    slices[firstIdx].endOff = slices[firstIdx].startOff + prefix.size();
                } else {
                    slices[firstIdx].endOff = slices[firstIdx].startOff;
                }
                for (int si = firstIdx + 1; si <= lastIdx; ++si) {
                    slices[si].endOff = slices[si].startOff;
                }
            }
        }
    };

    processContainer(pElem);
    std::function<void(const QDomElement &)> visitInline = [&](const QDomElement &parent) {
        for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const QString tag = ch.tagName();
            if (tag == QStringLiteral("w:hyperlink")) {
                processContainer(ch);
                visitInline(ch);
            } else if (tag == QStringLiteral("w:sdt")) {
                QDomElement sc = ch.firstChildElement(QStringLiteral("w:sdtContent"));
                if (!sc.isNull() && sc.firstChildElement(QStringLiteral("w:p")).isNull()) {
                    processContainer(sc);
                    visitInline(sc);
                }
            }
        }
    };
    visitInline(pElem);
    return formatted;
}

QList<QDomElement> collectTargetParagraphsForRule(const QDomElement &body,
                                                  const QDomDocument &dom,
                                                  const QJsonObject &rule,
                                                  bool isMainBody)
{
    QList<QDomElement> targets;
    if (!isMainBody) {
        const QDomNodeList ps = dom.elementsByTagName(QStringLiteral("w:p"));
        for (int i = 0; i < ps.count(); ++i) targets.append(ps.at(i).toElement());
        return targets;
    }
    if (body.isNull()) return targets;

    const QList<QDomElement> elems = directBodyElements(body);
    const QList<QDomElement> tbls = AiWordProEngine::collectIndexedTables(body);

    const bool hasElemIdx = rule.contains(QStringLiteral("element_index")) || rule.contains(QStringLiteral("element_indices"));
    const bool hasTblIdx = rule.contains(QStringLiteral("table_index"));
    const QString pMatch = rule.value(QStringLiteral("paragraph_match")).toString().trimmed();

    if (hasTblIdx) {
        const int tIdx = rule.value(QStringLiteral("table_index")).toInt(-1);
        if (tIdx >= 0 && tIdx < tbls.size()) {
            QDomElement tbl = tbls[tIdx];
            const bool hasRow = rule.contains(QStringLiteral("row"));
            const bool hasCol = rule.contains(QStringLiteral("col"));
            const int targetRow = rule.value(QStringLiteral("row")).toInt(-1);
            const int targetCol = rule.value(QStringLiteral("col")).toInt(-1);
            int r = 0;
            for (QDomElement tr = tbl.firstChildElement(QStringLiteral("w:tr")); !tr.isNull(); tr = tr.nextSiblingElement(QStringLiteral("w:tr")), ++r) {
                if (hasRow && r != targetRow) continue;
                if (hasCol) {
                    QDomElement tc = findCellAtVisualCol(tr, targetCol);
                    if (!tc.isNull()) {
                        const QDomNodeList ps = tc.elementsByTagName(QStringLiteral("w:p"));
                        for (int pi = 0; pi < ps.count(); ++pi) targets.append(ps.at(pi).toElement());
                    }
                } else {
                    const QDomNodeList ps = tr.elementsByTagName(QStringLiteral("w:p"));
                    for (int pi = 0; pi < ps.count(); ++pi) targets.append(ps.at(pi).toElement());
                }
            }
        }
        return targets;
    }

    if (hasElemIdx) {
        QSet<int> idxs;
        if (rule.contains(QStringLiteral("element_index"))) idxs.insert(rule.value(QStringLiteral("element_index")).toInt(-1));
        for (const QJsonValue &iv : rule.value(QStringLiteral("element_indices")).toArray()) idxs.insert(iv.toInt(-1));
        for (int i = 0; i < elems.size(); ++i) {
            if (!idxs.contains(i)) continue;
            if (elems[i].tagName() == QStringLiteral("w:p")) {
                targets.append(elems[i]);
            } else {
                const QDomNodeList ps = elems[i].elementsByTagName(QStringLiteral("w:p"));
                for (int pi = 0; pi < ps.count(); ++pi) targets.append(ps.at(pi).toElement());
            }
        }
        return targets;
    }

    const QDomNodeList allPs = body.elementsByTagName(QStringLiteral("w:p"));
    for (int i = 0; i < allPs.count(); ++i) {
        QDomElement p = allPs.at(i).toElement();
        if (p.parentNode().toElement().tagName() == QStringLiteral("w:del")) continue;
        if (!pMatch.isEmpty() && !extractElemText(p).contains(pMatch, Qt::CaseInsensitive)) continue;
        targets.append(p);
    }
    return targets;
}

QByteArray buildHeaderOrFooterXmlPart(bool isHeader,
                                      const QString &text,
                                      bool includePageNumbers,
                                      const QString &align,
                                      const QString &fontName,
                                      int halfPtSize,
                                      const QString &color)
{
    auto esc = [](QString s) {
        s.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
        s.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
        s.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
        s.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
        return s;
    };
    const QString rootTag = isHeader ? QStringLiteral("w:hdr") : QStringLiteral("w:ftr");
    const QString effFont = esc(fontName.isEmpty() ? QStringLiteral("Times New Roman") : fontName);
    const QString effCol = (!color.isEmpty() && color != QStringLiteral("auto"))
        ? QStringLiteral("<w:color w:val=\"%1\"/>").arg(esc(color))
        : QString();
    const QString rPr = QStringLiteral("<w:rPr><w:rFonts w:ascii=\"%1\" w:hAnsi=\"%1\" w:cs=\"%1\"/>%2<w:sz w:val=\"%3\"/><w:szCs w:val=\"%3\"/></w:rPr>")
        .arg(effFont, effCol).arg(qBound(12, halfPtSize, 48));
    QString inner;
    if (!text.trimmed().isEmpty()) {
        inner += QStringLiteral("<w:r>%1<w:t xml:space=\"preserve\">%2</w:t></w:r>").arg(rPr, esc(text.trimmed()));
    }
    if (includePageNumbers) {
        if (!inner.isEmpty()) inner += QStringLiteral("<w:r>%1<w:t xml:space=\"preserve\">   |   </w:t></w:r>").arg(rPr);
        inner += QStringLiteral(
            "<w:r>%1<w:fldChar w:fldCharType=\"begin\"/></w:r>"
            "<w:r>%1<w:instrText xml:space=\"preserve\"> PAGE </w:instrText></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"separate\"/></w:r>"
            "<w:r>%1<w:t>1</w:t></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"end\"/></w:r>"
            "<w:r>%1<w:t xml:space=\"preserve\"> / </w:t></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"begin\"/></w:r>"
            "<w:r>%1<w:instrText xml:space=\"preserve\"> NUMPAGES </w:instrText></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"separate\"/></w:r>"
            "<w:r>%1<w:t>1</w:t></w:r>"
            "<w:r>%1<w:fldChar w:fldCharType=\"end\"/></w:r>").arg(rPr);
    }
    return QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<%1 xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<w:p><w:pPr><w:spacing w:before=\"0\" w:after=\"0\"/><w:jc w:val=\"%2\"/></w:pPr>%3</w:p></%1>")
        .arg(rootTag, normParaAlign(align, QStringLiteral("center")), inner).toUtf8();
}

bool prepareDocxFromSource(const QString &srcPath,
                           const QString &uid,
                           QString &outDocxPath,
                           QString &convertedTempOut,
                           QString &errOut)
{
    QByteArray magic;
    {
        QFile f(srcPath);
        if (f.open(QIODevice::ReadOnly)) magic = f.read(16);
    }
    if (magic.startsWith("PK\x03\x04")) {
        outDocxPath = srcPath;
        return true;
    }
    const QString ext = QFileInfo(srcPath).suffix().toLower();
    static const unsigned char kOleMagic[8] = {0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1};
    const bool isOle = magic.size() >= 8 && memcmp(magic.constData(), kOleMagic, 8) == 0;
    const bool isRtf = magic.trimmed().startsWith("{\\rtf");
    if (isOle || isRtf || ext == QStringLiteral("doc") || ext == QStringLiteral("rtf")) {
        convertedTempOut = AiCadOfficeEngine::defaultTempDir() + QStringLiteral("wp_conv_%1.docx").arg(uid);
        QString comErr;
        if (AiCadOfficeEngine::convertOfficeToFile(srcPath, convertedTempOut, false, 16, false, &comErr)) {
            outDocxPath = convertedTempOut;
            return true;
        }
        errOut = QStringLiteral("Не удалось конвертировать .%1 в .docx (%2).").arg(ext, comErr);
        return false;
    }
    errOut = QStringLiteral("Файл «%1» не является документом Word (.docx/.doc/.rtf).").arg(QFileInfo(srcPath).fileName());
    return false;
}

} // namespace

void AiWordProEngine::enableTrackRevisionsInSettings(const QString &workDir)
{
    const QString settingsPath = workDir + QStringLiteral("/word/settings.xml");
    QDomDocument dom;
    if (QFileInfo::exists(settingsPath)) {
        QFile f(settingsPath);
        if (f.open(QIODevice::ReadOnly)) AiOoxmlPackage::setDomContentPreserveSpaces(dom, &f);
    }
    if (dom.documentElement().isNull()) {
        dom.setContent(QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:settings xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"));
        ensureRelationship(workDir + QStringLiteral("/word/_rels/document.xml.rels"),
                           QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/settings"),
                           QStringLiteral("settings.xml"));
        ensureContentTypeOverride(workDir, QStringLiteral("/word/settings.xml"),
                                  QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.settings+xml"));
    }
    QDomElement root = dom.documentElement();
    if (root.firstChildElement(QStringLiteral("w:trackRevisions")).isNull()) {
        QDomElement tr = dom.createElement(QStringLiteral("w:trackRevisions"));
        // Insert w:trackRevisions near the start of <w:settings> (right after w:zoom/w:proofState if present)
        // to satisfy Word's strict CT_Settings XSD sequence (must precede w:compat, w:rsids, w:themeFontLang, etc.)
        QDomElement afterAnchor = root.firstChildElement(QStringLiteral("w:proofState"));
        if (afterAnchor.isNull()) afterAnchor = root.firstChildElement(QStringLiteral("w:zoom"));
        if (!afterAnchor.isNull()) {
            root.insertAfter(tr, afterAnchor);
        } else if (!root.firstChild().isNull()) {
            root.insertBefore(tr, root.firstChild());
        } else {
            root.appendChild(tr);
        }
        QFile f(settingsPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(dom.toByteArray(-1));
        }
    }
}

QList<QDomElement> AiWordProEngine::collectIndexedTables(const QDomElement &body)
{
    QList<QDomElement> out;
    if (body.isNull()) return out;
    for (QDomElement ch = body.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString tag = ch.tagName();
        if (tag == QStringLiteral("w:tbl")) {
            out.append(ch);
        } else if (tag == QStringLiteral("w:sdt")) {
            const QDomElement sc = ch.firstChildElement(QStringLiteral("w:sdtContent"));
            for (QDomElement sub = sc.firstChildElement(QStringLiteral("w:tbl")); !sub.isNull(); sub = sub.nextSiblingElement(QStringLiteral("w:tbl"))) {
                out.append(sub);
            }
        }
    }
    return out;
}

void AiWordProEngine::prepareClonedTableRow(QDomElement &tr)
{
    if (tr.isNull()) return;
    QDomElement trPr = tr.firstChildElement(QStringLiteral("w:trPr"));
    if (!trPr.isNull()) {
        QDomElement hdr = trPr.firstChildElement(QStringLiteral("w:tblHeader"));
        if (!hdr.isNull()) trPr.removeChild(hdr);
    }
    for (QDomElement tc = tr.firstChildElement(QStringLiteral("w:tc")); !tc.isNull(); tc = tc.nextSiblingElement(QStringLiteral("w:tc"))) {
        QDomElement tcPr = tc.firstChildElement(QStringLiteral("w:tcPr"));
        if (!tcPr.isNull()) {
            QDomElement vm = tcPr.firstChildElement(QStringLiteral("w:vMerge"));
            if (!vm.isNull()) tcPr.removeChild(vm);
        }
    }
}

QJsonObject AiWordProEngine::makeOk(const QJsonValue &result)
{
    return QJsonObject{{"ok", true}, {"result", result}};
}

QJsonObject AiWordProEngine::makeError(const QString &message)
{
    return QJsonObject{{"ok", false}, {"error", message}};
}

QJsonObject AiWordProEngine::inspectWordStructure(const QJsonObject &args)
{
    const int plotId = args.value("plot_id").toInt(0);
    const int reportedPlotId = args.value("_orig_plot_id").toInt(plotId);
    QString srcPath = args.value("file_path").toString().trimmed();
    const int maxElements = qBound(20, args.value("max_elements").toInt(250), 800);
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QString downloadedTmp;
    QString convertedTmp;
    auto cleanup = [&]() {
        if (!downloadedTmp.isEmpty()) QFile::remove(downloadedTmp);
        if (!convertedTmp.isEmpty()) QFile::remove(convertedTmp);
    };

    if (srcPath.isEmpty() && plotId > 0) {
        auto *host = AiHostRegistry::host();
        QString ext = QStringLiteral("docx");
        AiHostDocumentInfo docInfo;
        if (host->getDocumentInfo(plotId, docInfo)) {
            QString e = docInfo.extension.trimmed().toLower();
            while (e.startsWith('.')) e.remove(0, 1);
            if (!e.isEmpty()) ext = e;
        }
        downloadedTmp = AiCadOfficeEngine::defaultTempDir() + QStringLiteral("wp_insp_%1_%2.%3").arg(uid).arg(plotId).arg(ext);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, downloadedTmp, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать Word-документ #%1.").arg(plotId) : dlErr);
        }
        srcPath = downloadedTmp;
    }
    if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) {
        cleanup();
        return makeError(QStringLiteral("Укажите существующий plot_id или file_path (.docx / .doc / .rtf)."));
    }

    QString docxPath, convErr;
    if (!prepareDocxFromSource(srcPath, uid, docxPath, convertedTmp, convErr)) {
        cleanup();
        return makeError(convErr);
    }

    AiWordDocumentModel model;
    QString modelErr;
    if (!AiWordDocumentModel::loadFromFile(docxPath, model, &modelErr, AiOoxmlArchive::effectiveDefaultLimits())) {
        cleanup();
        return makeError(modelErr);
    }
    if (AiToolCancellation::isCancelled()) {
        cleanup();
        return makeError(QStringLiteral("Анализ структуры Word остановлен пользователем."));
    }

    const bool includeFormatting = args.value(QStringLiteral("include_formatting")).toBool(false);
    QString defaultFontName;
    int defaultFontHalfPt = 0;
    QList<QJsonObject> elemFormattingByIdx;
    if (QFileInfo::exists(docxPath)) {
        AiOoxmlWorkDir inspWork(QStringLiteral("wp_insp_fmt"));
        QString unzipErr;
        if (inspWork.isValid() && AiCadOfficeEngine::extractZipToDir(docxPath, inspWork.path(), &unzipErr)) {
            QFile sf(inspWork.path() + QStringLiteral("/word/styles.xml"));
            QDomDocument sdom;
            if (sf.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContentPreserveSpaces(sdom, &sf)) {
                auto pullFont = [&](const QDomElement &rPr) {
                    if (rPr.isNull()) return;
                    if (defaultFontName.isEmpty()) {
                        const QDomElement rf = rPr.firstChildElement(QStringLiteral("w:rFonts"));
                        if (!rf.isNull()) {
                            QString fn = rf.attribute(QStringLiteral("w:ascii")).trimmed();
                            if (fn.isEmpty()) fn = rf.attribute(QStringLiteral("w:hAnsi")).trimmed();
                            if (!fn.isEmpty()) defaultFontName = fn;
                        }
                    }
                    if (defaultFontHalfPt <= 0) {
                        const QDomElement sz = rPr.firstChildElement(QStringLiteral("w:sz"));
                        if (!sz.isNull()) {
                            const int v = sz.attribute(QStringLiteral("w:val")).toInt();
                            if (v >= 8 && v <= 144) defaultFontHalfPt = v;
                        }
                    }
                };
                const QDomNodeList sts = sdom.elementsByTagName(QStringLiteral("w:style"));
                for (int si = 0; si < sts.count(); ++si) {
                    const QDomElement st = sts.at(si).toElement();
                    if (st.attribute(QStringLiteral("w:type")) != QStringLiteral("paragraph")) continue;
                    if (st.attribute(QStringLiteral("w:styleId")).compare(QStringLiteral("Normal"), Qt::CaseInsensitive) == 0 ||
                        st.attribute(QStringLiteral("w:default")) == QStringLiteral("1")) {
                        pullFont(st.firstChildElement(QStringLiteral("w:rPr")));
                    }
                }
                const QDomNodeList dd = sdom.elementsByTagName(QStringLiteral("w:rPrDefault"));
                if (dd.count() > 0) pullFont(dd.at(0).toElement().firstChildElement(QStringLiteral("w:rPr")));
            }
            if (includeFormatting) {
                QFile df(inspWork.path() + QStringLiteral("/word/document.xml"));
                QDomDocument ddom;
                if (df.open(QIODevice::ReadOnly) && AiOoxmlPackage::setDomContentPreserveSpaces(ddom, &df)) {
                    const QDomElement b = ddom.documentElement().firstChildElement(QStringLiteral("w:body"));
                    const QList<QDomElement> direct = directBodyElements(b);
                    for (const QDomElement &el : direct) {
                        QJsonObject fo;
                        if (el.tagName() == QStringLiteral("w:p")) {
                            const QDomElement pPr = el.firstChildElement(QStringLiteral("w:pPr"));
                            if (!pPr.isNull()) {
                                const QDomElement jc = pPr.firstChildElement(QStringLiteral("w:jc"));
                                if (!jc.isNull()) fo.insert(QStringLiteral("align"), jc.attribute(QStringLiteral("w:val")));
                                const QDomElement pShd = pPr.firstChildElement(QStringLiteral("w:shd"));
                                if (!pShd.isNull() && !pShd.attribute(QStringLiteral("w:fill")).isEmpty()) {
                                    fo.insert(QStringLiteral("shading"), pShd.attribute(QStringLiteral("w:fill")));
                                }
                            }
                            QStringList fonts, colors, highlights;
                            QJsonArray sizes;
                            bool anyBold = false, anyItalic = false, anyUnderline = false;
                            const QDomNodeList rs = el.elementsByTagName(QStringLiteral("w:r"));
                            for (int ri = 0; ri < rs.count(); ++ri) {
                                const QDomElement rPr = rs.at(ri).toElement().firstChildElement(QStringLiteral("w:rPr"));
                                if (rPr.isNull()) continue;
                                const QDomElement rf = rPr.firstChildElement(QStringLiteral("w:rFonts"));
                                if (!rf.isNull()) {
                                    const QString fn = rf.attribute(QStringLiteral("w:ascii")).trimmed();
                                    if (!fn.isEmpty() && !fonts.contains(fn)) fonts.append(fn);
                                }
                                const QDomElement sz = rPr.firstChildElement(QStringLiteral("w:sz"));
                                if (!sz.isNull()) {
                                    const double pt = sz.attribute(QStringLiteral("w:val")).toDouble() / 2.0;
                                    if (pt > 0 && !sizes.contains(pt)) sizes.append(pt);
                                }
                                const QDomElement col = rPr.firstChildElement(QStringLiteral("w:color"));
                                if (!col.isNull()) {
                                    const QString cv = col.attribute(QStringLiteral("w:val")).trimmed();
                                    if (!cv.isEmpty() && !colors.contains(cv)) colors.append(cv);
                                }
                                const QDomElement hl = rPr.firstChildElement(QStringLiteral("w:highlight"));
                                if (!hl.isNull()) {
                                    const QString hv = hl.attribute(QStringLiteral("w:val")).trimmed();
                                    if (!hv.isEmpty() && !highlights.contains(hv)) highlights.append(hv);
                                }
                                const QDomElement bEl = rPr.firstChildElement(QStringLiteral("w:b"));
                                if (!bEl.isNull() && bEl.attribute(QStringLiteral("w:val")) != QStringLiteral("0")) anyBold = true;
                                const QDomElement iEl = rPr.firstChildElement(QStringLiteral("w:i"));
                                if (!iEl.isNull() && iEl.attribute(QStringLiteral("w:val")) != QStringLiteral("0")) anyItalic = true;
                                const QDomElement uEl = rPr.firstChildElement(QStringLiteral("w:u"));
                                if (!uEl.isNull() && uEl.attribute(QStringLiteral("w:val")) != QStringLiteral("none")) anyUnderline = true;
                            }
                            if (!fonts.isEmpty()) fo.insert(QStringLiteral("fonts"), QJsonArray::fromStringList(fonts));
                            if (!sizes.isEmpty()) fo.insert(QStringLiteral("font_sizes_pt"), sizes);
                            if (!colors.isEmpty()) fo.insert(QStringLiteral("colors"), QJsonArray::fromStringList(colors));
                            if (!highlights.isEmpty()) fo.insert(QStringLiteral("highlights"), QJsonArray::fromStringList(highlights));
                            if (anyBold) fo.insert(QStringLiteral("bold"), true);
                            if (anyItalic) fo.insert(QStringLiteral("italic"), true);
                            if (anyUnderline) fo.insert(QStringLiteral("underline"), true);
                        }
                        elemFormattingByIdx.append(fo);
                    }
                }
            }
        }
    }

    auto inspectTableModel = [](const AiWordTable &tbl, int elemIndex) -> QJsonObject {
        QJsonArray headerCells;
        QJsonArray sampleRows;
        for (int r = 0; r < tbl.rows.size() && r < 3; ++r) {
            const AiWordTableRow &row = tbl.rows.at(r);
            QJsonArray rowCells;
            for (const AiWordTableCell &cell : row.cells) {
                rowCells.append(cell.plainText().trimmed().left(80));
                for (int s = 1; s < cell.gridSpan; ++s) rowCells.append(QStringLiteral(""));
            }
            if (r == 0) headerCells = rowCells;
            else sampleRows.append(rowCells);
        }
        QJsonObject tj{
            {"table_index", tbl.tableIndex},
            {"element_index", elemIndex},
            {"section_index", tbl.sectionIndex},
            {"parent_heading", tbl.parentHeadingText},
            {"block_path", tbl.locator.blockPath},
            {"nested_tables_count", tbl.nestedTablesCount},
            {"rows", tbl.rows.size()},
            {"cols", tbl.totalCols},
            {"headers", headerCells},
            {"sample_rows", sampleRows}
        };
        if (tbl.hasMergedCells) tj.insert("has_merged_cells", true);
        return tj;
    };

    QJsonArray elementsJson;
    QJsonArray outlineJson;
    QJsonArray tablesJson;
    QJsonArray sdtJson;

    struct HeadingTrack {
        int outlineIdx = 0;
        int elemIdx = 0;
        int level = 1;
    };
    QList<HeadingTrack> openHeadings;

    const QList<AiWordBlock> &bodyBlocks = model.mainBody.blocks;
    for (int i = 0; i < bodyBlocks.size(); ++i) {
        const AiWordBlock &blk = bodyBlocks.at(i);
        QJsonObject item{{"index", i}, {"section_index", blk.sectionIndex}};

        if (blk.kind == AiWordBlock::Kind::Paragraph) {
            const AiWordParagraph &p = blk.paragraph;
            const QString txt = p.text.trimmed();
            const int lvl = p.headingLevel;

            item.insert("block_path", p.locator.blockPath);
            if (!p.locator.paraId.isEmpty()) item.insert("para_id", p.locator.paraId);
            if (!p.parentHeadingText.isEmpty()) item.insert("parent_heading", p.parentHeadingText);

            if (lvl > 0) {
                while (!openHeadings.isEmpty() && openHeadings.last().level >= lvl) {
                    QJsonObject ho = outlineJson.at(openHeadings.last().outlineIdx).toObject();
                    ho.insert("end_element_index", i - 1);
                    outlineJson[openHeadings.last().outlineIdx] = ho;
                    openHeadings.removeLast();
                }
                const int oIdx = outlineJson.size();
                outlineJson.append(QJsonObject{
                    {"element_index", i},
                    {"section_index", blk.sectionIndex},
                    {"level", lvl},
                    {"text", txt.left(180)},
                    {"end_element_index", bodyBlocks.size() - 1}
                });
                openHeadings.append({oIdx, i, lvl});

                item.insert("kind", QStringLiteral("heading"));
                item.insert("level", lvl);
                item.insert("text", txt.left(200));
            } else if (p.hasDrawing && txt.isEmpty()) {
                item.insert("kind", QStringLiteral("image"));
            } else if (p.hasSectionBreak && txt.isEmpty()) {
                item.insert("kind", QStringLiteral("section_break"));
            } else if (p.hasPageBreak && txt.isEmpty()) {
                item.insert("kind", QStringLiteral("page_break"));
            } else if (txt.isEmpty()) {
                continue;
            } else {
                item.insert("kind", QStringLiteral("paragraph"));
                item.insert("text", txt.left(180));
                if (p.hasDrawing) item.insert("has_image", true);
                if (p.hasMath) item.insert("has_math", true);
            }
            if (!p.styleId.isEmpty()) item.insert("style", p.styleId);
        } else if (blk.kind == AiWordBlock::Kind::Table) {
            const QJsonObject tj = inspectTableModel(blk.table, i);
            tablesJson.append(tj);
            item.insert("kind", QStringLiteral("table"));
            item.insert("table_index", blk.table.tableIndex);
            item.insert("block_path", blk.table.locator.blockPath);
            item.insert("parent_heading", blk.table.parentHeadingText);
            item.insert("rows", tj.value("rows"));
            item.insert("cols", tj.value("cols"));
            item.insert("headers", tj.value("headers"));
            if (blk.table.hasMergedCells) item.insert("has_merged_cells", true);
            if (blk.table.nestedTablesCount > 0) item.insert("nested_tables_count", blk.table.nestedTablesCount);
        } else if (blk.kind == AiWordBlock::Kind::ContentControl) {
            item.insert("kind", QStringLiteral("content_control"));
            item.insert("text", blk.plainText().trimmed().left(160));
            if (!blk.sdtTag.isEmpty() || !blk.sdtAlias.isEmpty()) {
                if (sdtJson.size() < 80) {
                    sdtJson.append(QJsonObject{
                        {"tag", blk.sdtTag},
                        {"alias", blk.sdtAlias},
                        {"text", blk.plainText().trimmed().left(120)}
                    });
                }
            }
            QJsonArray sdtTableIndices;
            for (const AiWordBlock &sb : blk.sdtBlocks) {
                if (sb.kind == AiWordBlock::Kind::Table) {
                    tablesJson.append(inspectTableModel(sb.table, i));
                    sdtTableIndices.append(sb.table.tableIndex);
                }
            }
            if (!sdtTableIndices.isEmpty()) item.insert("table_indices", sdtTableIndices);
        } else {
            continue;
        }

        if (elementsJson.size() < maxElements) {
            if (includeFormatting && i < elemFormattingByIdx.size() && !elemFormattingByIdx[i].isEmpty()) {
                item.insert(QStringLiteral("formatting"), elemFormattingByIdx[i]);
            }
            elementsJson.append(item);
        }
    }

    QJsonObject docPropsJson;
    for (auto it = model.customProperties.constBegin(); it != model.customProperties.constEnd(); ++it) {
        docPropsJson.insert(it.key(), it.value());
    }

    QJsonArray commentsJson;
    for (const AiWordComment &cm : model.comments) {
        commentsJson.append(QJsonObject{
            {"id", cm.id},
            {"author", cm.author},
            {"date", cm.date},
            {"text", cm.text.trimmed().left(300)}
        });
    }

    QJsonArray footnotesJson;
    for (const AiWordNote &fn : model.footnotes) {
        footnotesJson.append(fn.toJson());
    }
    QJsonArray endnotesJson;
    for (const AiWordNote &en : model.endnotes) {
        endnotesJson.append(en.toJson());
    }
    QJsonArray trackedJson;
    for (const AiWordTrackedChange &tc : model.trackedChanges) {
        trackedJson.append(tc.toJson());
    }

    QJsonArray headersFootersFiles;
    QJsonArray headersFootersTables;
    auto collectPartTables = [&](const QList<AiWordPartModel> &parts, bool isHdrPart) {
        for (const AiWordPartModel &part : parts) {
            const QString basePart = part.partPath.mid(QStringLiteral("word/").size());
            headersFootersFiles.append(basePart);
            int ptIdx = 0;
            for (const AiWordBlock &blk : part.blocks) {
                if (blk.kind != AiWordBlock::Kind::Table) continue;
                QJsonObject tj = inspectTableModel(blk.table, -1);
                tj.insert(QStringLiteral("scope"), isHdrPart ? QStringLiteral("header") : QStringLiteral("footer"));
                tj.insert(QStringLiteral("part_path"), part.partPath);
                tj.insert(QStringLiteral("part"), basePart);
                tj.insert(isHdrPart ? QStringLiteral("header_table_index") : QStringLiteral("footer_table_index"), ptIdx++);
                headersFootersTables.append(tj);
            }
        }
    };
    collectPartTables(model.headers, true);
    collectPartTables(model.footers, false);

    const bool hasTrackChanges = !model.trackedChanges.isEmpty();
    const int sectionsCount = model.sectionsCount;

    cleanup();

    QJsonObject res{
        {"plot_id", reportedPlotId},
        {"revision_sha256", model.revisionSha256},
        {"model_complete", model.complete},
        {"total_body_elements", bodyBlocks.size()},
        {"sections_count", sectionsCount},
        {"has_track_changes", hasTrackChanges},
        {"headers_footers_files", headersFootersFiles},
        {"headers_footers_tables", headersFootersTables},
        {"outline", outlineJson},
        {"tables", tablesJson},
        {"elements", elementsJson},
        {"elements_truncated", bodyBlocks.size() > elementsJson.size()}
    };
    if (!defaultFontName.isEmpty()) res.insert(QStringLiteral("default_font"), defaultFontName);
    if (defaultFontHalfPt > 0) res.insert(QStringLiteral("default_font_size_pt"), defaultFontHalfPt / 2.0);
    if (!docPropsJson.isEmpty()) res.insert("doc_properties", docPropsJson);
    if (!sdtJson.isEmpty()) res.insert("content_controls", sdtJson);
    if (!commentsJson.isEmpty()) res.insert("existing_comments", commentsJson);
    if (!footnotesJson.isEmpty()) res.insert("footnotes", footnotesJson);
    if (!endnotesJson.isEmpty()) res.insert("endnotes", endnotesJson);
    if (!trackedJson.isEmpty()) res.insert("tracked_changes", trackedJson);
    if (!model.limitations.isEmpty()) res.insert("limitations", QJsonArray::fromStringList(model.limitations));
    if (!model.unsupportedFeatures.isEmpty()) {
        res.insert("unsupported_features", QJsonArray::fromStringList(model.unsupportedFeatures));
    }
    return makeOk(res);
}

int AiWordProEngine::applyTrackedReplacementsToDom(QDomDocument &dom,
                                                   const QJsonObject &replacements,
                                                   const QString &author,
                                                   int &nextRevId)
{
    if (replacements.isEmpty()) return 0;
    const QString safeAuthor = author.trimmed().isEmpty() ? QStringLiteral("ИИ-Инженер") : author.trimmed();
    const QString isoDate = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    int applied = 0;

    // Prepare sorted key/value list (longest key first so overlapping prefixes match deterministically)
    QList<QPair<QString, QString>> rules;
    for (auto it = replacements.constBegin(); it != replacements.constEnd(); ++it) {
        const QString k = it.key();
        const QString v = it.value().toVariant().toString();
        if (!k.isEmpty() && k != v) rules.append({k, v});
    }
    if (rules.isEmpty()) return 0;
    std::sort(rules.begin(), rules.end(), [](const auto &a, const auto &b) {
        return a.first.size() > b.first.size();
    });

    struct MatchSpan {
        int start = 0;
        int len = 0;
        QString oldStr;
        QString newStr;
    };

    // Single-pass non-overlapping left-to-right matcher (prevents cascading re-matches)
    auto findNonOverlappingMatches = [&](const QString &src) -> QList<MatchSpan> {
        QList<MatchSpan> out;
        int pos = 0;
        while (pos < src.size()) {
            int bestPos = -1;
            int bestRuleIdx = -1;
            for (int ri = 0; ri < rules.size(); ++ri) {
                const int idx = src.indexOf(rules[ri].first, pos);
                if (idx >= 0) {
                    if (bestPos < 0 || idx < bestPos ||
                        (idx == bestPos && rules[ri].first.size() > rules[bestRuleIdx].first.size())) {
                        bestPos = idx;
                        bestRuleIdx = ri;
                    }
                }
            }
            if (bestPos < 0) break;
            const auto &rule = rules[bestRuleIdx];
            out.append({bestPos, static_cast<int>(rule.first.size()), rule.first, rule.second});
            pos = bestPos + static_cast<int>(rule.first.size());
        }
        return out;
    };

    auto makePlainRun = [&](const QDomElement &origRPr, const QString &text) -> QDomElement {
        QDomElement r = dom.createElement(QStringLiteral("w:r"));
        if (!origRPr.isNull()) r.appendChild(origRPr.cloneNode(true));
        QDomElement t = dom.createElement(QStringLiteral("w:t"));
        t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        t.appendChild(dom.createTextNode(text));
        r.appendChild(t);
        return r;
    };

    auto makeDelIns = [&](const QDomElement &origRPr, const QString &oldStr, const QString &newStr,
                          QDomElement &delEl, QDomElement &insEl) {
        delEl = dom.createElement(QStringLiteral("w:del"));
        delEl.setAttribute(QStringLiteral("w:id"), QString::number(nextRevId++));
        delEl.setAttribute(QStringLiteral("w:author"), safeAuthor);
        delEl.setAttribute(QStringLiteral("w:date"), isoDate);
        QDomElement delR = dom.createElement(QStringLiteral("w:r"));
        if (!origRPr.isNull()) delR.appendChild(origRPr.cloneNode(true));
        QDomElement delT = dom.createElement(QStringLiteral("w:delText"));
        delT.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        delT.appendChild(dom.createTextNode(oldStr));
        delR.appendChild(delT);
        delEl.appendChild(delR);

        insEl = dom.createElement(QStringLiteral("w:ins"));
        insEl.setAttribute(QStringLiteral("w:id"), QString::number(nextRevId++));
        insEl.setAttribute(QStringLiteral("w:author"), safeAuthor);
        insEl.setAttribute(QStringLiteral("w:date"), isoDate);
        QDomElement insR = dom.createElement(QStringLiteral("w:r"));
        if (!origRPr.isNull()) insR.appendChild(origRPr.cloneNode(true));
        QDomElement insT = dom.createElement(QStringLiteral("w:t"));
        insT.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        insT.appendChild(dom.createTextNode(newStr));
        insR.appendChild(insT);
        insEl.appendChild(insR);
    };

    // Returns true ONLY if <w:r> contains solely optional <w:rPr> and a single <w:t>
    // (guarantees we never accidentally destroy <w:drawing>, <w:tab/>, <w:br/>, <w:fldChar/>, footnotes, etc.)
    auto isPureTextRun = [](const QDomElement &r, QDomElement &tOut) -> bool {
        tOut = QDomElement();
        int tCount = 0;
        for (QDomElement ch = r.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            const QString tag = ch.tagName();
            if (tag == QStringLiteral("w:rPr")) continue;
            if (tag == QStringLiteral("w:t")) {
                tOut = ch;
                ++tCount;
            } else {
                return false;
            }
        }
        return tCount == 1;
    };

    // Process one run container (<w:p>, <w:hyperlink>, or <w:sdtContent>) without crossing container boundaries
    auto processContainer = [&](QDomElement container) {
        // Pass 1: per-run multi-match single-pass replacement (handles multiple keys & occurrences per run!)
        QList<QDomElement> directRuns;
        for (QDomElement ch = container.firstChildElement(QStringLiteral("w:r")); !ch.isNull(); ch = ch.nextSiblingElement(QStringLiteral("w:r"))) {
            directRuns.append(ch);
        }
        for (QDomElement &r : directRuns) {
            QDomElement t;
            if (!isPureTextRun(r, t)) continue;
            const QString txt = t.text();
            const QList<MatchSpan> matches = findNonOverlappingMatches(txt);
            if (matches.isEmpty()) continue;

            const QDomElement rPr = r.firstChildElement(QStringLiteral("w:rPr"));
            int cursor = 0;
            for (const MatchSpan &m : matches) {
                if (m.start > cursor) {
                    container.insertBefore(makePlainRun(rPr, txt.mid(cursor, m.start - cursor)), r);
                }
                QDomElement delEl, insEl;
                makeDelIns(rPr, m.oldStr, m.newStr, delEl, insEl);
                container.insertBefore(delEl, r);
                if (!m.newStr.isEmpty()) container.insertBefore(insEl, r);
                cursor = m.start + m.len;
                applied++;
            }
            if (cursor < txt.size()) {
                container.insertBefore(makePlainRun(rPr, txt.mid(cursor)), r);
            }
            container.removeChild(r);
        }

        // Pass 2: safe minimal-span cross-run replacement over contiguous pure-text sibling runs ONLY.
        // Never crosses <w:del>, <w:ins>, <w:hyperlink>, <w:fldChar>, <w:drawing>, <w:tab/>, or <w:br/>!
        QList<QList<QDomElement>> contiguousGroups;
        QList<QDomElement> currentGroup;
        for (QDomElement ch = container.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            QDomElement t;
            if (ch.tagName() == QStringLiteral("w:r") && isPureTextRun(ch, t)) {
                currentGroup.append(ch);
            } else {
                if (currentGroup.size() >= 2) contiguousGroups.append(currentGroup);
                currentGroup.clear();
            }
        }
        if (currentGroup.size() >= 2) contiguousGroups.append(currentGroup);

        for (const QList<QDomElement> &grp : contiguousGroups) {
            struct RunSlice {
                QDomElement r;
                QString text;
                int startOff = 0;
                int endOff = 0;
            };
            QList<RunSlice> slices;
            QString combined;
            for (const QDomElement &r : grp) {
                const QString txt = r.firstChildElement(QStringLiteral("w:t")).text();
                const int sOff = static_cast<int>(combined.size());
                combined += txt;
                slices.append({r, txt, sOff, static_cast<int>(combined.size())});
            }

            const QList<MatchSpan> matches = findNonOverlappingMatches(combined);
            if (matches.isEmpty()) continue;

            // Process matches in reverse order so earlier runs & offsets stay untouched!
            for (int mi = matches.size() - 1; mi >= 0; --mi) {
                const MatchSpan &m = matches[mi];
                const int mStart = m.start;
                const int mEnd = m.start + m.len;

                int firstIdx = -1, lastIdx = -1;
                for (int si = 0; si < slices.size(); ++si) {
                    if (slices[si].endOff > mStart && slices[si].startOff < mEnd) {
                        if (firstIdx < 0) firstIdx = si;
                        lastIdx = si;
                    }
                }
                if (firstIdx < 0 || lastIdx < 0) continue;

                const QDomElement anchor = slices[firstIdx].r;
                const QDomElement firstRPr = slices[firstIdx].r.firstChildElement(QStringLiteral("w:rPr"));
                const QDomElement lastRPr = slices[lastIdx].r.firstChildElement(QStringLiteral("w:rPr"));

                const int prefixLen = mStart - slices[firstIdx].startOff;
                const int suffixStartInLast = mEnd - slices[lastIdx].startOff;
                const QString prefix = prefixLen > 0 ? slices[firstIdx].text.left(prefixLen) : QString();
                const QString suffix = suffixStartInLast < slices[lastIdx].text.size()
                    ? slices[lastIdx].text.mid(suffixStartInLast)
                    : QString();

                QDomElement newPrefixRun;
                if (!prefix.isEmpty()) {
                    newPrefixRun = makePlainRun(firstRPr, prefix);
                    container.insertBefore(newPrefixRun, anchor);
                }
                QDomElement delEl, insEl;
                makeDelIns(firstRPr, m.oldStr, m.newStr, delEl, insEl);
                container.insertBefore(delEl, anchor);
                if (!m.newStr.isEmpty()) container.insertBefore(insEl, anchor);
                if (!suffix.isEmpty()) {
                    container.insertBefore(makePlainRun(lastRPr, suffix), anchor);
                }
                for (int si = firstIdx; si <= lastIdx; ++si) {
                    container.removeChild(slices[si].r);
                }
                // Update slice metadata for firstIdx if an earlier match in this reverse loop also starts inside slices[firstIdx]
                if (!prefix.isEmpty()) {
                    slices[firstIdx].r = newPrefixRun;
                    slices[firstIdx].text = prefix;
                    slices[firstIdx].endOff = slices[firstIdx].startOff + prefix.size();
                } else {
                    slices[firstIdx].endOff = slices[firstIdx].startOff;
                }
                for (int si = firstIdx + 1; si <= lastIdx; ++si) {
                    slices[si].endOff = slices[si].startOff;
                }
                applied++;
            }
        }
    };

    const QDomNodeList pList = dom.elementsByTagName(QStringLiteral("w:p"));
    for (int pi = 0; pi < pList.count(); ++pi) {
        QDomElement p = pList.at(pi).toElement();
        // Skip paragraphs inside <w:del> or <w:ins>
        const QString parentTag = p.parentNode().toElement().tagName();
        if (parentTag == QStringLiteral("w:del") || parentTag == QStringLiteral("w:ins")) continue;

        processContainer(p);

        // Also traverse inline <w:hyperlink> and inline <w:sdt>/<w:sdtContent> within this paragraph
        std::function<void(const QDomElement &)> visitInlineContainers = [&](const QDomElement &parent) {
            for (QDomElement ch = parent.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                const QString tag = ch.tagName();
                if (tag == QStringLiteral("w:hyperlink")) {
                    processContainer(ch);
                    visitInlineContainers(ch);
                } else if (tag == QStringLiteral("w:sdt")) {
                    QDomElement sc = ch.firstChildElement(QStringLiteral("w:sdtContent"));
                    if (!sc.isNull() && sc.firstChildElement(QStringLiteral("w:p")).isNull()) {
                        processContainer(sc);
                        visitInlineContainers(sc);
                    }
                }
            }
        };
        visitInlineContainers(p);
    }
    return applied;
}

int AiWordProEngine::applyDocPropertiesToWorkDir(const QString &workDir,
                                                 QDomDocument &docDom,
                                                 const QJsonObject &props)
{
    if (props.isEmpty()) return 0;
    int updated = 0;

    // 1. Update or create docProps/custom.xml
    const QString customPath = workDir + QStringLiteral("/docProps/custom.xml");
    QDir().mkpath(workDir + QStringLiteral("/docProps"));
    QDomDocument cdom;
    if (QFileInfo::exists(customPath)) {
        QFile f(customPath);
        if (f.open(QIODevice::ReadOnly)) cdom.setContent(&f);
    }
    if (cdom.documentElement().isNull()) {
        cdom.setContent(QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/custom-properties\" "
            "xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\"/>"));
    }
    QDomElement root = cdom.documentElement();
    int maxPid = 1;
    const QDomNodeList existing = root.elementsByTagName(QStringLiteral("property"));
    for (int i = 0; i < existing.count(); ++i) {
        maxPid = qMax(maxPid, existing.at(i).toElement().attribute(QStringLiteral("pid")).toInt());
    }

    for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
        const QString key = it.key().trimmed();
        const QString val = it.value().toVariant().toString();
        if (key.isEmpty()) continue;

        bool found = false;
        const QDomNodeList curList = root.elementsByTagName(QStringLiteral("property"));
        for (int i = 0; i < curList.count(); ++i) {
            QDomElement pe = curList.at(i).toElement();
            if (pe.attribute(QStringLiteral("name")).compare(key, Qt::CaseInsensitive) == 0) {
                while (pe.hasChildNodes()) pe.removeChild(pe.firstChild());
                QDomElement vt = cdom.createElement(QStringLiteral("vt:lpwstr"));
                vt.appendChild(cdom.createTextNode(val));
                pe.appendChild(vt);
                found = true;
                break;
            }
        }
        if (!found) {
            QDomElement pe = cdom.createElement(QStringLiteral("property"));
            pe.setAttribute(QStringLiteral("fmtid"), QStringLiteral("{D5CDD505-2E9C-101B-9397-08002B2CF9AE}"));
            pe.setAttribute(QStringLiteral("pid"), QString::number(++maxPid));
            pe.setAttribute(QStringLiteral("name"), key);
            QDomElement vt = cdom.createElement(QStringLiteral("vt:lpwstr"));
            vt.appendChild(cdom.createTextNode(val));
            pe.appendChild(vt);
            root.appendChild(pe);
        }
        updated++;
    }
    {
        QFile f(customPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(cdom.toByteArray(-1));
        }
    }
    ensureRelationship(workDir + QStringLiteral("/_rels/.rels"),
                       QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/custom-properties"),
                       QStringLiteral("docProps/custom.xml"));
    ensureContentTypeOverride(workDir, QStringLiteral("/docProps/custom.xml"),
                              QStringLiteral("application/vnd.openxmlformats-officedocument.custom-properties+xml"));

    // 2. Also refresh matching <w:sdt> Content Controls and <w:fldSimple w:instr="DOCPROPERTY ...">
    auto refreshDomProps = [&](QDomDocument &targetDom) {
        const QDomNodeList sdts = targetDom.elementsByTagName(QStringLiteral("w:sdt"));
        for (int i = 0; i < sdts.count(); ++i) {
            QDomElement sdt = sdts.at(i).toElement();
            const QDomElement pr = sdt.firstChildElement(QStringLiteral("w:sdtPr"));
            const QString tag = pr.firstChildElement(QStringLiteral("w:tag")).attribute(QStringLiteral("w:val"));
            const QString alias = pr.firstChildElement(QStringLiteral("w:alias")).attribute(QStringLiteral("w:val"));
            QString matchKey;
            for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
                if ((!tag.isEmpty() && tag.compare(it.key(), Qt::CaseInsensitive) == 0) ||
                    (!alias.isEmpty() && alias.compare(it.key(), Qt::CaseInsensitive) == 0)) {
                    matchKey = it.key();
                    break;
                }
            }
            if (!matchKey.isEmpty()) {
                QDomElement content = sdt.firstChildElement(QStringLiteral("w:sdtContent"));
                const QDomNodeList tNodes = content.elementsByTagName(QStringLiteral("w:t"));
                if (tNodes.count() > 0) {
                    QDomElement t0 = tNodes.at(0).toElement();
                    t0.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                    while (t0.hasChildNodes()) t0.removeChild(t0.firstChild());
                    t0.appendChild(targetDom.createTextNode(props.value(matchKey).toVariant().toString()));
                    for (int k = 1; k < tNodes.count(); ++k) {
                        QDomElement ex = tNodes.at(k).toElement();
                        while (ex.hasChildNodes()) ex.removeChild(ex.firstChild());
                    }
                }
            }
        }
        const QDomNodeList flds = targetDom.elementsByTagName(QStringLiteral("w:fldSimple"));
        for (int i = 0; i < flds.count(); ++i) {
            QDomElement fld = flds.at(i).toElement();
            const QString instr = fld.attribute(QStringLiteral("w:instr"));
            if (!instr.contains(QStringLiteral("DOCPROPERTY"), Qt::CaseInsensitive)) continue;
            for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
                if (instr.contains(it.key(), Qt::CaseInsensitive)) {
                    const QDomNodeList tNodes = fld.elementsByTagName(QStringLiteral("w:t"));
                    if (tNodes.count() > 0) {
                        QDomElement t0 = tNodes.at(0).toElement();
                        t0.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                        while (t0.hasChildNodes()) t0.removeChild(t0.firstChild());
                        t0.appendChild(targetDom.createTextNode(it.value().toVariant().toString()));
                        for (int k = 1; k < tNodes.count(); ++k) {
                            QDomElement ex = tNodes.at(k).toElement();
                            while (ex.hasChildNodes()) ex.removeChild(ex.firstChild());
                        }
                    }
                    break;
                }
            }
        }
    };

    refreshDomProps(docDom);
    QDir wordDir(workDir + QStringLiteral("/word"));
    for (const QString &hf : wordDir.entryList(QStringList{QStringLiteral("header*.xml"), QStringLiteral("footer*.xml")}, QDir::Files)) {
        const QString p = wordDir.filePath(hf);
        QDomDocument hdom;
        QFile f(p);
        if (!f.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContentPreserveSpaces(hdom, &f)) continue;
        f.close();
        refreshDomProps(hdom);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(hdom.toByteArray(-1));
        }
    }
    return updated;
}

int AiWordProEngine::applyCommentsToWorkDir(const QString &workDir,
                                            QDomDocument &docDom,
                                            const QJsonArray &commentsArr,
                                            const QString &defaultAuthor,
                                            QStringList &warnings)
{
    if (commentsArr.isEmpty()) return 0;

    const QString commentsPath = workDir + QStringLiteral("/word/comments.xml");
    QDomDocument cdom;
    if (QFileInfo::exists(commentsPath)) {
        QFile f(commentsPath);
        if (f.open(QIODevice::ReadOnly)) cdom.setContent(&f);
    }
    if (cdom.documentElement().isNull()) {
        cdom.setContent(QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
            "<w:comments xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"));
    }
    QDomElement cRoot = cdom.documentElement();
    AiOoxmlIdAllocator idAlloc;
    idAlloc.scanWorkDir(workDir);
    idAlloc.scanDom(docDom, QStringLiteral("word/document.xml"));
    idAlloc.scanDom(cdom, QStringLiteral("word/comments.xml"));
    int nextCommentId = static_cast<int>(idAlloc.nextCommentId());

    QDomElement body = docDom.documentElement().firstChildElement(QStringLiteral("w:body"));
    const QList<QDomElement> bodyElems = directBodyElements(body);
    const QList<QDomElement> allTables = collectIndexedTables(body);
    const QDomNodeList allParas = body.elementsByTagName(QStringLiteral("w:p"));
    const QString isoDate = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    int added = 0;
    for (const QJsonValue &cv : commentsArr) {
        const QJsonObject co = cv.toObject();
        const QString commentText = co.value("text").toString().trimmed();
        if (commentText.isEmpty()) continue;
        const QString author = co.value("author").toString(defaultAuthor.isEmpty() ? QStringLiteral("ИИ-Инженер") : defaultAuthor).trimmed();
        const QString initials = co.value("initials").toString(QStringLiteral("AI")).trimmed();

        QDomElement targetP;

        // 1. Target table cell (table_index + row + col, merge-aware!)
        int tIdx = co.contains("table_index") ? co.value("table_index").toInt(0) : -1;
        int eIdx = co.contains("element_index") ? co.value("element_index").toInt(-1) : -1;
        QString matchStr = !co.value("paragraph_match").toString().trimmed().isEmpty()
            ? co.value("paragraph_match").toString().trimmed()
            : co.value("anchor_text").toString().trimmed();
        if (tIdx < 0 && eIdx < 0 && matchStr.isEmpty()) {
            static const QRegularExpression tblTargetRe(QStringLiteral("^(?:table_index|table|tbl)\\s*[:#]?\\s*(\\d+)$"), QRegularExpression::CaseInsensitiveOption);
            for (const char *alt : {"anchor", "target", "target_text", "quote", "match"}) {
                const QString av = co.value(QLatin1String(alt)).toVariant().toString().trimmed();
                if (av.isEmpty()) continue;
                const auto tm = tblTargetRe.match(av);
                bool numOk = false;
                const int numVal = av.toInt(&numOk);
                if (tm.hasMatch()) tIdx = tm.captured(1).toInt();
                else if (numOk && numVal >= 0) eIdx = numVal;
                else matchStr = av;
                break;
            }
        }
        if (tIdx >= 0) {
            const int row = co.value("row").toInt(0);
            const int col = co.value("col").toInt(0);
            if (tIdx >= 0 && tIdx < allTables.size()) {
                QDomElement tbl = allTables[tIdx];
                int r = 0;
                for (QDomElement tr = tbl.firstChildElement(QStringLiteral("w:tr")); !tr.isNull(); tr = tr.nextSiblingElement(QStringLiteral("w:tr")), ++r) {
                    if (r != row) continue;
                    QDomElement tc = findCellAtVisualCol(tr, col);
                    if (!tc.isNull()) targetP = tc.firstChildElement(QStringLiteral("w:p"));
                    break;
                }
            }
        }
        // 2. Target body element index
        if (targetP.isNull() && eIdx >= 0) {
            if (eIdx >= 0 && eIdx < bodyElems.size()) {
                const QDomElement &el = bodyElems[eIdx];
                if (el.tagName() == QStringLiteral("w:p")) targetP = el;
                else {
                    const QDomNodeList ps = el.elementsByTagName(QStringLiteral("w:p"));
                    if (ps.count() > 0) targetP = ps.at(0).toElement();
                }
            }
        }
        // 3. Target by text substring match (paragraph_match / anchor_text / anchor)
        if (targetP.isNull() && !matchStr.isEmpty()) {
            for (int pi = 0; pi < allParas.count(); ++pi) {
                QDomElement p = allParas.at(pi).toElement();
                if (extractElemText(p).contains(matchStr, Qt::CaseInsensitive)) {
                    targetP = p;
                    break;
                }
            }
        }

        if (targetP.isNull()) {
            warnings.append(QStringLiteral("Комментарий не привязан (целевой элемент не найден): «%1»").arg(commentText.left(60)));
            continue;
        }

        const QString idStr = QString::number(nextCommentId++);

        // Add comment body to word/comments.xml
        QDomElement cm = cdom.createElement(QStringLiteral("w:comment"));
        cm.setAttribute(QStringLiteral("w:id"), idStr);
        cm.setAttribute(QStringLiteral("w:author"), author);
        cm.setAttribute(QStringLiteral("w:date"), isoDate);
        cm.setAttribute(QStringLiteral("w:initials"), initials);
        for (const QString &line : commentText.split('\n')) {
            QDomElement cp = cdom.createElement(QStringLiteral("w:p"));
            QDomElement cr = cdom.createElement(QStringLiteral("w:r"));
            QDomElement ct = cdom.createElement(QStringLiteral("w:t"));
            ct.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
            ct.appendChild(cdom.createTextNode(line));
            cr.appendChild(ct);
            cp.appendChild(cr);
            cm.appendChild(cp);
        }
        cRoot.appendChild(cm);

        // Anchor comment range onto targetP
        QDomElement rangeStart = docDom.createElement(QStringLiteral("w:commentRangeStart"));
        rangeStart.setAttribute(QStringLiteral("w:id"), idStr);
        QDomElement pPr = targetP.firstChildElement(QStringLiteral("w:pPr"));
        if (!pPr.isNull()) targetP.insertAfter(rangeStart, pPr);
        else targetP.insertBefore(rangeStart, targetP.firstChild());

        QDomElement rangeEnd = docDom.createElement(QStringLiteral("w:commentRangeEnd"));
        rangeEnd.setAttribute(QStringLiteral("w:id"), idStr);
        targetP.appendChild(rangeEnd);

        QDomElement refRun = docDom.createElement(QStringLiteral("w:r"));
        QDomElement refEl = docDom.createElement(QStringLiteral("w:commentReference"));
        refEl.setAttribute(QStringLiteral("w:id"), idStr);
        refRun.appendChild(refEl);
        targetP.appendChild(refRun);
        added++;
    }

    if (added > 0) {
        QFile f(commentsPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(cdom.toByteArray(-1));
        }
        ensureRelationship(workDir + QStringLiteral("/word/_rels/document.xml.rels"),
                           QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments"),
                           QStringLiteral("comments.xml"));
        ensureContentTypeOverride(workDir, QStringLiteral("/word/comments.xml"),
                                  QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml"));
    }
    return added;
}

void AiWordProEngine::applyAdvancedEditsToWorkDir(const QString &workDir,
                                                  QDomDocument &docDom,
                                                  const QJsonObject &args,
                                                  bool isLandscape,
                                                  const RenderBlocksCallback &renderBlocks,
                                                  AdvancedEditStats &stats)
{
    QDomElement docRoot = docDom.documentElement();
    ensureDocumentNamespaces(docRoot);
    QDomElement body = docRoot.firstChildElement(QStringLiteral("w:body"));
    if (body.isNull()) return;
    const HostHeadingStyles hostStyles = loadHostHeadingStyles(workDir);

    auto asArrayOrSingleObject = [](const QJsonValue &v) -> QJsonArray {
        if (v.isArray()) return v.toArray();
        if (v.isObject() && !v.toObject().isEmpty()) return QJsonArray{v};
        return {};
    };
    auto extractBlocksFlexible = [](const QJsonObject &o) -> QJsonArray {
        QJsonArray blks = o.value("blocks").toArray();
        if (blks.isEmpty()) blks = o.value("new_blocks").toArray();
        if (blks.isEmpty()) {
            QString txt = o.value("text").toString().trimmed();
            if (txt.isEmpty()) txt = o.value("content").toString().trimmed();
            if (!txt.isEmpty()) {
                for (const QString &line : txt.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    blks.append(QJsonObject{{"type", QStringLiteral("paragraph")}, {"text", line.trimmed()}});
                }
            }
        }
        return blks;
    };

    // 1. Targeted table cell edits: [{table_index, row, col, text}] (unified table index + gridSpan/vMerge aware)
    const QJsonArray editCells = asArrayOrSingleObject(args.value("edit_table_cells"));
    if (!editCells.isEmpty()) {
        const QList<QDomElement> tbls = collectIndexedTables(body);
        auto describeTablesHint = [&]() -> QString {
            if (tbls.isEmpty()) return QStringLiteral("В документе нет таблиц.");
            QStringList desc;
            for (int ti = 0; ti < tbls.size() && ti < 8; ++ti) {
                QStringList hdr;
                const QDomElement firstTr = tbls[ti].firstChildElement(QStringLiteral("w:tr"));
                int c = 0;
                for (QDomElement tc = firstTr.firstChildElement(QStringLiteral("w:tc")); !tc.isNull() && c < 4; tc = tc.nextSiblingElement(QStringLiteral("w:tc")), ++c) {
                    const QString txt = extractElemText(tc).simplified().left(24);
                    if (!txt.isEmpty()) hdr.append(txt);
                }
                desc.append(QStringLiteral("#%1 [%2]").arg(ti).arg(hdr.join(QStringLiteral(" | "))));
            }
            return QStringLiteral("В документе %1 таблиц (индексы 0..%2): %3.")
                .arg(tbls.size()).arg(tbls.size() - 1).arg(desc.join(QStringLiteral("; ")));
        };
        for (const QJsonValue &cv : editCells) {
            const QJsonObject co = cv.toObject();
            const QString scope = co.value(QStringLiteral("scope")).toString().trimmed().toLower();
            const QString partTarget = co.value(QStringLiteral("part_path")).toString(
                co.value(QStringLiteral("part")).toString()).trimmed().toLower();
            if (scope == QLatin1String("headers_footers") ||
                scope == QLatin1String("header") ||
                scope == QLatin1String("footer") ||
                co.contains(QStringLiteral("footer_table_index")) ||
                co.contains(QStringLiteral("header_table_index")) ||
                partTarget.contains(QStringLiteral("header")) ||
                partTarget.contains(QStringLiteral("footer"))) {
                continue;
            }
            const int tIdx = co.value("table_index").toInt(0);
            const int row = co.value("row").toInt(-1);
            const int col = co.value("col").toInt(-1);
            if (tIdx < 0 || tIdx >= tbls.size() || row < 0 || col < 0) {
                stats.warnings.append(QStringLiteral("edit_table_cells: неверный индекс table=%1, row=%2, col=%3. %4")
                                          .arg(tIdx).arg(row).arg(col).arg(describeTablesHint()));
                continue;
            }
            QDomElement tbl = tbls[tIdx];
            int r = 0;
            bool done = false;
            for (QDomElement tr = tbl.firstChildElement(QStringLiteral("w:tr")); !tr.isNull(); tr = tr.nextSiblingElement(QStringLiteral("w:tr")), ++r) {
                if (r != row) continue;
                bool isVMergeCont = false;
                QDomElement tc = findCellAtVisualCol(tr, col, &isVMergeCont);
                if (!tc.isNull()) {
                    if (isVMergeCont) {
                        stats.warnings.append(QStringLiteral("edit_table_cells: ячейка (%1,%2) таблицы #%3 является продолжением вертикального объединения (vMerge) — редактируйте верхнюю ячейку объединения.").arg(row).arg(col).arg(tIdx));
                    }
                    QString newCellText;
                    bool hasTextField = false;
                    for (const char *tk : {"text", "value", "new_text", "content"}) {
                        const QString k = QLatin1String(tk);
                        if (co.contains(k)) {
                            newCellText = co.value(k).toVariant().toString();
                            hasTextField = true;
                            break;
                        }
                    }
                    const bool hasRunsArr = co.value(QStringLiteral("runs")).isArray() && !co.value(QStringLiteral("runs")).toArray().isEmpty();
                    const bool hasStyleOnly = hasCellStyleKeys(co);
                    if (!hasTextField && !hasRunsArr && !hasStyleOnly) {
                        stats.warnings.append(QStringLiteral("edit_table_cells: не указано поле text/runs или параметры стиля для ячейки (%1,%2) таблицы #%3 — ячейка не изменена.")
                                                  .arg(row).arg(col).arg(tIdx));
                        done = true;
                        break;
                    }
                    if (hasRunsArr) {
                        // Replace cell text with styled runs preserving existing <w:tcPr> and first <w:pPr>
                        QDomElement firstP = tc.firstChildElement(QStringLiteral("w:p"));
                        QDomElement tplPPr = firstP.isNull() ? QDomElement() : firstP.firstChildElement(QStringLiteral("w:pPr")).cloneNode(true).toElement();
                        QDomElement tplRPr = (!firstP.isNull() && !firstP.firstChildElement(QStringLiteral("w:r")).isNull())
                            ? firstP.firstChildElement(QStringLiteral("w:r")).firstChildElement(QStringLiteral("w:rPr")).cloneNode(true).toElement()
                            : QDomElement();
                        QList<QDomNode> toRem;
                        for (QDomNode n = tc.firstChild(); !n.isNull(); n = n.nextSibling()) {
                            if (n.isElement() && n.toElement().tagName() == QStringLiteral("w:tcPr")) continue;
                            toRem.append(n);
                        }
                        for (const QDomNode &n : toRem) tc.removeChild(n);
                        QDomElement np = docDom.createElement(QStringLiteral("w:p"));
                        if (!tplPPr.isNull()) np.appendChild(tplPPr);
                        for (const QJsonValue &rv : co.value(QStringLiteral("runs")).toArray()) {
                            QDomElement nr = docDom.createElement(QStringLiteral("w:r"));
                            if (!tplRPr.isNull()) nr.appendChild(tplRPr.cloneNode(true));
                            QString rTxt;
                            if (rv.isObject()) {
                                const QJsonObject ro = rv.toObject();
                                rTxt = ro.value(QStringLiteral("text")).toVariant().toString();
                                applyRunStylePatchToRun(docDom, nr, ro);
                            } else {
                                rTxt = rv.toVariant().toString();
                            }
                            QDomElement nt = docDom.createElement(QStringLiteral("w:t"));
                            nt.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                            nt.appendChild(docDom.createTextNode(rTxt));
                            nr.appendChild(nt);
                            np.appendChild(nr);
                        }
                        tc.appendChild(np);
                    } else if (hasTextField) {
                        setCellTextPreservingStyle(docDom, tc, newCellText);
                    }

                    // Cell-level <w:tcPr> formatting: fill/shading, v_align, borders
                    if (co.contains(QStringLiteral("fill")) || co.contains(QStringLiteral("shading")) ||
                        co.contains(QStringLiteral("v_align")) || co.contains(QStringLiteral("borders"))) {
                        QDomElement tcPr = ensureFirstChildElement(docDom, tc, QStringLiteral("w:tcPr"));
                        const QString rawFill = co.contains(QStringLiteral("fill"))
                            ? co.value(QStringLiteral("fill")).toString()
                            : co.value(QStringLiteral("shading")).toString();
                        if (!rawFill.trimmed().isEmpty()) {
                            const QString lf = rawFill.trimmed().toLower();
                            if (lf == QStringLiteral("none") || lf == QStringLiteral("transparent")) {
                                removeChildTag(tcPr, QStringLiteral("w:shd"));
                            } else {
                                const QString hx = normColorHex(rawFill, false);
                                if (!hx.isEmpty() && hx != QStringLiteral("auto")) {
                                    QDomElement shd = upsertOrderedChild(docDom, tcPr, QStringLiteral("w:shd"), kTcPrOrder());
                                    shd.setAttribute(QStringLiteral("w:val"), QStringLiteral("clear"));
                                    shd.setAttribute(QStringLiteral("w:color"), QStringLiteral("auto"));
                                    shd.setAttribute(QStringLiteral("w:fill"), hx);
                                }
                            }
                        }
                        if (co.contains(QStringLiteral("v_align"))) {
                            const QString va = co.value(QStringLiteral("v_align")).toString().trimmed().toLower();
                            if (va == QStringLiteral("top") || va == QStringLiteral("center") || va == QStringLiteral("bottom")) {
                                upsertOrderedChild(docDom, tcPr, QStringLiteral("w:vAlign"), kTcPrOrder())
                                    .setAttribute(QStringLiteral("w:val"), va);
                            }
                        }
                        if (co.contains(QStringLiteral("borders"))) {
                            applyBordersToParent(docDom, tcPr, QStringLiteral("w:tcBorders"), co.value(QStringLiteral("borders")), kTcPrOrder(), false);
                        }
                    }

                    // Paragraph alignment inside cell
                    if (co.contains(QStringLiteral("align"))) {
                        const QString al = normParaAlign(co.value(QStringLiteral("align")).toString());
                        const QDomNodeList cps = tc.elementsByTagName(QStringLiteral("w:p"));
                        for (int pi = 0; pi < cps.count(); ++pi) {
                            QDomElement cp = cps.at(pi).toElement();
                            QDomElement pPr = ensureFirstChildElement(docDom, cp, QStringLiteral("w:pPr"));
                            upsertOrderedChild(docDom, pPr, QStringLiteral("w:jc"), kPPrOrder())
                                .setAttribute(QStringLiteral("w:val"), al);
                        }
                    }

                    // Run-level formatting applied to all runs in cell (unless explicit runs[] already styled individually)
                    if (!hasRunsArr && hasRunStyleKeys(co)) {
                        QJsonObject runPatch = co;
                        runPatch.remove(QStringLiteral("shading"));
                        runPatch.remove(QStringLiteral("bg_color"));
                        if (hasRunStyleKeys(runPatch)) {
                            const QDomNodeList crs = tc.elementsByTagName(QStringLiteral("w:r"));
                            for (int ri = 0; ri < crs.count(); ++ri) {
                                QDomElement cr = crs.at(ri).toElement();
                                applyRunStylePatchToRun(docDom, cr, runPatch);
                            }
                        }
                    }
                    stats.cellsEdited++;
                    done = true;
                }
                break;
            }
            if (!done) {
                stats.warnings.append(QStringLiteral("edit_table_cells: ячейка (%1,%2) не найдена в таблице #%3").arg(row).arg(col).arg(tIdx));
            }
        }
    }

    // 2. Insert rows into any position of a table: [{table_index, before_row, rows: [[...]]}]
    const QJsonArray insertRowsArr = asArrayOrSingleObject(args.value("insert_table_rows"));
    if (!insertRowsArr.isEmpty()) {
        const QList<QDomElement> tbls = collectIndexedTables(body);
        for (const QJsonValue &iv : insertRowsArr) {
            const QJsonObject io = iv.toObject();
            const int tIdx = io.value("table_index").toInt(0);
            const int beforeRow = io.value("before_row").toInt(-1);
            const QJsonArray rows = io.value("rows").toArray();
            if (tIdx < 0 || tIdx >= tbls.size() || rows.isEmpty()) continue;

            QDomElement tbl = tbls[tIdx];
            QList<QDomElement> trList;
            for (QDomElement tr = tbl.firstChildElement(QStringLiteral("w:tr")); !tr.isNull(); tr = tr.nextSiblingElement(QStringLiteral("w:tr"))) {
                trList.append(tr);
            }
            if (trList.isEmpty()) continue;

            const QDomElement templateTr = (beforeRow > 0 && beforeRow < trList.size()) ? trList[beforeRow] : trList.last();
            const QDomElement anchorTr = (beforeRow >= 0 && beforeRow < trList.size()) ? trList[beforeRow] : QDomElement();

            QJsonArray normalizedRows = rows;
            if (!rows.isEmpty() && !rows.at(0).isArray() && !rows.at(0).isObject()) {
                normalizedRows = QJsonArray{QJsonValue(rows)};
            }
            for (const QJsonValue &rv : normalizedRows) {
                const QJsonArray cellVals = rv.toArray();
                QDomElement newTr = templateTr.cloneNode(true).toElement();
                prepareClonedTableRow(newTr);
                int c = 0;
                for (QDomElement tc = newTr.firstChildElement(QStringLiteral("w:tc")); !tc.isNull(); tc = tc.nextSiblingElement(QStringLiteral("w:tc")), ++c) {
                    const QString val = (c < cellVals.size()) ? cellVals.at(c).toVariant().toString() : QString();
                    setCellTextPreservingStyle(docDom, tc, val);
                }
                if (!anchorTr.isNull()) tbl.insertBefore(newTr, anchorTr);
                else tbl.appendChild(newTr);
                stats.tableRowsInserted++;
            }
        }
    }

    // 3. Delete rows from a table: [{table_index, rows: [2, 5]}]
    const QJsonArray delRowsArr = asArrayOrSingleObject(args.value("delete_table_rows"));
    if (!delRowsArr.isEmpty()) {
        const QList<QDomElement> tbls = collectIndexedTables(body);
        for (const QJsonValue &dv : delRowsArr) {
            const QJsonObject doObj = dv.toObject();
            const int tIdx = doObj.value("table_index").toInt(0);
            if (tIdx < 0 || tIdx >= tbls.size()) continue;
            QSet<int> toDelete;
            for (const QJsonValue &rv : doObj.value("rows").toArray()) toDelete.insert(rv.toInt(-1));
            QDomElement tbl = tbls[tIdx];
            QList<QDomElement> trList;
            for (QDomElement tr = tbl.firstChildElement(QStringLiteral("w:tr")); !tr.isNull(); tr = tr.nextSiblingElement(QStringLiteral("w:tr"))) {
                trList.append(tr);
            }
            int remaining = trList.size();
            for (int r = trList.size() - 1; r >= 0; --r) {
                if (toDelete.contains(r)) {
                    // Never leave a Word <w:tbl> with 0 rows (Word flags an empty <w:tbl> as corrupt XML)
                    if (remaining <= 1) {
                        stats.warnings.append(QStringLiteral("Таблица #%1: последняя оставшаяся строка сохранена (Word не допускает пустую таблицу без строк).").arg(tIdx));
                        break;
                    }
                    tbl.removeChild(trList[r]);
                    --remaining;
                    stats.tableRowsDeleted++;
                }
            }
        }
    }

    // 4. Replace an existing table in-place: [{table_index, caption?, headers?, header_rows?, rows, col_widths_pct?}]
    const QJsonArray replaceTables = asArrayOrSingleObject(args.value("replace_table"));
    if (!replaceTables.isEmpty() && renderBlocks) {
        const QList<QDomElement> tblSnap = collectIndexedTables(body);
        for (const QJsonValue &rv : replaceTables) {
            QJsonObject ro = rv.toObject();
            const int tIdx = ro.value("table_index").toInt(0);
            if (tIdx < 0 || tIdx >= tblSnap.size()) continue;
            ro.insert("type", QStringLiteral("table"));
            const QString frag = renderBlocks(QJsonArray{ro}, isLandscape);
            const QList<QDomNode> nodes = parseFragmentNodes(docDom, frag);
            QDomElement oldTbl = tblSnap[tIdx];
            QDomNode parent = oldTbl.parentNode();
            if (!parent.isNull() && !nodes.isEmpty()) {
                for (const QDomNode &nn : nodes) parent.insertBefore(nn, oldTbl);
                parent.removeChild(oldTbl);
                stats.tablesReplaced++;
            }
        }
    }

    // 5. Replace an entire section by heading match: [{heading_match, keep_heading?: true, new_heading?, blocks: [...]}]
    const QJsonArray replaceSections = !args.value("replace_section").isUndefined()
        ? asArrayOrSingleObject(args.value("replace_section"))
        : asArrayOrSingleObject(args.value("replace_sections"));
    if (!replaceSections.isEmpty() && renderBlocks) {
        for (const QJsonValue &sv : replaceSections) {
            const QJsonObject so = sv.toObject();
            QString headingMatch = so.value("heading_match").toString().trimmed();
            if (headingMatch.isEmpty()) headingMatch = so.value("heading").toString().trimmed();
            if (headingMatch.isEmpty()) headingMatch = so.value("section").toString().trimmed();
            if (headingMatch.isEmpty()) headingMatch = so.value("title").toString().trimmed();
            if (headingMatch.isEmpty()) continue;

            const QList<QDomElement> elems = directBodyElements(body);
            int startLevel = 1;
            const int startIdx = findHeadingElementIndex(elems, headingMatch, &startLevel, &hostStyles.styleIdToLevel);
            if (startIdx < 0) {
                stats.warnings.append(QStringLiteral("replace_section: заголовок «%1» не найден.").arg(headingMatch));
                continue;
            }
            const QSet<int> tocSet = findTocElementIndices(elems);
            int endIdx = elems.size();
            for (int i = startIdx + 1; i < elems.size(); ++i) {
                if (tocSet.contains(i) || elems[i].tagName() != QStringLiteral("w:p")) continue;
                const int lvl = detectHeadingLevel(elems[i], &hostStyles.styleIdToLevel);
                if (lvl > 0 && lvl <= startLevel) {
                    endIdx = i;
                    break;
                }
            }

            const bool keepHeading = so.value("keep_heading").toBool(true);
            const QString newHeading = so.value("new_heading").toString().trimmed();
            if (keepHeading && !newHeading.isEmpty()) {
                // Update heading text in place preserving its style!
                const QDomNodeList tNodes = elems[startIdx].elementsByTagName(QStringLiteral("w:t"));
                if (tNodes.count() > 0) {
                    QDomElement t0 = tNodes.at(0).toElement();
                    t0.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                    while (t0.hasChildNodes()) t0.removeChild(t0.firstChild());
                    t0.appendChild(docDom.createTextNode(newHeading));
                    for (int k = 1; k < tNodes.count(); ++k) {
                        QDomElement ex = tNodes.at(k).toElement();
                        while (ex.hasChildNodes()) ex.removeChild(ex.firstChild());
                    }
                }
            }

            const int removeFrom = keepHeading ? (startIdx + 1) : startIdx;
            QDomNode insertBeforeNode = (endIdx < elems.size())
                ? static_cast<QDomNode>(elems[endIdx])
                : static_cast<QDomNode>(body.firstChildElement(QStringLiteral("w:sectPr")));

            // Preserve any mid-document paragraph-level <w:sectPr> (e.g. A3 landscape break) before removing elements!
            QDomElement preservedSectPr;
            for (int i = removeFrom; i < endIdx; ++i) {
                if (elems[i].tagName() == QStringLiteral("w:p")) {
                    const QDomElement sp = elems[i].firstChildElement(QStringLiteral("w:pPr")).firstChildElement(QStringLiteral("w:sectPr"));
                    if (!sp.isNull()) preservedSectPr = sp.cloneNode(true).toElement();
                }
                body.removeChild(elems[i]);
            }

            const QString frag = renderBlocks(extractBlocksFlexible(so), isLandscape);
            const QList<QDomNode> fragNodes = parseFragmentNodes(docDom, frag);
            remapInsertedHeadingStyles(fragNodes, hostStyles);
            for (const QDomNode &nn : fragNodes) {
                if (!insertBeforeNode.isNull()) body.insertBefore(nn, insertBeforeNode);
                else body.appendChild(nn);
            }
            if (!preservedSectPr.isNull()) {
                QDomElement spPara = docDom.createElement(QStringLiteral("w:p"));
                QDomElement spPPr = docDom.createElement(QStringLiteral("w:pPr"));
                spPPr.appendChild(preservedSectPr);
                spPara.appendChild(spPPr);
                if (!insertBeforeNode.isNull()) body.insertBefore(spPara, insertBeforeNode);
                else body.appendChild(spPara);
            }
            stats.sectionsReplaced++;
        }
    }

    // 6. Insert structured blocks at a specific position:
    //    [{position: "after_heading"|"before_heading"|"after_index"|"before_index", heading_match?, element_index?, blocks: [...]}]
    const QJsonArray insertAtArr = asArrayOrSingleObject(args.value("insert_blocks_at"));
    if (!insertAtArr.isEmpty() && renderBlocks) {
        for (const QJsonValue &iv : insertAtArr) {
            const QJsonObject io = iv.toObject();
            const QString pos = io.value("position").toString(QStringLiteral("after_heading")).trimmed().toLower();
            const QList<QDomElement> elems = directBodyElements(body);

            int targetIdx = -1;
            if (pos == QStringLiteral("after_index") || pos == QStringLiteral("before_index")) {
                targetIdx = io.value("element_index").toInt(-1);
                if (targetIdx < 0 || targetIdx >= elems.size()) {
                    stats.warnings.append(QStringLiteral("insert_blocks_at: element_index=%1 вне диапазона (0..%2)").arg(targetIdx).arg(elems.size() - 1));
                    continue;
                }
            } else {
                QString hm = io.value("heading_match").toString().trimmed();
                if (hm.isEmpty()) hm = io.value("heading").toString().trimmed();
                if (hm.isEmpty()) hm = io.value("section").toString().trimmed();
                targetIdx = findHeadingElementIndex(elems, hm, nullptr, &hostStyles.styleIdToLevel);
                if (targetIdx < 0) {
                    stats.warnings.append(QStringLiteral("insert_blocks_at: заголовок «%1» не найден.").arg(hm));
                    continue;
                }
            }

            QDomNode anchor;
            if (pos.startsWith(QStringLiteral("before"))) {
                anchor = elems[targetIdx];
            } else {
                anchor = (targetIdx + 1 < elems.size())
                    ? static_cast<QDomNode>(elems[targetIdx + 1])
                    : static_cast<QDomNode>(body.firstChildElement(QStringLiteral("w:sectPr")));
            }

            const QString frag = renderBlocks(extractBlocksFlexible(io), isLandscape);
            const QList<QDomNode> nodes = parseFragmentNodes(docDom, frag);
            remapInsertedHeadingStyles(nodes, hostStyles);
            for (const QDomNode &nn : nodes) {
                if (!anchor.isNull()) body.insertBefore(nn, anchor);
                else body.appendChild(nn);
            }
            if (!nodes.isEmpty()) stats.insertionsApplied++;
        }
    }

    // 7. Delete specific body elements or a whole heading section:
    //    {indices?: [3, 4], heading_section?: "3.2", matching_text?: ["черновик"]}
    const QJsonObject delObj = args.value("delete_elements").toObject();
    if (!delObj.isEmpty()) {
        const QList<QDomElement> elems = directBodyElements(body);
        QSet<int> toDel;
        for (const QJsonValue &iv : delObj.value("indices").toArray()) {
            const int idx = iv.toInt(-1);
            if (idx >= 0 && idx < elems.size()) toDel.insert(idx);
        }
        if (delObj.contains("start") || delObj.contains("end")) {
            const int s = delObj.value("start").toInt(delObj.value("end").toInt(-1));
            const int e = delObj.value("end").toInt(s);
            if (s >= 0 && e >= s) {
                for (int idx = s; idx <= e && idx < elems.size(); ++idx) toDel.insert(idx);
            }
        }
        const QString delSec = delObj.value("heading_section").toString().trimmed();
        if (!delSec.isEmpty()) {
            int lvl = 1;
            const int i = findHeadingElementIndex(elems, delSec, &lvl, &hostStyles.styleIdToLevel);
            if (i >= 0) {
                toDel.insert(i);
                const QSet<int> tocSet = findTocElementIndices(elems);
                for (int j = i + 1; j < elems.size(); ++j) {
                    if (!tocSet.contains(j) && elems[j].tagName() == QStringLiteral("w:p")) {
                        const int jLvl = detectHeadingLevel(elems[j], &hostStyles.styleIdToLevel);
                        if (jLvl > 0 && jLvl <= lvl) break;
                    }
                    toDel.insert(j);
                }
            }
        }
        for (const QJsonValue &mv : delObj.value("matching_text").toArray()) {
            const QString needle = mv.toString().trimmed();
            if (needle.isEmpty()) continue;
            for (int i = 0; i < elems.size(); ++i) {
                if (elems[i].tagName() == QStringLiteral("w:p") &&
                    extractElemText(elems[i]).contains(needle, Qt::CaseInsensitive)) {
                    toDel.insert(i);
                }
            }
        }
        QList<int> sorted = toDel.values();
        std::sort(sorted.begin(), sorted.end(), std::greater<int>());
        for (int idx : sorted) {
            if (elems[idx].tagName() == QStringLiteral("w:p")) {
                const QDomElement sp = elems[idx].firstChildElement(QStringLiteral("w:pPr")).firstChildElement(QStringLiteral("w:sectPr"));
                if (!sp.isNull()) {
                    // Keep the section break intact as an empty paragraph instead of destroying page orientation/footers
                    QDomElement spPara = docDom.createElement(QStringLiteral("w:p"));
                    QDomElement spPPr = docDom.createElement(QStringLiteral("w:pPr"));
                    spPPr.appendChild(sp.cloneNode(true));
                    spPara.appendChild(spPPr);
                    body.insertBefore(spPara, elems[idx]);
                }
            }
            body.removeChild(elems[idx]);
            stats.elementsDeleted++;
        }
    }

    // 8. Custom Properties (DOCPROPERTY) & <w:sdt> Content Controls
    const QJsonObject docProps = args.value("doc_properties").toObject();
    if (!docProps.isEmpty()) {
        stats.docPropertiesUpdated = applyDocPropertiesToWorkDir(workDir, docDom, docProps);
    }

    // 9. Tracked Changes replacements (optional tracked_replacements object)
    const QJsonObject trackedReps = args.value("tracked_replacements").toObject();
    if (!trackedReps.isEmpty()) {
        AiOoxmlIdAllocator idAlloc;
        idAlloc.scanWorkDir(workDir);
        idAlloc.scanDom(docDom, QStringLiteral("word/document.xml"));
        int nextRevId = static_cast<int>(idAlloc.nextRevisionId());
        const QString author = args.value("author").toString(QStringLiteral("ИИ-Инженер"));
        stats.trackedChangesApplied += applyTrackedReplacementsToDom(docDom, trackedReps, author, nextRevId);
        if (stats.trackedChangesApplied > 0) enableTrackRevisionsInSettings(workDir);
    }

    // 10. Real Word Comments (word/comments.xml)
    const QJsonArray commentsArr = asArrayOrSingleObject(args.value("comments"));
    if (!commentsArr.isEmpty()) {
        const QString author = args.value("author").toString(QStringLiteral("ИИ-Инженер"));
        stats.commentsAdded = applyCommentsToWorkDir(workDir, docDom, commentsArr, author, stats.warnings);
    }

    // 11. Universal in-place table formatting: format_table: [{table_index, borders?, border_style?, border_color?, border_size_pt?, header_fill?, header_text_color?, stripe_fill?, font_name?, font_size_pt?, color?, align?, cell_padding_mm?}]
    const QJsonArray fmtTables = asArrayOrSingleObject(args.value(QStringLiteral("format_table")));
    if (!fmtTables.isEmpty()) {
        const QList<QDomElement> tbls = collectIndexedTables(body);
        for (const QJsonValue &tv : fmtTables) {
            const QJsonObject to = tv.toObject();
            const int tIdx = to.value(QStringLiteral("table_index")).toInt(0);
            if (tIdx < 0 || tIdx >= tbls.size()) {
                stats.warnings.append(QStringLiteral("format_table: table_index=%1 вне диапазона (0..%2)").arg(tIdx).arg(tbls.size() - 1));
                continue;
            }
            QDomElement tbl = tbls[tIdx];
            QDomElement tblPr = ensureFirstChildElement(docDom, tbl, QStringLiteral("w:tblPr"));
            bool tblChanged = false;

            if (to.contains(QStringLiteral("align"))) {
                upsertOrderedChild(docDom, tblPr, QStringLiteral("w:jc"), kTblPrOrder())
                    .setAttribute(QStringLiteral("w:val"), normParaAlign(to.value(QStringLiteral("align")).toString()));
                tblChanged = true;
            }
            if (to.contains(QStringLiteral("borders")) || to.contains(QStringLiteral("border_style")) ||
                to.contains(QStringLiteral("border_color")) || to.contains(QStringLiteral("border_size_pt"))) {
                QJsonValue bVal = to.value(QStringLiteral("borders"));
                if (bVal.isUndefined() || bVal.isNull()) {
                    bVal = QJsonObject{
                        {QStringLiteral("style"), to.value(QStringLiteral("border_style")).toString(QStringLiteral("single"))},
                        {QStringLiteral("color"), to.value(QStringLiteral("border_color")).toString(QStringLiteral("000000"))},
                        {QStringLiteral("size_pt"), to.contains(QStringLiteral("border_size_pt")) ? to.value(QStringLiteral("border_size_pt")).toDouble(0.75) : 0.75},
                        {QStringLiteral("sides"), QStringLiteral("all")}
                    };
                }
                if (applyBordersToParent(docDom, tblPr, QStringLiteral("w:tblBorders"), bVal, kTblPrOrder(), true)) {
                    tblChanged = true;
                }
            }
            if (to.contains(QStringLiteral("cell_padding_mm"))) {
                const int padTw = qMax(0, mmToDxa(to.value(QStringLiteral("cell_padding_mm")).toDouble(1.5)));
                QDomElement mar = upsertOrderedChild(docDom, tblPr, QStringLiteral("w:tblCellMar"), kTblPrOrder());
                while (mar.hasChildNodes()) mar.removeChild(mar.firstChild());
                for (const QString &side : {QStringLiteral("w:top"), QStringLiteral("w:left"), QStringLiteral("w:bottom"), QStringLiteral("w:right")}) {
                    QDomElement s = docDom.createElement(side);
                    s.setAttribute(QStringLiteral("w:w"), QString::number(padTw));
                    s.setAttribute(QStringLiteral("w:type"), QStringLiteral("dxa"));
                    mar.appendChild(s);
                }
                tblChanged = true;
            }

            const QString hdrFill = normColorHex(to.value(QStringLiteral("header_fill")).toString(), false);
            const QString hdrTextCol = normColorHex(to.value(QStringLiteral("header_text_color")).toString(), false);
            const QString stripeFill = normColorHex(to.value(QStringLiteral("stripe_fill")).toString(), false);
            QJsonObject cellRunPatch;
            for (const char *rk : {"font_name", "font", "font_size_pt", "color", "text_color", "bold", "italic", "underline"}) {
                const QString k = QLatin1String(rk);
                if (to.contains(k)) cellRunPatch.insert(k, to.value(k));
            }

            if (!hdrFill.isEmpty() || !hdrTextCol.isEmpty() || !stripeFill.isEmpty() || !cellRunPatch.isEmpty()) {
                int rIdx = 0;
                for (QDomElement tr = tbl.firstChildElement(QStringLiteral("w:tr")); !tr.isNull(); tr = tr.nextSiblingElement(QStringLiteral("w:tr")), ++rIdx) {
                    const bool isHdr = (rIdx == 0) || !tr.firstChildElement(QStringLiteral("w:trPr")).firstChildElement(QStringLiteral("w:tblHeader")).isNull();
                    const bool isStripe = !isHdr && !stripeFill.isEmpty() && ((rIdx - 1) % 2 == 1);
                    const QString rowFill = isHdr ? hdrFill : (isStripe ? stripeFill : QString());
                    for (QDomElement tc = tr.firstChildElement(QStringLiteral("w:tc")); !tc.isNull(); tc = tc.nextSiblingElement(QStringLiteral("w:tc"))) {
                        if (!rowFill.isEmpty() && rowFill != QStringLiteral("auto")) {
                            QDomElement tcPr = ensureFirstChildElement(docDom, tc, QStringLiteral("w:tcPr"));
                            QDomElement shd = upsertOrderedChild(docDom, tcPr, QStringLiteral("w:shd"), kTcPrOrder());
                            shd.setAttribute(QStringLiteral("w:val"), QStringLiteral("clear"));
                            shd.setAttribute(QStringLiteral("w:color"), QStringLiteral("auto"));
                            shd.setAttribute(QStringLiteral("w:fill"), rowFill);
                            tblChanged = true;
                        }
                        if (!cellRunPatch.isEmpty() || (isHdr && !hdrTextCol.isEmpty())) {
                            QJsonObject rp = cellRunPatch;
                            if (isHdr && !hdrTextCol.isEmpty()) rp.insert(QStringLiteral("color"), hdrTextCol);
                            const QDomNodeList crs = tc.elementsByTagName(QStringLiteral("w:r"));
                            for (int ri = 0; ri < crs.count(); ++ri) {
                                QDomElement cr = crs.at(ri).toElement();
                                if (applyRunStylePatchToRun(docDom, cr, rp)) tblChanged = true;
                            }
                        }
                    }
                }
            }
            if (tblChanged) stats.tablesFormatted++;
        }
    }

    // 12. Universal in-place text/run formatting: format_text: [{match?, regex?, case_sensitive?, occurrence?, element_index?, element_indices?, paragraph_match?, table_index?, row?, col?, scope?, font_name?, font_size_pt?, bold?, italic?, underline?, strike?, all_caps?, small_caps?, color?, highlight?, shading?, vert_align?, clear_formatting?}]
    const QJsonArray fmtTextArr = asArrayOrSingleObject(args.value(QStringLiteral("format_text")));
    if (!fmtTextArr.isEmpty()) {
        for (const QJsonValue &rv : fmtTextArr) {
            const QJsonObject ro = rv.toObject();
            const QString scope = ro.value(QStringLiteral("scope")).toString(QStringLiteral("body")).trimmed().toLower();
            int ruleHits = 0;
            if (scope != QStringLiteral("headers_footers")) {
                QList<QDomElement> targets = collectTargetParagraphsForRule(body, docDom, ro, true);
                for (QDomElement &p : targets) {
                    ruleHits += formatTextInParagraph(docDom, p, ro, stats.warnings);
                }
            }
            if (scope == QStringLiteral("headers_footers") || scope == QStringLiteral("all")) {
                QDir wDir(workDir + QStringLiteral("/word"));
                for (const QString &hf : wDir.entryList(QStringList{QStringLiteral("header*.xml"), QStringLiteral("footer*.xml")}, QDir::Files)) {
                    const QString fullHf = wDir.filePath(hf);
                    QDomDocument hdom;
                    QFile f(fullHf);
                    if (!f.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContentPreserveSpaces(hdom, &f)) continue;
                    f.close();
                    int hfHits = 0;
                    QList<QDomElement> hTargets = collectTargetParagraphsForRule(QDomElement(), hdom, ro, false);
                    for (QDomElement &p : hTargets) {
                        hfHits += formatTextInParagraph(hdom, p, ro, stats.warnings);
                    }
                    if (hfHits > 0 && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        f.write(hdom.toByteArray(-1));
                        f.close();
                    }
                    ruleHits += hfHits;
                }
            }
            if (ruleHits == 0) {
                const QString m = ro.value(QStringLiteral("match")).toString().trimmed();
                stats.warnings.append(QStringLiteral("format_text: совпадений не найдено%1.")
                                          .arg(m.isEmpty() ? QString() : QStringLiteral(" для «%1»").arg(m.left(60))));
            }
            stats.textRunsFormatted += ruleHits;
        }
    }

    // 13. Universal in-place paragraph formatting: format_paragraphs: [{element_index?, element_indices?, paragraph_match?, table_index?, row?, col?, apply_all?, align?, style?, line_spacing?, space_before_pt?, space_after_pt?, indent_left_mm?, indent_right_mm?, indent_first_line_mm?, hanging_indent_mm?, shading?, border?, keep_next?, keep_lines?, page_break_before?, font_name?, font_size_pt?, bold?, italic?, underline?, color?, highlight?}]
    const QJsonArray fmtParasArr = asArrayOrSingleObject(args.value(QStringLiteral("format_paragraphs")));
    if (!fmtParasArr.isEmpty()) {
        for (const QJsonValue &pv : fmtParasArr) {
            const QJsonObject po = pv.toObject();
            const bool hasTarget = po.contains(QStringLiteral("element_index")) || po.contains(QStringLiteral("element_indices")) ||
                                   po.contains(QStringLiteral("table_index")) || !po.value(QStringLiteral("paragraph_match")).toString().trimmed().isEmpty() ||
                                   po.value(QStringLiteral("apply_all")).toBool(false);
            if (!hasTarget) {
                stats.warnings.append(QStringLiteral("format_paragraphs: не указан целевой элемент (element_index / paragraph_match / table_index / apply_all=true)."));
                continue;
            }
            QList<QDomElement> targets = collectTargetParagraphsForRule(body, docDom, po, true);
            for (QDomElement &p : targets) {
                if (applyParagraphStylePatch(docDom, p, po, hostStyles)) {
                    stats.paragraphsFormatted++;
                }
            }
        }
    }

    // 14. Universal page_setup & headers_footers on existing document
    const QJsonObject pageSetup = args.value(QStringLiteral("page_setup")).toObject();
    if (!pageSetup.isEmpty()) {
        QList<QDomElement> sectPrs;
        const QDomNodeList spList = body.elementsByTagName(QStringLiteral("w:sectPr"));
        for (int i = 0; i < spList.count(); ++i) sectPrs.append(spList.at(i).toElement());
        if (!sectPrs.isEmpty()) {
            const int sIdx = pageSetup.contains(QStringLiteral("section_index"))
                ? qBound(0, pageSetup.value(QStringLiteral("section_index")).toInt(sectPrs.size() - 1), sectPrs.size() - 1)
                : (sectPrs.size() - 1);
            QDomElement sp = sectPrs[sIdx];
            bool changed = false;

            if (pageSetup.contains(QStringLiteral("paper_size")) || pageSetup.contains(QStringLiteral("orientation"))) {
                QDomElement pgSz = upsertOrderedChild(docDom, sp, QStringLiteral("w:pgSz"), kSectPrOrder());
                int w = pgSz.attribute(QStringLiteral("w:w")).toInt();
                int h = pgSz.attribute(QStringLiteral("w:h")).toInt();
                if (w <= 0 || h <= 0) { w = 11906; h = 16838; }
                bool land = (pgSz.attribute(QStringLiteral("w:orient")).compare(QStringLiteral("landscape"), Qt::CaseInsensitive) == 0) || (w > h);
                int pW = qMin(w, h), pH = qMax(w, h);
                const QString ps = pageSetup.value(QStringLiteral("paper_size")).toString().trimmed().toUpper();
                if (ps == QStringLiteral("A4")) { pW = 11906; pH = 16838; }
                else if (ps == QStringLiteral("A3")) { pW = 16838; pH = 23811; }
                else if (ps == QStringLiteral("A5")) { pW = 8391; pH = 11906; }
                else if (ps == QStringLiteral("LETTER")) { pW = 12240; pH = 15840; }
                else if (ps == QStringLiteral("LEGAL")) { pW = 12240; pH = 20160; }
                const QString ori = pageSetup.value(QStringLiteral("orientation")).toString().trimmed().toLower();
                if (ori == QStringLiteral("landscape") || ori == QStringLiteral("album")) land = true;
                else if (ori == QStringLiteral("portrait") || ori == QStringLiteral("book")) land = false;
                pgSz.setAttribute(QStringLiteral("w:w"), QString::number(land ? pH : pW));
                pgSz.setAttribute(QStringLiteral("w:h"), QString::number(land ? pW : pH));
                if (land) pgSz.setAttribute(QStringLiteral("w:orient"), QStringLiteral("landscape"));
                else pgSz.removeAttribute(QStringLiteral("w:orient"));
                changed = true;
            }
            if (pageSetup.contains(QStringLiteral("margins_mm"))) {
                QDomElement pgMar = upsertOrderedChild(docDom, sp, QStringLiteral("w:pgMar"), kSectPrOrder());
                const QJsonValue mv = pageSetup.value(QStringLiteral("margins_mm"));
                if (mv.isObject()) {
                    const QJsonObject mo = mv.toObject();
                    if (mo.contains(QStringLiteral("top"))) pgMar.setAttribute(QStringLiteral("w:top"), QString::number(qMax(0, mmToDxa(mo.value(QStringLiteral("top")).toDouble(15.0)))));
                    if (mo.contains(QStringLiteral("bottom"))) pgMar.setAttribute(QStringLiteral("w:bottom"), QString::number(qMax(0, mmToDxa(mo.value(QStringLiteral("bottom")).toDouble(15.0)))));
                    if (mo.contains(QStringLiteral("left"))) pgMar.setAttribute(QStringLiteral("w:left"), QString::number(qMax(0, mmToDxa(mo.value(QStringLiteral("left")).toDouble(20.0)))));
                    if (mo.contains(QStringLiteral("right"))) pgMar.setAttribute(QStringLiteral("w:right"), QString::number(qMax(0, mmToDxa(mo.value(QStringLiteral("right")).toDouble(10.0)))));
                } else if (mv.isDouble()) {
                    const QString tw = QString::number(qMax(0, mmToDxa(mv.toDouble(15.0))));
                    pgMar.setAttribute(QStringLiteral("w:top"), tw);
                    pgMar.setAttribute(QStringLiteral("w:bottom"), tw);
                    pgMar.setAttribute(QStringLiteral("w:left"), tw);
                    pgMar.setAttribute(QStringLiteral("w:right"), tw);
                }
                changed = true;
            }
            if (pageSetup.contains(QStringLiteral("columns"))) {
                const int cols = qBound(1, pageSetup.value(QStringLiteral("columns")).toInt(1), 3);
                QDomElement cEl = upsertOrderedChild(docDom, sp, QStringLiteral("w:cols"), kSectPrOrder());
                cEl.setAttribute(QStringLiteral("w:num"), QString::number(cols));
                cEl.setAttribute(QStringLiteral("w:space"), QStringLiteral("425"));
                changed = true;
            }
            if (changed) stats.pageSetupUpdated++;
        }
    }

    const QJsonObject hfCfg = args.value(QStringLiteral("headers_footers")).toObject();
    if (!hfCfg.isEmpty()) {
        QDomElement sp = body.firstChildElement(QStringLiteral("w:sectPr"));
        if (sp.isNull()) {
            sp = docDom.createElement(QStringLiteral("w:sectPr"));
            body.appendChild(sp);
        }
        const QString hfFont = hfCfg.value(QStringLiteral("font_name")).toString(QStringLiteral("Times New Roman")).trimmed();
        const int hfHalfPt = hfCfg.contains(QStringLiteral("font_size_pt"))
            ? qBound(12, qRound(hfCfg.value(QStringLiteral("font_size_pt")).toDouble(9.0) * 2.0), 48)
            : 18;
        const QString hfColor = normColorHex(hfCfg.value(QStringLiteral("color")).toString(QStringLiteral("595959")), false);

        auto upsertTypedSectionRef = [&](const QString &tagName, const QString &typeVal, const QString &rId) {
            QDomElement found;
            for (QDomElement el = sp.firstChildElement(tagName); !el.isNull(); el = el.nextSiblingElement(tagName)) {
                if (el.attribute(QStringLiteral("w:type")).compare(typeVal, Qt::CaseInsensitive) == 0) {
                    found = el;
                    break;
                }
            }
            if (!found.isNull()) {
                found.setAttribute(QStringLiteral("r:id"), rId);
                return;
            }
            QDomElement ref = docDom.createElement(tagName);
            ref.setAttribute(QStringLiteral("w:type"), typeVal);
            ref.setAttribute(QStringLiteral("r:id"), rId);
            const int targetIdx = orderIndexOf(kSectPrOrder(), tagName);
            for (QDomElement ch = sp.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (orderIndexOf(kSectPrOrder(), ch.tagName()) > targetIdx) {
                    sp.insertBefore(ref, ch);
                    return;
                }
            }
            sp.appendChild(ref);
        };

        if (hfCfg.contains(QStringLiteral("header_text"))) {
            const QString hText = hfCfg.value(QStringLiteral("header_text")).toString();
            const QString hAlign = hfCfg.value(QStringLiteral("header_align")).toString(QStringLiteral("right"));
            const QByteArray bytes = buildHeaderOrFooterXmlPart(true, hText, false, hAlign, hfFont, hfHalfPt, hfColor);
            const QString relName = QStringLiteral("header_ai.xml");
            QFile hf(workDir + QStringLiteral("/word/") + relName);
            if (hf.open(QIODevice::WriteOnly | QIODevice::Truncate)) hf.write(bytes);
            const QString rId = ensureRelationship(workDir + QStringLiteral("/word/_rels/document.xml.rels"),
                                                   QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/header"),
                                                   relName);
            ensureContentTypeOverride(workDir, QStringLiteral("/word/") + relName,
                                      QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml"));
            upsertTypedSectionRef(QStringLiteral("w:headerReference"), QStringLiteral("default"), rId);
            stats.pageSetupUpdated++;
        }
        if (hfCfg.contains(QStringLiteral("footer_text")) || hfCfg.value(QStringLiteral("page_numbers")).toBool(false)) {
            const QString fText = hfCfg.value(QStringLiteral("footer_text")).toString();
            const bool pNums = hfCfg.value(QStringLiteral("page_numbers")).toBool(false);
            const QString fAlign = hfCfg.value(QStringLiteral("footer_align")).toString(QStringLiteral("center"));
            const QByteArray bytes = buildHeaderOrFooterXmlPart(false, fText, pNums, fAlign, hfFont, hfHalfPt, hfColor);
            const QString relName = QStringLiteral("footer_ai.xml");
            QFile ff(workDir + QStringLiteral("/word/") + relName);
            if (ff.open(QIODevice::WriteOnly | QIODevice::Truncate)) ff.write(bytes);
            const QString rId = ensureRelationship(workDir + QStringLiteral("/word/_rels/document.xml.rels"),
                                                   QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer"),
                                                   relName);
            ensureContentTypeOverride(workDir, QStringLiteral("/word/") + relName,
                                      QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml"));
            upsertTypedSectionRef(QStringLiteral("w:footerReference"), QStringLiteral("default"), rId);
            stats.pageSetupUpdated++;
        }
    }

    // 14. S2-05: Structural table column/merge/split operations via AiWordStructureEditor (with validateTableGrid)
    auto applyStructuralTableOps = [&](const QString &argKey, AiWordStructureOp::Kind kind) {
        const QJsonArray ops = asArrayOrSingleObject(args.value(argKey));
        if (ops.isEmpty()) return;
        const QList<QDomElement> tbls = collectIndexedTables(body);
        for (const QJsonValue &ov : ops) {
            const QJsonObject o = ov.toObject();
            const int tIdx = o.value(QStringLiteral("table_index")).toInt(0);
            if (tIdx < 0 || tIdx >= tbls.size()) {
                stats.warnings.append(QStringLiteral("%1: table_index=%2 вне диапазона (0..%3).")
                                          .arg(argKey).arg(tIdx).arg(tbls.size() - 1));
                continue;
            }
            AiWordStructureOp sop;
            sop.kind = kind;
            if (kind == AiWordStructureOp::Kind::InsertTableColumn) {
                sop.colIndex = o.contains(QStringLiteral("before_col"))
                    ? o.value(QStringLiteral("before_col")).toInt(-1)
                    : o.value(QStringLiteral("col_index")).toInt(-1);
                sop.insertBefore = o.value(QStringLiteral("insert_before")).toBool(true);
                if (o.contains(QStringLiteral("width_dxa"))) {
                    sop.newColWidthDxa = o.value(QStringLiteral("width_dxa")).toInt(2000);
                } else if (o.contains(QStringLiteral("width_mm"))) {
                    sop.newColWidthDxa = qMax(240, mmToDxa(o.value(QStringLiteral("width_mm")).toDouble(35.0)));
                }
                const QJsonArray cellsArr = o.value(QStringLiteral("cells")).isArray()
                    ? o.value(QStringLiteral("cells")).toArray()
                    : o.value(QStringLiteral("values")).toArray();
                for (const QJsonValue &cv : cellsArr) sop.rowTexts.append(cv.toVariant().toString());
            } else if (kind == AiWordStructureOp::Kind::DeleteTableColumn) {
                sop.colIndex = o.value(QStringLiteral("col_index")).toInt(-1);
            } else if (kind == AiWordStructureOp::Kind::SetColumnWidths) {
                if (o.value(QStringLiteral("widths_dxa")).isArray()) {
                    for (const QJsonValue &wv : o.value(QStringLiteral("widths_dxa")).toArray()) {
                        sop.colWidthsDxa.append(wv.toInt(0));
                    }
                } else if (o.value(QStringLiteral("widths_mm")).isArray()) {
                    for (const QJsonValue &wv : o.value(QStringLiteral("widths_mm")).toArray()) {
                        sop.colWidthsDxa.append(qMax(120, mmToDxa(wv.toDouble(25.0))));
                    }
                }
            } else if (kind == AiWordStructureOp::Kind::MergeCells) {
                sop.rowIndex = o.value(QStringLiteral("start_row")).toInt(o.value(QStringLiteral("row")).toInt(-1));
                sop.colIndex = o.value(QStringLiteral("start_col")).toInt(o.value(QStringLiteral("col")).toInt(-1));
                sop.endRowIndex = o.value(QStringLiteral("end_row")).toInt(sop.rowIndex);
                sop.endColIndex = o.value(QStringLiteral("end_col")).toInt(sop.colIndex);
            } else if (kind == AiWordStructureOp::Kind::SplitCell) {
                sop.rowIndex = o.value(QStringLiteral("row")).toInt(-1);
                sop.colIndex = o.value(QStringLiteral("col")).toInt(-1);
            }

            QDomElement tblEl = tbls[tIdx];
            QString gridErr;
            if (AiWordStructureEditor::applyTableOpToDom(docDom, tblEl, sop, &gridErr)) {
                stats.tablesFormatted++;
            } else {
                stats.warnings.append(QStringLiteral("%1 (table #%2): %3").arg(argKey).arg(tIdx).arg(gridErr));
            }
        }
    };
    applyStructuralTableOps(QStringLiteral("insert_table_column"), AiWordStructureOp::Kind::InsertTableColumn);
    applyStructuralTableOps(QStringLiteral("delete_table_column"), AiWordStructureOp::Kind::DeleteTableColumn);
    applyStructuralTableOps(QStringLiteral("resize_table_columns"), AiWordStructureOp::Kind::SetColumnWidths);
    applyStructuralTableOps(QStringLiteral("merge_table_cells"), AiWordStructureOp::Kind::MergeCells);
    applyStructuralTableOps(QStringLiteral("split_table_cell"), AiWordStructureOp::Kind::SplitCell);

    // Helper: resolve positional insertion anchor in <w:body> (returns element to insertBefore, or sectPr/null for end)
    auto resolveInsertionAnchor = [&](const QJsonObject &spec) -> QDomElement {
        const QString pos = spec.value(QStringLiteral("position")).toString(QStringLiteral("end")).trimmed().toLower();
        const QList<QDomElement> elems = directBodyElements(body);
        QDomElement sectPr = body.firstChildElement(QStringLiteral("w:sectPr"));
        if (pos == QLatin1String("after_heading") || pos == QLatin1String("before_heading")) {
            const QString hm = spec.value(QStringLiteral("heading_match")).toString().trimmed();
            if (!hm.isEmpty()) {
                const int idx = findHeadingElementIndex(elems, hm, nullptr, &hostStyles.styleIdToLevel);
                if (idx >= 0) {
                    if (pos == QLatin1String("before_heading")) return elems.at(idx);
                    return (idx + 1 < elems.size()) ? elems.at(idx + 1) : sectPr;
                }
            }
        } else if (pos == QLatin1String("after_index") || pos == QLatin1String("before_index")) {
            const int idx = spec.value(QStringLiteral("element_index")).toInt(-1);
            if (idx >= 0 && idx < elems.size()) {
                if (pos == QLatin1String("before_index")) return elems.at(idx);
                return (idx + 1 < elems.size()) ? elems.at(idx + 1) : sectPr;
            }
        }
        return sectPr;
    };

    // 15. S2-05: Image insertion (insert_image) and replacement (replace_image) in existing .docx
    auto registerImageInPackage = [&](const QString &imagePath,
                                      double reqWidthMm,
                                      double reqHeightMm,
                                      QString &rIdOut,
                                      qint64 &cxEmuOut,
                                      qint64 &cyEmuOut,
                                      QString &mediaFileOut,
                                      QString &errOut) -> bool {
        if (imagePath.trimmed().isEmpty() || !QFileInfo::exists(imagePath)) {
            errOut = QStringLiteral("Файл изображения не найден: %1").arg(imagePath);
            return false;
        }
        QImage img(imagePath);
        if (img.isNull() || img.width() <= 0 || img.height() <= 0) {
            errOut = QStringLiteral("Не удалось декодировать изображение: %1").arg(imagePath);
            return false;
        }
        QString ext = QFileInfo(imagePath).suffix().trimmed().toLower();
        QString contentType = QStringLiteral("image/png");
        QByteArray imgBytes;
        if (ext == QLatin1String("jpg") || ext == QLatin1String("jpeg")) {
            ext = QStringLiteral("jpeg");
            contentType = QStringLiteral("image/jpeg");
            QFile f(imagePath);
            if (f.open(QIODevice::ReadOnly)) imgBytes = f.readAll();
        } else {
            ext = QStringLiteral("png");
            contentType = QStringLiteral("image/png");
            QFile f(imagePath);
            if (QFileInfo(imagePath).suffix().compare(QStringLiteral("png"), Qt::CaseInsensitive) == 0 && f.open(QIODevice::ReadOnly)) {
                imgBytes = f.readAll();
            } else {
                QBuffer buf(&imgBytes);
                buf.open(QIODevice::WriteOnly);
                img.save(&buf, "PNG");
            }
        }
        if (imgBytes.isEmpty()) {
            errOut = QStringLiteral("Пустой файл изображения: %1").arg(imagePath);
            return false;
        }

        const QString mediaDir = workDir + QStringLiteral("/word/media");
        QDir().mkpath(mediaDir);
        int seq = 1;
        QString relTarget;
        do {
            relTarget = QStringLiteral("media/image_ai_%1.%2").arg(seq++).arg(ext);
        } while (QFileInfo::exists(workDir + QStringLiteral("/word/") + relTarget));

        QFile outF(workDir + QStringLiteral("/word/") + relTarget);
        if (!outF.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            errOut = QStringLiteral("Не удалось записать изображение в пакет: %1").arg(relTarget);
            return false;
        }
        outF.write(imgBytes);
        outF.close();

        ensureContentTypeDefault(workDir, ext, contentType);
        rIdOut = ensureRelationship(workDir + QStringLiteral("/word/_rels/document.xml.rels"),
                                    QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/image"),
                                    relTarget);
        mediaFileOut = relTarget;

        const double maxW = isLandscape ? 240.0 : 155.0;
        const double aspect = static_cast<double>(img.height()) / static_cast<double>(qMax(1, img.width()));
        double wMm = reqWidthMm > 0.0 ? qMin(reqWidthMm, maxW) : qMin(maxW, qMax(40.0, img.width() * 25.4 / 96.0));
        double hMm = reqHeightMm > 0.0 ? reqHeightMm : (wMm * aspect);
        if (hMm > 220.0) {
            const double scale = 220.0 / hMm;
            hMm = 220.0;
            wMm *= scale;
        }
        cxEmuOut = qMax<qint64>(360000, qRound64(wMm * 36000.0));
        cyEmuOut = qMax<qint64>(360000, qRound64(hMm * 36000.0));
        return true;
    };

    const QJsonArray insertImages = asArrayOrSingleObject(args.value(QStringLiteral("insert_image")));
    if (!insertImages.isEmpty()) {
        AiOoxmlIdAllocator idAlloc;
        idAlloc.scanWorkDir(workDir);
        idAlloc.scanDom(docDom, QStringLiteral("word/document.xml"));
        for (const QJsonValue &iv : insertImages) {
            const QJsonObject io = iv.toObject();
            const QString imgPath = io.value(QStringLiteral("image_path")).toString(io.value(QStringLiteral("path")).toString()).trimmed();
            QString rId, mediaTarget, imgErr;
            qint64 cx = 0, cy = 0;
            if (!registerImageInPackage(imgPath,
                                        io.value(QStringLiteral("width_mm")).toDouble(0.0),
                                        io.value(QStringLiteral("height_mm")).toDouble(0.0),
                                        rId, cx, cy, mediaTarget, imgErr)) {
                stats.warnings.append(QStringLiteral("insert_image: ") + imgErr);
                continue;
            }
            const qint64 docPrId = idAlloc.nextDrawingId();
            const QString picName = QFileInfo(mediaTarget).fileName();
            const QString align = normParaAlign(io.value(QStringLiteral("align")).toString(QStringLiteral("center")));
            const QString drawingXml = QStringLiteral(
                "<w:p xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
                "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
                "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
                "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
                "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                "<w:pPr><w:jc w:val=\"%1\"/><w:spacing w:before=\"120\" w:after=\"120\"/></w:pPr>"
                "<w:r><w:drawing>"
                "<wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\">"
                "<wp:extent cx=\"%2\" cy=\"%3\"/>"
                "<wp:docPr id=\"%4\" name=\"%5\"/>"
                "<wp:cNvGraphicFramePr><a:graphicFrameLocks noChangeAspect=\"1\"/></wp:cNvGraphicFramePr>"
                "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                "<pic:pic>"
                "<pic:nvPicPr><pic:cNvPr id=\"%4\" name=\"%5\"/><pic:cNvPicPr/></pic:nvPicPr>"
                "<pic:blipFill><a:blip r:embed=\"%6\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
                "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"%2\" cy=\"%3\"/></a:xfrm>"
                "<a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
                "</pic:pic></a:graphicData></a:graphic>"
                "</wp:inline></w:drawing></w:r></w:p>")
                .arg(align).arg(cx).arg(cy).arg(docPrId).arg(picName.toHtmlEscaped(), rId);
            QDomDocument frag;
            if (!frag.setContent(drawingXml)) {
                stats.warnings.append(QStringLiteral("insert_image: ошибка формирования XML рисунка."));
                continue;
            }
            const QDomElement anchor = resolveInsertionAnchor(io);
            QDomNode importedImgP = docDom.importNode(frag.documentElement(), true);
            if (!anchor.isNull()) body.insertBefore(importedImgP, anchor);
            else body.appendChild(importedImgP);

            const QString caption = io.value(QStringLiteral("caption")).toString().trimmed();
            if (!caption.isEmpty()) {
                QDomElement capP = docDom.createElement(QStringLiteral("w:p"));
                QDomElement capPPr = docDom.createElement(QStringLiteral("w:pPr"));
                QDomElement capJc = docDom.createElement(QStringLiteral("w:jc"));
                capJc.setAttribute(QStringLiteral("w:val"), QStringLiteral("center"));
                capPPr.appendChild(capJc);
                capP.appendChild(capPPr);
                QDomElement capR = docDom.createElement(QStringLiteral("w:r"));
                QDomElement capRPr = docDom.createElement(QStringLiteral("w:rPr"));
                capRPr.appendChild(docDom.createElement(QStringLiteral("w:i")));
                capR.appendChild(capRPr);
                QDomElement capT = docDom.createElement(QStringLiteral("w:t"));
                capT.appendChild(docDom.createTextNode(caption));
                capR.appendChild(capT);
                capP.appendChild(capR);
                if (!anchor.isNull()) body.insertBefore(capP, anchor);
                else body.appendChild(capP);
            }
            stats.insertionsApplied++;
        }
    }

    const QJsonArray replaceImages = asArrayOrSingleObject(args.value(QStringLiteral("replace_image")));
    if (!replaceImages.isEmpty()) {
        const QDomNodeList drawings = docDom.elementsByTagName(QStringLiteral("w:drawing"));
        for (const QJsonValue &rv : replaceImages) {
            const QJsonObject ro = rv.toObject();
            const QString imgPath = ro.value(QStringLiteral("image_path")).toString(ro.value(QStringLiteral("path")).toString()).trimmed();
            const int imgIdx = ro.value(QStringLiteral("image_index")).toInt(0);
            const QString matchRelId = ro.value(QStringLiteral("rel_id")).toString().trimmed();
            QDomElement targetDrawing;
            if (!matchRelId.isEmpty()) {
                for (int i = 0; i < drawings.count(); ++i) {
                    const QDomElement d = drawings.at(i).toElement();
                    const QDomNodeList blips = d.elementsByTagName(QStringLiteral("a:blip"));
                    for (int b = 0; b < blips.count(); ++b) {
                        if (blips.at(b).toElement().attribute(QStringLiteral("r:embed")) == matchRelId) {
                            targetDrawing = d;
                            break;
                        }
                    }
                    if (!targetDrawing.isNull()) break;
                }
            } else if (imgIdx >= 0 && imgIdx < drawings.count()) {
                targetDrawing = drawings.at(imgIdx).toElement();
            }
            if (targetDrawing.isNull()) {
                stats.warnings.append(QStringLiteral("replace_image: целевое изображение (index=%1, rel_id='%2') не найдено.")
                                          .arg(imgIdx).arg(matchRelId));
                continue;
            }
            QString rId, mediaTarget, imgErr;
            qint64 cx = 0, cy = 0;
            if (!registerImageInPackage(imgPath,
                                        ro.value(QStringLiteral("width_mm")).toDouble(0.0),
                                        ro.value(QStringLiteral("height_mm")).toDouble(0.0),
                                        rId, cx, cy, mediaTarget, imgErr)) {
                stats.warnings.append(QStringLiteral("replace_image: ") + imgErr);
                continue;
            }
            const QDomNodeList blips = targetDrawing.elementsByTagName(QStringLiteral("a:blip"));
            for (int b = 0; b < blips.count(); ++b) {
                blips.at(b).toElement().setAttribute(QStringLiteral("r:embed"), rId);
            }
            if (ro.contains(QStringLiteral("width_mm")) || ro.contains(QStringLiteral("height_mm"))) {
                const QDomNodeList exts = targetDrawing.elementsByTagName(QStringLiteral("wp:extent"));
                for (int e = 0; e < exts.count(); ++e) {
                    exts.at(e).toElement().setAttribute(QStringLiteral("cx"), QString::number(cx));
                    exts.at(e).toElement().setAttribute(QStringLiteral("cy"), QString::number(cy));
                }
                const QDomNodeList aExts = targetDrawing.elementsByTagName(QStringLiteral("a:ext"));
                for (int e = 0; e < aExts.count(); ++e) {
                    aExts.at(e).toElement().setAttribute(QStringLiteral("cx"), QString::number(cx));
                    aExts.at(e).toElement().setAttribute(QStringLiteral("cy"), QString::number(cy));
                }
            }
            stats.insertionsApplied++;
        }
    }

    // 16. S2-05: Native editable Word OMML formulas (<m:oMathPara>/<m:oMath>) from LaTeX/engineering expressions
    QJsonArray formulaSpecs = asArrayOrSingleObject(args.value(QStringLiteral("insert_formulas")));
    if (formulaSpecs.isEmpty()) {
        formulaSpecs = asArrayOrSingleObject(args.value(QStringLiteral("insert_formula")));
    }
    if (!formulaSpecs.isEmpty()) {
        for (const QJsonValue &fv : formulaSpecs) {
            const QJsonObject fo = fv.toObject();
            const QString expr = fo.value(QStringLiteral("latex")).toString(
                fo.value(QStringLiteral("expr")).toString(
                    fo.value(QStringLiteral("formula")).toString())).trimmed();
            if (expr.isEmpty()) {
                stats.warnings.append(QStringLiteral("insert_formulas: пустое выражение формулы (latex/expr)."));
                continue;
            }
            const bool displayBlock = fo.value(QStringLiteral("display")).toBool(true);
            QDomElement formulaP = docDom.createElement(QStringLiteral("w:p"));
            QDomElement fPPr = docDom.createElement(QStringLiteral("w:pPr"));
            QDomElement fJc = docDom.createElement(QStringLiteral("w:jc"));
            fJc.setAttribute(QStringLiteral("w:val"), displayBlock ? QStringLiteral("center") : QStringLiteral("left"));
            fPPr.appendChild(fJc);
            formulaP.appendChild(fPPr);

            const QString prefixText = fo.value(QStringLiteral("prefix")).toString();
            if (!prefixText.isEmpty()) {
                QDomElement pr = docDom.createElement(QStringLiteral("w:r"));
                QDomElement pt = docDom.createElement(QStringLiteral("w:t"));
                pt.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                pt.appendChild(docDom.createTextNode(prefixText));
                pr.appendChild(pt);
                formulaP.appendChild(pr);
            }

            QDomElement ommlEl = AiWordStructureEditor::buildOmmlMathFromLatex(docDom, expr, displayBlock);
            formulaP.appendChild(ommlEl);

            const QString eqNum = fo.value(QStringLiteral("number")).toString().trimmed();
            if (!eqNum.isEmpty()) {
                QDomElement nr = docDom.createElement(QStringLiteral("w:r"));
                QDomElement nt = docDom.createElement(QStringLiteral("w:t"));
                nt.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
                nt.appendChild(docDom.createTextNode(QStringLiteral("   (%1)").arg(eqNum)));
                nr.appendChild(nt);
                formulaP.appendChild(nr);
            }

            const QDomElement anchor = resolveInsertionAnchor(fo);
            if (!anchor.isNull()) body.insertBefore(formulaP, anchor);
            else body.appendChild(formulaP);
            stats.insertionsApplied++;
        }
    }
}

QJsonObject AiWordProEngine::reviewWordDocument(const QJsonObject &args)
{
    QJsonObject editArgs = args;
    const QString specStr = editArgs.value(QStringLiteral("spec_json")).toString().trimmed();
    if (!specStr.isEmpty()) {
        const QJsonDocument sdoc = QJsonDocument::fromJson(specStr.toUtf8());
        if (sdoc.isObject()) {
            const QJsonObject sobj = sdoc.object();
            for (auto it = sobj.constBegin(); it != sobj.constEnd(); ++it) {
                if (!editArgs.contains(it.key()) || editArgs.value(it.key()).isNull()) {
                    editArgs.insert(it.key(), it.value());
                }
            }
        }
        editArgs.remove(QStringLiteral("spec_json"));
    }

    // W3-14: Route inspection & accept/reject/comment thread ops through OFF06/OFF07 AiWordReviewEngine
    const QString action = editArgs.value(QStringLiteral("action")).toString().trimmed().toLower();
    const QString filePath = editArgs.value(QStringLiteral("file_path")).toString().trimmed();
    const QJsonArray reviewOps = editArgs.value(QStringLiteral("review_ops")).toArray();
    if (action == QLatin1String("inspect_review") || action == QLatin1String("inspect")) {
        if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
            return makeError(QStringLiteral("Укажите существующий file_path для inspect_review."));
        }
        AiWordReviewInventory inv;
        QString err;
        if (!AiWordReviewEngine::inspectReviewItems(filePath, inv, &err) || !inv.ok) {
            return makeError(err.isEmpty() ? inv.error : err);
        }
        return makeOk(inv.toJson());
    }
    if (!reviewOps.isEmpty() && !filePath.isEmpty()) {
        AiWordReviewRequest req;
        req.sourcePath = filePath;
        req.outputPath = editArgs.value(QStringLiteral("output_path")).toString().trimmed();
        if (req.outputPath.isEmpty()) {
            const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
            req.outputPath = AiCadOfficeEngine::defaultTempDir() + QStringLiteral("reviewed_%1.docx").arg(uid);
        }
        req.overwriteDest = editArgs.value(QStringLiteral("overwrite_dest")).toBool(false);
        req.allowDropSignatures = editArgs.value(QStringLiteral("allow_drop_signatures")).toBool(false);
        req.expectedRevisionSha256 = editArgs.value(QStringLiteral("expected_revision_sha256")).toString().trimmed();
        const QString defaultAuthor = editArgs.value(QStringLiteral("author")).toString(QStringLiteral("AiCore")).trimmed();
        for (const QJsonValue &ov : reviewOps) {
            if (!ov.isObject()) continue;
            const QJsonObject o = ov.toObject();
            AiWordReviewOp op;
            const QString k = o.value(QStringLiteral("kind")).toString(
                o.value(QStringLiteral("action")).toString()).trimmed().toLower();
            if (k == QLatin1String("accept_revision") || k == QLatin1String("accept")) op.kind = AiWordReviewOp::Kind::AcceptRevision;
            else if (k == QLatin1String("reject_revision") || k == QLatin1String("reject")) op.kind = AiWordReviewOp::Kind::RejectRevision;
            else if (k == QLatin1String("add_tracked_replacement") || k == QLatin1String("replace")) op.kind = AiWordReviewOp::Kind::AddTrackedReplacement;
            else if (k == QLatin1String("add_comment") || k == QLatin1String("comment")) op.kind = AiWordReviewOp::Kind::AddComment;
            else if (k == QLatin1String("reply_comment") || k == QLatin1String("reply")) op.kind = AiWordReviewOp::Kind::ReplyComment;
            else if (k == QLatin1String("set_thread_resolved") || k == QLatin1String("resolve")) op.kind = AiWordReviewOp::Kind::SetThreadResolved;
            else if (k == QLatin1String("delete_comment") || k == QLatin1String("delete")) op.kind = AiWordReviewOp::Kind::DeleteComment;
            else continue;
            op.opId = o.value(QStringLiteral("op_id")).toString();
            op.revisionId = o.value(QStringLiteral("revision_id")).toString();
            op.partPath = o.value(QStringLiteral("part_path")).toString(QStringLiteral("word/document.xml"));
            op.targetSubstring = o.value(QStringLiteral("target_substring")).toString(o.value(QStringLiteral("find")).toString());
            op.replacementText = o.value(QStringLiteral("replacement_text")).toString(o.value(QStringLiteral("replace")).toString());
            op.commentId = o.value(QStringLiteral("comment_id")).toString();
            op.author = o.value(QStringLiteral("author")).toString(defaultAuthor);
            op.initials = o.value(QStringLiteral("initials")).toString();
            op.dateIso = o.value(QStringLiteral("date_iso")).toString();
            op.commentText = o.value(QStringLiteral("comment_text")).toString(o.value(QStringLiteral("text")).toString());
            op.resolved = o.value(QStringLiteral("resolved")).toBool(true);
            op.deleteThread = o.value(QStringLiteral("delete_thread")).toBool(false);
            op.allowAlreadyResolved = o.value(QStringLiteral("allow_already_resolved")).toBool(true);
            if (o.contains(QStringLiteral("block_path"))) {
                op.targetLocator.partPath = op.partPath;
                op.targetLocator.blockPath = o.value(QStringLiteral("block_path")).toString();
            }
            req.ops.append(op);
        }
        AiWordReviewResult res;
        if (!AiWordReviewEngine::applyReviewOps(req, res) || !res.ok) {
            return makeError(res.error.isEmpty() ? QStringLiteral("Ошибка выполнения операций рецензирования Word.") : res.error);
        }
        return makeOk(res.toJson());
    }

    if (editArgs.value("replacements").isObject() && !editArgs.value("replacements").toObject().isEmpty() &&
        !editArgs.contains("tracked_replacements")) {
        editArgs.insert("tracked_replacements", editArgs.value("replacements").toObject());
        editArgs.remove("replacements");
    }
    editArgs.insert("track_changes", true);
    return AiCadOfficeEngine::editWordDocument(editArgs);
}

QJsonObject AiWordProEngine::mergeWordDocuments(const QJsonObject &args)
{
    const QJsonArray sources = args.value("sources").toArray();
    if (sources.size() < 2) {
        return makeError(QStringLiteral("Для склейки Word-документов передайте минимум 2 источника в массиве sources."));
    }

    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    QStringList tempsToRemove;
    auto cleanup = [&]() {
        for (const QString &p : tempsToRemove) {
            if (!p.isEmpty() && QFileInfo::exists(p)) QFile::remove(p);
        }
    };

    struct ResolvedDoc {
        QString docxPath;
        bool pageBreakBefore = true;
    };
    QList<ResolvedDoc> resolved;

    for (int i = 0; i < sources.size(); ++i) {
        QString fp;
        bool pageBreak = true;
        if (sources.at(i).isString()) {
            fp = sources.at(i).toString().trimmed();
        } else {
            const QJsonObject so = sources.at(i).toObject();
            fp = so.value("file_path").toString().trimmed();
            pageBreak = so.value("page_break_before").toBool(true);
            const int pid = so.value("plot_id").toInt(0);
            if (fp.isEmpty() && pid > 0) {
                auto *host = AiHostRegistry::host();
                QString ext = QStringLiteral("docx");
                AiHostDocumentInfo docInfo;
                if (host->getDocumentInfo(pid, docInfo)) {
                    QString e = docInfo.extension.trimmed().toLower();
                    while (e.startsWith('.')) e.remove(0, 1);
                    if (!e.isEmpty()) ext = e;
                }
                const QString dl = AiCadOfficeEngine::defaultTempDir() + QStringLiteral("mrg_w_%1_%2_%3.%4").arg(uid).arg(i).arg(pid).arg(ext);
                QString dlErr;
                if (!host->downloadDocumentFile(pid, dl, &dlErr)) {
                    cleanup();
                    return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать документ #%1 для склейки Word.").arg(pid) : dlErr);
                }
                tempsToRemove.append(dl);
                fp = dl;
            }
        }
        if (fp.isEmpty() || !QFileInfo::exists(fp)) {
            cleanup();
            return makeError(QStringLiteral("Источник #%1 для склейки Word не найден: %2").arg(i + 1).arg(fp));
        }
        QString docxPath, convTmp, convErr;
        if (!prepareDocxFromSource(fp, QStringLiteral("%1_s%2").arg(uid).arg(i), docxPath, convTmp, convErr)) {
            cleanup();
            return makeError(QStringLiteral("Источник #%1: %2").arg(i + 1).arg(convErr));
        }
        if (!convTmp.isEmpty()) tempsToRemove.append(convTmp);
        resolved.append({docxPath, pageBreak});
    }

    // W3-14: Route through OFF09 AiWordPackageMerger to preserve mixed <w:sectPr> orientations (e.g. A4 portrait + A3 landscape),
    // remap styles/numbering/footnotes/comments/media/drawings safely, and audit resulting OOXML package.
    {
        QString outPath = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (outPath.isEmpty()) {
            QString slug = args.value(QStringLiteral("code")).toString().trimmed();
            if (slug.isEmpty()) slug = QStringLiteral("merged_word");
            slug.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
            outPath = AiCadOfficeEngine::defaultTempDir() + QStringLiteral("%1_%2.docx").arg(slug, uid);
        }
        QDir().mkpath(QFileInfo(outPath).absolutePath());

        AiWordMergeRequest mReq;
        for (const ResolvedDoc &rd : resolved) mReq.inputPaths.append(rd.docxPath);
        mReq.outputPath = outPath;
        mReq.overwriteDest = args.value(QStringLiteral("overwrite_dest")).toBool(true);
        mReq.allowDropSignatures = args.value(QStringLiteral("allow_drop_signatures")).toBool(false);
        mReq.insertSectionBreakBetweenDocs = args.value(QStringLiteral("insert_section_breaks")).toBool(true);

        AiWordMergeResult mRes;
        if (AiWordPackageMerger::mergePackages(mReq, mRes) && mRes.ok) {
            cleanup();
            QJsonObject res = mRes.toJson();
            res.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(mRes.outputPath));
            res.insert(QStringLiteral("documents_merged"), resolved.size());
            res.insert(QStringLiteral("media_remapped"), mRes.remappedMediaCount);
            res.insert(QStringLiteral("merged"), true);
            res.insert(QStringLiteral("engine"), QStringLiteral("AiWordPackageMerger"));

            if (args.value(QStringLiteral("also_export_pdf")).toBool(false)) {
                QJsonObject pdfArgs{
                    {QStringLiteral("file_path"), mRes.outputPath},
                    {QStringLiteral("preview_pages"), args.value(QStringLiteral("preview_pages")).toInt(0)}
                };
                const QJsonObject pdfRes = AiCadOfficeEngine::convertToPdf(pdfArgs);
                if (pdfRes.value(QStringLiteral("ok")).toBool()) {
                    const QJsonObject pr = pdfRes.value(QStringLiteral("result")).toObject();
                    res.insert(QStringLiteral("pdf_output_path"), pr.value(QStringLiteral("output_path")));
                    res.insert(QStringLiteral("pdf_page_count"), pr.value(QStringLiteral("page_count")));
                    if (pr.contains(QStringLiteral("_vision_images"))) {
                        res.insert(QStringLiteral("_vision_images"), pr.value(QStringLiteral("_vision_images")));
                    }
                } else {
                    res.insert(QStringLiteral("pdf_export_warning"), pdfRes.value(QStringLiteral("error")).toString());
                }
            }
            if (args.value(QStringLiteral("project_id")).toInt(0) > 0) {
                const QJsonObject up = AiCadOfficeEngine::uploadAndApplyMetadata(mRes.outputPath, args);
                for (auto it = up.constBegin(); it != up.constEnd(); ++it) res.insert(it.key(), it.value());
            }
            return makeOk(res);
        }
        // Fallback to legacy merger only if AiWordPackageMerger returned error
        if (mRes.error.contains(QStringLiteral("подпис"), Qt::CaseInsensitive)) {
            cleanup();
            return makeError(mRes.error);
        }
    }

    AiOoxmlWorkDir baseWorkTempDir(QStringLiteral("mrg_wbase"));
    if (!baseWorkTempDir.isValid()) {
        cleanup();
        return makeError(QStringLiteral("Не удалось создать временный каталог для склейки Word."));
    }
    const QString baseWorkDir = baseWorkTempDir.path();
    QString err;
    if (!AiCadOfficeEngine::extractZipToDir(resolved[0].docxPath, baseWorkDir, &err)) {
        cleanup();
        return makeError(err);
    }
    if (AiToolCancellation::isCancelled()) {
        cleanup();
        return makeError(QStringLiteral("Склейка Word остановлена пользователем."));
    }

    QDomDocument baseDom;
    {
        QFile f(baseWorkDir + QStringLiteral("/word/document.xml"));
        if (!f.open(QIODevice::ReadOnly) || !AiOoxmlPackage::setDomContentPreserveSpaces(baseDom, &f)) {
            cleanup();
            return makeError(QStringLiteral("Повреждённый базовый .docx (word/document.xml)."));
        }
    }
    QDomElement baseRoot = baseDom.documentElement();
    ensureDocumentNamespaces(baseRoot);
    QDomElement baseBody = baseRoot.firstChildElement(QStringLiteral("w:body"));
    QDomElement baseSectPr = baseBody.firstChildElement(QStringLiteral("w:sectPr"));

    // Scan max existing docPr id in base document so merged drawings never collide on wp:docPr/@id
    int nextDocPrId = 1000;
    {
        const QDomNodeList docPrs = baseDom.elementsByTagName(QStringLiteral("wp:docPr"));
        for (int di = 0; di < docPrs.count(); ++di) {
            nextDocPrId = qMax(nextDocPrId, docPrs.at(di).toElement().attribute(QStringLiteral("id")).toInt() + 1);
        }
    }

    const QString baseRelsPath = baseWorkDir + QStringLiteral("/word/_rels/document.xml.rels");
    int docsMerged = 1;
    int mediaRemapped = 0;

    for (int s = 1; s < resolved.size(); ++s) {
        if (AiToolCancellation::isCancelled()) {
            cleanup();
            return makeError(QStringLiteral("Склейка Word остановлена пользователем."));
        }
        AiOoxmlWorkDir srcWorkTempDir(QStringLiteral("mrg_wsrc"));
        if (!srcWorkTempDir.isValid()) {
            cleanup();
            return makeError(QStringLiteral("Не удалось создать временный каталог для исходного .docx."));
        }
        const QString srcWorkDir = srcWorkTempDir.path();
        if (!AiCadOfficeEngine::extractZipToDir(resolved[s].docxPath, srcWorkDir, &err)) {
            cleanup();
            return makeError(QStringLiteral("Не удалось распаковать источник #%1: %2").arg(s + 1).arg(err));
        }

        // 1. Remap image AND external hyperlink relationships into baseWorkDir safely (blocking ../ traversal!)
        QMap<QString, QString> rIdMap;
        {
            QDomDocument srcRelsDom;
            QFile srf(srcWorkDir + QStringLiteral("/word/_rels/document.xml.rels"));
            if (srf.open(QIODevice::ReadOnly) && srcRelsDom.setContent(&srf)) {
                const QString srcWordRoot = QDir::cleanPath(QFileInfo(srcWorkDir + QStringLiteral("/word")).absoluteFilePath());
                const QDomNodeList rels = srcRelsDom.elementsByTagName(QStringLiteral("Relationship"));
                for (int ri = 0; ri < rels.count(); ++ri) {
                    const QDomElement rel = rels.at(ri).toElement();
                    const QString type = rel.attribute(QStringLiteral("Type"));
                    const QString oldId = rel.attribute(QStringLiteral("Id"));
                    const QString oldTarget = rel.attribute(QStringLiteral("Target"));
                    const QString targetMode = rel.attribute(QStringLiteral("TargetMode"));

                    if (type.endsWith(QStringLiteral("/hyperlink")) &&
                        targetMode.compare(QStringLiteral("External"), Qt::CaseInsensitive) == 0 &&
                        !oldTarget.isEmpty()) {
                        // Add external hyperlink relationship cleanly in base document.xml.rels
                        QDomDocument brDom;
                        QFile brf(baseRelsPath);
                        if (brf.open(QIODevice::ReadOnly) && brDom.setContent(&brf)) {
                            brf.close();
                            int maxId = 0;
                            const QDomNodeList existing = brDom.elementsByTagName(QStringLiteral("Relationship"));
                            for (int k = 0; k < existing.count(); ++k) {
                                const QString eid = existing.at(k).toElement().attribute(QStringLiteral("Id"));
                                if (eid.startsWith(QStringLiteral("rId"))) maxId = qMax(maxId, eid.mid(3).toInt());
                            }
                            const QString newId = QStringLiteral("rId%1").arg(maxId + 1);
                            QDomElement nr = brDom.createElement(QStringLiteral("Relationship"));
                            nr.setAttribute(QStringLiteral("Id"), newId);
                            nr.setAttribute(QStringLiteral("Type"), type);
                            nr.setAttribute(QStringLiteral("Target"), oldTarget);
                            nr.setAttribute(QStringLiteral("TargetMode"), QStringLiteral("External"));
                            brDom.documentElement().appendChild(nr);
                            if (brf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                                brf.write(brDom.toByteArray(-1));
                                brf.close();
                            }
                            rIdMap.insert(oldId, newId);
                        }
                        continue;
                    }

                    if (!type.endsWith(QStringLiteral("/image"))) continue;
                    // Security: reject path traversal in relationship Target (e.g. "../../secret.png")
                    const QString srcMediaFull = QDir::cleanPath(QFileInfo(srcWorkDir + QStringLiteral("/word/") + oldTarget).absoluteFilePath());
                    if (!srcMediaFull.startsWith(srcWordRoot + QLatin1Char('/'), Qt::CaseInsensitive)) continue;
                    if (!QFileInfo::exists(srcMediaFull)) continue;

                    const QString ext = QFileInfo(srcMediaFull).suffix().toLower();
                    const QString newFileName = QStringLiteral("mrg_s%1_%2.%3").arg(s).arg(++mediaRemapped).arg(ext.isEmpty() ? QStringLiteral("png") : ext);
                    QDir().mkpath(baseWorkDir + QStringLiteral("/word/media"));
                    QFile::copy(srcMediaFull, baseWorkDir + QStringLiteral("/word/media/") + newFileName);

                    const QString newId = ensureRelationship(baseRelsPath, type, QStringLiteral("media/") + newFileName);
                    rIdMap.insert(oldId, newId);
                    if (ext == QStringLiteral("png")) ensureContentTypeDefault(baseWorkDir, QStringLiteral("png"), QStringLiteral("image/png"));
                    else if (ext == QStringLiteral("jpg") || ext == QStringLiteral("jpeg")) ensureContentTypeDefault(baseWorkDir, ext, QStringLiteral("image/jpeg"));
                    else if (ext == QStringLiteral("gif")) ensureContentTypeDefault(baseWorkDir, QStringLiteral("gif"), QStringLiteral("image/gif"));
                    else if (ext == QStringLiteral("bmp")) ensureContentTypeDefault(baseWorkDir, QStringLiteral("bmp"), QStringLiteral("image/bmp"));
                }
            }
        }

        // 2. Read source document.xml, remap r:embed/r:link/r:id & wp:docPr/@id in cloned nodes, strip dangling refs
        QDomDocument srcDom;
        {
            QFile sf(srcWorkDir + QStringLiteral("/word/document.xml"));
            if (sf.open(QIODevice::ReadOnly)) AiOoxmlPackage::setDomContentPreserveSpaces(srcDom, &sf);
        }
        const QDomElement srcBody = srcDom.documentElement().firstChildElement(QStringLiteral("w:body"));
        if (!srcBody.isNull()) {
            if (resolved[s].pageBreakBefore) {
                QDomElement pbP = baseDom.createElement(QStringLiteral("w:p"));
                QDomElement pbR = baseDom.createElement(QStringLiteral("w:r"));
                QDomElement pbBr = baseDom.createElement(QStringLiteral("w:br"));
                pbBr.setAttribute(QStringLiteral("w:type"), QStringLiteral("page"));
                pbR.appendChild(pbBr);
                pbP.appendChild(pbR);
                if (!baseSectPr.isNull()) baseBody.insertBefore(pbP, baseSectPr);
                else baseBody.appendChild(pbP);
            }

            std::function<void(QDomElement &)> remapAndClean = [&](QDomElement &el) {
                if (el.tagName() == QStringLiteral("wp:docPr")) {
                    el.setAttribute(QStringLiteral("id"), QString::number(nextDocPrId++));
                }
                for (const QString &attr : {QStringLiteral("r:embed"), QStringLiteral("r:id"), QStringLiteral("r:link")}) {
                    if (el.hasAttribute(attr)) {
                        const QString old = el.attribute(attr);
                        if (rIdMap.contains(old)) {
                            el.setAttribute(attr, rIdMap.value(old));
                        } else if (el.tagName() == QStringLiteral("w:headerReference") ||
                                   el.tagName() == QStringLiteral("w:footerReference")) {
                            el.removeAttribute(attr);
                        }
                    }
                }
                QDomElement ch = el.firstChildElement();
                while (!ch.isNull()) {
                    QDomElement next = ch.nextSiblingElement();
                    const QString tn = ch.tagName();
                    // Strip dangling source-only header/footer/comment/footnote refs that don't exist in base .docx
                    if (tn == QStringLiteral("w:headerReference") || tn == QStringLiteral("w:footerReference") ||
                        tn == QStringLiteral("w:commentRangeStart") || tn == QStringLiteral("w:commentRangeEnd") ||
                        tn == QStringLiteral("w:commentReference")) {
                        el.removeChild(ch);
                    } else {
                        remapAndClean(ch);
                    }
                    ch = next;
                }
            };

            for (QDomElement ch = srcBody.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                if (ch.tagName() == QStringLiteral("w:sectPr")) continue;
                QDomElement imported = baseDom.importNode(ch, true).toElement();
                remapAndClean(imported);
                if (!baseSectPr.isNull()) baseBody.insertBefore(imported, baseSectPr);
                else baseBody.appendChild(imported);
            }
            docsMerged++;
        }
    }

    {
        QFile f(baseWorkDir + QStringLiteral("/word/document.xml"));
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(baseDom.toByteArray(-1));
        }
    }

    QString outPath = args.value("output_path").toString().trimmed();
    if (outPath.isEmpty()) {
        QString slug = args.value("code").toString().trimmed();
        if (slug.isEmpty()) slug = QStringLiteral("merged_word");
        slug.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
        outPath = AiCadOfficeEngine::defaultTempDir() + QStringLiteral("%1_%2.docx").arg(slug, uid);
    }
    QDir().mkpath(QFileInfo(outPath).absolutePath());

    if (AiToolCancellation::isCancelled()) {
        cleanup();
        return makeError(QStringLiteral("Склейка Word остановлена пользователем."));
    }

    const bool packed = AiCadOfficeEngine::packDirToStoreZip(baseWorkDir, outPath);
    cleanup();
    if (!packed) {
        return makeError(QStringLiteral("Не удалось сохранить объединённый .docx: %1").arg(outPath));
    }

    QJsonObject res{
        {"output_path", QDir::toNativeSeparators(outPath)},
        {"documents_merged", docsMerged},
        {"media_remapped", mediaRemapped},
        {"merged", true}
    };

    if (args.value("also_export_pdf").toBool(false)) {
        QJsonObject pdfArgs{
            {"file_path", outPath},
            {"preview_pages", args.value("preview_pages").toInt(0)}
        };
        const QJsonObject pdfRes = AiCadOfficeEngine::convertToPdf(pdfArgs);
        if (pdfRes.value("ok").toBool()) {
            const QJsonObject pr = pdfRes.value("result").toObject();
            res.insert("pdf_output_path", pr.value("output_path"));
            res.insert("pdf_page_count", pr.value("page_count"));
            if (pr.contains("_vision_images")) res.insert("_vision_images", pr.value("_vision_images"));
        } else {
            res.insert("pdf_export_warning", pdfRes.value("error").toString());
        }
    }

    if (args.value("project_id").toInt(0) > 0) {
        const QJsonObject up = AiCadOfficeEngine::uploadAndApplyMetadata(outPath, args);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) res.insert(it.key(), it.value());
    }
    return makeOk(res);
}
