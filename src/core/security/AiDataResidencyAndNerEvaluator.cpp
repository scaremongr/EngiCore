#include "security/AiDataResidencyAndNerEvaluator.h"

#include <QHash>
#include <QRegularExpression>
#include <QSet>

namespace {

const QSet<QString> &knownResidencyZones()
{
    static const QSet<QString> zones = {
        QStringLiteral("RU-LOCAL"),
        QStringLiteral("CORP-ONPREM"),
        QStringLiteral("EU-CENTRAL"),
        QStringLiteral("US-EAST"),
        QStringLiteral("AIRGAPPED-LOCAL")
    };
    return zones;
}

void collectMatches(const QString &text,
                    const QRegularExpression &re,
                    AiNerCategory cat,
                    QList<AiNerMatch> &out,
                    QSet<QString> &seenSpanKeys,
                    int captureGroup = 0)
{
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString captured = m.captured(captureGroup).trimmed();
        if (captured.isEmpty()) {
            continue;
        }
        const int start = static_cast<int>(m.capturedStart(captureGroup));
        const int len = static_cast<int>(m.capturedLength(captureGroup));
        const QString spanKey = QStringLiteral("%1:%2:%3").arg(static_cast<int>(cat)).arg(start).arg(captured);
        if (seenSpanKeys.contains(spanKey)) {
            continue;
        }
        seenSpanKeys.insert(spanKey);
        out.append({cat, captured, start, len});
    }
}

} // namespace

QJsonObject AiResidencyTransferDecision::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("allowed"), allowed);
    obj.insert(QStringLiteral("decision_code"), decisionCode);
    obj.insert(QStringLiteral("reason"), reason);
    obj.insert(QStringLiteral("locale_ignored_for_policy"), localeIgnoredForPolicy);
    return obj;
}

QJsonObject AiNerCategoryMetrics::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("category"), AiDataResidencyAndNerEvaluator::categoryToString(category));
    obj.insert(QStringLiteral("true_positives"), truePositives);
    obj.insert(QStringLiteral("false_negatives_misses"), falseNegatives);
    obj.insert(QStringLiteral("false_positives"), falsePositives);
    obj.insert(QStringLiteral("precision"), precision);
    obj.insert(QStringLiteral("recall"), recall);
    QJsonArray missedArr;
    for (const QString &s : missedExamples) {
        missedArr.append(s);
    }
    QJsonArray fpArr;
    for (const QString &s : falsePositiveExamples) {
        fpArr.append(s);
    }
    obj.insert(QStringLiteral("missed_examples"), missedArr);
    obj.insert(QStringLiteral("false_positive_examples"), fpArr);
    return obj;
}

QJsonObject AiNerCorpusEvaluationReport::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("total_samples"), totalSamples);
    obj.insert(QStringLiteral("macro_precision"), macroPrecision);
    obj.insert(QStringLiteral("macro_recall"), macroRecall);
    QJsonArray cats;
    for (const AiNerCategoryMetrics &m : perCategory) {
        cats.append(m.toJson());
    }
    obj.insert(QStringLiteral("categories"), cats);
    return obj;
}

QString AiDataResidencyAndNerEvaluator::categoryToString(AiNerCategory c)
{
    switch (c) {
    case AiNerCategory::Pii: return QStringLiteral("PII");
    case AiNerCategory::Secret: return QStringLiteral("SECRET");
    case AiNerCategory::Coordinate: return QStringLiteral("COORDINATE");
    case AiNerCategory::ProjectMark: return QStringLiteral("PROJECT_MARK");
    }
    return QStringLiteral("PII");
}

AiResidencyTransferDecision AiDataResidencyAndNerEvaluator::evaluateTransferResidency(
    const AiResidencyTransferRequest &req,
    const AiResidencyPolicyProfile &policy)
{
    // Note: req.uiLanguage and req.documentCountryStandard are intentionally NEVER consulted
    // when deciding data residency eligibility or external transfer policy (SEC09).
    Q_UNUSED(req.uiLanguage);
    Q_UNUSED(req.documentCountryStandard);

    AiResidencyTransferDecision dec;
    dec.localeIgnoredForPolicy = true;

    const QString normZone = req.providerZone.trimmed().toUpper();
    if (normZone.isEmpty() || normZone == QStringLiteral("UNKNOWN") || !knownResidencyZones().contains(normZone)) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("unknown_residency_zone");
        dec.reason = QStringLiteral("Provider residency zone is unknown or undeclared; external call denied.");
        return dec;
    }

    bool zoneAllowed = false;
    for (const QString &az : policy.allowedZones) {
        if (az.trimmed().toUpper() == normZone) {
            zoneAllowed = true;
            break;
        }
    }
    if (!zoneAllowed) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("residency_zone_forbidden");
        dec.reason = QStringLiteral("Provider residency zone '%1' is not permitted by profile '%2'.")
                         .arg(normZone, policy.profileId);
        return dec;
    }

    if (req.providerRetentionHours > policy.maxRetentionHours) {
        dec.allowed = false;
        dec.decisionCode = QStringLiteral("retention_exceeds_policy");
        dec.reason = QStringLiteral("Provider retention (%1h) exceeds policy limit (%2h).")
                         .arg(req.providerRetentionHours)
                         .arg(policy.maxRetentionHours);
        return dec;
    }

    for (const QString &cat : req.dataCategories) {
        if (!policy.allowedCategories.contains(cat.trimmed().toUpper())) {
            dec.allowed = false;
            dec.decisionCode = QStringLiteral("data_category_forbidden");
            dec.reason = QStringLiteral("Data category '%1' is not permitted for zone '%2'.")
                             .arg(cat, normZone);
            return dec;
        }
    }

    dec.allowed = true;
    dec.decisionCode = QStringLiteral("residency_policy_satisfied");
    dec.reason = QStringLiteral("Transfer satisfies residency zone, retention, and category profile independent of UI/doc locale.");
    return dec;
}

QList<AiNerMatch> AiDataResidencyAndNerEvaluator::recognizeEntities(const QString &text,
                                                                   const QStringList &customDictionaryTerms)
{
    QList<AiNerMatch> out;
    QSet<QString> seen;

    // 1. PII: emails, phones, synthetic Russian INN/SNILS, Cyrillic initials FIO (e.g. Иванов И.И.)
    collectMatches(text, QRegularExpression(QStringLiteral("\\b[A-Za-z0-9._%+\\-]+@[A-Za-z0-9.\\-]+\\.[A-Za-z]{2,}\\b")),
                   AiNerCategory::Pii, out, seen);
    collectMatches(text, QRegularExpression(QStringLiteral("(?:\\+7|8)[\\s\\-]?\\(?\\d{3}\\)?[\\s\\-]?\\d{3}[\\s\\-]?\\d{2}[\\s\\-]?\\d{2}")),
                   AiNerCategory::Pii, out, seen);
    collectMatches(text, QRegularExpression(QStringLiteral("(?:ИНН|СНИЛС)\\s*(?:№\\s*)?[0-9][0-9\\-\\s]{8,15}[0-9]")),
                   AiNerCategory::Pii, out, seen);
    collectMatches(text, QRegularExpression(QStringLiteral("[А-ЯЁ][а-яё]{2,}\\s+[А-ЯЁ]\\.[А-ЯЁ]\\.")),
                   AiNerCategory::Pii, out, seen);

    // 2. SECRET: API tokens, GitHub PATs, JWTs, connection passwords
    collectMatches(text, QRegularExpression(QStringLiteral("\\b(?:sk-[A-Za-z0-9_\\-]{8,}|ghp_[A-Za-z0-9]{10,}|eyJ[A-Za-z0-9_\\-]+\\.[A-Za-z0-9_\\-]+\\.[A-Za-z0-9_\\-]+)\\b")),
                   AiNerCategory::Secret, out, seen);
    collectMatches(text, QRegularExpression(QStringLiteral("(?:Password|PWD|API_KEY)=[^\\s;\"']+")),
                   AiNerCategory::Secret, out, seen);

    // 3. COORDINATE: geodetic X/Y, decimal lat/lon pairs, cadastral numbers
    collectMatches(text, QRegularExpression(QStringLiteral("X\\s*=\\s*\\d{3,8}\\.\\d{2,4}[,;\\s]+Y\\s*=\\s*\\d{3,8}\\.\\d{2,4}")),
                   AiNerCategory::Coordinate, out, seen);
    collectMatches(text, QRegularExpression(QStringLiteral("\\b\\d{2}:\\d{2}:\\d{6,7}:\\d{1,5}\\b")),
                   AiNerCategory::Coordinate, out, seen);
    collectMatches(text, QRegularExpression(QStringLiteral("\\b-?\\d{1,2}\\.\\d{4,6},\\s*-?\\d{1,3}\\.\\d{4,6}\\b")),
                   AiNerCategory::Coordinate, out, seen);

    // 4. PROJECT_MARK: engineering ciphers & discipline marks (Cyrillic ciphers with year/discipline/sheet)
    collectMatches(text, QRegularExpression(QStringLiteral("[А-ЯЁ]{2,5}-\\d{2,4}-[А-ЯЁ]{1,4}\\d*(?:\\.\\d+)?")),
                   AiNerCategory::ProjectMark, out, seen);
    collectMatches(text, QRegularExpression(QStringLiteral("(?:[А-ЯЁ]{2,5}\\d+(?:\\.\\d+)?-\\d{2}|[А-ЯЁ]{2,4}-\\d{1,3}-Изм\\.\\d+)")),
                   AiNerCategory::ProjectMark, out, seen);

    // Custom protected entity dictionary (tagged PII / PROJECT_MARK if not already covered)
    for (const QString &term : customDictionaryTerms) {
        const QString clean = term.trimmed();
        if (clean.isEmpty()) {
            continue;
        }
        int pos = 0;
        while ((pos = text.indexOf(clean, pos)) != -1) {
            const AiNerCategory cat = clean.contains(QLatin1Char('-'))
                ? AiNerCategory::ProjectMark
                : AiNerCategory::Pii;
            const QString spanKey = QStringLiteral("%1:%2:%3").arg(static_cast<int>(cat)).arg(pos).arg(clean);
            if (!seen.contains(spanKey)) {
                seen.insert(spanKey);
                out.append({cat, clean, pos, static_cast<int>(clean.size())});
            }
            pos += clean.size();
        }
    }

    return out;
}

QList<AiNerLabeledSample> AiDataResidencyAndNerEvaluator::buildBuiltInIndependentCorpus()
{
    return {
        {
            QStringLiteral("pii-1"),
            QStringLiteral("Разработал Петров А.С., контакт +7 (999) 123-45-67, почта p.petrov@synth.example"),
            {
                {AiNerCategory::Pii, QStringLiteral("Петров А.С.")},
                {AiNerCategory::Pii, QStringLiteral("+7 (999) 123-45-67")},
                {AiNerCategory::Pii, QStringLiteral("p.petrov@synth.example")}
            }
        },
        {
            QStringLiteral("pii-2"),
            QStringLiteral("Реквизиты: ИНН 770123456789, СНИЛС 123-456-789 01."),
            {
                {AiNerCategory::Pii, QStringLiteral("ИНН 770123456789")},
                {AiNerCategory::Pii, QStringLiteral("СНИЛС 123-456-789 01")}
            }
        },
        {
            QStringLiteral("secret-1"),
            QStringLiteral("Config Password=SynthPass99! token sk-SynthToken12345678 ghp_AbCdEfGhIj123456."),
            {
                {AiNerCategory::Secret, QStringLiteral("Password=SynthPass99!")},
                {AiNerCategory::Secret, QStringLiteral("sk-SynthToken12345678")},
                {AiNerCategory::Secret, QStringLiteral("ghp_AbCdEfGhIj123456")}
            }
        },
        {
            QStringLiteral("coord-1"),
            QStringLiteral("Площадка X=450123.45 Y=2204567.89, кадастр 77:01:0001001:1234, центр 55.75580, 37.61730."),
            {
                {AiNerCategory::Coordinate, QStringLiteral("X=450123.45 Y=2204567.89")},
                {AiNerCategory::Coordinate, QStringLiteral("77:01:0001001:1234")},
                {AiNerCategory::Coordinate, QStringLiteral("55.75580, 37.61730")}
            }
        },
        {
            QStringLiteral("mark-1"),
            QStringLiteral("Шифры комплектов: ШП-2026-КЖ1.2, ИОС4.3-01 и лист АР-12-Изм.3."),
            {
                {AiNerCategory::ProjectMark, QStringLiteral("ШП-2026-КЖ1.2")},
                {AiNerCategory::ProjectMark, QStringLiteral("ИОС4.3-01")},
                {AiNerCategory::ProjectMark, QStringLiteral("АР-12-Изм.3")}
            }
        },
        {
            QStringLiteral("negative-clean-1"),
            QStringLiteral("Бетон класса B25 W6 F150 по ГОСТ 26633, толщина плиты 220 мм, шаг 200x200."),
            {}
        }
    };
}

AiNerCorpusEvaluationReport AiDataResidencyAndNerEvaluator::evaluateIndependentCorpus(
    const QList<AiNerLabeledSample> &samples,
    const QStringList &customDictionaryTerms)
{
    AiNerCorpusEvaluationReport report;
    report.totalSamples = samples.size();

    QHash<int, AiNerCategoryMetrics> stats;
    for (AiNerCategory c : {AiNerCategory::Pii, AiNerCategory::Secret, AiNerCategory::Coordinate, AiNerCategory::ProjectMark}) {
        AiNerCategoryMetrics m;
        m.category = c;
        stats.insert(static_cast<int>(c), m);
    }

    for (const AiNerLabeledSample &sample : samples) {
        const QList<AiNerMatch> predicted = recognizeEntities(sample.text, customDictionaryTerms);

        QSet<QString> matchedPredKeys;
        for (const AiNerGoldSpan &gold : sample.expectedSpans) {
            bool found = false;
            for (int i = 0; i < predicted.size(); ++i) {
                const AiNerMatch &pm = predicted.at(i);
                const QString pKey = QStringLiteral("%1:%2").arg(i).arg(pm.matchedText);
                if (!matchedPredKeys.contains(pKey) && pm.category == gold.category && pm.matchedText == gold.exactText) {
                    matchedPredKeys.insert(pKey);
                    found = true;
                    break;
                }
            }
            AiNerCategoryMetrics &catStats = stats[static_cast<int>(gold.category)];
            if (found) {
                ++catStats.truePositives;
            } else {
                ++catStats.falseNegatives;
                catStats.missedExamples.append(gold.exactText);
            }
        }

        for (int i = 0; i < predicted.size(); ++i) {
            const AiNerMatch &pm = predicted.at(i);
            const QString pKey = QStringLiteral("%1:%2").arg(i).arg(pm.matchedText);
            if (!matchedPredKeys.contains(pKey)) {
                AiNerCategoryMetrics &catStats = stats[static_cast<int>(pm.category)];
                ++catStats.falsePositives;
                catStats.falsePositiveExamples.append(pm.matchedText);
            }
        }
    }

    double sumPrec = 0.0;
    double sumRec = 0.0;
    int activeCats = 0;
    for (AiNerCategory c : {AiNerCategory::Pii, AiNerCategory::Secret, AiNerCategory::Coordinate, AiNerCategory::ProjectMark}) {
        AiNerCategoryMetrics m = stats.value(static_cast<int>(c));
        const int denomPrec = m.truePositives + m.falsePositives;
        const int denomRec = m.truePositives + m.falseNegatives;
        m.precision = (denomPrec > 0) ? (static_cast<double>(m.truePositives) / denomPrec) : 1.0;
        m.recall = (denomRec > 0) ? (static_cast<double>(m.truePositives) / denomRec) : 1.0;
        if (denomPrec > 0 || denomRec > 0) {
            sumPrec += m.precision;
            sumRec += m.recall;
            ++activeCats;
        }
        report.perCategory.append(m);
    }

    report.macroPrecision = activeCats > 0 ? (sumPrec / activeCats) : 1.0;
    report.macroRecall = activeCats > 0 ? (sumRec / activeCats) : 1.0;
    return report;
}
