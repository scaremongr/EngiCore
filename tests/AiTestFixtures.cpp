#include "AiTestFixtures.h"

#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryDir>

namespace AiTestFixtures {

namespace {

QString xmlEsc(const QString &s)
{
    QString out = s;
    out.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
    out.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
    out.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
    out.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
    out.replace(QLatin1Char('\''), QStringLiteral("&apos;"));
    return out;
}

QStringList candidateSearchRoots()
{
    QStringList roots;
    roots << QDir::currentPath();
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        QDir d(appDir);
        for (int i = 0; i < 6; ++i) {
            const QString p = d.absolutePath();
            if (!roots.contains(p)) roots << p;
            if (!d.cdUp()) break;
        }
    }
    return roots;
}

bool extractXmlFromZip(const QString &zipPath,
                       const QString &innerRelPath,
                       QByteArray &xmlBytesOut,
                       QString *errOut)
{
    QTemporaryDir unzipDir;
    if (!unzipDir.isValid()) {
        if (errOut) *errOut = QStringLiteral("Failed to create temporary directory for ZIP verification.");
        return false;
    }
    QString err;
    if (!AiCadOfficeEngine::extractZipToDir(zipPath, unzipDir.path(), &err)) {
        if (errOut) *errOut = QStringLiteral("Failed to unpack OOXML '%1': %2").arg(zipPath, err);
        return false;
    }
    const QString target = QDir(unzipDir.path()).filePath(innerRelPath);
    QFile f(target);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Missing expected OOXML entry '%1' in '%2'.").arg(innerRelPath, zipPath);
        return false;
    }
    xmlBytesOut = f.readAll();
    QDomDocument dom;
    QString parseErr;
    int errLine = 0;
    int errCol = 0;
    if (!dom.setContent(xmlBytesOut, &parseErr, &errLine, &errCol)) {
        if (errOut) {
            *errOut = QStringLiteral("Invalid XML in '%1' (%2) at %3:%4: %5")
                          .arg(innerRelPath, zipPath).arg(errLine).arg(errCol).arg(parseErr);
        }
        return false;
    }
    return true;
}

} // namespace

QByteArray sha256Bytes(const QByteArray &data)
{
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex();
}

AiTestFileSnapshot snapshotFile(const QString &path)
{
    AiTestFileSnapshot s;
    const QFileInfo fi(path);
    if (!fi.exists() || !fi.isFile()) return s;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return s;
    s.exists = true;
    s.size = fi.size();
    s.sha256 = sha256Bytes(f.readAll());
    return s;
}

bool isDwgFixturesRequired()
{
    return qEnvironmentVariableIntValue("AICORE_REQUIRE_DWG_FIXTURES") == 1;
}

QString findVerifyDwgDir()
{
    const QString envDir = qEnvironmentVariable("AICORE_VERIFY_DWG_DIR").trimmed();
    if (!envDir.isEmpty() && QFileInfo(envDir).isDir()) {
        return QDir::cleanPath(QFileInfo(envDir).absoluteFilePath());
    }
    for (const QString &base : candidateSearchRoots()) {
        const QString cand = QDir(base).filePath(QStringLiteral("artifacts/verify/dwg"));
        if (QFileInfo(cand).isDir()) {
            return QDir::cleanPath(QFileInfo(cand).absoluteFilePath());
        }
    }
    return {};
}

QString findDwgFixture(const QString &fileName)
{
    const QString dwgDir = findVerifyDwgDir();
    if (!dwgDir.isEmpty()) {
        const QString cand = QDir(dwgDir).filePath(fileName);
        if (QFileInfo::exists(cand) && QFileInfo(cand).isFile()) {
            return cand;
        }
    }
    return {};
}

bool copyDwgFixture(const QString &fileName, const QString &destPath, QString *errOut)
{
    const QString src = findDwgFixture(fileName);
    if (src.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral(
                "Missing DWG fixture '%1'. Generate fixtures with `AiDwgCore.exe --self-test --out-dir <dir>` "
                "or set AICORE_VERIFY_DWG_DIR (expected under artifacts/verify/dwg).")
                .arg(fileName);
        }
        return false;
    }
    QDir().mkpath(QFileInfo(destPath).absolutePath());
    QFile::remove(destPath);
    if (!QFile::copy(src, destPath)) {
        if (errOut) {
            *errOut = QStringLiteral("Failed to copy DWG fixture '%1' -> '%2'.").arg(src, destPath);
        }
        return false;
    }
    return true;
}

bool requireDwgCoreExe(QString &exeOut, QString *errOut)
{
    exeOut = AiDwgEngine::findDwgCoreExe();
    if (exeOut.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("AiDwgCore.exe not found; build dwg_core or set AICORE_DWG_CORE.");
        }
        return false;
    }
    return true;
}

bool createSampleDwgWithAttrsAndText(const QString &outPath, QString *errOut)
{
    QString exe;
    if (!requireDwgCoreExe(exe, errOut)) return false;
    const QJsonObject res = AiDwgEngine::runDwgBatch(QJsonArray{
        QJsonObject{
            {QStringLiteral("op"), QStringLiteral("create_sample")},
            {QStringLiteral("output_path"), QDir::toNativeSeparators(outPath)}
        }
    });
    if (!res.value(QStringLiteral("ok")).toBool()) {
        if (errOut) *errOut = QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact));
        return false;
    }
    const QJsonArray steps = res.value(QStringLiteral("result")).toObject().value(QStringLiteral("results")).toArray();
    const bool ok = !steps.isEmpty() && steps.first().toObject().value(QStringLiteral("ok")).toBool() && QFileInfo::exists(outPath);
    if (!ok && errOut) {
        *errOut = QStringLiteral("create_sample did not create '%1': %2")
                      .arg(outPath, QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact)));
    }
    return ok;
}

QString findTestFixturesDir()
{
    const QString envDir = qEnvironmentVariable("AICORE_TEST_FIXTURES_DIR").trimmed();
    if (!envDir.isEmpty() && QFileInfo(envDir).isDir()) {
        return QDir::cleanPath(QFileInfo(envDir).absoluteFilePath());
    }
    for (const QString &base : candidateSearchRoots()) {
        const QString cand = QDir(base).filePath(QStringLiteral("tests/fixtures"));
        if (QFileInfo(cand).isDir()) {
            return QDir::cleanPath(QFileInfo(cand).absoluteFilePath());
        }
    }
    return {};
}

QString findContractsDir()
{
    const QString envDir = qEnvironmentVariable("AICORE_CONTRACTS_DIR").trimmed();
    if (!envDir.isEmpty() && QFileInfo(envDir).isDir()) {
        return QDir::cleanPath(QFileInfo(envDir).absoluteFilePath());
    }
    for (const QString &base : candidateSearchRoots()) {
        const QString cand = QDir(base).filePath(QStringLiteral("contracts"));
        if (QFileInfo(cand).isDir()) {
            return QDir::cleanPath(QFileInfo(cand).absoluteFilePath());
        }
    }
    return {};
}

bool buildDocxFromBlocks(const QString &outPath,
                         const QString &title,
                         const QJsonArray &blocks,
                         QString *errOut)
{
    QDir().mkpath(QFileInfo(outPath).absolutePath());
    AiAgentService svc;
    const QJsonObject res = svc.executeTool(QStringLiteral("build_gost_docx"), QJsonObject{
        {QStringLiteral("output_path"), outPath},
        {QStringLiteral("title"), title},
        {QStringLiteral("with_frame"), false},
        {QStringLiteral("blocks"), blocks}
    });
    if (!res.value(QStringLiteral("ok")).toBool() || !QFileInfo::exists(outPath)) {
        if (errOut) {
            *errOut = QStringLiteral("build_gost_docx failed for '%1': %2")
                          .arg(outPath, QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact)));
        }
        return false;
    }
    return true;
}

bool buildR04DocxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString &sameCopyPathOut,
                      QString *errOut)
{
    oldPathOut = QDir(dir).filePath(QStringLiteral("r04_old.docx"));
    newPathOut = QDir(dir).filePath(QStringLiteral("r04_new.docx"));
    sameCopyPathOut = QDir(dir).filePath(QStringLiteral("r04_old_copy.docx"));

    if (!buildDocxFromBlocks(oldPathOut, QStringLiteral("Spec"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Size 15")}}
        }, errOut)) {
        return false;
    }
    if (!buildDocxFromBlocks(newPathOut, QStringLiteral("Spec"), QJsonArray{
            QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Size 25")}}
        }, errOut)) {
        return false;
    }
    QFile::remove(sameCopyPathOut);
    if (!QFile::copy(oldPathOut, sameCopyPathOut)) {
        if (errOut) *errOut = QStringLiteral("Failed to copy '%1' to '%2'.").arg(oldPathOut, sameCopyPathOut);
        return false;
    }
    return true;
}

bool buildR05DocxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString *errOut)
{
    oldPathOut = QDir(dir).filePath(QStringLiteral("r05_old.docx"));
    newPathOut = QDir(dir).filePath(QStringLiteral("r05_new.docx"));

    const QString filler(1000, QLatin1Char('Q'));
    QJsonArray commonPrefix;
    for (int i = 0; i < 60; ++i) {
        commonPrefix.append(QJsonObject{
            {QStringLiteral("type"), QStringLiteral("paragraph")},
            {QStringLiteral("text"), filler}
        });
    }

    QJsonArray oldBlocks = commonPrefix;
    oldBlocks.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Size 15")}});
    QJsonArray newBlocks = commonPrefix;
    newBlocks.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Size 25")}});

    return buildDocxFromBlocks(oldPathOut, QStringLiteral("Spec"), oldBlocks, errOut) &&
           buildDocxFromBlocks(newPathOut, QStringLiteral("Spec"), newBlocks, errOut);
}

bool buildR06DocxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString *errOut)
{
    oldPathOut = QDir(dir).filePath(QStringLiteral("r06_old.docx"));
    newPathOut = QDir(dir).filePath(QStringLiteral("r06_new.docx"));

    const QJsonObject pA{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("A")}};
    const QJsonObject pB{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("B")}};
    const QJsonObject tbl{
        {QStringLiteral("type"), QStringLiteral("table")},
        {QStringLiteral("headers"), QJsonArray{QStringLiteral("Item"), QStringLiteral("Size")}},
        {QStringLiteral("rows"), QJsonArray{QJsonValue(QJsonArray{QStringLiteral("X"), QStringLiteral("15")})}}
    };

    return buildDocxFromBlocks(oldPathOut, QStringLiteral("Spec"), QJsonArray{pA, tbl, pB}, errOut) &&
           buildDocxFromBlocks(newPathOut, QStringLiteral("Spec"), QJsonArray{pA, pB, tbl}, errOut);
}

bool verifyDocxXmlContains(const QString &docxPath,
                           const QStringList &requiredSubstrings,
                           QString *errOut)
{
    QByteArray xmlBytes;
    if (!extractXmlFromZip(docxPath, QStringLiteral("word/document.xml"), xmlBytes, errOut)) {
        return false;
    }
    const QString xmlText = QString::fromUtf8(xmlBytes);
    for (const QString &sub : requiredSubstrings) {
        if (!xmlText.contains(sub)) {
            if (errOut) {
                *errOut = QStringLiteral("word/document.xml in '%1' does not contain '%2'.").arg(docxPath, sub);
            }
            return false;
        }
    }
    return true;
}

bool buildXlsxSheet(const QString &outPath,
                    const QString &sheetName,
                    const QJsonArray &headers,
                    const QJsonArray &rows,
                    QString *errOut)
{
    QDir().mkpath(QFileInfo(outPath).absolutePath());
    AiAgentService svc;
    const QJsonObject res = svc.executeTool(QStringLiteral("build_excel_pro"), QJsonObject{
        {QStringLiteral("output_path"), outPath},
        {QStringLiteral("sheets"), QJsonArray{
            QJsonObject{
                {QStringLiteral("name"), sheetName},
                {QStringLiteral("headers"), headers},
                {QStringLiteral("rows"), rows}
            }
        }}
    });
    if (!res.value(QStringLiteral("ok")).toBool() || !QFileInfo::exists(outPath)) {
        if (errOut) {
            *errOut = QStringLiteral("build_excel_pro failed for '%1': %2")
                          .arg(outPath, QString::fromUtf8(QJsonDocument(res).toJson(QJsonDocument::Compact)));
        }
        return false;
    }
    return true;
}

bool writeMinimalXlsx(const QString &outPath,
                      const QString &sheetName,
                      const QString &sheetDataInnerXml,
                      QString *errOut)
{
    const QString contentTypes = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
        "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
        "</Types>");

    const QString rootRels = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
        "</Relationships>");

    const QString workbookXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<sheets><sheet name=\"%1\" sheetId=\"1\" r:id=\"rId1\"/></sheets>"
        "</workbook>").arg(xmlEsc(sheetName));

    const QString workbookRels = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
        "</Relationships>");

    const QString sheetXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<sheetData>%1</sheetData>"
        "</worksheet>").arg(sheetDataInnerXml);

    const QList<QPair<QString, QByteArray>> entries = {
        {QStringLiteral("[Content_Types].xml"), contentTypes.toUtf8()},
        {QStringLiteral("_rels/.rels"), rootRels.toUtf8()},
        {QStringLiteral("xl/workbook.xml"), workbookXml.toUtf8()},
        {QStringLiteral("xl/_rels/workbook.xml.rels"), workbookRels.toUtf8()},
        {QStringLiteral("xl/worksheets/sheet1.xml"), sheetXml.toUtf8()}
    };
    if (!AiCadOfficeEngine::writeStoreZip(outPath, entries)) {
        if (errOut) *errOut = QStringLiteral("writeStoreZip failed for '%1'.").arg(outPath);
        return false;
    }
    return true;
}

bool buildR07XlsxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString &sameCopyPathOut,
                      QString *errOut)
{
    oldPathOut = QDir(dir).filePath(QStringLiteral("r07_old.xlsx"));
    newPathOut = QDir(dir).filePath(QStringLiteral("r07_new.xlsx"));
    sameCopyPathOut = QDir(dir).filePath(QStringLiteral("r07_old_copy.xlsx"));

    const QJsonArray headers{QStringLiteral("Qty"), QStringLiteral("Cost"), QStringLiteral("Total")};
    if (!buildXlsxSheet(oldPathOut, QStringLiteral("Scope"), headers, QJsonArray{
            QJsonValue(QJsonArray{2, 10, QStringLiteral("=A2*B2")})
        }, errOut)) {
        return false;
    }
    if (!buildXlsxSheet(newPathOut, QStringLiteral("Scope"), headers, QJsonArray{
            QJsonValue(QJsonArray{2, 12, QStringLiteral("=A2*B2")})
        }, errOut)) {
        return false;
    }
    QFile::remove(sameCopyPathOut);
    if (!QFile::copy(oldPathOut, sameCopyPathOut)) {
        if (errOut) *errOut = QStringLiteral("Failed to copy '%1' to '%2'.").arg(oldPathOut, sameCopyPathOut);
        return false;
    }
    return true;
}

bool buildR08XlsxPairs(const QString &dir,
                       QString &oldNoCacheOut,
                       QString &newNoCacheOut,
                       QString &oldCachedOut,
                       QString &newCachedOut,
                       QString *errOut)
{
    oldNoCacheOut = QDir(dir).filePath(QStringLiteral("r08_nocache_old.xlsx"));
    newNoCacheOut = QDir(dir).filePath(QStringLiteral("r08_nocache_new.xlsx"));
    oldCachedOut = QDir(dir).filePath(QStringLiteral("r08_cached_old.xlsx"));
    newCachedOut = QDir(dir).filePath(QStringLiteral("r08_cached_new.xlsx"));

    const QString headerRow = QStringLiteral(
        "<row r=\"1\">"
        "<c r=\"A1\" t=\"inlineStr\"><is><t>Qty</t></is></c>"
        "<c r=\"B1\" t=\"inlineStr\"><is><t>Cost</t></is></c>"
        "<c r=\"C1\" t=\"inlineStr\"><is><t>Total</t></is></c>"
        "</row>");

    const QString oldNoCacheXml = headerRow + QStringLiteral(
        "<row r=\"2\"><c r=\"A2\"><v>2</v></c><c r=\"B2\"><v>10</v></c><c r=\"C2\"><f>A2*B2</f></c></row>");
    const QString newNoCacheXml = headerRow + QStringLiteral(
        "<row r=\"2\"><c r=\"A2\"><v>2</v></c><c r=\"B2\"><v>10</v></c><c r=\"C2\"><f>A2+B2</f></c></row>");

    const QString oldCachedXml = headerRow + QStringLiteral(
        "<row r=\"2\"><c r=\"A2\"><v>2</v></c><c r=\"B2\"><v>10</v></c><c r=\"C2\"><f>A2*B2</f><v>20</v></c></row>");
    const QString newCachedXml = headerRow + QStringLiteral(
        "<row r=\"2\"><c r=\"A2\"><v>2</v></c><c r=\"B2\"><v>10</v></c><c r=\"C2\"><f>A2+B2</f><v>20</v></c></row>");

    return writeMinimalXlsx(oldNoCacheOut, QStringLiteral("Scope"), oldNoCacheXml, errOut) &&
           writeMinimalXlsx(newNoCacheOut, QStringLiteral("Scope"), newNoCacheXml, errOut) &&
           writeMinimalXlsx(oldCachedOut, QStringLiteral("Scope"), oldCachedXml, errOut) &&
           writeMinimalXlsx(newCachedOut, QStringLiteral("Scope"), newCachedXml, errOut);
}

bool buildR09XlsxPair(const QString &dir,
                      QString &oldPathOut,
                      QString &newPathOut,
                      QString *errOut)
{
    oldPathOut = QDir(dir).filePath(QStringLiteral("r09_old.xlsx"));
    newPathOut = QDir(dir).filePath(QStringLiteral("r09_new.xlsx"));

    const QString headerRow = QStringLiteral(
        "<row r=\"1\">"
        "<c r=\"A1\" t=\"inlineStr\"><is><t>Qty</t></is></c>"
        "<c r=\"B1\" t=\"inlineStr\"><is><t>Cost</t></is></c>"
        "<c r=\"C1\" t=\"inlineStr\"><is><t>Total</t></is></c>"
        "</row>");

    const QString oldXml = headerRow + QStringLiteral(
        "<row r=\"2\"><c r=\"A2\"><v>2</v></c><c r=\"B2\"><v>10</v></c><c r=\"C2\"><v>15</v></c></row>"
        "<row r=\"5\"><c r=\"C5\"><v>7</v></c></row>");
    const QString newXml = headerRow + QStringLiteral(
        "<row r=\"2\"><c r=\"A2\"><v>2</v></c><c r=\"B2\"><v>10</v></c><c r=\"E2\"><v>15</v></c></row>"
        "<row r=\"5\"><c r=\"E5\"><v>7</v></c></row>");

    return writeMinimalXlsx(oldPathOut, QStringLiteral("Scope"), oldXml, errOut) &&
           writeMinimalXlsx(newPathOut, QStringLiteral("Scope"), newXml, errOut);
}

bool verifyXlsxSheetXml(const QString &xlsxPath,
                        const QStringList &requiredSubstrings,
                        QString *errOut)
{
    QByteArray xmlBytes;
    if (!extractXmlFromZip(xlsxPath, QStringLiteral("xl/worksheets/sheet1.xml"), xmlBytes, errOut)) {
        return false;
    }
    const QString xmlText = QString::fromUtf8(xmlBytes);
    for (const QString &sub : requiredSubstrings) {
        if (!xmlText.contains(sub)) {
            if (errOut) {
                *errOut = QStringLiteral("xl/worksheets/sheet1.xml in '%1' does not contain '%2'.").arg(xlsxPath, sub);
            }
            return false;
        }
    }
    return true;
}

bool readJsonObjectFile(const QString &path, QJsonObject &out, QString *errOut)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Cannot open JSON file '%1'.").arg(path);
        return false;
    }
    QJsonParseError perr{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) *errOut = QStringLiteral("Invalid JSON object in '%1': %2").arg(path, perr.errorString());
        return false;
    }
    out = doc.object();
    return true;
}

bool validateToolEnvelope(const QJsonObject &resp, bool expectOk, QString *errOut)
{
    if (!resp.contains(QStringLiteral("ok")) || !resp.value(QStringLiteral("ok")).isBool()) {
        if (errOut) *errOut = QStringLiteral("Missing boolean 'ok' field in tool response.");
        return false;
    }
    const bool ok = resp.value(QStringLiteral("ok")).toBool();
    if (ok != expectOk) {
        if (errOut) {
            *errOut = QStringLiteral("Expected ok=%1, got ok=%2 (%3)")
                          .arg(expectOk ? QStringLiteral("true") : QStringLiteral("false"),
                               ok ? QStringLiteral("true") : QStringLiteral("false"),
                               QString::fromUtf8(QJsonDocument(resp).toJson(QJsonDocument::Compact)));
        }
        return false;
    }
    if (ok && !resp.value(QStringLiteral("result")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Missing 'result' object in ok=true response.");
        return false;
    }
    if (!ok && resp.value(QStringLiteral("error")).toString().trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Missing non-empty 'error' string in ok=false response.");
        return false;
    }
    return true;
}

bool validateDwgInspectJsonContract(const QJsonObject &obj, QString *errOut)
{
    if (obj.contains(QStringLiteral("schema_version"))) {
        const QJsonValue sv = obj.value(QStringLiteral("schema_version"));
        if (!sv.isDouble() || sv.toInt(-1) != 1) {
            if (errOut) *errOut = QStringLiteral("Unsupported DWG inspect schema_version: %1").arg(sv.toVariant().toString());
            return false;
        }
    }
    if (obj.contains(QStringLiteral("contract_version"))) {
        const QJsonValue cv = obj.value(QStringLiteral("contract_version"));
        if (!cv.isDouble() || cv.toInt(-1) != 1) {
            if (errOut) *errOut = QStringLiteral("Unsupported DWG inspect contract_version: %1").arg(cv.toVariant().toString());
            return false;
        }
    }

    const bool hasBlocks = obj.contains(QStringLiteral("blocks"));
    const bool hasSummary = obj.contains(QStringLiteral("blocks_summary"));
    if (!hasBlocks && !hasSummary) {
        if (errOut) *errOut = QStringLiteral("Missing block list field ('blocks' or 'blocks_summary') in DWG inspect JSON.");
        return false;
    }
    if (hasBlocks && !obj.value(QStringLiteral("blocks")).isArray()) {
        if (errOut) *errOut = QStringLiteral("Field 'blocks' must be an array.");
        return false;
    }
    if (hasSummary && !obj.value(QStringLiteral("blocks_summary")).isArray()) {
        if (errOut) *errOut = QStringLiteral("Field 'blocks_summary' must be an array.");
        return false;
    }

    const bool hasB01Envelope =
        obj.contains(QStringLiteral("block_inserts")) ||
        obj.contains(QStringLiteral("pagination")) ||
        obj.contains(QStringLiteral("completeness"));
    if (hasB01Envelope) {
        const QJsonValue sv = obj.value(QStringLiteral("schema_version"));
        const QJsonValue cv = obj.value(QStringLiteral("contract_version"));
        if (!sv.isDouble() || sv.toInt(-1) != 1 || !cv.isDouble() || cv.toInt(-1) != 1) {
            if (errOut) *errOut = QStringLiteral("B01 DWG inspect envelope requires schema_version=1 and contract_version=1.");
            return false;
        }
        const QJsonObject src = obj.value(QStringLiteral("source")).toObject();
        if (src.isEmpty() || !src.contains(QStringLiteral("file_path")) ||
            src.value(QStringLiteral("file_name")).toString().trimmed().isEmpty() ||
            src.value(QStringLiteral("sha256")).toString().trimmed().isEmpty()) {
            if (errOut) *errOut = QStringLiteral("Missing or incomplete 'source' metadata in B01 DWG inspect JSON.");
            return false;
        }
        if (!hasBlocks) {
            if (errOut) *errOut = QStringLiteral("B01 DWG inspect JSON requires 'blocks' array.");
            return false;
        }
        for (const QJsonValue &bv : obj.value(QStringLiteral("blocks")).toArray()) {
            if (!bv.isObject()) {
                if (errOut) *errOut = QStringLiteral("Element in 'blocks' must be an object.");
                return false;
            }
            const QJsonObject bo = bv.toObject();
            const QString sp = bo.value(QStringLiteral("space")).toString();
            if (bo.value(QStringLiteral("name")).toString().trimmed().isEmpty() ||
                bo.value(QStringLiteral("block_name")).toString().trimmed().isEmpty() ||
                !bo.contains(QStringLiteral("layer")) || !bo.contains(QStringLiteral("layout")) ||
                (sp != QLatin1String("ModelSpace") && sp != QLatin1String("PaperSpace")) ||
                !bo.contains(QStringLiteral("is_paper_space")) || !bo.contains(QStringLiteral("is_xref")) ||
                bo.value(QStringLiteral("count")).toInt(0) < 1 || !bo.value(QStringLiteral("insert_handles")).isArray()) {
                if (errOut) *errOut = QStringLiteral("Malformed group entry in B01 'blocks' array.");
                return false;
            }
        }
        if (!obj.value(QStringLiteral("block_inserts")).isArray()) {
            if (errOut) *errOut = QStringLiteral("B01 DWG inspect JSON requires 'block_inserts' array.");
            return false;
        }
        for (const QJsonValue &iv : obj.value(QStringLiteral("block_inserts")).toArray()) {
            if (!iv.isObject()) {
                if (errOut) *errOut = QStringLiteral("Element in 'block_inserts' must be an object.");
                return false;
            }
            const QJsonObject io = iv.toObject();
            const QString sp = io.value(QStringLiteral("space")).toString();
            const QString sk = io.value(QStringLiteral("source_kind")).toString();
            if (io.value(QStringLiteral("insert_id")).toString().trimmed().isEmpty() ||
                io.value(QStringLiteral("handle")).toString().trimmed().isEmpty() ||
                io.value(QStringLiteral("name")).toString().trimmed().isEmpty() ||
                io.value(QStringLiteral("block_name")).toString().trimmed().isEmpty() ||
                !io.contains(QStringLiteral("layer")) || !io.contains(QStringLiteral("layout")) ||
                (sp != QLatin1String("ModelSpace") && sp != QLatin1String("PaperSpace")) ||
                !io.contains(QStringLiteral("is_paper_space")) ||
                !io.value(QStringLiteral("attributes")).isObject() ||
                (sk != QLatin1String("host") && sk != QLatin1String("xref")) ||
                !io.contains(QStringLiteral("source_file"))) {
                if (errOut) *errOut = QStringLiteral("Malformed insert entry in B01 'block_inserts' array.");
                return false;
            }
        }
        if (!obj.value(QStringLiteral("pagination")).isObject()) {
            if (errOut) *errOut = QStringLiteral("B01 DWG inspect JSON requires 'pagination' object.");
            return false;
        }
        const QJsonObject pag = obj.value(QStringLiteral("pagination")).toObject();
        for (const char *key : {"offset", "page_size", "total_inserts", "returned_inserts", "has_more", "next_offset"}) {
            if (!pag.contains(QLatin1String(key))) {
                if (errOut) *errOut = QStringLiteral("Missing 'pagination.%1' in B01 DWG inspect JSON.").arg(QLatin1String(key));
                return false;
            }
        }
        if (!obj.value(QStringLiteral("completeness")).isObject()) {
            if (errOut) *errOut = QStringLiteral("B01 DWG inspect JSON requires 'completeness' object.");
            return false;
        }
        const QJsonObject comp = obj.value(QStringLiteral("completeness")).toObject();
        for (const char *key : {"complete", "blocks_complete", "inserts_complete", "xrefs_resolved", "scan_limit_hit"}) {
            if (!comp.contains(QLatin1String(key)) || !comp.value(QLatin1String(key)).isBool()) {
                if (errOut) *errOut = QStringLiteral("Missing boolean 'completeness.%1' in B01 DWG inspect JSON.").arg(QLatin1String(key));
                return false;
            }
        }
        if (!comp.value(QStringLiteral("unresolved_xrefs")).isArray() || !comp.value(QStringLiteral("reasons")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Missing 'unresolved_xrefs' or 'reasons' arrays in 'completeness'.");
            return false;
        }
        const bool complete = comp.value(QStringLiteral("complete")).toBool(false);
        const bool hasMore = pag.value(QStringLiteral("has_more")).toBool(false);
        const bool blocksTrunc = obj.value(QStringLiteral("blocks_truncated")).toBool(false);
        const bool insertsTrunc = obj.value(QStringLiteral("inserts_truncated")).toBool(false);
        const bool scanHit = comp.value(QStringLiteral("scan_limit_hit")).toBool(false);
        const bool xrefsOk = comp.value(QStringLiteral("xrefs_resolved")).toBool(true);
        if (complete && (hasMore || blocksTrunc || insertsTrunc || scanHit || !xrefsOk)) {
            if (errOut) *errOut = QStringLiteral("Dishonest completeness=true despite truncation, has_more, scan_limit_hit, or unresolved xrefs.");
            return false;
        }
    }
    return true;
}

bool validateVerifySummaryJson(const QJsonObject &obj, QString *errOut)
{
    if (!obj.value(QStringLiteral("schema_version")).isDouble() ||
        obj.value(QStringLiteral("schema_version")).toInt(-1) != 1) {
        if (errOut) *errOut = QStringLiteral("Invalid or missing verify summary schema_version (expected 1).");
        return false;
    }
    if (!obj.value(QStringLiteral("ok")).isBool()) {
        if (errOut) *errOut = QStringLiteral("Missing boolean 'ok' in verify summary.");
        return false;
    }
    const QString mode = obj.value(QStringLiteral("mode")).toString().trimmed();
    if (mode.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Missing 'mode' string in verify summary.");
        return false;
    }
    if (!obj.value(QStringLiteral("duration_sec")).isDouble() ||
        obj.value(QStringLiteral("duration_sec")).toDouble(-1.0) < 0.0) {
        if (errOut) *errOut = QStringLiteral("Invalid or negative 'duration_sec' in verify summary.");
        return false;
    }
    if (!obj.value(QStringLiteral("versions")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Missing 'versions' object in verify summary.");
        return false;
    }
    const QJsonValue totalsVal = obj.value(QStringLiteral("totals"));
    if (!totalsVal.isObject()) {
        if (errOut) *errOut = QStringLiteral("Missing 'totals' object in verify summary.");
        return false;
    }
    const QJsonObject totals = totalsVal.toObject();
    for (const char *reqIntKey : {"cad_groups_passed", "qtest_passed", "qtest_failed", "qtest_skipped", "mandatory_missing"}) {
        if (!totals.value(QLatin1String(reqIntKey)).isDouble()) {
            if (errOut) *errOut = QStringLiteral("Missing integer '%1' in verify totals.").arg(QLatin1String(reqIntKey));
            return false;
        }
    }
    const QJsonValue stepsVal = obj.value(QStringLiteral("steps"));
    if (!stepsVal.isArray() || stepsVal.toArray().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Verify summary 'steps' must be a non-empty array.");
        return false;
    }
    for (const QJsonValue &sv : stepsVal.toArray()) {
        if (!sv.isObject()) {
            if (errOut) *errOut = QStringLiteral("Verify step entry must be an object.");
            return false;
        }
        const QJsonObject so = sv.toObject();
        if (so.value(QStringLiteral("name")).toString().trimmed().isEmpty() ||
            !so.value(QStringLiteral("ok")).isBool() ||
            !so.value(QStringLiteral("duration_sec")).isDouble()) {
            if (errOut) *errOut = QStringLiteral("Malformed step object in verify summary.");
            return false;
        }
    }
    if (!obj.value(QStringLiteral("errors")).isArray()) {
        if (errOut) *errOut = QStringLiteral("Missing 'errors' array in verify summary.");
        return false;
    }
    if (!obj.value(QStringLiteral("unavailable_checks")).isArray() ||
        obj.value(QStringLiteral("unavailable_checks")).toArray().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Verify summary must declare non-empty 'unavailable_checks' list.");
        return false;
    }

    const bool ok = obj.value(QStringLiteral("ok")).toBool();
    const int failed = totals.value(QStringLiteral("qtest_failed")).toInt(0);
    const int skipped = totals.value(QStringLiteral("qtest_skipped")).toInt(0);
    const int missing = totals.value(QStringLiteral("mandatory_missing")).toInt(0);
    const QJsonArray errors = obj.value(QStringLiteral("errors")).toArray();
    if (ok && (failed > 0 || skipped > 0 || missing > 0 || !errors.isEmpty())) {
        if (errOut) {
            *errOut = QStringLiteral(
                "Dishonest verify summary: ok=true with failed=%1, skipped=%2, missing=%3, errors=%4.")
                .arg(failed).arg(skipped).arg(missing).arg(errors.size());
        }
        return false;
    }
    return true;
}

bool writeCustomOoxmlPackage(const QString &outPath,
                             const QList<QPair<QString, QByteArray>> &parts,
                             QString *errOut)
{
    QDir().mkpath(QFileInfo(outPath).absolutePath());
    QFile::remove(outPath);
    if (!AiCadOfficeEngine::writeStoreZip(outPath, parts) || !QFileInfo::exists(outPath)) {
        if (errOut) {
            *errOut = QStringLiteral("Failed to write custom OOXML package '%1'.").arg(outPath);
        }
        return false;
    }
    return true;
}

namespace {

QByteArray makeMinimalPng1x1()
{
    return QByteArray::fromBase64(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+X2Z0AAAAASUVORK5CYII=");
}

QList<QPair<QString, QByteArray>> makeDocxPackageParts(
    const QString &documentBodyInnerXml,
    const QString &mainContentType,
    const QList<QPair<QString, QByteArray>> &extraParts = {},
    const QList<QPair<QString, QString>> &extraContentTypeOverrides = {},
    const QList<QPair<QString, QPair<QString, QString>>> &extraDocRels = {},
    const QList<QPair<QString, QPair<QString, QString>>> &extraRootRels = {},
    bool includePngDefault = false,
    bool includeBinDefault = false)
{
    QString overridesXml;
    overridesXml += QStringLiteral("  <Override PartName=\"/word/document.xml\" ContentType=\"%1\"/>\n")
                        .arg(xmlEsc(mainContentType));
    overridesXml += QStringLiteral("  <Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>\n");
    for (const auto &ov : extraContentTypeOverrides) {
        overridesXml += QStringLiteral("  <Override PartName=\"%1\" ContentType=\"%2\"/>\n")
                            .arg(xmlEsc(ov.first), xmlEsc(ov.second));
    }

    QString contentTypesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n"
        "  <Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>\n"
        "  <Default Extension=\"xml\" ContentType=\"application/xml\"/>\n");
    if (includePngDefault) {
        contentTypesXml += QStringLiteral("  <Default Extension=\"png\" ContentType=\"image/png\"/>\n");
    }
    if (includeBinDefault) {
        contentTypesXml += QStringLiteral("  <Default Extension=\"bin\" ContentType=\"application/vnd.openxmlformats-officedocument.oleObject\"/>\n");
    }
    contentTypesXml += overridesXml;
    contentTypesXml += QStringLiteral("</Types>\n");

    QString rootRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
        "  <Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>\n");
    int rootRelNum = 2;
    for (const auto &rr : extraRootRels) {
        rootRelsXml += QStringLiteral("  <Relationship Id=\"rId%1\" Type=\"%2\" Target=\"%3\"/>\n")
                           .arg(rootRelNum++)
                           .arg(xmlEsc(rr.first), xmlEsc(rr.second.first));
    }
    rootRelsXml += QStringLiteral("</Relationships>\n");

    QString docRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
        "  <Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>\n");
    int docRelNum = 2;
    for (const auto &dr : extraDocRels) {
        const QString &relId = QStringLiteral("rId%1").arg(docRelNum++);
        const QString &type = dr.first;
        const QString &target = dr.second.first;
        const QString &mode = dr.second.second;
        if (mode.isEmpty()) {
            docRelsXml += QStringLiteral("  <Relationship Id=\"%1\" Type=\"%2\" Target=\"%3\"/>\n")
                              .arg(relId, xmlEsc(type), xmlEsc(target));
        } else {
            docRelsXml += QStringLiteral("  <Relationship Id=\"%1\" Type=\"%2\" Target=\"%3\" TargetMode=\"%4\"/>\n")
                              .arg(relId, xmlEsc(type), xmlEsc(target), xmlEsc(mode));
        }
    }
    docRelsXml += QStringLiteral("</Relationships>\n");

    const QString stylesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">\n"
        "  <w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\">\n"
        "    <w:name w:val=\"Normal\"/>\n"
        "  </w:style>\n"
        "  <w:style w:type=\"paragraph\" w:styleId=\"Heading1\">\n"
        "    <w:name w:val=\"heading 1\"/>\n"
        "  </w:style>\n"
        "</w:styles>\n");

    const QString documentXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
        "<w:document "
        "xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\" "
        "xmlns:w14=\"http://schemas.microsoft.com/office/word/2010/wordml\" "
        "xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\" "
        "xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\" "
        "xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\" "
        "xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" "
        "xmlns:m=\"http://schemas.openxmlformats.org/officeDocument/2006/math\" "
        "mc:Ignorable=\"w14\">\n"
        "  <w:body>\n%1\n"
        "  </w:body>\n"
        "</w:document>\n").arg(documentBodyInnerXml);

    QList<QPair<QString, QByteArray>> out;
    out.append(qMakePair(QStringLiteral("[Content_Types].xml"), contentTypesXml.toUtf8()));
    out.append(qMakePair(QStringLiteral("_rels/.rels"), rootRelsXml.toUtf8()));
    out.append(qMakePair(QStringLiteral("word/_rels/document.xml.rels"), docRelsXml.toUtf8()));
    out.append(qMakePair(QStringLiteral("word/styles.xml"), stylesXml.toUtf8()));
    out.append(qMakePair(QStringLiteral("word/document.xml"), documentXml.toUtf8()));
    for (const auto &ep : extraParts) {
        out.append(ep);
    }
    return out;
}

} // namespace

bool buildOff01DocxMatrix(const QString &dir,
                          QList<AiOff01DocxCase> &validCasesOut,
                          QStringList &brokenPathsOut,
                          QString *errOut)
{
    validCasesOut.clear();
    brokenPathsOut.clear();

    const QString kDocxCt = QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml");
    const QString kDocmCt = QStringLiteral("application/vnd.ms-word.document.macroEnabled.main+xml");
    const QString kDotxCt = QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.template.main+xml");

    auto addCase = [&](const QString &id,
                       const QString &fileName,
                       const QString &category,
                       const QString &expectedKind,
                       const QList<QPair<QString, QByteArray>> &parts,
                       bool macros = false,
                       bool signedPkg = false,
                       bool extLinks = false,
                       bool unsupported = false) -> bool {
        const QString p = QDir(dir).filePath(fileName);
        if (!writeCustomOoxmlPackage(p, parts, errOut)) return false;
        validCasesOut.append(AiOff01DocxCase{id, p, category, expectedKind, macros, signedPkg, extLinks, unsupported});
        return true;
    };

    // 01. Plain paragraphs + w14:paraId
    if (!addCase(QStringLiteral("01_plain"), QStringLiteral("01_plain_paragraphs.docx"),
                 QStringLiteral("paragraphs_paraid"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p w14:paraId=\"10000001\"><w:r><w:t>Section 1: Fire protection overview.</w:t></w:r></w:p>"
                     "<w:p w14:paraId=\"10000002\"><w:r><w:t>Cable diameter 16 mm.</w:t></w:r></w:p>"
                     "<w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr>"), kDocxCt))) return false;

    // 02. Split runs and proofErr
    if (!addCase(QStringLiteral("02_split_runs"), QStringLiteral("02_split_runs_and_formatting.docx"),
                 QStringLiteral("split_runs_prooferr"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Pump </w:t></w:r><w:proofErr w:type=\"spellStart\"/><w:r><w:rPr><w:b/></w:rPr><w:t>PN</w:t></w:r><w:proofErr w:type=\"spellEnd\"/><w:r><w:t>-25/40</w:t></w:r></w:p>"
                     "<w:sectPr/>"), kDocxCt))) return false;

    // 03. Simple table with tblHeader
    if (!addCase(QStringLiteral("03_table"), QStringLiteral("03_simple_table_and_header_row.docx"),
                 QStringLiteral("table_header"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:tbl><w:tblPr><w:tblW w:w=\"9000\" w:type=\"dxa\"/></w:tblPr>"
                     "<w:tblGrid><w:gridCol w:w=\"4500\"/><w:gridCol w:w=\"4500\"/></w:tblGrid>"
                     "<w:tr><w:trPr><w:tblHeader/></w:trPr>"
                     "<w:tc><w:p><w:r><w:t>Tag</w:t></w:r></w:p></w:tc>"
                     "<w:tc><w:p><w:r><w:t>Qty</w:t></w:r></w:p></w:tc></w:tr>"
                     "<w:tr><w:tc><w:p><w:r><w:t>QF1</w:t></w:r></w:p></w:tc>"
                     "<w:tc><w:p><w:r><w:t>4</w:t></w:r></w:p></w:tc></w:tr>"
                     "</w:tbl><w:sectPr/>"), kDocxCt))) return false;

    // 04. Merged cells (gridSpan + vMerge)
    if (!addCase(QStringLiteral("04_merged_cells"), QStringLiteral("04_merged_cells_table.docx"),
                 QStringLiteral("table_merges"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:tbl><w:tblPr/><w:tblGrid><w:gridCol w:w=\"3000\"/><w:gridCol w:w=\"3000\"/></w:tblGrid>"
                     "<w:tr><w:tc><w:tcPr><w:gridSpan w:val=\"2\"/></w:tcPr><w:p><w:r><w:t>Merged Header</w:t></w:r></w:p></w:tc></w:tr>"
                     "<w:tr><w:tc><w:tcPr><w:vMerge w:val=\"restart\"/></w:tcPr><w:p><w:r><w:t>Group A</w:t></w:r></w:p></w:tc>"
                     "<w:tc><w:p><w:r><w:t>Row 1</w:t></w:r></w:p></w:tc></w:tr>"
                     "<w:tr><w:tc><w:tcPr><w:vMerge/></w:tcPr><w:p/></w:tc>"
                     "<w:tc><w:p><w:r><w:t>Row 2</w:t></w:r></w:p></w:tc></w:tr>"
                     "</w:tbl><w:sectPr/>"), kDocxCt))) return false;

    // 05. Duplicate table captions + nested table + bookmark + external hyperlink (OFFICE.md benchmark doc)
    if (!addCase(QStringLiteral("05_nested_bookmark_link"), QStringLiteral("05_nested_table_bookmark_hyperlink.docx"),
                 QStringLiteral("nested_table_bookmark_hyperlink"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p w14:paraId=\"20000001\"><w:r><w:t>Table 1 Equipment</w:t></w:r></w:p>"
                     "<w:tbl><w:tblPr/><w:tblGrid><w:gridCol w:w=\"4500\"/><w:gridCol w:w=\"4500\"/></w:tblGrid>"
                     "<w:tr><w:tc><w:p><w:bookmarkStart w:id=\"1\" w:name=\"bmEquip\"/><w:r><w:t>Keep Anchor</w:t></w:r><w:bookmarkEnd w:id=\"1\"/></w:p>"
                     "<w:tbl><w:tblPr/><w:tblGrid><w:gridCol w:w=\"2000\"/></w:tblGrid><w:tr><w:tc><w:p><w:r><w:t>NestedKeep</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
                     "<w:p><w:hyperlink r:id=\"rId2\"><w:r><w:t>https://example.invalid/spec</w:t></w:r></w:hyperlink></w:p></w:tc>"
                     "<w:tc><w:p><w:r><w:t>Valve DN15</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
                     "<w:p w14:paraId=\"20000002\"><w:r><w:t>Table 1 Equipment</w:t></w:r></w:p>"
                     "<w:tbl><w:tblPr/><w:tblGrid><w:gridCol w:w=\"4500\"/><w:gridCol w:w=\"4500\"/></w:tblGrid>"
                     "<w:tr><w:tc><w:p><w:r><w:t>TargetCell</w:t></w:r></w:p></w:tc>"
                     "<w:tc><w:p><w:r><w:t>OldValue-100</w:t></w:r></w:p></w:tc></w:tr></w:tbl>"
                     "<w:sectPr/>"),
                     kDocxCt,
                     {},
                     {},
                     {qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink"),
                                qMakePair(QStringLiteral("https://example.invalid/spec"), QStringLiteral("External")))}),
                 false, false, true, false)) return false;

    // 06. Headers & Footers with tables
    if (!addCase(QStringLiteral("06_headers_footers"), QStringLiteral("06_headers_and_footers_with_tables.docx"),
                 QStringLiteral("headers_footers"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Body text</w:t></w:r></w:p>"
                     "<w:sectPr><w:headerReference w:type=\"default\" r:id=\"rId2\"/><w:footerReference w:type=\"default\" r:id=\"rId3\"/></w:sectPr>"),
                     kDocxCt,
                     {
                         qMakePair(QStringLiteral("word/header1.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<w:hdr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                             "<w:p><w:r><w:t>Cipher AB-101</w:t></w:r></w:p></w:hdr>")),
                         qMakePair(QStringLiteral("word/footer1.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<w:ftr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                             "<w:tbl><w:tblPr/><w:tblGrid><w:gridCol w:w=\"4000\"/></w:tblGrid>"
                             "<w:tr><w:tc><w:p><w:r><w:t>Stamp List 1</w:t></w:r></w:p></w:tc></w:tr></w:tbl></w:ftr>"))
                     },
                     {
                         qMakePair(QStringLiteral("/word/header1.xml"), QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml")),
                         qMakePair(QStringLiteral("/word/footer1.xml"), QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml"))
                     },
                     {
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/header"), qMakePair(QStringLiteral("header1.xml"), QString())),
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer"), qMakePair(QStringLiteral("footer1.xml"), QString()))
                     }))) return false;

    // 07. Footnotes & Endnotes
    if (!addCase(QStringLiteral("07_footnotes_endnotes"), QStringLiteral("07_footnotes_and_endnotes.docx"),
                 QStringLiteral("footnotes_endnotes"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Pressure 1.6 MPa</w:t></w:r><w:r><w:footnoteReference w:id=\"1\"/></w:r>"
                     "<w:r><w:endnoteReference w:id=\"1\"/></w:r></w:p><w:sectPr/>"),
                     kDocxCt,
                     {
                         qMakePair(QStringLiteral("word/footnotes.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<w:footnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                             "<w:footnote w:id=\"1\"><w:p><w:r><w:t>Footnote ref SP 30</w:t></w:r></w:p></w:footnote></w:footnotes>")),
                         qMakePair(QStringLiteral("word/endnotes.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<w:endnotes xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                             "<w:endnote w:id=\"1\"><w:p><w:r><w:t>Endnote ref GOST</w:t></w:r></w:p></w:endnote></w:endnotes>"))
                     },
                     {
                         qMakePair(QStringLiteral("/word/footnotes.xml"), QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.footnotes+xml")),
                         qMakePair(QStringLiteral("/word/endnotes.xml"), QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.endnotes+xml"))
                     },
                     {
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/footnotes"), qMakePair(QStringLiteral("footnotes.xml"), QString())),
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/endnotes"), qMakePair(QStringLiteral("endnotes.xml"), QString()))
                     }))) return false;

    // 08. AlternateContent
    if (!addCase(QStringLiteral("08_alternate_content"), QStringLiteral("08_alternate_content_textbox.docx"),
                 QStringLiteral("alternate_content"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><mc:AlternateContent>"
                     "<mc:Choice Requires=\"w14\"><w:t>ChoiceCaption</w:t></mc:Choice>"
                     "<mc:Fallback><w:t>FallbackCaption</w:t></mc:Fallback>"
                     "</mc:AlternateContent></w:r></w:p><w:sectPr/>"), kDocxCt))) return false;

    // 09. SDT content controls + custom properties
    if (!addCase(QStringLiteral("09_sdt_props"), QStringLiteral("09_sdt_content_controls_and_custom_props.docx"),
                 QStringLiteral("sdt_custom_props"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:sdt><w:sdtPr><w:tag w:val=\"ProjectCipher\"/></w:sdtPr>"
                     "<w:sdtContent><w:p><w:r><w:t>PRJ-2026-EOM</w:t></w:r></w:p></w:sdtContent></w:sdt>"
                     "<w:p><w:fldSimple w:instr=\" DOCPROPERTY ProjectCipher \"><w:r><w:t>PRJ-2026-EOM</w:t></w:r></w:fldSimple></w:p><w:sectPr/>"),
                     kDocxCt,
                     {
                         qMakePair(QStringLiteral("docProps/custom.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/custom-properties\" "
                             "xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\">"
                             "<property fmtid=\"{D5CDD505-2E9C-101B-9397-08002B2CF9AE}\" pid=\"2\" name=\"ProjectCipher\">"
                             "<vt:lpwstr>PRJ-2026-EOM</vt:lpwstr></property></Properties>"))
                     },
                     {
                         qMakePair(QStringLiteral("/docProps/custom.xml"), QStringLiteral("application/vnd.openxmlformats-officedocument.custom-properties+xml"))
                     },
                     {},
                     {
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/custom-properties"),
                                   qMakePair(QStringLiteral("docProps/custom.xml"), QString()))
                     }))) return false;

    // 10. Fields (TOC / PAGE / REF)
    if (!addCase(QStringLiteral("10_fields"), QStringLiteral("10_fields_toc_pageref_crossref.docx"),
                 QStringLiteral("fields"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:fldChar w:fldCharType=\"begin\"/></w:r>"
                     "<w:r><w:instrText xml:space=\"preserve\"> PAGE </w:instrText></w:r>"
                     "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>"
                     "<w:r><w:t>3</w:t></w:r>"
                     "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r></w:p><w:sectPr/>"), kDocxCt))) return false;

    // 11. Tabs, breaks, special whitespace chars
    if (!addCase(QStringLiteral("11_special_chars"), QStringLiteral("11_tabs_breaks_special_chars.docx"),
                 QStringLiteral("tabs_breaks"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Col1</w:t><w:tab/><w:t>Col2</w:t><w:br/><w:t>Line</w:t><w:noBreakHyphen/><w:t>2</w:t></w:r></w:p><w:sectPr/>"), kDocxCt))) return false;

    // 12. Tracked changes w:ins / w:del
    if (!addCase(QStringLiteral("12_tracked_changes"), QStringLiteral("12_tracked_changes_ins_del.docx"),
                 QStringLiteral("tracked_changes"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:del w:id=\"1\" w:author=\"Ivanov\" w:date=\"2026-12-01T10:00:00Z\"><w:r><w:delText>DN50</w:delText></w:r></w:del>"
                     "<w:ins w:id=\"2\" w:author=\"Ivanov\" w:date=\"2026-12-01T10:01:00Z\"><w:r><w:t>DN80</w:t></w:r></w:ins></w:p><w:sectPr/>"), kDocxCt))) return false;

    // 13. Comments & replies
    if (!addCase(QStringLiteral("13_comments"), QStringLiteral("13_comments_and_replies.docx"),
                 QStringLiteral("comments"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:commentRangeStart w:id=\"1\"/><w:r><w:t>Check valve grade</w:t></w:r>"
                     "<w:commentRangeEnd w:id=\"1\"/><w:r><w:commentReference w:id=\"1\"/></w:r></w:p><w:sectPr/>"),
                     kDocxCt,
                     {
                         qMakePair(QStringLiteral("word/comments.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<w:comments xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                             "<w:comment w:id=\"1\" w:author=\"Petrov\" w:date=\"2026-12-02T09:00:00Z\" w:initials=\"PV\">"
                             "<w:p><w:r><w:t>Verify PN16</w:t></w:r></w:p></w:comment></w:comments>"))
                     },
                     {
                         qMakePair(QStringLiteral("/word/comments.xml"), QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.comments+xml"))
                     },
                     {
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments"), qMakePair(QStringLiteral("comments.xml"), QString()))
                     }))) return false;

    // 14. Embedded PNG image
    if (!addCase(QStringLiteral("14_images"), QStringLiteral("14_inline_and_anchored_images.docx"),
                 QStringLiteral("images"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:drawing><wp:inline><wp:extent cx=\"9525\" cy=\"9525\"/><wp:docPr id=\"1\" name=\"Logo\"/>"
                     "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
                     "<pic:pic><pic:nvPicPr><pic:cNvPr id=\"0\" name=\"image1.png\"/><pic:cNvPicPr/></pic:nvPicPr>"
                     "<pic:blipFill><a:blip r:embed=\"rId2\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
                     "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"9525\" cy=\"9525\"/></a:xfrm><a:prstGeom prst=\"rect\"/></pic:spPr>"
                     "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p><w:sectPr/>"),
                     kDocxCt,
                     {qMakePair(QStringLiteral("word/media/image1.png"), makeMinimalPng1x1())},
                     {},
                     {qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/image"), qMakePair(QStringLiteral("media/image1.png"), QString()))},
                     {},
                     true))) return false;

    // 15. Multilevel numbering
    if (!addCase(QStringLiteral("15_numbering"), QStringLiteral("15_multilevel_numbering_lists.docx"),
                 QStringLiteral("numbering"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:pPr><w:numPr><w:ilvl w:val=\"0\"/><w:numId w:val=\"1\"/></w:numPr></w:pPr><w:r><w:t>Item 1</w:t></w:r></w:p><w:sectPr/>"),
                     kDocxCt,
                     {
                         qMakePair(QStringLiteral("word/numbering.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                             "<w:abstractNum w:abstractNumId=\"0\"><w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%1.\"/></w:lvl></w:abstractNum>"
                             "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"0\"/></w:num></w:numbering>"))
                     },
                     {
                         qMakePair(QStringLiteral("/word/numbering.xml"), QStringLiteral("application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml"))
                     },
                     {
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering"), qMakePair(QStringLiteral("numbering.xml"), QString()))
                     }))) return false;

    // 16. Multi-section portrait + A3 landscape
    if (!addCase(QStringLiteral("16_multisection"), QStringLiteral("16_multisection_portrait_landscape.docx"),
                 QStringLiteral("multisection"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Portrait sheet</w:t></w:r></w:p>"
                     "<w:p><w:pPr><w:sectPr><w:pgSz w:w=\"11906\" w:h=\"16838\"/></w:sectPr></w:pPr></w:p>"
                     "<w:p><w:r><w:t>Landscape A3 sheet</w:t></w:r></w:p>"
                     "<w:sectPr><w:pgSz w:w=\"23811\" w:h=\"16838\" w:orient=\"landscape\"/></w:sectPr>"), kDocxCt))) return false;

    // 17. OMML math formula (unsupported editable feature)
    if (!addCase(QStringLiteral("17_omml"), QStringLiteral("17_omml_math_equation.docx"),
                 QStringLiteral("omml_math"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><m:oMathPara><m:oMath><m:r><m:t>Q=I*U</m:t></m:r></m:oMath></m:oMathPara></w:p><w:sectPr/>"), kDocxCt),
                 false, false, false, true)) return false;

    // 18. Embedded Chart part (unsupported editable part)
    if (!addCase(QStringLiteral("18_chart"), QStringLiteral("18_embedded_chart_part.docx"),
                 QStringLiteral("embedded_chart"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:drawing><wp:inline><wp:extent cx=\"914400\" cy=\"914400\"/><wp:docPr id=\"2\" name=\"Chart1\"/>"
                     "<a:graphic><a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/chart\">"
                     "<c:chart r:id=\"rId2\"/></a:graphicData></a:graphic></wp:inline></w:drawing></w:r></w:p><w:sectPr/>"),
                     kDocxCt,
                     {
                         qMakePair(QStringLiteral("word/charts/chart1.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<c:chartSpace xmlns:c=\"http://schemas.openxmlformats.org/drawingml/2006/chart\" xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
                             "<c:chart><c:plotArea><c:barChart><c:barDir val=\"col\"/><c:grouping val=\"clustered\"/><c:axId val=\"1\"/><c:axId val=\"2\"/></c:barChart>"
                             "<c:catAx><c:axId val=\"1\"/><c:scaling/><c:axPos val=\"b\"/><c:crossAx val=\"2\"/></c:catAx>"
                             "<c:valAx><c:axId val=\"2\"/><c:scaling/><c:axPos val=\"l\"/><c:crossAx val=\"1\"/></c:valAx>"
                             "</c:plotArea></c:chart></c:chartSpace>"))
                     },
                     {
                         qMakePair(QStringLiteral("/word/charts/chart1.xml"), QStringLiteral("application/vnd.openxmlformats-officedocument.drawingml.chart+xml"))
                     },
                     {
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/chart"), qMakePair(QStringLiteral("charts/chart1.xml"), QString()))
                     }),
                 false, false, false, true)) return false;

    // 19. Embedded OLE object (unsupported editable part)
    if (!addCase(QStringLiteral("19_ole"), QStringLiteral("19_embedded_ole_object.docx"),
                 QStringLiteral("embedded_ole"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Embedded calculation attachment</w:t></w:r></w:p><w:sectPr/>"),
                     kDocxCt,
                     {qMakePair(QStringLiteral("word/embeddings/oleObject1.bin"), QByteArray("STUB_OLE_BINARY_DATA"))},
                     {},
                     {qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/oleObject"), qMakePair(QStringLiteral("embeddings/oleObject1.bin"), QString()))},
                     {},
                     false, true),
                 false, false, false, true)) return false;

    // 20. GOST stamp / IUL generated DOCX
    {
        const QString gostPath = QDir(dir).filePath(QStringLiteral("20_gost_stamp_iul_document.docx"));
        AiAgentService svc;
        const QJsonObject res = svc.executeTool(QStringLiteral("build_gost_docx"), QJsonObject{
            {QStringLiteral("output_path"), gostPath},
            {QStringLiteral("title"), QStringLiteral("Пояснительная записка")},
            {QStringLiteral("with_frame"), true},
            {QStringLiteral("cipher"), QStringLiteral("АИ-01-ПЗ")},
            {QStringLiteral("blocks"), QJsonArray{
                QJsonObject{{QStringLiteral("type"), QStringLiteral("paragraph")}, {QStringLiteral("text"), QStringLiteral("Текст со штампом")}}
            }}
        });
        if (!res.value(QStringLiteral("ok")).toBool() || !QFileInfo::exists(gostPath)) {
            if (errOut) *errOut = QStringLiteral("Failed to build 20_gost_stamp_iul_document.docx");
            return false;
        }
        validCasesOut.append(AiOff01DocxCase{
            QStringLiteral("20_gost_stamp"), gostPath, QStringLiteral("gost_stamp_frame"), QStringLiteral("docx"),
            false, false, false, false});
    }

    // 21. Bilingual RU/EN + UTF-8 engineering symbols
    if (!addCase(QStringLiteral("21_bilingual"), QStringLiteral("21_bilingual_ru_en_utf8.docx"),
                 QStringLiteral("bilingual_utf8"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Щит ЩР-1: Ø32 мм, ±5%, 42 м², № 17 / Switchboard</w:t></w:r></w:p><w:sectPr/>"), kDocxCt))) return false;

    // 22. Macro-enabled DOCM
    if (!addCase(QStringLiteral("22_docm"), QStringLiteral("22_macro_enabled.docm"),
                 QStringLiteral("macro_enabled"), QStringLiteral("docm"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Macro enabled engineering template</w:t></w:r></w:p><w:sectPr/>"),
                     kDocmCt,
                     {qMakePair(QStringLiteral("word/vbaProject.bin"), QByteArray("DUMMY_VBA_PROJECT_STUB"))},
                     {qMakePair(QStringLiteral("/word/vbaProject.bin"), QStringLiteral("application/vnd.ms-office.vbaProject"))},
                     {qMakePair(QStringLiteral("http://schemas.microsoft.com/office/2006/relationships/vbaProject"), qMakePair(QStringLiteral("vbaProject.bin"), QString()))},
                     {},
                     false, true),
                 true, false, false, false)) return false;

    // 23. Template DOTX
    if (!addCase(QStringLiteral("23_dotx"), QStringLiteral("23_template.dotx"),
                 QStringLiteral("template_dotx"), QStringLiteral("dotx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Template placeholder text</w:t></w:r></w:p><w:sectPr/>"), kDotxCt))) return false;

    // 24. Digitally signed DOCX
    if (!addCase(QStringLiteral("24_signed"), QStringLiteral("24_digitally_signed.docx"),
                 QStringLiteral("digital_signature"), QStringLiteral("docx"),
                 makeDocxPackageParts(QStringLiteral(
                     "<w:p><w:r><w:t>Signed official specification</w:t></w:r></w:p><w:sectPr/>"),
                     kDocxCt,
                     {
                         qMakePair(QStringLiteral("_xmlsignatures/sig1.xml"), QByteArray(
                             "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                             "<Signature xmlns=\"http://www.w3.org/2000/09/xmldsig#\"><SignedInfo/></Signature>"))
                     },
                     {
                         qMakePair(QStringLiteral("/_xmlsignatures/sig1.xml"), QStringLiteral("application/vnd.openxmlformats-package.digital-signature-xmlsignature+xml"))
                     },
                     {},
                     {
                         qMakePair(QStringLiteral("http://schemas.openxmlformats.org/package/2006/relationships/digital-signature/signature"),
                                   qMakePair(QStringLiteral("_xmlsignatures/sig1.xml"), QString()))
                     }),
                 false, true, false, false)) return false;

    // Negative / broken fixtures (4 cases)
    auto addBroken = [&](const QString &fileName, const QList<QPair<QString, QByteArray>> &parts) -> bool {
        const QString p = QDir(dir).filePath(fileName);
        if (!writeCustomOoxmlPackage(p, parts, errOut)) return false;
        brokenPathsOut.append(p);
        return true;
    };

    // B1: Dangling relationship target
    if (!addBroken(QStringLiteral("broken_missing_rel_target.docx"),
                   makeDocxPackageParts(QStringLiteral("<w:p><w:r><w:t>Broken rel</w:t></w:r></w:p>"),
                                        kDocxCt, {}, {},
                                        {qMakePair(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/header"),
                                                   qMakePair(QStringLiteral("missing_header.xml"), QString()))}))) return false;

    // B2: Duplicate relationship Id
    {
        QList<QPair<QString, QByteArray>> dupParts = makeDocxPackageParts(QStringLiteral("<w:p><w:r><w:t>Dup rId</w:t></w:r></w:p>"), kDocxCt);
        for (auto &pair : dupParts) {
            if (pair.first == QLatin1String("word/_rels/document.xml.rels")) {
                pair.second = QByteArray(
                    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n"
                    "  <Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>\n"
                    "  <Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>\n"
                    "</Relationships>\n");
            }
        }
        if (!addBroken(QStringLiteral("broken_duplicate_rel_id.docx"), dupParts)) return false;
    }

    // B3: Part missing ContentType in [Content_Types].xml
    if (!addBroken(QStringLiteral("broken_missing_content_type.docx"),
                   makeDocxPackageParts(QStringLiteral("<w:p><w:r><w:t>Missing CT</w:t></w:r></w:p>"),
                                        kDocxCt,
                                        {qMakePair(QStringLiteral("word/custom_blob.unknownext"), QByteArray("DATA"))}))) return false;

    // B4: Malformed XML in word/document.xml
    {
        QList<QPair<QString, QByteArray>> badXmlParts = makeDocxPackageParts(QStringLiteral("<w:p><w:r><w:t>Ok</w:t></w:r></w:p>"), kDocxCt);
        for (auto &pair : badXmlParts) {
            if (pair.first == QLatin1String("word/document.xml")) {
                pair.second = QByteArray(
                    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
                    "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\"><w:body><w:p><w:r><w:t>Unclosed</w:t></w:r></w:body></w:document>");
            }
        }
        if (!addBroken(QStringLiteral("broken_malformed_xml.docx"), badXmlParts)) return false;
    }

    return true;
}

} // namespace AiTestFixtures
