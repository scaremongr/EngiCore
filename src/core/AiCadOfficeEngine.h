#ifndef AICADOFFICEENGINE_H
#define AICADOFFICEENGINE_H

#include "AiCore_global.h"

#include <QDate>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QString>
#include <QStringList>
#include <functional>

struct AiNextVersionInfo {
    QString versionInt;
    QString versionExt;
};

struct AICORE_EXPORT AiMechanical3dAdapterInfo {
    bool available = false;
    QString backendKind = QStringLiteral("none"); // "freecad_cli" | "occt_cli" | "custom_cli" | "none"
    QString executablePath;
    QString source = QStringLiteral("none");      // "override" | "env" | "path" | "standard_install" | "none"
    QStringList searchedLocations;
    QString diagnostic;

    QJsonObject toJson() const;
};

/// Native C++/Qt engine for end-to-end engineering automation:
/// 1. Reading document contents directly from VProject plots or local files
///    (Word .docx, Excel .xlsx, PDF via QtPdf, plain text, DWG).
/// 2. Editing existing Word (.docx) and Excel (.xlsx) documents while preserving
///    all formatting/stamps/formulas, saving locally for preview, and optionally
///    uploading as a new version or new project document.
/// 3. Creating new DWG drawings headlessly via AutoCAD Core Console (accoreconsole.exe)
///    and extracting blocks/attributes/layers/texts via built-in AutoLISP.
/// 4. Generating formatted GOST 21.110 / GOST R 21.101 Word (.docx) and Excel (.xlsx)
///    specifications, multi-page engineering documents, and Office->PDF conversions.
class AICORE_EXPORT AiCadOfficeEngine
{
public:
    static QString findAcCoreConsole(const QString &overridePath = QString());

    static QJsonObject readDocumentContent(const QJsonObject &args);
    static QJsonObject inspectDocumentImages(const QJsonObject &args);
    static QJsonObject editWordDocument(const QJsonObject &args);
    static QJsonObject editExcelDocument(const QJsonObject &args);
    static QJsonObject convertToPdf(const QJsonObject &args);

    static QJsonObject createDwgDrawing(const QJsonObject &args);
    static QJsonObject extractDwgSpecData(const QJsonObject &args);
    static QJsonObject buildGostDocx(const QJsonObject &args);
    static QJsonObject buildGostXlsx(const QJsonObject &args);
    static QJsonObject parseExpertiseRemarks(const QJsonObject &args);
    static QJsonObject buildExpertiseResponseDocx(const QJsonObject &args);
    static QJsonObject inspectPdfBooklet(const QJsonObject &args);
    static QJsonObject mergePdfFiles(const QJsonObject &args);

    static AiMechanical3dAdapterInfo detectMechanical3dCliAdapter(const QString &overridePath = QString(),
                                                                  bool skipSystemDiscovery = false);
    static QJsonObject inspectOrConvertStepIges(const QJsonObject &args);
    static QJsonObject buildCad3d(const QJsonObject &args);

    static QString defaultTempDir();
    static QJsonObject uploadAndApplyMetadata(const QString &filePath, const QJsonObject &args);

    // Project document tree validation & native VProject versioning helpers
    static bool isExtensionCompatibleWithFileMasks(const QString &extLower,
                                                   const QString &fileMasksQt,
                                                   const QString &defaultExt = QString());
    static bool isTreeBranchAllowedForProject(int rootTreeNameId,
                                              int projectTreeNameId,
                                              int actualUserGroupId,
                                              const QList<int> &projectUserGroups,
                                              bool anyHidden,
                                              bool canExists,
                                              int actualRights,
                                              int loadNA,
                                              int actualFileTypeId,
                                              QString *reasonOut = nullptr);
    static bool isLeafInProjectTree(int projectId, int typeId, int *leafRootTreeNameIdOut = nullptr);
    static bool validateTreeLeafForProject(int projectId,
                                           int typeId,
                                           QString *treePathOut = nullptr,
                                           QString *errorOut = nullptr);
    static bool resolveTreeLeafByNameForProject(int projectId,
                                                const QString &leafHint,
                                                const QString &extLower,
                                                int *typeIdOut,
                                                QString *treePathOut = nullptr,
                                                QString *errorOut = nullptr);
    static QString resolveTreeLeafPath(int typeId);
    static AiNextVersionInfo computeNextDocumentVersion(const QString &latestVersionInt,
                                                        const QString &latestVersionExt,
                                                        bool latestWasSent,
                                                        bool isXrefGroup,
                                                        int minExtVerLen = 0,
                                                        const QDate &today = QDate::currentDate());
    static QJsonObject createDocumentNewVersion(int plotId,
                                                const QString &filePath,
                                                const QString &versionIntOverride = QString(),
                                                const QString &versionExtOverride = QString(),
                                                const QString &comment = QString(),
                                                int reason = 0);

    // Shared OOXML / Office COM helpers used across AiCadOfficeEngine and AiWordProEngine
    static bool writeStoreZip(const QString &zipPath, const QList<QPair<QString, QByteArray>> &entries);
    static bool extractZipToDir(const QString &zipPath, const QString &destDir, QString *errOut = nullptr);
    static bool packDirToStoreZip(const QString &srcDir, const QString &zipPath);
    static QString xmlEscape(const QString &s);
    static bool convertOfficeToFile(const QString &srcPath, const QString &dstPath, bool isExcel,
                                    int targetFormat, bool updateFields, QString *errOut = nullptr);

private:
    static QJsonObject makeOk(const QJsonValue &result);
    static QJsonObject makeError(const QString &message);
};

#endif // AICADOFFICEENGINE_H
