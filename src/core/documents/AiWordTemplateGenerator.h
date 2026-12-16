#ifndef AIWORDTEMPLATEGENERATOR_H
#define AIWORDTEMPLATEGENERATOR_H

#include "AiCore_global.h"
#include "AiOoxmlPackage.h"

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiWordComplexObjectCoverage
{
    QString kind;       // "OMML", "Chart", "OLE"
    QString ooxmlPart;  // e.g. "m:oMath", "word/charts/chart*.xml", "word/embeddings/*"
    bool canRead = false;
    bool canPreserveOnTransfer = false;
    bool canEditInPlace = false;
    QString readBehavior;
    QString transferPolicy;
    QString editPolicy;

    QJsonObject toJson() const;
};

struct AICORE_EXPORT AiWordTemplateBlock
{
    enum class Kind {
        Heading = 0,
        Paragraph,
        ListItem,
        TocField,
        Caption,
        CrossRef,
        Hyperlink,
        Image
    };

    Kind kind = Kind::Paragraph;
    int headingLevel = 1; // 1..3
    int listLevel = 0;    // 0..2
    QString text;
    QString bookmarkName;
    QString targetBookmark;
    QString captionLabel; // e.g. "Рисунок" / "Figure"
    QString url;
    QByteArray imageBytes;
    QString imageExt = QStringLiteral("png"); // "png" | "jpg"
};

struct AICORE_EXPORT AiWordTemplateSectionSpec
{
    QString sectionName;
    QString paperSize = QStringLiteral("A4"); // "A4" | "A3"
    bool landscape = false;
    QString headerText;
    QString footerText;
    QList<AiWordTemplateBlock> blocks;
};

struct AICORE_EXPORT AiWordTemplateRequest
{
    QString outputPath;
    bool overwriteDest = false;
    QString title;
    QString stampCode;
    QString projectName;
    bool includeGostFrame = true;
    QStringList requiredFields;
    QHash<QString, QString> fieldValues;
    QList<AiWordTemplateSectionSpec> sections;
};

struct AICORE_EXPORT AiWordTemplateResult
{
    bool ok = false;
    QString outputPath;
    int sectionsCount = 0;
    int numberingLevelsUsed = 0;
    int bookmarksCreated = 0;
    int crossRefsCreated = 0;
    int externalLinksCreated = 0;
    int imagesEmbedded = 0;
    bool fieldsRequireRecalc = false;
    QString fieldRecalcNotice;
    QStringList missingRequiredFields;
    AiOoxmlPackageAudit packageAudit;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiWordTemplateGenerator
{
public:
    static QJsonArray complexObjectCoverageMatrixJson();

    static bool generateFromTemplate(const AiWordTemplateRequest &req,
                                     AiWordTemplateResult &resOut);

    static bool replaceEmbeddedImage(const QString &docxPath,
                                     const QString &outputPath,
                                     const QString &mediaPartPath,
                                     const QByteArray &newImageBytes,
                                     bool overwriteDest,
                                     AiOoxmlDraftCommitReport &reportOut,
                                     QString *errOut = nullptr);
};

#endif // AIWORDTEMPLATEGENERATOR_H
