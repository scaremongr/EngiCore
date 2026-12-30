#include "AiCoreSdk.h"

#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>
#include <QJsonArray>
#include <QReadLocker>
#include <QReadWriteLock>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSslSocket>
#include <QUuid>
#include <QWriteLocker>

namespace {

QReadWriteLock &sdkLock()
{
    static QReadWriteLock lock;
    return lock;
}

bool gSdkInitialized = false;
AiSdkInitConfig gSdkConfig;

bool gEnvOverridden = false;
bool gPrevEnvWasSet = false;
QByteArray gPrevEnvValue;

QString dwgCoreBinaryName()
{
#ifdef Q_OS_WIN
    return QStringLiteral("AiDwgCore.exe");
#else
    return QStringLiteral("AiDwgCore");
#endif
}

QString normalizePathIfNotEmpty(const QString &raw)
{
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        return {};
    }
    return QDir::cleanPath(trimmed);
}

QStringList normalizePathList(const QStringList &rawList)
{
    QStringList out;
    for (const QString &raw : rawList) {
        const QString norm = normalizePathIfNotEmpty(raw);
        if (!norm.isEmpty() && !out.contains(norm)) {
            out.append(norm);
        }
    }
    return out;
}

QStringList buildDwgCoreCandidates(const AiSdkInitConfig &cfg)
{
    QStringList candidates;
    const QString binName = dwgCoreBinaryName();

    if (!cfg.dwgCoreExecutablePath.isEmpty()) {
        candidates.append(QDir::cleanPath(cfg.dwgCoreExecutablePath));
    }
    if (!cfg.sdkRootDir.isEmpty()) {
        const QDir root(cfg.sdkRootDir);
        const QStringList rels = {
            QStringLiteral("bin/release/AiDwgCore/") + binName,
            QStringLiteral("bin/debug/AiDwgCore/") + binName,
            QStringLiteral("bin/AiDwgCore/") + binName,
            QStringLiteral("AiDwgCore/") + binName,
            QStringLiteral("bin/") + binName,
            binName
        };
        for (const QString &rel : rels) {
            const QString cand = QDir::cleanPath(root.filePath(rel));
            if (!candidates.contains(cand)) {
                candidates.append(cand);
            }
        }
    }
    return candidates;
}

QString firstExistingFile(const QStringList &candidates)
{
    for (const QString &cand : candidates) {
        const QFileInfo fi(cand);
        if (fi.isFile()) {
            return QDir::cleanPath(fi.absoluteFilePath());
        }
    }
    return {};
}

void restoreEnvOverrideLocked()
{
    if (!gEnvOverridden) {
        return;
    }
    if (gPrevEnvWasSet) {
        qputenv("AICORE_DWG_CORE", gPrevEnvValue);
    } else {
        qunsetenv("AICORE_DWG_CORE");
    }
    gEnvOverridden = false;
    gPrevEnvWasSet = false;
    gPrevEnvValue.clear();
}

} // namespace

#define AICORE_REV_STR_IMPL(x) #x
#define AICORE_REV_STR(x) AICORE_REV_STR_IMPL(x)
#ifndef AICORE_BUILD_REVISION
#  define AICORE_BUILD_REVISION unknown
#endif

int aiCoreAbiVersion()
{
    return AICORE_ABI_VERSION;
}

const char *aiCoreSdkVersion()
{
    return AICORE_SDK_VERSION_STR;
}

const char *aiCoreBuildRevision()
{
    return AICORE_REV_STR(AICORE_BUILD_REVISION);
}

bool aiCoreVerifyHostAbi(int compiledAbiVersion, QString *errOut)
{
    const int runtimeAbi = aiCoreAbiVersion();
    if (compiledAbiVersion == runtimeAbi) {
        if (errOut) {
            errOut->clear();
        }
        return true;
    }
    if (errOut) {
        *errOut = QStringLiteral(
            "AiCore ABI mismatch: host compiled with ABI v%1, loaded SDK runtime is ABI v%2 (SDK %3). "
            "Rebuild host against matching AiCore SDK headers and libraries.")
            .arg(compiledAbiVersion)
            .arg(runtimeAbi)
            .arg(QString::fromLatin1(aiCoreSdkVersion()));
    }
    return false;
}

bool AiCoreSdk::initialize(const AiSdkInitConfig &config, QString *errOut)
{
    AiSdkInitConfig normalized;
    normalized.sdkRootDir = normalizePathIfNotEmpty(config.sdkRootDir);
    normalized.dwgCoreExecutablePath = normalizePathIfNotEmpty(config.dwgCoreExecutablePath);
    normalized.additionalShxDirs = normalizePathList(config.additionalShxDirs);
    normalized.tempRootDir = normalizePathIfNotEmpty(config.tempRootDir);
    normalized.appDataRootDir = normalizePathIfNotEmpty(config.appDataRootDir);
    normalized.preferIsolatedPaths = config.preferIsolatedPaths;

    if (!normalized.sdkRootDir.isEmpty() && !QDir(normalized.sdkRootDir).exists()) {
        if (errOut) {
            *errOut = QStringLiteral("AiCoreSdk::initialize: sdkRootDir does not exist: %1")
                          .arg(normalized.sdkRootDir);
        }
        return false;
    }

    if (!normalized.dwgCoreExecutablePath.isEmpty()) {
        const QFileInfo fi(normalized.dwgCoreExecutablePath);
        if (!fi.isFile()) {
            if (errOut) {
                *errOut = QStringLiteral("AiCoreSdk::initialize: dwgCoreExecutablePath is not an existing file: %1")
                              .arg(normalized.dwgCoreExecutablePath);
            }
            return false;
        }
        normalized.dwgCoreExecutablePath = QDir::cleanPath(fi.absoluteFilePath());
    }

    if (!normalized.sdkRootDir.isEmpty()) {
        normalized.sdkRootDir = QDir::cleanPath(QDir(normalized.sdkRootDir).absolutePath());
    }

    const QStringList candidates = buildDwgCoreCandidates(normalized);
    const QString resolvedExe = firstExistingFile(candidates);

    QWriteLocker wl(&sdkLock());
    gSdkConfig = normalized;
    gSdkInitialized = true;

    if (normalized.preferIsolatedPaths && !resolvedExe.isEmpty()) {
        if (!gEnvOverridden) {
            gPrevEnvWasSet = qEnvironmentVariableIsSet("AICORE_DWG_CORE");
            gPrevEnvValue = gPrevEnvWasSet ? qgetenv("AICORE_DWG_CORE") : QByteArray();
            gEnvOverridden = true;
        }
        qputenv("AICORE_DWG_CORE", resolvedExe.toUtf8());
    } else {
        restoreEnvOverrideLocked();
    }

    if (errOut) {
        errOut->clear();
    }
    return true;
}

void AiCoreSdk::reset()
{
    QWriteLocker wl(&sdkLock());
    restoreEnvOverrideLocked();
    gSdkConfig = AiSdkInitConfig{};
    gSdkInitialized = false;
}

bool AiCoreSdk::isInitialized()
{
    QReadLocker rl(&sdkLock());
    return gSdkInitialized;
}

AiSdkInitConfig AiCoreSdk::config()
{
    QReadLocker rl(&sdkLock());
    return gSdkConfig;
}

QStringList AiCoreSdk::resolvedDwgCoreSearchPaths()
{
    QReadLocker rl(&sdkLock());
    return buildDwgCoreCandidates(gSdkConfig);
}

QString AiCoreSdk::resolvedDwgCoreExecutable()
{
    QReadLocker rl(&sdkLock());
    return firstExistingFile(buildDwgCoreCandidates(gSdkConfig));
}

QStringList AiCoreSdk::resolvedShxDirs()
{
    QReadLocker rl(&sdkLock());
    return gSdkConfig.additionalShxDirs;
}

QJsonObject AiCoreSdk::probeRuntimeCapabilities()
{
    const bool tlsSupported = QSslSocket::supportsSsl();
    const QString tlsBackend = QSslSocket::activeBackend();
    const QString sslLibraryVersion = QSslSocket::sslLibraryVersionString();

    const bool sqliteAvailable = QSqlDatabase::isDriverAvailable(QStringLiteral("QSQLITE"));
    bool sqliteFts5 = false;
    QString sqliteError;
    if (sqliteAvailable) {
        const QString connName = QStringLiteral("aicore_sdk_probe_%1")
                                     .arg(QUuid::createUuid().toString(QUuid::Id128));
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
            db.setDatabaseName(QStringLiteral(":memory:"));
            if (!db.open()) {
                sqliteError = db.lastError().text();
            } else {
                QSqlQuery q(db);
                if (!q.exec(QStringLiteral("CREATE VIRTUAL TABLE _sdk_fts USING fts5(content)"))) {
                    sqliteError = q.lastError().text();
                } else if (!q.exec(QStringLiteral("INSERT INTO _sdk_fts VALUES ('aicore')"))) {
                    sqliteError = q.lastError().text();
                } else if (q.exec(QStringLiteral("SELECT count(*) FROM _sdk_fts WHERE _sdk_fts MATCH 'aicore'"))
                           && q.next()) {
                    sqliteFts5 = (q.value(0).toInt() == 1);
                } else {
                    sqliteError = q.lastError().text();
                }
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(connName);
    } else {
        sqliteError = QStringLiteral("QSQLITE driver is not available");
    }

    QImage img(16, 16, QImage::Format_RGB32);
    img.fill(Qt::white);
    QByteArray jpgBytes;
    QBuffer buf(&jpgBytes);
    buf.open(QIODevice::WriteOnly);
    const bool jpegSaved = img.save(&buf, "JPG");
    buf.close();
    const bool jpegMagicOk = jpgBytes.size() >= 2
        && static_cast<unsigned char>(jpgBytes.at(0)) == 0xFF
        && static_cast<unsigned char>(jpgBytes.at(1)) == 0xD8;
    const bool jpegWriteOk = jpegSaved && jpegMagicOk;

    QJsonArray imgFormats;
    bool hasPng = false;
    bool hasJpeg = false;
    bool hasSvg = false;
    const QList<QByteArray> supportedFormats = QImageWriter::supportedImageFormats();
    for (const QByteArray &fmt : supportedFormats) {
        const QString lower = QString::fromLatin1(fmt).toLower();
        imgFormats.append(lower);
        if (lower == QLatin1String("png")) hasPng = true;
        if (lower == QLatin1String("jpeg") || lower == QLatin1String("jpg")) hasJpeg = true;
        if (lower == QLatin1String("svg")) hasSvg = true;
    }

    QJsonObject out{
        {QStringLiteral("abi_version"), aiCoreAbiVersion()},
        {QStringLiteral("sdk_version"), QString::fromLatin1(aiCoreSdkVersion())},
        {QStringLiteral("build_revision"), QString::fromLatin1(aiCoreBuildRevision())},
        {QStringLiteral("initialized"), isInitialized()},
        {QStringLiteral("dwg_core_exe"), resolvedDwgCoreExecutable()},
        {QStringLiteral("tls_supported"), tlsSupported},
        {QStringLiteral("tls_backend"), tlsBackend},
        {QStringLiteral("ssl_library_version"), sslLibraryVersion},
        {QStringLiteral("sqlite_available"), sqliteAvailable},
        {QStringLiteral("sqlite_fts5"), sqliteFts5},
        {QStringLiteral("jpeg_write_ok"), jpegWriteOk},
        {QStringLiteral("has_png"), hasPng},
        {QStringLiteral("has_jpeg"), hasJpeg},
        {QStringLiteral("has_svg"), hasSvg},
        {QStringLiteral("supported_image_formats"), imgFormats}
    };
    if (!sqliteError.isEmpty()) {
        out.insert(QStringLiteral("sqlite_error"), sqliteError);
    }
    return out;
}
