#include "AiQualityTrendChartWidget.h"

#include <QMouseEvent>
#include <QPainter>
#include <QToolTip>
#include <algorithm>

AiQualityTrendChartWidget::AiQualityTrendChartWidget(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("aiQualityTrendChart"));
    setMinimumHeight(58);
    setMaximumHeight(68);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setMouseTracking(true);
}

void AiQualityTrendChartWidget::setDailyPoints(const QList<AiQualityDailyPoint> &points)
{
    mPoints = points;
    mHoveredIndex = -1;
    update();
}

void AiQualityTrendChartWidget::applyTheme(bool dark)
{
    if (mDark == dark) return;
    mDark = dark;
    update();
}

void AiQualityTrendChartWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QColor bg = mDark ? QColor(QStringLiteral("#131a26")) : QColor(QStringLiteral("#f8fafc"));
    const QColor border = mDark ? QColor(QStringLiteral("#334155")) : QColor(QStringLiteral("#cbd5e1"));
    const QColor baseline = mDark ? QColor(QStringLiteral("#475569")) : QColor(QStringLiteral("#cbd5e1"));
    const QColor muted = mDark ? QColor(QStringLiteral("#94a3b8")) : QColor(QStringLiteral("#64748b"));
    const QColor cPos(QStringLiteral("#22c55e"));
    const QColor cUnrated = mDark ? QColor(QStringLiteral("#475569")) : QColor(QStringLiteral("#94a3b8"));
    const QColor cNegOther(QStringLiteral("#f59e0b"));
    const QColor cNegOk(QStringLiteral("#ef4444"));
    const QColor cStall(QStringLiteral("#a855f7"));

    const QRectF frame = rect().adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(border, 1.0));
    p.setBrush(bg);
    p.drawRoundedRect(frame, 5.0, 5.0);

    QFont f = font();
    f.setPointSizeF(7.4);
    p.setFont(f);

    p.setPen(muted);
    p.drawText(QRectF(8, 2, 110, 13), Qt::AlignLeft | Qt::AlignVCenter, tr("Тренд по дням"));

    struct LegendItem {
        QString label;
        QColor color;
        bool circle;
    };
    const LegendItem items[] = {
        {tr("Зависание"), cStall, true},
        {tr("После успеха"), cNegOk, false},
        {tr("Сбой"), cNegOther, false},
        {tr("Без оц."), cUnrated, false},
        {tr("Полезно"), cPos, false}
    };
    const QFontMetricsF fm(f);
    double rx = width() - 8.0;
    for (const auto &it : items) {
        const double tw = fm.horizontalAdvance(it.label);
        const double itemW = 9.0 + tw;
        if (rx - itemW < 104.0) break;
        p.setPen(muted);
        p.drawText(QRectF(rx - tw, 2.0, tw + 1.0, 13.0), Qt::AlignLeft | Qt::AlignVCenter, it.label);
        const double sx = rx - itemW;
        p.setPen(Qt::NoPen);
        p.setBrush(it.color);
        if (it.circle) {
            p.drawEllipse(QRectF(sx + 0.5, 5.5, 6.0, 6.0));
        } else {
            p.drawRoundedRect(QRectF(sx, 5.2, 6.5, 6.5), 1.3, 1.3);
        }
        rx -= (itemW + 8.0);
    }

    mSlots.clear();
    if (mPoints.isEmpty()) {
        p.setPen(muted);
        p.drawText(QRectF(8, 16, width() - 16, height() - 22), Qt::AlignCenter,
                   tr("Нет данных за выбранный период"));
        return;
    }

    qint64 maxSum = 1;
    for (const auto &pt : mPoints) {
        const qint64 sum = pt.positive + pt.unrated + pt.negativeOther + pt.negativeAfterSuccess;
        if (sum > maxSum) maxSum = sum;
    }

    const double padL = 8.0;
    const double padR = 8.0;
    const double topY = 18.0;
    const double bottomY = height() - 14.0;
    const double plotH = std::max(12.0, bottomY - topY);
    const double plotW = std::max(20.0, width() - padL - padR);
    const int n = mPoints.size();
    const double slotW = plotW / std::max(1, n);
    const double barW = std::max(3.0, std::min(28.0, slotW * 0.72));

    p.setPen(QPen(baseline, 1.0));
    p.drawLine(QPointF(padL, bottomY), QPointF(width() - padR, bottomY));

    for (int i = 0; i < n; ++i) {
        const auto &pt = mPoints.at(i);
        const double cx = padL + i * slotW + slotW * 0.5;
        const double x = cx - barW * 0.5;
        mSlots.append(BarSlot{QRectF(padL + i * slotW, topY - 2.0, slotW, plotH + 4.0), i});

        if (i == mHoveredIndex) {
            p.setPen(Qt::NoPen);
            p.setBrush(mDark ? QColor(255, 255, 255, 20) : QColor(15, 23, 42, 14));
            p.drawRect(QRectF(padL + i * slotW, topY, slotW, plotH));
        }

        double yCur = bottomY;
        auto drawSeg = [&](qint64 v, const QColor &col) {
            if (v <= 0) return;
            const double h = std::max(2.0, static_cast<double>(v) / static_cast<double>(maxSum) * plotH);
            p.setPen(Qt::NoPen);
            p.setBrush(col);
            p.drawRect(QRectF(x, yCur - h, barW, h));
            yCur -= h;
        };
        drawSeg(pt.positive, cPos);
        drawSeg(pt.unrated, cUnrated);
        drawSeg(pt.negativeOther, cNegOther);
        drawSeg(pt.negativeAfterSuccess, cNegOk);

        if (pt.guiStalls > 0) {
            p.setPen(Qt::NoPen);
            p.setBrush(cStall);
            p.drawEllipse(QPointF(cx, std::max(topY + 2.5, yCur - 3.5)), 2.5, 2.5);
        }
    }

    p.setPen(muted);
    p.drawText(QRectF(padL, bottomY + 1.0, plotW * 0.5, 12.0),
               Qt::AlignLeft | Qt::AlignVCenter, mPoints.first().dayUtc);
    if (n > 1) {
        p.drawText(QRectF(padL + plotW * 0.5, bottomY + 1.0, plotW * 0.5, 12.0),
                   Qt::AlignRight | Qt::AlignVCenter, mPoints.last().dayUtc);
    }
}

void AiQualityTrendChartWidget::mouseMoveEvent(QMouseEvent *event)
{
    int hit = -1;
    for (const auto &slot : mSlots) {
        if (slot.rect.contains(event->position())) {
            hit = slot.index;
            break;
        }
    }
    if (hit != mHoveredIndex) {
        mHoveredIndex = hit;
        update();
    }
    if (hit >= 0 && hit < mPoints.size()) {
        const auto &pt = mPoints.at(hit);
        const QString tip = tr("%1\nПолезно: %2 · Без оценки: %3\nСбой/прочее: %4 · Жалоб после успеха: %5%6")
                                .arg(pt.dayUtc)
                                .arg(pt.positive)
                                .arg(pt.unrated)
                                .arg(pt.negativeOther)
                                .arg(pt.negativeAfterSuccess)
                                .arg(pt.guiStalls > 0 ? tr("\nЗависаний GUI: %1").arg(pt.guiStalls) : QString());
        QToolTip::showText(event->globalPosition().toPoint(), tip, this);
    } else {
        QToolTip::hideText();
    }
}

void AiQualityTrendChartWidget::leaveEvent(QEvent *)
{
    if (mHoveredIndex != -1) {
        mHoveredIndex = -1;
        update();
    }
    QToolTip::hideText();
}
