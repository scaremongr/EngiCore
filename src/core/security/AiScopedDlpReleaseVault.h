#ifndef AISCOPEDDLPRELEASEVAULT_H
#define AISCOPEDDLPRELEASEVAULT_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

enum class AiDlpConsumptionContext {
    ModelPrompt = 0,
    ScriptExecution,
    ErrorMessage,
    DiagnosticLog,
    ControlledLocalRelease
};

struct AICORE_EXPORT AiScopedVaultBinding {
    QString projectId;
    QString sessionId;
    qint64 issuedAtUtcMs = 0;
    qint64 ttlMs = 3600LL * 1000LL;
};

struct AICORE_EXPORT AiScopedSubstitutionEntry {
    QString opaqueRef;
    QString category;
    QString originalValue;
    QString projectId;
    QString sessionId;
    qint64 expiresAtUtcMs = 0;
};

struct AICORE_EXPORT AiScopedReleaseRequest {
    QString projectId;
    QString sessionId;
    QString draftId;
    QString targetPath;
    QString workingText;
    bool userConfirmedRelease = false;
    qint64 nowUtcMs = 0;
};

struct AICORE_EXPORT AiScopedReleaseResult {
    bool ok = false;
    QString decisionCode;
    QString reason;
    QString releasedContent;
    QByteArray finalReleaseSha256;
    QByteArray workingSha256;
    int substitutedCount = 0;
    QStringList rejectedRefs;

    QJsonObject toJson() const;
};

/// Three-stage project/session-scoped DLP vault (SEC03):
///   1) Original sensitive values stay isolated inside the vault.
///   2) Working replacements use project+session+TTL-bound opaque refs covering URLs, paths,
///      and nested JSON/XML/CSV structures; models/scripts/errors/logs never receive originals.
///   3) Controlled local export/release substitutes approved refs only when project+session+TTL
///      match and confirmation is present, returning the final release SHA-256 hash.
class AICORE_EXPORT AiScopedDlpReleaseVault
{
public:
    explicit AiScopedDlpReleaseVault(const AiScopedVaultBinding &binding = {});

    void setBinding(const AiScopedVaultBinding &binding);
    AiScopedVaultBinding binding() const { return mBinding; }

    /// Registers an explicit sensitive literal under a given category and returns its opaque ref.
    QString registerSensitiveValue(const QString &category,
                                   const QString &originalValue,
                                   qint64 nowUtcMs = 0);

    /// Redacts sensitive literals, URL credentials/query tokens, local/UNC/POSIX file paths,
    /// and known PII/secret patterns in free text into opaque scoped references.
    QString sanitizeText(const QString &rawText, qint64 nowUtcMs = 0);

    /// Structured redaction preserving container structure for nested JSON, XML, or CSV.
    QString sanitizeStructuredContent(const QString &formatHint,
                                      const QString &rawContent,
                                      qint64 nowUtcMs = 0);

    /// Scrubs text destined for ModelPrompt, ScriptExecution, ErrorMessage, or DiagnosticLog
    /// so neither newly detected secrets nor registered vault originals ever leak.
    QString redactForContext(AiDlpConsumptionContext context,
                             const QString &rawText,
                             qint64 nowUtcMs = 0);

    /// Controlled local release: validates project, session, TTL, opaque-ref ownership,
    /// and explicit confirmation before restoring original values and computing final SHA-256.
    AiScopedReleaseResult controlledRelease(const AiScopedReleaseRequest &req) const;

    /// Returns true if any registered original value appears in the inspected payload.
    bool containsAnyOriginal(const QString &text) const;

    int entryCount() const { return mEntriesByRef.size(); }
    QList<AiScopedSubstitutionEntry> entries() const { return mEntriesByRef.values(); }

private:
    QString shortTag(const QString &input) const;
    QString allocOpaqueRef(const QString &category, const QString &originalValue, qint64 nowUtcMs);
    QJsonValue sanitizeJsonValue(const QJsonValue &val, const QString &keyHint, qint64 nowUtcMs);
    bool isRefValidFor(const QString &ref, const QString &projectId, const QString &sessionId, qint64 nowUtcMs) const;

    AiScopedVaultBinding mBinding;
    int mCounter = 0;
    QHash<QString, AiScopedSubstitutionEntry> mEntriesByRef;
    QHash<QString, QString> mRefByOriginal;
};

#endif // AISCOPEDDLPRELEASEVAULT_H
