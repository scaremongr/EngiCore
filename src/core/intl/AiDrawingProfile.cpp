#include "intl/AiDrawingProfile.h"
#include "AiWordProEngine.h"

#include <QJsonArray>
#include <QJsonValue>

namespace {

void registerDefaultAliases(QMap<QString, QStringList>& map,
                            const QString& canonical,
                            const QStringList& aliases)
{
    QStringList list;
    list.append(canonical);
    for (const QString& a : aliases) {
        if (!list.contains(a, Qt::CaseInsensitive)) {
            list.append(a);
        }
    }
    map.insert(canonical, list);
}

QString firstNonEmptyAliasValue(const QJsonObject& args,
                                const QJsonObject& nestedStamp,
                                const QStringList& aliases,
                                QString* matchedKeyOut)
{
    for (const QString& key : aliases) {
        auto checkObj = [&](const QJsonObject& o) -> QString {
            if (!o.contains(key)) {
                return {};
            }
            const QJsonValue v = o.value(key);
            if (v.isNull() || v.isUndefined() || v.isObject() || v.isArray()) {
                return {};
            }
            return v.toVariant().toString().trimmed();
        };

        QString val = checkObj(nestedStamp);
        if (val.isEmpty()) {
            val = checkObj(args);
        }
        if (!val.isEmpty()) {
            if (matchedKeyOut) {
                *matchedKeyOut = key;
            }
            return val;
        }
    }
    return {};
}

} // namespace

AiDrawingStandardProfile AiDrawingStandardProfile::gostSpdsDefault()
{
    AiDrawingStandardProfile p;
    p.profileId = QStringLiteral("gost_spds_2020");
    p.marginLeftMm = 20.0;
    p.marginRightMm = 5.0;
    p.marginTopMm = 5.0;
    p.marginBottomMm = 5.0;

    p.layerMap.insert(QStringLiteral("stamp_thick"), QStringLiteral("СПДС_Штамп"));
    p.layerMap.insert(QStringLiteral("stamp_thin"), QStringLiteral("СПДС_Штамп_Тонкие"));
    p.layerMap.insert(QStringLiteral("viewport"), QStringLiteral("СПДС_ВидовыеЭкраны"));
    p.layerMap.insert(QStringLiteral("table"), QStringLiteral("СПДС_Таблицы"));

    p.standardScales = {1.0, 2.0, 5.0, 10.0, 20.0, 25.0, 50.0, 100.0, 200.0, 500.0, 1000.0};

    p.paperFormats.insert(QStringLiteral("A4"), QSizeF(210.0, 297.0));
    p.paperFormats.insert(QStringLiteral("A3"), QSizeF(420.0, 297.0));
    p.paperFormats.insert(QStringLiteral("A2"), QSizeF(594.0, 420.0));
    p.paperFormats.insert(QStringLiteral("A1"), QSizeF(841.0, 594.0));
    p.paperFormats.insert(QStringLiteral("A0"), QSizeF(1189.0, 841.0));

    p.textStyleName = QStringLiteral("GOST_2304");

    p.hatchPresets.insert(QStringLiteral("concrete"), QStringLiteral("AR-CONC"));
    p.hatchPresets.insert(QStringLiteral("reinforced_concrete"), QStringLiteral("ANSI31"));
    p.hatchPresets.insert(QStringLiteral("brick"), QStringLiteral("ANSI31"));
    p.hatchPresets.insert(QStringLiteral("metal"), QStringLiteral("ANSI31"));
    p.hatchPresets.insert(QStringLiteral("insulation"), QStringLiteral("HONEY"));
    p.hatchPresets.insert(QStringLiteral("earth"), QStringLiteral("EARTH"));

    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("document_code"),
                           {QStringLiteral("code"), QStringLiteral("cipher"), QStringLiteral("шифр"), QStringLiteral("ШИФР")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("project_name"),
                           {QStringLiteral("project_name"), QStringLiteral("object_name"), QStringLiteral("объект"), QStringLiteral("ОБЪЕКТ")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("building_name"),
                           {QStringLiteral("building_name"), QStringLiteral("complex_name"), QStringLiteral("здание"), QStringLiteral("ЗДАНИЕ"), QStringLiteral("name_top")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("drawing_title"),
                           {QStringLiteral("drawing_title"), QStringLiteral("title"), QStringLiteral("name"), QStringLiteral("name_bottom"), QStringLiteral("наименование"), QStringLiteral("НАИМ")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("stage"),
                           {QStringLiteral("stage"), QStringLiteral("стадия"), QStringLiteral("СТАДИЯ")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("section"),
                           {QStringLiteral("section"), QStringLiteral("раздел")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("sheet_number"),
                           {QStringLiteral("sheet"), QStringLiteral("sheet_number"), QStringLiteral("лист"), QStringLiteral("ЛИСТ")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("total_sheets"),
                           {QStringLiteral("total_sheets"), QStringLiteral("sheets_total"), QStringLiteral("листов"), QStringLiteral("ЛИСТОВ")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("organization"),
                           {QStringLiteral("organization"), QStringLiteral("company"), QStringLiteral("организация"), QStringLiteral("ОРГАНИЗАЦИЯ")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("developer"),
                           {QStringLiteral("developer"), QStringLiteral("author"), QStringLiteral("разраб"), QStringLiteral("РАЗРАБ")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("checker"),
                           {QStringLiteral("checker"), QStringLiteral("checked_by"), QStringLiteral("пров"), QStringLiteral("ПРОВ")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("chief_engineer"),
                           {QStringLiteral("gip"), QStringLiteral("chief_engineer"), QStringLiteral("гип"), QStringLiteral("ГИП")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("norm_control"),
                           {QStringLiteral("norm_control"), QStringLiteral("n_kontr"), QStringLiteral("нконтр"), QStringLiteral("НКОНТР")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("approver"),
                           {QStringLiteral("approver"), QStringLiteral("approved_by"), QStringLiteral("утв")});
    registerDefaultAliases(p.stampFieldAliases, QStringLiteral("issue_date"),
                           {QStringLiteral("issue_date"), QStringLiteral("date"), QStringLiteral("дата"), QStringLiteral("ДАТА")});

    return p;
}

bool AiDrawingStandardProfile::fromJson(const QJsonObject& obj, AiDrawingStandardProfile& out, QString* errOut)
{
    AiDrawingStandardProfile p = gostSpdsDefault();
    if (obj.isEmpty()) {
        out = p;
        return true;
    }

    const QString pid = obj.value(QStringLiteral("profile_id")).toString().trimmed();
    if (!pid.isEmpty()) {
        p.profileId = pid;
    }
    if (obj.contains(QStringLiteral("organization_name"))) {
        p.organizationName = obj.value(QStringLiteral("organization_name")).toString().trimmed();
    }

    if (obj.value(QStringLiteral("margins_mm")).isObject()) {
        const QJsonObject m = obj.value(QStringLiteral("margins_mm")).toObject();
        if (m.contains(QStringLiteral("left"))) p.marginLeftMm = m.value(QStringLiteral("left")).toDouble(p.marginLeftMm);
        if (m.contains(QStringLiteral("right"))) p.marginRightMm = m.value(QStringLiteral("right")).toDouble(p.marginRightMm);
        if (m.contains(QStringLiteral("top"))) p.marginTopMm = m.value(QStringLiteral("top")).toDouble(p.marginTopMm);
        if (m.contains(QStringLiteral("bottom"))) p.marginBottomMm = m.value(QStringLiteral("bottom")).toDouble(p.marginBottomMm);
        if (p.marginLeftMm < 0 || p.marginRightMm < 0 || p.marginTopMm < 0 || p.marginBottomMm < 0) {
            if (errOut) {
                *errOut = QStringLiteral("Drawing profile margins_mm cannot be negative");
            }
            return false;
        }
    }

    if (obj.value(QStringLiteral("layers")).isObject()) {
        const QJsonObject lyrs = obj.value(QStringLiteral("layers")).toObject();
        for (auto it = lyrs.constBegin(); it != lyrs.constEnd(); ++it) {
            const QString v = it.value().toString().trimmed();
            if (!v.isEmpty()) {
                p.layerMap.insert(it.key(), v);
            }
        }
    }

    if (obj.value(QStringLiteral("scales")).isArray()) {
        QVector<double> customScales;
        for (const QJsonValue& v : obj.value(QStringLiteral("scales")).toArray()) {
            const double s = v.toDouble(0.0);
            if (s <= 0.0) {
                if (errOut) {
                    *errOut = QStringLiteral("Drawing profile scale must be positive");
                }
                return false;
            }
            customScales.append(s);
        }
        if (!customScales.isEmpty()) {
            p.standardScales = customScales;
        }
    }

    if (!obj.value(QStringLiteral("text_style")).toString().trimmed().isEmpty()) {
        p.textStyleName = obj.value(QStringLiteral("text_style")).toString().trimmed();
    }

    if (obj.value(QStringLiteral("hatch_presets")).isObject()) {
        const QJsonObject hp = obj.value(QStringLiteral("hatch_presets")).toObject();
        for (auto it = hp.constBegin(); it != hp.constEnd(); ++it) {
            const QString v = it.value().toString().trimmed();
            if (!v.isEmpty()) {
                p.hatchPresets.insert(it.key(), v);
            }
        }
    }

    if (obj.contains(QStringLiteral("docx_title_prefix"))) {
        p.docxTitlePrefix = obj.value(QStringLiteral("docx_title_prefix")).toString();
    }
    if (obj.contains(QStringLiteral("docx_default_template_path"))) {
        p.docxDefaultTemplatePath = obj.value(QStringLiteral("docx_default_template_path")).toString().trimmed();
    }
    if (obj.contains(QStringLiteral("docx_include_gost_frame"))) {
        p.docxIncludeGostFrame = obj.value(QStringLiteral("docx_include_gost_frame")).toBool(true);
    }

    if (obj.value(QStringLiteral("stamp_field_aliases")).isObject()) {
        const QJsonObject aliasObj = obj.value(QStringLiteral("stamp_field_aliases")).toObject();
        for (auto it = aliasObj.constBegin(); it != aliasObj.constEnd(); ++it) {
            if (!it.value().isArray()) {
                continue;
            }
            QStringList merged;
            for (const QJsonValue& v : it.value().toArray()) {
                const QString a = v.toString().trimmed();
                if (!a.isEmpty() && !merged.contains(a, Qt::CaseInsensitive)) {
                    merged.append(a);
                }
            }
            const QStringList existing = p.stampFieldAliases.value(it.key());
            for (const QString& e : existing) {
                if (!merged.contains(e, Qt::CaseInsensitive)) {
                    merged.append(e);
                }
            }
            if (!merged.contains(it.key(), Qt::CaseInsensitive)) {
                merged.append(it.key());
            }
            p.stampFieldAliases.insert(it.key(), merged);
        }
    }

    out = p;
    return true;
}

QJsonObject AiDrawingStandardProfile::toJson() const
{
    QJsonObject margins;
    margins.insert(QStringLiteral("left"), marginLeftMm);
    margins.insert(QStringLiteral("right"), marginRightMm);
    margins.insert(QStringLiteral("top"), marginTopMm);
    margins.insert(QStringLiteral("bottom"), marginBottomMm);

    QJsonObject lyrs;
    for (auto it = layerMap.constBegin(); it != layerMap.constEnd(); ++it) {
        lyrs.insert(it.key(), it.value());
    }

    QJsonArray scalesArr;
    for (double s : standardScales) {
        scalesArr.append(s);
    }

    QJsonObject hatches;
    for (auto it = hatchPresets.constBegin(); it != hatchPresets.constEnd(); ++it) {
        hatches.insert(it.key(), it.value());
    }

    QJsonObject aliases;
    for (auto it = stampFieldAliases.constBegin(); it != stampFieldAliases.constEnd(); ++it) {
        aliases.insert(it.key(), QJsonArray::fromStringList(it.value()));
    }

    QJsonObject obj;
    obj.insert(QStringLiteral("profile_id"), profileId);
    obj.insert(QStringLiteral("organization_name"), organizationName);
    obj.insert(QStringLiteral("margins_mm"), margins);
    obj.insert(QStringLiteral("layers"), lyrs);
    obj.insert(QStringLiteral("scales"), scalesArr);
    obj.insert(QStringLiteral("text_style"), textStyleName);
    obj.insert(QStringLiteral("hatch_presets"), hatches);
    obj.insert(QStringLiteral("stamp_field_aliases"), aliases);
    obj.insert(QStringLiteral("docx_title_prefix"), docxTitlePrefix);
    obj.insert(QStringLiteral("docx_default_template_path"), docxDefaultTemplatePath);
    obj.insert(QStringLiteral("docx_include_gost_frame"), docxIncludeGostFrame);
    return obj;
}

QJsonObject AiDrawingStandardProfile::resolveCanonicalStampFields(const QJsonObject& args,
                                                                  QStringList* usedAliasesOut) const
{
    const QJsonObject nestedStamp = args.value(QStringLiteral("title_block")).isObject()
        ? args.value(QStringLiteral("title_block")).toObject()
        : args.value(QStringLiteral("stamp")).toObject();

    QJsonObject canonical;
    canonical.insert(QStringLiteral("profile_id"), profileId);

    for (auto it = stampFieldAliases.constBegin(); it != stampFieldAliases.constEnd(); ++it) {
        QString matched;
        QString val = firstNonEmptyAliasValue(args, nestedStamp, it.value(), &matched);
        if (val.isEmpty() && it.key() == QStringLiteral("organization") && !organizationName.isEmpty()) {
            val = organizationName;
            matched = QStringLiteral("standard_profile.organization_name");
        }
        if (!val.isEmpty()) {
            canonical.insert(it.key(), val);
            if (usedAliasesOut && !matched.isEmpty()) {
                usedAliasesOut->append(QStringLiteral("%1<-%2").arg(it.key(), matched));
            }
        }
    }
    return canonical;
}

QJsonObject AiDrawingStandardProfile::applyToDocxBuildArgs(const QJsonObject& args,
                                                           QStringList* usedAliasesOut) const
{
    QJsonObject normalized = args;
    const QJsonObject canonical = resolveCanonicalStampFields(args, usedAliasesOut);

    auto hasAnyKeyWithValue = [&](const QStringList& keys) -> bool {
        for (const QString& k : keys) {
            if (!normalized.value(k).toVariant().toString().trimmed().isEmpty()) {
                return true;
            }
        }
        return false;
    };

    auto mapCanonical = [&](const QString& canonicalKey,
                            const QString& docxKey,
                            const QStringList& existingAliases = {}) {
        const QString val = canonical.value(canonicalKey).toString().trimmed();
        if (val.isEmpty()) {
            return;
        }
        if (hasAnyKeyWithValue(existingAliases.isEmpty() ? QStringList{docxKey} : existingAliases)) {
            return;
        }
        normalized.insert(docxKey, val);
    };

    mapCanonical(QStringLiteral("document_code"), QStringLiteral("code"),
                 {QStringLiteral("code"), QStringLiteral("cipher"), QStringLiteral("doc_code")});
    mapCanonical(QStringLiteral("project_name"), QStringLiteral("project_name"),
                 {QStringLiteral("project_name"), QStringLiteral("object_name")});
    mapCanonical(QStringLiteral("organization"), QStringLiteral("organization"));
    mapCanonical(QStringLiteral("stage"), QStringLiteral("stage"));
    mapCanonical(QStringLiteral("section"), QStringLiteral("section"));
    mapCanonical(QStringLiteral("developer"), QStringLiteral("developer"));
    mapCanonical(QStringLiteral("checker"), QStringLiteral("checker"));
    mapCanonical(QStringLiteral("chief_engineer"), QStringLiteral("gip"));
    mapCanonical(QStringLiteral("norm_control"), QStringLiteral("norm_control"));
    mapCanonical(QStringLiteral("approver"), QStringLiteral("approver"));
    mapCanonical(QStringLiteral("drawing_title"), QStringLiteral("title"),
                 {QStringLiteral("title"), QStringLiteral("name")});

    if (!docxTitlePrefix.isEmpty()) {
        const QString curTitle = normalized.value(QStringLiteral("title")).toString().trimmed();
        if (!curTitle.isEmpty() && !curTitle.startsWith(docxTitlePrefix)) {
            normalized.insert(QStringLiteral("title"), docxTitlePrefix + curTitle);
        }
    }
    if (!docxDefaultTemplatePath.isEmpty() && normalized.value(QStringLiteral("template_path")).toString().trimmed().isEmpty()) {
        normalized.insert(QStringLiteral("template_path"), docxDefaultTemplatePath);
    }

    const bool hasAnyFrameKey =
        (normalized.contains(QStringLiteral("include_gost_frame")) && !normalized.value(QStringLiteral("include_gost_frame")).isNull() && !normalized.value(QStringLiteral("include_gost_frame")).isUndefined())
        || (normalized.contains(QStringLiteral("with_frame")) && !normalized.value(QStringLiteral("with_frame")).isNull() && !normalized.value(QStringLiteral("with_frame")).isUndefined())
        || (normalized.contains(QStringLiteral("gost_frame")) && !normalized.value(QStringLiteral("gost_frame")).isNull() && !normalized.value(QStringLiteral("gost_frame")).isUndefined());
    if (!hasAnyFrameKey) {
        normalized.insert(QStringLiteral("include_gost_frame"), docxIncludeGostFrame);
    }

    return normalized;
}

QJsonObject AiDrawingStandardProfile::extractCanonicalStampFieldsFromDocx(const QString& docxPath, QString* errOut)
{
    const QJsonObject inspectRes = AiWordProEngine::inspectWordStructure(QJsonObject{
        {QStringLiteral("file_path"), docxPath}
    });
    if (!inspectRes.value(QStringLiteral("ok")).toBool()) {
        if (errOut) {
            *errOut = inspectRes.value(QStringLiteral("error")).toString();
        }
        return {};
    }

    const QJsonObject result = inspectRes.value(QStringLiteral("result")).toObject();
    const QJsonObject props = result.value(QStringLiteral("doc_properties")).toObject();

    QJsonObject canonical;
    auto pull = [&](const QString& propName, const QString& canonicalKey) {
        const QString val = props.value(propName).toString().trimmed();
        if (!val.isEmpty()) {
            canonical.insert(canonicalKey, val);
        }
    };

    pull(QStringLiteral("AiProfileId"), QStringLiteral("profile_id"));
    pull(QStringLiteral("DocumentCode"), QStringLiteral("document_code"));
    pull(QStringLiteral("ProjectName"), QStringLiteral("project_name"));
    pull(QStringLiteral("Organization"), QStringLiteral("organization"));
    pull(QStringLiteral("Stage"), QStringLiteral("stage"));
    pull(QStringLiteral("Section"), QStringLiteral("section"));
    pull(QStringLiteral("Developer"), QStringLiteral("developer"));
    pull(QStringLiteral("Checker"), QStringLiteral("checker"));
    pull(QStringLiteral("ChiefEngineer"), QStringLiteral("chief_engineer"));
    pull(QStringLiteral("NormControl"), QStringLiteral("norm_control"));
    pull(QStringLiteral("Approver"), QStringLiteral("approver"));
    pull(QStringLiteral("DrawingTitle"), QStringLiteral("drawing_title"));
    return canonical;
}
