#ifndef AICHATSESSIONPANEINTERNAL_H
#define AICHATSESSIONPANEINTERNAL_H

#include "AiChatSessionPane.h"
#include "AiTranscriptRenderer.h"

#include <QColor>
#include <QFont>
#include <QFontMetrics>
#include <QHideEvent>
#include <QJsonObject>
#include <QLayout>
#include <QList>
#include <QPainter>
#include <QPainterPath>
#include <QShowEvent>
#include <QString>
#include <QStringList>
#include <QStyle>
#include <QTimer>
#include <QWidget>

#include <cmath>

/// Zero-reflow single-line elided text strip.
/// Unlike QLabel::setText(), calling setText()/setTextColor()/setBold() NEVER calls updateGeometry()
/// or fires QEvent::LayoutRequest up into QDockWidget / QMainWindow during streaming or resizing!
class AiElidedStripLabel : public QWidget
{
public:
    explicit AiElidedStripLabel(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    QSize sizeHint() const override
    {
        return QSize(120, minimumHeight() > 0 ? minimumHeight() : 18);
    }

    QSize minimumSizeHint() const override
    {
        return QSize(16, minimumHeight() > 0 ? minimumHeight() : 18);
    }

    QString text() const { return mText; }

    void setText(const QString &t)
    {
        if (mText == t) return;
        mText = t;
        update();
    }

    void clear()
    {
        if (mText.isEmpty()) return;
        mText.clear();
        update();
    }

    void setAlignment(Qt::Alignment a)
    {
        if (mAlign == a) return;
        mAlign = a;
        update();
    }

    void setElideMode(Qt::TextElideMode mode)
    {
        if (mElideMode == mode) return;
        mElideMode = mode;
        update();
    }

    void setTextStyle(const QColor &color, double fontPt, bool bold = false, bool italic = false)
    {
        if (mColor == color && qFuzzyCompare(mFontPt, fontPt) && mBold == bold && mItalic == italic) {
            return;
        }
        mColor = color;
        mFontPt = fontPt;
        mBold = bold;
        mItalic = italic;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (mText.isEmpty()) return;
        QPainter p(this);
        QFont f = font();
        if (mFontPt > 0.0) f.setPointSizeF(mFontPt);
        f.setBold(mBold);
        f.setItalic(mItalic);
        p.setFont(f);
        p.setPen(mColor);
        const QRect r = rect().adjusted(1, 0, -1, 0);
        if (r.width() <= 4) return;
        const QString elided = QFontMetrics(f).elidedText(mText, mElideMode, r.width());
        p.drawText(r, mAlign | Qt::TextSingleLine, elided);
    }

private:
    QString mText;
    Qt::Alignment mAlign = Qt::AlignLeft | Qt::AlignVCenter;
    Qt::TextElideMode mElideMode = Qt::ElideRight;
    QColor mColor = QColor(QStringLiteral("#64748b"));
    double mFontPt = 8.0;
    bool mBold = false;
    bool mItalic = false;
};

/// Lightweight 4px rounded indeterminate activity indicator painted with QPainter at ~30 FPS.
/// Runs its own lightweight CoarseTimer ONLY while visible (auto-pauses on hideEvent),
/// avoiding QProgressBar(0, 0)'s heavy 60 FPS QStyleAnimation + QSS overhead and zero layout reflows.
class AiSlimActivityProgress : public QWidget
{
public:
    explicit AiSlimActivityProgress(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFixedHeight(4);
        mAnimTimer = new QTimer(this);
        mAnimTimer->setTimerType(Qt::CoarseTimer);
        mAnimTimer->setInterval(33);
        connect(mAnimTimer, &QTimer::timeout, this, [this]() {
            mPhase = std::fmod(mPhase + 0.016, 1.0);
            update();
        });
    }

    void setDarkTheme(bool dark)
    {
        if (mDark == dark) return;
        mDark = dark;
        update();
    }

    void resetPhase()
    {
        mPhase = 0.0;
        if (isVisible()) {
            update();
        }
    }

protected:
    void showEvent(QShowEvent *ev) override
    {
        QWidget::showEvent(ev);
        if (mAnimTimer && !mAnimTimer->isActive()) {
            mAnimTimer->start();
        }
    }

    void hideEvent(QHideEvent *ev) override
    {
        if (mAnimTimer && mAnimTimer->isActive()) {
            mAnimTimer->stop();
        }
        QWidget::hideEvent(ev);
    }

    void paintEvent(QPaintEvent *) override
    {
        const QRectF r = QRectF(rect());
        if (r.width() < 8.0 || r.height() < 1.0) return;

        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const qreal rad = r.height() * 0.5;
        const QColor trackCol = mDark ? QColor(QStringLiteral("#0f172a")) : QColor(QStringLiteral("#dbeafe"));
        const QColor chunkCol = mDark ? QColor(QStringLiteral("#3b82f6")) : QColor(QStringLiteral("#2563eb"));

        QPainterPath trackPath;
        trackPath.addRoundedRect(r, rad, rad);
        p.fillPath(trackPath, trackCol);

        // Smooth ping-pong cosine sweep
        const qreal t = 0.5 - 0.5 * std::cos(mPhase * 2.0 * 3.14159265358979323846);
        const qreal chunkW = qBound(28.0, r.width() * 0.28, 120.0);
        const qreal x = t * (r.width() - chunkW);

        p.setClipPath(trackPath);
        QPainterPath chunkPath;
        chunkPath.addRoundedRect(QRectF(x, r.top(), chunkW, r.height()), rad, rad);
        p.fillPath(chunkPath, chunkCol);
    }

private:
    QTimer *mAnimTimer = nullptr;
    bool mDark = false;
    double mPhase = 0.0;
};

/// Lightweight wrapping flow layout for content-sized context chips.
/// Clamps each chip width to the available container width so narrow docks never overflow.
class AiAttachFlowLayout : public QLayout
{
public:
    explicit AiAttachFlowLayout(QWidget *parent = nullptr, int hSpacing = 6, int vSpacing = 4)
        : QLayout(parent)
        , mHSpacing(hSpacing)
        , mVSpacing(vSpacing)
    {
    }

    ~AiAttachFlowLayout() override
    {
        while (!mItems.isEmpty()) {
            delete mItems.takeFirst();
        }
    }

    void addItem(QLayoutItem *item) override
    {
        mItems.append(item);
    }

    int count() const override
    {
        return mItems.size();
    }

    QLayoutItem *itemAt(int index) const override
    {
        return (index >= 0 && index < mItems.size()) ? mItems.at(index) : nullptr;
    }

    QLayoutItem *takeAt(int index) override
    {
        return (index >= 0 && index < mItems.size()) ? mItems.takeAt(index) : nullptr;
    }

    Qt::Orientations expandingDirections() const override
    {
        return Qt::Orientations();
    }

    bool hasHeightForWidth() const override
    {
        return true;
    }

    int heightForWidth(int width) const override
    {
        return doLayout(QRect(0, 0, width, 0), true);
    }

    void setGeometry(const QRect &rect) override
    {
        QLayout::setGeometry(rect);
        doLayout(rect, false);
    }

    QSize sizeHint() const override
    {
        int left = 0, top = 0, right = 0, bottom = 0;
        getContentsMargins(&left, &top, &right, &bottom);
        int totalW = 0;
        int maxH = 0;
        for (const QLayoutItem *item : mItems) {
            if (!item || !item->widget() || item->widget()->isHidden()) continue;
            const QSize sh = item->sizeHint();
            totalW += sh.width() + mHSpacing;
            maxH = qMax(maxH, sh.height());
        }
        if (totalW > 0) totalW -= mHSpacing;
        const int targetW = qBound(120, totalW + left + right, 320);
        return QSize(targetW, qMax(maxH + top + bottom, heightForWidth(targetW)));
    }

    QSize minimumSize() const override
    {
        int left = 0, top = 0, right = 0, bottom = 0;
        getContentsMargins(&left, &top, &right, &bottom);
        int maxH = 0;
        for (const QLayoutItem *item : mItems) {
            if (!item || !item->widget() || item->widget()->isHidden()) continue;
            maxH = qMax(maxH, item->sizeHint().height());
        }
        return QSize(left + right, maxH + top + bottom);
    }

private:
    int doLayout(const QRect &rect, bool testOnly) const
    {
        int left = 0, top = 0, right = 0, bottom = 0;
        getContentsMargins(&left, &top, &right, &bottom);
        const QRect effectiveRect = rect.adjusted(left, top, -right, -bottom);
        const int maxRowWidth = qMax(1, effectiveRect.width());

        int x = effectiveRect.x();
        int y = effectiveRect.y();
        int lineHeight = 0;

        for (QLayoutItem *item : mItems) {
            if (!item || !item->widget() || item->widget()->isHidden()) continue;
            const QSize rawSize = item->sizeHint();
            const int itemW = qMin(rawSize.width(), maxRowWidth);
            const int itemH = rawSize.height();

            if (lineHeight > 0 && x + itemW > effectiveRect.right() + 1) {
                x = effectiveRect.x();
                y += lineHeight + mVSpacing;
                lineHeight = 0;
            }

            if (!testOnly) {
                item->setGeometry(QRect(QPoint(x, y), QSize(itemW, itemH)));
            }

            x += itemW + mHSpacing;
            lineHeight = qMax(lineHeight, itemH);
        }

        return (y - rect.y()) + lineHeight + bottom;
    }

    QList<QLayoutItem *> mItems;
    int mHSpacing = 6;
    int mVSpacing = 4;
};

namespace AiChatPaneInternal {

inline QString friendlyToolName(const QString &name)
{
    return AiTranscriptRenderer::friendlyToolName(name);
}

const QStringList &planModeFileEditorTools();
bool isExplicitOutputOnlyTool(const QString &toolName);
const QStringList &planModeHeavyFileGeneratorTools();
bool isPathInsideTempSandbox(const QString &path);
void sanitizeDraftOutputPathsForSandbox(QJsonObject &args);
void stripAllDbUploadArgs(QJsonObject &args, bool keepInputProjectId = true);
QString canonicalizePathResolvingMissingSuffix(const QString &rawPath);
QString extractRequestedLocalOutputPath(const QJsonObject &origArgs,
                                        bool isEditorTool,
                                        const QStringList &attachedFolders);
bool resolveRelativeAttachedOutputArgs(QJsonObject &args,
                                       const QStringList &attachedFolders,
                                       QString *errorOut = nullptr);

} // namespace AiChatPaneInternal

#endif // AICHATSESSIONPANEINTERNAL_H
