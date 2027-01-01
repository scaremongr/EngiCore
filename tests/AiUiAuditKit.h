#ifndef AIUIAUDITKIT_H
#define AIUIAUDITKIT_H

#include <QAbstractButton>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateEdit>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGroupBox>
#include <QHeaderView>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRect>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QString>
#include <QStringList>
#include <QTabBar>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QWidget>

#ifdef QT_PDF_LIB
#include <QPdfDocument>
#endif

#include <atomic>
#include <chrono>
#include <thread>

/// Report returned by AiUiGeometryLinter::auditWidget().
struct AiUiLintReport {
    bool ok = true;
    int checkedWidgets = 0;
    QString context;
    QStringList issues;

    QJsonObject toJson() const
    {
        QJsonArray arr;
        for (const QString &s : issues) arr.append(s);
        return QJsonObject{
            {QStringLiteral("context"), context},
            {QStringLiteral("ok"), ok},
            {QStringLiteral("checked_widgets"), checkedWidgets},
            {QStringLiteral("issues"), arr}
        };
    }

    QString summary() const
    {
        if (ok) {
            return QStringLiteral("[%1] OK (%2 widgets checked)").arg(context).arg(checkedWidgets);
        }
        return QStringLiteral("[%1] FAIL (%2 issues across %3 widgets):\n  - %4")
            .arg(context)
            .arg(issues.size())
            .arg(checkedWidgets)
            .arg(issues.join(QStringLiteral("\n  - ")));
    }
};

/// Automated Qt Widget Geometry Linter — catches collapsed inputs, clipped buttons,
/// overlapping sibling interactive controls, out-of-bounds widgets, and horizontal scroll overflow.
class AiUiGeometryLinter
{
public:
    static QString describeWidget(const QWidget *w)
    {
        if (!w) return QStringLiteral("<null>");
        const QString cls = QString::fromLatin1(w->metaObject()->className());
        QString label = w->objectName();
        if (label.isEmpty()) {
            if (const auto *btn = qobject_cast<const QAbstractButton *>(w)) {
                label = btn->text().left(32);
            } else if (const auto *le = qobject_cast<const QLineEdit *>(w)) {
                label = le->placeholderText().left(28);
            } else if (const auto *cb = qobject_cast<const QComboBox *>(w)) {
                label = cb->currentText().left(28);
            } else if (const auto *lbl = qobject_cast<const QLabel *>(w)) {
                label = lbl->text().left(28);
            }
        }
        return QStringLiteral("%1(%2)[%3,%4 %5x%6]")
            .arg(cls, label.replace(QLatin1Char('\n'), QLatin1Char(' ')))
            .arg(w->x()).arg(w->y()).arg(w->width()).arg(w->height());
    }

    static bool isInteractiveSibling(const QWidget *w)
    {
        return qobject_cast<const QPushButton *>(w) ||
               qobject_cast<const QToolButton *>(w) ||
               qobject_cast<const QCheckBox *>(w) ||
               qobject_cast<const QRadioButton *>(w) ||
               qobject_cast<const QComboBox *>(w) ||
               qobject_cast<const QLineEdit *>(w) ||
               qobject_cast<const QAbstractSpinBox *>(w) ||
               qobject_cast<const QPlainTextEdit *>(w) ||
               qobject_cast<const QTextEdit *>(w) ||
               qobject_cast<const QTableWidget *>(w) ||
               qobject_cast<const QListWidget *>(w);
    }

    static bool isSegmentedOrClusterControl(const QWidget *w)
    {
        if (!w) return false;
        if (w->property("aiSegment").toBool()) return true;
        const QString on = w->objectName();
        if (on.contains(QLatin1String("Seg"), Qt::CaseSensitive) ||
            on == QLatin1String("aiAdminBlockedTabBtn") ||
            on == QLatin1String("aiAdminConfTabBtn") ||
            on.startsWith(QLatin1String("qt_"))) {
            return true;
        }
        return false;
    }

    static QString extractPlainText(const QString &raw, Qt::TextFormat fmt)
    {
        if (fmt == Qt::PlainText) return raw;
        if (fmt == Qt::RichText || (fmt == Qt::AutoText && raw.contains(QLatin1Char('<')) && raw.contains(QLatin1Char('>')))) {
            QTextDocument doc;
            doc.setHtml(raw);
            return doc.toPlainText();
        }
        return raw;
    }

    static bool isInsideScrollArea(const QWidget *w, const QWidget *root, bool *hasHorizontalBarOff = nullptr)
    {
        const QWidget *p = w ? w->parentWidget() : nullptr;
        while (p && p != root) {
            if (const auto *sa = qobject_cast<const QScrollArea *>(p)) {
                if (hasHorizontalBarOff) {
                    *hasHorizontalBarOff = (sa->horizontalScrollBarPolicy() == Qt::ScrollBarAlwaysOff);
                }
                return true;
            }
            if (const auto *asa = qobject_cast<const QAbstractScrollArea *>(p)) {
                if (asa->viewport() && w->parentWidget() == asa->viewport()) {
                    if (hasHorizontalBarOff) {
                        *hasHorizontalBarOff = false;
                    }
                    return true;
                }
            }
            p = p->parentWidget();
        }
        return false;
    }

    static bool isInternalSubControl(const QWidget *w)
    {
        const QWidget *p = w ? w->parentWidget() : nullptr;
        if (!p) return false;
        if (qobject_cast<const QComboBox *>(p)) return true;
        if (qobject_cast<const QAbstractSpinBox *>(p)) return true;
        if (qobject_cast<const QTabWidget *>(p) || qobject_cast<const QTabBar *>(p)) return true;
        if (w->objectName().startsWith(QLatin1String("qt_"))) return true;
        return false;
    }

    static QString stripMnemonicAndEmojiPrefix(QString s)
    {
        s.remove(QLatin1Char('&'));
        // Strip leading non-BMP emojis / variation selectors so QFontMetrics width isn't skewed
        while (!s.isEmpty()) {
            const uint cp = s.at(0).unicode();
            if (s.at(0).isHighSurrogate() || cp == 0xFE0F || cp == 0x200D ||
                cp == 0x2605 || cp == 0x2606 || cp == 0x26A0 || cp == 0x26D4 ||
                cp == 0x2705 || cp == 0x21BB || cp == 0x2191 || cp == 0x2193 ||
                cp == 0x25BE || cp == 0x25B8 || cp == 0x270E || cp == 0x270F) {
                if (s.at(0).isHighSurrogate() && s.size() >= 2) s.remove(0, 2);
                else s.remove(0, 1);
            } else if (s.at(0).isSpace()) {
                s.remove(0, 1);
            } else {
                break;
            }
        }
        return s.trimmed();
    }

    static void ensureOffscreenPlatformFont()
    {
#ifdef Q_OS_WIN
        static bool initialized = false;
        if (initialized) return;
        if (QGuiApplication::platformName().compare(QLatin1String("offscreen"), Qt::CaseInsensitive) != 0) {
            return;
        }
        initialized = true;
        auto hasFamily = [](const QString &name) -> bool {
            for (const QString &f : QFontDatabase::families()) {
                if (f.compare(name, Qt::CaseInsensitive) == 0) return true;
            }
            return false;
        };
        if (!hasFamily(QStringLiteral("Segoe UI"))) {
            const QString winDir = qEnvironmentVariable("WINDIR", QStringLiteral("C:\\Windows"));
            const QString fontsDir = QDir(winDir).filePath(QStringLiteral("Fonts"));
            const QStringList candidates = {
                QStringLiteral("segoeui.ttf"),
                QStringLiteral("segoeuib.ttf"),
                QStringLiteral("segoeuii.ttf"),
                QStringLiteral("segoeuiz.ttf"),
                QStringLiteral("consola.ttf"),
                QStringLiteral("consolab.ttf"),
                QStringLiteral("arial.ttf"),
                QStringLiteral("arialbd.ttf"),
            };
            for (const QString &ttf : candidates) {
                const QString fullPath = QDir(fontsDir).filePath(ttf);
                if (QFileInfo::exists(fullPath)) {
                    QFontDatabase::addApplicationFont(fullPath);
                }
            }
        }
        QFont::insertSubstitutions(
            QStringLiteral("monospace"),
            {QStringLiteral("Consolas"), QStringLiteral("Courier New"), QStringLiteral("Segoe UI")});
        QFont::insertSubstitutions(
            QStringLiteral("Courier"),
            {QStringLiteral("Consolas"), QStringLiteral("Courier New")});
        if (hasFamily(QStringLiteral("Segoe UI"))) {
            QApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
        } else if (hasFamily(QStringLiteral("Arial"))) {
            QApplication::setFont(QFont(QStringLiteral("Arial"), 9));
        }
#endif
    }

    static AiUiLintReport auditWidget(QWidget *root,
                                      const QString &contextLabel,
                                      bool checkScrollOverflow = true)
    {
        ensureOffscreenPlatformFont();
        AiUiLintReport rep;
        rep.context = contextLabel;
        if (!root) {
            rep.ok = false;
            rep.issues.append(QStringLiteral("Root widget is null"));
            return rep;
        }

        // Flush pending geometry & layout passes
        root->ensurePolished();
        QApplication::processEvents();
        if (root->layout()) root->layout()->activate();
        QApplication::processEvents();

        const auto allWidgets = root->findChildren<QWidget *>();
        QSet<const QWidget *> checkedParents;

        for (QWidget *w : allWidgets) {
            if (!w || !w->isVisibleTo(root)) continue;
            if (isInternalSubControl(w)) continue;

            // 1. Check horizontal overflow inside QScrollArea
            if (checkScrollOverflow) {
                if (const auto *sa = qobject_cast<const QScrollArea *>(w)) {
                    if (sa->widget() && sa->viewport() && sa->viewport()->width() >= 120) {
                        const int contentW = sa->widget()->width();
                        const int vpW = sa->viewport()->width();
                        if (contentW > vpW + 28) {
                            rep.issues.append(QStringLiteral("SCROLL_OVERFLOW: %1 contentW=%2 > viewportW=%3")
                                                  .arg(describeWidget(sa)).arg(contentW).arg(vpW));
                        }
                    }
                }
            }

            // 1b. Conservative contrast sanity check for rich-text viewers / editors
            if (qobject_cast<const QTextBrowser *>(w) || qobject_cast<const QPlainTextEdit *>(w)) {
                const QString txt = [&]() -> QString {
                    if (const auto *tb = qobject_cast<const QTextBrowser *>(w)) return tb->toPlainText().trimmed();
                    if (const auto *pe = qobject_cast<const QPlainTextEdit *>(w)) return pe->toPlainText().trimmed();
                    return QString();
                }();
                if (!txt.isEmpty()) {
                    const QColor bg = w->palette().color(QPalette::Base);
                    const QColor fg = w->palette().color(QPalette::Text);
                    if (bg.isValid() && fg.isValid()) {
                        const int bgLum = (bg.red() * 299 + bg.green() * 587 + bg.blue() * 114) / 1000;
                        const int fgLum = (fg.red() * 299 + fg.green() * 587 + fg.blue() * 114) / 1000;
                        if (qAbs(bgLum - fgLum) < 35) {
                            rep.issues.append(QStringLiteral("LOW_CONTRAST: %1 bgLum=%2 fgLum=%3")
                                                  .arg(describeWidget(w)).arg(bgLum).arg(fgLum));
                        }
                    }
                }
            }

            // 1c. QTabBar tab label truncation check
            if (const auto *tb = qobject_cast<const QTabBar *>(w)) {
                const QFontMetrics fm(tb->font());
                for (int i = 0; i < tb->count(); ++i) {
                    const QString clean = stripMnemonicAndEmojiPrefix(tb->tabText(i));
                    if (clean.size() < 2) continue;
                    const QRect tr = tb->tabRect(i);
                    if (tr.isEmpty() || tr.width() < 24) continue;
                    const int needW = fm.horizontalAdvance(clean) + 12;
                    if (tr.width() + 4 < needW) {
                        rep.issues.append(QStringLiteral("TAB_TEXT_CLIP: %1 tab[%2]='%3' w=%4 needs>=%5")
                                              .arg(describeWidget(tb)).arg(i).arg(clean).arg(tr.width()).arg(needW));
                    }
                }
            }

            // 1d. QGroupBox title truncation & title/content overlap check
            if (const auto *gb = qobject_cast<const QGroupBox *>(w)) {
                const QString clean = stripMnemonicAndEmojiPrefix(gb->title());
                if (clean.size() >= 3 && gb->width() >= 40) {
                    const QFontMetrics fm(gb->font());
                    const int needW = fm.horizontalAdvance(clean) + (gb->isCheckable() ? 34 : 16);
                    if (gb->width() + 4 < needW) {
                        rep.issues.append(QStringLiteral("GROUPBOX_TEXT_CLIP: %1 needs>=%2px for '%3'")
                                              .arg(describeWidget(gb)).arg(needW).arg(clean));
                    }
                }
                if (!gb->title().trimmed().isEmpty()) {
                    const QFontMetrics fm(gb->font());
                    const int titleBottom = 7 + qMax(gb->isCheckable() ? 16 : 0, fm.height());
                    for (QWidget *cw : gb->findChildren<QWidget *>()) {
                        if (!cw || cw == gb || !cw->isVisibleTo(root)) continue;
                        if (isInternalSubControl(cw)) continue;
                        if (!isInteractiveSibling(cw) && !qobject_cast<const QLabel *>(cw)) continue;
                        const int topInGb = cw->mapTo(const_cast<QGroupBox *>(gb), QPoint(0, 0)).y();
                        if (topInGb < titleBottom + 3) {
                            rep.issues.append(QStringLiteral("GROUPBOX_TITLE_OVERLAP: %1 titleBottom=%2 child=%3 topY=%4")
                                                  .arg(describeWidget(gb)).arg(titleBottom)
                                                  .arg(describeWidget(cw)).arg(topInGb));
                        }
                    }
                }
            }

            // 1e. QHeaderView horizontal column header truncation check
            if (const auto *hv = qobject_cast<const QHeaderView *>(w)) {
                if (hv->orientation() == Qt::Horizontal && hv->model()) {
                    const QFontMetrics fm(hv->font());
                    for (int c = 0; c < hv->count(); ++c) {
                        if (hv->isSectionHidden(c)) continue;
                        const int secW = hv->sectionSize(c);
                        if (secW <= 0) continue;
                        const QString hdr = hv->model()->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString().simplified();
                        if (hdr.size() < 3) continue;
                        const int needW = fm.horizontalAdvance(hdr) + 10;
                        if (secW + 4 < needW) {
                            rep.issues.append(QStringLiteral("HEADER_TEXT_CLIP: %1 col[%2]='%3' w=%4 needs>=%5")
                                                  .arg(describeWidget(hv)).arg(c).arg(hdr).arg(secW).arg(needW));
                        }
                    }
                }
            }

            // 1f. QLabel text truncation check (previously completely skipped!)
            if (const auto *lbl = qobject_cast<const QLabel *>(w)) {
                if (!lbl->property("aiAllowElide").toBool() &&
                    lbl->objectName() != QLatin1String("aiPreviewTitle") &&
                    !(lbl->sizePolicy().horizontalPolicy() == QSizePolicy::Ignored && !lbl->wordWrap())) {
                    const QString rawTxt = lbl->text();
                    const QString plain = extractPlainText(rawTxt, lbl->textFormat()).trimmed();
                    if (!plain.isEmpty() && !lbl->pixmap(Qt::ReturnByValue).size().isValid()) {
                        const QMargins cm = lbl->contentsMargins();
                        const int padH = cm.left() + cm.right() + lbl->margin() * 2;
                        const int availW = lbl->width() - padH;
                        const QFontMetrics fm(lbl->font());
                        if (!lbl->wordWrap() && !plain.contains(QLatin1Char('\n'))) {
                            const int needW = fm.horizontalAdvance(plain);
                            if (availW > 0 && needW > availW + 6) {
                                rep.issues.append(QStringLiteral("LABEL_TEXT_CLIP: %1 availW=%2 needs>=%3 for '%4'")
                                                      .arg(describeWidget(lbl)).arg(availW).arg(needW).arg(plain.left(40)));
                            }
                            if (lbl->height() > 0 && lbl->height() < fm.height() - 1) {
                                rep.issues.append(QStringLiteral("LABEL_HEIGHT_CLIP: %1 h=%2 fmH=%3")
                                                      .arg(describeWidget(lbl)).arg(lbl->height()).arg(fm.height()));
                            }
                        } else if (lbl->wordWrap() && lbl->hasHeightForWidth() && lbl->width() >= 40) {
                            const int needH = lbl->heightForWidth(lbl->width());
                            if (needH > lbl->height() + 6) {
                                rep.issues.append(QStringLiteral("LABEL_WRAP_CLIP: %1 h=%2 needs>=%3 for '%4'")
                                                      .arg(describeWidget(lbl)).arg(lbl->height()).arg(needH).arg(plain.left(40)));
                            }
                        }
                    }
                }
            }

            if (!isInteractiveSibling(w)) continue;
            ++rep.checkedWidgets;

            const QWidget *parent = w->parentWidget();
            const int parentW = parent ? parent->width() : root->width();
            const int parentH = parent ? parent->height() : root->height();

            // 2. Zero or severely squished interactive widgets
            const bool isToolIcon = qobject_cast<const QToolButton *>(w) != nullptr;
            const auto *chkOnly = qobject_cast<const QCheckBox *>(w);
            const bool isIndicatorOnlyCheck = chkOnly && chkOnly->text().trimmed().isEmpty();
            if (isIndicatorOnlyCheck) {
                if (w->width() < 10 || w->height() < 10) {
                    rep.issues.append(QStringLiteral("SQUISHED_CHECK: %1").arg(describeWidget(w)));
                }
            } else if (!isToolIcon) {
                const int minHeight = qobject_cast<const QCheckBox *>(w) ? 16 : 18;
                if (w->width() < 22 || w->height() < minHeight) {
                    rep.issues.append(QStringLiteral("SQUISHED: %1").arg(describeWidget(w)));
                }
            } else {
                if (w->width() < 16 || w->height() < 16) {
                    rep.issues.append(QStringLiteral("SQUISHED_TOOLBTN: %1").arg(describeWidget(w)));
                }
            }

            // 3. Collapsed QLineEdit / expanding QComboBox when parent row has ample width
            if (const auto *le = qobject_cast<const QLineEdit *>(w)) {
                Q_UNUSED(le);
                if (parentW >= 280 && w->width() < 80) {
                    rep.issues.append(QStringLiteral("COLLAPSED_INPUT: %1 inside parentW=%2")
                                          .arg(describeWidget(w)).arg(parentW));
                }
            } else if (const auto *cb = qobject_cast<const QComboBox *>(w)) {
                const bool isExpanding = (cb->sizePolicy().horizontalPolicy() == QSizePolicy::Expanding);
                if (parentW >= 280 && (isExpanding ? cb->width() < 80 : cb->width() < 56)) {
                    rep.issues.append(QStringLiteral("COLLAPSED_INPUT: %1 inside parentW=%2")
                                          .arg(describeWidget(w)).arg(parentW));
                }
            }

            // 3b. Multi-line editable text fields must be tall enough AND vertically resizable!
            // Exempt the single-row-expanding chat composer input inside aiComposerCard.
            const bool isChatComposerInput =
                w->parentWidget() && w->parentWidget()->objectName() == QLatin1String("aiComposerCard");
            if (!qobject_cast<const QTextBrowser *>(w) && !isChatComposerInput) {
                const QPlainTextEdit *pte = qobject_cast<const QPlainTextEdit *>(w);
                const QTextEdit *te = qobject_cast<const QTextEdit *>(w);
                if ((pte && !pte->isReadOnly()) || (te && !te->isReadOnly())) {
                    if (!w->property("aiCompactEditor").toBool()) {
                        if (w->height() < 80) {
                            rep.issues.append(QStringLiteral("CRAMPED_TEXT_EDITOR: %1 h=%2 (<80px)")
                                                  .arg(describeWidget(w)).arg(w->height()));
                        }
                        if (w->maximumHeight() < 200 ||
                            w->sizePolicy().verticalPolicy() == QSizePolicy::Fixed) {
                            rep.issues.append(QStringLiteral("UNRESIZABLE_TEXT_EDITOR: %1 maxH=%2 vPolicy=%3")
                                                  .arg(describeWidget(w)).arg(w->maximumHeight())
                                                  .arg(static_cast<int>(w->sizePolicy().verticalPolicy())));
                        }
                    }
                }
            }

            // 4. Button / ToolButton / CheckBox / RadioButton / SpinBox text truncation checks
            if (const auto *btn = qobject_cast<const QPushButton *>(w)) {
                const QString clean = stripMnemonicAndEmojiPrefix(btn->text());
                if (clean.size() >= 3) {
                    QFont mf = btn->font();
                    const QString aiRole = btn->property("aiRole").toString();
                    const QString pName = btn->parentWidget() ? btn->parentWidget()->objectName() : QString();
                    const bool isCompactBar = (pName == QLatin1String("aiModeBar") || pName == QLatin1String("aiChoicesBar"));
                    int padW = isCompactBar ? 10 : 12;
                    if (aiRole == QLatin1String("segment")) {
                        mf.setWeight(QFont::DemiBold);
                        padW = 18;
                    } else if (aiRole == QLatin1String("primary")) {
                        mf.setWeight(QFont::DemiBold);
                        padW = 14;
                    }
                    const QFontMetrics fm(mf);
                    const int iconW = btn->icon().isNull() ? 0 : (btn->iconSize().width() + 5);
                    const int arrowW = btn->menu() ? 14 : 0;
                    const int neededTextW = fm.horizontalAdvance(clean) + iconW + arrowW + padW;
                    if (btn->width() < neededTextW) {
                        rep.issues.append(QStringLiteral("BUTTON_TEXT_CLIP: %1 needs>=%2px for '%3'")
                                              .arg(describeWidget(btn)).arg(neededTextW).arg(clean));
                    }
                }
            } else if (qobject_cast<const QSpinBox *>(w) || qobject_cast<const QDoubleSpinBox *>(w)) {
                const auto *sb = qobject_cast<const QAbstractSpinBox *>(w);
                const QString txt = sb->text().trimmed();
                if (!txt.isEmpty()) {
                    const QFontMetrics fm(sb->font());
                    const int neededW = fm.horizontalAdvance(txt) + 26;
                    if (sb->width() + 2 < neededW) {
                        rep.issues.append(QStringLiteral("SPINBOX_TEXT_CLIP: %1 needs>=%2px for '%3'")
                                              .arg(describeWidget(sb)).arg(neededW).arg(txt));
                    }
                }
            } else if (const auto *tb = qobject_cast<const QToolButton *>(w)) {
                if (tb->toolButtonStyle() != Qt::ToolButtonIconOnly) {
                    const QString clean = stripMnemonicAndEmojiPrefix(tb->text());
                    if (clean.size() >= 2) {
                        const QFontMetrics fm(tb->font());
                        const int iconW = tb->icon().isNull() ? 0 : (tb->iconSize().width() + 5);
                        const int arrowW = tb->menu() ? 12 : 0;
                        const int neededTextW = fm.horizontalAdvance(clean) + iconW + arrowW + 8;
                        if (tb->width() + 2 < neededTextW) {
                            rep.issues.append(QStringLiteral("TOOLBTN_TEXT_CLIP: %1 needs>=%2px for '%3'")
                                                  .arg(describeWidget(tb)).arg(neededTextW).arg(clean));
                        }
                    }
                }
            } else if (const auto *chk = qobject_cast<const QCheckBox *>(w)) {
                const QString clean = stripMnemonicAndEmojiPrefix(chk->text());
                if (clean.size() >= 3) {
                    const QFontMetrics fm(chk->font());
                    const int neededW = fm.horizontalAdvance(clean) + 20;
                    if (chk->width() + 4 < neededW) {
                        rep.issues.append(QStringLiteral("CHECK_TEXT_CLIP: %1 needs>=%2px for '%3'")
                                              .arg(describeWidget(chk)).arg(neededW).arg(clean));
                    }
                }
            } else if (const auto *rb = qobject_cast<const QRadioButton *>(w)) {
                const QString clean = stripMnemonicAndEmojiPrefix(rb->text());
                if (clean.size() >= 3) {
                    const QFontMetrics fm(rb->font());
                    const int neededW = fm.horizontalAdvance(clean) + 20;
                    if (rb->width() + 4 < neededW) {
                        rep.issues.append(QStringLiteral("CHECK_TEXT_CLIP: %1 needs>=%2px for '%3'")
                                              .arg(describeWidget(rb)).arg(neededW).arg(clean));
                    }
                }
            }

            // 5. Out-of-bounds clipping relative to direct parent container
            if (parent && parent != root->window()) {
                bool hBarOff = false;
                const bool inScroll = isInsideScrollArea(w, root, &hBarOff);
                if (!inScroll || hBarOff) {
                    const QRect g = w->geometry();
                    if (g.left() < -3 || g.top() < -3 ||
                        g.right() > parentW + 3 || g.bottom() > parentH + 3) {
                        rep.issues.append(QStringLiteral("OUT_OF_BOUNDS: %1 parent=%2x%3")
                                              .arg(describeWidget(w)).arg(parentW).arg(parentH));
                    }
                }
            }

            // 6. Sibling overlap & cramped-gap check (once per parent; includes visible QLabels!)
            if (parent && !checkedParents.contains(parent)) {
                checkedParents.insert(parent);
                QList<QWidget *> sibs;
                for (QObject *childObj : parent->children()) {
                    auto *cw = qobject_cast<QWidget *>(childObj);
                    if (!cw || !cw->isVisibleTo(root)) continue;
                    if (isInternalSubControl(cw)) continue;
                    const bool isLbl = qobject_cast<const QLabel *>(cw) != nullptr;
                    if (!isInteractiveSibling(cw) && !isLbl) continue;
                    sibs.append(cw);
                }
                for (int i = 0; i < sibs.size(); ++i) {
                    const QRect ri = sibs[i]->geometry();
                    const bool iInter = isInteractiveSibling(sibs[i]);
                    for (int j = i + 1; j < sibs.size(); ++j) {
                        const QRect rj = sibs[j]->geometry();
                        const QRect inter = ri.intersected(rj);
                        if (inter.width() >= 3 && inter.height() >= 3) {
                            rep.issues.append(QStringLiteral("OVERLAP: %1 <-> %2 (inter %3x%4)")
                                                  .arg(describeWidget(sibs[i]), describeWidget(sibs[j]))
                                                  .arg(inter.width()).arg(inter.height()));
                        } else if (iInter && isInteractiveSibling(sibs[j]) &&
                                   !isSegmentedOrClusterControl(sibs[i]) &&
                                   !isSegmentedOrClusterControl(sibs[j])) {
                            const QString ni = sibs[i]->objectName();
                            const QString nj = sibs[j]->objectName();
                            const bool sameAttachChip =
                                (ni == QLatin1String("aiAttachChipMain") && nj == QLatin1String("aiAttachChipClose")) ||
                                (ni == QLatin1String("aiAttachChipClose") && nj == QLatin1String("aiAttachChipMain"));
                            if (sameAttachChip) continue;
                            const int yOverlap = qMin(ri.bottom(), rj.bottom()) - qMax(ri.top(), rj.top());
                            const int xOverlap = qMin(ri.right(), rj.right()) - qMax(ri.left(), rj.left());
                            if (yOverlap >= qMin(ri.height(), rj.height()) / 2) {
                                const int hGap = qMax(ri.left() - rj.right(), rj.left() - ri.right()) - 1;
                                if (hGap >= 0 && hGap < 2) {
                                    rep.issues.append(QStringLiteral("CRAMPED_GAP: %1 <-> %2 (hGap=%3px)")
                                                          .arg(describeWidget(sibs[i]), describeWidget(sibs[j])).arg(hGap));
                                }
                            } else if (xOverlap >= qMin(ri.width(), rj.width()) / 2) {
                                const int vGap = qMax(ri.top() - rj.bottom(), rj.top() - ri.bottom()) - 1;
                                if (vGap >= 0 && vGap < 2) {
                                    rep.issues.append(QStringLiteral("CRAMPED_GAP: %1 <-> %2 (vGap=%3px)")
                                                          .arg(describeWidget(sibs[i]), describeWidget(sibs[j])).arg(vGap));
                                }
                            }
                        }
                    }
                }
            }
        }

        rep.ok = rep.issues.isEmpty();
        return rep;
    }
};

/// Records screenshots and JSON manifest entries when AICORE_UI_AUDIT_DIR is set.
class AiUiScreenshotRecorder
{
public:
    static QString auditDir()
    {
        const QString env = qEnvironmentVariable("AICORE_UI_AUDIT_DIR").trimmed();
        if (env.isEmpty()) return QString();
        QDir().mkpath(env);
        return QDir::cleanPath(env);
    }

    static bool isImageMostlyUniform(const QImage &img)
    {
        if (img.isNull() || img.width() < 20 || img.height() < 20) return true;
        const QRgb first = img.pixel(img.width() / 24, img.height() / 24);
        // Every pixel counts: a coarse grid of samples misses the few lines of text on a white page.
        const qint64 needed = qint64(img.width()) * img.height() / 200;
        qint64 diffCount = 0;
        for (int y = 0; y < img.height(); ++y) {
            for (int x = 0; x < img.width(); ++x) {
                const QRgb px = img.pixel(x, y);
                if (qAbs(qRed(px) - qRed(first)) + qAbs(qGreen(px) - qGreen(first)) + qAbs(qBlue(px) - qBlue(first)) > 15) {
                    if (++diffCount >= needed) return false;
                }
            }
        }
        return true;
    }

    static void appendManifestEntry(const QJsonObject &entry)
    {
        const QString dir = auditDir();
        if (dir.isEmpty()) return;
        const QString manifestPath = QDir(dir).filePath(QStringLiteral("ui_audit_manifest.json"));
        QJsonArray arr;
        {
            QFile rf(manifestPath);
            if (rf.open(QIODevice::ReadOnly)) {
                const QJsonDocument doc = QJsonDocument::fromJson(rf.readAll());
                if (doc.isArray()) arr = doc.array();
                rf.close();
            }
        }
        arr.append(entry);
        QFile wf(manifestPath);
        if (wf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            wf.write(QJsonDocument(arr).toJson(QJsonDocument::Indented));
            wf.close();
        }
    }

    static bool capture(QWidget *w,
                        const QString &relName,
                        const AiUiLintReport &lint,
                        QString *savedPathOut = nullptr)
    {
        if (!w) return false;
        QApplication::processEvents();
        const QPixmap pm = w->grab();
        if (pm.isNull() || pm.width() < 100 || pm.height() < 80) return false;
        const QImage img = pm.toImage();
        if (isImageMostlyUniform(img)) return false;

        const QString dir = auditDir();
        QString outPath;
        if (!dir.isEmpty()) {
            outPath = QDir(dir).filePath(relName + QStringLiteral(".png"));
            QDir().mkpath(QFileInfo(outPath).absolutePath());
            if (!pm.save(outPath, "PNG")) return false;
            QJsonObject entry = lint.toJson();
            entry.insert(QStringLiteral("kind"), QStringLiteral("ui_screenshot"));
            entry.insert(QStringLiteral("name"), relName);
            entry.insert(QStringLiteral("path"), outPath);
            entry.insert(QStringLiteral("width"), pm.width());
            entry.insert(QStringLiteral("height"), pm.height());
            appendManifestEntry(entry);
        }
        if (savedPathOut) *savedPathOut = outPath;
        return true;
    }
};

/// Background watchdog detecting GUI-thread stalls exceeding a threshold (e.g. >350 ms).
class AiUiFreezeWatchdog
{
public:
    explicit AiUiFreezeWatchdog(int beatIntervalMs = 25)
        : mBeatIntervalMs(beatIntervalMs)
    {
    }

    ~AiUiFreezeWatchdog()
    {
        stop();
    }

    void start()
    {
        if (mRunning.load()) return;
        mClock.start();
        mLastBeatMs.store(0);
        mMaxStallMs.store(0);
        mRunning.store(true);

        mTimer = new QTimer();
        mTimer->setInterval(mBeatIntervalMs);
        QObject::connect(mTimer, &QTimer::timeout, mTimer, [this]() {
            mLastBeatMs.store(mClock.elapsed());
        });
        mTimer->start();

        mThread = std::thread([this]() {
            while (mRunning.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                const qint64 now = mClock.elapsed();
                const qint64 stall = now - mLastBeatMs.load();
                qint64 prev = mMaxStallMs.load();
                while (stall > prev && !mMaxStallMs.compare_exchange_weak(prev, stall)) {}
            }
        });
    }

    qint64 stop()
    {
        if (!mRunning.exchange(false)) return mMaxStallMs.load();
        if (mThread.joinable()) mThread.join();
        if (mTimer) {
            mTimer->stop();
            delete mTimer;
            mTimer = nullptr;
        }
        return mMaxStallMs.load();
    }

private:
    int mBeatIntervalMs = 25;
    QElapsedTimer mClock;
    QTimer *mTimer = nullptr;
    std::atomic<bool> mRunning{false};
    std::atomic<qint64> mLastBeatMs{0};
    std::atomic<qint64> mMaxStallMs{0};
    std::thread mThread;
};

/// Visual sanity auditor for rendered PDF documents and PNG/JPG output artifacts.
struct AiDocVisualReport {
    bool ok = true;
    int pageCount = 0;
    QList<double> inkRatios;
    QStringList savedPngs;
    QStringList issues;
};

class AiDocumentVisualAuditor
{
public:
    static double computeInkRatio(const QImage &img)
    {
        if (img.isNull() || img.width() == 0 || img.height() == 0) return 0.0;
        qint64 ink = 0;
        const int step = (img.width() * img.height() > 1200 * 1200) ? 2 : 1;
        qint64 total = 0;
        for (int y = 0; y < img.height(); y += step) {
            for (int x = 0; x < img.width(); x += step) {
                const QRgb px = img.pixel(x, y);
                const int lum = (qRed(px) * 299 + qGreen(px) * 587 + qBlue(px) * 114) / 1000;
                if (lum < 245) ++ink;
                ++total;
            }
        }
        return total > 0 ? (double(ink) / double(total)) : 0.0;
    }

    static double computeBorderDarkRatio(const QImage &img)
    {
        if (img.isNull() || img.width() < 10 || img.height() < 10) return 0.0;
        qint64 dark = 0, total = 0;
        auto checkPx = [&](int x, int y) {
            const QRgb px = img.pixel(x, y);
            const int lum = (qRed(px) * 299 + qGreen(px) * 587 + qBlue(px) * 114) / 1000;
            if (lum < 120) ++dark;
            ++total;
        };
        for (int x = 0; x < img.width(); ++x) {
            checkPx(x, 0);
            checkPx(x, img.height() - 1);
        }
        for (int y = 1; y < img.height() - 1; ++y) {
            checkPx(0, y);
            checkPx(img.width() - 1, y);
        }
        return total > 0 ? (double(dark) / double(total)) : 0.0;
    }

    static AiDocVisualReport auditPdf(const QString &pdfPath,
                                      const QString &outputPrefix,
                                      int maxPages = 3,
                                      int dpi = 150)
    {
        AiDocVisualReport rep;
#ifdef QT_PDF_LIB
        if (!QFileInfo::exists(pdfPath)) {
            rep.ok = false;
            rep.issues.append(QStringLiteral("PDF does not exist: %1").arg(pdfPath));
            return rep;
        }
        QPdfDocument doc;
        doc.load(pdfPath);
        if (doc.status() != QPdfDocument::Status::Ready || doc.pageCount() <= 0) {
            rep.ok = false;
            rep.issues.append(QStringLiteral("PDF failed to load or has 0 pages: %1").arg(pdfPath));
            return rep;
        }
        rep.pageCount = doc.pageCount();
        const int pagesToCheck = qMin(rep.pageCount, qMax(1, maxPages));
        const QString auditRoot = AiUiScreenshotRecorder::auditDir();

        for (int p = 0; p < pagesToCheck; ++p) {
            const QSizeF ptSize = doc.pagePointSize(p);
            const int pxW = qBound(400, qRound(ptSize.width() * dpi / 72.0), 2200);
            const int pxH = qBound(400, qRound(ptSize.height() * dpi / 72.0), 2200);
            QImage raw = doc.render(p, QSize(pxW, pxH));
            if (raw.isNull()) {
                rep.ok = false;
                rep.issues.append(QStringLiteral("Page %1 rendered null").arg(p + 1));
                continue;
            }
            QImage whiteBg(raw.size(), QImage::Format_RGB32);
            whiteBg.fill(Qt::white);
            {
                QPainter pt(&whiteBg);
                pt.drawImage(0, 0, raw);
            }
            const double ink = computeInkRatio(whiteBg);
            const double borderDark = computeBorderDarkRatio(whiteBg);
            rep.inkRatios.append(ink);
            if (ink < 0.002) {
                rep.ok = false;
                rep.issues.append(QStringLiteral("Page %1 looks blank (inkRatio=%2)").arg(p + 1).arg(ink, 0, 'f', 4));
            }
            if (ink > 0.90) {
                rep.ok = false;
                rep.issues.append(QStringLiteral("Page %1 looks solid-dark/corrupt (inkRatio=%2)").arg(p + 1).arg(ink, 0, 'f', 4));
            }
            if (borderDark > 0.80) {
                rep.ok = false;
                rep.issues.append(QStringLiteral("Page %1 border clipped (borderDark=%2)").arg(p + 1).arg(borderDark, 0, 'f', 3));
            }

            if (!auditRoot.isEmpty()) {
                const QString rel = QStringLiteral("docs/%1_p%2").arg(outputPrefix).arg(p + 1);
                const QString outPath = QDir(auditRoot).filePath(rel + QStringLiteral(".png"));
                QDir().mkpath(QFileInfo(outPath).absolutePath());
                whiteBg.save(outPath, "PNG");
                rep.savedPngs.append(outPath);
                QJsonArray issArr;
                for (const QString &s : rep.issues) issArr.append(s);
                AiUiScreenshotRecorder::appendManifestEntry(QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("doc_render")},
                    {QStringLiteral("name"), rel},
                    {QStringLiteral("path"), outPath},
                    {QStringLiteral("width"), whiteBg.width()},
                    {QStringLiteral("height"), whiteBg.height()},
                    {QStringLiteral("ink_ratio"), ink},
                    {QStringLiteral("border_dark_ratio"), borderDark},
                    {QStringLiteral("ok"), rep.issues.isEmpty()},
                    {QStringLiteral("issues"), issArr}
                });
            }
        }
#else
        Q_UNUSED(pdfPath);
        Q_UNUSED(outputPrefix);
        Q_UNUSED(maxPages);
        Q_UNUSED(dpi);
        rep.ok = false;
        rep.issues.append(QStringLiteral("QT_PDF_LIB not enabled in this target"));
#endif
        return rep;
    }

    static AiDocVisualReport auditImageFile(const QString &imgPath, const QString &outputPrefix)
    {
        AiDocVisualReport rep;
        QImage img(imgPath);
        if (img.isNull() || img.width() < 200 || img.height() < 200) {
            rep.ok = false;
            rep.issues.append(QStringLiteral("Image invalid or too small: %1 (%2x%3)")
                                  .arg(imgPath).arg(img.width()).arg(img.height()));
            return rep;
        }
        rep.pageCount = 1;
        const double ink = computeInkRatio(img);
        rep.inkRatios.append(ink);
        if (ink < 0.002) {
            rep.ok = false;
            rep.issues.append(QStringLiteral("Image looks blank (inkRatio=%1)").arg(ink, 0, 'f', 4));
        }
        if (ink > 0.90) {
            rep.ok = false;
            rep.issues.append(QStringLiteral("Image looks solid-dark/corrupt (inkRatio=%1)").arg(ink, 0, 'f', 4));
        }
        const QString auditRoot = AiUiScreenshotRecorder::auditDir();
        if (!auditRoot.isEmpty()) {
            const QString rel = QStringLiteral("docs/%1").arg(outputPrefix);
            const QString outPath = QDir(auditRoot).filePath(rel + QStringLiteral(".png"));
            QDir().mkpath(QFileInfo(outPath).absolutePath());
            img.save(outPath, "PNG");
            rep.savedPngs.append(outPath);
            QJsonArray issArr;
            for (const QString &s : rep.issues) issArr.append(s);
            AiUiScreenshotRecorder::appendManifestEntry(QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("doc_render")},
                {QStringLiteral("name"), rel},
                {QStringLiteral("path"), outPath},
                {QStringLiteral("width"), img.width()},
                {QStringLiteral("height"), img.height()},
                {QStringLiteral("ink_ratio"), ink},
                {QStringLiteral("ok"), rep.issues.isEmpty()},
                {QStringLiteral("issues"), issArr}
            });
        }
        return rep;
    }
};

#endif // AIUIAUDITKIT_H
