#include "AiPackageSnapshot.h"
#include "AiToolCancellation.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSet>
#include <algorithm>

namespace {

bool isSupportedPackageExt(const QString &extLow)
{
    static const QSet<QString> kSupported = {
        QStringLiteral("dwg"), QStringLiteral("dxf"),
        QStringLiteral("xlsx"), QStringLiteral("xlsm"), QStringLiteral("xls"),
        QStringLiteral("docx"), QStringLiteral("doc"), QStringLiteral("rtf"),
        QStringLiteral("pdf"), QStringLiteral("ifc")
    };
    return kSupported.contains(extLow);
}

QString normalizeRelPath(const QString &path, const QString &rootDir)
{
    const QString cleanFile = QDir::cleanPath(QDir::fromNativeSeparators(path));
    if (!rootDir.trimmed().isEmpty()) {
        const QDir root(QDir::cleanPath(QDir::fromNativeSeparators(rootDir)));
        QString rel = QDir::fromNativeSeparators(root.relativeFilePath(cleanFile));
        if (!rel.startsWith(QStringLiteral(".."))) {
            return rel;
        }
    }
    return QFileInfo(cleanFile).fileName();
}

bool computeFileSha256(const QString &filePath, QString &shaOut, qint64 &sizeOut, QString *errOut)
{
    QFile f(filePath);
    if (!f.exists()) {
        if (errOut) *errOut = QStringLiteral("Файл отсутствует на диске.");
        return false;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = f.errorString();
        return false;
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 total = 0;
    while (!f.atEnd()) {
        if (AiToolCancellation::isCancelled()) {
            if (errOut) *errOut = QStringLiteral("Снятие снимка комплекта отменено пользователем.");
            return false;
        }
        const QByteArray chunk = f.read(65536);
        if (chunk.isEmpty() && f.error() != QFile::NoError) {
            if (errOut) *errOut = f.errorString();
            return false;
        }
        hash.addData(chunk);
        total += chunk.size();
    }
    shaOut = QString::fromLatin1(hash.result().toHex());
    sizeOut = total;
    return true;
}

void sortAndDetectDuplicates(AiPackageSnapshot &snap)
{
    std::sort(snap.documents.begin(), snap.documents.end(), [](const AiPackageDocumentEntry &a, const AiPackageDocumentEntry &b) {
        const QString ra = a.relativePath.toLower();
        const QString rb = b.relativePath.toLower();
        if (ra != rb) return ra < rb;
        if (a.logicalId != b.logicalId) return a.logicalId < b.logicalId;
        return a.filePath.toLower() < b.filePath.toLower();
    });

    QMap<QString, QStringList> byBasename;
    bool allOk = true;
    for (const AiPackageDocumentEntry &d : snap.documents) {
        if (d.readStatus != QLatin1String("ok") && d.readStatus != QLatin1String("unsupported")) {
            allOk = false;
        }
        const QString base = d.fileName.trimmed().toLower();
        if (!base.isEmpty()) {
            byBasename[base].append(d.relativePath.isEmpty() ? d.filePath : d.relativePath);
        }
    }
    snap.complete = allOk;

    QJsonArray dups;
    for (auto it = byBasename.constBegin(); it != byBasename.constEnd(); ++it) {
        if (it.value().size() >= 2) {
            QStringList sortedPaths = it.value();
            sortedPaths.sort(Qt::CaseInsensitive);
            dups.append(QJsonObject{
                {QStringLiteral("file_name"), it.key()},
                {QStringLiteral("count"), sortedPaths.size()},
                {QStringLiteral("relative_paths"), QJsonArray::fromStringList(sortedPaths)}
            });
        }
    }
    snap.duplicates = dups;

    // Deterministic content-based snapshot_id so repeated runs on identical files produce the same snapshotId
    QCryptographicHash sidHash(QCryptographicHash::Sha256);
    sidHash.addData(snap.label.toUtf8());
    for (const AiPackageDocumentEntry &d : snap.documents) {
        sidHash.addData(QByteArrayLiteral("|"));
        sidHash.addData(d.logicalId.toUtf8());
        sidHash.addData(QByteArrayLiteral(":"));
        sidHash.addData(d.relativePath.toLower().toUtf8());
        sidHash.addData(QByteArrayLiteral(":"));
        sidHash.addData(d.sha256.toUtf8());
        sidHash.addData(QByteArrayLiteral(":"));
        sidHash.addData(d.readStatus.toUtf8());
    }
    snap.snapshotId = QStringLiteral("snap_") + QString::fromLatin1(sidHash.result().toHex().left(16));
}

bool entryMatchesBindingKey(const AiPackageDocumentEntry &e, const QString &rawKey)
{
    const QString k = QDir::fromNativeSeparators(rawKey.trimmed()).toLower();
    if (k.isEmpty()) return false;
    if (!e.logicalId.isEmpty() && e.logicalId.toLower() == k) return true;
    if (!e.relativePath.isEmpty() && e.relativePath.toLower() == k) return true;
    if (!e.filePath.isEmpty() && QDir::fromNativeSeparators(QDir::cleanPath(e.filePath)).toLower() == k) return true;
    return false;
}

QString docSortKey(const AiPackageDocumentEntry &e)
{
    return QStringLiteral("%1|%2|%3").arg(e.relativePath.toLower(), e.logicalId, e.sha256);
}

QString makePairId(const QString &rule, const AiPackageDocumentEntry &prev, const AiPackageDocumentEntry &curr)
{
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(rule.toUtf8());
    h.addData(QByteArrayLiteral("|"));
    h.addData(prev.logicalId.toUtf8());
    h.addData(QByteArrayLiteral("|"));
    h.addData(prev.relativePath.toLower().toUtf8());
    h.addData(QByteArrayLiteral("|"));
    h.addData(curr.logicalId.toUtf8());
    h.addData(QByteArrayLiteral("|"));
    h.addData(curr.relativePath.toLower().toUtf8());
    return QStringLiteral("pair_") + QString::fromLatin1(h.result().toHex().left(14));
}

} // namespace

QJsonObject AiPackageDocumentEntry::toJson() const
{
    return QJsonObject{
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("source_kind"), sourceKind},
        {QStringLiteral("file_path"), filePath},
        {QStringLiteral("relative_path"), relativePath},
        {QStringLiteral("file_name"), fileName},
        {QStringLiteral("plot_id"), plotId},
        {QStringLiteral("revision"), revision},
        {QStringLiteral("sha256"), sha256},
        {QStringLiteral("size_bytes"), sizeBytes},
        {QStringLiteral("mtime_utc"), mtimeUtc},
        {QStringLiteral("format"), format},
        {QStringLiteral("role"), role},
        {QStringLiteral("read_status"), readStatus},
        {QStringLiteral("error"), error}
    };
}

AiPackageDocumentEntry AiPackageDocumentEntry::fromJson(const QJsonObject &obj)
{
    AiPackageDocumentEntry e;
    e.logicalId = obj.value(QStringLiteral("logical_id")).toString();
    e.sourceKind = obj.value(QStringLiteral("source_kind")).toString(QStringLiteral("local_file"));
    e.filePath = obj.value(QStringLiteral("file_path")).toString();
    e.relativePath = obj.value(QStringLiteral("relative_path")).toString();
    e.fileName = obj.value(QStringLiteral("file_name")).toString();
    e.plotId = obj.value(QStringLiteral("plot_id")).toInt(0);
    e.revision = obj.value(QStringLiteral("revision")).toString();
    e.sha256 = obj.value(QStringLiteral("sha256")).toString();
    e.sizeBytes = static_cast<qint64>(obj.value(QStringLiteral("size_bytes")).toDouble(-1));
    e.mtimeUtc = obj.value(QStringLiteral("mtime_utc")).toString();
    e.format = obj.value(QStringLiteral("format")).toString();
    e.role = obj.value(QStringLiteral("role")).toString();
    e.readStatus = obj.value(QStringLiteral("read_status")).toString(QStringLiteral("ok"));
    e.error = obj.value(QStringLiteral("error")).toString();
    return e;
}

QJsonObject AiRevisionPair::toJson() const
{
    return QJsonObject{
        {QStringLiteral("pair_id"), pairId},
        {QStringLiteral("status"), status},
        {QStringLiteral("role"), role},
        {QStringLiteral("format"), format},
        {QStringLiteral("match_rule"), matchRule},
        {QStringLiteral("content_changed"), contentChanged},
        {QStringLiteral("renamed"), renamed},
        {QStringLiteral("previous"), previous.toJson()},
        {QStringLiteral("current"), current.toJson()}
    };
}

QJsonObject AiAmbiguousRevisionGroup::toJson() const
{
    QJsonArray pArr, cArr;
    for (const AiPackageDocumentEntry &e : previousCandidates) pArr.append(e.toJson());
    for (const AiPackageDocumentEntry &e : currentCandidates) cArr.append(e.toJson());
    return QJsonObject{
        {QStringLiteral("key"), key},
        {QStringLiteral("reason"), reason},
        {QStringLiteral("previous_candidates"), pArr},
        {QStringLiteral("current_candidates"), cArr}
    };
}

QJsonObject AiFreshnessCheckResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("fresh"), fresh},
        {QStringLiteral("stale"), stale},
        {QStringLiteral("changed_documents"), QJsonArray::fromStringList(changedDocuments)},
        {QStringLiteral("missing_documents"), QJsonArray::fromStringList(missingDocuments)},
        {QStringLiteral("reasons"), QJsonArray::fromStringList(reasons)}
    };
}

QJsonObject AiRevisionPairingResult::toJson() const
{
    QJsonArray pArr, aArr, rArr, ambArr;
    for (const AiRevisionPair &p : pairs) pArr.append(p.toJson());
    for (const AiPackageDocumentEntry &a : added) aArr.append(a.toJson());
    for (const AiPackageDocumentEntry &r : removed) rArr.append(r.toJson());
    for (const AiAmbiguousRevisionGroup &g : ambiguous) ambArr.append(g.toJson());
    return QJsonObject{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("previous_label"), previousLabel},
        {QStringLiteral("current_label"), currentLabel},
        {QStringLiteral("previous_snapshot_id"), previousSnapshotId},
        {QStringLiteral("current_snapshot_id"), currentSnapshotId},
        {QStringLiteral("summary"), QJsonObject{
            {QStringLiteral("pairs_count"), pairs.size()},
            {QStringLiteral("added_count"), added.size()},
            {QStringLiteral("removed_count"), removed.size()},
            {QStringLiteral("duplicates_count"), duplicates.size()},
            {QStringLiteral("ambiguous_count"), ambiguous.size()},
            {QStringLiteral("stale"), stale}
        }},
        {QStringLiteral("pairs"), pArr},
        {QStringLiteral("added"), aArr},
        {QStringLiteral("removed"), rArr},
        {QStringLiteral("duplicates"), duplicates},
        {QStringLiteral("ambiguous"), ambArr},
        {QStringLiteral("stale"), stale},
        {QStringLiteral("stale_reasons"), QJsonArray::fromStringList(staleReasons)}
    };
}

QJsonObject AiPackageSnapshot::toJson() const
{
    QJsonArray docsArr;
    for (const AiPackageDocumentEntry &d : documents) docsArr.append(d.toJson());
    return QJsonObject{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("snapshot_id"), snapshotId},
        {QStringLiteral("label"), label},
        {QStringLiteral("root_dir"), rootDir},
        {QStringLiteral("captured_at_utc"), capturedAtUtc},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("documents_count"), documents.size()},
        {QStringLiteral("documents"), docsArr},
        {QStringLiteral("duplicates"), duplicates}
    };
}

AiPackageSnapshot AiPackageSnapshot::fromJson(const QJsonObject &obj)
{
    AiPackageSnapshot snap;
    snap.schemaVersion = obj.value(QStringLiteral("schema_version")).toInt(1);
    snap.snapshotId = obj.value(QStringLiteral("snapshot_id")).toString();
    snap.label = obj.value(QStringLiteral("label")).toString();
    snap.rootDir = obj.value(QStringLiteral("root_dir")).toString();
    snap.capturedAtUtc = obj.value(QStringLiteral("captured_at_utc")).toString();
    snap.complete = obj.value(QStringLiteral("complete")).toBool(true);
    snap.duplicates = obj.value(QStringLiteral("duplicates")).toArray();
    for (const QJsonValue &v : obj.value(QStringLiteral("documents")).toArray()) {
        snap.documents.append(AiPackageDocumentEntry::fromJson(v.toObject()));
    }
    return snap;
}

QString AiPackageSnapshot::inferRoleFromFormat(const QString &format)
{
    const QString f = format.trimmed().toLower();
    if (f == QLatin1String("dwg") || f == QLatin1String("dxf")) return QStringLiteral("drawing");
    if (f == QLatin1String("xlsx") || f == QLatin1String("xlsm") || f == QLatin1String("xls")) return QStringLiteral("specification");
    if (f == QLatin1String("docx") || f == QLatin1String("doc") || f == QLatin1String("rtf")) return QStringLiteral("explanatory_note");
    if (f == QLatin1String("pdf")) return QStringLiteral("pdf_booklet");
    if (f == QLatin1String("ifc")) return QStringLiteral("bim_model");
    return QStringLiteral("other");
}

AiPackageDocumentEntry AiPackageSnapshot::fromHostDocument(const AiHostDocumentInfo &docInfo, const QString &localPath)
{
    AiPackageDocumentEntry e;
    e.sourceKind = QStringLiteral("host_document");
    e.plotId = docInfo.id;
    e.logicalId = docInfo.id > 0
        ? QStringLiteral("plot_%1").arg(docInfo.id)
        : QStringLiteral("%1_%2").arg(docInfo.code, docInfo.sheet);
    e.revision = !docInfo.versionExt.trimmed().isEmpty()
        ? docInfo.versionExt.trimmed()
        : (!docInfo.versionInt.trimmed().isEmpty()
            ? docInfo.versionInt.trimmed()
            : QString::number(docInfo.fileVersionMax));
    e.filePath = localPath;
    e.fileName = QFileInfo(localPath).fileName();
    e.relativePath = !docInfo.treePath.trimmed().isEmpty() ? docInfo.treePath.trimmed() : e.fileName;
    const QString ext = !docInfo.extension.trimmed().isEmpty()
        ? docInfo.extension.trimmed().toLower()
        : QFileInfo(localPath).suffix().toLower();
    e.format = ext;
    e.role = inferRoleFromFormat(ext);

    const QFileInfo fi(localPath);
    if (!localPath.isEmpty() && fi.exists() && fi.isFile()) {
        QString hashErr;
        if (computeFileSha256(localPath, e.sha256, e.sizeBytes, &hashErr)) {
            e.mtimeUtc = fi.lastModified().toUTC().toString(Qt::ISODateWithMs);
            e.readStatus = isSupportedPackageExt(ext) ? QStringLiteral("ok") : QStringLiteral("unsupported");
        } else {
            e.readStatus = QStringLiteral("unreadable");
            e.error = hashErr;
        }
    } else if (!localPath.isEmpty()) {
        e.readStatus = QStringLiteral("missing");
        e.error = QStringLiteral("Локальная выгрузка документа хоста не найдена.");
    } else {
        e.readStatus = docInfo.canLoad ? QStringLiteral("missing") : QStringLiteral("unreadable");
        e.error = docInfo.canLoad ? QStringLiteral("Путь к локальному файлу не задан.") : QStringLiteral("Нет прав на выгрузку документа хоста.");
    }
    return e;
}

AiPackageSnapshot AiPackageSnapshot::captureFromManifestEntries(const QString &label,
                                                                const QJsonArray &entries,
                                                                const QString &rootDir,
                                                                QString *errOut)
{
    AiPackageSnapshot snap;
    snap.label = label;
    snap.rootDir = rootDir;
    snap.capturedAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);

    for (const QJsonValue &v : entries) {
        if (AiToolCancellation::isCancelled()) {
            if (errOut) *errOut = QStringLiteral("Снятие снимка комплекта отменено пользователем.");
            snap.complete = false;
            return snap;
        }

        const QJsonObject obj = v.toObject();
        const QString rawPath = obj.value(QStringLiteral("file_path")).toString().trimmed();
        const QFileInfo fi(rawPath);

        AiPackageDocumentEntry e;
        e.logicalId = obj.value(QStringLiteral("logical_id")).toString().trimmed();
        e.sourceKind = obj.value(QStringLiteral("source_kind")).toString(QStringLiteral("local_file"));
        e.plotId = obj.value(QStringLiteral("plot_id")).toInt(0);
        e.revision = obj.value(QStringLiteral("revision")).toString().trimmed();
        e.filePath = rawPath;
        e.fileName = fi.fileName().isEmpty() ? obj.value(QStringLiteral("file_name")).toString() : fi.fileName();
        e.relativePath = !obj.value(QStringLiteral("relative_path")).toString().trimmed().isEmpty()
            ? QDir::fromNativeSeparators(obj.value(QStringLiteral("relative_path")).toString().trimmed())
            : normalizeRelPath(rawPath, rootDir);
        e.format = fi.suffix().toLower();
        if (e.format.isEmpty()) e.format = obj.value(QStringLiteral("format")).toString().trimmed().toLower();
        e.role = !obj.value(QStringLiteral("role")).toString().trimmed().isEmpty()
            ? obj.value(QStringLiteral("role")).toString().trimmed()
            : inferRoleFromFormat(e.format);

        if (rawPath.isEmpty() || !fi.exists() || !fi.isFile()) {
            e.readStatus = QStringLiteral("missing");
            e.error = rawPath.isEmpty()
                ? QStringLiteral("Путь к файлу не указан.")
                : QStringLiteral("Файл отсутствует на диске: %1").arg(rawPath);
        } else {
            QString hashErr;
            if (!computeFileSha256(rawPath, e.sha256, e.sizeBytes, &hashErr)) {
                if (AiToolCancellation::isCancelled()) {
                    if (errOut) *errOut = hashErr;
                    snap.complete = false;
                    return snap;
                }
                e.readStatus = QStringLiteral("unreadable");
                e.error = hashErr;
            } else {
                e.mtimeUtc = fi.lastModified().toUTC().toString(Qt::ISODateWithMs);
                e.readStatus = isSupportedPackageExt(e.format) ? QStringLiteral("ok") : QStringLiteral("unsupported");
                if (e.readStatus == QLatin1String("unsupported")) {
                    e.error = QStringLiteral("Неподдерживаемый формат файла: .%1").arg(e.format);
                }
            }
        }
        snap.documents.append(e);
    }

    sortAndDetectDuplicates(snap);
    return snap;
}

AiPackageSnapshot AiPackageSnapshot::captureFromPaths(const QString &label,
                                                      const QStringList &filePaths,
                                                      const QString &rootDir,
                                                      const QHash<QString, QString> &logicalIds,
                                                      QString *errOut)
{
    QJsonArray entries;
    for (const QString &p : filePaths) {
        QJsonObject obj{{QStringLiteral("file_path"), p}};
        const QString rel = normalizeRelPath(p, rootDir);
        QString lid = logicalIds.value(p);
        if (lid.isEmpty()) lid = logicalIds.value(rel);
        if (lid.isEmpty()) lid = logicalIds.value(QFileInfo(p).fileName());
        if (!lid.isEmpty()) {
            obj.insert(QStringLiteral("logical_id"), lid);
        }
        entries.append(obj);
    }
    return captureFromManifestEntries(label, entries, rootDir, errOut);
}

AiRevisionPairingResult AiPackageSnapshot::pairRevisions(const AiPackageSnapshot &previous,
                                                         const AiPackageSnapshot &current,
                                                         const QList<AiManualRevisionBinding> &manualBindings)
{
    AiRevisionPairingResult out;
    out.previousLabel = previous.label;
    out.currentLabel = current.label;
    out.previousSnapshotId = previous.snapshotId;
    out.currentSnapshotId = current.snapshotId;

    // Combine duplicate diagnostics from both snapshots
    {
        QJsonArray allDups;
        for (const QJsonValue &v : previous.duplicates) {
            QJsonObject d = v.toObject();
            d.insert(QStringLiteral("side"), QStringLiteral("previous"));
            allDups.append(d);
        }
        for (const QJsonValue &v : current.duplicates) {
            QJsonObject d = v.toObject();
            d.insert(QStringLiteral("side"), QStringLiteral("current"));
            allDups.append(d);
        }
        out.duplicates = allDups;
    }

    // Track paired indices
    QVector<bool> prevUsed(previous.documents.size(), false);
    QVector<bool> currUsed(current.documents.size(), false);

    auto emitPair = [&](int pi, int ci, const QString &rule, bool forceManual) {
        prevUsed[pi] = true;
        currUsed[ci] = true;
        const AiPackageDocumentEntry &p = previous.documents.at(pi);
        const AiPackageDocumentEntry &c = current.documents.at(ci);

        AiRevisionPair pair;
        pair.pairId = makePairId(rule, p, c);
        pair.matchRule = rule;
        pair.previous = p;
        pair.current = c;
        pair.role = !c.role.isEmpty() ? c.role : p.role;
        pair.format = !c.format.isEmpty() ? c.format : p.format;
        pair.contentChanged = (p.sha256 != c.sha256) || p.sha256.isEmpty() || c.sha256.isEmpty();
        pair.renamed = (p.relativePath.compare(c.relativePath, Qt::CaseInsensitive) != 0);

        if (forceManual) {
            pair.status = QStringLiteral("manual_bound");
        } else if (rule == QLatin1String("sha256_rename")) {
            pair.status = QStringLiteral("renamed");
        } else if (!pair.contentChanged) {
            pair.status = QStringLiteral("unchanged");
        } else {
            pair.status = QStringLiteral("modified");
        }
        out.pairs.append(pair);
    };

    // 1. Explicit manual bindings (applied strictly first and reproduced deterministically)
    for (const AiManualRevisionBinding &mb : manualBindings) {
        int matchedPrev = -1;
        int matchedCurr = -1;
        int prevMatchesCount = 0;
        int currMatchesCount = 0;
        for (int pi = 0; pi < previous.documents.size(); ++pi) {
            if (!prevUsed[pi] && entryMatchesBindingKey(previous.documents.at(pi), mb.previousKey)) {
                matchedPrev = pi;
                ++prevMatchesCount;
            }
        }
        for (int ci = 0; ci < current.documents.size(); ++ci) {
            if (!currUsed[ci] && entryMatchesBindingKey(current.documents.at(ci), mb.currentKey)) {
                matchedCurr = ci;
                ++currMatchesCount;
            }
        }
        if (prevMatchesCount == 1 && currMatchesCount == 1 && matchedPrev >= 0 && matchedCurr >= 0) {
            emitPair(matchedPrev, matchedCurr, QStringLiteral("manual_binding"), true);
        }
    }

    // Build uniqueness maps for remaining documents
    QHash<QString, QList<int>> prevByLogicalId, currByLogicalId;
    QHash<QString, QList<int>> prevByRelPath, currByRelPath;
    for (int pi = 0; pi < previous.documents.size(); ++pi) {
        if (prevUsed[pi]) continue;
        const auto &d = previous.documents.at(pi);
        if (!d.logicalId.trimmed().isEmpty()) prevByLogicalId[d.logicalId.trimmed().toLower()].append(pi);
        if (!d.relativePath.trimmed().isEmpty()) prevByRelPath[d.relativePath.trimmed().toLower()].append(pi);
    }
    for (int ci = 0; ci < current.documents.size(); ++ci) {
        if (currUsed[ci]) continue;
        const auto &d = current.documents.at(ci);
        if (!d.logicalId.trimmed().isEmpty()) currByLogicalId[d.logicalId.trimmed().toLower()].append(ci);
        if (!d.relativePath.trimmed().isEmpty()) currByRelPath[d.relativePath.trimmed().toLower()].append(ci);
    }

    // 2. Exact unique logical_id match
    for (int pi = 0; pi < previous.documents.size(); ++pi) {
        if (prevUsed[pi]) continue;
        const QString lid = previous.documents.at(pi).logicalId.trimmed().toLower();
        if (lid.isEmpty()) continue;
        if (prevByLogicalId.value(lid).size() == 1 && currByLogicalId.value(lid).size() == 1) {
            const int ci = currByLogicalId.value(lid).first();
            if (!currUsed[ci]) {
                emitPair(pi, ci, QStringLiteral("logical_id"), false);
            }
        }
    }

    // 3. Exact unique relative_path match (filenames in same subfolder structure)
    for (int pi = 0; pi < previous.documents.size(); ++pi) {
        if (prevUsed[pi]) continue;
        const QString rp = previous.documents.at(pi).relativePath.trimmed().toLower();
        if (rp.isEmpty()) continue;
        if (prevByRelPath.value(rp).size() == 1 && currByRelPath.value(rp).size() == 1) {
            const int ci = currByRelPath.value(rp).first();
            if (!currUsed[ci]) {
                emitPair(pi, ci, QStringLiteral("relative_path"), false);
            }
        }
    }

    // 4. Unique content SHA-256 rename/move match (same role & format & non-empty sha256)
    QHash<QString, QList<int>> prevByShaRole, currByShaRole;
    for (int pi = 0; pi < previous.documents.size(); ++pi) {
        if (prevUsed[pi]) continue;
        const auto &d = previous.documents.at(pi);
        if (!d.sha256.isEmpty()) {
            prevByShaRole[d.sha256 + QLatin1Char('|') + d.role].append(pi);
        }
    }
    for (int ci = 0; ci < current.documents.size(); ++ci) {
        if (currUsed[ci]) continue;
        const auto &d = current.documents.at(ci);
        if (!d.sha256.isEmpty()) {
            currByShaRole[d.sha256 + QLatin1Char('|') + d.role].append(ci);
        }
    }
    for (int pi = 0; pi < previous.documents.size(); ++pi) {
        if (prevUsed[pi]) continue;
        const auto &d = previous.documents.at(pi);
        if (d.sha256.isEmpty()) continue;
        const QString sk = d.sha256 + QLatin1Char('|') + d.role;
        if (prevByShaRole.value(sk).size() == 1 && currByShaRole.value(sk).size() == 1) {
            const int ci = currByShaRole.value(sk).first();
            if (!currUsed[ci]) {
                emitPair(pi, ci, QStringLiteral("sha256_rename"), false);
            }
        }
    }

    // 5. Same basename across different subfolders or duplicate basenames -> ambiguous (never blindly assume identical!)
    QMap<QString, QList<int>> remPrevByBase, remCurrByBase;
    for (int pi = 0; pi < previous.documents.size(); ++pi) {
        if (!prevUsed[pi]) {
            remPrevByBase[previous.documents.at(pi).fileName.trimmed().toLower()].append(pi);
        }
    }
    for (int ci = 0; ci < current.documents.size(); ++ci) {
        if (!currUsed[ci]) {
            remCurrByBase[current.documents.at(ci).fileName.trimmed().toLower()].append(ci);
        }
    }
    for (auto it = remPrevByBase.constBegin(); it != remPrevByBase.constEnd(); ++it) {
        const QString &base = it.key();
        if (base.isEmpty() || !remCurrByBase.contains(base)) continue;

        const QList<int> &pList = it.value();
        const QList<int> &cList = remCurrByBase.value(base);

        AiAmbiguousRevisionGroup grp;
        grp.key = base;
        grp.reason = (pList.size() > 1 || cList.size() > 1)
            ? QStringLiteral("Неоднозначность: обнаружено несколько одноимённых файлов «%1» в разных подпапках; требуется явная ручная привязка.").arg(base)
            : QStringLiteral("Совпадение имени «%1» при разных путях и разном содержимом (SHA-256) не доказывает тождественность документа.").arg(base);
        for (int pi : pList) {
            prevUsed[pi] = true;
            grp.previousCandidates.append(previous.documents.at(pi));
        }
        for (int ci : cList) {
            currUsed[ci] = true;
            grp.currentCandidates.append(current.documents.at(ci));
        }
        out.ambiguous.append(grp);
    }

    // 6. Remaining unmatched items -> explicitly added / removed
    for (int pi = 0; pi < previous.documents.size(); ++pi) {
        if (!prevUsed[pi]) out.removed.append(previous.documents.at(pi));
    }
    for (int ci = 0; ci < current.documents.size(); ++ci) {
        if (!currUsed[ci]) out.added.append(current.documents.at(ci));
    }

    // Final deterministic sort across all output collections
    std::sort(out.pairs.begin(), out.pairs.end(), [](const AiRevisionPair &a, const AiRevisionPair &b) {
        return docSortKey(a.current) < docSortKey(b.current);
    });
    std::sort(out.added.begin(), out.added.end(), [](const AiPackageDocumentEntry &a, const AiPackageDocumentEntry &b) {
        return docSortKey(a) < docSortKey(b);
    });
    std::sort(out.removed.begin(), out.removed.end(), [](const AiPackageDocumentEntry &a, const AiPackageDocumentEntry &b) {
        return docSortKey(a) < docSortKey(b);
    });
    std::sort(out.ambiguous.begin(), out.ambiguous.end(), [](const AiAmbiguousRevisionGroup &a, const AiAmbiguousRevisionGroup &b) {
        return a.key < b.key;
    });

    return out;
}

AiFreshnessCheckResult AiPackageSnapshot::verifyFreshness(const AiPackageSnapshot &snapshot)
{
    AiFreshnessCheckResult res;
    for (const AiPackageDocumentEntry &d : snapshot.documents) {
        if (d.filePath.isEmpty()) continue;
        if (d.readStatus == QLatin1String("missing")) continue; // already known missing at capture time

        const QFileInfo fi(d.filePath);
        if (!fi.exists() || !fi.isFile()) {
            res.fresh = false;
            res.stale = true;
            res.missingDocuments.append(d.filePath);
            res.reasons.append(QStringLiteral("Документ исчез во время расчёта: %1").arg(d.relativePath.isEmpty() ? d.fileName : d.relativePath));
            continue;
        }
        QString curSha;
        qint64 curSize = -1;
        QString hashErr;
        if (!computeFileSha256(d.filePath, curSha, curSize, &hashErr)) {
            res.fresh = false;
            res.stale = true;
            res.changedDocuments.append(d.filePath);
            res.reasons.append(QStringLiteral("Не удалось перепроверить '%1': %2").arg(d.fileName, hashErr));
            continue;
        }
        if (curSha != d.sha256 || (d.sizeBytes >= 0 && curSize != d.sizeBytes)) {
            res.fresh = false;
            res.stale = true;
            res.changedDocuments.append(d.filePath);
            res.reasons.append(QStringLiteral("Содержимое файла '%1' изменилось в ходе расчёта (SHA-256 %2 → %3).")
                                   .arg(d.fileName, d.sha256.left(8), curSha.left(8)));
        }
    }
    return res;
}
