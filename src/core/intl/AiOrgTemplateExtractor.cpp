#include "intl/AiOrgTemplateExtractor.h"

#include "AiDwgEngine.h"
#include "documents/AiExcelWorkbookModel.h"
#include "documents/AiOoxmlPackage.h"
#include "documents/AiWordDocumentModel.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace
{

double round2(double v)
{
    return std::round(v * 100.0) / 100.0;
}

QString sha256HexBytes(const QByteArray& data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

bool writeJsonFileAndHash(const QString& absPath,
                          const QJsonObject& obj,
                          QString* outSha256,
                          QString* outError)
{
    const QFileInfo fi(absPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (outError) *outError = QStringLiteral("Cannot create directory: %1").arg(fi.absolutePath());
        return false;
    }
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    QFile f(absPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (outError) *outError = QStringLiteral("Cannot write '%1': %2").arg(absPath, f.errorString());
        return false;
    }
    if (f.write(bytes) != bytes.size()) {
        if (outError) *outError = QStringLiteral("Short write on '%1'").arg(absPath);
        return false;
    }
    f.close();
    if (outSha256) *outSha256 = sha256HexBytes(bytes);
    return true;
}

bool readJsonFile(const QString& absPath, QJsonObject* outObj, QString* outError = nullptr)
{
    QFile f(absPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (outError) *outError = QStringLiteral("Cannot open '%1': %2").arg(absPath, f.errorString());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (outError) *outError = QStringLiteral("Invalid JSON in '%1': %2").arg(absPath, pe.errorString());
        return false;
    }
    *outObj = doc.object();
    return true;
}

QString findPackAssetPath(const AiStandardsPackDescriptor& desc, const QString& assetIdOrSuffix)
{
    for (const AiStandardsPackAsset& a : desc.assets) {
        if (a.id.compare(assetIdOrSuffix, Qt::CaseInsensitive) == 0 ||
            a.relativePath.endsWith(assetIdOrSuffix, Qt::CaseInsensitive)) {
            return a.absolutePath;
        }
    }
    const QString fallback = QDir(desc.packRootDir).filePath(QStringLiteral("assets/%1").arg(assetIdOrSuffix));
    return QFileInfo::exists(fallback) ? fallback : QString();
}

struct DocxExtractedTraits
{
    bool ok = false;
    QString error;
    bool hasMargins = false;
    double marginLeftMm = 20.0;
    double marginRightMm = 10.0;
    double marginTopMm = 20.0;
    double marginBottomMm = 20.0;
    double pageWidthMm = 210.0;
    double pageHeightMm = 297.0;
    QStringList fonts;
    QStringList styleIds;
    QStringList headingStyleIds;
    bool hasHeaderOrFooter = false;
    QJsonObject stampFields;
    int tableCount = 0;
};

void collectDocxFontsFromDom(const QDomElement& root, QSet<QString>& fontSet)
{
    const QDomNodeList list = root.elementsByTagName(QStringLiteral("w:rFonts"));
    for (int i = 0; i < list.size(); ++i) {
        const QDomElement el = list.at(i).toElement();
        for (const QString& attr : {QStringLiteral("w:ascii"), QStringLiteral("w:hAnsi"), QStringLiteral("w:cs"), QStringLiteral("w:eastAsia")}) {
            const QString val = el.attribute(attr).trimmed();
            if (!val.isEmpty()) fontSet.insert(val);
        }
    }
    // Also handle namespace-stripped localName
    const QDomNodeList listPlain = root.elementsByTagName(QStringLiteral("rFonts"));
    for (int i = 0; i < listPlain.size(); ++i) {
        const QDomElement el = listPlain.at(i).toElement();
        for (const QString& attr : {QStringLiteral("ascii"), QStringLiteral("hAnsi"), QStringLiteral("w:ascii"), QStringLiteral("w:hAnsi")}) {
            const QString val = el.attribute(attr).trimmed();
            if (!val.isEmpty()) fontSet.insert(val);
        }
    }
}

DocxExtractedTraits inspectDocxTraits(const QString& docxPath)
{
    DocxExtractedTraits t;
    AiWordDocumentModel model;
    QString err;
    if (!AiWordDocumentModel::loadFromFile(docxPath, model, &err)) {
        t.error = err;
        return t;
    }

    t.tableCount = model.topLevelTables().size();
    t.hasHeaderOrFooter = !model.headers.isEmpty() || !model.footers.isEmpty();

    QSet<QString> styleSet;
    QSet<QString> headingSet;
    for (auto it = model.headingLevelsByStyleId.cbegin(); it != model.headingLevelsByStyleId.cend(); ++it) {
        headingSet.insert(it.key());
        styleSet.insert(it.key());
    }
    for (const AiWordBlock& b : model.mainBody.blocks) {
        if (b.kind == AiWordBlock::Kind::Paragraph && !b.paragraph.styleId.isEmpty()) {
            styleSet.insert(b.paragraph.styleId);
        }
    }

    QSet<QString> fontSet;
    AiOoxmlPackage pkg;
    QString pkgErr;
    if (pkg.open(docxPath, AiOoxmlArchive::effectiveDefaultLimits(), &pkgErr)) {
        const QByteArray docXml = pkg.partBytes(QStringLiteral("word/document.xml"));
        if (!docXml.isEmpty()) {
            QDomDocument dom;
            if (dom.setContent(docXml)) {
                collectDocxFontsFromDom(dom.documentElement(), fontSet);
                auto parsePgMar = [&](const QDomNodeList& marList) {
                    if (marList.isEmpty()) return;
                    const QDomElement el = marList.at(0).toElement();
                    auto twipsToMm = [&](const QString& k1, const QString& k2, double defMm) {
                        QString v = el.attribute(k1);
                        if (v.isEmpty()) v = el.attribute(k2);
                        bool ok = false;
                        const double tw = v.toDouble(&ok);
                        return ok ? (tw * 25.4 / 1440.0) : defMm;
                    };
                    t.marginLeftMm = twipsToMm(QStringLiteral("w:left"), QStringLiteral("left"), 20.0);
                    t.marginRightMm = twipsToMm(QStringLiteral("w:right"), QStringLiteral("right"), 10.0);
                    t.marginTopMm = twipsToMm(QStringLiteral("w:top"), QStringLiteral("top"), 20.0);
                    t.marginBottomMm = twipsToMm(QStringLiteral("w:bottom"), QStringLiteral("bottom"), 20.0);
                    t.hasMargins = true;
                };
                QDomNodeList marList = dom.elementsByTagName(QStringLiteral("w:pgMar"));
                if (marList.isEmpty()) marList = dom.elementsByTagName(QStringLiteral("pgMar"));
                parsePgMar(marList);

                QDomNodeList szList = dom.elementsByTagName(QStringLiteral("w:pgSz"));
                if (szList.isEmpty()) szList = dom.elementsByTagName(QStringLiteral("pgSz"));
                if (!szList.isEmpty()) {
                    const QDomElement el = szList.at(0).toElement();
                    bool okW = false, okH = false;
                    const double w = el.attribute(QStringLiteral("w:w"), el.attribute(QStringLiteral("w"))).toDouble(&okW);
                    const double h = el.attribute(QStringLiteral("w:h"), el.attribute(QStringLiteral("h"))).toDouble(&okH);
                    if (okW && w > 0) t.pageWidthMm = w * 25.4 / 1440.0;
                    if (okH && h > 0) t.pageHeightMm = h * 25.4 / 1440.0;
                }
            }
        }
        const QByteArray stylesXml = pkg.partBytes(QStringLiteral("word/styles.xml"));
        if (!stylesXml.isEmpty()) {
            QDomDocument dom;
            if (dom.setContent(stylesXml)) {
                collectDocxFontsFromDom(dom.documentElement(), fontSet);
                QDomNodeList stList = dom.elementsByTagName(QStringLiteral("w:style"));
                if (stList.isEmpty()) stList = dom.elementsByTagName(QStringLiteral("style"));
                for (int i = 0; i < stList.size(); ++i) {
                    const QDomElement el = stList.at(i).toElement();
                    const QString sid = el.attribute(QStringLiteral("w:styleId"), el.attribute(QStringLiteral("styleId"))).trimmed();
                    if (!sid.isEmpty()) styleSet.insert(sid);
                }
            }
        }
    }

    t.stampFields = AiDrawingStandardProfile::extractCanonicalStampFieldsFromDocx(docxPath);
    t.fonts = fontSet.values();
    std::sort(t.fonts.begin(), t.fonts.end());
    t.styleIds = styleSet.values();
    std::sort(t.styleIds.begin(), t.styleIds.end());
    t.headingStyleIds = headingSet.values();
    std::sort(t.headingStyleIds.begin(), t.headingStyleIds.end());
    t.ok = true;
    return t;
}

struct XlsxExtractedTraits
{
    bool ok = false;
    QString error;
    QStringList sheetNames;
    QStringList headerColumns;
    QList<double> columnWidths;
    QStringList fonts;
    QStringList numberFormats;
};

XlsxExtractedTraits inspectXlsxTraits(const QString& xlsxPath)
{
    XlsxExtractedTraits t;
    AiExcelWorkbookModel wb;
    QString err;
    if (!AiExcelWorkbookModel::loadFromFile(xlsxPath, wb, &err)) {
        t.error = err;
        return t;
    }

    QSet<QString> headerSet;
    for (const AiExcelSheetSnapshot& sh : wb.sheets) {
        t.sheetNames.append(sh.name);
        // Find the first non-empty row with >= 2 cells (likely the table header row)
        int bestRow = -1;
        for (int r = 1; r <= std::min(sh.maxRow, 15); ++r) {
            int nonEmpty = 0;
            for (int c = 1; c <= std::min(sh.maxCol, 40); ++c) {
                const qint64 key = (static_cast<qint64>(r) << 20) | c;
                if (sh.cells.contains(key)) {
                    const QString v = sh.cells.value(key).cachedValue.trimmed();
                    if (!v.isEmpty()) nonEmpty++;
                }
            }
            if (nonEmpty >= 2) {
                bestRow = r;
                break;
            }
        }
        if (bestRow > 0) {
            for (int c = 1; c <= std::min(sh.maxCol, 40); ++c) {
                const qint64 key = (static_cast<qint64>(bestRow) << 20) | c;
                if (sh.cells.contains(key)) {
                    const QString v = sh.cells.value(key).cachedValue.trimmed();
                    if (!v.isEmpty()) headerSet.insert(v);
                }
            }
        }
    }
    for (const AiExcelTable& tbl : wb.tables) {
        for (const QString& col : tbl.columns) {
            if (!col.trimmed().isEmpty()) headerSet.insert(col.trimmed());
        }
    }

    QSet<QString> fontSet;
    QSet<QString> numFmtSet;
    AiOoxmlPackage pkg;
    QString pkgErr;
    if (pkg.open(xlsxPath, AiOoxmlArchive::effectiveDefaultLimits(), &pkgErr)) {
        const QByteArray stylesXml = pkg.partBytes(QStringLiteral("xl/styles.xml"));
        if (!stylesXml.isEmpty()) {
            QDomDocument dom;
            if (dom.setContent(stylesXml)) {
                const QDomNodeList fontsList = dom.elementsByTagName(QStringLiteral("font"));
                for (int i = 0; i < fontsList.size(); ++i) {
                    const QDomElement fe = fontsList.at(i).toElement();
                    const QDomNodeList names = fe.elementsByTagName(QStringLiteral("name"));
                    if (!names.isEmpty()) {
                        const QString fn = names.at(0).toElement().attribute(QStringLiteral("val")).trimmed();
                        if (!fn.isEmpty()) fontSet.insert(fn);
                    }
                }
                const QDomNodeList nfList = dom.elementsByTagName(QStringLiteral("numFmt"));
                for (int i = 0; i < nfList.size(); ++i) {
                    const QString fc = nfList.at(i).toElement().attribute(QStringLiteral("formatCode")).trimmed();
                    if (!fc.isEmpty()) numFmtSet.insert(fc);
                }
            }
        }
        // Extract column widths from worksheet parts
        for (int sIdx = 1; sIdx <= std::max<int>(1, static_cast<int>(wb.sheets.size())); ++sIdx) {
            const QByteArray shXml = pkg.partBytes(QStringLiteral("xl/worksheets/sheet%1.xml").arg(sIdx));
            if (shXml.isEmpty()) continue;
            QDomDocument dom;
            if (dom.setContent(shXml)) {
                const QDomNodeList cols = dom.elementsByTagName(QStringLiteral("col"));
                for (int i = 0; i < cols.size(); ++i) {
                    bool ok = false;
                    const double w = cols.at(i).toElement().attribute(QStringLiteral("width")).toDouble(&ok);
                    if (ok && w > 0.0) t.columnWidths.append(round2(w));
                }
            }
        }
    }

    t.headerColumns = headerSet.values();
    std::sort(t.headerColumns.begin(), t.headerColumns.end());
    t.fonts = fontSet.values();
    std::sort(t.fonts.begin(), t.fonts.end());
    t.numberFormats = numFmtSet.values();
    std::sort(t.numberFormats.begin(), t.numberFormats.end());
    t.ok = true;
    return t;
}

} // namespace

QJsonObject AiOrgTemplateExtractResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("error_message"), errorMessage},
        {QStringLiteral("pack_directory"), packDirectory},
        {QStringLiteral("validation"), validation.toJson()},
        {QStringLiteral("cad_rules"), cadRules},
        {QStringLiteral("docx_rules"), docxRules},
        {QStringLiteral("xlsx_rules"), xlsxRules},
        {QStringLiteral("summary"), summary}
    };
}

QJsonObject AiOrgAuditViolation::toJson() const
{
    return QJsonObject{
        {QStringLiteral("code"), code},
        {QStringLiteral("severity"), severity},
        {QStringLiteral("message"), message},
        {QStringLiteral("details"), details}
    };
}

QJsonObject AiOrgAuditResult::toJson() const
{
    QJsonArray vArr;
    for (const auto& v : violations) vArr.append(v.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("compliant"), compliant},
        {QStringLiteral("file_path"), filePath},
        {QStringLiteral("file_type"), fileType},
        {QStringLiteral("pack_id"), packId},
        {QStringLiteral("pack_version"), packVersion},
        {QStringLiteral("violation_count"), violations.size()},
        {QStringLiteral("violations"), vArr},
        {QStringLiteral("error_message"), errorMessage}
    };
}

AiOrgTemplateExtractResult AiOrgTemplateExtractor::extractAndBuildPack(const AiOrgTemplateExtractRequest& request)
{
    AiOrgTemplateExtractResult out;

    if (request.packId.trimmed().isEmpty() || !AiStandardsPackManager::isValidSemver(request.version)) {
        out.errorMessage = QStringLiteral("Invalid packId ('%1') or semver version ('%2').").arg(request.packId, request.version);
        return out;
    }
    if (request.repositoryRoot.trimmed().isEmpty()) {
        out.errorMessage = QStringLiteral("repositoryRoot is required.");
        return out;
    }
    if (request.dwgSamples.isEmpty() && request.docxSamples.isEmpty() && request.xlsxSamples.isEmpty()) {
        out.errorMessage = QStringLiteral("At least one reference sample file (.dwg/.dxf, .docx, or .xlsx) is required.");
        return out;
    }

    AiDrawingStandardProfile prof = AiDrawingStandardProfile::gostSpdsDefault();
    prof.profileId = request.packId.trimmed();
    prof.organizationName = request.organizationName.trimmed().isEmpty() ? request.packId : request.organizationName.trimmed();

    // 1. Extract CAD (.dwg / .dxf) rules via AiDwgEngine::extractDwgTemplate
    QJsonObject cadRules;
    if (!request.dwgSamples.isEmpty()) {
        QJsonArray dwgArr;
        for (const QString& p : request.dwgSamples) dwgArr.append(p);
        const QJsonObject dwgRes = AiDwgEngine::extractDwgTemplate(QJsonObject{{QStringLiteral("file_paths"), dwgArr}});
        if (!dwgRes.value(QStringLiteral("ok")).toBool()) {
            out.errorMessage = QStringLiteral("DWG template extraction failed: %1").arg(dwgRes.value(QStringLiteral("error")).toString());
            return out;
        }
        const QJsonObject raw = dwgRes.value(QStringLiteral("result")).toObject();

        QStringList allowedLayers;
        const QJsonArray layers = raw.value(QStringLiteral("layers")).toArray();
        for (const QJsonValue& lv : layers) {
            const QJsonObject lo = lv.toObject();
            const QString lname = lo.value(QStringLiteral("name")).toString().trimmed();
            if (!lname.isEmpty()) {
                allowedLayers.append(lname);
                const QString role = lo.value(QStringLiteral("inferred_role")).toString();
                if (role == QStringLiteral("axes") || role == QStringLiteral("text") ||
                    role == QStringLiteral("dimensions") || role == QStringLiteral("hatch") ||
                    role == QStringLiteral("blocks") || role == QStringLiteral("geometry")) {
                    if (!prof.layerMap.contains(role)) prof.layerMap.insert(role, lname);
                }
            }
        }

        QStringList allowedTextStyles;
        QStringList allowedCadFonts;
        for (const QJsonValue& tv : raw.value(QStringLiteral("text_styles")).toArray()) {
            const QJsonObject to = tv.toObject();
            const QString tn = to.value(QStringLiteral("name")).toString().trimmed();
            const QString ff = to.value(QStringLiteral("font_file")).toString().trimmed();
            if (!tn.isEmpty()) allowedTextStyles.append(tn);
            if (!ff.isEmpty()) allowedCadFonts.append(ff);
        }
        if (!allowedTextStyles.isEmpty()) {
            prof.textStyleName = allowedTextStyles.first();
        }

        QStringList reqTitleBlockNames;
        QSet<QString> reqStampTags;
        const QJsonArray tbs = raw.value(QStringLiteral("title_blocks")).toArray();
        for (const QJsonValue& tbv : tbs) {
            const QJsonObject tbo = tbv.toObject();
            const QString bn = tbo.value(QStringLiteral("name")).toString().trimmed();
            if (!bn.isEmpty()) reqTitleBlockNames.append(bn);
            for (const QJsonValue& av : tbo.value(QStringLiteral("attribute_tags")).toArray()) {
                const QString tag = av.toString().trimmed();
                if (!tag.isEmpty()) reqStampTags.insert(tag);
            }
        }

        cadRules = QJsonObject{
            {QStringLiteral("enabled"), true},
            {QStringLiteral("files_analyzed"), raw.value(QStringLiteral("files_analyzed")).toInt()},
            {QStringLiteral("allowed_layers"), QJsonArray::fromStringList(allowedLayers)},
            {QStringLiteral("layers"), layers},
            {QStringLiteral("allowed_text_styles"), QJsonArray::fromStringList(allowedTextStyles)},
            {QStringLiteral("allowed_fonts"), QJsonArray::fromStringList(allowedCadFonts)},
            {QStringLiteral("text_styles"), raw.value(QStringLiteral("text_styles")).toArray()},
            {QStringLiteral("dim_styles"), raw.value(QStringLiteral("dim_styles")).toArray()},
            {QStringLiteral("require_title_block"), !reqTitleBlockNames.isEmpty()},
            {QStringLiteral("title_block_names"), QJsonArray::fromStringList(reqTitleBlockNames)},
            {QStringLiteral("required_stamp_tags"), QJsonArray::fromStringList(reqStampTags.values())},
            {QStringLiteral("title_blocks"), tbs},
            {QStringLiteral("symbol_blocks"), raw.value(QStringLiteral("symbol_blocks")).toArray()}
        };
    } else {
        cadRules = QJsonObject{{QStringLiteral("enabled"), false}};
    }

    // 2. Extract DOCX rules via AiWordDocumentModel + OOXML
    QJsonObject docxRules;
    if (!request.docxSamples.isEmpty()) {
        QSet<QString> fonts;
        QSet<QString> styles;
        QSet<QString> headingStyles;
        bool hasMargins = false;
        double mL = 20.0, mR = 10.0, mT = 20.0, mB = 20.0, pW = 210.0, pH = 297.0;
        bool reqHeaderFooter = false;
        QJsonObject mergedStamp;

        for (const QString& dp : request.docxSamples) {
            const DocxExtractedTraits tr = inspectDocxTraits(dp);
            if (!tr.ok) {
                out.errorMessage = QStringLiteral("DOCX template extraction failed on '%1': %2").arg(dp, tr.error);
                return out;
            }
            if (!hasMargins && tr.hasMargins) {
                hasMargins = true;
                mL = tr.marginLeftMm; mR = tr.marginRightMm;
                mT = tr.marginTopMm; mB = tr.marginBottomMm;
                pW = tr.pageWidthMm; pH = tr.pageHeightMm;
            }
            for (const QString& f : tr.fonts) fonts.insert(f);
            for (const QString& s : tr.styleIds) styles.insert(s);
            for (const QString& h : tr.headingStyleIds) headingStyles.insert(h);
            if (tr.hasHeaderOrFooter) reqHeaderFooter = true;
            for (auto it = tr.stampFields.constBegin(); it != tr.stampFields.constEnd(); ++it) {
                if (!mergedStamp.contains(it.key()) && !it.value().toString().trimmed().isEmpty()) {
                    mergedStamp.insert(it.key(), it.value());
                }
            }
        }
        if (hasMargins) {
            prof.marginLeftMm = round2(mL);
            prof.marginRightMm = round2(mR);
            prof.marginTopMm = round2(mT);
            prof.marginBottomMm = round2(mB);
        }
        docxRules = QJsonObject{
            {QStringLiteral("enabled"), true},
            {QStringLiteral("files_analyzed"), request.docxSamples.size()},
            {QStringLiteral("has_margins"), hasMargins},
            {QStringLiteral("margin_left_mm"), round2(mL)},
            {QStringLiteral("margin_right_mm"), round2(mR)},
            {QStringLiteral("margin_top_mm"), round2(mT)},
            {QStringLiteral("margin_bottom_mm"), round2(mB)},
            {QStringLiteral("page_width_mm"), round2(pW)},
            {QStringLiteral("page_height_mm"), round2(pH)},
            {QStringLiteral("allowed_fonts"), QJsonArray::fromStringList(fonts.values())},
            {QStringLiteral("styles"), QJsonArray::fromStringList(styles.values())},
            {QStringLiteral("heading_styles"), QJsonArray::fromStringList(headingStyles.values())},
            {QStringLiteral("require_header_or_footer"), reqHeaderFooter},
            {QStringLiteral("stamp_fields"), mergedStamp}
        };
    } else {
        docxRules = QJsonObject{{QStringLiteral("enabled"), false}};
    }

    // 3. Extract XLSX rules via AiExcelWorkbookModel + OOXML
    QJsonObject xlsxRules;
    if (!request.xlsxSamples.isEmpty()) {
        QSet<QString> headers;
        QSet<QString> fonts;
        QSet<QString> numFmts;
        QJsonArray colWidthsArr;
        QJsonArray sheetNamesArr;

        for (const QString& xp : request.xlsxSamples) {
            const XlsxExtractedTraits tr = inspectXlsxTraits(xp);
            if (!tr.ok) {
                out.errorMessage = QStringLiteral("XLSX template extraction failed on '%1': %2").arg(xp, tr.error);
                return out;
            }
            for (const QString& sn : tr.sheetNames) sheetNamesArr.append(sn);
            for (const QString& h : tr.headerColumns) headers.insert(h);
            for (const QString& f : tr.fonts) fonts.insert(f);
            for (const QString& nf : tr.numberFormats) numFmts.insert(nf);
            for (double w : tr.columnWidths) colWidthsArr.append(w);
        }
        xlsxRules = QJsonObject{
            {QStringLiteral("enabled"), true},
            {QStringLiteral("files_analyzed"), request.xlsxSamples.size()},
            {QStringLiteral("sheet_names"), sheetNamesArr},
            {QStringLiteral("required_columns"), QJsonArray::fromStringList(headers.values())},
            {QStringLiteral("column_widths"), colWidthsArr},
            {QStringLiteral("allowed_fonts"), QJsonArray::fromStringList(fonts.values())},
            {QStringLiteral("number_formats"), QJsonArray::fromStringList(numFmts.values())}
        };
    } else {
        xlsxRules = QJsonObject{{QStringLiteral("enabled"), false}};
    }

    // 4. Write pack directory <repoRoot>/packs/<packId>/<version>/ + SHA-256 verified manifest.json
    const QString packDir = QDir(request.repositoryRoot)
        .filePath(QStringLiteral("packs/%1/%2").arg(request.packId.trimmed(), request.version.trimmed()));
    if (!QDir().mkpath(packDir)) {
        out.errorMessage = QStringLiteral("Failed to create pack directory '%1'.").arg(packDir);
        return out;
    }

    struct PendingAsset { QString id; QString relPath; QString kind; QJsonObject payload; };
    const QVector<PendingAsset> toWrite = {
        {QStringLiteral("drawing_profile"), QStringLiteral("assets/drawing_profile.json"), QStringLiteral("drawing_profile"), prof.toJson()},
        {QStringLiteral("cad_rules"), QStringLiteral("assets/cad_rules.json"), QStringLiteral("cad_org_rules"), cadRules},
        {QStringLiteral("docx_rules"), QStringLiteral("assets/docx_rules.json"), QStringLiteral("docx_org_rules"), docxRules},
        {QStringLiteral("xlsx_rules"), QStringLiteral("assets/xlsx_rules.json"), QStringLiteral("xlsx_org_rules"), xlsxRules}
    };

    QJsonArray assetsManifestArr;
    for (const PendingAsset& pa : toWrite) {
        QString sha, wErr;
        const QString abs = QDir(packDir).filePath(pa.relPath);
        if (!writeJsonFileAndHash(abs, pa.payload, &sha, &wErr)) {
            out.errorMessage = wErr;
            return out;
        }
        assetsManifestArr.append(QJsonObject{
            {QStringLiteral("id"), pa.id},
            {QStringLiteral("path"), pa.relPath},
            {QStringLiteral("kind"), pa.kind},
            {QStringLiteral("sha256"), sha}
        });
    }

    QJsonObject manifest{
        {QStringLiteral("schema_version"), AiStandardsPackManager::kCurrentManifestSchemaVersion},
        {QStringLiteral("pack_id"), request.packId.trimmed()},
        {QStringLiteral("version"), request.version.trimmed()},
        {QStringLiteral("name"), prof.organizationName},
        {QStringLiteral("region"), request.region.trimmed().isEmpty() ? QStringLiteral("RU") : request.region.trimmed()},
        {QStringLiteral("dependencies"), QJsonArray()},
        {QStringLiteral("assets"), assetsManifestArr}
    };

    QString mSha, mErr;
    if (!writeJsonFileAndHash(QDir(packDir).filePath(QStringLiteral("manifest.json")), manifest, &mSha, &mErr)) {
        out.errorMessage = mErr;
        return out;
    }

    // 5. Validate via AiStandardsPackManager::validatePackDirectory & optionally activateInitialSnapshot
    out.packDirectory = packDir;
    out.drawingProfile = prof;
    out.cadRules = cadRules;
    out.docxRules = docxRules;
    out.xlsxRules = xlsxRules;
    out.validation = AiStandardsPackManager::validatePackDirectory(packDir);
    if (!out.validation.ok) {
        out.errorMessage = QStringLiteral("Generated pack failed validation (%1): %2")
            .arg(out.validation.errorCodeString, out.validation.errorMessage);
        return out;
    }

    if (request.activateSnapshot) {
        AiStandardsPackManager mgr(request.repositoryRoot);
        out.activation = mgr.activateInitialSnapshot({AiStandardsPackSelection{request.packId.trimmed(), request.version.trimmed()}});
        if (!out.activation.ok) {
            out.errorMessage = QStringLiteral("Pack validated but snapshot activation failed (%1): %2")
                .arg(out.activation.errorCodeString, out.activation.errorMessage);
            return out;
        }
    }

    out.summary = QJsonObject{
        {QStringLiteral("pack_id"), request.packId},
        {QStringLiteral("version"), request.version},
        {QStringLiteral("fingerprint_sha256"), out.validation.descriptor.fingerprintSha256},
        {QStringLiteral("dwg_samples"), request.dwgSamples.size()},
        {QStringLiteral("docx_samples"), request.docxSamples.size()},
        {QStringLiteral("xlsx_samples"), request.xlsxSamples.size()}
    };
    out.ok = true;
    return out;
}

AiOrgAuditResult AiOrgTemplateExtractor::auditAgainstOrgPack(const QString& filePath,
                                                             const AiStandardsPackDescriptor& packDescriptor)
{
    AiOrgAuditResult res;
    res.filePath = filePath;
    res.packId = packDescriptor.packId;
    res.packVersion = packDescriptor.version;

    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        res.errorMessage = QStringLiteral("Target file does not exist: %1").arg(filePath);
        return res;
    }
    const QString ext = fi.suffix().toLower();

    // ---- 1. DWG / DXF Audit ----
    if (ext == QStringLiteral("dwg") || ext == QStringLiteral("dxf")) {
        res.fileType = QStringLiteral("dwg");
        const QString rulesPath = findPackAssetPath(packDescriptor, QStringLiteral("cad_rules.json"));
        QJsonObject rules;
        if (rulesPath.isEmpty() || !readJsonFile(rulesPath, &rules)) {
            res.errorMessage = QStringLiteral("Standards pack '%1' has no cad_rules.json asset.").arg(packDescriptor.packId);
            return res;
        }
        if (!rules.value(QStringLiteral("enabled")).toBool()) {
            res.ok = true;
            res.compliant = true;
            return res;
        }

        const QJsonObject dwgRes = AiDwgEngine::extractDwgTemplate(QJsonObject{{QStringLiteral("file_path"), filePath}});
        if (!dwgRes.value(QStringLiteral("ok")).toBool()) {
            res.errorMessage = dwgRes.value(QStringLiteral("error")).toString();
            return res;
        }
        const QJsonObject cur = dwgRes.value(QStringLiteral("result")).toObject();

        // Allowed layers check (case-insensitive, ignore system layers 0 & Defpoints)
        QSet<QString> allowedLayers;
        allowedLayers.insert(QStringLiteral("0"));
        allowedLayers.insert(QStringLiteral("defpoints"));
        for (const QJsonValue& v : rules.value(QStringLiteral("allowed_layers")).toArray()) {
            allowedLayers.insert(v.toString().trimmed().toLower());
        }
        for (const QJsonValue& lv : cur.value(QStringLiteral("layers")).toArray()) {
            const QJsonObject lo = lv.toObject();
            const QString lname = lo.value(QStringLiteral("name")).toString().trimmed();
            const int entCount = lo.value(QStringLiteral("entity_count")).toInt(0);
            if (entCount > 0 && !allowedLayers.contains(lname.toLower())) {
                res.violations.append(AiOrgAuditViolation{
                    QStringLiteral("unauthorized_layer"),
                    QStringLiteral("error"),
                    QStringLiteral("Layer '%1' (%2 entities) is not in organization standard layers.").arg(lname).arg(entCount),
                    QJsonObject{{QStringLiteral("layer"), lname}, {QStringLiteral("entity_count"), entCount}}
                });
            }
        }

        // Allowed text styles check
        QSet<QString> allowedStyles;
        allowedStyles.insert(QStringLiteral("standard"));
        for (const QJsonValue& v : rules.value(QStringLiteral("allowed_text_styles")).toArray()) {
            allowedStyles.insert(v.toString().trimmed().toLower());
        }
        for (const QJsonValue& tv : cur.value(QStringLiteral("text_styles")).toArray()) {
            const QString tname = tv.toObject().value(QStringLiteral("name")).toString().trimmed();
            if (!tname.isEmpty() && !allowedStyles.contains(tname.toLower())) {
                res.violations.append(AiOrgAuditViolation{
                    QStringLiteral("unauthorized_text_style"),
                    QStringLiteral("warning"),
                    QStringLiteral("Text style '%1' is not approved by organization standard.").arg(tname),
                    QJsonObject{{QStringLiteral("text_style"), tname}}
                });
            }
        }

        // Title block & required stamp attributes check
        if (rules.value(QStringLiteral("require_title_block")).toBool()) {
            const QJsonArray curTbs = cur.value(QStringLiteral("title_blocks")).toArray();
            if (curTbs.isEmpty()) {
                res.violations.append(AiOrgAuditViolation{
                    QStringLiteral("missing_title_block"),
                    QStringLiteral("error"),
                    QStringLiteral("Drawing has no recognized organization title block / frame."),
                    QJsonObject{}
                });
            } else {
                QSet<QString> presentTags;
                for (const QJsonValue& tbv : curTbs) {
                    for (const QJsonValue& av : tbv.toObject().value(QStringLiteral("attribute_tags")).toArray()) {
                        presentTags.insert(av.toString().trimmed().toUpper());
                    }
                }
                for (const QJsonValue& rv : rules.value(QStringLiteral("required_stamp_tags")).toArray()) {
                    const QString reqTag = rv.toString().trimmed();
                    if (!reqTag.isEmpty() && !presentTags.contains(reqTag.toUpper())) {
                        res.violations.append(AiOrgAuditViolation{
                            QStringLiteral("missing_stamp_attribute"),
                            QStringLiteral("error"),
                            QStringLiteral("Required title block attribute '%1' is missing.").arg(reqTag),
                            QJsonObject{{QStringLiteral("attribute"), reqTag}}
                        });
                    }
                }
            }
        }

        res.ok = true;
        res.compliant = std::none_of(res.violations.cbegin(), res.violations.cend(), [](const AiOrgAuditViolation& v) {
            return v.severity == QStringLiteral("error");
        });
        return res;
    }

    // ---- 2. DOCX Audit ----
    if (ext == QStringLiteral("docx")) {
        res.fileType = QStringLiteral("docx");
        const QString rulesPath = findPackAssetPath(packDescriptor, QStringLiteral("docx_rules.json"));
        QJsonObject rules;
        if (rulesPath.isEmpty() || !readJsonFile(rulesPath, &rules)) {
            res.errorMessage = QStringLiteral("Standards pack '%1' has no docx_rules.json asset.").arg(packDescriptor.packId);
            return res;
        }
        if (!rules.value(QStringLiteral("enabled")).toBool()) {
            res.ok = true;
            res.compliant = true;
            return res;
        }

        const DocxExtractedTraits tr = inspectDocxTraits(filePath);
        if (!tr.ok) {
            res.errorMessage = tr.error;
            return res;
        }

        if (rules.value(QStringLiteral("has_margins")).toBool() && tr.hasMargins) {
            auto checkMargin = [&](const QString& side, double got, double expected) {
                if (std::fabs(got - expected) > 2.5) {
                    res.violations.append(AiOrgAuditViolation{
                        QStringLiteral("page_margin_mismatch"),
                        QStringLiteral("error"),
                        QStringLiteral("DOCX %1 margin is %2 mm (org standard: %3 mm).").arg(side).arg(round2(got)).arg(round2(expected)),
                        QJsonObject{{QStringLiteral("side"), side}, {QStringLiteral("actual_mm"), round2(got)}, {QStringLiteral("expected_mm"), round2(expected)}}
                    });
                }
            };
            checkMargin(QStringLiteral("left"), tr.marginLeftMm, rules.value(QStringLiteral("margin_left_mm")).toDouble(20.0));
            checkMargin(QStringLiteral("right"), tr.marginRightMm, rules.value(QStringLiteral("margin_right_mm")).toDouble(10.0));
            checkMargin(QStringLiteral("top"), tr.marginTopMm, rules.value(QStringLiteral("margin_top_mm")).toDouble(20.0));
            checkMargin(QStringLiteral("bottom"), tr.marginBottomMm, rules.value(QStringLiteral("margin_bottom_mm")).toDouble(20.0));
        }

        QSet<QString> allowedFonts;
        for (const QJsonValue& fv : rules.value(QStringLiteral("allowed_fonts")).toArray()) {
            allowedFonts.insert(fv.toString().trimmed().toLower());
        }
        if (!allowedFonts.isEmpty()) {
            for (const QString& fn : tr.fonts) {
                if (!allowedFonts.contains(fn.trimmed().toLower())) {
                    res.violations.append(AiOrgAuditViolation{
                        QStringLiteral("unauthorized_font"),
                        QStringLiteral("error"),
                        QStringLiteral("DOCX uses unapproved font '%1'.").arg(fn),
                        QJsonObject{{QStringLiteral("font"), fn}}
                    });
                }
            }
        }

        if (rules.value(QStringLiteral("require_header_or_footer")).toBool() && !tr.hasHeaderOrFooter) {
            res.violations.append(AiOrgAuditViolation{
                QStringLiteral("missing_stamp_attribute"),
                QStringLiteral("error"),
                QStringLiteral("DOCX is missing required corporate headers/footers or stamp frame."),
                QJsonObject{}
            });
        }

        res.ok = true;
        res.compliant = std::none_of(res.violations.cbegin(), res.violations.cend(), [](const AiOrgAuditViolation& v) {
            return v.severity == QStringLiteral("error");
        });
        return res;
    }

    // ---- 3. XLSX Audit ----
    if (ext == QStringLiteral("xlsx")) {
        res.fileType = QStringLiteral("xlsx");
        const QString rulesPath = findPackAssetPath(packDescriptor, QStringLiteral("xlsx_rules.json"));
        QJsonObject rules;
        if (rulesPath.isEmpty() || !readJsonFile(rulesPath, &rules)) {
            res.errorMessage = QStringLiteral("Standards pack '%1' has no xlsx_rules.json asset.").arg(packDescriptor.packId);
            return res;
        }
        if (!rules.value(QStringLiteral("enabled")).toBool()) {
            res.ok = true;
            res.compliant = true;
            return res;
        }

        const XlsxExtractedTraits tr = inspectXlsxTraits(filePath);
        if (!tr.ok) {
            res.errorMessage = tr.error;
            return res;
        }

        QSet<QString> presentCols;
        for (const QString& c : tr.headerColumns) presentCols.insert(c.trimmed().toLower());
        for (const QJsonValue& rv : rules.value(QStringLiteral("required_columns")).toArray()) {
            const QString reqCol = rv.toString().trimmed();
            if (!reqCol.isEmpty() && !presentCols.contains(reqCol.toLower())) {
                res.violations.append(AiOrgAuditViolation{
                    QStringLiteral("missing_required_column"),
                    QStringLiteral("error"),
                    QStringLiteral("Required specification column '%1' is missing from XLSX.").arg(reqCol),
                    QJsonObject{{QStringLiteral("column"), reqCol}}
                });
            }
        }

        QSet<QString> allowedFonts;
        for (const QJsonValue& fv : rules.value(QStringLiteral("allowed_fonts")).toArray()) {
            allowedFonts.insert(fv.toString().trimmed().toLower());
        }
        if (!allowedFonts.isEmpty()) {
            for (const QString& fn : tr.fonts) {
                if (!allowedFonts.contains(fn.trimmed().toLower())) {
                    res.violations.append(AiOrgAuditViolation{
                        QStringLiteral("unauthorized_font"),
                        QStringLiteral("error"),
                        QStringLiteral("XLSX uses unapproved font '%1'.").arg(fn),
                        QJsonObject{{QStringLiteral("font"), fn}}
                    });
                }
            }
        }

        res.ok = true;
        res.compliant = std::none_of(res.violations.cbegin(), res.violations.cend(), [](const AiOrgAuditViolation& v) {
            return v.severity == QStringLiteral("error");
        });
        return res;
    }

    res.errorMessage = QStringLiteral("Unsupported file extension '.%1' for org standards audit (expected dwg/dxf/docx/xlsx).").arg(ext);
    return res;
}
