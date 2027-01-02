#ifndef AICONTEXTCOMPACTOR_H
#define AICONTEXTCOMPACTOR_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

enum class AiCompactionAction {
    None = 0,
    Tier1Surgical, // 70..82% of model window: drop old vision base64 & noisy listings, keep docs/facts intact
    Tier2Semantic  // >82% of model window (or manual / overflow): LLM structured engineering handoff summary
};

struct AiContextUsage {
    int estimatedTokens = 0;
    int contextWindowTokens = 128000;
    int percent = 0;
    AiCompactionAction recommendedAction = AiCompactionAction::None;
};

struct AiPruneStats {
    bool changed = false;
    int imagesStripped = 0;
    int noisyToolsPruned = 0;
    int duplicateReadsPruned = 0;
    int tokensBefore = 0;
    int tokensAfter = 0;
};

struct AiToolSpillResult {
    bool spilled = false;
    QString contentForHistory;
    QString spillFilePath;
    QString spillId;
    int originalChars = 0;
    int omittedChars = 0;
};

/// Non-volatile structured engineering facts preserved across Tier-1/Tier-2/fallback compaction (W3-06).
struct AICORE_EXPORT AiEngineeringFactsLedger {
    struct ActiveFileFact {
        QString path;
        QString sha256;
        QString kind;
    };

    QList<ActiveFileFact> activeFiles;
    QStringList axesAndDatums;
    QStringList dwgExtentsAndSheets;
    QStringList recentHandles;
    QStringList excelSheetsAndRanges;
    QStringList wordTablesAndSections;
    QStringList calcConstants;
    QStringList spillIds;

    bool isEmpty() const;
    void mergeFrom(const AiEngineeringFactsLedger &other);
    QString toPinnedMarkdown(int maxChars = 4000) const;
    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, AiEngineeringFactsLedger &out);
    static AiEngineeringFactsLedger extractFromMessages(const QJsonArray &messages, int endIndex = -1);
};

/// Adaptive 3-tier context manager for long engineering dialogues:
///  - Tier 0 (<70% of model window): untouched verbatim history (preserves Prompt Caching & full fidelity).
///  - Tier 1 (70..82%): surgical pruning of old Vision base64 payloads, failed/noisy tool listings,
///    and superseded duplicate document reads — NEVER touches unique read documents or recent turns.
///  - Tier 2 (>82%, manual compact, or context_length_exceeded recovery): builds a structured Russian
///    engineering handoff prompt for the LLM itself to summarize older history while preserving every
///    ID, cipher, number, finding, and list of already-read docs; includes structured deterministic fallback.
class AICORE_EXPORT AiContextCompactor
{
public:
    static constexpr int kTier1ThresholdPercent = 70;
    static constexpr int kTier2ThresholdPercent = 82;
    static constexpr int kAutoCompactionSoftBudgetCap = 300000;

    static int effectiveAutoCompactionBudget(int contextWindowTokens);
    static int estimateSingleMessageTokens(const QJsonObject &msg);
    static int estimateMessagesTokens(const QJsonArray &messages,
                                      int lastKnownPromptTokens = 0,
                                      int msgCountAtLastPrompt = 0);

    static AiContextUsage assessUsage(const QJsonArray &messages,
                                      int contextWindowTokens,
                                      int lastKnownPromptTokens = 0,
                                      int msgCountAtLastPrompt = 0);

    static AiPruneStats applyTier1SurgicalPrune(QJsonArray &messages, int keepTail = 12);

    /// Deterministic UTF-16-safe head+tail pruner for oversized historical tool results BEFORE invoking LLM compaction.
    /// Never splits assistant(tool_calls)->tool pairing and leaves the most recent `keepTail` messages untouched.
    static AiPruneStats pruneOversizedToolResults(QJsonArray &messages,
                                                  int keepTail = 8,
                                                  int thresholdChars = 6000,
                                                  int headChars = 3500,
                                                  int tailChars = 2000);

    /// Lossless spill-to-disk for oversized tool outputs: saves full verbatim UTF-8 content to `spillDir`
    /// and returns a head+tail preview JSON containing `spill_file_path` so totals/errors at the tail are never lost.
    static AiToolSpillResult spillOversizedToolResult(const QString &toolName,
                                                      const QString &rawContent,
                                                      int maxInlineChars,
                                                      const QString &spillDir,
                                                      const QString &callId = QString());

    /// QUOTA03: deterministic compact digest of a large tool response for chat history.
    /// Direct tool responses stay full for programmatic consumers; this only builds the
    /// history copy (plot style inspect, extract_dwg_data, etransmit, twin package builder).
    static QString compactToolResultForHistory(const QString &toolName,
                                               const QString &rawContent,
                                               int maxChars = 32000);

    /// Computes a safe split index in [2 .. messages.size()-1] that never splits an assistant(tool_calls)->tool group.
    /// Returns -1 if the conversation is too short to split safely.
    static int findSafeSplitIndex(const QJsonArray &messages, int keepTail = 8);

    /// Builds a 2-message (system + user) request asking the LLM to synthesize a lossless engineering handoff summary
    /// of messages[1 .. splitIndex-1]. Returns empty array if history is too short to compact.
    static QJsonArray buildSemanticCompactionRequest(const QJsonArray &messages,
                                                     int keepTail = 8,
                                                     int *outSplitIndex = nullptr);

    /// KV-cache-friendly compaction request: reproduces messages[0 .. splitIndex-1] verbatim so the
    /// provider's warm prefix cache is reused, then appends a single user checkpoint instruction.
    static QJsonArray buildCacheFriendlyCompactionRequest(const QJsonArray &messages,
                                                          int keepTail = 8,
                                                          int *outSplitIndex = nullptr);

    /// Replaces messages[1 .. splitIndex-1] with the LLM-generated structured summary, keeping system prompt & tail verbatim.
    static QJsonArray applySemanticSummary(const QJsonArray &messages,
                                           int splitIndex,
                                           const QString &summaryMarkdown);

    /// Extracts the pinned original engineer brief verbatim (skipping synthetic summaries/digests/vision turns).
    static QString extractPinnedInitialBrief(const QJsonArray &messages, int endIndex = -1);

    /// Extracts the newest prior semantic summary body if present in messages[1 .. endIndex-1].
    static QString extractLatestPriorSummary(const QJsonArray &messages, int endIndex = -1);

    /// Builds a single role="user" handoff message combining pinned brief, prior semantic summary, and working digest.
    static QJsonObject buildUnifiedHandoffUserMessage(const QString &pinnedBrief,
                                                      const QString &priorSemanticSummary,
                                                      const QString &workingDigestBlock);

    /// Deterministic offline fallback preserving key IDs, paths, user goals, and assistant conclusions.
    static bool applyDeterministicFallbackDigest(QJsonArray &messages, int keepTail = 8);

    /// Detects provider error messages indicating context window overflow.
    static bool isContextOverflowError(const QString &errorText);

    /// Detects leaked English/XML chain-of-thought meta-commentary returned instead of a real compaction summary.
    static bool looksLikeLeakedReasoning(const QString &summaryText);

    struct ReasoningLoopInfo {
        bool loopDetected = false;
        bool isHardCapOnly = false;
        QString reason;
        int originalChars = 0;
        int loopStartHint = -1;
    };

    /// Fast pure-C++ real-time detector for DeepSeek/reasoning-model Chain-of-Thought loops
    /// (cyclic tail repetition, repeated thought blocks, low 4-gram diversity churn, or runaway cap).
    /// Designed for zero false positives on legitimate long engineering calculations / complex CAD scripts.
    static ReasoningLoopInfo detectReasoningLoop(const QString &reasoning, int maxSafeChars = 120000);

    /// Strips any repeating/looped tail from interrupted reasoning and extracts a clean, compact
    /// engineering handoff excerpt (head plan + latest unique pre-loop conclusions, capped to maxChars).
    static QString extractUsefulReasoningExcerpt(const QString &rawReasoning,
                                                 int maxChars = 6000,
                                                 int *removedLoopCharsOut = nullptr);
};

#endif // AICONTEXTCOMPACTOR_H
