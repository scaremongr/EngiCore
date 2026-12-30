#pragma once

#include <QFrame>
#include <QJsonObject>
#include <QPointer>
#include "AiCoreUi_global.h"

class QComboBox;
class QLabel;
class QPushButton;

// Only enabled explicitly for an isolated pilot. Never serializes the transcript.
class AICOREUI_EXPORT AiQualitySink : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    virtual bool available() const = 0;
    virtual QString buildId() const = 0;
    virtual quint64 contextGeneration() const { return 1; }
    virtual QJsonObject metadata() const { return {}; }
    virtual void recordContextDrop() {}
    virtual void submit(const QJsonObject &item) = 0;
    static AiQualitySink *current();
    void install();
    void revoke();
signals:
    void completed(QString id, int revision, bool accepted);
    void disabled();
};

class AICOREUI_EXPORT AiQualityBar final : public QFrame
{
public:
    explicit AiQualityBar(QWidget *parent);
    void setPilotDirectory(const QString &path);
    void notifyTurnStarted();
    void beginAnswer(const QString &delivery, const QJsonObject &turnDims = {});
    void clearAnswer();

private:
    void showReasons(bool visible);
    void record(const QString &rating, const QString &reason);
    QString mDirectory;
    QPointer<AiQualitySink> mHost;
    QPointer<AiQualitySink> mTurnStartSink;
    quint64 mTurnStartGeneration = 0;
    quint64 mBoundGeneration = 0;
    bool mHasTurnStartSnapshot = false;
    QJsonObject mSnapshot;
    QLabel *mStatus;
    QPushButton *mGood;
    QPushButton *mBad;
    QComboBox *mReasons;
    QPushButton *mCancel;
};
