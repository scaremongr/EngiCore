#ifndef AIFILEBOUNDARYPOLICY_H
#define AIFILEBOUNDARYPOLICY_H

#include "AiCore_global.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QDir>
#include <QStringList>

#include <functional>

/// Defines allowed input sources, working directory, output directory, and
/// overwrite / network-path rules for a single tool invocation.
class QSaveFile;

struct AICORE_EXPORT AiFileBoundaryContext {
    bool enforceBoundaries = false;
    bool blockNetworkPaths = false;
    bool allowOverwriteExisting = false;
    bool allowTransactionalInPlaceUpdate = false;

    QStringList allowedReadRoots;
    QStringList allowedWriteRoots;
    QString workspaceOutputRoot;
    QString tempWorkingRoot;

    bool allowTempReads = true;
    bool allowTempWrites = true;
};

/// One extracted file or directory path reference from tool arguments.
struct AICORE_EXPORT AiFileBoundaryPathEntry {
    QString fieldPath;
    QString rawPath;
    bool isWrite = false;
};

/// Result of pre-flight file boundary validation for a tool call.
struct AICORE_EXPORT AiFileBoundaryCheckResult {
    bool allowed = true;
    bool cancelled = false;
    QString denialCode;
    QString denialReason;
    QString offendingField;
    QString offendingPath;
    QList<AiFileBoundaryPathEntry> checkedReads;
    QList<AiFileBoundaryPathEntry> checkedWrites;
};

/// RAII ownership guard for temporary files created or downloaded by an operation.
/// Never deletes unowned host caches or protected user input/target paths.
class AICORE_EXPORT AiOwnedTempFile
{
public:
    AiOwnedTempFile() = default;
    explicit AiOwnedTempFile(const QString &filePath,
                             bool takeOwnership = true,
                             const QStringList &protectedPaths = QStringList());
    ~AiOwnedTempFile();

    AiOwnedTempFile(const AiOwnedTempFile &) = delete;
    AiOwnedTempFile &operator=(const AiOwnedTempFile &) = delete;
    AiOwnedTempFile(AiOwnedTempFile &&other) noexcept;
    AiOwnedTempFile &operator=(AiOwnedTempFile &&other) noexcept;

    void reset(const QString &filePath = QString(),
               bool takeOwnership = true,
               const QStringList &protectedPaths = QStringList());
    QString release();
    void discard();

    QString path() const { return mPath; }
    bool isOwned() const { return mOwned; }
    void addProtectedPath(const QString &path);

private:
    QString mPath;
    bool mOwned = false;
    QStringList mProtectedPaths;
};

/// Operation-owned staging and atomic non-overwriting commit target for generated outputs.
/// Guarantees existing source and destination files are preserved on error, cancellation, or no-op.
class AICORE_EXPORT AiOwnedOutputTarget
{
public:
    AiOwnedOutputTarget() = default;
    ~AiOwnedOutputTarget() { discard(); }

    AiOwnedOutputTarget(const AiOwnedOutputTarget &) = delete;
    AiOwnedOutputTarget &operator=(const AiOwnedOutputTarget &) = delete;

    bool prepare(const QStringList &protectedInputPaths,
                 const QString &requestedOutPathRaw,
                 const QString &defaultOutDir,
                 const QString &tempDir,
                 const QString &slug,
                 const QString &opTag,
                 const QString &ext,
                 bool allowOverwriteExisting,
                 QString &errOut,
                 bool allowTransactionalInPlace = false,
                 const QString &backupDir = QString());

    QString stagingPath() const { return mStagingPath; }
    QString finalPath() const { return mFinalPath; }
    QString backupPath() const { return mBackupPath; }
    bool existedBeforeCommit() const { return mExistedBeforeCommit; }
    bool isPrepared() const { return mPrepared; }

    void discard();
    bool commit(QString &committedPathOut, QString &errOut);
    bool rollbackCommitted(QString *errOut = nullptr);

private:
    QStringList mProtectedPaths;
    QString mStagingPath;
    QString mFinalPath;
    QString mBackupDir;
    QString mBackupPath;
    bool mAllowOverwriteExisting = false;
    bool mAllowTransactionalInPlace = false;
    bool mExistedBeforeCommit = false;
    bool mPrepared = false;
    bool mCommitted = false;
};

/// Unified canonical file-boundary validator and nested path extractor.
class AICORE_EXPORT AiFileBoundaryPolicy
{
public:
    /// Pure lexical check BEFORE filesystem I/O: detects UNC shares, SMB paths, device namespaces, and non-local file:// URLs.
    /// True for a path Windows opens as something else than written: a stream (`a.txt:x`), a device (`NUL.txt`),
    /// a name with a trailing dot or space.
    static bool isMisleadingWindowsPath(const QString &path);

    static bool isNetworkOrUncPath(const QString &rawPath);

    /// Resolves canonical path following symlinks and NTFS junctions (via existing ancestor for new output files).
    static QString resolveCanonicalPath(const QString &rawPath,
                                        bool mustExist = false,
                                        QString *errOut = nullptr);

    /// Where an existing file or folder really is, network shares included; empty when it does not exist.
    /// Unlike QFileInfo::canonicalFilePath() it also sees through NTFS junctions.
    static QString realPath(const QString &existingPath);

    /// Files under `root` at any depth, and folders too when `filters` has QDir::Dirs. Linked folders are never entered:
    /// neither symbolic links nor NTFS junctions, which QDirIterator follows. `visit` returns false to stop.
    static void walkTree(const QString &root, QDir::Filters filters, const std::function<bool(const QFileInfo &)> &visit);

    /// Strict path-boundary containment check (prevents sibling prefix collisions like C:/work_evil vs C:/work).
    static bool isCanonicalPathInsideRoots(const QString &canonicalPath,
                                           const QStringList &canonicalRoots);

    static bool areSameCanonicalPath(const QString &pathA, const QString &pathB);

    /// Error text when a report would be written over one of the files it is made from; empty when it is safe.
    static QString outputOverInputError(const QStringList &outputs, const QStringList &inputs);

    /// Extracts all top-level, nested-array/object, and embedded spec_json file paths for read/write validation.
    static void extractToolPaths(const QString &toolName,
                                 const QJsonObject &normalizedArgs,
                                 QList<AiFileBoundaryPathEntry> &readsOut,
                                 QList<AiFileBoundaryPathEntry> &writesOut);

    /// Validates all read and write paths against `boundary` before any file creation or external tool execution.
    static AiFileBoundaryCheckResult validate(const QString &toolName,
                                            const QJsonObject &normalizedArgs,
                                            const AiFileBoundaryContext &boundary,
                                            const QStringList &extraAllowedReadRoots = QStringList());

    /// Error text when an input file cannot be read at all: a folder in place of a file, no permission, taken by another
    /// program, or larger than any real file of its kind. Empty when the file is readable or does not exist.
    static QString inputFileError(const QString &path);

    /// Injects caller-owned boundary metadata into `effectiveArgs` for downstream engines and child processes.
    static void injectBoundaryContextArgs(QJsonObject &effectiveArgs,
                                          const AiFileBoundaryContext &boundary,
                                          const QStringList &extraAllowedReadRoots = QStringList());

    /// Resolves the default directory for omitted output paths (`_workspace_output_root` if set, else `fallbackTempDir`).
    static QString resolveDefaultOutputDir(const QJsonObject &args, const QString &fallbackTempDir);

    /// Atomically moves `srcStaging` to `dstFinal` (POSIX rename without remove gap / Win32 MoveFileExW).
    static bool atomicReplaceFile(const QString &srcStaging,
                                  const QString &dstFinal,
                                  bool allowOverwriteExisting,
                                  QString *errOut = nullptr,
                                  bool *alreadyExistsOut = nullptr);

    /// `file.commit()` that fails when the last buffered bytes did not reach the disk. QSaveFile itself
    /// ignores that error and puts a truncated file in place of the old one.
    static bool commitChecked(QSaveFile &file);

    /// Writes the whole file or leaves the old one untouched.
    static bool writeFileAtomic(const QString &path, const QByteArray &bytes, QString *errOut = nullptr);

    /// Creates a unique backup copy of an existing file inside `backupDir` (or sibling `.aicore_backups` under temp).
    static QString createBackupCopy(const QString &existingPath,
                                    const QString &backupDir,
                                    QString *errOut = nullptr);

    /// Copies a file of the program that cannot be read to `<name>.damaged-<time>` next to it, so that the next save does not
    /// destroy the only copy of the user's data. Returns the path of the copy, or an empty string.
    static QString keepDamagedCopy(const QString &path);

    /// Reads a JSON file of the program. False when it exists but is not readable: a copy is kept and `errOut` names it.
    /// A missing or empty file gives true and a null document. `keepOriginalOut` is set when no copy exists (the file is held by
    /// another program, or the copy failed): the caller must not save over the file then.
    static bool readStateJson(const QString &path, QJsonDocument &out, QString *errOut = nullptr, bool *keepOriginalOut = nullptr);
};

#endif // AIFILEBOUNDARYPOLICY_H
