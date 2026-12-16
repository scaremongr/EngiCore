#ifndef AIWORDREVIEWENGINE_H
#define AIWORDREVIEWENGINE_H

#include "AiCore_global.h"
#include "AiOoxmlPackage.h"
#include "AiWordDocumentModel.h"

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiWordRevisionItem
{
    QString id;
    QString kind;               // "ins", "del", "moveFrom", "moveTo", "rPrChange", "pPrChange", ...
    bool supported = false;     // true only for content-level w:ins / w:del
    QString preservationPolicy; // "actionable" | "preserved_unchanged"
    QString author;
    QString date;
    QString text;
    QString partPath;
    bool inTable = false;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordCommentThreadItem
{
    QString id;
    QString paraId;
    QString parentId;
    QString parentParaId;
    QString author;
    QString initials;
    QString date;
    QString text;
    bool resolved = false;
    QString anchorPartPath;
    QString anchoredText;
    QStringList replyIds;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordReviewInventory
{
    bool ok = false;
    QString revisionSha256;
    QList<AiWordRevisionItem> revisions;
    QList<AiWordCommentThreadItem> comments;
    int supportedRevisionsCount = 0;
    int unsupportedRevisionsCount = 0;
    QStringList limitations;
    QString error;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordReviewOp
{
    enum class Kind {
        AcceptRevision = 0,
        RejectRevision,
        AddTrackedReplacement,
        AddComment,
        ReplyComment,
        SetThreadResolved,
        DeleteComment
    };

    Kind kind = Kind::AcceptRevision;
    QString opId;
    QString revisionId;
    QString partPath;
    AiWordLocator targetLocator;
    QString targetSubstring;
    QString replacementText;
    QString commentId;
    QString author;
    QString initials;
    QString dateIso;
    QString commentText;
    bool resolved = true;
    bool deleteThread = false;
    bool allowAlreadyResolved = true;
};

struct AICORE_EXPORT AiWordReviewRequest
{
    QString sourcePath;
    QString outputPath;
    QString expectedRevisionSha256;
    bool allowDropSignatures = false;
    bool overwriteDest = false;
    QList<AiWordReviewOp> ops;
};

struct AICORE_EXPORT AiWordReviewResult
{
    bool ok = false;
    QString outputPath;
    QString sourceRevisionSha256;
    int revisionsAccepted = 0;
    int revisionsRejected = 0;
    int revisionsAlreadyResolved = 0;
    int revisionsAdded = 0;
    int unsupportedRevisionsPreserved = 0;
    int commentsAdded = 0;
    int repliesAdded = 0;
    int threadsUpdated = 0;
    int commentsDeleted = 0;
    QStringList createdRevisionIds;
    QStringList createdCommentIds;
    QStringList warnings;
    AiOoxmlDraftCommitReport commitReport;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiWordReviewEngine
{
public:
    static bool inspectReviewItems(const QString &docxPath,
                                   AiWordReviewInventory &out,
                                   QString *errOut = nullptr);

    static bool inspectReviewPackage(const AiOoxmlPackage &pkg,
                                     AiWordReviewInventory &out,
                                     QString *errOut = nullptr);

    static bool applyReviewOps(const AiWordReviewRequest &req,
                               AiWordReviewResult &resOut);
};

#endif // AIWORDREVIEWENGINE_H
