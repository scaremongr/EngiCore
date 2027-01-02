#include "AiContextBudgetManager.h"
#include "AiMessageDialect.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace {

int estimateBytesTokens(qint64 utf8Bytes)
{
    if (utf8Bytes <= 0) return 0;
    return static_cast<int>(std::ceil(static_cast<double>(utf8Bytes) / 3.2));
}

QByteArray serializeCompact(const QJsonArray &arr)
{
    if (arr.isEmpty()) return QByteArray();
    return QJsonDocument(arr).toJson(QJsonDocument::Compact);
}

qint64 serializedCompactSizeCached(const QJsonArray &arr)
{
    if (arr.isEmpty()) return 0;
    struct Entry {
        QJsonArray key;
        qint64 bytes = 0;
    };
    static QMutex sMutex;
    static QList<Entry> sCache;
    {
        QMutexLocker lk(&sMutex);
        for (const Entry &e : std::as_const(sCache)) {
            if (e.key == arr) return e.bytes;
        }
    }
    const qint64 bytes = QJsonDocument(arr).toJson(QJsonDocument::Compact).size();
    {
        QMutexLocker lk(&sMutex);
        if (sCache.size() >= 4) sCache.removeFirst();
        sCache.append(Entry{arr, bytes});
    }
    return bytes;
}

void measureMessagesExcludingBase64(const QJsonArray &messages, qint64 &bytesOut, int &tokensOut)
{
    constexpr int kVisionImageTokens = 1024;
    constexpr qint64 kVisionImageBytes = 3276;

    qint64 textBytes = 0;
    int imageCount = 0;

    for (const QJsonValue &mv : messages) {
        const QJsonObject obj = mv.toObject();
        textBytes += 24; // JSON framing per message
        textBytes += obj.value(QStringLiteral("role")).toString().toUtf8().size();
        const QString name = obj.value(QStringLiteral("name")).toString();
        if (!name.isEmpty()) textBytes += name.toUtf8().size();
        const QString toolCallId = obj.value(QStringLiteral("tool_call_id")).toString();
        if (!toolCallId.isEmpty()) textBytes += toolCallId.toUtf8().size();

        const QJsonValue contentVal = obj.value(QStringLiteral("content"));
        if (contentVal.isString()) {
            textBytes += contentVal.toString().toUtf8().size();
        } else if (contentVal.isArray()) {
            for (const QJsonValue &pv : contentVal.toArray()) {
                const QJsonObject po = pv.toObject();
                if (po.value(QStringLiteral("type")).toString() == QLatin1String("image_url")) {
                    ++imageCount;
                } else if (po.contains(QStringLiteral("text"))) {
                    textBytes += po.value(QStringLiteral("text")).toString().toUtf8().size() + 16;
                } else {
                    textBytes += QJsonDocument(po).toJson(QJsonDocument::Compact).size();
                }
            }
        } else if (contentVal.isObject()) {
            textBytes += QJsonDocument(contentVal.toObject()).toJson(QJsonDocument::Compact).size();
        }

        const QJsonArray toolCalls = obj.value(QStringLiteral("tool_calls")).toArray();
        if (!toolCalls.isEmpty()) {
            textBytes += serializeCompact(toolCalls).size();
        }
    }

    bytesOut = textBytes + static_cast<qint64>(imageCount) * kVisionImageBytes;
    tokensOut = estimateBytesTokens(textBytes) + imageCount * kVisionImageTokens;
}

bool sameDocumentIdentity(const AiDocumentRef &a, const AiDocumentRef &b)
{
    if (!a.logicalId.isEmpty() && !b.logicalId.isEmpty() && a.logicalId == b.logicalId) {
        return true;
    }
    if (a.hostDocId > 0 && b.hostDocId > 0 && a.hostDocId == b.hostDocId) {
        return true;
    }
    if (!a.displayPath.isEmpty() && !b.displayPath.isEmpty() &&
        a.displayPath.compare(b.displayPath, Qt::CaseInsensitive) == 0) {
        return true;
    }
    return false;
}

void appendUnique(QStringList &list, const QString &val)
{
    const QString trimmed = val.trimmed();
    if (!trimmed.isEmpty() && !list.contains(trimmed)) {
        list.append(trimmed);
    }
}

void extractIdsFromText(const QString &text, AiWorkingContextDigest &digest)
{
    if (text.isEmpty()) return;

    static const QRegularExpression draftRe(QStringLiteral("\\b(draft[_-][A-Za-z0-9_-]{3,}|tx[_-][A-Za-z0-9_-]{3,})"));
    QRegularExpressionMatchIterator dit = draftRe.globalMatch(text);
    while (dit.hasNext()) {
        appendUnique(digest.activeDraftIds, dit.next().captured(1));
    }

    auto addDwgHandle = [&](const QString &rawH) {
        const QString h = rawH.trimmed();
        if (h.isEmpty()) return;
        for (const AiDocumentLocator &loc : digest.locators) {
            if (loc.handle.compare(h, Qt::CaseInsensitive) == 0) {
                return;
            }
        }
        AiDocumentLocator loc;
        loc.kind = AiDocumentLocator::Kind::DwgEntity;
        loc.handle = h;
        if (!digest.activeDocuments.isEmpty()) {
            loc.documentRef = digest.activeDocuments.first();
        }
        digest.locators.append(loc);
    };

    auto addIfcGlobalId = [&](const QString &rawGid) {
        const QString gid = rawGid.trimmed();
        if (gid.isEmpty()) return;
        for (const AiDocumentLocator &loc : digest.locators) {
            if (loc.ifcGlobalId == gid) {
                return;
            }
        }
        AiDocumentLocator loc;
        loc.kind = AiDocumentLocator::Kind::IfcEntity;
        loc.ifcGlobalId = gid;
        if (!digest.activeDocuments.isEmpty()) {
            loc.documentRef = digest.activeDocuments.first();
        }
        digest.locators.append(loc);
    };

    static const QRegularExpression handleRe(
        QStringLiteral("(?:\"entity_handle\"|\"handle\")\\s*:\\s*\"(?:0[xX])?([0-9A-Fa-f]{1,16})\"|\\bhandle\\s*[:=]\\s*([0-9A-Fa-fxX]+)\\b"));
    QRegularExpressionMatchIterator hit = handleRe.globalMatch(text);
    while (hit.hasNext()) {
        const QRegularExpressionMatch m = hit.next();
        addDwgHandle(!m.captured(1).isEmpty() ? m.captured(1) : m.captured(2));
    }

    static const QRegularExpression handleArrRe(
        QStringLiteral("\"(?:handles|insert_handles|modified_handles|created_handles)\"\\s*:\\s*\\[([^\\]]{1,600})\\]"));
    static const QRegularExpression quotedHexRe(QStringLiteral("\"(?:0[xX])?([0-9A-Fa-f]{1,16})\""));
    for (auto ait = handleArrRe.globalMatch(text); ait.hasNext(); ) {
        const QString inner = ait.next().captured(1);
        for (auto qit = quotedHexRe.globalMatch(inner); qit.hasNext(); ) {
            addDwgHandle(qit.next().captured(1));
        }
    }

    static const QRegularExpression globalIdRe(
        QStringLiteral("(?:\"global_id\"|\"GlobalId\")\\s*:\\s*\"([A-Za-z0-9_$]{10,32})\"|\\b[Gg]lobal[Ii][Dd]\\s*[:=]\\s*([A-Za-z0-9_$]{10,32})"));
    QRegularExpressionMatchIterator git = globalIdRe.globalMatch(text);
    while (git.hasNext()) {
        const QRegularExpressionMatch m = git.next();
        addIfcGlobalId(!m.captured(1).isEmpty() ? m.captured(1) : m.captured(2));
    }
}

QSet<QString> toolCallIdsOfAssistant(const QJsonObject &msg)
{
    QSet<QString> ids;
    const QJsonArray tcs = msg.value(QStringLiteral("tool_calls")).toArray();
    for (const QJsonValue &v : tcs) {
        const QString id = v.toObject().value(QStringLiteral("id")).toString();
        if (!id.isEmpty()) {
            ids.insert(id);
        }
    }
    return ids;
}

} // namespace

bool AiMeasuredContextBudget::exceedsPercent(int thresholdPercent) const
{
    return utilizationPercent >= thresholdPercent;
}

QJsonObject AiMeasuredContextBudget::toJson() const
{
    return QJsonObject{
        {QStringLiteral("system_prompt_bytes"), systemPromptBytes},
        {QStringLiteral("system_prompt_tokens"), systemPromptTokens},
        {QStringLiteral("tool_schemas_bytes"), toolSchemasBytes},
        {QStringLiteral("tool_schemas_count"), toolSchemasCount},
        {QStringLiteral("tool_schemas_tokens"), toolSchemasTokens},
        {QStringLiteral("messages_bytes"), messagesBytes},
        {QStringLiteral("messages_count"), messagesCount},
        {QStringLiteral("messages_tokens"), messagesTokens},
        {QStringLiteral("total_bytes"), totalBytes},
        {QStringLiteral("total_tokens"), totalTokens},
        {QStringLiteral("context_window_tokens"), contextWindowTokens},
        {QStringLiteral("utilization_percent"), utilizationPercent}
    };
}

QString AiWorkingContextDigest::toSummaryBlock() const
{
    QStringList lines;
    lines << QStringLiteral("[WORKING_CONTEXT_DIGEST]");

    if (!userRequirementsTrail.isEmpty()) {
        lines << QStringLiteral("- UserAmendments:");
        for (const QString &amend : userRequirementsTrail) {
            lines << QStringLiteral("  * %1").arg(amend);
        }
    }
    if (!latestUserCorrection.trimmed().isEmpty()) {
        lines << QStringLiteral("- LatestUserCorrection: %1").arg(latestUserCorrection.trimmed());
    }
    if (!activeDocuments.isEmpty()) {
        lines << QStringLiteral("- ActiveDocuments:");
        for (const AiDocumentRef &doc : activeDocuments) {
            lines << QStringLiteral("  * %1 | rev=%2 | sha256=%3 | path=%4")
                         .arg(doc.logicalId, doc.revision, doc.sha256.left(16), doc.displayPath);
        }
    }
    if (!activeDraftIds.isEmpty()) {
        lines << QStringLiteral("- ActiveDraftIds: %1").arg(activeDraftIds.join(QStringLiteral(", ")));
    }
    if (!locators.isEmpty()) {
        lines << QStringLiteral("- ActiveObjectLocators:");
        for (const AiDocumentLocator &loc : locators) {
            QString addr;
            if (!loc.handle.isEmpty()) {
                addr = QStringLiteral("handle=%1").arg(loc.handle);
            } else if (!loc.ifcGlobalId.isEmpty()) {
                addr = QStringLiteral("GlobalId=%1").arg(loc.ifcGlobalId);
            } else if (!loc.cellAddress.isEmpty()) {
                addr = QStringLiteral("cell=%1!%2").arg(loc.sheetName, loc.cellAddress);
            } else if (!loc.blockId.isEmpty() || !loc.rangeSpec.isEmpty()) {
                addr = QStringLiteral("word=%1:%2").arg(loc.blockId, loc.rangeSpec);
            } else {
                addr = QStringLiteral("page=%1").arg(loc.pageNumber);
            }
            lines << QStringLiteral("  * %1 (%2) [doc=%3@%4]")
                         .arg(AiDocumentLocator::kindToString(loc.kind),
                              addr,
                              loc.documentRef.logicalId,
                              loc.documentRef.revision);
        }
    }
    if (!invalidatedLocatorReasons.isEmpty()) {
        lines << QStringLiteral("- InvalidatedLocators: %1").arg(invalidatedLocatorReasons.join(QStringLiteral("; ")));
    }
    if (!openQuestions.isEmpty()) {
        lines << QStringLiteral("- OpenQuestions: %1").arg(openQuestions.join(QStringLiteral(" | ")));
    }
    if (!factsLedger.isEmpty()) {
        lines << factsLedger.toPinnedMarkdown(4000);
    }
    return lines.join(QLatin1Char('\n'));
}

QJsonObject AiWorkingContextDigest::toJson() const
{
    QJsonArray docsArr;
    for (const AiDocumentRef &d : activeDocuments) docsArr.append(d.toJson());
    QJsonArray locsArr;
    for (const AiDocumentLocator &l : locators) locsArr.append(l.toJson());
    return QJsonObject{
        {QStringLiteral("active_documents"), docsArr},
        {QStringLiteral("active_draft_ids"), QJsonArray::fromStringList(activeDraftIds)},
        {QStringLiteral("locators"), locsArr},
        {QStringLiteral("invalidated_locator_reasons"), QJsonArray::fromStringList(invalidatedLocatorReasons)},
        {QStringLiteral("open_questions"), QJsonArray::fromStringList(openQuestions)},
        {QStringLiteral("initial_user_brief"), initialUserBrief},
        {QStringLiteral("user_requirements_trail"), QJsonArray::fromStringList(userRequirementsTrail)},
        {QStringLiteral("latest_user_correction"), latestUserCorrection},
        {QStringLiteral("facts_ledger"), factsLedger.toJson()},
        {QStringLiteral("recent_messages"), recentMessages}
    };
}

bool AiWorkingContextDigest::fromJson(const QJsonObject &obj, AiWorkingContextDigest &out)
{
    out = AiWorkingContextDigest{};
    for (const QJsonValue &v : obj.value(QStringLiteral("active_documents")).toArray()) {
        AiDocumentRef d;
        if (AiDocumentRef::fromJson(v.toObject(), d)) out.activeDocuments.append(d);
    }
    for (const QJsonValue &v : obj.value(QStringLiteral("active_draft_ids")).toArray()) {
        out.activeDraftIds.append(v.toString());
    }
    for (const QJsonValue &v : obj.value(QStringLiteral("locators")).toArray()) {
        AiDocumentLocator l;
        if (AiDocumentLocator::fromJson(v.toObject(), l)) out.locators.append(l);
    }
    for (const QJsonValue &v : obj.value(QStringLiteral("invalidated_locator_reasons")).toArray()) {
        out.invalidatedLocatorReasons.append(v.toString());
    }
    for (const QJsonValue &v : obj.value(QStringLiteral("open_questions")).toArray()) {
        out.openQuestions.append(v.toString());
    }
    out.initialUserBrief = obj.value(QStringLiteral("initial_user_brief")).toString();
    for (const QJsonValue &v : obj.value(QStringLiteral("user_requirements_trail")).toArray()) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) out.userRequirementsTrail.append(s);
    }
    out.latestUserCorrection = obj.value(QStringLiteral("latest_user_correction")).toString();
    if (obj.value(QStringLiteral("facts_ledger")).isObject()) {
        AiEngineeringFactsLedger::fromJson(obj.value(QStringLiteral("facts_ledger")).toObject(), out.factsLedger);
    }
    out.recentMessages = obj.value(QStringLiteral("recent_messages")).toArray();
    return true;
}

int AiContextBudgetManager::estimateTextTokens(const QString &text)
{
    return estimateBytesTokens(text.toUtf8().size());
}

AiMeasuredContextBudget AiContextBudgetManager::measureBudget(const QString &systemPrompt,
                                                              const QJsonArray &activeToolDefs,
                                                              const QJsonArray &messages,
                                                              int contextWindowTokens)
{
    AiMeasuredContextBudget b;
    b.contextWindowTokens = qMax(1024, contextWindowTokens);

    // The history normally starts with the system prompt; it is sent once and must be counted once.
    QJsonArray conversation = messages;
    QString system = systemPrompt;
    if (!messages.isEmpty() && messages.first().toObject().value(QStringLiteral("role")).toString() == QLatin1String("system")) {
        system = AiMessageDialect::contentText(messages.first().toObject().value(QStringLiteral("content")));
        conversation.removeFirst();
    }
    b.systemPromptBytes = system.toUtf8().size();
    b.systemPromptTokens = estimateBytesTokens(b.systemPromptBytes);

    b.toolSchemasBytes = serializedCompactSizeCached(activeToolDefs);
    b.toolSchemasCount = activeToolDefs.size();
    b.toolSchemasTokens = estimateBytesTokens(b.toolSchemasBytes);

    qint64 msgBytes = 0;
    int msgTokens = 0;
    measureMessagesExcludingBase64(conversation, msgBytes, msgTokens);
    b.messagesBytes = msgBytes;
    b.messagesCount = messages.size();
    b.messagesTokens = msgTokens;

    b.totalBytes = b.systemPromptBytes + b.toolSchemasBytes + b.messagesBytes;
    b.totalTokens = b.systemPromptTokens + b.toolSchemasTokens + b.messagesTokens;
    b.utilizationPercent = static_cast<int>(
        std::min<double>(999.0, (static_cast<double>(b.totalTokens) * 100.0) / static_cast<double>(b.contextWindowTokens)));
    return b;
}

void AiContextBudgetManager::updateDigestFromMessages(const QJsonArray &messages,
                                                      AiWorkingContextDigest &digestInOut)
{
    auto isExplicitCorrection = [](const QString &txt) -> bool {
        const QString low = txt.toLower();
        return low.contains(QStringLiteral("исправ")) ||
               low.contains(QStringLiteral("поправ")) ||
               low.contains(QStringLiteral("уточн")) ||
               low.contains(QStringLiteral("вместо")) ||
               low.contains(QStringLiteral("принять")) ||
               low.contains(QStringLiteral("замени")) ||
               low.contains(QStringLiteral("correct")) ||
               low.contains(QStringLiteral("instead")) ||
               low.contains(QStringLiteral("actually"));
    };
    auto isTrivialContinuation = [](const QString &txt) -> bool {
        const QString low = txt.trimmed().toLower();
        return low.size() < 28 && (low.startsWith(QStringLiteral("продолж")) ||
                                   low.startsWith(QStringLiteral("дальше")) ||
                                   low.startsWith(QStringLiteral("continue")) ||
                                   low == QStringLiteral("ок") ||
                                   low == QStringLiteral("ok") ||
                                   low == QStringLiteral("да"));
    };

    QJsonArray tail;
    bool afterToolResult = false;
    for (int i = 0; i < messages.size(); ++i) {
        const QJsonObject msg = messages.at(i).toObject();
        const QString role = msg.value(QStringLiteral("role")).toString();
        const QString content = AiMessageDialect::contentText(msg.value(QStringLiteral("content")));
        // A preview of a sheet attached after a tool result has the "user" role, but the engineer did not write it.
        const bool attachedPreview = msg.value(QStringLiteral("_aicore_vision_turn")).toBool(false) ||
                                     (afterToolResult && msg.value(QStringLiteral("content")).isArray());
        afterToolResult = role == QLatin1String("tool");

        if (role == QLatin1String("user") && !attachedPreview && !content.trimmed().isEmpty()) {
            const QString trimmed = content.trimmed();
            const bool isSynthetic =
                trimmed.startsWith(QLatin1String("[WORKING_CONTEXT_DIGEST]")) ||
                trimmed.startsWith(QLatin1String("[Закреплённое исходное ТЗ")) ||
                trimmed.startsWith(QLatin1String("[Сжатая инженерная сводка")) ||
                trimmed.contains(QLatin1String("[Автоприкреплённый рендер"));
            if (!isSynthetic) {
                if (digestInOut.initialUserBrief.isEmpty()) {
                    const QString extracted = AiContextCompactor::extractPinnedInitialBrief(messages);
                    digestInOut.initialUserBrief = !extracted.isEmpty() ? extracted : trimmed.left(12000);
                }
                const bool isCorrection = isExplicitCorrection(trimmed);
                const bool isSubstantive = !isTrivialContinuation(trimmed);
                if (isCorrection || digestInOut.latestUserCorrection.isEmpty() || isSubstantive) {
                    digestInOut.latestUserCorrection = trimmed;
                }
                if (trimmed != digestInOut.initialUserBrief && (isCorrection || isSubstantive)) {
                    const QString amend = trimmed.left(800);
                    if (!digestInOut.userRequirementsTrail.contains(amend)) {
                        digestInOut.userRequirementsTrail.append(amend);
                        while (digestInOut.userRequirementsTrail.size() > 8) {
                            digestInOut.userRequirementsTrail.removeFirst();
                        }
                    }
                }
                if (trimmed.contains(QLatin1Char('?'))) {
                    appendUnique(digestInOut.openQuestions, trimmed);
                }
            }
        }
        extractIdsFromText(content, digestInOut);

        if (role == QLatin1String("tool") && content.contains(QLatin1String("draft"))) {
            const QJsonDocument d = QJsonDocument::fromJson(content.toUtf8());
            if (d.isObject()) {
                const QJsonObject o = d.object();
                appendUnique(digestInOut.activeDraftIds, o.value(QStringLiteral("draft_id")).toString());
                appendUnique(digestInOut.activeDraftIds, o.value(QStringLiteral("tx_id")).toString());
            }
        }
    }

    const int startTail = qMax(0, messages.size() - 4);
    for (int i = startTail; i < messages.size(); ++i) {
        tail.append(messages.at(i));
    }
    digestInOut.recentMessages = tail;
    digestInOut.factsLedger.mergeFrom(AiEngineeringFactsLedger::extractFromMessages(messages));
}

int AiContextBudgetManager::updateActiveDocumentRevision(AiWorkingContextDigest &digestInOut,
                                                         const AiDocumentRef &newDocRef)
{
    bool replaced = false;
    for (int i = 0; i < digestInOut.activeDocuments.size(); ++i) {
        if (sameDocumentIdentity(digestInOut.activeDocuments.at(i), newDocRef)) {
            digestInOut.activeDocuments[i] = newDocRef;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        digestInOut.activeDocuments.append(newDocRef);
    }

    int invalidated = 0;
    QList<AiDocumentLocator> keptLocators;
    keptLocators.reserve(digestInOut.locators.size());
    for (const AiDocumentLocator &loc : digestInOut.locators) {
        if (sameDocumentIdentity(loc.documentRef, newDocRef)) {
            QString reason;
            if (!loc.validateAgainst(newDocRef, &reason)) {
                ++invalidated;
                appendUnique(digestInOut.invalidatedLocatorReasons,
                             reason.isEmpty() ? QStringLiteral("revision_changed") : reason);
                continue;
            }
        }
        keptLocators.append(loc);
    }
    digestInOut.locators = keptLocators;
    return invalidated;
}

AiLocalRefResolution AiContextBudgetManager::resolveLocalRef(const QString &refQuery,
                                                             const AiWorkingContextDigest &digest)
{
    AiLocalRefResolution res;
    const QString q = refQuery.trimmed();
    if (q.isEmpty()) return res;

    // 1. Draft ID match
    for (const QString &draft : digest.activeDraftIds) {
        if (draft.compare(q, Qt::CaseInsensitive) == 0) {
            res.found = true;
            res.kind = QStringLiteral("draft");
            res.draftId = draft;
            res.resolvedSummary = QStringLiteral("draft:%1").arg(draft);
            return res;
        }
    }

    // 2. Object locator match (handle, GlobalId, cellAddress, blockId)
    for (const AiDocumentLocator &loc : digest.locators) {
        if ((!loc.handle.isEmpty() && loc.handle.compare(q, Qt::CaseInsensitive) == 0) ||
            (!loc.ifcGlobalId.isEmpty() && loc.ifcGlobalId == q) ||
            (!loc.cellAddress.isEmpty() && loc.cellAddress.compare(q, Qt::CaseInsensitive) == 0) ||
            (!loc.blockId.isEmpty() && loc.blockId == q)) {
            res.found = true;
            res.kind = QStringLiteral("locator");
            res.locator = loc;
            res.documentRef = loc.documentRef;
            res.resolvedSummary = QStringLiteral("%1@%2")
                .arg(q, loc.documentRef.revision);
            return res;
        }
    }

    // 3. Document logicalId / filename / #docId / hostDocId
    QString normalizedQuery = q;
    if (normalizedQuery.startsWith(QLatin1String("#doc"), Qt::CaseInsensitive)) {
        normalizedQuery = normalizedQuery.mid(4);
    } else if (normalizedQuery.startsWith(QLatin1Char('#'))) {
        normalizedQuery = normalizedQuery.mid(1);
    }
    bool isInt = false;
    const int queryHostId = normalizedQuery.toInt(&isInt);

    for (const AiDocumentRef &doc : digest.activeDocuments) {
        const QString baseName = QFileInfo(doc.displayPath).fileName();
        if (doc.logicalId.compare(q, Qt::CaseInsensitive) == 0 ||
            doc.displayPath.compare(q, Qt::CaseInsensitive) == 0 ||
            (!baseName.isEmpty() && baseName.compare(q, Qt::CaseInsensitive) == 0) ||
            (isInt && queryHostId > 0 && doc.hostDocId == queryHostId)) {
            res.found = true;
            res.kind = QStringLiteral("document");
            res.documentRef = doc;
            res.resolvedSummary = QStringLiteral("%1 (rev=%2)")
                .arg(doc.logicalId.isEmpty() ? baseName : doc.logicalId, doc.revision);
            return res;
        }
    }

    return res;
}

bool AiContextBudgetManager::areToolPairsBalanced(const QJsonArray &messages, QString *reasonOut)
{
    QSet<QString> awaitingToolCallIds;
    for (int i = 0; i < messages.size(); ++i) {
        const QJsonObject msg = messages.at(i).toObject();
        const QString role = msg.value(QStringLiteral("role")).toString();
        if (role == QLatin1String("tool")) {
            const QString id = msg.value(QStringLiteral("tool_call_id")).toString();
            if (id.isEmpty() || !awaitingToolCallIds.contains(id)) {
                if (reasonOut) {
                    *reasonOut = QStringLiteral("Осиротевшее сообщение tool (id=%1) на индексе %2.").arg(id).arg(i);
                }
                return false;
            }
            awaitingToolCallIds.remove(id);
        } else {
            if (!awaitingToolCallIds.isEmpty()) {
                if (reasonOut) {
                    *reasonOut = QStringLiteral("Незакрытые tool_calls перед сообщением роли '%1' на индексе %2.").arg(role).arg(i);
                }
                return false;
            }
            if (role == QLatin1String("assistant")) {
                awaitingToolCallIds = toolCallIdsOfAssistant(msg);
            }
        }
    }
    if (!awaitingToolCallIds.isEmpty()) {
        if (reasonOut) {
            *reasonOut = QStringLiteral("Незакрытые tool_calls в конце истории (%1 шт.).").arg(awaitingToolCallIds.size());
        }
        return false;
    }
    return true;
}

AiContextCompactionResult AiContextBudgetManager::compactPreservingWorkingState(
    const QJsonArray &messages,
    const AiWorkingContextDigest &digestInput,
    int contextWindowTokens,
    int measuredToolSchemaTokens,
    int keepTailMessages,
    bool forceCompact)
{
    AiContextCompactionResult res;
    AiWorkingContextDigest digest = digestInput;
    updateDigestFromMessages(messages, digest);

    const int msgTokensBefore = estimateBytesTokens(serializeCompact(messages).size());
    res.tokensBefore = msgTokensBefore + qMax(0, measuredToolSchemaTokens);
    res.digest = digest;

    const int softThreshold = qMax(512, (qMax(1024, contextWindowTokens) * 80) / 100);
    if (!forceCompact && res.tokensBefore <= softThreshold) {
        res.compacted = false;
        res.tokensAfter = res.tokensBefore;
        res.messages = messages;
        res.preservedTailCount = messages.size();
        res.balancedToolPairsVerified = areToolPairsBalanced(messages);
        return res;
    }

    // Separate leading system message(s) and conversation body
    QJsonArray out;
    int bodyStart = 0;
    while (bodyStart < messages.size() &&
           messages.at(bodyStart).toObject().value(QStringLiteral("role")).toString() == QLatin1String("system")) {
        const QString c = messages.at(bodyStart).toObject().value(QStringLiteral("content")).toString();
        if (!c.startsWith(QLatin1String("[WORKING_CONTEXT_DIGEST]"))) {
            out.append(messages.at(bodyStart));
        }
        ++bodyStart;
    }

    const int n = messages.size();
    const int desiredKeep = qMax(1, keepTailMessages);
    int tailStart = qMax(bodyStart, n - desiredKeep);

    // Move tailStart backward until it does not start on a `tool` message or in the middle of tool_calls->tool
    while (tailStart > bodyStart) {
        const QString role = messages.at(tailStart).toObject().value(QStringLiteral("role")).toString();
        if (role == QLatin1String("tool")) {
            --tailStart;
            continue;
        }
        // Check if previous message has open tool_calls whose answers continue at tailStart
        const QJsonObject prev = messages.at(tailStart - 1).toObject();
        if (prev.value(QStringLiteral("role")).toString() == QLatin1String("assistant") &&
            !toolCallIdsOfAssistant(prev).isEmpty()) {
            --tailStart;
            continue;
        }
        break;
    }

    // Preserve pinned initial brief, prior semantic summary, and working digest inside ONE role="user" handoff message.
    // Never emit a second role="system" message (rejected by Qwen3.5, GigaChat, Anthropic, and strict gateways).
    QString pinnedBrief = AiContextCompactor::extractPinnedInitialBrief(messages, tailStart);
    if (pinnedBrief.isEmpty()) {
        pinnedBrief = digest.initialUserBrief;
    }
    const QString priorSummary = AiContextCompactor::extractLatestPriorSummary(messages, tailStart);

    // Append tail, skipping any trailing assistant message with unanswered tool_calls at very end of history if dangling
    QJsonArray tailSlice;
    for (int i = tailStart; i < n; ++i) {
        tailSlice.append(messages.at(i));
    }

    // Repair pass: ensure any assistant(tool_calls) in tailSlice without all matching tool responses stays stripped of unfulfilled tool_calls
    for (int i = 0; i < tailSlice.size(); ++i) {
        const QJsonObject m = tailSlice.at(i).toObject();
        if (m.value(QStringLiteral("role")).toString() == QLatin1String("assistant")) {
            const QSet<QString> expected = toolCallIdsOfAssistant(m);
            if (!expected.isEmpty()) {
                QSet<QString> answered;
                for (int j = i + 1; j < tailSlice.size(); ++j) {
                    const QJsonObject nextM = tailSlice.at(j).toObject();
                    if (nextM.value(QStringLiteral("role")).toString() != QLatin1String("tool")) break;
                    answered.insert(nextM.value(QStringLiteral("tool_call_id")).toString());
                }
                if (answered != expected) {
                    // Drop unbalanced tool_calls from this assistant message and any partial tool messages following it
                    QJsonObject repaired = m;
                    repaired.remove(QStringLiteral("tool_calls"));
                    if (repaired.value(QStringLiteral("content")).toString().isEmpty()) {
                        repaired.insert(QStringLiteral("content"), QStringLiteral("[compacted_incomplete_tool_call]"));
                    }
                    tailSlice[i] = repaired;
                    while (i + 1 < tailSlice.size() &&
                           tailSlice.at(i + 1).toObject().value(QStringLiteral("role")).toString() == QLatin1String("tool")) {
                        tailSlice.removeAt(i + 1);
                    }
                }
            }
        }
    }

    // Omit latestUserCorrection from the digest block only if it is already verbatim in tailSlice OR identical to pinnedBrief.
    AiWorkingContextDigest handoffDigest = digest;
    if (!handoffDigest.latestUserCorrection.isEmpty() &&
        handoffDigest.latestUserCorrection.trimmed() == pinnedBrief.trimmed()) {
        handoffDigest.latestUserCorrection.clear();
    } else if (!handoffDigest.latestUserCorrection.isEmpty()) {
        for (int i = 0; i < tailSlice.size(); ++i) {
            const QJsonObject m = tailSlice.at(i).toObject();
            if (m.value(QStringLiteral("role")).toString() == QLatin1String("user") &&
                AiMessageDialect::contentText(m.value(QStringLiteral("content"))).trimmed() == handoffDigest.latestUserCorrection.trimmed()) {
                handoffDigest.latestUserCorrection.clear();
                break;
            }
        }
    }

    out.append(AiContextCompactor::buildUnifiedHandoffUserMessage(
        pinnedBrief, priorSummary, handoffDigest.toSummaryBlock()));

    // Maintain strict user/assistant alternation across all providers (Anthropic/Gemini/Qwen/GigaChat/OpenAI):
    // if tailSlice begins with role="user", insert a synthetic role="assistant" ACK before it.
    if (!tailSlice.isEmpty() &&
        tailSlice.first().toObject().value(QStringLiteral("role")).toString() == QLatin1String("user")) {
        out.append(QJsonObject{
            {QStringLiteral("role"), QStringLiteral("assistant")},
            {QStringLiteral("content"), QStringLiteral(
                "Принял сводку рабочего контекста, закреплённое ТЗ и реестр инженерных фактов. Продолжаю выполнение текущего шага.")}
        });
    }

    for (const QJsonValue &v : tailSlice) {
        out.append(v);
    }

    res.compacted = (out.size() < messages.size()) || forceCompact;
    res.messages = out;
    res.removedMessages = qMax(0, tailStart - bodyStart);
    res.preservedTailCount = tailSlice.size();
    res.tokensAfter = estimateBytesTokens(serializeCompact(out).size()) + qMax(0, measuredToolSchemaTokens);
    res.balancedToolPairsVerified = areToolPairsBalanced(out);
    return res;
}
