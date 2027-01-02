#include "AiBimEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiAgentService.h"
#include "AiExcelProEngine.h"
#include "AiReconciliationEngine.h"
#include "engineering/AiBcfIssueExporter.h"
#include "engineering/AiCalcInputReader.h"
#include "engineering/AiComponentLibraryRegistry.h"
#include "engineering/AiCrossSourceLinker.h"
#include "engineering/AiIfc2dSlicer.h"
#include "engineering/AiIfc3dSceneRenderer.h"
#include "engineering/AiIfcBuilder.h"
#include "engineering/AiIfcGeometryProvider.h"
#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiIfcRevisionDiffer.h"
#include "engineering/AiIfcStepFile.h"
#include "engineering/AiIncrementalDisciplineRegister.h"
#include "engineering/AiMepGraphCalcVerifier.h"
#include "engineering/AiMepGraphExtractor.h"
#include "engineering/AiPointCloudSlicer.h"
#include "engineering/AiSolidMesh.h"
#include "engineering/AiSpatialClashEngine.h"
#include "runtime/AiArtifactVisualReviewer.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>
#include <QtMath>
#include <algorithm>

namespace {

QJsonObject makeOk(const QJsonValue &res)
{
    return QJsonObject{{"ok", true}, {"result", res}};
}

QJsonObject makeError(const QString &msg)
{
    return QJsonObject{{"ok", false}, {"error", msg}};
}

struct IfcElementInfo {
    int stepId = 0;
    QString ifcClass;       // e.g. "IFCWALL"
    QString globalId;
    QString name;
    QString description;
    QString objectType;
    QString tag;
    QString longName;       // IfcSpace / IfcBuildingStorey
    QString storey;
    AiVec3d originM;
    bool hasPlacement = false;
    int psetCount = 0;
    bool hasClassification = false;
    QString classificationCode;
    bool hasLoadBearing = false;
    bool hasIsExternal = false;
    bool hasFireRating = false;
    double lengthM = 0.0;
    double areaM2 = 0.0;
    double volumeM3 = 0.0;
    double weightKg = 0.0;
    bool hasQuantities = false; // at least one IfcElementQuantity
};

struct ParsedIfcModel {
    QString filePath;
    QString fileName;
    qint64 fileSizeBytes = 0;
    QString schema;
    QString authoringApp;
    QString timestamp;
    QString organization;
    QString projectName;
    QString buildingName;

    QString lengthUnitLabel; // empty when the project does not name a length unit

    int projectCount = 0;
    int siteCount = 0;
    int buildingCount = 0;
    QList<QPair<QString, double>> storeys; // name, elevation (m)
    int entityCount = 0;
    QStringList warnings;            // the reading was incomplete or an assumption was made
    QStringList invalidRootIds;      // GlobalId outside the IFC alphabet, over all IfcRoot objects
    QStringList duplicateRootIds;    // GlobalId used by more than one IfcRoot object
    QMap<QString, int> notCountedClasses; // products with a shape that are not elements or rooms
    AiIfcModelIndex index;
    QList<IfcElementInfo> elements;
    QList<IfcElementInfo> spaces;
};

bool isStructuralOrEnclosingElement(const QString &ifcClass)
{
    return ifcClass.startsWith(QLatin1String("IFCWALL")) ||
           ifcClass.startsWith(QLatin1String("IFCSLAB")) ||
           ifcClass.startsWith(QLatin1String("IFCCOLUMN")) ||
           ifcClass.startsWith(QLatin1String("IFCBEAM")) ||
           ifcClass.startsWith(QLatin1String("IFCDOOR")) ||
           ifcClass.startsWith(QLatin1String("IFCWINDOW")) ||
           ifcClass == QLatin1String("IFCROOF") ||
           ifcClass == QLatin1String("IFCFOOTING");
}

QString russianCategoryForIfcClass(const QString &ifcClass)
{
    if (ifcClass.startsWith(QLatin1String("IFCWALL")) || ifcClass == QLatin1String("IFCCURTAINWALL")) return QStringLiteral("Стены и витражи");
    if (ifcClass.startsWith(QLatin1String("IFCSLAB"))) return QStringLiteral("Перекрытия и плиты");
    if (ifcClass == QLatin1String("IFCROOF")) return QStringLiteral("Кровля");
    if (ifcClass.startsWith(QLatin1String("IFCCOLUMN"))) return QStringLiteral("Колонны");
    if (ifcClass.startsWith(QLatin1String("IFCBEAM")) || ifcClass == QLatin1String("IFCMEMBER")) return QStringLiteral("Балки и стержни");
    if (ifcClass == QLatin1String("IFCFOOTING") || ifcClass == QLatin1String("IFCPILE")) return QStringLiteral("Фундаменты и сваи");
    if (ifcClass.startsWith(QLatin1String("IFCDOOR"))) return QStringLiteral("Двери");
    if (ifcClass.startsWith(QLatin1String("IFCWINDOW"))) return QStringLiteral("Окна");
    if (ifcClass.startsWith(QLatin1String("IFCSTAIR")) || ifcClass == QLatin1String("IFCRAMP") || ifcClass == QLatin1String("IFCRAILING")) return QStringLiteral("Лестницы, пандусы, ограждения");
    if (ifcClass == QLatin1String("IFCCOVERING")) return QStringLiteral("Отделка и покрытия");
    if (ifcClass == QLatin1String("IFCSPACE")) return QStringLiteral("Помещения");
    if (ifcClass.contains(QLatin1String("DUCT")) || ifcClass == QLatin1String("IFCAIRTERMINAL") || ifcClass == QLatin1String("IFCFAN") || ifcClass == QLatin1String("IFCDAMPER")) return QStringLiteral("Вентиляция (ОВ)");
    if (ifcClass.contains(QLatin1String("PIPE")) || ifcClass == QLatin1String("IFCSANITARYTERMINAL") || ifcClass == QLatin1String("IFCPUMP") || ifcClass == QLatin1String("IFCVALVE")) return QStringLiteral("Трубопроводы и ВК");
    if (ifcClass.contains(QLatin1String("CABLE")) || ifcClass == QLatin1String("IFCLIGHTFIXTURE") || ifcClass == QLatin1String("IFCELECTRICDISTRIBUTIONBOARD")) return QStringLiteral("Электроснабжение (ЭОМ)");
    if (aiIfcClassKind(ifcClass) == AiIfcClassKind::Distribution) return QStringLiteral("Инженерное оборудование и сети");
    if (ifcClass == QLatin1String("IFCBUILDINGELEMENTPROXY")) return QStringLiteral("Прокси-элементы (BuildingElementProxy)");
    return QStringLiteral("Прочие элементы (%1)").arg(ifcClass);
}

/// "IFCWALL x 3, IFCSLAB x 1"
QString countsText(const QMap<QString, int> &counts)
{
    QStringList l;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) l << QStringLiteral("%1 x %2").arg(it.key()).arg(it.value());
    return l.join(QStringLiteral(", "));
}

QJsonObject notCountedJson(const ParsedIfcModel &m)
{
    QJsonObject o;
    for (auto it = m.notCountedClasses.cbegin(); it != m.notCountedClasses.cend(); ++it) o.insert(it.key(), it.value());
    return o;
}

/// Objects with a GlobalId (subtypes of IfcRoot).
bool isRootObject(const AiStepRecord &r)
{
    if (aiIfcClassKind(r.type) != AiIfcClassKind::NotProduct) return true;
    static const QSet<QString> other = {
        QStringLiteral("IFCPROJECT"), QStringLiteral("IFCPROJECTLIBRARY"), QStringLiteral("IFCPROPERTYSET"),
        QStringLiteral("IFCELEMENTQUANTITY"), QStringLiteral("IFCGROUP"), QStringLiteral("IFCSYSTEM"), QStringLiteral("IFCZONE"),
        QStringLiteral("IFCDISTRIBUTIONSYSTEM"), QStringLiteral("IFCDISTRIBUTIONCIRCUIT"), QStringLiteral("IFCBUILDINGSYSTEM")
    };
    return r.type.startsWith(QLatin1String("IFCREL")) || other.contains(r.type) ||
           (r.type.endsWith(QLatin1String("TYPE")) && r.args.size() >= 9);
}

/// allowDefects: the entrance audit describes a wrong schema or unit itself, every other tool must refuse such a file.
bool parseIfcFile(const QString &filePath, ParsedIfcModel &out, QString *errOut, bool allowDefects = false,
                  const QString &revisionId = {})
{
    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        if (errOut) *errOut = QStringLiteral("IFC-файл не найден: %1").arg(filePath);
        return false;
    }
    if (fi.size() < 40) {
        if (errOut) *errOut = QStringLiteral("Файл слишком мал и не является корректной IFC-моделью (%1 байт).").arg(fi.size());
        return false;
    }
    if (fi.size() > 250LL * 1024LL * 1024LL) {
        if (errOut) *errOut = QStringLiteral("IFC-файл превышает лимит 250 МБ (%1 МБ).").arg(fi.size() / (1024 * 1024));
        return false;
    }
    {
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) {
            if (errOut) *errOut = QStringLiteral("Не удалось открыть IFC-файл: %1").arg(f.errorString());
            return false;
        }
        if (!f.read(512).contains("ISO-10303-21")) {
            if (errOut) *errOut = QStringLiteral("Файл не содержит заголовка ISO-10303-21 (это не текстовый STEP IFC-файл).");
            return false;
        }
    }

    out = ParsedIfcModel{};
    out.filePath = fi.absoluteFilePath();
    out.fileName = fi.fileName();
    out.fileSizeBytes = fi.size();

    AiIfcLoadOptions opts;
    opts.diagnosticMode = allowDefects;
    opts.fileId = fi.fileName();
    opts.revisionId = revisionId;
    out.index = AiIfcModelIndex::loadFromFile(filePath, opts);
    if (!out.index.isOk()) {
        if (errOut) *errOut = QStringLiteral("Не удалось прочитать IFC-файл: %1").arg(out.index.diagnostics().errorMessage);
        return false;
    }
    const AiStepFile &file = *out.index.stepFile();
    if (file.records.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В секции DATA IFC-файла не найдено ни одной сущности STEP.");
        return false;
    }

    out.entityCount = file.records.size();
    out.schema = file.schema;
    out.timestamp = file.timestamp;
    out.organization = file.organization;
    out.authoringApp = file.preprocessor.isEmpty() ? file.originatingSystem : file.preprocessor;
    out.warnings = out.index.diagnostics().warnings;
    out.notCountedClasses = out.index.diagnostics().notIndexedProducts;
    if (out.index.units()->hasLength) {
        static const QHash<QString, QString> ru = {
            {QStringLiteral("mm"), QStringLiteral("мм")}, {QStringLiteral("cm"), QStringLiteral("см")},
            {QStringLiteral("dm"), QStringLiteral("дм")}, {QStringLiteral("m"), QStringLiteral("м")},
            {QStringLiteral("km"), QStringLiteral("км")}, {QStringLiteral("in"), QStringLiteral("дюйм")},
            {QStringLiteral("ft"), QStringLiteral("фут")}};
        const QString label = out.index.lengthUnitLabel();
        out.lengthUnitLabel = ru.value(label, label);
    }
    out.storeys = out.index.storeys();

    QSet<QString> rootIds;
    QHash<int, QString> classCode;
    for (int id : file.order) {
        const AiStepRecord &r = *file.find(id);
        if (r.type == QLatin1String("IFCPROJECT")) {
            ++out.projectCount;
            if (out.projectName.isEmpty()) out.projectName = AiStepFile::text(r.arg(2));
        } else if (r.type == QLatin1String("IFCSITE")) {
            ++out.siteCount;
        } else if (r.type == QLatin1String("IFCBUILDING")) {
            ++out.buildingCount;
            if (out.buildingName.isEmpty()) out.buildingName = AiStepFile::text(r.arg(2));
        } else if (r.type == QLatin1String("IFCAPPLICATION") && out.authoringApp.isEmpty()) {
            out.authoringApp = QStringLiteral("%1 %2").arg(AiStepFile::text(r.arg(2)), AiStepFile::text(r.arg(1))).trimmed();
        } else if (r.type == QLatin1String("IFCRELASSOCIATESCLASSIFICATION")) {
            const AiStepRecord *c = file.find(r.arg(5));
            QString code = c ? AiStepFile::text(c->arg(1)) : QString();
            if (code.isEmpty() && c) code = AiStepFile::text(c->arg(2));
            if (code.isEmpty()) code = QStringLiteral("CLASSIFIED");
            for (int eid : AiStepFile::refs(r.arg(4))) classCode.insert(eid, code);
        }
        if (isRootObject(r)) {
            const QString gid = AiStepFile::text(r.arg(0));
            if (!aiIfcIsValidGlobalId(gid)) {
                out.invalidRootIds.append(gid.isEmpty() ? QStringLiteral("#%1 (%2)").arg(id).arg(r.type) : gid);
            }
            if (!gid.isEmpty()) {
                if (rootIds.contains(gid) && !out.duplicateRootIds.contains(gid)) out.duplicateRootIds.append(gid);
                rootIds.insert(gid);
            }
        }
    }

    auto hasProperty = [](const AiIfcIndexedElement &e, const char *name) {
        const QString n = QString::fromLatin1(name);
        for (const auto *props : {&e.instanceProperties, &e.typeProperties}) {
            for (auto it = props->cbegin(); it != props->cend(); ++it) {
                if (it.key().compare(n, Qt::CaseInsensitive) == 0) return true;
            }
        }
        return false;
    };
    for (const AiIfcIndexedElement &e : out.index.elements()) {
        const bool isSpace = e.ifcClass == QLatin1String("IFCSPACE");
        if (!isSpace && (!aiIfcIsElement(e.ifcClass) || e.ifcClass == QLatin1String("IFCVIRTUALELEMENT"))) {
            const AiStepRecord *r = file.find(e.address.stepId);
            const bool unknownClass = aiIfcClassKind(e.ifcClass) == AiIfcClassKind::NotProduct;
            if (unknownClass || (e.ifcClass == QLatin1String("IFCPROXY") && r && AiStepFile::ref(r->arg(6)) > 0)) {
                out.notCountedClasses[e.ifcClass]++;
            }
            continue;
        }
        IfcElementInfo info;
        info.stepId = e.address.stepId;
        info.ifcClass = e.ifcClass;
        info.globalId = e.address.globalId;
        info.name = e.name;
        info.description = e.description;
        info.objectType = e.objectType;
        info.tag = e.tag;
        info.longName = e.longName;
        info.storey = e.storeyName;
        info.originM = e.worldOriginMeters;
        info.hasPlacement = e.placementStepId > 0;
        info.psetCount = e.propertySets.size() + e.typePropertySets.size();
        info.hasLoadBearing = hasProperty(e, "LoadBearing");
        info.hasIsExternal = hasProperty(e, "IsExternal");
        info.hasFireRating = hasProperty(e, "FireRating");
        info.lengthM = e.lengthM;
        info.areaM2 = e.areaM2;
        info.volumeM3 = e.volumeM3;
        info.weightKg = e.weightKg;
        info.hasQuantities = !e.quantitySets.isEmpty();
        info.classificationCode = classCode.value(e.address.stepId, classCode.value(e.typeStepId));
        info.hasClassification = !info.classificationCode.isEmpty();
        (isSpace ? out.spaces : out.elements).append(info);
    }
    return true;
}

} // namespace

QString AiBimEngine::decodeStepString(const QString &raw)
{
    if (raw.isEmpty()) return {};
    QString out;
    out.reserve(raw.size());
    const int n = raw.size();
    for (int i = 0; i < n; ++i) {
        const QChar ch = raw.at(i);
        if (ch == QLatin1Char('\'') && i + 1 < n && raw.at(i + 1) == QLatin1Char('\'')) {
            out.append(QLatin1Char('\''));
            ++i;
            continue;
        }
        if (ch == QLatin1Char('\\') && i + 1 < n) {
            const QChar next = raw.at(i + 1);
            if (next == QLatin1Char('\\')) {
                out.append(QLatin1Char('\\'));
                ++i;
                continue;
            }
            // \S\D: the upper half of the current ISO 8859 page, character D + 0x80
            if (next == QLatin1Char('S') && i + 3 < n && raw.at(i + 2) == QLatin1Char('\\') && raw.at(i + 3).unicode() < 0x80) {
                out.append(QChar(static_cast<ushort>(raw.at(i + 3).unicode() + 0x80)));
                i += 3;
                continue;
            }
            // \X2\HHHH...\X0\ (UTF-16BE hex — used by Revit/Renga/Tekla for Cyrillic!)
            if (next == QLatin1Char('X') && i + 3 < n && raw.at(i + 2) == QLatin1Char('2') && raw.at(i + 3) == QLatin1Char('\\')) {
                const int endIdx = raw.indexOf(QLatin1String("\\X0\\"), i + 4);
                if (endIdx > i + 4) {
                    const QString hex = raw.mid(i + 4, endIdx - (i + 4));
                    for (int h = 0; h + 3 < hex.size(); h += 4) {
                        bool ok = false;
                        const ushort code = hex.mid(h, 4).toUShort(&ok, 16);
                        if (ok) out.append(QChar(code));
                    }
                    i = endIdx + 3;
                    continue;
                }
            }
            // \X4\HHHHHHHH...\X0\ (UTF-32BE)
            if (next == QLatin1Char('X') && i + 3 < n && raw.at(i + 2) == QLatin1Char('4') && raw.at(i + 3) == QLatin1Char('\\')) {
                const int endIdx = raw.indexOf(QLatin1String("\\X0\\"), i + 4);
                if (endIdx > i + 4) {
                    const QString hex = raw.mid(i + 4, endIdx - (i + 4));
                    for (int h = 0; h + 7 < hex.size(); h += 8) {
                        bool ok = false;
                        const uint cp = hex.mid(h, 8).toUInt(&ok, 16);
                        if (ok) {
                            char32_t c32 = static_cast<char32_t>(cp);
                            out.append(QString::fromUcs4(&c32, 1));
                        }
                    }
                    i = endIdx + 3;
                    continue;
                }
            }
            // \X\HH (single byte ISO-8859-1)
            if (next == QLatin1Char('X') && i + 4 < n && raw.at(i + 2) == QLatin1Char('\\')) {
                bool ok = false;
                const ushort code = raw.mid(i + 3, 2).toUShort(&ok, 16);
                if (ok) {
                    out.append(QChar(code));
                    i += 4;
                    continue;
                }
            }
        }
        out.append(ch);
    }
    return out;
}

QJsonObject AiBimEngine::auditIfcModel(const QJsonObject &args)
{
    const QString filePath = args.value("file_path").toString().trimmed();
    const QString secondModel = args.value(QStringLiteral("file_path_b")).toString().trimmed();
    if (args.value(QStringLiteral("clash_check")).toBool(false) || !secondModel.isEmpty()) {
        QJsonObject clashArgs = args;
        if (!secondModel.isEmpty() && !filePath.isEmpty()) {
            clashArgs.insert(QStringLiteral("file_path_a"), filePath);
            clashArgs.remove(QStringLiteral("file_path"));
        }
        return detectIfcClashes(clashArgs);
    }
    if (filePath.isEmpty()) {
        return makeError(QStringLiteral("Укажите file_path (или plot_id) к .ifc файлу для входного контроля МГЭ."));
    }

    ParsedIfcModel m;
    QString err;
    if (!parseIfcFile(filePath, m, &err, true)) {
        return makeError(err);
    }

    const QString expectedCode = args.value("expected_code").toString().trimmed();
    const int maxIssues = qBound(5, args.value("max_issues").toInt(50), 300);

    QJsonArray issues;
    int errorCount = 0;
    int warningCount = 0;
    auto addIssue = [&](const QString &severity, const QString &code, const QString &message, const QStringList &gids = {}) {
        if (severity == QLatin1String("error")) ++errorCount;
        else ++warningCount;
        if (issues.size() >= maxIssues) return;
        QJsonObject io{
            {"severity", severity},
            {"code", code},
            {"message", message}
        };
        if (!gids.isEmpty()) {
            QJsonArray ga;
            for (int i = 0; i < gids.size() && i < 15; ++i) ga.append(gids.at(i));
            io.insert("sample_global_ids", ga);
            io.insert("affected_count", gids.size());
        }
        issues.append(io);
    };

    // Check 1: Schema (IFC2X3 / IFC4 / IFC4X3)
    const QString schUp = m.schema.toUpper();
    const bool validSchema = schUp.startsWith(QLatin1String("IFC2X3")) ||
                             schUp.startsWith(QLatin1String("IFC4"));
    if (!validSchema) {
        addIssue(QStringLiteral("error"), QStringLiteral("invalid_schema"),
                 QStringLiteral("Нестандартная или отсутствующая схема IFC («%1»). Для МГЭ требуется IFC2X3 или IFC4.").arg(m.schema));
    }

    // Records that do not fit the declared schema: other programs refuse them or silently drop attributes
    QMap<QString, int> foreign, wrongCount;
    for (const AiStepRecord &r : std::as_const(m.index.stepFile()->records)) {
        const int expected = aiIfcAttributeCount(schUp, r.type);
        if (expected == -2) break; // schema without a table
        if (expected <= 0) ++foreign[r.type];
        else if (r.args.size() != expected) {
            ++wrongCount[QStringLiteral("%1: %2 вместо %3").arg(r.type, QString::number(r.args.size()), QString::number(expected))];
        }
    }
    if (!foreign.isEmpty()) {
        addIssue(QStringLiteral("error"), QStringLiteral("entity_not_in_schema"),
                 QStringLiteral("В файле есть записи, которых нет в схеме %1: %2.").arg(m.schema, countsText(foreign)));
    }
    if (!wrongCount.isEmpty()) {
        addIssue(QStringLiteral("error"), QStringLiteral("schema_attribute_count"),
                 QStringLiteral("Число атрибутов записей не соответствует схеме %1: %2.").arg(m.schema, countsText(wrongCount)));
    }

    // Check 2: Spatial hierarchy
    if (m.projectCount != 1) {
        addIssue(QStringLiteral("error"), QStringLiteral("invalid_project_count"),
                 QStringLiteral("Количество IfcProject = %1 (требуется ровно 1).").arg(m.projectCount));
    }
    if (m.siteCount == 0) {
        addIssue(QStringLiteral("warning"), QStringLiteral("missing_site"),
                 QStringLiteral("Отсутствует уровень пространственной иерархии IfcSite (Участок)."));
    }
    if (m.buildingCount == 0) {
        addIssue(QStringLiteral("error"), QStringLiteral("missing_building"),
                 QStringLiteral("Отсутствует уровень пространственной иерархии IfcBuilding (Здание/Сооружение)."));
    }
    if (m.storeys.isEmpty()) {
        addIssue(QStringLiteral("error"), QStringLiteral("missing_storeys"),
                 QStringLiteral("Отсутствуют этажи (IfcBuildingStorey) — элементы не привязаны к уровням."));
    }

    // Check 3: Units
    if (m.lengthUnitLabel.isEmpty()) {
        addIssue(QStringLiteral("warning"), QStringLiteral("missing_length_unit"),
                 QStringLiteral("В модели не найдены явные единицы длины SI (IfcSIUnit LENGTHUNIT)."));
    }

    for (const QString &w : std::as_const(m.warnings)) {
        addIssue(QStringLiteral("warning"), QStringLiteral("incomplete_reading"), w);
    }

    // Check 4: GlobalId uniqueness & validity over all IfcRoot objects
    const QStringList &invalidGids = m.invalidRootIds;
    const QStringList &duplicateGids = m.duplicateRootIds;
    QStringList orphanElemGids;
    QStringList unnamedElemGids;
    QStringList outlierGids;
    QStringList noPsetGids;
    QStringList missingStructAttrsGids;
    int classifiedCount = 0;
    int withPsetCount = 0;
    int structElemsCount = 0;

    for (const auto &el : m.elements) {
        if (el.storey.isEmpty()) {
            orphanElemGids.append(el.globalId.isEmpty() ? QStringLiteral("#%1").arg(el.stepId) : el.globalId);
        }
        if (el.name.trimmed().isEmpty()) {
            unnamedElemGids.append(el.globalId.isEmpty() ? QStringLiteral("#%1").arg(el.stepId) : el.globalId);
        }
        if (el.psetCount > 0) ++withPsetCount;
        else noPsetGids.append(el.globalId.isEmpty() ? QStringLiteral("#%1").arg(el.stepId) : el.globalId);

        if (el.hasClassification) ++classifiedCount;

        if (isStructuralOrEnclosingElement(el.ifcClass)) {
            ++structElemsCount;
            if (!el.hasLoadBearing && !el.hasIsExternal && !el.hasFireRating) {
                missingStructAttrsGids.append(el.globalId.isEmpty() ? QStringLiteral("#%1").arg(el.stepId) : el.globalId);
            }
        }

        const double xM = el.originM.x, yM = el.originM.y, zM = el.originM.z;
        if (el.hasPlacement) {
            if (qAbs(xM) > 5000.0 || qAbs(yM) > 5000.0 || qAbs(zM) > 1000.0) {
                outlierGids.append(QStringLiteral("%1 (%2, %3, %4 м)")
                                       .arg(el.globalId.isEmpty() ? QStringLiteral("#%1").arg(el.stepId) : el.globalId)
                                       .arg(xM, 0, 'f', 0)
                                       .arg(yM, 0, 'f', 0)
                                       .arg(zM, 0, 'f', 0));
            }
        }
    }

    QStringList unnamedSpaces;
    QStringList noAreaSpaces;
    for (const auto &sp : m.spaces) {
        if (sp.name.trimmed().isEmpty() && sp.longName.trimmed().isEmpty()) {
            unnamedSpaces.append(sp.globalId.isEmpty() ? QStringLiteral("#%1").arg(sp.stepId) : sp.globalId);
        }
        if (sp.areaM2 <= 0.0) {
            noAreaSpaces.append(sp.globalId.isEmpty() ? QStringLiteral("#%1").arg(sp.stepId) : sp.globalId);
        }
    }

    if (!invalidGids.isEmpty()) {
        addIssue(QStringLiteral("error"), QStringLiteral("invalid_global_id"),
                 QStringLiteral("Обнаружены объекты с пустым или некорректным GlobalId (нужны 22 символа алфавита IFC): %1 шт.").arg(invalidGids.size()),
                 invalidGids);
    }
    if (!duplicateGids.isEmpty()) {
        addIssue(QStringLiteral("error"), QStringLiteral("duplicate_global_id"),
                 QStringLiteral("Обнаружены дубликаты GlobalId (%1 уникальных повторов) — критично для входного контроля МГЭ!").arg(duplicateGids.size()),
                 duplicateGids);
    }
    if (!orphanElemGids.isEmpty()) {
        addIssue(QStringLiteral("error"), QStringLiteral("orphan_elements_no_storey"),
                 QStringLiteral("Найдены строительные/инженерные элементы без привязки к этажу (IfcRelContainedInSpatialStructure): %1 шт.").arg(orphanElemGids.size()),
                 orphanElemGids);
    }
    if (!outlierGids.isEmpty()) {
        addIssue(QStringLiteral("error"), QStringLiteral("coordinate_outliers"),
                 QStringLiteral("Найдены элементы с аномально далёкими координатами (> 5 км от начала / > 1 км по Z): %1 шт. Проверьте базовую точку модели.").arg(outlierGids.size()),
                 outlierGids);
    }
    if (!unnamedSpaces.isEmpty()) {
        addIssue(QStringLiteral("warning"), QStringLiteral("spaces_missing_name"),
                 QStringLiteral("Помещения (IfcSpace) без номера/наименования: %1 шт.").arg(unnamedSpaces.size()),
                 unnamedSpaces);
    }
    if (!noAreaSpaces.isEmpty()) {
        addIssue(QStringLiteral("warning"), QStringLiteral("spaces_missing_area"),
                 QStringLiteral("Помещения (IfcSpace) без выгруженных количеств площади (BaseQuantities): %1 шт.").arg(noAreaSpaces.size()),
                 noAreaSpaces);
    }
    if (!m.elements.isEmpty() && !noPsetGids.isEmpty()) {
        const int pctNoPset = qRound(100.0 * noPsetGids.size() / m.elements.size());
        addIssue(pctNoPset > 50 ? QStringLiteral("error") : QStringLiteral("warning"),
                 QStringLiteral("elements_without_psets"),
                 QStringLiteral("Элементы без наборов свойств PropertySets (Pset_*): %1 из %2 (%3%).")
                     .arg(noPsetGids.size()).arg(m.elements.size()).arg(pctNoPset),
                 noPsetGids);
    }
    if (structElemsCount > 0 && !missingStructAttrsGids.isEmpty()) {
        addIssue(QStringLiteral("warning"), QStringLiteral("missing_mge_structural_attrs"),
                 QStringLiteral("У %1 из %2 несущих/ограждающих элементов отсутствуют атрибуты LoadBearing / IsExternal / FireRating.")
                     .arg(missingStructAttrsGids.size()).arg(structElemsCount),
                 missingStructAttrsGids);
    }
    if (!m.elements.isEmpty() && classifiedCount == 0) {
        addIssue(QStringLiteral("warning"), QStringLiteral("missing_ksi_classification"),
                 QStringLiteral("В модели не найдено ни одной привязки классификатора (КСИ / МГЭ — IfcRelAssociatesClassification)."));
    }
    if (!unnamedElemGids.isEmpty()) {
        addIssue(QStringLiteral("warning"), QStringLiteral("unnamed_elements"),
                 QStringLiteral("Элементы с пустым атрибутом Name: %1 шт.").arg(unnamedElemGids.size()),
                 unnamedElemGids);
    }
    if (!expectedCode.isEmpty()) {
        const QString hay = (m.fileName + QLatin1Char(' ') + m.projectName + QLatin1Char(' ') + m.buildingName).toLower();
        if (!hay.contains(expectedCode.toLower())) {
            addIssue(QStringLiteral("warning"), QStringLiteral("code_mismatch"),
                     QStringLiteral("Ожидаемый шифр «%1» не найден ни в имени файла («%2»), ни в IfcProject/IfcBuilding.")
                         .arg(expectedCode, m.fileName));
        }
    }

    int score = 100 - errorCount * 18 - warningCount * 6;
    score = qBound(0, score, 100);
    const QString trafficLight = (errorCount > 0 || score < 60) ? QStringLiteral("red")
                               : (warningCount > 0 || score < 90 ? QStringLiteral("yellow") : QStringLiteral("green"));

    QJsonArray storeysArr;
    QStringList storeyListText;
    for (const auto &st : m.storeys) {
        storeysArr.append(QJsonObject{{"name", st.first}, {"elevation_m", qRound(st.second * 1000.0) / 1000.0}});
        storeyListText << QStringLiteral("%1 (отм. %2 м)").arg(st.first, QString::number(st.second, 'f', 2));
    }

    // Category breakdown
    QMap<QString, int> byCat;
    for (const auto &el : m.elements) byCat[russianCategoryForIfcClass(el.ifcClass)]++;
    QJsonObject byCatObj;
    for (auto it = byCat.cbegin(); it != byCat.cend(); ++it) byCatObj.insert(it.key(), it.value());

    // Pre-drafted Russian MGE BIM Help text (ready for update_bim_help!)
    const QJsonObject suggestedHelp{
        {"modeling_data", QStringLiteral("ЦИМ разработана в %1. Схема обмена: %2. Пространственная структура: %3 этаж(ей) (%4). Всего элементов: %5, помещений: %6.")
                              .arg(m.authoringApp.isEmpty() ? QStringLiteral("BIM-ПО") : m.authoringApp,
                                   m.schema.isEmpty() ? QStringLiteral("IFC") : m.schema)
                              .arg(m.storeys.size())
                              .arg(storeyListText.isEmpty() ? QStringLiteral("не заданы") : storeyListText.join(QStringLiteral(", ")))
                              .arg(m.elements.size()).arg(m.spaces.size())},
        {"transfer_data", QStringLiteral("Обменный формат: %1 (%2). Единицы длины: %3. Покрытие PropertySets: %4%, классификатор КСИ/МГЭ: %5%.")
                              .arg(m.fileName, m.schema.isEmpty() ? QStringLiteral("IFC") : m.schema,
                                   m.lengthUnitLabel.isEmpty() ? QStringLiteral("не указаны") : m.lengthUnitLabel)
                              .arg(m.elements.isEmpty() ? 0 : qRound(100.0 * withPsetCount / m.elements.size()))
                              .arg(m.elements.isEmpty() ? 0 : qRound(100.0 * classifiedCount / m.elements.size()))},
        {"design_data", QStringLiteral("Проект: %1. Здание/сооружение: %2. Статус входного контроля: %3 (%4/100; ошибок: %5, предупреждений: %6).")
                            .arg(m.projectName.isEmpty() ? QStringLiteral("—") : m.projectName,
                                 m.buildingName.isEmpty() ? QStringLiteral("—") : m.buildingName,
                                 trafficLight == QLatin1String("green") ? QStringLiteral("Готово для МГЭ")
                                     : (trafficLight == QLatin1String("yellow") ? QStringLiteral("Требуются уточнения") : QStringLiteral("Есть критичные ошибки МГЭ")))
                            .arg(score).arg(errorCount).arg(warningCount)}
    };

    QJsonObject res{
        {"engine", QStringLiteral("AiBimEngine C++ STEP/IFC Auditor")},
        {"file_path", QDir::toNativeSeparators(m.filePath)},
        {"file_name", m.fileName},
        {"file_size_bytes", m.fileSizeBytes},
        {"schema", m.schema},
        {"authoring_app", m.authoringApp},
        {"timestamp", m.timestamp},
        {"project_name", m.projectName},
        {"building_name", m.buildingName},
        {"length_unit", m.lengthUnitLabel},
        {"total_step_entities", m.entityCount},
        {"elements_count", m.elements.size()},
        {"spaces_count", m.spaces.size()},
        {"not_counted_products", notCountedJson(m)},
        {"warnings", QJsonArray::fromStringList(m.warnings)},
        {"storeys_count", m.storeys.size()},
        {"storeys", storeysArr},
        {"by_category", byCatObj},
        {"pset_coverage_pct", m.elements.isEmpty() ? 0 : qRound(100.0 * withPsetCount / m.elements.size())},
        {"classification_coverage_pct", m.elements.isEmpty() ? 0 : qRound(100.0 * classifiedCount / m.elements.size())},
        {"error_count", errorCount},
        {"warning_count", warningCount},
        {"readiness_score", score},
        {"traffic_light", trafficLight},
        {"mge_ready", errorCount == 0},
        {"issues", issues},
        {"suggested_bim_help", suggestedHelp}
    };

    // Optional Excel entrance-control report export
    const QString exportXlsx = args.value("export_report_xlsx").toString().trimmed();
    if (!exportXlsx.isEmpty()) {
        QJsonArray summaryRows{
            QJsonArray{QStringLiteral("Файл ЦИМ"), m.fileName},
            QJsonArray{QStringLiteral("Схема IFC"), m.schema},
            QJsonArray{QStringLiteral("ПО разработки"), m.authoringApp},
            QJsonArray{QStringLiteral("Этажей / Элементов / Помещений"),
                       QStringLiteral("%1 / %2 / %3").arg(m.storeys.size()).arg(m.elements.size()).arg(m.spaces.size())},
            QJsonArray{QStringLiteral("Оценка готовности к МГЭ"), QStringLiteral("%1 / 100 (%2)").arg(score).arg(trafficLight.toUpper())},
            QJsonArray{QStringLiteral("Критические ошибки / Предупреждения"), QStringLiteral("%1 / %2").arg(errorCount).arg(warningCount)}
        };
        QJsonArray issueRows;
        int idx = 1;
        for (const QJsonValue &iv : issues) {
            const QJsonObject io = iv.toObject();
            QStringList gids;
            for (const QJsonValue &gv : io.value("sample_global_ids").toArray()) gids << gv.toString();
            issueRows.append(QJsonArray{
                idx++,
                io.value("severity").toString() == QLatin1String("error") ? QStringLiteral("Ошибка") : QStringLiteral("Предупреждение"),
                io.value("code").toString(),
                io.value("message").toString(),
                gids.join(QStringLiteral(", "))
            });
        }
        const QJsonObject xlRes = AiExcelProEngine::buildExcelPro(QJsonObject{
            {"output_path", exportXlsx},
            {"sheets", QJsonArray{
                QJsonObject{
                    {"name", QStringLiteral("Сводка МГЭ")},
                    {"headers", QJsonArray{QStringLiteral("Параметр"), QStringLiteral("Значение")}},
                    {"rows", summaryRows}
                },
                QJsonObject{
                    {"name", QStringLiteral("Ведомость замечаний")},
                    {"headers", QJsonArray{QStringLiteral("№"), QStringLiteral("Критичность"), QStringLiteral("Код"), QStringLiteral("Описание"), QStringLiteral("Примеры GlobalId")}},
                    {"rows", issueRows}
                }
            }}
        });
        if (xlRes.value("ok").toBool()) {
            const QString saved = xlRes.value("result").toObject().value("output_path").toString(exportXlsx);
            res.insert("report_xlsx_path", saved);
            res.insert("output_path", saved);
        }
    }

    return makeOk(res);
}

QJsonObject AiBimEngine::extractIfcBoq(const QJsonObject &args)
{
    const QString filePath = args.value("file_path").toString().trimmed();
    if (filePath.isEmpty()) {
        return makeError(QStringLiteral("Укажите file_path (или plot_id) к .ifc файлу для извлечения ВОР и экспликации."));
    }

    ParsedIfcModel m;
    QString err;
    if (!parseIfcFile(filePath, m, &err)) {
        return makeError(err);
    }

    const bool groupByStorey = args.value("group_by_storey").toBool(true);

    // Quantities of the exporter come first. Where a file has none, the volume of the body is used and marked as such.
    const AiIfcGeometryProviderReport geom = AiIfcGeometryProvider::extractFromIfcFile(filePath, m.index);
    QSet<int> wholes;
    for (const AiIfcIndexedElement &e : m.index.elements()) if (e.parentStepId > 0) wholes.insert(e.parentStepId);
    int volumeFromBody = 0, roomsFromBody = 0;
    QMap<QString, int> noVolume, noAreaLength;
    auto body = [&](const IfcElementInfo &e) -> const AiIfcElementGeometry * {
        const AiIfcElementGeometry *g = geom.findByStepId(e.stepId);
        return g && g->hasSolid && g->accuracy == AiIfcGeometryAccuracy::ExactSubset ? g : nullptr;
    };

    // 1. Rooms explication (IfcSpace)
    QJsonArray roomsArr;
    double totalRoomArea = 0.0;
    double totalRoomVol = 0.0;
    int roomsWithoutArea = 0;
    for (auto &sp : m.spaces) {
        QString source = QStringLiteral("quantities");
        if (sp.areaM2 <= 0.0 || sp.volumeM3 <= 0.0) {
            if (const AiIfcElementGeometry *g = body(sp)) {
                double floor = 0.0;
                for (const AiFace3d &f : g->solidFaces) if (f.normal.z < -0.9999) floor += AiSolid::faceArea(f);
                if (sp.areaM2 <= 0.0) sp.areaM2 = floor;
                if (sp.volumeM3 <= 0.0) sp.volumeM3 = g->netVolumeM3;
                source = sp.hasQuantities ? QStringLiteral("quantities_and_geometry") : QStringLiteral("geometry");
                ++roomsFromBody;
            }
            if (sp.areaM2 <= 0.0) {
                source = QStringLiteral("none");
                ++roomsWithoutArea;
            }
        }
        totalRoomArea += sp.areaM2;
        totalRoomVol += sp.volumeM3;
        roomsArr.append(QJsonObject{
            {"storey", sp.storey.isEmpty() ? QStringLiteral("Без этажа") : sp.storey},
            {"number", sp.name},
            {"name", sp.longName.isEmpty() ? sp.name : sp.longName},
            {"area_m2", qRound(sp.areaM2 * 100.0) / 100.0},
            {"volume_m3", qRound(sp.volumeM3 * 100.0) / 100.0},
            {"quantity_source", source},
            {"global_id", sp.globalId}
        });
    }

    // 2. Elements BOQ grouped by (category, ifcClass, type/name, optional storey)
    struct BoqRow {
        QString category;
        QString ifcClass;
        QString itemName;
        QString storey;
        int count = 0;
        double lengthM = 0.0;
        double areaM2 = 0.0;
        double volumeM3 = 0.0;
        int volumeFromBody = 0;
        int withoutVolume = 0;
    };
    QMap<QString, BoqRow> grouped;
    QMap<QString, int> byCategoryCounts;

    for (const auto &el : m.elements) {
        const QString cat = russianCategoryForIfcClass(el.ifcClass);
        byCategoryCounts[cat]++;
        const QString dispName = !el.objectType.isEmpty() ? el.objectType
                               : (!el.name.isEmpty() ? el.name : el.ifcClass);
        const QString st = groupByStorey ? (el.storey.isEmpty() ? QStringLiteral("Без этажа") : el.storey) : QStringLiteral("Все этажи");
        const QString key = cat + QLatin1Char('|') + el.ifcClass + QLatin1Char('|') + dispName + QLatin1Char('|') + st;
        auto &r = grouped[key];
        if (r.count == 0) {
            r.category = cat;
            r.ifcClass = el.ifcClass;
            r.itemName = dispName;
            r.storey = st;
        }
        r.count++;
        r.lengthM += el.lengthM;
        r.areaM2 += el.areaM2;
        if (el.volumeM3 > 0.0) {
            r.volumeM3 += el.volumeM3;
        } else if (const AiIfcElementGeometry *g = body(el)) {
            r.volumeM3 += g->netVolumeM3;
            r.volumeFromBody++;
            ++volumeFromBody;
        } else if (!wholes.contains(el.stepId)) { // the parts of an assembly carry its volume
            r.withoutVolume++;
            noVolume[el.ifcClass]++;
        }
        if (!el.hasQuantities && !wholes.contains(el.stepId)) noAreaLength[el.ifcClass]++;
    }

    QJsonArray boqArr;
    int totalElements = 0;
    for (const auto &r : grouped) {
        totalElements += r.count;
        boqArr.append(QJsonObject{
            {"category", r.category},
            {"ifc_class", r.ifcClass},
            {"name", r.itemName},
            {"storey", r.storey},
            {"count", r.count},
            {"length_m", qRound(r.lengthM * 100.0) / 100.0},
            {"area_m2", qRound(r.areaM2 * 100.0) / 100.0},
            {"volume_m3", qRound(r.volumeM3 * 1000.0) / 1000.0},
            {"volume_from_geometry_count", r.volumeFromBody},
            {"without_volume_count", r.withoutVolume}
        });
    }

    QStringList warnings = m.warnings;
    if (volumeFromBody > 0) {
        warnings << QStringLiteral("В файле нет объёма для %1 элементов: он рассчитан по их телу.").arg(volumeFromBody);
    }
    if (roomsFromBody > 0) {
        warnings << QStringLiteral("В файле нет площади или объёма для %1 помещений: они рассчитаны по телу помещения.").arg(roomsFromBody);
    }
    if (roomsWithoutArea > 0) warnings << QStringLiteral("Площадь не определена для %1 помещений, в итог они не вошли.").arg(roomsWithoutArea);
    if (!noVolume.isEmpty()) {
        warnings << QStringLiteral("Объём не определён (нет количеств и точного тела), в итог не вошли: %1.").arg(countsText(noVolume));
    }
    if (!noAreaLength.isEmpty()) {
        warnings << QStringLiteral("Элементы без количеств в файле, длина и площадь для них не заполнены: %1.").arg(countsText(noAreaLength));
    }
    if (!m.notCountedClasses.isEmpty()) {
        warnings << QStringLiteral("Объекты, которые не относятся к элементам и помещениям, не учтены в ВОР: %1.").arg(countsText(m.notCountedClasses));
    }

    QJsonObject byCatObj;
    for (auto it = byCategoryCounts.cbegin(); it != byCategoryCounts.cend(); ++it) {
        byCatObj.insert(it.key(), it.value());
    }

    QJsonObject res{
        {"engine", QStringLiteral("AiBimEngine C++ IFC BOQ Extractor")},
        {"file_path", QDir::toNativeSeparators(m.filePath)},
        {"file_name", m.fileName},
        {"schema", m.schema},
        {"rooms_count", roomsArr.size()},
        {"total_room_area_m2", qRound(totalRoomArea * 100.0) / 100.0},
        {"total_room_volume_m3", qRound(totalRoomVol * 100.0) / 100.0},
        {"rooms", roomsArr},
        {"total_elements", totalElements},
        {"boq_rows_count", boqArr.size()},
        {"by_category", byCatObj},
        {"elements_boq", boqArr},
        {"not_counted_products", notCountedJson(m)},
        {"warnings", QJsonArray::fromStringList(warnings)}
    };

    const QString outXlsx = args.value("output_xlsx").toString(args.value("output_path").toString()).trimmed();
    if (!outXlsx.isEmpty()) {
        QJsonArray sheets;
        if (!roomsArr.isEmpty()) {
            QJsonArray rRows;
            int idx = 1;
            for (const QJsonValue &rv : roomsArr) {
                const QJsonObject ro = rv.toObject();
                rRows.append(QJsonArray{
                    idx++, ro.value("storey").toString(), ro.value("number").toString(),
                    ro.value("name").toString(), ro.value("area_m2").toDouble(), ro.value("volume_m3").toDouble()
                });
            }
            const int lastRow = rRows.size() + 1;
            rRows.append(QJsonArray{
                QString(), QString(), QString(), QStringLiteral("ИТОГО"),
                QStringLiteral("=SUM(E2:E%1)").arg(lastRow),
                QStringLiteral("=SUM(F2:F%1)").arg(lastRow)
            });
            sheets.append(QJsonObject{
                {"name", QStringLiteral("Экспликация помещений")},
                {"headers", QJsonArray{QStringLiteral("№"), QStringLiteral("Этаж"), QStringLiteral("Номер"), QStringLiteral("Наименование"), QStringLiteral("Площадь, м²"), QStringLiteral("Объём, м³")}},
                {"rows", rRows}
            });
        }
        {
            QJsonArray eRows;
            int idx = 1;
            for (const QJsonValue &bv : boqArr) {
                const QJsonObject bo = bv.toObject();
                eRows.append(QJsonArray{
                    idx++, bo.value("category").toString(), bo.value("name").toString(),
                    bo.value("storey").toString(), bo.value("count").toInt(),
                    bo.value("length_m").toDouble(), bo.value("area_m2").toDouble(), bo.value("volume_m3").toDouble()
                });
            }
            if (!eRows.isEmpty()) {
                const int lastRow = eRows.size() + 1;
                eRows.append(QJsonArray{
                    QString(), QString(), QStringLiteral("ИТОГО"), QString(),
                    QStringLiteral("=SUM(E2:E%1)").arg(lastRow),
                    QStringLiteral("=SUM(F2:F%1)").arg(lastRow),
                    QStringLiteral("=SUM(G2:G%1)").arg(lastRow),
                    QStringLiteral("=SUM(H2:H%1)").arg(lastRow)
                });
            }
            sheets.append(QJsonObject{
                {"name", QStringLiteral("ВОР элементов ЦИМ")},
                {"headers", QJsonArray{QStringLiteral("№"), QStringLiteral("Категория"), QStringLiteral("Элемент / Тип"), QStringLiteral("Этаж"), QStringLiteral("Кол-во, шт."), QStringLiteral("Длина, м"), QStringLiteral("Площадь, м²"), QStringLiteral("Объём, м³")}},
                {"rows", eRows}
            });
        }
        if (!warnings.isEmpty()) {
            QJsonArray notes;
            for (const QString &w : std::as_const(warnings)) notes.append(QJsonArray{notes.size() + 1, w});
            sheets.append(QJsonObject{
                {"name", QStringLiteral("Примечания")},
                {"headers", QJsonArray{QStringLiteral("№"), QStringLiteral("Примечание")}},
                {"rows", notes}
            });
        }
        const QJsonObject xlRes = AiExcelProEngine::buildExcelPro(QJsonObject{
            {"output_path", outXlsx},
            {"sheets", sheets}
        });
        if (!xlRes.value("ok").toBool()) {
            return QJsonObject{
                {"ok", false},
                {"error", QStringLiteral("ВОР рассчитана, но файл Excel не записан: %1").arg(xlRes.value("error").toString())},
                {"result", res}
            };
        }
        if (xlRes.value("ok").toBool()) {
            const QString saved = xlRes.value("result").toObject().value("output_path").toString(outXlsx);
            res.insert("output_path", saved);
            res.insert("output_xlsx", saved);
        }
    }

    return makeOk(res);
}

QJsonObject AiBimEngine::diffIfcModels(const QJsonObject &args)
{
    const QString oldPath = args.value("file_path_old").toString(args.value("file_old").toString()).trimmed();
    const QString newPath = args.value("file_path_new").toString(args.value("file_new").toString()).trimmed();
    if (oldPath.isEmpty() || newPath.isEmpty()) {
        return makeError(QStringLiteral("Укажите оба файла IFC: file_path_old и file_path_new (или plot_id_old + plot_id_new / plot_id)."));
    }

    ParsedIfcModel mOld, mNew;
    QString err;
    if (!parseIfcFile(oldPath, mOld, &err, false, QStringLiteral("old"))) return makeError(QStringLiteral("Старая версия IFC: %1").arg(err));
    if (!parseIfcFile(newPath, mNew, &err, false, QStringLiteral("new"))) return makeError(QStringLiteral("Новая версия IFC: %1").arg(err));

    const int maxChanges = qBound(10, args.value("max_changes").toInt(80), 500);

    AiIfcDiffOptions diffOpts;
    diffOpts.positionTolMeters = qMax(1e-6, args.value(QStringLiteral("position_tol_m")).toDouble(1e-3));
    diffOpts.quantityTol = qMax(1e-6, args.value(QStringLiteral("quantity_tol")).toDouble(1e-4));
    diffOpts.trackPropertyChanges = args.value(QStringLiteral("track_property_changes")).toBool(true);
    diffOpts.trackQuantityChanges = args.value(QStringLiteral("track_quantity_changes")).toBool(true);
    const AiIfcDiffReport revDiff = AiIfcRevisionDiffer::compare(mOld.index, mNew.index, diffOpts);
    if (!revDiff.ok) return makeError(revDiff.errorMessage);

    // A GlobalId used twice in either file cannot be matched: such elements are listed in the warnings.
    QSet<QString> ambiguous;
    for (const AiIfcIdentityWarning &w : revDiff.identityWarnings) if (!w.globalId.isEmpty()) ambiguous.insert(w.globalId);
    auto indexAll = [&ambiguous](const ParsedIfcModel &m) {
        QMap<QString, IfcElementInfo> map; // sorted: the lists cut by max_changes are the same in every run
        for (const auto *list : {&m.elements, &m.spaces}) {
            for (const auto &e : *list) if (!e.globalId.isEmpty() && !ambiguous.contains(e.globalId)) map.insert(e.globalId, e);
        }
        return map;
    };
    const QMap<QString, IfcElementInfo> oldMap = indexAll(mOld);
    const QMap<QString, IfcElementInfo> newMap = indexAll(mNew);

    // Changes of placement, body and properties, from the detailed comparison.
    QHash<QString, QStringList> detailed;
    QJsonArray movedArr;
    for (const AiIfcDiffEntry &e : revDiff.entries) {
        QStringList d;
        if (e.changeKinds.contains(AiIfcDiffChangeKind::Moved)) {
            if (movedArr.size() < maxChanges) movedArr.append(e.toJson());
            auto at = [](const AiVec3d &p) {
                return QStringLiteral("[%1,%2,%3]").arg(p.x, 0, 'f', 2).arg(p.y, 0, 'f', 2).arg(p.z, 0, 'f', 2);
            };
            d << QStringLiteral("перемещение: %1 м (%2 → %3)").arg(QString::number(e.moveDistanceMeters, 'f', 3), at(e.oldOriginMeters), at(e.newOriginMeters));
        }
        if (e.changeKinds.contains(AiIfcDiffChangeKind::Rotated)) d << QStringLiteral("поворот: %1°").arg(e.rotationDegrees, 0, 'f', 2);
        if (e.changeKinds.contains(AiIfcDiffChangeKind::GeometryChanged)) d << e.geometryChange;
        for (const AiIfcPropertyDelta &p : e.propertyDeltas) {
            d << QStringLiteral("свойство %1.%2: «%3» → «%4»").arg(p.propertySet, p.key, p.oldValue, p.newValue);
        }
        if (e.oldType != e.newType) d << QStringLiteral("типоразмер: «%1» → «%2»").arg(e.oldType, e.newType);
        for (const AiIfcQuantityDelta &q : e.quantityDeltas) {
            const bool len = q.quantityName == QLatin1String("length_m"), area = q.quantityName == QLatin1String("area_m2"), vol = q.quantityName == QLatin1String("volume_m3");
            d << QStringLiteral("%1: %2 → %3 %4")
                     .arg(len ? QStringLiteral("длина") : area ? QStringLiteral("площадь") : vol ? QStringLiteral("объём") : QStringLiteral("масса"),
                          QString::number(q.oldValue, 'f', 3), QString::number(q.newValue, 'f', 3),
                          len ? QStringLiteral("м") : area ? QStringLiteral("м²") : vol ? QStringLiteral("м³") : QStringLiteral("кг"));
        }
        if (!d.isEmpty()) detailed.insert(e.globalId, d);
    }

    QJsonArray addedArr, deletedArr, modifiedArr;
    int addedCount = 0, deletedCount = 0, modifiedCount = 0, unchangedCount = 0;
    QMap<QString, QJsonObject> byClass;

    auto bumpClass = [&](const QString &cls, const char *field) {
        QJsonObject o = byClass.value(cls, QJsonObject{{"added", 0}, {"deleted", 0}, {"modified", 0}});
        o.insert(QLatin1String(field), o.value(QLatin1String(field)).toInt() + 1);
        byClass.insert(cls, o);
    };

    for (auto it = newMap.cbegin(); it != newMap.cend(); ++it) {
        const QString &gid = it.key();
        const IfcElementInfo &ne = it.value();
        if (!oldMap.contains(gid)) {
            ++addedCount;
            bumpClass(ne.ifcClass, "added");
            if (addedArr.size() < maxChanges) {
                addedArr.append(QJsonObject{
                    {"global_id", gid}, {"ifc_class", ne.ifcClass},
                    {"category", russianCategoryForIfcClass(ne.ifcClass)},
                    {"name", ne.name}, {"storey", ne.storey}
                });
            }
            continue;
        }
        const IfcElementInfo &oe = oldMap.value(gid);
        QStringList deltas;
        if (oe.ifcClass != ne.ifcClass) deltas << QStringLiteral("класс: %1 → %2").arg(oe.ifcClass, ne.ifcClass);
        if (oe.name != ne.name) deltas << QStringLiteral("имя: «%1» → «%2»").arg(oe.name, ne.name);
        if (oe.objectType != ne.objectType) deltas << QStringLiteral("тип: «%1» → «%2»").arg(oe.objectType, ne.objectType);
        if (oe.storey != ne.storey) deltas << QStringLiteral("этаж: «%1» → «%2»").arg(oe.storey, ne.storey);
        if (oe.psetCount != ne.psetCount) deltas << QStringLiteral("PropertySets: %1 → %2").arg(oe.psetCount).arg(ne.psetCount);
        deltas << detailed.take(gid);

        if (!deltas.isEmpty()) {
            ++modifiedCount;
            bumpClass(ne.ifcClass, "modified");
            if (modifiedArr.size() < maxChanges) {
                modifiedArr.append(QJsonObject{
                    {"global_id", gid}, {"ifc_class", ne.ifcClass},
                    {"category", russianCategoryForIfcClass(ne.ifcClass)},
                    {"name", ne.name}, {"storey", ne.storey},
                    {"changes", QJsonArray::fromStringList(deltas)}
                });
            }
        } else {
            ++unchangedCount;
        }
    }

    for (auto it = oldMap.cbegin(); it != oldMap.cend(); ++it) {
        if (!newMap.contains(it.key())) {
            const IfcElementInfo &oe = it.value();
            ++deletedCount;
            bumpClass(oe.ifcClass, "deleted");
            if (deletedArr.size() < maxChanges) {
                deletedArr.append(QJsonObject{
                    {"global_id", it.key()}, {"ifc_class", oe.ifcClass},
                    {"category", russianCategoryForIfcClass(oe.ifcClass)},
                    {"name", oe.name}, {"storey", oe.storey}
                });
            }
        }
    }

    QJsonObject byClassObj;
    for (auto it = byClass.cbegin(); it != byClass.cend(); ++it) byClassObj.insert(it.key(), it.value());

    // Openings, storeys and other products outside the bill of quantities changed as well.
    int otherModified = 0;
    for (const AiIfcDiffEntry &e : revDiff.entries) {
        if (!detailed.contains(e.globalId)) continue;
        ++otherModified;
        bumpClass(e.ifcClass.toUpper(), "modified");
        if (modifiedArr.size() < maxChanges) {
            modifiedArr.append(QJsonObject{
                {"global_id", e.globalId}, {"ifc_class", e.ifcClass.toUpper()},
                {"category", russianCategoryForIfcClass(e.ifcClass.toUpper())},
                {"name", e.name}, {"storey", e.newStorey},
                {"changes", QJsonArray::fromStringList(detailed.value(e.globalId))}
            });
        }
    }
    modifiedCount += otherModified;
    auto countOther = [&](AiIfcDiffChangeKind kind, const QMap<QString, IfcElementInfo> &known) {
        int n = 0;
        for (const AiIfcDiffEntry &e : revDiff.entries) if (e.primaryKind == kind && !known.contains(e.globalId)) ++n;
        return n;
    };
    const int otherAdded = countOther(AiIfcDiffChangeKind::Added, newMap), otherDeleted = countOther(AiIfcDiffChangeKind::Removed, oldMap);

    QStringList warnings;
    for (const QString &w : mOld.warnings) warnings << QStringLiteral("Старая версия: ") + w;
    for (const QString &w : mNew.warnings) warnings << QStringLiteral("Новая версия: ") + w;
    warnings += revDiff.warnings;
    if (addedCount > maxChanges || deletedCount > maxChanges || modifiedCount > maxChanges || revDiff.movedCount > maxChanges) {
        warnings << QStringLiteral("В списках показаны первые %1 изменений каждого вида, счётчики полные.").arg(maxChanges);
    }

    QJsonObject resObj{
        {"engine", QStringLiteral("AiBimEngine C++ IFC GlobalId + Geometric Revision Diff")},
        {"old_file", mOld.fileName},
        {"new_file", mNew.fileName},
        {"old_elements_total", mOld.elements.size() + mOld.spaces.size()},
        {"new_elements_total", mNew.elements.size() + mNew.spaces.size()},
        {"added_count", addedCount},
        {"deleted_count", deletedCount},
        {"modified_count", modifiedCount},
        {"moved_count", revDiff.movedCount},
        {"rotated_count", revDiff.rotatedCount},
        {"geometry_changed_count", revDiff.geometryChangedCount},
        {"property_changed_count", revDiff.propertyChangedCount},
        {"other_objects_added_count", otherAdded},
        {"other_objects_deleted_count", otherDeleted},
        {"step_renumbered_count", revDiff.stepRenumberedCount},
        {"unchanged_count", unchangedCount},
        {"has_changes", (addedCount + deletedCount + modifiedCount + otherAdded + otherDeleted) > 0},
        {"summary_by_class", byClassObj},
        {"added", addedArr},
        {"deleted", deletedArr},
        {"modified", modifiedArr},
        {"moved", movedArr},
        {"warnings", QJsonArray::fromStringList(warnings)},
        {"revision_diff", revDiff.toJson()}
    };
    return makeOk(resObj);
}

QJsonObject AiBimEngine::buildIfcFromTwin(const QJsonObject &args)
{
    AiBuildingIr ir;
    QString resolvedTwinPath;
    QString err;

    const QString fp = args.value(QStringLiteral("file_path")).toString().trimmed();
    const QString folderPath = args.value(QStringLiteral("folder_path")).toString().trimmed();
    const QJsonValue inlineVal = args.value(QStringLiteral("twin_json"));

    if (!fp.isEmpty()) {
        resolvedTwinPath = fp;
        if (!AiBuildingIr::loadFromFile(fp, ir, &err)) {
            return makeError(err.isEmpty() ? QStringLiteral("Ошибка загрузки project_twin.json.") : err);
        }
    } else if (!folderPath.isEmpty()) {
        const QString found = AiProjectTwinSync::findProjectTwinInFolder(folderPath, true);
        if (found.isEmpty()) {
            return makeError(QStringLiteral("В папке '%1' не найден файл project_twin.json.").arg(folderPath));
        }
        resolvedTwinPath = found;
        if (!AiBuildingIr::loadFromFile(found, ir, &err)) {
            return makeError(err.isEmpty() ? QStringLiteral("Ошибка загрузки project_twin.json.") : err);
        }
    } else if (inlineVal.isObject()) {
        if (!AiBuildingIr::fromJson(inlineVal.toObject(), ir, &err)) {
            return makeError(err.isEmpty() ? QStringLiteral("Ошибка разбора twin_json.") : err);
        }
    } else {
        return makeError(QStringLiteral("Укажите file_path, folder_path или twin_json для экспорта IFC4."));
    }

    QString outPath = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (!outPath.isEmpty() && QFileInfo(outPath).isRelative()) {
        QString baseRoot = folderPath;
        if (baseRoot.isEmpty() && !resolvedTwinPath.isEmpty()) {
            const QDir twinDir = QFileInfo(resolvedTwinPath).absoluteDir();
            baseRoot = (twinDir.dirName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) == 0)
                ? QFileInfo(twinDir.absolutePath()).absolutePath()
                : twinDir.absolutePath();
        }
        if (!baseRoot.isEmpty()) {
            outPath = QDir(baseRoot).filePath(outPath);
        }
    }
    if (outPath.isEmpty()) {
        const QString slug = ir.computeModelSha256().left(10);
        outPath = QDir(QDir::tempPath()).filePath(QStringLiteral("aicore_twin_%1.ifc").arg(slug.isEmpty() ? QStringLiteral("model") : slug));
    }

    AiIfcBuildOptions opts;
    opts.outputPath = outPath;
    const QString schemaArg = args.value(QStringLiteral("schema")).toString().trimmed();
    if (!schemaArg.isEmpty()) opts.schema = schemaArg;
    const QString authorArg = args.value(QStringLiteral("author")).toString().trimmed();
    if (!authorArg.isEmpty()) opts.author = authorArg;
    const QString orgArg = args.value(QStringLiteral("organization")).toString().trimmed();
    if (!orgArg.isEmpty()) opts.organization = orgArg;
    opts.failOnValidationErrors = args.value(QStringLiteral("fail_on_validation_errors")).toBool(true);
    opts.includeSpaces = args.value(QStringLiteral("include_spaces")).toBool(true);
    opts.includeSlabsAndRoof = args.value(QStringLiteral("include_slabs_and_roof")).toBool(true);
    opts.includeMep = args.value(QStringLiteral("include_mep")).toBool(true);
    opts.includeOpenings = args.value(QStringLiteral("include_openings")).toBool(true);

    AiComponentLibraryRegistry::createDefaultRegistry().expandTwinComponents(ir, true);

    AiIfcBuildResult buildRes;
    if (!AiIfcBuilder::buildFromBuildingIr(ir, opts, buildRes) || !buildRes.ok) {
        return makeError(buildRes.error.isEmpty() ? QStringLiteral("Не удалось сгенерировать IFC-модель.") : buildRes.error);
    }

    QJsonObject resObj = buildRes.toJson();
    if (!resolvedTwinPath.isEmpty()) {
        resObj.insert(QStringLiteral("twin_file_path"), QDir::toNativeSeparators(resolvedTwinPath));
    }
    if (args.value(QStringLiteral("run_audit")).toBool(true)) {
        const QJsonObject auditResp = auditIfcModel(QJsonObject{{QStringLiteral("file_path"), buildRes.outputPath}});
        if (auditResp.value(QStringLiteral("ok")).toBool()) {
            resObj.insert(QStringLiteral("audit_summary"), auditResp.value(QStringLiteral("result")).toObject());
        }
    }
    return makeOk(resObj);
}

QJsonObject AiBimEngine::sliceIfcToDwg(const QJsonObject &args)
{
    const QString ifcPath = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (ifcPath.isEmpty()) {
        return makeError(QStringLiteral("Укажите file_path к .ifc модели или облаку точек (.las, .ply, .xyz, .pts) для 2D-нарезки."));
    }

    const QString inExt = QFileInfo(ifcPath).suffix().trimmed().toLower();
    if (inExt == QLatin1String("las") || inExt == QLatin1String("ply") ||
        inExt == QLatin1String("xyz") || inExt == QLatin1String("pts")) {
        QString dxfOut = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (dxfOut.isEmpty()) {
            const QString stem = QFileInfo(ifcPath).completeBaseName().isEmpty()
                ? QStringLiteral("pointcloud")
                : QFileInfo(ifcPath).completeBaseName();
            dxfOut = QDir(QDir::tempPath()).filePath(QStringLiteral("%1_slice.dxf").arg(stem));
        }
        // The scan is irreplaceable: refuse any output that is not a drawing, before reading anything.
        if (QFileInfo(dxfOut).suffix().compare(QLatin1String("dxf"), Qt::CaseInsensitive) != 0 ||
            AiFileBoundaryPolicy::areSameCanonicalPath(dxfOut, ifcPath)) {
            return makeError(QStringLiteral("Срез облака точек сохраняется только в DXF: укажите output_path с расширением .dxf (сейчас «%1»).")
                                 .arg(QDir::toNativeSeparators(dxfOut)));
        }

        AiPointCloudLoadOptions loadOpts;
        const QString units = args.value(QStringLiteral("point_units")).toString().trimmed().toLower();
        if (units == QLatin1String("mm")) loadOpts.coordScaleToMeters = 0.001;
        else if (units == QLatin1String("cm")) loadOpts.coordScaleToMeters = 0.01;
        else if (units == QLatin1String("ft")) loadOpts.coordScaleToMeters = 0.3048;
        else if (!units.isEmpty() && units != QLatin1String("m")) {
            return makeError(QStringLiteral("Неизвестные единицы point_units: «%1». Допустимо: m, cm, mm, ft.").arg(units));
        }
        QStringList views;
        for (const QJsonValue &vv : args.value(QStringLiteral("views")).toArray()) {
            QString v = vv.toString().trimmed().toLower();
            if (v == QLatin1String("profile")) v = QStringLiteral("section");
            if (v != QLatin1String("plan") && v != QLatin1String("section")) {
                return makeError(QStringLiteral("Вид «%1» по облаку точек не строится. Доступны plan и section.").arg(vv.toString()));
            }
            if (!views.contains(v)) views.append(v);
        }
        if (views.size() > 1) {
            return makeError(QStringLiteral("Облако точек режется по одному виду за вызов: укажите plan или section."));
        }
        AiPointCloudData cloud;
        if (!AiPointCloudSlicer::loadPointCloud(ifcPath, loadOpts, cloud) || !cloud.ok) {
            return makeError(cloud.error.isEmpty() ? QStringLiteral("Ошибка загрузки облака точек.") : cloud.error);
        }
        AiPointCloudSliceOptions sOpts;
        if (views.contains(QStringLiteral("section"))) {
            sOpts.mode = AiPointCloudSliceOptions::Mode::VerticalProfile;
            // The user knows the scan's own coordinates; the engine works around a shifted origin.
            auto cutAt = [&](double lo, double hi, double shift) {
                const double mid = 0.5 * (lo + hi);
                const QJsonValue raw = args.value(QStringLiteral("section_cut_m"));
                if (!raw.isDouble()) return mid;
                const double cut = raw.toDouble(mid);
                const bool insideLocal = cut >= lo && cut <= hi;
                const bool insideWorld = cut - shift >= lo && cut - shift <= hi;
                return !insideLocal && insideWorld ? cut - shift : cut;
            };
            if (args.value(QStringLiteral("section_axis")).toString().trimmed().toLower() == QLatin1String("x")) {
                const double xCut = cutAt(cloud.minX, cloud.maxX, cloud.originShiftX);
                sOpts.profileStart = QPointF(xCut, cloud.minY);
                sOpts.profileEnd = QPointF(xCut, cloud.maxY);
            } else {
                const double yCut = cutAt(cloud.minY, cloud.maxY, cloud.originShiftY);
                sOpts.profileStart = QPointF(cloud.minX, yCut);
                sOpts.profileEnd = QPointF(cloud.maxX, yCut);
            }
        }
        if (args.contains(QStringLiteral("plan_cut_height_m")) && !args.value(QStringLiteral("plan_cut_height_m")).isNull()) {
            const double rel = args.value(QStringLiteral("plan_cut_height_m")).toDouble(1.2);
            sOpts.sliceHeightM = (cloud.hasFloorPlane ? cloud.floorZ : cloud.minZ) + rel;
        }
        if (args.contains(QStringLiteral("slice_thickness_m")) && !args.value(QStringLiteral("slice_thickness_m")).isNull()) {
            sOpts.sliceThicknessM = qBound(0.02, args.value(QStringLiteral("slice_thickness_m")).toDouble(0.25), 5.0);
        }
        AiPointCloudSliceResult sliceRes;
        if (!AiPointCloudSlicer::extractSlice(cloud, sOpts, sliceRes) || !sliceRes.ok) {
            return makeError(sliceRes.error.isEmpty() ? QStringLiteral("Ошибка 2D-нарезки облака точек.") : sliceRes.error);
        }
        QString dxfErr;
        if (!AiPointCloudSlicer::writeSliceDxf(sliceRes, dxfOut, true, sOpts.maxDxfSamplePoints, true, &dxfErr)) {
            return makeError(dxfErr.isEmpty() ? QStringLiteral("Не удалось сохранить DXF среза облака точек.") : dxfErr);
        }
        QJsonObject outJson = sliceRes.statsJson();
        outJson.insert(QStringLiteral("point_cloud"), cloud.statsJson());
        outJson.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(dxfOut));
        if (args.value(QStringLiteral("also_render_preview")).toBool(true)) {
            const QString pngPath = dxfOut + QStringLiteral(".preview.png");
            QString pngErr;
            if (AiPointCloudSlicer::renderSlicePreviewPng(sliceRes, pngPath, 1200, 900, true, &pngErr)) {
                outJson.insert(QStringLiteral("preview_png_path"), QDir::toNativeSeparators(pngPath));
                QFile pf(pngPath);
                if (pf.open(QIODevice::ReadOnly)) {
                    const QString dataUri = QStringLiteral("data:image/png;base64,") +
                                            QString::fromLatin1(pf.readAll().toBase64());
                    outJson.insert(QStringLiteral("_vision_images"), QJsonArray{dataUri});
                }
            }
        }
        return makeOk(outJson);
    }

    QString outPath = args.value(QStringLiteral("output_path")).toString().trimmed();
    if (outPath.isEmpty()) {
        const QString stem = QFileInfo(ifcPath).completeBaseName().isEmpty()
            ? QStringLiteral("ifc")
            : QFileInfo(ifcPath).completeBaseName();
        outPath = QDir(QDir::tempPath()).filePath(QStringLiteral("%1_slices.dwg").arg(stem));
    }

    AiIfcSliceOptions opts;
    for (const QJsonValue &vv : args.value(QStringLiteral("views")).toArray()) {
        const QString v = vv.toString().trimmed();
        if (!v.isEmpty()) opts.views.append(v);
    }
    opts.storeyName = args.value(QStringLiteral("storey")).toString().trimmed();
    if (args.contains(QStringLiteral("plan_cut_height_m")) && !args.value(QStringLiteral("plan_cut_height_m")).isNull()) {
        opts.hasPlanCutHeightM = true;
        opts.planCutHeightAboveStoreyM = args.value(QStringLiteral("plan_cut_height_m")).toDouble(1.2);
    }
    const QString secAxis = args.value(QStringLiteral("section_axis")).toString().trimmed();
    if (!secAxis.isEmpty()) opts.sectionAxis = secAxis;
    if (args.contains(QStringLiteral("section_cut_m")) && !args.value(QStringLiteral("section_cut_m")).isNull()) {
        opts.hasSectionCutCoordM = true;
        opts.sectionCutCoordM = args.value(QStringLiteral("section_cut_m")).toDouble(0.0);
    }
    const QString secName = args.value(QStringLiteral("section_name")).toString().trimmed();
    if (!secName.isEmpty()) opts.sectionName = secName;
    const QString prof = args.value(QStringLiteral("standards_profile")).toString().trimmed();
    if (!prof.isEmpty()) opts.standardsProfile = prof;
    const QString lMode = args.value(QStringLiteral("layout_mode")).toString().trimmed();
    if (!lMode.isEmpty()) opts.layoutMode = lMode;
    const QString sFmt = args.value(QStringLiteral("sheet_format")).toString().trimmed();
    if (!sFmt.isEmpty()) opts.sheetFormat = sFmt;
    opts.requestedScaleDenom = AiAgentService::parseUniversalScaleDenominator(args.value(QStringLiteral("scale")), 0.0);
    opts.projectCode = args.value(QStringLiteral("project_code")).toString().trimmed();
    opts.projectName = args.value(QStringLiteral("project_name")).toString().trimmed();
    const QString stage = args.value(QStringLiteral("stage")).toString().trimmed();
    if (!stage.isEmpty()) opts.stage = stage;
    const QString tbMass = args.value(QStringLiteral("title_block_mass_text")).toString().trimmed();
    if (!tbMass.isEmpty()) opts.titleBlockMassText = tbMass;
    const QString tbMat = args.value(QStringLiteral("title_block_material")).toString().trimmed();
    if (!tbMat.isEmpty()) opts.titleBlockMaterial = tbMat;
    if (args.contains(QStringLiteral("title_block_form")) && !args.value(QStringLiteral("title_block_form")).isNull()) {
        opts.titleBlockForm = args.value(QStringLiteral("title_block_form")).toInt(0);
    }
    if (args.contains(QStringLiteral("include_hidden_lines")) && !args.value(QStringLiteral("include_hidden_lines")).isNull()) {
        opts.hasIncludeHiddenLines = true;
        opts.includeHiddenLines = args.value(QStringLiteral("include_hidden_lines")).toBool(true);
    }

    const bool renderPreview = args.value(QStringLiteral("also_render_preview")).toBool(true);
    AiIfcSliceResult res;
    if (!AiIfc2dSlicer::sliceIfcToDwg(ifcPath, outPath, opts, res, renderPreview) || !res.ok) {
        return makeError(res.error.isEmpty() ? QStringLiteral("Ошибка 2D-нарезки IFC в DWG.") : res.error);
    }
    return makeOk(res.toJson());
}

QJsonObject AiBimEngine::renderIfcViews(const QJsonObject &args)
{
    const QString ifcPath = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (ifcPath.isEmpty()) {
        return makeError(QStringLiteral("Укажите file_path к .ifc файлу для рендеринга 3D-ракурсов."));
    }

    const QString outDir = args.value(QStringLiteral("output_dir")).toString(
        args.value(QStringLiteral("output_path")).toString()).trimmed();
    QStringList views;
    for (const QJsonValue &vv : args.value(QStringLiteral("views")).toArray()) {
        const QString v = vv.toString().trimmed();
        if (!v.isEmpty()) views.append(v);
    }

    const int width = args.value(QStringLiteral("width")).toInt(1024);
    const int height = args.value(QStringLiteral("height")).toInt(768);

    AiIfc3dRenderOptions opts;
    opts.showSpaces = args.value(QStringLiteral("show_spaces")).toBool(false);
    opts.showRoof = args.value(QStringLiteral("show_roof")).toBool(true);
    opts.darkBackground = args.value(QStringLiteral("dark_background")).toBool(false);
    if (args.contains(QStringLiteral("clip_z_m")) && !args.value(QStringLiteral("clip_z_m")).isNull()) {
        opts.clipZEnabled = true;
        opts.clipZMaxMeters = args.value(QStringLiteral("clip_z_m")).toDouble(1.4);
    }
    for (const QJsonValue &sv : args.value(QStringLiteral("hidden_storeys")).toArray()) {
        const QString st = sv.toString().trimmed();
        if (!st.isEmpty()) opts.hiddenStoreys.insert(st);
    }

    QJsonObject resp = AiIfc3dScene::renderMultiViewPngs(ifcPath, outDir, views, width, height, opts);
    if (resp.value(QStringLiteral("ok")).toBool()) {
        QJsonObject res = resp.value(QStringLiteral("result")).toObject();
        const QJsonArray viewArr = res.value(QStringLiteral("views")).toArray();
        QString primaryPng;
        for (const QJsonValue &vv : viewArr) {
            const QJsonObject vo = vv.toObject();
            const QString p = vo.value(QStringLiteral("png_path")).toString();
            if (!p.isEmpty() && QFileInfo::exists(p)) {
                if (primaryPng.isEmpty() || vo.value(QStringLiteral("view")).toString().startsWith(QLatin1String("iso"))) {
                    primaryPng = p;
                    if (vo.value(QStringLiteral("view")).toString().startsWith(QLatin1String("iso"))) break;
                }
            }
        }
        if (!primaryPng.isEmpty()) {
            AiVisualReviewInput vrIn;
            vrIn.artifactPath = primaryPng;
            vrIn.artifactKind = QStringLiteral("render_3d");
            vrIn.expectedElementCount = res.value(QStringLiteral("element_count")).toInt(0);
            vrIn.actualElementCount = vrIn.expectedElementCount;
            const AiVisualReviewReport vrRep = AiArtifactVisualReviewer::reviewArtifact(vrIn);
            res.insert(QStringLiteral("visual_review"), vrRep.toJson());
            resp.insert(QStringLiteral("result"), res);
        }
    }
    return resp;
}

QJsonObject AiBimEngine::detectIfcClashes(const QJsonObject &args)
{
    const QString singlePath = args.value(QStringLiteral("file_path")).toString().trimmed();
    const QString pathA = args.value(QStringLiteral("file_path_a")).toString(singlePath).trimmed();
    const QString pathB = args.value(QStringLiteral("file_path_b")).toString(singlePath).trimmed();
    if (pathA.isEmpty() || pathB.isEmpty()) {
        return makeError(QStringLiteral("Укажите file_path (для сводной IFC-модели) либо пару file_path_a и file_path_b."));
    }
    const QString bcfOutPath = args.value(QStringLiteral("output_bcf_path")).toString(
        args.value(QStringLiteral("output_path")).toString()).trimmed();
    if (const QString clash = AiFileBoundaryPolicy::outputOverInputError({bcfOutPath}, {pathA, pathB}); !clash.isEmpty()) return makeError(clash);
    const bool sameModel = (QFileInfo(pathA).absoluteFilePath() == QFileInfo(pathB).absoluteFilePath());

    const AiIfcModelIndex idxA = AiIfcModelIndex::loadFromFile(pathA);
    if (!idxA.isOk()) {
        return makeError(QStringLiteral("Ошибка загрузки IFC A: %1").arg(idxA.diagnostics().errorMessage));
    }
    const AiIfcGeometryProviderReport geomA = AiIfcGeometryProvider::extractFromIfcFile(pathA, idxA);
    if (!geomA.ok) {
        return makeError(QStringLiteral("Ошибка извлечения геометрии IFC A: %1").arg(geomA.errorMessage));
    }

    AiIfcModelIndex idxB;
    AiIfcGeometryProviderReport geomB;
    if (!sameModel) {
        idxB = AiIfcModelIndex::loadFromFile(pathB);
        if (!idxB.isOk()) {
            return makeError(QStringLiteral("Ошибка загрузки IFC B: %1").arg(idxB.diagnostics().errorMessage));
        }
        geomB = AiIfcGeometryProvider::extractFromIfcFile(pathB, idxB);
        if (!geomB.ok) {
            return makeError(QStringLiteral("Ошибка извлечения геометрии IFC B: %1").arg(geomB.errorMessage));
        }
    }

    auto readClassSet = [&](const QString &key, const QStringList &defaults) {
        QSet<QString> s;
        const QJsonArray arr = args.value(key).toArray();
        if (arr.isEmpty()) {
            for (const QString &d : defaults) s.insert(d.toUpper());
        } else {
            for (const QJsonValue &v : arr) {
                const QString c = v.toString().trimmed().toUpper();
                if (!c.isEmpty()) s.insert(c);
            }
        }
        return s;
    };

    // Building structure against every class of engineering equipment known to the IFC schemas.
    static const QStringList kStructure{
        QStringLiteral("IFCWALL"), QStringLiteral("IFCWALLSTANDARDCASE"), QStringLiteral("IFCWALLELEMENTEDCASE"),
        QStringLiteral("IFCCURTAINWALL"), QStringLiteral("IFCSLAB"), QStringLiteral("IFCSLABSTANDARDCASE"),
        QStringLiteral("IFCSLABELEMENTEDCASE"), QStringLiteral("IFCBEAM"), QStringLiteral("IFCBEAMSTANDARDCASE"),
        QStringLiteral("IFCCOLUMN"), QStringLiteral("IFCCOLUMNSTANDARDCASE"), QStringLiteral("IFCMEMBER"),
        QStringLiteral("IFCMEMBERSTANDARDCASE"), QStringLiteral("IFCPLATE"), QStringLiteral("IFCPLATESTANDARDCASE"),
        QStringLiteral("IFCFOOTING"), QStringLiteral("IFCPILE"), QStringLiteral("IFCSTAIR"), QStringLiteral("IFCSTAIRFLIGHT"),
        QStringLiteral("IFCRAMP"), QStringLiteral("IFCRAMPFLIGHT"), QStringLiteral("IFCROOF"), QStringLiteral("IFCCHIMNEY"),
        QStringLiteral("IFCDOOR"), QStringLiteral("IFCDOORSTANDARDCASE"), QStringLiteral("IFCWINDOW"), QStringLiteral("IFCWINDOWSTANDARDCASE"),
        QStringLiteral("IFCBUILDINGELEMENTPART")};
    const QSet<QString> classesA = readClassSet(QStringLiteral("classes_a"), kStructure);
    const QSet<QString> classesB = readClassSet(QStringLiteral("classes_b"), {});
    const bool defaultB = classesB.isEmpty();
    const bool filterA = args.value(QStringLiteral("classes_a")).isArray() || sameModel;
    const bool filterB = args.value(QStringLiteral("classes_b")).isArray() || sameModel;
    const QString discNameA = args.value(QStringLiteral("discipline_a")).toString(QStringLiteral("AR_KR"));
    const QString discNameB = args.value(QStringLiteral("discipline_b")).toString(QStringLiteral("MEP"));
    const QString coordSysA = args.value(QStringLiteral("coord_system_a")).toString(QStringLiteral("PROJECT_LOCAL_M"));
    const QString coordSysB = args.value(QStringLiteral("coord_system_b")).toString(QStringLiteral("PROJECT_LOCAL_M"));

    QMap<QString, int> unsupported, boundsOnly, withoutBody;
    const auto inA = [&](const QString &cls) { return classesA.contains(cls); };
    const auto inB = [&](const QString &cls) { return defaultB ? aiIfcClassKind(cls) == AiIfcClassKind::Distribution : classesB.contains(cls); };
    auto toSpatialElements = [&](const AiIfcModelIndex &index,
                                 const AiIfcGeometryProviderReport &geomRep,
                                 const QString &discName,
                                 const QString &coordSys,
                                 bool applyFilter,
                                 const auto &allowed) {
        QList<AiSpatialElement> out;
        QSet<int> wholes;
        for (const AiIfcIndexedElement &e : index.elements()) if (e.parentStepId > 0) wholes.insert(e.parentStepId);
        for (const AiIfcElementGeometry &eg : geomRep.geometries) {
            if (eg.isOpeningVoid || !eg.worldBounds.valid) continue;
            const QString cls = eg.ifcClass.toUpper();
            if (cls == QLatin1String("IFCSPACE") || cls == QLatin1String("IFCOPENINGELEMENT")) continue;
            if (applyFilter && !allowed(cls)) continue;
            if (eg.accuracy == AiIfcGeometryAccuracy::MissingRepresentation) {
                if (!wholes.contains(eg.address.stepId)) withoutBody[cls]++; // the parts of an assembly carry the bodies
                continue;
            }
            if (eg.surfaceFaces.isEmpty()) {
                unsupported[cls]++;
                continue;
            }
            AiSpatialElement se;
            se.elementId = eg.address.globalId.isEmpty() ? QStringLiteral("#%1").arg(eg.address.stepId) : eg.address.globalId;
            se.discipline = discName;
            se.name = eg.name;
            se.coordinateSystemId = coordSys;
            se.worldBounds = eg.worldBounds;
            se.hasKnownZ = true;
            se.geometryAccuracy = eg.accuracy;
            se.solidFaces = eg.solidFaces;
            se.boundsOnly = !eg.hasSolid;
            if (se.boundsOnly) boundsOnly[cls]++;
            for (const AiIfcGeometryOpeningCut &op : eg.openings) {
                if (op.worldBox.valid && !op.subtracted) se.voidOpenings.append(op.worldBox); // already cut otherwise
            }
            out.append(se);
        }
        return out;
    };

    const QList<AiSpatialElement> elemsA = toSpatialElements(idxA, geomA, discNameA, coordSysA, filterA, inA);
    const QList<AiSpatialElement> elemsB = toSpatialElements(sameModel ? idxA : idxB, sameModel ? geomA : geomB, discNameB, coordSysB, filterB, inB);

    AiSpatialClashOptions opts;
    opts.contactToleranceMeters = qMax(0.0, args.value(QStringLiteral("contact_tolerance_m")).toDouble(1e-3));
    opts.clearanceMeters = qMax(0.0, args.value(QStringLiteral("clearance_m")).toDouble(0.0));
    opts.includeSeparatedZDiagnostics = args.value(QStringLiteral("include_separated_z")).toBool(false);
    opts.singleModel = sameModel;

    const AiSpatialClashReport clashRep = AiSpatialClashEngine::checkDisciplines(elemsA, elemsB, opts);
    QJsonObject res = clashRep.toJson();

    // What the numbers above do not cover.
    QMap<QString, int> unlisted;
    auto countUnlisted = [&](const AiIfcGeometryProviderReport &g, bool a, bool b) {
        for (const AiIfcElementGeometry &eg : g.geometries) {
            const QString cls = eg.ifcClass.toUpper();
            if (!aiIfcIsElement(cls) || eg.accuracy == AiIfcGeometryAccuracy::MissingRepresentation) continue;
            if (!(a && (!filterA || inA(cls))) && !(b && (!filterB || inB(cls)))) unlisted[cls]++;
        }
    };
    countUnlisted(geomA, true, sameModel);
    if (!sameModel) countUnlisted(geomB, false, true);
    auto toJsonCounts = [](const QMap<QString, int> &m) {
        QJsonObject o;
        for (auto it = m.cbegin(); it != m.cend(); ++it) o.insert(it.key(), it.value());
        return o;
    };
    auto asText = [](const QMap<QString, int> &m) {
        QStringList l;
        for (auto it = m.cbegin(); it != m.cend(); ++it) l << QStringLiteral("%1 x %2").arg(it.key()).arg(it.value());
        return l.join(QStringLiteral(", "));
    };
    QStringList warnings = idxA.diagnostics().warnings;
    if (!sameModel) warnings += idxB.diagnostics().warnings;
    if (!unsupported.isEmpty()) {
        warnings << QStringLiteral("Не проверены элементы, геометрия которых не поддерживается: %1.").arg(asText(unsupported));
    }
    if (!withoutBody.isEmpty()) {
        warnings << QStringLiteral("Не проверены элементы без геометрии в файле: %1.").arg(asText(withoutBody));
    }
    if (!boundsOnly.isEmpty()) {
        warnings << QStringLiteral("Тело элементов не замкнуто или задано только габаритом, пересечения с ними не подтверждаются, а отмечаются как кандидаты: %1.").arg(asText(boundsOnly));
    }
    if (!unlisted.isEmpty()) {
        warnings << QStringLiteral("Классы вне списков проверки пропущены: %1. Задайте classes_a / classes_b, чтобы их проверить.").arg(asText(unlisted));
    }
    if (elemsA.isEmpty() || elemsB.isEmpty()) {
        warnings << QStringLiteral("Для проверки нет элементов с геометрией: %1 - %2, %3 - %4.")
                        .arg(discNameA).arg(elemsA.size()).arg(discNameB).arg(elemsB.size());
    }
    res.insert(QStringLiteral("warnings"), QJsonArray::fromStringList(warnings));
    res.insert(QStringLiteral("unsupported_by_class"), toJsonCounts(unsupported));
    res.insert(QStringLiteral("bounds_only_by_class"), toJsonCounts(boundsOnly));
    res.insert(QStringLiteral("without_body_by_class"), toJsonCounts(withoutBody));
    res.insert(QStringLiteral("unlisted_by_class"), toJsonCounts(unlisted));
    res.insert(QStringLiteral("discipline_a_elements"), elemsA.size());
    res.insert(QStringLiteral("discipline_b_elements"), elemsB.size());

    // Optional IDS / information requirements check
    QList<AiBcfTopic> bcfTopics;
    const QJsonArray reqArr = args.value(QStringLiteral("requirements")).toArray();
    if (!reqArr.isEmpty()) {
        QList<AiInfoRequirementRule> rules;
        for (const QJsonValue &rv : reqArr) {
            if (!rv.isObject()) continue;
            const QJsonObject ro = rv.toObject();
            AiInfoRequirementRule rule;
            rule.ruleId = ro.value(QStringLiteral("rule_id")).toString();
            rule.ruleKind = ro.value(QStringLiteral("rule_kind")).toString();
            rule.targetIfcClass = ro.value(QStringLiteral("target_ifc_class")).toString();
            rule.propertyName = ro.value(QStringLiteral("property_name")).toString();
            rule.expectedPattern = ro.value(QStringLiteral("expected_pattern")).toString();
            rule.minQuantity = ro.value(QStringLiteral("min_quantity")).toDouble(0.0);
            rule.severity = ro.value(QStringLiteral("severity")).toString(QStringLiteral("Error"));
            rules.append(rule);
        }
        const AiInfoCheckReport chk = AiBcfIssueExporter::checkModelRequirements(idxA, rules);
        res.insert(QStringLiteral("requirements_check"), chk.toJson());
        for (const AiInfoRequirementFinding &f : chk.findings) {
            AiBcfTopic t;
            t.title = QStringLiteral("[%1] %2").arg(f.ruleId, f.ifcClass);
            t.description = f.message;
            t.author = QStringLiteral("EngiCore");
            t.priority = f.severity;
            t.ifcGlobalId = f.elementGlobalId;
            t.cameraPositionMeters = AiVec3d{f.cameraTargetMeters.x + 2.0, f.cameraTargetMeters.y - 2.0, f.cameraTargetMeters.z + 1.5};
            t.cameraDirection = AiVec3d{-0.577, 0.577, -0.577};
            bcfTopics.append(t);
        }
    }

    for (const AiSpatialClashFinding &cf : clashRep.findings) {
        if (!cf.isConfirmedClash && cf.kind != AiSpatialClashKind::ClearanceViolation) continue;
        AiBcfTopic t;
        t.title = QStringLiteral("%1: %2 vs %3").arg(aiSpatialClashKindToString(cf.kind), cf.elementAId, cf.elementBId);
        t.description = cf.explanation;
        t.author = QStringLiteral("EngiCore");
        t.priority = cf.isConfirmedClash ? QStringLiteral("High") : QStringLiteral("Normal");
        t.ifcGlobalId = cf.elementBId;
        t.otherIfcGlobalIds << cf.elementAId;
        AiAabb3d at = cf.clashRegion;
        if (!at.valid) { // no common region: look at the second element
            for (const AiSpatialElement &e : elemsB) if (e.elementId == cf.elementBId) { at = e.worldBounds; break; }
        }
        const AiVec3d center{0.5 * (at.min.x + at.max.x), 0.5 * (at.min.y + at.max.y), 0.5 * (at.min.z + at.max.z)};
        t.cameraPositionMeters = AiVec3d{center.x + 2.0, center.y - 2.0, center.z + 1.5};
        t.cameraDirection = AiVec3d{-0.577, 0.577, -0.577};
        bcfTopics.append(t);
    }

    if (!bcfOutPath.isEmpty()) {
        const QString bcfVer = args.value(QStringLiteral("bcf_version")).toString(QStringLiteral("2.1")).trimmed();
        const AiBcfExportResult exp = AiBcfIssueExporter::exportBcfZip(bcfOutPath, bcfTopics, bcfVer);
        res.insert(QStringLiteral("bcf_export"), exp.toJson());
        if (!exp.ok) {
            return QJsonObject{
                {QStringLiteral("ok"), false},
                {QStringLiteral("error"), exp.errorMessage},
                {QStringLiteral("result"), res}
            };
        }
        res.insert(QStringLiteral("output_bcf_path"), exp.outputPath);
    }

    return makeOk(res);
}

QJsonObject AiBimEngine::verifyMepGraph(const QJsonObject &args)
{
    const QJsonArray segsArr = args.value(QStringLiteral("segments")).toArray();
    if (segsArr.isEmpty()) {
        return makeError(QStringLiteral("Укажите непустой массив segments для извлечения графа инженерной сети."));
    }

    // [x, y] or [x, y, z] in metres; anything else must not turn into the origin.
    auto readVec3 = [](const QJsonValue &v, AiVec3d *out) -> bool {
        const QJsonArray a = v.toArray();
        if (a.size() < 2 || a.size() > 3) return false;
        double c[3] = {0.0, 0.0, 0.0};
        for (int k = 0; k < a.size(); ++k) {
            const AiCalcInput::ParsedNumber p = AiCalcInput::parseNumber(a.at(k));
            if (p.status != AiCalcInput::ParsedNumber::Ok || !AiCalcInput::convertUnitSuffix(p.value, p.suffix, QStringLiteral("m"), &c[k])) return false;
        }
        *out = AiVec3d{c[0], c[1], c[2]};
        return true;
    };

    QList<AiMepSourceSegment> segments;
    for (int i = 0; i < segsArr.size(); ++i) {
        if (!segsArr.at(i).isObject()) {
            return makeError(QStringLiteral("segments[%1] должен быть объектом.").arg(i));
        }
        const QJsonObject o = segsArr.at(i).toObject();
        AiMepSourceSegment seg;
        seg.segmentId = o.value(QStringLiteral("segment_id")).toString(o.value(QStringLiteral("id")).toString(QStringLiteral("S%1").arg(i + 1)));
        seg.sheetHandle = o.value(QStringLiteral("sheet_handle")).toString(o.value(QStringLiteral("handle")).toString());
        seg.layer = o.value(QStringLiteral("layer")).toString(QStringLiteral("MEP"));
        if (!readVec3(o.value(QStringLiteral("start_m")), &seg.startM) || !readVec3(o.value(QStringLiteral("end_m")), &seg.endM)) {
            return makeError(QStringLiteral("segments[%1] (%2): start_m и end_m должны быть массивами [x, y] или [x, y, z] в метрах.").arg(i).arg(seg.segmentId));
        }
        seg.diameterOrSection = o.value(QStringLiteral("diameter_or_section")).toDouble(0.0);
        seg.isDoubleLinePair = o.value(QStringLiteral("is_double_line_pair")).toBool(false);
        seg.doubleLinePairId = o.value(QStringLiteral("double_line_pair_id")).toString();
        segments.append(seg);
    }

    QList<AiMepExplicitConnector> connectors;
    const QJsonArray connArr = args.value(QStringLiteral("connectors")).toArray();
    for (int i = 0; i < connArr.size(); ++i) {
        if (!connArr.at(i).isObject()) {
            return makeError(QStringLiteral("connectors[%1] должен быть объектом.").arg(i));
        }
        const QJsonObject o = connArr.at(i).toObject();
        AiMepExplicitConnector c;
        c.connectorId = o.value(QStringLiteral("connector_id")).toString(QStringLiteral("C%1").arg(i + 1));
        c.sheetHandle = o.value(QStringLiteral("sheet_handle")).toString();
        if (!readVec3(o.value(QStringLiteral("position_m")), &c.positionM)) {
            return makeError(QStringLiteral("connectors[%1] (%2): position_m должен быть массивом [x, y] или [x, y, z] в метрах.").arg(i).arg(c.connectorId));
        }
        c.layer = o.value(QStringLiteral("layer")).toString();
        const QString k = o.value(QStringLiteral("kind")).toString().trimmed().toLower();
        if (k == QLatin1String("cross") || k == QLatin1String("cross_fitting")) c.kind = AiMepConnectorKind::CrossFitting;
        else if (k == QLatin1String("transition")) c.kind = AiMepConnectorKind::Transition;
        else if (k == QLatin1String("elbow")) c.kind = AiMepConnectorKind::Elbow;
        else if (k == QLatin1String("equipment_port") || k == QLatin1String("port")) c.kind = AiMepConnectorKind::EquipmentPort;
        else c.kind = AiMepConnectorKind::Tee;
        connectors.append(c);
    }

    AiMepExtractOptions exOpts;
    exOpts.endpointSnapToleranceM = qMax(0.0, args.value(QStringLiteral("endpoint_snap_tolerance_m")).toDouble(0.05));
    exOpts.designReserveFactor = qMax(1.0, args.value(QStringLiteral("design_reserve_factor")).toDouble(1.10));
    exOpts.lengthRoundingDecimals = qBound(0, args.value(QStringLiteral("length_rounding_decimals")).toInt(2), 6);
    exOpts.mergeCrossingWithoutConnector = args.value(QStringLiteral("merge_crossing_without_connector")).toBool(false);

    const AiMepGraphResult graph = AiMepGraphExtractor::extract(segments, connectors, exOpts);
    if (!graph.ok) {
        return makeError(graph.errorMessage.isEmpty() ? QStringLiteral("Ошибка извлечения графа сети.") : graph.errorMessage);
    }

    QList<AiMepBranchCalcInput> branchInputs;
    const QJsonArray branchesArr = args.value(QStringLiteral("branch_inputs")).toArray();
    for (const QJsonValue &bv : branchesArr) {
        if (!bv.isObject()) {
            return makeError(QStringLiteral("Каждый элемент branch_inputs должен быть объектом."));
        }
        const QJsonObject o = bv.toObject();
        AiMepBranchCalcInput bi;
        bi.componentId = o.value(QStringLiteral("component_id")).toInt(1);
        bi.branchLabel = o.value(QStringLiteral("branch_label")).toString();
        bi.procedureId = o.value(QStringLiteral("procedure_id")).toString(QStringLiteral("voltage_drop"));
        bi.calcProfileId = o.value(QStringLiteral("calc_profile_id")).toString();
        bi.parameters = o.value(QStringLiteral("parameters")).toObject();
        const QJsonObject srcObj = o.value(QStringLiteral("input_sources")).toObject();
        for (auto it = srcObj.constBegin(); it != srcObj.constEnd(); ++it) {
            bi.inputSources.insert(it.key(), it.value().toString());
        }
        const AiCalcInput::ParsedNumber reference = AiCalcInput::parseNumber(o.value(QStringLiteral("reference_value")));
        if (reference.status == AiCalcInput::ParsedNumber::Unreadable || reference.status == AiCalcInput::ParsedNumber::Ambiguous) {
            return makeError(QStringLiteral("reference_value ветки %1 не читается как число.").arg(bi.componentId));
        }
        bi.hasReferenceValue = reference.status == AiCalcInput::ParsedNumber::Ok;
        bi.referenceValue = reference.value;
        const QString referenceSuffix = reference.suffix;
        bi.referenceOutputKey = o.value(QStringLiteral("reference_output_key")).toString(QStringLiteral("dU_percent"));
        bi.referenceUnit = o.value(QStringLiteral("reference_unit")).toString(referenceSuffix);
        bi.allowedAbsTolerance = qMax(0.0, o.value(QStringLiteral("allowed_abs_tolerance")).toDouble(0.05));
        bi.referenceSource = o.value(QStringLiteral("reference_source")).toString();
        branchInputs.append(bi);
    }

    QJsonObject res{
        {QStringLiteral("graph"), graph.toJson()}
    };
    if (!branchInputs.isEmpty()) {
        AiNormReferenceRecord norm;
        const QJsonObject normObj = args.value(QStringLiteral("norm_reference")).toObject();
        norm.normId = normObj.value(QStringLiteral("norm_id")).toString(QStringLiteral("ГОСТ 32144-2013"));
        norm.publisher = normObj.value(QStringLiteral("publisher")).toString(QStringLiteral("Росстандарт"));
        norm.edition = normObj.value(QStringLiteral("edition")).toString(QStringLiteral("2013"));
        norm.verifiedAtUtcIso = normObj.value(QStringLiteral("verified_at_utc")).toString();
        norm.scope = normObj.value(QStringLiteral("scope")).toString(QStringLiteral("MEP"));
        norm.sourceRef = normObj.value(QStringLiteral("source_ref")).toString();
        norm.confirmedSource = normObj.value(QStringLiteral("confirmed_source")).toBool(false);
        norm.maxCacheAgeDays = qMax(1, normObj.value(QStringLiteral("max_cache_age_days")).toInt(90));
        norm.fromCache = normObj.value(QStringLiteral("from_cache")).toBool(false);

        const AiMepVerificationProtocol prot = AiMepGraphCalcVerifier::verifyGraph(graph, branchInputs, norm);
        res.insert(QStringLiteral("protocol"), prot.toJson());
        res.insert(QStringLiteral("markdown_report"), prot.toMarkdownReport());
    }
    return makeOk(res);
}

QJsonObject AiBimEngine::linkCrossSourceRevisions(const QJsonObject &args)
{
    const QJsonArray recArr = args.value(QStringLiteral("records")).toArray();
    const QJsonArray rowsArr = args.value(QStringLiteral("discipline_rows")).toArray();
    if (recArr.isEmpty() && rowsArr.isEmpty()) {
        return makeError(QStringLiteral("Укажите непустой массив records (для AiCrossSourceLinker) или discipline_rows (для реестра дисциплин)."));
    }

    bool kindKnown = true;
    auto parseSourceKind = [&kindKnown](const QString &s) {
        const QString k = s.trimmed().toLower();
        if (k == QLatin1String("dwg") || k == QLatin1String("dwg_block_insert") || k == QLatin1String("dwgblockinsert")) {
            return AiSourceKind::DwgBlockInsert;
        }
        if (k == QLatin1String("xlsx") || k == QLatin1String("xlsx_row") || k == QLatin1String("xlsxrow")) {
            return AiSourceKind::XlsxRow;
        }
        if (k == QLatin1String("pdf") || k == QLatin1String("pdf_fragment") || k == QLatin1String("pdffragment")) {
            return AiSourceKind::PdfFragment;
        }
        kindKnown = k.isEmpty() || k == QLatin1String("ifc") || k == QLatin1String("ifc_element") || k == QLatin1String("ifcelement");
        return AiSourceKind::IfcElement;
    };

    QJsonObject res;
    if (!recArr.isEmpty()) {
        QList<AiCrossSourceRecord> records;
        QStringList withoutQuantity;
        for (qsizetype i = 0; i < recArr.size(); ++i) {
            if (!recArr.at(i).isObject()) return makeError(QStringLiteral("records[%1]: ожидается объект.").arg(i));
            const QJsonObject o = recArr.at(i).toObject();
            AiCrossSourceRecord rec;
            rec.sourceKind = parseSourceKind(o.value(QStringLiteral("source_kind")).toString());
            rec.sourceId = o.value(QStringLiteral("source_id")).toString();
            rec.revisionId = o.value(QStringLiteral("revision_id")).toString();
            rec.instanceKey = o.value(QStringLiteral("instance_key")).toString();
            rec.canonicalKey = o.value(QStringLiteral("canonical_key")).toString();
            rec.displayName = o.value(QStringLiteral("display_name")).toString();
            const QString who = QStringLiteral("records[%1] «%2»").arg(i).arg(rec.canonicalKey.isEmpty() ? rec.instanceKey : rec.canonicalKey);
            if (!kindKnown) {
                return makeError(QStringLiteral("%1: неизвестный source_kind «%2». Допустимо: ifc, dwg, xlsx, pdf.").arg(who, o.value(QStringLiteral("source_kind")).toString()));
            }
            rec.unit = o.value(QStringLiteral("unit")).toString();
            const AiCalcInput::ParsedNumber number = AiCalcInput::parseNumber(o.value(QStringLiteral("quantity")));
            if (number.status == AiCalcInput::ParsedNumber::Empty) {
                withoutQuantity << who; // one element of a model or one block: counted as a single piece
            } else if (number.status != AiCalcInput::ParsedNumber::Ok || (!number.suffix.isEmpty() && !rec.unit.trimmed().isEmpty() &&
                       AiReconciliationEngine::normalizeUnit(number.suffix) != AiReconciliationEngine::normalizeUnit(rec.unit))) {
                return makeError(QStringLiteral("%1: количество «%2» не читается как число. Укажите число и единицу отдельно (quantity, unit).")
                                     .arg(who, o.value(QStringLiteral("quantity")).toVariant().toString()));
            } else {
                rec.quantity = number.value;
                if (rec.unit.trimmed().isEmpty()) rec.unit = number.suffix;
            }
            rec.isXrefMirror = o.value(QStringLiteral("is_xref_mirror")).toBool(false);
            rec.xrefOriginSourceId = o.value(QStringLiteral("xref_origin_source_id")).toString();
            const QJsonObject attrs = o.value(QStringLiteral("attributes")).toObject();
            for (auto it = attrs.constBegin(); it != attrs.constEnd(); ++it) {
                rec.attributes.insert(it.key(), it.value().toString());
            }
            records.append(rec);
        }

        AiCrossSourceLinkConfig cfg;
        cfg.quantityTolerance = qMax(0.0, args.value(QStringLiteral("quantity_tolerance")).toDouble(1e-3));
        const QJsonObject aliasObj = args.value(QStringLiteral("alias_dictionary")).toObject();
        for (auto it = aliasObj.constBegin(); it != aliasObj.constEnd(); ++it) {
            cfg.aliasDictionary.insert(it.key(), it.value().toString());
        }
        const QJsonObject revObj = args.value(QStringLiteral("expected_revisions")).toObject();
        for (auto it = revObj.constBegin(); it != revObj.constEnd(); ++it) {
            cfg.expectedRevisionsBySourceId.insert(it.key(), it.value().toString());
        }
        for (const QJsonValue &mv : args.value(QStringLiteral("confirmed_mappings")).toArray()) {
            if (!mv.isObject()) continue;
            const QJsonObject mo = mv.toObject();
            AiConfirmedLinkMapping m;
            m.sourceInstanceKey = mo.value(QStringLiteral("source_instance_key")).toString();
            m.targetCanonicalKey = mo.value(QStringLiteral("target_canonical_key")).toString();
            m.boundRevisionId = mo.value(QStringLiteral("bound_revision_id")).toString();
            m.confirmedBy = mo.value(QStringLiteral("confirmed_by")).toString();
            cfg.confirmedMappings.append(m);
        }

        AiCrossSourceReconcileReport rep = AiCrossSourceLinker::reconcile(records, cfg);
        if (!withoutQuantity.isEmpty()) {
            rep.warnings << QStringLiteral("Количество не указано, принято 1: %1%2.").arg(withoutQuantity.mid(0, 10).join(QStringLiteral(", ")),
                withoutQuantity.size() > 10 ? QStringLiteral(" и ещё %1").arg(withoutQuantity.size() - 10) : QString());
        }
        if (!rep.ok) {
            return makeError(rep.errorMessage.isEmpty() ? QStringLiteral("Ошибка кросс-источниковой сверки.") : rep.errorMessage);
        }
        res.insert(QStringLiteral("reconciliation"), rep.toJson());
    }

    if (!rowsArr.isEmpty()) {
        QList<AiDisciplineRowInput> inputs;
        for (qsizetype i = 0; i < rowsArr.size(); ++i) {
            if (!rowsArr.at(i).isObject()) return makeError(QStringLiteral("discipline_rows[%1]: ожидается объект.").arg(i));
            const QJsonObject o = rowsArr.at(i).toObject();
            double quantities[2] = {0.0, 0.0};
            const QString fields[2] = {QStringLiteral("measured_quantity"), QStringLiteral("spec_quantity")};
            for (int k = 0; k < 2; ++k) {
                const AiCalcInput::ParsedNumber number = AiCalcInput::parseNumber(o.value(fields[k]));
                if (number.status != AiCalcInput::ParsedNumber::Ok && !(k == 0 && number.status == AiCalcInput::ParsedNumber::Empty && o.contains(QStringLiteral("calc_procedure_id")))) {
                    return makeError(QStringLiteral("discipline_rows[%1] «%2»: %3 не указано или не читается как число.").arg(i).arg(o.value(QStringLiteral("row_key")).toString(), fields[k]));
                }
                quantities[k] = number.value;
            }
            AiDisciplineRowInput ri;
            ri.rowKey = o.value(QStringLiteral("row_key")).toString();
            ri.ifcGlobalId = o.value(QStringLiteral("ifc_global_id")).toString();
            ri.dwgRegionHandle = o.value(QStringLiteral("dwg_region_handle")).toString();
            ri.xlsxCellRef = o.value(QStringLiteral("xlsx_cell_ref")).toString();
            ri.discipline = o.value(QStringLiteral("discipline")).toString();
            ri.measuredQuantity = quantities[0];
            ri.specQuantity = quantities[1];
            ri.tolerance = qMax(0.0, o.value(QStringLiteral("tolerance")).toDouble(1e-3));
            ri.calcProcedureId = o.value(QStringLiteral("calc_procedure_id")).toString();
            ri.calcInputs = o.value(QStringLiteral("calc_inputs")).toObject();
            ri.calcProfileId = o.value(QStringLiteral("calc_profile_id")).toString();
            ri.revisionId = o.value(QStringLiteral("revision_id")).toString();
            inputs.append(ri);
        }
        const QString registerId = [&args]() {
            const QString rid = args.value(QStringLiteral("register_id")).toString().trimmed();
            return rid.isEmpty() ? args.value(QStringLiteral("project_dir")).toString().trimmed() : rid;
        }();
        QStringList removedKeys;
        for (const QJsonValue &rv : args.value(QStringLiteral("removed_row_keys")).toArray()) {
            const QString rk = rv.toString().trimmed();
            if (!rk.isEmpty()) removedKeys.append(rk);
        }
        const bool forceFull = args.value(QStringLiteral("force_full_rebuild")).toBool(false);
        const QJsonObject remarksObj = args.value(QStringLiteral("manual_remarks")).toObject();

        if (!registerId.isEmpty()) {
            static QMutex sRegisterMutex;
            static QHash<QString, AiIncrementalDisciplineRegister> sRegisterCache;
            static QStringList sRegisterLru;
            QMutexLocker lock(&sRegisterMutex);
            if (!sRegisterCache.contains(registerId) && sRegisterLru.size() >= 32) {
                const QString evict = sRegisterLru.takeFirst();
                sRegisterCache.remove(evict);
            }
            sRegisterLru.removeAll(registerId);
            sRegisterLru.append(registerId);
            AiIncrementalDisciplineRegister &reg = sRegisterCache[registerId];
            const AiDisciplineUpdateStats stats = (reg.rows().isEmpty() || forceFull)
                ? reg.fullRebuild(inputs)
                : reg.incrementalUpdate(inputs, removedKeys);
            for (auto it = remarksObj.constBegin(); it != remarksObj.constEnd(); ++it) {
                const QString remark = it.value().toString().trimmed();
                if (!remark.isEmpty()) reg.addManualRemark(it.key(), remark);
            }
            res.insert(QStringLiteral("register_id"), registerId);
            res.insert(QStringLiteral("discipline_register"), reg.toJson());
            res.insert(QStringLiteral("discipline_stats"), stats.toJson());
        } else {
            AiIncrementalDisciplineRegister reg;
            const AiDisciplineUpdateStats stats = reg.fullRebuild(inputs);
            for (auto it = remarksObj.constBegin(); it != remarksObj.constEnd(); ++it) {
                const QString remark = it.value().toString().trimmed();
                if (!remark.isEmpty()) reg.addManualRemark(it.key(), remark);
            }
            res.insert(QStringLiteral("discipline_register"), reg.toJson());
            res.insert(QStringLiteral("discipline_stats"), stats.toJson());
        }
    }

    return makeOk(res);
}
