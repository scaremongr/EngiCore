#ifndef AITESTFIXTURES_H
#define AITESTFIXTURES_H

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

struct AiTestFileSnapshot {
    bool exists = false;
    qint64 size = -1;
    QByteArray sha256;
};

struct AiOff01DocxCase {
    QString id;
    QString filePath;
    QString category;
    QString expectedKind;
    bool expectMacros = false;
    bool expectSigned = false;
    bool expectExternalLinks = false;
    bool expectUnsupported = false;
};

namespace AiTestFixtures {

QByteArray sha256Bytes(const QByteArray &data);
AiTestFileSnapshot snapshotFile(const QString &path);

bool writeCustomOoxmlPackage(const QString &outPath,
                             const QList<QPair<QString, QByteArray>> &parts,
                             QString *errOut = nullptr);
bool buildOff01DocxMatrix(const QString &dir,
                          QList<AiOff01DocxCase> &validCasesOut,
                          QStringList &brokenPathsOut,
                          QString *errOut = nullptr);

bool isDwgFixturesRequired();
QString findVerifyDwgDir();
QString findDwgFixture(const QString &fileName);
bool copyDwgFixture(const QString &fileName, const QString &destPath, QString *errOut = nullptr);
bool requireDwgCoreExe(QString &exeOut, QString *errOut = nullptr);
bool createSampleDwgWithAttrsAndText(const QString &outPath, QString *errOut = nullptr);

QString findTestFixturesDir();
QString findContractsDir();

bool buildDocxFromBlocks(const QString &outPath,
                         const QString &title,
                         const QJsonArray &blocks,
                         QString *errOut = nullptr);
bool buildR04DocxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString &sameCopyPathOut,
                      QString *errOut = nullptr);
bool buildR05DocxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString *errOut = nullptr);
bool buildR06DocxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString *errOut = nullptr);
bool verifyDocxXmlContains(const QString &docxPath,
                           const QStringList &requiredSubstrings,
                           QString *errOut = nullptr);

bool buildXlsxSheet(const QString &outPath,
                    const QString &sheetName,
                    const QJsonArray &headers,
                    const QJsonArray &rows,
                    QString *errOut = nullptr);
bool writeMinimalXlsx(const QString &outPath,
                      const QString &sheetName,
                      const QString &sheetDataInnerXml,
                      QString *errOut = nullptr);
bool buildR07XlsxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString &sameCopyPathOut,
                      QString *errOut = nullptr);
bool buildR08XlsxPairs(const QString &dir,
                       QString &oldNoCacheOut,
                       QString &newNoCacheOut,
                       QString &oldCachedOut,
                       QString &newCachedOut,
                       QString *errOut = nullptr);
bool buildR09XlsxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString *errOut = nullptr);
bool verifyXlsxSheetXml(const QString &xlsxPath,
                        const QStringList &requiredSubstrings,
                        QString *errOut = nullptr);

bool readJsonObjectFile(const QString &path, QJsonObject &out, QString *errOut = nullptr);
bool validateToolEnvelope(const QJsonObject &resp, bool expectOk, QString *errOut = nullptr);
bool validateDwgInspectJsonContract(const QJsonObject &obj, QString *errOut = nullptr);
bool validateVerifySummaryJson(const QJsonObject &obj, QString *errOut = nullptr);

} // namespace AiTestFixtures

#endif // AITESTFIXTURES_H
