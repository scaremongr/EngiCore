#include "AiDwgEngine.h"
#include "AiCadOfficeEngine.h"
#include "documents/AiPdfMerger.h"
#include "documents/AiPdfVectorExtractor.h"
#include "AiDomainGuide.h"
#include "AiFileBoundaryPolicy.h"
#include "AiHostBridge.h"
#include "AiPrivacyShield.h"
#include "AiToolCancellation.h"
#include "runtime/AiArtifactVisualReviewer.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLibrary>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QPdfDocument>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <QVector>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <functional>

namespace {

bool resolveAndApplyStandardProfile(const QJsonObject &args, QJsonObject &req, QString *errOut)
{
    if (args.contains(QStringLiteral("standard_profile"))) {
        const QJsonValue val = args.value(QStringLiteral("standard_profile"));
        if (!val.isNull() && !val.isUndefined()) {
            if (val.isObject()) {
                req.insert(QStringLiteral("standard_profile"), val.toObject());
                return true;
            }
            if (!val.isString()) {
                if (errOut) {
                    *errOut = QStringLiteral("Неверный тип параметра standard_profile: ожидается строка (RU_GOST, ISO_5457, ASME_Y14, UNIVERSAL) или JSON-объект профиля.");
                }
                return false;
            }
            const QString raw = val.toString().trimmed();
            if (!raw.isEmpty()) {
                bool recognized = false;
                const QString norm = AiDomainGuide::normalizeStandardsProfileId(raw, &recognized);
                if (!recognized) {
                    if (errOut) {
                        *errOut = QStringLiteral("Неизвестный профиль стандарта (standard_profile): '%1'. Допустимые значения: RU_GOST, ISO_5457, ASME_Y14, UNIVERSAL.")
                                      .arg(raw);
                    }
                    return false;
                }
                req.insert(QStringLiteral("standard_profile"), norm);
                return true;
            }
        }
    }

    IAiHostBridge *host = AiHostRegistry::host();
    const QString hostProfile = host
        ? AiDomainGuide::normalizeStandardsProfileId(host->activeStandardsProfileId())
        : QStringLiteral("RU_GOST");
    if (hostProfile != QLatin1String("RU_GOST")) {
        req.insert(QStringLiteral("standard_profile"), hostProfile);
    }
    return true;
}

struct CachedPreviewEntry {
    QJsonObject response;
    QStringList imagePaths;
};

QMutex &dwgPreviewCacheMutex()
{
    static QMutex s_mtx;
    return s_mtx;
}

QHash<QString, CachedPreviewEntry> &dwgPreviewResultCache()
{
    static QHash<QString, CachedPreviewEntry> s_cache;
    return s_cache;
}

QHash<QString, QJsonObject> &xrefMapByFilePathCache()
{
    static QHash<QString, QJsonObject> s_cache;
    return s_cache;
}

QString normalizeCachePathKey(const QString &p)
{
    return QDir::cleanPath(QFileInfo(p).absoluteFilePath()).toLower();
}

QString normalizePathForCompare(const QString &p)
{
    const QString cleaned = QDir::cleanPath(QFileInfo(p).absoluteFilePath());
#ifdef Q_OS_WIN
    return cleaned.toLower();
#else
    return cleaned;
#endif
}

QString canonicalOrParentJoinedPath(const QString &p)
{
    const QFileInfo fi(p);
    const QString abs = fi.absoluteFilePath();
    QString resolved = abs;
    if (fi.exists() || fi.isSymLink()) {
        const QString canon = fi.canonicalFilePath();
        if (!canon.isEmpty()) resolved = canon;
    } else {
        const QString canonParent = fi.dir().canonicalPath();
        if (!canonParent.isEmpty()) {
            resolved = QDir(canonParent).filePath(fi.fileName());
        }
    }
    const QString cleaned = QDir::cleanPath(resolved);
#ifdef Q_OS_WIN
    return cleaned.toLower();
#else
    return cleaned;
#endif
}

bool areSameFileOrPath(const QString &a, const QString &b)
{
    if (a.trimmed().isEmpty() || b.trimmed().isEmpty()) return false;
    if (normalizePathForCompare(a) == normalizePathForCompare(b)) return true;
    if (canonicalOrParentJoinedPath(a) == canonicalOrParentJoinedPath(b)) return true;

#ifdef Q_OS_WIN
    if (QFileInfo::exists(a) && QFileInfo::exists(b)) {
        const std::wstring wA = QDir::toNativeSeparators(QFileInfo(a).absoluteFilePath()).toStdWString();
        const std::wstring wB = QDir::toNativeSeparators(QFileInfo(b).absoluteFilePath()).toStdWString();
        HANDLE hA = CreateFileW(wA.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        HANDLE hB = CreateFileW(wB.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        bool sameId = false;
        if (hA != INVALID_HANDLE_VALUE && hB != INVALID_HANDLE_VALUE) {
            BY_HANDLE_FILE_INFORMATION infoA{};
            BY_HANDLE_FILE_INFORMATION infoB{};
            if (GetFileInformationByHandle(hA, &infoA) && GetFileInformationByHandle(hB, &infoB)) {
                sameId = (infoA.dwVolumeSerialNumber == infoB.dwVolumeSerialNumber &&
                          infoA.nFileIndexHigh == infoB.nFileIndexHigh &&
                          infoA.nFileIndexLow == infoB.nFileIndexLow);
            }
        }
        if (hA != INVALID_HANDLE_VALUE) CloseHandle(hA);
        if (hB != INVALID_HANDLE_VALUE) CloseHandle(hB);
        if (sameId) return true;
    }
#endif
    return false;
}

QString resolveDwgInputPath(const QJsonObject &args, const QString &rawPath)
{
    const QString raw = rawPath.trimmed();
    if (raw.isEmpty()) return QString();
    if (QFileInfo::exists(raw)) return QDir::toNativeSeparators(QFileInfo(raw).absoluteFilePath());
    for (const QJsonValue &rv : args.value(QStringLiteral("_allowed_folders")).toArray()) {
        const QString root = rv.toString().trimmed();
        if (root.isEmpty()) continue;
        const QString cand = QDir(root).filePath(raw);
        if (QFileInfo::exists(cand)) return QDir::toNativeSeparators(QFileInfo(cand).absoluteFilePath());
    }
    return QDir::toNativeSeparators(raw);
}

QString resolvedAuxiliaryInputPath(const QJsonObject &args, const QString &key)
{
    const QString raw = args.value(key).toString().trimmed();
    return resolveDwgInputPath(args, raw);
}

QJsonObject coreArgsWithoutServiceKeys(const QJsonObject &args, const QStringList &extraExclude = QStringList())
{
    QJsonObject req;
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        if (it.key().startsWith(QLatin1Char('_'))) continue;
        if (extraExclude.contains(it.key())) continue;
        req.insert(it.key(), it.value());
    }
    return req;
}

/// Resolves an output path for interactive chat / PlanStaging temp sandbox, following the
/// same boundary rules as write_workspace_file: strictly inside attached folders, or
/// strictly inside temp () when `_sandbox_temp_only` is set — never roots.first() in that mode.
bool resolveDwgEngineOutputPath(const QJsonObject &args, const QString &rawOut, const QString &defaultExt,
                                QString &resolvedOut, QString &errCode, QString &errMsg)
{
    auto localTempDir = []() -> QString {
        auto *host = AiHostRegistry::host();
        QString base = host->tempDataDir();
        if (base.isEmpty()) base = QDir::tempPath() + QLatin1Char('/') + host->appIdentity().tempSubdir + QLatin1Char('/');
        if (!base.endsWith('/') && !base.endsWith('\\')) base += QLatin1Char('/');
        QDir().mkpath(base);
        return base;
    };
    QStringList roots;
    for (const QJsonValue &v : args.value(QStringLiteral("_allowed_folders")).toArray()) {
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(v.toString(), false);
        if (!c.isEmpty() && !roots.contains(c, Qt::CaseInsensitive)) roots.append(c);
    }
    const QString accessMode = args.value(QStringLiteral("_access_mode")).toString();
    const bool interactive = accessMode.startsWith(QLatin1String("Interactive"));
    const bool sandboxOnly = args.value(QStringLiteral("_sandbox_temp_only")).toBool();
    QStringList tempRoots;
    for (const QString &t : {QDir::tempPath(), localTempDir()}) {
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(t, false);
        if (!c.isEmpty() && !tempRoots.contains(c, Qt::CaseInsensitive)) tempRoots.append(c);
    }
    auto inside = [](const QString &canon, const QStringList &rr) {
        return !canon.isEmpty() && !rr.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, rr);
    };
    QString raw = rawOut.trimmed();
    if (raw.isEmpty()) {
        const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
        resolvedOut = QDir(localTempDir()).filePath(QStringLiteral("dwg_tool_%1.%2").arg(uid, defaultExt));
        return true;
    }
    if (QDir::isRelativePath(raw)) {
        if (sandboxOnly) raw = QDir(localTempDir()).filePath(raw);
        else if (!roots.isEmpty()) raw = QDir(roots.first()).filePath(raw);
        else if (interactive) {
            errCode = QStringLiteral("path_outside_allowed_folders");
            errMsg = QStringLiteral("К этому диалогу не прикреплена рабочая папка — запись «%1» невозможна.").arg(rawOut);
            return false;
        }
    }
    const QString canon = AiFileBoundaryPolicy::resolveCanonicalPath(QDir::cleanPath(QFileInfo(raw).absoluteFilePath()), false);
    if (canon.isEmpty()) {
        errCode = QStringLiteral("path_outside_allowed_folders");
        errMsg = QStringLiteral("Некорректный или недоступный путь записи: «%1».").arg(rawOut);
        return false;
    }
    if (sandboxOnly) {
        if (!inside(canon, tempRoots)) {
            errCode = QStringLiteral("path_outside_allowed_folders");
            errMsg = QStringLiteral("В temp-песочнице запрещена запись вне defaultTempDir: «%1».").arg(rawOut);
            return false;
        }
    } else if (interactive) {
        if (roots.isEmpty() || !inside(canon, roots)) {
            errCode = QStringLiteral("path_outside_allowed_folders");
            errMsg = QStringLiteral("Путь «%1» выходит за пределы прикреплённых рабочих папок пользователя.").arg(rawOut);
            return false;
        }
    }
    resolvedOut = canon;
    return true;
}

bool moveFileNoOverwriteAtomic(const QString &srcStaging,
                               const QString &dstFinal,
                               bool &outAlreadyExists,
                               QString &errOut)
{
    outAlreadyExists = false;
    const QFileInfo dstInfo(dstFinal);
    if (dstInfo.exists() || dstInfo.isSymLink()) {
        outAlreadyExists = true;
        errOut = QStringLiteral("Целевой файл уже существует и перезапись запрещена: %1")
                     .arg(QDir::toNativeSeparators(dstFinal));
        return false;
    }

#ifdef Q_OS_WIN
    const std::wstring srcW = QDir::toNativeSeparators(srcStaging).toStdWString();
    const std::wstring dstW = QDir::toNativeSeparators(dstFinal).toStdWString();
    if (MoveFileExW(srcW.c_str(), dstW.c_str(), 0)) {
        return true;
    }
    const DWORD errCode = GetLastError();
    if (errCode == ERROR_ALREADY_EXISTS || errCode == ERROR_FILE_EXISTS) {
        outAlreadyExists = true;
        errOut = QStringLiteral("Целевой файл появился во время операции и перезапись запрещена: %1")
                     .arg(QDir::toNativeSeparators(dstFinal));
        return false;
    }
    if (errCode == ERROR_NOT_SAME_DEVICE) {
        const QString ext = dstInfo.suffix().isEmpty() ? QStringLiteral("dwg") : dstInfo.suffix();
        const QString siblingTmp = dstInfo.absolutePath() +
            QStringLiteral("/.aidwg_commit_%1.%2").arg(QUuid::createUuid().toString(QUuid::Id128).left(12), ext);
        const std::wstring sibW = QDir::toNativeSeparators(siblingTmp).toStdWString();
        if (!CopyFileW(srcW.c_str(), sibW.c_str(), TRUE)) {
            errOut = QStringLiteral("Не удалось скопировать результат в целевой каталог %1 (код Win32: %2).")
                         .arg(QDir::toNativeSeparators(dstFinal)).arg(GetLastError());
            return false;
        }
        if (MoveFileExW(sibW.c_str(), dstW.c_str(), 0)) {
            QFile::remove(srcStaging);
            return true;
        }
        const DWORD moveErr = GetLastError();
        DeleteFileW(sibW.c_str());
        if (moveErr == ERROR_ALREADY_EXISTS || moveErr == ERROR_FILE_EXISTS) {
            outAlreadyExists = true;
            errOut = QStringLiteral("Целевой файл появился во время операции и перезапись запрещена: %1")
                         .arg(QDir::toNativeSeparators(dstFinal));
        } else {
            errOut = QStringLiteral("Не удалось зафиксировать выходной файл %1 (код Win32: %2).")
                         .arg(QDir::toNativeSeparators(dstFinal)).arg(moveErr);
        }
        return false;
    }
    errOut = QStringLiteral("Не удалось переместить результат в %1 (код Win32: %2).")
                 .arg(QDir::toNativeSeparators(dstFinal)).arg(errCode);
    return false;
#else
    if (QFile::rename(srcStaging, dstFinal)) {
        return true;
    }
    if (QFileInfo::exists(dstFinal) || QFileInfo(dstFinal).isSymLink()) {
        outAlreadyExists = true;
        errOut = QStringLiteral("Целевой файл появился во время операции и перезапись запрещена: %1")
                     .arg(QDir::toNativeSeparators(dstFinal));
        return false;
    }
    const QString ext = dstInfo.suffix().isEmpty() ? QStringLiteral("dwg") : dstInfo.suffix();
    const QString siblingTmp = dstInfo.absolutePath() +
        QStringLiteral("/.aidwg_commit_%1.%2").arg(QUuid::createUuid().toString(QUuid::Id128).left(12), ext);
    if (!QFile::copy(srcStaging, siblingTmp)) {
        errOut = QStringLiteral("Не удалось скопировать результат в целевой каталог %1.").arg(dstFinal);
        return false;
    }
    if (QFile::rename(siblingTmp, dstFinal)) {
        QFile::remove(srcStaging);
        return true;
    }
    QFile::remove(siblingTmp);
    if (QFileInfo::exists(dstFinal) || QFileInfo(dstFinal).isSymLink()) {
        outAlreadyExists = true;
        errOut = QStringLiteral("Целевой файл появился во время операции и перезапись запрещена: %1")
                     .arg(QDir::toNativeSeparators(dstFinal));
    } else {
        errOut = QStringLiteral("Не удалось перенести результат в %1.").arg(dstFinal);
    }
    return false;
#endif
}

void forwardBoundaryArgsToDwgCore(const QJsonObject &args, QJsonObject &req)
{
    for (const char *k : {"_allowed_read_roots", "_allowed_write_roots",
                          "_workspace_output_root", "_block_network_paths"}) {
        const QString key = QLatin1String(k);
        if (args.contains(key)) {
            req.insert(key, args.value(key));
        }
    }
}

bool canInPlaceUpdateDwgSource(const QJsonObject &args,
                               const QString &srcPath,
                               int plotId,
                               bool cleanupTempSrc)
{
    if (plotId > 0 || cleanupTempSrc || srcPath.trimmed().isEmpty()) {
        return false;
    }
    if (!args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false)) {
        return false;
    }
    const QJsonArray wRootsArr = args.value(QStringLiteral("_allowed_write_roots")).toArray();
    if (wRootsArr.isEmpty()) {
        return true;
    }
    QStringList roots;
    for (const QJsonValue &v : wRootsArr) {
        if (v.isString() && !v.toString().trimmed().isEmpty()) {
            roots.append(v.toString());
        }
    }
    const QString srcCanon = AiFileBoundaryPolicy::resolveCanonicalPath(srcPath, false);
    return !srcCanon.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(srcCanon, roots);
}

class OwnedDwgOutputTarget
{
public:
    OwnedDwgOutputTarget() = default;
    ~OwnedDwgOutputTarget() { discard(); }

    OwnedDwgOutputTarget(const OwnedDwgOutputTarget &) = delete;
    OwnedDwgOutputTarget &operator=(const OwnedDwgOutputTarget &) = delete;

    bool prepare(const QString &srcPath,
                 const QString &requestedOutPathRaw,
                 const QString &defaultOutDir,
                 const QString &tempDir,
                 const QString &slug,
                 const QString &opTag,
                 const QString &ext,
                 bool allowOverwriteExisting,
                 QString &errOut,
                 bool allowTransactionalInPlace = false)
    {
        discard();
        mSrcPath = srcPath;
        mTempDir = tempDir;
        mAllowTransactionalInPlace = allowTransactionalInPlace;
        mAllowOverwriteExisting = allowOverwriteExisting || allowTransactionalInPlace;
        mBackupPath.clear();
        const QString cleanExt = ext.trimmed().isEmpty() ? QStringLiteral("dwg") : ext.trimmed().toLower();
        const QString reqTrimmed = requestedOutPathRaw.trimmed();
        QString outBaseDir = defaultOutDir.trimmed().isEmpty() ? tempDir : defaultOutDir;
        if (!outBaseDir.isEmpty() && !outBaseDir.endsWith(QLatin1Char('/')) && !outBaseDir.endsWith(QLatin1Char('\\'))) {
            outBaseDir.append(QLatin1Char('/'));
        }

        if (reqTrimmed.isEmpty()) {
            for (int attempt = 0; attempt < 16; ++attempt) {
                const QString u = QUuid::createUuid().toString(QUuid::Id128).left(12);
                const QString cand = outBaseDir + QStringLiteral("%1_%2_%3.%4").arg(slug, opTag, u, cleanExt);
                const QFileInfo fi(cand);
                if (!fi.exists() && !fi.isSymLink() && !areSameFileOrPath(cand, mSrcPath)) {
                    mFinalPath = fi.absoluteFilePath();
                    break;
                }
            }
            if (mFinalPath.isEmpty()) {
                errOut = QStringLiteral("Не удалось сгенерировать уникальное имя выходного файла.");
                return false;
            }
        } else {
            const QFileInfo reqInfo(reqTrimmed);
            if (reqInfo.isDir()) {
                errOut = QStringLiteral("Указанный output_path является каталогом, а не файлом: %1")
                             .arg(QDir::toNativeSeparators(reqTrimmed));
                return false;
            }
            if (!mAllowTransactionalInPlace && areSameFileOrPath(mSrcPath, reqTrimmed)) {
                errOut = QStringLiteral("Перезапись исходного файла DWG запрещена: output_path совпадает с входным файлом (%1). Укажите новый путь.")
                             .arg(QDir::toNativeSeparators(reqTrimmed));
                return false;
            }
            if (!mAllowOverwriteExisting && (reqInfo.exists() || reqInfo.isSymLink())) {
                errOut = QStringLiteral("Целевой файл уже существует и перезапись без явного подтверждения запрещена: %1. Укажите новый output_path.")
                             .arg(QDir::toNativeSeparators(reqTrimmed));
                return false;
            }
            mFinalPath = reqInfo.absoluteFilePath();
        }

        QString stageExt = QFileInfo(mFinalPath).suffix().toLower();
        if (stageExt.isEmpty()) stageExt = cleanExt;

        for (int attempt = 0; attempt < 16; ++attempt) {
            const QString u = QUuid::createUuid().toString(QUuid::Id128).left(16);
            const QString cand = tempDir + QStringLiteral(".aidwg_stage_%1_%2.%3").arg(opTag, u, stageExt);
            const QFileInfo fi(cand);
            if (!fi.exists() && !fi.isSymLink() &&
                !areSameFileOrPath(cand, mSrcPath) &&
                !areSameFileOrPath(cand, mFinalPath)) {
                mStagingPath = fi.absoluteFilePath();
                break;
            }
        }
        if (mStagingPath.isEmpty()) {
            mFinalPath.clear();
            errOut = QStringLiteral("Не удалось выделить уникальный временный файл для операции.");
            return false;
        }

        mPrepared = true;
        mCommitted = false;
        return true;
    }

    QString stagingPath() const { return mStagingPath; }
    QString finalPath() const { return mFinalPath; }
    QString backupPath() const { return mBackupPath; }

    void discard()
    {
        if (!mPrepared || mCommitted) {
            mPrepared = false;
            mStagingPath.clear();
            return;
        }
        if (!mStagingPath.isEmpty()) {
            const QFileInfo fi(mStagingPath);
            if ((fi.exists() || fi.isSymLink()) &&
                !areSameFileOrPath(mStagingPath, mSrcPath) &&
                !areSameFileOrPath(mStagingPath, mFinalPath)) {
                QFile::remove(mStagingPath);
            }
        }
        mPrepared = false;
        mStagingPath.clear();
    }

    bool commit(QString &committedPathOut, QString &errOut)
    {
        if (!mPrepared || mCommitted) {
            errOut = QStringLiteral("Выходной буфер операции DWG не подготовлен.");
            return false;
        }
        const QFileInfo stInfo(mStagingPath);
        if (!stInfo.exists() || !stInfo.isFile() || stInfo.size() <= 0) {
            discard();
            errOut = QStringLiteral("Исполнитель не создал непустой выходной файл DWG.");
            return false;
        }
        if (!mAllowTransactionalInPlace && areSameFileOrPath(mSrcPath, mFinalPath)) {
            discard();
            errOut = QStringLiteral("Перезапись исходного файла DWG запрещена.");
            return false;
        }
        const QFileInfo dstInfo(mFinalPath);
        if (!mAllowOverwriteExisting && (dstInfo.exists() || dstInfo.isSymLink())) {
            discard();
            errOut = QStringLiteral("Целевой файл появился во время операции и перезапись запрещена: %1")
                         .arg(QDir::toNativeSeparators(mFinalPath));
            return false;
        }
        if (mAllowTransactionalInPlace && dstInfo.exists() && dstInfo.isFile()) {
            QString bErr;
            const QString bkDir = QDir(mTempDir).filePath(QStringLiteral(".aicore_backups"));
            const QString bk = AiFileBoundaryPolicy::createBackupCopy(mFinalPath, bkDir, &bErr);
            if (bk.isEmpty()) {
                discard();
                errOut = bErr.isEmpty() ? QStringLiteral("Не удалось создать резервную копию DWG перед заменой.") : bErr;
                return false;
            }
            mBackupPath = bk;
        }
        QDir().mkpath(dstInfo.absolutePath());
        bool alreadyExists = false;
        if (!AiFileBoundaryPolicy::atomicReplaceFile(mStagingPath, mFinalPath, mAllowOverwriteExisting, &errOut, &alreadyExists)) {
            Q_UNUSED(alreadyExists);
            discard();
            return false;
        }
        mCommitted = true;
        mPrepared = false;
        mStagingPath.clear();
        committedPathOut = QDir::toNativeSeparators(mFinalPath);
        return true;
    }

private:
    bool mPrepared = false;
    bool mCommitted = false;
    bool mAllowOverwriteExisting = false;
    bool mAllowTransactionalInPlace = false;
    QString mTempDir;
    QString mSrcPath;
    QString mFinalPath;
    QString mStagingPath;
    QString mBackupPath;
};

QString formatHostDocDisplayTitle(const AiHostDocumentInfo &doc)
{
    if (!doc.displayTitle.trimmed().isEmpty()) return doc.displayTitle.trimmed();
    const QString nTop = doc.nameTop.trimmed();
    const QString nBot = doc.name.trimmed();
    if (!nTop.isEmpty() && !nBot.isEmpty() && nTop.compare(nBot, Qt::CaseInsensitive) != 0) {
        return nTop + QStringLiteral(" / ") + nBot;
    }
    return !nBot.isEmpty() ? nBot : nTop;
}

QString sanitizeDwgSlug(QString raw, const QString &fallback)
{
    raw = raw.trimmed();
    // Strip prior iterative temp suffixes (_geom_xxxxxxxx, _edited_xxxxxxxx, _purged_xxxxxxxx, _<8hex>)
    static const QRegularExpression iterSuffixRe(QStringLiteral(R"((?:_(?:geom|edited|purged|cleaned|cloud|ann))?_[0-9a-fA-F]{6,10}$)"));
    while (iterSuffixRe.match(raw).hasMatch()) {
        raw.remove(iterSuffixRe);
    }
    raw.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
    while (raw.contains(QStringLiteral("__"))) raw.replace(QStringLiteral("__"), QStringLiteral("_"));
    while (raw.startsWith(QChar('_')) || raw.startsWith(QChar('.'))) raw.remove(0, 1);
    while (raw.endsWith(QChar('_')) || raw.endsWith(QChar('.'))) raw.chop(1);
    if (raw.size() > 60) raw = raw.left(60);
    return raw.isEmpty() ? fallback : raw;
}

bool downloadSourceDwg(const QJsonObject &args,
                       const QString &tempDir,
                       const QString &uid,
                       int &outPlotId,
                       QString &outPath,
                       bool &outCleanup,
                       QString &outTitle,
                       QString &outSlug,
                       QString &outExt,
                       QString &outErr)
{
    outPlotId = args.value("plot_id").toInt(0);
    outPath = args.value("file_path").toString().trimmed();
    if (outPath.isEmpty()) outPath = args.value("dwg_path").toString().trimmed();
    outCleanup = false;
    outExt = QStringLiteral("dwg");
    outSlug = QStringLiteral("dwg_%1").arg(uid);

    // If caller already supplied an existing local file_path (e.g. cached DWG or attached file),
    // reuse it directly without re-downloading from the DB, while preserving plot_id metadata!
    if (!outPath.isEmpty() && QFileInfo::exists(outPath)) {
        const QFileInfo fi(outPath);
        if (outPlotId <= 0) outPlotId = args.value("_orig_plot_id").toInt(0);
        outTitle = args.value("_plot_title").toString().trimmed();
        if (outTitle.isEmpty()) outTitle = fi.fileName();
        outExt = fi.suffix().toLower();
        if (outExt.isEmpty()) outExt = QStringLiteral("dwg");
        outSlug = sanitizeDwgSlug(args.value("_base_name_hint").toString().trimmed().isEmpty()
                                      ? fi.completeBaseName()
                                      : args.value("_base_name_hint").toString().trimmed(),
                                  QStringLiteral("drawing"));
        return true;
    }

    if (outPlotId > 0) {
        auto *host = AiHostRegistry::host();
        AiHostDocumentInfo docInfo;
        if (!host->getDocumentInfo(outPlotId, docInfo)) {
            outErr = QStringLiteral("Документ #%1 не найден в хранилище проектов (для автономной работы укажите локальный file_path).").arg(outPlotId);
            return false;
        }
        outTitle = formatHostDocDisplayTitle(docInfo);
        QString e = docInfo.extension.trimmed().toLower();
        while (e.startsWith('.')) e.remove(0, 1);
        if (!e.isEmpty()) outExt = e;
        if (outExt != QStringLiteral("dwg") && outExt != QStringLiteral("dxf")) {
            outErr = QStringLiteral("Документ #%1 имеет формат .%2 (ожидается .dwg или .dxf).").arg(outPlotId).arg(outExt);
            return false;
        }
        QString slug = docInfo.code.trimmed();
        if (slug.isEmpty()) slug = QStringLiteral("plot_%1").arg(outPlotId);
        outSlug = sanitizeDwgSlug(slug, QStringLiteral("plot_%1").arg(outPlotId));

        if (QCoreApplication::instance() && QThread::currentThread() == QCoreApplication::instance()->thread()) {
            bool needsCleanup = false;
            if (AiDwgEngine::prepareCachedPlotDwg(outPlotId, outPath, nullptr, &needsCleanup, &outErr)) {
                outCleanup = needsCleanup;
                return true;
            }
        }
        outPath = tempDir + QStringLiteral("dwg_src_%1_%2.%3").arg(uid).arg(outPlotId).arg(outExt);
        QString dlErr;
        if (!host->downloadDocumentFile(outPlotId, outPath, &dlErr)) {
            outErr = dlErr.isEmpty() ? QStringLiteral("Не удалось скачать чертёж #%1 из хранилища.").arg(outPlotId) : dlErr;
            return false;
        }
        outCleanup = true;
        return true;
    }

    outErr = QStringLiteral("Укажите существующий plot_id или file_path (.dwg / .dxf).");
    return false;
}

QImage compositeWhite(const QImage &src)
{
    if (src.isNull()) return {};
    if (!src.hasAlphaChannel()) {
        return src.format() == QImage::Format_RGB888 ? src : src.convertToFormat(QImage::Format_RGB888);
    }
    QImage out(src.size(), QImage::Format_RGB888);
    out.fill(Qt::white);
    QPainter p(&out);
    p.drawImage(0, 0, src);
    p.end();
    return out;
}

/// Thread-agnostic persistent JSON-Lines client for `AiDwgCore.exe --server`.
/// Uses native Win32 pipes + KILL_ON_JOB_CLOSE Job Object on Windows so any ephemeral
/// QThread worker in AiAgentService can call the warm .NET daemon safely without Qt QObject thread-affinity deadlocks.
class AiDwgPersistentDaemon
{
public:
    static AiDwgPersistentDaemon &instance()
    {
        static AiDwgPersistentDaemon s_inst;
        return s_inst;
    }

    void shutdown()
    {
        QMutexLocker lock(&m_mutex);
        stopUnlocked();
    }

    bool call(const QString &exePath,
              const QJsonObject &request,
              int timeoutMs,
              QJsonObject &outResponse,
              bool &outWasCancelled,
              bool &outTimedOut)
    {
        QMutexLocker lock(&m_mutex);
        outWasCancelled = false;
        outTimedOut = false;

#ifdef Q_OS_WIN
        const QFileInfo fi(exePath);
        const QDateTime mtime = fi.lastModified();

        if (!isRunningUnlocked() || m_exePath != exePath || m_exeMtime != mtime) {
            stopUnlocked();
            if (!startUnlocked(exePath, mtime)) {
                return false;
            }
        }

        const QString reqId = QUuid::createUuid().toString(QUuid::Id128).left(12);
        QJsonObject payload = request;
        payload.insert(QStringLiteral("id"), reqId);

        QByteArray lineBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
        lineBytes.append("\r\n");

        QElapsedTimer timer;
        timer.start();

        const char *ptr = lineBytes.constData();
        DWORD remaining = static_cast<DWORD>(lineBytes.size());
        constexpr DWORD kWriteChunk = 16384;
        while (remaining > 0) {
            if (AiToolCancellation::isCancelled()) {
                outWasCancelled = true;
                stopUnlocked();
                return false;
            }
            if (timer.elapsed() >= timeoutMs) {
                outTimedOut = true;
                stopUnlocked();
                return false;
            }
            if (!isRunningUnlocked()) {
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }
            const DWORD toWrite = remaining < kWriteChunk ? remaining : kWriteChunk;
            DWORD written = 0;
            if (!WriteFile(m_hStdinWrite, ptr, toWrite, &written, nullptr) || written == 0) {
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }
            ptr += written;
            remaining -= written;
        }
        FlushFileBuffers(m_hStdinWrite);

        char chunk[8192];

        while (timer.elapsed() < timeoutMs) {
            if (AiToolCancellation::isCancelled()) {
                outWasCancelled = true;
                stopUnlocked();
                return false;
            }

            drainStderrUnlocked();

            DWORD avail = 0;
            if (!PeekNamedPipe(m_hStdoutRead, nullptr, 0, nullptr, &avail, nullptr)) {
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }

            if (avail > 0) {
                DWORD toRead = avail < sizeof(chunk) ? avail : static_cast<DWORD>(sizeof(chunk));
                DWORD bytesRead = 0;
                if (!ReadFile(m_hStdoutRead, chunk, toRead, &bytesRead, nullptr) || bytesRead == 0) {
                    stopUnlocked();
                    return false;
                }
                m_readBuf.append(chunk, static_cast<int>(bytesRead));
            }

            int nlIdx = -1;
            while ((nlIdx = m_readBuf.indexOf('\n')) >= 0) {
                QByteArray rawLine = m_readBuf.left(nlIdx).trimmed();
                m_readBuf.remove(0, nlIdx + 1);
                if (rawLine.isEmpty()) continue;

                QJsonParseError perr;
                const QJsonDocument doc = QJsonDocument::fromJson(rawLine, &perr);
                if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
                    stopUnlocked();
                    return false;
                }
                const QJsonObject obj = doc.object();
                if (!obj.value(QStringLiteral("id")).toString().isEmpty() &&
                    obj.value(QStringLiteral("id")).toString() != reqId) {
                    continue;
                }
                outResponse = obj;
                return true;
            }

            if (avail == 0) {
                if (WaitForSingleObject(m_hProcess, 4) == WAIT_OBJECT_0) {
                    stopUnlocked();
                    return false;
                }
            }
        }

        outTimedOut = true;
        stopUnlocked();
        return false;
#else
        const QFileInfo fi(exePath);
        const QDateTime mtime = fi.lastModified();

        if (!isRunningUnlocked() || m_exePath != exePath || m_exeMtime != mtime) {
            stopUnlocked();
            if (!startUnlocked(exePath, mtime)) {
                return false;
            }
        }

        const QString reqId = QUuid::createUuid().toString(QUuid::Id128).left(12);
        QJsonObject payload = request;
        payload.insert(QStringLiteral("id"), reqId);

        QByteArray lineBytes = QJsonDocument(payload).toJson(QJsonDocument::Compact);
        lineBytes.append('\n');

        QElapsedTimer timer;
        timer.start();

        const char *ptr = lineBytes.constData();
        ssize_t remaining = static_cast<ssize_t>(lineBytes.size());
        while (remaining > 0) {
            if (AiToolCancellation::isCancelled()) {
                outWasCancelled = true;
                stopUnlocked();
                return false;
            }
            if (timer.elapsed() >= timeoutMs) {
                outTimedOut = true;
                stopUnlocked();
                return false;
            }
            if (!isRunningUnlocked()) {
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }
            struct pollfd pfd{};
            pfd.fd = m_fdStdinWrite;
            pfd.events = POLLOUT;
            const int pr = ::poll(&pfd, 1, 20);
            if (pr < 0) {
                if (errno == EINTR) continue;
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }
            if (pr == 0) continue;
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }
            const ssize_t written = ::write(m_fdStdinWrite, ptr, static_cast<size_t>(std::min<ssize_t>(remaining, 16384)));
            if (written < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }
            if (written == 0) {
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }
            ptr += written;
            remaining -= written;
        }

        char chunk[8192];
        while (timer.elapsed() < timeoutMs) {
            if (AiToolCancellation::isCancelled()) {
                outWasCancelled = true;
                stopUnlocked();
                return false;
            }
            drainStderrUnlocked();

            int nlIdx = -1;
            while ((nlIdx = m_readBuf.indexOf('\n')) >= 0) {
                QByteArray rawLine = m_readBuf.left(nlIdx).trimmed();
                m_readBuf.remove(0, nlIdx + 1);
                if (rawLine.isEmpty()) continue;

                QJsonParseError perr;
                const QJsonDocument doc = QJsonDocument::fromJson(rawLine, &perr);
                if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
                    stopUnlocked();
                    return false;
                }
                const QJsonObject obj = doc.object();
                if (!obj.value(QStringLiteral("id")).toString().isEmpty() &&
                    obj.value(QStringLiteral("id")).toString() != reqId) {
                    continue;
                }
                outResponse = obj;
                return true;
            }

            const qint64 leftMs = std::max<qint64>(1, timeoutMs - timer.elapsed());
            const int waitSlice = static_cast<int>(std::min<qint64>(leftMs, 20));
            struct pollfd pfds[2]{};
            pfds[0].fd = m_fdStdoutRead;
            pfds[0].events = POLLIN;
            pfds[1].fd = m_fdStderrRead;
            pfds[1].events = POLLIN;
            const nfds_t nfds = (m_fdStderrRead >= 0) ? 2 : 1;
            const int pr = ::poll(pfds, nfds, waitSlice);
            if (pr < 0) {
                if (errno == EINTR) continue;
                stopUnlocked();
                return false;
            }
            if (pr > 0 && (pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
                const ssize_t n = ::read(m_fdStdoutRead, chunk, sizeof(chunk));
                if (n > 0) {
                    m_readBuf.append(chunk, static_cast<int>(n));
                } else if (n == 0) {
                    drainStderrUnlocked();
                    stopUnlocked();
                    return false;
                } else if (errno != EAGAIN && errno != EINTR) {
                    drainStderrUnlocked();
                    stopUnlocked();
                    return false;
                }
            }
            if (pr == 0 && !isRunningUnlocked()) {
                drainStderrUnlocked();
                stopUnlocked();
                return false;
            }
        }

        outTimedOut = true;
        stopUnlocked();
        return false;
#endif
    }

    QString lastStderr()
    {
        QMutexLocker lock(&m_mutex);
        return QString::fromUtf8(m_lastStderr).trimmed();
    }

private:
    AiDwgPersistentDaemon() = default;
    ~AiDwgPersistentDaemon() { stopUnlocked(); }

#ifdef Q_OS_WIN
    bool isRunningUnlocked() const
    {
        return m_hProcess != nullptr && WaitForSingleObject(m_hProcess, 0) == WAIT_TIMEOUT;
    }

    void drainStderrUnlocked()
    {
        if (!m_hStderrRead) return;
        DWORD avail = 0;
        while (PeekNamedPipe(m_hStderrRead, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            char buf[2048];
            DWORD toRead = avail < sizeof(buf) ? avail : static_cast<DWORD>(sizeof(buf));
            DWORD got = 0;
            if (!ReadFile(m_hStderrRead, buf, toRead, &got, nullptr) || got == 0) break;
            m_lastStderr.append(buf, static_cast<int>(got));
            if (m_lastStderr.size() > 4096) {
                m_lastStderr = m_lastStderr.right(4096);
            }
        }
    }

    bool startUnlocked(const QString &exePath, const QDateTime &mtime)
    {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(SECURITY_ATTRIBUTES);
        sa.bInheritHandle = TRUE;

        HANDLE hStdinRead = nullptr, hStdinWrite = nullptr;
        HANDLE hStdoutRead = nullptr, hStdoutWrite = nullptr;
        HANDLE hStderrRead = nullptr, hStderrWrite = nullptr;

        if (!CreatePipe(&hStdinRead, &hStdinWrite, &sa, 262144)) return false;
        SetHandleInformation(hStdinWrite, HANDLE_FLAG_INHERIT, 0);

        if (!CreatePipe(&hStdoutRead, &hStdoutWrite, &sa, 262144)) {
            CloseHandle(hStdinRead);
            CloseHandle(hStdinWrite);
            return false;
        }
        SetHandleInformation(hStdoutRead, HANDLE_FLAG_INHERIT, 0);

        if (CreatePipe(&hStderrRead, &hStderrWrite, &sa, 16384)) {
            SetHandleInformation(hStderrRead, HANDLE_FLAG_INHERIT, 0);
        }

        STARTUPINFOW si{};
        si.cb = sizeof(STARTUPINFOW);
        si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        si.hStdInput = hStdinRead;
        si.hStdOutput = hStdoutWrite;
        si.hStdError = hStderrWrite ? hStderrWrite : hStdoutWrite;

        PROCESS_INFORMATION pi{};
        QString cmdLine = QStringLiteral("\"%1\" --server").arg(QDir::toNativeSeparators(exePath));
        std::wstring cmdW = cmdLine.toStdWString();

        const BOOL started = CreateProcessW(
            nullptr,
            cmdW.data(),
            nullptr,
            nullptr,
            TRUE,
            CREATE_NO_WINDOW,
            nullptr,
            nullptr,
            &si,
            &pi);

        CloseHandle(hStdinRead);
        CloseHandle(hStdoutWrite);
        if (hStderrWrite) CloseHandle(hStderrWrite);

        if (!started) {
            CloseHandle(hStdinWrite);
            CloseHandle(hStdoutRead);
            if (hStderrRead) CloseHandle(hStderrRead);
            return false;
        }

        CloseHandle(pi.hThread);
        m_hProcess = pi.hProcess;
        m_hStdinWrite = hStdinWrite;
        m_hStdoutRead = hStdoutRead;
        m_hStderrRead = hStderrRead;
        m_exePath = exePath;
        m_exeMtime = mtime;
        m_readBuf.clear();
        m_lastStderr.clear();

        // Bind child daemon to a KILL_ON_JOB_CLOSE Job Object so zero orphan AiDwgCore processes can ever survive
        if (!m_hJob) {
            m_hJob = CreateJobObjectW(nullptr, nullptr);
            if (m_hJob) {
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
                jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                SetInformationJobObject(m_hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
            }
        }
        if (m_hJob) {
            AssignProcessToJobObject(m_hJob, m_hProcess);
        }
        return true;
    }

    void stopUnlocked()
    {
        if (m_hStdinWrite) {
            const char *bye = "{\"op\":\"shutdown\"}\r\n";
            DWORD written = 0;
            WriteFile(m_hStdinWrite, bye, static_cast<DWORD>(strlen(bye)), &written, nullptr);
            CloseHandle(m_hStdinWrite);
            m_hStdinWrite = nullptr;
        }
        if (m_hStdoutRead) {
            CloseHandle(m_hStdoutRead);
            m_hStdoutRead = nullptr;
        }
        if (m_hStderrRead) {
            drainStderrUnlocked();
            CloseHandle(m_hStderrRead);
            m_hStderrRead = nullptr;
        }
        if (m_hProcess) {
            if (WaitForSingleObject(m_hProcess, 400) != WAIT_OBJECT_0) {
                TerminateProcess(m_hProcess, 1);
                WaitForSingleObject(m_hProcess, 500);
            }
            CloseHandle(m_hProcess);
            m_hProcess = nullptr;
        }
        m_readBuf.clear();
    }

    HANDLE m_hProcess = nullptr;
    HANDLE m_hStdinWrite = nullptr;
    HANDLE m_hStdoutRead = nullptr;
    HANDLE m_hStderrRead = nullptr;
    HANDLE m_hJob = nullptr;
#else
    bool isRunningUnlocked() const
    {
        if (m_pid <= 0) return false;
        int status = 0;
        const pid_t r = ::waitpid(m_pid, &status, WNOHANG);
        return r == 0;
    }

    void drainStderrUnlocked()
    {
        if (m_fdStderrRead < 0) return;
        char buf[2048];
        for (;;) {
            const ssize_t got = ::read(m_fdStderrRead, buf, sizeof(buf));
            if (got <= 0) break;
            m_lastStderr.append(buf, static_cast<int>(got));
            if (m_lastStderr.size() > 4096) {
                m_lastStderr = m_lastStderr.right(4096);
            }
        }
    }

    static void setNonBlocking(int fd)
    {
        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0) {
            ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
    }

    bool startUnlocked(const QString &exePath, const QDateTime &mtime)
    {
        int stdinPipe[2] = {-1, -1};
        int stdoutPipe[2] = {-1, -1};
        int stderrPipe[2] = {-1, -1};
        if (::pipe(stdinPipe) != 0) return false;
        if (::pipe(stdoutPipe) != 0) {
            ::close(stdinPipe[0]);
            ::close(stdinPipe[1]);
            return false;
        }
        const bool hasStderr = (::pipe(stderrPipe) == 0);

        const QByteArray exeBytes = QFile::encodeName(exePath);
        const pid_t pid = ::fork();
        if (pid < 0) {
            ::close(stdinPipe[0]);
            ::close(stdinPipe[1]);
            ::close(stdoutPipe[0]);
            ::close(stdoutPipe[1]);
            if (hasStderr) {
                ::close(stderrPipe[0]);
                ::close(stderrPipe[1]);
            }
            return false;
        }
        if (pid == 0) {
            ::dup2(stdinPipe[0], STDIN_FILENO);
            ::dup2(stdoutPipe[1], STDOUT_FILENO);
            if (hasStderr) {
                ::dup2(stderrPipe[1], STDERR_FILENO);
            } else {
                ::dup2(stdoutPipe[1], STDERR_FILENO);
            }
            ::close(stdinPipe[0]);
            ::close(stdinPipe[1]);
            ::close(stdoutPipe[0]);
            ::close(stdoutPipe[1]);
            if (hasStderr) {
                ::close(stderrPipe[0]);
                ::close(stderrPipe[1]);
            }
            char arg0[] = "--server";
            char *argv[] = { const_cast<char *>(exeBytes.constData()), arg0, nullptr };
            ::execvp(exeBytes.constData(), argv);
            ::_exit(127);
        }

        ::close(stdinPipe[0]);
        ::close(stdoutPipe[1]);
        if (hasStderr) ::close(stderrPipe[1]);

        setNonBlocking(stdinPipe[1]);
        setNonBlocking(stdoutPipe[0]);
        if (hasStderr) setNonBlocking(stderrPipe[0]);

        m_pid = pid;
        m_fdStdinWrite = stdinPipe[1];
        m_fdStdoutRead = stdoutPipe[0];
        m_fdStderrRead = hasStderr ? stderrPipe[0] : -1;
        m_exePath = exePath;
        m_exeMtime = mtime;
        m_readBuf.clear();
        m_lastStderr.clear();
        return true;
    }

    void stopUnlocked()
    {
        if (m_fdStdinWrite >= 0) {
            const char *bye = "{\"op\":\"shutdown\"}\n";
            const ssize_t ignored = ::write(m_fdStdinWrite, bye, strlen(bye));
            Q_UNUSED(ignored);
            ::close(m_fdStdinWrite);
            m_fdStdinWrite = -1;
        }
        if (m_fdStdoutRead >= 0) {
            ::close(m_fdStdoutRead);
            m_fdStdoutRead = -1;
        }
        if (m_fdStderrRead >= 0) {
            drainStderrUnlocked();
            ::close(m_fdStderrRead);
            m_fdStderrRead = -1;
        }
        if (m_pid > 0) {
            int status = 0;
            bool exited = false;
            for (int i = 0; i < 20; ++i) {
                if (::waitpid(m_pid, &status, WNOHANG) == m_pid) {
                    exited = true;
                    break;
                }
                QThread::msleep(20);
            }
            if (!exited) {
                ::kill(m_pid, SIGKILL);
                ::waitpid(m_pid, &status, 0);
            }
            m_pid = -1;
        }
        m_readBuf.clear();
    }

    pid_t m_pid = -1;
    int m_fdStdinWrite = -1;
    int m_fdStdoutRead = -1;
    int m_fdStderrRead = -1;
#endif

    QMutex m_mutex;
    QString m_exePath;
    QDateTime m_exeMtime;
    QByteArray m_readBuf;
    QByteArray m_lastStderr;
};

} // namespace

QJsonObject AiDwgEngine::makeOk(const QJsonValue &result)
{
    return QJsonObject{{"ok", true}, {"result", result}};
}

QJsonObject AiDwgEngine::makeError(const QString &message)
{
    return QJsonObject{{"ok", false}, {"error", message}};
}

QString AiDwgEngine::defaultTempDir()
{
    auto *host = AiHostRegistry::host();
    QString base = host->tempDataDir();
    if (base.isEmpty()) {
        base = QDir::tempPath() + QLatin1Char('/') + host->appIdentity().tempSubdir + QLatin1Char('/');
    }
    if (!base.endsWith('/') && !base.endsWith('\\')) base += '/';
    QDir().mkpath(base);
    return base;
}

QString AiDwgEngine::findDwgCoreExe()
{
    const QString envCore = qEnvironmentVariable("AICORE_DWG_CORE").trimmed();
    if (!envCore.isEmpty() && QFileInfo::exists(envCore)) {
        return QDir::toNativeSeparators(envCore);
    }
    const QString envOverride = qEnvironmentVariable("VPROJECT_AI_DWG_CORE").trimmed();
    if (!envOverride.isEmpty() && QFileInfo::exists(envOverride)) {
        return QDir::toNativeSeparators(envOverride);
    }

#ifdef Q_OS_WIN
    const QString binName = QStringLiteral("AiDwgCore.exe");
#else
    const QString binName = QStringLiteral("AiDwgCore");
#endif

    QStringList candidates;
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidates << (appDir + QStringLiteral("/AiDwgCore/") + binName);
        candidates << (appDir + QStringLiteral("/") + binName);
        candidates << (appDir + QStringLiteral("/../AiDwgCore/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/Release/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/Release/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/x64/Release/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/x64/Release/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/x64/Release/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/x64/Debug/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/x64/Debug/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/x64/Debug/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/Release/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/Debug/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/Debug/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../dwg_core/bin/Debug/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/Release/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/Release/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/x64/Release/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/x64/Release/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/x64/Release/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/x64/Debug/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/x64/Debug/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/x64/Debug/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/Release/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/Debug/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/Debug/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../../dwg_core/bin/Debug/") + binName);
        candidates << (appDir + QStringLiteral("/../../../ai_core/dwg_core/bin/Release/net8.0/") + binName);
        candidates << (appDir + QStringLiteral("/../../../ai_core/dwg_core/bin/Release/net48/") + binName);
        candidates << (appDir + QStringLiteral("/../../../ai_core/dwg_core/bin/x64/Release/") + binName);
        candidates << (appDir + QStringLiteral("/../../../ai_core/dwg_core/bin/x64/Debug/") + binName);
        candidates << (appDir + QStringLiteral("/../../../ai_core/dwg_core/bin/Release/") + binName);
        candidates << (appDir + QStringLiteral("/../../../ai_core/dwg_core/bin/Debug/") + binName);
    }
    candidates << AiHostRegistry::host()->additionalDwgCoreSearchPaths();
    if (!appDir.isEmpty()) {
#ifdef _DEBUG
        candidates << (appDir + QStringLiteral("/../../../BUILDSd/bin64/exe/AiDwgCore/") + binName);
        candidates << (appDir + QStringLiteral("/../../../BUILDS/bin64/exe/AiDwgCore/") + binName);
#else
        candidates << (appDir + QStringLiteral("/../../../BUILDS/bin64/exe/AiDwgCore/") + binName);
        candidates << (appDir + QStringLiteral("/../../../BUILDSd/bin64/exe/AiDwgCore/") + binName);
#endif
    }

    for (const QString &c : candidates) {
        const QFileInfo fi(c);
        if (fi.isFile()) {
            return QDir::toNativeSeparators(fi.absoluteFilePath());
        }
    }
    return {};
}

QString AiDwgEngine::findAcCoreConsole(const QString &overridePath)
{
    if (!overridePath.trimmed().isEmpty() && QFileInfo::exists(overridePath.trimmed())) {
        return QDir::toNativeSeparators(overridePath.trimmed());
    }
    const QString envPath = qEnvironmentVariable("AUTOCAD_CORE_CONSOLE").trimmed();
    if (envPath.compare(QLatin1String("none"), Qt::CaseInsensitive) == 0 ||
        envPath.compare(QLatin1String("disabled"), Qt::CaseInsensitive) == 0) {
        return {};
    }
    if (!envPath.isEmpty() && QFileInfo::exists(envPath)) {
        return QDir::toNativeSeparators(envPath);
    }

#ifdef Q_OS_WIN
    // Scan Windows registry across all installed AutoCAD versions (2013..2026+, any drive)
    struct FoundAcad {
        QString verKey;
        QString exePath;
    };
    QList<FoundAcad> regMatches;
    const QStringList roots{
        QStringLiteral("HKEY_LOCAL_MACHINE\\SOFTWARE\\Autodesk\\AutoCAD"),
        QStringLiteral("HKEY_CURRENT_USER\\SOFTWARE\\Autodesk\\AutoCAD")
    };
    for (const QString &rootPath : roots) {
        QSettings rootReg(rootPath, QSettings::NativeFormat);
        const QStringList versions = rootReg.childGroups();
        for (const QString &ver : versions) {
            QSettings verReg(rootPath + QStringLiteral("\\") + ver, QSettings::NativeFormat);
            for (const QString &prod : verReg.childGroups()) {
                QSettings prodReg(rootPath + QStringLiteral("\\") + ver + QStringLiteral("\\") + prod, QSettings::NativeFormat);
                QString loc = prodReg.value(QStringLiteral("AcadLocation")).toString().trimmed();
                if (loc.isEmpty()) loc = prodReg.value(QStringLiteral("Location")).toString().trimmed();
                if (!loc.isEmpty()) {
                    const QString candidate = QDir(loc).filePath(QStringLiteral("accoreconsole.exe"));
                    if (QFileInfo::exists(candidate)) {
                        regMatches.append(FoundAcad{ver, QDir::toNativeSeparators(candidate)});
                    }
                }
            }
        }
    }
    if (!regMatches.isEmpty()) {
        std::sort(regMatches.begin(), regMatches.end(), [](const FoundAcad &a, const FoundAcad &b) {
            return a.verKey.compare(b.verKey, Qt::CaseInsensitive) > 0; // newest R25..R19 first
        });
        return regMatches.first().exePath;
    }
#endif

    const QString inPath = QStandardPaths::findExecutable(QStringLiteral("accoreconsole.exe"));
    if (!inPath.isEmpty()) {
        return QDir::toNativeSeparators(inPath);
    }

    const QDir autodeskDir(QStringLiteral("C:/Program Files/Autodesk"));
    if (autodeskDir.exists()) {
        const QStringList dirs = autodeskDir.entryList(QStringList{QStringLiteral("AutoCAD*")},
                                                       QDir::Dirs, QDir::Name | QDir::Reversed);
        for (const QString &d : dirs) {
            const QString candidate = autodeskDir.filePath(d + QStringLiteral("/accoreconsole.exe"));
            if (QFileInfo::exists(candidate)) {
                return QDir::toNativeSeparators(candidate);
            }
        }
    }
    return {};
}

QJsonObject AiDwgEngine::capabilities()
{
    const QString core = findDwgCoreExe();
    const QString acad = findAcCoreConsole();
    return QJsonObject{
        {"primary_engine", !core.isEmpty() ? QStringLiteral("AiDwgCore (встроенное автономное CAD/BIM-ядро)") : QStringLiteral("AutoCAD Core Console")},
        {"dwg_core_available", !core.isEmpty()},
        {"dwg_core_path", core},
        {"dwg_core_server_mode", !core.isEmpty()},
        {"standalone_drawing_builder", !core.isEmpty()},
        {"standalone_vector_pdf_svg", !core.isEmpty()},
        {"autocad_console_available", !acad.isEmpty()},
        {"autocad_console_role", QStringLiteral("optional_proxy_fallback_only")},
        {"autocad_console_path", acad}
    };
}

void AiDwgEngine::shutdownServer()
{
    AiDwgPersistentDaemon::instance().shutdown();
}

QJsonObject AiDwgEngine::runDwgBatch(const QJsonArray &steps, bool stopOnError, int timeoutMs)
{
    if (steps.isEmpty()) {
        return makeError(QStringLiteral("Передайте непустой массив steps для пакетного выполнения."));
    }
    return runDwgCore(QJsonObject{
        {"op", QStringLiteral("batch")},
        {"stop_on_error", stopOnError},
        {"steps", steps}
    }, timeoutMs);
}

static thread_local QJsonObject tBoundaryArgs;

AiDwgBoundaryScope::AiDwgBoundaryScope(const QJsonObject &args)
    : mPrevious(tBoundaryArgs)
{
    // A nested call without limits of its own stays inside the outer ones.
    QJsonObject own;
    forwardBoundaryArgsToDwgCore(args, own);
    if (!own.isEmpty()) tBoundaryArgs = own;
}

AiDwgBoundaryScope::~AiDwgBoundaryScope()
{
    tBoundaryArgs = mPrevious;
}

QJsonObject AiDwgEngine::runDwgCore(const QJsonObject &givenRequest, int timeoutMs)
{
    QJsonObject request = givenRequest;
    for (auto it = tBoundaryArgs.constBegin(); it != tBoundaryArgs.constEnd(); ++it) {
        if (!request.contains(it.key())) request.insert(it.key(), it.value());
    }
    const QString exe = findDwgCoreExe();
    if (exe.isEmpty()) {
        return makeError(QStringLiteral("Автономный модуль AiDwgCore.exe не найден рядом с AiLib.dll."));
    }

    // Fast path: persistent JSON-Lines --server daemon (warm JIT + LRU DocumentSessionCache)
    if (qEnvironmentVariableIntValue("VPROJECT_AI_DWG_DISABLE_SERVER") == 0) {
        QJsonObject daemonResp;
        bool wasCancelled = false;
        bool timedOut = false;
        if (AiDwgPersistentDaemon::instance().call(exe, request, timeoutMs, daemonResp, wasCancelled, timedOut)) {
            return daemonResp;
        }
        if (wasCancelled) {
            return makeError(QStringLiteral("Операция AiDwgCore остановлена пользователем."));
        }
        if (timedOut) {
            const QString derr = AiDwgPersistentDaemon::instance().lastStderr();
            return makeError(QStringLiteral("Превышено время ожидания AiDwgCore (%1 с).%2")
                .arg(timeoutMs / 1000)
                .arg(derr.isEmpty() ? QString() : QStringLiteral(" Диагностика: ") + derr.left(300)));
        }
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
    const QString reqPath = tempDir + QStringLiteral("dwgcore_req_%1.json").arg(uid);
    const QString resPath = tempDir + QStringLiteral("dwgcore_res_%1.json").arg(uid);

    {
        QFile f(reqPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return makeError(QStringLiteral("Не удалось записать файл запроса для AiDwgCore."));
        }
        f.write(QJsonDocument(request).toJson(QJsonDocument::Compact));
        f.close();
    }

    QProcess proc;
    proc.start(exe, QStringList{
        QStringLiteral("--req"), QDir::toNativeSeparators(reqPath),
        QStringLiteral("--res"), QDir::toNativeSeparators(resPath)
    });
    const auto waitRes = AiToolCancellation::waitForProcess(proc, timeoutMs);
    if (waitRes != AiProcWaitResult::Finished) {
        QFile::remove(reqPath);
        QFile::remove(resPath);
        if (waitRes == AiProcWaitResult::Cancelled) {
            return makeError(QStringLiteral("Операция AiDwgCore остановлена пользователем."));
        }
        return makeError(QStringLiteral("Превышено время ожидания AiDwgCore (%1 с).").arg(timeoutMs / 1000));
    }

    QByteArray outBytes;
    if (QFileInfo::exists(resPath)) {
        QFile rf(resPath);
        if (rf.open(QIODevice::ReadOnly)) {
            outBytes = rf.readAll();
            rf.close();
        }
    }
    const QString stdErr = QString::fromUtf8(proc.readAllStandardError()).trimmed();
    QFile::remove(reqPath);
    QFile::remove(resPath);

    if (outBytes.isEmpty()) {
        return makeError(QStringLiteral("Модуль чертежей аварийно завершился (код %1): файл повреждён или слишком сложен. "
                                        "Проверьте чертёж в CAD-программе. Диагностика: %2")
                             .arg(proc.exitCode())
                             .arg(stdErr.isEmpty() ? QStringLiteral("нет вывода") : stdErr.left(300)));
    }

    QJsonParseError perr;
    const QJsonDocument doc = QJsonDocument::fromJson(outBytes, &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        return makeError(QStringLiteral("Некорректный JSON от AiDwgCore: %1").arg(perr.errorString()));
    }
    return doc.object();
}

QJsonObject AiDwgEngine::mergePdfLossless(const QJsonObject &args)
{
    return AiPdfMerger::merge(args);
}

QString AiDwgEngine::lispEscape(const QString &s)
{
    QString out;
    out.reserve(s.size() + 8);
    for (const QChar ch : s) {
        if (ch == '\\') out += QStringLiteral("\\\\");
        else if (ch == '"') out += QStringLiteral("\\\"");
        else if (ch == '\r') continue;
        else if (ch == '\n') out += QStringLiteral("\\n");
        else out += ch;
    }
    return out;
}

bool AiDwgEngine::runAcCoreScript(const QString &acExe,
                                  const QString &inputDwg,
                                  const QString &lispCode,
                                  const QString &saveAsPath,
                                  int timeoutMs,
                                  QString *logOut,
                                  QString *errOut,
                                  bool allowOverwrite,
                                  const QString &supportDir)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
    const QString lspPath = tempDir + QStringLiteral("ac_patch_%1.lsp").arg(uid);
    const QString scrPath = tempDir + QStringLiteral("ac_patch_%1.scr").arg(uid);
    // Always save to an isolated temp output first so saveAsPath == inputDwg can NEVER delete the source
    // before AutoCAD opens it, and failed runs never leave a truncated target file.
    const QString stagedOutPath = !saveAsPath.isEmpty()
        ? (tempDir + QStringLiteral("ac_out_%1.dwg").arg(uid))
        : QString();

    QString effectiveLisp = lispCode;
    QString effectiveInputDwg = inputDwg;
    QString stagedInputCopy;
    const bool hasSupportDir = !supportDir.isEmpty() && QDir(supportDir).exists();
    if (hasSupportDir) {
        const QString supNative = QDir::toNativeSeparators(QDir(supportDir).absolutePath());
        const QString supEsc = lispEscape(supNative);
        effectiveLisp = QStringLiteral(
            "(vl-load-com)\n"
            "(vl-catch-all-apply '(lambda ( / prefs files sp ps )\n"
            "  (setq prefs (vla-get-Preferences (vlax-get-acad-object)))\n"
            "  (setq files (vla-get-Files prefs))\n"
            "  (setq sp (vla-get-SupportPath files))\n"
            "  (if (not (vl-string-search \"%1\" sp)) (vla-put-SupportPath files (strcat \"%1;\" sp)))\n"
            "  (setq ps (vla-get-PrinterStyleSheetPath files))\n"
            "  (if (not (vl-string-search \"%1\" ps)) (vla-put-PrinterStyleSheetPath files (strcat \"%1;\" ps)))\n"
            "  (setq pc (vla-get-PrinterConfigPath files))\n"
            "  (if (not (vl-string-search \"%1\" pc)) (vla-put-PrinterConfigPath files (strcat \"%1;\" pc)))\n"
            "))\n").arg(supEsc) + lispCode;
        if (!inputDwg.isEmpty() && QFileInfo::exists(inputDwg)) {
            const QString candCopy = QDir(supportDir).filePath(
                QStringLiteral("_vp_run_%1_%2").arg(uid, QFileInfo(inputDwg).fileName()));
            if (QFile::copy(inputDwg, candCopy)) {
                stagedInputCopy = candCopy;
                effectiveInputDwg = candCopy;
            }
        }
    }

    {
        QFile lf(lspPath);
        if (!lf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            if (!stagedInputCopy.isEmpty()) QFile::remove(stagedInputCopy);
            if (errOut) *errOut = QStringLiteral("Не удалось создать временный AutoLISP-файл.");
            return false;
        }
        // Write UTF-8 with BOM so AutoCAD 2021+ (LISPSYS=1/2) reliably decodes Cyrillic strings
        lf.write("\xEF\xBB\xBF", 3);
        lf.write(effectiveLisp.toUtf8());
        lf.write("\n(princ)\n");
        lf.close();
    }

    auto sanitizeScrPath = [](const QString &p) -> QString {
        QString s = QFileInfo(p).absoluteFilePath();
        s.replace('\\', '/');
        s.remove('"');
        s.remove('\r');
        s.remove('\n');
        return s;
    };

    const QString lspForAcad = sanitizeScrPath(lspPath);
    // Detect AutoCAD major version from install path (2013..2017 use 2013 format; 2018+ use 2018 format)
    QString saveVer = QStringLiteral("2018");
    static const QRegularExpression yrRe(QStringLiteral(R"(AutoCAD\s*(20\d\d))"), QRegularExpression::CaseInsensitiveOption);
    const auto yrMatch = yrRe.match(acExe);
    if (yrMatch.hasMatch() && yrMatch.captured(1).toInt() < 2018) {
        saveVer = QStringLiteral("2013");
    }

    QString scrText = QStringLiteral("FILEDIA 0\nCMDDIA 0\n(load \"%1\")\n").arg(lspForAcad);
    if (!stagedOutPath.isEmpty()) {
        QFile::remove(stagedOutPath);
        const QString saveForAcad = sanitizeScrPath(stagedOutPath);
        scrText += QStringLiteral("_SAVEAS %1 \"%2\"\n").arg(saveVer, saveForAcad);
    }
    scrText += QStringLiteral("_QUIT _Y\n");

    {
        QFile sf(scrPath);
        if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QFile::remove(lspPath);
            if (errOut) *errOut = QStringLiteral("Не удалось создать временный SCR-файл.");
            return false;
        }
        const QByteArray scrUtf8 = scrText.toUtf8();
        bool hasNonAscii = false;
        for (unsigned char ch : scrUtf8) {
            if (ch >= 0x80) { hasNonAscii = true; break; }
        }
        if (hasNonAscii) {
            sf.write("\xEF\xBB\xBF", 3);
        }
        sf.write(scrUtf8);
        sf.close();
    }

    QStringList procArgs;
    if (!effectiveInputDwg.isEmpty()) {
        procArgs << QStringLiteral("/i") << QDir::toNativeSeparators(effectiveInputDwg);
    }
    procArgs << QStringLiteral("/s") << QDir::toNativeSeparators(scrPath);
    // Only pass /l ru-RU if the Russian language pack exists alongside accoreconsole.exe (avoids failing on EN AutoCAD)
    const QDir acDir = QFileInfo(acExe).absoluteDir();
    if (acDir.exists(QStringLiteral("ru-RU"))) {
        procArgs << QStringLiteral("/l") << QStringLiteral("ru-RU");
    }

    QProcess proc;
    if (hasSupportDir) {
        const QString supNative = QDir::toNativeSeparators(QDir(supportDir).absolutePath());
        proc.setWorkingDirectory(supNative);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        const QString prevAcad = env.value(QStringLiteral("ACAD"));
        env.insert(QStringLiteral("ACAD"),
                   prevAcad.isEmpty() ? supNative : (supNative + QLatin1Char(';') + prevAcad));
        proc.setProcessEnvironment(env);
    } else if (!inputDwg.isEmpty()) {
        const QString srcDir = QFileInfo(inputDwg).absolutePath();
        if (!srcDir.isEmpty() && QDir(srcDir).exists()) {
            proc.setWorkingDirectory(srcDir);
        }
    }
    proc.start(acExe, procArgs);
    AiStreamingProcessOptions sOpts;
    sOpts.timeoutMs = timeoutMs;
    sOpts.idlePromptTimeoutMs = qMin(20000, qMax(5000, timeoutMs / 2));
    sOpts.closeStdinImmediately = true;
    sOpts.autoDecodeConsoleText = true;
    sOpts.progressPrefix = QStringLiteral("AutoCAD Core Console");
    const AiStreamingProcessResult sRes = AiToolCancellation::runStreamingProcess(proc, sOpts);
    const auto waitRes = sRes.waitResult;
    if (!stagedInputCopy.isEmpty()) QFile::remove(stagedInputCopy);
    if (waitRes != AiProcWaitResult::Finished) {
        QFile::remove(lspPath);
        QFile::remove(scrPath);
        if (!stagedOutPath.isEmpty()) QFile::remove(stagedOutPath);
        if (errOut) {
            if (waitRes == AiProcWaitResult::Cancelled) {
                *errOut = QStringLiteral("Операция AutoCAD Core Console остановлена пользователем.");
            } else if (sRes.promptStalled) {
                *errOut = QStringLiteral("AutoCAD Core Console завис в ожидании ввода: «%1».").arg(sRes.lastPromptLine);
            } else {
                *errOut = QStringLiteral("Превышено время ожидания AutoCAD Core Console (%1 с).").arg(timeoutMs / 1000);
            }
        }
        return false;
    }

    const QString out = sRes.stdoutText.right(4000);
    const QString err = sRes.stderrText.right(2000);
    if (logOut) *logOut = out;

    QFile::remove(lspPath);
    QFile::remove(scrPath);

    if (!stagedOutPath.isEmpty()) {
        if (!QFileInfo::exists(stagedOutPath)) {
            if (errOut) {
                *errOut = QStringLiteral("AutoCAD Core Console не создал выходной файл (exit=%1): %2 %3")
                              .arg(proc.exitCode()).arg(out.right(600), err.right(400));
            }
            return false;
        }
        QDir().mkpath(QFileInfo(saveAsPath).absolutePath());
        if (allowOverwrite) {
            QFile::remove(saveAsPath);
            if (!QFile::rename(stagedOutPath, saveAsPath)) {
                const bool copied = QFile::copy(stagedOutPath, saveAsPath);
                QFile::remove(stagedOutPath);
                if (!copied) {
                    if (errOut) *errOut = QStringLiteral("Не удалось перенести выходной файл AutoCAD в %1.").arg(saveAsPath);
                    return false;
                }
            }
        } else {
            bool alreadyExists = false;
            QString moveErr;
            if (!moveFileNoOverwriteAtomic(stagedOutPath, saveAsPath, alreadyExists, moveErr)) {
                Q_UNUSED(alreadyExists);
                QFile::remove(stagedOutPath);
                if (errOut) *errOut = moveErr;
                return false;
            }
        }
    }
    return true;
}

QString AiDwgEngine::encodeFileToJpegDataUrl(const QString &imagePath, int maxDimPx, int quality)
{
    QImage img(imagePath);
    if (img.isNull()) return {};
    img = compositeWhite(img);
    if (img.width() > maxDimPx || img.height() > maxDimPx) {
        img = img.scaled(maxDimPx, maxDimPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QByteArray bytes;
    QBuffer buf(&bytes);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "JPEG", quality) || bytes.isEmpty()) return {};
    return QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(bytes.toBase64());
}

QJsonObject AiDwgEngine::applyOptionalUpload(const QString &outPath, int srcPlotId, const QJsonObject &args)
{
    QJsonObject extra;
    if (AiPrivacyShield::isLocalPilotProfile() || args.value(QStringLiteral("_no_db_upload")).toBool(false)) {
        return extra;
    }
    if (args.value("save_as_new_version").toBool(false) && srcPlotId > 0) {
        const bool createNewDocVer = args.value("create_new_version").toBool(true);
        if (createNewDocVer) {
            const QString comment = !args.value("version_comment").toString().trimmed().isEmpty()
                ? args.value("version_comment").toString().trimmed()
                : args.value("comment").toString().trimmed();
            const QJsonObject up = AiCadOfficeEngine::createDocumentNewVersion(
                srcPlotId,
                outPath,
                args.value("version_int").toString().trimmed(),
                args.value("version_ext").toString().trimmed(),
                comment);
            for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
                extra.insert(it.key(), it.value());
            }
        } else {
            QString updErr;
            const bool ok = AiHostRegistry::host()->updateCurrentDocumentFile(srcPlotId, outPath, &updErr);
            extra.insert("uploaded", ok);
            if (!ok && !updErr.isEmpty()) {
                extra.insert("upload_error", updErr);
            } else if (ok) {
                extra.insert("mode", QStringLiteral("update_current_version_file"));
                extra.insert("updated_plot_id", srcPlotId);
            }
        }
    } else if (args.value("target_project_id").toInt(0) > 0) {
        QJsonObject upArgs = args;
        upArgs.insert("project_id", args.value("target_project_id").toInt());
        const QJsonObject up = AiCadOfficeEngine::uploadAndApplyMetadata(outPath, upArgs);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
            extra.insert(it.key(), it.value());
        }
    }
    return extra;
}

QJsonObject AiDwgEngine::inspectDwg(const QJsonObject &args)
{
    const QString rawPath = args.value(QStringLiteral("file_path")).toString().trimmed();
    const QString rawExt = QFileInfo(rawPath).suffix().toLower();
    if (rawExt == QLatin1String("lin") || rawExt == QLatin1String("pat") ||
        args.value(QStringLiteral("mode")).toString().trimmed().toLower() == QLatin1String("pattern")) {
        return inspectCadPattern(args);
    }
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    if (args.value(QStringLiteral("mode")).toString().trimmed().toLower() == QStringLiteral("block_catalog") ||
        args.value(QStringLiteral("mode")).toString().trimmed().toLower() == QStringLiteral("extract_block_catalog")) {
        if (cleanup) QFile::remove(srcPath);
        return extractDwgBlockCatalog(args);
    }

    QJsonObject req{
        {"op", QStringLiteral("inspect")},
        {"file_path", QDir::toNativeSeparators(srcPath)},
        {"layout", args.value("layout").toString()},
        {"layer", args.value("layer").toString()},
        {"query", args.value("query").toString()},
        {"max_texts", args.value("max_texts").toInt(250)},
        {"max_blocks", args.value("max_blocks").toInt(200)},
        {"include_quantities", args.value("include_quantities").toBool(true)}
    };
    if (args.contains(QStringLiteral("view"))) req.insert(QStringLiteral("view"), args.value(QStringLiteral("view")));
    if (args.contains(QStringLiteral("space"))) req.insert(QStringLiteral("space"), args.value(QStringLiteral("space")));
    if (args.contains(QStringLiteral("include_xref_inserts"))) req.insert(QStringLiteral("include_xref_inserts"), args.value(QStringLiteral("include_xref_inserts")));
    if (args.contains(QStringLiteral("include_xref_layers"))) req.insert(QStringLiteral("include_xref_layers"), args.value(QStringLiteral("include_xref_layers")));
    if (args.contains(QStringLiteral("offset"))) req.insert(QStringLiteral("offset"), args.value(QStringLiteral("offset")));
    if (args.contains(QStringLiteral("page_size"))) req.insert(QStringLiteral("page_size"), args.value(QStringLiteral("page_size")));
    if (args.contains(QStringLiteral("max_inserts"))) req.insert(QStringLiteral("max_inserts"), args.value(QStringLiteral("max_inserts")));
    if (args.contains(QStringLiteral("max_scan_inserts"))) req.insert(QStringLiteral("max_scan_inserts"), args.value(QStringLiteral("max_scan_inserts")));
    if (args.contains(QStringLiteral("xref_map"))) req.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
    if (args.contains(QStringLiteral("xref_search_dirs"))) req.insert(QStringLiteral("xref_search_dirs"), args.value(QStringLiteral("xref_search_dirs")));
    if (args.contains(QStringLiteral("resolve_xrefs"))) req.insert(QStringLiteral("resolve_xrefs"), args.value(QStringLiteral("resolve_xrefs")));
    forwardBoundaryArgsToDwgCore(args, req);

    QJsonObject resp = runDwgCore(req, 60000);
    QJsonObject catalogExtra;
    if (resp.value("ok").toBool() && args.value(QStringLiteral("include_block_catalog")).toBool(false)) {
        const QJsonObject catResp = runDwgCore(QJsonObject{
            {QStringLiteral("op"), QStringLiteral("extract_block_catalog")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath)},
            {QStringLiteral("query"), args.value(QStringLiteral("query")).toString()},
            {QStringLiteral("max_blocks"), args.value(QStringLiteral("max_blocks")).toInt(150)}
        }, 45000);
        if (catResp.value(QStringLiteral("ok")).toBool()) {
            catalogExtra = catResp.value(QStringLiteral("result")).toObject();
        }
    }
    if (cleanup) QFile::remove(srcPath);

    if (!resp.value("ok").toBool()) {
        // Fallback to accoreconsole if AiDwgCore is missing and AutoCAD is installed
        if (findDwgCoreExe().isEmpty() && !findAcCoreConsole().isEmpty()) {
            return AiCadOfficeEngine::extractDwgSpecData(args);
        }
        return resp;
    }

    QJsonObject resObj = resp.value("result").toObject();
    if (!catalogExtra.isEmpty()) {
        resObj.insert(QStringLiteral("block_catalog"), catalogExtra.value(QStringLiteral("blocks")));
        resObj.insert(QStringLiteral("block_catalog_total"), catalogExtra.value(QStringLiteral("blocks_count")));
    }
    resObj.insert("plot_id", plotId);
    resObj.insert("title", title);
    resObj.insert("format", ext);
    resObj.insert("autocad_console_available", !findAcCoreConsole().isEmpty());
    if (plotId > 0 && !args.contains("_orig_plot_id")) {
        AiHostDocumentInfo docInfo;
        if (AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) {
            resObj.insert("vproject_code", docInfo.code);
            resObj.insert("vproject_sheet", docInfo.sheet);
            resObj.insert("vproject_stage", docInfo.stage);
            resObj.insert("vproject_section", docInfo.section);
        }
    }
    return makeOk(resObj);
}

QJsonObject AiDwgEngine::extractAllBlockInserts(const QJsonObject &args)
{
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Извлечение вставок блоков DWG остановлено пользователем."));
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    const int pageSize = qBound(1, args.value(QStringLiteral("page_size")).toInt(1000), 5000);
    const int maxTotalInserts = qBound(1, args.value(QStringLiteral("max_total_inserts")).toInt(50000), 200000);
    int offset = 0;
    int pagesFetched = 0;
    bool hasMore = false;
    bool memoryCapHit = false;
    QJsonObject firstPage;
    QJsonArray allInserts;

    for (;;) {
        if (AiToolCancellation::isCancelled()) {
            if (cleanup) QFile::remove(srcPath);
            return makeError(QStringLiteral("Извлечение вставок блоков DWG остановлено пользователем."));
        }

        QJsonObject req{
            {QStringLiteral("op"), QStringLiteral("inspect_block_inserts")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath)},
            {QStringLiteral("view"), QStringLiteral("full")},
            {QStringLiteral("layout"), args.value(QStringLiteral("layout")).toString()},
            {QStringLiteral("layer"), args.value(QStringLiteral("layer")).toString()},
            {QStringLiteral("query"), args.value(QStringLiteral("query")).toString()},
            {QStringLiteral("space"), args.value(QStringLiteral("space")).toString(QStringLiteral("all"))},
            {QStringLiteral("include_xref_inserts"), args.value(QStringLiteral("include_xref_inserts")).toBool(true)},
            {QStringLiteral("offset"), offset},
            {QStringLiteral("page_size"), pageSize},
            {QStringLiteral("max_blocks"), args.value(QStringLiteral("max_blocks")).toInt(2000)}
        };
        if (args.contains(QStringLiteral("max_scan_inserts"))) {
            req.insert(QStringLiteral("max_scan_inserts"), args.value(QStringLiteral("max_scan_inserts")));
        }
        if (args.contains(QStringLiteral("xref_map"))) {
            req.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
        }
        if (args.contains(QStringLiteral("resolve_xrefs"))) {
            req.insert(QStringLiteral("resolve_xrefs"), args.value(QStringLiteral("resolve_xrefs")));
        }
        forwardBoundaryArgsToDwgCore(args, req);

        const QJsonObject resp = runDwgCore(req, 60000);
        if (!resp.value(QStringLiteral("ok")).toBool()) {
            if (cleanup) QFile::remove(srcPath);
            return resp;
        }

        const QJsonObject page = resp.value(QStringLiteral("result")).toObject();
        if (pagesFetched == 0) {
            firstPage = page;
        }
        ++pagesFetched;

        const QJsonArray pageInserts = page.value(QStringLiteral("block_inserts")).toArray();
        for (const QJsonValue &v : pageInserts) {
            if (allInserts.size() >= maxTotalInserts) {
                memoryCapHit = true;
                break;
            }
            allInserts.append(v);
        }

        const QJsonObject pag = page.value(QStringLiteral("pagination")).toObject();
        hasMore = pag.value(QStringLiteral("has_more")).toBool(false);
        const int nextOffset = pag.value(QStringLiteral("next_offset")).toInt(offset + pageInserts.size());
        if (memoryCapHit || !hasMore || pageInserts.isEmpty() || nextOffset <= offset) {
            break;
        }
        offset = nextOffset;
    }

    if (cleanup) QFile::remove(srcPath);

    QJsonObject merged = firstPage;
    merged.insert(QStringLiteral("plot_id"), plotId);
    merged.insert(QStringLiteral("title"), title);
    merged.insert(QStringLiteral("format"), ext);
    merged.insert(QStringLiteral("block_inserts"), allInserts);
    merged.insert(QStringLiteral("pages_fetched"), pagesFetched);

    const bool blocksTrunc = merged.value(QStringLiteral("blocks_truncated")).toBool(false);
    const bool scanHit = merged.value(QStringLiteral("scan_limit_hit")).toBool(false);
    const bool xrefsRes = merged.value(QStringLiteral("xrefs_resolved")).toBool(true);
    const bool insertsTrunc = memoryCapHit || scanHit || (hasMore && memoryCapHit);
    merged.insert(QStringLiteral("inserts_truncated"), insertsTrunc);

    QJsonObject pag = merged.value(QStringLiteral("pagination")).toObject();
    pag.insert(QStringLiteral("offset"), 0);
    pag.insert(QStringLiteral("page_size"), pageSize);
    pag.insert(QStringLiteral("returned_inserts"), allInserts.size());
    pag.insert(QStringLiteral("has_more"), memoryCapHit);
    pag.insert(QStringLiteral("next_offset"), allInserts.size());
    merged.insert(QStringLiteral("pagination"), pag);

    QJsonObject comp = merged.value(QStringLiteral("completeness")).toObject();
    comp.insert(QStringLiteral("blocks_complete"), !blocksTrunc && !scanHit);
    comp.insert(QStringLiteral("inserts_complete"), !insertsTrunc && !scanHit);
    comp.insert(QStringLiteral("complete"), !blocksTrunc && !insertsTrunc && xrefsRes && !scanHit);
    QJsonArray reasons = comp.value(QStringLiteral("reasons")).toArray();
    QJsonArray cleanReasons;
    for (const QJsonValue &rv : reasons) {
        const QString s = rv.toString();
        if (!insertsTrunc && s.contains(QStringLiteral("block_inserts[] paginated"))) {
            continue;
        }
        cleanReasons.append(rv);
    }
    if (memoryCapHit) {
        cleanReasons.append(QStringLiteral("Merged block_inserts[] reached max_total_inserts=%1.").arg(maxTotalInserts));
    }
    comp.insert(QStringLiteral("reasons"), cleanReasons);
    merged.insert(QStringLiteral("completeness"), comp);
    return makeOk(merged);
}

namespace {

bool isAutoZoomGeometricIssueKind(const QString &kind)
{
    static const QSet<QString> kKinds{
        QStringLiteral("text_overlap"),
        QStringLiteral("geometry_text_crossing"),
        QStringLiteral("paper_space_collision"),
        QStringLiteral("overlapping_dimensions"),
        QStringLiteral("interior_dimension_chain"),
        QStringLiteral("unclosed_hatch"),
        QStringLiteral("clearance_arc_conflict"),
        QStringLiteral("dangling_endpoints"),
        QStringLiteral("duplicate_overlapping_lines"),
        QStringLiteral("orphan_room_tag"),
        QStringLiteral("table_overflow")
    };
    return kKinds.contains(kind.trimmed().toLower());
}

int autoZoomSeverityRank(const QString &severity)
{
    const QString s = severity.trimmed().toLower();
    if (s == QLatin1String("critical")) return 0;
    if (s == QLatin1String("high") || s == QLatin1String("error")) return 1;
    if (s == QLatin1String("medium") || s == QLatin1String("warning")) return 2;
    return 3;
}

} // namespace

void AiDwgEngine::appendAutoZoomIssueCrops(const QString &dwgPath,
                                           const QJsonObject &args,
                                           const QJsonArray &topIssues,
                                           const QString &outputDir,
                                           const QString &filePrefix,
                                           QJsonArray &visionImages,
                                           QJsonArray &autoZoomMetaOut)
{
    if (args.contains(QStringLiteral("auto_zoom_issues")) &&
        !args.value(QStringLiteral("auto_zoom_issues")).toBool(true)) {
        return;
    }
    if (dwgPath.isEmpty() || !QFileInfo::exists(dwgPath) || topIssues.isEmpty()) {
        return;
    }

    struct Candidate {
        int rank = 3;
        int origIdx = 0;
        QString kind;
        QString severity;
        QString layout;
        QString space;
        QString summary;
        QJsonArray handles;
        double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    };

    QVector<Candidate> candidates;
    for (int i = 0; i < topIssues.size(); ++i) {
        const QJsonObject iss = topIssues.at(i).toObject();
        const QString kind = iss.value(QStringLiteral("kind")).toString().trimmed();
        if (!isAutoZoomGeometricIssueKind(kind)) continue;

        const QJsonArray bb = iss.value(QStringLiteral("bbox")).toArray();
        if (bb.size() < 4) continue;
        const double x1 = bb.at(0).toDouble(std::numeric_limits<double>::quiet_NaN());
        const double y1 = bb.at(1).toDouble(std::numeric_limits<double>::quiet_NaN());
        const double x2 = bb.at(2).toDouble(std::numeric_limits<double>::quiet_NaN());
        const double y2 = bb.at(3).toDouble(std::numeric_limits<double>::quiet_NaN());
        if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) || !std::isfinite(y2)) {
            continue;
        }

        Candidate c;
        c.severity = iss.value(QStringLiteral("severity")).toString(QStringLiteral("medium"));
        c.rank = autoZoomSeverityRank(c.severity);
        c.origIdx = i;
        c.kind = kind;
        c.layout = iss.value(QStringLiteral("layout")).toString().trimmed();
        if (c.layout.isEmpty()) c.layout = QStringLiteral("Model");
        c.space = iss.value(QStringLiteral("space")).toString().trimmed().toLower();
        if (c.space.isEmpty()) {
            c.space = (c.layout.compare(QStringLiteral("Model"), Qt::CaseInsensitive) == 0)
                ? QStringLiteral("model")
                : QStringLiteral("paper");
        }
        c.summary = iss.value(QStringLiteral("summary")).toString().trimmed();
        c.handles = iss.value(QStringLiteral("handles")).toArray();
        c.minX = qMin(x1, x2);
        c.minY = qMin(y1, y2);
        c.maxX = qMax(x1, x2);
        c.maxY = qMax(y1, y2);
        candidates.push_back(c);
    }

    if (candidates.isEmpty()) {
        return;
    }

    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
        if (a.rank != b.rank) return a.rank < b.rank;
        return a.origIdx < b.origIdx;
    });

    QDir().mkpath(outputDir);
    const int cropMaxPx = qBound(1000, args.value(QStringLiteral("auto_zoom_max_px")).toInt(1200), 1200);
    const int maxCrops = qBound(1, args.value(QStringLiteral("auto_zoom_max_crops")).toInt(2), 2);

    struct SelectedZone {
        QString layout;
        double minX, minY, maxX, maxY;
    };
    QVector<SelectedZone> selectedZones;

    int renderedCount = 0;
    for (const Candidate &c : candidates) {
        if (renderedCount >= maxCrops || AiToolCancellation::isCancelled()) break;

        const double bw = c.maxX - c.minX;
        const double bh = c.maxY - c.minY;
        const double span = qMax(bw, bh);
        const bool isPaper = (c.space == QLatin1String("paper"));
        double pad = 0.0;
        if (span > 1e-6) {
            const double floorPad = isPaper ? 10.0 : (span < 10.0 ? 0.5 : 80.0);
            pad = qMax(span * 0.65, floorPad);
        } else {
            pad = isPaper ? 20.0 : 200.0;
        }

        double zMinX = c.minX - pad;
        double zMaxX = c.maxX + pad;
        double zMinY = c.minY - pad;
        double zMaxY = c.maxY + pad;

        // Keep readable crop aspect ratio so wide text collisions still show surrounding geometry
        const double zw = zMaxX - zMinX;
        const double zh = zMaxY - zMinY;
        if (zw > zh * 2.2) {
            const double extra = (zw * 0.5 - zh) * 0.5;
            zMinY -= extra;
            zMaxY += extra;
        } else if (zh > zw * 2.2) {
            const double extra = (zh * 0.5 - zw) * 0.5;
            zMinX -= extra;
            zMaxX += extra;
        }

        const double cx = (c.minX + c.maxX) * 0.5;
        const double cy = (c.minY + c.maxY) * 0.5;
        bool overlapsSelected = false;
        for (const SelectedZone &sz : selectedZones) {
            if (sz.layout.compare(c.layout, Qt::CaseInsensitive) != 0) continue;
            if (cx >= sz.minX && cx <= sz.maxX && cy >= sz.minY && cy <= sz.maxY) {
                overlapsSelected = true;
                break;
            }
        }
        if (overlapsSelected) continue;

        const QString cropPng = QDir(outputDir).filePath(
            QStringLiteral("%1_issue_zoom_%2.png").arg(filePrefix).arg(renderedCount + 1));
        QJsonObject zReq{
            {QStringLiteral("op"), QStringLiteral("render_region")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(dwgPath)},
            {QStringLiteral("layout"), c.layout},
            {QStringLiteral("output_path"), QDir::toNativeSeparators(cropPng)},
            {QStringLiteral("bbox"), QJsonArray{zMinX, zMinY, zMaxX, zMaxY}},
            {QStringLiteral("show_grid"), true},
            {QStringLiteral("show_handles"), true},
            {QStringLiteral("max_px"), cropMaxPx}
        };
        if (!c.handles.isEmpty()) {
            zReq.insert(QStringLiteral("highlight_handles"), c.handles);
        }
        if (args.contains(QStringLiteral("xref_map"))) zReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
        if (args.contains(QStringLiteral("xref_fade"))) zReq.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
        if (args.contains(QStringLiteral("plot_style"))) zReq.insert(QStringLiteral("plot_style"), args.value(QStringLiteral("plot_style")));
        if (args.contains(QStringLiteral("plot_style_path"))) {
            zReq.insert(QStringLiteral("plot_style_path"), resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
        }
        forwardBoundaryArgsToDwgCore(args, zReq);

        const QJsonObject zResp = AiDwgEngine::runDwgCore(zReq, 30000);
        if (!zResp.value(QStringLiteral("ok")).toBool()) continue;
        const QJsonObject zRes = zResp.value(QStringLiteral("result")).toObject();
        const QString imgPath = zRes.value(QStringLiteral("image_path")).toString();
        if (imgPath.isEmpty() || !QFileInfo::exists(imgPath)) continue;

        const QString dataUrl = AiDwgEngine::encodeFileToJpegDataUrl(imgPath, cropMaxPx, 88);
        if (dataUrl.isEmpty()) continue;

        selectedZones.push_back(SelectedZone{c.layout, zMinX, zMinY, zMaxX, zMaxY});
        ++renderedCount;

        QStringList handleTags;
        for (const QJsonValue &hv : c.handles) {
            const QString hs = hv.toString().trimmed();
            if (!hs.isEmpty()) handleTags << QStringLiteral("#%1").arg(hs);
        }
        const QString handleSuffix = handleTags.isEmpty()
            ? QString()
            : QStringLiteral(" [%1]").arg(handleTags.join(QStringLiteral(", ")));
        const QString label = QStringLiteral("Авто-лупа проблемы #%1 (%2, %3%4 — сетка + #HANDLE)")
            .arg(renderedCount)
            .arg(c.kind, c.layout, handleSuffix);

        visionImages.append(QJsonObject{
            {QStringLiteral("label"), label},
            {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
            {QStringLiteral("data_url"), dataUrl},
            {QStringLiteral("auto_zoom_issue"), true},
            {QStringLiteral("issue_kind"), c.kind},
            {QStringLiteral("layout"), c.layout},
            {QStringLiteral("handles"), c.handles}
        });

        autoZoomMetaOut.append(QJsonObject{
            {QStringLiteral("kind"), c.kind},
            {QStringLiteral("severity"), c.severity},
            {QStringLiteral("layout"), c.layout},
            {QStringLiteral("space"), c.space},
            {QStringLiteral("handles"), c.handles},
            {QStringLiteral("bbox"), QJsonArray{c.minX, c.minY, c.maxX, c.maxY}},
            {QStringLiteral("zoom_bbox"), QJsonArray{zMinX, zMinY, zMaxX, zMaxY}},
            {QStringLiteral("image_path"), imgPath},
            {QStringLiteral("width"), zRes.value(QStringLiteral("width")).toInt()},
            {QStringLiteral("height"), zRes.value(QStringLiteral("height")).toInt()},
            {QStringLiteral("show_grid"), true},
            {QStringLiteral("show_handles"), true},
            {QStringLiteral("summary"), c.summary}
        });
    }
}

QJsonObject AiDwgEngine::auditDwg(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    QString expectedCode = args.value("expected_code").toString().trimmed();
    QString expectedSheet = args.value("expected_sheet").toString().trimmed();
    QString expectedStage = args.value("expected_stage").toString().trimmed();
    QString expectedName = args.value("expected_name").toString().trimmed();

    if (plotId > 0 && !args.contains("_orig_plot_id")) {
        AiHostDocumentInfo docInfo;
        if (AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) {
            if (expectedCode.isEmpty()) expectedCode = docInfo.code.trimmed();
            if (expectedSheet.isEmpty()) expectedSheet = docInfo.sheet.trimmed();
            if (expectedStage.isEmpty()) expectedStage = docInfo.stage.trimmed();
            if (expectedName.isEmpty()) expectedName = docInfo.name.trimmed();
        }
    }

    const bool deepAudit = args.value("deep").toBool(true);
    QJsonObject req{
        {"op", deepAudit ? QStringLiteral("audit_deep") : QStringLiteral("audit")},
        {"file_path", QDir::toNativeSeparators(srcPath)},
        {"expected_code", expectedCode},
        {"expected_sheet", expectedSheet},
        {"expected_stage", expectedStage},
        {"expected_name", expectedName}
    };
    QString profileErr;
    if (!resolveAndApplyStandardProfile(args, req, &profileErr)) {
        if (cleanup) QFile::remove(srcPath);
        return makeError(profileErr);
    }
    if (args.contains("gap_tolerance")) req.insert("gap_tolerance", args.value("gap_tolerance"));
    if (args.contains("overkill_tolerance")) req.insert("overkill_tolerance", args.value("overkill_tolerance"));
    if (args.contains("min_paper_text_mm")) req.insert("min_paper_text_mm", args.value("min_paper_text_mm"));
    if (args.contains("xref_map")) req.insert("xref_map", args.value("xref_map"));
    if (args.contains("_vproject_xrefs_meta")) req.insert("_vproject_xrefs_meta", args.value("_vproject_xrefs_meta"));
    forwardBoundaryArgsToDwgCore(args, req);

    QJsonObject resp = runDwgCore(req, 60000);
    if (!resp.value("ok").toBool()) {
        if (cleanup) QFile::remove(srcPath);
        return resp;
    }

    QJsonObject resObj = resp.value("result").toObject();
    resObj.insert("plot_id", plotId);
    resObj.insert("title", title);
    resObj.insert("format", ext);
    resObj.insert("autocad_console_available", !findAcCoreConsole().isEmpty());

    const bool renderPreview = args.value(QStringLiteral("also_render_preview")).toBool(
        args.value(QStringLiteral("also_render_png")).toBool(
            args.value(QStringLiteral("render_preview")).toBool(
                args.value(QStringLiteral("auto_zoom_issues")).toBool(false))));
    if (deepAudit && renderPreview && !AiToolCancellation::isCancelled()) {
        const QString auditVisDir = tempDir + QStringLiteral("dwg_audit_vis_%1").arg(uid);
        QDir().mkpath(auditVisDir);

        QJsonArray visionImages;
        QJsonObject renReq{
            {QStringLiteral("op"), QStringLiteral("render")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath)},
            {QStringLiteral("output_dir"), QDir::toNativeSeparators(auditVisDir)},
            {QStringLiteral("max_px"), qBound(1000, args.value(QStringLiteral("max_px")).toInt(1600), 2400)},
            {QStringLiteral("max_layouts"), 4}
        };
        if (args.contains(QStringLiteral("xref_map"))) renReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
        if (args.contains(QStringLiteral("xref_fade"))) renReq.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
        if (args.contains(QStringLiteral("plot_style"))) renReq.insert(QStringLiteral("plot_style"), args.value(QStringLiteral("plot_style")));
        if (args.contains(QStringLiteral("plot_style_path"))) {
            renReq.insert(QStringLiteral("plot_style_path"), resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
        }
        forwardBoundaryArgsToDwgCore(args, renReq);

        const QJsonObject renResp = runDwgCore(renReq, 45000);
        if (renResp.value(QStringLiteral("ok")).toBool()) {
            const QJsonArray renImages = renResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("images")).toArray();
            if (!renImages.isEmpty()) {
                resObj.insert(QStringLiteral("rendered_images"), renImages);
            }
            bool hasPaper = false;
            for (const QJsonValue &iv : renImages) {
                const QString lay = iv.toObject().value(QStringLiteral("layout")).toString().trimmed();
                if (!lay.isEmpty() && lay.compare(QStringLiteral("Model"), Qt::CaseInsensitive) != 0) {
                    hasPaper = true;
                    break;
                }
            }
            for (const QJsonValue &iv : renImages) {
                if (visionImages.size() >= 3) break;
                const QJsonObject im = iv.toObject();
                const QString lay = im.value(QStringLiteral("layout")).toString().trimmed();
                if (hasPaper && lay.compare(QStringLiteral("Model"), Qt::CaseInsensitive) == 0) continue;
                const QString imgPath = im.value(QStringLiteral("image_path")).toString();
                const QString dataUrl = encodeFileToJpegDataUrl(imgPath, 1400, 82);
                if (!dataUrl.isEmpty()) {
                    visionImages.append(QJsonObject{
                        {QStringLiteral("label"), QStringLiteral("Аудит чертежа — лист %1").arg(lay)},
                        {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                        {QStringLiteral("data_url"), dataUrl}
                    });
                }
            }
        }

        const QJsonArray topIssues = resObj.value(QStringLiteral("top_issues")).isArray()
            ? resObj.value(QStringLiteral("top_issues")).toArray()
            : resObj.value(QStringLiteral("quality_report")).toObject().value(QStringLiteral("top_issues")).toArray();
        QJsonArray autoZoomMeta;
        appendAutoZoomIssueCrops(srcPath, args, topIssues, auditVisDir, QStringLiteral("audit"), visionImages, autoZoomMeta);
        if (!autoZoomMeta.isEmpty()) {
            resObj.insert(QStringLiteral("auto_zoom_issues"), autoZoomMeta);
        }
        if (!visionImages.isEmpty()) {
            resObj.insert(QStringLiteral("_vision_images"), visionImages);
        }
    }

    if (cleanup) QFile::remove(srcPath);
    return makeOk(resObj);
}

QJsonObject AiDwgEngine::evaluateDrawingQuality(const QString &dwgPath, const QJsonObject &extraArgs)
{
    const QString cleanPath = dwgPath.trimmed();
    if (cleanPath.isEmpty()) {
        return makeError(QStringLiteral("Не указан путь к файлу DWG для оценки качества (evaluate_drawing_quality)."));
    }
    const QFileInfo fi(cleanPath);
    if (!fi.exists() || !fi.isFile()) {
        return makeError(QStringLiteral("Файл DWG не найден: %1").arg(QDir::toNativeSeparators(cleanPath)));
    }

    QJsonObject req{
        {QStringLiteral("op"), QStringLiteral("evaluate_drawing_quality")},
        {QStringLiteral("file_path"), QDir::toNativeSeparators(fi.absoluteFilePath())}
    };
    QString profileErr;
    if (!resolveAndApplyStandardProfile(extraArgs, req, &profileErr)) {
        return makeError(profileErr);
    }
    forwardBoundaryArgsToDwgCore(extraArgs, req);
    return runDwgCore(req, 60000);
}

QJsonObject AiDwgEngine::extractTwinFromDwg(const QString &dwgPath, const QJsonObject &extraArgs)
{
    const QString cleanPath = dwgPath.trimmed();
    if (cleanPath.isEmpty()) {
        return makeError(QStringLiteral("Не указан путь к файлу DWG для извлечения цифрового двойника (extract_twin_from_dwg)."));
    }
    const QFileInfo fi(cleanPath);
    if (!fi.exists() || !fi.isFile()) {
        return makeError(QStringLiteral("Файл DWG не найден: %1").arg(QDir::toNativeSeparators(cleanPath)));
    }

    QJsonObject req{
        {QStringLiteral("op"), QStringLiteral("extract_twin_from_dwg")},
        {QStringLiteral("file_path"), QDir::toNativeSeparators(fi.absoluteFilePath())}
    };
    for (const char *key : {"units", "scaled_copy_path"}) {
        const QString value = extraArgs.value(QLatin1String(key)).toString();
        if (!value.isEmpty()) req.insert(QLatin1String(key), value);
    }
    forwardBoundaryArgsToDwgCore(extraArgs, req);
    return runDwgCore(req, 60000);
}

QStringList collectEffectiveSupportDirs(const QJsonObject &args,
                                        int plotId,
                                        QJsonArray &companionMetaOut)
{
    QStringList dirs;
    auto addDir = [&](const QString &d) {
        const QString trimmed = d.trimmed();
        if (trimmed.isEmpty() || !QDir(trimmed).exists()) return;
        const QString nat = QDir::toNativeSeparators(QDir(trimmed).absolutePath());
        if (!dirs.contains(nat, Qt::CaseInsensitive)) dirs.append(nat);
    };
    for (const QJsonValue &v : args.value(QStringLiteral("support_dirs")).toArray()) {
        addDir(v.toString());
    }
    companionMetaOut = args.value(QStringLiteral("_vproject_companion_files")).toArray();

    if (dirs.isEmpty() && plotId > 0 &&
        QCoreApplication::instance() &&
        QThread::currentThread() == QCoreApplication::instance()->thread()) {
        QString supDir;
        QJsonArray meta;
        AiHostRegistry::host()->resolveDrawingCompanionFiles(plotId, supDir, meta);
        if (!supDir.isEmpty()) addDir(supDir);
        if (companionMetaOut.isEmpty() && !meta.isEmpty()) companionMetaOut = meta;
    }
    return dirs;
}

QJsonObject AiDwgEngine::renderDwgPreview(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    const QString layoutName = args.value("layout").toString().trimmed();
    const int renderMaxPx = qBound(1000, args.value("max_px").toInt(3200), 3200);
    const int visionMaxPx = qMin(renderMaxPx, 1800);
    const int maxLayouts = qBound(1, args.value("max_layouts").toInt(8), 24);
    const int timeBudgetMs = qMax(0, args.value("time_budget_ms").toInt(0));
    const bool skipVisionBase64 = args.value("skip_vision_base64").toBool(false);
    QJsonArray companionMeta;
    const QStringList supportDirs = collectEffectiveSupportDirs(args, plotId, companionMeta);
    const QString primarySupportDir = supportDirs.isEmpty() ? QString() : supportDirs.first();

    // Primary engine: fast standalone AiDwgCore 2D renderer (now with native ShxFontReader + FontSearchScope!).
    // AutoCAD Core Console plot is opt-in via use_autocad_plot=true or fallback if AiDwgCore is missing.
    const bool useAutoCadPlot = args.value("use_autocad_plot").toBool(false) || findDwgCoreExe().isEmpty();

    // Auto-attach cached VProject XRef map for this file path if caller didn't pass one explicitly
    QJsonObject effectiveXrefMap = args.value("xref_map").toObject();
    if (effectiveXrefMap.isEmpty()) {
        QMutexLocker lk(&dwgPreviewCacheMutex());
        effectiveXrefMap = xrefMapByFilePathCache().value(normalizeCachePathKey(srcPath));
    }

    // Fast in-memory preview cache for identical (file, mtime, size, layout, max_px, max_layouts, style, skip_vision)
    const QFileInfo srcFi(srcPath);
    const QString previewCacheKey = !cleanup
        ? QStringLiteral("%1|%2|%3|%4|%5|%6|%7|%8|%9")
              .arg(normalizeCachePathKey(srcPath))
              .arg(srcFi.size())
              .arg(srcFi.lastModified().toMSecsSinceEpoch())
              .arg(layoutName)
              .arg(renderMaxPx)
              .arg(maxLayouts)
              .arg(args.value("plot_style").toString())
              .arg(effectiveXrefMap.size())
              .arg(skipVisionBase64 ? 1 : 0)
        : QString();
    if (!previewCacheKey.isEmpty() && !useAutoCadPlot) {
        QMutexLocker lk(&dwgPreviewCacheMutex());
        auto it = dwgPreviewResultCache().constFind(previewCacheKey);
        if (it != dwgPreviewResultCache().constEnd()) {
            bool allExist = !it->imagePaths.isEmpty();
            for (const QString &p : it->imagePaths) {
                if (!QFileInfo::exists(p)) {
                    allExist = false;
                    break;
                }
            }
            if (allExist) {
                return it->response;
            }
        }
    }

    // If invoked directly on the main GUI thread (e.g. from lightbox preview or Plan Review),
    // offload the heavy rendering to a worker QThread while pumping paint events so VProject NEVER freezes!
    if (QCoreApplication::instance() &&
        QThread::currentThread() == QCoreApplication::instance()->thread() &&
        !args.value(QStringLiteral("_already_offloaded")).toBool(false)) {
        QJsonObject workerArgs = args;
        workerArgs.insert(QStringLiteral("file_path"), srcPath);
        workerArgs.insert(QStringLiteral("plot_id"), 0);
        if (plotId > 0) workerArgs.insert(QStringLiteral("_orig_plot_id"), plotId);
        if (!title.isEmpty()) workerArgs.insert(QStringLiteral("_plot_title"), title);
        if (!effectiveXrefMap.isEmpty()) workerArgs.insert(QStringLiteral("xref_map"), effectiveXrefMap);
        if (!supportDirs.isEmpty()) {
            QJsonArray sArr;
            for (const QString &sd : supportDirs) sArr.append(sd);
            workerArgs.insert(QStringLiteral("support_dirs"), sArr);
        }
        if (!companionMeta.isEmpty()) {
            workerArgs.insert(QStringLiteral("_vproject_companion_files"), companionMeta);
        }
        workerArgs.insert(QStringLiteral("_already_offloaded"), true);
        const QJsonObject limits = tBoundaryArgs; // they are kept per thread

        QJsonObject asyncRes;
        QEventLoop waitLoop;
        QThread *worker = QThread::create([&asyncRes, workerArgs, limits]() {
            const AiDwgBoundaryScope outer(limits);
            asyncRes = AiDwgEngine::renderDwgPreview(workerArgs);
        });
        QObject::connect(worker, &QThread::finished, &waitLoop, &QEventLoop::quit);
        worker->start();
        waitLoop.exec(QEventLoop::AllEvents);
        worker->wait();
        delete worker;
        if (cleanup) QFile::remove(srcPath);
        return asyncRes;
    }

    const QString outDir = tempDir + QStringLiteral("dwg_vis_%1").arg(uid);
    QDir().mkpath(outDir);

    QJsonArray visionImages;
    QJsonArray renderedMeta;
    QStringList renderedImgPaths;
    QString engineUsed;

    // Optional Layer 2 (only when explicitly requested via use_autocad_plot=true or AiDwgCore unavailable)
    const QString acExe = useAutoCadPlot ? findAcCoreConsole() : QString();
    if (!acExe.isEmpty()) {
#ifdef _DEBUG
        const QString pdfDll = QStringLiteral("Qt6Pdfd");
#else
        const QString pdfDll = QStringLiteral("Qt6Pdf");
#endif
        QLibrary pdfLib(pdfDll);
        if (pdfLib.load()) {
            const QString pdfOut = outDir + QStringLiteral("/plot_preview.pdf");
            QString pdfForAcad = QFileInfo(pdfOut).absoluteFilePath();
            pdfForAcad.replace('\\', '/');
            const QString targetLayout = layoutName.isEmpty() ? QStringLiteral("Model") : layoutName;
            const QString plotLisp = QStringLiteral(
                "(defun vp_plot_pdf (lay outpdf / )\n"
                "  (setvar \"CMDECHO\" 0)\n"
                "  (setvar \"FILEDIA\" 0)\n"
                "  (if (/= (strcase lay) \"MODEL\") (vl-catch-all-apply 'setvar (list \"CTAB\" lay)))\n"
                "  (vl-catch-all-apply 'command (list \"_-PLOT\" \"_Y\" \"\" \"DWG To PDF.pc3\" \"ISO full bleed A3 (420.00 x 297.00 MM)\" \"_M\" \"_L\" \"_N\" \"_E\" \"_F\" \"_C\" \"_Y\" \".\" \"_Y\" \"_A\" outpdf \"_N\" \"_Y\"))\n"
                ")\n"
                "(vp_plot_pdf \"%1\" \"%2\")\n")
                .arg(lispEscape(targetLayout), lispEscape(pdfForAcad));

            QString acLog, acErr;
            if (runAcCoreScript(acExe, srcPath, plotLisp, QString(), 60000, &acLog, &acErr, true, primarySupportDir) &&
                QFileInfo::exists(pdfOut) && QFileInfo(pdfOut).size() > 500) {
                QPdfDocument pdf;
                if (pdf.load(pdfOut) == QPdfDocument::Error::None && pdf.pageCount() > 0) {
                    const int pagesToRender = qMin(pdf.pageCount(), maxLayouts);
                    for (int i = 0; i < pagesToRender; ++i) {
                        QSizeF pt = pdf.pagePointSize(i);
                        if (!pt.isValid() || pt.width() <= 0) pt = QSizeF(842.0, 595.0);
                        const double sc = static_cast<double>(renderMaxPx) / qMax(pt.width(), pt.height());
                        const QImage img = compositeWhite(pdf.render(i, QSize(qMax(100, int(pt.width() * sc)),
                                                                              qMax(100, int(pt.height() * sc)))));
                        if (!img.isNull()) {
                            const QString pngPath = outDir + QStringLiteral("/acad_page_%1.png").arg(i + 1);
                            img.save(pngPath, "PNG");
                            renderedImgPaths.append(pngPath);
                            renderedMeta.append(QJsonObject{
                                {"layout", targetLayout},
                                {"page", i + 1},
                                {"image_path", QDir::toNativeSeparators(pngPath)},
                                {"width", img.width()},
                                {"height", img.height()}
                            });
                            if (!skipVisionBase64) {
                                const QString dataUrl = encodeFileToJpegDataUrl(pngPath, visionMaxPx, 86);
                                if (!dataUrl.isEmpty()) {
                                    visionImages.append(QJsonObject{
                                        {"label", QStringLiteral("DWG «%1» — %2 (стр. %3)").arg(title, targetLayout).arg(i + 1)},
                                        {"mime", QStringLiteral("image/jpeg")},
                                        {"data_url", dataUrl}
                                    });
                                }
                            }
                        }
                    }
                    pdf.close();
                    if (!renderedMeta.isEmpty()) {
                        engineUsed = QStringLiteral("AutoCAD Core Console (DWG To PDF.pc3) + Qt6Pdf");
                    }
                }
            }
        }
    }

    // Layer 1 (standalone fallback / fast mode): built-in 2D renderer in AiDwgCore.exe (ACadSharp)
    QJsonArray availableLayouts;
    if (renderedMeta.isEmpty()) {
        QJsonObject req{
            {"op", QStringLiteral("render")},
            {"file_path", QDir::toNativeSeparators(srcPath)},
            {"layout", layoutName},
            {"output_dir", QDir::toNativeSeparators(outDir)},
            {"max_px", renderMaxPx},
            {"max_layouts", maxLayouts}
        };
        if (timeBudgetMs > 0) req.insert("time_budget_ms", timeBudgetMs);
        if (!effectiveXrefMap.isEmpty()) req.insert("xref_map", effectiveXrefMap);
        if (!supportDirs.isEmpty()) {
            QJsonArray sArr;
            for (const QString &sd : supportDirs) sArr.append(sd);
            req.insert("support_dirs", sArr);
        }
        if (args.contains("xref_fade")) req.insert("xref_fade", args.value("xref_fade"));
        if (args.contains("resolve_xrefs")) req.insert("resolve_xrefs", args.value("resolve_xrefs"));
        if (args.contains("plot_style")) req.insert("plot_style", args.value("plot_style"));
        if (args.contains("plot_style_path")) req.insert("plot_style_path", resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
        forwardBoundaryArgsToDwgCore(args, req);
        const QJsonObject resp = runDwgCore(req, 60000);
        if (!resp.value("ok").toBool()) {
            if (cleanup) QFile::remove(srcPath);
            return resp;
        }
        const QJsonObject rObj = resp.value("result").toObject();
        engineUsed = rObj.value("engine").toString(QStringLiteral("AiDwgCore 2D Renderer"));
        availableLayouts = rObj.value("available_layouts").toArray();
        for (const QJsonValue &iv : rObj.value("images").toArray()) {
            const QJsonObject im = iv.toObject();
            const QString imgPath = im.value("image_path").toString();
            const QString lay = im.value("layout").toString();
            if (imgPath.isEmpty() || !QFileInfo::exists(imgPath)) continue;
            renderedImgPaths.append(imgPath);
            renderedMeta.append(im);
            if (!skipVisionBase64) {
                const QString dataUrl = encodeFileToJpegDataUrl(imgPath, visionMaxPx, 86);
                if (!dataUrl.isEmpty()) {
                    visionImages.append(QJsonObject{
                        {"label", QStringLiteral("DWG «%1» — лист %2").arg(title, lay)},
                        {"mime", QStringLiteral("image/jpeg")},
                        {"data_url", dataUrl}
                    });
                }
            }
        }
    }

    if (cleanup) QFile::remove(srcPath);

    if (renderedMeta.isEmpty()) {
        return makeError(QStringLiteral("Не удалось отрендерить изображение чертежа DWG."));
    }

    QJsonObject out{
        {"plot_id", plotId},
        {"title", title},
        {"format", ext},
        {"engine", engineUsed},
        {"rendered_pages", renderedMeta.size()},
        {"available_layouts", availableLayouts},
        {"images", renderedMeta},
        {"_vision_images", visionImages}
    };
    if (!renderedImgPaths.isEmpty() && QFileInfo::exists(renderedImgPaths.first())) {
        AiVisualReviewInput vrIn;
        vrIn.artifactPath = renderedImgPaths.first();
        vrIn.artifactKind = QStringLiteral("sheet_2d");
        if (args.value(QStringLiteral("quality_report")).isObject()) {
            vrIn.qualityReport = args.value(QStringLiteral("quality_report")).toObject();
        }
        const AiVisualReviewReport vrRep = AiArtifactVisualReviewer::reviewArtifact(vrIn);
        out.insert(QStringLiteral("visual_review"), vrRep.toJson());
    }
    const QJsonObject okResp = makeOk(out);
    if (!previewCacheKey.isEmpty() && !useAutoCadPlot) {
        QMutexLocker lk(&dwgPreviewCacheMutex());
        if (dwgPreviewResultCache().size() >= 24) dwgPreviewResultCache().clear();
        dwgPreviewResultCache().insert(previewCacheKey, CachedPreviewEntry{okResp, renderedImgPaths});
    }
    return okResp;
}

QJsonObject AiDwgEngine::renderDwgInteractiveScene(const QJsonObject &args)
{
    if (findDwgCoreExe().isEmpty()) {
        return makeError(QStringLiteral("Не найден модуль AiDwgCore.exe для интерактивного редактирования DWG."));
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    QString outDir = args.value(QStringLiteral("output_dir")).toString().trimmed();
    if (outDir.isEmpty()) {
        outDir = tempDir + QStringLiteral("dwg_markup_%1").arg(uid);
    }
    QDir().mkpath(outDir);

    // If downloaded from DB and caller asks to keep local cache (for fast layout/style switching inside the editor),
    // preserve the downloaded copy in outDir so subsequent switches reuse the exact file in milliseconds.
    const bool keepLocalCopy = args.value(QStringLiteral("keep_local_copy")).toBool(false);
    QString resolvedPath = srcPath;
    if (cleanup && keepLocalCopy) {
        const QString cachedPath = QDir(outDir).filePath(QStringLiteral("%1_%2.%3").arg(slug, uid, ext));
        if (!areSameFileOrPath(srcPath, cachedPath) &&
            (QFile::rename(srcPath, cachedPath) || QFile::copy(srcPath, cachedPath))) {
            if (QFileInfo::exists(srcPath) && !areSameFileOrPath(srcPath, cachedPath)) QFile::remove(srcPath);
            resolvedPath = cachedPath;
            cleanup = false;
        }
    }

    QJsonObject req{
        {"op", QStringLiteral("render_interactive_scene")},
        {"file_path", QDir::toNativeSeparators(resolvedPath)},
        {"layout", args.value(QStringLiteral("layout")).toString().trimmed()},
        {"output_dir", QDir::toNativeSeparators(outDir)},
        {"max_px", qBound(1000, args.value(QStringLiteral("max_px")).toInt(3000), 4200)},
        {"max_pickables", qBound(500, args.value(QStringLiteral("max_pickables")).toInt(8000), 15000)},
        {"show_grid", args.value(QStringLiteral("show_grid")).toBool(false)},
        {"include_xref_pickables", args.value(QStringLiteral("include_xref_pickables")).toBool(true)},
        {"full_extents", args.value(QStringLiteral("full_extents")).toBool(false)}
    };
    if (args.contains(QStringLiteral("max_snap_points"))) req.insert(QStringLiteral("max_snap_points"), args.value(QStringLiteral("max_snap_points")));
    if (args.contains(QStringLiteral("hidden_layers"))) req.insert(QStringLiteral("hidden_layers"), args.value(QStringLiteral("hidden_layers")));
    if (args.contains(QStringLiteral("plot_style"))) req.insert(QStringLiteral("plot_style"), args.value(QStringLiteral("plot_style")));
    if (args.contains(QStringLiteral("plot_style_path"))) req.insert(QStringLiteral("plot_style_path"), resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
    if (args.contains(QStringLiteral("xref_map"))) req.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
    if (args.contains(QStringLiteral("xref_fade"))) req.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
    if (args.contains(QStringLiteral("resolve_xrefs"))) req.insert(QStringLiteral("resolve_xrefs"), args.value(QStringLiteral("resolve_xrefs")));
    forwardBoundaryArgsToDwgCore(args, req);

    const QJsonObject resp = runDwgCore(req, 60000);
    if (cleanup) QFile::remove(srcPath);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    resObj.insert(QStringLiteral("plot_id"), plotId);
    resObj.insert(QStringLiteral("title"), title);
    resObj.insert(QStringLiteral("format"), ext);
    resObj.insert(QStringLiteral("resolved_file_path"), QDir::toNativeSeparators(resolvedPath));
    return makeOk(resObj);
}

QJsonObject AiDwgEngine::renderDwgInteractiveTile(const QJsonObject &args)
{
    if (findDwgCoreExe().isEmpty()) {
        return makeError(QStringLiteral("Не найден модуль AiDwgCore.exe для рендеринга фрагмента DWG."));
    }
    const QString filePath = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (filePath.isEmpty() || !QFileInfo::exists(filePath)) {
        return makeError(QStringLiteral("Файл DWG не найден для рендеринга HD-фрагмента."));
    }
    const QJsonArray worldBbox = args.value(QStringLiteral("world_bbox")).toArray();
    if (worldBbox.size() < 4) {
        return makeError(QStringLiteral("Не указан world_bbox для рендеринга HD-фрагмента."));
    }

    QString outDir = args.value(QStringLiteral("output_dir")).toString().trimmed();
    if (outDir.isEmpty()) {
        outDir = defaultTempDir() + QStringLiteral("dwg_tiles");
    }
    QDir().mkpath(outDir);

    QJsonObject req{
        {"op", QStringLiteral("render_interactive_tile")},
        {"file_path", QDir::toNativeSeparators(filePath)},
        {"layout", args.value(QStringLiteral("layout")).toString().trimmed()},
        {"world_bbox", worldBbox},
        {"output_dir", QDir::toNativeSeparators(outDir)},
        {"max_px", qBound(400, args.value(QStringLiteral("max_px")).toInt(2200), 3600)},
        {"show_grid", args.value(QStringLiteral("show_grid")).toBool(false)},
        {"include_pickables", args.value(QStringLiteral("include_pickables")).toBool(true)},
        {"max_pickables", qBound(200, args.value(QStringLiteral("max_pickables")).toInt(5000), 10000)},
        {"include_xref_pickables", args.value(QStringLiteral("include_xref_pickables")).toBool(true)}
    };
    if (args.contains(QStringLiteral("output_path"))) req.insert(QStringLiteral("output_path"), args.value(QStringLiteral("output_path")));
    if (args.contains(QStringLiteral("show_handles"))) req.insert(QStringLiteral("show_handles"), args.value(QStringLiteral("show_handles")));
    if (args.contains(QStringLiteral("include_snap_points"))) req.insert(QStringLiteral("include_snap_points"), args.value(QStringLiteral("include_snap_points")));
    if (args.contains(QStringLiteral("max_snap_points"))) req.insert(QStringLiteral("max_snap_points"), args.value(QStringLiteral("max_snap_points")));
    if (args.contains(QStringLiteral("hidden_layers"))) req.insert(QStringLiteral("hidden_layers"), args.value(QStringLiteral("hidden_layers")));
    if (args.contains(QStringLiteral("image_format"))) req.insert(QStringLiteral("image_format"), args.value(QStringLiteral("image_format")));
    if (args.contains(QStringLiteral("units_per_mm"))) req.insert(QStringLiteral("units_per_mm"), args.value(QStringLiteral("units_per_mm")));
    if (args.contains(QStringLiteral("plot_style"))) req.insert(QStringLiteral("plot_style"), args.value(QStringLiteral("plot_style")));
    if (args.contains(QStringLiteral("xref_map"))) req.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
    if (args.contains(QStringLiteral("xref_fade"))) req.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
    if (args.contains(QStringLiteral("resolve_xrefs"))) req.insert(QStringLiteral("resolve_xrefs"), args.value(QStringLiteral("resolve_xrefs")));
    forwardBoundaryArgsToDwgCore(args, req);

    return runDwgCore(req, 30000);
}

QJsonObject AiDwgEngine::extractSpecBatch(const QJsonObject &args)
{
    if (findDwgCoreExe().isEmpty()) {
        return AiCadOfficeEngine::extractDwgSpecData(args);
    }

    struct TargetDwg {
        int plotId = 0;
        QString code;
        QString sheet;
        QString title;
        QString path;
        bool cleanup = false;
    };

    QList<TargetDwg> targets;
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    const QString localPath = args.value("dwg_path").toString().trimmed();
    const int plotId = args.value("plot_id").toInt(0);
    const int projectId = args.value("project_id").toInt(0);
    const QString section = args.value("section").toString().trimmed();
    const int maxDrawings = qBound(1, args.value("max_drawings").toInt(15), 40);

    const QJsonArray preparedTargets = args.value("_prepared_targets").toArray();
    if (!preparedTargets.isEmpty()) {
        for (const QJsonValue &tv : preparedTargets) {
            const QJsonObject to = tv.toObject();
            const QString p = to.value("path").toString();
            if (!p.isEmpty() && QFileInfo::exists(p)) {
                targets.append({
                    to.value("plot_id").toInt(0),
                    to.value("code").toString(),
                    to.value("sheet").toString(),
                    to.value("title").toString(),
                    p,
                    false
                });
            }
        }
        if (targets.isEmpty()) {
            return makeError(QStringLiteral("Не найдены подготовленные DWG-файлы для анализа."));
        }
    } else if (!localPath.isEmpty()) {
        if (!QFileInfo::exists(localPath)) return makeError(QStringLiteral("Файл DWG не найден: %1").arg(localPath));
        targets.append({0, QFileInfo(localPath).baseName(), {}, QFileInfo(localPath).fileName(), localPath, false});
    } else if (plotId > 0) {
        auto *host = AiHostRegistry::host();
        AiHostDocumentInfo docInfo;
        if (!host->getDocumentInfo(plotId, docInfo)) return makeError(QStringLiteral("Документ #%1 не найден.").arg(plotId));
        const QString dl = tempDir + QStringLiteral("spec_%1_%2.dwg").arg(uid).arg(plotId);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, dl, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать DWG #%1.").arg(plotId) : dlErr);
        }
        targets.append({plotId, docInfo.code, docInfo.sheet, formatHostDocDisplayTitle(docInfo), dl, true});
    } else if (projectId > 0) {
        auto *host = AiHostRegistry::host();
        const QList<AiHostDocumentInfo> docs = host->listProjectDrawings(projectId, section, maxDrawings);
        for (const AiHostDocumentInfo &docInfo : docs) {
            const QString dl = tempDir + QStringLiteral("spec_%1_%2.dwg").arg(uid).arg(docInfo.id);
            if (host->downloadDocumentFile(docInfo.id, dl)) {
                targets.append({docInfo.id, docInfo.code, docInfo.sheet, formatHostDocDisplayTitle(docInfo), dl, true});
            }
        }
        if (targets.isEmpty()) {
            return makeError(QStringLiteral("В указанном проекте/разделе не найдено DWG-чертежей."));
        }
    } else {
        return makeError(QStringLiteral("Укажите plot_id, project_id или dwg_path."));
    }

    QJsonArray drawingsJson;
    QMap<QString, int> globalBlockCounts;
    QMap<QString, QString> globalBlockSamples;
    QMap<QString, double> globalLayerLengths;
    QMap<QString, double> globalLayerAreas;

    for (const auto &t : targets) {
        if (AiToolCancellation::isCancelled()) {
            for (const auto &rem : targets) {
                if (rem.cleanup && QFileInfo::exists(rem.path)) QFile::remove(rem.path);
            }
            return makeError(QStringLiteral("Извлечение спецификации из DWG остановлено пользователем."));
        }
        const QJsonObject resp = runDwgCore(QJsonObject{
            {"op", QStringLiteral("inspect")},
            {"file_path", QDir::toNativeSeparators(t.path)},
            {"max_texts", 80},
            {"max_blocks", 150},
            {"include_quantities", true}
        }, 45000);
        if (t.cleanup) QFile::remove(t.path);
        if (!resp.value("ok").toBool()) continue;

        const QJsonObject r = resp.value("result").toObject();
        for (const QJsonValue &bv : r.value("blocks_summary").toArray()) {
            const QJsonObject bo = bv.toObject();
            const QString key = bo.value("block_and_layer").toString();
            globalBlockCounts[key] += bo.value("count").toInt(0);
            if (!bo.value("sample_attrs").toString().isEmpty() && !globalBlockSamples.contains(key)) {
                globalBlockSamples[key] = bo.value("sample_attrs").toString();
            }
        }
        for (const QJsonValue &lv : r.value("layers").toArray()) {
            const QJsonObject lo = lv.toObject();
            const QString ln = lo.value("name").toString();
            const double len = lo.value("total_length").toDouble(0.0);
            const double area = lo.value("total_area").toDouble(0.0);
            if (len > 0.001) globalLayerLengths[ln] += len;
            if (area > 0.001) globalLayerAreas[ln] += area;
        }
        drawingsJson.append(QJsonObject{
            {"plot_id", t.plotId},
            {"code", t.code},
            {"sheet", t.sheet},
            {"title", t.title},
            {"dwg_version", r.value("dwg_version")},
            {"layers_count", r.value("layers_count")},
            {"blocks", r.value("blocks_summary")},
            {"attributed_blocks", r.value("attributed_blocks")},
            {"tables", r.value("tables")}
        });
    }

    QJsonArray aggBlocks;
    for (auto it = globalBlockCounts.cbegin(); it != globalBlockCounts.cend(); ++it) {
        aggBlocks.append(QJsonObject{
            {"block_and_layer", it.key()},
            {"total_count", it.value()},
            {"sample_attrs", globalBlockSamples.value(it.key())}
        });
    }
    QJsonArray aggQuantities;
    QSet<QString> allLayerNames;
    for (auto it = globalLayerLengths.cbegin(); it != globalLayerLengths.cend(); ++it) allLayerNames.insert(it.key());
    for (auto it = globalLayerAreas.cbegin(); it != globalLayerAreas.cend(); ++it) allLayerNames.insert(it.key());
    QStringList sortedLayers = allLayerNames.values();
    std::sort(sortedLayers.begin(), sortedLayers.end());
    for (const QString &ln : sortedLayers) {
        aggQuantities.append(QJsonObject{
            {"layer", ln},
            {"total_length", globalLayerLengths.value(ln, 0.0)},
            {"total_area", globalLayerAreas.value(ln, 0.0)}
        });
    }

    return makeOk(QJsonObject{
        {"engine", QStringLiteral("AiDwgCore (ACadSharp)")},
        {"drawings_processed", drawingsJson.size()},
        {"aggregated_blocks", aggBlocks},
        {"aggregated_layer_quantities", aggQuantities},
        {"drawings", drawingsJson}
    });
}

QJsonObject AiDwgEngine::editDwgAttributes(const QJsonObject &args)
{
    const QJsonArray updates = args.value("updates").toArray();
    if (updates.isEmpty()) {
        return makeError(QStringLiteral("Укажите массив updates: [{tag, new_value, block_name?, layout?, handle?}]."));
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }
    auto srcCleanupGuard = qScopeGuard([&]() {
        if (cleanup && !srcPath.isEmpty()) QFile::remove(srcPath);
    });

    OwnedDwgOutputTarget outputTarget;
    QString outErr;
    const QString defaultOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, tempDir);
    const bool inPlaceAllowed = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false);
    QString reqOut = args.value("output_path").toString().trimmed();
    if (reqOut.isEmpty() && canInPlaceUpdateDwgSource(args, srcPath, plotId, cleanup)) {
        reqOut = srcPath;
    }
    if (!outputTarget.prepare(srcPath, reqOut, defaultOutDir, tempDir, slug,
                              QStringLiteral("attr"), ext, args.value("_allow_overwrite_existing").toBool(false), outErr,
                              inPlaceAllowed)) {
        return makeError(outErr);
    }
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    const QString stagePath = outputTarget.stagingPath();
    const bool allowProxySave = args.value("allow_proxy_save").toBool(false);
    QJsonObject attrReq{
        {"op", QStringLiteral("edit_attributes")},
        {"file_path", QDir::toNativeSeparators(srcPath)},
        {"output_path", QDir::toNativeSeparators(stagePath)},
        {"overwrite_existing", false},
        {"allow_proxy_save", allowProxySave},
        {"updates", updates}
    };
    forwardBoundaryArgsToDwgCore(args, attrReq);
    const QJsonObject coreRes = runDwgCore(attrReq, 60000);

    QJsonObject finalResult;
    const bool needsAcad = coreRes.value("ok").toBool() &&
                           coreRes.value("result").toObject().value("needs_autocad_backend").toBool(false);

    if (needsAcad || !coreRes.value("ok").toBool()) {
        const QString acExe = needsAcad ? findAcCoreConsole() : QString();
        if (needsAcad && !acExe.isEmpty()) {
            // Lossless AutoCAD Core Console AutoLISP patch (works on any AutoCAD 2013..2026+, preserves 100% proxies!)
            const bool allowAll = args.value("allow_all").toBool(false);
            QString rulesLisp;
            for (const QJsonValue &uv : updates) {
                const QJsonObject u = uv.toObject();
                const QString bName = u.value("block_name").toString().trimmed().toUpper();
                const QString tag = u.value("tag").toString().trimmed().toUpper();
                const QString handle = u.value("handle").toString().trimmed().toUpper();
                const QString lay = u.value("layout").toString().trimmed().toUpper();
                const bool hasOld = u.contains("old_value") && !u.value("old_value").isNull();
                const QString oldVal = hasOld ? u.value("old_value").toString().toUpper() : QString();
                if (!allowAll && bName.isEmpty() && tag.isEmpty() && handle.isEmpty() && lay.isEmpty() && !hasOld) {
                    return makeError(QStringLiteral("Правило обновления атрибута должно указывать хотя бы один фильтр (handle, tag, block_name, layout или old_value)."));
                }
                rulesLisp += QStringLiteral("  (list \"%1\" \"%2\" \"%3\" \"%4\" \"%5\" %6 \"%7\")\n")
                                 .arg(lispEscape(bName),
                                      lispEscape(tag),
                                      lispEscape(u.value("new_value").toString()),
                                      lispEscape(handle),
                                      lispEscape(lay),
                                      hasOld ? QStringLiteral("T") : QStringLiteral("nil"),
                                      lispEscape(oldVal));
            }
            const QString lisp = QStringLiteral(
                "(vl-load-com)\n"
                "(setq *vp_cnt* 0)\n"
                "(setq *vp_rules* (list\n%1))\n"
                "(setq *vp_doc* (vla-get-ActiveDocument (vlax-get-acad-object)))\n"
                "(vlax-for lay (vla-get-Layouts *vp_doc*)\n"
                "  (setq lname (strcase (vla-get-Name lay)))\n"
                "  (setq blk (vla-get-Block lay))\n"
                "  (vlax-for ent blk\n"
                "    (if (and (= \"AcDbBlockReference\" (vla-get-ObjectName ent)) (= :vlax-true (vla-get-HasAttributes ent)))\n"
                "      (progn\n"
                "        (setq bname (strcase (vla-get-EffectiveName ent)))\n"
                "        (setq bhandle (strcase (vla-get-Handle ent)))\n"
                "        (foreach att (vlax-invoke ent 'GetAttributes)\n"
                "          (setq atag (strcase (vla-get-TagString att)))\n"
                "          (setq ahandle (strcase (vla-get-Handle att)))\n"
                "          (setq aval (strcase (vla-get-TextString att)))\n"
                "          (foreach r *vp_rules*\n"
                "            (setq rb (nth 0 r) rt (nth 1 r) rv (nth 2 r) rh (nth 3 r) rl (nth 4 r) rhasold (nth 5 r) rold (nth 6 r))\n"
                "            (if (and (or (= rl \"\") (= rl lname))\n"
                "                     (or (= rh \"\") (= rh bhandle) (= rh ahandle))\n"
                "                     (or (= rb \"\") (vl-string-search rb bname))\n"
                "                     (or (= rt \"\") (= rt atag))\n"
                "                     (or (not rhasold) (= rold aval)))\n"
                "              (progn (vla-put-TextString att rv) (setq *vp_cnt* (1+ *vp_cnt*)))\n"
                "            )\n"
                "          )\n"
                "        )\n"
                "      )\n"
                "    )\n"
                "  )\n"
                ")\n"
                "(princ (strcat \"\\nVP_CHANGED=\" (itoa *vp_cnt*) \"\\n\"))\n").arg(rulesLisp);

            QString acLog, acErr;
            if (!runAcCoreScript(acExe, srcPath, lisp, stagePath, 90000, &acLog, &acErr, false)) {
                return makeError(acErr);
            }
            int changed = 0;
            static const QRegularExpression cntRe(R"(VP_CHANGED=(\d+))");
            const auto cm = cntRe.match(acLog);
            if (cm.hasMatch()) changed = cm.captured(1).toInt();

            finalResult = QJsonObject{
                {"engine", QStringLiteral("AutoCAD Core Console (lossless proxy-safe)")},
                {"changes_count", changed},
                {"has_proxies", true},
                {"saved", changed > 0},
                {"no_effective_changes", changed == 0}
            };
        } else {
            if (needsAcad) {
                return makeError(QStringLiteral(
                    "В чертеже обнаружены прокси-объекты (СПДС/Civil 3D/таблицы), а AutoCAD на этом ПК не найден. "
                    "Чтобы не повредить прокси при сохранении, выполните правку на ПК с AutoCAD или повторите вызов с allow_proxy_save=true (в Режиме плана черновик можно проверить перед сохранением)."));
            }
            return coreRes;
        }
    } else {
        finalResult = coreRes.value("result").toObject();
    }

    finalResult.insert("plot_id", plotId);
    finalResult.insert("title", title);
    const int attrChanges = finalResult.value("changes_count").toInt(finalResult.value("updated_count").toInt(-1));
    const bool noEffective = (attrChanges == 0) ||
                             finalResult.value("no_effective_changes").toBool(false) ||
                             !finalResult.value("saved").toBool(true);
    if (noEffective) {
        outputTarget.discard();
        finalResult.insert("no_effective_changes", true);
        finalResult.insert("edited", false);
        finalResult.insert("saved", false);
        finalResult.insert("output_path", QString());
        finalResult.insert("staged_for_review", false);
        finalResult.insert("db_modified", false);
        finalResult.insert("warning", QStringLiteral(
            "ВНИМАНИЕ: в чертеже DWG изменено 0 атрибутов! Файл не сохранён и не поставлен в план ревью. "
            "Проверьте точные имена блоков, тегов и значений через inspect_dwg — не сообщайте об успешной правке."));
        return makeOk(finalResult);
    }

    if (AiToolCancellation::isCancelled()) {
        outputTarget.discard();
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    QString committedPath, commitErr;
    if (!outputTarget.commit(committedPath, commitErr)) {
        return makeError(commitErr);
    }

    finalResult.insert("output_path", committedPath);
    if (!outputTarget.backupPath().isEmpty()) {
        finalResult.insert("backup_path", outputTarget.backupPath());
        finalResult.insert("in_place_updated", true);
    }
    finalResult.insert("edited", true);
    finalResult.insert("saved", true);
    finalResult.insert("no_effective_changes", false);

    const QJsonObject up = applyOptionalUpload(committedPath, plotId, args);
    for (auto it = up.constBegin(); it != up.constEnd(); ++it) finalResult.insert(it.key(), it.value());
    return makeOk(finalResult);
}

QJsonObject AiDwgEngine::replaceDwgText(const QJsonObject &args)
{
    const QJsonObject replacements = args.value("replacements").toObject();
    if (replacements.isEmpty()) {
        return makeError(QStringLiteral("Укажите объект replacements: {\"старый текст\": \"новый текст\"}."));
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }
    auto srcCleanupGuard = qScopeGuard([&]() {
        if (cleanup && !srcPath.isEmpty()) QFile::remove(srcPath);
    });

    OwnedDwgOutputTarget outputTarget;
    QString outErr;
    const QString defaultOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, tempDir);
    const bool inPlaceAllowed = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false);
    QString reqOut = args.value("output_path").toString().trimmed();
    if (reqOut.isEmpty() && canInPlaceUpdateDwgSource(args, srcPath, plotId, cleanup)) {
        reqOut = srcPath;
    }
    if (!outputTarget.prepare(srcPath, reqOut, defaultOutDir, tempDir, slug,
                              QStringLiteral("text"), ext, args.value("_allow_overwrite_existing").toBool(false), outErr,
                              inPlaceAllowed)) {
        return makeError(outErr);
    }
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    const QString stagePath = outputTarget.stagingPath();
    const bool allowProxySave = args.value("allow_proxy_save").toBool(false);
    QJsonObject textReq{
        {"op", QStringLiteral("replace_text")},
        {"file_path", QDir::toNativeSeparators(srcPath)},
        {"output_path", QDir::toNativeSeparators(stagePath)},
        {"overwrite_existing", false},
        {"allow_proxy_save", allowProxySave},
        {"replacements", replacements},
        {"layout", args.value("layout").toString()},
        {"layer", args.value("layer").toString()},
        {"handles", args.value("handles").toArray()},
        {"include_attributes", args.value("include_attributes").toBool(true)},
        {"case_sensitive", args.value("case_sensitive").toBool(true)}
    };
    forwardBoundaryArgsToDwgCore(args, textReq);
    const QJsonObject coreRes = runDwgCore(textReq, 60000);

    QJsonObject finalResult;
    const bool needsAcad = coreRes.value("ok").toBool() &&
                           coreRes.value("result").toObject().value("needs_autocad_backend").toBool(false);

    if (needsAcad || !coreRes.value("ok").toBool()) {
        const QString acExe = needsAcad ? findAcCoreConsole() : QString();
        if (needsAcad && !acExe.isEmpty()) {
            QString pairsLisp;
            for (auto it = replacements.constBegin(); it != replacements.constEnd(); ++it) {
                if (it.key().isEmpty()) continue; // guard against infinite loop on empty search string
                pairsLisp += QStringLiteral("  (cons \"%1\" \"%2\")\n")
                                 .arg(lispEscape(it.key()), lispEscape(it.value().toVariant().toString()));
            }
            if (pairsLisp.isEmpty()) {
                return makeError(QStringLiteral("Параметр replacements не содержит непустых ключей для замены."));
            }
            const bool incAttr = args.value("include_attributes").toBool(true);
            const bool caseSens = args.value("case_sensitive").toBool(true);
            const QString layFilter = args.value("layout").toString().trimmed().toUpper();
            const QString layerFilter = args.value("layer").toString().trimmed().toUpper();
            QString handlesLisp;
            for (const QJsonValue &hv : args.value("handles").toArray()) {
                QString h = hv.toString().trimmed().toUpper();
                if (h.startsWith(QStringLiteral("0X"))) h = h.mid(2);
                if (!h.isEmpty()) handlesLisp += QStringLiteral(" \"%1\"").arg(lispEscape(h));
            }
            const QString lisp = QStringLiteral(
                "(vl-load-com)\n"
                "(defun vp_str_replace (str old new ci / pos olen nlen sfind ofind)\n"
                "  (setq pos 0 olen (strlen old) nlen (strlen new))\n"
                "  (if (= olen 0) str\n"
                "    (progn\n"
                "      (setq ofind (if ci (strcase old) old))\n"
                "      (while (setq pos (vl-string-search ofind (if ci (strcase str) str) pos))\n"
                "        (setq str (strcat (substr str 1 pos) new (substr str (+ pos olen 1)))\n"
                "              pos (+ pos nlen)))\n"
                "      str)))\n"
                "(defun vp_apply_pairs (s / res)\n"
                "  (setq res s)\n"
                "  (foreach p *vp_pairs* (setq res (vp_str_replace res (car p) (cdr p) %3)))\n"
                "  res)\n"
                "(setq *vp_cnt* 0)\n"
                "(setq *vp_pairs* (list\n%1))\n"
                "(setq *vp_lay_filter* \"%4\" *vp_layer_filter* \"%5\" *vp_handles* (list%6))\n"
                "(setq *vp_doc* (vla-get-ActiveDocument (vlax-get-acad-object)))\n"
                "(vlax-for lay (vla-get-Layouts *vp_doc*)\n"
                "  (setq lname (strcase (vla-get-Name lay)))\n"
                "  (if (or (= *vp_lay_filter* \"\") (= *vp_lay_filter* lname))\n"
                "    (vlax-for ent (vla-get-Block lay)\n"
                "      (setq oname (vla-get-ObjectName ent)\n"
                "            elayer (strcase (vla-get-Layer ent))\n"
                "            ehandle (strcase (vla-get-Handle ent)))\n"
                "      (if (and (or (= *vp_layer_filter* \"\") (= *vp_layer_filter* elayer))\n"
                "               (or (null *vp_handles*) (member ehandle *vp_handles*)))\n"
                "        (cond\n"
                "          ((or (= oname \"AcDbText\") (= oname \"AcDbMText\") (= oname \"AcDbMLeader\"))\n"
                "           (setq old (vla-get-TextString ent) nw (vp_apply_pairs old))\n"
                "           (if (/= old nw) (progn (vla-put-TextString ent nw) (setq *vp_cnt* (1+ *vp_cnt*)))))\n"
                "          ((and %2 (= oname \"AcDbBlockReference\") (= :vlax-true (vla-get-HasAttributes ent)))\n"
                "           (foreach att (vlax-invoke ent 'GetAttributes)\n"
                "             (setq old (vla-get-TextString att) nw (vp_apply_pairs old))\n"
                "             (if (/= old nw) (progn (vla-put-TextString att nw) (setq *vp_cnt* (1+ *vp_cnt*))))))\n"
                "        )\n"
                "      )\n"
                "    )\n"
                "  )\n"
                ")\n"
                "(princ (strcat \"\\nVP_CHANGED=\" (itoa *vp_cnt*) \"\\n\"))\n")
                .arg(pairsLisp,
                     incAttr ? QStringLiteral("T") : QStringLiteral("nil"),
                     caseSens ? QStringLiteral("nil") : QStringLiteral("T"),
                     lispEscape(layFilter),
                     lispEscape(layerFilter),
                     handlesLisp);

            QString acLog, acErr;
            if (!runAcCoreScript(acExe, srcPath, lisp, stagePath, 90000, &acLog, &acErr, false)) {
                return makeError(acErr);
            }
            int changed = 0;
            static const QRegularExpression cntRe(R"(VP_CHANGED=(\d+))");
            const auto cm = cntRe.match(acLog);
            if (cm.hasMatch()) changed = cm.captured(1).toInt();

            finalResult = QJsonObject{
                {"engine", QStringLiteral("AutoCAD Core Console (lossless proxy-safe)")},
                {"modified_entities", changed},
                {"replacements_applied", changed},
                {"has_proxies", true},
                {"saved", changed > 0},
                {"no_effective_changes", changed == 0}
            };
        } else {
            if (needsAcad) {
                return makeError(QStringLiteral(
                    "В чертеже обнаружены прокси-объекты (СПДС/Civil 3D/таблицы), а AutoCAD на этом ПК не найден. "
                    "Выполните замену на ПК с AutoCAD или повторите с allow_proxy_save=true (в Режиме плана черновик можно проверить до сохранения %1).")
                    .arg(AiHostRegistry::identity().storageLabelAcc));
            }
            return coreRes;
        }
    } else {
        finalResult = coreRes.value("result").toObject();
    }

    finalResult.insert("plot_id", plotId);
    finalResult.insert("title", title);
    const int txtChanges = finalResult.value("replacements_applied").toInt(finalResult.value("modified_entities").toInt(-1));
    const bool noEffective = (txtChanges == 0) ||
                             finalResult.value("no_effective_changes").toBool(false) ||
                             !finalResult.value("saved").toBool(true);
    if (noEffective) {
        outputTarget.discard();
        finalResult.insert("no_effective_changes", true);
        finalResult.insert("edited", false);
        finalResult.insert("saved", false);
        finalResult.insert("output_path", QString());
        finalResult.insert("staged_for_review", false);
        finalResult.insert("db_modified", false);
        finalResult.insert("warning", QStringLiteral(
            "ВНИМАНИЕ: в чертеже DWG выполнено 0 замен текста! Файл не сохранён и не поставлен в план ревью. "
            "Ни один искомый фрагмент не найден (проверьте точный текст/регистр/слой через inspect_dwg) — не сообщайте об успешной замене."));
        return makeOk(finalResult);
    }

    if (AiToolCancellation::isCancelled()) {
        outputTarget.discard();
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    QString committedPath, commitErr;
    if (!outputTarget.commit(committedPath, commitErr)) {
        return makeError(commitErr);
    }

    finalResult.insert("output_path", committedPath);
    if (!outputTarget.backupPath().isEmpty()) {
        finalResult.insert("backup_path", outputTarget.backupPath());
        finalResult.insert("in_place_updated", true);
    }
    finalResult.insert("edited", true);
    finalResult.insert("saved", true);
    finalResult.insert("no_effective_changes", false);

    const QJsonObject up = applyOptionalUpload(committedPath, plotId, args);
    for (auto it = up.constBegin(); it != up.constEnd(); ++it) finalResult.insert(it.key(), it.value());
    return makeOk(finalResult);
}

QJsonObject AiDwgEngine::fixDwgLayers(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }
    auto srcCleanupGuard = qScopeGuard([&]() {
        if (cleanup && !srcPath.isEmpty()) QFile::remove(srcPath);
    });

    OwnedDwgOutputTarget outputTarget;
    QString outErr;
    const QString defaultOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, tempDir);
    const bool inPlaceAllowed = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false);
    QString reqOut = args.value("output_path").toString().trimmed();
    if (reqOut.isEmpty() && canInPlaceUpdateDwgSource(args, srcPath, plotId, cleanup)) {
        reqOut = srcPath;
    }
    if (!outputTarget.prepare(srcPath, reqOut, defaultOutDir, tempDir, slug,
                              QStringLiteral("layers"), ext, args.value("_allow_overwrite_existing").toBool(false), outErr,
                              inPlaceAllowed)) {
        return makeError(outErr);
    }
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    const QString stagePath = outputTarget.stagingPath();
    QJsonObject layerReq{
        {"op", QStringLiteral("fix_layers")},
        {"file_path", QDir::toNativeSeparators(srcPath)},
        {"output_path", QDir::toNativeSeparators(stagePath)},
        {"overwrite_existing", false},
        {"allow_proxy_save", args.value("allow_proxy_save").toBool(false)},
        {"rename_layers", args.value("rename_layers").toObject()},
        {"move_from_layer", args.value("move_from_layer").toString()},
        {"move_to_layer", args.value("move_to_layer").toString()},
        {"force_bylayer", args.value("force_bylayer").toBool(false)},
        {"purge_empty_layers", args.value("purge_empty_layers").toBool(false)}
    };
    forwardBoundaryArgsToDwgCore(args, layerReq);
    const QJsonObject coreRes = runDwgCore(layerReq, 60000);

    QJsonObject finalResult;
    const bool needsAcad = coreRes.value("ok").toBool() &&
                           coreRes.value("result").toObject().value("needs_autocad_backend").toBool(false);

    if (needsAcad || !coreRes.value("ok").toBool()) {
        const QString acExe = needsAcad ? findAcCoreConsole() : QString();
        if (!acExe.isEmpty()) {
            QString lisp = QStringLiteral("(vl-load-com)\n(setq *vp_doc* (vla-get-ActiveDocument (vlax-get-acad-object)))\n");
            const QString fromL = args.value("move_from_layer").toString().trimmed();
            const QString toL = args.value("move_to_layer").toString().trimmed();
            if (!fromL.isEmpty() && !toL.isEmpty()) {
                lisp += QStringLiteral(
                    "(vl-catch-all-apply 'vla-Add (list (vla-get-Layers *vp_doc*) \"%2\"))\n"
                    "(vlax-for blk (vla-get-Blocks *vp_doc*)\n"
                    "  (if (= :vlax-true (vla-get-IsLayout blk))\n"
                    "    (vlax-for ent blk\n"
                    "      (if (and (/= \"AcDbViewport\" (vla-get-ObjectName ent)) (= (strcase (vla-get-Layer ent)) (strcase \"%1\")))\n"
                    "        (vl-catch-all-apply 'vla-put-Layer (list ent \"%2\"))))))\n")
                    .arg(lispEscape(fromL), lispEscape(toL));
            }
            if (args.value("force_bylayer").toBool(false)) {
                lisp += QStringLiteral(
                    "(vlax-for blk (vla-get-Blocks *vp_doc*)\n"
                    "  (if (= :vlax-true (vla-get-IsLayout blk))\n"
                    "    (vlax-for ent blk\n"
                    "      (vl-catch-all-apply 'vla-put-Color (list ent 256))\n"
                    "      (vl-catch-all-apply 'vla-put-Lineweight (list ent -1)))))\n");
            }
            if (args.value("purge_empty_layers").toBool(false)) {
                lisp += QStringLiteral("(command \"_-PURGE\" \"_LA\" \"*\" \"_N\")\n");
            }

            QString acLog, acErr;
            if (!runAcCoreScript(acExe, srcPath, lisp, stagePath, 90000, &acLog, &acErr, false)) {
                return makeError(acErr);
            }
            finalResult = QJsonObject{
                {"engine", QStringLiteral("AutoCAD Core Console (lossless proxy-safe)")},
                {"has_proxies", true},
                {"edited", true}
            };
        } else {
            if (needsAcad) {
                return makeError(QStringLiteral(
                    "В чертеже есть прокси-объекты, а AutoCAD на этом ПК не найден. "
                    "Повторите на ПК с AutoCAD или укажите allow_proxy_save=true (для проверки в черновике)."));
            }
            return coreRes;
        }
    } else {
        finalResult = coreRes.value("result").toObject();
        finalResult.insert("edited", true);
    }

    if (AiToolCancellation::isCancelled()) {
        outputTarget.discard();
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    QString committedPath, commitErr;
    if (!outputTarget.commit(committedPath, commitErr)) {
        return makeError(commitErr);
    }
    finalResult.insert("output_path", committedPath);
    if (!outputTarget.backupPath().isEmpty()) {
        finalResult.insert("backup_path", outputTarget.backupPath());
        finalResult.insert("in_place_updated", true);
    }
    finalResult.insert("saved", true);
    finalResult.insert("plot_id", plotId);
    finalResult.insert("title", title);

    const QJsonObject up = applyOptionalUpload(committedPath, plotId, args);
    for (auto it = up.constBegin(); it != up.constEnd(); ++it) finalResult.insert(it.key(), it.value());
    return makeOk(finalResult);
}

QJsonObject AiDwgEngine::auditPurgeDwg(const QJsonObject &args)
{
    const QString modeStr = args.value(QStringLiteral("mode")).toString().trimmed().toLower();
    const bool explicitEmptyOnly = (modeStr == QLatin1String("empty_layers") || modeStr == QLatin1String("standalone"));
    const bool forceAutoCad = args.value(QStringLiteral("use_autocad")).toBool(false) ||
                              (modeStr == QLatin1String("full_autocad"));

    QStringList requestedAcadFlags;
    for (const char *flagName : {"audit", "purge_regapps", "purge_all", "reset_scales"}) {
        const QString key = QLatin1String(flagName);
        if (args.contains(key) && args.value(key).toBool(false)) {
            requestedAcadFlags.append(key);
        }
    }
    if (explicitEmptyOnly && !requestedAcadFlags.isEmpty()) {
        return makeError(QStringLiteral(
            "Режим mode='%1' автономного ядра AiDwgCore не поддерживает флаги AutoCAD (%2). "
            "Уберите эти флаги для автономной очистки пустых слоёв или задайте mode='full_autocad'.")
                             .arg(modeStr, requestedAcadFlags.join(QStringLiteral(", "))));
    }

    const bool purgeEmptyLayers = args.value(QStringLiteral("purge_empty_layers")).toBool(true);
    const bool requiresAutoCad = forceAutoCad || !requestedAcadFlags.isEmpty();
    if (!requiresAutoCad && !purgeEmptyLayers) {
        return makeError(QStringLiteral("Не выбрана ни одна операция очистки для audit_purge_dwg."));
    }
    if (requiresAutoCad && findAcCoreConsole().isEmpty()) {
        const QString flagDesc = requestedAcadFlags.isEmpty()
            ? QStringLiteral("use_autocad/full_autocad")
            : requestedAcadFlags.join(QStringLiteral(", "));
        return makeError(QStringLiteral(
            "Запрошенные операции AutoCAD (%1) не поддерживаются автономным ядром AiDwgCore, "
            "а AutoCAD Core Console не найден. Для автономной очистки пустых слоёв используйте "
            "mode='empty_layers' (purge_empty_layers=true) без флагов audit/purge_regapps/purge_all/reset_scales.")
                             .arg(flagDesc));
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }
    auto srcCleanupGuard = qScopeGuard([&]() {
        if (cleanup && !srcPath.isEmpty()) QFile::remove(srcPath);
    });

    OwnedDwgOutputTarget outputTarget;
    QString outErr;
    const QString defaultOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, tempDir);
    const bool inPlaceAllowed = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false);
    QString reqOut = args.value("output_path").toString().trimmed();
    if (reqOut.isEmpty() && canInPlaceUpdateDwgSource(args, srcPath, plotId, cleanup)) {
        reqOut = srcPath;
    }
    if (!outputTarget.prepare(srcPath, reqOut, defaultOutDir, tempDir, slug,
                              QStringLiteral("purged"), ext, args.value("_allow_overwrite_existing").toBool(false), outErr,
                              inPlaceAllowed)) {
        return makeError(outErr);
    }
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    const qint64 origSize = QFileInfo(srcPath).size();
    const QString stagePath = outputTarget.stagingPath();

    QJsonObject finalResult;
    bool needsAutoCad = requiresAutoCad || findDwgCoreExe().isEmpty();

    if (!needsAutoCad) {
        // Primary engine: standalone AiDwgCore layer purge & cleanup
        QJsonObject purgeReq{
            {"op", QStringLiteral("fix_layers")},
            {"file_path", QDir::toNativeSeparators(srcPath)},
            {"output_path", QDir::toNativeSeparators(stagePath)},
            {"overwrite_existing", false},
            {"allow_proxy_save", args.value("allow_proxy_save").toBool(false)},
            {"purge_empty_layers", purgeEmptyLayers},
            {"force_bylayer", false}
        };
        forwardBoundaryArgsToDwgCore(args, purgeReq);
        const QJsonObject coreRes = runDwgCore(purgeReq, 60000);
        if (coreRes.value("ok").toBool()) {
            const QJsonObject r = coreRes.value("result").toObject();
            if (r.value("needs_autocad_backend").toBool(false)) {
                needsAutoCad = true;
            } else {
                finalResult = r;
                finalResult.insert(QStringLiteral("mode"), QStringLiteral("empty_layers_only"));
                finalResult.insert(QStringLiteral("engine"), QStringLiteral("AiDwgCore (empty_layers_only)"));
                finalResult.insert("original_size_bytes", origSize);
                finalResult.insert("edited", true);
            }
        } else {
            needsAutoCad = !findAcCoreConsole().isEmpty();
            if (!needsAutoCad) {
                return coreRes;
            }
        }
    }

    if (needsAutoCad) {
        const QString acExe = findAcCoreConsole();
        if (acExe.isEmpty()) {
            return makeError(QStringLiteral(
                "Чертёж содержит прокси-объекты, а AutoCAD на ПК не установлен — полная очистка AUDIT/PURGE для прокси требует AutoCAD."));
        }
        const bool defaultAllFlags = forceAutoCad || requestedAcadFlags.isEmpty();
        QString lisp = QStringLiteral("(setvar \"CMDECHO\" 0)\n");
        QJsonArray executedFlags;
        if (args.value("audit").toBool(defaultAllFlags)) {
            lisp += QStringLiteral("(command \"_AUDIT\" \"_Y\")\n");
            executedFlags.append(QStringLiteral("audit"));
        }
        if (args.value("purge_regapps").toBool(defaultAllFlags)) {
            lisp += QStringLiteral("(command \"_-PURGE\" \"_R\" \"*\" \"_N\")\n");
            executedFlags.append(QStringLiteral("purge_regapps"));
        }
        if (args.value("purge_all").toBool(defaultAllFlags)) {
            lisp += QStringLiteral("(command \"_-PURGE\" \"_A\" \"*\" \"_N\")\n(command \"_-PURGE\" \"_A\" \"*\" \"_N\")\n");
            executedFlags.append(QStringLiteral("purge_all"));
        }
        if (args.value("reset_scales").toBool(defaultAllFlags)) {
            lisp += QStringLiteral("(command \"_-SCALELISTEDIT\" \"_R\" \"_Y\" \"_E\")\n");
            executedFlags.append(QStringLiteral("reset_scales"));
        }

        QString acLog, acErr;
        if (!runAcCoreScript(acExe, srcPath, lisp, stagePath, 120000, &acLog, &acErr, false)) {
            return makeError(acErr);
        }
        finalResult = QJsonObject{
            {"engine", QStringLiteral("AutoCAD Core Console (AUDIT + PURGE + SCALELISTEDIT)")},
            {"mode", QStringLiteral("full_autocad")},
            {"executed_flags", executedFlags},
            {"original_size_bytes", origSize},
            {"edited", true}
        };
    }

    if (AiToolCancellation::isCancelled()) {
        outputTarget.discard();
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    QString committedPath, commitErr;
    if (!outputTarget.commit(committedPath, commitErr)) {
        return makeError(commitErr);
    }
    finalResult.insert("output_path", committedPath);
    if (!outputTarget.backupPath().isEmpty()) {
        finalResult.insert("backup_path", outputTarget.backupPath());
        finalResult.insert("in_place_updated", true);
    }
    finalResult.insert("cleaned_size_bytes", QFileInfo(committedPath).size());
    finalResult.insert("saved", true);
    finalResult.insert("plot_id", plotId);
    finalResult.insert("title", title);

    const QJsonObject up = applyOptionalUpload(committedPath, plotId, args);
    for (auto it = up.constBegin(); it != up.constEnd(); ++it) finalResult.insert(it.key(), it.value());
    return makeOk(finalResult);
}

QJsonObject AiDwgEngine::buildDwgDrawing(const QJsonObject &rawArgs)
{
    QJsonObject args = rawArgs;
    // Support string-serialized JSON spec fallback (immune to strict tool-call validators stripping nested object arrays)
    const QString specJsonStr = !args.value(QStringLiteral("spec_json")).toString().trimmed().isEmpty()
        ? args.value(QStringLiteral("spec_json")).toString().trimmed()
        : args.value(QStringLiteral("drawing_json")).toString().trimmed();
    if (!specJsonStr.isEmpty()) {
        QJsonParseError pe{};
        const QJsonDocument specDoc = QJsonDocument::fromJson(specJsonStr.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !specDoc.isObject()) {
            return makeError(QStringLiteral("Ошибка разбора JSON в параметре spec_json: %1").arg(pe.errorString()));
        }
        const QJsonObject specObj = specDoc.object();
        for (auto it = specObj.constBegin(); it != specObj.constEnd(); ++it) {
            if (!args.contains(it.key()) ||
                (args.value(it.key()).isArray() && args.value(it.key()).toArray().isEmpty()) ||
                (args.value(it.key()).isObject() && args.value(it.key()).toObject().isEmpty())) {
                args.insert(it.key(), it.value());
            }
        }
        args.remove(QStringLiteral("spec_json"));
        args.remove(QStringLiteral("drawing_json"));
    }

    // Unpack cad_diagrams fragment (e.g. directly from frame_beam_2d_3d_fea) seamlessly
    if (args.value(QStringLiteral("cad_diagrams")).isObject()) {
        const QJsonObject diagObj = args.value(QStringLiteral("cad_diagrams")).toObject();
        for (auto it = diagObj.constBegin(); it != diagObj.constEnd(); ++it) {
            if (!args.contains(it.key()) ||
                (args.value(it.key()).isArray() && args.value(it.key()).toArray().isEmpty()) ||
                (args.value(it.key()).isObject() && args.value(it.key()).toObject().isEmpty())) {
                args.insert(it.key(), it.value());
            }
        }
        args.remove(QStringLiteral("cad_diagrams"));
    }

    // Reject completely empty drawing requests immediately instead of generating a blank DWG + blank PNG with score 100!
    auto hasNonEmptyArr = [&](const char *k) { return args.value(QLatin1String(k)).isArray() && !args.value(QLatin1String(k)).toArray().isEmpty(); };
    auto hasNonEmptyObj = [&](const char *k) { return args.value(QLatin1String(k)).isObject() && !args.value(QLatin1String(k)).toObject().isEmpty(); };
    const bool hasAnyContent =
        hasNonEmptyObj("layout_scene") ||
        hasNonEmptyArr("entities") ||
        hasNonEmptyObj("spds_grid") ||
        hasNonEmptyObj("grid") ||
        hasNonEmptyObj("equipment_view") ||
        hasNonEmptyObj("cabinet_view") ||
        hasNonEmptyObj("plan_elements") ||
        hasNonEmptyObj("plan") ||
        hasNonEmptyObj("schematic") ||
        hasNonEmptyObj("schematic_graph") ||
        hasNonEmptyObj("profile") ||
        hasNonEmptyObj("axonometric") ||
        hasNonEmptyObj("detail_assembly") ||
        hasNonEmptyObj("reinforcement") ||
        hasNonEmptyObj("road_corridor") ||
        hasNonEmptyObj("road") ||
        hasNonEmptyObj("steel_truss") ||
        hasNonEmptyObj("truss") ||
        hasNonEmptyObj("cad_script") ||
        hasNonEmptyObj("script") ||
        !args.value(QStringLiteral("cad_script")).toString().trimmed().isEmpty() ||
        !args.value(QStringLiteral("script")).toString().trimmed().isEmpty() ||
        hasNonEmptyObj("general_data") ||
        hasNonEmptyArr("macros") ||
        hasNonEmptyArr("tables") ||
        hasNonEmptyObj("gost_table") ||
        hasNonEmptyArr("blocks") ||
        hasNonEmptyObj("gost_sheet") ||
        hasNonEmptyObj("sheet") ||
        hasNonEmptyObj("sheet_spec") ||
        hasNonEmptyArr("sheets") ||
        hasNonEmptyArr("xrefs") ||
        !args.value(QStringLiteral("template_path")).toString().trimmed().isEmpty() ||
        args.value(QStringLiteral("template_plot_id")).toInt(0) > 0;
    if (!hasAnyContent) {
        return makeError(QStringLiteral(
            "build_dwg_drawing вызван БЕЗ геометрии (не переданы cad_script, entities, equipment_view, plan_elements, spds_grid, "
            "schematic, profile, road_corridor, steel_truss, tables или gost_sheet). Пустой чертёж не создавался. "
            "⚠️ Если шлюз провайдера вырезал вложенные JSON-объекты (plan_elements / road_corridor / steel_truss / gost_sheet) из аргументов — "
            "передайте ВСЮ спецификацию одной JSON-строкой в параметре `spec_json` "
            "(напр.: spec_json: '{\"road_corridor\":{...},\"gost_sheet\":{...}}') ИЛИ используйте строковый параметр `cad_script`!"));
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QString outPath = args.value("output_path").toString().trimmed();
    if (outPath.isEmpty()) {
        QString rawSlug = args.value("code").toString().trimmed();
        if (rawSlug.isEmpty()) rawSlug = args.value("name").toString().trimmed();
        if (rawSlug.isEmpty()) rawSlug = args.value("gost_sheet").toObject().value("code").toString().trimmed();
        if (rawSlug.isEmpty()) rawSlug = args.value("gost_sheet").toObject().value("name").toString().trimmed();
        if (rawSlug.isEmpty() && args.value("sheet").isObject()) rawSlug = args.value("sheet").toObject().value("code").toString().trimmed();
        if (rawSlug.isEmpty() && args.value("sheet").isObject()) rawSlug = args.value("sheet").toObject().value("name").toString().trimmed();
        if (rawSlug.isEmpty()) rawSlug = args.value("sheet_spec").toObject().value("code").toString().trimmed();
        if (rawSlug.isEmpty()) rawSlug = args.value("sheet_spec").toObject().value("name").toString().trimmed();
        const QString slug = sanitizeDwgSlug(rawSlug, QStringLiteral("Чертеж"));
        QString ext = args.value("format").toString().trimmed().toLower();
        if (ext != QStringLiteral("dxf")) ext = QStringLiteral("dwg");
        outPath = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, tempDir)
                + QStringLiteral("%1_%2.%3").arg(slug, uid, ext);
    }

    // Optional template_plot_id (if invoked synchronously outside prepareBackgroundTool)
    QString tplPath = args.value("template_path").toString().trimmed();
    QString downloadedTpl;
    const int tplPlotId = args.value("template_plot_id").toInt(0);
    if (tplPath.isEmpty() && tplPlotId > 0) {
        downloadedTpl = tempDir + QStringLiteral("dwg_tpl_%1_%2.dwg").arg(uid).arg(tplPlotId);
        QString dlErr;
        if (!AiHostRegistry::host()->downloadDocumentFile(tplPlotId, downloadedTpl, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать шаблон DWG #%1.").arg(tplPlotId) : dlErr);
        }
        tplPath = downloadedTpl;
    }

    // Optional library_plot_id for corporate block catalog import
    QString libPath = args.value(QStringLiteral("library_path")).toString().trimmed();
    QString downloadedLib;
    const int libPlotId = args.value(QStringLiteral("library_plot_id")).toInt(0);
    if (libPath.isEmpty() && libPlotId > 0) {
        downloadedLib = tempDir + QStringLiteral("dwg_lib_%1_%2.dwg").arg(uid).arg(libPlotId);
        QString dlErr;
        if (!AiHostRegistry::host()->downloadDocumentFile(libPlotId, downloadedLib, &dlErr)) {
            if (!downloadedTpl.isEmpty()) QFile::remove(downloadedTpl);
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать библиотеку блоков DWG #%1.").arg(libPlotId) : dlErr);
        }
        libPath = downloadedLib;
    }

    const bool inPlaceBuild = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false)
                              && QFileInfo::exists(outPath);
    const QString outExt = QFileInfo(outPath).suffix().isEmpty() ? QStringLiteral("dwg") : QFileInfo(outPath).suffix().toLower();
    const QString coreOutPath = inPlaceBuild
        ? (tempDir + QStringLiteral(".aidwg_build_stage_%1.%2").arg(uid, outExt))
        : outPath;
    auto stageCleanup = qScopeGuard([&]() {
        if (inPlaceBuild && !coreOutPath.isEmpty() && QFileInfo::exists(coreOutPath)) {
            QFile::remove(coreOutPath);
        }
    });

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), QStringLiteral("build_drawing"));
    req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(coreOutPath));
    if (!tplPath.isEmpty()) {
        req.insert(QStringLiteral("template_path"), QDir::toNativeSeparators(tplPath));
    }
    if (!libPath.isEmpty()) {
        req.insert(QStringLiteral("library_path"), QDir::toNativeSeparators(libPath));
    }

    QString profileErr;
    if (!resolveAndApplyStandardProfile(args, req, &profileErr)) {
        if (!downloadedTpl.isEmpty()) QFile::remove(downloadedTpl);
        if (!downloadedLib.isEmpty()) QFile::remove(downloadedLib);
        return makeError(profileErr);
    }

    // Auto-enrich sheet / gost_sheet with top-level document card fields when requested
    const bool wantGostSheet = args.contains(QStringLiteral("gost_sheet")) ||
                               args.value(QStringLiteral("sheet")).isObject() ||
                               args.contains(QStringLiteral("sheet_spec")) ||
                               args.value(QStringLiteral("include_gost_sheet")).toBool(false) ||
                               !args.value(QStringLiteral("paper_format")).toString().trimmed().isEmpty();
    if (wantGostSheet && !args.contains(QStringLiteral("sheets"))) {
        QJsonObject gs = args.value(QStringLiteral("gost_sheet")).toObject();
        if (gs.isEmpty() && args.value(QStringLiteral("sheet")).isObject()) {
            gs = args.value(QStringLiteral("sheet")).toObject();
        }
        if (gs.isEmpty()) gs = args.value(QStringLiteral("sheet_spec")).toObject();
        auto propagate = [&](const QString &dstKey, const QString &srcKey) {
            if (gs.value(dstKey).toString().trimmed().isEmpty() && !args.value(srcKey).toString().trimmed().isEmpty()) {
                gs.insert(dstKey, args.value(srcKey).toString().trimmed());
            }
        };
        propagate(QStringLiteral("format"), QStringLiteral("paper_format"));
        propagate(QStringLiteral("code"), QStringLiteral("code"));
        propagate(QStringLiteral("sheet"), QStringLiteral("sheet"));
        propagate(QStringLiteral("sheet"), QStringLiteral("sheet_num"));
        propagate(QStringLiteral("stage"), QStringLiteral("stage"));
        propagate(QStringLiteral("building_name"), QStringLiteral("name_top"));
        propagate(QStringLiteral("drawing_title"), QStringLiteral("name"));
        propagate(QStringLiteral("drawing_title"), QStringLiteral("title"));
        propagate(QStringLiteral("project_name"), QStringLiteral("project_name"));
        propagate(QStringLiteral("organization"), QStringLiteral("organization"));
        propagate(QStringLiteral("gip"), QStringLiteral("gip"));
        if (!gs.contains(QStringLiteral("standard_profile")) && req.contains(QStringLiteral("standard_profile"))) {
            gs.insert(QStringLiteral("standard_profile"), req.value(QStringLiteral("standard_profile")));
        }
        req.insert(QStringLiteral("gost_sheet"), gs);
    }

    const bool renderPreview = args.value(QStringLiteral("also_render_preview")).toBool(
        args.value(QStringLiteral("also_render_png")).toBool(true));
    const QString previewDir = tempDir + QStringLiteral("dwg_build_vis_%1").arg(uid);
    const int renderMaxPx = qBound(1000, args.value(QStringLiteral("max_px")).toInt(3200), 3200);
    if (renderPreview) {
        QDir().mkpath(previewDir);
        req.insert(QStringLiteral("also_render_png"), true);
        req.insert(QStringLiteral("render_output_dir"), QDir::toNativeSeparators(previewDir));
        req.insert(QStringLiteral("render_max_px"), renderMaxPx);
        req.insert(QStringLiteral("render_max_layouts"), 24);
    }

    const QJsonObject resp = runDwgCore(req, 90000);
    if (!downloadedTpl.isEmpty()) QFile::remove(downloadedTpl);
    if (!downloadedLib.isEmpty()) QFile::remove(downloadedLib);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    if (!resObj.value(QStringLiteral("created")).toBool(true)) {
        const QString scErr = resObj.value(QStringLiteral("script_error")).toString().trimmed();
        if (!scErr.isEmpty()) {
            QStringList logs;
            for (const QJsonValue &lv : resObj.value(QStringLiteral("script_log")).toArray()) {
                logs << lv.toString();
            }
            const QString logTail = logs.isEmpty()
                ? QString()
                : QStringLiteral(" Лог до ошибки: %1.").arg(logs.join(QStringLiteral(" | ")));
            return makeError(QStringLiteral(
                "Ошибка выполнения cad_script: %1.%2 Исправьте указанную строку скрипта и повторите вызов build_dwg_drawing.")
                .arg(scErr, logTail));
        }
        const QString reason = resObj.value(QStringLiteral("reason")).toString().trimmed();
        if (!reason.isEmpty()) {
            return makeError(reason);
        }
    }
    const int createdCnt = resObj.value(QStringLiteral("created_entities_count")).toInt(0);
    const int modelCnt = resObj.value(QStringLiteral("model_entities_count")).toInt(0);
    const int sheetsCnt = resObj.value(QStringLiteral("sheets_created")).toArray().size();
    if (createdCnt == 0 && modelCnt == 0 && sheetsCnt == 0 && tplPath.isEmpty() &&
        !hasNonEmptyArr("blocks") && !hasNonEmptyArr("xrefs")) {
        QStringList warns;
        for (const QJsonValue &wv : resObj.value(QStringLiteral("builder_warnings")).toArray()) {
            warns << wv.toString();
        }
        for (const QJsonValue &wv : resObj.value(QStringLiteral("parser_warnings")).toArray()) {
            warns << wv.toString();
        }
        return makeError(QStringLiteral(
            "Чертёж получился пустым (0 созданных объектов и 0 листов). %1"
            "Проверьте формат примитивов entities (line: p1/p2, rect: p1/p2, polyline: points, circle: center/radius) "
            "или передайте спецификацию строкой в spec_json.")
            .arg(warns.isEmpty() ? QString() : QStringLiteral("Предупреждения ядра: %1. ").arg(warns.join(QStringLiteral("; ")))));
    }
    if (inPlaceBuild) {
        if (!QFileInfo::exists(coreOutPath) || QFileInfo(coreOutPath).size() <= 0) {
            return makeError(QStringLiteral("Построение DWG не создало непустой файл; существующий чертёж не изменён."));
        }
        QString bErr;
        const QString bkDir = QDir(tempDir).filePath(QStringLiteral(".aicore_backups"));
        const QString bk = AiFileBoundaryPolicy::createBackupCopy(outPath, bkDir, &bErr);
        if (bk.isEmpty()) {
            return makeError(bErr.isEmpty() ? QStringLiteral("Не удалось создать резервную копию перед заменой DWG.") : bErr);
        }
        QString mvErr;
        if (!AiFileBoundaryPolicy::atomicReplaceFile(coreOutPath, outPath, true, &mvErr)) {
            return makeError(mvErr);
        }
        resObj.insert(QStringLiteral("backup_path"), bk);
        resObj.insert(QStringLiteral("in_place_updated"), true);
    }
    resObj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outPath));

    // Attach rendered sheets to _vision_images so Vision models self-verify immediately!
    if (renderPreview && resObj.value(QStringLiteral("rendered_images")).isArray()) {
        const QJsonArray renderedImgs = resObj.value(QStringLiteral("rendered_images")).toArray();
        bool hasPaperLayout = false;
        for (const QJsonValue &iv : renderedImgs) {
            const QString lay = iv.toObject().value(QStringLiteral("layout")).toString().trimmed();
            if (!lay.isEmpty() && lay.compare(QStringLiteral("Model"), Qt::CaseInsensitive) != 0) {
                hasPaperLayout = true;
                break;
            }
        }

        QJsonArray visionImages;
        const int visionMaxPx = qMin(renderMaxPx, 1400);
        for (const QJsonValue &iv : renderedImgs) {
            if (visionImages.size() >= 6) break;
            const QJsonObject im = iv.toObject();
            const QString imgPath = im.value(QStringLiteral("image_path")).toString();
            const QString lay = im.value(QStringLiteral("layout")).toString().trimmed();
            if (hasPaperLayout && lay.compare(QStringLiteral("Model"), Qt::CaseInsensitive) == 0) {
                continue; // Paper Space sheets already frame Model Space cleanly; avoid duplicate Vision image
            }
            const QString dataUrl = encodeFileToJpegDataUrl(imgPath, visionMaxPx, 80);
            if (!dataUrl.isEmpty()) {
                visionImages.append(QJsonObject{
                    {QStringLiteral("label"), QStringLiteral("Созданный чертёж — лист %1").arg(lay)},
                    {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                    {QStringLiteral("data_url"), dataUrl}
                });
            }
        }
        const QJsonArray buildTopIssues = resObj.value(QStringLiteral("quality_report")).toObject()
            .value(QStringLiteral("top_issues")).toArray();
        QJsonArray autoZoomMeta;
        appendAutoZoomIssueCrops(outPath, args, buildTopIssues, previewDir, QStringLiteral("build"), visionImages, autoZoomMeta);
        if (!autoZoomMeta.isEmpty()) {
            resObj.insert(QStringLiteral("auto_zoom_issues"), autoZoomMeta);
        }
        if (!visionImages.isEmpty()) {
            resObj.insert(QStringLiteral("_vision_images"), visionImages);
        }
    }

    QJsonObject upArgs = args;
    if (upArgs.value(QStringLiteral("target_project_id")).toInt(0) <= 0 &&
        upArgs.value(QStringLiteral("project_id")).toInt(0) > 0) {
        upArgs.insert(QStringLiteral("target_project_id"), upArgs.value(QStringLiteral("project_id")).toInt());
    }
    const QJsonObject up = applyOptionalUpload(outPath, 0, upArgs);
    for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
        resObj.insert(it.key(), it.value());
    }

    return makeOk(resObj);
}

QJsonObject AiDwgEngine::modifyDwgGeometry(const QJsonObject &args)
{
    QJsonArray operations = args.value(QStringLiteral("operations")).toArray();
    const QString inlineScript = args.value(QStringLiteral("cad_script")).toString().trimmed();
    if (!operations.isEmpty() && !inlineScript.isEmpty()) {
        return makeError(QStringLiteral(
            "Укажите либо operations, либо cad_script. Для последовательного исполнения используйте run_script внутри operations."));
    }

    // Shortcut routing: allow cleanup_geometry or add_revision_clouds via modify_dwg_geometry
    const QString topAction = args.value(QStringLiteral("action")).toString().trimmed().toLower();
    if (topAction == QStringLiteral("cleanup") || topAction == QStringLiteral("cleanup_geometry") ||
        args.contains(QStringLiteral("cleanup_operations"))) {
        QJsonObject cleanArgs = args;
        if (args.contains(QStringLiteral("cleanup_operations"))) {
            cleanArgs.insert(QStringLiteral("operations"), args.value(QStringLiteral("cleanup_operations")));
        }
        return cleanupDwgGeometry(cleanArgs);
    }
    if (topAction == QStringLiteral("add_revision_clouds") || topAction == QStringLiteral("revision_clouds")) {
        QJsonObject diffArgs = args;
        diffArgs.insert(QStringLiteral("add_revision_clouds"), true);
        diffArgs.insert(QStringLiteral("render_diff_png"), false);
        return diffDwgDrawings(diffArgs);
    }
    if (topAction == QStringLiteral("auto_dimension") || topAction == QStringLiteral("auto_dimension_drawing") ||
        topAction == QStringLiteral("auto_sheet")) {
        QJsonObject adArgs = args;
        if (topAction == QStringLiteral("auto_sheet")) {
            adArgs.insert(QStringLiteral("auto_sheet"), true);
            if (!adArgs.contains(QStringLiteral("add_dimensions"))) {
                adArgs.insert(QStringLiteral("add_dimensions"), false);
            }
        }
        return autoDimensionDwg(adArgs);
    }

    // W3-09: stateful edit session actions (checkpoint/undo/redo/session_history/close)
    const QString sessionId = args.value(QStringLiteral("session_id")).toString().trimmed();
    QString sessionAction = args.value(QStringLiteral("session_action")).toString().trimmed().toLower();
    if (sessionAction.isEmpty() && !sessionId.isEmpty() &&
        (topAction == QStringLiteral("checkpoint") || topAction == QStringLiteral("undo") ||
         topAction == QStringLiteral("redo") || topAction == QStringLiteral("session_history") ||
         topAction == QStringLiteral("history") || topAction == QStringLiteral("close") ||
         topAction == QStringLiteral("session_close"))) {
        sessionAction = topAction;
    }
    const bool isReadOnlySessionAction = !sessionId.isEmpty() &&
        (sessionAction == QStringLiteral("checkpoint") ||
         sessionAction == QStringLiteral("session_history") ||
         sessionAction == QStringLiteral("history") ||
         sessionAction == QStringLiteral("close") ||
         sessionAction == QStringLiteral("session_close"));
    const bool isUndoRedoAction = !sessionId.isEmpty() &&
        (sessionAction == QStringLiteral("undo") || sessionAction == QStringLiteral("redo"));
    if (isReadOnlySessionAction) {
        QJsonObject sessReq{
            {QStringLiteral("op"), QStringLiteral("modify_geometry")},
            {QStringLiteral("session_id"), sessionId},
            {QStringLiteral("session_action"), sessionAction}
        };
        if (args.contains(QStringLiteral("checkpoint_label"))) {
            sessReq.insert(QStringLiteral("checkpoint_label"), args.value(QStringLiteral("checkpoint_label")));
        }
        const QString rawFile = args.value(QStringLiteral("file_path")).toString().trimmed();
        if (!rawFile.isEmpty()) {
            sessReq.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(rawFile));
        }
        if (args.contains(QStringLiteral("allow_proxy_save"))) {
            sessReq.insert(QStringLiteral("allow_proxy_save"), args.value(QStringLiteral("allow_proxy_save")));
        }
        forwardBoundaryArgsToDwgCore(args, sessReq);
        return runDwgCore(sessReq, 60000);
    }

    if (operations.isEmpty() && !inlineScript.isEmpty()) {
        operations.append(QJsonObject{
            {QStringLiteral("action"), QStringLiteral("run_script")},
            {QStringLiteral("code"), inlineScript},
            {QStringLiteral("layout"), args.value(QStringLiteral("layout")).toString()}
        });
    }
    if (operations.isEmpty() && !isUndoRedoAction) {
        return makeError(QStringLiteral("Укажите непустой массив operations (или параметр cad_script) для геометрической правки чертежа."));
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }
    auto srcCleanupGuard = qScopeGuard([&]() {
        if (cleanup && !srcPath.isEmpty()) QFile::remove(srcPath);
    });

    OwnedDwgOutputTarget outputTarget;
    QString outErr;
    const QString defaultOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, tempDir);
    const bool inPlaceAllowed = args.value(QStringLiteral("_allow_transactional_in_place")).toBool(false);
    QString reqOut = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (reqOut.isEmpty() && canInPlaceUpdateDwgSource(args, srcPath, plotId, cleanup)) {
        reqOut = srcPath;
    }
    if (!outputTarget.prepare(srcPath, reqOut, defaultOutDir, tempDir, slug,
                              QStringLiteral("geom"), ext, args.value(QStringLiteral("_allow_overwrite_existing")).toBool(false), outErr,
                              inPlaceAllowed)) {
        return makeError(outErr);
    }
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    const QString stagePath = outputTarget.stagingPath();

    QString modLibPath = args.value(QStringLiteral("library_path")).toString().trimmed();
    QString downloadedModLib;
    auto modLibCleanupGuard = qScopeGuard([&]() {
        if (!downloadedModLib.isEmpty()) QFile::remove(downloadedModLib);
    });
    const int modLibPlotId = args.value(QStringLiteral("library_plot_id")).toInt(0);
    if (modLibPath.isEmpty() && modLibPlotId > 0) {
        downloadedModLib = tempDir + QStringLiteral("dwg_modlib_%1_%2.dwg").arg(uid).arg(modLibPlotId);
        if (AiHostRegistry::host()->downloadDocumentFile(modLibPlotId, downloadedModLib)) {
            modLibPath = downloadedModLib;
        }
    }

    QJsonObject modReq{
        {QStringLiteral("op"), QStringLiteral("modify_geometry")},
        {QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath)},
        {QStringLiteral("output_path"), QDir::toNativeSeparators(stagePath)},
        {QStringLiteral("overwrite_existing"), false},
        {QStringLiteral("allow_proxy_save"), args.value(QStringLiteral("allow_proxy_save")).toBool(false)},
        {QStringLiteral("scale"), args.value(QStringLiteral("scale")).toVariant().toString()},
        {QStringLiteral("auto_resolve_overlaps"), args.value(QStringLiteral("auto_resolve_overlaps")).toBool(false)},
        {QStringLiteral("operations"), operations}
    };
    if (!sessionId.isEmpty()) {
        modReq.insert(QStringLiteral("session_id"), sessionId);
        if (!sessionAction.isEmpty()) {
            modReq.insert(QStringLiteral("session_action"), sessionAction);
        }
        if (args.contains(QStringLiteral("checkpoint_label"))) {
            modReq.insert(QStringLiteral("checkpoint_label"), args.value(QStringLiteral("checkpoint_label")));
        }
    }
    if (args.contains(QStringLiteral("xref_map"))) modReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
    if (args.contains(QStringLiteral("datums"))) modReq.insert(QStringLiteral("datums"), args.value(QStringLiteral("datums")));
    if (args.contains(QStringLiteral("strict_anchors"))) modReq.insert(QStringLiteral("strict_anchors"), args.value(QStringLiteral("strict_anchors")));
    if (!modLibPath.isEmpty()) modReq.insert(QStringLiteral("library_path"), QDir::toNativeSeparators(modLibPath));
    if (args.contains(QStringLiteral("library_paths"))) modReq.insert(QStringLiteral("library_paths"), args.value(QStringLiteral("library_paths")));
    forwardBoundaryArgsToDwgCore(args, modReq);
    const QJsonObject coreRes = runDwgCore(modReq, 75000);

    if (!coreRes.value(QStringLiteral("ok")).toBool()) {
        return coreRes;
    }

    QJsonObject finalResult = coreRes.value(QStringLiteral("result")).toObject();
    if (finalResult.value(QStringLiteral("needs_autocad_backend")).toBool(false)) {
        return makeError(QStringLiteral(
            "В чертеже обнаружены прокси-объекты (СПДС/Civil 3D/таблицы). "
            "Чтобы не повредить прокси при геометрической правке через автономное ядро, повторите вызов с allow_proxy_save=true "
            "(в Режиме плана черновик сохранится локально для безопасной проверки перед загрузкой %1).")
            .arg(AiHostRegistry::identity().storageLabelAcc));
    }

    finalResult.insert(QStringLiteral("plot_id"), plotId);
    finalResult.insert(QStringLiteral("title"), title);

    // CAD-01 defense-in-depth: never commit/publish if dwg_core reported unverified save
    // or critical writer diagnostics (e.g. Writer Error / Invalid entity / dropped object).
    const QJsonArray parserWarnings = finalResult.value(QStringLiteral("parser_warnings")).toArray();
    QString criticalWriteWarning;
    for (const QJsonValue &wv : parserWarnings) {
        const QString ws = wv.toString();
        const QString wl = ws.toLower();
        if (wl.contains(QLatin1String("writer error:")) ||
            (wl.contains(QLatin1String("writer warning:")) &&
             (wl.contains(QLatin1String("invalid entity")) ||
              wl.contains(QLatin1String("invalid object")) ||
              wl.contains(QLatin1String("cannot write")) ||
              wl.contains(QLatin1String("failed to write")) ||
              wl.contains(QLatin1String("not written")) ||
              wl.contains(QLatin1String("dropped"))))) {
            criticalWriteWarning = ws;
            break;
        }
    }
    if (!criticalWriteWarning.isEmpty() ||
        (finalResult.contains(QStringLiteral("save_verified")) &&
         !finalResult.value(QStringLiteral("save_verified")).toBool(false))) {
        outputTarget.discard();
        return makeError(QStringLiteral(
            "Запись DWG заблокирована проверкой сохранности (%1). Исходный и целевой файлы не изменены.")
            .arg(criticalWriteWarning.isEmpty() ? QStringLiteral("save_verified=false") : criticalWriteWarning));
    }

    if (!finalResult.value(QStringLiteral("builder_warnings")).toArray().isEmpty()) {
        finalResult.insert(QStringLiteral("complete"), false);
        finalResult.insert(QStringLiteral("partial_execution"), true);
    }

    // Do NOT stage/upload/preview an unchanged DWG when 0 actual geometric changes were applied!
    if (finalResult.value(QStringLiteral("no_effective_changes")).toBool(false) ||
        !finalResult.value(QStringLiteral("saved")).toBool(true)) {
        outputTarget.discard();
        finalResult.insert(QStringLiteral("output_path"), QString());
        finalResult.insert(QStringLiteral("edited"), false);
        finalResult.insert(QStringLiteral("saved"), false);
        finalResult.insert(QStringLiteral("no_effective_changes"), true);
        finalResult.insert(QStringLiteral("staged_for_review"), false);
        finalResult.insert(QStringLiteral("db_modified"), false);
        return makeOk(finalResult);
    }

    if (AiToolCancellation::isCancelled()) {
        outputTarget.discard();
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    if (args.value(QStringLiteral("auto_sheet")).toBool(false)) {
        const QString stageSheetPath = tempDir + QStringLiteral("dwg_mod_sheet_%1.%2").arg(uid, ext);
        QJsonObject sheetReq{
            {QStringLiteral("op"), QStringLiteral("auto_dimension_drawing")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(stagePath)},
            {QStringLiteral("output_path"), QDir::toNativeSeparators(stageSheetPath)},
            {QStringLiteral("auto_sheet"), true},
            {QStringLiteral("add_dimensions"), false}
        };
        for (const QString &k : {QStringLiteral("scale"), QStringLiteral("sheet"), QStringLiteral("format"),
                                 QStringLiteral("orientation"), QStringLiteral("allow_proxy_save")}) {
            if (args.contains(k)) sheetReq.insert(k, args.value(k));
        }
        forwardBoundaryArgsToDwgCore(args, sheetReq);
        const QJsonObject sheetResp = runDwgCore(sheetReq, 75000);
        if (sheetResp.value(QStringLiteral("ok")).toBool(false) &&
            QFileInfo::exists(stageSheetPath) && QFileInfo(stageSheetPath).size() > 0) {
            QFile::remove(stagePath);
            if (QFile::rename(stageSheetPath, stagePath) ||
                (QFile::copy(stageSheetPath, stagePath) && QFile::remove(stageSheetPath))) {
                const QJsonObject sRes = sheetResp.value(QStringLiteral("result")).toObject();
                finalResult.insert(QStringLiteral("auto_sheet_applied"), true);
                for (const QString &k : {QStringLiteral("auto_sheet_created"), QStringLiteral("sheet_layout"),
                                         QStringLiteral("viewport_scale")}) {
                    if (sRes.contains(k)) finalResult.insert(k, sRes.value(k));
                }
            } else {
                QFile::remove(stageSheetPath);
                finalResult.insert(QStringLiteral("auto_sheet_warning"),
                                   QStringLiteral("Не удалось заменить временный DWG результатом auto_sheet."));
            }
        } else {
            QFile::remove(stageSheetPath);
            finalResult.insert(QStringLiteral("auto_sheet_warning"),
                               sheetResp.value(QStringLiteral("error")).toString(
                                   QStringLiteral("auto_sheet завершился без обновления листа.")));
        }
    }

    QString resolvedPreviewLayout = args.value(QStringLiteral("preview_layout")).toString().trimmed();
    if (resolvedPreviewLayout.isEmpty()) {
        resolvedPreviewLayout = finalResult.value(QStringLiteral("changed_layout")).toString().trimmed();
    }
    if (resolvedPreviewLayout.isEmpty()) {
        QSet<QString> opLayouts;
        for (const QJsonValue &ov : operations) {
            const QString ol = ov.toObject().value(QStringLiteral("layout")).toString().trimmed();
            if (!ol.isEmpty()) opLayouts.insert(ol);
        }
        if (opLayouts.size() == 1) {
            resolvedPreviewLayout = *opLayouts.constBegin();
        } else if (!args.value(QStringLiteral("layout")).toString().trimmed().isEmpty()) {
            resolvedPreviewLayout = args.value(QStringLiteral("layout")).toString().trimmed();
        } else {
            resolvedPreviewLayout = QStringLiteral("Model");
        }
    }

    QString visDir;
    if (args.value(QStringLiteral("also_render_preview")).toBool(true)) {
        visDir = tempDir + QStringLiteral("dwg_mod_vis_%1").arg(uid);
        QDir().mkpath(visDir);
        const int renderMaxPx = qBound(1000, args.value(QStringLiteral("max_px")).toInt(3200), 3200);
        const int visionMaxPx = qMin(renderMaxPx, 1800);
        const bool highlightChanged = args.value(QStringLiteral("highlight_changes")).toBool(true);
        QJsonArray changedHighlightArr;
        if (highlightChanged) {
            const QJsonArray srcChanged = finalResult.value(QStringLiteral("changed_handles")).isArray()
                ? finalResult.value(QStringLiteral("changed_handles")).toArray()
                : finalResult.value(QStringLiteral("added_handles")).toArray();
            for (int hi = 0; hi < srcChanged.size() && hi < 40; ++hi) {
                changedHighlightArr.append(srcChanged.at(hi));
            }
        }
        const bool hasPreviewRegion = (args.value(QStringLiteral("preview_bbox")).isArray() &&
                                       args.value(QStringLiteral("preview_bbox")).toArray().size() >= 4) ||
                                      (args.value(QStringLiteral("preview_center")).isArray() &&
                                       args.value(QStringLiteral("preview_center")).toArray().size() >= 2);
        if (hasPreviewRegion) {
            const QString regPng = visDir + QStringLiteral("/dwg_mod_region.png");
            QJsonObject regReq{
                {QStringLiteral("op"), QStringLiteral("render_region")},
                {QStringLiteral("file_path"), QDir::toNativeSeparators(stagePath)},
                {QStringLiteral("layout"), resolvedPreviewLayout},
                {QStringLiteral("output_path"), QDir::toNativeSeparators(regPng)},
                {QStringLiteral("show_grid"), args.value(QStringLiteral("preview_show_grid")).toBool(true)},
                {QStringLiteral("show_handles"), args.value(QStringLiteral("preview_show_handles")).toBool(true)},
                {QStringLiteral("max_px"), qMin(renderMaxPx, 2200)}
            };
            if (!changedHighlightArr.isEmpty()) regReq.insert(QStringLiteral("highlight_handles"), changedHighlightArr);
            if (args.contains(QStringLiteral("preview_bbox"))) regReq.insert(QStringLiteral("bbox"), args.value(QStringLiteral("preview_bbox")));
            if (args.contains(QStringLiteral("preview_center"))) regReq.insert(QStringLiteral("center"), args.value(QStringLiteral("preview_center")));
            if (args.contains(QStringLiteral("preview_radius"))) regReq.insert(QStringLiteral("radius"), args.value(QStringLiteral("preview_radius")));
            if (args.contains(QStringLiteral("xref_map"))) regReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
            if (args.contains(QStringLiteral("xref_fade"))) regReq.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
            if (args.contains(QStringLiteral("plot_style"))) regReq.insert(QStringLiteral("plot_style"), args.value(QStringLiteral("plot_style")));
            if (args.contains(QStringLiteral("plot_style_path"))) regReq.insert(QStringLiteral("plot_style_path"), resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
            const QJsonObject renResp = runDwgCore(regReq, 45000);
            if (renResp.value(QStringLiteral("ok")).toBool()) {
                const QJsonObject rr = renResp.value(QStringLiteral("result")).toObject();
                finalResult.insert(QStringLiteral("preview_layout_used"), rr.value(QStringLiteral("layout")).toString(resolvedPreviewLayout));
                finalResult.insert(QStringLiteral("render_complete"), rr.value(QStringLiteral("complete")).toBool(true));
                finalResult.insert(QStringLiteral("render_limit_reached"), rr.value(QStringLiteral("limit_reached")).toBool(false));
                finalResult.insert(QStringLiteral("render_skipped_count"), rr.value(QStringLiteral("skipped_count")).toInt(0));
                const QString imgPath = rr.value(QStringLiteral("image_path")).toString();
                if (!imgPath.isEmpty()) {
                    finalResult.insert(QStringLiteral("preview_region_image_path"), imgPath);
                    finalResult.insert(QStringLiteral("rendered_images"), QJsonArray{rr});
                    const QString dataUrl = encodeFileToJpegDataUrl(imgPath, visionMaxPx, 88);
                    QJsonArray regVisionImages;
                    if (!dataUrl.isEmpty()) {
                        regVisionImages.append(QJsonObject{
                            {QStringLiteral("label"), QStringLiteral("После правки (фрагмент, новые объекты подсвечены) — %1").arg(rr.value(QStringLiteral("layout")).toString())},
                            {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                            {QStringLiteral("data_url"), dataUrl}
                        });
                    }
                    const QJsonArray modTopIssues = finalResult.value(QStringLiteral("quality_report")).toObject()
                        .value(QStringLiteral("top_issues")).toArray();
                    QJsonArray autoZoomMeta;
                    appendAutoZoomIssueCrops(stagePath, args, modTopIssues, visDir, QStringLiteral("mod"), regVisionImages, autoZoomMeta);
                    if (!autoZoomMeta.isEmpty()) {
                        finalResult.insert(QStringLiteral("auto_zoom_issues"), autoZoomMeta);
                    }
                    if (!regVisionImages.isEmpty()) {
                        finalResult.insert(QStringLiteral("_vision_images"), regVisionImages);
                    }
                }
            }
        } else {
            QJsonObject renReq{
                {QStringLiteral("op"), QStringLiteral("render")},
                {QStringLiteral("file_path"), QDir::toNativeSeparators(stagePath)},
                {QStringLiteral("layout"), args.value(QStringLiteral("preview_layout")).toString()},
                {QStringLiteral("output_dir"), QDir::toNativeSeparators(visDir)},
                {QStringLiteral("max_px"), renderMaxPx},
                {QStringLiteral("max_layouts"), 12}
            };
            if (!changedHighlightArr.isEmpty()) renReq.insert(QStringLiteral("highlight_handles"), changedHighlightArr);
            if (args.contains(QStringLiteral("xref_map"))) renReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
            if (args.contains(QStringLiteral("xref_fade"))) renReq.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
            if (args.contains(QStringLiteral("plot_style"))) renReq.insert(QStringLiteral("plot_style"), args.value(QStringLiteral("plot_style")));
            if (args.contains(QStringLiteral("plot_style_path"))) renReq.insert(QStringLiteral("plot_style_path"), resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
            const QJsonObject renResp = runDwgCore(renReq, 45000);
            QJsonArray visionImages;
            if (renResp.value(QStringLiteral("ok")).toBool()) {
                const QJsonObject renRoot = renResp.value(QStringLiteral("result")).toObject();
                finalResult.insert(QStringLiteral("render_complete"), renRoot.value(QStringLiteral("complete")).toBool(true));
                finalResult.insert(QStringLiteral("render_limit_reached"), renRoot.value(QStringLiteral("limit_reached")).toBool(false));
                finalResult.insert(QStringLiteral("render_skipped_count"), renRoot.value(QStringLiteral("skipped_count")).toInt(0));
                const QJsonArray renImages = renRoot.value(QStringLiteral("images")).toArray();
                if (!renImages.isEmpty()) {
                    finalResult.insert(QStringLiteral("rendered_images"), renImages);
                }
                for (const QJsonValue &iv : renImages) {
                    const QJsonObject im = iv.toObject();
                    const QString dataUrl = encodeFileToJpegDataUrl(im.value(QStringLiteral("image_path")).toString(), visionMaxPx, 86);
                    if (!dataUrl.isEmpty()) {
                        visionImages.append(QJsonObject{
                            {QStringLiteral("label"), QStringLiteral("После правки — %1").arg(im.value(QStringLiteral("layout")).toString())},
                            {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                            {QStringLiteral("data_url"), dataUrl}
                        });
                    }
                }
            }

            // Auto-render a zoomed HD crop around `changed_bbox` matching `resolvedPreviewLayout`
            // (so PaperSpace edits render PaperSpace instead of being hardcoded to Model!)
            const QJsonArray cb = finalResult.value(QStringLiteral("changed_bbox")).toArray();
            if (cb.size() >= 4 && !AiToolCancellation::isCancelled()) {
                const double x1 = cb.at(0).toDouble(), y1 = cb.at(1).toDouble();
                const double x2 = cb.at(2).toDouble(), y2 = cb.at(3).toDouble();
                const double dx = std::abs(x2 - x1), dy = std::abs(y2 - y1);
                if (dx > 1e-4 || dy > 1e-4) {
                    const double span = qMax(dx, dy);
                    const double pad = qMax(span * 0.45, 0.5);
                    const QString autoCropPng = visDir + QStringLiteral("/dwg_mod_changed_zoom.png");
                    QJsonObject zReq{
                        {QStringLiteral("op"), QStringLiteral("render_region")},
                        {QStringLiteral("file_path"), QDir::toNativeSeparators(stagePath)},
                        {QStringLiteral("layout"), resolvedPreviewLayout},
                        {QStringLiteral("output_path"), QDir::toNativeSeparators(autoCropPng)},
                        {QStringLiteral("bbox"), QJsonArray{qMin(x1, x2) - pad, qMin(y1, y2) - pad, qMax(x1, x2) + pad, qMax(y1, y2) + pad}},
                        {QStringLiteral("show_grid"), true},
                        {QStringLiteral("show_handles"), true},
                        {QStringLiteral("max_px"), 1600}
                    };
                    if (!changedHighlightArr.isEmpty()) zReq.insert(QStringLiteral("highlight_handles"), changedHighlightArr);
                    if (args.contains(QStringLiteral("xref_map"))) zReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
                    if (args.contains(QStringLiteral("xref_fade"))) zReq.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
                    if (args.contains(QStringLiteral("plot_style"))) zReq.insert(QStringLiteral("plot_style"), args.value(QStringLiteral("plot_style")));
                    if (args.contains(QStringLiteral("plot_style_path"))) zReq.insert(QStringLiteral("plot_style_path"), resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
                    const QJsonObject zResp = runDwgCore(zReq, 30000);
                    if (zResp.value(QStringLiteral("ok")).toBool()) {
                        const QJsonObject zRes = zResp.value(QStringLiteral("result")).toObject();
                        finalResult.insert(QStringLiteral("preview_layout_used"), zRes.value(QStringLiteral("layout")).toString(resolvedPreviewLayout));
                        const QString zImgPath = zRes.value(QStringLiteral("image_path")).toString();
                        if (!zImgPath.isEmpty()) {
                            finalResult.insert(QStringLiteral("changed_zone_preview_path"), zImgPath);
                            const QString zDataUrl = encodeFileToJpegDataUrl(zImgPath, 1500, 88);
                            if (!zDataUrl.isEmpty()) {
                                visionImages.append(QJsonObject{
                                    {QStringLiteral("label"), QStringLiteral("Крупный план изменённой зоны (сетка + подсветка новых объектов)")},
                                    {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                                    {QStringLiteral("data_url"), zDataUrl}
                                });
                            }
                        }
                    }
                }
            }
            const QJsonArray modTopIssues = finalResult.value(QStringLiteral("quality_report")).toObject()
                .value(QStringLiteral("top_issues")).toArray();
            QJsonArray autoZoomMeta;
            appendAutoZoomIssueCrops(stagePath, args, modTopIssues, visDir, QStringLiteral("mod"), visionImages, autoZoomMeta);
            if (!autoZoomMeta.isEmpty()) {
                finalResult.insert(QStringLiteral("auto_zoom_issues"), autoZoomMeta);
            }
            if (!visionImages.isEmpty()) {
                finalResult.insert(QStringLiteral("_vision_images"), visionImages);
            }
        }
    }

    if (AiToolCancellation::isCancelled()) {
        if (!visDir.isEmpty()) QDir(visDir).removeRecursively();
        outputTarget.discard();
        return makeError(QStringLiteral("Операция остановлена пользователем."));
    }

    QString committedPath, commitErr;
    if (!outputTarget.commit(committedPath, commitErr)) {
        if (!visDir.isEmpty()) QDir(visDir).removeRecursively();
        return makeError(commitErr);
    }

    finalResult.insert(QStringLiteral("output_path"), committedPath);
    if (!outputTarget.backupPath().isEmpty()) {
        finalResult.insert(QStringLiteral("backup_path"), outputTarget.backupPath());
        finalResult.insert(QStringLiteral("in_place_updated"), true);
    }
    finalResult.insert(QStringLiteral("edited"), true);
    finalResult.insert(QStringLiteral("saved"), true);
    finalResult.insert(QStringLiteral("no_effective_changes"), false);

    const QJsonObject up = applyOptionalUpload(committedPath, plotId, args);
    for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
        finalResult.insert(it.key(), it.value());
    }
    return makeOk(finalResult);
}

QJsonObject AiDwgEngine::renderDwgRegion(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    QString exportFormat = args.value(QStringLiteral("export_format")).toString().trimmed().toLower();
    if (exportFormat == QLatin1String("png") || exportFormat == QLatin1String("jpg") ||
        exportFormat == QLatin1String("jpeg") || exportFormat == QLatin1String("image") ||
        exportFormat == QLatin1String("raster") || exportFormat == QLatin1String("preview")) {
        exportFormat.clear(); // default mode of render_dwg_region is already raster PNG!
    }
    const QString explicitOutputPdf = args.value(QStringLiteral("output_pdf")).toString().trimmed();
    if (exportFormat.isEmpty() && !explicitOutputPdf.isEmpty()) {
        exportFormat = QStringLiteral("pdf");
    }
    const bool hasRegionParams = args.contains(QStringLiteral("bbox")) ||
                                 !args.value(QStringLiteral("around_handle")).toString().trimmed().isEmpty() ||
                                 !args.value(QStringLiteral("handle")).toString().trimmed().isEmpty() ||
                                 args.value(QStringLiteral("handles")).isArray() ||
                                 args.value(QStringLiteral("axes")).isArray() ||
                                 !args.value(QStringLiteral("query_text")).toString().trimmed().isEmpty() ||
                                 args.contains(QStringLiteral("show_handles")) ||
                                 args.contains(QStringLiteral("show_grid"));

    QJsonObject out{
        {QStringLiteral("plot_id"), plotId},
        {QStringLiteral("title"), title},
        {QStringLiteral("format"), ext}
    };

    QJsonArray companionMeta;
    const QStringList supportDirs = collectEffectiveSupportDirs(args, plotId, companionMeta);
    if (!companionMeta.isEmpty()) {
        out.insert(QStringLiteral("companion_files"), companionMeta);
    }

    // 1. Optional standalone Vector PDF 1.4 / SVG 1.1 export
    if (!exportFormat.isEmpty()) {
        QString vecOutPath = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (vecOutPath.isEmpty() && !explicitOutputPdf.isEmpty()) {
            vecOutPath = explicitOutputPdf;
        }
        const QString vecDir = tempDir + QStringLiteral("dwg_vec_%1").arg(uid);
        QDir().mkpath(vecDir);
        if (vecOutPath.isEmpty() && (exportFormat == QStringLiteral("pdf") || exportFormat == QStringLiteral("both"))) {
            vecOutPath = vecDir + QStringLiteral("/%1.pdf").arg(slug);
        }

        // "auto" is the paper stored in the drawing, not an unknown format that ends up on A3.
        QString paperFormat = args.value(QStringLiteral("paper_format")).toString().trimmed();
        if (paperFormat.compare(QLatin1String("auto"), Qt::CaseInsensitive) == 0) paperFormat.clear();
        QJsonObject vecReq{
            {QStringLiteral("op"), QStringLiteral("export_vector")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath)},
            {QStringLiteral("format"), exportFormat},
            {QStringLiteral("layout"), args.value(QStringLiteral("layout")).toString()},
            {QStringLiteral("output_path"), vecOutPath.isEmpty() ? QString() : QDir::toNativeSeparators(vecOutPath)},
            {QStringLiteral("output_dir"), QDir::toNativeSeparators(vecDir)},
            {QStringLiteral("paper_format"), paperFormat},
            {QStringLiteral("scale"), args.value(QStringLiteral("scale")).toVariant().toString()}
        };
        if (args.contains(QStringLiteral("xref_map"))) vecReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
        if (!supportDirs.isEmpty()) {
            QJsonArray sArr;
            for (const QString &sd : supportDirs) sArr.append(sd);
            vecReq.insert(QStringLiteral("support_dirs"), sArr);
        }
        if (args.contains(QStringLiteral("xref_fade"))) vecReq.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
        if (args.contains(QStringLiteral("plot_style"))) vecReq.insert(QStringLiteral("plot_style"), args.value(QStringLiteral("plot_style")));
        if (args.contains(QStringLiteral("plot_style_path"))) vecReq.insert(QStringLiteral("plot_style_path"), resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
        const QJsonObject vecResp = runDwgCore(vecReq, 75000);

        if (!vecResp.value(QStringLiteral("ok")).toBool()) {
            if (cleanup) QFile::remove(srcPath);
            return vecResp;
        }
        const QJsonObject vr = vecResp.value(QStringLiteral("result")).toObject();
        for (auto it = vr.constBegin(); it != vr.constEnd(); ++it) {
            out.insert(it.key(), it.value());
        }
    }

    // 2. Targeted Zoom Region Vision Render (with optional grid & #HANDLE badges)
    if (exportFormat.isEmpty() || hasRegionParams || args.value(QStringLiteral("also_render_region")).toBool(false)) {
        const QString visDir = tempDir + QStringLiteral("dwg_reg_%1").arg(uid);
        QDir().mkpath(visDir);
        const int maxPx = qBound(700, args.value(QStringLiteral("max_px")).toInt(1600), 2800);

        QJsonObject regReq = args;
        regReq.insert(QStringLiteral("op"), QStringLiteral("render_region"));
        regReq.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath));
        regReq.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(visDir));
        regReq.insert(QStringLiteral("max_px"), maxPx);
        if (!supportDirs.isEmpty()) {
            QJsonArray sArr;
            for (const QString &sd : supportDirs) sArr.append(sd);
            regReq.insert(QStringLiteral("support_dirs"), sArr);
        }
        if (exportFormat.isEmpty() && !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty()) {
            regReq.insert(QStringLiteral("output_path"),
                          QDir::toNativeSeparators(args.value(QStringLiteral("output_path")).toString().trimmed()));
        } else {
            regReq.remove(QStringLiteral("output_path"));
        }

        const QJsonObject regResp = runDwgCore(regReq, 60000);
        if (!regResp.value(QStringLiteral("ok")).toBool()) {
            if (cleanup) QFile::remove(srcPath);
            return regResp;
        }

        const QJsonObject rr = regResp.value(QStringLiteral("result")).toObject();
        for (auto it = rr.constBegin(); it != rr.constEnd(); ++it) {
            if (!out.contains(it.key()) || exportFormat.isEmpty()) {
                out.insert(it.key(), it.value());
            }
        }

        const QString imgPath = rr.value(QStringLiteral("image_path")).toString();
        const QString dataUrl = encodeFileToJpegDataUrl(imgPath, maxPx, 86);
        if (!dataUrl.isEmpty()) {
            QJsonArray visionImages;
            visionImages.append(QJsonObject{
                {QStringLiteral("label"), QStringLiteral("Узел DWG «%1» — %2").arg(title, rr.value(QStringLiteral("layout")).toString())},
                {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                {QStringLiteral("data_url"), dataUrl}
            });
            out.insert(QStringLiteral("_vision_images"), visionImages);
        }
    }

    if (cleanup) QFile::remove(srcPath);
    return makeOk(out);
}

QJsonObject AiDwgEngine::queryDwgSpatial(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    const QString modeRaw = args.value(QStringLiteral("mode")).toString(QStringLiteral("spatial")).trimmed().toLower();
    if (modeRaw == QStringLiteral("snaps") || modeRaw == QStringLiteral("query_snaps")) {
        return queryDwgSnaps(args);
    }
    QString op = QStringLiteral("query_spatial");
    if (modeRaw == QStringLiteral("topology") || modeRaw == QStringLiteral("extract_topology") ||
        modeRaw == QStringLiteral("rooms") || modeRaw == QStringLiteral("networks")) {
        op = QStringLiteral("extract_topology");
    } else if (modeRaw == QStringLiteral("clashes") || modeRaw == QStringLiteral("detect_clashes") ||
               modeRaw == QStringLiteral("clash")) {
        op = QStringLiteral("detect_clashes");
    }

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), op);
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath));
    forwardBoundaryArgsToDwgCore(args, req);

    const QJsonObject resp = runDwgCore(req, 75000);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        if (cleanup) QFile::remove(srcPath);
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    resObj.insert(QStringLiteral("plot_id"), plotId);
    resObj.insert(QStringLiteral("title"), title);
    resObj.insert(QStringLiteral("mode"), op);

    // Optional visual zoom on first detected clash for immediate Vision inspection
    if (op == QStringLiteral("detect_clashes") &&
        args.value(QStringLiteral("render_first_clash")).toBool(true)) {
        const QJsonArray clashes = resObj.value(QStringLiteral("clashes")).toArray();
        if (!clashes.isEmpty()) {
            const QJsonObject first = clashes.first().toObject();
            if (first.value(QStringLiteral("zoom_bbox")).isArray()) {
                const QString clashPng = tempDir + QStringLiteral("clash_zoom_%1.png").arg(uid);
                QJsonObject cRenReq{
                    {QStringLiteral("op"), QStringLiteral("render_region")},
                    {QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath)},
                    {QStringLiteral("layout"), resObj.value(QStringLiteral("layout")).toString()},
                    {QStringLiteral("bbox"), first.value(QStringLiteral("zoom_bbox"))},
                    {QStringLiteral("output_path"), QDir::toNativeSeparators(clashPng)},
                    {QStringLiteral("show_grid"), true},
                    {QStringLiteral("show_handles"), true},
                    {QStringLiteral("max_px"), 1400}
                };
                if (args.contains(QStringLiteral("xref_map"))) cRenReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
                if (args.contains(QStringLiteral("xref_fade"))) cRenReq.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
                const QJsonObject renResp = runDwgCore(cRenReq, 45000);
                if (renResp.value(QStringLiteral("ok")).toBool()) {
                    const QString dataUrl = encodeFileToJpegDataUrl(clashPng, 1400, 86);
                    if (!dataUrl.isEmpty()) {
                        resObj.insert(QStringLiteral("clash_image_path"), QDir::toNativeSeparators(clashPng));
                        resObj.insert(QStringLiteral("_vision_images"), QJsonArray{
                            QJsonObject{
                                {QStringLiteral("label"), QStringLiteral("Коллизия #1 — %1").arg(title)},
                                {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                                {QStringLiteral("data_url"), dataUrl}
                            }
                        });
                    }
                }
            }
        }
    }

    if (cleanup) QFile::remove(srcPath);
    return makeOk(resObj);
}

QJsonObject AiDwgEngine::queryDwgSnaps(const QJsonObject &args)
{
    if (findDwgCoreExe().isEmpty()) {
        return makeError(QStringLiteral("Не найден модуль AiDwgCore.exe для динамических объектных привязок CAD."));
    }

    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }
    auto cleanupGuard = qScopeGuard([&]() {
        if (cleanup && !srcPath.isEmpty()) QFile::remove(srcPath);
    });

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), QStringLiteral("query_snaps"));
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath));
    forwardBoundaryArgsToDwgCore(args, req);

    const QJsonObject resp = runDwgCore(req, 45000);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    resObj.insert(QStringLiteral("plot_id"), plotId);
    resObj.insert(QStringLiteral("title"), title);
    resObj.insert(QStringLiteral("mode"), QStringLiteral("query_snaps"));
    return makeOk(resObj);
}

QJsonObject AiDwgEngine::cleanupDwgGeometry(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    QString outPath = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (outPath.isEmpty()) {
        outPath = tempDir + QStringLiteral("%1_clean_%2.%3").arg(slug, uid, ext);
    }

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), QStringLiteral("cleanup_geometry"));
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath));
    req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outPath));
    if (args.contains(QStringLiteral("allow_proxy_save")) && !args.contains(QStringLiteral("force"))) {
        req.insert(QStringLiteral("force"), args.value(QStringLiteral("allow_proxy_save")).toBool(false));
    }

    const QJsonObject resp = runDwgCore(req, 75000);
    if (cleanup) QFile::remove(srcPath);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    if (resObj.value(QStringLiteral("needs_autocad_backend")).toBool(false)) {
        return makeError(resObj.value(QStringLiteral("message")).toString(
            QStringLiteral("Чертёж содержит прокси-объекты; повторите с allow_proxy_save=true или выполните в AutoCAD.")));
    }
    resObj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outPath));
    resObj.insert(QStringLiteral("edited"), true);
    resObj.insert(QStringLiteral("plot_id"), plotId);
    resObj.insert(QStringLiteral("title"), title);

    const QJsonObject up = applyOptionalUpload(outPath, plotId, args);
    for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
        resObj.insert(it.key(), it.value());
    }
    return makeOk(resObj);
}

QJsonObject AiDwgEngine::diffDwgDrawings(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QString oldPath = args.value(QStringLiteral("file_old")).toString().trimmed();
    if (oldPath.isEmpty()) oldPath = args.value(QStringLiteral("file_path_old")).toString().trimmed();
    QString newPath = args.value(QStringLiteral("file_new")).toString().trimmed();
    if (newPath.isEmpty()) newPath = args.value(QStringLiteral("file_path_new")).toString().trimmed();
    if (newPath.isEmpty()) newPath = args.value(QStringLiteral("file_path")).toString().trimmed();

    QStringList tempToRemove;
    int plotIdNew = args.value(QStringLiteral("_orig_plot_id_new")).toInt(args.value(QStringLiteral("plot_id_new")).toInt(0));
    int plotIdOld = args.value(QStringLiteral("_orig_plot_id_old")).toInt(args.value(QStringLiteral("plot_id_old")).toInt(0));

    if (oldPath.isEmpty() && plotIdOld > 0) {
        oldPath = tempDir + QStringLiteral("diff_old_%1_%2.dwg").arg(uid).arg(plotIdOld);
        QString dlErr;
        if (!AiHostRegistry::host()->downloadDocumentFile(plotIdOld, oldPath, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать старый чертёж #%1.").arg(plotIdOld) : dlErr);
        }
        tempToRemove << oldPath;
    }
    if (newPath.isEmpty() && plotIdNew > 0) {
        newPath = tempDir + QStringLiteral("diff_new_%1_%2.dwg").arg(uid).arg(plotIdNew);
        QString dlErr;
        if (!AiHostRegistry::host()->downloadDocumentFile(plotIdNew, newPath, &dlErr)) {
            for (const QString &f : tempToRemove) QFile::remove(f);
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать новый чертёж #%1.").arg(plotIdNew) : dlErr);
        }
        tempToRemove << newPath;
    }

    auto cleanupTemps = [&]() {
        for (const QString &f : tempToRemove) QFile::remove(f);
    };

    const bool wantRevClouds = args.value(QStringLiteral("add_revision_clouds")).toBool(false) ||
                               !args.value(QStringLiteral("output_revcloud_path")).toString().trimmed().isEmpty() ||
                               args.value(QStringLiteral("zones")).isArray();
    const bool wantDiff = !oldPath.isEmpty() && !newPath.isEmpty();

    if (!wantDiff && !wantRevClouds) {
        cleanupTemps();
        return makeError(QStringLiteral("Укажите file_old и file_new (или plot_id_old / plot_id_new) для сравнения чертежей."));
    }

    QJsonObject resObj;
    QJsonArray visionImages;

    if (wantDiff) {
        const bool renderDiffPng = args.value(QStringLiteral("render_diff_png")).toBool(true);
        QString diffPngPath = args.value(QStringLiteral("output_png")).toString().trimmed();
        if (renderDiffPng && diffPngPath.isEmpty()) {
            diffPngPath = tempDir + QStringLiteral("dwg_diff_%1.png").arg(uid);
        }

        QJsonObject diffReq = args;
        diffReq.insert(QStringLiteral("op"), QStringLiteral("diff_drawings"));
        diffReq.insert(QStringLiteral("file_old"), QDir::toNativeSeparators(oldPath));
        diffReq.insert(QStringLiteral("file_new"), QDir::toNativeSeparators(newPath));
        diffReq.insert(QStringLiteral("render_diff_png"), renderDiffPng);
        if (!diffPngPath.isEmpty()) {
            diffReq.insert(QStringLiteral("output_png"), QDir::toNativeSeparators(diffPngPath));
        }

        const QJsonObject diffResp = runDwgCore(diffReq, 90000);
        if (!diffResp.value(QStringLiteral("ok")).toBool()) {
            cleanupTemps();
            return diffResp;
        }
        resObj = diffResp.value(QStringLiteral("result")).toObject();

        const QString imgPath = resObj.value(QStringLiteral("diff_image_path")).toString();
        if (!imgPath.isEmpty() && QFileInfo::exists(imgPath)) {
            const int maxPx = qBound(800, args.value(QStringLiteral("max_px")).toInt(1600), 2400);
            const QString dataUrl = encodeFileToJpegDataUrl(imgPath, maxPx, 86);
            if (!dataUrl.isEmpty()) {
                visionImages.append(QJsonObject{
                    {QStringLiteral("label"), QStringLiteral("Visual Diff (Зелёный=добавлено, Красный=удалено, Оранжевый=изменено)")},
                    {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                    {QStringLiteral("data_url"), dataUrl}
                });
            }
        }
    }

    if (wantRevClouds) {
        if (newPath.isEmpty()) {
            cleanupTemps();
            return makeError(QStringLiteral("Укажите целевой файл DWG (file_new / file_path) для расстановки облаков изменений."));
        }
        QString outCloudPath = args.value(QStringLiteral("output_revcloud_path")).toString().trimmed();
        if (outCloudPath.isEmpty()) outCloudPath = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (outCloudPath.isEmpty()) {
            outCloudPath = tempDir + QStringLiteral("revclouds_%1.dwg").arg(uid);
        }

        QJsonObject cloudReq = args;
        cloudReq.insert(QStringLiteral("op"), QStringLiteral("add_revision_clouds"));
        cloudReq.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(newPath));
        if (!oldPath.isEmpty()) {
            cloudReq.insert(QStringLiteral("file_old"), QDir::toNativeSeparators(oldPath));
        }
        cloudReq.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outCloudPath));
        if (args.contains(QStringLiteral("allow_proxy_save")) && !args.contains(QStringLiteral("force"))) {
            cloudReq.insert(QStringLiteral("force"), args.value(QStringLiteral("allow_proxy_save")).toBool(false));
        }

        const QJsonObject cloudResp = runDwgCore(cloudReq, 90000);
        if (!cloudResp.value(QStringLiteral("ok")).toBool()) {
            cleanupTemps();
            return cloudResp;
        }
        const QJsonObject cr = cloudResp.value(QStringLiteral("result")).toObject();
        resObj.insert(QStringLiteral("revision_clouds"), cr);
        resObj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outCloudPath));
        resObj.insert(QStringLiteral("clouds_added"), cr.value(QStringLiteral("clouds_added")));

        const QJsonObject up = applyOptionalUpload(outCloudPath, plotIdNew, args);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
            resObj.insert(it.key(), it.value());
        }
    }

    if (!visionImages.isEmpty()) {
        resObj.insert(QStringLiteral("_vision_images"), visionImages);
    }

    cleanupTemps();
    return makeOk(resObj);
}

QJsonObject AiDwgEngine::convertCadBim(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QString srcPath = args.value(QStringLiteral("file_path")).toString().trimmed();
    int plotId = args.value(QStringLiteral("_orig_plot_id")).toInt(args.value(QStringLiteral("plot_id")).toInt(0));
    bool cleanupSrc = false;

    if (srcPath.isEmpty() && plotId > 0) {
        auto *host = AiHostRegistry::host();
        QString ext = QStringLiteral("bin");
        AiHostDocumentInfo docInfo;
        if (host->getDocumentInfo(plotId, docInfo)) {
            ext = docInfo.extension.trimmed().toLower();
            while (ext.startsWith('.')) ext.remove(0, 1);
            if (ext.isEmpty()) ext = QStringLiteral("bin");
        }
        srcPath = tempDir + QStringLiteral("conv_src_%1_%2.%3").arg(uid).arg(plotId).arg(ext);
        QString dlErr;
        if (!host->downloadDocumentFile(plotId, srcPath, &dlErr)) {
            return makeError(dlErr.isEmpty() ? QStringLiteral("Не удалось скачать файл #%1 из хранилища.").arg(plotId) : dlErr);
        }
        cleanupSrc = true;
    }

    if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) {
        if (cleanupSrc) QFile::remove(srcPath);
        return makeError(QStringLiteral("Исходный файл для конвертации CAD/BIM/GIS не найден: %1").arg(srcPath));
    }

    QString mode = args.value(QStringLiteral("mode")).toString().trimmed().toLower();
    const QString ext = QFileInfo(srcPath).suffix().toLower();
    if (mode.isEmpty() || mode == QStringLiteral("auto")) {
        if (ext == QStringLiteral("pdf")) mode = QStringLiteral("pdf_to_dwg");
        else if (ext == QStringLiteral("ifc")) mode = QStringLiteral("ifc_to_dwg");
        else if (ext == QStringLiteral("geojson") || ext == QStringLiteral("json") ||
                 ext == QStringLiteral("csv") || ext == QStringLiteral("txt")) mode = QStringLiteral("gis_to_dwg");
        else {
            if (cleanupSrc) QFile::remove(srcPath);
            return makeError(QStringLiteral("Не удалось определить режим конвертации для расширения .%1. Укажите mode: pdf_to_dwg, ifc_inspect, ifc_to_dwg или gis_to_dwg.").arg(ext));
        }
    }

    QString op;
    bool producesDwg = true;
    if (mode == QStringLiteral("pdf_to_dwg") || mode == QStringLiteral("import_vector_pdf")) {
        op = QStringLiteral("import_vector_pdf");
    } else if (mode == QStringLiteral("ifc_inspect") || mode == QStringLiteral("inspect_ifc")) {
        op = QStringLiteral("inspect_ifc");
        producesDwg = false;
    } else if (mode == QStringLiteral("ifc_to_dwg") || mode == QStringLiteral("convert_ifc_to_dwg")) {
        op = QStringLiteral("convert_ifc_to_dwg");
    } else if (mode == QStringLiteral("gis_to_dwg") || mode == QStringLiteral("geojson_csv_to_dwg") ||
               mode == QStringLiteral("geojson_to_dwg") || mode == QStringLiteral("csv_to_dwg") ||
               mode == QStringLiteral("import_gis_to_dwg")) {
        op = QStringLiteral("import_gis_to_dwg");
    } else {
        if (cleanupSrc) QFile::remove(srcPath);
        return makeError(QStringLiteral("Неизвестный режим convert_cad_bim: '%1'.").arg(mode));
    }

    QString outPath = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (producesDwg && outPath.isEmpty()) {
        QString baseName = QFileInfo(srcPath).completeBaseName();
        baseName = sanitizeDwgSlug(baseName, QStringLiteral("converted"));
        outPath = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, tempDir)
                + QStringLiteral("%1_%2.dwg").arg(baseName, uid);
    }

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), op);
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath));
    if (producesDwg) {
        req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outPath));
    }

    // PDF geometry is read here (true size, clips, layers); AiDwgCore turns the exchange DXF into a DWG.
    AiPdfVectorPage pdfPage;
    AiOwnedTempFile exchange(tempDir + QStringLiteral("pdf_geometry_%1.dxf").arg(uid));
    if (op == QLatin1String("import_vector_pdf")) {
        AiPdfVectorRequest vr;
        vr.pdfPath = srcPath;
        vr.pageNumber = qMax(1, args.value(QStringLiteral("page")).toInt(1));
        vr.drawingScale = args.value(QStringLiteral("scale_denominator")).toDouble(args.value(QStringLiteral("scale")).toDouble(1.0));
        if (vr.drawingScale <= 0.0) vr.drawingScale = 1.0;
        vr.includeText = args.value(QStringLiteral("import_text")).toBool(true);
        QString why;
        if (!AiPdfVectorExtractor::extractPage(vr, pdfPage)) why = pdfPage.error;
        else if (pdfPage.isRasterOnlyScan) {
            why = QStringLiteral("Страница %1 — растровый скан: векторных линий нет, DWG не создан. Для векторизации скана вызовите "
                                 "inspect_pdf_booklet с export_dxf_path и vectorize_raster_scan=true.").arg(vr.pageNumber);
        }
        if (why.isEmpty() && !args.value(QStringLiteral("import_fills")).toBool(true)) {
            pdfPage.entities.removeIf([](const AiPdfVectorEntity &e) { return e.filled; });
        }
        static const QHash<QString, QString> layerNames = {
            {QStringLiteral("PDF_THICK"), QStringLiteral("PDF_Контуры_Толстые")}, {QStringLiteral("PDF_LINES"), QStringLiteral("PDF_Линии_Тонкие")},
            {QStringLiteral("PDF_DASHED"), QStringLiteral("PDF_Линии_Штриховые")}, {QStringLiteral("PDF_HATCH_FILL"), QStringLiteral("PDF_Заливки")},
            {QStringLiteral("PDF_TEXT"), QStringLiteral("PDF_Текст")}, {QStringLiteral("PDF_WHITE"), QStringLiteral("PDF_Белое")}};
        for (AiPdfVectorEntity &e : pdfPage.entities) e.layer = layerNames.value(e.layer, e.layer);
        if (why.isEmpty()) AiPdfVectorExtractor::writeDxf(pdfPage, exchange.path(), true, &why);
        if (!why.isEmpty()) {
            if (cleanupSrc) QFile::remove(srcPath);
            return makeError(why);
        }
        req.insert(QStringLiteral("geometry_dxf"), QDir::toNativeSeparators(exchange.path()));
        req.insert(QStringLiteral("page_area"), pdfPage.pageMm.width() * pdfPage.pageMm.height() * vr.drawingScale * vr.drawingScale);
    }

    const QJsonObject resp = runDwgCore(req, 120000);
    if (cleanupSrc) QFile::remove(srcPath);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    resObj.insert(QStringLiteral("mode"), op);
    if (pdfPage.ok) {
        const auto mm = [](double v) { return std::round(v * 100.0) / 100.0; };
        resObj.insert(QStringLiteral("source_pdf"), QDir::toNativeSeparators(srcPath));
        resObj.insert(QStringLiteral("page_imported"), pdfPage.pageNumber);
        resObj.insert(QStringLiteral("total_pdf_pages"), pdfPage.pageCount);
        resObj.insert(QStringLiteral("page_rotation_deg"), pdfPage.rotationDegrees);
        resObj.insert(QStringLiteral("page_width_mm"), mm(pdfPage.pageMm.width()));
        resObj.insert(QStringLiteral("page_height_mm"), mm(pdfPage.pageMm.height()));
        resObj.insert(QStringLiteral("scale_denominator"), pdfPage.drawingScale);
        resObj.insert(QStringLiteral("raster_images_on_page"), pdfPage.rasterImagesCount);
        resObj.insert(QStringLiteral("likely_scanned_raster"), false);
        resObj.insert(QStringLiteral("limitations"), QJsonArray::fromStringList(pdfPage.limitations));
        resObj.insert(QStringLiteral("warning"), pdfPage.limitations.join(QLatin1Char(' ')));
    }
    if (plotId > 0) resObj.insert(QStringLiteral("source_plot_id"), plotId);

    if (producesDwg && QFileInfo::exists(outPath)) {
        resObj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outPath));

        if (args.value(QStringLiteral("also_render_preview")).toBool(true)) {
            const QString visDir = tempDir + QStringLiteral("conv_vis_%1").arg(uid);
            QDir().mkpath(visDir);
            const int renderMaxPx = qBound(1000, args.value(QStringLiteral("max_px")).toInt(3200), 3200);
            const int visionMaxPx = qMin(renderMaxPx, 1800);
            const QJsonObject renResp = runDwgCore(QJsonObject{
                {QStringLiteral("op"), QStringLiteral("render")},
                {QStringLiteral("file_path"), QDir::toNativeSeparators(outPath)},
                {QStringLiteral("output_dir"), QDir::toNativeSeparators(visDir)},
                {QStringLiteral("max_px"), renderMaxPx},
                {QStringLiteral("max_layouts"), 1}
            }, 60000);
            if (renResp.value(QStringLiteral("ok")).toBool()) {
                const QJsonArray renImages = renResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("images")).toArray();
                if (!renImages.isEmpty()) {
                    resObj.insert(QStringLiteral("rendered_images"), renImages);
                }
                QJsonArray visionImages;
                for (const QJsonValue &iv : renImages) {
                    const QJsonObject im = iv.toObject();
                    const QString dataUrl = encodeFileToJpegDataUrl(im.value(QStringLiteral("image_path")).toString(), visionMaxPx, 86);
                    if (!dataUrl.isEmpty()) {
                        visionImages.append(QJsonObject{
                            {QStringLiteral("label"), QStringLiteral("Конвертация %1 -> DWG (%2)").arg(mode, im.value(QStringLiteral("layout")).toString())},
                            {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                            {QStringLiteral("data_url"), dataUrl}
                        });
                    }
                }
                if (!visionImages.isEmpty()) {
                    resObj.insert(QStringLiteral("_vision_images"), visionImages);
                }
            }
        }

        QJsonObject upArgs = args;
        if (upArgs.value(QStringLiteral("target_project_id")).toInt(0) <= 0 &&
            upArgs.value(QStringLiteral("project_id")).toInt(0) > 0) {
            upArgs.insert(QStringLiteral("target_project_id"), upArgs.value(QStringLiteral("project_id")).toInt());
        }
        const QJsonObject up = applyOptionalUpload(outPath, 0, upArgs);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
            resObj.insert(it.key(), it.value());
        }
    }

    return makeOk(resObj);
}

QJsonObject AiDwgEngine::coordinateDwgDrawings(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QJsonArray resolvedDrawings;
    QStringList tempToRemove;

    const QJsonArray inputDrawings = args.contains(QStringLiteral("_prepared_drawings"))
        ? args.value(QStringLiteral("_prepared_drawings")).toArray()
        : args.value(QStringLiteral("drawings")).toArray();

    for (int i = 0; i < inputDrawings.size(); ++i) {
        QJsonObject d = inputDrawings.at(i).toObject();
        QString fp = d.value(QStringLiteral("file_path")).toString().trimmed();
        const int pid = d.value(QStringLiteral("plot_id")).toInt(0);
        if (fp.isEmpty() && pid > 0) {
            auto *host = AiHostRegistry::host();
            fp = tempDir + QStringLiteral("coord_%1_%2_%3.dwg").arg(uid).arg(i).arg(pid);
            if (!host->downloadDocumentFile(pid, fp)) {
                continue;
            }
            tempToRemove << fp;
            if (d.value(QStringLiteral("discipline")).toString().trimmed().isEmpty()) {
                AiHostDocumentInfo docInfo;
                if (host->getDocumentInfo(pid, docInfo)) {
                    const QString sec = docInfo.section.trimmed();
                    d.insert(QStringLiteral("discipline"), sec.isEmpty() ? docInfo.code.trimmed() : sec);
                }
            }
        }
        if (!fp.isEmpty() && QFileInfo::exists(fp)) {
            d.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(fp));
            resolvedDrawings.append(d);
        }
    }

    // Fallback: auto-collect latest DWG per section from project_id if invoked synchronously
    const int projectId = args.value(QStringLiteral("project_id")).toInt(0);
    if (resolvedDrawings.isEmpty() && projectId > 0) {
        auto *host = AiHostRegistry::host();
        QSet<QString> seenSections;
        const int maxDrawings = qBound(2, args.value(QStringLiteral("max_drawings")).toInt(8), 16);
        const QList<AiHostDocumentInfo> docs = host->listProjectDrawings(projectId, QString(), maxDrawings * 4);
        for (const AiHostDocumentInfo &docInfo : docs) {
            if (resolvedDrawings.size() >= maxDrawings) break;
            const QString sec = docInfo.section.trimmed().isEmpty()
                ? docInfo.code.trimmed() : docInfo.section.trimmed();
            if (seenSections.contains(sec.toUpper())) continue;
            const QString fp = tempDir + QStringLiteral("coord_%1_%2.dwg").arg(uid).arg(docInfo.id);
            if (host->downloadDocumentFile(docInfo.id, fp)) {
                seenSections.insert(sec.toUpper());
                tempToRemove << fp;
                resolvedDrawings.append(QJsonObject{
                    {QStringLiteral("discipline"), sec},
                    {QStringLiteral("plot_id"), docInfo.id},
                    {QStringLiteral("file_path"), QDir::toNativeSeparators(fp)}
                });
            }
        }
    }

    auto cleanupTemps = [&]() {
        for (const QString &f : tempToRemove) QFile::remove(f);
    };

    if (resolvedDrawings.size() < 2) {
        cleanupTemps();
        return makeError(QStringLiteral("Для междисциплинарной сводки нужно минимум 2 DWG-чертежа разных разделов (укажите drawings или project_id)."));
    }

    const QString outDir = tempDir + QStringLiteral("coord_out_%1").arg(uid);
    QDir().mkpath(outDir);

    QString outPng = args.value(QStringLiteral("output_png")).toString().trimmed();
    if (outPng.isEmpty()) outPng = outDir + QStringLiteral("/coordination_plan.png");

    QString outDwg = args.value(QStringLiteral("output_dwg")).toString().trimmed();
    if (outDwg.isEmpty() && args.value(QStringLiteral("save_merged_dwg")).toBool(false)) {
        outDwg = outDir + QStringLiteral("/coordination_merged.dwg");
    }

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), QStringLiteral("coordinate_drawings"));
    req.insert(QStringLiteral("drawings"), resolvedDrawings);
    req.insert(QStringLiteral("output_png"), QDir::toNativeSeparators(outPng));
    req.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(outDir));
    if (!outDwg.isEmpty()) {
        req.insert(QStringLiteral("output_dwg"), QDir::toNativeSeparators(outDwg));
    }

    const QJsonObject resp = runDwgCore(req, 120000);
    cleanupTemps();
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    QJsonArray visionImages;
    const int maxPx = qBound(900, args.value(QStringLiteral("max_px")).toInt(1800), 2600);

    const QString compPath = resObj.value(QStringLiteral("composite_image_path")).toString();
    if (!compPath.isEmpty() && QFileInfo::exists(compPath)) {
        const QString dataUrl = encodeFileToJpegDataUrl(compPath, maxPx, 86);
        if (!dataUrl.isEmpty()) {
            visionImages.append(QJsonObject{
                {QStringLiteral("label"), QStringLiteral("Сводный план координации разделов (цветовое кодирование + маркеры коллизий)")},
                {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                {QStringLiteral("data_url"), dataUrl}
            });
        }
    }
    const QJsonArray zoomImgs = resObj.value(QStringLiteral("clash_zoom_images")).toArray();
    for (int i = 0; i < zoomImgs.size() && i < 3; ++i) {
        const QJsonValue zv = zoomImgs.at(i);
        const QString zp = zv.isObject() ? zv.toObject().value(QStringLiteral("image_path")).toString() : zv.toString();
        const QString pairLbl = zv.isObject() ? zv.toObject().value(QStringLiteral("pair")).toString() : QString();
        if (!zp.isEmpty() && QFileInfo::exists(zp)) {
            const QString zUrl = encodeFileToJpegDataUrl(zp, 1200, 86);
            if (!zUrl.isEmpty()) {
                visionImages.append(QJsonObject{
                    {QStringLiteral("label"), pairLbl.isEmpty()
                        ? QStringLiteral("Междисциплинарная коллизия #%1 (увеличено)").arg(i + 1)
                        : QStringLiteral("Коллизия #%1 (%2)").arg(i + 1).arg(pairLbl)},
                    {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                    {QStringLiteral("data_url"), zUrl}
                });
            }
        }
    }
    if (!visionImages.isEmpty()) {
        resObj.insert(QStringLiteral("_vision_images"), visionImages);
    }

    const QString mergedDwgPath = resObj.value(QStringLiteral("output_dwg")).toString();
    if (!mergedDwgPath.isEmpty() && QFileInfo::exists(mergedDwgPath)) {
        resObj.insert(QStringLiteral("output_path"), mergedDwgPath);
        QJsonObject upArgs = args;
        if (upArgs.value(QStringLiteral("target_project_id")).toInt(0) <= 0 && projectId > 0 &&
            args.value(QStringLiteral("upload_to_project")).toBool(false)) {
            upArgs.insert(QStringLiteral("target_project_id"), projectId);
        }
        const QJsonObject up = applyOptionalUpload(mergedDwgPath, 0, upArgs);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
            resObj.insert(it.key(), it.value());
        }
    }

    return makeOk(resObj);
}

QJsonObject AiDwgEngine::analyzeMepNetwork(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    const bool wantAnnotate = args.value(QStringLiteral("annotate_dwg")).toBool(false) ||
                              !args.value(QStringLiteral("output_annotated_dwg")).toString().trimmed().isEmpty() ||
                              !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty();
    QString annOutPath = args.value(QStringLiteral("output_annotated_dwg")).toString().trimmed();
    if (annOutPath.isEmpty()) annOutPath = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (wantAnnotate && annOutPath.isEmpty()) {
        annOutPath = tempDir + QStringLiteral("%1_mep_calc_%2.%3").arg(slug, uid, ext);
    }

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), QStringLiteral("analyze_mep_network"));
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath));
    if (!annOutPath.isEmpty()) {
        req.insert(QStringLiteral("output_annotated_dwg"), QDir::toNativeSeparators(annOutPath));
    }

    const QJsonObject resp = runDwgCore(req, 90000);
    if (cleanup) QFile::remove(srcPath);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    resObj.insert(QStringLiteral("plot_id"), plotId);
    resObj.insert(QStringLiteral("title"), title);

    const QString savedAnn = resObj.value(QStringLiteral("annotated_dwg_path")).toString();
    if (!savedAnn.isEmpty() && QFileInfo::exists(savedAnn)) {
        resObj.insert(QStringLiteral("output_path"), savedAnn);
        resObj.insert(QStringLiteral("edited"), true);

        if (args.value(QStringLiteral("also_render_preview")).toBool(true)) {
            const QString visPng = tempDir + QStringLiteral("mep_calc_vis_%1.png").arg(uid);
            const int renderMaxPx = qBound(1000, args.value(QStringLiteral("max_px")).toInt(3200), 3200);
            QJsonObject renReq{
                {QStringLiteral("op"), QStringLiteral("render_region")},
                {QStringLiteral("file_path"), savedAnn},
                {QStringLiteral("output_path"), QDir::toNativeSeparators(visPng)},
                {QStringLiteral("max_px"), renderMaxPx},
                {QStringLiteral("show_grid"), false}
            };
            if (args.contains(QStringLiteral("xref_map"))) renReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
            if (args.contains(QStringLiteral("xref_fade"))) renReq.insert(QStringLiteral("xref_fade"), args.value(QStringLiteral("xref_fade")));
            const QJsonObject renResp = runDwgCore(renReq, 60000);
            if (renResp.value(QStringLiteral("ok")).toBool() && QFileInfo::exists(visPng)) {
                const QString dataUrl = encodeFileToJpegDataUrl(visPng, qMin(renderMaxPx, 1800), 86);
                if (!dataUrl.isEmpty()) {
                    resObj.insert(QStringLiteral("preview_image_path"), QDir::toNativeSeparators(visPng));
                    resObj.insert(QStringLiteral("_vision_images"), QJsonArray{
                        QJsonObject{
                            {QStringLiteral("label"), QStringLiteral("Инженерный расчёт сети + таблица ГОСТ — %1").arg(title)},
                            {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                            {QStringLiteral("data_url"), dataUrl}
                        }
                    });
                }
            }
        }

        const QJsonObject up = applyOptionalUpload(savedAnn, plotId, args);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
            resObj.insert(it.key(), it.value());
        }
    }

    return makeOk(resObj);
}

QJsonObject AiDwgEngine::extractDwgBlockCatalog(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    QJsonObject req{
        {QStringLiteral("op"), QStringLiteral("extract_block_catalog")},
        {QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath)},
        {QStringLiteral("query"), args.value(QStringLiteral("query")).toString(args.value(QStringLiteral("filter")).toString())},
        {QStringLiteral("max_blocks"), args.value(QStringLiteral("max_blocks")).toInt(150)}
    };
    const QJsonObject resp = runDwgCore(req, 45000);
    if (cleanup) QFile::remove(srcPath);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    resObj.insert(QStringLiteral("plot_id"), plotId);
    resObj.insert(QStringLiteral("title"), title);
    return makeOk(resObj);
}

QJsonObject AiDwgEngine::extractDwgTemplate(const QJsonObject &args)
{
    QJsonArray filesArr = args.value(QStringLiteral("file_paths")).toArray();
    const QString singlePath = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (!singlePath.isEmpty()) {
        bool exists = false;
        for (const QJsonValue &v : filesArr) {
            if (v.toString().compare(singlePath, Qt::CaseInsensitive) == 0) {
                exists = true;
                break;
            }
        }
        if (!exists) filesArr.append(singlePath);
    }
    if (filesArr.isEmpty()) {
        return makeError(QStringLiteral("extractDwgTemplate requires at least one file_path or file_paths entry."));
    }

    QJsonArray nativeFiles;
    for (const QJsonValue &v : filesArr) {
        const QString p = v.toString().trimmed();
        if (!p.isEmpty()) nativeFiles.append(QDir::toNativeSeparators(p));
    }

    QJsonObject req{
        {QStringLiteral("op"), QStringLiteral("extract_template")},
        {QStringLiteral("file_paths"), nativeFiles}
    };
    const QJsonObject resp = runDwgCore(req, 60000);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }
    return makeOk(resp.value(QStringLiteral("result")).toObject());
}

QJsonObject AiDwgEngine::publishDwgAlbum(const QJsonObject &args)
{
    // Route a single local Office document directly to convertToPdf without requiring AiDwgCore.
    {
        static const QSet<QString> kOfficeExts = {
            QStringLiteral("docx"), QStringLiteral("doc"),
            QStringLiteral("xlsx"), QStringLiteral("xls"),
            QStringLiteral("rtf"), QStringLiteral("odt")
        };
        const QJsonArray drawingsArr = args.value(QStringLiteral("drawings")).toArray();
        const QJsonArray sourcesArr = args.value(QStringLiteral("sources")).toArray();
        const bool hasDir = !args.value(QStringLiteral("input_dir")).toString().trimmed().isEmpty() ||
                            !args.value(QStringLiteral("folder_path")).toString().trimmed().isEmpty();
        QString singleOfficePath;
        auto extractPathFromEntry = [](const QJsonValue &v) -> QString {
            if (v.isString()) return v.toString().trimmed();
            if (v.isObject()) return v.toObject().value(QStringLiteral("file_path")).toString().trimmed();
            return QString();
        };
        if (!hasDir) {
            const QString topFp = args.value(QStringLiteral("file_path")).toString().trimmed();
            if (!topFp.isEmpty() && drawingsArr.isEmpty() && sourcesArr.isEmpty()) {
                singleOfficePath = topFp;
            } else if (drawingsArr.size() == 1 && sourcesArr.isEmpty() && topFp.isEmpty()) {
                singleOfficePath = extractPathFromEntry(drawingsArr.at(0));
            } else if (sourcesArr.size() == 1 && drawingsArr.isEmpty() && topFp.isEmpty()) {
                singleOfficePath = extractPathFromEntry(sourcesArr.at(0));
            }
        }
        if (!singleOfficePath.isEmpty() && kOfficeExts.contains(QFileInfo(singleOfficePath).suffix().toLower())) {
            QJsonObject conv = args;
            conv.insert(QStringLiteral("file_path"), singleOfficePath);
            if (!conv.contains(QStringLiteral("output_path")) && conv.contains(QStringLiteral("output_pdf"))) {
                conv.insert(QStringLiteral("output_path"), conv.value(QStringLiteral("output_pdf")));
            }
            return AiCadOfficeEngine::convertToPdf(conv);
        }
    }
    // Ready PDFs and scans are stitched as they are, without a drawing engine.
    if (!args.value(QStringLiteral("sources")).toArray().isEmpty()) {
        for (const char *k : {"drawings", "input_dir", "folder_path"}) {
            const QJsonValue v = args.value(QLatin1String(k));
            if (!v.toArray().isEmpty() || !v.toString().trimmed().isEmpty()) {
                return QJsonObject{{QStringLiteral("ok"), false},
                                   {QStringLiteral("error"),
                                    QStringLiteral("Укажите либо sources (готовые PDF и сканы), либо чертежи (%1), но не вместе: "
                                                   "сначала выпустите альбом из DWG, затем сшейте его с остальными PDF.")
                                        .arg(QLatin1String(k))}};
            }
        }
        QJsonObject merge = args;
        if (!merge.contains(QStringLiteral("output_path"))) {
            merge.insert(QStringLiteral("output_path"), merge.value(QStringLiteral("output_pdf")));
        }
        if (!merge.contains(QStringLiteral("title"))) {
            merge.insert(QStringLiteral("title"), merge.value(QStringLiteral("album_title")));
        }
        return AiCadOfficeEngine::mergePdfFiles(merge);
    }
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QJsonArray resolvedDrawings;
    QStringList tempToRemove;

    QJsonArray albumSupportDirs;
    auto collectAlbumSupportForPlot = [&](int pid) {
        if (pid <= 0 || !QCoreApplication::instance() ||
            QThread::currentThread() != QCoreApplication::instance()->thread()) {
            return;
        }
        QString supDir;
        QJsonArray meta;
        AiHostRegistry::host()->resolveDrawingCompanionFiles(pid, supDir, meta);
        if (!supDir.isEmpty()) {
            bool exists = false;
            for (const QJsonValue &ev : albumSupportDirs) {
                if (ev.toString().compare(supDir, Qt::CaseInsensitive) == 0) { exists = true; break; }
            }
            if (!exists) albumSupportDirs.append(supDir);
        }
    };
    for (const QJsonValue &sv : args.value(QStringLiteral("support_dirs")).toArray()) {
        if (!sv.toString().trimmed().isEmpty()) albumSupportDirs.append(sv.toString().trimmed());
    }

    const QJsonArray inputDrawings = args.contains(QStringLiteral("_prepared_drawings"))
        ? args.value(QStringLiteral("_prepared_drawings")).toArray()
        : args.value(QStringLiteral("drawings")).toArray();

    for (int i = 0; i < inputDrawings.size(); ++i) {
        const QJsonValue dv = inputDrawings.at(i);
        QJsonObject d = dv.isObject() ? dv.toObject() : QJsonObject{{QStringLiteral("file_path"), dv.toString()}};
        QString fp = d.value(QStringLiteral("file_path")).toString().trimmed();
        const int pid = d.value(QStringLiteral("plot_id")).toInt(0);
        if (pid > 0) collectAlbumSupportForPlot(pid);
        if (fp.isEmpty() && pid > 0) {
            auto *host = AiHostRegistry::host();
            fp = tempDir + QStringLiteral("alb_%1_%2_%3.dwg").arg(uid).arg(i).arg(pid);
            if (!host->downloadDocumentFile(pid, fp)) continue;
            tempToRemove << fp;
            AiHostDocumentInfo docInfo;
            if (host->getDocumentInfo(pid, docInfo)) {
                if (d.value(QStringLiteral("code")).toString().trimmed().isEmpty())
                    d.insert(QStringLiteral("code"), docInfo.code.trimmed());
                if (d.value(QStringLiteral("sheet")).toString().trimmed().isEmpty())
                    d.insert(QStringLiteral("sheet"), docInfo.sheet.trimmed());
                if (d.value(QStringLiteral("name")).toString().trimmed().isEmpty())
                    d.insert(QStringLiteral("name"), docInfo.name.trimmed());
            }
        }
        if (!fp.isEmpty() && QFileInfo::exists(fp)) {
            d.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(fp));
            resolvedDrawings.append(d);
        }
    }

    const int projectId = args.value(QStringLiteral("project_id")).toInt(0);
    const QString section = args.value(QStringLiteral("section")).toString().trimmed();
    if (resolvedDrawings.isEmpty() && projectId > 0) {
        auto *host = AiHostRegistry::host();
        const int maxSheets = qBound(1, args.value(QStringLiteral("max_drawings")).toInt(20), 40);
        const QList<AiHostDocumentInfo> docs = host->listProjectDrawings(projectId, section, maxSheets);
        for (const AiHostDocumentInfo &docInfo : docs) {
            const QString fp = tempDir + QStringLiteral("alb_%1_%2.dwg").arg(uid).arg(docInfo.id);
            if (host->downloadDocumentFile(docInfo.id, fp)) {
                tempToRemove << fp;
                resolvedDrawings.append(QJsonObject{
                    {QStringLiteral("file_path"), QDir::toNativeSeparators(fp)},
                    {QStringLiteral("code"), docInfo.code.trimmed()},
                    {QStringLiteral("sheet"), docInfo.sheet.trimmed()},
                    {QStringLiteral("name"), docInfo.name.trimmed()}
                });
            }
        }
    }

    auto cleanupTemps = [&]() {
        for (const QString &f : tempToRemove) QFile::remove(f);
    };

    const QString inputDirRaw = args.value(QStringLiteral("input_dir")).toString().trimmed();
    const QString folderPathRaw = args.value(QStringLiteral("folder_path")).toString().trimmed();
    if (!inputDirRaw.isEmpty() && !folderPathRaw.isEmpty() &&
        QDir::cleanPath(QFileInfo(inputDirRaw).absoluteFilePath()) !=
            QDir::cleanPath(QFileInfo(folderPathRaw).absoluteFilePath())) {
        cleanupTemps();
        return makeError(QStringLiteral("Указаны конфликтующие input_dir и folder_path."));
    }
    const QString inputDir = inputDirRaw.isEmpty() ? folderPathRaw : inputDirRaw;

    if (resolvedDrawings.isEmpty() && inputDir.isEmpty()) {
        cleanupTemps();
        return makeError(QStringLiteral("Укажите drawings[] (plot_id или file_path), input_dir либо project_id (+ section) для публикации альбома DWG в PDF."));
    }

    QString outDir = args.value(QStringLiteral("output_dir")).toString().trimmed();
    if (outDir.isEmpty()) {
        outDir = tempDir + QStringLiteral("album_%1").arg(uid);
    }
    QDir().mkpath(outDir);

    const QString outputMode = args.value(QStringLiteral("output_mode")).toString(QStringLiteral("merged")).trimmed().toLower();
    QString outPdf = args.value(QStringLiteral("output_pdf")).toString().trimmed();
    if (outPdf.isEmpty()) outPdf = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (outPdf.isEmpty() && outputMode != QLatin1String("per_layout")) {
        outPdf = outDir + QStringLiteral("/album_%1.pdf").arg(uid);
    }
    const QString contactPng = outDir + QStringLiteral("/album_contact.png");

    // Optional AutoCAD Core Console PDF plotting path (explicit use_autocad_plot=true)
    if (args.value(QStringLiteral("use_autocad_plot")).toBool(false)) {
        const QString acExe = findAcCoreConsole(args.value(QStringLiteral("autocad_console_path")).toString().trimmed());
        if (acExe.isEmpty()) {
            cleanupTemps();
            return makeError(QStringLiteral("autocad_console_unavailable: accoreconsole.exe не найден на этом ПК. "
                                            "Отключите use_autocad_plot для печати встроенным ядром AiDwgCore."));
        }
        if (resolvedDrawings.isEmpty() && !inputDir.isEmpty() && QDir(inputDir).exists()) {
            const bool recursive = args.value(QStringLiteral("recursive")).toBool(false);
            QStringList readRoots;
            for (const QJsonValue &rv : args.value(QStringLiteral("_allowed_folders")).toArray()) {
                const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(rv.toString(), false);
                if (!c.isEmpty()) readRoots.append(c);
            }
            const QString accessMode = args.value(QStringLiteral("_access_mode")).toString();
            const bool enforceRoots = accessMode.startsWith(QLatin1String("Interactive")) && !readRoots.isEmpty();
            QDirIterator it(inputDir, {QStringLiteral("*.dwg"), QStringLiteral("*.dxf")},
                            QDir::Files, recursive ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
            while (it.hasNext()) {
                const QString fp = it.next();
                if (enforceRoots) {
                    const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(fp, false);
                    if (c.isEmpty() || !AiFileBoundaryPolicy::isCanonicalPathInsideRoots(c, readRoots)) continue;
                }
                resolvedDrawings.append(QJsonObject{{QStringLiteral("file_path"), QDir::toNativeSeparators(fp)}});
            }
        }
        if (resolvedDrawings.isEmpty()) {
            cleanupTemps();
            return makeError(QStringLiteral("Не найдено ни одного DWG/DXF для печати через AutoCAD Core Console."));
        }

        QString primarySupportDir;
        for (const QJsonValue &sv : albumSupportDirs) {
            const QString sd = sv.toString().trimmed();
            if (!sd.isEmpty() && QDir(sd).exists()) {
                primarySupportDir = sd;
                break;
            }
        }

        struct PaperPair { QString en; QString ru; };
        auto mapPaperSize = [](const QString &fmt) -> PaperPair {
            const QString f = fmt.trimmed().toUpper();
            if (f.startsWith(QLatin1String("A4"))) {
                return {QStringLiteral("ISO full bleed A4 (297.00 x 210.00 MM)"),
                        QStringLiteral("ISO без полей A4 (297.00 x 210.00 мм)")};
            }
            if (f.startsWith(QLatin1String("A2"))) {
                return {QStringLiteral("ISO full bleed A2 (594.00 x 420.00 MM)"),
                        QStringLiteral("ISO без полей A2 (594.00 x 420.00 мм)")};
            }
            if (f.startsWith(QLatin1String("A1"))) {
                return {QStringLiteral("ISO full bleed A1 (841.00 x 594.00 MM)"),
                        QStringLiteral("ISO без полей A1 (841.00 x 594.00 мм)")};
            }
            if (f.startsWith(QLatin1String("A0"))) {
                return {QStringLiteral("ISO full bleed A0 (1189.00 x 841.00 MM)"),
                        QStringLiteral("ISO без полей A0 (1189.00 x 841.00 мм)")};
            }
            return {QStringLiteral("ISO full bleed A3 (420.00 x 297.00 MM)"),
                    QStringLiteral("ISO без полей A3 (420.00 x 297.00 мм)")};
        };
        const PaperPair defaultPaper = mapPaperSize(args.value(QStringLiteral("paper_format")).toString());
        const bool skipEmptyLayouts = args.value(QStringLiteral("skip_empty_layouts")).toBool(true);
        QString defaultCtb = QStringLiteral(".");
        const QString plotStylePath = args.contains(QStringLiteral("plot_style_path"))
            ? resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")).trimmed()
            : QString();
        const QString plotStyleName = args.value(QStringLiteral("plot_style")).toString().trimmed().toLower();
        if (!plotStylePath.isEmpty() && QFileInfo::exists(plotStylePath)) {
            defaultCtb = QDir::fromNativeSeparators(QFileInfo(plotStylePath).absoluteFilePath());
        } else if (plotStyleName == QLatin1String("monochrome") || plotStyleName == QLatin1String("mono")) {
            defaultCtb = QStringLiteral("monochrome.ctb");
        } else if (plotStyleName == QLatin1String("color") || plotStyleName == QLatin1String("none")) {
            defaultCtb = QStringLiteral(".");
        }

        QStringList topLayouts;
        for (const QJsonValue &lv : args.value(QStringLiteral("layouts")).toArray()) {
            const QString ln = lv.toString().trimmed();
            if (!ln.isEmpty()) topLayouts.append(ln);
        }

        QJsonArray plottedPdfs;
        QString lastAcLog, lastAcErr;
        for (int di = 0; di < resolvedDrawings.size(); ++di) {
            const QJsonObject d = resolvedDrawings.at(di).toObject();
            const QString srcPath = d.value(QStringLiteral("file_path")).toString().trimmed();
            if (srcPath.isEmpty() || !QFileInfo::exists(srcPath)) continue;

            const PaperPair paper = d.value(QStringLiteral("paper_format")).toString().trimmed().isEmpty()
                ? defaultPaper
                : mapPaperSize(d.value(QStringLiteral("paper_format")).toString());
            QString ctb = defaultCtb;
            const QString dCtbPath = d.value(QStringLiteral("plot_style_path")).toString().trimmed();
            if (!dCtbPath.isEmpty() && QFileInfo::exists(dCtbPath)) {
                ctb = QDir::fromNativeSeparators(QFileInfo(dCtbPath).absoluteFilePath());
            } else if (d.value(QStringLiteral("plot_style")).toString().trimmed().compare(QLatin1String("monochrome"), Qt::CaseInsensitive) == 0) {
                ctb = QStringLiteral("monochrome.ctb");
            }

            QStringList reqLayouts = topLayouts;
            const QString dLay = d.value(QStringLiteral("layout")).toString().trimmed();
            if (!dLay.isEmpty()) {
                reqLayouts = QStringList{dLay};
            }
            QString reqLayoutsLisp = QStringLiteral("nil");
            if (!reqLayouts.isEmpty()) {
                QStringList quoted;
                for (const QString &ln : reqLayouts) {
                    quoted.append(QStringLiteral("\"%1\"").arg(lispEscape(ln)));
                }
                reqLayoutsLisp = QStringLiteral("(list %1)").arg(quoted.join(QLatin1Char(' ')));
            }

            const QString manifestPath = QDir::fromNativeSeparators(
                QDir(outDir).filePath(QStringLiteral("acad_manifest_%1.txt").arg(di)));
            QFile::remove(manifestPath);
            const QString pdfPrefix = QDir::fromNativeSeparators(
                QDir(outDir).filePath(QStringLiteral("acad_d%1_").arg(di)));

            const QString plotLisp = QStringLiteral(
                "(defun vp_run_plot_cmd (outpdf paper ctb)\n"
                "  (if (= (getvar \"TILEMODE\") 1)\n"
                "    (vl-catch-all-apply (function (lambda () (command \"_.-PLOT\" \"_Yes\" \"\" \"DWG To PDF.pc3\" paper \"_Millimeters\" \"_Landscape\" \"_No\" \"_Extents\" \"_Fit\" \"_Center\" \"_Yes\" ctb \"_Yes\" \"\" outpdf \"_No\" \"_Yes\"))) nil)\n"
                "    (vl-catch-all-apply (function (lambda () (command \"_.-PLOT\" \"_Yes\" \"\" \"DWG To PDF.pc3\" paper \"_Millimeters\" \"_Landscape\" \"_No\" \"_Extents\" \"_Fit\" \"_Center\" \"_Yes\" ctb \"_Yes\" \"_No\" \"_No\" \"_No\" outpdf \"_No\" \"_Yes\"))) nil))\n"
                "  (if (> (getvar \"CMDACTIVE\") 0) (command))\n"
                ")\n"
                "(defun vp_plot_one (lay outpdf paper_en paper_ru ctb manifest / mf paper)\n"
                "  (if (and outpdf (> (strlen outpdf) 0))\n"
                "    (progn\n"
                "      (if (findfile outpdf) (vl-file-delete outpdf))\n"
                "      (if (= (strcase lay) \"MODEL\")\n"
                "        (vl-catch-all-apply 'setvar (list \"TILEMODE\" 1))\n"
                "        (vl-catch-all-apply 'setvar (list \"CTAB\" lay)))\n"
                "      (setq paper (if (wcmatch (strcase (getvar \"LOCALE\")) \"RU*\") paper_ru paper_en))\n"
                "      (vp_run_plot_cmd outpdf paper ctb)\n"
                "      (if (not (findfile outpdf))\n"
                "        (vp_run_plot_cmd outpdf \"\" ctb))\n"
                "      (if (findfile outpdf)\n"
                "        (progn\n"
                "          (setq mf (open manifest \"a\"))\n"
                "          (if mf (progn (write-line (strcat lay \"\\t\" outpdf) mf) (close mf)))))\n"
                "    )\n"
                "  )\n"
                ")\n"
                "(defun vp_get_layouts (/ dict out item ename name)\n"
                "  (setq dict (dictsearch (namedobjdict) \"ACAD_LAYOUT\") out '())\n"
                "  (if dict\n"
                "    (foreach item dict\n"
                "      (if (= (car item) 3)\n"
                "        (progn\n"
                "          (setq name (cdr item))\n"
                "          (if (and name (/= (strcase name) \"MODEL\"))\n"
                "            (setq out (append out (list name))))))))\n"
                "  out\n"
                ")\n"
                "(defun vp_plot_album_main (req_lays pdf_prefix paper_en paper_ru ctb manifest skip_empty / lays target idx lay ss outpdf)\n"
                "  (setvar \"CMDECHO\" 0)\n"
                "  (setvar \"FILEDIA\" 0)\n"
                "  (setvar \"CMDDIA\" 0)\n"
                "  (setvar \"BACKGROUNDPLOT\" 0)\n"
                "  (setq target '())\n"
                "  (if req_lays\n"
                "    (setq target req_lays)\n"
                "    (progn\n"
                "      (setq lays (vp_get_layouts))\n"
                "      (foreach lay lays\n"
                "        (if (= skip_empty 1)\n"
                "          (progn (setq ss (ssget \"_X\" (list (cons 410 lay)))) (if (and ss (> (sslength ss) 0)) (setq target (append target (list lay)))))\n"
                "          (setq target (append target (list lay)))))\n"
                "      (if (null target) (setq target (list \"Model\")))\n"
                "    ))\n"
                "  (setq idx 0)\n"
                "  (foreach lay target\n"
                "    (setq idx (1+ idx))\n"
                "    (setq outpdf (strcat pdf_prefix \"p\" (itoa idx) \".pdf\"))\n"
                "    (vp_plot_one lay outpdf paper_en paper_ru ctb manifest))\n"
                ")\n"
                "(vp_plot_album_main %1 \"%2\" \"%3\" \"%4\" \"%5\" \"%6\" %7)\n")
                .arg(reqLayoutsLisp,
                     lispEscape(pdfPrefix),
                     lispEscape(paper.en),
                     lispEscape(paper.ru),
                     lispEscape(ctb),
                     lispEscape(manifestPath))
                .arg(skipEmptyLayouts ? 1 : 0);

            QString acLog, acErr;
            (void)runAcCoreScript(acExe, srcPath, plotLisp, QString(), 120000, &acLog, &acErr, true, primarySupportDir);
            if (!acLog.trimmed().isEmpty()) lastAcLog = acLog;
            if (!acErr.trimmed().isEmpty()) lastAcErr = acErr;

            QFile mf(manifestPath);
            if (mf.open(QIODevice::ReadOnly)) {
                const QByteArray raw = mf.readAll();
                mf.close();
                QString txt = QString::fromUtf8(raw);
                if (txt.contains(QChar(0xFFFD))) txt = QString::fromLocal8Bit(raw);
                const QString drawLabel = !d.value(QStringLiteral("name")).toString().trimmed().isEmpty()
                    ? d.value(QStringLiteral("name")).toString().trimmed()
                    : QFileInfo(srcPath).baseName();
                for (const QString &line : txt.split(QLatin1Char('\n'))) {
                    const QString t = line.trimmed();
                    if (t.isEmpty()) continue;
                    const int tab = t.indexOf(QLatin1Char('\t'));
                    const QString layName = (tab >= 0) ? t.left(tab).trimmed() : QStringLiteral("Model");
                    const QString pdfPath = (tab >= 0) ? t.mid(tab + 1).trimmed() : t;
                    if (!pdfPath.isEmpty() && QFileInfo::exists(pdfPath) && QFileInfo(pdfPath).size() > 200) {
                        plottedPdfs.append(QJsonObject{
                            {QStringLiteral("layout"), layName},
                            {QStringLiteral("file_path"), QDir::toNativeSeparators(pdfPath)},
                            {QStringLiteral("label"), QStringLiteral("%1 — %2").arg(drawLabel, layName)}
                        });
                    }
                }
            }
            QFile::remove(manifestPath);
        }

        if (plottedPdfs.isEmpty()) {
            QStringList tail;
            for (const QString &ln : lastAcLog.split(QLatin1Char('\n'))) {
                const QString tl = ln.trimmed();
                if (!tl.isEmpty()) tail.append(tl.left(200));
            }
            while (tail.size() > 8) tail.removeFirst();
            cleanupTemps();
            return makeError(QStringLiteral("AutoCAD Core Console не создал PDF-файлы. %1%2")
                                 .arg(lastAcErr.trimmed().isEmpty() ? QString() : (lastAcErr.trimmed() + QStringLiteral(" ")),
                                      tail.isEmpty() ? QString() : (QStringLiteral("Вывод консоли:\n") + tail.join(QLatin1Char('\n')))));
        }

        QString savedPdf;
        int totalPages = plottedPdfs.size();
        if (outputMode != QLatin1String("per_layout") && !outPdf.isEmpty()) {
            QDir().mkpath(QFileInfo(outPdf).absolutePath());
            if (plottedPdfs.size() == 1) {
                const QString singleSrc = plottedPdfs.first().toObject().value(QStringLiteral("file_path")).toString();
                if (QFileInfo(singleSrc).absoluteFilePath().compare(QFileInfo(outPdf).absoluteFilePath(), Qt::CaseInsensitive) == 0) {
                    savedPdf = outPdf;
                } else {
                    QFile inF(singleSrc);
                    QSaveFile outF(outPdf);
                    if (inF.open(QIODevice::ReadOnly) && outF.open(QIODevice::WriteOnly)) {
                        outF.write(inF.readAll());
                        inF.close();
                        if (AiFileBoundaryPolicy::commitChecked(outF)) {
                            savedPdf = outPdf;
                        }
                    }
                }
            } else {
                QJsonArray mergeSources;
                for (const QJsonValue &pv : plottedPdfs) {
                    const QJsonObject po = pv.toObject();
                    mergeSources.append(QJsonObject{
                        {QStringLiteral("file_path"), po.value(QStringLiteral("file_path")).toString()},
                        {QStringLiteral("label"), po.value(QStringLiteral("label")).toString()}
                    });
                }
                const QJsonObject merged = AiPdfMerger::merge(QJsonObject{
                    {QStringLiteral("sources"), mergeSources},
                    {QStringLiteral("output_path"), outPdf},
                    {QStringLiteral("title"), args.value(QStringLiteral("album_title")).toString(QStringLiteral("Альбом PDF (AutoCAD)"))},
                    {QStringLiteral("add_bookmarks"), true}
                });
                if (merged.value(QStringLiteral("ok")).toBool(false)) {
                    const QJsonObject mr = merged.value(QStringLiteral("result")).toObject();
                    savedPdf = mr.value(QStringLiteral("output_path")).toString(outPdf);
                    totalPages = mr.value(QStringLiteral("total_pages")).toInt(totalPages);
                }
            }
        }

        // Optional visual contact sheet PNG via Qt6Pdf
        QJsonArray visionImages;
        QString savedContact;
        const bool renderContact = args.value(QStringLiteral("render_contact_sheet")).toBool(true);
        const QString pdfForPreview = !savedPdf.isEmpty()
            ? savedPdf
            : plottedPdfs.first().toObject().value(QStringLiteral("file_path")).toString();
        if (renderContact && !pdfForPreview.isEmpty() && QFileInfo::exists(pdfForPreview)) {
#ifdef _DEBUG
            const QString pdfDll = QStringLiteral("Qt6Pdfd");
#else
            const QString pdfDll = QStringLiteral("Qt6Pdf");
#endif
            QLibrary pdfLib(pdfDll);
            if (pdfLib.load()) {
                QPdfDocument pdf;
                if (pdf.load(pdfForPreview) == QPdfDocument::Error::None && pdf.pageCount() > 0) {
                    totalPages = pdf.pageCount();
                    const int showPages = qMin(pdf.pageCount(), 4);
                    if (showPages == 1) {
                        QSizeF pt = pdf.pagePointSize(0);
                        if (!pt.isValid() || pt.width() <= 0) pt = QSizeF(842.0, 595.0);
                        const double sc = 1600.0 / qMax(pt.width(), pt.height());
                        const QImage img = compositeWhite(pdf.render(0, QSize(qMax(120, int(pt.width() * sc)),
                                                                              qMax(120, int(pt.height() * sc)))));
                        if (!img.isNull() && img.save(contactPng, "PNG")) savedContact = contactPng;
                    } else {
                        const int cols = 2;
                        const int rows = (showPages + 1) / 2;
                        const int cellW = 820, cellH = 580, pad = 16;
                        QImage sheet(cols * cellW + (cols + 1) * pad, rows * cellH + (rows + 1) * pad, QImage::Format_RGB32);
                        sheet.fill(Qt::white);
                        QPainter p(&sheet);
                        for (int i = 0; i < showPages; ++i) {
                            QSizeF pt = pdf.pagePointSize(i);
                            if (!pt.isValid() || pt.width() <= 0) pt = QSizeF(842.0, 595.0);
                            const double sc = qMin(double(cellW - 8) / pt.width(), double(cellH - 8) / pt.height());
                            const QImage img = compositeWhite(pdf.render(i, QSize(qMax(80, int(pt.width() * sc)),
                                                                                  qMax(80, int(pt.height() * sc)))));
                            const int col = i % cols, row = i / cols;
                            const int x = pad + col * (cellW + pad) + (cellW - img.width()) / 2;
                            const int y = pad + row * (cellH + pad) + (cellH - img.height()) / 2;
                            p.setPen(QColor(210, 214, 220));
                            p.drawRect(pad + col * (cellW + pad), pad + row * (cellH + pad), cellW, cellH);
                            p.drawImage(x, y, img);
                        }
                        p.end();
                        if (sheet.save(contactPng, "PNG")) savedContact = contactPng;
                    }
                    if (!savedContact.isEmpty() && QFileInfo::exists(savedContact)) {
                        const QString dataUrl = encodeFileToJpegDataUrl(savedContact, 1800, 86);
                        if (!dataUrl.isEmpty()) {
                            visionImages.append(QJsonObject{
                                {QStringLiteral("label"), QStringLiteral("Контактный лист PDF (AutoCAD, %1 стр.)").arg(totalPages)},
                                {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                                {QStringLiteral("data_url"), dataUrl}
                            });
                        }
                    }
                }
            }
        }

        QStringList tailLines;
        for (const QString &ln : lastAcLog.split(QLatin1Char('\n'))) {
            const QString tl = ln.trimmed();
            if (!tl.isEmpty()) tailLines.append(tl.left(240));
        }
        while (tailLines.size() > 20) tailLines.removeFirst();

        QJsonObject resObj{
            {QStringLiteral("engine"), QStringLiteral("AutoCAD Core Console (accoreconsole.exe)")},
            {QStringLiteral("acad_console"), acExe},
            {QStringLiteral("output_dir"), QDir::toNativeSeparators(outDir)},
            {QStringLiteral("per_layout_pdfs"), plottedPdfs},
            {QStringLiteral("total_pages"), totalPages},
            {QStringLiteral("console_tail"), tailLines.join(QLatin1Char('\n'))}
        };
        if (!savedPdf.isEmpty()) {
            resObj.insert(QStringLiteral("output_pdf"), QDir::toNativeSeparators(savedPdf));
            resObj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(savedPdf));
        }
        if (!savedContact.isEmpty()) {
            resObj.insert(QStringLiteral("contact_sheet_png"), QDir::toNativeSeparators(savedContact));
        }
        if (!visionImages.isEmpty()) {
            resObj.insert(QStringLiteral("_vision_images"), visionImages);
        }
        if (!savedPdf.isEmpty() && QFileInfo::exists(savedPdf)) {
            QJsonObject upArgs = args;
            if (upArgs.value(QStringLiteral("target_project_id")).toInt(0) <= 0 && projectId > 0 &&
                args.value(QStringLiteral("upload_to_project")).toBool(false)) {
                upArgs.insert(QStringLiteral("target_project_id"), projectId);
            }
            const QJsonObject up = applyOptionalUpload(savedPdf, 0, upArgs);
            for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
                resObj.insert(it.key(), it.value());
            }
        }
        cleanupTemps();
        return makeOk(resObj);
    }

    QJsonObject req = args;
    if (!albumSupportDirs.isEmpty()) req.insert(QStringLiteral("support_dirs"), albumSupportDirs);
    if (args.contains(QStringLiteral("plot_style_path"))) req.insert(QStringLiteral("plot_style_path"), resolvedAuxiliaryInputPath(args, QStringLiteral("plot_style_path")));
    req.insert(QStringLiteral("op"), QStringLiteral("publish_dwg_album"));
    if (!resolvedDrawings.isEmpty())
        req.insert(QStringLiteral("drawings"), resolvedDrawings);
    if (!inputDir.isEmpty()) {
        req.insert(QStringLiteral("input_dir"), QDir::toNativeSeparators(inputDir));
        req.remove(QStringLiteral("folder_path"));
    }
    req.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(outDir));
    if (!outPdf.isEmpty()) {
        req.insert(QStringLiteral("output_pdf"), QDir::toNativeSeparators(outPdf));
    } else {
        req.remove(QStringLiteral("output_pdf"));
        req.remove(QStringLiteral("output_path"));
    }
    req.insert(QStringLiteral("contact_sheet_png"), QDir::toNativeSeparators(contactPng));
    forwardBoundaryArgsToDwgCore(args, req);

    const QJsonObject resp = runDwgCore(req, 150000);
    cleanupTemps();
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    const QString savedPdf = resObj.value(QStringLiteral("output_pdf")).toString();
    if (!savedPdf.isEmpty()) {
        resObj.insert(QStringLiteral("output_path"), savedPdf);
    }

    const QString savedContact = resObj.value(QStringLiteral("contact_sheet_png")).toString();
    if (!savedContact.isEmpty() && QFileInfo::exists(savedContact)) {
        const QString dataUrl = encodeFileToJpegDataUrl(savedContact, 1800, 86);
        if (!dataUrl.isEmpty()) {
            resObj.insert(QStringLiteral("_vision_images"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("label"), QStringLiteral("Контактный лист альбома PDF (%1 стр.)").arg(resObj.value(QStringLiteral("total_pages")).toInt(0))},
                    {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                    {QStringLiteral("data_url"), dataUrl}
                }
            });
        }
    }

    if (!savedPdf.isEmpty() && QFileInfo::exists(savedPdf)) {
        QJsonObject upArgs = args;
        if (upArgs.value(QStringLiteral("target_project_id")).toInt(0) <= 0 && projectId > 0 &&
            args.value(QStringLiteral("upload_to_project")).toBool(false)) {
            upArgs.insert(QStringLiteral("target_project_id"), projectId);
        }
        const QJsonObject up = applyOptionalUpload(savedPdf, 0, upArgs);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
            resObj.insert(it.key(), it.value());
        }
    }

    return makeOk(resObj);
}

QJsonObject AiDwgEngine::extractDwgBoq(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);

    QJsonArray resolvedFiles;
    QStringList tempToRemove;
    int singlePlotId = 0;

    if (args.contains(QStringLiteral("_prepared_files"))) {
        resolvedFiles = args.value(QStringLiteral("_prepared_files")).toArray();
    } else if (args.value(QStringLiteral("files")).isArray() && !args.value(QStringLiteral("files")).toArray().isEmpty()) {
        for (const QJsonValue &fv : args.value(QStringLiteral("files")).toArray()) {
            const QString p = fv.isObject() ? fv.toObject().value(QStringLiteral("file_path")).toString().trimmed() : fv.toString().trimmed();
            if (!p.isEmpty() && QFileInfo::exists(p)) resolvedFiles.append(QDir::toNativeSeparators(p));
        }
    } else if (args.value(QStringLiteral("plot_ids")).isArray() && !args.value(QStringLiteral("plot_ids")).toArray().isEmpty()) {
        int i = 0;
        for (const QJsonValue &pv : args.value(QStringLiteral("plot_ids")).toArray()) {
            const int pid = pv.toInt(0);
            if (pid <= 0) continue;
            const QString fp = tempDir + QStringLiteral("boq_%1_%2_%3.dwg").arg(uid).arg(++i).arg(pid);
            if (AiHostRegistry::host()->downloadDocumentFile(pid, fp)) {
                tempToRemove << fp;
                resolvedFiles.append(QDir::toNativeSeparators(fp));
            }
        }
    } else {
        QString srcPath, title, slug, ext, err;
        bool cleanup = false;
        if (!downloadSourceDwg(args, tempDir, uid, singlePlotId, srcPath, cleanup, title, slug, ext, err)) {
            return makeError(err);
        }
        if (cleanup) tempToRemove << srcPath;
        resolvedFiles.append(QDir::toNativeSeparators(srcPath));
    }

    auto cleanupTemps = [&]() {
        for (const QString &f : tempToRemove) QFile::remove(f);
    };

    if (resolvedFiles.isEmpty()) {
        cleanupTemps();
        return makeError(QStringLiteral("Не найдено ни одного DWG-чертежа для извлечения ВОР / спецификации ГОСТ 21.110."));
    }

    const bool wantSpecDwg = args.value(QStringLiteral("generate_spec_dwg")).toBool(false) ||
                             !args.value(QStringLiteral("output_spec_dwg")).toString().trimmed().isEmpty() ||
                             !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty();
    QString specDwgPath = args.value(QStringLiteral("output_spec_dwg")).toString().trimmed();
    if (specDwgPath.isEmpty()) specDwgPath = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (wantSpecDwg && specDwgPath.isEmpty()) {
        specDwgPath = tempDir + QStringLiteral("spec_gost_21_110_%1.dwg").arg(uid);
    }

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), QStringLiteral("extract_boq_takeoff"));
    req.remove(QStringLiteral("file_path"));
    req.insert(QStringLiteral("files"), resolvedFiles);
    if (!specDwgPath.isEmpty()) {
        req.insert(QStringLiteral("output_spec_dwg"), QDir::toNativeSeparators(specDwgPath));
    }

    const QJsonObject resp = runDwgCore(req, 120000);
    cleanupTemps();
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    const QString savedSpec = resObj.value(QStringLiteral("spec_dwg_path")).toString();
    if (!savedSpec.isEmpty() && QFileInfo::exists(savedSpec)) {
        resObj.insert(QStringLiteral("output_path"), savedSpec);

        if (args.value(QStringLiteral("also_render_preview")).toBool(true)) {
            const QString visPng = tempDir + QStringLiteral("boq_spec_%1.png").arg(uid);
            const QJsonObject renResp = runDwgCore(QJsonObject{
                {QStringLiteral("op"), QStringLiteral("render_region")},
                {QStringLiteral("file_path"), savedSpec},
                {QStringLiteral("layout"), QStringLiteral("Спецификация ГОСТ 21.110")},
                {QStringLiteral("output_path"), QDir::toNativeSeparators(visPng)},
                {QStringLiteral("show_grid"), false},
                {QStringLiteral("max_px"), 3200}
            }, 45000);
            if (renResp.value(QStringLiteral("ok")).toBool() && QFileInfo::exists(visPng)) {
                const QString dataUrl = encodeFileToJpegDataUrl(visPng, 1800, 86);
                if (!dataUrl.isEmpty()) {
                    resObj.insert(QStringLiteral("preview_image_path"), QDir::toNativeSeparators(visPng));
                    resObj.insert(QStringLiteral("_vision_images"), QJsonArray{
                        QJsonObject{
                            {QStringLiteral("label"), QStringLiteral("Лист спецификации ГОСТ 21.110-2013 (Форма 1)")},
                            {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                            {QStringLiteral("data_url"), dataUrl}
                        }
                    });
                }
            }
        }

        QJsonObject upArgs = args;
        if (upArgs.value(QStringLiteral("target_project_id")).toInt(0) <= 0 &&
            args.value(QStringLiteral("project_id")).toInt(0) > 0 &&
            args.value(QStringLiteral("upload_to_project")).toBool(false)) {
            upArgs.insert(QStringLiteral("target_project_id"), args.value(QStringLiteral("project_id")).toInt());
        }
        const QJsonObject up = applyOptionalUpload(savedSpec, 0, upArgs);
        for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
            resObj.insert(it.key(), it.value());
        }
    }

    return makeOk(resObj);
}

QJsonObject AiDwgEngine::autoDimensionDwg(const QJsonObject &args)
{
    const QString tempDir = defaultTempDir();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(8);
    int plotId = 0;
    QString srcPath, title, slug, ext, err;
    bool cleanup = false;
    if (!downloadSourceDwg(args, tempDir, uid, plotId, srcPath, cleanup, title, slug, ext, err)) {
        return makeError(err);
    }

    QString outPath = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (outPath.isEmpty()) {
        outPath = tempDir + QStringLiteral("%1_autodims_%2.%3").arg(slug, uid, ext);
    }

    QJsonObject req = args;
    req.insert(QStringLiteral("op"), QStringLiteral("auto_dimension_drawing"));
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcPath));
    req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outPath));

    const QJsonObject resp = runDwgCore(req, 75000);
    if (cleanup) QFile::remove(srcPath);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        return resp;
    }

    QJsonObject resObj = resp.value(QStringLiteral("result")).toObject();
    resObj.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outPath));
    resObj.insert(QStringLiteral("edited"), true);
    resObj.insert(QStringLiteral("plot_id"), plotId);
    resObj.insert(QStringLiteral("title"), title);

    if (args.value(QStringLiteral("also_render_preview")).toBool(true)) {
        const QString visPng = tempDir + QStringLiteral("autodims_vis_%1.png").arg(uid);
        const QString targetLay = resObj.value(QStringLiteral("auto_sheet_created")).toBool(false)
            ? resObj.value(QStringLiteral("sheet_name")).toString()
            : QStringLiteral("Model");
        QJsonObject renReq{
            {QStringLiteral("op"), QStringLiteral("render_region")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(outPath)},
            {QStringLiteral("layout"), targetLay},
            {QStringLiteral("output_path"), QDir::toNativeSeparators(visPng)},
            {QStringLiteral("show_grid"), false},
            {QStringLiteral("max_px"), 3200}
        };
        if (args.contains(QStringLiteral("xref_map"))) renReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
        const QJsonObject renResp = runDwgCore(renReq, 45000);
        if (renResp.value(QStringLiteral("ok")).toBool() && QFileInfo::exists(visPng)) {
            const QString dataUrl = encodeFileToJpegDataUrl(visPng, 1800, 86);
            if (!dataUrl.isEmpty()) {
                resObj.insert(QStringLiteral("preview_image_path"), QDir::toNativeSeparators(visPng));
                resObj.insert(QStringLiteral("_vision_images"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("label"), QStringLiteral("Автообразмеривание СПДС — %1").arg(targetLay)},
                        {QStringLiteral("mime"), QStringLiteral("image/jpeg")},
                        {QStringLiteral("data_url"), dataUrl}
                    }
                });
            }
        }
    }

    const QJsonObject up = applyOptionalUpload(outPath, plotId, args);
    for (auto it = up.constBegin(); it != up.constEnd(); ++it) {
        resObj.insert(it.key(), it.value());
    }
    return makeOk(resObj);
}

// =========================================================================
// ECO01 · native .las layer state management (no AutoCAD required)
// =========================================================================
QJsonObject AiDwgEngine::manageDwgLayerState(const QJsonObject &args)
{
    auto fail = [](const QString &code, const QString &message, const QJsonObject &extra = QJsonObject()) {
        QJsonObject o = extra;
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), message);
        o.insert(QStringLiteral("error_code"), code);
        if (!extra.isEmpty()) {
            o.insert(QStringLiteral("result"), extra);
        }
        return o;
    };

    QString action = args.value(QStringLiteral("action")).toString().trimmed().toLower();
    bool forceSaveIntoDictionary = false;
    if (action == QLatin1String("save_to_dwg")) {
        forceSaveIntoDictionary = true;
        action = QStringLiteral("apply");
    }
    if (action != QLatin1String("export") && action != QLatin1String("inspect") && action != QLatin1String("apply")) {
        return fail(QStringLiteral("invalid_action"),
                    QStringLiteral("Неизвестное действие manage_dwg_layer_state: '%1'. Допустимые действия: export | inspect | apply.")
                        .arg(action));
    }

    QStringList roots;
    for (const QJsonValue &v : args.value(QStringLiteral("_allowed_folders")).toArray()) {
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(v.toString(), false);
        if (!c.isEmpty() && !roots.contains(c, Qt::CaseInsensitive)) roots.append(c);
    }
    const QString accessMode = args.value(QStringLiteral("_access_mode")).toString();
    const bool interactive = accessMode.startsWith(QLatin1String("Interactive"));
    const bool sandboxOnly = args.value(QStringLiteral("_sandbox_temp_only")).toBool();

    auto resolvePath = [&](const QString &raw) -> QString {
        QString p = raw.trimmed();
        if (p.isEmpty()) return QString();
        if (QDir::isRelativePath(p)) {
            if (!roots.isEmpty()) p = QDir(roots.first()).filePath(p);
        }
        return QDir::cleanPath(QFileInfo(p).absoluteFilePath());
    };
    auto canonicalPath = [](const QString &abs) -> QString {
        return abs.trimmed().isEmpty() ? QString() : AiFileBoundaryPolicy::resolveCanonicalPath(abs, false);
    };
    QStringList tempRoots;
    for (const QString &t : {QDir::tempPath(), defaultTempDir()}) {
        const QString c = canonicalPath(t);
        if (!c.isEmpty() && !tempRoots.contains(c, Qt::CaseInsensitive)) tempRoots.append(c);
    }
    auto insideRoots = [](const QString &canon, const QStringList &rr) -> bool {
        return !canon.isEmpty() && !rr.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, rr);
    };
    auto checkWritePath = [&](const QString &outRaw, QString *resolvedOut, QString *errOut) -> bool {
        const QString abs = resolvePath(outRaw);
        const QString canon = canonicalPath(abs);
        if (canon.isEmpty()) {
            *errOut = QStringLiteral("Некорректный выходной путь: %1").arg(outRaw);
            return false;
        }
        if (sandboxOnly) {
            if (!insideRoots(canon, tempRoots)) {
                *errOut = QStringLiteral("В Режиме плана запись разрешена только в temp-песочницу, путь «%1» вне неё.").arg(outRaw);
                return false;
            }
        } else if (interactive) {
            if (roots.isEmpty() || !insideRoots(canon, roots)) {
                *errOut = QStringLiteral("Путь «%1» выходит за пределы прикреплённых рабочих папок пользователя.").arg(outRaw);
                return false;
            }
        }
        if (resolvedOut) *resolvedOut = canon;
        return true;
    };

    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
    auto freshTempPath = [&](const QString &ext) -> QString {
        return QDir(defaultTempDir()).filePath(QStringLiteral("layer_state_%1.%2").arg(uid, ext));
    };

    if (action == QLatin1String("inspect")) {
        const QString rawIn = args.value(QStringLiteral("file_path")).toString().trimmed().isEmpty()
            ? args.value(QStringLiteral("las_path")).toString()
            : args.value(QStringLiteral("file_path")).toString();
        const QString inAbs = resolvePath(rawIn);
        if (inAbs.isEmpty()) {
            return fail(QStringLiteral("invalid_arguments"),
                        QStringLiteral("Для action=inspect укажите file_path (путь к .las файлу)."));
        }
        if (!QFileInfo::exists(inAbs)) {
            return fail(QStringLiteral("file_not_found"), QStringLiteral("LAS-файл не найден: %1").arg(rawIn));
        }
        const QJsonObject resp = runDwgCore(QJsonObject{
            {QStringLiteral("op"), QStringLiteral("inspect_layer_state")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(inAbs)}
        }, 45000);
        if (!resp.value(QStringLiteral("ok")).toBool()) {
            QJsonObject e = resp;
            e.insert(QStringLiteral("ok"), false);
            if (!e.contains(QStringLiteral("error_code"))) e.insert(QStringLiteral("error_code"), QStringLiteral("las_inspect_failed"));
            return e;
        }
        QJsonObject r = resp.value(QStringLiteral("result")).toObject();
        r.insert(QStringLiteral("action"), QStringLiteral("inspect"));
        return makeOk(r);
    }

    QJsonObject req;
    if (action == QLatin1String("export")) {
        req.insert(QStringLiteral("op"), QStringLiteral("export_layer_state"));
        const QString rawIn = args.value(QStringLiteral("file_path")).toString().trimmed();
        if (!rawIn.isEmpty()) {
            const QString inAbs = resolvePath(rawIn);
            if (!QFileInfo::exists(inAbs)) {
                return fail(QStringLiteral("file_not_found"), QStringLiteral("Исходный чертёж не найден: %1").arg(rawIn));
            }
            req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(inAbs));
        } else if (!args.contains(QStringLiteral("layers"))) {
            return fail(QStringLiteral("invalid_arguments"),
                        QStringLiteral("Для action=export укажите file_path (.dwg/.dxf) или явный массив layers[] + state_name."));
        }
        if (args.contains(QStringLiteral("layers"))) req.insert(QStringLiteral("layers"), args.value(QStringLiteral("layers")));
        for (const char *k : {"state_name", "description", "current_layer", "layer_filter", "filter", "overrides", "mask",
                              "include_xref_layers", "resolve_xrefs", "xref_map", "xref_search_dirs", "encoding", "charset"}) {
            if (args.contains(QLatin1String(k))) req.insert(QLatin1String(k), args.value(QLatin1String(k)));
        }
        const QString rawOut = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (!rawOut.isEmpty()) {
            QString outResolved, outErr;
            if (!checkWritePath(rawOut, &outResolved, &outErr)) {
                return fail(QStringLiteral("path_outside_allowed_folders"), outErr);
            }
            req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outResolved));
        } else {
            req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(freshTempPath(QStringLiteral("las"))));
        }
    } else { // apply
        req.insert(QStringLiteral("op"), QStringLiteral("apply_layer_state"));
        QString rawDwg = args.value(QStringLiteral("file_path")).toString().trimmed();
        QString rawLas = args.value(QStringLiteral("las_path")).toString().trimmed();
        if (rawLas.isEmpty()) rawLas = args.value(QStringLiteral("state_path")).toString().trimmed();
        if (rawLas.isEmpty()) rawLas = args.value(QStringLiteral("layer_state_path")).toString().trimmed();
        if (rawLas.isEmpty() && rawDwg.endsWith(QLatin1String(".las"), Qt::CaseInsensitive)) {
            rawLas = rawDwg;
            rawDwg = args.value(QStringLiteral("dwg_path")).toString().trimmed();
            if (rawDwg.isEmpty()) rawDwg = args.value(QStringLiteral("input_dwg_path")).toString().trimmed();
            if (rawDwg.isEmpty()) rawDwg = args.value(QStringLiteral("source_dwg_path")).toString().trimmed();
        }
        if (rawDwg.isEmpty()) {
            return fail(QStringLiteral("invalid_arguments"),
                        QStringLiteral("Для action=apply укажите file_path (исходный DWG/DXF) и las_path (.las)."));
        }
        if (rawLas.isEmpty()) {
            return fail(QStringLiteral("invalid_arguments"),
                        QStringLiteral("Для action=apply укажите las_path (путь к .las файлу)."));
        }
        const QString dwgAbs = resolvePath(rawDwg);
        const QString lasAbs = resolvePath(rawLas);
        if (!QFileInfo::exists(dwgAbs)) {
            return fail(QStringLiteral("file_not_found"), QStringLiteral("Исходный чертёж не найден: %1").arg(rawDwg));
        }
        if (!QFileInfo::exists(lasAbs)) {
            return fail(QStringLiteral("file_not_found"), QStringLiteral("LAS-файл не найден: %1").arg(rawLas));
        }
        const QString rawOut = args.value(QStringLiteral("output_path")).toString().trimmed();
        QString outResolved;
        if (!rawOut.isEmpty()) {
            QString outErr;
            if (!checkWritePath(rawOut, &outResolved, &outErr)) {
                return fail(QStringLiteral("path_outside_allowed_folders"), outErr);
            }
            if (canonicalPath(dwgAbs).compare(canonicalPath(outResolved), Qt::CaseInsensitive) == 0) {
                return fail(QStringLiteral("output_matches_input"),
                            QStringLiteral("output_path не может совпадать с исходным file_path: исходный чертёж не перезаписывается."));
            }
        } else {
            outResolved = freshTempPath(QStringLiteral("dwg"));
        }
        req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(dwgAbs));
        req.insert(QStringLiteral("las_path"), QDir::toNativeSeparators(lasAbs));
        req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(outResolved));
        for (const char *k : {"allow_proxy_save", "overwrite_existing", "overwrite", "dry_run", "preview_only",
                              "save_into_dwg_dictionary", "save_to_dwg_dictionary", "save_into_dwg"}) {
            if (args.contains(QLatin1String(k))) req.insert(QLatin1String(k), args.value(QLatin1String(k)));
        }
        if (forceSaveIntoDictionary) req.insert(QStringLiteral("save_into_dwg_dictionary"), true);
    }

    forwardBoundaryArgsToDwgCore(args, req);
    const QJsonObject resp = runDwgCore(req, 90000);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        QJsonObject e = resp;
        e.insert(QStringLiteral("ok"), false);
        if (!e.contains(QStringLiteral("error_code"))) e.insert(QStringLiteral("error_code"), QStringLiteral("layer_state_failed"));
        return e;
    }
    QJsonObject r = resp.value(QStringLiteral("result")).toObject();
    if (action == QLatin1String("apply") && r.value(QStringLiteral("needs_autocad_backend")).toBool()) {
        QString reason = r.value(QStringLiteral("reason")).toString();
        if (reason.isEmpty()) {
            reason = QStringLiteral("В чертеже обнаружены прокси-объекты — для 100% сохранности требуется AutoCAD Core Console "
                                    "(run_autocad_script) или явный allow_proxy_save=true.");
        }
        QJsonObject e{{QStringLiteral("ok"), false},
                      {QStringLiteral("error"), reason},
                      {QStringLiteral("error_code"), QStringLiteral("proxy_protection")},
                      {QStringLiteral("result"), r}};
        return e;
    }
    r.insert(QStringLiteral("action"), action);
    if (action == QLatin1String("export")) {
        r.insert(QStringLiteral("output_path"), req.value(QStringLiteral("output_path")));
    }
    r.insert(QStringLiteral("engine"), QStringLiteral("AiDwgEngine + AiDwgCore (ACadSharp)"));
    return makeOk(r);
}

// =========================================================================
// ECO03 · universal AutoCAD Core Console script runner (isolated sandbox copy)
// =========================================================================
QJsonObject AiDwgEngine::runAutocadScript(const QJsonObject &args)
{
    auto fail = [](const QString &code, const QString &message, const QJsonObject &extra = QJsonObject()) {
        QJsonObject o = extra;
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), message);
        o.insert(QStringLiteral("error_code"), code);
        if (!extra.isEmpty()) {
            o.insert(QStringLiteral("result"), extra);
        }
        return o;
    };
    auto failWithHint = [&](const QString &message, const QJsonObject &extra) {
        QJsonObject o = extra;
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), message);
        o.insert(QStringLiteral("error_code"), QStringLiteral("autocad_console_unavailable"));
        o.insert(QStringLiteral("autocad_console_available"), false);
        o.insert(QStringLiteral("hint"),
                 QStringLiteral("accoreconsole.exe не найден. Укажите autocad_console_path или установите AutoCAD. "
                                "Без AutoCAD доступны нативные инструменты: manage_dwg_layer_state (слои и .las), "
                                "write_workspace_file (любые конфиги/скрипты/таблицы в рабочей папке), "
                                "build_dwg_drawing, modify_dwg_geometry, fix_dwg_layers, audit_purge_dwg."));
        return o;
    };

    const QString scriptRaw = args.value(QStringLiteral("script_content")).toString();
    const QString lispRaw = args.value(QStringLiteral("lisp_content")).toString();
    if (scriptRaw.trimmed().isEmpty() && lispRaw.trimmed().isEmpty()) {
        return fail(QStringLiteral("invalid_arguments"),
                    QStringLiteral("Укажите script_content (команды AutoCAD .scr) и/или lisp_content (код AutoLISP)."));
    }
    if (AiToolCancellation::isCancelled()) {
        return fail(QStringLiteral("autocad_script_cancelled"), QStringLiteral("Операция отменена пользователем до запуска AutoCAD Core Console."));
    }

    QStringList roots;
    for (const QJsonValue &v : args.value(QStringLiteral("_allowed_folders")).toArray()) {
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(v.toString(), false);
        if (!c.isEmpty() && !roots.contains(c, Qt::CaseInsensitive)) roots.append(c);
    }
    const QString accessMode = args.value(QStringLiteral("_access_mode")).toString();
    const bool interactive = accessMode.startsWith(QLatin1String("Interactive"));
    const bool sandboxOnly = args.value(QStringLiteral("_sandbox_temp_only")).toBool();

    auto resolvePath = [&](const QString &raw) -> QString {
        QString p = raw.trimmed();
        if (p.isEmpty()) return QString();
        if (QDir::isRelativePath(p)) {
            if (!roots.isEmpty()) p = QDir(roots.first()).filePath(p);
        }
        return QDir::cleanPath(QFileInfo(p).absoluteFilePath());
    };
    auto canonicalPath = [](const QString &abs) -> QString {
        return abs.trimmed().isEmpty() ? QString() : AiFileBoundaryPolicy::resolveCanonicalPath(abs, false);
    };
    QStringList tempRoots;
    for (const QString &t : {QDir::tempPath(), defaultTempDir()}) {
        const QString c = canonicalPath(t);
        if (!c.isEmpty() && !tempRoots.contains(c, Qt::CaseInsensitive)) tempRoots.append(c);
    }
    auto insideRoots = [](const QString &canon, const QStringList &rr) -> bool {
        return !canon.isEmpty() && !rr.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, rr);
    };

    const QString rawIn = args.value(QStringLiteral("file_path")).toString().trimmed();
    const QString rawTemplate = args.value(QStringLiteral("template_path")).toString().trimmed();
    QString inAbs;
    if (!rawIn.isEmpty()) {
        inAbs = resolvePath(rawIn);
        if (inAbs.isEmpty() || !QFileInfo::exists(inAbs) || !QFileInfo(inAbs).isFile()) {
            return fail(QStringLiteral("file_not_found"), QStringLiteral("Входной чертёж не найден: %1").arg(rawIn));
        }
    }
    QString templateAbs;
    if (rawTemplate.isEmpty() == false) {
        templateAbs = resolvePath(rawTemplate);
        if (templateAbs.isEmpty() || !QFileInfo::exists(templateAbs)) {
            return fail(QStringLiteral("file_not_found"), QStringLiteral("Шаблон не найден: %1").arg(rawTemplate));
        }
    }

    const QString rawOut = args.value(QStringLiteral("output_path")).toString().trimmed();
    QString outAbs;
    if (!rawOut.isEmpty()) {
        const QString abs = resolvePath(rawOut);
        const QString canon = canonicalPath(abs);
        if (canon.isEmpty()) {
            return fail(QStringLiteral("path_outside_allowed_folders"), QStringLiteral("Некорректный output_path: %1").arg(rawOut));
        }
        if (sandboxOnly) {
            if (!insideRoots(canon, tempRoots)) {
                return fail(QStringLiteral("path_outside_allowed_folders"),
                            QStringLiteral("Путь «%1» выходит за пределы temp-песочницы Режима плана.").arg(rawOut));
            }
        } else if (interactive) {
            if (roots.isEmpty() || !insideRoots(canon, roots)) {
                return fail(QStringLiteral("path_outside_allowed_folders"),
                            QStringLiteral("output_path «%1» выходит за пределы прикреплённых рабочих папок пользователя.").arg(rawOut));
            }
        }
        if (!inAbs.isEmpty() && canonicalPath(inAbs).compare(canon, Qt::CaseInsensitive) == 0) {
            return fail(QStringLiteral("output_matches_input"),
                        QStringLiteral("output_path не может совпадать с исходным file_path: исходный чертёж не перезаписывается."));
        }
        outAbs = canon;
    }

    const QString overridePath = args.value(QStringLiteral("autocad_console_path")).toString().trimmed();
    if (interactive && !overridePath.isEmpty() &&
        QFileInfo(overridePath).fileName().compare(QLatin1String("accoreconsole.exe"), Qt::CaseInsensitive) != 0) {
        return fail(QStringLiteral("autocad_console_not_allowed"),
                    QStringLiteral("autocad_console_path может указывать только на accoreconsole.exe. Другую программу "
                                   "задаёт администратор переменной среды AUTOCAD_CORE_CONSOLE."));
    }
    const QString acExe = findAcCoreConsole(overridePath);
    if (acExe.isEmpty()) {
        return failWithHint(QStringLiteral("autocad_console_unavailable: accoreconsole.exe не найден на этом ПК (или путь autocad_console_path не существует)."), QJsonObject{});
    }

    const int timeoutSec = qBound(1, args.value(QStringLiteral("timeout_sec")).toInt(90), 600);
    const bool keepWorkDir = args.value(QStringLiteral("keep_work_dir")).toBool(false);
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
    const QString workDir = QDir(defaultTempDir()).filePath(QStringLiteral("autocad_script_%1").arg(uid));
    if (!QDir().mkpath(workDir)) {
        return fail(QStringLiteral("work_dir_failed"), QStringLiteral("Не удалось создать временную рабочую папку: %1").arg(workDir));
    }
    auto cleanupGuard = qScopeGuard([&]() {
        if (!keepWorkDir) QDir(workDir).removeRecursively();
    });

    auto acadPath = [](const QString &p) -> QString {
        if (p.trimmed().isEmpty()) return QString();
        return QDir::fromNativeSeparators(QFileInfo(p).absoluteFilePath());
    };

    // 1. Isolated copy of the input DWG (or template).
    QString inputCopy;
    QByteArray inputHashBefore;
    const QString inSource = !inAbs.isEmpty() ? inAbs : templateAbs;
    if (!inSource.isEmpty()) {
        QString ext = QFileInfo(inSource).suffix().toLower();
        if (ext.isEmpty()) ext = QStringLiteral("dwg");
        inputCopy = QDir(workDir).filePath(QStringLiteral("input_%1.%2").arg(uid, ext));
        if (!QFile::copy(inSource, inputCopy)) {
            return fail(QStringLiteral("input_copy_failed"), QStringLiteral("Не удалось скопировать входной чертёж в изолированную песочницу."));
        }
        QFile hf(inputCopy);
        if (hf.open(QIODevice::ReadOnly)) {
            QCryptographicHash h(QCryptographicHash::Sha256);
            h.addData(&hf);
            inputHashBefore = h.result();
        }
    }

    const QString outExt = !outAbs.isEmpty() && !QFileInfo(outAbs).suffix().isEmpty()
        ? QFileInfo(outAbs).suffix().toLower()
        : QStringLiteral("dwg");
    const QString workOut = QDir(workDir).filePath(QStringLiteral("output.%1").arg(outExt));

    // 2. AutoLISP file.
    QString lispPath;
    if (!lispRaw.trimmed().isEmpty()) {
        lispPath = QDir(workDir).filePath(QStringLiteral("script_%1.lsp").arg(uid));
        QFile lf(lispPath);
        if (!lf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return fail(QStringLiteral("lisp_write_failed"), QStringLiteral("Не удалось записать временный LSP-файл."));
        }
        lf.write("\xEF\xBB\xBF", 3);
        lf.write(lispRaw.toUtf8());
        if (!lispRaw.endsWith(QLatin1Char('\n'))) lf.write("\n");
        lf.write("(princ)\n");
        lf.close();
    }

    // 3. Script with placeholder substitution.
    QString script = scriptRaw;
    if (script.trimmed().isEmpty() && !lispPath.isEmpty()) {
        script = QStringLiteral("(load \"{{LISP_FILE}}\")\n");
    }
    script.replace(QStringLiteral("{{WORK_DIR}}\\"), QStringLiteral("{{WORK_DIR}}/"));
    if (inSource.isEmpty() && outExt == QLatin1String("dwg")) {
        const QRegularExpression qsaveCmdRe(QStringLiteral("(?i)\\(\\s*command\\s+\"?_?\\.?QSAVE\"?\\s*\\)"));
        script.replace(qsaveCmdRe, QStringLiteral("(command \"_.SAVEAS\" \"2018\" \"{{OUTPUT_DWG}}\")"));
        const QRegularExpression qsaveBareRe(QStringLiteral("(?im)^[ \\t]*_?\\.?QSAVE[ \\t]*$"));
        script.replace(qsaveBareRe, QStringLiteral("(command \"_.SAVEAS\" \"2018\" \"{{OUTPUT_DWG}}\")"));
    }
    script.replace(QStringLiteral("{{INPUT_DWG}}"), acadPath(inputCopy));
    script.replace(QStringLiteral("{{INPUT_FILE}}"), acadPath(inputCopy));
    script.replace(QStringLiteral("{{INPUT_PATH}}"), acadPath(inputCopy));
    script.replace(QStringLiteral("{{OUTPUT_DWG}}"), acadPath(workOut));
    script.replace(QStringLiteral("{{OUTPUT_FILE}}"), acadPath(workOut));
    // Collect companion support directories (fonts, .pc3, .ctb, .fmp) staged by host bridge.
    QStringList supportDirs;
    auto addSupportDir = [&](const QString &raw) {
        const QString s = raw.trimmed();
        if (s.isEmpty() || !QDir(s).exists()) return;
        const QString native = QDir::toNativeSeparators(QDir(s).absolutePath());
        for (const QString &ex : std::as_const(supportDirs)) {
            if (ex.compare(native, Qt::CaseInsensitive) == 0) return;
        }
        supportDirs.append(native);
    };
    for (const QJsonValue &sv : args.value(QStringLiteral("support_dirs")).toArray()) {
        addSupportDir(sv.toString());
    }
    addSupportDir(args.value(QStringLiteral("support_dir")).toString());

    script.replace(QStringLiteral("{{OUTPUT_PATH}}"), acadPath(workOut));
    script.replace(QStringLiteral("{{WORK_DIR}}"), acadPath(workDir));
    script.replace(QStringLiteral("{{SUPPORT_DIR}}"), supportDirs.isEmpty() ? QString() : acadPath(supportDirs.first()));
    script.replace(QStringLiteral("{{LISP_FILE}}"), acadPath(lispPath));
    QString supportLisp;
    if (!supportDirs.isEmpty()) {
        QStringList body;
        for (const QString &sd : std::as_const(supportDirs)) {
            const QString sdEsc = lispEscape(sd);
            body.append(QStringLiteral(
                "  (if (not (vl-string-search \"%1\" sp)) (setq sp (strcat \"%1;\" sp)))\n"
                "  (if (not (vl-string-search \"%1\" ps)) (setq ps (strcat \"%1;\" ps)))\n"
                "  (if (not (vl-string-search \"%1\" pc)) (setq pc (strcat \"%1;\" pc)))\n").arg(sdEsc));
        }
        supportLisp = QStringLiteral(
            "(vl-load-com)\n"
            "(vl-catch-all-apply '(lambda ( / prefs files sp ps pc )\n"
            "  (setq prefs (vla-get-Preferences (vlax-get-acad-object)))\n"
            "  (setq files (vla-get-Files prefs))\n"
            "  (setq sp (vla-get-SupportPath files))\n"
            "  (setq ps (vla-get-PrinterStyleSheetPath files))\n"
            "  (setq pc (vla-get-PrinterConfigPath files))\n"
            "%1"
            "  (vla-put-SupportPath files sp)\n"
            "  (vla-put-PrinterStyleSheetPath files ps)\n"
            "  (vla-put-PrinterConfigPath files pc)\n"
            "))\n").arg(body.join(QString()));
    }
    QStringList safeHeader;
    auto addSysVarIfMissing = [&](const QString &name, const QString &line) {
        const QRegularExpression re(QStringLiteral("(?im)\\b%1\\b").arg(QRegularExpression::escape(name)));
        if (!re.match(script).hasMatch()) {
            safeHeader.append(line);
        }
    };
    addSysVarIfMissing(QStringLiteral("FILEDIA"), QStringLiteral("FILEDIA 0"));
    addSysVarIfMissing(QStringLiteral("CMDDIA"), QStringLiteral("CMDDIA 0"));
    addSysVarIfMissing(QStringLiteral("EXPERT"), QStringLiteral("EXPERT 5"));
    addSysVarIfMissing(QStringLiteral("ATTDIA"), QStringLiteral("ATTDIA 0"));
    addSysVarIfMissing(QStringLiteral("ATTREQ"), QStringLiteral("ATTREQ 0"));
    addSysVarIfMissing(QStringLiteral("SECURELOAD"), QStringLiteral("SECURELOAD 0"));
    addSysVarIfMissing(QStringLiteral("BACKGROUNDPLOT"), QStringLiteral("BACKGROUNDPLOT 0"));
    if (!supportLisp.isEmpty()) {
        script.prepend(supportLisp);
    }
    if (!safeHeader.isEmpty()) {
        script.prepend(safeHeader.join(QLatin1Char('\n')) + QLatin1Char('\n'));
    }
    {
        const QRegularExpression quitRe(QStringLiteral("(?im)^\\s*_?(?:QUIT|EXIT)\\b|\\(command[^\\n]*QUIT"));
        if (!quitRe.match(script).hasMatch()) {
            if (outExt == QLatin1String("dwg")) {
                script += QStringLiteral("\n\n(if (and (not (findfile \"%1\")) (> (getvar \"DBMOD\") 0)) (command \"_.SAVEAS\" \"2018\" \"%1\"))")
                              .arg(acadPath(workOut));
            }
            script += QStringLiteral("\n(if (> (getvar \"DBMOD\") 0) (command \"_.QUIT\" \"_Y\") (command \"_.QUIT\"))\n");
        }
    }
    script.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    script.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    script.replace(QLatin1Char('\n'), QStringLiteral("\r\n"));
    const QString scrPath = QDir(workDir).filePath(QStringLiteral("script_%1.scr").arg(uid));
    {
        QFile sf(scrPath);
        if (!sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return fail(QStringLiteral("script_write_failed"), QStringLiteral("Не удалось записать временный SCR-файл."));
        }
        const QByteArray scrUtf8 = script.toUtf8();
        bool hasNonAscii = false;
        for (unsigned char ch : scrUtf8) {
            if (ch >= 0x80) { hasNonAscii = true; break; }
        }
        if (hasNonAscii) {
            // AutoCAD AcFILE requires UTF-8 BOM (EF BB BF) to decode Cyrillic paths/layers/layouts in .scr files.
            sf.write("\xEF\xBB\xBF", 3);
        }
        sf.write(scrUtf8);
        sf.close();
    }

    // 4. Launch accoreconsole on the isolated copy.
    QStringList procArgs;
    if (!inputCopy.isEmpty()) {
        procArgs << QStringLiteral("/i") << QDir::toNativeSeparators(inputCopy);
    }
    procArgs << QStringLiteral("/s") << QDir::toNativeSeparators(scrPath);
    const QDir acDir = QFileInfo(acExe).absoluteDir();
    if (acDir.exists(QStringLiteral("ru-RU"))) {
        procArgs << QStringLiteral("/l") << QStringLiteral("ru-RU");
    }

    QProcess proc;
    if (!supportDirs.isEmpty()) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        const QString prevAcad = env.value(QStringLiteral("ACAD"));
        const QString joined = supportDirs.join(QLatin1Char(';'));
        env.insert(QStringLiteral("ACAD"),
                   prevAcad.isEmpty() ? joined : (joined + QLatin1Char(';') + prevAcad));
        proc.setProcessEnvironment(env);
    }
    if (!inAbs.isEmpty()) {
        const QString srcDir = QFileInfo(inAbs).absolutePath();
        if (!srcDir.isEmpty() && QDir(srcDir).exists()) {
            proc.setWorkingDirectory(srcDir);
        } else {
            proc.setWorkingDirectory(workDir);
        }
    } else {
        proc.setWorkingDirectory(workDir);
    }
    proc.start(acExe, procArgs);
    if (!proc.waitForStarted(15000)) {
        QJsonObject extra{{QStringLiteral("acad_console"), acExe},
                          {QStringLiteral("console_output"), QString()},
                          {QStringLiteral("exit_code"), -1}};
        return fail(QStringLiteral("autocad_script_start_failed"),
                    QStringLiteral("Не удалось запустить accoreconsole.exe: %1").arg(proc.errorString()), extra);
    }

    const int rawIdleSec = args.value(QStringLiteral("idle_timeout_sec")).toInt(12);
    const int idleSec = qBound(1, rawIdleSec, qMax(1, timeoutSec));
    AiStreamingProcessOptions streamOpts;
    streamOpts.timeoutMs = timeoutSec * 1000;
    streamOpts.idlePromptTimeoutMs = (rawIdleSec > 0 && args.contains(QStringLiteral("idle_timeout_sec")))
        ? qBound(1000, idleSec * 1000, timeoutSec * 1000)
        : qBound(5000, idleSec * 1000, timeoutSec * 1000);
    streamOpts.idleSilentTimeoutMs = qBound(15000, qMax(idleSec * 2, 30) * 1000, timeoutSec * 1000);
    streamOpts.closeStdinImmediately = true;
    streamOpts.autoDecodeConsoleText = true;
    streamOpts.progressPrefix = QStringLiteral("AutoCAD Core Console");
    const AiStreamingProcessResult streamRes = AiToolCancellation::runStreamingProcess(proc, streamOpts);

    const AiProcWaitResult waitRes = streamRes.waitResult;
    const QString consoleOut = streamRes.stdoutText;
    const QString consoleErr = streamRes.stderrText;
    const int exitCode = streamRes.exitCode;
    const qint64 elapsedMs = streamRes.durationMs;

    auto extractConsoleTail = [](const QString &txt, int maxLines) -> QString {
        QStringList kept;
        const QStringList all = txt.split(QLatin1Char('\n'));
        for (int i = all.size() - 1; i >= 0 && kept.size() < maxLines; --i) {
            const QString ln = all.at(i).trimmed();
            if (!ln.isEmpty()) kept.prepend(ln.left(240));
        }
        return kept.join(QLatin1Char('\n'));
    };
    const QString consoleTail = extractConsoleTail(consoleOut, 20);

    auto baseResult = [&]() {
        QJsonObject obj{
            {QStringLiteral("acad_console"), acExe},
            {QStringLiteral("console_output"), consoleOut},
            {QStringLiteral("console_tail"), consoleTail},
            {QStringLiteral("stderr_output"), consoleErr},
            {QStringLiteral("last_console_line"), streamRes.lastMeaningfulLine},
            {QStringLiteral("exit_code"), exitCode},
            {QStringLiteral("duration_ms"), elapsedMs},
            {QStringLiteral("timeout_sec"), timeoutSec},
            {QStringLiteral("work_dir"), keepWorkDir ? QDir::toNativeSeparators(workDir) : QString()},
            {QStringLiteral("work_dir_cleaned"), !keepWorkDir}
        };
        if (!supportDirs.isEmpty()) {
            QJsonArray sdArr;
            for (const QString &sd : std::as_const(supportDirs)) sdArr.append(sd);
            obj.insert(QStringLiteral("support_dirs"), sdArr);
        }
        if (streamRes.promptStalled) {
            obj.insert(QStringLiteral("prompt_stalled"), true);
            obj.insert(QStringLiteral("last_prompt_line"), streamRes.lastPromptLine);
        }
        return obj;
    };
    if (waitRes == AiProcWaitResult::Cancelled) {
        QJsonObject extra = baseResult();
        extra.insert(QStringLiteral("cancelled"), true);
        extra.insert(QStringLiteral("timed_out"), false);
        return fail(QStringLiteral("autocad_script_cancelled"),
                    QStringLiteral("Операция AutoCAD Core Console остановлена пользователем."), extra);
    }
    if (streamRes.promptStalled) {
        QJsonObject extra = baseResult();
        extra.insert(QStringLiteral("cancelled"), false);
        extra.insert(QStringLiteral("timed_out"), true);
        extra.insert(QStringLiteral("remediation_hint"),
                     QStringLiteral("AutoCAD Core Console остановился в ожидании интерактивного ввода на строке: «%1». "
                                    "Исправьте скрипт: добавьте недостающие ответы/пустые строки для Enter, "
                                    "передайте опции в префиксе с подчёркиванием (_YES/_NO), используйте AutoLISP (command ...) "
                                    "с проверкой параметров или перейдите на нативные инструменты AiDwgCore без AutoCAD.")
                         .arg(streamRes.lastPromptLine));
        return fail(QStringLiteral("autocad_script_prompt_hang"),
                    QStringLiteral("AutoCAD Core Console завис в ожидании ввода: «%1».").arg(streamRes.lastPromptLine),
                    extra);
    }
    if (waitRes == AiProcWaitResult::TimedOut) {
        QJsonObject extra = baseResult();
        extra.insert(QStringLiteral("cancelled"), false);
        extra.insert(QStringLiteral("timed_out"), true);
        const bool emptyConsole = consoleOut.trimmed().isEmpty() && consoleErr.trimmed().isEmpty();
        const QString emptyNote = emptyConsole
            ? QStringLiteral(" (вывод консоли пуст — возможно, AutoCAD ожидает скрытый диалог или лицензию/инициализацию)")
            : QString();
        extra.insert(QStringLiteral("remediation_hint"),
                     QStringLiteral("Превышено время ожидания (%1 с).%2 Последняя строка консоли: «%3». "
                                    "Проверьте, не зациклился ли AutoLISP/скрипт и не запрашивает ли команда ввод; "
                                    "либо используйте нативные инструменты AiDwgCore.")
                         .arg(timeoutSec)
                         .arg(emptyNote)
                         .arg(streamRes.lastMeaningfulLine));
        return fail(QStringLiteral("autocad_script_timeout"),
                    QStringLiteral("Превышено время ожидания AutoCAD Core Console (%1 с).%2 Последний вывод: %3")
                        .arg(timeoutSec)
                        .arg(emptyNote)
                        .arg(streamRes.lastMeaningfulLine),
                    extra);
    }
    if (exitCode != 0) {
        QJsonObject extra = baseResult();
        extra.insert(QStringLiteral("timed_out"), false);
        extra.insert(QStringLiteral("cancelled"), false);
        return fail(QStringLiteral("autocad_script_failed"),
                    QStringLiteral("AutoCAD Core Console завершился с кодом %1.").arg(exitCode), extra);
    }

    // 5. Resolve the produced output file.
    auto isDeliverableSuffix = [](const QString &suf) -> bool {
        static const QSet<QString> kSuf = {
            QStringLiteral("pdf"), QStringLiteral("dwg"), QStringLiteral("dxf"),
            QStringLiteral("las"), QStringLiteral("csv"), QStringLiteral("png"),
            QStringLiteral("svg"), QStringLiteral("dwf"), QStringLiteral("dwfx")
        };
        return kSuf.contains(suf.toLower());
    };
    const QString inputBase = inputCopy.isEmpty() ? QString() : QFileInfo(inputCopy).fileName();
    const QString scrBase = QFileInfo(scrPath).fileName();
    const QString lspBase = lispPath.isEmpty() ? QString() : QFileInfo(lispPath).fileName();
    const QFileInfoList wfiles = QDir(workDir).entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);

    QString produced;
    if (QFileInfo::exists(workOut)) {
        produced = workOut;
    } else if (!outAbs.isEmpty()) {
        const QString alt = QDir(workDir).filePath(QFileInfo(outAbs).fileName());
        if (QFileInfo::exists(alt)) {
            produced = alt;
        } else {
            // Also check for a single produced file with the requested extension (e.g. AutoCAD PLOT naming layout.pdf).
            const QString wantExt = QFileInfo(outAbs).suffix().toLower();
            if (!wantExt.isEmpty()) {
                for (const QFileInfo &fi : wfiles) {
                    const QString name = fi.fileName();
                    if (name == inputBase || name == scrBase || name == lspBase) continue;
                    if (fi.suffix().toLower() == wantExt) {
                        produced = fi.absoluteFilePath();
                        break;
                    }
                }
            }
        }
    } else {
        // Prefer PDF (plot output), then DWG, then any other deliverable artifact created in workDir.
        QString firstPdf, firstDwg, firstOther;
        for (const QFileInfo &fi : wfiles) {
            const QString name = fi.fileName();
            if (name == inputBase || name == scrBase || name == lspBase) continue;
            if (!inputCopy.isEmpty() && fi.absoluteFilePath().compare(inputCopy, Qt::CaseInsensitive) == 0) continue;
            const QString suf = fi.suffix().toLower();
            if (!isDeliverableSuffix(suf)) continue;
            if (suf == QLatin1String("pdf") && firstPdf.isEmpty()) firstPdf = fi.absoluteFilePath();
            else if (suf == QLatin1String("dwg") && firstDwg.isEmpty()) firstDwg = fi.absoluteFilePath();
            else if (firstOther.isEmpty()) firstOther = fi.absoluteFilePath();
        }
        produced = !firstPdf.isEmpty() ? firstPdf : (!firstDwg.isEmpty() ? firstDwg : firstOther);
    }
    if (produced.isEmpty() && !inputCopy.isEmpty() && QFileInfo::exists(inputCopy) &&
        !inputHashBefore.isEmpty() &&
        QFileInfo(inputCopy).suffix().compare(outExt, Qt::CaseInsensitive) == 0) {
        QByteArray inputHashAfter;
        QFile hf(inputCopy);
        if (hf.open(QIODevice::ReadOnly)) {
            QCryptographicHash h(QCryptographicHash::Sha256);
            h.addData(&hf);
            inputHashAfter = h.result();
        }
        if (!inputHashAfter.isEmpty() && inputHashAfter != inputHashBefore) {
            produced = inputCopy;
        }
    }
    if (produced.isEmpty() && !rawOut.isEmpty()) {
        QJsonObject extra = baseResult();
        extra.insert(QStringLiteral("timed_out"), false);
        extra.insert(QStringLiteral("cancelled"), false);
        return fail(QStringLiteral("autocad_output_missing"),
                    QStringLiteral("Скрипт завершился, но выходной файл не создан (%1). Проверьте script_content и консольный вывод.")
                        .arg(QFileInfo(outAbs).fileName()),
                    extra);
    }

    auto writeFileAtomic = [](const QString &src, const QString &dst, QString *errOut) -> bool {
        QDir().mkpath(QFileInfo(dst).absolutePath());
        QFile in(src);
        if (!in.open(QIODevice::ReadOnly)) {
            if (errOut) *errOut = QStringLiteral("Не удалось открыть файл для копирования: %1").arg(src);
            return false;
        }
        QSaveFile out(dst);
        if (!out.open(QIODevice::WriteOnly)) {
            if (errOut) *errOut = QStringLiteral("Не удалось открыть целевой файл для записи: %1").arg(dst);
            return false;
        }
        char buf[65536];
        while (true) {
            const qint64 n = in.read(buf, sizeof(buf));
            if (n <= 0) break;
            if (out.write(buf, n) != n) {
                out.cancelWriting();
                if (errOut) *errOut = QStringLiteral("Ошибка записи целевого файла: %1").arg(dst);
                return false;
            }
        }
        in.close();
        if (!AiFileBoundaryPolicy::commitChecked(out)) {
            if (errOut) *errOut = QStringLiteral("Не удалось атомарно зафиксировать файл: %1 (%2)").arg(dst, out.errorString());
            return false;
        }
        return true;
    };

    QString finalOut;
    if (!produced.isEmpty()) {
        if (!outAbs.isEmpty()) {
            finalOut = outAbs;
        } else {
            QString destDir = (!sandboxOnly && !roots.isEmpty())
                ? roots.first()
                : QDir(defaultTempDir()).filePath(QStringLiteral("autocad_results_%1").arg(uid));
            QDir().mkpath(destDir);
            finalOut = QDir(destDir).filePath(QFileInfo(produced).fileName());
        }
        if (QFileInfo(finalOut).absoluteFilePath().compare(QFileInfo(produced).absoluteFilePath(), Qt::CaseInsensitive) != 0) {
            QString copyErr;
            if (!writeFileAtomic(produced, finalOut, &copyErr)) {
                QJsonObject extra = baseResult();
                extra.insert(QStringLiteral("timed_out"), false);
                extra.insert(QStringLiteral("cancelled"), false);
                return fail(QStringLiteral("autocad_output_copy_failed"), copyErr, extra);
            }
        }
    }

    // 6. Collect additional files by masks from WORK_DIR (or auto-collect extra deliverables when collect_files is omitted).
    QJsonArray collectedArr;
    QJsonArray collectedDetails;
    const QJsonArray collectMasks = args.value(QStringLiteral("collect_files")).toArray();
    if (!collectMasks.isEmpty()) {
        QString destDir;
        if (!outAbs.isEmpty()) destDir = QFileInfo(outAbs).absolutePath();
        else if (!sandboxOnly && !roots.isEmpty()) destDir = roots.first();
        else destDir = QDir(defaultTempDir()).filePath(QStringLiteral("autocad_collected_%1").arg(uid));
        QDir().mkpath(destDir);
        QSet<QString> seen;
        for (const QJsonValue &mv : collectMasks) {
            QString mask = mv.toString().trimmed();
            if (mask.isEmpty()) continue;
            mask = QFileInfo(mask).fileName();
            if (mask.isEmpty()) continue;
            for (const QFileInfo &fi : wfiles) {
                const QString name = fi.fileName();
                if (!QDir::match(mask, name)) continue;
                if (name == inputBase || name == scrBase || name == lspBase) continue;
                if (seen.contains(name.toLower())) continue;
                const QString dest = QDir(destDir).filePath(name);
                if (QFileInfo(dest).absoluteFilePath().compare(fi.absoluteFilePath(), Qt::CaseInsensitive) == 0) {
                    seen.insert(name.toLower());
                    continue;
                }
                QString copyErr;
                if (!writeFileAtomic(fi.absoluteFilePath(), dest, &copyErr)) {
                    QJsonObject extra = baseResult();
                    extra.insert(QStringLiteral("timed_out"), false);
                    extra.insert(QStringLiteral("cancelled"), false);
                    return fail(QStringLiteral("autocad_collect_failed"), copyErr, extra);
                }
                seen.insert(name.toLower());
                collectedArr.append(QDir::toNativeSeparators(dest));
                collectedDetails.append(QJsonObject{
                    {QStringLiteral("name"), name},
                    {QStringLiteral("pattern"), mask},
                    {QStringLiteral("path"), QDir::toNativeSeparators(dest)},
                    {QStringLiteral("source_path"), QDir::toNativeSeparators(fi.absoluteFilePath())},
                    {QStringLiteral("size_bytes"), fi.size()}
                });
            }
        }
    } else {
        // Auto-collect any extra deliverable files (e.g., additional plotted sheet PDFs) produced in workDir.
        QString destDir;
        if (!finalOut.isEmpty()) destDir = QFileInfo(finalOut).absolutePath();
        else if (!sandboxOnly && !roots.isEmpty()) destDir = roots.first();
        else destDir = QDir(defaultTempDir()).filePath(QStringLiteral("autocad_collected_%1").arg(uid));
        QSet<QString> seen;
        const QString producedAbs = produced.isEmpty() ? QString() : QFileInfo(produced).absoluteFilePath();
        for (const QFileInfo &fi : wfiles) {
            const QString name = fi.fileName();
            if (name == inputBase || name == scrBase || name == lspBase) continue;
            if (!producedAbs.isEmpty() && fi.absoluteFilePath().compare(producedAbs, Qt::CaseInsensitive) == 0) continue;
            if (!isDeliverableSuffix(fi.suffix())) continue;
            if (seen.contains(name.toLower())) continue;
            QDir().mkpath(destDir);
            const QString dest = QDir(destDir).filePath(name);
            if (QFileInfo(dest).absoluteFilePath().compare(fi.absoluteFilePath(), Qt::CaseInsensitive) != 0) {
                QString copyErr;
                if (!writeFileAtomic(fi.absoluteFilePath(), dest, &copyErr)) continue;
            }
            seen.insert(name.toLower());
            collectedArr.append(QDir::toNativeSeparators(dest));
            collectedDetails.append(QJsonObject{
                {QStringLiteral("name"), name},
                {QStringLiteral("pattern"), QStringLiteral("*.") + fi.suffix().toLower()},
                {QStringLiteral("path"), QDir::toNativeSeparators(dest)},
                {QStringLiteral("source_path"), QDir::toNativeSeparators(fi.absoluteFilePath())},
                {QStringLiteral("size_bytes"), fi.size()}
            });
        }
    }

    QJsonObject res = baseResult();
    res.insert(QStringLiteral("cancelled"), false);
    res.insert(QStringLiteral("timed_out"), false);
    res.insert(QStringLiteral("output_path"), finalOut.isEmpty() ? QString() : QDir::toNativeSeparators(finalOut));
    res.insert(QStringLiteral("collected_files"), collectedArr);
    res.insert(QStringLiteral("collected_file_details"), collectedDetails);
    res.insert(QStringLiteral("collected_count"), collectedArr.size());
    res.insert(QStringLiteral("input_copy_path"), inputCopy.isEmpty() ? QString() : QDir::toNativeSeparators(inputCopy));
    res.insert(QStringLiteral("script_path"), keepWorkDir ? QDir::toNativeSeparators(scrPath) : QString());
    res.insert(QStringLiteral("lisp_path"), (keepWorkDir && !lispPath.isEmpty()) ? QDir::toNativeSeparators(lispPath) : QString());
    res.insert(QStringLiteral("work_dir"), keepWorkDir ? QDir::toNativeSeparators(workDir) : QString());
    res.insert(QStringLiteral("work_dir_cleaned"), !keepWorkDir);
    res.insert(QStringLiteral("engine"), QStringLiteral("AiDwgEngine (AutoCAD Core Console, isolated copy)"));
    return makeOk(res);
}

// =========================================================================
// NAT02 · native CTB/STB plot style tables (inspect / export)
// =========================================================================
QJsonObject AiDwgEngine::manageDwgPlotStyle(const QJsonObject &args)
{
    auto fail = [](const QString &code, const QString &message) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), message},
                           {QStringLiteral("error_code"), code}};
    };
    const QString action = args.value(QStringLiteral("action")).toString().trimmed().toLower();
    if (action == QLatin1String("inspect")) {
        QString raw = args.value(QStringLiteral("file_path")).toString().trimmed();
        if (raw.isEmpty()) raw = args.value(QStringLiteral("plot_style_path")).toString().trimmed();
        if (raw.isEmpty()) return fail(QStringLiteral("invalid_arguments"), QStringLiteral("Укажите file_path (.ctb/.stb) для action=inspect."));
        QString path = resolvedAuxiliaryInputPath(QJsonObject{{QStringLiteral("file_path"), raw},
                                                             {QStringLiteral("_allowed_folders"), args.value(QStringLiteral("_allowed_folders"))}},
                                                 QStringLiteral("file_path"));
        if (!QFileInfo::exists(path)) {
            return fail(QStringLiteral("file_not_found"), QStringLiteral("Файл таблицы стилей печати не найден: %1").arg(raw));
        }
        const QJsonObject resp = runDwgCore(QJsonObject{
            {QStringLiteral("op"), QStringLiteral("inspect_plot_style")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(path)}
        }, 45000);
        if (!resp.value(QStringLiteral("ok")).toBool()) {
            QJsonObject e = resp;
            if (!e.contains(QStringLiteral("error_code"))) e.insert(QStringLiteral("error_code"), QStringLiteral("plot_style_inspect_failed"));
            return e;
        }
        return makeOk(resp.value(QStringLiteral("result")).toObject());
    }
    if (action == QLatin1String("export")) {
        const QString rawOut = args.value(QStringLiteral("output_path")).toString().trimmed();
        QString resolvedOut, errCode, errMsg;
        const QString defaultExt = (args.value(QStringLiteral("format")).toString().trimmed().toLower() == QLatin1String("stb")) ? QStringLiteral("stb") : QStringLiteral("ctb");
        if (!resolveDwgEngineOutputPath(args, rawOut, defaultExt, resolvedOut, errCode, errMsg)) {
            return fail(errCode, errMsg);
        }
        QJsonObject req{
            {QStringLiteral("op"), QStringLiteral("export_plot_style")},
            {QStringLiteral("output_path"), QDir::toNativeSeparators(resolvedOut)}
        };
        for (const char *k : {"preset", "description", "scale_factor", "apply_factor", "lineweights", "lineweights_mm",
                              "colors", "aci_colors", "lineweight_mm_by_aci", "thickness_mm", "styles", "format"}) {
            if (args.contains(QLatin1String(k))) req.insert(QLatin1String(k), args.value(QLatin1String(k)));
        }
        const QJsonObject resp = runDwgCore(req, 45000);
        if (!resp.value(QStringLiteral("ok")).toBool()) {
            QJsonObject e = resp;
            if (!e.contains(QStringLiteral("error_code"))) e.insert(QStringLiteral("error_code"), QStringLiteral("plot_style_export_failed"));
            return e;
        }
        QJsonObject r = resp.value(QStringLiteral("result")).toObject();
        r.insert(QStringLiteral("action"), action);
        r.insert(QStringLiteral("engine"), QStringLiteral("AiDwgEngine + AiDwgCore (native CTB/STB)"));
        return makeOk(r);
    }
    return fail(QStringLiteral("invalid_action"),
                QStringLiteral("Неизвестное действие manage_dwg_plot_style: '%1'. Допустимо: inspect | export.").arg(action));
}

// =========================================================================
// NAT04 · native PURGE + style/table manager (manage_tables)
// =========================================================================
QJsonObject AiDwgEngine::manageDwgTables(const QJsonObject &args)
{
    auto fail = [](const QString &code, const QString &message) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), message},
                           {QStringLiteral("error_code"), code}};
    };
    const QString action = args.value(QStringLiteral("action")).toString().trimmed().toLower();
    if (action != QLatin1String("purge") && action != QLatin1String("upsert_style") &&
        action != QLatin1String("delete_style") && action != QLatin1String("list")) {
        return fail(QStringLiteral("invalid_action"),
                    QStringLiteral("Неизвестное действие manage_dwg_tables: '%1'. Допустимо: purge | upsert_style | delete_style | list.").arg(action));
    }
    const QString rawIn = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (rawIn.isEmpty()) return fail(QStringLiteral("invalid_arguments"), QStringLiteral("Укажите file_path (исходный DWG/DXF)."));
    const QString inAbs = resolvedAuxiliaryInputPath(args, QStringLiteral("file_path"));
    if (!QFileInfo::exists(inAbs)) return fail(QStringLiteral("file_not_found"), QStringLiteral("Исходный чертёж не найден: %1").arg(rawIn));

    QJsonObject req;
    for (auto it = args.constBegin(); it != args.constEnd(); ++it) {
        if (it.key().startsWith(QLatin1Char('_'))) continue;
        if (it.key() == QLatin1String("file_path") || it.key() == QLatin1String("output_path") || it.key() == QLatin1String("op")) continue;
        req.insert(it.key(), it.value());
    }
    req.insert(QStringLiteral("op"), QStringLiteral("manage_tables"));
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(inAbs));
    req.insert(QStringLiteral("action"), action);
    for (const char *ltKey : {"lin_file_path", "lin_path"}) {
        const QString rawLt = args.value(QLatin1String(ltKey)).toString().trimmed();
        if (rawLt.isEmpty()) continue;
        const QString ltAbs = resolvedAuxiliaryInputPath(args, QLatin1String(ltKey));
        if (ltAbs.isEmpty() || !QFileInfo::exists(ltAbs)) {
            return fail(QStringLiteral("file_not_found"), QStringLiteral("Файл .lin не найден: %1").arg(rawLt));
        }
        req.insert(QLatin1String(ltKey), QDir::toNativeSeparators(ltAbs));
    }
    if (action != QLatin1String("list")) {
        QString resolvedOut, errCode, errMsg;
        const QString rawOut = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (!resolveDwgEngineOutputPath(args, rawOut, QStringLiteral("dwg"), resolvedOut, errCode, errMsg)) {
            return fail(errCode, errMsg);
        }
        if (QFileInfo::exists(inAbs) && canonicalOrParentJoinedPath(inAbs) == canonicalOrParentJoinedPath(resolvedOut)) {
            return fail(QStringLiteral("output_matches_input"),
                        QStringLiteral("output_path не может совпадать с исходным file_path: исходный чертёж не перезаписывается."));
        }
        req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(resolvedOut));
    }
    const QJsonObject resp = runDwgCore(req, 90000);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        QJsonObject e = resp;
        if (!e.contains(QStringLiteral("error_code"))) e.insert(QStringLiteral("error_code"), QStringLiteral("tables_failed"));
        return e;
    }
    QJsonObject r = resp.value(QStringLiteral("result")).toObject();
    if (action != QLatin1String("list") && r.value(QStringLiteral("needs_autocad_backend")).toBool()) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), r.value(QStringLiteral("reason")).toString(
                               QStringLiteral("Прокси-объекты требуют allow_proxy_save=true или run_autocad_script."))},
                           {QStringLiteral("error_code"), QStringLiteral("proxy_protection")},
                           {QStringLiteral("result"), r}};
    }
    r.insert(QStringLiteral("engine"), QStringLiteral("AiDwgEngine + AiDwgCore Table Manager"));
    return makeOk(r);
}

// =========================================================================
// NAT03 · native ETRANSMIT package (etransmit_package)
// =========================================================================
QJsonObject AiDwgEngine::packageDwgEtransmit(const QJsonObject &args)
{
    auto fail = [](const QString &code, const QString &message) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), message},
                           {QStringLiteral("error_code"), code}};
    };
    QJsonObject req = coreArgsWithoutServiceKeys(args,
        {QStringLiteral("file_path"), QStringLiteral("files"), QStringLiteral("include_files"),
         QStringLiteral("output_zip_path"), QStringLiteral("output_path"), QStringLiteral("allow_proxy_save")});
    req.insert(QStringLiteral("op"), QStringLiteral("etransmit_package"));
    if (args.contains(QStringLiteral("allow_proxy_save"))) req.insert(QStringLiteral("allow_proxy_save"), args.value(QStringLiteral("allow_proxy_save")));

    const QString rawFile = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (!rawFile.isEmpty()) {
        const QString p = resolveDwgInputPath(args, rawFile);
        if (p.isEmpty() || !QFileInfo::exists(p)) return fail(QStringLiteral("file_not_found"), QStringLiteral("Исходный чертёж не найден: %1").arg(rawFile));
        req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(p));
    }
    QJsonArray filesOut;
    for (const QJsonValue &fv : args.value(QStringLiteral("files")).toArray()) {
        if (fv.isString()) {
            const QString p = resolveDwgInputPath(args, fv.toString());
            if (p.isEmpty() || !QFileInfo::exists(p)) return fail(QStringLiteral("file_not_found"), QStringLiteral("Исходный чертёж не найден: %1").arg(fv.toString()));
            filesOut.append(QDir::toNativeSeparators(p));
        } else if (fv.isObject()) {
            QJsonObject fo = fv.toObject();
            QString fp = fo.value(QStringLiteral("file_path")).toString(fo.value(QStringLiteral("path")).toString());
            if (fp.trimmed().isEmpty()) continue;
            const QString p = resolveDwgInputPath(args, fp);
            if (p.isEmpty() || !QFileInfo::exists(p)) return fail(QStringLiteral("file_not_found"), QStringLiteral("Исходный чертёж не найден: %1").arg(fp));
            fo.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(p));
            fo.remove(QStringLiteral("path"));
            filesOut.append(fo);
        }
    }
    if (!filesOut.isEmpty()) req.insert(QStringLiteral("files"), filesOut);
    if (!rawFile.isEmpty() || !filesOut.isEmpty()) {
        // ok
    } else {
        return fail(QStringLiteral("invalid_arguments"), QStringLiteral("Укажите file_path или непустой files[] для package_dwg_etransmit."));
    }
    QJsonArray incOut;
    for (const QJsonValue &iv : args.value(QStringLiteral("include_files")).toArray()) {
        if (iv.isString()) {
            const QString p = resolveDwgInputPath(args, iv.toString());
            incOut.append(QDir::toNativeSeparators(p));
        } else if (iv.isObject()) {
            QJsonObject io = iv.toObject();
            QString fp = io.value(QStringLiteral("file_path")).toString(io.value(QStringLiteral("path")).toString());
            if (!fp.trimmed().isEmpty()) {
                const QString p = resolveDwgInputPath(args, fp);
                io.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(p));
                io.remove(QStringLiteral("path"));
            }
            incOut.append(io);
        }
    }
    if (!incOut.isEmpty()) req.insert(QStringLiteral("include_files"), incOut);

    QString rawZip = args.value(QStringLiteral("output_zip_path")).toString().trimmed();
    if (rawZip.isEmpty()) rawZip = args.value(QStringLiteral("output_path")).toString().trimmed();
    QString resolvedZip, errCode, errMsg;
    if (!resolveDwgEngineOutputPath(args, rawZip, QStringLiteral("zip"), resolvedZip, errCode, errMsg)) {
        return fail(errCode, errMsg);
    }
    req.insert(QStringLiteral("output_zip_path"), QDir::toNativeSeparators(resolvedZip));
    forwardBoundaryArgsToDwgCore(args, req);
    const QJsonObject resp = runDwgCore(req, 180000);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        QJsonObject e = resp;
        if (!e.contains(QStringLiteral("error_code"))) e.insert(QStringLiteral("error_code"), QStringLiteral("etransmit_failed"));
        return e;
    }
    QJsonObject r = resp.value(QStringLiteral("result")).toObject();
    r.insert(QStringLiteral("engine"), QStringLiteral("AiDwgEngine + AiDwgCore native ETRANSMIT packager"));
    return makeOk(r);
}

// =========================================================================
// NAT05 · native DATAEXTRACTION + WBLOCK
// =========================================================================
QJsonObject AiDwgEngine::extractDwgData(const QJsonObject &args)
{
    auto fail = [](const QString &code, const QString &message) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), message},
                           {QStringLiteral("error_code"), code}};
    };
    const QString rawFile = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (rawFile.isEmpty()) return fail(QStringLiteral("invalid_arguments"), QStringLiteral("Укажите file_path для extract_dwg_data."));
    const QString src = resolveDwgInputPath(args, rawFile);
    if (src.isEmpty() || !QFileInfo::exists(src)) return fail(QStringLiteral("file_not_found"), QStringLiteral("Файл чертежа не найден: %1").arg(rawFile));
    QJsonObject req = coreArgsWithoutServiceKeys(args,
        {QStringLiteral("file_path"), QStringLiteral("output_csv_path"), QStringLiteral("output_json_path"),
         QStringLiteral("output_path"), QStringLiteral("op")});
    req.insert(QStringLiteral("op"), QStringLiteral("extract_data"));
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(src));
    const QString rawCsv = args.value(QStringLiteral("output_csv_path")).toString().trimmed();
    if (!rawCsv.isEmpty()) {
        QString resolved, code, msg;
        if (!resolveDwgEngineOutputPath(args, rawCsv, QStringLiteral("csv"), resolved, code, msg)) return fail(code, msg);
        req.insert(QStringLiteral("output_csv_path"), QDir::toNativeSeparators(resolved));
    }
    const QString rawJson = args.value(QStringLiteral("output_json_path")).toString().trimmed();
    if (!rawJson.isEmpty()) {
        QString resolved, code, msg;
        if (!resolveDwgEngineOutputPath(args, rawJson, QStringLiteral("json"), resolved, code, msg)) return fail(code, msg);
        req.insert(QStringLiteral("output_json_path"), QDir::toNativeSeparators(resolved));
    }
    const QJsonObject resp = runDwgCore(req, 90000);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        QJsonObject e = resp;
        if (!e.contains(QStringLiteral("error_code"))) e.insert(QStringLiteral("error_code"), QStringLiteral("extract_data_failed"));
        return e;
    }
    QJsonObject r = resp.value(QStringLiteral("result")).toObject();
    r.insert(QStringLiteral("engine"), QStringLiteral("AiDwgEngine + AiDwgCore native DATAEXTRACTION"));
    return makeOk(r);
}

QJsonObject AiDwgEngine::exportDwgWblock(const QJsonObject &args)
{
    auto fail = [](const QString &code, const QString &message) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), message},
                           {QStringLiteral("error_code"), code}};
    };
    const QString rawFile = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (rawFile.isEmpty()) return fail(QStringLiteral("invalid_arguments"), QStringLiteral("Укажите file_path для wblock_export_dwg."));
    const QString src = resolveDwgInputPath(args, rawFile);
    if (src.isEmpty() || !QFileInfo::exists(src)) return fail(QStringLiteral("file_not_found"), QStringLiteral("Исходный чертёж не найден: %1").arg(rawFile));
    const QString rawOut = args.value(QStringLiteral("output_path")).toString().trimmed();
    QString out, code, msg;
    if (!resolveDwgEngineOutputPath(args, rawOut, QStringLiteral("dwg"), out, code, msg)) return fail(code, msg);
    if (canonicalOrParentJoinedPath(src) == canonicalOrParentJoinedPath(out)) {
        return fail(QStringLiteral("output_matches_input"), QStringLiteral("output_path не может совпадать с исходным file_path."));
    }
    QJsonObject req = coreArgsWithoutServiceKeys(args,
        {QStringLiteral("file_path"), QStringLiteral("output_path"), QStringLiteral("op")});
    req.insert(QStringLiteral("op"), QStringLiteral("wblock_export"));
    req.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(src));
    req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(out));
    const QJsonObject resp = runDwgCore(req, 90000);
    if (!resp.value(QStringLiteral("ok")).toBool()) {
        QJsonObject e = resp;
        if (!e.contains(QStringLiteral("error_code"))) e.insert(QStringLiteral("error_code"), QStringLiteral("wblock_failed"));
        return e;
    }
    QJsonObject r = resp.value(QStringLiteral("result")).toObject();
    r.insert(QStringLiteral("engine"), QStringLiteral("AiDwgEngine + AiDwgCore native WBLOCK exporter"));
    return makeOk(r);
}

// =========================================================================
// NAT06 · native .lin/.pat patterns (inspect / export)
// =========================================================================
QJsonObject AiDwgEngine::inspectCadPattern(const QJsonObject &args)
{
    auto fail = [](const QString &code, const QString &message) {
        return QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), message},
                           {QStringLiteral("error_code"), code}};
    };
    QString action = args.value(QStringLiteral("action")).toString().trimmed().toLower();
    if (action.isEmpty()) {
        action = (args.contains(QStringLiteral("output_path")) &&
                  (args.contains(QStringLiteral("patterns")) || args.contains(QStringLiteral("linetypes"))))
            ? QStringLiteral("export") : QStringLiteral("inspect");
    }
    if (action == QLatin1String("export")) {
        const QString rawOut = args.value(QStringLiteral("output_path")).toString().trimmed();
        QString out, code, msg;
        if (!resolveDwgEngineOutputPath(args, rawOut, QStringLiteral("lin"), out, code, msg)) return fail(code, msg);
        QJsonObject req = coreArgsWithoutServiceKeys(args,
            {QStringLiteral("output_path"), QStringLiteral("action"), QStringLiteral("op")});
        req.insert(QStringLiteral("op"), QStringLiteral("export_cad_pattern"));
        req.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(out));
        const QJsonObject resp = runDwgCore(req, 45000);
        if (!resp.value(QStringLiteral("ok")).toBool()) return resp;
        QJsonObject r = resp.value(QStringLiteral("result")).toObject();
        r.insert(QStringLiteral("action"), QStringLiteral("export"));
        return makeOk(r);
    }
    if (action == QLatin1String("inspect")) {
        const QString raw = args.value(QStringLiteral("file_path")).toString().trimmed();
        if (raw.isEmpty()) return fail(QStringLiteral("invalid_arguments"), QStringLiteral("Укажите file_path (.lin/.pat) для inspect_cad_pattern."));
        const QString src = resolveDwgInputPath(args, raw);
        if (src.isEmpty() || !QFileInfo::exists(src)) return fail(QStringLiteral("file_not_found"), QStringLiteral("Файл .lin/.pat не найден: %1").arg(raw));
        const QJsonObject resp = runDwgCore(QJsonObject{
            {QStringLiteral("op"), QStringLiteral("inspect_cad_pattern")},
            {QStringLiteral("file_path"), QDir::toNativeSeparators(src)}
        }, 45000);
        if (!resp.value(QStringLiteral("ok")).toBool()) return resp;
        return makeOk(resp.value(QStringLiteral("result")).toObject());
    }
    return fail(QStringLiteral("invalid_action"),
                QStringLiteral("Неизвестное действие inspect_cad_pattern: '%1'. Допустимо: inspect | export.").arg(action));
}

int AiDwgEngine::cleanupTempFiles(int maxAgeHours)
{
    int removed = 0;
    const QDateTime cutoff = (maxAgeHours > 0)
        ? QDateTime::currentDateTime().addSecs(-qint64(maxAgeHours) * 3600)
        : QDateTime();
    QDir d(defaultTempDir());
    if (!d.exists()) return 0;
    const QFileInfoList entries = d.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : entries) {
        if (!cutoff.isValid() || fi.lastModified() <= cutoff) {
            if (QFile::remove(fi.absoluteFilePath())) ++removed;
        }
    }
    return removed;
}

bool AiDwgEngine::prepareCachedPlotDwg(int plotId,
                                       QString &outPath,
                                       quint64 *outDwgId,
                                       bool *outNeedsCleanup,
                                       QString *errOut)
{
    return AiHostRegistry::host()->prepareCachedDrawing(plotId, outPath, outDwgId, outNeedsCleanup, errOut);
}

void AiDwgEngine::resolveVProjectXrefsCached(int hostPlotId,
                                             QJsonObject &xrefMapOut,
                                             QJsonArray &xrefMetaOut,
                                             QStringList *tempFilesToCleanupOut,
                                             quint64 knownHostDwgId)
{
    AiHostRegistry::host()->resolveDrawingXrefs(
        hostPlotId, xrefMapOut, xrefMetaOut, tempFilesToCleanupOut, knownHostDwgId);
}
