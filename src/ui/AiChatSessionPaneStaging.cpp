#include "AiChatSessionPane.h"
#include "AiChatSessionPaneInternal.h"
#include "AiQualityObserver.h"
#include "AiDialogTheme.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiSpecialistDelegator.h"
#include "AiAgentService.h"
#include "AiAgentTelemetryBar.h"
#include "AiPromptLibraryDialog.h"
#include "AiBridgeServer.h"
#include "AiCadOfficeEngine.h"
#include "AiCliSubscriptionBackend.h"
#include "AiContextCompactor.h"
#include "AiDomainGuide.h"
#include "AiDrawingMarkupDialog.h"
#include "AiDwgEngine.h"
#include "AiEvalDialog.h"
#include "AiHostBridge.h"
#include "AiIfc3dViewerWidget.h"
#include "AiImageViewerDialog.h"
#include "AiMarkdownViewer.h"
#include "AiOfficeStudioWidget.h"
#include "AiPlanReviewDialog.h"
#include "AiSessionStore.h"
#include "AiSettingsDialog.h"
#include "AiToolCancellation.h"
#include "AiTranscriptRenderer.h"
#include "AiWebTools.h"
#include "security/AiOutboundEgressGate.h"
#include "security/AiSecurityAuditCenter.h"
#include "twin/AiProjectTwinSync.h"

#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QLibrary>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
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
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QSharedPointer>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionComboBox>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextList>
#include <QTextTable>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QUrlQuery>
#include <QUuid>
#include <QVBoxLayout>

#include <cmath>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <objbase.h>
#endif

using namespace AiChatPaneInternal;

QString AiChatSessionPane::currentProjectTwinSummary(bool *hasTwinOut,
                                                     bool *inSyncOut,
                                                     QString *tooltipOut,
                                                     QString *folderOut) const
{
    if (hasTwinOut) *hasTwinOut = false;
    if (inSyncOut) *inSyncOut = false;
    if (tooltipOut) tooltipOut->clear();
    if (folderOut) folderOut->clear();

    bool anyTwin = false;
    bool allInSync = true;
    bool anyError = false;
    QString firstTwinFolder;
    QString firstBadge;
    QStringList tipLines;

    for (const QString &dirPath : mAttachedLocalFolders) {
        const QString st = mAttachedFolderTwinStatus.value(dirPath).trimmed();
        if (st.isEmpty()) continue;
        anyTwin = true;
        if (firstTwinFolder.isEmpty()) firstTwinFolder = dirPath;
        const bool isErr = st.startsWith(QStringLiteral("Ошибка"), Qt::CaseInsensitive) ||
                           st.startsWith(QLatin1String("SYNC_CHECK_ERROR"), Qt::CaseInsensitive);
        const bool ok = !isErr && mAttachedFolderTwinInSync.value(dirPath, st.startsWith(QLatin1String("IN_SYNC")));
        if (isErr) anyError = true;
        if (!ok) allInSync = false;
        if (firstBadge.isEmpty()) {
            const int paren = st.indexOf(QLatin1Char('('));
            if (paren > 0 && st.startsWith(QLatin1String("IN_SYNC"))) {
                const int endP = st.indexOf(QLatin1Char(' '), paren);
                const int closeP = st.indexOf(QLatin1Char(')'), paren);
                const QString counts = (endP > paren) ? st.mid(paren, endP - paren) + QLatin1Char(')')
                                                      : (closeP > paren ? st.mid(paren, closeP - paren + 1) : QString());
                firstBadge = counts.isEmpty() ? QStringLiteral("IN_SYNC") : QStringLiteral("IN_SYNC %1").arg(counts);
            } else if (paren > 0 && st.startsWith(QLatin1String("OUT_OF_SYNC"))) {
                const int endP = st.indexOf(QLatin1Char(' '), paren);
                const int closeP = st.indexOf(QLatin1Char(')'), paren);
                const QString counts = (endP > paren) ? st.mid(paren, endP - paren) + QLatin1Char(')')
                                                      : (closeP > paren ? st.mid(paren, closeP - paren + 1) : QString());
                firstBadge = counts.isEmpty() ? QStringLiteral("OUT_OF_SYNC") : QStringLiteral("OUT_OF_SYNC %1").arg(counts);
            } else {
                firstBadge = st;
            }
        }
        tipLines << QStringLiteral("📁 %1: %2").arg(QFileInfo(dirPath).fileName(), st);
    }

    if (!anyTwin) {
        return QString();
    }

    if (hasTwinOut) *hasTwinOut = true;
    if (inSyncOut) *inSyncOut = allInSync && !anyError;
    if (folderOut) *folderOut = firstTwinFolder;

    QString summary;
    if (anyError) {
        summary = tr("⚠️ Twin: ошибка");
    } else if (allInSync) {
        summary = tr("🧩 Twin: %1").arg(firstBadge.isEmpty() ? QStringLiteral("IN_SYNC") : firstBadge);
    } else {
        summary = tr("🧩 Twin: %1").arg(firstBadge.isEmpty() ? QStringLiteral("OUT_OF_SYNC") : firstBadge);
    }
    if (tooltipOut) {
        *tooltipOut = tipLines.join(QLatin1Char('\n')) +
                      tr("\nНажмите, чтобы проверить синхронизацию Project Twin (check_project_sync).");
    }
    return summary;
}

void AiChatSessionPane::updateTwinStatusUi()
{
    bool hasTwin = false;
    bool allInSync = false;
    QString tip;
    QString firstFolder;
    const QString summary = currentProjectTwinSummary(&hasTwin, &allInSync, &tip, &firstFolder);
    const bool hasError = hasTwin && !allInSync && summary.contains(tr("ошибка"), Qt::CaseInsensitive);
    const QString stateProp = !hasTwin
        ? QString()
        : (hasError ? QStringLiteral("err") : (allInSync ? QStringLiteral("ok") : QStringLiteral("warn")));

    if (mTwinStatusBtn) {
        mTwinStatusBtn->setText(summary);
        mTwinStatusBtn->setToolTip(tip);
        mTwinStatusBtn->setVisible(!mAttachBarCollapsed && hasTwin);
        if (mTwinStatusBtn->property("twinState").toString() != stateProp) {
            mTwinStatusBtn->setProperty("twinState", stateProp);
            if (QStyle *st = mTwinStatusBtn->style()) {
                st->unpolish(mTwinStatusBtn);
                st->polish(mTwinStatusBtn);
            }
            mTwinStatusBtn->update();
        }
    }
    if (mTwinCheckSyncBtn) {
        mTwinCheckSyncBtn->setVisible(!mAttachBarCollapsed && hasTwin);
    }
    if (mTwinProjectTeamBtn) {
        mTwinProjectTeamBtn->setVisible(!mAttachBarCollapsed && hasTwin);
    }
    if (mAttachTwinRowWidget) {
        mAttachTwinRowWidget->setVisible(!mAttachBarCollapsed && hasTwin);
    }
    refreshStageProgressFromWorkspace();
    emit projectTwinStatusChanged(summary, tip, hasTwin, allInSync, firstFolder);
}

QString AiChatSessionPane::checkAttachedFolderTwinSync(bool postSystemNote)
{
    if (mAttachedLocalFolders.isEmpty()) {
        updateTwinStatusUi();
        if (postSystemNote) {
            appendSystemNote(tr("Нет прикреплённых локальных папок для проверки синхронизации Project Twin."));
        }
        return QStringLiteral("NO_ATTACHED_FOLDERS");
    }

    QStringList htmlLines;
    bool anyTwinFound = false;
    bool anyOutOfSync = false;
    bool anyError = false;

    for (const QString &dirPath : mAttachedLocalFolders) {
        const QString folderName = QFileInfo(dirPath).fileName().isEmpty() ? dirPath : QFileInfo(dirPath).fileName();
        const QString twinPath = AiProjectTwinSync::findProjectTwinInFolder(dirPath, false);
        if (twinPath.isEmpty()) {
            mAttachedFolderTwinStatus.remove(dirPath);
            mAttachedFolderTwinInSync.remove(dirPath);
            mAttachedFolderTwinPath.remove(dirPath);
            htmlLines << tr("📁 <b>%1</b>: <code>project_twin.json</code> не найден.")
                             .arg(folderName.toHtmlEscaped());
            continue;
        }

        anyTwinFound = true;
        mAttachedFolderTwinPath.insert(dirPath, twinPath);

        AiBuildingIr ir;
        QString err;
        if (!AiBuildingIr::loadFromFile(twinPath, ir, &err)) {
            const QString errMsg = err.isEmpty() ? tr("Не удалось прочитать project_twin.json.") : err;
            mAttachedFolderTwinStatus.insert(dirPath, tr("Ошибка чтения: %1").arg(errMsg));
            mAttachedFolderTwinInSync.insert(dirPath, false);
            anyError = true;
            htmlLines << tr("⚠️ <b>%1</b>: ошибка чтения Project Twin (%2)")
                             .arg(folderName.toHtmlEscaped(), errMsg.toHtmlEscaped());
            continue;
        }

        const QString explicitRoot =
            (QFileInfo(dirPath).fileName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) != 0)
                ? dirPath
                : QString();
        const AiProjectSyncReport rep = AiProjectTwinSync::checkProjectSyncFromFile(twinPath, explicitRoot);
        if (!rep.ok) {
            const QString errBadge = QStringLiteral("SYNC_CHECK_ERROR: %1").arg(rep.error);
            mAttachedFolderTwinStatus.insert(dirPath, errBadge);
            mAttachedFolderTwinInSync.insert(dirPath, false);
            anyError = true;
            htmlLines << tr("⚠️ <b>%1</b>: ошибка проверки синхронизации (%2)")
                             .arg(folderName.toHtmlEscaped(), rep.error.toHtmlEscaped());
            continue;
        }

        const QString badge = rep.inSync
            ? QStringLiteral("IN_SYNC (%1/%2 актуальны)").arg(rep.upToDateCount).arg(rep.totalArtifacts)
            : QStringLiteral("OUT_OF_SYNC (%1/%2 актуальны, устарело=%3, отсутствует=%4)")
                  .arg(rep.upToDateCount)
                  .arg(rep.totalArtifacts)
                  .arg(rep.staleCount)
                  .arg(rep.missingCount);
        mAttachedFolderTwinStatus.insert(dirPath, badge);
        mAttachedFolderTwinInSync.insert(dirPath, rep.inSync);
        if (!rep.inSync) anyOutOfSync = true;

        QString detail = tr("🧩 <b>%1</b>: <b>%2</b>").arg(folderName.toHtmlEscaped(), badge.toHtmlEscaped());
        if (!rep.staleArtifacts.isEmpty()) {
            detail += tr(" · устарели: <code>%1</code>").arg(rep.staleArtifacts.join(QStringLiteral(", ")).toHtmlEscaped());
        }
        if (!rep.missingArtifacts.isEmpty()) {
            detail += tr(" · отсутствуют: <code>%1</code>").arg(rep.missingArtifacts.join(QStringLiteral(", ")).toHtmlEscaped());
        }
        htmlLines << detail;
    }

    updateAttachmentsBar();

    if (postSystemNote) {
        appendSystemNote(
            tr("<b>🧩 Проверка синхронизации Project Twin:</b><br>%1").arg(htmlLines.join(QStringLiteral("<br>"))),
            anyError);
    }

    if (anyError) return QStringLiteral("ERROR");
    if (!anyTwinFound) return QStringLiteral("NOT_FOUND");
    if (anyOutOfSync) return QStringLiteral("OUT_OF_SYNC");
    return QStringLiteral("IN_SYNC");
}

void AiChatSessionPane::updateStagingBar()
{
    if (!mStagingBar) return;
    const int count = mStagedActions.size();
    // Do not pop up the Plan Review bar mid-generation or while paused at the step limit;
    // wait until the assistant turn finishes completely (or while plan execution itself is running).
    mStagingBar->setVisible(mApplyingPlan || (!mBusy && !mPausedAtStepLimit && count > 0));
    if (mReviewBtn) mReviewBtn->setEnabled(!mApplyingPlan);
    if (mApproveBtn) mApproveBtn->setEnabled(!mApplyingPlan);
    if (mDiscardBtn) mDiscardBtn->setEnabled(!mApplyingPlan);
    if (mApplyingPlan) {
        return;
    }
    if (count > 0) {
        bool hasDbActions = false;
        bool hasLocalActions = false;
        for (const auto &act : mStagedActions) {
            if (act.toolName == QLatin1String("save_local_file")) {
                hasLocalActions = true;
            } else {
                hasDbActions = true;
            }
        }
        QString statusTail = tr("изменения ещё не применены");
        if (hasLocalActions && !hasDbActions) {
            statusTail = tr("в прикреплённую папку ещё не сохранено");
        } else if (hasDbActions && !hasLocalActions) {
            statusTail = tr("%1 ещё не сохранено").arg(AiHostRegistry::identity().storageLabelAcc);
        }
        mStagingLabel->setText(tr("План изменений (черновик): %1 %2 — %3")
                                   .arg(count)
                                   .arg(count == 1 ? tr("действие") : (count < 5 ? tr("действия") : tr("действий")),
                                        statusTail));
    }
    emit statusChanged(mCurrentSessionId);
}

QString AiChatSessionPane::formatPlotLabel(int plotId, const QJsonObject &fallbackObj)
{
    auto clip = [](QString s, int maxLen) -> QString {
        s = s.simplified();
        if (s.size() > maxLen) s = s.left(maxLen - 1) + QStringLiteral("…");
        return s;
    };

    QString code;
    QString sheet;
    QString nameTop;
    QString nameBot;
    QString blockName;
    QString ext;
    int projId = 0;
    QString projName;

    auto *host = AiHostRegistry::host();
    if (plotId > 0) {
        // Pure in-memory lookup ONLY! Never trigger SQL on GUI thread during label formatting.
        AiHostDocumentInfo docInfo;
        if (host->getLoadedDocumentInfoInMemory(plotId, docInfo)) {
            code = docInfo.code.trimmed();
            sheet = docInfo.sheet.trimmed();
            nameTop = docInfo.nameTop.trimmed();
            nameBot = docInfo.name.trimmed();
            blockName = docInfo.blockName.trimmed();
            ext = docInfo.extension.trimmed().toLower();
            while (ext.startsWith('.')) ext.remove(0, 1);
            projId = docInfo.projectId;
        }
    }

    if (projId == 0) projId = fallbackObj.value("project_id").toInt(0);
    if (projId > 0) {
        AiHostProjectInfo projInfo;
        if (host->getProjectInfo(projId, projInfo)) {
            projName = projInfo.shortName.trimmed();
            if (projName.isEmpty()) projName = projInfo.name.trimmed();
        }
    }
    if (projName.isEmpty()) projName = fallbackObj.value("project_name").toString().trimmed();

    if (code.isEmpty()) code = fallbackObj.value("code").toString().trimmed();
    if (nameTop.isEmpty()) nameTop = fallbackObj.value("name_top").toString().trimmed();
    if (nameBot.isEmpty()) nameBot = fallbackObj.value("name").toString().trimmed();
    if (nameBot.isEmpty()) nameBot = fallbackObj.value("title").toString().trimmed();
    if (ext.isEmpty()) {
        ext = fallbackObj.value("format").toString().trimmed().toLower();
        if (ext.isEmpty()) ext = fallbackObj.value("extension").toString().trimmed().toLower();
        while (ext.startsWith('.')) ext.remove(0, 1);
    }

    QString title;
    if (!nameTop.isEmpty() && !nameBot.isEmpty() && nameTop.compare(nameBot, Qt::CaseInsensitive) != 0) {
        title = nameTop + QStringLiteral(" / ") + nameBot;
    } else if (!nameBot.isEmpty()) {
        title = nameBot;
    } else if (!nameTop.isEmpty()) {
        title = nameTop;
    } else if (!blockName.isEmpty()) {
        title = blockName;
    }

    QString prefix;
    if (!code.isEmpty()) {
        prefix = code;
        if (!sheet.isEmpty()) prefix += QStringLiteral(" л.%1").arg(sheet);
    }

    QString mainPart;
    if (!prefix.isEmpty() && !title.isEmpty()) {
        mainPart = QStringLiteral("%1 — %2").arg(prefix, clip(title, 68));
    } else if (!title.isEmpty()) {
        mainPart = clip(title, 76);
    } else if (!prefix.isEmpty()) {
        mainPart = prefix;
    }

    QStringList meta;
    if (!ext.isEmpty()) meta << ext;
    if (plotId > 0) meta << QStringLiteral("#%1").arg(plotId);
    if (projId == -1) {
        meta << tr("База шаблонов #-1");
    } else if (projId > 0) {
        meta << (projName.isEmpty()
                     ? tr("пр. #%1").arg(projId)
                     : tr("пр. #%1 «%2»").arg(projId).arg(clip(projName, 28)));
    }

    if (!mainPart.isEmpty()) {
        return meta.isEmpty()
            ? QStringLiteral("«%1»").arg(mainPart)
            : QStringLiteral("«%1» (%2)").arg(mainPart, meta.join(QStringLiteral(", ")));
    }
    if (plotId > 0) {
        return projId > 0
            ? tr("документ #%1 (пр. #%2)").arg(plotId).arg(projId)
            : tr("документ #%1").arg(plotId);
    }
    return QString();
}

QString AiChatSessionPane::formatProjectLabel(int projectId, const QJsonObject &fallbackObj)
{
    if (projectId == -1) {
        return tr("«База шаблонов» (#-1)");
    }
    QString name;
    if (projectId > 0) {
        AiHostProjectInfo projInfo;
        if (AiHostRegistry::host()->getProjectInfo(projectId, projInfo)) {
            name = projInfo.shortName.trimmed();
            if (name.isEmpty()) name = projInfo.name.trimmed();
        }
    }
    if (name.isEmpty()) name = fallbackObj.value("project_name").toString().trimmed();
    if (name.isEmpty()) name = fallbackObj.value("short_name").toString().trimmed();
    if (name.size() > 54) name = name.left(53) + QStringLiteral("…");

    if (!name.isEmpty() && projectId > 0) {
        return QStringLiteral("«%1» (#%2)").arg(name).arg(projectId);
    }
    if (!name.isEmpty()) {
        return QStringLiteral("«%1»").arg(name);
    }
    return projectId > 0 ? tr("проект #%1").arg(projectId) : QString();
}

QString AiChatSessionPane::formatToolTarget(const QString &toolName, const QJsonObject &args, const QJsonObject &resObj)
{
    auto clip = [](QString s, int maxLen) -> QString {
        s = s.simplified();
        if (s.size() > maxLen) s = s.left(maxLen - 1) + QStringLiteral("…");
        return s;
    };

    const int plotId = args.value("plot_id").toInt(0);
    const int projectId = args.value("project_id").toInt(0);

    if (toolName == "read_document_content" || toolName == "inspect_document_images") {
        QString target = plotId > 0
            ? formatPlotLabel(plotId, resObj)
            : QFileInfo(args.value("file_path").toString()).fileName();
        QStringList rangeParts;
        const int off = args.value("offset_chars").toInt(0);
        if (off > 0) rangeParts << tr("с %1 симв.").arg(off);
        const int startPg = args.value("start_page").toInt(0);
        const int maxPg = args.value("max_pages").toInt(0);
        if (startPg > 1 || (toolName == "inspect_document_images" && startPg >= 1)) {
            const int endPg = maxPg > 0 ? (startPg + maxPg - 1) : startPg;
            rangeParts << (endPg > startPg ? tr("стр. %1–%2").arg(startPg).arg(endPg) : tr("стр. %1").arg(startPg));
        }
        if (!rangeParts.isEmpty()) {
            target += QStringLiteral(" [%1]").arg(rangeParts.join(QStringLiteral(", ")));
        }
        return target;
    }

    if (toolName == "get_plot_details" || toolName == "export_plot_file" ||
        toolName == "open_plot_in_editor" || toolName == "update_plot_metadata" ||
        toolName == "add_plot_comment") {
        return formatPlotLabel(plotId, resObj);
    }

    if (toolName == "edit_word_document" || toolName == "review_word_document" ||
        toolName == "inspect_word_structure" || toolName == "convert_to_pdf" ||
        toolName == "edit_excel_document" ||
        toolName == "inspect_dwg" || toolName == "audit_dwg" ||
        toolName == "render_dwg_preview" || toolName == "render_dwg_region" ||
        toolName == "query_dwg_spatial" || toolName == "convert_cad_bim" ||
        toolName == "analyze_mep_network" || toolName == "extract_dwg_boq" || toolName == "modify_dwg_geometry" ||
        toolName == "edit_dwg_attributes" || toolName == "replace_dwg_text" ||
        toolName == "fix_dwg_layers" || toolName == "audit_purge_dwg" ||
        toolName == "manage_dwg_layer_state") {
        QString target = plotId > 0
            ? formatPlotLabel(plotId, resObj)
            : QFileInfo(args.value("file_path").toString()).fileName();
        const QString lay = args.value("layout").toString().trimmed();
        if (!lay.isEmpty()) target += tr(" [лист «%1»]").arg(lay);
        return target;
    }

    if (toolName == "write_workspace_file") {
        QString target = args.value("file_path").toString().trimmed();
        if (target.isEmpty()) target = args.value("output_path").toString().trimmed();
        return tr("Записать файл в рабочую папку: %1").arg(QDir::toNativeSeparators(target));
    }

    if (toolName == "run_autocad_script") {
        QString src = QFileInfo(args.value("file_path").toString()).fileName();
        if (src.isEmpty() && args.value("plot_id").toInt(0) > 0) {
            src = tr("документ #%1").arg(args.value("plot_id").toInt(0));
        }
        const QString out = QFileInfo(args.value("output_path").toString()).fileName();
        QString target = tr("Скрипт AutoCAD Core Console");
        if (!src.isEmpty()) target += tr(" для %1").arg(src);
        if (!out.isEmpty()) target += tr(" → %1").arg(out);
        return target;
    }

    if (toolName == QLatin1String("manage_dwg_plot_style")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString p = act == QLatin1String("inspect")
            ? args.value(QStringLiteral("file_path")).toString()
            : args.value(QStringLiteral("output_path")).toString();
        return tr("Стили печати .ctb/.stb: %1").arg(QFileInfo(p).fileName());
    }
    if (toolName == QLatin1String("package_dwg_etransmit")) {
        const QString zip = QFileInfo(args.value(QStringLiteral("output_zip_path")).toString()).fileName();
        return tr("ETRANSMIT-пакет%1").arg(zip.isEmpty() ? QString() : QStringLiteral(" → ") + zip);
    }
    if (toolName == QLatin1String("manage_dwg_tables")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString nm = args.value(QStringLiteral("name")).toString().trimmed();
        const QString f = QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName();
        return tr("Таблицы DWG (%1): %2 %3").arg(act, f, nm).trimmed();
    }
    if (toolName == QLatin1String("extract_dwg_data")) {
        const QString f = QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName();
        const QString csv = QFileInfo(args.value(QStringLiteral("output_csv_path")).toString()).fileName();
        return tr("Извлечение данных DWG: %1%2").arg(f, csv.isEmpty() ? QString() : QStringLiteral(" → ") + csv);
    }
    if (toolName == QLatin1String("wblock_export_dwg")) {
        return tr("WBLOCK: %1 → %2")
            .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName(),
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("inspect_cad_pattern")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString p = act == QLatin1String("export")
            ? args.value(QStringLiteral("output_path")).toString()
            : args.value(QStringLiteral("file_path")).toString();
        return tr("Шаблоны .lin/.pat: %1").arg(QFileInfo(p).fileName());
    }

    if (toolName == "save_local_file") {
        const QString srcFile = QFileInfo(args.value("file_path").toString()).fileName();
        const QString targetPath = QDir::toNativeSeparators(args.value("target_path").toString());
        return tr("Сохранить файл «%1» в прикреплённую папку: %2").arg(srcFile, targetPath);
    }

    if (toolName == "load_document_file") {
        const QString fname = QFileInfo(args.value("file_path").toString()).fileName();
        if (plotId > 0) {
            return tr("новая версия %1 ← «%2»").arg(formatPlotLabel(plotId), fname);
        }
        return tr("«%1» → %2").arg(fname, formatProjectLabel(projectId));
    }

    if (toolName == "search_documents") {
        QString q = clip(args.value("query").toString(), 48);
        const QString ext = args.value("extension").toString().trimmed();
        QString res = q.isEmpty() ? QString() : QStringLiteral("«%1»").arg(q);
        if (!ext.isEmpty()) res += QStringLiteral(" (.%1)").arg(ext);
        return res;
    }

    if (toolName == "list_projects") {
        const QString q = clip(args.value("query").toString(), 48);
        return q.isEmpty() ? tr("все активные") : QStringLiteral("«%1»").arg(q);
    }

    if (toolName == "list_plots") {
        QStringList parts;
        const QString pLbl = formatProjectLabel(projectId, resObj);
        if (!pLbl.isEmpty()) parts << pLbl;
        const QString sec = args.value("section").toString().trimmed();
        if (!sec.isEmpty()) parts << tr("раздел «%1»").arg(sec);
        const QString q = clip(args.value("query").toString(), 36);
        if (!q.isEmpty()) parts << tr("поиск «%1»").arg(q);
        return parts.join(QStringLiteral(", "));
    }

    if (toolName == "get_project_details" || toolName == "list_project_consist" ||
        toolName == "list_technical_specs" || toolName == "list_approvals" ||
        toolName == "get_project_knowledge" || toolName == "update_project_knowledge") {
        return formatProjectLabel(projectId, resObj);
    }

    if (toolName == "audit_project_title_blocks") {
        QString s = formatProjectLabel(projectId, resObj);
        const QString sec = args.value("section").toString().trimmed();
        if (!sec.isEmpty()) s += tr(", раздел «%1»").arg(sec);
        return s;
    }

    if (toolName == "list_tasks") {
        QStringList parts;
        if (projectId > 0) parts << formatProjectLabel(projectId);
        parts << (args.value("only_open").toBool(true) ? tr("открытые") : tr("все"));
        return parts.join(QStringLiteral(", "));
    }

    if (toolName == "list_correspondence") {
        QString s = formatProjectLabel(projectId);
        const QString dir = args.value("direction").toString("both");
        if (dir == "in") s += tr(" (входящие)");
        else if (dir == "out") s += tr(" (исходящие)");
        return s;
    }

    if (toolName == "list_project_emails") {
        QString s = formatProjectLabel(projectId);
        const QString q = clip(args.value("query").toString(), 36);
        if (!q.isEmpty()) s += QStringLiteral(", «%1»").arg(q);
        return s;
    }

    if (toolName == "list_contracts") {
        return projectId > 0 ? formatProjectLabel(projectId) : tr("все договоры");
    }

    if (toolName == "list_users" || toolName == "list_customers") {
        const QString q = clip(args.value("query").toString(), 44);
        return q.isEmpty() ? tr("весь справочник") : QStringLiteral("«%1»").arg(q);
    }

    if (toolName == "list_document_tree_types") {
        QStringList parts;
        if (projectId != 0) parts << formatProjectLabel(projectId);
        const QString q = clip(args.value("query").toString(), 36);
        if (!q.isEmpty()) parts << QStringLiteral("«%1»").arg(q);
        return parts.join(QStringLiteral(", "));
    }

    if (toolName == "extract_dwg_spec_data") {
        if (plotId > 0) return formatPlotLabel(plotId);
        if (projectId > 0) {
            QString s = formatProjectLabel(projectId);
            const QString sec = args.value("section").toString().trimmed();
            if (!sec.isEmpty()) s += tr(", раздел «%1»").arg(sec);
            return s;
        }
        return QFileInfo(args.value("dwg_path").toString()).fileName();
    }

    if (toolName == "build_project_package_from_twin") {
        const QString dir = QFileInfo(args.value("output_dir").toString()).fileName();
        return dir.isEmpty() ? QStringLiteral("пакет DWG/IFC/PDF") : dir;
    }

    if (toolName == "create_dwg_drawing" || toolName == "build_dwg_drawing" ||
        toolName == "build_dwg_from_twin" ||
        toolName == "project_2d_elevations_and_sections" ||
        toolName == "build_gost_docx" || toolName == "build_gost_xlsx" ||
        toolName == "build_excel_pro" || toolName == "generate_iul_docx" ||
        toolName == "assemble_expertise_booklet" || toolName == "build_expertise_response_docx") {
        QStringList parts;
        const QString nm = clip(!args.value("title").toString().trimmed().isEmpty()
                                    ? args.value("title").toString()
                                    : args.value("name").toString(), 48);
        if (!nm.isEmpty()) parts << QStringLiteral("«%1»").arg(nm);
        if (projectId > 0) parts << (QStringLiteral("→ ") + formatProjectLabel(projectId));
        return parts.join(QStringLiteral(" "));
    }

    if (toolName == "generate_word_from_template" || toolName == "generate_excel_from_template") {
        const int tplId = args.value("template_plot_id").toInt(0);
        const int upPid = args.value("upload_project_id").toInt(0);
        QString s = tplId > 0
            ? tr("шаблон %1").arg(formatPlotLabel(tplId))
            : tr("шаблон «%1»").arg(QFileInfo(args.value("template_path").toString()).fileName());
        if (upPid > 0) s += QStringLiteral(" → ") + formatProjectLabel(upPid);
        return s;
    }

    if (toolName == "batch_update_plots_metadata") {
        return tr("%1 документов").arg(args.value("updates").toArray().size());
    }

    if (toolName == "send_user_message") {
        QStringList recips;
        for (const QJsonValue &rv : args.value("recipients").toArray()) {
            const QString s = rv.toString().trimmed();
            if (!s.isEmpty()) recips << s;
        }
        const QString single = args.value("user_login").toString().trimmed();
        if (!single.isEmpty() && !recips.contains(single, Qt::CaseInsensitive)) recips << single;
        return recips.isEmpty() ? QString() : clip(recips.join(QStringLiteral(", ")), 56);
    }

    if (toolName == "get_db_schema_overview") {
        const QString vn = args.value("view_name").toString().trimmed();
        const QString flt = args.value("filter").toString().trimmed();
        if (!vn.isEmpty()) return vn;
        if (!flt.isEmpty()) return QStringLiteral("«%1»").arg(flt);
        return tr("список представлений");
    }

    if (toolName == "run_readonly_sql") {
        const QString sql = args.value("sql").toString().simplified();
        static const QRegularExpression fromRe(R"(\bFROM\s+([A-Za-z0-9_\.]+))", QRegularExpression::CaseInsensitiveOption);
        const auto m = fromRe.match(sql);
        if (m.hasMatch()) {
            return tr("выборка по %1").arg(m.captured(1));
        }
        return clip(sql, 48);
    }

    if (toolName == "open_ui_view") {
        static const QHash<QString, QString> kViewNames = {
            {"projects", "Проекты"}, {"plot_list", "Документы проекта"}, {"consist", "Состав проекта"},
            {"tasks", "Задачи"}, {"planning", "Планирование"}, {"approvals", "Согласования"},
            {"technical_specs", "Технические условия"}, {"mails", "Почта"}, {"bim", "ТИМ / BIM"}
        };
        const QString v = args.value("view").toString().trimmed().toLower();
        QString s = kViewNames.value(v, v);
        if (projectId > 0) s += QStringLiteral(" · ") + formatProjectLabel(projectId);
        return s;
    }

    if (toolName == "get_project_card" || toolName == "update_project_card" ||
        toolName == "list_planning_deadlines") {
        return formatProjectLabel(projectId);
    }

    if (toolName == "create_correspondence" || toolName == "update_correspondence") {
        const QString dir = args.value("direction").toString().trimmed().toLower();
        const QString dirLbl = (dir == "out") ? tr("исх.") : (dir == "in" ? tr("вх.") : QString());
        const QString num = args.value("num").toString().trimmed();
        const int lid = args.value("letter_id").toInt(0);
        QStringList p;
        if (lid > 0) p << QStringLiteral("#%1").arg(lid);
        if (!dirLbl.isEmpty()) p << dirLbl;
        if (!num.isEmpty()) p << QStringLiteral("№%1").arg(num);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "create_task" || toolName == "update_task") {
        const int tid = args.value("task_id").toInt(0);
        const QString ttl = clip(args.value("title").toString(), 44);
        QStringList p;
        if (tid > 0) p << QStringLiteral("#%1").arg(tid);
        if (!ttl.isEmpty()) p << QStringLiteral("«%1»").arg(ttl);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "manage_planning_deadline") {
        const QString act = args.value("action").toString().trimmed();
        const QString nm = clip(args.value("name").toString(), 40);
        QStringList p;
        if (!act.isEmpty()) p << act;
        if (!nm.isEmpty()) p << QStringLiteral("«%1»").arg(nm);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "create_technical_spec" || toolName == "update_technical_spec" ||
        toolName == "add_technical_spec_history" || toolName == "delete_technical_spec") {
        const int tsid = args.value("techspec_id").toInt(0);
        const QString nm = clip(args.value("tu_name").toString().isEmpty()
                                    ? args.value("date_num").toString()
                                    : args.value("tu_name").toString(), 44);
        QStringList p;
        if (tsid > 0) p << tr("ТУ #%1").arg(tsid);
        if (!nm.isEmpty()) p << QStringLiteral("«%1»").arg(nm);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "index_project_archive") {
        return formatProjectLabel(projectId, resObj);
    }

    if (toolName == "search_archive_content") {
        QString q = clip(args.value("query").toString(), 48);
        QString res = q.isEmpty() ? QString() : QStringLiteral("«%1»").arg(q);
        if (projectId > 0) res += QStringLiteral(" · ") + formatProjectLabel(projectId);
        return res;
    }

    if (toolName == "parse_expertise_remarks") {
        QString target = plotId > 0
            ? formatPlotLabel(plotId, resObj)
            : QFileInfo(args.value("file_path").toString()).fileName();
        if (projectId > 0) target += QStringLiteral(" · ") + formatProjectLabel(projectId);
        return target;
    }

    if (toolName == "batch_create_remark_tasks") {
        return tr("%1 заданий → %2")
            .arg(args.value("tasks").toArray().size())
            .arg(formatProjectLabel(projectId));
    }

    if (toolName == "create_project_consist") {
        const QString mode = args.value("mode").toString().trimmed();
        QStringList p;
        if (mode == QLatin1String("copy_from_project") || args.value("source_project_id").toInt(0) > 0) {
            const int spid = args.value("source_project_id").toInt(0);
            p << (spid > 0 ? tr("копия из %1").arg(formatProjectLabel(spid)) : tr("копия из другого проекта"));
        } else {
            const QString tname = clip(args.value("template_name").toString(), 36);
            const int tid = args.value("template_id").toInt(0);
            if (!tname.isEmpty()) p << tr("шаблон «%1»").arg(tname);
            else if (tid > 0) p << tr("шаблон #%1").arg(tid);
            else p << tr("из шаблона");
        }
        if (projectId > 0) p << QStringLiteral("→ ") + formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "create_consist_volume" || toolName == "update_consist_volume" ||
        toolName == "delete_consist_volume" || toolName == "generate_consist_front_pages") {
        const int vid = args.value("volume_id").toInt(0);
        const QString nm = clip(args.value("part_name").toString(), 42);
        QStringList p;
        if (vid > 0) p << tr("том #%1").arg(vid);
        if (!nm.isEmpty()) p << QStringLiteral("«%1»").arg(nm);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "create_approval" || toolName == "update_approval" || toolName == "delete_approval") {
        const int aid = args.value("approval_id").toInt(0);
        const QString subj = clip(args.value("agreement_subject").toString(), 42);
        QStringList p;
        if (aid > 0) p << tr("согл. #%1").arg(aid);
        if (!subj.isEmpty()) p << QStringLiteral("«%1»").arg(subj);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "get_contract_details" || toolName == "create_contract" ||
        toolName == "update_contract" || toolName == "manage_contract_stage") {
        const int cid = args.value("contract_id").toInt(0);
        const QString numb = args.value("numb").toString().trimmed();
        QStringList p;
        if (cid > 0) p << tr("договор #%1").arg(cid);
        if (!numb.isEmpty()) p << tr("№%1").arg(numb);
        if (projectId > 0) p << formatProjectLabel(projectId);
        return p.join(QStringLiteral(" "));
    }

    if (toolName == "web_search" || toolName == "search_web_images") {
        QString q = clip(args.value("query").toString(), 48);
        const QString site = args.value("site").toString().trimmed();
        QString s = q.isEmpty() ? QString() : QStringLiteral("«%1»").arg(q);
        if (!site.isEmpty()) s += QStringLiteral(" (site:%1)").arg(site);
        return s;
    }

    if (toolName == "fetch_web_page") {
        return clip(args.value("url").toString().trimmed(), 60);
    }

    if (toolName == "engineering_calc") {
        const QString mode = args.value("mode").toString().trimmed();
        if (!args.value("expression").toString().trimmed().isEmpty()) {
            return clip(args.value("expression").toString().trimmed(), 48);
        }
        if (!args.value("formula").toString().trimmed().isEmpty()) {
            return args.value("formula").toString().trimmed();
        }
        if (!args.value("from_unit").toString().isEmpty() && !args.value("to_unit").toString().isEmpty()) {
            return tr("%1 → %2").arg(args.value("from_unit").toString(), args.value("to_unit").toString());
        }
        if (!args.value("items").toArray().isEmpty()) {
            return tr("таблица (%1 поз.)").arg(args.value("items").toArray().size());
        }
        return mode;
    }

    if (toolName == "audit_normative_references") {
        if (plotId > 0) return formatPlotLabel(plotId, resObj);
        const QString fp = args.value("file_path").toString().trimmed();
        if (!fp.isEmpty()) return QFileInfo(fp).fileName();
        return tr("текст");
    }

    if (toolName == "compare_document_versions") {
        if (plotId > 0) {
            const int vOld = args.value("version_old").toInt(resObj.value("version_old").toInt(0));
            const int vNew = args.value("version_new").toInt(resObj.value("version_new").toInt(0));
            if (vOld > 0 && vNew > 0) {
                return tr("%1 (v%2 → v%3)").arg(formatPlotLabel(plotId, resObj)).arg(vOld).arg(vNew);
            }
            return formatPlotLabel(plotId, resObj);
        }
        const int pOld = args.value("plot_id_old").toInt(0);
        const int pNew = args.value("plot_id_new").toInt(0);
        if (pOld > 0 && pNew > 0) {
            return tr("#%1 ↔ #%2").arg(pOld).arg(pNew);
        }
        const QString fOld = QFileInfo(args.value("file_path_old").toString()).fileName();
        const QString fNew = QFileInfo(args.value("file_path_new").toString()).fileName();
        if (!fOld.isEmpty() && !fNew.isEmpty()) return tr("%1 ↔ %2").arg(fOld, fNew);
        return QString();
    }

    if (toolName == "inspect_pdf_booklet") {
        if (plotId > 0) return formatPlotLabel(plotId, resObj);
        return QFileInfo(args.value("file_path").toString()).fileName();
    }

    if (toolName == "merge_pdf_files" || toolName == "merge_word_documents" || toolName == "merge_excel_specs") {
        return tr("источников: %1").arg(args.value("sources").toArray().size());
    }

    if (toolName == "list_bim_models") {
        return formatProjectLabel(projectId, resObj);
    }

    if (toolName == "get_bim_details") {
        const int bid = args.value("bim_id").toInt(0);
        return bid > 0 ? tr("BIM #%1").arg(bid) : formatProjectLabel(projectId, resObj);
    }

    if (toolName == "ask_user_options") {
        const QString q = clip(args.value("question").toString(), 56);
        return q.isEmpty() ? QString() : QStringLiteral("«%1»").arg(q);
    }

    return QString();
}

QString AiChatSessionPane::formatToolOutcome(const QString &toolName, const QJsonObject &, const QJsonObject &resObj)
{
    if (resObj.isEmpty()) return QString();

    if (toolName == "read_document_content") {
        const int totalPages = resObj.value("total_pages").toInt(0);
        const int scannedPages = resObj.value("scanned_pages").toInt(0);
        const int visSent = resObj.value("vision_images_sent").toInt(0);
        const int retChars = resObj.value("returned_chars").toInt(0);
        const int totChars = resObj.value("total_chars").toInt(0);
        const bool trunc = resObj.value("truncated").toBool(false);
        QStringList p;
        if (totalPages > 0) {
            const int readPages = resObj.value("pages").toArray().size();
            p << (readPages > 0 && readPages < totalPages
                      ? tr("%1 из %2 стр.").arg(readPages).arg(totalPages)
                      : tr("%1 стр.").arg(totalPages));
            if (scannedPages > 0) p << (visSent > 0 ? tr("скан · Vision %1").arg(visSent) : tr("скан · OCR"));
        } else if (retChars > 0) {
            p << (totChars > retChars
                      ? tr("%1 из %2 симв.").arg(retChars).arg(totChars)
                      : tr("%1 симв.").arg(retChars));
        }
        if (trunc) p << tr("есть продолжение");
        return p.join(QStringLiteral(", "));
    }

    if (toolName == "inspect_document_images") {
        const int cnt = resObj.value("rendered_pages").toInt(0);
        const int tot = resObj.value("total_pages").toInt(0);
        if (cnt > 0) {
            return tot > cnt ? tr("%1 из %2 стр.").arg(cnt).arg(tot) : tr("%1 стр.").arg(cnt);
        }
        return QString();
    }

    if (toolName == "search_documents" || toolName == "list_plots" || toolName == "list_projects") {
        const int matched = resObj.value("total_matched").toInt(-1);
        const int returned = resObj.value("returned").toInt(resObj.value("row_count").toInt(-1));
        if (matched >= 0 && returned >= 0 && matched > returned) {
            return tr("показано %1 из %2").arg(returned).arg(matched);
        }
        if (returned >= 0) return tr("найдено %1").arg(returned);
        return QString();
    }

    if (toolName == "list_project_consist") {
        const int vols = resObj.value("volumes_count").toInt(0);
        const int noFp = resObj.value("volumes_without_front_page").toInt(0);
        return noFp > 0
            ? tr("томов: %1, без титульника: %2").arg(vols).arg(noFp)
            : tr("томов: %1").arg(vols);
    }

    if (toolName == "list_technical_specs") {
        const int cnt = resObj.value("count").toInt(0);
        const int exp = resObj.value("expired_tu_count").toInt(0);
        const int rem = resObj.value("with_remarks_count").toInt(0);
        QStringList p;
        p << tr("записей: %1").arg(cnt);
        if (exp > 0) p << tr("просрочено ТУ: %1").arg(exp);
        if (rem > 0) p << tr("замечаний: %1").arg(rem);
        return p.join(QStringLiteral(", "));
    }

    if (toolName == "list_approvals") {
        return tr("записей: %1").arg(resObj.value("count").toInt(0));
    }

    if (toolName == "list_tasks") {
        const int cnt = resObj.value("count").toInt(0);
        const int ov = resObj.value("overdue_count").toInt(0);
        return ov > 0 ? tr("задач: %1, просрочено: %2").arg(cnt).arg(ov) : tr("задач: %1").arg(cnt);
    }

    if (toolName == "list_correspondence") {
        const int inCnt = resObj.value("incoming_count").toInt(0);
        const int outCnt = resObj.value("outgoing_count").toInt(0);
        return tr("вх: %1, исх: %2").arg(inCnt).arg(outCnt);
    }

    if (toolName == "list_correspondence_dictionaries") {
        return tr("типов писем: %1").arg(resObj.value("letter_types").toArray().size());
    }

    if (toolName == "create_correspondence") {
        return tr("письмо #%1%2")
            .arg(resObj.value("letter_id").toInt(0))
            .arg(resObj.value("num").toString().isEmpty() ? QString() : (QStringLiteral(" №") + resObj.value("num").toString()));
    }

    if (toolName == "update_correspondence") {
        return tr("письмо #%1 обновлено").arg(resObj.value("letter_id").toInt(0));
    }

    if (toolName == "get_project_card") {
        return resObj.value("card_exists").toBool()
            ? tr("полей: %1").arg(resObj.value("fields_count").toInt(0))
            : tr("карточка ещё не создана");
    }

    if (toolName == "update_project_card") {
        return tr("обновлено полей: %1").arg(resObj.value("applied_count").toInt(0));
    }

    if (toolName == "create_task") {
        return tr("задание #%1").arg(resObj.value("task_id").toInt(0));
    }

    if (toolName == "update_task") {
        return tr("задание #%1 (%2)").arg(resObj.value("task_id").toInt(0)).arg(resObj.value("effective_status").toString());
    }

    if (toolName == "list_planning_deadlines") {
        return tr("вех: %1, связей: %2")
            .arg(resObj.value("deadlines_count").toInt(0))
            .arg(resObj.value("relations_count").toInt(0));
    }

    if (toolName == "create_technical_spec") {
        return tr("запись ТУ #%1").arg(resObj.value("techspec_id").toInt(0));
    }

    if (toolName == "update_technical_spec") {
        return tr("ТУ #%1 обновлено").arg(resObj.value("techspec_id").toInt(0));
    }

    if (toolName == "add_technical_spec_history") {
        return tr("%1 · %2").arg(resObj.value("type_name").toString(), resObj.value("status_name").toString());
    }

    if (toolName == "delete_technical_spec") {
        return tr("ТУ #%1 удалено").arg(resObj.value("techspec_id").toInt(0));
    }

    if (toolName == "audit_project_title_blocks") {
        return tr("проверено: %1, ошибок: %2, предупр.: %3")
            .arg(resObj.value("checked_plots").toInt(0))
            .arg(resObj.value("error_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0));
    }

    if (toolName == "list_users" || toolName == "list_customers") {
        return tr("найдено %1").arg(resObj.value("returned").toInt(0));
    }

    if (toolName == "run_readonly_sql" || toolName == "list_project_emails" ||
        toolName == "list_contracts" || toolName == "get_db_schema_overview") {
        if (resObj.contains("row_count")) {
            return tr("строк: %1").arg(resObj.value("row_count").toInt(0));
        }
    }

    if (toolName == "get_project_knowledge") {
        if (!resObj.value("exists").toBool()) return tr("пока не заполнена");
        return tr("v%1, %2 симв.").arg(resObj.value("version_num").toInt(1)).arg(resObj.value("content_md").toString().size());
    }

    if (toolName == "update_project_knowledge") {
        if (resObj.value("saved").toBool()) {
            return tr("сохранена v%1").arg(resObj.value("version_num").toInt(1));
        }
    }

    if (toolName == "send_user_message") {
        if (resObj.value("sent").toBool()) {
            return tr("получателей: %1").arg(resObj.value("recipient_count").toInt(0));
        }
        if (resObj.value("dialog_opened").toBool()) {
            return tr("окно открыто");
        }
    }

    if (toolName == "inspect_dwg") {
        QStringList p;
        const QString ver = resObj.value("dwg_version").toString();
        if (!ver.isEmpty()) p << ver;
        p << tr("объектов: %1").arg(resObj.value("total_entities").toInt(0));
        const int ov = resObj.value("overridden_dimensions_count").toInt(0);
        if (ov > 0) p << tr("перебитых размеров: %1").arg(ov);
        if (resObj.value("has_proxies").toBool()) p << tr("есть прокси");
        return p.join(QStringLiteral(", "));
    }

    if (toolName == "audit_dwg") {
        return tr("ошибок: %1, предупр.: %2%3")
            .arg(resObj.value("error_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0))
            .arg(resObj.value("has_proxies").toBool() ? tr(", есть прокси") : QString());
    }

    if (toolName == "render_dwg_preview") {
        return tr("листов: %1").arg(resObj.value("rendered_pages").toInt(0));
    }

    if (toolName == "render_dwg_region") {
        if (!resObj.value("pdf_path").toString().isEmpty()) {
            return tr("векторный PDF (%1 стр.)").arg(resObj.value("page_count").toInt(1));
        }
        return tr("примитивов в узле: %1").arg(resObj.value("entities_drawn").toInt(0));
    }

    if (toolName == "query_dwg_spatial") {
        const QString m = resObj.value("mode").toString();
        if (m == "extract_topology") {
            return tr("помещений: %1, сетей: %2")
                .arg(resObj.value("rooms_count").toInt(0))
                .arg(resObj.value("networks_count").toInt(0));
        }
        if (m == "detect_clashes") {
            return tr("коллизий: %1").arg(resObj.value("clashes_count").toInt(0));
        }
        return tr("найдено объектов: %1").arg(resObj.value("matched_count").toInt(0));
    }

    if (toolName == "diff_dwg_drawings") {
        return tr("+%1 / -%2 / ~%3 (зон: %4)")
            .arg(resObj.value("added_count").toInt(0))
            .arg(resObj.value("deleted_count").toInt(0))
            .arg(resObj.value("moved_count").toInt(0) + resObj.value("modified_geometry_count").toInt(0) +
                 resObj.value("modified_text_or_attr_count").toInt(0))
            .arg(resObj.value("change_zones_count").toInt(0));
    }

    if (toolName == "convert_cad_bim") {
        const QString m = resObj.value("mode").toString();
        if (m == "inspect_ifc") {
            return tr("IFC: этажей %1, помещений %2, элем. %3")
                .arg(resObj.value("storeys_count").toInt(0))
                .arg(resObj.value("spaces_count").toInt(0))
                .arg(resObj.value("total_building_elements").toInt(0));
        }
        return tr("конвертировано в DWG (%1)").arg(m);
    }

    if (toolName == "coordinate_project_drawings") {
        return tr("разделов: %1, коллизий: %2")
            .arg(resObj.value("disciplines_count").toInt(0))
            .arg(resObj.value("total_clashes").toInt(0));
    }

    if (toolName == "analyze_mep_network") {
        return tr("участков: %1, длина: %2 м (предупр.: %3)")
            .arg(resObj.value("branches_count").toInt(0))
            .arg(QString::number(resObj.value("total_design_length_m").toDouble(0.0), 'f', 1))
            .arg(resObj.value("warnings_count").toInt(0));
    }

    if (toolName == "publish_dwg_album") {
        return tr("PDF-альбом: %1 стр. (%2 прив. А4)")
            .arg(resObj.value("total_pages").toInt(0))
            .arg(QString::number(resObj.value("total_a4_equivalent").toDouble(0.0), 'f', 1));
    }

    if (toolName == "extract_dwg_boq") {
        return tr("позиций ГОСТ 21.110: %1, помещ.: %2")
            .arg(resObj.value("total_spec_positions").toInt(0))
            .arg(resObj.value("rooms_count").toInt(0));
    }

    if (toolName == "build_project_package_from_twin") {
        return tr("листов: %1, синхр.: %2")
            .arg(resObj.value("sheets_count").toInt(0))
            .arg(resObj.value("sync_status").toString());
    }

    if (toolName == "build_dwg_drawing" || toolName == "build_dwg_from_twin" ||
        toolName == "project_2d_elevations_and_sections") {
        return tr("объектов: %1, листов ГОСТ: %2")
            .arg(resObj.value("model_entities_count").toInt(0))
            .arg(resObj.value("sheets_created").toArray().size());
    }

    if (toolName == "modify_dwg_geometry") {
        return tr("+%1 / изм. %2 / удалено %3")
            .arg(resObj.value("added_count").toInt(0) + resObj.value("copied_count").toInt(0))
            .arg(resObj.value("transformed_count").toInt(0) + resObj.value("properties_changed_count").toInt(0))
            .arg(resObj.value("deleted_count").toInt(0));
    }

    if (toolName == "edit_dwg_attributes") {
        return tr("изменено атрибутов: %1").arg(resObj.value("changes_count").toInt(0));
    }

    if (toolName == "replace_dwg_text") {
        return tr("замен: %1 (объектов: %2)")
            .arg(resObj.value("replacements_applied").toInt(0))
            .arg(resObj.value("modified_entities").toInt(0));
    }

    if (toolName == "fix_dwg_layers") {
        return tr("перенесено: %1, ByLayer: %2, очищено слоёв: %3")
            .arg(resObj.value("entities_moved").toInt(0))
            .arg(resObj.value("entities_set_bylayer").toInt(0))
            .arg(resObj.value("layers_purged").toInt(0));
    }

    if (toolName == "audit_purge_dwg") {
        const qint64 oldSz = resObj.value("original_size_bytes").toVariant().toLongLong();
        const qint64 newSz = resObj.value("cleaned_size_bytes").toVariant().toLongLong();
        if (oldSz > 0 && newSz > 0) {
            return tr("%1 → %2 КБ").arg(oldSz / 1024).arg(newSz / 1024);
        }
        return QString();
    }

    if (toolName == "index_project_archive") {
        return tr("проиндексировано: %1 (всего в индексе: %2)")
            .arg(resObj.value("indexed_plots_now").toInt(0) + resObj.value("correspondence_indexed").toInt(0))
            .arg(resObj.value("total_indexed_in_project").toInt(0));
    }

    if (toolName == "search_archive_content") {
        return tr("совпадений: %1%2")
            .arg(resObj.value("hits_count").toInt(0))
            .arg(resObj.value("used_fts5").toBool() ? tr(" (FTS5)") : QString());
    }

    if (toolName == "parse_expertise_remarks") {
        return tr("выделено замечаний: %1").arg(resObj.value("remarks_count").toInt(0));
    }

    if (toolName == "batch_create_remark_tasks") {
        return tr("создано заданий: %1").arg(resObj.value("created_count").toInt(0));
    }

    if (toolName == "build_expertise_response_docx") {
        return tr("ответов в таблице: %1").arg(resObj.value("remarks_written").toInt(0));
    }

    if (toolName == "generate_consist_front_pages") {
        return tr("титульных листов: %1").arg(resObj.value("generated_count").toInt(0));
    }

    if (toolName == "get_contract_details") {
        return tr("этапов: %1, актов: %2, счетов: %3")
            .arg(resObj.value("stages_count").toInt(0))
            .arg(resObj.value("acts_count").toInt(0))
            .arg(resObj.value("invoices_count").toInt(0));
    }

    if (toolName == "web_search" || toolName == "search_web_images") {
        const int cnt = resObj.contains("results_count")
            ? resObj.value("results_count").toInt(0)
            : resObj.value("count").toInt(resObj.value("results").toArray().size());
        const int dl = resObj.value("downloaded_count").toInt(0);
        const QString prov = resObj.value("provider").toString();
        if (dl > 0) {
            return tr("найдено: %1, скачано: %2 (%3)").arg(cnt).arg(dl).arg(prov);
        }
        return tr("найдено: %1 (%2)").arg(cnt).arg(prov);
    }

    if (toolName == "fetch_web_page") {
        if (resObj.value("is_image").toBool()) {
            return tr("изображение %1×%2").arg(resObj.value("width").toInt(0)).arg(resObj.value("height").toInt(0));
        }
        return tr("%1 симв.").arg(resObj.value("returned_chars").toInt(0));
    }

    if (toolName == "engineering_calc") {
        if (resObj.contains("formatted")) return resObj.value("formatted").toString();
        if (resObj.contains("grand_total_with_vat")) {
            return tr("итого: %1 (расхождений: %2)")
                .arg(resObj.value("grand_total_with_vat").toDouble())
                .arg(resObj.value("row_discrepancies_count").toInt(0));
        }
        if (resObj.contains("value")) return QString::number(resObj.value("value").toDouble(), 'g', 10);
        if (resObj.contains("I_a")) return tr("I = %1 А").arg(resObj.value("I_a").toDouble());
        return tr("рассчитано");
    }

    if (toolName == "audit_normative_references") {
        return tr("норм: %1, устаревших: %2, предупр.: %3")
            .arg(resObj.value("total_found").toInt(0))
            .arg(resObj.value("outdated_count").toInt(0))
            .arg(resObj.value("legacy_warning_count").toInt(0));
    }

    if (toolName == "compare_document_versions") {
        if (resObj.value("identical").toBool()) return tr("идентичны");
        if (resObj.contains("total_changes")) return tr("изменений: %1").arg(resObj.value("total_changes").toInt(0));
        if (resObj.contains("total_cell_changes")) return tr("изменено ячеек: %1").arg(resObj.value("total_cell_changes").toInt(0));
        return tr("+%1 / −%2 стр.")
            .arg(resObj.value("added_lines").toInt(0))
            .arg(resObj.value("removed_lines").toInt(0));
    }

    if (toolName == "inspect_pdf_booklet") {
        return tr("стр.: %1, сканов: %2, пустых: %3, предупр.: %4")
            .arg(resObj.value("total_pages").toInt(0))
            .arg(resObj.value("scanned_pages_count").toInt(0))
            .arg(resObj.value("blank_pages_count").toInt(0))
            .arg(resObj.value("warnings_count").toInt(0));
    }

    if (toolName == "merge_pdf_files") {
        return tr("сшито стр.: %1 из %2 файлов")
            .arg(resObj.value("total_pages").toInt(0))
            .arg(resObj.value("sources_merged").toInt(0));
    }

    if (toolName == "merge_word_documents") {
        return tr("объединено документов: %1").arg(resObj.value("documents_merged").toInt(0));
    }

    if (toolName == "convert_to_pdf") {
        return tr("PDF готов, стр.: %1").arg(resObj.value("page_count").toInt(0));
    }
    if (toolName == "audit_excel_formulas") {
        return tr("формул: %1, ошибок: %2, преж.: %3")
            .arg(resObj.value("formulas_checked").toInt(0))
            .arg(resObj.value("error_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0));
    }
    if (toolName == "build_excel_pro" || toolName == "merge_excel_specs") {
        return tr("листов: %1, формул: %2")
            .arg(resObj.value("sheet_count").toInt(1))
            .arg(resObj.value("formulas_written").toInt(0));
    }
    if (toolName == "generate_iul_docx") {
        return tr("файлов в ИУЛ: %1").arg(resObj.value("files_certified").toInt(0));
    }
    if (toolName == "assemble_expertise_booklet") {
        return resObj.value("traffic_label").toString();
    }
    if (toolName == "audit_project_consistency") {
        return tr("критичных: %1, замечаний: %2")
            .arg(resObj.value("critical_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0));
    }
    if (toolName == "list_staff_availability") {
        return tr("сотрудников: %1, в отпуске: %2")
            .arg(resObj.value("staff_count").toInt(0))
            .arg(resObj.value("on_vacation_today_count").toInt(0));
    }

    if (toolName == "inspect_word_structure") {
        return tr("элементов: %1, разделов: %2, таблиц: %3")
            .arg(resObj.value("total_body_elements").toInt(0))
            .arg(resObj.value("outline").toArray().size())
            .arg(resObj.value("tables").toArray().size());
    }

    if (toolName == "list_bim_models") {
        const int cnt = resObj.value("count").toInt(0);
        const int rem = resObj.value("with_remarks_count").toInt(0);
        return rem > 0 ? tr("моделей: %1, с замечаниями: %2").arg(cnt).arg(rem) : tr("моделей: %1").arg(cnt);
    }

    if (toolName == "get_bim_details") {
        if (resObj.contains("help_entries_count")) return tr("справок: %1").arg(resObj.value("help_entries_count").toInt(0));
        return tr("инструкций: %1").arg(resObj.value("help_texts_count").toInt(0));
    }

    if (toolName == "audit_ifc_model") {
        return tr("оценка %1/100 · ошибок: %2, предупреждений: %3")
            .arg(resObj.value("readiness_score").toInt(0))
            .arg(resObj.value("error_count").toInt(0))
            .arg(resObj.value("warning_count").toInt(0));
    }

    if (toolName == "extract_ifc_boq") {
        return tr("элементов: %1, помещений: %2 (%3 м²)")
            .arg(resObj.value("total_elements").toInt(0))
            .arg(resObj.value("rooms_count").toInt(0))
            .arg(resObj.value("total_room_area_m2").toDouble(0.0), 0, 'f', 1);
    }

    if (toolName == "diff_ifc_models") {
        return tr("+%1 / −%2 / ~%3 элементов")
            .arg(resObj.value("added_count").toInt(0))
            .arg(resObj.value("deleted_count").toInt(0))
            .arg(resObj.value("modified_count").toInt(0));
    }

    if (toolName == "build_ifc_from_twin") {
        return tr("IFC4: элементов %1, этажей %2, помещений %3")
            .arg(resObj.value("total_element_count").toInt(0))
            .arg(resObj.value("storey_count").toInt(0))
            .arg(resObj.value("space_count").toInt(0));
    }

    if (toolName == "save_project_twin") {
        if (resObj.contains("minimal_example")) {
            return tr("Схема Building IR v1");
        }
        return tr("Двойник сохранён: этажей %1, стен %2, помещений %3")
            .arg(resObj.value("levels_count").toInt(0))
            .arg(resObj.value("walls_count").toInt(0))
            .arg(resObj.value("rooms_count").toInt(0));
    }

    if (toolName == "slice_ifc_to_dwg") {
        return tr("2D-нарезка: планов %1, разрезов %2, фасадов %3")
            .arg(resObj.value("sliced_plans_count").toInt(0))
            .arg(resObj.value("sliced_sections_count").toInt(0))
            .arg(resObj.value("sliced_facades_count").toInt(0));
    }

    if (toolName == "render_ifc_views") {
        return tr("3D-рендеров: %1 (элементов: %2)")
            .arg(resObj.value("rendered_count").toInt(0))
            .arg(resObj.value("element_count").toInt(0));
    }

    if (toolName == "build_cad_3d") {
        const QString mode = resObj.value("mode").toString();
        if (mode == QLatin1String("capabilities") || resObj.contains("native_parametric_engine")) {
            const bool extAvail = resObj.value("external_brep_adapter").toObject().value("available").toBool(false);
            return extAvail ? tr("3D CAD: встроенное ядро + внешний B-Rep") : tr("3D CAD: встроенное параметрическое ядро");
        }
        return tr("3D-модель: деталей %1, треугольников %2, файлов %3")
            .arg(resObj.value("parts_count").toInt(0))
            .arg(resObj.value("total_triangles").toInt(0))
            .arg(resObj.value("generated_files").toArray().size());
    }

    if (toolName == "audit_bim_registry") {
        return tr("моделей: %1, без справки: %2, с замечаниями: %3")
            .arg(resObj.value("bim_models_count").toInt(0))
            .arg(resObj.value("models_without_mge_help_count").toInt(0))
            .arg(resObj.value("models_with_remarks_or_negative_count").toInt(0));
    }

    if (toolName == "ask_user_options") {
        return tr("вариантов: %1").arg(resObj.value("options").toArray().size());
    }

    if (toolName == "list_document_tree_types") {
        const int cnt = resObj.value("count").toInt(0);
        const QString tn = resObj.value("tree_name").toString().trimmed();
        return tn.isEmpty()
            ? tr("веток: %1").arg(cnt)
            : tr("веток: %1 (дерево «%2»)").arg(cnt).arg(tn);
    }

    if (toolName == "create_document_version" ||
        (toolName == "load_document_file" && resObj.value("mode").toString() == QLatin1String("new_document_version"))) {
        return tr("новая версия %1 → %2 (#%3)")
            .arg(resObj.value("old_version_int").toString(),
                 resObj.value("new_version_int").toString())
            .arg(resObj.value("new_plot_id").toInt(0));
    }

    return QString();
}

QString AiChatSessionPane::describeAction(const QString &toolName, const QJsonObject &args)
{
    auto formatVersionPreview = [](int plotId, const QJsonObject &a) -> QString {
        AiHostDocumentInfo docInfo;
        if (plotId <= 0 || !AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) return QString();
        const AiNextVersionInfo nv = AiCadOfficeEngine::computeNextDocumentVersion(
            docInfo.versionInt, docInfo.versionExt, docInfo.isSent, docInfo.isXrefGroup, docInfo.projectVerLen);
        const QString vIntNew = a.value("version_int").toString().trimmed().isEmpty()
            ? nv.versionInt : a.value("version_int").toString().trimmed();
        const QString oldV = docInfo.versionInt.isEmpty() ? QStringLiteral("?") : docInfo.versionInt;
        const QString branch = !docInfo.treePath.isEmpty() ? QStringLiteral(", ветка «%1»").arg(docInfo.treePath) : QString();
        return QStringLiteral("версия %1 → %2%3").arg(oldV, vIntNew, branch);
    };

    if (toolName == "create_document_version") {
        const int plotId = args.value("plot_id").toInt(0);
        const QString fp = args.value("file_path").toString().trimmed();
        const QString verInfo = formatVersionPreview(plotId, args);
        if (!fp.isEmpty()) {
            return tr("Создать новую версию %1 (%2) с файлом «%3»")
                .arg(formatPlotLabel(plotId),
                     verInfo.isEmpty() ? tr("новая версия") : verInfo,
                     QFileInfo(fp).fileName());
        }
        return tr("Создать новую версию %1 (%2, копия текущего файла)")
            .arg(formatPlotLabel(plotId), verInfo.isEmpty() ? tr("новая версия") : verInfo);
    }

    if (toolName == "save_local_file") {
        const QString srcFile = QFileInfo(args.value("file_path").toString()).fileName();
        const QString targetPath = QDir::toNativeSeparators(args.value("target_path").toString());
        return tr("Сохранить файл «%1» в прикреплённую папку: %2").arg(srcFile, targetPath);
    }

    if (toolName == "load_document_file") {
        const QString file = QFileInfo(args.value("file_path").toString()).fileName();
        const int plotId = args.value("plot_id").toInt(0);
        const int projId = args.value("project_id").toInt(0);
        if (plotId > 0) {
            const bool createNewVer = args.value("create_new_version").toBool(true);
            if (createNewVer) {
                const QString verInfo = formatVersionPreview(plotId, args);
                return tr("Создать новую версию %1 (%2) с файлом «%3»")
                    .arg(formatPlotLabel(plotId),
                         verInfo.isEmpty() ? tr("новая версия") : verInfo,
                         file);
            }
            return tr("Обновить файл текущей версии %1 (история v_dwg) файлом «%2»")
                .arg(formatPlotLabel(plotId), file);
        }
        const int typeId = args.value("type_id").toInt(args.value("id_type").toInt(0));
        const QString leafHint = !args.value("tree_leaf_name").toString().trimmed().isEmpty()
            ? args.value("tree_leaf_name").toString().trimmed()
            : args.value("tree_path").toString().trimmed();
        QString branchLabel;
        if (typeId > 0) {
            const QString p = AiCadOfficeEngine::resolveTreeLeafPath(typeId);
            branchLabel = p.isEmpty()
                ? tr("ветка #%1").arg(typeId)
                : tr("ветка «%1» (#%2)").arg(p).arg(typeId);
        } else if (!leafHint.isEmpty()) {
            branchLabel = tr("ветка «%1»").arg(leafHint);
        } else {
            branchLabel = tr("ветка: авто");
        }
        return tr("Загрузить новый документ «%1» в %2 · %3 (шифр: %4, лист: %5)")
            .arg(file,
                 formatProjectLabel(projId),
                 branchLabel,
                 args.value("code").toString("-"),
                 args.value("sheet").toString("-"));
    }
    if (toolName == "update_plot_metadata") {
        const int plotId = args.value("plot_id").toInt();
        const int typeId = args.value("type_id").toInt(args.value("id_type").toInt(0));
        const QString leafHint = !args.value("tree_leaf_name").toString().trimmed().isEmpty()
            ? args.value("tree_leaf_name").toString().trimmed()
            : args.value("tree_path").toString().trimmed();
        if (typeId > 0 || !leafHint.isEmpty()) {
            const QString tp = typeId > 0 ? AiCadOfficeEngine::resolveTreeLeafPath(typeId) : leafHint;
            const QString branchLbl = typeId > 0
                ? (tp.isEmpty() ? tr("#%1").arg(typeId) : tr("«%1» (#%2)").arg(tp).arg(typeId))
                : tr("«%1»").arg(leafHint);
            const bool alsoFields = args.contains("code") || args.contains("sheet") || args.contains("stage") ||
                                    args.contains("section") || args.contains("name_top") || args.contains("name") ||
                                    args.contains("notes");
            return alsoFields
                ? tr("Обновить карточку и перенести %1 в ветку %2").arg(formatPlotLabel(plotId), branchLbl)
                : tr("Перенести %1 в ветку %2").arg(formatPlotLabel(plotId), branchLbl);
        }
        return tr("Обновить карточку %1").arg(formatPlotLabel(plotId));
    }
    if (toolName == "batch_update_plots_metadata") {
        return tr("Пакетно обновить метаданные (%1 документов)").arg(args.value("updates").toArray().size());
    }
    if (toolName == "add_plot_comment") {
        return tr("Добавить комментарий к %1: «%2»")
            .arg(formatPlotLabel(args.value("plot_id").toInt()),
                 args.value("comment").toString().left(60));
    }
    if (toolName == "send_user_message") {
        QStringList recips;
        for (const QJsonValue &rv : args.value("recipients").toArray()) {
            const QString s = rv.toString().trimmed();
            if (!s.isEmpty()) recips.append(s);
        }
        const QString single = args.value("user_login").toString().trimmed();
        if (!single.isEmpty() && !recips.contains(single, Qt::CaseInsensitive)) recips.append(single);
        return tr("Отправить внутреннее сообщение (%1): «%2»")
            .arg(recips.isEmpty() ? tr("сотрудникам") : recips.join(", "),
                 args.value("text").toString().left(60));
    }
    if (toolName == "update_project_knowledge") {
        const QString mode = args.value("mode").toString("append");
        return tr("%1 базу знаний %2")
            .arg(mode == "replace" ? tr("Обновить") : tr("Дополнить"),
                 formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "create_correspondence") {
        const bool isOut = args.value("direction").toString().trimmed().toLower() == "out";
        const QString num = args.value("num").toString().trimmed();
        const QString org = args.value("cust_shortname").toString().trimmed().isEmpty()
            ? args.value("customer_name").toString().trimmed()
            : args.value("cust_shortname").toString().trimmed();
        const QString file = args.value("file_path").toString().trimmed();
        return tr("Зарегистрировать %1 письмо%2 в %3%4%5")
            .arg(isOut ? tr("исходящее") : tr("входящее"),
                 num.isEmpty() ? QString() : tr(" №%1").arg(num),
                 formatProjectLabel(args.value("project_id").toInt()),
                 org.isEmpty() ? QString() : tr(" (%1)").arg(org.left(40)),
                 file.isEmpty() ? QString() : tr(" + скан «%1»").arg(QFileInfo(file).fileName()));
    }
    if (toolName == "update_correspondence") {
        return tr("Обновить письмо #%1").arg(args.value("letter_id").toInt());
    }
    if (toolName == "update_project_card") {
        return tr("Обновить карточку %1 (полей: %2)")
            .arg(formatProjectLabel(args.value("project_id").toInt()))
            .arg(args.value("fields").toArray().size());
    }
    if (toolName == "create_task") {
        const QString exec = args.value("executor").toString().trimmed();
        return tr("Создать %1 «%2» в %3%4")
            .arg(args.value("is_for_planning").toBool() ? tr("задачу планирования") : tr("задание"),
                 args.value("title").toString().left(55),
                 formatProjectLabel(args.value("project_id").toInt()),
                 exec.isEmpty() ? QString() : tr(" (исп.: %1)").arg(exec));
    }
    if (toolName == "update_task") {
        const bool hasComment = !args.value("add_comment").toString().trimmed().isEmpty();
        return tr("Обновить задание #%1%2")
            .arg(args.value("task_id").toInt())
            .arg(hasComment ? tr(" (+ комментарий)") : QString());
    }
    if (toolName == "manage_planning_deadline") {
        const QString act = args.value("action").toString().trimmed();
        return tr("Веха планирования (%1): «%2» %3")
            .arg(act, args.value("name").toString().left(45), args.value("deadline").toString());
    }
    if (toolName == "create_technical_spec") {
        const QString body = args.value("tu_body_name").toString().trimmed().isEmpty()
            ? args.value("approving_body_name").toString().trimmed()
            : args.value("tu_body_name").toString().trimmed();
        return tr("Создать запись ТУ и согласований в %1%2%3")
            .arg(formatProjectLabel(args.value("project_id").toInt()),
                 body.isEmpty() ? QString() : tr(" (%1)").arg(body.left(40)),
                 args.value("tu_name").toString().trimmed().isEmpty() ? QString() : tr(": %1").arg(args.value("tu_name").toString().left(45)));
    }
    if (toolName == "update_technical_spec") {
        return tr("Обновить запись ТУ и согласований #%1").arg(args.value("techspec_id").toInt());
    }
    if (toolName == "add_technical_spec_history") {
        const bool isResp = args.value("type").toInt(0) == 1;
        return tr("Добавить %1 в историю ТУ #%2 (%3)")
            .arg(isResp ? tr("ответ") : tr("запрос"))
            .arg(args.value("techspec_id").toInt())
            .arg(args.value("date_num").toString().left(40));
    }
    if (toolName == "delete_technical_spec") {
        return tr("Удалить запись ТУ и согласований #%1").arg(args.value("techspec_id").toInt());
    }
    if (toolName == "create_project_consist") {
        const bool isCopy = args.value("mode").toString().trimmed().toLower() == QLatin1String("copy_from_project")
                            || (args.value("template_id").toInt(0) <= 0 && args.value("source_project_id").toInt(0) > 0);
        if (isCopy) {
            return tr("Скопировать Состав проекта из %1 в %2")
                .arg(formatProjectLabel(args.value("source_project_id").toInt()),
                     formatProjectLabel(args.value("project_id").toInt()));
        }
        const QString tname = args.value("template_name").toString().trimmed();
        const int tid = args.value("template_id").toInt(0);
        const QString src = !tname.isEmpty() ? QStringLiteral("«%1»").arg(tname.left(45))
                                             : (tid > 0 ? tr("#%1").arg(tid) : tr("корпоративного шаблона"));
        return tr("Сгенерировать Состав проекта %1 из шаблона %2")
            .arg(formatProjectLabel(args.value("project_id").toInt()), src);
    }
    if (toolName == "create_consist_volume") {
        return tr("Добавить том «%1» в Состав %2")
            .arg(args.value("part_name").toString().left(50), formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "update_consist_volume") {
        return tr("Обновить том #%1 в Составе проекта").arg(args.value("volume_id").toInt());
    }
    if (toolName == "delete_consist_volume") {
        return tr("Удалить том #%1 из Состава проекта").arg(args.value("volume_id").toInt());
    }
    if (toolName == "generate_consist_front_pages") {
        const int cnt = args.value("volume_ids").toArray().size();
        return cnt > 0
            ? tr("Сгенерировать титульные листы (%1 томов) для %2").arg(cnt).arg(formatProjectLabel(args.value("project_id").toInt()))
            : tr("Сгенерировать титульные листы по Составу %1").arg(formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "create_approval") {
        return tr("Создать запись в Реестре согласований %1 (%2)")
            .arg(formatProjectLabel(args.value("project_id").toInt()), args.value("agreement_subject").toString().left(45));
    }
    if (toolName == "update_approval") {
        return tr("Обновить запись Реестра согласований #%1").arg(args.value("approval_id").toInt());
    }
    if (toolName == "delete_approval") {
        return tr("Удалить запись Реестра согласований #%1").arg(args.value("approval_id").toInt());
    }
    if (toolName == "create_contract") {
        return tr("Создать договор №%1 в %2").arg(args.value("numb").toString(), formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "update_contract") {
        return tr("Обновить договор #%1").arg(args.value("contract_id").toInt());
    }
    if (toolName == "manage_contract_stage") {
        return tr("Договор #%1: %2 (%3)")
            .arg(args.value("contract_id").toInt())
            .arg(args.value("entity").toString(), args.value("action").toString());
    }
    if (toolName == "batch_create_remark_tasks") {
        return tr("Создать пакет заданий по замечаниям (%1 шт.) в %2")
            .arg(args.value("tasks").toArray().size())
            .arg(formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "create_bim_model") {
        return tr("Зарегистрировать ЦИМ «%1» в реестре ТИМ %2")
            .arg(args.value("file_name").toString(args.value("code").toString("-")).left(50),
                 formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "update_bim_model") {
        return tr("Обновить карточку модели ТИМ #%1").arg(args.value("bim_id").toInt());
    }
    if (toolName == "update_bim_help") {
        const int bid = args.value("bim_id").toInt(0);
        return bid > 0
            ? tr("Обновить Справку ТИМ для модели #%1").arg(bid)
            : tr("Обновить Справку ТИМ %1").arg(formatProjectLabel(args.value("project_id").toInt()));
    }
    if (toolName == "open_plot_in_editor") {
        return tr("Открыть %1 на редактирование (блокировка %2)")
            .arg(formatPlotLabel(args.value("plot_id").toInt()),
                 AiHostRegistry::identity().storageLabelLoc);
    }
    if (toolName == "propagate_project_changes") {
        const QJsonArray arts = args.value(QStringLiteral("_staged_artifacts")).toArray();
        if (!arts.isEmpty()) {
            return tr("Каскадное обновление проекта (%1 артефакт., слои не-IR_* сохраняются)")
                .arg(arts.size());
        }
        return tr("Каскадное обновление проекта (%1)").arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("manage_dwg_layer_state")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString stateName = args.value(QStringLiteral("state_name")).toString().trimmed();
        if (act == QLatin1String("inspect")) {
            return tr("Прочитать состояние слоёв AutoCAD .las: «%1»")
                .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
        }
        if (act == QLatin1String("apply")) {
            return tr("Применить .las «%1» к копии чертежа «%2» → «%3»")
                .arg(QFileInfo(args.value(QStringLiteral("las_path")).toString()).fileName(),
                     QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName(),
                     QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
        }
        return tr("Экспортировать состояние слоёв AutoCAD%1 → «%2»")
            .arg(stateName.isEmpty() ? QString() : tr(" «%1»").arg(stateName),
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("write_workspace_file")) {
        QString target = args.value(QStringLiteral("file_path")).toString().trimmed();
        if (target.isEmpty()) target = args.value(QStringLiteral("output_path")).toString().trimmed();
        const bool binary = args.contains(QStringLiteral("content_base64"));
        return binary
            ? tr("Записать бинарный файл в рабочую папку: %1").arg(QDir::toNativeSeparators(target))
            : tr("Записать файл в рабочую папку: %1").arg(QDir::toNativeSeparators(target));
    }
    if (toolName == QLatin1String("run_autocad_script")) {
        QStringList targets;
        QString in = QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName();
        if (in.isEmpty() && args.value(QStringLiteral("plot_id")).toInt(0) > 0) {
            in = tr("документ #%1").arg(args.value(QStringLiteral("plot_id")).toInt(0));
        }
        const QString out = QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName();
        if (!in.isEmpty()) targets << in;
        if (!out.isEmpty()) targets << out;
        for (const QJsonValue &v : args.value(QStringLiteral("collect_files")).toArray()) targets << v.toString();
        return tr("Запустить скрипт AutoCAD Core Console (%1)").arg(
            targets.isEmpty() ? tr("изолированная копия") : targets.join(QStringLiteral(", ")));
    }
    if (toolName == QLatin1String("manage_dwg_plot_style")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (act == QLatin1String("inspect")) {
            return tr("Прочитать таблицу стилей печати AutoCAD «%1» (ACI-цвета, толщины, screening, grayscale)")
                .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
        }
        const QString preset = args.value(QStringLiteral("preset")).toString(QStringLiteral("color_gost"));
        return tr("Сгенерировать таблицу стилей печати AutoCAD «%1» (пресет %2) → «%3»")
            .arg(args.value(QStringLiteral("format")).toString(QStringLiteral("ctb")).toUpper(), preset,
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("package_dwg_etransmit")) {
        int n = args.value(QStringLiteral("files")).toArray().size();
        if (n == 0 && !args.value(QStringLiteral("file_path")).toString().trimmed().isEmpty()) n = 1;
        return tr("Собрать ETRANSMIT-пакет (%1 DWG + XRef/растры/вложения) → «%2»%3")
            .arg(n).arg(QFileInfo(args.value(QStringLiteral("output_zip_path")).toString()).fileName(),
                        args.value(QStringLiteral("bind_xrefs")).toBool(false) ? tr(" · bind XRef") : tr(" · относительные XRef"));
    }
    if (toolName == QLatin1String("manage_dwg_tables")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        const QString table = args.value(QStringLiteral("table")).toString().trimmed();
        const QString name = args.value(QStringLiteral("name")).toString().trimmed();
        if (act == QLatin1String("purge")) {
            return tr("Многопроходный PURGE чертежа «%1» (неиспользуемые блоки/слои/типы линий/стили)")
                .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
        }
        if (act == QLatin1String("list")) {
            return tr("Прочитать таблицы чертежа «%1»").arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
        }
        if (act == QLatin1String("delete_style")) {
            return tr("Удалить запись таблицы «%1» «%2» из копии чертежа → «%3»")
                .arg(table, name, QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
        }
        return tr("Создать/обновить запись таблицы «%1»%2 в копии чертежа → «%3»")
            .arg(table, name.isEmpty() ? QString() : tr(" «%1»").arg(name),
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
    }
    if (toolName == QLatin1String("extract_dwg_data")) {
        const QString csv = QFileInfo(args.value(QStringLiteral("output_csv_path")).toString()).fileName();
        return tr("Извлечь табличные данные из «%1»%2%3")
            .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName(),
                 args.value(QStringLiteral("fields")).toArray().isEmpty() ? QString() : tr(" · %1 колонок").arg(args.value(QStringLiteral("fields")).toArray().size()),
                 csv.isEmpty() ? QString() : tr(" → «%1»").arg(csv));
    }
    if (toolName == QLatin1String("wblock_export_dwg")) {
        return tr("WBLOCK: экспортировать выбранные объекты «%1» в новый чистый DWG «%2» (базовая точка %3)")
            .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName(),
                 QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName(),
                 args.value(QStringLiteral("base_point")).isArray() ? QStringLiteral("[x,y]") : QStringLiteral("[0,0]"));
    }
    if (toolName == QLatin1String("inspect_cad_pattern")) {
        const QString act = args.value(QStringLiteral("action")).toString().trimmed().toLower();
        if (act == QLatin1String("export")) {
            return tr("Сгенерировать описание шаблонов AutoCAD «%1» → «%2»")
                .arg(args.value(QStringLiteral("format")).toString(QStringLiteral("lin")).toLower(),
                     QFileInfo(args.value(QStringLiteral("output_path")).toString()).fileName());
        }
        return tr("Разобрать описания шаблонов AutoCAD «%1» (.lin/.pat)")
            .arg(QFileInfo(args.value(QStringLiteral("file_path")).toString()).fileName());
    }
    return friendlyToolName(toolName);
}

namespace AiChatPaneInternal {

const QStringList &planModeFileEditorTools()
{
    static const QStringList kList = {
        QStringLiteral("edit_word_document"), QStringLiteral("review_word_document"), QStringLiteral("edit_excel_document"),
        QStringLiteral("modify_dwg_geometry"), QStringLiteral("diff_dwg_drawings"),
        QStringLiteral("coordinate_project_drawings"), QStringLiteral("analyze_mep_network"),
        QStringLiteral("publish_dwg_album"), QStringLiteral("extract_dwg_boq"),
        QStringLiteral("edit_dwg_attributes"), QStringLiteral("replace_dwg_text"),
        QStringLiteral("fix_dwg_layers"), QStringLiteral("audit_purge_dwg"),
        QStringLiteral("manage_dwg_layer_state"),
        QStringLiteral("manage_dwg_plot_style"), QStringLiteral("package_dwg_etransmit"),
        QStringLiteral("manage_dwg_tables"), QStringLiteral("wblock_export_dwg"),
        QStringLiteral("extract_dwg_data"), QStringLiteral("inspect_cad_pattern")
    };
    return kList;
}

// Tools whose output is a NEW artifact (different extension/role than input): never use the
// input file_path as an implicit PlanStaging save target.
bool isExplicitOutputOnlyTool(const QString &toolName)
{
    static const QSet<QString> kTools = {
        QStringLiteral("manage_dwg_layer_state"), QStringLiteral("manage_dwg_plot_style"),
        QStringLiteral("package_dwg_etransmit"), QStringLiteral("manage_dwg_tables"),
        QStringLiteral("wblock_export_dwg"), QStringLiteral("extract_dwg_data"),
        QStringLiteral("inspect_cad_pattern")
    };
    return kTools.contains(toolName);
}

const QStringList &planModeHeavyFileGeneratorTools()
{
    static const QStringList kList = {
        QStringLiteral("build_dwg_drawing"), QStringLiteral("build_dwg_from_twin"),
        QStringLiteral("build_project_package_from_twin"),
        QStringLiteral("project_2d_elevations_and_sections"), QStringLiteral("convert_cad_bim"),
        QStringLiteral("build_ifc_from_twin"), QStringLiteral("slice_ifc_to_dwg"),
        QStringLiteral("render_ifc_views"), QStringLiteral("build_cad_3d"),
        QStringLiteral("build_gost_docx"), QStringLiteral("build_excel_pro"),
        QStringLiteral("merge_excel_specs"), QStringLiteral("generate_iul_docx"), QStringLiteral("assemble_expertise_booklet"),
        QStringLiteral("assemble_volume_release"), QStringLiteral("generate_word_redline"), QStringLiteral("recalculate_excel_formulas"),
        QStringLiteral("build_expertise_response_docx"), QStringLiteral("merge_pdf_files"),
        QStringLiteral("merge_word_documents"), QStringLiteral("convert_to_pdf")
    };
    return kList;
}

bool isPathInsideTempSandbox(const QString &path)
{
    if (path.trimmed().isEmpty()) return true;
    const QString clean = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    const QString sysTemp = QDir::cleanPath(QFileInfo(QDir::tempPath()).absoluteFilePath());
    if (clean.startsWith(sysTemp + QLatin1Char('/'), Qt::CaseInsensitive) ||
        clean.compare(sysTemp, Qt::CaseInsensitive) == 0) {
        return true;
    }
    const QString hostTemp = AiHostRegistry::host()->tempDataDir();
    if (!hostTemp.isEmpty()) {
        const QString vpTemp = QDir::cleanPath(QFileInfo(hostTemp).absoluteFilePath());
        if (clean.startsWith(vpTemp + QLatin1Char('/'), Qt::CaseInsensitive) ||
            clean.compare(vpTemp, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

void sanitizeDraftOutputPathsForSandbox(QJsonObject &args)
{
    static const char *const kOutKeys[] = {
        "output_path", "output_pdf", "output_svg", "output_dwg",
        "output_annotated_dwg", "annotate_output_path", "output_dir", "target_path",
        "output_zip_path", "output_csv_path", "output_json_path",
        "output_revcloud_path", "output_spec_dwg", "output_merged_dwg", "output_xlsx", "output_docx",
        "output_xlsx_path", "output_bcf_path", "output_diff_pdf", "export_dxf_path",
        "export_report_xlsx", "export_report_docx", "report_xlsx_path", "report_docx_path"
    };
    const QString srcClean = args.value(QStringLiteral("file_path")).toString().trimmed().isEmpty()
        ? QString()
        : QDir::cleanPath(QFileInfo(args.value(QStringLiteral("file_path")).toString().trimmed()).absoluteFilePath());
    for (const char *key : kOutKeys) {
        const QString k = QLatin1String(key);
        const QString val = args.value(k).toString().trimmed();
        if (val.isEmpty()) continue;
        const QString valClean = QDir::cleanPath(QFileInfo(val).absoluteFilePath());
        const bool sameAsSource = (!srcClean.isEmpty() && valClean.compare(srcClean, Qt::CaseInsensitive) == 0);
        if (!isPathInsideTempSandbox(val) || sameAsSource) {
            args.remove(k); // let the engine write to a safe unique file inside defaultTempDir()
        }
    }
    args.insert(QStringLiteral("_sandbox_temp_only"), true);
}

void stripAllDbUploadArgs(QJsonObject &args, bool keepInputProjectId)
{
    args.remove(QStringLiteral("save_as_new_version"));
    args.remove(QStringLiteral("target_project_id"));
    args.remove(QStringLiteral("upload_to_project"));
    args.remove(QStringLiteral("upload_project_id"));
    args.remove(QStringLiteral("upload_plot_id"));
    if (!keepInputProjectId) {
        args.remove(QStringLiteral("project_id"));
    }
    args.insert(QStringLiteral("_no_db_upload"), true);
}

QString canonicalizePathResolvingMissingSuffix(const QString &rawPath)
{
    const QString cleaned = QDir::cleanPath(QFileInfo(rawPath).absoluteFilePath());
    if (cleaned.isEmpty()) {
        return {};
    }
    QStringList missingTail;
    QString probe = cleaned;
    while (!probe.isEmpty()) {
        const QFileInfo fi(probe);
        if (fi.exists()) {
            QString canon = AiFileBoundaryPolicy::realPath(probe);
            if (canon.isEmpty()) {
                canon = QDir::cleanPath(fi.absoluteFilePath());
            }
            for (int i = missingTail.size() - 1; i >= 0; --i) {
                canon = QDir::cleanPath(canon + QLatin1Char('/') + missingTail.at(i));
            }
            return canon;
        }
        const QString leaf = fi.fileName();
        const QString parent = QDir::cleanPath(fi.path());
        if (leaf.isEmpty() || parent == probe) {
            break;
        }
        missingTail.append(leaf);
        probe = parent;
    }
    return cleaned;
}

QString extractRequestedLocalOutputPath(const QJsonObject &origArgs,
                                        bool isEditorTool,
                                        const QStringList &attachedFolders)
{
    static const char *const kOutKeys[] = {
        "output_path", "output_dwg", "output_pdf", "output_svg",
        "output_annotated_dwg", "annotate_output_path", "output_xlsx",
        "export_report_docx", "export_report_xlsx", "target_path",
        "output_zip_path", "output_csv_path", "output_json_path"
    };
    for (const char *k : kOutKeys) {
        const QString val = origArgs.value(QLatin1String(k)).toString().trimmed();
        if (val.isEmpty()) {
            continue;
        }
        QString dummyResolved;
        if (!isPathInsideTempSandbox(val) ||
            (!attachedFolders.isEmpty() &&
             AiChatSessionPane::resolveAttachedLocalOutputPath(val, attachedFolders, &dummyResolved))) {
            return val;
        }
    }
    if (isEditorTool && !attachedFolders.isEmpty()) {
        const QString filePath = origArgs.value(QStringLiteral("file_path")).toString().trimmed();
        if (!filePath.isEmpty()) {
            QString dummyResolved;
            if (AiChatSessionPane::resolveAttachedLocalOutputPath(filePath, attachedFolders, &dummyResolved)) {
                return filePath;
            }
        }
    }
    return {};
}

bool resolveRelativeAttachedOutputArgs(QJsonObject &args,
                                       const QStringList &attachedFolders,
                                       QString *errorOut)
{
    if (attachedFolders.isEmpty()) {
        return true;
    }
    static const char *const kOutKeys[] = {
        "output_path", "output_dwg", "output_pdf", "output_svg",
        "output_annotated_dwg", "annotate_output_path", "output_xlsx",
        "export_report_docx", "export_report_xlsx", "target_path",
        "output_zip_path", "output_csv_path", "output_json_path"
    };
    for (const char *k : kOutKeys) {
        const QString key = QLatin1String(k);
        const QString val = args.value(key).toString().trimmed();
        if (val.isEmpty() || !QDir::isRelativePath(val)) {
            continue;
        }
        QString resolved;
        if (!AiChatSessionPane::resolveAttachedLocalOutputPath(val, attachedFolders, &resolved, errorOut)) {
            return false;
        }
        QDir().mkpath(QFileInfo(resolved).absolutePath());
        args.insert(key, resolved);
    }
    return true;
}

} // namespace AiChatPaneInternal

bool AiChatSessionPane::resolveAttachedLocalOutputPath(const QString &requestedPath,
                                                       const QStringList &attachedFolders,
                                                       QString *resolvedPathOut,
                                                       QString *errorOut)
{
    const QString req = requestedPath.trimmed();
    if (req.isEmpty()) {
        if (errorOut) *errorOut = tr("Не указан путь сохранения файла.");
        return false;
    }
    if (attachedFolders.isEmpty()) {
        if (errorOut) *errorOut = tr("Нет прикреплённых локальных папок для сохранения файла.");
        return false;
    }

    const QString candidateRaw = QDir::isRelativePath(req)
        ? QDir(attachedFolders.first().trimmed()).filePath(req)
        : req;
    const QString targetCanon = canonicalizePathResolvingMissingSuffix(candidateRaw);
    if (targetCanon.isEmpty()) {
        if (errorOut) *errorOut = tr("Некорректный путь сохранения: %1").arg(requestedPath);
        return false;
    }

    for (const QString &folder : attachedFolders) {
        const QString rootTrim = folder.trimmed();
        if (rootTrim.isEmpty()) {
            continue;
        }
        const QString rootCanon = canonicalizePathResolvingMissingSuffix(rootTrim);
        if (rootCanon.isEmpty()) {
            continue;
        }
        const QString prefix = rootCanon.endsWith(QLatin1Char('/'))
            ? rootCanon
            : (rootCanon + QLatin1Char('/'));
        if (targetCanon.startsWith(prefix, Qt::CaseInsensitive) && targetCanon.size() > prefix.size()) {
            if (resolvedPathOut) {
                *resolvedPathOut = targetCanon;
            }
            return true;
        }
    }

    if (errorOut) {
        *errorOut = tr("Целевой путь '%1' выходит за пределы прикреплённых папок.").arg(requestedPath);
    }
    return false;
}

bool AiChatSessionPane::executeLocalFileSaveAction(const QString &sourceDraftPath,
                                                   const QString &targetPath,
                                                   const QStringList &attachedFolders,
                                                   QString *errorOut)
{
    const QFileInfo srcFi(sourceDraftPath.trimmed());
    if (!srcFi.exists() || !srcFi.isFile()) {
        if (errorOut) {
            *errorOut = tr("Файл черновика не найден на диске: %1").arg(sourceDraftPath);
        }
        return false;
    }

    QString safeTarget;
    if (!resolveAttachedLocalOutputPath(targetPath, attachedFolders, &safeTarget, errorOut)) {
        return false;
    }

    const QString srcCanon = canonicalizePathResolvingMissingSuffix(srcFi.absoluteFilePath());
    if (!srcCanon.isEmpty() && srcCanon.compare(safeTarget, Qt::CaseInsensitive) == 0) {
        return true;
    }

    const QString parentDir = QFileInfo(safeTarget).absolutePath();
    if (!QDir().mkpath(parentDir)) {
        if (errorOut) {
            *errorOut = tr("Не удалось создать целевой каталог: %1").arg(parentDir);
        }
        return false;
    }

    const QString tmpTarget = safeTarget + QStringLiteral(".aicore_tmp_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(8));
    if (!QFile::copy(srcFi.absoluteFilePath(), tmpTarget)) {
        if (errorOut) {
            *errorOut = tr("Не удалось скопировать черновик '%1' во временный файл '%2'.").arg(sourceDraftPath, tmpTarget);
        }
        return false;
    }
    if (QFile::exists(safeTarget) && !QFile::remove(safeTarget)) {
        QFile::remove(tmpTarget);
        if (errorOut) {
            *errorOut = tr("Не удалось перезаписать существующий файл (возможно, он открыт в другой программе): %1").arg(safeTarget);
        }
        return false;
    }
    if (!QFile::rename(tmpTarget, safeTarget)) {
        QFile::remove(tmpTarget);
        if (errorOut) {
            *errorOut = tr("Не удалось завершить сохранение файла '%1'.").arg(safeTarget);
        }
        return false;
    }
    return true;
}

QString AiChatSessionPane::buildAttachedFolderTwinDigestBlock(const QString &folderPath,
                                                              int maxTokens,
                                                              QString *twinPathOut,
                                                              bool *inSyncOut,
                                                              QString *statusBadgeOut,
                                                              QString *irSha256Out,
                                                              QString *errorOut)
{
    if (twinPathOut) twinPathOut->clear();
    if (inSyncOut) *inSyncOut = false;
    if (statusBadgeOut) statusBadgeOut->clear();
    if (irSha256Out) irSha256Out->clear();
    if (errorOut) errorOut->clear();

    const QString cleanFolder = QDir::cleanPath(folderPath.trimmed());
    if (cleanFolder.isEmpty()) {
        return QString();
    }

    const QString twinPath = AiProjectTwinSync::findProjectTwinInFolder(cleanFolder, false);
    if (twinPath.isEmpty()) {
        return QString();
    }
    if (twinPathOut) *twinPathOut = twinPath;

    AiBuildingIr ir;
    QString err;
    if (!AiBuildingIr::loadFromFile(twinPath, ir, &err)) {
        if (errorOut) {
            *errorOut = err.isEmpty() ? QStringLiteral("Не удалось прочитать project_twin.json.") : err;
        }
        return QString();
    }

    const QString explicitRoot = (QFileInfo(cleanFolder).fileName().compare(QLatin1String("00_Brief"), Qt::CaseInsensitive) != 0)
        ? cleanFolder
        : QString();
    const AiProjectSyncReport syncReport = AiProjectTwinSync::checkProjectSyncFromFile(twinPath, explicitRoot);
    const AiProjectDigest digest = AiProjectTwinSync::generateProjectDigest(
        ir,
        syncReport.ok ? &syncReport : nullptr,
        qBound(128, maxTokens, 2200));

    QString badge;
    if (syncReport.ok) {
        if (inSyncOut) *inSyncOut = syncReport.inSync;
        badge = syncReport.inSync
            ? QStringLiteral("IN_SYNC (%1/%2 актуальны)")
                  .arg(syncReport.upToDateCount)
                  .arg(syncReport.totalArtifacts)
            : QStringLiteral("OUT_OF_SYNC (%1/%2 актуальны, устарело=%3, отсутствует=%4)")
                  .arg(syncReport.upToDateCount)
                  .arg(syncReport.totalArtifacts)
                  .arg(syncReport.staleCount)
                  .arg(syncReport.missingCount);
    } else {
        badge = QStringLiteral("SYNC_CHECK_ERROR: %1").arg(syncReport.error);
    }

    if (statusBadgeOut) *statusBadgeOut = badge;
    if (irSha256Out) *irSha256Out = digest.irSha256;

    const QString relTwin = QDir(cleanFolder).relativeFilePath(twinPath);
    const QString shownPath = relTwin.isEmpty() ? QDir::toNativeSeparators(twinPath) : QDir::fromNativeSeparators(relTwin);
    return QStringLiteral(
        "[Автоматически обнаружен Project Twin (`%1`, check_project_sync=%2, ~%3 токенов):\n%4\n"
        "Опирайся на эти параметры модели напрямую; при изменении или детальной сверке используй inspect_project_twin / validate_project_twin / check_project_sync.]")
        .arg(shownPath, badge)
        .arg(digest.estimatedTokens)
        .arg(digest.markdown);
}

bool AiChatSessionPane::stagesLocalFolderWrites() const
{
    if (mExecutionMode != AiExecutionMode::PlanStaging) {
        return false;
    }
    const bool hasHostDms = AiHostRegistry::hasCustomHost() && AiHostRegistry::host()->hasHostDomainGuide();
    return !hasHostDms;
}

void AiChatSessionPane::syncWorkspaceOverlayConfig()
{
    const AiWorkspaceOverlayMode oMode = stagesLocalFolderWrites()
        ? AiWorkspaceOverlayMode::PlanStaging
        : AiWorkspaceOverlayMode::Autonomous;
    mWorkspaceOverlay.configure(oMode, mAttachedLocalFolders, AiCadOfficeEngine::defaultTempDir());
}

bool AiChatSessionPane::tryStageLocalFolderSaveAction(const QString &sourceToolName,
                                                      const QJsonObject &origArgs,
                                                      const QString &draftOutPath,
                                                      const QString &srcDraftPath,
                                                      QJsonObject &resultEnvelope,
                                                      bool &wasStaged)
{
    if (draftOutPath.trimmed().isEmpty() || mAttachedLocalFolders.isEmpty()) {
        return false;
    }
    syncWorkspaceOverlayConfig();
    // manage_dwg_layer_state may OUTPUT a different artifact (.las) than its DWG input:
    // never use the input file_path as the implicit save target for it.
    const bool isEditorTool = planModeFileEditorTools().contains(sourceToolName) &&
                              !isExplicitOutputOnlyTool(sourceToolName);
    const QString requestedOut = extractRequestedLocalOutputPath(origArgs, isEditorTool, mAttachedLocalFolders);
    if (requestedOut.isEmpty()) {
        return false;
    }

    QString resolvedTarget;
    QString pathErr;
    if (!resolveAttachedLocalOutputPath(requestedOut, mAttachedLocalFolders, &resolvedTarget, &pathErr)) {
        QJsonObject rObj = resultEnvelope.value(QStringLiteral("result")).toObject();
        rObj.insert(QStringLiteral("staged_for_review"), false);
        rObj.insert(QStringLiteral("local_save_error"), pathErr);
        rObj.insert(QStringLiteral("note"), tr("Файл сохранён во временной песочнице, но не поставлен в план сохранения: %1").arg(pathErr));
        resultEnvelope.insert(QStringLiteral("result"), rObj);
        return false;
    }

    AiStagedAction act;
    act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
    act.toolName = QStringLiteral("save_local_file");
    act.arguments = QJsonObject{
        {QStringLiteral("file_path"), draftOutPath},
        {QStringLiteral("target_path"), resolvedTarget}
    };
    act.previewFilePath = draftOutPath;
    {
        QList<AiChatImageItem> cImgs;
        QList<AiChatFileCard> cFiles;
        const QJsonObject resObj = resultEnvelope.value(QStringLiteral("result")).toObject();
        extractToolVisualsAndFiles(sourceToolName, resObj,
                                   resObj.value(QStringLiteral("_vision_images")).toArray(),
                                   sessionMediaDir(), cImgs, cFiles);
        for (const auto &im : cImgs) {
            act.companionImages.append({im.filePath, im.caption});
        }
    }
    act.summary = describeAction(act.toolName, act.arguments);
    act = upsertStagedUploadAction(act, srcDraftPath);
    mWorkspaceOverlay.registerDraft(resolvedTarget, draftOutPath, sourceToolName);
    wasStaged = true;

    QJsonObject rObj = resultEnvelope.value(QStringLiteral("result")).toObject();
    rObj.insert(QStringLiteral("staged_for_review"), true);
    rObj.insert(QStringLiteral("staged_id"), act.id);
    rObj.insert(QStringLiteral("staged_file_path"), draftOutPath);
    rObj.insert(QStringLiteral("staged_target_path"), resolvedTarget);
    rObj.insert(QStringLiteral("db_modified"), false);
    rObj.insert(QStringLiteral("note"),
                tr("Черновик подготовлен и проверен. Сохранение в прикреплённую локальную папку (%1) поставлено в План на утверждение.").arg(resolvedTarget));
    resultEnvelope.insert(QStringLiteral("result"), rObj);
    return true;
}

bool AiChatSessionPane::tryStageLocalFolderPackageAction(const QString &sourceToolName,
                                                         const QJsonObject &origArgs,
                                                         QJsonObject &resultEnvelope,
                                                         bool &wasStaged)
{
    Q_UNUSED(sourceToolName);
    if (mAttachedLocalFolders.isEmpty()) {
        return false;
    }
    QJsonObject rObj = resultEnvelope.value(QStringLiteral("result")).toObject();
    QStringList candidateFiles;
    for (const QJsonValue &fv : rObj.value(QStringLiteral("generated_files")).toArray()) {
        const QString gf = fv.toString().trimmed();
        if (!gf.isEmpty()) candidateFiles.append(gf);
    }
    if (candidateFiles.isEmpty()) {
        for (const QJsonValue &vv : rObj.value(QStringLiteral("views")).toArray()) {
            const QString png = vv.toObject().value(QStringLiteral("png_path")).toString().trimmed();
            if (!png.isEmpty()) candidateFiles.append(png);
        }
    }
    if (candidateFiles.isEmpty()) {
        return false;
    }
    QString reqOutDir = origArgs.value(QStringLiteral("output_dir")).toString().trimmed();
    if (reqOutDir.isEmpty()) {
        reqOutDir = mAttachedLocalFolders.first();
    }
    QString resolvedTargetDir;
    QString pathErr;
    if (!resolveAttachedLocalOutputPath(reqOutDir, mAttachedLocalFolders, &resolvedTargetDir, &pathErr)) {
        rObj.insert(QStringLiteral("staged_for_review"), false);
        rObj.insert(QStringLiteral("local_save_error"), pathErr);
        rObj.insert(QStringLiteral("note"), tr("Пакет сохранён во временной песочнице, но не поставлен в план сохранения: %1").arg(pathErr));
        resultEnvelope.insert(QStringLiteral("result"), rObj);
        return false;
    }

    const QString srcRoot = rObj.value(QStringLiteral("output_dir")).toString().trimmed();
    const QDir srcDir(QDir::fromNativeSeparators(srcRoot));
    int stagedCount = 0;
    for (const QString &gf : candidateFiles) {
        if (!QFileInfo::exists(gf)) continue;
        QString rel;
        if (!srcRoot.isEmpty()) {
            rel = QDir::fromNativeSeparators(srcDir.relativeFilePath(QDir::fromNativeSeparators(gf)));
        }
        if (rel.isEmpty() || rel.startsWith(QLatin1String("..")) || QDir::isAbsolutePath(rel)) {
            rel = QFileInfo(gf).fileName();
        }
        const QString targetFile = QDir::cleanPath(QDir(resolvedTargetDir).filePath(rel));
        AiStagedAction act;
        act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
        act.toolName = QStringLiteral("save_local_file");
        act.arguments = QJsonObject{
            {QStringLiteral("file_path"), QDir::toNativeSeparators(gf)},
            {QStringLiteral("target_path"), QDir::toNativeSeparators(targetFile)}
        };
        act.previewFilePath = QDir::toNativeSeparators(gf);
        act.summary = describeAction(act.toolName, act.arguments);
        upsertStagedUploadAction(act, QString());
        syncWorkspaceOverlayConfig();
        mWorkspaceOverlay.registerDraft(targetFile, gf, sourceToolName);
        ++stagedCount;
    }
    wasStaged = (stagedCount > 0);
    rObj.insert(QStringLiteral("staged_for_review"), wasStaged);
    rObj.insert(QStringLiteral("staged_files_count"), stagedCount);
    rObj.insert(QStringLiteral("staged_target_dir"), QDir::toNativeSeparators(resolvedTargetDir));
    rObj.insert(QStringLiteral("db_modified"), false);
    rObj.insert(QStringLiteral("note"),
                wasStaged
                    ? tr("Пакет (%1 файл.) подготовлен во временной песочнице. Сохранение в прикреплённую локальную папку (%2) поставлено в План на утверждение.")
                          .arg(stagedCount)
                          .arg(QDir::toNativeSeparators(resolvedTargetDir))
                    : tr("Пакет сформирован, но готовые файлы не найдены для постановки в План."));
    resultEnvelope.insert(QStringLiteral("result"), rObj);
    return wasStaged;
}

QString AiChatSessionPane::scriptWarning(const QString &toolName)
{
    if (toolName == QLatin1String("build_cad_3d")) {
        return tr("Программа на Python выполнится с правами вашей учётной записи: она может читать и менять любые "
                  "доступные вам файлы. Запускайте, только если понимаете её текст.");
    }
    return tr("Сценарий выполнит AutoCAD с правами вашей учётной записи: он может читать и менять любые доступные вам "
              "файлы, а не только копию чертежа. Запускайте, только если понимаете текст сценария.");
}

bool AiChatSessionPane::prepareAutocadScriptPlanArgs(const QJsonObject &origArgs,
                                                     QJsonObject &sandboxArgs,
                                                     QString &resolvedTargetOut,
                                                     QJsonObject &errorEnvelopeOut) const
{
    auto makeErr = [&](const QString &code, const QString &msg, const QJsonObject &extra = QJsonObject()) {
        QJsonObject o = extra;
        o.insert(QStringLiteral("ok"), false);
        o.insert(QStringLiteral("error"), msg);
        o.insert(QStringLiteral("error_code"), code);
        errorEnvelopeOut = o;
        return false;
    };

    sandboxArgs = origArgs;
    resolvedTargetOut.clear();

    if (sandboxArgs.value(QStringLiteral("script_content")).toString().trimmed().isEmpty() &&
        sandboxArgs.value(QStringLiteral("lisp_content")).toString().trimmed().isEmpty()) {
        return makeErr(QStringLiteral("invalid_arguments"),
                       tr("Укажите script_content (команды AutoCAD .scr) и/или lisp_content (код AutoLISP)."));
    }

    const QString acExe = AiDwgEngine::findAcCoreConsole(
        sandboxArgs.value(QStringLiteral("autocad_console_path")).toString().trimmed());
    if (acExe.isEmpty()) {
        QJsonObject extra{
            {QStringLiteral("autocad_console_available"), false},
            {QStringLiteral("hint"),
             QStringLiteral("accoreconsole.exe не найден. Укажите autocad_console_path или установите AutoCAD. "
                            "Без AutoCAD доступны нативные инструменты: manage_dwg_layer_state (.las/слои), "
                            "write_workspace_file (любые файлы), build_dwg_drawing, modify_dwg_geometry, fix_dwg_layers.")}
        };
        return makeErr(QStringLiteral("autocad_console_unavailable"),
                       QStringLiteral("autocad_console_unavailable: accoreconsole.exe не найден на этом ПК."), extra);
    }

    const QString rawSrc = sandboxArgs.value(QStringLiteral("file_path")).toString().trimmed();
    QString srcClean;
    if (!rawSrc.isEmpty()) {
        QString srcAbs = rawSrc;
        if (QDir::isRelativePath(srcAbs) && !mAttachedLocalFolders.isEmpty()) {
            srcAbs = QDir(mAttachedLocalFolders.first()).filePath(srcAbs);
        }
        srcClean = QDir::cleanPath(QFileInfo(srcAbs).absoluteFilePath());
        sandboxArgs.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(srcClean));
    }

    const QString rawTpl = sandboxArgs.value(QStringLiteral("template_path")).toString().trimmed();
    if (!rawTpl.isEmpty()) {
        QString tplAbs = rawTpl;
        if (QDir::isRelativePath(tplAbs) && !mAttachedLocalFolders.isEmpty()) {
            tplAbs = QDir(mAttachedLocalFolders.first()).filePath(tplAbs);
        }
        sandboxArgs.insert(QStringLiteral("template_path"),
                           QDir::toNativeSeparators(QDir::cleanPath(QFileInfo(tplAbs).absoluteFilePath())));
    }

    const QString rawOut = sandboxArgs.value(QStringLiteral("output_path")).toString().trimmed();
    if (!rawOut.isEmpty()) {
        if (!mAttachedLocalFolders.isEmpty()) {
            QString outErr;
            if (!resolveAttachedLocalOutputPath(rawOut, mAttachedLocalFolders, &resolvedTargetOut, &outErr)) {
                return makeErr(QStringLiteral("path_outside_allowed_folders"), outErr);
            }
        } else if (isPathInsideTempSandbox(rawOut)) {
            resolvedTargetOut = QDir::cleanPath(QFileInfo(rawOut).absoluteFilePath());
        } else {
            resolvedTargetOut = QDir::cleanPath(QFileInfo(rawOut).absoluteFilePath());
        }
        if (!srcClean.isEmpty() &&
            QDir::cleanPath(QFileInfo(resolvedTargetOut).absoluteFilePath()).compare(srcClean, Qt::CaseInsensitive) == 0) {
            return makeErr(QStringLiteral("output_matches_input"),
                           tr("output_path не может совпадать с исходным file_path: исходный чертёж не перезаписывается."));
        }
        // Redirect execution output into an isolated temp directory while preserving exact filename
        // and extension (e.g. .pdf, .dwg, .las) so {{OUTPUT_FILE}} in the script keeps the right extension.
        const QString uid = QUuid::createUuid().toString(QUuid::Id128).left(10);
        const QString draftDir = QDir(AiCadOfficeEngine::defaultTempDir())
            .filePath(QStringLiteral("autocad_draft_%1").arg(uid));
        QDir().mkpath(draftDir);
        QString baseName = QFileInfo(resolvedTargetOut).fileName();
        if (baseName.isEmpty()) baseName = QStringLiteral("output.dwg");
        const QString draftOutPath = QDir(draftDir).filePath(baseName);
        sandboxArgs.insert(QStringLiteral("output_path"), QDir::toNativeSeparators(draftOutPath));
    }

    stripAllDbUploadArgs(sandboxArgs, /*keepInputProjectId=*/true);
    sandboxArgs.insert(QStringLiteral("_sandbox_temp_only"), true);
    return true;
}

void AiChatSessionPane::stageAutocadScriptPlanResults(const QJsonObject &origArgs,
                                                      const QString &resolvedTargetOut,
                                                      QJsonObject &resultEnvelope,
                                                      bool &wasStaged)
{
    wasStaged = false;
    if (!resultEnvelope.value(QStringLiteral("ok")).toBool(false)) {
        return;
    }
    QJsonObject rObj = resultEnvelope.value(QStringLiteral("result")).toObject();
    const QString primaryDraft = rObj.value(QStringLiteral("output_path")).toString().trimmed();

    const QString rawSrc = origArgs.value(QStringLiteral("file_path")).toString().trimmed();
    QString srcClean;
    if (!rawSrc.isEmpty()) {
        QString srcAbs = rawSrc;
        if (QDir::isRelativePath(srcAbs) && !mAttachedLocalFolders.isEmpty()) {
            srcAbs = QDir(mAttachedLocalFolders.first()).filePath(srcAbs);
        }
        srcClean = QDir::cleanPath(QFileInfo(srcAbs).absoluteFilePath());
    }

    // Collect companion visuals once (if any).
    QList<QPair<QString, QString>> companionImgs;
    {
        QList<AiChatImageItem> cImgs;
        QList<AiChatFileCard> cFiles;
        extractToolVisualsAndFiles(QStringLiteral("run_autocad_script"), rObj,
                                   rObj.value(QStringLiteral("_vision_images")).toArray(),
                                   sessionMediaDir(), cImgs, cFiles);
        for (const auto &im : cImgs) {
            companionImgs.append({im.filePath, im.caption});
        }
    }

    // Optional VProject DB upload staging if explicitly requested by arguments.
    const bool wantNewVersion = origArgs.value(QStringLiteral("save_as_new_version")).toBool(false);
    const int srcPlotId = origArgs.value(QStringLiteral("plot_id")).toInt(
        origArgs.value(QStringLiteral("plot_id_new")).toInt(0));
    const int targetProjectId = origArgs.value(QStringLiteral("target_project_id")).toInt(
        origArgs.value(QStringLiteral("upload_to_project")).toBool(false)
            ? origArgs.value(QStringLiteral("project_id")).toInt(0)
            : 0);

    QStringList stagedIds;
    QJsonArray stagedFilesArr;
    QString firstStagedTarget;
    QSet<QString> seenDraftCanon;

    if (!primaryDraft.isEmpty() && QFileInfo::exists(primaryDraft) &&
        ((wantNewVersion && srcPlotId > 0) || targetProjectId > 0)) {
        QJsonObject uploadArgs;
        if (wantNewVersion && srcPlotId > 0) {
            uploadArgs.insert(QStringLiteral("plot_id"), srcPlotId);
            for (const QString &k : {QStringLiteral("create_new_version"), QStringLiteral("version_int"),
                                     QStringLiteral("version_ext"), QStringLiteral("version_comment"),
                                     QStringLiteral("comment")}) {
                if (origArgs.contains(k)) uploadArgs.insert(k, origArgs.value(k));
            }
        } else if (targetProjectId > 0) {
            uploadArgs.insert(QStringLiteral("project_id"), targetProjectId);
            for (const QString &k : {QStringLiteral("code"), QStringLiteral("sheet"), QStringLiteral("stage"),
                                     QStringLiteral("section"), QStringLiteral("name_top"), QStringLiteral("name"),
                                     QStringLiteral("notes"), QStringLiteral("type_id"), QStringLiteral("id_type"),
                                     QStringLiteral("tree_leaf_name"), QStringLiteral("tree_path"),
                                     QStringLiteral("version_int"), QStringLiteral("version_ext")}) {
                if (origArgs.contains(k)) uploadArgs.insert(k, origArgs.value(k));
            }
        }
        const QString cleanPath = makeCleanStagedFilePath(primaryDraft, uploadArgs);
        uploadArgs.insert(QStringLiteral("file_path"), cleanPath);

        AiStagedAction act;
        act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
        act.toolName = QStringLiteral("load_document_file");
        act.arguments = uploadArgs;
        act.previewFilePath = cleanPath;
        act.companionImages = companionImgs;
        act.summary = describeAction(act.toolName, act.arguments);
        act = upsertStagedUploadAction(act, QString());
        stagedIds.append(act.id);
        seenDraftCanon.insert(QDir::cleanPath(QFileInfo(primaryDraft).absoluteFilePath()).toLower());
        stagedFilesArr.append(QJsonObject{
            {QStringLiteral("file_path"), cleanPath},
            {QStringLiteral("staged_id"), act.id}
        });
        wasStaged = true;
    }

    // Stage local folder save action(s) for all final produced files (primary PDF/DWG + collected_files).
    if (!mAttachedLocalFolders.isEmpty()) {
        const QString baseTargetDir = !resolvedTargetOut.isEmpty()
            ? QFileInfo(resolvedTargetOut).absolutePath()
            : mAttachedLocalFolders.first();

        auto stageOneLocalArtifact = [&](const QString &draftPath, const QString &explicitTarget) {
            const QString trimmedDraft = draftPath.trimmed();
            if (trimmedDraft.isEmpty() || !QFileInfo::exists(trimmedDraft)) return;
            const QString draftCanon = QDir::cleanPath(QFileInfo(trimmedDraft).absoluteFilePath()).toLower();
            if (seenDraftCanon.contains(draftCanon)) return;

            const QString wantedTarget = !explicitTarget.isEmpty()
                ? explicitTarget
                : QDir(baseTargetDir).filePath(QFileInfo(trimmedDraft).fileName());
            QString finalTarget;
            QString targetErr;
            if (!resolveAttachedLocalOutputPath(wantedTarget, mAttachedLocalFolders, &finalTarget, &targetErr)) {
                return;
            }
            if (!srcClean.isEmpty() &&
                QDir::cleanPath(QFileInfo(finalTarget).absoluteFilePath()).compare(srcClean, Qt::CaseInsensitive) == 0) {
                return;
            }

            AiStagedAction act;
            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
            act.toolName = QStringLiteral("save_local_file");
            act.arguments = QJsonObject{
                {QStringLiteral("file_path"), QDir::toNativeSeparators(QFileInfo(trimmedDraft).absoluteFilePath())},
                {QStringLiteral("target_path"), QDir::toNativeSeparators(finalTarget)}
            };
            act.previewFilePath = QDir::toNativeSeparators(QFileInfo(trimmedDraft).absoluteFilePath());
            if (stagedIds.isEmpty()) {
                act.companionImages = companionImgs;
            }
            act.summary = describeAction(act.toolName, act.arguments);
            act = upsertStagedUploadAction(act, QString());

            seenDraftCanon.insert(draftCanon);
            stagedIds.append(act.id);
            if (firstStagedTarget.isEmpty()) firstStagedTarget = finalTarget;
            stagedFilesArr.append(QJsonObject{
                {QStringLiteral("file_path"), QDir::toNativeSeparators(QFileInfo(trimmedDraft).absoluteFilePath())},
                {QStringLiteral("target_path"), QDir::toNativeSeparators(finalTarget)},
                {QStringLiteral("staged_id"), act.id}
            });
            wasStaged = true;
        };

        if (!primaryDraft.isEmpty()) {
            stageOneLocalArtifact(primaryDraft, resolvedTargetOut);
        }
        const QJsonArray collectedArr = rObj.value(QStringLiteral("collected_files")).toArray();
        for (const QJsonValue &cfv : collectedArr) {
            stageOneLocalArtifact(cfv.toString(), QString());
        }
    }

    rObj.insert(QStringLiteral("staged_for_review"), wasStaged);
    rObj.insert(QStringLiteral("db_modified"), false);
    if (!stagedIds.isEmpty()) {
        rObj.insert(QStringLiteral("staged_id"), stagedIds.first());
        rObj.insert(QStringLiteral("staged_ids"), QJsonArray::fromStringList(stagedIds));
        rObj.insert(QStringLiteral("staged_files"), stagedFilesArr);
        if (!primaryDraft.isEmpty()) {
            rObj.insert(QStringLiteral("staged_file_path"), QDir::toNativeSeparators(primaryDraft));
        }
        if (!firstStagedTarget.isEmpty()) {
            rObj.insert(QStringLiteral("staged_target_path"), QDir::toNativeSeparators(firstStagedTarget));
        }
        const QString label = !firstStagedTarget.isEmpty()
            ? QDir::toNativeSeparators(firstStagedTarget)
            : QFileInfo(primaryDraft).fileName();
        rObj.insert(QStringLiteral("note"),
                    stagedIds.size() == 1
                        ? tr("Скрипт AutoCAD Core Console выполнен в изолированной песочнице. "
                             "Итоговый файл (%1) поставлен в План на проверку и сохранение; "
                             "исходные файлы и целевая папка пока не изменены.").arg(label)
                        : tr("Скрипт AutoCAD Core Console выполнен в изолированной песочнице. "
                             "Итоговые файлы (%1 шт., включая %2) поставлены в План на проверку и сохранение; "
                             "исходные файлы и целевая папка пока не изменены.").arg(stagedIds.size()).arg(label));
    } else if (!primaryDraft.isEmpty()) {
        rObj.insert(QStringLiteral("note"),
                    tr("Скрипт AutoCAD Core Console выполнен в изолированной песочнице; "
                       "итоговый файл подготовлен во временной папке: %1.").arg(QDir::toNativeSeparators(primaryDraft)));
    }
    resultEnvelope.insert(QStringLiteral("result"), rObj);
}

QString AiChatSessionPane::resolveActiveTwinDraftForArgs(const QJsonObject &args) const
{
    if (mActiveTwinDraftByTargetPath.isEmpty() || args.value(QStringLiteral("twin_json")).isObject()) {
        return QString();
    }
    auto checkKey = [&](const QString &raw) -> QString {
        if (raw.trimmed().isEmpty()) return QString();
        const QString canon = canonicalizePathResolvingMissingSuffix(raw).toLower();
        const QString hit = mActiveTwinDraftByTargetPath.value(canon);
        if (!hit.isEmpty() && QFileInfo::exists(hit)) {
            return hit;
        }
        return QString();
    };

    const QString fp = args.value(QStringLiteral("file_path")).toString().trimmed();
    if (!fp.isEmpty()) {
        if (QString h = checkKey(fp); !h.isEmpty()) return h;
        if (QFileInfo(fp).isRelative()) {
            const QString pr = args.value(QStringLiteral("project_root")).toString().trimmed();
            if (!pr.isEmpty()) {
                if (QString h = checkKey(QDir(pr).filePath(fp)); !h.isEmpty()) return h;
            }
            const QString fdir = args.value(QStringLiteral("folder_path")).toString().trimmed();
            if (!fdir.isEmpty()) {
                if (QString h = checkKey(QDir(fdir).filePath(fp)); !h.isEmpty()) return h;
            }
            for (const QString &root : mAttachedLocalFolders) {
                if (QString h = checkKey(QDir(root).filePath(fp)); !h.isEmpty()) return h;
            }
        }
    }
    for (const char *k : {"output_path", "folder_path", "project_root"}) {
        const QString dirOrPath = args.value(QLatin1String(k)).toString().trimmed();
        if (dirOrPath.isEmpty()) continue;
        if (QString h = checkKey(dirOrPath); !h.isEmpty()) return h;
        if (QString h = checkKey(QDir(dirOrPath).filePath(QStringLiteral("00_Brief/project_twin.json"))); !h.isEmpty()) return h;
        if (QString h = checkKey(QDir(dirOrPath).filePath(QStringLiteral("project_twin.json"))); !h.isEmpty()) return h;
    }
    for (const QString &root : mAttachedLocalFolders) {
        if (QString h = checkKey(root); !h.isEmpty()) return h;
        if (QString h = checkKey(QDir(root).filePath(QStringLiteral("00_Brief/project_twin.json"))); !h.isEmpty()) return h;
    }
    return QString();
}

QJsonObject AiChatSessionPane::handleToolInPlanMode(const AiToolCall &tc, const AiToolExecutionContext &accessCtx)
{
    if (tc.name == "open_ui_view" ||
        (tc.name == "open_plot_in_editor" && tc.arguments.value("mode").toString("view").toLower() != "edit")) {
        return mService->executeTool(tc.name, tc.arguments, accessCtx);
    }

    if (tc.name == QLatin1String("save_project_twin")) {
        if (tc.arguments.value(QStringLiteral("get_schema")).toBool(false)) {
            return mService->executeTool(tc.name, tc.arguments, accessCtx);
        }

        // Resolve intended local target path inside attached folder(s)
        QString rawTarget = tc.arguments.value(QStringLiteral("output_path")).toString().trimmed();
        if (rawTarget.isEmpty()) {
            rawTarget = tc.arguments.value(QStringLiteral("file_path")).toString().trimmed();
        }
        QString baseRoot = tc.arguments.value(QStringLiteral("project_root")).toString().trimmed();
        if (baseRoot.isEmpty()) {
            baseRoot = tc.arguments.value(QStringLiteral("folder_path")).toString().trimmed();
        }
        if (baseRoot.isEmpty() && !mAttachedLocalFolders.isEmpty()) {
            baseRoot = mAttachedLocalFolders.first();
        }
        if (rawTarget.isEmpty()) {
            rawTarget = baseRoot.isEmpty()
                ? QStringLiteral("00_Brief/project_twin.json")
                : QDir(baseRoot).filePath(QStringLiteral("00_Brief/project_twin.json"));
        } else if (QFileInfo(rawTarget).isRelative() && !baseRoot.isEmpty()) {
            rawTarget = QDir(baseRoot).filePath(rawTarget);
        }

        const QString canonTarget = canonicalizePathResolvingMissingSuffix(rawTarget).toLower();
        const QString canonRoot = baseRoot.isEmpty()
            ? QString()
            : canonicalizePathResolvingMissingSuffix(baseRoot).toLower();
        const QString prevDraft = mActiveTwinDraftByTargetPath.value(canonTarget);
        const bool reusePrev = !prevDraft.isEmpty() && QFileInfo::exists(prevDraft);

        const QString baseTempDir = AiCadOfficeEngine::defaultTempDir();
        QDir().mkpath(baseTempDir);
        const QString draftPath = reusePrev
            ? prevDraft
            : QDir(baseTempDir).filePath(QStringLiteral("project_twin_draft_%1.json")
                                             .arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));

        QJsonObject localArgs = tc.arguments;
        localArgs.insert(QStringLiteral("output_path"), draftPath);
        if (!localArgs.value(QStringLiteral("twin_json")).isObject() && reusePrev) {
            localArgs.insert(QStringLiteral("file_path"), prevDraft);
        } else {
            localArgs.remove(QStringLiteral("file_path"));
        }
        if (!baseRoot.isEmpty() && !localArgs.contains(QStringLiteral("project_root"))) {
            localArgs.insert(QStringLiteral("project_root"), baseRoot);
        }

        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        draftCtx.allowLocalExport = true;
        draftCtx.allowTempFiles = true;
        QJsonObject genRes = mService->executeTool(tc.name, localArgs, draftCtx);
        if (!genRes.value(QStringLiteral("ok")).toBool(false)) {
            return genRes;
        }

        if (!canonTarget.isEmpty()) {
            mActiveTwinDraftByTargetPath.insert(canonTarget, draftPath);
        }
        if (!canonRoot.isEmpty()) {
            mActiveTwinDraftByTargetPath.insert(canonRoot, draftPath);
        }
        refreshStageProgressFromWorkspace();

        QJsonObject stageOrigArgs = tc.arguments;
        stageOrigArgs.insert(QStringLiteral("output_path"), rawTarget);
        bool stagedTmp = false;
        tryStageLocalFolderSaveAction(tc.name, stageOrigArgs, draftPath, reusePrev ? prevDraft : QString(), genRes, stagedTmp);

        QJsonObject rObj = genRes.value(QStringLiteral("result")).toObject();
        rObj.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(draftPath));
        rObj.insert(QStringLiteral("draft_file_path"), QDir::toNativeSeparators(draftPath));
        genRes.insert(QStringLiteral("result"), rObj);
        return genRes;
    }

    // ECO02: universal workspace file writer. PlanStaging writes a temp draft and queues a
    // save_local_file action; the target folder is untouched until the plan is approved.
    if (tc.name == QLatin1String("write_workspace_file")) {
        auto errEnvelope = [](const QString &code, const QString &msg) {
            return QJsonObject{{QStringLiteral("ok"), false},
                               {QStringLiteral("error"), msg},
                               {QStringLiteral("error_code"), code}};
        };
        QJsonObject args = tc.arguments;
        QString rawTarget = args.value(QStringLiteral("file_path")).toString().trimmed();
        if (rawTarget.isEmpty()) rawTarget = args.value(QStringLiteral("output_path")).toString().trimmed();
        if (rawTarget.isEmpty()) {
            return errEnvelope(QStringLiteral("invalid_arguments"),
                               tr("Укажите file_path (или output_path) — путь внутри прикреплённой рабочей папки."));
        }
        QString resolvedTarget, pathErr;
        if (!resolveAttachedLocalOutputPath(rawTarget, mAttachedLocalFolders, &resolvedTarget, &pathErr)) {
            return errEnvelope(QStringLiteral("path_outside_allowed_folders"), pathErr);
        }
        const bool overwrite = tc.arguments.contains(QStringLiteral("overwrite"))
            ? tc.arguments.value(QStringLiteral("overwrite")).toBool(true)
            : true;
        if (!overwrite && QFileInfo::exists(resolvedTarget)) {
            return errEnvelope(QStringLiteral("file_exists"),
                               tr("Целевой файл уже существует, а overwrite=false: %1. Укажите другой путь или overwrite=true (по умолчанию).")
                                   .arg(QDir::toNativeSeparators(resolvedTarget)));
        }
        const QString baseName = QFileInfo(resolvedTarget).fileName().isEmpty()
            ? QStringLiteral("workspace_file") : QFileInfo(resolvedTarget).fileName();
        const QString draftDir = AiCadOfficeEngine::defaultTempDir();
        QDir().mkpath(draftDir);
        const QString draftPath = QDir(draftDir).filePath(
            QStringLiteral("workspace_draft_%1_%2")
                .arg(QUuid::createUuid().toString(QUuid::Id128).left(8), baseName));

        QJsonObject draftArgs = args;
        draftArgs.insert(QStringLiteral("file_path"), draftPath);
        draftArgs.remove(QStringLiteral("output_path"));
        draftArgs.remove(QStringLiteral("_allowed_folders"));
        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        draftCtx.allowLocalExport = true;
        draftCtx.allowTempFiles = true;
        QJsonObject draftRes = mService->executeTool(QStringLiteral("write_workspace_file"), draftArgs, draftCtx);
        if (!draftRes.value(QStringLiteral("ok")).toBool()) {
            return draftRes;
        }
        QJsonObject stageOrigArgs = tc.arguments;
        stageOrigArgs.insert(QStringLiteral("output_path"), rawTarget);
        bool stagedTmp = false;
        tryStageLocalFolderSaveAction(tc.name, stageOrigArgs, draftPath, QString(), draftRes, stagedTmp);

        QJsonObject rObj = draftRes.value(QStringLiteral("result")).toObject();
        rObj.insert(QStringLiteral("file_path"), QDir::toNativeSeparators(draftPath));
        rObj.insert(QStringLiteral("draft_file_path"), QDir::toNativeSeparators(draftPath));
        rObj.insert(QStringLiteral("staged_target_path"), QDir::toNativeSeparators(resolvedTarget));
        rObj.insert(QStringLiteral("note"),
                    tr("Файл «%1» подготовлен во временном черновике. Сохранение в прикреплённую папку (%2) поставлено в План на утверждение; целевая папка пока не изменена.")
                        .arg(baseName, QDir::toNativeSeparators(resolvedTarget)));
        draftRes.insert(QStringLiteral("result"), rObj);
        return draftRes;
    }

    // PlanStaging: execute AutoCAD Core Console strictly inside the isolated temp sandbox
    // (never modifying source DWGs or attached folders) and stage the FINAL produced artifacts
    // (e.g. plotted PDF / DWG / collected files) into AiPlanReviewDialog for human review.
    if (tc.name == QLatin1String("run_autocad_script")) {
        QJsonObject sandboxArgs;
        QString resolvedOut;
        QJsonObject prepErrEnv;
        if (!prepareAutocadScriptPlanArgs(tc.arguments, sandboxArgs, resolvedOut, prepErrEnv)) {
            return prepErrEnv;
        }
        // Unattended scheduled runs never launch AutoCAD Core Console.
        if (!mActiveScheduleRunId.isEmpty()) {
            return declinedToolResult();
        }
        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        draftCtx.allowTempFiles = true;
        QJsonObject runRes = mService->executeTool(tc.name, sandboxArgs, draftCtx);
        if (!runRes.value(QStringLiteral("ok")).toBool(false)) {
            return runRes;
        }
        bool stagedTmp = false;
        stageAutocadScriptPlanResults(tc.arguments, resolvedOut, runRes, stagedTmp);
        return runRes;
    }

    if (tc.name == QLatin1String("propagate_project_changes") &&
        !tc.arguments.value(QStringLiteral("dry_run")).toBool(false)) {
        QJsonObject stageArgs = tc.arguments;
        const QString activeTwinDraft = resolveActiveTwinDraftForArgs(stageArgs);
        if (!activeTwinDraft.isEmpty()) {
            stageArgs.insert(QStringLiteral("file_path"), activeTwinDraft);
            if (!stageArgs.contains(QStringLiteral("project_root")) && !mAttachedLocalFolders.isEmpty()) {
                stageArgs.insert(QStringLiteral("project_root"), mAttachedLocalFolders.first());
            }
        }
        stageArgs.insert(QStringLiteral("stage_only"), true);
        stageArgs.insert(QStringLiteral("apply"), false);
        stageArgs.insert(QStringLiteral("dry_run"), false);

        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        draftCtx.allowTempFiles = true;
        draftCtx.allowManagedLocalCad = true;
        QJsonObject stageRes = mService->executeTool(tc.name, stageArgs, draftCtx);
        if (!stageRes.value(QStringLiteral("ok")).toBool(false)) {
            return stageRes;
        }

        QJsonObject rObj = stageRes.value(QStringLiteral("result")).toObject();
        const int stagedCnt = rObj.value(QStringLiteral("staged_count")).toInt(0);
        if (stagedCnt <= 0) {
            rObj.insert(QStringLiteral("staged_for_review"), false);
            rObj.insert(QStringLiteral("db_modified"), false);
            rObj.insert(QStringLiteral("note"), tr("Устаревшие артефакты для каскадного обновления не обнаружены."));
            stageRes.insert(QStringLiteral("result"), rObj);
            return stageRes;
        }

        QJsonArray compactArts;
        QString firstPreviewPath;
        for (const QJsonValue &sv : rObj.value(QStringLiteral("steps")).toArray()) {
            const QJsonObject so = sv.toObject();
            compactArts.append(QJsonObject{
                {QStringLiteral("logical_id"), so.value(QStringLiteral("logical_id")).toString()},
                {QStringLiteral("path"), so.value(QStringLiteral("path")).toString()},
                {QStringLiteral("action"), so.value(QStringLiteral("action")).toString()},
                {QStringLiteral("status"), so.value(QStringLiteral("status")).toString()}
            });
            if (firstPreviewPath.isEmpty()) {
                const QString sp = so.value(QStringLiteral("staging_path")).toString().trimmed();
                if (!sp.isEmpty()) firstPreviewPath = sp;
            }
        }

        const QString canonTwinPath = rObj.value(QStringLiteral("twin_path")).toString().trimmed().isEmpty()
            ? tc.arguments.value(QStringLiteral("file_path")).toString().trimmed()
            : rObj.value(QStringLiteral("twin_path")).toString().trimmed();

        QJsonObject applyArgs = tc.arguments;
        applyArgs.insert(QStringLiteral("file_path"), canonTwinPath);
        if (!rObj.value(QStringLiteral("project_root")).toString().trimmed().isEmpty() &&
            applyArgs.value(QStringLiteral("project_root")).toString().trimmed().isEmpty()) {
            applyArgs.insert(QStringLiteral("project_root"), rObj.value(QStringLiteral("project_root")).toString());
        }
        applyArgs.insert(QStringLiteral("apply"), true);
        applyArgs.insert(QStringLiteral("stage_only"), false);
        applyArgs.insert(QStringLiteral("dry_run"), false);
        applyArgs.insert(QStringLiteral("_staged_artifacts"), compactArts);
        applyArgs.insert(QStringLiteral("_cascade_summary"),
                         rObj.value(QStringLiteral("cascade_plan")).toObject().value(QStringLiteral("summary")).toString());

        AiStagedAction act;
        act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
        act.toolName = QStringLiteral("propagate_project_changes");
        act.arguments = applyArgs;
        act.previewFilePath = firstPreviewPath;
        act.summary = describeAction(act.toolName, act.arguments);

        int existingIdx = -1;
        for (int i = 0; i < mStagedActions.size(); ++i) {
            if (mStagedActions.at(i).toolName == QLatin1String("propagate_project_changes") &&
                QDir::cleanPath(mStagedActions.at(i).arguments.value(QStringLiteral("file_path")).toString())
                    .compare(QDir::cleanPath(canonTwinPath), Qt::CaseInsensitive) == 0) {
                existingIdx = i;
                break;
            }
        }
        if (existingIdx >= 0) {
            act.id = mStagedActions.at(existingIdx).id;
            mStagedActions[existingIdx] = act;
        } else {
            mStagedActions.append(act);
        }
        updateStagingBar();

        appendSystemNote(tr("<b>Подготовлен пакет каскадного обновления (%1 артефакт., не-IR_* слои сохраняются):</b> ждёт утверждения в Плане.")
                             .arg(stagedCnt));

        rObj.insert(QStringLiteral("staged_for_review"), true);
        rObj.insert(QStringLiteral("staged_id"), act.id);
        rObj.insert(QStringLiteral("batch_steps_count"), stagedCnt);
        rObj.insert(QStringLiteral("db_modified"), false);
        rObj.insert(QStringLiteral("note"), tr("Черновики каскада подготовлены через AiDraftTransaction и поставлены единым пакетом в План на ревью."));
        stageRes.insert(QStringLiteral("result"), rObj);
        return stageRes;
    }

    if (planModeFileEditorTools().contains(tc.name)) {
        QJsonObject localArgs = tc.arguments;
        const bool wantNewVersion = localArgs.value("save_as_new_version").toBool(false);
        const int srcPlotId = localArgs.value("plot_id").toInt(localArgs.value("plot_id_new").toInt(0));
        const int targetProjectId = localArgs.value("target_project_id").toInt(
            localArgs.value("upload_to_project").toBool(false) ? localArgs.value("project_id").toInt(0) : 0);

        stripAllDbUploadArgs(localArgs, /*keepInputProjectId=*/true);
        sanitizeDraftOutputPathsForSandbox(localArgs);

        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        QJsonObject editRes = mService->executeTool(tc.name, localArgs, draftCtx);
        if (!editRes.value("ok").toBool()) {
            return editRes;
        }

        const QJsonObject editObj = editRes.value("result").toObject();
        const bool noEffective = AiEditSelfVerificationGate::hasNoEffectiveChangesOrConflict(
            tc.name, tc.arguments, editObj);
        const QString outPath = noEffective ? QString() : editObj.value("output_path").toString();
        const QString srcDraftPath = tc.arguments.value("file_path").toString().trimmed();
        const int existingChainIdx = !srcDraftPath.isEmpty()
            ? AiTranscriptRenderer::stagedUploadSupersedeIndex(
                  mStagedActions,
                  AiStagedAction{QString(), QStringLiteral("load_document_file"), QJsonObject(), QString(), outPath, {}, true},
                  srcDraftPath, mCurrentTurnStagedActionIds)
            : -1;
        if (!noEffective && !outPath.isEmpty() && ((wantNewVersion && srcPlotId > 0) || targetProjectId > 0 || existingChainIdx >= 0)) {
            QJsonObject uploadArgs = (existingChainIdx >= 0) ? mStagedActions.at(existingChainIdx).arguments : QJsonObject();
            if (wantNewVersion && srcPlotId > 0) {
                uploadArgs.insert("plot_id", srcPlotId);
                for (const QString &k : {"create_new_version", "version_int", "version_ext", "version_comment", "comment"}) {
                    if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
                }
            } else if (targetProjectId > 0) {
                uploadArgs.insert("project_id", targetProjectId);
                for (const QString &k : {"code", "sheet", "stage", "section", "name_top", "name", "notes",
                                         "type_id", "id_type", "tree_leaf_name", "tree_path", "version_int", "version_ext"}) {
                    if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
                }
            }
            const int reqTypeId = uploadArgs.value("plot_id").toInt(0) <= 0
                ? uploadArgs.value("type_id").toInt(uploadArgs.value("id_type").toInt(0))
                : 0;
            QString treePath, treeErr;
            if (reqTypeId > 0 && !AiCadOfficeEngine::validateTreeLeafForProject(uploadArgs.value("project_id").toInt(0), reqTypeId, &treePath, &treeErr)) {
                QJsonObject rObj = editRes.value("result").toObject();
                rObj.insert("staged_for_review", false);
                rObj.insert("db_modified", false);
                rObj.insert("upload_error", treeErr);
                rObj.insert("note", QStringLiteral("Отредактированный файл сохранён локально, но загрузка НЕ поставлена в план: %1. Вызовите list_document_tree_types(project_id=%2), затем load_document_file с верным type_id.")
                                        .arg(treeErr).arg(uploadArgs.value("project_id").toInt(0)));
                editRes.insert("result", rObj);
                return editRes;
            }
            const QString cleanPath = makeCleanStagedFilePath(outPath, uploadArgs);
            uploadArgs.insert("file_path", cleanPath);

            AiStagedAction act;
            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
            act.toolName = "load_document_file";
            act.arguments = uploadArgs;
            act.previewFilePath = cleanPath;
            {
                QList<AiChatImageItem> cImgs;
                QList<AiChatFileCard> cFiles;
                extractToolVisualsAndFiles(tc.name, editRes.value("result").toObject(),
                                           editRes.value("result").toObject().value("_vision_images").toArray(),
                                           sessionMediaDir(), cImgs, cFiles);
                for (const auto &im : cImgs) act.companionImages.append({im.filePath, im.caption});
            }
            act.summary = describeAction(act.toolName, act.arguments);
            act = upsertStagedUploadAction(act, srcDraftPath);

            QJsonObject rObj = editRes.value("result").toObject();
            rObj.insert("staged_for_review", true);
            rObj.insert("staged_id", act.id);
            rObj.insert("db_modified", false);
            rObj.insert("note", QStringLiteral("Отредактированный файл сохранён локально для проверки. Сохранение %1 обновлено в очереди ревью.")
                .arg(AiHostRegistry::identity().storageLabelAcc));
            editRes.insert("result", rObj);
        } else if (!noEffective && !outPath.isEmpty()) {
            bool stagedTmp = false;
            tryStageLocalFolderSaveAction(tc.name, tc.arguments, outPath, srcDraftPath, editRes, stagedTmp);
        }
        return editRes;
    }

    QStringList fileGenerators = planModeHeavyFileGeneratorTools();
    fileGenerators << QStringLiteral("generate_word_from_template") << QStringLiteral("generate_excel_from_template");
    const bool isCad3dCapabilities = (tc.name == QLatin1String("build_cad_3d") &&
                                      tc.arguments.value(QStringLiteral("mode")).toString().trimmed().compare(QLatin1String("capabilities"), Qt::CaseInsensitive) == 0);
    if (fileGenerators.contains(tc.name) && !isCad3dCapabilities) {
        QJsonObject localArgs = tc.arguments;
        const int targetProjectId = localArgs.contains("upload_project_id")
            ? localArgs.value("upload_project_id").toInt(0)
            : (localArgs.value("target_project_id").toInt(0) > 0
                   ? localArgs.value("target_project_id").toInt(0)
                   : localArgs.value("project_id").toInt(0));

        const bool keepInputPid = (tc.name == QStringLiteral("assemble_expertise_booklet") ||
                                   tc.name == QStringLiteral("generate_word_from_template") ||
                                   tc.name == QStringLiteral("generate_excel_from_template"));
        stripAllDbUploadArgs(localArgs, keepInputPid);
        if (tc.name == QLatin1String("build_dwg_from_twin") ||
            tc.name == QLatin1String("build_project_package_from_twin") ||
            tc.name == QLatin1String("project_2d_elevations_and_sections") ||
            tc.name == QLatin1String("build_ifc_from_twin")) {
            const QString activeTwinDraft = resolveActiveTwinDraftForArgs(localArgs);
            if (!activeTwinDraft.isEmpty()) {
                if (tc.name == QLatin1String("build_project_package_from_twin") &&
                    localArgs.contains(QStringLiteral("twin_path"))) {
                    localArgs.insert(QStringLiteral("twin_path"), activeTwinDraft);
                } else {
                    localArgs.insert(QStringLiteral("file_path"), activeTwinDraft);
                }
                if (!localArgs.contains(QStringLiteral("project_root")) && !mAttachedLocalFolders.isEmpty()) {
                    localArgs.insert(QStringLiteral("project_root"), mAttachedLocalFolders.first());
                }
            }
        }
        sanitizeDraftOutputPathsForSandbox(localArgs);
        if (tc.name == QLatin1String("build_project_package_from_twin") ||
            tc.name == QLatin1String("render_ifc_views") ||
            tc.name == QLatin1String("build_cad_3d")) {
            const QString curOutDir = localArgs.value(QStringLiteral("output_dir")).toString().trimmed();
            bool insideAttached = false;
            if (!curOutDir.isEmpty()) {
                const QString curCanon = QDir::cleanPath(QFileInfo(curOutDir).absoluteFilePath());
                for (const QString &af : mAttachedLocalFolders) {
                    const QString afCanon = QDir::cleanPath(QFileInfo(af).absoluteFilePath());
                    if (curCanon.compare(afCanon, Qt::CaseInsensitive) == 0 ||
                        curCanon.startsWith(afCanon + QLatin1Char('/'), Qt::CaseInsensitive)) {
                        insideAttached = true;
                        break;
                    }
                }
            }
            if (curOutDir.isEmpty() || insideAttached) {
                const QString prefix = (tc.name == QLatin1String("render_ifc_views"))
                    ? QStringLiteral("ifc_views_%1")
                    : ((tc.name == QLatin1String("build_cad_3d"))
                           ? QStringLiteral("cad3d_%1")
                           : QStringLiteral("twin_pkg_%1"));
                const QString tempPkgDir = QDir(AiCadOfficeEngine::defaultTempDir())
                    .filePath(prefix.arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));
                QDir().mkpath(tempPkgDir);
                localArgs.insert(QStringLiteral("output_dir"), QDir::toNativeSeparators(tempPkgDir));
                if (tc.name == QLatin1String("build_project_package_from_twin")) {
                    localArgs.insert(QStringLiteral("project_root"), QDir::toNativeSeparators(tempPkgDir));
                }
            }
        }

        AiToolExecutionContext draftCtx = accessCtx;
        draftCtx.forceNoDbUpload = true;
        draftCtx.forceSandboxTempOnly = true;
        QJsonObject genRes = mService->executeTool(tc.name, localArgs, draftCtx);
        if (!genRes.value("ok").toBool()) {
            return genRes;
        }

        const QString outPath = genRes.value("result").toObject().value("output_path").toString();
        if ((tc.name == QLatin1String("build_project_package_from_twin") ||
             tc.name == QLatin1String("render_ifc_views") ||
             tc.name == QLatin1String("build_cad_3d")) &&
            !mAttachedLocalFolders.isEmpty()) {
            bool stagedTmp = false;
            tryStageLocalFolderPackageAction(tc.name, tc.arguments, genRes, stagedTmp);
        } else if (targetProjectId > 0 && !outPath.isEmpty()) {
            QJsonObject uploadArgs;
            uploadArgs.insert("project_id", targetProjectId);
            for (const QString &k : {"code", "sheet", "stage", "section", "name_top", "name", "notes",
                                     "type_id", "id_type", "tree_leaf_name", "tree_path", "version_int", "version_ext"}) {
                if (tc.arguments.contains(k)) uploadArgs.insert(k, tc.arguments.value(k));
            }
            if (tc.arguments.contains("upload_name_top")) uploadArgs.insert("name_top", tc.arguments.value("upload_name_top"));
            if (tc.arguments.contains("upload_name_bottom")) uploadArgs.insert("name_bottom", tc.arguments.value("upload_name_bottom"));
            const QJsonObject gs = tc.arguments.value("gost_sheet").toObject();
            if (!uploadArgs.contains("code") && !gs.value("code").toString().trimmed().isEmpty()) uploadArgs.insert("code", gs.value("code"));
            if (!uploadArgs.contains("name") && !gs.value("name").toString().trimmed().isEmpty()) uploadArgs.insert("name", gs.value("name"));
            if (!uploadArgs.contains("sheet") && !gs.value("sheet").toString().trimmed().isEmpty()) uploadArgs.insert("sheet", gs.value("sheet"));
            const int reqTypeId = uploadArgs.value("type_id").toInt(uploadArgs.value("id_type").toInt(0));
            QString treePath, treeErr;
            if (reqTypeId > 0 && !AiCadOfficeEngine::validateTreeLeafForProject(targetProjectId, reqTypeId, &treePath, &treeErr)) {
                QJsonObject rObj = genRes.value("result").toObject();
                rObj.insert("staged_for_review", false);
                rObj.insert("db_modified", false);
                rObj.insert("upload_error", treeErr);
                rObj.insert("note", QStringLiteral("Файл создан локально, но загрузка НЕ поставлена в план: %1. Вызовите list_document_tree_types(project_id=%2), затем load_document_file(file_path=..., project_id=%2, type_id=...).")
                                        .arg(treeErr).arg(targetProjectId));
                genRes.insert("result", rObj);
                return genRes;
            }
            const QString cleanPath = makeCleanStagedFilePath(outPath, uploadArgs);
            uploadArgs.insert("file_path", cleanPath);

            AiStagedAction act;
            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
            act.toolName = "load_document_file";
            act.arguments = uploadArgs;
            act.previewFilePath = cleanPath;
            {
                QList<AiChatImageItem> cImgs;
                QList<AiChatFileCard> cFiles;
                extractToolVisualsAndFiles(tc.name, genRes.value("result").toObject(),
                                           genRes.value("result").toObject().value("_vision_images").toArray(),
                                           sessionMediaDir(), cImgs, cFiles);
                for (const auto &im : cImgs) act.companionImages.append({im.filePath, im.caption});
            }
            act.summary = describeAction(act.toolName, act.arguments);
            act = upsertStagedUploadAction(act);

            QJsonObject rObj = genRes.value("result").toObject();
            rObj.insert("staged_for_review", true);
            rObj.insert("staged_id", act.id);
            rObj.insert("db_modified", false);
            rObj.insert("note", "Файл создан локально в черновике. Загрузка в проект поставлена в план на ревью.");
            genRes.insert("result", rObj);
        } else if (!outPath.isEmpty()) {
            bool stagedTmp = false;
            tryStageLocalFolderSaveAction(tc.name, tc.arguments, outPath, QString(), genRes, stagedTmp);
        }
        return genRes;
    }

    if (tc.name == "update_project_knowledge") {
        const int pid = tc.arguments.value("project_id").toInt(0);
        const QString newMd = tc.arguments.value("content_md").toString().trimmed();
        const QString mode = tc.arguments.value("mode").toString("append").trimmed().toLower();
        QString previewMd = newMd;
        if (mode != "replace" && pid > 0) {
            const auto existing = AiSessionStore::loadProjectKnowledge(pid);
            if (existing.exists && !existing.contentMd.trimmed().isEmpty()) {
                previewMd = existing.contentMd.trimmed() + "\n\n---\n\n### Новое дополнение (черновик)\n\n" + newMd;
            }
        }
        const QString baseDir = AiCadOfficeEngine::defaultTempDir();
        QDir().mkpath(baseDir);
        const QString previewPath = baseDir + QString("kb_preview_%1_%2.md").arg(pid).arg(QUuid::createUuid().toString(QUuid::Id128).left(6));
        QFile pf(previewPath);
        if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            pf.write(previewMd.toUtf8());
            pf.close();
        }

        AiStagedAction act;
        act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
        act.toolName = tc.name;
        act.arguments = tc.arguments;
        act.previewFilePath = previewPath;
        act.summary = describeAction(tc.name, tc.arguments);
        mStagedActions.append(act);
        updateStagingBar();

        appendSystemNote(tr("<b>Черновик базы знаний проекта #%1 готов:</b> <a href=\"file:///%2\">Открыть предпросмотр</a> (сохранение %3 ждёт утверждения)")
                             .arg(pid)
                             .arg(QString(previewPath).replace('\\', '/').toHtmlEscaped(),
                                  AiHostRegistry::identity().storageLabelLoc));

        return QJsonObject{
            {"ok", true},
            {"result", QJsonObject{
                {"staged_for_review", true},
                {"staged_id", act.id},
                {"db_modified", false},
                {"preview_path", previewPath},
                {"summary", act.summary},
                {"note", "Черновик обновления базы знаний подготовлен и поставлен на проверку инженеру."}
            }}
        };
    }

    if (tc.name == QLatin1String("load_document_file") && tc.arguments.value("plot_id").toInt(0) <= 0) {
        const int pid = tc.arguments.value("project_id").toInt(0);
        const int tid = tc.arguments.value("type_id").toInt(tc.arguments.value("id_type").toInt(0));
        const QString leafHint = !tc.arguments.value("tree_leaf_name").toString().trimmed().isEmpty()
            ? tc.arguments.value("tree_leaf_name").toString().trimmed()
            : tc.arguments.value("tree_path").toString().trimmed();
        if (pid > 0 && tid > 0) {
            QString tp, err;
            if (!AiCadOfficeEngine::validateTreeLeafForProject(pid, tid, &tp, &err)) {
                return QJsonObject{{"ok", false}, {"error", err}};
            }
        } else if (pid > 0 && !leafHint.isEmpty()) {
            int resolvedTid = 0;
            QString tp, err;
            const QString ext = QFileInfo(tc.arguments.value("file_path").toString()).suffix().toLower();
            if (!AiCadOfficeEngine::resolveTreeLeafByNameForProject(pid, leafHint, ext, &resolvedTid, &tp, &err)) {
                return QJsonObject{{"ok", false}, {"error", err}};
            }
        }
    }
    if (tc.name == QLatin1String("update_plot_metadata")) {
        const int plotId = tc.arguments.value("plot_id").toInt(0);
        AiHostDocumentInfo docInfo;
        if (plotId > 0 && AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) {
            const int tid = tc.arguments.value("type_id").toInt(tc.arguments.value("id_type").toInt(0));
            const QString leafHint = !tc.arguments.value("tree_leaf_name").toString().trimmed().isEmpty()
                ? tc.arguments.value("tree_leaf_name").toString().trimmed()
                : tc.arguments.value("tree_path").toString().trimmed();
            if (tid > 0) {
                QString tp, err;
                if (!AiCadOfficeEngine::validateTreeLeafForProject(docInfo.projectId, tid, &tp, &err)) {
                    return QJsonObject{{"ok", false}, {"error", err}};
                }
            } else if (!leafHint.isEmpty()) {
                int resolvedTid = 0;
                QString tp, err;
                if (!AiCadOfficeEngine::resolveTreeLeafByNameForProject(docInfo.projectId, leafHint, docInfo.extension.toLower(), &resolvedTid, &tp, &err)) {
                    return QJsonObject{{"ok", false}, {"error", err}};
                }
            }
        }
    }

    AiStagedAction act;
    act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
    act.toolName = tc.name;
    act.arguments = tc.arguments;
    if (tc.arguments.contains("file_path")) {
        act.previewFilePath = tc.arguments.value("file_path").toString();
    } else if (tc.arguments.contains("tu_file_path")) {
        act.previewFilePath = tc.arguments.value("tu_file_path").toString();
    } else if (tc.arguments.contains("tu_app_file_path")) {
        act.previewFilePath = tc.arguments.value("tu_app_file_path").toString();
    } else if (tc.arguments.contains("initial_history_file_path")) {
        act.previewFilePath = tc.arguments.value("initial_history_file_path").toString();
    }
    act.summary = describeAction(tc.name, tc.arguments);
    if (act.toolName == QLatin1String("load_document_file") ||
        act.toolName == QLatin1String("create_document_version")) {
        if (!act.previewFilePath.isEmpty()) {
            const QString cleanPath = makeCleanStagedFilePath(act.previewFilePath, act.arguments);
            act.previewFilePath = cleanPath;
            act.arguments.insert("file_path", cleanPath);
            act.summary = describeAction(act.toolName, act.arguments);
        }
        act = upsertStagedUploadAction(act);
    } else {
        // S2-02: consolidate repeated host / IAiToolProvider writes targeting the same entity into 1 card
        auto customActionDedupeKey = [](const QString &tName, const QJsonObject &args) -> QString {
            const int pid = args.value(QStringLiteral("plot_id")).toInt(
                args.value(QStringLiteral("doc_id")).toInt(args.value(QStringLiteral("id")).toInt(0)));
            if (pid > 0) {
                return QStringLiteral("%1#plot:%2").arg(tName).arg(pid);
            }
            const QString strId = args.value(QStringLiteral("document_id")).toString(
                args.value(QStringLiteral("entity_id")).toString(
                    args.value(QStringLiteral("target_id")).toString())).trimmed();
            if (!strId.isEmpty()) {
                return QStringLiteral("%1#id:%2").arg(tName, strId.toLower());
            }
            return QString();
        };
        const QString newKey = customActionDedupeKey(act.toolName, act.arguments);
        int existingIdx = -1;
        if (!newKey.isEmpty()) {
            for (int i = 0; i < mStagedActions.size(); ++i) {
                if (customActionDedupeKey(mStagedActions.at(i).toolName, mStagedActions.at(i).arguments) == newKey) {
                    existingIdx = i;
                    break;
                }
            }
        }
        if (existingIdx >= 0) {
            act.id = mStagedActions.at(existingIdx).id;
            mStagedActions[existingIdx] = act;
        } else {
            mStagedActions.append(act);
        }
        updateStagingBar();
    }

    return QJsonObject{
        {"ok", true},
        {"result", QJsonObject{
            {"staged_for_review", true},
            {"staged_id", act.id},
            {"db_modified", false},
            {"summary", act.summary},
            {"note", QStringLiteral("Режим плана: действие добавлено в черновик. %1 ничего не сохранено до утверждения инженером.")
                         .arg(AiHostRegistry::identity().storageLabelAcc)}
        }}
    };
}

void AiChatSessionPane::syncOverlayDraftsToStagedActions()
{
    if (mExecutionMode != AiExecutionMode::PlanStaging) {
        return;
    }
    const QList<AiWorkspaceDraftEntry> consolidated = mWorkspaceOverlay.consolidatedStagedChanges();
    bool changed = false;

    for (const AiWorkspaceDraftEntry &entry : consolidated) {
        const QString targetClean = QDir::cleanPath(entry.logicalTargetPath);
        const QString targetKey = targetClean.toLower();
        QJsonObject args{
            {QStringLiteral("file_path"), entry.sandboxDraftPath},
            {QStringLiteral("target_path"), targetClean},
            {QStringLiteral("source_tool"), entry.sourceToolName},
            {QStringLiteral("initial_source_tool"), entry.initialSourceToolName},
            {QStringLiteral("existed_before"), entry.existedOnDiskBefore},
            {QStringLiteral("original_sha256"), entry.originalDiskSha256},
            {QStringLiteral("original_size_bytes"), static_cast<double>(entry.originalDiskSizeBytes)},
            {QStringLiteral("draft_sha256"), entry.sha256},
            {QStringLiteral("draft_size_bytes"), static_cast<double>(entry.sizeBytes)},
            {QStringLiteral("revision_count"), entry.revision},
            {QStringLiteral("tool_history"), QJsonArray::fromStringList(entry.toolHistory)}
        };

        const QString fileName = QFileInfo(targetClean).fileName();
        QString summary = entry.existedOnDiskBefore
            ? tr("Обновить локальный файл %1").arg(fileName)
            : tr("Создать локальный файл %1").arg(fileName);
        if (entry.revision > 1) {
            summary += tr(" (%1 правок за ход)").arg(entry.revision);
        }

        int existingIdx = -1;
        for (int i = 0; i < mStagedActions.size(); ++i) {
            const AiStagedAction &ex = mStagedActions.at(i);
            if (ex.toolName == QLatin1String("save_local_file") &&
                QDir::cleanPath(ex.arguments.value(QStringLiteral("target_path")).toString()).toLower() == targetKey) {
                existingIdx = i;
                break;
            }
        }

        if (existingIdx >= 0) {
            AiStagedAction &ex = mStagedActions[existingIdx];
            if (ex.arguments != args || ex.previewFilePath != entry.sandboxDraftPath || ex.summary != summary) {
                ex.arguments = args;
                ex.previewFilePath = entry.sandboxDraftPath;
                ex.summary = summary;
                changed = true;
            }
        } else {
            AiStagedAction act;
            act.id = QUuid::createUuid().toString(QUuid::Id128).left(8);
            act.toolName = QStringLiteral("save_local_file");
            act.arguments = args;
            act.previewFilePath = entry.sandboxDraftPath;
            act.summary = summary;
            mStagedActions.append(act);
            mCurrentTurnStagedActionIds.insert(act.id);
            changed = true;
        }
    }

    if (changed) {
        updateStagingBar();
    }
}

void AiChatSessionPane::onReviewPlanClicked()
{
    if (mStagedActions.isEmpty()) return;

    const QList<AiStagedAction> beforeActions = mStagedActions;
    AiPlanReviewDialog dlg(&mStagedActions, isDarkTheme(), this, mService);
    connect(&dlg, &AiPlanReviewDialog::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
    dlg.exec();

    if (dlg.listModified()) {
        updateStagingBar();
    }
    if (dlg.outcome() == AiPlanReviewDialog::Outcome::DiscardAll) {
        QStringList discarded;
        for (const auto &a : beforeActions) discarded << a.summary;
        mStagedActions.clear();
        mActiveDwgDraftByPlotId.clear();
        mActiveTwinDraftByTargetPath.clear();
        mWorkspaceOverlay.discardAll();
        mReadToolCache.clear();
        updateStagingBar();
        refreshStageProgressFromWorkspace();
        if (mQualityObserver) mQualityObserver->onPlanDiscarded();
        mPendingPlanEvents.append(AiTranscriptRenderer::formatPlanDiscardContextNote(discarded, mStagedActions, true));
        appendSystemNote(tr("План изменений отклонён. Изменения %1 не сохранялись.")
                             .arg(AiHostRegistry::identity().storageLabelAcc));
        saveCurrentSession();
    } else if (dlg.outcome() == AiPlanReviewDialog::Outcome::ApproveSelected) {
        applyStagedActions(dlg.selectedIndices());
    } else if (dlg.outcome() == AiPlanReviewDialog::Outcome::RequestRevision) {
        QStringList lines;
        lines << tr("По ревью черновика плана нужна доработка (изменения пока не сохранены %1):")
                     .arg(AiHostRegistry::identity().storageLabelLoc);
        if (!dlg.uncheckedIndices().isEmpty()) {
            lines << tr("Пункты плана, с которых снята галочка (требуют правки/замены):");
            for (int idx : dlg.uncheckedIndices()) {
                if (idx >= 0 && idx < mStagedActions.size()) {
                    lines << QStringLiteral("- #%1: %2").arg(idx + 1).arg(mStagedActions[idx].summary);
                }
            }
        }
        if (!dlg.revisionFeedback().isEmpty()) {
            lines << tr("Замечание инженера: %1").arg(dlg.revisionFeedback());
        }
        if (mInputEdit) {
            mInputEdit->setPlainText(lines.join(QLatin1Char('\n')));
            if (!mBusy) {
                onSendClicked();
            }
        }
    } else if (dlg.listModified()) {
        QSet<QString> remainingIds;
        for (const auto &a : mStagedActions) remainingIds.insert(a.id);
        QStringList removed;
        for (const auto &a : beforeActions) {
            if (!remainingIds.contains(a.id)) {
                removed << a.summary;
                if (a.toolName == QLatin1String("load_document_file")) {
                    const int pid = a.arguments.value(QStringLiteral("plot_id")).toInt(0);
                    if (pid > 0) mActiveDwgDraftByPlotId.remove(pid);
                } else if (a.toolName == QLatin1String("save_local_file")) {
                    const QString tgt = a.arguments.value(QStringLiteral("target_path")).toString().trimmed();
                    if (!tgt.isEmpty()) mWorkspaceOverlay.discardTarget(tgt);
                }
            }
        }
        if (!removed.isEmpty()) {
            mReadToolCache.clear();
            mPendingPlanEvents.append(AiTranscriptRenderer::formatPlanDiscardContextNote(removed, mStagedActions, false));
            saveCurrentSession();
        }
    }
}

void AiChatSessionPane::onApproveAllStagedClicked()
{
    if (mStagedActions.isEmpty()) return;
    const auto ans = QMessageBox::question(
        this,
        tr("Утверждение плана изменений"),
        tr("Сохранить все %1 запланированных изменений (%2)?")
            .arg(mStagedActions.size())
            .arg(AiHostRegistry::identity().storageLabelLoc),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ans != QMessageBox::Yes) return;

    QList<int> all;
    for (int i = 0; i < mStagedActions.size(); ++i) all.append(i);
    applyStagedActions(all);
}

void AiChatSessionPane::onDiscardPlanClicked()
{
    if (mStagedActions.isEmpty()) return;
    QStringList discarded;
    for (const auto &a : mStagedActions) discarded << a.summary;
    mStagedActions.clear();
    mActiveDwgDraftByPlotId.clear();
    mActiveTwinDraftByTargetPath.clear();
    mWorkspaceOverlay.discardAll();
    mReadToolCache.clear();
    updateStagingBar();
    refreshStageProgressFromWorkspace();
    if (mQualityObserver) mQualityObserver->onPlanDiscarded();
    mPendingPlanEvents.append(AiTranscriptRenderer::formatPlanDiscardContextNote(discarded, mStagedActions, true));
    appendSystemNote(tr("Черновик плана очищен. Изменения %1 не сохранялись.")
                         .arg(AiHostRegistry::identity().storageLabelAcc));
    saveCurrentSession();
}

QString AiChatSessionPane::resolveLocalToolFilePath(const QString &rawPath) const
{
    const QString trimmed = rawPath.trimmed();
    if (trimmed.isEmpty()) return {};
    const QFileInfo fi(trimmed);
    if (fi.isAbsolute()) {
        return QDir::cleanPath(fi.absoluteFilePath());
    }
    if (!mAttachedLocalFolders.isEmpty()) {
        return QDir::cleanPath(QDir(mAttachedLocalFolders.first()).filePath(trimmed));
    }
    return QDir::cleanPath(fi.absoluteFilePath());
}

void AiChatSessionPane::updateUndoTurnBarUi()
{
    if (!mBusy) mLastTurnFileJournal.recordTurnFinished(); // also after a cancelled tool
    if (!mUndoTurnBar || !mUndoTurnLabel || !mUndoTurnFilesBtn) return;
    const bool show = !stagesLocalFolderWrites() && mLastTurnFileJournal.hasRollbackableChanges();
    mUndoTurnBar->setVisible(show);
    mUndoTurnFilesBtn->setVisible(show);
    if (show) {
        const int cnt = mLastTurnFileJournal.changedFileCount();
        mUndoTurnLabel->setText(tr("За последний ход изменено/создано файлов: %1").arg(cnt));
        mUndoTurnFilesBtn->setEnabled(!mBusy);
    }
}

bool AiChatSessionPane::undoLastTurnFileChanges(QString *summaryOut)
{
    if (!mLastTurnFileJournal.hasRollbackableChanges()) {
        if (summaryOut) *summaryOut = tr("Нет изменений файлов последнего хода для отката.");
        updateUndoTurnBarUi();
        return false;
    }

    QStringList restored, deleted;
    QString err;
    const bool ok = mLastTurnFileJournal.rollbackAll(restored, deleted, &err);
    updateUndoTurnBarUi();

    QStringList parts;
    if (!restored.isEmpty()) {
        QStringList names;
        for (const QString &p : restored) names << QFileInfo(p).fileName();
        parts << tr("восстановлены: %1").arg(names.join(QStringLiteral(", ")));
    }
    if (!deleted.isEmpty()) {
        QStringList names;
        for (const QString &p : deleted) names << QFileInfo(p).fileName();
        parts << tr("удалены новые: %1").arg(names.join(QStringLiteral(", ")));
    }
    if (!ok) parts << tr("не отменено: %1").arg(err);
    const QString summary =
        (ok ? tr("↶ Откат последних изменений файлов выполнен (%1).")
            : restored.isEmpty() && deleted.isEmpty() ? tr("Откат последних изменений файлов не выполнен (%1).")
                                                      : tr("↶ Откат последних изменений файлов выполнен частично (%1)."))
            .arg(parts.isEmpty() ? tr("без изменений") : parts.join(QStringLiteral("; ")));
    if (summaryOut) *summaryOut = summary;

    // Inform both the engineer (chat UI) and the LLM (conversation history) about the rollback
    appendSystemNote(summary.toHtmlEscaped(), !ok);
    mMessages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("system")},
        {QStringLiteral("content"),
         QStringLiteral("[Система: Пользователь откатил последние изменения файлов хода — %1. "
                        "Учитывай это состояние файлов в следующих шагах.]")
             .arg(parts.join(QStringLiteral("; ")))}
    });
    if (ok && mQualityObserver) {
        mQualityObserver->onTurnUndone();
    }
    mReadToolCache.clear();
    notifySessionFilesChanged();
    saveCurrentSession();
    return ok;
}

void AiChatSessionPane::onUndoLastTurnFilesClicked()
{
    undoLastTurnFileChanges(nullptr);
}

void AiChatSessionPane::applyStagedActions(const QList<int> &indices)
{
    if (!mService || mApplyingPlan) return;
    QList<int> valid;
    for (int idx : indices) {
        if (idx >= 0 && idx < mStagedActions.size()) valid.append(idx);
    }
    if (valid.isEmpty()) return;

    mApplyingPlan = true;
    mPlanApplyQueue = valid;
    mPlanApplyTotal = valid.size();
    mPlanApplyDone = 0;
    mPlanApplyOk = 0;
    mPlanApplyFail = 0;
    mPlanApplySucceededSet.clear();
    mPlanApplyOutcomes.clear();
    updateStagingBar();
    QTimer::singleShot(0, this, &AiChatSessionPane::processNextStagedAction);
}

void AiChatSessionPane::processNextStagedAction()
{
    if (!mApplyingPlan || !mService) return;
    if (mPlanApplyQueue.isEmpty()) {
        finalizePlanApply();
        return;
    }

    const int idx = mPlanApplyQueue.takeFirst();
    if (idx < 0 || idx >= mStagedActions.size()) {
        QTimer::singleShot(0, this, &AiChatSessionPane::processNextStagedAction);
        return;
    }
    const AiStagedAction act = mStagedActions[idx];
    if (mStagingLabel) {
        mStagingLabel->setText(tr("⏳ Сохранение %1 (%2/%3): %4")
                                   .arg(AiHostRegistry::identity().storageLabelLoc)
                                   .arg(mPlanApplyDone + 1)
                                   .arg(mPlanApplyTotal)
                                   .arg(act.summary.left(90)));
    }

    const AiToolExecutionContext approvedCtx = AiToolExecutionContext::makeApprovedPlanAction(
        mAttachedLocalFolders,
        mPrivacyConfig.allowedPolicy != AiAllowedCloudPolicy::LocalOnly);

    if (act.toolName == QLatin1String("save_local_file")) {
        const QString srcPath = act.arguments.value(QStringLiteral("file_path")).toString();
        const QString targetPath = act.arguments.value(QStringLiteral("target_path")).toString();
        QString saveErr;
        const bool ok = mWorkspaceOverlay.hasDraft(targetPath)
            ? mWorkspaceOverlay.applyTargetToDisk(targetPath, &saveErr)
            : executeLocalFileSaveAction(srcPath, targetPath, mAttachedLocalFolders, &saveErr);
        QJsonObject res;
        res.insert(QStringLiteral("ok"), ok);
        if (ok) {
            res.insert(QStringLiteral("result"), QJsonObject{
                {QStringLiteral("saved"), true},
                {QStringLiteral("source_path"), srcPath},
                {QStringLiteral("target_path"), targetPath}
            });
        } else {
            res.insert(QStringLiteral("error"), saveErr);
        }
        finishStagedActionStep(idx, act, res);
        return;
    }

    // Run heavy background-safe tools off the GUI thread so the application stays responsive!
    if (AiAgentService::isHeavyBackgroundTool(act.toolName)) {
        AiBackgroundToolTask task;
        QString prepErr;
        AiToolAccessDecision prepDec;
        if (!mService->prepareBackgroundTool(act.toolName, act.arguments, approvedCtx, task, &prepErr, &prepDec)) {
            finishStagedActionStep(idx, act, !prepDec.allowed && !prepDec.denialCode.isEmpty()
                                                 ? AiToolAccessPolicy::makeDeniedResponse(prepDec)
                                                 : QJsonObject{{"ok", false}, {"error", prepErr}});
            return;
        }
        QPointer<AiChatSessionPane> guard(this);
        QThread *worker = QThread::create([guard, idx, act, task]() {
#ifdef Q_OS_WIN
            const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
#endif
            const QJsonObject rawRes = AiAgentService::executeBackgroundTool(task.toolName, task.workerArgs);
#ifdef Q_OS_WIN
            if (SUCCEEDED(comHr)) CoUninitialize();
#endif
            QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, idx, act, task, rawRes]() {
                if (!guard || !guard->mService) {
                    for (const QString &tmp : task.tempFilesToCleanup) {
                        if (!tmp.isEmpty() && QFileInfo::exists(tmp)) QFile::remove(tmp);
                    }
                    return;
                }
                const QJsonObject finalRes = guard->mService->finalizeBackgroundTool(task, rawRes);
                guard->finishStagedActionStep(idx, act, finalRes);
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
        return;
    }

    // GUI/DB-thread tools execute one per event-loop turn so Qt paints progress smoothly between steps
    const QJsonObject res = mService->executeTool(act.toolName, act.arguments, approvedCtx);
    finishStagedActionStep(idx, act, res);
}

void AiChatSessionPane::finishStagedActionStep(int idx, const AiStagedAction &act, const QJsonObject &res)
{
    if (!mApplyingPlan) return;
    mPlanApplyDone++;
    AiExecutedPlanOutcome out;
    out.stagedId = act.id;
    out.toolName = act.toolName;
    out.summary = act.summary;
    out.ok = res.value("ok").toBool();
    if (out.ok) {
        mPlanApplyOk++;
        mPlanApplySucceededSet.insert(idx);
        if (act.toolName == QLatin1String("load_document_file")) {
            const int appliedPid = act.arguments.value(QStringLiteral("plot_id")).toInt(0);
            if (appliedPid > 0) mActiveDwgDraftByPlotId.remove(appliedPid);
        } else if (act.toolName == QLatin1String("save_local_file")) {
            const QString tgt = act.arguments.value(QStringLiteral("target_path")).toString().trimmed();
            if (!tgt.isEmpty()) {
                mWorkspaceOverlay.discardTarget(tgt);
                replaceDraftBySavedFile(act.arguments.value(QStringLiteral("file_path")).toString(), tgt);
            }
            if (tgt.endsWith(QLatin1String(".json"), Qt::CaseInsensitive)) {
                mActiveTwinDraftByTargetPath.clear();
                mInjectedFolderTwinSig.clear();
                mAttachedFolderTwinStatus.clear();
                refreshStageProgressFromWorkspace();
            }
        } else if (act.toolName == QLatin1String("propagate_project_changes")) {
            mInjectedFolderTwinSig.clear();
            mAttachedFolderTwinStatus.clear();
            refreshStageProgressFromWorkspace();
        }
        out.resultObj = res.value("result").toObject();
        const int savedPlotId = out.resultObj.value("new_plot_id").toInt(
            out.resultObj.value("updated_plot_id").toInt(out.resultObj.value("plot_id").toInt(0)));
        const QString savedTreePath = !out.resultObj.value("tree_path").toString().trimmed().isEmpty()
            ? out.resultObj.value("tree_path").toString().trimmed()
            : out.resultObj.value("new_tree_path").toString().trimmed();
        QString extraHtml;
        if (savedPlotId > 0) {
            extraHtml += tr(" · <a href=\"vproject://plot/%1\">Документ #%1</a>").arg(savedPlotId);
        }
        if (!savedTreePath.isEmpty()) {
            extraHtml += tr(" · ветка «%1»").arg(savedTreePath.toHtmlEscaped());
        }
        appendSystemNote(tr("<b>Сохранено %1:</b> %2 → Готово%3")
                             .arg(AiHostRegistry::identity().storageLabelLoc,
                                  act.summary.toHtmlEscaped(), extraHtml));
    } else {
        mPlanApplyFail++;
        out.error = res.value("error").toString();
        appendSystemNote(tr("<b>Ошибка сохранения:</b> %1 → %2")
                             .arg(act.summary.toHtmlEscaped(), out.error.toHtmlEscaped()),
                         true);
    }
    mPlanApplyOutcomes.append(out);

    QTimer::singleShot(0, this, &AiChatSessionPane::processNextStagedAction);
}

void AiChatSessionPane::replaceDraftBySavedFile(const QString &draftPath, const QString &savedPath)
{
    const QFileInfo saved(savedPath);
    if (draftPath.trimmed().isEmpty() || !saved.isFile()) return;
    const QString draft = QDir::cleanPath(draftPath);
    const auto update = [&](QList<AiChatFileCard> &cards) {
        for (AiChatFileCard &fc : cards) {
            if (QDir::cleanPath(fc.filePath).compare(draft, Qt::CaseInsensitive) != 0) continue;
            fc.filePath = QDir::toNativeSeparators(saved.absoluteFilePath());
            fc.label.clear();
            fc.sizeBytes = saved.size();
        }
    };
    update(mTurnFinalFiles);
    for (AiTranscriptEntry &e : mTranscript) update(e.files);
    for (auto &log : mToolLogs) update(log.files);
}

void AiChatSessionPane::finalizePlanApply()
{
    mApplyingPlan = false;
    QList<AiStagedAction> remaining;
    for (int i = 0; i < mStagedActions.size(); ++i) {
        if (!mPlanApplySucceededSet.contains(i)) {
            remaining.append(mStagedActions[i]);
        }
    }
    mStagedActions = remaining;
    updateStagingBar();

    if (mPlanApplyOk > 0) {
        if (mQualityObserver) mQualityObserver->onPlanApproved();
        rerenderTranscript();
        updateDeliverablesBar();
        notifySessionFilesChanged();
        // Invalidate read-tool cache so follow-up queries see the freshly saved documents/metadata/branches!
        mReadToolCache.clear();
        if (!mAttachedLocalFolders.isEmpty()) {
            checkAttachedFolderTwinSync(false);
        }
    }
    if (!mPlanApplyOutcomes.isEmpty()) {
        mPendingPlanEvents.append(AiTranscriptRenderer::formatPlanExecutionContextNote(mPlanApplyOutcomes, mStagedActions));
    }

    appendSystemNote(tr("<b>Итог сохранения (%1):</b> успешно: %2, ошибок: %3.")
                         .arg(AiHostRegistry::identity().storageLabelLoc)
                         .arg(mPlanApplyOk).arg(mPlanApplyFail),
                     mPlanApplyFail > 0);
    mPlanApplySucceededSet.clear();
    mPlanApplyOutcomes.clear();
    saveCurrentSession();
}

QString AiChatSessionPane::makeCleanStagedFilePath(const QString &rawPath, const QJsonObject &uploadArgs)
{
    const QFileInfo fi(rawPath);
    if (!fi.exists() || !fi.isFile()) return rawPath;

    const QString ext = fi.suffix().toLower();
    QString desired = uploadArgs.value("code").toString().trimmed();
    const QString sheet = uploadArgs.value("sheet").toString().trimmed();
    if (!desired.isEmpty() && !sheet.isEmpty() && !desired.contains(sheet, Qt::CaseInsensitive)) {
        desired += QStringLiteral("_л%1").arg(sheet);
    }
    if (desired.isEmpty()) desired = uploadArgs.value("name").toString().trimmed();
    if (desired.isEmpty()) desired = uploadArgs.value("name_top").toString().trimmed();

    static const QRegularExpression tempUglyRe(QStringLiteral(R"((?:^_+|[0-9a-fA-F]{6,10}$|_geom_|_edited_|^ai_drawing_))"));
    if (desired.isEmpty()) {
        if (!tempUglyRe.match(fi.completeBaseName()).hasMatch()) {
            return rawPath;
        }
        desired = (ext == QLatin1String("dwg") || ext == QLatin1String("dxf"))
            ? QStringLiteral("Чертеж")
            : (ext == QLatin1String("docx") ? QStringLiteral("Документ")
               : (ext == QLatin1String("xlsx") ? QStringLiteral("Таблица") : QStringLiteral("Файл")));
    }

    desired.replace(QRegularExpression(QStringLiteral("[^\\p{L}\\p{N}_.-]")), QStringLiteral("_"));
    while (desired.contains(QStringLiteral("__"))) desired.replace(QStringLiteral("__"), QStringLiteral("_"));
    while (desired.startsWith(QChar('_')) || desired.startsWith(QChar('.'))) desired.remove(0, 1);
    while (desired.endsWith(QChar('_')) || desired.endsWith(QChar('.'))) desired.chop(1);
    if (desired.size() > 64) desired = desired.left(64);
    if (desired.isEmpty()) return rawPath;

    const QString targetName = ext.isEmpty() ? desired : QStringLiteral("%1.%2").arg(desired, ext);
    if (fi.fileName().compare(targetName, Qt::CaseInsensitive) == 0) {
        return rawPath;
    }

    const QString stagedDir = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                                  .filePath(AiHostRegistry::identity().appDataSubdir + QStringLiteral("/staged/%1")
                                                .arg(QUuid::createUuid().toString(QUuid::Id128).left(8)));
    QDir().mkpath(stagedDir);
    const QString cleanPath = QDir(stagedDir).filePath(targetName);
    QFile::remove(cleanPath);
    if (QFile::copy(fi.absoluteFilePath(), cleanPath)) {
        return QDir::toNativeSeparators(cleanPath);
    }
    return rawPath;
}

AiStagedAction AiChatSessionPane::upsertStagedUploadAction(AiStagedAction act, const QString &sourceDraftPath)
{
    int dupIdx = -1;
    if (act.toolName == QLatin1String("save_local_file")) {
        const QString newTarget = QDir::cleanPath(act.arguments.value(QStringLiteral("target_path")).toString().trimmed());
        const QString srcClean = QDir::cleanPath(sourceDraftPath.trimmed());
        for (int i = 0; i < mStagedActions.size(); ++i) {
            const AiStagedAction &existing = mStagedActions.at(i);
            if (existing.toolName != QLatin1String("save_local_file")) {
                continue;
            }
            const QString exTarget = QDir::cleanPath(existing.arguments.value(QStringLiteral("target_path")).toString().trimmed());
            const QString exSrc = QDir::cleanPath(existing.arguments.value(QStringLiteral("file_path")).toString().trimmed());
            if ((!newTarget.isEmpty() && exTarget.compare(newTarget, Qt::CaseInsensitive) == 0) ||
                (!srcClean.isEmpty() && exSrc.compare(srcClean, Qt::CaseInsensitive) == 0)) {
                dupIdx = i;
                break;
            }
        }
    } else {
        dupIdx = AiTranscriptRenderer::stagedUploadSupersedeIndex(
            mStagedActions, act, sourceDraftPath, mCurrentTurnStagedActionIds);
    }
    if (dupIdx >= 0 && dupIdx < mStagedActions.size()) {
        act.id = mStagedActions.at(dupIdx).id;
        act.selected = mStagedActions.at(dupIdx).selected;
        if (act.companionImages.isEmpty()) {
            act.companionImages = mStagedActions.at(dupIdx).companionImages;
        }
        mStagedActions[dupIdx] = act;
    } else {
        mStagedActions.append(act);
    }
    mCurrentTurnStagedActionIds.insert(act.id);
    updateStagingBar();
    return act;
}
