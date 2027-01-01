#ifndef AIDIALOGTHEME_H
#define AIDIALOGTHEME_H

#include "AiCoreUi_global.h"

#include <QColor>
#include <QIcon>
#include <QList>
#include <QString>

class QListWidget;
class QTableWidget;
class QTabWidget;
class QToolButton;
class QWidget;

enum class AiIcon {
    Models,
    Shield,
    ChatAgent,
    Globe,
    FolderBan,
    Server,
    Activity,
    Book,
    Clock,
    Plus,
    Copy,
    Trash,
    Star,
    ArrowUp,
    ArrowDown,
    Refresh,
    Check,
    Eye,
    EyeOff,
    Search,
    Download,
    Play,
    Beaker,
    Lock,
    Building,
    Home,
    Cloud,
    Terminal,
    Sliders,
    Close,
    Edit,
    FileText,
    Folder,
    Pause,
    Stop,
    Bolt,
    Pin,
    Broom,
    Undo,
    ExternalLink,
    ChevronLeft,
    ChevronRight,
    Minus,
    Cube,
    Columns,
    Diff,
    MoreHorizontal,
    Settings,
    Paperclip
};

struct AiDialogPalette {
    QColor window;
    QColor sidebar;
    QColor card;
    QColor cardBorder;
    QColor inputBg;
    QColor inputBorder;
    QColor accent;
    QColor accentHover;
    QColor accentSoft;
    QColor accentText;
    QColor textPrimary;
    QColor textSecondary;
    QColor textMuted;
    QColor divider;
    QColor danger;
    QColor dangerSoft;
    QColor success;
    QColor warn;
    QColor warnSoft;
};

struct AiSidebarNavItem {
    QString label;
    AiIcon icon;
};

enum class AiCalloutKind {
    Info,
    Warn,
    Danger,
    Success
};

/// Shared modern engineering design system for AiCore & VProject configuration dialogs.
/// Matches AiChatDockWidget's palette in both Light and Dark modes, eliminating legacy
/// Win32 bevels, triple-nested borders, and missing-glyph emoji boxes.
class AICOREUI_EXPORT AiDialogTheme
{
public:
    static bool isDark(const QWidget *widget = nullptr);
    static AiDialogPalette palette(bool dark);

    /// Registers Segoe UI Emoji / Symbol font substitution once per process so styled
    /// widgets never render missing-glyph tofu boxes on Windows.
    static void ensureFontFallbacks();

    /// Applies the unified QPalette + QSS stylesheet onto any configuration dialog or modal.
    static void apply(QWidget *dialog, bool dark);

    /// Asks before something is lost. The safe answer is the default one and the answer to Esc.
    static bool confirm(QWidget *parent, const QString &title, const QString &whatHappens, const QString &question,
                        const QString &yesText, const QString &noText);

    /// Builds a crisp anti-aliased HiDPI (1x + 2x DPR) QPainter vector icon.
    static QIcon icon(AiIcon id, const QColor &color, int logicalSize = 16);
    static QIcon navIcon(AiIcon id, bool dark, int logicalSize = 16);
    static QIcon buttonIcon(AiIcon id, bool dark, bool primary = false, int logicalSize = 15);

    /// Builds a mathematically pixel-centered icon-only QToolButton (zero text baseline shift).
    /// Eliminates off-center `×`, `✎`, `↗`, `⏸` glyphs on cards, lists, and toolbars.
    static QToolButton *makeIconToolButton(AiIcon id,
                                           bool dark,
                                           const QString &tooltip,
                                           bool dangerHover = false,
                                           int boxSize = 22,
                                           int iconSize = 12,
                                           QWidget *parent = nullptr);

    /// Updates a QToolButton with a multi-state (Normal / Active-Hover / Disabled) centered vector icon.
    static void applyIconToolButton(QToolButton *btn,
                                    AiIcon id,
                                    bool dark,
                                    bool dangerHover = false,
                                    int boxSize = 22,
                                    int iconSize = 12,
                                    const QColor &normalOverride = QColor(),
                                    const QColor &hoverOverride = QColor());

    /// Creates a modern left sidebar navigation list bound two-way to a QTabWidget
    /// whose tabBar is hidden (preserving QTabWidget in the widget tree for tests).
    static QListWidget *createBoundSidebar(QTabWidget *tabs,
                                           const QList<AiSidebarNavItem> &items,
                                           bool dark,
                                           int sidebarWidth = 156,
                                           QWidget *parent = nullptr);

    /// Applies clean modern table styling (hides useless row numbers, subtle grid, crisp headers).
    static void styleDataTable(QTableWidget *table, int rowHeight = 28);

    /// Returns a clean rounded callout banner QSS string for QLabel.
    static QString calloutStyle(AiCalloutKind kind, bool dark, int padV = 7, int padH = 10);

    /// Styles a top-level footer bar frame (subtle top border + card background).
    static QString footerBarStyle(bool dark);
    static QString placeholderStyle(bool dark);
    static QString iconToolButtonStyle(bool dark, bool dangerHover);

    /// Styles a left sidebar container frame (subtle right border + sidebar surface).
    static QString sidebarFrameStyle(bool dark);

    /// Styles a flat rounded card QFrame.
    static QString cardFrameStyle(bool dark);

    /// Styles a subtle vertical divider line (1px) for KPI ribbons or toolbars.
    static QString dividerStyle(bool dark);
};

#endif // AIDIALOGTHEME_H
