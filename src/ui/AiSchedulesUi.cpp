#include "AiSchedulesUi.h"
#include "AiDialogTheme.h"
#include "AiSchedulerManager.h"
#include "runtime/AiRunCheckpointStore.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTimeEdit>
#include <QEnterEvent>
#include <QFont>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QScreen>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>

namespace {

// ============================================================================
// AiScheduleCardWidget — sleek dark/light card row for a single scheduled task
// ============================================================================
class AiScheduleCardWidget : public QFrame
{
public:
    explicit AiScheduleCardWidget(const AiScheduledTask &task,
                                  bool dark,
                                  QWidget *parent = nullptr)
        : QFrame(parent)
        , mTask(task)
        , mDark(dark)
    {
        setObjectName(QStringLiteral("aiScheduleCard"));
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(9, 7, 8, 7);
        root->setSpacing(3);

        // Row 1: status dot + title + project badge + action buttons
        auto *topRow = new QHBoxLayout();
        topRow->setContentsMargins(0, 0, 0, 0);
        topRow->setSpacing(5);

        auto *dot = new QLabel(this);
        dot->setFixedSize(9, 9);
        QString dotColor = QStringLiteral("#94a3b8");
        if (task.lastStatus == QLatin1String("running")) {
            dotColor = QStringLiteral("#3b82f6");
        } else if (!task.enabled) {
            dotColor = QStringLiteral("#94a3b8");
        } else if (task.lastStatus == QLatin1String("error")) {
            dotColor = QStringLiteral("#ef4444");
        } else {
            dotColor = QStringLiteral("#22c55e");
        }
        dot->setStyleSheet(QStringLiteral("background-color: %1; border-radius: 4px; border: none;").arg(dotColor));
        topRow->addWidget(dot, 0, Qt::AlignVCenter);

        auto *titleLbl = new QLabel(this);
        titleLbl->setTextFormat(Qt::PlainText);
        titleLbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        QFont tf = titleLbl->font();
        tf.setBold(true);
        tf.setPointSize(9);
        titleLbl->setFont(tf);
        titleLbl->setText(task.title.isEmpty() ? QObject::tr("Без названия") : task.title);
        titleLbl->setToolTip(task.title);
        titleLbl->setStyleSheet(QStringLiteral("border: none; background: transparent; color: %1;")
                                    .arg(dark ? (task.enabled ? "#f1f5f9" : "#94a3b8")
                                              : (task.enabled ? "#0f172a" : "#64748b")));
        topRow->addWidget(titleLbl, 1);

        if (task.projectId > 0) {
            auto *projBadge = new QLabel(QObject::tr("Пр.#%1").arg(task.projectId), this);
            projBadge->setStyleSheet(dark
                ? QStringLiteral("background-color: #1e293b; color: #93c5fd; border: 1px solid #334155; border-radius: 4px; padding: 0px 5px; font-size: 7.5pt;")
                : QStringLiteral("background-color: #eff6ff; color: #1d4ed8; border: 1px solid #bfdbfe; border-radius: 4px; padding: 0px 5px; font-size: 7.5pt;"));
            topRow->addWidget(projBadge, 0, Qt::AlignVCenter);
        }

        auto makeBtn = [this, dark](AiIcon ic, const QString &tip, bool danger = false) -> QToolButton * {
            return AiDialogTheme::makeIconToolButton(ic, dark, tip, danger, 22, 12, this);
        };

        auto *toggleBtn = makeBtn(task.enabled ? AiIcon::Pause : AiIcon::Play,
                                  task.enabled ? QObject::tr("Поставить расписание на паузу") : QObject::tr("Включить расписание"));
        auto *runBtn = makeBtn(AiIcon::Bolt, QObject::tr("Запустить задачу прямо сейчас"));
        if (task.lastStatus == QLatin1String("running")) {
            runBtn->setEnabled(false);
            runBtn->setToolTip(QObject::tr("Задача уже выполняется"));
        }

        topRow->addWidget(toggleBtn);
        topRow->addWidget(runBtn);

        if (!task.lastSessionId.isEmpty()) {
            auto *openBtn = makeBtn(AiIcon::ChatAgent, QObject::tr("Открыть диалог последнего запуска"));
            QObject::connect(openBtn, &QToolButton::clicked, this, [this]() {
                if (onOpenSession) onOpenSession(mTask.lastSessionId);
            });
            topRow->addWidget(openBtn);
        }

        auto *editBtn = makeBtn(AiIcon::Edit, QObject::tr("Редактировать расписание"));
        auto *delBtn = makeBtn(AiIcon::Close, QObject::tr("Удалить расписание"), true);
        delBtn->setObjectName(QStringLiteral("aiSchedCardDeleteBtn"));
        topRow->addWidget(editBtn);
        topRow->addWidget(delBtn);
        root->addLayout(topRow);

        // Row 2: human schedule + next run
        const QDateTime now = QDateTime::currentDateTime();
        QString schedLine = QStringLiteral("⏰ %1  ·  %2: %3")
            .arg(task.humanSchedule(),
                 task.enabled ? QObject::tr("след.") : QObject::tr("статус"),
                 task.humanNextRun(now));
        auto *schedLbl = new QLabel(schedLine, this);
        schedLbl->setWordWrap(true);
        if (!task.isOneShot && !task.cronExpr.isEmpty()) {
            schedLbl->setToolTip(QStringLiteral("Cron: %1").arg(task.cronExpr));
        }
        schedLbl->setStyleSheet(QStringLiteral("border: none; background: transparent; font-size: 8pt; color: %1;")
                                    .arg(dark ? "#93c5fd" : "#1d4ed8"));
        root->addWidget(schedLbl);

        // Row 3: prompt snippet
        QString snippet = task.prompt.simplified();
        if (snippet.size() > 115) snippet = snippet.left(112).trimmed() + QStringLiteral("…");
        auto *promptLbl = new QLabel(snippet, this);
        promptLbl->setTextFormat(Qt::PlainText);
        promptLbl->setWordWrap(true);
        promptLbl->setToolTip(task.prompt);
        promptLbl->setStyleSheet(QStringLiteral("border: none; background: transparent; font-size: 8pt; color: %1;")
                                     .arg(dark ? "#cbd5e1" : "#475569"));
        root->addWidget(promptLbl);

        // Row 4: last run metadata (when applicable)
        if (task.runCount > 0 || task.lastStatus == QLatin1String("running") || task.lastStatus == QLatin1String("error")) {
            QString meta = QObject::tr("Последний запуск: %1 · %2 (всего: %3)")
                .arg(task.lastRunAt.isValid() ? task.lastRunAt.toString(QStringLiteral("dd.MM HH:mm")) : QStringLiteral("—"),
                     task.humanStatus())
                .arg(task.runCount);
            if (task.lastStatus == QLatin1String("error") && !task.lastError.isEmpty()) {
                meta += QStringLiteral(" — ") + task.lastError.left(80);
            }
            auto *metaLbl = new QLabel(meta, this);
            metaLbl->setTextFormat(Qt::PlainText);
            metaLbl->setWordWrap(true);
            const QString metaCol = (task.lastStatus == QLatin1String("error"))
                ? (dark ? QStringLiteral("#fca5a5") : QStringLiteral("#dc2626"))
                : (task.lastStatus == QLatin1String("running")
                       ? (dark ? QStringLiteral("#60a5fa") : QStringLiteral("#2563eb"))
                       : (dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b")));
            metaLbl->setStyleSheet(QStringLiteral("border: none; background: transparent; font-size: 7.5pt; color: %1;").arg(metaCol));
            root->addWidget(metaLbl);
        }

        setStyleSheet(dark
            ? QStringLiteral("QFrame#aiScheduleCard { background-color: %1; border: 1px solid #30363d; border-radius: 6px; }")
                  .arg(task.enabled ? "#161b22" : "#11161d")
            : QStringLiteral("QFrame#aiScheduleCard { background-color: %1; border: 1px solid #cbd5e1; border-radius: 6px; }")
                  .arg(task.enabled ? "#ffffff" : "#f1f5f9"));

        QObject::connect(toggleBtn, &QToolButton::clicked, this, [this]() {
            if (onToggle) onToggle(mTask.id, !mTask.enabled);
        });
        QObject::connect(runBtn, &QToolButton::clicked, this, [this]() {
            if (onRunNow) onRunNow(mTask.id);
        });
        QObject::connect(editBtn, &QToolButton::clicked, this, [this]() {
            if (onEdit) onEdit(mTask.id);
        });
        QObject::connect(delBtn, &QToolButton::clicked, this, [this]() {
            if (onDelete) onDelete(mTask.id);
        });
    }

    std::function<void(const QString &, bool)> onToggle;
    std::function<void(const QString &)> onRunNow;
    std::function<void(const QString &)> onOpenSession;
    std::function<void(const QString &)> onEdit;
    std::function<void(const QString &)> onDelete;

private:
    AiScheduledTask mTask;
    bool mDark = false;
};

} // namespace

// ============================================================================
// AiScheduleRevealDecision — pure dialog-reveal & attention policy
// ============================================================================

AiScheduleRevealDecision AiScheduleRevealDecision::forTrigger(AiScheduleRevealMode revealMode,
                                                              bool dockWasHidden,
                                                              bool userBusyInOtherPane,
                                                              bool appInBackground)
{
    AiScheduleRevealDecision d;
    if (revealMode == AiScheduleRevealMode::BackgroundBadge) {
        d.openDock = false;
        d.switchToSession = false;
        d.showBannerAlert = true;
        d.showToast = false;
        d.alertTaskbar = false;
        return d;
    }

    // OpenAndFocus or OpenQuiet: always open the chat dock (even if closed yesterday!)
    d.openDock = true;
    // Switch straight to the scheduled session unless the user is actively typing/running in another visible pane
    d.switchToSession = dockWasHidden || !userBusyInOtherPane;
    d.showBannerAlert = !d.switchToSession;

    if (revealMode == AiScheduleRevealMode::OpenAndFocus) {
        d.alertTaskbar = appInBackground;
        d.showToast = appInBackground || dockWasHidden;
    }
    return d;
}

AiScheduleRevealDecision AiScheduleRevealDecision::forCompletion(AiScheduleRevealMode revealMode,
                                                                 bool userViewingThisSession,
                                                                 bool dockIsVisible,
                                                                 bool appInBackground)
{
    AiScheduleRevealDecision d;
    if (userViewingThisSession) {
        return d;
    }

    d.showBannerAlert = true;
    d.openDock = (revealMode != AiScheduleRevealMode::BackgroundBadge) && !dockIsVisible;
    d.switchToSession = false;

    if (revealMode == AiScheduleRevealMode::OpenAndFocus ||
        (!dockIsVisible && revealMode == AiScheduleRevealMode::BackgroundBadge)) {
        d.alertTaskbar = appInBackground;
        d.showToast = true;
    }
    return d;
}

// ============================================================================
// AiScheduleEditDialog
// ============================================================================

AiScheduleEditDialog::AiScheduleEditDialog(const AiScheduledTask &initial,
                                           bool isNew,
                                           bool darkTheme,
                                           QWidget *parent)
    : QDialog(parent)
    , mInitial(initial)
    , mResult(initial)
    , mIsNew(isNew)
    , mDark(darkTheme)
{
    setWindowTitle(isNew ? tr("Новое расписание ИИ-Инженера") : tr("Редактирование расписания ИИ"));
    setMinimumWidth(500);
    resize(540, 500);

    AiDialogTheme::apply(this, mDark);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto *bodyWrap = new QWidget(this);
    auto *bodyLay = new QVBoxLayout(bodyWrap);
    bodyLay->setContentsMargins(14, 14, 14, 10);
    bodyLay->setSpacing(10);

    auto *form = new QFormLayout();
    form->setObjectName(QStringLiteral("aiSchedEditForm"));
    form->setSpacing(8);

    mTitleEdit = new QLineEdit(this);
    mTitleEdit->setPlaceholderText(tr("Например: Ежедневный отчёт по проекту #1450"));
    mTitleEdit->setText(initial.title);
    form->addRow(tr("Название:"), mTitleEdit);

    // Schedule kind radios
    auto *typeRow = new QHBoxLayout();
    typeRow->setSpacing(12);
    mCronRadio = new QRadioButton(tr("Повторять по Cron"), this);
    mOneShotRadio = new QRadioButton(tr("Запустить один раз"), this);
    if (initial.isOneShot) mOneShotRadio->setChecked(true);
    else mCronRadio->setChecked(true);
    typeRow->addWidget(mCronRadio);
    typeRow->addWidget(mOneShotRadio);
    typeRow->addStretch(1);
    form->addRow(tr("Тип:"), typeRow);

    // Quick presets row
    auto *presetsRow = new QHBoxLayout();
    presetsRow->setSpacing(4);
    auto addPreset = [&](const QString &label, std::function<void()> cb) {
        auto *btn = new QPushButton(label, this);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        btn->setStyleSheet(QStringLiteral("padding: 3px 7px; min-height: 18px; font-size: 8pt;"));
        connect(btn, &QPushButton::clicked, this, std::move(cb));
        presetsRow->addWidget(btn);
    };
    addPreset(tr("Ежедневно 12:00"), [this]() { applyPresetCron(QStringLiteral("0 12 * * *")); });
    addPreset(tr("Будни 09:00"), [this]() { applyPresetCron(QStringLiteral("0 9 * * 1-5")); });
    addPreset(tr("Пн 10:00"), [this]() { applyPresetCron(QStringLiteral("0 10 * * 1")); });
    addPreset(tr("Каждый час"), [this]() { applyPresetCron(QStringLiteral("0 * * * *")); });
    addPreset(tr("Через 15 мин"), [this]() { applyPresetDelayMinutes(15); });
    presetsRow->addStretch(1);
    form->addRow(tr("Шаблоны:"), presetsRow);

    // Cron group
    mCronGroup = new QWidget(this);
    auto *cronLay = new QVBoxLayout(mCronGroup);
    cronLay->setContentsMargins(0, 0, 0, 0);
    cronLay->setSpacing(2);
    mCronEdit = new QLineEdit(mCronGroup);
    mCronEdit->setPlaceholderText(tr("мин час день месяц день_недели (напр.: 0 12 * * *)"));
    mCronEdit->setText(initial.cronExpr.isEmpty() ? QStringLiteral("0 12 * * *") : initial.cronExpr);
    QFont mono(QStringLiteral("Consolas"));
    mono.setStyleHint(QFont::Monospace);
    mCronEdit->setFont(mono);
    cronLay->addWidget(mCronEdit);
    auto *cronHint = new QLabel(tr("5 полей: минуты (0–59) · часы (0–23) · день (1–31) · месяц (1–12) · день недели (0=Вс, 1=Пн..6=Сб)"), mCronGroup);
    cronHint->setStyleSheet(QStringLiteral("font-size: 7.5pt; color: %1;").arg(darkTheme ? "#94a3b8" : "#64748b"));
    cronLay->addWidget(cronHint);
    form->addRow(tr("Cron:"), mCronGroup);

    // One-shot group
    mOneShotGroup = new QWidget(this);
    auto *oneLay = new QHBoxLayout(mOneShotGroup);
    oneLay->setContentsMargins(0, 0, 0, 0);
    mRunAtEdit = new QDateTimeEdit(mOneShotGroup);
    mRunAtEdit->setCalendarPopup(true);
    mRunAtEdit->setDisplayFormat(QStringLiteral("dd.MM.yyyy HH:mm"));
    mRunAtEdit->setDateTime(initial.runAt.isValid()
                                ? initial.runAt
                                : QDateTime::currentDateTime().addSecs(900));
    oneLay->addWidget(mRunAtEdit);
    oneLay->addStretch(1);
    form->addRow(tr("Дата и время:"), mOneShotGroup);

    // Live preview label
    mPreviewLabel = new QLabel(this);
    mPreviewLabel->setWordWrap(true);
    form->addRow(tr("Проверка:"), mPreviewLabel);

    // Prompt editor
    mPromptEdit = new QPlainTextEdit(this);
    mPromptEdit->setPlaceholderText(tr("Инструкция для агента при срабатывании.\nНапример: Сформируй ежедневный отчёт по проекту #1450: просроченные ТУ, горящие задания, письма без ответа."));
    mPromptEdit->setPlainText(initial.prompt);
    mPromptEdit->setMinimumHeight(90);
    form->addRow(tr("Задание ИИ:"), mPromptEdit);

    // Project ID
    mProjectIdSpin = new QSpinBox(this);
    mProjectIdSpin->setRange(0, 99999999);
    mProjectIdSpin->setSpecialValueText(tr("Без привязки к проекту"));
    mProjectIdSpin->setValue(qMax(0, initial.projectId));
    form->addRow(tr("ID проекта:"), mProjectIdSpin);

    // Session mode
    mSessionModeCombo = new QComboBox(this);
    mSessionModeCombo->addItem(tr("Создавать новую сессию на каждый запуск"), static_cast<int>(AiScheduleSessionMode::NewSession));
    mSessionModeCombo->addItem(tr("Продолжать одну и ту же сессию"), static_cast<int>(AiScheduleSessionMode::ReuseSession));
    mSessionModeCombo->setCurrentIndex(initial.sessionMode == AiScheduleSessionMode::ReuseSession ? 1 : 0);
    form->addRow(tr("Диалог:"), mSessionModeCombo);

    // Reveal mode
    mRevealModeCombo = new QComboBox(this);
    mRevealModeCombo->addItem(tr("Открыть чат и привлечь внимание (рекомендуется)"), static_cast<int>(AiScheduleRevealMode::OpenAndFocus));
    mRevealModeCombo->addItem(tr("Открыть панель чата тихо (без всплывающего окна)"), static_cast<int>(AiScheduleRevealMode::OpenQuiet));
    mRevealModeCombo->addItem(tr("Выполнить в фоне (показать бейдж / уведомление)"), static_cast<int>(AiScheduleRevealMode::BackgroundBadge));
    const int revIdx = mRevealModeCombo->findData(static_cast<int>(initial.revealMode));
    if (revIdx >= 0) mRevealModeCombo->setCurrentIndex(revIdx);
    form->addRow(tr("При запуске:"), mRevealModeCombo);

    mEnabledCheck = new QCheckBox(tr("Расписание активно"), this);
    mEnabledCheck->setChecked(initial.enabled);
    form->addRow(QString(), mEnabledCheck);

    bodyLay->addLayout(form, 1);

    mErrorLabel = new QLabel(bodyWrap);
    mErrorLabel->setWordWrap(true);
    mErrorLabel->setVisible(false);
    mErrorLabel->setStyleSheet(QStringLiteral("color: %1; font-weight: bold; font-size: 8.5pt;").arg(AiDialogTheme::palette(mDark).danger.name()));
    bodyLay->addWidget(mErrorLabel);
    root->addWidget(bodyWrap, 1);

    auto *footerBar = new QFrame(this);
    footerBar->setObjectName(QStringLiteral("aiDialogFooterBar"));
    footerBar->setStyleSheet(AiDialogTheme::footerBarStyle(mDark));
    auto *btnRow = new QHBoxLayout(footerBar);
    btnRow->setContentsMargins(12, 8, 12, 8);
    btnRow->setSpacing(8);
    btnRow->addStretch(1);
    auto *cancelBtn = new QPushButton(tr("Отмена"), footerBar);
    mSaveBtn = new QPushButton(isNew ? tr("Создать расписание") : tr("Сохранить"), footerBar);
    mSaveBtn->setProperty("aiRole", QStringLiteral("primary"));
    mSaveBtn->setDefault(true);
    btnRow->addWidget(mSaveBtn);
    btnRow->addWidget(cancelBtn);
    root->addWidget(footerBar, 0);

    connect(mCronRadio, &QRadioButton::toggled, this, &AiScheduleEditDialog::onScheduleTypeToggled);
    connect(mCronEdit, &QLineEdit::textChanged, this, &AiScheduleEditDialog::updateLivePreview);
    connect(mRunAtEdit, &QDateTimeEdit::dateTimeChanged, this, &AiScheduleEditDialog::updateLivePreview);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(mSaveBtn, &QPushButton::clicked, this, &AiScheduleEditDialog::onSaveClicked);

    onScheduleTypeToggled();
    updateLivePreview();
}

void AiScheduleEditDialog::applyPresetCron(const QString &cron, const QString &suggestedTitleIfEmpty)
{
    mCronRadio->setChecked(true);
    mCronEdit->setText(cron);
    if (!suggestedTitleIfEmpty.isEmpty() && mTitleEdit->text().trimmed().isEmpty()) {
        mTitleEdit->setText(suggestedTitleIfEmpty);
    }
    updateLivePreview();
}

void AiScheduleEditDialog::applyPresetDelayMinutes(int minutes)
{
    mOneShotRadio->setChecked(true);
    QDateTime t = QDateTime::currentDateTime().addSecs(static_cast<qint64>(minutes) * 60);
    t = QDateTime(t.date(), QTime(t.time().hour(), t.time().minute(), 0));
    if (t <= QDateTime::currentDateTime()) t = t.addSecs(60);
    mRunAtEdit->setDateTime(t);
    updateLivePreview();
}

void AiScheduleEditDialog::onScheduleTypeToggled()
{
    const bool isCron = mCronRadio->isChecked();
    if (auto *form = findChild<QFormLayout *>(QStringLiteral("aiSchedEditForm"))) {
        form->setRowVisible(mCronGroup, isCron);
        form->setRowVisible(mOneShotGroup, !isCron);
    } else {
        mCronGroup->setVisible(isCron);
        mOneShotGroup->setVisible(!isCron);
    }
    updateLivePreview();
}

void AiScheduleEditDialog::updateLivePreview()
{
    const QDateTime now = QDateTime::currentDateTime();
    if (mCronRadio->isChecked()) {
        QString err;
        const AiCronExpression parsed = AiCronExpression::parse(mCronEdit->text(), &err);
        if (!parsed.isValid()) {
            mPreviewLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(AiDialogTheme::palette(mDark).danger.name()));
            mPreviewLabel->setText(QStringLiteral("⚠ ") + err);
            return;
        }
        const QList<QDateTime> next3 = parsed.nextOccurrences(now, 3);
        if (next3.isEmpty()) {
            mPreviewLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(AiDialogTheme::palette(mDark).danger.name()));
            mPreviewLabel->setText(tr("⚠ Выражение не имеет ближайших дат запуска (например, 31 февраля)."));
            return;
        }
        QStringList formatted;
        for (const QDateTime &dt : next3) {
            formatted << dt.toString(QStringLiteral("dd.MM HH:mm"));
        }
        mPreviewLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(mDark ? "#4ade80" : "#15803d"));
        mPreviewLabel->setText(QStringLiteral("✓ %1\nБлижайшие запуски: %2")
                                   .arg(parsed.toHumanRussian(), formatted.join(QStringLiteral(" · "))));
    } else {
        const QDateTime target = mRunAtEdit->dateTime();
        if (!target.isValid() || target <= now) {
            mPreviewLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(mDark ? "#fbbf24" : "#b45309"));
            mPreviewLabel->setText(tr("⚠ Выберите время в будущем (сейчас %1).").arg(now.toString(QStringLiteral("dd.MM.yyyy HH:mm"))));
        } else {
            mPreviewLabel->setStyleSheet(QStringLiteral("color: %1; font-size: 8.5pt;").arg(mDark ? "#4ade80" : "#15803d"));
            mPreviewLabel->setText(tr("✓ Однократный запуск %1").arg(target.toString(QStringLiteral("dd.MM.yyyy в HH:mm"))));
        }
    }
}

void AiScheduleEditDialog::onSaveClicked()
{
    mErrorLabel->setVisible(false);
    const QString prompt = mPromptEdit->toPlainText().trimmed();
    if (prompt.isEmpty()) {
        mErrorLabel->setText(tr("Введите текст задания для ИИ-Инженера."));
        mErrorLabel->setVisible(true);
        mPromptEdit->setFocus();
        return;
    }

    AiScheduledTask t = mInitial;
    t.title = mTitleEdit->text().trimmed();
    t.prompt = prompt;
    t.projectId = mProjectIdSpin->value();
    t.enabled = mEnabledCheck->isChecked();
    t.sessionMode = static_cast<AiScheduleSessionMode>(mSessionModeCombo->currentData().toInt());
    t.revealMode = static_cast<AiScheduleRevealMode>(mRevealModeCombo->currentData().toInt());
    t.isOneShot = mOneShotRadio->isChecked();

    if (t.isOneShot) {
        t.runAt = mRunAtEdit->dateTime();
        t.cronExpr.clear();
        if (t.enabled && t.runAt <= QDateTime::currentDateTime()) {
            mErrorLabel->setText(tr("Для активного однократного расписания укажите время в будущем."));
            mErrorLabel->setVisible(true);
            return;
        }
    } else {
        QString err;
        const AiCronExpression parsed = AiCronExpression::parse(mCronEdit->text(), &err);
        if (!parsed.isValid()) {
            mErrorLabel->setText(err);
            mErrorLabel->setVisible(true);
            mCronEdit->setFocus();
            return;
        }
        if (!parsed.nextOccurrenceAfter(QDateTime::currentDateTime()).isValid()) {
            mErrorLabel->setText(tr("Указанное cron-выражение никогда не сработает."));
            mErrorLabel->setVisible(true);
            return;
        }
        t.cronExpr = parsed.normalized();
        t.runAt = QDateTime();
    }

    mResult = t;
    accept();
}

// ============================================================================
// AiSchedulesPanel
// ============================================================================

AiSchedulesPanel::AiSchedulesPanel(QWidget *parent)
    : QWidget(parent)
{
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(6);

    auto *hdr = new QHBoxLayout();
    hdr->setContentsMargins(2, 0, 0, 0);
    hdr->setSpacing(6);

    mHeaderTitle = new QLabel(tr("⏰ Расписание ИИ"), this);
    QFont hf = mHeaderTitle->font();
    hf.setBold(true);
    hf.setPointSize(9);
    mHeaderTitle->setFont(hf);
    hdr->addWidget(mHeaderTitle, 1);

    mNewBtn = new QPushButton(tr("+ Создать"), this);
    mNewBtn->setObjectName(QStringLiteral("aiSchedNewBtn"));
    mNewBtn->setCursor(Qt::PointingHandCursor);
    mNewBtn->setFixedHeight(24);
    connect(mNewBtn, &QPushButton::clicked, this, &AiSchedulesPanel::createRequested);
    hdr->addWidget(mNewBtn, 0);

    mCloseBtn = new QToolButton(this);
    mCloseBtn->setObjectName(QStringLiteral("aiSchedCloseBtn"));
    mCloseBtn->setToolTip(tr("Закрыть"));
    AiDialogTheme::applyIconToolButton(mCloseBtn, AiIcon::Close, mDark, true, 24, 11);
    connect(mCloseBtn, &QToolButton::clicked, this, &AiSchedulesPanel::closeRequested);
    hdr->addWidget(mCloseBtn, 0);

    root->addLayout(hdr);

    mList = new QListWidget(this);
    mList->setObjectName(QStringLiteral("aiSchedList"));
    mList->setFrameShape(QFrame::NoFrame);
    mList->setSelectionMode(QAbstractItemView::NoSelection);
    mList->setFocusPolicy(Qt::NoFocus);
    mList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mList->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    mList->setSpacing(5);
    root->addWidget(mList, 1);

    mEmptyLabel = new QLabel(
        tr("Нет запланированных задач.\n\n"
           "Напишите в чат, например:\n"
           "«Каждый день в 12:00 формируй отчёт по проекту»\n"
           "или нажмите «+ Создать» выше."),
        this);
    mEmptyLabel->setAlignment(Qt::AlignCenter);
    mEmptyLabel->setWordWrap(true);
    mEmptyLabel->setContentsMargins(16, 28, 16, 28);
    root->addWidget(mEmptyLabel, 1);

    mCheckpointsHeader = new QLabel(tr("⏸ Ожидающие контрольные точки (AiRunCheckpointStore)"), this);
    mCheckpointsHeader->setObjectName(QStringLiteral("aiSchedCheckpointsHdr"));
    mCheckpointsHeader->setStyleSheet(QStringLiteral("font-weight: 600; font-size: 8.5pt; padding-top: 4px;"));
    mCheckpointsHeader->setVisible(false);
    root->addWidget(mCheckpointsHeader);

    mCheckpointsList = new QListWidget(this);
    mCheckpointsList->setObjectName(QStringLiteral("aiSchedCheckpointsList"));
    mCheckpointsList->setFrameShape(QFrame::NoFrame);
    mCheckpointsList->setSelectionMode(QAbstractItemView::NoSelection);
    mCheckpointsList->setMaximumHeight(130);
    mCheckpointsList->setSpacing(4);
    mCheckpointsList->setVisible(false);
    root->addWidget(mCheckpointsList);

    applyTheme();
    rebuildList();
    rebuildCheckpointsList();
}

void AiSchedulesPanel::setDarkTheme(bool dark)
{
    mDark = dark;
    applyTheme();
    rebuildList();
    rebuildCheckpointsList();
}

void AiSchedulesPanel::setCompactHeaderCloseVisible(bool visible)
{
    if (mCloseBtn) mCloseBtn->setVisible(visible);
}

void AiSchedulesPanel::setSchedules(const QList<AiScheduledTask> &tasks)
{
    mTasks = tasks;
    int activeCnt = 0;
    for (const auto &t : mTasks) {
        if (t.enabled) ++activeCnt;
    }
    if (mHeaderTitle) {
        mHeaderTitle->setText(activeCnt > 0
            ? tr("⏰ Расписание ИИ (%1 активн.)").arg(activeCnt)
            : tr("⏰ Расписание ИИ"));
    }
    rebuildList();
}

void AiSchedulesPanel::setWaitingCheckpoints(const QList<AiRunCheckpoint> &checkpoints)
{
    mCheckpoints.clear();
    mCheckpoints.reserve(checkpoints.size());
    for (const AiRunCheckpoint &cp : checkpoints) {
        CheckpointEntry e;
        e.runId = cp.runId;
        e.sessionId = cp.sessionId;
        const QString rawState = AiAgentRunner::stateToString(cp.state);
        if (rawState == QLatin1String("waiting_approval")) e.stateLabel = tr("ожидает подтверждения");
        else if (rawState == QLatin1String("waiting_user")) e.stateLabel = tr("ожидает ответа");
        else if (rawState == QLatin1String("paused")) e.stateLabel = tr("приостановлен");
        else if (rawState == QLatin1String("running")) e.stateLabel = tr("выполняется");
        else if (rawState == QLatin1String("interrupted")) e.stateLabel = tr("прерван");
        else e.stateLabel = rawState;
        e.readOnlyUnknown = cp.readOnlyUnknownVersion;
        if (cp.readOnlyUnknownVersion) {
            e.summary = tr("Схема v%1 (только чтение)").arg(cp.checkpointVersion);
        } else if (!cp.pendingQuestion.isEmpty()) {
            e.summary = tr("Вопрос: %1").arg(cp.pendingQuestion.left(80));
        } else if (!cp.planSnapshot.actions.isEmpty()) {
            e.summary = tr("Действий на согласовании: %1").arg(cp.planSnapshot.actions.size());
        } else {
            e.summary = tr("Шаг %1 · v%2").arg(cp.stepCount).arg(cp.stateVersion);
        }
        mCheckpoints.append(e);
    }
    rebuildCheckpointsList();
}

int AiSchedulesPanel::rowCount() const
{
    return mList ? mList->count() : 0;
}

void AiSchedulesPanel::applyTheme()
{
    if (mDark) {
        setStyleSheet(QStringLiteral(
            "AiSchedulesPanel { background-color: #0d1117; color: #e2e8f0; }"
            "QListWidget#aiSchedList, QListWidget#aiSchedCheckpointsList { background: transparent; border: none; }"
            "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; }"
            "QScrollBar::handle:vertical { background: #334155; border-radius: 3px; min-height: 24px; }"
            "QScrollBar::handle:vertical:hover { background: #60a5fa; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
            "QPushButton#aiSchedNewBtn { background-color: #1f6feb; color: #ffffff; border: 1px solid #388bfd; border-radius: 5px; padding: 0px 9px; font-weight: bold; font-size: 8.5pt; }"
            "QPushButton#aiSchedNewBtn:hover { background-color: #388bfd; }"
            "QToolButton#aiSchedCloseBtn { background-color: #21262d; color: #cbd5e1; border: 1px solid #30363d; border-radius: 5px; font-weight: bold; }"
            "QToolButton#aiSchedCloseBtn:hover { background-color: #30363d; color: #ffffff; }"));
        if (mHeaderTitle) mHeaderTitle->setStyleSheet(QStringLiteral("color: #f1f5f9; background: transparent;"));
        if (mCheckpointsHeader) mCheckpointsHeader->setStyleSheet(QStringLiteral("color: #f1f5f9; font-weight: 600; font-size: 8.5pt; padding-top: 4px; background: transparent;"));
        if (mEmptyLabel) mEmptyLabel->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 8.5pt; background: transparent;"));
    } else {
        setStyleSheet(QStringLiteral(
            "AiSchedulesPanel { background-color: #f8fafc; color: #0f172a; }"
            "QListWidget#aiSchedList, QListWidget#aiSchedCheckpointsList { background: transparent; border: none; }"
            "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; }"
            "QScrollBar::handle:vertical { background: #cbd5e1; border-radius: 3px; min-height: 24px; }"
            "QScrollBar::handle:vertical:hover { background: #3b82f6; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
            "QPushButton#aiSchedNewBtn { background-color: #2563eb; color: #ffffff; border: 1px solid #1d4ed8; border-radius: 5px; padding: 0px 9px; font-weight: bold; font-size: 8.5pt; }"
            "QPushButton#aiSchedNewBtn:hover { background-color: #1d4ed8; }"
            "QToolButton#aiSchedCloseBtn { background-color: #ffffff; color: #475569; border: 1px solid #cbd5e1; border-radius: 5px; font-weight: bold; }"
            "QToolButton#aiSchedCloseBtn:hover { background-color: #e2e8f0; color: #0f172a; }"));
        if (mHeaderTitle) mHeaderTitle->setStyleSheet(QStringLiteral("color: #0f172a; background: transparent;"));
        if (mCheckpointsHeader) mCheckpointsHeader->setStyleSheet(QStringLiteral("color: #0f172a; font-weight: 600; font-size: 8.5pt; padding-top: 4px; background: transparent;"));
        if (mEmptyLabel) mEmptyLabel->setStyleSheet(QStringLiteral("color: #64748b; font-size: 8.5pt; background: transparent;"));
    }
    if (mCloseBtn) AiDialogTheme::applyIconToolButton(mCloseBtn, AiIcon::Close, mDark, true, 24, 11);
}

void AiSchedulesPanel::setEmptyText(const QString &text)
{
    if (mEmptyLabel) mEmptyLabel->setText(text);
}

void AiSchedulesPanel::rebuildList()
{
    if (!mList || !mEmptyLabel) return;
    mList->clear();

    const bool empty = mTasks.isEmpty();
    mList->setVisible(!empty);
    mEmptyLabel->setVisible(empty);
    if (empty) return;

    // Sort active first, then by nextRunAt ascending
    const QDateTime now = QDateTime::currentDateTime();
    QList<AiScheduledTask> sorted = mTasks;
    std::stable_sort(sorted.begin(), sorted.end(), [&](const AiScheduledTask &a, const AiScheduledTask &b) {
        if (a.enabled != b.enabled) return a.enabled && !b.enabled;
        const QDateTime na = a.nextRunAt(now);
        const QDateTime nb = b.nextRunAt(now);
        if (na.isValid() != nb.isValid()) return na.isValid();
        if (na.isValid() && nb.isValid() && na != nb) return na < nb;
        return a.createdAt > b.createdAt;
    });

    for (const AiScheduledTask &t : sorted) {
        auto *item = new QListWidgetItem(mList);
        auto *card = new AiScheduleCardWidget(t, mDark, mList);
        card->onToggle = [this](const QString &id, bool en) { emit toggleEnabledRequested(id, en); };
        card->onRunNow = [this](const QString &id) { emit runNowRequested(id); };
        card->onOpenSession = [this](const QString &sid) { emit openSessionRequested(sid); };
        card->onEdit = [this](const QString &id) { emit editRequested(id); };
        card->onDelete = [this](const QString &id) { emit deleteRequested(id); };

        item->setSizeHint(card->sizeHint().expandedTo(QSize(260, 74)));
        mList->addItem(item);
        mList->setItemWidget(item, card);
    }
}

void AiSchedulesPanel::rebuildCheckpointsList()
{
    if (!mCheckpointsHeader || !mCheckpointsList) return;
    mCheckpointsList->clear();
    const bool has = !mCheckpoints.isEmpty();
    mCheckpointsHeader->setVisible(has);
    mCheckpointsList->setVisible(has);
    if (!has) return;

    mCheckpointsHeader->setText(
        tr("Ожидающие контрольные точки: %1").arg(mCheckpoints.size()));

    for (const CheckpointEntry &e : mCheckpoints) {
        auto *item = new QListWidgetItem(mCheckpointsList);
        auto *rowW = new QFrame(mCheckpointsList);
        rowW->setObjectName(QStringLiteral("aiCheckpointCard"));
        rowW->setFrameShape(QFrame::StyledPanel);
        rowW->setStyleSheet(mDark
            ? QStringLiteral("QFrame#aiCheckpointCard { background-color: #161b22; border: 1px solid #30363d; border-radius: 6px; }"
                             "QFrame#aiCheckpointCard QLabel { color: #e2e8f0; border: none; background: transparent; }"
                             "QFrame#aiCheckpointCard QPushButton { background-color: #21262d; color: #f1f5f9; border: 1px solid #30363d; border-radius: 4px; padding: 0px 8px; }"
                             "QFrame#aiCheckpointCard QPushButton:hover { background-color: #30363d; }")
            : QStringLiteral("QFrame#aiCheckpointCard { background-color: #ffffff; border: 1px solid #cbd5e1; border-radius: 6px; }"
                             "QFrame#aiCheckpointCard QLabel { color: #0f172a; border: none; background: transparent; }"
                             "QFrame#aiCheckpointCard QPushButton { background-color: #f8fafc; color: #0f172a; border: 1px solid #cbd5e1; border-radius: 4px; padding: 0px 8px; }"
                             "QFrame#aiCheckpointCard QPushButton:hover { background-color: #e2e8f0; }"));
        auto *rowLay = new QHBoxLayout(rowW);
        rowLay->setContentsMargins(8, 5, 8, 5);
        rowLay->setSpacing(6);

        auto *lbl = new QLabel(
            QStringLiteral("<b>%1</b> · %2<br><span style='font-size:8pt;'>%3</span>")
                .arg(e.runId.toHtmlEscaped(), e.stateLabel.toHtmlEscaped(), e.summary.toHtmlEscaped()),
            rowW);
        lbl->setWordWrap(true);
        rowLay->addWidget(lbl, 1);

        auto *resumeBtn = new QPushButton(
            e.readOnlyUnknown ? tr("Только чтение") : tr("Возобновить"),
            rowW);
        resumeBtn->setIcon(AiDialogTheme::buttonIcon(e.readOnlyUnknown ? AiIcon::Lock : AiIcon::Play, mDark, false, 11));
        resumeBtn->setCursor(Qt::PointingHandCursor);
        resumeBtn->setFixedHeight(24);
        resumeBtn->setEnabled(!e.readOnlyUnknown);
        const QString runIdCopy = e.runId;
        connect(resumeBtn, &QPushButton::clicked, this, [this, runIdCopy]() {
            emit resumeCheckpointRequested(runIdCopy);
        });
        rowLay->addWidget(resumeBtn, 0);

        item->setSizeHint(rowW->sizeHint().expandedTo(QSize(240, 44)));
        mCheckpointsList->addItem(item);
        mCheckpointsList->setItemWidget(item, rowW);
    }
}

// ============================================================================
// AiSchedulesDialog
// ============================================================================

AiSchedulesDialog::AiSchedulesDialog(AiSchedulerManager *scheduler,
                                     bool darkTheme,
                                     QWidget *parent)
    : QDialog(parent)
    , mScheduler(scheduler)
    , mDark(darkTheme)
{
    setWindowTitle(tr("Расписание задач ИИ-Инженера (Cron)"));
    resize(560, 470);
    setMinimumSize(440, 340);

    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    if (mScheduler && !mScheduler->loadError().isEmpty()) {
        auto *damaged = new QLabel(tr("Сохранённые задачи не загружены и по расписанию не запускаются. %1\n"
                                          "Перезапустите программу. Если сообщение повторится, создайте задачи заново.").arg(mScheduler->loadError()), this);
        damaged->setTextFormat(Qt::PlainText);
        damaged->setWordWrap(true);
        damaged->setMargin(10);
        lay->addWidget(damaged);
    }

    mPanel = new AiSchedulesPanel(this);
    mPanel->setCompactHeaderCloseVisible(false);
    mPanel->setDarkTheme(darkTheme);
    if (mScheduler && !mScheduler->loadError().isEmpty()) {
        mPanel->setEmptyText(tr("Чтобы создать задачу заново, нажмите «+ Создать» выше."));
    }
    lay->addWidget(mPanel, 1);

    connect(mPanel, &AiSchedulesPanel::createRequested, this, &AiSchedulesDialog::onCreateRequested);
    connect(mPanel, &AiSchedulesPanel::editRequested, this, &AiSchedulesDialog::onEditRequested);
    connect(mPanel, &AiSchedulesPanel::toggleEnabledRequested, this, &AiSchedulesDialog::onToggleEnabledRequested);
    connect(mPanel, &AiSchedulesPanel::runNowRequested, this, &AiSchedulesDialog::onRunNowRequested);
    connect(mPanel, &AiSchedulesPanel::deleteRequested, this, &AiSchedulesDialog::onDeleteRequested);
    connect(mPanel, &AiSchedulesPanel::resumeCheckpointRequested, this, &AiSchedulesDialog::onResumeCheckpointRequested);
    connect(mPanel, &AiSchedulesPanel::openSessionRequested, this, [this](const QString &sid) {
        emit openSessionRequested(sid);
        accept();
    });

    if (mScheduler) {
        connect(mScheduler, &AiSchedulerManager::schedulesChanged, this, &AiSchedulesDialog::refreshFromManager);
        connect(mScheduler, &AiSchedulerManager::checkpointsChanged, this, &AiSchedulesDialog::refreshFromManager);
    }
    refreshFromManager();
}

void AiSchedulesDialog::setDarkTheme(bool dark)
{
    mDark = dark;
    if (mPanel) mPanel->setDarkTheme(dark);
}

int AiSchedulesDialog::waitingCheckpointCount() const
{
    return mPanel ? mPanel->waitingCheckpointCount() : 0;
}

bool AiSchedulesDialog::triggerResumeCheckpoint(const QString &runId, QString *errOut)
{
    if (!mScheduler) {
        if (errOut) *errOut = QStringLiteral("Планировщик не подключён.");
        return false;
    }
    const AiRunContext reauthCtx = AiRunContext::create(
        QStringLiteral("scheduler"),
        AiToolExecutionContext::makeReadOnly(QStringLiteral("scheduler"), false));
    AiRunCheckpoint resumed;
    if (!mScheduler->resumeWaitingCheckpoint(runId, reauthCtx, &resumed, errOut)) {
        return false;
    }
    emit resumeCheckpointRequested(resumed.runId);
    refreshFromManager();
    return true;
}

void AiSchedulesDialog::refreshFromManager()
{
    if (!mPanel || !mScheduler) return;
    mPanel->setSchedules(mScheduler->tasks());
    mPanel->setWaitingCheckpoints(mScheduler->listWaitingCheckpoints());
}

void AiSchedulesDialog::onCreateRequested()
{
    if (!mScheduler) return;
    AiScheduledTask init;
    init.cronExpr = QStringLiteral("0 12 * * *");
    AiScheduleEditDialog dlg(init, true, mDark, this);
    if (dlg.exec() != QDialog::Accepted) return;

    QString err;
    if (!mScheduler->addTask(dlg.resultTask(), &err)) {
        QMessageBox::warning(this, tr("Ошибка создания расписания"), err);
    }
}

void AiSchedulesDialog::onEditRequested(const QString &taskId)
{
    if (!mScheduler) return;
    AiScheduledTask existing;
    if (!mScheduler->findTask(taskId, existing)) return;

    AiScheduleEditDialog dlg(existing, false, mDark, this);
    if (dlg.exec() != QDialog::Accepted) return;

    QString err;
    if (!mScheduler->updateTask(dlg.resultTask(), &err)) {
        QMessageBox::warning(this, tr("Ошибка обновления расписания"), err);
    }
}

void AiSchedulesDialog::onToggleEnabledRequested(const QString &taskId, bool enabled)
{
    if (!mScheduler) return;
    QString err;
    if (!mScheduler->setTaskEnabled(taskId, enabled, &err)) {
        QMessageBox::warning(this, tr("Расписание ИИ"), err);
    }
}

void AiSchedulesDialog::onRunNowRequested(const QString &taskId)
{
    if (!mScheduler) return;
    QString err;
    if (!mScheduler->triggerTaskNow(taskId, &err)) {
        QMessageBox::warning(this, tr("Запуск расписания"), err);
    }
}

void AiSchedulesDialog::onDeleteRequested(const QString &taskId)
{
    if (!mScheduler) return;
    AiScheduledTask existing;
    if (!mScheduler->findTask(taskId, existing)) return;

    const auto ans = QMessageBox::question(
        this,
        tr("Удалить расписание?"),
        tr("Удалить расписание «%1» (%2)?").arg(existing.title, existing.humanSchedule()),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes) return;

    QString err;
    if (!mScheduler->removeTask(taskId, &err)) {
        QMessageBox::warning(this, tr("Ошибка удаления"), err);
    }
}

void AiSchedulesDialog::onResumeCheckpointRequested(const QString &runId)
{
    QString err;
    if (!triggerResumeCheckpoint(runId, &err)) {
        QMessageBox::warning(this, tr("Возобновление контрольной точки"), err);
    }
}

// ============================================================================
// AiScheduleBannerWidget
// ============================================================================

AiScheduleBannerWidget::AiScheduleBannerWidget(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("aiScheduleBanner"));
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setFixedHeight(28);

    auto *lay = new QHBoxLayout(this);
    lay->setContentsMargins(8, 2, 6, 2);
    lay->setSpacing(6);

    mIconLabel = new QLabel(QStringLiteral("⏰"), this);
    mIconLabel->setStyleSheet(QStringLiteral("border: none; background: transparent;"));
    lay->addWidget(mIconLabel, 0);

    mTextLabel = new QLabel(this);
    mTextLabel->setTextFormat(Qt::PlainText);
    mTextLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mTextLabel->setStyleSheet(QStringLiteral("border: none; background: transparent; font-size: 8pt;"));
    lay->addWidget(mTextLabel, 1);

    mActionBtn = new QPushButton(this);
    mActionBtn->setObjectName(QStringLiteral("aiScheduleBannerActionBtn"));
    mActionBtn->setCursor(Qt::PointingHandCursor);
    mActionBtn->setFixedHeight(20);
    connect(mActionBtn, &QPushButton::clicked, this, [this]() {
        if (mAlertKind != AlertKind::None && !mAlertSessionId.isEmpty()) {
            const QString sid = mAlertSessionId;
            clearAlert();
            emit openSessionRequested(sid);
        } else {
            emit manageSchedulesRequested();
        }
    });
    lay->addWidget(mActionBtn, 0);

    mQuickDeleteBtn = new QToolButton(this);
    mQuickDeleteBtn->setObjectName(QStringLiteral("aiScheduleBannerDelBtn"));
    mQuickDeleteBtn->setToolTip(tr("Удалить это расписание"));
    AiDialogTheme::applyIconToolButton(mQuickDeleteBtn, AiIcon::Close, mDark, true, 20, 10);
    connect(mQuickDeleteBtn, &QToolButton::clicked, this, [this]() {
        if (!mNearestId.isEmpty()) {
            emit quickDeleteScheduleRequested(mNearestId);
        }
    });
    lay->addWidget(mQuickDeleteBtn, 0);

    mDismissBtn = new QToolButton(this);
    mDismissBtn->setObjectName(QStringLiteral("aiScheduleBannerDismissBtn"));
    mDismissBtn->setToolTip(tr("Скрыть уведомление"));
    AiDialogTheme::applyIconToolButton(mDismissBtn, AiIcon::Close, mDark, false, 20, 10);
    connect(mDismissBtn, &QToolButton::clicked, this, &AiScheduleBannerWidget::clearAlert);
    lay->addWidget(mDismissBtn, 0);

    setVisible(false);
    applyTheme();
}

void AiScheduleBannerWidget::setDarkTheme(bool dark)
{
    mDark = dark;
    applyTheme();
}

void AiScheduleBannerWidget::setActiveSchedulesSummary(int activeCount,
                                                       const QString &nearestId,
                                                       const QString &nearestTitle,
                                                       const QString &nearestWhenHuman)
{
    mActiveCount = activeCount;
    mNearestId = nearestId;
    mNearestTitle = nearestTitle;
    mNearestWhen = nearestWhenHuman;
    updateVisuals();
}

void AiScheduleBannerWidget::showAlert(AlertKind kind, const QString &text, const QString &sessionId)
{
    mAlertKind = kind;
    mAlertText = text;
    mAlertSessionId = sessionId;
    updateVisuals();
}

void AiScheduleBannerWidget::clearAlert()
{
    if (mAlertKind == AlertKind::None) return;
    mAlertKind = AlertKind::None;
    mAlertText.clear();
    mAlertSessionId.clear();
    updateVisuals();
}

QString AiScheduleBannerWidget::currentSummaryText() const
{
    return mTextLabel ? mTextLabel->text() : QString();
}

void AiScheduleBannerWidget::updateVisuals()
{
    if (mAlertKind != AlertKind::None) {
        if (mAlertKind == AlertKind::CompletedOk) mIconLabel->setText(QStringLiteral("✅"));
        else if (mAlertKind == AlertKind::CompletedError) mIconLabel->setText(QStringLiteral("⚠"));
        else mIconLabel->setText(QStringLiteral("⏰"));

        mTextLabel->setText(mAlertText);
        mTextLabel->setToolTip(mAlertText);
        mActionBtn->setVisible(!mAlertSessionId.isEmpty());
        mActionBtn->setText(tr("Открыть"));
        mQuickDeleteBtn->setVisible(false);
        mDismissBtn->setVisible(true);
        setVisible(true);
        applyTheme();
        return;
    }

    if (mActiveCount <= 0) {
        setVisible(false);
        return;
    }

    mIconLabel->setText(QStringLiteral("⏰"));
    QString summary;
    if (!mNearestTitle.isEmpty() && !mNearestWhen.isEmpty()) {
        summary = tr("«%1» · след. %2").arg(mNearestTitle, mNearestWhen);
        if (mActiveCount > 1) {
            summary += tr(" (+%1)").arg(mActiveCount - 1);
        }
    } else {
        summary = tr("Активных расписаний: %1").arg(mActiveCount);
    }
    mTextLabel->setText(summary);
    mTextLabel->setToolTip(summary);
    mActionBtn->setVisible(true);
    mActionBtn->setText(mActiveCount > 1 ? tr("Все (%1)").arg(mActiveCount) : tr("Расписание"));
    mQuickDeleteBtn->setVisible(mActiveCount == 1 && !mNearestId.isEmpty());
    mDismissBtn->setVisible(false);
    setVisible(true);
    applyTheme();
}

void AiScheduleBannerWidget::applyTheme()
{
    QString bg;
    QString border;
    QString fg;

    if (mAlertKind == AlertKind::CompletedOk) {
        bg = mDark ? QStringLiteral("#0f2e1f") : QStringLiteral("#ecfdf5");
        border = mDark ? QStringLiteral("#15803d") : QStringLiteral("#6ee7b7");
        fg = mDark ? QStringLiteral("#86efac") : QStringLiteral("#065f46");
    } else if (mAlertKind == AlertKind::CompletedError) {
        bg = mDark ? QStringLiteral("#3b1518") : QStringLiteral("#fef2f2");
        border = mDark ? QStringLiteral("#b91c1c") : QStringLiteral("#fca5a5");
        fg = mDark ? QStringLiteral("#fca5a5") : QStringLiteral("#991b1b");
    } else if (mAlertKind == AlertKind::Triggered) {
        bg = mDark ? QStringLiteral("#172554") : QStringLiteral("#eff6ff");
        border = mDark ? QStringLiteral("#3b82f6") : QStringLiteral("#93c5fd");
        fg = mDark ? QStringLiteral("#bfdbfe") : QStringLiteral("#1e40af");
    } else {
        bg = mDark ? QStringLiteral("#131a24") : QStringLiteral("#f1f5f9");
        border = mDark ? QStringLiteral("#263345") : QStringLiteral("#cbd5e1");
        fg = mDark ? QStringLiteral("#cbd5e1") : QStringLiteral("#334155");
    }

    setStyleSheet(QStringLiteral(
        "QFrame#aiScheduleBanner { background-color: %1; border-bottom: 1px solid %2; }"
        "QPushButton#aiScheduleBannerActionBtn { background-color: %4; color: %3; border: 1px solid %2; border-radius: 4px; padding: 0px 7px; font-size: 7.5pt; font-weight: bold; }"
        "QPushButton#aiScheduleBannerActionBtn:hover { background-color: %5; }"
        "QToolButton#aiScheduleBannerDelBtn { background: transparent; color: %6; border: 1px solid transparent; border-radius: 4px; font-weight: bold; }"
        "QToolButton#aiScheduleBannerDelBtn:hover { background-color: %7; color: #ffffff; }"
        "QToolButton#aiScheduleBannerDismissBtn { background: transparent; color: %3; border: 1px solid transparent; border-radius: 4px; font-weight: bold; }"
        "QToolButton#aiScheduleBannerDismissBtn:hover { background-color: %5; }")
        .arg(bg, border, fg,
             mDark ? QStringLiteral("#21262d") : QStringLiteral("#ffffff"),
             mDark ? QStringLiteral("#30363d") : QStringLiteral("#e2e8f0"),
             mDark ? QStringLiteral("#f87171") : QStringLiteral("#dc2626"),
             QStringLiteral("#dc2626")));

    if (mTextLabel) {
        mTextLabel->setStyleSheet(QStringLiteral("border: none; background: transparent; font-size: 8pt; color: %1;").arg(fg));
    }
}

// ============================================================================
// AiScheduleToast
// ============================================================================

AiScheduleToast::AiScheduleToast(QWidget *parent)
    : QFrame(parent,
             Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus)
{
    setObjectName(QStringLiteral("aiScheduleToast"));
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setFixedWidth(350);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 10, 10);
    root->setSpacing(6);

    auto *hdrRow = new QHBoxLayout();
    hdrRow->setContentsMargins(0, 0, 0, 0);
    hdrRow->setSpacing(6);

    mHeaderLabel = new QLabel(tr("⏰ ИИ-Инженер · Расписание"), this);
    QFont hf = mHeaderLabel->font();
    hf.setBold(true);
    hf.setPointSize(8);
    mHeaderLabel->setFont(hf);
    hdrRow->addWidget(mHeaderLabel, 1);

    mCloseBtn = new QToolButton(this);
    mCloseBtn->setText(QStringLiteral("×"));
    mCloseBtn->setCursor(Qt::PointingHandCursor);
    mCloseBtn->setFixedSize(20, 20);
    connect(mCloseBtn, &QToolButton::clicked, this, &QWidget::hide);
    hdrRow->addWidget(mCloseBtn, 0);
    root->addLayout(hdrRow);

    mTitleLabel = new QLabel(this);
    mTitleLabel->setTextFormat(Qt::PlainText);
    QFont tf = mTitleLabel->font();
    tf.setBold(true);
    tf.setPointSize(9);
    mTitleLabel->setFont(tf);
    mTitleLabel->setWordWrap(true);
    root->addWidget(mTitleLabel);

    mBodyLabel = new QLabel(this);
    mBodyLabel->setTextFormat(Qt::PlainText);
    mBodyLabel->setWordWrap(true);
    root->addWidget(mBodyLabel);

    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 2, 0, 0);
    btnRow->setSpacing(6);
    btnRow->addStretch(1);

    auto *laterBtn = new QPushButton(tr("Скрыть"), this);
    laterBtn->setObjectName(QStringLiteral("aiToastSecondaryBtn"));
    laterBtn->setCursor(Qt::PointingHandCursor);
    laterBtn->setFixedHeight(24);
    connect(laterBtn, &QPushButton::clicked, this, &QWidget::hide);
    btnRow->addWidget(laterBtn);

    mOpenBtn = new QPushButton(tr("Открыть чат"), this);
    mOpenBtn->setObjectName(QStringLiteral("aiToastPrimaryBtn"));
    mOpenBtn->setCursor(Qt::PointingHandCursor);
    mOpenBtn->setFixedHeight(24);
    connect(mOpenBtn, &QPushButton::clicked, this, [this]() {
        const QString sid = mSessionId;
        hide();
        emit openSessionRequested(sid);
    });
    btnRow->addWidget(mOpenBtn);
    root->addLayout(btnRow);

    mAutoHideTimer = new QTimer(this);
    mAutoHideTimer->setSingleShot(true);
    connect(mAutoHideTimer, &QTimer::timeout, this, &QWidget::hide);

    applyTheme();
}

void AiScheduleToast::setDarkTheme(bool dark)
{
    mDark = dark;
    applyTheme();
}

void AiScheduleToast::showNotification(Kind kind,
                                       const QString &title,
                                       const QString &body,
                                       const QString &sessionId,
                                       QWidget *anchorWindow,
                                       int autoHideMs)
{
    mKind = kind;
    mSessionId = sessionId;
    mAutoHideMs = qBound(3000, autoHideMs, 60000);

    if (kind == Kind::CompletedOk) {
        mHeaderLabel->setText(tr("✅ ИИ-Инженер · Отчёт по расписанию готов"));
    } else if (kind == Kind::CompletedError) {
        mHeaderLabel->setText(tr("⚠ ИИ-Инженер · Ошибка запуска по расписанию"));
    } else {
        mHeaderLabel->setText(tr("⏰ ИИ-Инженер · Запуск по расписанию"));
    }
    mTitleLabel->setText(title);
    QString clippedBody = body.trimmed();
    if (clippedBody.size() > 180) clippedBody = clippedBody.left(177).trimmed() + QStringLiteral("…");
    mBodyLabel->setText(clippedBody);
    mBodyLabel->setVisible(!clippedBody.isEmpty());

    applyTheme();
    adjustSize();
    positionNearWindow(anchorWindow);
    show();
    raise();
    mAutoHideTimer->start(mAutoHideMs);
}

void AiScheduleToast::enterEvent(QEnterEvent *event)
{
    QFrame::enterEvent(event);
    if (mAutoHideTimer && mAutoHideTimer->isActive()) {
        mAutoHideTimer->stop();
    }
}

void AiScheduleToast::leaveEvent(QEvent *event)
{
    QFrame::leaveEvent(event);
    if (mAutoHideTimer && isVisible()) {
        mAutoHideTimer->start(5000);
    }
}

void AiScheduleToast::positionNearWindow(QWidget *anchorWindow)
{
    QScreen *scr = nullptr;
    if (anchorWindow && anchorWindow->screen()) {
        scr = anchorWindow->screen();
    }
    if (!scr) {
        scr = QGuiApplication::primaryScreen();
    }
    if (!scr) return;
    const QRect avail = scr->availableGeometry();
    const int margin = 16;
    const int x = qMax(avail.left() + margin, avail.right() - width() - margin);
    const int y = qMax(avail.top() + margin, avail.bottom() - height() - margin);
    move(x, y);
}

void AiScheduleToast::applyTheme()
{
    const QString accent = (mKind == Kind::CompletedOk)
        ? QStringLiteral("#22c55e")
        : (mKind == Kind::CompletedError ? QStringLiteral("#ef4444") : QStringLiteral("#3b82f6"));

    if (mDark) {
        setStyleSheet(QStringLiteral(
            "QFrame#aiScheduleToast { background-color: #161b22; border: 2px solid %1; border-radius: 10px; }"
            "QPushButton#aiToastPrimaryBtn { background-color: #1f6feb; color: #ffffff; border: 1px solid #388bfd; border-radius: 5px; padding: 0px 10px; font-weight: bold; font-size: 8.5pt; }"
            "QPushButton#aiToastPrimaryBtn:hover { background-color: #388bfd; }"
            "QPushButton#aiToastSecondaryBtn { background-color: #21262d; color: #cbd5e1; border: 1px solid #30363d; border-radius: 5px; padding: 0px 9px; font-size: 8.5pt; }"
            "QPushButton#aiToastSecondaryBtn:hover { background-color: #30363d; }"
            "QToolButton { background: transparent; color: #94a3b8; border: none; font-weight: bold; }"
            "QToolButton:hover { color: #ffffff; }").arg(accent));
        if (mHeaderLabel) mHeaderLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent; border: none;").arg(accent));
        if (mTitleLabel) mTitleLabel->setStyleSheet(QStringLiteral("color: #f1f5f9; background: transparent; border: none;"));
        if (mBodyLabel) mBodyLabel->setStyleSheet(QStringLiteral("color: #cbd5e1; font-size: 8.5pt; background: transparent; border: none;"));
    } else {
        setStyleSheet(QStringLiteral(
            "QFrame#aiScheduleToast { background-color: #ffffff; border: 2px solid %1; border-radius: 10px; }"
            "QPushButton#aiToastPrimaryBtn { background-color: #2563eb; color: #ffffff; border: 1px solid #1d4ed8; border-radius: 5px; padding: 0px 10px; font-weight: bold; font-size: 8.5pt; }"
            "QPushButton#aiToastPrimaryBtn:hover { background-color: #1d4ed8; }"
            "QPushButton#aiToastSecondaryBtn { background-color: #f8fafc; color: #334155; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px 9px; font-size: 8.5pt; }"
            "QPushButton#aiToastSecondaryBtn:hover { background-color: #e2e8f0; }"
            "QToolButton { background: transparent; color: #64748b; border: none; font-weight: bold; }"
            "QToolButton:hover { color: #0f172a; }").arg(accent));
        if (mHeaderLabel) mHeaderLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent; border: none;").arg(accent));
        if (mTitleLabel) mTitleLabel->setStyleSheet(QStringLiteral("color: #0f172a; background: transparent; border: none;"));
        if (mBodyLabel) mBodyLabel->setStyleSheet(QStringLiteral("color: #475569; font-size: 8.5pt; background: transparent; border: none;"));
    }
}
