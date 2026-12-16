#ifndef AIBRIDGESERVER_H
#define AIBRIDGESERVER_H

#include "AiCore_global.h"
#include "AiPrivacyShield.h"
#include "AiToolAccessPolicy.h"

#include <QHash>
#include <QObject>
#include <QString>

class QLocalServer;
class QLocalSocket;
class AiAgentService;
class AiChannelAuthzGuard;

/// Local IPC server (Windows Named Pipe via QLocalServer) that exposes AiAgentService
/// to external MCP servers and autonomous agents using newline-delimited JSON-RPC.
class AICORE_EXPORT AiBridgeServer : public QObject
{
    Q_OBJECT
public:
    explicit AiBridgeServer(AiAgentService *service, QObject *parent = nullptr);
    ~AiBridgeServer() override;

    bool start(const QString &customServerName = QString());
    void stop();

    void setAccessContextOverride(const AiToolExecutionContext &ctx);
    void clearAccessContextOverride();

    void setChannelAuthzGuard(AiChannelAuthzGuard *guard);
    AiChannelAuthzGuard *channelAuthzGuard() const { return mAuthzGuard; }
    void setChannelEnabled(bool enabled);
    bool isChannelEnabled() const { return mChannelEnabled; }

    QString serverName() const { return mServerName; }
    QString fullPipePath() const;
    QString discoveryFilePath() const { return mDiscoveryFilePath; }
    bool isRunning() const;

private slots:
    void onNewConnection();
    void onReadyRead();
    void onDisconnected();

private:
    void handleRequestLine(QLocalSocket *socket, const QByteArray &line);
    void sendJson(QLocalSocket *socket, const QJsonObject &obj);
    void writeDiscoveryFile();
    void removeDiscoveryFile();

    AiAgentService *mService;
    QLocalServer *mServer;
    QHash<QLocalSocket *, QByteArray> mBuffers;
    QHash<QLocalSocket *, AiDlpVault> mSocketVaults;
    QString mServerName;
    QString mDiscoveryFilePath;
    bool mHasAccessContextOverride = false;
    AiToolExecutionContext mAccessContextOverride;
    bool mChannelEnabled = true;
    AiChannelAuthzGuard *mAuthzGuard = nullptr;
};

#endif // AIBRIDGESERVER_H
