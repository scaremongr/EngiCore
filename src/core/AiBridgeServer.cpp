#include "AiBridgeServer.h"
#include "AiAgentService.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "security/AiChannelAuthzGuard.h"
#include "security/AiSecurityAuditCenter.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaObject>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>

#ifdef Q_OS_WIN
#include <objbase.h>
#endif

namespace {

QString sanitizePipeToken(const QString &raw)
{
    QString s = raw;
    s.replace(QRegularExpression("[^A-Za-z0-9_.-]"), "_");
    if (s.isEmpty()) {
        s = "default";
    }
    return s;
}

} // namespace

AiBridgeServer::AiBridgeServer(AiAgentService *service, QObject *parent)
    : QObject(parent)
    , mService(service)
    , mServer(new QLocalServer(this))
{
    mServer->setSocketOptions(QLocalServer::UserAccessOption);
    connect(mServer, &QLocalServer::newConnection, this, &AiBridgeServer::onNewConnection);
}

AiBridgeServer::~AiBridgeServer()
{
    stop();
}

QString AiBridgeServer::fullPipePath() const
{
#ifdef Q_OS_WIN
    return QStringLiteral("\\\\.\\pipe\\%1").arg(mServerName);
#else
    return mServer ? mServer->fullServerName() : mServerName;
#endif
}

bool AiBridgeServer::isRunning() const
{
    return mServer && mServer->isListening();
}

bool AiBridgeServer::start(const QString &customServerName)
{
    if (!mChannelEnabled || (mAuthzGuard && !mAuthzGuard->isChannelEnabled(AiInvocationChannel::BridgeIpc))) {
        AiPrivacyShield::recordPolicyBlock(QStringLiteral("bridge"));
        return false;
    }
    if (AiPrivacyShield::isLocalPilotProfile() || !AiPrivacyShield::config().allowMcpBridge) {
        AiPrivacyShield::recordPolicyBlock(QStringLiteral("bridge"));
        return false;
    }
    if (isRunning()) {
        return true;
    }

    if (!customServerName.trimmed().isEmpty()) {
        mServerName = customServerName.trimmed();
        QLocalServer::removeServer(mServerName);
        return mServer->listen(mServerName);
    }

    const QString envPipe = sanitizePipeToken(qEnvironmentVariable("AICORE_MCP_PIPE_NAME"));
    if (!envPipe.isEmpty()) {
        mServerName = envPipe;
        QLocalServer::removeServer(mServerName);
        if (!mServer->listen(mServerName)) {
            mServerName = QStringLiteral("%1-%2").arg(envPipe).arg(QCoreApplication::applicationPid());
            QLocalServer::removeServer(mServerName);
            if (!mServer->listen(mServerName)) {
                return false;
            }
        }
        writeDiscoveryFile();
        return true;
    }

    const QString prefix = AiHostRegistry::host()->appIdentity().pipePrefix;
    const bool isolated = !qEnvironmentVariableIsEmpty("AICORE_SETTINGS_DIR");
    const QString user = isolated
        ? QStringLiteral("isolated-%1").arg(QCoreApplication::applicationPid())
        : sanitizePipeToken(qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER", "user")));
    mServerName = QStringLiteral("%1-%2").arg(prefix, user);

    // Clean up stale server if previous instance crashed
    QLocalServer::removeServer(mServerName);
    if (!mServer->listen(mServerName)) {
        // Fallback with PID suffix if another instance is already running for this user
        mServerName = QStringLiteral("%1-%2-%3").arg(prefix, user).arg(QCoreApplication::applicationPid());
        QLocalServer::removeServer(mServerName);
        if (!mServer->listen(mServerName)) {
            return false;
        }
    }

    writeDiscoveryFile();
    return true;
}

void AiBridgeServer::setAccessContextOverride(const AiToolExecutionContext &ctx)
{
    mHasAccessContextOverride = true;
    mAccessContextOverride = ctx;
}

void AiBridgeServer::clearAccessContextOverride()
{
    mHasAccessContextOverride = false;
    mAccessContextOverride = AiToolExecutionContext{};
}

void AiBridgeServer::setChannelAuthzGuard(AiChannelAuthzGuard *guard)
{
    mAuthzGuard = guard;
}

void AiBridgeServer::setChannelEnabled(bool enabled)
{
    mChannelEnabled = enabled;
    if (!enabled && isRunning()) {
        stop();
    }
}

void AiBridgeServer::stop()
{
    removeDiscoveryFile();
    if (mServer && mServer->isListening()) {
        mServer->close();
    }
    for (auto it = mBuffers.begin(); it != mBuffers.end(); ++it) {
        if (it.key()) {
            it.key()->disconnectFromServer();
        }
    }
    mBuffers.clear();
    mSocketVaults.clear();
}

void AiBridgeServer::writeDiscoveryFile()
{
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (appData.isEmpty()) {
        return;
    }
    QDir dir(appData);
    dir.mkpath(".");
    mDiscoveryFilePath = dir.filePath("ai_bridge.json");

    QJsonObject info;
    info.insert("pipe", fullPipePath());
    info.insert("server_name", mServerName);
    info.insert("pid", static_cast<qint64>(QCoreApplication::applicationPid()));
    info.insert("started_at", QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    const QString dbName = AiHostRegistry::host()->databaseName();
    if (!dbName.isEmpty()) {
        info.insert("base_name", dbName);
    }

    QFile f(mDiscoveryFilePath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(info).toJson(QJsonDocument::Indented));
        f.close();
    }
}

void AiBridgeServer::removeDiscoveryFile()
{
    if (!mDiscoveryFilePath.isEmpty()) {
        QFile::remove(mDiscoveryFilePath);
    }
}

void AiBridgeServer::onNewConnection()
{
    while (QLocalSocket *client = mServer->nextPendingConnection()) {
        mBuffers.insert(client, QByteArray());
        connect(client, &QLocalSocket::readyRead, this, &AiBridgeServer::onReadyRead);
        connect(client, &QLocalSocket::disconnected, this, &AiBridgeServer::onDisconnected);
    }
}

void AiBridgeServer::onReadyRead()
{
    auto *socket = qobject_cast<QLocalSocket *>(sender());
    if (!socket) {
        return;
    }

    static constexpr int kMaxBridgeBufferBytes = 16 * 1024 * 1024;
    QByteArray &buf = mBuffers[socket];
    buf.append(socket->readAll());
    if (buf.size() > kMaxBridgeBufferBytes) {
        sendJson(socket, QJsonObject{
            {"id", QJsonValue::Null},
            {"ok", false},
            {"error", QStringLiteral("Request exceeds maximum allowed size (16 MB).")}
        });
        buf.clear();
        socket->disconnectFromServer();
        return;
    }

    int nlIdx = -1;
    while ((nlIdx = buf.indexOf('\n')) != -1) {
        QByteArray line = buf.left(nlIdx).trimmed();
        buf.remove(0, nlIdx + 1);
        if (!line.isEmpty()) {
            handleRequestLine(socket, line);
        }
    }
}

void AiBridgeServer::onDisconnected()
{
    auto *socket = qobject_cast<QLocalSocket *>(sender());
    if (!socket) {
        return;
    }
    mBuffers.remove(socket);
    mSocketVaults.remove(socket);
    socket->deleteLater();
}

void AiBridgeServer::handleRequestLine(QLocalSocket *socket, const QByteArray &line)
{
    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(line, &parseErr);
    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
        sendJson(socket, QJsonObject{
            {"id", QJsonValue::Null},
            {"ok", false},
            {"error", QString("Invalid JSON: %1").arg(parseErr.errorString())}
        });
        return;
    }

    const QJsonObject req = doc.object();
    const QJsonValue id = req.value("id");
    const QString method = req.value("method").toString();
    const QJsonObject params = AiChannelAuthzGuard::stripUntrustedClientEscalationFields(req.value("params").toObject());
    const QString grantId = req.value(QStringLiteral("auth_grant_id")).toString(
        params.value(QStringLiteral("auth_grant_id")).toString());

    if (method == "ping") {
        sendJson(socket, QJsonObject{
            {"id", id},
            {"ok", true},
            {"result", QJsonObject{
                {"status", "pong"},
                {"pipe", fullPipePath()},
                {"pid", static_cast<qint64>(QCoreApplication::applicationPid())}
            }}
        });
        return;
    }

    if (!mService) {
        sendJson(socket, QJsonObject{{"id", id}, {"ok", false}, {"error", "AiAgentService unavailable"}});
        return;
    }

    if (method == "tools/list") {
        if (mAuthzGuard) {
            const AiChannelAuthzDecision authDec = mAuthzGuard->authorizeOperation(
                AiInvocationChannel::BridgeIpc, grantId, QStringLiteral("tools/list"), 0, false);
            if (!authDec.allowed) {
                AiSecurityAuditEvent sev;
                sev.channel = QStringLiteral("mcp_bridge");
                sev.outcome = QStringLiteral("blocked");
                sev.decisionCode = authDec.decisionCode;
                sev.basis = authDec.reason;
                sev.providerId = QStringLiteral("mcp_bridge");
                sev.providerName = QStringLiteral("MCP Named Pipe Bridge");
                sev.model = QStringLiteral("tools/list");
                AiSecurityAuditCenter::instance().recordEvent(sev);
                sendJson(socket, QJsonObject{
                    {"id", id},
                    {"ok", false},
                    {"error_code", authDec.decisionCode},
                    {"error", authDec.reason}
                });
                return;
            }
        }
        sendJson(socket, QJsonObject{
            {"id", id},
            {"ok", true},
            {"result", QJsonObject{{"tools", mService->toolDefinitions()}}}
        });
        return;
    }

    if (method == "tools/call") {
        const QString toolName = params.value("name").toString();
        QJsonObject toolArgs = AiChannelAuthzGuard::stripUntrustedClientEscalationFields(params.value("arguments").toObject());

        if (mAuthzGuard) {
            const QList<int> directPids = AiPrivacyShield::extractProjectIdsFromJson(toolArgs);
            const AiToolDescriptor desc = AiToolAccessPolicy::descriptorForTool(toolName, mService->toolDefinitions());
            const bool mightWrite = !desc.readOnlyByDefault;
            const QList<int> initialCheckPids = directPids.isEmpty() ? QList<int>{0} : directPids;
            for (int pid : initialCheckPids) {
                const AiChannelAuthzDecision capDec = mAuthzGuard->authorizeOperation(
                    AiInvocationChannel::BridgeIpc,
                    grantId,
                    QStringLiteral("tools/call:%1").arg(toolName),
                    pid,
                    mightWrite);
                if (!capDec.allowed) {
                    AiSecurityAuditEvent sev;
                    sev.channel = QStringLiteral("mcp_bridge");
                    sev.outcome = QStringLiteral("blocked");
                    sev.decisionCode = capDec.decisionCode;
                    sev.basis = capDec.reason;
                    sev.providerId = QStringLiteral("mcp_bridge");
                    sev.providerName = QStringLiteral("MCP Named Pipe Bridge");
                    sev.model = toolName;
                    sev.projectIds = pid > 0 ? QList<int>{pid} : QList<int>{};
                    AiSecurityAuditCenter::instance().recordEvent(sev);
                    sendJson(socket, QJsonObject{
                        {"id", id},
                        {"ok", false},
                        {"error_code", capDec.decisionCode},
                        {"error", capDec.reason}
                    });
                    return;
                }
            }
        }

        const AiHostAppIdentity idCfg = AiHostRegistry::host()->appIdentity();
        const bool allowWrites =
            (qEnvironmentVariableIntValue(idCfg.bridgeWritesEnvVar.toUtf8().constData()) != 0) ||
            (qEnvironmentVariableIntValue("VPROJECT_AI_BRIDGE_ALLOW_WRITES") != 0) ||
            QSettings(idCfg.settingsOrg, idCfg.settingsApp)
                .value(QStringLiteral("bridge/allowWrites"), false).toBool();

        const AiToolExecutionContext bridgeCtx = mHasAccessContextOverride
            ? mAccessContextOverride
            : AiToolExecutionContext::makeExternalBridge(allowWrites);

        const AiToolAccessDecision accessDec = mService->evaluateToolAccess(toolName, toolArgs, bridgeCtx);
        if (!accessDec.allowed) {
            QJsonObject denied = AiToolAccessPolicy::makeDeniedResponse(accessDec);
            denied.insert("id", id);
            sendJson(socket, denied);
            return;
        }
        toolArgs = accessDec.normalizedArgs;

        const AiPrivacyConfig privCfg = AiPrivacyShield::config();
        AiProviderProfile bridgeProf;
        bridgeProf.id = QStringLiteral("mcp_bridge");
        bridgeProf.displayName = QStringLiteral("MCP Named Pipe Bridge");
        bridgeProf.provider = AiProviderType::CustomOpenAi;
        bridgeProf.baseUrl = QStringLiteral("https://mcp-external-client/");
        bridgeProf.model = toolName;

        // 1. Pre-execution privacy & confidential-project guardrail
        auto *host = AiHostRegistry::host();
        QList<int> argPids = AiPrivacyShield::extractProjectIdsFromJson(toolArgs);
        for (int pid : host->resolveProjectIdsFromDocuments(AiPrivacyShield::extractPlotIdsFromJson(toolArgs))) {
            if (pid > 0 && !argPids.contains(pid)) argPids.append(pid);
        }
        if (mAuthzGuard) {
            const bool requiresWrite = !accessDec.isEffectivelyReadOnly();
            const QList<int> checkPids = argPids.isEmpty() ? QList<int>{0} : argPids;
            for (int pid : checkPids) {
                const AiChannelAuthzDecision capDec = mAuthzGuard->authorizeOperation(
                    AiInvocationChannel::BridgeIpc,
                    grantId,
                    QStringLiteral("tools/call:%1").arg(toolName),
                    pid,
                    requiresWrite);
                if (!capDec.allowed) {
                    AiSecurityAuditEvent sev;
                    sev.channel = QStringLiteral("mcp_bridge");
                    sev.outcome = QStringLiteral("blocked");
                    sev.decisionCode = capDec.decisionCode;
                    sev.basis = capDec.reason;
                    sev.providerId = QStringLiteral("mcp_bridge");
                    sev.providerName = QStringLiteral("MCP Named Pipe Bridge");
                    sev.model = toolName;
                    sev.projectIds = pid > 0 ? QList<int>{pid} : QList<int>{};
                    AiSecurityAuditCenter::instance().recordEvent(sev);
                    sendJson(socket, QJsonObject{
                        {"id", id},
                        {"ok", false},
                        {"error_code", capDec.decisionCode},
                        {"error", capDec.reason}
                    });
                    return;
                }
            }
        }
        const AiOutboundCheckResult preCheck = AiPrivacyShield::checkMcpBridgeToolAllowed(
            toolName, toolArgs, argPids, privCfg, false);
        if (!preCheck.allowed) {
            AiPrivacyShield::appendOutboundAuditEntry(
                QStringLiteral("mcp_bridge"), bridgeProf, argPids, 1, 0,
                AiOutboundTransformStats{}, false, true, preCheck.blockReason);
            sendJson(socket, QJsonObject{{"id", id}, {"ok", false}, {"error", preCheck.blockReason}});
            return;
        }

        // Unmask inbound arguments if MCP DLP masking is enabled on this connection (NEVER unmask external web tools!)
        if (privCfg.dlpMaskMcpBridge && !AiPrivacyShield::isExternalWebTool(toolName)) {
            auto vit = mSocketVaults.find(socket);
            if (vit != mSocketVaults.end() && !vit.value().isEmpty()) {
                toolArgs = vit.value().unmaskJsonValue(toolArgs).toObject();
            }
        }

        auto sendProtectedBridgeResponse = [this, bridgeProf, privCfg, toolName, argPids](QLocalSocket *sock,
                                                                                           const QJsonValue &reqId,
                                                                                           QJsonObject resObj) {
            if (!sock) return;
            QList<int> allPids = argPids;
            for (int pid : AiPrivacyShield::extractProjectIdsFromJson(resObj)) {
                if (pid > 0 && !allPids.contains(pid)) allPids.append(pid);
            }
            for (int pid : AiHostRegistry::host()->resolveProjectIdsFromDocuments(AiPrivacyShield::extractPlotIdsFromJson(resObj))) {
                if (pid > 0 && !allPids.contains(pid)) allPids.append(pid);
            }
            const bool hasConf = AiPrivacyShield::containsConfidentialFlag(resObj);
            const AiOutboundCheckResult postCheck = AiPrivacyShield::checkMcpBridgeToolAllowed(
                toolName, resObj, allPids, privCfg, hasConf);
            if (!postCheck.allowed) {
                AiPrivacyShield::appendOutboundAuditEntry(
                    QStringLiteral("mcp_bridge"), bridgeProf, allPids, 1, 0,
                    AiOutboundTransformStats{}, false, true, postCheck.blockReason);
                sendJson(sock, QJsonObject{{"id", reqId}, {"ok", false}, {"error", postCheck.blockReason}});
                return;
            }

            AiOutboundTransformStats stats;
            if (privCfg.dlpMaskMcpBridge) {
                AiDlpVault &vault = mSocketVaults[sock];
                vault.setMaskOptions(AiDlpMaskOptions::fromConfig(privCfg));
                vault.setEntityCatalog(AiHostRegistry::host()->buildDlpEntityCatalog(allPids, privCfg));
                int maskedHits = 0;
                resObj = vault.maskJsonValue(resObj, privCfg.customProtectedTerms, &maskedHits).toObject();
                stats.maskingApplied = true;
                stats.maskedOccurrences = maskedHits;
                stats.uniqueMaskedItems = vault.uniqueCount();
            }
            const qint64 bytes = QJsonDocument(resObj).toJson(QJsonDocument::Compact).size();
            AiPrivacyShield::appendOutboundAuditEntry(
                QStringLiteral("mcp_bridge"), bridgeProf, allPids, 1, bytes,
                stats, false, false);
            resObj.insert("id", reqId);
            sendJson(sock, resObj);
        };

        // Run heavy tools (DWG/Office/PDF/OCR) off the GUI thread so VProject stays responsive
        if (AiAgentService::isHeavyBackgroundTool(toolName)) {
            AiBackgroundToolTask task;
            QString prepErr;
            AiToolAccessDecision prepDec;
            if (!mService->prepareBackgroundTool(toolName, toolArgs, bridgeCtx, task, &prepErr, &prepDec)) {
                if (!prepDec.allowed && !prepDec.denialCode.isEmpty()) {
                    QJsonObject denied = AiToolAccessPolicy::makeDeniedResponse(prepDec);
                    denied.insert("id", id);
                    sendJson(socket, denied);
                    return;
                }
                sendJson(socket, QJsonObject{
                    {"id", id},
                    {"ok", false},
                    {"error", prepErr.isEmpty() ? QStringLiteral("Failed to prepare tool.") : prepErr}
                });
                return;
            }
            QPointer<AiBridgeServer> selfGuard(this);
            QPointer<QLocalSocket> sockGuard(socket);
            QThread *worker = QThread::create([selfGuard, sockGuard, task, id, sendProtectedBridgeResponse]() {
#ifdef Q_OS_WIN
                const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif
                const QJsonObject rawRes = AiAgentService::executeBackgroundTool(task.toolName, task.workerArgs);
#ifdef Q_OS_WIN
                if (SUCCEEDED(comHr)) CoUninitialize();
#endif
                QMetaObject::invokeMethod(QCoreApplication::instance(), [selfGuard, sockGuard, task, rawRes, id, sendProtectedBridgeResponse]() {
                    if (!selfGuard || !selfGuard->mService) return;
                    QJsonObject finalRes = selfGuard->mService->finalizeBackgroundTool(task, rawRes);
                    if (sockGuard) {
                        sendProtectedBridgeResponse(sockGuard, id, finalRes);
                    }
                }, Qt::QueuedConnection);
            });
            connect(worker, &QThread::finished, worker, &QObject::deleteLater);
            worker->start();
            return;
        }

        QJsonObject res = mService->executeTool(toolName, toolArgs, bridgeCtx);
        sendProtectedBridgeResponse(socket, id, res);
        return;
    }

    sendJson(socket, QJsonObject{
        {"id", id},
        {"ok", false},
        {"error", QString("Unknown method: %1").arg(method)}
    });
}

void AiBridgeServer::sendJson(QLocalSocket *socket, const QJsonObject &obj)
{
    if (!socket || socket->state() != QLocalSocket::ConnectedState) {
        return;
    }
    QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    payload.append('\n');
    socket->write(payload);
    socket->flush();
}
