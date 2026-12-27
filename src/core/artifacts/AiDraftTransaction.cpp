#include "AiDraftTransaction.h"
#include "../AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "AiToolCancellation.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>

namespace {

bool destinationsEqual(const QString &a, const QString &b)
{
    const QString ta = a.trimmed();
    const QString tb = b.trimmed();
    if (ta.isEmpty() || tb.isEmpty()) return false;
    if (ta.startsWith(QLatin1String("host://")) || tb.startsWith(QLatin1String("host://"))) {
        return ta == tb;
    }
    return AiFileBoundaryPolicy::areSameCanonicalPath(ta, tb);
}

bool writeJsonAtomic(const QString &path, const QJsonObject &obj, QString *errOut)
{
    const QFileInfo fi(path);
    if (!fi.dir().exists() && !QDir().mkpath(fi.dir().absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог журнала транзакции: %1").arg(fi.dir().absolutePath());
        return false;
    }
    QSaveFile sf(path);
    if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть журнал транзакции %1: %2").arg(path, sf.errorString());
        return false;
    }
    const QByteArray data = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (sf.write(data) != data.size() || !AiFileBoundaryPolicy::commitChecked(sf)) {
        if (errOut) *errOut = QStringLiteral("Ошибка записи журнала транзакции %1: %2").arg(path, sf.errorString());
        sf.cancelWriting();
        return false;
    }
    return true;
}

bool isSafeToDeleteStagingPath(const QString &candidate,
                               const QStringList &protectedPaths,
                               const QString &finalDestination)
{
    const QString clean = candidate.trimmed();
    if (clean.isEmpty()) return false;
    if (!finalDestination.trimmed().isEmpty() && !finalDestination.startsWith(QLatin1String("host://")) &&
        AiFileBoundaryPolicy::areSameCanonicalPath(clean, finalDestination)) {
        return false;
    }
    for (const QString &prot : protectedPaths) {
        if (AiFileBoundaryPolicy::areSameCanonicalPath(clean, prot)) {
            return false;
        }
    }
    const QString name = QFileInfo(clean).fileName();
    return name.startsWith(QStringLiteral(".aicore_stage_")) || name.contains(QStringLiteral("_stage_"));
}

} // namespace

// ============================================================================
// AiArtifactRef
// ============================================================================

QJsonObject AiArtifactRef::toJson() const
{
    QJsonArray srcs;
    for (const AiDocumentRef &ref : sourceRefs) {
        srcs.append(ref.toJson());
    }
    return QJsonObject{
        {QStringLiteral("artifact_id"), artifactId},
        {QStringLiteral("sha256"), sha256},
        {QStringLiteral("size_bytes"), sizeBytes},
        {QStringLiteral("format"), format},
        {QStringLiteral("staging_path"), stagingPath},
        {QStringLiteral("target_destination"), targetDestination},
        {QStringLiteral("owner_run_id"), ownerRunId},
        {QStringLiteral("source_refs"), srcs},
        {QStringLiteral("rules_version"), rulesVersion},
        {QStringLiteral("created_at_utc"), createdAtUtc}
    };
}

bool AiArtifactRef::fromJson(const QJsonObject &obj, AiArtifactRef &out, QString *errOut)
{
    if (obj.value(QStringLiteral("artifact_id")).toString().trimmed().isEmpty() ||
        obj.value(QStringLiteral("sha256")).toString().trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В ArtifactRef отсутствуют обязательные поля artifact_id или sha256.");
        return false;
    }
    AiArtifactRef r;
    r.artifactId = obj.value(QStringLiteral("artifact_id")).toString();
    r.sha256 = obj.value(QStringLiteral("sha256")).toString().trimmed().toLower();
    r.sizeBytes = obj.value(QStringLiteral("size_bytes")).toInteger(0);
    r.format = obj.value(QStringLiteral("format")).toString();
    r.stagingPath = obj.value(QStringLiteral("staging_path")).toString();
    r.targetDestination = obj.value(QStringLiteral("target_destination")).toString();
    r.ownerRunId = obj.value(QStringLiteral("owner_run_id")).toString();
    r.rulesVersion = obj.value(QStringLiteral("rules_version")).toString();
    r.createdAtUtc = obj.value(QStringLiteral("created_at_utc")).toString();
    for (const QJsonValue &sv : obj.value(QStringLiteral("source_refs")).toArray()) {
        AiDocumentRef d;
        if (!AiDocumentRef::fromJson(sv.toObject(), d, errOut)) {
            return false;
        }
        r.sourceRefs.append(d);
    }
    out = r;
    return true;
}

// ============================================================================
// AiApprovalRecord
// ============================================================================

bool AiApprovalRecord::validateForRelease(const AiArtifactRef &liveArtifact,
                                            const QString &destination,
                                            const QString &rulesVersionExpected,
                                            qint64 nowUtcMs,
                                            QString *reasonOut) const
{
    if (approvalId.trimmed().isEmpty() || approvedSha256.trimmed().isEmpty() ||
        approver.trimmed().isEmpty() || idempotencyKey.trimmed().isEmpty()) {
        if (reasonOut) *reasonOut = QStringLiteral("Отсутствуют обязательные реквизиты подтверждения выпуска (Approval).");
        return false;
    }
    if (liveArtifact.sha256.trimmed().compare(approvedSha256.trimmed(), Qt::CaseInsensitive) != 0) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Хеш черновика изменился после подтверждения (%1 != %2); требуется повторная проверка.")
                             .arg(liveArtifact.sha256.left(12), approvedSha256.left(12));
        }
        return false;
    }
    if (!destinationsEqual(intendedDestination, destination)) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Назначение публикации изменилось (%1 != %2); подтверждение недействительно.")
                             .arg(intendedDestination, destination);
        }
        return false;
    }
    if (!rulesVersionExpected.trimmed().isEmpty() && rulesVersion != rulesVersionExpected) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Изменилась версия правил с момента подтверждения (%1 != %2).")
                             .arg(rulesVersion, rulesVersionExpected);
        }
        return false;
    }
    const qint64 now = (nowUtcMs > 0) ? nowUtcMs : QDateTime::currentMSecsSinceEpoch();
    if (expiresAtUtcMs > 0 && now > expiresAtUtcMs) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Срок действия подтверждения и ключа идемпотентности '%1' истёк; повторный выпуск запрещён.")
                             .arg(idempotencyKey);
        }
        return false;
    }
    return true;
}

QJsonObject AiApprovalRecord::toJson() const
{
    QJsonArray srcs;
    for (const AiDocumentRef &ref : sourceRefs) {
        srcs.append(ref.toJson());
    }
    return QJsonObject{
        {QStringLiteral("approval_id"), approvalId},
        {QStringLiteral("artifact_id"), artifactId},
        {QStringLiteral("approved_sha256"), approvedSha256},
        {QStringLiteral("intended_destination"), intendedDestination},
        {QStringLiteral("source_refs"), srcs},
        {QStringLiteral("rules_version"), rulesVersion},
        {QStringLiteral("approver"), approver},
        {QStringLiteral("purpose"), purpose},
        {QStringLiteral("idempotency_key"), idempotencyKey},
        {QStringLiteral("approved_at_utc_ms"), approvedAtUtcMs},
        {QStringLiteral("expires_at_utc_ms"), expiresAtUtcMs}
    };
}

bool AiApprovalRecord::fromJson(const QJsonObject &obj, AiApprovalRecord &out, QString *errOut)
{
    if (obj.value(QStringLiteral("approval_id")).toString().trimmed().isEmpty() ||
        obj.value(QStringLiteral("approved_sha256")).toString().trimmed().isEmpty() ||
        obj.value(QStringLiteral("idempotency_key")).toString().trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В ApprovalRecord отсутствуют обязательные поля approval_id, approved_sha256 или idempotency_key.");
        return false;
    }
    AiApprovalRecord a;
    a.approvalId = obj.value(QStringLiteral("approval_id")).toString();
    a.artifactId = obj.value(QStringLiteral("artifact_id")).toString();
    a.approvedSha256 = obj.value(QStringLiteral("approved_sha256")).toString().trimmed().toLower();
    a.intendedDestination = obj.value(QStringLiteral("intended_destination")).toString();
    a.rulesVersion = obj.value(QStringLiteral("rules_version")).toString();
    a.approver = obj.value(QStringLiteral("approver")).toString();
    a.purpose = obj.value(QStringLiteral("purpose")).toString();
    a.idempotencyKey = obj.value(QStringLiteral("idempotency_key")).toString();
    a.approvedAtUtcMs = obj.value(QStringLiteral("approved_at_utc_ms")).toInteger(0);
    a.expiresAtUtcMs = obj.value(QStringLiteral("expires_at_utc_ms")).toInteger(0);
    for (const QJsonValue &sv : obj.value(QStringLiteral("source_refs")).toArray()) {
        AiDocumentRef d;
        if (!AiDocumentRef::fromJson(sv.toObject(), d, errOut)) {
            return false;
        }
        a.sourceRefs.append(d);
    }
    out = a;
    return true;
}

// ============================================================================
// AiPublishReceipt
// ============================================================================

QString AiPublishReceipt::stateToString(AiTransactionState s)
{
    switch (s) {
    case AiTransactionState::Preparing: return QStringLiteral("preparing");
    case AiTransactionState::Staged: return QStringLiteral("staged");
    case AiTransactionState::Reviewed: return QStringLiteral("reviewed");
    case AiTransactionState::Approved: return QStringLiteral("approved");
    case AiTransactionState::SubmittedToHost: return QStringLiteral("submitted_to_host");
    case AiTransactionState::Published: return QStringLiteral("published");
    case AiTransactionState::Aborted: return QStringLiteral("aborted");
    case AiTransactionState::UnknownOutcome: return QStringLiteral("unknown_outcome");
    }
    return QStringLiteral("aborted");
}

bool AiPublishReceipt::stateFromString(const QString &str, AiTransactionState &out)
{
    const QString s = str.trimmed().toLower();
    if (s == QLatin1String("preparing")) { out = AiTransactionState::Preparing; return true; }
    if (s == QLatin1String("staged")) { out = AiTransactionState::Staged; return true; }
    if (s == QLatin1String("reviewed")) { out = AiTransactionState::Reviewed; return true; }
    if (s == QLatin1String("approved")) { out = AiTransactionState::Approved; return true; }
    if (s == QLatin1String("submitted_to_host")) { out = AiTransactionState::SubmittedToHost; return true; }
    if (s == QLatin1String("published")) { out = AiTransactionState::Published; return true; }
    if (s == QLatin1String("aborted")) { out = AiTransactionState::Aborted; return true; }
    if (s == QLatin1String("unknown_outcome")) { out = AiTransactionState::UnknownOutcome; return true; }
    return false;
}

QJsonObject AiPublishReceipt::toJson() const
{
    QJsonObject o{
        {QStringLiteral("schema_version"), QStringLiteral("1.0")},
        {QStringLiteral("transaction_id"), transactionId},
        {QStringLiteral("state"), stateToString(state)},
        {QStringLiteral("idempotency_key"), idempotencyKey},
        {QStringLiteral("released_path"), releasedPath},
        {QStringLiteral("released_sha256"), releasedSha256},
        {QStringLiteral("no_effective_changes"), noEffectiveChanges},
        {QStringLiteral("rejected_stale"), rejectedStale},
        {QStringLiteral("deduplicated_replay"), deduplicatedReplay},
        {QStringLiteral("outcome_unknown"), outcomeUnknown},
        {QStringLiteral("blocked_by_policy"), blockedByPolicy}
    };
    if (!artifact.artifactId.isEmpty()) o.insert(QStringLiteral("artifact"), artifact.toJson());
    if (!approval.approvalId.isEmpty()) o.insert(QStringLiteral("approval"), approval.toJson());
    if (!backupPath.isEmpty()) o.insert(QStringLiteral("backup_path"), backupPath);
    if (!hostResponse.isEmpty()) o.insert(QStringLiteral("host_response"), hostResponse);
    if (!error.isEmpty()) o.insert(QStringLiteral("error"), error);
    return o;
}

bool AiPublishReceipt::fromJson(const QJsonObject &obj, AiPublishReceipt &out, QString *errOut)
{
    AiTransactionState st{};
    const QString stStr = obj.value(QStringLiteral("state")).toString();
    if (!stateFromString(stStr, st)) {
        if (errOut) *errOut = QStringLiteral("Неизвестный статус транзакции '%1'.").arg(stStr);
        return false;
    }
    if (obj.value(QStringLiteral("transaction_id")).toString().trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В квитанции транзакции отсутствует transaction_id.");
        return false;
    }

    AiPublishReceipt r;
    r.transactionId = obj.value(QStringLiteral("transaction_id")).toString();
    r.state = st;
    r.idempotencyKey = obj.value(QStringLiteral("idempotency_key")).toString();
    r.releasedPath = obj.value(QStringLiteral("released_path")).toString();
    r.releasedSha256 = obj.value(QStringLiteral("released_sha256")).toString().trimmed().toLower();
    r.backupPath = obj.value(QStringLiteral("backup_path")).toString();
    r.hostResponse = obj.value(QStringLiteral("host_response")).toObject();
    r.error = obj.value(QStringLiteral("error")).toString();
    r.noEffectiveChanges = obj.value(QStringLiteral("no_effective_changes")).toBool(false);
    r.rejectedStale = obj.value(QStringLiteral("rejected_stale")).toBool(false);
    r.deduplicatedReplay = obj.value(QStringLiteral("deduplicated_replay")).toBool(false);
    r.outcomeUnknown = obj.value(QStringLiteral("outcome_unknown")).toBool(false);
    r.blockedByPolicy = obj.value(QStringLiteral("blocked_by_policy")).toBool(false);

    if (obj.contains(QStringLiteral("artifact")) && obj.value(QStringLiteral("artifact")).isObject()) {
        if (!AiArtifactRef::fromJson(obj.value(QStringLiteral("artifact")).toObject(), r.artifact, errOut)) {
            return false;
        }
    }
    if (obj.contains(QStringLiteral("approval")) && obj.value(QStringLiteral("approval")).isObject()) {
        if (!AiApprovalRecord::fromJson(obj.value(QStringLiteral("approval")).toObject(), r.approval, errOut)) {
            return false;
        }
    }
    out = r;
    return true;
}

// ============================================================================
// AiDraftTransaction
// ============================================================================

AiDraftTransaction::~AiDraftTransaction()
{
    mTarget.discard();
}

QString AiDraftTransaction::hostTargetDestination(int targetProjectId, int targetDocId)
{
    return (targetDocId > 0)
        ? QStringLiteral("host://project/%1/doc/%2").arg(targetProjectId).arg(targetDocId)
        : QStringLiteral("host://project/%1/new_doc").arg(targetProjectId);
}

QString AiDraftTransaction::computeSha256Hex(const QString &filePath, qint64 *sizeOut, QString *errOut)
{
    QFile f(filePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть файл для SHA-256 (%1): %2").arg(filePath, f.errorString());
        return {};
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    qint64 total = 0;
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(65536);
        if (chunk.isEmpty() && f.error() != QFile::NoError) {
            if (errOut) *errOut = f.errorString();
            return {};
        }
        total += chunk.size();
        h.addData(chunk);
    }
    if (sizeOut) *sizeOut = total;
    return QString::fromLatin1(h.result().toHex());
}

bool AiDraftTransaction::persistJournal(QString *errOut)
{
    if (mJournalFilePath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не задан путь файла журнала транзакции.");
        return false;
    }
    QJsonObject journal = mReceipt.toJson();
    journal.insert(QStringLiteral("run_id"), mRunCtx.runId);
    journal.insert(QStringLiteral("channel"), mRunCtx.channel);
    journal.insert(QStringLiteral("staging_path"), mTarget.stagingPath());
    journal.insert(QStringLiteral("final_path"), mTarget.finalPath());
    journal.insert(QStringLiteral("intended_destination"), mIntendedDestination);
    journal.insert(QStringLiteral("protected_paths"), QJsonArray::fromStringList(mProtectedPaths));
    journal.insert(QStringLiteral("reviewer_note"), mReviewerNote);
    journal.insert(QStringLiteral("updated_at_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    return writeJsonAtomic(mJournalFilePath, journal, errOut);
}

bool AiDraftTransaction::verifyLocalSourcesFresh(QString *errOut) const
{
    for (const AiDocumentRef &src : mReceipt.artifact.sourceRefs) {
        if (src.sourceKind != QLatin1String("local_file")) continue;
        const QString path = src.displayPath.trimmed();
        if (path.isEmpty() || !QFileInfo(path).isAbsolute()) continue;
        if (!QFileInfo::exists(path)) {
            if (errOut) *errOut = QStringLiteral("Исходный локальный файл исчез перед выпуском: %1").arg(path);
            return false;
        }
        if (!src.sha256.isEmpty()) {
            QString hErr;
            const QString liveSha = computeSha256Hex(path, nullptr, &hErr);
            if (liveSha.isEmpty() || liveSha.compare(src.sha256, Qt::CaseInsensitive) != 0) {
                if (errOut) {
                    *errOut = QStringLiteral("Исходный файл %1 изменился после подготовки черновика (SHA-256 не совпадает).")
                                  .arg(path);
                }
                return false;
            }
        }
    }
    return true;
}

bool AiDraftTransaction::begin(const AiRunContext &runCtx,
                               const QString &format,
                               const QStringList &protectedInputPaths,
                               const QString &requestedOutputPath,
                               const QString &defaultOutDir,
                               const QString &tempDir,
                               const QString &journalDir,
                               bool allowOverwriteExisting,
                               QString *errOut,
                               bool allowTransactionalInPlace)
{
    mTarget.discard();
    mReceipt = AiPublishReceipt{};
    mBegan = false;

    QString denialCode, denialReason;
    if (!runCtx.validate(&denialCode, &denialReason)) {
        mReceipt.state = AiTransactionState::Aborted;
        mReceipt.error = denialReason;
        if (errOut) *errOut = denialReason;
        return false;
    }

    mRunCtx = runCtx;
    mProtectedPaths = protectedInputPaths;

    QString prepErr;
    const QString cleanFmt = format.trimmed().isEmpty() ? QStringLiteral("bin") : format.trimmed().toLower();
    if (!mTarget.prepare(protectedInputPaths,
                         requestedOutputPath,
                         defaultOutDir,
                         tempDir,
                         QStringLiteral("draft"),
                         cleanFmt,
                         cleanFmt,
                         allowOverwriteExisting,
                         prepErr,
                         allowTransactionalInPlace)) {
        mReceipt.state = AiTransactionState::Aborted;
        mReceipt.error = prepErr;
        if (errOut) *errOut = prepErr;
        return false;
    }

    const QString txId = QStringLiteral("tx_") + QUuid::createUuid().toString(QUuid::Id128).left(16);
    mReceipt.transactionId = txId;
    mReceipt.state = AiTransactionState::Preparing;
    mIntendedDestination = mTarget.finalPath();
    mJournalFilePath = QDir(journalDir).filePath(txId + QStringLiteral(".journal.json"));

    if (!persistJournal(errOut)) {
        mTarget.discard();
        mReceipt.state = AiTransactionState::Aborted;
        return false;
    }

    mBegan = true;
    return true;
}

void AiDraftTransaction::setIntendedHostTarget(int targetProjectId, int targetDocId)
{
    mIntendedDestination = hostTargetDestination(targetProjectId, targetDocId);
}

bool AiDraftTransaction::stageProducedArtifact(const QList<AiDocumentRef> &sourceRefs,
                                               const QString &rulesVersion,
                                               bool hasEffectiveChanges,
                                               QString *errOut)
{
    if (!mBegan || mReceipt.state != AiTransactionState::Preparing) {
        if (errOut) *errOut = QStringLiteral("Транзакция черновика не находится в состоянии Preparing.");
        return false;
    }

    const AiScopedRunContext scopedRun(mRunCtx);
    if (mRunCtx.isCancelled()) {
        abort(QStringLiteral("Транзакция отменена до фиксации черновика."));
        if (errOut) *errOut = mReceipt.error;
        return false;
    }

    if (!hasEffectiveChanges) {
        mTarget.discard();
        mReceipt.state = AiTransactionState::Aborted;
        mReceipt.noEffectiveChanges = true;
        mReceipt.error = QStringLiteral("no_effective_changes");
        persistJournal();
        return true;
    }

    const QFileInfo stFi(mTarget.stagingPath());
    if (!stFi.exists() || !stFi.isFile() || stFi.size() <= 0) {
        mTarget.discard();
        mReceipt.state = AiTransactionState::Aborted;
        mReceipt.error = QStringLiteral("Черновой файл результата отсутствует или пуст: %1").arg(mTarget.stagingPath());
        persistJournal();
        if (errOut) *errOut = mReceipt.error;
        return false;
    }

    qint64 bytes = 0;
    QString hashErr;
    const QString sha = computeSha256Hex(mTarget.stagingPath(), &bytes, &hashErr);
    if (sha.isEmpty()) {
        mTarget.discard();
        mReceipt.state = AiTransactionState::Aborted;
        mReceipt.error = hashErr;
        persistJournal();
        if (errOut) *errOut = hashErr;
        return false;
    }

    AiArtifactRef art;
    art.artifactId = QStringLiteral("art_") + sha.left(16);
    art.sha256 = sha;
    art.sizeBytes = bytes;
    art.format = stFi.suffix().toLower();
    art.stagingPath = mTarget.stagingPath();
    art.targetDestination = mIntendedDestination;
    art.ownerRunId = mRunCtx.runId;
    art.sourceRefs = sourceRefs;
    art.rulesVersion = rulesVersion;
    art.createdAtUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);

    mReceipt.artifact = art;
    mReceipt.state = AiTransactionState::Staged;
    return persistJournal(errOut);
}

bool AiDraftTransaction::markReviewed(const QString &reviewerNote, QString *errOut)
{
    if (!mBegan || (mReceipt.state != AiTransactionState::Staged && mReceipt.state != AiTransactionState::Reviewed)) {
        if (errOut) *errOut = QStringLiteral("Для отметки просмотра черновик должен находиться в состоянии Staged.");
        return false;
    }
    mReviewerNote = reviewerNote;
    mReceipt.state = AiTransactionState::Reviewed;
    return persistJournal(errOut);
}

bool AiDraftTransaction::approve(const QString &approver,
                                 const QString &purpose,
                                 const QString &idempotencyKey,
                                 qint64 ttlMs,
                                 qint64 nowUtcMs,
                                 QString *errOut)
{
    if (!mBegan || (mReceipt.state != AiTransactionState::Staged && mReceipt.state != AiTransactionState::Reviewed)) {
        if (errOut) *errOut = QStringLiteral("Подтверждение допускается только после подготовки черновика (Staged/Reviewed).");
        return false;
    }
    if (approver.trimmed().isEmpty() || purpose.trimmed().isEmpty() || idempotencyKey.trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Для подтверждения обязательны approver, purpose и idempotencyKey.");
        return false;
    }

    // Hash live staging artifact at approval time so post-approval tampering is detectable
    qint64 sz = 0;
    QString hashErr;
    const QString liveSha = computeSha256Hex(mTarget.stagingPath(), &sz, &hashErr);
    if (liveSha.isEmpty()) {
        if (errOut) *errOut = hashErr;
        return false;
    }
    if (liveSha != mReceipt.artifact.sha256) {
        if (errOut) *errOut = QStringLiteral("Черновой файл изменился между индексацией и подтверждением.");
        return false;
    }

    const qint64 now = (nowUtcMs > 0) ? nowUtcMs : QDateTime::currentMSecsSinceEpoch();
    AiApprovalRecord app;
    app.approvalId = QStringLiteral("apr_") + QUuid::createUuid().toString(QUuid::Id128).left(12);
    app.artifactId = mReceipt.artifact.artifactId;
    app.approvedSha256 = liveSha;
    app.intendedDestination = mIntendedDestination;
    app.sourceRefs = mReceipt.artifact.sourceRefs;
    app.rulesVersion = mReceipt.artifact.rulesVersion;
    app.approver = approver.trimmed();
    app.purpose = purpose.trimmed();
    app.idempotencyKey = idempotencyKey.trimmed();
    app.approvedAtUtcMs = now;
    app.expiresAtUtcMs = (ttlMs > 0) ? (now + ttlMs) : 0;

    mReceipt.approval = app;
    mReceipt.idempotencyKey = app.idempotencyKey;
    mReceipt.state = AiTransactionState::Approved;
    return persistJournal(errOut);
}

void AiDraftTransaction::abort(const QString &reason)
{
    mTarget.discard();
    mReceipt.state = AiTransactionState::Aborted;
    mReceipt.error = reason;
    if (!mJournalFilePath.isEmpty()) {
        persistJournal();
    }
}

bool AiDraftTransaction::commitLocal(qint64 nowUtcMs, AiPublishReceipt &receiptOut)
{
    QString denialCode, denialReason;
    if (!mRunCtx.validate(&denialCode, &denialReason, nowUtcMs)) {
        abort(denialReason);
        receiptOut = mReceipt;
        return false;
    }
    const AiScopedRunContext scopedRun(mRunCtx);
    if (mReceipt.state != AiTransactionState::Approved) {
        mReceipt.error = QStringLiteral("Локальный выпуск невозможен без подтверждения (Approved).");
        receiptOut = mReceipt;
        return false;
    }

    QString liveErr;
    qint64 liveSz = 0;
    const QString liveSha = computeSha256Hex(mTarget.stagingPath(), &liveSz, &liveErr);
    if (liveSha.isEmpty()) {
        abort(liveErr);
        receiptOut = mReceipt;
        return false;
    }
    AiArtifactRef liveArt = mReceipt.artifact;
    liveArt.sha256 = liveSha;
    liveArt.sizeBytes = liveSz;

    QString valErr;
    if (!mReceipt.approval.validateForRelease(liveArt, mTarget.finalPath(), mReceipt.artifact.rulesVersion, nowUtcMs, &valErr)) {
        mReceipt.error = valErr;
        mTarget.discard();
        mReceipt.state = AiTransactionState::Aborted;
        persistJournal();
        receiptOut = mReceipt;
        return false;
    }

    if (!verifyLocalSourcesFresh(&valErr)) {
        mReceipt.rejectedStale = true;
        mReceipt.error = valErr;
        mTarget.discard();
        mReceipt.state = AiTransactionState::Aborted;
        persistJournal();
        receiptOut = mReceipt;
        return false;
    }

    QString committedPath, commitErr;
    if (!mTarget.commit(committedPath, commitErr)) {
        mReceipt.error = commitErr;
        mReceipt.state = AiTransactionState::Aborted;
        persistJournal();
        receiptOut = mReceipt;
        return false;
    }

    const QString finalSha = computeSha256Hex(mTarget.finalPath(), nullptr, &liveErr);
    if (finalSha.isEmpty() || finalSha.compare(mReceipt.approval.approvedSha256, Qt::CaseInsensitive) != 0) {
        mReceipt.error = QStringLiteral("Контрольный SHA-256 выпущенного файла не совпал с одобренным черновиком.");
        mReceipt.state = AiTransactionState::UnknownOutcome;
        mReceipt.outcomeUnknown = true;
        persistJournal();
        receiptOut = mReceipt;
        return false;
    }

    mReceipt.state = AiTransactionState::Published;
    mReceipt.releasedPath = committedPath;
    mReceipt.releasedSha256 = finalSha;
    mReceipt.backupPath = mTarget.backupPath();
    mReceipt.error.clear();
    persistJournal();
    receiptOut = mReceipt;
    return true;
}

bool AiDraftTransaction::rollbackLocal(QString *errOut)
{
    if (mReceipt.state != AiTransactionState::Published) {
        if (errOut) *errOut = QStringLiteral("Откат возможен только для зафиксированной локальной транзакции.");
        return false;
    }
    QString rbErr;
    if (!mTarget.rollbackCommitted(&rbErr)) {
        // Fallback: if transaction was recovered or backupPath is stored in receipt
        if (!mReceipt.backupPath.isEmpty() && QFileInfo::exists(mReceipt.backupPath) &&
            !mReceipt.releasedPath.isEmpty()) {
            if (!AiFileBoundaryPolicy::atomicReplaceFile(mReceipt.backupPath, mReceipt.releasedPath, true, &rbErr)) {
                if (errOut) *errOut = rbErr;
                return false;
            }
            mReceipt.backupPath.clear();
        } else {
            if (errOut) *errOut = rbErr;
            return false;
        }
    } else {
        mReceipt.backupPath.clear();
    }
    mReceipt.state = AiTransactionState::Aborted;
    mReceipt.error = QStringLiteral("rolled_back");
    if (!mJournalFilePath.isEmpty()) {
        persistJournal();
    }
    return true;
}

bool AiDraftTransaction::commitToHost(const IAiHostBridge &host,
                                      int targetProjectId,
                                      int targetDocId,
                                      const QList<AiHostSourceGuard> &sourceGuards,
                                      QHash<QString, QJsonObject> &idempotencyRegistry,
                                      const HostStatusQueryFn &statusQuery,
                                      qint64 nowUtcMs,
                                      AiPublishReceipt &receiptOut,
                                      bool simulateLostResponse)
{
    QString denialCode, denialReason;
    if (!mRunCtx.validate(&denialCode, &denialReason, nowUtcMs)) {
        abort(denialReason);
        receiptOut = mReceipt;
        return false;
    }
    const AiScopedRunContext scopedRun(mRunCtx);
    if (!mRunCtx.accessContext.allowProjectMutate || mRunCtx.accessContext.forceNoDbUpload) {
        mReceipt.blockedByPolicy = true;
        abort(QStringLiteral("Публикация в хост запрещена политикой текущего запуска."));
        receiptOut = mReceipt;
        return false;
    }
    if (mReceipt.state != AiTransactionState::Approved) {
        mReceipt.error = QStringLiteral("Публикация в хост невозможна без подтверждения (Approved).");
        receiptOut = mReceipt;
        return false;
    }

    const QString dest = hostTargetDestination(targetProjectId, targetDocId);
    qint64 liveSz = 0;
    QString liveErr;
    const QString liveSha = computeSha256Hex(mTarget.stagingPath(), &liveSz, &liveErr);
    if (liveSha.isEmpty()) {
        abort(liveErr);
        receiptOut = mReceipt;
        return false;
    }
    AiArtifactRef liveArt = mReceipt.artifact;
    liveArt.sha256 = liveSha;
    liveArt.sizeBytes = liveSz;

    QString valErr;
    if (!mReceipt.approval.validateForRelease(liveArt, dest, mReceipt.artifact.rulesVersion, nowUtcMs, &valErr)) {
        mReceipt.error = valErr;
        abort(valErr);
        receiptOut = mReceipt;
        return false;
    }

    if (!verifyLocalSourcesFresh(&valErr)) {
        mReceipt.rejectedStale = true;
        abort(valErr);
        receiptOut = mReceipt;
        return false;
    }

    // Persist intent BEFORE external host call so crash/lost-response recovery can inspect it
    mReceipt.state = AiTransactionState::SubmittedToHost;
    persistJournal();

    AiHostPublishRequest pubReq;
    pubReq.targetProjectId = targetProjectId;
    pubReq.targetDocId = targetDocId;
    pubReq.localArtifactPath = mTarget.stagingPath();
    pubReq.idempotencyKey = mReceipt.approval.idempotencyKey;
    pubReq.comment = mReceipt.approval.purpose;
    pubReq.expectedSourceGuards = sourceGuards;

    const AiHostPublishResult pubRes = AiHostRevisionCoordinator::publishWithVersionGuard(
        host, pubReq, idempotencyRegistry);

    if (simulateLostResponse) {
        // Host may have already processed the write; resolve ONLY via status query if available
        if (statusQuery) {
            QJsonObject qResp;
            bool found = false;
            QString qErr;
            if (statusQuery(pubReq.idempotencyKey, qResp, found, qErr) && found) {
                mTarget.discard();
                mReceipt.state = AiTransactionState::Published;
                mReceipt.hostResponse = qResp;
                mReceipt.releasedPath = dest;
                mReceipt.releasedSha256 = liveSha;
                mReceipt.error.clear();
                persistJournal();
                receiptOut = mReceipt;
                return true;
            }
        }
        mReceipt.state = AiTransactionState::UnknownOutcome;
        mReceipt.outcomeUnknown = true;
        mReceipt.error = QStringLiteral("Ответ хоста потерян после передачи запроса; результат неизвестен, повторная отправка остановлена.");
        persistJournal();
        receiptOut = mReceipt;
        return false;
    }

    if (pubRes.blockedByPolicy) {
        mReceipt.blockedByPolicy = true;
        abort(pubRes.error);
        receiptOut = mReceipt;
        return false;
    }
    if (pubRes.rejectedStale) {
        mReceipt.rejectedStale = true;
        abort(pubRes.error);
        receiptOut = mReceipt;
        return false;
    }
    if (!pubRes.ok) {
        abort(pubRes.error);
        receiptOut = mReceipt;
        return false;
    }

    // Staging file is temporary for host upload — discard only our own staging path after success
    mTarget.discard();
    mReceipt.state = AiTransactionState::Published;
    mReceipt.deduplicatedReplay = pubRes.deduplicatedReplay;
    mReceipt.hostResponse = pubRes.hostResponse;
    mReceipt.releasedPath = dest;
    mReceipt.releasedSha256 = liveSha;
    mReceipt.error.clear();
    persistJournal();
    receiptOut = mReceipt;
    return true;
}

AiPublishReceipt AiDraftTransaction::recoverFromJournal(const QString &journalFilePath,
                                                          const HostStatusQueryFn &statusQuery,
                                                          qint64 nowUtcMs)
{
    AiPublishReceipt rec;
    QFile jf(journalFilePath);
    if (!jf.exists() || !jf.open(QIODevice::ReadOnly)) {
        rec.state = AiTransactionState::Aborted;
        rec.error = QStringLiteral("Не удалось открыть журнал транзакции %1: %2").arg(journalFilePath, jf.errorString());
        return rec;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(jf.readAll());
    if (!doc.isObject()) {
        rec.state = AiTransactionState::Aborted;
        rec.error = QStringLiteral("Некорректный JSON журнала транзакции: %1").arg(journalFilePath);
        return rec;
    }
    const QJsonObject jObj = doc.object();
    QString parseErr;
    if (!AiPublishReceipt::fromJson(jObj, rec, &parseErr)) {
        rec.state = AiTransactionState::Aborted;
        rec.error = parseErr;
        return rec;
    }

    QStringList protectedPaths;
    for (const QJsonValue &pv : jObj.value(QStringLiteral("protected_paths")).toArray()) {
        protectedPaths << pv.toString();
    }
    const QString staging = jObj.value(QStringLiteral("staging_path")).toString();
    const QString finalDest = jObj.value(QStringLiteral("final_path")).toString();
    const QString intended = jObj.value(QStringLiteral("intended_destination")).toString();

    auto cleanupOwnedStaging = [&]() {
        if (isSafeToDeleteStagingPath(staging, protectedPaths, finalDest) && QFileInfo::exists(staging)) {
            QFile::remove(staging);
        }
    };

    if (rec.state == AiTransactionState::Preparing ||
        rec.state == AiTransactionState::Staged ||
        rec.state == AiTransactionState::Reviewed ||
        rec.state == AiTransactionState::Approved) {
        cleanupOwnedStaging();
        rec.state = AiTransactionState::Aborted;
        rec.error = QStringLiteral("Черновая транзакция остановлена до передачи хосту и безопасно очищена.");
    } else if (rec.state == AiTransactionState::SubmittedToHost ||
               rec.state == AiTransactionState::UnknownOutcome) {
        if (statusQuery && !rec.idempotencyKey.trimmed().isEmpty()) {
            QJsonObject qResp;
            bool found = false;
            QString qErr;
            if (statusQuery(rec.idempotencyKey, qResp, found, qErr)) {
                if (found) {
                    cleanupOwnedStaging();
                    rec.state = AiTransactionState::Published;
                    rec.outcomeUnknown = false;
                    rec.hostResponse = qResp;
                    if (rec.releasedPath.isEmpty()) rec.releasedPath = intended;
                    if (rec.releasedSha256.isEmpty()) rec.releasedSha256 = rec.artifact.sha256;
                    rec.error.clear();
                } else {
                    cleanupOwnedStaging();
                    rec.state = AiTransactionState::Aborted;
                    rec.outcomeUnknown = false;
                    rec.error = QStringLiteral("Запрос '%1' не зарегистрирован хостом; повторная отправка без нового одобрения запрещена.")
                                    .arg(rec.idempotencyKey);
                }
            } else {
                rec.state = AiTransactionState::UnknownOutcome;
                rec.outcomeUnknown = true;
                rec.error = QStringLiteral("Ошибка опроса статуса операции у хоста (%1); повторная отправка остановлена.").arg(qErr);
            }
        } else {
            rec.state = AiTransactionState::UnknownOutcome;
            rec.outcomeUnknown = true;
            rec.error = QStringLiteral("Хост не поддерживает запрос состояния по idempotency_key; результат неизвестен, повторная отправка остановлена.");
        }
    }
    Q_UNUSED(nowUtcMs);

    QJsonObject updated = jObj;
    const QJsonObject recJson = rec.toJson();
    for (auto it = recJson.constBegin(); it != recJson.constEnd(); ++it) {
        updated.insert(it.key(), it.value());
    }
    updated.insert(QStringLiteral("recovered_at_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    writeJsonAtomic(journalFilePath, updated, nullptr);
    return rec;
}

// ============================================================================
// S2-06: AiTurnFileRollbackJournal
// ============================================================================

AiTurnFileRollbackJournal::~AiTurnFileRollbackJournal()
{
    clear();
}

void AiTurnFileRollbackJournal::clear()
{
    mOwnerLock.reset();
    if (!mSessionBackupDir.isEmpty() && QDir(mSessionBackupDir).exists()) {
        QDir(mSessionBackupDir).removeRecursively();
    }
    mSessionBackupDir.clear();
    mSnapshots.clear();
    mIndexByKey.clear();
    mKnownEntries.clear();
    mMissingFolders.clear();
    mTurnStartUtcMs = 0;
    mBackupSeq = 0;
}

bool AiTurnFileRollbackJournal::beginTurn(const QString &journalBaseDir)
{
    clear();
    const QString root = journalBaseDir.trimmed().isEmpty()
        ? (QDir::tempPath() + QStringLiteral("/aicore_turn_rollback"))
        : journalBaseDir.trimmed();
    removeAbandonedBackups(root);
    mSessionBackupDir = QDir(root).filePath(
        QStringLiteral("turn_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(12)));
    mTurnStartUtcMs = QDateTime::currentMSecsSinceEpoch();
    if (!QDir().mkpath(mSessionBackupDir)) return false;
    mOwnerLock = std::make_unique<QLockFile>(mSessionBackupDir + QStringLiteral("/owner.lock"));
    mOwnerLock->setStaleLockTime(0); // never stale by age, only when the owner is gone
    mOwnerLock->tryLock(0);
    return true;
}

void AiTurnFileRollbackJournal::removeAbandonedBackups(const QString &root)
{
    const QFileInfo own(QDir::tempPath() + QStringLiteral("/aicore_turn_rollback"));
    if (!own.isDir() || own.isSymLink() || own.isJunction() ||
        QDir::cleanPath(QFileInfo(root).absoluteFilePath()) != QDir::cleanPath(own.absoluteFilePath())) {
        return;
    }
    static const QRegularExpression ownName(QStringLiteral("^turn_[0-9a-f]{12}$"));
    const QDateTime weekAgo = QDateTime::currentDateTimeUtc().addDays(-7);
    const QFileInfoList dirs = QDir(own.absoluteFilePath()).entryInfoList(
        QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    for (const QFileInfo &fi : dirs) {
        if (fi.isJunction() || !ownName.match(fi.fileName()).hasMatch() || fi.lastModified() >= weekAgo) continue;
        QLockFile owner(fi.absoluteFilePath() + QStringLiteral("/owner.lock"));
        owner.setStaleLockTime(0);
        if (!owner.tryLock(0)) continue; // another window can still undo with these copies
        owner.unlock();
        QDir(fi.absoluteFilePath()).removeRecursively();
    }
}

QString AiTurnFileRollbackJournal::normalizeKey(const QString &path)
{
    if (path.trimmed().isEmpty()) return {};
    const QString clean = realTarget(path);
#ifdef Q_OS_WIN
    return clean.toLower();
#else
    return clean;
#endif
}

QString AiTurnFileRollbackJournal::sha256HexOfFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) return {};
    return QString::fromLatin1(h.result().toHex());
}

QString AiTurnFileRollbackJournal::realTarget(const QString &path)
{
    const QFileInfo fi(path.trimmed());
    const QString target = fi.isSymLink() ? fi.symLinkTarget() : QString();
    if (target.isEmpty()) return QDir::cleanPath(fi.absoluteFilePath());
    const QString canonical = fi.canonicalFilePath(); // follows a chain of links, empty for a dangling one
    return canonical.isEmpty() ? QDir::cleanPath(target) : canonical;
}

QString AiTurnFileRollbackJournal::stateOfFile(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) return QStringLiteral("-");
    const QString sha = sha256HexOfFile(path);
    return sha.isEmpty() ? QStringLiteral("?") : sha;
}

QString AiTurnFileRollbackJournal::beforeState(const AiTurnFileSnapshot &s)
{
    if (!s.existedBefore) return QStringLiteral("-");
    return s.beforeSha256.isEmpty() ? QStringLiteral("?") : s.beforeSha256;
}

bool AiTurnFileRollbackJournal::isChangedByTool(const AiTurnFileSnapshot &s)
{
    if (s.unannounced) return true;
    const QString before = beforeState(s);
    if (before != QLatin1String("?") && s.afterState == before) return false;
    const QString now = stateOfFile(s.targetPath);
    return now == QLatin1String("?") || now != before;
}

void AiTurnFileRollbackJournal::rememberMissingFolders(const QString &dirPath)
{
    QString dir = QDir::cleanPath(QFileInfo(dirPath).absoluteFilePath());
    while (!QFileInfo::exists(dir)) {
        if (!mMissingFolders.contains(dir)) mMissingFolders.append(dir);
        const QString parent = QFileInfo(dir).absolutePath();
        if (parent == dir) break;
        dir = parent;
    }
}

void AiTurnFileRollbackJournal::snapshotBeforeWrite(const QString &filePath, const QString &toolName)
{
    const QString key = normalizeKey(filePath);
    if (key.isEmpty()) return;
    const QString absPath = realTarget(filePath);
    const int known = mIndexByKey.value(key, -1);
    if (known >= 0) {
        AiTurnFileSnapshot &s = mSnapshots[known];
        const bool sameAsLeft = s.afterState.isEmpty() || stateOfFile(absPath) == s.afterState;
        if (s.unannounced || sameAsLeft) {
            s.toolName = toolName;
            s.afterState.clear();
            return;
        }
        // The user changed the file after the previous tool: undo must return to this version.
    }
    if (mSessionBackupDir.isEmpty()) beginTurn();

    AiTurnFileSnapshot snap;
    snap.targetPath = absPath;
    snap.toolName = toolName;

    const QFileInfo fi(absPath);
    if (fi.exists() && fi.isFile()) {
        snap.existedBefore = true;
        // Named by number only: a long document name must not make the copy fail.
        const QString bakPath = QDir(mSessionBackupDir).filePath(
            QStringLiteral("bak_%1").arg(++mBackupSeq, 4, 10, QLatin1Char('0')));
        if (QFile::copy(absPath, bakPath) && QFileInfo(bakPath).size() == QFileInfo(absPath).size()) {
            snap.backupPath = bakPath;
            snap.beforeSha256 = sha256HexOfFile(bakPath);
        } else {
            QFile::remove(bakPath);
            snap.beforeSha256 = sha256HexOfFile(absPath);
        }
    } else {
        rememberMissingFolders(fi.absolutePath());
    }

    if (known >= 0) {
        mSnapshots[known] = snap;
        return;
    }
    mIndexByKey.insert(key, mSnapshots.size());
    mSnapshots.append(snap);
}

void AiTurnFileRollbackJournal::recordTouchedPath(const QString &filePath, const QString &toolName)
{
    const QString key = normalizeKey(filePath);
    if (key.isEmpty()) return;
    const QString absPath = realTarget(filePath);
    const int known = mIndexByKey.value(key, -1);
    if (known >= 0) {
        // A path not announced for this call keeps its recorded state: a difference may be the user's work.
        AiTurnFileSnapshot &s = mSnapshots[known];
        if (s.afterState.isEmpty()) s.afterState = stateOfFile(absPath);
        return;
    }
    const QFileInfo fi(absPath);
    if (!fi.exists() || !fi.isFile()) return;
    const Origin origin = originOf(absPath);
    if (origin == Origin::Unchanged) return;
    AiTurnFileSnapshot snap;
    snap.targetPath = absPath;
    snap.existedBefore = origin != Origin::New;
    snap.unannounced = snap.existedBefore;
    snap.toolName = toolName;
    snap.afterState = stateOfFile(absPath);
    if (origin == Origin::New) {
        for (QString dir = fi.absolutePath(); originOf(dir) == Origin::New; dir = QFileInfo(dir).absolutePath()) {
            if (!mMissingFolders.contains(dir)) mMissingFolders.append(dir);
        }
    }
    mIndexByKey.insert(key, mSnapshots.size());
    mSnapshots.append(snap);
}

void AiTurnFileRollbackJournal::recordToolFinished(const QString &toolName)
{
    for (AiTurnFileSnapshot &s : mSnapshots) {
        if (s.afterState.isEmpty() && s.toolName == toolName) s.afterState = stateOfFile(s.targetPath);
    }
}

void AiTurnFileRollbackJournal::recordTurnFinished()
{
    for (AiTurnFileSnapshot &s : mSnapshots) {
        if (s.afterState.isEmpty()) s.afterState = stateOfFile(s.targetPath);
    }
}

QString AiTurnFileRollbackJournal::signatureOfFile(const QFileInfo &fi)
{
    return QStringLiteral("%1:%2").arg(fi.size()).arg(fi.lastModified().toMSecsSinceEpoch());
}

void AiTurnFileRollbackJournal::rememberExistingEntries(const QString &dirPath)
{
    const QString dirKey = normalizeKey(dirPath);
    if (dirKey.isEmpty()) return;
    QHash<QString, QString> &known = mKnownEntries[dirKey];
    const QFileInfoList entries =
        QDir(dirPath).entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : entries) {
        const QString key = normalizeKey(fi.absoluteFilePath());
        // The first sight wins; files this turn created are already in the journal.
        if (!known.contains(key) && !mIndexByKey.contains(key)) known.insert(key, signatureOfFile(fi));
    }
}

void AiTurnFileRollbackJournal::snapshotDirectoryBeforeWrite(const QString &dirPath, const QString &toolName)
{
    constexpr int kMaxFiles = 200;
    constexpr qint64 kMaxBytes = 100LL * 1024 * 1024;
    rememberMissingFolders(dirPath);
    rememberExistingEntries(dirPath);
    QFileInfoList files;
    qint64 bytes = 0;
    bool small = true;
    QDirIterator it(dirPath, QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                    QDirIterator::Subdirectories);
    int visited = 0;
    while (it.hasNext() && ++visited <= 5000) {
        const QFileInfo fi = it.nextFileInfo();
        if (fi.isDir()) {
            rememberExistingEntries(fi.absoluteFilePath());
            continue;
        }
        bytes += fi.size();
        small = small && files.size() < kMaxFiles && bytes <= kMaxBytes;
        if (small) files.append(fi);
    }
    if (!small) return;
    for (const QFileInfo &fi : files) snapshotBeforeWrite(fi.absoluteFilePath(), toolName);
}

AiTurnFileRollbackJournal::Origin AiTurnFileRollbackJournal::originOf(const QString &absPath) const
{
    const QFileInfo fi(absPath);
    QString child = normalizeKey(absPath);
    QString dir = fi.absolutePath();
    while (true) {
        const auto known = mKnownEntries.constFind(normalizeKey(dir));
        if (known != mKnownEntries.constEnd()) {
            const auto entry = known->constFind(child);
            if (entry == known->constEnd()) return Origin::New; // the file or its folder was not there
            if (child == normalizeKey(absPath)) {
                return entry.value() == signatureOfFile(fi) ? Origin::Unchanged : Origin::Existing;
            }
            break; // an existing subfolder nobody looked into
        }
        const QString parent = QFileInfo(dir).absolutePath();
        if (parent == dir) break;
        child = normalizeKey(dir);
        dir = parent;
    }
    // Two seconds cover the clock step of network drives.
    return fi.lastModified().toMSecsSinceEpoch() < mTurnStartUtcMs - 2000 ? Origin::Unchanged : Origin::Existing;
}

bool AiTurnFileRollbackJournal::hasRollbackableChanges() const
{
    return changedFileCount() > 0;
}

int AiTurnFileRollbackJournal::changedFileCount() const
{
    return int(touchedPaths().size());
}

QStringList AiTurnFileRollbackJournal::touchedPaths() const
{
    QStringList out;
    for (const AiTurnFileSnapshot &s : mSnapshots) {
        if (isChangedByTool(s)) out.append(s.targetPath);
    }
    return out;
}

bool AiTurnFileRollbackJournal::rollbackAll(QStringList &restoredPathsOut,
                                            QStringList &deletedPathsOut,
                                            QString *errOut)
{
    restoredPathsOut.clear();
    deletedPathsOut.clear();
    QStringList errors;
    QList<AiTurnFileSnapshot> left;
    const auto keep = [&](const AiTurnFileSnapshot &s, const QString &why) {
        errors.append(why.arg(s.targetPath));
        left.prepend(s);
    };

    // Roll back in reverse order
    for (int i = mSnapshots.size() - 1; i >= 0; --i) {
        const AiTurnFileSnapshot &s = mSnapshots.at(i);
        if (!isChangedByTool(s)) continue;
        const QString now = stateOfFile(s.targetPath);
        if (!s.unannounced && !s.afterState.isEmpty() && now != s.afterState) {
            keep(s, now == QLatin1String("-")
                        ? QStringLiteral("Файл удалён или переименован после работы программы, не восстановлен: %1")
                        : QStringLiteral("Файл изменён после работы программы, оставлен как есть: %1"));
            continue;
        }
        if (!s.existedBefore) {
            if (QFile::remove(s.targetPath)) {
                deletedPathsOut.append(s.targetPath);
            } else {
                keep(s, QStringLiteral("Не удалось удалить созданный файл: %1"));
            }
            continue;
        }
        if (s.backupPath.isEmpty() || !QFileInfo::exists(s.backupPath)) {
            keep(s, QStringLiteral("Отсутствует резервная копия для восстановления: %1"));
            continue;
        }
        const QString folder = QFileInfo(s.targetPath).absolutePath();
        QDir().mkpath(folder);
        const QString tmpRestore = folder + QStringLiteral("/.aicore_undo_%1.tmp")
                                                .arg(QUuid::createUuid().toString(QUuid::Id128).left(12));
        if (!QFile::copy(s.backupPath, tmpRestore) || sha256HexOfFile(tmpRestore) != s.beforeSha256) {
            QFile::remove(tmpRestore);
            keep(s, QStringLiteral("Не удалось скопировать резервную копию для: %1"));
            continue;
        }
        if (!AiFileBoundaryPolicy::atomicReplaceFile(tmpRestore, s.targetPath, true)) {
            QFile::remove(tmpRestore);
            keep(s, QStringLiteral("Не удалось восстановить файл: %1"));
            continue;
        }
        restoredPathsOut.append(s.targetPath);
    }

    // The deepest folders first; a folder with anything in it stays.
    std::sort(mMissingFolders.begin(), mMissingFolders.end(),
              [](const QString &a, const QString &b) { return a.size() > b.size(); });
    for (const QString &dir : std::as_const(mMissingFolders)) QDir().rmdir(dir);

    if (!errors.isEmpty()) {
        mSnapshots = left;
        mIndexByKey.clear();
        for (int i = 0; i < mSnapshots.size(); ++i) mIndexByKey.insert(normalizeKey(mSnapshots.at(i).targetPath), i);
        if (errOut) *errOut = errors.join(QStringLiteral("; "));
        return false;
    }

    clear();
    return true;
}
