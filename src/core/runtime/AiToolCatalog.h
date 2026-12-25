#ifndef AITOOLCATALOG_H
#define AITOOLCATALOG_H

#include "AiAgentService.h"
#include "AiCore_global.h"
#include "AiHostBridge.h"
#include "runtime/AiRunContext.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

/// Result of per-run active-tool & schema validation prior to tool execution (AG03).
struct AICORE_EXPORT AiToolCatalogValidation {
    bool ok = true;
    QString denialCode;
    QString error;
    QJsonObject normalizedArgs;
    QStringList suggestedGroups;
};

/// Provider compatibility lint issue (OpenAI / Anthropic JSON-schema constraints) (AG03).
struct AICORE_EXPORT AiProviderSchemaIssue {
    QString providerTarget; // "openai" | "anthropic" | "common"
    QString toolName;
    QString message;
};

/// Per-run immutable/explicit tool catalog uniting universal tools, instance-local
/// IAiToolProviders, attachment-aware group discovery, active-tool gating, argument
/// schema validation, and local-provider background execution routing (AG03).
class AICORE_EXPORT AiToolCatalog
{
public:
    explicit AiToolCatalog(AiAgentService *service);

    void refreshFromService();

    QList<IAiToolProvider *> providers() const { return mProviders; }
    QJsonArray allDefinitions() const { return mDefinitions; }
    bool hasTool(const QString &toolName) const;
    QJsonObject definitionFor(const QString &toolName) const;
    QStringList groupsForTool(const QString &toolName) const;

    /// Detects active groups from user prompt & attachments. When `readOnlyAttachment` is true,
    /// read-only CAD files activate `dwg_analysis` and explicitly exclude `dwg_edit`.
    QSet<QString> detectGroups(const QString &userMessage,
                               const QStringList &attachedExtensions = QStringList(),
                               bool readOnlyAttachment = true) const;

    /// Returns true if `toolName` is permitted under `scope` and `activeGroups` for this run.
    bool isToolActive(const QString &toolName,
                      AiToolScope scope,
                      const QSet<QString> &activeGroups) const;

    /// Filters definitions for the LLM according to `scope` and `activeGroups`.
    QJsonArray openAiDefinitions(bool compact,
                                 AiToolScope scope,
                                 const QSet<QString> &activeGroups) const;

    /// Validates active-group membership, required fields, JSON types, enums, and
    /// mutual-exclusion constraints before invoking the executor.
    AiToolCatalogValidation validateInvocation(const QString &toolName,
                                               const QJsonObject &rawArgs,
                                               AiToolScope scope,
                                               const QSet<QString> &activeGroups) const;

    /// Background routing supporting BOTH global and instance-local IAiToolProviders.
    bool isHeavyBackgroundTool(const QString &toolName) const;
    QJsonObject executeBackgroundTask(const AiBackgroundToolTask &task,
                                      const AiRunContext &runCtx) const;

    /// Separately lints provider tool schemas for OpenAI / Anthropic compatibility.
    static QList<AiProviderSchemaIssue> lintProviderSchemas(const QJsonArray &toolDefs);

    /// Mutual-exclusion argument groups per tool (returns list of mutually exclusive key tuples).
    static QList<QStringList> mutualExclusionGroupsForTool(const QString &toolName);

private:
    AiAgentService *mService = nullptr;
    QList<IAiToolProvider *> mProviders;
    QJsonArray mDefinitions;
    QHash<QString, QJsonObject> mDefByName;
    QHash<QString, QSet<QString>> mGroups;
    QSet<QString> mCoreTools;
};

#endif // AITOOLCATALOG_H
