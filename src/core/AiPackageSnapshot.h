#ifndef AIPACKAGESNAPSHOT_H
#define AIPACKAGESNAPSHOT_H

#include "AiCore_global.h"
#include "AiHostBridge.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiPackageDocumentEntry {
    QString logicalId;
    QString sourceKind = QStringLiteral("local_file"); // "local_file" | "host_document"
    QString filePath;
    QString relativePath;
    QString fileName;
    int plotId = 0;
    QString revision;
    QString sha256;
    qint64 sizeBytes = -1;
    QString mtimeUtc;
    QString format;
    QString role;       // "drawing" | "specification" | "explanatory_note" | "pdf_booklet" | "bim_model" | "other"
    QString readStatus = QStringLiteral("ok"); // "ok" | "missing" | "unreadable" | "unsupported" | "changed_during_run"
    QString error;

    QJsonObject toJson() const;
    static AiPackageDocumentEntry fromJson(const QJsonObject &obj);
};

struct AICORE_EXPORT AiManualRevisionBinding {
    QString previousKey; // matches previous logicalId, relativePath, filePath, or fileName (when unambiguous)
    QString currentKey;  // matches current logicalId, relativePath, filePath, or fileName (when unambiguous)
    QString reason;
};

struct AICORE_EXPORT AiRevisionPair {
    QString pairId;
    QString status;     // "unchanged" | "modified" | "renamed" | "manual_bound"
    QString role;
    QString format;
    QString matchRule;  // "manual_binding" | "logical_id" | "relative_path" | "sha256_rename"
    AiPackageDocumentEntry previous;
    AiPackageDocumentEntry current;
    bool contentChanged = false;
    bool renamed = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiAmbiguousRevisionGroup {
    QString key;
    QString reason;
    QList<AiPackageDocumentEntry> previousCandidates;
    QList<AiPackageDocumentEntry> currentCandidates;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiFreshnessCheckResult {
    bool fresh = true;
    bool stale = false;
    QStringList changedDocuments;
    QStringList missingDocuments;
    QStringList reasons;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPackageSnapshot;

struct AICORE_EXPORT AiRevisionPairingResult {
    int schemaVersion = 1;
    QString previousLabel;
    QString currentLabel;
    QString previousSnapshotId;
    QString currentSnapshotId;
    QList<AiRevisionPair> pairs;
    QList<AiPackageDocumentEntry> added;
    QList<AiPackageDocumentEntry> removed;
    QJsonArray duplicates;
    QList<AiAmbiguousRevisionGroup> ambiguous;
    bool stale = false;
    QStringList staleReasons;

    QJsonObject toJson() const;
};

/// Immutable point-in-time snapshot of a document package and deterministic
/// two-revision pairing / staleness verification (B04). Zero QtWidgets dependencies.
struct AICORE_EXPORT AiPackageSnapshot {
    int schemaVersion = 1;
    QString snapshotId;
    QString label;
    QString rootDir;
    QString capturedAtUtc;
    QList<AiPackageDocumentEntry> documents;
    QJsonArray duplicates; // [{ file_name, relative_paths[] }]
    bool complete = true;

    QJsonObject toJson() const;
    static AiPackageSnapshot fromJson(const QJsonObject &obj);

    static QString inferRoleFromFormat(const QString &format);
    static AiPackageDocumentEntry fromHostDocument(const AiHostDocumentInfo &docInfo, const QString &localPath);

    static AiPackageSnapshot captureFromPaths(const QString &label,
                                              const QStringList &filePaths,
                                              const QString &rootDir = QString(),
                                              const QHash<QString, QString> &logicalIds = {},
                                              QString *errOut = nullptr);

    static AiPackageSnapshot captureFromManifestEntries(const QString &label,
                                                        const QJsonArray &entries,
                                                        const QString &rootDir = QString(),
                                                        QString *errOut = nullptr);

    static AiRevisionPairingResult pairRevisions(const AiPackageSnapshot &previous,
                                                 const AiPackageSnapshot &current,
                                                 const QList<AiManualRevisionBinding> &manualBindings = {});

    static AiFreshnessCheckResult verifyFreshness(const AiPackageSnapshot &snapshot);
};

#endif // AIPACKAGESNAPSHOT_H
