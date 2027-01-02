#ifndef AIPROJECTTWINSYNC_H
#define AIPROJECTTWINSYNC_H

#include "AiCore_global.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiTwinDomainPack.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiAxisDelta
{
    QString axis; // e.g. "y:Б" or "x:2"
    double fromMm = 0.0;
    double toMm = 0.0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiLevelDelta
{
    QString id;
    double fromElevationMm = 0.0;
    double toElevationMm = 0.0;
    double fromClearHeightMm = 0.0;
    double toClearHeightMm = 0.0;
    QString changeKind; // "added" | "removed" | "modified"

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiStaleArtifactEntry
{
    QString logicalId;
    QString path;
    QString kind;
    QString reason;
    QStringList triggeredBy;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiTwinDiffReport
{
    bool ok = false;
    QString error;
    bool hasChanges = false;
    QString oldIrSha256;
    QString newIrSha256;
    QList<AiAxisDelta> axesChanged;
    QList<AiLevelDelta> levelsChanged;
    QStringList elementsAdded;
    QStringList elementsRemoved;
    QStringList elementsModified;
    QList<AiDerivedDelta> derivedDeltas;
    QStringList staleArtifacts;
    QList<AiStaleArtifactEntry> staleArtifactDetails;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiArtifactSyncStatus
{
    QString logicalId;
    QString path;
    QString kind;
    QString state; // "up_to_date" | "missing" | "stale_ir" | "modified_externally" | "stale_dependency"
    bool existsOnDisk = false;
    qint64 fileSizeBytes = 0;
    QString actualFileSha256;
    QString recordedFileSha256;
    QString recordedSourceIrSha256;
    QString currentIrSha256;
    QString reason;
    QStringList staleDependencies;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiProjectSyncReport
{
    bool ok = false;
    QString error;
    bool inSync = false;
    QString twinPath;
    QString projectRootDir;
    QString currentIrSha256;
    int totalArtifacts = 0;
    int upToDateCount = 0;
    int staleCount = 0;
    int missingCount = 0;
    QStringList staleArtifacts;
    QStringList missingArtifacts;
    QList<AiArtifactSyncStatus> artifacts;
    int sheetOverridesCount = 0;
    QStringList orphanedOverrides;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiCascadeStep
{
    int order = 0;
    QString logicalId;
    QString path;
    QString kind;
    QString action;
    bool preservesUserLayers = false;
    bool appliesSheetOverrides = false;
    QString reason;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiCascadePlan
{
    bool ok = false;
    bool requiresUserApproval = true;
    QString irSha256;
    QString projectRootDir;
    QList<AiCascadeStep> steps;
    QString summary;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiSheetAnnotationOverride
{
    QString semanticId; // e.g. "dim:axis:1-2", "tag:room:103", "callout:stair:1"
    QString layout;
    double offsetDxMm = 0.0;
    double offsetDyMm = 0.0;
    bool hasLabelOverride = false;
    QString labelOverride;
    bool hidden = false;
    QString note;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiSheetAnnotationOverride &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiSheetOverrides
{
    static constexpr int kSupportedSchemaVersion = 1;

    int schemaVersion = kSupportedSchemaVersion;
    QString projectCode;
    QList<AiSheetAnnotationOverride> overrides;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiSheetOverrides &out, QString *errOut = nullptr);
    static bool loadFromFile(const QString &filePath, AiSheetOverrides &out, QString *errOut = nullptr);
    bool saveToFile(const QString &filePath, QString *errOut = nullptr) const;

    void upsertOverride(const AiSheetAnnotationOverride &item);
    const AiSheetAnnotationOverride *findOverride(const QString &semanticId, const QString &layout) const;
    QStringList findOrphanedSemanticIds(const AiBuildingIr &ir) const;
};

struct AICORE_EXPORT AiProjectDigest
{
    QString markdown;
    QString irSha256;
    int estimatedTokens = 0;
    bool truncated = false;

    QJsonObject toJson() const;
};

struct AiRunContext;

struct AICORE_EXPORT AiCascadeStepExecution
{
    int order = 0;
    QString logicalId;
    QString path;
    QString resolvedPath;
    QString kind;
    QString action;
    QString status; // "planned", "staged", "applied", "skipped", "failed"
    bool preservesUserLayers = false;
    bool irMergeApplied = false;
    int removedIrEntities = 0;
    int preservedUserEntities = 0;
    QStringList preservedUserLayers;
    QString stagingPath;
    QString journalPath;
    QString transactionId;
    QString artifactSha256;
    QString error;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiCascadeExecutionOptions
{
    QString projectRootDir;
    QString overridesPath;
    QStringList filterLogicalIds;
    bool dryRun = false;
    bool stageOnly = false;
    bool applyChanges = false;
    QString approver = QStringLiteral("engineer");
    QString approvalPurpose = QStringLiteral("SYNC03 cascade propagation");
    QString tempDir;
    QString journalDir;
    bool renderPreviews = false;
};

struct AICORE_EXPORT AiCascadeExecutionReport
{
    bool ok = false;
    QString error;
    QString mode; // "dry_run", "staged", "applied"
    QString twinPath;
    QString projectRootDir;
    QString irSha256;
    bool twinUpdated = false;
    AiCascadePlan plan;
    QList<AiCascadeStepExecution> steps;
    int appliedCount = 0;
    int stagedCount = 0;
    int skippedCount = 0;
    int failedCount = 0;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiTwinPatchOp
{
    QString op;      // "upsert_by_id" | "remove_by_id" | "set_field" | "remove_field" | "claim_scope" | "freeze_scope" | "unfreeze_scope"
    QString section; // e.g. "nodes", "parameters", "domain_data.walls", "domain_data.mep.segments", "project"
    QString id;
    QString key;
    QJsonValue value;
    QString target;
    QString scope;

    static bool fromJson(const QJsonObject &obj, AiTwinPatchOp &out, QString *errOut = nullptr);
};

struct AICORE_EXPORT AiTwinPatchRequest
{
    QString filePath;
    QString baseIrSha256;
    QString ownerScope;
    QList<AiTwinPatchOp> ops;
    bool validateAfter = true;
    bool failOnValidationErrors = true;
};

struct AICORE_EXPORT AiTwinPatchReport
{
    bool ok = false;
    QString errorCode;
    QString error;
    QString filePath;
    QString ownerScope;
    QString baseIrSha256;
    QString currentIrSha256;
    QString newIrSha256;
    int revision = 0;
    int appliedOpsCount = 0;
    QStringList changedSections;
    QString journalPath;
    QString hint;
    QJsonObject validation;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiProjectTwinSync
{
public:
    static AiTwinDiffReport diffProjectTwin(const AiBuildingIr &oldIr, const AiBuildingIr &newIr);

    static QString computeFileSha256(const QString &filePath, QString *errOut = nullptr);
    static QString inferProjectRootDir(const QString &twinFilePath,
                                       const AiBuildingIr &ir,
                                       const QString &explicitRootDir = QString());
    static QString findProjectTwinInFolder(const QString &folderPath, bool allowExampleFallback = false);
    /// False with a reason when writing the model to filePath would destroy something else: a file that is not a model,
    /// a model this version cannot read, a model of another project or (extracted) one that was not made by extraction.
    static bool mayWriteTwinTo(const QString &filePath, const AiBuildingIr &ir, bool replaceExisting,
                               QString *errOut = nullptr, bool extracted = false);

    static AiTwinPatchReport applyTwinPatch(const AiTwinPatchRequest &request);
    static QString patchJournalPathForTwin(const QString &twinFilePath);

    static QJsonObject exportInterfaceRequestsJson(const AiBuildingIr &ir);
    static QString exportInterfaceRequestsMarkdown(const AiBuildingIr &ir);

    static AiProjectSyncReport checkProjectSync(const AiBuildingIr &ir,
                                                const QString &projectRootDir,
                                                const AiSheetOverrides *overrides = nullptr);
    static AiProjectSyncReport checkProjectSyncFromFile(const QString &twinFilePath,
                                                        const QString &explicitRootDir = QString(),
                                                        const QString &explicitOverridesPath = QString());

    static bool stampArtifactSynced(AiBuildingIr &ir,
                                    const QString &logicalId,
                                    const QString &projectRootDir,
                                    QString *errOut = nullptr);

    static bool isIrManagedLayer(const QString &layerName);
    static AiCascadePlan buildCascadePlan(const AiBuildingIr &ir,
                                          const AiProjectSyncReport &syncReport,
                                          const AiSheetOverrides *overrides = nullptr);

    static AiCascadeExecutionReport propagateProjectChanges(
        const QString &twinFilePath,
        const AiRunContext &runCtx,
        const AiCascadeExecutionOptions &opts = AiCascadeExecutionOptions());

    static AiProjectDigest generateProjectDigest(const AiBuildingIr &ir,
                                                 const AiProjectSyncReport *syncReport = nullptr,
                                                 int maxTokens = 1800);
};

#endif // AIPROJECTTWINSYNC_H
