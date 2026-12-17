#include "intl/AiSymbolTemplateCatalog.h"
#include "documents/AiOoxmlPackage.h"
#include "intl/AiStandardsPackManager.h"
#include "intl/AiUnitCatalog.h"

#include <QFile>
#include <QFileInfo>
#include <QtMath>

#include <cmath>

namespace {

bool validateLicenseTerms(const QString& licenseTerms, QString* errOut)
{
    const QString cleaned = licenseTerms.trimmed();
    const QString lower = cleaned.toLower();
    if (cleaned.isEmpty()
        || lower == QLatin1String("unlicensed")
        || lower == QLatin1String("none")
        || lower.contains(QLatin1String("restricted_prohibited"))) {
        if (errOut) {
            *errOut = QStringLiteral("Symbol or template asset rejected due to missing or prohibited license terms");
        }
        return false;
    }
    return true;
}

bool validateSymbolMetadata(const AiSymbolDescriptor& meta, QString* errorCodeOut, QString* errorMessageOut)
{
    if (meta.symbolId.trimmed().isEmpty() || meta.role.trimmed().isEmpty()) {
        if (errorCodeOut) *errorCodeOut = QStringLiteral("invalid_symbol_identity");
        if (errorMessageOut) *errorMessageOut = QStringLiteral("Symbol descriptor requires non-empty symbolId and role");
        return false;
    }
    if (!AiStandardsPackManager::isValidSemver(meta.version)) {
        if (errorCodeOut) *errorCodeOut = QStringLiteral("invalid_symbol_version");
        if (errorMessageOut) *errorMessageOut = QStringLiteral("Invalid semver '%1' on symbol '%2'").arg(meta.version, meta.symbolId);
        return false;
    }
    const AiUnitResolution uRes = AiUnitCatalog::resolve(meta.unitId, AiUnitProfile::StrictUnambiguous);
    if (!uRes.ok || uRes.dimension != AiUnitDimension::Length) {
        if (errorCodeOut) *errorCodeOut = QStringLiteral("invalid_symbol_unit");
        if (errorMessageOut) {
            *errorMessageOut = QStringLiteral("Symbol unit '%1' must be an unambiguous Length unit (%2)")
                                   .arg(meta.unitId, uRes.error);
        }
        return false;
    }
    if (!validateLicenseTerms(meta.licenseTerms, errorMessageOut)) {
        if (errorCodeOut) *errorCodeOut = QStringLiteral("license_rejected");
        return false;
    }
    return true;
}

bool parametersMatchSubset(const QJsonObject& symbolParams, const QJsonObject& requiredParams)
{
    for (auto it = requiredParams.constBegin(); it != requiredParams.constEnd(); ++it) {
        if (!symbolParams.contains(it.key()) || symbolParams.value(it.key()) != it.value()) {
            return false;
        }
    }
    return true;
}

AiTemplateImportResult failImport(const QString& code, const QString& msg)
{
    AiTemplateImportResult r;
    r.ok = false;
    r.errorCode = code;
    r.errorMessage = msg;
    return r;
}

} // namespace

QJsonObject AiSymbolDescriptor::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("symbol_id"), symbolId);
    o.insert(QStringLiteral("role"), role);
    o.insert(QStringLiteral("version"), version);
    o.insert(QStringLiteral("unit_id"), unitId);
    o.insert(QStringLiteral("anchor_x"), anchorPoint.x());
    o.insert(QStringLiteral("anchor_y"), anchorPoint.y());
    o.insert(QStringLiteral("physical_width_mm"), physicalWidthMm);
    o.insert(QStringLiteral("physical_height_mm"), physicalHeightMm);
    o.insert(QStringLiteral("block_name"), blockName);
    o.insert(QStringLiteral("graphics_tag"), graphicsTag);
    o.insert(QStringLiteral("license_terms"), licenseTerms);
    o.insert(QStringLiteral("redistribution_allowed"), redistributionAllowed);
    o.insert(QStringLiteral("asset_path"), assetPath);
    o.insert(QStringLiteral("asset_format"), assetFormat);
    o.insert(QStringLiteral("parameters"), parameters);
    return o;
}

QJsonObject AiSymbolResolveResult::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("error_code"), errorCode);
    o.insert(QStringLiteral("error_message"), errorMessage);
    o.insert(QStringLiteral("silent_fallback_used"), silentFallbackUsed);
    if (ok) {
        o.insert(QStringLiteral("symbol"), symbol.toJson());
        o.insert(QStringLiteral("anchor_offset_m"), QJsonObject{
            {QStringLiteral("x"), anchorOffsetMeters.x()},
            {QStringLiteral("y"), anchorOffsetMeters.y()}
        });
        o.insert(QStringLiteral("resolved_world_anchor_m"), QJsonObject{
            {QStringLiteral("x"), resolvedWorldAnchorMeters.x()},
            {QStringLiteral("y"), resolvedWorldAnchorMeters.y()}
        });
    }
    return o;
}

QJsonObject AiTemplateImportResult::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("error_code"), errorCode);
    o.insert(QStringLiteral("error_message"), errorMessage);
    o.insert(QStringLiteral("detected_format"), detectedFormat);
    if (ok) {
        o.insert(QStringLiteral("descriptor"), descriptor.toJson());
    }
    return o;
}

AiLocalSymbolTemplateProvider::AiLocalSymbolTemplateProvider(QString providerId)
    : m_providerId(providerId.trimmed().isEmpty() ? QStringLiteral("local.symbol_catalog") : providerId.trimmed())
{
}

QString AiLocalSymbolTemplateProvider::providerId() const
{
    return m_providerId;
}

QVector<AiSymbolDescriptor> AiLocalSymbolTemplateProvider::listByRole(const QString& role) const
{
    QVector<AiSymbolDescriptor> out;
    for (const AiSymbolDescriptor& s : m_symbols) {
        if (s.role.compare(role.trimmed(), Qt::CaseInsensitive) == 0) {
            out.append(s);
        }
    }
    return out;
}

bool AiLocalSymbolTemplateProvider::findById(const QString& symbolId, AiSymbolDescriptor* out) const
{
    for (const AiSymbolDescriptor& s : m_symbols) {
        if (s.symbolId == symbolId.trimmed()) {
            if (out) {
                *out = s;
            }
            return true;
        }
    }
    return false;
}

bool AiLocalSymbolTemplateProvider::registerSymbol(const AiSymbolDescriptor& symbol,
                                                   QString* errorCodeOut,
                                                   QString* errorMessageOut)
{
    if (!validateSymbolMetadata(symbol, errorCodeOut, errorMessageOut)) {
        return false;
    }
    for (int i = 0; i < m_symbols.size(); ++i) {
        if (m_symbols.at(i).symbolId == symbol.symbolId) {
            m_symbols[i] = symbol;
            return true;
        }
    }
    m_symbols.append(symbol);
    return true;
}

AiTemplateImportResult AiLocalSymbolTemplateProvider::importTemplateAsset(const QString& filePath,
                                                                          const AiSymbolDescriptor& meta)
{
    QString errCode, errMsg;
    if (!validateSymbolMetadata(meta, &errCode, &errMsg)) {
        return failImport(errCode, errMsg);
    }

    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        return failImport(QStringLiteral("missing_asset"),
                          QStringLiteral("Template asset file not found: '%1'").arg(filePath));
    }

    const QString ext = fi.suffix().trimmed().toLower();
    if (ext != QLatin1String("dwt") && ext != QLatin1String("dxf")
        && ext != QLatin1String("dwg") && ext != QLatin1String("docx")) {
        return failImport(QStringLiteral("invalid_asset_format"),
                          QStringLiteral("Unsupported template extension '.%1'; allowed: dwt, dxf, dwg, docx").arg(ext));
    }

    QFile f(fi.absoluteFilePath());
    if (!f.open(QIODevice::ReadOnly)) {
        return failImport(QStringLiteral("invalid_asset_format"),
                          QStringLiteral("Cannot open template asset '%1': %2").arg(filePath, f.errorString()));
    }
    const QByteArray head = f.read(4096);
    f.close();

    if (ext == QLatin1String("dwg") || ext == QLatin1String("dwt")) {
        if (!head.startsWith("AC10")) {
            return failImport(QStringLiteral("invalid_asset_format"),
                              QStringLiteral("File '%1' lacks AC10 DWG/DWT magic header").arg(filePath));
        }
    } else if (ext == QLatin1String("dxf")) {
        const QString textHead = QString::fromLatin1(head).trimmed();
        if (!textHead.startsWith(QLatin1String("0")) && !textHead.contains(QLatin1String("SECTION"))) {
            return failImport(QStringLiteral("invalid_asset_format"),
                              QStringLiteral("File '%1' does not appear to be an ASCII DXF asset").arg(filePath));
        }
    } else if (ext == QLatin1String("docx")) {
        if (!head.startsWith("PK\x03\x04")) {
            return failImport(QStringLiteral("invalid_asset_format"),
                              QStringLiteral("File '%1' is not a valid ZIP/DOCX container").arg(filePath));
        }
        AiOoxmlPackage pkg;
        QString ooxmlErr;
        if (!pkg.open(fi.absoluteFilePath(), AiOoxmlArchive::effectiveDefaultLimits(), &ooxmlErr)
            || !pkg.hasPart(QStringLiteral("[Content_Types].xml"))
            || !pkg.hasPart(QStringLiteral("word/document.xml"))) {
            return failImport(QStringLiteral("invalid_asset_format"),
                              QStringLiteral("DOCX template missing required OOXML parts: %1").arg(ooxmlErr));
        }
    }

    AiSymbolDescriptor stored = meta;
    stored.assetPath = fi.canonicalFilePath();
    stored.assetFormat = ext;
    if (!registerSymbol(stored, &errCode, &errMsg)) {
        return failImport(errCode, errMsg);
    }

    AiTemplateImportResult okRes;
    okRes.ok = true;
    okRes.detectedFormat = ext;
    okRes.descriptor = stored;
    return okRes;
}

AiSymbolResolveResult AiSymbolCatalogResolver::resolvePlacement(const IAiSymbolTemplateProvider& provider,
                                                                const AiSymbolPlacement& placement)
{
    AiSymbolResolveResult res;
    res.silentFallbackUsed = false;

    AiSymbolDescriptor chosen;
    bool found = false;

    if (!placement.preferredSymbolId.trimmed().isEmpty()) {
        if (provider.findById(placement.preferredSymbolId, &chosen)) {
            if (placement.role.trimmed().isEmpty()
                || chosen.role.compare(placement.role.trimmed(), Qt::CaseInsensitive) == 0) {
                found = true;
            }
        }
        if (!found) {
            res.ok = false;
            res.errorCode = QStringLiteral("missing_mandatory_symbol");
            res.errorMessage = QStringLiteral(
                "Mandatory symbol '%1' for role '%2' not found in provider '%3'; silent substitution is forbidden")
                                   .arg(placement.preferredSymbolId, placement.role, provider.providerId());
            return res;
        }
    } else {
        const QVector<AiSymbolDescriptor> candidates = provider.listByRole(placement.role);
        for (const AiSymbolDescriptor& cand : candidates) {
            if (parametersMatchSubset(cand.parameters, placement.parameters)) {
                chosen = cand;
                found = true;
                break;
            }
        }
        if (!found) {
            res.ok = false;
            res.errorCode = QStringLiteral("missing_mandatory_symbol");
            res.errorMessage = QStringLiteral(
                "No symbol in provider '%1' matches role '%2' and required parameters; silent substitution is forbidden")
                                   .arg(provider.providerId(), placement.role);
            return res;
        }
    }

    const AiUnitConversionResult xConv = AiUnitCatalog::convert(
        chosen.anchorPoint.x(), chosen.unitId, QStringLiteral("m"), AiUnitProfile::StrictUnambiguous);
    const AiUnitConversionResult yConv = AiUnitCatalog::convert(
        chosen.anchorPoint.y(), chosen.unitId, QStringLiteral("m"), AiUnitProfile::StrictUnambiguous);
    if (!xConv.ok || !yConv.ok) {
        res.ok = false;
        res.errorCode = QStringLiteral("invalid_symbol_unit");
        res.errorMessage = xConv.ok ? yConv.error : xConv.error;
        return res;
    }

    const double rad = qDegreesToRadians(placement.rotationDeg);
    const double rx = xConv.value * std::cos(rad) - yConv.value * std::sin(rad);
    const double ry = xConv.value * std::sin(rad) + yConv.value * std::cos(rad);

    res.ok = true;
    res.symbol = chosen;
    res.anchorOffsetMeters = QPointF(xConv.value, yConv.value);
    res.resolvedWorldAnchorMeters = QPointF(placement.worldPositionMeters.x() + rx,
                                            placement.worldPositionMeters.y() + ry);
    return res;
}

QMap<QString, int> AiSymbolCatalogResolver::extractRoleBoq(const QVector<AiSymbolResolveResult>& resolved)
{
    QMap<QString, int> boq;
    for (const AiSymbolResolveResult& r : resolved) {
        if (r.ok && !r.symbol.role.trimmed().isEmpty()) {
            boq[r.symbol.role] = boq.value(r.symbol.role, 0) + 1;
        }
    }
    return boq;
}
