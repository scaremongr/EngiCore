#ifndef AICRONSCHEDULE_H
#define AICRONSCHEDULE_H

#include "AiCore_global.h"

#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>

enum class AiScheduleSessionMode {
    NewSession = 0,
    ReuseSession = 1
};

enum class AiScheduleRevealMode {
    OpenAndFocus = 0,
    OpenQuiet = 1,
    BackgroundBadge = 2
};

/// Standard 5-field cron expression parser, matcher, next-occurrence solver,
/// and Russian human-readable formatter.
/// Format: "minute hour day_of_month month day_of_week"
/// Also supports macros: @hourly, @daily, @midnight, @weekly, @weekdays, @monthly.
class AICORE_EXPORT AiCronExpression
{
public:
    AiCronExpression() = default;

    static AiCronExpression parse(const QString &expr, QString *errorOut = nullptr);

    bool isValid() const { return mValid; }
    QString raw() const { return mRaw; }
    QString normalized() const { return mNormalized; }

    bool matches(const QDateTime &dt) const;

    /// Returns the earliest matching timestamp strictly after `after` (rounded up to the next minute).
    /// Returns an invalid QDateTime if expression is invalid or has no match within 4 years (e.g. Feb 31).
    QDateTime nextOccurrenceAfter(const QDateTime &after) const;

    /// Returns up to `count` upcoming matching timestamps strictly after `after`.
    QList<QDateTime> nextOccurrences(const QDateTime &after, int count) const;

    /// Human-readable Russian description (e.g. "Ежедневно в 12:00", "По будням (Пн–Пт) в 09:30").
    QString toHumanRussian() const;

    const QSet<int> &minutes() const { return mMinutes; }
    const QSet<int> &hours() const { return mHours; }
    const QSet<int> &daysOfMonth() const { return mDom; }
    const QSet<int> &months() const { return mMonths; }
    const QSet<int> &daysOfWeek() const { return mDow; }

private:
    bool mValid = false;
    QString mRaw;
    QString mNormalized;

    QSet<int> mMinutes; // 0..59
    QSet<int> mHours;   // 0..23
    QSet<int> mDom;     // 1..31
    QSet<int> mMonths;  // 1..12
    QSet<int> mDow;     // 0..6 (0=Sunday, 1=Monday .. 6=Saturday)

    bool mDomWildcard = true;
    bool mDowWildcard = true;
};

struct AICORE_EXPORT AiScheduledTask {
    QString id;
    QString title;
    QString prompt;
    QString cronExpr;
    bool isOneShot = false;
    QDateTime runAt;
    int projectId = 0;
    bool enabled = true;
    AiScheduleSessionMode sessionMode = AiScheduleSessionMode::NewSession;
    AiScheduleRevealMode revealMode = AiScheduleRevealMode::OpenAndFocus;

    QDateTime createdAt;
    QDateTime updatedAt;
    QDateTime lastRunAt;
    QString lastRunMinuteKey; // "yyyy-MM-dd HH:mm" deduplication guard
    QString lastSessionId;
    QString lastStatus = QStringLiteral("idle"); // "idle" | "running" | "ok" | "error" | "interrupted"
    QString lastError;
    QString lastPreview;
    int runCount = 0;

    QDateTime nextRunAt(const QDateTime &from = QDateTime::currentDateTime()) const;
    QString humanSchedule() const;
    QString humanNextRun(const QDateTime &now = QDateTime::currentDateTime()) const;
    QString humanStatus() const;

    QJsonObject toJson() const;
    static AiScheduledTask fromJson(const QJsonObject &obj);

    static QString sessionModeToString(AiScheduleSessionMode mode);
    static AiScheduleSessionMode sessionModeFromString(const QString &str);
    static QString revealModeToString(AiScheduleRevealMode mode);
    static AiScheduleRevealMode revealModeFromString(const QString &str);
    static QString minuteKeyFor(const QDateTime &dt);
};

#endif // AICRONSCHEDULE_H
