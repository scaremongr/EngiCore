#include "twin/AiProjectTwin.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QMutexLocker>

#include <cmath>
#include <functional>

std::shared_ptr<IAiTwinDomainPack> aiCreateBuiltinAecBuildingDomainPack();

namespace {

constexpr double kTwinEps = 1e-6;

QString normKey(const QString &s)
{
    return s.trimmed().toLower();
}

bool readFiniteDouble(const QJsonValue &v, double &out)
{
    if (!v.isDouble()) {
        return false;
    }
    const double d = v.toDouble();
    if (!std::isfinite(d)) {
        return false;
    }
    out = d;
    return true;
}

QStringList readStringList(const QJsonArray &arr)
{
    QStringList out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        if (v.isString()) {
            const QString s = v.toString().trimmed();
            if (!s.isEmpty()) {
                out.append(s);
            }
        }
    }
    return out;
}

bool isValidUniversalDependsToken(const QString &dep,
                                  const QSet<QString> &artifactIds,
                                  const QSet<QString> &nodeIds,
                                  const QSet<QString> &datumIds,
                                  const QSet<QString> &domainIds)
{
    const QString k = normKey(dep);
    if (k.isEmpty()) return false;
    if (artifactIds.contains(k) || nodeIds.contains(k) ||
        datumIds.contains(k) || domainIds.contains(k)) {
        return true;
    }

    static const QSet<QString> kScopeTokens = {
        QStringLiteral("twin"),
        QStringLiteral("project"),
        QStringLiteral("parameters"),
        QStringLiteral("datums"),
        QStringLiteral("datums.x"),
        QStringLiteral("datums.y"),
        QStringLiteral("datums.z"),
        QStringLiteral("nodes"),
        QStringLiteral("constraints"),
        QStringLiteral("domain_data"),
        QStringLiteral("artifacts")
    };
    if (kScopeTokens.contains(k)) {
        return true;
    }

    const qsizetype colon = k.indexOf(QLatin1Char(':'));
    if (colon > 0 && colon + 1 < k.size()) {
        return true;
    }
    return false;
}

} // namespace

QJsonObject AiTwinProjectMeta::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("code"), code},
        {QStringLiteral("name"), name},
        {QStringLiteral("stage"), stage},
        {QStringLiteral("units"), units},
        {QStringLiteral("standards_profile"), standardsProfile}
    };
    if (!metrics.isEmpty()) {
        obj.insert(QStringLiteral("metrics"), metrics);
    }
    return obj;
}

bool AiTwinProjectMeta::fromJson(const QJsonObject &obj, AiTwinProjectMeta &out, QString *errOut)
{
    if (obj.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Объект 'project' пуст.");
        return false;
    }
    AiTwinProjectMeta m;
    m.code = obj.value(QStringLiteral("code")).toString().trimmed();
    m.name = obj.value(QStringLiteral("name")).toString().trimmed();
    m.stage = obj.value(QStringLiteral("stage")).toString().trimmed();
    const QString u = obj.value(QStringLiteral("units")).toString().trimmed();
    m.units = u.isEmpty() ? QStringLiteral("mm") : u;
    const QString prof = obj.value(QStringLiteral("standards_profile")).toString().trimmed();
    m.standardsProfile = prof.isEmpty() ? QStringLiteral("RU_GOST") : prof;

    if (obj.contains(QStringLiteral("metrics"))) {
        if (!obj.value(QStringLiteral("metrics")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'project.metrics' должно быть объектом.");
            return false;
        }
        m.metrics = obj.value(QStringLiteral("metrics")).toObject();
    }
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString &k = it.key();
        if (k != QLatin1String("code") &&
            k != QLatin1String("name") &&
            k != QLatin1String("stage") &&
            k != QLatin1String("units") &&
            k != QLatin1String("standards_profile") &&
            k != QLatin1String("metrics") &&
            !m.metrics.contains(k)) {
            m.metrics.insert(k, it.value());
        }
    }
    out = m;
    return true;
}

QJsonObject AiTwinParameter::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("value"), value}
    };
    if (!unit.isEmpty()) obj.insert(QStringLiteral("unit"), unit);
    if (!formula.isEmpty()) obj.insert(QStringLiteral("formula"), formula);
    if (!description.isEmpty()) obj.insert(QStringLiteral("description"), description);
    return obj;
}

bool AiTwinParameter::fromJson(const QString &paramName,
                               const QJsonObject &obj,
                               AiTwinParameter &out,
                               QString *errOut)
{
    if (paramName.trimmed().isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Имя параметра не может быть пустым.");
        return false;
    }
    if (!obj.contains(QStringLiteral("value"))) {
        if (errOut) *errOut = QStringLiteral("Параметр '%1' должен содержать поле 'value'.").arg(paramName);
        return false;
    }
    AiTwinParameter p;
    p.name = paramName.trimmed();
    p.value = obj.value(QStringLiteral("value"));
    p.unit = obj.value(QStringLiteral("unit")).toString().trimmed();
    p.formula = obj.value(QStringLiteral("formula")).toString().trimmed();
    p.description = obj.value(QStringLiteral("description")).toString().trimmed();
    out = p;
    return true;
}

QJsonObject AiDatumAxis::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("coord_mm"), coordMm}
    };
    if (!name.isEmpty()) obj.insert(QStringLiteral("name"), name);
    if (!meta.isEmpty()) obj.insert(QStringLiteral("meta"), meta);
    return obj;
}

bool AiDatumAxis::fromJson(const QJsonObject &obj, AiDatumAxis &out, QString *errOut)
{
    AiDatumAxis ax;
    ax.id = obj.value(QStringLiteral("id")).toString().trimmed();
    ax.name = obj.value(QStringLiteral("name")).toString().trimmed();
    const QJsonValue vCoord = obj.contains(QStringLiteral("coord_mm"))
        ? obj.value(QStringLiteral("coord_mm"))
        : obj.value(QStringLiteral("elevation_mm"));
    if (!readFiniteDouble(vCoord, ax.coordMm)) {
        if (errOut) *errOut = QStringLiteral("Опора datums '%1' должна содержать числовое 'coord_mm'.").arg(ax.id);
        return false;
    }
    if (obj.contains(QStringLiteral("meta"))) {
        if (!obj.value(QStringLiteral("meta")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'meta' опоры '%1' должно быть объектом.").arg(ax.id);
            return false;
        }
        ax.meta = obj.value(QStringLiteral("meta")).toObject();
    }
    out = ax;
    return true;
}

namespace {

const AiDatumAxis *findAxisInList(const QList<AiDatumAxis> &axes, const QString &id)
{
    const QString q = id.trimmed();
    for (const AiDatumAxis &a : axes) {
        if (a.id == q) return &a;
    }
    for (const AiDatumAxis &a : axes) {
        if (a.id.compare(q, Qt::CaseInsensitive) == 0) return &a;
    }
    return nullptr;
}

} // namespace

const AiDatumAxis *AiTwinDatums::findX(const QString &id) const
{
    return findAxisInList(x, id);
}

const AiDatumAxis *AiTwinDatums::findY(const QString &id) const
{
    return findAxisInList(y, id);
}

const AiDatumAxis *AiTwinDatums::findZ(const QString &id) const
{
    return findAxisInList(z, id);
}

const AiDatumAxis *AiTwinDatums::findAny(const QString &id) const
{
    if (const AiDatumAxis *ax = findX(id)) return ax;
    if (const AiDatumAxis *ay = findY(id)) return ay;
    return findZ(id);
}

bool AiTwinDatums::resolveXY(const QString &axisX,
                             const QString &axisY,
                             double dxMm,
                             double dyMm,
                             double &outX,
                             double &outY,
                             QString *errOut) const
{
    const AiDatumAxis *ax = findX(axisX);
    if (!ax) {
        if (errOut) *errOut = QStringLiteral("Не найдена опора datums.x '%1'.").arg(axisX);
        return false;
    }
    const AiDatumAxis *ay = findY(axisY);
    if (!ay) {
        if (errOut) *errOut = QStringLiteral("Не найдена опора datums.y '%1'.").arg(axisY);
        return false;
    }
    outX = ax->coordMm + dxMm;
    outY = ay->coordMm + dyMm;
    return true;
}

QJsonObject AiTwinDatums::toJson() const
{
    QJsonArray xArr, yArr, zArr;
    for (const AiDatumAxis &a : x) xArr.append(a.toJson());
    for (const AiDatumAxis &a : y) yArr.append(a.toJson());
    for (const AiDatumAxis &a : z) zArr.append(a.toJson());

    QJsonObject obj{
        {QStringLiteral("x"), xArr},
        {QStringLiteral("y"), yArr}
    };
    if (!zArr.isEmpty()) {
        obj.insert(QStringLiteral("z"), zArr);
    }
    return obj;
}

bool AiTwinDatums::fromJson(const QJsonObject &obj, AiTwinDatums &out, QString *errOut)
{
    if (!obj.value(QStringLiteral("x")).isArray() || !obj.value(QStringLiteral("y")).isArray()) {
        if (errOut) *errOut = QStringLiteral("Объект 'datums' должен содержать массивы 'x' и 'y'.");
        return false;
    }

    auto readList = [&](const QString &key, QList<AiDatumAxis> &dst) -> bool {
        if (!obj.contains(key)) return true;
        if (!obj.value(key).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'datums.%1' должно быть массивом.").arg(key);
            return false;
        }
        const QJsonArray arr = obj.value(key).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (!arr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент datums.%1[%2] должен быть объектом.").arg(key).arg(i);
                return false;
            }
            AiDatumAxis ax;
            if (!AiDatumAxis::fromJson(arr.at(i).toObject(), ax, errOut)) return false;
            dst.append(ax);
        }
        return true;
    };

    AiTwinDatums d;
    if (!readList(QStringLiteral("x"), d.x)) return false;
    if (!readList(QStringLiteral("y"), d.y)) return false;
    if (!readList(QStringLiteral("z"), d.z)) return false;
    out = d;
    return true;
}

QJsonObject AiTwinNode::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind}
    };
    if (!parentId.isEmpty()) obj.insert(QStringLiteral("parent_id"), parentId);
    if (!hostId.isEmpty()) obj.insert(QStringLiteral("host_id"), hostId);
    if (!datumRef.isEmpty()) obj.insert(QStringLiteral("datum_ref"), datumRef);
    if (!props.isEmpty()) obj.insert(QStringLiteral("props"), props);
    if (!material.isEmpty()) obj.insert(QStringLiteral("material"), material);
    if (!layer.isEmpty()) obj.insert(QStringLiteral("layer"), layer);
    return obj;
}

bool AiTwinNode::fromJson(const QJsonObject &obj, AiTwinNode &out, QString *errOut)
{
    AiTwinNode n;
    n.id = obj.value(QStringLiteral("id")).toString().trimmed();
    n.kind = obj.value(QStringLiteral("kind")).toString().trimmed();
    n.parentId = obj.value(QStringLiteral("parent_id")).toString().trimmed();
    n.hostId = obj.value(QStringLiteral("host_id")).toString().trimmed();
    n.datumRef = obj.value(QStringLiteral("datum_ref")).toString().trimmed();
    n.material = obj.value(QStringLiteral("material")).toString().trimmed();
    n.layer = obj.value(QStringLiteral("layer")).toString().trimmed();
    if (obj.contains(QStringLiteral("props"))) {
        if (!obj.value(QStringLiteral("props")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'props' узла '%1' должно быть объектом.").arg(n.id);
            return false;
        }
        n.props = obj.value(QStringLiteral("props")).toObject();
    }
    out = n;
    return true;
}

QJsonObject AiTwinConstraint::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("id"), id},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("source_id"), sourceId},
        {QStringLiteral("target_id"), targetId}
    };
    if (!params.isEmpty()) {
        obj.insert(QStringLiteral("params"), params);
    }
    return obj;
}

bool AiTwinConstraint::fromJson(const QJsonObject &obj, AiTwinConstraint &out, QString *errOut)
{
    AiTwinConstraint c;
    c.id = obj.value(QStringLiteral("id")).toString().trimmed();
    c.kind = obj.value(QStringLiteral("kind")).toString().trimmed();
    c.sourceId = obj.value(QStringLiteral("source_id")).toString().trimmed();
    c.targetId = obj.value(QStringLiteral("target_id")).toString().trimmed();
    if (obj.contains(QStringLiteral("params"))) {
        if (!obj.value(QStringLiteral("params")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'params' связи '%1' должно быть объектом.").arg(c.id);
            return false;
        }
        c.params = obj.value(QStringLiteral("params")).toObject();
    }
    out = c;
    return true;
}

QJsonObject AiTwinArtifact::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("logical_id"), logicalId},
        {QStringLiteral("path"), path},
        {QStringLiteral("kind"), kind},
        {QStringLiteral("depends_on"), QJsonArray::fromStringList(dependsOn)},
        {QStringLiteral("status"), status.isEmpty() ? QStringLiteral("pending") : status}
    };
    if (!sourceIrSha256.isEmpty()) obj.insert(QStringLiteral("source_ir_sha256"), sourceIrSha256);
    if (!fileSha256.isEmpty()) obj.insert(QStringLiteral("file_sha256"), fileSha256);
    return obj;
}

bool AiTwinArtifact::fromJson(const QJsonObject &obj, AiTwinArtifact &out, QString *errOut)
{
    AiTwinArtifact a;
    a.logicalId = obj.value(QStringLiteral("logical_id")).toString().trimmed();
    a.path = obj.value(QStringLiteral("path")).toString().trimmed();
    a.kind = obj.value(QStringLiteral("kind")).toString().trimmed().toLower();
    a.dependsOn = readStringList(obj.value(QStringLiteral("depends_on")).toArray());
    a.sourceIrSha256 = obj.value(QStringLiteral("source_ir_sha256")).toString().trimmed().toLower();
    a.fileSha256 = obj.value(QStringLiteral("file_sha256")).toString().trimmed().toLower();
    a.status = obj.value(QStringLiteral("status")).toString(QStringLiteral("pending")).trimmed().toLower();
    if (a.path.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Артефакт '%1' не содержит 'path'.").arg(a.logicalId);
        return false;
    }
    out = a;
    return true;
}

QJsonObject AiTwinValidationIssue::toJson() const
{
    QJsonObject obj{
        {QStringLiteral("severity"), severity},
        {QStringLiteral("rule"), rule},
        {QStringLiteral("code"), code},
        {QStringLiteral("element_id"), elementId},
        {QStringLiteral("message"), message}
    };
    if (!details.isEmpty()) {
        obj.insert(QStringLiteral("details"), details);
    }
    return obj;
}

QJsonObject AiTwinValidationReport::toJson() const
{
    QJsonArray errArr, warnArr;
    for (const AiTwinValidationIssue &i : errors) errArr.append(i.toJson());
    for (const AiTwinValidationIssue &i : warnings) warnArr.append(i.toJson());
    return QJsonObject{
        {QStringLiteral("ok"), ok},
        {QStringLiteral("domain"), domain},
        {QStringLiteral("domain_pack_loaded"), domainPackLoaded},
        {QStringLiteral("ir_sha256"), irSha256},
        {QStringLiteral("error_count"), static_cast<int>(errors.size())},
        {QStringLiteral("warning_count"), static_cast<int>(warnings.size())},
        {QStringLiteral("errors"), errArr},
        {QStringLiteral("warnings"), warnArr},
        {QStringLiteral("summary"), summary}
    };
}

void IAiTwinDomainPack::validateStructured(const AiProjectTwin &twin,
                                           QList<AiTwinValidationIssue> &errorsOut,
                                           QList<AiTwinValidationIssue> &warningsOut) const
{
    QStringList errs, warns;
    const bool valid = validate(twin, errs, warns);
    for (const QString &msg : errs) {
        errorsOut.append(AiTwinValidationIssue{
            QStringLiteral("error"), 5, QStringLiteral("domain_validation_error"), domainId(), msg, {}
        });
    }
    if (!valid && errs.isEmpty()) {
        errorsOut.append(AiTwinValidationIssue{
            QStringLiteral("error"), 5, QStringLiteral("domain_validation_failed"), domainId(),
            QStringLiteral("Доменная проверка '%1' завершилась с ошибкой.").arg(domainId()), {}
        });
    }
    for (const QString &msg : warns) {
        warningsOut.append(AiTwinValidationIssue{
            QStringLiteral("warning"), 5, QStringLiteral("domain_validation_warning"), domainId(), msg, {}
        });
    }
}

QSet<QString> IAiTwinDomainPack::collectDomainEntityIds(const AiProjectTwin &twin) const
{
    Q_UNUSED(twin);
    return {};
}

void IAiTwinDomainPack::collectDomainDiff(const AiProjectTwin &oldTwin,
                                          const AiProjectTwin &newTwin,
                                          const QSet<QString> &changedDatumX,
                                          const QSet<QString> &changedDatumY,
                                          const QSet<QString> &changedDatumZ,
                                          const QSet<QString> &changedParamKeys,
                                          QStringList &addedOut,
                                          QStringList &modifiedOut,
                                          QStringList &removedOut,
                                          QSet<QString> &changedTokensOut) const
{
    Q_UNUSED(oldTwin);
    Q_UNUSED(newTwin);
    Q_UNUSED(changedDatumX);
    Q_UNUSED(changedDatumY);
    Q_UNUSED(changedDatumZ);
    Q_UNUSED(changedParamKeys);
    Q_UNUSED(addedOut);
    Q_UNUSED(modifiedOut);
    Q_UNUSED(removedOut);
    Q_UNUSED(changedTokensOut);
}

QJsonObject IAiTwinDomainPack::buildDomainInspectSummary(const AiProjectTwin &twin,
                                                         bool includeResolvedGeometry) const
{
    Q_UNUSED(twin);
    Q_UNUSED(includeResolvedGeometry);
    return {};
}

bool IAiTwinDomainPack::recognizesSemanticPrefix(const QString &semanticId) const
{
    Q_UNUSED(semanticId);
    return false;
}

bool IAiTwinDomainPack::hasSemanticTarget(const AiProjectTwin &twin,
                                          const QString &semanticId) const
{
    Q_UNUSED(twin);
    Q_UNUSED(semanticId);
    return false;
}

AiTwinDomainRegistry::AiTwinDomainRegistry()
{
    if (std::shared_ptr<IAiTwinDomainPack> aecPack = aiCreateBuiltinAecBuildingDomainPack()) {
        const QString key = normKey(aecPack->domainId());
        if (!key.isEmpty()) {
            mPacks.insert(key, std::move(aecPack));
        }
    }
}

AiTwinDomainRegistry &AiTwinDomainRegistry::instance()
{
    static AiTwinDomainRegistry sRegistry;
    return sRegistry;
}

void AiTwinDomainRegistry::registerPack(std::shared_ptr<IAiTwinDomainPack> pack)
{
    if (!pack) return;
    const QString key = normKey(pack->domainId());
    if (key.isEmpty()) return;
    QMutexLocker lk(&mMutex);
    mPacks.insert(key, std::move(pack));
}

void AiTwinDomainRegistry::unregisterPack(const QString &domainId)
{
    const QString key = normKey(domainId);
    if (key.isEmpty()) return;
    QMutexLocker lk(&mMutex);
    mPacks.remove(key);
}

std::shared_ptr<IAiTwinDomainPack> AiTwinDomainRegistry::findPack(const QString &domainId) const
{
    const QString key = normKey(domainId);
    if (key.isEmpty()) return {};
    QMutexLocker lk(&mMutex);
    return mPacks.value(key);
}

QStringList AiTwinDomainRegistry::registeredDomainIds() const
{
    QMutexLocker lk(&mMutex);
    QStringList ids;
    ids.reserve(mPacks.size());
    for (auto it = mPacks.constBegin(); it != mPacks.constEnd(); ++it) {
        if (it.value()) ids.append(it.value()->domainId());
    }
    return ids;
}

QJsonObject AiProjectTwin::toJson(bool includeArtifacts) const
{
    QJsonObject root{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("domain"), domain},
        {QStringLiteral("project"), project.toJson()},
        {QStringLiteral("datums"), datums.toJson()}
    };
    if (!parameters.isEmpty()) {
        QJsonObject paramObj;
        for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
            paramObj.insert(it.key(), it.value().toJson());
        }
        root.insert(QStringLiteral("parameters"), paramObj);
    }
    if (!nodes.isEmpty()) {
        QJsonArray nodeArr;
        for (const AiTwinNode &n : nodes) nodeArr.append(n.toJson());
        root.insert(QStringLiteral("nodes"), nodeArr);
    }
    if (!constraints.isEmpty()) {
        QJsonArray cArr;
        for (const AiTwinConstraint &c : constraints) cArr.append(c.toJson());
        root.insert(QStringLiteral("constraints"), cArr);
    }
    if (!domainData.isEmpty()) {
        root.insert(QStringLiteral("domain_data"), domainData);
    }
    if (includeArtifacts && !artifacts.isEmpty()) {
        QJsonArray artArr;
        for (const AiTwinArtifact &a : artifacts) artArr.append(a.toJson());
        root.insert(QStringLiteral("artifacts"), artArr);
    }
    return root;
}

QByteArray AiProjectTwin::toCanonicalModelJson() const
{
    return QJsonDocument(toJson(false)).toJson(QJsonDocument::Compact);
}

QString AiProjectTwin::computeModelSha256() const
{
    return QString::fromLatin1(
        QCryptographicHash::hash(toCanonicalModelJson(), QCryptographicHash::Sha256).toHex());
}

bool AiProjectTwin::fromJson(const QJsonObject &obj, AiProjectTwin &out, QString *errOut)
{
    if (!obj.contains(QStringLiteral("schema_version")) || !obj.value(QStringLiteral("schema_version")).isDouble()) {
        if (errOut) *errOut = QStringLiteral("Отсутствует или некорректен 'schema_version'.");
        return false;
    }
    const int ver = obj.value(QStringLiteral("schema_version")).toInt(-1);
    if (ver != kSupportedSchemaVersion) {
        if (errOut) {
            *errOut = QStringLiteral("Неподдерживаемая версия Project Twin IR: %1 (ожидается %2).")
                          .arg(ver).arg(kSupportedSchemaVersion);
        }
        return false;
    }

    const QString domainStr = obj.value(QStringLiteral("domain")).toString().trimmed();
    if (domainStr.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Отсутствует обязательное поле 'domain'.");
        return false;
    }
    if (!obj.value(QStringLiteral("project")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Отсутствует обязательный объект 'project'.");
        return false;
    }
    if (!obj.value(QStringLiteral("datums")).isObject()) {
        if (errOut) *errOut = QStringLiteral("Отсутствует обязательный объект 'datums'.");
        return false;
    }

    AiProjectTwin twin;
    twin.schemaVersion = ver;
    twin.domain = domainStr;
    if (!AiTwinProjectMeta::fromJson(obj.value(QStringLiteral("project")).toObject(), twin.project, errOut)) return false;
    if (!AiTwinDatums::fromJson(obj.value(QStringLiteral("datums")).toObject(), twin.datums, errOut)) return false;

    if (obj.contains(QStringLiteral("parameters"))) {
        if (!obj.value(QStringLiteral("parameters")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'parameters' должно быть объектом.");
            return false;
        }
        const QJsonObject pObj = obj.value(QStringLiteral("parameters")).toObject();
        for (auto it = pObj.constBegin(); it != pObj.constEnd(); ++it) {
            if (!it.value().isObject()) {
                if (errOut) *errOut = QStringLiteral("Параметр '%1' должен быть объектом.").arg(it.key());
                return false;
            }
            AiTwinParameter p;
            if (!AiTwinParameter::fromJson(it.key(), it.value().toObject(), p, errOut)) return false;
            twin.parameters.insert(p.name, p);
        }
    }

    if (obj.contains(QStringLiteral("nodes"))) {
        if (!obj.value(QStringLiteral("nodes")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'nodes' должно быть массивом.");
            return false;
        }
        const QJsonArray arr = obj.value(QStringLiteral("nodes")).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (!arr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент nodes[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiTwinNode n;
            if (!AiTwinNode::fromJson(arr.at(i).toObject(), n, errOut)) return false;
            twin.nodes.append(n);
        }
    }

    if (obj.contains(QStringLiteral("constraints"))) {
        if (!obj.value(QStringLiteral("constraints")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'constraints' должно быть массивом.");
            return false;
        }
        const QJsonArray arr = obj.value(QStringLiteral("constraints")).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (!arr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент constraints[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiTwinConstraint c;
            if (!AiTwinConstraint::fromJson(arr.at(i).toObject(), c, errOut)) return false;
            twin.constraints.append(c);
        }
    }

    if (obj.contains(QStringLiteral("domain_data"))) {
        if (!obj.value(QStringLiteral("domain_data")).isObject()) {
            if (errOut) *errOut = QStringLiteral("Поле 'domain_data' должно быть объектом.");
            return false;
        }
        twin.domainData = obj.value(QStringLiteral("domain_data")).toObject();
    }

    if (obj.contains(QStringLiteral("artifacts"))) {
        if (!obj.value(QStringLiteral("artifacts")).isArray()) {
            if (errOut) *errOut = QStringLiteral("Поле 'artifacts' должно быть массивом.");
            return false;
        }
        const QJsonArray arr = obj.value(QStringLiteral("artifacts")).toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (!arr.at(i).isObject()) {
                if (errOut) *errOut = QStringLiteral("Элемент artifacts[%1] должен быть объектом.").arg(i);
                return false;
            }
            AiTwinArtifact a;
            if (!AiTwinArtifact::fromJson(arr.at(i).toObject(), a, errOut)) return false;
            twin.artifacts.append(a);
        }
    }

    out = twin;
    return true;
}

bool AiProjectTwin::loadFromFile(const QString &filePath, AiProjectTwin &out, QString *errOut)
{
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан путь к файлу project_twin.json.");
        return false;
    }
    QFile f(cleanPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть '%1': %2").arg(cleanPath, f.errorString());
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) {
            *errOut = QStringLiteral("Ошибка разбора JSON '%1': %2 (смещение %3).")
                          .arg(cleanPath, pe.errorString()).arg(pe.offset);
        }
        return false;
    }
    return fromJson(doc.object(), out, errOut);
}

bool AiProjectTwin::saveToFile(const QString &filePath, QString *errOut) const
{
    const QString cleanPath = filePath.trimmed();
    if (cleanPath.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Не указан путь сохранения project_twin.json.");
        return false;
    }
    const QFileInfo fi(cleanPath);
    if (!fi.absolutePath().isEmpty() && !QDir().mkpath(fi.absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Не удалось создать каталог '%1'.").arg(fi.absolutePath());
        return false;
    }
    QFile f(cleanPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Не удалось записать '%1': %2").arg(cleanPath, f.errorString());
        return false;
    }
    const QByteArray bytes = QJsonDocument(toJson(true)).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size()) {
        if (errOut) *errOut = QStringLiteral("Ошибка записи '%1': %2").arg(cleanPath, f.errorString());
        return false;
    }
    return true;
}

const AiTwinNode *AiProjectTwin::findNode(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiTwinNode &n : nodes) {
        if (n.id == q) return &n;
    }
    for (const AiTwinNode &n : nodes) {
        if (n.id.compare(q, Qt::CaseInsensitive) == 0) return &n;
    }
    return nullptr;
}

const AiTwinConstraint *AiProjectTwin::findConstraint(const QString &id) const
{
    const QString q = id.trimmed();
    for (const AiTwinConstraint &c : constraints) {
        if (c.id == q) return &c;
    }
    for (const AiTwinConstraint &c : constraints) {
        if (c.id.compare(q, Qt::CaseInsensitive) == 0) return &c;
    }
    return nullptr;
}

const AiTwinArtifact *AiProjectTwin::findArtifact(const QString &logicalId) const
{
    const QString q = logicalId.trimmed();
    for (const AiTwinArtifact &a : artifacts) {
        if (a.logicalId == q) return &a;
    }
    for (const AiTwinArtifact &a : artifacts) {
        if (a.logicalId.compare(q, Qt::CaseInsensitive) == 0) return &a;
    }
    return nullptr;
}

AiTwinArtifact *AiProjectTwin::findArtifactMutable(const QString &logicalId)
{
    const QString q = logicalId.trimmed();
    for (AiTwinArtifact &a : artifacts) {
        if (a.logicalId == q) return &a;
    }
    for (AiTwinArtifact &a : artifacts) {
        if (a.logicalId.compare(q, Qt::CaseInsensitive) == 0) return &a;
    }
    return nullptr;
}

QJsonObject AiProjectTwin::buildInspectSummary(bool includeResolvedGeometry) const
{
    double spanX = 0.0;
    double spanY = 0.0;
    if (datums.x.size() >= 2) spanX = datums.x.last().coordMm - datums.x.first().coordMm;
    if (datums.y.size() >= 2) spanY = datums.y.last().coordMm - datums.y.first().coordMm;

    QJsonObject paramObj;
    for (auto it = parameters.constBegin(); it != parameters.constEnd(); ++it) {
        paramObj.insert(it.key(), it.value().toJson());
    }
    QJsonArray nodesArr, consArr, artArr;
    for (const AiTwinNode &n : nodes) nodesArr.append(n.toJson());
    for (const AiTwinConstraint &c : constraints) consArr.append(c.toJson());
    for (const AiTwinArtifact &a : artifacts) artArr.append(a.toJson());

    const std::shared_ptr<IAiTwinDomainPack> pack = AiTwinDomainRegistry::instance().findPack(domain);

    QJsonObject obj{
        {QStringLiteral("schema_version"), schemaVersion},
        {QStringLiteral("domain"), domain},
        {QStringLiteral("domain_pack_loaded"), pack != nullptr},
        {QStringLiteral("ir_sha256"), computeModelSha256()},
        {QStringLiteral("project"), project.toJson()},
        {QStringLiteral("counts"), QJsonObject{
            {QStringLiteral("parameters"), static_cast<int>(parameters.size())},
            {QStringLiteral("datums_x"), static_cast<int>(datums.x.size())},
            {QStringLiteral("datums_y"), static_cast<int>(datums.y.size())},
            {QStringLiteral("datums_z"), static_cast<int>(datums.z.size())},
            {QStringLiteral("nodes"), static_cast<int>(nodes.size())},
            {QStringLiteral("constraints"), static_cast<int>(constraints.size())},
            {QStringLiteral("artifacts"), static_cast<int>(artifacts.size())}
        }},
        {QStringLiteral("datums_span_mm"), QJsonObject{
            {QStringLiteral("x_mm"), spanX},
            {QStringLiteral("y_mm"), spanY}
        }},
        {QStringLiteral("parameters"), paramObj},
        {QStringLiteral("datums"), datums.toJson()},
        {QStringLiteral("nodes"), nodesArr},
        {QStringLiteral("constraints"), consArr},
        {QStringLiteral("artifacts"), artArr}
    };

    if (pack) {
        const QJsonObject domSummary = pack->buildDomainInspectSummary(*this, includeResolvedGeometry);
        if (!domSummary.isEmpty()) {
            obj.insert(QStringLiteral("domain_summary"), domSummary);
        }
    }
    return obj;
}

AiTwinValidationReport AiProjectTwin::validate() const
{
    AiTwinValidationReport report;
    report.domain = domain;
    report.irSha256 = computeModelSha256();

    const std::shared_ptr<IAiTwinDomainPack> pack = AiTwinDomainRegistry::instance().findPack(domain);
    report.domainPackLoaded = (pack != nullptr);

    auto addError = [&](int rule, const QString &code, const QString &elementId,
                        const QString &message, const QJsonObject &details = {}) {
        report.errors.append(AiTwinValidationIssue{
            QStringLiteral("error"), rule, code, elementId, message, details
        });
    };

    // -------------------------------------------------------------------------
    // Universal Rule 1: Unique case-insensitive IDs in datums, nodes, constraints, artifacts
    // -------------------------------------------------------------------------
    QHash<QString, QString> seenIds;
    QSet<QString> datumIds;
    QSet<QString> nodeIds;
    QSet<QString> artifactIds;

    auto registerUniversalId = [&](const QString &category, const QString &rawId, QSet<QString> *bucket) {
        const QString trimmed = rawId.trimmed();
        if (trimmed.isEmpty()) {
            addError(1, QStringLiteral("empty_id"), category,
                     QStringLiteral("Элемент '%1' имеет пустой идентификатор.").arg(category));
            return;
        }
        const QString k = normKey(trimmed);
        if (seenIds.contains(k)) {
            addError(1, QStringLiteral("duplicate_id"), trimmed,
                     QStringLiteral("Дублирующийся идентификатор '%1' (без учёта регистра): '%2' и '%3'.")
                         .arg(trimmed, seenIds.value(k), category),
                     QJsonObject{{QStringLiteral("first_category"), seenIds.value(k)},
                                 {QStringLiteral("duplicate_category"), category}});
        } else {
            seenIds.insert(k, category);
            if (bucket) bucket->insert(k);
        }
    };

    for (const AiDatumAxis &a : datums.x) registerUniversalId(QStringLiteral("datums.x"), a.id, &datumIds);
    for (const AiDatumAxis &a : datums.y) registerUniversalId(QStringLiteral("datums.y"), a.id, &datumIds);
    for (const AiDatumAxis &a : datums.z) registerUniversalId(QStringLiteral("datums.z"), a.id, &datumIds);
    for (const AiTwinNode &n : nodes) registerUniversalId(QStringLiteral("nodes"), n.id, &nodeIds);
    for (const AiTwinConstraint &c : constraints) registerUniversalId(QStringLiteral("constraints"), c.id, nullptr);

    for (const AiTwinArtifact &a : artifacts) {
        const QString trimmed = a.logicalId.trimmed();
        if (trimmed.isEmpty()) {
            addError(1, QStringLiteral("empty_id"), a.path,
                     QStringLiteral("Артефакт '%1' имеет пустой 'logical_id'.").arg(a.path));
        } else {
            const QString k = normKey(trimmed);
            if (artifactIds.contains(k)) {
                addError(1, QStringLiteral("duplicate_id"), trimmed,
                         QStringLiteral("Дублирующийся 'logical_id' артефакта '%1'.").arg(trimmed));
            } else {
                artifactIds.insert(k);
            }
        }
    }

    // -------------------------------------------------------------------------
    // Universal Rule 2: Strict monotonicity of datums.x[], datums.y[], datums.z[]
    // -------------------------------------------------------------------------
    auto checkDatumMonotonic = [&](const QList<AiDatumAxis> &axes, const QString &dir) {
        for (int i = 1; i < axes.size(); ++i) {
            if (axes[i].coordMm <= axes[i - 1].coordMm + kTwinEps) {
                addError(2, QStringLiteral("non_monotonic_datums"), axes[i].id,
                         QStringLiteral("Координаты datums.%1 должны строго возрастать: '%2' (%3 мм) <= '%4' (%5 мм).")
                             .arg(dir, axes[i].id).arg(axes[i].coordMm)
                             .arg(axes[i - 1].id).arg(axes[i - 1].coordMm),
                         QJsonObject{{QStringLiteral("axis_dir"), dir},
                                     {QStringLiteral("prev_coord_mm"), axes[i - 1].coordMm},
                                     {QStringLiteral("coord_mm"), axes[i].coordMm}});
            }
        }
    };
    checkDatumMonotonic(datums.x, QStringLiteral("x"));
    checkDatumMonotonic(datums.y, QStringLiteral("y"));
    checkDatumMonotonic(datums.z, QStringLiteral("z"));

    // -------------------------------------------------------------------------
    // Universal Rule 3: Integrity of parent_id, host_id, datum_ref, constraint source_id/target_id
    // -------------------------------------------------------------------------
    const QSet<QString> domainIds = pack ? pack->collectDomainEntityIds(*this) : QSet<QString>{};

    QHash<QString, QString> nodeParentMap;
    for (const AiTwinNode &n : nodes) {
        const QString nk = normKey(n.id);
        if (!n.parentId.isEmpty()) {
            const QString pk = normKey(n.parentId);
            if (pk == nk || !nodeIds.contains(pk)) {
                addError(3, QStringLiteral("invalid_node_parent_ref"), n.id,
                         QStringLiteral("Узел '%1' ссылается на недопустимый 'parent_id' '%2'.").arg(n.id, n.parentId));
            } else {
                nodeParentMap.insert(nk, pk);
            }
        }
        if (!n.hostId.isEmpty()) {
            const QString hk = normKey(n.hostId);
            if (!nodeIds.contains(hk) && !domainIds.contains(hk)) {
                addError(3, QStringLiteral("invalid_node_host_ref"), n.id,
                         QStringLiteral("Узел '%1' ссылается на несуществующий 'host_id' '%2'.").arg(n.id, n.hostId));
            }
        }
        if (!n.datumRef.isEmpty()) {
            const QString dr = n.datumRef.trimmed();
            const QString drLow = dr.toLower();
            bool validDatum = false;
            if (drLow.startsWith(QLatin1String("x:"))) {
                validDatum = (datums.findX(dr.mid(2)) != nullptr);
            } else if (drLow.startsWith(QLatin1String("y:"))) {
                validDatum = (datums.findY(dr.mid(2)) != nullptr);
            } else if (drLow.startsWith(QLatin1String("z:"))) {
                validDatum = (datums.findZ(dr.mid(2)) != nullptr);
            } else {
                validDatum = (datums.findAny(dr) != nullptr);
            }
            if (!validDatum) {
                addError(3, QStringLiteral("invalid_datum_ref"), n.id,
                         QStringLiteral("Узел '%1' ссылается на несуществующую опору 'datum_ref' '%2'.").arg(n.id, dr));
            }
        }
    }

    // Cycle check in node parent_id tree
    QHash<QString, int> parentColor;
    std::function<bool(const QString &)> hasNodeCycle = [&](const QString &cur) -> bool {
        const int c = parentColor.value(cur, 0);
        if (c == 1) return true;
        if (c == 2) return false;
        parentColor.insert(cur, 1);
        const QString p = nodeParentMap.value(cur);
        if (!p.isEmpty() && hasNodeCycle(p)) return true;
        parentColor.insert(cur, 2);
        return false;
    };
    for (const AiTwinNode &n : nodes) {
        const QString nk = normKey(n.id);
        if (parentColor.value(nk, 0) == 0 && hasNodeCycle(nk)) {
            addError(3, QStringLiteral("cyclic_node_parent"), n.id,
                     QStringLiteral("Обнаружен цикл иерархии 'parent_id' с участием узла '%1'.").arg(n.id));
            break;
        }
    }

    auto isValidConstraintEndpoint = [&](const QString &id) -> bool {
        const QString k = normKey(id);
        if (k.isEmpty()) return false;
        return nodeIds.contains(k) || datumIds.contains(k) || domainIds.contains(k);
    };

    for (const AiTwinConstraint &c : constraints) {
        if (!isValidConstraintEndpoint(c.sourceId)) {
            addError(3, QStringLiteral("invalid_constraint_ref"), c.id,
                     QStringLiteral("Связь '%1' ссылается на несуществующий 'source_id' '%2'.").arg(c.id, c.sourceId));
        }
        if (!isValidConstraintEndpoint(c.targetId)) {
            addError(3, QStringLiteral("invalid_constraint_ref"), c.id,
                     QStringLiteral("Связь '%1' ссылается на несуществующий 'target_id' '%2'.").arg(c.id, c.targetId));
        }
    }

    // -------------------------------------------------------------------------
    // Universal Rule 4: Acyclicity & reference check of artifacts[].depends_on DAG
    // -------------------------------------------------------------------------
    QHash<QString, QStringList> artDeps;
    for (const AiTwinArtifact &a : artifacts) {
        const QString ak = normKey(a.logicalId);
        for (const QString &dep : a.dependsOn) {
            if (!isValidUniversalDependsToken(dep, artifactIds, nodeIds, datumIds, domainIds)) {
                addError(4, QStringLiteral("invalid_artifact_dependency"), a.logicalId,
                         QStringLiteral("Артефакт '%1' ссылается на неизвестную зависимость '%2'.").arg(a.logicalId, dep));
            }
            const QString dk = normKey(dep);
            if (artifactIds.contains(dk)) {
                artDeps[ak].append(dk);
            }
        }
    }

    QHash<QString, int> artColor;
    std::function<bool(const QString &)> hasArtCycle = [&](const QString &node) -> bool {
        const int c = artColor.value(node, 0);
        if (c == 1) return true;
        if (c == 2) return false;
        artColor.insert(node, 1);
        for (const QString &nxt : artDeps.value(node)) {
            if (hasArtCycle(nxt)) return true;
        }
        artColor.insert(node, 2);
        return false;
    };
    for (const AiTwinArtifact &a : artifacts) {
        const QString ak = normKey(a.logicalId);
        if (artColor.value(ak, 0) == 0 && hasArtCycle(ak)) {
            addError(4, QStringLiteral("cyclic_artifact_dependency"), a.logicalId,
                     QStringLiteral("Обнаружен цикл зависимостей артефактов с участием '%1'.").arg(a.logicalId));
            break;
        }
    }

    // -------------------------------------------------------------------------
    // Layer 2: Delegate domain-specific validation to registered IAiTwinDomainPack
    // -------------------------------------------------------------------------
    if (pack) {
        pack->validateStructured(*this, report.errors, report.warnings);
    }

    report.ok = report.errors.isEmpty();
    report.summary = QJsonObject{
        {QStringLiteral("domain"), domain},
        {QStringLiteral("domain_pack_loaded"), report.domainPackLoaded},
        {QStringLiteral("project_code"), project.code},
        {QStringLiteral("parameters_checked"), static_cast<int>(parameters.size())},
        {QStringLiteral("datums_x"), static_cast<int>(datums.x.size())},
        {QStringLiteral("datums_y"), static_cast<int>(datums.y.size())},
        {QStringLiteral("datums_z"), static_cast<int>(datums.z.size())},
        {QStringLiteral("nodes_checked"), static_cast<int>(nodes.size())},
        {QStringLiteral("constraints_checked"), static_cast<int>(constraints.size())},
        {QStringLiteral("artifacts_checked"), static_cast<int>(artifacts.size())}
    };
    if (pack) {
        const QJsonObject domSum = pack->buildDomainInspectSummary(*this, false);
        if (!domSum.isEmpty()) {
            report.summary.insert(QStringLiteral("domain_summary"), domSum);
        }
    }
    return report;
}
