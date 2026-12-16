#include "AiHostRevisionCoordinator.h"
#include "AiPrivacyShield.h"
#include "AiToolCancellation.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QTemporaryDir>

namespace {

QString computeSha256OfFile(const QString &filePath, QString *errOut)
{
    QFile f(filePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = f.errorString();
        return {};
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(65536);
        if (chunk.isEmpty() && f.error() != QFile::NoError) {
            if (errOut) *errOut = f.errorString();
            return {};
        }
        h.addData(chunk);
    }
    return QString::fromLatin1(h.result().toHex());
}

QString sanitizeFileComponent(QString s)
{
    s.replace(QRegularExpression(QStringLiteral("[^A-Za-zА-Яа-яЁё0-9._-]")), QStringLiteral("_"));
    return s;
}

} // namespace

QJsonObject AiHostSourceGuard::toJson() const
{
    return QJsonObject{
        {QStringLiteral("doc_id"), docId},
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("version_int"), versionInt},
        {QStringLiteral("version_ext"), versionExt},
        {QStringLiteral("file_version_max"), fileVersionMax},
        {QStringLiteral("sha256"), sha256},
        {QStringLiteral("file_name"), fileName}
    };
}

AiHostCheckResult AiHostRevisionCoordinator::runFromHost(const IAiHostBridge &host,
                                                         const AiHostRevisionSelection &selection)
{
    AiHostCheckResult out;
    if (AiToolCancellation::isCancelled()) {
        out.registerResult.cancelled = true;
        out.registerResult.error = QStringLiteral("Проверка документов хоста отменена.");
        return out;
    }

    QTemporaryDir tempRoot;
    if (!tempRoot.isValid()) {
        out.registerResult.error = QStringLiteral("Не удалось создать временный каталог для выгрузки документов хоста.");
        return out;
    }

    auto downloadSide = [&](const QString &sideSubdir,
                            const QList<int> &docIds,
                            QJsonArray &entriesOut,
                            QList<AiHostSourceGuard> &guardsOut) {
        const QString sideDir = tempRoot.filePath(sideSubdir);
        QDir().mkpath(sideDir);

        for (int docId : docIds) {
            if (AiToolCancellation::isCancelled()) return;
            AiHostDocumentInfo info;
            if (!host.getDocumentInfo(docId, info)) {
                out.unavailableDocs.append(QStringLiteral("doc_%1").arg(docId));
                entriesOut.append(QJsonObject{
                    {QStringLiteral("file_path"), QDir(sideDir).filePath(QStringLiteral("missing_doc_%1").arg(docId))},
                    {QStringLiteral("logical_id"), QStringLiteral("plot_%1").arg(docId)},
                    {QStringLiteral("source_kind"), QStringLiteral("host_document")},
                    {QStringLiteral("plot_id"), docId}
                });
                continue;
            }

            const QString logicalId = QStringLiteral("plot_%1").arg(info.id > 0 ? info.id : docId);
            const QString ext = info.extension.trimmed().isEmpty() ? QStringLiteral("bin") : info.extension.trimmed().toLower();
            QString baseName = !info.fileVersionMax && info.name.trimmed().isEmpty()
                ? QStringLiteral("doc_%1.%2").arg(docId).arg(ext)
                : (!info.treePath.trimmed().isEmpty() ? QFileInfo(info.treePath).fileName() : QStringLiteral("doc_%1.%2").arg(docId).arg(ext));
            if (QFileInfo(baseName).suffix().isEmpty()) baseName += QLatin1Char('.') + ext;
            baseName = sanitizeFileComponent(baseName);

            const QString destPath = QDir(sideDir).filePath(baseName);
            if (!info.canLoad) {
                out.accessDeniedDocs.append(QStringLiteral("%1 (doc_id=%2)").arg(baseName).arg(docId));
                // Leave file absent/unreadable on disk with clear host label
                entriesOut.append(QJsonObject{
                    {QStringLiteral("file_path"), destPath},
                    {QStringLiteral("logical_id"), logicalId},
                    {QStringLiteral("relative_path"), !info.treePath.trimmed().isEmpty() ? info.treePath : baseName},
                    {QStringLiteral("source_kind"), QStringLiteral("host_document")},
                    {QStringLiteral("plot_id"), docId},
                    {QStringLiteral("revision"), !info.versionExt.isEmpty() ? info.versionExt : info.versionInt}
                });
                continue;
            }

            QString dlErr;
            if (!host.downloadDocumentFile(docId, destPath, &dlErr) || !QFileInfo::exists(destPath)) {
                out.unavailableDocs.append(QStringLiteral("%1 (doc_id=%2): %3").arg(baseName).arg(docId).arg(dlErr));
                entriesOut.append(QJsonObject{
                    {QStringLiteral("file_path"), destPath},
                    {QStringLiteral("logical_id"), logicalId},
                    {QStringLiteral("relative_path"), !info.treePath.trimmed().isEmpty() ? info.treePath : baseName},
                    {QStringLiteral("source_kind"), QStringLiteral("host_document")},
                    {QStringLiteral("plot_id"), docId}
                });
                continue;
            }

            const QString sha = computeSha256OfFile(destPath, &dlErr);
            AiHostSourceGuard guard;
            guard.docId = docId;
            guard.logicalId = logicalId;
            guard.versionInt = info.versionInt;
            guard.versionExt = info.versionExt;
            guard.fileVersionMax = info.fileVersionMax;
            guard.sha256 = sha;
            guard.fileName = baseName;
            guardsOut.append(guard);

            entriesOut.append(QJsonObject{
                {QStringLiteral("file_path"), destPath},
                {QStringLiteral("logical_id"), logicalId},
                {QStringLiteral("relative_path"), !info.treePath.trimmed().isEmpty() ? info.treePath : baseName},
                {QStringLiteral("source_kind"), QStringLiteral("host_document")},
                {QStringLiteral("plot_id"), docId},
                {QStringLiteral("revision"), !info.versionExt.isEmpty() ? info.versionExt : info.versionInt}
            });
        }
    };

    AiChangeRegisterRequest req;
    req.previousLabel = selection.previousLabel;
    req.previousRootDir = tempRoot.filePath(QStringLiteral("prev"));
    req.currentLabel = selection.currentLabel;
    req.currentRootDir = tempRoot.filePath(QStringLiteral("curr"));
    req.manualBindings = selection.manualBindings;
    req.countingScope = selection.countingScope;
    req.projectDictionary = selection.projectDictionary;
    req.allowedUnits = selection.allowedUnits;
    req.checkNorms = selection.checkNorms;
    req.checkDwgClashes = selection.checkDwgClashes;

    downloadSide(QStringLiteral("prev"), selection.previousDocIds, req.previousEntries, out.previousGuards);
    if (AiToolCancellation::isCancelled()) {
        out.registerResult.cancelled = true;
        out.registerResult.error = QStringLiteral("Проверка документов хоста отменена.");
        return out;
    }
    downloadSide(QStringLiteral("curr"), selection.currentDocIds, req.currentEntries, out.currentGuards);
    if (AiToolCancellation::isCancelled()) {
        out.registerResult.cancelled = true;
        out.registerResult.error = QStringLiteral("Проверка документов хоста отменена.");
        return out;
    }

    out.registerResult = AiChangeRegisterService::run(req);
    return out;
}

bool AiHostRevisionCoordinator::verifySourceGuards(const IAiHostBridge &host,
                                                   const QList<AiHostSourceGuard> &guards,
                                                   QStringList &conflictsOut)
{
    conflictsOut.clear();
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        conflictsOut.append(QStringLiteral("Не удалось создать временный каталог для перепроверки версий хоста."));
        return false;
    }

    for (const AiHostSourceGuard &g : guards) {
        AiHostDocumentInfo liveInfo;
        if (!host.getDocumentInfo(g.docId, liveInfo)) {
            conflictsOut.append(QStringLiteral("Документ хоста doc_id=%1 более недоступен.").arg(g.docId));
            continue;
        }
        if (!liveInfo.canLoad) {
            conflictsOut.append(QStringLiteral("Потерян доступ на чтение к документу doc_id=%1.").arg(g.docId));
            continue;
        }
        if (liveInfo.versionInt != g.versionInt ||
            liveInfo.versionExt != g.versionExt ||
            liveInfo.fileVersionMax != g.fileVersionMax) {
            conflictsOut.append(QStringLiteral("Изменилась версия документа doc_id=%1 (ожидалась %2/%3/#%4, текущая %5/%6/#%7).")
                                    .arg(g.docId)
                                    .arg(g.versionInt, g.versionExt).arg(g.fileVersionMax)
                                    .arg(liveInfo.versionInt, liveInfo.versionExt).arg(liveInfo.fileVersionMax));
            continue;
        }

        const QString checkPath = tmp.filePath(QStringLiteral("verify_%1.bin").arg(g.docId));
        QString dlErr;
        if (!host.downloadDocumentFile(g.docId, checkPath, &dlErr) || !QFileInfo::exists(checkPath)) {
            conflictsOut.append(QStringLiteral("Не удалось повторно выгрузить doc_id=%1 для контроля SHA-256: %2")
                                    .arg(g.docId).arg(dlErr));
            continue;
        }
        const QString liveSha = computeSha256OfFile(checkPath, &dlErr);
        if (liveSha != g.sha256) {
            conflictsOut.append(QStringLiteral("Изменилось содержимое документа doc_id=%1 (SHA-256 %2 → %3).")
                                    .arg(g.docId).arg(g.sha256.left(8), liveSha.left(8)));
        }
    }

    return conflictsOut.isEmpty();
}

AiHostPublishResult AiHostRevisionCoordinator::publishWithVersionGuard(
    const IAiHostBridge &host,
    const AiHostPublishRequest &req,
    QHash<QString, QJsonObject> &idempotencyRegistry)
{
    AiHostPublishResult res;

    // 1. Strict LocalPilot outbound policy check
    if (AiPrivacyShield::isLocalPilotProfile()) {
        AiPrivacyShield::recordPolicyBlock(QStringLiteral("host_write"));
        res.blockedByPolicy = true;
        res.error = QStringLiteral("Публикация в хост запрещена в локальном пилотном профиле (LocalPilot).");
        return res;
    }

    // 2. Validate inputs
    const QString key = req.idempotencyKey.trimmed();
    if (key.isEmpty()) {
        res.error = QStringLiteral("Отсутствует ключ идемпотентности idempotency_key для безопасной публикации.");
        return res;
    }
    if (req.localArtifactPath.trimmed().isEmpty() || !QFileInfo::exists(req.localArtifactPath)) {
        res.error = QStringLiteral("Файл результата для публикации не найден: %1").arg(req.localArtifactPath);
        return res;
    }

    // 3. R18 Idempotent replay deduplication (must NOT create a second version/record!)
    if (idempotencyRegistry.contains(key)) {
        res.ok = true;
        res.deduplicatedReplay = true;
        res.hostResponse = idempotencyRegistry.value(key);
        return res;
    }

    // 4. R18 Pre-publish source version + SHA-256 conflict detection
    QStringList conflicts;
    if (!verifySourceGuards(host, req.expectedSourceGuards, conflicts)) {
        res.ok = false;
        res.rejectedStale = true;
        res.versionConflicts = conflicts;
        res.error = QStringLiteral("Обнаружен конфликт версий исходных документов (устаревший расчёт): %1")
                        .arg(conflicts.join(QStringLiteral("; ")));
        return res;
    }

    // 5. Commit mutation to host bridge
    QJsonObject hostResp;
    if (req.targetDocId > 0) {
        hostResp = host.createDocumentVersion(req.targetDocId,
                                              req.localArtifactPath,
                                              req.versionIntOverride,
                                              req.versionExtOverride,
                                              req.comment,
                                              0);
    } else {
        QJsonObject uploadArgs = req.extraUploadArgs;
        if (req.targetProjectId > 0 && !uploadArgs.contains(QStringLiteral("project_id"))) {
            uploadArgs.insert(QStringLiteral("project_id"), req.targetProjectId);
        }
        uploadArgs.insert(QStringLiteral("idempotency_key"), key);
        if (!req.comment.isEmpty()) uploadArgs.insert(QStringLiteral("comment"), req.comment);
        hostResp = host.uploadDocument(req.localArtifactPath, uploadArgs);
    }

    if (!hostResp.value(QStringLiteral("ok")).toBool(false)) {
        res.ok = false;
        res.error = hostResp.value(QStringLiteral("error")).toString(QStringLiteral("Хост отклонил публикацию документа."));
        res.hostResponse = hostResp;
        return res;
    }

    idempotencyRegistry.insert(key, hostResp);
    res.ok = true;
    res.hostResponse = hostResp;
    return res;
}
