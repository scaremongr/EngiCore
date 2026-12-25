#ifndef AIWORKSPACEOVERLAY_H
#define AIWORKSPACEOVERLAY_H

#include "AiCore_global.h"
#include "AiToolAccessPolicy.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

class AiAgentService;

enum class AiWorkspaceOverlayMode {
    PlanStaging = 0,
    Autonomous = 1
};

/// Tracks a single virtualized workspace file draft living in the staging sandbox.
struct AICORE_EXPORT AiWorkspaceDraftEntry {
    QString logicalTargetPath;
    QString sandboxDraftPath;
    QString initialSourceToolName;
    QString sourceToolName;
    QStringList toolHistory;
    QString sha256;
    qint64 sizeBytes = 0;
    int revision = 0;
    int sequenceOrder = 0;
    bool existedOnDiskBefore = false;
    QString originalDiskSha256;
    qint64 originalDiskSizeBytes = 0;
};

/// Tracks a committed write (either from Autonomous execution or applied PlanStaging commit)
/// so it can be cleanly rolled back byte-for-byte.
struct AICORE_EXPORT AiWorkspaceBackupEntry {
    QString logicalTargetPath;
    QString backupPath;
    bool existedBefore = false;
    QString originalSha256;
    QString updatedSha256;
    QString sourceToolName;
};

/// Describes how tool arguments were mapped onto the overlay for a single execution.
struct AICORE_EXPORT AiWorkspaceRewritePlan {
    QString toolName;
    bool isWriteTool = false;
    bool virtualizedDirectoryScan = false;
    QJsonObject rewrittenArgs;
    QHash<QString, QPair<QString, QString>> outputFieldToLogicalAndSandbox;
    QString primaryLogicalTarget;
    QString primarySandboxCandidate;
    bool preWriteTargetExisted = false;
    QString preWriteTargetSha256;
};

/// Format-, OS-, and domain-agnostic virtual workspace layer supporting both:
/// - PlanStaging: transparently maps logical paths inside attached workspace folders onto
///   sandboxed drafts for chained build -> inspect -> modify -> audit -> publish workflows
///   without modifying real disk files until approved.
/// - Autonomous: resolves relative workspace paths and enables safe transactional in-place
///   updates (temp candidate -> verify -> backup -> atomic swap) with full rollback history.
class AICORE_EXPORT AiWorkspaceOverlay
{
public:
    AiWorkspaceOverlay() = default;

    void configure(AiWorkspaceOverlayMode mode,
                   const QStringList &workspaceRoots,
                   const QString &sandboxRoot = QString());

    AiWorkspaceOverlayMode mode() const { return mMode; }
    QStringList workspaceRoots() const { return mWorkspaceRoots; }
    QString sandboxRoot() const { return mSandboxRoot; }

    /// Canonicalizes `rawPath` (relative to the first workspace root when relative)
    /// and verifies it stays strictly inside `workspaceRoots`.
    bool resolveLogicalPathInsideWorkspace(const QString &rawPath,
                                           QString *canonicalTargetOut,
                                           QString *errOut = nullptr) const;

    /// Returns the sandbox draft path if `rawPath` has an active draft in PlanStaging;
    /// otherwise returns the existing resolved disk path (or empty string if none).
    QString resolveForRead(const QString &rawPath) const;

    bool hasDraft(const QString &logicalPath) const;
    AiWorkspaceDraftEntry draftFor(const QString &logicalPath) const;
    QList<AiWorkspaceDraftEntry> allDrafts() const;
    /// S2-02: returns deterministically ordered, deduplicated final staged changes (1 entry per unique logical target).
    QList<AiWorkspaceDraftEntry> consolidatedStagedChanges(bool includeNoOpUnchanged = false) const;
    bool isLocalFileWriteTool(const QString &toolName, const QJsonObject &args) const;
    QList<AiWorkspaceBackupEntry> backupHistory() const { return mBackupHistory; }

    void registerDraft(const QString &logicalTargetPath,
                       const QString &sandboxDraftPath,
                       const QString &sourceToolName = QString());
    void discardTarget(const QString &logicalTargetPath);
    void discardAll();

    /// Merges disk entries under `dirPath` with active overlay drafts (drafts shadow disk files).
    QStringList listVirtualFilesInDir(const QString &dirPath,
                                      const QStringList &extensions = QStringList(),
                                      bool recursive = false) const;

    /// Lightweight read-path & virtual-folder rewriter for PlanStaging UI/read paths.
    bool rewriteReadArgs(const QString &toolName, QJsonObject &args) const;

    /// Full read+write path rewriting for a single tool invocation.
    bool rewriteArgsForExecution(const QString &toolName,
                                 const QJsonObject &rawArgs,
                                 bool isWriteTool,
                                 AiWorkspaceRewritePlan &planOut,
                                 QString *errOut = nullptr) const;

    /// Finalizes overlay draft registration (PlanStaging) or backup tracking (Autonomous).
    void finalizeToolResult(const AiWorkspaceRewritePlan &plan, QJsonObject &toolResult);

    /// Unified end-to-end execution through `service` with overlay rewriting, boundary setup,
    /// and draft/backup bookkeeping.
    QJsonObject executeTool(AiAgentService &service,
                            const QString &toolName,
                            const QJsonObject &rawArgs,
                            const AiToolExecutionContext &baseCtx);

    /// Commits staged draft(s) atomically to their logical disk locations (creating rollback backups).
    bool applyTargetToDisk(const QString &logicalTargetPath, QString *errOut = nullptr);
    bool applyAllToDisk(QString *errOut = nullptr);

    /// Reverts recorded commits/in-place updates in reverse chronological order.
    bool rollbackApplied(QString *errOut = nullptr);

    static QString computeFileSha256Hex(const QString &filePath, qint64 *sizeOut = nullptr);

private:
    QString normalizeKey(const QString &canonicalPath) const;
    QString allocateSandboxCandidate(const QString &logicalTargetPath, const QString &opTag) const;
    QString backupDirectory() const;
    bool isWriteToolByPolicy(const QString &toolName, const QJsonObject &args) const;

    AiWorkspaceOverlayMode mMode = AiWorkspaceOverlayMode::PlanStaging;
    QStringList mWorkspaceRoots;
    QString mSandboxRoot;
    QHash<QString, AiWorkspaceDraftEntry> mDrafts;
    QList<AiWorkspaceBackupEntry> mBackupHistory;
    int mNextDraftSeq = 1;
};

#endif // AIWORKSPACEOVERLAY_H
