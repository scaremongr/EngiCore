#ifndef AICONTEXTBUDGETMANAGER_H
#define AICONTEXTBUDGETMANAGER_H

#include "AiContextCompactor.h"
#include "AiCore_global.h"
#include "contracts/AiCoreContracts.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

/// Measured token/byte budget across system prompt, actual serialized tool schemas,
/// and conversation messages (replaces fixed schema overhead assumptions) (AG04).
struct AICORE_EXPORT AiMeasuredContextBudget {
    qint64 systemPromptBytes = 0;
    int systemPromptTokens = 0;

    qint64 toolSchemasBytes = 0;
    int toolSchemasCount = 0;
    int toolSchemasTokens = 0;

    qint64 messagesBytes = 0;
    int messagesCount = 0;
    int messagesTokens = 0;

    qint64 totalBytes = 0;
    int totalTokens = 0;
    int contextWindowTokens = 128000;
    int utilizationPercent = 0;

    bool exceedsPercent(int thresholdPercent = 82) const;
    QJsonObject toJson() const;
};

/// Lossless digest of active run state preserved across aggressive history compaction (AG04).
struct AICORE_EXPORT AiWorkingContextDigest {
    QList<AiDocumentRef> activeDocuments;
    QStringList activeDraftIds;
    QList<AiDocumentLocator> locators;
    QStringList invalidatedLocatorReasons;
    QStringList openQuestions;
    QString initialUserBrief;
    QStringList userRequirementsTrail;
    QString latestUserCorrection;
    AiEngineeringFactsLedger factsLedger;
    QJsonArray recentMessages;

    QString toSummaryBlock() const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiWorkingContextDigest &out);
};

/// Result of resolving an object/document/draft reference strictly from local working state (AG04).
struct AICORE_EXPORT AiLocalRefResolution {
    bool found = false;
    QString kind; // "document" | "locator" | "draft" | ""
    AiDocumentRef documentRef;
    AiDocumentLocator locator;
    QString draftId;
    QString resolvedSummary;
};

/// Result of budget-triggered or forced lossless compaction (AG04).
struct AICORE_EXPORT AiContextCompactionResult {
    bool compacted = false;
    int tokensBefore = 0;
    int tokensAfter = 0;
    int removedMessages = 0;
    int preservedTailCount = 0;
    bool balancedToolPairsVerified = false;
    AiWorkingContextDigest digest;
    QJsonArray messages;
};

/// Measures actual serialized tool schemas + prompt + history and compacts long histories
/// while preserving active revisions, draft IDs, object locators (handle/GlobalId),
/// open questions, latest user correction, and balanced tool call/result pairs (AG04).
class AICORE_EXPORT AiContextBudgetManager
{
public:
    static int estimateTextTokens(const QString &text);

    static AiMeasuredContextBudget measureBudget(const QString &systemPrompt,
                                                 const QJsonArray &activeToolDefs,
                                                 const QJsonArray &messages,
                                                 int contextWindowTokens = 128000);

    static void updateDigestFromMessages(const QJsonArray &messages,
                                         AiWorkingContextDigest &digestInOut);

    /// Updates/inserts `newDocRef` revision in `digestInOut` and invalidates any locators
    /// bound to an older revision/SHA-256 of the same document. Returns count invalidated.
    static int updateActiveDocumentRevision(AiWorkingContextDigest &digestInOut,
                                            const AiDocumentRef &newDocRef);

    /// Resolves a document logicalId/path/#id, draft ID, DWG handle, or IFC GlobalId locally.
    static AiLocalRefResolution resolveLocalRef(const QString &refQuery,
                                                const AiWorkingContextDigest &digest);

    /// Verifies that every `assistant` message's `tool_calls` are immediately answered by
    /// matching `tool` (`tool_call_id`) messages and that no orphan `tool` messages exist.
    static bool areToolPairsBalanced(const QJsonArray &messages, QString *reasonOut = nullptr);

    /// Compacts `messages` if total tokens exceed soft budget (or `forceCompact == true`),
    /// preserving the digest summary block, latest user correction, and balanced tool pairs.
    static AiContextCompactionResult compactPreservingWorkingState(
        const QJsonArray &messages,
        const AiWorkingContextDigest &digest,
        int contextWindowTokens,
        int measuredToolSchemaTokens,
        int keepTailMessages = 6,
        bool forceCompact = false);
};

#endif // AICONTEXTBUDGETMANAGER_H
