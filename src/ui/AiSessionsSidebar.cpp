#include "AiSessionsSidebar.h"
#include "AiDialogTheme.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPushButton>
#include <QShowEvent>
#include <QStackedWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

QPixmap renderSessionStatusBadge(const AiSessionListItemData &d,
                                   bool dark,
                                   bool hovered,
                                   int spinnerFrame,
                                   const QColor &fg)
{
    constexpr int kSz = 22;
    constexpr qreal kDpr = 2.0;
    QPixmap pm(qRound(kSz * kDpr), qRound(kSz * kDpr));
    pm.setDevicePixelRatio(kDpr);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    if (d.isRunning) {
        // Mathematically centered rotating arc spinner
        const QRectF r(5.5, 5.5, 11.0, 11.0);
        QColor trackCol = fg;
        trackCol.setAlpha(dark ? 65 : 55);
        p.setPen(QPen(trackCol, 2.0, Qt::SolidLine, Qt::RoundCap));
        p.drawEllipse(r);
        p.setPen(QPen(fg, 2.0, Qt::SolidLine, Qt::RoundCap));
        const int startDeg = -((spinnerFrame * 36) % 360);
        p.drawArc(r, startDeg * 16, 110 * 16);
    } else if (d.isWaitingPlan) {
        p.drawPixmap(4, 4, AiDialogTheme::icon(AiIcon::Edit, fg, 14).pixmap(14, 14));
    } else if (d.isWaitingChoice) {
        QFont f = p.font();
        f.setPointSize(10);
        f.setBold(true);
        p.setFont(f);
        p.setPen(fg);
        p.drawText(QRectF(0, 0, kSz, kSz), Qt::AlignCenter, QStringLiteral("?"));
    } else if (d.hasError) {
        QPen pen(fg, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(pen);
        p.drawLine(QPointF(11.0, 6.0), QPointF(11.0, 12.2));
        p.setBrush(fg);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(11.0, 15.6), 1.15, 1.15);
    } else if (d.hasUnread) {
        p.setBrush(fg);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(11.0, 11.0), 4.0, 4.0);
    } else {
        Q_UNUSED(hovered);
        p.drawPixmap(4, 4, AiDialogTheme::icon(AiIcon::Check, fg, 14).pixmap(14, 14));
    }
    p.end();
    return pm;
}

QString spinnerGlyphAt(int frame)
{
    static const QStringList kFrames = {
        QStringLiteral("⠋"), QStringLiteral("⠙"), QStringLiteral("⠹"), QStringLiteral("⠸"),
        QStringLiteral("⠼"), QStringLiteral("⠴"), QStringLiteral("⠦"), QStringLiteral("⠧"),
        QStringLiteral("⠇"), QStringLiteral("⠏")
    };
    return kFrames.at(frame % kFrames.size());
}

QString formatSessionTimestampSubtitle(const AiSessionListItemData &d)
{
    if (!d.liveSubtitle.trimmed().isEmpty()) {
        return d.liveSubtitle.trimmed();
    }
    QStringList parts;
    if (d.updatedAt.isValid()) {
        const QDate today = QDate::currentDate();
        const QDate dt = d.updatedAt.date();
        if (dt == today) {
            parts << d.updatedAt.toString(QStringLiteral("HH:mm"));
        } else if (dt == today.addDays(-1)) {
            parts << QObject::tr("Вчера %1").arg(d.updatedAt.toString(QStringLiteral("HH:mm")));
        } else {
            parts << d.updatedAt.toString(QStringLiteral("dd.MM"));
        }
    }
    if (d.projectId > 0) {
        parts << QObject::tr("Пр.#%1").arg(d.projectId);
    }
    if (d.messageCount > 0) {
        parts << QObject::tr("%1 сообщ.").arg(d.messageCount);
    }
    return parts.isEmpty() ? QObject::tr("Новый диалог") : parts.join(QStringLiteral(" · "));
}

} // namespace

// ============================================================================
// AiSessionRowWidget — interactive card row with custom anti-aliased hover/press
// rendering, status badge pill, dynamic typography, and tactile action buttons
// ============================================================================
class AiSessionRowWidget : public QWidget
{
public:
    explicit AiSessionRowWidget(const AiSessionListItemData &data,
                                bool dark,
                                const QString &spinnerGlyph,
                                QWidget *parent = nullptr)
        : QWidget(parent)
        , mData(data)
        , mDark(dark)
    {
        setAttribute(Qt::WA_Hover, true);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

        auto *root = new QHBoxLayout(this);
        root->setContentsMargins(9, 5, 6, 5);
        root->setSpacing(6);

        mStatusLabel = new QLabel(this);
        mStatusLabel->setFixedSize(22, 22);
        mStatusLabel->setAlignment(Qt::AlignCenter);
        mStatusLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        root->addWidget(mStatusLabel, 0, Qt::AlignVCenter);

        mCenterStack = new QStackedWidget(this);
        mCenterStack->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        mCenterStack->setStyleSheet(QStringLiteral("background:transparent; border:none;"));

        // Page 0: Title + subtitle (mouse-transparent so row hover/click has zero dead zones)
        auto *displayPage = new QWidget(mCenterStack);
        displayPage->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        displayPage->setStyleSheet(QStringLiteral("background:transparent; border:none;"));
        auto *textCol = new QVBoxLayout(displayPage);
        textCol->setContentsMargins(0, 0, 0, 0);
        textCol->setSpacing(1);

        mTitleLabel = new QLabel(displayPage);
        mTitleLabel->setTextFormat(Qt::PlainText);
        mTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        mTitleLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        mTitleLabel->installEventFilter(this);
        mTitleLabel->setStyleSheet(QStringLiteral("border:none; background:transparent;"));

        mSubLabel = new QLabel(displayPage);
        mSubLabel->setTextFormat(Qt::PlainText);
        mSubLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        mSubLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        mSubLabel->installEventFilter(this);
        {
            QFont sf = mSubLabel->font();
            sf.setPointSize(8);
            mSubLabel->setFont(sf);
        }
        mSubLabel->setStyleSheet(QStringLiteral("border:none; background:transparent;"));

        textCol->addWidget(mTitleLabel);
        textCol->addWidget(mSubLabel);
        mCenterStack->addWidget(displayPage);

        // Page 1: Inline QLineEdit for in-place rename
        auto *editPage = new QWidget(mCenterStack);
        editPage->setStyleSheet(QStringLiteral("background:transparent; border:none;"));
        auto *editLay = new QHBoxLayout(editPage);
        editLay->setContentsMargins(0, 2, 0, 2);
        editLay->setSpacing(2);
        mRenameEdit = new QLineEdit(editPage);
        mRenameEdit->setPlaceholderText(QObject::tr("Название сессии..."));
        mRenameEdit->setFixedHeight(23);
        mRenameEdit->installEventFilter(this);
        editLay->addWidget(mRenameEdit, 1);
        mCenterStack->addWidget(editPage);

        root->addWidget(mCenterStack, 1);

        // Tactile inline micro-buttons right on the row
        auto makeActionBtn = [this](const QString &glyph, const QString &tip) -> QToolButton * {
            auto *b = new QToolButton(this);
            b->setText(glyph);
            b->setToolTip(tip);
            b->setAutoRaise(false);
            b->setCursor(Qt::PointingHandCursor);
            b->setFixedSize(22, 22);
            b->setFocusPolicy(Qt::NoFocus);
            return b;
        };

        mStopBtn = makeActionBtn(QString(), QObject::tr("Остановить выполнение в этой сессии"));
        mRenameBtn = makeActionBtn(QString(), QObject::tr("Переименовать сессию"));
        mDeleteBtn = makeActionBtn(QString(), QObject::tr("Удалить сессию"));
        mStopBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        mRenameBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        mDeleteBtn->setToolButtonStyle(Qt::ToolButtonIconOnly);
        mStopBtn->setIconSize(QSize(11, 11));
        mRenameBtn->setIconSize(QSize(12, 12));
        mDeleteBtn->setIconSize(QSize(11, 11));

        auto *btnRow = new QHBoxLayout();
        btnRow->setContentsMargins(0, 0, 0, 0);
        btnRow->setSpacing(3);
        btnRow->addWidget(mStopBtn, 0, Qt::AlignVCenter);
        btnRow->addWidget(mRenameBtn, 0, Qt::AlignVCenter);
        btnRow->addWidget(mDeleteBtn, 0, Qt::AlignVCenter);
        root->addLayout(btnRow, 0);

        connect(mStopBtn, &QToolButton::clicked, this, [this]() {
            if (onStop) onStop(mData.id);
        });
        connect(mRenameBtn, &QToolButton::clicked, this, [this]() {
            startInlineRename();
        });
        connect(mDeleteBtn, &QToolButton::clicked, this, [this]() {
            if (onDelete) onDelete(mData.id);
        });
        connect(mRenameEdit, &QLineEdit::returnPressed, this, [this]() {
            finishInlineRename(true);
        });

        updateData(data, dark, spinnerGlyph);
    }

    QString sessionId() const { return mData.id; }
    bool isEditingInline() const { return mEditing; }

    void startInlineRename()
    {
        if (mEditing) return;
        mEditing = true;
        if (onEditModeChanged) onEditModeChanged(mData.id, true);
        mRenameEdit->setText(mData.title);
        mCenterStack->setCurrentIndex(1);
        mRenameBtn->setVisible(false);
        mRenameEdit->setFocus();
        mRenameEdit->selectAll();
    }

    void finishInlineRename(bool commit)
    {
        if (!mEditing) return;
        mEditing = false;
        const QString newTitle = mRenameEdit->text().trimmed();
        mCenterStack->setCurrentIndex(0);
        mRenameBtn->setVisible(true);
        if (onEditModeChanged) onEditModeChanged(mData.id, false);
        if (commit && !newTitle.isEmpty() && newTitle != mData.title) {
            mData.title = newTitle;
            refreshTexts();
            if (onRenameCommit) onRenameCommit(mData.id, newTitle);
        }
    }

    void updateData(const AiSessionListItemData &data, bool dark, const QString &spinnerGlyph)
    {
        mData = data;
        mDark = dark;
        updateVisuals(spinnerGlyph);
    }

    void updateSpinnerGlyph(const QString &spinnerGlyph, int spinnerFrame = 0)
    {
        Q_UNUSED(spinnerGlyph);
        if (mData.isRunning && mStatusLabel) {
            const QColor fg = mDark ? QColor(QStringLiteral("#60a5fa")) : QColor(QStringLiteral("#2563eb"));
            mStatusLabel->setPixmap(renderSessionStatusBadge(mData, mDark, mHovered, spinnerFrame, fg));
        }
    }

    std::function<void(const QString &)> onActivate;
    std::function<void(const QString &)> onStop;
    std::function<void(const QString &, const QString &)> onRenameCommit;
    std::function<void(const QString &)> onDelete;
    std::function<void(const QString &, bool)> onEditModeChanged;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override
    {
        if (event && event->type() == QEvent::Resize && (watched == mTitleLabel || watched == mSubLabel)) {
            refreshTexts();
        }
        if (watched == mRenameEdit && mEditing) {
            if (event->type() == QEvent::KeyPress) {
                auto *ke = static_cast<QKeyEvent *>(event);
                if (ke->key() == Qt::Key_Escape) {
                    finishInlineRename(false);
                    return true;
                }
            } else if (event->type() == QEvent::FocusOut) {
                finishInlineRename(true);
            }
        }
        return QWidget::eventFilter(watched, event);
    }

    void enterEvent(QEnterEvent *event) override
    {
        if (!mHovered) {
            mHovered = true;
            refreshTypographyAndColors();
            applyRowStyle();
            update();
        }
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override
    {
        if (mHovered || mPressed) {
            mHovered = false;
            mPressed = false;
            refreshTypographyAndColors();
            applyRowStyle();
            update();
        }
        QWidget::leaveEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (!mEditing && event && event->button() == Qt::LeftButton) {
            mPressed = true;
            update();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (mPressed && event && event->button() == Qt::LeftButton) {
            const bool inside = rect().contains(event->pos());
            mPressed = false;
            update();
            event->accept();
            if (inside && !mEditing && onActivate) {
                onActivate(mData.id);
            }
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRectF cardRect = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        constexpr qreal kRadius = 6.0;

        QColor bgCol;
        QColor borderCol;
        qreal borderWidth = 1.0;
        bool drawLeftBar = false;
        QColor leftBarCol;
        qreal leftBarWidth = 3.0;

        if (mPressed) {
            bgCol = mDark ? QColor(QStringLiteral("#172554")) : QColor(QStringLiteral("#dbeafe"));
            borderCol = mDark ? QColor(QStringLiteral("#60a5fa")) : QColor(QStringLiteral("#2563eb"));
            borderWidth = 1.4;
            drawLeftBar = true;
            leftBarCol = mDark ? QColor(QStringLiteral("#93c5fd")) : QColor(QStringLiteral("#1d4ed8"));
            leftBarWidth = 3.5;
        } else if (mData.isActiveSelected) {
            bgCol = mHovered
                ? (mDark ? QColor(QStringLiteral("#233b5e")) : QColor(QStringLiteral("#dbeafe")))
                : (mDark ? QColor(QStringLiteral("#1c2f4a")) : QColor(QStringLiteral("#e8f1fd")));
            borderCol = mHovered
                ? (mDark ? QColor(QStringLiteral("#60a5fa")) : QColor(QStringLiteral("#2563eb")))
                : (mDark ? QColor(QStringLiteral("#3b82f6")) : QColor(QStringLiteral("#60a5fa")));
            borderWidth = mHovered ? 1.4 : 1.2;
            drawLeftBar = true;
            leftBarCol = mDark ? QColor(QStringLiteral("#60a5fa")) : QColor(QStringLiteral("#2563eb"));
            leftBarWidth = 3.5;
        } else if (mHovered) {
            bgCol = mDark ? QColor(QStringLiteral("#222d3d")) : QColor(QStringLiteral("#eff6ff"));
            borderCol = mDark ? QColor(QStringLiteral("#3b82f6")) : QColor(QStringLiteral("#60a5fa"));
            borderWidth = 1.2;
            drawLeftBar = true;
            leftBarCol = mDark ? QColor(QStringLiteral("#60a5fa")) : QColor(QStringLiteral("#3b82f6"));
            leftBarWidth = 3.0;
        } else {
            bgCol = mDark ? QColor(QStringLiteral("#1b2028")) : QColor(QStringLiteral("#ffffff"));
            borderCol = mDark ? QColor(QStringLiteral("#28303d")) : QColor(QStringLiteral("#e2e8f0"));
            borderWidth = 1.0;
        }

        QPainterPath path;
        path.addRoundedRect(cardRect, kRadius, kRadius);
        p.fillPath(path, bgCol);

        if (drawLeftBar) {
            p.save();
            p.setClipPath(path);
            const QRectF barRect(cardRect.left(), cardRect.top() + 5.0, leftBarWidth, cardRect.height() - 10.0);
            QPainterPath barPath;
            barPath.addRoundedRect(barRect, 1.5, 1.5);
            p.fillPath(barPath, leftBarCol);
            p.restore();
        }

        QPen pen(borderCol, borderWidth);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(cardRect, kRadius, kRadius);
    }

    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        refreshTexts();
    }

private:
    void refreshTexts()
    {
        const QString title = mData.title.trimmed().isEmpty() ? QObject::tr("Новая сессия") : mData.title.trimmed();
        const QString sub = formatSessionTimestampSubtitle(mData);

        // Compute exact available text width from both the laid-out label width and the row's current width
        // (during parent resizeEvent, child layout hasn't updated mTitleLabel->width() yet!).
        const int fixedRight = 6 + 6 + (mData.isRunning ? 25 : 0) + (mEditing ? 0 : 25) + 22;
        const int fixedLeft = 9 + 22 + 6;
        const int rowAvail = width() - fixedLeft - fixedRight - 4;
        const int availTitle = qMax(80, qMax(mTitleLabel->width(), rowAvail));
        const int availSub = qMax(80, qMax(mSubLabel->width(), rowAvail));

        QFont tf = mTitleLabel->font();
        tf.setPointSizeF(8.5);
        tf.setBold(mData.isActiveSelected || mData.hasUnread || mData.isRunning);

        const QFontMetrics tfm(tf);
        const QString elidedTitle = tfm.elidedText(title, Qt::ElideRight, availTitle);
        if (mTitleLabel->text() != elidedTitle) {
            mTitleLabel->setText(elidedTitle);
        }

        QFont sf = mSubLabel->font();
        sf.setPointSize(8);
        const QFontMetrics sfm(sf);
        const QString elidedSub = sfm.elidedText(sub, Qt::ElideRight, availSub);
        if (mSubLabel->text() != elidedSub) {
            mSubLabel->setText(elidedSub);
        }

        QString statusText;
        if (mData.isRunning) statusText = QObject::tr("Выполняется");
        else if (mData.isWaitingPlan) statusText = QObject::tr("Ожидает утверждения плана (%1)").arg(mData.stagedCount);
        else if (mData.isWaitingChoice) statusText = QObject::tr("Ожидает выбора пользователя");
        else if (mData.hasError) statusText = QObject::tr("Завершена с ошибкой");
        else if (mData.hasUnread) statusText = QObject::tr("Готов новый ответ");
        else statusText = QObject::tr("Завершена");

        setToolTip(QStringLiteral("%1\n%2 · %3").arg(title, statusText, sub));
    }

    void refreshTypographyAndColors()
    {
        QString statusColor;
        QString statusBadgeBg;
        QString subColor;
        const bool hasSemanticStatus = (mData.isRunning || mData.isWaitingPlan || mData.isWaitingChoice
                                        || mData.hasError || mData.hasUnread);

        if (mData.isRunning) {
            statusColor = mDark ? QStringLiteral("#60a5fa") : QStringLiteral("#2563eb");
            statusBadgeBg = mDark ? QStringLiteral("#172554") : QStringLiteral("#dbeafe");
            subColor = statusColor;
        } else if (mData.isWaitingPlan) {
            statusColor = mDark ? QStringLiteral("#fbbf24") : QStringLiteral("#b45309");
            statusBadgeBg = mDark ? QStringLiteral("#3b2608") : QStringLiteral("#fef3c7");
            subColor = statusColor;
        } else if (mData.isWaitingChoice) {
            statusColor = mDark ? QStringLiteral("#c084fc") : QStringLiteral("#7c3aed");
            statusBadgeBg = mDark ? QStringLiteral("#2e1065") : QStringLiteral("#f3e8ff");
            subColor = statusColor;
        } else if (mData.hasError) {
            statusColor = mDark ? QStringLiteral("#f87171") : QStringLiteral("#b91c1c");
            statusBadgeBg = mDark ? QStringLiteral("#450a0a") : QStringLiteral("#fee2e2");
            subColor = statusColor;
        } else if (mData.hasUnread) {
            statusColor = mDark ? QStringLiteral("#4ade80") : QStringLiteral("#15803d");
            statusBadgeBg = mDark ? QStringLiteral("#052e16") : QStringLiteral("#dcfce7");
            subColor = statusColor;
        } else {
            if (mHovered || mData.isActiveSelected) {
                statusColor = mDark ? QStringLiteral("#93c5fd") : QStringLiteral("#2563eb");
                statusBadgeBg = mDark ? QStringLiteral("#1e3a5f") : QStringLiteral("#dbeafe");
            } else {
                statusColor = mDark ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8");
                statusBadgeBg = mDark ? QStringLiteral("#212834") : QStringLiteral("#f1f5f9");
            }
            subColor = (mHovered || mData.isActiveSelected)
                ? (mDark ? QStringLiteral("#cbd5e1") : QStringLiteral("#334155"))
                : (mDark ? QStringLiteral("#8b98a9") : QStringLiteral("#64748b"));
        }

        if (hasSemanticStatus && mHovered) {
            // Keep bright semantic subtitle on hover
        }

        mStatusLabel->setStyleSheet(QStringLiteral(
            "QLabel { border: none; background-color: %1; color: %2; border-radius: 5px; font-size: 9.5pt; font-weight: bold; }")
            .arg(statusBadgeBg, statusColor));

        QString titleColor;
        if (mHovered) {
            titleColor = mDark ? QStringLiteral("#ffffff") : QStringLiteral("#1d4ed8");
        } else if (mData.isActiveSelected) {
            titleColor = mDark ? QStringLiteral("#f8fafc") : QStringLiteral("#1e3a8a");
        } else {
            titleColor = mDark ? QStringLiteral("#dce4ee") : QStringLiteral("#1e293b");
        }
        const QString titleWeight = (mData.isActiveSelected || mData.hasUnread || mData.isRunning)
            ? QStringLiteral("bold")
            : QStringLiteral("normal");
        mTitleLabel->setStyleSheet(QStringLiteral("border:none; background:transparent; color:%1; font-size:8.5pt; font-weight:%2;")
                                       .arg(titleColor, titleWeight));
        mSubLabel->setStyleSheet(QStringLiteral("border:none; background:transparent; color:%1; font-size:8pt;")
                                     .arg(subColor));
    }

    void updateVisuals(const QString &spinnerGlyph, int spinnerFrame = 0)
    {
        Q_UNUSED(spinnerGlyph);
        mStopBtn->setVisible(mData.isRunning);
        mRenameBtn->setVisible(!mEditing);

        refreshTypographyAndColors();
        const QColor fg = statusForegroundColor();
        mStatusLabel->setText(QString());
        mStatusLabel->setPixmap(renderSessionStatusBadge(mData, mDark, mHovered, spinnerFrame, fg));
        refreshTexts();
        applyRowStyle();
        update();
    }

    QColor statusForegroundColor() const
    {
        if (mData.isRunning) return mDark ? QColor(QStringLiteral("#60a5fa")) : QColor(QStringLiteral("#2563eb"));
        if (mData.isWaitingPlan) return mDark ? QColor(QStringLiteral("#fbbf24")) : QColor(QStringLiteral("#b45309"));
        if (mData.isWaitingChoice) return mDark ? QColor(QStringLiteral("#c084fc")) : QColor(QStringLiteral("#7c3aed"));
        if (mData.hasError) return mDark ? QColor(QStringLiteral("#f87171")) : QColor(QStringLiteral("#dc2626"));
        if (mData.hasUnread) return mDark ? QColor(QStringLiteral("#4ade80")) : QColor(QStringLiteral("#16a34a"));
        if (mHovered || mData.isActiveSelected) return mDark ? QColor(QStringLiteral("#93c5fd")) : QColor(QStringLiteral("#2563eb"));
        return mDark ? QColor(QStringLiteral("#64748b")) : QColor(QStringLiteral("#94a3b8"));
    }

    void applyRowStyle()
    {
        const bool prominent = mHovered || mData.isActiveSelected;

        // Idle vs row-hovered button frame & icon colors
        const QString baseBg = prominent
            ? (mDark ? QStringLiteral("#172030") : QStringLiteral("#ffffff"))
            : QStringLiteral("transparent");
        const QString baseBorder = prominent
            ? (mDark ? QStringLiteral("1px solid #3b4c63") : QStringLiteral("1px solid #bfdbfe"))
            : QStringLiteral("1px solid transparent");
        const QString renameIconCol = prominent
            ? (mDark ? QStringLiteral("#dbeafe") : QStringLiteral("#2563eb"))
            : (mDark ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8"));
        const QString delIconCol = prominent
            ? (mDark ? QStringLiteral("#fca5a5") : QStringLiteral("#dc2626"))
            : (mDark ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8"));

        const QColor renameFg = prominent
            ? (mDark ? QColor(QStringLiteral("#dbeafe")) : QColor(QStringLiteral("#2563eb")))
            : (mDark ? QColor(QStringLiteral("#64748b")) : QColor(QStringLiteral("#94a3b8")));
        const QColor delFg = prominent
            ? (mDark ? QColor(QStringLiteral("#fca5a5")) : QColor(QStringLiteral("#dc2626")))
            : (mDark ? QColor(QStringLiteral("#64748b")) : QColor(QStringLiteral("#94a3b8")));
        const QColor stopFg = mDark ? QColor(QStringLiteral("#fbbf24")) : QColor(QStringLiteral("#b45309"));

        AiDialogTheme::applyIconToolButton(mRenameBtn, AiIcon::Edit, mDark, false, 22, 12, renameFg, QColor(QStringLiteral("#ffffff")));
        AiDialogTheme::applyIconToolButton(mDeleteBtn, AiIcon::Close, mDark, true, 22, 11, delFg, QColor(QStringLiteral("#ffffff")));
        AiDialogTheme::applyIconToolButton(mStopBtn, AiIcon::Stop, mDark, true, 22, 10, stopFg, QColor(QStringLiteral("#ffffff")));

        mRenameBtn->setStyleSheet(QStringLiteral(
            "QToolButton { background-color: %1; border: %2; border-radius: 5px; padding: 0px; margin: 0px; }"
            "QToolButton:hover { background-color: %3; border: 1px solid %4; }"
            "QToolButton:pressed { background-color: %5; border: 1px solid %4; }")
            .arg(baseBg,
                 baseBorder,
                 QStringLiteral("#2563eb"),
                 mDark ? QStringLiteral("#60a5fa") : QStringLiteral("#1d4ed8"),
                 mDark ? QStringLiteral("#1e40af") : QStringLiteral("#1e3a8a")));

        mDeleteBtn->setStyleSheet(QStringLiteral(
            "QToolButton { background-color: %1; border: %2; border-radius: 5px; padding: 0px; margin: 0px; }"
            "QToolButton:hover { background-color: #dc2626; border: 1px solid %3; }"
            "QToolButton:pressed { background-color: #991b1b; border: 1px solid %3; }")
            .arg(baseBg,
                 baseBorder,
                 mDark ? QStringLiteral("#f87171") : QStringLiteral("#b91c1c")));

        mStopBtn->setStyleSheet(QStringLiteral(
            "QToolButton { background-color: %1; border: 1px solid %2; border-radius: 5px; padding: 0px; margin: 0px; }"
            "QToolButton:hover { background-color: #dc2626; border: 1px solid %3; }"
            "QToolButton:pressed { background-color: #991b1b; border: 1px solid %3; }")
            .arg(mDark ? QStringLiteral("#3b2308") : QStringLiteral("#fef3c7"),
                 mDark ? QStringLiteral("#d97706") : QStringLiteral("#f59e0b"),
                 mDark ? QStringLiteral("#f87171") : QStringLiteral("#b91c1c")));

        if (mRenameEdit) {
            mRenameEdit->setStyleSheet(mDark
                ? QStringLiteral("QLineEdit { background-color:#0d1117; color:#f1f5f9; border:1px solid #3b82f6; border-radius:4px; padding:1px 5px; font-size:8.5pt; }")
                : QStringLiteral("QLineEdit { background-color:#ffffff; color:#0f172a; border:1px solid #2563eb; border-radius:4px; padding:1px 5px; font-size:8.5pt; }"));
        }
    }

    AiSessionListItemData mData;
    bool mDark = false;
    bool mHovered = false;
    bool mPressed = false;
    bool mEditing = false;

    QLabel *mStatusLabel = nullptr;
    QStackedWidget *mCenterStack = nullptr;
    QLabel *mTitleLabel = nullptr;
    QLabel *mSubLabel = nullptr;
    QLineEdit *mRenameEdit = nullptr;
    QToolButton *mStopBtn = nullptr;
    QToolButton *mRenameBtn = nullptr;
    QToolButton *mDeleteBtn = nullptr;
};

// ============================================================================
// AiSessionsSidebar
// ============================================================================
AiSessionsSidebar::AiSessionsSidebar(QWidget *parent)
    : QWidget(parent)
{
    setObjectName(QStringLiteral("aiSessionsSidebar"));
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    setMinimumWidth(190);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);
    root->setSpacing(5);

    // Header row: "Сессии" + "+ Новая" + close button
    auto *hdrRow = new QHBoxLayout();
    hdrRow->setContentsMargins(2, 0, 0, 0);
    hdrRow->setSpacing(4);

    mHeaderTitle = new QLabel(tr("Сессии"), this);
    {
        QFont f = mHeaderTitle->font();
        f.setBold(true);
        mHeaderTitle->setFont(f);
    }

    mNewBtn = new QPushButton(tr("+ Новая"), this);
    mNewBtn->setObjectName(QStringLiteral("aiSidebarNewBtn"));
    mNewBtn->setCursor(Qt::PointingHandCursor);
    mNewBtn->setFixedHeight(23);
    mNewBtn->setToolTip(tr("Создать новую параллельную сессию (активные сессии продолжат выполняться в фоне)"));
    connect(mNewBtn, &QPushButton::clicked, this, &AiSessionsSidebar::newSessionRequested);

    mCloseBtn = new QToolButton(this);
    mCloseBtn->setObjectName(QStringLiteral("aiSidebarCloseBtn"));
    mCloseBtn->setToolTip(tr("Свернуть список сессий"));
    AiDialogTheme::applyIconToolButton(mCloseBtn, AiIcon::Close, mDark, true, 23, 11);
    connect(mCloseBtn, &QToolButton::clicked, this, &AiSessionsSidebar::closeSidebarRequested);

    hdrRow->addWidget(mHeaderTitle, 1);
    hdrRow->addWidget(mNewBtn, 0);
    hdrRow->addWidget(mCloseBtn, 0);
    root->addLayout(hdrRow);

    // Search input
    mSearchEdit = new QLineEdit(this);
    mSearchEdit->setObjectName(QStringLiteral("aiSidebarSearchEdit"));
    mSearchEdit->setPlaceholderText(tr("Поиск сессий..."));
    mSearchEdit->setClearButtonEnabled(true);
    mSearchEdit->setFixedHeight(25);
    connect(mSearchEdit, &QLineEdit::textChanged, this, [this](const QString &) {
        mRenderLimit = 120;
        if (!isVisible()) {
            mNeedsRebuild = true;
            return;
        }
        rebuildVisibleList();
    });
    connect(mSearchEdit, &QLineEdit::returnPressed, this, [this]() {
        if (!mList || mList->count() <= 0) return;
        QListWidgetItem *item = mList->currentItem() ? mList->currentItem() : mList->item(0);
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty()) emit sessionActivated(id);
    });
    root->addWidget(mSearchEdit);

    // Filter row: All / Active + cleanup old
    auto *filterRow = new QHBoxLayout();
    filterRow->setContentsMargins(0, 0, 0, 0);
    filterRow->setSpacing(4);

    mAllFilterBtn = new QPushButton(tr("Все"), this);
    mAllFilterBtn->setObjectName(QStringLiteral("aiFilterPill"));
    mAllFilterBtn->setCheckable(true);
    mAllFilterBtn->setChecked(true);
    mAllFilterBtn->setCursor(Qt::PointingHandCursor);
    mAllFilterBtn->setFixedHeight(21);

    mActiveFilterBtn = new QPushButton(tr("Активные"), this);
    mActiveFilterBtn->setObjectName(QStringLiteral("aiFilterPill"));
    mActiveFilterBtn->setCheckable(true);
    mActiveFilterBtn->setChecked(false);
    mActiveFilterBtn->setCursor(Qt::PointingHandCursor);
    mActiveFilterBtn->setFixedHeight(21);

    mCleanupBtn = new QToolButton(this);
    mCleanupBtn->setObjectName(QStringLiteral("aiSidebarIconBtn"));
    mCleanupBtn->setToolTip(tr("Очистить старые завершённые сессии (старше 30 дней)"));
    AiDialogTheme::applyIconToolButton(mCleanupBtn, AiIcon::Broom, mDark, false, 23, 12);
    mCleanupBtn->setFixedSize(23, 21);

    connect(mAllFilterBtn, &QPushButton::clicked, this, [this]() { setActiveOnlyFilter(false); });
    connect(mActiveFilterBtn, &QPushButton::clicked, this, [this]() { setActiveOnlyFilter(true); });
    connect(mCleanupBtn, &QToolButton::clicked, this, &AiSessionsSidebar::cleanupOldSessionsRequested);

    filterRow->addWidget(mAllFilterBtn, 1);
    filterRow->addWidget(mActiveFilterBtn, 1);
    filterRow->addWidget(mCleanupBtn, 0);
    root->addLayout(filterRow);

    // Sessions list
    mList = new QListWidget(this);
    mList->setObjectName(QStringLiteral("aiSessionsList"));
    mList->setFrameShape(QFrame::NoFrame);
    mList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    mList->setSelectionMode(QAbstractItemView::SingleSelection);
    mList->setSpacing(2);
    connect(mList, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty()) emit sessionActivated(id);
    });
    connect(mList, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
        if (!item) return;
        const QString id = item->data(Qt::UserRole).toString();
        if (!id.isEmpty()) emit sessionActivated(id);
    });
    root->addWidget(mList, 1);

    mEmptyLabel = new QLabel(tr("Нет подходящих сессий"), this);
    mEmptyLabel->setAlignment(Qt::AlignCenter);
    mEmptyLabel->setWordWrap(true);
    mEmptyLabel->setStyleSheet(QStringLiteral("color:#64748b; padding:12px; font-size:88%;"));
    mEmptyLabel->setVisible(false);
    root->addWidget(mEmptyLabel);

    mSpinnerTimer = new QTimer(this);
    mSpinnerTimer->setInterval(130);
    connect(mSpinnerTimer, &QTimer::timeout, this, &AiSessionsSidebar::updateSpinnerTick);

    applyTheme();
}

void AiSessionsSidebar::setDarkTheme(bool dark)
{
    mDark = dark;
    applyTheme();
    const QString glyph = spinnerGlyphAt(mSpinnerFrame);
    for (const auto &d : mAllItems) {
        if (auto *rw = mRowWidgets.value(d.id, nullptr)) {
            rw->updateData(d, mDark, glyph);
        }
    }
}

void AiSessionsSidebar::setCompactHeaderCloseVisible(bool visible)
{
    if (mCloseBtn) mCloseBtn->setVisible(visible);
}

int AiSessionsSidebar::visibleRowCount() const
{
    if (mNeedsRebuild) {
        return qMin(filteredItems().size(), mRenderLimit);
    }
    return mList ? mList->count() : 0;
}

QString AiSessionsSidebar::filterText() const
{
    return mSearchEdit ? mSearchEdit->text() : QString();
}

void AiSessionsSidebar::setFilterText(const QString &text)
{
    if (mSearchEdit) mSearchEdit->setText(text);
}

void AiSessionsSidebar::setActiveOnlyFilter(bool activeOnly)
{
    mActiveOnly = activeOnly;
    mRenderLimit = 120;
    if (mAllFilterBtn) mAllFilterBtn->setChecked(!mActiveOnly);
    if (mActiveFilterBtn) mActiveFilterBtn->setChecked(mActiveOnly);
    if (!isVisible()) {
        mNeedsRebuild = true;
        return;
    }
    rebuildVisibleList();
}

void AiSessionsSidebar::beginInlineRename(const QString &sessionId)
{
    if (mNeedsRebuild) {
        rebuildVisibleList();
    }
    if (auto *rw = mRowWidgets.value(sessionId, nullptr)) {
        rw->startInlineRename();
    }
}

void AiSessionsSidebar::setSessions(const QList<AiSessionListItemData> &items)
{
    mAllItems = items;

    int activeCnt = 0;
    bool anyRunning = false;
    for (const auto &d : mAllItems) {
        if (d.isRunning) anyRunning = true;
        if (d.isRunning || d.isWaitingPlan || d.isWaitingChoice || d.hasUnread) {
            ++activeCnt;
        }
    }

    if (mActiveFilterBtn) {
        mActiveFilterBtn->setText(activeCnt > 0 ? tr("Активные (%1)").arg(activeCnt) : tr("Активные"));
    }
    if (mAllFilterBtn) {
        mAllFilterBtn->setText(mAllItems.isEmpty() ? tr("Все") : tr("Все (%1)").arg(mAllItems.size()));
    }

    Q_UNUSED(anyRunning);
    syncSpinnerTimerState();

    // Defer building row widgets while popup/sidebar is hidden so opening chat dock
    // stays instant even with 1,000+ saved historical sessions.
    if (!isVisible()) {
        mNeedsRebuild = true;
        return;
    }

    // Fast in-place update if displayed IDs didn't change (prevents scroll jump & preserves inline QLineEdit!)
    const QList<AiSessionListItemData> nextVisible = filteredItems();
    const int renderCount = qMin(nextVisible.size(), mRenderLimit);
    QStringList nextIds;
    nextIds.reserve(renderCount);
    for (int i = 0; i < renderCount; ++i) nextIds.append(nextVisible[i].id);

    const bool hasMoreRow = (nextVisible.size() > renderCount);
    const int expectedListCount = renderCount + (hasMoreRow ? 1 : 0);
    if (!mNeedsRebuild && nextIds == mDisplayedIds && mList->count() == expectedListCount) {
        const QString glyph = spinnerGlyphAt(mSpinnerFrame);
        for (int i = 0; i < renderCount; ++i) {
            const auto &d = nextVisible[i];
            if (auto *rw = mRowWidgets.value(d.id, nullptr)) {
                if (!rw->isEditingInline()) {
                    rw->updateData(d, mDark, glyph);
                }
            }
        }
        return;
    }

    // If user is actively editing a row inline, defer full rebuild until editing finishes unless that row was deleted
    if (!mNeedsRebuild && !mEditingSessionId.isEmpty() && nextIds.contains(mEditingSessionId)) {
        const QString glyph = spinnerGlyphAt(mSpinnerFrame);
        for (int i = 0; i < renderCount; ++i) {
            const auto &d = nextVisible[i];
            if (auto *rw = mRowWidgets.value(d.id, nullptr)) {
                if (!rw->isEditingInline()) {
                    rw->updateData(d, mDark, glyph);
                }
            }
        }
        return;
    }

    rebuildVisibleList();
}

QList<AiSessionListItemData> AiSessionsSidebar::filteredItems() const
{
    const QString needle = mSearchEdit ? mSearchEdit->text().trimmed().toLower() : QString();
    QList<AiSessionListItemData> out;
    out.reserve(mAllItems.size());
    for (const auto &d : mAllItems) {
        if (mActiveOnly && !(d.isRunning || d.isWaitingPlan || d.isWaitingChoice || d.hasUnread || d.isActiveSelected)) {
            continue;
        }
        if (!needle.isEmpty()) {
            const bool matchTitle = d.title.toLower().contains(needle);
            const bool matchSub = d.liveSubtitle.toLower().contains(needle);
            const bool matchProj = d.projectId > 0 && QString::number(d.projectId).contains(needle);
            if (!matchTitle && !matchSub && !matchProj) continue;
        }
        out.append(d);
    }
    return out;
}

void AiSessionsSidebar::rebuildVisibleList()
{
    if (!mList) return;
    mNeedsRebuild = false;
    const QList<AiSessionListItemData> visible = filteredItems();
    const int renderCount = qMin(visible.size(), mRenderLimit);
    const QString glyph = spinnerGlyphAt(mSpinnerFrame);

    mList->setUpdatesEnabled(false);
    mList->clear();
    mRowWidgets.clear();
    mDisplayedIds.clear();
    mEditingSessionId.clear();

    for (int i = 0; i < renderCount; ++i) {
        const auto &d = visible[i];
        auto *item = new QListWidgetItem(mList);
        item->setData(Qt::UserRole, d.id);
        item->setSizeHint(QSize(160, 46));

        auto *rw = new AiSessionRowWidget(d, mDark, glyph, mList);
        rw->onActivate = [this](const QString &id) { emit sessionActivated(id); };
        rw->onStop = [this](const QString &id) { emit stopSessionRequested(id); };
        rw->onDelete = [this](const QString &id) { emit deleteSessionRequested(id); };
        rw->onRenameCommit = [this](const QString &id, const QString &newTitle) {
            emit renameSessionRequested(id, newTitle);
        };
        rw->onEditModeChanged = [this](const QString &id, bool editing) {
            mEditingSessionId = editing ? id : QString();
        };

        mList->addItem(item);
        mList->setItemWidget(item, rw);
        mRowWidgets.insert(d.id, rw);
        mDisplayedIds.append(d.id);
    }

    if (visible.size() > renderCount) {
        const int remaining = visible.size() - renderCount;
        const int step = qMin(remaining, 120);
        auto *moreItem = new QListWidgetItem(mList);
        moreItem->setFlags(Qt::NoItemFlags);
        moreItem->setSizeHint(QSize(160, 32));
        auto *moreBtn = new QPushButton(tr("Показать ещё %1 (осталось %2)").arg(step).arg(remaining), mList);
        moreBtn->setObjectName(QStringLiteral("aiFilterPill"));
        moreBtn->setCursor(Qt::PointingHandCursor);
        moreBtn->setFixedHeight(26);
        connect(moreBtn, &QPushButton::clicked, this, [this]() {
            mRenderLimit += 120;
            rebuildVisibleList();
        });
        mList->addItem(moreItem);
        mList->setItemWidget(moreItem, moreBtn);
    }

    mList->setUpdatesEnabled(true);

    const bool empty = visible.isEmpty();
    mList->setVisible(!empty);
    mEmptyLabel->setVisible(empty);
}

void AiSessionsSidebar::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    if (mNeedsRebuild) {
        rebuildVisibleList();
    }
    syncSpinnerTimerState();
}

void AiSessionsSidebar::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    if (mSpinnerTimer && mSpinnerTimer->isActive()) {
        mSpinnerTimer->stop();
    }
}

void AiSessionsSidebar::syncSpinnerTimerState()
{
    if (!mSpinnerTimer) return;
    if (!isVisible()) {
        if (mSpinnerTimer->isActive()) mSpinnerTimer->stop();
        return;
    }
    bool anyRunning = false;
    for (const auto &d : mAllItems) {
        if (d.isRunning) {
            anyRunning = true;
            break;
        }
    }
    if (anyRunning && !mSpinnerTimer->isActive()) {
        mSpinnerTimer->start();
    } else if (!anyRunning && mSpinnerTimer->isActive()) {
        mSpinnerTimer->stop();
    }
}

void AiSessionsSidebar::updateSpinnerTick()
{
    if (!isVisible()) {
        if (mSpinnerTimer) mSpinnerTimer->stop();
        return;
    }
    mSpinnerFrame = (mSpinnerFrame + 1) % 10;
    const QString glyph = spinnerGlyphAt(mSpinnerFrame);
    for (auto it = mRowWidgets.cbegin(); it != mRowWidgets.cend(); ++it) {
        if (it.value()) it.value()->updateSpinnerGlyph(glyph, mSpinnerFrame);
    }
}

void AiSessionsSidebar::applyTheme()
{
    if (mDark) {
        setStyleSheet(QStringLiteral(
            "QWidget#aiSessionsSidebar { background-color: #161b22; border: none; }"
            "QLineEdit#aiSidebarSearchEdit { background-color: #0d1117; color: #f1f5f9; border: 1px solid #30363d; border-radius: 5px; padding: 1px 7px; font-size: 8.5pt; }"
            "QLineEdit#aiSidebarSearchEdit:hover { border-color: #4b5563; }"
            "QLineEdit#aiSidebarSearchEdit:focus { border-color: #3b82f6; background-color: #0f1622; }"
            "QListWidget#aiSessionsList { background-color: transparent; outline: none; }"
            "QListWidget#aiSessionsList::item { background: transparent; border: none; padding: 0px; }"
            "QListWidget#aiSessionsList::item:selected { background: transparent; }"
            "QListWidget#aiSessionsList::item:hover { background: transparent; }"
            "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; }"
            "QScrollBar::handle:vertical { background: #334155; border-radius: 3px; min-height: 24px; }"
            "QScrollBar::handle:vertical:hover { background: #60a5fa; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
            "QScrollBar:horizontal { background: transparent; height: 7px; margin: 1px 2px; }"
            "QScrollBar::handle:horizontal { background: #334155; border-radius: 3px; min-width: 24px; }"
            "QScrollBar::handle:horizontal:hover { background: #60a5fa; }"
            "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; }"
            "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
            "QAbstractScrollArea::corner { background: transparent; border: none; }"
            "QPushButton#aiSidebarNewBtn { background-color: #1f6feb; color: #ffffff; border: 1px solid #388bfd; "
            "  border-radius: 5px; padding: 1px 10px; font-weight: bold; font-size: 8.5pt; }"
            "QPushButton#aiSidebarNewBtn:hover { background-color: #388bfd; border-color: #79c0ff; }"
            "QPushButton#aiSidebarNewBtn:pressed { background-color: #1a56db; padding-top: 2px; }"
            "QPushButton#aiFilterPill { background-color: #21262d; color: #9ca3af; border: 1px solid #30363d; "
            "  border-radius: 5px; padding: 1px 6px; font-size: 8pt; }"
            "QPushButton#aiFilterPill:hover { background-color: #283241; border-color: #4b6285; color: #f1f5f9; }"
            "QPushButton#aiFilterPill:pressed { background-color: #1b2533; }"
            "QPushButton#aiFilterPill:checked { background-color: #1f3350; color: #93c5fd; border-color: #3b82f6; font-weight: bold; }"
            "QPushButton#aiFilterPill:checked:hover { background-color: #264066; border-color: #60a5fa; color: #ffffff; }"
            "QToolButton#aiSidebarIconBtn { background-color: #21262d; color: #cbd5e1; border: 1px solid #30363d; border-radius: 5px; padding: 0px; font-size: 9.5pt; }"
            "QToolButton#aiSidebarIconBtn:hover { background-color: #283548; border-color: #3b82f6; color: #ffffff; }"
            "QToolButton#aiSidebarIconBtn:pressed { background-color: #1e293b; padding-top: 1px; }"
            "QToolButton#aiSidebarCloseBtn { background-color: #21262d; color: #cbd5e1; border: 1px solid #30363d; border-radius: 5px; padding: 0px; font-size: 11pt; font-weight: bold; }"
            "QToolButton#aiSidebarCloseBtn:hover { background-color: #dc2626; border-color: #f87171; color: #ffffff; }"
            "QToolButton#aiSidebarCloseBtn:pressed { background-color: #991b1b; padding-top: 1px; }") + AiDialogTheme::placeholderStyle(mDark));
        if (mHeaderTitle) mHeaderTitle->setStyleSheet(QStringLiteral("color: #f1f5f9; background: transparent;"));
    } else {
        setStyleSheet(QStringLiteral(
            "QWidget#aiSessionsSidebar { background-color: #f8fafc; border: none; }"
            "QLineEdit#aiSidebarSearchEdit { background-color: #ffffff; color: #0f172a; border: 1px solid #cbd5e1; border-radius: 5px; padding: 1px 7px; font-size: 8.5pt; }"
            "QLineEdit#aiSidebarSearchEdit:hover { border-color: #94a3b8; }"
            "QLineEdit#aiSidebarSearchEdit:focus { border-color: #2563eb; }"
            "QListWidget#aiSessionsList { background-color: transparent; outline: none; }"
            "QListWidget#aiSessionsList::item { background: transparent; border: none; padding: 0px; }"
            "QListWidget#aiSessionsList::item:selected { background: transparent; }"
            "QListWidget#aiSessionsList::item:hover { background: transparent; }"
            "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; }"
            "QScrollBar::handle:vertical { background: #cbd5e1; border-radius: 3px; min-height: 24px; }"
            "QScrollBar::handle:vertical:hover { background: #3b82f6; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
            "QScrollBar:horizontal { background: transparent; height: 7px; margin: 1px 2px; }"
            "QScrollBar::handle:horizontal { background: #cbd5e1; border-radius: 3px; min-width: 24px; }"
            "QScrollBar::handle:horizontal:hover { background: #3b82f6; }"
            "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; }"
            "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
            "QAbstractScrollArea::corner { background: transparent; border: none; }"
            "QPushButton#aiSidebarNewBtn { background-color: #2563eb; color: #ffffff; border: 1px solid #1d4ed8; "
            "  border-radius: 5px; padding: 1px 10px; font-weight: bold; font-size: 8.5pt; }"
            "QPushButton#aiSidebarNewBtn:hover { background-color: #1d4ed8; border-color: #1e40af; }"
            "QPushButton#aiSidebarNewBtn:pressed { background-color: #1e3a8a; padding-top: 2px; }"
            "QPushButton#aiFilterPill { background-color: #ffffff; color: #64748b; border: 1px solid #cbd5e1; "
            "  border-radius: 5px; padding: 1px 6px; font-size: 8pt; }"
            "QPushButton#aiFilterPill:hover { background-color: #eff6ff; border-color: #93c5fd; color: #1d4ed8; }"
            "QPushButton#aiFilterPill:pressed { background-color: #dbeafe; }"
            "QPushButton#aiFilterPill:checked { background-color: #e8f1fd; color: #1d4ed8; border-color: #60a5fa; font-weight: bold; }"
            "QPushButton#aiFilterPill:checked:hover { background-color: #dbeafe; border-color: #2563eb; }"
            "QToolButton#aiSidebarIconBtn { background-color: #ffffff; color: #475569; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px; font-size: 9.5pt; }"
            "QToolButton#aiSidebarIconBtn:hover { background-color: #eff6ff; border-color: #60a5fa; color: #1d4ed8; }"
            "QToolButton#aiSidebarIconBtn:pressed { background-color: #dbeafe; padding-top: 1px; }"
            "QToolButton#aiSidebarCloseBtn { background-color: #ffffff; color: #475569; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px; font-size: 11pt; font-weight: bold; }"
            "QToolButton#aiSidebarCloseBtn:hover { background-color: #dc2626; border-color: #b91c1c; color: #ffffff; }"
            "QToolButton#aiSidebarCloseBtn:pressed { background-color: #991b1b; padding-top: 1px; }") + AiDialogTheme::placeholderStyle(mDark));
        if (mHeaderTitle) mHeaderTitle->setStyleSheet(QStringLiteral("color: #0f172a; background: transparent;"));
    }
    if (mCloseBtn) AiDialogTheme::applyIconToolButton(mCloseBtn, AiIcon::Close, mDark, true, 23, 11);
    if (mCleanupBtn) {
        AiDialogTheme::applyIconToolButton(mCleanupBtn, AiIcon::Broom, mDark, false, 23, 12);
        mCleanupBtn->setFixedSize(23, 21);
    }
}
