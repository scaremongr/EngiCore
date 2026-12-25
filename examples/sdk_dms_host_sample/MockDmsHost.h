#ifndef MOCKDMSHOST_H
#define MOCKDMSHOST_H

#include "AiHostBridge.h"
#include "AiPrivacyShield.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QString>

/// Realistic in-memory SQLite emulator of a corporate DMS (VProject-like) built
/// purely against the public AiCore SDK interfaces.
class MockDmsHostBridge final : public IAiHostBridge
{
public:
    explicit MockDmsHostBridge(const QString &vaultDir);
    ~MockDmsHostBridge() override;

    bool init(QString *errOut = nullptr);
    QString vaultDir() const { return mVaultDir; }
    QSqlDatabase database() const { return mDb; }
    int projectId() const { return 7001; }

    AiHostAppIdentity appIdentity() const override;
    bool isHostReady() const override;
    QString tempDataDir() const override;
    QString baseDataDir() const override;
    QString currentUserDisplayName() const override;

    bool getProjectInfo(int projectId, AiHostProjectInfo &out) const override;
    bool getDocumentInfo(int docId, AiHostDocumentInfo &out) const override;
    QList<AiHostProjectInfo> listProjectsSummary() const override;
    QList<AiHostDocumentInfo> listProjectDrawings(int projectId,
                                                  const QString &sectionFilter,
                                                  int maxCount) const override;
    bool downloadDocumentFile(int docId, const QString &destPath, QString *errOut = nullptr) const override;
    bool prepareCachedDrawing(int docId,
                              QString &outPath,
                              quint64 *outDwgId = nullptr,
                              bool *outNeedsCleanup = nullptr,
                              QString *errOut = nullptr) const override;
    void resolveDrawingXrefs(int hostDocId,
                             QJsonObject &xrefMapOut,
                             QJsonArray &xrefMetaOut,
                             QStringList *tempFilesToCleanupOut = nullptr,
                             quint64 knownHostDwgId = 0) const override;
    void resolveDrawingCompanionFiles(int hostDocId,
                                      QString &supportDirOut,
                                      QJsonArray &filesMetaOut,
                                      QStringList *tempDirsToCleanupOut = nullptr,
                                      quint64 knownHostDwgId = 0) const override;

    AiDlpEntityCatalog buildDlpEntityCatalog(const QList<int> &involvedProjectIds,
                                             const AiPrivacyConfig &cfg) const override;
    QList<int> resolveProjectIdsFromDocuments(const QList<int> &docIds) const override;
    QJsonObject loadEnterpriseAdminPolicy() const override;
    bool buildHostPlanDiffRows(const QString &toolName,
                               const QJsonObject &args,
                               QList<AiHostDiffRow> &rowsOut) const override;
    QString formatHostDocumentShortLabel(int docId) const override;

private:
    bool seedVaultArtifacts(QString *errOut);
    bool seedDatabase(QString *errOut);

    QString mVaultDir;
    QString mTempDir;
    QString mDataDir;
    QString mConnName;
    QSqlDatabase mDb;
    bool mReady = false;
};

/// Host tool provider exposing 4 corporate DMS tools in progressive group "dms_archive".
class MockDmsToolProvider final : public IAiToolProvider
{
public:
    explicit MockDmsToolProvider(MockDmsHostBridge *host);

    QString providerId() const override;
    QJsonArray toolDefinitions() const override;
    QHash<QString, QSet<QString>> toolGroups() const override;
    QStringList extraToolGroupOrder() const override;
    QHash<QString, QString> toolGroupDescriptions() const override;
    QSet<QString> detectToolGroups(const QString &userMessageLower,
                                   const QStringList &attachedExtensions) const override;
    bool handlesTool(const QString &toolName) const override;
    QJsonObject executeTool(const QString &toolName, const QJsonObject &arguments) override;

private:
    MockDmsHostBridge *mHost = nullptr;
};

#endif // MOCKDMSHOST_H
