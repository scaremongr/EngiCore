#include "engineering/AiBcfIssueExporter.h"
#include "../AiFileBoundaryPolicy.h"

#include "AiOoxmlArchive.h"
#include "twin/AiBuildingIr.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <algorithm>
#include <array>
#include <vector>

namespace
{

quint32 ieeeCrc32(const QByteArray& data)
{
    quint32 crc = 0xFFFFFFFFu;
    for (unsigned char b : data) {
        crc ^= static_cast<quint32>(b);
        for (int i = 0; i < 8; ++i) {
            const quint32 mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

void appendLe16(QByteArray& out, quint16 v)
{
    out.append(static_cast<char>(v & 0xFFu));
    out.append(static_cast<char>((v >> 8) & 0xFFu));
}

void appendLe32(QByteArray& out, quint32 v)
{
    out.append(static_cast<char>(v & 0xFFu));
    out.append(static_cast<char>((v >> 8) & 0xFFu));
    out.append(static_cast<char>((v >> 16) & 0xFFu));
    out.append(static_cast<char>((v >> 24) & 0xFFu));
}

bool writeStoreZipArchive(const QString& outputPath,
                          const QList<QPair<QString, QByteArray>>& entries,
                          QString* errOut)
{
    QDir().mkpath(QFileInfo(outputPath).absolutePath());
    QByteArray archive;
    struct CentralRec {
        QByteArray nameBytes;
        quint32 crc = 0;
        quint32 size = 0;
        quint32 offset = 0;
    };
    std::vector<CentralRec> central;
    central.reserve(static_cast<size_t>(entries.size()));

    for (const auto& pair : entries) {
        const QByteArray nameBytes = pair.first.toUtf8();
        const QByteArray& payload = pair.second;
        const quint32 crc = ieeeCrc32(payload);
        const quint32 sz = static_cast<quint32>(payload.size());
        const quint32 offset = static_cast<quint32>(archive.size());

        // Local File Header (30 bytes + name)
        appendLe32(archive, 0x04034B50u);
        appendLe16(archive, 20u); // version needed
        appendLe16(archive, 0x0800u); // UTF-8 filename flag
        appendLe16(archive, 0u); // compression: STORE
        appendLe16(archive, 0u); // mod time
        appendLe16(archive, 0x5421u); // mod date
        appendLe32(archive, crc);
        appendLe32(archive, sz);
        appendLe32(archive, sz);
        appendLe16(archive, static_cast<quint16>(nameBytes.size()));
        appendLe16(archive, 0u); // extra len
        archive.append(nameBytes);
        archive.append(payload);

        central.push_back(CentralRec{nameBytes, crc, sz, offset});
    }

    const quint32 cdOffset = static_cast<quint32>(archive.size());
    for (const CentralRec& c : central) {
        // Central Directory File Header (46 bytes + name)
        appendLe32(archive, 0x02014B50u);
        appendLe16(archive, 20u); // version made by
        appendLe16(archive, 20u); // version needed
        appendLe16(archive, 0x0800u); // UTF-8 flag
        appendLe16(archive, 0u); // STORE
        appendLe16(archive, 0u);
        appendLe16(archive, 0x5421u);
        appendLe32(archive, c.crc);
        appendLe32(archive, c.size);
        appendLe32(archive, c.size);
        appendLe16(archive, static_cast<quint16>(c.nameBytes.size()));
        appendLe16(archive, 0u);
        appendLe16(archive, 0u);
        appendLe16(archive, 0u);
        appendLe16(archive, 0u);
        appendLe32(archive, 0u);
        appendLe32(archive, c.offset);
        archive.append(c.nameBytes);
    }
    const quint32 cdSize = static_cast<quint32>(archive.size()) - cdOffset;

    // End of Central Directory (22 bytes)
    appendLe32(archive, 0x06054B50u);
    appendLe16(archive, 0u);
    appendLe16(archive, 0u);
    appendLe16(archive, static_cast<quint16>(central.size()));
    appendLe16(archive, static_cast<quint16>(central.size()));
    appendLe32(archive, cdSize);
    appendLe32(archive, cdOffset);
    appendLe16(archive, 0u);

    QSaveFile outFile(outputPath);
    if (!outFile.open(QIODevice::WriteOnly)) {
        if (errOut) {
            *errOut = QStringLiteral("Cannot open BCF output file '%1': %2").arg(outputPath, outFile.errorString());
        }
        return false;
    }
    if (entries.size() > 0xFFFF) {
        if (errOut) *errOut = QStringLiteral("Too many topics for one BCF archive (%1 parts, the limit is 65535).").arg(entries.size());
        return false;
    }
    if (outFile.write(archive) != archive.size() || !AiFileBoundaryPolicy::commitChecked(outFile)) {
        if (errOut) {
            *errOut = QStringLiteral("Short write on BCF output '%1'.").arg(outputPath);
        }
        return false;
    }
    return true;
}

/// Text without the control characters that XML 1.0 does not allow.
QString xmlText(QString s, const QString& fallback = {})
{
    s.removeIf([](QChar c) { return c.unicode() < 0x20 && c != QLatin1Char('\t') && c != QLatin1Char('\n') && c != QLatin1Char('\r'); });
    return s.trimmed().isEmpty() ? fallback : s;
}

QByteArray buildVersionXml(const QString& version)
{
    QByteArray ba;
    QXmlStreamWriter w(&ba);
    w.setAutoFormatting(true);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("Version"));
    w.writeAttribute(QStringLiteral("VersionId"), version);
    if (version == QLatin1String("2.1")) w.writeTextElement(QStringLiteral("DetailedVersion"), version); // removed in 3.0
    w.writeEndElement();
    w.writeEndDocument();
    return ba;
}

/// Element order follows markup.xsd of BCF 2.1 and 3.0.
QByteArray buildMarkupXml(const AiBcfTopic& topic, const QString& viewpointFile, const QString& vpGuid, bool v3)
{
    QByteArray ba;
    QXmlStreamWriter w(&ba);
    w.setAutoFormatting(true);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("Markup"));

    auto viewpoint = [&](const QString& element) {
        w.writeStartElement(element);
        w.writeAttribute(QStringLiteral("Guid"), vpGuid);
        w.writeTextElement(QStringLiteral("Viewpoint"), viewpointFile);
        w.writeEndElement();
    };

    w.writeStartElement(QStringLiteral("Topic"));
    w.writeAttribute(QStringLiteral("Guid"), topic.topicGuid);
    w.writeAttribute(QStringLiteral("TopicType"), QStringLiteral("Issue"));
    w.writeAttribute(QStringLiteral("TopicStatus"), topic.topicStatus);
    w.writeTextElement(QStringLiteral("Title"), topic.title);
    w.writeTextElement(QStringLiteral("Priority"), topic.priority);
    w.writeTextElement(QStringLiteral("CreationDate"), topic.creationDate.toUTC().toString(Qt::ISODate));
    w.writeTextElement(QStringLiteral("CreationAuthor"), topic.author);
    if (!topic.description.isEmpty()) w.writeTextElement(QStringLiteral("Description"), topic.description);
    if (v3) {
        w.writeStartElement(QStringLiteral("Viewpoints"));
        viewpoint(QStringLiteral("ViewPoint"));
        w.writeEndElement();
    }
    w.writeEndElement(); // Topic
    if (!v3) viewpoint(QStringLiteral("Viewpoints"));

    w.writeEndElement(); // Markup
    w.writeEndDocument();
    return ba;
}

/// extensions.xml of BCF 3.0: the values the topics of this file use.
QByteArray buildExtensionsXml(const QList<AiBcfTopic>& topics)
{
    QStringList statuses{QStringLiteral("Open")}, priorities{QStringLiteral("Normal")}, users;
    for (const AiBcfTopic& t : topics) {
        statuses << t.topicStatus;
        priorities << t.priority;
        users << t.author;
    }
    QByteArray ba;
    QXmlStreamWriter w(&ba);
    w.setAutoFormatting(true);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("Extensions"));
    auto list = [&w](const QString& outer, const QString& inner, QStringList values) {
        values.removeDuplicates();
        w.writeStartElement(outer);
        for (const QString& v : std::as_const(values)) w.writeTextElement(inner, v);
        w.writeEndElement();
    };
    list(QStringLiteral("TopicTypes"), QStringLiteral("TopicType"), {QStringLiteral("Issue")});
    list(QStringLiteral("TopicStatuses"), QStringLiteral("TopicStatus"), statuses);
    list(QStringLiteral("Priorities"), QStringLiteral("Priority"), priorities);
    list(QStringLiteral("Users"), QStringLiteral("User"), users);
    w.writeEndElement();
    w.writeEndDocument();
    return ba;
}

void writeVec3Xml(QXmlStreamWriter& w, const QString& elemName, const AiVec3d& v)
{
    w.writeStartElement(elemName);
    w.writeTextElement(QStringLiteral("X"), QString::number(v.x, 'g', 12));
    w.writeTextElement(QStringLiteral("Y"), QString::number(v.y, 'g', 12));
    w.writeTextElement(QStringLiteral("Z"), QString::number(v.z, 'g', 12));
    w.writeEndElement();
}

QByteArray buildViewpointXml(const AiBcfTopic& topic, const QString& vpGuid, bool v3)
{
    QByteArray ba;
    QXmlStreamWriter w(&ba);
    w.setAutoFormatting(true);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("VisualizationInfo"));
    w.writeAttribute(QStringLiteral("Guid"), vpGuid);

    QStringList selected;
    for (const QString& id : QStringList{topic.ifcGlobalId} + topic.otherIfcGlobalIds) {
        const QString g = id.trimmed();
        if (g.size() == 22 && !selected.contains(g)) selected << g; // both schemas demand 22 characters
    }
    if (!selected.isEmpty()) {
        w.writeStartElement(QStringLiteral("Components"));
        w.writeStartElement(QStringLiteral("Selection"));
        for (const QString& g : std::as_const(selected)) {
            w.writeStartElement(QStringLiteral("Component"));
            w.writeAttribute(QStringLiteral("IfcGuid"), g);
            w.writeEndElement();
        }
        w.writeEndElement();
        w.writeStartElement(QStringLiteral("Visibility"));
        w.writeAttribute(QStringLiteral("DefaultVisibility"), QStringLiteral("true"));
        w.writeEndElement();
        w.writeEndElement();
    }

    w.writeStartElement(QStringLiteral("PerspectiveCamera"));
    writeVec3Xml(w, QStringLiteral("CameraViewPoint"), topic.cameraPositionMeters);
    writeVec3Xml(w, QStringLiteral("CameraDirection"), topic.cameraDirection);
    writeVec3Xml(w, QStringLiteral("CameraUpVector"), topic.cameraUpVector);
    w.writeTextElement(QStringLiteral("FieldOfView"), QStringLiteral("60.0"));
    if (v3) w.writeTextElement(QStringLiteral("AspectRatio"), QStringLiteral("1.5"));
    w.writeEndElement();

    w.writeEndElement(); // VisualizationInfo
    w.writeEndDocument();
    return ba;
}

} // namespace

QJsonObject AiInfoRequirementFinding::toJson() const
{
    return QJsonObject{
        {QStringLiteral("rule_id"), ruleId},
        {QStringLiteral("element_global_id"), elementGlobalId},
        {QStringLiteral("element_name"), elementName},
        {QStringLiteral("ifc_class"), ifcClass},
        {QStringLiteral("severity"), severity},
        {QStringLiteral("message"), message},
        {QStringLiteral("camera_target_m"), QJsonObject{
            {QStringLiteral("x"), cameraTargetMeters.x},
            {QStringLiteral("y"), cameraTargetMeters.y},
            {QStringLiteral("z"), cameraTargetMeters.z}
        }}
    };
}

QJsonObject AiInfoCheckReport::toJson() const
{
    QJsonArray fArr;
    for (const AiInfoRequirementFinding& f : findings) {
        fArr.append(f.toJson());
    }
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("evaluated_rule_count"), evaluatedRuleCount},
        {QStringLiteral("unhandled_rule_count"), unhandledRuleCount},
        {QStringLiteral("unhandled_rule_ids"), QJsonArray::fromStringList(unhandledRuleIds)},
        {QStringLiteral("unhandled_rule_reasons"), QJsonArray::fromStringList(unhandledRuleReasons)},
        {QStringLiteral("rules_without_elements"), QJsonArray::fromStringList(rulesWithoutElements)},
        {QStringLiteral("findings"), fArr}
    };
}

QJsonObject AiBcfExportResult::toJson() const
{
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("bcf_version"), bcfVersion},
        {QStringLiteral("output_path"), outputPath},
        {QStringLiteral("exported_topic_count"), exportedTopicCount},
        {QStringLiteral("archive_parts"), QJsonArray::fromStringList(archiveParts)},
        {QStringLiteral("error_message"), errorMessage}
    };
}

QStringList AiBcfIssueExporter::supportedBcfVersions()
{
    return {QStringLiteral("2.1"), QStringLiteral("3.0")};
}

QStringList AiBcfIssueExporter::supportedRuleKinds()
{
    return {
        QStringLiteral("required_property"),
        QStringLiteral("property_regex"),
        QStringLiteral("min_quantity")
    };
}

AiInfoCheckReport AiBcfIssueExporter::checkModelRequirements(const AiIfcModelIndex& index,
                                                             const QList<AiInfoRequirementRule>& rules)
{
    AiInfoCheckReport report;
    if (!index.isOk()) {
        report.ok = false;
        report.unhandledRuleReasons.append(QStringLiteral("AiIfcModelIndex is not loaded."));
        return report;
    }

    const auto matches = [](const QString& ifcClass, const QString& target) {
        const QString c = ifcClass.toUpper();
        return target.isEmpty() || c == target || c == target + QLatin1String("STANDARDCASE") || c == target + QLatin1String("ELEMENTEDCASE");
    };
    // "FireRating" or "Pset_WallCommon.FireRating"
    const auto propertyOf = [](const AiIfcIndexedElement& el, const QString& name) {
        const QMap<QString, QString> props = el.effectiveProperties();
        const auto it = props.constFind(name);
        if (it != props.cend()) return it.value().trimmed();
        const int dot = name.indexOf(QLatin1Char('.'));
        if (dot <= 0) return QString();
        const QString set = name.left(dot), key = name.mid(dot + 1);
        for (const auto* sets : {&el.propertySets, &el.typePropertySets}) {
            const QString v = sets->value(set).value(key).trimmed();
            if (!v.isEmpty()) return v;
        }
        return QString();
    };
    // Totals in SI units, or a quantity by its own name ("Height", "Qto_WallBaseQuantities.Height").
    const auto quantityOf = [](const AiIfcIndexedElement& el, const QString& name, double& value) {
        const QString q = name.toLower();
        value = q == QLatin1String("length_m") ? el.lengthM : q == QLatin1String("area_m2") ? el.areaM2
              : q == QLatin1String("volume_m3") ? el.volumeM3 : q == QLatin1String("weight_kg") ? el.weightKg : 0.0;
        if (value > 0.0) return true;
        for (auto set = el.quantitySets.cbegin(); set != el.quantitySets.cend(); ++set) {
            for (auto it = set.value().cbegin(); it != set.value().cend(); ++it) {
                if (it.key().compare(name, Qt::CaseInsensitive) == 0 ||
                    (set.key() + QLatin1Char('.') + it.key()).compare(name, Qt::CaseInsensitive) == 0) {
                    value = it.value();
                    return true;
                }
            }
        }
        return false;
    };

    for (const AiInfoRequirementRule& rule : rules) {
        const QString kind = rule.ruleKind.trimmed().toLower();
        const QString targetCls = rule.targetIfcClass.trimmed().toUpper();
        const QString name = rule.propertyName.trimmed();
        const auto unhandled = [&](const QString& reason) {
            report.unhandledRuleCount++;
            report.unhandledRuleIds.append(rule.ruleId);
            report.unhandledRuleReasons.append(reason);
        };
        if (!supportedRuleKinds().contains(kind)) {
            unhandled(QStringLiteral("Unsupported rule_kind '%1' for rule '%2'.").arg(rule.ruleKind, rule.ruleId));
            continue;
        }
        if (name.isEmpty()) {
            unhandled(QStringLiteral("Rule '%1' does not name a property.").arg(rule.ruleId));
            continue;
        }
        const QRegularExpression rx(rule.expectedPattern);
        if (kind == QLatin1String("property_regex") && !rx.isValid()) {
            unhandled(QStringLiteral("Rule '%1' has an invalid regular expression '%2': %3.").arg(rule.ruleId, rule.expectedPattern, rx.errorString()));
            continue;
        }

        QList<const AiIfcIndexedElement*> targets;
        for (const AiIfcIndexedElement& el : index.elements()) if (matches(el.ifcClass, targetCls)) targets.append(&el);
        if (kind == QLatin1String("min_quantity") && !targets.isEmpty()) {
            double v = 0.0;
            const bool known = std::any_of(targets.cbegin(), targets.cend(), [&](const AiIfcIndexedElement* el) { return quantityOf(*el, name, v); });
            if (!known) {
                unhandled(QStringLiteral("Quantity '%1' of rule '%2' is not given for any element of the class in the model.").arg(name, rule.ruleId));
                continue;
            }
        }
        report.evaluatedRuleCount++;
        if (targets.isEmpty()) report.rulesWithoutElements.append(rule.ruleId);

        for (const AiIfcIndexedElement* el : std::as_const(targets)) {
            QString message;
            if (kind == QLatin1String("required_property")) {
                if (propertyOf(*el, name).isEmpty()) {
                    message = QStringLiteral("Missing required property '%1' on %2 (%3).").arg(name, el->ifcClass, el->address.globalId);
                }
            } else if (kind == QLatin1String("property_regex")) {
                const QString actual = propertyOf(*el, name);
                if (actual.isEmpty() || !rx.match(actual).hasMatch()) {
                    message = QStringLiteral("Property '%1'='%2' does not match '%3'.").arg(name, actual, rule.expectedPattern);
                }
            } else {
                double actual = 0.0;
                if (!quantityOf(*el, name, actual)) {
                    message = QStringLiteral("Quantity '%1' is not given in the model.").arg(name);
                } else if (actual < rule.minQuantity) {
                    message = QStringLiteral("Quantity '%1' (%2) is below required minimum %3.")
                                  .arg(name, QString::number(actual), QString::number(rule.minQuantity));
                }
            }
            if (message.isEmpty()) continue;
            report.findings.append(AiInfoRequirementFinding{
                rule.ruleId, el->address.globalId, el->name, el->ifcClass, rule.severity, message, el->worldOriginMeters});
        }
    }

    report.ok = true;
    return report;
}

AiBcfExportResult AiBcfIssueExporter::exportBcfZip(const QString& outputPath,
                                                   const QList<AiBcfTopic>& topics,
                                                   const QString& bcfVersion)
{
    AiBcfExportResult res;
    res.bcfVersion = bcfVersion.trimmed();
    res.outputPath = outputPath;

    if (!supportedBcfVersions().contains(res.bcfVersion)) {
        res.ok = false;
        res.errorMessage = QStringLiteral("Unsupported BCF version '%1' (supported: 2.1, 3.0).").arg(bcfVersion);
        return res;
    }
    // No topics is a valid answer: nothing was found. The file is still written, so that an old one does not stay in place.
    const bool v3 = res.bcfVersion == QLatin1String("3.0");
    QList<AiBcfTopic> list = topics;
    const QDateTime now = QDateTime::currentDateTimeUtc();
    for (AiBcfTopic& t : list) {
        t.topicGuid = t.topicGuid.trimmed().toLower();
        if (t.topicGuid.isEmpty()) t.topicGuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!t.creationDate.isValid()) t.creationDate = now;
        t.title = xmlText(t.title, QStringLiteral("Issue"));
        t.description = xmlText(t.description);
        t.author = xmlText(t.author, QStringLiteral("AiCore"));
        t.priority = xmlText(t.priority, QStringLiteral("Normal"));
        t.topicStatus = xmlText(t.topicStatus, QStringLiteral("Open"));
    }

    QList<QPair<QString, QByteArray>> entries;
    entries.append(qMakePair(QStringLiteral("bcf.version"), buildVersionXml(res.bcfVersion)));
    if (v3) entries.append(qMakePair(QStringLiteral("extensions.xml"), buildExtensionsXml(list)));

    for (const AiBcfTopic& t : std::as_const(list)) {
        const QString vpFile = QStringLiteral("viewpoint.bcfv");
        const QString vpGuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString markupPart = t.topicGuid + QLatin1Char('/') + QStringLiteral("markup.bcf");
        const QString vpPart = t.topicGuid + QLatin1Char('/') + vpFile;
        entries.append(qMakePair(markupPart, buildMarkupXml(t, vpFile, vpGuid, v3)));
        entries.append(qMakePair(vpPart, buildViewpointXml(t, vpGuid, v3)));
    }

    QString ioErr;
    if (!writeStoreZipArchive(outputPath, entries, &ioErr)) {
        res.ok = false;
        res.errorMessage = ioErr;
        return res;
    }

    for (const auto& e : entries) {
        res.archiveParts.append(e.first);
    }
    res.exportedTopicCount = topics.size();
    res.ok = true;
    return res;
}

bool AiBcfIssueExporter::validateBcfZip(const QString& bcfPath,
                                        QString* detectedVersionOut,
                                        QStringList* topicGuidsOut,
                                        QStringList* selectedIfcGuidsOut,
                                        QString* errOut)
{
    AiOoxmlArchive arc;
    QString openErr;
    if (!arc.open(bcfPath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) {
        if (errOut) *errOut = openErr;
        return false;
    }

    if (!arc.hasPart(QStringLiteral("bcf.version"))) {
        if (errOut) *errOut = QStringLiteral("Missing bcf.version part.");
        return false;
    }

    QByteArray verBytes;
    if (!arc.readPart(QStringLiteral("bcf.version"), verBytes, errOut)) {
        return false;
    }
    QString versionId;
    QXmlStreamReader vr(verBytes);
    while (!vr.atEnd()) {
        if (vr.readNext() == QXmlStreamReader::StartElement && vr.name() == QLatin1String("Version")) {
            versionId = vr.attributes().value(QStringLiteral("VersionId")).toString();
        }
    }
    if (vr.hasError() || !supportedBcfVersions().contains(versionId)) {
        if (errOut) *errOut = QStringLiteral("Invalid bcf.version XML or unsupported VersionId '%1'.").arg(versionId);
        return false;
    }
    if (detectedVersionOut) *detectedVersionOut = versionId;

    const QStringList markupParts = arc.matchingParts(QString(), QStringLiteral("markup.bcf"));
    if (markupParts.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("No markup.bcf topics found in BCF archive.");
        return false;
    }

    QStringList foundTopics;
    QStringList foundIfcGuids;
    for (const QString& mp : markupParts) {
        QByteArray mBytes;
        if (!arc.readPart(mp, mBytes, errOut)) return false;
        QXmlStreamReader mr(mBytes);
        while (!mr.atEnd()) {
            if (mr.readNext() == QXmlStreamReader::StartElement && mr.name() == QLatin1String("Topic")) {
                const QString tg = mr.attributes().value(QStringLiteral("Guid")).toString();
                if (!tg.isEmpty()) foundTopics.append(tg);
            }
        }
        if (mr.hasError()) {
            if (errOut) *errOut = QStringLiteral("XML error in %1: %2").arg(mp, mr.errorString());
            return false;
        }
    }

    for (const QString& vp : arc.matchingParts(QString(), QStringLiteral(".bcfv"))) {
        QByteArray vBytes;
        if (!arc.readPart(vp, vBytes, errOut)) return false;
        QXmlStreamReader xr(vBytes);
        while (!xr.atEnd()) {
            if (xr.readNext() == QXmlStreamReader::StartElement && xr.name() == QLatin1String("Component")) {
                const QString ig = xr.attributes().value(QStringLiteral("IfcGuid")).toString();
                if (!ig.isEmpty()) foundIfcGuids.append(ig);
            }
        }
        if (xr.hasError()) {
            if (errOut) *errOut = QStringLiteral("XML error in %1: %2").arg(vp, xr.errorString());
            return false;
        }
    }

    if (topicGuidsOut) *topicGuidsOut = foundTopics;
    if (selectedIfcGuidsOut) *selectedIfcGuidsOut = foundIfcGuids;
    return !foundTopics.isEmpty();
}

AiBcfExportResult AiBcfIssueExporter::exportInterfaceRequestsToBcf(const QString& outputPath,
                                                                   const AiBuildingIr& ir,
                                                                   const QString& bcfVersion)
{
    AiBcfExportResult res;
    res.outputPath = outputPath;
    res.bcfVersion = supportedBcfVersions().contains(bcfVersion.trimmed())
        ? bcfVersion.trimmed()
        : QStringLiteral("2.1");

    const bool v3 = res.bcfVersion == QLatin1String("3.0");
    const QDateTime now = QDateTime::currentDateTimeUtc();
    QList<AiBcfTopic> topics;
    QJsonArray reqArr;
    for (const AiInterfaceRequest& r : ir.interfaceRequests) {
        reqArr.append(r.toJson());
        AiBcfTopic t;
        // Deterministic UUID from request ID so re-exporting keeps stable topic GUIDs.
        t.topicGuid = QUuid::createUuidV5(QUuid(QStringLiteral("{6ba7b810-9dad-11d1-80b4-00c04fd430c8}")),
                                          QStringLiteral("aicore.interface_request:%1").arg(r.id))
                          .toString(QUuid::WithoutBraces).toLower();
        t.title = xmlText(QStringLiteral("[%1] %2 -> %3 (%4)").arg(r.id, r.fromScope, r.toScope, r.kind), r.id);
        QStringList descParts;
        if (!r.targetElementId.isEmpty()) descParts << QStringLiteral("Target: %1").arg(r.targetElementId);
        if (!r.reason.isEmpty()) descParts << r.reason;
        if (!r.resolutionRef.isEmpty()) descParts << QStringLiteral("Resolution: %1").arg(r.resolutionRef);
        t.description = xmlText(descParts.join(QLatin1Char('\n')));
        t.author = xmlText(r.fromScope, QStringLiteral("AiCore"));
        t.priority = (r.kind == QLatin1String("clash_resolution") || r.kind == QLatin1String("opening"))
            ? QStringLiteral("High")
            : QStringLiteral("Normal");
        const QString st = r.status.trimmed().toLower();
        if (st == QLatin1String("resolved") || st == QLatin1String("rejected")) {
            t.topicStatus = QStringLiteral("Closed");
        } else if (st == QLatin1String("accepted")) {
            t.topicStatus = QStringLiteral("Active");
        } else {
            t.topicStatus = QStringLiteral("Open");
        }
        t.creationDate = now;
        if (r.hasLocation) {
            t.cameraPositionMeters = AiVec3d{r.locationMm[0] * 0.001, r.locationMm[1] * 0.001, r.locationMm[2] * 0.001};
        }
        topics.append(t);
    }

    QList<QPair<QString, QByteArray>> entries;
    entries.append(qMakePair(QStringLiteral("bcf.version"), buildVersionXml(res.bcfVersion)));
    if (v3) entries.append(qMakePair(QStringLiteral("extensions.xml"), buildExtensionsXml(topics)));
    for (const AiBcfTopic& t : std::as_const(topics)) {
        const QString vpFile = QStringLiteral("viewpoint.bcfv");
        const QString vpGuid = QUuid::createUuidV5(QUuid(t.topicGuid), QStringLiteral("viewpoint")).toString(QUuid::WithoutBraces).toLower();
        entries.append(qMakePair(t.topicGuid + QLatin1Char('/') + QStringLiteral("markup.bcf"), buildMarkupXml(t, vpFile, vpGuid, v3)));
        entries.append(qMakePair(t.topicGuid + QLatin1Char('/') + vpFile, buildViewpointXml(t, vpGuid, v3)));
    }
    const QJsonObject payloadObj{
        {QStringLiteral("schema"), QStringLiteral("aicore_interface_requests_v1")},
        {QStringLiteral("domain"), ir.effectiveDomain()},
        {QStringLiteral("project_code"), ir.project.code},
        {QStringLiteral("requests"), reqArr}
    };
    entries.append(qMakePair(QStringLiteral("interface_requests.json"),
                             QJsonDocument(payloadObj).toJson(QJsonDocument::Indented)));

    QString ioErr;
    if (!writeStoreZipArchive(outputPath, entries, &ioErr)) {
        res.ok = false;
        res.errorMessage = ioErr;
        return res;
    }
    for (const auto& e : entries) {
        res.archiveParts.append(e.first);
    }
    res.exportedTopicCount = topics.size();
    res.ok = true;
    return res;
}

bool AiBcfIssueExporter::importInterfaceRequestsFromBcf(const QString& bcfPath,
                                                        QList<AiInterfaceRequest>& outRequests,
                                                        QString* errOut)
{
    outRequests.clear();
    AiOoxmlArchive arc;
    QString openErr;
    if (!arc.open(bcfPath, AiOoxmlArchive::effectiveDefaultLimits(), &openErr)) {
        if (errOut) *errOut = openErr;
        return false;
    }

    if (arc.hasPart(QStringLiteral("interface_requests.json"))) {
        QByteArray jsonBytes;
        if (!arc.readPart(QStringLiteral("interface_requests.json"), jsonBytes, errOut)) {
            return false;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
        if (!doc.isObject() || !doc.object().value(QStringLiteral("requests")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Invalid interface_requests.json inside BCF archive.");
            return false;
        }
        const QJsonArray arr = doc.object().value(QStringLiteral("requests")).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (!arr.at(i).isObject()) continue;
            AiInterfaceRequest req;
            if (!AiInterfaceRequest::fromJson(arr.at(i).toObject(), req, errOut)) {
                return false;
            }
            outRequests.append(req);
        }
        return true;
    }

    // Fallback for external BCF files without interface_requests.json
    const QStringList markupParts = arc.matchingParts(QString(), QStringLiteral("markup.bcf"));
    for (const QString& mp : markupParts) {
        QByteArray mBytes;
        if (!arc.readPart(mp, mBytes, errOut)) return false;
        QXmlStreamReader mr(mBytes);
        AiInterfaceRequest req;
        QString topicStatus;
        while (!mr.atEnd()) {
            const auto tok = mr.readNext();
            if (tok == QXmlStreamReader::StartElement) {
                const QStringView nm = mr.name();
                if (nm == QLatin1String("Topic")) {
                    req.id = mr.attributes().value(QStringLiteral("Guid")).toString().trimmed();
                    topicStatus = mr.attributes().value(QStringLiteral("TopicStatus")).toString().trimmed().toLower();
                } else if (nm == QLatin1String("CreationAuthor")) {
                    req.fromScope = mr.readElementText().trimmed();
                } else if (nm == QLatin1String("Title")) {
                    const QString title = mr.readElementText().trimmed();
                    if (req.reason.isEmpty()) req.reason = title;
                } else if (nm == QLatin1String("Description")) {
                    req.reason = mr.readElementText().trimmed();
                }
            }
        }
        if (mr.hasError()) {
            if (errOut) *errOut = QStringLiteral("XML error in %1: %2").arg(mp, mr.errorString());
            return false;
        }
        if (!req.id.isEmpty()) {
            if (req.fromScope.isEmpty()) req.fromScope = QStringLiteral("external/bcf");
            req.toScope = QStringLiteral("coord");
            req.kind = QStringLiteral("clash_resolution");
            if (topicStatus == QLatin1String("closed")) req.status = QStringLiteral("resolved");
            else if (topicStatus == QLatin1String("active")) req.status = QStringLiteral("accepted");
            else req.status = QStringLiteral("open");
            outRequests.append(req);
        }
    }
    return true;
}
