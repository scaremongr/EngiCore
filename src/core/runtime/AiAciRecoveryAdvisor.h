#ifndef AIACIRECOVERYADVISOR_H
#define AIACIRECOVERYADVISOR_H

#include "AiCore_global.h"

#include <QJsonObject>
#include <QString>
#include <QStringList>

/// Deterministic self-recovery diagnosis for LLM tool failures or zero-match queries.
struct AICORE_EXPORT AiAciRecoveryAdvice {
    bool hasAdvice = false;
    QString failureKind;     // "file_not_found" | "sheet_not_found" | "layer_empty_or_not_found" | "handle_not_found" | "entity_not_found" | "invalid_cell_range" | "invalid_scale"
    QString recoveryHint;
    QJsonObject suggestedFixArgs;
    QStringList candidates;
    qint64 elapsedMs = 0;

    QJsonObject toJson() const;
};

/// Fast (<5 ms with cached graph) deterministic recovery advisor that inspects the real file
/// or AiProjectSemanticGraph when a tool returns an error or 0 matches, producing a compact
/// `recovery_hint` and `suggested_fix_args` so 14B-32B local models self-correct in 1 turn.
class AICORE_EXPORT AiAciRecoveryAdvisor
{
public:
    static AiAciRecoveryAdvice advise(const QString &toolName,
                                      const QJsonObject &arguments,
                                      const QJsonObject &toolResult,
                                      const QString &workspaceDir = QString(),
                                      const QString &graphDbPath = QString());

    /// Non-destructively attaches `recovery_hint` and `suggested_fix_args` to `toolResult`
    /// when the tool failed or returned 0 matches and a concrete recovery candidate exists.
    static QJsonObject enrichToolResultIfNeeded(const QString &toolName,
                                                const QJsonObject &arguments,
                                                const QJsonObject &toolResult,
                                                const QString &workspaceDir = QString(),
                                                const QString &graphDbPath = QString());
};

#endif // AIACIRECOVERYADVISOR_H
