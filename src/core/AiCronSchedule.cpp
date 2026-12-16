#include "AiCronSchedule.h"

#include <QDate>
#include <QHash>
#include <QRegularExpression>
#include <QStringList>
#include <QTime>
#include <algorithm>

namespace {

int qtDayOfWeekToCron(int qtDow)
{
    // Qt: 1=Mon .. 6=Sat, 7=Sun. Cron: 0=Sun, 1=Mon .. 6=Sat.
    return (qtDow == 7) ? 0 : qtDow;
}

bool parseNamedToken(const QString &tok, bool isMonth, bool isDow, int &valOut)
{
    bool ok = false;
    const int n = tok.toInt(&ok);
    if (ok) {
        valOut = n;
        return true;
    }
    const QString u = tok.toUpper();
    if (isMonth) {
        static const QHash<QString, int> kMonths = {
            {"JAN", 1}, {"FEB", 2}, {"MAR", 3}, {"APR", 4}, {"MAY", 5}, {"JUN", 6},
            {"JUL", 7}, {"AUG", 8}, {"SEP", 9}, {"OCT", 10}, {"NOV", 11}, {"DEC", 12}
        };
        auto it = kMonths.constFind(u);
        if (it != kMonths.constEnd()) {
            valOut = it.value();
            return true;
        }
    }
    if (isDow) {
        static const QHash<QString, int> kDays = {
            {"SUN", 0}, {"MON", 1}, {"TUE", 2}, {"WED", 3}, {"THU", 4}, {"FRI", 5}, {"SAT", 6}
        };
        auto it = kDays.constFind(u);
        if (it != kDays.constEnd()) {
            valOut = it.value();
            return true;
        }
    }
    return false;
}

bool parseCronField(const QString &fieldStr,
                    int minVal,
                    int maxVal,
                    bool isMonth,
                    bool isDow,
                    const QString &fieldLabelRu,
                    QSet<int> &valuesOut,
                    bool &isWildcardOut,
                    QString *errorOut)
{
    valuesOut.clear();
    const QString trimmed = fieldStr.trimmed();
    if (trimmed.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Пустое поле cron (%1).").arg(fieldLabelRu);
        return false;
    }

    isWildcardOut = (trimmed == QLatin1String("*") || trimmed == QLatin1String("?"));
    const QStringList parts = trimmed.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (parts.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Некорректный список в поле cron (%1): «%2».").arg(fieldLabelRu, trimmed);
        return false;
    }

    for (const QString &rawPart : parts) {
        const QString part = rawPart.trimmed();
        if (part.isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("Пустой элемент в поле cron (%1).").arg(fieldLabelRu);
            return false;
        }

        const QStringList slashParts = part.split(QLatin1Char('/'));
        if (slashParts.size() > 2) {
            if (errorOut) *errorOut = QStringLiteral("Некорректный шаг «%1» в поле cron (%2).").arg(part, fieldLabelRu);
            return false;
        }

        int step = 1;
        if (slashParts.size() == 2) {
            bool stepOk = false;
            step = slashParts[1].trimmed().toInt(&stepOk);
            if (!stepOk || step <= 0) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Шаг должен быть целым числом > 0 в поле cron (%1): «%2».")
                                    .arg(fieldLabelRu, part);
                }
                return false;
            }
        }

        const QString base = slashParts[0].trimmed();
        int rangeStart = minVal;
        int rangeEnd = maxVal;

        if (base == QLatin1String("*") || base == QLatin1String("?")) {
            rangeStart = minVal;
            rangeEnd = isDow ? 6 : maxVal;
        } else if (base.contains(QLatin1Char('-'))) {
            const QStringList dashParts = base.split(QLatin1Char('-'));
            if (dashParts.size() != 2) {
                if (errorOut) *errorOut = QStringLiteral("Некорректный диапазон «%1» в поле cron (%2).").arg(base, fieldLabelRu);
                return false;
            }
            if (!parseNamedToken(dashParts[0].trimmed(), isMonth, isDow, rangeStart) ||
                !parseNamedToken(dashParts[1].trimmed(), isMonth, isDow, rangeEnd)) {
                if (errorOut) *errorOut = QStringLiteral("Нераспознанные границы диапазона «%1» в поле cron (%2).").arg(base, fieldLabelRu);
                return false;
            }
            if (isDow) {
                if (rangeStart == 7) rangeStart = 0;
                // Keep rangeEnd == 7 as 7 when rangeStart > 0 (e.g. "5-7" = Fri, Sat, Sun)
                if (rangeStart == 0 && rangeEnd == 7) rangeEnd = 6;
            }
            if (rangeStart < minVal || rangeStart > maxVal || rangeEnd < minVal || rangeEnd > maxVal) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Значение вне допустимого диапазона [%1..%2] в поле cron (%3): «%4».")
                                    .arg(minVal).arg(maxVal).arg(fieldLabelRu, base);
                }
                return false;
            }
            if (rangeStart > rangeEnd) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Начало диапазона больше конца в поле cron (%1): «%2».")
                                    .arg(fieldLabelRu, base);
                }
                return false;
            }
        } else {
            int singleVal = 0;
            if (!parseNamedToken(base, isMonth, isDow, singleVal)) {
                if (errorOut) *errorOut = QStringLiteral("Некорректное значение «%1» в поле cron (%2).").arg(base, fieldLabelRu);
                return false;
            }
            if (singleVal < minVal || singleVal > maxVal) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Значение %1 вне диапазона [%2..%3] в поле cron (%4).")
                                    .arg(singleVal).arg(minVal).arg(maxVal).arg(fieldLabelRu);
                }
                return false;
            }
            if (slashParts.size() == 2) {
                rangeStart = (isDow && singleVal == 7) ? 0 : singleVal;
                rangeEnd = isDow ? 6 : maxVal;
            } else {
                const int normVal = (isDow && singleVal == 7) ? 0 : singleVal;
                valuesOut.insert(normVal);
                continue;
            }
        }

        for (int v = rangeStart; v <= rangeEnd; v += step) {
            valuesOut.insert((isDow && v == 7) ? 0 : v);
        }
    }

    if (valuesOut.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Поле cron (%1) не задаёт ни одного значения.").arg(fieldLabelRu);
        return false;
    }
    return true;
}

QList<int> sortedValues(const QSet<int> &set)
{
    QList<int> list = set.values();
    std::sort(list.begin(), list.end());
    return list;
}

int detectUniformStep(const QList<int> &sorted, int expectedStart, int expectedMax)
{
    if (sorted.size() < 2 || sorted.first() != expectedStart) return 0;
    const int step = sorted[1] - sorted[0];
    if (step <= 1) return 0;
    int idx = 0;
    for (int v = expectedStart; v <= expectedMax; v += step) {
        if (idx >= sorted.size() || sorted[idx] != v) return 0;
        ++idx;
    }
    return (idx == sorted.size()) ? step : 0;
}

QString russianWeekdayShort(int cronDow)
{
    switch (cronDow) {
    case 0: return QStringLiteral("Вс");
    case 1: return QStringLiteral("Пн");
    case 2: return QStringLiteral("Вт");
    case 3: return QStringLiteral("Ср");
    case 4: return QStringLiteral("Чт");
    case 5: return QStringLiteral("Пт");
    case 6: return QStringLiteral("Сб");
    default: return QString::number(cronDow);
    }
}

QString russianWeekdayAccusative(int cronDow)
{
    switch (cronDow) {
    case 0: return QStringLiteral("Каждое воскресенье");
    case 1: return QStringLiteral("Каждый понедельник");
    case 2: return QStringLiteral("Каждый вторник");
    case 3: return QStringLiteral("Каждую среду");
    case 4: return QStringLiteral("Каждый четверг");
    case 5: return QStringLiteral("Каждую пятницу");
    case 6: return QStringLiteral("Каждую субботу");
    default: return QString();
    }
}

QString pluralRu(int n, const QString &form1, const QString &form2, const QString &form5)
{
    const int absN = qAbs(n) % 100;
    const int last = absN % 10;
    if (absN > 10 && absN < 20) return form5;
    if (last == 1) return form1;
    if (last >= 2 && last <= 4) return form2;
    return form5;
}

} // namespace

AiCronExpression AiCronExpression::parse(const QString &expr, QString *errorOut)
{
    AiCronExpression out;
    out.mRaw = expr.trimmed();
    if (out.mRaw.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Пустое cron-выражение. Укажите 5 полей, например «0 12 * * *» (каждый день в 12:00).");
        return out;
    }

    QString expanded = out.mRaw;
    const QString low = expanded.toLower();
    if (low == QLatin1String("@hourly")) {
        expanded = QStringLiteral("0 * * * *");
    } else if (low == QLatin1String("@daily") || low == QLatin1String("@midnight")) {
        expanded = QStringLiteral("0 0 * * *");
    } else if (low == QLatin1String("@weekly")) {
        expanded = QStringLiteral("0 0 * * 0");
    } else if (low == QLatin1String("@weekdays")) {
        expanded = QStringLiteral("0 9 * * 1-5");
    } else if (low == QLatin1String("@monthly")) {
        expanded = QStringLiteral("0 0 1 * *");
    } else if (low.startsWith(QLatin1Char('@'))) {
        if (errorOut) {
            *errorOut = QStringLiteral("Неизвестный макрос «%1». Доступны: @hourly, @daily, @weekly, @weekdays, @monthly или 5-польный cron (например «0 12 * * *»).")
                            .arg(out.mRaw);
        }
        return out;
    }

    const QStringList fields = expanded.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    if (fields.size() != 5) {
        if (errorOut) {
            *errorOut = QStringLiteral("Cron-выражение должно содержать ровно 5 полей «мин час день месяц день_недели» (получено %1: «%2»). Пример: «0 12 * * *».")
                            .arg(fields.size()).arg(out.mRaw);
        }
        return out;
    }

    bool minWild = false;
    bool hourWild = false;
    bool monthWild = false;

    if (!parseCronField(fields[0], 0, 59, false, false, QStringLiteral("минуты 0–59"), out.mMinutes, minWild, errorOut)) return out;
    if (!parseCronField(fields[1], 0, 23, false, false, QStringLiteral("часы 0–23"), out.mHours, hourWild, errorOut)) return out;
    if (!parseCronField(fields[2], 1, 31, false, false, QStringLiteral("день месяца 1–31"), out.mDom, out.mDomWildcard, errorOut)) return out;
    if (!parseCronField(fields[3], 1, 12, true, false, QStringLiteral("месяц 1–12"), out.mMonths, monthWild, errorOut)) return out;
    if (!parseCronField(fields[4], 0, 7, false, true, QStringLiteral("день недели 0–7"), out.mDow, out.mDowWildcard, errorOut)) return out;

    out.mNormalized = fields.join(QLatin1Char(' '));
    out.mValid = true;
    return out;
}

bool AiCronExpression::matches(const QDateTime &dt) const
{
    if (!mValid || !dt.isValid()) return false;
    const QDate d = dt.date();
    const QTime t = dt.time();

    if (!mMonths.contains(d.month())) return false;
    if (!mHours.contains(t.hour())) return false;
    if (!mMinutes.contains(t.minute())) return false;

    const bool domOk = mDom.contains(d.day());
    const bool dowOk = mDow.contains(qtDayOfWeekToCron(d.dayOfWeek()));

    // Standard Vixie cron semantics: when both DOM and DOW are restricted, match if EITHER matches.
    if (!mDomWildcard && !mDowWildcard) {
        return domOk || dowOk;
    }
    return domOk && dowOk;
}

QDateTime AiCronExpression::nextOccurrenceAfter(const QDateTime &after) const
{
    if (!mValid || !after.isValid()) return {};

    const QList<int> sortedMonths = sortedValues(mMonths);
    const QList<int> sortedHours = sortedValues(mHours);
    const QList<int> sortedMinutes = sortedValues(mMinutes);
    if (sortedMonths.isEmpty() || sortedHours.isEmpty() || sortedMinutes.isEmpty()) return {};

    // Start at the next whole minute strictly after `after`
    QDateTime cur(after.date(), QTime(after.time().hour(), after.time().minute(), 0));
    cur = cur.addSecs(60);

    const int maxYear = after.date().year() + 4;

    auto dayMatches = [&](const QDate &d) -> bool {
        const bool domOk = mDom.contains(d.day());
        const bool dowOk = mDow.contains(qtDayOfWeekToCron(d.dayOfWeek()));
        if (!mDomWildcard && !mDowWildcard) return domOk || dowOk;
        return domOk && dowOk;
    };

    while (cur.date().year() <= maxYear) {
        const QDate d = cur.date();
        const QTime t = cur.time();

        // 1. Advance to valid month
        if (!mMonths.contains(d.month())) {
            int nextMonth = -1;
            for (int m : sortedMonths) {
                if (m > d.month()) { nextMonth = m; break; }
            }
            if (nextMonth > 0) {
                cur = QDateTime(QDate(d.year(), nextMonth, 1), QTime(sortedHours.first(), sortedMinutes.first(), 0));
            } else {
                cur = QDateTime(QDate(d.year() + 1, sortedMonths.first(), 1), QTime(sortedHours.first(), sortedMinutes.first(), 0));
            }
            continue;
        }

        // 2. Advance to valid day within valid month
        if (!dayMatches(d)) {
            cur = QDateTime(d.addDays(1), QTime(sortedHours.first(), sortedMinutes.first(), 0));
            continue;
        }

        // 3. Advance to valid hour
        if (!mHours.contains(t.hour())) {
            int nextHour = -1;
            for (int h : sortedHours) {
                if (h > t.hour()) { nextHour = h; break; }
            }
            if (nextHour >= 0) {
                cur = QDateTime(d, QTime(nextHour, sortedMinutes.first(), 0));
            } else {
                cur = QDateTime(d.addDays(1), QTime(sortedHours.first(), sortedMinutes.first(), 0));
            }
            continue;
        }

        // 4. Advance to valid minute
        if (!mMinutes.contains(t.minute())) {
            int nextMin = -1;
            for (int mn : sortedMinutes) {
                if (mn > t.minute()) { nextMin = mn; break; }
            }
            if (nextMin >= 0) {
                cur = QDateTime(d, QTime(t.hour(), nextMin, 0));
            } else {
                int nextHour = -1;
                for (int h : sortedHours) {
                    if (h > t.hour()) { nextHour = h; break; }
                }
                if (nextHour >= 0) {
                    cur = QDateTime(d, QTime(nextHour, sortedMinutes.first(), 0));
                } else {
                    cur = QDateTime(d.addDays(1), QTime(sortedHours.first(), sortedMinutes.first(), 0));
                }
            }
            continue;
        }

        if (cur.isValid() && matches(cur)) {
            return cur;
        }
        cur = cur.addSecs(60);
    }

    return {};
}

QList<QDateTime> AiCronExpression::nextOccurrences(const QDateTime &after, int count) const
{
    QList<QDateTime> result;
    if (!mValid || count <= 0) return result;
    QDateTime cursor = after;
    for (int i = 0; i < count; ++i) {
        QDateTime next = nextOccurrenceAfter(cursor);
        if (!next.isValid()) break;
        result.append(next);
        cursor = next;
    }
    return result;
}

QString AiCronExpression::toHumanRussian() const
{
    if (!mValid) return QStringLiteral("Некорректное расписание");

    const QList<int> mins = sortedValues(mMinutes);
    const QList<int> hrs = sortedValues(mHours);
    const QList<int> doms = sortedValues(mDom);
    const QList<int> months = sortedValues(mMonths);
    const QList<int> dows = sortedValues(mDow);

    const bool allMonths = (months.size() == 12);
    const bool allHours = (hrs.size() == 24);
    const bool allMinutes = (mins.size() == 60);
    const bool everyDay = mDomWildcard && mDowWildcard && allMonths;

    // 1. Every minute / every N minutes
    if (everyDay && allHours) {
        if (allMinutes) {
            return QStringLiteral("Каждую минуту");
        }
        const int minStep = detectUniformStep(mins, 0, 59);
        if (minStep > 0) {
            return QStringLiteral("Каждые %1 %2").arg(minStep).arg(pluralRu(minStep, QStringLiteral("минуту"), QStringLiteral("минуты"), QStringLiteral("минут")));
        }
        if (mins.size() == 1) {
            return mins[0] == 0
                ? QStringLiteral("Каждый час (в :00)")
                : QStringLiteral("Каждый час в :%1").arg(mins[0], 2, 10, QLatin1Char('0'));
        }
    }

    // 2. Every N hours
    if (everyDay && mins.size() == 1) {
        const int hrStep = detectUniformStep(hrs, 0, 23);
        if (hrStep > 0) {
            const QString minSuffix = mins[0] == 0
                ? QString()
                : QStringLiteral(" (в :%1)").arg(mins[0], 2, 10, QLatin1Char('0'));
            return QStringLiteral("Каждые %1 %2%3")
                .arg(hrStep)
                .arg(pluralRu(hrStep, QStringLiteral("час"), QStringLiteral("часа"), QStringLiteral("часов")), minSuffix);
        }
    }

    // Helper: format time list when concise
    auto formatTimePart = [&]() -> QString {
        if (hrs.size() <= 4 && mins.size() == 1) {
            QStringList times;
            for (int h : hrs) {
                times << QStringLiteral("%1:%2").arg(h, 2, 10, QLatin1Char('0')).arg(mins[0], 2, 10, QLatin1Char('0'));
            }
            return QStringLiteral("в %1").arg(times.join(QStringLiteral(", ")));
        }
        if (hrs.size() == 1 && mins.size() <= 4) {
            QStringList times;
            for (int m : mins) {
                times << QStringLiteral("%1:%2").arg(hrs[0], 2, 10, QLatin1Char('0')).arg(m, 2, 10, QLatin1Char('0'));
            }
            return QStringLiteral("в %1").arg(times.join(QStringLiteral(", ")));
        }
        const int minStep = detectUniformStep(mins, 0, 59);
        if (minStep > 0 && hrs.size() >= 2 && (hrs.last() - hrs.first() + 1 == hrs.size())) {
            return QStringLiteral("каждые %1 мин (%2:00–%3:59)")
                .arg(minStep)
                .arg(hrs.first(), 2, 10, QLatin1Char('0'))
                .arg(hrs.last(), 2, 10, QLatin1Char('0'));
        }
        return QString();
    };

    const QString timePart = formatTimePart();
    if (!timePart.isEmpty() && allMonths) {
        // Daily
        if (mDomWildcard && mDowWildcard) {
            return QStringLiteral("Ежедневно %1").arg(timePart);
        }
        // Day of week only
        if (mDomWildcard && !mDowWildcard) {
            if (dows == QList<int>{1, 2, 3, 4, 5}) {
                return QStringLiteral("По будням (Пн–Пт) %1").arg(timePart);
            }
            if (dows == QList<int>{0, 6}) {
                return QStringLiteral("По выходным (Сб–Вс) %1").arg(timePart);
            }
            if (dows.size() == 1) {
                return QStringLiteral("%1 %2").arg(russianWeekdayAccusative(dows[0]), timePart);
            }
            // Order Mon..Sun for Russian readability
            QStringList dayLabels;
            for (int d : {1, 2, 3, 4, 5, 6, 0}) {
                if (mDow.contains(d)) dayLabels << russianWeekdayShort(d);
            }
            return QStringLiteral("По %1 %2").arg(dayLabels.join(QStringLiteral(", ")), timePart);
        }
        // Day of month only
        if (!mDomWildcard && mDowWildcard && doms.size() <= 4) {
            QStringList dayStrs;
            for (int d : doms) dayStrs << QStringLiteral("%1-го").arg(d);
            return QStringLiteral("%1 числа каждого месяца %2").arg(dayStrs.join(QStringLiteral(", ")), timePart);
        }
    }

    return QStringLiteral("Cron: %1").arg(mNormalized);
}

// =========================================================================
// AiScheduledTask
// =========================================================================

QString AiScheduledTask::sessionModeToString(AiScheduleSessionMode mode)
{
    return (mode == AiScheduleSessionMode::ReuseSession)
        ? QStringLiteral("reuse_session")
        : QStringLiteral("new_session");
}

AiScheduleSessionMode AiScheduledTask::sessionModeFromString(const QString &str)
{
    const QString s = str.trimmed().toLower();
    if (s == QLatin1String("reuse_session") || s == QLatin1String("reuse") || s == QLatin1String("same_session")) {
        return AiScheduleSessionMode::ReuseSession;
    }
    return AiScheduleSessionMode::NewSession;
}

QString AiScheduledTask::revealModeToString(AiScheduleRevealMode mode)
{
    switch (mode) {
    case AiScheduleRevealMode::OpenQuiet:       return QStringLiteral("open_quiet");
    case AiScheduleRevealMode::BackgroundBadge: return QStringLiteral("background_badge");
    case AiScheduleRevealMode::OpenAndFocus:
    default:                                    return QStringLiteral("open_and_focus");
    }
}

AiScheduleRevealMode AiScheduledTask::revealModeFromString(const QString &str)
{
    const QString s = str.trimmed().toLower();
    if (s == QLatin1String("open_quiet") || s == QLatin1String("quiet")) {
        return AiScheduleRevealMode::OpenQuiet;
    }
    if (s == QLatin1String("background_badge") || s == QLatin1String("background") || s == QLatin1String("badge")) {
        return AiScheduleRevealMode::BackgroundBadge;
    }
    return AiScheduleRevealMode::OpenAndFocus;
}

QString AiScheduledTask::minuteKeyFor(const QDateTime &dt)
{
    return dt.isValid() ? dt.toString(QStringLiteral("yyyy-MM-dd HH:mm")) : QString();
}

QDateTime AiScheduledTask::nextRunAt(const QDateTime &from) const
{
    if (!enabled) return {};
    if (isOneShot) {
        if (!runAt.isValid()) return {};
        return (runAt > from) ? runAt : QDateTime();
    }
    const AiCronExpression parsed = AiCronExpression::parse(cronExpr);
    if (!parsed.isValid()) return {};
    return parsed.nextOccurrenceAfter(from);
}

QString AiScheduledTask::humanSchedule() const
{
    if (isOneShot) {
        if (runAt.isValid()) {
            return QStringLiteral("Однократно · %1").arg(runAt.toString(QStringLiteral("dd.MM.yyyy в HH:mm")));
        }
        return QStringLiteral("Однократно");
    }
    const AiCronExpression parsed = AiCronExpression::parse(cronExpr);
    return parsed.isValid() ? parsed.toHumanRussian() : QStringLiteral("Cron: %1").arg(cronExpr);
}

QString AiScheduledTask::humanNextRun(const QDateTime &now) const
{
    if (!enabled) {
        if (isOneShot && runCount > 0) return QStringLiteral("Выполнено");
        return QStringLiteral("На паузе");
    }
    const QDateTime nxt = nextRunAt(now);
    if (!nxt.isValid()) {
        return isOneShot ? QStringLiteral("Срок прошёл") : QStringLiteral("Нет запусков");
    }
    const QDate today = now.date();
    const QDate d = nxt.date();
    if (d == today) {
        return QStringLiteral("сегодня в %1").arg(nxt.toString(QStringLiteral("HH:mm")));
    }
    if (d == today.addDays(1)) {
        return QStringLiteral("завтра в %1").arg(nxt.toString(QStringLiteral("HH:mm")));
    }
    return nxt.toString(QStringLiteral("dd.MM в HH:mm"));
}

QString AiScheduledTask::humanStatus() const
{
    if (lastStatus == QLatin1String("running")) return QStringLiteral("Выполняется…");
    if (lastStatus == QLatin1String("ok")) return QStringLiteral("Готово");
    if (lastStatus == QLatin1String("error")) return QStringLiteral("Ошибка");
    if (lastStatus == QLatin1String("interrupted")) return QStringLiteral("Прервано");
    return QStringLiteral("Ожидает запуска");
}

QJsonObject AiScheduledTask::toJson() const
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), id);
    obj.insert(QStringLiteral("title"), title);
    obj.insert(QStringLiteral("prompt"), prompt);
    obj.insert(QStringLiteral("cron"), cronExpr);
    obj.insert(QStringLiteral("is_one_shot"), isOneShot);
    if (runAt.isValid()) obj.insert(QStringLiteral("run_at"), runAt.toString(Qt::ISODate));
    obj.insert(QStringLiteral("project_id"), projectId);
    obj.insert(QStringLiteral("enabled"), enabled);
    obj.insert(QStringLiteral("session_mode"), sessionModeToString(sessionMode));
    obj.insert(QStringLiteral("reveal_mode"), revealModeToString(revealMode));
    if (createdAt.isValid()) obj.insert(QStringLiteral("created_at"), createdAt.toString(Qt::ISODate));
    if (updatedAt.isValid()) obj.insert(QStringLiteral("updated_at"), updatedAt.toString(Qt::ISODate));
    if (lastRunAt.isValid()) obj.insert(QStringLiteral("last_run_at"), lastRunAt.toString(Qt::ISODate));
    if (!lastRunMinuteKey.isEmpty()) obj.insert(QStringLiteral("last_run_minute_key"), lastRunMinuteKey);
    if (!lastSessionId.isEmpty()) obj.insert(QStringLiteral("last_session_id"), lastSessionId);
    obj.insert(QStringLiteral("last_status"), lastStatus);
    if (!lastError.isEmpty()) obj.insert(QStringLiteral("last_error"), lastError);
    if (!lastPreview.isEmpty()) obj.insert(QStringLiteral("last_preview"), lastPreview);
    obj.insert(QStringLiteral("run_count"), runCount);
    return obj;
}

AiScheduledTask AiScheduledTask::fromJson(const QJsonObject &obj)
{
    AiScheduledTask t;
    t.id = obj.value(QStringLiteral("id")).toString().trimmed();
    t.title = obj.value(QStringLiteral("title")).toString().trimmed();
    t.prompt = obj.value(QStringLiteral("prompt")).toString();
    t.cronExpr = obj.value(QStringLiteral("cron")).toString().trimmed();
    t.isOneShot = obj.value(QStringLiteral("is_one_shot")).toBool(false);
    t.runAt = QDateTime::fromString(obj.value(QStringLiteral("run_at")).toString(), Qt::ISODate);
    t.projectId = obj.value(QStringLiteral("project_id")).toInt(0);
    t.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
    t.sessionMode = sessionModeFromString(obj.value(QStringLiteral("session_mode")).toString());
    t.revealMode = revealModeFromString(obj.value(QStringLiteral("reveal_mode")).toString());
    t.createdAt = QDateTime::fromString(obj.value(QStringLiteral("created_at")).toString(), Qt::ISODate);
    t.updatedAt = QDateTime::fromString(obj.value(QStringLiteral("updated_at")).toString(), Qt::ISODate);
    t.lastRunAt = QDateTime::fromString(obj.value(QStringLiteral("last_run_at")).toString(), Qt::ISODate);
    t.lastRunMinuteKey = obj.value(QStringLiteral("last_run_minute_key")).toString().trimmed();
    t.lastSessionId = obj.value(QStringLiteral("last_session_id")).toString().trimmed();
    t.lastStatus = obj.value(QStringLiteral("last_status")).toString(QStringLiteral("idle")).trimmed();
    if (t.lastStatus.isEmpty()) t.lastStatus = QStringLiteral("idle");
    t.lastError = obj.value(QStringLiteral("last_error")).toString();
    t.lastPreview = obj.value(QStringLiteral("last_preview")).toString();
    t.runCount = obj.value(QStringLiteral("run_count")).toInt(0);
    return t;
}
