#include "twin/AiTwinDomainPack.h"
#include "twin/AiBuildingIr.h"

#include <QJsonArray>
#include <QSet>

#include <cmath>

namespace {

QString normDomain(const QString &s)
{
    return s.trimmed().toLower();
}

void collectNumericParameterDeltas(const AiBuildingIr &before,
                                 const AiBuildingIr &after,
                                 QList<AiDerivedDelta> &out)
{
    QSet<QString> existingKeys;
    for (const AiDerivedDelta &d : out) {
        existingKeys.insert(QStringLiteral("%1|%2").arg(d.kind, d.id));
    }

    auto readParamNumber = [](const QJsonValue &val, double &numOut, QString &unitOut) -> bool {
        if (val.isDouble()) {
            numOut = val.toDouble();
            return std::isfinite(numOut);
        }
        if (val.isObject()) {
            const QJsonObject obj = val.toObject();
            const QJsonValue v = obj.value(QStringLiteral("value"));
            if (v.isDouble()) {
                numOut = v.toDouble();
                unitOut = obj.value(QStringLiteral("unit")).toString().trimmed();
                return std::isfinite(numOut);
            }
        }
        return false;
    };

    const QStringList keys = before.parameters.keys();
    for (const QString &k : keys) {
        if (!after.parameters.contains(k)) {
            continue;
        }
        double ov = 0.0;
        double nv = 0.0;
        QString oldUnit;
        QString newUnit;
        if (!readParamNumber(before.parameters.value(k), ov, oldUnit) ||
            !readParamNumber(after.parameters.value(k), nv, newUnit)) {
            continue;
        }
        if (std::abs(ov - nv) <= 1e-6) {
            continue;
        }
        const QString id = QStringLiteral("param:%1").arg(k);
        const QString uniq = QStringLiteral("parameter|%1").arg(id);
        if (existingKeys.contains(uniq)) {
            continue;
        }
        existingKeys.insert(uniq);
        QString unit = !newUnit.isEmpty() ? newUnit : oldUnit;
        if (unit.isEmpty()) {
            if (k.endsWith(QStringLiteral("_mm"))) unit = QStringLiteral("mm");
            else if (k.endsWith(QStringLiteral("_m2"))) unit = QStringLiteral("m2");
            else if (k.endsWith(QStringLiteral("_kw"))) unit = QStringLiteral("kW");
            else if (k.endsWith(QStringLiteral("_kg"))) unit = QStringLiteral("kg");
        }
        out.append(AiDerivedDelta{
            QStringLiteral("parameter"),
            id,
            std::round(ov * 1000.0) / 1000.0,
            std::round(nv * 1000.0) / 1000.0,
            unit
        });
    }
}

class AiAecBuildingDomainPack final : public IAiTwinDomainPack
{
public:
    QString domainId() const override
    {
        return QStringLiteral("aec_building_v1");
    }

    QString displayName() const override
    {
        return QStringLiteral("AEC Architecture & Building Pack");
    }

    QStringList aliases() const override
    {
        return {QStringLiteral("aec"), QStringLiteral("building")};
    }

    void validateDomain(const AiBuildingIr &ir, AiIrValidationReport &report) const override
    {
        ir.runAecDomainValidation(report);
    }

    QJsonObject buildDomainSummary(const AiBuildingIr &ir) const override
    {
        const double totalArea = ir.project.hasTotalAreaM2 ? ir.project.totalAreaM2 : ir.totalDeclaredRoomAreaM2();
        return QJsonObject{
            {QStringLiteral("domain"), domainId()},
            {QStringLiteral("levels"), static_cast<int>(ir.levels.size())},
            {QStringLiteral("walls"), static_cast<int>(ir.walls.size())},
            {QStringLiteral("openings"), static_cast<int>(ir.openings.size())},
            {QStringLiteral("shafts"), static_cast<int>(ir.shafts.size())},
            {QStringLiteral("rooms"), static_cast<int>(ir.rooms.size())},
            {QStringLiteral("total_area_m2"), std::round(totalArea * 1000.0) / 1000.0}
        };
    }

    void collectDerivedDeltas(const AiBuildingIr &before,
                              const AiBuildingIr &after,
                              QList<AiDerivedDelta> &out) const override
    {
        collectNumericParameterDeltas(before, after, out);
    }
};

class AiGenericDomainPack final : public IAiTwinDomainPack
{
public:
    QString domainId() const override
    {
        return QStringLiteral("generic");
    }

    QString displayName() const override
    {
        return QStringLiteral("Universal Parametrics & Constraints Pack");
    }

    QStringList aliases() const override
    {
        return {
            QStringLiteral("mech_assembly_v1"),
            QStringLiteral("mechanical_v1"),
            QStringLiteral("industrial_v1")
        };
    }

    void validateDomain(const AiBuildingIr &ir, AiIrValidationReport &report) const override
    {
        QSet<QString> nodeIds;
        for (const QJsonValue &val : ir.nodes) {
            const QJsonObject obj = val.toObject();
            const QString id = obj.value(QStringLiteral("id")).toString().trimmed();
            if (!id.isEmpty()) {
                nodeIds.insert(id.toLower());
            }
            static const char *const kPositiveDims[] = {"dx_mm", "dy_mm", "dz_mm", "mass_kg", "diameter_mm"};
            for (const char *key : kPositiveDims) {
                const QJsonValue dv = obj.value(QLatin1String(key));
                if (dv.isDouble() && (!std::isfinite(dv.toDouble()) || dv.toDouble() <= 0.0)) {
                    AiIrValidationIssue issue;
                    issue.severity = QStringLiteral("error");
                    issue.rule = 3;
                    issue.code = QStringLiteral("invalid_node_dimension");
                    issue.elementId = id;
                    issue.message = QStringLiteral("Узел '%1' имеет некорректное значение '%2' = %3.")
                                        .arg(id, QLatin1String(key))
                                        .arg(dv.toDouble());
                    report.errors.append(issue);
                }
            }
        }

        QSet<QString> portIds;
        for (const AiTwinPort3d &p : ir.ports) {
            if (!p.id.trimmed().isEmpty()) portIds.insert(p.id.trimmed().toLower());
        }
        QSet<QString> routeIds;
        for (const AiTwinRoute3d &r : ir.routes3d) {
            if (!r.id.trimmed().isEmpty()) routeIds.insert(r.id.trimmed().toLower());
        }

        for (const QJsonValue &val : ir.constraints) {
            const QJsonObject obj = val.toObject();
            const QString cid = obj.value(QStringLiteral("id")).toString().trimmed();
            const QJsonArray targets = obj.value(QStringLiteral("targets")).toArray();
            for (const QJsonValue &tv : targets) {
                const QString target = tv.toString().trimmed();
                if (target.isEmpty() || target == QLatin1String("*")) {
                    continue;
                }
                const QString lower = target.toLower();
                if (lower.startsWith(QStringLiteral("datum:")) || lower.startsWith(QStringLiteral("param:")) ||
                    lower.startsWith(QStringLiteral("port:")) || lower.startsWith(QStringLiteral("route:"))) {
                    continue;
                }
                if (portIds.contains(lower) || routeIds.contains(lower)) {
                    continue;
                }
                if (!nodeIds.isEmpty() && !nodeIds.contains(lower)) {
                    AiIrValidationIssue issue;
                    issue.severity = QStringLiteral("error");
                    issue.rule = 2;
                    issue.code = QStringLiteral("unknown_constraint_target");
                    issue.elementId = cid;
                    issue.message = QStringLiteral("Ограничение '%1' ссылается на неизвестный узел '%2'.")
                                        .arg(cid, target);
                    report.errors.append(issue);
                }
            }
        }

        if (ir.nodes.isEmpty() && ir.constraints.isEmpty() && ir.parameters.isEmpty()) {
            AiIrValidationIssue warn;
            warn.severity = QStringLiteral("warning");
            warn.rule = 1;
            warn.code = QStringLiteral("empty_domain_model");
            warn.elementId = ir.project.code;
            warn.message = QStringLiteral("Цифровой двойник домена '%1' не содержит узлов, параметров или ограничений.")
                               .arg(ir.effectiveDomain());
            report.warnings.append(warn);
        }
    }

    QJsonObject buildDomainSummary(const AiBuildingIr &ir) const override
    {
        return QJsonObject{
            {QStringLiteral("domain"), ir.effectiveDomain()},
            {QStringLiteral("nodes"), ir.nodes.size()},
            {QStringLiteral("constraints"), ir.constraints.size()},
            {QStringLiteral("parameters"), ir.parameters.size()},
            {QStringLiteral("artifacts"), static_cast<int>(ir.artifacts.size())}
        };
    }

    void collectDerivedDeltas(const AiBuildingIr &before,
                              const AiBuildingIr &after,
                              QList<AiDerivedDelta> &out) const override
    {
        collectNumericParameterDeltas(before, after, out);
    }
};

} // namespace

QJsonObject AiDerivedDelta::toJson() const
{
    return QJsonObject{
        {QStringLiteral("kind"), kind},
        {QStringLiteral("id"), id},
        {QStringLiteral("from"), fromValue},
        {QStringLiteral("to"), toValue},
        {QStringLiteral("unit"), unit}
    };
}

bool IAiTwinDomainPack::supportsDomain(const QString &domain) const
{
    const QString key = normDomain(domain);
    if (key.isEmpty()) {
        return false;
    }
    if (normDomain(domainId()) == key) {
        return true;
    }
    for (const QString &alias : aliases()) {
        if (normDomain(alias) == key) {
            return true;
        }
    }
    return false;
}

AiTwinDomainRegistry &AiTwinDomainRegistry::instance()
{
    static AiTwinDomainRegistry registry;
    return registry;
}

AiTwinDomainRegistry::AiTwinDomainRegistry()
{
    registerPack(std::make_shared<AiAecBuildingDomainPack>());
    registerPack(std::make_shared<AiGenericDomainPack>());
}

void AiTwinDomainRegistry::registerPack(const std::shared_ptr<const IAiTwinDomainPack> &pack)
{
    if (!pack) {
        return;
    }
    const QString key = normDomain(pack->domainId());
    for (int i = 0; i < mPacks.size(); ++i) {
        if (normDomain(mPacks[i]->domainId()) == key) {
            mPacks[i] = pack;
            return;
        }
    }
    mPacks.append(pack);
}

const IAiTwinDomainPack *AiTwinDomainRegistry::findPack(const QString &domain) const
{
    const QString key = normDomain(domain);
    for (const auto &pack : mPacks) {
        if (pack && pack->supportsDomain(key)) {
            return pack.get();
        }
    }
    return nullptr;
}

QStringList AiTwinDomainRegistry::registeredDomains() const
{
    QStringList result;
    for (const auto &pack : mPacks) {
        if (pack) {
            result.append(pack->domainId());
        }
    }
    return result;
}
