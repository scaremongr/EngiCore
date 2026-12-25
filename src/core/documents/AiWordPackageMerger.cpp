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
#include <QSet>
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
    QHash<QString, QString> footnoteIds;
    QHash<QString, QString> commentIds;
    QHash<QString, QString> bookmarkIds;
    AiOoxmlIdAllocator *idAlloc = nullptr;
    int remappedDrawings = 0;
};

void remapElementTree(QDomElement &el, RemapMaps &maps)
{
    if (el.isNull()) return;
    const QString lt = mpLocalTag(el);

    // 1. Remap r:* relationship attributes on any element (blip r:embed, hyperlink r:id, headerReference r:id, etc.)
    {
        const QDomNamedNodeMap attrs = el.attributes();
        QList<QPair<QString, QString>> updates;
        for (int i = 0; i < attrs.count(); ++i) {
            const QDomAttr a = attrs.item(i).toAttr();
            const QString n = a.name();
            if (n == QLatin1String("r:id") || n == QLatin1String("r:embed") ||
                n == QLatin1String("r:link") || n == QLatin1String("r:dm") ||
                n == QLatin1String("r:lo") || n == QLatin1String("r:qs") ||
                n == QLatin1String("r:cs")) {
                if (maps.relIds.contains(a.value())) {
                    updates.append({n, maps.relIds.value(a.value())});
                }
            }
        }
        for (const auto &u : updates) {
            el.setAttribute(u.first, u.second);
        }
    }

    // 2. Styles
    if (lt == QLatin1String("pStyle") || lt == QLatin1String("rStyle") ||
        lt == QLatin1String("tblStyle") || lt == QLatin1String("basedOn") ||
        lt == QLatin1String("next") || lt == QLatin1String("link")) {
        const QString val = mpAttrLocal(el, QStringLiteral("val"));
        if (maps.styleIds.contains(val)) {
            mpSetAttrLocal(el, QStringLiteral("val"), QStringLiteral("w:val"), maps.styleIds.value(val));
        }
    }

    // 3. Numbering numId
    if (lt == QLatin1String("numId")) {
        const QString val = mpAttrLocal(el, QStringLiteral("val"));
        if (maps.numIds.contains(val)) {
            mpSetAttrLocal(el, QStringLiteral("val"), QStringLiteral("w:val"), maps.numIds.value(val));
        }
    }

    // 4. Footnotes
    if (lt == QLatin1String("footnoteReference") || lt == QLatin1String("footnoteRef")) {
        const QString id = mpAttrLocal(el, QStringLiteral("id"));
        if (maps.footnoteIds.contains(id)) {
            mpSetAttrLocal(el, QStringLiteral("id"), QStringLiteral("w:id"), maps.footnoteIds.value(id));
        }
    }

    // 5. Comments
    if (lt == QLatin1String("commentRangeStart") || lt == QLatin1String("commentRangeEnd") ||
        lt == QLatin1String("commentReference") || lt == QLatin1String("comment")) {
        const QString id = mpAttrLocal(el, QStringLiteral("id"));
        if (maps.commentIds.contains(id)) {
            mpSetAttrLocal(el, QStringLiteral("id"), QStringLiteral("w:id"), maps.commentIds.value(id));
        }
    }

    // 6. Drawings wp:docPr / pic:cNvPr unique IDs
    if (lt == QLatin1String("docPr") || lt == QLatin1String("cNvPr")) {
        if (maps.idAlloc) {
            const qint64 freshId = maps.idAlloc->nextDrawingId();
            el.setAttribute(QStringLiteral("id"), QString::number(freshId));
            if (lt == QLatin1String("docPr")) ++maps.remappedDrawings;
        }
    }

    // 7. Bookmarks unique IDs
    if (lt == QLatin1String("bookmarkStart") || lt == QLatin1String("bookmarkEnd")) {
        const QString oldBm = mpAttrLocal(el, QStringLiteral("id"));
        if (!oldBm.isEmpty() && maps.idAlloc) {
            if (!maps.bookmarkIds.contains(oldBm)) {
                maps.bookmarkIds.insert(oldBm, QString::number(maps.idAlloc->nextBookmarkId()));
            }
            mpSetAttrLocal(el, QStringLiteral("id"), QStringLiteral("w:id"), maps.bookmarkIds.value(oldBm));
        }
    }

    for (QDomElement ch = el.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        remapElementTree(ch, maps);
    }
}

bool hasUnsupportedComplexMergeObjects(const AiOoxmlPackage &pkg, QString &reasonOut)
{
    for (const QString &p : pkg.partPaths()) {
        const QString low = p.toLower();
        if (low.startsWith(QLatin1String("word/charts/"))) {
            reasonOut = QStringLiteral("unsupported_complex_merge_chart:%1").arg(p);
            return true;
        }
        if (low.startsWith(QLatin1String("word/diagrams/"))) {
            reasonOut = QStringLiteral("unsupported_complex_merge_smartart:%1").arg(p);
            return true;
        }
        if (low.startsWith(QLatin1String("word/embeddings/"))) {
            reasonOut = QStringLiteral("unsupported_complex_merge_ole:%1").arg(p);
            return true;
        }
    }
    return false;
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
            if (hasUnsupportedComplexMergeObjects(pkg, complexReason)) {
                resOut.error = QStringLiteral("Сложное неподдерживаемое слияние остановлено до записи (%1): %2")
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

    // 2. Load Base (input 0) DOMs
    const AiOoxmlPackage &basePkg = inputs.first();
    QHash<QString, QByteArray> partMap;
    for (const QString &p : basePkg.partPaths()) {
        partMap.insert(p, basePkg.partBytes(p));
    }

    QString domErr;
    QDomDocument ctDom, baseDocDom, baseRelsDom, baseStylesDom, baseNumDom, baseFootDom, baseCommentsDom;
    if (!parseMpDomStrict(partMap.value(QStringLiteral("[Content_Types].xml")), ctDom, &domErr) ||
        !parseMpDomStrict(partMap.value(QStringLiteral("word/document.xml")), baseDocDom, &domErr)) {
        resOut.error = domErr;
        return false;
    }

    auto loadOrInit = [&](const QString &part, const QString &fallbackXml, QDomDocument &domOut) -> bool {
        if (partMap.contains(part)) return parseMpDomStrict(partMap.value(part), domOut, &domErr);
        return parseMpDomStrict(fallbackXml.toUtf8(), domOut, &domErr);
    };

    if (!loadOrInit(QStringLiteral("word/_rels/document.xml.rels"),
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>"),
                    baseRelsDom) ||
        !loadOrInit(QStringLiteral("word/styles.xml"),
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"),
                    baseStylesDom) ||
        !loadOrInit(QStringLiteral("word/numbering.xml"),
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"),
                    baseNumDom) ||
        !loadOrInit(QStringLiteral("word/footnotes.xml"),
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w:footnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"),
                    baseFootDom) ||
        !loadOrInit(QStringLiteral("word/comments.xml"),
                    QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                                   "<w:comments xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"/>"),
                    baseCommentsDom)) {
        resOut.error = domErr;
        return false;
    }

    // Track base IDs and part usage
    AiOoxmlIdAllocator idAlloc;
    idAlloc.scanPackage(basePkg);

    int maxRid = scanMaxRid(baseRelsDom);
    QSet<QString> usedStyleIds;
    for (QDomElement ch = baseStylesDom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) == QLatin1String("style")) {
            const QString sid = mpAttrLocal(ch, QStringLiteral("styleId"));
            if (!sid.isEmpty()) usedStyleIds.insert(sid);
        }
    }

    int maxAbsNumId = 0, maxNumId = 0;
    for (QDomElement ch = baseNumDom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        const QString lt = mpLocalTag(ch);
        if (lt == QLatin1String("abstractNum")) {
            maxAbsNumId = qMax(maxAbsNumId, mpAttrLocal(ch, QStringLiteral("abstractNumId")).toInt());
        } else if (lt == QLatin1String("num")) {
            maxNumId = qMax(maxNumId, mpAttrLocal(ch, QStringLiteral("numId")).toInt());
        }
    }

    int maxFootnoteId = 0;
    for (QDomElement ch = baseFootDom.documentElement().firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
        if (mpLocalTag(ch) == QLatin1String("footnote")) {
            maxFootnoteId = qMax(maxFootnoteId, mpAttrLocal(ch, QStringLiteral("id")).toInt());
        }
    }

    bool stylesDirty = false, numDirty = false, footDirty = false, commentsDirty = false;
    QDomElement baseDocRoot = baseDocDom.documentElement();
    QDomElement baseBody = baseDocRoot.firstChildElement();
    while (!baseBody.isNull() && mpLocalTag(baseBody) != QLatin1String("body")) {
        baseBody = baseBody.nextSiblingElement();
    }
    if (baseBody.isNull()) {
        resOut.error = QStringLiteral("В базовом документе отсутствует w:body.");
        return false;
    }

    // Ensure main content-type matches requested target kind (.docx/.docm/.dotx/.dotm)
    ensureCtOverride(ctDom, QStringLiteral("/word/document.xml"), mainContentTypeForKind(outExt), true);

    // 3. Merge each secondary document (k = 1..N-1)
    for (int k = 1; k < inputs.size(); ++k) {
        if (AiToolCancellation::isCancelled()) {
            resOut.error = QStringLiteral("Слияние отменено пользователем.");
            return false;
        }
        const AiOoxmlPackage &secPkg = inputs.at(k);
        QDomDocument secDocDom;
        if (!parseMpDomStrict(secPkg.partBytes(QStringLiteral("word/document.xml")), secDocDom, &domErr)) {
            resOut.error = domErr;
            return false;
        }

        // 3a. Union xmlns attributes onto base root
        {
            const QDomNamedNodeMap secAttrs = secDocDom.documentElement().attributes();
            for (int i = 0; i < secAttrs.count(); ++i) {
                const QDomAttr a = secAttrs.item(i).toAttr();
                if (a.name().startsWith(QLatin1String("xmlns:")) && !baseDocRoot.hasAttribute(a.name())) {
                    baseDocRoot.setAttribute(a.name(), a.value());
                }
            }
        }

        RemapMaps maps;
        maps.idAlloc = &idAlloc;

        // 3b. Merge & remap word/_rels/document.xml.rels (media, headers, footers, hyperlinks, vbaProject)
        if (secPkg.hasPart(QStringLiteral("word/_rels/document.xml.rels"))) {
            QDomDocument secRelsDom;
            if (parseMpDomStrict(secPkg.partBytes(QStringLiteral("word/_rels/document.xml.rels")), secRelsDom, nullptr)) {
                for (QDomElement rel = secRelsDom.documentElement().firstChildElement();
                     !rel.isNull(); rel = rel.nextSiblingElement()) {
                    if (mpLocalTag(rel) != QLatin1String("Relationship")) continue;
                    const QString oldRid = rel.attribute(QStringLiteral("Id"));
                    const QString rType = rel.attribute(QStringLiteral("Type"));
                    const QString rTarget = rel.attribute(QStringLiteral("Target"));
                    const QString tMode = rel.attribute(QStringLiteral("TargetMode"));

                    if (rType.endsWith(QLatin1String("/vbaProject")) && secPkg.hasPart(QStringLiteral("word/vbaProject.bin"))) {
                        partMap.insert(QStringLiteral("word/vbaProject.bin"), secPkg.partBytes(QStringLiteral("word/vbaProject.bin")));
                        ensureCtDefaultExt(ctDom, QStringLiteral("bin"), QStringLiteral("application/vnd.ms-office.vbaProject"));
                        ensureSingletonDocRel(baseRelsDom, maxRid, rType, QStringLiteral("vbaProject.bin"));
                        continue;
                    }

                    if (isSingletonRelType(rType)) continue;

                    const QString newRid = allocateNextRid(baseRelsDom, maxRid);
                    maps.relIds.insert(oldRid, newRid);

                    QString newTarget = rTarget;
                    if (tMode.compare(QStringLiteral("External"), Qt::CaseInsensitive) != 0) {
                        const QString normSrcPart = AiOoxmlPackage::normalizePartPath(
                            QStringLiteral("word/") + rTarget);
                        if (secPkg.hasPart(normSrcPart)) {
                            const QFileInfo fi(normSrcPart);
                            QString dstPart;
                            if (normSrcPart.startsWith(QLatin1String("word/media/"), Qt::CaseInsensitive)) {
                                dstPart = QStringLiteral("word/media/m%1_%2").arg(k).arg(fi.fileName());
                                while (partMap.contains(dstPart)) {
                                    dstPart = QStringLiteral("word/media/m%1_%2_%3")
                                                  .arg(k).arg(maxRid).arg(fi.fileName());
                                }
                                newTarget = QStringLiteral("media/") + QFileInfo(dstPart).fileName();
                                ++resOut.remappedMediaCount;
                                const QString extLow = fi.suffix().toLower();
                                if (extLow == QLatin1String("png")) ensureCtDefaultExt(ctDom, extLow, QStringLiteral("image/png"));
                                else if (extLow == QLatin1String("jpg") || extLow == QLatin1String("jpeg")) ensureCtDefaultExt(ctDom, extLow, QStringLiteral("image/jpeg"));
                                else ensureCtDefaultExt(ctDom, extLow, secPkg.contentTypes().contentTypeForPart(normSrcPart));
                            } else {
                                dstPart = QStringLiteral("word/m%1_%2").arg(k).arg(fi.fileName());
                                while (partMap.contains(dstPart)) {
                                    dstPart = QStringLiteral("word/m%1_%2_%3").arg(k).arg(maxRid).arg(fi.fileName());
                                }
                                newTarget = QFileInfo(dstPart).fileName();
                                const QString partCt = secPkg.contentTypes().contentTypeForPart(normSrcPart);
                                if (!partCt.isEmpty()) ensureCtOverride(ctDom, QStringLiteral("/") + dstPart, partCt);
                            }
                            partMap.insert(dstPart, secPkg.partBytes(normSrcPart));
                        }
                    }

                    QDomElement newRel = baseRelsDom.createElement(QStringLiteral("Relationship"));
                    newRel.setAttribute(QStringLiteral("Id"), newRid);
                    newRel.setAttribute(QStringLiteral("Type"), rType);
                    newRel.setAttribute(QStringLiteral("Target"), newTarget);
                    if (!tMode.isEmpty()) newRel.setAttribute(QStringLiteral("TargetMode"), tMode);
                    baseRelsDom.documentElement().appendChild(newRel);
                }
            }
        }

        // 3c. Merge & remap word/styles.xml
        if (secPkg.hasPart(QStringLiteral("word/styles.xml"))) {
            QDomDocument secStylesDom;
            if (parseMpDomStrict(secPkg.partBytes(QStringLiteral("word/styles.xml")), secStylesDom, nullptr)) {
                QList<QDomElement> imported;
                for (QDomElement st = secStylesDom.documentElement().firstChildElement();
                     !st.isNull(); st = st.nextSiblingElement()) {
                    if (mpLocalTag(st) != QLatin1String("style")) continue;
                    const QString oldSid = mpAttrLocal(st, QStringLiteral("styleId"));
                    if (oldSid.isEmpty()) continue;
                    if (usedStyleIds.contains(oldSid)) {
                        const QString newSid = QStringLiteral("m%1_%2").arg(k).arg(oldSid);
                        maps.styleIds.insert(oldSid, newSid);
                        usedStyleIds.insert(newSid);
                        ++resOut.remappedStylesCount;
                    } else {
                        usedStyleIds.insert(oldSid);
                    }
                    imported.append(st);
                }
                for (const QDomElement &st : imported) {
                    QDomElement cloned = baseStylesDom.importNode(st, true).toElement();
                    const QString oldSid = mpAttrLocal(cloned, QStringLiteral("styleId"));
                    if (maps.styleIds.contains(oldSid)) {
                        mpSetAttrLocal(cloned, QStringLiteral("styleId"), QStringLiteral("w:styleId"), maps.styleIds.value(oldSid));
                    }
                    cloned.removeAttribute(QStringLiteral("w:default"));
                    remapElementTree(cloned, maps);
                    baseStylesDom.documentElement().appendChild(cloned);
                    stylesDirty = true;
                }
            }
        }

        // 3d. Merge & remap word/numbering.xml (abstractNum before num!)
        if (secPkg.hasPart(QStringLiteral("word/numbering.xml"))) {
            QDomDocument secNumDom;
            if (parseMpDomStrict(secPkg.partBytes(QStringLiteral("word/numbering.xml")), secNumDom, nullptr)) {
                QHash<QString, QString> absMap;
                QDomElement baseNumRoot = baseNumDom.documentElement();
                QDomElement firstNumEl;
                for (QDomElement ch = baseNumRoot.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
                    if (mpLocalTag(ch) == QLatin1String("num")) {
                        firstNumEl = ch;
                        break;
                    }
                }
                for (QDomElement ch = secNumDom.documentElement().firstChildElement();
                     !ch.isNull(); ch = ch.nextSiblingElement()) {
                    if (mpLocalTag(ch) != QLatin1String("abstractNum")) continue;
                    const QString oldAbs = mpAttrLocal(ch, QStringLiteral("abstractNumId"));
                    const QString newAbs = QString::number(++maxAbsNumId);
                    absMap.insert(oldAbs, newAbs);
                    QDomElement cloned = baseNumDom.importNode(ch, true).toElement();
                    mpSetAttrLocal(cloned, QStringLiteral("abstractNumId"), QStringLiteral("w:abstractNumId"), newAbs);
                    if (!firstNumEl.isNull()) baseNumRoot.insertBefore(cloned, firstNumEl);
                    else baseNumRoot.appendChild(cloned);
                    numDirty = true;
                }
                for (QDomElement ch = secNumDom.documentElement().firstChildElement();
                     !ch.isNull(); ch = ch.nextSiblingElement()) {
                    if (mpLocalTag(ch) != QLatin1String("num")) continue;
                    const QString oldNum = mpAttrLocal(ch, QStringLiteral("numId"));
                    const QString newNum = QString::number(++maxNumId);
                    maps.numIds.insert(oldNum, newNum);
                    ++resOut.remappedNumberingCount;
                    QDomElement cloned = baseNumDom.importNode(ch, true).toElement();
                    mpSetAttrLocal(cloned, QStringLiteral("numId"), QStringLiteral("w:numId"), newNum);
                    for (QDomElement sub = cloned.firstChildElement(); !sub.isNull(); sub = sub.nextSiblingElement()) {
                        if (mpLocalTag(sub) == QLatin1String("abstractNumId")) {
                            const QString oldRef = mpAttrLocal(sub, QStringLiteral("val"));
                            if (absMap.contains(oldRef)) {
                                mpSetAttrLocal(sub, QStringLiteral("val"), QStringLiteral("w:val"), absMap.value(oldRef));
                            }
                        }
                    }
                    baseNumRoot.appendChild(cloned);
                    numDirty = true;
                }
            }
        }

        // 3e. Merge & remap word/footnotes.xml (positive IDs only)
        if (secPkg.hasPart(QStringLiteral("word/footnotes.xml"))) {
            QDomDocument secFootDom;
            if (parseMpDomStrict(secPkg.partBytes(QStringLiteral("word/footnotes.xml")), secFootDom, nullptr)) {
                for (QDomElement fn = secFootDom.documentElement().firstChildElement();
                     !fn.isNull(); fn = fn.nextSiblingElement()) {
                    if (mpLocalTag(fn) != QLatin1String("footnote")) continue;
                    bool idOk = false;
                    const QString oldIdStr = mpAttrLocal(fn, QStringLiteral("id"));
                    const int oldIdNum = oldIdStr.toInt(&idOk);
                    if (!idOk || oldIdNum <= 0) continue; // skip negative/0 separators

                    const QString newIdStr = QString::number(++maxFootnoteId);
                    maps.footnoteIds.insert(oldIdStr, newIdStr);
                    ++resOut.remappedFootnotesCount;

                    QDomElement cloned = baseFootDom.importNode(fn, true).toElement();
                    mpSetAttrLocal(cloned, QStringLiteral("id"), QStringLiteral("w:id"), newIdStr);
                    remapElementTree(cloned, maps);
                    baseFootDom.documentElement().appendChild(cloned);
                    footDirty = true;
                }
            }
        }

        // 3f. Merge & remap word/comments.xml
        if (secPkg.hasPart(QStringLiteral("word/comments.xml"))) {
            QDomDocument secComDom;
            if (parseMpDomStrict(secPkg.partBytes(QStringLiteral("word/comments.xml")), secComDom, nullptr)) {
                for (QDomElement cm = secComDom.documentElement().firstChildElement();
                     !cm.isNull(); cm = cm.nextSiblingElement()) {
                    if (mpLocalTag(cm) != QLatin1String("comment")) continue;
                    const QString oldCid = mpAttrLocal(cm, QStringLiteral("id"));
                    const QString newCid = QString::number(idAlloc.nextCommentId());
                    maps.commentIds.insert(oldCid, newCid);
                    ++resOut.remappedCommentsCount;

                    QDomElement cloned = baseCommentsDom.importNode(cm, true).toElement();
                    mpSetAttrLocal(cloned, QStringLiteral("id"), QStringLiteral("w:id"), newCid);
                    remapElementTree(cloned, maps);
                    baseCommentsDom.documentElement().appendChild(cloned);
                    commentsDirty = true;
                }
            }
        }

        // 3g. Prepare section boundary on baseBody, then append remapped secondary body blocks
        QDomElement secBody = secDocDom.documentElement().firstChildElement();
        while (!secBody.isNull() && mpLocalTag(secBody) != QLatin1String("body")) {
            secBody = secBody.nextSiblingElement();
        }
        if (secBody.isNull()) continue;

        QDomElement trailingSectPr;
        for (QDomElement ch = baseBody.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            if (mpLocalTag(ch) == QLatin1String("sectPr")) trailingSectPr = ch;
        }
        if (!trailingSectPr.isNull()) {
            baseBody.removeChild(trailingSectPr);
            if (req.insertSectionBreakBetweenDocs) {
                QDomElement sbP = baseDocDom.createElement(QStringLiteral("w:p"));
                QDomElement sbPPr = baseDocDom.createElement(QStringLiteral("w:pPr"));
                sbPPr.appendChild(trailingSectPr);
                sbP.appendChild(sbPPr);
                baseBody.appendChild(sbP);
            }
        }

        for (QDomElement ch = secBody.firstChildElement(); !ch.isNull(); ch = ch.nextSiblingElement()) {
            QDomElement cloned = baseDocDom.importNode(ch, true).toElement();
            remapElementTree(cloned, maps);
            baseBody.appendChild(cloned);
        }
        resOut.remappedDrawingsCount += maps.remappedDrawings;
    }

    // 4. Finalize updated XML parts into partMap
    partMap.insert(QStringLiteral("word/document.xml"), serializeMpDomUtf8(baseDocDom));
    partMap.insert(QStringLiteral("word/_rels/document.xml.rels"), serializeMpDomUtf8(baseRelsDom));
    if (stylesDirty) {
        partMap.insert(QStringLiteral("word/styles.xml"), serializeMpDomUtf8(baseStylesDom));
        ensureCtOverride(ctDom, QStringLiteral("/word/styles.xml"),
                         QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"));
        ensureSingletonDocRel(baseRelsDom, maxRid,
                              QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles"),
                              QStringLiteral("styles.xml"));
    }
    if (numDirty) {
        partMap.insert(QStringLiteral("word/numbering.xml"), serializeMpDomUtf8(baseNumDom));
        ensureCtOverride(ctDom, QStringLiteral("/word/numbering.xml"),
                         QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml"));
        ensureSingletonDocRel(baseRelsDom, maxRid,
                              QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering"),
                              QStringLiteral("numbering.xml"));
    }
    if (footDirty) {
        partMap.insert(QStringLiteral("word/footnotes.xml"), serializeMpDomUtf8(baseFootDom));
        ensureCtOverride(ctDom, QStringLiteral("/word/footnotes.xml"),
                         QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml"));
        ensureSingletonDocRel(baseRelsDom, maxRid,
                              QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes"),
                              QStringLiteral("footnotes.xml"));
    }
    if (commentsDirty) {
        partMap.insert(QStringLiteral("word/comments.xml"), serializeMpDomUtf8(baseCommentsDom));
        ensureCtOverride(ctDom, QStringLiteral("/word/comments.xml"),
                         QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml"));
        ensureSingletonDocRel(baseRelsDom, maxRid,
                              QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments"),
                              QStringLiteral("comments.xml"));
    }
    // Re-serialize rels & content-types in case singleton rels were added above
    partMap.insert(QStringLiteral("word/_rels/document.xml.rels"), serializeMpDomUtf8(baseRelsDom));
    partMap.insert(QStringLiteral("[Content_Types].xml"), serializeMpDomUtf8(ctDom));

    QList<QPair<QString, QByteArray>> zipEntries;
    zipEntries.reserve(partMap.size());
    for (auto it = partMap.constBegin(); it != partMap.constEnd(); ++it) {
        zipEntries.append({it.key(), it.value()});
    }

    QDir().mkpath(QFileInfo(req.outputPath).absolutePath());
    if (req.overwriteDest && QFileInfo::exists(req.outputPath)) QFile::remove(req.outputPath);
    if (!AiCadOfficeEngine::writeStoreZip(req.outputPath, zipEntries)) {
        resOut.error = QStringLiteral("Не удалось записать объединённый Word-файл: %1").arg(req.outputPath);
        return false;
    }

    // 5. Re-open output and verify package audit + zero ID collisions
    AiOoxmlPackage outPkg;
    QString openErr;
    if (!outPkg.open(req.outputPath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) {
        resOut.error = openErr;
        return false;
    }
    resOut.packageAudit = outPkg.audit();
    if (!resOut.packageAudit.ok) {
        resOut.error = QStringLiteral("Объединённый пакет не прошёл аудит связей: %1")
                           .arg(resOut.packageAudit.errors.join(QStringLiteral("; ")));
        return false;
    }
    AiOoxmlIdAllocator verifyAlloc;
    verifyAlloc.scanPackage(outPkg);
    if (verifyAlloc.hasCollisions()) {
        resOut.error = QStringLiteral("После слияния обнаружены коллизии ID.");
        return false;
    }

    resOut.ok = true;
    return true;
}
