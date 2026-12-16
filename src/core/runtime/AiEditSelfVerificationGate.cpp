#include "AiEditSelfVerificationGate.h"
#include "AiDwgEngine.h"
#include "documents/AiWordDocumentModel.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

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
