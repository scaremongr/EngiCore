#pragma once

#include <QFrame>
#include <QJsonObject>

class QComboBox;
class QLabel;
class QPushButton;

// Only enabled explicitly for an isolated pilot. Never serializes the transcript.
class AiQualityBar final : public QFrame
{
public:
    explicit AiQualityBar(QWidget *parent);
    void setPilotDirectory(const QString &path);
    void beginAnswer(const QString &delivery);
    void clearAnswer();

private:
    void showReasons(bool visible);
    void record(const QString &rating, const QString &reason);
    QString mDirectory;
    QJsonObject mSnapshot;
    QLabel *mStatus;
    QPushButton *mGood;
    QPushButton *mBad;
    QComboBox *mReasons;
    QPushButton *mCancel;
};
