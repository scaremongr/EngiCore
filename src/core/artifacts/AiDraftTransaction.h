#ifndef AIDRAFTTRANSACTION_H
#define AIDRAFTTRANSACTION_H

#include "AiCore_global.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostRevisionCoordinator.h"
#include "contracts/AiCoreContracts.h"
#include "runtime/AiRunContext.h"

#include <QFileInfo>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QLockFile>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

class IAiHostBridge;

enum class AiTransactionState {
    Preparing = 0,
    Staged,
    Reviewed,
    Approved,
    SubmittedToHost,
    Published,
    Aborted,
    UnknownOutcome
};

/// Immutable reference to a staged output artifact bound to inputs and rules (F04).
struct AICORE_EXPORT AiArtifactRef {
    QString artifactId;
    QString sha256;
    qint64 sizeBytes = 0;
    QString format;
    QString stagingPath;
    QString targetDestination;
    QString ownerRunId;
    QList<AiDocumentRef> sourceRefs;
    QString rulesVersion;
    QString createdAtUtc;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiArtifactRef &out, QString *errOut = nullptr);
};

/// Cryptographically/content-bound release approval record (F04).
struct AICORE_EXPORT AiApprovalRecord {
    QString approvalId;
    QString artifactId;
    QString approvedSha256;
    QString intendedDestination;
    QList<AiDocumentRef> sourceRefs;
    QString rulesVersion;
    QString approver;
    QString purpose;
    QString idempotencyKey;
    qint64 approvedAtUtcMs = 0;
    qint64 expiresAtUtcMs = 0; // <= 0 means non-expiring

    bool validateForRelease(const AiArtifactRef &liveArtifact,
                            const QString &destination,
                            const QString &rulesVersionExpected,
                            qint64 nowUtcMs = 0,
                            QString *reasonOut = nullptr) const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiApprovalRecord &out, QString *errOut = nullptr);
};

/// Final or recovered receipt of a draft transaction (F04).
struct AICORE_EXPORT AiPublishReceipt {
    QString transactionId;
    AiTransactionState state = AiTransactionState::Preparing;
    QString idempotencyKey;
    AiArtifactRef artifact;
    AiApprovalRecord approval;
    QString releasedPath;
    QString releasedSha256;
    QString backupPath;
    QJsonObject hostResponse;
    QString error;
    bool noEffectiveChanges = false;
    bool rejectedStale = false;
    bool deduplicatedReplay = false;
    bool outcomeUnknown = false;
    bool blockedByPolicy = false;

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiPublishReceipt &out, QString *errOut = nullptr);
    static QString stateToString(AiTransactionState s);
    static bool stateFromString(const QString &str, AiTransactionState &out);
};

/// Shared isolated draft transaction and persistent approval/publish journal
/// supporting local files (DWG, XLSX, etc.) and host DMS publication with crash recovery (F04).
class AICORE_EXPORT AiDraftTransaction
{
public:
    using HostStatusQueryFn = std::function<bool(const QString &idempotencyKey,
                                                 QJsonObject &receiptOut,
                                                 bool &foundOut,
                                                 QString &errOut)>;

    AiDraftTransaction() = default;
    ~AiDraftTransaction();

    AiDraftTransaction(const AiDraftTransaction &) = delete;
    AiDraftTransaction &operator=(const AiDraftTransaction &) = delete;

    bool begin(const AiRunContext &runCtx,
               const QString &format,
               const QStringList &protectedInputPaths,
               const QString &requestedOutputPath,
               const QString &defaultOutDir,
               const QString &tempDir,
               const QString &journalDir,
               bool allowOverwriteExisting = false,
               QString *errOut = nullptr,
               bool allowTransactionalInPlace = false);

    void setIntendedHostTarget(int targetProjectId, int targetDocId = 0);

    QString stagingPath() const { return mTarget.stagingPath(); }
    QString finalPath() const { return mTarget.finalPath(); }
    QString backupPath() const { return mReceipt.backupPath.isEmpty() ? mTarget.backupPath() : mReceipt.backupPath; }
    QString journalFilePath() const { return mJournalFilePath; }
    AiTransactionState state() const { return mReceipt.state; }
    const AiPublishReceipt &receipt() const { return mReceipt; }

    bool stageProducedArtifact(const QList<AiDocumentRef> &sourceRefs,
                               const QString &rulesVersion,
                               bool hasEffectiveChanges = true,
                               QString *errOut = nullptr);

    bool markReviewed(const QString &reviewerNote = QString(), QString *errOut = nullptr);

    bool approve(const QString &approver,
                 const QString &purpose,
                 const QString &idempotencyKey,
                 qint64 ttlMs = 0,
                 qint64 nowUtcMs = 0,
                 QString *errOut = nullptr);

    void abort(const QString &reason = QStringLiteral("aborted_by_caller"));

    bool commitLocal(qint64 nowUtcMs, AiPublishReceipt &receiptOut);
    bool rollbackLocal(QString *errOut = nullptr);

    bool commitToHost(const IAiHostBridge &host,
                      int targetProjectId,
                      int targetDocId,
                      const QList<AiHostSourceGuard> &sourceGuards,
                      QHash<QString, QJsonObject> &idempotencyRegistry,
                      const HostStatusQueryFn &statusQuery,
                      qint64 nowUtcMs,
                      AiPublishReceipt &receiptOut,
                      bool simulateLostResponse = false);

    static AiPublishReceipt recoverFromJournal(const QString &journalFilePath,
                                                 const HostStatusQueryFn &statusQuery = HostStatusQueryFn(),
                                                 qint64 nowUtcMs = 0);

    static QString hostTargetDestination(int targetProjectId, int targetDocId);

private:
    bool persistJournal(QString *errOut = nullptr);
    bool verifyLocalSourcesFresh(QString *errOut = nullptr) const;
    static QString computeSha256Hex(const QString &filePath, qint64 *sizeOut = nullptr, QString *errOut = nullptr);

    AiRunContext mRunCtx;
    AiOwnedOutputTarget mTarget;
    QStringList mProtectedPaths;
    QString mJournalFilePath;
    QString mIntendedDestination;
    QString mReviewerNote;
    AiPublishReceipt mReceipt;
    bool mBegan = false;
};

/// S2-06: Per-turn local file rollback journal (works even in Autonomous mode)
/// enabling 1-click byte-for-byte restoration of modified files and deletion of
/// newly created files from the last agent turn.
struct AICORE_EXPORT AiTurnFileSnapshot {
    QString targetPath;
    bool existedBefore = false;
    QString backupPath;
    QString beforeSha256;
    QString toolName;
    /// Written by a tool that had not announced the path; the previous content could not be saved.
    bool unannounced = false;
    /// What the last tool left at the path: SHA-256, "-" for no file, "?" for an unreadable one.
    /// Empty while the tool is running or when its end was never recorded.
    QString afterState;
};

class AICORE_EXPORT AiTurnFileRollbackJournal
{
public:
    AiTurnFileRollbackJournal() = default;
    ~AiTurnFileRollbackJournal();
    Q_DISABLE_COPY(AiTurnFileRollbackJournal)

    void clear();
    bool beginTurn(const QString &journalBaseDir = QString());

    /// Snapshots original file bytes BEFORE a write tool mutates `filePath`.
    /// Keeps the pre-turn state, or the user's version if the user changed the file after an earlier tool.
    void snapshotBeforeWrite(const QString &filePath, const QString &toolName);

    /// Prepares undo for a folder a tool is about to write into. Files of a small folder are backed up;
    /// for a large one only the list of existing entries is kept.
    void snapshotDirectoryBeforeWrite(const QString &dirPath, const QString &toolName);

    /// Remembers what `dirPath` contains now, so that a file reported by a tool later can be told apart
    /// from one that existed before the turn.
    void rememberExistingEntries(const QString &dirPath);

    /// Records any output/created path produced by a write tool after execution. Only files known to be
    /// new are deleted by rollback; anything else is reported as not restorable.
    void recordTouchedPath(const QString &filePath, const QString &toolName);

    /// Records what `toolName` left at the paths it had announced. Call it after a failure too:
    /// a later change of these files belongs to the user and is not undone.
    void recordToolFinished(const QString &toolName);
    /// The same for every tool that has not been recorded yet (the turn is over).
    void recordTurnFinished();

    /// True if at least one file was created or its on-disk bytes actually changed.
    bool hasRollbackableChanges() const;
    int changedFileCount() const;
    QStringList touchedPaths() const;
    QList<AiTurnFileSnapshot> snapshots() const { return mSnapshots; }

    /// Restores modified files byte-for-byte, removes newly created files and the folders made for them.
    /// Files changed after the last tool are left alone and named in `errOut`. Returns false when anything
    /// was left; the lists then hold what was undone, and only the rest stays in the journal.
    bool rollbackAll(QStringList &restoredPathsOut,
                     QStringList &deletedPathsOut,
                     QString *errOut = nullptr);

private:
    static QString normalizeKey(const QString &path);
    static QString sha256HexOfFile(const QString &path);
    /// The file a symbolic link points to, otherwise the path itself.
    static QString realTarget(const QString &path);
    static QString stateOfFile(const QString &path);
    static QString beforeState(const AiTurnFileSnapshot &s);
    static bool isChangedByTool(const AiTurnFileSnapshot &s);
    void rememberMissingFolders(const QString &dirPath);
    /// Size and modification time of a file, empty when it does not exist.
    static QString signatureOfFile(const QFileInfo &fi);
    enum class Origin { New, Unchanged, Existing };
    Origin originOf(const QString &absPath) const;

    /// Deletes copies of documents left in the program's own temporary folder by sessions that crashed.
    static void removeAbandonedBackups(const QString &root);

    QString mSessionBackupDir;
    std::unique_ptr<QLockFile> mOwnerLock; ///< tells other windows that the copies are in use
    qint64 mTurnStartUtcMs = 0;
    /// Folder key -> (entry key -> signature) as seen before the first write into it.
    QHash<QString, QHash<QString, QString>> mKnownEntries;
    QList<AiTurnFileSnapshot> mSnapshots;
    QHash<QString, int> mIndexByKey;
    QStringList mMissingFolders; ///< absent before the turn; removed by undo when empty
    int mBackupSeq = 0;
};

#endif // AIDRAFTTRANSACTION_H
