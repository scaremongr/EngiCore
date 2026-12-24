#ifndef AISECURITYAUDITCENTER_H
#define AISECURITYAUDITCENTER_H

#include "AiCore_global.h"
#include "AiPrivacyShield.h"
#include "security/AiSecurityDecisionJournal.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <memory>

struct AICORE_EXPORT AiSecurityAuditEvent {
    QString eventId;
    qint64 timestampUtcMs = 0;
    qint64 sequenceNumber = 0;
    QString user;
    QString channel;        // "chat", "helper", "compaction", "web_search", "web_fetch", "mcp_bridge", "link_guard", "formula_guard"
    QString outcome;        // "allowed", "blocked", "released", "revoked"
    QString decisionCode;
    QString basis;
    QString policyVersion = QStringLiteral("sec-v2");
    QString runtimeProfile;
    QString dataClass = QStringLiteral("internal");

    QString providerId;
    QString providerName;
    QString providerTier;   // "local", "russian_cloud", "foreign_cloud"
    QString host;
    QString model;
    QList<int> projectIds;

    int messageCount = 0;
    qint64 payloadBytes = 0;
    int imagesSent = 0;
    int imagesStripped = 0;
    bool zdrApplied = false;

    int dlpMaskedOccurrences = 0;
    int dlpUniqueTokens = 0;
    QMap<QString, int> categoryCounts;
    QList<AiDlpMaskMappingEntry> maskMappings;

    QString outboundMaskedPreview;
    QStringList sourceFiles;
    QJsonObject visionManifest;

    QJsonObject toProtectedDetailJson() const;
    static AiSecurityAuditEvent fromProtectedDetailJson(const QJsonObject &obj);
};

struct AICORE_EXPORT AiSecurityAuditFilter {
    qint64 fromUtcMs = 0;
    qint64 toUtcMs = 0;
    QString channel;    // empty = all
    QString outcome;    // empty = all
    QString searchText; // case-insensitive substring across provider/host/basis/files/tokens
};

struct AICORE_EXPORT AiSecurityAuditReportOptions {
    AiSecurityAuditFilter filter;
    bool includeMaskDecryptionTable = true;
    bool includeOutboundPreviews = true;
    int maxDetailedEvents = 200;
};

struct AICORE_EXPORT AiSecurityAuditSummary {
    int totalEvents = 0;
    int allowedCount = 0;
    int blockedCount = 0;
    int releasedCount = 0;
    int totalMaskedOccurrences = 0;
    int totalUniqueTokens = 0;
    int totalImagesSent = 0;
    int totalImagesStripped = 0;
    qint64 totalPayloadBytes = 0;
    QMap<QString, int> categoryOccurrences;
    AiJournalIntegrityReport chainIntegrity;
};

/// APP01 / SEC08+SEC11 Security Audit Center:
///   - Maintains a strictly payload-free SHA-256 tamper-evident decision journal (SEC08).
///   - Stores local DPAPI-protected DLP mapping details, category counts, and sanitized
///     post-DLP outbound previews for administrator/user audit without leaking secrets.
///   - Generates comprehensive Markdown reports (with toggleable token->original decryption table)
///     and payload-free CEF/OCSF JSON SIEM exports.
class AICORE_EXPORT AiSecurityAuditCenter
{
public:
    static AiSecurityAuditCenter &instance();

    QString auditRootDir() const;
    void setAuditRootDirOverride(const QString &dirPath);

    quint64 generation() const;

    AiJournalAppendResult recordEvent(const AiSecurityAuditEvent &ev);

    QList<AiSecurityAuditEvent> loadEvents(const AiSecurityAuditFilter &filter = {}) const;
    AiSecurityAuditSummary computeSummary(const AiSecurityAuditFilter &filter = {}) const;
    AiJournalIntegrityReport verifyDecisionChain() const;

    QString generateMarkdownReport(const AiSecurityAuditReportOptions &opts = {}) const;
    QString generateMarkdownReport(const QList<AiSecurityAuditEvent> &events,
                                   const AiSecurityAuditSummary &summary,
                                   const AiSecurityAuditReportOptions &opts) const;
    bool exportMarkdownReport(const QString &filePath,
                              const AiSecurityAuditReportOptions &opts,
                              QString *errOut = nullptr) const;
    bool exportSiemBundle(const QString &filePath, bool cefFormat, QString *errOut = nullptr) const;

    static QString buildMaskedMessagesPreview(const QJsonArray &maskedMessages, int maxChars = 3500);
    static QString channelDisplayNameRu(const QString &channel);
    static QString outcomeDisplayNameRu(const QString &outcome);

private:
    AiSecurityAuditCenter() = default;
    QString effectiveRootDirLocked() const;
    QString detailsPathLocked() const;
    bool matchesFilter(const AiSecurityAuditEvent &ev, const AiSecurityAuditFilter &filter) const;
    QList<AiSecurityAuditEvent> loadAllUnlocked() const;

    mutable QMutex mMutex;
    QString mRootDirOverride;
    quint64 mGeneration = 0;

    mutable QString mCachedRootDir;
    mutable quint64 mCachedGeneration = 0;
    mutable qint64 mCachedFileSize = -1;
    mutable qint64 mCachedFileMtimeMs = -1;
    mutable qint64 mCachedPrevFileSize = -1;
    mutable QList<AiSecurityAuditEvent> mCachedAllEvents;
    mutable bool mHasCachedEvents = false;

    mutable std::unique_ptr<AiSecurityDecisionJournal> mCachedJournal;
    mutable QString mCachedJournalDir;
    mutable qint64 mCachedActiveJournalSize = -1;
    mutable qint64 mCachedActiveJournalMtimeMs = -1;
};

#endif // AISECURITYAUDITCENTER_H
