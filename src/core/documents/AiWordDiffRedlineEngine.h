#ifndef AIWORDDIFFREDLINEENGINE_H
#define AIWORDDIFFREDLINEENGINE_H

#include "AiCore_global.h"
#include "AiOoxmlPackage.h"
#include "AiWordDocumentModel.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiWordDiffItem
{
    QString kind; // "paragraph_modified", "paragraph_inserted", "paragraph_deleted", "block_moved",
                  // "table_cell_modified", "table_row_inserted", "table_row_deleted", "formatting_changed", "incomparable"
    QString partPath;
    QString oldBlockPath;
    QString newBlockPath;
    int oldIndex = -1;
    int newIndex = -1;
    QString oldText;
    QString newText;
    QString detail;
    bool incomparable = false;
    QString incomparableReason;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordDiffReport
{
    bool ok = false;
    bool identical = false;
    bool redlineSupported = true;
    QString oldRevisionSha256;
    QString newRevisionSha256;
    QList<AiWordDiffItem> changes;
    QList<AiWordDiffItem> incomparableItems;
    QStringList warnings;
    QString error;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordRedlineRequest
{
    QString oldDocxPath;
    QString newDocxPath;
    QString outputRedlinePath;
    QString author = QStringLiteral("AiCore");
    QString dateIso;
    bool allowDropSignatures = false;
    bool overwriteDest = false;
    bool rejectIfSourceHasUnresolvedRevisions = true;
};

struct AICORE_EXPORT AiWordRedlineResult
{
    bool ok = false;
    QString outputPath;
    AiWordDiffReport diffReport;
    QStringList createdRevisionIds;
    int totalInsertions = 0;
    int totalDeletions = 0;
    AiOoxmlDraftCommitReport commitReport;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiWordDiffRedlineEngine
{
public:
    static bool compareDocuments(const QString &oldDocxPath,
                                 const QString &newDocxPath,
                                 AiWordDiffReport &reportOut,
                                 QString *errOut = nullptr);

    static bool generateRedlineDocx(const AiWordRedlineRequest &req,
                                    AiWordRedlineResult &resOut);
};

#endif // AIWORDDIFFREDLINEENGINE_H
