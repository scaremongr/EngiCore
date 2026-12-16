#include "AiPlanReviewDialog.h"
#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiExcelProEngine.h"
#include "AiImageViewerDialog.h"
#include "AiMarkdownViewer.h"

#include "../VProject/common.h"
#include "../ProjectLib/ProjectData.h"
#include "../ProjectLib/ProjectTypeData.h"
#include "../PlotLib/PlotData.h"
#include "../TreeLib/TreeData.h"
#include "../UsersLib/UserData.h"
#include "../UsersLib/CustomerData.h"
#include "../GenWordDocLib/GenWordDoc.h"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLibrary>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPdfDocument>
#include <QPen>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QSpinBox>
#include <QSplitter>
#include <QSqlQuery>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyleOptionComboBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <cmath>
#include <functional>

namespace {

QString prettyVal(const QJsonValue &v)
{
    if (v.isNull() || v.isUndefined()) return QString();
    if (v.isBool()) return v.toBool() ? QStringLiteral("Да") : QStringLiteral("Нет");
    if (v.isString()) return v.toString();
    if (v.isDouble()) {
        const double d = v.toDouble();
        if (d == static_cast<qint64>(d)) return QString::number(static_cast<qint64>(d));
        return QString::number(d);
    }
    if (v.isArray()) {
        QStringList parts;
        for (const QJsonValue &el : v.toArray()) {
            parts.append(prettyVal(el));
        }
        return parts.join(QStringLiteral(", "));
    }
    return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
}

QString techSpecStatusText(int s)
{
    static const QStringList kSt = {
        QStringLiteral("Не направлено"),
        QStringLiteral("Направлено"),
        QStringLiteral("Замечания"),
        QStringLiteral("Получено"),
        QStringLiteral("Получено с примечаниями"),
        QStringLiteral("Направлено повторно")
    };
    return (s >= 0 && s < kSt.size()) ? kSt.at(s) : QString::number(s);
}

QString customerNameById(int id)
{
    if (id <= 0 || !gCustomers) return QString();
    if (CustomerData *c = gCustomers->GetCustomerById(id)) {
        return c->ShortNameConst().isEmpty() ? c->NameConst() : c->ShortNameConst();
    }
    return QStringLiteral("#%1").arg(id);
}

QString userNameByLogin(const QString &login)
{
    if (login.trimmed().isEmpty()) return QString();
    if (gUsers) {
        const QString n = gUsers->GetName(login);
        if (!n.isEmpty()) return n;
    }
    return login;
}

} // namespace

QList<AiDiffRow> AiPlanReviewDialog::buildDiffRows(const AiStagedAction &action)
{
    QList<AiDiffRow> rows;
    const QString tool = action.toolName;
    const QJsonObject &a = action.arguments;

    auto addRow = [&](const QString &field, const QString &oldV, const QString &newV, AiDiffRow::Kind k) {
        rows.append(AiDiffRow{field, oldV, newV, k});
    };

    // 1. Project Card (v_proj_prop)
    if (tool == "update_project_card") {
        const int pid = a.value("project_id").toInt(0);
        QHash<int, QPair<QString, QString>> byId;
        QHash<QString, QString> byName;
        QHash<QString, QString> byLabel;
        if (pid > 0 && dbCon.isOpen()) {
            QSqlQuery q(dbCon);
            if (q.prepare("SELECT id, prop_name, prop_value, doc_label FROM v_proj_prop WHERE id_project = :pid")) {
                q.bindValue(":pid", pid);
                if (q.exec()) {
                    while (q.next()) {
                        const int id = q.value(0).toInt();
                        const QString pn = q.value(1).toString();
                        const QString pv = q.value(2).toString();
                        const QString dl = q.value(3).toString();
                        byId.insert(id, qMakePair(pn, pv));
                        byName.insert(pn.toLower(), pv);
                        if (!dl.isEmpty()) byLabel.insert(dl.toLower(), pv);
                    }
                }
            }
        }
        if (byName.isEmpty() && a.value("create_from_template_if_missing").toBool(true)) {
            addRow(QStringLiteral("Карточка проекта"), QStringLiteral("(не создана)"),
                   QStringLiteral("Будет создана из шаблона организации"), AiDiffRow::Kind::Added);
        }
        for (const QJsonValue &fv : a.value("fields").toArray()) {
            const QJsonObject fo = fv.toObject();
            const int id = fo.value("id").toInt(0);
            QString name = fo.value("prop_name").toString().trimmed();
            const QString lbl = fo.value("doc_label").toString().trimmed();
            const QString newVal = prettyVal(fo.value("prop_value"));
            QString oldVal;
            if (id > 0 && byId.contains(id)) {
                if (name.isEmpty()) name = byId.value(id).first;
                oldVal = byId.value(id).second;
            } else if (!lbl.isEmpty() && byLabel.contains(lbl.toLower())) {
                oldVal = byLabel.value(lbl.toLower());
            } else if (!name.isEmpty() && byName.contains(name.toLower())) {
                oldVal = byName.value(name.toLower());
            }
            addRow(name.isEmpty() ? lbl : name,
                   oldVal.isEmpty() ? QStringLiteral("—") : oldVal,
                   newVal.isEmpty() ? QStringLiteral("(очистить)") : newVal,
                   oldVal.isEmpty() ? AiDiffRow::Kind::Added : AiDiffRow::Kind::Changed);
        }
        return rows;
    }

    // 2. Plot metadata (single & batch)
    if (tool == "update_plot_metadata" || tool == "batch_update_plots_metadata") {
        QJsonArray items;
        if (tool == "update_plot_metadata") {
            items.append(a);
        } else {
            items = a.value("updates").toArray();
        }
        const QList<QPair<QString, QString>> fieldMap = {
            {"code", QStringLiteral("Шифр")},
            {"sheet", QStringLiteral("Лист")},
            {"stage", QStringLiteral("Стадия")},
            {"section", QStringLiteral("Раздел / комплект")},
            {"name_top", QStringLiteral("Название (верх)")},
            {"name", QStringLiteral("Название (низ)")},
            {"notes", QStringLiteral("Примечание")}
        };
        for (const QJsonValue &iv : items) {
            const QJsonObject u = iv.toObject();
            const int plotId = u.value("plot_id").toInt(0);
            auto pl = (plotId > 0 && gProjects) ? gProjects->FindByIdPlot(plotId) : nullptr;
            const QString prefix = items.size() > 1 ? QStringLiteral("Док. #%1 · ").arg(plotId) : QString();
            const int newTypeId = u.value("type_id").toInt(u.value("id_type").toInt(0));
            const QString leafHint = !u.value("tree_leaf_name").toString().trimmed().isEmpty()
                ? u.value("tree_leaf_name").toString().trimmed()
                : u.value("tree_path").toString().trimmed();
            if (newTypeId > 0 || !leafHint.isEmpty()) {
                const QString oldBranch = pl ? AiCadOfficeEngine::resolveTreeLeafPath(pl->IdType()) : QString();
                const QString oldDisp = oldBranch.isEmpty()
                    ? (pl ? QStringLiteral("#%1").arg(pl->IdType()) : QStringLiteral("—"))
                    : QStringLiteral("%1 (#%2)").arg(oldBranch).arg(pl->IdType());
                if (newTypeId > 0) {
                    QString newTp, err;
                    const bool valid = pl
                        ? AiCadOfficeEngine::validateTreeLeafForProject(pl->IdProject(), newTypeId, &newTp, &err)
                        : true;
                    if (valid) {
                        const QString tp = newTp.isEmpty() ? AiCadOfficeEngine::resolveTreeLeafPath(newTypeId) : newTp;
                        addRow(prefix + QStringLiteral("Ветка дерева проекта"),
                               oldDisp,
                               tp.isEmpty() ? QStringLiteral("#%1").arg(newTypeId) : QStringLiteral("%1 (#%2)").arg(tp).arg(newTypeId),
                               AiDiffRow::Kind::Changed);
                    } else {
                        addRow(prefix + QStringLiteral("⚠ Ветка дерева проекта"),
                               oldDisp,
                               err.isEmpty() ? QStringLiteral("Некорректная ветка #%1").arg(newTypeId) : err,
                               AiDiffRow::Kind::Removed);
                    }
                } else {
                    addRow(prefix + QStringLiteral("Ветка дерева проекта"), oldDisp, leafHint, AiDiffRow::Kind::Changed);
                }
            }
            for (const auto &fm : fieldMap) {
                if (!u.contains(fm.first)) continue;
                QString oldV;
                if (pl) {
                    if (fm.first == "code") oldV = pl->CodeConst();
                    else if (fm.first == "sheet") oldV = pl->SheetConst();
                    else if (fm.first == "stage") oldV = pl->StageConst();
                    else if (fm.first == "section") oldV = pl->SectionConst();
                    else if (fm.first == "name_top") oldV = pl->NameTopConst();
                    else if (fm.first == "name") oldV = pl->NameConst();
                    else if (fm.first == "notes") oldV = pl->NotesConst();
                }
                const QString newV = u.value(fm.first).toString();
                addRow(prefix + fm.second,
                       oldV.isEmpty() ? QStringLiteral("—") : oldV,
                       newV,
                       oldV.isEmpty() ? AiDiffRow::Kind::Added : AiDiffRow::Kind::Changed);
            }
        }
        return rows;
    }

    // 3. Load / upload document file & native new document version
    if (tool == "load_document_file" || tool == "create_document_version") {
        const QString fp = a.value("file_path").toString().trimmed();
        const QFileInfo fi(fp);
        const QString sizeInfo = !fp.isEmpty()
            ? (fi.exists()
                   ? QStringLiteral("%1 (%2 КБ)").arg(fi.fileName()).arg(qMax<qint64>(1, fi.size() / 1024))
                   : fi.fileName())
            : QStringLiteral("(копия текущего файла)");
        const int plotId = a.value("plot_id").toInt(0);
        if (plotId > 0) {
            auto pl = gProjects ? gProjects->FindByIdPlot(plotId) : nullptr;
            const bool createNewVer = (tool == "create_document_version") || a.value("create_new_version").toBool(true);
            const QString branchPath = pl ? AiCadOfficeEngine::resolveTreeLeafPath(pl->IdType()) : QString();

            if (createNewVer) {
                addRow(QStringLiteral("Режим сохранения"),
                       QStringLiteral("Текущая версия #%1").arg(plotId),
                       QStringLiteral("Новая версия документа (перещёлкнет версию в дереве без создания дубля)"),
                       AiDiffRow::Kind::Changed);
                if (!branchPath.isEmpty()) {
                    addRow(QStringLiteral("Ветка дерева проекта"),
                           branchPath,
                           QStringLiteral("%1 (сохраняется)").arg(branchPath),
                           AiDiffRow::Kind::Info);
                }
                if (pl) {
                    auto proj = gProjects ? gProjects->FindByIdProject(pl->IdProject()) : nullptr;
                    auto leaf = gTreeData ? gTreeData->FindById(pl->IdType()) : nullptr;
                    const bool isXref = (leaf && leaf->ActualIdGroup() == 2);
                    const int verLen = (proj && proj->ProjectType()) ? proj->ProjectType()->VerLen() : 0;
                    const AiNextVersionInfo nv = AiCadOfficeEngine::computeNextDocumentVersion(
                        pl->VersionIntConst(), pl->VersionExtConst(), !pl->SentDateConst().isNull(), isXref, verLen);
                    const QString newVInt = a.value("version_int").toString().trimmed().isEmpty()
                        ? nv.versionInt : a.value("version_int").toString().trimmed();
                    const QString newVExt = a.value("version_ext").toString().trimmed().isEmpty()
                        ? nv.versionExt : a.value("version_ext").toString().trimmed();
                    addRow(QStringLiteral("Внутренняя версия"), pl->VersionIntConst(), newVInt, AiDiffRow::Kind::Changed);
                    addRow(QStringLiteral("Внешняя версия"), pl->VersionExtConst(), newVExt,
                           pl->VersionExtConst() == newVExt ? AiDiffRow::Kind::Info : AiDiffRow::Kind::Changed);
                }
                const QString cmt = !a.value("version_comment").toString().trimmed().isEmpty()
                    ? a.value("version_comment").toString().trimmed()
                    : a.value("comment").toString().trimmed();
                if (!cmt.isEmpty()) {
                    addRow(QStringLiteral("Комментарий к версии"), QStringLiteral("—"), cmt, AiDiffRow::Kind::Added);
                }
            } else {
                addRow(QStringLiteral("Режим сохранения"),
                       QStringLiteral("Текущая версия #%1").arg(plotId),
                       QStringLiteral("Обновление файла внутри текущей версии (история v_dwg)"),
                       AiDiffRow::Kind::Changed);
                if (!branchPath.isEmpty()) {
                    addRow(QStringLiteral("Ветка дерева проекта"), branchPath, branchPath, AiDiffRow::Kind::Info);
                }
            }
            const QString oldFile = pl
                ? QStringLiteral("v%1 (%2.%3)").arg(pl->DwgVersionMax()).arg(pl->CodeConst(), pl->ExtensionConst())
                : QStringLiteral("Текущая версия #%1").arg(plotId);
            addRow(QStringLiteral("Файл"), oldFile, sizeInfo, AiDiffRow::Kind::Changed);
        } else {
            const int projId = a.value("project_id").toInt(0);
            addRow(QStringLiteral("Новый файл в проект #%1").arg(projId),
                   QStringLiteral("—"), sizeInfo, AiDiffRow::Kind::Added);
            const int typeId = a.value("type_id").toInt(a.value("id_type").toInt(0));
            const QString leafHint = !a.value("tree_leaf_name").toString().trimmed().isEmpty()
                ? a.value("tree_leaf_name").toString().trimmed()
                : a.value("tree_path").toString().trimmed();
            if (typeId > 0) {
                QString tp, err;
                const bool valid = AiCadOfficeEngine::validateTreeLeafForProject(projId, typeId, &tp, &err);
                if (valid) {
                    addRow(QStringLiteral("Ветка дерева проекта"), QStringLiteral("—"),
                           QStringLiteral("%1 (#%2)").arg(tp.isEmpty() ? QString::number(typeId) : tp).arg(typeId),
                           AiDiffRow::Kind::Added);
                } else {
                    addRow(QStringLiteral("⚠ Ветка дерева проекта"), QStringLiteral("—"),
                           err.isEmpty() ? QStringLiteral("Некорректная ветка #%1").arg(typeId) : err,
                           AiDiffRow::Kind::Removed);
                }
            } else if (!leafHint.isEmpty()) {
                addRow(QStringLiteral("Ветка дерева проекта"), QStringLiteral("—"), leafHint, AiDiffRow::Kind::Added);
            } else {
                addRow(QStringLiteral("Ветка дерева проекта"), QStringLiteral("—"),
                       QStringLiteral("Автоподбор в дереве этого проекта"), AiDiffRow::Kind::Info);
            }
            for (const QPair<QString, QString> &p : QList<QPair<QString, QString>>{
                     {"code", QStringLiteral("Шифр")}, {"sheet", QStringLiteral("Лист")},
                     {"stage", QStringLiteral("Стадия")}, {"section", QStringLiteral("Раздел")},
                     {"name_top", QStringLiteral("Название (верх)")}, {"name", QStringLiteral("Название (низ)")},
                     {"name_bottom", QStringLiteral("Название (низ)")}, {"notes", QStringLiteral("Примечание")}}) {
                const QString v = a.value(p.first).toString().trimmed();
                if (!v.isEmpty()) addRow(p.second, QStringLiteral("—"), v, AiDiffRow::Kind::Added);
            }
        }
        return rows;
    }

    // 4. Technical Specs (create / update / history / delete)
    if (tool == "update_technical_spec") {
        const int id = a.value("techspec_id").toInt(0);
        QVariantMap cur;
        if (id > 0 && dbCon.isOpen()) {
            QSqlQuery q(dbCon);
            if (q.prepare("SELECT num, cipher, id_tu_body, tu_name, tu_app_date, tu_app_note, tu_receipt, "
                          "tu_valid_date, id_approving_body, status, plan_appr_date, executor, note "
                          "FROM v_technical_specs WHERE id = :id")) {
                q.bindValue(":id", id);
                if (q.exec() && q.next()) {
                    cur["num"] = q.value(0);
                    cur["cipher"] = q.value(1);
                    cur["tu_body"] = customerNameById(q.value(2).toInt());
                    cur["tu_name"] = q.value(3);
                    cur["tu_app_date"] = q.value(4).toDate().isValid() ? q.value(4).toDate().toString("dd.MM.yyyy") : QString();
                    cur["tu_app_note"] = q.value(5);
                    cur["tu_receipt"] = q.value(6);
                    cur["tu_valid_date"] = q.value(7).toDate().isValid() ? q.value(7).toDate().toString("dd.MM.yyyy") : QString();
                    cur["approving_body"] = customerNameById(q.value(8).toInt());
                    cur["status"] = techSpecStatusText(q.value(9).toInt());
                    cur["plan_appr_date"] = q.value(10).toDate().isValid() ? q.value(10).toDate().toString("dd.MM.yyyy") : QString();
                    cur["executor"] = userNameByLogin(q.value(11).toString());
                    cur["note"] = q.value(12);
                }
            }
        }
        auto chk = [&](const QString &argKey, const QString &curKey, const QString &label, const QString &overrideNew = QString()) {
            if (!a.contains(argKey)) return;
            const QString oldV = cur.value(curKey).toString();
            const QString newV = overrideNew.isNull() ? prettyVal(a.value(argKey)) : overrideNew;
            addRow(label, oldV.isEmpty() ? QStringLiteral("—") : oldV, newV, AiDiffRow::Kind::Changed);
        };
        chk("num", "num", QStringLiteral("№"));
        chk("cipher", "cipher", QStringLiteral("Шифр"));
        chk("tu_body_name", "tu_body", QStringLiteral("Орган, выдавший ТУ"));
        chk("tu_name", "tu_name", QStringLiteral("Наименование ТУ"));
        chk("tu_app_date", "tu_app_date", QStringLiteral("Дата подачи заявки"));
        chk("tu_app_note", "tu_app_note", QStringLiteral("Примечание к заявке"));
        chk("tu_receipt", "tu_receipt", QStringLiteral("Дата и номер получения ТУ"));
        chk("tu_valid_date", "tu_valid_date", QStringLiteral("Срок действия ТУ"));
        chk("approving_body_name", "approving_body", QStringLiteral("Согласующий орган"));
        if (a.contains("status")) chk("status", "status", QStringLiteral("Статус"), techSpecStatusText(a.value("status").toInt()));
        chk("plan_appr_date", "plan_appr_date", QStringLiteral("Плановая дата согласования"));
        chk("executor", "executor", QStringLiteral("Исполнитель"));
        chk("note", "note", QStringLiteral("Примечание"));
        if (a.contains("tu_app_file_path")) addRow(QStringLiteral("Файл заявки ТУ"), QStringLiteral("—"), QFileInfo(a.value("tu_app_file_path").toString()).fileName(), AiDiffRow::Kind::Added);
        if (a.contains("tu_file_path")) addRow(QStringLiteral("Файл ТУ"), QStringLiteral("—"), QFileInfo(a.value("tu_file_path").toString()).fileName(), AiDiffRow::Kind::Added);
        return rows;
    }

    if (tool == "delete_technical_spec" || tool == "delete_consist_volume" || tool == "delete_approval") {
        addRow(QStringLiteral("Удаление записи"), action.summary, QStringLiteral("Будет удалена из Базы проектов"), AiDiffRow::Kind::Removed);
        return rows;
    }

    // 5. Tasks update (live Before -> After)
    if (tool == "update_task") {
        const int id = a.value("task_id").toInt(0);
        QVariantMap cur;
        if (id > 0 && dbCon.isOpen()) {
            QSqlQuery q(dbCon);
            if (q.prepare("SELECT title, description, single_executor, work_beginning, deadline_date, percentage, priority, close_st "
                          "FROM v_task WHERE id = :id")) {
                q.bindValue(":id", id);
                if (q.exec() && q.next()) {
                    cur["title"] = q.value(0);
                    cur["description"] = q.value(1);
                    cur["executor"] = userNameByLogin(q.value(2).toString());
                    cur["work_beginning"] = q.value(3).toDateTime().isValid() ? q.value(3).toDateTime().toString("dd.MM.yyyy") : QString();
                    cur["deadline_date"] = q.value(4).toDateTime().isValid() ? q.value(4).toDateTime().toString("dd.MM.yyyy") : QString();
                    cur["percentage"] = QString::number(q.value(5).toInt()) + "%";
                    cur["priority"] = q.value(6);
                    cur["close_st"] = q.value(7).toInt() == 0 ? QStringLiteral("Открыто") : QStringLiteral("Закрыто (%1)").arg(q.value(7).toInt());
                }
            }
        }
        auto chk = [&](const QString &k, const QString &lbl, const QString &overrideNew = QString()) {
            if (!a.contains(k)) return;
            const QString oldV = cur.value(k).toString();
            const QString newV = overrideNew.isNull() ? prettyVal(a.value(k)) : overrideNew;
            addRow(lbl, oldV.isEmpty() ? QStringLiteral("—") : oldV, newV, AiDiffRow::Kind::Changed);
        };
        chk("title", QStringLiteral("Заголовок"));
        chk("description", QStringLiteral("Описание"));
        chk("executor", QStringLiteral("Исполнитель"));
        chk("work_beginning", QStringLiteral("Начало работ"));
        chk("deadline_date", QStringLiteral("Срок выполнения"));
        if (a.contains("percentage")) chk("percentage", QStringLiteral("Процент выполнения"), QString::number(a.value("percentage").toInt()) + "%");
        chk("priority", QStringLiteral("Приоритет"));
        if (a.contains("close_st")) {
            const int cs = a.value("close_st").toInt(0);
            chk("close_st", QStringLiteral("Статус закрытия"), cs == 0 ? QStringLiteral("Открыть") : QStringLiteral("Закрыть (%1)").arg(cs));
        }
        if (!a.value("add_comment").toString().trimmed().isEmpty()) {
            addRow(a.value("is_observation").toBool() ? QStringLiteral("Новое замечание") : QStringLiteral("Новый комментарий"),
                   QStringLiteral("—"), a.value("add_comment").toString(), AiDiffRow::Kind::Added);
        }
        return rows;
    }

    // 6. Correspondence update (live Before -> After)
    if (tool == "update_correspondence") {
        const int id = a.value("letter_id").toInt(0);
        QVariantMap cur;
        if (id > 0 && dbCon.isOpen()) {
            QSqlQuery q(dbCon);
            bool found = false;
            if (q.prepare("SELECT num, admit_date, cust_shortname, cust_num, cust_date, comments, appendix FROM v_letter_in WHERE id = :id")) {
                q.bindValue(":id", id);
                if (q.exec() && q.next()) {
                    found = true;
                    cur["num"] = q.value(0);
                    cur["admit_date"] = q.value(1).toDate().toString("dd.MM.yyyy");
                    cur["customer_name"] = q.value(2);
                    cur["cust_num"] = q.value(3);
                    cur["cust_date"] = q.value(4).toDate().isValid() ? q.value(4).toDate().toString("dd.MM.yyyy") : QString();
                    cur["comments"] = q.value(5);
                    cur["appendix"] = q.value(6);
                }
            }
            if (!found && q.prepare("SELECT num, admit_date, comments, appendix, id_status FROM v_letter_out WHERE id = :id")) {
                q.bindValue(":id", id);
                if (q.exec() && q.next()) {
                    cur["num"] = q.value(0);
                    cur["admit_date"] = q.value(1).toDate().toString("dd.MM.yyyy");
                    cur["comments"] = q.value(2);
                    cur["appendix"] = q.value(3);
                    cur["status_id"] = q.value(4);
                }
            }
        }
        for (const auto &p : QList<QPair<QString, QString>>{
                 {"num", QStringLiteral("Рег. номер")}, {"admit_date", QStringLiteral("Дата регистрации")},
                 {"customer_name", QStringLiteral("Организация")}, {"cust_shortname", QStringLiteral("Организация (кратко)")},
                 {"cust_person", QStringLiteral("Контакт / подписант")}, {"cust_num", QStringLiteral("Исх. № организации")},
                 {"cust_date", QStringLiteral("Дата письма организации")}, {"comments", QStringLiteral("Краткое содержание")},
                 {"content", QStringLiteral("Текст письма")}, {"appendix", QStringLiteral("Приложения")},
                 {"status_id", QStringLiteral("Статус")}, {"res_text", QStringLiteral("Резолюция")}}) {
            if (!a.contains(p.first)) continue;
            const QString oldV = cur.value(p.first).toString();
            addRow(p.second, oldV.isEmpty() ? QStringLiteral("—") : oldV, prettyVal(a.value(p.first)), AiDiffRow::Kind::Changed);
        }
        if (a.contains("file_path")) {
            addRow(QStringLiteral("Прикрепляемый файл"), QStringLiteral("—"), QFileInfo(a.value("file_path").toString()).fileName(), AiDiffRow::Kind::Added);
        }
        return rows;
    }

    // 7. Batch expertise remark tasks
    if (tool == "batch_create_remark_tasks") {
        const QJsonArray tasksArr = a.value("tasks").toArray();
        for (int i = 0; i < tasksArr.size(); ++i) {
            const QJsonObject t = tasksArr[i].toObject();
            addRow(QStringLiteral("Задание %1: %2").arg(i + 1).arg(t.value("title").toString()),
                   QStringLiteral("—"),
                   QStringLiteral("Исп.: %1 · Срок: %2")
                       .arg(t.value("executor").toString("-"), t.value("deadline_date").toString("-")),
                   AiDiffRow::Kind::Added);
        }
        return rows;
    }

    // 7a. Project Consist generation from template / copy from another project
    if (tool == "create_project_consist") {
        const QString mode = a.value("mode").toString().trimmed().toLower();
        const bool isCopy = (mode == QLatin1String("copy_from_project")) ||
                            (mode.isEmpty() && a.value("template_id").toInt(0) <= 0 && a.value("source_project_id").toInt(0) > 0);
        addRow(QStringLiteral("Способ создания"), QStringLiteral("—"),
               isCopy ? QStringLiteral("Копирование состава из другого проекта")
                      : QStringLiteral("Генерация из корпоративного шаблона состава"),
               AiDiffRow::Kind::Added);
        if (!a.value("instance_name").toString().trimmed().isEmpty()) {
            addRow(QStringLiteral("Название состава"), QStringLiteral("—"),
                   a.value("instance_name").toString().trimmed(), AiDiffRow::Kind::Added);
        }
        if (!a.value("base_code").toString().trimmed().isEmpty()) {
            addRow(QStringLiteral("Базовый шифр"), QStringLiteral("—"),
                   a.value("base_code").toString().trimmed(), AiDiffRow::Kind::Added);
        }
        if (!isCopy) {
            const int tid = a.value("template_id").toInt(0);
            QString tName = a.value("template_name").toString().trimmed();
            int itemCount = 0;
            if (dbCon.isOpen() && tid > 0) {
                QSqlQuery tq(dbCon);
                if (tq.prepare("SELECT name FROM v_project_consist_templates WHERE id = :tid")) {
                    tq.bindValue(":tid", tid);
                    if (tq.exec() && tq.next() && tName.isEmpty()) tName = tq.value(0).toString().trimmed();
                }
                QSqlQuery cq(dbCon);
                if (cq.prepare("SELECT COUNT(*) FROM v_proj_consist_t WHERE id_template = :tid")) {
                    cq.bindValue(":tid", tid);
                    if (cq.exec() && cq.next()) itemCount = cq.value(0).toInt();
                }
            }
            addRow(QStringLiteral("Шаблон"), QStringLiteral("—"),
                   tName.isEmpty() ? QStringLiteral("#%1").arg(tid) : QStringLiteral("«%1» (#%2)").arg(tName).arg(tid),
                   AiDiffRow::Kind::Added);
            if (itemCount > 0) {
                addRow(QStringLiteral("Будет создано разделов/томов"), QStringLiteral("0"),
                       QString::number(itemCount), AiDiffRow::Kind::Added);
            }
        } else {
            const int spid = a.value("source_project_id").toInt(0);
            addRow(QStringLiteral("Проект-источник"), QStringLiteral("—"),
                   spid > 0 ? QStringLiteral("#%1").arg(spid) : QStringLiteral("по ID экземпляра"),
                   AiDiffRow::Kind::Added);
            const int subsetCount = a.value("volume_ids").toArray().size();
            addRow(QStringLiteral("Объём копирования"), QStringLiteral("—"),
                   subsetCount > 0 ? QStringLiteral("Выборочно (%1 томов + родительские разделы)").arg(subsetCount)
                                   : QStringLiteral("Полное дерево состава проекта"),
                   AiDiffRow::Kind::Added);
        }
        return rows;
    }

    // 7b. Project Consist update (live Before -> After)
    if (tool == "update_consist_volume") {
        const int vid = a.value("volume_id").toInt(0);
        QVariantMap cur;
        if (vid > 0 && dbCon.isOpen()) {
            QSqlQuery q(dbCon);
            if (q.prepare("SELECT part_num, part_prefix, part_name, part_code, part_code_suffix, gip, part_person, part_note "
                          "FROM v_proj_consist WHERE id = :id")) {
                q.bindValue(":id", vid);
                if (q.exec() && q.next()) {
                    cur["part_num"] = q.value(0);
                    cur["part_prefix"] = q.value(1);
                    cur["part_name"] = q.value(2);
                    cur["part_code"] = q.value(3);
                    cur["part_code_suffix"] = q.value(4);
                    cur["gip"] = q.value(5);
                    cur["part_person"] = q.value(6);
                    cur["part_note"] = q.value(7);
                }
            }
        }
        for (const auto &p : QList<QPair<QString, QString>>{
                 {"part_num", QStringLiteral("Номер тома")}, {"part_prefix", QStringLiteral("Префикс")},
                 {"part_name", QStringLiteral("Наименование")}, {"part_code", QStringLiteral("Шифр")},
                 {"part_code_suffix", QStringLiteral("Суффикс шифра")}, {"gip", QStringLiteral("ГИП / руководитель")},
                 {"part_person", QStringLiteral("Ответственный")}, {"status", QStringLiteral("Статус")},
                 {"part_date", QStringLiteral("Дата")}, {"part_note", QStringLiteral("Примечание")}}) {
            if (!a.contains(p.first)) continue;
            const QString oldV = cur.value(p.first).toString();
            addRow(p.second, oldV.isEmpty() ? QStringLiteral("—") : oldV, prettyVal(a.value(p.first)), AiDiffRow::Kind::Changed);
        }
        return rows;
    }

    // 7c. Approvals registry update (live Before -> After)
    if (tool == "update_approval") {
        const int aid = a.value("approval_id").toInt(0);
        QVariantMap cur;
        if (aid > 0 && dbCon.isOpen()) {
            QSqlQuery q(dbCon);
            if (q.prepare("SELECT id_customer, objects_name, stage, agreement_subject, contract_number, is_agreed, num_approval, remarks, notes "
                          "FROM v_approvals_registry WHERE id = :id")) {
                q.bindValue(":id", aid);
                if (q.exec() && q.next()) {
                    cur["customer_name"] = customerNameById(q.value(0).toInt());
                    cur["objects_name"] = q.value(1);
                    cur["stage"] = q.value(2);
                    cur["agreement_subject"] = q.value(3);
                    cur["contract_number"] = q.value(4);
                    const int ag = q.value(5).toInt();
                    cur["is_agreed"] = (ag == 1) ? QStringLiteral("Согласовано") : (ag == 2 ? QStringLiteral("На рассмотрении") : QStringLiteral("Не согласовано"));
                    cur["num_approval"] = q.value(6);
                    cur["remarks"] = q.value(7);
                    cur["notes"] = q.value(8);
                }
            }
        }
        for (const auto &p : QList<QPair<QString, QString>>{
                 {"customer_name", QStringLiteral("Организация")}, {"objects_name", QStringLiteral("Объект")},
                 {"stage", QStringLiteral("Стадия")}, {"agreement_subject", QStringLiteral("Предмет согласования")},
                 {"contract_number", QStringLiteral("№ договора")}, {"num_approval", QStringLiteral("№ согласования")},
                 {"sign_date", QStringLiteral("Дата подписания")}, {"payment_date", QStringLiteral("Дата оплаты")},
                 {"remarks", QStringLiteral("Замечания")}, {"notes", QStringLiteral("Примечания")}}) {
            if (!a.contains(p.first)) continue;
            const QString oldV = cur.value(p.first).toString();
            addRow(p.second, oldV.isEmpty() ? QStringLiteral("—") : oldV, prettyVal(a.value(p.first)), AiDiffRow::Kind::Changed);
        }
        if (a.contains("is_agreed")) {
            const int ag = a.value("is_agreed").toInt();
            const QString newSt = (ag == 1) ? QStringLiteral("Согласовано") : (ag == 2 ? QStringLiteral("На рассмотрении") : QStringLiteral("Не согласовано"));
            addRow(QStringLiteral("Статус согласования"), cur.value("is_agreed").toString(), newSt, AiDiffRow::Kind::Changed);
        }
        return rows;
    }

    // 7d. Contract update (live Before -> After)
    if (tool == "update_contract") {
        const int cid = a.value("contract_id").toInt(0);
        QVariantMap cur;
        if (cid > 0 && dbCon.isOpen()) {
            QSqlQuery q(dbCon);
            if (q.prepare("SELECT numb, name, sum_sign, sum_pay, date_sign, date_end_plan, finished, comments "
                          "FROM v_contracts WHERE id = :id")) {
                q.bindValue(":id", cid);
                if (q.exec() && q.next()) {
                    cur["numb"] = q.value(0);
                    cur["name"] = q.value(1);
                    cur["sum_sign"] = q.value(2);
                    cur["sum_pay"] = q.value(3);
                    cur["date_sign"] = q.value(4).toDate().isValid() ? q.value(4).toDate().toString("dd.MM.yyyy") : QString();
                    cur["date_end_plan"] = q.value(5).toDate().isValid() ? q.value(5).toDate().toString("dd.MM.yyyy") : QString();
                    cur["finished"] = q.value(6).toInt() ? QStringLiteral("Завершён") : QStringLiteral("Активен");
                    cur["comments"] = q.value(7);
                }
            }
        }
        for (const auto &p : QList<QPair<QString, QString>>{
                 {"numb", QStringLiteral("Номер договора")}, {"name", QStringLiteral("Наименование")},
                 {"sum_sign", QStringLiteral("Сумма договора")}, {"sum_pay", QStringLiteral("Оплачено")},
                 {"nds", QStringLiteral("НДС")}, {"date_sign", QStringLiteral("Дата подписания")},
                 {"date_end_plan", QStringLiteral("Плановый срок")}, {"date_end_real", QStringLiteral("Фактический срок")},
                 {"comments", QStringLiteral("Комментарий")}}) {
            if (!a.contains(p.first)) continue;
            const QString oldV = cur.value(p.first).toString();
            addRow(p.second, oldV.isEmpty() ? QStringLiteral("—") : oldV, prettyVal(a.value(p.first)), AiDiffRow::Kind::Changed);
        }
        return rows;
    }

    // 8. Generic structured create/update view with human-readable Russian field names
    static const QHash<QString, QString> kFieldLabels = {
        {"project_id", QStringLiteral("ID проекта")},
        {"direction", QStringLiteral("Направление")},
        {"num", QStringLiteral("Номер")},
        {"admit_date", QStringLiteral("Дата регистрации")},
        {"customer_name", QStringLiteral("Организация")},
        {"cust_shortname", QStringLiteral("Организация (кратко)")},
        {"cust_person", QStringLiteral("Подписант / контакт")},
        {"cust_num", QStringLiteral("Исх. № организации")},
        {"cust_date", QStringLiteral("Дата письма организации")},
        {"comments", QStringLiteral("Краткое содержание")},
        {"content", QStringLiteral("Текст")},
        {"appendix", QStringLiteral("Приложения")},
        {"title", QStringLiteral("Заголовок")},
        {"description", QStringLiteral("Описание")},
        {"executor", QStringLiteral("Исполнитель")},
        {"deadline_date", QStringLiteral("Срок выполнения")},
        {"work_beginning", QStringLiteral("Начало работ")},
        {"priority", QStringLiteral("Приоритет")},
        {"percentage", QStringLiteral("Процент")},
        {"is_for_planning", QStringLiteral("Для планирования")},
        {"tu_body_name", QStringLiteral("Орган, выдавший ТУ")},
        {"tu_name", QStringLiteral("Наименование ТУ")},
        {"tu_app_date", QStringLiteral("Дата подачи заявки")},
        {"tu_receipt", QStringLiteral("Дата и номер ТУ")},
        {"tu_valid_date", QStringLiteral("Срок действия ТУ")},
        {"approving_body_name", QStringLiteral("Согласующий орган")},
        {"plan_appr_date", QStringLiteral("Плановая дата согл.")},
        {"date_num", QStringLiteral("Дата и номер")},
        {"status", QStringLiteral("Статус")},
        {"note", QStringLiteral("Примечание")},
        {"file_path", QStringLiteral("Прикрепляемый файл")},
        {"tu_file_path", QStringLiteral("Файл ТУ")},
        {"tu_app_file_path", QStringLiteral("Файл заявки ТУ")},
        {"part_num", QStringLiteral("№ тома")},
        {"part_name", QStringLiteral("Наименование тома")},
        {"part_code_suffix", QStringLiteral("Шифр раздела")},
        {"agreement_subject", QStringLiteral("Предмет согласования")},
        {"stage", QStringLiteral("Стадия")},
        {"contract_number", QStringLiteral("Номер договора")},
        {"recipients", QStringLiteral("Получатели")},
        {"text", QStringLiteral("Текст сообщения")}
    };

    for (auto it = a.constBegin(); it != a.constEnd(); ++it) {
        QString val = prettyVal(it.value());
        if (val.isEmpty()) continue;
        if (it.key() == "direction") val = (val == "out") ? QStringLiteral("Исходящее") : QStringLiteral("Входящее");
        if (it.key() == "status" && tool.contains("technical_spec")) val = techSpecStatusText(it.value().toInt());
        if (it.key().endsWith("file_path")) val = QFileInfo(val).fileName();
        addRow(kFieldLabels.value(it.key(), it.key()), QStringLiteral("—"), val, AiDiffRow::Kind::Added);
    }
    return rows;
}

bool AiPlanReviewDialog::canQuickEditAction(const AiStagedAction &action)
{
    const QString &t = action.toolName;
    return t == QLatin1String("load_document_file") ||
           t == QLatin1String("update_plot_metadata") ||
           t == QLatin1String("create_document_version") ||
           t == QLatin1String("create_task") ||
           t == QLatin1String("update_task") ||
           t == QLatin1String("create_correspondence") ||
           t == QLatin1String("update_correspondence");
}

bool AiPlanReviewDialog::applyQuickEditsToAction(AiStagedAction &action,
                                                 const QJsonObject &patch,
                                                 const QString &branchDisplayPath)
{
    if (patch.isEmpty()) return false;
    bool changed = false;
    for (auto it = patch.constBegin(); it != patch.constEnd(); ++it) {
        if (action.arguments.value(it.key()) != it.value()) {
            action.arguments.insert(it.key(), it.value());
            changed = true;
        }
    }
    if (!changed) return false;

    const QString &t = action.toolName;
    const QJsonObject &a = action.arguments;
    if (t == QLatin1String("load_document_file")) {
        const int plotId = a.value("plot_id").toInt(0);
        const int projId = a.value("project_id").toInt(0);
        const QString fn = QFileInfo(a.value("file_path").toString()).fileName();
        QString branch = branchDisplayPath;
        if (branch.isEmpty() && a.value("type_id").toInt(0) > 0) {
            branch = AiCadOfficeEngine::resolveTreeLeafPath(a.value("type_id").toInt(0));
        }
        if (plotId > 0) {
            const bool newVer = a.value("create_new_version").toBool(true);
            action.summary = QStringLiteral("%1 для документа #%2 («%3»)")
                                 .arg(newVer ? QStringLiteral("Создать новую версию") : QStringLiteral("Обновить файл текущей версии"))
                                 .arg(plotId)
                                 .arg(fn);
        } else {
            QStringList details;
            if (!branch.isEmpty()) details << QStringLiteral("ветка: «%1»").arg(branch);
            if (!a.value("code").toString().trimmed().isEmpty()) details << QStringLiteral("шифр: %1").arg(a.value("code").toString().trimmed());
            if (!a.value("sheet").toString().trimmed().isEmpty()) details << QStringLiteral("лист: %1").arg(a.value("sheet").toString().trimmed());
            action.summary = QStringLiteral("Загрузить новый документ «%1» в проект #%2%3")
                                 .arg(fn)
                                 .arg(projId)
                                 .arg(details.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(details.join(QStringLiteral(", "))));
        }
    } else if (t == QLatin1String("update_plot_metadata")) {
        const int plotId = a.value("plot_id").toInt(0);
        QString branch = branchDisplayPath;
        if (branch.isEmpty() && a.value("type_id").toInt(0) > 0) {
            branch = AiCadOfficeEngine::resolveTreeLeafPath(a.value("type_id").toInt(0));
        }
        QStringList parts;
        if (!branch.isEmpty()) parts << QStringLiteral("ветка: «%1»").arg(branch);
        if (!a.value("code").toString().trimmed().isEmpty()) parts << QStringLiteral("шифр: %1").arg(a.value("code").toString().trimmed());
        if (!a.value("sheet").toString().trimmed().isEmpty()) parts << QStringLiteral("лист: %1").arg(a.value("sheet").toString().trimmed());
        if (!a.value("name").toString().trimmed().isEmpty()) parts << QStringLiteral("название: «%1»").arg(a.value("name").toString().trimmed());
        action.summary = QStringLiteral("Обновить карточку документа #%1%2")
                             .arg(plotId)
                             .arg(parts.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(parts.join(QStringLiteral(", "))));
    } else if (t == QLatin1String("create_document_version")) {
        const int plotId = a.value("plot_id").toInt(0);
        const QString vi = a.value("version_int").toString().trimmed();
        const QString ve = a.value("version_ext").toString().trimmed();
        action.summary = QStringLiteral("Создать новую версию документа #%1%2")
                             .arg(plotId)
                             .arg((!vi.isEmpty() || !ve.isEmpty())
                                      ? QStringLiteral(" (внутр.: %1, внешн.: %2)").arg(vi.isEmpty() ? QStringLiteral("авто") : vi, ve.isEmpty() ? QStringLiteral("авто") : ve)
                                      : QString());
    } else if (t == QLatin1String("create_task") || t == QLatin1String("update_task")) {
        const QString title = a.value("title").toString().trimmed();
        const QString exec = a.value("executor").toString().trimmed();
        const QString dl = a.value("deadline_date").toString().trimmed();
        action.summary = QStringLiteral("%1 задание%2%3%4")
                             .arg(t == QLatin1String("create_task") ? QStringLiteral("Создать") : QStringLiteral("Обновить"))
                             .arg(title.isEmpty() ? QString() : QStringLiteral(" «%1»").arg(title))
                             .arg(exec.isEmpty() ? QString() : QStringLiteral(" · исп.: %1").arg(exec))
                             .arg(dl.isEmpty() ? QString() : QStringLiteral(" · срок: %1").arg(dl));
    } else if (t == QLatin1String("create_correspondence") || t == QLatin1String("update_correspondence")) {
        const QString dirStr = (a.value("direction").toString() == QLatin1String("out"))
            ? QStringLiteral("исходящее") : QStringLiteral("входящее");
        const QString org = a.value("customer_name").toString().trimmed();
        const QString num = a.value("num").toString().trimmed();
        action.summary = QStringLiteral("%1 %2 письмо%3%4")
                             .arg(t == QLatin1String("create_correspondence") ? QStringLiteral("Зарегистрировать") : QStringLiteral("Обновить"))
                             .arg(dirStr)
                             .arg(num.isEmpty() ? QString() : QStringLiteral(" №%1").arg(num))
                             .arg(org.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(org));
    }
    return true;
}

// ============================================================================
// Helpers for custom combo chevron & fast color diff computation
// ============================================================================
namespace {

class AiPlanCleanComboBox : public QComboBox
{
public:
    explicit AiPlanCleanComboBox(bool dark, QWidget *parent = nullptr)
        : QComboBox(parent)
        , mDark(dark)
    {
        setCursor(Qt::PointingHandCursor);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        QStyleOptionComboBox opt;
        initStyleOption(&opt);
        const bool hovered = (opt.state & QStyle::State_MouseOver) != 0;
        const bool popupOpen = (opt.state & QStyle::State_On) != 0;

        QColor bg, bd, fg, chevCol;
        if (mDark) {
            bg = popupOpen ? QColor("#1e2d42") : (hovered ? QColor("#29303a") : QColor("#21262d"));
            bd = popupOpen ? QColor("#3b82f6") : (hovered ? QColor("#4b5563") : QColor("#30363d"));
            fg = popupOpen ? QColor("#ffffff") : QColor("#e2e8f0");
            chevCol = popupOpen ? QColor("#93c5fd") : QColor("#94a3b8");
        } else {
            bg = popupOpen ? QColor("#eff6ff") : (hovered ? QColor("#f1f5f9") : QColor("#f8fafc"));
            bd = popupOpen ? QColor("#2563eb") : (hovered ? QColor("#94a3b8") : QColor("#cbd5e1"));
            fg = popupOpen ? QColor("#1d4ed8") : QColor("#1e293b");
            chevCol = popupOpen ? QColor("#2563eb") : QColor("#64748b");
        }

        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath path;
        path.addRoundedRect(r, 5.0, 5.0);
        p.fillPath(path, bg);
        p.setPen(QPen(bd, 1.0));
        p.drawPath(path);

        QFont f = font();
        f.setPointSizeF(8.5);
        p.setFont(f);
        p.setPen(fg);
        const QRect trRect = rect().adjusted(7, 0, -18, 0);
        p.drawText(trRect, Qt::AlignVCenter | Qt::AlignLeft | Qt::TextSingleLine,
                   QFontMetrics(f).elidedText(currentText(), Qt::ElideRight, qMax(8, trRect.width())));

        const qreal cx = width() - 9.5;
        const qreal cy = height() * 0.5;
        QPen cp(chevCol, 1.55);
        cp.setCapStyle(Qt::RoundCap);
        cp.setJoinStyle(Qt::RoundJoin);
        p.setPen(cp);
        if (popupOpen) {
            p.drawLine(QPointF(cx - 3.5, cy + 2.0), QPointF(cx, cy - 2.0));
            p.drawLine(QPointF(cx, cy - 2.0), QPointF(cx + 3.5, cy + 2.0));
        } else {
            p.drawLine(QPointF(cx - 3.5, cy - 2.0), QPointF(cx, cy + 2.0));
            p.drawLine(QPointF(cx, cy + 2.0), QPointF(cx + 3.5, cy - 2.0));
        }
    }

private:
    bool mDark = false;
};

QImage computeVisualDiffOverlay(const QImage &beforeRaw, const QImage &afterRaw, bool darkTheme)
{
    if (afterRaw.isNull()) return QImage();
    if (beforeRaw.isNull()) return afterRaw;

    QImage afterImg = afterRaw;
    constexpr int kMaxDiffDim = 2000;
    if (afterImg.width() > kMaxDiffDim || afterImg.height() > kMaxDiffDim) {
        afterImg = afterImg.scaled(kMaxDiffDim, kMaxDiffDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    afterImg = afterImg.convertToFormat(QImage::Format_RGB32);
    QImage beforeImg = beforeRaw.scaled(afterImg.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                           .convertToFormat(QImage::Format_RGB32);

    const int w = afterImg.width();
    const int h = afterImg.height();

    // Sample corner luminance to detect whether drawing sheet background is light (paper) or dark (Model space)
    auto lumaAt = [](QRgb px) -> int {
        return (qRed(px) * 77 + qGreen(px) * 150 + qBlue(px) * 29) >> 8;
    };
    const int bgSample = (lumaAt(afterImg.pixel(0, 0)) +
                          lumaAt(afterImg.pixel(w - 1, 0)) +
                          lumaAt(afterImg.pixel(0, h - 1)) +
                          lumaAt(afterImg.pixel(w - 1, h - 1))) / 4;
    const bool lightSheet = (bgSample >= 128);

    const int baseBgR = lightSheet ? 250 : (darkTheme ? 20 : 28);
    const int baseBgG = lightSheet ? 251 : (darkTheme ? 25 : 34);
    const int baseBgB = lightSheet ? 253 : (darkTheme ? 33 : 44);

    QImage out(w, h, QImage::Format_RGB32);
    for (int y = 0; y < h; ++y) {
        const QRgb *bLine = reinterpret_cast<const QRgb *>(beforeImg.constScanLine(y));
        const QRgb *aLine = reinterpret_cast<const QRgb *>(afterImg.constScanLine(y));
        QRgb *oLine = reinterpret_cast<QRgb *>(out.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb bp = bLine[x];
            const QRgb ap = aLine[x];
            const int dr = qAbs(qRed(ap) - qRed(bp));
            const int dg = qAbs(qGreen(ap) - qGreen(bp));
            const int db = qAbs(qBlue(ap) - qBlue(bp));
            const int maxDiff = qMax(dr, qMax(dg, db));

            if (maxDiff <= 30) {
                // Unchanged geometry/paper: mute softly so red/green changes pop immediately while preserving full context
                const int lum = lumaAt(ap);
                const int r = (baseBgR * 62 + lum * 38) / 100;
                const int g = (baseBgG * 62 + lum * 38) / 100;
                const int b = (baseBgB * 62 + lum * 38) / 100;
                oLine[x] = qRgb(r, g, b);
            } else {
                const int bInk = lightSheet ? (255 - lumaAt(bp)) : lumaAt(bp);
                const int aInk = lightSheet ? (255 - lumaAt(ap)) : lumaAt(ap);
                if (aInk >= bInk - 8) {
                    // Added / modified in NEW version -> vivid Emerald Green
                    oLine[x] = lightSheet ? qRgb(16, 158, 72) : qRgb(52, 211, 153);
                } else {
                    // Removed from OLD version -> vivid Crimson Red
                    oLine[x] = lightSheet ? qRgb(220, 38, 38) : qRgb(248, 113, 113);
                }
            }
        }
    }
    return out;
}

struct ActionBadgeInfo {
    QString glyph;
    QString badgeBg;
    QString badgeFg;
    QString shortMeta;
};

ActionBadgeInfo classifyStagedActionBadge(const AiStagedAction &act, bool dark)
{
    const QString &t = act.toolName;
    const QString ext = QFileInfo(act.previewFilePath).suffix().toLower();

    if (t.startsWith(QLatin1String("delete_"))) {
        return {
            QStringLiteral("🗑"),
            dark ? QStringLiteral("#450a0a") : QStringLiteral("#fee2e2"),
            dark ? QStringLiteral("#f87171") : QStringLiteral("#dc2626"),
            QObject::tr("Удаление записи")
        };
    }
    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") || ext == QLatin1String("svg")) {
        const int plotId = act.arguments.value("plot_id").toInt(0);
        const qint64 kb = QFileInfo::exists(act.previewFilePath) ? qMax<qint64>(1, QFileInfo(act.previewFilePath).size() / 1024) : 0;
        return {
            QStringLiteral("📐"),
            dark ? QStringLiteral("#172554") : QStringLiteral("#dbeafe"),
            dark ? QStringLiteral("#60a5fa") : QStringLiteral("#2563eb"),
            plotId > 0 ? QObject::tr("Чертёж DWG · обновление #%1 (%2 КБ)").arg(plotId).arg(kb)
                       : QObject::tr("Чертёж DWG · новый файл (%1 КБ)").arg(kb)
        };
    }
    if (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf")) {
        const int plotId = act.arguments.value("plot_id").toInt(0);
        return {
            QStringLiteral("📄"),
            dark ? QStringLiteral("#1e3a5f") : QStringLiteral("#e0f2fe"),
            dark ? QStringLiteral("#7dd3fc") : QStringLiteral("#0284c7"),
            plotId > 0 ? QObject::tr("Документ Word · версия #%1").arg(plotId) : QObject::tr("Документ Word · новый")
        };
    }
    if (ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) {
        return {
            QStringLiteral("📊"),
            dark ? QStringLiteral("#052e16") : QStringLiteral("#dcfce7"),
            dark ? QStringLiteral("#4ade80") : QStringLiteral("#16a34a"),
            QObject::tr("Таблица Excel")
        };
    }
    if (ext == QLatin1String("pdf")) {
        return {
            QStringLiteral("📕"),
            dark ? QStringLiteral("#3b1724") : QStringLiteral("#ffe4e6"),
            dark ? QStringLiteral("#fda4af") : QStringLiteral("#e11d48"),
            QObject::tr("Документ / том PDF")
        };
    }
    if (t.contains(QLatin1String("task"))) {
        return {
            QStringLiteral("📋"),
            dark ? QStringLiteral("#2e1065") : QStringLiteral("#f3e8ff"),
            dark ? QStringLiteral("#c084fc") : QStringLiteral("#7c3aed"),
            QObject::tr("Задание исполнителю")
        };
    }
    if (t.contains(QLatin1String("correspondence")) || t.contains(QLatin1String("letter")) || t.contains(QLatin1String("message"))) {
        return {
            QStringLiteral("✉️"),
            dark ? QStringLiteral("#3b2608") : QStringLiteral("#fef3c7"),
            dark ? QStringLiteral("#fbbf24") : QStringLiteral("#b45309"),
            QObject::tr("Корреспонденция")
        };
    }
    return {
        QStringLiteral("🗂"),
        dark ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9"),
        dark ? QStringLiteral("#93c5fd") : QStringLiteral("#334155"),
        AiTranscriptRenderer::friendlyToolName(t)
    };
}

} // namespace

// ============================================================================
// AiPlanVisualCompareCanvas — Interactive 4-mode Visual Compare & CAD/PDF Viewer
//   • Curtain Wipe Slider (БЫЛО ◄│► СТАНЕТ)
//   • Color Overlay Diff (crimson = removed, emerald = added)
//   • Synchronized Side-by-Side 2-Up View
//   • Single / Instant A↔B Blink Compare
// ============================================================================
class AiPlanVisualCompareCanvas : public QWidget
{
public:
    enum class Mode {
        Curtain = 0,
        OverlayDiff,
        SideBySide,
        SingleAfter
    };

    explicit AiPlanVisualCompareCanvas(bool darkTheme, QWidget *parent = nullptr)
        : QWidget(parent)
        , mDark(darkTheme)
    {
        setMouseTracking(true);
        setCursor(Qt::OpenHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setMinimumSize(320, 220);
    }

    void setSheets(const QString &beforePath, const QString &afterPath)
    {
        const bool sameFiles = (mBeforePath == beforePath && mAfterPath == afterPath && !mAfterPix.isNull());
        mBeforePath = beforePath;
        mAfterPath = afterPath;
        mShowingBeforeBlink = false;

        if (!sameFiles) {
            mAfterImg = afterPath.isEmpty() ? QImage() : QImage(afterPath);
            mBeforeImg = beforePath.isEmpty() ? QImage() : QImage(beforePath);
            mAfterPix = mAfterImg.isNull() ? QPixmap() : QPixmap::fromImage(mAfterImg);
            mBeforePix = mBeforeImg.isNull() ? QPixmap() : QPixmap::fromImage(mBeforeImg);
            mDiffPix = QPixmap();
            mDiffComputed = false;

            if (mBeforePix.isNull() && mMode != Mode::SingleAfter) {
                mMode = Mode::SingleAfter;
            } else if (!mBeforePix.isNull() && mMode == Mode::SingleAfter) {
                mMode = Mode::Curtain;
            }
            mFitMode = true;
            fitToWindow();
        }
        update();
    }

    bool hasBeforeSheet() const { return !mBeforePix.isNull(); }
    bool hasAfterSheet() const { return !mAfterPix.isNull(); }
    Mode mode() const { return mMode; }
    double scale() const { return mScale; }

    void setMode(Mode m)
    {
        if (mBeforePix.isNull()) m = Mode::SingleAfter;
        if (mMode == m) return;
        const bool layoutSplitChanged = ((mMode == Mode::SideBySide) != (m == Mode::SideBySide));
        mMode = m;
        if (mMode == Mode::OverlayDiff) ensureDiffPixmap();
        if (layoutSplitChanged) {
            fitToWindow();
        } else {
            update();
        }
    }

    void setBlinkShowBefore(bool showBefore)
    {
        if (mShowingBeforeBlink == showBefore) return;
        mShowingBeforeBlink = showBefore;
        update();
    }

    void zoomBy(double factor)
    {
        const QRect vp = activePrimaryViewport();
        setScaleAnchored(mScale * factor, QPointF(vp.center()), vp);
    }

    void resetTo100()
    {
        if (mAfterPix.isNull()) return;
        const QRect vp = activePrimaryViewport();
        mScale = 1.0;
        mOffset = QPointF((vp.width() - mAfterPix.width()) * 0.5,
                          (vp.height() - mAfterPix.height()) * 0.5);
        mFitMode = false;
        update();
        if (onZoomChanged) onZoomChanged(mScale);
    }

    void fitToWindow()
    {
        mFitMode = true;
        if (mAfterPix.isNull() || width() <= 20 || height() <= 20) return;
        const QRect vp = activePrimaryViewport();
        if (vp.width() <= 16 || vp.height() <= 16) return;
        const double sx = (vp.width() - 20.0) / double(mAfterPix.width());
        const double sy = (vp.height() - 20.0) / double(mAfterPix.height());
        mScale = qBound(0.05, qMin(sx, sy), 8.0);
        mOffset = QPointF((vp.width() - mAfterPix.width() * mScale) * 0.5,
                          (vp.height() - mAfterPix.height() * mScale) * 0.5);
        update();
        if (onZoomChanged) onZoomChanged(mScale);
    }

    std::function<void(double)> onZoomChanged;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QColor canvasBg = mDark ? QColor(QStringLiteral("#0f141c")) : QColor(QStringLiteral("#eef2f6"));
        p.fillRect(rect(), canvasBg);

        if (mAfterPix.isNull()) {
            p.setPen(mDark ? QColor(QStringLiteral("#94a3b8")) : QColor(QStringLiteral("#64748b")));
            p.drawText(rect().adjusted(20, 20, -20, -20), Qt::AlignCenter | Qt::TextWordWrap,
                       QObject::tr("Нет изображения для визуального предпросмотра."));
            return;
        }

        const bool smooth = (mScale < 2.4);
        const QColor sheetBorder = mDark ? QColor(QStringLiteral("#334155")) : QColor(QStringLiteral("#94a3b8"));

        auto drawBadgePill = [&](const QPointF &topLeft, const QString &text, const QColor &bg, const QColor &fg, const QColor &bd) {
            QFont f = font();
            f.setPointSize(8);
            f.setBold(true);
            p.setFont(f);
            const QFontMetrics fm(f);
            const QRectF pill(topLeft.x(), topLeft.y(), fm.horizontalAdvance(text) + 16.0, 22.0);
            QPainterPath path;
            path.addRoundedRect(pill, 5.0, 5.0);
            p.fillPath(path, bg);
            p.setPen(QPen(bd, 1.0));
            p.drawPath(path);
            p.setPen(fg);
            p.drawText(pill, Qt::AlignCenter, text);
        };

        if (mMode == Mode::SideBySide && !mBeforePix.isNull()) {
            const int midX = width() / 2;
            const QRect leftVp(0, 0, midX - 1, height());
            const QRect rightVp(midX + 1, 0, width() - midX - 1, height());

            const QRectF leftTarget(leftVp.left() + mOffset.x(), leftVp.top() + mOffset.y(),
                                    mAfterPix.width() * mScale, mAfterPix.height() * mScale);
            const QRectF rightTarget(rightVp.left() + mOffset.x(), rightVp.top() + mOffset.y(),
                                     mAfterPix.width() * mScale, mAfterPix.height() * mScale);

            p.save();
            p.setClipRect(leftVp);
            p.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
            p.setPen(QPen(sheetBorder, 1.0));
            p.drawRect(leftTarget.adjusted(-1, -1, 0, 0));
            p.drawPixmap(leftTarget, mBeforePix, QRectF(mBeforePix.rect()));
            drawBadgePill(QPointF(leftVp.left() + 10, 10), QObject::tr("БЫЛО (в Базе проектов)"),
                          mDark ? QColor("#3b1d1d") : QColor("#fee2e2"),
                          mDark ? QColor("#fca5a5") : QColor("#b91c1c"),
                          mDark ? QColor("#ef4444") : QColor("#f87171"));
            p.restore();

            p.save();
            p.setClipRect(rightVp);
            p.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
            p.setPen(QPen(sheetBorder, 1.0));
            p.drawRect(rightTarget.adjusted(-1, -1, 0, 0));
            p.drawPixmap(rightTarget, mAfterPix, QRectF(mAfterPix.rect()));
            drawBadgePill(QPointF(rightVp.left() + 10, 10), QObject::tr("СТАНЕТ (новый черновик)"),
                          mDark ? QColor("#063b22") : QColor("#dcfce7"),
                          mDark ? QColor("#86efac") : QColor("#15803d"),
                          mDark ? QColor("#22c55e") : QColor("#4ade80"));
            p.restore();

            p.fillRect(QRect(midX - 1, 0, 2, height()), mDark ? QColor("#334155") : QColor("#cbd5e1"));
            return;
        }

        const QRectF target(mOffset.x(), mOffset.y(), mAfterPix.width() * mScale, mAfterPix.height() * mScale);

        if (mMode == Mode::Curtain && !mBeforePix.isNull()) {
            const int splitX = qBound(16, int(std::round(width() * mCurtainRatio)), width() - 16);

            // Left of curtain: BEFORE
            p.save();
            p.setClipRect(QRect(0, 0, splitX, height()));
            p.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
            p.setPen(QPen(sheetBorder, 1.0));
            p.drawRect(target.adjusted(-1, -1, 0, 0));
            p.drawPixmap(target, mBeforePix, QRectF(mBeforePix.rect()));
            p.restore();

            // Right of curtain: AFTER
            p.save();
            p.setClipRect(QRect(splitX, 0, width() - splitX, height()));
            p.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
            p.setPen(QPen(sheetBorder, 1.0));
            p.drawRect(target.adjusted(-1, -1, 0, 0));
            p.drawPixmap(target, mAfterPix, QRectF(mAfterPix.rect()));
            p.restore();

            // Curtain divider line + draggable circular handle
            p.setPen(QPen(QColor(255, 255, 255, 180), 4.0));
            p.drawLine(splitX, 0, splitX, height());
            p.setPen(QPen(QColor(QStringLiteral("#2563eb")), 2.0));
            p.drawLine(splitX, 0, splitX, height());

            const QRectF knob(splitX - 15.0, height() * 0.5 - 15.0, 30.0, 30.0);
            QPainterPath knobPath;
            knobPath.addEllipse(knob);
            p.fillPath(knobPath, QColor(QStringLiteral("#2563eb")));
            p.setPen(QPen(Qt::white, 1.6));
            p.drawPath(knobPath);
            QFont kf = font();
            kf.setPointSize(8);
            kf.setBold(true);
            p.setFont(kf);
            p.setPen(Qt::white);
            p.drawText(knob, Qt::AlignCenter, QStringLiteral("◄►"));

            drawBadgePill(QPointF(10, 10), QObject::tr("← БЫЛО (в БД)"),
                          mDark ? QColor(59, 29, 29, 225) : QColor(254, 226, 226, 235),
                          mDark ? QColor("#fca5a5") : QColor("#b91c1c"),
                          mDark ? QColor("#ef4444") : QColor("#f87171"));
            const QString afterTxt = QObject::tr("СТАНЕТ →");
            QFont bf = font(); bf.setPointSize(8); bf.setBold(true);
            const int aw = QFontMetrics(bf).horizontalAdvance(afterTxt) + 26;
            drawBadgePill(QPointF(qMax(10, width() - aw), 10), afterTxt,
                          mDark ? QColor(6, 59, 34, 225) : QColor(220, 252, 231, 235),
                          mDark ? QColor("#86efac") : QColor("#15803d"),
                          mDark ? QColor("#22c55e") : QColor("#4ade80"));
            return;
        }

        if (mMode == Mode::OverlayDiff && !mBeforePix.isNull()) {
            ensureDiffPixmap();
            p.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
            p.setPen(QPen(sheetBorder, 1.0));
            p.drawRect(target.adjusted(-1, -1, 0, 0));
            p.drawPixmap(target, mDiffPix, QRectF(mDiffPix.rect()));
            drawBadgePill(QPointF(10, 10),
                          QObject::tr("● Красный — удалено (Было)    ● Зелёный — добавлено (Станет)"),
                          mDark ? QColor(22, 27, 34, 230) : QColor(255, 255, 255, 238),
                          mDark ? QColor("#e2e8f0") : QColor("#1e293b"),
                          mDark ? QColor("#3b82f6") : QColor("#94a3b8"));
            return;
        }

        // SingleAfter (or A/B blink holding Before)
        const bool showBefore = (mShowingBeforeBlink && !mBeforePix.isNull());
        const QPixmap &pix = showBefore ? mBeforePix : mAfterPix;
        p.setRenderHint(QPainter::SmoothPixmapTransform, smooth);
        p.setPen(QPen(sheetBorder, 1.0));
        p.drawRect(target.adjusted(-1, -1, 0, 0));
        p.drawPixmap(target, pix, QRectF(pix.rect()));

        if (!mBeforePix.isNull()) {
            if (showBefore) {
                drawBadgePill(QPointF(10, 10), QObject::tr("БЫЛО (текущая версия в Базе проектов)"),
                              mDark ? QColor("#3b1d1d") : QColor("#fee2e2"),
                              mDark ? QColor("#fca5a5") : QColor("#b91c1c"),
                              mDark ? QColor("#ef4444") : QColor("#f87171"));
            } else {
                drawBadgePill(QPointF(10, 10), QObject::tr("СТАНЕТ (новый черновик)"),
                              mDark ? QColor("#063b22") : QColor("#dcfce7"),
                              mDark ? QColor("#86efac") : QColor("#15803d"),
                              mDark ? QColor("#22c55e") : QColor("#4ade80"));
            }
        }
    }

    void showEvent(QShowEvent *event) override
    {
        QWidget::showEvent(event);
        if (mFitMode && !mAfterPix.isNull()) {
            fitToWindow();
            QTimer::singleShot(0, this, [this]() {
                if (mFitMode && !mAfterPix.isNull()) fitToWindow();
            });
        }
    }

    void resizeEvent(QResizeEvent *event) override
    {
        QWidget::resizeEvent(event);
        if (mFitMode && !mAfterPix.isNull()) {
            fitToWindow();
        }
    }

    void wheelEvent(QWheelEvent *event) override
    {
        if (mAfterPix.isNull()) return;
        const int delta = event->angleDelta().y();
        if (delta == 0) return;
        const double factor = std::pow(1.18, double(delta) / 120.0);
        const QRect vp = viewportForPoint(event->position().toPoint());
        setScaleAnchored(mScale * factor, event->position(), vp);
        event->accept();
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && mMode == Mode::Curtain && !mBeforePix.isNull()) {
            const int splitX = qBound(16, int(std::round(width() * mCurtainRatio)), width() - 16);
            if (qAbs(int(event->position().x()) - splitX) <= 15) {
                mDraggingCurtain = true;
                setCursor(Qt::SplitHCursor);
                event->accept();
                return;
            }
        }
        if (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton) {
            mDraggingPan = true;
            mLastMousePos = event->position();
            setCursor(Qt::ClosedHandCursor);
            event->accept();
        }
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (mDraggingCurtain) {
            mCurtainRatio = qBound(0.04, event->position().x() / qMax(1.0, double(width())), 0.96);
            update();
            event->accept();
            return;
        }
        if (mDraggingPan) {
            const QPointF delta = event->position() - mLastMousePos;
            mLastMousePos = event->position();
            mOffset += delta;
            mFitMode = false;
            update();
            event->accept();
            return;
        }
        if (mMode == Mode::Curtain && !mBeforePix.isNull()) {
            const int splitX = qBound(16, int(std::round(width() * mCurtainRatio)), width() - 16);
            setCursor(qAbs(int(event->position().x()) - splitX) <= 15 ? Qt::SplitHCursor : Qt::OpenHandCursor);
        } else {
            setCursor(Qt::OpenHandCursor);
        }
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (mDraggingCurtain && event->button() == Qt::LeftButton) {
            mDraggingCurtain = false;
            setCursor(Qt::SplitHCursor);
            event->accept();
            return;
        }
        if (mDraggingPan && (event->button() == Qt::LeftButton || event->button() == Qt::MiddleButton)) {
            mDraggingPan = false;
            setCursor(Qt::OpenHandCursor);
            event->accept();
        }
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override
    {
        if (event->button() == Qt::LeftButton && !mAfterPix.isNull()) {
            if (std::abs(mScale - 1.0) < 0.08) {
                fitToWindow();
            } else {
                const QRect vp = viewportForPoint(event->position().toPoint());
                setScaleAnchored(1.0, event->position(), vp);
            }
            event->accept();
        }
    }

private:
    QRect activePrimaryViewport() const
    {
        if (mMode == Mode::SideBySide && !mBeforePix.isNull()) {
            return QRect(0, 0, qMax(10, width() / 2 - 1), height());
        }
        return rect();
    }

    QRect viewportForPoint(const QPoint &pt) const
    {
        if (mMode == Mode::SideBySide && !mBeforePix.isNull()) {
            const int midX = width() / 2;
            if (pt.x() >= midX) return QRect(midX + 1, 0, width() - midX - 1, height());
            return QRect(0, 0, midX - 1, height());
        }
        return rect();
    }

    void setScaleAnchored(double newScale, const QPointF &globalWidgetPos, const QRect &vp)
    {
        if (mAfterPix.isNull()) return;
        newScale = qBound(0.06, newScale, 16.0);
        const QPointF localPos(globalWidgetPos.x() - vp.left(), globalWidgetPos.y() - vp.top());
        const QPointF imgPos = (localPos - mOffset) / mScale;
        mScale = newScale;
        mOffset = localPos - imgPos * mScale;
        mFitMode = false;
        update();
        if (onZoomChanged) onZoomChanged(mScale);
    }

    void ensureDiffPixmap()
    {
        if (mDiffComputed || mAfterImg.isNull()) return;
        mDiffComputed = true;
        const QImage diffImg = computeVisualDiffOverlay(mBeforeImg, mAfterImg, mDark);
        mDiffPix = diffImg.isNull() ? mAfterPix : QPixmap::fromImage(diffImg);
    }

    bool mDark = false;
    Mode mMode = Mode::SingleAfter;
    QString mBeforePath;
    QString mAfterPath;
    QImage mBeforeImg;
    QImage mAfterImg;
    QPixmap mBeforePix;
    QPixmap mAfterPix;
    QPixmap mDiffPix;
    bool mDiffComputed = false;

    double mScale = 1.0;
    QPointF mOffset;
    double mCurtainRatio = 0.5;
    bool mFitMode = true;
    bool mDraggingPan = false;
    bool mDraggingCurtain = false;
    bool mShowingBeforeBlink = false;
    QPointF mLastMousePos;
};

// ============================================================================
// AiPlanActionCardWidget — Interactive rounded staged action row card
// ============================================================================
class AiPlanActionCardWidget : public QWidget
{
public:
    explicit AiPlanActionCardWidget(int index,
                                    const AiStagedAction &act,
                                    bool isSelectedRow,
                                    bool dark,
                                    bool canEdit,
                                    QWidget *parent = nullptr)
        : QWidget(parent)
        , mIndex(index)
        , mDark(dark)
        , mSelectedRow(isSelectedRow)
    {
        setAttribute(Qt::WA_Hover, true);
        setMouseTracking(true);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);

        auto *root = new QHBoxLayout(this);
        root->setContentsMargins(9, 6, 7, 6);
        root->setSpacing(7);

        mCheck = new QCheckBox(this);
        mCheck->setChecked(act.selected);
        mCheck->setCursor(Qt::PointingHandCursor);
        mCheck->setFocusPolicy(Qt::NoFocus);
        mCheck->setToolTip(QObject::tr("Включить или исключить это действие при утверждении плана"));
        root->addWidget(mCheck, 0, Qt::AlignVCenter);

        const ActionBadgeInfo bi = classifyStagedActionBadge(act, dark);
        mBadge = new QLabel(bi.glyph, this);
        mBadge->setFixedSize(24, 24);
        mBadge->setAlignment(Qt::AlignCenter);
        mBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        mBadge->setStyleSheet(QStringLiteral(
            "QLabel { border: none; background-color: %1; color: %2; border-radius: 6px; font-size: 10pt; }")
            .arg(bi.badgeBg, bi.badgeFg));
        root->addWidget(mBadge, 0, Qt::AlignVCenter);

        auto *textCol = new QWidget(this);
        textCol->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        textCol->setStyleSheet(QStringLiteral("background:transparent; border:none;"));
        auto *tl = new QVBoxLayout(textCol);
        tl->setContentsMargins(0, 0, 0, 0);
        tl->setSpacing(2);

        mTitleStr = QStringLiteral("#%1  %2").arg(index + 1).arg(act.summary);
        mSubStr = bi.shortMeta;

        mTitleLabel = new QLabel(textCol);
        mTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        mTitleLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        mTitleLabel->installEventFilter(this);

        mSubLabel = new QLabel(textCol);
        mSubLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        mSubLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        mSubLabel->installEventFilter(this);

        tl->addWidget(mTitleLabel);
        tl->addWidget(mSubLabel);
        root->addWidget(textCol, 1);

        auto makeMicroBtn = [this](const QString &glyph, const QString &tip) {
            auto *b = new QToolButton(this);
            b->setText(glyph);
            b->setToolTip(tip);
            b->setAutoRaise(false);
            b->setCursor(Qt::PointingHandCursor);
            b->setFixedSize(22, 22);
            b->setFocusPolicy(Qt::NoFocus);
            return b;
        };

        mEditBtn = makeMicroBtn(QStringLiteral("✎"), QObject::tr("Быстро изменить параметры (шифр, ветку дерева, лист, версию)"));
        mEditBtn->setVisible(canEdit);
        mOpenBtn = makeMicroBtn(QStringLiteral("↗"), QObject::tr("Открыть локальный файл во внешнем приложении"));
        mOpenBtn->setVisible(!act.previewFilePath.isEmpty() && QFileInfo::exists(act.previewFilePath));
        mRemoveBtn = makeMicroBtn(QStringLiteral("×"), QObject::tr("Убрать это действие из плана"));

        auto *btnLay = new QHBoxLayout();
        btnLay->setContentsMargins(0, 0, 0, 0);
        btnLay->setSpacing(3);
        btnLay->addWidget(mEditBtn);
        btnLay->addWidget(mOpenBtn);
        btnLay->addWidget(mRemoveBtn);
        root->addLayout(btnLay, 0);

        setToolTip(QStringLiteral("%1\n%2").arg(mTitleStr, mSubStr));

        connect(mCheck, &QCheckBox::toggled, this, [this](bool checked) {
            refreshVisualState();
            if (onCheckToggled) onCheckToggled(mIndex, checked);
        });
        connect(mEditBtn, &QToolButton::clicked, this, [this]() {
            if (onEditClicked) onEditClicked(mIndex);
        });
        connect(mOpenBtn, &QToolButton::clicked, this, [this]() {
            if (onOpenClicked) onOpenClicked(mIndex);
        });
        connect(mRemoveBtn, &QToolButton::clicked, this, [this]() {
            if (onRemoveClicked) onRemoveClicked(mIndex);
        });

        refreshVisualState();
        refreshElidedTexts();
    }

    void setCheckedSilent(bool checked)
    {
        mCheck->blockSignals(true);
        mCheck->setChecked(checked);
        mCheck->blockSignals(false);
        refreshVisualState();
    }

    bool isChecked() const { return mCheck && mCheck->isChecked(); }

    void setSelectedRow(bool sel)
    {
        if (mSelectedRow == sel) return;
        mSelectedRow = sel;
        refreshVisualState();
        update();
    }

    std::function<void(int)> onRowActivated;
    std::function<void(int, bool)> onCheckToggled;
    std::function<void(int)> onEditClicked;
    std::function<void(int)> onOpenClicked;
    std::function<void(int)> onRemoveClicked;

protected:
    void enterEvent(QEnterEvent *e) override
    {
        mHovered = true;
        refreshVisualState();
        update();
        QWidget::enterEvent(e);
    }

    void leaveEvent(QEvent *e) override
    {
        mHovered = false;
        mPressed = false;
        refreshVisualState();
        update();
        QWidget::leaveEvent(e);
    }

    void mousePressEvent(QMouseEvent *e) override
    {
        if (e && e->button() == Qt::LeftButton) {
            mPressed = true;
            update();
            e->accept();
            return;
        }
        QWidget::mousePressEvent(e);
    }

    void mouseReleaseEvent(QMouseEvent *e) override
    {
        if (mPressed && e && e->button() == Qt::LeftButton) {
            const bool inside = rect().contains(e->pos());
            mPressed = false;
            update();
            e->accept();
            if (inside && onRowActivated) onRowActivated(mIndex);
            return;
        }
        QWidget::mouseReleaseEvent(e);
    }

    bool eventFilter(QObject *watched, QEvent *e) override
    {
        if (e && e->type() == QEvent::Resize && (watched == mTitleLabel || watched == mSubLabel)) {
            refreshElidedTexts();
        }
        return QWidget::eventFilter(watched, e);
    }

    void resizeEvent(QResizeEvent *e) override
    {
        QWidget::resizeEvent(e);
        refreshElidedTexts();
    }

    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF card = QRectF(rect()).adjusted(1.0, 1.0, -1.0, -1.0);
        constexpr qreal kR = 6.0;

        QColor bg, bd, leftBar;
        qreal bw = 1.0;
        bool hasBar = false;

        if (mPressed) {
            bg = mDark ? QColor("#172554") : QColor("#dbeafe");
            bd = mDark ? QColor("#60a5fa") : QColor("#2563eb");
            bw = 1.4;
            hasBar = true;
            leftBar = mDark ? QColor("#93c5fd") : QColor("#1d4ed8");
        } else if (mSelectedRow) {
            bg = mHovered ? (mDark ? QColor("#233b5e") : QColor("#dbeafe"))
                          : (mDark ? QColor("#1c2f4a") : QColor("#e8f1fd"));
            bd = mHovered ? (mDark ? QColor("#60a5fa") : QColor("#2563eb"))
                          : (mDark ? QColor("#3b82f6") : QColor("#60a5fa"));
            bw = 1.3;
            hasBar = true;
            leftBar = mDark ? QColor("#60a5fa") : QColor("#2563eb");
        } else if (mHovered) {
            bg = mDark ? QColor("#222d3d") : QColor("#eff6ff");
            bd = mDark ? QColor("#3b82f6") : QColor("#60a5fa");
            bw = 1.2;
            hasBar = true;
            leftBar = mDark ? QColor("#60a5fa") : QColor("#3b82f6");
        } else {
            bg = mDark ? QColor("#181e27") : QColor("#ffffff");
            bd = mDark ? QColor("#28303d") : QColor("#e2e8f0");
        }

        QPainterPath path;
        path.addRoundedRect(card, kR, kR);
        p.fillPath(path, bg);

        if (hasBar) {
            p.save();
            p.setClipPath(path);
            QPainterPath bp;
            bp.addRoundedRect(QRectF(card.left(), card.top() + 5.0, 3.2, card.height() - 10.0), 1.5, 1.5);
            p.fillPath(bp, leftBar);
            p.restore();
        }

        p.setPen(QPen(bd, bw));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(card, kR, kR);
    }

private:
    void refreshElidedTexts()
    {
        const int visBtns = (mEditBtn && mEditBtn->isVisible() ? 1 : 0)
                          + (mOpenBtn && mOpenBtn->isVisible() ? 1 : 0)
                          + (mRemoveBtn && mRemoveBtn->isVisible() ? 1 : 0);
        const int fixedOverhead = 9 + 20 + 7 + 24 + 7 + 7 + (visBtns * 25) + 7 + 4;
        const int rowAvail = width() - fixedOverhead;

        QFont tf = mTitleLabel->font();
        tf.setPointSizeF(8.5);
        tf.setBold(mSelectedRow);
        const int availT = qMax(80, qMax(mTitleLabel->width(), rowAvail));
        mTitleLabel->setText(QFontMetrics(tf).elidedText(mTitleStr, Qt::ElideRight, availT));

        QFont sf = mSubLabel->font();
        sf.setPointSize(8);
        const int availS = qMax(80, qMax(mSubLabel->width(), rowAvail));
        mSubLabel->setText(QFontMetrics(sf).elidedText(mSubStr, Qt::ElideRight, availS));
    }

    void refreshVisualState()
    {
        const bool checked = mCheck->isChecked();
        const bool prominent = mHovered || mSelectedRow;

        QString titleCol;
        if (!checked) {
            titleCol = mDark ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8");
        } else if (mHovered) {
            titleCol = mDark ? QStringLiteral("#ffffff") : QStringLiteral("#1d4ed8");
        } else if (mSelectedRow) {
            titleCol = mDark ? QStringLiteral("#f8fafc") : QStringLiteral("#1e3a8a");
        } else {
            titleCol = mDark ? QStringLiteral("#e2e8f0") : QStringLiteral("#1e293b");
        }
        const QString subCol = !checked
            ? (mDark ? QStringLiteral("#475569") : QStringLiteral("#cbd5e1"))
            : (prominent ? (mDark ? QStringLiteral("#cbd5e1") : QStringLiteral("#334155"))
                         : (mDark ? QStringLiteral("#8b98a9") : QStringLiteral("#64748b")));

        mTitleLabel->setStyleSheet(QStringLiteral(
            "border:none; background:transparent; color:%1; font-size:8.5pt; font-weight:%2; %3")
            .arg(titleCol,
                 mSelectedRow ? QStringLiteral("bold") : QStringLiteral("normal"),
                 checked ? QString() : QStringLiteral("text-decoration:line-through;")));
        mSubLabel->setStyleSheet(QStringLiteral("border:none; background:transparent; color:%1; font-size:8pt;").arg(subCol));

        const QString baseBg = prominent
            ? (mDark ? QStringLiteral("#172030") : QStringLiteral("#ffffff"))
            : QStringLiteral("transparent");
        const QString baseBd = prominent
            ? (mDark ? QStringLiteral("1px solid #3b4c63") : QStringLiteral("1px solid #bfdbfe"))
            : QStringLiteral("1px solid transparent");
        const QString actCol = prominent
            ? (mDark ? QStringLiteral("#dbeafe") : QStringLiteral("#2563eb"))
            : (mDark ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8"));
        const QString delCol = prominent
            ? (mDark ? QStringLiteral("#fca5a5") : QStringLiteral("#dc2626"))
            : (mDark ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8"));

        const QString blueBtnCss = QStringLiteral(
            "QToolButton { background-color:%1; border:%2; color:%3; border-radius:5px; font-size:9.5pt; padding:0px; }"
            "QToolButton:hover { background-color:#2563eb; border:1px solid %4; color:#ffffff; }"
            "QToolButton:pressed { background-color:#1e40af; padding-top:1px; }")
            .arg(baseBg, baseBd, actCol, mDark ? QStringLiteral("#60a5fa") : QStringLiteral("#1d4ed8"));
        mEditBtn->setStyleSheet(blueBtnCss);
        mOpenBtn->setStyleSheet(blueBtnCss);

        mRemoveBtn->setStyleSheet(QStringLiteral(
            "QToolButton { background-color:%1; border:%2; color:%3; border-radius:5px; font-size:11pt; font-weight:bold; padding:0px; }"
            "QToolButton:hover { background-color:#dc2626; border:1px solid %4; color:#ffffff; }"
            "QToolButton:pressed { background-color:#991b1b; padding-top:1px; }")
            .arg(baseBg, baseBd, delCol, mDark ? QStringLiteral("#f87171") : QStringLiteral("#b91c1c")));
    }

    int mIndex = 0;
    bool mDark = false;
    bool mSelectedRow = false;
    bool mHovered = false;
    bool mPressed = false;
    QString mTitleStr;
    QString mSubStr;

    QCheckBox *mCheck = nullptr;
    QLabel *mBadge = nullptr;
    QLabel *mTitleLabel = nullptr;
    QLabel *mSubLabel = nullptr;
    QToolButton *mEditBtn = nullptr;
    QToolButton *mOpenBtn = nullptr;
    QToolButton *mRemoveBtn = nullptr;
};

// ============================================================================
// AiPlanReviewDialog
// ============================================================================
AiPlanReviewDialog::AiPlanReviewDialog(QList<AiStagedAction> *stagedActions,
                                       bool darkTheme,
                                       QWidget *parent,
                                       AiAgentService *service)
    : QDialog(parent)
    , mActions(stagedActions)
    , mService(service)
    , mDarkTheme(darkTheme)
    , mTempDir(new QTemporaryDir())
{
    setObjectName(QStringLiteral("aiPlanReviewDialog"));
    setWindowTitle(tr("Ревью и утверждение плана изменений (до сохранения в Базе проектов)"));
    setWindowFlags(windowFlags() | Qt::WindowMaximizeButtonHint);

    QSize targetSz(1080, 720);
    if (QScreen *scr = parent ? parent->screen() : QGuiApplication::primaryScreen()) {
        const QRect av = scr->availableGeometry();
        targetSz = QSize(qMin(targetSz.width(), int(av.width() * 0.90)),
                         qMin(targetSz.height(), int(av.height() * 0.88)));
    }
    resize(targetSz);
    setMinimumSize(780, 540);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    // ── 1. Top Header Banner ──
    auto *headerCard = new QFrame(this);
    headerCard->setObjectName(QStringLiteral("aiPlanHeaderCard"));
    headerCard->setFrameShape(QFrame::NoFrame);
    auto *hdrRow = new QHBoxLayout(headerCard);
    hdrRow->setContentsMargins(10, 7, 10, 7);
    hdrRow->setSpacing(8);

    auto *hdrTitle = new QLabel(
        tr("<b>📝 Проверка черновика плана</b> — проверьте визуальные изменения и отметьте пункты для сохранения в Базе проектов"),
        headerCard);
    hdrTitle->setWordWrap(true);

    mSelectionCountBadge = new QLabel(headerCard);
    mSelectionCountBadge->setObjectName(QStringLiteral("aiPlanCountBadge"));

    auto *selAllBtn = new QPushButton(tr("✓ Выбрать все"), headerCard);
    selAllBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    selAllBtn->setCursor(Qt::PointingHandCursor);
    selAllBtn->setFixedHeight(25);

    auto *selNoneBtn = new QPushButton(tr("☐ Снять все"), headerCard);
    selNoneBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    selNoneBtn->setCursor(Qt::PointingHandCursor);
    selNoneBtn->setFixedHeight(25);

    hdrRow->addWidget(hdrTitle, 1);
    hdrRow->addWidget(mSelectionCountBadge, 0);
    hdrRow->addWidget(selAllBtn, 0);
    hdrRow->addWidget(selNoneBtn, 0);
    root->addWidget(headerCard, 0);

    // ── 2. Horizontal Master–Detail Splitter (Left Action Queue | Right Interactive Inspector) ──
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    // Left Pane: Interactive Staged Action Cards
    auto *leftCard = new QFrame(splitter);
    leftCard->setObjectName(QStringLiteral("aiPlanPaneCard"));
    leftCard->setFrameShape(QFrame::NoFrame);
    leftCard->setMinimumWidth(285);
    auto *leftLay = new QVBoxLayout(leftCard);
    leftLay->setContentsMargins(6, 6, 6, 6);
    leftLay->setSpacing(4);

    auto *leftHeader = new QLabel(tr("<b>Очередь действий плана</b>"), leftCard);
    leftHeader->setStyleSheet(QStringLiteral("border:none; background:transparent; padding: 1px 3px; font-size: 8.5pt;"));
    leftLay->addWidget(leftHeader, 0);

    mListWidget = new QListWidget(leftCard);
    mListWidget->setObjectName(QStringLiteral("aiPlanActionsList"));
    mListWidget->setFrameShape(QFrame::NoFrame);
    mListWidget->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mListWidget->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    mListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    mListWidget->setSpacing(3);
    leftLay->addWidget(mListWidget, 1);
    splitter->addWidget(leftCard);

    // Right Pane: Selected Action Header + Tabbed Visual Compare / Diff Table / JSON
    auto *rightCard = new QFrame(splitter);
    rightCard->setObjectName(QStringLiteral("aiPlanPaneCard"));
    rightCard->setFrameShape(QFrame::NoFrame);
    auto *rightLay = new QVBoxLayout(rightCard);
    rightLay->setContentsMargins(8, 7, 8, 8);
    rightLay->setSpacing(6);

    // Selected action summary & quick tool buttons
    auto *detailHdr = new QHBoxLayout();
    detailHdr->setContentsMargins(0, 0, 0, 0);
    detailHdr->setSpacing(5);

    auto *detailTextCol = new QVBoxLayout();
    detailTextCol->setContentsMargins(0, 0, 0, 0);
    detailTextCol->setSpacing(1);
    mDetailTitleLabel = new QLabel(rightCard);
    mDetailTitleLabel->setWordWrap(true);
    mDetailMetaLabel = new QLabel(rightCard);
    mDetailMetaLabel->setWordWrap(true);
    detailTextCol->addWidget(mDetailTitleLabel);
    detailTextCol->addWidget(mDetailMetaLabel);
    detailHdr->addLayout(detailTextCol, 1);

    mEditParamsBtn = new QPushButton(tr("✎ Параметры"), rightCard);
    mEditParamsBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mEditParamsBtn->setCursor(Qt::PointingHandCursor);
    mEditParamsBtn->setFixedHeight(25);
    mEditParamsBtn->setToolTip(tr("Отредактировать ветку дерева, шифр, лист, версию или поля задания прямо здесь — без обращения к ИИ"));

    mFullscreenBtn = new QPushButton(tr("🔍 Весь экран"), rightCard);
    mFullscreenBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mFullscreenBtn->setCursor(Qt::PointingHandCursor);
    mFullscreenBtn->setFixedHeight(25);
    mFullscreenBtn->setToolTip(tr("Открыть превью листов и сравнение в полноэкранном просмотрщике (Lightbox)"));

    mOpenFileBtn = new QPushButton(tr("↗ Открыть"), rightCard);
    mOpenFileBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mOpenFileBtn->setCursor(Qt::PointingHandCursor);
    mOpenFileBtn->setFixedHeight(25);
    mOpenFileBtn->setToolTip(tr("Открыть локальный черновик файла во внешнем приложении"));

    mRevealFileBtn = new QPushButton(tr("📁 В папке"), rightCard);
    mRevealFileBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mRevealFileBtn->setCursor(Qt::PointingHandCursor);
    mRevealFileBtn->setFixedHeight(25);
    mRevealFileBtn->setToolTip(tr("Показать черновик файла в Проводнике Windows"));

    detailHdr->addWidget(mEditParamsBtn, 0, Qt::AlignTop);
    detailHdr->addWidget(mFullscreenBtn, 0, Qt::AlignTop);
    detailHdr->addWidget(mOpenFileBtn, 0, Qt::AlignTop);
    detailHdr->addWidget(mRevealFileBtn, 0, Qt::AlignTop);
    rightLay->addLayout(detailHdr, 0);

    mDetailsTabs = new QTabWidget(rightCard);
    mDetailsTabs->setObjectName(QStringLiteral("aiPlanDetailsTabs"));

    // ── Tab 0: Interactive Visual Preview & Compare Studio ──
    mPreviewStack = new QStackedWidget(mDetailsTabs);

    // Page 0 of mPreviewStack: Interactive Zoom/Pan/Compare Canvas (DWG, DXF, PDF, PNG/JPG)
    mCanvasContainer = new QWidget(mPreviewStack);
    auto *canvasLay = new QVBoxLayout(mCanvasContainer);
    canvasLay->setContentsMargins(4, 5, 4, 4);
    canvasLay->setSpacing(5);

    auto *canvasToolbar = new QHBoxLayout();
    canvasToolbar->setContentsMargins(0, 0, 0, 0);
    canvasToolbar->setSpacing(4);

    // Compare modes group (shown automatically when Before & After both exist!)
    mCompareModeGroup = new QWidget(mCanvasContainer);
    auto *cmpLay = new QHBoxLayout(mCompareModeGroup);
    cmpLay->setContentsMargins(0, 0, 0, 0);
    cmpLay->setSpacing(3);

    auto makeModePill = [this](const QString &label, const QString &tip) {
        auto *b = new QPushButton(label, mCompareModeGroup);
        b->setObjectName(QStringLiteral("aiComparePill"));
        b->setCheckable(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(23);
        b->setToolTip(tip);
        return b;
    };

    mModeCurtainBtn = makeModePill(tr("⟷ Шторка"), tr("Интерактивная вертикальная шторка: слева БЫЛО (в Базе), справа СТАНЕТ (потяните разделитель мышью)"));
    mModeOverlayBtn = makeModePill(tr("🎨 Наложение"), tr("Цветовое наложение отличий: красным — что удалено (Было), зелёным — что добавлено (Станет)"));
    mModeSideBySideBtn = makeModePill(tr("▥ Рядом"), tr("Два синхронных окна рядом (Было слева, Станет справа) с общим зумом и перемещением"));
    mModeAfterOnlyBtn = makeModePill(tr("👁 Станет"), tr("Показать только новый черновик"));

    mBlinkBeforeBtn = new QPushButton(tr("⇄ Зажать: Было"), mCompareModeGroup);
    mBlinkBeforeBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mBlinkBeforeBtn->setCursor(Qt::PointingHandCursor);
    mBlinkBeforeBtn->setFixedHeight(23);
    mBlinkBeforeBtn->setToolTip(tr("Удерживайте кнопку нажатой, чтобы мгновенно мигнуть между «Станет» и «Было» на том же месте листа"));

    cmpLay->addWidget(mModeCurtainBtn);
    cmpLay->addWidget(mModeOverlayBtn);
    cmpLay->addWidget(mModeSideBySideBtn);
    cmpLay->addWidget(mModeAfterOnlyBtn);
    cmpLay->addWidget(mBlinkBeforeBtn);
    canvasToolbar->addWidget(mCompareModeGroup, 0);

    // Sheet / page selector
    mPrevSheetBtn = new QToolButton(mCanvasContainer);
    mPrevSheetBtn->setObjectName(QStringLiteral("aiPlanIconBtn"));
    mPrevSheetBtn->setText(QStringLiteral("◀"));
    mPrevSheetBtn->setCursor(Qt::PointingHandCursor);
    mPrevSheetBtn->setFixedSize(23, 23);
    mPrevSheetBtn->setToolTip(tr("Предыдущий лист / страница"));

    mSheetCombo = new AiPlanCleanComboBox(mDarkTheme, mCanvasContainer);
    mSheetCombo->setFixedHeight(23);
    mSheetCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mSheetCombo->setMinimumContentsLength(10);

    mNextSheetBtn = new QToolButton(mCanvasContainer);
    mNextSheetBtn->setObjectName(QStringLiteral("aiPlanIconBtn"));
    mNextSheetBtn->setText(QStringLiteral("▶"));
    mNextSheetBtn->setCursor(Qt::PointingHandCursor);
    mNextSheetBtn->setFixedSize(23, 23);
    mNextSheetBtn->setToolTip(tr("Следующий лист / страница"));

    canvasToolbar->addWidget(mPrevSheetBtn, 0);
    canvasToolbar->addWidget(mSheetCombo, 1);
    canvasToolbar->addWidget(mNextSheetBtn, 0);
    canvasToolbar->addStretch(1);

    // Zoom controls
    auto *zoomOutBtn = new QToolButton(mCanvasContainer);
    zoomOutBtn->setObjectName(QStringLiteral("aiPlanIconBtn"));
    zoomOutBtn->setText(QStringLiteral("−"));
    zoomOutBtn->setCursor(Qt::PointingHandCursor);
    zoomOutBtn->setFixedSize(23, 23);
    zoomOutBtn->setToolTip(tr("Отдалить"));

    mZoomLabel = new QLabel(QStringLiteral("100%"), mCanvasContainer);
    mZoomLabel->setAlignment(Qt::AlignCenter);
    mZoomLabel->setFixedWidth(44);
    mZoomLabel->setStyleSheet(QStringLiteral("font-size: 8pt; color: #64748b; border:none; background:transparent;"));

    auto *zoomInBtn = new QToolButton(mCanvasContainer);
    zoomInBtn->setObjectName(QStringLiteral("aiPlanIconBtn"));
    zoomInBtn->setText(QStringLiteral("+"));
    zoomInBtn->setCursor(Qt::PointingHandCursor);
    zoomInBtn->setFixedSize(23, 23);
    zoomInBtn->setToolTip(tr("Приблизить (также работает колёсико мыши к курсору)"));

    auto *zoomFitBtn = new QPushButton(tr("Вписать"), mCanvasContainer);
    zoomFitBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    zoomFitBtn->setCursor(Qt::PointingHandCursor);
    zoomFitBtn->setFixedHeight(23);
    zoomFitBtn->setToolTip(tr("Вписать лист целиком в окно (двойной клик по холсту — 100% / Вписать)"));

    auto *zoom100Btn = new QPushButton(QStringLiteral("1:1"), mCanvasContainer);
    zoom100Btn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    zoom100Btn->setCursor(Qt::PointingHandCursor);
    zoom100Btn->setFixedHeight(23);
    zoom100Btn->setToolTip(tr("Масштаб 100% (1:1 пиксель в пиксель)"));

    canvasToolbar->addWidget(zoomOutBtn, 0);
    canvasToolbar->addWidget(mZoomLabel, 0);
    canvasToolbar->addWidget(zoomInBtn, 0);
    canvasToolbar->addWidget(zoomFitBtn, 0);
    canvasToolbar->addWidget(zoom100Btn, 0);
    canvasLay->addLayout(canvasToolbar, 0);

    mCompareCanvas = new AiPlanVisualCompareCanvas(mDarkTheme, mCanvasContainer);
    mCompareCanvas->onZoomChanged = [this](double sc) {
        if (mZoomLabel) mZoomLabel->setText(QStringLiteral("%1%").arg(qRound(sc * 100.0)));
    };
    canvasLay->addWidget(mCompareCanvas, 1);
    mPreviewStack->addWidget(mCanvasContainer);

    // Page 1 of mPreviewStack: Rich Document / Diff HTML Viewer (Word Side-by-Side Diff, Excel Tables, Markdown)
    mFilePreviewView = new QTextBrowser(mPreviewStack);
    mFilePreviewView->setFrameShape(QFrame::NoFrame);
    mFilePreviewView->setOpenExternalLinks(false);
    mFilePreviewView->setOpenLinks(false);
    mFilePreviewView->setReadOnly(true);
    connect(mFilePreviewView, &QTextBrowser::anchorClicked, this, [this](const QUrl &url) {
        if (url.scheme() == QLatin1String("vproject-ai") && url.host() == QLatin1String("preview-img")) {
            QString p = url.path();
            if (p.startsWith(QChar('/'))) p.remove(0, 1);
            const int idx = p.toInt();
            if (idx >= 0 && idx < mPreviewGalleryImages.size()) {
                QList<AiGalleryImage> gal;
                for (const auto &pair : mPreviewGalleryImages) {
                    gal.append(AiGalleryImage{pair.first, pair.second, QString()});
                }
                AiImageViewerDialog dlg(gal, idx, mDarkTheme, this);
                dlg.exec();
                return;
            }
        }
        emit linkActivated(url);
    });
    mPreviewStack->addWidget(mFilePreviewView);

    mDetailsTabs->addTab(mPreviewStack, tr("👁 Визуальное превью и сравнение"));

    // ── Tab 1: Structured Before -> After Fields Table ──
    mDiffTable = new QTableWidget(0, 3, mDetailsTabs);
    mDiffTable->setObjectName(QStringLiteral("aiPlanDiffTable"));
    mDiffTable->setFrameShape(QFrame::NoFrame);
    mDiffTable->setHorizontalHeaderLabels({tr("Поле / объект"), tr("Было (в Базе проектов)"), tr("Станет (по плану)")});
    mDiffTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mDiffTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mDiffTable->setWordWrap(true);
    mDiffTable->setShowGrid(true);
    mDiffTable->verticalHeader()->setVisible(false);
    mDiffTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    mDiffTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    mDiffTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    mDetailsTabs->addTab(mDiffTable, tr("⇄ Карточка: Было → Станет"));

    // ── Tab 2: Technical JSON Parameters ──
    auto *jsonPage = new QWidget(mDetailsTabs);
    auto *jsonLay = new QVBoxLayout(jsonPage);
    jsonLay->setContentsMargins(4, 5, 4, 4);
    jsonLay->setSpacing(4);
    auto *jsonTopRow = new QHBoxLayout();
    jsonTopRow->addStretch(1);
    auto *copyJsonBtn = new QPushButton(tr("📋 Копировать JSON"), jsonPage);
    copyJsonBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    copyJsonBtn->setCursor(Qt::PointingHandCursor);
    copyJsonBtn->setFixedHeight(23);
    jsonTopRow->addWidget(copyJsonBtn, 0);
    jsonLay->addLayout(jsonTopRow);
    mJsonView = new QPlainTextEdit(jsonPage);
    mJsonView->setFrameShape(QFrame::NoFrame);
    mJsonView->setReadOnly(true);
    jsonLay->addWidget(mJsonView, 1);
    connect(copyJsonBtn, &QPushButton::clicked, this, [this]() {
        if (mJsonView) QApplication::clipboard()->setText(mJsonView->toPlainText());
    });
    mDetailsTabs->addTab(jsonPage, tr("{ } Параметры JSON"));

    rightLay->addWidget(mDetailsTabs, 1);
    splitter->addWidget(rightCard);
    splitter->setStretchFactor(0, 34);
    splitter->setStretchFactor(1, 66);
    splitter->setSizes({355, 705});
    root->addWidget(splitter, 1);

    // ── 3. Revision Feedback Card Row ──
    auto *revCard = new QFrame(this);
    revCard->setObjectName(QStringLiteral("aiPlanFooterCard"));
    revCard->setFrameShape(QFrame::NoFrame);
    auto *revLay = new QHBoxLayout(revCard);
    revLay->setContentsMargins(8, 6, 8, 6);
    revLay->setSpacing(6);

    mFeedbackEdit = new QLineEdit(revCard);
    mFeedbackEdit->setObjectName(QStringLiteral("aiPlanFeedbackEdit"));
    mFeedbackEdit->setFixedHeight(27);
    mFeedbackEdit->setPlaceholderText(tr("💬 Замечание ИИ на доработку (необязательно — напр.: «для листа 2 смени шифр и масштаб»)..."));

    auto *reviseBtn = new QPushButton(tr("↩ На доработку ИИ"), revCard);
    reviseBtn->setObjectName(QStringLiteral("aiPlanReviseBtn"));
    reviseBtn->setCursor(Qt::PointingHandCursor);
    reviseBtn->setFixedHeight(27);
    reviseBtn->setToolTip(tr("Вернуть агенту замечание и список снятых галочек на переделку (без сохранения в Базе проектов)"));

    revLay->addWidget(mFeedbackEdit, 1);
    revLay->addWidget(reviseBtn, 0);
    root->addWidget(revCard, 0);

    // ── 4. Primary Decision Bar ──
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(8);

    auto *discardAllBtn = new QPushButton(tr("✕ Отклонить весь план"), this);
    discardAllBtn->setObjectName(QStringLiteral("aiPlanDangerBtn"));
    discardAllBtn->setCursor(Qt::PointingHandCursor);
    discardAllBtn->setFixedHeight(31);

    auto *closeBtn = new QPushButton(tr("Закрыть"), this);
    closeBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setFixedHeight(31);

    mApproveBtn = new QPushButton(tr("✓ Утвердить и сохранить в Базе проектов"), this);
    mApproveBtn->setObjectName(QStringLiteral("aiPlanApproveBtn"));
    mApproveBtn->setCursor(Qt::PointingHandCursor);
    mApproveBtn->setFixedHeight(31);
    mApproveBtn->setDefault(true);

    btnRow->addWidget(discardAllBtn, 0);
    btnRow->addStretch(1);
    btnRow->addWidget(closeBtn, 0);
    btnRow->addWidget(mApproveBtn, 0);
    root->addLayout(btnRow, 0);

    // ── Wire Canvas Compare Controls ──
    auto syncModeButtons = [this]() {
        const auto m = mCompareCanvas->mode();
        mModeCurtainBtn->setChecked(m == AiPlanVisualCompareCanvas::Mode::Curtain);
        mModeOverlayBtn->setChecked(m == AiPlanVisualCompareCanvas::Mode::OverlayDiff);
        mModeSideBySideBtn->setChecked(m == AiPlanVisualCompareCanvas::Mode::SideBySide);
        mModeAfterOnlyBtn->setChecked(m == AiPlanVisualCompareCanvas::Mode::SingleAfter);
        mBlinkBeforeBtn->setVisible(m == AiPlanVisualCompareCanvas::Mode::SingleAfter && mCompareCanvas->hasBeforeSheet());
    };
    connect(mModeCurtainBtn, &QPushButton::clicked, this, [this, syncModeButtons]() {
        mCompareCanvas->setMode(AiPlanVisualCompareCanvas::Mode::Curtain);
        syncModeButtons();
    });
    connect(mModeOverlayBtn, &QPushButton::clicked, this, [this, syncModeButtons]() {
        mCompareCanvas->setMode(AiPlanVisualCompareCanvas::Mode::OverlayDiff);
        syncModeButtons();
    });
    connect(mModeSideBySideBtn, &QPushButton::clicked, this, [this, syncModeButtons]() {
        mCompareCanvas->setMode(AiPlanVisualCompareCanvas::Mode::SideBySide);
        syncModeButtons();
    });
    connect(mModeAfterOnlyBtn, &QPushButton::clicked, this, [this, syncModeButtons]() {
        mCompareCanvas->setMode(AiPlanVisualCompareCanvas::Mode::SingleAfter);
        syncModeButtons();
    });
    connect(mBlinkBeforeBtn, &QPushButton::pressed, this, [this]() {
        mCompareCanvas->setBlinkShowBefore(true);
    });
    connect(mBlinkBeforeBtn, &QPushButton::released, this, [this]() {
        mCompareCanvas->setBlinkShowBefore(false);
    });

    connect(zoomInBtn, &QToolButton::clicked, this, [this]() { mCompareCanvas->zoomBy(1.25); });
    connect(zoomOutBtn, &QToolButton::clicked, this, [this]() { mCompareCanvas->zoomBy(0.80); });
    connect(zoomFitBtn, &QPushButton::clicked, this, [this]() { mCompareCanvas->fitToWindow(); });
    connect(zoom100Btn, &QPushButton::clicked, this, [this]() { mCompareCanvas->resetTo100(); });

    connect(mSheetCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) syncCompareSheetAt(idx);
    });
    connect(mPrevSheetBtn, &QToolButton::clicked, this, [this]() {
        if (mSheetCombo && mSheetCombo->currentIndex() > 0) {
            mSheetCombo->setCurrentIndex(mSheetCombo->currentIndex() - 1);
        }
    });
    connect(mNextSheetBtn, &QToolButton::clicked, this, [this]() {
        if (mSheetCombo && mSheetCombo->currentIndex() + 1 < mSheetCombo->count()) {
            mSheetCombo->setCurrentIndex(mSheetCombo->currentIndex() + 1);
        }
    });

    // ── Wire Action & Dialog Controls ──
    connect(mEditParamsBtn, &QPushButton::clicked, this, &AiPlanReviewDialog::onEditCurrentAction);
    connect(mFullscreenBtn, &QPushButton::clicked, this, &AiPlanReviewDialog::onOpenFullscreenGallery);
    connect(mOpenFileBtn, &QPushButton::clicked, this, [this]() {
        onOpenFileAtRow(mListWidget ? mListWidget->currentRow() : -1);
    });
    connect(mRevealFileBtn, &QPushButton::clicked, this, [this]() {
        onRevealFileAtRow(mListWidget ? mListWidget->currentRow() : -1);
    });

    connect(selAllBtn, &QPushButton::clicked, this, [this]() {
        if (!mActions) return;
        for (int i = 0; i < mActions->size(); ++i) {
            (*mActions)[i].selected = true;
            if (auto *it = mListWidget->item(i)) {
                if (auto *cw = static_cast<AiPlanActionCardWidget *>(mListWidget->itemWidget(it))) {
                    cw->setCheckedSilent(true);
                }
            }
        }
        mListModified = true;
        updateSelectionSummaryUi();
    });
    connect(selNoneBtn, &QPushButton::clicked, this, [this]() {
        if (!mActions) return;
        for (int i = 0; i < mActions->size(); ++i) {
            (*mActions)[i].selected = false;
            if (auto *it = mListWidget->item(i)) {
                if (auto *cw = static_cast<AiPlanActionCardWidget *>(mListWidget->itemWidget(it))) {
                    cw->setCheckedSilent(false);
                }
            }
        }
        mListModified = true;
        updateSelectionSummaryUi();
    });

    connect(mListWidget, &QListWidget::currentRowChanged, this, [this](int newRow) {
        for (int i = 0; i < mListWidget->count(); ++i) {
            if (auto *it = mListWidget->item(i)) {
                if (auto *cw = static_cast<AiPlanActionCardWidget *>(mListWidget->itemWidget(it))) {
                    cw->setSelectedRow(i == newRow);
                }
            }
        }
        showActionDetails(newRow);
    });

    connect(reviseBtn, &QPushButton::clicked, this, [this]() {
        mSelectedIndices.clear();
        mUncheckedIndices.clear();
        if (mActions) {
            for (int i = 0; i < mActions->size(); ++i) {
                if ((*mActions)[i].selected) mSelectedIndices.append(i);
                else mUncheckedIndices.append(i);
            }
        }
        const QString fb = mFeedbackEdit ? mFeedbackEdit->text().trimmed() : QString();
        if (fb.isEmpty() && mUncheckedIndices.isEmpty()) {
            QMessageBox::information(
                this,
                tr("Отправка на доработку"),
                tr("Напишите короткое замечание в поле слева или снимите галочки с пунктов, которые нужно переделать."));
            if (mFeedbackEdit) mFeedbackEdit->setFocus();
            return;
        }
        mRevisionFeedback = fb;
        mOutcome = Outcome::RequestRevision;
        accept();
    });

    connect(discardAllBtn, &QPushButton::clicked, this, [this]() {
        mOutcome = Outcome::DiscardAll;
        accept();
    });

    connect(mApproveBtn, &QPushButton::clicked, this, [this]() {
        mSelectedIndices.clear();
        if (mActions) {
            for (int i = 0; i < mActions->size(); ++i) {
                if ((*mActions)[i].selected) mSelectedIndices.append(i);
            }
        }
        if (mSelectedIndices.isEmpty()) {
            QMessageBox::information(this, tr("План изменений"), tr("Не отмечено ни одного действия для сохранения."));
            return;
        }
        mOutcome = Outcome::ApproveSelected;
        accept();
    });

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);

    applyTheme();
    refillList(0);
    if (mListWidget->count() > 0) {
        showActionDetails(0);
    }
}

AiPlanReviewDialog::~AiPlanReviewDialog()
{
    delete mTempDir;
    mTempDir = nullptr;
}

void AiPlanReviewDialog::applyTheme()
{
    const QString scrollCss = mDarkTheme
        ? QStringLiteral(
              "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; border: none; }"
              "QScrollBar::handle:vertical { background: #334155; min-height: 24px; border-radius: 3px; }"
              "QScrollBar::handle:vertical:hover { background: #60a5fa; }"
              "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; border: none; background: none; }"
              "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
              "QScrollBar:horizontal { background: transparent; height: 7px; margin: 1px 2px; border: none; }"
              "QScrollBar::handle:horizontal { background: #334155; min-width: 24px; border-radius: 3px; }"
              "QScrollBar::handle:horizontal:hover { background: #60a5fa; }"
              "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; border: none; background: none; }"
              "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
              "QAbstractScrollArea::corner { background: transparent; border: none; }")
        : QStringLiteral(
              "QScrollBar:vertical { background: transparent; width: 7px; margin: 2px 1px; border: none; }"
              "QScrollBar::handle:vertical { background: #cbd5e1; min-height: 24px; border-radius: 3px; }"
              "QScrollBar::handle:vertical:hover { background: #3b82f6; }"
              "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; border: none; background: none; }"
              "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: none; }"
              "QScrollBar:horizontal { background: transparent; height: 7px; margin: 1px 2px; border: none; }"
              "QScrollBar::handle:horizontal { background: #cbd5e1; min-width: 24px; border-radius: 3px; }"
              "QScrollBar::handle:horizontal:hover { background: #3b82f6; }"
              "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; border: none; background: none; }"
              "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: none; }"
              "QAbstractScrollArea::corner { background: transparent; border: none; }");

    if (mDarkTheme) {
        setStyleSheet(QStringLiteral(
            "QDialog#aiPlanReviewDialog { background-color: #0d1117; color: #e2e8f0; }"
            "QFrame#aiPlanHeaderCard, QFrame#aiPlanPaneCard, QFrame#aiPlanFooterCard { "
            "  background-color: #161b22; border: 1px solid #28303d; border-radius: 8px; }"
            "QLabel#aiPlanCountBadge { background-color: #1e3a5f; color: #93c5fd; border: 1px solid #3b82f6; "
            "  border-radius: 5px; padding: 2px 8px; font-size: 8.5pt; font-weight: bold; }"
            "QListWidget#aiPlanActionsList { background: transparent; outline: none; }"
            "QListWidget#aiPlanActionsList::item { background: transparent; border: none; padding: 0px; }"
            "QListWidget#aiPlanActionsList::item:selected, QListWidget#aiPlanActionsList::item:hover { background: transparent; }"
            "QTabWidget#aiPlanDetailsTabs::pane { border: 1px solid #28303d; border-radius: 6px; background-color: #131820; top: -1px; }"
            "QTabBar::tab { background-color: #161b22; color: #94a3b8; border: 1px solid #28303d; "
            "  border-bottom: none; border-top-left-radius: 5px; border-top-right-radius: 5px; padding: 5px 11px; margin-right: 3px; font-size: 8.5pt; }"
            "QTabBar::tab:hover { background-color: #1f2733; color: #e2e8f0; }"
            "QTabBar::tab:selected { background-color: #131820; color: #60a5fa; border-color: #3b82f6; font-weight: bold; }"
            "QTableWidget#aiPlanDiffTable { background-color: #131820; color: #e2e8f0; gridline-color: #262e3a; selection-background-color: #1e3a5f; }"
            "QHeaderView::section { background-color: #1a2029; color: #cbd5e1; border: none; border-bottom: 1px solid #30363d; border-right: 1px solid #262e3a; padding: 5px 7px; font-weight: bold; }"
            "QLineEdit#aiPlanFeedbackEdit { background-color: #0d1117; color: #f1f5f9; border: 1px solid #30363d; border-radius: 5px; padding: 2px 8px; font-size: 8.5pt; }"
            "QLineEdit#aiPlanFeedbackEdit:focus { border-color: #3b82f6; }"
            "QComboBox QAbstractItemView { background-color: #161b22; color: #e2e8f0; border: 1px solid #3b82f6; selection-background-color: #1f3350; outline: none; }"
            "QPushButton#aiPlanSecondaryBtn { background-color: #21262d; color: #e2e8f0; border: 1px solid #30363d; border-radius: 5px; padding: 0px 9px; font-size: 8.5pt; }"
            "QPushButton#aiPlanSecondaryBtn:hover { background-color: #30363d; border-color: #4b5563; color: #ffffff; }"
            "QPushButton#aiPlanSecondaryBtn:disabled { background-color: #161b22; color: #475569; border-color: #21262d; }"
            "QToolButton#aiPlanIconBtn { background-color: #21262d; color: #e2e8f0; border: 1px solid #30363d; border-radius: 5px; padding: 0px; font-size: 9.5pt; font-weight: bold; }"
            "QToolButton#aiPlanIconBtn:hover { background-color: #30363d; border-color: #60a5fa; color: #ffffff; }"
            "QPushButton#aiComparePill { background-color: #1a222d; color: #94a3b8; border: 1px solid #30363d; border-radius: 5px; padding: 0px 8px; font-size: 8pt; }"
            "QPushButton#aiComparePill:hover { background-color: #243040; color: #f1f5f9; border-color: #4b6285; }"
            "QPushButton#aiComparePill:checked { background-color: #1d4ed8; color: #ffffff; border-color: #60a5fa; font-weight: bold; }"
            "QPushButton#aiPlanReviseBtn { background-color: #3b2a10; color: #fde68a; border: 1px solid #d97706; border-radius: 5px; padding: 0px 11px; font-size: 8.5pt; font-weight: bold; }"
            "QPushButton#aiPlanReviseBtn:hover { background-color: #b45309; color: #ffffff; }"
            "QPushButton#aiPlanDangerBtn { background-color: #2b1518; color: #fca5a5; border: 1px solid #991b1b; border-radius: 6px; padding: 0px 12px; font-size: 8.5pt; font-weight: bold; }"
            "QPushButton#aiPlanDangerBtn:hover { background-color: #dc2626; border-color: #f87171; color: #ffffff; }"
            "QPushButton#aiPlanApproveBtn { background-color: #15803d; color: #ffffff; border: 1px solid #22c55e; border-radius: 6px; padding: 0px 16px; font-size: 9pt; font-weight: bold; }"
            "QPushButton#aiPlanApproveBtn:hover { background-color: #16a34a; border-color: #4ade80; }"
            "QPushButton#aiPlanApproveBtn:disabled { background-color: #1e293b; color: #64748b; border-color: #334155; } ")
            + scrollCss);
        mDetailTitleLabel->setStyleSheet(QStringLiteral("border:none; background:transparent; color:#f8fafc; font-size:9.5pt; font-weight:bold;"));
        mDetailMetaLabel->setStyleSheet(QStringLiteral("border:none; background:transparent; color:#94a3b8; font-size:8pt;"));
        mFilePreviewView->setStyleSheet(QStringLiteral("QTextBrowser { background-color: #131820; color: #e2e8f0; border: none; padding: 6px; } ") + scrollCss);
        mJsonView->setStyleSheet(QStringLiteral("QPlainTextEdit { background-color: #0d1117; color: #cbd5e1; border: 1px solid #28303d; border-radius: 5px; font-family: Consolas, monospace; font-size: 8.5pt; padding: 6px; } ") + scrollCss);
    } else {
        setStyleSheet(QStringLiteral(
            "QDialog#aiPlanReviewDialog { background-color: #f1f5f9; color: #0f172a; }"
            "QFrame#aiPlanHeaderCard, QFrame#aiPlanPaneCard, QFrame#aiPlanFooterCard { "
            "  background-color: #ffffff; border: 1px solid #cbd5e1; border-radius: 8px; }"
            "QLabel#aiPlanCountBadge { background-color: #eff6ff; color: #1d4ed8; border: 1px solid #93c5fd; "
            "  border-radius: 5px; padding: 2px 8px; font-size: 8.5pt; font-weight: bold; }"
            "QListWidget#aiPlanActionsList { background: transparent; outline: none; }"
            "QListWidget#aiPlanActionsList::item { background: transparent; border: none; padding: 0px; }"
            "QListWidget#aiPlanActionsList::item:selected, QListWidget#aiPlanActionsList::item:hover { background: transparent; }"
            "QTabWidget#aiPlanDetailsTabs::pane { border: 1px solid #cbd5e1; border-radius: 6px; background-color: #ffffff; top: -1px; }"
            "QTabBar::tab { background-color: #f8fafc; color: #64748b; border: 1px solid #cbd5e1; "
            "  border-bottom: none; border-top-left-radius: 5px; border-top-right-radius: 5px; padding: 5px 11px; margin-right: 3px; font-size: 8.5pt; }"
            "QTabBar::tab:hover { background-color: #eff6ff; color: #1e293b; }"
            "QTabBar::tab:selected { background-color: #ffffff; color: #1d4ed8; border-color: #60a5fa; font-weight: bold; }"
            "QTableWidget#aiPlanDiffTable { background-color: #ffffff; color: #0f172a; gridline-color: #e2e8f0; selection-background-color: #e8f1fd; selection-color: #0f172a; }"
            "QHeaderView::section { background-color: #f8fafc; color: #334155; border: none; border-bottom: 1px solid #cbd5e1; border-right: 1px solid #e2e8f0; padding: 5px 7px; font-weight: bold; }"
            "QLineEdit#aiPlanFeedbackEdit { background-color: #ffffff; color: #0f172a; border: 1px solid #cbd5e1; border-radius: 5px; padding: 2px 8px; font-size: 8.5pt; }"
            "QLineEdit#aiPlanFeedbackEdit:focus { border-color: #2563eb; }"
            "QComboBox QAbstractItemView { background-color: #ffffff; color: #1e293b; border: 1px solid #94a3b8; selection-background-color: #e8f1fd; selection-color: #1d4ed8; outline: none; }"
            "QPushButton#aiPlanSecondaryBtn { background-color: #f8fafc; color: #334155; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px 9px; font-size: 8.5pt; }"
            "QPushButton#aiPlanSecondaryBtn:hover { background-color: #e2e8f0; border-color: #94a3b8; color: #0f172a; }"
            "QPushButton#aiPlanSecondaryBtn:disabled { background-color: #f8fafc; color: #94a3b8; border-color: #e2e8f0; }"
            "QToolButton#aiPlanIconBtn { background-color: #f8fafc; color: #334155; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px; font-size: 9.5pt; font-weight: bold; }"
            "QToolButton#aiPlanIconBtn:hover { background-color: #eff6ff; border-color: #60a5fa; color: #1d4ed8; }"
            "QPushButton#aiComparePill { background-color: #f8fafc; color: #475569; border: 1px solid #cbd5e1; border-radius: 5px; padding: 0px 8px; font-size: 8pt; }"
            "QPushButton#aiComparePill:hover { background-color: #eff6ff; color: #1d4ed8; border-color: #93c5fd; }"
            "QPushButton#aiComparePill:checked { background-color: #2563eb; color: #ffffff; border-color: #1d4ed8; font-weight: bold; }"
            "QPushButton#aiPlanReviseBtn { background-color: #fffbeb; color: #92400e; border: 1px solid #f59e0b; border-radius: 5px; padding: 0px 11px; font-size: 8.5pt; font-weight: bold; }"
            "QPushButton#aiPlanReviseBtn:hover { background-color: #f59e0b; color: #ffffff; }"
            "QPushButton#aiPlanDangerBtn { background-color: #fff1f2; color: #be123c; border: 1px solid #fda4af; border-radius: 6px; padding: 0px 12px; font-size: 8.5pt; font-weight: bold; }"
            "QPushButton#aiPlanDangerBtn:hover { background-color: #dc2626; border-color: #b91c1c; color: #ffffff; }"
            "QPushButton#aiPlanApproveBtn { background-color: #16a34a; color: #ffffff; border: 1px solid #15803d; border-radius: 6px; padding: 0px 16px; font-size: 9pt; font-weight: bold; }"
            "QPushButton#aiPlanApproveBtn:hover { background-color: #15803d; }"
            "QPushButton#aiPlanApproveBtn:disabled { background-color: #e2e8f0; color: #94a3b8; border-color: #cbd5e1; } ")
            + scrollCss);
        mDetailTitleLabel->setStyleSheet(QStringLiteral("border:none; background:transparent; color:#0f172a; font-size:9.5pt; font-weight:bold;"));
        mDetailMetaLabel->setStyleSheet(QStringLiteral("border:none; background:transparent; color:#64748b; font-size:8pt;"));
        mFilePreviewView->setStyleSheet(QStringLiteral("QTextBrowser { background-color: #ffffff; color: #0f172a; border: none; padding: 6px; } ") + scrollCss);
        mJsonView->setStyleSheet(QStringLiteral("QPlainTextEdit { background-color: #f8fafc; color: #1e293b; border: 1px solid #cbd5e1; border-radius: 5px; font-family: Consolas, monospace; font-size: 8.5pt; padding: 6px; } ") + scrollCss);
    }
}

void AiPlanReviewDialog::updateSelectionSummaryUi()
{
    int checkedCnt = 0;
    const int total = mActions ? mActions->size() : 0;
    if (mActions) {
        for (const auto &a : *mActions) {
            if (a.selected) ++checkedCnt;
        }
    }
    if (mSelectionCountBadge) {
        mSelectionCountBadge->setText(tr("Выбрано: %1 из %2").arg(checkedCnt).arg(total));
    }
    if (mApproveBtn) {
        mApproveBtn->setEnabled(checkedCnt > 0);
        mApproveBtn->setText(checkedCnt > 0
            ? tr("✓ Утвердить и сохранить в Базе проектов (%1)").arg(checkedCnt)
            : tr("✓ Утвердить и сохранить в Базе проектов"));
    }
}

void AiPlanReviewDialog::refillList(int selectRow)
{
    mListWidget->blockSignals(true);
    mListWidget->clear();
    if (mActions) {
        const int targetRow = mActions->isEmpty() ? -1 : qBound(0, selectRow, mActions->size() - 1);
        for (int i = 0; i < mActions->size(); ++i) {
            const auto &a = (*mActions)[i];
            auto *item = new QListWidgetItem(mListWidget);
            item->setData(Qt::UserRole, i);
            item->setSizeHint(QSize(240, 52));

            auto *card = new AiPlanActionCardWidget(i, a, i == targetRow, mDarkTheme, canQuickEditAction(a), mListWidget);
            card->onRowActivated = [this](int rowIdx) {
                if (mListWidget && rowIdx >= 0 && rowIdx < mListWidget->count()) {
                    mListWidget->setCurrentRow(rowIdx);
                }
            };
            card->onCheckToggled = [this](int rowIdx, bool checked) {
                if (mActions && rowIdx >= 0 && rowIdx < mActions->size()) {
                    (*mActions)[rowIdx].selected = checked;
                    mListModified = true;
                    updateSelectionSummaryUi();
                }
            };
            card->onEditClicked = [this](int rowIdx) { onEditActionAtRow(rowIdx); };
            card->onOpenClicked = [this](int rowIdx) { onOpenFileAtRow(rowIdx); };
            card->onRemoveClicked = [this](int rowIdx) { onRemoveActionAtRow(rowIdx); };

            mListWidget->addItem(item);
            mListWidget->setItemWidget(item, card);
        }
        if (targetRow >= 0) {
            mListWidget->setCurrentRow(targetRow);
        }
    }
    mListWidget->blockSignals(false);
    updateSelectionSummaryUi();
}

void AiPlanReviewDialog::onRemoveActionAtRow(int row)
{
    if (!mActions || row < 0 || row >= mActions->size()) return;
    mVisualCache.remove((*mActions)[row].id);
    mActions->removeAt(row);
    mListModified = true;
    if (mActions->isEmpty()) {
        mOutcome = Outcome::Closed;
        reject();
        return;
    }
    const int nextRow = qBound(0, row, mActions->size() - 1);
    refillList(nextRow);
    showActionDetails(nextRow);
}

void AiPlanReviewDialog::onOpenFileAtRow(int row)
{
    if (!mActions || row < 0 || row >= mActions->size()) return;
    const QString path = (*mActions)[row].previewFilePath;
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        QMessageBox::information(this, tr("Просмотр файла"), tr("У выбранного действия нет локального файла."));
        return;
    }
    if (path.endsWith(QStringLiteral(".md"), Qt::CaseInsensitive)) {
        AiMarkdownViewerDialog mdDlg(QFileInfo(path).fileName(), this);
        mdDlg.viewer()->openLocalFile(path);
        mdDlg.viewer()->setEditable(false);
        connect(mdDlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiPlanReviewDialog::linkActivated);
        mdDlg.exec();
    } else {
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    }
}

void AiPlanReviewDialog::onRevealFileAtRow(int row)
{
    if (!mActions || row < 0 || row >= mActions->size()) return;
    const QFileInfo fi((*mActions)[row].previewFilePath);
    if (!fi.exists()) return;
    const QString nativePath = QDir::toNativeSeparators(fi.absoluteFilePath());
#ifdef Q_OS_WIN
    QProcess::startDetached(QStringLiteral("explorer.exe"), QStringList{QStringLiteral("/select,"), nativePath});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
#endif
}

void AiPlanReviewDialog::onOpenFullscreenGallery()
{
    QList<AiGalleryImage> gal;
    int startIdx = 0;
    if (!mCurrentVisuals.afterPages.isEmpty()) {
        for (int i = 0; i < mCurrentVisuals.afterPages.size(); ++i) {
            const auto &ap = mCurrentVisuals.afterPages.at(i);
            if (!QFileInfo::exists(ap.first)) continue;
            if (i == mCurrentSheetIdx) startIdx = gal.size();
            gal.append(AiGalleryImage{ap.first, tr("СТАНЕТ · %1").arg(ap.second), QString()});
            if (i < mCurrentVisuals.beforePages.size() && QFileInfo::exists(mCurrentVisuals.beforePages.at(i).first)) {
                gal.append(AiGalleryImage{mCurrentVisuals.beforePages.at(i).first, tr("БЫЛО в БД · %1").arg(mCurrentVisuals.beforePages.at(i).second), QString()});
            }
        }
    } else {
        for (const auto &p : mPreviewGalleryImages) {
            if (QFileInfo::exists(p.first)) gal.append(AiGalleryImage{p.first, p.second, QString()});
        }
    }
    if (gal.isEmpty()) return;
    AiImageViewerDialog dlg(gal, startIdx, mDarkTheme, this);
    dlg.exec();
}

void AiPlanReviewDialog::onEditCurrentAction()
{
    onEditActionAtRow(mListWidget ? mListWidget->currentRow() : -1);
}

void AiPlanReviewDialog::onEditActionAtRow(int row)
{
    if (!mActions || row < 0 || row >= mActions->size()) return;
    if (mListWidget && mListWidget->currentRow() != row) {
        mListWidget->setCurrentRow(row);
    }
    AiStagedAction &act = (*mActions)[row];
    if (!canQuickEditAction(act)) return;

    const QString t = act.toolName;
    const QJsonObject &a = act.arguments;

    QDialog editDlg(this);
    editDlg.setWindowTitle(tr("Изменение параметров действия #%1").arg(row + 1));
    editDlg.resize(560, 340);
    auto *lay = new QVBoxLayout(&editDlg);
    auto *form = new QFormLayout();
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    if (t == QLatin1String("load_document_file") ||
        t == QLatin1String("update_plot_metadata") ||
        t == QLatin1String("create_document_version")) {
        int projId = a.value("project_id").toInt(0);
        const int plotId = a.value("plot_id").toInt(0);
        if (projId <= 0 && plotId > 0 && gProjects) {
            if (auto plot = gProjects->FindByIdPlot(plotId)) {
                projId = plot->IdProject();
            }
        }
        const QString ext = QFileInfo(a.value("file_path").toString()).suffix().toLower();

        QComboBox *branchCombo = nullptr;
        if (t == QLatin1String("load_document_file") || t == QLatin1String("update_plot_metadata")) {
            branchCombo = new QComboBox(&editDlg);
            const int curTypeId = a.value("type_id").toInt(0);
            branchCombo->addItem(tr("(не менять)"), 0);
            if (mService && projId > 0) {
                QJsonObject qArgs{{"project_id", projId}};
                if (!ext.isEmpty()) qArgs.insert("extension", ext);
                const QJsonObject treeRes = mService->executeTool(QStringLiteral("list_document_tree_types"), qArgs);
                if (treeRes.value("ok").toBool()) {
                    const QJsonArray types = treeRes.value("result").toObject().value("types").toArray();
                    for (const QJsonValue &tv : types) {
                        const QJsonObject to = tv.toObject();
                        const int tid = to.value("id").toInt(0);
                        const QString path = to.value("path").toString();
                        const int cnt = to.value("actual_doc_count").toInt(0);
                        if (tid > 0 && !path.isEmpty()) {
                            const QString lbl = cnt > 0 ? QStringLiteral("%1 (%2 док.)").arg(path).arg(cnt) : path;
                            branchCombo->addItem(lbl, tid);
                            branchCombo->setItemData(branchCombo->count() - 1, path, Qt::UserRole + 1);
                        }
                    }
                }
            }
            if (curTypeId > 0) {
                int idx = branchCombo->findData(curTypeId);
                if (idx < 0) {
                    const QString p = AiCadOfficeEngine::resolveTreeLeafPath(curTypeId);
                    branchCombo->addItem(p.isEmpty() ? tr("Ветка #%1").arg(curTypeId) : p, curTypeId);
                    branchCombo->setItemData(branchCombo->count() - 1, p, Qt::UserRole + 1);
                    idx = branchCombo->count() - 1;
                }
                branchCombo->setCurrentIndex(idx);
            }
            form->addRow(tr("Ветка дерева проекта:"), branchCombo);
        }

        auto *codeEdit = new QLineEdit(a.value("code").toString(), &editDlg);
        auto *sheetEdit = new QLineEdit(a.value("sheet").toString(), &editDlg);
        auto *stageEdit = new QLineEdit(a.value("stage").toString(), &editDlg);
        auto *sectionEdit = new QLineEdit(a.value("section").toString(), &editDlg);
        auto *nameTopEdit = new QLineEdit(a.value("name_top").toString(), &editDlg);
        auto *nameEdit = new QLineEdit(a.value("name").toString(), &editDlg);
        QCheckBox *newVerCheck = nullptr;
        QLineEdit *verIntEdit = nullptr;
        QLineEdit *verExtEdit = nullptr;
        QLineEdit *commentEdit = nullptr;

        if (t != QLatin1String("create_document_version")) {
            form->addRow(tr("Шифр (code):"), codeEdit);
            form->addRow(tr("Лист (sheet):"), sheetEdit);
            form->addRow(tr("Стадия (stage):"), stageEdit);
            form->addRow(tr("Раздел (section):"), sectionEdit);
            form->addRow(tr("Название верхнее:"), nameTopEdit);
            form->addRow(tr("Название нижнее:"), nameEdit);
        }
        if ((t == QLatin1String("load_document_file") && plotId > 0) ||
            t == QLatin1String("create_document_version")) {
            if (t == QLatin1String("load_document_file")) {
                newVerCheck = new QCheckBox(tr("Создать новую версию документа (без дубля в дереве)"), &editDlg);
                newVerCheck->setChecked(a.value("create_new_version").toBool(true));
                form->addRow("", newVerCheck);
            }
            verIntEdit = new QLineEdit(a.value("version_int").toString(), &editDlg);
            verIntEdit->setPlaceholderText(tr("Пусто = автоувеличение"));
            verExtEdit = new QLineEdit(a.value("version_ext").toString(), &editDlg);
            verExtEdit->setPlaceholderText(tr("Пусто = автоувеличение"));
            commentEdit = new QLineEdit(a.value("comment").toString(), &editDlg);
            form->addRow(tr("Внутр. версия:"), verIntEdit);
            form->addRow(tr("Внешн. версия:"), verExtEdit);
            form->addRow(tr("Комментарий версии:"), commentEdit);
        }

        lay->addLayout(form);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &editDlg);
        connect(bb, &QDialogButtonBox::accepted, &editDlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &editDlg, &QDialog::reject);
        lay->addWidget(bb);

        if (editDlg.exec() == QDialog::Accepted) {
            QJsonObject patch;
            QString branchPath;
            if (branchCombo && branchCombo->currentData().toInt() > 0) {
                patch.insert("type_id", branchCombo->currentData().toInt());
                branchPath = branchCombo->currentData(Qt::UserRole + 1).toString();
            }
            if (t != QLatin1String("create_document_version")) {
                if (!codeEdit->text().trimmed().isEmpty() || a.contains("code")) patch.insert("code", codeEdit->text().trimmed());
                if (!sheetEdit->text().trimmed().isEmpty() || a.contains("sheet")) patch.insert("sheet", sheetEdit->text().trimmed());
                if (!stageEdit->text().trimmed().isEmpty() || a.contains("stage")) patch.insert("stage", stageEdit->text().trimmed());
                if (!sectionEdit->text().trimmed().isEmpty() || a.contains("section")) patch.insert("section", sectionEdit->text().trimmed());
                if (!nameTopEdit->text().trimmed().isEmpty() || a.contains("name_top")) patch.insert("name_top", nameTopEdit->text().trimmed());
                if (!nameEdit->text().trimmed().isEmpty() || a.contains("name")) patch.insert("name", nameEdit->text().trimmed());
            }
            if (newVerCheck) patch.insert("create_new_version", newVerCheck->isChecked());
            if (verIntEdit && (!verIntEdit->text().trimmed().isEmpty() || a.contains("version_int"))) patch.insert("version_int", verIntEdit->text().trimmed());
            if (verExtEdit && (!verExtEdit->text().trimmed().isEmpty() || a.contains("version_ext"))) patch.insert("version_ext", verExtEdit->text().trimmed());
            if (commentEdit && (!commentEdit->text().trimmed().isEmpty() || a.contains("comment"))) patch.insert("comment", commentEdit->text().trimmed());

            if (applyQuickEditsToAction(act, patch, branchPath)) {
                mListModified = true;
                refillList(row);
                showActionDetails(row);
            }
        }
    } else if (t == QLatin1String("create_task") || t == QLatin1String("update_task")) {
        auto *titleEdit = new QLineEdit(a.value("title").toString(), &editDlg);
        auto *execEdit = new QLineEdit(a.value("executor").toString(), &editDlg);
        auto *deadlineEdit = new QLineEdit(a.value("deadline_date").toString(), &editDlg);
        deadlineEdit->setPlaceholderText(QStringLiteral("YYYY-MM-DD"));
        auto *prioSpin = new QSpinBox(&editDlg);
        prioSpin->setRange(1, 3);
        prioSpin->setValue(qBound(1, a.value("priority").toInt(2), 3));
        auto *descEdit = new QPlainTextEdit(a.value("description").toString(), &editDlg);
        descEdit->setMinimumHeight(80);
        form->addRow(tr("Заголовок:"), titleEdit);
        form->addRow(tr("Исполнитель:"), execEdit);
        form->addRow(tr("Срок выполнения:"), deadlineEdit);
        form->addRow(tr("Приоритет (1–3):"), prioSpin);
        form->addRow(tr("Описание:"), descEdit);
        lay->addLayout(form);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &editDlg);
        connect(bb, &QDialogButtonBox::accepted, &editDlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &editDlg, &QDialog::reject);
        lay->addWidget(bb);
        if (editDlg.exec() == QDialog::Accepted) {
            QJsonObject patch;
            if (!titleEdit->text().trimmed().isEmpty() || a.contains("title")) patch.insert("title", titleEdit->text().trimmed());
            if (!execEdit->text().trimmed().isEmpty() || a.contains("executor")) patch.insert("executor", execEdit->text().trimmed());
            if (!deadlineEdit->text().trimmed().isEmpty() || a.contains("deadline_date")) patch.insert("deadline_date", deadlineEdit->text().trimmed());
            if (a.contains("priority") || prioSpin->value() != 2) patch.insert("priority", prioSpin->value());
            if (!descEdit->toPlainText().trimmed().isEmpty() || a.contains("description")) patch.insert("description", descEdit->toPlainText().trimmed());
            if (applyQuickEditsToAction(act, patch)) {
                mListModified = true;
                refillList(row);
                showActionDetails(row);
            }
        }
    } else if (t == QLatin1String("create_correspondence") || t == QLatin1String("update_correspondence")) {
        auto *numEdit = new QLineEdit(a.value("num").toString(), &editDlg);
        auto *dateEdit = new QLineEdit(a.value("admit_date").toString(), &editDlg);
        auto *orgEdit = new QLineEdit(a.value("customer_name").toString(), &editDlg);
        auto *custNumEdit = new QLineEdit(a.value("cust_num").toString(), &editDlg);
        auto *commEdit = new QPlainTextEdit(a.value("comments").toString(), &editDlg);
        commEdit->setMinimumHeight(80);
        form->addRow(tr("Наш номер (num):"), numEdit);
        form->addRow(tr("Дата регистрации:"), dateEdit);
        form->addRow(tr("Организация:"), orgEdit);
        form->addRow(tr("Исх. № организации:"), custNumEdit);
        form->addRow(tr("Краткое содержание:"), commEdit);
        lay->addLayout(form);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &editDlg);
        connect(bb, &QDialogButtonBox::accepted, &editDlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &editDlg, &QDialog::reject);
        lay->addWidget(bb);
        if (editDlg.exec() == QDialog::Accepted) {
            QJsonObject patch;
            if (!numEdit->text().trimmed().isEmpty() || a.contains("num")) patch.insert("num", numEdit->text().trimmed());
            if (!dateEdit->text().trimmed().isEmpty() || a.contains("admit_date")) patch.insert("admit_date", dateEdit->text().trimmed());
            if (!orgEdit->text().trimmed().isEmpty() || a.contains("customer_name")) patch.insert("customer_name", orgEdit->text().trimmed());
            if (!custNumEdit->text().trimmed().isEmpty() || a.contains("cust_num")) patch.insert("cust_num", custNumEdit->text().trimmed());
            if (!commEdit->toPlainText().trimmed().isEmpty() || a.contains("comments")) patch.insert("comments", commEdit->toPlainText().trimmed());
            if (applyQuickEditsToAction(act, patch)) {
                mListModified = true;
                refillList(row);
                showActionDetails(row);
            }
        }
    }
}

AiPlanReviewDialog::CachedActionVisuals AiPlanReviewDialog::loadVisualsForAction(const AiStagedAction &a)
{
    const QString cacheKey = a.id.isEmpty() ? (a.toolName + QLatin1Char('|') + a.previewFilePath + QLatin1Char('|') + a.summary) : a.id;
    if (mVisualCache.contains(cacheKey)) {
        return mVisualCache.value(cacheKey);
    }

    CachedActionVisuals vis;
    vis.loaded = true;

    const QString fp = a.previewFilePath.trimmed();
    const bool hasLocalFile = !fp.isEmpty() && QFileInfo::exists(fp);
    const QFileInfo fi(fp);
    const QString ext = hasLocalFile ? fi.suffix().toLower() : QString();
    const int existingPlotId = a.arguments.value("plot_id").toInt(0);

    auto renderDwgToPages = [](const QString &dwgPath) -> QList<QPair<QString, QString>> {
        QList<QPair<QString, QString>> paperOut;
        QList<QPair<QString, QString>> modelOut;
        const QJsonObject pr = AiDwgEngine::renderDwgPreview(QJsonObject{
            {QStringLiteral("file_path"), dwgPath},
            {QStringLiteral("max_layouts"), 8},
            {QStringLiteral("max_px"), 1800},
            {QStringLiteral("time_budget_ms"), 6000},
            {QStringLiteral("skip_vision_base64"), true}
        });
        if (pr.value(QStringLiteral("ok")).toBool()) {
            const QJsonArray imgs = pr.value(QStringLiteral("result")).toObject().value(QStringLiteral("images")).toArray();
            for (const QJsonValue &iv : imgs) {
                const QJsonObject io = iv.toObject();
                const QString ip = io.value(QStringLiteral("image_path")).toString();
                const QString lay = io.value(QStringLiteral("layout")).toString().trimmed();
                const bool isPaper = io.value(QStringLiteral("is_paper_space")).toBool(false);
                if (!ip.isEmpty() && QFileInfo::exists(ip)) {
                    const QString lbl = lay.isEmpty() ? QFileInfo(ip).fileName() : lay;
                    if (isPaper) paperOut.append({ip, lbl});
                    else modelOut.append({ip, lbl});
                }
            }
        }
        paperOut.append(modelOut);
        return paperOut;
    };

    auto renderPdfToPages = [this](const QString &pdfPath, const QString &tag) -> QList<QPair<QString, QString>> {
        QList<QPair<QString, QString>> out;
        if (!mTempDir || !mTempDir->isValid()) return out;
#ifdef _DEBUG
        const QString pdfDll = QStringLiteral("Qt6Pdfd");
#else
        const QString pdfDll = QStringLiteral("Qt6Pdf");
#endif
        QLibrary pdfLib(pdfDll);
        if (!pdfLib.load()) return out;
        QPdfDocument pdf;
        if (pdf.load(pdfPath) == QPdfDocument::Error::None && pdf.pageCount() > 0) {
            const int cnt = qMin(pdf.pageCount(), 16);
            const QString outDir = mTempDir->filePath(QStringLiteral("pdf_%1").arg(tag));
            QDir().mkpath(outDir);
            for (int i = 0; i < cnt; ++i) {
                QSizeF pt = pdf.pagePointSize(i);
                if (!pt.isValid() || pt.width() <= 0) pt = QSizeF(842.0, 595.0);
                const double sc = 1800.0 / qMax(pt.width(), pt.height());
                QImage raw = pdf.render(i, QSize(qMax(120, int(pt.width() * sc)),
                                                 qMax(120, int(pt.height() * sc))));
                if (!raw.isNull()) {
                    QImage white(raw.size(), QImage::Format_RGB32);
                    white.fill(Qt::white);
                    QPainter p(&white);
                    p.drawImage(0, 0, raw);
                    p.end();
                    const QString pngP = QDir(outDir).filePath(QStringLiteral("p_%1.png").arg(i + 1));
                    if (white.save(pngP, "PNG")) {
                        out.append({pngP, tr("Стр. %1 из %2").arg(i + 1).arg(pdf.pageCount())});
                    }
                }
            }
            pdf.close();
        }
        return out;
    };

    auto downloadDbOriginalFile = [this](int plotId, const QString &fallbackExt) -> QString {
        if (plotId <= 0 || !mTempDir || !mTempDir->isValid()) return QString();
        QString dbExt = fallbackExt;
        if (gProjects) {
            if (auto pl = gProjects->FindByIdPlot(plotId)) {
                if (!pl->ExtensionConst().trimmed().isEmpty()) dbExt = pl->ExtensionConst().trimmed().toLower();
            }
        }
        const QString dst = mTempDir->filePath(QStringLiteral("orig_plot_%1.%2").arg(plotId).arg(dbExt.isEmpty() ? QStringLiteral("bin") : dbExt));
        if (QFileInfo::exists(dst) && QFileInfo(dst).size() > 0) return dst;
        if (GenWordDoc::DownloadFile(plotId, dst) && QFileInfo::exists(dst) && QFileInfo(dst).size() > 0) {
            return dst;
        }
        return QString();
    };

    // ── Case A: CAD Drawings (DWG / DXF) ──
    if (hasLocalFile && (ext == QLatin1String("dwg") || ext == QLatin1String("dxf"))) {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        // Prefer full multi-layout render; also keep any distinct companion diagrams (e.g. Coordination Clash PNG)
        vis.afterPages = renderDwgToPages(fp);
        QSet<QString> seenPaths;
        for (const auto &p : vis.afterPages) seenPaths.insert(QDir::cleanPath(p.first).toLower());
        for (const auto &ci : a.companionImages) {
            const QString cp = QDir::cleanPath(ci.first).toLower();
            if (!ci.first.isEmpty() && QFileInfo::exists(ci.first) && !seenPaths.contains(cp)) {
                vis.afterPages.append({ci.first, ci.second.isEmpty() ? QFileInfo(ci.first).fileName() : ci.second});
                seenPaths.insert(cp);
            }
        }
        if (existingPlotId > 0) {
            const QString origDwg = downloadDbOriginalFile(existingPlotId, ext);
            if (!origDwg.isEmpty()) {
                vis.beforePages = renderDwgToPages(origDwg);
            }
        }
        QApplication::restoreOverrideCursor();
        vis.preferCanvas = !vis.afterPages.isEmpty();
    }
    // ── Case B: PDF Documents / Booklets ──
    else if (hasLocalFile && ext == QLatin1String("pdf")) {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        vis.afterPages = renderPdfToPages(fp, QStringLiteral("after_") + cacheKey.left(12));
        if (existingPlotId > 0) {
            const QString origPdf = downloadDbOriginalFile(existingPlotId, ext);
            if (!origPdf.isEmpty()) {
                vis.beforePages = renderPdfToPages(origPdf, QStringLiteral("before_%1").arg(existingPlotId));
            }
        }
        QApplication::restoreOverrideCursor();
        vis.preferCanvas = !vis.afterPages.isEmpty();
        if (!vis.preferCanvas) {
            const QJsonObject insp = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{{"file_path", fp}});
            if (insp.value("ok").toBool()) {
                const QJsonObject r = insp.value("result").toObject();
                vis.richHtml = QStringLiteral("<div><b>PDF-документ:</b> страниц %1 · с текстом: %2 · сканов: %3</div>")
                                   .arg(r.value("total_pages").toInt(0))
                                   .arg(r.value("text_pages_count").toInt(0))
                                   .arg(r.value("scan_only_pages_count").toInt(0));
            }
        }
    }
    // ── Case C: Direct Raster Images / Companion Visuals without Office File ──
    else if ((hasLocalFile && (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
                               ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
                               ext == QLatin1String("webp"))) ||
             (!hasLocalFile && !a.companionImages.isEmpty())) {
        if (hasLocalFile) {
            vis.afterPages.append({fp, fi.fileName()});
            if (existingPlotId > 0) {
                const QString origImg = downloadDbOriginalFile(existingPlotId, ext);
                if (!origImg.isEmpty()) vis.beforePages.append({origImg, tr("Версия в БД #%1").arg(existingPlotId)});
            }
        }
        for (const auto &ci : a.companionImages) {
            if (!ci.first.isEmpty() && QFileInfo::exists(ci.first)) {
                vis.afterPages.append({ci.first, ci.second.isEmpty() ? QFileInfo(ci.first).fileName() : ci.second});
            }
        }
        vis.preferCanvas = !vis.afterPages.isEmpty();
    }
    // ── Case D: Excel Spreadsheets (.xlsx / .xls) ──
    else if (hasLocalFile && (ext == QLatin1String("xlsx") || ext == QLatin1String("xls"))) {
        vis.richHtml = QStringLiteral("<div style='margin-bottom:6px;'><b>📊 Таблица Excel:</b> <code>%1</code> (%2 КБ)</div>")
                           .arg(fi.fileName().toHtmlEscaped())
                           .arg(qMax<qint64>(1, fi.size() / 1024))
                     + AiExcelProEngine::renderHtmlPreview(fp, mDarkTheme, 28, 12);
    }
    // ── Case E: Word Documents (.docx / .doc / .rtf) — Side-by-Side Visual Diff + Structured Document View ──
    else if (hasLocalFile && (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf"))) {
        QString html = QStringLiteral("<div style='margin-bottom:8px;'><b>📄 Документ Word:</b> <code>%1</code> (%2 КБ)</div>")
                           .arg(fi.fileName().toHtmlEscaped())
                           .arg(qMax<qint64>(1, fi.size() / 1024));

        if (existingPlotId > 0) {
            const QString origPath = downloadDbOriginalFile(existingPlotId, ext);
            if (!origPath.isEmpty()) {
                const QJsonObject cmp = AiEngineeringTools::compareDocumentVersions(QJsonObject{
                    {"file_path_old", origPath},
                    {"file_path_new", fp}
                });
                if (cmp.value("ok").toBool()) {
                    const QJsonObject r = cmp.value("result").toObject();
                    const QJsonArray changes = r.value("changes").toArray();
                    html += QStringLiteral(
                        "<div style='margin:6px 0; padding:6px 9px; border:1px solid %1; background:%2;'>"
                        "<b>⇄ Сравнение с текущей версией в Базе проектов (#%3):</b> &nbsp;"
                        "<span style='color:#22c55e; font-weight:bold;'>+%4 добавлено</span> &nbsp;·&nbsp; "
                        "<span style='color:#ef4444; font-weight:bold;'>−%5 удалено</span></div>")
                        .arg(mDarkTheme ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1"),
                             mDarkTheme ? QStringLiteral("#1a222d") : QStringLiteral("#f8fafc"))
                        .arg(existingPlotId)
                        .arg(r.value("added_lines").toInt(0))
                        .arg(r.value("removed_lines").toInt(0));

                    if (!changes.isEmpty()) {
                        const QString bdCol = mDarkTheme ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
                        const QString hdrBg = mDarkTheme ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9");
                        const QString addBg = mDarkTheme ? QStringLiteral("#08331c") : QStringLiteral("#dcfce7");
                        const QString delBg = mDarkTheme ? QStringLiteral("#421418") : QStringLiteral("#fee2e2");
                        const QString emptyBg = mDarkTheme ? QStringLiteral("#131820") : QStringLiteral("#f8fafc");

                        html += QStringLiteral(
                            "<table width='100%' cellspacing='0' cellpadding='5' style='border-collapse:collapse; border:1px solid %1; font-size:88%; margin-bottom:10px;'>"
                            "<tr><th width='50%' style='background:%2; border:1px solid %1; text-align:left;'>Было (в Базе проектов)</th>"
                            "<th width='50%' style='background:%2; border:1px solid %1; text-align:left;'>Станет (новый черновик)</th></tr>")
                            .arg(bdCol, hdrBg);
                        int shown = 0;
                        for (const QJsonValue &cv : changes) {
                            if (shown++ >= 60) break;
                            const QJsonObject co = cv.toObject();
                            const QString tp = co.value("type").toString();
                            if (tp == QLatin1String("modified")) {
                                html += QStringLiteral("<tr><td style='background:%1; border:1px solid %3;'>− %4</td>"
                                                       "<td style='background:%2; border:1px solid %3;'>+ %5</td></tr>")
                                            .arg(delBg, addBg, bdCol,
                                                 co.value("old").toString().toHtmlEscaped(),
                                                 co.value("new").toString().toHtmlEscaped());
                            } else if (tp == QLatin1String("added")) {
                                html += QStringLiteral("<tr><td style='background:%1; border:1px solid %3; color:#64748b;'>—</td>"
                                                       "<td style='background:%2; border:1px solid %3;'>+ %4</td></tr>")
                                            .arg(emptyBg, addBg, bdCol, co.value("text").toString().toHtmlEscaped());
                            } else if (tp == QLatin1String("removed")) {
                                html += QStringLiteral("<tr><td style='background:%1; border:1px solid %3;'>− %4</td>"
                                                       "<td style='background:%2; border:1px solid %3; color:#64748b;'>—</td></tr>")
                                            .arg(delBg, emptyBg, bdCol, co.value("text").toString().toHtmlEscaped());
                            }
                        }
                        html += QStringLiteral("</table>");
                    } else if (r.value("identical").toBool()) {
                        html += QStringLiteral("<div style='color:#22c55e; margin-bottom:8px;'>✓ Текстовое содержимое идентично текущей версии в Базе проектов.</div>");
                    }
                }
            }
        }

        // Formatted preview of the new Word document content (paragraphs + real HTML tables!)
        const QJsonObject rd = AiCadOfficeEngine::readDocumentContent(QJsonObject{
            {"file_path", fp}, {"max_chars", 6000}
        });
        if (rd.value("ok").toBool()) {
            const QJsonObject ro = rd.value("result").toObject();
            const QString cardBg = mDarkTheme ? QStringLiteral("#18202b") : QStringLiteral("#f8fafc");
            const QString bdCol = mDarkTheme ? QStringLiteral("#30363d") : QStringLiteral("#cbd5e1");
            html += QStringLiteral("<div style='margin:4px 0 3px 0; font-weight:bold; color:#60a5fa;'>Содержимое документа:</div>");
            html += QStringLiteral("<div style='background:%1; border:1px solid %2; padding:8px 10px;'>").arg(cardBg, bdCol);

            const QJsonArray paras = ro.value("paragraphs").toArray();
            if (!paras.isEmpty()) {
                int pShown = 0;
                for (const QJsonValue &pv : paras) {
                    const QString s = pv.toString().trimmed();
                    if (s.isEmpty()) continue;
                    if (++pShown > 70) break;
                    html += QStringLiteral("<p style='margin:2px 0 4px 0;'>%1</p>").arg(s.toHtmlEscaped());
                }
            } else if (!ro.value("text").toString().trimmed().isEmpty()) {
                html += AiTranscriptRenderer::formatMarkdownToHtml(ro.value("text").toString().left(5500), mDarkTheme);
            }

            const QJsonArray tbls = ro.value("tables").toArray();
            for (int ti = 0; ti < tbls.size() && ti < 6; ++ti) {
                const QJsonArray rows = tbls.at(ti).toArray();
                if (rows.isEmpty()) continue;
                html += QStringLiteral("<table width='100%' cellspacing='0' cellpadding='4' style='border-collapse:collapse; border:1px solid %1; margin:6px 0; font-size:86%;'>").arg(bdCol);
                for (int ri = 0; ri < rows.size() && ri < 35; ++ri) {
                    const QJsonArray cells = rows.at(ri).toArray();
                    html += QStringLiteral("<tr>");
                    for (const QJsonValue &cv : cells) {
                        const QString tag = (ri == 0) ? QStringLiteral("th") : QStringLiteral("td");
                        html += QStringLiteral("<%1 style='border:1px solid %2; padding:3px 6px; text-align:left;'>%3</%1>")
                                    .arg(tag, bdCol, cv.toString().trimmed().toHtmlEscaped());
                    }
                    html += QStringLiteral("</tr>");
                }
                html += QStringLiteral("</table>");
            }
            html += QStringLiteral("</div>");
        }
        vis.richHtml = html;
    }
    // ── Case F: Markdown / Plain Text ──
    else if (hasLocalFile && (ext == QLatin1String("md") || ext == QLatin1String("txt"))) {
        QFile f(fp);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            vis.richHtml = AiTranscriptRenderer::formatMarkdownToHtml(QString::fromUtf8(f.read(8000)), mDarkTheme);
        }
    }

    mVisualCache.insert(cacheKey, vis);
    return vis;
}

void AiPlanReviewDialog::syncCompareSheetAt(int pageIndex)
{
    if (mCurrentVisuals.afterPages.isEmpty()) return;
    mCurrentSheetIdx = qBound(0, pageIndex, mCurrentVisuals.afterPages.size() - 1);
    const auto &afterPair = mCurrentVisuals.afterPages.at(mCurrentSheetIdx);

    // Match Before sheet by layout/page name first, falling back to same page index
    QString beforePath;
    for (const auto &bp : mCurrentVisuals.beforePages) {
        if (bp.second.compare(afterPair.second, Qt::CaseInsensitive) == 0 && QFileInfo::exists(bp.first)) {
            beforePath = bp.first;
            break;
        }
    }
    if (beforePath.isEmpty() && mCurrentSheetIdx < mCurrentVisuals.beforePages.size()) {
        const QString cand = mCurrentVisuals.beforePages.at(mCurrentSheetIdx).first;
        if (QFileInfo::exists(cand)) beforePath = cand;
    }

    mCompareCanvas->setSheets(beforePath, afterPair.first);

    const bool hasBefore = mCompareCanvas->hasBeforeSheet();
    mCompareModeGroup->setVisible(hasBefore);
    if (hasBefore) {
        const auto m = mCompareCanvas->mode();
        mModeCurtainBtn->setChecked(m == AiPlanVisualCompareCanvas::Mode::Curtain);
        mModeOverlayBtn->setChecked(m == AiPlanVisualCompareCanvas::Mode::OverlayDiff);
        mModeSideBySideBtn->setChecked(m == AiPlanVisualCompareCanvas::Mode::SideBySide);
        mModeAfterOnlyBtn->setChecked(m == AiPlanVisualCompareCanvas::Mode::SingleAfter);
        mBlinkBeforeBtn->setVisible(m == AiPlanVisualCompareCanvas::Mode::SingleAfter);
    }

    const int sheetCnt = mCurrentVisuals.afterPages.size();
    mPrevSheetBtn->setVisible(sheetCnt > 1);
    mNextSheetBtn->setVisible(sheetCnt > 1);
    mPrevSheetBtn->setEnabled(mCurrentSheetIdx > 0);
    mNextSheetBtn->setEnabled(mCurrentSheetIdx + 1 < sheetCnt);
}

void AiPlanReviewDialog::showActionDetails(int row)
{
    mDiffTable->setRowCount(0);
    mJsonView->clear();
    mPreviewGalleryImages.clear();

    if (!mActions || row < 0 || row >= mActions->size()) {
        mDetailTitleLabel->setText(tr("Действие не выбрано"));
        mDetailMetaLabel->clear();
        mEditParamsBtn->setEnabled(false);
        mFullscreenBtn->setVisible(false);
        mOpenFileBtn->setEnabled(false);
        mRevealFileBtn->setEnabled(false);
        return;
    }

    const auto &a = (*mActions)[row];
    const ActionBadgeInfo bi = classifyStagedActionBadge(a, mDarkTheme);
    const bool hasFile = !a.previewFilePath.isEmpty() && QFileInfo::exists(a.previewFilePath);

    mDetailTitleLabel->setText(QStringLiteral("%1  %2").arg(bi.glyph, a.summary));
    mDetailMetaLabel->setText(hasFile
        ? tr("%1 · Черновик: %2").arg(bi.shortMeta, QFileInfo(a.previewFilePath).fileName())
        : bi.shortMeta);

    mEditParamsBtn->setEnabled(canQuickEditAction(a));
    mOpenFileBtn->setEnabled(hasFile);
    mRevealFileBtn->setEnabled(hasFile);

    // 1. Populate Structured Before -> After Diff Table
    const QList<AiDiffRow> diffRows = buildDiffRows(a);
    const QColor addBg = mDarkTheme ? QColor("#0d3320") : QColor("#dcfce7");
    const QColor addFg = mDarkTheme ? QColor("#86efac") : QColor("#14532d");
    const QColor chgOldBg = mDarkTheme ? QColor("#3b181c") : QColor("#fee2e2");
    const QColor chgOldFg = mDarkTheme ? QColor("#fca5a5") : QColor("#991b1b");
    const QColor chgNewBg = mDarkTheme ? QColor("#0d3320") : QColor("#dcfce7");
    const QColor chgNewFg = mDarkTheme ? QColor("#86efac") : QColor("#14532d");
    const QColor remBg = mDarkTheme ? QColor("#450a0a") : QColor("#fecaca");

    mDiffTable->setRowCount(diffRows.size());
    for (int r = 0; r < diffRows.size(); ++r) {
        const auto &dr = diffRows[r];
        QString prefix = QStringLiteral("• ");
        if (dr.kind == AiDiffRow::Kind::Added) prefix = QStringLiteral("+ ");
        else if (dr.kind == AiDiffRow::Kind::Changed) prefix = QStringLiteral("✎ ");
        else if (dr.kind == AiDiffRow::Kind::Removed) prefix = QStringLiteral("− ");

        auto *fItem = new QTableWidgetItem(prefix + dr.field);
        QFont bf = fItem->font();
        bf.setBold(true);
        fItem->setFont(bf);

        auto *oldItem = new QTableWidgetItem(dr.oldValue);
        auto *newItem = new QTableWidgetItem(dr.newValue);

        if (dr.kind == AiDiffRow::Kind::Added) {
            newItem->setBackground(addBg);
            newItem->setForeground(addFg);
        } else if (dr.kind == AiDiffRow::Kind::Changed) {
            oldItem->setBackground(chgOldBg);
            oldItem->setForeground(chgOldFg);
            newItem->setBackground(chgNewBg);
            newItem->setForeground(chgNewFg);
        } else if (dr.kind == AiDiffRow::Kind::Removed) {
            oldItem->setBackground(remBg);
            newItem->setBackground(remBg);
        }

        mDiffTable->setItem(r, 0, fItem);
        mDiffTable->setItem(r, 1, oldItem);
        mDiffTable->setItem(r, 2, newItem);
    }
    mDiffTable->resizeRowsToContents();

    // 2. Populate Technical JSON tab
    QString txt = tr("Операция: %1 (%2)\n").arg(AiTranscriptRenderer::friendlyToolName(a.toolName), a.toolName);
    if (!a.previewFilePath.isEmpty()) {
        txt += tr("Локальный файл: %1\n").arg(a.previewFilePath);
    }
    txt += tr("Параметры:\n%1").arg(QString::fromUtf8(QJsonDocument(a.arguments).toJson(QJsonDocument::Indented)));
    mJsonView->setPlainText(txt);

    // 3. Populate Visual Preview & Interactive Compare Studio
    mCurrentVisuals = loadVisualsForAction(a);
    const bool hasVisualPreview = mCurrentVisuals.preferCanvas || !mCurrentVisuals.richHtml.trimmed().isEmpty();
    mFullscreenBtn->setVisible(mCurrentVisuals.preferCanvas && !mCurrentVisuals.afterPages.isEmpty());

    if (mCurrentVisuals.preferCanvas && !mCurrentVisuals.afterPages.isEmpty()) {
        mPreviewStack->setCurrentWidget(mCanvasContainer);
        mSheetCombo->blockSignals(true);
        mSheetCombo->clear();
        for (int i = 0; i < mCurrentVisuals.afterPages.size(); ++i) {
            const QString &lbl = mCurrentVisuals.afterPages.at(i).second;
            mSheetCombo->addItem(tr("Лист %1/%2: %3").arg(i + 1).arg(mCurrentVisuals.afterPages.size()).arg(lbl));
        }
        mSheetCombo->setCurrentIndex(0);
        mSheetCombo->setVisible(mCurrentVisuals.afterPages.size() >= 1);
        mSheetCombo->blockSignals(false);

        syncCompareSheetAt(0);
        mDetailsTabs->setTabText(0, !mCurrentVisuals.beforePages.isEmpty()
            ? tr("👁 Сравнение чертежа / PDF (Было ↔ Станет)")
            : tr("👁 Интерактивный просмотр (%1)").arg(mCurrentVisuals.afterPages.size()));
    } else {
        mPreviewStack->setCurrentWidget(mFilePreviewView);
        mFilePreviewView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(mDarkTheme, 9));
        mFilePreviewView->document()->setIndentWidth(20.0);
        if (!mCurrentVisuals.richHtml.trimmed().isEmpty()) {
            mFilePreviewView->setHtml(mCurrentVisuals.richHtml);
            mDetailsTabs->setTabText(0, tr("👁 Предпросмотр документа"));
        } else {
            // Render a clean visual summary card of the DB field changes right in Tab 0 as well
            const QString bdCol = mDarkTheme ? QStringLiteral("#30363d") : QStringLiteral("#cbd5e1");
            const QString hdrBg = mDarkTheme ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9");
            QString summaryHtml = QStringLiteral(
                "<div style='margin-bottom:8px; color:%1;'>Действие изменяет записи Базы проектов без отдельного локального файла. Сводка изменений:</div>"
                "<table width='100%' cellspacing='0' cellpadding='5' style='border-collapse:collapse; border:1px solid %2; font-size:90%;'>"
                "<tr><th style='background:%3; border:1px solid %2; text-align:left;'>Поле</th>"
                "<th style='background:%3; border:1px solid %2; text-align:left;'>Было</th>"
                "<th style='background:%3; border:1px solid %2; text-align:left;'>Станет</th></tr>")
                .arg(mDarkTheme ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b"), bdCol, hdrBg);
            for (const auto &dr : diffRows) {
                const QString newCol = (dr.kind == AiDiffRow::Kind::Removed)
                    ? QStringLiteral("#ef4444")
                    : (dr.kind == AiDiffRow::Kind::Info ? (mDarkTheme ? QStringLiteral("#cbd5e1") : QStringLiteral("#334155"))
                                                        : (mDarkTheme ? QStringLiteral("#4ade80") : QStringLiteral("#15803d")));
                summaryHtml += QStringLiteral(
                    "<tr><td style='border:1px solid %1;'><b>%2</b></td>"
                    "<td style='border:1px solid %1; color:#94a3b8;'>%3</td>"
                    "<td style='border:1px solid %1; color:%4; font-weight:bold;'>%5</td></tr>")
                    .arg(bdCol, dr.field.toHtmlEscaped(), dr.oldValue.toHtmlEscaped(), newCol, dr.newValue.toHtmlEscaped());
            }
            summaryHtml += QStringLiteral("</table>");
            mFilePreviewView->setHtml(summaryHtml);
            mDetailsTabs->setTabText(0, tr("👁 Сводка изменений"));
        }
    }

    mDetailsTabs->setTabText(1, tr("⇄ Карточка: Было → Станет (%1)").arg(diffRows.size()));
    if (hasVisualPreview && mDetailsTabs->currentIndex() != 2) {
        mDetailsTabs->setCurrentIndex(0);
    }
}
