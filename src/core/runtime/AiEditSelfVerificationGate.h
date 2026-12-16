#ifndef AIEDITSELFVERIFICATIONGATE_H
#define AIEDITSELFVERIFICATIONGATE_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

/// Specification for mandatory domain verification of an edit before proposing it to the user (AG10).
struct AICORE_EXPORT AiEditVerificationSpec {
    QString domain; // "docx" | "dwg"
    QString beforeFilePath;
    QString afterFilePath;
    bool expectedSha256Changed = true;
    int reportedChangeCount = 1;
    QStringList expectedTextFragments;
    QStringList expectedLayersOrHandles;
    bool domainCheckIncomplete = false;
};

/// Result of post-edit verification; non-passing results prevent the agent from claiming success (AG10).
struct AICORE_EXPORT AiEditVerificationOutcome {
    bool passed = false;
    QString status = QStringLiteral("rejected_corrupt_output"); // "verified" | "rejected_zero_effect" | "rejected_invalid_address" | "rejected_corrupt_output" | "clarification_required"
    QStringList verifiedChecks;
    QStringList failedChecks;
    QString clarificationPrompt;
    QString beforeSha256;
    QString afterSha256;

    QJsonObject toJson() const;
};

/// Mandatory post-edit verification gate enforcing real SHA-256 and domain inspection
/// checks on DOCX and DWG outputs before completion can be reported (AG10).
class AICORE_EXPORT AiEditSelfVerificationGate
{
public:
    static AiEditVerificationOutcome verifyEdit(const AiEditVerificationSpec &spec);
    static QString computeFileSha256Hex(const QString &filePath);
};

#endif // AIEDITSELFVERIFICATIONGATE_H
