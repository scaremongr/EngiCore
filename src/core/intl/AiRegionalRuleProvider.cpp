#include "intl/AiRegionalRuleProvider.h"
#include "AiCadOfficeEngine.h"
#include "AiDeliverableEngine.h"

#include <QSet>

AiAuditRuleProfile AiAuditRuleProfile::neutralDefault()
{
    AiAuditRuleProfile p;
    p.profileId = QStringLiteral("neutral_iso");
    p.regionCode = QStringLiteral("neutral");
    p.maxBookletFileSizeMb = 0.0;
    p.requireIulSheet = false;
    p.requiredStampFields = {
        QStringLiteral("document_code"),
        QStringLiteral("drawing_title")
    };
    p.boqColumns = {
        QStringLiteral("Item"),
        QStringLiteral("Description"),
        QStringLiteral("Unit"),
        QStringLiteral("Qty")
    };
    p.mepVelocityLimitsMs.insert(QStringLiteral("water_pipe"), 2.0);
    p.mepVelocityLimitsMs.insert(QStringLiteral("air_duct"), 8.0);
    p.supportedTemplates = {
        QStringLiteral("generic_report"),
        QStringLiteral("generic_boq")
    };
    return p;
}

AiAuditRuleProfile AiAuditRuleProfile::russianGost783()
{
    AiAuditRuleProfile p;
    p.profileId = QStringLiteral("ru_gost_783");
    p.regionCode = QStringLiteral("RU");
    p.maxBookletFileSizeMb = 80.0;
    p.requireIulSheet = true;
    p.requiredStampFields = {
        QStringLiteral("document_code"),
        QStringLiteral("project_name"),
        QStringLiteral("organization"),
        QStringLiteral("chief_engineer")
    };
    p.boqColumns = {
        QStringLiteral("Поз."),
        QStringLiteral("Наименование"),
        QStringLiteral("Обозначение"),
        QStringLiteral("Ед. изм."),
        QStringLiteral("Кол."),
        QStringLiteral("Масса")
    };
    p.mepVelocityLimitsMs.insert(QStringLiteral("water_pipe"), 1.5);
    p.mepVelocityLimitsMs.insert(QStringLiteral("air_duct"), 6.0);
    p.supportedTemplates = {
        QStringLiteral("gost_form5_6"),
        QStringLiteral("gost_21_110_spec"),
        QStringLiteral("iul_gost_2_051"),
        QStringLiteral("expertise_response_783")
    };
    return p;
}

QJsonObject AiRuleFinding::toJson() const
{
    QJsonObject o;
    o.insert(QStringLiteral("rule_id"), ruleId);
    o.insert(QStringLiteral("severity"), severity);
    o.insert(QStringLiteral("message"), message);
    o.insert(QStringLiteral("profile_id"), profileId);
    return o;
}

QJsonObject AiPackageRuleReport::toJson() const
{
    QJsonArray fArr;
    for (const AiRuleFinding& f : findings) {
        fArr.append(f.toJson());
    }
    QJsonObject o;
    o.insert(QStringLiteral("ok"), ok);
    o.insert(QStringLiteral("profile_id"), profileId);
    o.insert(QStringLiteral("region_code"), regionCode);
    o.insert(QStringLiteral("findings"), fArr);
    o.insert(QStringLiteral("executed_checks"), QJsonArray::fromStringList(executedChecks));
    return o;
}

AiPackageRuleReport AiNeutralRuleEngine::evaluatePackageRules(const AiAuditRuleProfile& profile,
                                                                const QJsonObject& packageInput)
{
    AiPackageRuleReport report;
    report.profileId = profile.profileId;
    report.regionCode = profile.regionCode;

    auto addFinding = [&](const QString& ruleId, const QString& severity, const QString& message) {
        AiRuleFinding f;
        f.ruleId = ruleId;
        f.severity = severity;
        f.message = message;
        f.profileId = profile.profileId;
        report.findings.append(f);
        if (severity == QStringLiteral("error")) {
            report.ok = false;
        }
    };

    // 1. Stamp fields check
    report.executedChecks.append(QStringLiteral("stamp_fields"));
    const QJsonObject stampObj = packageInput.value(QStringLiteral("stamp_fields")).toObject();
    for (const QString& reqField : profile.requiredStampFields) {
        if (stampObj.value(reqField).toVariant().toString().trimmed().isEmpty()) {
            addFinding(QStringLiteral("stamp.missing_field"),
                       QStringLiteral("error"),
                       QStringLiteral("Missing required stamp field '%1' for profile '%2'")
                           .arg(reqField, profile.profileId));
        }
    }

    // 2. Booklet size cap (if profile sets one)
    if (profile.maxBookletFileSizeMb > 0.0 && packageInput.contains(QStringLiteral("booklet_size_mb"))) {
        report.executedChecks.append(QStringLiteral("booklet_size_mb"));
        const double sizeMb = packageInput.value(QStringLiteral("booklet_size_mb")).toDouble(0.0);
        if (sizeMb > profile.maxBookletFileSizeMb) {
            addFinding(QStringLiteral("booklet.max_size_exceeded"),
                       QStringLiteral("error"),
                       QStringLiteral("Booklet size %1 MB exceeds limit %2 MB (%3)")
                           .arg(sizeMb, 0, 'f', 1)
                           .arg(profile.maxBookletFileSizeMb, 0, 'f', 1)
                           .arg(profile.profileId));
        }
    }

    // 3. IUL presence requirement
    if (profile.requireIulSheet) {
        report.executedChecks.append(QStringLiteral("iul_sheet"));
        if (!packageInput.value(QStringLiteral("has_iul_sheet")).toBool(false)) {
            addFinding(QStringLiteral("deliverable.missing_iul"),
                       QStringLiteral("error"),
                       QStringLiteral("Regional profile '%1' requires GOST 2.051 IUL sheet").arg(profile.profileId));
        }
    }

    // 4. BOQ columns check
    if (packageInput.contains(QStringLiteral("boq_columns"))) {
        report.executedChecks.append(QStringLiteral("boq_columns"));
        QSet<QString> presentCols;
        for (const QJsonValue& cv : packageInput.value(QStringLiteral("boq_columns")).toArray()) {
            presentCols.insert(cv.toString().trimmed().toLower());
        }
        for (const QString& reqCol : profile.boqColumns) {
            if (!presentCols.contains(reqCol.trimmed().toLower())) {
                addFinding(QStringLiteral("boq.missing_column"),
                           QStringLiteral("error"),
                           QStringLiteral("Missing required BOQ column '%1' for profile '%2'")
                               .arg(reqCol, profile.profileId));
            }
        }
    }

    // 5. MEP velocity limits check
    if (packageInput.contains(QStringLiteral("mep_segments"))) {
        report.executedChecks.append(QStringLiteral("mep_velocities"));
        const QJsonArray segs = packageInput.value(QStringLiteral("mep_segments")).toArray();
        for (int i = 0; i < segs.size(); ++i) {
            const QJsonObject seg = segs.at(i).toObject();
            const QString kind = seg.value(QStringLiteral("kind")).toString().trimmed();
            const double vel = seg.value(QStringLiteral("velocity_ms")).toDouble(0.0);
            if (profile.mepVelocityLimitsMs.contains(kind)) {
                const double limit = profile.mepVelocityLimitsMs.value(kind);
                if (vel > limit) {
                    addFinding(QStringLiteral("mep.velocity_limit_exceeded"),
                               QStringLiteral("error"),
                               QStringLiteral("MEP segment #%1 (%2) velocity %3 m/s exceeds profile limit %4 m/s")
                                   .arg(i)
                                   .arg(kind)
                                   .arg(vel, 0, 'f', 2)
                                   .arg(limit, 0, 'f', 2));
                }
            }
        }
    }

    return report;
}

QString AiRussianDeliverablesToolProvider::providerId() const
{
    return QStringLiteral("intl.ru_deliverables");
}

QStringList AiRussianDeliverablesToolProvider::supportedTemplates() const
{
    return {
        QStringLiteral("gost_form5_6"),
        QStringLiteral("gost_21_110_spec"),
        QStringLiteral("iul_gost_2_051"),
        QStringLiteral("expertise_response_783")
    };
}

QJsonArray AiRussianDeliverablesToolProvider::toolDefinitions() const
{
    auto makeTool = [](const QString& name, const QString& desc, bool readOnly) {
        QJsonObject schema;
        schema.insert(QStringLiteral("type"), QStringLiteral("object"));
        QJsonObject o;
        o.insert(QStringLiteral("name"), name);
        o.insert(QStringLiteral("description"), desc);
        o.insert(QStringLiteral("readOnly"), readOnly);
        o.insert(QStringLiteral("category"), QStringLiteral("ru_deliverables"));
        o.insert(QStringLiteral("inputSchema"), schema);
        return o;
    };

    return QJsonArray{
        makeTool(QStringLiteral("generate_iul_docx"),
                 QStringLiteral("Generate GOST 2.051 / Order 783/pr IUL certification DOCX"), false),
        makeTool(QStringLiteral("assemble_expertise_booklet"),
                 QStringLiteral("Assemble Order 783/pr expertise booklet with IUL and 80 MB check"), false),
        makeTool(QStringLiteral("parse_expertise_remarks"),
                 QStringLiteral("Parse Russian state expertise remarks table into structured list"), true),
        makeTool(QStringLiteral("build_expertise_response_docx"),
                 QStringLiteral("Generate expertise response DOCX table"), false)
    };
}

QSet<QString> AiRussianDeliverablesToolProvider::coreToolNames() const
{
    return {QStringLiteral("generate_iul_docx"), QStringLiteral("assemble_expertise_booklet")};
}

QHash<QString, QSet<QString>> AiRussianDeliverablesToolProvider::toolGroups() const
{
    QHash<QString, QSet<QString>> groups;
    groups.insert(QStringLiteral("ru_deliverables"), {
        QStringLiteral("generate_iul_docx"),
        QStringLiteral("assemble_expertise_booklet"),
        QStringLiteral("parse_expertise_remarks"),
        QStringLiteral("build_expertise_response_docx")
    });
    return groups;
}

QStringList AiRussianDeliverablesToolProvider::extraToolGroupOrder() const
{
    return {QStringLiteral("ru_deliverables")};
}

QHash<QString, QString> AiRussianDeliverablesToolProvider::toolGroupDescriptions() const
{
    QHash<QString, QString> d;
    d.insert(QStringLiteral("ru_deliverables"),
             QStringLiteral("Russian GOST 2.051 IUL & Order 783/pr expertise deliverables"));
    return d;
}

bool AiRussianDeliverablesToolProvider::handlesTool(const QString& toolName) const
{
    return toolName == QLatin1String("generate_iul_docx")
        || toolName == QLatin1String("assemble_expertise_booklet")
        || toolName == QLatin1String("parse_expertise_remarks")
        || toolName == QLatin1String("build_expertise_response_docx");
}

QJsonObject AiRussianDeliverablesToolProvider::executeTool(const QString& toolName,
                                                          const QJsonObject& arguments)
{
    if (toolName == QLatin1String("generate_iul_docx")) {
        return AiDeliverableEngine::generateIulDocx(arguments);
    }
    if (toolName == QLatin1String("assemble_expertise_booklet")) {
        return AiDeliverableEngine::assembleExpertiseBooklet(arguments);
    }
    if (toolName == QLatin1String("parse_expertise_remarks")) {
        return AiCadOfficeEngine::parseExpertiseRemarks(arguments);
    }
    if (toolName == QLatin1String("build_expertise_response_docx")) {
        return AiCadOfficeEngine::buildExpertiseResponseDocx(arguments);
    }
    return QJsonObject{
        {QStringLiteral("ok"), false},
        {QStringLiteral("error"), QStringLiteral("Unsupported tool '%1' in %2").arg(toolName, providerId())}
    };
}
