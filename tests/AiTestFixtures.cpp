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
        {QStringLiteral("rows"), QJsonArray{QJsonArray{QStringLiteral("X"), QStringLiteral("15")}}}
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
            QJsonArray{2, 10, QStringLiteral("=A2*B2")}
        }, errOut)) {
        return false;
    }
    if (!buildXlsxSheet(newPathOut, QStringLiteral("Scope"), headers, QJsonArray{
            QJsonArray{2, 12, QStringLiteral("=A2*B2")}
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

} // namespace AiTestFixtures
