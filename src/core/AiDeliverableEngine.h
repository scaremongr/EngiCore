#ifndef AIDELIVERABLEENGINE_H
#define AIDELIVERABLEENGINE_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>

struct AiAuditedQuantities;

/// Engineering deliverable assembly & GIP cross-document norm-control engine (pure C++/Qt):
///  - generateIulDocx: generates a GOST 2.051 / Order 783/pr Information Certification Sheet (ИУЛ)
///    in Word (.docx) + optional PDF with real MD5 & IEEE CRC32 checksums, exact byte sizes,
///    last-modified timestamps, and sign-off table.
///  - assembleExpertiseBooklet: turnkey MGE/GGE volume assembly pipeline — converts Word/Excel/DWG/scans
///    to PDF, checks Order 783/pr compliance (80 MB cap, formats A4-A1, blank pages, text layer),
///    merges the PDF booklet, builds the ИУЛ, and outputs a Green/Yellow/Red readiness traffic light.
///  - auditCrossDocumentConsistency: cross-checks DWG drawings <-> Excel/Word specifications <->
///    explanatory notes <-> expected project metadata (cipher, stage, object, equipment counts,
///    outdated GOST/SP, Excel formula errors, DWG errors) and optionally exports a GIP remarks report.
class AICORE_EXPORT AiDeliverableEngine
{
public:
    static QJsonObject computeFileChecksums(const QString &filePath);
    static QJsonObject generateIulDocx(const QJsonObject &args);
    static QJsonObject assembleExpertiseBooklet(const QJsonObject &args);
    static QJsonObject auditCrossDocumentConsistency(const QJsonObject &args);
    /// The same audit; also hands out the rows it has read, for the comparison of two revisions.
    static QJsonObject auditCrossDocumentConsistency(const QJsonObject &args, AiAuditedQuantities *rowsOut);
    static QJsonObject validateDwgInspectPayloadForAudit(const QJsonObject &inspectResult);

private:
    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);
};

#endif // AIDELIVERABLEENGINE_H
