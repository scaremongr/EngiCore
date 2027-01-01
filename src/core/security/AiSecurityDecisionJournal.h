#ifndef AISECURITYDECISIONJOURNAL_H
#define AISECURITYDECISIONJOURNAL_H

#include "AiCore_global.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <memory>

struct AICORE_EXPORT AiDecisionJournalInput {
    QString eventId;
    QString operationId;
    QString basis;          // Policy / rule code explaining why allowed, blocked, or released
    QString policyVersion;  // e.g. "sec-v1.4"
    QString dataClass;      // "public", "internal", "confidential", "restricted"
    QString outcome;        // "allowed", "blocked", "released", "revoked"
    QString channel;        // "chat", "bridge_ipc", "scheduler", "release_gate"
    qint64 timestampUtcMs = 0;
};

struct AICORE_EXPORT AiDecisionJournalRecord {
    qint64 sequenceNumber = 0;
    qint64 timestampUtcMs = 0;
    QString eventId;
    QString operationId;
    QString basis;
    QString policyVersion;
    QString dataClass;
    QString outcome;
    QString channel;
    QString prevRecordHash;
    QString recordHash;

    QJsonObject toJson() const;
    static AiDecisionJournalRecord fromJson(const QJsonObject &obj);
    QString computeCanonicalHash() const;
};

struct AICORE_EXPORT AiJournalAppendResult {
    bool ok = false;
    bool duplicate = false;
    QString decisionCode;
    QString reason;
    AiDecisionJournalRecord record;
};

struct AICORE_EXPORT AiJournalIntegrityReport {
    bool valid = false;
    bool tamperDetected = false;
    qint64 brokenAtSequence = -1;
    int verifiedRecordCount = 0;
    int rotatedSegmentCount = 0;
    QString reason;
};

class AICORE_EXPORT IAiMandatoryAuditSink
{
public:
    virtual ~IAiMandatoryAuditSink() = default;
    virtual bool isHealthy() const = 0;
    virtual bool deliverRecord(const AiDecisionJournalRecord &rec, QString *errOut = nullptr) = 0;
};

/// SEC08 payload-free tamper-evident security decision journal:
///   - Stores operationId, basis, policyVersion, dataClass, and outcome with zero payload.
///   - Links every record in a SHA-256 hash chain + monotonic sequence number across rotations.
///   - Deduplicates retried deliveries by eventId without double-counting outcomes.
///   - Supports mandatory external sink enforcement (fail-closed when required sink is down).
class AICORE_EXPORT AiSecurityDecisionJournal
{
public:
    explicit AiSecurityDecisionJournal(const QString &journalDir,
                                       int maxRecordsPerFile = 100,
                                       IAiMandatoryAuditSink *mandatorySink = nullptr,
                                       bool mandatorySinkRequired = false);

    /// Opens journal loading only the active segment (or last rotated segment if empty),
    /// avoiding O(total_history) JSONL parsing on GUI thread when appending decisions.
    static std::unique_ptr<AiSecurityDecisionJournal> openForFastAppend(const QString &journalDir,
                                                                        int maxRecordsPerFile = 500);

    void setMandatorySink(IAiMandatoryAuditSink *sink, bool required);
    int maxRecordsPerFile() const { return mMaxRecordsPerFile; }

    AiJournalAppendResult recordDecision(const AiDecisionJournalInput &in);

    AiJournalIntegrityReport verifyChainIntegrity() const;
    QJsonArray exportEventsJson(qint64 fromSeq = 1, qint64 toSeq = -1) const;
    QList<AiDecisionJournalRecord> loadAllRecords() const;

    int uniqueDecisionCount() const { return mSeenEventIds.size(); }
    int outcomeCount(const QString &outcome) const { return mOutcomeCounters.value(outcome, 0); }
    int rotatedSegmentCount() const;
    QString activeJournalPath() const;

private:
    struct FastAppendTag {};
    AiSecurityDecisionJournal(const QString &journalDir, int maxRecordsPerFile, FastAppendTag);
    static QString genesisHash();
    static QString scrubBasisText(const QString &raw);
    QStringList orderedSegmentPaths() const;
    void reloadIndex();
    void reloadTailForAppend();
    bool appendRecordToActiveFile(const AiDecisionJournalRecord &rec);
    bool rotateActiveFileIfNeeded();

    QString mJournalDir;
    int mMaxRecordsPerFile = 100;
    IAiMandatoryAuditSink *mMandatorySink = nullptr;
    bool mMandatorySinkRequired = false;

    qint64 mLastSeq = 0;
    QString mLastHash;
    int mActiveRecordCount = 0;
    QSet<QString> mSeenEventIds;
    QHash<QString, int> mOutcomeCounters;
};

#endif // AISECURITYDECISIONJOURNAL_H
