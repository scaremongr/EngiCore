#ifndef AISESSIONDELIVERABLES_H
#define AISESSIONDELIVERABLES_H

#include "AiCore_global.h"

#include <QJsonArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>

/// A single immutable revision stored inside a logical deliverable slot.
struct AICORE_EXPORT AiDeliverableRevision
{
    QString filePath;        // Clean absolute path on disk
    QString label;           // Clean human-readable label (or file name)
    qint64 sizeBytes = 0;
    int versionNum = 1;
    QString sourceTool;      // Tool that produced this revision
    QString sourceInputPath; // Canonical input file edited/derived from (if any)
    QString updatedAtIso;    // UTC ISO-8601 timestamp
};

/// A single logical user-facing deliverable in a chat session (e.g. "Пояснительная записка" or "Альбом PDF").
/// Every iterative edit/regeneration updates `current` and pushes the previous version into `history`,
/// so UI bars and preview panes NEVER accumulate 10 intermediate drafts.
struct AICORE_EXPORT AiDeliverableSlot
{
    QString slotId;        // Stable slot ID: "doc_1", "doc_2", ...
    QString kind;          // Lowercase extension: docx, pdf, xlsx, dwg, dxf, ifc, md, ...
    QString title;         // Human title
    QString targetKey;     // Canonical logical identity ("plot:123", "local:...", "album:...", "derived_from:doc_1")
    AiDeliverableRevision current;
    QList<AiDeliverableRevision> history; // Superseded revisions (oldest -> newest)
    int lastUpdatedTurn = 0;
};

/// Input descriptor for publishing/updating a deliverable inside AiSessionDeliverables.
struct AICORE_EXPORT AiDeliverablePublishInput
{
    QString filePath;
    QString label;
    QString kind;
    qint64 sizeBytes = 0;
    QString targetKey;
    QString sourceTool;
    QString sourceInputPath;
    QString explicitSlotId;       // Explicit deliverable_slot_id provided by the agent/tool
    QString explicitReplacesFile; // Explicit replaces_file path/name provided by the agent/tool
    QStringList extraSupersedeKeys;
    int turnIndex = 0;
};

/// Result of publishing a single deliverable into the session registry.
struct AICORE_EXPORT AiDeliverablePublishResult
{
    QString slotId;
    int versionNum = 1;
    bool updatedExisting = false;
    QStringList supersededFilePaths; // Paths of older revisions in this slot
};

/// Single Source of Truth for all final deliverables of an AI chat session.
/// Both the pinned Deliverables bar and the side AiArtifactPreviewPane MUST read exclusively
/// from this registry (never directly from raw tool logs or scattered transcript cards).
class AICORE_EXPORT AiSessionDeliverables
{
public:
    AiSessionDeliverables() = default;

    void clear();
    bool isEmpty() const { return mSlots.isEmpty(); }
    int slotCount() const { return mSlots.size(); }

    /// Publish or update a single deliverable file into its logical slot.
    AiDeliverablePublishResult publish(const AiDeliverablePublishInput &input);

    /// Publish a batch of outputs produced by one tool call (sibling kinds like .docx + .pdf
    /// never clobber each other; same-kind re-renders cleanly update their slot).
    QList<AiDeliverablePublishResult> publishBatch(const QList<AiDeliverablePublishInput> &inputs);

    /// Active (final) slots ordered newest-updated first, optionally filtering to files existing on disk.
    QList<AiDeliverableSlot> activeSlots(bool existingOnly = true) const;

    /// Canonical list of (absolutePath, displayLabel) for AiArtifactPreviewPane and activeSessionFilesChanged.
    /// Guaranteed to match activeSlots(true) 1-to-1.
    QList<QPair<QString, QString>> activeFilePairs(int maxCount = 24, bool existingOnly = true) const;

    /// Lookup helpers
    const AiDeliverableSlot *findSlotById(const QString &slotId) const;
    QString findSlotIdByFilePath(const QString &filePath) const;
    QString findTargetKeyByFilePath(const QString &filePath) const;

    /// Total number of superseded intermediate revisions across all slots.
    int totalSupersededCount() const;

    /// Compact Russian runtime context block injected into the LLM prompt so the agent
    /// explicitly knows active deliverable_slot_id values when revising or renaming documents.
    QString buildPromptContextBlock() const;

    /// Runtime anomaly detector (e.g. suspicious accumulation of >3 active same-kind slots
    /// without distinct plot IDs). Returns human-readable diagnostic messages (empty = healthy).
    QStringList detectAnomalies() const;

    /// Privacy-safe structured anomalies matching W7 deliverable_anomaly v1 details schema
    /// (reason in {duplicate, missing, stale, unverified}, format, expected_count, actual_count).
    /// When checkDiskExistence is true, active slots whose file disappeared after publish emit reason='missing'.
    QList<QJsonObject> detectStructuredAnomalies(bool checkDiskExistence = true) const;

    /// Serialization for session persistence.
    QJsonArray toJson() const;
    void fromJson(const QJsonArray &arr);

    /// Shared stem normalization helper (strips _v2, _fixed, _final, _испр, timestamps, (2), hex tails
    /// while preserving distinct numbered series like floor_1.dwg vs floor_2.dwg).
    static QString normalizeDeliverableStem(const QString &filePath);

    /// True if two file paths share a numbered series prefix with different indices (e.g. floor_1 vs floor_2).
    static bool areDistinctNumberedSiblings(const QString &pathA, const QString &pathB);

    /// True if two deliverables belong to independent local parent directories
    /// (via explicit "local:<path>" target keys or their file paths).
    /// Fallback matching by filename/stem/gen-tool MUST NOT merge across independent local roots.
    static bool areIndependentLocalRoots(const QString &pathA,
                                         const QString &targetKeyA,
                                         const QString &pathB,
                                         const QString &targetKeyB);

    /// True if two target keys denote distinct specific plot/album/boq targets
    /// (e.g. plot:1 vs plot:2, album:plot:1 vs album:plot:2, boq:plot:1 vs boq:plot:2)
    /// that must never be merged by prefix, filename, or normalized stem fallback.
    static bool areDistinctSpecificTargets(const QString &targetKeyA, const QString &targetKeyB);

    /// Extracts an existing slot's file path if a script/command text (e.g. Python or AutoCAD script)
    /// explicitly references one of the session's tracked deliverables.
    QString detectReferencedSlotFile(const QString &scriptOrCommandText) const;

private:
    int findMatchingSlotIndex(const AiDeliverablePublishInput &in,
                              const QString &normPath,
                              const QString &normKind,
                              const QString &effectiveTargetKey) const;
    QString resolveDerivedTargetKey(const AiDeliverablePublishInput &in,
                                    const QString &normKind) const;
    QString allocateNextSlotId();

    QList<AiDeliverableSlot> mSlots;
    int mNextSlotCounter = 1;
};

#endif // AISESSIONDELIVERABLES_H
