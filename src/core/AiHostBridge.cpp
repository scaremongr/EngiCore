#include "AiHostBridge.h"
#include "AiCoreSdk.h"
#include "AiPrivacyShield.h"
#include "AiSessionStore.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QMutexLocker>
#include <QRecursiveMutex>
#include <QRunnable>
#include <QStandardPaths>
#include <QThreadPool>
#include <atomic>

namespace {

class StandaloneDefaultHost final : public IAiHostBridge
{
};

QRecursiveMutex &registryMutex()
{
    static QRecursiveMutex m;
    return m;
}

IAiHostBridge *gExplicitHost = nullptr;
AiHostFactoryFn gDefaultHostFactory = nullptr;
IAiHostBridge *gFactoryHostInstance = nullptr;

QList<IAiToolProvider *> gExplicitProviders;
QList<AiToolProviderFactoryFn> gDefaultProviderFactories;
QList<IAiToolProvider *> gFactoryProviderInstances;
bool gFactoriesMaterialized = false;
std::atomic<quint64> gProviderGeneration{1};

} // namespace

AiHostAppIdentity IAiHostBridge::appIdentity() const
{
    return AiHostAppIdentity{};
}

bool IAiHostBridge::isHostReady() const
{
    return false;
}

QString IAiHostBridge::tempDataDir() const
{
    return AiCoreSdk::config().tempRootDir;
}

QString IAiHostBridge::baseDataDir() const
{
    return AiCoreSdk::config().appDataRootDir;
}

QString IAiHostBridge::databaseName() const
{
    return {};
}

QString IAiHostBridge::currentUserDisplayName() const
{
    return {};
}

QStringList IAiHostBridge::additionalGuideSearchPaths() const
{
    return {};
}

QStringList IAiHostBridge::additionalTempCleanupDirs() const
{
    return {};
}

QStringList IAiHostBridge::additionalDwgCoreSearchPaths() const
{
    return AiCoreSdk::resolvedDwgCoreSearchPaths();
}

std::unique_ptr<AiHostSilentGuard> IAiHostBridge::createSilentLogGuard() const
{
    return {};
}

bool IAiHostBridge::getDocumentInfo(int docId, AiHostDocumentInfo &out) const
{
    Q_UNUSED(docId);
    out = AiHostDocumentInfo{};
    return false;
}

bool IAiHostBridge::getLoadedDocumentInfoInMemory(int docId, AiHostDocumentInfo &out) const
{
    return getDocumentInfo(docId, out);
}

bool IAiHostBridge::getProjectInfo(int projectId, AiHostProjectInfo &out) const
{
    Q_UNUSED(projectId);
    out = AiHostProjectInfo{};
    return false;
}

QList<AiHostProjectInfo> IAiHostBridge::listProjectsSummary() const
{
    return {};
}

QList<AiHostDocumentInfo> IAiHostBridge::listProjectDrawings(int projectId,
                                                             const QString &sectionFilter,
                                                             int maxCount) const
{
    Q_UNUSED(projectId);
    Q_UNUSED(sectionFilter);
    Q_UNUSED(maxCount);
    return {};
}

bool IAiHostBridge::downloadDocumentFile(int docId, const QString &destPath, QString *errOut) const
{
    Q_UNUSED(destPath);
    if (errOut) {
        *errOut = QStringLiteral("Документ #%1 недоступен в автономном режиме (нет подключённого хранилища). Укажите локальный file_path.").arg(docId);
    }
    return false;
}

bool IAiHostBridge::prepareCachedDrawing(int docId,
                                         QString &outPath,
                                         quint64 *outDwgId,
                                         bool *outNeedsCleanup,
                                         QString *errOut) const
{
    Q_UNUSED(outPath);
    if (outDwgId) *outDwgId = 0;
    if (outNeedsCleanup) *outNeedsCleanup = false;
    if (errOut) {
        *errOut = QStringLiteral("Чертёж #%1 недоступен в автономном режиме (укажите локальный file_path).").arg(docId);
    }
    return false;
}

void IAiHostBridge::resolveDrawingXrefs(int hostDocId,
                                        QJsonObject &xrefMapOut,
                                        QJsonArray &xrefMetaOut,
                                        QStringList *tempFilesToCleanupOut,
                                        quint64 knownHostDwgId) const
{
    Q_UNUSED(hostDocId);
    Q_UNUSED(xrefMapOut);
    Q_UNUSED(xrefMetaOut);
    Q_UNUSED(tempFilesToCleanupOut);
    Q_UNUSED(knownHostDwgId);
}

void IAiHostBridge::resolveDrawingCompanionFiles(int hostDocId,
                                                 QString &supportDirOut,
                                                 QJsonArray &filesMetaOut,
                                                 QStringList *tempDirsToCleanupOut,
                                                 quint64 knownHostDwgId) const
{
    Q_UNUSED(hostDocId);
    supportDirOut.clear();
    Q_UNUSED(filesMetaOut);
    Q_UNUSED(tempDirsToCleanupOut);
    Q_UNUSED(knownHostDwgId);
}

bool IAiHostBridge::updateCurrentDocumentFile(int docId, const QString &localFilePath, QString *errOut) const
{
    Q_UNUSED(docId);
    Q_UNUSED(localFilePath);
    if (errOut) {
        *errOut = QStringLiteral("Обновление документа в хранилище недоступно в автономном режиме.");
    }
    return false;
}

QJsonObject IAiHostBridge::uploadDocument(const QString &localFilePath, const QJsonObject &args) const
{
    Q_UNUSED(localFilePath);
    Q_UNUSED(args);
    return QJsonObject{
        {QStringLiteral("uploaded"), false},
        {QStringLiteral("upload_error"), QStringLiteral("Загрузка в хранилище проекта недоступна в автономном режиме (результат сохранён локально).")}
    };
}

QJsonObject IAiHostBridge::createDocumentVersion(int docId,
                                                 const QString &localFilePath,
                                                 const QString &versionIntOverride,
                                                 const QString &versionExtOverride,
                                                 const QString &comment,
                                                 int reason) const
{
    Q_UNUSED(docId);
    Q_UNUSED(localFilePath);
    Q_UNUSED(versionIntOverride);
    Q_UNUSED(versionExtOverride);
    Q_UNUSED(comment);
    Q_UNUSED(reason);
    return QJsonObject{
        {QStringLiteral("uploaded"), false},
        {QStringLiteral("upload_error"), QStringLiteral("Создание новой версии документа недоступно в автономном режиме.")}
    };
}

bool IAiHostBridge::isLeafInProjectTree(int projectId, int typeId, int *leafRootTreeNameIdOut) const
{
    Q_UNUSED(projectId);
    Q_UNUSED(typeId);
    if (leafRootTreeNameIdOut) *leafRootTreeNameIdOut = 0;
    return false;
}

bool IAiHostBridge::validateTreeLeafForProject(int projectId,
                                               int typeId,
                                               QString *treePathOut,
                                               QString *errorOut) const
{
    Q_UNUSED(projectId);
    Q_UNUSED(typeId);
    if (treePathOut) treePathOut->clear();
    if (errorOut) *errorOut = QStringLiteral("Дерево документов проекта недоступно в автономном режиме.");
    return false;
}

bool IAiHostBridge::resolveTreeLeafByNameForProject(int projectId,
                                                    const QString &leafHint,
                                                    const QString &extLower,
                                                    int *typeIdOut,
                                                    QString *treePathOut,
                                                    QString *errorOut) const
{
    Q_UNUSED(projectId);
    Q_UNUSED(leafHint);
    Q_UNUSED(extLower);
    if (typeIdOut) *typeIdOut = 0;
    if (treePathOut) treePathOut->clear();
    if (errorOut) *errorOut = QStringLiteral("Дерево документов проекта недоступно в автономном режиме.");
    return false;
}

QString IAiHostBridge::resolveTreeLeafPath(int typeId) const
{
    Q_UNUSED(typeId);
    return {};
}

AiDlpEntityCatalog IAiHostBridge::buildDlpEntityCatalog(const QList<int> &involvedProjectIds,
                                                        const AiPrivacyConfig &cfg) const
{
    Q_UNUSED(involvedProjectIds);
    Q_UNUSED(cfg);
    return AiDlpEntityCatalog{};
}

QList<int> IAiHostBridge::resolveProjectIdsFromDocuments(const QList<int> &docIds) const
{
    Q_UNUSED(docIds);
    return {};
}

bool IAiHostBridge::hasHostDomainGuide() const
{
    return false;
}

QString IAiHostBridge::hostBuiltInGuide() const
{
    return {};
}

QString IAiHostBridge::loadHostFullGuide(QString *sourcePathOut) const
{
    Q_UNUSED(sourcePathOut);
    return {};
}

QString IAiHostBridge::loadHostCompactGuide() const
{
    return {};
}

QString IAiHostBridge::hostGuideByTopic(const QString &topic) const
{
    Q_UNUSED(topic);
    return {};
}

QString IAiHostBridge::activeStandardsProfileId() const
{
    return QStringLiteral("RU_GOST");
}

QString IAiHostBridge::activeLocaleLanguage() const
{
    return QStringLiteral("ru");
}

QString IAiHostBridge::hostSystemPromptAddendum() const
{
    return {};
}

QSet<QString> IAiHostBridge::hiddenToolNamesForProfile(const QString &standardsProfileId) const
{
    Q_UNUSED(standardsProfileId);
    return {};
}

bool IAiHostBridge::isRemoteSessionStorageAvailable() const
{
    return false;
}

QString IAiHostBridge::remoteSessionStorageLabel() const
{
    return {};
}

bool IAiHostBridge::listRemoteSessions(QList<AiSessionSummary> &out) const
{
    Q_UNUSED(out);
    return false;
}

bool IAiHostBridge::loadRemoteSession(const QString &sessionId, QJsonObject &payloadOut) const
{
    Q_UNUSED(sessionId);
    Q_UNUSED(payloadOut);
    return false;
}

bool IAiHostBridge::saveRemoteSession(const QString &sessionId, const QJsonObject &payload, int projectId) const
{
    Q_UNUSED(sessionId);
    Q_UNUSED(payload);
    Q_UNUSED(projectId);
    return false;
}

bool IAiHostBridge::renameRemoteSession(const QString &sessionId, const QString &newTitle) const
{
    Q_UNUSED(sessionId);
    Q_UNUSED(newTitle);
    return false;
}

bool IAiHostBridge::deleteRemoteSession(const QString &sessionId) const
{
    Q_UNUSED(sessionId);
    return false;
}

int IAiHostBridge::deleteRemoteSessionsOlderThan(int days) const
{
    Q_UNUSED(days);
    return 0;
}

bool IAiHostBridge::isRemoteKnowledgeAvailable() const
{
    return false;
}

QString IAiHostBridge::remoteKnowledgeStorageLabel() const
{
    return {};
}

bool IAiHostBridge::loadRemoteKnowledge(int projectId, AiProjectKnowledgeRecord &out) const
{
    Q_UNUSED(projectId);
    Q_UNUSED(out);
    return false;
}

bool IAiHostBridge::saveRemoteKnowledge(int projectId, const QString &contentMd, QString *errOut) const
{
    Q_UNUSED(projectId);
    Q_UNUSED(contentMd);
    Q_UNUSED(errOut);
    return false;
}

QList<AiKnowledgeHistoryItem> IAiHostBridge::listRemoteKnowledgeHistory(int projectId) const
{
    Q_UNUSED(projectId);
    return {};
}

void IAiHostBridge::enqueueBackgroundIo(bool needsRemoteDb, std::function<void()> work) const
{
    Q_UNUSED(needsRemoteDb);
    if (!work) return;
    QThreadPool::globalInstance()->start(QRunnable::create(std::move(work)));
}

void IAiHostBridge::waitBackgroundIoIdle(int timeoutMs) const
{
    QThreadPool::globalInstance()->waitForDone(timeoutMs);
}

void IAiHostBridge::warmupAsync() const
{
}

int IAiHostBridge::themeOverride() const
{
    return 0;
}

void IAiHostBridge::connectThemeChanged(QObject *receiver, std::function<void()> callback) const
{
    Q_UNUSED(receiver);
    Q_UNUSED(callback);
}

bool IAiHostBridge::buildHostPlanDiffRows(const QString &toolName,
                                          const QJsonObject &args,
                                          QList<AiHostDiffRow> &rowsOut) const
{
    Q_UNUSED(toolName);
    Q_UNUSED(args);
    Q_UNUSED(rowsOut);
    return false;
}

bool IAiHostBridge::executeAsyncHostReadTool(const QString &toolName,
                                             const QJsonObject &preparedArgs,
                                             std::shared_ptr<std::atomic_bool> cancelFlag,
                                             std::function<void(QJsonObject)> onFinishedGui) const
{
    Q_UNUSED(toolName);
    Q_UNUSED(preparedArgs);
    Q_UNUSED(cancelFlag);
    Q_UNUSED(onFinishedGui);
    return false;
}

QString IAiHostBridge::formatHostDocumentShortLabel(int docId) const
{
    return docId > 0 ? QStringLiteral("Док. #%1").arg(docId) : QString();
}

QString IAiHostBridge::resolveUserDisplayName(const QString &login) const
{
    return login;
}

QString IAiHostBridge::resolveCustomerDisplayName(int customerId) const
{
    return customerId > 0 ? QStringLiteral("#%1").arg(customerId) : QString();
}

QJsonObject IAiHostBridge::loadEnterpriseAdminPolicy() const
{
    return {};
}

void IAiHostBridge::recordRemoteSecurityAuditEvent(const QJsonObject &eventJson) const
{
    Q_UNUSED(eventJson);
}

namespace {

QString localSharedPromptsJsonPath()
{
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QDir().mkpath(base);
    return QDir(base).filePath(QStringLiteral("ai_prompts_library.json"));
}

qint64 nextLocalPromptId(const QList<AiSharedPromptItem> &items)
{
    qint64 mx = 0;
    for (const auto &it : items) {
        if (it.id > mx) mx = it.id;
    }
    return mx + 1;
}

bool readLocalPromptsFile(QList<AiSharedPromptItem> &out, QString *errOut)
{
    out.clear();
    const QString path = localSharedPromptsJsonPath();
    QFile f(path);
    if (!f.exists()) {
        // Also migrate legacy ai_custom_workflows.json on first read if present
        const QString legacyPath = QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                                       .filePath(QStringLiteral("ai_custom_workflows.json"));
        QFile lf(legacyPath);
        if (lf.open(QIODevice::ReadOnly)) {
            const QJsonDocument ld = QJsonDocument::fromJson(lf.readAll());
            const QJsonArray arr = ld.isArray() ? ld.array() : ld.object().value(QStringLiteral("workflows")).toArray();
            qint64 seq = 1;
            for (const QJsonValue &v : arr) {
                const QJsonObject o = v.toObject();
                const QString title = o.value(QStringLiteral("title")).toString().trimmed();
                const QString prompt = o.value(QStringLiteral("prompt")).toString().trimmed();
                if (title.isEmpty() || prompt.isEmpty()) continue;
                AiSharedPromptItem it;
                it.id = seq++;
                it.title = title;
                it.category = QStringLiteral("Общие");
                it.promptText = prompt;
                it.isShared = false;
                it.canEdit = true;
                out.append(it);
            }
            lf.close();
        }
        return true;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = f.errorString();
        return false;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    f.close();
    const QJsonArray arr = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("prompts")).toArray();
    for (const QJsonValue &v : arr) {
        const QJsonObject o = v.toObject();
        const QString title = o.value(QStringLiteral("title")).toString().trimmed();
        const QString prompt = o.value(QStringLiteral("prompt_text")).toString().trimmed();
        if (title.isEmpty() || prompt.isEmpty()) continue;
        AiSharedPromptItem it;
        it.id = o.value(QStringLiteral("id")).toInteger(0);
        it.title = title;
        it.category = o.value(QStringLiteral("category")).toString(QStringLiteral("Общие")).trimmed();
        if (it.category.isEmpty()) it.category = QStringLiteral("Общие");
        it.description = o.value(QStringLiteral("description")).toString();
        it.promptText = prompt;
        it.isShared = o.value(QStringLiteral("scope")).toString(QStringLiteral("personal")) == QLatin1String("shared");
        it.authorLogin = o.value(QStringLiteral("author_login")).toString();
        it.authorName = o.value(QStringLiteral("author_name")).toString();
        it.tags = o.value(QStringLiteral("tags")).toString();
        it.isPinned = o.value(QStringLiteral("is_pinned")).toBool(false);
        it.usageCount = o.value(QStringLiteral("usage_count")).toInt(0);
        it.updatedAt = o.value(QStringLiteral("updated_at")).toString();
        it.canEdit = true;
        out.append(it);
    }
    return true;
}

bool writeLocalPromptsFile(const QList<AiSharedPromptItem> &items, QString *errOut)
{
    QJsonArray arr;
    for (const auto &it : items) {
        arr.append(QJsonObject{
            {QStringLiteral("id"), it.id},
            {QStringLiteral("title"), it.title},
            {QStringLiteral("category"), it.category},
            {QStringLiteral("description"), it.description},
            {QStringLiteral("prompt_text"), it.promptText},
            {QStringLiteral("scope"), it.isShared ? QStringLiteral("shared") : QStringLiteral("personal")},
            {QStringLiteral("author_login"), it.authorLogin},
            {QStringLiteral("author_name"), it.authorName},
            {QStringLiteral("tags"), it.tags},
            {QStringLiteral("is_pinned"), it.isPinned},
            {QStringLiteral("usage_count"), it.usageCount},
            {QStringLiteral("updated_at"), it.updatedAt}
        });
    }
    QFile f(localSharedPromptsJsonPath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = f.errorString();
        return false;
    }
    f.write(QJsonDocument(QJsonObject{{QStringLiteral("prompts"), arr}}).toJson(QJsonDocument::Indented));
    f.close();
    return true;
}

} // namespace

bool IAiHostBridge::isRemotePromptsStorageAvailable() const
{
    return false;
}

QString IAiHostBridge::remotePromptsStorageLabel() const
{
    return QStringLiteral("Локальная библиотека на этом ПК (ai_prompts_library.json)");
}

bool IAiHostBridge::listSharedPrompts(QList<AiSharedPromptItem> &out, QString *errOut) const
{
    return readLocalPromptsFile(out, errOut);
}

bool IAiHostBridge::saveSharedPrompt(AiSharedPromptItem &itemInOut, QString *errOut) const
{
    if (itemInOut.title.trimmed().isEmpty() || itemInOut.promptText.trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Заполните название и текст промпта.");
        return false;
    }
    QList<AiSharedPromptItem> items;
    readLocalPromptsFile(items, nullptr);
    itemInOut.title = itemInOut.title.trimmed();
    itemInOut.category = itemInOut.category.trimmed().isEmpty() ? QStringLiteral("Общие") : itemInOut.category.trimmed();
    itemInOut.promptText = itemInOut.promptText.trimmed();
    itemInOut.updatedAt = QDateTime::currentDateTime().toString(QStringLiteral("dd.MM.yyyy HH:mm"));
    if (itemInOut.authorName.isEmpty()) itemInOut.authorName = currentUserDisplayName();
    itemInOut.canEdit = true;

    bool found = false;
    if (itemInOut.id > 0) {
        for (auto &it : items) {
            if (it.id == itemInOut.id) {
                itemInOut.usageCount = qMax(itemInOut.usageCount, it.usageCount);
                it = itemInOut;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        itemInOut.id = nextLocalPromptId(items);
        items.append(itemInOut);
    }
    return writeLocalPromptsFile(items, errOut);
}

bool IAiHostBridge::deleteSharedPrompt(qint64 promptId, QString *errOut) const
{
    QList<AiSharedPromptItem> items;
    if (!readLocalPromptsFile(items, errOut)) return false;
    const int before = items.size();
    for (int i = items.size() - 1; i >= 0; --i) {
        if (items[i].id == promptId) items.removeAt(i);
    }
    if (items.size() == before) return true;
    return writeLocalPromptsFile(items, errOut);
}

void IAiHostBridge::incrementSharedPromptUsage(qint64 promptId) const
{
    if (promptId <= 0) return;
    QList<AiSharedPromptItem> items;
    if (!readLocalPromptsFile(items, nullptr)) return;
    for (auto &it : items) {
        if (it.id == promptId) {
            it.usageCount += 1;
            writeLocalPromptsFile(items, nullptr);
            return;
        }
    }
}

// ── AiHostRegistry ─────────────────────────────────────────────────────────

void AiHostRegistry::setHost(IAiHostBridge *host)
{
    QMutexLocker lk(&registryMutex());
    gExplicitHost = host;
    gProviderGeneration.fetch_add(1, std::memory_order_relaxed);
}

void AiHostRegistry::registerDefaultHostFactory(AiHostFactoryFn factory)
{
    QMutexLocker lk(&registryMutex());
    gDefaultHostFactory = factory;
    gFactoryHostInstance = nullptr;
    gProviderGeneration.fetch_add(1, std::memory_order_relaxed);
}

IAiHostBridge *AiHostRegistry::host()
{
    QMutexLocker lk(&registryMutex());
    if (gExplicitHost) {
        return gExplicitHost;
    }
    if (gDefaultHostFactory) {
        if (!gFactoryHostInstance) {
            gFactoryHostInstance = gDefaultHostFactory();
        }
        if (gFactoryHostInstance) {
            return gFactoryHostInstance;
        }
    }
    static StandaloneDefaultHost sDefaultHost;
    return &sDefaultHost;
}

bool AiHostRegistry::hasCustomHost()
{
    QMutexLocker lk(&registryMutex());
    return gExplicitHost != nullptr || gDefaultHostFactory != nullptr;
}

void AiHostRegistry::registerToolProvider(IAiToolProvider *provider)
{
    if (!provider) return;
    QMutexLocker lk(&registryMutex());
    if (!gExplicitProviders.contains(provider)) {
        gExplicitProviders.append(provider);
        gProviderGeneration.fetch_add(1, std::memory_order_relaxed);
    }
}

void AiHostRegistry::unregisterToolProvider(IAiToolProvider *provider)
{
    if (!provider) return;
    QMutexLocker lk(&registryMutex());
    if (gExplicitProviders.removeAll(provider) > 0) {
        gProviderGeneration.fetch_add(1, std::memory_order_relaxed);
    }
}

void AiHostRegistry::registerDefaultToolProviderFactory(AiToolProviderFactoryFn factory)
{
    if (!factory) return;
    QMutexLocker lk(&registryMutex());
    if (!gDefaultProviderFactories.contains(factory)) {
        gDefaultProviderFactories.append(factory);
        gFactoriesMaterialized = false;
        gProviderGeneration.fetch_add(1, std::memory_order_relaxed);
    }
}

QList<IAiToolProvider *> AiHostRegistry::globalToolProviders()
{
    QMutexLocker lk(&registryMutex());
    if (!gFactoriesMaterialized && !gDefaultProviderFactories.isEmpty()) {
        gFactoriesMaterialized = true;
        for (AiToolProviderFactoryFn fn : gDefaultProviderFactories) {
            if (!fn) continue;
            if (IAiToolProvider *p = fn()) {
                if (!gFactoryProviderInstances.contains(p)) {
                    gFactoryProviderInstances.append(p);
                }
            }
        }
    }
    QList<IAiToolProvider *> result = gFactoryProviderInstances;
    for (IAiToolProvider *p : gExplicitProviders) {
        if (p && !result.contains(p)) {
            result.append(p);
        }
    }
    return result;
}

quint64 AiHostRegistry::toolProvidersGeneration()
{
    return gProviderGeneration.load(std::memory_order_relaxed);
}
