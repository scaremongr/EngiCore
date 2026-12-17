#ifndef AIPROFILESEPARATIONGUARD_H
#define AIPROFILESEPARATIONGUARD_H

#include "AiCore_global.h"
#include "intl/AiUnitCatalog.h"
#include "security/AiDataResidencyAndNerEvaluator.h"
#include "security/AiUnifiedPolicyEngine.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiExecutionLocaleProfile
{
    QString uiLanguage = QStringLiteral("ru");
    QString sourceDocumentLocale = QStringLiteral("ru-RU");
    AiUnitProfile unitProfile = AiUnitProfile::MetricIso;
    QString standardsPackId;
    QString standardsPackVersion;
    QString calculationProfileId;
    QString dlpCategoryPackId;
    QStringList dlpExtraCategories;
    AiResidencyPolicyProfile residencyPolicy;

    QJsonObject toJson() const;
};

enum class AiNormVerificationStatus
{
    VerifiedCurrent = 0,
    StaleCache,
    Unverified
};

struct AICORE_EXPORT AiNormReferenceRecord
{
    QString normId;
    QString publisher;
    QString edition;
    QString verifiedAtUtcIso;
    QString scope;
    QString sourceRef;
    bool confirmedSource = false;
    int maxCacheAgeDays = 90;
    bool fromCache = false;
};

struct AICORE_EXPORT AiNormEvaluationResult
{
    AiNormVerificationStatus status = AiNormVerificationStatus::Unverified;
    QString statusCode;
    QString statusLabelRu;
    bool canUseAsCurrentConclusion = false;
    bool isStaleCache = false;
    int cacheAgeDays = -1;
    QString reason;
    AiNormReferenceRecord record;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiPackPolicyMergeResult
{
    AiPolicyRequest effectiveRequest;
    AiResidencyPolicyProfile effectiveResidency;
    AiPolicyDecision decision;
    QStringList rejectedRelaxations;
    bool packAttemptedChannelRelaxation = false;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiProfileSeparationGuard
{
public:
    static AiExecutionLocaleProfile switchUiLanguage(const AiExecutionLocaleProfile& profile,
                                                     const QString& newUiLanguage);

    static AiResidencyTransferDecision evaluateResidencyTransfer(const AiExecutionLocaleProfile& profile,
                                                                   const QString& providerId,
                                                                   const QString& providerZone,
                                                                   int providerRetentionHours,
                                                                   const QStringList& dataCategories);

    static AiNormEvaluationResult evaluateNormReference(const AiNormReferenceRecord& rec,
                                                        qint64 nowUtcMs = 0);

    static AiPackPolicyMergeResult applyProjectPackPolicy(const AiPolicyRequest& baseRequest,
                                                          const AiResidencyPolicyProfile& baseResidency,
                                                          const QJsonObject& packPolicyJson,
                                                          qint64 nowUtcMs = 0);
};

#endif // AIPROFILESEPARATIONGUARD_H
