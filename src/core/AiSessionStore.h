#ifndef AISESSIONSTORE_H
#define AISESSIONSTORE_H

#include "AiCore_global.h"
#include "security/AiClassifiedStorageManager.h"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

struct AiSessionSummary {
    QString id;
    int projectId = 0;
    QString title;
    QDateTime createdAt;
    QDateTime updatedAt;
    int messageCount = 0;
    bool fromDatabase = false;
};

struct AiProjectKnowledgeRecord {
    int projectId = 0;
    QString contentMd;
    int versionNum = 0;
    QString updatedBy;
    QDateTime updatedAt;
    bool fromDatabase = false;
    bool exists = false;
};

struct AiKnowledgeHistoryItem {
    int versionNum = 0;
    QString contentMd;
    QString updatedBy;
    QDateTime updatedAt;
};

/// Hybrid PostgreSQL + local JSON fallback storage for:
///   1. Per-user AI chat sessions (v_ai_chat_sessions, synced across workstations)
///   2. Shared per-project Markdown knowledge base (v_ai_project_knowledge + history)
class AICORE_EXPORT AiSessionStore
{
public:
    // --- Chat sessions ---
    static QString sessionsDir();
    static QString generateSessionId();
    static bool isDbSessionStorageAvailable();
    static QString sessionStorageLabel();

    static QList<AiSessionSummary> listSessions(bool forceRefresh = false);
    static void invalidateSessionsCache();
    static bool saveSession(const QString &sessionId, const QJsonObject &payload, int projectId = 0);
    static void saveSessionAsync(const QString &sessionId,
                                 const QJsonObject &payload,
                                 int projectId = 0,
                                 std::function<void(bool)> onFinishedGui = nullptr);
    static bool loadSession(const QString &sessionId, QJsonObject &payloadOut);
    static bool renameSession(const QString &sessionId, const QString &newTitle);
    static bool deleteSession(const QString &sessionId);
    static int deleteSessionsOlderThan(int days);

    // --- Classified local storage (SEC04: DPAPI + TTL + resumable migration) ---
    static void setLocalStorageRootOverride(const QString &dirPath);
    static QString classifiedSessionsDir();
    static QString knowledgeIndexDbPath();
    static int defaultRetentionDays();
    static void setDefaultRetentionDays(int days);
    static AiDataSensitivityClass defaultSessionSensitivity();
    static void setDefaultSessionSensitivity(AiDataSensitivityClass cls);
    static AiMigrationReport migrateLegacySessionsToClassified(int failAfterItems = -1);
    static AiPurgeReport purgeExpiredClassifiedSessions(qint64 nowUtcMs = 0);
    static QJsonObject classifiedStorageSummary();

    // --- Dynamic Quick Start / workflow usage & per-user preferences ---
    static void recordWorkflowUsage(const QString &workflowId);
    static void loadWorkflowUsage(QHash<QString, int> &countsOut, QHash<QString, qint64> &lastUsedOut);
    static void loadWorkflowPreferences(QSet<QString> &pinnedIdsOut,
                                        QSet<QString> &unpinnedIdsOut,
                                        QSet<QString> &hiddenIdsOut);
    static void setWorkflowPinned(const QString &workflowId, bool pinned);
    static void setWorkflowHidden(const QString &workflowId, bool hidden);
    static QStringList rankQuickStartIds(const QStringList &candidateIds,
                                         const QHash<QString, int> &counts,
                                         const QHash<QString, qint64> &lastUsed,
                                         const QHash<QString, int> &defaultPriority,
                                         int limit = 6);

    // --- Shared per-project Markdown knowledge base ---
    static QString knowledgeDir();
    static bool isDbKnowledgeAvailable();
    static QString knowledgeStorageLabel();

    static AiProjectKnowledgeRecord loadProjectKnowledge(int projectId);
    static bool tryGetCachedProjectKnowledge(int projectId, AiProjectKnowledgeRecord &out);
    static void loadProjectKnowledgeAsync(int projectId,
                                          std::function<void(AiProjectKnowledgeRecord)> onLoadedGui);
    static bool saveProjectKnowledge(int projectId, const QString &contentMd, QString *errOut = nullptr);
    static bool rollbackProjectKnowledge(int projectId,
                                         const QString &entryId,
                                         int targetVersion,
                                         QString *errOut = nullptr);
    static QList<AiKnowledgeHistoryItem> listProjectKnowledgeHistory(int projectId);
};

#endif // AISESSIONSTORE_H
