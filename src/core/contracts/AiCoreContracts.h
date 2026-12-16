#ifndef AICORECONTRACTS_H
#define AICORECONTRACTS_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QRectF>
#include <QString>
#include <QStringList>

#include <optional>

struct AiPackageDocumentEntry;
struct AiHostSourceGuard;
struct AiChangeRegisterResult;

/// Canonical version-bound document reference (F02).
/// Unifies AiPackageDocumentEntry (B04) and AiHostSourceGuard (C01).
struct AICORE_EXPORT AiDocumentRef {
    QString logicalId;
    QString sourceKind = QStringLiteral("local_file"); // "local_file" | "host_document"
    QString revision;
    QString sha256;
    QString format;
    QString displayPath;
    int hostDocId = 0;

    QString versionKey() const;
    bool matchesVersion(const AiDocumentRef &other, QString *mismatchReasonOut = nullptr) const;
    QJsonObject toJson() const;

    static AiDocumentRef fromPackageEntry(const AiPackageDocumentEntry &entry);
    static AiDocumentRef fromHostGuard(const AiHostSourceGuard &guard);
    static bool fromJson(const QJsonObject &obj, AiDocumentRef &out, QString *errOut = nullptr);
};

/// Canonical version-bound address inside a specific document revision (F02).
/// Version mismatch (revision or SHA-256) invalidates the locator.
struct AICORE_EXPORT AiDocumentLocator {
    enum class Kind {
        DwgEntity = 0,
        WordRange,
        ExcelCell,
        IfcEntity,
        PdfRegion
    };

    Kind kind = Kind::DwgEntity;
    AiDocumentRef documentRef;

    // DWG
    QString space;
    QString layout;
    QString insertPath;
    QString handle;

    // Word
    QString partPath;
    QString blockId;
    QString rangeSpec;

    // Excel
    QString sheetId;
    QString sheetName;
    QString cellAddress;

    // IFC
    QString ifcGlobalId;
    QString ifcModelId;

    // PDF
    int pageNumber = 0;
    QRectF normalizedRect;
    QString coordSystem = QStringLiteral("normalized_top_left");

    // Optional element checksum within the revision
    QString checksum;

    bool validateAgainst(const AiDocumentRef &currentDoc, QString *reasonOut = nullptr) const;
    QJsonObject toJson() const;

    static QString kindToString(Kind k);
    static bool kindFromString(const QString &str, Kind &out);
    static bool fromJson(const QJsonObject &obj, AiDocumentLocator &out, QString *errOut = nullptr);
};

/// Completeness state for an individual analytical/comparison domain.
enum class AiCoverageState {
    Complete = 0,
    Partial,
    Failed,
    NotApplicable
};

/// Per-area coverage record inside AiOperationResult.
/// Invariant: NotApplicable MUST carry a non-empty `reason`.
struct AICORE_EXPORT AiCoverageEntry {
    QString area;
    AiCoverageState state = AiCoverageState::Complete;
    int processed = -1;
    int expected = -1;
    QString reason;
    QString scope;

    QJsonObject toJson() const;
    static QString stateToString(AiCoverageState s);
    static bool stateFromString(const QString &str, AiCoverageState &out);
    static bool fromJson(const QString &areaName, const QJsonObject &obj, AiCoverageEntry &out, QString *errOut = nullptr);
};

/// Unified internal operation result with per-area coverage guarantees (F02).
struct AICORE_EXPORT AiOperationResult {
    QString schemaVersion = QStringLiteral("1.0");
    QString runId;
    QString execution = QStringLiteral("completed"); // "completed" | "failed" | "cancelled"
    QMap<QString, AiCoverageEntry> coverage;
    QStringList requiredAreas;
    QList<AiDocumentRef> documentRefs;
    QList<AiDocumentLocator> locators;
    QJsonArray findings;
    QJsonArray artifacts;
    QStringList limitations;
    bool outputTruncated = false;
    bool inputTruncated = false;
    QString comparisonScope;
    QString engineVersion;
    std::optional<bool> identical;
    QJsonObject legacyPayload;
    QString error;

    bool isCompleteForRequiredAreas(QStringList *reasonsOut = nullptr) const;
    bool validateInvariants(QString *errOut = nullptr) const;
    QJsonObject coverageSummaryJson() const;
    QJsonObject toJson() const;

    static bool fromJson(const QJsonObject &obj, AiOperationResult &out, QString *errOut = nullptr);
};

/// Single translation layer between legacy A03/B01/B05 tool responses and F02 AiOperationResult.
class AICORE_EXPORT AiLegacyContractAdapter
{
public:
    static bool fromLegacyComparisonResponse(const QJsonObject &legacyResp,
                                             const QString &runId,
                                             AiOperationResult &out,
                                             QString *contractErrOut = nullptr);

    static bool fromLegacyDwgInspectResponse(const QJsonObject &legacyResp,
                                             const QString &runId,
                                             AiOperationResult &out,
                                             QString *contractErrOut = nullptr);

    static QJsonObject toLegacyToolEnvelope(const AiOperationResult &opRes,
                                            QString *contractErrOut = nullptr);

    static AiOperationResult fromChangeRegisterResult(const AiChangeRegisterResult &regRes,
                                                      const QString &runId);
};

#endif // AICORECONTRACTS_H
