#include "AiOutboundEgressGate.h"

#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>

QString AiEgressRequest::purposeToString(AiOutboundPurpose p)
{
    switch (p) {
    case AiOutboundPurpose::PrimaryChat: return QStringLiteral("primary_chat");
    case AiOutboundPurpose::HelperModel: return QStringLiteral("helper_model");
    case AiOutboundPurpose::ContextCompaction: return QStringLiteral("context_compaction");
    case AiOutboundPurpose::ConnectionProbe: return QStringLiteral("connection_probe");
    case AiOutboundPurpose::EvalRun: return QStringLiteral("eval_run");
    case AiOutboundPurpose::WebSearch: return QStringLiteral("web_search");
    case AiOutboundPurpose::WebFetch: return QStringLiteral("web_fetch");
    case AiOutboundPurpose::FallbackRoute: return QStringLiteral("fallback_route");
    case AiOutboundPurpose::RetryAttempt: return QStringLiteral("retry_attempt");
    }
    return QStringLiteral("primary_chat");
}

QJsonObject AiEgressDecision::toJson() const
{
    return QJsonObject{
        {QStringLiteral("allowed"), allowed},
        {QStringLiteral("decision_code"), decisionCode},
        {QStringLiteral("reason"), reason},
        {QStringLiteral("local_alternative_hint"), localAlternativeHint},
        {QStringLiteral("final_tier"), AiPrivacyShield::tierCode(finalTier)}
    };
}

AiLoopbackMockSink::AiLoopbackMockSink(QObject *parent)
    : QObject(parent)
    , mServer(new QTcpServer(this))
{
    connect(mServer, &QTcpServer::newConnection, this, [this]() {
        while (mServer->hasPendingConnections()) {
            QTcpSocket *sock = mServer->nextPendingConnection();
            connect(sock, &QTcpSocket::readyRead, sock, [this, sock]() {
                const QByteArray chunk = sock->readAll();
                if (!chunk.isEmpty()) {
                    mRecordedPayloads.append(chunk);
                }
                const QByteArray resp =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: 11\r\n"
                    "Connection: close\r\n\r\n"
                    "{\"ok\":true}";
                sock->write(resp);
                sock->flush();
                sock->disconnectFromHost();
            });
            connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    });
}

AiLoopbackMockSink::~AiLoopbackMockSink()
{
    stop();
}

bool AiLoopbackMockSink::start(QString *errOut)
{
    if (mServer->isListening()) return true;
    if (!mServer->listen(QHostAddress::LocalHost, 0)) {
        if (errOut) *errOut = mServer->errorString();
        return false;
    }
    return true;
}

void AiLoopbackMockSink::stop()
{
    if (mServer && mServer->isListening()) {
        mServer->close();
    }
}

quint16 AiLoopbackMockSink::port() const
{
    return mServer ? mServer->serverPort() : 0;
}

QUrl AiLoopbackMockSink::endpointUrl(const QString &path) const
{
    return QUrl(QStringLiteral("http://127.0.0.1:%1%2").arg(port()).arg(path));
}

void AiLoopbackMockSink::reset()
{
    mRecordedPayloads.clear();
}

AiEgressDecision AiOutboundEgressGate::evaluateAndAudit(const AiEgressRequest &req, qint64 nowUtcMs)
{
    AiEgressDecision dec;
    const QUrl finalUrl = req.resolvedFinalUrl.isValid() && !req.resolvedFinalUrl.isEmpty()
        ? req.resolvedFinalUrl
        : req.primaryUrl;

    // 1. Validate known destination URL cleanly
    if (!finalUrl.isValid() || finalUrl.scheme().isEmpty() || finalUrl.host().isEmpty()) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("unknown_destination");
        dec.reason = QStringLiteral("Конечный адрес назначения неизвестен или некорректен (%1).")
                         .arg(AiEgressRequest::purposeToString(req.purpose));
        dec.localAlternativeHint = QStringLiteral("Используйте локальный провайдер или офлайн-проверку.");
        return dec;
    }

    const QString scheme = finalUrl.scheme().trimmed().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("unknown_destination");
        dec.reason = QStringLiteral("Недопустимая схема исходящего маршрута: '%1'.").arg(scheme);
        dec.localAlternativeHint = QStringLiteral("Переключитесь на локальный инструмент без внешнего запроса.");
        return dec;
    }

    const AiProviderTrustTier primaryTier = req.primaryUrl.isValid() && !req.primaryUrl.host().isEmpty()
        ? AiPrivacyShield::classifyEndpointUrl(req.primaryUrl.toString())
        : AiProviderTrustTier::Local;
    dec.finalTier = AiPrivacyShield::classifyEndpointUrl(finalUrl.toString());

    // 2. Hard block in LocalPilot across ALL purposes (including probes, eval, helpers, fallbacks, retries)
    const AiRuntimeProfile effectiveRuntime =
        (req.policyContext.runtimeProfile == AiRuntimeProfile::LocalPilot || AiPrivacyShield::isLocalPilotProfile())
            ? AiRuntimeProfile::LocalPilot
            : AiRuntimeProfile::Standard;

    if (effectiveRuntime == AiRuntimeProfile::LocalPilot) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("local_pilot_outbound_blocked");
        dec.reason = QStringLiteral("Локальный режим (LocalPilot) запрещает исходящие вызовы [%1].")
                         .arg(AiEgressRequest::purposeToString(req.purpose));
        dec.localAlternativeHint = QStringLiteral("Продолжите расчёты и проверку документов локально без сети.");
        return dec;
    }

    // 3. Evaluate unified policy matrix for the FINAL resolved destination
    AiPolicyRequest polReq = req.policyContext;
    polReq.runtimeProfile = effectiveRuntime;
    polReq.actionEffects |= AiToolEffect::Network;
    polReq.requiresExternalNetwork = true;
    polReq.externalUrl = finalUrl;
    polReq.providerProfile = req.profile;
    polReq.providerProfile.baseUrl = finalUrl.toString(QUrl::RemovePath | QUrl::RemoveQuery);
    const AiPolicyDecision polDec = AiUnifiedPolicyEngine::evaluateAction(polReq, nowUtcMs);
    if (!polDec.allowed) {
        dec.allowed = false;
        dec.decisionCode = polDec.decisionCode;
        dec.reason = polDec.reason;
        dec.localAlternativeHint = QStringLiteral("Запрос [%1] отклонён политикой (%2); используйте локальный режим.")
                                       .arg(AiEgressRequest::purposeToString(req.purpose), polDec.decisionCode);
        return dec;
    }

    // 4. Catch redirect / fallback escalation to a less-trusted tier (e.g. Local -> ForeignCloud)
    if (static_cast<int>(dec.finalTier) > static_cast<int>(primaryTier) &&
        req.primaryUrl.isValid() && !req.primaryUrl.host().isEmpty()) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("redirect_destination_escalated");
        dec.reason = QStringLiteral("Редирект или резервный маршрут повышает уровень доверия с '%1' до '%2'.")
                         .arg(AiPrivacyShield::tierCode(primaryTier), AiPrivacyShield::tierCode(dec.finalTier));
        dec.localAlternativeHint = QStringLiteral("Отклоните перенаправление и останьтесь на исходном разрешённом узле.");
        return dec;
    }

    // 5. Reject untrusted certificates, explicit request-level SSL bypass, GPO-locked SSL bypass,
    //    or plaintext external HTTP. User-configured per-profile ignoreSslErrors (e.g. corporate
    //    HTTPS proxy or Russian Ministry CA for GigaChat) is honored in non-GPO Standard mode so
    //    existing workstation configurations continue working seamlessly.
    const bool gpoStrictTls = req.policyContext.useOrgGpoOverlay &&
                              req.policyContext.orgGpoConfig.policyLockedByAdmin;
    const bool isExternal = (dec.finalTier != AiProviderTrustTier::Local);
    if (!req.tlsTrusted ||
        (isExternal && (req.ignoreSslErrors ||
                        (gpoStrictTls && req.profile.ignoreSslErrors) ||
                        scheme != QLatin1String("https")))) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("untrusted_certificate_or_scheme");
        dec.reason = QStringLiteral("Недоверенный сертификат или незащищённый транспорт для '%1'.")
                         .arg(finalUrl.host());
        dec.localAlternativeHint = QStringLiteral("Включите проверку TLS или выполните задачу локально.");
        return dec;
    }

    // 6. Verify mandatory transfer policy flags (e.g., ZDR required by org GPO or explicit transfer flag check)
    const AiPrivacyConfig effCfg = AiUnifiedPolicyEngine::intersectPrivacyConfigs(
        req.policyContext.orgGpoConfig, req.policyContext.userConfig, req.policyContext.useOrgGpoOverlay);
    const bool missingOrgZdr = (effCfg.openRouterStrictZdr && !req.profile.extraParam.contains(QStringLiteral("zdr"), Qt::CaseInsensitive) &&
                                finalUrl.host().contains(QStringLiteral("openrouter"), Qt::CaseInsensitive) &&
                                !req.hasRequiredTransferFlags);
    if (!req.hasRequiredTransferFlags || missingOrgZdr) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("missing_transfer_policy_flags");
        dec.reason = QStringLiteral("Не выполнены обязательные параметры политики передачи данных.");
        dec.localAlternativeHint = QStringLiteral("Добавьте обязательные флаги политики или используйте локальную обработку.");
        return dec;
    }

    // 7. Reject when permitted route is unavailable (do NOT silently widen to an unapproved route!)
    if (!req.routeAvailable) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("permitted_route_unavailable");
        dec.reason = QStringLiteral("Разрешённый маршрут недоступен; автоматический откат на иной внешний канал запрещён.");
        dec.localAlternativeHint = QStringLiteral("Доступно продолжение анализа на локальном движке без внешнего запроса.");
        return dec;
    }

    dec.allowed = true;
    dec.decisionCode = QStringLiteral("allowed");
    return dec;
}

AiEgressDecision AiOutboundEgressGate::dispatchThroughGate(
    const AiEgressRequest &req,
    const std::function<bool(const QUrl &finalUrl, QString *errOut)> &senderFn,
    QString *senderErrOut,
    qint64 nowUtcMs)
{
    const AiEgressDecision dec = evaluateAndAudit(req, nowUtcMs);
    if (!dec.allowed) {
        AiPrivacyShield::recordPolicyBlock(dec.decisionCode);
        return dec;
    }

    const bool isWeb = (req.purpose == AiOutboundPurpose::WebSearch || req.purpose == AiOutboundPurpose::WebFetch);
    AiPrivacyShield::recordNetworkAttempt(isWeb);
    const QUrl finalUrl = req.resolvedFinalUrl.isValid() && !req.resolvedFinalUrl.isEmpty()
        ? req.resolvedFinalUrl
        : req.primaryUrl;

    if (senderFn && !senderFn(finalUrl, senderErrOut)) {
        AiEgressDecision failed = dec;
        failed.allowed = false;
        failed.decisionCode = QStringLiteral("permitted_route_unavailable");
        failed.reason = (senderErrOut && !senderErrOut->isEmpty())
            ? *senderErrOut
            : QStringLiteral("Ошибка транспорта при отправке разрешённого запроса.");
        failed.localAlternativeHint = QStringLiteral("Повторите локально без внешнего подключения.");
        return failed;
    }
    return dec;
}
