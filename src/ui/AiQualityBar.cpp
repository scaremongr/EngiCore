#include "AiQualityBar.h"

#define AICOREUI_REV_STR_IMPL(x) #x
#define AICOREUI_REV_STR(x) AICOREUI_REV_STR_IMPL(x)
#ifndef AICORE_BUILD_REVISION
#  define AICORE_BUILD_REVISION unknown
#endif

int aiCoreUiAbiVersion()
{
    return AICOREUI_ABI_VERSION;
}

const char *aiCoreUiBuildRevision()
{
    return AICOREUI_REV_STR(AICORE_BUILD_REVISION);
}

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>
#include <QVBoxLayout>

// Installed and used exclusively on the GUI thread, for the current login.
static QPointer<AiQualitySink> activeSink;

AiQualitySink *AiQualitySink::current() { return activeSink.data(); }
void AiQualitySink::install()
{
    if (activeSink) activeSink->revoke();
    activeSink = this;
}
void AiQualitySink::revoke()
{
    if (activeSink == this) activeSink.clear();
    emit disabled();
}

AiQualityBar::AiQualityBar(QWidget *parent)
    : QFrame(parent)
{
    setObjectName(QStringLiteral("aiQualityBar"));
    setContextMenuPolicy(Qt::CustomContextMenu);
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(6, 3, 6, 3);
    outer->setSpacing(3);

    // Row 1: status text + thumbs chips + optional recovery action + dismiss (X)
    auto *row1 = new QHBoxLayout();
    row1->setContentsMargins(0, 0, 0, 0);
    row1->setSpacing(4);

    mStatus = new QLabel(this);
    mStatus->setObjectName(QStringLiteral("aiQualityStatus"));
    mStatus->setWordWrap(true);
    mStatus->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    row1->addWidget(mStatus, 1);

    mGood = new QPushButton(tr("👍 Получилось"), this);
    mGood->setObjectName(QStringLiteral("aiQualityGood"));
    mGood->setCheckable(true);
    mGood->setCursor(Qt::PointingHandCursor);
    mGood->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    row1->addWidget(mGood);

    mBad = new QPushButton(tr("👎 Есть проблема"), this);
    mBad->setObjectName(QStringLiteral("aiQualityBad"));
    mBad->setCheckable(true);
    mBad->setCursor(Qt::PointingHandCursor);
    mBad->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    row1->addWidget(mBad);

    mRecoveryBtn = new QPushButton(this);
    mRecoveryBtn->setObjectName(QStringLiteral("aiQualityRecoveryBtn"));
    mRecoveryBtn->setCursor(Qt::PointingHandCursor);
    mRecoveryBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mRecoveryBtn->hide();
    row1->addWidget(mRecoveryBtn);

    mDismissBtn = new QPushButton(QStringLiteral("✕"), this);
    mDismissBtn->setObjectName(QStringLiteral("aiQualityDismiss"));
    mDismissBtn->setContextMenuPolicy(Qt::CustomContextMenu);
    mDismissBtn->setToolTip(tr("Скрыть для этого ответа (правый клик — больше не показывать панель оценки)"));
    mDismissBtn->setAccessibleName(tr("Скрыть панель оценки"));
    mDismissBtn->setFixedSize(22, 22);
    mDismissBtn->setCursor(Qt::PointingHandCursor);
    row1->addWidget(mDismissBtn);
    outer->addLayout(row1);

    // Row 2: Problem reason composer + optional Tier-2 comment & turn details checkbox
    mProblemPane = new QWidget(this);
    mProblemPane->setObjectName(QStringLiteral("aiQualityProblemPane"));
    auto *probLay = new QVBoxLayout(mProblemPane);
    probLay->setContentsMargins(0, 1, 0, 0);
    probLay->setSpacing(3);

    auto *reasonRow = new QHBoxLayout();
    reasonRow->setContentsMargins(0, 0, 0, 0);
    reasonRow->setSpacing(4);
    mReasons = new QComboBox(mProblemPane);
    mReasons->setObjectName(QStringLiteral("aiQualityReason"));
    mReasons->setAccessibleName(tr("Причина отрицательной оценки"));
    mReasons->addItem(tr("Выберите причину (необязательно)"));
    mReasons->addItem(tr("Неверный результат"), QStringLiteral("incorrect"));
    mReasons->addItem(tr("Задача не выполнена"), QStringLiteral("incomplete"));
    mReasons->addItem(tr("Файлы потеряны или перепутаны"), QStringLiteral("missing_files"));
    mReasons->addItem(tr("Слишком долго"), QStringLiteral("slow"));
    mReasons->addItem(tr("Интерфейс завис"), QStringLiteral("freeze"));
    mReasons->addItem(tr("Задача понята неверно"), QStringLiteral("misunderstood"));
    mReasons->addItem(tr("Другая проблема"), QStringLiteral("other"));
    mReasons->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mReasons->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mReasons->setMinimumContentsLength(10);
    mReasons->hide();
    reasonRow->addWidget(mReasons, 1);

    mSubmitBadBtn = new QPushButton(tr("Уточнить"), mProblemPane);
    mSubmitBadBtn->setObjectName(QStringLiteral("aiQualitySubmitBad"));
    mSubmitBadBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    mSubmitBadBtn->setEnabled(false);
    reasonRow->addWidget(mSubmitBadBtn);

    mCancel = new QPushButton(tr("Готово"), mProblemPane);
    mCancel->setObjectName(QStringLiteral("aiQualityCancel"));
    mCancel->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    reasonRow->addWidget(mCancel);
    probLay->addLayout(reasonRow);

    mDetailsRow = new QWidget(mProblemPane);
    mDetailsRow->setObjectName(QStringLiteral("aiQualityDetailsRow"));
    auto *detLay = new QHBoxLayout(mDetailsRow);
    detLay->setContentsMargins(0, 0, 0, 0);
    detLay->setSpacing(6);
    mCommentEdit = new QLineEdit(mDetailsRow);
    mCommentEdit->setObjectName(QStringLiteral("aiQualityComment"));
    mCommentEdit->setPlaceholderText(tr("Комментарий: что пошло не так? (необязательно)"));
    mCommentEdit->setMaxLength(1000);
    mCommentEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    detLay->addWidget(mCommentEdit, 1);

    mIncludeDetailsCheck = new QCheckBox(tr("Приложить детали хода"), mDetailsRow);
    mIncludeDetailsCheck->setObjectName(QStringLiteral("aiQualityIncludeDetails"));
    mIncludeDetailsCheck->setToolTip(
        tr("Передать модель, трассу инструментов и фрагменты запроса/ответа для разбора. "
           "Для закрытых проектов автоматически применяется DLP-маскировка."));
    mIncludeDetailsCheck->setChecked(true);
    mIncludeDetailsCheck->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    detLay->addWidget(mIncludeDetailsCheck);
    probLay->addWidget(mDetailsRow);

    mProblemPane->hide();
    outer->addWidget(mProblemPane);

    connect(mGood, &QPushButton::clicked, this, [this]() {
        record(QStringLiteral("positive"), QStringLiteral("none"));
    });
    connect(mBad, &QPushButton::clicked, this, [this]() {
        const QString initialReason = (!mCurrentReason.isEmpty() && mCurrentReason != QLatin1String("none"))
            ? mCurrentReason
            : QStringLiteral("other");
        // 1-click best practice: save the negative vote + Tier-2 context immediately,
        // before opening the optional reason/comment enrichment strip.
        record(QStringLiteral("negative"), initialReason);
        if (!mSnapshot.isEmpty()) {
            showProblemComposer(true);
        }
    });
    connect(mCancel, &QPushButton::clicked, this, [this]() {
        showProblemComposer(false);
        updateButtonStates();
        if (mCurrentRating == QLatin1String("negative") && mCurrentReason == QLatin1String("other") && mStatus) {
            mStatus->setText(tr("Принято — Другая проблема"));
        }
    });
    connect(mDismissBtn, &QPushButton::clicked, this, [this]() {
        hide();
    });
    connect(this, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        showContextMenuAt(mapToGlobal(pos));
    });
    connect(mDismissBtn, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        showContextMenuAt(mDismissBtn->mapToGlobal(pos));
    });
    connect(mRecoveryBtn, &QPushButton::clicked, this, [this]() {
        if (!mRecoveryActionCode.isEmpty()) {
            emit recoveryActionRequested(mRecoveryActionCode, mCurrentReason);
        }
    });
    connect(mReasons, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) {
        if (mSubmitBadBtn) {
            const bool hasComment = mCommentEdit && !mCommentEdit->text().trimmed().isEmpty();
            mSubmitBadBtn->setEnabled(i > 0 || hasComment);
        }
    });
    connect(mCommentEdit, &QLineEdit::textChanged, this, [this](const QString &txt) {
        if (mSubmitBadBtn) {
            const int i = mReasons ? mReasons->currentIndex() : 0;
            mSubmitBadBtn->setEnabled(i > 0 || !txt.trimmed().isEmpty());
        }
    });
    connect(mReasons, &QComboBox::activated, this, [this](int i) {
        if (i > 0 && mProblemPane && !mProblemPane->isHidden()) {
            record(QStringLiteral("negative"), mReasons->itemData(i).toString());
        }
    });
    connect(mSubmitBadBtn, &QPushButton::clicked, this, [this]() {
        const int i = mReasons->currentIndex();
        const QString effectiveReason = (i > 0)
            ? mReasons->itemData(i).toString()
            : ((!mCurrentReason.isEmpty() && mCurrentReason != QLatin1String("none"))
                   ? mCurrentReason
                   : QStringLiteral("other"));
        record(QStringLiteral("negative"), effectiveReason);
        showProblemComposer(false);
    });
    connect(mCommentEdit, &QLineEdit::returnPressed, this, [this]() {
        const int i = mReasons->currentIndex();
        const QString effectiveReason = (i > 0)
            ? mReasons->itemData(i).toString()
            : ((!mCurrentReason.isEmpty() && mCurrentReason != QLatin1String("none"))
                   ? mCurrentReason
                   : QStringLiteral("other"));
        record(QStringLiteral("negative"), effectiveReason);
        showProblemComposer(false);
    });

    applyTheme(false);
    setToolTip(tr("Оценка ответа. Вы можете изменить её позже, нажав другую кнопку (ПКМ — скрыть панель навсегда)."));
    hide();
}

bool AiQualityBar::allowsDetailsCurrently() const
{
    if (mHost) return mHost->allowsIncidentDetails();
    return !mDirectory.isEmpty() && mPilotAllowDetails;
}

bool AiQualityBar::shouldShowInteractivePrompt() const
{
    if (!mUserPromptVisible) return false;
    if (mHost) return mHost->allowsInteractivePrompt();
    return !mDirectory.isEmpty() && mPilotInteractivePrompt;
}

void AiQualityBar::showContextMenuAt(const QPoint &globalPos)
{
    QMenu menu(this);
    QAction *hideOnce = menu.addAction(tr("Скрыть для этого ответа"));
    QAction *muteForever = menu.addAction(
        tr("Больше не показывать панель оценки (можно включить в Настройках)"));
    QAction *chosen = menu.exec(globalPos);
    if (chosen == hideOnce) {
        hide();
    } else if (chosen == muteForever) {
        setUserPromptVisible(false);
        emit mutePromptBarRequested();
    }
}

void AiQualityBar::applyTheme(bool dark)
{
    mDark = dark;
    const QString bg = dark ? QStringLiteral("#131a26") : QStringLiteral("#f8fafc");
    const QString bd = dark ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    const QString fg = dark ? QStringLiteral("#e2e8f0") : QStringLiteral("#1e293b");
    const QString btnBg = dark ? QStringLiteral("#1e293b") : QStringLiteral("#ffffff");
    const QString btnBd = dark ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
    const QString btnHover = dark ? QStringLiteral("#273549") : QStringLiteral("#f1f5f9");
    const QString okBg = dark ? QStringLiteral("#052e16") : QStringLiteral("#dcfce7");
    const QString okBd = dark ? QStringLiteral("#22c55e") : QStringLiteral("#16a34a");
    const QString okFg = dark ? QStringLiteral("#bbf7d0") : QStringLiteral("#166534");
    const QString badBg = dark ? QStringLiteral("#450a0a") : QStringLiteral("#fee2e2");
    const QString badBd = dark ? QStringLiteral("#ef4444") : QStringLiteral("#dc2626");
    const QString badFg = dark ? QStringLiteral("#fecaca") : QStringLiteral("#991b1b");
    const QString recBg = dark ? QStringLiteral("#1e3a8a") : QStringLiteral("#dbeafe");
    const QString recBd = dark ? QStringLiteral("#3b82f6") : QStringLiteral("#2563eb");
    const QString recFg = dark ? QStringLiteral("#dbeafe") : QStringLiteral("#1e40af");
    const QString inputBg = dark ? QStringLiteral("#0f172a") : QStringLiteral("#ffffff");
    const QString muted = dark ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b");

    setStyleSheet(QStringLiteral(
        "QFrame#aiQualityBar { background-color: %1; border: 1px solid %2; border-radius: 6px; }"
        "QFrame#aiQualityBar QLabel { color: %3; font-size: 8.2pt; background: transparent; border: none; }"
        "QFrame#aiQualityBar QCheckBox { color: %16; font-size: 8pt; background: transparent; }"
        "QFrame#aiQualityBar QLineEdit, QFrame#aiQualityBar QComboBox {"
        "  background-color: %15; color: %3; border: 1px solid %5; border-radius: 4px;"
        "  padding: 2px 6px; min-height: 20px; font-size: 8.1pt; }"
        "QFrame#aiQualityBar QPushButton {"
        "  background-color: %4; color: %3; border: 1px solid %5; border-radius: 4px;"
        "  padding: 2px 7px; min-height: 20px; font-size: 8.1pt; }"
        "QFrame#aiQualityBar QPushButton:hover { background-color: %6; }"
        "QFrame#aiQualityBar QPushButton#aiQualityGood,"
        "QFrame#aiQualityBar QPushButton#aiQualityBad {"
        "  padding: 2px 12px; min-width: 108px; }"
        "QFrame#aiQualityBar QPushButton#aiQualityGood:checked {"
        "  background-color: %7; border-color: %8; color: %9; font-weight: bold; }"
        "QFrame#aiQualityBar QPushButton#aiQualityBad:checked {"
        "  background-color: %10; border-color: %11; color: %12; font-weight: bold; }"
        "QFrame#aiQualityBar QPushButton#aiQualityRecoveryBtn {"
        "  background-color: %13; border-color: %14; color: %17; font-weight: bold; }"
        "QFrame#aiQualityBar QPushButton#aiQualityDismiss {"
        "  border: none; background: transparent; color: %16; padding: 0px; min-height: 20px; }"
        "QFrame#aiQualityBar QPushButton#aiQualityDismiss:hover { color: %3; background-color: %6; }")
                      .arg(bg, bd, fg, btnBg, btnBd, btnHover,
                           okBg, okBd, okFg,
                           badBg, badBd, badFg,
                           recBg, recBd, inputBg, muted, recFg));
}

void AiQualityBar::showProblemComposer(bool visible)
{
    if (visible && mDetailsRow) {
        mDetailsRow->setVisible(allowsDetailsCurrently());
    }
    if (visible && !mCurrentReason.isEmpty() &&
        mCurrentReason != QLatin1String("none") &&
        mCurrentReason != QLatin1String("other")) {
        const int idx = mReasons->findData(mCurrentReason);
        mReasons->setCurrentIndex(idx > 0 ? idx : 0);
    } else if (visible) {
        mReasons->setCurrentIndex(0);
    }
    const bool hasComment = mCommentEdit && !mCommentEdit->text().trimmed().isEmpty();
    mSubmitBadBtn->setEnabled(mReasons->currentIndex() > 0 || hasComment);
    mReasons->setVisible(visible);
    mProblemPane->setVisible(visible);
    if (visible) mReasons->setFocus();
}

void AiQualityBar::updateButtonStates()
{
    if (mGood) mGood->setChecked(mCurrentRating == QLatin1String("positive"));
    if (mBad) mBad->setChecked(mCurrentRating == QLatin1String("negative"));
}

void AiQualityBar::updateRecoveryAction(const QString &reasonCode)
{
    mRecoveryActionCode.clear();
    if (!mRecoveryBtn) return;
    if (mCurrentRating != QLatin1String("negative")) {
        mRecoveryBtn->hide();
        return;
    }
    if (reasonCode == QLatin1String("slow") || reasonCode == QLatin1String("freeze")) {
        mRecoveryActionCode = QStringLiteral("enable_economy");
        mRecoveryBtn->setText(tr("⚡ Эконом"));
        mRecoveryBtn->setToolTip(tr("Включить экономичный режим, чтобы ускорить ответы"));
    } else if (reasonCode == QLatin1String("missing_files")) {
        mRecoveryActionCode = QStringLiteral("show_deliverables");
        mRecoveryBtn->setText(tr("📂 Файлы"));
        mRecoveryBtn->setToolTip(tr("Показать итоговые файлы этой сессии"));
    } else {
        mRecoveryActionCode = QStringLiteral("refine_prompt");
        mRecoveryBtn->setText(tr("↻ Уточнить"));
        mRecoveryBtn->setToolTip(tr("Подготовить уточнение в поле ввода"));
    }
    mRecoveryBtn->show();
}

void AiQualityBar::setPilotDirectory(const QString &path)
{
    clearAnswer();
    mDirectory.clear();
    if (!path.isEmpty() && QDir::isAbsolutePath(path))
        mDirectory = QDir::cleanPath(path);
}

void AiQualityBar::setPilotAllowDetails(bool allow)
{
    mPilotAllowDetails = allow;
    if (mDetailsRow) mDetailsRow->setVisible(allowsDetailsCurrently());
}

void AiQualityBar::setPilotInteractivePrompt(bool allow)
{
    mPilotInteractivePrompt = allow;
    if (!shouldShowInteractivePrompt()) {
        hide();
    } else if (!mSnapshot.isEmpty()) {
        show();
    }
}

void AiQualityBar::setUserPromptVisible(bool visible)
{
    if (mUserPromptVisible == visible) return;
    mUserPromptVisible = visible;
    if (!mUserPromptVisible) {
        hide();
    } else if (!mSnapshot.isEmpty() && shouldShowInteractivePrompt()) {
        show();
    }
}

void AiQualityBar::clearAnswer()
{
    if (mHost) disconnect(mHost, nullptr, this, nullptr);
    mHost.clear();
    mBoundGeneration = 0;
    mSnapshot = {};
    mTurnCtx = {};
    mCurrentRating.clear();
    mCurrentReason.clear();
    mCurrentOutcomeSignal.clear();
    mRecoveryActionCode.clear();
    if (mCommentEdit) mCommentEdit->clear();
    if (mIncludeDetailsCheck) mIncludeDetailsCheck->setChecked(true);
    if (mProblemPane) mProblemPane->hide();
    if (mRecoveryBtn) mRecoveryBtn->hide();
    updateButtonStates();
    hide();
}

void AiQualityBar::notifyTurnStarted()
{
    clearAnswer();
    mTurnStartSink = AiQualitySink::current();
    mTurnStartGeneration = mTurnStartSink ? mTurnStartSink->contextGeneration() : 0;
    mHasTurnStartSnapshot = true;
}

void AiQualityBar::beginAnswer(const QString &delivery,
                               const QJsonObject &turnDims,
                               const AiQualityTurnContext &turnCtx)
{
    clearAnswer();
    const bool hadTurnSnapshot = mHasTurnStartSnapshot;
    const QPointer<AiQualitySink> startSink = mTurnStartSink;
    const quint64 startGen = mTurnStartGeneration;
    mHasTurnStartSnapshot = false;
    mTurnStartSink.clear();
    mTurnStartGeneration = 0;
    if (delivery == QLatin1String("waiting")) return;
    if (mDirectory.isEmpty()) {
        auto *sink = AiQualitySink::current();
        if (!sink || !sink->available()) return;
        const quint64 curGen = sink->contextGeneration();
        if (hadTurnSnapshot && startGen != 0 && (sink != startSink || curGen != startGen)) {
            sink->recordContextDrop();
            return;
        }
        mHost = sink;
        mBoundGeneration = curGen;
        connect(sink, &AiQualitySink::disabled, this, &AiQualityBar::clearAnswer);
        connect(sink, &QObject::destroyed, this, [this] { clearAnswer(); });
        connect(sink, &AiQualitySink::completed, this, [this](QString id, int rev, bool ok) {
            if (!mHost || !mHost->available() || mHost->contextGeneration() != mBoundGeneration) {
                clearAnswer();
                return;
            }
            if (id != mSnapshot["answer_id"].toString() || rev != mSnapshot["revision"].toInt()) return;
            const QString rating = mSnapshot["rating"].toString();
            if (!ok) mStatus->setText(tr("Не отправлено. Повторите оценку."));
            else if (rating == QLatin1String("unrated")) mStatus->setText(tr("Результат подошёл?"));
            else if (rating == QLatin1String("positive")) mStatus->setText(tr("Принято — полезно"));
            else if (mSnapshot["reason"].toString() == QLatin1String("other") &&
                     mProblemPane && !mProblemPane->isHidden()) {
                mStatus->setText(tr("Отмечено: есть проблема (можно уточнить причину)"));
            } else {
                mStatus->setText(tr("Принято — %1").arg(mReasons->itemText(
                    mReasons->findData(mSnapshot["reason"].toString()))));
            }
        });
        setToolTip(mHost->allowsIncidentDetails()
                       ? tr("Оценка сохраняется в БД; при жалобе можно приложить комментарий и детали хода (с авто-DLP для закрытых проектов). ПКМ — больше не показывать панель.")
                       : tr("Оценка и статус выдачи поступят в БД без текста беседы и имён файлов. ПКМ — больше не показывать панель."));
    } else {
        setToolTip(mPilotAllowDetails
                       ? tr("Локальный мониторинг: при жалобе можно приложить комментарий и детали хода. ПКМ — больше не показывать панель.")
                       : tr("Оценка хранится в локальном каталоге пилота. ПКМ — больше не показывать панель."));
    }
    mTurnCtx = turnCtx;
    if (mDetailsRow) mDetailsRow->setVisible(allowsDetailsCurrently());

    const QString propBuild = QCoreApplication::instance()->property("aiQualityBuild").toString().trimmed();
    static const QRegularExpression kDimRe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$"));
    const QString fallbackBuild = (!propBuild.isEmpty() && kDimRe.match(propBuild.left(64)).hasMatch())
        ? propBuild.left(64)
        : QStringLiteral("standalone-%1").arg(QLatin1String(aiCoreUiBuildRevision())).left(64);
    mSnapshot = QJsonObject{
        {"schema_version", 1},
        {"answer_id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"revision", 0},
        {"day", QDateTime::currentDateTimeUtc().date().toString(Qt::ISODate)},
        {"build_id", fallbackBuild},
        {"delivery", delivery}
    };
    if (mHost) {
        mSnapshot["build_id"] = mHost->buildId();
    }
    static const QStringList kAllowedDims = {
        QStringLiteral("aicore_build_id"), QStringLiteral("dwg_build_id"),
        QStringLiteral("app_version"), QStringLiteral("aicore_version"),
        QStringLiteral("dwg_core_version"), QStringLiteral("runner_type"),
        QStringLiteral("operation_class"), QStringLiteral("provider_type"),
        QStringLiteral("verification_status"), QStringLiteral("model_tag"),
        QStringLiteral("execution_mode"), QStringLiteral("reasoning_effort"),
        QStringLiteral("outcome_signal")
    };
    static const QStringList kValidVerif = {
        QStringLiteral("verified"), QStringLiteral("unverified"),
        QStringLiteral("failed"), QStringLiteral("not_applicable"),
        QStringLiteral("unknown")
    };
    static const QStringList kValidOutcomes = {
        QStringLiteral("none"), QStringLiteral("plan_staged"),
        QStringLiteral("plan_approved"), QStringLiteral("plan_discarded"),
        QStringLiteral("plan_abandoned"), QStringLiteral("artifact_opened"),
        QStringLiteral("turn_undone")
    };
    const QJsonObject hostMeta = mHost ? mHost->metadata() : QJsonObject{};
    for (const QString &k : kAllowedDims) {
        QString val = turnDims.contains(k) ? turnDims.value(k).toString().trimmed()
                                           : hostMeta.value(k).toString().trimmed();
        if (val.isEmpty() && k == QLatin1String("aicore_build_id")) {
            val = QStringLiteral("aicore-%1").arg(QLatin1String(aiCoreUiBuildRevision())).left(64);
        }
        if (val.isEmpty()) continue;
        if (!kDimRe.match(val).hasMatch()) continue;
        if (k == QLatin1String("verification_status") && !kValidVerif.contains(val)) continue;
        if (k == QLatin1String("outcome_signal") && !kValidOutcomes.contains(val)) continue;
        mSnapshot[k] = val;
    }
    static const QStringList kAllowedMetrics = {
        QStringLiteral("turn_ms"), QStringLiteral("ttft_ms"),
        QStringLiteral("tool_calls"), QStringLiteral("tool_errors"),
        QStringLiteral("max_gui_stall_ms")
    };
    for (const QString &mk : kAllowedMetrics) {
        if (!turnDims.contains(mk)) continue;
        const qint64 mv = turnDims.value(mk).toInteger(-1);
        if (mv >= 0 && mv <= 86400000) {
            mSnapshot[mk] = static_cast<int>(mv);
        }
    }
    mCurrentOutcomeSignal = mSnapshot.value(QStringLiteral("outcome_signal")).toString(QStringLiteral("none"));
    record(QStringLiteral("unrated"), QStringLiteral("none"));
    if (!mSnapshot.isEmpty() && shouldShowInteractivePrompt()) {
        show();
    }
}

void AiQualityBar::updateOutcomeSignal(const QString &outcomeSignal)
{
    if (mSnapshot.isEmpty() || (!mHost && mDirectory.isEmpty())) return;
    static const QStringList kValidOutcomes = {
        QStringLiteral("none"), QStringLiteral("plan_staged"),
        QStringLiteral("plan_approved"), QStringLiteral("plan_discarded"),
        QStringLiteral("plan_abandoned"), QStringLiteral("artifact_opened"),
        QStringLiteral("turn_undone")
    };
    const QString clean = outcomeSignal.trimmed();
    if (!kValidOutcomes.contains(clean) || clean == mCurrentOutcomeSignal) return;
    mSnapshot[QStringLiteral("outcome_signal")] = clean;
    mCurrentOutcomeSignal = clean;
    const QString rating = mCurrentRating.isEmpty() ? QStringLiteral("unrated") : mCurrentRating;
    const QString reason = mCurrentReason.isEmpty() ? QStringLiteral("none") : mCurrentReason;
    record(rating, reason, /*silentOutcomeOnly=*/true);
}

void AiQualityBar::record(const QString &rating, const QString &reason, bool silentOutcomeOnly)
{
    if (mSnapshot.isEmpty() || (!mHost && mDirectory.isEmpty())) return;
    const int nextRev = mSnapshot.value("revision").toInt() + 1;
    if (nextRev > 32) return;
    if (!silentOutcomeOnly && rating != QLatin1String("negative")) {
        showProblemComposer(false);
    }
    QJsonObject next = mSnapshot;
    const bool keepExistingAutoDetails = silentOutcomeOnly &&
        (rating == QLatin1String("negative") ||
         (rating == QLatin1String("unrated") && mTurnCtx.autoCapture));
    if (!keepExistingAutoDetails) {
        next.remove(QStringLiteral("incident_details"));
    }
    next["rating"] = rating;
    next["reason"] = reason;
    next["revision"] = nextRev;

    const bool shouldAttachAutoDetails =
        (rating == QLatin1String("unrated") && mTurnCtx.autoCapture && allowsDetailsCurrently());
    if (!silentOutcomeOnly && allowsDetailsCurrently() &&
        (rating == QLatin1String("negative") || shouldAttachAutoDetails)) {
        const QString comment = mCommentEdit ? mCommentEdit->text().trimmed().left(1000) : QString();
        const QString effectiveComment = !comment.isEmpty()
            ? comment
            : (shouldAttachAutoDetails ? mTurnCtx.autoCaptureSummary.trimmed().left(1000) : QString());
        const bool attachCtx = shouldAttachAutoDetails || (mIncludeDetailsCheck && mIncludeDetailsCheck->isChecked());
        if (attachCtx || !effectiveComment.isEmpty()) {
            QJsonObject det;
            if (!effectiveComment.isEmpty()) det.insert(QStringLiteral("comment"), effectiveComment);
            if (attachCtx) {
                if (!mTurnCtx.modelId.isEmpty()) det.insert(QStringLiteral("model_id"), mTurnCtx.modelId.left(160));
                if (!mTurnCtx.executionMode.isEmpty()) det.insert(QStringLiteral("execution_mode"), mTurnCtx.executionMode.left(32));
                if (!mTurnCtx.reasoningEffort.isEmpty()) det.insert(QStringLiteral("reasoning_effort"), mTurnCtx.reasoningEffort.left(24));
                if (mTurnCtx.projectId > 0) det.insert(QStringLiteral("project_id"), mTurnCtx.projectId);
                if (mTurnCtx.plotId > 0) det.insert(QStringLiteral("plot_id"), mTurnCtx.plotId);
                if (!mTurnCtx.fileName.isEmpty()) det.insert(QStringLiteral("file_name"), mTurnCtx.fileName.left(260));
                if (!mTurnCtx.sessionId.isEmpty()) det.insert(QStringLiteral("session_id"), mTurnCtx.sessionId.left(96));
                det.insert(QStringLiteral("dlp_redacted"), mTurnCtx.dlpRedacted);
                if (!mTurnCtx.promptExcerpt.isEmpty()) det.insert(QStringLiteral("prompt_excerpt"), mTurnCtx.promptExcerpt.left(4000));
                if (!mTurnCtx.answerExcerpt.isEmpty()) det.insert(QStringLiteral("answer_excerpt"), mTurnCtx.answerExcerpt.left(4000));
                if (!mTurnCtx.toolTrace.isEmpty()) det.insert(QStringLiteral("tool_trace"), mTurnCtx.toolTrace);
                if (!mTurnCtx.w7RunId.isEmpty()) det.insert(QStringLiteral("w7_run_id"), mTurnCtx.w7RunId.left(64));
                if (mTurnCtx.turnMs > 0) det.insert(QStringLiteral("turn_ms"), mTurnCtx.turnMs);
                if (mTurnCtx.ttftMs > 0) det.insert(QStringLiteral("ttft_ms"), mTurnCtx.ttftMs);
                if (mTurnCtx.promptTokens > 0) det.insert(QStringLiteral("prompt_tokens"), mTurnCtx.promptTokens);
                if (mTurnCtx.completionTokens > 0) det.insert(QStringLiteral("completion_tokens"), mTurnCtx.completionTokens);
                if (mTurnCtx.compactionCount > 0) det.insert(QStringLiteral("compaction_count"), mTurnCtx.compactionCount);
                if (mTurnCtx.maxGuiStallMs > 0) det.insert(QStringLiteral("max_gui_stall_ms"), mTurnCtx.maxGuiStallMs);
                if (!mTurnCtx.diagnosticJson.isEmpty()) det.insert(QStringLiteral("diagnostic_json"), mTurnCtx.diagnosticJson);
            }
            if (!det.isEmpty()) {
                next.insert(QStringLiteral("incident_details"), det);
            }
        }
    }

    if (mHost) {
        if (!mHost->available() || mHost->contextGeneration() != mBoundGeneration) {
            if (mHost) mHost->recordContextDrop();
            clearAnswer();
            return;
        }
        mSnapshot = next;
        mCurrentRating = rating;
        mCurrentReason = reason;
        if (!silentOutcomeOnly) {
            updateButtonStates();
            updateRecoveryAction(reason);
            mStatus->setText(tr("Отправка…"));
        }
        mHost->submit(next);
        return;
    }

    // Keep Tier-1 file clean on disk (never write incident_details into directory-mode pilot JSON unless sink handles it)
    QJsonObject fileObj = next;
    fileObj.remove(QStringLiteral("incident_details"));
    const QByteArray bytes = QJsonDocument(fileObj).toJson(QJsonDocument::Compact);
    QSaveFile file(QDir(mDirectory).filePath(fileObj.value("answer_id").toString() + ".json"));
    if (!QDir().mkpath(mDirectory) || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit()) {
        if (!silentOutcomeOnly) {
            mStatus->setText(tr("Запись не удалась. Повторите оценку."));
        }
        return;
    }
    mSnapshot = next;
    mCurrentRating = rating;
    mCurrentReason = reason;
    if (!silentOutcomeOnly) {
        updateButtonStates();
        updateRecoveryAction(reason);
        if (rating == QLatin1String("unrated"))
            mStatus->setText(tr("Результат подошёл?"));
        else if (rating == QLatin1String("positive"))
            mStatus->setText(tr("Отмечено как полезное"));
        else if (reason == QLatin1String("other") && mProblemPane && !mProblemPane->isHidden())
            mStatus->setText(tr("Отмечено: есть проблема (можно уточнить причину)"));
        else
            mStatus->setText(tr("Сохранено — %1").arg(mReasons->itemText(mReasons->findData(reason))));
    }
}
