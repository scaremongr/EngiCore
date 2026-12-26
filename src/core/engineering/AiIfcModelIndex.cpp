#include "engineering/AiIfcModelIndex.h"
#include "AiBimEngine.h"
#include "AiDwgEngine.h"
#include "AiToolCancellation.h"
#include "intl/AiUnitCatalog.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QtMath>

#include <algorithm>
#include <cmath>

namespace {

bool writeUtf8File(const QString& filePath, const QByteArray& bytes, QString* errOut)
{
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) {
            *errOut = QStringLiteral("Cannot write synthetic IFC file '%1': %2").arg(filePath, f.errorString());
        }
        return false;
    }
    if (f.write(bytes) != bytes.size()) {
        if (errOut) {
            *errOut = QStringLiteral("Short write on '%1'").arg(filePath);
        }
        return false;
    }
    return true;
}

double vecDot(const AiVec3d& a, const AiVec3d& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

AiVec3d vecCross(const AiVec3d& a, const AiVec3d& b)
{
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
}

double vecNorm(const AiVec3d& v)
{
    return std::sqrt(vecDot(v, v));
}

AiVec3d vecNormalize(const AiVec3d& v, const AiVec3d& fallback)
{
    const double len = vecNorm(v);
    if (len <= 1e-12) {
        return fallback;
    }
    return {v.x / len, v.y / len, v.z / len};
}

struct RawStepEntity
{
    int id = 0;
    QString type;
    QStringList args;
};

QStringList splitTopLevelStepArgs(const QString& body)
{
    QStringList out;
    QString cur;
    int depth = 0;
    bool inStr = false;
    const int n = body.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = body.at(i);
        if (inStr) {
            cur.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < n && body.at(i + 1) == QLatin1Char('\'')) {
                    cur.append(body.at(++i));
                } else {
                    inStr = false;
                }
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
            cur.append(ch);
        } else if (ch == QLatin1Char('(')) {
            ++depth;
            cur.append(ch);
        } else if (ch == QLatin1Char(')')) {
            if (depth > 0) --depth;
            cur.append(ch);
        } else if (ch == QLatin1Char(',') && depth == 0) {
            out.append(cur.trimmed());
            cur.clear();
        } else {
            cur.append(ch);
        }
    }
    if (!cur.trimmed().isEmpty() || !out.isEmpty()) {
        out.append(cur.trimmed());
    }
    return out;
}

QString unquoteArg(const QString& arg)
{
    QString t = arg.trimmed();
    if (t == QLatin1String("$") || t == QLatin1String("*")) {
        return {};
    }
    if (t.startsWith(QLatin1Char('\'')) && t.endsWith(QLatin1Char('\'')) && t.size() >= 2) {
        t = t.mid(1, t.size() - 2);
    }
    return AiBimEngine::decodeStepString(t).trimmed();
}

int parseRefId(const QString& arg)
{
    const QString t = arg.trimmed();
    if (!t.startsWith(QLatin1Char('#'))) {
        return 0;
    }
    bool ok = false;
    const int id = t.mid(1).toInt(&ok);
    return ok ? id : 0;
}

QList<int> parseRefListIds(const QString& arg)
{
    QList<int> out;
    QString t = arg.trimmed();
    if (t.startsWith(QLatin1Char('(')) && t.endsWith(QLatin1Char(')'))) {
        t = t.mid(1, t.size() - 2);
    }
    for (const QString& part : t.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const int id = parseRefId(part);
        if (id > 0) {
            out.append(id);
        }
    }
    return out;
}

double parseStepFloat(const QString& arg, double fallback = 0.0)
{
    QString t = arg.trimmed();
    if (t == QLatin1String("$") || t == QLatin1String("*") || t.isEmpty()) {
        return fallback;
    }
    const int lp = t.indexOf(QLatin1Char('('));
    const int rp = t.lastIndexOf(QLatin1Char(')'));
    if (lp > 0 && rp > lp) {
        t = t.mid(lp + 1, rp - lp - 1).trimmed();
    }
    bool ok = false;
    const double v = t.toDouble(&ok);
    return ok ? v : fallback;
}

AiVec3d parseVec3Arg(const QHash<int, RawStepEntity>& ents, int refId, double scaleToMeters, const AiVec3d& defVal, bool* okOut = nullptr)
{
    if (okOut) *okOut = false;
    const auto it = ents.constFind(refId);
    if (it == ents.constEnd() || it->args.isEmpty()) {
        return defVal;
    }
    QString coords = it->args.first().trimmed();
    if (coords.startsWith(QLatin1Char('(')) && coords.endsWith(QLatin1Char(')'))) {
        coords = coords.mid(1, coords.size() - 2);
    }
    const QStringList nums = coords.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (nums.size() < 2) {
        return defVal;
    }
    AiVec3d v;
    v.x = parseStepFloat(nums.at(0)) * scaleToMeters;
    v.y = parseStepFloat(nums.at(1)) * scaleToMeters;
    v.z = (nums.size() >= 3) ? parseStepFloat(nums.at(2)) * scaleToMeters : 0.0;
    if (okOut) *okOut = true;
    return v;
}

/// Множитель «значение IfcQuantityLength -> метры».
double quantityLengthScale(const QHash<int, RawStepEntity>& ents, int unitId, double rawValue, double projectScale)
{
    const auto uIt = ents.constFind(unitId);
    if (uIt != ents.constEnd() && uIt->type == QLatin1String("IFCSIUNIT") && uIt->args.size() >= 4) {
        const QString prefix = uIt->args.at(2).trimmed().toUpper().remove(QLatin1Char('.')).remove(QLatin1Char('$'));
        const AiUnitResolution ur = AiUnitCatalog::resolveIfcUnit(QStringLiteral("METRE"), prefix, AiUnitProfile::MetricIso);
        if (ur.ok) return ur.toBaseScale;
    }
    if (uIt != ents.constEnd() && uIt->type == QLatin1String("IFCCONVERSIONBASEDUNIT") && uIt->args.size() >= 4) {
        const auto mIt = ents.constFind(parseRefId(uIt->args.at(3)));
        if (mIt != ents.constEnd() && mIt->args.size() >= 2) {
            const int baseId = parseRefId(mIt->args.at(1));
            if (baseId > 0 && baseId != unitId && ents.value(baseId).type == QLatin1String("IFCSIUNIT")) {
                return parseStepFloat(mIt->args.at(0), 1.0) * quantityLengthScale(ents, baseId, rawValue, projectScale);
            }
        }
    }
    if (projectScale >= 0.01) return projectScale;
    // Проект в миллиметрах без явной единицы: многие программы пишут количества в метрах.
    return rawValue > 50.0 ? projectScale : 1.0;
}

QMap<QString, QString> extractPsetKeyValues(const QHash<int, RawStepEntity>& ents,
                                            int propSetId,
                                            double* lenM = nullptr,
                                            double* areaM2 = nullptr,
                                            double* volM3 = nullptr,
                                            double* weightKg = nullptr,
                                            double projectScale = 1.0,
                                            QMap<QString, QMap<QString, double>>* quantitySets = nullptr)
{
    QMap<QString, QString> kv;
    const auto defIt = ents.constFind(propSetId);
    if (defIt == ents.constEnd()) {
        return kv;
    }
    if (defIt->type == QLatin1String("IFCPROPERTYSET") && defIt->args.size() >= 5) {
        for (int pid : parseRefListIds(defIt->args.at(4))) {
            const auto pIt = ents.constFind(pid);
            if (pIt == ents.constEnd() || pIt->args.isEmpty()) continue;
            const QString pName = unquoteArg(pIt->args.at(0));
            if (pName.isEmpty()) continue;
            QString valStr;
            if (pIt->args.size() >= 3) {
                const QString rawVal = pIt->args.at(2).trimmed();
                if (rawVal != QLatin1String("$")) {
                    const int lp = rawVal.indexOf(QLatin1Char('('));
                    const int rp = rawVal.lastIndexOf(QLatin1Char(')'));
                    QString inner = (lp >= 0 && rp > lp) ? rawVal.mid(lp + 1, rp - lp - 1) : rawVal;
                    if (inner == QLatin1String(".T.")) inner = QStringLiteral("true");
                    else if (inner == QLatin1String(".F.")) inner = QStringLiteral("false");
                    valStr = unquoteArg(inner);
                }
            }
            if (!valStr.isEmpty()) {
                kv.insert(pName, valStr);
            }
        }
    } else if (defIt->type == QLatin1String("IFCELEMENTQUANTITY") && defIt->args.size() >= 6) {
        for (int qid : parseRefListIds(defIt->args.at(5))) {
            const auto qIt = ents.constFind(qid);
            if (qIt == ents.constEnd() || qIt->args.size() < 4) continue;
            const QString qLabel = unquoteArg(qIt->args.at(0));
            const QString qName = qLabel.toLower();
            double val = parseStepFloat(qIt->args.at(3));
            const bool isLength = qIt->type == QLatin1String("IFCQUANTITYLENGTH");
            if (isLength) {
                val *= quantityLengthScale(ents, parseRefId(qIt->args.at(2)), val, projectScale);
            }
            if (quantitySets && val >= 0.0) {
                (*quantitySets)[unquoteArg(defIt->args.at(2))].insert(qLabel, val);
            }
            if (val <= 0.0) continue;
            if (isLength) {
                // Толщина и периметр - не длина элемента.
                const bool isOtherSize = qName == QLatin1String("width") || qName == QLatin1String("perimeter") ||
                                         qName == QLatin1String("thickness");
                if (lenM && (qName.contains(QLatin1String("length")) || (*lenM <= 0.0 && !isOtherSize))) {
                    *lenM = val;
                }
            } else if (areaM2 && qIt->type == QLatin1String("IFCQUANTITYAREA")) {
                if (qName.contains(QLatin1String("netfloor")) || qName.contains(QLatin1String("netside"))
                    || qName.contains(QLatin1String("netarea")) || *areaM2 <= 0.0) {
                    *areaM2 = val;
                }
            } else if (volM3 && qIt->type == QLatin1String("IFCQUANTITYVOLUME")) {
                if (qName.contains(QLatin1String("netvolume")) || *volM3 <= 0.0) {
                    *volM3 = val;
                }
            } else if (weightKg && qIt->type == QLatin1String("IFCQUANTITYWEIGHT") && *weightKg <= 0.0) {
                *weightKg = val;
            }
        }
    }
    return kv;
}

const QSet<QString>& knownProductClasses()
{
    static const QSet<QString> k = {
        QStringLiteral("IFCWALL"), QStringLiteral("IFCWALLSTANDARDCASE"), QStringLiteral("IFCCURTAINWALL"),
        QStringLiteral("IFCSLAB"), QStringLiteral("IFCSLABSTANDARDCASE"), QStringLiteral("IFCROOF"),
        QStringLiteral("IFCCOLUMN"), QStringLiteral("IFCCOLUMNSTANDARDCASE"),
        QStringLiteral("IFCBEAM"), QStringLiteral("IFCBEAMSTANDARDCASE"),
        QStringLiteral("IFCFOOTING"), QStringLiteral("IFCPILE"), QStringLiteral("IFCMEMBER"),
        QStringLiteral("IFCPLATE"), QStringLiteral("IFCDOOR"), QStringLiteral("IFCDOORSTANDARDCASE"),
        QStringLiteral("IFCWINDOW"), QStringLiteral("IFCWINDOWSTANDARDCASE"),
        QStringLiteral("IFCSTAIR"), QStringLiteral("IFCSTAIRFLIGHT"), QStringLiteral("IFCRAMP"),
        QStringLiteral("IFCRAILING"), QStringLiteral("IFCCOVERING"), QStringLiteral("IFCFURNISHINGELEMENT"),
        QStringLiteral("IFCFURNITURE"), QStringLiteral("IFCBUILDINGELEMENTPROXY"),
        QStringLiteral("IFCDUCTSEGMENT"), QStringLiteral("IFCDUCTFITTING"),
        QStringLiteral("IFCPIPESEGMENT"), QStringLiteral("IFCPIPEFITTING"),
        QStringLiteral("IFCFLOWTERMINAL"), QStringLiteral("IFCFLOWSEGMENT"), QStringLiteral("IFCFLOWFITTING"),
        QStringLiteral("IFCFLOWCONTROLLER"), QStringLiteral("IFCFLOWMOVINGDEVICE"), QStringLiteral("IFCFLOWSTORAGEDEVICE"),
        QStringLiteral("IFCENERGYCONVERSIONDEVICE"), QStringLiteral("IFCFLOWTREATMENTDEVICE"),
        QStringLiteral("IFCDISTRIBUTIONFLOWELEMENT"), QStringLiteral("IFCDISTRIBUTIONCONTROLELEMENT"),
        QStringLiteral("IFCAIRTERMINAL"), QStringLiteral("IFCSANITARYTERMINAL"), QStringLiteral("IFCSPACEHEATER"),
        QStringLiteral("IFCCABLECARRIERSEGMENT"), QStringLiteral("IFCCABLESEGMENT"),
        QStringLiteral("IFCDISTRIBUTIONELEMENT"), QStringLiteral("IFCSPACE")
    };
    return k;
}

bool isKnownNonProductIfcClass(const QString& cls)
{
    return cls.startsWith(QLatin1String("IFCREL"))
        || cls.startsWith(QLatin1String("IFCPROPERTY"))
        || cls.startsWith(QLatin1String("IFCQUANTITY"))
        || cls.startsWith(QLatin1String("IFCTYPE"))
        || cls.endsWith(QLatin1String("TYPE"))
        || cls == QLatin1String("IFCPROJECT")
        || cls == QLatin1String("IFCSITE")
        || cls == QLatin1String("IFCBUILDING")
        || cls == QLatin1String("IFCBUILDINGSTOREY")
        || cls == QLatin1String("IFCOPENINGELEMENT")
        || cls == QLatin1String("IFCLOCALPLACEMENT")
        || cls == QLatin1String("IFCAXIS2PLACEMENT3D")
        || cls == QLatin1String("IFCAXIS2PLACEMENT2D")
        || cls == QLatin1String("IFCCARTESIANPOINT")
        || cls == QLatin1String("IFCDIRECTION")
        || cls == QLatin1String("IFCSIUNIT")
        || cls == QLatin1String("IFCCONVERSIONBASEDUNIT")
        || cls == QLatin1String("IFCMEASUREWITHUNIT")
        || cls == QLatin1String("IFCUNITASSIGNMENT")
        || cls == QLatin1String("IFCGEOMETRICREPRESENTATIONCONTEXT")
        || cls == QLatin1String("IFCGEOMETRICREPRESENTATIONSUBCONTEXT")
        || cls == QLatin1String("IFCOWNERHISTORY")
        || cls == QLatin1String("IFCPERSON")
        || cls == QLatin1String("IFCORGANIZATION")
        || cls == QLatin1String("IFCPERSONANDORGANIZATION")
        || cls == QLatin1String("IFCAPPLICATION")
        || cls == QLatin1String("IFCELEMENTQUANTITY")
        || cls == QLatin1String("IFCGROUP")
        || cls == QLatin1String("IFCSYSTEM")
        || cls == QLatin1String("IFCDISTRIBUTIONSYSTEM")
        || cls == QLatin1String("IFCDISTRIBUTIONCIRCUIT")
        || cls == QLatin1String("IFCBUILDINGSYSTEM")
        || cls == QLatin1String("IFCCLASSIFICATION")
        || cls == QLatin1String("IFCCLASSIFICATIONREFERENCE");
}

} // namespace

// ─── AiMat4d ────────────────────────────────────────────────────────────────

AiMat4d AiMat4d::identity()
{
    return AiMat4d{};
}

AiMat4d AiMat4d::translation(double tx, double ty, double tz)
{
    AiMat4d r = identity();
    r.m[0][3] = tx;
    r.m[1][3] = ty;
    r.m[2][3] = tz;
    return r;
}

AiMat4d AiMat4d::rotationZ(double degrees)
{
    const double rad = qDegreesToRadians(degrees);
    const double c = std::cos(rad);
    const double s = std::sin(rad);
    AiMat4d r = identity();
    r.m[0][0] = c;
    r.m[0][1] = -s;
    r.m[1][0] = s;
    r.m[1][1] = c;
    return r;
}

AiMat4d AiMat4d::reflectionX()
{
    AiMat4d r = identity();
    r.m[0][0] = -1.0;
    return r;
}

AiMat4d AiMat4d::fromAxis2Placement3D(const AiVec3d& origin,
                                      const AiVec3d& axisZ,
                                      const AiVec3d& refDirX,
                                      bool hasAxisZ,
                                      bool hasRefDirX)
{
    const AiVec3d z = vecNormalize(hasAxisZ ? axisZ : AiVec3d{0.0, 0.0, 1.0}, {0.0, 0.0, 1.0});
    AiVec3d ref = hasRefDirX ? refDirX : AiVec3d{1.0, 0.0, 0.0};
    // If refDir is nearly collinear with Z, pick orthogonal axis cleanly
    if (std::abs(vecDot(vecNormalize(ref, {1.0, 0.0, 0.0}), z)) > 0.9999) {
        ref = (std::abs(z.x) < 0.9) ? AiVec3d{1.0, 0.0, 0.0} : AiVec3d{0.0, 1.0, 0.0};
    }
    const double proj = vecDot(ref, z);
    const AiVec3d xRaw{ref.x - proj * z.x, ref.y - proj * z.y, ref.z - proj * z.z};
    const AiVec3d x = vecNormalize(xRaw, {1.0, 0.0, 0.0});
    const AiVec3d y = vecNormalize(vecCross(z, x), {0.0, 1.0, 0.0});

    AiMat4d r = identity();
    r.m[0][0] = x.x; r.m[0][1] = y.x; r.m[0][2] = z.x; r.m[0][3] = origin.x;
    r.m[1][0] = x.y; r.m[1][1] = y.y; r.m[1][2] = z.y; r.m[1][3] = origin.y;
    r.m[2][0] = x.z; r.m[2][1] = y.z; r.m[2][2] = z.z; r.m[2][3] = origin.z;
    return r;
}

AiMat4d AiMat4d::fromCartesianTransformOp3D(const AiVec3d& axis1,
                                           const AiVec3d& axis2,
                                           const AiVec3d& axis3,
                                           const AiVec3d& origin,
                                           double scale,
                                           bool hasAxis1,
                                           bool hasAxis2,
                                           bool hasAxis3)
{
    const AiVec3d x = vecNormalize(hasAxis1 ? axis1 : AiVec3d{1.0, 0.0, 0.0}, {1.0, 0.0, 0.0});
    const AiVec3d a2Raw = hasAxis2 ? axis2 : AiVec3d{0.0, 1.0, 0.0};
    const double p12 = vecDot(a2Raw, x);
    const AiVec3d y = vecNormalize({a2Raw.x - p12 * x.x, a2Raw.y - p12 * x.y, a2Raw.z - p12 * x.z}, {0.0, 1.0, 0.0});
    AiVec3d z = hasAxis3 ? vecNormalize(axis3, vecCross(x, y)) : vecCross(x, y);
    if (vecNorm(z) <= 1e-12) {
        z = {0.0, 0.0, 1.0};
    }

    AiMat4d r = identity();
    r.m[0][0] = scale * x.x; r.m[0][1] = scale * y.x; r.m[0][2] = scale * z.x; r.m[0][3] = origin.x;
    r.m[1][0] = scale * x.y; r.m[1][1] = scale * y.y; r.m[1][2] = scale * z.y; r.m[1][3] = origin.y;
    r.m[2][0] = scale * x.z; r.m[2][1] = scale * y.z; r.m[2][2] = scale * z.z; r.m[2][3] = origin.z;
    return r;
}

AiMat4d AiMat4d::multiply(const AiMat4d& a, const AiMat4d& b)
{
    AiMat4d out;
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            double sum = 0.0;
            for (int k = 0; k < 4; ++k) {
                sum += a.m[r][k] * b.m[k][c];
            }
            out.m[r][c] = sum;
        }
    }
    return out;
}

AiVec3d AiMat4d::transformPoint(const AiVec3d& p) const
{
    return {
        m[0][0] * p.x + m[0][1] * p.y + m[0][2] * p.z + m[0][3],
        m[1][0] * p.x + m[1][1] * p.y + m[1][2] * p.z + m[1][3],
        m[2][0] * p.x + m[2][1] * p.y + m[2][2] * p.z + m[2][3]
    };
}

AiVec3d AiMat4d::origin() const
{
    return {m[0][3], m[1][3], m[2][3]};
}

// ─── JSON helpers ───────────────────────────────────────────────────────────

QJsonObject AiStepSchemaInfo::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("raw_schema"), rawSchema);
    o.insert(QStringLiteral("is_supported_ifc"), isSupportedIfc);
    o.insert(QStringLiteral("error_code"), errorCode);
    o.insert(QStringLiteral("diagnostic_message"), diagnosticMessage);
    return o;
}

QJsonObject AiIfcParityReport::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("schema_match"), schemaMatch);
    o.insert(QStringLiteral("storey_count_match"), storeyCountMatch);
    o.insert(QStringLiteral("element_count_match"), elementCountMatch);
    o.insert(QStringLiteral("space_count_match"), spaceCountMatch);
    o.insert(QStringLiteral("schema_cpp"), schemaCpp);
    o.insert(QStringLiteral("schema_cs"), schemaCs);
    o.insert(QStringLiteral("storey_count_cpp"), storeyCountCpp);
    o.insert(QStringLiteral("storey_count_cs"), storeyCountCs);
    o.insert(QStringLiteral("element_count_cpp"), elementCountCpp);
    o.insert(QStringLiteral("element_count_cs"), elementCountCs);
    o.insert(QStringLiteral("space_count_cpp"), spaceCountCpp);
    o.insert(QStringLiteral("space_count_cs"), spaceCountCs);
    o.insert(QStringLiteral("discrepancies"), QJsonArray::fromStringList(discrepancies));
    o.insert(QStringLiteral("error_message"), errorMessage);
    return o;
}

QJsonObject AiIfcElementAddress::toJson() const
{
    return QJsonObject{
        {QStringLiteral("file_id"), fileId},
        {QStringLiteral("revision_id"), revisionId},
        {QStringLiteral("step_id"), stepId},
        {QStringLiteral("global_id"), globalId}
    };
}

QMap<QString, QString> AiIfcIndexedElement::effectiveProperties() const
{
    QMap<QString, QString> merged = typeProperties;
    for (auto it = instanceProperties.constBegin(); it != instanceProperties.constEnd(); ++it) {
        merged.insert(it.key(), it.value());
    }
    return merged;
}

QJsonObject AiIfcLoadDiagnostics::toJson() const
{
    QJsonArray missingArr, cyclesArr;
    for (int id : missingReferenceIds) missingArr.append(id);
    for (int id : placementCycleIds) cyclesArr.append(id);
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("cancelled"), cancelled},
        {QStringLiteral("partial_parse"), partialParse},
        {QStringLiteral("entity_limit_hit"), entityLimitHit},
        {QStringLiteral("elapsed_ms"), elapsedMs},
        {QStringLiteral("estimated_memory_bytes"), estimatedMemoryBytes},
        {QStringLiteral("entity_count"), entityCount},
        {QStringLiteral("missing_reference_ids"), missingArr},
        {QStringLiteral("duplicate_global_ids"), QJsonArray::fromStringList(duplicateGlobalIds)},
        {QStringLiteral("placement_cycle_ids"), cyclesArr},
        {QStringLiteral("unknown_classes"), QJsonArray::fromStringList(unknownClasses)},
        {QStringLiteral("warnings"), QJsonArray::fromStringList(warnings)},
        {QStringLiteral("error_code"), errorCode},
        {QStringLiteral("error_message"), errorMessage}
    };
}

// ─── Synthetic Corpus ───────────────────────────────────────────────────────

bool AiIfcSyntheticCorpus::writeSyntheticIfc2x3(const QString& filePath, QString* errOut)
{
    const QByteArray ifc =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('ViewDefinition [CoordinationView]'),'2;1');\n"
        "FILE_NAME('synth_2x3.ifc','2026-01-10T10:00:00',('Eng'),('Org'),'AiCore','Synth','');\n"
        "FILE_SCHEMA(('IFC2X3'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "#1=IFCPROJECT('0000000000000000000101',#2,'SynthProject2x3',$,$,$,$,(#10),#11);\n"
        "#2=IFCOWNERHISTORY(#3,#6,$,.ADDED.,$,$,$,1700000000);\n"
        "#3=IFCPERSONANDORGANIZATION(#4,#5,$);\n"
        "#4=IFCPERSON($,'Eng','Ivan',$,$,$,$,$);\n"
        "#5=IFCORGANIZATION($,'AiCore',$,$,$);\n"
        "#6=IFCAPPLICATION(#5,'1.0','AiCore','AiCore');\n"
        "#10=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-5,#12,$);\n"
        "#11=IFCUNITASSIGNMENT((#13));\n"
        "#12=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
        "#13=IFCSIUNIT(*,.LENGTHUNIT.,.MILLI.,.METRE.);\n"
        "#14=IFCCARTESIANPOINT((0.,0.,0.));\n"
        "#15=IFCCARTESIANPOINT((0.,0.,3000.));\n"
        "#16=IFCCARTESIANPOINT((1000.,2000.,0.));\n"
        "#17=IFCDIRECTION((0.,0.,1.));\n"
        "#18=IFCDIRECTION((0.,1.,0.));\n"
        "#20=IFCSITE('0000000000000000000102',#2,'Site',$,$,#21,$,$,.ELEMENT.,$,$,$,$,$);\n"
        "#21=IFCLOCALPLACEMENT($,#12);\n"
        "#22=IFCBUILDING('0000000000000000000103',#2,'MainBuilding',$,$,#23,$,$,.ELEMENT.,$,$,$);\n"
        "#23=IFCLOCALPLACEMENT(#21,#12);\n"
        "#24=IFCBUILDINGSTOREY('0000000000000000000104',#2,'Floor 1',$,$,#25,$,$,.ELEMENT.,0.);\n"
        "#25=IFCLOCALPLACEMENT(#23,#12);\n"
        "#26=IFCBUILDINGSTOREY('0000000000000000000105',#2,'Floor 2',$,$,#27,$,$,.ELEMENT.,3000.);\n"
        "#27=IFCLOCALPLACEMENT(#23,#28);\n"
        "#28=IFCAXIS2PLACEMENT3D(#15,#17,$);\n"
        "#29=IFCRELAGGREGATES('0000000000000000000106',#2,$,$,#1,(#20));\n"
        "#30=IFCRELAGGREGATES('0000000000000000000107',#2,$,$,#20,(#22));\n"
        "#31=IFCRELAGGREGATES('0000000000000000000108',#2,$,$,#22,(#24,#26));\n"
        "#40=IFCSPACE('0000000000000000000109',#2,'101',$,$,#25,$,'Office 101',.ELEMENT.,.INTERNAL.,$);\n"
        "#41=IFCRELAGGREGATES('0000000000000000000110',#2,$,$,#24,(#40));\n"
        "#50=IFCWALLTYPE('0000000000000000000111',#2,'Brick250',$,$,(#62),$,'WT-250',$,.STANDARD.);\n"
        "#51=IFCLOCALPLACEMENT(#25,#52);\n"
        "#52=IFCAXIS2PLACEMENT3D(#16,#17,#18);\n"
        "#53=IFCWALLSTANDARDCASE('0000000000000000000112',#2,'Wall-1',$,'Brick250',#51,$,'W-01');\n"
        "#54=IFCCOLUMN('0000000000000000000113',#2,'Col-1',$,'RC-400',#51,$,'C-01');\n"
        "#55=IFCOPENINGELEMENT('0000000000000000000114',#2,'Open-1',$,$,#51,$,'O-01');\n"
        "#56=IFCDOOR('0000000000000000000115',#2,'Door-1',$,'D-900',#51,$,'D-01',2100.,900.);\n"
        "#57=IFCRELVOIDSELEMENT('0000000000000000000116',#2,$,$,#53,#55);\n"
        "#58=IFCRELFILLSELEMENT('0000000000000000000117',#2,$,$,#55,#56);\n"
        "#59=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000118',#2,$,$,(#53,#54,#56),#24);\n"
        "#60=IFCPROPERTYSET('0000000000000000000119',#2,'Pset_WallCommon',$,(#61));\n"
        "#61=IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('EI 60'),$);\n"
        "#62=IFCPROPERTYSET('0000000000000000000120',#2,'Pset_WallType',$,(#63));\n"
        "#63=IFCPROPERTYSINGLEVALUE('IsExternal',$,IFCBOOLEAN(.T.),$);\n"
        "#64=IFCRELDEFINESBYPROPERTIES('0000000000000000000121',#2,$,$,(#53),#60);\n"
        "#65=IFCRELDEFINESBYTYPE('0000000000000000000122',#2,$,$,(#53),#50);\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";
    return writeUtf8File(filePath, ifc, errOut);
}

bool AiIfcSyntheticCorpus::writeSyntheticIfc4(const QString& filePath, QString* errOut)
{
    const QByteArray ifc =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('ViewDefinition [ReferenceView_V1.2]'),'2;1');\n"
        "FILE_NAME('synth_4.ifc','2026-01-10T10:00:00',('Eng'),('Org'),'AiCore','Synth','');\n"
        "FILE_SCHEMA(('IFC4'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "#1=IFCPROJECT('0000000000000000000201',$,'SynthProject4',$,$,$,$,(#10),#11);\n"
        "#10=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-5,#12,$);\n"
        "#11=IFCUNITASSIGNMENT((#13));\n"
        "#12=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
        "#13=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
        "#14=IFCCARTESIANPOINT((0.,0.,0.));\n"
        "#15=IFCCARTESIANPOINT((0.,0.,3.5));\n"
        "#16=IFCCARTESIANPOINT((4.0,5.0,0.));\n"
        "#17=IFCDIRECTION((0.,0.,1.));\n"
        "#18=IFCDIRECTION((0.,1.,0.));\n"
        "#20=IFCSITE('0000000000000000000202',$,'Site',$,$,#21,$,$,.ELEMENT.,$,$,$,$,$);\n"
        "#21=IFCLOCALPLACEMENT($,#12);\n"
        "#22=IFCBUILDING('0000000000000000000203',$,'BuildingA',$,$,#23,$,$,.ELEMENT.,$,$,$);\n"
        "#23=IFCLOCALPLACEMENT(#21,#12);\n"
        "#24=IFCBUILDINGSTOREY('0000000000000000000204',$,'Level 0',$,$,#25,$,$,.ELEMENT.,0.);\n"
        "#25=IFCLOCALPLACEMENT(#23,#12);\n"
        "#26=IFCBUILDINGSTOREY('0000000000000000000205',$,'Level 1',$,$,#27,$,$,.ELEMENT.,3.5);\n"
        "#27=IFCLOCALPLACEMENT(#23,#28);\n"
        "#28=IFCAXIS2PLACEMENT3D(#15,#17,$);\n"
        "#29=IFCRELAGGREGATES('0000000000000000000206',$,$,$,#1,(#20));\n"
        "#30=IFCRELAGGREGATES('0000000000000000000207',$,$,$,#20,(#22));\n"
        "#31=IFCRELAGGREGATES('0000000000000000000208',$,$,$,#22,(#24,#26));\n"
        "#40=IFCSPACE('0000000000000000000209',$,'201',$,$,#25,$,'Lobby',.ELEMENT.,.INTERNAL.,$);\n"
        "#41=IFCRELAGGREGATES('0000000000000000000210',$,$,$,#24,(#40));\n"
        "#50=IFCWALLTYPE('0000000000000000000211',$,'Concrete200',$,$,(#62),$,'WT-200',$,.STANDARD.);\n"
        "#51=IFCLOCALPLACEMENT(#25,#52);\n"
        "#52=IFCAXIS2PLACEMENT3D(#16,#17,#18);\n"
        "#53=IFCWALL('0000000000000000000212',$,'Wall-4A',$,'Concrete200',#51,$,'W-401',.STANDARD.);\n"
        "#54=IFCSLAB('0000000000000000000213',$,'Slab-4A',$,'FloorSlab',#25,$,'S-401',.FLOOR.);\n"
        "#55=IFCOPENINGELEMENT('0000000000000000000214',$,'Void-4A',$,$,#51,$,'V-01',.OPENING.);\n"
        "#56=IFCWINDOW('0000000000000000000215',$,'Win-4A',$,'W-1200',#51,$,'Win-01',1500.,1200.,.WINDOW.,.SINGLE_PANEL.,$);\n"
        "#57=IFCRELVOIDSELEMENT('0000000000000000000216',$,$,$,#53,#55);\n"
        "#58=IFCRELFILLSELEMENT('0000000000000000000217',$,$,$,#55,#56);\n"
        "#59=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000218',$,$,$,(#53,#54,#56),#24);\n"
        "#60=IFCPROPERTYSET('0000000000000000000219',$,'Pset_WallCommon',$,(#61));\n"
        "#61=IFCPROPERTYSINGLEVALUE('FireRating',$,IFCLABEL('EI 90'),$);\n"
        "#62=IFCPROPERTYSET('0000000000000000000220',$,'Pset_WallType',$,(#63));\n"
        "#63=IFCPROPERTYSINGLEVALUE('LoadBearing',$,IFCBOOLEAN(.T.),$);\n"
        "#64=IFCRELDEFINESBYPROPERTIES('0000000000000000000221',$,$,$,(#53),#60);\n"
        "#65=IFCRELDEFINESBYTYPE('0000000000000000000222',$,$,$,(#53),#50);\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";
    return writeUtf8File(filePath, ifc, errOut);
}

bool AiIfcSyntheticCorpus::writeDefectIfc(const QString& filePath, QString* errOut)
{
    const QByteArray ifc =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('Defect Fixture'),'2;1');\n"
        "FILE_NAME('defect.ifc','2026-01-10T10:00:00',('Eng'),('Org'),'AiCore','Synth','');\n"
        "FILE_SCHEMA(('IFC4'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "#1=IFCPROJECT('0000000000000000000301',$,'DefectProj',$,$,$,$,(#10),#11);\n"
        "#10=IFCGEOMETRICREPRESENTATIONCONTEXT($,'Model',3,1.E-5,#12,$);\n"
        "#11=IFCUNITASSIGNMENT((#13));\n"
        "#12=IFCAXIS2PLACEMENT3D(#14,$,$);\n"
        "#13=IFCSIUNIT(*,.LENGTHUNIT.,$,.METRE.);\n"
        "#14=IFCCARTESIANPOINT((0.,0.,0.));\n"
        "#24=IFCBUILDINGSTOREY('0000000000000000000302',$,'L1',$,$,#99999,$,$,.ELEMENT.,0.);\n"
        "#50=IFCWALL('DUPLICATE_GUID_0000001',$,'Wall-Dup1',$,$,#12,$,'D1',.STANDARD.);\n"
        "#51=IFCCOLUMN('DUPLICATE_GUID_0000001',$,'Col-Dup2',$,$,#12,$,'D2',.COLUMN.);\n"
        "#52=IFCCUSTOMFUTUREELEMENT('0000000000000000000303',$,'Future-1',$,$,#99999,$,'F1');\n"
        "#59=IFCRELCONTAINEDINSPATIALSTRUCTURE('0000000000000000000304',$,$,$,(#50,#51,#52,#99999),#24);\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";
    return writeUtf8File(filePath, ifc, errOut);
}

bool AiIfcSyntheticCorpus::writeMechanicalStepAp214(const QString& filePath, QString* errOut)
{
    const QByteArray stp =
        "ISO-10303-21;\n"
        "HEADER;\n"
        "FILE_DESCRIPTION(('STEP AP214 Mechanical Assembly'),'2;1');\n"
        "FILE_NAME('bracket.stp','2026-01-10T10:00:00',('ME'),('MCAD'),'AiCore','Part','');\n"
        "FILE_SCHEMA(('AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }'));\n"
        "ENDSEC;\n"
        "DATA;\n"
        "#1=CARTESIAN_POINT('',(0.,0.,0.));\n"
        "ENDSEC;\n"
        "END-ISO-10303-21;\n";
    return writeUtf8File(filePath, stp, errOut);
}

// ─── Inspect Schema & Parity ────────────────────────────────────────────────

AiStepSchemaInfo AiIfcModelIndex::inspectStepSchema(const QString& filePath)
{
    AiStepSchemaInfo info;
    QFile f(filePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) {
        info.kind = AiStepSchemaKind::UnknownSchema;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("file_not_found");
        info.diagnosticMessage = QStringLiteral("Cannot open STEP/IFC file '%1'").arg(filePath);
        return info;
    }

    const QString head = QString::fromUtf8(f.read(32768));
    static const QRegularExpression re(
        QStringLiteral("FILE_SCHEMA\\s*\\(\\s*\\(\\s*'([^']+)'"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(head);
    if (!m.hasMatch()) {
        info.kind = AiStepSchemaKind::UnknownSchema;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("missing_step_schema");
        info.diagnosticMessage = QStringLiteral("FILE_SCHEMA header missing in '%1'").arg(filePath);
        return info;
    }

    info.rawSchema = m.captured(1).trimmed();
    const QString up = info.rawSchema.toUpper();

    if (up.contains(QLatin1String("AUTOMOTIVE_DESIGN"))
        || up.contains(QLatin1String("CONFIG_CONTROL_DESIGN"))
        || up.startsWith(QLatin1String("AP242"))
        || up.startsWith(QLatin1String("AP214"))
        || up.startsWith(QLatin1String("AP203"))) {
        info.kind = AiStepSchemaKind::MechanicalStepUnsupported;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("mechanical_step_not_supported");
        info.diagnosticMessage = QStringLiteral(
            "Schema '%1' is a mechanical CAD STEP schema, not supported OpenBIM IFC").arg(info.rawSchema);
        return info;
    }

    if (up.startsWith(QLatin1String("IFC2X3"))) {
        info.kind = AiStepSchemaKind::Ifc2x3;
        info.isSupportedIfc = true;
    } else if (up.startsWith(QLatin1String("IFC4X3"))) {
        info.kind = AiStepSchemaKind::Ifc4x3;
        info.isSupportedIfc = true;
    } else if (up.startsWith(QLatin1String("IFC4"))) {
        info.kind = AiStepSchemaKind::Ifc4;
        info.isSupportedIfc = true;
    } else {
        info.kind = AiStepSchemaKind::UnknownSchema;
        info.isSupportedIfc = false;
        info.errorCode = QStringLiteral("unsupported_step_schema");
        info.diagnosticMessage = QStringLiteral("Unrecognized STEP/IFC schema '%1'").arg(info.rawSchema);
    }
    return info;
}

AiIfcParityReport AiIfcModelIndex::compareCppAndCSharpInspect(const QString& ifcPath)
{
    AiIfcParityReport rep;
    const QJsonObject cppRes = AiBimEngine::auditIfcModel(QJsonObject{{QStringLiteral("file_path"), ifcPath}});
    if (!cppRes.value(QStringLiteral("ok")).toBool()) {
        rep.errorMessage = QStringLiteral("C++ auditIfcModel failed: %1")
                               .arg(cppRes.value(QStringLiteral("error")).toString());
        return rep;
    }

    const QJsonObject csBatch = AiDwgEngine::runDwgBatch(QJsonArray{
        QJsonObject{{QStringLiteral("op"), QStringLiteral("inspect_ifc")}, {QStringLiteral("file_path"), ifcPath}}
    });
    if (!csBatch.value(QStringLiteral("ok")).toBool()) {
        rep.errorMessage = QStringLiteral("C# inspect_ifc batch failed: %1")
                               .arg(csBatch.value(QStringLiteral("error")).toString());
        return rep;
    }
    const QJsonArray results = csBatch.value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("results")).toArray();
    if (results.isEmpty() || !results.first().toObject().value(QStringLiteral("ok")).toBool()) {
        rep.errorMessage = QStringLiteral("C# inspect_ifc failed: %1")
                               .arg(results.isEmpty() ? QStringLiteral("empty")
                                                      : results.first().toObject().value(QStringLiteral("error")).toString());
        return rep;
    }

    const QJsonObject cppObj = cppRes.value(QStringLiteral("result")).toObject();
    const QJsonObject csObj = results.first().toObject().value(QStringLiteral("result")).toObject();

    rep.schemaCpp = cppObj.value(QStringLiteral("schema")).toString().trimmed();
    rep.schemaCs = csObj.value(QStringLiteral("ifc_schema")).toString().trimmed();
    rep.storeyCountCpp = cppObj.value(QStringLiteral("storeys_count")).toInt();
    rep.storeyCountCs = csObj.value(QStringLiteral("storeys_count")).toInt();
    rep.elementCountCpp = cppObj.value(QStringLiteral("elements_count")).toInt();
    rep.elementCountCs = csObj.value(QStringLiteral("total_building_elements")).toInt();
    rep.spaceCountCpp = cppObj.value(QStringLiteral("spaces_count")).toInt();
    rep.spaceCountCs = csObj.value(QStringLiteral("spaces_count")).toInt();

    rep.schemaMatch = (rep.schemaCpp.compare(rep.schemaCs, Qt::CaseInsensitive) == 0);
    rep.storeyCountMatch = (rep.storeyCountCpp == rep.storeyCountCs);
    rep.elementCountMatch = (rep.elementCountCpp == rep.elementCountCs);
    rep.spaceCountMatch = (rep.spaceCountCpp == rep.spaceCountCs);

    if (!rep.schemaMatch) rep.discrepancies.append(QStringLiteral("schema mismatch"));
    if (!rep.storeyCountMatch) rep.discrepancies.append(QStringLiteral("storeys_count mismatch"));
    if (!rep.elementCountMatch) rep.discrepancies.append(QStringLiteral("elements_count mismatch"));
    if (!rep.spaceCountMatch) rep.discrepancies.append(QStringLiteral("spaces_count mismatch"));

    rep.ok = rep.schemaMatch && rep.storeyCountMatch && rep.elementCountMatch && rep.spaceCountMatch;
    return rep;
}

// ─── Unified Index Loader (ENG02) ───────────────────────────────────────────

AiIfcModelIndex AiIfcModelIndex::loadFromFile(const QString& filePath, const AiIfcLoadOptions& options)
{
    AiIfcModelIndex idx;
    QElapsedTimer timer;
    timer.start();

    const QFileInfo fi(filePath);
    idx.m_fileId = options.fileId.trimmed().isEmpty() ? fi.fileName() : options.fileId.trimmed();
    idx.m_revisionId = options.revisionId.trimmed().isEmpty() ? QStringLiteral("rev-1") : options.revisionId.trimmed();

    if (!fi.exists() || !fi.isFile()) {
        idx.m_diagnostics.errorCode = QStringLiteral("file_not_found");
        idx.m_diagnostics.errorMessage = QStringLiteral("IFC file not found: '%1'").arg(filePath);
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }
    if (options.maxFileBytes > 0 && fi.size() > options.maxFileBytes) {
        idx.m_diagnostics.errorCode = QStringLiteral("file_too_large");
        idx.m_diagnostics.errorMessage = QStringLiteral("File exceeds maxFileBytes (%1 > %2)")
                                             .arg(fi.size())
                                             .arg(options.maxFileBytes);
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }

    const AiStepSchemaInfo schemaInfo = inspectStepSchema(filePath);
    idx.m_schema = schemaInfo.rawSchema;
    if (!schemaInfo.isSupportedIfc) {
        idx.m_diagnostics.errorCode = schemaInfo.errorCode;
        idx.m_diagnostics.errorMessage = schemaInfo.diagnosticMessage;
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        idx.m_diagnostics.errorCode = QStringLiteral("file_read_error");
        idx.m_diagnostics.errorMessage = f.errorString();
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }

    const QString content = QString::fromUtf8(f.readAll());
    f.close();

    const int dataPos = content.indexOf(QLatin1String("DATA;"), 0, Qt::CaseInsensitive);
    if (dataPos < 0) {
        idx.m_diagnostics.errorCode = QStringLiteral("missing_data_section");
        idx.m_diagnostics.errorMessage = QStringLiteral("Missing STEP DATA; section");
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }

    auto isCancelled = [&]() -> bool {
        return AiToolCancellation::isCancelled() || (options.shouldCancel && options.shouldCancel());
    };

    QHash<int, RawStepEntity> ents;
    int pos = dataPos + 5;
    const int n = content.size();
    qint64 estBytes = sizeof(AiIfcModelIndex);
    int parsedCount = 0;

    while (pos < n) {
        if ((parsedCount & 255) == 0 && isCancelled()) {
            idx.m_diagnostics.cancelled = true;
            idx.m_diagnostics.errorCode = QStringLiteral("cancelled");
            idx.m_diagnostics.errorMessage = QStringLiteral("IFC parsing cancelled");
            idx.m_diagnostics.elapsedMs = timer.elapsed();
            return idx;
        }

        while (pos < n && content.at(pos).isSpace()) ++pos;
        if (pos >= n) break;

        if (pos + 1 < n && content.at(pos) == QLatin1Char('/') && content.at(pos + 1) == QLatin1Char('*')) {
            const int endC = content.indexOf(QLatin1String("*/"), pos + 2);
            pos = (endC >= 0) ? endC + 2 : n;
            continue;
        }

        if (content.at(pos) != QLatin1Char('#')) {
            if (content.mid(pos, 6).compare(QLatin1String("ENDSEC"), Qt::CaseInsensitive) == 0) {
                break;
            }
            ++pos;
            continue;
        }

        if (options.maxEntities > 0 && parsedCount >= options.maxEntities) {
            idx.m_diagnostics.partialParse = true;
            idx.m_diagnostics.entityLimitHit = true;
            idx.m_diagnostics.warnings.append(
                QStringLiteral("Stopped parsing at maxEntities=%1").arg(options.maxEntities));
            break;
        }

        const int idStart = ++pos;
        while (pos < n && content.at(pos).isDigit()) ++pos;
        bool okId = false;
        const int stepId = content.mid(idStart, pos - idStart).toInt(&okId);
        if (!okId || stepId <= 0) continue;

        while (pos < n && (content.at(pos).isSpace() || content.at(pos) == QLatin1Char('='))) ++pos;
        const int tStart = pos;
        while (pos < n && (content.at(pos).isLetterOrNumber() || content.at(pos) == QLatin1Char('_'))) ++pos;
        const QString typeName = content.mid(tStart, pos - tStart).toUpper();

        // Capture full statement until top-level ';' (respecting single quotes)
        while (pos < n && content.at(pos) != QLatin1Char('(') && content.at(pos) != QLatin1Char(';')) ++pos;
        if (pos >= n || content.at(pos) != QLatin1Char('(')) {
            if (pos < n && content.at(pos) == QLatin1Char(';')) ++pos;
            continue;
        }
        const int bodyStart = ++pos;
        int depth = 1;
        bool inStr = false;
        int bodyEnd = bodyStart;
        while (pos < n && depth > 0) {
            const QChar ch = content.at(pos);
            if (inStr) {
                if (ch == QLatin1Char('\'')) {
                    if (pos + 1 < n && content.at(pos + 1) == QLatin1Char('\'')) ++pos;
                    else inStr = false;
                }
            } else {
                if (ch == QLatin1Char('\'')) inStr = true;
                else if (ch == QLatin1Char('(')) ++depth;
                else if (ch == QLatin1Char(')')) {
                    if (--depth == 0) {
                        bodyEnd = pos;
                        ++pos;
                        break;
                    }
                }
            }
            ++pos;
        }
        while (pos < n && content.at(pos) != QLatin1Char(';')) ++pos;
        if (pos < n && content.at(pos) == QLatin1Char(';')) ++pos;

        const QString body = content.mid(bodyStart, bodyEnd - bodyStart);
        RawStepEntity ent;
        ent.id = stepId;
        ent.type = typeName;
        ent.args = splitTopLevelStepArgs(body);
        estBytes += static_cast<qint64>(sizeof(RawStepEntity) + typeName.size() * 2 + body.size() * 2);
        ents.insert(stepId, std::move(ent));
        ++parsedCount;
    }

    if (isCancelled()) {
        idx.m_diagnostics.cancelled = true;
        idx.m_diagnostics.errorCode = QStringLiteral("cancelled");
        idx.m_diagnostics.errorMessage = QStringLiteral("IFC parsing cancelled");
        idx.m_diagnostics.elapsedMs = timer.elapsed();
        return idx;
    }

    // 1. Units (reuse INT01 AiUnitCatalog::resolveIfcUnit!)
    idx.m_lengthToMeters = 1.0;
    idx.m_lengthUnitLabel = QStringLiteral("m");
    for (const RawStepEntity& ent : ents) {
        if (ent.type == QLatin1String("IFCSIUNIT") && ent.args.size() >= 4) {
            const QString uType = ent.args.at(1).trimmed().toUpper();
            const QString prefixRaw = ent.args.at(2).trimmed();
            const QString uNameRaw = ent.args.at(3).trimmed();
            if (uType.contains(QLatin1String("LENGTHUNIT"))) {
                const QString prefixClean = QString(prefixRaw).remove(QLatin1Char('.')).replace(QLatin1Char('$'), QLatin1Char(' ')).trimmed();
                const QString uClean = QString(uNameRaw).remove(QLatin1Char('.')).trimmed();
                const AiUnitResolution ur = AiUnitCatalog::resolveIfcUnit(uClean, prefixClean, AiUnitProfile::MetricIso);
                if (ur.ok && ur.dimension == AiUnitDimension::Length) {
                    idx.m_lengthToMeters = ur.toBaseScale;
                    idx.m_lengthUnitLabel = ur.canonicalId;
                    break;
                }
            }
        }
    }

    // 2. Relationships & missing references check
    QSet<int> missingRefSet;
    auto checkRef = [&](int refId) {
        if (refId > 0 && !ents.contains(refId)) {
            missingRefSet.insert(refId);
        }
    };

    QHash<int, QString> storeyNames;
    for (const RawStepEntity& ent : ents) {
        if (ent.type == QLatin1String("IFCBUILDINGSTOREY")) {
            QString sName = (ent.args.size() > 2) ? unquoteArg(ent.args.at(2)) : QString();
            if (sName.isEmpty()) sName = QStringLiteral("Storey #%1").arg(ent.id);
            const double elevRaw = (ent.args.size() > 9) ? parseStepFloat(ent.args.at(9), 0.0) : 0.0;
            const double elevM = elevRaw * idx.m_lengthToMeters;
            idx.m_storeys.append(qMakePair(sName, elevM));
            storeyNames.insert(ent.id, sName);
        }
    }
    std::sort(idx.m_storeys.begin(), idx.m_storeys.end(), [](const auto& a, const auto& b) {
        return a.second < b.second;
    });

    QHash<int, QString> elemStorey;
    QHash<int, QList<int>> elemPsets;
    QHash<int, QString> elemTypeName;
    QHash<int, QList<int>> elemTypePsets;
    QHash<int, QList<int>> elemVoids;
    QHash<int, QList<int>> elemFills;
    QHash<int, QList<int>> groupMembers;

    for (const RawStepEntity& ent : ents) {
        if (ent.type == QLatin1String("IFCRELAGGREGATES") && ent.args.size() >= 6) {
            const int parentId = parseRefId(ent.args.at(4));
            checkRef(parentId);
            const QList<int> children = parseRefListIds(ent.args.at(5));
            for (int cId : children) {
                checkRef(cId);
                if (storeyNames.contains(parentId)) {
                    elemStorey.insert(cId, storeyNames.value(parentId));
                }
            }
        } else if (ent.type == QLatin1String("IFCRELCONTAINEDINSPATIALSTRUCTURE") && ent.args.size() >= 6) {
            const int spatialId = parseRefId(ent.args.at(5));
            checkRef(spatialId);
            const QString sName = storeyNames.value(spatialId);
            for (int eId : parseRefListIds(ent.args.at(4))) {
                checkRef(eId);
                if (!sName.isEmpty()) elemStorey.insert(eId, sName);
            }
        } else if (ent.type == QLatin1String("IFCRELDEFINESBYPROPERTIES") && ent.args.size() >= 6) {
            const int pDefId = parseRefId(ent.args.at(5));
            checkRef(pDefId);
            for (int eId : parseRefListIds(ent.args.at(4))) {
                checkRef(eId);
                elemPsets[eId].append(pDefId);
            }
        } else if (ent.type == QLatin1String("IFCRELDEFINESBYTYPE") && ent.args.size() >= 6) {
            const int typeId = parseRefId(ent.args.at(5));
            checkRef(typeId);
            const auto tIt = ents.constFind(typeId);
            QString tName;
            QList<int> typeHasPsets;
            if (tIt != ents.constEnd()) {
                if (tIt->args.size() > 2) tName = unquoteArg(tIt->args.at(2));
                if (tIt->args.size() > 5) typeHasPsets = parseRefListIds(tIt->args.at(5));
            }
            for (int eId : parseRefListIds(ent.args.at(4))) {
                checkRef(eId);
                if (!tName.isEmpty()) elemTypeName.insert(eId, tName);
                for (int tp : typeHasPsets) {
                    elemTypePsets[eId].append(tp);
                }
            }
        } else if (ent.type == QLatin1String("IFCRELVOIDSELEMENT") && ent.args.size() >= 6) {
            const int buildingElemId = parseRefId(ent.args.at(4));
            const int openingId = parseRefId(ent.args.at(5));
            checkRef(buildingElemId);
            checkRef(openingId);
            if (buildingElemId > 0 && openingId > 0) elemVoids[buildingElemId].append(openingId);
        } else if (ent.type == QLatin1String("IFCRELFILLSELEMENT") && ent.args.size() >= 6) {
            const int openingId = parseRefId(ent.args.at(4));
            const int fillElemId = parseRefId(ent.args.at(5));
            checkRef(openingId);
            checkRef(fillElemId);
            if (openingId > 0 && fillElemId > 0) elemFills[fillElemId].append(openingId);
        } else if (ent.type == QLatin1String("IFCRELASSIGNSTOGROUP") && ent.args.size() >= 7) {
            const int groupId = parseRefId(ent.args.at(6));
            checkRef(groupId);
            for (int eId : parseRefListIds(ent.args.at(4))) {
                checkRef(eId);
                groupMembers[groupId].append(eId);
            }
        }
    }

    QHash<int, QStringList> elemSystems;
    for (const RawStepEntity& ent : ents) {
        if (ent.type != QLatin1String("IFCSYSTEM") && ent.type != QLatin1String("IFCDISTRIBUTIONSYSTEM") &&
            ent.type != QLatin1String("IFCDISTRIBUTIONCIRCUIT")) {
            continue;
        }
        AiIfcIndexedSystem sys;
        sys.stepId = ent.id;
        sys.ifcClass = ent.type;
        if (ent.args.size() > 0) sys.globalId = unquoteArg(ent.args.at(0));
        if (ent.args.size() > 2) sys.name = unquoteArg(ent.args.at(2));
        if (ent.args.size() > 4) sys.objectType = unquoteArg(ent.args.at(4));
        if (sys.name.isEmpty()) sys.name = QStringLiteral("%1 #%2").arg(ent.type).arg(ent.id);
        sys.memberStepIds = groupMembers.value(ent.id);
        std::sort(sys.memberStepIds.begin(), sys.memberStepIds.end());
        idx.m_systems.append(sys);
    }
    std::sort(idx.m_systems.begin(), idx.m_systems.end(), [](const auto& a, const auto& b) {
        return a.stepId < b.stepId;
    });
    for (const AiIfcIndexedSystem& sys : idx.m_systems) {
        for (int eId : sys.memberStepIds) {
            if (!elemSystems[eId].contains(sys.name)) elemSystems[eId].append(sys.name);
        }
    }

    // 3. Memoized full 3D Affine IFCLOCALPLACEMENT resolver with cycle detection
    QHash<int, AiMat4d> placementCache;
    QSet<int> placementCycles;

    struct PlacementResolver
    {
        const QHash<int, RawStepEntity>& ents;
        double scale;
        QHash<int, AiMat4d>& cache;
        QSet<int>& missingRefs;
        QSet<int>& cycles;

        AiMat4d resolve(int placementId, QSet<int>& stack) const
        {
            if (placementId <= 0) return AiMat4d::identity();
            if (cache.contains(placementId)) return cache.value(placementId);
            if (stack.contains(placementId)) {
                cycles.insert(placementId);
                return AiMat4d::identity();
            }
            const auto it = ents.constFind(placementId);
            if (it == ents.constEnd()) {
                missingRefs.insert(placementId);
                return AiMat4d::identity();
            }
            if (it->type != QLatin1String("IFCLOCALPLACEMENT") || it->args.size() < 2) {
                return AiMat4d::identity();
            }

            stack.insert(placementId);
            const int parentRef = parseRefId(it->args.at(0));
            const int axisRef = parseRefId(it->args.at(1));

            AiMat4d parentMat = (parentRef > 0) ? resolve(parentRef, stack) : AiMat4d::identity();
            AiMat4d localMat = AiMat4d::identity();
            const auto axIt = ents.constFind(axisRef);
            if (axisRef > 0 && axIt == ents.constEnd()) {
                missingRefs.insert(axisRef);
            } else if (axIt != ents.constEnd() && !axIt->args.isEmpty()) {
                const int ptRef = parseRefId(axIt->args.at(0));
                if (ptRef > 0 && !ents.contains(ptRef)) missingRefs.insert(ptRef);
                bool okPt = false;
                const AiVec3d orig = parseVec3Arg(ents, ptRef, scale, {0.0, 0.0, 0.0}, &okPt);

                bool hasZ = false;
                AiVec3d zVec{0.0, 0.0, 1.0};
                if (axIt->args.size() >= 2) {
                    const int zRef = parseRefId(axIt->args.at(1));
                    if (zRef > 0) zVec = parseVec3Arg(ents, zRef, 1.0, {0.0, 0.0, 1.0}, &hasZ);
                }

                bool hasX = false;
                AiVec3d xVec{1.0, 0.0, 0.0};
                if (axIt->args.size() >= 3) {
                    const int xRef = parseRefId(axIt->args.at(2));
                    if (xRef > 0) xVec = parseVec3Arg(ents, xRef, 1.0, {1.0, 0.0, 0.0}, &hasX);
                }
                localMat = AiMat4d::fromAxis2Placement3D(orig, zVec, xVec, hasZ, hasX);
            }

            stack.remove(placementId);
            const AiMat4d world = AiMat4d::multiply(parentMat, localMat);
            cache.insert(placementId, world);
            return world;
        }
    } resolver{ents, idx.m_lengthToMeters, placementCache, missingRefSet, placementCycles};

    // Determine Site geodetic base point if present (supports distant origin preservation)
    for (const RawStepEntity& ent : ents) {
        if (ent.type == QLatin1String("IFCSITE") && ent.args.size() > 5) {
            const int sitePlId = parseRefId(ent.args.at(5));
            if (sitePlId > 0) {
                QSet<int> stack;
                idx.m_siteOriginMeters = resolver.resolve(sitePlId, stack).origin();
            }
            break;
        }
    }
    // Check storeys/missing placements for diagnostics too
    for (const RawStepEntity& ent : ents) {
        if (ent.type == QLatin1String("IFCBUILDINGSTOREY") && ent.args.size() > 5) {
            const int plId = parseRefId(ent.args.at(5));
            if (plId > 0) {
                QSet<int> stack;
                resolver.resolve(plId, stack);
            }
        }
    }

    // 4. Index all product/space entities + unknown element-like classes
    QSet<QString> seenGlobalIds;
    QSet<QString> dupGids;
    QSet<QString> unknownCls;

    for (const RawStepEntity& ent : ents) {
        const bool isKnownProd = knownProductClasses().contains(ent.type);
        if (!isKnownProd) {
            if (!isKnownNonProductIfcClass(ent.type) && ent.args.size() >= 6 && ent.args.at(0).trimmed().startsWith(QLatin1Char('\''))) {
                unknownCls.insert(ent.type);
            } else {
                continue;
            }
        }

        AiIfcIndexedElement item;
        item.address.fileId = idx.m_fileId;
        item.address.revisionId = idx.m_revisionId;
        item.address.stepId = ent.id;
        if (ent.args.size() > 0) item.address.globalId = unquoteArg(ent.args.at(0));
        item.ifcClass = ent.type;
        if (ent.args.size() > 2) item.name = unquoteArg(ent.args.at(2));
        if (ent.args.size() > 3) item.description = unquoteArg(ent.args.at(3));
        if (ent.args.size() > 4) item.objectType = unquoteArg(ent.args.at(4));
        if (ent.args.size() > 5) item.placementStepId = parseRefId(ent.args.at(5));
        if (ent.args.size() > 7) {
            if (ent.type == QLatin1String("IFCSPACE")) item.longName = unquoteArg(ent.args.at(7));
            else item.tag = unquoteArg(ent.args.at(7));
        }
        item.storeyName = elemStorey.value(ent.id);
        item.typeName = elemTypeName.value(ent.id);
        if (item.objectType.isEmpty()) item.objectType = item.typeName;

        if (!item.address.globalId.isEmpty()) {
            if (seenGlobalIds.contains(item.address.globalId)) {
                dupGids.insert(item.address.globalId);
            } else {
                seenGlobalIds.insert(item.address.globalId);
            }
        }

        if (item.placementStepId > 0) {
            QSet<int> stack;
            item.worldMatrix = resolver.resolve(item.placementStepId, stack);
            item.worldOriginMeters = item.worldMatrix.origin();
            item.localOriginOffsetMeters = {
                item.worldOriginMeters.x - idx.m_siteOriginMeters.x,
                item.worldOriginMeters.y - idx.m_siteOriginMeters.y,
                item.worldOriginMeters.z - idx.m_siteOriginMeters.z
            };
        }

        for (int tp : elemTypePsets.value(ent.id)) {
            const QMap<QString, QString> tpKv = extractPsetKeyValues(ents, tp);
            for (auto it = tpKv.constBegin(); it != tpKv.constEnd(); ++it) {
                item.typeProperties.insert(it.key(), it.value());
            }
        }
        for (int ip : elemPsets.value(ent.id)) {
            const QMap<QString, QString> ipKv = extractPsetKeyValues(
                ents, ip, &item.lengthM, &item.areaM2, &item.volumeM3, &item.weightKg,
                idx.m_lengthToMeters, &item.quantitySets);
            for (auto it = ipKv.constBegin(); it != ipKv.constEnd(); ++it) {
                item.instanceProperties.insert(it.key(), it.value());
            }
        }

        item.voidOpeningIds = elemVoids.value(ent.id);
        item.filledByIds = elemFills.value(ent.id);
        item.systemNames = elemSystems.value(ent.id);

        const int outIdx = idx.m_elements.size();
        idx.m_stepIdToIndex.insert(item.address.stepId, outIdx);
        if (!item.address.globalId.isEmpty()) {
            idx.m_globalIdToIndices[item.address.globalId].append(outIdx);
        }
        estBytes += static_cast<qint64>(sizeof(AiIfcIndexedElement) + item.instanceProperties.size() * 64);
        idx.m_elements.append(std::move(item));
    }

    idx.m_diagnostics.missingReferenceIds = missingRefSet.values();
    std::sort(idx.m_diagnostics.missingReferenceIds.begin(), idx.m_diagnostics.missingReferenceIds.end());
    idx.m_diagnostics.placementCycleIds = placementCycles.values();
    std::sort(idx.m_diagnostics.placementCycleIds.begin(), idx.m_diagnostics.placementCycleIds.end());
    idx.m_diagnostics.duplicateGlobalIds = dupGids.values();
    idx.m_diagnostics.duplicateGlobalIds.sort();
    idx.m_diagnostics.unknownClasses = unknownCls.values();
    idx.m_diagnostics.unknownClasses.sort();
    idx.m_diagnostics.entityCount = ents.size();
    idx.m_diagnostics.estimatedMemoryBytes = estBytes;
    idx.m_diagnostics.elapsedMs = timer.elapsed();
    idx.m_diagnostics.ok = true;
    return idx;
}

const AiIfcIndexedElement* AiIfcModelIndex::findByStepId(int stepId) const
{
    if (!m_stepIdToIndex.contains(stepId)) {
        return nullptr;
    }
    const int i = m_stepIdToIndex.value(stepId);
    return (i >= 0 && i < m_elements.size()) ? &m_elements.at(i) : nullptr;
}

QList<const AiIfcIndexedElement*> AiIfcModelIndex::findAllByGlobalId(const QString& globalId) const
{
    QList<const AiIfcIndexedElement*> out;
    for (int i : m_globalIdToIndices.value(globalId)) {
        if (i >= 0 && i < m_elements.size()) {
            out.append(&m_elements.at(i));
        }
    }
    return out;
}
