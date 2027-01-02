#include "AiWorkspaceOverlay.h"
#include "AiAgentService.h"
#include "AiFileBoundaryPolicy.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>

namespace {

QString defaultOverlaySandboxDir()
{
    return QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_overlay_") +
                                           QUuid::createUuid().toString(QUuid::Id128).left(12));
}

bool matchesExtensionFilter(const QString &filePath, const QStringList &extensions)
{
    if (extensions.isEmpty()) return true;
    const QString ext = QFileInfo(filePath).suffix().toLower();
    for (const QString &raw : extensions) {
        QString e = raw.trimmed().toLower();
        if (e.startsWith(QLatin1Char('.'))) e.remove(0, 1);
        if (e == ext) return true;
    }
    return false;
}

bool isInPlaceCapableEditTool(const QString &toolName)
{
    static const QSet<QString> kTools = {
        QStringLiteral("modify_dwg_geometry"),
        QStringLiteral("edit_dwg_attributes"),
        QStringLiteral("replace_dwg_text"),
        QStringLiteral("fix_dwg_layers"),
        QStringLiteral("audit_purge_dwg"),
        QStringLiteral("edit_word_document"),
        QStringLiteral("edit_excel_document"),
        QStringLiteral("write_workspace_file"),
        QStringLiteral("save_project_twin"),
        QStringLiteral("apply_twin_patch"),
        QStringLiteral("route_3d_connections"),
        QStringLiteral("manage_dwg_layer_state"),
        QStringLiteral("manage_dwg_tables")
    };
    return kTools.contains(toolName);
}

QString preferredOutputFieldForTool(const QString &toolName, const QJsonObject &args)
{
    if (toolName == QLatin1String("publish_dwg_album")) {
        const QString mode = args.value(QStringLiteral("output_mode")).toString().trimmed().toLower();
        if (args.contains(QStringLiteral("output_pdf")) || mode != QLatin1String("per_layout")) {
            return QStringLiteral("output_pdf");
        }
        return QStringLiteral("output_dir");
    }
    if (toolName == QLatin1String("package_dwg_etransmit")) {
        return QStringLiteral("output_zip_path");
    }
    if (toolName == QLatin1String("extract_dwg_data")) {
        if (args.contains(QStringLiteral("output_csv_path"))) return QStringLiteral("output_csv_path");
        if (args.contains(QStringLiteral("output_json_path"))) return QStringLiteral("output_json_path");
        return QString();
    }
    if (toolName == QLatin1String("write_workspace_file")) {
        return args.contains(QStringLiteral("output_path")) ? QStringLiteral("output_path") : QStringLiteral("file_path");
    }
    return QStringLiteral("output_path");
}

QStringList knownWriteFields()
{
    return {
        QStringLiteral("output_path"),
        QStringLiteral("output_pdf"),
        QStringLiteral("output_svg"),
        QStringLiteral("output_dwg"),
        QStringLiteral("output_xlsx"),
        QStringLiteral("output_docx"),
        QStringLiteral("output_annotated_dwg"),
        QStringLiteral("annotate_output_path"),
        QStringLiteral("output_revcloud_path"),
        QStringLiteral("output_spec_dwg"),
        QStringLiteral("output_merged_dwg"),
        QStringLiteral("export_report_xlsx"),
        QStringLiteral("export_report_docx"),
        QStringLiteral("report_xlsx_path"),
        QStringLiteral("report_docx_path"),
        QStringLiteral("output_zip_path"),
        QStringLiteral("output_csv_path"),
        QStringLiteral("output_json_path"),
        QStringLiteral("output_bcf_path"),
        QStringLiteral("output_xlsx_path"),
        QStringLiteral("export_dxf_path"),
        QStringLiteral("output_diff_pdf"),
        QStringLiteral("target_path"),
        QStringLiteral("output_dir")
    };
}

QStringList knownReadFields()
{
    return {
        QStringLiteral("file_path"),
        QStringLiteral("twin_path"),
        QStringLiteral("input_path"),
        QStringLiteral("file_path_old"),
        QStringLiteral("file_path_new"),
        QStringLiteral("compare_with_path"),
        QStringLiteral("file_path_a"),
        QStringLiteral("file_path_b"),
        QStringLiteral("overrides_path"),
        QStringLiteral("file_old"),
        QStringLiteral("file_new"),
        QStringLiteral("template_path"),
        QStringLiteral("base_file_path"),
        QStringLiteral("library_path"),
        QStringLiteral("organization_logo_path"),
        QStringLiteral("las_path"),
        QStringLiteral("dwg_path"),
        QStringLiteral("plot_style_path"),
        QStringLiteral("lin_file_path"),
        QStringLiteral("lin_path")
    };
}

} // namespace

QString AiWorkspaceOverlay::computeFileSha256Hex(const QString &filePath, qint64 *sizeOut)
{
    QFile f(filePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        if (sizeOut) *sizeOut = 0;
        return {};
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    qint64 total = 0;
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(65536);
        if (chunk.isEmpty() && f.error() != QFile::NoError) {
            if (sizeOut) *sizeOut = 0;
            return {};
        }
        total += chunk.size();
        h.addData(chunk);
    }
    if (sizeOut) *sizeOut = total;
    return QString::fromLatin1(h.result().toHex());
}

QString AiWorkspaceOverlay::normalizeKey(const QString &canonicalPath) const
{
    QString clean = QDir::cleanPath(QDir::fromNativeSeparators(canonicalPath.trimmed()));
#ifdef Q_OS_WIN
    return clean.toLower();
#else
    return clean;
#endif
}

QString AiWorkspaceOverlay::backupDirectory() const
{
    const QString base = mSandboxRoot.isEmpty() ? defaultOverlaySandboxDir() : mSandboxRoot;
    return QDir(base).filePath(QStringLiteral(".aicore_backups"));
}

QString AiWorkspaceOverlay::allocateSandboxCandidate(const QString &logicalTargetPath, const QString &opTag) const
{
    const QString base = mSandboxRoot.isEmpty() ? defaultOverlaySandboxDir() : mSandboxRoot;
    QDir().mkpath(base);
    const QFileInfo fi(logicalTargetPath);
    const QString stem = fi.completeBaseName().isEmpty() ? QStringLiteral("draft") : fi.completeBaseName();
    const QString ext = fi.suffix();
    const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
    const QString safeTag = opTag.trimmed().isEmpty() ? QStringLiteral("ov") : opTag.trimmed();
    const QString fileName = ext.isEmpty()
        ? QStringLiteral("%1_%2_%3").arg(stem, safeTag, uid)
        : QStringLiteral("%1_%2_%3.%4").arg(stem, safeTag, uid, ext);
    return QDir::cleanPath(QDir(base).filePath(fileName));
}

void AiWorkspaceOverlay::configure(AiWorkspaceOverlayMode mode,
                                   const QStringList &workspaceRoots,
                                   const QString &sandboxRoot)
{
    mMode = mode;
    mWorkspaceRoots.clear();
    for (const QString &r : workspaceRoots) {
        if (r.trimmed().isEmpty()) continue;
        const QString c = AiFileBoundaryPolicy::resolveCanonicalPath(r, false);
        if (!c.isEmpty() && !mWorkspaceRoots.contains(c)) {
            mWorkspaceRoots.append(c);
        }
    }
    if (!sandboxRoot.trimmed().isEmpty()) {
        const QString sc = AiFileBoundaryPolicy::resolveCanonicalPath(sandboxRoot, false);
        mSandboxRoot = sc.isEmpty() ? QDir::cleanPath(sandboxRoot.trimmed()) : sc;
    } else if (mSandboxRoot.isEmpty()) {
        mSandboxRoot = defaultOverlaySandboxDir();
    }
    if (!mSandboxRoot.isEmpty()) {
        QDir().mkpath(mSandboxRoot);
    }
}

bool AiWorkspaceOverlay::resolveLogicalPathInsideWorkspace(const QString &rawPath,
                                                           QString *canonicalTargetOut,
                                                           QString *errOut) const
{
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Путь к файлу пуст.");
        return false;
    }
    if (AiFileBoundaryPolicy::isNetworkOrUncPath(trimmed)) {
        if (errOut) *errOut = QStringLiteral("Сетевой или UNC-путь запрещён: %1").arg(rawPath);
        return false;
    }
    if (mWorkspaceRoots.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Рабочая папка не задана.");
        return false;
    }
    QString candidate = trimmed;
    if (QFileInfo(candidate).isRelative()) {
        candidate = QDir(mWorkspaceRoots.first()).filePath(candidate);
    }
    QString canonErr;
    const QString canon = AiFileBoundaryPolicy::resolveCanonicalPath(candidate, false, &canonErr);
    if (canon.isEmpty()) {
        if (errOut) *errOut = canonErr.isEmpty() ? QStringLiteral("Не удалось разрешить путь: %1").arg(rawPath) : canonErr;
        return false;
    }
    if (!AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, mWorkspaceRoots)) {
        if (errOut) {
            *errOut = QStringLiteral("Путь «%1» выходит за пределы прикреплённой рабочей папки.").arg(rawPath);
        }
        return false;
    }
    if (canonicalTargetOut) *canonicalTargetOut = canon;
    return true;
}

QString AiWorkspaceOverlay::resolveForRead(const QString &rawPath) const
{
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) return {};

    // First try logical workspace path lookup (covers relative paths and overlay shadows)
    QString logicalCanon;
    if (resolveLogicalPathInsideWorkspace(trimmed, &logicalCanon, nullptr)) {
        const QString key = normalizeKey(logicalCanon);
        if (mMode == AiWorkspaceOverlayMode::PlanStaging) {
            const auto it = mDrafts.constFind(key);
            if (it != mDrafts.constEnd() && !it.value().sandboxDraftPath.isEmpty() &&
                QFileInfo::exists(it.value().sandboxDraftPath)) {
                return QDir::cleanPath(it.value().sandboxDraftPath);
            }
        }
        if (QFileInfo::exists(logicalCanon)) {
            return logicalCanon;
        }
        return logicalCanon;
    }

    // Also allow direct lookup if caller passed a canonical path already inside sandboxRoot
    if (!mSandboxRoot.isEmpty() && QFileInfo(trimmed).isAbsolute()) {
        const QString canon = AiFileBoundaryPolicy::resolveCanonicalPath(trimmed, false);
        if (!canon.isEmpty() && AiFileBoundaryPolicy::isCanonicalPathInsideRoots(canon, {mSandboxRoot})) {
            return canon;
        }
    }
    return trimmed;
}

bool AiWorkspaceOverlay::hasDraft(const QString &logicalPath) const
{
    QString canon;
    if (!resolveLogicalPathInsideWorkspace(logicalPath, &canon, nullptr)) {
        canon = AiFileBoundaryPolicy::resolveCanonicalPath(logicalPath, false);
    }
    const auto it = mDrafts.constFind(normalizeKey(canon));
    return it != mDrafts.constEnd() && QFileInfo::exists(it.value().sandboxDraftPath);
}

AiWorkspaceDraftEntry AiWorkspaceOverlay::draftFor(const QString &logicalPath) const
{
    QString canon;
    if (!resolveLogicalPathInsideWorkspace(logicalPath, &canon, nullptr)) {
        canon = AiFileBoundaryPolicy::resolveCanonicalPath(logicalPath, false);
    }
    return mDrafts.value(normalizeKey(canon));
}

QList<AiWorkspaceDraftEntry> AiWorkspaceOverlay::allDrafts() const
{
    QList<AiWorkspaceDraftEntry> list = mDrafts.values();
    std::sort(list.begin(), list.end(), [](const AiWorkspaceDraftEntry &a, const AiWorkspaceDraftEntry &b) {
        if (a.sequenceOrder != b.sequenceOrder) return a.sequenceOrder < b.sequenceOrder;
        return a.logicalTargetPath < b.logicalTargetPath;
    });
    return list;
}

QList<AiWorkspaceDraftEntry> AiWorkspaceOverlay::consolidatedStagedChanges(bool includeNoOpUnchanged) const
{
    QList<AiWorkspaceDraftEntry> out;
    const QList<AiWorkspaceDraftEntry> sorted = allDrafts();
    for (const AiWorkspaceDraftEntry &e : sorted) {
        if (e.sandboxDraftPath.isEmpty() || !QFileInfo::exists(e.sandboxDraftPath)) {
            continue;
        }
        if (!includeNoOpUnchanged &&
            e.existedOnDiskBefore &&
            !e.originalDiskSha256.isEmpty() &&
            !e.sha256.isEmpty() &&
            e.sha256 == e.originalDiskSha256) {
            continue;
        }
        out.append(e);
    }
    return out;
}

bool AiWorkspaceOverlay::isLocalFileWriteTool(const QString &toolName, const QJsonObject &args) const
{
    return isWriteToolByPolicy(toolName, args);
}

void AiWorkspaceOverlay::registerDraft(const QString &logicalTargetPath,
                                       const QString &sandboxDraftPath,
                                       const QString &sourceToolName)
{
    const QString draftClean = QDir::cleanPath(QFileInfo(sandboxDraftPath).absoluteFilePath());
    if (draftClean.isEmpty() || !QFileInfo::exists(draftClean)) return;

    QString logicalCanon;
    if (!resolveLogicalPathInsideWorkspace(logicalTargetPath, &logicalCanon, nullptr)) {
        logicalCanon = AiFileBoundaryPolicy::resolveCanonicalPath(logicalTargetPath, false);
    }
    if (logicalCanon.isEmpty()) return;

    const QString key = normalizeKey(logicalCanon);
    AiWorkspaceDraftEntry entry = mDrafts.value(key);
    if (entry.revision == 0) {
        entry.logicalTargetPath = logicalCanon;
        entry.initialSourceToolName = sourceToolName;
        entry.sequenceOrder = mNextDraftSeq++;
        entry.existedOnDiskBefore = QFileInfo::exists(logicalCanon) && QFileInfo(logicalCanon).isFile();
        if (entry.existedOnDiskBefore) {
            qint64 origSz = 0;
            entry.originalDiskSha256 = computeFileSha256Hex(logicalCanon, &origSz);
            entry.originalDiskSizeBytes = origSz;
        }
    }
    entry.sandboxDraftPath = draftClean;
    entry.sourceToolName = sourceToolName;
    if (!sourceToolName.trimmed().isEmpty()) {
        entry.toolHistory.append(sourceToolName.trimmed());
    }
    entry.revision += 1;
    qint64 sz = 0;
    entry.sha256 = computeFileSha256Hex(draftClean, &sz);
    entry.sizeBytes = sz;
    mDrafts.insert(key, entry);
}

void AiWorkspaceOverlay::discardTarget(const QString &logicalTargetPath)
{
    QString logicalCanon;
    if (!resolveLogicalPathInsideWorkspace(logicalTargetPath, &logicalCanon, nullptr)) {
        logicalCanon = AiFileBoundaryPolicy::resolveCanonicalPath(logicalTargetPath, false);
    }
    const QString key = normalizeKey(logicalCanon);
    const auto it = mDrafts.constFind(key);
    if (it != mDrafts.constEnd()) {
        const QString draftPath = it.value().sandboxDraftPath;
        if (!draftPath.isEmpty() && !mSandboxRoot.isEmpty() &&
            AiFileBoundaryPolicy::isCanonicalPathInsideRoots(
                AiFileBoundaryPolicy::resolveCanonicalPath(draftPath, false), {mSandboxRoot})) {
            QFile::remove(draftPath);
        }
        mDrafts.remove(key);
    }
}

void AiWorkspaceOverlay::discardAll()
{
    if (!mSandboxRoot.isEmpty()) {
        for (const AiWorkspaceDraftEntry &e : mDrafts) {
            if (!e.sandboxDraftPath.isEmpty() &&
                AiFileBoundaryPolicy::isCanonicalPathInsideRoots(
                    AiFileBoundaryPolicy::resolveCanonicalPath(e.sandboxDraftPath, false), {mSandboxRoot})) {
                QFile::remove(e.sandboxDraftPath);
            }
        }
    }
    mDrafts.clear();
}

QStringList AiWorkspaceOverlay::listVirtualFilesInDir(const QString &dirPath,
                                                      const QStringList &extensions,
                                                      bool recursive) const
{
    QString dirCanon;
    if (!resolveLogicalPathInsideWorkspace(dirPath, &dirCanon, nullptr)) {
        return {};
    }
    const QString dirPrefix = dirCanon.endsWith(QLatin1Char('/')) ? dirCanon : (dirCanon + QLatin1Char('/'));

    QHash<QString, QString> merged; // normalized logical key -> resolved readable path
    if (QFileInfo(dirCanon).isDir()) {
        const auto add = [&](const QFileInfo &fi) {
            const QString fp = QDir::cleanPath(fi.filePath());
            if (matchesExtensionFilter(fp, extensions)) merged.insert(normalizeKey(fp), fp);
            return true;
        };
        if (recursive) {
            AiFileBoundaryPolicy::walkTree(dirCanon, QDir::Files, add);
        } else {
            for (const QFileInfo &fi : QDir(dirCanon).entryInfoList(QDir::Files)) add(fi);
        }
    }

    if (mMode == AiWorkspaceOverlayMode::PlanStaging) {
        for (auto it = mDrafts.constBegin(); it != mDrafts.constEnd(); ++it) {
            const AiWorkspaceDraftEntry &e = it.value();
            if (!QFileInfo::exists(e.sandboxDraftPath)) continue;
            if (!matchesExtensionFilter(e.logicalTargetPath, extensions)) continue;
            const QString lp = QDir::cleanPath(QDir::fromNativeSeparators(e.logicalTargetPath));
#ifdef Q_OS_WIN
            const bool inside = lp.startsWith(dirPrefix, Qt::CaseInsensitive);
#else
            const bool inside = lp.startsWith(dirPrefix, Qt::CaseSensitive);
#endif
            if (!inside) continue;
            if (!recursive) {
                const QString rel = lp.mid(dirPrefix.size());
                if (rel.contains(QLatin1Char('/'))) continue;
            }
            merged.insert(it.key(), e.sandboxDraftPath);
        }
    }

    QStringList out = merged.values();
    out.sort();
    return out;
}

bool AiWorkspaceOverlay::rewriteReadArgs(const QString &toolName, QJsonObject &args) const
{
    bool changed = false;

    for (const QString &rk : knownReadFields()) {
        if (!args.value(rk).isString()) continue;
        const QString raw = args.value(rk).toString().trimmed();
        if (raw.isEmpty()) continue;
        const QString resolved = resolveForRead(raw);
        if (!resolved.isEmpty() && resolved != raw) {
            args.insert(rk, resolved);
            changed = true;
        }
    }

    for (const char *arrKey : {"file_paths", "files", "sources", "drawings", "xrefs", "include_files"}) {
        const QString k = QLatin1String(arrKey);
        if (!args.value(k).isArray()) continue;
        QJsonArray arr = args.value(k).toArray();
        bool arrChanged = false;
        for (int i = 0; i < arr.size(); ++i) {
            const QJsonValue v = arr.at(i);
            if (v.isString()) {
                const QString raw = v.toString().trimmed();
                const QString resolved = resolveForRead(raw);
                if (!resolved.isEmpty() && resolved != raw) {
                    arr[i] = resolved;
                    arrChanged = true;
                }
            } else if (v.isObject()) {
                QJsonObject obj = v.toObject();
                bool objChanged = false;
                for (const char *pk : {"file_path", "path", "input_path", "plot_style_path"}) {
                    const QString pKey = QLatin1String(pk);
                    if (!obj.value(pKey).isString()) continue;
                    const QString raw = obj.value(pKey).toString().trimmed();
                    const QString resolved = resolveForRead(raw);
                    if (!resolved.isEmpty() && resolved != raw) {
                        obj.insert(pKey, resolved);
                        objChanged = true;
                    }
                }
                if (objChanged) {
                    arr[i] = obj;
                    arrChanged = true;
                }
            }
        }
        if (arrChanged) {
            args.insert(k, arr);
            changed = true;
        }
    }

    if (args.value(QStringLiteral("xref_map")).isObject()) {
        QJsonObject xm = args.value(QStringLiteral("xref_map")).toObject();
        bool xmChanged = false;
        for (auto it = xm.begin(); it != xm.end(); ++it) {
            if (!it.value().isString()) continue;
            const QString raw = it.value().toString().trimmed();
            const QString resolved = resolveForRead(raw);
            if (!resolved.isEmpty() && resolved != raw) {
                it.value() = resolved;
                xmChanged = true;
            }
        }
        if (xmChanged) {
            args.insert(QStringLiteral("xref_map"), xm);
            changed = true;
        }
    }

    // Virtualize folder_path/input_dir on publish_dwg_album when overlay drafts exist under that folder
    if (toolName == QLatin1String("publish_dwg_album")) {
        const QString dirField = args.value(QStringLiteral("input_dir")).isString()
            ? QStringLiteral("input_dir")
            : (args.value(QStringLiteral("folder_path")).isString() ? QStringLiteral("folder_path") : QString());
        if (!dirField.isEmpty()) {
            const QString rawDir = args.value(dirField).toString().trimmed();
            QString canonDir;
            if (resolveLogicalPathInsideWorkspace(rawDir, &canonDir, nullptr)) {
                const bool recursive = args.value(QStringLiteral("recursive")).toBool(false);
                if (mMode == AiWorkspaceOverlayMode::PlanStaging) {
                    const QStringList vFiles = listVirtualFilesInDir(
                        canonDir, {QStringLiteral("dwg"), QStringLiteral("dxf")}, recursive);
                    bool hasOverlayInDir = false;
                    const QString dirPrefix = canonDir.endsWith(QLatin1Char('/')) ? canonDir : (canonDir + QLatin1Char('/'));
                    for (auto it = mDrafts.constBegin(); it != mDrafts.constEnd(); ++it) {
                        const QString lp = QDir::cleanPath(QDir::fromNativeSeparators(it.value().logicalTargetPath));
#ifdef Q_OS_WIN
                        if (lp.startsWith(dirPrefix, Qt::CaseInsensitive)) { hasOverlayInDir = true; break; }
#else
                        if (lp.startsWith(dirPrefix, Qt::CaseSensitive)) { hasOverlayInDir = true; break; }
#endif
                    }
                    if (hasOverlayInDir || (!QFileInfo::exists(canonDir) && !vFiles.isEmpty())) {
                        QJsonArray drawings = args.value(QStringLiteral("drawings")).toArray();
                        for (const QString &vf : vFiles) {
                            drawings.append(QJsonObject{{QStringLiteral("file_path"), vf}});
                        }
                        args.insert(QStringLiteral("drawings"), drawings);
                        args.remove(QStringLiteral("input_dir"));
                        args.remove(QStringLiteral("folder_path"));
                        changed = true;
                    }
                } else {
                    args.insert(dirField, canonDir);
                    changed = true;
                }
            }
        }
    }

    return changed;
}

bool AiWorkspaceOverlay::rewriteArgsForExecution(const QString &toolName,
                                                 const QJsonObject &rawArgs,
                                                 bool isWriteTool,
                                                 AiWorkspaceRewritePlan &planOut,
                                                 QString *errOut) const
{
    planOut = AiWorkspaceRewritePlan{};
    planOut.toolName = toolName;
    planOut.isWriteTool = isWriteTool;
    planOut.rewrittenArgs = rawArgs;

    // 1. Rewrite read references first (handles relative paths & PlanStaging draft shadows)
    const QJsonObject preReadArgs = planOut.rewrittenArgs;
    if (rewriteReadArgs(toolName, planOut.rewrittenArgs) && toolName == QLatin1String("publish_dwg_album")) {
        if ((preReadArgs.contains(QStringLiteral("folder_path")) || preReadArgs.contains(QStringLiteral("input_dir"))) &&
            !planOut.rewrittenArgs.contains(QStringLiteral("folder_path")) &&
            !planOut.rewrittenArgs.contains(QStringLiteral("input_dir"))) {
            planOut.virtualizedDirectoryScan = true;
        }
    }

    if (!isWriteTool) {
        return true;
    }

    // 2. For write tools, determine logical output path(s) inside workspaceRoots
    if (mMode == AiWorkspaceOverlayMode::Autonomous) {
        if (toolName == QLatin1String("write_workspace_file")) {
            const QString rawTarget = rawArgs.value(QStringLiteral("output_path")).toString().trimmed().isEmpty()
                ? rawArgs.value(QStringLiteral("file_path")).toString().trimmed()
                : rawArgs.value(QStringLiteral("output_path")).toString().trimmed();
            if (!rawTarget.isEmpty()) {
                QString logicalCanon;
                if (!resolveLogicalPathInsideWorkspace(rawTarget, &logicalCanon, errOut)) {
                    return false;
                }
                planOut.rewrittenArgs.insert(
                    rawArgs.contains(QStringLiteral("output_path")) ? QStringLiteral("output_path") : QStringLiteral("file_path"),
                    logicalCanon);
                planOut.primaryLogicalTarget = logicalCanon;
            }
        }
        // Resolve relative write paths strictly inside workspaceRoots
        for (const QString &wk : knownWriteFields()) {
            if (!planOut.rewrittenArgs.value(wk).isString()) continue;
            const QString raw = planOut.rewrittenArgs.value(wk).toString().trimmed();
            if (raw.isEmpty()) continue;
            QString logicalCanon;
            if (!resolveLogicalPathInsideWorkspace(raw, &logicalCanon, errOut)) {
                return false;
            }
            planOut.rewrittenArgs.insert(wk, logicalCanon);
            if (planOut.primaryLogicalTarget.isEmpty()) {
                planOut.primaryLogicalTarget = logicalCanon;
            }
        }
        // Track pre-write state for rollback of newly created / updated files
        if (planOut.primaryLogicalTarget.isEmpty() && isInPlaceCapableEditTool(toolName)) {
            const QString fp = planOut.rewrittenArgs.value(QStringLiteral("file_path")).toString().trimmed();
            if (!fp.isEmpty()) {
                QString logicalCanon;
                if (resolveLogicalPathInsideWorkspace(fp, &logicalCanon, nullptr)) {
                    planOut.primaryLogicalTarget = logicalCanon;
                }
            }
        }
        if (!planOut.primaryLogicalTarget.isEmpty()) {
            planOut.preWriteTargetExisted = QFileInfo::exists(planOut.primaryLogicalTarget) &&
                                            QFileInfo(planOut.primaryLogicalTarget).isFile();
            if (planOut.preWriteTargetExisted) {
                planOut.preWriteTargetSha256 = computeFileSha256Hex(planOut.primaryLogicalTarget);
            }
        }
        planOut.rewrittenArgs.insert(QStringLiteral("_allow_transactional_in_place"), true);
        return true;
    }

    // 3. PlanStaging: redirect EVERY write target to a unique sandbox candidate path!
    if (toolName == QLatin1String("write_workspace_file")) {
        const QString rawTarget = rawArgs.value(QStringLiteral("output_path")).toString().trimmed().isEmpty()
            ? rawArgs.value(QStringLiteral("file_path")).toString().trimmed()
            : rawArgs.value(QStringLiteral("output_path")).toString().trimmed();
        if (rawTarget.isEmpty()) {
            if (errOut) *errOut = QStringLiteral("Укажите file_path или output_path.");
            return false;
        }
        QString logicalCanon;
        if (!resolveLogicalPathInsideWorkspace(rawTarget, &logicalCanon, errOut)) {
            return false;
        }
        const QString cand = allocateSandboxCandidate(logicalCanon, QStringLiteral("ws"));
        planOut.rewrittenArgs.insert(QStringLiteral("file_path"), cand);
        planOut.rewrittenArgs.remove(QStringLiteral("output_path"));
        planOut.outputFieldToLogicalAndSandbox.insert(QStringLiteral("file_path"), {logicalCanon, cand});
        planOut.primaryLogicalTarget = logicalCanon;
        planOut.primarySandboxCandidate = cand;
        return true;
    }

    bool mappedAny = false;
    for (const QString &wk : knownWriteFields()) {
        if (!rawArgs.value(wk).isString()) continue;
        const QString rawOut = rawArgs.value(wk).toString().trimmed();
        if (rawOut.isEmpty()) continue;
        QString logicalCanon;
        if (!resolveLogicalPathInsideWorkspace(rawOut, &logicalCanon, errOut)) {
            return false;
        }
        const bool isDirExtraction =
            (toolName == QLatin1String("extract_plot_add_file")) &&
            (rawArgs.value(QStringLiteral("extract_all")).toBool(false) ||
             QFileInfo(logicalCanon).isDir() ||
             wk == QLatin1String("output_dir"));
        QString cand;
        if (isDirExtraction) {
            cand = QDir(mSandboxRoot).filePath(
                QStringLiteral("addfiles_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(12)));
            QDir().mkpath(cand);
        } else {
            cand = allocateSandboxCandidate(logicalCanon, wk);
        }
        planOut.rewrittenArgs.insert(wk, cand);
        planOut.outputFieldToLogicalAndSandbox.insert(wk, {logicalCanon, cand});
        if (planOut.primaryLogicalTarget.isEmpty()) {
            planOut.primaryLogicalTarget = logicalCanon;
            planOut.primarySandboxCandidate = cand;
        }
        mappedAny = true;
    }

    if (!mappedAny && isInPlaceCapableEditTool(toolName)) {
        const QString rawSrc = rawArgs.value(QStringLiteral("file_path")).toString().trimmed();
        if (!rawSrc.isEmpty()) {
            QString logicalCanon;
            if (resolveLogicalPathInsideWorkspace(rawSrc, &logicalCanon, nullptr)) {
                const QString cand = allocateSandboxCandidate(logicalCanon, QStringLiteral("edit"));
                const QString outField = preferredOutputFieldForTool(toolName, rawArgs);
                if (!outField.isEmpty()) {
                    planOut.rewrittenArgs.insert(outField, cand);
                    planOut.outputFieldToLogicalAndSandbox.insert(outField, {logicalCanon, cand});
                    planOut.primaryLogicalTarget = logicalCanon;
                    planOut.primarySandboxCandidate = cand;
                    mappedAny = true;
                }
            }
        }
    }

    Q_UNUSED(mappedAny);
    return true;
}

void AiWorkspaceOverlay::finalizeToolResult(const AiWorkspaceRewritePlan &plan, QJsonObject &toolResult)
{
    if (!plan.isWriteTool) return;

    const bool ok = toolResult.value(QStringLiteral("ok")).toBool(false);
    QJsonObject rObj = toolResult.value(QStringLiteral("result")).toObject();
    const bool noEffective = rObj.value(QStringLiteral("no_effective_changes")).toBool(false);

    if (mMode == AiWorkspaceOverlayMode::PlanStaging) {
        for (auto it = plan.outputFieldToLogicalAndSandbox.constBegin();
             it != plan.outputFieldToLogicalAndSandbox.constEnd(); ++it) {
            const QString &logicalTarget = it.value().first;
            const QString &sandboxCand = it.value().second;
            if (ok && !noEffective && QFileInfo::exists(sandboxCand) && QFileInfo(sandboxCand).size() > 0) {
                registerDraft(logicalTarget, sandboxCand, plan.toolName);
                rObj.insert(QStringLiteral("staged_target_path"), QDir::toNativeSeparators(logicalTarget));
                rObj.insert(QStringLiteral("sandbox_draft_path"), QDir::toNativeSeparators(sandboxCand));
                rObj.insert(QStringLiteral("staged_for_review"), true);
                rObj.insert(QStringLiteral("overlay_revision"), draftFor(logicalTarget).revision);
            } else if (QFileInfo::exists(sandboxCand)) {
                QFile::remove(sandboxCand);
            }
        }
        if (toolResult.contains(QStringLiteral("result"))) {
            toolResult.insert(QStringLiteral("result"), rObj);
        }
        return;
    }

    // Autonomous rollback tracking
    if (ok && !noEffective && !plan.primaryLogicalTarget.isEmpty()) {
        const QString bk = rObj.value(QStringLiteral("backup_path")).toString().trimmed();
        const QString newSha = QFileInfo::exists(plan.primaryLogicalTarget)
            ? computeFileSha256Hex(plan.primaryLogicalTarget)
            : QString();
        if (!bk.isEmpty()) {
            AiWorkspaceBackupEntry be;
            be.logicalTargetPath = plan.primaryLogicalTarget;
            be.backupPath = bk;
            be.existedBefore = true;
            be.originalSha256 = plan.preWriteTargetSha256;
            be.updatedSha256 = newSha;
            be.sourceToolName = plan.toolName;
            mBackupHistory.append(be);
        } else if (!plan.preWriteTargetExisted && QFileInfo::exists(plan.primaryLogicalTarget)) {
            AiWorkspaceBackupEntry be;
            be.logicalTargetPath = plan.primaryLogicalTarget;
            be.existedBefore = false;
            be.updatedSha256 = newSha;
            be.sourceToolName = plan.toolName;
            mBackupHistory.append(be);
        }
    }
}

bool AiWorkspaceOverlay::isWriteToolByPolicy(const QString &toolName, const QJsonObject &args) const
{
    if (toolName == QLatin1String("write_workspace_file") ||
        toolName == QLatin1String("save_project_twin") ||
        toolName == QLatin1String("apply_twin_patch") ||
        toolName == QLatin1String("route_3d_connections") ||
        toolName == QLatin1String("build_dwg_drawing") ||
        toolName == QLatin1String("build_dwg_from_twin") ||
        toolName == QLatin1String("project_2d_elevations_and_sections") ||
        toolName == QLatin1String("build_ifc_from_twin") ||
        toolName == QLatin1String("slice_ifc_to_dwg") ||
        toolName == QLatin1String("build_cad_3d") ||
        toolName == QLatin1String("modify_dwg_geometry") ||
        toolName == QLatin1String("edit_dwg_attributes") ||
        toolName == QLatin1String("replace_dwg_text") ||
        toolName == QLatin1String("fix_dwg_layers") ||
        toolName == QLatin1String("audit_purge_dwg") ||
        toolName == QLatin1String("publish_dwg_album") ||
        toolName == QLatin1String("build_gost_docx") ||
        toolName == QLatin1String("edit_word_document") ||
        toolName == QLatin1String("merge_word_documents") ||
        toolName == QLatin1String("generate_iul_docx") ||
        toolName == QLatin1String("build_expertise_response_docx") ||
        toolName == QLatin1String("build_excel_pro") ||
        toolName == QLatin1String("edit_excel_document") ||
        toolName == QLatin1String("merge_excel_specs") ||
        toolName == QLatin1String("merge_pdf_files") ||
        toolName == QLatin1String("convert_to_pdf") ||
        toolName == QLatin1String("package_dwg_etransmit") ||
        toolName == QLatin1String("wblock_export_dwg")) {
        return true;
    }
    if (toolName == QLatin1String("manage_dwg_layer_state") ||
        toolName == QLatin1String("manage_dwg_tables") ||
        toolName == QLatin1String("manage_dwg_plot_style") ||
        toolName == QLatin1String("inspect_cad_pattern")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        return act != QLatin1String("inspect") && act != QLatin1String("list");
    }
    if (toolName == QLatin1String("extract_dwg_data")) {
        return !args.value(QStringLiteral("output_csv_path")).toString().trimmed().isEmpty() ||
               !args.value(QStringLiteral("output_json_path")).toString().trimmed().isEmpty() ||
               !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty();
    }
    if (toolName == QLatin1String("inspect_pdf_booklet")) {
        return !args.value(QStringLiteral("export_dxf_path")).toString().trimmed().isEmpty() ||
               !args.value(QStringLiteral("output_diff_pdf")).toString().trimmed().isEmpty() ||
               !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty();
    }
    if (toolName == QLatin1String("extract_twin_from_dwg")) {
        return !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty();
    }
    if (toolName == QLatin1String("inspect_step_iges")) {
        const QString mode = args.value(QStringLiteral("mode")).toString(QStringLiteral("inspect")).trimmed().toLower();
        return (!mode.isEmpty() && mode != QLatin1String("inspect") && mode != QLatin1String("capabilities")) ||
               !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty();
    }
    if (toolName == QLatin1String("export_plot_file")) {
        return !args.value(QStringLiteral("target_path")).toString().trimmed().isEmpty() ||
               !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty();
    }
    if (toolName == QLatin1String("extract_plot_add_file")) {
        return !args.value(QStringLiteral("output_path")).toString().trimmed().isEmpty() ||
               !args.value(QStringLiteral("output_dir")).toString().trimmed().isEmpty() ||
               !args.value(QStringLiteral("target_path")).toString().trimmed().isEmpty();
    }
    return false;
}

QJsonObject AiWorkspaceOverlay::executeTool(AiAgentService &service,
                                            const QString &toolName,
                                            const QJsonObject &rawArgs,
                                            const AiToolExecutionContext &baseCtx)
{
    const QJsonObject normalized = AiAgentService::normalizeToolArguments(toolName, rawArgs);
    const bool isWrite = isWriteToolByPolicy(toolName, normalized);

    AiWorkspaceRewritePlan plan;
    QString rwErr;
    if (!rewriteArgsForExecution(toolName, normalized, isWrite, plan, &rwErr)) {
        return QJsonObject{
            {QStringLiteral("ok"), false},
            {QStringLiteral("denied"), true},
            {QStringLiteral("denial_code"), QStringLiteral("write_path_outside_boundary")},
            {QStringLiteral("error"), rwErr},
            {QStringLiteral("hint"), QStringLiteral("Файлы можно сохранять только в папку: %1")
                                         .arg(QDir::toNativeSeparators(mWorkspaceRoots.value(0)))}
        };
    }

    AiToolExecutionContext execCtx = baseCtx;
    execCtx.fileBoundary.enforceBoundaries = true;
    execCtx.fileBoundary.blockNetworkPaths = true;
    execCtx.fileBoundary.allowTempReads = true;
    execCtx.fileBoundary.allowTempWrites = true;
    execCtx.fileBoundary.tempWorkingRoot = mSandboxRoot;

    if (mMode == AiWorkspaceOverlayMode::PlanStaging) {
        execCtx.forceNoDbUpload = true;
        execCtx.forceSandboxTempOnly = true;
        execCtx.fileBoundary.allowedReadRoots = mWorkspaceRoots;
        if (!mSandboxRoot.isEmpty()) {
            execCtx.fileBoundary.allowedReadRoots.append(mSandboxRoot);
        }
        execCtx.fileBoundary.allowedWriteRoots = QStringList{mSandboxRoot};
        execCtx.fileBoundary.workspaceOutputRoot = mSandboxRoot;
        execCtx.fileBoundary.allowOverwriteExisting = true;
        execCtx.fileBoundary.allowTransactionalInPlaceUpdate = false;
    } else {
        execCtx.fileBoundary.allowedReadRoots = mWorkspaceRoots;
        execCtx.fileBoundary.allowedWriteRoots = mWorkspaceRoots;
        if (!mWorkspaceRoots.isEmpty()) {
            execCtx.fileBoundary.workspaceOutputRoot = mWorkspaceRoots.first();
        }
        execCtx.fileBoundary.allowOverwriteExisting = false;
        execCtx.fileBoundary.allowTransactionalInPlaceUpdate = true;
    }

    QJsonObject res = service.executeTool(toolName, plan.rewrittenArgs, execCtx);
    finalizeToolResult(plan, res);
    return res;
}

bool AiWorkspaceOverlay::applyTargetToDisk(const QString &logicalTargetPath, QString *errOut)
{
    QString logicalCanon;
    if (!resolveLogicalPathInsideWorkspace(logicalTargetPath, &logicalCanon, errOut)) {
        return false;
    }
    const QString key = normalizeKey(logicalCanon);
    const auto it = mDrafts.constFind(key);
    if (it == mDrafts.constEnd()) {
        if (errOut) *errOut = QStringLiteral("Активный черновик не найден: %1").arg(logicalTargetPath);
        return false;
    }
    const AiWorkspaceDraftEntry entry = it.value();
    if (!QFileInfo::exists(entry.sandboxDraftPath)) {
        if (errOut) *errOut = QStringLiteral("Файл черновика отсутствует: %1").arg(entry.sandboxDraftPath);
        return false;
    }

    const bool existedBefore = QFileInfo::exists(logicalCanon) && QFileInfo(logicalCanon).isFile();
    const QString origSha = existedBefore ? computeFileSha256Hex(logicalCanon) : QString();
    QString bkPath;
    if (existedBefore) {
        bkPath = AiFileBoundaryPolicy::createBackupCopy(logicalCanon, backupDirectory(), errOut);
        if (bkPath.isEmpty()) return false;
    }

    const QFileInfo dstFi(logicalCanon);
    QDir().mkpath(dstFi.absolutePath());
    const QString stageCopy = dstFi.absolutePath() +
        QStringLiteral("/.aicore_apply_%1_%2").arg(QUuid::createUuid().toString(QUuid::Id128).left(10), dstFi.fileName());
    if (!QFile::copy(entry.sandboxDraftPath, stageCopy)) {
        if (errOut) *errOut = QStringLiteral("Не удалось подготовить копию черновика для %1.").arg(logicalCanon);
        return false;
    }
    if (!AiFileBoundaryPolicy::atomicReplaceFile(stageCopy, logicalCanon, true, errOut)) {
        QFile::remove(stageCopy);
        return false;
    }

    AiWorkspaceBackupEntry be;
    be.logicalTargetPath = logicalCanon;
    be.backupPath = bkPath;
    be.existedBefore = existedBefore;
    be.originalSha256 = origSha;
    be.updatedSha256 = computeFileSha256Hex(logicalCanon);
    be.sourceToolName = entry.sourceToolName;
    mBackupHistory.append(be);
    mDrafts.remove(key);
    return true;
}

bool AiWorkspaceOverlay::applyAllToDisk(QString *errOut)
{
    const QList<AiWorkspaceDraftEntry> entries = mDrafts.values();
    for (const AiWorkspaceDraftEntry &e : entries) {
        if (!applyTargetToDisk(e.logicalTargetPath, errOut)) {
            return false;
        }
    }
    return true;
}

bool AiWorkspaceOverlay::rollbackApplied(QString *errOut)
{
    for (int i = mBackupHistory.size() - 1; i >= 0; --i) {
        const AiWorkspaceBackupEntry &be = mBackupHistory.at(i);
        if (!be.existedBefore) {
            if (QFileInfo::exists(be.logicalTargetPath) && !QFile::remove(be.logicalTargetPath)) {
                if (errOut) *errOut = QStringLiteral("Не удалось удалить созданный файл при откате: %1").arg(be.logicalTargetPath);
                return false;
            }
        } else {
            if (be.backupPath.isEmpty() || !QFileInfo::exists(be.backupPath)) {
                if (errOut) *errOut = QStringLiteral("Резервная копия для отката отсутствует: %1").arg(be.backupPath);
                return false;
            }
            if (!AiFileBoundaryPolicy::atomicReplaceFile(be.backupPath, be.logicalTargetPath, true, errOut)) {
                return false;
            }
        }
    }
    mBackupHistory.clear();
    return true;
}
