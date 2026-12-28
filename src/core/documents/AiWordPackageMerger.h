#ifndef AIWORDPACKAGEMERGER_H
#define AIWORDPACKAGEMERGER_H

#include "AiCore_global.h"
#include "AiOoxmlPackage.h"

#include <QHash>
#include <QJsonObject>
#include <QString>
#include <QStringList>

struct AICORE_EXPORT AiWordMergeRequest
{
    QStringList inputPaths;
    QString outputPath;
    bool overwriteDest = false;
    bool allowDropSignatures = false;
    bool insertSectionBreakBetweenDocs = true;
    QHash<int, bool> pageBreakBefore; ///< by index of the input, true when absent
};

struct AICORE_EXPORT AiWordMergeResult
{
    bool ok = false;
    QString outputPath;
    QString detectedOutputKind; // "docx" | "docm" | "dotx" | "dotm"
    QStringList sourceKinds;
    int remappedMediaCount = 0;
    int remappedStylesCount = 0;
    int remappedNumberingCount = 0;
    int remappedFootnotesCount = 0;
    int remappedCommentsCount = 0;
    int remappedDrawingsCount = 0;
    AiOoxmlPackageAudit packageAudit;
    QStringList warnings;
    QString error;

    QJsonObject toJson() const;
};

class AICORE_EXPORT AiWordPackageMerger
{
public:
    static QString classifyWordPackageKind(const AiOoxmlPackage &pkg);

    static bool mergePackages(const AiWordMergeRequest &req,
                              AiWordMergeResult &resOut);
};

#endif // AIWORDPACKAGEMERGER_H
