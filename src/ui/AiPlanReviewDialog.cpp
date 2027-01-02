#include "AiPlanReviewDialog.h"
#include "AiDialogTheme.h"
#include "AiAgentService.h"
#include "AiCadOfficeEngine.h"
#include "AiDwgEngine.h"
#include "AiEngineeringTools.h"
#include "AiExcelProEngine.h"
#include "AiHostBridge.h"
#include "AiImageViewerDialog.h"
#include "AiMarkdownViewer.h"
#include "AiToolAccessPolicy.h"
#include "AiToolCancellation.h"
#include "documents/AiNativeOfficeRenderer.h"
#include "documents/AiPdfDocumentReader.h"
#include "documents/AiPdfVisualDiffEngine.h"
#include "engineering/AiIfc3dSceneRenderer.h"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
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
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QScreen>
#include <QShowEvent>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyleOptionComboBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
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

bool is3dModelExtension(const QString &extLower)
{
    return extLower == QLatin1String("ifc") ||
           extLower == QLatin1String("step") ||
           extLower == QLatin1String("stp") ||
           extLower == QLatin1String("stl") ||
           extLower == QLatin1String("obj");
}

QImage decodeRedlineDataUrl(const QString &dataUrl)
{
    const int comma = dataUrl.indexOf(QLatin1Char(','));
    if (comma < 0) return {};
    const QByteArray raw = QByteArray::fromBase64(dataUrl.mid(comma + 1).toLatin1());
    if (raw.isEmpty()) return {};
    QImage img;
    img.loadFromData(raw, "PNG");
    return img;
}

QString resolveBeforeLocalFileForAction(const AiStagedAction &action)
{
    const QString afterFp = action.previewFilePath.trimmed();
    const QString cleanAfter = afterFp.isEmpty() ? QString() : QDir::cleanPath(QFileInfo(afterFp).absoluteFilePath());
    for (const char *k : {"_overlay_target_path", "target_path", "file_path", "output_path", "old_file_path", "before_file_path"}) {
        const QString cand = action.arguments.value(QLatin1String(k)).toString().trimmed();
        if (cand.isEmpty() || !QFileInfo::exists(cand) || !QFileInfo(cand).isFile()) continue;
        const QString cleanCand = QDir::cleanPath(QFileInfo(cand).absoluteFilePath());
        if (cleanAfter.isEmpty() || cleanCand.compare(cleanAfter, Qt::CaseInsensitive) != 0) {
            return cleanCand;
        }
    }
    return {};
}

struct Plan3dDeltaInfo {
    bool valid = false;
    bool hasBefore = false;
    int oldBodies = 0;
    int newBodies = 0;
    double oldDx = 0.0, oldDy = 0.0, oldDz = 0.0; // metres
    double newDx = 0.0, newDy = 0.0, newDz = 0.0; // metres
    bool displayInMm = true;
    QStringList addedNames;
    QStringList removedNames;
    QString compactSummary;
};

QString format3dSizeTriplet(double dxM, double dyM, double dzM, bool inMm)
{
    const double mult = inMm ? 1000.0 : 1.0;
    const int prec = inMm ? 1 : 3;
    const QString unit = inMm ? QStringLiteral("мм") : QStringLiteral("м");
    return QStringLiteral("%1 × %2 × %3 %4")
        .arg(QString::number(dxM * mult, 'f', prec),
             QString::number(dyM * mult, 'f', prec),
             QString::number(dzM * mult, 'f', prec),
             unit);
}

QString format3dDeltaTriplet(double ddxM, double ddyM, double ddzM, bool inMm)
{
    const double mult = inMm ? 1000.0 : 1.0;
    const int prec = inMm ? 1 : 3;
    const QString unit = inMm ? QStringLiteral("мм") : QStringLiteral("м");
    auto fmtSigned = [mult, prec](double v) {
        const double s = v * mult;
        const QString sign = (s > 1e-6) ? QStringLiteral("+") : QString();
        return sign + QString::number(s, 'f', prec);
    };
    return QStringLiteral("ΔX %1 × ΔY %2 × ΔZ %3 %4")
        .arg(fmtSigned(ddxM), fmtSigned(ddyM), fmtSigned(ddzM), unit);
}

Plan3dDeltaInfo computePlan3dDelta(const AiIfc3dScene &beforeScene,
                                   bool hasBefore,
                                   const AiIfc3dScene &afterScene)
{
    Plan3dDeltaInfo info;
    if (!afterScene.isValid()) return info;
    info.valid = true;
    info.hasBefore = hasBefore && beforeScene.isValid();
    info.oldBodies = info.hasBefore ? beforeScene.elementCount() : 0;
    info.newBodies = afterScene.elementCount();

    const AiAabb3d nb = afterScene.bounds();
    if (nb.valid) {
        info.newDx = qMax(0.0, nb.max.x - nb.min.x);
        info.newDy = qMax(0.0, nb.max.y - nb.min.y);
        info.newDz = qMax(0.0, nb.max.z - nb.min.z);
    }
    if (info.hasBefore) {
        const AiAabb3d ob = beforeScene.bounds();
        if (ob.valid) {
            info.oldDx = qMax(0.0, ob.max.x - ob.min.x);
            info.oldDy = qMax(0.0, ob.max.y - ob.min.y);
            info.oldDz = qMax(0.0, ob.max.z - ob.min.z);
        }
    }
    const double maxDimM = qMax(qMax(info.newDx, info.newDy),
                                qMax(info.newDz, qMax(info.oldDx, qMax(info.oldDy, info.oldDz))));
    info.displayInMm = (afterScene.isMeshModel() || maxDimM < 10.0);

    auto elementDisplayName = [](const AiIfc3dElementSummary &el, int idx) -> QString {
        QString n = el.name.trimmed();
        if (n.isEmpty()) n = el.ifcClass.trimmed();
        if (n.isEmpty()) n = el.globalId.trimmed();
        if (n.isEmpty()) n = QStringLiteral("Тело #%1").arg(idx + 1);
        return n;
    };

    QMap<QString, int> oldCounts;
    QMap<QString, int> newCounts;
    if (info.hasBefore) {
        const auto &bEls = beforeScene.elements();
        for (int i = 0; i < bEls.size(); ++i) {
            oldCounts[elementDisplayName(bEls.at(i), i)] += 1;
        }
    }
    const auto &aEls = afterScene.elements();
    for (int i = 0; i < aEls.size(); ++i) {
        newCounts[elementDisplayName(aEls.at(i), i)] += 1;
    }

    for (auto it = newCounts.cbegin(); it != newCounts.cend(); ++it) {
        const int diff = it.value() - oldCounts.value(it.key(), 0);
        if (diff > 0) {
            info.addedNames.append(diff > 1 ? QStringLiteral("%1 (×%2)").arg(it.key()).arg(diff) : it.key());
        }
    }
    for (auto it = oldCounts.cbegin(); it != oldCounts.cend(); ++it) {
        const int diff = it.value() - newCounts.value(it.key(), 0);
        if (diff > 0) {
            info.removedNames.append(diff > 1 ? QStringLiteral("%1 (×%2)").arg(it.key()).arg(diff) : it.key());
        }
    }

    QStringList parts;
    if (info.hasBefore) {
        parts << QStringLiteral("3D Было → Стало: тел %1 → %2").arg(info.oldBodies).arg(info.newBodies);
        parts << format3dDeltaTriplet(info.newDx - info.oldDx, info.newDy - info.oldDy, info.newDz - info.oldDz, info.displayInMm);
        if (!info.addedNames.isEmpty()) {
            parts << QStringLiteral("+добавлено: %1").arg(info.addedNames.mid(0, 6).join(QStringLiteral(", ")));
        }
        if (!info.removedNames.isEmpty()) {
            parts << QStringLiteral("−удалено: %1").arg(info.removedNames.mid(0, 6).join(QStringLiteral(", ")));
        }
    } else {
        parts << QStringLiteral("3D модель: тел %1 · габариты %2")
                     .arg(info.newBodies)
                     .arg(format3dSizeTriplet(info.newDx, info.newDy, info.newDz, info.displayInMm));
    }
    info.compactSummary = parts.join(QStringLiteral(" | "));
    return info;
}

} // namespace

QList<AiDiffRow> AiPlanReviewDialog::buildDiffRows(const AiStagedAction &action)
{
    QList<AiDiffRow> rows;
    const QString tool = action.toolName;
    const QJsonObject &a = action.arguments;

    // 0. Allow active host bridge (e.g. VProject DB) to supply live Before -> After rows
    QList<AiHostDiffRow> hostRows;
    if (AiHostRegistry::host()->buildHostPlanDiffRows(tool, a, hostRows)) {
        for (const AiHostDiffRow &hr : hostRows) {
            AiDiffRow r;
            r.field = hr.field;
            r.oldValue = hr.oldValue;
            r.newValue = hr.newValue;
            r.kind = static_cast<AiDiffRow::Kind>(static_cast<int>(hr.kind));
            rows.append(r);
        }
        return rows;
    }

    auto addRow = [&](const QString &field, const QString &oldV, const QString &newV, AiDiffRow::Kind k) {
        rows.append(AiDiffRow{field, oldV, newV, k});
    };

    // 0b. S2-06: Semantic "Before -> After" table for project_twin.json
    const QString twinTargetPath = a.value(QStringLiteral("_overlay_target_path")).toString(
        a.value(QStringLiteral("output_path")).toString(a.value(QStringLiteral("file_path")).toString())).trimmed();
    const bool isTwinCard =
        (tool == QLatin1String("save_project_twin")) ||
        (tool == QLatin1String("apply_twin_patch")) ||
        (tool == QLatin1String("route_3d_connections")) ||
        twinTargetPath.endsWith(QStringLiteral("project_twin.json"), Qt::CaseInsensitive) ||
        action.previewFilePath.endsWith(QStringLiteral("project_twin.json"), Qt::CaseInsensitive);
    if (isTwinCard) {
        auto readJsonObj = [](const QString &p) -> QJsonObject {
            if (p.isEmpty() || !QFileInfo::exists(p)) return {};
            QFile f(p);
            if (!f.open(QIODevice::ReadOnly)) return {};
            const QJsonDocument d = QJsonDocument::fromJson(f.readAll());
            return d.isObject() ? d.object() : QJsonObject{};
        };
        const QJsonObject oldTwin = readJsonObj(twinTargetPath);
        QJsonObject newTwin = a.value(QStringLiteral("twin_json")).toObject();
        if (newTwin.isEmpty() && !action.previewFilePath.trimmed().isEmpty()) {
            newTwin = readJsonObj(action.previewFilePath.trimmed());
        }
        if (!newTwin.isEmpty()) {
            const bool hadOld = !oldTwin.isEmpty();
            auto compareField = [&](const QString &label, const QString &oldS, const QString &newS) {
                if (oldS.isEmpty() && newS.isEmpty()) return;
                if (oldS == newS) {
                    addRow(label, oldS, newS, AiDiffRow::Kind::Info);
                } else {
                    addRow(label,
                           oldS.isEmpty() ? QStringLiteral("—") : oldS,
                           newS.isEmpty() ? QStringLiteral("(удалено)") : newS,
                           oldS.isEmpty() ? AiDiffRow::Kind::Added
                                          : (newS.isEmpty() ? AiDiffRow::Kind::Removed : AiDiffRow::Kind::Changed));
                }
            };
            auto sumRoomArea = [](const QJsonObject &t) -> double {
                double area = 0.0;
                for (const QJsonValue &lv : t.value(QStringLiteral("levels")).toArray()) {
                    for (const QJsonValue &rv : lv.toObject().value(QStringLiteral("rooms")).toArray()) {
                        area += rv.toObject().value(QStringLiteral("area_m2")).toDouble(0.0);
                    }
                }
                for (const QJsonValue &rv : t.value(QStringLiteral("rooms")).toArray()) {
                    area += rv.toObject().value(QStringLiteral("area_m2")).toDouble(0.0);
                }
                return area;
            };
            auto countRooms = [](const QJsonObject &t) -> int {
                int cnt = t.value(QStringLiteral("rooms")).toArray().size();
                for (const QJsonValue &lv : t.value(QStringLiteral("levels")).toArray()) {
                    cnt += lv.toObject().value(QStringLiteral("rooms")).toArray().size();
                }
                return cnt;
            };

            const QJsonObject oldProj = oldTwin.value(QStringLiteral("project")).toObject();
            const QJsonObject newProj = newTwin.value(QStringLiteral("project")).toObject();
            compareField(QStringLiteral("Проект · Название"),
                         oldProj.value(QStringLiteral("name")).toString(),
                         newProj.value(QStringLiteral("name")).toString());
            compareField(QStringLiteral("Проект · Шифр"),
                         oldProj.value(QStringLiteral("code")).toString(),
                         newProj.value(QStringLiteral("code")).toString());
            compareField(QStringLiteral("Домен модели"),
                         oldTwin.value(QStringLiteral("domain")).toString(),
                         newTwin.value(QStringLiteral("domain")).toString());

            const int oldLevels = oldTwin.value(QStringLiteral("levels")).toArray().size();
            const int newLevels = newTwin.value(QStringLiteral("levels")).toArray().size();
            compareField(QStringLiteral("Этажи (levels)"),
                         hadOld ? QString::number(oldLevels) : QString(),
                         QString::number(newLevels));

            const int oldRooms = countRooms(oldTwin);
            const int newRooms = countRooms(newTwin);
            compareField(QStringLiteral("Помещения (rooms)"),
                         hadOld ? QString::number(oldRooms) : QString(),
                         QString::number(newRooms));

            const double oldArea = sumRoomArea(oldTwin);
            const double newArea = sumRoomArea(newTwin);
            if (oldArea > 0.0 || newArea > 0.0) {
                compareField(QStringLiteral("Суммарная площадь, м²"),
                             hadOld ? QString::number(oldArea, 'f', 1) : QString(),
                             QString::number(newArea, 'f', 1));
            }

            // Semantic diff of remaining top-level sections (arrays / objects / scalars)
            QSet<QString> allKeys;
            for (const QString &k : oldTwin.keys()) allKeys.insert(k);
            for (const QString &k : newTwin.keys()) allKeys.insert(k);
            QStringList sortedKeys = allKeys.values();
            std::sort(sortedKeys.begin(), sortedKeys.end());
            for (const QString &k : sortedKeys) {
                if (k == QLatin1String("project") || k == QLatin1String("domain") ||
                    k == QLatin1String("levels") || k == QLatin1String("rooms")) {
                    continue;
                }
                const QJsonValue ov = oldTwin.value(k);
                const QJsonValue nv = newTwin.value(k);
                if (ov == nv) continue;
                auto summarizeVal = [](const QJsonValue &v) -> QString {
                    if (v.isUndefined() || v.isNull()) return {};
                    if (v.isArray()) return QStringLiteral("%1 элем.").arg(v.toArray().size());
                    if (v.isObject()) return QStringLiteral("%1 полей").arg(v.toObject().size());
                    return prettyVal(v);
                };
                compareField(QStringLiteral("Twin · %1").arg(k), summarizeVal(ov), summarizeVal(nv));
            }
            if (!rows.isEmpty()) return rows;
        }
    }

    // 0c. W5-3-04: Structured "Before -> After" summary for staged PDF documents (changed pages & changedRegions)
    {
        const QString afterFp = action.previewFilePath.trimmed();
        const QString ext = QFileInfo(afterFp).suffix().toLower();
        if (!afterFp.isEmpty() && QFileInfo::exists(afterFp) && ext == QLatin1String("pdf")) {
            const QString beforePdf = resolveBeforeLocalFileForAction(action);
            if (!beforePdf.isEmpty()) {
                AiPdfDiffRequest dReq;
                dReq.oldPdfPath = beforePdf;
                dReq.newPdfPath = afterFp;
                dReq.includeImages = false;
                dReq.renderDpi = 85;
                AiPdfDiffResult dRes;
                if (AiPdfVisualDiffEngine::comparePdf(dReq, dRes) && dRes.ok) {
                    addRow(QStringLiteral("PDF · Страниц"),
                           QString::number(dRes.oldPageCount),
                           QString::number(dRes.newPageCount),
                           dRes.oldPageCount == dRes.newPageCount ? AiDiffRow::Kind::Info : AiDiffRow::Kind::Changed);
                    int changedPages = 0;
                    int totalRegions = 0;
                    for (const AiPdfPageDiff &pd : dRes.pages) {
                        if (pd.status != QLatin1String("unchanged")) {
                            ++changedPages;
                            totalRegions += pd.regionsTotal > 0 ? pd.regionsTotal : pd.regions.size();
                        }
                    }
                    addRow(QStringLiteral("PDF · Изменённых листов"),
                           QStringLiteral("—"),
                           dRes.identical ? QStringLiteral("0 (идентично)") : QString::number(changedPages),
                           dRes.identical ? AiDiffRow::Kind::Info : AiDiffRow::Kind::Changed);
                    addRow(QStringLiteral("PDF · Изменённых областей (changedRegions)"),
                           QStringLiteral("0"),
                           QString::number(totalRegions),
                           totalRegions > 0 ? AiDiffRow::Kind::Changed : AiDiffRow::Kind::Info);
                    int shown = 0;
                    for (const AiPdfPageDiff &pd : dRes.pages) {
                        if (pd.status == QLatin1String("unchanged") || shown++ >= 12) continue;
                        const QString sheetTag = QStringLiteral("PDF · Лист %1 → %2")
                                                     .arg(pd.oldPage > 0 ? QString::number(pd.oldPage) : QStringLiteral("—"),
                                                          pd.newPage > 0 ? QString::number(pd.newPage) : QStringLiteral("—"));
                        const QString newDesc = QStringLiteral("%1 · обл.: %2 · Δ %3%%4")
                                                    .arg(pd.status)
                                                    .arg(pd.regions.size())
                                                    .arg(QString::number(pd.changedPixelRatio * 100.0, 'f', 2),
                                                         pd.sheetCode.isEmpty() ? QString() : QStringLiteral(" · ") + pd.sheetCode);
                        const AiDiffRow::Kind rk = (pd.status == QLatin1String("added"))
                            ? AiDiffRow::Kind::Added
                            : ((pd.status == QLatin1String("removed")) ? AiDiffRow::Kind::Removed : AiDiffRow::Kind::Changed);
                        addRow(sheetTag,
                               pd.oldPage > 0 ? QStringLiteral("Стр. %1").arg(pd.oldPage) : QStringLiteral("(отсутствовал)"),
                               newDesc, rk);
                    }
                    if (!rows.isEmpty()) return rows;
                }
            }
        }
    }

    // 0d. W5-3-04: Structured "Before -> After" component & bounds delta table for 3D models (.ifc/.step/.stp/.stl/.obj)
    {
        const QString afterFp = action.previewFilePath.trimmed();
        const QString ext = QFileInfo(afterFp).suffix().toLower();
        if (!afterFp.isEmpty() && QFileInfo::exists(afterFp) && is3dModelExtension(ext)) {
            AiIfc3dScene afterScene;
            if (afterScene.loadModelFile(afterFp)) {
                const QString beforeFp = resolveBeforeLocalFileForAction(action);
                AiIfc3dScene beforeScene;
                const bool hasBefore = !beforeFp.isEmpty() && beforeScene.loadModelFile(beforeFp);
                const Plan3dDeltaInfo delta = computePlan3dDelta(beforeScene, hasBefore, afterScene);
                if (delta.valid) {
                    addRow(QStringLiteral("3D · Тел / компонентов"),
                           delta.hasBefore ? QString::number(delta.oldBodies) : QStringLiteral("—"),
                           QString::number(delta.newBodies),
                           !delta.hasBefore ? AiDiffRow::Kind::Added
                                            : (delta.oldBodies == delta.newBodies ? AiDiffRow::Kind::Info : AiDiffRow::Kind::Changed));
                    const QString oldSizeStr = delta.hasBefore
                        ? format3dSizeTriplet(delta.oldDx, delta.oldDy, delta.oldDz, delta.displayInMm)
                        : QStringLiteral("—");
                    const QString newSizeStr = format3dSizeTriplet(delta.newDx, delta.newDy, delta.newDz, delta.displayInMm);
                    const bool dimsChanged = delta.hasBefore &&
                        (qAbs(delta.newDx - delta.oldDx) > 1e-5 ||
                         qAbs(delta.newDy - delta.oldDy) > 1e-5 ||
                         qAbs(delta.newDz - delta.oldDz) > 1e-5);
                    addRow(QStringLiteral("3D · Габариты (X × Y × Z)"),
                           oldSizeStr,
                           newSizeStr,
                           !delta.hasBefore ? AiDiffRow::Kind::Added
                                            : (dimsChanged ? AiDiffRow::Kind::Changed : AiDiffRow::Kind::Info));
                    if (delta.hasBefore) {
                        addRow(QStringLiteral("3D · Дельта габаритов (ΔX × ΔY × ΔZ)"),
                               QStringLiteral("0"),
                               format3dDeltaTriplet(delta.newDx - delta.oldDx,
                                                    delta.newDy - delta.oldDy,
                                                    delta.newDz - delta.oldDz,
                                                    delta.displayInMm),
                               dimsChanged ? AiDiffRow::Kind::Changed : AiDiffRow::Kind::Info);
                    }
                    if (!delta.addedNames.isEmpty()) {
                        addRow(QStringLiteral("3D · Добавленные компоненты"),
                               QStringLiteral("—"),
                               delta.addedNames.join(QStringLiteral(", ")),
                               AiDiffRow::Kind::Added);
                    }
                    if (!delta.removedNames.isEmpty()) {
                        addRow(QStringLiteral("3D · Удалённые компоненты"),
                               delta.removedNames.join(QStringLiteral(", ")),
                               QStringLiteral("(удалено)"),
                               AiDiffRow::Kind::Removed);
                    }
                    if (!rows.isEmpty()) return rows;
                }
            }
        }
    }

    // 1. Project Card (standalone fallback without DB)
    if (tool == "update_project_card") {
        if (a.value("create_from_template_if_missing").toBool(true)) {
            addRow(QStringLiteral("Карточка проекта"), QStringLiteral("(не создана)"),
                   QStringLiteral("Будет создана из шаблона организации"), AiDiffRow::Kind::Added);
        }
        for (const QJsonValue &fv : a.value("fields").toArray()) {
            const QJsonObject fo = fv.toObject();
            const QString name = fo.value("prop_name").toString().trimmed();
            const QString lbl = fo.value("doc_label").toString().trimmed();
            const QString newVal = prettyVal(fo.value("prop_value"));
            addRow(name.isEmpty() ? lbl : name,
                   QStringLiteral("—"),
                   newVal.isEmpty() ? QStringLiteral("(очистить)") : newVal,
                   AiDiffRow::Kind::Added);
        }
        return rows;
    }

    if (tool == QLatin1String("propagate_project_changes")) {
        addRow(QStringLiteral("Project Twin"),
               QStringLiteral("Устаревшие артефакты"),
               a.value(QStringLiteral("file_path")).toString(),
               AiDiffRow::Kind::Info);
        addRow(QStringLiteral("Механизм выпуска"),
               QStringLiteral("Черновик в песочнице"),
               QStringLiteral("AiDraftTransaction (атомарная замена)"),
               AiDiffRow::Kind::Added);
        addRow(QStringLiteral("Пользовательские слои"),
               QStringLiteral("Существующие DWG"),
               QStringLiteral("Слои не-IR_* сохраняются без потерь"),
               AiDiffRow::Kind::Info);
        const QJsonArray stagedArts = a.value(QStringLiteral("_staged_artifacts")).toArray();
        for (const QJsonValue &av : stagedArts) {
            const QJsonObject ao = av.toObject();
            const QString lid = ao.value(QStringLiteral("logical_id")).toString();
            const QString rel = ao.value(QStringLiteral("path")).toString();
            const QString act = ao.value(QStringLiteral("action")).toString();
            const QString status = ao.value(QStringLiteral("status")).toString();
            addRow(QStringLiteral("Артефакт · %1").arg(lid),
                   act.isEmpty() ? status : act,
                   rel,
                   status == QLatin1String("skipped") ? AiDiffRow::Kind::Info : AiDiffRow::Kind::Changed);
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
        auto *host = AiHostRegistry::host();
        for (const QJsonValue &iv : items) {
            const QJsonObject u = iv.toObject();
            const int plotId = u.value("plot_id").toInt(0);
            AiHostDocumentInfo docInfo;
            const bool hasDoc = (plotId > 0) && host->getDocumentInfo(plotId, docInfo);
            const QString prefix = items.size() > 1 ? QStringLiteral("Док. #%1 · ").arg(plotId) : QString();
            const int newTypeId = u.value("type_id").toInt(u.value("id_type").toInt(0));
            const QString leafHint = !u.value("tree_leaf_name").toString().trimmed().isEmpty()
                ? u.value("tree_leaf_name").toString().trimmed()
                : u.value("tree_path").toString().trimmed();
            if (newTypeId > 0 || !leafHint.isEmpty()) {
                const QString oldBranch = hasDoc ? AiCadOfficeEngine::resolveTreeLeafPath(docInfo.typeId) : QString();
                const QString oldDisp = oldBranch.isEmpty()
                    ? (hasDoc ? QStringLiteral("#%1").arg(docInfo.typeId) : QStringLiteral("—"))
                    : QStringLiteral("%1 (#%2)").arg(oldBranch).arg(docInfo.typeId);
                if (newTypeId > 0) {
                    QString newTp, err;
                    const bool valid = hasDoc
                        ? AiCadOfficeEngine::validateTreeLeafForProject(docInfo.projectId, newTypeId, &newTp, &err)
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
                if (hasDoc) {
                    if (fm.first == "code") oldV = docInfo.code;
                    else if (fm.first == "sheet") oldV = docInfo.sheet;
                    else if (fm.first == "stage") oldV = docInfo.stage;
                    else if (fm.first == "section") oldV = docInfo.section;
                    else if (fm.first == "name_top") oldV = docInfo.nameTop;
                    else if (fm.first == "name") oldV = docInfo.name;
                    else if (fm.first == "notes") oldV = docInfo.notes;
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
            AiHostDocumentInfo docInfo;
            const bool hasDoc = AiHostRegistry::host()->getDocumentInfo(plotId, docInfo);
            const bool createNewVer = (tool == "create_document_version") || a.value("create_new_version").toBool(true);
            const QString branchPath = hasDoc ? AiCadOfficeEngine::resolveTreeLeafPath(docInfo.typeId) : QString();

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
                if (hasDoc) {
                    const AiNextVersionInfo nv = AiCadOfficeEngine::computeNextDocumentVersion(
                        docInfo.versionInt, docInfo.versionExt, docInfo.isSent, docInfo.isXrefGroup, docInfo.projectVerLen);
                    const QString newVInt = a.value("version_int").toString().trimmed().isEmpty()
                        ? nv.versionInt : a.value("version_int").toString().trimmed();
                    const QString newVExt = a.value("version_ext").toString().trimmed().isEmpty()
                        ? nv.versionExt : a.value("version_ext").toString().trimmed();
                    addRow(QStringLiteral("Внутренняя версия"), docInfo.versionInt, newVInt, AiDiffRow::Kind::Changed);
                    addRow(QStringLiteral("Внешняя версия"), docInfo.versionExt, newVExt,
                           docInfo.versionExt == newVExt ? AiDiffRow::Kind::Info : AiDiffRow::Kind::Changed);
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
                       QStringLiteral("Обновление файла внутри текущей версии"),
                       AiDiffRow::Kind::Changed);
                if (!branchPath.isEmpty()) {
                    addRow(QStringLiteral("Ветка дерева проекта"), branchPath, branchPath, AiDiffRow::Kind::Info);
                }
            }
            const QString oldFile = hasDoc
                ? QStringLiteral("v%1 (%2.%3)").arg(docInfo.fileVersionMax).arg(docInfo.code, docInfo.extension)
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

    if (tool == "delete_technical_spec" || tool == "delete_consist_volume" || tool == "delete_approval") {
        addRow(QStringLiteral("Удаление записи"), action.summary, QStringLiteral("Будет удалена"), AiDiffRow::Kind::Removed);
        return rows;
    }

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

    // 7b. ECO01–ECO03 workspace file / AutoCAD script / layer state actions.
    if (tool == QLatin1String("save_local_file") || tool == QLatin1String("write_workspace_file")) {
        const QString draft = a.value(QStringLiteral("file_path")).toString().trimmed();
        const QString target = tool == QLatin1String("save_local_file")
            ? a.value(QStringLiteral("target_path")).toString().trimmed()
            : a.value(QStringLiteral("output_path")).toString().trimmed();
        const bool existedBefore = a.value(QStringLiteral("existed_before")).toBool(
            !target.isEmpty() && QFileInfo::exists(target));
        const int revCount = a.value(QStringLiteral("revision_count")).toInt(1);
        const QString origSha = a.value(QStringLiteral("original_sha256")).toString().left(12);
        const QString draftSha = a.value(QStringLiteral("draft_sha256")).toString().left(12);
        addRow(QStringLiteral("Целевой файл в рабочей папке"),
               existedBefore ? QStringLiteral("Существующий файл") : QStringLiteral("Отсутствует (новый)"),
               QDir::toNativeSeparators(target.isEmpty() ? draft : target),
               existedBefore ? AiDiffRow::Kind::Changed : AiDiffRow::Kind::Added);
        if (revCount > 1 || !draftSha.isEmpty()) {
            QStringList toolHist;
            for (const QJsonValue &tv : a.value(QStringLiteral("tool_history")).toArray()) {
                toolHist << tv.toString();
            }
            const QString beforeDesc = existedBefore
                ? QStringLiteral("SHA-256: %1… (%2 Б)")
                      .arg(origSha.isEmpty() ? QStringLiteral("—") : origSha)
                      .arg(static_cast<qint64>(a.value(QStringLiteral("original_size_bytes")).toDouble(0)))
                : QStringLiteral("—");
            const QString afterDesc = QStringLiteral("SHA-256: %1… (%2 Б · правок за ход: %3%4)")
                                          .arg(draftSha.isEmpty() ? QStringLiteral("—") : draftSha)
                                          .arg(static_cast<qint64>(a.value(QStringLiteral("draft_size_bytes")).toDouble(QFileInfo(draft).size())))
                                          .arg(revCount)
                                          .arg(toolHist.isEmpty() ? QString() : QStringLiteral(" · ") + toolHist.join(QStringLiteral(" → ")));
            addRow(QStringLiteral("Состояние файла (Было → Стало)"), beforeDesc, afterDesc,
                   existedBefore ? AiDiffRow::Kind::Changed : AiDiffRow::Kind::Added);
        }
        if (!draft.isEmpty()) {
            addRow(QStringLiteral("Черновик (temp)"), QStringLiteral("—"), QDir::toNativeSeparators(draft), AiDiffRow::Kind::Info);
            QFile pf(draft);
            if (pf.open(QIODevice::ReadOnly)) {
                QByteArray raw = pf.read(12000);
                if (!raw.contains('\0')) {
                    addRow(QStringLiteral("Содержимое (фрагмент)"), QStringLiteral("—"),
                           QString::fromUtf8(raw), AiDiffRow::Kind::Info);
                } else {
                    addRow(QStringLiteral("Содержимое"), QStringLiteral("—"),
                           tr("Бинарный файл, %1 КБ").arg(qMax<qint64>(1, QFileInfo(draft).size() / 1024)),
                           AiDiffRow::Kind::Info);
                }
            }
        }
        if (tool == QLatin1String("write_workspace_file")) {
            addRow(QStringLiteral("Кодировка / переводы строк"),
                   QStringLiteral("—"),
                   QStringLiteral("%1 · %2").arg(a.value(QStringLiteral("encoding")).toString(QStringLiteral("utf-8")),
                                                a.value(QStringLiteral("line_endings")).toString(QStringLiteral("preserve"))),
                   AiDiffRow::Kind::Info);
        }
        return rows;
    }

    if (tool == QLatin1String("run_autocad_script")) {
        addRow(QStringLiteral("Входной чертёж (изолированная копия)"), QStringLiteral("—"),
               a.value(QStringLiteral("file_path")).toString().isEmpty()
                   ? QStringLiteral("(пустой чертёж / шаблон)")
                   : QDir::toNativeSeparators(a.value(QStringLiteral("file_path")).toString()),
               AiDiffRow::Kind::Info);
        addRow(QStringLiteral("Целевой файл"), QStringLiteral("—"),
               QDir::toNativeSeparators(a.value(QStringLiteral("output_path")).toString(
                   a.value(QStringLiteral("output_path")).toString())),
               AiDiffRow::Kind::Added);
        QStringList masks;
        for (const QJsonValue &v : a.value(QStringLiteral("collect_files")).toArray()) masks << v.toString();
        if (!masks.isEmpty()) {
            addRow(QStringLiteral("Дополнительные файлы (collect_files)"), QStringLiteral("—"),
                   masks.join(QStringLiteral(", ")), AiDiffRow::Kind::Added);
        }
        addRow(QStringLiteral("Таймаут, сек"), QStringLiteral("—"),
               QString::number(a.value(QStringLiteral("timeout_sec")).toInt(120)), AiDiffRow::Kind::Info);
        const QString script = a.value(QStringLiteral("script_content")).toString();
        if (!script.isEmpty()) {
            addRow(QStringLiteral("script_content (полный текст)"), QStringLiteral("—"), script, AiDiffRow::Kind::Added);
        }
        const QString lisp = a.value(QStringLiteral("lisp_content")).toString();
        if (!lisp.isEmpty()) {
            addRow(QStringLiteral("lisp_content (полный текст)"), QStringLiteral("—"), lisp, AiDiffRow::Kind::Added);
        }
        return rows;
    }

    if (tool == QLatin1String("manage_dwg_layer_state")) {
        const QString act = a.value(QStringLiteral("action")).toString(QStringLiteral("export"));
        addRow(QStringLiteral("Действие .las"), QStringLiteral("—"), act, AiDiffRow::Kind::Info);
        for (const char *k : {"file_path", "las_path", "output_path", "state_name"}) {
            const QString v = a.value(QLatin1String(k)).toString().trimmed();
            if (!v.isEmpty()) addRow(QString::fromLatin1(k), QStringLiteral("—"), QDir::toNativeSeparators(v), AiDiffRow::Kind::Info);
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
        {"text", QStringLiteral("Текст сообщения")},
        {"output_path", QStringLiteral("Файл результата")},
        {"target_path", QStringLiteral("Файл результата")},
        {"output_dir", QStringLiteral("Папка результата")},
        {"folder_path", QStringLiteral("Папка")},
        {"project_root", QStringLiteral("Папка проекта")},
        {"template_path", QStringLiteral("Шаблон")},
        {"headers", QStringLiteral("Заголовки столбцов")},
        {"rows", QStringLiteral("Строки таблицы")},
        {"sheet", QStringLiteral("Лист")},
        {"sheet_name", QStringLiteral("Имя листа")},
        {"sheet_format", QStringLiteral("Формат листа")},
        {"items", QStringLiteral("Позиции")},
        {"blocks", QStringLiteral("Содержание документа")},
        {"replacements", QStringLiteral("Замены текста")},
        {"layers", QStringLiteral("Слои")},
        {"layout", QStringLiteral("Лист чертежа")},
        {"scale", QStringLiteral("Масштаб")},
        {"units", QStringLiteral("Единицы")},
        {"mode", QStringLiteral("Режим")},
        {"action", QStringLiteral("Действие")},
        {"name", QStringLiteral("Наименование")},
        {"code", QStringLiteral("Шифр")},
        {"section", QStringLiteral("Раздел")},
        {"organization", QStringLiteral("Организация")},
        {"project_name", QStringLiteral("Проект")},
        {"object_name", QStringLiteral("Объект")},
        {"cipher", QStringLiteral("Шифр")},
        {"author", QStringLiteral("Разработал")},
        {"plot_id", QStringLiteral("ID чертежа")},
        {"version_comment", QStringLiteral("Комментарий к версии")},
        {"also_export_pdf", QStringLiteral("Выпустить также PDF")},
        {"overwrite", QStringLiteral("Перезаписать файл")}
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

QString effectsText(AiToolEffects fx)
{
    static const QList<QPair<AiToolEffect, QString>> kNames = {
        {AiToolEffect::ReadInput, QObject::tr("читает файлы")},
        {AiToolEffect::CreateTempFile, QObject::tr("готовит черновик")},
        {AiToolEffect::ExportFile, QObject::tr("создаёт файл")},
        {AiToolEffect::MutateProject, QObject::tr("меняет данные проекта")},
        {AiToolEffect::ScheduleRead, QObject::tr("читает расписания")},
        {AiToolEffect::ScheduleMutate, QObject::tr("меняет расписания")},
        {AiToolEffect::Network, QObject::tr("обращается к сети")},
        {AiToolEffect::ExternalProcess, QObject::tr("запускает программу")},
        {AiToolEffect::ManagedLocalCad, QObject::tr("запускает CAD")},
        {AiToolEffect::LegacyArbitraryScript, QObject::tr("выполняет скрипт")},
        {AiToolEffect::UiInteraction, QObject::tr("открывает окно")}};
    QStringList parts;
    for (const auto &n : kNames) if (fx.testFlag(n.first)) parts << n.second;
    return parts.isEmpty() ? QObject::tr("ничего не меняет") : parts.join(QStringLiteral(", "));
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
            dark ? QStringLiteral("#4ade80") : QStringLiteral("#15803d"),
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
        QStringLiteral("▪"),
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

    void setSheets(const QString &beforePath,
                   const QString &afterPath,
                   const QString &customOverlayPath = QString())
    {
        const bool sameFiles = (mBeforePath == beforePath &&
                                mAfterPath == afterPath &&
                                mCustomOverlayPath == customOverlayPath &&
                                !mAfterPix.isNull());
        mBeforePath = beforePath;
        mAfterPath = afterPath;
        mCustomOverlayPath = customOverlayPath;
        mShowingBeforeBlink = false;

        if (!sameFiles) {
            mAfterImg = afterPath.isEmpty() ? QImage() : QImage(afterPath);
            mBeforeImg = beforePath.isEmpty() ? QImage() : QImage(beforePath);
            mCustomOverlayImg = customOverlayPath.isEmpty() ? QImage() : QImage(customOverlayPath);
            mAfterPix = mAfterImg.isNull() ? QPixmap() : QPixmap::fromImage(mAfterImg);
            mBeforePix = mBeforeImg.isNull() ? QPixmap() : QPixmap::fromImage(mBeforeImg);
            if (!mCustomOverlayImg.isNull()) {
                mDiffPix = QPixmap::fromImage(mCustomOverlayImg);
                mDiffComputed = true;
            } else {
                mDiffPix = QPixmap();
                mDiffComputed = false;
            }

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
    QImage beforeImage() const { return mBeforeImg; }
    QImage afterImage() const { return mAfterImg; }
    QImage overlayImage() const
    {
        if (!mCustomOverlayImg.isNull()) return mCustomOverlayImg;
        return mDiffPix.isNull() ? QImage() : mDiffPix.toImage();
    }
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
            drawBadgePill(QPointF(leftVp.left() + 10, 10),
                          AiHostRegistry::host()->isHostReady()
                              ? QObject::tr("БЫЛО (%1)").arg(AiHostRegistry::identity().storageLabelLoc)
                              : QObject::tr("БЫЛО (исходный файл)"),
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
                drawBadgePill(QPointF(10, 10),
                              AiHostRegistry::host()->isHostReady()
                                  ? QObject::tr("БЫЛО (текущая версия %1)").arg(AiHostRegistry::identity().storageLabelLoc)
                                  : QObject::tr("БЫЛО (исходная версия)"),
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
    QString mCustomOverlayPath;
    QImage mBeforeImg;
    QImage mAfterImg;
    QImage mCustomOverlayImg;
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
        mBadge = new QLabel(this);
        mBadge->setFixedSize(24, 24);
        mBadge->setAlignment(Qt::AlignCenter);
        mBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        {
            AiIcon bIcon = AiIcon::FileText;
            const QString ext = QFileInfo(act.previewFilePath).suffix().toLower();
            if (act.toolName.startsWith(QLatin1String("delete_"))) bIcon = AiIcon::Trash;
            else if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") || ext == QLatin1String("ifc") ||
                     ext == QLatin1String("step") || ext == QLatin1String("stp") || ext == QLatin1String("stl")) bIcon = AiIcon::Cube;
            else if (ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) bIcon = AiIcon::Sliders;
            else if (ext == QLatin1String("pdf")) bIcon = AiIcon::Book;
            else if (act.toolName.contains(QLatin1String("project")) || act.toolName.contains(QLatin1String("folder"))) bIcon = AiIcon::Folder;
            else if (act.toolName.contains(QLatin1String("correspondence")) || act.toolName.contains(QLatin1String("letter"))) bIcon = AiIcon::ChatAgent;
            mBadge->setPixmap(AiDialogTheme::icon(bIcon, QColor(bi.badgeFg), 14).pixmap(14, 14));
        }
        mBadge->setStyleSheet(QStringLiteral(
            "QLabel { border: none; background-color: %1; border-radius: 6px; }")
            .arg(bi.badgeBg));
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
        mTitleLabel->setTextFormat(Qt::PlainText); // the text comes from the model
        mTitleLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        mTitleLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        mTitleLabel->installEventFilter(this);

        mSubLabel = new QLabel(textCol);
        mSubLabel->setTextFormat(Qt::PlainText);
        mSubLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        mSubLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        mSubLabel->installEventFilter(this);

        tl->addWidget(mTitleLabel);
        tl->addWidget(mSubLabel);
        root->addWidget(textCol, 1);

        auto makeMicroBtn = [this](const QString &tip) {
            auto *b = new QToolButton(this);
            b->setToolTip(tip);
            b->setAutoRaise(false);
            b->setCursor(Qt::PointingHandCursor);
            b->setFixedSize(22, 22);
            b->setFocusPolicy(Qt::NoFocus);
            return b;
        };

        mEditBtn = makeMicroBtn(QObject::tr("Быстро изменить параметры (шифр, ветку дерева, лист, версию)"));
        mEditBtn->setVisible(canEdit);
        mOpenBtn = makeMicroBtn(QObject::tr("Открыть локальный файл во внешнем приложении"));
        mOpenBtn->setVisible(!act.previewFilePath.isEmpty() && QFileInfo::exists(act.previewFilePath));
        mRemoveBtn = makeMicroBtn(QObject::tr("Убрать это действие из плана"));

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
        const QColor actFg = prominent
            ? (mDark ? QColor(QStringLiteral("#dbeafe")) : QColor(QStringLiteral("#2563eb")))
            : (mDark ? QColor(QStringLiteral("#64748b")) : QColor(QStringLiteral("#94a3b8")));
        const QColor delFg = prominent
            ? (mDark ? QColor(QStringLiteral("#fca5a5")) : QColor(QStringLiteral("#dc2626")))
            : (mDark ? QColor(QStringLiteral("#64748b")) : QColor(QStringLiteral("#94a3b8")));

        AiDialogTheme::applyIconToolButton(mEditBtn, AiIcon::Edit, mDark, false, 22, 12, actFg, QColor(QStringLiteral("#ffffff")));
        AiDialogTheme::applyIconToolButton(mOpenBtn, AiIcon::ExternalLink, mDark, false, 22, 12, actFg, QColor(QStringLiteral("#ffffff")));
        AiDialogTheme::applyIconToolButton(mRemoveBtn, AiIcon::Close, mDark, true, 22, 11, delFg, QColor(QStringLiteral("#ffffff")));

        const QString blueBtnCss = QStringLiteral(
            "QToolButton { background-color:%1; border:%2; border-radius:5px; padding:0px; margin:0px; }"
            "QToolButton:hover { background-color:#2563eb; border:1px solid %3; }"
            "QToolButton:pressed { background-color:#1e40af; }")
            .arg(baseBg, baseBd, mDark ? QStringLiteral("#60a5fa") : QStringLiteral("#1d4ed8"));
        mEditBtn->setStyleSheet(blueBtnCss);
        mOpenBtn->setStyleSheet(blueBtnCss);

        mRemoveBtn->setStyleSheet(QStringLiteral(
            "QToolButton { background-color:%1; border:%2; border-radius:5px; padding:0px; margin:0px; }"
            "QToolButton:hover { background-color:#dc2626; border:1px solid %3; }"
            "QToolButton:pressed { background-color:#991b1b; }")
            .arg(baseBg, baseBd, mDark ? QStringLiteral("#f87171") : QStringLiteral("#b91c1c")));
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
    setWindowTitle(AiHostRegistry::host()->isHostReady()
        ? tr("Ревью и утверждение плана изменений (до сохранения %1)").arg(AiHostRegistry::identity().storageLabelLoc)
        : tr("Ревью и утверждение плана изменений (до сохранения на диск)"));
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
        AiHostRegistry::host()->isHostReady()
            ? tr("<b>Проверка черновика плана</b> — проверьте визуальные изменения и отметьте пункты для сохранения %1").arg(AiHostRegistry::identity().storageLabelLoc)
            : tr("<b>Проверка черновика плана</b> — проверьте визуальные изменения и отметьте пункты для сохранения на диск"),
        headerCard);
    hdrTitle->setWordWrap(true);

    mSelectionCountBadge = new QLabel(headerCard);
    mSelectionCountBadge->setObjectName(QStringLiteral("aiPlanCountBadge"));

    auto *selAllBtn = new QPushButton(tr("✓ Выбрать все"), headerCard);
    selAllBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    selAllBtn->setCursor(Qt::PointingHandCursor);
    selAllBtn->setFixedHeight(25);

    auto *selNoneBtn = new QPushButton(tr("Снять все"), headerCard);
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

    // Selected action summary (full width) + quick tool buttons row (never clips title vertically!)
    auto *detailHdrCol = new QVBoxLayout();
    detailHdrCol->setContentsMargins(0, 0, 0, 0);
    detailHdrCol->setSpacing(4);

    mDetailTitleLabel = new QLabel(rightCard);
    mDetailTitleLabel->setTextFormat(Qt::PlainText);
    mDetailTitleLabel->setWordWrap(true);
    mDetailTitleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    mDetailMetaLabel = new QLabel(rightCard);
    mDetailMetaLabel->setWordWrap(true);
    mDetailMetaLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    mVerificationBadge = new QLabel(rightCard);
    mVerificationBadge->setObjectName(QStringLiteral("aiPlanVerifyBadge"));
    mVerificationBadge->setWordWrap(true);
    mVerificationBadge->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    mVerificationBadge->setStyleSheet(QStringLiteral("font-size: 8pt; font-weight: 600;"));
    detailHdrCol->addWidget(mDetailTitleLabel);

    auto *detailActionRow = new QHBoxLayout();
    detailActionRow->setContentsMargins(0, 0, 0, 0);
    detailActionRow->setSpacing(5);

    auto *detailMetaCol = new QVBoxLayout();
    detailMetaCol->setContentsMargins(0, 0, 0, 0);
    detailMetaCol->setSpacing(1);
    detailMetaCol->addWidget(mDetailMetaLabel);
    detailMetaCol->addWidget(mVerificationBadge);
    detailActionRow->addLayout(detailMetaCol, 1);

    mEditParamsBtn = new QPushButton(tr("Параметры"), rightCard);
    mEditParamsBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Edit, mDarkTheme, false, 12));
    mEditParamsBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mEditParamsBtn->setCursor(Qt::PointingHandCursor);
    mEditParamsBtn->setFixedHeight(25);
    mEditParamsBtn->setToolTip(tr("Отредактировать ветку дерева, шифр, лист, версию или поля задания прямо здесь — без обращения к ИИ"));

    mFullscreenBtn = new QPushButton(tr("Весь экран"), rightCard);
    mFullscreenBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Search, mDarkTheme, false, 12));
    mFullscreenBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mFullscreenBtn->setCursor(Qt::PointingHandCursor);
    mFullscreenBtn->setFixedHeight(25);
    mFullscreenBtn->setToolTip(tr("Открыть превью листов и сравнение в полноэкранном просмотрщике (Lightbox)"));

    mOpenFileBtn = new QPushButton(tr("Открыть"), rightCard);
    mOpenFileBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::ExternalLink, mDarkTheme, false, 12));
    mOpenFileBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mOpenFileBtn->setCursor(Qt::PointingHandCursor);
    mOpenFileBtn->setFixedHeight(25);
    mOpenFileBtn->setToolTip(tr("Открыть локальный черновик файла во внешнем приложении"));

    mRevealFileBtn = new QPushButton(tr("В папке"), rightCard);
    mRevealFileBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Folder, mDarkTheme, false, 12));
    mRevealFileBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mRevealFileBtn->setCursor(Qt::PointingHandCursor);
    mRevealFileBtn->setFixedHeight(25);
    mRevealFileBtn->setToolTip(tr("Показать черновик файла в Проводнике Windows"));

    detailActionRow->addWidget(mEditParamsBtn, 0, Qt::AlignVCenter);
    detailActionRow->addWidget(mFullscreenBtn, 0, Qt::AlignVCenter);
    detailActionRow->addWidget(mOpenFileBtn, 0, Qt::AlignVCenter);
    detailActionRow->addWidget(mRevealFileBtn, 0, Qt::AlignVCenter);
    detailHdrCol->addLayout(detailActionRow);
    rightLay->addLayout(detailHdrCol, 0);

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
    mModeAfterOnlyBtn = makeModePill(tr("Станет"), tr("Показать только новый черновик"));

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

    mVisualDiagLabel = new QLabel(mCanvasContainer);
    mVisualDiagLabel->setWordWrap(true);
    mVisualDiagLabel->setVisible(false);
    mVisualDiagLabel->setStyleSheet(QStringLiteral(
        "background: rgba(245, 158, 11, 0.14); color: #b45309; "
        "border: 1px solid rgba(245, 158, 11, 0.35); border-radius: 4px; "
        "padding: 4px 8px; font-size: 8.5pt;"));
    canvasLay->addWidget(mVisualDiagLabel, 0);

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

    mDetailsTabs->addTab(mPreviewStack, tr("Превью"));

    // ── Tab 1: Structured Before -> After Fields Table ──
    mDiffTable = new QTableWidget(0, 3, mDetailsTabs);
    mDiffTable->setObjectName(QStringLiteral("aiPlanDiffTable"));
    mDiffTable->setFrameShape(QFrame::NoFrame);
    mDiffTable->setHorizontalHeaderLabels({
        tr("Поле / объект"),
        AiHostRegistry::host()->isHostReady()
            ? tr("Было (%1)").arg(AiHostRegistry::identity().storageLabelLoc)
            : tr("Было (исходный файл)"),
        tr("Станет (по плану)")
    });
    mDiffTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mDiffTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    mDiffTable->setWordWrap(true);
    mDiffTable->setShowGrid(true);
    mDiffTable->verticalHeader()->setVisible(false);
    mDiffTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    mDiffTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    mDiffTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    mDetailsTabs->addTab(mDiffTable, tr("Было → Станет"));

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
    mDetailsTabs->addTab(jsonPage, tr("JSON"));

    // ── Tab 3: APP03 Self-Verification, Core PlanStaging & Draft Transaction Inspector ──
    auto *verifyPage = new QWidget(mDetailsTabs);
    auto *verifyLay = new QVBoxLayout(verifyPage);
    verifyLay->setContentsMargins(4, 5, 4, 4);
    verifyLay->setSpacing(4);
    auto *verifyTopRow = new QHBoxLayout();
    auto *verifyHint = new QLabel(
        tr("Проверка результата правки, сведения о черновике и состояние плана."),
        verifyPage);
    verifyHint->setWordWrap(true);
    verifyHint->setStyleSheet(QStringLiteral("font-size: 8pt;"));
    mRerunVerifyBtn = new QPushButton(tr("🔍 Повторить самопроверку"), verifyPage);
    mRerunVerifyBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    mRerunVerifyBtn->setCursor(Qt::PointingHandCursor);
    mRerunVerifyBtn->setFixedHeight(23);
    connect(mRerunVerifyBtn, &QPushButton::clicked, this, [this]() {
        rerunVerificationForRow(mListWidget ? mListWidget->currentRow() : -1);
    });
    verifyTopRow->addWidget(verifyHint, 1);
    verifyTopRow->addWidget(mRerunVerifyBtn, 0);
    verifyLay->addLayout(verifyTopRow);

    mVerificationView = new QPlainTextEdit(verifyPage);
    mVerificationView->setObjectName(QStringLiteral("aiPlanVerificationView"));
    mVerificationView->setFrameShape(QFrame::NoFrame);
    mVerificationView->setReadOnly(true);
    verifyLay->addWidget(mVerificationView, 1);
    mDetailsTabs->addTab(verifyPage, tr("Проверка"));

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

    auto *reviseBtn = new QPushButton(tr("На доработку ИИ"), revCard);
    reviseBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Undo, mDarkTheme, false, 12));
    reviseBtn->setObjectName(QStringLiteral("aiPlanReviseBtn"));
    reviseBtn->setCursor(Qt::PointingHandCursor);
    reviseBtn->setFixedHeight(27);
    reviseBtn->setToolTip(AiHostRegistry::host()->isHostReady()
        ? tr("Вернуть агенту замечание и список снятых галочек на переделку (без сохранения %1)").arg(AiHostRegistry::identity().storageLabelLoc)
        : tr("Вернуть агенту замечание и список снятых галочек на переделку (без сохранения на диск)"));

    revLay->addWidget(mFeedbackEdit, 1);
    revLay->addWidget(reviseBtn, 0);
    root->addWidget(revCard, 0);

    // ── 4. Primary Decision Bar ──
    auto *btnRow = new QHBoxLayout();
    btnRow->setContentsMargins(0, 0, 0, 0);
    btnRow->setSpacing(8);

    auto *discardAllBtn = new QPushButton(tr("Отклонить план"), this);
    discardAllBtn->setIcon(AiDialogTheme::icon(AiIcon::Close, mDarkTheme ? QColor(QStringLiteral("#fca5a5")) : QColor(QStringLiteral("#dc2626")), 12));
    discardAllBtn->setObjectName(QStringLiteral("aiPlanDangerBtn"));
    discardAllBtn->setCursor(Qt::PointingHandCursor);
    discardAllBtn->setFixedHeight(31);

    auto *closeBtn = new QPushButton(tr("Закрыть"), this);
    closeBtn->setObjectName(QStringLiteral("aiPlanSecondaryBtn"));
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setFixedHeight(31);

    mApproveBtn = new QPushButton(AiHostRegistry::host()->isHostReady()
        ? tr("✓ Утвердить и сохранить %1").arg(AiHostRegistry::identity().storageLabelLoc)
        : tr("✓ Утвердить и сохранить"), this);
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
        mUncheckedIndices.clear();
        QStringList approvedIds;
        QStringList rejectedIds;
        const AiStagedPlanSnapshot snap = corePlanSnapshot();
        QStringList blockedSelectedMsgs;
        if (mActions) {
            for (int i = 0; i < mActions->size(); ++i) {
                const QString aid = actionKeyForRow(i);
                if ((*mActions)[i].selected) {
                    mSelectedIndices.append(i);
                    approvedIds << aid;
                    if (i < snap.actions.size() && !snap.actions.at(i).blockReasons.isEmpty()) {
                        blockedSelectedMsgs << tr("• %1: %2")
                                                   .arg((*mActions)[i].summary,
                                                        snap.actions.at(i).blockReasons.join(QStringLiteral("; ")));
                    }
                } else {
                    mUncheckedIndices.append(i);
                    rejectedIds << aid;
                }
            }
        }
        if (mSelectedIndices.isEmpty()) {
            QMessageBox::information(this, tr("План изменений"), tr("Не отмечено ни одного действия для сохранения."));
            return;
        }
        if (!blockedSelectedMsgs.isEmpty()) {
            if (mDetailsTabs && mDetailsTabs->count() > 3) {
                mDetailsTabs->setCurrentIndex(3);
            }
            QMessageBox::warning(
                this,
                tr("Самопроверка не пройдена"),
                tr("Нельзя утвердить действия, заблокированные доменной самопроверкой:\n\n%1")
                    .arg(blockedSelectedMsgs.join(QLatin1Char('\n'))));
            return;
        }
        if (!mCorePlanId.isEmpty()) {
            mCoreStagingService.decideActions(mCorePlanId, snap.approvalVersion, approvedIds, rejectedIds);
        }
        mOutcome = Outcome::ApproveSelected;
        accept();
    });

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::reject);

    applyTheme();
    syncCorePlanStaging();
    refillList(0);
    if (mListWidget->count() > 0) {
        showActionDetails(0);
    }
}

AiPlanReviewDialog::~AiPlanReviewDialog()
{
    ++mAsyncPreviewGen;
    if (mAsyncCancelFlag) mAsyncCancelFlag->store(true, std::memory_order_relaxed);
    if (mAsyncActiveWorkers) {
        QElapsedTimer wt;
        wt.start();
        while (mAsyncActiveWorkers->load(std::memory_order_acquire) > 0 && wt.elapsed() < 3000) {
            QThread::msleep(10);
        }
    }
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
            "QDialog#aiPlanReviewDialog QLabel { color: #e2e8f0; }"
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
            "QTabBar QToolButton { background-color: #161b22; color: #cbd5e1; border: 1px solid #30363d; border-radius: 3px; }"
            "QTabBar QToolButton:hover { background-color: #21262d; color: #f8fafc; }"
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
            "QPushButton#aiPlanApproveBtn:hover { background-color: #166534; border-color: #4ade80; }"
            "QPushButton#aiPlanApproveBtn:disabled { background-color: #1e293b; color: #64748b; border-color: #334155; } ")
            + scrollCss + AiDialogTheme::placeholderStyle(mDarkTheme));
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
            "QPushButton#aiPlanApproveBtn { background-color: #15803d; color: #ffffff; border: 1px solid #15803d; border-radius: 6px; padding: 0px 16px; font-size: 9pt; font-weight: bold; }"
            "QPushButton#aiPlanApproveBtn:hover { background-color: #15803d; }"
            "QPushButton#aiPlanApproveBtn:disabled { background-color: #e2e8f0; color: #94a3b8; border-color: #cbd5e1; } ")
            + scrollCss + AiDialogTheme::placeholderStyle(mDarkTheme));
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
        const QString baseLabel = AiHostRegistry::host()->isHostReady()
            ? tr("✓ Утвердить и сохранить %1").arg(AiHostRegistry::identity().storageLabelLoc)
            : tr("✓ Утвердить и сохранить");
        mApproveBtn->setText(checkedCnt > 0
            ? QStringLiteral("%1 (%2)").arg(baseLabel).arg(checkedCnt)
            : baseLabel);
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
        if (projId <= 0 && plotId > 0) {
            AiHostDocumentInfo docInfo;
            if (AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) {
                projId = docInfo.projectId;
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

            if (applyQuickEditViaCorePlan(row, patch, branchPath)) {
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
            if (applyQuickEditViaCorePlan(row, patch)) {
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
            if (applyQuickEditViaCorePlan(row, patch)) {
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
        if (!AiPdfDocumentReader::ensurePdfRuntime()) return out;
        QPdfDocument pdf;
        if (pdf.load(pdfPath) == QPdfDocument::Error::None && pdf.pageCount() > 0) {
            const int cnt = qMin(pdf.pageCount(), 16);
            const QString outDir = mTempDir->filePath(QStringLiteral("pdf_%1").arg(tag));
            QDir().mkpath(outDir);
            for (int i = 0; i < cnt; ++i) {
                QSizeF pt = pdf.pagePointSize(i);
                if (!pt.isValid() || pt.width() <= 0) pt = QSizeF(842.0, 595.0);
                const double sc = 1500.0 / qMax(pt.width(), pt.height());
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
        auto *host = AiHostRegistry::host();
        QString dbExt = fallbackExt;
        AiHostDocumentInfo docInfo;
        if (host->getDocumentInfo(plotId, docInfo)) {
            if (!docInfo.extension.trimmed().isEmpty()) dbExt = docInfo.extension.trimmed().toLower();
        }
        const QString dst = mTempDir->filePath(QStringLiteral("orig_plot_%1.%2").arg(plotId).arg(dbExt.isEmpty() ? QStringLiteral("bin") : dbExt));
        if (QFileInfo::exists(dst) && QFileInfo(dst).size() > 0) return dst;
        if (host->downloadDocumentFile(plotId, dst) && QFileInfo::exists(dst) && QFileInfo(dst).size() > 0) {
            return dst;
        }
        return QString();
    };

    auto resolveBeforeOriginalPath = [&](const QString &fallbackExt) -> QString {
        if (existingPlotId > 0) {
            const QString dbOrig = downloadDbOriginalFile(existingPlotId, fallbackExt);
            if (!dbOrig.isEmpty()) return dbOrig;
        }
        return resolveBeforeLocalFileForAction(a);
    };

    auto renderNativeOfficeToPages = [this](const QString &officePath, const QString &tag) -> QList<QPair<QString, QString>> {
        QList<QPair<QString, QString>> out;
        if (!mTempDir || !mTempDir->isValid() || !AiNativeOfficeRenderer::supportsExtension(officePath)) return out;
        const QString outDir = mTempDir->filePath(QStringLiteral("native_office_%1").arg(tag));
        QStringList pngPaths;
        AiNativeOfficeRenderResult nRes;
        AiNativeOfficeRenderOptions nOpts;
        nOpts.dpi = 140;
        nOpts.maxPages = 16;
        if (AiNativeOfficeRenderer::renderToPngFiles(officePath, outDir, pngPaths, nRes, nOpts)) {
            for (int i = 0; i < pngPaths.size(); ++i) {
                out.append({pngPaths.at(i), tr("Стр. %1 из %2").arg(i + 1).arg(pngPaths.size())});
            }
        }
        return out;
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
        const QString origDwg = resolveBeforeOriginalPath(ext);
        if (!origDwg.isEmpty()) {
            vis.beforePages = renderDwgToPages(origDwg);
        }
        QApplication::restoreOverrideCursor();
        vis.preferCanvas = !vis.afterPages.isEmpty();
    }
    // ── Case B: PDF Documents / Booklets (W5-3-04: Redline-Overlay + Side-by-Side Before → After) ──
    else if (hasLocalFile && ext == QLatin1String("pdf")) {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const QString tag = QString::number(qHash(cacheKey), 16);
        const QString origPdf = resolveBeforeOriginalPath(ext);
        const QList<QPair<QString, QString>> rawAfterPages = renderPdfToPages(fp, QStringLiteral("after_") + tag);
        const QList<QPair<QString, QString>> rawBeforePages = !origPdf.isEmpty()
            ? renderPdfToPages(origPdf, QStringLiteral("before_") + tag)
            : QList<QPair<QString, QString>>{};

        if (!origPdf.isEmpty() && mTempDir && mTempDir->isValid()) {
            AiPdfDiffRequest dReq;
            dReq.oldPdfPath = origPdf;
            dReq.newPdfPath = fp;
            dReq.outputDiffPdf = mTempDir->filePath(QStringLiteral("pdf_redline_%1.pdf").arg(tag));
            dReq.includeImages = true;
            dReq.maxImages = 12;
            dReq.renderDpi = 110;
            dReq.overwriteOutput = true;

            AiPdfDiffResult dRes;
            if (AiPdfVisualDiffEngine::comparePdf(dReq, dRes) && dRes.ok) {
                QList<int> changedIndices;
                int totalRegions = 0;
                for (int i = 0; i < dRes.pages.size(); ++i) {
                    const AiPdfPageDiff &pd = dRes.pages.at(i);
                    if (pd.status != QLatin1String("unchanged")) {
                        changedIndices.append(i);
                        totalRegions += pd.regionsTotal > 0 ? pd.regionsTotal : pd.regions.size();
                    }
                }

                // Render per-changed-sheet Redline PNGs from outputDiffPdf (1-to-1) or fallback to visionImages
                const QString overlayDir = mTempDir->filePath(QStringLiteral("pdf_overlay_%1").arg(tag));
                QDir().mkpath(overlayDir);
                QHash<int, QString> overlayPathByDiffIdx;
                if (!dRes.outputDiffPdf.isEmpty() && QFileInfo::exists(dRes.outputDiffPdf)) {
                    const QList<QPair<QString, QString>> redlinePages =
                        renderPdfToPages(dRes.outputDiffPdf, QStringLiteral("redline_") + tag);
                    for (int k = 0; k < changedIndices.size() && k < redlinePages.size(); ++k) {
                        overlayPathByDiffIdx.insert(changedIndices.at(k), redlinePages.at(k).first);
                    }
                }
                if (overlayPathByDiffIdx.isEmpty() && !dRes.visionImages.isEmpty()) {
                    QList<int> rankedOrder = changedIndices;
                    std::stable_sort(rankedOrder.begin(), rankedOrder.end(), [&](int ia, int ib) {
                        const auto &pa = dRes.pages.at(ia);
                        const auto &pb = dRes.pages.at(ib);
                        const double wa = (pa.status == QLatin1String("changed")) ? (1.0 + pa.changedPixelRatio) : 0.5;
                        const double wb = (pb.status == QLatin1String("changed")) ? (1.0 + pb.changedPixelRatio) : 0.5;
                        return wa > wb;
                    });
                    for (int k = 0; k < dRes.visionImages.size() && k < rankedOrder.size(); ++k) {
                        const QImage img = decodeRedlineDataUrl(dRes.visionImages.at(k).toString());
                        if (!img.isNull()) {
                            const QString p = QDir(overlayDir).filePath(QStringLiteral("ov_%1.png").arg(k + 1));
                            if (img.save(p, "PNG")) overlayPathByDiffIdx.insert(rankedOrder.at(k), p);
                        }
                    }
                }

                // Present changed sheets first (or all sheets if identical) with paired Before/After/Redline
                const QList<int> displayOrder = !changedIndices.isEmpty() ? changedIndices : [&]() {
                    QList<int> all;
                    for (int i = 0; i < dRes.pages.size(); ++i) all.append(i);
                    return all;
                }();

                for (int idx : displayOrder) {
                    const AiPdfPageDiff &pd = dRes.pages.at(idx);
                    const QString aPath = (pd.newPage > 0 && pd.newPage <= rawAfterPages.size())
                        ? rawAfterPages.at(pd.newPage - 1).first
                        : overlayPathByDiffIdx.value(idx);
                    const QString bPath = (pd.oldPage > 0 && pd.oldPage <= rawBeforePages.size())
                        ? rawBeforePages.at(pd.oldPage - 1).first
                        : QString();
                    if (aPath.isEmpty()) continue;

                    const QString sheetLbl = tr("Стр. %1→%2 [%3 · обл.: %4]")
                                                 .arg(pd.oldPage > 0 ? QString::number(pd.oldPage) : QStringLiteral("—"),
                                                      pd.newPage > 0 ? QString::number(pd.newPage) : QStringLiteral("—"),
                                                      pd.status)
                                                 .arg(pd.regions.size());
                    vis.afterPages.append({aPath, sheetLbl});
                    vis.beforePages.append({bPath, sheetLbl});
                    vis.overlayPages.append(overlayPathByDiffIdx.value(idx));

                    QStringList regNotes;
                    for (int rIdx = 0; rIdx < pd.regions.size() && rIdx < 6; ++rIdx) {
                        const AiPdfDiffRegion &rg = pd.regions.at(rIdx);
                        regNotes << QStringLiteral("#%1 [%2 %3×%4 мм]")
                                        .arg(rg.number)
                                        .arg(rg.kind,
                                             QString::number(rg.rectMm.width(), 'f', 0),
                                             QString::number(rg.rectMm.height(), 'f', 0));
                    }
                    const QString perSheetDiag =
                        tr("PDF Redline · Лист %1→%2 (%3): изменённых областей (changedRegions) %4 · Δ %5%%6")
                            .arg(pd.oldPage > 0 ? QString::number(pd.oldPage) : QStringLiteral("—"),
                                 pd.newPage > 0 ? QString::number(pd.newPage) : QStringLiteral("—"),
                                 pd.status)
                            .arg(pd.regionsTotal > 0 ? pd.regionsTotal : pd.regions.size())
                            .arg(QString::number(pd.changedPixelRatio * 100.0, 'f', 2),
                                 regNotes.isEmpty() ? QString() : QStringLiteral(" · ") + regNotes.join(QStringLiteral(", ")));
                    vis.sheetDiagnostics.append(perSheetDiag);
                }

                vis.visualDiagnostics = dRes.identical
                    ? tr("PDF Было → Стало: ревизии идентичны (%1 стр.).").arg(dRes.newPageCount)
                    : tr("PDF Redline-Diff: изменено листов %1 из %2 · всего областей (changedRegions): %3")
                          .arg(changedIndices.size())
                          .arg(qMax(dRes.oldPageCount, dRes.newPageCount))
                          .arg(totalRegions);
                if (!changedIndices.isEmpty() && !vis.overlayPages.isEmpty()) {
                    vis.preferredCompareMode = static_cast<int>(AiPlanVisualCompareCanvas::Mode::OverlayDiff);
                }
            }
        }

        if (vis.afterPages.isEmpty()) {
            vis.afterPages = rawAfterPages;
            vis.beforePages = rawBeforePages;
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
    // ── Case B2: 3D Models (.ifc / .step / .stp / .stl / .obj) — W5-3-04 Software Isometric Before → After ──
    else if (hasLocalFile && is3dModelExtension(ext)) {
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const QString tag = QString::number(qHash(cacheKey), 16);
        const QString outDir = (mTempDir && mTempDir->isValid())
            ? mTempDir->filePath(QStringLiteral("model3d_%1").arg(tag))
            : QString();
        if (!outDir.isEmpty()) QDir().mkpath(outDir);

        AiIfc3dScene afterScene;
        const bool afterOk = afterScene.loadModelFile(fp);
        const QString orig3d = resolveBeforeOriginalPath(ext);
        AiIfc3dScene beforeScene;
        const bool beforeOk = !orig3d.isEmpty() && beforeScene.loadModelFile(orig3d);

        if (afterOk && !outDir.isEmpty()) {
            const QList<QPair<QString, QString>> views = {
                {QStringLiteral("iso_sw"), tr("Изометрия ЮЗ (Было → Стало)")},
                {QStringLiteral("iso_ne"), tr("Изометрия СВ (Было → Стало)")}
            };
            for (int vi = 0; vi < views.size(); ++vi) {
                AiIfc3dRenderOptions ro;
                ro.widthPx = 800;
                ro.heightPx = 600;
                ro.camera = AiIfc3dCamera::fromPreset(views.at(vi).first);
                ro.darkBackground = mDarkTheme;
                ro.showWireframeEdges = true;
                ro.showAxesAndLegend = true;
                ro.overlayTitle = QStringLiteral("Стало: %1").arg(fi.fileName());
                const QImage afterImg = afterScene.render(ro);
                if (!afterImg.isNull()) {
                    const QString aPng = QDir(outDir).filePath(QStringLiteral("after_%1.png").arg(views.at(vi).first));
                    if (afterImg.save(aPng, "PNG")) {
                        vis.afterPages.append({aPng, views.at(vi).second});
                        if (beforeOk) {
                            AiIfc3dRenderOptions bro = ro;
                            bro.overlayTitle = QStringLiteral("Было: %1").arg(QFileInfo(orig3d).fileName());
                            const QImage beforeImg = beforeScene.render(bro);
                            const QString bPng = QDir(outDir).filePath(QStringLiteral("before_%1.png").arg(views.at(vi).first));
                            if (!beforeImg.isNull() && beforeImg.save(bPng, "PNG")) {
                                vis.beforePages.append({bPng, views.at(vi).second});
                            }
                        }
                    }
                }
            }

            const Plan3dDeltaInfo delta = computePlan3dDelta(beforeScene, beforeOk, afterScene);
            if (delta.valid) {
                vis.visualDiagnostics = delta.compactSummary;
            }
            if (!vis.beforePages.isEmpty()) {
                vis.preferredCompareMode = static_cast<int>(AiPlanVisualCompareCanvas::Mode::SideBySide);
            }
        }
        QApplication::restoreOverrideCursor();
        vis.preferCanvas = !vis.afterPages.isEmpty();
        if (!vis.preferCanvas) {
            vis.richHtml = QStringLiteral("<div><b>3D-модель:</b> <code>%1</code> — не удалось загрузить геометрию для рендера.</div>")
                               .arg(fi.fileName().toHtmlEscaped());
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
    // ── Case D: Excel Spreadsheets (.xlsx / .xlsm / .xls) — S2-06 Native Qt Visual Compare + HTML fallback ──
    else if (hasLocalFile && (ext == QLatin1String("xlsx") || ext == QLatin1String("xlsm") || ext == QLatin1String("xls"))) {
        const QString tag = QString::number(qHash(cacheKey), 16);
        if (AiNativeOfficeRenderer::supportsExtension(fp)) {
            vis.afterPages = renderNativeOfficeToPages(fp, QStringLiteral("xls_after_") + tag);
            const QString origXlsx = resolveBeforeOriginalPath(ext);
            if (!origXlsx.isEmpty() && AiNativeOfficeRenderer::supportsExtension(origXlsx)) {
                vis.beforePages = renderNativeOfficeToPages(origXlsx, QStringLiteral("xls_before_") + tag);
            }
            vis.preferCanvas = !vis.afterPages.isEmpty();
        }
        vis.richHtml = QStringLiteral("<div style='margin-bottom:6px;'><b>📊 Таблица Excel:</b> <code>%1</code> (%2 КБ)</div>")
                           .arg(fi.fileName().toHtmlEscaped())
                           .arg(qMax<qint64>(1, fi.size() / 1024))
                     + AiExcelProEngine::renderHtmlPreview(fp, mDarkTheme, 28, 12);
    }
    // ── Case E: Word Documents (.docx / .docm / .doc / .rtf) — S2-06 Native Qt Page Diff + Structured View ──
    else if (hasLocalFile && (ext == QLatin1String("docx") || ext == QLatin1String("docm") ||
                              ext == QLatin1String("doc") || ext == QLatin1String("rtf"))) {
        const QString tag = QString::number(qHash(cacheKey), 16);
        const QString origWordPath = resolveBeforeOriginalPath(ext);
        if (AiNativeOfficeRenderer::supportsExtension(fp)) {
            vis.afterPages = renderNativeOfficeToPages(fp, QStringLiteral("doc_after_") + tag);
            if (!origWordPath.isEmpty() && AiNativeOfficeRenderer::supportsExtension(origWordPath)) {
                vis.beforePages = renderNativeOfficeToPages(origWordPath, QStringLiteral("doc_before_") + tag);
            }
            vis.preferCanvas = !vis.afterPages.isEmpty();
        }

        QString html = QStringLiteral("<div style='margin-bottom:8px;'><b>📄 Документ Word:</b> <code>%1</code> (%2 КБ)</div>")
                           .arg(fi.fileName().toHtmlEscaped())
                           .arg(qMax<qint64>(1, fi.size() / 1024));

        if (!origWordPath.isEmpty()) {
            const QString origPath = origWordPath;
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
                        "<b>⇄ Сравнение с текущей версией (%6 #%3):</b> &nbsp;"
                        "<span style='color:#22c55e; font-weight:bold;'>+%4 добавлено</span> &nbsp;·&nbsp; "
                        "<span style='color:#ef4444; font-weight:bold;'>−%5 удалено</span></div>")
                        .arg(mDarkTheme ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1"),
                             mDarkTheme ? QStringLiteral("#1a222d") : QStringLiteral("#f8fafc"))
                        .arg(existingPlotId)
                        .arg(r.value("added_lines").toInt(0))
                        .arg(r.value("removed_lines").toInt(0))
                        .arg(AiHostRegistry::host()->isHostReady()
                            ? AiHostRegistry::identity().storageLabelLoc
                            : QStringLiteral("исходный файл"));

                    if (!changes.isEmpty()) {
                        const QString bdCol = mDarkTheme ? QStringLiteral("#334155") : QStringLiteral("#cbd5e1");
                        const QString hdrBg = mDarkTheme ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9");
                        const QString addBg = mDarkTheme ? QStringLiteral("#08331c") : QStringLiteral("#dcfce7");
                        const QString delBg = mDarkTheme ? QStringLiteral("#421418") : QStringLiteral("#fee2e2");
                        const QString emptyBg = mDarkTheme ? QStringLiteral("#131820") : QStringLiteral("#f8fafc");

                        html += QStringLiteral(
                            "<table width='100%' cellspacing='0' cellpadding='5' style='border-collapse:collapse; border:1px solid %1; font-size:88%; margin-bottom:10px;'>"
                            "<tr><th width='50%' style='background:%2; border:1px solid %1; text-align:left;'>Было (исходная версия)</th>"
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
                        html += QStringLiteral("<div style='color:#22c55e; margin-bottom:8px;'>✓ Текстовое содержимое идентично текущей версии (%1).</div>")
                            .arg(AiHostRegistry::host()->isHostReady()
                                ? AiHostRegistry::identity().storageLabelLoc
                                : QStringLiteral("исходный файл"));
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
    // ── Case F: Markdown / any plain-text or script/config file (.las, .scr, .lsp, .lin, .pat,
    // .ctb, .csv, .json, .md, .txt, .xml, .yaml, .py, .bat, ...) — ECO01–ECO03 previews ──
    else if (hasLocalFile && (ext == QLatin1String("md") || ext == QLatin1String("txt") ||
                               ext == QLatin1String("las") || ext == QLatin1String("scr") ||
                               ext == QLatin1String("lsp") || ext == QLatin1String("dcl") ||
                               ext == QLatin1String("lin") || ext == QLatin1String("pat") ||
                               ext == QLatin1String("ctb") || ext == QLatin1String("stb") ||
                               ext == QLatin1String("csv") || ext == QLatin1String("json") ||
                               ext == QLatin1String("xml") || ext == QLatin1String("yaml") ||
                               ext == QLatin1String("yml") || ext == QLatin1String("py") ||
                               ext == QLatin1String("bat") || ext == QLatin1String("cmd") ||
                               ext == QLatin1String("log"))) {
        QFile f(fp);
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray raw = f.read(60000);
            const bool binary = raw.contains('\0');
            if (binary) {
                vis.richHtml = QStringLiteral("<div><b>Бинарный файл:</b> <code>%1</code> (%2 КБ) — показано только описание, не текст.</div>")
                                   .arg(fi.fileName().toHtmlEscaped())
                                   .arg(qMax<qint64>(1, fi.size() / 1024));
            } else if (ext == QLatin1String("md")) {
                vis.richHtml = AiTranscriptRenderer::formatMarkdownToHtml(QString::fromUtf8(raw), mDarkTheme);
            } else {
                const QString title = ext == QLatin1String("las") ? tr("Содержимое состояния слоёв (.las)")
                                       : (ext == QLatin1String("scr") ? tr("Текст скрипта AutoCAD (.scr)")
                                       : (ext == QLatin1String("lsp") ? tr("Текст AutoLISP (.lsp)")
                                       : tr("Содержимое файла: %1").arg(fi.fileName())));
                const bool truncated = fi.size() > raw.size();
                QString txt = QString::fromUtf8(raw);
                const QString bg = mDarkTheme ? QStringLiteral("#131820") : QStringLiteral("#f8fafc");
                const QString fg = mDarkTheme ? QStringLiteral("#e2e8f0") : QStringLiteral("#0f172a");
                const QString bd = mDarkTheme ? QStringLiteral("#30363d") : QStringLiteral("#cbd5e1");
                vis.richHtml = QStringLiteral("<div style='font-weight:bold; color:#60a5fa; margin-bottom:4px;'>%1 (%2 КБ%3)</div>")
                                   .arg(title.toHtmlEscaped())
                                   .arg(qMax<qint64>(1, fi.size() / 1024))
                                   .arg(truncated ? tr(", показаны первые %1 КБ").arg(raw.size() / 1024) : QString())
                             + QStringLiteral("<pre style='white-space:pre-wrap; background:%1; color:%2; border:1px solid %3; padding:8px; font-family:Consolas,monospace;'>%4</pre>")
                                   .arg(bg, fg, bd, txt.toHtmlEscaped());
            }
        }
    }
    // Fallback: any other file (unknown extension) — show text preview when it is not binary.
    else if (hasLocalFile && !vis.preferCanvas && vis.richHtml.isEmpty() && vis.afterPages.isEmpty()) {
        QFile f(fp);
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray raw = f.read(16000);
            if (!raw.contains('\0') && !raw.trimmed().isEmpty()) {
                const QString bg = mDarkTheme ? QStringLiteral("#131820") : QStringLiteral("#f8fafc");
                const QString fg = mDarkTheme ? QStringLiteral("#e2e8f0") : QStringLiteral("#0f172a");
                const QString bd = mDarkTheme ? QStringLiteral("#30363d") : QStringLiteral("#cbd5e1");
                vis.richHtml = QStringLiteral("<div style='font-weight:bold; color:#60a5fa; margin-bottom:4px;'>%1 (%2 КБ)</div>")
                                   .arg(fi.fileName().toHtmlEscaped())
                                   .arg(qMax<qint64>(1, fi.size() / 1024))
                             + QStringLiteral("<pre style='white-space:pre-wrap; background:%1; color:%2; border:1px solid %3; padding:8px; font-family:Consolas,monospace;'>%4</pre>")
                                   .arg(bg, fg, bd, QString::fromUtf8(raw).toHtmlEscaped());
            } else if (!raw.isEmpty()) {
                vis.richHtml = QStringLiteral("<div><b>Бинарный файл:</b> <code>%1</code> (%2 КБ)</div>")
                                   .arg(fi.fileName().toHtmlEscaped())
                                   .arg(qMax<qint64>(1, fi.size() / 1024));
            }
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

    QString overlayPath;
    if (mCurrentSheetIdx < mCurrentVisuals.overlayPages.size()) {
        const QString cand = mCurrentVisuals.overlayPages.at(mCurrentSheetIdx);
        if (!cand.isEmpty() && QFileInfo::exists(cand)) overlayPath = cand;
    }

    mCompareCanvas->setSheets(beforePath, afterPair.first, overlayPath);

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

    if (mVisualDiagLabel) {
        QString diag;
        if (mCurrentSheetIdx < mCurrentVisuals.sheetDiagnostics.size()) {
            diag = mCurrentVisuals.sheetDiagnostics.at(mCurrentSheetIdx).trimmed();
        }
        if (diag.isEmpty()) {
            diag = mCurrentVisuals.visualDiagnostics.trimmed();
        }
        mVisualDiagLabel->setText(diag);
        mVisualDiagLabel->setVisible(!diag.isEmpty());
    }

    const int sheetCnt = mCurrentVisuals.afterPages.size();
    mPrevSheetBtn->setVisible(sheetCnt > 1);
    mNextSheetBtn->setVisible(sheetCnt > 1);
    mPrevSheetBtn->setEnabled(mCurrentSheetIdx > 0);
    mNextSheetBtn->setEnabled(mCurrentSheetIdx + 1 < sheetCnt);
}

void AiPlanReviewDialog::showActionDetails(int row)
{
    ++mAsyncPreviewGen;
    mAsyncPreviewBusy = false;
    if (mAsyncCancelFlag) mAsyncCancelFlag->store(true, std::memory_order_relaxed);
    if (mVisualDiagLabel) {
        mVisualDiagLabel->clear();
        mVisualDiagLabel->setVisible(false);
    }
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

    mDetailTitleLabel->setText(a.summary);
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

    // 3. Populate Visual Preview & Interactive Compare Studio (async for heavy external DWG/DXF renders)
    const QString visCacheKey = a.id.isEmpty() ? (a.toolName + QLatin1Char('|') + a.previewFilePath + QLatin1Char('|') + a.summary) : a.id;
    const QString visFp = a.previewFilePath.trimmed();
    const bool visHasFile = !visFp.isEmpty() && QFileInfo::exists(visFp);
    const QString visExt = visHasFile ? QFileInfo(visFp).suffix().toLower() : QString();
    const bool hasBeforePdf = (visExt == QLatin1String("pdf")) &&
        (a.arguments.value(QStringLiteral("plot_id")).toInt(0) > 0 ||
         !resolveBeforeLocalFileForAction(a).isEmpty());
    const bool needsAsyncVisual = !mVisualCache.contains(visCacheKey) && visHasFile &&
        (visExt == QLatin1String("dwg") || visExt == QLatin1String("dxf") ||
         (visExt == QLatin1String("pdf") && !hasBeforePdf));

    if (needsAsyncVisual) {
        const quint64 gen = ++mVisualLoadGen;
        mCurrentVisuals = CachedActionVisuals{};
        mFullscreenBtn->setVisible(false);
        mPreviewStack->setCurrentWidget(mFilePreviewView);
        mFilePreviewView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(mDarkTheme, 9));
        mFilePreviewView->setHtml((visExt == QLatin1String("pdf")
                                       ? tr("<div style='padding:12px; color:%1;'>⏳ Подготовка превью PDF…</div>")
                                       : tr("<div style='padding:12px; color:%1;'>⏳ Подготовка превью чертежа…</div>"))
                                      .arg(mDarkTheme ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b")));
        mDetailsTabs->setTabText(0, tr("Превью…"));
        mDetailsTabs->setTabText(1, tr("Было → Станет (%1)").arg(diffRows.size()));
        refreshVerificationUiForRow(row);

        // Pre-resolve host DB original file + companion support_dirs before spawning pure-render QThread
        const int existingPlotId = a.arguments.value(QStringLiteral("plot_id")).toInt(0);
        QString origPath;
        QJsonArray supportDirs;
        if (existingPlotId > 0 && mTempDir && mTempDir->isValid()) {
            auto *host = AiHostRegistry::host();
            QString dbExt = visExt;
            AiHostDocumentInfo docInfo;
            if (host->getDocumentInfo(existingPlotId, docInfo) && !docInfo.extension.trimmed().isEmpty()) {
                dbExt = docInfo.extension.trimmed().toLower();
            }
            const QString dst = mTempDir->filePath(QStringLiteral("orig_plot_%1.%2").arg(existingPlotId).arg(dbExt.isEmpty() ? QStringLiteral("bin") : dbExt));
            if ((QFileInfo::exists(dst) && QFileInfo(dst).size() > 0) ||
                (host->downloadDocumentFile(existingPlotId, dst) && QFileInfo::exists(dst) && QFileInfo(dst).size() > 0)) {
                origPath = dst;
            }
            if (visExt == QLatin1String("dwg") || visExt == QLatin1String("dxf")) {
                QString supDir;
                QJsonArray compMeta;
                host->resolveDrawingCompanionFiles(existingPlotId, supDir, compMeta);
                if (!supDir.isEmpty()) supportDirs.append(supDir);
            }
        }
        if (origPath.isEmpty()) {
            origPath = resolveBeforeLocalFileForAction(a);
        }
        const QString tempRoot = (mTempDir && mTempDir->isValid()) ? mTempDir->path() : QString();
        const auto companionImgs = a.companionImages;
        QPointer<AiPlanReviewDialog> self(this);
        QThread *worker = QThread::create([self, gen, visCacheKey, visFp, visExt, origPath, existingPlotId, supportDirs, tempRoot, companionImgs]() {
            CachedActionVisuals vis;
            vis.loaded = true;

            auto renderDwgToPages = [&supportDirs](const QString &dwgPath) -> QList<QPair<QString, QString>> {
                QList<QPair<QString, QString>> paperOut;
                QList<QPair<QString, QString>> modelOut;
                QJsonObject pArgs{
                    {QStringLiteral("file_path"), dwgPath},
                    {QStringLiteral("max_layouts"), 8},
                    {QStringLiteral("max_px"), 1800},
                    {QStringLiteral("time_budget_ms"), 6000},
                    {QStringLiteral("skip_vision_base64"), true}
                };
                if (!supportDirs.isEmpty()) pArgs.insert(QStringLiteral("support_dirs"), supportDirs);
                const QJsonObject pr = AiDwgEngine::renderDwgPreview(pArgs);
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

            auto renderPdfToPages = [&tempRoot](const QString &pdfPath, const QString &tag) -> QList<QPair<QString, QString>> {
                QList<QPair<QString, QString>> out;
                if (tempRoot.isEmpty()) return out;
                if (!AiPdfDocumentReader::ensurePdfRuntime()) return out;
                QPdfDocument pdf;
                if (pdf.load(pdfPath) == QPdfDocument::Error::None && pdf.pageCount() > 0) {
                    const int cnt = qMin(pdf.pageCount(), 16);
                    const QString outDir = QDir(tempRoot).filePath(QStringLiteral("pdf_%1").arg(tag));
                    QDir().mkpath(outDir);
                    for (int i = 0; i < cnt; ++i) {
                        QSizeF pt = pdf.pagePointSize(i);
                        if (!pt.isValid() || pt.width() <= 0) pt = QSizeF(842.0, 595.0);
                        const double maxPt = qMax(pt.width(), pt.height());
                        const double targetMaxPx = qBound(2000.0, maxPt * (150.0 / 72.0), 3600.0);
                        const double sc = targetMaxPx / maxPt;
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
                                out.append({pngP, QObject::tr("Стр. %1 из %2").arg(i + 1).arg(pdf.pageCount())});
                            }
                        }
                    }
                    pdf.close();
                }
                return out;
            };

            if (visExt == QLatin1String("dwg") || visExt == QLatin1String("dxf")) {
                vis.afterPages = renderDwgToPages(visFp);
                QSet<QString> seenPaths;
                for (const auto &p : vis.afterPages) seenPaths.insert(QDir::cleanPath(p.first).toLower());
                for (const auto &ci : companionImgs) {
                    const QString cp = QDir::cleanPath(ci.first).toLower();
                    if (!ci.first.isEmpty() && QFileInfo::exists(ci.first) && !seenPaths.contains(cp)) {
                        vis.afterPages.append({ci.first, ci.second.isEmpty() ? QFileInfo(ci.first).fileName() : ci.second});
                        seenPaths.insert(cp);
                    }
                }
                if (!origPath.isEmpty()) {
                    vis.beforePages = renderDwgToPages(origPath);
                }
                vis.preferCanvas = !vis.afterPages.isEmpty();
            } else {
                vis.afterPages = renderPdfToPages(visFp, QStringLiteral("after_") + visCacheKey.left(12));
                if (!origPath.isEmpty()) {
                    vis.beforePages = renderPdfToPages(origPath, QStringLiteral("before_%1").arg(existingPlotId));
                }
                vis.preferCanvas = !vis.afterPages.isEmpty();
                if (!vis.preferCanvas) {
                    const QJsonObject insp = AiCadOfficeEngine::inspectPdfBooklet(QJsonObject{{"file_path", visFp}});
                    if (insp.value("ok").toBool()) {
                        const QJsonObject r = insp.value("result").toObject();
                        vis.richHtml = QStringLiteral("<div><b>PDF-документ:</b> страниц %1 · с текстом: %2 · сканов: %3</div>")
                                           .arg(r.value("total_pages").toInt(0))
                                           .arg(r.value("text_pages_count").toInt(0))
                                           .arg(r.value("scan_only_pages_count").toInt(0));
                    }
                }
            }

            QMetaObject::invokeMethod(QCoreApplication::instance(), [self, gen, visCacheKey, vis]() {
                if (!self) return;
                self->mVisualCache.insert(visCacheKey, vis);
                if (gen != self->mVisualLoadGen) return;
                self->mCurrentVisuals = vis;
                self->mFullscreenBtn->setVisible(vis.preferCanvas && !vis.afterPages.isEmpty());
                if (vis.preferCanvas && !vis.afterPages.isEmpty()) {
                    self->mPreviewStack->setCurrentWidget(self->mCanvasContainer);
                    self->mSheetCombo->blockSignals(true);
                    self->mSheetCombo->clear();
                    for (int i = 0; i < vis.afterPages.size(); ++i) {
                        const QString &lbl = vis.afterPages.at(i).second;
                        self->mSheetCombo->addItem(tr("Лист %1/%2: %3").arg(i + 1).arg(vis.afterPages.size()).arg(lbl));
                    }
                    self->mSheetCombo->setCurrentIndex(0);
                    self->mSheetCombo->setVisible(vis.afterPages.size() >= 1);
                    self->mSheetCombo->blockSignals(false);
                    self->syncCompareSheetAt(0);
                    self->mDetailsTabs->setTabText(0, !vis.beforePages.isEmpty()
                        ? tr("Сравнение")
                        : tr("Превью (%1)").arg(vis.afterPages.size()));
                    if (self->mDetailsTabs->currentIndex() != 2 && self->mDetailsTabs->currentIndex() != 3) {
                        self->mDetailsTabs->setCurrentIndex(0);
                    }
                } else if (!vis.richHtml.trimmed().isEmpty()) {
                    self->mPreviewStack->setCurrentWidget(self->mFilePreviewView);
                    self->mFilePreviewView->setHtml(vis.richHtml);
                    self->mDetailsTabs->setTabText(0, tr("Предпросмотр документа"));
                } else {
                    self->mDetailsTabs->setTabText(0, tr("Превью недоступно"));
                    self->mFilePreviewView->setHtml(tr("<div style='padding:12px;'>Не удалось построить визуальное превью файла.</div>"));
                }
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
        return;
    }

    ++mVisualLoadGen;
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
        if (mCompareCanvas->hasBeforeSheet() && mCurrentVisuals.preferredCompareMode >= 0) {
            const auto prefMode = static_cast<AiPlanVisualCompareCanvas::Mode>(mCurrentVisuals.preferredCompareMode);
            mCompareCanvas->setMode(prefMode);
            mModeCurtainBtn->setChecked(prefMode == AiPlanVisualCompareCanvas::Mode::Curtain);
            mModeOverlayBtn->setChecked(prefMode == AiPlanVisualCompareCanvas::Mode::OverlayDiff);
            mModeSideBySideBtn->setChecked(prefMode == AiPlanVisualCompareCanvas::Mode::SideBySide);
            mModeAfterOnlyBtn->setChecked(prefMode == AiPlanVisualCompareCanvas::Mode::SingleAfter);
            mBlinkBeforeBtn->setVisible(prefMode == AiPlanVisualCompareCanvas::Mode::SingleAfter);
        }
        mDetailsTabs->setTabText(0, !mCurrentVisuals.beforePages.isEmpty()
            ? tr("Сравнение")
            : tr("Превью (%1)").arg(mCurrentVisuals.afterPages.size()));
    } else {
        mPreviewStack->setCurrentWidget(mFilePreviewView);
        mFilePreviewView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(mDarkTheme, 9));
        mFilePreviewView->document()->setIndentWidth(20.0);
        if (!mCurrentVisuals.richHtml.trimmed().isEmpty()) {
            mFilePreviewView->setHtml(mCurrentVisuals.richHtml);
            mDetailsTabs->setTabText(0, tr("Предпросмотр документа"));
        } else {
            // Render a clean visual summary card of the DB field changes right in Tab 0 as well
            const QString bdCol = mDarkTheme ? QStringLiteral("#30363d") : QStringLiteral("#cbd5e1");
            const QString hdrBg = mDarkTheme ? QStringLiteral("#1e293b") : QStringLiteral("#f1f5f9");
            QString summaryHtml = QStringLiteral(
                "<div style='margin-bottom:8px; color:%1;'>Действие изменяет записи (%4) без отдельного локального файла. Сводка изменений:</div>"
                "<table width='100%' cellspacing='0' cellpadding='5' style='border-collapse:collapse; border:1px solid %2; font-size:90%;'>"
                "<tr><th style='background:%3; border:1px solid %2; text-align:left;'>Поле</th>"
                "<th style='background:%3; border:1px solid %2; text-align:left;'>Было</th>"
                "<th style='background:%3; border:1px solid %2; text-align:left;'>Станет</th></tr>")
                .arg(mDarkTheme ? QStringLiteral("#94a3b8") : QStringLiteral("#64748b"), bdCol, hdrBg,
                     AiHostRegistry::host()->isHostReady()
                         ? AiHostRegistry::identity().storageLabelGen
                         : QStringLiteral("проекта"));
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
            mDetailsTabs->setTabText(0, tr("Сводка"));
        }
    }

    mDetailsTabs->setTabText(1, tr("Было → Станет (%1)").arg(diffRows.size()));
    refreshVerificationUiForRow(row);
    if (hasVisualPreview && mDetailsTabs->currentIndex() != 2 && mDetailsTabs->currentIndex() != 3) {
        mDetailsTabs->setCurrentIndex(0);
    }
}

void AiPlanReviewDialog::loadAsyncWordVisualCompare(const AiWordVisualPreviewRequest &req,
                                                    const QList<AiWordVisualRemarkAnchor> &remarks)
{
    const quint64 myGen = ++mAsyncPreviewGen;
    if (mAsyncCancelFlag) mAsyncCancelFlag->store(true, std::memory_order_relaxed);
    mAsyncCancelFlag = std::make_shared<std::atomic_bool>(false);
    if (!mAsyncActiveWorkers) mAsyncActiveWorkers = std::make_shared<std::atomic_int>(0);
    mAsyncPreviewBusy = true;
    mVisualRemarks = remarks;

    if (!mTempDir) mTempDir = new QTemporaryDir();
    const QString outDir = mTempDir->isValid()
                               ? (mTempDir->path() + QStringLiteral("/wordvis_%1").arg(myGen))
                               : QString();
    if (!outDir.isEmpty()) QDir().mkpath(outDir);

    auto cancelFlag = mAsyncCancelFlag;
    auto workerCounter = mAsyncActiveWorkers;
    workerCounter->fetch_add(1, std::memory_order_acq_rel);
    QPointer<AiPlanReviewDialog> self(this);

    QThread *worker = QThread::create([self, myGen, req, outDir, cancelFlag, workerCounter]() {
        auto decWorker = qScopeGuard([&]() {
            workerCounter->fetch_sub(1, std::memory_order_acq_rel);
        });
        AiWordVisualPreviewResult res;
        {
            AiToolCancelScope scope(cancelFlag.get());
            AiWordVisualPreviewEngine::renderCompare(req, res);
        }

        QList<QPair<QString, QString>> beforePairs;
        QList<QPair<QString, QString>> afterPairs;
        QList<int> pageNums;
        if (res.ok && !cancelFlag->load(std::memory_order_relaxed) && !outDir.isEmpty()) {
            for (const AiWordVisualPageDiff &pd : res.pages) {
                if (cancelFlag->load(std::memory_order_relaxed)) break;
                const QString lbl = tr("Стр. %1").arg(pd.pageNumber);
                QString afterPath, beforePath;
                if (!pd.afterImage.isNull()) {
                    afterPath = outDir + QStringLiteral("/after_p%1.png").arg(pd.pageNumber);
                    pd.afterImage.save(afterPath, "PNG");
                }
                if (!pd.beforeImage.isNull()) {
                    beforePath = outDir + QStringLiteral("/before_p%1.png").arg(pd.pageNumber);
                    pd.beforeImage.save(beforePath, "PNG");
                }
                if (!afterPath.isEmpty()) {
                    afterPairs.append({afterPath, lbl});
                    beforePairs.append({beforePath, lbl});
                    pageNums.append(pd.pageNumber);
                }
            }
        }

        if (!self) return;
        QMetaObject::invokeMethod(self.data(), [self, myGen, res, beforePairs, afterPairs, pageNums, cancelFlag]() {
            if (!self) return;
            // Strict generation guard: stale slow jobs never overwrite newer selection!
            if (myGen != self->mAsyncPreviewGen || cancelFlag->load(std::memory_order_relaxed)) {
                return;
            }
            self->mAsyncPreviewBusy = false;
            self->mVisualPageNumbers = pageNums;
            self->mCurrentVisuals = CachedActionVisuals{};
            self->mCurrentVisuals.loaded = res.ok && !afterPairs.isEmpty();
            self->mCurrentVisuals.preferCanvas = self->mCurrentVisuals.loaded;
            self->mCurrentVisuals.beforePages = beforePairs;
            self->mCurrentVisuals.afterPages = afterPairs;

            QStringList diagLines = res.environmentDiagnostics;
            if (!res.ok && !res.error.isEmpty()) diagLines.prepend(res.error);
            const QString diagText = diagLines.join(QStringLiteral(" | "));
            self->mCurrentVisuals.visualDiagnostics = diagText;
            if (self->mVisualDiagLabel) {
                self->mVisualDiagLabel->setText(diagText);
                self->mVisualDiagLabel->setVisible(!diagText.isEmpty());
            }

            if (self->mCurrentVisuals.preferCanvas && !afterPairs.isEmpty()) {
                self->mPreviewStack->setCurrentWidget(self->mCanvasContainer);
                self->mSheetCombo->blockSignals(true);
                self->mSheetCombo->clear();
                for (int i = 0; i < afterPairs.size(); ++i) {
                    self->mSheetCombo->addItem(tr("Страница %1/%2 (%3)")
                                                   .arg(i + 1).arg(afterPairs.size()).arg(afterPairs.at(i).second));
                }
                self->mSheetCombo->setCurrentIndex(0);
                self->mSheetCombo->setVisible(true);
                self->mSheetCombo->blockSignals(false);
                self->syncCompareSheetAt(0);
            }
            emit self->asyncWordVisualPreviewReady(myGen, res.ok);
        }, Qt::QueuedConnection);
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

bool AiPlanReviewDialog::jumpToVisualRemark(const QString &remarkId)
{
    for (const AiWordVisualRemarkAnchor &rm : mVisualRemarks) {
        if (rm.remarkId != remarkId) continue;
        int targetIdx = -1;
        for (int i = 0; i < mVisualPageNumbers.size(); ++i) {
            if (mVisualPageNumbers.at(i) == rm.pageNumber) {
                targetIdx = i;
                break;
            }
        }
        if (targetIdx < 0 && !mCurrentVisuals.afterPages.isEmpty()) {
            targetIdx = qBound(0, rm.pageNumber - 1, mCurrentVisuals.afterPages.size() - 1);
        }
        if (targetIdx < 0 || targetIdx >= mCurrentVisuals.afterPages.size()) return false;
        mSheetCombo->blockSignals(true);
        mSheetCombo->setCurrentIndex(targetIdx);
        mSheetCombo->blockSignals(false);
        syncCompareSheetAt(targetIdx);
        if (mModeOverlayBtn && mModeOverlayBtn->isVisible()) {
            mModeOverlayBtn->click();
        }
        return true;
    }
    return false;
}

QString AiPlanReviewDialog::displayedVisualDiagnostics() const
{
    return mVisualDiagLabel ? mVisualDiagLabel->text() : QString();
}

bool AiPlanReviewDialog::selectDisplayedSheetIndex(int index)
{
    if (index < 0 || index >= mCurrentVisuals.afterPages.size()) {
        return false;
    }
    if (mSheetCombo && index < mSheetCombo->count()) {
        mSheetCombo->blockSignals(true);
        mSheetCombo->setCurrentIndex(index);
        mSheetCombo->blockSignals(false);
    }
    syncCompareSheetAt(index);
    return true;
}

int AiPlanReviewDialog::diffRowCount() const
{
    return mDiffTable ? mDiffTable->rowCount() : 0;
}

QString AiPlanReviewDialog::diffTableSummaryText() const
{
    if (!mDiffTable) return {};
    QStringList lines;
    for (int r = 0; r < mDiffTable->rowCount(); ++r) {
        const QString f = mDiffTable->item(r, 0) ? mDiffTable->item(r, 0)->text() : QString();
        const QString o = mDiffTable->item(r, 1) ? mDiffTable->item(r, 1)->text() : QString();
        const QString n = mDiffTable->item(r, 2) ? mDiffTable->item(r, 2)->text() : QString();
        lines << QStringLiteral("%1 | %2 -> %3").arg(f, o, n);
    }
    return lines.join(QLatin1Char('\n'));
}

bool AiPlanReviewDialog::hasDisplayedBeforeVisual() const
{
    return mCompareCanvas && mCompareCanvas->hasBeforeSheet();
}

QImage AiPlanReviewDialog::currentDisplayedBeforeImage() const
{
    return mCompareCanvas ? mCompareCanvas->beforeImage() : QImage();
}

QImage AiPlanReviewDialog::currentDisplayedAfterImage() const
{
    return mCompareCanvas ? mCompareCanvas->afterImage() : QImage();
}

QImage AiPlanReviewDialog::currentDisplayedOverlayImage() const
{
    return mCompareCanvas ? mCompareCanvas->overlayImage() : QImage();
}

int AiPlanReviewDialog::currentCompareMode() const
{
    return mCompareCanvas ? static_cast<int>(mCompareCanvas->mode()) : -1;
}

QString AiPlanReviewDialog::actionKeyForRow(int row) const
{
    if (!mActions || row < 0 || row >= mActions->size()) {
        return QString();
    }
    const AiStagedAction &act = mActions->at(row);
    return act.id.trimmed().isEmpty() ? QStringLiteral("act_%1").arg(row) : act.id.trimmed();
}

void AiPlanReviewDialog::syncCorePlanStaging()
{
    mVerificationByActionId.clear();
    mRecoveredDraftReceipts.clear();
    if (!mActions) {
        return;
    }

    QList<AiStagedPlanAction> planActions;
    planActions.reserve(mActions->size());

    for (int i = 0; i < mActions->size(); ++i) {
        const AiStagedAction &act = mActions->at(i);
        const QString aid = actionKeyForRow(i);

        AiStagedPlanAction pa;
        pa.actionId = aid;
        pa.toolName = act.toolName;
        pa.arguments = act.arguments;
        pa.draftTxId = act.draftTxId;
        pa.verifiedDraftSha256 = act.verifiedDraftSha256;
        pa.effects = AiToolAccessPolicy::evaluateEffects(act.toolName, act.arguments);
        pa.blockReasons = act.blockReasons;

        const QString jPath = act.draftJournalPath.trimmed();
        if (!jPath.isEmpty() && QFileInfo::exists(jPath)) {
            QFile jf(jPath);
            AiPublishReceipt rec;
            if (jf.open(QIODevice::ReadOnly)) {
                const QJsonDocument jDoc = QJsonDocument::fromJson(jf.readAll());
                if (jDoc.isObject() && AiPublishReceipt::fromJson(jDoc.object(), rec)) {
                    mRecoveredDraftReceipts.insert(aid, rec);
                    if (pa.draftTxId.isEmpty() && !rec.transactionId.isEmpty()) {
                        pa.draftTxId = rec.transactionId;
                    }
                    if (pa.verifiedDraftSha256.isEmpty() && !rec.artifact.sha256.isEmpty()) {
                        pa.verifiedDraftSha256 = rec.artifact.sha256;
                    }
                    if (rec.outcomeUnknown || rec.state == AiTransactionState::UnknownOutcome) {
                        pa.blockReasons << tr("Неподтверждённый исход публикации черновика (%1) — требуется сверка реестра")
                                               .arg(rec.idempotencyKey);
                    }
                }
            }
        }

        if (!act.verificationOutcomeJson.isEmpty()) {
            AiEditVerificationOutcome vo;
            vo.passed = act.verificationOutcomeJson.value(QStringLiteral("passed")).toBool(false);
            vo.status = act.verificationOutcomeJson.value(QStringLiteral("status")).toString(QStringLiteral("verified"));
            vo.clarificationPrompt = act.verificationOutcomeJson.value(QStringLiteral("clarification_prompt")).toString();
            vo.beforeSha256 = act.verificationOutcomeJson.value(QStringLiteral("before_sha256")).toString();
            vo.afterSha256 = act.verificationOutcomeJson.value(QStringLiteral("after_sha256")).toString();
            for (const QJsonValue &v : act.verificationOutcomeJson.value(QStringLiteral("verified_checks")).toArray()) {
                vo.verifiedChecks << v.toString();
            }
            for (const QJsonValue &v : act.verificationOutcomeJson.value(QStringLiteral("failed_checks")).toArray()) {
                vo.failedChecks << v.toString();
            }
            mVerificationByActionId.insert(aid, vo);
            if (pa.verifiedDraftSha256.isEmpty() && !vo.afterSha256.isEmpty()) {
                pa.verifiedDraftSha256 = vo.afterSha256;
            }
            if (!vo.passed) {
                pa.blockReasons << tr("Самопроверка (%1): %2")
                                       .arg(vo.status, vo.failedChecks.join(QStringLiteral("; ")));
            }
        } else {
            const QString ext = QFileInfo(act.previewFilePath).suffix().toLower();
            if (!act.previewFilePath.isEmpty() &&
                (ext == QLatin1String("docx") || ext == QLatin1String("dwg"))) {
                AiEditVerificationSpec spec;
                spec.domain = ext;
                spec.beforeFilePath = act.baseFilePath;
                spec.afterFilePath = act.previewFilePath;
                spec.expectedSha256Changed = !act.baseFilePath.trimmed().isEmpty();
                spec.reportedChangeCount = 1;
                const AiEditVerificationOutcome vo = AiEditSelfVerificationGate::verifyEdit(spec);
                mVerificationByActionId.insert(aid, vo);
                if (pa.verifiedDraftSha256.isEmpty() && !vo.afterSha256.isEmpty()) {
                    pa.verifiedDraftSha256 = vo.afterSha256;
                }
                if (!vo.passed) {
                    pa.blockReasons << tr("Самопроверка (%1): %2")
                                           .arg(vo.status, vo.failedChecks.join(QStringLiteral("; ")));
                }
            }
        }

        planActions.append(pa);
    }

    const AiStagedPlanSnapshot snap = mCoreStagingService.stageActions(QStringLiteral("ui_plan_review"), planActions);
    mCorePlanId = snap.planId;
}

void AiPlanReviewDialog::refreshVerificationUiForRow(int row)
{
    const AiStagedPlanSnapshot snap = corePlanSnapshot();
    const QString aid = actionKeyForRow(row);
    const bool hasVer = !aid.isEmpty() && mVerificationByActionId.contains(aid);
    const AiEditVerificationOutcome ver = mVerificationByActionId.value(aid);
    const bool hasRec = !aid.isEmpty() && mRecoveredDraftReceipts.contains(aid);
    const AiPublishReceipt rec = mRecoveredDraftReceipts.value(aid);

    QStringList actionBlocks;
    if (row >= 0 && row < snap.actions.size()) {
        actionBlocks = snap.actions.at(row).blockReasons;
    }

    if (mVerificationBadge) {
        if (!actionBlocks.isEmpty()) {
            mVerificationBadge->setText(tr("⛔ Заблокировано самопроверкой (%1)").arg(actionBlocks.size()));
            mVerificationBadge->setStyleSheet(QStringLiteral("color: %1; font-size: 8pt; font-weight: 600;").arg(AiDialogTheme::palette(mDarkTheme).danger.name()));
        } else if (hasVer && ver.passed) {
            mVerificationBadge->setText(tr("✅ Самопроверка пройдена (%1) · Версия плана v%2")
                                            .arg(ver.status)
                                            .arg(snap.approvalVersion));
            mVerificationBadge->setStyleSheet(QStringLiteral("color: %1; font-size: 8pt; font-weight: 600;").arg(AiDialogTheme::palette(mDarkTheme).success.name()));
        } else if (hasRec) {
            mVerificationBadge->setText(tr("Черновик %1 (%2) · Версия плана v%3")
                                            .arg(rec.transactionId, AiPublishReceipt::stateToString(rec.state))
                                            .arg(snap.approvalVersion));
            mVerificationBadge->setStyleSheet(QStringLiteral("color: #2563eb; font-size: 8pt; font-weight: 600;"));
        } else {
            mVerificationBadge->setText(tr("📋 Версия плана %1 · %2")
                                            .arg(snap.approvalVersion)
                                            .arg(effectsText(snap.totalEffects)));
            mVerificationBadge->setStyleSheet(QStringLiteral("color: %1; font-size: 8pt;").arg(AiDialogTheme::palette(mDarkTheme).textMuted.name()));
        }
    }

    if (mDetailsTabs && mDetailsTabs->count() > 3) {
        mDetailsTabs->setTabText(
            3,
            snap.blockReasons.isEmpty()
                ? tr("Проверка (v%1)").arg(snap.approvalVersion)
                : tr("Проверка (%1 бл.)").arg(snap.blockReasons.size()));
    }

    if (!mVerificationView) {
        return;
    }

    QStringList lines;
    lines << QStringLiteral("Номер плана: %1 | Версия согласования: v%2 | Требует переутверждения: %3")
                 .arg(snap.planId.isEmpty() ? QStringLiteral("—") : snap.planId)
                 .arg(snap.approvalVersion)
                 .arg(snap.requiresReapproval ? QStringLiteral("ДА (после быстрой правки)") : QStringLiteral("нет"));
    lines << QStringLiteral("Что делает план: %1")
                 .arg(effectsText(snap.totalEffects));
    if (!snap.blockReasons.isEmpty()) {
        lines << QStringLiteral("Блокировки плана: ") + snap.blockReasons.join(QStringLiteral(" | "));
    }
    lines << QString();

    if (hasVer) {
        lines << QStringLiteral("Самопроверка [AiEditSelfVerificationGate]");
        lines << QStringLiteral("  Статус: %1 (пройдена: %2)")
                     .arg(ver.status, ver.passed ? QStringLiteral("да") : QStringLiteral("нет"));
        if (!ver.beforeSha256.isEmpty()) {
            lines << QStringLiteral("  SHA-256 до:    %1").arg(ver.beforeSha256);
        }
        if (!ver.afterSha256.isEmpty()) {
            lines << QStringLiteral("  SHA-256 после: %1").arg(ver.afterSha256);
        }
        if (!ver.verifiedChecks.isEmpty()) {
            lines << QStringLiteral("  Пройдено проверок (%1): %2")
                         .arg(ver.verifiedChecks.size())
                         .arg(ver.verifiedChecks.join(QStringLiteral(", ")));
        }
        if (!ver.failedChecks.isEmpty()) {
            lines << QStringLiteral("  Ошибки (%1): %2")
                         .arg(ver.failedChecks.size())
                         .arg(ver.failedChecks.join(QStringLiteral(", ")));
        }
        if (!ver.clarificationPrompt.isEmpty()) {
            lines << QStringLiteral("  Уточнение: %1").arg(ver.clarificationPrompt);
        }
    } else {
        lines << QStringLiteral("Самопроверка [AiEditSelfVerificationGate] Проверка файла не требуется для этого типа действия.");
    }
    lines << QString();

    if (hasRec) {
        lines << QStringLiteral("Черновик [AiDraftTransaction]");
        lines << QStringLiteral("  Номер операции: %1").arg(rec.transactionId);
        lines << QStringLiteral("  Состояние: %1 | Ключ повтора: %2")
                     .arg(AiPublishReceipt::stateToString(rec.state), rec.idempotencyKey);
        if (!rec.artifact.sha256.isEmpty()) {
            lines << QStringLiteral("  SHA-256 артефакта: %1 (%2 Б)")
                         .arg(rec.artifact.sha256)
                         .arg(rec.artifact.sizeBytes);
        }
        if (!rec.artifact.stagingPath.isEmpty()) {
            lines << QStringLiteral("  Черновик: %1").arg(rec.artifact.stagingPath);
        }
        if (!rec.error.isEmpty()) {
            lines << QStringLiteral("  Примечание: %1").arg(rec.error);
        }
    } else {
        lines << QStringLiteral("Черновик [AiDraftTransaction] Для этого действия черновик не создавался.");
    }

    mVerificationView->setPlainText(lines.join(QLatin1Char('\n')));
}

AiStagedPlanSnapshot AiPlanReviewDialog::corePlanSnapshot() const
{
    if (mCorePlanId.isEmpty() || !mCoreStagingService.hasPlan(mCorePlanId)) {
        return AiStagedPlanSnapshot();
    }
    return mCoreStagingService.snapshot(mCorePlanId);
}

AiEditVerificationOutcome AiPlanReviewDialog::verificationOutcomeForRow(int row) const
{
    return mVerificationByActionId.value(actionKeyForRow(row));
}

AiPublishReceipt AiPlanReviewDialog::recoveredDraftReceiptForRow(int row) const
{
    return mRecoveredDraftReceipts.value(actionKeyForRow(row));
}

bool AiPlanReviewDialog::rerunVerificationForRow(int row)
{
    if (!mActions || row < 0 || row >= mActions->size()) {
        return false;
    }
    const QString aid = actionKeyForRow(row);
    AiStagedAction &act = (*mActions)[row];
    const QString ext = QFileInfo(act.previewFilePath).suffix().toLower();
    if (act.previewFilePath.isEmpty() || (ext != QLatin1String("docx") && ext != QLatin1String("dwg"))) {
        refreshVerificationUiForRow(row);
        return true;
    }
    AiEditVerificationSpec spec;
    spec.domain = ext;
    spec.beforeFilePath = act.baseFilePath;
    spec.afterFilePath = act.previewFilePath;
    spec.expectedSha256Changed = !act.baseFilePath.trimmed().isEmpty();
    spec.reportedChangeCount = 1;
    const AiEditVerificationOutcome vo = AiEditSelfVerificationGate::verifyEdit(spec);
    mVerificationByActionId.insert(aid, vo);
    act.verifiedDraftSha256 = vo.afterSha256;
    if (vo.passed) {
        act.blockReasons.clear();
    } else {
        act.blockReasons = {tr("Самопроверка (%1): %2").arg(vo.status, vo.failedChecks.join(QStringLiteral("; ")))};
    }
    syncCorePlanStaging();
    showActionDetails(row);
    return vo.passed;
}

bool AiPlanReviewDialog::applyQuickEditViaCorePlan(int row,
                                                   const QJsonObject &patch,
                                                   const QString &branchDisplayPath,
                                                   QString *errOut)
{
    if (!mActions || row < 0 || row >= mActions->size()) {
        if (errOut) *errOut = QStringLiteral("Некорректный индекс действия.");
        return false;
    }
    AiStagedAction &act = (*mActions)[row];
    if (!applyQuickEditsToAction(act, patch, branchDisplayPath)) {
        if (errOut) *errOut = QStringLiteral("Не удалось применить патч к действию.");
        return false;
    }
    mListModified = true;
    const QString aid = actionKeyForRow(row);
    if (!mCorePlanId.isEmpty()) {
        if (!mCoreStagingService.applyQuickEdit(mCorePlanId, aid, act.arguments, act.verifiedDraftSha256, errOut)) {
            return false;
        }
    }
    refreshVerificationUiForRow(row);
    return true;
}

QString AiPlanReviewDialog::verificationSummaryText() const
{
    return mVerificationView ? mVerificationView->toPlainText() : QString();
}

int AiPlanReviewDialog::blockedActionCount() const
{
    const AiStagedPlanSnapshot snap = corePlanSnapshot();
    int cnt = 0;
    for (const AiStagedPlanAction &a : snap.actions) {
        if (!a.blockReasons.isEmpty()) {
            ++cnt;
        }
    }
    return cnt;
}
