#include "intl/AiSymbolTemplateCatalog.h"
#include "AiDomainGuide.h"
#include "documents/AiOoxmlPackage.h"
#include "intl/AiStandardsPackManager.h"
#include "intl/AiUnitCatalog.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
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
    o.insert(QStringLiteral("standard_profile"), standardProfile);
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

AiLocalSymbolTemplateProvider AiLocalSymbolTemplateProvider::createBuiltInCatalogForProfile(
    const QString& standardsProfileId)
{
    bool recognized = false;
    const QString profile = AiDomainGuide::normalizeStandardsProfileId(standardsProfileId, &recognized);
    const QString fam = (profile == QLatin1String("UNIVERSAL")) ? QStringLiteral("ISO_5457") : profile;
    const QString unitId = (fam == QLatin1String("ASME_Y14")) ? QStringLiteral("in") : QStringLiteral("mm");

    AiLocalSymbolTemplateProvider provider(QStringLiteral("builtin.%1").arg(profile.toLower()));
    auto addSym = [&](const QString& role,
                      const QString& blockName,
                      double widthMm,
                      double heightMm,
                      const QString& graphicsTag,
                      const QJsonObject& params = QJsonObject()) {
        AiSymbolDescriptor d;
        d.symbolId = QStringLiteral("builtin.%1.%2").arg(profile.toLower(), role);
        d.role = role;
        d.version = QStringLiteral("1.0.0");
        d.unitId = unitId;
        d.anchorPoint = QPointF(0.0, 0.0);
        d.physicalWidthMm = widthMm;
        d.physicalHeightMm = heightMm;
        d.blockName = blockName;
        d.graphicsTag = graphicsTag;
        d.licenseTerms = QStringLiteral("MIT/EngiCore-BuiltIn");
        d.redistributionAllowed = true;
        d.assetFormat = QStringLiteral("procedural");
        d.standardProfile = profile;
        d.parameters = params;
        provider.registerSymbol(d);
    };

    if (fam == QLatin1String("ASME_Y14")) {
        addSym(QStringLiteral("level_mark"), QStringLiteral("ASME_LEVEL_MARK"), 20.0, 9.0, QStringLiteral("ASME Y14 Target Datum"));
        addSym(QStringLiteral("axis_bubble"), QStringLiteral("ASME_AXIS_BUBBLE"), 10.4, 9.0, QStringLiteral("ASME/AIA Hex Grid Head"));
        addSym(QStringLiteral("room_tag"), QStringLiteral("ASME_ROOM_TAG"), 12.0, 10.5, QStringLiteral("ASME Boxed Room Tag"));
        addSym(QStringLiteral("north_arrow"), QStringLiteral("ASME_NORTH_ARROW"), 11.0, 18.0, QStringLiteral("US Arch North Arrow"));
        addSym(QStringLiteral("revision_tag"), QStringLiteral("ASME_REV_TAG"), 8.0, 7.0, QStringLiteral("ASME Y14.35 Rev Delta"));
        addSym(QStringLiteral("section_head"), QStringLiteral("ASME_SECTION_HEAD"), 11.0, 13.7, QStringLiteral("ASME/AIA Section Callout"));
    } else if (fam == QLatin1String("ISO_5457")) {
        addSym(QStringLiteral("level_mark"), QStringLiteral("ISO_LEVEL_MARK"), 17.5, 9.0, QStringLiteral("ISO 128 Elevation Mark"));
        addSym(QStringLiteral("axis_bubble"), QStringLiteral("ISO_AXIS_BUBBLE"), 11.2, 11.2, QStringLiteral("ISO Grid Bubble"));
        addSym(QStringLiteral("room_tag"), QStringLiteral("ISO_ROOM_TAG"), 20.0, 9.0, QStringLiteral("ISO Boxed Room Tag"));
        addSym(QStringLiteral("north_arrow"), QStringLiteral("ISO_NORTH_ARROW"), 11.0, 17.0, QStringLiteral("ISO North Pointer"));
        addSym(QStringLiteral("revision_tag"), QStringLiteral("ISO_REV_TAG"), 7.3, 6.3, QStringLiteral("ISO Revision Delta"));
        addSym(QStringLiteral("section_head"), QStringLiteral("ISO_SECTION_HEAD"), 12.0, 7.2, QStringLiteral("ISO 128 Section Arrow"));
    } else {
        addSym(QStringLiteral("level_mark"), QStringLiteral("SPDS_LEVEL_MARK"), 18.0, 9.5, QStringLiteral("GOST R 21.101 Level Mark"));
        addSym(QStringLiteral("axis_bubble"), QStringLiteral("SPDS_AXIS_BUBBLE"), 10.0, 10.0, QStringLiteral("SPDS Axis Bubble"));
        addSym(QStringLiteral("room_tag"), QStringLiteral("SPDS_ROOM_TAG"), 12.0, 17.0, QStringLiteral("SPDS Room Marker"));
        addSym(QStringLiteral("north_arrow"), QStringLiteral("SPDS_NORTH_ARROW"), 12.0, 20.0, QStringLiteral("GOST North Arrow"));
        addSym(QStringLiteral("revision_tag"), QStringLiteral("SPDS_REV_TRIANGLE"), 7.2, 6.3, QStringLiteral("GOST 21.101 Rev Triangle"));
        addSym(QStringLiteral("section_head"), QStringLiteral("SPDS_SECTION_HEAD"), 12.0, 7.5, QStringLiteral("GOST 2.305 Section Cut Head"));
    }

    addSym(QStringLiteral("door_single"), QStringLiteral("AR_DOOR_SINGLE"), 1.0, 1.0, QStringLiteral("Single Leaf Door Swing"));
    addSym(QStringLiteral("window_plan"), QStringLiteral("AR_WINDOW"), 1.0, 1.0, QStringLiteral("Window Plan Glazing"));
    addSym(QStringLiteral("window_elevation"), QStringLiteral("AR_WINDOW_ELEV"), 1.0, 1.0, QStringLiteral("Window Facade Elevation"));
    addSym(QStringLiteral("door_elevation"), QStringLiteral("AR_DOOR_ELEV"), 1.0, 1.0, QStringLiteral("Door Facade Elevation"));
    addSym(QStringLiteral("electrical_panel"), QStringLiteral("EOM_PANEL"), 12.0, 7.0, QStringLiteral("Electrical Panel Board"));
    addSym(QStringLiteral("circuit_breaker"), QStringLiteral("EOM_BREAKER"), 5.6, 12.0, QStringLiteral("Circuit Breaker Switch"));
    addSym(QStringLiteral("valve"), QStringLiteral("OV_VALVE"), 10.0, 6.0, QStringLiteral("Shutoff Butterfly/Gate Valve"));

    return provider;
}

AiSymbolResolveResult AiSymbolCatalogResolver::resolveForProfile(const QString& standardsProfileId,
                                                                 const AiSymbolPlacement& placement)
{
    const AiLocalSymbolTemplateProvider catalog =
        AiLocalSymbolTemplateProvider::createBuiltInCatalogForProfile(standardsProfileId);
    return resolvePlacement(catalog, placement);
}

QJsonObject AiSymbolCatalogResolver::toDwgInsertSpec(const AiSymbolResolveResult& resolved,
                                                     double scaleDenom,
                                                     const QString& layer)
{
    if (!resolved.ok) {
        return QJsonObject();
    }
    QJsonObject spec{
        {QStringLiteral("type"), QStringLiteral("symbol")},
        {QStringLiteral("block"), resolved.symbol.blockName},
        {QStringLiteral("standard_profile"), resolved.symbol.standardProfile},
        {QStringLiteral("pos"), QJsonArray{
            resolved.resolvedWorldAnchorMeters.x() * 1000.0,
            resolved.resolvedWorldAnchorMeters.y() * 1000.0
        }},
        {QStringLiteral("scale"), scaleDenom > 0.0 ? scaleDenom : 100.0}
    };
    if (!layer.trimmed().isEmpty()) {
        spec.insert(QStringLiteral("layer"), layer.trimmed());
    }
    return spec;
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
