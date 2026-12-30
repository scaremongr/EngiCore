#include "AiQualityBar.h"

#include <QComboBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSaveFile>
#include <QUuid>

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
    mSnapshot = {};
    hide();
}

void AiQualityBar::beginAnswer(const QString &delivery)
{
    clearAnswer();
    if (mDirectory.isEmpty() || delivery == QLatin1String("waiting")) return;
    mSnapshot = QJsonObject{
        {"schema_version", 1},
        {"answer_id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"revision", 0},
        {"day", QDateTime::currentDateTimeUtc().date().toString(Qt::ISODate)},
        {"build_id", QCoreApplication::instance()->property("aiQualityBuild").toString().isEmpty()
            ? QStringLiteral("unknown") : QCoreApplication::instance()->property("aiQualityBuild").toString()},
        {"delivery", delivery}
    };
    record(QStringLiteral("unrated"), QStringLiteral("none"));
    show();
}

void AiQualityBar::record(const QString &rating, const QString &reason)
{
    if (mSnapshot.isEmpty() || mDirectory.isEmpty()) return;
    showReasons(false);
    QJsonObject next = mSnapshot;
    next["rating"] = rating;
    next["reason"] = reason;
    next["revision"] = mSnapshot.value("revision").toInt() + 1;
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
