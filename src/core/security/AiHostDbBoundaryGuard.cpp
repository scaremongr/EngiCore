#include "security/AiHostDbBoundaryGuard.h"

#include <QRegularExpression>
#include <algorithm>

namespace {

bool isUnsafeSqlText(const QString &sql)
{
    const QString upper = sql.trimmed().toUpper();
    if (upper.isEmpty() || upper.contains(QLatin1Char(';'))) {
        return true;
    }
    if (!upper.startsWith(QStringLiteral("SELECT "))) {
        return true;
    }
    static const QRegularExpression forbiddenRe(
        QStringLiteral("\\b(INSERT|UPDATE|DELETE|DROP|ALTER|CREATE|TRUNCATE|GRANT|REVOKE|COPY|CALL|DO|EXECUTE|ATTACH|PRAGMA|VACUUM|PG_READ_FILE|PG_LS_DIR)\\b"));
    return forbiddenRe.match(upper).hasMatch();
}

} // namespace

AiHostDbBoundaryConfig AiHostDbBoundaryConfig::makeDefaultForProject(int projectId)
{
    AiHostDbBoundaryConfig cfg;
    cfg.allowedProjectId = projectId;
    cfg.maxRows = 200;
    cfg.maxTimeoutMs = 3000;
    cfg.allowArbitrarySqlTool = false;
    cfg.readOnlyRole = true;
    cfg.allowedOperations = {
        static_cast<int>(AiBoundedHostQueryOp::ReadProjectCard),
        static_cast<int>(AiBoundedHostQueryOp::ListProjectDocuments),
        static_cast<int>(AiBoundedHostQueryOp::FetchDocumentRevision),
        static_cast<int>(AiBoundedHostQueryOp::VerifySourceHashes),
        static_cast<int>(AiBoundedHostQueryOp::ReadChangeRegisterSummary)
    };
    return cfg;
}

QJsonObject AiBoundedHostQueryResult::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), ok);
    obj.insert(QStringLiteral("decision_code"), decisionCode);
    obj.insert(QStringLiteral("reason"), reason);
    obj.insert(QStringLiteral("rows"), rows);
    obj.insert(QStringLiteral("effective_max_rows"), effectiveMaxRows);
    obj.insert(QStringLiteral("effective_timeout_ms"), effectiveTimeoutMs);
    obj.insert(QStringLiteral("truncated_to_row_cap"), truncatedToRowCap);
    obj.insert(QStringLiteral("elapsed_ms"), elapsedMs);
    return obj;
}

QString AiHostDbBoundaryGuard::operationToString(AiBoundedHostQueryOp op)
{
    switch (op) {
    case AiBoundedHostQueryOp::ReadProjectCard: return QStringLiteral("read_project_card");
    case AiBoundedHostQueryOp::ListProjectDocuments: return QStringLiteral("list_project_documents");
    case AiBoundedHostQueryOp::FetchDocumentRevision: return QStringLiteral("fetch_document_revision");
    case AiBoundedHostQueryOp::VerifySourceHashes: return QStringLiteral("verify_source_hashes");
    case AiBoundedHostQueryOp::ReadChangeRegisterSummary: return QStringLiteral("read_change_register_summary");
    }
    return QStringLiteral("unknown_op");
}

AiBoundedHostQueryResult AiHostDbBoundaryGuard::inspectRawSqlAttempt(const QString &sql,
                                                                     const AiHostDbBoundaryConfig &cfg)
{
    AiBoundedHostQueryResult res;
    if (!cfg.allowArbitrarySqlTool) {
        res.ok = false;
        res.decisionCode = QStringLiteral("arbitrary_sql_disabled_by_default");
        res.reason = QStringLiteral("Arbitrary SQL tool is disabled by default; use bounded parameterized host queries.");
        return res;
    }
    if (isUnsafeSqlText(sql)) {
        res.ok = false;
        res.decisionCode = QStringLiteral("forbidden_sql_statement");
        res.reason = QStringLiteral("SQL rejected: only single read-only SELECT statements without DDL/DML/catalog functions are permitted.");
        return res;
    }
    res.ok = true;
    res.decisionCode = QStringLiteral("read_only_sql_inspected");
    res.reason = QStringLiteral("Explicitly enabled read-only SQL passed syntax guard.");
    return res;
}

AiBoundedHostQueryResult AiHostDbBoundaryGuard::executeBoundedQuery(const AiBoundedHostQueryRequest &req,
                                                                    const AiHostDbBoundaryConfig &cfg,
                                                                    IAiBoundedHostDbExecutor *executor)
{
    AiBoundedHostQueryResult res;

    if (!req.rawSqlAttempt.trimmed().isEmpty()) {
        return inspectRawSqlAttempt(req.rawSqlAttempt, cfg);
    }

    if (!cfg.readOnlyRole) {
        res.decisionCode = QStringLiteral("least_privilege_read_only_required");
        res.reason = QStringLiteral("Host DB boundary requires read-only least-privilege role.");
        return res;
    }

    if (!cfg.allowedOperations.contains(static_cast<int>(req.operation))) {
        res.decisionCode = QStringLiteral("operation_outside_host_contract");
        res.reason = QStringLiteral("Requested operation '%1' is outside bounded host query contract.")
                         .arg(operationToString(req.operation));
        return res;
    }

    if (cfg.allowedProjectId <= 0 || req.projectId <= 0 || req.projectId != cfg.allowedProjectId) {
        res.decisionCode = QStringLiteral("cross_project_query_blocked");
        res.reason = QStringLiteral("Host DB query denied: project %1 is outside active boundary (%2).")
                         .arg(req.projectId)
                         .arg(cfg.allowedProjectId);
        return res;
    }

    if (!executor) {
        res.decisionCode = QStringLiteral("host_executor_unavailable");
        res.reason = QStringLiteral("Bounded host DB executor is null.");
        return res;
    }

    const int safeMaxRows = std::clamp(req.requestedLimit > 0 ? req.requestedLimit : cfg.maxRows, 1, qMax(1, cfg.maxRows));
    const int safeTimeoutMs = std::clamp(req.requestedTimeoutMs > 0 ? req.requestedTimeoutMs : cfg.maxTimeoutMs, 1, qMax(1, cfg.maxTimeoutMs));
    res.effectiveMaxRows = safeMaxRows;
    res.effectiveTimeoutMs = safeTimeoutMs;

    QJsonArray rawRows;
    int elapsedMs = 0;
    QString err;
    if (!executor->executeBoundedOp(req.operation, req.projectId, req.parameters, safeMaxRows, safeTimeoutMs, rawRows, elapsedMs, &err)) {
        res.elapsedMs = elapsedMs;
        res.decisionCode = (elapsedMs > safeTimeoutMs)
            ? QStringLiteral("query_timeout_exceeded")
            : QStringLiteral("host_query_failed");
        res.reason = err.isEmpty() ? QStringLiteral("Host query execution failed.") : err;
        return res;
    }
    res.elapsedMs = elapsedMs;
    if (elapsedMs > safeTimeoutMs) {
        res.decisionCode = QStringLiteral("query_timeout_exceeded");
        res.reason = QStringLiteral("Host query elapsed time (%1 ms) exceeded cap (%2 ms).")
                         .arg(elapsedMs)
                         .arg(safeTimeoutMs);
        return res;
    }

    // Filter out any accidental foreign-project rows returned by an untrusted/buggy mock host
    QJsonArray verifiedRows;
    for (const QJsonValue &v : rawRows) {
        const QJsonObject row = v.toObject();
        const int rowPid = row.value(QStringLiteral("project_id")).toInt(req.projectId);
        if (rowPid != req.projectId) {
            res.decisionCode = QStringLiteral("cross_project_result_rejected");
            res.reason = QStringLiteral("Host returned row belonging to foreign project %1.").arg(rowPid);
            return res;
        }
        if (verifiedRows.size() >= safeMaxRows) {
            res.truncatedToRowCap = true;
            break;
        }
        verifiedRows.append(row);
    }

    res.ok = true;
    res.rows = verifiedRows;
    res.decisionCode = QStringLiteral("bounded_query_succeeded");
    res.reason = QStringLiteral("Parameterized bounded query succeeded within project, row, and timeout limits.");
    return res;
}

QJsonArray AiHostDbBoundaryGuard::realHostVerificationChecklist()
{
    QJsonArray arr;
    arr.append(QJsonObject{
        {QStringLiteral("id"), QStringLiteral("ro_db_role")},
        {QStringLiteral("check"), QStringLiteral("Verify host connection uses a read-only PostgreSQL role without INSERT/UPDATE/DELETE/DDL grants.")},
        {QStringLiteral("required_before_integration"), true}
    });
    arr.append(QJsonObject{
        {QStringLiteral("id"), QStringLiteral("server_statement_timeout")},
        {QStringLiteral("check"), QStringLiteral("Verify server-side statement_timeout <= 3000 ms is enforced at DB role/session level.")},
        {QStringLiteral("required_before_integration"), true}
    });
    arr.append(QJsonObject{
        {QStringLiteral("id"), QStringLiteral("project_scoped_views")},
        {QStringLiteral("check"), QStringLiteral("Verify host parameterized queries filter every row by active project_id with LIMIT <= maxRows.")},
        {QStringLiteral("required_before_integration"), true}
    });
    arr.append(QJsonObject{
        {QStringLiteral("id"), QStringLiteral("raw_sql_disabled")},
        {QStringLiteral("check"), QStringLiteral("Verify arbitrary SQL tool remains disabled in standard model profiles.")},
        {QStringLiteral("required_before_integration"), true}
    });
    return arr;
}
