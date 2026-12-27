#include "AiBimEngine.h"
#include "AiFileBoundaryPolicy.h"
#include "AiAgentService.h"
#include "AiExcelProEngine.h"
#include "engineering/AiBcfIssueExporter.h"
#include "engineering/AiCalcInputReader.h"
#include "engineering/AiCrossSourceLinker.h"
#include "engineering/AiIfc2dSlicer.h"
#include "engineering/AiIfc3dSceneRenderer.h"
#include "engineering/AiIfcBuilder.h"
#include "engineering/AiIfcGeometryProvider.h"
#include "engineering/AiIfcModelIndex.h"
#include "engineering/AiIfcRevisionDiffer.h"
#include "engineering/AiIncrementalDisciplineRegister.h"
#include "engineering/AiMepGraphCalcVerifier.h"
#include "engineering/AiMepGraphExtractor.h"
#include "engineering/AiPointCloudSlicer.h"
#include "engineering/AiSpatialClashEngine.h"
#include "twin/AiBuildingIr.h"
#include "twin/AiProjectTwinSync.h"

#include <QDate>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QMap>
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

struct StepEntity {
    int id = 0;
    QString type; // UPPERCASE e.g. "IFCWALL"
    QStringList args;
};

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
    int placementRef = 0;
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
    QMap<QString, QString> keyProps;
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

    double lengthToMeters = 1.0; // 0.001 for mm, 1.0 for m
    QString lengthUnitLabel;
    bool hasAreaUnit = false;
    bool hasVolumeUnit = false;

    int projectCount = 0;
    int siteCount = 0;
    int buildingCount = 0;
    QList<QPair<QString, double>> storeys; // name, elevation (m)
    QHash<int, StepEntity> entities;
    QList<IfcElementInfo> elements;
    QList<IfcElementInfo> spaces;
};

QStringList splitTopLevelArgs(const QString &body)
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

QString unquoteStepArg(const QString &arg)
{
    const QString t = arg.trimmed();
    if (t.isEmpty() || t == QLatin1String("$") || t == QLatin1String("*")) return {};
    if (t.size() >= 2 && t.startsWith(QLatin1Char('\'')) && t.endsWith(QLatin1Char('\''))) {
        return AiBimEngine::decodeStepString(t.mid(1, t.size() - 2));
    }
    // Handle typed values like IFCLABEL('text') / IFCIDENTIFIER('id') / IFCTEXT('...')
    const int lp = t.indexOf(QLatin1Char('('));
    if (lp > 0 && t.endsWith(QLatin1Char(')'))) {
        return unquoteStepArg(t.mid(lp + 1, t.size() - lp - 2));
    }
    return {};
}

double parseStepDouble(const QString &arg, bool *okOut = nullptr)
{
    QString t = arg.trimmed();
    if (t.isEmpty() || t == QLatin1String("$") || t == QLatin1String("*")) {
        if (okOut) *okOut = false;
        return 0.0;
    }
    const int lp = t.indexOf(QLatin1Char('('));
    if (lp > 0 && t.endsWith(QLatin1Char(')'))) {
        t = t.mid(lp + 1, t.size() - lp - 2).trimmed();
    }
    bool ok = false;
    const double v = t.toDouble(&ok);
    if (okOut) *okOut = ok;
    return ok ? v : 0.0;
}

int parseStepRef(const QString &arg)
{
    const QString t = arg.trimmed();
    if (t.size() >= 2 && t.startsWith(QLatin1Char('#'))) {
        bool ok = false;
        const int id = t.mid(1).toInt(&ok);
        return ok ? id : 0;
    }
    return 0;
}

QList<int> parseStepRefList(const QString &arg)
{
    QList<int> ids;
    QString t = arg.trimmed();
    if (t.startsWith(QLatin1Char('(')) && t.endsWith(QLatin1Char(')'))) {
        t = t.mid(1, t.size() - 2);
    }
    for (const QString &part : t.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        const int ref = parseStepRef(part);
        if (ref > 0) ids.append(ref);
    }
    return ids;
}

bool isAuditableBuildingElement(const QString &ifcClass)
{
    static const QSet<QString> kClasses = {
        QStringLiteral("IFCWALL"), QStringLiteral("IFCWALLSTANDARDCASE"), QStringLiteral("IFCCURTAINWALL"),
        QStringLiteral("IFCSLAB"), QStringLiteral("IFCSLABSTANDARDCASE"), QStringLiteral("IFCROOF"),
        QStringLiteral("IFCCOLUMN"), QStringLiteral("IFCCOLUMNSTANDARDCASE"),
        QStringLiteral("IFCBEAM"), QStringLiteral("IFCBEAMSTANDARDCASE"),
        QStringLiteral("IFCFOOTING"), QStringLiteral("IFCPILE"), QStringLiteral("IFCMEMBER"),
        QStringLiteral("IFCPLATE"), QStringLiteral("IFCREINFORCINGBAR"), QStringLiteral("IFCREINFORCINGMESH"),
        QStringLiteral("IFCDOOR"), QStringLiteral("IFCDOORSTANDARDCASE"),
        QStringLiteral("IFCWINDOW"), QStringLiteral("IFCWINDOWSTANDARDCASE"),
        QStringLiteral("IFCSTAIR"), QStringLiteral("IFCSTAIRFLIGHT"), QStringLiteral("IFCRAMP"),
        QStringLiteral("IFCRAILING"), QStringLiteral("IFCCOVERING"), QStringLiteral("IFCFURNISHINGELEMENT"),
        QStringLiteral("IFCFURNITURE"), QStringLiteral("IFCBUILDINGELEMENTPROXY"),
        QStringLiteral("IFCDUCTSEGMENT"), QStringLiteral("IFCDUCTFITTING"), QStringLiteral("IFCPIPESEGMENT"),
        QStringLiteral("IFCPIPEFITTING"), QStringLiteral("IFCCABLESEGMENT"), QStringLiteral("IFCCABLECARRIERSEGMENT"),
        QStringLiteral("IFCFLOWTERMINAL"), QStringLiteral("IFCFLOWSEGMENT"), QStringLiteral("IFCFLOWFITTING"),
        QStringLiteral("IFCFLOWCONTROLLER"), QStringLiteral("IFCFLOWMOVINGDEVICE"), QStringLiteral("IFCFLOWSTORAGEDEVICE"),
        QStringLiteral("IFCENERGYCONVERSIONDEVICE"), QStringLiteral("IFCDISTRIBUTIONELEMENT"),
        QStringLiteral("IFCDISTRIBUTIONCONTROLELEMENT"), QStringLiteral("IFCAIRTERMINAL"),
        QStringLiteral("IFCSANITARYTERMINAL"), QStringLiteral("IFCLIGHTFIXTURE"), QStringLiteral("IFCELECTRICDISTRIBUTIONBOARD"),
        QStringLiteral("IFCPUMP"), QStringLiteral("IFCFAN"), QStringLiteral("IFCBOILER"), QStringLiteral("IFCCHILLER"),
        QStringLiteral("IFCVALVE"), QStringLiteral("IFCDAMPER")
    };
    return kClasses.contains(ifcClass);
}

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
    if (ifcClass.contains(QLatin1String("FLOW")) || ifcClass.contains(QLatin1String("DISTRIBUTION")) || ifcClass == QLatin1String("IFCBOILER") || ifcClass == QLatin1String("IFCCHILLER")) return QStringLiteral("Инженерное оборудование и сети");
    if (ifcClass == QLatin1String("IFCBUILDINGELEMENTPROXY")) return QStringLiteral("Прокси-элементы (BuildingElementProxy)");
    return QStringLiteral("Прочие элементы (%1)").arg(ifcClass);
}

bool parseIfcFile(const QString &filePath, ParsedIfcModel &out, QString *errOut)
{
    QFileInfo fi(filePath);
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

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Не удалось открыть IFC-файл: %1").arg(f.errorString());
        return false;
    }
    const QByteArray rawBytes = f.readAll();
    if (!rawBytes.left(512).contains("ISO-10303-21")) {
        if (errOut) *errOut = QStringLiteral("Файл не содержит заголовка ISO-10303-21 (это не текстовый STEP IFC-файл).");
        return false;
    }

    out = ParsedIfcModel{};
    out.filePath = fi.absoluteFilePath();
    out.fileName = fi.fileName();
    out.fileSizeBytes = fi.size();

    // Parse statement-by-statement respecting single quotes and /* ... */ comments
    const QString text = QString::fromUtf8(rawBytes);
    const int totalLen = text.size();
    bool inData = false;
    bool inHeader = false;

    QString stmt;
    stmt.reserve(256);
    bool inStr = false;
    bool inComment = false;

    auto processStatement = [&](const QString &rawStmt) {
        const QString s = rawStmt.trimmed();
        if (s.isEmpty()) return;
        if (s == QLatin1String("HEADER")) { inHeader = true; inData = false; return; }
        if (s == QLatin1String("DATA")) { inData = true; inHeader = false; return; }
        if (s == QLatin1String("ENDSEC") || s == QLatin1String("END-ISO-10303-21")) { inHeader = false; inData = false; return; }

        if (inHeader) {
            const int lp = s.indexOf(QLatin1Char('('));
            const int rp = s.lastIndexOf(QLatin1Char(')'));
            if (lp <= 0 || rp <= lp) return;
            const QString hName = s.left(lp).trimmed().toUpper();
            const QStringList hArgs = splitTopLevelArgs(s.mid(lp + 1, rp - lp - 1));
            if (hName == QLatin1String("FILE_SCHEMA") && !hArgs.isEmpty()) {
                QString sch = hArgs.at(0);
                sch.remove(QLatin1Char('(')).remove(QLatin1Char(')'));
                out.schema = unquoteStepArg(sch.section(QLatin1Char(','), 0, 0)).trimmed();
            } else if (hName == QLatin1String("FILE_NAME")) {
                if (hArgs.size() > 1) out.timestamp = unquoteStepArg(hArgs.at(1));
                if (hArgs.size() > 3) {
                    QString org = hArgs.at(3);
                    org.remove(QLatin1Char('(')).remove(QLatin1Char(')'));
                    out.organization = unquoteStepArg(org.section(QLatin1Char(','), 0, 0));
                }
                if (hArgs.size() > 4) out.authoringApp = unquoteStepArg(hArgs.at(4));
                if (out.authoringApp.isEmpty() && hArgs.size() > 5) out.authoringApp = unquoteStepArg(hArgs.at(5));
            }
            return;
        }

        if (inData && s.startsWith(QLatin1Char('#'))) {
            const int eq = s.indexOf(QLatin1Char('='));
            const int lp = s.indexOf(QLatin1Char('('), eq + 1);
            const int rp = s.lastIndexOf(QLatin1Char(')'));
            if (eq <= 1 || lp <= eq || rp <= lp) return;
            bool okId = false;
            const int id = s.mid(1, eq - 1).trimmed().toInt(&okId);
            if (!okId || id <= 0) return;

            StepEntity ent;
            ent.id = id;
            ent.type = s.mid(eq + 1, lp - eq - 1).trimmed().toUpper();
            ent.args = splitTopLevelArgs(s.mid(lp + 1, rp - lp - 1));
            out.entities.insert(id, std::move(ent));
        }
    };

    for (int i = 0; i < totalLen; ++i) {
        const QChar ch = text.at(i);
        if (inComment) {
            if (ch == QLatin1Char('*') && i + 1 < totalLen && text.at(i + 1) == QLatin1Char('/')) {
                inComment = false;
                ++i;
            }
            continue;
        }
        if (inStr) {
            stmt.append(ch);
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < totalLen && text.at(i + 1) == QLatin1Char('\'')) {
                    stmt.append(text.at(++i));
                } else {
                    inStr = false;
                }
            }
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < totalLen && text.at(i + 1) == QLatin1Char('*')) {
            inComment = true;
            ++i;
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inStr = true;
            stmt.append(ch);
        } else if (ch == QLatin1Char(';')) {
            processStatement(stmt);
            stmt.clear();
        } else if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n')) {
            if (!stmt.isEmpty()) stmt.append(QLatin1Char(' '));
        } else {
            stmt.append(ch);
        }
    }

    if (out.entities.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("В секции DATA IFC-файла не найдено ни одной сущности STEP.");
        return false;
    }

    // 1. Units (IfcSIUnit)
    for (const auto &ent : out.entities) {
        if (ent.type == QLatin1String("IFCSIUNIT") && ent.args.size() >= 4) {
            const QString uType = ent.args.at(1).trimmed().toUpper();
            const QString prefix = ent.args.at(2).trimmed().toUpper();
            const QString uName = ent.args.at(3).trimmed().toUpper();
            if (uType == QLatin1String(".LENGTHUNIT.") && uName == QLatin1String(".METRE.")) {
                if (prefix == QLatin1String(".MILLI.")) {
                    out.lengthToMeters = 0.001;
                    out.lengthUnitLabel = QStringLiteral("мм");
                } else if (prefix == QLatin1String(".CENTI.")) {
                    out.lengthToMeters = 0.01;
                    out.lengthUnitLabel = QStringLiteral("см");
                } else {
                    out.lengthToMeters = 1.0;
                    out.lengthUnitLabel = QStringLiteral("м");
                }
            } else if (uType == QLatin1String(".AREAUNIT.")) {
                out.hasAreaUnit = true;
            } else if (uType == QLatin1String(".VOLUMEUNIT.")) {
                out.hasVolumeUnit = true;
            }
        }
    }

    // 2. Spatial containers (Project, Site, Building, Storeys) & Authoring app fallback
    QHash<int, QString> storeyNamesById;
    for (const auto &ent : out.entities) {
        if (ent.type == QLatin1String("IFCPROJECT")) {
            ++out.projectCount;
            if (out.projectName.isEmpty() && ent.args.size() > 2) {
                out.projectName = unquoteStepArg(ent.args.at(2));
            }
        } else if (ent.type == QLatin1String("IFCSITE")) {
            ++out.siteCount;
        } else if (ent.type == QLatin1String("IFCBUILDING")) {
            ++out.buildingCount;
            if (out.buildingName.isEmpty() && ent.args.size() > 2) {
                out.buildingName = unquoteStepArg(ent.args.at(2));
            }
        } else if (ent.type == QLatin1String("IFCBUILDINGSTOREY")) {
            QString sName = ent.args.size() > 2 ? unquoteStepArg(ent.args.at(2)) : QString();
            if (sName.isEmpty() && ent.args.size() > 7) sName = unquoteStepArg(ent.args.at(7));
            if (sName.isEmpty()) sName = QStringLiteral("Этаж #%1").arg(ent.id);
            const double elevRaw = (ent.args.size() > 9) ? parseStepDouble(ent.args.at(9)) : 0.0;
            const double elevM = elevRaw * out.lengthToMeters;
            storeyNamesById.insert(ent.id, sName);
            out.storeys.append({sName, elevM});
        } else if (ent.type == QLatin1String("IFCAPPLICATION") && out.authoringApp.isEmpty() && ent.args.size() > 2) {
            const QString appFull = unquoteStepArg(ent.args.at(2));
            const QString appVer = unquoteStepArg(ent.args.at(1));
            out.authoringApp = appVer.isEmpty() ? appFull : QStringLiteral("%1 %2").arg(appFull, appVer);
        }
    }
    std::sort(out.storeys.begin(), out.storeys.end(), [](const auto &a, const auto &b) { return a.second < b.second; });

    // 3. Spatial containment: IfcRelContainedInSpatialStructure + IfcRelAggregates (for IfcSpace under IfcBuildingStorey)
    QHash<int, QString> elemToStorey;
    for (const auto &ent : out.entities) {
        if (ent.type == QLatin1String("IFCRELCONTAINEDINSPATIALSTRUCTURE") && ent.args.size() >= 6) {
            const int containerId = parseStepRef(ent.args.at(5));
            const QString sName = storeyNamesById.value(containerId);
            const QString fallbackContainer = sName.isEmpty() && out.entities.contains(containerId)
                ? out.entities.value(containerId).type
                : sName;
            if (!fallbackContainer.isEmpty()) {
                for (int eid : parseStepRefList(ent.args.at(4))) {
                    elemToStorey.insert(eid, fallbackContainer);
                }
            }
        } else if (ent.type == QLatin1String("IFCRELAGGREGATES") && ent.args.size() >= 6) {
            const int parentId = parseStepRef(ent.args.at(4));
            if (storeyNamesById.contains(parentId)) {
                const QString sName = storeyNamesById.value(parentId);
                for (int childId : parseStepRefList(ent.args.at(5))) {
                    elemToStorey.insert(childId, sName);
                }
            }
        }
    }

    // 4. PropertySets, ElementQuantities, Classifications, Types
    struct PropAgg {
        int psetCount = 0;
        bool hasLoadBearing = false;
        bool hasIsExternal = false;
        bool hasFireRating = false;
        double lengthM = 0.0;
        double areaM2 = 0.0;
        double volumeM3 = 0.0;
        double weightKg = 0.0;
        QMap<QString, QString> keyProps;
    };
    QHash<int, PropAgg> elemProps;
    QHash<int, QString> elemClassCode;
    QHash<int, QString> elemTypeName;

    for (const auto &ent : out.entities) {
        if (ent.type == QLatin1String("IFCRELDEFINESBYPROPERTIES") && ent.args.size() >= 6) {
            const int defId = parseStepRef(ent.args.at(5));
            const auto defIt = out.entities.constFind(defId);
            if (defIt == out.entities.cend()) continue;
            const QList<int> relIds = parseStepRefList(ent.args.at(4));

            if (defIt->type == QLatin1String("IFCPROPERTYSET") && defIt->args.size() >= 5) {
                const QList<int> propIds = parseStepRefList(defIt->args.at(4));
                bool lb = false, ext = false, fr = false;
                QMap<QString, QString> kv;
                for (int pid : propIds) {
                    const auto pIt = out.entities.constFind(pid);
                    if (pIt == out.entities.cend() || pIt->type != QLatin1String("IFCPROPERTYSINGLEVALUE") || pIt->args.size() < 3) continue;
                    const QString pName = unquoteStepArg(pIt->args.at(0));
                    const QString pLow = pName.toLower();
                    const QString valRaw = pIt->args.at(2).trimmed();
                    const QString valStr = unquoteStepArg(valRaw).isEmpty() ? valRaw : unquoteStepArg(valRaw);
                    if (pLow == QLatin1String("loadbearing")) lb = true;
                    else if (pLow == QLatin1String("isexternal")) ext = true;
                    else if (pLow == QLatin1String("firerating")) fr = true;
                    if (pLow == QLatin1String("reference") || pLow == QLatin1String("firerating") ||
                        pLow == QLatin1String("loadbearing") || pLow == QLatin1String("isexternal") ||
                        pLow == QLatin1String("mark") || pLow == QLatin1String("марка")) {
                        kv.insert(pName, valStr.left(80));
                    }
                }
                for (int eid : relIds) {
                    auto &pa = elemProps[eid];
                    pa.psetCount++;
                    if (lb) pa.hasLoadBearing = true;
                    if (ext) pa.hasIsExternal = true;
                    if (fr) pa.hasFireRating = true;
                    for (auto kit = kv.cbegin(); kit != kv.cend(); ++kit) pa.keyProps.insert(kit.key(), kit.value());
                }
            } else if (defIt->type == QLatin1String("IFCELEMENTQUANTITY") && defIt->args.size() >= 6) {
                double len = 0.0, area = 0.0, vol = 0.0, wt = 0.0;
                for (int qid : parseStepRefList(defIt->args.at(5))) {
                    const auto qIt = out.entities.constFind(qid);
                    if (qIt == out.entities.cend() || qIt->args.size() < 4) continue;
                    const QString qName = unquoteStepArg(qIt->args.at(0)).toLower();
                    const double qVal = parseStepDouble(qIt->args.at(3));
                    if (qVal <= 0.0) continue;
                    if (qIt->type == QLatin1String("IFCQUANTITYLENGTH")) {
                        if (qName.contains(QLatin1String("length")) || len <= 0.0) len = qVal;
                    } else if (qIt->type == QLatin1String("IFCQUANTITYAREA")) {
                        if (qName.contains(QLatin1String("netfloor")) || qName.contains(QLatin1String("netside")) ||
                            qName.contains(QLatin1String("netarea")) || area <= 0.0) {
                            area = qVal;
                        }
                    } else if (qIt->type == QLatin1String("IFCQUANTITYVOLUME")) {
                        if (qName.contains(QLatin1String("netvolume")) || vol <= 0.0) vol = qVal;
                    } else if (qIt->type == QLatin1String("IFCQUANTITYWEIGHT")) {
                        if (wt <= 0.0) wt = qVal;
                    }
                }
                for (int eid : relIds) {
                    auto &pa = elemProps[eid];
                    if (len > 0.0 && pa.lengthM <= 0.0) pa.lengthM = (len > 500.0 && out.lengthToMeters < 0.01) ? len * out.lengthToMeters : len;
                    if (area > 0.0 && pa.areaM2 <= 0.0) pa.areaM2 = area;
                    if (vol > 0.0 && pa.volumeM3 <= 0.0) pa.volumeM3 = vol;
                    if (wt > 0.0 && pa.weightKg <= 0.0) pa.weightKg = wt;
                }
            }
        } else if (ent.type == QLatin1String("IFCRELASSOCIATESCLASSIFICATION") && ent.args.size() >= 6) {
            const int clsId = parseStepRef(ent.args.at(5));
            QString code;
            const auto cIt = out.entities.constFind(clsId);
            if (cIt != out.entities.cend()) {
                if (cIt->args.size() > 1) code = unquoteStepArg(cIt->args.at(1));
                if (code.isEmpty() && cIt->args.size() > 2) code = unquoteStepArg(cIt->args.at(2));
            }
            if (code.isEmpty()) code = QStringLiteral("CLASSIFIED");
            for (int eid : parseStepRefList(ent.args.at(4))) {
                elemClassCode.insert(eid, code);
            }
        } else if (ent.type == QLatin1String("IFCRELDEFINESBYTYPE") && ent.args.size() >= 6) {
            const int typeId = parseStepRef(ent.args.at(5));
            const auto tIt = out.entities.constFind(typeId);
            if (tIt != out.entities.cend() && tIt->args.size() > 2) {
                const QString tName = unquoteStepArg(tIt->args.at(2));
                if (!tName.isEmpty()) {
                    for (int eid : parseStepRefList(ent.args.at(4))) {
                        elemTypeName.insert(eid, tName);
                    }
                }
            }
        }
    }

    // 5. Collect all building/MEP elements & IfcSpaces
    for (const auto &ent : out.entities) {
        const bool isSpace = (ent.type == QLatin1String("IFCSPACE"));
        if (!isSpace && !isAuditableBuildingElement(ent.type)) continue;

        IfcElementInfo info;
        info.stepId = ent.id;
        info.ifcClass = ent.type;
        if (ent.args.size() > 0) info.globalId = unquoteStepArg(ent.args.at(0));
        if (ent.args.size() > 2) info.name = unquoteStepArg(ent.args.at(2));
        if (ent.args.size() > 3) info.description = unquoteStepArg(ent.args.at(3));
        if (ent.args.size() > 4) info.objectType = unquoteStepArg(ent.args.at(4));
        if (info.objectType.isEmpty()) info.objectType = elemTypeName.value(ent.id);
        if (ent.args.size() > 5) info.placementRef = parseStepRef(ent.args.at(5));
        if (isSpace && ent.args.size() > 7) info.longName = unquoteStepArg(ent.args.at(7));
        if (!isSpace && ent.args.size() > 7) info.tag = unquoteStepArg(ent.args.at(7));
        info.storey = elemToStorey.value(ent.id);

        if (elemProps.contains(ent.id)) {
            const auto &pa = elemProps[ent.id];
            info.psetCount = pa.psetCount;
            info.hasLoadBearing = pa.hasLoadBearing;
            info.hasIsExternal = pa.hasIsExternal;
            info.hasFireRating = pa.hasFireRating;
            info.lengthM = pa.lengthM;
            info.areaM2 = pa.areaM2;
            info.volumeM3 = pa.volumeM3;
            info.weightKg = pa.weightKg;
            info.keyProps = pa.keyProps;
        }
        if (elemClassCode.contains(ent.id)) {
            info.hasClassification = true;
            info.classificationCode = elemClassCode.value(ent.id);
        }

        if (isSpace) out.spaces.append(std::move(info));
        else out.elements.append(std::move(info));
    }

    return true;
}

bool extractPlacementOriginMeters(const ParsedIfcModel &m, int placementRef, double &xM, double &yM, double &zM)
{
    xM = yM = zM = 0.0;
    if (placementRef <= 0) return false;

    auto readVec = [&](int refId, double scale, const AiVec3d &def, bool *okOut) -> AiVec3d {
        if (okOut) *okOut = false;
        const auto it = m.entities.constFind(refId);
        if (it == m.entities.cend() || it->args.isEmpty()) return def;
        QString coords = it->args.at(0).trimmed();
        if (coords.startsWith(QLatin1Char('(')) && coords.endsWith(QLatin1Char(')'))) {
            coords = coords.mid(1, coords.size() - 2);
        }
        const QStringList nums = coords.split(QLatin1Char(','), Qt::SkipEmptyParts);
        if (nums.size() < 2) return def;
        if (okOut) *okOut = true;
        return AiVec3d{
            parseStepDouble(nums.at(0)) * scale,
            parseStepDouble(nums.at(1)) * scale,
            nums.size() >= 3 ? parseStepDouble(nums.at(2)) * scale : 0.0
        };
    };

    AiMat4d world = AiMat4d::identity();
    QSet<int> visited;
    int cur = placementRef;
    bool any = false;
    while (cur > 0 && !visited.contains(cur) && visited.size() < 32) {
        visited.insert(cur);
        const auto pIt = m.entities.constFind(cur);
        if (pIt == m.entities.cend() || pIt->type != QLatin1String("IFCLOCALPLACEMENT") || pIt->args.size() < 2) break;
        const int parentRef = parseStepRef(pIt->args.at(0));
        const int axisRef = parseStepRef(pIt->args.at(1));
        const auto aIt = m.entities.constFind(axisRef);
        if (aIt != m.entities.cend() && !aIt->args.isEmpty()) {
            bool okPt = false;
            const AiVec3d orig = readVec(parseStepRef(aIt->args.at(0)), m.lengthToMeters, {0.0, 0.0, 0.0}, &okPt);
            bool hasZ = false;
            const AiVec3d zVec = (aIt->args.size() >= 2)
                ? readVec(parseStepRef(aIt->args.at(1)), 1.0, {0.0, 0.0, 1.0}, &hasZ)
                : AiVec3d{0.0, 0.0, 1.0};
            bool hasX = false;
            const AiVec3d xVec = (aIt->args.size() >= 3)
                ? readVec(parseStepRef(aIt->args.at(2)), 1.0, {1.0, 0.0, 0.0}, &hasX)
                : AiVec3d{1.0, 0.0, 0.0};
            const AiMat4d local = AiMat4d::fromAxis2Placement3D(orig, zVec, xVec, hasZ, hasX);
            // Walking bottom-up: world = localParent * childWorld
            world = AiMat4d::multiply(local, world);
            if (okPt) any = true;
        }
        cur = parentRef;
    }
    if (any) {
        const AiVec3d o = world.origin();
        xM = o.x;
        yM = o.y;
        zM = o.z;
    }
    return any;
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
    if (!parseIfcFile(filePath, m, &err)) {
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

    // Check 4: GlobalId uniqueness & validity across elements + spaces
    QHash<QString, int> gidCounts;
    QStringList invalidGids;
    QStringList duplicateGids;
    QStringList orphanElemGids;
    QStringList unnamedElemGids;
    QStringList outlierGids;
    QStringList noPsetGids;
    QStringList missingStructAttrsGids;
    int classifiedCount = 0;
    int withPsetCount = 0;
    int structElemsCount = 0;

    auto checkGid = [&](const IfcElementInfo &el) {
        if (el.globalId.isEmpty() || el.globalId.size() != 22) {
            invalidGids.append(el.globalId.isEmpty() ? QStringLiteral("#%1").arg(el.stepId) : el.globalId);
        } else {
            const int c = gidCounts.value(el.globalId, 0) + 1;
            gidCounts.insert(el.globalId, c);
            if (c == 2) duplicateGids.append(el.globalId);
        }
    };

    for (const auto &el : m.elements) {
        checkGid(el);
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

        double xM = 0, yM = 0, zM = 0;
        if (extractPlacementOriginMeters(m, el.placementRef, xM, yM, zM)) {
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
        checkGid(sp);
        if (sp.name.trimmed().isEmpty() && sp.longName.trimmed().isEmpty()) {
            unnamedSpaces.append(sp.globalId.isEmpty() ? QStringLiteral("#%1").arg(sp.stepId) : sp.globalId);
        }
        if (sp.areaM2 <= 0.0) {
            noAreaSpaces.append(sp.globalId.isEmpty() ? QStringLiteral("#%1").arg(sp.stepId) : sp.globalId);
        }
    }

    if (!invalidGids.isEmpty()) {
        addIssue(QStringLiteral("error"), QStringLiteral("invalid_global_id"),
                 QStringLiteral("Обнаружены элементы с пустым или некорректным GlobalId (длина ≠ 22): %1 шт.").arg(invalidGids.size()),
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
        {"total_step_entities", m.entities.size()},
        {"elements_count", m.elements.size()},
        {"spaces_count", m.spaces.size()},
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

    // 1. Rooms explication (IfcSpace)
    QJsonArray roomsArr;
    double totalRoomArea = 0.0;
    double totalRoomVol = 0.0;
    for (const auto &sp : m.spaces) {
        totalRoomArea += sp.areaM2;
        totalRoomVol += sp.volumeM3;
        roomsArr.append(QJsonObject{
            {"storey", sp.storey.isEmpty() ? QStringLiteral("Без этажа") : sp.storey},
            {"number", sp.name},
            {"name", sp.longName.isEmpty() ? sp.name : sp.longName},
            {"area_m2", qRound(sp.areaM2 * 100.0) / 100.0},
            {"volume_m3", qRound(sp.volumeM3 * 100.0) / 100.0},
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
        r.volumeM3 += el.volumeM3;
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
            {"volume_m3", qRound(r.volumeM3 * 1000.0) / 1000.0}
        });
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
        {"elements_boq", boqArr}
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
        const QJsonObject xlRes = AiExcelProEngine::buildExcelPro(QJsonObject{
            {"output_path", outXlsx},
            {"sheets", sheets}
        });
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
    if (!parseIfcFile(oldPath, mOld, &err)) return makeError(QStringLiteral("Старая версия IFC: %1").arg(err));
    if (!parseIfcFile(newPath, mNew, &err)) return makeError(QStringLiteral("Новая версия IFC: %1").arg(err));

    const int maxChanges = qBound(10, args.value("max_changes").toInt(80), 500);

    auto indexAll = [](const ParsedIfcModel &m) {
        QHash<QString, IfcElementInfo> map;
        for (const auto &e : m.elements) {
            if (!e.globalId.isEmpty()) map.insert(e.globalId, e);
        }
        for (const auto &s : m.spaces) {
            if (!s.globalId.isEmpty()) map.insert(s.globalId, s);
        }
        return map;
    };

    const QHash<QString, IfcElementInfo> oldMap = indexAll(mOld);
    const QHash<QString, IfcElementInfo> newMap = indexAll(mNew);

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
        if (qAbs(oe.areaM2 - ne.areaM2) > 0.01) deltas << QStringLiteral("площадь: %1 → %2 м²").arg(oe.areaM2, 0, 'f', 2).arg(ne.areaM2, 0, 'f', 2);
        if (qAbs(oe.volumeM3 - ne.volumeM3) > 0.005) deltas << QStringLiteral("объём: %1 → %2 м³").arg(oe.volumeM3, 0, 'f', 3).arg(ne.volumeM3, 0, 'f', 3);
        if (qAbs(oe.lengthM - ne.lengthM) > 0.01) deltas << QStringLiteral("длина: %1 → %2 м").arg(oe.lengthM, 0, 'f', 2).arg(ne.lengthM, 0, 'f', 2);
        if (oe.psetCount != ne.psetCount) deltas << QStringLiteral("PropertySets: %1 → %2").arg(oe.psetCount).arg(ne.psetCount);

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

    // W3-13: Run geometric & address-aware revision diff via AiIfcRevisionDiffer
    AiIfcLoadOptions loadOldOpts;
    loadOldOpts.fileId = QFileInfo(oldPath).fileName();
    loadOldOpts.revisionId = QStringLiteral("old");
    AiIfcLoadOptions loadNewOpts;
    loadNewOpts.fileId = QFileInfo(newPath).fileName();
    loadNewOpts.revisionId = QStringLiteral("new");
    const AiIfcModelIndex oldIdx = AiIfcModelIndex::loadFromFile(oldPath, loadOldOpts);
    const AiIfcModelIndex newIdx = AiIfcModelIndex::loadFromFile(newPath, loadNewOpts);

    AiIfcDiffOptions diffOpts;
    diffOpts.positionTolMeters = qMax(1e-6, args.value(QStringLiteral("position_tol_m")).toDouble(1e-3));
    diffOpts.quantityTol = qMax(1e-6, args.value(QStringLiteral("quantity_tol")).toDouble(1e-4));
    diffOpts.trackPropertyChanges = args.value(QStringLiteral("track_property_changes")).toBool(true);
    diffOpts.trackQuantityChanges = args.value(QStringLiteral("track_quantity_changes")).toBool(true);

    QJsonArray movedArr;
    int movedCount = 0;
    int stepRenumberedCount = 0;
    QJsonObject revisionDiffJson;
    if (oldIdx.isOk() && newIdx.isOk()) {
        const AiIfcDiffReport revDiff = AiIfcRevisionDiffer::compare(oldIdx, newIdx, diffOpts);
        if (revDiff.ok) {
            movedCount = revDiff.movedCount;
            stepRenumberedCount = revDiff.stepRenumberedCount;
            revisionDiffJson = revDiff.toJson();

            QSet<QString> alreadyModifiedGids;
            for (const QJsonValue &mv : modifiedArr) {
                alreadyModifiedGids.insert(mv.toObject().value(QStringLiteral("global_id")).toString());
            }

            for (const AiIfcDiffEntry &entry : revDiff.entries) {
                const bool isMoved = entry.changeKinds.contains(AiIfcDiffChangeKind::Moved);
                if (!isMoved) continue;
                if (movedArr.size() < maxChanges) {
                    movedArr.append(entry.toJson());
                }
                if (!alreadyModifiedGids.contains(entry.globalId)) {
                    ++modifiedCount;
                    --unchangedCount;
                    if (unchangedCount < 0) unchangedCount = 0;
                    bumpClass(entry.ifcClass.toUpper(), "modified");
                    alreadyModifiedGids.insert(entry.globalId);
                    if (modifiedArr.size() < maxChanges) {
                        const QString moveDesc = QStringLiteral("перемещение: %1 м ([%2,%3,%4] → [%5,%6,%7])")
                            .arg(entry.moveDistanceMeters, 0, 'f', 3)
                            .arg(entry.oldOriginMeters.x, 0, 'f', 2)
                            .arg(entry.oldOriginMeters.y, 0, 'f', 2)
                            .arg(entry.oldOriginMeters.z, 0, 'f', 2)
                            .arg(entry.newOriginMeters.x, 0, 'f', 2)
                            .arg(entry.newOriginMeters.y, 0, 'f', 2)
                            .arg(entry.newOriginMeters.z, 0, 'f', 2);
                        modifiedArr.append(QJsonObject{
                            {"global_id", entry.globalId},
                            {"ifc_class", entry.ifcClass.toUpper()},
                            {"category", russianCategoryForIfcClass(entry.ifcClass.toUpper())},
                            {"name", entry.name},
                            {"storey", entry.newStorey},
                            {"move_distance_m", entry.moveDistanceMeters},
                            {"changes", QJsonArray{moveDesc}}
                        });
                    }
                }
            }
        }
    }

    QJsonObject resObj{
        {"engine", QStringLiteral("AiBimEngine C++ IFC GlobalId + Geometric Revision Diff")},
        {"old_file", mOld.fileName},
        {"new_file", mNew.fileName},
        {"old_elements_total", oldMap.size()},
        {"new_elements_total", newMap.size()},
        {"added_count", addedCount},
        {"deleted_count", deletedCount},
        {"modified_count", modifiedCount},
        {"moved_count", movedCount},
        {"step_renumbered_count", stepRenumberedCount},
        {"unchanged_count", unchangedCount},
        {"has_changes", (addedCount + deletedCount + modifiedCount + movedCount) > 0},
        {"summary_by_class", byClassObj},
        {"added", addedArr},
        {"deleted", deletedArr},
        {"modified", modifiedArr},
        {"moved", movedArr}
    };
    if (!revisionDiffJson.isEmpty()) {
        resObj.insert(QStringLiteral("revision_diff"), revisionDiffJson);
    }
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

    return AiIfc3dScene::renderMultiViewPngs(ifcPath, outDir, views, width, height, opts);
}

QJsonObject AiBimEngine::detectIfcClashes(const QJsonObject &args)
{
    const QString singlePath = args.value(QStringLiteral("file_path")).toString().trimmed();
    const QString pathA = args.value(QStringLiteral("file_path_a")).toString(singlePath).trimmed();
    const QString pathB = args.value(QStringLiteral("file_path_b")).toString(singlePath).trimmed();
    if (pathA.isEmpty() || pathB.isEmpty()) {
        return makeError(QStringLiteral("Укажите file_path (для сводной IFC-модели) либо пару file_path_a и file_path_b."));
    }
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

    const QSet<QString> defaultArchStruct = readClassSet(QStringLiteral("classes_a"), {
        QStringLiteral("IFCWALL"), QStringLiteral("IFCWALLSTANDARDCASE"), QStringLiteral("IFCSLAB"),
        QStringLiteral("IFCBEAM"), QStringLiteral("IFCCOLUMN"), QStringLiteral("IFCFOOTING"),
        QStringLiteral("IFCSTAIR"), QStringLiteral("IFCROOF")
    });
    const QSet<QString> defaultMep = readClassSet(QStringLiteral("classes_b"), {
        QStringLiteral("IFCPIPESEGMENT"), QStringLiteral("IFCPIPEFITTING"), QStringLiteral("IFCDUCTSEGMENT"),
        QStringLiteral("IFCDUCTFITTING"), QStringLiteral("IFCFLOWSEGMENT"), QStringLiteral("IFCFLOWTERMINAL"),
        QStringLiteral("IFCFLOWCONTROLLER"), QStringLiteral("IFCFLOWFITTING"), QStringLiteral("IFCCABLECARRIERSEGMENT"),
        QStringLiteral("IFCCABLESEGMENT"), QStringLiteral("IFCDISTRIBUTIONELEMENT")
    });
    const bool filterA = args.value(QStringLiteral("classes_a")).isArray() || sameModel;
    const bool filterB = args.value(QStringLiteral("classes_b")).isArray() || sameModel;
    const QString discNameA = args.value(QStringLiteral("discipline_a")).toString(QStringLiteral("AR_KR"));
    const QString discNameB = args.value(QStringLiteral("discipline_b")).toString(QStringLiteral("MEP"));
    const QString coordSysA = args.value(QStringLiteral("coord_system_a")).toString(QStringLiteral("PROJECT_LOCAL_M"));
    const QString coordSysB = args.value(QStringLiteral("coord_system_b")).toString(QStringLiteral("PROJECT_LOCAL_M"));

    auto toSpatialElements = [&](const AiIfcGeometryProviderReport &geomRep,
                                 const QString &discName,
                                 const QString &coordSys,
                                 bool applyFilter,
                                 const QSet<QString> &allowedClasses) {
        QList<AiSpatialElement> out;
        for (const AiIfcElementGeometry &eg : geomRep.geometries) {
            if (eg.isOpeningVoid || !eg.worldBounds.valid) continue;
            const QString cls = eg.ifcClass.toUpper();
            if (cls == QLatin1String("IFCSPACE") || cls == QLatin1String("IFCOPENINGELEMENT")) continue;
            if (applyFilter && !allowedClasses.contains(cls)) continue;
            AiSpatialElement se;
            se.elementId = eg.address.globalId.isEmpty() ? QStringLiteral("#%1").arg(eg.address.stepId) : eg.address.globalId;
            se.discipline = discName;
            se.name = eg.name;
            se.coordinateSystemId = coordSys;
            se.worldBounds = eg.worldBounds;
            se.hasKnownZ = true;
            se.geometryAccuracy = eg.accuracy;
            for (const AiIfcGeometryOpeningCut &op : eg.openings) {
                if (op.worldBox.valid) se.voidOpenings.append(op.worldBox);
            }
            out.append(se);
        }
        return out;
    };

    const QList<AiSpatialElement> elemsA = toSpatialElements(geomA, discNameA, coordSysA, filterA, defaultArchStruct);
    const QList<AiSpatialElement> elemsB = toSpatialElements(sameModel ? geomA : geomB, discNameB, coordSysB, filterB, defaultMep);

    AiSpatialClashOptions opts;
    opts.contactToleranceMeters = qMax(0.0, args.value(QStringLiteral("contact_tolerance_m")).toDouble(1e-3));
    opts.clearanceMeters = qMax(0.0, args.value(QStringLiteral("clearance_m")).toDouble(0.0));
    opts.includeSeparatedZDiagnostics = args.value(QStringLiteral("include_separated_z")).toBool(false);

    const AiSpatialClashReport clashRep = AiSpatialClashEngine::checkDisciplines(elemsA, elemsB, opts);
    QJsonObject res = clashRep.toJson();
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
        const AiVec3d center{
            0.5 * (cf.clashRegion.min.x + cf.clashRegion.max.x),
            0.5 * (cf.clashRegion.min.y + cf.clashRegion.max.y),
            0.5 * (cf.clashRegion.min.z + cf.clashRegion.max.z)
        };
        t.cameraPositionMeters = AiVec3d{center.x + 2.0, center.y - 2.0, center.z + 1.5};
        t.cameraDirection = AiVec3d{-0.577, 0.577, -0.577};
        bcfTopics.append(t);
    }

    const QString bcfOutPath = args.value(QStringLiteral("output_bcf_path")).toString(
        args.value(QStringLiteral("output_path")).toString()).trimmed();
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

    auto parseSourceKind = [](const QString &s) {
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
        return AiSourceKind::IfcElement;
    };

    QJsonObject res;
    if (!recArr.isEmpty()) {
        QList<AiCrossSourceRecord> records;
        for (const QJsonValue &rv : recArr) {
            if (!rv.isObject()) continue;
            const QJsonObject o = rv.toObject();
            AiCrossSourceRecord rec;
            rec.sourceKind = parseSourceKind(o.value(QStringLiteral("source_kind")).toString());
            rec.sourceId = o.value(QStringLiteral("source_id")).toString();
            rec.revisionId = o.value(QStringLiteral("revision_id")).toString();
            rec.instanceKey = o.value(QStringLiteral("instance_key")).toString();
            rec.canonicalKey = o.value(QStringLiteral("canonical_key")).toString();
            rec.displayName = o.value(QStringLiteral("display_name")).toString();
            rec.quantity = o.value(QStringLiteral("quantity")).toDouble(1.0);
            rec.unit = o.value(QStringLiteral("unit")).toString();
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

        const AiCrossSourceReconcileReport rep = AiCrossSourceLinker::reconcile(records, cfg);
        if (!rep.ok) {
            return makeError(rep.errorMessage.isEmpty() ? QStringLiteral("Ошибка кросс-источниковой сверки.") : rep.errorMessage);
        }
        res.insert(QStringLiteral("reconciliation"), rep.toJson());
    }

    if (!rowsArr.isEmpty()) {
        QList<AiDisciplineRowInput> inputs;
        for (const QJsonValue &rv : rowsArr) {
            if (!rv.isObject()) continue;
            const QJsonObject o = rv.toObject();
            AiDisciplineRowInput ri;
            ri.rowKey = o.value(QStringLiteral("row_key")).toString();
            ri.ifcGlobalId = o.value(QStringLiteral("ifc_global_id")).toString();
            ri.dwgRegionHandle = o.value(QStringLiteral("dwg_region_handle")).toString();
            ri.xlsxCellRef = o.value(QStringLiteral("xlsx_cell_ref")).toString();
            ri.discipline = o.value(QStringLiteral("discipline")).toString();
            ri.measuredQuantity = o.value(QStringLiteral("measured_quantity")).toDouble(0.0);
            ri.specQuantity = o.value(QStringLiteral("spec_quantity")).toDouble(0.0);
            ri.tolerance = qMax(0.0, o.value(QStringLiteral("tolerance")).toDouble(1e-3));
            ri.calcProcedureId = o.value(QStringLiteral("calc_procedure_id")).toString();
            ri.calcInputs = o.value(QStringLiteral("calc_inputs")).toObject();
            ri.calcProfileId = o.value(QStringLiteral("calc_profile_id")).toString();
            ri.revisionId = o.value(QStringLiteral("revision_id")).toString();
            inputs.append(ri);
        }
        AiIncrementalDisciplineRegister reg;
        const AiDisciplineUpdateStats stats = reg.fullRebuild(inputs);
        res.insert(QStringLiteral("discipline_register"), reg.toJson());
        res.insert(QStringLiteral("discipline_stats"), stats.toJson());
    }

    return makeOk(res);
}
