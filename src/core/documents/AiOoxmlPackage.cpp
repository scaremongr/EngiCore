#include "AiOoxmlPackage.h"

#include "AiCadOfficeEngine.h"
#include "AiToolCancellation.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QUuid>
#include <QXmlStreamReader>
#include <algorithm>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace {

QString xmlLocationError(const QString &partPath, const QXmlStreamReader &reader)
{
    return QStringLiteral("Ошибка XML в '%1' (строка %2, столбец %3): %4")
        .arg(partPath)
        .arg(reader.lineNumber())
        .arg(reader.columnNumber())
        .arg(reader.errorString());
}

bool isRelsPartPath(const QString &normalizedPath)
{
    return normalizedPath.endsWith(QStringLiteral(".rels"), Qt::CaseInsensitive);
}

QString baseDirAndSourcePartForRels(const QString &relsPath, QString *sourcePartOut)
{
    const QString norm = AiOoxmlPackage::normalizePartPath(relsPath);
    if (norm.compare(QStringLiteral("_rels/.rels"), Qt::CaseInsensitive) == 0) {
        if (sourcePartOut) sourcePartOut->clear();
        return QString();
    }
    const int idx = norm.lastIndexOf(QStringLiteral("/_rels/"), -1, Qt::CaseInsensitive);
    if (idx >= 0) {
        const QString baseDir = norm.left(idx);
        const QString tail = norm.mid(idx + 7);
        if (sourcePartOut) {
            if (tail.endsWith(QStringLiteral(".rels"), Qt::CaseInsensitive)) {
                const QString ownerName = tail.left(tail.size() - 5);
                *sourcePartOut = baseDir.isEmpty() ? ownerName : (baseDir + QLatin1Char('/') + ownerName);
            } else {
                *sourcePartOut = baseDir;
            }
        }
        return baseDir;
    }
    if (norm.startsWith(QStringLiteral("_rels/"), Qt::CaseInsensitive)) {
        const QString tail = norm.mid(6);
        if (sourcePartOut && tail.endsWith(QStringLiteral(".rels"), Qt::CaseInsensitive)) {
            *sourcePartOut = tail.left(tail.size() - 5);
        }
        return QString();
    }
    if (sourcePartOut) sourcePartOut->clear();
    return QString();
}

AiOoxmlPackageKind kindFromMainContentType(const QString &ctRaw)
{
    const QString ct = ctRaw.trimmed().toLower();
    if (ct == QLatin1String("application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml")) {
        return AiOoxmlPackageKind::Docx;
    }
    if (ct == QLatin1String("application/vnd.ms-word.document.macroenabled.main+xml")) {
        return AiOoxmlPackageKind::Docm;
    }
    if (ct == QLatin1String("application/vnd.openxmlformats-officedocument.wordprocessingml.template.main+xml")) {
        return AiOoxmlPackageKind::Dotx;
    }
    if (ct == QLatin1String("application/vnd.ms-word.template.macroenabledtemplate.main+xml")) {
        return AiOoxmlPackageKind::Dotm;
    }
    if (ct == QLatin1String("application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml")) {
        return AiOoxmlPackageKind::Xlsx;
    }
    if (ct == QLatin1String("application/vnd.ms-excel.sheet.macroenabled.main+xml")) {
        return AiOoxmlPackageKind::Xlsm;
    }
    if (ct == QLatin1String("application/vnd.openxmlformats-officedocument.spreadsheetml.template.main+xml")) {
        return AiOoxmlPackageKind::Xltx;
    }
    if (ct == QLatin1String("application/vnd.ms-excel.template.macroenabled.main+xml")) {
        return AiOoxmlPackageKind::Xltm;
    }
    return AiOoxmlPackageKind::Unknown;
}

bool moveStagingFileAtomic(const QString &stagingPath,
                           const QString &destPath,
                           bool overwriteDest,
                           QString *errOut)
{
    const QFileInfo dstInfo(destPath);
    if (!overwriteDest && (dstInfo.exists() || dstInfo.isSymLink())) {
        if (errOut) {
            *errOut = QStringLiteral("Целевой файл уже существует и перезапись запрещена: %1")
                          .arg(QDir::toNativeSeparators(destPath));
        }
        return false;
    }

#ifdef Q_OS_WIN
    const std::wstring srcW = QDir::toNativeSeparators(stagingPath).toStdWString();
    const std::wstring dstW = QDir::toNativeSeparators(destPath).toStdWString();
    const DWORD flags = overwriteDest ? MOVEFILE_REPLACE_EXISTING : 0u;
    if (MoveFileExW(srcW.c_str(), dstW.c_str(), flags)) {
        return true;
    }
    const DWORD winErr = GetLastError();
    if (!overwriteDest && (winErr == ERROR_ALREADY_EXISTS || winErr == ERROR_FILE_EXISTS)) {
        if (errOut) {
            *errOut = QStringLiteral("Целевой файл появился во время операции: %1")
                          .arg(QDir::toNativeSeparators(destPath));
        }
        return false;
    }
    if (errOut) {
        *errOut = QStringLiteral("Не удалось зафиксировать временный файл в '%1' (WinError=%2).")
                      .arg(QDir::toNativeSeparators(destPath))
                      .arg(static_cast<qulonglong>(winErr));
    }
    return false;
#else
    if (overwriteDest && QFileInfo::exists(destPath) && !QFile::remove(destPath)) {
        if (errOut) {
            *errOut = QStringLiteral("Не удалось заменить существующий файл '%1'.").arg(destPath);
        }
        return false;
    }
    if (!QFile::rename(stagingPath, destPath)) {
        if (errOut) {
            *errOut = QStringLiteral("Не удалось переименовать '%1' -> '%2'.").arg(stagingPath, destPath);
        }
        return false;
    }
    return true;
#endif
}

void appendUniqueString(QStringList &list, const QString &val)
{
    if (!list.contains(val)) list.append(val);
}

} // namespace

QJsonObject AiOoxmlRelationship::toJson() const
{
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("type"), type},
        {QStringLiteral("target"), target},
        {QStringLiteral("target_mode"), targetMode},
        {QStringLiteral("resolved_part_path"), resolvedPartPath},
        {QStringLiteral("is_external"), isExternal}
    };
}

QString AiOoxmlContentTypes::contentTypeForPart(const QString &partPath) const
{
    const QString normLower = AiOoxmlPackage::normalizePartPath(partPath).toLower();
    if (normLower == QLatin1String("[content_types].xml")) {
        return QStringLiteral("application/xml");
    }
    const auto ovIt = overridesByPart.constFind(normLower);
    if (ovIt != overridesByPart.constEnd()) {
        return ovIt.value();
    }
    const int slashIdx = normLower.lastIndexOf(QLatin1Char('/'));
    const QString fileName = slashIdx >= 0 ? normLower.mid(slashIdx + 1) : normLower;
    const int dotIdx = fileName.lastIndexOf(QLatin1Char('.'));
    if (dotIdx >= 0 && dotIdx + 1 < fileName.size()) {
        const QString ext = fileName.mid(dotIdx + 1);
        const auto defIt = defaultsByExt.constFind(ext);
        if (defIt != defaultsByExt.constEnd()) {
            return defIt.value();
        }
    }
    return QString();
}

QJsonObject AiOoxmlPartInfo::toJson() const
{
    return QJsonObject{
        {QStringLiteral("part_path"), partPath},
        {QStringLiteral("content_type"), contentType},
        {QStringLiteral("sha256"), QString::fromLatin1(sha256.toHex())},
        {QStringLiteral("uncompressed_bytes"), uncompressedBytes},
        {QStringLiteral("is_xml"), isXml},
        {QStringLiteral("is_relationships"), isRelationships},
        {QStringLiteral("is_binary"), isBinary}
    };
}

QJsonObject AiOoxmlPackageAudit::toJson() const
{
    QJsonArray partsArr;
    for (const AiOoxmlPartInfo &p : parts) {
        partsArr.append(p.toJson());
    }
    QJsonObject relsObj;
    for (auto it = relationshipsBySource.constBegin(); it != relationshipsBySource.constEnd(); ++it) {
        QJsonArray arr;
        for (const AiOoxmlRelationship &r : it.value()) {
            arr.append(r.toJson());
        }
        relsObj.insert(it.key(), arr);
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("detected_kind"), AiOoxmlPackage::packageKindToString(detectedKind)},
        {QStringLiteral("has_macros"), hasMacros},
        {QStringLiteral("has_digital_signatures"), hasDigitalSignatures},
        {QStringLiteral("has_external_links"), hasExternalLinks},
        {QStringLiteral("has_unsupported_parts"), hasUnsupportedParts},
        {QStringLiteral("total_parts"), totalParts},
        {QStringLiteral("total_relationships"), totalRelationships},
        {QStringLiteral("main_part_path"), mainPartPath},
        {QStringLiteral("errors"), QJsonArray::fromStringList(errors)},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("unsupported_features"), QJsonArray::fromStringList(unsupportedFeatures)},
        {QStringLiteral("parts"), partsArr},
        {QStringLiteral("relationships_by_source"), relsObj}
    };
}

QJsonObject AiOoxmlDraftCommitReport::toJson() const
{
    QJsonObject statusesObj;
    for (auto it = partStatuses.constBegin(); it != partStatuses.constEnd(); ++it) {
        statusesObj.insert(it.key(), AiOoxmlPackage::partStatusToString(it.value()));
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("modified_parts"), QJsonArray::fromStringList(modifiedParts)},
        {QStringLiteral("added_parts"), QJsonArray::fromStringList(addedParts)},
        {QStringLiteral("removed_parts"), QJsonArray::fromStringList(removedParts)},
        {QStringLiteral("preserved_parts"), QJsonArray::fromStringList(preservedParts)},
        {QStringLiteral("part_statuses"), statusesObj},
        {QStringLiteral("unchanged_hash_mismatches"), QJsonArray::fromStringList(unchangedHashMismatches)},
        {QStringLiteral("validation_errors"), QJsonArray::fromStringList(validationErrors)},
        {QStringLiteral("error"), error}
    };
}

QString AiOoxmlPackage::packageKindToString(AiOoxmlPackageKind kind)
{
    switch (kind) {
    case AiOoxmlPackageKind::Docx: return QStringLiteral("docx");
    case AiOoxmlPackageKind::Docm: return QStringLiteral("docm");
    case AiOoxmlPackageKind::Dotx: return QStringLiteral("dotx");
    case AiOoxmlPackageKind::Dotm: return QStringLiteral("dotm");
    case AiOoxmlPackageKind::Xlsx: return QStringLiteral("xlsx");
    case AiOoxmlPackageKind::Xlsm: return QStringLiteral("xlsm");
    case AiOoxmlPackageKind::Xltx: return QStringLiteral("xltx");
    case AiOoxmlPackageKind::Xltm: return QStringLiteral("xltm");
    case AiOoxmlPackageKind::Unknown:
    default:
        return QStringLiteral("unknown");
    }
}

QString AiOoxmlPackage::partStatusToString(AiOoxmlPartStatus status)
{
    switch (status) {
    case AiOoxmlPartStatus::PreservedOpaque: return QStringLiteral("preserved_opaque");
    case AiOoxmlPartStatus::ReadOnly: return QStringLiteral("read_only");
    case AiOoxmlPartStatus::ModifiedVerified: return QStringLiteral("modified_verified");
    case AiOoxmlPartStatus::Unverifiable: return QStringLiteral("unverifiable");
    default: return QStringLiteral("unknown");
    }
}

QString AiOoxmlPackage::normalizePartPath(const QString &rawPath)
{
    QString p = rawPath.trimmed();
    p.replace(QLatin1Char('\\'), QLatin1Char('/'));
    while (p.startsWith(QLatin1Char('/'))) p.remove(0, 1);
    while (p.contains(QStringLiteral("//"))) p.replace(QStringLiteral("//"), QStringLiteral("/"));
    return p;
}

void AiOoxmlPackage::clear()
{
    m_open = false;
    m_packagePath.clear();
    m_fileSize = 0;
    m_packageSha256.clear();
    m_partBytesByPath.clear();
    m_partSha256ByPath.clear();
    m_canonicalPathByLower.clear();
    m_contentTypes = AiOoxmlContentTypes{};
    m_audit = AiOoxmlPackageAudit{};
}

bool AiOoxmlPackage::open(const QString &packagePath,
                          const AiOoxmlLimits &limits,
                          QString *errOut,
                          AiOoxmlErrorCode *codeOut)
{
    clear();

    QFile pkgFile(packagePath);
    if (!pkgFile.exists() || !pkgFile.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("OOXML-файл не найден или недоступен: %1").arg(packagePath);
        if (codeOut) *codeOut = AiOoxmlErrorCode::FileMissingOrEmpty;
        return false;
    }
    const QByteArray rawPkg = pkgFile.readAll();
    pkgFile.close();
    m_fileSize = rawPkg.size();
    m_packageSha256 = QCryptographicHash::hash(rawPkg, QCryptographicHash::Sha256);

    AiOoxmlArchive archive;
    if (!archive.open(packagePath, limits, errOut, codeOut)) {
        return false;
    }

    const QList<AiOoxmlEntryInfo> &entries = archive.entries();
    for (const AiOoxmlEntryInfo &entry : entries) {
        if (entry.isDirectory) continue;
        QByteArray bytes;
        if (!archive.readPart(entry.name, bytes, errOut, codeOut)) {
            clear();
            return false;
        }
        const QString normPath = normalizePartPath(entry.name);
        m_partBytesByPath.insert(normPath, bytes);
        m_partSha256ByPath.insert(normPath, QCryptographicHash::hash(bytes, QCryptographicHash::Sha256));
        m_canonicalPathByLower.insert(normPath.toLower(), normPath);
    }

    m_packagePath = QFileInfo(packagePath).absoluteFilePath();
    m_open = true;

    // 1. Parse [Content_Types].xml independently via QXmlStreamReader
    m_audit.totalParts = m_partBytesByPath.size();
    const QString ctKey = m_canonicalPathByLower.value(QStringLiteral("[content_types].xml"));
    if (ctKey.isEmpty()) {
        m_audit.errors.append(QStringLiteral("Отсутствует обязательная часть '[Content_Types].xml'."));
    } else {
        QXmlStreamReader ctReader(m_partBytesByPath.value(ctKey));
        while (!ctReader.atEnd()) {
            const QXmlStreamReader::TokenType tok = ctReader.readNext();
            if (tok == QXmlStreamReader::StartElement) {
                const QString local = ctReader.name().toString();
                if (local == QLatin1String("Default")) {
                    const QString ext = ctReader.attributes().value(QStringLiteral("Extension")).toString().trimmed().toLower();
                    const QString ct = ctReader.attributes().value(QStringLiteral("ContentType")).toString().trimmed();
                    if (ext.isEmpty() || ct.isEmpty()) {
                        m_audit.errors.append(QStringLiteral("Некорректный элемент <Default> в '[Content_Types].xml'."));
                    } else {
                        m_contentTypes.defaultsByExt.insert(ext, ct);
                    }
                } else if (local == QLatin1String("Override")) {
                    const QString part = normalizePartPath(ctReader.attributes().value(QStringLiteral("PartName")).toString()).toLower();
                    const QString ct = ctReader.attributes().value(QStringLiteral("ContentType")).toString().trimmed();
                    if (part.isEmpty() || ct.isEmpty()) {
                        m_audit.errors.append(QStringLiteral("Некорректный элемент <Override> в '[Content_Types].xml'."));
                    } else {
                        m_contentTypes.overridesByPart.insert(part, ct);
                    }
                }
            }
        }
        if (ctReader.hasError()) {
            m_audit.errors.append(xmlLocationError(ctKey, ctReader));
        }
    }

    // Validate Override targets refer to existing parts (strict audit check)
    for (auto ovIt = m_contentTypes.overridesByPart.constBegin(); ovIt != m_contentTypes.overridesByPart.constEnd(); ++ovIt) {
        if (!m_canonicalPathByLower.contains(ovIt.key())) {
            m_audit.warnings.append(QStringLiteral("Override в '[Content_Types].xml' ссылается на отсутствующую часть '/%1'.").arg(ovIt.key()));
        }
        const AiOoxmlPackageKind overrideKind = kindFromMainContentType(ovIt.value());
        if (overrideKind != AiOoxmlPackageKind::Unknown) {
            m_audit.detectedKind = overrideKind;
        }
    }

    // 2. Inspect every part: content type, XML well-formedness, relationships, unsupported features
    bool hasRootRels = false;
    for (auto it = m_partBytesByPath.constBegin(); it != m_partBytesByPath.constEnd(); ++it) {
        const QString &partPath = it.key();
        const QByteArray &bytes = it.value();
        const QString lowerPath = partPath.toLower();

        if (lowerPath == QLatin1String("_rels/.rels")) {
            hasRootRels = true;
        }

        const QString ct = m_contentTypes.contentTypeForPart(partPath);
        if (ct.isEmpty() && lowerPath != QLatin1String("[content_types].xml")) {
            m_audit.errors.append(QStringLiteral("Для части '%1' не найден ContentType в '[Content_Types].xml'.").arg(partPath));
        }

        const bool isRels = isRelsPartPath(partPath);
        const bool isXml = isRels ||
                           lowerPath.endsWith(QStringLiteral(".xml")) ||
                           ct.endsWith(QStringLiteral("+xml"), Qt::CaseInsensitive) ||
                           ct.compare(QStringLiteral("application/xml"), Qt::CaseInsensitive) == 0;

        AiOoxmlPartInfo pInfo;
        pInfo.partPath = partPath;
        pInfo.contentType = ct;
        pInfo.sha256 = m_partSha256ByPath.value(partPath);
        pInfo.uncompressedBytes = bytes.size();
        pInfo.isXml = isXml;
        pInfo.isRelationships = isRels;
        pInfo.isBinary = !isXml;
        m_audit.parts.append(pInfo);

        // Capability & limitation detection
        if (lowerPath.endsWith(QStringLiteral("vbaproject.bin")) ||
            ct.contains(QStringLiteral("vbaProject"), Qt::CaseInsensitive) ||
            ct.contains(QStringLiteral("macroEnabled"), Qt::CaseInsensitive)) {
            m_audit.hasMacros = true;
            appendUniqueString(m_audit.warnings, QStringLiteral("Обнаружен макрос VBA (%1); выполнение макросов отключено, при записи часть сохраняется без изменений.").arg(partPath));
        }
        if (lowerPath.startsWith(QStringLiteral("_xmlsignatures/")) ||
            ct.contains(QStringLiteral("digital-signature"), Qt::CaseInsensitive)) {
            m_audit.hasDigitalSignatures = true;
            appendUniqueString(m_audit.warnings, QStringLiteral("Документ содержит электронную подпись (%1); изменение копии нарушит подпись и требует явного разрешения.").arg(partPath));
        }
        if (lowerPath.contains(QStringLiteral("/charts/"))) {
            m_audit.hasUnsupportedParts = true;
            appendUniqueString(m_audit.unsupportedFeatures, QStringLiteral("charts"));
            appendUniqueString(m_audit.warnings, QStringLiteral("Неподдерживаемая для правки часть диаграммы сохранена как непрозрачная: %1").arg(partPath));
        }
        if (lowerPath.contains(QStringLiteral("/diagrams/"))) {
            m_audit.hasUnsupportedParts = true;
            appendUniqueString(m_audit.unsupportedFeatures, QStringLiteral("smartart_diagrams"));
            appendUniqueString(m_audit.warnings, QStringLiteral("Неподдерживаемая для правки часть SmartArt сохранена как непрозрачная: %1").arg(partPath));
        }
        if (lowerPath.contains(QStringLiteral("/embeddings/")) || lowerPath.contains(QStringLiteral("/activex/"))) {
            m_audit.hasUnsupportedParts = true;
            appendUniqueString(m_audit.unsupportedFeatures, QStringLiteral("ole_or_activex"));
            appendUniqueString(m_audit.warnings, QStringLiteral("Неподдерживаемый встроенный OLE/ActiveX-объект сохранён как непрозрачный: %1").arg(partPath));
        }

        if (isRels) {
            QString sourcePart;
            const QString baseDir = baseDirAndSourcePartForRels(partPath, &sourcePart);
            if (!sourcePart.isEmpty() && !m_canonicalPathByLower.contains(sourcePart.toLower())) {
                m_audit.errors.append(QStringLiteral("Файл связей '%1' относится к отсутствующей части '%2'.").arg(partPath, sourcePart));
            }
            QList<AiOoxmlRelationship> relList;
            QSet<QString> seenIds;
            QXmlStreamReader rReader(bytes);
            while (!rReader.atEnd()) {
                const QXmlStreamReader::TokenType tok = rReader.readNext();
                if (tok == QXmlStreamReader::StartElement && rReader.name().toString() == QLatin1String("Relationship")) {
                    AiOoxmlRelationship rel;
                    rel.id = rReader.attributes().value(QStringLiteral("Id")).toString().trimmed();
                    rel.type = rReader.attributes().value(QStringLiteral("Type")).toString().trimmed();
                    rel.target = rReader.attributes().value(QStringLiteral("Target")).toString().trimmed();
                    rel.targetMode = rReader.attributes().value(QStringLiteral("TargetMode")).toString().trimmed();
                    rel.isExternal = (rel.targetMode.compare(QStringLiteral("External"), Qt::CaseInsensitive) == 0);

                    if (rel.id.isEmpty() || rel.type.isEmpty() || rel.target.isEmpty()) {
                        m_audit.errors.append(QStringLiteral("Неполная связь в '%1' (отсутствует Id/Type/Target).").arg(partPath));
                    } else if (seenIds.contains(rel.id)) {
                        m_audit.errors.append(QStringLiteral("Дублирующийся Id='%1' в файле связей '%2'.").arg(rel.id, partPath));
                    } else {
                        seenIds.insert(rel.id);
                    }

                    if (rel.type.contains(QStringLiteral("/digital-signature/"), Qt::CaseInsensitive)) {
                        m_audit.hasDigitalSignatures = true;
                    }

                    if (rel.isExternal) {
                        m_audit.hasExternalLinks = true;
                    } else if (!rel.target.isEmpty()) {
                        QString targetPathOnly = rel.target;
                        const int hashPos = targetPathOnly.indexOf(QLatin1Char('#'));
                        if (hashPos > 0) targetPathOnly = targetPathOnly.left(hashPos);
                        QString resolveErr;
                        const QString resolved = AiOoxmlArchive::resolveRelativePartPath(baseDir, targetPathOnly, &resolveErr);
                        if (resolved.isEmpty()) {
                            m_audit.errors.append(QStringLiteral("Недопустимый Target='%1' в '%2': %3").arg(rel.target, partPath, resolveErr));
                        } else {
                            rel.resolvedPartPath = m_canonicalPathByLower.value(resolved.toLower(), resolved);
                            if (!m_canonicalPathByLower.contains(resolved.toLower())) {
                                m_audit.errors.append(QStringLiteral("Висячая связь '%1' -> '%2' в '%3' (часть отсутствует в архиве).")
                                                          .arg(rel.id, resolved, partPath));
                            }
                        }
                    }

                    if (sourcePart.isEmpty() && !rel.isExternal &&
                        rel.type.endsWith(QStringLiteral("/officeDocument"), Qt::CaseInsensitive) &&
                        !rel.resolvedPartPath.isEmpty()) {
                        m_audit.mainPartPath = rel.resolvedPartPath;
                        const AiOoxmlPackageKind mainCtKind = kindFromMainContentType(m_contentTypes.contentTypeForPart(m_audit.mainPartPath));
                        if (mainCtKind != AiOoxmlPackageKind::Unknown) {
                            m_audit.detectedKind = mainCtKind;
                        }
                    }

                    relList.append(rel);
                    m_audit.totalRelationships++;
                }
            }
            if (rReader.hasError()) {
                m_audit.errors.append(xmlLocationError(partPath, rReader));
            }
            m_audit.relationshipsBySource.insert(sourcePart, relList);
        } else if (isXml) {
            QXmlStreamReader xReader(bytes);
            bool foundOmml = false;
            while (!xReader.atEnd()) {
                const QXmlStreamReader::TokenType tok = xReader.readNext();
                if (tok == QXmlStreamReader::StartElement) {
                    const QString localName = xReader.name().toString();
                    if (localName == QLatin1String("oMath") || localName == QLatin1String("oMathPara")) {
                        foundOmml = true;
                    }
                }
            }
            if (xReader.hasError()) {
                m_audit.errors.append(xmlLocationError(partPath, xReader));
            }
            if (foundOmml) {
                m_audit.hasUnsupportedParts = true;
                appendUniqueString(m_audit.unsupportedFeatures, QStringLiteral("omml_math"));
                appendUniqueString(m_audit.warnings, QStringLiteral("Обнаружена математическая формула OMML в '%1'; поддерживается только чтение/сохранение без правки формул.").arg(partPath));
            }
        }
    }

    if (!hasRootRels) {
        m_audit.errors.append(QStringLiteral("Отсутствует обязательный корневой файл связей '_rels/.rels'."));
    }

    m_audit.ok = m_audit.errors.isEmpty();
    return true;
}

QStringList AiOoxmlPackage::partPaths() const
{
    return m_partBytesByPath.keys();
}

bool AiOoxmlPackage::hasPart(const QString &partPath) const
{
    const QString normLower = normalizePartPath(partPath).toLower();
    return m_canonicalPathByLower.contains(normLower);
}

QByteArray AiOoxmlPackage::partBytes(const QString &partPath) const
{
    const QString normLower = normalizePartPath(partPath).toLower();
    const QString canon = m_canonicalPathByLower.value(normLower);
    if (canon.isEmpty()) return {};
    return m_partBytesByPath.value(canon);
}

QByteArray AiOoxmlPackage::partSha256(const QString &partPath) const
{
    const QString normLower = normalizePartPath(partPath).toLower();
    const QString canon = m_canonicalPathByLower.value(normLower);
    if (canon.isEmpty()) return {};
    return m_partSha256ByPath.value(canon);
}

QString AiOoxmlPackage::mainDocumentPartPath() const
{
    return m_audit.mainPartPath;
}

AiOoxmlPackageAudit AiOoxmlPackage::audit() const
{
    return m_audit;
}

bool AiOoxmlPackage::commitDraftToFile(const QString &destPath,
                                       const QHash<QString, QByteArray> &modifiedParts,
                                       const QSet<QString> &allowedModifiedParts,
                                       const QSet<QString> &removedParts,
                                       bool allowDropSignatures,
                                       bool overwriteDest,
                                       AiOoxmlDraftCommitReport &reportOut) const
{
    reportOut = AiOoxmlDraftCommitReport{};
    reportOut.outputPath = QDir::toNativeSeparators(destPath);

    if (!m_open) {
        reportOut.error = QStringLiteral("Исходный OOXML-пакет не открыт.");
        return false;
    }
    if (AiToolCancellation::isCancelled()) {
        reportOut.error = QStringLiteral("Запись черновика OOXML отменена пользователем.");
        return false;
    }
    if (destPath.trimmed().isEmpty()) {
        reportOut.error = QStringLiteral("Не указан путь назначения для черновика OOXML.");
        return false;
    }
    if (m_audit.hasDigitalSignatures && !allowDropSignatures) {
        reportOut.error = QStringLiteral("Пакет содержит электронную подпись; изменение копии запрещено без явного согласия на сброс подписи.");
        return false;
    }

    QSet<QString> allowedLower;
    for (const QString &ap : allowedModifiedParts) {
        allowedLower.insert(normalizePartPath(ap).toLower());
    }

    QMap<QString, QByteArray> normalizedModByLower;
    QMap<QString, QString> modOriginalCaseByLower;
    for (auto it = modifiedParts.constBegin(); it != modifiedParts.constEnd(); ++it) {
        const QString norm = normalizePartPath(it.key());
        const QString low = norm.toLower();
        if (!allowedLower.contains(low)) {
            reportOut.error = QStringLiteral("Модификация части '%1' не входит в разрешённый список изменений.").arg(norm);
            return false;
        }
        normalizedModByLower.insert(low, it.value());
        modOriginalCaseByLower.insert(low, norm);
    }

    QSet<QString> removedLower;
    for (const QString &rp : removedParts) {
        const QString norm = normalizePartPath(rp);
        const QString low = norm.toLower();
        if (!allowedLower.contains(low)) {
            reportOut.error = QStringLiteral("Удаление части '%1' не входит в разрешённый список изменений.").arg(norm);
            return false;
        }
        removedLower.insert(low);
    }

    if (!overwriteDest) {
        const QFileInfo dstInfo(destPath);
        if (dstInfo.exists() || dstInfo.isSymLink()) {
            reportOut.error = QStringLiteral("Целевой файл уже существует и перезапись запрещена: %1")
                                  .arg(QDir::toNativeSeparators(destPath));
            return false;
        }
    }

    // Assemble next container parts deterministically
    QList<QPair<QString, QByteArray>> outEntries;
    QSet<QString> emittedLower;
    for (auto it = m_partBytesByPath.constBegin(); it != m_partBytesByPath.constEnd(); ++it) {
        const QString &origPath = it.key();
        const QString low = origPath.toLower();
        if (removedLower.contains(low)) {
            reportOut.removedParts.append(origPath);
            continue;
        }
        if (normalizedModByLower.contains(low)) {
            outEntries.append(qMakePair(origPath, normalizedModByLower.value(low)));
            reportOut.modifiedParts.append(origPath);
            emittedLower.insert(low);
        } else {
            outEntries.append(qMakePair(origPath, it.value()));
            reportOut.preservedParts.append(origPath);
            emittedLower.insert(low);
        }
    }
    for (auto it = normalizedModByLower.constBegin(); it != normalizedModByLower.constEnd(); ++it) {
        if (!emittedLower.contains(it.key()) && !removedLower.contains(it.key())) {
            const QString targetName = modOriginalCaseByLower.value(it.key());
            outEntries.append(qMakePair(targetName, it.value()));
            reportOut.addedParts.append(targetName);
        }
    }
    std::sort(outEntries.begin(), outEntries.end(), [](const auto &a, const auto &b) {
        return a.first < b.first;
    });

    const QFileInfo dstFi(destPath);
    const QString dstDir = dstFi.absolutePath();
    if (!QDir().mkpath(dstDir)) {
        reportOut.error = QStringLiteral("Не удалось создать каталог назначения: %1").arg(dstDir);
        return false;
    }

    const QString stagingPath = QDir(dstDir).filePath(
        QStringLiteral(".aicore_ooxml_tmp_%1.zip").arg(QUuid::createUuid().toString(QUuid::WithoutBraces).left(12)));

    if (AiToolCancellation::isCancelled()) {
        reportOut.error = QStringLiteral("Запись черновика OOXML отменена перед упаковкой.");
        return false;
    }

    if (!AiCadOfficeEngine::writeStoreZip(stagingPath, outEntries)) {
        QFile::remove(stagingPath);
        reportOut.error = QStringLiteral("Не удалось записать временный OOXML-пакет '%1'.").arg(stagingPath);
        return false;
    }

    // Invariant 3: reopen draft package and verify unpacked SHA-256 of every untouched part + full graph audit
    AiOoxmlPackage verifiedPkg;
    QString openErr;
    if (!verifiedPkg.open(stagingPath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) {
        QFile::remove(stagingPath);
        reportOut.error = QStringLiteral("Повторное открытие черновика OOXML не удалось: %1").arg(openErr);
        return false;
    }

    const AiOoxmlPackageAudit draftAudit = verifiedPkg.audit();
    if (!draftAudit.ok) {
        reportOut.validationErrors = draftAudit.errors;
        for (const QString &modP : reportOut.modifiedParts) {
            reportOut.partStatuses.insert(modP, AiOoxmlPartStatus::Unverifiable);
        }
        QFile::remove(stagingPath);
        reportOut.error = QStringLiteral("Проверка структуры/связей черновика не пройдена: %1")
                              .arg(draftAudit.errors.join(QStringLiteral("; ")));
        return false;
    }

    for (const QString &kept : reportOut.preservedParts) {
        const QByteArray oldHash = m_partSha256ByPath.value(kept);
        const QByteArray newHash = verifiedPkg.partSha256(kept);
        if (oldHash.isEmpty() || oldHash != newHash) {
            reportOut.unchangedHashMismatches.append(kept);
            reportOut.partStatuses.insert(kept, AiOoxmlPartStatus::Unverifiable);
        } else {
            reportOut.partStatuses.insert(kept, AiOoxmlPartStatus::PreservedOpaque);
        }
    }
    if (!reportOut.unchangedHashMismatches.isEmpty()) {
        QFile::remove(stagingPath);
        reportOut.error = QStringLiteral("Неизменяемые части изменились после перепаковки: %1")
                              .arg(reportOut.unchangedHashMismatches.join(QStringLiteral(", ")));
        return false;
    }

    for (const QString &modP : reportOut.modifiedParts) {
        reportOut.partStatuses.insert(modP, AiOoxmlPartStatus::ModifiedVerified);
    }
    for (const QString &addP : reportOut.addedParts) {
        reportOut.partStatuses.insert(addP, AiOoxmlPartStatus::ModifiedVerified);
    }

    if (AiToolCancellation::isCancelled()) {
        QFile::remove(stagingPath);
        reportOut.error = QStringLiteral("Запись черновика OOXML отменена перед фиксацией.");
        return false;
    }

    QString moveErr;
    if (!moveStagingFileAtomic(stagingPath, destPath, overwriteDest, &moveErr)) {
        QFile::remove(stagingPath);
        reportOut.error = moveErr;
        return false;
    }

    reportOut.ok = true;
    return true;
}

#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
namespace {

bool buildDomPreservingSpacesQt64(QXmlStreamReader &reader,
                                  QDomDocument &dom,
                                  QString *errorMsgOut,
                                  int *errorLineOut,
                                  int *errorColOut)
{
    dom = QDomDocument();
    QList<QDomNode> stack;
    bool hasRoot = false;
    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        switch (token) {
        case QXmlStreamReader::StartElement: {
            QDomElement elem = dom.createElement(reader.qualifiedName().toString());
            for (const QXmlStreamNamespaceDeclaration &ns : reader.namespaceDeclarations()) {
                const QString prefix = ns.prefix().toString();
                const QString attrName = prefix.isEmpty()
                                             ? QStringLiteral("xmlns")
                                             : (QStringLiteral("xmlns:") + prefix);
                elem.setAttribute(attrName, ns.namespaceUri().toString());
            }
            for (const QXmlStreamAttribute &attr : reader.attributes()) {
                elem.setAttribute(attr.qualifiedName().toString(), attr.value().toString());
            }
            QDomNode inserted = stack.isEmpty() ? dom.appendChild(elem) : stack.last().appendChild(elem);
            stack.append(inserted);
            hasRoot = true;
            break;
        }
        case QXmlStreamReader::EndElement:
            if (!stack.isEmpty()) {
                stack.removeLast();
            }
            break;
        case QXmlStreamReader::Characters: {
            const QString txt = reader.text().toString();
            if (!txt.isEmpty() && !stack.isEmpty()) {
                if (reader.isCDATA()) {
                    stack.last().appendChild(dom.createCDATASection(txt));
                } else {
                    stack.last().appendChild(dom.createTextNode(txt));
                }
            }
            break;
        }
        case QXmlStreamReader::Comment: {
            QDomComment c = dom.createComment(reader.text().toString());
            if (stack.isEmpty()) dom.appendChild(c); else stack.last().appendChild(c);
            break;
        }
        case QXmlStreamReader::ProcessingInstruction: {
            QDomProcessingInstruction pi = dom.createProcessingInstruction(
                reader.processingInstructionTarget().toString(),
                reader.processingInstructionData().toString());
            if (stack.isEmpty()) dom.appendChild(pi); else stack.last().appendChild(pi);
            break;
        }
        case QXmlStreamReader::EntityReference:
            if (!stack.isEmpty()) {
                stack.last().appendChild(dom.createEntityReference(reader.name().toString()));
            }
            break;
        default:
            break;
        }
    }
    if (reader.hasError()) {
        if (errorMsgOut) *errorMsgOut = reader.errorString();
        if (errorLineOut) *errorLineOut = int(reader.lineNumber());
        if (errorColOut) *errorColOut = int(reader.columnNumber());
        dom = QDomDocument();
        return false;
    }
    if (!hasRoot) {
        if (errorMsgOut) *errorMsgOut = QStringLiteral("Unexpected end of XML document.");
        if (errorLineOut) *errorLineOut = int(reader.lineNumber());
        if (errorColOut) *errorColOut = int(reader.columnNumber());
        return false;
    }
    return true;
}

} // namespace
#endif

namespace {

// A document tree takes about 0.5 KB per element, and code that walks it calls itself once per level.
constexpr qint64 kMaxXmlElements = 5'000'000;
constexpr int kMaxXmlDepth = 512;

/// Reads the part once without building a tree and refuses what must not become one. The DTD is forbidden in Office packages
/// (ECMA-376, part 2, 8.1.4), and its entities would vanish from the text without a trace.
bool xmlIsSafe(const QByteArray &xml, QString *errorMsgOut, int *errorLineOut, int *errorColOut)
{
    QXmlStreamReader r(xml);
    r.setNamespaceProcessing(false);
    qint64 elements = 0;
    int depth = 0;
    QString why;
    while (!r.atEnd() && why.isEmpty()) {
        switch (r.readNext()) {
        case QXmlStreamReader::StartElement:
            if (++depth > kMaxXmlDepth) why = QStringLiteral("вложенность элементов больше %1 уровней").arg(kMaxXmlDepth);
            if (++elements > kMaxXmlElements) why = QStringLiteral("в части документа больше %1 элементов, это сверх предела программы").arg(kMaxXmlElements);
            if ((elements & 0xffff) == 0 && AiToolCancellation::isCancelled()) why = QStringLiteral("чтение остановлено пользователем");
            break;
        case QXmlStreamReader::EndElement: --depth; break;
        case QXmlStreamReader::DTD: why = QStringLiteral("часть содержит объявление DTD, в файлах Office оно запрещено"); break;
        default: break;
        }
    }
    if (why.isEmpty()) return true; // syntax errors are reported by the tree builder
    if (errorMsgOut) *errorMsgOut = why;
    if (errorLineOut) *errorLineOut = int(r.lineNumber());
    if (errorColOut) *errorColOut = int(r.columnNumber());
    return false;
}

} // namespace

bool AiOoxmlPackage::setDomContent(QDomDocument &dom, const QByteArray &xmlBytes, QString *errorMsgOut)
{
    if (!xmlIsSafe(xmlBytes, errorMsgOut, nullptr, nullptr)) return false;
    const bool ok = static_cast<bool>(dom.setContent(xmlBytes));
    if (!ok && errorMsgOut) *errorMsgOut = QStringLiteral("ошибка в тексте XML");
    return ok;
}

bool AiOoxmlPackage::setDomContent(QDomDocument &dom, QIODevice *device, QString *errorMsgOut)
{
    return device && setDomContent(dom, device->readAll(), errorMsgOut);
}

bool AiOoxmlPackage::setDomContentPreserveSpaces(QDomDocument &dom,
                                                 const QByteArray &xmlBytes,
                                                 QString *errorMsgOut,
                                                 int *errorLineOut,
                                                 int *errorColOut)
{
    if (!xmlIsSafe(xmlBytes, errorMsgOut, errorLineOut, errorColOut)) return false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    const auto res = dom.setContent(xmlBytes, QDomDocument::ParseOption::PreserveSpacingOnlyNodes);
    if (!res) {
        if (errorMsgOut) *errorMsgOut = res.errorMessage;
        if (errorLineOut) *errorLineOut = res.errorLine;
        if (errorColOut) *errorColOut = res.errorColumn;
        return false;
    }
    return true;
#else
    QXmlStreamReader reader(xmlBytes);
    reader.setNamespaceProcessing(false);
    return buildDomPreservingSpacesQt64(reader, dom, errorMsgOut, errorLineOut, errorColOut);
#endif
}

bool AiOoxmlPackage::setDomContentPreserveSpaces(QDomDocument &dom,
                                                 const QString &xmlText,
                                                 QString *errorMsgOut,
                                                 int *errorLineOut,
                                                 int *errorColOut)
{
    return setDomContentPreserveSpaces(dom, xmlText.toUtf8(), errorMsgOut, errorLineOut, errorColOut);
}

bool AiOoxmlPackage::setDomContentPreserveSpaces(QDomDocument &dom,
                                                 QIODevice *device,
                                                 QString *errorMsgOut,
                                                 int *errorLineOut,
                                                 int *errorColOut)
{
    if (!device) {
        if (errorMsgOut) *errorMsgOut = QStringLiteral("Null XML device.");
        return false;
    }
    return setDomContentPreserveSpaces(dom, device->readAll(), errorMsgOut, errorLineOut, errorColOut);
}
