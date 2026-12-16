#include "security/AiScopedDlpReleaseVault.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonArray>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>

namespace {

qint64 effectiveNow(qint64 nowUtcMs)
{
    return nowUtcMs > 0 ? nowUtcMs : QDateTime::currentMSecsSinceEpoch();
}

QByteArray sha256Hex(const QString &text)
{
    return QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256).toHex();
}

bool isSensitiveKeyHint(const QString &keyHint)
{
    const QString k = keyHint.trimmed().toLower();
    static const QStringList kKeys = {
        QStringLiteral("url"), QStringLiteral("uri"), QStringLiteral("endpoint"),
        QStringLiteral("path"), QStringLiteral("file"), QStringLiteral("filepath"),
        QStringLiteral("source"), QStringLiteral("token"), QStringLiteral("secret"),
        QStringLiteral("password"), QStringLiteral("passwd"), QStringLiteral("api_key"),
        QStringLiteral("apikey"), QStringLiteral("credential"), QStringLiteral("auth"),
        QStringLiteral("author"), QStringLiteral("owner"), QStringLiteral("client"),
        QStringLiteral("customer"), QStringLiteral("email"), QStringLiteral("phone"),
        QStringLiteral("inn"), QStringLiteral("snils"), QStringLiteral("passport")
    };
    for (const QString &needle : kKeys) {
        if (k.contains(needle)) {
            return true;
        }
    }
    return false;
}

QStringList splitCsvRow(const QString &line, QChar sep)
{
    QStringList cells;
    QString current;
    bool inQuotes = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar ch = line.at(i);
        if (ch == QLatin1Char('"')) {
            if (inQuotes && i + 1 < line.size() && line.at(i + 1) == QLatin1Char('"')) {
                current += QLatin1Char('"');
                ++i;
            } else {
                inQuotes = !inQuotes;
            }
        } else if (ch == sep && !inQuotes) {
            cells.append(current);
            current.clear();
        } else {
            current += ch;
        }
    }
    cells.append(current);
    return cells;
}

QString quoteCsvCell(const QString &cell, QChar sep)
{
    if (cell.contains(sep) || cell.contains(QLatin1Char('"')) || cell.contains(QLatin1Char('\n'))) {
        QString escaped = cell;
        escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + escaped + QLatin1Char('"');
    }
    return cell;
}

} // namespace

QJsonObject AiScopedReleaseResult::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("ok"), ok);
    obj.insert(QStringLiteral("decision_code"), decisionCode);
    obj.insert(QStringLiteral("reason"), reason);
    obj.insert(QStringLiteral("final_release_sha256"), QString::fromLatin1(finalReleaseSha256));
    obj.insert(QStringLiteral("working_sha256"), QString::fromLatin1(workingSha256));
    obj.insert(QStringLiteral("substituted_count"), substitutedCount);
    QJsonArray rej;
    for (const QString &r : rejectedRefs) {
        rej.append(r);
    }
    obj.insert(QStringLiteral("rejected_refs"), rej);
    return obj;
}

AiScopedDlpReleaseVault::AiScopedDlpReleaseVault(const AiScopedVaultBinding &binding)
    : mBinding(binding)
{
    if (mBinding.issuedAtUtcMs <= 0) {
        mBinding.issuedAtUtcMs = effectiveNow(0);
    }
    if (mBinding.ttlMs <= 0) {
        mBinding.ttlMs = 3600LL * 1000LL;
    }
}

void AiScopedDlpReleaseVault::setBinding(const AiScopedVaultBinding &binding)
{
    mBinding = binding;
    if (mBinding.issuedAtUtcMs <= 0) {
        mBinding.issuedAtUtcMs = effectiveNow(0);
    }
    if (mBinding.ttlMs <= 0) {
        mBinding.ttlMs = 3600LL * 1000LL;
    }
}

QString AiScopedDlpReleaseVault::shortTag(const QString &input) const
{
    const QString norm = input.trimmed().isEmpty() ? QStringLiteral("default") : input.trimmed();
    return QString::fromLatin1(QCryptographicHash::hash(norm.toUtf8(), QCryptographicHash::Sha256).toHex().left(6));
}

QString AiScopedDlpReleaseVault::allocOpaqueRef(const QString &category,
                                                const QString &originalValue,
                                                qint64 nowUtcMs)
{
    if (originalValue.isEmpty()) {
        return originalValue;
    }
    const QString existingRef = mRefByOriginal.value(originalValue);
    if (!existingRef.isEmpty()) {
        return existingRef;
    }
    ++mCounter;
    const QString cleanCat = category.trimmed().isEmpty() ? QStringLiteral("SECRET") : category.trimmed().toUpper();
    const QString pTag = shortTag(mBinding.projectId);
    const QString sTag = shortTag(mBinding.sessionId);
    const QString ref = QStringLiteral("[REF:p%1:s%2:%3_%4]")
                            .arg(pTag, sTag, cleanCat, QString::number(mCounter));

    const qint64 now = effectiveNow(nowUtcMs);
    AiScopedSubstitutionEntry entry;
    entry.opaqueRef = ref;
    entry.category = cleanCat;
    entry.originalValue = originalValue;
    entry.projectId = mBinding.projectId;
    entry.sessionId = mBinding.sessionId;
    entry.expiresAtUtcMs = (mBinding.ttlMs > 0) ? (now + mBinding.ttlMs) : (now + 3600LL * 1000LL);

    mEntriesByRef.insert(ref, entry);
    mRefByOriginal.insert(originalValue, ref);
    return ref;
}

QString AiScopedDlpReleaseVault::registerSensitiveValue(const QString &category,
                                                        const QString &originalValue,
                                                        qint64 nowUtcMs)
{
    return allocOpaqueRef(category, originalValue, nowUtcMs);
}

QString AiScopedDlpReleaseVault::sanitizeText(const QString &rawText, qint64 nowUtcMs)
{
    QString out = rawText;

    // 1. Replace previously registered original literals (longest first to prevent partial overlap).
    QList<AiScopedSubstitutionEntry> sorted = mEntriesByRef.values();
    std::sort(sorted.begin(), sorted.end(), [](const AiScopedSubstitutionEntry &a, const AiScopedSubstitutionEntry &b) {
        return a.originalValue.size() > b.originalValue.size();
    });
    for (const AiScopedSubstitutionEntry &entry : sorted) {
        if (!entry.originalValue.isEmpty() && out.contains(entry.originalValue)) {
            out.replace(entry.originalValue, entry.opaqueRef);
        }
    }

    auto replaceRegex = [&](const QRegularExpression &re, const QString &category) {
        QString rebuilt;
        int lastPos = 0;
        QRegularExpressionMatchIterator it = re.globalMatch(out);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            const QString matched = m.captured(0);
            rebuilt += out.mid(lastPos, m.capturedStart(0) - lastPos);
            if (matched.startsWith(QStringLiteral("[REF:"))) {
                rebuilt += matched;
            } else {
                rebuilt += allocOpaqueRef(category, matched, nowUtcMs);
            }
            lastPos = m.capturedEnd(0);
        }
        if (lastPos > 0) {
            rebuilt += out.mid(lastPos);
            out = rebuilt;
        }
    };

    // 2. URLs (including userinfo credentials and query parameters)
    replaceRegex(QRegularExpression(QStringLiteral(R"(https?://[^\s"'<>\]\)]+)")), QStringLiteral("URL"));

    // 3. Windows drive paths, UNC paths, and POSIX sensitive paths
    replaceRegex(QRegularExpression(QStringLiteral(R"([A-Za-z]:\\[^\s"'<>\|\r\n,;]+)")), QStringLiteral("PATH"));
    replaceRegex(QRegularExpression(QStringLiteral(R"(\\\\[A-Za-z0-9_.\-]+\\[^\s"'<>\|\r\n,;]+)")), QStringLiteral("UNC_PATH"));
    replaceRegex(QRegularExpression(QStringLiteral(R"((?:^|(?<=[\s"'=:\(,]))/(?:srv|home|var|etc|opt|mnt|projects)/[^\s"'<>\]\r\n,;]+)")),
                 QStringLiteral("POSIX_PATH"));

    // 4. API tokens / bearer secrets / emails
    replaceRegex(QRegularExpression(QStringLiteral(R"(\b(?:sk-[A-Za-z0-9_\-]{8,}|ghp_[A-Za-z0-9]{10,}|Bearer\s+[A-Za-z0-9._\-]{8,})\b)")),
                 QStringLiteral("SECRET"));
    replaceRegex(QRegularExpression(QStringLiteral(R"(\b[A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,}\b)")),
                 QStringLiteral("EMAIL"));

    return out;
}

QJsonValue AiScopedDlpReleaseVault::sanitizeJsonValue(const QJsonValue &val,
                                                      const QString &keyHint,
                                                      qint64 nowUtcMs)
{
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        QJsonObject out;
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            out.insert(it.key(), sanitizeJsonValue(it.value(), it.key(), nowUtcMs));
        }
        return out;
    }
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        QJsonArray out;
        for (const QJsonValue &elem : arr) {
            out.append(sanitizeJsonValue(elem, keyHint, nowUtcMs));
        }
        return out;
    }
    if (val.isString()) {
        const QString s = val.toString();
        QString redacted = sanitizeText(s, nowUtcMs);
        if (isSensitiveKeyHint(keyHint) && !redacted.isEmpty() && !redacted.startsWith(QStringLiteral("[REF:"))) {
            redacted = allocOpaqueRef(keyHint.toUpper(), s, nowUtcMs);
        }
        return redacted;
    }
    return val;
}

QString AiScopedDlpReleaseVault::sanitizeStructuredContent(const QString &formatHint,
                                                           const QString &rawContent,
                                                           qint64 nowUtcMs)
{
    const QString fmt = formatHint.trimmed().toLower();
    if (fmt == QStringLiteral("json")) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(rawContent.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError) {
            if (doc.isObject()) {
                return QString::fromUtf8(QJsonDocument(sanitizeJsonValue(doc.object(), QString(), nowUtcMs).toObject())
                                             .toJson(QJsonDocument::Compact));
            }
            if (doc.isArray()) {
                return QString::fromUtf8(QJsonDocument(sanitizeJsonValue(doc.array(), QString(), nowUtcMs).toArray())
                                             .toJson(QJsonDocument::Compact));
            }
        }
        return sanitizeText(rawContent, nowUtcMs);
    }

    if (fmt == QStringLiteral("xml")) {
        QXmlStreamReader reader(rawContent);
        QString out;
        QXmlStreamWriter writer(&out);
        while (!reader.atEnd()) {
            const QXmlStreamReader::TokenType token = reader.readNext();
            if (token == QXmlStreamReader::StartDocument) {
                writer.writeStartDocument();
            } else if (token == QXmlStreamReader::EndDocument) {
                writer.writeEndDocument();
            } else if (token == QXmlStreamReader::StartElement) {
                const QString tag = reader.name().toString();
                writer.writeStartElement(tag);
                for (const QXmlStreamAttribute &attr : reader.attributes()) {
                    QString val = sanitizeText(attr.value().toString(), nowUtcMs);
                    if (isSensitiveKeyHint(attr.name().toString()) && !val.startsWith(QStringLiteral("[REF:"))) {
                        val = allocOpaqueRef(attr.name().toString().toUpper(), attr.value().toString(), nowUtcMs);
                    }
                    writer.writeAttribute(attr.name().toString(), val);
                }
            } else if (token == QXmlStreamReader::EndElement) {
                writer.writeEndElement();
            } else if (token == QXmlStreamReader::Characters) {
                if (!reader.isWhitespace()) {
                    writer.writeCharacters(sanitizeText(reader.text().toString(), nowUtcMs));
                }
            }
        }
        if (reader.hasError() || out.isEmpty()) {
            return sanitizeText(rawContent, nowUtcMs);
        }
        return out;
    }

    if (fmt == QStringLiteral("csv")) {
        const QStringList lines = rawContent.split(QLatin1Char('\n'));
        QStringList headers;
        QStringList outLines;
        for (int rowIdx = 0; rowIdx < lines.size(); ++rowIdx) {
            const QString line = lines.at(rowIdx);
            if (line.trimmed().isEmpty()) {
                continue;
            }
            const QStringList cells = splitCsvRow(line, QLatin1Char(','));
            if (rowIdx == 0) {
                headers = cells;
                outLines.append(line);
                continue;
            }
            QStringList maskedCells;
            for (int c = 0; c < cells.size(); ++c) {
                const QString colHeader = (c < headers.size()) ? headers.at(c) : QString();
                QString v = sanitizeText(cells.at(c), nowUtcMs);
                if (isSensitiveKeyHint(colHeader) && !v.isEmpty() && !v.startsWith(QStringLiteral("[REF:"))) {
                    v = allocOpaqueRef(colHeader.toUpper(), cells.at(c), nowUtcMs);
                }
                maskedCells.append(quoteCsvCell(v, QLatin1Char(',')));
            }
            outLines.append(maskedCells.join(QLatin1Char(',')));
        }
        return outLines.join(QLatin1Char('\n'));
    }

    return sanitizeText(rawContent, nowUtcMs);
}

QString AiScopedDlpReleaseVault::redactForContext(AiDlpConsumptionContext context,
                                                  const QString &rawText,
                                                  qint64 nowUtcMs)
{
    if (context == AiDlpConsumptionContext::ControlledLocalRelease) {
        // Never blindly pass raw text without explicit controlledRelease().
        return sanitizeText(rawText, nowUtcMs);
    }
    return sanitizeText(rawText, nowUtcMs);
}

bool AiScopedDlpReleaseVault::isRefValidFor(const QString &ref,
                                            const QString &projectId,
                                            const QString &sessionId,
                                            qint64 nowUtcMs) const
{
    const auto it = mEntriesByRef.constFind(ref);
    if (it == mEntriesByRef.constEnd()) {
        return false;
    }
    const AiScopedSubstitutionEntry &e = it.value();
    if (e.projectId != projectId || e.sessionId != sessionId) {
        return false;
    }
    const qint64 now = effectiveNow(nowUtcMs);
    if (e.expiresAtUtcMs > 0 && now > e.expiresAtUtcMs) {
        return false;
    }
    return true;
}

AiScopedReleaseResult AiScopedDlpReleaseVault::controlledRelease(const AiScopedReleaseRequest &req) const
{
    AiScopedReleaseResult res;
    res.workingSha256 = sha256Hex(req.workingText);

    if (!req.userConfirmedRelease) {
        res.ok = false;
        res.decisionCode = QStringLiteral("release_confirmation_required");
        res.reason = QStringLiteral("Controlled local release requires explicit confirmation and final hash review.");
        return res;
    }
    if (req.projectId.trimmed().isEmpty() || req.sessionId.trimmed().isEmpty()) {
        res.ok = false;
        res.decisionCode = QStringLiteral("missing_project_or_session_scope");
        res.reason = QStringLiteral("Controlled release requires active project_id and session_id.");
        return res;
    }

    static const QRegularExpression refRe(QStringLiteral(R"(\[REF:p[0-9a-f]{6}:s[0-9a-f]{6}:[A-Z0-9_]+_\d+\])"));
    QRegularExpressionMatchIterator it = refRe.globalMatch(req.workingText);
    QStringList validRefs;
    while (it.hasNext()) {
        const QString ref = it.next().captured(0);
        if (!isRefValidFor(ref, req.projectId, req.sessionId, req.nowUtcMs)) {
            if (!res.rejectedRefs.contains(ref)) {
                res.rejectedRefs.append(ref);
            }
        } else if (!validRefs.contains(ref)) {
            validRefs.append(ref);
        }
    }

    if (!res.rejectedRefs.isEmpty()) {
        res.ok = false;
        res.decisionCode = QStringLiteral("foreign_or_expired_dlp_ref");
        res.reason = QStringLiteral("Rejected foreign-project, foreign-session, unknown, or expired opaque DLP references.");
        return res;
    }

    QString restored = req.workingText;
    int substitutions = 0;
    for (const QString &ref : validRefs) {
        const AiScopedSubstitutionEntry entry = mEntriesByRef.value(ref);
        const int count = restored.count(ref);
        if (count > 0) {
            restored.replace(ref, entry.originalValue);
            substitutions += count;
        }
    }

    res.ok = true;
    res.decisionCode = QStringLiteral("controlled_release_verified");
    res.reason = QStringLiteral("All opaque DLP references verified against project/session/TTL scope and restored for local release.");
    res.releasedContent = restored;
    res.finalReleaseSha256 = sha256Hex(restored);
    res.substitutedCount = substitutions;
    return res;
}

bool AiScopedDlpReleaseVault::containsAnyOriginal(const QString &text) const
{
    for (auto it = mEntriesByRef.constBegin(); it != mEntriesByRef.constEnd(); ++it) {
        const QString &orig = it.value().originalValue;
        if (!orig.isEmpty() && text.contains(orig)) {
            return true;
        }
    }
    return false;
}
