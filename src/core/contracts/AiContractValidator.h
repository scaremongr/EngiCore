#ifndef AICONTRACTVALIDATOR_H
#define AICONTRACTVALIDATOR_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

/// Runtime protocol/capability negotiation result between AiCore C++ and external tools (e.g. AiDwgCore.exe) (F05).
struct AICORE_EXPORT AiProcessProtocolNegotiation {
    QString protocolVersion = QStringLiteral("0.0");
    int schemaVersion = 0;
    bool isLegacyV0 = true;
    QStringList supportedReadOps;
    QStringList supportedWriteOps;
    QStringList supportedModifyActions;
    QStringList capabilities;

    static const QStringList &legacyV0SupportedOps();
    static AiProcessProtocolNegotiation negotiateFromCapabilitiesJson(const QJsonObject &resp);

    bool isOperationSupported(const QString &op, QString *reasonOut = nullptr) const;
    QJsonObject toJson() const;
};

/// Cross-boundary contract compatibility validator & telemetry sanitizer (F05).
class AICORE_EXPORT AiContractValidator
{
public:
    /// Validates OperationResult v1 JSON: unknown optional fields pass; missing mandatory fields or contradictory invariants fail.
    static bool validateOperationResultJson(const QJsonObject &obj, QString *errOut = nullptr);

    /// Validates DocumentLocator v1 JSON: unknown optional fields pass; missing mandatory fields fail.
    static bool validateDocumentLocatorJson(const QJsonObject &obj, QString *errOut = nullptr);

    /// Validates DWG inspect JSON (B01/F05): unknown optional fields pass; missing `blocks` or unknown `schema_version` fails.
    static bool validateDwgInspectJson(const QJsonObject &obj, QString *errOut = nullptr);

    /// Validates a write action BEFORE executing any mutation or creating artifacts.
    /// Sets errOut and returns false on incompatible/unknown write actions.
    static bool validateWriteActionRequest(const QString &toolName,
                                           const QString &actionName,
                                           const QJsonObject &args,
                                           QString *errOut = nullptr);

    /// Validates reference-client `{ok, result}` / `{ok, error}` tool envelopes (including custom IAiToolProvider overrides).
    static bool validateReferenceClientEnvelope(const QJsonObject &envelope, QString *errOut = nullptr);

    /// Sanitizes absolute host/user paths and usernames from verification summary JSON while preserving metrics & exceptions.
    static QString scrubHostIdentifiers(QString text);
    static QJsonObject scrubAnonymizedVerifyReport(const QJsonObject &rawSummary);
};

#endif // AICONTRACTVALIDATOR_H
