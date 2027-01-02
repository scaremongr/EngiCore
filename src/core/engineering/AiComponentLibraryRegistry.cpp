#include "engineering/AiComponentLibraryRegistry.h"

#include "AiHostBridge.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QSet>

namespace {

bool readVec3(const QJsonValue &val, std::array<double, 3> &out)
{
    const QJsonArray arr = val.toArray();
    if (arr.size() < 3) {
        return false;
    }
    out = {arr.at(0).toDouble(), arr.at(1).toDouble(), arr.at(2).toDouble()};
    return true;
}

QJsonArray vec3ToJson(const std::array<double, 3> &v)
{
    return QJsonArray{v[0], v[1], v[2]};
}

QJsonObject unknownFields(const QJsonObject &obj, const QSet<QString> &known)
{
    QJsonObject out;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (!known.contains(it.key())) {
            out.insert(it.key(), it.value());
        }
    }
    return out;
}

bool matchesFilter(const AiComponentDescriptor &c,
                   const QString &domain,
                   const QString &kind,
                   const QString &tag)
{
    if (!domain.isEmpty() && c.domain.compare(domain, Qt::CaseInsensitive) != 0 &&
        c.domain.compare(QLatin1String("universal"), Qt::CaseInsensitive) != 0) {
        return false;
    }
    if (!kind.isEmpty() && c.kind.compare(kind, Qt::CaseInsensitive) != 0) {
        return false;
    }
    if (!tag.isEmpty()) {
        bool found = false;
        for (const QString &t : c.tags) {
            if (t.compare(tag, Qt::CaseInsensitive) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

QJsonArray embeddedAecComponents()
{
    return QJsonArray{
        QJsonObject{
            {QStringLiteral("component_id"), QStringLiteral("aec.door.single_900")},
            {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
            {QStringLiteral("kind"), QStringLiteral("door")},
            {QStringLiteral("name"), QStringLiteral("Дверной блок однопольный 900x2100")},
            {QStringLiteral("designation"), QStringLiteral("ДГ-900")},
            {QStringLiteral("material"), QStringLiteral("Timber/Steel")},
            {QStringLiteral("unit"), QStringLiteral("pcs")},
            {QStringLiteral("mass_kg"), 42.0},
            {QStringLiteral("size_mm"), QJsonArray{900, 120, 2100}},
            {QStringLiteral("symbol_2d_block"), QStringLiteral("DOOR_SINGLE")},
            {QStringLiteral("layer_2d"), QStringLiteral("IR_Двери")},
            {QStringLiteral("cad_3d_shape"), QStringLiteral("box")},
            {QStringLiteral("ifc_class"), QStringLiteral("IfcDoor")},
            {QStringLiteral("color_hex"), QStringLiteral("#8D6E63")},
            {QStringLiteral("tags"), QJsonArray{QStringLiteral("opening"), QStringLiteral("door")}}
        },
        QJsonObject{
            {QStringLiteral("component_id"), QStringLiteral("aec.window.double_1500")},
            {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
            {QStringLiteral("kind"), QStringLiteral("window")},
            {QStringLiteral("name"), QStringLiteral("Оконный блок двустворчатый 1500x1500")},
            {QStringLiteral("designation"), QStringLiteral("ОК-1500")},
            {QStringLiteral("material"), QStringLiteral("PVC/Glass")},
            {QStringLiteral("unit"), QStringLiteral("pcs")},
            {QStringLiteral("mass_kg"), 58.0},
            {QStringLiteral("size_mm"), QJsonArray{1500, 160, 1500}},
            {QStringLiteral("symbol_2d_block"), QStringLiteral("WINDOW_DOUBLE")},
            {QStringLiteral("layer_2d"), QStringLiteral("IR_Окна")},
            {QStringLiteral("cad_3d_shape"), QStringLiteral("box")},
            {QStringLiteral("ifc_class"), QStringLiteral("IfcWindow")},
            {QStringLiteral("color_hex"), QStringLiteral("#90CAF9")},
            {QStringLiteral("tags"), QJsonArray{QStringLiteral("opening"), QStringLiteral("window")}}
        },
        QJsonObject{
            {QStringLiteral("component_id"), QStringLiteral("aec.panel.eom_shield")},
            {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
            {QStringLiteral("kind"), QStringLiteral("electrical_panel")},
            {QStringLiteral("name"), QStringLiteral("Щит распределительный ЩР-1")},
            {QStringLiteral("designation"), QStringLiteral("ЩР-1")},
            {QStringLiteral("material"), QStringLiteral("Steel")},
            {QStringLiteral("unit"), QStringLiteral("pcs")},
            {QStringLiteral("mass_kg"), 24.0},
            {QStringLiteral("size_mm"), QJsonArray{500, 220, 650}},
            {QStringLiteral("symbol_2d_block"), QStringLiteral("EOM_PANEL")},
            {QStringLiteral("layer_2d"), QStringLiteral("IR_ЭОМ")},
            {QStringLiteral("cad_3d_shape"), QStringLiteral("box")},
            {QStringLiteral("ifc_class"), QStringLiteral("IfcElectricDistributionBoard")},
            {QStringLiteral("color_hex"), QStringLiteral("#F4A261")},
            {QStringLiteral("tags"), QJsonArray{QStringLiteral("eom"), QStringLiteral("panel")}},
            {QStringLiteral("ports"), QJsonArray{
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("pwr_in")}, {QStringLiteral("local_offset_mm"), QJsonArray{250, 110, 650}}, {QStringLiteral("direction"), QJsonArray{0, 0, 1}}, {QStringLiteral("medium"), QStringLiteral("power")}, {QStringLiteral("width_mm"), 100}, {QStringLiteral("height_mm"), 50}}
            }}
        },
        QJsonObject{
            {QStringLiteral("component_id"), QStringLiteral("aec.mep.valve_gate_dn50")},
            {QStringLiteral("domain"), QStringLiteral("aec_building_v1")},
            {QStringLiteral("kind"), QStringLiteral("valve")},
            {QStringLiteral("name"), QStringLiteral("Задвижка DN50")},
            {QStringLiteral("designation"), QStringLiteral("ЗД-50")},
            {QStringLiteral("material"), QStringLiteral("CastIron")},
            {QStringLiteral("unit"), QStringLiteral("pcs")},
            {QStringLiteral("mass_kg"), 8.5},
            {QStringLiteral("size_mm"), QJsonArray{180, 140, 240}},
            {QStringLiteral("symbol_2d_block"), QStringLiteral("VALVE_GATE")},
            {QStringLiteral("layer_2d"), QStringLiteral("IR_Сети")},
            {QStringLiteral("cad_3d_shape"), QStringLiteral("box")},
            {QStringLiteral("ifc_class"), QStringLiteral("IfcValve")},
            {QStringLiteral("color_hex"), QStringLiteral("#2D7DD2")},
            {QStringLiteral("tags"), QJsonArray{QStringLiteral("vk"), QStringLiteral("valve"), QStringLiteral("dn50")}},
            {QStringLiteral("ports"), QJsonArray{
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("in")}, {QStringLiteral("local_offset_mm"), QJsonArray{0, 70, 90}}, {QStringLiteral("direction"), QJsonArray{-1, 0, 0}}, {QStringLiteral("medium"), QStringLiteral("water")}, {QStringLiteral("diameter_mm"), 50}},
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("out")}, {QStringLiteral("local_offset_mm"), QJsonArray{180, 70, 90}}, {QStringLiteral("direction"), QJsonArray{1, 0, 0}}, {QStringLiteral("medium"), QStringLiteral("water")}, {QStringLiteral("diameter_mm"), 50}}
            }}
        }
    };
}

QJsonArray embeddedMechComponents()
{
    return QJsonArray{
        QJsonObject{
            {QStringLiteral("component_id"), QStringLiteral("mech.pump.centrifugal_dn50")},
            {QStringLiteral("domain"), QStringLiteral("mech_assembly_v1")},
            {QStringLiteral("kind"), QStringLiteral("pump")},
            {QStringLiteral("name"), QStringLiteral("Насос центробежный DN50")},
            {QStringLiteral("designation"), QStringLiteral("КМ-50-32-160")},
            {QStringLiteral("material"), QStringLiteral("СЧ20")},
            {QStringLiteral("unit"), QStringLiteral("pcs")},
            {QStringLiteral("mass_kg"), 95.0},
            {QStringLiteral("size_mm"), QJsonArray{420, 320, 360}},
            {QStringLiteral("symbol_2d_block"), QStringLiteral("MECH_PUMP")},
            {QStringLiteral("layer_2d"), QStringLiteral("IR_Мех_Контуры")},
            {QStringLiteral("cad_3d_shape"), QStringLiteral("box")},
            {QStringLiteral("ifc_class"), QStringLiteral("IfcPump")},
            {QStringLiteral("color_hex"), QStringLiteral("#2D7DD2")},
            {QStringLiteral("tags"), QJsonArray{QStringLiteral("pump"), QStringLiteral("dn50")}},
            {QStringLiteral("ports"), QJsonArray{
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("in")}, {QStringLiteral("local_offset_mm"), QJsonArray{0, 160, 180}}, {QStringLiteral("direction"), QJsonArray{-1, 0, 0}}, {QStringLiteral("medium"), QStringLiteral("water")}, {QStringLiteral("diameter_mm"), 50}},
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("out")}, {QStringLiteral("local_offset_mm"), QJsonArray{420, 160, 180}}, {QStringLiteral("direction"), QJsonArray{1, 0, 0}}, {QStringLiteral("medium"), QStringLiteral("water")}, {QStringLiteral("diameter_mm"), 50}}
            }}
        },
        QJsonObject{
            {QStringLiteral("component_id"), QStringLiteral("mech.hx.shell_tube_dn50")},
            {QStringLiteral("domain"), QStringLiteral("mech_assembly_v1")},
            {QStringLiteral("kind"), QStringLiteral("heat_exchanger")},
            {QStringLiteral("name"), QStringLiteral("Теплообменник кожухотрубный")},
            {QStringLiteral("designation"), QStringLiteral("ТК-50")},
            {QStringLiteral("material"), QStringLiteral("09Г2С")},
            {QStringLiteral("unit"), QStringLiteral("pcs")},
            {QStringLiteral("mass_kg"), 240.0},
            {QStringLiteral("size_mm"), QJsonArray{650, 340, 380}},
            {QStringLiteral("symbol_2d_block"), QStringLiteral("MECH_HX")},
            {QStringLiteral("layer_2d"), QStringLiteral("IR_Мех_Контуры")},
            {QStringLiteral("cad_3d_shape"), QStringLiteral("box")},
            {QStringLiteral("ifc_class"), QStringLiteral("IfcHeatExchanger")},
            {QStringLiteral("color_hex"), QStringLiteral("#E07A5F")},
            {QStringLiteral("tags"), QJsonArray{QStringLiteral("hx"), QStringLiteral("thermal"), QStringLiteral("dn50")}},
            {QStringLiteral("ports"), QJsonArray{
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("in")}, {QStringLiteral("local_offset_mm"), QJsonArray{0, 170, 190}}, {QStringLiteral("direction"), QJsonArray{-1, 0, 0}}, {QStringLiteral("medium"), QStringLiteral("water")}, {QStringLiteral("diameter_mm"), 50}},
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("out")}, {QStringLiteral("local_offset_mm"), QJsonArray{650, 170, 190}}, {QStringLiteral("direction"), QJsonArray{1, 0, 0}}, {QStringLiteral("medium"), QStringLiteral("water")}, {QStringLiteral("diameter_mm"), 50}}
            }}
        },
        QJsonObject{
            {QStringLiteral("component_id"), QStringLiteral("mech.tank.buffer_420")},
            {QStringLiteral("domain"), QStringLiteral("mech_assembly_v1")},
            {QStringLiteral("kind"), QStringLiteral("tank")},
            {QStringLiteral("name"), QStringLiteral("Бак буферный")},
            {QStringLiteral("designation"), QStringLiteral("ББ-420")},
            {QStringLiteral("material"), QStringLiteral("12Х18Н10Т")},
            {QStringLiteral("unit"), QStringLiteral("pcs")},
            {QStringLiteral("mass_kg"), 185.0},
            {QStringLiteral("size_mm"), QJsonArray{420, 420, 720}},
            {QStringLiteral("symbol_2d_block"), QStringLiteral("MECH_TANK")},
            {QStringLiteral("layer_2d"), QStringLiteral("IR_Мех_Контуры")},
            {QStringLiteral("cad_3d_shape"), QStringLiteral("box")},
            {QStringLiteral("ifc_class"), QStringLiteral("IfcTank")},
            {QStringLiteral("color_hex"), QStringLiteral("#3D9970")},
            {QStringLiteral("tags"), QJsonArray{QStringLiteral("tank"), QStringLiteral("vessel")}},
            {QStringLiteral("ports"), QJsonArray{
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("in")}, {QStringLiteral("local_offset_mm"), QJsonArray{0, 210, 190}}, {QStringLiteral("direction"), QJsonArray{-1, 0, 0}}, {QStringLiteral("medium"), QStringLiteral("water")}, {QStringLiteral("diameter_mm"), 50}},
                QJsonObject{{QStringLiteral("id_suffix"), QStringLiteral("vent")}, {QStringLiteral("local_offset_mm"), QJsonArray{210, 210, 720}}, {QStringLiteral("direction"), QJsonArray{0, 0, 1}}, {QStringLiteral("medium"), QStringLiteral("air")}, {QStringLiteral("diameter_mm"), 25}}
            }}
        },
        QJsonObject{
            {QStringLiteral("component_id"), QStringLiteral("mech.flange.dn50_pn16")},
            {QStringLiteral("domain"), QStringLiteral("mech_assembly_v1")},
            {QStringLiteral("kind"), QStringLiteral("flange")},
            {QStringLiteral("name"), QStringLiteral("Фланец плоский DN50 PN16")},
            {QStringLiteral("designation"), QStringLiteral("ФЛ-50-16")},
            {QStringLiteral("material"), QStringLiteral("Ст20")},
            {QStringLiteral("unit"), QStringLiteral("pcs")},
            {QStringLiteral("mass_kg"), 2.1},
            {QStringLiteral("size_mm"), QJsonArray{160, 160, 18}},
            {QStringLiteral("symbol_2d_block"), QStringLiteral("MECH_FLANGE")},
            {QStringLiteral("layer_2d"), QStringLiteral("IR_Мех_Контуры")},
            {QStringLiteral("cad_3d_shape"), QStringLiteral("cylinder")},
            {QStringLiteral("ifc_class"), QStringLiteral("IfcPipeFitting")},
            {QStringLiteral("color_hex"), QStringLiteral("#6C8EAD")},
            {QStringLiteral("tags"), QJsonArray{QStringLiteral("flange"), QStringLiteral("dn50")}}
        }
    };
}

} // namespace

QJsonObject AiComponentPortTemplate::toJson() const
{
    QJsonObject obj = extra;
    obj.insert(QStringLiteral("id_suffix"), idSuffix);
    obj.insert(QStringLiteral("local_offset_mm"), vec3ToJson(localOffsetMm));
    obj.insert(QStringLiteral("direction"), vec3ToJson(direction));
    if (!medium.isEmpty()) obj.insert(QStringLiteral("medium"), medium);
    if (diameterMm > 0.0) obj.insert(QStringLiteral("diameter_mm"), diameterMm);
    if (widthMm > 0.0) obj.insert(QStringLiteral("width_mm"), widthMm);
    if (heightMm > 0.0) obj.insert(QStringLiteral("height_mm"), heightMm);
    return obj;
}

bool AiComponentPortTemplate::fromJson(const QJsonObject &obj, AiComponentPortTemplate &out, QString *errOut)
{
    const QString suffix = obj.value(QStringLiteral("id_suffix")).toString().trimmed();
    if (suffix.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Шаблон порта компонента не содержит 'id_suffix'.");
        return false;
    }
    out = AiComponentPortTemplate{};
    out.idSuffix = suffix;
    readVec3(obj.value(QStringLiteral("local_offset_mm")), out.localOffsetMm);
    if (!readVec3(obj.value(QStringLiteral("direction")), out.direction)) {
        out.direction = {1.0, 0.0, 0.0};
    }
    out.medium = obj.value(QStringLiteral("medium")).toString().trimmed();
    out.diameterMm = obj.value(QStringLiteral("diameter_mm")).toDouble(0.0);
    out.widthMm = obj.value(QStringLiteral("width_mm")).toDouble(0.0);
    out.heightMm = obj.value(QStringLiteral("height_mm")).toDouble(0.0);
    out.extra = unknownFields(obj, {
        QStringLiteral("id_suffix"), QStringLiteral("local_offset_mm"), QStringLiteral("direction"),
        QStringLiteral("medium"), QStringLiteral("diameter_mm"), QStringLiteral("width_mm"),
        QStringLiteral("height_mm")
    });
    return true;
}

QJsonObject AiComponentDescriptor::toJson() const
{
    QJsonObject obj = extra;
    obj.insert(QStringLiteral("component_id"), componentId);
    if (!domain.isEmpty()) obj.insert(QStringLiteral("domain"), domain);
    if (!kind.isEmpty()) obj.insert(QStringLiteral("kind"), kind);
    if (!name.isEmpty()) obj.insert(QStringLiteral("name"), name);
    if (!designation.isEmpty()) obj.insert(QStringLiteral("designation"), designation);
    if (!material.isEmpty()) obj.insert(QStringLiteral("material"), material);
    obj.insert(QStringLiteral("unit"), unit.isEmpty() ? QStringLiteral("pcs") : unit);
    if (massKg > 0.0) obj.insert(QStringLiteral("mass_kg"), massKg);
    if (sizeMm[0] > 0.0 || sizeMm[1] > 0.0 || sizeMm[2] > 0.0) obj.insert(QStringLiteral("size_mm"), vec3ToJson(sizeMm));
    if (!symbol2dBlock.isEmpty()) obj.insert(QStringLiteral("symbol_2d_block"), symbol2dBlock);
    if (!layer2d.isEmpty()) obj.insert(QStringLiteral("layer_2d"), layer2d);
    if (!cad3dShape.isEmpty()) obj.insert(QStringLiteral("cad_3d_shape"), cad3dShape);
    if (!cad3dRef.isEmpty()) obj.insert(QStringLiteral("cad_3d_ref"), cad3dRef);
    if (!ifcClass.isEmpty()) obj.insert(QStringLiteral("ifc_class"), ifcClass);
    if (!colorHex.isEmpty()) obj.insert(QStringLiteral("color_hex"), colorHex);
    if (!tags.isEmpty()) obj.insert(QStringLiteral("tags"), QJsonArray::fromStringList(tags));
    if (!portTemplates.isEmpty()) {
        QJsonArray pa;
        for (const AiComponentPortTemplate &pt : portTemplates) pa.append(pt.toJson());
        obj.insert(QStringLiteral("ports"), pa);
    }
    return obj;
}

bool AiComponentDescriptor::fromJson(const QJsonObject &obj, AiComponentDescriptor &out, QString *errOut)
{
    const QString cid = obj.value(QStringLiteral("component_id")).toString(
        obj.value(QStringLiteral("id")).toString()).trimmed();
    if (cid.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Описание компонента не содержит 'component_id'.");
        return false;
    }
    out = AiComponentDescriptor{};
    out.componentId = cid;
    out.domain = obj.value(QStringLiteral("domain")).toString().trimmed();
    out.kind = obj.value(QStringLiteral("kind")).toString().trimmed();
    out.name = obj.value(QStringLiteral("name")).toString().trimmed();
    out.designation = obj.value(QStringLiteral("designation")).toString().trimmed();
    out.material = obj.value(QStringLiteral("material")).toString().trimmed();
    out.unit = obj.value(QStringLiteral("unit")).toString(QStringLiteral("pcs")).trimmed();
    out.massKg = obj.value(QStringLiteral("mass_kg")).toDouble(0.0);
    readVec3(obj.value(QStringLiteral("size_mm")), out.sizeMm);
    out.symbol2dBlock = obj.value(QStringLiteral("symbol_2d_block")).toString().trimmed();
    out.layer2d = obj.value(QStringLiteral("layer_2d")).toString().trimmed();
    out.cad3dShape = obj.value(QStringLiteral("cad_3d_shape")).toString(QStringLiteral("box")).trimmed();
    out.cad3dRef = obj.value(QStringLiteral("cad_3d_ref")).toString().trimmed();
    out.ifcClass = obj.value(QStringLiteral("ifc_class")).toString().trimmed();
    out.colorHex = obj.value(QStringLiteral("color_hex")).toString().trimmed();
    for (const QJsonValue &tv : obj.value(QStringLiteral("tags")).toArray()) {
        const QString t = tv.toString().trimmed();
        if (!t.isEmpty()) out.tags.append(t);
    }
    for (const QJsonValue &pv : obj.value(QStringLiteral("ports")).toArray()) {
        AiComponentPortTemplate pt;
        if (!AiComponentPortTemplate::fromJson(pv.toObject(), pt, errOut)) {
            return false;
        }
        out.portTemplates.append(pt);
    }
    out.extra = unknownFields(obj, {
        QStringLiteral("component_id"), QStringLiteral("id"), QStringLiteral("domain"),
        QStringLiteral("kind"), QStringLiteral("name"), QStringLiteral("designation"),
        QStringLiteral("material"), QStringLiteral("unit"), QStringLiteral("mass_kg"),
        QStringLiteral("size_mm"), QStringLiteral("symbol_2d_block"), QStringLiteral("layer_2d"),
        QStringLiteral("cad_3d_shape"), QStringLiteral("cad_3d_ref"), QStringLiteral("ifc_class"),
        QStringLiteral("color_hex"), QStringLiteral("tags"), QStringLiteral("ports")
    });
    return true;
}

void AiComponentLibraryRegistry::clear()
{
    mComponents.clear();
}

void AiComponentLibraryRegistry::loadEmbeddedDefaults()
{
    auto addArr = [&](const QJsonArray &arr) {
        for (const QJsonValue &v : arr) {
            AiComponentDescriptor d;
            if (AiComponentDescriptor::fromJson(v.toObject(), d)) {
                d.source = QStringLiteral("embedded");
                registerComponent(d);
            }
        }
    };
    addArr(embeddedAecComponents());
    addArr(embeddedMechComponents());
}

void AiComponentLibraryRegistry::registerComponent(const AiComponentDescriptor &desc)
{
    if (desc.componentId.trimmed().isEmpty()) {
        return;
    }
    for (AiComponentDescriptor &existing : mComponents) {
        if (existing.componentId.compare(desc.componentId, Qt::CaseInsensitive) == 0) {
            existing = desc;
            return;
        }
    }
    mComponents.append(desc);
}

bool AiComponentLibraryRegistry::loadManifestFile(const QString &filePath, QString *errOut)
{
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть манифест компонентов: %1").arg(filePath);
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) *errOut = QStringLiteral("Некорректный JSON манифеста %1: %2").arg(filePath, pe.errorString());
        return false;
    }
    const QJsonObject root = doc.object();
    const QString defaultDomain = root.value(QStringLiteral("domain")).toString().trimmed();
    const QJsonArray comps = root.value(QStringLiteral("components")).toArray();
    for (const QJsonValue &cv : comps) {
        AiComponentDescriptor d;
        if (!AiComponentDescriptor::fromJson(cv.toObject(), d, errOut)) {
            return false;
        }
        if (d.domain.isEmpty()) d.domain = defaultDomain;
        d.source = QStringLiteral("manifest");
        registerComponent(d);
    }
    return true;
}

int AiComponentLibraryRegistry::loadManifestDirectory(const QString &dirPath, QStringList *errorsOut)
{
    const QDir dir(dirPath);
    if (!dir.exists()) {
        return 0;
    }
    const int before = mComponents.size();
    const QStringList files = dir.entryList(QStringList{QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    for (const QString &name : files) {
        QString err;
        if (!loadManifestFile(dir.filePath(name), &err) && errorsOut) {
            errorsOut->append(err);
        }
    }
    return std::max(0, static_cast<int>(mComponents.size()) - before);
}

bool AiComponentLibraryRegistry::hasComponent(const QString &componentId, bool includeHost) const
{
    for (const AiComponentDescriptor &c : mComponents) {
        if (c.componentId.compare(componentId, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    if (includeHost) {
        IAiHostBridge *host = AiHostRegistry::host();
        if (host && host->hasHostComponentLibrary()) {
            QJsonObject descObj;
            if (host->resolveHostComponent(componentId, QJsonObject{}, descObj, nullptr)) {
                return true;
            }
        }
    }
    return false;
}

bool AiComponentLibraryRegistry::resolveComponent(const QString &componentRef,
                                                  const QJsonObject &params,
                                                  AiComponentDescriptor &out,
                                                  QString *errOut,
                                                  bool includeHost) const
{
    const QString key = componentRef.trimmed();
    if (key.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("Пустая ссылка component_ref.");
        return false;
    }
    for (const AiComponentDescriptor &c : mComponents) {
        if (c.componentId.compare(key, Qt::CaseInsensitive) == 0) {
            out = c;
            return true;
        }
    }
    if (includeHost) {
        IAiHostBridge *host = AiHostRegistry::host();
        if (host && host->hasHostComponentLibrary()) {
            QJsonObject descObj;
            QString hostErr;
            if (host->resolveHostComponent(key, params, descObj, &hostErr)) {
                if (AiComponentDescriptor::fromJson(descObj, out, errOut)) {
                    out.source = QStringLiteral("host");
                    return true;
                }
                return false;
            }
            if (errOut && !hostErr.isEmpty()) *errOut = hostErr;
            return false;
        }
    }
    if (errOut) *errOut = QStringLiteral("Компонент '%1' не найден в реестре.").arg(key);
    return false;
}

QList<AiComponentDescriptor> AiComponentLibraryRegistry::queryComponents(const QString &domain,
                                                                         const QString &kind,
                                                                         const QString &tag,
                                                                         bool includeHost) const
{
    QList<AiComponentDescriptor> out;
    QSet<QString> seen;
    for (const AiComponentDescriptor &c : mComponents) {
        if (matchesFilter(c, domain, kind, tag)) {
            out.append(c);
            seen.insert(c.componentId.toLower());
        }
    }
    if (includeHost) {
        IAiHostBridge *host = AiHostRegistry::host();
        if (host && host->hasHostComponentLibrary()) {
            QJsonObject filter;
            if (!domain.isEmpty()) filter.insert(QStringLiteral("domain"), domain);
            if (!kind.isEmpty()) filter.insert(QStringLiteral("kind"), kind);
            if (!tag.isEmpty()) filter.insert(QStringLiteral("tag"), tag);
            const QJsonArray hostArr = host->queryHostComponents(filter);
            for (const QJsonValue &v : hostArr) {
                AiComponentDescriptor d;
                if (AiComponentDescriptor::fromJson(v.toObject(), d) &&
                    !seen.contains(d.componentId.toLower()) &&
                    matchesFilter(d, domain, kind, tag)) {
                    d.source = QStringLiteral("host");
                    seen.insert(d.componentId.toLower());
                    out.append(d);
                }
            }
        }
    }
    return out;
}

AiComponentExpandReport AiComponentLibraryRegistry::expandTwinComponents(AiBuildingIr &ir, bool includeHost) const
{
    AiComponentExpandReport rep;
    QSet<QString> existingPortIds;
    for (const AiTwinPort3d &pt : ir.ports) {
        existingPortIds.insert(pt.id.trimmed().toLower());
    }

    for (int i = 0; i < ir.nodes.size(); ++i) {
        QJsonObject node = ir.nodes.at(i).toObject();
        const QString ref = node.value(QStringLiteral("component_ref")).toString(
            node.value(QStringLiteral("cad_3d_ref")).toString()).trimmed();
        if (ref.isEmpty()) {
            continue;
        }
        AiComponentDescriptor desc;
        QString err;
        if (!resolveComponent(ref, node, desc, &err, includeHost)) {
            rep.warnings.append(QStringLiteral("node '%1': %2")
                                    .arg(node.value(QStringLiteral("id")).toString(), err));
            continue;
        }
        ++rep.expandedNodes;
        if (desc.source == QLatin1String("host")) {
            ++rep.hostResolvedCount;
        }

        // Fill only missing fields so explicit node overrides always win.
        if (node.value(QStringLiteral("kind")).toString().trimmed().isEmpty() && !desc.kind.isEmpty()) {
            node.insert(QStringLiteral("kind"), desc.kind);
        }
        if (node.value(QStringLiteral("name")).toString().trimmed().isEmpty() && !desc.name.isEmpty()) {
            node.insert(QStringLiteral("name"), desc.name);
        }
        if (node.value(QStringLiteral("designation")).toString().trimmed().isEmpty() && !desc.designation.isEmpty()) {
            node.insert(QStringLiteral("designation"), desc.designation);
        }
        if (node.value(QStringLiteral("material")).toString().trimmed().isEmpty() && !desc.material.isEmpty()) {
            node.insert(QStringLiteral("material"), desc.material);
        }
        if (!node.contains(QStringLiteral("mass_kg")) && desc.massKg > 0.0) {
            node.insert(QStringLiteral("mass_kg"), desc.massKg);
        }
        if (!node.contains(QStringLiteral("dx_mm")) && !node.contains(QStringLiteral("size_mm")) && desc.sizeMm[0] > 0.0) {
            node.insert(QStringLiteral("dx_mm"), desc.sizeMm[0]);
        }
        if (!node.contains(QStringLiteral("dy_mm")) && !node.contains(QStringLiteral("size_mm")) && desc.sizeMm[1] > 0.0) {
            node.insert(QStringLiteral("dy_mm"), desc.sizeMm[1]);
        }
        if (!node.contains(QStringLiteral("dz_mm")) && !node.contains(QStringLiteral("size_mm")) && desc.sizeMm[2] > 0.0) {
            node.insert(QStringLiteral("dz_mm"), desc.sizeMm[2]);
        }
        if (node.value(QStringLiteral("symbol_2d_block")).toString().trimmed().isEmpty() && !desc.symbol2dBlock.isEmpty()) {
            node.insert(QStringLiteral("symbol_2d_block"), desc.symbol2dBlock);
        }
        if (node.value(QStringLiteral("layer_2d")).toString().trimmed().isEmpty() && !desc.layer2d.isEmpty()) {
            node.insert(QStringLiteral("layer_2d"), desc.layer2d);
        }
        if (node.value(QStringLiteral("cad_3d_shape")).toString().trimmed().isEmpty() && !desc.cad3dShape.isEmpty()) {
            node.insert(QStringLiteral("cad_3d_shape"), desc.cad3dShape);
        }
        if (node.value(QStringLiteral("ifc_class")).toString().trimmed().isEmpty() && !desc.ifcClass.isEmpty()) {
            node.insert(QStringLiteral("ifc_class"), desc.ifcClass);
        }
        if (node.value(QStringLiteral("color_hex")).toString().trimmed().isEmpty() && !desc.colorHex.isEmpty()) {
            node.insert(QStringLiteral("color_hex"), desc.colorHex);
        }
        if (!node.contains(QStringLiteral("bom"))) {
            node.insert(QStringLiteral("bom"), QJsonObject{
                {QStringLiteral("designation"), desc.designation},
                {QStringLiteral("name"), node.value(QStringLiteral("name")).toString(desc.name)},
                {QStringLiteral("material"), node.value(QStringLiteral("material")).toString(desc.material)},
                {QStringLiteral("mass_kg"), node.value(QStringLiteral("mass_kg")).toDouble(desc.massKg)},
                {QStringLiteral("unit"), desc.unit.isEmpty() ? QStringLiteral("pcs") : desc.unit},
                {QStringLiteral("source"), desc.source}
            });
        }

        // Compute world origin for port transformation
        std::array<double, 3> worldOrigin{0.0, 0.0, 0.0};
        if (!readVec3(node.value(QStringLiteral("origin_mm")), worldOrigin)) {
            std::array<double, 3> pos{0.0, 0.0, 0.0};
            if (readVec3(node.value(QStringLiteral("position_mm")), pos)) {
                const double sx = node.value(QStringLiteral("dx_mm")).toDouble(desc.sizeMm[0]);
                const double sy = node.value(QStringLiteral("dy_mm")).toDouble(desc.sizeMm[1]);
                const double sz = node.value(QStringLiteral("dz_mm")).toDouble(desc.sizeMm[2]);
                worldOrigin = {pos[0] - 0.5 * sx, pos[1] - 0.5 * sy, pos[2] - 0.5 * sz};
            }
        }

        const QString nid = node.value(QStringLiteral("id")).toString().trimmed();
        for (const AiComponentPortTemplate &pt : desc.portTemplates) {
            const QString fullId = nid.isEmpty() ? pt.idSuffix : (nid + QLatin1Char('_') + pt.idSuffix);
            if (existingPortIds.contains(fullId.toLower())) {
                continue;
            }
            AiTwinPort3d p3;
            p3.id = fullId;
            p3.nodeId = nid;
            p3.positionMm = {
                worldOrigin[0] + pt.localOffsetMm[0],
                worldOrigin[1] + pt.localOffsetMm[1],
                worldOrigin[2] + pt.localOffsetMm[2]
            };
            p3.direction = pt.direction;
            p3.medium = pt.medium;
            p3.diameterMm = pt.diameterMm;
            p3.widthMm = pt.widthMm;
            p3.heightMm = pt.heightMm;
            ir.ports.append(p3);
            existingPortIds.insert(fullId.toLower());
            ++rep.addedPorts;
        }

        ir.nodes.replace(i, node);
    }

    return rep;
}

AiComponentLibraryRegistry AiComponentLibraryRegistry::createDefaultRegistry()
{
    AiComponentLibraryRegistry reg;
    reg.loadEmbeddedDefaults();
    const QString rel = QStringLiteral("contracts/v1/component_library");
    if (QDir(rel).exists()) {
        reg.loadManifestDirectory(rel, nullptr);
        return reg;
    }
    if (QCoreApplication::instance()) {
        QDir probe(QCoreApplication::applicationDirPath());
        for (int depth = 0; depth < 4; ++depth) {
            const QString cand = probe.filePath(rel);
            if (QDir(cand).exists()) {
                reg.loadManifestDirectory(cand, nullptr);
                break;
            }
            if (!probe.cdUp()) break;
        }
    }
    return reg;
}
