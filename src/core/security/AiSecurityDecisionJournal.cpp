#include "security/AiSecurityDecisionJournal.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>

namespace {

qint64 nowMs(qint64 ts)
{
    return ts > 0 ? ts : QDateTime::currentMSecsSinceEpoch();
}

} // namespace

QJsonObject AiDecisionJournalRecord::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("seq"), sequenceNumber);
    obj.insert(QStringLiteral("ts_utc_ms"), timestampUtcMs);
    obj.insert(QStringLiteral("event_id"), eventId);
    obj.insert(QStringLiteral("operation_id"), operationId);
    obj.insert(QStringLiteral("basis"), basis);
    obj.insert(QStringLiteral("policy_version"), policyVersion);
    obj.insert(QStringLiteral("data_class"), dataClass);
    obj.insert(QStringLiteral("outcome"), outcome);
    obj.insert(QStringLiteral("channel"), channel);
    obj.insert(QStringLiteral("prev_hash"), prevRecordHash);
    obj.insert(QStringLiteral("record_hash"), recordHash);
    return obj;
}

AiDecisionJournalRecord AiDecisionJournalRecord::fromJson(const QJsonObject &obj)
{
    AiDecisionJournalRecord r;
    r.sequenceNumber = static_cast<qint64>(obj.value(QStringLiteral("seq")).toDouble());
    r.timestampUtcMs = static_cast<qint64>(obj.value(QStringLiteral("ts_utc_ms")).toDouble());
    r.eventId = obj.value(QStringLiteral("event_id")).toString();
    r.operationId = obj.value(QStringLiteral("operation_id")).toString();
    r.basis = obj.value(QStringLiteral("basis")).toString();
    r.policyVersion = obj.value(QStringLiteral("policy_version")).toString();
    r.dataClass = obj.value(QStringLiteral("data_class")).toString();
    r.outcome = obj.value(QStringLiteral("outcome")).toString();
    r.channel = obj.value(QStringLiteral("channel")).toString();
    r.prevRecordHash = obj.value(QStringLiteral("prev_hash")).toString();
    r.recordHash = obj.value(QStringLiteral("record_hash")).toString();
    return r;
}

QString AiDecisionJournalRecord::computeCanonicalHash() const
{
    const QString canonical = QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8|%9|%10")
                                  .arg(sequenceNumber)
                                  .arg(timestampUtcMs)
                                  .arg(eventId, operationId, basis, policyVersion, dataClass, outcome, channel, prevRecordHash);
    return QString::fromLatin1(QCryptographicHash::hash(canonical.toUtf8(), QCryptographicHash::Sha256).toHex());
}

AiSecurityDecisionJournal::AiSecurityDecisionJournal(const QString &journalDir,
                                                     int maxRecordsPerFile,
                                                     IAiMandatoryAuditSink *mandatorySink,
                                                     bool mandatorySinkRequired)
    : mJournalDir(journalDir)
    , mMaxRecordsPerFile(qMax(1, maxRecordsPerFile))
    , mMandatorySink(mandatorySink)
    , mMandatorySinkRequired(mandatorySinkRequired)
    , mLastHash(genesisHash())
{
    QDir().mkpath(mJournalDir);
    reloadIndex();
}

AiSecurityDecisionJournal::AiSecurityDecisionJournal(const QString &journalDir,
                                                     int maxRecordsPerFile,
                                                     FastAppendTag)
    : mJournalDir(journalDir)
    , mMaxRecordsPerFile(qMax(1, maxRecordsPerFile))
    , mLastHash(genesisHash())
{
    QDir().mkpath(mJournalDir);
    reloadTailForAppend();
}

std::unique_ptr<AiSecurityDecisionJournal> AiSecurityDecisionJournal::openForFastAppend(const QString &journalDir,
                                                                                        int maxRecordsPerFile)
{
    return std::unique_ptr<AiSecurityDecisionJournal>(
        new AiSecurityDecisionJournal(journalDir, maxRecordsPerFile, FastAppendTag{}));
}

void AiSecurityDecisionJournal::setMandatorySink(IAiMandatoryAuditSink *sink, bool required)
{
    mMandatorySink = sink;
    mMandatorySinkRequired = required;
}

QString AiSecurityDecisionJournal::genesisHash()
{
    return QString(64, QLatin1Char('0'));
}

QString AiSecurityDecisionJournal::scrubBasisText(const QString &raw)
{
    // Strip any accidental bearer tokens, API secrets, URLs, or Windows/POSIX paths so
    // only policy/reason identifiers survive in the payload-free decision journal.
    QString s = raw.trimmed();
    s.replace(QRegularExpression(QStringLiteral(R"(https?://[^\s]+)")), QStringLiteral("[REDACTED_URL]"));
    s.replace(QRegularExpression(QStringLiteral(R"([A-Za-z]:\\[^\s]+)")), QStringLiteral("[REDACTED_PATH]"));
    s.replace(QRegularExpression(QStringLiteral(R"(\b(?:sk-[A-Za-z0-9_\-]{6,}|ghp_[A-Za-z0-9]{6,}|SYNTH_SECRET_[A-Za-z0-9_]+)\b)")),
              QStringLiteral("[REDACTED_SECRET]"));
    return s;
}

QString AiSecurityDecisionJournal::activeJournalPath() const
{
    return mJournalDir + QStringLiteral("/decision_journal.jsonl");
}

QStringList AiSecurityDecisionJournal::orderedSegmentPaths() const
{
    QDir dir(mJournalDir);
    QStringList segs = dir.entryList(QStringList() << QStringLiteral("decision_journal.seg*.jsonl"),
                                     QDir::Files,
                                     QDir::Name);
    QStringList fullPaths;
    for (const QString &name : segs) {
        fullPaths.append(dir.filePath(name));
    }
    const QString active = activeJournalPath();
    if (QFile::exists(active)) {
        fullPaths.append(active);
    }
    return fullPaths;
}

int AiSecurityDecisionJournal::rotatedSegmentCount() const
{
    QDir dir(mJournalDir);
    return dir.entryList(QStringList() << QStringLiteral("decision_journal.seg*.jsonl"), QDir::Files).size();
}

void AiSecurityDecisionJournal::reloadIndex()
{
    mLastSeq = 0;
    mLastHash = genesisHash();
    mActiveRecordCount = 0;
    mSeenEventIds.clear();
    mOutcomeCounters.clear();

    const QString active = activeJournalPath();
    for (const QString &path : orderedSegmentPaths()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        int lineCount = 0;
        while (!f.atEnd()) {
            const QByteArray line = f.readLine().trimmed();
            if (line.isEmpty()) {
                continue;
            }
            const QJsonDocument doc = QJsonDocument::fromJson(line);
            if (!doc.isObject()) {
                continue;
            }
            const AiDecisionJournalRecord rec = AiDecisionJournalRecord::fromJson(doc.object());
            ++lineCount;
            if (!rec.eventId.isEmpty() && !mSeenEventIds.contains(rec.eventId)) {
                mSeenEventIds.insert(rec.eventId);
                mOutcomeCounters[rec.outcome] = mOutcomeCounters.value(rec.outcome, 0) + 1;
            }
            mLastSeq = rec.sequenceNumber;
            mLastHash = rec.recordHash;
        }
        if (path == active) {
            mActiveRecordCount = lineCount;
        }
    }
}

void AiSecurityDecisionJournal::reloadTailForAppend()
{
    mLastSeq = 0;
    mLastHash = genesisHash();
    mActiveRecordCount = 0;
    mSeenEventIds.clear();
    mOutcomeCounters.clear();

    auto parseSegment = [this](const QString &path, bool isActive) -> int {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            return 0;
        }
        int lineCount = 0;
        while (!f.atEnd()) {
            const QByteArray line = f.readLine().trimmed();
            if (line.isEmpty()) continue;
            const QJsonDocument doc = QJsonDocument::fromJson(line);
            if (!doc.isObject()) continue;
            const AiDecisionJournalRecord rec = AiDecisionJournalRecord::fromJson(doc.object());
            ++lineCount;
            if (!rec.eventId.isEmpty() && !mSeenEventIds.contains(rec.eventId)) {
                mSeenEventIds.insert(rec.eventId);
                mOutcomeCounters[rec.outcome] = mOutcomeCounters.value(rec.outcome, 0) + 1;
            }
            mLastSeq = rec.sequenceNumber;
            mLastHash = rec.recordHash;
        }
        if (isActive) {
            mActiveRecordCount = lineCount;
        }
        return lineCount;
    };

    const QString active = activeJournalPath();
    const int activeLines = QFile::exists(active) ? parseSegment(active, true) : 0;
    if (activeLines == 0) {
        QDir dir(mJournalDir);
        const QStringList segs = dir.entryList(QStringList() << QStringLiteral("decision_journal.seg*.jsonl"),
                                               QDir::Files,
                                               QDir::Name);
        if (!segs.isEmpty()) {
            parseSegment(dir.filePath(segs.last()), false);
        }
    }
}

bool AiSecurityDecisionJournal::rotateActiveFileIfNeeded()
{
    if (mActiveRecordCount < mMaxRecordsPerFile) {
        return true;
    }
    const QString active = activeJournalPath();
    if (!QFile::exists(active)) {
        mActiveRecordCount = 0;
        return true;
    }
    const int nextSegNum = rotatedSegmentCount() + 1;
    const QString segName = QStringLiteral("decision_journal.seg%1.jsonl")
                                .arg(nextSegNum, 4, 10, QLatin1Char('0'));
    const QString segPath = mJournalDir + QLatin1Char('/') + segName;
    if (!QFile::rename(active, segPath)) {
        return false;
    }
    mActiveRecordCount = 0;
    return true;
}

bool AiSecurityDecisionJournal::appendRecordToActiveFile(const AiDecisionJournalRecord &rec)
{
    if (!rotateActiveFileIfNeeded()) {
        return false;
    }
    QFile f(activeJournalPath());
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) {
        return false;
    }
    f.write(QJsonDocument(rec.toJson()).toJson(QJsonDocument::Compact) + '\n');
    ++mActiveRecordCount;
    return true;
}

AiJournalAppendResult AiSecurityDecisionJournal::recordDecision(const AiDecisionJournalInput &in)
{
    AiJournalAppendResult res;
    if (in.eventId.trimmed().isEmpty() || in.operationId.trimmed().isEmpty()) {
        res.decisionCode = QStringLiteral("invalid_journal_event");
        res.reason = QStringLiteral("eventId and operationId are required.");
        return res;
    }

    // Idempotent retry handling: do not append duplicate rows or double-count counters!
    if (mSeenEventIds.contains(in.eventId)) {
        res.ok = true;
        res.duplicate = true;
        res.decisionCode = QStringLiteral("duplicate_event_deduplicated");
        res.reason = QStringLiteral("Repeated event_id ignored without double-counting.");
        return res;
    }

    AiDecisionJournalRecord rec;
    rec.sequenceNumber = mLastSeq + 1;
    rec.timestampUtcMs = nowMs(in.timestampUtcMs);
    rec.eventId = in.eventId;
    rec.operationId = in.operationId;
    rec.basis = scrubBasisText(in.basis);
    rec.policyVersion = in.policyVersion;
    rec.dataClass = in.dataClass;
    rec.outcome = in.outcome;
    rec.channel = in.channel;
    rec.prevRecordHash = mLastHash;
    rec.recordHash = rec.computeCanonicalHash();

    // Enforce mandatory audit sink before committing irreversible/external operation allowance
    if (mMandatorySinkRequired) {
        if (!mMandatorySink || !mMandatorySink->isHealthy()) {
            res.ok = false;
            res.decisionCode = QStringLiteral("mandatory_audit_sink_unavailable");
            res.reason = QStringLiteral("Mandatory audit sink is unavailable; operation cannot proceed.");
            return res;
        }
        QString sinkErr;
        if (!mMandatorySink->deliverRecord(rec, &sinkErr)) {
            res.ok = false;
            res.decisionCode = QStringLiteral("mandatory_audit_sink_unavailable");
            res.reason = sinkErr.isEmpty() ? QStringLiteral("Mandatory audit sink rejected delivery.") : sinkErr;
            return res;
        }
    } else if (mMandatorySink && mMandatorySink->isHealthy()) {
        mMandatorySink->deliverRecord(rec, nullptr);
    }

    if (!appendRecordToActiveFile(rec)) {
        res.ok = false;
        res.decisionCode = QStringLiteral("journal_write_failed");
        res.reason = QStringLiteral("Failed to persist decision record.");
        return res;
    }

    mSeenEventIds.insert(rec.eventId);
    mOutcomeCounters[rec.outcome] = mOutcomeCounters.value(rec.outcome, 0) + 1;
    mLastSeq = rec.sequenceNumber;
    mLastHash = rec.recordHash;

    res.ok = true;
    res.duplicate = false;
    res.decisionCode = QStringLiteral("recorded");
    res.reason = QStringLiteral("Decision recorded in tamper-evident journal.");
    res.record = rec;
    return res;
}

QList<AiDecisionJournalRecord> AiSecurityDecisionJournal::loadAllRecords() const
{
    QList<AiDecisionJournalRecord> list;
    for (const QString &path : orderedSegmentPaths()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        while (!f.atEnd()) {
            const QByteArray line = f.readLine().trimmed();
            if (line.isEmpty()) {
                continue;
            }
            const QJsonDocument doc = QJsonDocument::fromJson(line);
            if (doc.isObject()) {
                list.append(AiDecisionJournalRecord::fromJson(doc.object()));
            }
        }
    }
    return list;
}

AiJournalIntegrityReport AiSecurityDecisionJournal::verifyChainIntegrity() const
{
    AiJournalIntegrityReport rep;
    rep.rotatedSegmentCount = rotatedSegmentCount();

    qint64 expectedSeq = 1;
    QString expectedPrevHash = genesisHash();

    for (const QString &path : orderedSegmentPaths()) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            rep.valid = false;
            rep.tamperDetected = true;
            rep.brokenAtSequence = expectedSeq;
            rep.reason = QStringLiteral("Failed to open journal segment '%1'.").arg(path);
            return rep;
        }
        while (!f.atEnd()) {
            const QByteArray line = f.readLine().trimmed();
            if (line.isEmpty()) {
                continue;
            }
            QJsonParseError err;
            const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
            if (err.error != QJsonParseError::NoError || !doc.isObject()) {
                rep.valid = false;
                rep.tamperDetected = true;
                rep.brokenAtSequence = expectedSeq;
                rep.reason = QStringLiteral("Corrupted JSON line at expected sequence %1.").arg(expectedSeq);
                return rep;
            }
            const AiDecisionJournalRecord rec = AiDecisionJournalRecord::fromJson(doc.object());
            if (rec.sequenceNumber != expectedSeq) {
                rep.valid = false;
                rep.tamperDetected = true;
                rep.brokenAtSequence = expectedSeq;
                rep.reason = QStringLiteral("Sequence mismatch: expected %1, found %2.")
                                 .arg(expectedSeq)
                                 .arg(rec.sequenceNumber);
                return rep;
            }
            if (rec.prevRecordHash != expectedPrevHash) {
                rep.valid = false;
                rep.tamperDetected = true;
                rep.brokenAtSequence = rec.sequenceNumber;
                rep.reason = QStringLiteral("Previous hash link mismatch at sequence %1.").arg(rec.sequenceNumber);
                return rep;
            }
            if (rec.recordHash != rec.computeCanonicalHash()) {
                rep.valid = false;
                rep.tamperDetected = true;
                rep.brokenAtSequence = rec.sequenceNumber;
                rep.reason = QStringLiteral("Record SHA-256 mismatch at sequence %1.").arg(rec.sequenceNumber);
                return rep;
            }
            expectedPrevHash = rec.recordHash;
            ++expectedSeq;
            ++rep.verifiedRecordCount;
        }
    }

    rep.valid = true;
    rep.tamperDetected = false;
    rep.reason = QStringLiteral("All journal records verified across sequence and SHA-256 hash chain.");
    return rep;
}

QJsonArray AiSecurityDecisionJournal::exportEventsJson(qint64 fromSeq, qint64 toSeq) const
{
    QJsonArray out;
    for (const AiDecisionJournalRecord &rec : loadAllRecords()) {
        if (rec.sequenceNumber >= fromSeq && (toSeq < 0 || rec.sequenceNumber <= toSeq)) {
            out.append(rec.toJson());
        }
    }
    return out;
}
