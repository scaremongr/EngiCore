#ifndef AIHOSTREVISIONCOORDINATOR_H
#define AIHOSTREVISIONCOORDINATOR_H

#include "AiCore_global.h"
#include "AiChangeRegisterService.h"
#include "AiHostBridge.h"
#include "AiPackageSnapshot.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiHostSourceGuard {
    int docId = 0;
    QString logicalId;
    QString versionInt;
    QString versionExt;
    int fileVersionMax = 0;
    QString sha256;
    QString fileName;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiHostRevisionSelection {
    QString previousLabel = QStringLiteral("Предыдущая ревизия (Хост)");
    QList<int> previousDocIds;
    QString currentLabel = QStringLiteral("Текущая ревизия (Хост)");
    QList<int> currentDocIds;
    QList<AiManualRevisionBinding> manualBindings;
    QString countingScope = QStringLiteral("model_only");
    QJsonObject projectDictionary;
    QJsonArray allowedUnits;
    bool checkNorms = false;
    bool checkDwgClashes = false;
};

struct AICORE_EXPORT AiHostCheckResult {
    AiChangeRegisterResult registerResult;
    QList<AiHostSourceGuard> previousGuards;
    QList<AiHostSourceGuard> currentGuards;
    QStringList accessDeniedDocs;
    QStringList unavailableDocs;
};

struct AICORE_EXPORT AiHostPublishRequest {
    int targetProjectId = 0;
    int targetDocId = 0; // >0 => createDocumentVersion, ==0 => uploadDocument
    QString localArtifactPath;
    QString idempotencyKey;
    QString versionIntOverride;
    QString versionExtOverride;
    QString comment;
    QList<AiHostSourceGuard> expectedSourceGuards;
    QJsonObject extraUploadArgs;
};

struct AICORE_EXPORT AiHostPublishResult {
    bool ok = false;
    bool rejectedStale = false;
    bool deduplicatedReplay = false;
    bool blockedByPolicy = false;
    QString error;
    QStringList versionConflicts;
    QJsonObject hostResponse;
};

/// Coordinates host DMS two-revision checks, access/unavailable handling,
/// pre-publish source version/SHA-256 verification, and idempotent publish (C01 / R18).
class AICORE_EXPORT AiHostRevisionCoordinator
{
public:
    static AiHostCheckResult runFromHost(const IAiHostBridge &host,
                                         const AiHostRevisionSelection &selection);

    static bool verifySourceGuards(const IAiHostBridge &host,
                                   const QList<AiHostSourceGuard> &guards,
                                   QStringList &conflictsOut);

    static AiHostPublishResult publishWithVersionGuard(const IAiHostBridge &host,
                                                       const AiHostPublishRequest &req,
                                                       QHash<QString, QJsonObject> &idempotencyRegistry);
};

#endif // AIHOSTREVISIONCOORDINATOR_H
