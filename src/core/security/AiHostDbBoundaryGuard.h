#ifndef AIHOSTDBBOUNDARYGUARD_H
#define AIHOSTDBBOUNDARYGUARD_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>

enum class AiBoundedHostQueryOp {
    ReadProjectCard = 0,
    ListProjectDocuments,
    FetchDocumentRevision,
    VerifySourceHashes,
    ReadChangeRegisterSummary
};

struct AICORE_EXPORT AiHostDbBoundaryConfig {
    int allowedProjectId = 0;
    int maxRows = 200;
    int maxTimeoutMs = 3000;
    bool allowArbitrarySqlTool = false; // SEC06 default OFF
    bool readOnlyRole = true;
    QSet<int> allowedOperations; // AiBoundedHostQueryOp cast to int

    static AiHostDbBoundaryConfig makeDefaultForProject(int projectId);
};

struct AICORE_EXPORT AiBoundedHostQueryRequest {
    AiBoundedHostQueryOp operation = AiBoundedHostQueryOp::ReadProjectCard;
    int projectId = 0;
    QJsonObject parameters;
    int requestedLimit = 50;
    int requestedTimeoutMs = 1500;
    QString rawSqlAttempt; // Non-empty only if caller tries arbitrary SQL
};

struct AICORE_EXPORT AiBoundedHostQueryResult {
    bool ok = false;
    QString decisionCode;
    QString reason;
    QJsonArray rows;
    int effectiveMaxRows = 0;
    int effectiveTimeoutMs = 0;
    bool truncatedToRowCap = false;
    int elapsedMs = 0;

    QJsonObject toJson() const;
};

class AICORE_EXPORT IAiBoundedHostDbExecutor
{
public:
    virtual ~IAiBoundedHostDbExecutor() = default;
    virtual bool executeBoundedOp(AiBoundedHostQueryOp op,
                                  int projectId,
                                  const QJsonObject &parameters,
                                  int effectiveMaxRows,
                                  int effectiveTimeoutMs,
                                  QJsonArray &rowsOut,
                                  int &elapsedMsOut,
                                  QString *errOut) = 0;
};

/// SEC06 boundary guard enforcing bounded parameterized host/DB queries,
/// strict project/operation scoping, default-off arbitrary SQL, row/timeout caps,
/// and read-only role least privilege.
class AICORE_EXPORT AiHostDbBoundaryGuard
{
public:
    static QString operationToString(AiBoundedHostQueryOp op);

    static AiBoundedHostQueryResult inspectRawSqlAttempt(const QString &sql,
                                                         const AiHostDbBoundaryConfig &cfg);

    static AiBoundedHostQueryResult executeBoundedQuery(const AiBoundedHostQueryRequest &req,
                                                        const AiHostDbBoundaryConfig &cfg,
                                                        IAiBoundedHostDbExecutor *executor);

    /// Pre-integration verification checklist for the real host DB role and views.
    static QJsonArray realHostVerificationChecklist();
};

#endif // AIHOSTDBBOUNDARYGUARD_H
