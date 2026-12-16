#ifndef AIOUTBOUNDEGRESSGATE_H
#define AIOUTBOUNDEGRESSGATE_H

#include "AiCore_global.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "security/AiUnifiedPolicyEngine.h"

#include <QByteArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>
#include <functional>

class QTcpServer;

enum class AiOutboundPurpose {
    PrimaryChat = 0,
    HelperModel,
    ContextCompaction,
    ConnectionProbe,
    EvalRun,
    WebSearch,
    WebFetch,
    FallbackRoute,
    RetryAttempt
};

/// Single outbound network request candidate inspected by AiOutboundEgressGate (SEC02).
struct AICORE_EXPORT AiEgressRequest {
    AiOutboundPurpose purpose = AiOutboundPurpose::PrimaryChat;
    QUrl primaryUrl;
    QUrl resolvedFinalUrl; // Catches redirect/fallback escalation; falls back to primaryUrl if empty
    AiProviderProfile profile;
    bool ignoreSslErrors = false;
    bool tlsTrusted = true;
    bool hasRequiredTransferFlags = true;
    bool routeAvailable = true;
    AiPolicyRequest policyContext;
    QByteArray payloadPreview;

    static QString purposeToString(AiOutboundPurpose p);
};

/// Deterministic egress gate decision before any network socket/request is opened (SEC02).
struct AICORE_EXPORT AiEgressDecision {
    bool allowed = false;
    QString decisionCode;
    QString reason;
    QString localAlternativeHint;
    AiProviderTrustTier finalTier = AiProviderTrustTier::Local;

    QJsonObject toJson() const;
};

/// Ephemeral localhost TCP mock receiver recording actual connections for zero-leak tests (SEC02).
class AICORE_EXPORT AiLoopbackMockSink : public QObject
{
    Q_OBJECT
public:
    explicit AiLoopbackMockSink(QObject *parent = nullptr);
    ~AiLoopbackMockSink() override;

    bool start(QString *errOut = nullptr);
    void stop();
    quint16 port() const;
    QUrl endpointUrl(const QString &path = QStringLiteral("/v1/chat/completions")) const;
    int recordedCount() const { return mRecordedPayloads.size(); }
    QList<QByteArray> recordedPayloads() const { return mRecordedPayloads; }
    void reset();

private:
    QTcpServer *mServer = nullptr;
    QList<QByteArray> mRecordedPayloads;
};

/// Central pre-send egress validator governing primary chat, helper models, compaction,
/// connection probes, Eval, Web tools, fallback routes, and retries (SEC02).
class AICORE_EXPORT AiOutboundEgressGate
{
public:
    static AiEgressDecision evaluateAndAudit(const AiEgressRequest &req, qint64 nowUtcMs = 0);

    static AiEgressDecision dispatchThroughGate(
        const AiEgressRequest &req,
        const std::function<bool(const QUrl &finalUrl, QString *errOut)> &senderFn,
        QString *senderErrOut = nullptr,
        qint64 nowUtcMs = 0);
};

#endif // AIOUTBOUNDEGRESSGATE_H
