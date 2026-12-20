#include "AiEditSelfVerificationGate.h"
#include "AiDwgEngine.h"
#include "documents/AiWordDocumentModel.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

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
        {QStringLiteral("revision"), revision},
        {QStringLiteral("tool_name"), toolName},
        {QStringLiteral("outcome"), outcome.toJson()},
        {QStringLiteral("stale"), stale},
        {QStringLiteral("stale_reason"), staleReason},
        {QStringLiteral("checked_at_utc_ms"), checkedAtUtcMs}
    };
}

AiTargetVerificationRecord AiTargetVerificationRecord::fromJson(const QJsonObject &obj)
{
    AiTargetVerificationRecord rec;
    rec.targetKey = obj.value(QStringLiteral("target_key")).toString();
    rec.revision = obj.value(QStringLiteral("revision")).toString();
    rec.toolName = obj.value(QStringLiteral("tool_name")).toString();
    rec.outcome = AiEditVerificationOutcome::fromJson(obj.value(QStringLiteral("outcome")).toObject());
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

} // namespace

QString AiTargetVerificationLedger::normalizeTargetKey(const QString &rawTarget)
{
    const QString trimmed = rawTarget.trimmed();
    if (trimmed.isEmpty()) {
        return QString();
    }
    if (looksLikeFilePath(trimmed)) {
        const QFileInfo fi(trimmed);
        return QDir::cleanPath(fi.absoluteFilePath()).toLower();
    }
    return trimmed;
}

void AiTargetVerificationLedger::clear()
{
    mByTarget.clear();
    mDependencies.clear();
    mUpstreamShaAtBind.clear();
    mDerivedMtimeAtBind.clear();
}

void AiTargetVerificationLedger::recordVerification(const QString &targetKey,
                                                    const QString &revision,
                                                    const QString &toolName,
                                                    const AiEditVerificationOutcome &outcome,
                                                    qint64 checkedAtUtcMs)
{
    const QString normKey = normalizeTargetKey(targetKey);
    if (normKey.isEmpty()) {
        return;
    }
    AiTargetVerificationRecord rec;
    rec.targetKey = normKey;
    rec.revision = revision;
    rec.toolName = toolName;
    rec.outcome = outcome;
    rec.stale = false;
    rec.staleReason.clear();
    rec.checkedAtUtcMs = checkedAtUtcMs > 0 ? checkedAtUtcMs : QDateTime::currentMSecsSinceEpoch();
    mByTarget.insert(normKey, rec);

    // If this target is a derived output and was freshly re-verified, refresh dependency baseline timestamps/hashes.
    if (outcome.passed) {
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
    if (looksLikeFilePath(upstream) && QFileInfo::exists(upstream)) {
        const QString upSha = AiEditSelfVerificationGate::computeFileSha256Hex(upstream);
        if (!upSha.isEmpty()) {
            mUpstreamShaAtBind.insert(depPairKey(derived, upstream), upSha);
        }
    }
    if (looksLikeFilePath(derived) && QFileInfo::exists(derived)) {
        mDerivedMtimeAtBind.insert(derived, QFileInfo(derived).lastModified().toMSecsSinceEpoch());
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
        for (const QString &upKey : dit.value()) {
            bool upChanged = false;
            const auto upRecIt = mByTarget.constFind(upKey);
            if (upRecIt != mByTarget.constEnd() && (!upRecIt->outcome.passed || upRecIt->stale)) {
                upChanged = true;
            }
            if (!upChanged && looksLikeFilePath(upKey) && QFileInfo::exists(upKey)) {
                const QString bindSha = mUpstreamShaAtBind.value(depPairKey(derivedKey, upKey));
                if (!bindSha.isEmpty()) {
                    const QString curSha = AiEditSelfVerificationGate::computeFileSha256Hex(upKey);
                    if (curSha != bindSha) {
                        upChanged = true;
                    }
                }
                const qint64 upMtime = QFileInfo(upKey).lastModified().toMSecsSinceEpoch();
                if (!upChanged && derivedMtime > 0 && upMtime > std::max(derivedMtime, bindMtime)) {
                    upChanged = true;
                }
            }
            if (upChanged) {
                rit->stale = true;
                rit->staleReason = QStringLiteral("upstream_changed:%1").arg(upKey);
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
        if (!rec.outcome.passed) {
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
        if (rec.outcome.passed && !rec.stale) {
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
        if (!rec.outcome.passed) {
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
        setReason(QStringLiteral("all_targets_verified"));
        return AiRunDeliveryStatus::VerifiedDelivery;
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
    return QJsonObject{
        {QStringLiteral("records"), recArr},
        {QStringLiteral("dependencies"), depsObj},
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
