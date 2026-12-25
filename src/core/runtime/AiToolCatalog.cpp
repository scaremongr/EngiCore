#include "AiToolCatalog.h"
#include "AiLlmClient.h"

namespace {

bool matchesJsonSchemaType(const QJsonValue &val, const QString &expectedType)
{
    if (expectedType.isEmpty()) return true;
    if (expectedType == QLatin1String("string")) return val.isString();
    if (expectedType == QLatin1String("boolean")) return val.isBool();
    if (expectedType == QLatin1String("integer")) {
        if (!val.isDouble()) return false;
        const double d = val.toDouble();
        return d == static_cast<double>(static_cast<qint64>(d));
    }
    if (expectedType == QLatin1String("number")) return val.isDouble();
    if (expectedType == QLatin1String("object")) return val.isObject();
    if (expectedType == QLatin1String("array")) return val.isArray();
    return true;
}

bool isMeaningfullySet(const QJsonValue &val)
{
    if (val.isUndefined() || val.isNull()) return false;
    if (val.isString()) return !val.toString().trimmed().isEmpty();
    if (val.isDouble()) return val.toInt(0) != 0 || val.toDouble(0.0) != 0.0;
    if (val.isArray()) return !val.toArray().isEmpty();
    if (val.isObject()) return !val.toObject().isEmpty();
    return val.isBool();
}

} // namespace

AiToolCatalog::AiToolCatalog(AiAgentService *service)
    : mService(service)
{
    refreshFromService();
}

void AiToolCatalog::refreshFromService()
{
    mProviders.clear();
    mDefinitions = QJsonArray{};
    mDefByName.clear();
    mGroups.clear();
    mCoreTools.clear();

    if (mService) {
        mProviders = mService->activeToolProviders();
        mDefinitions = mService->toolDefinitions();
        mCoreTools = QSet<QString>{
            QStringLiteral("enable_tool_group"),
            QStringLiteral("get_context"),
            QStringLiteral("get_domain_guide"),
            QStringLiteral("read_document_content"),
            QStringLiteral("inspect_document_images"),
            QStringLiteral("inspect_word_structure"),
            QStringLiteral("inspect_excel_structure"),
            QStringLiteral("inspect_dwg"),
            QStringLiteral("engineering_calc"),
            QStringLiteral("run_engineering_calc"),
            QStringLiteral("ask_user_options"),
            QStringLiteral("web_search"),
            QStringLiteral("search_web_images"),
            QStringLiteral("fetch_web_page")
        };
        for (IAiToolProvider *p : mProviders) {
            if (!p) continue;
            for (const QString &t : p->coreToolNames()) {
                mCoreTools.insert(t);
            }
        }
        const QStringList gIds = AiAgentService::allToolGroupIds();
        for (const QString &gid : gIds) {
            Q_UNUSED(gid);
        }
    } else {
        mDefinitions = AiAgentService::coreToolDefinitions();
    }

    for (const QJsonValue &v : mDefinitions) {
        const QJsonObject def = v.toObject();
        const QString name = def.value(QStringLiteral("name")).toString();
        if (name.isEmpty()) continue;
        mDefByName.insert(name, def);
        for (const QString &gid : AiAgentService::groupsContainingTool(name)) {
            mGroups[gid].insert(name);
        }
    }
    for (IAiToolProvider *p : mProviders) {
        if (!p) continue;
        const QHash<QString, QSet<QString>> pg = p->toolGroups();
        for (auto it = pg.constBegin(); it != pg.constEnd(); ++it) {
            mGroups[it.key()].unite(it.value());
        }
    }
}

bool AiToolCatalog::hasTool(const QString &toolName) const
{
    return mDefByName.contains(toolName);
}

QJsonObject AiToolCatalog::definitionFor(const QString &toolName) const
{
    return mDefByName.value(toolName);
}

QSet<QString> AiToolCatalog::detectGroups(const QString &userMessage,
                                          const QStringList &attachedExtensions,
                                          bool readOnlyAttachment) const
{
    QSet<QString> groups = AiAgentService::detectToolGroupsForContext(userMessage, attachedExtensions);
    for (IAiToolProvider *p : mProviders) {
        if (!p) continue;
        groups.unite(p->detectToolGroups(userMessage.toLower(), attachedExtensions));
    }

    // Check DWG attachments cleanly: read-only DWG attachment activates dwg_analysis, NEVER dwg_edit
    bool hasCadAttachment = false;
    for (const QString &ext : attachedExtensions) {
        const QString e = ext.trimmed().toLower();
        if (e == QLatin1String("dwg") || e == QLatin1String("dxf") || e == QLatin1String(".dwg") || e == QLatin1String(".dxf")) {
            hasCadAttachment = true;
            break;
        }
    }
    if (hasCadAttachment) {
        groups.insert(QStringLiteral("dwg_analysis"));
        if (readOnlyAttachment) {
            groups.remove(QStringLiteral("dwg_edit"));
        }
    }
    return groups;
}

bool AiToolCatalog::isToolActive(const QString &toolName,
                                 AiToolScope scope,
                                 const QSet<QString> &activeGroups) const
{
    if (!mDefByName.contains(toolName)) {
        return false;
    }
    if (scope == AiToolScope::All) {
        return true;
    }
    if (mCoreTools.contains(toolName)) {
        return true;
    }
    for (const QString &gid : activeGroups) {
        if (mGroups.value(gid).contains(toolName)) {
            return true;
        }
    }
    return false;
}

QJsonArray AiToolCatalog::openAiDefinitions(bool compact,
                                            AiToolScope scope,
                                            const QSet<QString> &activeGroups) const
{
    if (mService) {
        if (scope == AiToolScope::Auto) {
            return mService->openAiToolDefinitionsForGroups(compact, activeGroups);
        }
        return mService->openAiToolDefinitions(compact, AiToolScope::All);
    }
    return {};
}

QList<QStringList> AiToolCatalog::mutualExclusionGroupsForTool(const QString &toolName)
{
    Q_UNUSED(toolName);
    return {
        {QStringLiteral("plot_id"), QStringLiteral("file_path")}
    };
}

AiToolCatalogValidation AiToolCatalog::validateInvocation(const QString &toolName,
                                                          const QJsonObject &rawArgs,
                                                          AiToolScope scope,
                                                          const QSet<QString> &activeGroups) const
{
    AiToolCatalogValidation res;
    if (!mDefByName.contains(toolName)) {
        res.ok = false;
        res.denialCode = QStringLiteral("unknown_tool");
        res.error = QStringLiteral("Инструмент '%1' не зарегистрирован в каталоге запуска.").arg(toolName);
        return res;
    }

    if (!isToolActive(toolName, scope, activeGroups)) {
        res.ok = false;
        res.denialCode = QStringLiteral("tool_not_active_in_run");
        res.error = QStringLiteral(
            "Инструмент '%1' не активирован в текущем наборе групп запуска (сначала вызовите enable_tool_group).")
            .arg(toolName);
        return res;
    }

    res.normalizedArgs = AiAgentService::normalizeToolArguments(toolName, rawArgs);
    const QJsonObject def = mDefByName.value(toolName);
    const QJsonObject schema = def.value(QStringLiteral("inputSchema")).toObject();

    // 0. Unknown top-level argument diagnostics with Levenshtein suggestions
    const AiAgentService::AiUnknownArgsValidation uCheck =
        AiAgentService::validateTopLevelArguments(toolName, res.normalizedArgs, schema);
    if (!uCheck.ok) {
        res.ok = false;
        res.denialCode = QStringLiteral("unknown_argument");
        res.error = uCheck.error;
        return res;
    }

    // 1. Required fields check
    for (const QJsonValue &rv : schema.value(QStringLiteral("required")).toArray()) {
        const QString reqKey = rv.toString();
        if (!reqKey.isEmpty() && !res.normalizedArgs.contains(reqKey)) {
            res.ok = false;
            res.denialCode = QStringLiteral("schema_validation_failed");
            res.error = QStringLiteral("В параметрах инструмента '%1' отсутствует обязательное поле '%2'.")
                            .arg(toolName, reqKey);
            return res;
        }
    }

    // 2. Property type & enum validation (supporting custom schema `x_mutually_exclusive`)
    const QJsonObject props = schema.value(QStringLiteral("properties")).toObject();
    for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
        const QString key = it.key();
        if (!res.normalizedArgs.contains(key)) continue;
        const QJsonValue val = res.normalizedArgs.value(key);
        if (val.isNull()) continue;

        const QJsonObject propSchema = it.value().toObject();
        const QString expectedType = propSchema.value(QStringLiteral("type")).toString();
        if (!matchesJsonSchemaType(val, expectedType)) {
            res.ok = false;
            res.denialCode = QStringLiteral("schema_validation_failed");
            res.error = QStringLiteral("Параметр '%1.%2' имеет неверный тип (ожидался %3).")
                            .arg(toolName, key, expectedType);
            return res;
        }
        if (propSchema.contains(QStringLiteral("enum"))) {
            const QJsonArray allowed = propSchema.value(QStringLiteral("enum")).toArray();
            if (!allowed.isEmpty() && !allowed.contains(val)) {
                res.ok = false;
                res.denialCode = QStringLiteral("schema_validation_failed");
                res.error = QStringLiteral("Недопустимое значение enum для параметра '%1.%2'.")
                                .arg(toolName, key);
                return res;
            }
        }
    }

    // 3. Mutual exclusion checks (tool-declared `x_mutually_exclusive` + standard locator mutexes)
    QList<QStringList> mutexGroups = mutualExclusionGroupsForTool(toolName);
    for (const QJsonValue &mg : schema.value(QStringLiteral("x_mutually_exclusive")).toArray()) {
        QStringList g;
        for (const QJsonValue &kv : mg.toArray()) g << kv.toString();
        if (g.size() >= 2) mutexGroups.append(g);
    }
    for (const QStringList &mg : mutexGroups) {
        QStringList presentKeys;
        for (const QString &k : mg) {
            if (props.contains(k) && res.normalizedArgs.contains(k) && isMeaningfullySet(res.normalizedArgs.value(k))) {
                presentKeys << k;
            }
        }
        if (presentKeys.size() > 1) {
            res.ok = false;
            res.denialCode = QStringLiteral("schema_validation_failed");
            res.error = QStringLiteral("Взаимоисключающие параметры для '%1': [%2]. Укажите только один.")
                            .arg(toolName, presentKeys.join(QStringLiteral(", ")));
            return res;
        }
    }

    return res;
}

bool AiToolCatalog::isHeavyBackgroundTool(const QString &toolName) const
{
    for (IAiToolProvider *p : mProviders) {
        if (p && p->isHeavyBackgroundTool(toolName)) {
            return true;
        }
    }
    return AiAgentService::isHeavyBackgroundTool(toolName);
}

QJsonObject AiToolCatalog::executeBackgroundTask(const AiBackgroundToolTask &task,
                                                 const AiRunContext &runCtx) const
{
    QString code, reason;
    if (!runCtx.validate(&code, &reason)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("denied"), true},
            {QStringLiteral("denial_code"), code},
            {QStringLiteral("error"), reason}
        };
    }

    const AiScopedRunContext scopedRun(runCtx);
    if (!task.ownerProviderId.isEmpty()) {
        for (IAiToolProvider *p : mProviders) {
            if (p && p->providerId() == task.ownerProviderId && p->isHeavyBackgroundTool(task.toolName)) {
                return p->executeBackgroundTool(task.toolName, task.workerArgs);
            }
        }
    }
    return AiAgentService::executeBackgroundTool(task.toolName, task.workerArgs, runCtx);
}

QList<AiProviderSchemaIssue> AiToolCatalog::lintProviderSchemas(const QJsonArray &toolDefs)
{
    QList<AiProviderSchemaIssue> issues;
    for (const QJsonValue &v : toolDefs) {
        const QJsonObject def = v.toObject();
        const QString name = def.value(QStringLiteral("name")).toString().trimmed();
        if (name.isEmpty()) {
            issues.append({QStringLiteral("common"), QString(), QStringLiteral("Отсутствует имя инструмента name.")});
            continue;
        }
        if (def.value(QStringLiteral("description")).toString().trimmed().isEmpty()) {
            issues.append({QStringLiteral("common"), name, QStringLiteral("Пустое описание description.")});
        }
        const QJsonObject inputSchema = def.contains(QStringLiteral("inputSchema"))
            ? def.value(QStringLiteral("inputSchema")).toObject()
            : def.value(QStringLiteral("function")).toObject().value(QStringLiteral("parameters")).toObject();
        if (inputSchema.value(QStringLiteral("type")).toString() != QLatin1String("object")) {
            issues.append({QStringLiteral("openai"), name, QStringLiteral("Корневой тип схемы параметров должен быть 'object'.")});
        }
        if (!inputSchema.contains(QStringLiteral("properties")) || !inputSchema.value(QStringLiteral("properties")).isObject()) {
            issues.append({QStringLiteral("anthropic"), name, QStringLiteral("В схеме параметров отсутствует объект properties.")});
        }
        const QJsonObject props = inputSchema.value(QStringLiteral("properties")).toObject();
        for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
            const QJsonObject po = it.value().toObject();
            if (po.value(QStringLiteral("type")).toString() == QLatin1String("array") &&
                !po.contains(QStringLiteral("items"))) {
                issues.append({QStringLiteral("openai"), name,
                               QStringLiteral("Для массива '%1' отсутствует описание items.").arg(it.key())});
            }
            if (po.contains(QStringLiteral("enum")) && po.value(QStringLiteral("enum")).toArray().isEmpty()) {
                issues.append({QStringLiteral("anthropic"), name,
                               QStringLiteral("Пустой список enum у параметра '%1'.").arg(it.key())});
            }
        }
    }
    return issues;
}
