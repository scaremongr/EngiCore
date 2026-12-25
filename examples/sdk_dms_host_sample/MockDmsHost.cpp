#include "MockDmsHost.h"

#include "AiDwgEngine.h"
#include "AiExcelProEngine.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>

namespace {

QJsonObject schemaPropString(const QString &desc)
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("string")},
        {QStringLiteral("description"), desc}
    };
}

QJsonObject schemaPropInt(const QString &desc)
{
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("integer")},
        {QStringLiteral("description"), desc}
    };
}

} // namespace

MockDmsHostBridge::MockDmsHostBridge(const QString &vaultDir)
    : mVaultDir(QDir::cleanPath(vaultDir))
    , mTempDir(QDir::cleanPath(vaultDir + QStringLiteral("/tmp")))
    , mDataDir(QDir::cleanPath(vaultDir + QStringLiteral("/appdata")))
    , mConnName(QStringLiteral("mock_dms_%1").arg(QUuid::createUuid().toString(QUuid::Id128)))
{
}

MockDmsHostBridge::~MockDmsHostBridge()
{
    if (mDb.isValid()) {
        if (mDb.isOpen()) {
            mDb.close();
        }
        mDb = QSqlDatabase();
        QSqlDatabase::removeDatabase(mConnName);
    }
}

bool MockDmsHostBridge::init(QString *errOut)
{
    if (!QDir().mkpath(mVaultDir) || !QDir().mkpath(mTempDir) || !QDir().mkpath(mDataDir)
        || !QDir().mkpath(mVaultDir + QStringLiteral("/support_101"))) {
        if (errOut) {
            *errOut = QStringLiteral("Failed to create mock DMS vault directories under %1").arg(mVaultDir);
        }
        return false;
    }

    if (!seedVaultArtifacts(errOut)) {
        return false;
    }
    if (!seedDatabase(errOut)) {
        return false;
    }
    mReady = true;
    return true;
}

bool MockDmsHostBridge::seedVaultArtifacts(QString *errOut)
{
    const QString xrefDwg = mVaultDir + QStringLiteral("/plot_102_axes.dwg");
    const QString mainDwg = mVaultDir + QStringLiteral("/plot_101_plan.dwg");
    const QString ctbFile = mVaultDir + QStringLiteral("/support_101/corp_monochrome.ctb");
    const QString specXlsx = mVaultDir + QStringLiteral("/plot_103_spec.xlsx");

    const QJsonObject xrefBuilt = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), xrefDwg},
        {QStringLiteral("scale"), QStringLiteral("1:100")},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("cad_script"), QStringLiteral(
            "cad.layer('AXES', 1, 0.18);"
            "cad.setLayer('AXES');"
            "cad.line(0, 0, 12000, 0);"
            "cad.line(0, 6000, 12000, 6000);"
            "cad.line(0, 0, 0, 6000);"
            "cad.line(12000, 0, 12000, 6000);")}
    });
    if (!xrefBuilt.value(QStringLiteral("ok")).toBool()) {
        if (errOut) {
            *errOut = QStringLiteral("Failed to synthesize XRef DWG 102: %1")
                          .arg(xrefBuilt.value(QStringLiteral("error")).toString());
        }
        return false;
    }

    const QJsonObject mainBuilt = AiDwgEngine::buildDwgDrawing(QJsonObject{
        {QStringLiteral("output_path"), mainDwg},
        {QStringLiteral("scale"), QStringLiteral("1:100")},
        {QStringLiteral("also_render_preview"), false},
        {QStringLiteral("cad_script"), QStringLiteral(
            "cad.layer('AR_WALLS', 7, 0.50);"
            "cad.setLayer('AR_WALLS');"
            "cad.rect(0, 0, 12000, 6000);"
            "cad.text(1000, 2800, 'План 1-го этажа', 350);")}
    });
    if (!mainBuilt.value(QStringLiteral("ok")).toBool()) {
        if (errOut) {
            *errOut = QStringLiteral("Failed to synthesize main DWG 101: %1")
                          .arg(mainBuilt.value(QStringLiteral("error")).toString());
        }
        return false;
    }

    QFile ctb(ctbFile);
    if (!ctb.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) {
            *errOut = QStringLiteral("Failed to write companion CTB: %1").arg(ctb.errorString());
        }
        return false;
    }
    ctb.write("PIAFILEVERSION_2.0,CTBVER1,compress\r\n");
    ctb.close();

    const QJsonObject xlsxBuilt = AiExcelProEngine::buildExcelPro(QJsonObject{
        {QStringLiteral("sheet_name"), QStringLiteral("Спецификация")},
        {QStringLiteral("headers"), QJsonArray{
             QStringLiteral("Поз."),
             QStringLiteral("Наименование"),
             QStringLiteral("Кол-во"),
             QStringLiteral("Ед. изм.")
         }},
        {QStringLiteral("rows"), QJsonArray{
             QJsonArray{1, QStringLiteral("Клапан балансировочный DN32"), 6, QStringLiteral("шт.")},
             QJsonArray{2, QStringLiteral("Насос циркуляционный"), 2, QStringLiteral("шт.")}
         }},
        {QStringLiteral("output_path"), specXlsx}
    });
    if (!xlsxBuilt.value(QStringLiteral("ok")).toBool()) {
        if (errOut) {
            *errOut = QStringLiteral("Failed to synthesize XLSX 103: %1")
                          .arg(xlsxBuilt.value(QStringLiteral("error")).toString());
        }
        return false;
    }

    return true;
}

bool MockDmsHostBridge::seedDatabase(QString *errOut)
{
    mDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), mConnName);
    mDb.setDatabaseName(QStringLiteral(":memory:"));
    if (!mDb.open()) {
        if (errOut) *errOut = mDb.lastError().text();
        return false;
    }

    QSqlQuery q(mDb);
    const QStringList ddl = {
        QStringLiteral("CREATE TABLE projects (id INTEGER PRIMARY KEY, short_name TEXT, name TEXT, short_num TEXT, stage TEXT, gip TEXT, contract TEXT, customer TEXT, address TEXT)"),
        QStringLiteral("CREATE TABLE documents (plot_id INTEGER PRIMARY KEY, project_id INTEGER, code TEXT, sheet TEXT, stage TEXT, section TEXT, name TEXT, ext TEXT, version_int TEXT, is_cad INTEGER, is_xref INTEGER, file_path TEXT, tree_path TEXT, notes TEXT)"),
        QStringLiteral("CREATE TABLE xrefs (parent_plot_id INTEGER, xref_plot_id INTEGER, xref_name TEXT)"),
        QStringLiteral("CREATE TABLE staged_attrs (plot_id INTEGER, attr_name TEXT, old_value TEXT, new_value TEXT, PRIMARY KEY (plot_id, attr_name))"),
        QStringLiteral("CREATE TABLE review_notes (id INTEGER PRIMARY KEY AUTOINCREMENT, plot_id INTEGER, severity TEXT, note_text TEXT)")
    };
    for (const QString &stmt : ddl) {
        if (!q.exec(stmt)) {
            if (errOut) *errOut = q.lastError().text();
            return false;
        }
    }

    q.prepare(QStringLiteral(
        "INSERT INTO projects (id, short_name, name, short_num, stage, gip, contract, customer, address) "
        "VALUES (7001, 'СЕВЕР-7', 'Корпус административный (пилот СЭД)', '2026-07', 'П', "
        "'Иванов Пётр Сергеевич', 'ДОГ-2026/114', 'ООО «Северстройпроект»', "
        "'г. Тюмень, ул. Республики, д. 45')"));
    if (!q.exec()) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }

    const QString mainDwg = mVaultDir + QStringLiteral("/plot_101_plan.dwg");
    const QString xrefDwg = mVaultDir + QStringLiteral("/plot_102_axes.dwg");
    const QString specXlsx = mVaultDir + QStringLiteral("/plot_103_spec.xlsx");

    q.prepare(QStringLiteral(
        "INSERT INTO documents VALUES (?, 7001, ?, ?, 'П', ?, ?, ?, ?, ?, ?, ?, ?, ?)"));
    auto insertDoc = [&](int id, const QString &code, const QString &sheet, const QString &sec,
                         const QString &name, const QString &ext, const QString &ver,
                         int isCad, int isXref, const QString &fp, const QString &tree, const QString &notes) {
        q.bindValue(0, id);
        q.bindValue(1, code);
        q.bindValue(2, sheet);
        q.bindValue(3, sec);
        q.bindValue(4, name);
        q.bindValue(5, ext);
        q.bindValue(6, ver);
        q.bindValue(7, isCad);
        q.bindValue(8, isXref);
        q.bindValue(9, fp);
        q.bindValue(10, tree);
        q.bindValue(11, notes);
        return q.exec();
    };

    if (!insertDoc(101, QStringLiteral("2026-07-АР"), QStringLiteral("1"), QStringLiteral("АР"),
                   QStringLiteral("План 1-го этажа"), QStringLiteral("dwg"), QStringLiteral("2"),
                   1, 0, mainDwg, QStringLiteral("Проекты/СЕВЕР-7/АР/Чертежи"), QStringLiteral("Основной план"))
        || !insertDoc(102, QStringLiteral("2026-07-АР-XREF"), QStringLiteral("X1"), QStringLiteral("АР"),
                      QStringLiteral("Оси и координационная сетка"), QStringLiteral("dwg"), QStringLiteral("1"),
                      1, 1, xrefDwg, QStringLiteral("Проекты/СЕВЕР-7/АР/Подосновы"), QStringLiteral("XRef подоснова"))
        || !insertDoc(103, QStringLiteral("2026-07-ОВ-С"), QStringLiteral("1"), QStringLiteral("ОВ"),
                      QStringLiteral("Спецификация оборудования"), QStringLiteral("xlsx"), QStringLiteral("1"),
                      0, 0, specXlsx, QStringLiteral("Проекты/СЕВЕР-7/ОВ/Спецификации"), QStringLiteral("Сводная таблица"))) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }

    if (!q.exec(QStringLiteral("INSERT INTO xrefs VALUES (101, 102, 'plot_102_axes.dwg')"))) {
        if (errOut) *errOut = q.lastError().text();
        return false;
    }
    return true;
}

AiHostAppIdentity MockDmsHostBridge::appIdentity() const
{
    AiHostAppIdentity id;
    id.settingsOrg = QStringLiteral("MockCorpDMS");
    id.settingsApp = QStringLiteral("SdkDmsHostSample");
    id.displayName = QStringLiteral("Корпоративная СЭД (AiCore SDK Sample)");
    id.productName = QStringLiteral("SdkDmsHostSample");
    id.tempSubdir = QStringLiteral("mock_dms_sdk");
    id.appDataSubdir = QStringLiteral("MockCorpDMS_AI");
    return id;
}

bool MockDmsHostBridge::isHostReady() const { return mReady; }
QString MockDmsHostBridge::tempDataDir() const { return mTempDir; }
QString MockDmsHostBridge::baseDataDir() const { return mDataDir; }
QString MockDmsHostBridge::currentUserDisplayName() const { return QStringLiteral("Иванов П.С."); }

bool MockDmsHostBridge::getProjectInfo(int projectId, AiHostProjectInfo &out) const
{
    QSqlQuery q(mDb);
    q.prepare(QStringLiteral("SELECT id, short_name, name, short_num, stage, gip, contract FROM projects WHERE id = ?"));
    q.addBindValue(projectId);
    if (!q.exec() || !q.next()) {
        return false;
    }
    out.id = q.value(0).toInt();
    out.shortName = q.value(1).toString();
    out.name = q.value(2).toString();
    out.shortNum = q.value(3).toString();
    out.stage = q.value(4).toString();
    out.gip = q.value(5).toString();
    out.contract = q.value(6).toString();
    out.docCount = 3;
    return true;
}

bool MockDmsHostBridge::getDocumentInfo(int docId, AiHostDocumentInfo &out) const
{
    QSqlQuery q(mDb);
    q.prepare(QStringLiteral(
        "SELECT plot_id, project_id, code, sheet, stage, section, name, ext, version_int, is_cad, is_xref, tree_path, notes "
        "FROM documents WHERE plot_id = ?"));
    q.addBindValue(docId);
    if (!q.exec() || !q.next()) {
        return false;
    }
    out = AiHostDocumentInfo{};
    out.id = q.value(0).toInt();
    out.projectId = q.value(1).toInt();
    out.code = q.value(2).toString();
    out.sheet = q.value(3).toString();
    out.stage = q.value(4).toString();
    out.section = q.value(5).toString();
    out.name = q.value(6).toString();
    out.extension = q.value(7).toString();
    out.versionInt = q.value(8).toString();
    out.isCadDrawing = q.value(9).toInt() != 0;
    out.isXrefGroup = q.value(10).toInt() != 0;
    out.treePath = q.value(11).toString();
    out.notes = q.value(12).toString();
    out.displayTitle = QStringLiteral("%1 — %2").arg(out.code, out.name);
    out.canLoad = true;
    return true;
}

QList<AiHostProjectInfo> MockDmsHostBridge::listProjectsSummary() const
{
    AiHostProjectInfo p;
    if (getProjectInfo(7001, p)) {
        return {p};
    }
    return {};
}

QList<AiHostDocumentInfo> MockDmsHostBridge::listProjectDrawings(int projectId,
                                                                 const QString &sectionFilter,
                                                                 int maxCount) const
{
    QList<AiHostDocumentInfo> out;
    QSqlQuery q(mDb);
    q.prepare(QStringLiteral("SELECT plot_id, section FROM documents WHERE project_id = ? AND is_cad = 1 ORDER BY plot_id"));
    q.addBindValue(projectId);
    if (!q.exec()) return out;
    while (q.next() && out.size() < maxCount) {
        if (!sectionFilter.isEmpty() && q.value(1).toString().compare(sectionFilter, Qt::CaseInsensitive) != 0) {
            continue;
        }
        AiHostDocumentInfo info;
        if (getDocumentInfo(q.value(0).toInt(), info)) {
            out.append(info);
        }
    }
    return out;
}

bool MockDmsHostBridge::downloadDocumentFile(int docId, const QString &destPath, QString *errOut) const
{
    QSqlQuery q(mDb);
    q.prepare(QStringLiteral("SELECT file_path FROM documents WHERE plot_id = ?"));
    q.addBindValue(docId);
    if (!q.exec() || !q.next()) {
        if (errOut) *errOut = QStringLiteral("DMS document #%1 not found").arg(docId);
        return false;
    }
    const QString src = q.value(0).toString();
    QDir().mkpath(QFileInfo(destPath).absolutePath());
    QFile::remove(destPath);
    if (!QFile::copy(src, destPath)) {
        if (errOut) *errOut = QStringLiteral("Failed copying %1 -> %2").arg(src, destPath);
        return false;
    }
    return true;
}

bool MockDmsHostBridge::prepareCachedDrawing(int docId,
                                             QString &outPath,
                                             quint64 *outDwgId,
                                             bool *outNeedsCleanup,
                                             QString *errOut) const
{
    QSqlQuery q(mDb);
    q.prepare(QStringLiteral("SELECT file_path, is_cad FROM documents WHERE plot_id = ?"));
    q.addBindValue(docId);
    if (!q.exec() || !q.next()) {
        if (errOut) *errOut = QStringLiteral("DMS drawing #%1 not found").arg(docId);
        return false;
    }
    const QString fp = q.value(0).toString();
    if (!QFileInfo::exists(fp)) {
        if (errOut) *errOut = QStringLiteral("Cached DMS file missing: %1").arg(fp);
        return false;
    }
    outPath = fp;
    if (outDwgId) *outDwgId = static_cast<quint64>(docId);
    if (outNeedsCleanup) *outNeedsCleanup = false; // HostManagedCache
    return true;
}

void MockDmsHostBridge::resolveDrawingXrefs(int hostDocId,
                                            QJsonObject &xrefMapOut,
                                            QJsonArray &xrefMetaOut,
                                            QStringList *tempFilesToCleanupOut,
                                            quint64 knownHostDwgId) const
{
    Q_UNUSED(tempFilesToCleanupOut);
    Q_UNUSED(knownHostDwgId);
    QSqlQuery q(mDb);
    q.prepare(QStringLiteral(
        "SELECT x.xref_name, x.xref_plot_id, d.file_path "
        "FROM xrefs x JOIN documents d ON d.plot_id = x.xref_plot_id "
        "WHERE x.parent_plot_id = ?"));
    q.addBindValue(hostDocId);
    if (!q.exec()) return;
    while (q.next()) {
        const QString xname = q.value(0).toString();
        const int xid = q.value(1).toInt();
        const QString xfp = q.value(2).toString();
        xrefMapOut.insert(xname, xfp);
        xrefMetaOut.append(QJsonObject{
            {QStringLiteral("plot_id"), xid},
            {QStringLiteral("xref_name"), xname},
            {QStringLiteral("path"), xfp}
        });
    }
}

void MockDmsHostBridge::resolveDrawingCompanionFiles(int hostDocId,
                                                     QString &supportDirOut,
                                                     QJsonArray &filesMetaOut,
                                                     QStringList *tempDirsToCleanupOut,
                                                     quint64 knownHostDwgId) const
{
    Q_UNUSED(tempDirsToCleanupOut);
    Q_UNUSED(knownHostDwgId);
    if (hostDocId == 101) {
        supportDirOut = mVaultDir + QStringLiteral("/support_101");
        filesMetaOut.append(QJsonObject{
            {QStringLiteral("file_name"), QStringLiteral("corp_monochrome.ctb")},
            {QStringLiteral("kind"), QStringLiteral("plot_style")}
        });
    } else {
        supportDirOut.clear();
    }
}

AiDlpEntityCatalog MockDmsHostBridge::buildDlpEntityCatalog(const QList<int> &involvedProjectIds,
                                                            const AiPrivacyConfig &cfg) const
{
    Q_UNUSED(involvedProjectIds);
    Q_UNUSED(cfg);
    AiDlpEntityCatalog cat;
    QSqlQuery q(mDb);
    if (q.exec(QStringLiteral("SELECT customer, address, gip, contract FROM projects"))) {
        while (q.next()) {
            cat.organizations.append(q.value(0).toString());
            cat.addresses.append(q.value(1).toString());
            cat.people.append(q.value(2).toString());
            cat.contracts.append(q.value(3).toString());
        }
    }
    return cat;
}

QList<int> MockDmsHostBridge::resolveProjectIdsFromDocuments(const QList<int> &docIds) const
{
    QList<int> ids;
    QSqlQuery q(mDb);
    for (int id : docIds) {
        q.prepare(QStringLiteral("SELECT project_id FROM documents WHERE plot_id = ?"));
        q.addBindValue(id);
        if (q.exec() && q.next()) {
            const int pid = q.value(0).toInt();
            if (!ids.contains(pid)) ids.append(pid);
        }
    }
    return ids;
}

QJsonObject MockDmsHostBridge::loadEnterpriseAdminPolicy() const
{
    return QJsonObject{
        {QStringLiteral("dlpMaskingScope"), static_cast<int>(AiPrivacyScope::ForeignOnly)},
        {QStringLiteral("allowAutonomousMode"), false},
        {QStringLiteral("auditLogEnabled"), true}
    };
}

bool MockDmsHostBridge::buildHostPlanDiffRows(const QString &toolName,
                                              const QJsonObject &args,
                                              QList<AiHostDiffRow> &rowsOut) const
{
    if (toolName != QLatin1String("dms_stage_card_attribute")) {
        return false;
    }
    const int plotId = args.value(QStringLiteral("plot_id")).toInt();
    const QString attr = args.value(QStringLiteral("attribute")).toString();
    const QString newVal = args.value(QStringLiteral("value")).toString();
    QString oldVal = QStringLiteral("<empty>");

    QSqlQuery q(mDb);
    if (attr == QLatin1String("notes")) {
        q.prepare(QStringLiteral("SELECT notes FROM documents WHERE plot_id = ?"));
        q.addBindValue(plotId);
        if (q.exec() && q.next()) {
            oldVal = q.value(0).toString();
        }
    } else if (attr == QLatin1String("version_int")) {
        q.prepare(QStringLiteral("SELECT version_int FROM documents WHERE plot_id = ?"));
        q.addBindValue(plotId);
        if (q.exec() && q.next()) {
            oldVal = q.value(0).toString();
        }
    }

    rowsOut.append(AiHostDiffRow{
        QStringLiteral("DMS #%1.%2").arg(plotId).arg(attr),
        oldVal,
        newVal,
        AiHostDiffRow::Kind::Changed
    });
    return true;
}

QString MockDmsHostBridge::formatHostDocumentShortLabel(int docId) const
{
    AiHostDocumentInfo info;
    if (getDocumentInfo(docId, info)) {
        return QStringLiteral("%1 (л. %2)").arg(info.code, info.sheet);
    }
    return IAiHostBridge::formatHostDocumentShortLabel(docId);
}

// ── MockDmsToolProvider ────────────────────────────────────────────────────

MockDmsToolProvider::MockDmsToolProvider(MockDmsHostBridge *host)
    : mHost(host)
{
}

QString MockDmsToolProvider::providerId() const
{
    return QStringLiteral("mock_dms_provider");
}

QJsonArray MockDmsToolProvider::toolDefinitions() const
{
    return QJsonArray{
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("dms_find_documents")},
            {QStringLiteral("description"), QStringLiteral("Search documents inside the corporate DMS archive.")},
            {QStringLiteral("readOnly"), true},
            {QStringLiteral("category"), QStringLiteral("dms_archive")},
            {QStringLiteral("inputSchema"), QJsonObject{
                 {QStringLiteral("type"), QStringLiteral("object")},
                 {QStringLiteral("properties"), QJsonObject{
                      {QStringLiteral("project_id"), schemaPropInt(QStringLiteral("DMS project ID"))},
                      {QStringLiteral("section"), schemaPropString(QStringLiteral("Optional discipline section filter"))}
                  }}
             }}
        },
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("dms_get_card_details")},
            {QStringLiteral("description"), QStringLiteral("Fetch document card metadata, XRefs, companions, and staged attributes.")},
            {QStringLiteral("readOnly"), true},
            {QStringLiteral("category"), QStringLiteral("dms_archive")},
            {QStringLiteral("inputSchema"), QJsonObject{
                 {QStringLiteral("type"), QStringLiteral("object")},
                 {QStringLiteral("properties"), QJsonObject{
                      {QStringLiteral("plot_id"), schemaPropInt(QStringLiteral("DMS document plot_id"))}
                  }},
                 {QStringLiteral("required"), QJsonArray{QStringLiteral("plot_id")}}
             }}
        },
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("dms_stage_card_attribute")},
            {QStringLiteral("description"), QStringLiteral("Stage a document card attribute update for Plan Review approval.")},
            {QStringLiteral("readOnly"), false},
            {QStringLiteral("category"), QStringLiteral("dms_archive")},
            {QStringLiteral("inputSchema"), QJsonObject{
                 {QStringLiteral("type"), QStringLiteral("object")},
                 {QStringLiteral("properties"), QJsonObject{
                      {QStringLiteral("plot_id"), schemaPropInt(QStringLiteral("DMS document plot_id"))},
                      {QStringLiteral("attribute"), schemaPropString(QStringLiteral("Attribute name (notes, version_int)"))},
                      {QStringLiteral("value"), schemaPropString(QStringLiteral("New staged attribute value"))}
                  }},
                 {QStringLiteral("required"), QJsonArray{QStringLiteral("plot_id"), QStringLiteral("attribute"), QStringLiteral("value")}}
             }}
        },
        QJsonObject{
            {QStringLiteral("name"), QStringLiteral("dms_register_review_note")},
            {QStringLiteral("description"), QStringLiteral("Register an engineering review note linked to a DMS document card.")},
            {QStringLiteral("readOnly"), false},
            {QStringLiteral("category"), QStringLiteral("dms_archive")},
            {QStringLiteral("inputSchema"), QJsonObject{
                 {QStringLiteral("type"), QStringLiteral("object")},
                 {QStringLiteral("properties"), QJsonObject{
                      {QStringLiteral("plot_id"), schemaPropInt(QStringLiteral("DMS document plot_id"))},
                      {QStringLiteral("severity"), schemaPropString(QStringLiteral("Severity level (info, warning, critical)"))},
                      {QStringLiteral("note_text"), schemaPropString(QStringLiteral("Review note body"))}
                  }},
                 {QStringLiteral("required"), QJsonArray{QStringLiteral("plot_id"), QStringLiteral("note_text")}}
             }}
        }
    };
}

QHash<QString, QSet<QString>> MockDmsToolProvider::toolGroups() const
{
    return {
        {QStringLiteral("dms_archive"), QSet<QString>{
             QStringLiteral("dms_find_documents"),
             QStringLiteral("dms_get_card_details"),
             QStringLiteral("dms_stage_card_attribute"),
             QStringLiteral("dms_register_review_note")
         }}
    };
}

QStringList MockDmsToolProvider::extraToolGroupOrder() const
{
    return {QStringLiteral("dms_archive")};
}

QHash<QString, QString> MockDmsToolProvider::toolGroupDescriptions() const
{
    return {{QStringLiteral("dms_archive"), QStringLiteral("Corporate DMS cards, XRefs, staged attributes, and review notes")}};
}

QSet<QString> MockDmsToolProvider::detectToolGroups(const QString &userMessageLower,
                                                    const QStringList &attachedExtensions) const
{
    Q_UNUSED(attachedExtensions);
    if (userMessageLower.contains(QStringLiteral("сэд"))
        || userMessageLower.contains(QLatin1String("plot_id"))
        || userMessageLower.contains(QStringLiteral("карточк"))) {
        return {QStringLiteral("dms_archive")};
    }
    return {};
}

bool MockDmsToolProvider::handlesTool(const QString &toolName) const
{
    return toolName == QLatin1String("dms_find_documents")
        || toolName == QLatin1String("dms_get_card_details")
        || toolName == QLatin1String("dms_stage_card_attribute")
        || toolName == QLatin1String("dms_register_review_note");
}

QJsonObject MockDmsToolProvider::executeTool(const QString &toolName, const QJsonObject &arguments)
{
    if (!mHost || !mHost->database().isOpen()) {
        return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Mock DMS database not initialized")}};
    }
    QSqlQuery q(mHost->database());

    if (toolName == QLatin1String("dms_find_documents")) {
        const int pid = arguments.value(QStringLiteral("project_id")).toInt(7001);
        const QString sec = arguments.value(QStringLiteral("section")).toString().trimmed();
        q.prepare(QStringLiteral("SELECT plot_id, code, section, name, ext, version_int FROM documents WHERE project_id = ? ORDER BY plot_id"));
        q.addBindValue(pid);
        if (!q.exec()) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), q.lastError().text()}};
        }
        QJsonArray docs;
        while (q.next()) {
            if (!sec.isEmpty() && q.value(2).toString().compare(sec, Qt::CaseInsensitive) != 0) {
                continue;
            }
            docs.append(QJsonObject{
                {QStringLiteral("plot_id"), q.value(0).toInt()},
                {QStringLiteral("code"), q.value(1).toString()},
                {QStringLiteral("section"), q.value(2).toString()},
                {QStringLiteral("name"), q.value(3).toString()},
                {QStringLiteral("ext"), q.value(4).toString()},
                {QStringLiteral("version_int"), q.value(5).toString()}
            });
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{{QStringLiteral("documents"), docs}, {QStringLiteral("count"), docs.size()}}}
        };
    }

    if (toolName == QLatin1String("dms_get_card_details")) {
        const int plotId = arguments.value(QStringLiteral("plot_id")).toInt();
        AiHostDocumentInfo info;
        if (!mHost->getDocumentInfo(plotId, info)) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Card not found")}};
        }
        QJsonObject xrefMap;
        QJsonArray xrefMeta;
        mHost->resolveDrawingXrefs(plotId, xrefMap, xrefMeta);
        QString supportDir;
        QJsonArray companions;
        mHost->resolveDrawingCompanionFiles(plotId, supportDir, companions);

        QJsonArray staged;
        q.prepare(QStringLiteral("SELECT attr_name, old_value, new_value FROM staged_attrs WHERE plot_id = ?"));
        q.addBindValue(plotId);
        if (q.exec()) {
            while (q.next()) {
                staged.append(QJsonObject{
                    {QStringLiteral("attribute"), q.value(0).toString()},
                    {QStringLiteral("old_value"), q.value(1).toString()},
                    {QStringLiteral("new_value"), q.value(2).toString()}
                });
            }
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                 {QStringLiteral("plot_id"), info.id},
                 {QStringLiteral("code"), info.code},
                 {QStringLiteral("name"), info.name},
                 {QStringLiteral("tree_path"), info.treePath},
                 {QStringLiteral("xrefs"), xrefMeta},
                 {QStringLiteral("companion_files"), companions},
                 {QStringLiteral("staged_attributes"), staged}
             }}
        };
    }

    if (toolName == QLatin1String("dms_stage_card_attribute")) {
        const int plotId = arguments.value(QStringLiteral("plot_id")).toInt();
        const QString attr = arguments.value(QStringLiteral("attribute")).toString().trimmed();
        const QString newVal = arguments.value(QStringLiteral("value")).toString();
        QString oldVal;
        if (attr == QLatin1String("notes")) {
            q.prepare(QStringLiteral("SELECT notes FROM documents WHERE plot_id = ?"));
            q.addBindValue(plotId);
            if (q.exec() && q.next()) oldVal = q.value(0).toString();
        }
        q.prepare(QStringLiteral("INSERT OR REPLACE INTO staged_attrs (plot_id, attr_name, old_value, new_value) VALUES (?, ?, ?, ?)"));
        q.addBindValue(plotId);
        q.addBindValue(attr);
        q.addBindValue(oldVal);
        q.addBindValue(newVal);
        if (!q.exec()) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), q.lastError().text()}};
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                 {QStringLiteral("plot_id"), plotId},
                 {QStringLiteral("attribute"), attr},
                 {QStringLiteral("staged"), true},
                 {QStringLiteral("new_value"), newVal}
             }}
        };
    }

    if (toolName == QLatin1String("dms_register_review_note")) {
        const int plotId = arguments.value(QStringLiteral("plot_id")).toInt();
        const QString severity = arguments.value(QStringLiteral("severity")).toString(QStringLiteral("info"));
        const QString noteText = arguments.value(QStringLiteral("note_text")).toString();
        q.prepare(QStringLiteral("INSERT INTO review_notes (plot_id, severity, note_text) VALUES (?, ?, ?)"));
        q.addBindValue(plotId);
        q.addBindValue(severity);
        q.addBindValue(noteText);
        if (!q.exec()) {
            return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), q.lastError().text()}};
        }
        return QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("result"), QJsonObject{
                 {QStringLiteral("note_id"), q.lastInsertId().toLongLong()},
                 {QStringLiteral("plot_id"), plotId},
                 {QStringLiteral("severity"), severity}
             }}
        };
    }

    return QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("Unknown DMS tool: %1").arg(toolName)}};
}
