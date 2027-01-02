#include "AiContractValidator.h"
#include "AiCoreContracts.h"
#include "AiToolAccessPolicy.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

namespace {

const QSet<QString> &allowedDwgModifyActions()
{
    static const QSet<QString> kActions = {
        QStringLiteral("add"), QStringLiteral("delete"), QStringLiteral("erase"), QStringLiteral("remove"),
        QStringLiteral("move"), QStringLiteral("translate"), QStringLiteral("rotate"), QStringLiteral("scale"),
        QStringLiteral("mirror"), QStringLiteral("copy"), QStringLiteral("array"),
        QStringLiteral("set_properties"), QStringLiteral("change_properties"),
        QStringLiteral("stretch"), QStringLiteral("offset"),
        QStringLiteral("clip_to_polygon"), QStringLiteral("trim_to_polygon"), QStringLiteral("clip"),
        QStringLiteral("match_properties"), QStringLiteral("clone_style"), QStringLiteral("resolve_overlaps"),
        QStringLiteral("attach_xref"), QStringLiteral("bind_xref"), QStringLiteral("detach_xref"), QStringLiteral("fix_xref_paths"),
        QStringLiteral("run_script"), QStringLiteral("cad_script"), QStringLiteral("script"),
        QStringLiteral("explode"), QStringLiteral("burst"), QStringLiteral("join"), QStringLiteral("pedit_join"),
        QStringLiteral("fillet"), QStringLiteral("chamfer"), QStringLiteral("trim"), QStringLiteral("extend"),
        QStringLiteral("align"),
        QStringLiteral("insert_vertex"), QStringLiteral("move_vertex"), QStringLiteral("delete_vertex"),
        QStringLiteral("set_bulge"), QStringLiteral("break"), QStringLiteral("boolean_contours"),
        QStringLiteral("edit_data_table"), QStringLiteral("edit_table"),
        QStringLiteral("edit_table_cell"), QStringLiteral("update_table_cell")
    };
    return kActions;
}

const QSet<QString> &allowedWordEditActions()
{
    static const QSet<QString> kActions = {
        QStringLiteral("replace"), QStringLiteral("replace_text"), QStringLiteral("append"),
        QStringLiteral("prepend"), QStringLiteral("insert_after"), QStringLiteral("insert_before"),
        QStringLiteral("delete"), QStringLiteral("move_block"), QStringLiteral("set_cell"),
        QStringLiteral("insert_row"), QStringLiteral("delete_row"),
        QStringLiteral("insert_column"), QStringLiteral("delete_column"),
        QStringLiteral("merge_cells"), QStringLiteral("split_cell"), QStringLiteral("set_table_widths")
    };
    return kActions;
}

const QSet<QString> &allowedWordReviewActions()
{
    static const QSet<QString> kActions = {
        QStringLiteral("inspect"), QStringLiteral("list"), QStringLiteral("accept"), QStringLiteral("reject"),
        QStringLiteral("accept_all"), QStringLiteral("reject_all"), QStringLiteral("comment"),
        QStringLiteral("add_comment"), QStringLiteral("reply"), QStringLiteral("resolve"), QStringLiteral("delete_comment")
    };
    return kActions;
}

} // namespace

// ============================================================================
// AiProcessProtocolNegotiation
// ============================================================================

const QStringList &AiProcessProtocolNegotiation::legacyV0SupportedOps()
{
    static const QStringList kLegacyOps = {
        QStringLiteral("inspect"),
        QStringLiteral("audit"),
        QStringLiteral("render"),
        QStringLiteral("edit_attributes"),
        QStringLiteral("replace_text"),
        QStringLiteral("fix_layers"),
        QStringLiteral("create_sample"),
        QStringLiteral("diff_drawings"),
        QStringLiteral("modify_geometry")
    };
    return kLegacyOps;
}

AiProcessProtocolNegotiation AiProcessProtocolNegotiation::negotiateFromCapabilitiesJson(const QJsonObject &resp)
{
    const QJsonObject payload = resp.contains(QStringLiteral("result")) && resp.value(QStringLiteral("result")).isObject()
        ? resp.value(QStringLiteral("result")).toObject()
        : resp;

    AiProcessProtocolNegotiation neg;
    const QString proto = payload.value(QStringLiteral("protocol_version")).toString().trimmed();
    const bool hasReadOrCaps = payload.contains(QStringLiteral("capabilities")) ||
                               payload.contains(QStringLiteral("read_ops")) ||
                               !proto.isEmpty();

    if (!hasReadOrCaps) {
        // Legacy v0 server (e.g., old ping returning only {pong: true}): restrict strictly to verified legacy ops
        neg.protocolVersion = QStringLiteral("0.0");
        neg.schemaVersion = 0;
        neg.isLegacyV0 = true;
        neg.supportedReadOps = {QStringLiteral("inspect"), QStringLiteral("audit"), QStringLiteral("render"), QStringLiteral("diff_drawings")};
        neg.supportedWriteOps = {QStringLiteral("edit_attributes"), QStringLiteral("replace_text"), QStringLiteral("fix_layers"),
                                 QStringLiteral("create_sample"), QStringLiteral("modify_geometry")};
        return neg;
    }

    neg.protocolVersion = proto.isEmpty() ? QStringLiteral("1.0") : proto;
    neg.schemaVersion = payload.value(QStringLiteral("schema_version")).toInt(1);
    neg.isLegacyV0 = neg.protocolVersion.startsWith(QStringLiteral("0."));
    for (const QJsonValue &v : payload.value(QStringLiteral("read_ops")).toArray()) {
        neg.supportedReadOps << v.toString().trimmed().toLower();
    }
    for (const QJsonValue &v : payload.value(QStringLiteral("write_ops")).toArray()) {
        neg.supportedWriteOps << v.toString().trimmed().toLower();
    }
    for (const QJsonValue &v : payload.value(QStringLiteral("modify_actions")).toArray()) {
        neg.supportedModifyActions << v.toString().trimmed().toLower();
    }
    for (const QJsonValue &v : payload.value(QStringLiteral("capabilities")).toArray()) {
        neg.capabilities << v.toString().trimmed().toLower();
    }
    return neg;
}

bool AiProcessProtocolNegotiation::isOperationSupported(const QString &op, QString *reasonOut) const
{
    const QString clean = op.trimmed().toLower();
    if (clean.isEmpty()) {
        if (reasonOut) *reasonOut = QStringLiteral("Пустое имя операции протокола.");
        return false;
    }
    if (isLegacyV0) {
        if (legacyV0SupportedOps().contains(clean)) {
            return true;
        }
        if (reasonOut) {
            *reasonOut = QStringLiteral("Операция '%1' не поддерживается устаревшим процессом протокола v0.").arg(op);
        }
        return false;
    }
    if (supportedReadOps.contains(clean) || supportedWriteOps.contains(clean)) {
        return true;
    }
    if (reasonOut) {
        *reasonOut = QStringLiteral("Операция '%1' отсутствует в объявленных возможностях процесса (protocol=%2).")
                         .arg(op, protocolVersion);
    }
    return false;
}

QJsonObject AiProcessProtocolNegotiation::toJson() const
{
    return QJsonObject{
        {QStringLiteral("protocol_version"), protocolVersion},
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("is_legacy_v0"), isLegacyV0},
        {QStringLiteral("supported_read_ops"), QJsonArray::fromStringList(supportedReadOps)},
        {QStringLiteral("supported_write_ops"), QJsonArray::fromStringList(supportedWriteOps)},
        {QStringLiteral("supported_modify_actions"), QJsonArray::fromStringList(supportedModifyActions)},
        {QStringLiteral("capabilities"), QJsonArray::fromStringList(capabilities)}
    };
}

// ============================================================================
// AiContractValidator
// ============================================================================

bool AiContractValidator::validateOperationResultJson(const QJsonObject &obj, QString *errOut)
{
    AiOperationResult op;
    return AiOperationResult::fromJson(obj, op, errOut);
}

bool AiContractValidator::validateDocumentLocatorJson(const QJsonObject &obj, QString *errOut)
{
    AiDocumentLocator loc;
    return AiDocumentLocator::fromJson(obj, loc, errOut);
}

bool AiContractValidator::validateDwgInspectJson(const QJsonObject &obj, QString *errOut)
{
    AiOperationResult op;
    return AiLegacyContractAdapter::fromLegacyDwgInspectResponse(obj, QStringLiteral("contract_check"), op, errOut);
}

bool AiContractValidator::validateWriteActionRequest(const QString &toolName,
                                                       const QString &actionName,
                                                       const QJsonObject &args,
                                                       QString *errOut)
{
    const QString tClean = toolName.trimmed();
    if (tClean.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Пустое имя инструмента записи.");
        return false;
    }

    if (tClean == QLatin1String("modify_dwg_geometry") || tClean == QLatin1String("modify_geometry")) {
        static const QSet<QString> kShortcutActions = {
            QStringLiteral("cleanup_geometry"), QStringLiteral("add_revision_clouds"),
            QStringLiteral("auto_dimension"), QStringLiteral("auto_sheet")
        };
        auto checkOneOpAction = [&](const QString &rawAct, int opIndex) -> bool {
            const QString prefix = (opIndex >= 0) ? QStringLiteral("operations[%1]: ").arg(opIndex) : QString();
            const QString act = rawAct.trimmed().toLower();
            if (act.isEmpty()) {
                if (errOut) *errOut = prefix + QStringLiteral("В modify_geometry отсутствует обязательное поле action.");
                return false;
            }
            if (!allowedDwgModifyActions().contains(act)) {
                if (errOut) {
                    *errOut = prefix + QStringLiteral("Несовместимое действие записи '%1' для инструмента '%2'.")
                                           .arg(rawAct, tClean);
                }
                return false;
            }
            return true;
        };

        const QString topAct = (!actionName.trimmed().isEmpty()
            ? actionName
            : args.value(QStringLiteral("action")).toString()).trimmed();
        if (!topAct.isEmpty()) {
            const QString lowTop = topAct.toLower();
            if (!allowedDwgModifyActions().contains(lowTop) && !kShortcutActions.contains(lowTop)) {
                if (errOut) {
                    *errOut = QStringLiteral("Несовместимое действие записи '%1' для инструмента '%2'.")
                                  .arg(topAct, tClean);
                }
                return false;
            }
        }
        if (args.contains(QStringLiteral("operations"))) {
            if (!args.value(QStringLiteral("operations")).isArray()) {
                if (errOut) *errOut = QStringLiteral("Поле operations для modify_geometry должно быть массивом.");
                return false;
            }
            const QJsonArray opsArr = args.value(QStringLiteral("operations")).toArray();
            for (int opIndex = 0; opIndex < opsArr.size(); ++opIndex) {
                const QJsonObject oo = opsArr.at(opIndex).toObject();
                const QString a = !oo.value(QStringLiteral("action")).toString().trimmed().isEmpty()
                    ? oo.value(QStringLiteral("action")).toString()
                    : oo.value(QStringLiteral("op")).toString();
                if (!checkOneOpAction(a, opIndex)) {
                    return false;
                }
            }
        }
        return true;
    }

    if (tClean == QLatin1String("manage_schedule")) {
        const QString act = !actionName.trimmed().isEmpty()
            ? actionName
            : args.value(QStringLiteral("action")).toString();
        bool valid = false;
        AiToolAccessPolicy::normalizeScheduleAction(act, &valid);
        if (!valid) {
            if (errOut) *errOut = QStringLiteral("Неизвестное действие записи расписания '%1'.").arg(act);
            return false;
        }
        return true;
    }

    if (tClean == QLatin1String("edit_word_document") || tClean == QLatin1String("review_word_document")) {
        const QString act = !actionName.trimmed().isEmpty()
            ? actionName
            : args.value(QStringLiteral("action")).toString();
        if (!act.trimmed().isEmpty()) {
            const QString low = act.trimmed().toLower();
            const QSet<QString> &allowed = (tClean == QLatin1String("edit_word_document"))
                ? allowedWordEditActions()
                : allowedWordReviewActions();
            if (!allowed.contains(low)) {
                if (errOut) *errOut = QStringLiteral("Несовместимое действие '%1' для инструмента '%2'.").arg(act, tClean);
                return false;
            }
        }
        return true;
    }

    // Any unrecognized op / unknown write action name explicitly provided
    if (!AiToolAccessPolicy::hasCoreDescriptor(tClean)) {
        if (errOut) *errOut = QStringLiteral("Несовместимый или неизвестный инструмент записи '%1'.").arg(tClean);
        return false;
    }
    if (!actionName.trimmed().isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("Неподдерживаемое действие записи '%1' для инструмента '%2'.")
                          .arg(actionName, tClean);
        }
        return false;
    }
    return true;
}

bool AiContractValidator::validateReferenceClientEnvelope(const QJsonObject &envelope, QString *errOut)
{
    if (!envelope.contains(QStringLiteral("ok")) || !envelope.value(QStringLiteral("ok")).isBool()) {
        if (errOut) *errOut = QStringLiteral("Отсутствует обязательный булевый флаг ok в ответе инструмента.");
        return false;
    }
    const bool ok = envelope.value(QStringLiteral("ok")).toBool();
    if (ok) {
        if (!envelope.contains(QStringLiteral("result"))) {
            if (errOut) *errOut = QStringLiteral("При ok=true отсутствует обязательное поле result.");
            return false;
        }
        return true;
    }
    if (!envelope.contains(QStringLiteral("error")) || envelope.value(QStringLiteral("error")).toString().trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("При ok=false отсутствует непустое описание ошибки error.");
        return false;
    }
    return true;
}

QString AiContractValidator::scrubHostIdentifiers(QString text)
{
    static const QRegularExpression winPathRe(QStringLiteral(R"([A-Za-z]:\\(?:Users|Temp|Work|[^\s"'<>|]+)[^\s"'<>|]*)"),
                                              QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression unixUsersRe(QStringLiteral(R"(/(?:Users|home)/[^\s"'<>|]+)"));
    static const QRegularExpression uncPathRe(QStringLiteral(R"(\\\\[A-Za-z0-9._-]+\\[^\s"'<>|]+)"));
    static const QRegularExpression driveForwardRe(QStringLiteral(R"([A-Za-z]:/(?:Users|Temp|[^\s"'<>|]+)[^\s"'<>|]*)"),
                                                   QRegularExpression::CaseInsensitiveOption);

    text.replace(uncPathRe, QStringLiteral("<redacted-unc>"));
    text.replace(winPathRe, QStringLiteral("<redacted-path>"));
    text.replace(driveForwardRe, QStringLiteral("<redacted-path>"));
    text.replace(unixUsersRe, QStringLiteral("<redacted-path>"));
    return text;
}

QJsonObject AiContractValidator::scrubAnonymizedVerifyReport(const QJsonObject &rawSummary)
{
    const QJsonObject rawVers = rawSummary.value(QStringLiteral("versions")).toObject();
    const QJsonObject anonVersions{
        {QStringLiteral("git_short"), rawVers.value(QStringLiteral("git_short")).toString()},
        {QStringLiteral("git_branch"), rawVers.value(QStringLiteral("git_branch")).toString()},
        {QStringLiteral("git_dirty"), rawVers.value(QStringLiteral("git_dirty")).toBool(false)},
        {QStringLiteral("os"), rawVers.value(QStringLiteral("os")).toString()},
        {QStringLiteral("msbuild"), rawVers.value(QStringLiteral("msbuild")).toString()},
        {QStringLiteral("cmake"), rawVers.value(QStringLiteral("cmake")).toString()},
        {QStringLiteral("qt_version"), rawVers.value(QStringLiteral("qt_version")).toString()}
    };

    QJsonArray anonSteps;
    for (const QJsonValue &sv : rawSummary.value(QStringLiteral("steps")).toArray()) {
        const QJsonObject so = sv.toObject();
        QJsonObject step{
            {QStringLiteral("name"), so.value(QStringLiteral("name")).toString()},
            {QStringLiteral("ok"), so.value(QStringLiteral("ok")).toBool(false)},
            {QStringLiteral("duration_sec"), so.value(QStringLiteral("duration_sec")).toDouble(0.0)},
            {QStringLiteral("passed"), so.value(QStringLiteral("passed")).toInt(0)},
            {QStringLiteral("failed"), so.value(QStringLiteral("failed")).toInt(0)},
            {QStringLiteral("skipped"), so.value(QStringLiteral("skipped")).toInt(0)},
            {QStringLiteral("blacklisted"), so.value(QStringLiteral("blacklisted")).toInt(0)}
        };
        const QString err = scrubHostIdentifiers(so.value(QStringLiteral("error")).toString());
        if (!err.isEmpty()) {
            step.insert(QStringLiteral("error"), err);
        }
        anonSteps.append(step);
    }

    QJsonArray anonExceptions;
    for (const QJsonValue &uv : rawSummary.value(QStringLiteral("unavailable_checks")).toArray()) {
        anonExceptions.append(scrubHostIdentifiers(uv.toString()));
    }
    QJsonArray anonErrors;
    for (const QJsonValue &ev : rawSummary.value(QStringLiteral("errors")).toArray()) {
        anonErrors.append(scrubHostIdentifiers(ev.toString()));
    }

    return QJsonObject{
        {QStringLiteral("schema_version"), 1},
        {QStringLiteral("anonymized"), true},
        {QStringLiteral("ok"), rawSummary.value(QStringLiteral("ok")).toBool(false)},
        {QStringLiteral("mode"), rawSummary.value(QStringLiteral("mode")).toString()},
        {QStringLiteral("duration_sec"), rawSummary.value(QStringLiteral("duration_sec")).toDouble(0.0)},
        {QStringLiteral("versions"), anonVersions},
        {QStringLiteral("totals"), rawSummary.value(QStringLiteral("totals")).toObject()},
        {QStringLiteral("steps"), anonSteps},
        {QStringLiteral("errors"), anonErrors},
        {QStringLiteral("exceptions"), anonExceptions}
    };
}
