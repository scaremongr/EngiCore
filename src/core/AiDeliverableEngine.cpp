#include "AiDeliverableEngine.h"
#include "AiArchiveIndex.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiExcelProEngine.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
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

QString normalizeItemKey(QString s)
{
    s = s.simplified().toLower();
    s.replace(QChar(0x0451), QChar(0x0435)); // ё -> е
    static const QRegularExpression punctRe(QStringLiteral("[^a-zа-я0-9]+"));
    s.replace(punctRe, QStringLiteral(" "));
    return s.trimmed();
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

    const QString cipher = args.value("cipher").toString(args.value("code").toString(QStringLiteral("ИУЛ"))).trimmed();
    const QString iulCipher = cipher.endsWith(QStringLiteral("-УЛ"), Qt::CaseInsensitive)
        ? cipher : (cipher + QStringLiteral("-УЛ"));
    const QString objectName = args.value("object_name").toString(args.value("title").toString(QStringLiteral("Проектная документация"))).trimmed();
    const QString organization = args.value("organization").toString().trimmed();
    const QString stage = args.value("stage").toString(QStringLiteral("П")).trimmed();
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
        const QString ver = fv.isObject() ? fv.toObject().value("version").toString(QStringLiteral("1")).trimmed() : QStringLiteral("1");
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

        iulRows.append(QJsonArray{
            QString::number(num++),
            desig,
            docTitle,
            ver,
            shownFileName,
            QStringLiteral("%1: %2\nCRC32: %3")
                .arg(hashAlgo, hashVal, cs.value("crc32").toString()),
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
        outputPath = QDir(AiCadOfficeEngine::defaultTempDir()).filePath(
            QStringLiteral("ИУЛ_%1_%2.docx").arg(sanitizeFileName(cipher), QUuid::createUuid().toString(QUuid::Id128).left(6)));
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
    blocks.append(QJsonObject{
        {"type", "paragraph"},
        {"text", QStringLiteral("**Наименование объекта:** %1\n**Обозначение ИУЛ:** %2   **Стадия:** %3   **Дата формирования:** %4")
                     .arg(objectName, iulCipher, stage, QDate::currentDate().toString(QStringLiteral("dd.MM.yyyy")))}
    });

    blocks.append(QJsonObject{
        {"type", "table"},
        {"headers", QJsonArray{
            QStringLiteral("№ п/п"),
            QStringLiteral("Обозначение документа"),
            QStringLiteral("Наименование документа"),
            QStringLiteral("Версия"),
            QStringLiteral("Имя файла"),
            QStringLiteral("Контрольная сумма (MD5 / CRC32)"),
            QStringLiteral("Дата изменения и размер")
        }},
        {"rows", iulRows}
    });

    // Sign-off block per GOST 2.051 / 783/pr
    const QString today = QDate::currentDate().toString(QStringLiteral("dd.MM.yyyy"));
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
            QJsonArray{QStringLiteral("Разработал"), developer, QString(), today},
            QJsonArray{QStringLiteral("Проверил"), checker, QString(), today},
            QJsonArray{QStringLiteral("ГИП"), gip, QString(), today},
            QJsonArray{QStringLiteral("Н. контр."), normControl, QString(), today}
        }}
    });

    QJsonObject docArgs{
        {"output_path", outputPath},
        {"title", QStringLiteral("Информационно-удостоверяющий лист")},
        {"cipher", iulCipher},
        {"object_name", objectName},
        {"organization", organization},
        {"gip", gip},
        {"developer", developer},
        {"checker", checker},
        {"norm_control", normControl},
        {"stage", stage},
        {"with_frame", true},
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
    const QString objectName = args.value("object_name").toString(volumeTitle).trimmed();
    const bool mergeIntoSinglePdf = args.value("merge_pdf").toBool(true);
    const bool buildIul = args.value("generate_iul").toBool(true);
    const bool exportIulPdf = args.value("iul_to_pdf").toBool(false);
    const int dpi = qBound(96, args.value("dpi").toInt(150), 250);

    QString outDir = args.value("output_dir").toString().trimmed();
    if (outDir.isEmpty()) {
        outDir = QDir(AiCadOfficeEngine::defaultTempDir()).filePath(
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
                {"output_pdf", dst},
                {"paper_format", QStringLiteral("auto")}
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
            warnings.append(QStringLiteral("Неподдерживаемый формат файла для тома PDF: %1 (.%2)").arg(fi.fileName(), ext));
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
    if (mergeIntoSinglePdf) {
        bookletPdfPath = args.value("output_pdf").toString().trimmed();
        if (bookletPdfPath.isEmpty()) {
            bookletPdfPath = QDir(outDir).filePath(QStringLiteral("%1_%2.pdf").arg(sanitizeFileName(cipher), sanitizeFileName(volumeTitle)));
        }
        const QJsonObject mRes = AiCadOfficeEngine::mergePdfFiles(QJsonObject{
            {"sources", pdfSourcesForMerge},
            {"title", volumeTitle},
            {"dpi", dpi},
            {"output_path", bookletPdfPath}
        });
        if (!mRes.value("ok").toBool()) {
            return makeError(QStringLiteral("Ошибка сшивки PDF-тома: %1").arg(mRes.value("error").toString()));
        }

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
            {"designation", cipher},
            {"title", volumeTitle},
            {"version", args.value("version").toString(QStringLiteral("1"))}
        });
    }

    // Generate ИУЛ (.docx + optional .pdf) with real MD5 / CRC32
    QJsonObject iulResult;
    if (buildIul && !iulFilesInput.isEmpty()) {
        QJsonObject iulArgs = args;
        iulArgs.insert("files", iulFilesInput);
        iulArgs.insert("cipher", cipher);
        iulArgs.insert("object_name", objectName);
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
    if (!iulResult.isEmpty()) {
        const QString iulDocxPath = iulResult.value("file_path").toString(iulResult.value("output_path").toString());
        out.insert("iul_docx_path", iulDocxPath);
        const QString iulPdfPath = iulResult.value("pdf_path").toString(iulResult.value("pdf_output_path").toString());
        if (!iulPdfPath.isEmpty()) out.insert("iul_pdf_path", iulPdfPath);
        out.insert("iul_checksums", iulResult.value("checksums"));
    }
    return makeOk(out);
}

QJsonObject AiDeliverableEngine::auditCrossDocumentConsistency(const QJsonObject &args)
{
    const QJsonArray filesArr = args.value("files").toArray();
    if (filesArr.isEmpty()) {
        return makeError(QStringLiteral("Передайте массив files (или project_id через инструмент VProject) для сквозной сверки комплекта."));
    }

    const QJsonObject expectedMeta = args.value("expected_meta").toObject();
    const QString expectedCode = expectedMeta.value("code").toString().trimmed();
    const QString expectedStage = expectedMeta.value("stage").toString().trimmed();
    const QString expectedObject = expectedMeta.value("object_name").toString().trimmed();
    const QString expectedGip = expectedMeta.value("gip").toString().trimmed();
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
    QHash<QString, QPair<QString, double>> dwgItems;  // normKey -> (displayName, count)
    QHash<QString, QPair<QString, double>> specItems; // normKey -> (displayName, count)
    QJsonArray dwgCoordList;
    const bool checkDwgClashes = args.value("check_dwg_clashes").toBool(true);
    int dwgFilesChecked = 0;
    int excelFilesChecked = 0;
    int wordFilesChecked = 0;
    int pdfFilesChecked = 0;

    for (const QJsonValue &fv : filesArr) {
        const QString path = fv.isString() ? fv.toString().trimmed() : fv.toObject().value("file_path").toString().trimmed();
        const int plotId = fv.isObject() ? fv.toObject().value("plot_id").toInt(0) : 0;
        const QString docLabel = fv.isObject() && !fv.toObject().value("label").toString().trimmed().isEmpty()
            ? fv.toObject().value("label").toString().trimmed()
            : QFileInfo(path).fileName();
        const QFileInfo fi(path);
        if (!fi.exists() || !fi.isFile()) {
            addFinding(QStringLiteral("critical"), QStringLiteral("Полнота комплекта"), docLabel, plotId,
                       QStringLiteral("Файл отсутствует на диске/в выгрузке."),
                       QStringLiteral("Загрузите актуальную версию документа в Базу проектов."));
            continue;
        }
        const QString ext = fi.suffix().toLower();

        // A. DWG drawings: audit title blocks, overridden dims, norms + extract block quantities
        if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
            ++dwgFilesChecked;
            dwgCoordList.append(QJsonObject{
                {"file_path", path},
                {"discipline", docLabel.left(24)}
            });
            QJsonObject auditArgs{{"file_path", path}};
            if (!expectedCode.isEmpty()) auditArgs.insert("expected_code", expectedCode);
            if (!expectedStage.isEmpty()) auditArgs.insert("expected_stage", expectedStage);
            const QJsonObject ar = AiDwgEngine::auditDwg(auditArgs);
            if (ar.value("ok").toBool()) {
                const QJsonObject r = ar.value("result").toObject();
                for (const QJsonValue &iv : r.value("issues").toArray()) {
                    const QJsonObject io = iv.toObject();
                    const QString sev = io.value("severity").toString().toLower() == QLatin1String("error")
                        ? QStringLiteral("critical") : QStringLiteral("warning");
                    addFinding(sev, QStringLiteral("Чертёж DWG"), docLabel, plotId,
                               io.value("message").toString(),
                               io.value("suggestion").toString(QStringLiteral("Исправьте замечание в чертеже DWG.")));
                }
            }
            const QJsonObject ir = AiDwgEngine::inspectDwg(QJsonObject{{"file_path", path}});
            if (ir.value("ok").toBool()) {
                const QJsonObject r = ir.value("result").toObject();
                // Collect non-stamp block counts (blocks with quantity >= 1)
                for (const QJsonValue &bv : r.value("blocks").toArray()) {
                    const QJsonObject bo = bv.toObject();
                    const QString bName = bo.value("name").toString().trimmed();
                    const double cnt = bo.value("count").toDouble(0.0);
                    if (bName.isEmpty() || cnt <= 0 || bName.startsWith('*') ||
                        bName.contains(QStringLiteral("STAMP"), Qt::CaseInsensitive) ||
                        bName.contains(QStringLiteral("ШТАМП"), Qt::CaseInsensitive) ||
                        bName.contains(QStringLiteral("FORMAT"), Qt::CaseInsensitive) ||
                        bName.contains(QStringLiteral("РАМКА"), Qt::CaseInsensitive)) {
                        continue;
                    }
                    const QString nk = normalizeItemKey(bName);
                    if (!nk.isEmpty()) {
                        auto &entry = dwgItems[nk];
                        if (entry.first.isEmpty()) entry.first = bName;
                        entry.second += cnt;
                    }
                }
            }
        }
        // B. Excel specifications / ВОР: formula audit + extract equipment counts + check metadata
        else if (ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) {
            ++excelFilesChecked;
            const QJsonObject ea = AiExcelProEngine::auditExcelFormulas(QJsonObject{{"file_path", path}});
            if (ea.value("ok").toBool()) {
                for (const QJsonValue &iv : ea.value("result").toObject().value("issues").toArray()) {
                    const QJsonObject io = iv.toObject();
                    const QString sev = io.value("severity").toString() == QLatin1String("error")
                        ? QStringLiteral("critical") : QStringLiteral("warning");
                    addFinding(sev, QStringLiteral("Excel / формулы"), docLabel, plotId,
                               QStringLiteral("[%1 %2] %3").arg(io.value("sheet").toString(), io.value("cell").toString(), io.value("message").toString()),
                               QStringLiteral("Исправьте формулу или замените вбитое вручную значение на =SUM(...)."));
                }
            }
            const QJsonObject ei = AiExcelProEngine::inspectExcelStructure(QJsonObject{{"file_path", path}, {"preview_rows", 80}});
            if (ei.value("ok").toBool()) {
                QString allExcelText;
                for (const QJsonValue &sv : ei.value("result").toObject().value("sheets").toArray()) {
                    const QJsonArray prev = sv.toObject().value("preview_rows").toArray();
                    int nameCol = -1, qtyCol = -1;
                    for (const QJsonValue &rv : prev) {
                        const QJsonArray cells = rv.toObject().value("cells").toArray();
                        QStringList rowTxts;
                        for (const QJsonValue &cv : cells) rowTxts << cv.toString();
                        const QString joined = rowTxts.join(QStringLiteral(" "));
                        allExcelText += QStringLiteral("\n") + joined;

                        if (nameCol < 0) {
                            for (int c = 0; c < rowTxts.size(); ++c) {
                                const QString h = rowTxts[c].toLower();
                                if (h.contains(QStringLiteral("наименован")) || h.contains(QStringLiteral("марка")) || h.contains(QStringLiteral("оборудован"))) nameCol = c;
                                if (h.contains(QStringLiteral("кол"))) qtyCol = c;
                            }
                            continue;
                        }
                        if (nameCol >= 0 && qtyCol >= 0 && nameCol < rowTxts.size() && qtyCol < rowTxts.size()) {
                            const QString nm = rowTxts[nameCol].trimmed();
                            bool okQ = false;
                            const double q = rowTxts[qtyCol].trimmed().replace(',', '.').toDouble(&okQ);
                            if (!nm.isEmpty() && okQ && q > 0 && !nm.toLower().contains(QStringLiteral("итого"))) {
                                const QString nk = normalizeItemKey(nm);
                                if (!nk.isEmpty()) {
                                    auto &entry = specItems[nk];
                                    if (entry.first.isEmpty()) entry.first = nm;
                                    entry.second += q;
                                }
                            }
                        }
                    }
                }
                if (!expectedCode.isEmpty() && !allExcelText.contains(expectedCode, Qt::CaseInsensitive)) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("Реквизиты комплекта"), docLabel, plotId,
                               QStringLiteral("В таблице Excel не найден ожидаемый шифр проекта «%1».").arg(expectedCode),
                               QStringLiteral("Проверьте и актуализируйте шифр в шапке спецификации/ВОР."));
                }
            }
        }
        // C. Word documents (ПЗ, спецификации, титулы): metadata consistency + outdated GOST/SP check
        else if (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf")) {
            ++wordFilesChecked;
            const QString txt = AiArchiveIndex::flattenReadResultToText(
                AiCadOfficeEngine::readDocumentContent(QJsonObject{{"file_path", path}, {"max_chars", 40000}}));
            if (!expectedCode.isEmpty() && !txt.contains(expectedCode, Qt::CaseInsensitive)) {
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
                    for (const QJsonValue &ov : nr.value("result").toObject().value("outdated").toArray()) {
                        const QJsonObject oo = ov.toObject();
                        addFinding(QStringLiteral("critical"), QStringLiteral("Устаревшие ГОСТ / СП"), docLabel, plotId,
                                   QStringLiteral("Устаревшая ссылка: %1").arg(oo.value("cipher").toString()),
                                   QStringLiteral("Замените на действующий норматив: %1").arg(oo.value("replacement").toString()));
                    }
                }
            }
        }
        // D. PDF volumes: inspect GOST formats & blank pages
        else if (ext == QLatin1String("pdf")) {
            ++pdfFilesChecked;
            const QJsonObject pr = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{{"file_path", path}});
            if (pr.value("ok").toBool()) {
                const QJsonObject r = pr.value("result").toObject();
                if (r.value("blank_pages_count").toInt(0) > 0) {
                    addFinding(QStringLiteral("warning"), QStringLiteral("PDF-том"), docLabel, plotId,
                               QStringLiteral("Обнаружено пустых страниц в PDF: %1.").arg(r.value("blank_pages_count").toInt()),
                               QStringLiteral("Удалите пустые листы перед загрузкой в экспертизу."));
                }
            }
        }
    }

    // E. Cross-check equipment/block quantities between DWG drawings and Excel specifications!
    QJsonArray crossMatches;
    if (!dwgItems.isEmpty() && !specItems.isEmpty()) {
        for (auto dit = dwgItems.constBegin(); dit != dwgItems.constEnd(); ++dit) {
            const QString &dKey = dit.key();
            const QString &dName = dit.value().first;
            const double dQty = dit.value().second;

            // Exact or substring match against spec items
            QString matchedSpecKey;
            if (specItems.contains(dKey)) {
                matchedSpecKey = dKey;
            } else {
                for (auto sit = specItems.constBegin(); sit != specItems.constEnd(); ++sit) {
                    if (sit.key().contains(dKey) || dKey.contains(sit.key())) {
                        matchedSpecKey = sit.key();
                        break;
                    }
                }
            }

            if (matchedSpecKey.isEmpty()) {
                addFinding(QStringLiteral("warning"), QStringLiteral("Сверка DWG ↔ Спецификация"), dName, 0,
                           QStringLiteral("Блок/элемент «%1» (на чертежах: %2 шт.) не найден в спецификации Excel.")
                               .arg(dName).arg(dQty, 0, 'g', 6),
                           QStringLiteral("Проверьте, включена ли позиция в спецификацию оборудования/материалов."));
            } else {
                const double sQty = specItems.value(matchedSpecKey).second;
                const QString sName = specItems.value(matchedSpecKey).first;
                crossMatches.append(QJsonObject{
                    {"dwg_item", dName},
                    {"spec_item", sName},
                    {"dwg_qty", dQty},
                    {"spec_qty", sQty},
                    {"match", qAbs(dQty - sQty) < 0.001}
                });
                if (qAbs(dQty - sQty) >= 0.001) {
                    addFinding(QStringLiteral("critical"), QStringLiteral("Сверка DWG ↔ Спецификация"),
                               QStringLiteral("%1 ↔ %2").arg(dName, sName), 0,
                               QStringLiteral("Расхождение количества: на чертежах DWG — %1, в спецификации Excel — %2!")
                                   .arg(dQty, 0, 'g', 6).arg(sQty, 0, 'g', 6),
                               QStringLiteral("Актуализируйте количество в спецификации или проверьте расстановку блоков на чертеже."));
                }
            }
        }
    }

    // E2. Inter-discipline DWG clash coordination (AiDwgCore Milestone 8) when 2+ DWG drawings audited
    QString coordCompositePng;
    QJsonArray coordClashZooms;
    int coordClashesCount = 0;
    if (checkDwgClashes && dwgCoordList.size() >= 2) {
        const QJsonObject coordRes = AiDwgEngine::coordinateDwgDrawings(QJsonObject{
            {"drawings", dwgCoordList},
            {"render_composite_png", true},
            {"max_clash_zooms", 3}
        });
        if (coordRes.value("ok").toBool()) {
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
        }
    }

    // F. Merge any pre-computed DB findings passed in from AiAgentService (consist gaps, expired TU)
    for (const QJsonValue &ef : args.value("extra_findings").toArray()) {
        const QJsonObject fo = ef.toObject();
        addFinding(fo.value("severity").toString(QStringLiteral("warning")),
                   fo.value("category").toString(QStringLiteral("База проектов")),
                   fo.value("document").toString(),
                   fo.value("plot_id").toInt(0),
                   fo.value("problem").toString(),
                   fo.value("recommendation").toString());
    }

    QJsonObject res{
        {"files_checked", QJsonObject{
            {"dwg", dwgFilesChecked},
            {"excel", excelFilesChecked},
            {"word", wordFilesChecked},
            {"pdf", pdfFilesChecked},
            {"total", filesArr.size()}
        }},
        {"critical_count", criticalCount},
        {"warning_count", warningCount},
        {"info_count", infoCount},
        {"total_findings", findings.size()},
        {"cross_matches", crossMatches},
        {"findings", findings},
        {"status", criticalCount > 0 ? QStringLiteral("errors") : (warningCount > 0 ? QStringLiteral("warnings") : QStringLiteral("ok"))}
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
    if ((buildReportDocx || buildReportXlsx) && !findings.isEmpty()) {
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

        if (buildReportDocx) {
            const QString outDocx = QDir(AiCadOfficeEngine::defaultTempDir()).filePath(
                QStringLiteral("Ведомость_ГИПа_%1.docx").arg(QUuid::createUuid().toString(QUuid::Id128).left(6)));
            const QJsonObject dr = AiCadOfficeEngine::buildGostDocx(QJsonObject{
                {"output_path", outDocx},
                {"title", QStringLiteral("Сводная ведомость замечаний нормоконтроля ГИПа")},
                {"cipher", expectedCode.isEmpty() ? QStringLiteral("НК-ГИП") : (expectedCode + QStringLiteral("-НК"))},
                {"object_name", expectedObject},
                {"gip", expectedGip},
                {"with_frame", true},
                {"blocks", QJsonArray{
                    QJsonObject{{"type", "heading"}, {"level", 1}, {"align", "center"}, {"text", QStringLiteral("СВОДНАЯ ВЕДОМОСТЬ ЗАМЕЧАНИЙ ГИПа")}},
                    QJsonObject{{"type", "paragraph"}, {"text", QStringLiteral("Проверено файлов: %1 (DWG: %2, Excel: %3, Word: %4, PDF: %5). Критичных: **%6**, замечаний: **%7**, инфо: **%8**.")
                                                                   .arg(filesArr.size()).arg(dwgFilesChecked).arg(excelFilesChecked).arg(wordFilesChecked).arg(pdfFilesChecked)
                                                                   .arg(criticalCount).arg(warningCount).arg(infoCount)}},
                    QJsonObject{{"type", "table"}, {"headers", repHeaders}, {"rows", repRows}}
                }}
            });
            if (dr.value("ok").toBool()) {
                const QJsonObject dro = dr.value("result").toObject();
                res.insert("report_docx_path", dro.value("output_path").toString(dro.value("file_path").toString(outDocx)));
            }
        }
        if (buildReportXlsx) {
            const QString outXlsx = QDir(AiCadOfficeEngine::defaultTempDir()).filePath(
                QStringLiteral("Ведомость_ГИПа_%1.xlsx").arg(QUuid::createUuid().toString(QUuid::Id128).left(6)));
            const QJsonObject xr = AiExcelProEngine::buildExcelPro(QJsonObject{
                {"output_path", outXlsx},
                {"sheet_name", QStringLiteral("Замечания ГИПа")},
                {"title", QStringLiteral("Сводная ведомость замечаний нормоконтроля ГИПа")},
                {"headers", repHeaders},
                {"rows", repRows}
            });
            if (xr.value("ok").toBool()) res.insert("report_xlsx_path", xr.value("result").toObject().value("file_path").toString());
        }
    }

    return makeOk(res);
}
