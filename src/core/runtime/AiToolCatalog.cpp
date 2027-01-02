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
    } else {
        mDefinitions = AiAgentService::coreToolDefinitions();
    }
    mCoreTools = AiAgentService::progressiveCoreToolNames(mProviders);
    mGroups = AiAgentService::toolGroupsMap(mProviders);

    for (const QJsonValue &v : mDefinitions) {
        const QJsonObject def = v.toObject();
        const QString name = def.value(QStringLiteral("name")).toString();
        if (name.isEmpty()) continue;
        mDefByName.insert(name, def);
        if (name == QLatin1String("inspect_word_structure")) {
            mGroups[QStringLiteral("word")].insert(name);
        } else if (name == QLatin1String("inspect_excel_structure")) {
            mGroups[QStringLiteral("excel")].insert(name);
        } else if (name == QLatin1String("inspect_dwg")) {
            mGroups[QStringLiteral("dwg_analysis")].insert(name);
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

QStringList AiToolCatalog::groupsForTool(const QString &toolName) const
{
    QStringList out;
    for (auto it = mGroups.constBegin(); it != mGroups.constEnd(); ++it) {
        if (it.key() == QLatin1String("dwg_editing")) continue; // alias of dwg_edit
        if (it.value().contains(toolName)) {
            out.append(it.key());
        }
    }
    if (out.isEmpty() && mGroups.value(QStringLiteral("dwg_editing")).contains(toolName)) {
        out.append(QStringLiteral("dwg_edit"));
    }
    out.sort();
    return out;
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
    const QString canonical = mDefByName.value(toolName).value(QStringLiteral("hiddenAliasOf")).toString().trimmed();
    if (mCoreTools.contains(toolName) || (!canonical.isEmpty() && mCoreTools.contains(canonical))) {
        return true;
    }
    for (const QString &gid : activeGroups) {
        const QSet<QString> &grpTools = mGroups.value(gid);
        if (grpTools.contains(toolName) || (!canonical.isEmpty() && grpTools.contains(canonical))) {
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
    static const QSet<QString> kHostUploadTools = {
        QStringLiteral("load_document_file"),
        QStringLiteral("create_document_version"),
        QStringLiteral("upload_plot_file"),
        QStringLiteral("attach_plot_add_file")
    };
    if (kHostUploadTools.contains(toolName)) {
        return {};
    }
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
        QStringList similar;
        for (const QString &name : AiAgentService::suggestSimilarToolNames(toolName, 8)) {
            if (mDefByName.contains(name) && similar.size() < 5) similar << name;
        }
        if (!similar.isEmpty()) {
            res.error += QStringLiteral(" Похожие инструменты: %1. Повтори вызов с точным именем.").arg(similar.join(QStringLiteral(", ")));
        }
        return res;
    }

    if (!isToolActive(toolName, scope, activeGroups)) {
        res.ok = false;
        res.denialCode = QStringLiteral("tool_not_active_in_run");
        res.suggestedGroups = groupsForTool(toolName);
        const QString groupsHint = res.suggestedGroups.isEmpty()
            ? QStringLiteral("вызовите enable_tool_group / request_tool_group")
            : QStringLiteral("вызовите enable_tool_group / request_tool_group с groups=[\"%1\"]")
                  .arg(res.suggestedGroups.join(QStringLiteral("\", \"")));
        res.error = QStringLiteral(
            "Инструмент '%1' не активирован в текущем наборе групп запуска (%2).")
            .arg(toolName, groupsHint);
        return res;
    }

    const QJsonObject def = mDefByName.value(toolName);
    const QJsonObject schema = def.value(QStringLiteral("inputSchema")).toObject();
    res.normalizedArgs = AiAgentService::normalizeToolArguments(
        toolName, rawArgs, nullptr, schema.value(QStringLiteral("properties")).toObject());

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
                QStringList values;
                for (const QJsonValue &a : allowed) values << a.toVariant().toString();
                res.error = QStringLiteral("Недопустимое значение enum для параметра '%1.%2'. Допустимые значения: %3.")
                                .arg(toolName, key, values.join(QStringLiteral(", ")));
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
        const QJsonObject raw = v.toObject();
        const bool wrapped = raw.value(QStringLiteral("function")).isObject();
        const QJsonObject def = wrapped ? raw.value(QStringLiteral("function")).toObject() : raw;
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
            : def.value(QStringLiteral("parameters")).toObject();
        if (inputSchema.value(QStringLiteral("type")).toString() != QLatin1String("object")) {
            issues.append({QStringLiteral("openai"), name, QStringLiteral("Корневой тип схемы параметров должен быть 'object'.")});
        }
        if (!inputSchema.contains(QStringLiteral("properties")) || !inputSchema.value(QStringLiteral("properties")).isObject()) {
            issues.append({QStringLiteral("anthropic"), name, QStringLiteral("В схеме параметров отсутствует объект properties.")});
        }
        const QJsonObject props = inputSchema.value(QStringLiteral("properties")).toObject();
        for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
            const QJsonObject po = it.value().toObject();
            const QString pType = po.value(QStringLiteral("type")).toString();
            if (pType == QLatin1String("array") && !po.contains(QStringLiteral("items"))) {
                issues.append({QStringLiteral("openai"), name,
                               QStringLiteral("Для массива '%1' отсутствует описание items.").arg(it.key())});
            }
            if (pType == QLatin1String("array") && po.value(QStringLiteral("items")).isObject()) {
                const QJsonObject itemsObj = po.value(QStringLiteral("items")).toObject();
                if (itemsObj.value(QStringLiteral("type")).toString().isEmpty() &&
                    !itemsObj.contains(QStringLiteral("anyOf")) &&
                    !itemsObj.contains(QStringLiteral("oneOf"))) {
                    issues.append({QStringLiteral("gemini"), name,
                                   QStringLiteral("Элемент массива '%1.items' должен указывать type или anyOf.").arg(it.key())});
                }
            }
            if (po.contains(QStringLiteral("enum")) && po.value(QStringLiteral("enum")).toArray().isEmpty()) {
                issues.append({QStringLiteral("anthropic"), name,
                               QStringLiteral("Пустой список enum у параметра '%1'.").arg(it.key())});
            }
            if (po.contains(QStringLiteral("anyOf")) && po.value(QStringLiteral("anyOf")).toArray().isEmpty()) {
                issues.append({QStringLiteral("gemini"), name,
                               QStringLiteral("Пустой список anyOf у параметра '%1'.").arg(it.key())});
            }
        }
    }
    return issues;
}
