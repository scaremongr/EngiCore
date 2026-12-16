#ifndef AIWORDEDITENGINE_H
#define AIWORDEDITENGINE_H

#include "AiCore_global.h"
#include "AiOoxmlPackage.h"
#include "AiWordDocumentModel.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>

struct AICORE_EXPORT AiWordReplaceOp
{
    QString opId;
    QString findText;
    QString replaceText;
    bool useRegex = false;
    bool caseSensitive = true;
    QString scope = QStringLiteral("all");
    AiWordLocator targetLocator;
    int maxReplacements = 0;
    bool requireMatch = true;
};

struct AICORE_EXPORT AiWordBatchReplaceRequest
{
    QString sourcePath;
    QString outputPath;
    QString expectedRevisionSha256;
    bool allowDropSignatures = false;
    bool overwriteDest = false;
    QList<AiWordReplaceOp> ops;
};

struct AICORE_EXPORT AiWordAppliedReplacement
{
    QString opId;
    QString partPath;
    QString blockPath;
    int startOffset = 0;
    int endOffset = 0;
    QString oldText;
    QString newText;
    bool spannedMultipleRuns = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordBatchReplaceResult
{
    bool ok = false;
    QString outputPath;
    QString sourceRevisionSha256;
    int totalReplacements = 0;
    QHash<QString, int> replacementsByOp;
    QList<AiWordAppliedReplacement> applied;
    AiOoxmlDraftCommitReport commitReport;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiWordEditEngine
{
public:
    static bool applyBatchReplacements(const AiWordBatchReplaceRequest &req,
                                       AiWordBatchReplaceResult &resOut);
};

#endif // AIWORDEDITENGINE_H
