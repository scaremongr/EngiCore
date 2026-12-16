#include "AiCoreContracts.h"

#include "AiChangeRegisterService.h"
#include "AiHostRevisionCoordinator.h"
#include "AiPackageSnapshot.h"

#include <QSet>

namespace {

bool readOptionalRect(const QJsonObject &obj, QRectF &out)
{
    if (!obj.contains(QStringLiteral("normalized_rect"))) {
        out = QRectF();
        return true;
    }
    const QJsonValue v = obj.value(QStringLiteral("normalized_rect"));
    if (!v.isObject()) {
        return false;
    }
    const QJsonObject r = v.toObject();
    if (!r.contains(QStringLiteral("x")) || !r.contains(QStringLiteral("y")) ||
        !r.contains(QStringLiteral("w")) || !r.contains(QStringLiteral("h"))) {
        return false;
    }
    out = QRectF(r.value(QStringLiteral("x")).toDouble(),
                 r.value(QStringLiteral("y")).toDouble(),
                 r.value(QStringLiteral("w")).toDouble(),
                 r.value(QStringLiteral("h")).toDouble());
    return true;
}

QJsonObject rectToJson(const QRectF &r)
{
    return QJsonObject{
        {QStringLiteral("x"), r.x()},
        {QStringLiteral("y"), r.y()},
        {QStringLiteral("w"), r.width()},
        {QStringLiteral("h"), r.height()}
    };
}

} // namespace

// ============================================================================
// AiDocumentRef
// ============================================================================

QString AiDocumentRef::versionKey() const
{
    const QString sha = sha256.trimmed().toLower();
    const QString rev = revision.trimmed();
    if (!sha.isEmpty() && !rev.isEmpty()) {
        return QStringLiteral("%1@sha256:%2").arg(rev, sha);
    }
    if (!sha.isEmpty()) {
        return QStringLiteral("sha256:%1").arg(sha);
    }
    return rev;
}

bool AiDocumentRef::matchesVersion(const AiDocumentRef &other, QString *mismatchReasonOut) const
{
    if (!logicalId.trimmed().isEmpty() && !other.logicalId.trimmed().isEmpty() &&
        logicalId.trimmed() != other.logicalId.trimmed()) {
        if (mismatchReasonOut) {
            *mismatchReasonOut = QStringLiteral("Изменился логический идентификатор документа (%1 != %2).")
                                     .arg(logicalId, other.logicalId);
        }
        return false;
    }

    const QString shaA = sha256.trimmed().toLower();
    const QString shaB = other.sha256.trimmed().toLower();
    if ((!shaA.isEmpty() || !shaB.isEmpty()) && shaA != shaB) {
        if (mismatchReasonOut) {
            *mismatchReasonOut = QStringLiteral("Изменилась контрольная сумма SHA-256 документа (%1 != %2).")
                                     .arg(shaA.left(12), shaB.left(12));
        }
        return false;
    }

    const QString revA = revision.trimmed();
    const QString revB = other.revision.trimmed();
    if ((!revA.isEmpty() || !revB.isEmpty()) && revA != revB) {
        if (mismatchReasonOut) {
            *mismatchReasonOut = QStringLiteral("Изменилась ревизия документа (%1 != %2).")
                                     .arg(revA, revB);
        }
        return false;
    }

    if (hostDocId > 0 && other.hostDocId > 0 && hostDocId != other.hostDocId) {
        if (mismatchReasonOut) {
            *mismatchReasonOut = QStringLiteral("Изменился идентификатор документа хоста (%1 != %2).")
                                     .arg(hostDocId).arg(other.hostDocId);
        }
        return false;
    }

    if (shaA.isEmpty() && revA.isEmpty()) {
        if (mismatchReasonOut) {
            *mismatchReasonOut = QStringLiteral("Отсутствует версия и SHA-256 для проверки свежести документа.");
        }
        return false;
    }
    return true;
}

QJsonObject AiDocumentRef::toJson() const
{
    QJsonObject o{
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("source_kind"), sourceKind},
        {QStringLiteral("revision"), revision},
        {QStringLiteral("sha256"), sha256},
        {QStringLiteral("format"), format},
        {QStringLiteral("display_path"), displayPath}
    };
    if (hostDocId > 0) {
        o.insert(QStringLiteral("host_doc_id"), hostDocId);
    }
    return o;
}

AiDocumentRef AiDocumentRef::fromPackageEntry(const AiPackageDocumentEntry &entry)
{
    AiDocumentRef ref;
    ref.logicalId = entry.logicalId.trimmed().isEmpty() ? entry.fileName : entry.logicalId.trimmed();
    ref.sourceKind = entry.sourceKind.trimmed().isEmpty() ? QStringLiteral("local_file") : entry.sourceKind.trimmed();
    ref.sha256 = entry.sha256.trimmed().toLower();
    ref.revision = !entry.revision.trimmed().isEmpty()
        ? entry.revision.trimmed()
        : (ref.sha256.isEmpty() ? QString() : QStringLiteral("sha256:%1").arg(ref.sha256.left(12)));
    ref.format = entry.format.trimmed().toLower();
    ref.displayPath = !entry.relativePath.trimmed().isEmpty() ? entry.relativePath : entry.filePath;
    ref.hostDocId = entry.plotId;
    return ref;
}

AiDocumentRef AiDocumentRef::fromHostGuard(const AiHostSourceGuard &guard)
{
    AiDocumentRef ref;
    ref.logicalId = guard.logicalId.trimmed().isEmpty()
        ? QStringLiteral("plot_%1").arg(guard.docId)
        : guard.logicalId.trimmed();
    ref.sourceKind = QStringLiteral("host_document");
    ref.sha256 = guard.sha256.trimmed().toLower();
    ref.revision = !guard.versionExt.trimmed().isEmpty()
        ? guard.versionExt.trimmed()
        : (!guard.versionInt.trimmed().isEmpty()
               ? guard.versionInt.trimmed()
               : QString::number(guard.fileVersionMax));
    ref.format = QString();
    ref.displayPath = guard.fileName;
    ref.hostDocId = guard.docId;
    return ref;
}

bool AiDocumentRef::fromJson(const QJsonObject &obj, AiDocumentRef &out, QString *errOut)
{
    if (!obj.contains(QStringLiteral("logical_id")) || obj.value(QStringLiteral("logical_id")).toString().trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В DocumentRef отсутствует обязательное поле logical_id.");
        return false;
    }
    const QString rev = obj.value(QStringLiteral("revision")).toString().trimmed();
    const QString sha = obj.value(QStringLiteral("sha256")).toString().trimmed().toLower();
    if (rev.isEmpty() && sha.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В DocumentRef отсутствует версия (revision или sha256).");
        return false;
    }

    AiDocumentRef r;
    r.logicalId = obj.value(QStringLiteral("logical_id")).toString().trimmed();
    r.sourceKind = obj.value(QStringLiteral("source_kind")).toString(QStringLiteral("local_file")).trimmed();
    if (r.sourceKind.isEmpty()) r.sourceKind = QStringLiteral("local_file");
    r.revision = rev;
    r.sha256 = sha;
    r.format = obj.value(QStringLiteral("format")).toString().trimmed().toLower();
    r.displayPath = obj.value(QStringLiteral("display_path")).toString();
    r.hostDocId = obj.value(QStringLiteral("host_doc_id")).toInt(0);
    out = r;
    return true;
}

// ============================================================================
// AiDocumentLocator
// ============================================================================

QString AiDocumentLocator::kindToString(Kind k)
{
    switch (k) {
    case Kind::DwgEntity: return QStringLiteral("dwg_entity");
    case Kind::WordRange: return QStringLiteral("word_range");
    case Kind::ExcelCell: return QStringLiteral("excel_cell");
    case Kind::IfcEntity: return QStringLiteral("ifc_entity");
    case Kind::PdfRegion: return QStringLiteral("pdf_region");
    }
    return QStringLiteral("dwg_entity");
}

bool AiDocumentLocator::kindFromString(const QString &str, Kind &out)
{
    const QString k = str.trimmed().toLower();
    if (k == QLatin1String("dwg_entity")) { out = Kind::DwgEntity; return true; }
    if (k == QLatin1String("word_range")) { out = Kind::WordRange; return true; }
    if (k == QLatin1String("excel_cell")) { out = Kind::ExcelCell; return true; }
    if (k == QLatin1String("ifc_entity")) { out = Kind::IfcEntity; return true; }
    if (k == QLatin1String("pdf_region")) { out = Kind::PdfRegion; return true; }
    return false;
}

bool AiDocumentLocator::validateAgainst(const AiDocumentRef &currentDoc, QString *reasonOut) const
{
    return documentRef.matchesVersion(currentDoc, reasonOut);
}

QJsonObject AiDocumentLocator::toJson() const
{
    QJsonObject addr;
    switch (kind) {
    case Kind::DwgEntity:
        addr.insert(QStringLiteral("space"), space);
        addr.insert(QStringLiteral("layout"), layout);
        if (!insertPath.isEmpty()) addr.insert(QStringLiteral("insert_path"), insertPath);
        addr.insert(QStringLiteral("handle"), handle);
        break;
    case Kind::WordRange:
        addr.insert(QStringLiteral("part_path"), partPath);
        addr.insert(QStringLiteral("block_id"), blockId);
        if (!rangeSpec.isEmpty()) addr.insert(QStringLiteral("range_spec"), rangeSpec);
        break;
    case Kind::ExcelCell:
        addr.insert(QStringLiteral("sheet_id"), sheetId);
        if (!sheetName.isEmpty()) addr.insert(QStringLiteral("sheet_name"), sheetName);
        addr.insert(QStringLiteral("cell_address"), cellAddress);
        break;
    case Kind::IfcEntity:
        addr.insert(QStringLiteral("global_id"), ifcGlobalId);
        if (!ifcModelId.isEmpty()) addr.insert(QStringLiteral("model_id"), ifcModelId);
        break;
    case Kind::PdfRegion:
        addr.insert(QStringLiteral("page_number"), pageNumber);
        addr.insert(QStringLiteral("coord_system"), coordSystem);
        if (normalizedRect.isValid()) addr.insert(QStringLiteral("normalized_rect"), rectToJson(normalizedRect));
        break;
    }
    if (!checksum.isEmpty()) {
        addr.insert(QStringLiteral("checksum"), checksum);
    }

    QJsonObject out{
        {QStringLiteral("kind"), kindToString(kind)},
        {QStringLiteral("document_ref"), documentRef.toJson()},
        {QStringLiteral("address"), addr}
    };
    return out;
}

bool AiDocumentLocator::fromJson(const QJsonObject &obj, AiDocumentLocator &out, QString *errOut)
{
    Kind k{};
    const QString kindStr = obj.value(QStringLiteral("kind")).toString();
    if (!kindFromString(kindStr, k)) {
        if (errOut) *errOut = QStringLiteral("Неизвестный или отсутствующий вид адреса Locator.kind: '%1'.").arg(kindStr);
        return false;
    }

    if (!obj.contains(QStringLiteral("document_ref")) || !obj.value(QStringLiteral("document_ref")).isObject()) {
        if (errOut) *errOut = QStringLiteral("В Locator отсутствует обязательный объект document_ref.");
        return false;
    }
    AiDocumentRef ref;
    if (!AiDocumentRef::fromJson(obj.value(QStringLiteral("document_ref")).toObject(), ref, errOut)) {
        return false;
    }

    if (!obj.contains(QStringLiteral("address")) || !obj.value(QStringLiteral("address")).isObject()) {
        if (errOut) *errOut = QStringLiteral("В Locator отсутствует обязательный объект address.");
        return false;
    }
    const QJsonObject addr = obj.value(QStringLiteral("address")).toObject();

    AiDocumentLocator loc;
    loc.kind = k;
    loc.documentRef = ref;
    loc.checksum = addr.value(QStringLiteral("checksum")).toString();

    switch (k) {
    case Kind::DwgEntity:
        loc.space = addr.value(QStringLiteral("space")).toString();
        loc.layout = addr.value(QStringLiteral("layout")).toString();
        loc.insertPath = addr.value(QStringLiteral("insert_path")).toString();
        loc.handle = addr.value(QStringLiteral("handle")).toString();
        if (loc.handle.trimmed().isEmpty()) {
            if (errOut) *errOut = QStringLiteral("В dwg_entity Locator отсутствует обязательное поле address.handle.");
            return false;
        }
        break;
    case Kind::WordRange:
        loc.partPath = addr.value(QStringLiteral("part_path")).toString();
        loc.blockId = addr.value(QStringLiteral("block_id")).toString();
        loc.rangeSpec = addr.value(QStringLiteral("range_spec")).toString();
        if (loc.partPath.trimmed().isEmpty() || loc.blockId.trimmed().isEmpty()) {
            if (errOut) *errOut = QStringLiteral("В word_range Locator обязательны поля part_path и block_id.");
            return false;
        }
        break;
    case Kind::ExcelCell:
        loc.sheetId = addr.value(QStringLiteral("sheet_id")).toString();
        loc.sheetName = addr.value(QStringLiteral("sheet_name")).toString();
        loc.cellAddress = addr.value(QStringLiteral("cell_address")).toString();
        if ((loc.sheetId.trimmed().isEmpty() && loc.sheetName.trimmed().isEmpty()) ||
            loc.cellAddress.trimmed().isEmpty()) {
            if (errOut) *errOut = QStringLiteral("В excel_cell Locator обязательны sheet_id/sheet_name и cell_address.");
            return false;
        }
        break;
    case Kind::IfcEntity:
        loc.ifcGlobalId = addr.value(QStringLiteral("global_id")).toString();
        loc.ifcModelId = addr.value(QStringLiteral("model_id")).toString();
        if (loc.ifcGlobalId.trimmed().isEmpty()) {
            if (errOut) *errOut = QStringLiteral("В ifc_entity Locator обязательно поле address.global_id.");
            return false;
        }
        break;
    case Kind::PdfRegion:
        loc.pageNumber = addr.value(QStringLiteral("page_number")).toInt(0);
        loc.coordSystem = addr.value(QStringLiteral("coord_system")).toString(QStringLiteral("normalized_top_left"));
        if (!readOptionalRect(addr, loc.normalizedRect) || loc.pageNumber <= 0) {
            if (errOut) *errOut = QStringLiteral("В pdf_region Locator некорректен page_number или normalized_rect.");
            return false;
        }
        break;
    }

    out = loc;
    return true;
}

// ============================================================================
// AiCoverageEntry
// ============================================================================

QString AiCoverageEntry::stateToString(AiCoverageState s)
{
    switch (s) {
    case AiCoverageState::Complete: return QStringLiteral("complete");
    case AiCoverageState::Partial: return QStringLiteral("partial");
    case AiCoverageState::Failed: return QStringLiteral("failed");
    case AiCoverageState::NotApplicable: return QStringLiteral("not_applicable");
    }
    return QStringLiteral("failed");
}

bool AiCoverageEntry::stateFromString(const QString &str, AiCoverageState &out)
{
    const QString s = str.trimmed().toLower();
    if (s == QLatin1String("complete")) { out = AiCoverageState::Complete; return true; }
    if (s == QLatin1String("partial")) { out = AiCoverageState::Partial; return true; }
    if (s == QLatin1String("failed")) { out = AiCoverageState::Failed; return true; }
    if (s == QLatin1String("not_applicable")) { out = AiCoverageState::NotApplicable; return true; }
    return false;
}

QJsonObject AiCoverageEntry::toJson() const
{
    QJsonObject o{
        {QStringLiteral("state"), stateToString(state)}
    };
    if (processed >= 0) o.insert(QStringLiteral("processed"), processed);
    if (expected >= 0) o.insert(QStringLiteral("expected"), expected);
    if (!reason.isEmpty()) o.insert(QStringLiteral("reason"), reason);
    if (!scope.isEmpty()) o.insert(QStringLiteral("scope"), scope);
    return o;
}

bool AiCoverageEntry::fromJson(const QString &areaName, const QJsonObject &obj, AiCoverageEntry &out, QString *errOut)
{
    AiCoverageState st{};
    const QString stStr = obj.value(QStringLiteral("state")).toString();
    if (!stateFromString(stStr, st)) {
        if (errOut) *errOut = QStringLiteral("Недопустимый статус полноты для области '%1': '%2'.").arg(areaName, stStr);
        return false;
    }

    AiCoverageEntry e;
    e.area = areaName;
    e.state = st;
    e.processed = obj.contains(QStringLiteral("processed")) ? obj.value(QStringLiteral("processed")).toInt(-1) : -1;
    e.expected = obj.contains(QStringLiteral("expected")) ? obj.value(QStringLiteral("expected")).toInt(-1) : -1;
    e.reason = obj.value(QStringLiteral("reason")).toString().trimmed();
    e.scope = obj.value(QStringLiteral("scope")).toString().trimmed();

    if (e.state == AiCoverageState::NotApplicable && e.reason.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Для области '%1' со статусом not_applicable обязательна причина reason.").arg(areaName);
        return false;
    }
    out = e;
    return true;
}

// ============================================================================
// AiOperationResult
// ============================================================================

bool AiOperationResult::isCompleteForRequiredAreas(QStringList *reasonsOut) const
{
    QStringList reasons;
    if (execution != QLatin1String("completed")) {
        reasons << QStringLiteral("Выполнение не завершено успешно (execution=%1).").arg(execution);
    }

    const QStringList areasToCheck = !requiredAreas.isEmpty() ? requiredAreas : coverage.keys();
    if (areasToCheck.isEmpty()) {
        reasons << QStringLiteral("Отсутствуют обязательные области покрытия coverage.");
    }
    for (const QString &reqArea : areasToCheck) {
        if (!coverage.contains(reqArea)) {
            reasons << QStringLiteral("Отсутствует обязательная область покрытия '%1'.").arg(reqArea);
            continue;
        }
        const AiCoverageEntry &e = coverage.value(reqArea);
        if (e.state != AiCoverageState::Complete) {
            reasons << QStringLiteral("Область '%1' имеет статус '%2'%3")
                           .arg(reqArea, AiCoverageEntry::stateToString(e.state),
                                e.reason.isEmpty() ? QString() : (QStringLiteral(": ") + e.reason));
        }
    }

    // Even if not in requiredAreas, any Failed or Partial domain bars claiming overall completeness
    for (auto it = coverage.constBegin(); it != coverage.constEnd(); ++it) {
        if (it.value().state == AiCoverageState::Partial || it.value().state == AiCoverageState::Failed) {
            if (!areasToCheck.contains(it.key())) {
                reasons << QStringLiteral("Смежная область '%1' выполнена неполно (%2)%3")
                               .arg(it.key(), AiCoverageEntry::stateToString(it.value().state),
                                    it.value().reason.isEmpty() ? QString() : (QStringLiteral(": ") + it.value().reason));
            }
        }
    }

    if (reasonsOut) {
        *reasonsOut = reasons;
    }
    return reasons.isEmpty();
}

bool AiOperationResult::validateInvariants(QString *errOut) const
{
    if (schemaVersion.trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Отсутствует schema_version в OperationResult.");
        return false;
    }
    if (execution != QLatin1String("completed") &&
        execution != QLatin1String("failed") &&
        execution != QLatin1String("cancelled")) {
        if (errOut) *errOut = QStringLiteral("Недопустимый execution '%1' в OperationResult.").arg(execution);
        return false;
    }
    if (coverage.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В OperationResult отсутствует объект coverage.");
        return false;
    }
    for (auto it = coverage.constBegin(); it != coverage.constEnd(); ++it) {
        if (it.value().state == AiCoverageState::NotApplicable && it.value().reason.trimmed().isEmpty()) {
            if (errOut) {
                *errOut = QStringLiteral("Область coverage '%1' со статусом not_applicable не содержит причину reason.").arg(it.key());
            }
            return false;
        }
    }
    QStringList reasons;
    const bool complete = isCompleteForRequiredAreas(&reasons);
    if (identical.has_value() && identical.value() && !complete) {
        if (errOut) {
            *errOut = QStringLiteral("Нарушение контракта: identical=true при неполном покрытии (%1).")
                          .arg(reasons.join(QStringLiteral("; ")));
        }
        return false;
    }
    return true;
}

QJsonObject AiOperationResult::coverageSummaryJson() const
{
    QStringList reasons;
    const bool complete = isCompleteForRequiredAreas(&reasons);
    QJsonObject covObj;
    for (auto it = coverage.constBegin(); it != coverage.constEnd(); ++it) {
        covObj.insert(it.key(), AiCoverageEntry::stateToString(it.value().state));
    }
    return QJsonObject{
        {QStringLiteral("complete"), complete},
        {QStringLiteral("areas"), covObj},
        {QStringLiteral("incomplete_reasons"), QJsonArray::fromStringList(reasons)}
    };
}

QJsonObject AiOperationResult::toJson() const
{
    QJsonObject covObj;
    for (auto it = coverage.constBegin(); it != coverage.constEnd(); ++it) {
        covObj.insert(it.key(), it.value().toJson());
    }
    QJsonArray docRefsArr;
    for (const AiDocumentRef &ref : documentRefs) {
        docRefsArr.append(ref.toJson());
    }
    QJsonArray locArr;
    for (const AiDocumentLocator &loc : locators) {
        locArr.append(loc.toJson());
    }

    QStringList compReasons;
    const bool complete = isCompleteForRequiredAreas(&compReasons);

    QJsonObject obj{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("run_id"), runId},
        {QStringLiteral("execution"), execution},
        {QStringLiteral("complete"), complete},
        {QStringLiteral("coverage"), covObj},
        {QStringLiteral("required_areas"), QJsonArray::fromStringList(requiredAreas)},
        {QStringLiteral("document_refs"), docRefsArr},
        {QStringLiteral("locators"), locArr},
        {QStringLiteral("findings"), findings},
        {QStringLiteral("artifacts"), artifacts},
        {QStringLiteral("limitations"), QJsonArray::fromStringList(limitations)},
        {QStringLiteral("output_truncated"), outputTruncated},
        {QStringLiteral("input_truncated"), inputTruncated},
        {QStringLiteral("comparison_scope"), comparisonScope},
        {QStringLiteral("engine_version"), engineVersion}
    };
    if (identical.has_value()) {
        obj.insert(QStringLiteral("identical"), identical.value());
    } else {
        obj.insert(QStringLiteral("identical"), QJsonValue::Null);
    }
    if (!error.isEmpty()) {
        obj.insert(QStringLiteral("error"), error);
    }
    if (!legacyPayload.isEmpty()) {
        obj.insert(QStringLiteral("legacy_payload"), legacyPayload);
    }
    return obj;
}

bool AiOperationResult::fromJson(const QJsonObject &obj, AiOperationResult &out, QString *errOut)
{
    if (!obj.contains(QStringLiteral("schema_version")) || !obj.value(QStringLiteral("schema_version")).isString()) {
        if (errOut) *errOut = QStringLiteral("В OperationResult отсутствует обязательное строковое поле schema_version.");
        return false;
    }
    const QString ver = obj.value(QStringLiteral("schema_version")).toString().trimmed();
    if (!ver.startsWith(QStringLiteral("1."))) {
        if (errOut) *errOut = QStringLiteral("Неподдерживаемая schema_version OperationResult: '%1'.").arg(ver);
        return false;
    }
    if (!obj.contains(QStringLiteral("execution")) || !obj.value(QStringLiteral("execution")).isString()) {
        if (errOut) *errOut = QStringLiteral("В OperationResult отсутствует обязательное поле execution.");
        return false;
    }
    if (!obj.contains(QStringLiteral("coverage")) || !obj.value(QStringLiteral("coverage")).isObject()) {
        if (errOut) *errOut = QStringLiteral("В OperationResult отсутствует обязательный объект coverage.");
        return false;
    }

    AiOperationResult res;
    res.schemaVersion = ver;
    res.runId = obj.value(QStringLiteral("run_id")).toString();
    res.execution = obj.value(QStringLiteral("execution")).toString();

    const QJsonObject covObj = obj.value(QStringLiteral("coverage")).toObject();
    for (auto it = covObj.constBegin(); it != covObj.constEnd(); ++it) {
        if (!it.value().isObject()) {
            if (errOut) *errOut = QStringLiteral("Запись coverage['%1'] должна быть объектом.").arg(it.key());
            return false;
        }
        AiCoverageEntry ce;
        if (!AiCoverageEntry::fromJson(it.key(), it.value().toObject(), ce, errOut)) {
            return false;
        }
        res.coverage.insert(it.key(), ce);
    }

    for (const QJsonValue &rv : obj.value(QStringLiteral("required_areas")).toArray()) {
        res.requiredAreas << rv.toString();
    }
    for (const QJsonValue &dv : obj.value(QStringLiteral("document_refs")).toArray()) {
        AiDocumentRef dref;
        if (!AiDocumentRef::fromJson(dv.toObject(), dref, errOut)) {
            return false;
        }
        res.documentRefs.append(dref);
    }
    for (const QJsonValue &lv : obj.value(QStringLiteral("locators")).toArray()) {
        AiDocumentLocator loc;
        if (!AiDocumentLocator::fromJson(lv.toObject(), loc, errOut)) {
            return false;
        }
        res.locators.append(loc);
    }
    res.findings = obj.value(QStringLiteral("findings")).toArray();
    res.artifacts = obj.value(QStringLiteral("artifacts")).toArray();
    for (const QJsonValue &lim : obj.value(QStringLiteral("limitations")).toArray()) {
        res.limitations << lim.toString();
    }
    res.outputTruncated = obj.value(QStringLiteral("output_truncated")).toBool(false);
    res.inputTruncated = obj.value(QStringLiteral("input_truncated")).toBool(false);
    res.comparisonScope = obj.value(QStringLiteral("comparison_scope")).toString();
    res.engineVersion = obj.value(QStringLiteral("engine_version")).toString();
    res.error = obj.value(QStringLiteral("error")).toString();
    res.legacyPayload = obj.value(QStringLiteral("legacy_payload")).toObject();

    const QJsonValue idVal = obj.value(QStringLiteral("identical"));
    if (idVal.isBool()) {
        res.identical = idVal.toBool();
    } else {
        res.identical = std::nullopt;
    }

    if (obj.contains(QStringLiteral("complete")) && obj.value(QStringLiteral("complete")).isBool()) {
        const bool declaredComplete = obj.value(QStringLiteral("complete")).toBool();
        if (declaredComplete != res.isCompleteForRequiredAreas()) {
            if (errOut) {
                *errOut = QStringLiteral("Противоречие контракта: поле complete не согласовано с coverage и execution.");
            }
            return false;
        }
    }

    if (!res.validateInvariants(errOut)) {
        return false;
    }
    out = res;
    return true;
}

// ============================================================================
// AiLegacyContractAdapter
// ============================================================================

bool AiLegacyContractAdapter::fromLegacyComparisonResponse(const QJsonObject &legacyResp,
                                                           const QString &runId,
                                                           AiOperationResult &out,
                                                           QString *contractErrOut)
{
    AiOperationResult res;
    res.schemaVersion = QStringLiteral("1.0");
    res.runId = runId;
    res.engineVersion = QStringLiteral("legacy_a03_compare");

    const bool okFlag = legacyResp.value(QStringLiteral("ok")).toBool(false);
    const QJsonObject payload = legacyResp.contains(QStringLiteral("result")) && legacyResp.value(QStringLiteral("result")).isObject()
        ? legacyResp.value(QStringLiteral("result")).toObject()
        : legacyResp;
    res.legacyPayload = payload;

    const bool hasComplete = payload.contains(QStringLiteral("complete"));
    const bool completeFlag = payload.value(QStringLiteral("complete")).toBool(false);
    const bool hasIncomplete = payload.contains(QStringLiteral("incomplete"));
    const bool incompleteFlag = payload.value(QStringLiteral("incomplete")).toBool(!completeFlag);
    const QJsonArray reasonsArr = payload.value(QStringLiteral("incomplete_reasons")).toArray();

    if (hasComplete && hasIncomplete && completeFlag == incompleteFlag) {
        if (contractErrOut) {
            *contractErrOut = QStringLiteral("Противоречивый ответ сравнения: complete и incomplete совпадают.");
        }
        return false;
    }

    const QJsonValue identicalVal = payload.value(QStringLiteral("identical"));
    if (identicalVal.isBool() && identicalVal.toBool() && (incompleteFlag || !completeFlag || !reasonsArr.isEmpty() || !okFlag)) {
        if (contractErrOut) {
            *contractErrOut = QStringLiteral("Противоречивый ответ сравнения: identical=true при неполном или ошибочном исходе.");
        }
        return false;
    }

    res.comparisonScope = payload.value(QStringLiteral("comparison_scope")).toString().trimmed();
    res.inputTruncated = payload.value(QStringLiteral("input_truncated")).toBool(false);
    res.outputTruncated = payload.value(QStringLiteral("changes_truncated")).toBool(false);
    res.error = legacyResp.value(QStringLiteral("error")).toString();

    for (const QJsonValue &rv : reasonsArr) {
        const QString s = rv.toString().trimmed();
        if (!s.isEmpty()) res.limitations << s;
    }
    if (res.outputTruncated) {
        res.limitations << QStringLiteral("changes_truncated");
    }

    auto setCov = [&](const QString &area, AiCoverageState state, const QString &reason = QString(), const QString &scope = QString()) {
        AiCoverageEntry e;
        e.area = area;
        e.state = state;
        e.reason = reason;
        e.scope = scope;
        res.coverage.insert(area, e);
    };

    if (res.comparisonScope == QLatin1String("xlsx_cells_values_and_formulas_no_recalc")) {
        const bool recalculated = payload.value(QStringLiteral("recalculated")).toBool(false);
        if (recalculated) {
            if (contractErrOut) {
                *contractErrOut = QStringLiteral("Противоречие границ XLSX: comparison_scope=xlsx_cells_values_and_formulas_no_recalc при recalculated=true.");
            }
            return false;
        }
        res.requiredAreas = {QStringLiteral("cells_values"), QStringLiteral("formulas")};
        setCov(QStringLiteral("cells_values"), okFlag && !incompleteFlag ? AiCoverageState::Complete : AiCoverageState::Partial);
        setCov(QStringLiteral("formulas"), okFlag && !incompleteFlag ? AiCoverageState::Complete : AiCoverageState::Partial);
        setCov(QStringLiteral("recalculation"), AiCoverageState::NotApplicable, QStringLiteral("no_recalc"), QStringLiteral("xlsx_no_recalc"));
        res.limitations << QStringLiteral("xlsx_no_recalc");
    } else if (res.comparisonScope == QLatin1String("dwg_metadata_and_geometry") ||
               res.comparisonScope == QLatin1String("dwg_metadata_only")) {
        const bool geomOnlyFail = (res.comparisonScope == QLatin1String("dwg_metadata_only")) ||
                                  payload.contains(QStringLiteral("geometric_diff_error"));
        res.requiredAreas = {QStringLiteral("dwg_metadata"), QStringLiteral("dwg_geometry")};
        setCov(QStringLiteral("dwg_metadata"), res.inputTruncated ? AiCoverageState::Partial : AiCoverageState::Complete,
               res.inputTruncated ? QStringLiteral("input_truncated") : QString());
        if (geomOnlyFail) {
            setCov(QStringLiteral("dwg_geometry"), AiCoverageState::Failed,
                   payload.value(QStringLiteral("geometric_diff_error")).toString(QStringLiteral("geometric_diff_failed")));
        } else {
            setCov(QStringLiteral("dwg_geometry"), okFlag && !incompleteFlag ? AiCoverageState::Complete : AiCoverageState::Partial);
        }
    } else {
        const QString areaName = res.comparisonScope.isEmpty() ? QStringLiteral("document_text") : QStringLiteral("document_content");
        res.requiredAreas = {areaName};
        if (!okFlag && payload.isEmpty()) {
            setCov(areaName, AiCoverageState::Failed, res.error.isEmpty() ? QStringLiteral("compare_failed") : res.error);
        } else if (incompleteFlag || res.inputTruncated) {
            setCov(areaName, AiCoverageState::Partial,
                   res.limitations.isEmpty() ? QStringLiteral("incomplete_read") : res.limitations.join(QStringLiteral("; ")));
        } else {
            setCov(areaName, AiCoverageState::Complete);
        }
    }

    if (identicalVal.isBool() && res.isCompleteForRequiredAreas()) {
        res.identical = identicalVal.toBool();
    } else {
        res.identical = std::nullopt;
    }

    res.execution = (okFlag || !payload.isEmpty()) ? QStringLiteral("completed") : QStringLiteral("failed");
    if (!okFlag && payload.isEmpty()) {
        res.execution = QStringLiteral("failed");
    }
    if (!res.validateInvariants(contractErrOut)) {
        return false;
    }

    out = res;
    return true;
}

bool AiLegacyContractAdapter::fromLegacyDwgInspectResponse(const QJsonObject &legacyResp,
                                                           const QString &runId,
                                                           AiOperationResult &out,
                                                           QString *contractErrOut)
{
    AiOperationResult res;
    res.schemaVersion = QStringLiteral("1.0");
    res.runId = runId;
    res.comparisonScope = QStringLiteral("dwg_inspect");
    res.engineVersion = QStringLiteral("dwg_inspect_v1");

    const QJsonObject payload = legacyResp.contains(QStringLiteral("result")) && legacyResp.value(QStringLiteral("result")).isObject()
        ? legacyResp.value(QStringLiteral("result")).toObject()
        : legacyResp;
    res.legacyPayload = payload;
    res.requiredAreas = {QStringLiteral("dwg_blocks")};

    auto failInspect = [&](const QString &msg) {
        res.execution = QStringLiteral("failed");
        res.error = msg;
        AiCoverageEntry e;
        e.area = QStringLiteral("dwg_blocks");
        e.state = AiCoverageState::Failed;
        e.reason = msg;
        res.coverage.insert(e.area, e);
        res.identical = std::nullopt;
        out = res;
        if (contractErrOut) *contractErrOut = msg;
        return false;
    };

    if (legacyResp.contains(QStringLiteral("ok")) && !legacyResp.value(QStringLiteral("ok")).toBool()) {
        return failInspect(legacyResp.value(QStringLiteral("error")).toString(QStringLiteral("Ошибка протокола inspect_dwg.")));
    }

    if (payload.contains(QStringLiteral("schema_version"))) {
        const int sv = payload.value(QStringLiteral("schema_version")).toInt(-1);
        if (sv != 1) {
            return failInspect(QStringLiteral("Неизвестная версия схемы inspect_dwg: %1.").arg(sv));
        }
    }

    if (!payload.contains(QStringLiteral("blocks")) || !payload.value(QStringLiteral("blocks")).isArray()) {
        return failInspect(QStringLiteral("В ответе inspect_dwg отсутствует обязательный массив blocks."));
    }

    const QJsonArray blocks = payload.value(QStringLiteral("blocks")).toArray();
    const bool truncated = payload.value(QStringLiteral("blocks_limit_reached")).toBool(false) ||
                           payload.value(QStringLiteral("truncated")).toBool(false);
    AiCoverageEntry e;
    e.area = QStringLiteral("dwg_blocks");
    e.state = truncated ? AiCoverageState::Partial : AiCoverageState::Complete;
    e.processed = blocks.size();
    e.reason = truncated ? QStringLiteral("blocks_limit_reached") : QString();
    res.coverage.insert(e.area, e);
    res.inputTruncated = truncated;
    res.execution = QStringLiteral("completed");
    out = res;
    return true;
}

QJsonObject AiLegacyContractAdapter::toLegacyToolEnvelope(const AiOperationResult &opRes,
                                                          QString *contractErrOut)
{
    QString err;
    if (!opRes.validateInvariants(&err)) {
        if (contractErrOut) *contractErrOut = err;
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), err}
        };
    }

    QStringList incompleteReasons;
    const bool isComplete = opRes.isCompleteForRequiredAreas(&incompleteReasons);

    QJsonObject resultObj = opRes.legacyPayload;
    resultObj.insert(QStringLiteral("complete"), isComplete);
    resultObj.insert(QStringLiteral("incomplete"), !isComplete);
    resultObj.insert(QStringLiteral("input_truncated"), opRes.inputTruncated);
    resultObj.insert(QStringLiteral("changes_truncated"), opRes.outputTruncated);
    if (!opRes.comparisonScope.isEmpty()) {
        resultObj.insert(QStringLiteral("comparison_scope"), opRes.comparisonScope);
        if (opRes.comparisonScope == QLatin1String("xlsx_cells_values_and_formulas_no_recalc")) {
            resultObj.insert(QStringLiteral("recalculated"), false);
        }
    }
    if (!incompleteReasons.isEmpty()) {
        resultObj.insert(QStringLiteral("incomplete_reasons"), QJsonArray::fromStringList(incompleteReasons));
    }

    if (!isComplete || opRes.execution != QLatin1String("completed")) {
        resultObj.insert(QStringLiteral("identical"), QJsonValue::Null);
        const QString errMsg = !opRes.error.isEmpty()
            ? opRes.error
            : (!incompleteReasons.isEmpty() ? incompleteReasons.join(QStringLiteral("; ")) : QStringLiteral("Операция выполнена неполно."));
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("error"), errMsg},
            {QStringLiteral("result"), resultObj}
        };
    }

    if (opRes.identical.has_value()) {
        resultObj.insert(QStringLiteral("identical"), opRes.identical.value());
    }
    return QJsonObject{
        {QStringLiteral("ok"), true},
        {QStringLiteral("result"), resultObj}
    };
}

AiOperationResult AiLegacyContractAdapter::fromChangeRegisterResult(const AiChangeRegisterResult &regRes,
                                                                    const QString &runId)
{
    AiOperationResult op;
    op.schemaVersion = QStringLiteral("1.0");
    op.runId = !runId.trimmed().isEmpty()
        ? runId
        : regRes.registerJson.value(QStringLiteral("register_id")).toString();
    op.engineVersion = QStringLiteral("change_register_v1");
    op.comparisonScope = QStringLiteral("package_change_register");
    op.findings = regRes.registerJson.value(QStringLiteral("remarks")).toArray();

    if (regRes.cancelled) {
        op.execution = QStringLiteral("cancelled");
        op.error = regRes.error;
    } else if (!regRes.ok) {
        op.execution = QStringLiteral("failed");
        op.error = regRes.error;
    } else {
        op.execution = QStringLiteral("completed");
    }

    // Collect versioned DocumentRefs from current_snapshot and previous_snapshot
    QHash<QString, AiDocumentRef> currRefsByName;
    auto collectSnapRefs = [&](const QString &snapKey, bool isCurrent) {
        const AiPackageSnapshot snap = AiPackageSnapshot::fromJson(regRes.registerJson.value(snapKey).toObject());
        for (const AiPackageDocumentEntry &e : snap.documents) {
            const AiDocumentRef ref = AiDocumentRef::fromPackageEntry(e);
            op.documentRefs.append(ref);
            if (isCurrent) {
                currRefsByName.insert(e.fileName, ref);
                currRefsByName.insert(e.relativePath, ref);
            }
        }
    };
    collectSnapRefs(QStringLiteral("current_snapshot"), true);
    collectSnapRefs(QStringLiteral("previous_snapshot"), false);

    // Build version-bound AiDocumentLocators for every remark's DWG and XLSX sources
    for (const QJsonValue &rv : op.findings) {
        const QJsonObject ro = rv.toObject();
        const QJsonObject srcs = ro.value(QStringLiteral("sources")).toObject();
        for (const QJsonValue &dv : srcs.value(QStringLiteral("dwg_sources")).toArray()) {
            const QJsonObject d = dv.toObject();
            const QString file = d.value(QStringLiteral("file")).toString();
            const AiDocumentRef ref = currRefsByName.value(file);
            if (!ref.logicalId.isEmpty() && (!ref.sha256.isEmpty() || !ref.revision.isEmpty())) {
                AiDocumentLocator loc;
                loc.kind = AiDocumentLocator::Kind::DwgEntity;
                loc.documentRef = ref;
                loc.space = d.value(QStringLiteral("space")).toString(QStringLiteral("ModelSpace"));
                loc.layout = d.value(QStringLiteral("layout")).toString(QStringLiteral("Model"));
                loc.handle = !d.value(QStringLiteral("handle")).toString().isEmpty()
                    ? d.value(QStringLiteral("handle")).toString()
                    : d.value(QStringLiteral("insert_id")).toString();
                if (!loc.handle.isEmpty()) {
                    op.locators.append(loc);
                }
            }
        }
        for (const QJsonValue &sv : srcs.value(QStringLiteral("spec_sources")).toArray()) {
            const QJsonObject s = sv.toObject();
            const QString file = s.value(QStringLiteral("file")).toString();
            const AiDocumentRef ref = currRefsByName.value(file);
            if (!ref.logicalId.isEmpty() && (!ref.sha256.isEmpty() || !ref.revision.isEmpty())) {
                AiDocumentLocator loc;
                loc.kind = AiDocumentLocator::Kind::ExcelCell;
                loc.documentRef = ref;
                loc.sheetName = s.value(QStringLiteral("sheet")).toString(QStringLiteral("Sheet1"));
                loc.sheetId = s.value(QStringLiteral("sheet_id")).toString(loc.sheetName);
                loc.cellAddress = !s.value(QStringLiteral("address")).toString().isEmpty()
                    ? s.value(QStringLiteral("address")).toString()
                    : s.value(QStringLiteral("qty_ref")).toString();
                if (!loc.cellAddress.isEmpty()) {
                    op.locators.append(loc);
                }
            }
        }
    }

    const QJsonObject currAudit = regRes.registerJson.value(QStringLiteral("current_audit_summary")).toObject();
    const bool auditComplete = currAudit.value(QStringLiteral("complete")).toBool(false);
    const bool crossExecuted = currAudit.value(QStringLiteral("cross_check")).toObject().value(QStringLiteral("executed")).toBool(false);
    const int ambigCount = regRes.registerJson.value(QStringLiteral("summary")).toObject().value(QStringLiteral("ambiguous_pairs_count")).toInt(0);

    op.requiredAreas = {
        QStringLiteral("package_snapshot"),
        QStringLiteral("revision_pairing"),
        QStringLiteral("reconciliation"),
        QStringLiteral("freshness")
    };

    AiCoverageEntry snapCov{QStringLiteral("package_snapshot"), regRes.ok ? AiCoverageState::Complete : AiCoverageState::Failed};
    if (!regRes.ok) snapCov.reason = regRes.error;
    op.coverage.insert(snapCov.area, snapCov);

    AiCoverageEntry pairCov{QStringLiteral("revision_pairing"),
                            ambigCount > 0 ? AiCoverageState::Partial : AiCoverageState::Complete};
    if (ambigCount > 0) pairCov.reason = QStringLiteral("ambiguous_pairs=%1").arg(ambigCount);
    op.coverage.insert(pairCov.area, pairCov);

    AiCoverageEntry recCov{QStringLiteral("reconciliation"),
                           (auditComplete && crossExecuted)
                               ? AiCoverageState::Complete
                               : (crossExecuted ? AiCoverageState::Partial : AiCoverageState::Failed)};
    if (recCov.state != AiCoverageState::Complete) {
        recCov.reason = currAudit.value(QStringLiteral("cross_check")).toObject().value(QStringLiteral("reason"))
                            .toString(regRes.uncheckedCount > 0 ? QStringLiteral("unchecked_items=%1").arg(regRes.uncheckedCount) : QStringLiteral("audit_incomplete"));
    }
    op.coverage.insert(recCov.area, recCov);

    AiCoverageEntry freshCov{QStringLiteral("freshness"),
                             regRes.stale ? AiCoverageState::Failed : AiCoverageState::Complete};
    if (regRes.stale) freshCov.reason = QStringLiteral("stale_input");
    op.coverage.insert(freshCov.area, freshCov);

    // Reflect document-level diffs into coverage as well
    const QJsonArray docChanges = regRes.registerJson.value(QStringLiteral("document_changes")).toArray();
    if (!docChanges.isEmpty()) {
        bool anyPartialOrFailed = false;
        QStringList diffReasons;
        for (const QJsonValue &dcv : docChanges) {
            const QJsonObject dco = dcv.toObject();
            if (dco.contains(QStringLiteral("diff_error"))) {
                anyPartialOrFailed = true;
                diffReasons << dco.value(QStringLiteral("diff_error")).toString();
            } else if (dco.contains(QStringLiteral("operation_coverage"))) {
                const QJsonObject oc = dco.value(QStringLiteral("operation_coverage")).toObject();
                if (!oc.value(QStringLiteral("complete")).toBool(true)) {
                    anyPartialOrFailed = true;
                    for (const QJsonValue &rv : oc.value(QStringLiteral("incomplete_reasons")).toArray()) {
                        diffReasons << rv.toString();
                    }
                }
            }
        }
        AiCoverageEntry diffCov{QStringLiteral("document_comparison"),
                                anyPartialOrFailed ? AiCoverageState::Partial : AiCoverageState::Complete};
        diffCov.processed = docChanges.size();
        diffCov.expected = docChanges.size();
        if (!diffReasons.isEmpty()) diffCov.reason = diffReasons.join(QStringLiteral("; "));
        op.coverage.insert(diffCov.area, diffCov);
    } else {
        AiCoverageEntry diffCov{QStringLiteral("document_comparison"),
                                AiCoverageState::NotApplicable,
                                0, 0,
                                QStringLiteral("no_modified_paired_documents")};
        op.coverage.insert(diffCov.area, diffCov);
    }

    if (!regRes.complete) {
        op.limitations << QStringLiteral("verification_status=%1").arg(regRes.verificationStatus);
    }
    return op;
}
