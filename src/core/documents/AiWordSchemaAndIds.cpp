#include "AiWordSchemaAndIds.h"

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QJsonValue>
#include <QPair>
#include <QXmlStreamReader>

namespace {

QString localTagName(const QDomElement &el)
{
    if (el.isNull()) return {};
    const QString loc = el.localName();
    if (!loc.isEmpty()) return loc;
    const QString t = el.tagName();
    const int colon = t.indexOf(QLatin1Char(':'));
    return colon >= 0 ? t.mid(colon + 1) : t;
}

QString attrLocal(const QDomElement &el, const QString &localName)
{
    if (el.isNull()) return {};
    const QDomNamedNodeMap attrs = el.attributes();
    for (int i = 0; i < attrs.count(); ++i) {
        const QDomAttr a = attrs.item(i).toAttr();
        const QString n = a.name();
        const int colon = n.indexOf(QLatin1Char(':'));
        const QString loc = (colon >= 0) ? n.mid(colon + 1) : n;
        if (loc == localName) return a.value();
    }
    return {};
}

QString attrStreamLocal(const QXmlStreamAttributes &attrs, const QString &localName)
{
    for (const QXmlStreamAttribute &a : attrs) {
        if (a.name().toString() == localName) {
            return a.value().toString();
        }
    }
    return {};
}

bool resolveStringAliasGroup(const QJsonObject &args,
                             const QStringList &keys,
                             const QString &groupLabel,
                             QString &valOut,
                             QStringList &usedOut,
                             QString *errOut)
{
    valOut.clear();
    QString firstKey;
    for (const QString &k : keys) {
        if (!args.contains(k) || args.value(k).isNull() || args.value(k).isUndefined()) {
            continue;
        }
        const QString v = args.value(k).toVariant().toString().trimmed();
        if (v.isEmpty()) continue;
        usedOut.append(k);
        if (valOut.isEmpty()) {
            valOut = v;
            firstKey = k;
        } else if (v != valOut) {
            if (errOut) {
                *errOut = QStringLiteral("Несовместимые алиасы поля '%1': '%2'='%3' конфликтует с '%4'='%5'.")
                              .arg(groupLabel, firstKey, valOut, k, v);
            }
            return false;
        }
    }
    return true;
}

bool resolveBoolAliasGroup(const QJsonObject &args,
                           const QStringList &keys,
                           const QString &groupLabel,
                           bool defaultVal,
                           bool &valOut,
                           QStringList &usedOut,
                           QString *errOut)
{
    valOut = defaultVal;
    bool hasAny = false;
    QString firstKey;
    for (const QString &k : keys) {
        if (!args.contains(k) || args.value(k).isNull() || args.value(k).isUndefined()) {
            continue;
        }
        if (!args.value(k).isBool()) {
            if (errOut) {
                *errOut = QStringLiteral("Поле '%1' (%2) должно иметь булево значение.")
                              .arg(k, groupLabel);
            }
            return false;
        }
        const bool b = args.value(k).toBool();
        usedOut.append(k);
        if (!hasAny) {
            valOut = b;
            firstKey = k;
            hasAny = true;
        } else if (b != valOut) {
            if (errOut) {
                *errOut = QStringLiteral("Несовместимые булевы алиасы '%1': '%2'=%3 конфликтует с '%4'=%5.")
                              .arg(groupLabel, firstKey, valOut ? QStringLiteral("true") : QStringLiteral("false"),
                                   k, b ? QStringLiteral("true") : QStringLiteral("false"));
            }
            return false;
        }
    }
    return true;
}

bool resolveIntAliasPair(const QJsonObject &obj,
                         const QString &primary,
                         const QString &alias,
                         int defaultVal,
                         int &valOut,
                         QString *errOut)
{
    const bool hasP = obj.contains(primary) && !obj.value(primary).isNull();
    const bool hasA = obj.contains(alias) && !obj.value(alias).isNull();
    if (!hasP && !hasA) {
        valOut = defaultVal;
        return true;
    }
    int pv = defaultVal;
    int av = defaultVal;
    if (hasP) {
        if (!obj.value(primary).isDouble()) {
            if (errOut) *errOut = QStringLiteral("Поле '%1' ячейки должно быть целым числом.").arg(primary);
            return false;
        }
        pv = obj.value(primary).toInt();
    }
    if (hasA) {
        if (!obj.value(alias).isDouble()) {
            if (errOut) *errOut = QStringLiteral("Поле '%1' ячейки должно быть целым числом.").arg(alias);
            return false;
        }
        av = obj.value(alias).toInt();
    }
    if (hasP && hasA && pv != av) {
        if (errOut) {
            *errOut = QStringLiteral("Конфликт алиасов ячейки: '%1'=%2 и '%3'=%4.")
                          .arg(primary).arg(pv).arg(alias).arg(av);
        }
        return false;
    }
    valOut = hasP ? pv : av;
    return true;
}

} // namespace

bool AiWordStampFields::resolveFromArgs(const QJsonObject &args,
                                        AiWordStampFields &out,
                                        QString *errOut)
{
    out = AiWordStampFields{};
    if (!resolveStringAliasGroup(args,
                                 {QStringLiteral("code"), QStringLiteral("cipher"), QStringLiteral("doc_code")},
                                 QStringLiteral("шифр документа"),
                                 out.code, out.usedAliases, errOut)) {
        return false;
    }
    if (!resolveStringAliasGroup(args,
                                 {QStringLiteral("project_name"), QStringLiteral("object_name")},
                                 QStringLiteral("наименование объекта"),
                                 out.projectName, out.usedAliases, errOut)) {
        return false;
    }
    const QString docType = args.value(QStringLiteral("doc_type")).toString().trimmed().toLower();
    const bool defaultIncludeFrame = docType.isEmpty() || docType.startsWith(QStringLiteral("gost"));
    if (!resolveBoolAliasGroup(args,
                               {QStringLiteral("include_gost_frame"), QStringLiteral("with_frame"), QStringLiteral("gost_frame")},
                               QStringLiteral("рамка ГОСТ"),
                               defaultIncludeFrame,
                               out.includeGostFrame, out.usedAliases, errOut)) {
        return false;
    }
    return true;
}

bool AiWordBlockSchemaValidator::validateTableCell(const QJsonValue &cellVal,
                                                   int rowIdx,
                                                   int colIdx,
                                                   QString *errOut)
{
    if (cellVal.isString() || cellVal.isDouble() || cellVal.isBool() || cellVal.isNull()) {
        return true;
    }
    if (!cellVal.isObject()) {
        if (errOut) {
            *errOut = QStringLiteral("Ячейка [%1,%2] таблицы должна быть строкой/числом или объектом.")
                          .arg(rowIdx).arg(colIdx);
        }
        return false;
    }
    const QJsonObject obj = cellVal.toObject();
    int colspan = 1;
    if (!resolveIntAliasPair(obj, QStringLiteral("colspan"), QStringLiteral("col_span"), 1, colspan, errOut)) {
        return false;
    }
    if (colspan < 1 || colspan > 64) {
        if (errOut) {
            *errOut = QStringLiteral("Недопустимый colspan=%1 в ячейке [%2,%3] (допустимо 1..64).")
                          .arg(colspan).arg(rowIdx).arg(colIdx);
        }
        return false;
    }
    int rowspan = 1;
    if (!resolveIntAliasPair(obj, QStringLiteral("rowspan"), QStringLiteral("row_span"), 1, rowspan, errOut)) {
        return false;
    }
    if (rowspan < 1 || rowspan > 128) {
        if (errOut) {
            *errOut = QStringLiteral("Недопустимый rowspan=%1 в ячейке [%2,%3] (допустимо 1..128).")
                          .arg(rowspan).arg(rowIdx).arg(colIdx);
        }
        return false;
    }
    const QString fillA = obj.value(QStringLiteral("fill")).toString().trimmed();
    const QString fillB = obj.value(QStringLiteral("shading")).toString().trimmed();
    if (!fillA.isEmpty() && !fillB.isEmpty() && fillA.compare(fillB, Qt::CaseInsensitive) != 0) {
        if (errOut) {
            *errOut = QStringLiteral("Конфликт заливки ячейки [%1,%2]: 'fill'='%3' и 'shading'='%4'.")
                          .arg(rowIdx).arg(colIdx).arg(fillA, fillB);
        }
        return false;
    }
    if (obj.contains(QStringLiteral("runs")) && !obj.value(QStringLiteral("runs")).isArray()) {
        if (errOut) {
            *errOut = QStringLiteral("Поле 'runs' в ячейке [%1,%2] должно быть массивом.")
                          .arg(rowIdx).arg(colIdx);
        }
        return false;
    }
    if (obj.contains(QStringLiteral("text")) &&
        !(obj.value(QStringLiteral("text")).isString() ||
          obj.value(QStringLiteral("text")).isDouble() ||
          obj.value(QStringLiteral("text")).isNull())) {
        if (errOut) {
            *errOut = QStringLiteral("Поле 'text' в ячейке [%1,%2] должно быть строкой или числом.")
                          .arg(rowIdx).arg(colIdx);
        }
        return false;
    }
    return true;
}

bool AiWordBlockSchemaValidator::validateBlock(const QJsonObject &block,
                                               int blockIndex,
                                               QString *errOut)
{
    const QString t = block.value(QStringLiteral("type")).toString().trimmed().toLower();
    if (t == QLatin1String("table") || (!t.isEmpty() && block.contains(QStringLiteral("rows")))) {
        auto checkRows = [&](const QJsonArray &rawArr) -> bool {
            QJsonArray arr = rawArr;
            if (!arr.isEmpty() && !arr.at(0).isArray() && !arr.at(0).isObject()) {
                arr = QJsonArray{QJsonValue(arr)};
            }
            for (int r = 0; r < arr.size(); ++r) {
                const QJsonValue rv = arr.at(r);
                if (rv.isArray()) {
                    const QJsonArray cells = rv.toArray();
                    for (int c = 0; c < cells.size(); ++c) {
                        if (!validateTableCell(cells.at(c), r, c, errOut)) return false;
                    }
                } else if (rv.isObject()) {
                    const QJsonObject ro = rv.toObject();
                    int c = 0;
                    for (auto it = ro.constBegin(); it != ro.constEnd(); ++it, ++c) {
                        if (!validateTableCell(it.value(), r, c, errOut)) return false;
                    }
                } else {
                    if (errOut) {
                        *errOut = QStringLiteral("Блок %1: строка %2 таблицы должна быть массивом или объектом ячеек.")
                                      .arg(blockIndex).arg(r);
                    }
                    return false;
                }
            }
            return true;
        };
        if (block.contains(QStringLiteral("rows")) && !block.value(QStringLiteral("rows")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Блок %1: поле 'rows' таблицы должно быть массивом.").arg(blockIndex);
            return false;
        }
        if (block.contains(QStringLiteral("header_rows")) && !block.value(QStringLiteral("header_rows")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Блок %1: поле 'header_rows' таблицы должно быть массивом.").arg(blockIndex);
            return false;
        }
        if (!checkRows(block.value(QStringLiteral("header_rows")).toArray())) return false;
        if (!checkRows(block.value(QStringLiteral("rows")).toArray())) return false;
    }
    return true;
}

bool AiWordBlockSchemaValidator::validateBlocksArray(const QJsonArray &blocks, QString *errOut)
{
    for (int i = 0; i < blocks.size(); ++i) {
        if (!blocks.at(i).isObject()) {
            if (errOut) *errOut = QStringLiteral("Элемент blocks[%1] должен быть объектом.").arg(i);
            return false;
        }
        if (!validateBlock(blocks.at(i).toObject(), i, errOut)) return false;
    }
    return true;
}

bool AiWordBlockSchemaValidator::validatePagesOrBlocks(const QJsonObject &args, QString *errOut)
{
    if (args.contains(QStringLiteral("blocks"))) {
        if (!validateBlocksArray(args.value(QStringLiteral("blocks")).toArray(), errOut)) {
            return false;
        }
    }
    const QJsonArray pages = args.value(QStringLiteral("pages")).toArray();
    for (int p = 0; p < pages.size(); ++p) {
        const QJsonObject po = pages.at(p).toObject();
        if (po.contains(QStringLiteral("blocks")) &&
            !validateBlocksArray(po.value(QStringLiteral("blocks")).toArray(), errOut)) {
            return false;
        }
        if (po.contains(QStringLiteral("table")) && po.value(QStringLiteral("table")).isObject()) {
            if (!validateBlock(po.value(QStringLiteral("table")).toObject(), p, errOut)) {
                return false;
            }
        }
    }
    return true;
}

QString AiOoxmlIdAllocator::scopeToString(Scope scope)
{
    switch (scope) {
    case Scope::Drawing: return QStringLiteral("drawing");
    case Scope::Comment: return QStringLiteral("comment");
    case Scope::Revision: return QStringLiteral("revision");
    case Scope::Bookmark: return QStringLiteral("bookmark");
    default: return QStringLiteral("unknown");
    }
}

void AiOoxmlIdAllocator::clear()
{
    m_maxDrawing = 0;
    m_maxComment = 0;
    m_maxRevision = 0;
    m_maxBookmark = 0;
    m_drawingLocations.clear();
    m_commentDefLocations.clear();
    m_commentRangeStartByPartAndId.clear();
    m_revisionLocations.clear();
    m_bookmarkByPartAndId.clear();
    m_usedDrawingIds.clear();
    m_usedCommentIds.clear();
    m_usedRevisionIds.clear();
    m_usedBookmarkIds.clear();
    m_collisions.clear();
}

void AiOoxmlIdAllocator::recordId(Scope scope, qint64 id, const QString &location, bool checkCollision)
{
    if (id < 0) return;

    auto addCollision = [&](QHash<qint64, QStringList> &map) {
        QStringList &locs = map[id];
        locs.append(location);
        if (checkCollision && locs.size() == 2) {
            m_collisions.append(Collision{scope, id, locs});
        } else if (checkCollision && locs.size() > 2) {
            for (Collision &col : m_collisions) {
                if (col.scope == scope && col.id == id) {
                    col.locations = locs;
                    break;
                }
            }
        }
    };

    switch (scope) {
    case Scope::Drawing:
        m_maxDrawing = qMax(m_maxDrawing, id);
        m_usedDrawingIds.insert(id);
        addCollision(m_drawingLocations);
        break;
    case Scope::Revision:
        m_maxRevision = qMax(m_maxRevision, id);
        m_usedRevisionIds.insert(id);
        addCollision(m_revisionLocations);
        break;
    case Scope::Comment:
        m_maxComment = qMax(m_maxComment, id);
        m_usedCommentIds.insert(id);
        if (checkCollision) {
            addCollision(m_commentDefLocations);
        }
        break;
    case Scope::Bookmark:
        m_maxBookmark = qMax(m_maxBookmark, id);
        m_usedBookmarkIds.insert(id);
        break;
    }
}

void AiOoxmlIdAllocator::scanXmlBytes(const QByteArray &xmlBytes, const QString &partLabel)
{
    if (xmlBytes.isEmpty()) return;

    static const QSet<QString> kRevisionTags{
        QStringLiteral("ins"), QStringLiteral("del"),
        QStringLiteral("moveFrom"), QStringLiteral("moveTo"),
        QStringLiteral("rPrChange"), QStringLiteral("pPrChange"),
        QStringLiteral("tblPrChange"), QStringLiteral("trPrChange"),
        QStringLiteral("tcPrChange"), QStringLiteral("sectPrChange")
    };

    QXmlStreamReader reader(xmlBytes);
    while (!reader.atEnd()) {
        if (reader.readNext() != QXmlStreamReader::StartElement) continue;
        const QString lt = reader.name().toString();
        const QString idStr = attrStreamLocal(reader.attributes(), QStringLiteral("id")).trimmed();
        if (idStr.isEmpty()) continue;
        bool ok = false;
        const qint64 idVal = idStr.toLongLong(&ok);
        if (!ok || idVal < 0) continue;

        const QString loc = QStringLiteral("%1:%2:%3").arg(partLabel).arg(lt).arg(reader.lineNumber());
        if (lt == QLatin1String("docPr") || lt == QLatin1String("cNvPr")) {
            recordId(Scope::Drawing, idVal, loc, true);
        } else if (kRevisionTags.contains(lt)) {
            recordId(Scope::Revision, idVal, loc, true);
        } else if (lt == QLatin1String("comment")) {
            recordId(Scope::Comment, idVal, loc, true);
        } else if (lt == QLatin1String("commentRangeStart") ||
                   lt == QLatin1String("commentRangeEnd") ||
                   lt == QLatin1String("commentReference")) {
            recordId(Scope::Comment, idVal, loc, false);
            if (lt == QLatin1String("commentRangeStart")) {
                const QString key = QStringLiteral("%1|%2").arg(partLabel.toLower()).arg(idVal);
                QStringList &locs = m_commentRangeStartByPartAndId[key];
                locs.append(loc);
                if (locs.size() == 2) {
                    m_collisions.append(Collision{Scope::Comment, idVal, locs});
                }
            }
        } else if (lt == QLatin1String("bookmarkStart")) {
            recordId(Scope::Bookmark, idVal, loc, false);
            const QString key = QStringLiteral("%1|%2").arg(partLabel.toLower()).arg(idVal);
            QStringList &locs = m_bookmarkByPartAndId[key];
            locs.append(loc);
            if (locs.size() == 2) {
                m_collisions.append(Collision{Scope::Bookmark, idVal, locs});
            }
        } else if (lt == QLatin1String("bookmarkEnd")) {
            recordId(Scope::Bookmark, idVal, loc, false);
        }
    }
}

void AiOoxmlIdAllocator::scanDom(const QDomDocument &dom, const QString &partLabel)
{
    if (dom.documentElement().isNull()) return;
    scanXmlBytes(dom.toByteArray(-1), partLabel);
}

void AiOoxmlIdAllocator::scanPackage(const AiOoxmlPackage &pkg)
{
    if (!pkg.isOpen()) return;
    const AiOoxmlPackageAudit audit = pkg.audit();
    for (const AiOoxmlPartInfo &p : audit.parts) {
        if (!p.isXml || p.isRelationships) continue;
        if (!p.partPath.startsWith(QStringLiteral("word/"), Qt::CaseInsensitive)) continue;
        scanXmlBytes(pkg.partBytes(p.partPath), p.partPath);
    }
}

void AiOoxmlIdAllocator::scanWorkDir(const QString &workDir)
{
    const QDir wordDir(workDir + QStringLiteral("/word"));
    if (!wordDir.exists()) return;
    const QStringList xmlFiles = wordDir.entryList(QStringList{QStringLiteral("*.xml")}, QDir::Files, QDir::Name);
    for (const QString &name : xmlFiles) {
        QFile f(wordDir.filePath(name));
        if (f.open(QIODevice::ReadOnly)) {
            scanXmlBytes(f.readAll(), QStringLiteral("word/") + name);
        }
    }
}

qint64 AiOoxmlIdAllocator::maxId(Scope scope) const
{
    switch (scope) {
    case Scope::Drawing: return m_maxDrawing;
    case Scope::Comment: return m_maxComment;
    case Scope::Revision: return m_maxRevision;
    case Scope::Bookmark: return m_maxBookmark;
    default: return 0;
    }
}

qint64 AiOoxmlIdAllocator::nextDrawingId()
{
    qint64 cand = qMax<qint64>(1, m_maxDrawing + 1);
    while (m_usedDrawingIds.contains(cand)) cand++;
    m_usedDrawingIds.insert(cand);
    m_maxDrawing = qMax(m_maxDrawing, cand);
    return cand;
}

qint64 AiOoxmlIdAllocator::nextCommentId()
{
    qint64 cand = qMax<qint64>(1, m_maxComment + 1);
    while (m_usedCommentIds.contains(cand) || m_usedRevisionIds.contains(cand)) cand++;
    m_usedCommentIds.insert(cand);
    m_maxComment = qMax(m_maxComment, cand);
    return cand;
}

qint64 AiOoxmlIdAllocator::nextRevisionId()
{
    qint64 cand = qMax<qint64>(1, m_maxRevision + 1);
    while (m_usedRevisionIds.contains(cand) || m_usedCommentIds.contains(cand)) cand++;
    m_usedRevisionIds.insert(cand);
    m_maxRevision = qMax(m_maxRevision, cand);
    return cand;
}

qint64 AiOoxmlIdAllocator::nextBookmarkId()
{
    qint64 cand = qMax<qint64>(1, m_maxBookmark + 1);
    while (m_usedBookmarkIds.contains(cand)) cand++;
    m_usedBookmarkIds.insert(cand);
    m_maxBookmark = qMax(m_maxBookmark, cand);
    return cand;
}
