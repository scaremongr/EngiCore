#include "AiSessionDeliverables.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace {

QString normCleanPath(const QString &p)
{
    const QString t = p.trimmed();
    if (t.isEmpty()) return QString();
    return QDir::cleanPath(t).toLower();
}

bool hasDistinctPlotTargetKey(const QString &tk)
{
    return tk.startsWith(QLatin1String("plot:"), Qt::CaseInsensitive) ||
           tk.startsWith(QLatin1String("album:plot:"), Qt::CaseInsensitive) ||
           tk.startsWith(QLatin1String("boq:plot:"), Qt::CaseInsensitive);
}

QString normParentDir(const QString &p)
{
    const QString clean = normCleanPath(p);
    if (clean.isEmpty()) return QString();
    const QString dir = QDir::cleanPath(QFileInfo(clean).path()).toLower();
    if (dir.isEmpty() || dir == QLatin1String(".")) return QString();
    return dir;
}

QString localKeyParentDir(const QString &normTargetKey)
{
    if (!normTargetKey.startsWith(QLatin1String("local:"), Qt::CaseInsensitive)) {
        return QString();
    }
    return normParentDir(normTargetKey.mid(6));
}

QString normKeyStr(const QString &k)
{
    const QString t = k.trimmed();
    if (t.isEmpty()) return QString();
    if (t.startsWith(QLatin1String("plot:"), Qt::CaseInsensitive) ||
        t.startsWith(QLatin1String("gen:"), Qt::CaseInsensitive) ||
        t.startsWith(QLatin1String("local:"), Qt::CaseInsensitive) ||
        t.startsWith(QLatin1String("album:"), Qt::CaseInsensitive) ||
        t.startsWith(QLatin1String("boq:"), Qt::CaseInsensitive) ||
        t.startsWith(QLatin1String("derived_from:"), Qt::CaseInsensitive)) {
        return t.toLower();
    }
    return QDir::cleanPath(t).toLower();
}

bool slotContainsPath(const AiDeliverableSlot &slot, const QString &normPath)
{
    if (normPath.isEmpty()) return false;
    if (normCleanPath(slot.current.filePath) == normPath) return true;
    for (const auto &rev : slot.history) {
        if (normCleanPath(rev.filePath) == normPath) return true;
    }
    return false;
}

bool slotContainsFileName(const AiDeliverableSlot &slot, const QString &lowerFileName)
{
    if (lowerFileName.isEmpty()) return false;
    if (QFileInfo(slot.current.filePath).fileName().toLower() == lowerFileName) return true;
    for (const auto &rev : slot.history) {
        if (QFileInfo(rev.filePath).fileName().toLower() == lowerFileName) return true;
    }
    return false;
}

bool extractTrailingSeries(const QString &filePath, QString &prefixOut, int &numOut)
{
    const QString base = QFileInfo(filePath.trimmed()).completeBaseName().trimmed().toLower();
    if (base.isEmpty()) return false;
    // Match floor_1, plan-2, sheet 3, ar_01, этаж_2 — exclude explicit version prefixes like _v1/_rev2/_ver3
    static const QRegularExpression reSeries(QStringLiteral(R"(^(.*?)[_\-\s](\d{1,3})$)"));
    const QRegularExpressionMatch m = reSeries.match(base);
    if (!m.hasMatch()) return false;
    const QString pref = m.captured(1).trimmed();
    if (pref.isEmpty()) return false;
    static const QRegularExpression reVerWord(
        QStringLiteral(R"((?:^|[_\-\s])(?:v|ver|version|rev|revision|iter|iteration|step|edit|edited|fix|fixed|draft|temp|tmp|copy|upd|updated|corr|corrected|ред|испр|вер|версия|вар|вариант|черновик|копия)$)"));
    if (reVerWord.match(pref).hasMatch()) return false;
    prefixOut = pref;
    numOut = m.captured(2).toInt();
    return true;
}

bool isPreviewSlot(const AiDeliverableSlot &s)
{
    const QString k = s.kind.trimmed().toLower();
    if (k != QLatin1String("pdf") && k != QLatin1String("png")) return false;
    const QString tool = s.current.sourceTool.trimmed().toLower();
    if (tool == QLatin1String("render_dwg_preview") ||
        tool == QLatin1String("render_dwg_region") ||
        tool == QLatin1String("render_ifc_views") ||
        tool == QLatin1String("convert_to_pdf")) {
        return true;
    }
    const QString fn = QFileInfo(s.current.filePath).fileName().toLower();
    const QString lbl = s.current.label.trimmed().toLower();
    return fn.contains(QLatin1String("preview")) ||
           fn.contains(QStringLiteral("превью")) ||
           lbl.contains(QLatin1String("preview")) ||
           lbl.contains(QStringLiteral("превью"));
}

QString previewGroupKeyForSlot(const AiDeliverableSlot &s)
{
    const QString srcIn = normCleanPath(s.current.sourceInputPath);
    if (!srcIn.isEmpty()) return s.kind.toLower() + QStringLiteral("|src:") + srcIn;
    if (s.lastUpdatedTurn > 0) {
        return s.kind.toLower() + QStringLiteral("|turn:") + QString::number(s.lastUpdatedTurn);
    }
    QString stem = AiSessionDeliverables::normalizeDeliverableStem(s.current.filePath);
    static const QRegularExpression rePreviewTail(
        QStringLiteral(R"([_\-\s]*(?:preview|превью)(?:[_\-\s]*\d+)?$)"));
    stem.remove(rePreviewTail);
    stem = stem.trimmed();
    return s.kind.toLower() + QStringLiteral("|stem:") + stem;
}

} // namespace

void AiSessionDeliverables::clear()
{
    mSlots.clear();
    mNextSlotCounter = 1;
}

QString AiSessionDeliverables::normalizeDeliverableStem(const QString &filePath)
{
    QString base = QFileInfo(filePath.trimmed()).completeBaseName().trimmed().toLower();
    if (base.isEmpty()) return QString();

    static const QRegularExpression reCopyParens(QStringLiteral(R"(\s*\(\d+\)\s*$)"));
    static const QRegularExpression reTimestamp(QStringLiteral(R"([_\-\s]+20\d{6}(?:[_\-]?\d{4,6})?$)"));
    static const QRegularExpression reHexTail(QStringLiteral(R"([_\-][0-9a-f]{6,16}$)"));
    static const QRegularExpression reVerSuffix(
        QStringLiteral(R"((?:[_\-\.\s]+(?:v|ver|version|rev|revision|iter|iteration|step|edit|edited|fix|fixed|final|draft|temp|tmp|new|copy|upd|updated|corr|corrected|out|output|ред|испр|исправленный|вер|версия|вар|вариант|финал|финальный|итог|итоговый|черновик|копия)(?:[_\-\s]?\d+)?)+$)"));
    static const QRegularExpression reTrailingSep(QStringLiteral(R"([_\-\.\s]+$)"));

    for (int pass = 0; pass < 4; ++pass) {
        const QString before = base;
        base.remove(reCopyParens);
        base.remove(reTimestamp);
        base.remove(reHexTail);
        base.remove(reVerSuffix);
        base.remove(reTrailingSep);
        if (base == before || base.isEmpty()) break;
    }
    return base;
}

bool AiSessionDeliverables::areDistinctNumberedSiblings(const QString &pathA, const QString &pathB)
{
    QString prefA, prefB;
    int numA = 0, numB = 0;
    if (!extractTrailingSeries(pathA, prefA, numA)) return false;
    if (!extractTrailingSeries(pathB, prefB, numB)) return false;
    return prefA == prefB && numA != numB;
}

bool AiSessionDeliverables::areIndependentLocalRoots(const QString &pathA,
                                                     const QString &targetKeyA,
                                                     const QString &pathB,
                                                     const QString &targetKeyB)
{
    const QString tkA = normKeyStr(targetKeyA);
    const QString tkB = normKeyStr(targetKeyB);

    const QString localDirA = localKeyParentDir(tkA);
    const QString localDirB = localKeyParentDir(tkB);
    if (!localDirA.isEmpty() && !localDirB.isEmpty()) {
        return localDirA != localDirB;
    }

    const QString dirA = !localDirA.isEmpty() ? localDirA : normParentDir(pathA);
    const QString dirB = !localDirB.isEmpty() ? localDirB : normParentDir(pathB);
    if (!dirA.isEmpty() && !dirB.isEmpty()) {
        return dirA != dirB;
    }
    return false;
}

bool AiSessionDeliverables::areDistinctSpecificTargets(const QString &targetKeyA, const QString &targetKeyB)
{
    const QString a = normKeyStr(targetKeyA);
    const QString b = normKeyStr(targetKeyB);
    if (a.isEmpty() || b.isEmpty() || a == b) return false;
    if (a.startsWith(QLatin1String("plot:")) && b.startsWith(QLatin1String("plot:"))) return true;
    if (a.startsWith(QLatin1String("album:")) && b.startsWith(QLatin1String("album:")) &&
        a != QLatin1String("album:default") && b != QLatin1String("album:default")) {
        return true;
    }
    if (a.startsWith(QLatin1String("boq:")) && b.startsWith(QLatin1String("boq:")) &&
        a != QLatin1String("boq:default") && b != QLatin1String("boq:default")) {
        return true;
    }
    return false;
}

QString AiSessionDeliverables::allocateNextSlotId()
{
    QString candidate;
    do {
        candidate = QStringLiteral("doc_%1").arg(mNextSlotCounter++);
    } while (findSlotById(candidate) != nullptr);
    return candidate;
}

const AiDeliverableSlot *AiSessionDeliverables::findSlotById(const QString &slotId) const
{
    const QString id = slotId.trimmed();
    if (id.isEmpty()) return nullptr;
    for (const auto &s : mSlots) {
        if (s.slotId.compare(id, Qt::CaseInsensitive) == 0) return &s;
    }
    return nullptr;
}

QString AiSessionDeliverables::findSlotIdByFilePath(const QString &filePath) const
{
    const QString np = normCleanPath(filePath);
    if (np.isEmpty()) return QString();
    for (int i = mSlots.size() - 1; i >= 0; --i) {
        if (slotContainsPath(mSlots.at(i), np)) return mSlots.at(i).slotId;
    }
    return QString();
}

QString AiSessionDeliverables::findTargetKeyByFilePath(const QString &filePath) const
{
    const QString np = normCleanPath(filePath);
    if (np.isEmpty()) return QString();
    for (int i = mSlots.size() - 1; i >= 0; --i) {
        if (slotContainsPath(mSlots.at(i), np)) {
            return !mSlots.at(i).targetKey.isEmpty() ? mSlots.at(i).targetKey : mSlots.at(i).slotId;
        }
    }
    return QString();
}

QString AiSessionDeliverables::detectReferencedSlotFile(const QString &scriptOrCommandText) const
{
    if (scriptOrCommandText.trimmed().isEmpty() || mSlots.isEmpty()) return QString();
    const QString normalizedText = QString(scriptOrCommandText).replace(QLatin1Char('\\'), QLatin1Char('/')).toLower();
    // Search newest slots first: exact path match has priority, then exact filename match
    for (int i = mSlots.size() - 1; i >= 0; --i) {
        const QString p = QDir::cleanPath(mSlots.at(i).current.filePath).toLower();
        if (!p.isEmpty() && normalizedText.contains(p)) {
            return mSlots.at(i).current.filePath;
        }
    }
    for (int i = mSlots.size() - 1; i >= 0; --i) {
        const QString fn = QFileInfo(mSlots.at(i).current.filePath).fileName().toLower();
        if (fn.size() >= 5 && normalizedText.contains(fn)) {
            return mSlots.at(i).current.filePath;
        }
    }
    return QString();
}

QString AiSessionDeliverables::resolveDerivedTargetKey(const AiDeliverablePublishInput &in,
                                                       const QString &normKind) const
{
    if (!in.targetKey.trimmed().isEmpty()) {
        return normKeyStr(in.targetKey);
    }
    // If explicitSlotId points to a slot of a DIFFERENT kind (e.g. user exported PDF from doc_1 docx),
    // bind this new kind via a stable companion targetKey "derived_from:doc_1" so subsequent PDF exports
    // of doc_1 update this PDF slot instead of duplicating!
    if (!in.explicitSlotId.trimmed().isEmpty()) {
        if (const auto *ref = findSlotById(in.explicitSlotId)) {
            if (!ref->kind.isEmpty() && !normKind.isEmpty() && ref->kind != normKind) {
                return QStringLiteral("derived_from:%1").arg(ref->slotId.toLower());
            }
        }
    }
    // Same when sourceInputPath belongs to an existing slot of a DIFFERENT kind (e.g. convert_word_to_pdf)
    const QString srcNorm = normCleanPath(in.sourceInputPath);
    if (!srcNorm.isEmpty()) {
        for (int i = mSlots.size() - 1; i >= 0; --i) {
            const auto &s = mSlots.at(i);
            if (slotContainsPath(s, srcNorm) && !s.kind.isEmpty() && !normKind.isEmpty() && s.kind != normKind) {
                return QStringLiteral("derived_from:%1").arg(s.slotId.toLower());
            }
        }
    }
    return QString();
}

int AiSessionDeliverables::findMatchingSlotIndex(const AiDeliverablePublishInput &in,
                                                 const QString &normPath,
                                                 const QString &normKind,
                                                 const QString &effectiveTargetKey) const
{
    auto kindCompatible = [&](const AiDeliverableSlot &s) {
        return s.kind.isEmpty() || normKind.isEmpty() || s.kind == normKind;
    };

    // 1. Explicit deliverable_slot_id (highest priority — deterministic agent/tool intent!)
    const QString expId = in.explicitSlotId.trimmed();
    if (!expId.isEmpty()) {
        for (int i = mSlots.size() - 1; i >= 0; --i) {
            if (mSlots.at(i).slotId.compare(expId, Qt::CaseInsensitive) == 0 && kindCompatible(mSlots.at(i))) {
                return i;
            }
        }
    }

    // 2. Explicit replaces_file (matches path OR filename of current or historical revision)
    const QString repRaw = in.explicitReplacesFile.trimmed();
    if (!repRaw.isEmpty()) {
        const QString repPath = normCleanPath(repRaw);
        const QString repName = QFileInfo(repRaw).fileName().toLower();
        for (int i = mSlots.size() - 1; i >= 0; --i) {
            if (!kindCompatible(mSlots.at(i))) continue;
            if (slotContainsPath(mSlots.at(i), repPath) || slotContainsFileName(mSlots.at(i), repName)) {
                return i;
            }
        }
    }

    // 3. Exact file path match (in-place overwrite of current or previously tracked path)
    if (!normPath.isEmpty()) {
        for (int i = mSlots.size() - 1; i >= 0; --i) {
            if (kindCompatible(mSlots.at(i)) && slotContainsPath(mSlots.at(i), normPath)) {
                return i;
            }
        }
    }

    // 4. Direct source lineage (sourceInputPath matches any revision or targetKey of a same-kind slot)
    const QString srcNorm = normCleanPath(in.sourceInputPath);
    if (!srcNorm.isEmpty()) {
        for (int i = mSlots.size() - 1; i >= 0; --i) {
            const auto &s = mSlots.at(i);
            if (!kindCompatible(s)) continue;
            if (slotContainsPath(s, srcNorm) || (!s.targetKey.isEmpty() && normKeyStr(s.targetKey) == srcNorm)) {
                return i;
            }
        }
    }

    // 5. Canonical targetKey or extraSupersedeKeys match
    QSet<QString> candidateKeys;
    if (!effectiveTargetKey.isEmpty()) candidateKeys.insert(effectiveTargetKey);
    for (const QString &ek : in.extraSupersedeKeys) {
        const QString nk = normKeyStr(ek);
        if (!nk.isEmpty()) candidateKeys.insert(nk);
    }
    if (!candidateKeys.isEmpty()) {
        for (int i = mSlots.size() - 1; i >= 0; --i) {
            const auto &s = mSlots.at(i);
            if (!kindCompatible(s)) continue;
            const QString sTk = normKeyStr(s.targetKey);
            if (!sTk.isEmpty() && candidateKeys.contains(sTk)) {
                // Generic tool-level gen: keys must not merge independent local directories
                // or distinct numbered sibling sheets (e.g. floor_1 vs floor_2).
                if (sTk.startsWith(QLatin1String("gen:")) &&
                    (areIndependentLocalRoots(s.current.filePath, sTk, in.filePath, effectiveTargetKey) ||
                     areDistinctNumberedSiblings(s.current.filePath, in.filePath))) {
                    continue;
                }
                return i;
            }
            if (!s.current.filePath.isEmpty() && candidateKeys.contains(normCleanPath(s.current.filePath))) {
                return i;
            }
            if (sTk.startsWith(QLatin1String("album:")) && effectiveTargetKey.startsWith(QLatin1String("album:")) &&
                (sTk == QLatin1String("album:default") || effectiveTargetKey == QLatin1String("album:default"))) {
                return i;
            }
            if (sTk.startsWith(QLatin1String("boq:")) && effectiveTargetKey.startsWith(QLatin1String("boq:")) &&
                (sTk == QLatin1String("boq:default") || effectiveTargetKey == QLatin1String("boq:default"))) {
                return i;
            }
        }
    }

    // 6. Exact filename match (restricted to same local directory root; cross-directory
    //    revisions must be linked via explicit slot_id, replaces_file, sourceInputPath, or targetKey)
    const QString newName = QFileInfo(in.filePath).fileName().toLower();
    if (!newName.isEmpty()) {
        for (int i = mSlots.size() - 1; i >= 0; --i) {
            const auto &s = mSlots.at(i);
            if (!kindCompatible(s)) continue;
            // Never merge distinct specific plot/album/boq targets even if they share a generic name
            const QString sTk = normKeyStr(s.targetKey);
            if (areDistinctSpecificTargets(sTk, effectiveTargetKey)) {
                continue;
            }
            if (areIndependentLocalRoots(s.current.filePath, sTk, in.filePath, effectiveTargetKey)) {
                continue;
            }
            if (slotContainsFileName(s, newName)) {
                return i;
            }
        }
    }

    // 7. Normalized stem match (versioned / hex-suffixed / timestamped / copy-suffixed iterations
    //    within the same local directory root)
    const QString newStem = normalizeDeliverableStem(in.filePath);
    const QString newBase = QFileInfo(in.filePath).completeBaseName().trimmed().toLower();
    if (!newStem.isEmpty()) {
        for (int i = mSlots.size() - 1; i >= 0; --i) {
            const auto &s = mSlots.at(i);
            if (!kindCompatible(s)) continue;
            if (areDistinctNumberedSiblings(s.current.filePath, in.filePath)) continue;
            const QString sTk = normKeyStr(s.targetKey);
            if (areDistinctSpecificTargets(sTk, effectiveTargetKey)) {
                continue;
            }
            if (areIndependentLocalRoots(s.current.filePath, sTk, in.filePath, effectiveTargetKey)) {
                continue;
            }
            const QString oldStem = normalizeDeliverableStem(s.current.filePath);
            const QString oldBase = QFileInfo(s.current.filePath).completeBaseName().trimmed().toLower();
            if (!oldStem.isEmpty() && oldStem == newStem && (oldStem != oldBase || newStem != newBase)) {
                return i;
            }
            if (sTk.startsWith(QLatin1String("gen:")) && effectiveTargetKey.startsWith(QLatin1String("gen:"))) {
                const QString oldTool = sTk.section(QLatin1Char('|'), 0, 0);
                const QString newTool = effectiveTargetKey.section(QLatin1Char('|'), 0, 0);
                if (oldTool == newTool && !oldStem.isEmpty() && oldStem == newStem) {
                    return i;
                }
            }
        }
    }

    return -1;
}

AiDeliverablePublishResult AiSessionDeliverables::publish(const AiDeliverablePublishInput &in)
{
    AiDeliverablePublishResult out;
    const QString rawPath = in.filePath.trimmed();
    if (rawPath.isEmpty()) return out;

    const QFileInfo fi(rawPath);
    const QString cleanAbs = QDir::cleanPath(fi.exists() ? fi.absoluteFilePath() : rawPath);
    const QString normPath = cleanAbs.toLower();
    QString normKind = in.kind.trimmed().toLower();
    if (normKind.isEmpty()) normKind = fi.suffix().toLower();

    const QString effectiveTk = resolveDerivedTargetKey(in, normKind);
    const int idx = findMatchingSlotIndex(in, normPath, normKind, effectiveTk);

    const QString label = in.label.trimmed().isEmpty() ? fi.fileName() : in.label.trimmed();
    const qint64 sz = in.sizeBytes > 0 ? in.sizeBytes : (fi.exists() ? fi.size() : 0);
    const QString nowIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    if (idx >= 0) {
        AiDeliverableSlot slot = mSlots.takeAt(idx);
        const bool sameExactPath = (normCleanPath(slot.current.filePath) == normPath);
        const int nextVer = sameExactPath
            ? qMax(1, slot.current.versionNum + (in.turnIndex > slot.lastUpdatedTurn ? 1 : 0))
            : (slot.current.versionNum + 1);

        if (!sameExactPath && !slot.current.filePath.isEmpty()) {
            slot.history.append(slot.current);
            // Bound history to last 32 revisions to keep session JSON compact
            while (slot.history.size() > 32) {
                slot.history.removeFirst();
            }
        }
        for (const auto &h : slot.history) {
            if (!h.filePath.isEmpty()) out.supersededFilePaths.append(h.filePath);
        }

        slot.current.filePath = cleanAbs;
        slot.current.label = label;
        slot.current.sizeBytes = sz;
        slot.current.versionNum = nextVer;
        slot.current.sourceTool = in.sourceTool.trimmed();
        if (!in.sourceInputPath.trimmed().isEmpty() &&
            normCleanPath(in.sourceInputPath) != normPath) {
            slot.current.sourceInputPath = QDir::cleanPath(in.sourceInputPath.trimmed());
        }
        slot.current.updatedAtIso = nowIso;
        slot.title = label;
        if (slot.targetKey.isEmpty() && !effectiveTk.isEmpty()) {
            slot.targetKey = effectiveTk;
        }
        if (in.turnIndex > slot.lastUpdatedTurn) {
            slot.lastUpdatedTurn = in.turnIndex;
        }
        // Move updated slot to the back (most recently updated)
        mSlots.append(slot);

        out.slotId = slot.slotId;
        out.versionNum = slot.current.versionNum;
        out.updatedExisting = true;
        return out;
    }

    // Create a brand-new logical deliverable slot
    AiDeliverableSlot slot;
    slot.slotId = (!in.explicitSlotId.trimmed().isEmpty() && !findSlotById(in.explicitSlotId))
        ? in.explicitSlotId.trimmed()
        : allocateNextSlotId();
    slot.kind = normKind;
    slot.title = label;
    slot.targetKey = effectiveTk;
    slot.lastUpdatedTurn = in.turnIndex;
    slot.current.filePath = cleanAbs;
    slot.current.label = label;
    slot.current.sizeBytes = sz;
    slot.current.versionNum = 1;
    slot.current.sourceTool = in.sourceTool.trimmed();
    if (!in.sourceInputPath.trimmed().isEmpty() &&
        normCleanPath(in.sourceInputPath) != normPath) {
        slot.current.sourceInputPath = QDir::cleanPath(in.sourceInputPath.trimmed());
    }
    slot.current.updatedAtIso = nowIso;
    mSlots.append(slot);

    out.slotId = slot.slotId;
    out.versionNum = 1;
    out.updatedExisting = false;
    return out;
}

QList<AiDeliverablePublishResult> AiSessionDeliverables::publishBatch(const QList<AiDeliverablePublishInput> &inputs)
{
    QList<AiDeliverablePublishResult> results;
    results.reserve(inputs.size());
    for (const auto &in : inputs) {
        results.append(publish(in));
    }
    return results;
}

QList<AiDeliverableSlot> AiSessionDeliverables::activeSlots(bool existingOnly) const
{
    QList<AiDeliverableSlot> out;
    QSet<QString> seenPaths;
    for (int i = mSlots.size() - 1; i >= 0; --i) {
        const auto &s = mSlots.at(i);
        const QString p = s.current.filePath.trimmed();
        if (p.isEmpty()) continue;
        if (existingOnly) {
            const QFileInfo fi(p);
            if (!fi.exists() || !fi.isFile()) continue;
        }
        const QString np = normCleanPath(p);
        if (seenPaths.contains(np)) continue;
        seenPaths.insert(np);
        out.append(s);
    }
    return out;
}

QList<QPair<QString, QString>> AiSessionDeliverables::activeFilePairs(int maxCount, bool existingOnly) const
{
    QList<QPair<QString, QString>> out;
    const QList<AiDeliverableSlot> slotsList = activeSlots(existingOnly);
    for (const auto &s : slotsList) {
        if (maxCount > 0 && out.size() >= maxCount) break;
        const QFileInfo fi(s.current.filePath);
        const QString absPath = QDir::cleanPath(fi.exists() ? fi.absoluteFilePath() : s.current.filePath);
        const QString lbl = s.current.label.trimmed().isEmpty() ? fi.fileName() : s.current.label.trimmed();
        out.append({absPath, lbl});
    }
    return out;
}

int AiSessionDeliverables::totalSupersededCount() const
{
    int count = 0;
    for (const auto &s : mSlots) {
        count += s.history.size();
    }
    return count;
}

QString AiSessionDeliverables::buildPromptContextBlock() const
{
    const QList<AiDeliverableSlot> slotsList = activeSlots(true);
    if (slotsList.isEmpty()) return QString();

    QStringList lines;
    lines << QStringLiteral(
        "[Активные итоговые документы сессии — при правке, пересборке или переименовании существующего документа "
        "передавай его deliverable_slot_id (или редактируй актуальный файл), чтобы обновлять итоговую версию, а не плодить дубликаты:]");
    const int limit = qMin(slotsList.size(), 12);
    for (int i = 0; i < limit; ++i) {
        const auto &s = slotsList.at(i);
        const QString fn = QFileInfo(s.current.filePath).fileName();
        lines << QStringLiteral("- %1 (%2, v%3): %4 [путь: %5]")
                     .arg(s.slotId,
                          s.kind.isEmpty() ? QStringLiteral("file") : s.kind)
                     .arg(qMax(1, s.current.versionNum))
                     .arg(fn, QDir::toNativeSeparators(s.current.filePath));
    }
    return lines.join(QLatin1Char('\n'));
}

QStringList AiSessionDeliverables::detectAnomalies() const
{
    QStringList warnings;
    QHash<QString, QList<AiDeliverableSlot>> byKind;
    for (const auto &s : activeSlots(false)) {
        if (!s.kind.isEmpty()) byKind[s.kind].append(s);
    }
    for (auto it = byKind.cbegin(); it != byKind.cend(); ++it) {
        int nonPlotSlots = 0;
        QStringList names;
        for (const auto &s : it.value()) {
            if (!hasDistinctPlotTargetKey(s.targetKey)) {
                ++nonPlotSlots;
                names << QStringLiteral("%1=%2(tool=%3)").arg(
                    s.slotId, QFileInfo(s.current.filePath).fileName(), s.current.sourceTool);
            }
        }
        if (nonPlotSlots > 3) {
            warnings << QStringLiteral("Active '%1' slots without distinct plot_id = %2: %3")
                            .arg(it.key()).arg(nonPlotSlots).arg(names.join(QStringLiteral(", ")));
        }
    }

    QHash<QString, QList<AiDeliverableSlot>> previewGroups;
    for (const auto &s : activeSlots(false)) {
        if (hasDistinctPlotTargetKey(s.targetKey)) continue;
        if (!isPreviewSlot(s)) continue;
        previewGroups[previewGroupKeyForSlot(s)].append(s);
    }
    for (auto it = previewGroups.cbegin(); it != previewGroups.cend(); ++it) {
        if (it.value().size() >= 2) {
            QStringList names;
            for (const auto &s : it.value()) {
                names << QStringLiteral("%1=%2(tool=%3)").arg(
                    s.slotId, QFileInfo(s.current.filePath).fileName(), s.current.sourceTool);
            }
            warnings << QStringLiteral("Duplicate preview artifacts (%1) in group '%2': %3")
                            .arg(it.value().size()).arg(it.key(), names.join(QStringLiteral(", ")));
        }
    }
    return warnings;
}

QList<QJsonObject> AiSessionDeliverables::detectStructuredAnomalies(bool checkDiskExistence) const
{
    QList<QJsonObject> out;
    QHash<QString, QList<AiDeliverableSlot>> byKind;
    QHash<QString, int> pathCounts;
    int missingCount = 0;
    QString firstMissingKind;

    for (const auto &s : mSlots) {
        const QString p = s.current.filePath.trimmed();
        if (p.isEmpty()) continue;
        const QString np = normCleanPath(p);
        pathCounts[np] = pathCounts.value(np, 0) + 1;
        if (!s.kind.isEmpty()) byKind[s.kind].append(s);
        if (checkDiskExistence && s.current.sizeBytes > 0) {
            const QFileInfo fi(p);
            if (!fi.exists() || !fi.isFile()) {
                ++missingCount;
                if (firstMissingKind.isEmpty()) firstMissingKind = s.kind;
            }
        }
    }

    // Duplicate same-kind slots without distinct plot_id (>3)
    for (auto it = byKind.cbegin(); it != byKind.cend(); ++it) {
        int nonPlotSlots = 0;
        QString sourceTool;
        for (const auto &s : it.value()) {
            if (!hasDistinctPlotTargetKey(s.targetKey)) {
                ++nonPlotSlots;
                if (sourceTool.isEmpty()) sourceTool = s.current.sourceTool;
            }
        }
        if (nonPlotSlots > 3) {
            out.append(QJsonObject{
                {QStringLiteral("reason"), QStringLiteral("duplicate")},
                {QStringLiteral("format"), it.key()},
                {QStringLiteral("tool_name"), sourceTool},
                {QStringLiteral("expected_count"), 3},
                {QStringLiteral("actual_count"), qMin(nonPlotSlots, 65535)}
            });
        }
    }

    // Exact duplicate active file paths across distinct slots
    for (auto it = pathCounts.cbegin(); it != pathCounts.cend(); ++it) {
        if (it.value() > 1) {
            const QString ext = QFileInfo(it.key()).suffix().toLower();
            out.append(QJsonObject{
                {QStringLiteral("reason"), QStringLiteral("duplicate")},
                {QStringLiteral("format"), ext.isEmpty() ? QStringLiteral("other") : ext},
                {QStringLiteral("expected_count"), 1},
                {QStringLiteral("actual_count"), qMin(it.value(), 65535)}
            });
        }
    }

    // Duplicate preview artifacts (PDF/PNG) generated for the same source/turn without distinct plot_id
    QHash<QString, QList<AiDeliverableSlot>> previewGroups;
    for (const auto &s : activeSlots(false)) {
        if (hasDistinctPlotTargetKey(s.targetKey)) continue;
        if (!isPreviewSlot(s)) continue;
        previewGroups[previewGroupKeyForSlot(s)].append(s);
    }
    for (auto it = previewGroups.cbegin(); it != previewGroups.cend(); ++it) {
        if (it.value().size() >= 2) {
            const auto &first = it.value().first();
            out.append(QJsonObject{
                {QStringLiteral("reason"), QStringLiteral("duplicate")},
                {QStringLiteral("format"), first.kind.isEmpty() ? QStringLiteral("pdf") : first.kind},
                {QStringLiteral("tool_name"), first.current.sourceTool},
                {QStringLiteral("expected_count"), 1},
                {QStringLiteral("actual_count"), qMin(it.value().size(), 65535)}
            });
        }
    }

    if (missingCount > 0) {
        out.append(QJsonObject{
            {QStringLiteral("reason"), QStringLiteral("missing")},
            {QStringLiteral("format"), firstMissingKind.isEmpty() ? QStringLiteral("other") : firstMissingKind},
            {QStringLiteral("expected_count"), qMin(mSlots.size(), 65535)},
            {QStringLiteral("actual_count"), qMax(0, mSlots.size() - missingCount)}
        });
    }

    return out;
}

QJsonArray AiSessionDeliverables::toJson() const
{
    auto revToJson = [](const AiDeliverableRevision &r) {
        QJsonObject o{
            {QStringLiteral("file_path"), r.filePath},
            {QStringLiteral("label"), r.label},
            {QStringLiteral("size_bytes"), r.sizeBytes},
            {QStringLiteral("version_num"), r.versionNum}
        };
        if (!r.sourceTool.isEmpty()) o.insert(QStringLiteral("source_tool"), r.sourceTool);
        if (!r.sourceInputPath.isEmpty()) o.insert(QStringLiteral("source_input_path"), r.sourceInputPath);
        if (!r.updatedAtIso.isEmpty()) o.insert(QStringLiteral("updated_at"), r.updatedAtIso);
        return o;
    };

    QJsonArray arr;
    for (const auto &s : mSlots) {
        QJsonObject so{
            {QStringLiteral("slot_id"), s.slotId},
            {QStringLiteral("kind"), s.kind},
            {QStringLiteral("title"), s.title},
            {QStringLiteral("last_updated_turn"), s.lastUpdatedTurn},
            {QStringLiteral("current"), revToJson(s.current)}
        };
        if (!s.targetKey.isEmpty()) so.insert(QStringLiteral("target_key"), s.targetKey);
        if (!s.history.isEmpty()) {
            QJsonArray histArr;
            for (const auto &h : s.history) histArr.append(revToJson(h));
            so.insert(QStringLiteral("history"), histArr);
        }
        arr.append(so);
    }
    return arr;
}

void AiSessionDeliverables::fromJson(const QJsonArray &arr)
{
    clear();
    auto revFromJson = [](const QJsonObject &o) {
        AiDeliverableRevision r;
        r.filePath = o.value(QStringLiteral("file_path")).toString();
        r.label = o.value(QStringLiteral("label")).toString();
        r.sizeBytes = o.value(QStringLiteral("size_bytes")).toVariant().toLongLong();
        r.versionNum = qMax(1, o.value(QStringLiteral("version_num")).toInt(1));
        r.sourceTool = o.value(QStringLiteral("source_tool")).toString();
        r.sourceInputPath = o.value(QStringLiteral("source_input_path")).toString();
        r.updatedAtIso = o.value(QStringLiteral("updated_at")).toString();
        return r;
    };

    int maxNum = 0;
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject so = v.toObject();
        AiDeliverableSlot s;
        s.slotId = so.value(QStringLiteral("slot_id")).toString().trimmed();
        s.kind = so.value(QStringLiteral("kind")).toString().trimmed().toLower();
        s.title = so.value(QStringLiteral("title")).toString();
        s.targetKey = so.value(QStringLiteral("target_key")).toString();
        s.lastUpdatedTurn = so.value(QStringLiteral("last_updated_turn")).toInt(0);
        s.current = revFromJson(so.value(QStringLiteral("current")).toObject());
        if (s.current.filePath.trimmed().isEmpty()) continue;
        if (s.kind.isEmpty()) s.kind = QFileInfo(s.current.filePath).suffix().toLower();
        if (s.slotId.isEmpty()) s.slotId = allocateNextSlotId();
        if (s.slotId.startsWith(QLatin1String("doc_"))) {
            bool ok = false;
            const int n = s.slotId.mid(4).toInt(&ok);
            if (ok && n > maxNum) maxNum = n;
        }
        for (const QJsonValue &hv : so.value(QStringLiteral("history")).toArray()) {
            if (hv.isObject()) {
                const auto hr = revFromJson(hv.toObject());
                if (!hr.filePath.trimmed().isEmpty()) s.history.append(hr);
            }
        }
        mSlots.append(s);
    }
    if (maxNum >= mNextSlotCounter) mNextSlotCounter = maxNum + 1;
}
