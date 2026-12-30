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

#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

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
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(4, 2, 4, 2);
    mStatus = new QLabel(this);
    mStatus->setWordWrap(true);
    row->addWidget(mStatus, 1);
    mGood = new QPushButton(tr("Получилось"), this);
    mGood->setObjectName(QStringLiteral("aiQualityGood"));
    mBad = new QPushButton(tr("Есть проблема"), this);
    mBad->setObjectName(QStringLiteral("aiQualityBad"));
    row->addWidget(mGood);
    row->addWidget(mBad);
    mReasons = new QComboBox(this);
    mReasons->setObjectName(QStringLiteral("aiQualityReason"));
    mReasons->setAccessibleName(tr("Причина отрицательной оценки"));
    mReasons->addItem(tr("Выберите причину"));
    mReasons->addItem(tr("Неверный результат"), QStringLiteral("incorrect"));
    mReasons->addItem(tr("Задача не выполнена"), QStringLiteral("incomplete"));
    mReasons->addItem(tr("Файлы потеряны или перепутаны"), QStringLiteral("missing_files"));
    mReasons->addItem(tr("Слишком долго"), QStringLiteral("slow"));
    mReasons->addItem(tr("Интерфейс завис"), QStringLiteral("freeze"));
    mReasons->addItem(tr("Задача понята неверно"), QStringLiteral("misunderstood"));
    mReasons->addItem(tr("Другая проблема"), QStringLiteral("other"));
    mReasons->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mReasons->setMinimumContentsLength(12);
    row->addWidget(mReasons, 2);
    mCancel = new QPushButton(tr("Отмена"), this);
    mCancel->setObjectName(QStringLiteral("aiQualityCancel"));
    row->addWidget(mCancel);
    connect(mGood, &QPushButton::clicked, this, [this]() {
        record(QStringLiteral("positive"), QStringLiteral("none"));
    });
    connect(mBad, &QPushButton::clicked, this, [this]() { showReasons(true); });
    connect(mCancel, &QPushButton::clicked, this, [this]() { showReasons(false); });
    connect(mReasons, &QComboBox::activated, this, [this](int i) {
        if (i > 0 && !mReasons->isHidden())
            record(QStringLiteral("negative"), mReasons->itemData(i).toString());
    });
    setToolTip(tr("Оценка хранится в локальном каталоге пилота. Текст ответа и имя файла не сохраняются."));
    hide();
}

void AiQualityBar::showReasons(bool visible)
{
    mGood->setVisible(!visible);
    mBad->setVisible(!visible);
    mReasons->setCurrentIndex(0);
    mReasons->setVisible(visible);
    mCancel->setVisible(visible);
    if (visible) mReasons->setFocus();
}

void AiQualityBar::setPilotDirectory(const QString &path)
{
    clearAnswer();
    mDirectory.clear();
    if (!path.isEmpty() && QDir::isAbsolutePath(path))
        mDirectory = QDir::cleanPath(path);
}

void AiQualityBar::clearAnswer()
{
    if (mHost) disconnect(mHost, nullptr, this, nullptr);
    mHost.clear();
    mBoundGeneration = 0;
    mSnapshot = {};
    hide();
}

void AiQualityBar::notifyTurnStarted()
{
    clearAnswer();
    mTurnStartSink = AiQualitySink::current();
    mTurnStartGeneration = mTurnStartSink ? mTurnStartSink->contextGeneration() : 0;
    mHasTurnStartSnapshot = true;
}

void AiQualityBar::beginAnswer(const QString &delivery, const QJsonObject &turnDims)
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
            else if (rating == "unrated") mStatus->setText(tr("Результат подошёл?"));
            else if (rating == "positive") mStatus->setText(tr("Принято — полезно"));
            else mStatus->setText(tr("Принято — %1").arg(mReasons->itemText(
                mReasons->findData(mSnapshot["reason"].toString()))));
        });
        setToolTip(tr("Оценка и статус выдачи поступят в тестовую БД без текста беседы и имён файлов."));
    } else {
        setToolTip(tr("Оценка хранится в локальном каталоге пилота."));
    }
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
        QStringLiteral("verification_status")
    };
    static const QStringList kValidVerif = {
        QStringLiteral("verified"), QStringLiteral("unverified"),
        QStringLiteral("failed"), QStringLiteral("not_applicable"),
        QStringLiteral("unknown")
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
        mSnapshot[k] = val;
    }
    record(QStringLiteral("unrated"), QStringLiteral("none"));
    if (!mSnapshot.isEmpty()) show();
}

void AiQualityBar::record(const QString &rating, const QString &reason)
{
    if (mSnapshot.isEmpty() || (!mHost && mDirectory.isEmpty())) return;
    showReasons(false);
    QJsonObject next = mSnapshot;
    next["rating"] = rating;
    next["reason"] = reason;
    next["revision"] = mSnapshot.value("revision").toInt() + 1;
    if (mHost) {
        if (!mHost->available() || mHost->contextGeneration() != mBoundGeneration) {
            if (mHost) mHost->recordContextDrop();
            clearAnswer();
            return;
        }
        mSnapshot = next;
        mStatus->setText(tr("Отправка…"));
        mHost->submit(next);
        return;
    }
    const QByteArray bytes = QJsonDocument(next).toJson(QJsonDocument::Compact);
    QSaveFile file(QDir(mDirectory).filePath(next.value("answer_id").toString() + ".json"));
    if (!QDir().mkpath(mDirectory) || !file.open(QIODevice::WriteOnly) ||
        file.write(bytes) != bytes.size() || !file.commit()) {
        mStatus->setText(tr("Запись не удалась. Повторите оценку."));
        return;
    }
    mSnapshot = next;
    if (rating == QLatin1String("unrated"))
        mStatus->setText(tr("Результат подошёл?"));
    else if (rating == QLatin1String("positive"))
        mStatus->setText(tr("Отмечено как полезное"));
    else
        mStatus->setText(tr("Сохранено — %1").arg(mReasons->itemText(mReasons->findData(reason))));
}
