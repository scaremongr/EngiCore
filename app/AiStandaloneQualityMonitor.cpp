#include "AiStandaloneQualityMonitor.h"

#include "AiCoreSdk.h"
#include "AiHostBridge.h"
#include "AiRuntimeTelemetry.h"

#include <QCoreApplication>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QMetaObject>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>

#include <algorithm>

namespace {

constexpr auto kEnabledKey = "standalone/quality_enabled";
constexpr auto kAllowDetailsKey = "standalone/quality_allow_details";
constexpr auto kShowPromptKey = "standalone/quality_show_prompt";
constexpr auto kDirKey = "standalone/quality_dir";
constexpr auto kRetentionKey = "standalone/quality_retention_days";
constexpr int kMaxSeenIds = 512;
constexpr int kMaxWritesPerMinute = 60;
constexpr int kFlushIntervalMs = 30000;
constexpr qint64 kMaxAnomalyFileBytes = 8 * 1024 * 1024;

QSettings hostQualitySettings()
{
    const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
    return QSettings(QSettings::defaultFormat(), QSettings::UserScope, id.settingsOrg, id.settingsApp);
}

const QRegularExpression &dimRegex()
{
    static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$"));
    return re;
}

const QRegularExpression &uuidV4Regex()
{
    static const QRegularExpression re(
        QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$"));
    return re;
}

const QSet<QString> &allowedDeliveries()
{
    static const QSet<QString> s = {
        QStringLiteral("answer"),
        QStringLiteral("verified_delivery"),
        QStringLiteral("draft"),
        QStringLiteral("partial_result"),
        QStringLiteral("error")
    };
    return s;
}

const QSet<QString> &allowedReasons()
{
    static const QSet<QString> s = {
        QStringLiteral("incorrect"),
        QStringLiteral("incomplete"),
        QStringLiteral("missing_files"),
        QStringLiteral("slow"),
        QStringLiteral("freeze"),
        QStringLiteral("misunderstood"),
        QStringLiteral("other")
    };
    return s;
}

const QSet<QString> &allowedOptionalDims()
{
    static const QSet<QString> s = {
        QStringLiteral("aicore_build_id"),
        QStringLiteral("dwg_build_id"),
        QStringLiteral("app_version"),
        QStringLiteral("aicore_version"),
        QStringLiteral("dwg_core_version"),
        QStringLiteral("runner_type"),
        QStringLiteral("operation_class"),
        QStringLiteral("provider_type"),
        QStringLiteral("verification_status"),
        QStringLiteral("model_tag"),
        QStringLiteral("execution_mode"),
        QStringLiteral("reasoning_effort"),
        QStringLiteral("outcome_signal")
    };
    return s;
}

const QSet<QString> &allowedOutcomeSignals()
{
    static const QSet<QString> s = {
        QStringLiteral("none"),
        QStringLiteral("plan_staged"),
        QStringLiteral("plan_approved"),
        QStringLiteral("plan_discarded"),
        QStringLiteral("plan_abandoned"),
        QStringLiteral("artifact_opened"),
        QStringLiteral("turn_undone")
    };
    return s;
}

const QSet<QString> &allowedOptionalIntMetrics()
{
    static const QSet<QString> s = {
        QStringLiteral("turn_ms"),
        QStringLiteral("ttft_ms"),
        QStringLiteral("tool_calls"),
        QStringLiteral("tool_errors"),
        QStringLiteral("max_gui_stall_ms")
    };
    return s;
}

const QSet<QString> &allowedVerificationStatuses()
{
    static const QSet<QString> s = {
        QStringLiteral("verified"),
        QStringLiteral("unverified"),
        QStringLiteral("failed"),
        QStringLiteral("not_applicable"),
        QStringLiteral("unknown")
    };
    return s;
}

const QSet<QString> &allowedSnapshotKeys()
{
    static const QSet<QString> s = {
        QStringLiteral("schema_version"),
        QStringLiteral("answer_id"),
        QStringLiteral("revision"),
        QStringLiteral("day"),
        QStringLiteral("build_id"),
        QStringLiteral("delivery"),
        QStringLiteral("rating"),
        QStringLiteral("reason")
    };
    return s;
}

QString reasonTitleRu(const QString &reason)
{
    if (reason == QLatin1String("incorrect")) return QStringLiteral("Неверный результат");
    if (reason == QLatin1String("incomplete")) return QStringLiteral("Задача не выполнена");
    if (reason == QLatin1String("missing_files")) return QStringLiteral("Файлы потеряны или перепутаны");
    if (reason == QLatin1String("slow")) return QStringLiteral("Слишком долго");
    if (reason == QLatin1String("freeze")) return QStringLiteral("Интерфейс завис");
    if (reason == QLatin1String("misunderstood")) return QStringLiteral("Задача понята неверно");
    if (reason == QLatin1String("other")) return QStringLiteral("Другая проблема");
    return reason;
}

QString csvEscape(const QString &val)
{
    QString out = val;
    out.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    if (out.contains(QLatin1Char(';')) || out.contains(QLatin1Char(',')) ||
        out.contains(QLatin1Char('"')) || out.contains(QLatin1Char('\n'))) {
        return QStringLiteral("\"") + out + QStringLiteral("\"");
    }
    return out;
}

QString htmlEsc(const QString &val)
{
    return val.toHtmlEscaped();
}

void rememberSeenId(QSet<QString> &set, QStringList &order, const QString &id)
{
    if (id.isEmpty() || set.contains(id)) return;
    set.insert(id);
    order.append(id);
    while (order.size() > kMaxSeenIds) {
        set.remove(order.takeFirst());
    }
}

QString metricsCompositeKey(const QJsonObject &e)
{
    return QStringList{
        e.value(QStringLiteral("bucket_date")).toString(),
        e.value(QStringLiteral("build_id")).toString(),
        e.value(QStringLiteral("aicore_build_id")).toString(),
        e.value(QStringLiteral("runner_type")).toString(),
        e.value(QStringLiteral("execution_mode")).toString(),
        e.value(QStringLiteral("provider_type")).toString(),
        e.value(QStringLiteral("tool_name")).toString(),
        e.value(QStringLiteral("unit")).toString()
    }.join(QLatin1Char('|'));
}

QString formatPct(qint64 num, qint64 den)
{
    if (den <= 0) return QStringLiteral("н/д");
    return QStringLiteral("%1%").arg(100.0 * double(num) / double(den), 0, 'f', 1);
}

QString pctOrUnknown(qint64 num, qint64 den)
{
    if (den <= 0) return QStringLiteral("Нет оценок");
    return QStringLiteral("%1 из %2 (%3)").arg(num).arg(den).arg(formatPct(num, den));
}

bool readJsonObjectFile(const QString &path, QJsonObject *out)
{
    QFile f(path);
    if (!f.exists() || f.size() > 16 * 1024 * 1024 || !f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return false;
    if (out) *out = doc.object();
    return true;
}

bool writeJsonObjectAtomic(const QString &path, const QJsonObject &obj, bool compact = false)
{
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) return false;
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return false;
    const QByteArray bytes = QJsonDocument(obj).toJson(compact ? QJsonDocument::Compact : QJsonDocument::Indented);
    return f.write(bytes) == bytes.size() && f.commit();
}

} // namespace

AiStandaloneQualityMonitor::AiStandaloneQualityMonitor(QObject *parent)
    : AiQualitySink(parent)
{
    mFlushTimer = new QTimer(this);
    mFlushTimer->setInterval(kFlushIntervalMs);
    connect(mFlushTimer, &QTimer::timeout, this, &AiStandaloneQualityMonitor::flushTimerTick);

    loadConfig();
    buildIdentityMetadata();
    if (mEnabled && !mDirectory.isEmpty()) {
        activateSinks();
    }
}

AiStandaloneQualityMonitor::~AiStandaloneQualityMonitor()
{
    shutdown();
}

QString AiStandaloneQualityMonitor::defaultDirectory()
{
    QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation).trimmed();
    if (base.isEmpty()) {
        const AiHostAppIdentity id = AiHostRegistry::host()->appIdentity();
        base = QDir(QDir::tempPath()).filePath(id.appDataSubdir.isEmpty() ? QStringLiteral("AiEngineer_AI") : id.appDataSubdir);
    }
    return QDir::cleanPath(QDir(base).filePath(QStringLiteral("quality")));
}

QString AiStandaloneQualityMonitor::sanitizeDim(const QString &raw, const QString &fallback)
{
    QString s = raw.trimmed();
    s.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_.-]")), QStringLiteral("-"));
    if (s.isEmpty() || !s.at(0).isLetterOrNumber()) return fallback;
    s = s.left(64);
    return dimRegex().match(s).hasMatch() ? s : fallback;
}

void AiStandaloneQualityMonitor::loadConfig()
{
    QSettings st = hostQualitySettings();
    mEnabled = st.value(QLatin1String(kEnabledKey), false).toBool();
    mAllowDetails = st.value(QLatin1String(kAllowDetailsKey), true).toBool();
    mCaptureAllTurns = st.value(QStringLiteral("quality/capture_all_turns"), false).toBool();
    mShowInteractivePrompt = st.value(QLatin1String(kShowPromptKey), true).toBool();
    const QString savedDir = st.value(QLatin1String(kDirKey)).toString().trimmed();
    mDirectory = savedDir.isEmpty() ? defaultDirectory() : QDir::cleanPath(savedDir);
    mRetentionDays = qBound(7, st.value(QLatin1String(kRetentionKey), 90).toInt(), 365);

    // Explicit CLI pilot flag overrides directory for the current session only.
    if (auto *app = QCoreApplication::instance()) {
        const QString pilotPath = app->property("aiQualityPilotPath").toString().trimmed();
        if (!pilotPath.isEmpty() && QDir::isAbsolutePath(pilotPath)) {
            mDirectory = QDir::cleanPath(pilotPath);
            mEnabled = true;
        }
    }
}

void AiStandaloneQualityMonitor::saveConfig() const
{
    QSettings st = hostQualitySettings();
    st.setValue(QLatin1String(kEnabledKey), mEnabled);
    st.setValue(QLatin1String(kAllowDetailsKey), mAllowDetails);
    st.setValue(QStringLiteral("quality/capture_all_turns"), mCaptureAllTurns);
    st.setValue(QLatin1String(kShowPromptKey), mShowInteractivePrompt);
    st.setValue(QLatin1String(kDirKey), mDirectory);
    st.setValue(QLatin1String(kRetentionKey), mRetentionDays);
    st.sync();
}

void AiStandaloneQualityMonitor::buildIdentityMetadata()
{
    const QString appVer = sanitizeDim(QCoreApplication::applicationVersion(), QStringLiteral("1.0.0"));
    const QString coreRev = sanitizeDim(QString::fromLatin1(aiCoreBuildRevision()), QStringLiteral("unknown"));
    const QString uiRev = sanitizeDim(QString::fromLatin1(aiCoreUiBuildRevision()), coreRev);
    const QString coreVer = sanitizeDim(QString::fromLatin1(aiCoreSdkVersion()), QStringLiteral("1.0.0"));

    QString explicitBuild;
    if (auto *app = QCoreApplication::instance()) {
        explicitBuild = app->property("aiQualityBuild").toString().trimmed();
    }
    if (!explicitBuild.isEmpty()) {
        mBuildId = sanitizeDim(explicitBuild, QStringLiteral("AiEngineer-%1-%2").arg(appVer, coreRev));
    } else {
        mBuildId = sanitizeDim(QStringLiteral("AiEngineer-%1-%2").arg(appVer, coreRev), QStringLiteral("AiEngineer-unknown"));
    }

    mMetadata = QJsonObject{
        {QStringLiteral("app_version"), appVer},
        {QStringLiteral("aicore_version"), coreVer},
        {QStringLiteral("aicore_build_id"), sanitizeDim(QStringLiteral("aicore-%1").arg(uiRev), QStringLiteral("unknown"))},
        {QStringLiteral("dwg_build_id"), QStringLiteral("unknown")},
        {QStringLiteral("dwg_core_version"), QStringLiteral("unknown")}
    };
}

bool AiStandaloneQualityMonitor::available() const
{
    return mEnabled && !mShutdownDone && !mDirectory.isEmpty() && QDir::isAbsolutePath(mDirectory);
}

QString AiStandaloneQualityMonitor::buildId() const
{
    return mBuildId;
}

quint64 AiStandaloneQualityMonitor::contextGeneration() const
{
    QMutexLocker lk(&mMutex);
    return mGeneration;
}

QJsonObject AiStandaloneQualityMonitor::metadata() const
{
    return mMetadata;
}

void AiStandaloneQualityMonitor::recordContextDrop()
{
    QMutexLocker lk(&mMutex);
    mStats.contextDropped += 1;
}

void AiStandaloneQualityMonitor::activateSinks()
{
    if (mShutdownDone || mDirectory.isEmpty()) return;
    QDir().mkpath(mDirectory);
    QDir().mkpath(QDir(mDirectory).filePath(QStringLiteral("runtime")));

    {
        QMutexLocker lk(&mMutex);
        mGeneration += 1;
        mRateWindowStartMs = 0;
        mRateWindowCount = 0;
    }

    install();

    auto &tel = AiRuntimeTelemetry::instance();
    if (mTelemetryToken != 0) {
        tel.unregisterTelemetrySink(mTelemetryToken);
        mTelemetryToken = 0;
    }
    tel.setTelemetryContext(QJsonObject{
        {QStringLiteral("environment"), QStringLiteral("test")},
        {QStringLiteral("host_kind"), QStringLiteral("standalone")},
        {QStringLiteral("build_id"), mBuildId},
        {QStringLiteral("aicore_build_id"), mMetadata.value(QStringLiteral("aicore_build_id")).toString()},
        {QStringLiteral("dwg_build_id"), mMetadata.value(QStringLiteral("dwg_build_id")).toString()},
        {QStringLiteral("app_version"), mMetadata.value(QStringLiteral("app_version")).toString()},
        {QStringLiteral("aicore_version"), mMetadata.value(QStringLiteral("aicore_version")).toString()},
        {QStringLiteral("dwg_core_version"), mMetadata.value(QStringLiteral("dwg_core_version")).toString()},
        {QStringLiteral("remote_enabled"), true}
    });
    mTelemetryToken = tel.registerTelemetrySink(
        [this](const QJsonObject &rec) { handleAnomalyRecord(rec); },
        [this](const QJsonObject &batch) { handleMetricsBatch(batch); }
    );
    if (mFlushTimer && !mFlushTimer->isActive()) {
        mFlushTimer->start();
    }
}

void AiStandaloneQualityMonitor::deactivateSinks(bool flushTelemetry)
{
    if (mFlushTimer && mFlushTimer->isActive()) {
        mFlushTimer->stop();
    }
    auto &tel = AiRuntimeTelemetry::instance();
    if (flushTelemetry && mTelemetryToken != 0) {
        tel.flushPendingTelemetry(true);
    }
    if (mTelemetryToken != 0) {
        tel.unregisterTelemetrySink(mTelemetryToken);
        mTelemetryToken = 0;
    }
    tel.setTelemetryContext(QJsonObject{
        {QStringLiteral("environment"), QStringLiteral("test")},
        {QStringLiteral("host_kind"), QStringLiteral("standalone")},
        {QStringLiteral("build_id"), mBuildId},
        {QStringLiteral("remote_enabled"), false}
    });
    {
        QMutexLocker lk(&mMutex);
        mGeneration += 1;
    }
    revoke();
}

void AiStandaloneQualityMonitor::configure(bool enabled, const QString &dirPath, int retentionDays, bool persist)
{
    const QString cleanedDir = dirPath.trimmed().isEmpty()
        ? defaultDirectory()
        : QDir::cleanPath(dirPath.trimmed());
    const int clampedRet = qBound(7, retentionDays, 365);
    const bool changed = (enabled != mEnabled) || (cleanedDir != mDirectory) || (clampedRet != mRetentionDays);
    if (!changed && !persist) return;

    const bool wasEnabled = mEnabled;
    const bool dirChanged = (cleanedDir != mDirectory);

    if (wasEnabled && (!enabled || dirChanged)) {
        deactivateSinks(true);
    }
    mEnabled = enabled && QDir::isAbsolutePath(cleanedDir);
    mDirectory = cleanedDir;
    mRetentionDays = clampedRet;

    if (persist) saveConfig();
    buildIdentityMetadata();

    if (mEnabled && (!wasEnabled || dirChanged)) {
        activateSinks();
    }
    emit configChanged();
    emit dataChanged();
}

void AiStandaloneQualityMonitor::setEnabled(bool enabled)
{
    configure(enabled, mDirectory, mRetentionDays, true);
}

void AiStandaloneQualityMonitor::setAllowDetails(bool allow)
{
    if (mAllowDetails == allow) return;
    mAllowDetails = allow;
    saveConfig();
    emit configChanged();
}

void AiStandaloneQualityMonitor::setCaptureAllTurns(bool allow)
{
    if (mCaptureAllTurns == allow) return;
    mCaptureAllTurns = allow;
    saveConfig();
    emit configChanged();
}

void AiStandaloneQualityMonitor::setShowInteractivePrompt(bool show)
{
    if (mShowInteractivePrompt == show) return;
    mShowInteractivePrompt = show;
    saveConfig();
    emit configChanged();
}

void AiStandaloneQualityMonitor::setDirectory(const QString &dirPath)
{
    configure(mEnabled, dirPath, mRetentionDays, true);
}

void AiStandaloneQualityMonitor::setRetentionDays(int days)
{
    configure(mEnabled, mDirectory, days, true);
}

void AiStandaloneQualityMonitor::shutdown()
{
    if (mShutdownDone) return;
    mShutdownDone = true;
    deactivateSinks(true);
}

void AiStandaloneQualityMonitor::flushTimerTick()
{
    if (available() && mTelemetryToken != 0) {
        AiRuntimeTelemetry::instance().flushPendingTelemetry(false);
    }
}

bool AiStandaloneQualityMonitor::validateSnapshot(const QJsonObject &item, QString *errOut) const
{
    for (auto it = item.constBegin(); it != item.constEnd(); ++it) {
        if (!allowedSnapshotKeys().contains(it.key())
            && !allowedOptionalDims().contains(it.key())
            && !allowedOptionalIntMetrics().contains(it.key())) {
            if (errOut) *errOut = QStringLiteral("unexpected_field");
            return false;
        }
    }
    for (const QString &k : allowedSnapshotKeys()) {
        if (!item.contains(k)) {
            if (errOut) *errOut = QStringLiteral("missing_field");
            return false;
        }
    }
    if (!item.value(QStringLiteral("schema_version")).isDouble() ||
        item.value(QStringLiteral("schema_version")).toInt() != 1) {
        if (errOut) *errOut = QStringLiteral("schema_version");
        return false;
    }
    const QString aid = item.value(QStringLiteral("answer_id")).toString();
    if (!uuidV4Regex().match(aid).hasMatch()) {
        if (errOut) *errOut = QStringLiteral("answer_id");
        return false;
    }
    if (!item.value(QStringLiteral("revision")).isDouble()) {
        if (errOut) *errOut = QStringLiteral("revision_type");
        return false;
    }
    const int rev = item.value(QStringLiteral("revision")).toInt(-1);
    if (rev < 1 || rev > 32) {
        if (errOut) *errOut = QStringLiteral("revision_range");
        return false;
    }
    const QString dayStr = item.value(QStringLiteral("day")).toString();
    const QDate day = QDate::fromString(dayStr, Qt::ISODate);
    const QDate todayUtc = QDateTime::currentDateTimeUtc().date();
    if (!day.isValid() || day < todayUtc.addDays(-31) || day > todayUtc.addDays(1)) {
        if (errOut) *errOut = QStringLiteral("day_window");
        return false;
    }
    const QString build = item.value(QStringLiteral("build_id")).toString();
    if (!dimRegex().match(build).hasMatch()) {
        if (errOut) *errOut = QStringLiteral("build_id");
        return false;
    }
    const QString delivery = item.value(QStringLiteral("delivery")).toString();
    if (!allowedDeliveries().contains(delivery)) {
        if (errOut) *errOut = QStringLiteral("delivery");
        return false;
    }
    const QString rating = item.value(QStringLiteral("rating")).toString();
    const QString reason = item.value(QStringLiteral("reason")).toString();
    const bool validOutcome =
        ((rating == QLatin1String("unrated") || rating == QLatin1String("positive")) && reason == QLatin1String("none")) ||
        (rating == QLatin1String("negative") && allowedReasons().contains(reason));
    if (!validOutcome) {
        if (errOut) *errOut = QStringLiteral("outcome");
        return false;
    }
    for (const QString &k : allowedOptionalDims()) {
        if (!item.contains(k)) continue;
        const QString val = item.value(k).toString();
        if (!item.value(k).isString() || !dimRegex().match(val).hasMatch()) {
            if (errOut) *errOut = k;
            return false;
        }
        if (k == QLatin1String("verification_status") && !allowedVerificationStatuses().contains(val)) {
            if (errOut) *errOut = k;
            return false;
        }
        if (k == QLatin1String("outcome_signal") && !allowedOutcomeSignals().contains(val)) {
            if (errOut) *errOut = k;
            return false;
        }
    }
    for (const QString &k : allowedOptionalIntMetrics()) {
        if (!item.contains(k)) continue;
        const QJsonValue v = item.value(k);
        if (!v.isDouble()) {
            if (errOut) *errOut = k;
            return false;
        }
        const qint64 iv = v.toInteger(-1);
        const double dv = v.toDouble(-1.0);
        if (double(iv) != dv || iv < 0 || iv > 86400000) {
            if (errOut) *errOut = k;
            return false;
        }
    }
    return true;
}

void AiStandaloneQualityMonitor::submit(const QJsonObject &item)
{
    const QString aid = item.value(QStringLiteral("answer_id")).toString();
    const int rev = item.value(QStringLiteral("revision")).toInt(-1);
    auto finish = [this, aid, rev](bool accepted) {
        QMetaObject::invokeMethod(this, [this, aid, rev, accepted]() {
            emit completed(aid, rev, accepted);
        }, Qt::QueuedConnection);
    };

    if (!available()) {
        recordContextDrop();
        finish(false);
        return;
    }
    const bool hasIncidentDetails = item.contains(QStringLiteral("incident_details"))
        && item.value(QStringLiteral("incident_details")).isObject();
    const QJsonObject incidentDetails = hasIncidentDetails
        ? item.value(QStringLiteral("incident_details")).toObject()
        : QJsonObject{};
    QJsonObject tier1Item = item;
    tier1Item.remove(QStringLiteral("incident_details"));
    if (!tier1Item.contains(QStringLiteral("outcome_signal"))) {
        tier1Item.insert(QStringLiteral("outcome_signal"), QStringLiteral("none"));
    }
    if (!validateSnapshot(tier1Item, nullptr)) {
        QMutexLocker lk(&mMutex);
        mStats.invalid += 1;
        finish(false);
        return;
    }

    const QString filePath = QDir(mDirectory).filePath(aid + QStringLiteral(".json"));
    QJsonObject existing;
    const bool hasExisting = readJsonObjectFile(filePath, &existing);
    if (hasExisting) {
        const bool sameIdentity =
            existing.value(QStringLiteral("day")).toString() == tier1Item.value(QStringLiteral("day")).toString() &&
            existing.value(QStringLiteral("build_id")).toString() == tier1Item.value(QStringLiteral("build_id")).toString() &&
            existing.value(QStringLiteral("delivery")).toString() == tier1Item.value(QStringLiteral("delivery")).toString();
        if (!sameIdentity) {
            QMutexLocker lk(&mMutex);
            mStats.conflicts += 1;
            finish(false);
            return;
        }
        const int oldRev = existing.value(QStringLiteral("revision")).toInt(0);
        if (oldRev > rev) {
            QMutexLocker lk(&mMutex);
            mStats.stale += 1;
            finish(true);
            return;
        }
        if (oldRev == rev) {
            const bool sameOutcome =
                existing.value(QStringLiteral("rating")).toString() == tier1Item.value(QStringLiteral("rating")).toString() &&
                existing.value(QStringLiteral("reason")).toString() == tier1Item.value(QStringLiteral("reason")).toString() &&
                existing.value(QStringLiteral("outcome_signal")).toString(QStringLiteral("none")) ==
                    tier1Item.value(QStringLiteral("outcome_signal")).toString(QStringLiteral("none"));
            QMutexLocker lk(&mMutex);
            if (sameOutcome) {
                mStats.duplicates += 1;
                finish(true);
            } else {
                mStats.conflicts += 1;
                finish(false);
            }
            return;
        }
        // Preserve initial turn dimensions & non-zero W7 metrics across revision updates (matching fn_ai_quality_feedback_v1)
        for (const QString &dimKey : allowedOptionalDims()) {
            if (dimKey == QLatin1String("outcome_signal")) continue;
            const QString curVal = tier1Item.value(dimKey).toString();
            if ((curVal.isEmpty() || curVal == QLatin1String("unknown")) && existing.contains(dimKey)) {
                tier1Item.insert(dimKey, existing.value(dimKey));
            }
        }
        for (const QString &metKey : allowedOptionalIntMetrics()) {
            if (tier1Item.value(metKey).toInteger(0) <= 0 && existing.value(metKey).toInteger(0) > 0) {
                tier1Item.insert(metKey, existing.value(metKey));
            }
        }
    }

    {
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        QMutexLocker lk(&mMutex);
        if (mRateWindowStartMs == 0 || nowMs - mRateWindowStartMs >= 60000) {
            mRateWindowStartMs = nowMs;
            mRateWindowCount = 1;
        } else if (mRateWindowCount >= kMaxWritesPerMinute) {
            mStats.rateLimited += 1;
            finish(false);
            return;
        } else {
            mRateWindowCount += 1;
        }
    }

    if (!writeJsonObjectAtomic(filePath, tier1Item, true)) {
        QMutexLocker lk(&mMutex);
        mStats.ioErrors += 1;
        finish(false);
        return;
    }
    const QString incDir = QDir(mDirectory).filePath(QStringLiteral("incidents"));
    const QString incPath = QDir(incDir).filePath(aid + QStringLiteral(".json"));
    const QString curRating = tier1Item.value(QStringLiteral("rating")).toString();
    if (mAllowDetails &&
        (curRating == QLatin1String("negative") ||
         (curRating == QLatin1String("unrated") && (hasIncidentDetails || QFileInfo::exists(incPath))))) {
        if (hasIncidentDetails && !incidentDetails.isEmpty()) {
            QJsonObject incObj = incidentDetails;
            incObj.insert(QStringLiteral("answer_id"), aid);
            incObj.insert(QStringLiteral("day"), tier1Item.value(QStringLiteral("day")));
            incObj.insert(QStringLiteral("received_at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
            incObj.insert(QStringLiteral("revision"), rev);
            incObj.insert(QStringLiteral("build_id"), tier1Item.value(QStringLiteral("build_id")));
            incObj.insert(QStringLiteral("aicore_build_id"), tier1Item.value(QStringLiteral("aicore_build_id")));
            incObj.insert(QStringLiteral("operation_class"), tier1Item.value(QStringLiteral("operation_class")));
            incObj.insert(QStringLiteral("provider_type"), tier1Item.value(QStringLiteral("provider_type")));
            incObj.insert(QStringLiteral("runner_type"), tier1Item.value(QStringLiteral("runner_type")));
            incObj.insert(QStringLiteral("delivery"), tier1Item.value(QStringLiteral("delivery")));
            incObj.insert(QStringLiteral("verification_status"), tier1Item.value(QStringLiteral("verification_status")));
            incObj.insert(QStringLiteral("rating"), tier1Item.value(QStringLiteral("rating")));
            incObj.insert(QStringLiteral("reason"), tier1Item.value(QStringLiteral("reason")));
            incObj.insert(QStringLiteral("model_tag"), tier1Item.value(QStringLiteral("model_tag")));
            incObj.insert(QStringLiteral("outcome_signal"), tier1Item.value(QStringLiteral("outcome_signal")));
            if (incObj.value(QStringLiteral("turn_ms")).toInt(0) <= 0 && tier1Item.contains(QStringLiteral("turn_ms"))) {
                incObj.insert(QStringLiteral("turn_ms"), tier1Item.value(QStringLiteral("turn_ms")));
            }
            if (incObj.value(QStringLiteral("ttft_ms")).toInt(0) <= 0 && tier1Item.contains(QStringLiteral("ttft_ms"))) {
                incObj.insert(QStringLiteral("ttft_ms"), tier1Item.value(QStringLiteral("ttft_ms")));
            }
            if (incObj.value(QStringLiteral("max_gui_stall_ms")).toInt(0) <= 0 && tier1Item.contains(QStringLiteral("max_gui_stall_ms"))) {
                incObj.insert(QStringLiteral("max_gui_stall_ms"), tier1Item.value(QStringLiteral("max_gui_stall_ms")));
            }
            writeJsonObjectAtomic(incPath, incObj, false);
        } else if (QFileInfo::exists(incPath)) {
            QJsonObject existingInc;
            if (readJsonObjectFile(incPath, &existingInc)) {
                existingInc.insert(QStringLiteral("revision"), rev);
                existingInc.insert(QStringLiteral("outcome_signal"), tier1Item.value(QStringLiteral("outcome_signal")));
                writeJsonObjectAtomic(incPath, existingInc, false);
            }
        }
    } else if (QFileInfo::exists(incPath)) {
        QFile::remove(incPath);
    }
    {
        QMutexLocker lk(&mMutex);
        mStats.accepted += 1;
    }
    finish(true);
    QMetaObject::invokeMethod(this, &AiStandaloneQualityMonitor::dataChanged, Qt::QueuedConnection);
}

void AiStandaloneQualityMonitor::handleMetricsBatch(const QJsonObject &batch)
{
    const QString batchId = batch.value(QStringLiteral("batch_id")).toString().trimmed().toLower();
    if (batchId.isEmpty() || !available()) return;

    QMutexLocker lk(&mMutex);
    if (mSeenBatchIds.contains(batchId)) {
        AiRuntimeTelemetry::instance().notifyTelemetryAck(batchId, QStringLiteral("duplicate"), true);
        return;
    }

    const QString runtimeDir = QDir(mDirectory).filePath(QStringLiteral("runtime"));
    const QString metricsPath = QDir(runtimeDir).filePath(QStringLiteral("daily_metrics.json"));
    QJsonObject doc;
    if (!readJsonObjectFile(metricsPath, &doc)) {
        doc = QJsonObject{{QStringLiteral("schema_version"), 1}, {QStringLiteral("entries"), QJsonArray{}}};
    }

    QMap<QString, QJsonObject> merged;
    const QJsonArray existing = doc.value(QStringLiteral("entries")).toArray();
    for (const QJsonValue &v : existing) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        merged.insert(metricsCompositeKey(o), o);
    }

    static const QStringList kSumFields = {
        QStringLiteral("completed"), QStringLiteral("succeeded"), QStringLiteral("technical_failed"),
        QStringLiteral("cancelled"), QStringLiteral("denied"), QStringLiteral("unknown"),
        QStringLiteral("timed_count"), QStringLiteral("total_duration_ms"),
        QStringLiteral("observed_ms"), QStringLiteral("stalls"),
        QStringLiteral("eligible"), QStringLiteral("dropped")
    };
    const QJsonArray incoming = batch.value(QStringLiteral("entries")).toArray();
    for (const QJsonValue &v : incoming) {
        if (!v.isObject()) continue;
        const QJsonObject in = v.toObject();
        const QString key = metricsCompositeKey(in);
        if (!merged.contains(key)) {
            merged.insert(key, in);
            continue;
        }
        QJsonObject cur = merged.value(key);
        for (const QString &f : kSumFields) {
            cur.insert(f, cur.value(f).toInteger(0) + in.value(f).toInteger(0));
        }
        cur.insert(QStringLiteral("max_duration_ms"),
                   qMax(cur.value(QStringLiteral("max_duration_ms")).toInteger(0),
                        in.value(QStringLiteral("max_duration_ms")).toInteger(0)));
        merged.insert(key, cur);
    }

    QJsonArray outArr;
    for (auto it = merged.cbegin(); it != merged.cend(); ++it) {
        outArr.append(it.value());
    }
    doc.insert(QStringLiteral("schema_version"), 1);
    doc.insert(QStringLiteral("updated_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    doc.insert(QStringLiteral("entries"), outArr);

    if (!writeJsonObjectAtomic(metricsPath, doc, false)) {
        mStats.ioErrors += 1;
        return;
    }
    rememberSeenId(mSeenBatchIds, mBatchIdOrder, batchId);
    mStats.metricsBatchesSaved += 1;
    lk.unlock();

    AiRuntimeTelemetry::instance().notifyTelemetryAck(batchId, QStringLiteral("accepted"), true);
    QMetaObject::invokeMethod(this, &AiStandaloneQualityMonitor::dataChanged, Qt::QueuedConnection);
}

void AiStandaloneQualityMonitor::handleAnomalyRecord(const QJsonObject &record)
{
    const QString eventId = record.value(QStringLiteral("event_id")).toString().trimmed().toLower();
    if (eventId.isEmpty() || !available()) return;

    QMutexLocker lk(&mMutex);
    if (mSeenEventIds.contains(eventId)) {
        AiRuntimeTelemetry::instance().notifyTelemetryAck(eventId, QStringLiteral("duplicate"), false);
        return;
    }

    const QString runtimeDir = QDir(mDirectory).filePath(QStringLiteral("runtime"));
    if (!QDir().mkpath(runtimeDir)) {
        mStats.ioErrors += 1;
        return;
    }
    const QString path = QDir(runtimeDir).filePath(QStringLiteral("anomalies.jsonl"));
    if (QFileInfo(path).size() > kMaxAnomalyFileBytes) {
        QFile::remove(path + QStringLiteral(".prev"));
        QFile::rename(path, path + QStringLiteral(".prev"));
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        mStats.ioErrors += 1;
        return;
    }
    const QByteArray line = QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
    if (f.write(line) != line.size()) {
        mStats.ioErrors += 1;
        return;
    }
    f.close();
    rememberSeenId(mSeenEventIds, mEventIdOrder, eventId);
    mStats.anomaliesSaved += 1;
    lk.unlock();

    AiRuntimeTelemetry::instance().notifyTelemetryAck(eventId, QStringLiteral("accepted"), false);
    QMetaObject::invokeMethod(this, &AiStandaloneQualityMonitor::dataChanged, Qt::QueuedConnection);
}

AiStandaloneDeliveryStats AiStandaloneQualityMonitor::deliveryStats() const
{
    QMutexLocker lk(&mMutex);
    return mStats;
}

AiStandaloneQualityDashboard AiStandaloneQualityMonitor::queryDashboard(const AiStandaloneQualityFilter &filter) const
{
    AiStandaloneQualityDashboard res;
    res.enabled = mEnabled;
    res.directory = mDirectory;
    res.retentionDays = mRetentionDays;
    res.stats = deliveryStats();

    if (mDirectory.isEmpty() || !QDir(mDirectory).exists()) {
        res.qCoverage = tr("Папка мониторинга ещё не создана. Включите локальный сбор, чтобы накапливать данные.");
        res.qWrongAfterSuccess = tr("Нет данных.");
        res.qComparison = tr("Нет данных для сравнения.");
        res.qRuntimeBottlenecks = tr("Нет данных рантайма W7.");
        return res;
    }

    const int period = (filter.periodDays == 14 || filter.periodDays == 30 || filter.periodDays == 90)
        ? filter.periodDays : 7;
    const QDate todayUtc = QDateTime::currentDateTimeUtc().date();
    const QDate fromUtc = todayUtc.addDays(-(period - 1));
    const QString fBuildA = filter.buildA.trimmed();
    const QString fBuildB = filter.buildB.trimmed();
    const QString fOp = filter.operationClass.trimmed();
    const QString fModel = filter.modelTag.trimmed();
    const QString fReason = filter.reason.trimmed();

    QSet<QString> buildsSet;
    QSet<QString> opsSet;
    QSet<QString> modelsSet;
    QMap<QString, qint64> opNegAfterSuccess;
    QMap<QString, AiQualityBuildSummary> byBuild;
    QMap<QString, AiQualityModelSummary> byModel;
    QMap<QString, AiQualityDailyPoint> dailyMap;
    QMap<QString, qint64> compMap;
    QMap<QString, AiStandaloneComplaintRow> compMeta;

    QDate maxSeenDay;
    const QDir dir(mDirectory);
    const QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files);
    for (const QFileInfo &fi : files) {
        if (fi.size() > 8192) continue;
        QJsonObject obj;
        if (!readJsonObjectFile(fi.absoluteFilePath(), &obj)) continue;
        const QDate day = QDate::fromString(obj.value(QStringLiteral("day")).toString(), Qt::ISODate);
        if (!day.isValid() || day < fromUtc || day > todayUtc) continue;
        if (!maxSeenDay.isValid() || day > maxSeenDay) maxSeenDay = day;

        const QString build = obj.value(QStringLiteral("build_id")).toString(QStringLiteral("unknown"));
        const QString delivery = obj.value(QStringLiteral("delivery")).toString();
        const QString rating = obj.value(QStringLiteral("rating")).toString();
        const QString reason = obj.value(QStringLiteral("reason")).toString(QStringLiteral("none"));
        const QString op = obj.value(QStringLiteral("operation_class")).toString(QStringLiteral("unknown"));
        const QString verif = obj.value(QStringLiteral("verification_status")).toString(QStringLiteral("not_applicable"));
        const QString modelTag = obj.value(QStringLiteral("model_tag")).toString(QStringLiteral("unknown")).trimmed().isEmpty()
            ? QStringLiteral("unknown")
            : obj.value(QStringLiteral("model_tag")).toString(QStringLiteral("unknown")).trimmed();
        const QString provType = obj.value(QStringLiteral("provider_type")).toString(QStringLiteral("unknown"));
        const QString outcomeSig = obj.value(QStringLiteral("outcome_signal")).toString(QStringLiteral("none"));
        const qint64 turnMs = obj.value(QStringLiteral("turn_ms")).toInteger(0);
        const qint64 ttftMs = obj.value(QStringLiteral("ttft_ms")).toInteger(0);
        const qint64 toolCalls = obj.value(QStringLiteral("tool_calls")).toInteger(0);
        const qint64 toolErrors = obj.value(QStringLiteral("tool_errors")).toInteger(0);
        const qint64 maxStallMs = obj.value(QStringLiteral("max_gui_stall_ms")).toInteger(0);

        buildsSet.insert(build);
        if (!op.isEmpty()) opsSet.insert(op);
        if (!modelTag.isEmpty()) modelsSet.insert(modelTag);

        if (!fModel.isEmpty() && modelTag != fModel) continue;

        if (verif == QLatin1String("verified")) res.verifiedCount += 1;
        else if (verif == QLatin1String("unverified")) res.unverifiedCount += 1;
        else if (verif == QLatin1String("failed")) res.verificationFailedCount += 1;

        const bool isSuccess = (delivery == QLatin1String("answer") || delivery == QLatin1String("verified_delivery"));
        const bool isFileOp = (!op.isEmpty() && op != QLatin1String("chat_only") && op != QLatin1String("unknown"));
        AiQualityBuildSummary &ba = byBuild[build];
        ba.buildId = build;
        ba.totalAnswers += 1;
        if (isFileOp) {
            ba.fileDeliveries += 1;
            if (verif == QLatin1String("verified") || delivery == QLatin1String("verified_delivery")) {
                ba.verifiedDeliveries += 1;
            }
        }
        if (rating == QLatin1String("positive")) {
            ba.positiveAnswers += 1;
            ba.ratedAnswers += 1;
        } else if (rating == QLatin1String("negative")) {
            ba.negativeAnswers += 1;
            ba.ratedAnswers += 1;
            if (isSuccess) ba.negativeAfterSuccess += 1;
        } else {
            ba.unratedAnswers += 1;
        }

        if (!fBuildA.isEmpty() && build != fBuildA) continue;
        if (!fOp.isEmpty() && op != fOp) continue;
        if (!fReason.isEmpty() && reason != fReason) continue;

        AiQualityModelSummary &ms = byModel[modelTag];
        ms.modelTag = modelTag;
        if (ms.providerType.isEmpty() || ms.providerType == QLatin1String("unknown")) {
            ms.providerType = provType;
        }
        ms.totalAnswers += 1;
        if (rating == QLatin1String("positive")) {
            ms.positiveAnswers += 1;
            ms.ratedAnswers += 1;
        } else if (rating == QLatin1String("negative")) {
            ms.negativeAnswers += 1;
            ms.ratedAnswers += 1;
            if (isSuccess) ms.negativeAfterSuccess += 1;
        } else {
            ms.unratedAnswers += 1;
        }
        if (verif == QLatin1String("verified") || delivery == QLatin1String("verified_delivery")) {
            ms.verifiedAnswers += 1;
        }
        if (outcomeSig == QLatin1String("plan_staged")
            || outcomeSig == QLatin1String("plan_approved")
            || outcomeSig == QLatin1String("plan_discarded")
            || outcomeSig == QLatin1String("plan_abandoned")) {
            ms.plansStaged += 1;
        }
        if (outcomeSig == QLatin1String("plan_approved")) ms.plansApproved += 1;
        else if (outcomeSig == QLatin1String("plan_discarded")) ms.plansDiscarded += 1;
        else if (outcomeSig == QLatin1String("plan_abandoned")) ms.plansAbandoned += 1;
        else if (outcomeSig == QLatin1String("artifact_opened")) ms.artifactsOpened += 1;
        else if (outcomeSig == QLatin1String("turn_undone")) ms.turnsUndone += 1;
        if (turnMs > 0) {
            ms.timedAnswers += 1;
            ms.sumTurnMs += turnMs;
        }
        if (ttftMs > 0) {
            ms.ttftAnswers += 1;
            ms.sumTtftMs += ttftMs;
        }
        ms.toolCalls += toolCalls;
        ms.toolErrors += toolErrors;
        ms.peakGuiStallMs = qMax(ms.peakGuiStallMs, maxStallMs);

        res.totalAnswers += 1;
        if (delivery == QLatin1String("error")) res.deliveryErrors += 1;
        if (rating == QLatin1String("positive")) res.positiveAnswers += 1;
        else if (rating == QLatin1String("negative")) res.negativeAnswers += 1;
        else res.unratedAnswers += 1;

        const QString dayKey = day.toString(Qt::ISODate);
        AiQualityDailyPoint &dp = dailyMap[dayKey];
        dp.dayUtc = dayKey;
        if (rating == QLatin1String("positive")) dp.positive += 1;
        else if (rating == QLatin1String("negative")) {
            if (isSuccess) dp.negativeAfterSuccess += 1;
            else dp.negativeOther += 1;
        } else {
            dp.unrated += 1;
        }

        if (rating == QLatin1String("negative") && isSuccess) {
            res.negativeAfterSuccess += 1;
            opNegAfterSuccess[op] += 1;
            const QString ckey = QStringList{dayKey, build, delivery, op, verif, reason}.join(QLatin1Char('|'));
            compMap[ckey] += 1;
            AiStandaloneComplaintRow row;
            row.dayUtc = dayKey;
            row.buildId = build;
            row.delivery = delivery;
            row.operationClass = op;
            row.verificationStatus = verif;
            row.reason = reason;
            row.count = compMap[ckey];
            compMeta[ckey] = row;
        }
    }

    res.ratedAnswers = res.positiveAnswers + res.negativeAnswers;
    res.smallSample = (res.ratedAnswers < 10);
    res.observedBuilds = buildsSet.values();
    res.observedBuilds.sort();
    res.observedOperations = opsSet.values();
    res.observedOperations.sort();
    res.observedModels = modelsSet.values();
    res.observedModels.sort();
    res.modelRows = byModel.values();
    std::sort(res.modelRows.begin(), res.modelRows.end(),
              [](const AiQualityModelSummary &a, const AiQualityModelSummary &b) {
                  if (a.totalAnswers != b.totalAnswers) return a.totalAnswers > b.totalAnswers;
                  return a.modelTag < b.modelTag;
              });
    if (maxSeenDay.isValid()) {
        res.lastEventUtc = maxSeenDay.toString(Qt::ISODate);
    }

    res.complaintRows = compMeta.values();
    std::sort(res.complaintRows.begin(), res.complaintRows.end(),
              [](const AiStandaloneComplaintRow &a, const AiStandaloneComplaintRow &b) {
                  if (a.count != b.count) return a.count > b.count;
                  return a.dayUtc > b.dayUtc;
              });

    // Load local W7 runtime daily_metrics.json
    const QString metricsPath = dir.filePath(QStringLiteral("runtime/daily_metrics.json"));
    QJsonObject metricsDoc;
    if (readJsonObjectFile(metricsPath, &metricsDoc)) {
        const QJsonArray entries = metricsDoc.value(QStringLiteral("entries")).toArray();
        for (const QJsonValue &v : entries) {
            if (!v.isObject()) continue;
            const QJsonObject e = v.toObject();
            const QDate bday = QDate::fromString(e.value(QStringLiteral("bucket_date")).toString(), Qt::ISODate);
            if (!bday.isValid() || bday < fromUtc || bday > todayUtc) continue;
            const QString build = e.value(QStringLiteral("build_id")).toString(QStringLiteral("unknown"));
            if (!fBuildA.isEmpty() && build != fBuildA) continue;

            const QString unit = e.value(QStringLiteral("unit")).toString();
            const qint64 completed = e.value(QStringLiteral("completed")).toInteger(0);
            const qint64 failed = e.value(QStringLiteral("technical_failed")).toInteger(0);
            const qint64 denied = e.value(QStringLiteral("denied")).toInteger(0);
            const qint64 dropped = e.value(QStringLiteral("dropped")).toInteger(0);
            const qint64 obsMs = e.value(QStringLiteral("observed_ms")).toInteger(0);
            const qint64 stalls = e.value(QStringLiteral("stalls")).toInteger(0);

            if (unit == QLatin1String("turn")) res.turns += completed;
            else if (unit == QLatin1String("model_request")) res.modelRequests += completed;
            else if (unit == QLatin1String("tool_attempt")) res.toolAttempts += completed;
            else if (unit == QLatin1String("gui_observation")) {
                res.observedGuiMs += obsMs;
                res.guiStalls += stalls;
            } else if (unit == QLatin1String("admission")) {
                res.deniedCount += denied;
                res.droppedCount += dropped;
            }
            if (unit == QLatin1String("turn") || unit == QLatin1String("model_request") || unit == QLatin1String("tool_attempt")) {
                res.technicalFailed += failed;
                byBuild[build].technicalErrors += failed;
            }
            if (stalls > 0) {
                const QString dayKey = bday.toString(Qt::ISODate);
                AiQualityDailyPoint &dp = dailyMap[dayKey];
                dp.dayUtc = dayKey;
                dp.guiStalls += stalls;
                byBuild[build].guiStalls += stalls;
            }

            AiStandaloneRuntimeRow r;
            r.dateOrKind = bday.toString(Qt::ISODate);
            r.buildId = build;
            const QString tool = e.value(QStringLiteral("tool_name")).toString();
            r.unitOrTool = tool.isEmpty() ? unit : QStringLiteral("%1 / %2").arg(unit, tool);
            r.outcomeOrError = (failed > 0)
                ? tr("ошибок: %1").arg(failed)
                : ((stalls > 0) ? tr("зависаний: %1").arg(stalls)
                                : ((dropped > 0) ? tr("потерь: %1").arg(dropped)
                                                 : tr("ok")));
            r.count = completed > 0 ? completed : (obsMs > 0 ? 1 : (denied + dropped));
            r.stalls = stalls;
            r.observedMs = obsMs;
            r.dropped = dropped;
            r.isAnomaly = false;
            res.runtimeRows.append(r);
        }
    }

    // Load local W7 anomalies.jsonl
    const QString anomPath = dir.filePath(QStringLiteral("runtime/anomalies.jsonl"));
    QFile af(anomPath);
    if (af.exists() && af.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!af.atEnd()) {
            const QByteArray line = af.readLine().trimmed();
            if (line.isEmpty()) continue;
            const QJsonDocument doc = QJsonDocument::fromJson(line);
            if (!doc.isObject()) continue;
            const QJsonObject o = doc.object();
            const QString occStr = o.value(QStringLiteral("occurred_at")).toString().left(10);
            const QDate occDay = QDate::fromString(occStr, Qt::ISODate);
            if (occDay.isValid() && (occDay < fromUtc || occDay > todayUtc)) continue;
            const QString build = o.value(QStringLiteral("build_id")).toString(QStringLiteral("unknown"));
            if (!fBuildA.isEmpty() && build != fBuildA) continue;
            res.anomalyCount += 1;

            AiStandaloneRuntimeRow r;
            r.dateOrKind = QStringLiteral("[%1] %2").arg(occStr, o.value(QStringLiteral("kind")).toString());
            r.buildId = build;
            const QString tool = o.value(QStringLiteral("tool_name")).toString();
            r.unitOrTool = tool.isEmpty() ? o.value(QStringLiteral("stage")).toString() : tool;
            r.outcomeOrError = o.value(QStringLiteral("error_code")).toString();
            r.count = o.value(QStringLiteral("occurrence_count")).toInteger(1);
            r.isAnomaly = true;
            res.runtimeRows.append(r);
        }
    }

    std::sort(res.runtimeRows.begin(), res.runtimeRows.end(),
              [](const AiStandaloneRuntimeRow &a, const AiStandaloneRuntimeRow &b) {
                  if (a.isAnomaly != b.isAnomaly) return a.isAnomaly;
                  return a.dateOrKind > b.dateOrKind;
              });

    // Build 4 grounded Russian guided answers
    const QString sampleTag = res.smallSample ? tr(" (малая выборка)") : QString();
    if (res.totalAnswers == 0) {
        res.qCoverage = tr("За %1 дн. ответов с оценками пока нет. Ошибки доставки/рантайма: %2.")
                            .arg(period).arg(res.technicalFailed);
        res.qWrongAfterSuccess = tr("Жалоб после успешной выдачи нет (0 ответов в выборке).");
    } else {
        res.qCoverage = tr("Оценено %1 из %2 ответов (%3). Без оценки: %4. Контекст-сбросы/лимиты/потери IO: %5.")
                            .arg(res.ratedAnswers)
                            .arg(res.totalAnswers)
                            .arg(formatPct(res.ratedAnswers, res.totalAnswers))
                            .arg(res.unratedAnswers)
                            .arg(res.stats.contextDropped + res.stats.rateLimited + res.stats.ioErrors)
                        + sampleTag;
        if (res.negativeAfterSuccess == 0) {
            res.qWrongAfterSuccess = tr("Жалоб после успешной выдачи за %1 дн. нет.").arg(period);
        } else {
            QStringList opParts;
            for (auto it = opNegAfterSuccess.cbegin(); it != opNegAfterSuccess.cend(); ++it) {
                opParts << QStringLiteral("%1 — %2").arg(it.key()).arg(it.value());
            }
            res.qWrongAfterSuccess = tr("После успешной выдачи отмечено %1 жалоб (из %2 оценённых, %3). По операциям: %4.")
                                         .arg(res.negativeAfterSuccess)
                                         .arg(res.ratedAnswers)
                                         .arg(formatPct(res.negativeAfterSuccess, res.ratedAnswers))
                                         .arg(opParts.join(QStringLiteral(", ")))
                                     + sampleTag;
        }
    }

    res.dailyPoints = dailyMap.values();

    // Load Tier-2 local incidents (separate folder: mDirectory/incidents/*.json)
    const QDir incDir(dir.filePath(QStringLiteral("incidents")));
    if (incDir.exists()) {
        for (const QFileInfo &fi : incDir.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files)) {
            if (fi.size() > 524288) continue;
            QJsonObject o;
            if (!readJsonObjectFile(fi.absoluteFilePath(), &o)) continue;
            const QDate day = QDate::fromString(o.value(QStringLiteral("day")).toString(), Qt::ISODate);
            if (!day.isValid() || day < fromUtc || day > todayUtc) continue;
            const QString build = o.value(QStringLiteral("build_id")).toString();
            const QString op = o.value(QStringLiteral("operation_class")).toString();
            const QString reason = o.value(QStringLiteral("reason")).toString();
            QString incModelTag = o.value(QStringLiteral("model_tag")).toString().trimmed();
            if (incModelTag.isEmpty()) {
                incModelTag = AiQualityReportUtils::sanitizeModelTag(o.value(QStringLiteral("model_id")).toString());
            }
            if (!fBuildA.isEmpty() && build != fBuildA) continue;
            if (!fOp.isEmpty() && op != fOp) continue;
            if (!fModel.isEmpty() && incModelTag != fModel) continue;
            if (!fReason.isEmpty() && reason != fReason) continue;

            AiQualityIncidentItem it;
            it.answerId = o.value(QStringLiteral("answer_id")).toString();
            it.dayUtc = o.value(QStringLiteral("day")).toString();
            it.receivedAtUtc = o.value(QStringLiteral("received_at")).toString();
            it.revision = o.value(QStringLiteral("revision")).toInt(1);
            it.buildId = build;
            it.aicoreBuildId = o.value(QStringLiteral("aicore_build_id")).toString();
            it.operationClass = op;
            it.providerType = o.value(QStringLiteral("provider_type")).toString();
            it.runnerType = o.value(QStringLiteral("runner_type")).toString();
            it.delivery = o.value(QStringLiteral("delivery")).toString();
            it.verificationStatus = o.value(QStringLiteral("verification_status")).toString();
            it.rating = o.value(QStringLiteral("rating")).toString();
            it.reason = reason;
            it.modelTag = incModelTag;
            it.outcomeSignal = o.value(QStringLiteral("outcome_signal")).toString(QStringLiteral("none"));
            it.modelId = o.value(QStringLiteral("model_id")).toString();
            it.executionMode = o.value(QStringLiteral("execution_mode")).toString();
            it.reasoningEffort = o.value(QStringLiteral("reasoning_effort")).toString();
            it.projectId = o.value(QStringLiteral("project_id")).toInt(0);
            it.plotId = o.value(QStringLiteral("plot_id")).toInt(0);
            it.fileName = o.value(QStringLiteral("file_name")).toString();
            it.sessionId = o.value(QStringLiteral("session_id")).toString();
            it.dlpRedacted = o.value(QStringLiteral("dlp_redacted")).toBool(false);
            it.userComment = o.value(QStringLiteral("comment")).toString();
            it.promptExcerpt = o.value(QStringLiteral("prompt_excerpt")).toString();
            it.answerExcerpt = o.value(QStringLiteral("answer_excerpt")).toString();
            it.toolTrace = o.value(QStringLiteral("tool_trace")).toArray();
            it.w7RunId = o.value(QStringLiteral("w7_run_id")).toString();
            it.turnMs = o.value(QStringLiteral("turn_ms")).toInt(0);
            it.ttftMs = o.value(QStringLiteral("ttft_ms")).toInt(0);
            it.promptTokens = o.value(QStringLiteral("prompt_tokens")).toInt(0);
            it.completionTokens = o.value(QStringLiteral("completion_tokens")).toInt(0);
            it.compactionCount = o.value(QStringLiteral("compaction_count")).toInt(0);
            it.maxGuiStallMs = o.value(QStringLiteral("max_gui_stall_ms")).toInt(0);
            it.diagnosticJson = o.value(QStringLiteral("diagnostic_json")).toObject();
            res.incidents.append(it);
        }
        std::sort(res.incidents.begin(), res.incidents.end(),
                  [](const AiQualityIncidentItem &a, const AiQualityIncidentItem &b) {
                      return a.receivedAtUtc > b.receivedAtUtc;
                  });
    }

    if (!fBuildB.isEmpty()) {
        AiQualityBuildSummary sumA = !fBuildA.isEmpty() ? byBuild.value(fBuildA) : AiQualityBuildSummary{};
        if (fBuildA.isEmpty()) {
            sumA.buildId = QStringLiteral("Все сборки");
            for (const auto &v : byBuild) {
                sumA.totalAnswers += v.totalAnswers;
                sumA.ratedAnswers += v.ratedAnswers;
                sumA.positiveAnswers += v.positiveAnswers;
                sumA.negativeAnswers += v.negativeAnswers;
                sumA.unratedAnswers += v.unratedAnswers;
                sumA.negativeAfterSuccess += v.negativeAfterSuccess;
                sumA.fileDeliveries += v.fileDeliveries;
                sumA.verifiedDeliveries += v.verifiedDeliveries;
                sumA.guiStalls += v.guiStalls;
                sumA.technicalErrors += v.technicalErrors;
            }
        }
        AiQualityBuildSummary sumB = byBuild.value(fBuildB);
        sumB.buildId = fBuildB;
        res.buildASummary = sumA;
        res.buildBSummary = sumB;
        res.comparisonSummary = AiQualityReportUtils::formatBuildComparison(
            sumA, sumB, true, &res.comparisonCalloutKind);
        res.qComparison = res.comparisonSummary;
    } else if (byBuild.size() >= 2) {
        QStringList parts;
        for (auto it = byBuild.cbegin(); it != byBuild.cend(); ++it) {
            parts << QStringLiteral("%1: %2").arg(it.key(), pctOrUnknown(it.value().negativeAnswers, it.value().ratedAnswers));
        }
        res.qComparison = tr("По сборкам за %1 дн.: %2.").arg(period).arg(parts.join(QStringLiteral(" · ")));
    } else {
        res.qComparison = tr("Для сравнения нужно минимум две сборки за выбранный период (сейчас: %1).")
                              .arg(byBuild.size());
    }

    res.qRuntimeBottlenecks = tr("Ходов: %1 · запросов модели: %2 · попыток инструментов: %3 · тех. ошибок: %4 · зависаний GUI: %5 · аномалий: %6 · проверок артефактов (ОК/не пров./сбой): %7/%8/%9.")
                                  .arg(res.turns)
                                  .arg(res.modelRequests)
                                  .arg(res.toolAttempts)
                                  .arg(res.technicalFailed)
                                  .arg(res.guiStalls)
                                  .arg(res.anomalyCount)
                                  .arg(res.verifiedCount)
                                  .arg(res.unverifiedCount)
                                  .arg(res.verificationFailedCount);

    return res;
}

int AiStandaloneQualityMonitor::purgeExpired()
{
    if (mDirectory.isEmpty() || !QDir(mDirectory).exists()) return 0;
    const QDate cutoff = QDateTime::currentDateTimeUtc().date().addDays(-mRetentionDays);
    int removed = 0;

    const QDir dir(mDirectory);
    for (const QFileInfo &fi : dir.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files)) {
        QJsonObject obj;
        if (!readJsonObjectFile(fi.absoluteFilePath(), &obj)) continue;
        const QDate day = QDate::fromString(obj.value(QStringLiteral("day")).toString(), Qt::ISODate);
        if (day.isValid() && day < cutoff) {
            if (QFile::remove(fi.absoluteFilePath())) {
                removed += 1;
                QFile::remove(dir.filePath(QStringLiteral("incidents/") + fi.fileName()));
            }
        }
    }

    QMutexLocker lk(&mMutex);
    const QString metricsPath = dir.filePath(QStringLiteral("runtime/daily_metrics.json"));
    QJsonObject mdoc;
    if (readJsonObjectFile(metricsPath, &mdoc)) {
        QJsonArray kept;
        int dropped = 0;
        for (const QJsonValue &v : mdoc.value(QStringLiteral("entries")).toArray()) {
            const QDate bday = QDate::fromString(v.toObject().value(QStringLiteral("bucket_date")).toString(), Qt::ISODate);
            if (bday.isValid() && bday < cutoff) dropped += 1;
            else kept.append(v);
        }
        if (dropped > 0) {
            mdoc.insert(QStringLiteral("entries"), kept);
            writeJsonObjectAtomic(metricsPath, mdoc, false);
            removed += dropped;
        }
    }

    const QString anomPath = dir.filePath(QStringLiteral("runtime/anomalies.jsonl"));
    QFile af(anomPath);
    if (af.exists() && af.open(QIODevice::ReadOnly | QIODevice::Text)) {
        QList<QByteArray> kept;
        int dropped = 0;
        while (!af.atEnd()) {
            const QByteArray line = af.readLine().trimmed();
            if (line.isEmpty()) continue;
            const QJsonDocument doc = QJsonDocument::fromJson(line);
            const QDate occDay = QDate::fromString(doc.object().value(QStringLiteral("occurred_at")).toString().left(10), Qt::ISODate);
            if (occDay.isValid() && occDay < cutoff) dropped += 1;
            else kept.append(line);
        }
        af.close();
        if (dropped > 0) {
            QSaveFile sf(anomPath);
            if (sf.open(QIODevice::WriteOnly | QIODevice::Text)) {
                for (const QByteArray &l : kept) sf.write(l + '\n');
                sf.commit();
                removed += dropped;
            }
        }
    }
    lk.unlock();

    if (removed > 0) emit dataChanged();
    return removed;
}

bool AiStandaloneQualityMonitor::exportReport(const AiStandaloneQualityFilter &filter,
                                              const QString &targetPath,
                                              ExportFormat format,
                                              QString *errorOut) const
{
    const AiStandaloneQualityDashboard d = queryDashboard(filter);
    if (targetPath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = tr("Путь экспорта не указан.");
        return false;
    }

    if (format == ExportFormat::CsvAggregates) {
        QSaveFile f(targetPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            if (errorOut) *errorOut = f.errorString();
            return false;
        }
        QString csv = QStringLiteral("day_utc;build_id;delivery;operation_class;verification_status;reason;answers\n");
        for (const auto &r : d.complaintRows) {
            csv += QStringLiteral("%1;%2;%3;%4;%5;%6;%7\n")
                       .arg(csvEscape(r.dayUtc), csvEscape(r.buildId), csvEscape(r.delivery),
                            csvEscape(r.operationClass), csvEscape(r.verificationStatus),
                            csvEscape(r.reason))
                       .arg(r.count);
        }
        const QByteArray bytes = QByteArray("\xEF\xBB\xBF") + csv.toUtf8();
        const bool ok = f.write(bytes) == bytes.size() && f.commit();
        if (!ok && errorOut) *errorOut = f.errorString();
        return ok;
    }

    if (format == ExportFormat::JsonAggregates) {
        QJsonArray complaints;
        for (const auto &r : d.complaintRows) {
            complaints.append(QJsonObject{
                {QStringLiteral("day_utc"), r.dayUtc},
                {QStringLiteral("build_id"), r.buildId},
                {QStringLiteral("delivery"), r.delivery},
                {QStringLiteral("operation_class"), r.operationClass},
                {QStringLiteral("verification_status"), r.verificationStatus},
                {QStringLiteral("reason"), r.reason},
                {QStringLiteral("answers"), r.count}
            });
        }
        QJsonArray runtime;
        for (const auto &r : d.runtimeRows) {
            runtime.append(QJsonObject{
                {QStringLiteral("date_or_kind"), r.dateOrKind},
                {QStringLiteral("build_id"), r.buildId},
                {QStringLiteral("unit_or_tool"), r.unitOrTool},
                {QStringLiteral("outcome_or_error"), r.outcomeOrError},
                {QStringLiteral("count"), r.count},
                {QStringLiteral("stalls"), r.stalls},
                {QStringLiteral("observed_ms"), r.observedMs},
                {QStringLiteral("dropped"), r.dropped},
                {QStringLiteral("is_anomaly"), r.isAnomaly}
            });
        }
        QJsonArray models;
        for (const auto &m : d.modelRows) {
            models.append(QJsonObject{
                {QStringLiteral("model_tag"), m.modelTag},
                {QStringLiteral("provider_type"), m.providerType},
                {QStringLiteral("total_answers"), m.totalAnswers},
                {QStringLiteral("positive_answers"), m.positiveAnswers},
                {QStringLiteral("negative_answers"), m.negativeAnswers},
                {QStringLiteral("unrated_answers"), m.unratedAnswers},
                {QStringLiteral("plans_staged"), m.plansStaged},
                {QStringLiteral("plans_approved"), m.plansApproved},
                {QStringLiteral("plans_discarded"), m.plansDiscarded},
                {QStringLiteral("plans_abandoned"), m.plansAbandoned},
                {QStringLiteral("avg_turn_ms"), m.avgTurnMs()},
                {QStringLiteral("avg_ttft_ms"), m.avgTtftMs()},
                {QStringLiteral("tool_calls"), m.toolCalls},
                {QStringLiteral("tool_errors"), m.toolErrors},
                {QStringLiteral("peak_gui_stall_ms"), m.peakGuiStallMs}
            });
        }
        const QJsonObject root{
            {QStringLiteral("schema_version"), 1},
            {QStringLiteral("mode"), QStringLiteral("standalone_redacted")},
            {QStringLiteral("generated_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
            {QStringLiteral("total_answers"), d.totalAnswers},
            {QStringLiteral("rated_answers"), d.ratedAnswers},
            {QStringLiteral("positive_answers"), d.positiveAnswers},
            {QStringLiteral("negative_answers"), d.negativeAnswers},
            {QStringLiteral("unrated_answers"), d.unratedAnswers},
            {QStringLiteral("negative_after_success"), d.negativeAfterSuccess},
            {QStringLiteral("small_sample"), d.smallSample},
            {QStringLiteral("runtime"), QJsonObject{
                {QStringLiteral("turns"), d.turns},
                {QStringLiteral("model_requests"), d.modelRequests},
                {QStringLiteral("tool_attempts"), d.toolAttempts},
                {QStringLiteral("technical_failed"), d.technicalFailed},
                {QStringLiteral("gui_stalls"), d.guiStalls},
                {QStringLiteral("observed_gui_ms"), d.observedGuiMs},
                {QStringLiteral("denied"), d.deniedCount},
                {QStringLiteral("dropped"), d.droppedCount},
                {QStringLiteral("anomalies"), d.anomalyCount}
            }},
            {QStringLiteral("models"), models},
            {QStringLiteral("complaints"), complaints},
            {QStringLiteral("runtime_rows"), runtime}
        };
        const bool ok = writeJsonObjectAtomic(targetPath, root, false);
        if (!ok && errorOut) *errorOut = tr("Не удалось записать JSON-файл.");
        return ok;
    }

    if (format == ExportFormat::HtmlFullIncidents) {
        AiQualityHtmlReportInput in;
        in.title = tr("Полный отчёт качества ИИ (AiEngineer Standalone)");
        in.subtitle = QDir::toNativeSeparators(d.directory);
        in.generatedUtc = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd HH:mm UTC"));
        in.periodDays = filter.periodDays > 0 ? filter.periodDays : 7;
        in.totalAnswers = d.totalAnswers;
        in.ratedAnswers = d.ratedAnswers;
        in.positiveAnswers = d.positiveAnswers;
        in.negativeAnswers = d.negativeAnswers;
        in.unratedAnswers = d.unratedAnswers;
        in.negativeAfterSuccess = d.negativeAfterSuccess;
        in.smallSample = d.smallSample;
        in.includeRuntime = true;
        in.turns = d.turns;
        in.modelRequests = d.modelRequests;
        in.toolAttempts = d.toolAttempts;
        in.technicalFailed = d.technicalFailed;
        in.guiStalls = d.guiStalls;
        in.observedGuiMs = d.observedGuiMs;
        in.anomalyCount = d.anomalyCount;
        in.comparisonText = d.comparisonSummary;
        in.dailyPoints = d.dailyPoints;
        in.models = d.modelRows;
        for (const auto &r : d.complaintRows) {
            in.complaints.append({r.dayUtc, r.buildId, r.operationClass, r.delivery,
                                  r.verificationStatus, r.reason, r.count});
        }
        in.includeIncidents = true;
        in.incidents = d.incidents;
        QSaveFile f(targetPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            if (errorOut) *errorOut = f.errorString();
            return false;
        }
        const QByteArray bytes = AiQualityReportUtils::buildSelfContainedHtmlReport(in).toUtf8();
        const bool ok = f.write(bytes) == bytes.size() && f.commit();
        if (!ok && errorOut) *errorOut = f.errorString();
        return ok;
    }

    if (format == ExportFormat::JsonFullIncidents) {
        QJsonArray arr;
        for (const auto &it : d.incidents) {
            arr.append(QJsonObject{
                {QStringLiteral("answer_id"), it.answerId},
                {QStringLiteral("day"), it.dayUtc},
                {QStringLiteral("received_at"), it.receivedAtUtc},
                {QStringLiteral("revision"), it.revision},
                {QStringLiteral("build_id"), it.buildId},
                {QStringLiteral("operation_class"), it.operationClass},
                {QStringLiteral("delivery"), it.delivery},
                {QStringLiteral("verification_status"), it.verificationStatus},
                {QStringLiteral("reason"), it.reason},
                {QStringLiteral("model_tag"), it.modelTag},
                {QStringLiteral("outcome_signal"), it.outcomeSignal},
                {QStringLiteral("model_id"), it.modelId},
                {QStringLiteral("execution_mode"), it.executionMode},
                {QStringLiteral("reasoning_effort"), it.reasoningEffort},
                {QStringLiteral("project_id"), it.projectId},
                {QStringLiteral("plot_id"), it.plotId},
                {QStringLiteral("file_name"), it.fileName},
                {QStringLiteral("dlp_redacted"), it.dlpRedacted},
                {QStringLiteral("comment"), it.userComment},
                {QStringLiteral("prompt_excerpt"), it.promptExcerpt},
                {QStringLiteral("answer_excerpt"), it.answerExcerpt},
                {QStringLiteral("tool_trace"), it.toolTrace},
                {QStringLiteral("w7_run_id"), it.w7RunId},
                {QStringLiteral("turn_ms"), it.turnMs},
                {QStringLiteral("ttft_ms"), it.ttftMs},
                {QStringLiteral("prompt_tokens"), it.promptTokens},
                {QStringLiteral("completion_tokens"), it.completionTokens},
                {QStringLiteral("compaction_count"), it.compactionCount},
                {QStringLiteral("max_gui_stall_ms"), it.maxGuiStallMs},
                {QStringLiteral("diagnostic_json"), it.diagnosticJson}
            });
        }
        const QJsonObject root{
            {QStringLiteral("schema_version"), 1},
            {QStringLiteral("mode"), QStringLiteral("standalone_full_incidents")},
            {QStringLiteral("generated_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
            {QStringLiteral("incidents"), arr}
        };
        const bool ok = writeJsonObjectAtomic(targetPath, root, false);
        if (!ok && errorOut) *errorOut = tr("Не удалось записать JSON-файл инцидентов.");
        return ok;
    }

    // HtmlBundle: self-contained index.html, runtime.html, tasks.md without Python.
    const QDir outDir(targetPath);
    if (!QDir().mkpath(outDir.absolutePath())) {
        if (errorOut) *errorOut = tr("Не удалось создать папку отчёта.");
        return false;
    }
    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd HH:mm UTC"));
    QString compRowsHtml;
    for (const auto &r : d.complaintRows) {
        compRowsHtml += QStringLiteral("<tr><td>%1</td><td><code>%2</code></td><td>%3 / %4</td><td>%5</td><td>%6</td><td>%7</td></tr>")
                            .arg(htmlEsc(r.dayUtc), htmlEsc(r.buildId), htmlEsc(r.operationClass),
                                 htmlEsc(r.delivery), htmlEsc(r.verificationStatus),
                                 htmlEsc(reasonTitleRu(r.reason)))
                            .arg(r.count);
    }
    if (compRowsHtml.isEmpty()) {
        compRowsHtml = QStringLiteral("<tr><td colspan=\"6\">Отрицательных оценок после успешной выдачи нет.</td></tr>");
    }
    const QString indexHtml = QStringLiteral(
        "<!doctype html><html lang=\"ru\"><meta charset=\"utf-8\"><title>AiEngineer — Качество (Standalone)</title>"
        "<style>body{font:15px/1.5 system-ui;max-width:1080px;margin:3% auto;padding:0 3%;color:#173145;background:#f4f7fa}"
        "table{width:100%;border-collapse:collapse;background:#fff}th,td{padding:10px;border-bottom:1px solid #dae2ea;text-align:left}"
        "th{background:#16344a;color:#fff}a{color:#006463}</style>"
        "<small>AiEngineer Standalone · %1</small><h1>Качество ответов (локальный отчёт W8)</h1>"
        "<p><a href=\"runtime.html\">Рантайм и аномалии (W7)</a> · <a href=\"tasks.md\">Задания на проверку</a></p>"
        "<p>Ответов: <b>%2</b> · Оценено: <b>%3</b> · Полезно: <b>%4</b> · Жалоб: <b>%5</b> · После успеха: <b>%6</b></p>"
        "<ul><li>%7</li><li>%8</li><li>%9</li><li>%10</li></ul>"
        "<table><thead><tr><th>Дата UTC</th><th>Сборка</th><th>Операция / Выдача</th><th>Проверка</th><th>Причина</th><th>Ответов</th></tr></thead>"
        "<tbody>%11</tbody></table></html>")
        .arg(htmlEsc(stamp))
        .arg(d.totalAnswers).arg(d.ratedAnswers).arg(d.positiveAnswers).arg(d.negativeAnswers).arg(d.negativeAfterSuccess)
        .arg(htmlEsc(d.qCoverage), htmlEsc(d.qWrongAfterSuccess), htmlEsc(d.qComparison), htmlEsc(d.qRuntimeBottlenecks),
             compRowsHtml);

    QString rtRowsHtml;
    for (const auto &r : d.runtimeRows) {
        rtRowsHtml += QStringLiteral("<tr><td>%1</td><td><code>%2</code></td><td>%3</td><td>%4</td><td>%5</td></tr>")
                          .arg(htmlEsc(r.dateOrKind), htmlEsc(r.buildId), htmlEsc(r.unitOrTool), htmlEsc(r.outcomeOrError))
                          .arg(r.count);
    }
    if (rtRowsHtml.isEmpty()) {
        rtRowsHtml = QStringLiteral("<tr><td colspan=\"5\">NO_DATA</td></tr>");
    }
    const QString runtimeHtml = QStringLiteral(
        "<!doctype html><html lang=\"ru\"><meta charset=\"utf-8\"><title>AiEngineer — Рантайм (W7)</title>"
        "<style>body{font:15px/1.5 system-ui;max-width:1080px;margin:3% auto;padding:0 3%;color:#173145;background:#f4f7fa}"
        "table{width:100%;border-collapse:collapse;background:#fff}th,td{padding:10px;border-bottom:1px solid #dae2ea;text-align:left}"
        "th{background:#16344a;color:#fff}a{color:#006463}</style>"
        "<p><a href=\"index.html\">← Качество ответов (W8)</a></p><h1>Локальная телеметрия (W7)</h1>"
        "<p>Ходов: <b>%1</b> · Запросов модели: <b>%2</b> · Попыток инструментов: <b>%3</b> · "
        "Тех. ошибок: <b>%4</b> · Зависаний GUI: <b>%5</b> · Аномалий: <b>%6</b></p>"
        "<table><thead><tr><th>Дата / Вид</th><th>Сборка</th><th>Единица / Инструмент</th><th>Исход / Код</th><th>Кол-во</th></tr></thead>"
        "<tbody>%7</tbody></table></html>")
        .arg(d.turns).arg(d.modelRequests).arg(d.toolAttempts).arg(d.technicalFailed).arg(d.guiStalls).arg(d.anomalyCount)
        .arg(rtRowsHtml);

    QString tasksMd = QStringLiteral("# Проверки по локальным отзывам (AiEngineer Standalone)\n\n");
    if (d.complaintRows.isEmpty()) {
        tasksMd += QStringLiteral("Отрицательных оценок после успешной выдачи нет.\n");
    } else {
        for (const auto &r : d.complaintRows) {
            tasksMd += QStringLiteral("## %1 · %2\n\n- День UTC: %3\n- Операция / выдача: %4 / %5 (проверка: %6)\n- Количество: %7\n\n")
                           .arg(reasonTitleRu(r.reason), r.buildId, r.dayUtc,
                                r.operationClass, r.delivery, r.verificationStatus)
                           .arg(r.count);
        }
    }

    auto writeText = [](const QString &p, const QString &txt) {
        QSaveFile f(p);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) return false;
        const QByteArray b = txt.toUtf8();
        return f.write(b) == b.size() && f.commit();
    };
    const bool ok = writeText(outDir.filePath(QStringLiteral("index.html")), indexHtml)
        && writeText(outDir.filePath(QStringLiteral("runtime.html")), runtimeHtml)
        && writeText(outDir.filePath(QStringLiteral("tasks.md")), tasksMd);
    if (!ok && errorOut) *errorOut = tr("Не удалось записать файлы HTML-отчёта.");
    return ok;
}
