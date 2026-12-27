#include "AiDeliverableEngine.h"
#include "AiArchiveIndex.h"
#include "AiHostBridge.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiExcelProEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiReconciliationEngine.h"
#include "AiToolCancellation.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiVolumeReleaseAssembler.h"
#include "documents/AiWordSchemaAndIds.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>
#include <array>

namespace {

const std::array<quint32, 256> &ieeeCrc32Table()
{
    static const std::array<quint32, 256> kTable = []() {
        std::array<quint32, 256> t{};
        for (quint32 i = 0; i < 256; ++i) {
            quint32 c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[i] = c;
        }
        return t;
    }();
    return kTable;
}

quint32 updateIeeeCrc32(quint32 crc, const QByteArray &chunk)
{
    const auto &table = ieeeCrc32Table();
    const auto *bytes = reinterpret_cast<const unsigned char *>(chunk.constData());
    for (qsizetype i = 0; i < chunk.size(); ++i) {
        crc = table[(crc ^ bytes[i]) & 0xFFu] ^ (crc >> 8);
    }
    return crc;
}

QString sanitizeFileName(QString s)
{
    s.replace(QRegularExpression(QStringLiteral("[\\\\/:*?\"<>|]")), QStringLiteral("_"));
    s = s.simplified();
    if (s.size() > 64) s = s.left(64);
    return s.isEmpty() ? QStringLiteral("document") : s;
}

/// The project code as a whole word: "2024-15" is not found in "2024-150"; Latin look-alike letters count as Cyrillic.
bool containsCode(const QString &text, const QString &code)
{
    const auto fold = [](QString t) {
        static const QString latin = QStringLiteral("ABCEHKMOPTXY"), cyrillic = QStringLiteral("АВСЕНКМОРТХУ");
        t = t.toUpper();
        for (qsizetype i = 0; i < latin.size(); ++i) t.replace(latin.at(i), cyrillic.at(i));
        for (const char16_t dash : {u'\u2010', u'\u2011', u'\u2012', u'\u2013', u'\u2014', u'\u2212'}) t.replace(QChar(dash), QLatin1Char('-'));
        return t;
    };
    const QString t = fold(text), c = fold(code.trimmed());
    for (qsizetype at = t.indexOf(c); at >= 0; at = t.indexOf(c, at + 1)) {
        const qsizetype end = at + c.size();
        if ((at == 0 || !t.at(at - 1).isLetterOrNumber()) && (end >= t.size() || !t.at(end).isLetterOrNumber())) return true;
    }
    return false;
}

/// "\U+041A" of old DXF files as a letter.
QString decodeCadText(QString s)
{
    static const QRegularExpression re(QStringLiteral("\\\\U\\+([0-9A-F]{4})"), QRegularExpression::CaseInsensitiveOption);
    for (auto m = re.match(s); m.hasMatch(); m = re.match(s)) {
        s.replace(m.capturedStart(), m.capturedLength(), QString(QChar(char16_t(m.captured(1).toUShort(nullptr, 16)))));
    }
    return s;
}

/// Metres in one drawing unit by the $INSUNITS name; 0 when the drawing does not say.
double cadUnitToMeters(const QString &units)
{
    static const QHash<QString, double> map = {
        {QStringLiteral("millimeters"), 0.001}, {QStringLiteral("mm"), 0.001}, {QStringLiteral("centimeters"), 0.01}, {QStringLiteral("cm"), 0.01},
        {QStringLiteral("decimeters"), 0.1}, {QStringLiteral("meters"), 1.0}, {QStringLiteral("m"), 1.0}, {QStringLiteral("kilometers"), 1000.0},
        {QStringLiteral("inches"), 0.0254}, {QStringLiteral("inch"), 0.0254}, {QStringLiteral("feet"), 0.3048}, {QStringLiteral("foot"), 0.3048},
        {QStringLiteral("yards"), 0.9144}};
    return map.value(units.trimmed().toLower(), 0.0);
}

} // namespace

QJsonObject AiDeliverableEngine::makeOk(const QJsonValue &result)
{
    return QJsonObject{{"ok", true}, {"result", result}};
}

QJsonObject AiDeliverableEngine::makeError(const QString &message)
{
    return QJsonObject{{"ok", false}, {"error", message}};
}

QJsonObject AiDeliverableEngine::computeFileChecksums(const QString &filePath)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return QJsonObject{{"ok", false}, {"error", QStringLiteral("Не удалось открыть файл: %1").arg(filePath)}};
    }
    // Stream in 1 MB chunks to avoid OOM on large PDF/DWG deliverables
    QCryptographicHash md5Hash(QCryptographicHash::Md5);
    QCryptographicHash sha256Hash(QCryptographicHash::Sha256);
    quint32 crc = 0xFFFFFFFFu;
    constexpr qint64 kChunkSize = 1024 * 1024;
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(kChunkSize);
        if (chunk.isEmpty()) break;
        md5Hash.addData(chunk);
        sha256Hash.addData(chunk);
        crc = updateIeeeCrc32(crc, chunk);
    }
    crc ^= 0xFFFFFFFFu;

    const QString md5Hex = QString::fromLatin1(md5Hash.result().toHex()).toUpper();
    const QString sha256Hex = QString::fromLatin1(sha256Hash.result().toHex()).toUpper();
    const QString crcHex = QStringLiteral("%1").arg(crc, 8, 16, QChar('0')).toUpper();
    const QFileInfo fi(filePath);

    return QJsonObject{
        {"ok", true},
        {"file_path", fi.absoluteFilePath()},
        {"file_name", fi.fileName()},
        {"size_bytes", fi.size()},
        {"modified_at", fi.lastModified().toString(QStringLiteral("dd.MM.yyyy HH:mm:ss"))},
        {"md5", md5Hex},
        {"crc32", crcHex},
        {"sha256", sha256Hex}
    };
}

QJsonObject AiDeliverableEngine::generateIulDocx(const QJsonObject &args)
{
    const QJsonArray filesArr = args.value("files").toArray();
    if (filesArr.isEmpty()) {
        return makeError(QStringLiteral("Передайте массив files (пути к файлам или объекты {file_path, designation, title, version}) для формирования ИУЛ."));
    }

    AiWordStampFields stampFields;
    QString stampErr;
    if (!AiWordStampFields::resolveFromArgs(args, stampFields, &stampErr)) {
        return makeError(stampErr);
    }
    // Facts that were not given stay empty in the sheet: it is a certificate, so nothing in it may be a guess.
    const QString cipher = stampFields.code.isEmpty() ? args.value("designation").toString().trimmed() : stampFields.code;
    const QString iulCipher = cipher.isEmpty() || cipher.endsWith(QStringLiteral("-УЛ"), Qt::CaseInsensitive)
        ? cipher : (cipher + QStringLiteral("-УЛ"));
    const QString objectName = !stampFields.projectName.isEmpty()
        ? stampFields.projectName
        : args.value("title").toString().trimmed();
    const QString organization = args.value("organization").toString().trimmed();
    const QString stage = args.value("stage").toString().trimmed();
    const QString gip = args.value("gip").toString().trimmed();
    const QString developer = args.value("developer").toString().trimmed();
    const QString checker = args.value("checker").toString().trimmed();
    const QString normControl = args.value("norm_control").toString().trimmed();
    const QString rawHashAlgo = args.value("hash_algorithm").toString(QStringLiteral("MD5")).trimmed().toUpper();
    // Never mislabel MD5 under an unsupported algorithm name (e.g. "ГОСТ Р 34.11") on a legal ИУЛ!
    if (rawHashAlgo != QLatin1String("MD5") && rawHashAlgo != QLatin1String("CRC32") &&
        rawHashAlgo != QLatin1String("SHA256") && rawHashAlgo != QLatin1String("SHA-256")) {
        return makeError(QStringLiteral("Неподдерживаемый алгоритм контрольной суммы для ИУЛ: «%1». Поддерживаются: MD5, CRC32, SHA256.").arg(rawHashAlgo));
    }
    const QString hashAlgo = (rawHashAlgo == QLatin1String("SHA-256")) ? QStringLiteral("SHA256") : rawHashAlgo;

    QStringList unnamed, unversioned;
    QJsonArray iulRows;
    QJsonArray computedEntries;
    qint64 totalBytes = 0;

    int num = 1;
    for (const QJsonValue &fv : filesArr) {
        const QString fp = fv.isString() ? fv.toString().trimmed() : fv.toObject().value("file_path").toString().trimmed();
        const QString desig = fv.isObject() ? fv.toObject().value("designation").toString(cipher).trimmed() : cipher;
        const QString docTitle = fv.isObject() && !fv.toObject().value("title").toString().trimmed().isEmpty()
            ? fv.toObject().value("title").toString().trimmed()
            : QFileInfo(fp).completeBaseName();
        const QString ver = fv.isObject() ? fv.toObject().value("version").toVariant().toString().trimmed() : QString();
        const QString explicitDisplayName = fv.isObject()
            ? fv.toObject().value("display_name").toString().trimmed()
            : QString();

        const QJsonObject cs = computeFileChecksums(fp);
        if (!cs.value("ok").toBool()) {
            return makeError(cs.value("error").toString());
        }
        const qint64 sz = cs.value("size_bytes").toVariant().toLongLong();
        totalBytes += sz;
        const QString hashVal = (hashAlgo == QLatin1String("CRC32")) ? cs.value("crc32").toString()
                              : (hashAlgo == QLatin1String("SHA256") ? cs.value("sha256").toString()
                                                                     : cs.value("md5").toString());
        const QString shownFileName = !explicitDisplayName.isEmpty()
            ? explicitDisplayName
            : cs.value("file_name").toString();

        if (desig.isEmpty()) unnamed.append(shownFileName);
        if (ver.isEmpty()) unversioned.append(shownFileName);
        const QString crcLine = hashAlgo == QLatin1String("CRC32")
            ? QString() : QStringLiteral("\nCRC32: %1").arg(cs.value("crc32").toString());

        iulRows.append(QJsonArray{
            QString::number(num++),
            desig,
            docTitle,
            ver,
            shownFileName,
            hashAlgo + QStringLiteral(": ") + hashVal + crcLine,
            QStringLiteral("%1\n%2 байт").arg(cs.value("modified_at").toString()).arg(sz)
        });

        QJsonObject rec = cs;
        rec.insert("file_name", shownFileName);
        rec.insert("designation", desig);
        rec.insert("title", docTitle);
        rec.insert("version", ver);
        computedEntries.append(rec);
    }

    QString outputPath = args.value("output_path").toString().trimmed();
    if (outputPath.isEmpty()) {
        const QString outBaseDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, AiCadOfficeEngine::defaultTempDir());
        outputPath = QDir(outBaseDir).filePath(
            QStringLiteral("ИУЛ_%1_%2.docx").arg(sanitizeFileName(cipher.isEmpty() ? QStringLiteral("документы") : cipher), QUuid::createUuid().toString(QUuid::Id128).left(6)));
    }
    if (!outputPath.endsWith(QStringLiteral(".docx"), Qt::CaseInsensitive)) {
        outputPath += QStringLiteral(".docx");
    }

    // Build GOST 2.051 / Order 783/pr structured ИУЛ document using our native GOST R 21.101-2020 Word builder
    QJsonArray blocks;
    blocks.append(QJsonObject{
        {"type", "heading"}, {"level", 1}, {"align", "center"},
        {"text", QStringLiteral("ИНФОРМАЦИОННО-УДОСТОВЕРЯЮЩИЙ ЛИСТ (ИУЛ)")}
    });
    blocks.append(QJsonObject{
        {"type", "paragraph"}, {"align", "center"},
        {"text", QStringLiteral("к электронным документам в соответствии с ГОСТ 2.051 и Приказом Минстроя России № 783/пр")}
    });
    const auto shown = [](const QString &v) { return v.isEmpty() ? QStringLiteral("________") : v; };
    blocks.append(QJsonObject{
        {"type", "paragraph"},
        {"text", QStringLiteral("**Наименование объекта:** %1\n**Обозначение ИУЛ:** %2   **Стадия:** %3   **Дата формирования:** %4")
                     .arg(shown(objectName), shown(iulCipher), shown(stage), QDate::currentDate().toString(QStringLiteral("dd.MM.yyyy")))}
    });

    blocks.append(QJsonObject{
        {"type", "table"},
        {"headers", QJsonArray{
            QStringLiteral("№ п/п"),
            QStringLiteral("Обозначение документа"),
            QStringLiteral("Наименование документа"),
            QStringLiteral("Версия"),
            QStringLiteral("Имя файла"),
            hashAlgo == QLatin1String("CRC32") ? QStringLiteral("Контрольная сумма (CRC32)")
                                               : QStringLiteral("Контрольная сумма (%1 / CRC32)").arg(hashAlgo),
            QStringLiteral("Дата изменения и размер")
        }},
        {"rows", iulRows}
    });

    // Sign-off block per GOST 2.051 / 783/pr
    // The signing date is written by the person who signs.
    blocks.append(QJsonObject{
        {"type", "heading"}, {"level", 2},
        {"text", QStringLiteral("Сведения о лицах, осуществивших разработку, проверку и утверждение")}
    });
    blocks.append(QJsonObject{
        {"type", "table"},
        {"headers", QJsonArray{
            QStringLiteral("Характер работы"),
            QStringLiteral("Фамилия, И.О."),
            QStringLiteral("Подпись"),
            QStringLiteral("Дата подписания")
        }},
        {"rows", QJsonArray{
            QJsonArray{QStringLiteral("Разработал"), developer, QString(), QString()},
            QJsonArray{QStringLiteral("Проверил"), checker, QString(), QString()},
            QJsonArray{QStringLiteral("ГИП"), gip, QString(), QString()},
            QJsonArray{QStringLiteral("Н. контр."), normControl, QString(), QString()}
        }}
    });

    QJsonObject docArgs{
        {"output_path", outputPath},
        {"title", QStringLiteral("Информационно-удостоверяющий лист")},
        {"code", iulCipher},
        {"project_name", objectName},
        {"organization", organization},
        {"gip", gip},
        {"developer", developer},
        {"checker", checker},
        {"norm_control", normControl},
        {"stage", stage},
        {"include_gost_frame", true},
        {"blocks", blocks},
        {"also_export_pdf", args.value("also_export_pdf").toBool(false)}
    };
    if (args.contains("organization_logo_path")) {
        docArgs.insert("organization_logo_path", args.value("organization_logo_path"));
    }

    const QJsonObject buildRes = AiCadOfficeEngine::buildGostDocx(docArgs);
    if (!buildRes.value("ok").toBool()) {
        return buildRes;
    }

    QJsonObject out = buildRes.value("result").toObject();
    const QString finalPath = out.value("output_path").toString(outputPath);
    out.insert("output_path", finalPath);
    out.insert("file_path", finalPath);
    out.insert("file_name", QFileInfo(finalPath).fileName());
    if (out.contains("pdf_output_path") && !out.contains("pdf_path")) {
        out.insert("pdf_path", out.value("pdf_output_path").toString());
    }
    out.insert("iul_cipher", iulCipher);
    out.insert("files_certified", computedEntries.size());
    out.insert("total_certified_bytes", totalBytes);
    out.insert("checksums", computedEntries);

    QStringList missing;
    if (iulCipher.isEmpty()) missing << QStringLiteral("обозначение (cipher)");
    if (objectName.isEmpty()) missing << QStringLiteral("наименование объекта (object_name)");
    if (stage.isEmpty()) missing << QStringLiteral("стадия (stage)");
    if (developer.isEmpty()) missing << QStringLiteral("разработал (developer)");
    if (checker.isEmpty()) missing << QStringLiteral("проверил (checker)");
    if (gip.isEmpty()) missing << QStringLiteral("ГИП (gip)");
    if (normControl.isEmpty()) missing << QStringLiteral("нормоконтролёр (norm_control)");
    QJsonArray warnings = out.value("warnings").toArray();
    if (!missing.isEmpty()) {
        warnings.append(QStringLiteral("В ИУЛ оставлены пустыми: %1.").arg(missing.join(QStringLiteral(", "))));
    }
    if (!unnamed.isEmpty()) {
        warnings.append(QStringLiteral("Не указано обозначение документа (designation) для файлов: %1.").arg(unnamed.join(QStringLiteral(", "))));
    }
    if (!unversioned.isEmpty()) {
        warnings.append(QStringLiteral("Не указана версия (version) для файлов: %1.").arg(unversioned.join(QStringLiteral(", "))));
    }
    warnings.append(QStringLiteral("Подписи и даты подписания в ИУЛ не заполнены: их ставят подписывающие лица."));
    out.insert("warnings", warnings);
    return makeOk(out);
}

QJsonObject AiDeliverableEngine::assembleExpertiseBooklet(const QJsonObject &args)
{
    const QJsonArray sources = args.value("sources").toArray();
    if (sources.isEmpty()) {
        return makeError(QStringLiteral("Передайте массив sources (файлы Word/Excel/DWG/PDF/сканы) или plot_ids / project_id+section для сборки тома."));
    }

    const QString volumeTitle = args.value("title").toString(QStringLiteral("Том проектной документации")).trimmed();
    const QString cipher = args.value("cipher").toString(args.value("code").toString(QStringLiteral("ТОМ"))).trimmed();
    // Used in the ИУЛ, where a default name would be read as a fact
    const QString givenCipher = args.value("cipher").toString(args.value("code").toString()).trimmed();
    const QString objectName = args.value("object_name").toString(volumeTitle).trimmed();
    const bool mergeIntoSinglePdf = args.value("merge_pdf").toBool(true);
    const bool buildIul = args.value("generate_iul").toBool(true);
    const bool exportIulPdf = args.value("iul_to_pdf").toBool(false);
    const int dpi = qBound(96, args.value("dpi").toInt(150), 250);

    AiVolumeFrontMatterOptions front;
    front.titlePage = args.value("title_page").toBool(false);
    front.tableOfContents = args.value("table_of_contents").toBool(false);
    front.stampPageNumbers = args.value("stamp_page_numbers").toBool(false);
    front.pageNumberCorner = args.value("page_number_corner").toString();
    front.standardsProfile = args.value("standards_profile").toString(QStringLiteral("RU_GOST"));
    front.volumeTitle = volumeTitle;
    front.organization = args.value("organization").toString().trimmed();
    front.stage = args.value("stage").toString().trimmed();
    front.chiefEngineer = args.value("chief_engineer").toString(args.value("gip").toString()).trimmed();
    front.releaseYear = args.value("release_year").toVariant().toString().trimmed();
    if (front.any()) {
        QString frontErr;
        if (!front.normalize(&frontErr)) return makeError(frontErr);
        if (!mergeIntoSinglePdf) {
            return makeError(QStringLiteral("Титул, оглавление и сквозная нумерация доступны только при сборке в один PDF (merge_pdf=true)."));
        }
        if (!AiPdfDocumentReader::ensurePdfRuntime(&frontErr)) return makeError(frontErr);
    }

    QString outDir = args.value("output_dir").toString().trimmed();
    if (outDir.isEmpty()) {
        const QString outBaseDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, AiCadOfficeEngine::defaultTempDir());
        outDir = QDir(outBaseDir).filePath(
            QStringLiteral("booklet_%1_%2").arg(sanitizeFileName(cipher), QUuid::createUuid().toString(QUuid::Id128).left(6)));
    }
    QDir().mkpath(outDir);

    QJsonArray blockers;
    QJsonArray warnings;
    QJsonArray checks;
    QJsonArray pdfSourcesForMerge;
    QJsonArray convertedItems;
    QJsonArray iulFilesInput;

    constexpr qint64 kMaxOrder783FileBytes = 80LL * 1024LL * 1024LL; // 80 MB limit per Order 783/pr

    for (int i = 0; i < sources.size(); ++i) {
        const QJsonValue sv = sources.at(i);
        const QString srcPath = sv.isString() ? sv.toString().trimmed() : sv.toObject().value("file_path").toString().trimmed();
        const QString label = sv.isObject() && !sv.toObject().value("label").toString().trimmed().isEmpty()
            ? sv.toObject().value("label").toString().trimmed()
            : QFileInfo(srcPath).completeBaseName();
        const QString itemCipher = sv.isObject() ? sv.toObject().value("designation").toString(cipher).trimmed() : cipher;

        const QFileInfo fi(srcPath);
        if (!fi.exists() || !fi.isFile()) {
            blockers.append(QStringLiteral("Файл отсутствует: %1 (%2)").arg(label, srcPath));
            continue;
        }
        const QString ext = fi.suffix().toLower();
        QString pdfPath;
        bool convOk = false;
        QString convErr;

        if (ext == QLatin1String("pdf") || ext == QLatin1String("png") ||
            ext == QLatin1String("jpg") || ext == QLatin1String("jpeg") ||
            ext == QLatin1String("bmp") || ext == QLatin1String("tif") || ext == QLatin1String("tiff")) {
            pdfPath = srcPath;
            convOk = true;
        } else if (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf") ||
                   ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) {
            const QString dst = QDir(outDir).filePath(QStringLiteral("%1_%2.pdf").arg(i + 1, 2, 10, QChar('0')).arg(sanitizeFileName(label)));
            const QJsonObject cr = AiCadOfficeEngine::convertToPdf(QJsonObject{
                {"file_path", srcPath},
                {"output_path", dst},
                {"update_fields", true}
            });
            convOk = cr.value("ok").toBool();
            if (convOk) pdfPath = cr.value("result").toObject().value("output_path").toString(dst);
            else convErr = cr.value("error").toString();
        } else if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
            const QString dst = QDir(outDir).filePath(QStringLiteral("%1_%2.pdf").arg(i + 1, 2, 10, QChar('0')).arg(sanitizeFileName(label)));
            const QJsonObject cr = AiDwgEngine::renderDwgRegion(QJsonObject{
                {"file_path", srcPath},
                {"export_format", QStringLiteral("pdf")},
                {"output_path", dst},
                {"output_pdf", dst} // each sheet keeps the paper size stored in the drawing
            });
            convOk = cr.value("ok").toBool() && QFileInfo::exists(dst);
            if (convOk) {
                pdfPath = dst;
            } else {
                // Fallback to high-res PNG render if vector PDF was unavailable
                const QJsonObject pr = AiDwgEngine::renderDwgPreview(QJsonObject{{"file_path", srcPath}, {"max_layouts", 1}});
                if (pr.value("ok").toBool()) {
                    const QJsonArray imgs = pr.value("result").toObject().value("image_paths").toArray();
                    if (!imgs.isEmpty() && QFileInfo::exists(imgs.first().toString())) {
                        pdfPath = imgs.first().toString();
                        convOk = true;
                        warnings.append(QStringLiteral("Чертёж «%1» переведён в растровый лист (для векторного PDF нужен AiDwgCore).").arg(label));
                    }
                }
                if (!convOk) convErr = cr.value("error").toString(QStringLiteral("Ошибка конвертации DWG в PDF."));
            }
        } else {
            blockers.append(QStringLiteral("Файл «%1» в том не вошёл: формат .%2 не переводится в PDF. Приложите его в PDF.").arg(fi.fileName(), ext));
            continue;
        }

        if (!convOk || pdfPath.isEmpty()) {
            blockers.append(QStringLiteral("Не удалось конвертировать «%1» (%2) в PDF: %3").arg(label, fi.fileName(), convErr));
            continue;
        }

        // Check individual file size against 80 MB rule (Order 783/pr)
        const qint64 outSz = QFileInfo(pdfPath).size();
        if (outSz > kMaxOrder783FileBytes) {
            blockers.append(QStringLiteral("Файл «%1» превышает лимит 80 МБ Приказа 783/пр (%2 МБ).")
                                .arg(QFileInfo(pdfPath).fileName())
                                .arg(outSz / (1024.0 * 1024.0), 0, 'f', 1));
        }

        pdfSourcesForMerge.append(QJsonObject{{"file_path", pdfPath}, {"label", label}});
        convertedItems.append(QJsonObject{
            {"label", label},
            {"source_path", srcPath},
            {"pdf_path", pdfPath},
            {"designation", itemCipher},
            {"size_bytes", outSz}
        });
        if (!mergeIntoSinglePdf) {
            iulFilesInput.append(QJsonObject{{"file_path", pdfPath}, {"designation", itemCipher}, {"title", label}});
        }
    }

    if (pdfSourcesForMerge.isEmpty()) {
        return makeError(QStringLiteral("Ни один из исходных файлов не удалось подготовить для тома PDF. Ошибки: %1")
                             .arg(blockers.isEmpty() ? QStringLiteral("нет подходящих файлов") : blockers.first().toString()));
    }

    QString bookletPdfPath;
    QJsonObject bookletInspection;
    QJsonObject frontMatter;
    QJsonArray volumeContents;
    if (mergeIntoSinglePdf) {
        bookletPdfPath = args.value("output_pdf").toString().trimmed();
        if (bookletPdfPath.isEmpty()) {
            bookletPdfPath = QDir(outDir).filePath(QStringLiteral("%1_%2.pdf").arg(sanitizeFileName(cipher), sanitizeFileName(volumeTitle)));
        }
        // Title page, contents and numbers are completed in a private folder; only the finished
        // volume replaces the output file.
        QTemporaryDir stage;
        if (front.any() && !stage.isValid()) return makeError(QStringLiteral("Не удалось создать временный каталог сборки тома."));
        const QString mergedPath = front.any() ? stage.filePath(QStringLiteral("merged.pdf")) : bookletPdfPath;
        const auto merge = [&](const QJsonArray &sourcesToMerge) {
            return AiCadOfficeEngine::mergePdfFiles(QJsonObject{
                {"sources", sourcesToMerge},
                {"title", volumeTitle},
                {"dpi", dpi},
                {"output_path", mergedPath}
            });
        };
        const auto pagesAdded = [](const QJsonObject &mergeRes) {
            const QJsonObject r = mergeRes.value("result").toObject();
            QList<int> n;
            for (const QJsonValue &s : (r.contains("sources_detail") ? r.value("sources_detail") : r.value("sources")).toArray()) {
                n.append(s.toObject().value("pages_added").toInt());
            }
            return n;
        };
        QJsonObject mRes = merge(pdfSourcesForMerge);
        if (!mRes.value("ok").toBool()) {
            return makeError(QStringLiteral("Ошибка сшивки PDF-тома: %1").arg(mRes.value("error").toString()));
        }
        if (front.any()) {
            int titlePages = 0, tocPages = 0;
            QString frontErr;
            const QList<int> counts = pagesAdded(mRes);
            if (front.titlePage || front.tableOfContents) {
                if (counts.size() != convertedItems.size()) {
                    return makeError(QStringLiteral("Сборщик PDF не сообщил число страниц каждого документа: оглавление не построено."));
                }
                QList<AiVolumeSheetIndexEntry> index;
                int next = 1;
                for (int i = 0; i < convertedItems.size(); ++i) {
                    const QJsonObject item = convertedItems.at(i).toObject();
                    AiVolumeSheetIndexEntry e;
                    e.title = item.value("label").toString();
                    e.sectionCode = item.value("designation").toString();
                    e.artifactId = QString::number(i + 1);
                    e.kind = QFileInfo(item.value("source_path").toString()).suffix().toLower();
                    e.startPage = next;
                    e.pageCount = counts.at(i);
                    e.endPage = next + e.pageCount - 1;
                    next += e.pageCount;
                    QFile src(item.value("source_path").toString());
                    QCryptographicHash h(QCryptographicHash::Sha256);
                    if (!src.open(QIODevice::ReadOnly) || !h.addData(&src)) {
                        return makeError(QStringLiteral("Не удалось прочитать исходный файл «%1» для контрольной суммы.").arg(e.title));
                    }
                    e.sourceSha256 = QString::fromLatin1(h.result().toHex());
                    index.append(e);
                }
                const QString frontPdf = stage.filePath(QStringLiteral("front_matter.pdf"));
                if (!AiVolumeReleaseAssembler::renderFrontMatter(front, cipher, objectName, index, frontPdf, titlePages, tocPages, &frontErr)) {
                    return makeError(frontErr);
                }
                QJsonArray withFront{QJsonObject{{"file_path", frontPdf}, {"label", QStringLiteral("Титул и содержание")}}};
                for (const QJsonValue &s : pdfSourcesForMerge) withFront.append(s);
                mRes = merge(withFront);
                if (!mRes.value("ok").toBool()) {
                    return makeError(QStringLiteral("Ошибка сшивки PDF-тома: %1").arg(mRes.value("error").toString()));
                }
                if (pagesAdded(mRes) != QList<int>{titlePages + tocPages} + counts) {
                    return makeError(QStringLiteral("Число страниц изменилось при повторной сшивке: оглавление было бы неверным, том не выпущен."));
                }
                for (const AiVolumeSheetIndexEntry &e : index) volumeContents.append(e.toJson());
            }
            QString finished = mergedPath;
            if (front.stampPageNumbers) {
                finished = stage.filePath(QStringLiteral("numbered.pdf"));
                if (!AiVolumeReleaseAssembler::stampVolumePages(front, titlePages, mergedPath, finished, &frontErr)) return makeError(frontErr);
            }
            const bool vector = mRes.value("result").toObject().value("lossless_vector").toBool(false);
            if (!vector) {
                warnings.append(QStringLiteral("Страницы тома сохранены растром %1 dpi без текстового слоя.").arg(dpi));
            }
            frontMatter = QJsonObject{
                {"standards_profile", front.standardsProfile},
                {"title_pages", titlePages},
                {"toc_pages", tocPages},
                {"page_numbers", front.stampPageNumbers},
                {"page_content", vector ? QStringLiteral("vector") : QStringLiteral("raster")}
            };
            if (front.stampPageNumbers) frontMatter.insert("page_number_corner", front.pageNumberCorner);

            QFile done(finished);
            QSaveFile target(bookletPdfPath);
            QDir().mkpath(QFileInfo(bookletPdfPath).absolutePath());
            if (!done.open(QIODevice::ReadOnly) || !target.open(QIODevice::WriteOnly) ||
                target.write(done.readAll()) != done.size() || !AiFileBoundaryPolicy::commitChecked(target)) {
                return makeError(QStringLiteral("Не удалось записать PDF-том: %1").arg(bookletPdfPath));
            }
        }

        for (const QJsonValue &w : mRes.value("result").toObject().value("warnings").toArray()) warnings.append(w);

        const qint64 bookletSz = QFileInfo(bookletPdfPath).size();
        if (bookletSz > kMaxOrder783FileBytes) {
            blockers.append(QStringLiteral("Итоговый PDF-том превышает лимит 80 МБ Приказа № 783/пр (%1 МБ) — разбейте на части!")
                                .arg(bookletSz / (1024.0 * 1024.0), 0, 'f', 1));
        } else {
            checks.append(QStringLiteral("Размер PDF-тома: %1 МБ (в пределах лимита 80 МБ по Приказу № 783/пр)")
                              .arg(bookletSz / (1024.0 * 1024.0), 0, 'f', 2));
        }

        // Run GOST PDF booklet inspection (formats A4-A1, blank pages, text layer)
        const QJsonObject inspRes = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{{"file_path", bookletPdfPath}});
        if (inspRes.value("ok").toBool()) {
            bookletInspection = inspRes.value("result").toObject();
            const int blankPages = bookletInspection.value("blank_pages_count").toInt(0);
            const int scanPages = bookletInspection.value("scanned_pages_count").toInt(
                bookletInspection.value("scan_only_pages_count").toInt(0));
            const int totalPages = bookletInspection.value("total_pages").toInt(0);
            checks.append(QStringLiteral("Проверено страниц PDF-тома: %1 (с текстовым слоем: %2, сканы: %3, пустых: %4)")
                              .arg(totalPages)
                              .arg(bookletInspection.value("text_pages_count").toInt(0))
                              .arg(scanPages)
                              .arg(blankPages));
            if (blankPages > 0) {
                warnings.append(QStringLiteral("В итоговом PDF-томе обнаружено пустых страниц: %1 — рекомендуется удалить перед сдачей.").arg(blankPages));
            }
            if (scanPages > 0) {
                warnings.append(QStringLiteral("Страниц без текстового слоя (сканы): %1 — по Приказу № 783/пр текстовая часть должна иметь текстовый слой.").arg(scanPages));
            }
        }

        iulFilesInput.append(QJsonObject{
            {"file_path", bookletPdfPath},
            {"designation", givenCipher},
            {"title", volumeTitle},
            {"version", args.value("version").toVariant().toString()}
        });
    }

    // Generate ИУЛ (.docx + optional .pdf) with real MD5 / CRC32
    QJsonObject iulResult;
    if (buildIul && !iulFilesInput.isEmpty()) {
        QJsonObject iulArgs = args;
        iulArgs.insert("files", iulFilesInput);
        iulArgs.insert("cipher", givenCipher);
        iulArgs.insert("object_name", args.value("object_name").toString(args.value("title").toString()).trimmed());
        iulArgs.insert("output_path", QDir(outDir).filePath(QStringLiteral("ИУЛ_%1.docx").arg(sanitizeFileName(cipher))));
        iulArgs.insert("also_export_pdf", exportIulPdf);
        const QJsonObject ir = generateIulDocx(iulArgs);
        if (ir.value("ok").toBool()) {
            iulResult = ir.value("result").toObject();
            checks.append(QStringLiteral("Сформирован ИУЛ по ГОСТ 2.051 / 783/пр с реальными MD5 и CRC32 (%1).")
                              .arg(iulResult.value("file_name").toString()));
        } else {
            warnings.append(QStringLiteral("Не удалось сформировать ИУЛ: %1").arg(ir.value("error").toString()));
        }
    }

    const QString trafficLight = !blockers.isEmpty() ? QStringLiteral("red")
                               : (!warnings.isEmpty() ? QStringLiteral("yellow") : QStringLiteral("green"));
    const QString trafficLabel = (trafficLight == QLatin1String("green"))
        ? QStringLiteral("🟢 ГОТОВ К СДАЧЕ В ЭКСПЕРТИЗУ (МГЭ / ГГЭ)")
        : (trafficLight == QLatin1String("yellow")
               ? QStringLiteral("🟡 ТРЕБУЕТ ПРОВЕРКИ ПРЕДУПРЕЖДЕНИЙ")
               : QStringLiteral("🔴 НЕ ГОТОВ (ЕСТЬ БЛОКИРУЮЩИЕ ЗАМЕЧАНИЯ)"));

    QJsonObject out{
        {"traffic_light", trafficLight},
        {"traffic_label", trafficLabel},
        {"output_dir", outDir},
        {"sources_converted", convertedItems.size()},
        {"converted_items", convertedItems},
        {"checks", checks},
        {"warnings", warnings},
        {"blockers", blockers}
    };
    if (!bookletPdfPath.isEmpty()) {
        out.insert("output_path", bookletPdfPath);
        out.insert("booklet_pdf_path", bookletPdfPath);
        out.insert("booklet_size_bytes", QFileInfo(bookletPdfPath).size());
    }
    if (!bookletInspection.isEmpty()) {
        out.insert("booklet_inspection", bookletInspection);
    }
    if (!frontMatter.isEmpty()) out.insert("front_matter", frontMatter);
    if (!volumeContents.isEmpty()) out.insert("volume_contents", volumeContents);
    if (!iulResult.isEmpty()) {
        const QString iulDocxPath = iulResult.value("file_path").toString(iulResult.value("output_path").toString());
        out.insert("iul_docx_path", iulDocxPath);
        const QString iulPdfPath = iulResult.value("pdf_path").toString(iulResult.value("pdf_output_path").toString());
        if (!iulPdfPath.isEmpty()) out.insert("iul_pdf_path", iulPdfPath);
        out.insert("iul_checksums", iulResult.value("checksums"));
        out.insert("iul_warnings", iulResult.value("warnings"));
    }
    return makeOk(out);
}

QJsonObject AiDeliverableEngine::validateDwgInspectPayloadForAudit(const QJsonObject &inspectResult)
{
    int schemaVer = 1;
    if (inspectResult.contains(QStringLiteral("schema_version"))) {
        const QJsonValue v = inspectResult.value(QStringLiteral("schema_version"));
        if (!v.isDouble() || v.toInt(-1) != 1) {
            return QJsonObject{
                {QStringLiteral("contract_valid"), false},
                {QStringLiteral("schema_version"), v.toInt(-1)},
                {QStringLiteral("status"), QStringLiteral("unknown_version")},
                {QStringLiteral("truncated"), false},
                {QStringLiteral("items_count"), 0},
                {QStringLiteral("reason"), QStringLiteral("Неподдерживаемая версия ответа инспектора DWG (schema_version=%1).")
                                               .arg(v.toVariant().toString())}
            };
        }
        schemaVer = v.toInt(1);
    }
    if (inspectResult.contains(QStringLiteral("contract_version"))) {
        const QJsonValue v = inspectResult.value(QStringLiteral("contract_version"));
        if (!v.isDouble() || v.toInt(-1) != 1) {
            return QJsonObject{
                {QStringLiteral("contract_valid"), false},
                {QStringLiteral("schema_version"), v.toInt(-1)},
                {QStringLiteral("status"), QStringLiteral("unknown_version")},
                {QStringLiteral("truncated"), false},
                {QStringLiteral("items_count"), 0},
                {QStringLiteral("reason"), QStringLiteral("Неподдерживаемая версия контракта инспектора DWG (contract_version=%1).")
                                               .arg(v.toVariant().toString())}
            };
        }
        schemaVer = v.toInt(1);
    }

    const QJsonObject comp = inspectResult.value(QStringLiteral("completeness")).toObject();
    const QJsonObject pag = inspectResult.value(QStringLiteral("pagination")).toObject();
    const bool hasStructuredBlocks = inspectResult.contains(QStringLiteral("blocks"));
    const bool xrefsResolved = inspectResult.contains(QStringLiteral("xrefs_resolved"))
        ? inspectResult.value(QStringLiteral("xrefs_resolved")).toBool(true)
        : (comp.contains(QStringLiteral("xrefs_resolved")) ? comp.value(QStringLiteral("xrefs_resolved")).toBool(true) : true);
    const QJsonArray unresolvedXrefs = comp.value(QStringLiteral("unresolved_xrefs")).toArray();

    const bool truncated = inspectResult.value(QStringLiteral("blocks_truncated")).toBool(false) ||
                           inspectResult.value(QStringLiteral("inserts_truncated")).toBool(false) ||
                           inspectResult.value(QStringLiteral("scan_limit_hit")).toBool(false) ||
                           inspectResult.value(QStringLiteral("texts_truncated")).toBool(false) ||
                           pag.value(QStringLiteral("has_more")).toBool(false) ||
                           (comp.contains(QStringLiteral("complete")) && !comp.value(QStringLiteral("complete")).toBool(true)) ||
                           (!hasStructuredBlocks && inspectResult.value(QStringLiteral("blocks_summary")).toArray().size() >= 200);

    // Validate block_inserts[] when provided (B01 contract)
    int insertsCount = 0;
    if (inspectResult.contains(QStringLiteral("block_inserts"))) {
        const QJsonValue iv = inspectResult.value(QStringLiteral("block_inserts"));
        if (!iv.isArray()) {
            return QJsonObject{
                {QStringLiteral("contract_valid"), false},
                {QStringLiteral("schema_version"), schemaVer},
                {QStringLiteral("status"), QStringLiteral("malformed")},
                {QStringLiteral("truncated"), truncated},
                {QStringLiteral("items_count"), 0},
                {QStringLiteral("inserts_count"), 0},
                {QStringLiteral("xrefs_resolved"), xrefsResolved},
                {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
                {QStringLiteral("reason"), QStringLiteral("Некорректный формат поля 'block_inserts' (ожидался массив).")}
            };
        }
        const QJsonArray iArr = iv.toArray();
        insertsCount = iArr.size();
        for (const QJsonValue &it : iArr) {
            if (!it.isObject()) {
                return QJsonObject{
                    {QStringLiteral("contract_valid"), false},
                    {QStringLiteral("schema_version"), schemaVer},
                    {QStringLiteral("status"), QStringLiteral("malformed")},
                    {QStringLiteral("truncated"), truncated},
                    {QStringLiteral("items_count"), 0},
                    {QStringLiteral("inserts_count"), 0},
                    {QStringLiteral("xrefs_resolved"), xrefsResolved},
                    {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
                    {QStringLiteral("reason"), QStringLiteral("Элемент 'block_inserts' не является объектом.")}
                };
            }
            const QJsonObject io = it.toObject();
            const QString id = io.value(QStringLiteral("insert_id")).toString().trimmed();
            const QString handle = io.value(QStringLiteral("handle")).toString().trimmed();
            const QString nm = io.value(QStringLiteral("name")).toString(io.value(QStringLiteral("block_name")).toString()).trimmed();
            const QString space = io.value(QStringLiteral("space")).toString();
            const QString srcKind = io.value(QStringLiteral("source_kind")).toString();
            if (id.isEmpty() || handle.isEmpty() || nm.isEmpty() ||
                !io.contains(QStringLiteral("layer")) || !io.contains(QStringLiteral("layout")) ||
                (space != QLatin1String("ModelSpace") && space != QLatin1String("PaperSpace")) ||
                (srcKind != QLatin1String("host") && srcKind != QLatin1String("xref"))) {
                return QJsonObject{
                    {QStringLiteral("contract_valid"), false},
                    {QStringLiteral("schema_version"), schemaVer},
                    {QStringLiteral("status"), QStringLiteral("malformed")},
                    {QStringLiteral("truncated"), truncated},
                    {QStringLiteral("items_count"), 0},
                    {QStringLiteral("inserts_count"), 0},
                    {QStringLiteral("xrefs_resolved"), xrefsResolved},
                    {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
                    {QStringLiteral("reason"), QStringLiteral("Элемент 'block_inserts' нарушает схему B01 (отсутствует insert_id/handle/name/space/source_kind).")}
                };
            }
        }
    }

    if (hasStructuredBlocks) {
        const QJsonValue bv = inspectResult.value(QStringLiteral("blocks"));
        if (!bv.isArray()) {
            return QJsonObject{
                {QStringLiteral("contract_valid"), false},
                {QStringLiteral("schema_version"), schemaVer},
                {QStringLiteral("status"), QStringLiteral("malformed")},
                {QStringLiteral("truncated"), truncated},
                {QStringLiteral("items_count"), 0},
                {QStringLiteral("inserts_count"), insertsCount},
                {QStringLiteral("xrefs_resolved"), xrefsResolved},
                {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
                {QStringLiteral("reason"), QStringLiteral("Некорректный формат поля 'blocks' в ответе инспектора DWG (ожидался массив).")}
            };
        }
        const QJsonArray arr = bv.toArray();
        for (const QJsonValue &item : arr) {
            if (!item.isObject()) {
                return QJsonObject{
                    {QStringLiteral("contract_valid"), false},
                    {QStringLiteral("schema_version"), schemaVer},
                    {QStringLiteral("status"), QStringLiteral("malformed")},
                    {QStringLiteral("truncated"), truncated},
                    {QStringLiteral("items_count"), 0},
                    {QStringLiteral("inserts_count"), insertsCount},
                    {QStringLiteral("xrefs_resolved"), xrefsResolved},
                    {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
                    {QStringLiteral("reason"), QStringLiteral("Элемент массива 'blocks' в ответе инспектора DWG не является объектом.")}
                };
            }
            const QJsonObject obj = item.toObject();
            const QString bName = obj.value(QStringLiteral("name")).toString(obj.value(QStringLiteral("block_name")).toString()).trimmed();
            if (bName.isEmpty() || !obj.value(QStringLiteral("count")).isDouble()) {
                return QJsonObject{
                    {QStringLiteral("contract_valid"), false},
                    {QStringLiteral("schema_version"), schemaVer},
                    {QStringLiteral("status"), QStringLiteral("malformed")},
                    {QStringLiteral("truncated"), truncated},
                    {QStringLiteral("items_count"), 0},
                    {QStringLiteral("inserts_count"), insertsCount},
                    {QStringLiteral("xrefs_resolved"), xrefsResolved},
                    {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
                    {QStringLiteral("reason"), QStringLiteral("Элемент массива 'blocks' должен содержать непустое имя и числовое поле 'count'.")}
                };
            }
            if (obj.contains(QStringLiteral("space"))) {
                const QString bSpace = obj.value(QStringLiteral("space")).toString();
                if (bSpace != QLatin1String("ModelSpace") && bSpace != QLatin1String("PaperSpace")) {
                    return QJsonObject{
                        {QStringLiteral("contract_valid"), false},
                        {QStringLiteral("schema_version"), schemaVer},
                        {QStringLiteral("status"), QStringLiteral("malformed")},
                        {QStringLiteral("truncated"), truncated},
                        {QStringLiteral("items_count"), 0},
                        {QStringLiteral("inserts_count"), insertsCount},
                        {QStringLiteral("xrefs_resolved"), xrefsResolved},
                        {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
                        {QStringLiteral("reason"), QStringLiteral("Некорректное значение 'space' в элементе blocks[].")}
                    };
                }
            }
        }
        if (arr.isEmpty()) {
            return QJsonObject{
                {QStringLiteral("contract_valid"), true},
                {QStringLiteral("schema_version"), schemaVer},
                {QStringLiteral("status"), QStringLiteral("empty_blocks")},
                {QStringLiteral("truncated"), truncated},
                {QStringLiteral("items_count"), 0},
                {QStringLiteral("inserts_count"), insertsCount},
                {QStringLiteral("xrefs_resolved"), xrefsResolved},
                {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
                {QStringLiteral("reason"), QStringLiteral("Чертёж DWG не содержит вставок блоков (blocks=[]).")}
            };
        }
        return QJsonObject{
            {QStringLiteral("contract_valid"), true},
            {QStringLiteral("schema_version"), schemaVer},
            {QStringLiteral("status"), QStringLiteral("ok")},
            {QStringLiteral("truncated"), truncated},
            {QStringLiteral("items_count"), arr.size()},
            {QStringLiteral("inserts_count"), insertsCount},
            {QStringLiteral("xrefs_resolved"), xrefsResolved},
            {QStringLiteral("unresolved_xrefs"), unresolvedXrefs},
            {QStringLiteral("reason"), QString()}
        };
    }

    if (inspectResult.contains(QStringLiteral("blocks_summary"))) {
        if (!inspectResult.value(QStringLiteral("blocks_summary")).isArray()) {
            return QJsonObject{
                {QStringLiteral("contract_valid"), false},
                {QStringLiteral("schema_version"), schemaVer},
                {QStringLiteral("status"), QStringLiteral("malformed")},
                {QStringLiteral("truncated"), truncated},
                {QStringLiteral("items_count"), 0},
                {QStringLiteral("reason"), QStringLiteral("Некорректный формат поля 'blocks_summary' в ответе инспектора DWG.")}
            };
        }
        return QJsonObject{
            {QStringLiteral("contract_valid"), false},
            {QStringLiteral("schema_version"), schemaVer},
            {QStringLiteral("status"), QStringLiteral("missing_structured_blocks")},
            {QStringLiteral("truncated"), truncated},
            {QStringLiteral("items_count"), 0},
            {QStringLiteral("reason"), QStringLiteral("Инспектор DWG вернул только сводку blocks_summary без структурированного массива blocks[]; сверка DWG ↔ Excel не выполнена (требуется B01).")}
        };
    }

    return QJsonObject{
        {QStringLiteral("contract_valid"), false},
        {QStringLiteral("schema_version"), schemaVer},
        {QStringLiteral("status"), QStringLiteral("missing_blocks_field")},
        {QStringLiteral("truncated"), truncated},
        {QStringLiteral("items_count"), 0},
        {QStringLiteral("reason"), QStringLiteral("В ответе инспектора DWG отсутствует список блоков ('blocks' / 'blocks_summary').")}
    };
}

QJsonObject AiDeliverableEngine::auditCrossDocumentConsistency(const QJsonObject &args)
{
    return auditCrossDocumentConsistency(args, nullptr);
}

QJsonObject AiDeliverableEngine::auditCrossDocumentConsistency(const QJsonObject &args, AiAuditedQuantities *rowsOut)
{
    if (AiToolCancellation::isCancelled()) {
        return makeError(QStringLiteral("Сводный аудит комплекта остановлен пользователем."));
    }
    const QJsonArray filesArr = args.value("files").toArray();
    if (filesArr.isEmpty()) {
        const QString hostHint = AiHostRegistry::host()->isHostReady()
            ? QStringLiteral(" (или project_id через инструмент %1)").arg(AiHostRegistry::identity().productName)
            : QString();
        return makeError(QStringLiteral("Передайте массив files%1 для сквозной сверки комплекта.").arg(hostHint));
    }

    const QJsonObject expectedMeta = args.value("expected_meta").toObject();
    const QString expectedCode = expectedMeta.value("code").toString().trimmed();
    const QString expectedStage = expectedMeta.value("stage").toString().trimmed();
    const QString expectedObject = expectedMeta.value("object_name").toString().trimmed();
    const QString expectedGip = expectedMeta.value("gip").toString().trimmed();
    {
        QStringList inputs;
        for (const QJsonValue &fv : filesArr) inputs << (fv.isString() ? fv.toString() : fv.toObject().value("file_path").toString());
        const QString clash = AiFileBoundaryPolicy::outputOverInputError(
            {args.value("report_docx_path").toString(), args.value("report_xlsx_path").toString()}, inputs);
        if (!clash.isEmpty()) return makeError(clash);
    }
    const bool checkNorms = args.value("check_norms").toBool(true);
    const bool buildReportDocx = args.value("generate_report_docx").toBool(false);
    const bool buildReportXlsx = args.value("generate_report_xlsx").toBool(false);

    QJsonArray findings;
    int criticalCount = 0;
    int warningCount = 0;
    int infoCount = 0;

    auto addFinding = [&](const QString &severity,
                          const QString &category,
                          const QString &docLabel,
                          int plotId,
                          const QString &problem,
                          const QString &recommendation) {
        if (severity == QLatin1String("critical")) ++criticalCount;
        else if (severity == QLatin1String("warning")) ++warningCount;
        else ++infoCount;
        QJsonObject f{
            {"severity", severity},
            {"category", category},
            {"document", docLabel},
            {"problem", problem},
            {"recommendation", recommendation}
        };
        if (plotId > 0) f.insert("plot_id", plotId);
        findings.append(f);
    };

    // Aggregated equipment/item counts from DWG blocks vs Excel/Word specifications
    QList<AiReconcileDwgInsert> reconcileDwgInserts;
    QList<AiReconcileDwgInsert> dwgMeasuredCandidates;
    QList<AiReconcileSpecSource> reconcileSpecSources;
    QList<AiReconcileSpecSource> pdfSpecSources; // Kept apart: a PDF usually repeats the Excel specification
    QList<AiReconcileSpecSource> wordSpecSources;
    int wordSpecTables = 0;
    int wordUncertainCount = 0;
    int pdfSpecTables = 0;
    int pdfUncertainCount = 0;
    QStringList pdfUnreadPages;
    QJsonArray reconcileInputVersions;
    int excelRowsScanned = 0;
    int excelHiddenSkipped = 0;
    int excelTotalsSkipped = 0;
    int excelUncertainCount = 0;
    bool excelHasUncertainQty = false;
    QJsonArray dwgCoordList;
    const bool checkDwgClashes = args.value("check_dwg_clashes").toBool(true);
    int dwgFilesChecked = 0;
    int excelFilesChecked = 0;
    int wordFilesChecked = 0;
    int pdfFilesChecked = 0;

    int checkedCount = 0;
    int partiallyCheckedCount = 0;
    int failedCount = 0;
    int missingCount = 0;
    int unsupportedCount = 0;

    bool dwgRequested = false;
    bool excelRequested = false;
    bool dwgInspectFailed = false;
    bool excelReadFailed = false;
    bool dwgContractValid = true;
    QString dwgSourceStatus = QStringLiteral("not_requested");
    QString dwgContractReason;
    bool dwgTruncated = false;
    bool excelTruncated = false;

    QJsonArray filesStatusArr;
    QStringList incompleteReasons;
    auto addIncompleteReason = [&](const QString &reason) {
        const QString r = reason.trimmed();
        if (!r.isEmpty() && !incompleteReasons.contains(r)) {
            incompleteReasons.append(r);
        }
    };

    for (const QJsonValue &fv : filesArr) {
        if (AiToolCancellation::isCancelled()) {
            return makeError(QStringLiteral("Сводный аудит комплекта остановлен пользователем."));
        }
        const QString path = fv.isString() ? fv.toString().trimmed() : fv.toObject().value("file_path").toString().trimmed();
        const int plotId = fv.isObject() ? fv.toObject().value("plot_id").toInt(0) : 0;
        const QString docLabel = fv.isObject() && !fv.toObject().value("label").toString().trimmed().isEmpty()
            ? fv.toObject().value("label").toString().trimmed()
            : QFileInfo(path).fileName();
        const QFileInfo fi(path);
        const QString ext = fi.suffix().toLower();

        QStringList checksPerformed;
        QStringList checksSkipped;
        QStringList fileErrors;
        bool fileTruncated = false;

        if (!fi.exists() || !fi.isFile()) {
            ++missingCount;
            const QString msg = QStringLiteral("Файл отсутствует на диске/в выгрузке: %1").arg(docLabel);
            addFinding(QStringLiteral("critical"), QStringLiteral("Полнота комплекта"), docLabel, plotId,
                       QStringLiteral("Файл отсутствует на диске/в выгрузке."),
                       QStringLiteral("Сохраните актуальную версию документа %1.").arg(AiHostRegistry::identity().storageLabelAcc));
            addIncompleteReason(msg);
            filesStatusArr.append(QJsonObject{
                {"document", docLabel},
                {"file_path", path},
                {"format", ext},
                {"status", QStringLiteral("missing")},
                {"truncated", false},
                {"checks_performed", QJsonArray{}},
                {"checks_skipped", QJsonArray{QStringLiteral("all")}},
                {"errors", QJsonArray{msg}}
            });
            continue;
        }

        // A. DWG drawings: audit title blocks, overridden dims, norms + inspect structured blocks
        if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
            dwgRequested = true;
            {
                // ECO04: carry level/storey metadata (and the full label for level-token parsing)
                // so 2D coordination never overlays plans of different storeys as one horizontal level.
                QJsonObject coordItem{
                    {"file_path", path},
                    {"discipline", docLabel.left(24)},
                    {"label", docLabel}
                };
                if (fv.isObject()) {
                    const QJsonObject fo = fv.toObject();
                    for (const char *lk : {"level", "level_id", "storey", "story", "floor", "floor_level", "этаж", "уровень"}) {
                        if (fo.contains(QLatin1String(lk))) coordItem.insert(QLatin1String(lk), fo.value(QLatin1String(lk)));
                    }
                }
                dwgCoordList.append(coordItem);
            }
            QJsonObject auditArgs{{"file_path", path}};
            if (!expectedCode.isEmpty()) auditArgs.insert("expected_code", expectedCode);
            if (!expectedStage.isEmpty()) auditArgs.insert("expected_stage", expectedStage);

            bool auditOk = false;
            const QJsonObject ar = AiDwgEngine::auditDwg(auditArgs);
            if (ar.value("ok").toBool()) {
                auditOk = true;
                checksPerformed << QStringLiteral("audit_dwg");
                const QJsonObject r = ar.value("result").toObject();
                for (const QJsonValue &iv : r.value("issues").toArray()) {
                    const QJsonObject io = iv.toObject();
                    const QString level = io.value("severity").toString().toLower();
                    const QString sev = level == QLatin1String("error") ? QStringLiteral("critical")
                        : level == QLatin1String("info") ? QStringLiteral("info") : QStringLiteral("warning");
                    addFinding(sev, QStringLiteral("Чертёж DWG"), docLabel, plotId,
                               io.value("detail").toString(io.value("message").toString()),
                               io.value("suggestion").toString(QStringLiteral("Исправьте замечание в чертеже DWG.")));
                }
                const int all = r.value("error_count").toInt() + r.value("warning_count").toInt() + r.value("info_count").toInt();
                const int listed = int(r.value("issues").toArray().size());
                if (all > listed) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("Чертёж DWG"), docLabel, plotId,
                               QStringLiteral("Показано замечаний: %1 из %2.").arg(listed).arg(all),
                               QStringLiteral("Полный список даёт audit_dwg для этого файла."));
                }
            } else {
                const QString aErr = ar.value("error").toString(QStringLiteral("Ошибка аудита DWG."));
                fileErrors << aErr;
                checksSkipped << QStringLiteral("audit_dwg");
                addFinding(QStringLiteral("critical"), QStringLiteral("Чтение и аудит DWG"), docLabel, plotId,
                           QStringLiteral("Ошибка аудита чертежа DWG: %1").arg(aErr),
                           QStringLiteral("Проверьте целостность файла DWG и доступность AiDwgCore."));
                addIncompleteReason(QStringLiteral("%1: не выполнен аудит DWG (%2)").arg(docLabel, aErr));
            }

            bool inspectOk = false;
            QJsonObject inspReq{
                {QStringLiteral("file_path"), path},
                {QStringLiteral("view"), QStringLiteral("full")},
                {QStringLiteral("include_xref_inserts"), true}
            };
            if (args.contains(QStringLiteral("space"))) {
                inspReq.insert(QStringLiteral("space"), args.value(QStringLiteral("space")));
            }
            if (args.contains(QStringLiteral("xref_map"))) {
                inspReq.insert(QStringLiteral("xref_map"), args.value(QStringLiteral("xref_map")));
            }
            const QJsonObject ir = AiDwgEngine::inspectDwg(inspReq);
            if (ir.value("ok").toBool()) {
                inspectOk = true;
                checksPerformed << QStringLiteral("inspect_dwg");
                QJsonObject r = ir.value("result").toObject();
                if (r.value(QStringLiteral("pagination")).toObject().value(QStringLiteral("has_more")).toBool(false)) {
                    const QJsonObject allRes = AiDwgEngine::extractAllBlockInserts(inspReq);
                    if (allRes.value(QStringLiteral("ok")).toBool()) {
                        const QJsonObject mr = allRes.value(QStringLiteral("result")).toObject();
                        r.insert(QStringLiteral("block_inserts"), mr.value(QStringLiteral("block_inserts")));
                        r.insert(QStringLiteral("blocks"), mr.value(QStringLiteral("blocks")));
                        r.insert(QStringLiteral("blocks_truncated"), mr.value(QStringLiteral("blocks_truncated")));
                        r.insert(QStringLiteral("inserts_truncated"), mr.value(QStringLiteral("inserts_truncated")));
                        r.insert(QStringLiteral("pagination"), mr.value(QStringLiteral("pagination")));
                        r.insert(QStringLiteral("completeness"), mr.value(QStringLiteral("completeness")));
                    }
                }
                const QJsonObject contract = validateDwgInspectPayloadForAudit(r);
                const bool cValid = contract.value(QStringLiteral("contract_valid")).toBool(false);
                const QString cStatus = contract.value(QStringLiteral("status")).toString();
                const QString cReason = contract.value(QStringLiteral("reason")).toString();
                if (!contract.value(QStringLiteral("xrefs_resolved")).toBool(true)) {
                    fileTruncated = true;
                    dwgTruncated = true;
                    checksSkipped << QStringLiteral("unresolved_xrefs");
                    addIncompleteReason(QStringLiteral("%1: не все внешние ссылки (XRef) DWG разрешены.").arg(docLabel));
                }
                if (contract.value(QStringLiteral("truncated")).toBool(false)) {
                    fileTruncated = true;
                    dwgTruncated = true;
                    checksSkipped << QStringLiteral("full_dwg_items");
                    addIncompleteReason(QStringLiteral("%1: список блоков или текстов DWG усечён лимитом чтения.").arg(docLabel));
                }

                if (!cValid) {
                    dwgContractValid = false;
                    dwgSourceStatus = cStatus;
                    dwgContractReason = cReason;
                    checksSkipped << QStringLiteral("cross_check_blocks");
                    addIncompleteReason(cReason);
                    if (cStatus == QLatin1String("missing_structured_blocks")) {
                        addFinding(QStringLiteral("info"), QStringLiteral("Полнота сверки DWG"), docLabel, plotId,
                                   cReason,
                                   QStringLiteral("Сверка позиций DWG ↔ Excel будет доступна после реализации B01."));
                    } else {
                        addFinding(QStringLiteral("critical"), QStringLiteral("Контракт инспектора DWG"), docLabel, plotId,
                                   cReason,
                                   QStringLiteral("Проверьте совместимость версии AiDwgCore и схемы ответа inspect_dwg."));
                    }
                } else {
                    if (cStatus == QLatin1String("empty_blocks")) {
                        if (dwgSourceStatus == QLatin1String("not_requested")) {
                            dwgSourceStatus = QStringLiteral("empty_blocks");
                        }
                    } else {
                        dwgSourceStatus = QStringLiteral("ok");
                    }
                    const QString dwgSha = r.value(QStringLiteral("source")).toObject().value(QStringLiteral("sha256")).toString();
                    reconcileInputVersions.append(QJsonObject{
                        {QStringLiteral("file"), docLabel},
                        {QStringLiteral("file_path"), path},
                        {QStringLiteral("format"), ext},
                        {QStringLiteral("role"), QStringLiteral("dwg")},
                        {QStringLiteral("sha256"), dwgSha}
                    });
                    // Collect structured individual inserts for AiReconciliationEngine (B03)
                    const QJsonArray insertsArr = r.value(QStringLiteral("block_inserts")).toArray();
                    if (!insertsArr.isEmpty()) {
                        for (const QJsonValue &iv : insertsArr) {
                            const QJsonObject io = iv.toObject();
                            AiReconcileDwgInsert ins;
                            ins.file = docLabel;
                            ins.fileSha256 = dwgSha;
                            ins.insertId = io.value(QStringLiteral("insert_id")).toString();
                            ins.handle = io.value(QStringLiteral("handle")).toString();
                            ins.name = io.value(QStringLiteral("name")).toString(io.value(QStringLiteral("block_name")).toString()).trimmed();
                            ins.blockName = io.value(QStringLiteral("block_name")).toString(ins.name).trimmed();
                            ins.layer = io.value(QStringLiteral("layer")).toString();
                            ins.layout = io.value(QStringLiteral("layout")).toString();
                            ins.space = io.value(QStringLiteral("space")).toString(QStringLiteral("ModelSpace"));
                            ins.isPaperSpace = io.value(QStringLiteral("is_paper_space")).toBool(ins.space == QLatin1String("PaperSpace"));
                            ins.isXref = io.value(QStringLiteral("source_kind")).toString() == QLatin1String("xref");
                            ins.xrefName = io.value(QStringLiteral("xref_name")).toString();
                            ins.sourceKind = io.value(QStringLiteral("source_kind")).toString(QStringLiteral("host"));
                            ins.name = decodeCadText(ins.name);
                            ins.blockName = decodeCadText(ins.blockName);
                            const QJsonObject rawAttributes = io.value(QStringLiteral("attributes")).toObject();
                            for (auto at = rawAttributes.constBegin(); at != rawAttributes.constEnd(); ++at) {
                                ins.attributes.insert(decodeCadText(at.key()), at.value().isString() ? QJsonValue(decodeCadText(at.value().toString())) : at.value());
                            }
                            ins.groupMultiplier = -1.0; // auto-resolve group notation/attributes
                            reconcileDwgInserts.append(ins);
                        }
                    } else {
                        // Fallback for minimal synthetic fixtures without block_inserts[]
                        for (const QJsonValue &bv : r.value(QStringLiteral("blocks")).toArray()) {
                            const QJsonObject bo = bv.toObject();
                            const QString bName = bo.value(QStringLiteral("name")).toString(bo.value(QStringLiteral("block_name")).toString()).trimmed();
                            const int cnt = qMax(0, bo.value(QStringLiteral("count")).toInt(0));
                            for (int k = 0; k < cnt; ++k) {
                                AiReconcileDwgInsert ins;
                                ins.file = docLabel;
                                ins.fileSha256 = dwgSha;
                                ins.insertId = QStringLiteral("%1#%2").arg(bName).arg(k + 1);
                                ins.handle = QStringLiteral("SYN%1").arg(k + 1);
                                ins.name = bName;
                                ins.blockName = bName;
                                ins.layer = bo.value(QStringLiteral("layer")).toString();
                                ins.layout = bo.value(QStringLiteral("layout")).toString(QStringLiteral("Model"));
                                ins.space = bo.value(QStringLiteral("space")).toString(QStringLiteral("ModelSpace"));
                                ins.isPaperSpace = bo.value(QStringLiteral("is_paper_space")).toBool(false);
                                ins.isXref = bo.value(QStringLiteral("is_xref")).toBool(false);
                                ins.xrefName = bo.value(QStringLiteral("xref_name")).toString();
                                ins.sourceKind = ins.isXref ? QStringLiteral("xref") : QStringLiteral("host");
                                ins.groupMultiplier = 1.0;
                                reconcileDwgInserts.append(ins);
                            }
                        }
                    }
                    // Collect measured layer lengths/areas (converted to m / m²) for non-discrete spec rows
                    const QString insUnits = r.value(QStringLiteral("insunits")).toString(r.value(QStringLiteral("units")).toString()).trimmed();
                    double lenToMeters = cadUnitToMeters(insUnits);
                    const bool unitsAssumed = lenToMeters <= 0.0;
                    if (unitsAssumed) lenToMeters = 0.001;
                    const QJsonArray layersArr = r.value(QStringLiteral("layers")).toArray();
                    for (const QJsonValue &lv : layersArr) {
                        const QJsonObject lo = lv.toObject();
                        const QString lName = decodeCadText(lo.value(QStringLiteral("name")).toString().trimmed());
                        if (lName.isEmpty()) continue;
                        const double totLen = lo.value(QStringLiteral("total_length")).toDouble(0.0);
                        if (totLen > 0.001) {
                            AiReconcileDwgInsert mi;
                            mi.file = docLabel;
                            mi.fileSha256 = dwgSha;
                            mi.insertId = QStringLiteral("LAYER_LEN:%1").arg(lName);
                            mi.handle = QStringLiteral("LEN:%1").arg(lName);
                            mi.name = lName;
                            mi.blockName = lName;
                            mi.layer = lName;
                            mi.space = QStringLiteral("ModelSpace");
                            mi.sourceKind = QStringLiteral("layer_length");
                            mi.unit = QStringLiteral("м");
                            mi.measurementKind = QStringLiteral("length");
                            mi.groupMultiplier = totLen * lenToMeters;
                            if (unitsAssumed) mi.sourceKind = QStringLiteral("layer_length_assumed_mm");
                            dwgMeasuredCandidates.append(mi);
                        }
                        const double totArea = lo.value(QStringLiteral("total_area")).toDouble(0.0);
                        if (totArea > 0.001) {
                            AiReconcileDwgInsert ma;
                            ma.file = docLabel;
                            ma.fileSha256 = dwgSha;
                            ma.insertId = QStringLiteral("LAYER_AREA:%1").arg(lName);
                            ma.handle = QStringLiteral("AREA:%1").arg(lName);
                            ma.name = lName;
                            ma.blockName = lName;
                            ma.layer = lName;
                            ma.space = QStringLiteral("ModelSpace");
                            ma.sourceKind = QStringLiteral("layer_area");
                            ma.unit = QStringLiteral("м²");
                            ma.measurementKind = QStringLiteral("area");
                            ma.groupMultiplier = totArea * lenToMeters * lenToMeters;
                            if (unitsAssumed) ma.sourceKind = QStringLiteral("layer_area_assumed_mm");
                            dwgMeasuredCandidates.append(ma);
                        }
                    }
                }
            } else {
                dwgInspectFailed = true;
                dwgSourceStatus = QStringLiteral("read_error");
                const QString iErr = ir.value("error").toString(QStringLiteral("Ошибка инспекции DWG."));
                fileErrors << iErr;
                checksSkipped << QStringLiteral("inspect_dwg");
                addFinding(QStringLiteral("critical"), QStringLiteral("Чтение и инспекция DWG"), docLabel, plotId,
                           QStringLiteral("Ошибка чтения состава чертежа DWG: %1").arg(iErr),
                           QStringLiteral("Проверьте целостность файла DWG."));
                addIncompleteReason(QStringLiteral("%1: не выполнена инспекция DWG (%2)").arg(docLabel, iErr));
            }

            QString fileStatus = QStringLiteral("checked");
            if (!auditOk && !inspectOk) {
                fileStatus = QStringLiteral("failed");
                ++failedCount;
            } else if (!auditOk || !inspectOk || fileTruncated || !dwgContractValid) {
                fileStatus = QStringLiteral("partially_checked");
                ++partiallyCheckedCount;
                ++dwgFilesChecked;
            } else {
                ++checkedCount;
                ++dwgFilesChecked;
            }
            filesStatusArr.append(QJsonObject{
                {"document", docLabel},
                {"file_path", path},
                {"format", ext},
                {"status", fileStatus},
                {"truncated", fileTruncated},
                {"checks_performed", QJsonArray::fromStringList(checksPerformed)},
                {"checks_skipped", QJsonArray::fromStringList(checksSkipped)},
                {"errors", QJsonArray::fromStringList(fileErrors)}
            });
        }
        // B. Excel specifications / ВОР: formula audit + extract equipment counts + check metadata
        else if (ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) {
            excelRequested = true;
            bool formulaAuditOk = false;
            const QJsonObject ea = AiExcelProEngine::auditExcelFormulas(QJsonObject{{"file_path", path}});
            if (ea.value("ok").toBool()) {
                formulaAuditOk = true;
                checksPerformed << QStringLiteral("audit_excel_formulas");
                for (const QJsonValue &iv : ea.value("result").toObject().value("issues").toArray()) {
                    const QJsonObject io = iv.toObject();
                    const QString sev = io.value("severity").toString() == QLatin1String("error")
                        ? QStringLiteral("critical") : QStringLiteral("warning");
                    addFinding(sev, QStringLiteral("Excel / формулы"), docLabel, plotId,
                               QStringLiteral("[%1 %2] %3").arg(io.value("sheet").toString(), io.value("cell").toString(), io.value("message").toString()),
                               QStringLiteral("Исправьте формулу или замените вбитое вручную значение на =SUM(...)."));
                }
            } else {
                const QString eaErr = ea.value("error").toString(QStringLiteral("Ошибка проверки формул Excel."));
                fileErrors << eaErr;
                checksSkipped << QStringLiteral("audit_excel_formulas");
                addFinding(QStringLiteral("critical"), QStringLiteral("Чтение и аудит Excel"), docLabel, plotId,
                           QStringLiteral("Не удалось проверить формулы книги Excel: %1").arg(eaErr),
                           QStringLiteral("Проверьте, что файл является корректной книгой .xlsx и не повреждён."));
                addIncompleteReason(QStringLiteral("%1: ошибка проверки формул (%2)").arg(docLabel, eaErr));
            }

            bool inspectOk = false;
            bool fileUncertainQty = false;
            AiExcelSpecExtractResult specRes;
            QString specErr;
            if (AiExcelProEngine::extractSpecificationItems(path, QJsonObject{}, specRes, &specErr)) {
                inspectOk = true;
                checksPerformed << QStringLiteral("extract_specification_items");
                excelRowsScanned += specRes.totalRowsScanned;
                excelHiddenSkipped += specRes.totalHiddenRowsSkipped;
                excelTotalsSkipped += specRes.totalTotalsRowsSkipped;

                QString excelSha;
                {
                    QFile ef(path);
                    if (ef.open(QIODevice::ReadOnly)) {
                        QCryptographicHash h(QCryptographicHash::Sha256);
                        while (!ef.atEnd()) h.addData(ef.read(65536));
                        excelSha = QString::fromLatin1(h.result().toHex());
                    }
                }
                reconcileInputVersions.append(QJsonObject{
                    {QStringLiteral("file"), docLabel},
                    {QStringLiteral("file_path"), path},
                    {QStringLiteral("format"), ext},
                    {QStringLiteral("role"), QStringLiteral("specification")},
                    {QStringLiteral("sha256"), excelSha}
                });

                for (const AiExcelSpecItem &it : specRes.items) {
                    AiReconcileSpecSource src;
                    src.file = docLabel;
                    src.fileSha256 = excelSha;
                    src.sheet = it.sheet;
                    src.row = it.row;
                    src.name = it.name;
                    src.mark = it.mark;
                    src.code = it.code;
                    src.nameRef = it.nameRef;
                    src.qtyRef = it.qtyRef;
                    src.address = it.qtyAddress;
                    src.unit = it.unit;
                    src.qty = it.qty;
                    src.formula = it.qtyFormula;
                    src.hasCache = it.qtyHasCachedValue;
                    src.valueType = it.qtyValueType;
                    src.templateKind = it.templateKind;
                    reconcileSpecSources.append(src);
                }

                for (const AiExcelSpecItem &u : specRes.uncertainItems) {
                    fileUncertainQty = true;
                    excelHasUncertainQty = true;
                    excelTruncated = true;
                    ++excelUncertainCount;
                    checksSkipped << QStringLiteral("uncertain_quantity_%1").arg(u.qtyAddress);
                    addFinding(QStringLiteral("warning"), QStringLiteral("Excel / неполные или формульные количества"), docLabel, plotId,
                               QStringLiteral("[%1] %2 — %3").arg(u.qtyAddress, u.name, u.uncertaintyReason),
                               QStringLiteral("Пересчитайте и сохраните кэшированное значение в Excel или укажите число явно; неизвестные формулы не исполняются."));
                    addIncompleteReason(QStringLiteral("%1 (%2): %3").arg(docLabel, u.qtyAddress, u.uncertaintyReason));
                }

                for (const QString &w : specRes.warnings) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("Excel / полнота чтения"), docLabel, plotId, w,
                               QStringLiteral("Проверьте указанные строки или листы вручную."));
                }
                if (!specRes.complete) {
                    fileTruncated = true;
                    excelTruncated = true;
                    addIncompleteReason(QStringLiteral("%1: часть таблиц Excel не прочитана").arg(docLabel));
                }

                if (!expectedCode.isEmpty() && !containsCode(specRes.allText, expectedCode)) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("Реквизиты комплекта"), docLabel, plotId,
                               QStringLiteral("В таблице Excel не найден ожидаемый шифр проекта «%1».").arg(expectedCode),
                               QStringLiteral("Проверьте и актуализируйте шифр в шапке спецификации/ВОР."));
                }
            } else {
                excelReadFailed = true;
                const QString eiErr = specErr.isEmpty() ? QStringLiteral("Ошибка чтения спецификации Excel.") : specErr;
                fileErrors << eiErr;
                checksSkipped << QStringLiteral("extract_specification_items");
                addFinding(QStringLiteral("critical"), QStringLiteral("Чтение структуры Excel"), docLabel, plotId,
                           QStringLiteral("Не удалось прочитать структуру книги Excel: %1").arg(eiErr),
                           QStringLiteral("Проверьте целостность файла .xlsx; позиции из этой книги не участвовали в сверке."));
                addIncompleteReason(QStringLiteral("%1: не прочитана структура Excel (%2)").arg(docLabel, eiErr));
            }

            QString fileStatus = QStringLiteral("checked");
            if (!inspectOk && !formulaAuditOk) {
                fileStatus = QStringLiteral("failed");
                ++failedCount;
            } else if (!inspectOk || !formulaAuditOk || fileTruncated || fileUncertainQty) {
                fileStatus = QStringLiteral("partially_checked");
                ++partiallyCheckedCount;
                ++excelFilesChecked;
            } else {
                ++checkedCount;
                ++excelFilesChecked;
            }
            filesStatusArr.append(QJsonObject{
                {"document", docLabel},
                {"file_path", path},
                {"format", ext},
                {"status", fileStatus},
                {"truncated", fileTruncated},
                {"checks_performed", QJsonArray::fromStringList(checksPerformed)},
                {"checks_skipped", QJsonArray::fromStringList(checksSkipped)},
                {"errors", QJsonArray::fromStringList(fileErrors)}
            });
        }
        // C. Word documents (ПЗ, спецификации, титулы): full read without 40k truncation + metadata consistency + outdated GOST/SP check
        else if (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf")) {
            const QJsonObject rc = AiCadOfficeEngine::readDocumentContent(QJsonObject{{"file_path", path}, {"full_read", true}});
            if (!rc.value("ok").toBool()) {
                const QString wErr = rc.value("error").toString(QStringLiteral("Ошибка чтения Word/RTF."));
                fileErrors << wErr;
                checksSkipped << QStringLiteral("read_document_content");
                addFinding(QStringLiteral("critical"), QStringLiteral("Чтение документа Word"), docLabel, plotId,
                           QStringLiteral("Не удалось прочитать документ Word: %1").arg(wErr),
                           QStringLiteral("Проверьте целостность файла."));
                addIncompleteReason(QStringLiteral("%1: ошибка чтения документа (%2)").arg(docLabel, wErr));
                ++failedCount;
                filesStatusArr.append(QJsonObject{
                    {"document", docLabel},
                    {"file_path", path},
                    {"format", ext},
                    {"status", QStringLiteral("failed")},
                    {"truncated", false},
                    {"checks_performed", QJsonArray{}},
                    {"checks_skipped", QJsonArray::fromStringList(checksSkipped)},
                    {"errors", QJsonArray::fromStringList(fileErrors)}
                });
                continue;
            }
            checksPerformed << QStringLiteral("read_document_content");
            const QJsonObject rcObj = rc.value("result").toObject();
            if (rcObj.value("truncated").toBool(false)) {
                fileTruncated = true;
                checksSkipped << QStringLiteral("full_document_text");
                addIncompleteReason(QStringLiteral("%1: текст документа Word усечён лимитом чтения (2000000 символов).").arg(docLabel));
            }
            // Also extract specification rows from Word tables when present (without 40k cut)
            const QJsonArray wordTables = rcObj.value(QStringLiteral("tables")).toArray();
            if (!wordTables.isEmpty()) {
                QString docSha;
                {
                    QFile wf(path);
                    if (wf.open(QIODevice::ReadOnly)) {
                        QCryptographicHash h(QCryptographicHash::Sha256);
                        while (!wf.atEnd()) h.addData(wf.read(65536));
                        docSha = QString::fromLatin1(h.result().toHex());
                    }
                }
                const AiPdfSpecExtraction spec = AiReconciliationEngine::specSourcesFromWordTables(docLabel, docSha, wordTables);
                if (spec.specTables > 0) {
                    checksPerformed << QStringLiteral("extract_word_specification");
                    wordSpecTables += spec.specTables;
                    wordSpecSources.append(spec.items);
                    reconcileInputVersions.append(QJsonObject{
                        {QStringLiteral("file"), docLabel},
                        {QStringLiteral("file_path"), path},
                        {QStringLiteral("format"), ext},
                        {QStringLiteral("role"), QStringLiteral("specification")},
                        {QStringLiteral("sha256"), docSha}
                    });
                }
                for (const QJsonValue &uv : spec.uncertainItems) {
                    const QJsonObject u = uv.toObject();
                    const QString address = u.value(QStringLiteral("address")).toString(), why = u.value(QStringLiteral("reason")).toString();
                    ++wordUncertainCount;
                    checksSkipped << QStringLiteral("uncertain_quantity_%1").arg(address);
                    addFinding(QStringLiteral("warning"), QStringLiteral("Word / неполные количества"), docLabel, plotId,
                               QStringLiteral("[%1] %2 — %3").arg(address, u.value(QStringLiteral("name")).toString(), why),
                               QStringLiteral("Проверьте строку таблицы: в сверку количеств она не вошла."));
                    addIncompleteReason(QStringLiteral("%1 (%2): %3").arg(docLabel, address, why));
                }
            }
            const QString txt = AiArchiveIndex::flattenReadResultToText(rc);
            if (!expectedCode.isEmpty() && !containsCode(txt, expectedCode)) {
                addFinding(QStringLiteral("warning"), QStringLiteral("Реквизиты комплекта"), docLabel, plotId,
                           QStringLiteral("В тексте/штампе Word не найден ожидаемый шифр проекта «%1».").arg(expectedCode),
                           QStringLiteral("Сверьте шифр в основной надписи и титульном листе с карточкой проекта."));
            }
            if (!expectedObject.isEmpty() && expectedObject.size() >= 8 &&
                !txt.contains(expectedObject.left(qMin(expectedObject.size(), 24)), Qt::CaseInsensitive)) {
                addFinding(QStringLiteral("info"), QStringLiteral("Реквизиты комплекта"), docLabel, plotId,
                           QStringLiteral("Наименование объекта в документе не совпадает дословно с «%1».").arg(expectedObject),
                           QStringLiteral("Убедитесь, что наименование объекта в ПЗ совпадает с заданием на проектирование и карточкой."));
            }
            if (!expectedGip.isEmpty() && !txt.contains(expectedGip.section(' ', 0, 0), Qt::CaseInsensitive)) {
                addFinding(QStringLiteral("info"), QStringLiteral("Реквизиты комплекта"), docLabel, plotId,
                           QStringLiteral("Фамилия ГИПа («%1») не обнаружена в тексте/штампе документа.").arg(expectedGip),
                           QStringLiteral("Проверьте графу ГИП в основной надписи."));
            }
            if (checkNorms && !txt.trimmed().isEmpty()) {
                const QJsonObject nr = AiEngineeringTools::auditNormativeReferences(QJsonObject{
                    {"text", txt},
                    {"verify_online", false}
                });
                if (nr.value("ok").toBool()) {
                    checksPerformed << QStringLiteral("audit_normative_references");
                    for (const QJsonValue &ov : nr.value("result").toObject().value("outdated").toArray()) {
                        const QJsonObject oo = ov.toObject();
                        addFinding(QStringLiteral("critical"), QStringLiteral("Устаревшие ГОСТ / СП"), docLabel, plotId,
                                   QStringLiteral("Устаревшая ссылка: %1").arg(oo.value("cipher").toString()),
                                   QStringLiteral("Замените на действующий норматив: %1").arg(oo.value("replacement").toString()));
                    }
                } else {
                    const QString nErr = nr.value("error").toString(QStringLiteral("Ошибка проверки нормативов."));
                    fileErrors << nErr;
                    checksSkipped << QStringLiteral("audit_normative_references");
                    addIncompleteReason(QStringLiteral("%1: не выполнена проверка нормативов (%2)").arg(docLabel, nErr));
                }
            }
            ++wordFilesChecked;
            const QString wStatus = (fileTruncated || !checksSkipped.isEmpty()) ? QStringLiteral("partially_checked") : QStringLiteral("checked");
            if (wStatus == QLatin1String("partially_checked")) ++partiallyCheckedCount;
            else ++checkedCount;
            filesStatusArr.append(QJsonObject{
                {"document", docLabel},
                {"file_path", path},
                {"format", ext},
                {"status", wStatus},
                {"truncated", fileTruncated},
                {"checks_performed", QJsonArray::fromStringList(checksPerformed)},
                {"checks_skipped", QJsonArray::fromStringList(checksSkipped)},
                {"errors", QJsonArray::fromStringList(fileErrors)}
            });
        }
        // D. PDF volumes: inspect GOST formats & blank pages
        else if (ext == QLatin1String("pdf")) {
            const QJsonObject pr = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{{"file_path", path}});
            if (pr.value("ok").toBool()) {
                checksPerformed << QStringLiteral("inspect_pdf_booklet");
                const QJsonObject r = pr.value("result").toObject();
                if (r.value("blank_pages_count").toInt(0) > 0) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("PDF-том"), docLabel, plotId,
                               QStringLiteral("Обнаружено пустых страниц в PDF: %1.").arg(r.value("blank_pages_count").toInt()),
                               QStringLiteral("Удалите пустые листы перед загрузкой в экспертизу."));
                }
                // Specification tables of the text layer take part in the quantity reconciliation.
                AiPdfReadRequest specReq;
                specReq.filePath = path;
                specReq.enableOcr = false;
                AiPdfReadResult specRead;
                bool pdfPartial = false;
                if (AiPdfDocumentReader::readPdf(specReq, specRead)) {
                    QJsonArray pages;
                    QStringList scans;
                    for (const AiPdfPageContent &pc : specRead.pages) {
                        pages.append(QJsonObject{{"page_number", pc.pageNumber}, {"structured_tables", pc.structuredTables}});
                        if (pc.contentKind == QLatin1String("scan")) scans << QString::number(pc.pageNumber);
                    }
                    const AiPdfSpecExtraction spec =
                        AiReconciliationEngine::specSourcesFromPdfTables(docLabel, specRead.documentSha256, pages);
                    if (!scans.isEmpty()) {
                        pdfUnreadPages << QStringLiteral("%1: стр. %2").arg(docLabel, scans.join(QStringLiteral(", ")));
                        pdfPartial = true;
                        checksSkipped << QStringLiteral("pages_without_text_layer");
                        addIncompleteReason(QStringLiteral("%1: страницы без текстового слоя не прочитаны (%2)").arg(docLabel, scans.join(QStringLiteral(", "))));
                    }
                    if (!expectedCode.isEmpty()) {
                        QString pdfText;
                        for (const AiPdfPageContent &pc : specRead.pages) for (const AiPdfTextFragment &f : pc.fragments) pdfText += f.text + QLatin1Char(' ');
                        if (!pdfText.trimmed().isEmpty() && !containsCode(pdfText, expectedCode)) {
                            addFinding(QStringLiteral("warning"), QStringLiteral("Реквизиты комплекта"), docLabel, plotId,
                                       QStringLiteral("В тексте PDF не найден ожидаемый шифр проекта «%1».").arg(expectedCode),
                                       QStringLiteral("Сверьте шифр в основной надписи и на титульном листе."));
                        }
                    }
                    if (spec.specTables > 0) {
                        checksPerformed << QStringLiteral("extract_pdf_specification");
                        pdfSpecTables += spec.specTables;
                        pdfSpecSources.append(spec.items);
                        reconcileInputVersions.append(QJsonObject{
                            {QStringLiteral("file"), docLabel},
                            {QStringLiteral("file_path"), path},
                            {QStringLiteral("format"), ext},
                            {QStringLiteral("role"), QStringLiteral("specification")},
                            {QStringLiteral("sha256"), specRead.documentSha256}
                        });
                    }
                    for (const QJsonValue &uv : spec.uncertainItems) {
                        const QJsonObject u = uv.toObject();
                        const QString address = u.value(QStringLiteral("address")).toString();
                        const QString why = u.value(QStringLiteral("reason")).toString();
                        pdfPartial = true;
                        ++pdfUncertainCount;
                        checksSkipped << QStringLiteral("uncertain_quantity_%1").arg(address);
                        addFinding(QStringLiteral("warning"), QStringLiteral("PDF / неполные количества"), docLabel, plotId,
                                   QStringLiteral("[%1] %2 — %3").arg(address, u.value(QStringLiteral("name")).toString(), why),
                                   QStringLiteral("Проверьте строку спецификации в PDF: в сверку количеств она не вошла."));
                        addIncompleteReason(QStringLiteral("%1 (%2): %3").arg(docLabel, address, why));
                    }
                } else {
                    pdfPartial = true;
                    fileErrors << specRead.error;
                    checksSkipped << QStringLiteral("extract_pdf_specification");
                    addIncompleteReason(QStringLiteral("%1: таблицы PDF не прочитаны (%2)").arg(docLabel, specRead.error));
                }
                ++pdfFilesChecked;
                if (pdfPartial) ++partiallyCheckedCount;
                else ++checkedCount;
                filesStatusArr.append(QJsonObject{
                    {"document", docLabel},
                    {"file_path", path},
                    {"format", ext},
                    {"status", pdfPartial ? QStringLiteral("partially_checked") : QStringLiteral("checked")},
                    {"truncated", false},
                    {"checks_performed", QJsonArray::fromStringList(checksPerformed)},
                    {"checks_skipped", QJsonArray::fromStringList(checksSkipped)},
                    {"errors", QJsonArray::fromStringList(fileErrors)}
                });
            } else {
                const QString pErr = pr.value("error").toString(QStringLiteral("Ошибка инспекции PDF."));
                fileErrors << pErr;
                checksSkipped << QStringLiteral("inspect_pdf_booklet");
                addFinding(QStringLiteral("critical"), QStringLiteral("Чтение PDF-тома"), docLabel, plotId,
                           QStringLiteral("Не удалось проверить PDF-том: %1").arg(pErr),
                           QStringLiteral("Проверьте целостность PDF-файла."));
                addIncompleteReason(QStringLiteral("%1: ошибка проверки PDF (%2)").arg(docLabel, pErr));
                ++failedCount;
                filesStatusArr.append(QJsonObject{
                    {"document", docLabel},
                    {"file_path", path},
                    {"format", ext},
                    {"status", QStringLiteral("failed")},
                    {"truncated", false},
                    {"checks_performed", QJsonArray{}},
                    {"checks_skipped", QJsonArray::fromStringList(checksSkipped)},
                    {"errors", QJsonArray::fromStringList(fileErrors)}
                });
            }
        }
        else {
            ++unsupportedCount;
            const QString uMsg = QStringLiteral("Формат файла '%1' (.%2) не поддерживается сводным аудитом.").arg(docLabel, ext);
            addFinding(QStringLiteral("warning"), QStringLiteral("Неподдерживаемый формат"), docLabel, plotId,
                       uMsg,
                       QStringLiteral("Поддерживаются форматы .dwg, .dxf, .xlsx, .xls, .docx, .doc, .rtf, .pdf."));
            addIncompleteReason(uMsg);
            filesStatusArr.append(QJsonObject{
                {"document", docLabel},
                {"file_path", path},
                {"format", ext},
                {"status", QStringLiteral("unsupported")},
                {"truncated", false},
                {"checks_performed", QJsonArray{}},
                {"checks_skipped", QJsonArray{QStringLiteral("all")}},
                {"errors", QJsonArray{uMsg}}
            });
        }
    }

    // E. Cross-check equipment/block quantities between DWG drawings and Excel specifications via AiReconciliationEngine (B03)!
    QJsonArray crossMatches;
    bool crossCheckExecuted = false;
    QString crossCheckStatus = QStringLiteral("not_executed");
    QString crossCheckReason;
    AiReconciliationResult reconcileResult;
    reconcileResult.countingScope = AiReconciliationEngine::countingScopeName(
        AiReconciliationEngine::parseCountingScope(args.value(QStringLiteral("counting_scope")).toString()));

    // Without Excel tables the specification of the PDF volume or of the Word document takes their place.
    const bool specFromPdf = !excelRequested && pdfSpecTables > 0;
    const bool specFromWord = !excelRequested && !specFromPdf && wordSpecTables > 0;
    const QString specKind = specFromPdf ? QStringLiteral("PDF") : specFromWord ? QStringLiteral("Word") : QStringLiteral("Excel");
    const QList<AiReconcileSpecSource> &mainSpecSources = specFromPdf ? pdfSpecSources : specFromWord ? wordSpecSources : reconcileSpecSources;
    const bool specTruncated = specFromPdf ? pdfUncertainCount > 0 : specFromWord ? wordUncertainCount > 0 : excelTruncated;
    if (rowsOut) *rowsOut = AiAuditedQuantities{reconcileDwgInserts, dwgMeasuredCandidates, mainSpecSources};
    AiReconciliationOptions recOpts;
    {
        // Sort input versions deterministically by file name & sha256 so input order never changes results
        QList<QJsonObject> verList;
        for (const QJsonValue &vv : reconcileInputVersions) verList.append(vv.toObject());
        std::sort(verList.begin(), verList.end(), [](const QJsonObject &a, const QJsonObject &b) {
            if (a.value(QStringLiteral("file")).toString() != b.value(QStringLiteral("file")).toString()) {
                return a.value(QStringLiteral("file")).toString() < b.value(QStringLiteral("file")).toString();
            }
            return a.value(QStringLiteral("sha256")).toString() < b.value(QStringLiteral("sha256")).toString();
        });
        QJsonArray sortedVersions;
        for (const QJsonObject &vo : verList) sortedVersions.append(vo);

        recOpts.countingScope = AiReconciliationEngine::parseCountingScope(
            args.value(QStringLiteral("counting_scope")).toString());
        recOpts.dedupPaperSpaceDuplicates = args.value(QStringLiteral("dedup_paper_repeats")).toBool(false);
        recOpts.inputVersions = sortedVersions;

        const QJsonObject dictObj = args.value(QStringLiteral("project_dictionary")).toObject();
        for (auto it = dictObj.constBegin(); it != dictObj.constEnd(); ++it) {
            recOpts.projectDictionary.insert(it.key(), it.value().toString());
        }
        for (const QJsonValue &uv : args.value(QStringLiteral("allowed_units")).toArray()) {
            recOpts.allowedUnits.insert(AiReconciliationEngine::normalizeUnit(uv.toString()));
        }
    }

    if (dwgRequested && (excelRequested || specFromPdf || specFromWord)) {
        if (!dwgContractValid) {
            crossCheckReason = dwgContractReason;
        } else if (dwgInspectFailed || excelReadFailed) {
            crossCheckReason = QStringLiteral("Сверка DWG ↔ %1 не выполнена из-за ошибки чтения DWG или %1.").arg(specKind);
        } else if ((reconcileDwgInserts.isEmpty() && dwgMeasuredCandidates.isEmpty()) || mainSpecSources.isEmpty()) {
            crossCheckReason = reconcileDwgInserts.isEmpty() && dwgMeasuredCandidates.isEmpty()
                ? QStringLiteral("Сверка DWG ↔ %1 не выполнена: в чертежах DWG не найдено учитываемых блоков.").arg(specKind)
                : QStringLiteral("Сверка DWG ↔ %1 не выполнена: в спецификациях %1 не найдено подходящих строк с количеством.").arg(specKind);
        } else {
            crossCheckExecuted = true;
            crossCheckStatus = (dwgTruncated || specTruncated) ? QStringLiteral("partial") : QStringLiteral("executed");
            crossCheckReason = (dwgTruncated || specTruncated)
                ? (specFromPdf || specFromWord ? QStringLiteral("Сверка DWG ↔ %1 выполнена частично: прочитаны не все количества.").arg(specKind)
                               : QStringLiteral("Сверка выполнена частично: входные данные были усечены лимитами чтения."))
                : QStringLiteral("Двусторонняя сверка позиций DWG ↔ %1 выполнена.").arg(specKind);

            // Only promote DWG measured layer lengths/areas when they correspond to a non-discrete (length/area/volume)
            // spec key or project dictionary rule, preventing unrelated drafting layers from flooding only_in_dwg.
            if (!dwgMeasuredCandidates.isEmpty()) {
                QSet<QString> measuredSpecKeys, assumedUnitFiles;
                for (const AiReconcileSpecSource &src : mainSpecSources) {
                    const QString dim = AiReconciliationEngine::unitDimension(src.unit);
                    if (dim == QLatin1String("length") || dim == QLatin1String("area") || dim == QLatin1String("volume")) {
                        for (const QString &kt : {src.mark, src.name}) {
                            const QString nk = AiReconciliationEngine::normalizeKey(kt);
                            if (!nk.isEmpty()) measuredSpecKeys.insert(nk);
                        }
                    }
                }
                for (const AiReconcileDwgInsert &mc : dwgMeasuredCandidates) {
                    const QString nk = AiReconciliationEngine::normalizeKey(mc.name);
                    bool matched = measuredSpecKeys.contains(nk);
                    if (!matched) {
                        const auto dit = recOpts.projectDictionary.constFind(mc.name);
                        if (dit != recOpts.projectDictionary.constEnd()) {
                            matched = measuredSpecKeys.contains(AiReconciliationEngine::normalizeKey(dit.value()));
                        }
                    }
                    if (matched) {
                        reconcileDwgInserts.append(mc);
                        if (mc.sourceKind.endsWith(QLatin1String("assumed_mm"))) assumedUnitFiles.insert(mc.file);
                    }
                }
                QStringList assumed = assumedUnitFiles.values();
                assumed.sort();
                for (const QString &f : std::as_const(assumed)) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("Сверка DWG ↔ Спецификация (единицы)"), f, 0,
                               QStringLiteral("В чертеже не указаны единицы ($INSUNITS). Длины и площади по слоям посчитаны в предположении, что единица чертежа — миллиметр."),
                               QStringLiteral("Укажите единицы чертежа и повторите сверку."));
                }
            }

            reconcileResult = AiReconciliationEngine::reconcile(reconcileDwgInserts, mainSpecSources, recOpts);

            for (const AiReconciliationEntry &e : reconcileResult.items) {
                const QJsonObject firstSpecSrc = e.specSources.isEmpty() ? QJsonObject{} : e.specSources.first().toObject();
                const QString specAddress = firstSpecSrc.value(QStringLiteral("address")).toString();
                const QString specQtyRef = firstSpecSrc.value(QStringLiteral("qty_ref")).toString();

                if (e.resultType == QLatin1String("matched") ||
                    e.resultType == QLatin1String("quantity_mismatch") ||
                    e.resultType == QLatin1String("unit_mismatch") ||
                    e.resultType == QLatin1String("ambiguous")) {
                    crossMatches.append(QJsonObject{
                        {"item_key", e.itemKey},
                        {"rule_id", e.ruleId},
                        {"result_type", e.resultType},
                        {"dwg_item", e.dwgItem},
                        {"spec_item", e.specItem},
                        {"dwg_qty", e.dwgQty},
                        {"spec_qty", e.specQty},
                        {"delta", e.delta},
                        {"abs_diff", e.absDiff},
                        {"unit", e.unit},
                        {"unit_compatible", e.unitCompatible},
                        {"spec_qty_ref", specQtyRef},
                        {"spec_address", specAddress},
                        {"spec_sources", e.specSources},
                        {"match", e.resultType == QLatin1String("matched")},
                        {"dwg_inserts", e.dwgSources},
                        {"candidates", e.candidates},
                        {"input_versions", e.inputVersions},
                        {"explanation", e.explanation}
                    });
                }

                if (e.resultType == QLatin1String("quantity_mismatch")) {
                    const QString addrHint = specAddress.isEmpty() ? QStringLiteral("адрес не определён") : specAddress;
                    addFinding(QStringLiteral("critical"), QStringLiteral("Сверка DWG ↔ Спецификация"),
                               QStringLiteral("%1 ↔ %2").arg(e.dwgItem, e.specItem), 0,
                               QStringLiteral("Расхождение количества на %1 [%2]: на чертежах DWG — %3, в спецификации %6 (%4) — %5!")
                                   .arg(e.absDiff, 0, 'g', 6)
                                   .arg(e.ruleId)
                                   .arg(e.dwgQty, 0, 'g', 6)
                                   .arg(addrHint)
                                   .arg(e.specQty, 0, 'g', 6)
                                   .arg(specKind),
                               QStringLiteral("Актуализируйте количество в ячейке %1 или проверьте расстановку блоков на чертеже.").arg(addrHint));
                } else if (e.resultType == QLatin1String("unit_mismatch")) {
                    addFinding(QStringLiteral("critical"), QStringLiteral("Сверка DWG ↔ Спецификация (единицы)"),
                               QStringLiteral("%1 ↔ %2").arg(e.dwgItem, e.specItem), 0,
                               e.explanation,
                               QStringLiteral("Приведите единицы измерения в спецификации к штучному учёту или задайте правило пересчёта."));
                } else if (e.resultType == QLatin1String("ambiguous")) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("Сверка DWG ↔ Спецификация (неоднозначность)"),
                               e.dwgItem, 0,
                               e.explanation,
                               e.ruleId == QLatin1String("repeated_in_documents")
                                   ? QStringLiteral("Уточните, повторяют документы друг друга или дополняют, и оставьте в сверке один из них либо сумму.")
                                   : QStringLiteral("Добавьте однозначное сопоставление в словарь проекта (project_dictionary)."));
                } else if (e.resultType == QLatin1String("only_in_dwg")) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("Сверка DWG ↔ Спецификация"), e.dwgItem, 0,
                               QStringLiteral("Блок/элемент «%1» (на чертежах: %2 шт.) не найден в спецификации %3.")
                                   .arg(e.dwgItem).arg(e.dwgQty, 0, 'g', 6).arg(specKind),
                               QStringLiteral("Проверьте, включена ли позиция в спецификацию оборудования/материалов."));
                } else if (e.resultType == QLatin1String("only_in_spec")) {
                    const QString addrHint = specAddress.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(specAddress);
                    addFinding(QStringLiteral("warning"), QStringLiteral("Сверка DWG ↔ Спецификация"), e.specItem, 0,
                               QStringLiteral("Позиция спецификации «%1»%2 (кол-во: %3%4) отсутствует на чертежах DWG.")
                                   .arg(e.specItem, addrHint)
                                   .arg(e.specQty, 0, 'g', 6)
                                   .arg(e.unit.isEmpty() ? QString() : (QStringLiteral(" ") + e.unit)),
                               QStringLiteral("Проверьте расстановку соответствующего блока на чертеже или правило словаря проекта."));
                }
            }
        }
        if (!crossCheckExecuted) {
            addIncompleteReason(crossCheckReason);
        }
    } else if (dwgRequested) {
        crossCheckReason = pdfUnreadPages.isEmpty()
            ? QStringLiteral("В комплекте нет таблиц Excel или спецификаций в PDF для двусторонней сверки с DWG.")
            : QStringLiteral("В комплекте нет таблиц Excel, а страницы PDF без текстового слоя не читались (%1).").arg(pdfUnreadPages.join(QStringLiteral("; ")));
    } else if (excelRequested) {
        crossCheckReason = QStringLiteral("В комплекте нет чертежей DWG/DXF для двусторонней сверки со спецификациями Excel.");
    } else {
        crossCheckReason = QStringLiteral("В комплекте нет пары DWG + Excel для двусторонней сверки.");
    }

    // E1. The specification printed in the PDF volume against the Excel BOQ
    QJsonObject pdfExcelCheck{{"executed", false}, {"pdf_spec_tables", pdfSpecTables}, {"pdf_positions", pdfSpecSources.size()},
                              {"pdf_uncertain_quantities", pdfUncertainCount}};
    if (!pdfUnreadPages.isEmpty()) {
        pdfExcelCheck.insert(QStringLiteral("pages_without_text_layer"), QJsonArray::fromStringList(pdfUnreadPages));
    }
    bool pdfExcelSkipped = false;
    if (pdfSpecTables > 0 && excelRequested) {
        if (excelReadFailed || pdfSpecSources.isEmpty() || reconcileSpecSources.isEmpty()) {
            pdfExcelSkipped = true;
            const QString why = excelReadFailed ? QStringLiteral("Сверка PDF ↔ Excel не выполнена из-за ошибки чтения Excel.")
                                                : QStringLiteral("Сверка PDF ↔ Excel не выполнена: в одном из документов нет строк с количеством.");
            pdfExcelCheck.insert(QStringLiteral("reason"), why);
            addIncompleteReason(why);
        } else {
            const QJsonObject rec = AiReconciliationEngine::reconcileSpecifications(pdfSpecSources, reconcileSpecSources, recOpts);
            for (auto it = rec.constBegin(); it != rec.constEnd(); ++it) pdfExcelCheck.insert(it.key(), it.value());
            pdfExcelCheck.insert(QStringLiteral("executed"), true);
            pdfExcelCheck.insert(QStringLiteral("status"), pdfUncertainCount > 0 || excelTruncated ? QStringLiteral("partial")
                                                                                                 : QStringLiteral("executed"));
            const auto where = [](const QJsonObject &side) {
                QStringList a;
                for (const QJsonValue &s : side.value(QStringLiteral("sources")).toArray()) {
                    a << s.toObject().value(QStringLiteral("address")).toString();
                }
                return a.join(QStringLiteral(", "));
            };
            const auto amount = [](const QJsonObject &side) {
                if (!side.contains(QStringLiteral("qty"))) return QStringLiteral("в разных единицах (%1)").arg(side.value(QStringLiteral("unit")).toString());
                return (QString::number(side.value(QStringLiteral("qty")).toDouble(), 'g', 10) + QLatin1Char(' ') +
                        side.value(QStringLiteral("unit")).toString()).trimmed();
            };
            const QString category = QStringLiteral("Сверка PDF-спецификация ↔ Excel");
            for (const QJsonValue &iv : rec.value(QStringLiteral("items")).toArray()) {
                const QJsonObject it = iv.toObject();
                const QString type = it.value(QStringLiteral("result_type")).toString();
                const QJsonObject l = it.value(QStringLiteral("left")).toObject(), r = it.value(QStringLiteral("right")).toObject();
                if (type == QLatin1String("matched")) continue;
                if (type == QLatin1String("quantity_mismatch") || type == QLatin1String("unit_mismatch")) {
                    addFinding(QStringLiteral("critical"), category, l.value(QStringLiteral("item")).toString(), 0,
                               QStringLiteral("%1 PDF (%2): %3; Excel (%4): %5.")
                                   .arg(it.value(QStringLiteral("explanation")).toString(), where(l), amount(l), where(r), amount(r)),
                               QStringLiteral("Выясните, какая из спецификаций актуальна, и выпустите их в одной редакции."));
                } else {
                    const bool onlyExcel = type == QLatin1String("only_in_right");
                    const QJsonObject s = onlyExcel ? r : l;
                    addFinding(QStringLiteral("warning"), category, s.value(QStringLiteral("item")).toString(), 0,
                               QStringLiteral("%1 (%2): %3. %4").arg(onlyExcel ? QStringLiteral("Только в Excel") : QStringLiteral("Только в PDF"),
                                                                    where(s), amount(s), it.value(QStringLiteral("explanation")).toString()),
                               QStringLiteral("Проверьте полноту второй спецификации или добавьте правило в словарь проекта."));
                }
            }
        }
    }

    // E1b. Every other pair of specifications: Word against Excel or PDF, and two documents of one kind.
    QJsonArray specComparisons;
    bool specPairCompared = pdfExcelCheck.value(QStringLiteral("executed")).toBool();
    const auto labelsOf = [](const QList<AiReconcileSpecSource> &rows) {
        QStringList l;
        for (const AiReconcileSpecSource &r : rows) if (!l.contains(r.file)) l << r.file;
        l.sort();
        return l;
    };
    const auto compareSpecs = [&](const QList<AiReconcileSpecSource> &a, const QList<AiReconcileSpecSource> &b, bool sameKind) {
        const QJsonObject rec = AiReconciliationEngine::reconcileSpecifications(a, b, recOpts);
        const QString left = labelsOf(a).join(QStringLiteral(", ")), right = labelsOf(b).join(QStringLiteral(", "));
        QJsonArray differences;
        QStringList onlyLeft, onlyRight;
        int common = 0;
        for (const QJsonValue &iv : rec.value(QStringLiteral("items")).toArray()) {
            const QJsonObject it = iv.toObject();
            const QString type = it.value(QStringLiteral("result_type")).toString();
            const QJsonObject l = it.value(QStringLiteral("left")).toObject(), r = it.value(QStringLiteral("right")).toObject();
            const bool both = !l.isEmpty() && !r.isEmpty();
            common += both;
            if (type == QLatin1String("matched")) continue;
            differences.append(it);
            if (sameKind && !both) { // two books usually describe different parts: named once per pair, not one by one
                (l.isEmpty() ? onlyRight : onlyLeft) << (l.isEmpty() ? r : l).value(QStringLiteral("item")).toString();
                continue;
            }
            const auto describe = [](const QJsonObject &side) {
                QStringList at;
                for (const QJsonValue &v : side.value(QStringLiteral("sources")).toArray()) at << v.toObject().value(QStringLiteral("address")).toString();
                const QString qty = side.contains(QStringLiteral("qty")) ? QString::number(side.value(QStringLiteral("qty")).toDouble(), 'g', 10) : QStringLiteral("разные единицы");
                return QStringLiteral("%1 %2 (%3)").arg(qty, side.value(QStringLiteral("unit")).toString(), at.join(QStringLiteral(", "))).simplified();
            };
            const QJsonObject s = l.isEmpty() ? r : l;
            const QString item = s.value(QStringLiteral("item")).toString(), why = it.value(QStringLiteral("explanation")).toString();
            if (both) {
                addFinding(!sameKind && type != QLatin1String("ambiguous") ? QStringLiteral("critical") : QStringLiteral("warning"),
                           QStringLiteral("Сверка спецификаций"), item, 0,
                           QStringLiteral("%1 «%2»: %3; «%4»: %5.").arg(why, left, describe(l), right, describe(r)),
                           sameKind ? QStringLiteral("Если документы описывают разные части объекта, разница ожидаема; иначе выпустите их в одной редакции.")
                                    : QStringLiteral("Выясните, какой из документов актуален, и выпустите их в одной редакции."));
            } else {
                addFinding(QStringLiteral("warning"), QStringLiteral("Сверка спецификаций"), item, 0,
                           QStringLiteral("Только в «%1»: %2. %3").arg(l.isEmpty() ? right : left, describe(s), l.isEmpty() ? QStringLiteral("Позиции нет в «%1».").arg(left)
                                                                       : type == QLatin1String("ambiguous") ? why : QStringLiteral("Позиции нет в «%1».").arg(right)),
                           QStringLiteral("Проверьте полноту второго документа или добавьте правило в словарь проекта."));
            }
        }
        if (common > 0 && !(onlyLeft.isEmpty() && onlyRight.isEmpty())) {
            const auto list = [](const QStringList &items) {
                if (items.isEmpty()) return QStringLiteral("нет");
                return items.mid(0, 20).join(QStringLiteral("; ")) + (items.size() > 20 ? QStringLiteral(" и ещё %1").arg(items.size() - 20) : QString());
            };
            addFinding(QStringLiteral("info"), QStringLiteral("Сверка спецификаций"), left + QStringLiteral(" ↔ ") + right, 0,
                       QStringLiteral("Общих позиций: %1. Только в «%2»: %3. Только в «%4»: %5.").arg(QString::number(common), left, list(onlyLeft), right, list(onlyRight)),
                       QStringLiteral("Если документы описывают разные части объекта, это ожидаемо. Если это редакции одной спецификации, проверьте добавленные и пропавшие позиции."));
        }
        specPairCompared = specPairCompared || common > 0 || !sameKind;
        specComparisons.append(QJsonObject{{QStringLiteral("left"), left}, {QStringLiteral("right"), right}, {QStringLiteral("common_items"), common},
                                           {QStringLiteral("counts"), rec.value(QStringLiteral("counts"))}, {QStringLiteral("differences"), differences}});
    };
    if (!wordSpecSources.isEmpty() && (!reconcileSpecSources.isEmpty() || !pdfSpecSources.isEmpty())) {
        compareSpecs(wordSpecSources, reconcileSpecSources.isEmpty() ? pdfSpecSources : reconcileSpecSources, false);
    }
    for (const QList<AiReconcileSpecSource> *kind : {&reconcileSpecSources, &wordSpecSources, &pdfSpecSources}) {
        const QStringList docs = labelsOf(*kind);
        const auto rowsOf = [&](const QString &doc) {
            QList<AiReconcileSpecSource> rows;
            for (const AiReconcileSpecSource &r : *kind) if (r.file == doc) rows << r;
            return rows;
        };
        for (qsizetype a = 0; a < docs.size(); ++a) for (qsizetype b = a + 1; b < docs.size(); ++b) compareSpecs(rowsOf(docs.at(a)), rowsOf(docs.at(b)), true);
    }

    // What each side holds on its own, for the change register: the same keys, scope and units as in the reconciliation
    AiReconciliationOptions sideOpts = recOpts;
    for (const AiReconcileSpecSource &r : mainSpecSources) for (const QString &n : {r.mark, r.name}) sideOpts.knownItemKeys.insert(AiReconciliationEngine::normalizeKey(n));
    for (const AiReconcileDwgInsert &i : std::as_const(reconcileDwgInserts)) sideOpts.knownItemKeys.insert(AiReconciliationEngine::normalizeKey(i.name.isEmpty() ? i.blockName : i.name));
    sideOpts.knownItemKeys.remove(QString());
    const auto extracted = [&](const QList<AiReconcileDwgInsert> &inserts, const QList<AiReconcileSpecSource> &rows) {
        QJsonObject o;
        const AiReconciliationResult one = AiReconciliationEngine::reconcile(inserts, rows, sideOpts);
        for (const AiReconciliationEntry &e : one.items) {
            const bool drawing = !e.dwgItem.isEmpty();
            o.insert(e.itemKey, QJsonObject{{QStringLiteral("name"), drawing ? e.dwgItem : e.specItem},
                                            {QStringLiteral("qty"), drawing ? e.dwgQty : e.specQty}, {QStringLiteral("unit"), e.unit}});
        }
        return o;
    };
    const QJsonObject dwgItems = extracted(reconcileDwgInserts, {});
    const QJsonObject specItems = extracted({}, mainSpecSources);

    const QJsonObject crossCheckObj{
        {"spec_source", specKind.toLower()},
        {"status", crossCheckStatus},
        {"executed", crossCheckExecuted},
        {"reason", crossCheckReason},
        {"dwg_contract_valid", dwgContractValid},
        {"dwg_source_status", dwgSourceStatus},
        {"dwg_items_count", dwgItems.size()},
        {"spec_items_count", specItems.size()},
        {"matched_pairs", crossMatches.size()}
    };

    // E2. Inter-discipline DWG clash coordination (AiDwgCore Milestone 8) when 2+ DWG drawings audited
    QString coordCompositePng;
    QJsonArray coordClashZooms;
    int coordClashesCount = 0;
    bool coordExecuted = false;
    QString coordReason;
    if (checkDwgClashes && dwgCoordList.size() >= 2) {
        const QJsonObject coordRes = AiDwgEngine::coordinateDwgDrawings(QJsonObject{
            {"drawings", dwgCoordList},
            {"render_composite_png", true},
            {"max_clash_zooms", 3}
        });
        if (coordRes.value("ok").toBool()) {
            coordExecuted = true;
            const QJsonObject cr = coordRes.value("result").toObject();
            coordClashesCount = cr.value("total_clashes").toInt(0);
            coordCompositePng = cr.value("composite_image_path").toString(cr.value("composite_png").toString());
            coordClashZooms = cr.value("clash_zoom_images").toArray();
            const QJsonArray clashes = cr.value("clashes").toArray();
            int addedCl = 0;
            for (const QJsonValue &cv : clashes) {
                if (addedCl++ >= 25) break;
                const QJsonObject co = cv.toObject();
                const QString dA = co.value("discipline_a").toString();
                const QString dB = co.value("discipline_b").toString();
                const QString kind = co.value("kind").toString(QStringLiteral("пересечение"));
                const double cx = co.value("x").toDouble();
                const double cy = co.value("y").toDouble();
                const QString sev = co.value("severity").toString().toLower() == QLatin1String("high")
                    ? QStringLiteral("critical") : QStringLiteral("warning");
                addFinding(sev,
                           QStringLiteral("Междисциплинарные коллизии DWG"),
                           QStringLiteral("%1 ↔ %2").arg(dA, dB),
                           0,
                           QStringLiteral("Коллизия #%1 (%2) между «%3» и «%4» в коорд. (X=%5, Y=%6).")
                               .arg(co.value("id").toInt(addedCl))
                               .arg(kind, dA, dB)
                               .arg(cx, 0, 'f', 0)
                               .arg(cy, 0, 'f', 0),
                           QStringLiteral("Устраните пересечение трасс/конструкций по сводному плану координации."));
            }
        } else {
            coordReason = coordRes.value("error").toString(QStringLiteral("Ошибка координации DWG."));
            addFinding(QStringLiteral("warning"), QStringLiteral("Междисциплинарная координация DWG"), QStringLiteral("Комплект DWG"), 0,
                       QStringLiteral("Не удалось выполнить координацию коллизий DWG: %1").arg(coordReason),
                       QStringLiteral("Проверьте корректность файлов DWG."));
            addIncompleteReason(QStringLiteral("Координация коллизий DWG не выполнена: %1").arg(coordReason));
        }
    }

    // F. Merge any pre-computed DB findings passed in from AiAgentService (consist gaps, expired TU)
    for (const QJsonValue &ef : args.value("extra_findings").toArray()) {
        const QJsonObject fo = ef.toObject();
        addFinding(fo.value("severity").toString(QStringLiteral("warning")),
                   fo.value("category").toString(AiHostRegistry::identity().storageLabelNom),
                   fo.value("document").toString(),
                   fo.value("plot_id").toInt(0),
                   fo.value("problem").toString(),
                   fo.value("recommendation").toString());
    }

    // F2. No pair of documents had quantities to compare: "no findings" would read as "no contradictions".
    const bool nothingCompared = filesArr.size() > 1 && !crossCheckExecuted && !specPairCompared && !coordExecuted;
    if (nothingCompared) {
        addIncompleteReason(QStringLiteral("Содержание документов между собой не сопоставлялось: нет двух документов с общими позициями "
                                           "(таблица с наименованием или маркой и количеством, блоки чертежа)."));
    }
    QJsonArray notCompared{
        QStringLiteral("Площади, отметки, нагрузки, размеры и классы материалов, записанные текстом, между документами не сравниваются."),
        QStringLiteral("Редакции (номера изменений) и номера листов между документами не сравниваются.")
    };
    if (expectedCode.isEmpty()) notCompared.append(QStringLiteral("Шифр проекта не проверялся: он не задан в expected_meta.code."));
    if (expectedStage.isEmpty()) notCompared.append(QStringLiteral("Стадия не проверялась: она не задана в expected_meta.stage."));
    else if (wordFilesChecked + excelFilesChecked + pdfFilesChecked > 0) notCompared.append(QStringLiteral("Стадия проверяется только в штампах DWG, в Word, Excel и PDF не проверялась."));

    const bool incomplete = nothingCompared || (failedCount > 0) || (missingCount > 0) || (partiallyCheckedCount > 0) ||
                            (unsupportedCount > 0) || !dwgContractValid ||
                            (dwgRequested && (excelRequested || specFromPdf || specFromWord) && !crossCheckExecuted) || pdfExcelSkipped ||
                            (checkDwgClashes && dwgCoordList.size() >= 2 && !coordExecuted);

    QJsonArray rulesSummary{
        QJsonObject{{"rule", QStringLiteral("dwg_audit_and_inspect")},
                    {"status", !dwgRequested ? QStringLiteral("not_applicable") : (dwgInspectFailed ? QStringLiteral("failed") : (dwgTruncated ? QStringLiteral("partial") : QStringLiteral("executed")))}},
        QJsonObject{{"rule", QStringLiteral("excel_formulas_and_structure")},
                    {"status", !excelRequested ? QStringLiteral("not_applicable") : (excelReadFailed ? QStringLiteral("failed") : (excelTruncated ? QStringLiteral("partial") : QStringLiteral("executed")))}},
        QJsonObject{{"rule", QStringLiteral("cross_check_dwg_spec")},
                    {"status", crossCheckStatus},
                    {"reason", crossCheckReason}},
        QJsonObject{{"rule", QStringLiteral("cross_check_pdf_excel")},
                    {"status", pdfSpecTables == 0 || !excelRequested ? QStringLiteral("not_applicable")
                                                                     : (pdfExcelSkipped ? QStringLiteral("not_executed") : pdfExcelCheck.value(QStringLiteral("status")).toString())}},
        QJsonObject{{"rule", QStringLiteral("dwg_clash_coordination")},
                    {"status", (!checkDwgClashes || dwgCoordList.size() < 2) ? QStringLiteral("not_applicable") : (coordExecuted ? QStringLiteral("executed") : QStringLiteral("failed"))}}
    };

    const QString statusStr = criticalCount > 0
        ? QStringLiteral("errors")
        : (incomplete ? QStringLiteral("incomplete") : (warningCount > 0 ? QStringLiteral("warnings") : QStringLiteral("ok")));

    QJsonObject res{
        {"files_checked", QJsonObject{
            {"dwg", dwgFilesChecked},
            {"excel", excelFilesChecked},
            {"word", wordFilesChecked},
            {"pdf", pdfFilesChecked},
            {"total", filesArr.size()}
        }},
        {"files_summary", QJsonObject{
            {"requested", filesArr.size()},
            {"checked", checkedCount},
            {"partially_checked", partiallyCheckedCount},
            {"failed", failedCount},
            {"missing", missingCount},
            {"unsupported", unsupportedCount}
        }},
        {"files_status", filesStatusArr},
        {"excel_reader", QJsonObject{
            {"full_range", true},
            {"rows_scanned", excelRowsScanned},
            {"hidden_rows_skipped", excelHiddenSkipped},
            {"totals_rows_skipped", excelTotalsSkipped},
            {"uncertain_quantities_count", excelUncertainCount},
            {"has_uncertain_quantities", excelHasUncertainQty}
        }},
        {"rules_summary", rulesSummary},
        {"cross_check", crossCheckObj},
        {"cross_check_pdf_excel", pdfExcelCheck},
        {"complete", !incomplete},
        {"incomplete", incomplete},
        {"incomplete_reasons", QJsonArray::fromStringList(incompleteReasons)},
        {"critical_count", criticalCount},
        {"warning_count", warningCount},
        {"info_count", infoCount},
        {"total_findings", findings.size()},
        {"cross_matches", crossMatches},
        {"reconciliation", reconcileResult.toJson()},
        {"extracted_quantities", QJsonObject{{QStringLiteral("dwg"), dwgItems}, {QStringLiteral("spec"), specItems}}},
        {"specification_comparisons", specComparisons},
        {"not_compared", notCompared},
        {"findings", findings},
        {"status", statusStr}
    };
    if (dwgCoordList.size() >= 2 && checkDwgClashes) {
        res.insert("coordination_clashes_count", coordClashesCount);
        if (!coordCompositePng.isEmpty() && QFileInfo::exists(coordCompositePng)) {
            res.insert("composite_png", coordCompositePng);
        }
        if (!coordClashZooms.isEmpty()) {
            res.insert("clash_zoom_images", coordClashZooms);
        }
    }

    // Optional GIP consolidated remarks sheet in Word (.docx) and/or Excel (.xlsx)
    if ((buildReportDocx || buildReportXlsx) && (!findings.isEmpty() || incomplete)) {
        QJsonArray repRows;
        int n = 1;
        for (const QJsonValue &fv : findings) {
            const QJsonObject fo = fv.toObject();
            const QString sevRu = fo.value("severity").toString() == QLatin1String("critical")
                ? QStringLiteral("Критично")
                : (fo.value("severity").toString() == QLatin1String("warning") ? QStringLiteral("Замечание") : QStringLiteral("Инфо"));
            repRows.append(QJsonArray{
                QString::number(n++),
                sevRu,
                fo.value("category").toString(),
                fo.value("document").toString(),
                fo.value("problem").toString(),
                fo.value("recommendation").toString()
            });
        }
        const QJsonArray repHeaders{
            QStringLiteral("№"), QStringLiteral("Уровень"), QStringLiteral("Раздел проверки"),
            QStringLiteral("Документ"), QStringLiteral("Выявленное замечание"), QStringLiteral("Рекомендация")
        };

        QJsonArray skipRows;
        if (!crossCheckExecuted && (dwgRequested || excelRequested)) {
            skipRows.append(QJsonArray{QStringLiteral("Правило"), QStringLiteral("Сверка DWG ↔ Excel"), crossCheckStatus, crossCheckReason});
        }
        for (const QJsonValue &fsv : filesStatusArr) {
            const QJsonObject fso = fsv.toObject();
            const QString fst = fso.value("status").toString();
            if (fst != QLatin1String("checked")) {
                QStringList sk;
                for (const QJsonValue &sv : fso.value("checks_skipped").toArray()) sk << sv.toString();
                for (const QJsonValue &ev : fso.value("errors").toArray()) sk << ev.toString();
                skipRows.append(QJsonArray{
                    QStringLiteral("Файл"),
                    fso.value("document").toString(),
                    fst,
                    sk.join(QStringLiteral("; "))
                });
            }
        }
        for (const QString &ir : incompleteReasons) {
            skipRows.append(QJsonArray{QStringLiteral("Ограничение"), QStringLiteral("Полнота аудита"), QStringLiteral("incomplete"), ir});
        }
        const QJsonArray skipHeaders{
            QStringLiteral("Объект"), QStringLiteral("Наименование"), QStringLiteral("Состояние"), QStringLiteral("Причина / пропуски")
        };

        const QString reportOutDir = AiFileBoundaryPolicy::resolveDefaultOutputDir(args, AiCadOfficeEngine::defaultTempDir());
        if (buildReportDocx) {
            QString outDocx = args.value("report_docx_path").toString().trimmed();
            if (outDocx.isEmpty()) {
                outDocx = QDir(reportOutDir).filePath(
                    QStringLiteral("Ведомость_ГИПа_%1.docx").arg(QUuid::createUuid().toString(QUuid::Id128).left(6)));
            }
            QJsonArray blocks{
                QJsonObject{{"type", "heading"}, {"level", 1}, {"align", "center"}, {"text", QStringLiteral("СВОДНАЯ ВЕДОМОСТЬ ЗАМЕЧАНИЙ ГИПа")}},
                QJsonObject{{"type", "paragraph"}, {"text", QStringLiteral("Запрошено файлов: %1 (полностью проверено: %2, частично: %3, с ошибками: %4, отсутствует: %5). Критичных: **%6**, замечаний: **%7**, инфо: **%8**. Полнота: %9.")
                                                               .arg(filesArr.size()).arg(checkedCount).arg(partiallyCheckedCount).arg(failedCount).arg(missingCount)
                                                               .arg(criticalCount).arg(warningCount).arg(infoCount)
                                                               .arg(incomplete ? QStringLiteral("НЕПОЛНАЯ") : QStringLiteral("ПОЛНАЯ"))}}
            };
            if (!repRows.isEmpty()) {
                blocks.append(QJsonObject{{"type", "table"}, {"headers", repHeaders}, {"rows", repRows}});
            }
            if (!skipRows.isEmpty()) {
                blocks.append(QJsonObject{{"type", "heading"}, {"level", 2}, {"text", QStringLiteral("Пропущенные проверки и ограничения полноты")}});
                blocks.append(QJsonObject{{"type", "table"}, {"headers", skipHeaders}, {"rows", skipRows}});
            }
            const QJsonObject dr = AiCadOfficeEngine::buildGostDocx(QJsonObject{
                {"output_path", outDocx},
                {"title", QStringLiteral("Сводная ведомость замечаний нормоконтроля ГИПа")},
                {"code", expectedCode.isEmpty() ? QStringLiteral("НК-ГИП") : (expectedCode + QStringLiteral("-НК"))},
                {"project_name", expectedObject},
                {"gip", expectedGip},
                {"include_gost_frame", true},
                {"blocks", blocks}
            });
            if (dr.value("ok").toBool()) {
                const QJsonObject dro = dr.value("result").toObject();
                res.insert("report_docx_path", dro.value("output_path").toString(dro.value("file_path").toString(outDocx)));
            } else {
                res.insert("report_docx_error", dr.value("error"));
            }
        }
        if (buildReportXlsx) {
            QString outXlsx = args.value("report_xlsx_path").toString().trimmed();
            if (outXlsx.isEmpty()) {
                outXlsx = QDir(reportOutDir).filePath(
                    QStringLiteral("Ведомость_ГИПа_%1.xlsx").arg(QUuid::createUuid().toString(QUuid::Id128).left(6)));
            }
            QJsonArray sheets{
                QJsonObject{
                    {"name", QStringLiteral("Замечания ГИПа")},
                    {"title", QStringLiteral("Сводная ведомость замечаний нормоконтроля ГИПа")},
                    {"headers", repHeaders},
                    {"rows", repRows}
                },
                QJsonObject{
                    {"name", QStringLiteral("Полнота и пропуски")},
                    {"title", QStringLiteral("Пропущенные проверки и ограничения полноты")},
                    {"headers", skipHeaders},
                    {"rows", skipRows}
                }
            };
            const QJsonObject xr = AiExcelProEngine::buildExcelPro(QJsonObject{
                {"output_path", outXlsx},
                {"prevent_formula_injection", true},
                {"sheets", sheets}
            });
            if (xr.value("ok").toBool()) {
                const QJsonObject xro = xr.value("result").toObject();
                res.insert("report_xlsx_path", xro.value("output_path").toString(xro.value("file_path").toString(outXlsx)));
            } else {
                res.insert("report_xlsx_error", xr.value("error"));
            }
        }
    }

    return makeOk(res);
}
