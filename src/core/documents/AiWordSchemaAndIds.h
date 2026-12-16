#ifndef AIWORDSCHEMAANDIDS_H
#define AIWORDSCHEMAANDIDS_H

#include "AiCore_global.h"
#include "AiOoxmlPackage.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>

class QDomDocument;

struct AICORE_EXPORT AiWordStampFields
{
    QString code;
    QString projectName;
    bool includeGostFrame = true;
    QStringList usedAliases;

    static bool resolveFromArgs(const QJsonObject &args,
                                AiWordStampFields &out,
                                QString *errOut = nullptr);
};

class AICORE_EXPORT AiWordBlockSchemaValidator
{
public:
    static bool validateTableCell(const QJsonValue &cellVal,
                                  int rowIdx,
                                  int colIdx,
                                  QString *errOut = nullptr);
    static bool validateBlock(const QJsonObject &block,
                              int blockIndex,
                              QString *errOut = nullptr);
    static bool validateBlocksArray(const QJsonArray &blocks,
                                    QString *errOut = nullptr);
    static bool validatePagesOrBlocks(const QJsonObject &args,
                                      QString *errOut = nullptr);
};

class AICORE_EXPORT AiOoxmlIdAllocator
{
public:
    enum class Scope {
        Drawing = 0,
        Comment,
        Revision,
        Bookmark
    };

    struct Collision {
        Scope scope = Scope::Drawing;
        qint64 id = 0;
        QStringList locations;
    };

    static QString scopeToString(Scope scope);

    void clear();
    void scanDom(const QDomDocument &dom, const QString &partLabel);
    void scanXmlBytes(const QByteArray &xmlBytes, const QString &partLabel);
    void scanPackage(const AiOoxmlPackage &pkg);
    void scanWorkDir(const QString &workDir);

    QList<Collision> collisions() const { return m_collisions; }
    bool hasCollisions() const { return !m_collisions.isEmpty(); }
    qint64 maxId(Scope scope) const;

    qint64 nextDrawingId();
    qint64 nextCommentId();
    qint64 nextRevisionId();
    qint64 nextBookmarkId();

private:
    void recordId(Scope scope, qint64 id, const QString &location, bool checkCollision);

    qint64 m_maxDrawing = 0;
    qint64 m_maxComment = 0;
    qint64 m_maxRevision = 0;
    qint64 m_maxBookmark = 0;

    QHash<qint64, QStringList> m_drawingLocations;
    QHash<qint64, QStringList> m_commentDefLocations;
    QHash<QString, QStringList> m_commentRangeStartByPartAndId;
    QHash<qint64, QStringList> m_revisionLocations;
    QHash<QString, QStringList> m_bookmarkByPartAndId;

    QSet<qint64> m_usedDrawingIds;
    QSet<qint64> m_usedCommentIds;
    QSet<qint64> m_usedRevisionIds;
    QSet<qint64> m_usedBookmarkIds;
    QList<Collision> m_collisions;
};

#endif // AIWORDSCHEMAANDIDS_H
