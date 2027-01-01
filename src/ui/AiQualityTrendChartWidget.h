#ifndef AIQUALITYTRENDCHARTWIDGET_H
#define AIQUALITYTRENDCHARTWIDGET_H

#include "AiCoreUi_global.h"
#include "AiQualityReportUtils.h"

#include <QList>
#include <QRectF>
#include <QWidget>

/// Compact pure-QPainter stacked daily trend chart for W7/W8 quality analytics.
/// Zero child widgets and zero external charting dependencies.
class AICOREUI_EXPORT AiQualityTrendChartWidget final : public QWidget
{
    Q_OBJECT
public:
    explicit AiQualityTrendChartWidget(QWidget *parent = nullptr);

    void setDailyPoints(const QList<AiQualityDailyPoint> &points);
    void applyTheme(bool dark);

protected:
    void paintEvent(QPaintEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    struct BarSlot {
        QRectF rect;
        int index = -1;
    };

    QList<AiQualityDailyPoint> mPoints;
    QList<BarSlot> mSlots;
    bool mDark = false;
    int mHoveredIndex = -1;
};

#endif // AIQUALITYTRENDCHARTWIDGET_H
