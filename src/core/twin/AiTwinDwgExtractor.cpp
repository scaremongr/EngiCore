#include "AiTwinDwgExtractor.h"
#include "../AiDwgEngine.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

QString sanitizeToken(QString s, const QString &fallback)
{
    s = s.trimmed();
    s.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_-]+")), QStringLiteral("_"));
    while (s.contains(QStringLiteral("__"))) {
        s.replace(QStringLiteral("__"), QStringLiteral("_"));
    }
    while (s.startsWith(QLatin1Char('_'))) s.remove(0, 1);
    while (s.endsWith(QLatin1Char('_'))) s.chop(1);
    if (s.size() > 48) s = s.left(48);
    return s.isEmpty() ? fallback : s;
}

QString inferLevelFromFilename(const QString &path, const QString &fallbackLevel)
{
    const QString base = QFileInfo(path).completeBaseName().toLower();
    static const QRegularExpression reFloor(QStringLiteral("(?:^|[^0-9])(l|f|fl|floor|et|эт|этаж|plan_?)([1-9])(?:$|[^0-9])|([1-9])(?:f|эт|этаж)(?:$|[^a-zа-я0-9])"));
    const QRegularExpressionMatch m = reFloor.match(base);
    if (m.hasMatch()) {
        QString num = m.captured(2);
        if (num.isEmpty()) num = m.captured(3);
        if (!num.isEmpty()) {
            return QStringLiteral("L%1").arg(num);
        }
    }
    if (base.contains(QLatin1String("_2f")) || base.contains(QLatin1String("l2")) ||
        base.contains(QLatin1String("plan_2")) || base.contains(QLatin1String("этаж_2"))) {
        return QStringLiteral("L2");
    }
    if (base.contains(QLatin1String("_3f")) || base.contains(QLatin1String("l3")) ||
        base.contains(QLatin1String("plan_3")) || base.contains(QLatin1String("этаж_3"))) {
        return QStringLiteral("L3");
    }
    return fallbackLevel.trimmed().isEmpty() ? QStringLiteral("L1") : fallbackLevel.trimmed();
}

int levelRankFromId(const QString &levelId)
{
    static const QRegularExpression re(QStringLiteral("(\\d+)"));
    const QRegularExpressionMatch m = re.match(levelId);
    if (m.hasMatch()) {
        bool ok = false;
        const int v = m.captured(1).toInt(&ok);
        if (ok) return v;
    }
    return 1;
}

QString inferArtifactKind(const QString &path, const QJsonObject &payload, const QString &discipline)
{
    const QString base = QFileInfo(path).completeBaseName().toLower();
    const QString disc = discipline.trimmed().toLower();
    if (base.contains(QLatin1String("razrez")) || base.contains(QLatin1String("section")) || base.contains(QLatin1String("разрез"))) {
        return QStringLiteral("dwg_section");
    }
    if (base.contains(QLatin1String("facade")) || base.contains(QLatin1String("fasad")) || base.contains(QLatin1String("фасад"))) {
        return QStringLiteral("dwg_elevation");
    }
    if (base.contains(QLatin1String("spec")) || base.contains(QLatin1String("boq")) || base.contains(QLatin1String("специф"))) {
        return QStringLiteral("dwg_spec");
    }
    if (base.contains(QLatin1String("eom")) || base.contains(QLatin1String("ov")) || base.contains(QLatin1String("vk")) ||
        disc == QLatin1String("eom") || disc == QLatin1String("mep")) {
        return QStringLiteral("dwg_plan");
    }
    const QJsonArray tables = payload.value(QStringLiteral("tables")).toArray();
    const QJsonArray rooms = payload.value(QStringLiteral("rooms")).toArray();
    const QJsonObject datums = payload.value(QStringLiteral("datums")).toObject();
    if (!tables.isEmpty() && rooms.isEmpty() &&
        datums.value(QStringLiteral("x")).toArray().isEmpty() &&
        datums.value(QStringLiteral("y")).toArray().isEmpty()) {
        return QStringLiteral("dwg_spec");
    }
    return QStringLiteral("dwg_plan");
}

QString computeFileSha256(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QString();
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) return QString();
    return QString::fromLatin1(hash.result().toHex());
}

QString resolveRelativeProjectRoot(const AiTwinDwgExtractionOptions &opts)
{
    QString root = opts.projectRoot.trimmed();
    if (!root.isEmpty()) {
        return QFileInfo(root).absoluteFilePath();
    }
    const QString out = opts.outputPath.trimmed();
    if (!out.isEmpty()) {
        const QDir outDir = QFileInfo(out).absoluteDir();
        if (outDir.dirName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0) {
            return QFileInfo(outDir.absolutePath()).absolutePath();
        }
        return outDir.absolutePath();
    }
    return QString();
}

QString makeArtifactPath(const QString &sourcePath, const QString &baseRoot)
{
    const QString absSrc = QFileInfo(sourcePath).absoluteFilePath();
    if (!baseRoot.isEmpty()) {
        QString cleanRoot = QDir::cleanPath(baseRoot);
        if (!cleanRoot.endsWith(QLatin1Char('/'))) cleanRoot += QLatin1Char('/');
        const QString cleanSrc = QDir::cleanPath(absSrc);
#ifdef Q_OS_WIN
        const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
        const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif
        if (cleanSrc.startsWith(cleanRoot, cs)) {
            return QDir(baseRoot).relativeFilePath(absSrc).replace(QLatin1Char('\\'), QLatin1Char('/'));
        }
    }
    return absSrc.trimmed().replace(QLatin1Char('\\'), QLatin1Char('/'));
}

struct DatumItem
{
    QString id;
    double coordMm = 0.0;
    QString sourceFile;
};

void enrichRoomsFromTables(const QJsonObject &payload, QJsonArray &roomsInOut)
{
    const QJsonArray tables = payload.value(QStringLiteral("tables")).toArray();
    if (tables.isEmpty()) return;

    struct ExplicationRow
    {
        QString number;
        QString name;
        double areaM2 = 0.0;
    };
    QList<ExplicationRow> exRows;
    for (const QJsonValue &tv : tables) {
        const QJsonObject tObj = tv.toObject();
        const QString title = tObj.value(QStringLiteral("title")).toString().toLower();
        const QJsonArray rows = tObj.value(QStringLiteral("rows")).toArray();
        if (rows.isEmpty()) continue;

        bool looksLikeExplication = title.contains(QLatin1String("экспликац")) || title.contains(QLatin1String("помещ"));
        int numCol = 0;
        int nameCol = 1;
        int areaCol = 2;
        int startRow = 0;

        for (int r = 0; r < std::min<int>(3, rows.size()); ++r) {
            const QJsonArray row = rows.at(r).toArray();
            for (int c = 0; c < row.size(); ++c) {
                const QString cell = row.at(c).toString().trimmed().toLower();
                if (cell.contains(QLatin1String("номер")) || cell == QLatin1String("№") || cell == QLatin1String("num")) {
                    numCol = c;
                    looksLikeExplication = true;
                    startRow = r + 1;
                } else if (cell.contains(QLatin1String("наимен")) || cell.contains(QLatin1String("name"))) {
                    nameCol = c;
                    looksLikeExplication = true;
                    startRow = r + 1;
                } else if (cell.contains(QLatin1String("площ")) || cell.contains(QLatin1String("area"))) {
                    areaCol = c;
                    looksLikeExplication = true;
                    startRow = r + 1;
                }
            }
        }
        if (!looksLikeExplication) continue;

        for (int r = startRow; r < rows.size(); ++r) {
            const QJsonArray row = rows.at(r).toArray();
            if (row.size() <= std::max({numCol, nameCol, areaCol})) continue;
            const QString num = row.at(numCol).toString().trimmed();
            const QString name = row.at(nameCol).toString().trimmed();
            if (num.isEmpty() && name.isEmpty()) continue;
            if (name.toLower().contains(QLatin1String("итого"))) continue;
            QString areaStr = row.at(areaCol).toString().trimmed().replace(QLatin1Char(','), QLatin1Char('.'));
            static const QRegularExpression numRe(QStringLiteral("\\d+(?:\\.\\d+)?"));
            const QRegularExpressionMatch am = numRe.match(areaStr);
            double area = am.hasMatch() ? am.captured(0).toDouble() : 0.0;
            if (!name.isEmpty()) {
                exRows.append(ExplicationRow{num, name, area});
            }
        }
    }

    if (exRows.isEmpty()) return;

    for (int i = 0; i < roomsInOut.size(); ++i) {
        QJsonObject rObj = roomsInOut.at(i).toObject();
        const QString rNum = rObj.value(QStringLiteral("number")).toString().trimmed();
        const QString rName = rObj.value(QStringLiteral("name")).toString().trimmed();
        double rArea = rObj.value(QStringLiteral("area_m2")).toDouble(0.0);
        for (const ExplicationRow &er : exRows) {
            const bool matchNum = (!rNum.isEmpty() && !er.number.isEmpty() && rNum.compare(er.number, Qt::CaseInsensitive) == 0);
            const bool matchName = (!rName.isEmpty() && !er.name.isEmpty() && rName.compare(er.name, Qt::CaseInsensitive) == 0);
            if (matchNum || matchName) {
                if (rName.isEmpty() && !er.name.isEmpty()) rObj.insert(QStringLiteral("name"), er.name);
                if (rNum.isEmpty() && !er.number.isEmpty()) rObj.insert(QStringLiteral("number"), er.number);
                if (rArea <= 0.0 && er.areaM2 > 0.0) rObj.insert(QStringLiteral("area_m2"), er.areaM2);
                roomsInOut[i] = rObj;
                break;
            }
        }
    }

    if (roomsInOut.isEmpty()) {
        for (const ExplicationRow &er : exRows) {
            roomsInOut.append(QJsonObject{
                {QStringLiteral("number"), er.number},
                {QStringLiteral("name"), er.name},
                {QStringLiteral("area_m2"), er.areaM2},
                {QStringLiteral("has_bounds_mm"), false},
                {QStringLiteral("source"), QStringLiteral("explication_table")}
            });
        }
    }
}

} // namespace

QJsonObject AiTwinDwgExtractionResult::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error"), error},
        {QStringLiteral("twin_json"), twinJson},
        {QStringLiteral("source_summaries"), sourceSummaries},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("stats"), QJsonObject{
            {QStringLiteral("sources_count"), sourceSummaries.size()},
            {QStringLiteral("grid_x_count"), ir.grid.x.size()},
            {QStringLiteral("grid_y_count"), ir.grid.y.size()},
            {QStringLiteral("levels_count"), ir.levels.size()},
            {QStringLiteral("rooms_count"), ir.rooms.size()},
            {QStringLiteral("nodes_count"), ir.nodes.size()},
            {QStringLiteral("artifacts_count"), ir.artifacts.size()}
        }}
    };
    if (!writtenPath.isEmpty()) {
        obj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(writtenPath));
    }
    return obj;
}

AiTwinDwgExtractionResult AiTwinDwgExtractor::extractFromFiles(
    const QStringList &dwgPaths,
    const AiTwinDwgExtractionOptions &opts)
{
    AiTwinDwgExtractionResult res;
    if (dwgPaths.isEmpty()) {
        res.error = QStringLiteral("Не указаны пути к файлам DWG для извлечения (extract_twin_from_dwg).");
        return res;
    }

    QStringList cleanPaths;
    cleanPaths.reserve(dwgPaths.size());
    for (const QString &raw : dwgPaths) {
        const QString p = raw.trimmed();
        if (p.isEmpty()) {
            res.error = QStringLiteral("Передан пустой путь DWG в extract_twin_from_dwg.");
            return res;
        }
        const QFileInfo fi(p);
        if (!fi.exists() || !fi.isFile()) {
            res.error = QStringLiteral("Файл DWG не найден: %1").arg(QDir::toNativeSeparators(p));
            return res;
        }
        cleanPaths.append(fi.absoluteFilePath());
    }

    QList<QJsonObject> payloads;
    payloads.reserve(cleanPaths.size());
    for (const QString &p : cleanPaths) {
        const QJsonObject rawResp = AiDwgEngine::extractTwinFromDwg(p);
        if (!rawResp.value(QStringLiteral("ok")).toBool(false)) {
            res.error = rawResp.value(QStringLiteral("error")).toString(
                QStringLiteral("Ошибка извлечения данных из DWG: %1").arg(QDir::toNativeSeparators(p)));
            return res;
        }
        payloads.append(rawResp.value(QStringLiteral("result")).toObject());
    }

    return mergeExtractedPayloads(payloads, cleanPaths, opts);
}

AiTwinDwgExtractionResult AiTwinDwgExtractor::mergeExtractedPayloads(
    const QList<QJsonObject> &extractedPayloads,
    const QStringList &sourcePaths,
    const AiTwinDwgExtractionOptions &opts)
{
    AiTwinDwgExtractionResult res;
    if (extractedPayloads.isEmpty()) {
        res.error = QStringLiteral("Список извлечённых DWG-данных пуст.");
        return res;
    }
    if (!sourcePaths.isEmpty() && sourcePaths.size() != extractedPayloads.size()) {
        res.error = QStringLiteral("Несоответствие количества путей (%1) и извлечённых DWG-структур (%2).")
                        .arg(sourcePaths.size()).arg(extractedPayloads.size());
        return res;
    }

    AiBuildingIr ir;
    ir.schemaVersion = AiBuildingIr::kSupportedSchemaVersion;
    ir.usesTwoLayerLayout = true;
    ir.project.units = QStringLiteral("mm");
    ir.project.standardsProfile = QStringLiteral("RU_GOST");

    QString foundCode = opts.projectCode.trimmed();
    QString foundName = opts.projectName.trimmed();
    QString foundStage = opts.stage.trimmed();

    QList<DatumItem> rawX;
    QList<DatumItem> rawY;
    QHash<QString, QList<QPair<double, QString>>> xLabelCoords;
    QHash<QString, QList<QPair<double, QString>>> yLabelCoords;

    QSet<QString> globalUsedIds;
    QHash<QString, AiBuildingLevel> levelMap;
    QStringList levelOrder;

    QSet<QString> seenRoomKeys;
    int totalRoomsExtracted = 0;
    int totalContoursExtracted = 0;
    int totalTablesExtracted = 0;
    int totalBlockGroups = 0;

    const QString baseRoot = resolveRelativeProjectRoot(opts);
    const QString fallbackLevel = opts.levelId.trimmed().isEmpty() ? QStringLiteral("L1") : opts.levelId.trimmed();

    for (int idx = 0; idx < extractedPayloads.size(); ++idx) {
        const QJsonObject payload = extractedPayloads.at(idx);
        QString srcPath = idx < sourcePaths.size() ? sourcePaths.at(idx) : payload.value(QStringLiteral("file_path")).toString();
        if (srcPath.trimmed().isEmpty()) {
            srcPath = QStringLiteral("sheet_%1.dwg").arg(idx + 1);
        }
        const QString srcName = QFileInfo(srcPath).fileName();

        const QJsonObject meta = payload.value(QStringLiteral("project_meta")).toObject();
        if (foundCode.isEmpty()) foundCode = meta.value(QStringLiteral("code")).toString().trimmed();
        if (foundName.isEmpty()) {
            foundName = meta.value(QStringLiteral("name")).toString().trimmed();
            if (foundName.isEmpty()) foundName = meta.value(QStringLiteral("title")).toString().trimmed();
        }
        if (foundStage.isEmpty()) foundStage = meta.value(QStringLiteral("stage")).toString().trimmed();

        const QString sheetLevel = (opts.levelId.trimmed().isEmpty() || extractedPayloads.size() > 1)
            ? inferLevelFromFilename(srcPath, fallbackLevel)
            : fallbackLevel;
        if (!levelMap.contains(normKey(sheetLevel))) {
            AiBuildingLevel lvl;
            lvl.id = sheetLevel;
            const int rank = levelRankFromId(sheetLevel);
            lvl.name = QStringLiteral("Этаж %1").arg(rank);
            lvl.elevationMm = (rank - 1) * 3300.0;
            lvl.slabThicknessMm = 200.0;
            lvl.clearHeightMm = 3000.0;
            levelMap.insert(normKey(sheetLevel), lvl);
            levelOrder.append(sheetLevel);
        }

        const QJsonObject datums = payload.value(QStringLiteral("datums")).toObject();
        const QJsonArray dxArr = datums.value(QStringLiteral("x")).toArray();
        for (const QJsonValue &xv : dxArr) {
            const QJsonObject xo = xv.toObject();
            const QString id = xo.value(QStringLiteral("id")).toString().trimmed();
            const double coord = xo.value(QStringLiteral("coord_mm")).toDouble(std::numeric_limits<double>::quiet_NaN());
            if (id.isEmpty() || !std::isfinite(coord)) continue;
            rawX.append(DatumItem{id, coord, srcName});
            xLabelCoords[normKey(id)].append(qMakePair(coord, srcName));
        }

        const QJsonArray dyArr = datums.value(QStringLiteral("y")).toArray();
        for (const QJsonValue &yv : dyArr) {
            const QJsonObject yo = yv.toObject();
            const QString id = yo.value(QStringLiteral("id")).toString().trimmed();
            const double coord = yo.value(QStringLiteral("coord_mm")).toDouble(std::numeric_limits<double>::quiet_NaN());
            if (id.isEmpty() || !std::isfinite(coord)) continue;
            rawY.append(DatumItem{id, coord, srcName});
            yLabelCoords[normKey(id)].append(qMakePair(coord, srcName));
        }

        QJsonArray roomsArr = payload.value(QStringLiteral("rooms")).toArray();
        enrichRoomsFromTables(payload, roomsArr);
        for (int ri = 0; ri < roomsArr.size(); ++ri) {
            const QJsonObject ro = roomsArr.at(ri).toObject();
            QString rNum = ro.value(QStringLiteral("number")).toString().trimmed();
            QString rName = ro.value(QStringLiteral("name")).toString().trimmed();
            if (rNum.isEmpty() && rName.isEmpty()) continue;

            const QString dedupKey = normKey(sheetLevel) + QLatin1Char('|') + normKey(rNum.isEmpty() ? rName : rNum);
            if (seenRoomKeys.contains(dedupKey)) {
                continue;
            }
            seenRoomKeys.insert(dedupKey);

            AiBuildingRoom room;
            QString baseRoomId = QStringLiteral("R_%1_%2")
                .arg(sanitizeToken(sheetLevel, QStringLiteral("L1")),
                     sanitizeToken(rNum.isEmpty() ? QString::number(totalRoomsExtracted + 1) : rNum, QStringLiteral("1")));
            QString candId = baseRoomId;
            int suffix = 2;
            while (globalUsedIds.contains(normKey(candId))) {
                candId = QStringLiteral("%1_%2").arg(baseRoomId).arg(suffix++);
            }
            globalUsedIds.insert(normKey(candId));

            room.id = candId;
            room.number = rNum.isEmpty() ? QString::number(totalRoomsExtracted + 1) : rNum;
            room.name = rName.isEmpty() ? QStringLiteral("Помещение %1").arg(room.number) : rName;
            room.level = sheetLevel;

            const QJsonArray bArr = ro.value(QStringLiteral("bounds_mm")).toArray();
            if (ro.value(QStringLiteral("has_bounds_mm")).toBool(false) && bArr.size() == 4) {
                const double x0 = bArr.at(0).toDouble();
                const double y0 = bArr.at(1).toDouble();
                const double x1 = bArr.at(2).toDouble();
                const double y1 = bArr.at(3).toDouble();
                if (std::isfinite(x0) && std::isfinite(y0) && std::isfinite(x1) && std::isfinite(y1) &&
                    x1 > x0 + 1.0 && y1 > y0 + 1.0) {
                    room.hasBoundsMm = true;
                    room.boundsMm = AiRectMm{x0, y0, x1, y1};
                }
            }
            if (ro.value(QStringLiteral("polygon_mm")).isArray()) {
                for (const QJsonValue &pv : ro.value(QStringLiteral("polygon_mm")).toArray()) {
                    const QJsonArray xy = pv.toArray();
                    if (xy.size() >= 2) {
                        room.polygonMm.append(AiPoint2dMm{xy.at(0).toDouble(), xy.at(1).toDouble()});
                    }
                }
            }
            double area = ro.value(QStringLiteral("area_m2")).toDouble(0.0);
            if (area > 0.0 && (room.hasBoundsMm || room.hasPolygonMm())) {
                const double calcArea = room.hasPolygonMm() ? room.polygonAreaM2() : room.boundsMm.areaM2();
                const double relDiff = std::abs(area - calcArea) / std::max(calcArea, 1e-9);
                if (relDiff > 0.45) {
                    res.warnings.append(
                        QStringLiteral("%1: площадь контура помещения '%2' (%3 м²) расходится с маркой (%4 м²); привязка границ снята.")
                            .arg(srcName, room.number).arg(calcArea, 0, 'f', 2).arg(area, 0, 'f', 2));
                    room.hasBoundsMm = false;
                    room.boundsMm = AiRectMm{};
                    room.polygonMm.clear();
                }
            } else if (area <= 0.0 && (room.hasBoundsMm || room.hasPolygonMm())) {
                area = room.hasPolygonMm() ? room.polygonAreaM2() : room.boundsMm.areaM2();
            }
            if (area <= 0.0) {
                area = 1.0;
            }
            room.areaM2 = std::round(area * 100.0) / 100.0;
            ir.rooms.append(room);
            totalRoomsExtracted++;
        }

        // Universal Layer 1 nodes from extracted block insert groups and tables
        const QJsonObject blkObj = payload.value(QStringLiteral("block_inserts")).toObject();
        const QJsonArray blkItems = blkObj.value(QStringLiteral("items")).toArray();
        for (int bi = 0; bi < blkItems.size() && ir.nodes.size() < 200; ++bi) {
            const QJsonObject b = blkItems.at(bi).toObject();
            const QString bName = b.value(QStringLiteral("name")).toString().trimmed();
            if (bName.isEmpty()) continue;
            QString nid = QStringLiteral("N_BLK_%1_%2").arg(idx + 1).arg(sanitizeToken(bName, QStringLiteral("BLK")));
            int suf = 2;
            const QString baseNid = nid;
            while (globalUsedIds.contains(normKey(nid))) {
                nid = QStringLiteral("%1_%2").arg(baseNid).arg(suf++);
            }
            globalUsedIds.insert(normKey(nid));
            ir.nodes.append(QJsonObject{
                {QStringLiteral("id"), nid},
                {QStringLiteral("kind"), QStringLiteral("block_group")},
                {QStringLiteral("level"), sheetLevel},
                {QStringLiteral("source"), srcName},
                {QStringLiteral("block_name"), bName},
                {QStringLiteral("layer"), b.value(QStringLiteral("layer")).toString()},
                {QStringLiteral("count"), b.value(QStringLiteral("count")).toInt(1)},
                {QStringLiteral("sample_positions_mm"), b.value(QStringLiteral("sample_positions_mm")).toArray()}
            });
            totalBlockGroups++;
        }

        const QJsonArray tbls = payload.value(QStringLiteral("tables")).toArray();
        totalTablesExtracted += tbls.size();
        for (int ti = 0; ti < tbls.size() && ir.nodes.size() < 240; ++ti) {
            const QJsonObject to = tbls.at(ti).toObject();
            QString nid = QStringLiteral("N_TBL_%1_%2").arg(idx + 1).arg(ti + 1);
            int suf = 2;
            const QString baseNid = nid;
            while (globalUsedIds.contains(normKey(nid))) {
                nid = QStringLiteral("%1_%2").arg(baseNid).arg(suf++);
            }
            globalUsedIds.insert(normKey(nid));
            ir.nodes.append(QJsonObject{
                {QStringLiteral("id"), nid},
                {QStringLiteral("kind"), QStringLiteral("table")},
                {QStringLiteral("level"), sheetLevel},
                {QStringLiteral("source"), srcName},
                {QStringLiteral("title"), to.value(QStringLiteral("title")).toString()},
                {QStringLiteral("row_count"), to.value(QStringLiteral("row_count")).toInt(0)},
                {QStringLiteral("col_count"), to.value(QStringLiteral("col_count")).toInt(0)}
            });
        }

        const QJsonArray contours = payload.value(QStringLiteral("closed_contours")).toArray();
        totalContoursExtracted += contours.size();

        res.sourceSummaries.append(QJsonObject{
            {QStringLiteral("file"), srcName},
            {QStringLiteral("level"), sheetLevel},
            {QStringLiteral("file_sha256"), payload.value(QStringLiteral("file_sha256")).toString()},
            {QStringLiteral("datums_x"), dxArr.size()},
            {QStringLiteral("datums_y"), dyArr.size()},
            {QStringLiteral("rooms"), roomsArr.size()},
            {QStringLiteral("closed_contours"), contours.size()},
            {QStringLiteral("block_inserts"), blkObj.value(QStringLiteral("total_count")).toInt(0)},
            {QStringLiteral("tables"), tbls.size()}
        });

        for (const QJsonValue &wv : payload.value(QStringLiteral("warnings")).toArray()) {
            const QString w = wv.toString().trimmed();
            if (!w.isEmpty()) res.warnings.append(srcName + QStringLiteral(": ") + w);
        }
    }

    // Cross-sheet axis coordinate drift warnings
    auto checkAxisDrift = [&](const QString &dirLabel, const QHash<QString, QList<QPair<double, QString>>> &labelMap) {
        for (auto it = labelMap.constBegin(); it != labelMap.constEnd(); ++it) {
            const auto &entries = it.value();
            if (entries.size() < 2) continue;
            double minC = entries.first().first;
            double maxC = entries.first().first;
            for (const auto &p : entries) {
                if (p.first < minC) minC = p.first;
                if (p.first > maxC) maxC = p.first;
            }
            if (maxC - minC > std::max(25.0, opts.datumDedupeMm)) {
                res.warnings.append(
                    QStringLiteral("Межлистовое расхождение оси %1:'%2' (%3..%4 мм).")
                        .arg(dirLabel, it.key())
                        .arg(std::round(minC))
                        .arg(std::round(maxC)));
            }
        }
    };
    checkAxisDrift(QStringLiteral("X"), xLabelCoords);
    checkAxisDrift(QStringLiteral("Y"), yLabelCoords);

    // Sort & dedupe merged datums monotonically without global ID collisions
    auto mergeDatumList = [&](QList<DatumItem> items, const QString &dirTag) -> QList<AiGridAxis> {
        std::sort(items.begin(), items.end(), [](const DatumItem &a, const DatumItem &b) {
            if (std::abs(a.coordMm - b.coordMm) > 1e-6) return a.coordMm < b.coordMm;
            return a.id < b.id;
        });
        QList<AiGridAxis> outAxes;
        const double dedupeTol = std::max(1.0, opts.datumDedupeMm);
        for (const DatumItem &it : items) {
            if (!outAxes.isEmpty() && std::abs(it.coordMm - outAxes.last().coordMm) <= dedupeTol) {
                continue;
            }
            QString cleanId = it.id.trimmed();
            if (cleanId.isEmpty() || globalUsedIds.contains(normKey(cleanId))) {
                const QString base = cleanId.isEmpty() ? dirTag : cleanId;
                int s = 2;
                QString alt = QStringLiteral("%1_%2").arg(base).arg(s++);
                while (globalUsedIds.contains(normKey(alt))) {
                    alt = QStringLiteral("%1_%2").arg(base).arg(s++);
                }
                cleanId = alt;
            }
            globalUsedIds.insert(normKey(cleanId));
            outAxes.append(AiGridAxis{cleanId, std::round(it.coordMm * 1000.0) / 1000.0});
        }
        return outAxes;
    };
    ir.grid.x = mergeDatumList(rawX, QStringLiteral("X"));
    ir.grid.y = mergeDatumList(rawY, QStringLiteral("Y"));

    // Finalize levels sorted ascending by elevation, avoiding ID clash with axes
    for (const QString &lid : levelOrder) {
        AiBuildingLevel lvl = levelMap.value(normKey(lid));
        if (globalUsedIds.contains(normKey(lvl.id))) {
            QString alt = QStringLiteral("LVL_%1").arg(lvl.id);
            int s = 2;
            while (globalUsedIds.contains(normKey(alt))) {
                alt = QStringLiteral("LVL_%1_%2").arg(lvl.id).arg(s++);
            }
            const QString oldId = lvl.id;
            lvl.id = alt;
            for (AiBuildingRoom &r : ir.rooms) {
                if (r.level == oldId) r.level = alt;
            }
        }
        globalUsedIds.insert(normKey(lvl.id));
        ir.levels.append(lvl);
    }
    std::sort(ir.levels.begin(), ir.levels.end(), [](const AiBuildingLevel &a, const AiBuildingLevel &b) {
        return a.elevationMm < b.elevationMm;
    });
    for (int i = 1; i < ir.levels.size(); ++i) {
        if (ir.levels[i].elevationMm < ir.levels[i - 1].elevationMm + 2500.0) {
            ir.levels[i].elevationMm = ir.levels[i - 1].elevationMm + 3300.0;
        }
    }

    const QString firstSrc = sourcePaths.isEmpty() ? QStringLiteral("DWG") : sourcePaths.first();
    ir.project.code = foundCode.isEmpty()
        ? sanitizeToken(QFileInfo(firstSrc).completeBaseName(), QStringLiteral("DWG-TWIN"))
        : foundCode;
    ir.project.name = foundName.isEmpty()
        ? QStringLiteral("Цифровой двойник (%1)").arg(QFileInfo(firstSrc).fileName())
        : foundName;
    ir.project.stage = foundStage.isEmpty() ? QStringLiteral("Р") : foundStage;
    if (!opts.projectId.trimmed().isEmpty()) {
        ir.parameters.insert(QStringLiteral("project_id"), opts.projectId.trimmed());
    }
    // W3-16: Map extracted paired centerline walls & snapped doors/windows into Building IR (when AEC grid/levels exist)
    int totalWallsExtracted = 0;
    int totalOpeningsExtracted = 0;
    if (!ir.grid.x.isEmpty() && !ir.grid.y.isEmpty() && !ir.levels.isEmpty()) {
        const AiGridAxis &refX = ir.grid.x.first();
        const AiGridAxis &refY = ir.grid.y.first();
        const QString defaultLevelId = ir.levels.first().id;
        QHash<int, QString> wallTypeByThick;

        auto ensureWallType = [&](double thickMm, const QString &layer) -> QString {
            const int tRound = qBound(50, static_cast<int>(std::round(thickMm / 10.0) * 10.0), 800);
            if (wallTypeByThick.contains(tRound)) return wallTypeByThick.value(tRound);
            AiWallType wt;
            wt.id = QStringLiteral("WT_EX_%1").arg(tRound);
            int suf = 2;
            const QString baseId = wt.id;
            while (globalUsedIds.contains(normKey(wt.id))) wt.id = QStringLiteral("%1_%2").arg(baseId).arg(suf++);
            globalUsedIds.insert(normKey(wt.id));
            wt.thicknessMm = static_cast<double>(tRound);
            wt.loadBearing = (tRound >= 200);
            wt.material = wt.loadBearing ? QStringLiteral("masonry") : QStringLiteral("partition");
            wt.layer = layer.isEmpty() ? QStringLiteral("IR_Стены") : layer;
            ir.wallTypes.append(wt);
            wallTypeByThick.insert(tRound, wt.id);
            return wt.id;
        };

        for (int idx = 0; idx < extractedPayloads.size(); ++idx) {
            const QJsonObject payload = extractedPayloads.at(idx);
            const QString lvlId = (idx < levelOrder.size() && !levelOrder.at(idx).isEmpty())
                ? levelOrder.at(idx) : defaultLevelId;
            QHash<QString, QString> localToGlobalWallId;
            QHash<QString, double> wallLenById;

            const QJsonArray wallsArr = payload.value(QStringLiteral("walls")).toArray();
            for (const QJsonValue &wv : wallsArr) {
                const QJsonObject wo = wv.toObject();
                const QJsonArray p1a = wo.value(QStringLiteral("p1")).toArray();
                const QJsonArray p2a = wo.value(QStringLiteral("p2")).toArray();
                if (p1a.size() < 2 || p2a.size() < 2) continue;
                const double x1 = p1a.at(0).toDouble();
                const double y1 = p1a.at(1).toDouble();
                const double x2 = p2a.at(0).toDouble();
                const double y2 = p2a.at(1).toDouble();
                const double wLen = std::hypot(x2 - x1, y2 - y1);
                if (wLen < 150.0) continue;

                const QString rawWid = wo.value(QStringLiteral("id")).toString(QStringLiteral("W%1").arg(totalWallsExtracted + 1));
                QString wid = QStringLiteral("W_%1_%2").arg(idx + 1).arg(sanitizeToken(rawWid, QStringLiteral("EX")));
                int suf = 2;
                const QString baseWid = wid;
                while (globalUsedIds.contains(normKey(wid))) wid = QStringLiteral("%1_%2").arg(baseWid).arg(suf++);
                globalUsedIds.insert(normKey(wid));

                AiBuildingWall bw;
                bw.id = wid;
                bw.level = lvlId;
                bw.type = ensureWallType(wo.value(QStringLiteral("thickness_mm")).toDouble(200.0),
                                         wo.value(QStringLiteral("layer")).toString());
                bw.from.axisX = refX.id;
                bw.from.axisY = refY.id;
                bw.from.dxMm = std::round((x1 - refX.coordMm) * 10.0) / 10.0;
                bw.from.dyMm = std::round((y1 - refY.coordMm) * 10.0) / 10.0;
                bw.from.hasDx = true;
                bw.from.hasDy = true;
                bw.to.axisX = refX.id;
                bw.to.axisY = refY.id;
                bw.to.dxMm = std::round((x2 - refX.coordMm) * 10.0) / 10.0;
                bw.to.dyMm = std::round((y2 - refY.coordMm) * 10.0) / 10.0;
                bw.to.hasDx = true;
                bw.to.hasDy = true;
                ir.walls.append(bw);
                localToGlobalWallId.insert(rawWid, wid);
                wallLenById.insert(wid, wLen);
                ++totalWallsExtracted;
            }

            // Track occupied intervals per host wall to prevent overlapping openings
            QHash<QString, QList<QPair<double, double>>> usedIntervals;
            const QJsonArray opsArr = payload.value(QStringLiteral("openings")).toArray();
            for (const QJsonValue &ov : opsArr) {
                const QJsonObject oo = ov.toObject();
                const QString localHost = oo.value(QStringLiteral("host_wall_id")).toString();
                if (!localToGlobalWallId.contains(localHost)) continue;
                const QString hostWid = localToGlobalWallId.value(localHost);
                const double wLen = wallLenById.value(hostWid);
                double off = oo.value(QStringLiteral("offset_mm")).toDouble(0.0);
                double width = oo.value(QStringLiteral("width_mm")).toDouble(900.0);
                if (width < 200.0 || off < 100.0 || off + width > wLen - 100.0) continue;

                bool overlaps = false;
                for (const auto &iv : usedIntervals.value(hostWid)) {
                    if (off < iv.second + 50.0 && off + width + 50.0 > iv.first) {
                        overlaps = true;
                        break;
                    }
                }
                if (overlaps) continue;
                usedIntervals[hostWid].append({off, off + width});

                AiBuildingOpening op;
                const QString kind = oo.value(QStringLiteral("kind")).toString(QStringLiteral("door")).toLower();
                op.id = QStringLiteral("OP_%1_%2").arg(idx + 1).arg(totalOpeningsExtracted + 1);
                int suf = 2;
                const QString baseOpId = op.id;
                while (globalUsedIds.contains(normKey(op.id))) op.id = QStringLiteral("%1_%2").arg(baseOpId).arg(suf++);
                globalUsedIds.insert(normKey(op.id));
                op.kind = (kind == QLatin1String("window")) ? QStringLiteral("window") : QStringLiteral("door");
                op.mark = (op.kind == QLatin1String("window"))
                    ? QStringLiteral("OK-%1").arg(totalOpeningsExtracted + 1)
                    : QStringLiteral("D-%1").arg(totalOpeningsExtracted + 1);
                op.hostWallId = hostWid;
                op.offsetMm = std::round(off * 10.0) / 10.0;
                op.widthMm = std::round(width * 10.0) / 10.0;
                op.heightMm = oo.value(QStringLiteral("height_mm")).toDouble(op.kind == QLatin1String("window") ? 1500.0 : 2100.0);
                op.sillMm = oo.value(QStringLiteral("sill_mm")).toDouble(op.kind == QLatin1String("window") ? 900.0 : 0.0);
                op.swing = oo.value(QStringLiteral("swing")).toString(op.kind == QLatin1String("window") ? QStringLiteral("fixed") : QStringLiteral("in_left"));
                ir.openings.append(op);
                ++totalOpeningsExtracted;
            }
        }
    }

    ir.parameters.insert(QStringLiteral("extracted_from_dwg"), true);
    ir.parameters.insert(QStringLiteral("extracted_sources_count"), extractedPayloads.size());
    ir.parameters.insert(QStringLiteral("extracted_contours_count"), totalContoursExtracted);
    ir.parameters.insert(QStringLiteral("extracted_tables_count"), totalTablesExtracted);
    ir.parameters.insert(QStringLiteral("extracted_block_groups_count"), totalBlockGroups);
    ir.parameters.insert(QStringLiteral("extracted_walls_count"), totalWallsExtracted);
    ir.parameters.insert(QStringLiteral("extracted_openings_count"), totalOpeningsExtracted);

    // Choose domain so both AEC plans (>=2 axes per direction) and bare/sparse DWGs pass validate()
    ir.domain = (ir.grid.x.size() >= 2 && ir.grid.y.size() >= 2)
        ? QStringLiteral("aec_building_v1")
        : QStringLiteral("generic");

    const QString modelSha = ir.computeModelSha256();

    QSet<QString> usedArtIds;
    QSet<QString> usedArtPaths;
    for (int idx = 0; idx < extractedPayloads.size(); ++idx) {
        const QJsonObject payload = extractedPayloads.at(idx);
        const QString srcPath = idx < sourcePaths.size()
            ? sourcePaths.at(idx)
            : payload.value(QStringLiteral("file_path")).toString();

        AiTwinArtifact art;
        QString lid = QStringLiteral("dwg_%1").arg(sanitizeToken(QFileInfo(srcPath).completeBaseName(), QString::number(idx + 1)));
        const QString baseLid = lid;
        int suf = 2;
        while (usedArtIds.contains(normKey(lid))) {
            lid = QStringLiteral("%1_%2").arg(baseLid).arg(suf++);
        }
        usedArtIds.insert(normKey(lid));
        art.logicalId = lid;

        QString artPath = makeArtifactPath(srcPath, baseRoot);
        if (usedArtPaths.contains(normKey(artPath))) {
            artPath = QStringLiteral("%1#%2").arg(artPath).arg(idx + 1);
        }
        usedArtPaths.insert(normKey(artPath));
        art.path = artPath;

        art.kind = inferArtifactKind(srcPath, payload, opts.discipline);
        art.sourceIrSha256 = modelSha;
        QString fSha = payload.value(QStringLiteral("file_sha256")).toString().trimmed().toLower();
        if (fSha.isEmpty() && !srcPath.isEmpty() && QFileInfo::exists(srcPath)) {
            fSha = computeFileSha256(srcPath);
        }
        art.fileSha256 = fSha;
        art.status = QStringLiteral("in_sync");
        ir.artifacts.append(art);
    }

    const QJsonObject outJson = ir.toJson(true);
    AiBuildingIr verifiedIr;
    QString rtErr;
    if (!AiBuildingIr::fromJson(outJson, verifiedIr, &rtErr)) {
        res.error = QStringLiteral("Внутренняя ошибка сериализации извлечённого project_twin.json: %1").arg(rtErr);
        return res;
    }

    const AiIrValidationReport valRep = verifiedIr.validate();
    if (!valRep.ok) {
        QStringList errs;
        for (int i = 0; i < std::min<int>(3, valRep.errors.size()); ++i) {
            errs.append(valRep.errors.at(i).message);
        }
        res.error = QStringLiteral("Извлечённый project_twin не прошёл валидацию (%1): %2")
                        .arg(valRep.errors.size()).arg(errs.join(QStringLiteral("; ")));
        return res;
    }

    if (opts.writeOutput) {
        const QString outPath = opts.outputPath.trimmed();
        if (outPath.isEmpty()) {
            res.error = QStringLiteral("Для записи результата требуется непустой output_path.");
            return res;
        }
        const QFileInfo fi(outPath);
        if (!fi.absoluteDir().exists() && !QDir().mkpath(fi.absolutePath())) {
            res.error = QStringLiteral("Не удалось создать каталог для output_path: %1").arg(QDir::toNativeSeparators(fi.absolutePath()));
            return res;
        }
        QSaveFile sf(fi.absoluteFilePath());
        if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            res.error = QStringLiteral("Не удалось открыть output_path для записи: %1").arg(sf.errorString());
            return res;
        }
        const QByteArray bytes = QJsonDocument(outJson).toJson(QJsonDocument::Indented);
        if (sf.write(bytes) != bytes.size() || !sf.commit()) {
            res.error = QStringLiteral("Не удалось сохранить project_twin.json: %1").arg(sf.errorString());
            return res;
        }
        res.writtenPath = fi.absoluteFilePath();
    }

    res.ir = verifiedIr;
    res.twinJson = outJson;
    res.ok = true;
    return res;
}
