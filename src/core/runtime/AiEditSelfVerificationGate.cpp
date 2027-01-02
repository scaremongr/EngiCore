#include "AiEditSelfVerificationGate.h"
#include "AiDwgEngine.h"
#include "AiOoxmlArchive.h"
#include "documents/AiOoxmlPackage.h"
#include "documents/AiWordDocumentModel.h"
#include "twin/AiBuildingIr.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLibrary>
#include <QPdfDocument>
#include <QSet>

QString aiRunDeliveryStatusToString(AiRunDeliveryStatus status)
{
    switch (status) {
    case AiRunDeliveryStatus::Answer:           return QStringLiteral("answer");
    case AiRunDeliveryStatus::Draft:            return QStringLiteral("draft");
    case AiRunDeliveryStatus::PartialResult:    return QStringLiteral("partial_result");
    case AiRunDeliveryStatus::Waiting:          return QStringLiteral("waiting");
    case AiRunDeliveryStatus::VerifiedDelivery: return QStringLiteral("verified_delivery");
    case AiRunDeliveryStatus::Error:            return QStringLiteral("error");
    }
    return QStringLiteral("error");
}

QJsonObject AiEditVerificationOutcome::toJson() const
{
    return QJsonObject{
        {QStringLiteral("passed"), passed},
        {QStringLiteral("status"), status},
        {QStringLiteral("verified_checks"), QJsonArray::fromStringList(verifiedChecks)},
        {QStringLiteral("failed_checks"), QJsonArray::fromStringList(failedChecks)},
        {QStringLiteral("clarification_prompt"), clarificationPrompt},
        {QStringLiteral("before_sha256"), beforeSha256},
        {QStringLiteral("after_sha256"), afterSha256}
    };
}

AiEditVerificationOutcome AiEditVerificationOutcome::fromJson(const QJsonObject &obj)
{
    AiEditVerificationOutcome out;
    out.passed = obj.value(QStringLiteral("passed")).toBool(false);
    out.status = obj.value(QStringLiteral("status")).toString(QStringLiteral("rejected_corrupt_output"));
    for (const QJsonValue &v : obj.value(QStringLiteral("verified_checks")).toArray()) {
        out.verifiedChecks << v.toString();
    }
    for (const QJsonValue &v : obj.value(QStringLiteral("failed_checks")).toArray()) {
        out.failedChecks << v.toString();
    }
    out.clarificationPrompt = obj.value(QStringLiteral("clarification_prompt")).toString();
    out.beforeSha256 = obj.value(QStringLiteral("before_sha256")).toString();
    out.afterSha256 = obj.value(QStringLiteral("after_sha256")).toString();
    return out;
}

QJsonObject AiTargetVerificationRecord::toJson() const
{
    return QJsonObject{
        {QStringLiteral("target_key"), targetKey},
        {QStringLiteral("before_revision"), beforeRevision},
        {QStringLiteral("revision"), revision},
        {QStringLiteral("tool_name"), toolName},
        {QStringLiteral("outcome"), outcome.toJson()},
        {QStringLiteral("file_exists_and_hashed"), fileExistsAndHashed},
        {QStringLiteral("effective_edit_confirmed"), effectiveEditConfirmed},
        {QStringLiteral("domain_validator_passed"), domainValidatorPassed},
        {QStringLiteral("published"), published},
        {QStringLiteral("stale"), stale},
        {QStringLiteral("stale_reason"), staleReason},
        {QStringLiteral("checked_at_utc_ms"), checkedAtUtcMs}
    };
}

AiTargetVerificationRecord AiTargetVerificationRecord::fromJson(const QJsonObject &obj)
{
    AiTargetVerificationRecord rec;
    rec.targetKey = obj.value(QStringLiteral("target_key")).toString();
    rec.beforeRevision = obj.value(QStringLiteral("before_revision")).toString();
    rec.revision = obj.value(QStringLiteral("revision")).toString();
    rec.toolName = obj.value(QStringLiteral("tool_name")).toString();
    rec.outcome = AiEditVerificationOutcome::fromJson(obj.value(QStringLiteral("outcome")).toObject());
    const bool legacyPassed = rec.outcome.passed;
    rec.fileExistsAndHashed = obj.value(QStringLiteral("file_exists_and_hashed")).toBool(legacyPassed && !rec.revision.isEmpty());
    rec.effectiveEditConfirmed = obj.value(QStringLiteral("effective_edit_confirmed")).toBool(legacyPassed);
    rec.domainValidatorPassed = obj.value(QStringLiteral("domain_validator_passed")).toBool(legacyPassed);
    rec.published = obj.value(QStringLiteral("published")).toBool(false);
    rec.stale = obj.value(QStringLiteral("stale")).toBool(false);
    rec.staleReason = obj.value(QStringLiteral("stale_reason")).toString();
    rec.checkedAtUtcMs = static_cast<qint64>(obj.value(QStringLiteral("checked_at_utc_ms")).toDouble(0));
    return rec;
}

namespace {

bool looksLikeFilePath(const QString &key)
{
    return key.contains(QLatin1Char('/')) || key.contains(QLatin1Char('\\')) ||
           (key.size() >= 3 && key[1] == QLatin1Char(':'));
}

QString depPairKey(const QString &derivedKey, const QString &upstreamKey)
{
    return derivedKey + QLatin1Char('|') + upstreamKey;
}

bool isSyntheticCallTargetKey(const QString &targetKey)
{
    return targetKey.contains(QLatin1Char('#')) && !looksLikeFilePath(targetKey);
}

QString toolFamilyKey(const QString &toolName)
{
    const QString t = toolName.trimmed().toLower();
    if (t.contains(QLatin1String("dwg")) || t.contains(QLatin1String("cad"))) {
        return QStringLiteral("dwg");
    }
    if (t.contains(QLatin1String("word")) || t.contains(QLatin1String("docx"))) {
        return QStringLiteral("docx");
    }
    if (t.contains(QLatin1String("excel")) || t.contains(QLatin1String("xlsx"))) {
        return QStringLiteral("xlsx");
    }
    if (t.contains(QLatin1String("pdf")) || t.contains(QLatin1String("album")) || t.contains(QLatin1String("booklet"))) {
        return QStringLiteral("pdf");
    }
    if (t.contains(QLatin1String("ifc")) || t.contains(QLatin1String("bim"))) {
        return QStringLiteral("ifc");
    }
    return t;
}

bool sameToolFamily(const QString &a, const QString &b)
{
    if (a.isEmpty() || b.isEmpty()) return false;
    if (a == b) return true;
    return toolFamilyKey(a) == toolFamilyKey(b);
}

QString canonicalFormatGroup(const QString &pathKey)
{
    const QString ext = QFileInfo(pathKey).suffix().trimmed().toLower();
    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) return QStringLiteral("cad2d");
    if (ext == QLatin1String("doc") || ext == QLatin1String("docx")) return QStringLiteral("word");
    if (ext == QLatin1String("xls") || ext == QLatin1String("xlsx")) return QStringLiteral("excel");
    return ext;
}

bool isSameFormatFilePair(const QString &a, const QString &b)
{
    if (!looksLikeFilePath(a) || !looksLikeFilePath(b)) return false;
    const QString fa = canonicalFormatGroup(a);
    const QString fb = canonicalFormatGroup(b);
    return !fa.isEmpty() && fa == fb;
}

} // namespace

QString AiTargetVerificationLedger::normalizeTargetKey(const QString &rawTarget)
{
    const QString trimmed = rawTarget.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }
    if (looksLikeFilePath(trimmed)) {
        const QFileInfo fi(trimmed);
#ifdef Q_OS_WIN
        return QDir::cleanPath(fi.absoluteFilePath()).toLower();
#else
        return QDir::cleanPath(fi.absoluteFilePath());
#endif
    }
    return trimmed;
}

void AiTargetVerificationLedger::clear()
{
    mByTarget.clear();
    mLastVerifiedByTarget.clear();
    mSupersededFailures.clear();
    mDependencies.clear();
    mUpstreamShaAtBind.clear();
    mDerivedMtimeAtBind.clear();
    mDerivedBindSeq.clear();
    mSupersededBySuccessor.clear();
    mSuccessorCreatedSeq.clear();
    mMutationSeq = 0;
}

int AiTargetVerificationLedger::healSupersededFailuresForTool(const QString &toolName,
                                                              const QString &verifiedTargetKey)
{
    int healed = 0;
    const QString normVerified = normalizeTargetKey(verifiedTargetKey);
    for (auto it = mByTarget.begin(); it != mByTarget.end(); ) {
        const QString &key = it.key();
        const AiTargetVerificationRecord &entry = it.value();
        if (key != normVerified
            && !entry.outcome.passed
            && isSyntheticCallTargetKey(key)
            && sameToolFamily(entry.toolName, toolName)) {
            mSupersededFailures.append(entry);
            it = mByTarget.erase(it);
            ++healed;
        } else {
            ++it;
        }
    }
    return healed;
}

int AiTargetVerificationLedger::healWrongPathFailures(const QString &toolName,
                                                      const QString &verifiedTargetKey,
                                                      const QString &userRequest)
{
    static const QRegularExpression kNoFile(QStringLiteral("не найден|не удалось открыть|не существует|not found|cannot open"),
                                            QRegularExpression::CaseInsensitiveOption);
    const QString normVerified = normalizeTargetKey(verifiedTargetKey);
    const QFileInfo done(normVerified);
    int healed = 0;
    for (auto it = mByTarget.begin(); it != mByTarget.end();) {
        const AiTargetVerificationRecord &entry = it.value();
        const QFileInfo failed(it.key());
        const bool withoutPath = !entry.outcome.passed && entry.toolName == toolName && isSyntheticCallTargetKey(it.key());
        const bool wrongPath = withoutPath ||
                               (!entry.outcome.passed && entry.toolName == toolName && looksLikeFilePath(it.key()) &&
                               failed != done && !failed.exists() && failed.suffix() == done.suffix() &&
                               (failed.fileName() == done.fileName() ||
                                (kNoFile.match(entry.outcome.failedChecks.join(QLatin1Char(' '))).hasMatch() &&
                                 !userRequest.contains(failed.fileName(), Qt::CaseInsensitive))));
        if (wrongPath) {
            mSupersededFailures.append(entry);
            it = mByTarget.erase(it);
            ++healed;
            continue;
        }
        // Universal recovery: if an agent-created artifact `it.key()` was ALREADY verified earlier in this run,
        // a later edit attempt on `it.key()` failed without corrupting `it.key()` on disk, and the agent recovered
        // by building a new verified same-format file `normVerified`, restore `it.key()` to verified and link lineage.
        if (it.key() != normVerified &&
            !entry.outcome.passed &&
            sameToolFamily(entry.toolName, toolName) &&
            isSameFormatFilePair(it.key(), normVerified) &&
            !userRequest.contains(failed.fileName(), Qt::CaseInsensitive)) {
            const auto prevVerIt = mLastVerifiedByTarget.constFind(it.key());
            if (prevVerIt != mLastVerifiedByTarget.constEnd() &&
                QFileInfo::exists(it.key()) &&
                !prevVerIt->revision.isEmpty() &&
                AiEditSelfVerificationGate::computeFileSha256Hex(it.key()) == prevVerIt->revision) {
                mSupersededFailures.append(entry);
                *it = prevVerIt.value();
                mSupersededBySuccessor.insert(it.key(), normVerified);
                mSuccessorCreatedSeq.insert(normVerified, ++mMutationSeq);
                ++healed;
                ++it;
                continue;
            }
        }
        ++it;
    }
    return healed;
}

void AiTargetVerificationLedger::recordAssessment(const AiTargetVerificationRecord &record)
{
    const QString normKey = normalizeTargetKey(record.targetKey);
    if (normKey.isEmpty()) {
        return;
    }
    AiTargetVerificationRecord rec = record;
    rec.targetKey = normKey;
    if (rec.checkedAtUtcMs <= 0) {
        rec.checkedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
    }

    // Preserve last verified disk snapshot if a subsequent failed attempt did NOT alter the file on disk.
    if (!rec.outcome.passed) {
        const auto prevVerIt = mLastVerifiedByTarget.constFind(normKey);
        if (prevVerIt != mLastVerifiedByTarget.constEnd() && looksLikeFilePath(normKey)) {
            const QFileInfo fi(normKey);
            if (!fi.exists() || fi.size() <= 0) {
                mLastVerifiedByTarget.remove(normKey);
            } else if (!prevVerIt->revision.isEmpty()) {
                const QString curSha = AiEditSelfVerificationGate::computeFileSha256Hex(normKey);
                if (curSha != prevVerIt->revision) {
                    mLastVerifiedByTarget.remove(normKey);
                }
            }
        }
    }

    mByTarget.insert(normKey, rec);

    // A verified success supersedes earlier synthetic call-id failures (e.g. "build_dwg_drawing#call_1")
    // from the same tool family, while preserving real distinct file-path failures for PartialResult.
    if (rec.outcome.passed && rec.domainValidatorPassed && !rec.stale) {
        mLastVerifiedByTarget.insert(normKey, rec);
        healSupersededFailuresForTool(rec.toolName, normKey);
    }

    // Only a passed, domain-validated, non-stale target refreshes dependency baselines.
    if (rec.outcome.passed && rec.domainValidatorPassed && !rec.stale) {
        mDerivedBindSeq.insert(normKey, ++mMutationSeq);
        if (looksLikeFilePath(normKey)) {
            const QFileInfo dfi(normKey);
            if (dfi.exists()) {
                mDerivedMtimeAtBind.insert(normKey, dfi.lastModified().toMSecsSinceEpoch());
            }
        }
        const auto depIt = mDependencies.constFind(normKey);
        if (depIt != mDependencies.constEnd()) {
            for (const QString &upKey : depIt.value()) {
                if (looksLikeFilePath(upKey) && QFileInfo::exists(upKey)) {
                    const QString upSha = AiEditSelfVerificationGate::computeFileSha256Hex(upKey);
                    if (!upSha.isEmpty()) {
                        mUpstreamShaAtBind.insert(depPairKey(normKey, upKey), upSha);
                    }
                }
            }
        }
    }
}

void AiTargetVerificationLedger::recordVerification(const QString &targetKey,
                                                    const QString &revision,
                                                    const QString &toolName,
                                                    const AiEditVerificationOutcome &outcome,
                                                    qint64 checkedAtUtcMs)
{
    AiTargetVerificationRecord rec;
    rec.targetKey = targetKey;
    rec.beforeRevision = outcome.beforeSha256;
    rec.revision = revision;
    rec.toolName = toolName;
    rec.outcome = outcome;
    rec.fileExistsAndHashed = !revision.isEmpty();
    rec.effectiveEditConfirmed = outcome.passed;
    rec.domainValidatorPassed = outcome.passed;
    rec.stale = false;
    rec.staleReason.clear();
    rec.checkedAtUtcMs = checkedAtUtcMs;
    recordAssessment(rec);
}

void AiTargetVerificationLedger::recordToolFailure(const QString &targetKey,
                                                   const QString &toolName,
                                                   const QString &errorCode,
                                                   const QString &errorDetail,
                                                   qint64 checkedAtUtcMs)
{
    AiEditVerificationOutcome out;
    out.passed = false;
    out.status = errorCode.trimmed().isEmpty() ? QStringLiteral("tool_failed") : errorCode.trimmed();
    out.failedChecks << (errorDetail.trimmed().isEmpty() ? out.status : errorDetail.trimmed());
    recordVerification(targetKey, QString(), toolName, out, checkedAtUtcMs);
}

void AiTargetVerificationLedger::clearDependenciesFor(const QString &derivedTargetKey)
{
    const QString derived = normalizeTargetKey(derivedTargetKey);
    if (derived.isEmpty()) return;
    const QStringList oldUps = mDependencies.take(derived);
    for (const QString &up : oldUps) {
        mUpstreamShaAtBind.remove(depPairKey(derived, up));
    }
}

namespace {
QString computeUpstreamDependencyHash(const QString &filePath)
{
    if (QFileInfo(filePath).fileName().compare(QLatin1String("project_twin.json"), Qt::CaseInsensitive) == 0) {
        AiBuildingIr ir;
        if (AiBuildingIr::loadFromFile(filePath, ir)) {
            const QString modelSha = ir.computeModelSha256();
            if (!modelSha.isEmpty()) {
                return QStringLiteral("twin_model:") + modelSha;
            }
        }
    }
    return AiEditSelfVerificationGate::computeFileSha256Hex(filePath);
}
} // namespace

void AiTargetVerificationLedger::registerDependency(const QString &derivedTargetKey,
                                                    const QString &upstreamTargetKey)
{
    const QString derived = normalizeTargetKey(derivedTargetKey);
    const QString upstream = normalizeTargetKey(upstreamTargetKey);
    if (derived.isEmpty() || upstream.isEmpty() || derived == upstream) {
        return;
    }
    QStringList &deps = mDependencies[derived];
    if (!deps.contains(upstream)) {
        deps.append(upstream);
    }
    if (!mDerivedBindSeq.contains(derived)) {
        mDerivedBindSeq.insert(derived, ++mMutationSeq);
    }
    if (looksLikeFilePath(upstream) && QFileInfo::exists(upstream)) {
        const QString upSha = computeUpstreamDependencyHash(upstream);
        if (!upSha.isEmpty()) {
            mUpstreamShaAtBind.insert(depPairKey(derived, upstream), upSha);
        }
    }
    if (looksLikeFilePath(derived) && QFileInfo::exists(derived)) {
        mDerivedMtimeAtBind.insert(derived, QFileInfo(derived).lastModified().toMSecsSinceEpoch());
    }
}

void AiTargetVerificationLedger::recordArtifactInputs(const QString &targetKey,
                                                      const QStringList &inputTargetKeys,
                                                      bool isMultiSourceAssembly)
{
    const QString derived = normalizeTargetKey(targetKey);
    if (derived.isEmpty()) return;
    const auto recIt = mByTarget.constFind(derived);
    const bool targetWritten = (recIt != mByTarget.constEnd()) &&
        (recIt->outcome.passed ||
         (recIt->fileExistsAndHashed && recIt->outcome.status == QLatin1String("unverified_disk_output")));
    if (!targetWritten) {
        return;
    }

    QStringList normInputs;
    for (const QString &rawIn : inputTargetKeys) {
        const QString up = normalizeTargetKey(rawIn);
        if (!up.isEmpty() && up != derived && !normInputs.contains(up)) {
            normInputs.append(up);
        }
    }

    mDerivedBindSeq.insert(derived, ++mMutationSeq);
    if (normInputs.isEmpty()) {
        return;
    }
    // Rebuilding a derived target with new upstream inputs replaces any dependencies from its previous revisions.
    clearDependenciesFor(derived);

    // Single-input same-format copy-on-write evolution (e.g. A.dwg -> A_geom_1.dwg):
    // A_geom_1.dwg is a newer successor revision of A.dwg, NOT a derived projection of A.dwg.
    if (!isMultiSourceAssembly && normInputs.size() == 1 && isSameFormatFilePair(derived, normInputs.first())) {
        const QString up = normInputs.first();
        mSupersededBySuccessor.insert(up, derived);
        mSuccessorCreatedSeq.insert(derived, ++mMutationSeq);

        // If an earlier mutation attempt on `up` failed without corrupting `up` on disk,
        // producing verified successor `derived` from `up` resolves that failed mutation attempt.
        const auto upIt = mByTarget.find(up);
        if (upIt != mByTarget.end() && !upIt->outcome.passed) {
            mSupersededFailures.append(upIt.value());
            const auto prevVerIt = mLastVerifiedByTarget.constFind(up);
            bool canRestoreVerified = false;
            if (prevVerIt != mLastVerifiedByTarget.constEnd()) {
                if (!looksLikeFilePath(up)) {
                    canRestoreVerified = true;
                } else if (QFileInfo::exists(up) && !prevVerIt->revision.isEmpty()) {
                    canRestoreVerified =
                        (AiEditSelfVerificationGate::computeFileSha256Hex(up) == prevVerIt->revision);
                }
            }
            if (canRestoreVerified) {
                mByTarget.insert(up, prevVerIt.value());
            } else {
                mByTarget.erase(upIt);
            }
        }
        return;
    }

    // Cross-format projection (e.g. DWG -> PDF) or multi-source merge ([p1.pdf, p2.pdf] -> booklet.pdf)
    for (const QString &up : normInputs) {
        registerDependency(derived, up);
    }
}

void AiTargetVerificationLedger::markStale(const QString &targetKey, const QString &reason)
{
    const QString normKey = normalizeTargetKey(targetKey);
    auto it = mByTarget.find(normKey);
    if (it != mByTarget.end()) {
        it->stale = true;
        it->staleReason = reason;
    }
}

void AiTargetVerificationLedger::refreshStaleness()
{
    for (auto it = mByTarget.begin(); it != mByTarget.end(); ++it) {
        AiTargetVerificationRecord &rec = it.value();
        if (!rec.outcome.passed || !looksLikeFilePath(rec.targetKey)) {
            continue;
        }
        const QFileInfo fi(rec.targetKey);
        if (!fi.exists() || fi.size() <= 0) {
            rec.stale = true;
            rec.staleReason = QStringLiteral("file_missing_or_empty");
            continue;
        }
        if (!rec.revision.isEmpty()) {
            const QString curSha = AiEditSelfVerificationGate::computeFileSha256Hex(rec.targetKey);
            if (curSha != rec.revision) {
                rec.stale = true;
                rec.staleReason = QStringLiteral("revision_changed_on_disk");
            }
        }
    }

    for (auto dit = mDependencies.constBegin(); dit != mDependencies.constEnd(); ++dit) {
        const QString &derivedKey = dit.key();
        auto rit = mByTarget.find(derivedKey);
        if (rit == mByTarget.end() || !rit->outcome.passed) {
            continue;
        }
        const qint64 derivedMtime = (looksLikeFilePath(derivedKey) && QFileInfo::exists(derivedKey))
            ? QFileInfo(derivedKey).lastModified().toMSecsSinceEpoch()
            : mDerivedMtimeAtBind.value(derivedKey, 0);
        const qint64 bindMtime = mDerivedMtimeAtBind.value(derivedKey, derivedMtime);
        const qint64 derivedSeq = mDerivedBindSeq.value(derivedKey, 0);
        for (const QString &upKey : dit.value()) {
            bool upChanged = false;
            QString customStaleReason;
            const auto upRecIt = mByTarget.constFind(upKey);
            if (upRecIt != mByTarget.constEnd() && upRecIt->stale) {
                upChanged = true;
            }
            if (!upChanged && looksLikeFilePath(upKey)) {
                if (!QFileInfo::exists(upKey)) {
                    upChanged = true;
                } else {
                    const QString bindSha = mUpstreamShaAtBind.value(depPairKey(derivedKey, upKey));
                    if (!bindSha.isEmpty()) {
                        const QString curSha = computeUpstreamDependencyHash(upKey);
                        if (curSha != bindSha) {
                            upChanged = true;
                        }
                    } else {
                        const qint64 upMtime = QFileInfo(upKey).lastModified().toMSecsSinceEpoch();
                        if (derivedMtime > 0 && upMtime > std::max(derivedMtime, bindMtime)) {
                            upChanged = true;
                        }
                    }
                }
            } else if (!upChanged && upRecIt != mByTarget.constEnd() && !upRecIt->outcome.passed) {
                // Non-file symbolic upstream failed
                upChanged = true;
            }

            // Check if `upKey` was superseded by a newer copy-on-write revision after `derivedKey` was built
            if (!upChanged) {
                QString cur = upKey;
                QSet<QString> visited;
                while (mSupersededBySuccessor.contains(cur) && !visited.contains(cur)) {
                    visited.insert(cur);
                    const QString nextSucc = mSupersededBySuccessor.value(cur);
                    if (nextSucc.isEmpty() || nextSucc == derivedKey) break;
                    if (mSuccessorCreatedSeq.value(nextSucc, 0) > derivedSeq) {
                        upChanged = true;
                        customStaleReason = QStringLiteral("upstream_superseded_by:%1").arg(nextSucc);
                        break;
                    }
                    cur = nextSucc;
                }
            }

            if (upChanged) {
                rit->stale = true;
                rit->staleReason = customStaleReason.isEmpty()
                    ? QStringLiteral("upstream_changed:%1").arg(upKey)
                    : customStaleReason;
                break;
            }
        }
    }
}

bool AiTargetVerificationLedger::isEmpty() const
{
    return mByTarget.isEmpty();
}

bool AiTargetVerificationLedger::hasAnyFailure() const
{
    for (const auto &rec : mByTarget) {
        if (!rec.outcome.passed &&
            rec.outcome.status != QLatin1String("unverified_disk_output") &&
            rec.outcome.status != QLatin1String("staged_draft")) {
            return true;
        }
    }
    return false;
}

bool AiTargetVerificationLedger::hasAnyStale() const
{
    for (const auto &rec : mByTarget) {
        if (rec.stale) {
            return true;
        }
    }
    return false;
}

bool AiTargetVerificationLedger::hasAnyVerified() const
{
    for (const auto &rec : mByTarget) {
        if (rec.outcome.passed && rec.domainValidatorPassed && !rec.stale) {
            return true;
        }
    }
    return false;
}

bool AiTargetVerificationLedger::hasAnyUnverifiedDiskOutput() const
{
    for (const auto &rec : mByTarget) {
        if (rec.fileExistsAndHashed && rec.effectiveEditConfirmed &&
            !rec.domainValidatorPassed && !rec.stale &&
            rec.outcome.status == QLatin1String("unverified_disk_output")) {
            return true;
        }
    }
    return false;
}

bool AiTargetVerificationLedger::hasClarificationRequired() const
{
    for (const auto &rec : mByTarget) {
        if (!rec.outcome.passed && rec.outcome.status == QLatin1String("clarification_required")) {
            return true;
        }
    }
    return false;
}

QString AiTargetVerificationLedger::firstClarificationPrompt() const
{
    for (const auto &rec : mByTarget) {
        if (!rec.outcome.passed && rec.outcome.status == QLatin1String("clarification_required")) {
            return rec.outcome.clarificationPrompt;
        }
    }
    return QString();
}

QList<AiTargetVerificationRecord> AiTargetVerificationLedger::failedRecords() const
{
    QList<AiTargetVerificationRecord> out;
    for (const auto &rec : mByTarget) {
        if (!rec.outcome.passed &&
            rec.outcome.status != QLatin1String("unverified_disk_output") &&
            rec.outcome.status != QLatin1String("staged_draft")) {
            out.append(rec);
        }
    }
    return out;
}

QList<AiTargetVerificationRecord> AiTargetVerificationLedger::staleRecords() const
{
    QList<AiTargetVerificationRecord> out;
    for (const auto &rec : mByTarget) {
        if (rec.stale) {
            out.append(rec);
        }
    }
    return out;
}

QList<AiTargetVerificationRecord> AiTargetVerificationLedger::allRecords() const
{
    return mByTarget.values();
}

const AiTargetVerificationRecord *AiTargetVerificationLedger::findLatest(const QString &targetKey) const
{
    const auto it = mByTarget.constFind(normalizeTargetKey(targetKey));
    return (it == mByTarget.constEnd()) ? nullptr : &it.value();
}

AiRunDeliveryStatus AiTargetVerificationLedger::classifyDeliveryStatus(
    const AiTargetVerificationLedger &ledger,
    bool hasFinalAnswerText,
    bool isWaitingForUser,
    bool hasStagedUnappliedDraft,
    bool hadAnyMutationAttempt,
    bool hadFatalError,
    QString *reasonOut)
{
    auto setReason = [&](const QString &r) {
        if (reasonOut) *reasonOut = r;
    };
    if (isWaitingForUser || ledger.hasClarificationRequired()) {
        setReason(QStringLiteral("waiting_for_user_or_clarification"));
        return AiRunDeliveryStatus::Waiting;
    }
    if (hadFatalError) {
        if (ledger.hasAnyVerified()) {
            setReason(QStringLiteral("fatal_error_with_partial_verified"));
            return AiRunDeliveryStatus::PartialResult;
        }
        setReason(QStringLiteral("fatal_error"));
        return AiRunDeliveryStatus::Error;
    }
    if (hasStagedUnappliedDraft && !ledger.hasAnyVerified() && !ledger.hasAnyFailure() && !ledger.hasAnyStale()) {
        setReason(QStringLiteral("staged_draft_awaiting_apply"));
        return AiRunDeliveryStatus::Draft;
    }
    if (ledger.hasAnyFailure() || ledger.hasAnyStale()) {
        if (ledger.hasAnyVerified()) {
            setReason(QStringLiteral("partial_verified_with_failures_or_stale"));
            return AiRunDeliveryStatus::PartialResult;
        }
        setReason(ledger.hasAnyStale() ? QStringLiteral("stale_output") : QStringLiteral("unverified_or_failed_target"));
        return AiRunDeliveryStatus::Error;
    }
    if (!hasFinalAnswerText && !ledger.hasAnyVerified() && !hasStagedUnappliedDraft) {
        setReason(QStringLiteral("empty_output"));
        return AiRunDeliveryStatus::Error;
    }
    if (ledger.hasAnyVerified()) {
        if (ledger.hasAnyUnverifiedDiskOutput()) {
            setReason(QStringLiteral("partial_verified_with_unverified_output"));
            return AiRunDeliveryStatus::PartialResult;
        }
        setReason(QStringLiteral("all_targets_verified"));
        return AiRunDeliveryStatus::VerifiedDelivery;
    }
    if (ledger.hasAnyUnverifiedDiskOutput()) {
        setReason(QStringLiteral("unverified_disk_output"));
        return AiRunDeliveryStatus::Draft;
    }
    if (hadAnyMutationAttempt && !hasStagedUnappliedDraft) {
        setReason(QStringLiteral("mutated_without_verification"));
        return AiRunDeliveryStatus::Draft;
    }
    setReason(QStringLiteral("text_answer"));
    return AiRunDeliveryStatus::Answer;
}

QJsonObject AiTargetVerificationLedger::toJson() const
{
    QJsonArray recArr;
    for (const auto &rec : mByTarget) {
        recArr.append(rec.toJson());
    }
    QJsonObject depsObj;
    for (auto it = mDependencies.constBegin(); it != mDependencies.constEnd(); ++it) {
        depsObj.insert(it.key(), QJsonArray::fromStringList(it.value()));
    }
    QJsonObject succObj;
    for (auto it = mSupersededBySuccessor.constBegin(); it != mSupersededBySuccessor.constEnd(); ++it) {
        succObj.insert(it.key(), it.value());
    }
    QJsonArray supFailArr;
    for (const auto &sf : mSupersededFailures) {
        supFailArr.append(sf.toJson());
    }
    return QJsonObject{
        {QStringLiteral("records"), recArr},
        {QStringLiteral("dependencies"), depsObj},
        {QStringLiteral("lineage_successors"), succObj},
        {QStringLiteral("superseded_failures"), supFailArr},
        {QStringLiteral("has_failure"), hasAnyFailure()},
        {QStringLiteral("has_stale"), hasAnyStale()},
        {QStringLiteral("has_verified"), hasAnyVerified()}
    };
}

AiTargetVerificationLedger AiTargetVerificationLedger::fromJson(const QJsonObject &obj)
{
    AiTargetVerificationLedger ledger;
    for (const QJsonValue &v : obj.value(QStringLiteral("records")).toArray()) {
        const AiTargetVerificationRecord rec = AiTargetVerificationRecord::fromJson(v.toObject());
        if (!rec.targetKey.isEmpty()) {
            ledger.mByTarget.insert(rec.targetKey, rec);
        }
    }
    const QJsonObject depsObj = obj.value(QStringLiteral("dependencies")).toObject();
    for (auto it = depsObj.constBegin(); it != depsObj.constEnd(); ++it) {
        QStringList ups;
        for (const QJsonValue &uv : it.value().toArray()) {
            ups << uv.toString();
        }
        ledger.mDependencies.insert(it.key(), ups);
    }
    return ledger;
}

QString AiEditSelfVerificationGate::computeFileSha256Hex(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return QString();
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) {
        return QString();
    }
    return QString::fromLatin1(hash.result().toHex());
}

AiEditVerificationOutcome AiEditSelfVerificationGate::verifyEdit(const AiEditVerificationSpec &spec)
{
    AiEditVerificationOutcome out;
    out.beforeSha256 = spec.beforeFilePath.trimmed().isEmpty()
        ? QString()
        : computeFileSha256Hex(spec.beforeFilePath);
    out.afterSha256 = computeFileSha256Hex(spec.afterFilePath);

    if (out.afterSha256.isEmpty() || QFileInfo(spec.afterFilePath).size() <= 0) {
        out.passed = false;
        out.status = QStringLiteral("rejected_corrupt_output");
        out.failedChecks << QStringLiteral("output_file_missing_or_empty");
        return out;
    }

    // Reject reported or actual zero-effect edits immediately
    if (spec.reportedChangeCount <= 0 ||
        (spec.expectedSha256Changed && !out.beforeSha256.isEmpty() && out.beforeSha256 == out.afterSha256)) {
        out.passed = false;
        out.status = QStringLiteral("rejected_zero_effect");
        out.failedChecks << QStringLiteral("zero_effective_changes");
        return out;
    }
    out.verifiedChecks << QStringLiteral("file_changed_sha256");

    const QString dom = spec.domain.trimmed().toLower();
    if (dom == QLatin1String("docx")) {
        AiWordDocumentModel model;
        QString loadErr;
        if (!AiWordDocumentModel::loadFromFile(spec.afterFilePath, model, &loadErr)) {
            out.passed = false;
            out.status = QStringLiteral("rejected_corrupt_output");
            out.failedChecks << (loadErr.isEmpty() ? QStringLiteral("docx_parse_failed") : loadErr);
            return out;
        }
        out.verifiedChecks << QStringLiteral("docx_structure_valid");

        QString allText = model.mainBody.plainText();
        for (const AiWordPartModel &h : model.headers) allText += QLatin1Char('\n') + h.plainText();
        for (const AiWordPartModel &f : model.footers) allText += QLatin1Char('\n') + f.plainText();

        for (const QString &frag : spec.expectedTextFragments) {
            if (!frag.isEmpty() && !allText.contains(frag, Qt::CaseSensitive)) {
                out.failedChecks << QStringLiteral("missing_text:%1").arg(frag);
            } else if (!frag.isEmpty()) {
                out.verifiedChecks << QStringLiteral("found_text:%1").arg(frag);
            }
        }
        if (!out.failedChecks.isEmpty()) {
            out.passed = false;
            out.status = QStringLiteral("rejected_invalid_address");
            return out;
        }
        if (spec.domainCheckIncomplete || !model.complete) {
            out.passed = false;
            out.status = QStringLiteral("clarification_required");
            out.clarificationPrompt = QStringLiteral(
                "Часть проверок DOCX выполнена не полностью. Подтвердить проверенную часть или уточнить диапазон?");
            return out;
        }
        out.passed = true;
        out.status = QStringLiteral("verified");
        return out;
    }

    if (dom == QLatin1String("dwg")) {
        const QJsonObject summaryRes = AiDwgEngine::inspectDwg(QJsonObject{
            {QStringLiteral("file_path"), spec.afterFilePath},
            {QStringLiteral("view"), QStringLiteral("summary")}
        });
        if (!summaryRes.value(QStringLiteral("ok")).toBool(false)) {
            out.passed = false;
            out.status = QStringLiteral("rejected_corrupt_output");
            out.failedChecks << QStringLiteral("dwg_inspect_failed");
            return out;
        }
        out.verifiedChecks << QStringLiteral("dwg_structure_valid");

        const QJsonObject layersRes = AiDwgEngine::inspectDwg(QJsonObject{
            {QStringLiteral("file_path"), spec.afterFilePath},
            {QStringLiteral("view"), QStringLiteral("layers")}
        });
        const QJsonObject textRes = AiDwgEngine::inspectDwg(QJsonObject{
            {QStringLiteral("file_path"), spec.afterFilePath},
            {QStringLiteral("view"), QStringLiteral("text")}
        });
        const QJsonObject entitiesRes = AiDwgEngine::inspectDwg(QJsonObject{
            {QStringLiteral("file_path"), spec.afterFilePath},
            {QStringLiteral("view"), QStringLiteral("entities")},
            {QStringLiteral("limit"), 200}
        });

        const QString combinedDwgDump =
            QString::fromUtf8(QJsonDocument(summaryRes).toJson(QJsonDocument::Compact)) +
            QString::fromUtf8(QJsonDocument(layersRes).toJson(QJsonDocument::Compact)) +
            QString::fromUtf8(QJsonDocument(textRes).toJson(QJsonDocument::Compact)) +
            QString::fromUtf8(QJsonDocument(entitiesRes).toJson(QJsonDocument::Compact));

        for (const QString &target : spec.expectedLayersOrHandles) {
            if (!target.isEmpty() && !combinedDwgDump.contains(target, Qt::CaseInsensitive)) {
                out.failedChecks << QStringLiteral("missing_layer_or_handle:%1").arg(target);
            } else if (!target.isEmpty()) {
                out.verifiedChecks << QStringLiteral("found_layer_or_handle:%1").arg(target);
            }
        }
        for (const QString &frag : spec.expectedTextFragments) {
            if (!frag.isEmpty() && !combinedDwgDump.contains(frag, Qt::CaseSensitive)) {
                out.failedChecks << QStringLiteral("missing_dwg_text:%1").arg(frag);
            } else if (!frag.isEmpty()) {
                out.verifiedChecks << QStringLiteral("found_dwg_text:%1").arg(frag);
            }
        }
        if (!out.failedChecks.isEmpty()) {
            out.passed = false;
            out.status = QStringLiteral("rejected_invalid_address");
            return out;
        }
        if (spec.domainCheckIncomplete) {
            out.passed = false;
            out.status = QStringLiteral("clarification_required");
            out.clarificationPrompt = QStringLiteral(
                "Часть объектов DWG не удалось проверить однозначно. Показать проверенную часть или уточнить адрес объекта?");
            return out;
        }
        out.passed = true;
        out.status = QStringLiteral("verified");
        return out;
    }

    out.passed = false;
    out.status = QStringLiteral("clarification_required");
    out.clarificationPrompt = QStringLiteral("Неизвестный домен самопроверки: '%1'.").arg(spec.domain);
    return out;
}

namespace {

bool isEditLikeToolName(const QString &toolName)
{
    return toolName == QLatin1String("edit_word_document") ||
           toolName == QLatin1String("edit_excel_document") ||
           toolName == QLatin1String("replace_dwg_text") ||
           toolName == QLatin1String("edit_dwg_attributes") ||
           toolName == QLatin1String("modify_dwg_geometry") ||
           toolName == QLatin1String("fix_dwg_layers") ||
           toolName == QLatin1String("review_word_document");
}

bool readFileHeadBytes(const QString &filePath, int maxBytes, QByteArray &out)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    out = f.read(maxBytes);
    return !out.isEmpty();
}

void runBuiltInDomainValidator(const QString &toolName,
                               const QString &targetPath,
                               const QJsonObject &resObj,
                               AiTargetVerificationRecord &rec)
{
    const QString ext = QFileInfo(targetPath).suffix().toLower();
    const QString fileNameLow = QFileInfo(targetPath).fileName().toLower();

    if (ext == QLatin1String("docx")) {
        AiWordDocumentModel model;
        QString loadErr;
        if (!AiWordDocumentModel::loadFromFile(targetPath, model, &loadErr)) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << (loadErr.isEmpty() ? QStringLiteral("docx_parse_failed") : loadErr);
            return;
        }
        rec.outcome.verifiedChecks << QStringLiteral("docx_structure_valid");
        if (!model.complete) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("clarification_required");
            rec.outcome.clarificationPrompt = QStringLiteral("Проверка структуры DOCX выполнена не полностью.");
            return;
        }
        rec.domainValidatorPassed = true;
        rec.outcome.passed = true;
        rec.outcome.status = QStringLiteral("verified");
        return;
    }

    if (ext == QLatin1String("xlsx")) {
        AiOoxmlPackage pkg;
        QString loadErr;
        if (!pkg.open(targetPath, AiOoxmlArchive::effectiveDefaultLimits(), &loadErr) ||
            !pkg.hasPart(QStringLiteral("xl/workbook.xml"))) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << (loadErr.isEmpty() ? QStringLiteral("xlsx_ooxml_invalid") : loadErr);
            return;
        }
        rec.domainValidatorPassed = true;
        rec.outcome.passed = true;
        rec.outcome.status = QStringLiteral("verified");
        rec.outcome.verifiedChecks << QStringLiteral("xlsx_ooxml_valid");
        return;
    }

    if (ext == QLatin1String("pdf")) {
        QByteArray head;
        if (!readFileHeadBytes(targetPath, 16, head) || !head.startsWith("%PDF-")) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << QStringLiteral("pdf_header_invalid");
            return;
        }
#ifdef QT_DEBUG
        const QString pdfDllName = QStringLiteral("Qt6Pdfd");
#else
        const QString pdfDllName = QStringLiteral("Qt6Pdf");
#endif
        QLibrary pdfLib(pdfDllName);
        if (!pdfLib.load()) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("unverified_disk_output");
            rec.outcome.verifiedChecks << QStringLiteral("pdf_header_present");
            rec.outcome.failedChecks << QStringLiteral("pdf_validator_unavailable");
            return;
        }
        QPdfDocument pdf;
        if (pdf.load(targetPath) != QPdfDocument::Error::None || pdf.pageCount() <= 0) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << QStringLiteral("pdf_parse_failed_or_empty");
            return;
        }
        const int reportedPages = resObj.value(QStringLiteral("pages_count")).toInt(
            resObj.value(QStringLiteral("total_pages")).toInt(0));
        if (reportedPages > 0 && pdf.pageCount() != reportedPages) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << QStringLiteral("pdf_page_count_mismatch:%1!=%2")
                                            .arg(pdf.pageCount()).arg(reportedPages);
            return;
        }
        rec.domainValidatorPassed = true;
        rec.outcome.passed = true;
        rec.outcome.status = QStringLiteral("verified");
        rec.outcome.verifiedChecks << QStringLiteral("pdf_document_valid:%1").arg(pdf.pageCount());
        return;
    }

    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
        QByteArray head;
        if (!readFileHeadBytes(targetPath, 256, head)) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << QStringLiteral("dwg_read_failed");
            return;
        }
        const bool magicOk = (ext == QLatin1String("dwg"))
            ? head.startsWith("AC10")
            : (head.contains("SECTION") || head.contains("section"));
        if (!magicOk) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << QStringLiteral("dwg_header_invalid");
            return;
        }
        // NEVER treat quality_report.score alone as domain proof!
        if (resObj.value(QStringLiteral("verification")).toObject().value(QStringLiteral("passed")).toBool(false)) {
            rec.domainValidatorPassed = true;
            rec.outcome.passed = true;
            rec.outcome.status = QStringLiteral("verified");
            rec.outcome.verifiedChecks << QStringLiteral("dwg_verification_passed");
            return;
        }
        if (AiDwgEngine::findDwgCoreExe().isEmpty()) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("unverified_disk_output");
            rec.outcome.verifiedChecks << QStringLiteral("dwg_header_present");
            return;
        }
        const QJsonObject summaryRes = AiDwgEngine::inspectDwg(QJsonObject{
            {QStringLiteral("file_path"), targetPath},
            {QStringLiteral("view"), QStringLiteral("summary")}
        });
        if (!summaryRes.value(QStringLiteral("ok")).toBool(false)) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << QStringLiteral("dwg_inspect_failed");
            return;
        }
        rec.domainValidatorPassed = true;
        rec.outcome.passed = true;
        rec.outcome.status = QStringLiteral("verified");
        rec.outcome.verifiedChecks << QStringLiteral("dwg_structure_valid");
        return;
    }

    if (ext == QLatin1String("json") &&
        (toolName == QLatin1String("save_project_twin") ||
         toolName == QLatin1String("apply_twin_patch") ||
         toolName == QLatin1String("route_3d_connections") ||
         toolName == QLatin1String("extract_twin_from_dwg") ||
         fileNameLow.contains(QStringLiteral("project_twin")))) {
        AiBuildingIr ir;
        QString loadErr;
        if (!AiBuildingIr::loadFromFile(targetPath, ir, &loadErr) || !ir.validate().ok) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << (loadErr.isEmpty() ? QStringLiteral("twin_ir_invalid") : loadErr);
            return;
        }
        rec.domainValidatorPassed = true;
        rec.outcome.passed = true;
        rec.outcome.status = QStringLiteral("verified");
        rec.outcome.verifiedChecks << QStringLiteral("twin_ir_valid");
        return;
    }

    if (ext == QLatin1String("ifc")) {
        QFile f(targetPath);
        if (!f.open(QIODevice::ReadOnly)) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << QStringLiteral("ifc_read_failed");
            return;
        }
        const QByteArray bytes = f.readAll();
        if (!bytes.contains("ISO-10303-21;") || !bytes.contains("DATA;") || !bytes.contains("END-ISO-10303-21;")) {
            rec.domainValidatorPassed = false;
            rec.outcome.passed = false;
            rec.outcome.status = QStringLiteral("rejected_corrupt_output");
            rec.outcome.failedChecks << QStringLiteral("ifc_step_invalid");
            return;
        }
        rec.domainValidatorPassed = true;
        rec.outcome.passed = true;
        rec.outcome.status = QStringLiteral("verified");
        rec.outcome.verifiedChecks << QStringLiteral("ifc_step_valid");
        return;
    }

    // No domain validator for this file type: file existence & SHA-256 alone MUST NOT become VerifiedDelivery.
    rec.domainValidatorPassed = false;
    rec.outcome.passed = false;
    rec.outcome.status = QStringLiteral("unverified_disk_output");
    rec.outcome.verifiedChecks << QStringLiteral("file_exists_sha256");
}

} // namespace

bool AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(const QString &toolName,
                                                                 const QJsonObject &normArgs,
                                                                 const QJsonObject &resObj,
                                                                 QString *statusOut,
                                                                 QString *detailOut)
{
    auto report = [&](const QString &status, const QString &detail) -> bool {
        if (statusOut) *statusOut = status;
        if (detailOut) *detailOut = detail;
        return true;
    };

    const bool hasNoEff = resObj.contains(QStringLiteral("no_effective_changes"));
    const bool noEff = resObj.value(QStringLiteral("no_effective_changes")).toBool(false);
    const bool hasEdited = resObj.contains(QStringLiteral("edited"));
    const bool edited = resObj.value(QStringLiteral("edited")).toBool(false);
    const bool hasSaved = resObj.contains(QStringLiteral("saved"));
    const bool saved = resObj.value(QStringLiteral("saved")).toBool(true);
    const bool hasRepApplied = resObj.contains(QStringLiteral("replacements_applied"));
    const int repApplied = resObj.value(QStringLiteral("replacements_applied")).toInt(-1);
    const bool hasEntMod = resObj.contains(QStringLiteral("entities_modified"));
    const int entMod = resObj.value(QStringLiteral("entities_modified")).toInt(-1);

    auto hasOtherPositiveMutation = [&]() -> bool {
        // Every tool names its counters in its own way (cells_edited, layers_renamed, sheets_created ...).
        static const QRegularExpression kCounter(QStringLiteral(
            "_(added|edited|updated|applied|created|deleted|inserted|changed|removed|renamed|fixed|merged|replaced|moved|embedded)$"));
        for (auto it = resObj.constBegin(); it != resObj.constEnd(); ++it) {
            if (it.key() == QLatin1String("purged_count") || (it.key() != QLatin1String("max_chars_applied") && kCounter.match(it.key()).hasMatch())) {
                if (it.value().toInt(0) > 0) return true;
            }
        }
        static const char *kTrueBoolKeys[] = {
            "body_replaced_keep_frame", "styles_applied", "layer_state_applied"
        };
        for (const char *k : kTrueBoolKeys) {
            if (resObj.value(QLatin1String(k)).toBool(false)) {
                return true;
            }
        }
        return false;
    };
    const bool otherMutation = hasOtherPositiveMutation();

    // 1. Contradictory flags are never trusted as a valid edit!
    if (hasEdited && edited && hasNoEff && noEff) {
        return report(QStringLiteral("rejected_conflicting_flags"),
                      QStringLiteral("conflicting_flags:edited=true_and_no_effective_changes=true"));
    }
    if (hasEdited && edited && hasSaved && !saved) {
        return report(QStringLiteral("rejected_conflicting_flags"),
                      QStringLiteral("conflicting_flags:edited=true_and_saved=false"));
    }
    if (hasSaved && saved && hasNoEff && noEff) {
        return report(QStringLiteral("rejected_conflicting_flags"),
                      QStringLiteral("conflicting_flags:saved=true_and_no_effective_changes=true"));
    }
    if (hasEdited && edited && hasRepApplied && repApplied == 0 && !otherMutation) {
        return report(QStringLiteral("rejected_conflicting_flags"),
                      QStringLiteral("conflicting_flags:edited=true_and_replacements_applied=0"));
    }
    if (hasEdited && edited && hasEntMod && entMod == 0 && !otherMutation) {
        return report(QStringLiteral("rejected_conflicting_flags"),
                      QStringLiteral("conflicting_flags:edited=true_and_entities_modified=0"));
    }

    // 2. Explicit zero-effect / unsaved flags
    if (hasNoEff && noEff) {
        return report(QStringLiteral("rejected_zero_effect"), QStringLiteral("no_effective_changes=true"));
    }
    if (hasSaved && !saved) {
        return report(QStringLiteral("rejected_zero_effect"), QStringLiteral("saved=false"));
    }
    if (hasEdited && !edited) {
        return report(QStringLiteral("rejected_zero_effect"), QStringLiteral("edited=false"));
    }

    // 3. Zero replacements/modifications on edit tools
    if (isEditLikeToolName(toolName)) {
        const bool requestedReplace =
            (normArgs.contains(QStringLiteral("replacements")) && !normArgs.value(QStringLiteral("replacements")).isNull()) ||
            !normArgs.value(QStringLiteral("old_text")).toString().isEmpty() ||
            !normArgs.value(QStringLiteral("find_text")).toString().isEmpty() ||
            normArgs.contains(QStringLiteral("replace_text"));
        if (hasRepApplied && repApplied == 0 && requestedReplace && !otherMutation) {
            return report(QStringLiteral("rejected_zero_effect"), QStringLiteral("replacements_applied=0"));
        }
        if (hasEntMod && entMod == 0 && !otherMutation) {
            return report(QStringLiteral("rejected_zero_effect"), QStringLiteral("entities_modified=0"));
        }
    }

    return false;
}

QString AiEditSelfVerificationGate::extractTargetPathForTool(const QString &toolName,
                                                             const QString &callId,
                                                             const QJsonObject &normArgs,
                                                             const QJsonObject &rawToolResult)
{
    const QJsonObject resObj = rawToolResult.value(QStringLiteral("result")).toObject();
    for (const QString &k : {QStringLiteral("output_path"), QStringLiteral("output_diff_pdf"),
                             QStringLiteral("diff_pdf_path"), QStringLiteral("export_dxf_path"),
                             QStringLiteral("dxf_path"), QStringLiteral("pdf_album_path"),
                             QStringLiteral("booklet_pdf_path"), QStringLiteral("output_pdf"),
                             QStringLiteral("staged_target_path"), QStringLiteral("output_xlsx"),
                             QStringLiteral("output_docx"), QStringLiteral("output_dwg")}) {
        const QString v = resObj.value(k).toString().trimmed();
        if (!v.isEmpty()) return v;
    }
    const QString nestedDiffPdf = resObj.value(QStringLiteral("diff_summary")).toObject()
                                      .value(QStringLiteral("output_diff_pdf")).toString().trimmed();
    if (!nestedDiffPdf.isEmpty()) return nestedDiffPdf;
    const QString nestedDxf = resObj.value(QStringLiteral("vector_export")).toObject()
                                  .value(QStringLiteral("dxf_path")).toString().trimmed();
    if (!nestedDxf.isEmpty()) return nestedDxf;
    const QString resFilePath = resObj.value(QStringLiteral("file_path")).toString().trimmed();
    if (!resFilePath.isEmpty()) return resFilePath;

    for (const QString &k : {QStringLiteral("output_path"), QStringLiteral("output_diff_pdf"),
                             QStringLiteral("export_dxf_path"), QStringLiteral("output_pdf"),
                             QStringLiteral("output_xlsx"), QStringLiteral("output_docx"),
                             QStringLiteral("output_dwg"), QStringLiteral("file_path"),
                             QStringLiteral("dwg_path"), QStringLiteral("input_path"),
                             QStringLiteral("source_path"), QStringLiteral("docx_path"),
                             QStringLiteral("xlsx_path"), QStringLiteral("pdf_path"),
                             QStringLiteral("ifc_path"), QStringLiteral("model_path"),
                             QStringLiteral("path")}) {
        const QString v = normArgs.value(k).toString().trimmed();
        if (!v.isEmpty()) return v;
    }
    return QStringLiteral("%1#%2").arg(toolName, callId);
}

QStringList AiEditSelfVerificationGate::extractUpstreamDependencyPaths(const QString &targetKey,
                                                                       const QJsonObject &normArgs,
                                                                       bool *isCollectionAssemblyOut)
{
    if (isCollectionAssemblyOut) *isCollectionAssemblyOut = false;
    QStringList out;
    const QString normTarget = AiTargetVerificationLedger::normalizeTargetKey(targetKey);
    QSet<QString> seen;
    auto addDep = [&](const QString &raw) -> bool {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty()) return false;
        const QString norm = AiTargetVerificationLedger::normalizeTargetKey(trimmed);
        if (norm.isEmpty() || norm == normTarget || seen.contains(norm)) return false;
        seen.insert(norm);
        out.append(trimmed);
        return true;
    };
    for (const char *singleKey : {"file_path", "dwg_path", "input_path", "source_path",
                                  "docx_path", "xlsx_path", "pdf_path", "ifc_path",
                                  "model_path", "twin_path"}) {
        addDep(normArgs.value(QLatin1String(singleKey)).toString());
    }
    bool sawCollectionInput = false;
    for (const char *arrKey : {"drawings", "sources", "files", "pdf_files",
                               "input_files", "source_files", "sheets", "sections", "volumes"}) {
        const QJsonArray arr = normArgs.value(QLatin1String(arrKey)).toArray();
        for (const QJsonValue &v : arr) {
            if (v.isString()) {
                if (addDep(v.toString())) sawCollectionInput = true;
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                for (const char *fk : {"file_path", "path", "dwg_path", "source_path", "pdf_path"}) {
                    const QString cand = o.value(QLatin1String(fk)).toString();
                    if (!cand.trimmed().isEmpty()) {
                        if (addDep(cand)) sawCollectionInput = true;
                        break;
                    }
                }
            }
        }
    }
    if (isCollectionAssemblyOut) {
        *isCollectionAssemblyOut = sawCollectionInput || (out.size() > 1);
    }
    return out;
}

AiTargetVerificationRecord AiEditSelfVerificationGate::assessMutatingToolResult(
    const QString &toolName,
    const QString &callId,
    const QJsonObject &normArgs,
    const QJsonObject &rawToolResult,
    const QString &beforeTargetSha256,
    bool wasStaged,
    const ExternalGateFn &externalGate,
    qint64 checkedAtUtcMs)
{
    AiTargetVerificationRecord rec;
    rec.targetKey = extractTargetPathForTool(toolName, callId, normArgs, rawToolResult);
    rec.beforeRevision = beforeTargetSha256;
    rec.toolName = toolName;
    rec.checkedAtUtcMs = checkedAtUtcMs > 0 ? checkedAtUtcMs : QDateTime::currentMSecsSinceEpoch();
    rec.outcome.beforeSha256 = beforeTargetSha256;

    const bool toolOk = rawToolResult.value(QStringLiteral("ok")).toBool(false);
    const QJsonObject resObj = rawToolResult.value(QStringLiteral("result")).toObject();

    // 1. Tool returned ok=false
    if (!toolOk) {
        rec.outcome.passed = false;
        rec.outcome.status = QStringLiteral("tool_failed");
        const QString errTxt = rawToolResult.value(QStringLiteral("error")).toString().trimmed();
        rec.outcome.failedChecks << (errTxt.isEmpty() ? QStringLiteral("tool_failed") : errTxt);
        if (looksLikeFilePath(rec.targetKey) && QFileInfo::exists(rec.targetKey) && QFileInfo(rec.targetKey).size() > 0) {
            rec.fileExistsAndHashed = true;
            rec.revision = computeFileSha256Hex(rec.targetKey);
            rec.outcome.afterSha256 = rec.revision;
        }
        return rec;
    }

    // 2. Conflicting flags or zero-effect no-op (e.g. OMML protected formula with 0 replacements)
    QString conflictStatus, conflictDetail;
    if (hasNoEffectiveChangesOrConflict(toolName, normArgs, resObj, &conflictStatus, &conflictDetail)) {
        rec.outcome.passed = false;
        rec.outcome.status = conflictStatus;
        rec.outcome.failedChecks << conflictDetail;
        rec.effectiveEditConfirmed = false;
        rec.domainValidatorPassed = false;
        if (looksLikeFilePath(rec.targetKey) && QFileInfo::exists(rec.targetKey) && QFileInfo(rec.targetKey).size() > 0) {
            rec.fileExistsAndHashed = true;
            rec.revision = computeFileSha256Hex(rec.targetKey);
            rec.outcome.afterSha256 = rec.revision;
        }
        return rec;
    }

    // 3. Partial / strict / requested-upload failure flags inside an ok=true payload
    //    (A standalone host-bridge notice when NO upload was requested only leaves published=false.)
    const QString uploadErr = resObj.value(QStringLiteral("upload_error")).toString().trimmed();
    const bool uploadRequested =
        normArgs.value(QStringLiteral("upload_to_project")).toBool(false) ||
        normArgs.value(QStringLiteral("upload_to_db")).toBool(false) ||
        normArgs.value(QStringLiteral("save_as_new_version")).toBool(false) ||
        normArgs.value(QStringLiteral("target_project_id")).toInt(0) > 0 ||
        normArgs.value(QStringLiteral("upload_project_id")).toInt(0) > 0 ||
        normArgs.value(QStringLiteral("upload_plot_id")).toInt(0) > 0 ||
        normArgs.value(QStringLiteral("project_id")).toInt(0) > 0;
    const bool standaloneNoHostUploadNotice =
        !uploadRequested &&
        uploadErr.contains(QStringLiteral("автономном режиме"), Qt::CaseInsensitive);
    if ((!uploadErr.isEmpty() && !standaloneNoHostUploadNotice) ||
        resObj.value(QStringLiteral("partial")).toBool(false) ||
        resObj.value(QStringLiteral("strict_failed")).toBool(false) ||
        resObj.value(QStringLiteral("failed_count")).toInt(0) > 0) {
        rec.outcome.passed = false;
        rec.outcome.status = QStringLiteral("partial_tool_result");
        rec.outcome.failedChecks << (!uploadErr.isEmpty() ? uploadErr : QStringLiteral("partial_or_strict_failure_flag"));
        rec.domainValidatorPassed = false;
        if (looksLikeFilePath(rec.targetKey) && QFileInfo::exists(rec.targetKey) && QFileInfo(rec.targetKey).size() > 0) {
            rec.fileExistsAndHashed = true;
            rec.revision = computeFileSha256Hex(rec.targetKey);
            rec.outcome.afterSha256 = rec.revision;
        }
        return rec;
    }

    // 4. Staged drafts are NOT verified deliveries until actually applied
    if (wasStaged || resObj.value(QStringLiteral("staged_for_review")).toBool(false)) {
        rec.outcome.passed = false;
        rec.outcome.status = QStringLiteral("staged_draft");
        rec.published = false;
        if (looksLikeFilePath(rec.targetKey) && QFileInfo::exists(rec.targetKey) && QFileInfo(rec.targetKey).size() > 0) {
            rec.fileExistsAndHashed = true;
            rec.revision = computeFileSha256Hex(rec.targetKey);
            rec.outcome.afterSha256 = rec.revision;
            rec.outcome.verifiedChecks << QStringLiteral("staged_file_exists_sha256");
        }
        return rec;
    }

    // 5. External domain gate (used by Core callers / tests providing custom verification)
    if (externalGate) {
        const AiEditVerificationOutcome gateOut = externalGate(toolName, normArgs, rawToolResult);
        rec.outcome = gateOut;
        if (rec.outcome.beforeSha256.isEmpty()) rec.outcome.beforeSha256 = beforeTargetSha256;
        const QString rev = !gateOut.afterSha256.isEmpty()
            ? gateOut.afterSha256
            : (looksLikeFilePath(rec.targetKey) ? computeFileSha256Hex(rec.targetKey) : QString());
        rec.revision = rev;
        rec.fileExistsAndHashed = !rev.isEmpty();
        rec.effectiveEditConfirmed = gateOut.passed && (beforeTargetSha256.isEmpty() || rev != beforeTargetSha256 || !isEditLikeToolName(toolName));
        rec.domainValidatorPassed = gateOut.passed;
        rec.published = gateOut.passed &&
                        (resObj.value(QStringLiteral("db_modified")).toBool(false) ||
                         resObj.value(QStringLiteral("published")).toBool(false)) &&
                        uploadErr.isEmpty();
        return rec;
    }

    // 6. File existence & SHA-256 check
    if (!looksLikeFilePath(rec.targetKey)) {
        rec.outcome.passed = false;
        rec.outcome.status = QStringLiteral("unverified_disk_output");
        rec.outcome.failedChecks << QStringLiteral("non_file_target");
        return rec;
    }
    const QFileInfo fi(rec.targetKey);
    if (!fi.exists() || fi.size() <= 0) {
        rec.fileExistsAndHashed = false;
        rec.effectiveEditConfirmed = false;
        rec.domainValidatorPassed = false;
        rec.outcome.passed = false;
        rec.outcome.status = QStringLiteral("rejected_missing_output");
        rec.outcome.failedChecks << QStringLiteral("output_file_missing_or_empty");
        return rec;
    }

    rec.fileExistsAndHashed = true;
    rec.revision = computeFileSha256Hex(rec.targetKey);
    rec.outcome.afterSha256 = rec.revision;
    rec.outcome.verifiedChecks << QStringLiteral("output_file_exists_sha256");

    // 7. Actual edit confirmation when target existed before the tool call
    const QString normBeforePath = AiTargetVerificationLedger::normalizeTargetKey(
        normArgs.value(QStringLiteral("file_path")).toString());
    const QString normTargetPath = AiTargetVerificationLedger::normalizeTargetKey(rec.targetKey);
    const bool inPlaceTarget = !normBeforePath.isEmpty() && normBeforePath == normTargetPath;
    if (!beforeTargetSha256.isEmpty() && beforeTargetSha256 == rec.revision &&
        (inPlaceTarget || isEditLikeToolName(toolName))) {
        rec.effectiveEditConfirmed = false;
        rec.domainValidatorPassed = false;
        rec.outcome.passed = false;
        rec.outcome.status = QStringLiteral("rejected_zero_effect");
        rec.outcome.failedChecks << QStringLiteral("sha256_unchanged_on_disk");
        return rec;
    }
    rec.effectiveEditConfirmed = true;

    // 8. Built-in domain validation (never turns ok / size>0 / quality_report.score alone into proof!)
    runBuiltInDomainValidator(toolName, rec.targetKey, resObj, rec);

    // 9. Publication flag (separate from local disk verification)
    rec.published = rec.outcome.passed && rec.domainValidatorPassed &&
                    (resObj.value(QStringLiteral("db_modified")).toBool(false) ||
                     resObj.value(QStringLiteral("published")).toBool(false)) &&
                    uploadErr.isEmpty();
    return rec;
}
