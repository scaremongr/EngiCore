#include "AiWordProEngine.h"
#include "AiCadOfficeEngine.h"
#include "AiHostBridge.h"
#include "AiOoxmlArchive.h"
#include "AiToolCancellation.h"

#include <QDateTime>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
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
    if (!sf.open(QIODevice::ReadOnly) || !sdom.setContent(&sf, QDomDocument::ParseOption::PreserveSpacingOnlyNodes)) {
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
    if (!tmp.setContent(wrapped, QDomDocument::ParseOption::PreserveSpacingOnlyNodes)) return out;
    const QDomElement root = tmp.documentElement();
    for (QDomNode n = root.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (n.isElement()) out.append(targetDom.importNode(n, true));
    }
    return out;
}

void setCellTextPreservingStyle(QDomDocument &dom, QDomElement &tc, const QString &newText)
{
    const QStringList lines = newText.split('\n');
    QDomElement firstP = tc.firstChildElement(QStringLiteral("w:p"));
    QDomElement templatePPr;
    QDomElement templateRPr;
    if (!firstP.isNull()) {
        templatePPr = firstP.firstChildElement(QStringLiteral("w:pPr"));
        const QDomElement firstR = firstP.firstChildElement(QStringLiteral("w:r"));
        if (!firstR.isNull()) templateRPr = firstR.firstChildElement(QStringLiteral("w:rPr"));
    }

    // Remove existing paragraphs from cell while keeping <w:tcPr>
    QList<QDomNode> toRem;
    for (QDomNode n = tc.firstChild(); !n.isNull(); n = n.nextSibling()) {
        if (n.isElement() && n.toElement().tagName() == QStringLiteral("w:tcPr")) continue;
        toRem.append(n);
    }
    for (const QDomNode &n : toRem) tc.removeChild(n);

    for (const QString &ln : lines) {
        QDomElement p = dom.createElement(QStringLiteral("w:p"));
        if (!templatePPr.isNull()) p.appendChild(templatePPr.cloneNode(true));
        QDomElement r = dom.createElement(QStringLiteral("w:r"));
        if (!templateRPr.isNull()) r.appendChild(templateRPr.cloneNode(true));
        QDomElement t = dom.createElement(QStringLiteral("w:t"));
        t.setAttribute(QStringLiteral("xml:space"), QStringLiteral("preserve"));
        t.appendChild(dom.createTextNode(ln));
        r.appendChild(t);
        p.appendChild(r);
        tc.appendChild(p);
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
        if (f.open(QIODevice::ReadOnly)) dom.setContent(&f, QDomDocument::ParseOption::PreserveSpacingOnlyNodes);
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

    AiOoxmlWorkDir workTempDir(QStringLiteral("wp_struct"));
    if (!workTempDir.isValid()) {
        cleanup();
        return makeError(QStringLiteral("Не удалось создать временный каталог для анализа структуры .docx."));
    }
    const QString workDir = workTempDir.path();
    QString unzipErr;
    if (!AiCadOfficeEngine::extractZipToDir(docxPath, workDir, &unzipErr)) {
        cleanup();
        return makeError(unzipErr);
    }
    if (AiToolCancellation::isCancelled()) {
        cleanup();
        return makeError(QStringLiteral("Анализ структуры Word остановлен пользователем."));
    }

    QDomDocument dom;
    {
        QFile f(workDir + QStringLiteral("/word/document.xml"));
        if (!f.open(QIODevice::ReadOnly) || !dom.setContent(&f, QDomDocument::ParseOption::PreserveSpacingOnlyNodes)) {
            cleanup();
            return makeError(QStringLiteral("Некорректный .docx: не удалось прочитать word/document.xml."));
        }
    }

    const HostHeadingStyles hostStyles = loadHostHeadingStyles(workDir);
    const QDomElement body = dom.documentElement().firstChildElement(QStringLiteral("w:body"));
    const QList<QDomElement> bodyElems = directBodyElements(body);
    const QSet<int> tocIndices = findTocElementIndices(bodyElems);

    auto inspectTableElem = [&](const QDomElement &tblEl, int elemIndex, int tIdx) -> QJsonObject {
        int rowCount = 0;
        int colCount = 0;
        bool hasMergedCells = false;
        QJsonArray headerCells;
        QJsonArray sampleRows;
        for (QDomElement tr = tblEl.firstChildElement(QStringLiteral("w:tr")); !tr.isNull(); tr = tr.nextSiblingElement(QStringLiteral("w:tr"))) {
            QJsonArray rowCells;
            int visCol = 0;
            for (QDomElement tc = tr.firstChildElement(QStringLiteral("w:tc")); !tc.isNull(); tc = tc.nextSiblingElement(QStringLiteral("w:tc"))) {
                const int span = cellGridSpan(tc);
                const bool vmCont = isVMergeContinuation(tc);
                if (span > 1 || vmCont) hasMergedCells = true;
                if (rowCount < 3) {
                    const QString txt = extractElemText(tc).trimmed().left(80);
                    rowCells.append(txt);
                    for (int s = 1; s < span; ++s) rowCells.append(QStringLiteral(""));
                }
                visCol += span;
            }
            colCount = qMax(colCount, visCol);
            if (rowCount == 0) headerCells = rowCells;
            else if (rowCount <= 2) sampleRows.append(rowCells);
            rowCount++;
        }
        QJsonObject tj{
            {"table_index", tIdx},
            {"element_index", elemIndex},
            {"rows", rowCount},
            {"cols", colCount},
            {"headers", headerCells},
            {"sample_rows", sampleRows}
        };
        if (hasMergedCells) tj.insert("has_merged_cells", true);
        return tj;
    };

    QJsonArray elementsJson;
    QJsonArray outlineJson;
    QJsonArray tablesJson;
    int tableIdx = 0;

    struct HeadingTrack {
        int outlineIdx = 0;
        int elemIdx = 0;
        int level = 1;
    };
    QList<HeadingTrack> openHeadings;

    for (int i = 0; i < bodyElems.size(); ++i) {
        const QDomElement &el = bodyElems[i];
        const QString tag = el.tagName();
        QJsonObject item{{"index", i}};

        if (tag == QStringLiteral("w:p")) {
            const QString txt = extractElemText(el).trimmed();
            const int lvl = tocIndices.contains(i) ? 0 : detectHeadingLevel(el, &hostStyles.styleIdToLevel);
            const bool hasDrawing = !el.elementsByTagName(QStringLiteral("w:drawing")).isEmpty();
            const bool hasPageBreak = el.elementsByTagName(QStringLiteral("w:br")).count() > 0 &&
                el.elementsByTagName(QStringLiteral("w:br")).at(0).toElement().attribute(QStringLiteral("w:type")) == QStringLiteral("page");
            const bool hasSectPr = !el.firstChildElement(QStringLiteral("w:pPr")).firstChildElement(QStringLiteral("w:sectPr")).isNull();

            if (lvl > 0) {
                // Close any previous headings of equal or deeper level
                while (!openHeadings.isEmpty() && openHeadings.last().level >= lvl) {
                    QJsonObject ho = outlineJson.at(openHeadings.last().outlineIdx).toObject();
                    ho.insert("end_element_index", i - 1);
                    outlineJson[openHeadings.last().outlineIdx] = ho;
                    openHeadings.removeLast();
                }
                const int oIdx = outlineJson.size();
                outlineJson.append(QJsonObject{
                    {"element_index", i},
                    {"level", lvl},
                    {"text", txt.left(180)},
                    {"end_element_index", bodyElems.size() - 1}
                });
                openHeadings.append({oIdx, i, lvl});

                item.insert("kind", QStringLiteral("heading"));
                item.insert("level", lvl);
                item.insert("text", txt.left(200));
            } else if (hasDrawing && txt.isEmpty()) {
                item.insert("kind", QStringLiteral("image"));
            } else if (hasSectPr && txt.isEmpty()) {
                item.insert("kind", QStringLiteral("section_break"));
            } else if (hasPageBreak && txt.isEmpty()) {
                item.insert("kind", QStringLiteral("page_break"));
            } else if (txt.isEmpty()) {
                continue; // skip empty spacer paragraphs from cluttering the map
            } else {
                item.insert("kind", QStringLiteral("paragraph"));
                item.insert("text", txt.left(180));
                if (hasDrawing) item.insert("has_image", true);
            }
            const QDomElement pStyle = el.firstChildElement(QStringLiteral("w:pPr")).firstChildElement(QStringLiteral("w:pStyle"));
            if (!pStyle.isNull()) item.insert("style", pStyle.attribute(QStringLiteral("w:val")));
        } else if (tag == QStringLiteral("w:tbl")) {
            const QJsonObject tj = inspectTableElem(el, i, tableIdx);
            tablesJson.append(tj);
            item.insert("kind", QStringLiteral("table"));
            item.insert("table_index", tableIdx);
            item.insert("rows", tj.value("rows"));
            item.insert("cols", tj.value("cols"));
            item.insert("headers", tj.value("headers"));
            if (tj.value("has_merged_cells").toBool()) item.insert("has_merged_cells", true);
            tableIdx++;
        } else if (tag == QStringLiteral("w:sdt")) {
            item.insert("kind", QStringLiteral("content_control"));
            item.insert("text", extractElemText(el).trimmed().left(160));
            const QDomElement sc = el.firstChildElement(QStringLiteral("w:sdtContent"));
            QJsonArray sdtTableIndices;
            for (QDomElement subTbl = sc.firstChildElement(QStringLiteral("w:tbl")); !subTbl.isNull(); subTbl = subTbl.nextSiblingElement(QStringLiteral("w:tbl"))) {
                tablesJson.append(inspectTableElem(subTbl, i, tableIdx));
                sdtTableIndices.append(tableIdx);
                tableIdx++;
            }
            if (!sdtTableIndices.isEmpty()) item.insert("table_indices", sdtTableIndices);
        } else {
            continue;
        }

        if (elementsJson.size() < maxElements) {
            elementsJson.append(item);
        }
    }

    // Custom Properties (docProps/custom.xml)
    QJsonObject docPropsJson;
    {
        QFile cf(workDir + QStringLiteral("/docProps/custom.xml"));
        QDomDocument cdom;
        if (cf.open(QIODevice::ReadOnly) && cdom.setContent(&cf)) {
            const QDomNodeList props = cdom.elementsByTagName(QStringLiteral("property"));
            for (int i = 0; i < props.count(); ++i) {
                const QDomElement pe = props.at(i).toElement();
                const QString name = pe.attribute(QStringLiteral("name"));
                if (!name.isEmpty()) docPropsJson.insert(name, pe.text().trimmed());
            }
        }
    }

    // Content Controls (<w:sdt>)
    QJsonArray sdtJson;
    const QDomNodeList sdts = dom.elementsByTagName(QStringLiteral("w:sdt"));
    for (int i = 0; i < sdts.count() && sdtJson.size() < 80; ++i) {
        const QDomElement sdt = sdts.at(i).toElement();
        const QDomElement pr = sdt.firstChildElement(QStringLiteral("w:sdtPr"));
        const QString tagVal = pr.firstChildElement(QStringLiteral("w:tag")).attribute(QStringLiteral("w:val"));
        const QString aliasVal = pr.firstChildElement(QStringLiteral("w:alias")).attribute(QStringLiteral("w:val"));
        const QString val = extractElemText(sdt.firstChildElement(QStringLiteral("w:sdtContent"))).trimmed();
        if (!tagVal.isEmpty() || !aliasVal.isEmpty()) {
            sdtJson.append(QJsonObject{{"tag", tagVal}, {"alias", aliasVal}, {"text", val.left(120)}});
        }
    }

    // Existing comments (word/comments.xml)
    QJsonArray commentsJson;
    {
        QFile cmf(workDir + QStringLiteral("/word/comments.xml"));
        QDomDocument cmdom;
        if (cmf.open(QIODevice::ReadOnly) && cmdom.setContent(&cmf)) {
            const QDomNodeList cms = cmdom.elementsByTagName(QStringLiteral("w:comment"));
            for (int i = 0; i < cms.count(); ++i) {
                const QDomElement ce = cms.at(i).toElement();
                commentsJson.append(QJsonObject{
                    {"id", ce.attribute(QStringLiteral("w:id"))},
                    {"author", ce.attribute(QStringLiteral("w:author"))},
                    {"date", ce.attribute(QStringLiteral("w:date"))},
                    {"text", extractElemText(ce).trimmed().left(300)}
                });
            }
        }
    }

    const bool hasTrackChanges = !dom.elementsByTagName(QStringLiteral("w:ins")).isEmpty() ||
                                 !dom.elementsByTagName(QStringLiteral("w:del")).isEmpty();
    const int sectionsCount = qMax(1, dom.elementsByTagName(QStringLiteral("w:sectPr")).count());

    QJsonArray headersFootersFiles;
    QDir wordDir(workDir + QStringLiteral("/word"));
    for (const QString &hf : wordDir.entryList(QStringList{QStringLiteral("header*.xml"), QStringLiteral("footer*.xml")}, QDir::Files)) {
        headersFootersFiles.append(hf);
    }

    cleanup();

    QJsonObject res{
        {"plot_id", reportedPlotId},
        {"total_body_elements", bodyElems.size()},
        {"sections_count", sectionsCount},
        {"has_track_changes", hasTrackChanges},
        {"headers_footers_files", headersFootersFiles},
        {"outline", outlineJson},
        {"tables", tablesJson},
        {"elements", elementsJson},
        {"elements_truncated", bodyElems.size() > elementsJson.size()}
    };
    if (!docPropsJson.isEmpty()) res.insert("doc_properties", docPropsJson);
    if (!sdtJson.isEmpty()) res.insert("content_controls", sdtJson);
    if (!commentsJson.isEmpty()) res.insert("existing_comments", commentsJson);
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
        if (!f.open(QIODevice::ReadOnly) || !hdom.setContent(&f, QDomDocument::ParseOption::PreserveSpacingOnlyNodes)) continue;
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
    int nextCommentId = 0;
    const QDomNodeList existingCm = cRoot.elementsByTagName(QStringLiteral("w:comment"));
    for (int i = 0; i < existingCm.count(); ++i) {
        nextCommentId = qMax(nextCommentId, existingCm.at(i).toElement().attribute(QStringLiteral("w:id")).toInt() + 1);
    }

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
                    if (!hasTextField) {
                        stats.warnings.append(QStringLiteral("edit_table_cells: не указано поле text для ячейки (%1,%2) таблицы #%3 — ячейка не изменена.")
                                                  .arg(row).arg(col).arg(tIdx));
                        done = true;
                        break;
                    }
                    setCellTextPreservingStyle(docDom, tc, newCellText);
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
        int nextRevId = 100;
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
        if (!f.open(QIODevice::ReadOnly) || !baseDom.setContent(&f, QDomDocument::ParseOption::PreserveSpacingOnlyNodes)) {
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
            if (sf.open(QIODevice::ReadOnly)) srcDom.setContent(&sf, QDomDocument::ParseOption::PreserveSpacingOnlyNodes);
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
