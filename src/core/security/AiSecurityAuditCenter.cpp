#include "security/AiSecurityAuditCenter.h"
#include "security/AiPortableSecretAndSiemAdapter.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace {

QString escapeMdCell(QString s, int maxLen = 180)
{
    s.replace(QLatin1Char('\r'), QLatin1Char(' '));
    s.replace(QLatin1Char('\n'), QLatin1Char(' '));
    s.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    s = s.simplified();
    if (maxLen > 0 && s.size() > maxLen) {
        s = s.left(maxLen - 1) + QStringLiteral("…");
    }
    return s.isEmpty() ? QStringLiteral("—") : s;
}

QString formatTimestampLocal(qint64 utcMs)
{
    if (utcMs <= 0) {
        return QStringLiteral("—");
    }
    return QDateTime::fromMSecsSinceEpoch(utcMs).toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString currentOsUser()
{
    return qEnvironmentVariable("USERNAME", qEnvironmentVariable("USER", QStringLiteral("user")));
}

QString humanBytes(qint64 bytes)
{
    if (bytes < 1024) {
        return QStringLiteral("%1 Б").arg(bytes);
    }
    if (bytes < 1024 * 1024) {
        return QStringLiteral("%1 КБ").arg(QString::number(double(bytes) / 1024.0, 'f', 1));
    }
    return QStringLiteral("%1 МБ").arg(QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 2));
}

} // namespace

QJsonObject AiSecurityAuditEvent::toProtectedDetailJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("event_id"), eventId);
    obj.insert(QStringLiteral("ts_utc_ms"), timestampUtcMs);
    obj.insert(QStringLiteral("seq"), sequenceNumber);
    obj.insert(QStringLiteral("user"), user);
    obj.insert(QStringLiteral("channel"), channel);
    obj.insert(QStringLiteral("outcome"), outcome);
    obj.insert(QStringLiteral("decision_code"), decisionCode);
    obj.insert(QStringLiteral("basis"), basis);
    obj.insert(QStringLiteral("policy_version"), policyVersion);
    obj.insert(QStringLiteral("runtime_profile"), runtimeProfile);
    obj.insert(QStringLiteral("data_class"), dataClass);
    obj.insert(QStringLiteral("provider_id"), providerId);
    obj.insert(QStringLiteral("provider_name"), providerName);
    obj.insert(QStringLiteral("provider_tier"), providerTier);
    obj.insert(QStringLiteral("host"), host);
    obj.insert(QStringLiteral("model"), model);

    QJsonArray pidArr;
    for (int id : projectIds) {
        if (id > 0) {
            pidArr.append(id);
        }
    }
    obj.insert(QStringLiteral("project_ids"), pidArr);

    obj.insert(QStringLiteral("messages"), messageCount);
    obj.insert(QStringLiteral("payload_bytes"), payloadBytes);
    obj.insert(QStringLiteral("images_sent"), imagesSent);
    obj.insert(QStringLiteral("images_stripped"), imagesStripped);
    obj.insert(QStringLiteral("zdr"), zdrApplied);
    obj.insert(QStringLiteral("dlp_masked_items"), dlpMaskedOccurrences);
    obj.insert(QStringLiteral("dlp_unique_tokens"), dlpUniqueTokens);

    QJsonObject catObj;
    for (auto it = categoryCounts.constBegin(); it != categoryCounts.constEnd(); ++it) {
        catObj.insert(it.key(), it.value());
    }
    obj.insert(QStringLiteral("category_counts"), catObj);

    QJsonArray mapArr;
    for (const AiDlpMaskMappingEntry &m : maskMappings) {
        QJsonObject mo;
        mo.insert(QStringLiteral("token"), m.token);
        mo.insert(QStringLiteral("category"), m.category);
        mo.insert(QStringLiteral("occurrences"), m.occurrences);
        if (!m.original.isEmpty()) {
            // Protect local original secrets/PII with Windows DPAPI before persisting to local_details.jsonl
            mo.insert(QStringLiteral("original_protected"), AiPrivacyShield::protectSecret(m.original));
        }
        mapArr.append(mo);
    }
    obj.insert(QStringLiteral("mask_mappings"), mapArr);

    if (!outboundMaskedPreview.isEmpty()) {
        obj.insert(QStringLiteral("outbound_masked_preview"), outboundMaskedPreview);
    }
    if (!sourceFiles.isEmpty()) {
        QJsonArray fArr;
        for (const QString &sf : sourceFiles) {
            fArr.append(sf);
        }
        obj.insert(QStringLiteral("source_files"), fArr);
    }
    if (!visionManifest.isEmpty()) {
        obj.insert(QStringLiteral("vision_manifest"), visionManifest);
    }
    return obj;
}

AiSecurityAuditEvent AiSecurityAuditEvent::fromProtectedDetailJson(const QJsonObject &obj)
{
    AiSecurityAuditEvent ev;
    ev.eventId = obj.value(QStringLiteral("event_id")).toString();
    ev.timestampUtcMs = static_cast<qint64>(obj.value(QStringLiteral("ts_utc_ms")).toDouble());
    ev.sequenceNumber = static_cast<qint64>(obj.value(QStringLiteral("seq")).toDouble());
    ev.user = obj.value(QStringLiteral("user")).toString();
    ev.channel = obj.value(QStringLiteral("channel")).toString();
    ev.outcome = obj.value(QStringLiteral("outcome")).toString();
    ev.decisionCode = obj.value(QStringLiteral("decision_code")).toString();
    ev.basis = obj.value(QStringLiteral("basis")).toString();
    ev.policyVersion = obj.value(QStringLiteral("policy_version")).toString(QStringLiteral("sec-v2"));
    ev.runtimeProfile = obj.value(QStringLiteral("runtime_profile")).toString();
    ev.dataClass = obj.value(QStringLiteral("data_class")).toString();
    ev.providerId = obj.value(QStringLiteral("provider_id")).toString();
    ev.providerName = obj.value(QStringLiteral("provider_name")).toString();
    ev.providerTier = obj.value(QStringLiteral("provider_tier")).toString();
    ev.host = obj.value(QStringLiteral("host")).toString();
    ev.model = obj.value(QStringLiteral("model")).toString();

    for (const QJsonValue &pv : obj.value(QStringLiteral("project_ids")).toArray()) {
        const int pid = pv.toInt(0);
        if (pid > 0) {
            ev.projectIds.append(pid);
        }
    }

    ev.messageCount = obj.value(QStringLiteral("messages")).toInt(0);
    ev.payloadBytes = static_cast<qint64>(obj.value(QStringLiteral("payload_bytes")).toDouble());
    ev.imagesSent = obj.value(QStringLiteral("images_sent")).toInt(0);
    ev.imagesStripped = obj.value(QStringLiteral("images_stripped")).toInt(0);
    ev.zdrApplied = obj.value(QStringLiteral("zdr")).toBool(false);
    ev.dlpMaskedOccurrences = obj.value(QStringLiteral("dlp_masked_items")).toInt(0);
    ev.dlpUniqueTokens = obj.value(QStringLiteral("dlp_unique_tokens")).toInt(0);

    const QJsonObject catObj = obj.value(QStringLiteral("category_counts")).toObject();
    for (auto it = catObj.constBegin(); it != catObj.constEnd(); ++it) {
        ev.categoryCounts.insert(it.key(), it.value().toInt(0));
    }

    for (const QJsonValue &mv : obj.value(QStringLiteral("mask_mappings")).toArray()) {
        const QJsonObject mo = mv.toObject();
        AiDlpMaskMappingEntry entry;
        entry.token = mo.value(QStringLiteral("token")).toString();
        entry.category = mo.value(QStringLiteral("category")).toString();
        entry.occurrences = mo.value(QStringLiteral("occurrences")).toInt(0);
        const QString prot = mo.value(QStringLiteral("original_protected")).toString();
        if (!prot.isEmpty()) {
            entry.original = AiPrivacyShield::unprotectSecret(prot);
        }
        ev.maskMappings.append(entry);
    }

    ev.outboundMaskedPreview = obj.value(QStringLiteral("outbound_masked_preview")).toString();
    for (const QJsonValue &fv : obj.value(QStringLiteral("source_files")).toArray()) {
        ev.sourceFiles.append(fv.toString());
    }
    ev.visionManifest = obj.value(QStringLiteral("vision_manifest")).toObject();
    return ev;
}

AiSecurityAuditCenter &AiSecurityAuditCenter::instance()
{
    static AiSecurityAuditCenter inst;
    return inst;
}

QString AiSecurityAuditCenter::effectiveRootDirLocked() const
{
    if (!mRootDirOverride.trimmed().isEmpty()) {
        return mRootDirOverride;
    }
    return QFileInfo(AiPrivacyShield::auditLogPath()).absolutePath() + QStringLiteral("/security_audit");
}

QString AiSecurityAuditCenter::detailsPathLocked() const
{
    return effectiveRootDirLocked() + QStringLiteral("/local_details.jsonl");
}

QString AiSecurityAuditCenter::auditRootDir() const
{
    QMutexLocker lk(&mMutex);
    return effectiveRootDirLocked();
}

void AiSecurityAuditCenter::setAuditRootDirOverride(const QString &dirPath)
{
    QMutexLocker lk(&mMutex);
    mRootDirOverride = dirPath.trimmed();
    mHasCachedEvents = false;
    mCachedAllEvents.clear();
    mCachedRootDir.clear();
    mCachedJournal.reset();
    mCachedJournalDir.clear();
    mCachedActiveJournalSize = -1;
    mCachedActiveJournalMtimeMs = -1;
    ++mGeneration;
}

quint64 AiSecurityAuditCenter::generation() const
{
    QMutexLocker lk(&mMutex);
    return mGeneration;
}

AiJournalAppendResult AiSecurityAuditCenter::recordEvent(const AiSecurityAuditEvent &evInput)
{
    QMutexLocker lk(&mMutex);

    AiSecurityAuditEvent ev = evInput;
    if (ev.eventId.trimmed().isEmpty()) {
        ev.eventId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    if (ev.timestampUtcMs <= 0) {
        ev.timestampUtcMs = QDateTime::currentMSecsSinceEpoch();
    }
    if (ev.user.trimmed().isEmpty()) {
        ev.user = currentOsUser();
    }
    if (ev.runtimeProfile.trimmed().isEmpty()) {
        ev.runtimeProfile = AiPrivacyShield::runtimeProfileName(AiPrivacyShield::runtimeProfile());
    }
    if (ev.policyVersion.trimmed().isEmpty()) {
        ev.policyVersion = QStringLiteral("sec-v2");
    }
    if (ev.dataClass.trimmed().isEmpty()) {
        ev.dataClass = QStringLiteral("internal");
    }
    if (ev.categoryCounts.isEmpty() && !ev.maskMappings.isEmpty()) {
        for (const AiDlpMaskMappingEntry &m : ev.maskMappings) {
            const int cnt = m.occurrences > 0 ? m.occurrences : 1;
            ev.categoryCounts[m.category] = ev.categoryCounts.value(m.category, 0) + cnt;
        }
    }

    const QString root = effectiveRootDirLocked();
    QDir().mkpath(root);

    // 1. Append strictly payload-free metadata decision into tamper-evident SHA-256 chain (SEC08).
    // Reuse the in-memory journal instance (validated against active file stat) so every send
    // does not synchronously re-parse all rotated JSONL segments on the GUI thread.
    const QString decisionsDir = root + QStringLiteral("/decisions");
    const QString activeJournalFile = decisionsDir + QStringLiteral("/decision_journal.jsonl");
    const QFileInfo activeFiBefore(activeJournalFile);
    const qint64 curJSize = activeFiBefore.exists() ? activeFiBefore.size() : -1;
    const qint64 curJMtime = activeFiBefore.exists() ? activeFiBefore.lastModified().toMSecsSinceEpoch() : -1;
    if (!mCachedJournal || mCachedJournalDir != decisionsDir ||
        mCachedActiveJournalSize != curJSize || mCachedActiveJournalMtimeMs != curJMtime) {
        mCachedJournal = std::make_unique<AiSecurityDecisionJournal>(decisionsDir, 500);
        mCachedJournalDir = decisionsDir;
    }
    const QString basisLine = ev.decisionCode.isEmpty()
        ? ev.basis
        : QStringLiteral("%1: %2").arg(ev.decisionCode, ev.basis);
    const AiJournalAppendResult jRes = mCachedJournal->recordDecision({
        ev.eventId,
        QStringLiteral("%1:%2").arg(ev.channel.isEmpty() ? QStringLiteral("chat") : ev.channel,
                                   ev.providerId.isEmpty() ? QStringLiteral("local") : ev.providerId),
        basisLine,
        ev.policyVersion,
        ev.dataClass,
        ev.outcome.isEmpty() ? QStringLiteral("allowed") : ev.outcome,
        ev.channel.isEmpty() ? QStringLiteral("chat") : ev.channel,
        ev.timestampUtcMs
    });
    const QFileInfo activeFiAfter(activeJournalFile);
    mCachedActiveJournalSize = activeFiAfter.exists() ? activeFiAfter.size() : -1;
    mCachedActiveJournalMtimeMs = activeFiAfter.exists() ? activeFiAfter.lastModified().toMSecsSinceEpoch() : -1;

    if (jRes.duplicate) {
        return jRes;
    }
    if (jRes.ok) {
        ev.sequenceNumber = jRes.record.sequenceNumber;
    }

    // 2. Append rich DPAPI-protected local inspection entry
    const QString dPath = detailsPathLocked();
    constexpr qint64 kMaxDetailBytes = 10 * 1024 * 1024;
    bool rotated = false;
    if (QFileInfo::exists(dPath) && QFileInfo(dPath).size() >= kMaxDetailBytes) {
        const QString prev = dPath + QStringLiteral(".prev");
        QFile::remove(prev);
        QFile::rename(dPath, prev);
        rotated = true;
    }

    QFile df(dPath);
    if (df.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        df.write(QJsonDocument(ev.toProtectedDetailJson()).toJson(QJsonDocument::Compact));
        df.write("\n");
        df.close();
    }

    ++mGeneration;
    if (!rotated && mHasCachedEvents && mCachedRootDir == root) {
        const QFileInfo fi(dPath);
        mCachedAllEvents.append(ev);
        mCachedGeneration = mGeneration;
        mCachedFileSize = fi.exists() ? fi.size() : -1;
        mCachedFileMtimeMs = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1;
    } else {
        mHasCachedEvents = false;
        mCachedAllEvents.clear();
    }
    return jRes;
}

QList<AiSecurityAuditEvent> AiSecurityAuditCenter::loadAllUnlocked() const
{
    const QString root = effectiveRootDirLocked();
    const QString dPath = detailsPathLocked();
    const QString prevPath = dPath + QStringLiteral(".prev");
    const QFileInfo fi(dPath);
    const QFileInfo prevFi(prevPath);
    const qint64 curSize = fi.exists() ? fi.size() : -1;
    const qint64 curMtime = fi.exists() ? fi.lastModified().toMSecsSinceEpoch() : -1;
    const qint64 prevSize = prevFi.exists() ? prevFi.size() : -1;

    if (mHasCachedEvents && mCachedRootDir == root && mCachedGeneration == mGeneration &&
        mCachedFileSize == curSize && mCachedFileMtimeMs == curMtime && mCachedPrevFileSize == prevSize) {
        return mCachedAllEvents;
    }

    QList<AiSecurityAuditEvent> out;
    for (const QString &p : {prevPath, dPath}) {
        QFile f(p);
        if (!f.open(QIODevice::ReadOnly)) {
            continue;
        }
        while (!f.atEnd()) {
            const QByteArray line = f.readLine().trimmed();
            if (line.isEmpty()) {
                continue;
            }
            const QJsonDocument doc = QJsonDocument::fromJson(line);
            if (doc.isObject()) {
                out.append(AiSecurityAuditEvent::fromProtectedDetailJson(doc.object()));
            }
        }
    }

    mCachedRootDir = root;
    mCachedGeneration = mGeneration;
    mCachedFileSize = curSize;
    mCachedFileMtimeMs = curMtime;
    mCachedPrevFileSize = prevSize;
    mCachedAllEvents = out;
    mHasCachedEvents = true;
    return out;
}

bool AiSecurityAuditCenter::matchesFilter(const AiSecurityAuditEvent &ev, const AiSecurityAuditFilter &filter) const
{
    if (filter.fromUtcMs > 0 && ev.timestampUtcMs < filter.fromUtcMs) {
        return false;
    }
    if (filter.toUtcMs > 0 && ev.timestampUtcMs > filter.toUtcMs) {
        return false;
    }
    if (!filter.channel.trimmed().isEmpty() && ev.channel.compare(filter.channel.trimmed(), Qt::CaseInsensitive) != 0) {
        return false;
    }
    if (!filter.outcome.trimmed().isEmpty() && ev.outcome.compare(filter.outcome.trimmed(), Qt::CaseInsensitive) != 0) {
        return false;
    }
    if (!filter.searchText.trimmed().isEmpty()) {
        const QString needle = filter.searchText.trimmed();
        bool found = ev.providerName.contains(needle, Qt::CaseInsensitive)
                     || ev.providerId.contains(needle, Qt::CaseInsensitive)
                     || ev.host.contains(needle, Qt::CaseInsensitive)
                     || ev.model.contains(needle, Qt::CaseInsensitive)
                     || ev.basis.contains(needle, Qt::CaseInsensitive)
                     || ev.decisionCode.contains(needle, Qt::CaseInsensitive)
                     || ev.outboundMaskedPreview.contains(needle, Qt::CaseInsensitive);
        if (!found) {
            for (const QString &sf : ev.sourceFiles) {
                if (sf.contains(needle, Qt::CaseInsensitive)) {
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            for (const AiDlpMaskMappingEntry &m : ev.maskMappings) {
                if (m.token.contains(needle, Qt::CaseInsensitive)
                    || m.category.contains(needle, Qt::CaseInsensitive)
                    || m.original.contains(needle, Qt::CaseInsensitive)) {
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

QList<AiSecurityAuditEvent> AiSecurityAuditCenter::loadEvents(const AiSecurityAuditFilter &filter) const
{
    QMutexLocker lk(&mMutex);
    const QList<AiSecurityAuditEvent> all = loadAllUnlocked();
    QList<AiSecurityAuditEvent> filtered;
    for (const AiSecurityAuditEvent &ev : all) {
        if (matchesFilter(ev, filter)) {
            filtered.append(ev);
        }
    }
    return filtered;
}

AiJournalIntegrityReport AiSecurityAuditCenter::verifyDecisionChain() const
{
    QMutexLocker lk(&mMutex);
    const AiSecurityDecisionJournal journal(effectiveRootDirLocked() + QStringLiteral("/decisions"), 500);
    return journal.verifyChainIntegrity();
}

AiSecurityAuditSummary AiSecurityAuditCenter::computeSummary(const AiSecurityAuditFilter &filter) const
{
    QMutexLocker lk(&mMutex);
    const QList<AiSecurityAuditEvent> all = loadAllUnlocked();
    AiSecurityAuditSummary s;
    QSet<QString> uniqueTokens;
    for (const AiSecurityAuditEvent &ev : all) {
        if (!matchesFilter(ev, filter)) {
            continue;
        }
        ++s.totalEvents;
        if (ev.outcome == QLatin1String("blocked") || ev.outcome == QLatin1String("revoked")) {
            ++s.blockedCount;
        } else if (ev.outcome == QLatin1String("released")) {
            ++s.releasedCount;
        } else {
            ++s.allowedCount;
        }
        s.totalMaskedOccurrences += ev.dlpMaskedOccurrences;
        s.totalImagesSent += ev.imagesSent;
        s.totalImagesStripped += ev.imagesStripped;
        s.totalPayloadBytes += ev.payloadBytes;

        for (auto it = ev.categoryCounts.constBegin(); it != ev.categoryCounts.constEnd(); ++it) {
            s.categoryOccurrences[it.key()] = s.categoryOccurrences.value(it.key(), 0) + it.value();
        }
        for (const AiDlpMaskMappingEntry &m : ev.maskMappings) {
            uniqueTokens.insert(m.token + QLatin1Char('|') + m.original);
        }
    }
    s.totalUniqueTokens = uniqueTokens.size();
    const AiSecurityDecisionJournal journal(effectiveRootDirLocked() + QStringLiteral("/decisions"), 500);
    s.chainIntegrity = journal.verifyChainIntegrity();
    return s;
}

QString AiSecurityAuditCenter::channelDisplayNameRu(const QString &channel)
{
    const QString c = channel.trimmed().toLower();
    if (c == QLatin1String("chat")) return QStringLiteral("Чат ИИ");
    if (c == QLatin1String("helper")) return QStringLiteral("Вспомогательная модель");
    if (c == QLatin1String("compaction")) return QStringLiteral("Сжатие контекста");
    if (c == QLatin1String("web_search")) return QStringLiteral("Веб-поиск");
    if (c == QLatin1String("web_fetch")) return QStringLiteral("Чтение веб-страницы");
    if (c == QLatin1String("mcp_bridge")) return QStringLiteral("MCP-мост");
    if (c == QLatin1String("link_guard")) return QStringLiteral("Перехват ссылок");
    if (c == QLatin1String("formula_guard")) return QStringLiteral("Защита формул Excel");
    if (c == QLatin1String("vision_gate")) return QStringLiteral("Фильтр изображений Vision");
    if (c == QLatin1String("llm")) return QStringLiteral("Запрос к LLM");
    if (c == QLatin1String("web")) return QStringLiteral("Веб-запрос");
    return channel.isEmpty() ? QStringLiteral("Прочее") : channel;
}

QString AiSecurityAuditCenter::outcomeDisplayNameRu(const QString &outcome)
{
    const QString o = outcome.trimmed().toLower();
    if (o == QLatin1String("allowed")) return QStringLiteral("Разрешено");
    if (o == QLatin1String("blocked")) return QStringLiteral("Заблокировано");
    if (o == QLatin1String("released")) return QStringLiteral("Контролируемый выпуск");
    if (o == QLatin1String("revoked")) return QStringLiteral("Отозвано");
    return outcome;
}

QString AiSecurityAuditCenter::generateMarkdownReport(const AiSecurityAuditReportOptions &opts) const
{
    const QList<AiSecurityAuditEvent> events = loadEvents(opts.filter);
    const AiSecurityAuditSummary summary = computeSummary(opts.filter);
    return generateMarkdownReport(events, summary, opts);
}

QString AiSecurityAuditCenter::generateMarkdownReport(const QList<AiSecurityAuditEvent> &events,
                                                      const AiSecurityAuditSummary &summary,
                                                      const AiSecurityAuditReportOptions &opts) const
{

    QStringList md;
    md << QStringLiteral("# Отчёт аудита информационной безопасности AiCore");
    md << QString();
    md << QStringLiteral("- **Сформирован:** %1")
              .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    md << QStringLiteral("- **Пользователь ОС:** `%1`").arg(currentOsUser());
    md << QStringLiteral("- **Активный режим выполнения:** `%1`")
              .arg(AiPrivacyShield::runtimeProfileName(AiPrivacyShield::runtimeProfile()));
    md << QStringLiteral("- **Целостность журнала решений (SHA-256, SEC08):** %1 (проверено записей: %2, сегментов: %3)")
              .arg(summary.chainIntegrity.valid
                       ? QStringLiteral("ПОДТВЕРЖДЕНА")
                       : QStringLiteral("НАРУШЕНИЕ (%1)").arg(summary.chainIntegrity.reason))
              .arg(summary.chainIntegrity.verifiedRecordCount)
              .arg(summary.chainIntegrity.rotatedSegmentCount);
    if (opts.includeMaskDecryptionTable) {
        md << QStringLiteral("- **Режим отчёта:** Локальный полный отчёт ИБ (содержит таблицу расшифровки «исходное значение → токен»; для пересылки вовне снимите флажок расшифровки).");
    } else {
        md << QStringLiteral("- **Режим отчёта:** Обезличенный отчёт (открытые исходные значения ПДн и секретов исключены).");
    }
    md << QString();

    md << QStringLiteral("## 1. Сводные показатели");
    md << QString();
    md << QStringLiteral("| Показатель | Значение |");
    md << QStringLiteral("|---|---:|");
    md << QStringLiteral("| Всего событий | %1 |").arg(summary.totalEvents);
    md << QStringLiteral("| Разрешено | %1 |").arg(summary.allowedCount);
    md << QStringLiteral("| Заблокировано | %1 |").arg(summary.blockedCount);
    md << QStringLiteral("| Контролируемых выпусков | %1 |").arg(summary.releasedCount);
    md << QStringLiteral("| Замаскировано фрагментов (DLP) | %1 |").arg(summary.totalMaskedOccurrences);
    md << QStringLiteral("| Уникальных замаскированных элементов | %1 |").arg(summary.totalUniqueTokens);
    md << QStringLiteral("| Скрыто изображений (Vision) | %1 |").arg(summary.totalImagesStripped);
    md << QStringLiteral("| Передано изображений (Vision) | %1 |").arg(summary.totalImagesSent);
    md << QStringLiteral("| Суммарный объём переданных пакетов | %1 |").arg(humanBytes(summary.totalPayloadBytes));
    md << QString();

    if (events.isEmpty()) {
        md << QStringLiteral("> Событий по заданному фильтру пока не зафиксировано.");
        return md.join(QLatin1Char('\n')) + QLatin1Char('\n');
    }

    // 2. Provider breakdown
    struct ProviderAgg {
        QString label;
        QString host;
        QString tier;
        int total = 0;
        int blocked = 0;
        int dlpHits = 0;
        qint64 bytes = 0;
    };
    QMap<QString, ProviderAgg> byProvider;
    for (const AiSecurityAuditEvent &ev : events) {
        const QString key = QStringLiteral("%1|%2|%3").arg(ev.providerName, ev.host, ev.providerTier);
        auto &agg = byProvider[key];
        agg.label = !ev.providerName.isEmpty() ? ev.providerName
                  : (!ev.providerId.isEmpty() ? ev.providerId : QStringLiteral("Локальный / внутренний"));
        agg.host = ev.host.isEmpty() ? QStringLiteral("localhost") : ev.host;
        agg.tier = ev.providerTier.isEmpty() ? QStringLiteral("local") : ev.providerTier;
        ++agg.total;
        if (ev.outcome == QLatin1String("blocked") || ev.outcome == QLatin1String("revoked")) {
            ++agg.blocked;
        }
        agg.dlpHits += ev.dlpMaskedOccurrences;
        agg.bytes += ev.payloadBytes;
    }

    md << QStringLiteral("## 2. Сводка по контурам и провайдерам");
    md << QString();
    md << QStringLiteral("| Провайдер / профиль | Хост | Уровень доверия | Событий | Блокировок | Масок DLP | Объём |");
    md << QStringLiteral("|---|---|---|---:|---:|---:|---:|");
    for (auto it = byProvider.constBegin(); it != byProvider.constEnd(); ++it) {
        const ProviderAgg &a = it.value();
        md << QStringLiteral("| %1 | `%2` | `%3` | %4 | %5 | %6 | %7 |")
                  .arg(escapeMdCell(a.label),
                       escapeMdCell(a.host),
                       escapeMdCell(a.tier))
                  .arg(a.total)
                  .arg(a.blocked)
                  .arg(a.dlpHits)
                  .arg(humanBytes(a.bytes));
    }
    md << QString();

    // 3. DLP category breakdown & masking table
    struct MaskAgg {
        QString token;
        QString category;
        QString original;
        int count = 0;
    };
    QMap<QString, MaskAgg> maskTable;
    QMap<QString, int> categoryUniqueCount;
    for (const AiSecurityAuditEvent &ev : events) {
        for (const AiDlpMaskMappingEntry &m : ev.maskMappings) {
            const QString k = m.token + QLatin1Char('|') + m.category + QLatin1Char('|')
                              + (opts.includeMaskDecryptionTable ? m.original : QString());
            auto &entry = maskTable[k];
            if (entry.token.isEmpty()) {
                entry.token = m.token;
                entry.category = m.category;
                entry.original = m.original;
                categoryUniqueCount[m.category] = categoryUniqueCount.value(m.category, 0) + 1;
            }
            entry.count += qMax(1, m.occurrences);
        }
    }

    md << QStringLiteral("## 3. Сводка DLP-маскировки");
    md << QString();
    if (summary.categoryOccurrences.isEmpty() && maskTable.isEmpty()) {
        md << QStringLiteral("Срабатываний DLP-маскировки в выбранных событиях нет.");
    } else {
        md << QStringLiteral("| Категория | Замен (всего) | Уникальных токенов |");
        md << QStringLiteral("|---|---:|---:|");
        QSet<QString> allCats;
        for (const QString &c : summary.categoryOccurrences.keys()) allCats.insert(c);
        for (const QString &c : categoryUniqueCount.keys()) allCats.insert(c);
        QStringList sortedCats = allCats.values();
        sortedCats.sort();
        for (const QString &cat : sortedCats) {
            md << QStringLiteral("| `%1` | %2 | %3 |")
                      .arg(escapeMdCell(cat))
                      .arg(summary.categoryOccurrences.value(cat, 0))
                      .arg(categoryUniqueCount.value(cat, 0));
        }
        md << QString();

        if (!maskTable.isEmpty()) {
            md << QStringLiteral("### Таблица замен DLP");
            md << QString();
            if (opts.includeMaskDecryptionTable) {
                md << QStringLiteral("| Токен в облако | Категория | Исходное значение | Срабатываний |");
                md << QStringLiteral("|---|---|---|---:|");
                for (auto it = maskTable.constBegin(); it != maskTable.constEnd(); ++it) {
                    const MaskAgg &m = it.value();
                    md << QStringLiteral("| `%1` | `%2` | %3 | %4 |")
                              .arg(escapeMdCell(m.token),
                                   escapeMdCell(m.category),
                                   escapeMdCell(m.original, 140))
                              .arg(m.count);
                }
            } else {
                md << QStringLiteral("| Токен в облако | Категория | Срабатываний |");
                md << QStringLiteral("|---|---|---:|");
                for (auto it = maskTable.constBegin(); it != maskTable.constEnd(); ++it) {
                    const MaskAgg &m = it.value();
                    md << QStringLiteral("| `%1` | `%2` | %3 |")
                              .arg(escapeMdCell(m.token),
                                   escapeMdCell(m.category))
                              .arg(m.count);
                }
            }
        }
    }
    md << QString();

    // 4. Blocked actions section
    QList<AiSecurityAuditEvent> blockedEvents;
    for (const AiSecurityAuditEvent &ev : events) {
        if (ev.outcome == QLatin1String("blocked") || ev.outcome == QLatin1String("revoked")) {
            blockedEvents.append(ev);
        }
    }
    md << QStringLiteral("## 4. Заблокированные операции и срабатывания политик (%1)").arg(blockedEvents.size());
    md << QString();
    if (blockedEvents.isEmpty()) {
        md << QStringLiteral("Блокировок за выбранный период не зафиксировано.");
    } else {
        md << QStringLiteral("| Время | Канал | Провайдер / Цель | Код | Основание |");
        md << QStringLiteral("|---|---|---|---|---|");
        const int maxBlockedRows = qMax(100, opts.maxDetailedEvents);
        const int startIdx = qMax(0, blockedEvents.size() - maxBlockedRows);
        for (int bi = blockedEvents.size() - 1; bi >= startIdx; --bi) {
            const AiSecurityAuditEvent &ev = blockedEvents.at(bi);
            const QString target = !ev.providerName.isEmpty() ? ev.providerName : ev.host;
            md << QStringLiteral("| %1 | %2 | %3 | `%4` | %5 |")
                      .arg(formatTimestampLocal(ev.timestampUtcMs),
                           escapeMdCell(channelDisplayNameRu(ev.channel)),
                           escapeMdCell(target),
                           escapeMdCell(ev.decisionCode),
                           escapeMdCell(ev.basis, 220));
        }
        if (blockedEvents.size() > maxBlockedRows) {
            md << QString();
            md << QStringLiteral("_Показаны последние %1 из %2 блокировок (полный журнал доступен в таблице событий и при экспорте SIEM)._")
                      .arg(maxBlockedRows)
                      .arg(blockedEvents.size());
        }
    }
    md << QString();

    // 5. Chronological details (newest first, capped by maxDetailedEvents)
    md << QStringLiteral("## 5. Детальный журнал обращений");
    md << QString();
    const int limit = qMax(1, opts.maxDetailedEvents);
    int shown = 0;
    for (int i = events.size() - 1; i >= 0 && shown < limit; --i, ++shown) {
        const AiSecurityAuditEvent &ev = events.at(i);
        md << QStringLiteral("### #%1 · %2 · %3 · **%4**")
                  .arg(ev.sequenceNumber > 0 ? QString::number(ev.sequenceNumber) : QString::number(i + 1),
                       formatTimestampLocal(ev.timestampUtcMs),
                       channelDisplayNameRu(ev.channel),
                       outcomeDisplayNameRu(ev.outcome));
        md << QString();
        md << QStringLiteral("- **ID события:** `%1` | **Профиль:** `%2` | **Версия правил:** `%3`")
                  .arg(ev.eventId, ev.runtimeProfile, ev.policyVersion);
        md << QStringLiteral("- **Контур / модель:** %1 (`%2`, `%3`, хост `%4`) | **ZDR:** %5")
                  .arg(escapeMdCell(ev.providerName),
                       ev.providerTier.isEmpty() ? QStringLiteral("local") : ev.providerTier,
                       ev.model.isEmpty() ? QStringLiteral("—") : ev.model,
                       ev.host.isEmpty() ? QStringLiteral("localhost") : ev.host,
                       ev.zdrApplied ? QStringLiteral("вкл.") : QStringLiteral("выкл."));
        md << QStringLiteral("- **Объём передачи:** %1 (%2 сообщ.) | **DLP-масок:** %3 (уник. %4) | **Vision (отпр./скрыто):** %5 / %6")
                  .arg(humanBytes(ev.payloadBytes))
                  .arg(ev.messageCount)
                  .arg(ev.dlpMaskedOccurrences)
                  .arg(ev.dlpUniqueTokens)
                  .arg(ev.imagesSent)
                  .arg(ev.imagesStripped);
        if (!ev.projectIds.isEmpty()) {
            QStringList pids;
            for (int pid : ev.projectIds) pids << QString::number(pid);
            md << QStringLiteral("- **Проекты:** %1").arg(pids.join(QStringLiteral(", ")));
        }
        if (!ev.sourceFiles.isEmpty()) {
            md << QStringLiteral("- **Файлы:** %1").arg(ev.sourceFiles.join(QStringLiteral(", ")));
        }
        if (!ev.basis.isEmpty()) {
            md << QStringLiteral("- **Основание решения:** %1").arg(ev.basis);
        }
        if (!ev.maskMappings.isEmpty()) {
            QStringList tokensSummary;
            for (const AiDlpMaskMappingEntry &m : ev.maskMappings) {
                if (opts.includeMaskDecryptionTable && !m.original.isEmpty()) {
                    tokensSummary << QStringLiteral("`%1` (`%2`: «%3», %4×)")
                                         .arg(m.token, m.category, escapeMdCell(m.original, 80))
                                         .arg(qMax(1, m.occurrences));
                } else {
                    tokensSummary << QStringLiteral("`%1` (`%2`, %3×)")
                                         .arg(m.token, m.category)
                                         .arg(qMax(1, m.occurrences));
                }
            }
            md << QStringLiteral("- **Применённые маски:** %1").arg(tokensSummary.join(QStringLiteral("; ")));
        }
        if (!ev.visionManifest.isEmpty()) {
            md << QStringLiteral("- **Vision-манифест:** `%1`")
                      .arg(QString::fromUtf8(QJsonDocument(ev.visionManifest).toJson(QJsonDocument::Compact)));
        }
        if (opts.includeOutboundPreviews && !ev.outboundMaskedPreview.trimmed().isEmpty()) {
            md << QString();
            md << QStringLiteral("<details><summary>Обезличенное содержимое отправки (%1)</summary>")
                      .arg(humanBytes(ev.payloadBytes));
            md << QString();
            md << QStringLiteral("```text");
            md << ev.outboundMaskedPreview.trimmed();
            md << QStringLiteral("```");
            md << QString();
            md << QStringLiteral("</details>");
        }
        md << QString();
    }

    return md.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

bool AiSecurityAuditCenter::exportMarkdownReport(const QString &filePath,
                                                 const AiSecurityAuditReportOptions &opts,
                                                 QString *errOut) const
{
    const QString md = generateMarkdownReport(opts);
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (errOut) {
            *errOut = QStringLiteral("Не удалось открыть файл для записи отчёта: %1").arg(filePath);
        }
        return false;
    }
    f.write(md.toUtf8());
    return true;
}

bool AiSecurityAuditCenter::exportSiemBundle(const QString &filePath, bool cefFormat, QString *errOut) const
{
    QList<AiDecisionJournalRecord> records;
    {
        QMutexLocker lk(&mMutex);
        const AiSecurityDecisionJournal journal(effectiveRootDirLocked() + QStringLiteral("/decisions"), 500);
        records = journal.loadAllRecords();
    }

    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (errOut) {
            *errOut = QStringLiteral("Не удалось открыть файл для экспорта SIEM: %1").arg(filePath);
        }
        return false;
    }

    if (cefFormat) {
        for (const AiDecisionJournalRecord &rec : records) {
            f.write(AiPortableSecretAndSiemAdapter::formatCefEvent(rec).toUtf8());
            f.write("\n");
        }
    } else {
        QJsonArray arr;
        for (const AiDecisionJournalRecord &rec : records) {
            arr.append(AiPortableSecretAndSiemAdapter::formatOcsfJsonEvent(rec));
        }
        QJsonObject bundle;
        bundle.insert(QStringLiteral("schema"), QStringLiteral("ocsf_security_audit_v1"));
        bundle.insert(QStringLiteral("payload_included"), false);
        bundle.insert(QStringLiteral("exported_at_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        bundle.insert(QStringLiteral("event_count"), arr.size());
        bundle.insert(QStringLiteral("events"), arr);
        f.write(QJsonDocument(bundle).toJson(QJsonDocument::Indented));
    }
    return true;
}

QString AiSecurityAuditCenter::buildMaskedMessagesPreview(const QJsonArray &maskedMessages, int maxChars)
{
    QStringList lines;
    int imgCount = 0;
    for (const QJsonValue &mv : maskedMessages) {
        const QJsonObject mo = mv.toObject();
        const QString role = mo.value(QStringLiteral("role")).toString();
        const QJsonValue contentVal = mo.value(QStringLiteral("content"));
        if (role == QLatin1String("system") && contentVal.isString() && contentVal.toString().size() > 600) {
            lines << QStringLiteral("[system]: <системный промпт %1 симв.>")
                         .arg(contentVal.toString().size());
            continue;
        }
        QString textPart;
        if (contentVal.isString()) {
            textPart = contentVal.toString();
        } else if (contentVal.isArray()) {
            QStringList chunks;
            for (const QJsonValue &pv : contentVal.toArray()) {
                const QJsonObject po = pv.toObject();
                const QString pt = po.value(QStringLiteral("type")).toString();
                if (pt == QLatin1String("image_url")) {
                    ++imgCount;
                    chunks << QStringLiteral("[ИЗОБРАЖЕНИЕ #%1]").arg(imgCount);
                } else if (po.contains(QStringLiteral("text"))) {
                    chunks << po.value(QStringLiteral("text")).toString();
                }
            }
            textPart = chunks.join(QLatin1Char(' '));
        }

        const QJsonArray toolCalls = mo.value(QStringLiteral("tool_calls")).toArray();
        if (!toolCalls.isEmpty()) {
            QStringList tcNames;
            for (const QJsonValue &tcv : toolCalls) {
                const QJsonObject fn = tcv.toObject().value(QStringLiteral("function")).toObject();
                tcNames << QStringLiteral("%1(%2)").arg(
                    fn.value(QStringLiteral("name")).toString(),
                    fn.value(QStringLiteral("arguments")).toString().left(160));
            }
            textPart = (textPart.isEmpty() ? QString() : textPart + QLatin1Char(' '))
                     + QStringLiteral("[tool_calls: ") + tcNames.join(QStringLiteral(", ")) + QLatin1Char(']');
        }
        if (!textPart.trimmed().isEmpty()) {
            lines << QStringLiteral("[%1]: %2").arg(role, textPart.left(800));
        }
    }

    QString joined = lines.join(QLatin1Char('\n'));
    if (maxChars > 0 && joined.size() > maxChars) {
        joined = joined.left(maxChars - 16) + QStringLiteral("\n…(обрезано)");
    }
    return joined;
}
