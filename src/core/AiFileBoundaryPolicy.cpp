#include "AiFileBoundaryPolicy.h"
#include "documents/AiPdfPreflight.h"
#include "AiToolCancellation.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>
#include <cstdio>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

QString stripExtendedPrefix(QString path)
{
#ifdef Q_OS_WIN
    if (path.startsWith(QStringLiteral("\\\\?\\"), Qt::CaseInsensitive) &&
        path.size() >= 6 && path.at(4).isLetter() && path.at(5) == QLatin1Char(':')) {
        path = path.mid(4);
    } else if (path.startsWith(QStringLiteral("//?/"), Qt::CaseInsensitive) &&
               path.size() >= 6 && path.at(4).isLetter() && path.at(5) == QLatin1Char(':')) {
        path = path.mid(4);
    }
#endif
    return path;
}

QString normalizeCleanSlashPath(QString path)
{
    path = stripExtendedPrefix(QDir::fromNativeSeparators(path.trimmed()));
    if (path.isEmpty()) return {};
    path = QDir::cleanPath(path);
    path = stripExtendedPrefix(path);
#ifdef Q_OS_WIN
    while (path.size() > 3 && path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
#else
    while (path.size() > 1 && path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
#endif
    return path;
}

QString canonicalizeExistingEntry(const QFileInfo &fi)
{
#ifdef Q_OS_WIN
    // Use native Win32 handle resolution when available so NTFS junctions & symlinks
    // always resolve reliably even inside non-admin test environments.
    const QString absNative = QDir::toNativeSeparators(fi.absoluteFilePath());
    const std::wstring wPath = absNative.toStdWString();
    HANDLE h = CreateFileW(
        wPath.c_str(),
        0,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        wchar_t buf[32768];
        const DWORD len = GetFinalPathNameByHandleW(h, buf, 32768, FILE_NAME_NORMALIZED);
        CloseHandle(h);
        if (len > 0 && len < 32768) {
            const QString resolved = QString::fromWCharArray(buf, static_cast<int>(len));
            const QString cleaned = normalizeCleanSlashPath(resolved);
            if (!cleaned.isEmpty() && !AiFileBoundaryPolicy::isNetworkOrUncPath(resolved)) {
                return cleaned;
            }
        }
    }
#endif
    const QString qtCanon = fi.canonicalFilePath();
    if (!qtCanon.isEmpty()) {
        return normalizeCleanSlashPath(qtCanon);
    }
    return normalizeCleanSlashPath(fi.absoluteFilePath());
}

void addPathIfNonEmpty(QList<AiFileBoundaryPathEntry> &out,
                       const QString &fieldPath,
                       const QString &rawVal,
                       bool isWrite)
{
    const QString trimmed = rawVal.trimmed();
    if (!trimmed.isEmpty()) {
        out.append(AiFileBoundaryPathEntry{fieldPath, trimmed, isWrite});
    }
}

void extractPathsFromBlocksArray(const QJsonArray &arr,
                                 const QString &prefix,
                                 QList<AiFileBoundaryPathEntry> &readsOut)
{
    for (int i = 0; i < arr.size(); ++i) {
        const QJsonObject obj = arr.at(i).toObject();
        if (obj.isEmpty()) continue;
        const QString itemPrefix = QStringLiteral("%1[%2]").arg(prefix).arg(i);
        for (const char *k : {"file_path", "path", "image_path"}) {
            if (obj.value(QLatin1String(k)).isString()) {
                addPathIfNonEmpty(readsOut, itemPrefix + QLatin1Char('.') + QLatin1String(k),
                                  obj.value(QLatin1String(k)).toString(), false);
            }
        }
        if (obj.value(QStringLiteral("blocks")).isArray()) {
            extractPathsFromBlocksArray(obj.value(QStringLiteral("blocks")).toArray(),
                                        itemPrefix + QStringLiteral(".blocks"), readsOut);
        }
        if (obj.value(QStringLiteral("images")).isArray()) {
            extractPathsFromBlocksArray(obj.value(QStringLiteral("images")).toArray(),
                                        itemPrefix + QStringLiteral(".images"), readsOut);
        }
        if (obj.value(QStringLiteral("image")).isObject()) {
            const QJsonObject imgObj = obj.value(QStringLiteral("image")).toObject();
            for (const char *k : {"file_path", "path"}) {
                if (imgObj.value(QLatin1String(k)).isString()) {
                    addPathIfNonEmpty(readsOut, itemPrefix + QStringLiteral(".image.") + QLatin1String(k),
                                      imgObj.value(QLatin1String(k)).toString(), false);
                }
            }
        }
    }
}

void extractPathsFromObjectRecursive(const QString &toolName,
                                     const QJsonObject &obj,
                                     const QString &prefix,
                                     int depth,
                                     QList<AiFileBoundaryPathEntry> &readsOut,
                                     QList<AiFileBoundaryPathEntry> &writesOut)
{
    if (depth > 4) return;

    auto fieldKey = [&](const QString &k) -> QString {
        return prefix.isEmpty() ? k : (prefix + QLatin1Char('.') + k);
    };

    static const char *const kTopReadKeys[] = {
        "file_path", "twin_path", "input_path", "file_path_old", "file_path_new",
        "compare_with_path", "file_path_a", "file_path_b", "previous_dir", "current_dir",
        "overrides_path", "file_old", "file_new", "folder_path", "project_dir", "target_file", "graph_db_path",
        "input_dir", "template_path",
        "base_file_path", "library_path", "organization_logo_path",
        "accoreconsole_path", "las_path", "old_file_path", "new_file_path", "dwg_path",
        "project_root", "dir_path", "db_path", "plot_style_path", "lin_file_path", "lin_path",
        "import_bcf_path"
    };
    for (const char *rk : kTopReadKeys) {
        const QString k = QLatin1String(rk);
        if (obj.value(k).isString()) {
            addPathIfNonEmpty(readsOut, fieldKey(k), obj.value(k).toString(), false);
        }
    }

    static const char *const kWriteKeys[] = {
        "output_path", "output_pdf", "output_svg", "output_dwg",
        "output_xlsx", "output_docx", "output_annotated_dwg",
        "annotate_output_path", "output_revcloud_path", "output_spec_dwg",
        "output_merged_dwg", "export_report_xlsx", "export_report_docx",
        "report_xlsx_path", "report_docx_path", "output_dir", "target_path",
        "output_zip_path", "output_csv_path", "output_json_path", "output_bcf_path",
        "output_xlsx_path", "export_dxf_path", "output_diff_pdf",
        "export_interface_requests_md_path", "export_interface_requests_bcf_path"
    };
    for (const char *wk : kWriteKeys) {
        const QString k = QLatin1String(wk);
        if (obj.value(k).isString()) {
            addPathIfNonEmpty(writesOut, fieldKey(k), obj.value(k).toString(), true);
        }
    }

    for (const char *arrKey : {"file_paths", "files", "sources", "drawings", "xrefs", "include_files", "entries",
                               "register_artifacts", "collect_files", "allowed_files", "directories"}) {
        const QString k = QLatin1String(arrKey);
        if (!obj.value(k).isArray()) continue;
        const QJsonArray arr = obj.value(k).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            const QJsonValue &v = arr.at(i);
            const QString itemPrefix = QStringLiteral("%1[%2]").arg(fieldKey(k)).arg(i);
            if (v.isString()) {
                addPathIfNonEmpty(readsOut, itemPrefix, v.toString(), false);
            } else if (v.isObject()) {
                const QJsonObject itemObj = v.toObject();
                for (const char *pk : {"file_path", "path", "input_path", "source_path", "plot_style_path"}) {
                    const QString pKey = QLatin1String(pk);
                    if (itemObj.value(pKey).isString()) {
                        addPathIfNonEmpty(readsOut, itemPrefix + QLatin1Char('.') + pKey,
                                          itemObj.value(pKey).toString(), false);
                    }
                }
                // Names inside a package are relative; an absolute path or ".." would be a write elsewhere.
                for (const char *tk : {"target_path", "relative_path"}) {
                    const QString tKey = QLatin1String(tk);
                    const QString target = QDir::fromNativeSeparators(itemObj.value(tKey).toString().trimmed());
                    if (QDir::isAbsolutePath(target) || target.contains(QLatin1Char(':')) ||
                        target.split(QLatin1Char('/')).contains(QStringLiteral(".."))) {
                        addPathIfNonEmpty(writesOut, itemPrefix + QLatin1Char('.') + tKey, target, true);
                    }
                }
            }
        }
    }

    for (const char *strArrKey : {"library_paths", "xref_search_dirs", "style_search_paths"}) {
        const QString k = QLatin1String(strArrKey);
        if (obj.value(k).isString()) {
            addPathIfNonEmpty(readsOut, fieldKey(k), obj.value(k).toString(), false);
            continue;
        }
        if (!obj.value(k).isArray()) continue;
        const QJsonArray arr = obj.value(k).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (arr.at(i).isString()) {
                addPathIfNonEmpty(readsOut, QStringLiteral("%1[%2]").arg(fieldKey(k)).arg(i),
                                  arr.at(i).toString(), false);
            }
        }
    }

    if (obj.value(QStringLiteral("xref_map")).isObject()) {
        const QJsonObject xm = obj.value(QStringLiteral("xref_map")).toObject();
        for (auto it = xm.constBegin(); it != xm.constEnd(); ++it) {
            if (it.value().isString()) {
                addPathIfNonEmpty(readsOut, fieldKey(QStringLiteral("xref_map.")) + it.key(),
                                  it.value().toString(), false);
            }
        }
    }

    if (obj.value(QStringLiteral("operations")).isArray()) {
        const QJsonArray ops = obj.value(QStringLiteral("operations")).toArray();
        for (int i = 0; i < ops.size(); ++i) {
            const QJsonObject opObj = ops.at(i).toObject();
            if (opObj.isEmpty()) continue;
            const QString opPrefix = QStringLiteral("%1[%2]").arg(fieldKey(QStringLiteral("operations"))).arg(i);
            for (const char *pk : {"file_path", "path"}) {
                const QString pKey = QLatin1String(pk);
                if (opObj.value(pKey).isString()) {
                    addPathIfNonEmpty(readsOut, opPrefix + QLatin1Char('.') + pKey,
                                      opObj.value(pKey).toString(), false);
                }
            }
            if (opObj.value(QStringLiteral("path_map")).isObject()) {
                const QJsonObject pm = opObj.value(QStringLiteral("path_map")).toObject();
                for (auto it = pm.constBegin(); it != pm.constEnd(); ++it) {
                    if (it.value().isString()) {
                        addPathIfNonEmpty(readsOut, opPrefix + QStringLiteral(".path_map.") + it.key(),
                                          it.value().toString(), false);
                    }
                }
            }
        }
    }

    for (const char *bk : {"blocks", "append_blocks", "pages", "replace_section", "insert_blocks_at"}) {
        const QString k = QLatin1String(bk);
        if (obj.value(k).isArray()) {
            extractPathsFromBlocksArray(obj.value(k).toArray(), fieldKey(k), readsOut);
        }
    }

    for (const char *jk : {"spec_json", "drawing_json", "content_json"}) {
        const QString k = QLatin1String(jk);
        const QString rawJson = obj.value(k).toString().trimmed();
        if (rawJson.startsWith(QLatin1Char('{'))) {
            const QJsonDocument parsed = QJsonDocument::fromJson(rawJson.toUtf8());
            if (parsed.isObject()) {
                extractPathsFromObjectRecursive(toolName, parsed.object(), fieldKey(k), depth + 1, readsOut, writesOut);
            }
        }
    }
}

bool atomicMoveFile(const QString &srcStaging,
                    const QString &dstFinal,
                    bool allowOverwriteExisting,
                    bool &outAlreadyExists,
                    QString &errOut)
{
    outAlreadyExists = false;
    const QFileInfo dstInfo(dstFinal);

#ifdef Q_OS_WIN
    const std::wstring srcW = QDir::toNativeSeparators(srcStaging).toStdWString();
    const std::wstring dstW = QDir::toNativeSeparators(dstFinal).toStdWString();
    const DWORD flags = allowOverwriteExisting ? MOVEFILE_REPLACE_EXISTING : 0;
    if (MoveFileExW(srcW.c_str(), dstW.c_str(), flags)) {
        return true;
    }
    const DWORD errCode = GetLastError();
    if (!allowOverwriteExisting && (errCode == ERROR_ALREADY_EXISTS || errCode == ERROR_FILE_EXISTS)) {
        outAlreadyExists = true;
        errOut = QStringLiteral("Целевой файл появился во время операции и перезапись запрещена: %1")
                     .arg(QDir::toNativeSeparators(dstFinal));
        return false;
    }
    if (errCode == ERROR_NOT_SAME_DEVICE) {
        const QString ext = dstInfo.suffix().isEmpty() ? QStringLiteral("tmp") : dstInfo.suffix();
        const QString siblingTmp = dstInfo.absolutePath() +
            QStringLiteral("/.aicore_commit_%1.%2").arg(QUuid::createUuid().toString(QUuid::Id128).left(12), ext);
        const std::wstring sibW = QDir::toNativeSeparators(siblingTmp).toStdWString();
        if (!CopyFileW(srcW.c_str(), sibW.c_str(), TRUE)) {
            errOut = QStringLiteral("Не удалось скопировать результат в целевой каталог %1 (код Win32: %2).")
                         .arg(QDir::toNativeSeparators(dstFinal)).arg(GetLastError());
            return false;
        }
        if (MoveFileExW(sibW.c_str(), dstW.c_str(), flags)) {
            QFile::remove(srcStaging);
            return true;
        }
        const DWORD moveErr = GetLastError();
        DeleteFileW(sibW.c_str());
        if (!allowOverwriteExisting && (moveErr == ERROR_ALREADY_EXISTS || moveErr == ERROR_FILE_EXISTS)) {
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
    if (!allowOverwriteExisting && (QFileInfo::exists(dstFinal) || QFileInfo(dstFinal).isSymLink())) {
        outAlreadyExists = true;
        errOut = QStringLiteral("Целевой файл уже существует и перезапись запрещена: %1")
                     .arg(QDir::toNativeSeparators(dstFinal));
        return false;
    }
    if (allowOverwriteExisting) {
        const QByteArray srcBytes = QFile::encodeName(srcStaging);
        const QByteArray dstBytes = QFile::encodeName(dstFinal);
        if (::rename(srcBytes.constData(), dstBytes.constData()) == 0) {
            return true;
        }
    } else if (QFile::rename(srcStaging, dstFinal)) {
        return true;
    }
    if (!allowOverwriteExisting && (QFileInfo::exists(dstFinal) || QFileInfo(dstFinal).isSymLink())) {
        outAlreadyExists = true;
        errOut = QStringLiteral("Целевой файл появился во время операции и перезапись запрещена: %1")
                     .arg(QDir::toNativeSeparators(dstFinal));
        return false;
    }
    const QString ext = dstInfo.suffix().isEmpty() ? QStringLiteral("tmp") : dstInfo.suffix();
    const QString siblingTmp = dstInfo.absolutePath() +
        QStringLiteral("/.aicore_commit_%1.%2").arg(QUuid::createUuid().toString(QUuid::Id128).left(12), ext);
    if (!QFile::copy(srcStaging, siblingTmp)) {
        errOut = QStringLiteral("Не удалось скопировать результат в целевой каталог %1.").arg(dstFinal);
        return false;
    }
    if (allowOverwriteExisting) {
        const QByteArray sibBytes = QFile::encodeName(siblingTmp);
        const QByteArray dstBytes = QFile::encodeName(dstFinal);
        if (::rename(sibBytes.constData(), dstBytes.constData()) == 0) {
            QFile::remove(srcStaging);
            return true;
        }
    } else if (QFile::rename(siblingTmp, dstFinal)) {
        QFile::remove(srcStaging);
        return true;
    }
    QFile::remove(siblingTmp);
    errOut = QStringLiteral("Не удалось перенести результат в %1.").arg(dstFinal);
    return false;
#endif
}

QStringList canonicalizeRoots(const QStringList &rawRoots)
{
    QStringList out;
    for (const QString &r : rawRoots) {
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(r, false);
        if (!c.isEmpty() && !out.contains(c, Qt::CaseInsensitive)) {
            out.append(c);
        }
    }
    return out;
}

} // namespace

AiOwnedTempFile::AiOwnedTempFile(const QString &filePath,
                                 bool takeOwnership,
                                 const QStringList &protectedPaths)
    : mPath(filePath.trimmed())
    , mOwned(takeOwnership && !mPath.isEmpty())
    , mProtectedPaths(protectedPaths)
{
}

AiOwnedTempFile::~AiOwnedTempFile()
{
    discard();
}

AiOwnedTempFile::AiOwnedTempFile(AiOwnedTempFile &&other) noexcept
    : mPath(std::move(other.mPath))
    , mOwned(other.mOwned)
    , mProtectedPaths(std::move(other.mProtectedPaths))
{
    other.mOwned = false;
    other.mPath.clear();
}

AiOwnedTempFile &AiOwnedTempFile::operator=(AiOwnedTempFile &&other) noexcept
{
    if (this != &other) {
        discard();
        mPath = std::move(other.mPath);
        mOwned = other.mOwned;
        mProtectedPaths = std::move(other.mProtectedPaths);
        other.mOwned = false;
        other.mPath.clear();
    }
    return *this;
}

void AiOwnedTempFile::reset(const QString &filePath,
                            bool takeOwnership,
                            const QStringList &protectedPaths)
{
    discard();
    mPath = filePath.trimmed();
    mOwned = takeOwnership && !mPath.isEmpty();
    mProtectedPaths = protectedPaths;
}

QString AiOwnedTempFile::release()
{
    mOwned = false;
    return mPath;
}

void AiOwnedTempFile::addProtectedPath(const QString &path)
{
    const QString trimmed = path.trimmed();
    if (!trimmed.isEmpty()) {
        mProtectedPaths.append(trimmed);
    }
}

void AiOwnedTempFile::discard()
{
    if (!mOwned || mPath.isEmpty()) {
        mOwned = false;
        return;
    }
    for (const QString &prot : mProtectedPaths) {
        if (AiFileBoundaryPolicy::areSameCanonicalPath(mPath, prot)) {
            mOwned = false;
            return;
        }
    }
    const QFileInfo fi(mPath);
    if (fi.exists() && fi.isFile()) {
        QFile::remove(mPath);
    }
    mOwned = false;
}

bool AiOwnedOutputTarget::prepare(const QStringList &protectedInputPaths,
                                  const QString &requestedOutPathRaw,
                                  const QString &defaultOutDir,
                                  const QString &tempDir,
                                  const QString &slug,
                                  const QString &opTag,
                                  const QString &ext,
                                  bool allowOverwriteExisting,
                                  QString &errOut,
                                  bool allowTransactionalInPlace,
                                  const QString &backupDir)
{
    discard();
    mProtectedPaths = protectedInputPaths;
    mAllowTransactionalInPlace = allowTransactionalInPlace;
    mAllowOverwriteExisting = allowOverwriteExisting || allowTransactionalInPlace;
    mBackupDir = backupDir.trimmed();
    mBackupPath.clear();
    mExistedBeforeCommit = false;

    const QString cleanExt = ext.trimmed().isEmpty() ? QStringLiteral("out") : ext.trimmed().toLower();
    const QString reqTrimmed = requestedOutPathRaw.trimmed();
    QString baseOutDir = defaultOutDir.trimmed();
    if (baseOutDir.isEmpty()) baseOutDir = tempDir;
    if (!baseOutDir.isEmpty() && !baseOutDir.endsWith(QLatin1Char('/')) && !baseOutDir.endsWith(QLatin1Char('\\'))) {
        baseOutDir.append(QLatin1Char('/'));
    }
    QString stageDir = tempDir.trimmed();
    if (stageDir.isEmpty()) stageDir = baseOutDir;
    if (!stageDir.isEmpty() && !stageDir.endsWith(QLatin1Char('/')) && !stageDir.endsWith(QLatin1Char('\\'))) {
        stageDir.append(QLatin1Char('/'));
    }
    if (mBackupDir.isEmpty()) {
        mBackupDir = stageDir + QStringLiteral(".aicore_backups");
    }

    auto matchesProtected = [&](const QString &cand) -> bool {
        for (const QString &p : mProtectedPaths) {
            if (AiFileBoundaryPolicy::areSameCanonicalPath(cand, p)) {
                return true;
            }
        }
        return false;
    };

    if (reqTrimmed.isEmpty()) {
        const QString safeSlug = slug.trimmed().isEmpty() ? QStringLiteral("output") : slug.trimmed();
        const QString safeTag = opTag.trimmed().isEmpty() ? QStringLiteral("op") : opTag.trimmed();
        for (int attempt = 0; attempt < 16; ++attempt) {
            const QString u = QUuid::createUuid().toString(QUuid::Id128).left(12);
            const QString cand = baseOutDir + QStringLiteral("%1_%2_%3.%4").arg(safeSlug, safeTag, u, cleanExt);
            const QFileInfo fi(cand);
            if (!fi.exists() && !fi.isSymLink() && !matchesProtected(cand)) {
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
        if (!mAllowTransactionalInPlace && matchesProtected(reqTrimmed)) {
            errOut = QStringLiteral("Перезапись исходного файла запрещена: output_path совпадает с входным файлом (%1). Укажите новый путь.")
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

    QDir().mkpath(stageDir);
    for (int attempt = 0; attempt < 16; ++attempt) {
        const QString u = QUuid::createUuid().toString(QUuid::Id128).left(16);
        const QString cand = stageDir + QStringLiteral(".aicore_stage_%1_%2.%3").arg(opTag, u, stageExt);
        const QFileInfo fi(cand);
        if (!fi.exists() && !fi.isSymLink() && !matchesProtected(cand) &&
            !AiFileBoundaryPolicy::areSameCanonicalPath(cand, mFinalPath)) {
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

void AiOwnedOutputTarget::discard()
{
    if (!mPrepared || mCommitted) {
        mPrepared = false;
        mStagingPath.clear();
        return;
    }
    if (!mStagingPath.isEmpty()) {
        const QFileInfo fi(mStagingPath);
        bool isProtected = AiFileBoundaryPolicy::areSameCanonicalPath(mStagingPath, mFinalPath);
        for (const QString &p : mProtectedPaths) {
            if (AiFileBoundaryPolicy::areSameCanonicalPath(mStagingPath, p)) {
                isProtected = true;
                break;
            }
        }
        if (!isProtected && (fi.exists() || fi.isSymLink())) {
            QFile::remove(mStagingPath);
        }
    }
    mPrepared = false;
    mStagingPath.clear();
}

bool AiOwnedOutputTarget::commit(QString &committedPathOut, QString &errOut)
{
    if (!mPrepared || mCommitted) {
        errOut = QStringLiteral("Выходной буфер операции не подготовлен.");
        return false;
    }
    if (AiToolCancellation::isCancelled()) {
        discard();
        errOut = QStringLiteral("Операция отменена пользователем.");
        return false;
    }
    const QFileInfo stInfo(mStagingPath);
    if (!stInfo.exists() || !stInfo.isFile() || stInfo.size() <= 0) {
        discard();
        errOut = QStringLiteral("Исполнитель не создал непустой выходной файл.");
        return false;
    }
    const QFileInfo dstInfo(mFinalPath);
    if (!mAllowTransactionalInPlace) {
        for (const QString &p : mProtectedPaths) {
            if (AiFileBoundaryPolicy::areSameCanonicalPath(mFinalPath, p)) {
                discard();
                errOut = QStringLiteral("Перезапись исходного файла запрещена.");
                return false;
            }
        }
    }
    if (!mAllowOverwriteExisting && (dstInfo.exists() || dstInfo.isSymLink())) {
        discard();
        errOut = QStringLiteral("Целевой файл уже существует и перезапись запрещена: %1")
                     .arg(QDir::toNativeSeparators(mFinalPath));
        return false;
    }

    mExistedBeforeCommit = dstInfo.exists() && dstInfo.isFile();
    if (mAllowTransactionalInPlace && mExistedBeforeCommit) {
        QString bErr;
        const QString bk = AiFileBoundaryPolicy::createBackupCopy(mFinalPath, mBackupDir, &bErr);
        if (bk.isEmpty()) {
            discard();
            errOut = bErr.isEmpty() ? QStringLiteral("Не удалось создать резервную копию перед атомарной заменой.") : bErr;
            return false;
        }
        mBackupPath = bk;
    }

    QDir().mkpath(dstInfo.absolutePath());
    bool alreadyExists = false;
    if (!atomicMoveFile(mStagingPath, mFinalPath, mAllowOverwriteExisting, alreadyExists, errOut)) {
        discard();
        return false;
    }

    mCommitted = true;
    mPrepared = false;
    mStagingPath.clear();
    committedPathOut = QDir::toNativeSeparators(mFinalPath);
    return true;
}

bool AiOwnedOutputTarget::rollbackCommitted(QString *errOut)
{
    if (!mCommitted || mFinalPath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Нет зафиксированной транзакции для отката.");
        return false;
    }
    if (!mExistedBeforeCommit) {
        if (QFileInfo::exists(mFinalPath) && !QFile::remove(mFinalPath)) {
            if (errOut) *errOut = QStringLiteral("Не удалось удалить созданный файл при откате: %1").arg(mFinalPath);
            return false;
        }
        mCommitted = false;
        return true;
    }
    if (mBackupPath.isEmpty() || !QFileInfo::exists(mBackupPath)) {
        if (errOut) *errOut = QStringLiteral("Резервная копия для отката отсутствует: %1").arg(mBackupPath);
        return false;
    }
    QString mvErr;
    if (!AiFileBoundaryPolicy::atomicReplaceFile(mBackupPath, mFinalPath, true, &mvErr)) {
        if (errOut) *errOut = mvErr;
        return false;
    }
    mBackupPath.clear();
    mCommitted = false;
    return true;
}

bool AiFileBoundaryPolicy::isNetworkOrUncPath(const QString &rawPath)
{
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) return false;

    if (trimmed.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive)) {
        static const QRegularExpression slashes(QStringLiteral("^[/\\\\]*"));
        const QString lead = slashes.match(trimmed.mid(5)).captured();
        if (lead.size() >= 2 && lead.contains(QLatin1Char('\\'))) return true; // Windows reads \\ as a server
        const QUrl url(trimmed);
        if (url.isValid() && url.isLocalFile()) {
            const QString host = url.host().trimmed();
            if (!host.isEmpty() && host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) != 0) {
                return true;
            }
            return isNetworkOrUncPath(url.toLocalFile());
        }
        return true;
    }

    QString back = trimmed;
    back.replace(QLatin1Char('/'), QLatin1Char('\\'));
    if (back.startsWith(QStringLiteral("\\??\\"))) back.replace(0, 4, QStringLiteral("\\\\?\\")); // NT form of \\?\

    if (back.startsWith(QStringLiteral("\\\\?\\UNC\\"), Qt::CaseInsensitive)) {
        return true;
    }
    if (back.startsWith(QStringLiteral("\\\\?\\")) || back.startsWith(QStringLiteral("\\\\.\\"))) {
        if (back.startsWith(QStringLiteral("\\\\?\\")) &&
            back.size() >= 6 && back.at(4).isLetter() && back.at(5) == QLatin1Char(':')) {
            return false;
        }
        return true;
    }
    if (back.startsWith(QStringLiteral("\\\\"))) {
        return true;
    }
    return false;
}

bool AiFileBoundaryPolicy::isMisleadingWindowsPath(const QString &path)
{
    QString p = path.trimmed();
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (p.startsWith(QLatin1String("//?/"))) p.remove(0, 4);
    if (p.size() >= 2 && p.at(0).isLetter() && p.at(1) == QLatin1Char(':')) p.remove(0, 2);
    if (p.contains(QLatin1Char(':'))) return true;
    static const QRegularExpression device(QStringLiteral("^(con|prn|aux|nul|com[1-9]|lpt[1-9])(\\..*)?$"),
                                           QRegularExpression::CaseInsensitiveOption);
    for (const QString &part : p.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QLatin1String(".") || part == QLatin1String("..")) continue;
        if (part.endsWith(QLatin1Char('.')) || part.endsWith(QLatin1Char(' ')) || device.match(part).hasMatch()) return true;
    }
    return false;
}

QString AiFileBoundaryPolicy::resolveCanonicalPath(const QString &rawPath,
                                                   bool mustExist,
                                                   QString *errOut)
{
    QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Путь к файлу пуст.");
        return {};
    }
    if (isNetworkOrUncPath(trimmed)) {
        if (errOut) *errOut = QStringLiteral("Сетевой или UNC-путь отклонён: %1").arg(rawPath);
        return {};
    }
    if (trimmed.startsWith(QStringLiteral("file://"), Qt::CaseInsensitive)) {
        const QUrl url(trimmed);
        if (url.isValid() && url.isLocalFile()) {
            trimmed = url.toLocalFile();
        }
    }
    trimmed = stripExtendedPrefix(trimmed);

    const QFileInfo fi(trimmed);
    if (fi.exists()) {
        return canonicalizeExistingEntry(fi);
    }
    if (mustExist) {
        if (errOut) *errOut = QStringLiteral("Файл или каталог не найден: %1").arg(rawPath);
        return {};
    }
    if (fi.isSymLink() && !fi.symLinkTarget().isEmpty()) {
        return resolveCanonicalPath(fi.symLinkTarget(), false, errOut);
    }

    QString cur = normalizeCleanSlashPath(fi.absoluteFilePath());
    QStringList tailParts;
    while (!cur.isEmpty()) {
        const QFileInfo cfi(cur);
        if (cfi.exists()) {
            const QString baseCanon = canonicalizeExistingEntry(cfi);
            QString combined = baseCanon;
            for (const QString &part : tailParts) {
                if (!combined.endsWith(QLatin1Char('/'))) combined.append(QLatin1Char('/'));
                combined.append(part);
            }
            return normalizeCleanSlashPath(combined);
        }
        if (cfi.isSymLink() && !cfi.symLinkTarget().isEmpty()) {
            const QString targetCanon = resolveCanonicalPath(cfi.symLinkTarget(), false, errOut);
            if (targetCanon.isEmpty()) return {};
            QString combined = targetCanon;
            for (const QString &part : tailParts) {
                if (!combined.endsWith(QLatin1Char('/'))) combined.append(QLatin1Char('/'));
                combined.append(part);
            }
            return normalizeCleanSlashPath(combined);
        }
        const QString name = cfi.fileName();
        const QString parent = normalizeCleanSlashPath(cfi.path());
        if (name.isEmpty() || parent.isEmpty() || parent == cur) {
            break;
        }
        tailParts.prepend(name);
        cur = parent;
    }
    return normalizeCleanSlashPath(fi.absoluteFilePath());
}

QString AiFileBoundaryPolicy::realPath(const QString &existingPath)
{
    const QFileInfo fi(existingPath.trimmed());
    if (existingPath.trimmed().isEmpty() || !fi.exists()) return {};
    return isNetworkOrUncPath(fi.absoluteFilePath()) ? QDir::cleanPath(fi.canonicalFilePath()) : canonicalizeExistingEntry(fi);
}

void AiFileBoundaryPolicy::walkTree(const QString &root, QDir::Filters filters, const std::function<bool(const QFileInfo &)> &visit)
{
    QStringList pending{root};
    while (!pending.isEmpty()) {
        QDirIterator it(pending.takeLast(), filters | QDir::Dirs | QDir::NoDotAndDotDot);
        while (it.hasNext()) {
            const QFileInfo fi = it.nextFileInfo();
            if (fi.isDir()) {
                if (!fi.isSymLink() && !fi.isJunction()) pending.append(fi.filePath());
                if (!filters.testFlag(QDir::Dirs)) continue;
            }
            if (!visit(fi)) return;
        }
    }
}

bool AiFileBoundaryPolicy::isCanonicalPathInsideRoots(const QString &canonicalPath,
                                                      const QStringList &canonicalRoots)
{
    const QString normPath = normalizeCleanSlashPath(canonicalPath);
    if (normPath.isEmpty()) return false;

#ifdef Q_OS_WIN
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity cs = Qt::CaseSensitive;
#endif

    for (const QString &rawRoot : canonicalRoots) {
        const QString root = normalizeCleanSlashPath(rawRoot);
        if (root.isEmpty()) continue;
        if (QString::compare(normPath, root, cs) == 0) {
            return true;
        }
        const QString prefix = root.endsWith(QLatin1Char('/')) ? root : (root + QLatin1Char('/'));
        if (normPath.startsWith(prefix, cs)) {
            return true;
        }
    }
    return false;
}

QString AiFileBoundaryPolicy::outputOverInputError(const QStringList &outputs, const QStringList &inputs)
{
    for (const QString &out : outputs) {
        if (out.trimmed().isEmpty()) continue;
        for (const QString &in : inputs) {
            if (!in.trimmed().isEmpty() && areSameCanonicalPath(out, in)) {
                return QStringLiteral("Файл результата совпадает с исходным файлом «%1». Укажите другой путь: исходный файл не изменён.").arg(out);
            }
        }
    }
    return {};
}

bool AiFileBoundaryPolicy::areSameCanonicalPath(const QString &pathA, const QString &pathB)
{
    const QString a = pathA.trimmed();
    const QString b = pathB.trimmed();
    if (a.isEmpty() || b.isEmpty()) return false;
    if (isNetworkOrUncPath(a) || isNetworkOrUncPath(b)) {
        return QString::compare(QDir::cleanPath(QDir::fromNativeSeparators(a)),
                                QDir::cleanPath(QDir::fromNativeSeparators(b)),
                                Qt::CaseInsensitive) == 0;
    }
    const QString ca = resolveCanonicalPath(a, false);
    const QString cb = resolveCanonicalPath(b, false);
    if (ca.isEmpty() || cb.isEmpty()) return false;
#ifdef Q_OS_WIN
    return QString::compare(ca, cb, Qt::CaseInsensitive) == 0;
#else
    return ca == cb;
#endif
}

void AiFileBoundaryPolicy::extractToolPaths(const QString &toolName,
                                            const QJsonObject &normalizedArgs,
                                            QList<AiFileBoundaryPathEntry> &readsOut,
                                            QList<AiFileBoundaryPathEntry> &writesOut)
{
    readsOut.clear();
    writesOut.clear();
    extractPathsFromObjectRecursive(toolName, normalizedArgs, QString(), 0, readsOut, writesOut);
}

AiFileBoundaryCheckResult AiFileBoundaryPolicy::validate(const QString &toolName,
                                                         const QJsonObject &normalizedArgs,
                                                         const AiFileBoundaryContext &boundary,
                                                         const QStringList &extraAllowedReadRoots)
{
    AiFileBoundaryCheckResult res;
    if (AiToolCancellation::isCancelled()) {
        res.allowed = false;
        res.cancelled = true;
        res.denialCode = QStringLiteral("cancelled");
        res.denialReason = QStringLiteral("Операция отменена до проверки границ файлов.");
        return res;
    }

    extractToolPaths(toolName, normalizedArgs, res.checkedReads, res.checkedWrites);
    if (!boundary.enforceBoundaries && !boundary.blockNetworkPaths) {
        return res;
    }

    const QString defaultTempRoot = !boundary.tempWorkingRoot.trimmed().isEmpty()
        ? boundary.tempWorkingRoot.trimmed()
        : (QDir::tempPath() + QStringLiteral("/vproject_ai"));

    QStringList readRawRoots = boundary.allowedReadRoots + extraAllowedReadRoots;
    if (!boundary.workspaceOutputRoot.trimmed().isEmpty() && boundary.allowTempReads) {
        readRawRoots.append(boundary.workspaceOutputRoot);
    }
    if (boundary.allowTempReads && !defaultTempRoot.isEmpty()) {
        readRawRoots.append(defaultTempRoot);
    }
    const QStringList canonReadRoots = canonicalizeRoots(readRawRoots);

    QStringList writeRawRoots = boundary.allowedWriteRoots;
    if (!boundary.workspaceOutputRoot.trimmed().isEmpty()) {
        writeRawRoots.append(boundary.workspaceOutputRoot);
    }
    if (boundary.allowTempWrites && !defaultTempRoot.isEmpty()) {
        writeRawRoots.append(defaultTempRoot);
    }
    const QStringList canonWriteRoots = canonicalizeRoots(writeRawRoots);

    const QStringList explicitCanonReadRoots = canonicalizeRoots(boundary.allowedReadRoots + extraAllowedReadRoots);
    QStringList resolvedReadCanonPaths;

    for (const AiFileBoundaryPathEntry &entry : res.checkedReads) {
        if (AiToolCancellation::isCancelled()) {
            res.allowed = false;
            res.cancelled = true;
            res.denialCode = QStringLiteral("cancelled");
            res.denialReason = QStringLiteral("Операция отменена во время проверки входных путей.");
            return res;
        }
        if (boundary.blockNetworkPaths && isNetworkOrUncPath(entry.rawPath)) {
            res.allowed = false;
            res.denialCode = QStringLiteral("network_path_forbidden");
            res.offendingField = entry.fieldPath;
            res.offendingPath = entry.rawPath;
            res.denialReason = QStringLiteral(
                "Доступ к сетевому или UNC-пути «%1» (поле «%2») запрещён в локальном режиме.")
                .arg(entry.rawPath, entry.fieldPath);
            return res;
        }

        QString candidate = entry.rawPath;
        if (!QFileInfo(candidate).isAbsolute() && explicitCanonReadRoots.size() == 1) {
            candidate = QDir(explicitCanonReadRoots.first()).filePath(candidate);
        }
        QString canonErr;
        const QString canon = resolveCanonicalPath(candidate, false, &canonErr);
        if (!canon.isEmpty()) {
            resolvedReadCanonPaths.append(canon);
        }

        if (boundary.enforceBoundaries) {
            const bool written = entry.fieldPath == QLatin1String("db_path") ||
                (entry.fieldPath == QLatin1String("project_root") && toolName == QLatin1String("save_project_twin")) ||
                (entry.fieldPath == QLatin1String("file_path") &&
                 (toolName == QLatin1String("apply_twin_patch") || toolName == QLatin1String("route_3d_connections")));
            if (canon.isEmpty() || canonReadRoots.isEmpty() || !isCanonicalPathInsideRoots(canon, canonReadRoots) ||
                (written && !isCanonicalPathInsideRoots(canon, canonWriteRoots))) {
                res.allowed = false;
                res.denialCode = QStringLiteral("read_path_outside_boundary");
                res.offendingField = entry.fieldPath;
                res.offendingPath = entry.rawPath;
                res.denialReason = QStringLiteral(
                    "Входной путь «%1» (поле «%2») выходит за пределы разрешённых источников чтения.")
                    .arg(entry.rawPath, entry.fieldPath);
                return res;
            }
        }

        const bool isDirPolicyField =
            entry.fieldPath == QLatin1String("input_dir") ||
            entry.fieldPath.startsWith(QLatin1String("style_search_paths")) ||
            (toolName == QLatin1String("publish_dwg_album") && entry.fieldPath == QLatin1String("folder_path"));
        if (isDirPolicyField && !canon.isEmpty() && QFileInfo(canon).isDir()) {
            const bool recurse = (entry.fieldPath == QLatin1String("input_dir") ||
                                  entry.fieldPath == QLatin1String("folder_path"))
                ? normalizedArgs.value(QStringLiteral("recursive")).toBool(false)
                : false;
            const QDir baseDir(canon);
            QDirIterator it(canon,
                            QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System,
                            recurse ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
            int visited = 0;
            constexpr int kMaxNestedEntries = 50000;
            while (it.hasNext() && visited < kMaxNestedEntries) {
                if (AiToolCancellation::isCancelled()) {
                    res.allowed = false;
                    res.cancelled = true;
                    res.denialCode = QStringLiteral("cancelled");
                    res.denialReason = QStringLiteral("Операция отменена во время проверки вложенных путей.");
                    return res;
                }
                const QString nestedPath = it.next();
                ++visited;
                const QString relNested = baseDir.relativeFilePath(nestedPath);
                if (boundary.blockNetworkPaths && isNetworkOrUncPath(nestedPath)) {
                    res.allowed = false;
                    res.denialCode = QStringLiteral("network_path_forbidden");
                    res.offendingField = entry.fieldPath + QLatin1Char('/') + relNested;
                    res.offendingPath = nestedPath;
                    res.denialReason = QStringLiteral(
                        "Вложенный путь «%1» (поле «%2») является сетевым или UNC-путём.")
                        .arg(nestedPath, res.offendingField);
                    return res;
                }
                const QString nestedCanon = resolveCanonicalPath(nestedPath, false);
                if (boundary.enforceBoundaries &&
                    (nestedCanon.isEmpty() || canonReadRoots.isEmpty() || !isCanonicalPathInsideRoots(nestedCanon, canonReadRoots))) {
                    res.allowed = false;
                    res.denialCode = QStringLiteral("read_path_outside_boundary");
                    res.offendingField = entry.fieldPath + QLatin1Char('/') + relNested;
                    res.offendingPath = nestedPath;
                    res.denialReason = QStringLiteral(
                        "Вложенный путь «%1» (поле «%2») выходит за пределы разрешённых источников чтения.")
                        .arg(nestedPath, res.offendingField);
                    return res;
                }
            }
            if (boundary.enforceBoundaries && it.hasNext()) {
                res.allowed = false;
                res.denialCode = QStringLiteral("folder_too_large_to_check");
                res.offendingField = entry.fieldPath;
                res.offendingPath = entry.rawPath;
                res.denialReason = QStringLiteral(
                    "В папке «%1» больше %2 объектов, проверить все ссылки нельзя. Укажите папку меньше или список файлов.")
                    .arg(entry.rawPath).arg(kMaxNestedEntries);
                return res;
            }
        }
    }

    const QString relativeWriteBase = !boundary.workspaceOutputRoot.trimmed().isEmpty()
        ? boundary.workspaceOutputRoot.trimmed()
        : (!boundary.allowedWriteRoots.isEmpty() ? boundary.allowedWriteRoots.first() : QString());

    for (const AiFileBoundaryPathEntry &entry : res.checkedWrites) {
        if (AiToolCancellation::isCancelled()) {
            res.allowed = false;
            res.cancelled = true;
            res.denialCode = QStringLiteral("cancelled");
            res.denialReason = QStringLiteral("Операция отменена во время проверки выходных путей.");
            return res;
        }
        if (boundary.blockNetworkPaths && isNetworkOrUncPath(entry.rawPath)) {
            res.allowed = false;
            res.denialCode = QStringLiteral("network_path_forbidden");
            res.offendingField = entry.fieldPath;
            res.offendingPath = entry.rawPath;
            res.denialReason = QStringLiteral(
                "Запись по сетевому или UNC-пути «%1» (поле «%2») запрещена в локальном режиме.")
                .arg(entry.rawPath, entry.fieldPath);
            return res;
        }

        QString candidate = entry.rawPath;
        if (!QFileInfo(candidate).isAbsolute() && !relativeWriteBase.isEmpty()) {
            candidate = QDir(relativeWriteBase).filePath(candidate);
        }
        QString canonErr;
        const QString canon = resolveCanonicalPath(candidate, false, &canonErr);

#ifdef Q_OS_WIN
        if (isMisleadingWindowsPath(entry.rawPath)) {
            res.allowed = false;
            res.denialCode = QStringLiteral("misleading_path_forbidden");
            res.offendingField = entry.fieldPath;
            res.offendingPath = entry.rawPath;
            res.denialReason = QStringLiteral(
                "Имя «%1» (поле «%2») Windows понимает иначе, чем оно написано: поток файла, устройство, "
                "точка или пробел в конце. Укажите обычное имя.").arg(entry.rawPath, entry.fieldPath);
            return res;
        }
#endif

        if (boundary.enforceBoundaries) {
            if (canon.isEmpty() || canonWriteRoots.isEmpty() || !isCanonicalPathInsideRoots(canon, canonWriteRoots)) {
                res.allowed = false;
                res.denialCode = QStringLiteral("write_path_outside_boundary");
                res.offendingField = entry.fieldPath;
                res.offendingPath = entry.rawPath;
                res.denialReason = QStringLiteral(
                    "Выходной путь «%1» (поле «%2») выходит за пределы разрешённой рабочей папки вывода.")
                    .arg(entry.rawPath, entry.fieldPath);
                return res;
            }
            if (!boundary.allowTransactionalInPlaceUpdate) {
                for (const QString &readCanon : resolvedReadCanonPaths) {
                    if (QString::compare(canon, readCanon, Qt::CaseInsensitive) == 0) {
                        res.allowed = false;
                        res.denialCode = QStringLiteral("overwrite_source_forbidden");
                        res.offendingField = entry.fieldPath;
                        res.offendingPath = entry.rawPath;
                        res.denialReason = QStringLiteral(
                            "Перезапись входного файла «%1» через поле «%2» запрещена.")
                            .arg(entry.rawPath, entry.fieldPath);
                        return res;
                    }
                }
            }
            if (!boundary.allowOverwriteExisting && !boundary.allowTransactionalInPlaceUpdate) {
                const QFileInfo fi(canon);
                if (fi.exists() || fi.isSymLink()) {
                    res.allowed = false;
                    res.denialCode = QStringLiteral("output_exists_forbidden");
                    res.offendingField = entry.fieldPath;
                    res.offendingPath = entry.rawPath;
                    res.denialReason = QStringLiteral(
                        "Целевой файл «%1» (поле «%2») уже существует и перезапись запрещена.")
                        .arg(entry.rawPath, entry.fieldPath);
                    return res;
                }
            }
        }
    }

    return res;
}

QString AiFileBoundaryPolicy::inputFileError(const QString &path)
{
    const QFileInfo fi(path);
    if (!fi.exists()) return QString();
    if (fi.isDir()) return QStringLiteral("«%1» — это папка, а нужен файл.").arg(path);

    // Megabytes. These kinds are read into memory whole; point clouds are read in parts and have no limit here.
    static const QHash<QString, int> limits = [] {
        QHash<QString, int> h;
        for (const char *e : {"txt", "csv", "tsv", "json", "xml", "md", "log", "ini", "cfg", "lsp", "scr", "sql", "html", "htm", "yaml",
                              "yml", "rtf", "doc", "xls", "bcf", "svg"}) h.insert(QLatin1String(e), 256);
        for (const char *e : {"docx", "docm", "dotx", "xlsx", "xlsm", "xltx", "ifc", "step", "stp", "iges", "igs", "dwg",
                              "png", "jpg", "jpeg", "bmp", "tif", "tiff", "webp", "gif"}) h.insert(QLatin1String(e), 512);
        for (const char *e : {"dxf", "obj", "stl"}) h.insert(QLatin1String(e), 1024);
        h.insert(QStringLiteral("pdf"), 2048);
        return h;
    }();
    const int limit = limits.value(fi.suffix().toLower());
    const qint64 megabytes = fi.size() / (1024 * 1024);
    if (limit > 0 && megabytes >= limit) {
        return QStringLiteral("Файл «%1» слишком большой: %2 МБ при пределе %3 МБ для .%4. Он не прочитан. Разделите файл на части или удалите из него лишнее.")
            .arg(fi.fileName()).arg(megabytes).arg(limit).arg(fi.suffix().toLower());
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return QStringLiteral("Файл «%1» не открывается для чтения: нет прав или он занят другой программой (%2).").arg(fi.fileName(), f.errorString());
    }
    f.close();
    if (fi.suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0) return AiPdfPreflight::check(path).fatal;
    return QString();
}

void AiFileBoundaryPolicy::injectBoundaryContextArgs(QJsonObject &effectiveArgs,
                                                     const AiFileBoundaryContext &boundary,
                                                     const QStringList &extraAllowedReadRoots)
{
    if (!boundary.enforceBoundaries && !boundary.blockNetworkPaths) {
        return;
    }

    if (boundary.blockNetworkPaths) {
        effectiveArgs.insert(QStringLiteral("_block_network_paths"), true);
    }
    if (!boundary.workspaceOutputRoot.trimmed().isEmpty()) {
        const QString wsCanon = resolveCanonicalPath(boundary.workspaceOutputRoot, false);
        effectiveArgs.insert(QStringLiteral("_workspace_output_root"),
                             wsCanon.isEmpty() ? boundary.workspaceOutputRoot.trimmed() : wsCanon);
    }
    if (boundary.allowOverwriteExisting) {
        effectiveArgs.insert(QStringLiteral("_allow_overwrite_existing"), true);
    }
    if (boundary.allowTransactionalInPlaceUpdate) {
        effectiveArgs.insert(QStringLiteral("_allow_transactional_in_place"), true);
    }
    if (boundary.enforceBoundaries) {
        QStringList rRoots = boundary.allowedReadRoots + extraAllowedReadRoots;
        if (!boundary.workspaceOutputRoot.trimmed().isEmpty() && boundary.allowTempReads) {
            rRoots.append(boundary.workspaceOutputRoot);
        }
        const QString tempRoot = !boundary.tempWorkingRoot.trimmed().isEmpty()
            ? boundary.tempWorkingRoot.trimmed()
            : (QDir::tempPath() + QStringLiteral("/vproject_ai"));
        if (boundary.allowTempReads && !tempRoot.isEmpty()) {
            rRoots.append(tempRoot);
        }
        effectiveArgs.insert(QStringLiteral("_allowed_read_roots"),
                             QJsonArray::fromStringList(canonicalizeRoots(rRoots)));

        QStringList wRoots = boundary.allowedWriteRoots;
        if (!boundary.workspaceOutputRoot.trimmed().isEmpty()) {
            wRoots.append(boundary.workspaceOutputRoot);
        }
        if (boundary.allowTempWrites && !tempRoot.isEmpty()) {
            wRoots.append(tempRoot);
        }
        effectiveArgs.insert(QStringLiteral("_allowed_write_roots"),
                             QJsonArray::fromStringList(canonicalizeRoots(wRoots)));
    }
}

QString AiFileBoundaryPolicy::resolveDefaultOutputDir(const QJsonObject &args,
                                                      const QString &fallbackTempDir)
{
    QString base = args.value(QStringLiteral("_workspace_output_root")).toString().trimmed();
    if (base.isEmpty()) {
        base = fallbackTempDir;
    } else {
        QDir().mkpath(base);
    }
    if (!base.isEmpty() && !base.endsWith(QLatin1Char('/')) && !base.endsWith(QLatin1Char('\\'))) {
        base.append(QLatin1Char('/'));
    }
    return base;
}

bool AiFileBoundaryPolicy::atomicReplaceFile(const QString &srcStaging,
                                             const QString &dstFinal,
                                             bool allowOverwriteExisting,
                                             QString *errOut,
                                             bool *alreadyExistsOut)
{
    bool localAlreadyExists = false;
    QString localErr;
    const QFileInfo dstInfo(dstFinal);
    if (!dstInfo.dir().exists()) {
        QDir().mkpath(dstInfo.absolutePath());
    }
    const bool ok = atomicMoveFile(srcStaging, dstFinal, allowOverwriteExisting, localAlreadyExists, localErr);
    if (alreadyExistsOut) *alreadyExistsOut = localAlreadyExists;
    if (errOut && !ok) *errOut = localErr;
    return ok;
}

bool AiFileBoundaryPolicy::commitChecked(QSaveFile &file)
{
    if (!file.flush() || file.error() != QFileDevice::NoError) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

bool AiFileBoundaryPolicy::writeFileAtomic(const QString &path, const QByteArray &bytes, QString *errOut)
{
    QSaveFile f(path);
    if (f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && commitChecked(f)) return true;
    if (errOut) *errOut = QStringLiteral("Не удалось записать '%1': %2").arg(path, f.errorString());
    return false;
}

QString AiFileBoundaryPolicy::createBackupCopy(const QString &existingPath,
                                               const QString &backupDir,
                                               QString *errOut)
{
    const QFileInfo fi(existingPath);
    if (!fi.exists() || !fi.isFile()) {
        if (errOut) *errOut = QStringLiteral("Исходный файл для резервной копии не найден: %1").arg(existingPath);
        return {};
    }
    const QString baseDir = backupDir.trimmed().isEmpty()
        ? (QDir::tempPath() + QStringLiteral("/aicore_backups"))
        : backupDir.trimmed();
    if (!QDir().mkpath(baseDir)) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог резервных копий: %1").arg(baseDir);
        return {};
    }
    const QString ext = fi.suffix().isEmpty() ? QStringLiteral("bak") : fi.suffix();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(12);
    const QString bkPath = QDir(baseDir).filePath(QStringLiteral("%1_%2.%3").arg(fi.completeBaseName(), uid, ext));
    if (!QFile::copy(fi.absoluteFilePath(), bkPath)) {
        if (errOut) *errOut = QStringLiteral("Не удалось скопировать файл в резервную копию: %1").arg(bkPath);
        return {};
    }
    return QDir::toNativeSeparators(bkPath);
}

QString AiFileBoundaryPolicy::keepDamagedCopy(const QString &path)
{
    QFile src(path);
    if (!src.exists() || src.size() == 0) return {};
    const QFileInfo fi(path);
    const QFileInfoList earlier = fi.dir().entryInfoList({fi.fileName() + QStringLiteral(".damaged-*")}, QDir::Files);
    if (!src.open(QIODevice::ReadOnly)) return {};
    const QByteArray bytes = src.readAll();
    src.close();
    for (const QFileInfo &e : earlier) { // the same damaged file is read many times before the next save
        QFile old(e.filePath());
        if (e.size() == bytes.size() && old.open(QIODevice::ReadOnly) && old.readAll() == bytes) return e.filePath();
    }
    const QString base = path + QStringLiteral(".damaged-") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString copy = base;
    for (int i = 2; QFile::exists(copy); ++i) copy = base + QLatin1Char('-') + QString::number(i);
    return src.copy(copy) ? copy : QString();
}

bool AiFileBoundaryPolicy::readStateJson(const QString &path, QJsonDocument &out, QString *errOut, bool *keepOriginalOut)
{
    out = QJsonDocument();
    if (keepOriginalOut) *keepOriginalOut = false;
    QFile f(path);
    if (!f.exists() || f.size() == 0) return true;
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Файл программы «%1» сейчас не читается: %2. Возможно, он занят другой программой; сам файл не изменён.").arg(path, f.errorString());
        if (keepOriginalOut) *keepOriginalOut = true;
        return false;
    }
    QJsonParseError pe;
    out = QJsonDocument::fromJson(f.readAll(), &pe);
    f.close();
    if (pe.error == QJsonParseError::NoError) return true;
    const QString copy = keepDamagedCopy(path);
    if (keepOriginalOut) *keepOriginalOut = copy.isEmpty();
    if (errOut) {
        *errOut = QStringLiteral("Файл программы «%1» повреждён (JSON, позиция %2) и не прочитан. %3")
                      .arg(path).arg(pe.offset)
                      .arg(copy.isEmpty() ? QStringLiteral("Копию сохранить не удалось.") : QStringLiteral("Копия сохранена: «%1».").arg(copy));
    }
    return false;
}
