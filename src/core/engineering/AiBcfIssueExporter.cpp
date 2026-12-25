#include "engineering/AiBcfIssueExporter.h"

#include "AiOoxmlArchive.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#include <QUuid>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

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

    QFile outFile(outputPath);
    if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) {
            *errOut = QStringLiteral("Cannot open BCF output file '%1': %2").arg(outputPath, outFile.errorString());
        }
        return false;
    }
    if (outFile.write(archive) != archive.size()) {
        if (errOut) {
            *errOut = QStringLiteral("Short write on BCF output '%1'.").arg(outputPath);
        }
        return false;
    }
    outFile.close();
    return true;
}

QByteArray buildVersionXml(const QString& version)
{
    QByteArray ba;
    QXmlStreamWriter w(&ba);
    w.setAutoFormatting(true);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("Version"));
    w.writeAttribute(QStringLiteral("VersionId"), version);
    w.writeTextElement(QStringLiteral("DetailedVersion"), version);
    w.writeEndElement();
    w.writeEndDocument();
    return ba;
}

QByteArray buildMarkupXml(const AiBcfTopic& topic, const QString& viewpointFile)
{
    QByteArray ba;
    QXmlStreamWriter w(&ba);
    w.setAutoFormatting(true);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("Markup"));

    w.writeStartElement(QStringLiteral("Topic"));
    w.writeAttribute(QStringLiteral("Guid"), topic.topicGuid);
    w.writeAttribute(QStringLiteral("TopicType"), QStringLiteral("Issue"));
    w.writeAttribute(QStringLiteral("TopicStatus"), topic.topicStatus);
    w.writeTextElement(QStringLiteral("Title"), topic.title);
    w.writeTextElement(QStringLiteral("Priority"), topic.priority);
    w.writeTextElement(QStringLiteral("CreationAuthor"),
                       topic.author.isEmpty() ? QStringLiteral("AiCore") : topic.author);
    w.writeTextElement(QStringLiteral("Description"), topic.description);
    w.writeEndElement(); // Topic

    w.writeStartElement(QStringLiteral("Viewpoints"));
    w.writeAttribute(QStringLiteral("Guid"), QUuid::createUuid().toString(QUuid::WithoutBraces));
    w.writeTextElement(QStringLiteral("Viewpoint"), viewpointFile);
    w.writeEndElement();

    w.writeEndElement(); // Markup
    w.writeEndDocument();
    return ba;
}

void writeVec3Xml(QXmlStreamWriter& w, const QString& elemName, const AiVec3d& v)
{
    w.writeStartElement(elemName);
    w.writeTextElement(QStringLiteral("X"), QString::number(v.x, 'g', 10));
    w.writeTextElement(QStringLiteral("Y"), QString::number(v.y, 'g', 10));
    w.writeTextElement(QStringLiteral("Z"), QString::number(v.z, 'g', 10));
    w.writeEndElement();
}

QByteArray buildViewpointXml(const AiBcfTopic& topic, const QString& vpGuid)
{
    QByteArray ba;
    QXmlStreamWriter w(&ba);
    w.setAutoFormatting(true);
    w.writeStartDocument(QStringLiteral("1.0"));
    w.writeStartElement(QStringLiteral("VisualizationInfo"));
    w.writeAttribute(QStringLiteral("Guid"), vpGuid);

    if (!topic.ifcGlobalId.trimmed().isEmpty()) {
        w.writeStartElement(QStringLiteral("Components"));
        w.writeStartElement(QStringLiteral("Selection"));
        w.writeStartElement(QStringLiteral("Component"));
        w.writeAttribute(QStringLiteral("IfcGuid"), topic.ifcGlobalId.trimmed());
        w.writeEndElement();
        w.writeEndElement();
        w.writeEndElement();
    }

    w.writeStartElement(QStringLiteral("PerspectiveCamera"));
    writeVec3Xml(w, QStringLiteral("CameraViewPoint"), topic.cameraPositionMeters);
    writeVec3Xml(w, QStringLiteral("CameraDirection"), topic.cameraDirection);
    writeVec3Xml(w, QStringLiteral("CameraUpVector"), topic.cameraUpVector);
    w.writeTextElement(QStringLiteral("FieldOfView"), QStringLiteral("60.0"));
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

    for (const AiInfoRequirementRule& rule : rules) {
        const QString kind = rule.ruleKind.trimmed().toLower();
        if (!supportedRuleKinds().contains(kind)) {
            report.unhandledRuleCount++;
            report.unhandledRuleIds.append(rule.ruleId);
            report.unhandledRuleReasons.append(
                QStringLiteral("Unsupported rule_kind '%1' for rule '%2'.").arg(rule.ruleKind, rule.ruleId));
            continue;
        }

        report.evaluatedRuleCount++;
        const QString targetCls = rule.targetIfcClass.trimmed().toUpper();

        for (const AiIfcIndexedElement& el : index.elements()) {
            if (!targetCls.isEmpty() && el.ifcClass.toUpper() != targetCls) {
                continue;
            }
            const QMap<QString, QString> props = el.effectiveProperties();

            if (kind == QLatin1String("required_property")) {
                if (props.value(rule.propertyName).trimmed().isEmpty()) {
                    report.findings.append(AiInfoRequirementFinding{
                        rule.ruleId,
                        el.address.globalId,
                        el.name,
                        el.ifcClass,
                        rule.severity,
                        QStringLiteral("Missing required property '%1' on %2 (%3).")
                            .arg(rule.propertyName, el.ifcClass, el.address.globalId),
                        el.worldOriginMeters
                    });
                }
            } else if (kind == QLatin1String("property_regex")) {
                const QString actual = props.value(rule.propertyName).trimmed();
                const QRegularExpression rx(rule.expectedPattern);
                if (actual.isEmpty() || !rx.match(actual).hasMatch()) {
                    report.findings.append(AiInfoRequirementFinding{
                        rule.ruleId,
                        el.address.globalId,
                        el.name,
                        el.ifcClass,
                        rule.severity,
                        QStringLiteral("Property '%1'='%2' does not match '%3'.")
                            .arg(rule.propertyName, actual, rule.expectedPattern),
                        el.worldOriginMeters
                    });
                }
            } else if (kind == QLatin1String("min_quantity")) {
                const QString qName = rule.propertyName.trimmed().toLower();
                double actual = 0.0;
                if (qName == QLatin1String("length_m")) actual = el.lengthM;
                else if (qName == QLatin1String("area_m2")) actual = el.areaM2;
                else if (qName == QLatin1String("volume_m3")) actual = el.volumeM3;
                else if (qName == QLatin1String("weight_kg")) actual = el.weightKg;
                if (actual < rule.minQuantity) {
                    report.findings.append(AiInfoRequirementFinding{
                        rule.ruleId,
                        el.address.globalId,
                        el.name,
                        el.ifcClass,
                        rule.severity,
                        QStringLiteral("Quantity '%1' (%2) is below required minimum %3.")
                            .arg(rule.propertyName)
                            .arg(actual)
                            .arg(rule.minQuantity),
                        el.worldOriginMeters
                    });
                }
            }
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
    if (topics.isEmpty()) {
        res.ok = false;
        res.errorMessage = QStringLiteral("Cannot export empty BCF topic list.");
        return res;
    }

    QList<QPair<QString, QByteArray>> entries;
    entries.append(qMakePair(QStringLiteral("bcf.version"), buildVersionXml(res.bcfVersion)));

    for (AiBcfTopic t : topics) {
        if (t.topicGuid.trimmed().isEmpty()) {
            t.topicGuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        }
        const QString vpFile = QStringLiteral("viewpoint.bcfv");
        const QString vpGuid = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString markupPart = t.topicGuid + QLatin1Char('/') + QStringLiteral("markup.bcf");
        const QString vpPart = t.topicGuid + QLatin1Char('/') + vpFile;
        entries.append(qMakePair(markupPart, buildMarkupXml(t, vpFile)));
        entries.append(qMakePair(vpPart, buildViewpointXml(t, vpGuid)));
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
