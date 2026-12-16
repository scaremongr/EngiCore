#include "AiWordTemplateGenerator.h"

#include "AiCadOfficeEngine.h"
#include "AiToolCancellation.h"
#include "AiWordSchemaAndIds.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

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

QString expandTemplatePlaceholders(const QString &input,
                                   const QHash<QString, QString> &values,
                                   QStringList &missingOut)
{
    static const QRegularExpression kPhRe(QStringLiteral("\\{\\{\\s*([A-Za-z0-9_\\.\\-]+)\\s*\\}\\}"));
    QString out;
    out.reserve(input.size() + 32);
    int last = 0;
    auto it = kPhRe.globalMatch(input);
    while (it.hasNext()) {
        const auto m = it.next();
        out.append(input.mid(last, m.capturedStart() - last));
        const QString key = m.captured(1);
        const QString val = values.value(key);
        if (!values.contains(key) || val.trimmed().isEmpty()) {
            if (!missingOut.contains(key)) missingOut.append(key);
            out.append(m.captured(0));
        } else {
            out.append(val);
        }
        last = m.capturedEnd();
    }
    out.append(input.mid(last));
    return out;
}

void pageDimsTwips(const QString &paperSize, bool landscape, int &wTwipsOut, int &hTwipsOut)
{
    const bool isA3 = (paperSize.trimmed().compare(QStringLiteral("A3"), Qt::CaseInsensitive) == 0);
    // ISO 216 dimensions in twips (1 mm = 56.6929 twips): A4 = 210x297 -> 11906x16838, A3 = 297x420 -> 16838x23811
    int w = isA3 ? 16838 : 11906;
    int h = isA3 ? 23811 : 16838;
    if (landscape && w < h) std::swap(w, h);
    if (!landscape && w > h) std::swap(w, h);
    wTwipsOut = w;
    hTwipsOut = h;
}

QString buildDrawingRunXml(int docPrId, const QString &rId, const QString &nameAttr)
{
    return QStringLiteral(
        "<w:r><w:drawing>"
        "<wp:inline distT=\"0\" distB=\"0\" distL=\"0\" distR=\"0\" "
        "xmlns:wp=\"http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing\">"
        "<wp:extent cx=\"2286000\" cy=\"1371600\"/>"
        "<wp:docPr id=\"%1\" name=\"%2\"/>"
        "<a:graphic xmlns:a=\"http://schemas.openxmlformats.org/drawingml/2006/main\">"
        "<a:graphicData uri=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:pic xmlns:pic=\"http://schemas.openxmlformats.org/drawingml/2006/picture\">"
        "<pic:nvPicPr><pic:cNvPr id=\"%1\" name=\"%2\"/><pic:cNvPicPr/></pic:nvPicPr>"
        "<pic:blipFill><a:blip r:embed=\"%3\" xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\"/><a:stretch><a:fillRect/></a:stretch></pic:blipFill>"
        "<pic:spPr><a:xfrm><a:off x=\"0\" y=\"0\"/><a:ext cx=\"2286000\" cy=\"1371600\"/></a:xfrm><a:prstGeom prst=\"rect\"><a:avLst/></a:prstGeom></pic:spPr>"
        "</pic:pic></a:graphicData></a:graphic></wp:inline></w:drawing></w:r>")
        .arg(docPrId)
        .arg(xmlEsc(nameAttr), xmlEsc(rId));
}

QString buildStylesXml()
{
    return QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:styles xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:docDefaults><w:rPrDefault><w:rPr><w:rFonts w:ascii=\"Times New Roman\" w:hAnsi=\"Times New Roman\" w:cs=\"Times New Roman\"/><w:sz w:val=\"24\"/></w:rPr></w:rPrDefault></w:docDefaults>"
        "<w:style w:type=\"paragraph\" w:default=\"1\" w:styleId=\"Normal\"><w:name w:val=\"Normal\"/></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading1\"><w:name w:val=\"heading 1\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/><w:pPr><w:outlineLvl w:val=\"0\"/></w:pPr><w:rPr><w:b/><w:sz w:val=\"32\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading2\"><w:name w:val=\"heading 2\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/><w:pPr><w:outlineLvl w:val=\"1\"/></w:pPr><w:rPr><w:b/><w:sz w:val=\"28\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Heading3\"><w:name w:val=\"heading 3\"/><w:basedOn w:val=\"Normal\"/><w:next w:val=\"Normal\"/><w:pPr><w:outlineLvl w:val=\"2\"/></w:pPr><w:rPr><w:b/><w:sz w:val=\"24\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"Caption\"><w:name w:val=\"caption\"/><w:basedOn w:val=\"Normal\"/><w:rPr><w:i/><w:sz w:val=\"20\"/></w:rPr></w:style>"
        "<w:style w:type=\"paragraph\" w:styleId=\"ListParagraph\"><w:name w:val=\"List Paragraph\"/><w:basedOn w:val=\"Normal\"/></w:style>"
        "</w:styles>");
}

QString buildNumberingXml()
{
    return QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:numbering xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
        "<w:abstractNum w:abstractNumId=\"1\">"
        "<w:multiLevelType w:val=\"multilevel\"/>"
        "<w:lvl w:ilvl=\"0\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%1.\"/><w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"720\" w:hanging=\"360\"/></w:pPr></w:lvl>"
        "<w:lvl w:ilvl=\"1\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%1.%2.\"/><w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"1440\" w:hanging=\"360\"/></w:pPr></w:lvl>"
        "<w:lvl w:ilvl=\"2\"><w:start w:val=\"1\"/><w:numFmt w:val=\"decimal\"/><w:lvlText w:val=\"%1.%2.%3.\"/><w:lvlJc w:val=\"left\"/><w:pPr><w:ind w:left=\"2160\" w:hanging=\"360\"/></w:pPr></w:lvl>"
        "</w:abstractNum>"
        "<w:num w:numId=\"1\"><w:abstractNumId w:val=\"1\"/></w:num>"
        "</w:numbering>");
}

} // namespace

QJsonObject AiWordComplexObjectCoverage::toJson() const
{
    return QJsonObject{
        {QStringLiteral("kind"), kind},
        {QStringLiteral("ooxml_part"), ooxmlPart},
        {QStringLiteral("can_read"), canRead},
        {QStringLiteral("can_preserve_on_transfer"), canPreserveOnTransfer},
        {QStringLiteral("can_edit_in_place"), canEditInPlace},
        {QStringLiteral("read_behavior"), readBehavior},
        {QStringLiteral("transfer_policy"), transferPolicy},
        {QStringLiteral("edit_policy"), editPolicy}
    };
}

QJsonObject AiWordTemplateResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("sections_count"), sectionsCount},
        {QStringLiteral("numbering_levels_used"), numberingLevelsUsed},
        {QStringLiteral("bookmarks_created"), bookmarksCreated},
        {QStringLiteral("cross_refs_created"), crossRefsCreated},
        {QStringLiteral("external_links_created"), externalLinksCreated},
        {QStringLiteral("images_embedded"), imagesEmbedded},
        {QStringLiteral("fields_require_recalc"), fieldsRequireRecalc},
        {QStringLiteral("field_recalc_notice"), fieldRecalcNotice},
        {QStringLiteral("missing_required_fields"), QJsonArray::fromStringList(missingRequiredFields)},
        {QStringLiteral("package_audit"), packageAudit.toJson()},
        {QStringLiteral("error"), error}
    };
}

QJsonArray AiWordTemplateGenerator::complexObjectCoverageMatrixJson()
{
    const QList<AiWordComplexObjectCoverage> rows = {
        {
            QStringLiteral("OMML"),
            QStringLiteral("m:oMath / m:oMathPara in word/document.xml"),
            true, true, false,
            QStringLiteral("Линейная проекция формулы извлекается в AiWordDocumentModel с пометкой hasMath."),
            QStringLiteral("Переносится только при сохранении XML-узла целиком без перенумерации внутренних связей."),
            QStringLiteral("Прямое редактирование формулы внутри OMML не выполняется (защищённая граница в AiWordEditEngine).")
        },
        {
            QStringLiteral("Chart"),
            QStringLiteral("word/charts/chart*.xml + embedded xlsx"),
            false, false, false,
            QStringLiteral("Фиксируется в packageAudit.unsupportedFeatures; содержимое диаграммы не интерпретируется."),
            QStringLiteral("Автоматическое слияние между пакетами запрещено до ручной проверки."),
            QStringLiteral("Не изменяется; при наличии диаграммы выдаётся ограничение.")
        },
        {
            QStringLiteral("OLE"),
            QStringLiteral("word/embeddings/*.bin / *.xlsx / *.docx"),
            false, true, false,
            QStringLiteral("Фиксируется как unsupportedFeature с сохранением бинарного контейнера без распаковки."),
            QStringLiteral("Допускается только неизменённое сохранение при локальной правке текста; слияние в OFF09 отклоняется."),
            QStringLiteral("Прямая правка OLE-вложений запрещена.")
        }
    };
    QJsonArray arr;
    for (const AiWordComplexObjectCoverage &c : rows) arr.append(c.toJson());
    return arr;
}

bool AiWordTemplateGenerator::generateFromTemplate(const AiWordTemplateRequest &req,
                                                 AiWordTemplateResult &resOut)
{
    resOut = AiWordTemplateResult{};
    resOut.outputPath = req.outputPath;

    if (AiToolCancellation::isCancelled()) {
        resOut.error = QStringLiteral("Генерация документа по шаблону отменена пользователем.");
        return false;
    }

    if (req.outputPath.trimmed().isEmpty()) {
        resOut.error = QStringLiteral("Не указан outputPath для генерации документа.");
        return false;
    }
    if (QFileInfo::exists(req.outputPath) && !req.overwriteDest) {
        resOut.error = QStringLiteral("Целевой файл уже существует и overwriteDest=false: %1").arg(req.outputPath);
        return false;
    }
    if (req.sections.isEmpty()) {
        resOut.error = QStringLiteral("Шаблон должен содержать хотя бы одну секцию.");
        return false;
    }

    // 1. Validate required fields upfront & substitute placeholders across title/stamp/sections
    for (const QString &rk : req.requiredFields) {
        if (!req.fieldValues.contains(rk) || req.fieldValues.value(rk).trimmed().isEmpty()) {
            resOut.missingRequiredFields.append(rk);
        }
    }

    const QString titleResolved = expandTemplatePlaceholders(req.title, req.fieldValues, resOut.missingRequiredFields);
    const QString codeResolved = expandTemplatePlaceholders(req.stampCode, req.fieldValues, resOut.missingRequiredFields);
    const QString projResolved = expandTemplatePlaceholders(req.projectName, req.fieldValues, resOut.missingRequiredFields);

    QList<AiWordTemplateSectionSpec> resolvedSections = req.sections;
    for (AiWordTemplateSectionSpec &sec : resolvedSections) {
        sec.headerText = expandTemplatePlaceholders(sec.headerText, req.fieldValues, resOut.missingRequiredFields);
        sec.footerText = expandTemplatePlaceholders(sec.footerText, req.fieldValues, resOut.missingRequiredFields);
        for (AiWordTemplateBlock &blk : sec.blocks) {
            blk.text = expandTemplatePlaceholders(blk.text, req.fieldValues, resOut.missingRequiredFields);
            blk.url = expandTemplatePlaceholders(blk.url, req.fieldValues, resOut.missingRequiredFields);
        }
    }

    if (!resOut.missingRequiredFields.isEmpty()) {
        resOut.error = QStringLiteral("Не заполнены обязательные поля шаблона: %1")
                           .arg(resOut.missingRequiredFields.join(QStringLiteral(", ")));
        return false;
    }

    // 2. Build OOXML parts
    QList<QPair<QString, QByteArray>> zipEntries;
    QStringList overrideOverrides;
    QStringList docRelsXml;
    int nextRelNum = 1;
    int nextHeaderNum = 1;
    int nextFooterNum = 1;
    int nextImageNum = 1;
    AiOoxmlIdAllocator idAlloc;

    QString bodyXml;
    if (!titleResolved.trimmed().isEmpty()) {
        bodyXml += QStringLiteral("<w:p><w:pPr><w:pStyle w:val=\"Heading1\"/></w:pPr>"
                                  "<w:r><w:t xml:space=\"preserve\">%1</w:t></w:r></w:p>")
                       .arg(xmlEsc(titleResolved));
    }

    QSet<int> usedListLevels;
    QSet<QString> imageExtsUsed;
    bool anyFieldNeedingRecalc = false;

    for (int sIdx = 0; sIdx < resolvedSections.size(); ++sIdx) {
        const AiWordTemplateSectionSpec &sec = resolvedSections.at(sIdx);
        QString hdrRid;
        QString ftrRid;

        if (!sec.headerText.trimmed().isEmpty()) {
            const int hn = nextHeaderNum++;
            const QString part = QStringLiteral("word/header%1.xml").arg(hn);
            const QString relId = QStringLiteral("rId%1").arg(nextRelNum++);
            hdrRid = relId;
            const QString hXml = QStringLiteral(
                "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                "<w:hdr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                "<w:p><w:r><w:t xml:space=\"preserve\">%1</w:t></w:r></w:p></w:hdr>")
                .arg(xmlEsc(sec.headerText));
            zipEntries.append({part, hXml.toUtf8()});
            overrideOverrides.append(QStringLiteral(
                "<Override PartName=\"/%1\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.header+xml\"/>").arg(part));
            docRelsXml.append(QStringLiteral(
                "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/header\" Target=\"header%2.xml\"/>")
                .arg(relId).arg(hn));
        }

        if (!sec.footerText.trimmed().isEmpty()) {
            const int fn = nextFooterNum++;
            const QString part = QStringLiteral("word/footer%1.xml").arg(fn);
            const QString relId = QStringLiteral("rId%1").arg(nextRelNum++);
            ftrRid = relId;
            const QString fXml = QStringLiteral(
                "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
                "<w:ftr xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                "<w:p><w:r><w:t xml:space=\"preserve\">%1</w:t></w:r>"
                "<w:r><w:t xml:space=\"preserve\"> · </w:t></w:r>"
                "<w:r><w:fldChar w:fldCharType=\"begin\" w:dirty=\"true\"/></w:r>"
                "<w:r><w:instrText xml:space=\"preserve\"> PAGE </w:instrText></w:r>"
                "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>"
                "<w:r><w:t>1</w:t></w:r>"
                "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r>"
                "</w:p></w:ftr>")
                .arg(xmlEsc(sec.footerText));
            anyFieldNeedingRecalc = true;
            zipEntries.append({part, fXml.toUtf8()});
            overrideOverrides.append(QStringLiteral(
                "<Override PartName=\"/%1\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.footer+xml\"/>").arg(part));
            docRelsXml.append(QStringLiteral(
                "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/footer\" Target=\"footer%2.xml\"/>")
                .arg(relId).arg(fn));
        }

        for (const AiWordTemplateBlock &blk : sec.blocks) {
            switch (blk.kind) {
            case AiWordTemplateBlock::Kind::Heading: {
                const int lvl = qBound(1, blk.headingLevel, 3);
                if (!blk.bookmarkName.trimmed().isEmpty()) {
                    const qint64 bmId = idAlloc.nextBookmarkId();
                    bodyXml += QStringLiteral(
                        "<w:p><w:pPr><w:pStyle w:val=\"Heading%1\"/></w:pPr>"
                        "<w:bookmarkStart w:id=\"%2\" w:name=\"%3\"/>"
                        "<w:r><w:t xml:space=\"preserve\">%4</w:t></w:r>"
                        "<w:bookmarkEnd w:id=\"%2\"/></w:p>")
                        .arg(lvl).arg(bmId).arg(xmlEsc(blk.bookmarkName), xmlEsc(blk.text));
                    ++resOut.bookmarksCreated;
                } else {
                    bodyXml += QStringLiteral(
                        "<w:p><w:pPr><w:pStyle w:val=\"Heading%1\"/></w:pPr>"
                        "<w:r><w:t xml:space=\"preserve\">%2</w:t></w:r></w:p>")
                        .arg(lvl).arg(xmlEsc(blk.text));
                }
                break;
            }
            case AiWordTemplateBlock::Kind::Paragraph: {
                bodyXml += QStringLiteral(
                    "<w:p><w:r><w:t xml:space=\"preserve\">%1</w:t></w:r></w:p>")
                    .arg(xmlEsc(blk.text));
                break;
            }
            case AiWordTemplateBlock::Kind::ListItem: {
                const int lvl = qBound(0, blk.listLevel, 2);
                usedListLevels.insert(lvl);
                bodyXml += QStringLiteral(
                    "<w:p><w:pPr><w:pStyle w:val=\"ListParagraph\"/>"
                    "<w:numPr><w:ilvl w:val=\"%1\"/><w:numId w:val=\"1\"/></w:numPr></w:pPr>"
                    "<w:r><w:t xml:space=\"preserve\">%2</w:t></w:r></w:p>")
                    .arg(lvl).arg(xmlEsc(blk.text));
                break;
            }
            case AiWordTemplateBlock::Kind::TocField: {
                anyFieldNeedingRecalc = true;
                const QString placeholder = blk.text.trimmed().isEmpty()
                                                ? QStringLiteral("Обновите оглавление в Word")
                                                : blk.text.trimmed();
                bodyXml += QStringLiteral(
                    "<w:p>"
                    "<w:r><w:fldChar w:fldCharType=\"begin\" w:dirty=\"true\"/></w:r>"
                    "<w:r><w:instrText xml:space=\"preserve\"> TOC \\o \"1-3\" \\h \\z \\u </w:instrText></w:r>"
                    "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>"
                    "<w:r><w:t xml:space=\"preserve\">%1</w:t></w:r>"
                    "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r>"
                    "</w:p>")
                    .arg(xmlEsc(placeholder));
                break;
            }
            case AiWordTemplateBlock::Kind::Caption: {
                anyFieldNeedingRecalc = true;
                const QString label = blk.captionLabel.trimmed().isEmpty() ? QStringLiteral("Рисунок") : blk.captionLabel.trimmed();
                QString bmStart, bmEnd;
                if (!blk.bookmarkName.trimmed().isEmpty()) {
                    const qint64 bmId = idAlloc.nextBookmarkId();
                    bmStart = QStringLiteral("<w:bookmarkStart w:id=\"%1\" w:name=\"%2\"/>").arg(bmId).arg(xmlEsc(blk.bookmarkName));
                    bmEnd = QStringLiteral("<w:bookmarkEnd w:id=\"%1\"/>").arg(bmId);
                    ++resOut.bookmarksCreated;
                }
                bodyXml += QStringLiteral(
                    "<w:p><w:pPr><w:pStyle w:val=\"Caption\"/></w:pPr>"
                    "%1<w:r><w:t xml:space=\"preserve\">%2 </w:t></w:r>"
                    "<w:r><w:fldChar w:fldCharType=\"begin\" w:dirty=\"true\"/></w:r>"
                    "<w:r><w:instrText xml:space=\"preserve\"> SEQ %2 \\* ARABIC </w:instrText></w:r>"
                    "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>"
                    "<w:r><w:t>1</w:t></w:r>"
                    "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r>"
                    "<w:r><w:t xml:space=\"preserve\"> — %3</w:t></w:r>%4</w:p>")
                    .arg(bmStart, xmlEsc(label), xmlEsc(blk.text), bmEnd);
                break;
            }
            case AiWordTemplateBlock::Kind::CrossRef: {
                anyFieldNeedingRecalc = true;
                const QString prefix = blk.text.isEmpty() ? QString() : (xmlEsc(blk.text) + QStringLiteral(" "));
                const QString bm = blk.targetBookmark.trimmed();
                bodyXml += QStringLiteral(
                    "<w:p>%1"
                    "<w:r><w:fldChar w:fldCharType=\"begin\" w:dirty=\"true\"/></w:r>"
                    "<w:r><w:instrText xml:space=\"preserve\"> REF %2 \\h </w:instrText></w:r>"
                    "<w:r><w:fldChar w:fldCharType=\"separate\"/></w:r>"
                    "<w:r><w:t>[%2]</w:t></w:r>"
                    "<w:r><w:fldChar w:fldCharType=\"end\"/></w:r>"
                    "</w:p>")
                    .arg(prefix.isEmpty() ? QString() : QStringLiteral("<w:r><w:t xml:space=\"preserve\">%1</w:t></w:r>").arg(prefix),
                         xmlEsc(bm));
                ++resOut.crossRefsCreated;
                break;
            }
            case AiWordTemplateBlock::Kind::Hyperlink: {
                const QString relId = QStringLiteral("rId%1").arg(nextRelNum++);
                docRelsXml.append(QStringLiteral(
                    "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/hyperlink\" Target=\"%2\" TargetMode=\"External\"/>")
                    .arg(relId, xmlEsc(blk.url)));
                const QString label = blk.text.trimmed().isEmpty() ? blk.url : blk.text;
                bodyXml += QStringLiteral(
                    "<w:p><w:hyperlink r:id=\"%1\"><w:r><w:t xml:space=\"preserve\">%2</w:t></w:r></w:hyperlink></w:p>")
                    .arg(relId, xmlEsc(label));
                ++resOut.externalLinksCreated;
                break;
            }
            case AiWordTemplateBlock::Kind::Image: {
                QString ext = blk.imageExt.trimmed().toLower();
                if (ext != QLatin1String("jpg") && ext != QLatin1String("jpeg")) ext = QStringLiteral("png");
                imageExtsUsed.insert(ext);
                const int imgIdx = nextImageNum++;
                const QString relPath = QStringLiteral("media/image%1.%2").arg(imgIdx).arg(ext);
                const QString part = QStringLiteral("word/") + relPath;
                const QString relId = QStringLiteral("rId%1").arg(nextRelNum++);
                const int docPrId = static_cast<int>(idAlloc.nextDrawingId());
                zipEntries.append({part, blk.imageBytes});
                docRelsXml.append(QStringLiteral(
                    "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/image\" Target=\"%2\"/>")
                    .arg(relId, relPath));
                bodyXml += QStringLiteral("<w:p>%1</w:p>")
                               .arg(buildDrawingRunXml(docPrId, relId, QStringLiteral("Image%1").arg(imgIdx)));
                ++resOut.imagesEmbedded;
                break;
            }
            }
        }

        int pgW = 11906, pgH = 16838;
        pageDimsTwips(sec.paperSize, sec.landscape, pgW, pgH);
        const QString orientAttr = sec.landscape ? QStringLiteral(" w:orient=\"landscape\"") : QString();
        const QString sectInner = QStringLiteral("%1%2<w:pgSz w:w=\"%3\" w:h=\"%4\"%5/><w:pgMar w:top=\"1134\" w:right=\"850\" w:bottom=\"1134\" w:left=\"1134\"/>")
                                      .arg(hdrRid.isEmpty() ? QString() : QStringLiteral("<w:headerReference w:type=\"default\" r:id=\"%1\"/>").arg(hdrRid),
                                           ftrRid.isEmpty() ? QString() : QStringLiteral("<w:footerReference w:type=\"default\" r:id=\"%1\"/>").arg(ftrRid))
                                      .arg(pgW).arg(pgH).arg(orientAttr);
        if (sIdx + 1 < resolvedSections.size()) {
            bodyXml += QStringLiteral("<w:p><w:pPr><w:sectPr>%1</w:sectPr></w:pPr></w:p>").arg(sectInner);
        } else {
            bodyXml += QStringLiteral("<w:sectPr>%1</w:sectPr>").arg(sectInner);
        }
    }

    const QString stylesRelId = QStringLiteral("rId%1").arg(nextRelNum++);
    const QString numRelId = QStringLiteral("rId%1").arg(nextRelNum++);
    docRelsXml.append(QStringLiteral(
        "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>").arg(stylesRelId));
    docRelsXml.append(QStringLiteral(
        "<Relationship Id=\"%1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering\" Target=\"numbering.xml\"/>").arg(numRelId));

    QString mediaDefaults;
    if (imageExtsUsed.contains(QStringLiteral("png"))) {
        mediaDefaults += QStringLiteral("<Default Extension=\"png\" ContentType=\"image/png\"/>");
    }
    if (imageExtsUsed.contains(QStringLiteral("jpg")) || imageExtsUsed.contains(QStringLiteral("jpeg"))) {
        mediaDefaults += QStringLiteral("<Default Extension=\"jpg\" ContentType=\"image/jpeg\"/>");
        mediaDefaults += QStringLiteral("<Default Extension=\"jpeg\" ContentType=\"image/jpeg\"/>");
    }

    const QString contentTypesXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "%1"
        "<Override PartName=\"/word/document.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml\"/>"
        "<Override PartName=\"/word/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml\"/>"
        "<Override PartName=\"/word/numbering.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml\"/>"
        "<Override PartName=\"/docProps/custom.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.custom-properties+xml\"/>"
        "%2"
        "</Types>").arg(mediaDefaults, overrideOverrides.join(QString()));

    const QString rootRelsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
        "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"word/document.xml\"/>"
        "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/custom-properties\" Target=\"docProps/custom.xml\"/>"
        "</Relationships>");

    const QString docRelsStr = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">%1</Relationships>")
        .arg(docRelsXml.join(QString()));

    const QString documentXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\" "
        "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
        "<w:body>%1</w:body></w:document>").arg(bodyXml);

    const QString customPropsXml = QStringLiteral(
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
        "<Properties xmlns=\"http://schemas.openxmlformats.org/officeDocument/2006/custom-properties\" "
        "xmlns:vt=\"http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes\">"
        "<property fmtid=\"{D5CDD505-2E9C-101B-9397-08002B2CF9AE}\" pid=\"2\" name=\"code\"><vt:lpwstr>%1</vt:lpwstr></property>"
        "<property fmtid=\"{D5CDD505-2E9C-101B-9397-08002B2CF9AE}\" pid=\"3\" name=\"project_name\"><vt:lpwstr>%2</vt:lpwstr></property>"
        "<property fmtid=\"{D5CDD505-2E9C-101B-9397-08002B2CF9AE}\" pid=\"4\" name=\"include_gost_frame\"><vt:bool>%3</vt:bool></property>"
        "</Properties>").arg(xmlEsc(codeResolved), xmlEsc(projResolved), req.includeGostFrame ? QStringLiteral("true") : QStringLiteral("false"));

    zipEntries.append({QStringLiteral("[Content_Types].xml"), contentTypesXml.toUtf8()});
    zipEntries.append({QStringLiteral("_rels/.rels"), rootRelsXml.toUtf8()});
    zipEntries.append({QStringLiteral("word/_rels/document.xml.rels"), docRelsStr.toUtf8()});
    zipEntries.append({QStringLiteral("word/document.xml"), documentXml.toUtf8()});
    zipEntries.append({QStringLiteral("word/styles.xml"), buildStylesXml().toUtf8()});
    zipEntries.append({QStringLiteral("word/numbering.xml"), buildNumberingXml().toUtf8()});
    zipEntries.append({QStringLiteral("docProps/custom.xml"), customPropsXml.toUtf8()});

    QDir().mkpath(QFileInfo(req.outputPath).absolutePath());
    if (req.overwriteDest && QFileInfo::exists(req.outputPath)) QFile::remove(req.outputPath);
    if (!AiCadOfficeEngine::writeStoreZip(req.outputPath, zipEntries)) {
        resOut.error = QStringLiteral("Не удалось записать сгенерированный DOCX: %1").arg(req.outputPath);
        return false;
    }

    // Re-open & verify graph via AiOoxmlPackage
    AiOoxmlPackage pkg;
    QString openErr;
    if (!pkg.open(req.outputPath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) {
        resOut.error = openErr;
        return false;
    }
    resOut.packageAudit = pkg.audit();
    if (!resOut.packageAudit.ok) {
        resOut.error = QStringLiteral("Сгенерированный DOCX не прошёл аудит связей: %1")
                           .arg(resOut.packageAudit.errors.join(QStringLiteral("; ")));
        return false;
    }

    resOut.sectionsCount = resolvedSections.size();
    resOut.numberingLevelsUsed = usedListLevels.size();
    resOut.fieldsRequireRecalc = anyFieldNeedingRecalc;
    if (anyFieldNeedingRecalc) {
        resOut.fieldRecalcNotice = QStringLiteral(
            "Поля TOC/SEQ/REF/PAGE помечены w:dirty=\"true\" и требуют фактического пересчёта в Word или LibreOffice.");
    }
    resOut.ok = true;
    return true;
}

bool AiWordTemplateGenerator::replaceEmbeddedImage(const QString &docxPath,
                                                   const QString &outputPath,
                                                   const QString &mediaPartPath,
                                                   const QByteArray &newImageBytes,
                                                   bool overwriteDest,
                                                   AiOoxmlDraftCommitReport &reportOut,
                                                   QString *errOut)
{
    reportOut = AiOoxmlDraftCommitReport{};
    if (AiToolCancellation::isCancelled()) {
        if (errOut) *errOut = QStringLiteral("Замена изображения отменена пользователем.");
        return false;
    }
    if (newImageBytes.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Новые байты изображения пусты.");
        return false;
    }

    AiOoxmlPackage pkg;
    QString openErr;
    if (!pkg.open(docxPath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) {
        if (errOut) *errOut = openErr;
        return false;
    }
    const QString normPart = AiOoxmlPackage::normalizePartPath(mediaPartPath);
    if (!pkg.hasPart(normPart)) {
        if (errOut) *errOut = QStringLiteral("Часть изображения '%1' не найдена в пакете.").arg(normPart);
        return false;
    }

    QHash<QString, QByteArray> mods;
    mods.insert(normPart, newImageBytes);
    const QSet<QString> allowed{normPart};
    if (!pkg.commitDraftToFile(outputPath, mods, allowed, {}, false, overwriteDest, reportOut)) {
        if (errOut) *errOut = reportOut.error;
        return false;
    }
    return true;
}
