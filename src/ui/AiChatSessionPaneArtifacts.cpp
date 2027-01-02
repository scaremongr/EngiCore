#include "AiChatSessionPane.h"
#include "AiChatSessionPaneInternal.h"
#include "AiQualityObserver.h"
#include "AiDialogTheme.h"
#include "runtime/AiAgentRunner.h"
#include "runtime/AiContextBudgetManager.h"
#include "runtime/AiSpecialistDelegator.h"
#include "AiAgentService.h"
#include "AiAgentTelemetryBar.h"
#include "AiArtifactPreviewPane.h"
#include "AiPromptLibraryDialog.h"
#include "AiRuntimeTelemetry.h"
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
#include <QFontDatabase>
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
#include <QSplitter>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOptionComboBox>
#include <QTabWidget>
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

using namespace AiChatPaneInternal;

QStringList AiChatSessionPane::extractLocalFilesFromMime(const QMimeData *mime)
{
    QStringList files;
    if (!mime || !mime->hasUrls()) return files;
    for (const QUrl &u : mime->urls()) {
        if (!u.isLocalFile()) continue;
        const QString p = u.toLocalFile();
        const QFileInfo fi(p);
        if (fi.exists() && fi.isFile()) {
            const QString norm = QDir::cleanPath(fi.absoluteFilePath());
            if (!files.contains(norm, Qt::CaseInsensitive)) {
                files.append(norm);
            }
        }
    }
    return files;
}

QStringList AiChatSessionPane::extractLocalFoldersFromMime(const QMimeData *mime)
{
    QStringList folders;
    if (!mime || !mime->hasUrls()) return folders;
    for (const QUrl &u : mime->urls()) {
        if (!u.isLocalFile()) continue;
        const QString p = u.toLocalFile();
        const QFileInfo fi(p);
        if (fi.exists() && fi.isDir()) {
            const QString norm = QDir::cleanPath(fi.absoluteFilePath());
            if (!folders.contains(norm, Qt::CaseInsensitive)) {
                folders.append(norm);
            }
        }
    }
    return folders;
}

void AiChatSessionPane::attachLocalPaths(const QStringList &paths)
{
    QStringList files, folders;
    for (const QString &p : paths) {
        const QFileInfo fi(p);
        if (!fi.exists()) continue;
        if (fi.isDir()) folders.append(fi.absoluteFilePath());
        else if (fi.isFile()) files.append(fi.absoluteFilePath());
    }
    if (!folders.isEmpty()) attachLocalFolders(folders);
    if (!files.isEmpty()) attachLocalFiles(files);
}

void AiChatSessionPane::attachDocuments(const QList<QPair<int, QString>> &docs, bool startReview)
{
    int added = 0;
    for (const auto &d : docs) {
        if (d.first <= 0) continue;
        bool exists = false;
        for (const auto &existing : mAttachedDocs) {
            if (existing.plotId == d.first) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            mAttachedDocs.append(AiAttachedDoc{d.first, d.second.isEmpty() ? tr("Документ #%1").arg(d.first) : d.second});
            added++;
        }
    }
    if (added > 0) {
        mAttachBarCollapsed = false;
    }
    updateAttachmentsBar();

    if (added > 0 && !startReview) {
        appendSystemNote(tr("К контексту чата прикреплено документов: <b>%1</b> (всего: %2). "
                            "Можно задать вопрос по ним или выбрать действие в меню «⚡ Действия ▾».")
                             .arg(added)
                             .arg(mAttachedDocs.size()));
    }
    if (startReview && !mAttachedDocs.isEmpty()) {
        onReviewAttachedDocsClicked();
    }
}

void AiChatSessionPane::attachLocalFiles(const QStringList &filePaths)
{
    int added = 0;
    QStringList addedNames;
    for (const QString &rawPath : filePaths) {
        const QFileInfo fi(rawPath);
        if (!fi.exists() || !fi.isFile()) continue;
        const QString norm = QDir::cleanPath(fi.absoluteFilePath());
        if (!mAttachedLocalFiles.contains(norm, Qt::CaseInsensitive)) {
            mAttachedLocalFiles.append(norm);
            addedNames.append(fi.fileName().toHtmlEscaped());
            added++;
        }
    }
    if (added > 0) {
        mAttachBarCollapsed = false;
    }
    updateAttachmentsBar();
    raise();
    show();

    if (added > 0) {
        if (mBusy) {
            for (const QString &rawPath : filePaths) {
                const QFileInfo fi(rawPath);
                if (!fi.exists() || !fi.isFile()) continue;
                const QString norm = QDir::cleanPath(fi.absoluteFilePath());
                mPendingMidRunContextNotices.append(
                    QStringLiteral("Пользователь прикрепил локальный файл: %1").arg(QDir::toNativeSeparators(norm)));
            }
        }
        appendSystemNote(tr("Прикреплено локальных файлов: <b>%1</b> (%2). "
                            "Напишите задачу (например, «создай запись в корреспонденции по этому скану» или «проверь чертёж») "
                            "или нажмите кнопку «В корресп.» или меню «⚡ Действия ▾».")
                             .arg(added)
                             .arg(addedNames.join(", ")));
    }
}

void AiChatSessionPane::attachLocalFolders(const QStringList &folderPaths)
{
    int added = 0;
    QStringList addedDescs;
    for (const QString &rawPath : folderPaths) {
        const QFileInfo fi(rawPath);
        if (!fi.exists() || !fi.isDir()) continue;
        QString norm = fi.canonicalFilePath();
        if (norm.isEmpty()) norm = fi.absoluteFilePath();
        norm = QDir::cleanPath(norm);
        if (!mAttachedLocalFolders.contains(norm, Qt::CaseInsensitive)) {
            mAttachedLocalFolders.append(norm);
            const QJsonObject sum = AiAgentService::inspectAttachedFolderSummary(norm, 6);
            const int cnt = sum.value(QStringLiteral("total_files")).toInt(0);
            const bool capped = sum.value(QStringLiteral("scan_capped")).toBool(false);
            QString twinDesc;
            QString twinPath;
            bool twinInSync = false;
            QString twinStatus;
            QString twinErr;
            const QString twinBlock = buildAttachedFolderTwinDigestBlock(
                norm, 1600, &twinPath, &twinInSync, &twinStatus, nullptr, &twinErr);
            if (!twinBlock.isEmpty()) {
                mAttachedFolderTwinStatus.insert(norm, twinStatus);
                mAttachedFolderTwinInSync.insert(norm, twinInSync);
                if (!twinPath.isEmpty()) mAttachedFolderTwinPath.insert(norm, twinPath);
                twinDesc = QStringLiteral(" · 🧩 Project Twin: <b>%1</b>").arg(twinStatus.toHtmlEscaped());
            } else if (!twinErr.isEmpty()) {
                mAttachedFolderTwinStatus.insert(norm, tr("Ошибка чтения: %1").arg(twinErr));
                mAttachedFolderTwinInSync.insert(norm, false);
                if (!twinPath.isEmpty()) mAttachedFolderTwinPath.insert(norm, twinPath);
                twinDesc = QStringLiteral(" · ⚠️ Project Twin: ошибка чтения");
            } else {
                mAttachedFolderTwinStatus.remove(norm);
                mAttachedFolderTwinInSync.remove(norm);
                mAttachedFolderTwinPath.remove(norm);
            }
            addedDescs.append(QStringLiteral("<b>📁 %1</b> (%2%3 файлов)%4")
                                  .arg(fi.fileName().toHtmlEscaped())
                                  .arg(cnt)
                                  .arg(capped ? QStringLiteral("+") : QString(), twinDesc));
            added++;
        }
    }
    if (added > 0) {
        mAttachBarCollapsed = false;
    }
    updateAttachmentsBar();
    raise();
    show();

    if (added > 0) {
        mSessionDirty = true;
        if (mBusy) {
            for (const QString &rawPath : folderPaths) {
                const QFileInfo fi(rawPath);
                if (!fi.exists() || !fi.isDir()) continue;
                QString norm = fi.canonicalFilePath();
                if (norm.isEmpty()) norm = fi.absoluteFilePath();
                norm = QDir::cleanPath(norm);
                mPendingMidRunContextNotices.append(
                    QStringLiteral("Пользователь прикрепил локальную папку проекта: %1 — чтение (list_attached_folder) и сохранение результатов в неё теперь доступны.")
                        .arg(QDir::toNativeSeparators(norm)));
            }
        }
        const bool hasHostDms = AiHostRegistry::hasCustomHost() && AiHostRegistry::host()->hasHostDomainGuide();
        const QString planHint = hasHostDms
            ? tr("чтение, выгрузка из базы и сохранение результатов сразу в папку с откатом за ход; в Режиме плана на утверждение ставятся изменения в базе")
            : (stagesLocalFolderWrites()
                   ? tr("чтение и сохранение результатов; в Режиме плана изменения сначала собираются на утверждение")
                   : tr("чтение и сохранение результатов сразу в папку с откатом за ход"));
        appendSystemNote(tr("Прикреплено локальных папок: <b>%1</b> (%2). "
                            "ИИ-инженер получил безопасный доступ строго внутри указанной папки (%3). "
                            "Напишите задачу (например, «переработай документы из папки и загрузи в проект …») или выберите действие в «⚡ Действия ▾».")
                             .arg(added)
                             .arg(addedDescs.join(QStringLiteral(", ")), planHint));
    }
}

void AiChatSessionPane::setAttachBarCollapsed(bool collapsed)
{
    mAttachBarCollapsed = collapsed;
    if (mAttachCollapseBtn) {
        mAttachCollapseBtn->setText(collapsed ? QStringLiteral("▸") : QStringLiteral("▾"));
        mAttachCollapseBtn->setToolTip(collapsed
                                           ? tr("Развернуть панель прикреплённых файлов и папок")
                                           : tr("Свернуть панель прикреплённых файлов и папок"));
    }
    if (mAttachBodyWidget) {
        mAttachBodyWidget->setVisible(!collapsed);
    }
    if (mAttachActionsBtn) {
        mAttachActionsBtn->setVisible(!collapsed);
    }
    if (mRegisterCorrBtn) {
        mRegisterCorrBtn->setVisible(!collapsed && !mAttachedLocalFiles.isEmpty());
    }
    const int totalCount = mAttachedDocs.size() + mAttachedLocalFiles.size() + mAttachedLocalFolders.size();
    if (mClearAttachBtn) {
        mClearAttachBtn->setVisible(collapsed || totalCount >= 2);
    }
    updateTwinStatusUi();
    if (mAttachLabel) {
        QStringList labelParts;
        if (!mAttachedDocs.isEmpty()) labelParts << tr("БД: %1").arg(mAttachedDocs.size());
        if (!mAttachedLocalFolders.isEmpty()) labelParts << tr("папок: %1").arg(mAttachedLocalFolders.size());
        if (!mAttachedLocalFiles.isEmpty()) labelParts << tr("файлов: %1").arg(mAttachedLocalFiles.size());
        const QString summary = labelParts.join(QStringLiteral(", "));
        if (collapsed && !summary.isEmpty()) {
            QString singleName;
            if (mAttachedLocalFolders.size() == 1 && mAttachedDocs.isEmpty() && mAttachedLocalFiles.isEmpty()) {
                singleName = QFileInfo(mAttachedLocalFolders.first()).fileName();
            } else if (mAttachedLocalFiles.size() == 1 && mAttachedDocs.isEmpty() && mAttachedLocalFolders.isEmpty()) {
                singleName = QFileInfo(mAttachedLocalFiles.first()).fileName();
            } else if (mAttachedDocs.size() == 1 && mAttachedLocalFiles.isEmpty() && mAttachedLocalFolders.isEmpty()) {
                singleName = mAttachedDocs.first().label;
            }
            mAttachLabel->setText(singleName.isEmpty()
                                      ? tr("Контекст (%1) — нажмите ▸").arg(summary)
                                      : tr("Контекст: %1 — нажмите ▸").arg(singleName));
        } else {
            mAttachLabel->setText(tr("Контекст · %1").arg(totalCount));
        }
    }
}

void AiChatSessionPane::updateAttachmentsBar()
{
    if (!mAttachBar || !mAttachChipsLayout) return;
    while (QLayoutItem *item = mAttachChipsLayout->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }

    const int totalCount = mAttachedDocs.size() + mAttachedLocalFiles.size() + mAttachedLocalFolders.size();
    mAttachBar->setVisible(totalCount > 0);
    if (mRegisterCorrBtn) {
        mRegisterCorrBtn->setVisible(!mAttachBarCollapsed && !mAttachedLocalFiles.isEmpty());
    }
    if (totalCount == 0) {
        mAttachBarCollapsed = false;
        updateTwinStatusUi();
        notifySessionFilesChanged();
        return;
    }

    int shownChips = 0;
    constexpr int maxTotalChips = 6;

    auto makeChipCapsule = [this](const QString &text,
                                  const QIcon &icon,
                                  const QString &previewTip,
                                  std::function<void()> onPreview,
                                  std::function<void()> onDetach) -> QFrame * {
        auto *chip = new QFrame(mAttachBar);
        chip->setObjectName(QStringLiteral("aiAttachChip"));
        chip->setFrameShape(QFrame::NoFrame);
        chip->setFixedHeight(24);
        chip->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        auto *cl = new QHBoxLayout(chip);
        cl->setContentsMargins(6, 0, 3, 0);
        cl->setSpacing(4);

        auto *mainBtn = new QToolButton(chip);
        mainBtn->setObjectName(QStringLiteral("aiAttachChipMain"));
        mainBtn->setCursor(Qt::PointingHandCursor);
        mainBtn->setFixedHeight(22);
        mainBtn->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        mainBtn->setText(text);
        if (!icon.isNull()) {
            mainBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            mainBtn->setIconSize(QSize(24, 17));
            mainBtn->setIcon(icon);
        }
        mainBtn->setToolTip(previewTip);
        connect(mainBtn, &QToolButton::clicked, this, [onPreview]() {
            if (onPreview) onPreview();
        });

        auto *closeBtn = new QToolButton(chip);
        closeBtn->setObjectName(QStringLiteral("aiAttachChipClose"));
        const bool dark = isDarkTheme();
        AiDialogTheme::applyIconToolButton(
            closeBtn,
            AiIcon::Close,
            dark,
            true,
            16,
            8,
            dark ? QColor(QStringLiteral("#94a3b8")) : QColor(QStringLiteral("#64748b")),
            QColor(QStringLiteral("#ffffff")));
        closeBtn->setToolTip(tr("Открепить"));
        connect(closeBtn, &QToolButton::clicked, this, [onDetach]() {
            if (onDetach) onDetach();
        });

        cl->addWidget(mainBtn, 0);
        cl->addWidget(closeBtn, 0);
        return chip;
    };

    for (int i = 0; i < mAttachedDocs.size() && shownChips < maxTotalChips; ++i, ++shownChips) {
        const auto &doc = mAttachedDocs[i];
        QString shortLbl = doc.label;
        if (shortLbl.size() > 24) shortLbl = shortLbl.left(22) + QStringLiteral("…");
        const int pid = doc.plotId;
        const QString fullLbl = doc.label;
        const QString tip = tr("<b>Документ БД #%1:</b> %2<br><span style='color:#60a5fa;'>Нажмите — открыть предпросмотр</span>")
                                .arg(pid)
                                .arg(fullLbl.toHtmlEscaped());
        QFrame *chip = makeChipCapsule(
            QStringLiteral("🗂 #%1 %2").arg(pid).arg(shortLbl),
            QIcon(),
            tip,
            [this, pid, fullLbl]() { previewAttachedPlot(pid, fullLbl); },
            [this, pid]() {
                for (int k = 0; k < mAttachedDocs.size(); ++k) {
                    if (mAttachedDocs[k].plotId == pid) {
                        mAttachedDocs.removeAt(k);
                        break;
                    }
                }
                mAnnouncedAttachedPlots.remove(pid);
                updateAttachmentsBar();
            });
        mAttachChipsLayout->addWidget(chip);
    }

    auto fileIconForExt = [](const QString &ext) -> QString {
        if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") || ext == QLatin1String("svg")) return QStringLiteral("📐");
        if (ext == QLatin1String("pdf")) return QStringLiteral("📕");
        if (ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) return QStringLiteral("📊");
        if (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf")) return QStringLiteral("📄");
        if (ext == QLatin1String("md") || ext == QLatin1String("txt")) return QStringLiteral("📝");
        if (ext == QLatin1String("ifc")) return QStringLiteral("🏗");
        return QStringLiteral("📎");
    };

    const bool hasHostDms = AiHostRegistry::hasCustomHost() && AiHostRegistry::host()->hasHostDomainGuide();
    const QString folderAccessTip = (hasHostDms || !stagesLocalFolderWrites())
        ? tr("🛡 Рабочая папка: чтение и сохранение файлов с откатом за ход")
        : tr("🛡 Режим плана: изменения внутри папки собираются на утверждение");

    for (int i = 0; i < mAttachedLocalFolders.size() && shownChips < maxTotalChips; ++i, ++shownChips) {
        const QString dirPath = mAttachedLocalFolders[i];
        const QFileInfo dfi(dirPath);
        QString shortName = dfi.fileName();
        if (shortName.isEmpty()) shortName = dirPath;
        if (shortName.size() > 24) shortName = shortName.left(22) + QStringLiteral("…");

        const QJsonObject sum = AiAgentService::inspectAttachedFolderSummary(dirPath, 8);
        const int fileCnt = sum.value(QStringLiteral("total_files")).toInt(0);
        const bool capped = sum.value(QStringLiteral("scan_capped")).toBool(false);
        const QJsonObject extObj = sum.value(QStringLiteral("extension_counts")).toObject();
        QStringList extParts;
        for (auto it = extObj.constBegin(); it != extObj.constEnd(); ++it) {
            extParts << QStringLiteral("%1: %2").arg(it.key().toUpper()).arg(it.value().toInt());
        }
        const QString twinStatus = mAttachedFolderTwinStatus.value(dirPath);
        const QString twinTipLine = twinStatus.isEmpty()
            ? QString()
            : QStringLiteral("<br>🧩 Project Twin: <b>%1</b>").arg(twinStatus.toHtmlEscaped());
        const QString tip = QStringLiteral(
            "<div><b>📁 %1</b> (%2%3 файлов)<br><code>%4</code>%5%6<br>"
            "<span style='color:#15803d;'>%7</span><br>"
            "<span style='color:#2563eb;'>📂 Нажмите — открыть папку в Проводнике</span></div>")
            .arg(dfi.fileName().toHtmlEscaped())
            .arg(fileCnt)
            .arg(capped ? QStringLiteral("+") : QString())
            .arg(QDir::toNativeSeparators(dirPath).toHtmlEscaped())
            .arg(extParts.isEmpty() ? QString() : QStringLiteral("<br>Состав: %1").arg(extParts.mid(0, 8).join(QStringLiteral(" · ")).toHtmlEscaped()),
                 twinTipLine,
                 folderAccessTip.toHtmlEscaped());

        QFrame *chip = makeChipCapsule(
            QStringLiteral("📁 %1 · %2%3").arg(shortName).arg(fileCnt).arg(capped ? QStringLiteral("+") : QString()),
            QIcon(),
            tip,
            [dirPath]() { QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath)); },
            [this, dirPath]() {
                mAttachedLocalFolders.removeAll(dirPath);
                mAnnouncedAttachedFolders.remove(dirPath);
                mInjectedFolderTwinSig.remove(dirPath);
                mAttachedFolderTwinStatus.remove(dirPath);
                mAttachedFolderTwinInSync.remove(dirPath);
                mAttachedFolderTwinPath.remove(dirPath);
                mSessionDirty = true;
                updateAttachmentsBar();
            });
        mAttachChipsLayout->addWidget(chip);
    }

    for (int i = 0; i < mAttachedLocalFiles.size() && shownChips < maxTotalChips; ++i, ++shownChips) {
        const QString fPath = mAttachedLocalFiles[i];
        const QFileInfo fi(fPath);
        QString shortName = fi.fileName();
        if (shortName.size() > 24) shortName = shortName.left(22) + QStringLiteral("…");
        const QString ext = fi.suffix().toLower();
        const bool isImg = (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
                            ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
                            ext == QLatin1String("webp"));

        const double kb = fi.size() / 1024.0;
        const QString sizeStr = (kb >= 1024.0)
            ? QString::number(kb / 1024.0, 'f', 1) + QStringLiteral(" МБ")
            : QString::number(qMax(1.0, kb), 'f', 0) + QStringLiteral(" КБ");

        QIcon thumbIcon;
        QString chipText;
        QString tip;
        if (isImg) {
            QImage thumb(fPath);
            if (!thumb.isNull()) {
                thumbIcon = QIcon(QPixmap::fromImage(thumb.scaled(24, 17, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
                chipText = shortName;
                const QString previewUri = AiTranscriptRenderer::makeThumbnailDataUri(fPath, 240, 160);
                tip = QStringLiteral("<div><b>%1</b> (%2×%3, %4)<br>%5<span style='color:#2563eb;'>🔍 Нажмите — открыть крупно</span></div>")
                          .arg(fi.fileName().toHtmlEscaped())
                          .arg(thumb.width())
                          .arg(thumb.height())
                          .arg(sizeStr,
                               previewUri.isEmpty()
                                   ? QString()
                                   : QStringLiteral("<img src='%1' style='margin:4px 0;'/><br>").arg(previewUri));
            } else {
                chipText = QStringLiteral("🖼 ") + shortName;
                tip = tr("Изображение: %1 (%2)\nНажмите — открыть предпросмотр")
                          .arg(QDir::toNativeSeparators(fPath), sizeStr);
            }
        } else {
            chipText = fileIconForExt(ext) + QLatin1Char(' ') + shortName;
            const bool isIfc = (ext == QLatin1String("ifc"));
            const bool builtinPreview = (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") ||
                                         ext == QLatin1String("pdf") || ext == QLatin1String("md") ||
                                         ext == QLatin1String("txt") || isIfc);
            const QString actionHint = isIfc
                ? tr("🧊 Нажмите — открыть в 3D-просмотрщике IFC")
                : (builtinPreview ? tr("👁 Нажмите — открыть предпросмотр") : tr("↗ Нажмите — открыть файл"));
            tip = QStringLiteral("<div><b>%1</b> (%2)<br><code>%3</code><br><span style='color:#2563eb;'>%4</span></div>")
                      .arg(fi.fileName().toHtmlEscaped(),
                           sizeStr,
                           QDir::toNativeSeparators(fPath).toHtmlEscaped(),
                           actionHint);
        }

        QFrame *chip = makeChipCapsule(
            chipText,
            thumbIcon,
            tip,
            [this, fPath]() { previewAttachedLocalFile(fPath); },
            [this, fPath]() {
                mAttachedLocalFiles.removeAll(fPath);
                mAnnouncedAttachedFiles.remove(fPath);
                updateAttachmentsBar();
            });
        mAttachChipsLayout->addWidget(chip);
    }

    if (totalCount > shownChips) {
        auto *moreBtn = new QToolButton(mAttachBar);
        moreBtn->setObjectName(QStringLiteral("aiAttachMoreBtn"));
        moreBtn->setText(tr("+%1 ещё ▾").arg(totalCount - shownChips));
        moreBtn->setCursor(Qt::PointingHandCursor);
        moreBtn->setPopupMode(QToolButton::InstantPopup);
        moreBtn->setFixedHeight(24);
        moreBtn->setToolTip(tr("Показать все прикреплённые файлы (%1) для предпросмотра").arg(totalCount));
        auto *moreMenu = new QMenu(moreBtn);
        for (const auto &doc : mAttachedDocs) {
            const int pid = doc.plotId;
            const QString lbl = doc.label;
            moreMenu->addAction(QStringLiteral("👁 #%1 %2").arg(pid).arg(lbl), this, [this, pid, lbl]() {
                previewAttachedPlot(pid, lbl);
            });
        }
        for (const QString &dirPath : mAttachedLocalFolders) {
            moreMenu->addAction(QStringLiteral("📂 📁 %1").arg(QFileInfo(dirPath).fileName()), this, [dirPath]() {
                QDesktopServices::openUrl(QUrl::fromLocalFile(dirPath));
            });
        }
        for (const QString &fp : mAttachedLocalFiles) {
            const QFileInfo fi(fp);
            const QString ext = fi.suffix().toLower();
            const QString ic = (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
                                ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
                                ext == QLatin1String("webp"))
                ? QStringLiteral("🖼")
                : fileIconForExt(ext);
            moreMenu->addAction(QStringLiteral("👁 %1 %2").arg(ic, fi.fileName()), this, [this, fp]() {
                previewAttachedLocalFile(fp);
            });
        }
        moreBtn->setMenu(moreMenu);
        moreBtn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        mAttachChipsLayout->addWidget(moreBtn);
    }

    mAttachChipsLayout->activate();
    if (QWidget *chipsHost = mAttachChipsLayout->parentWidget()) {
        chipsHost->updateGeometry();
    }

    // Pre-send smart attachment diagnostics (OCR/Vision warning & large batch tip)
    if (mAttachHintLabel) {
        bool hasRasterOrPdf = false;
        auto isVisualExt = [](const QString &extRaw) {
            const QString e = extRaw.trimmed().toLower().remove(QLatin1Char('.'));
            return e == QLatin1String("pdf") || e == QLatin1String("png") || e == QLatin1String("jpg") ||
                   e == QLatin1String("jpeg") || e == QLatin1String("tif") || e == QLatin1String("tiff") ||
                   e == QLatin1String("bmp") || e == QLatin1String("webp");
        };
        for (const QString &fp : mAttachedLocalFiles) {
            if (isVisualExt(QFileInfo(fp).suffix())) { hasRasterOrPdf = true; break; }
        }
        if (!hasRasterOrPdf) {
            auto *host = AiHostRegistry::host();
            for (const auto &d : mAttachedDocs) {
                AiHostDocumentInfo docInfo;
                if (host->getDocumentInfo(d.plotId, docInfo)) {
                    if (isVisualExt(docInfo.extension)) { hasRasterOrPdf = true; break; }
                }
            }
        }

        const auto p = currentProfile();
        const AiProviderTrustTier tier = AiPrivacyShield::classifyProviderTier(p);
        const bool visBlocked = AiPrivacyShield::scopeAppliesToTier(mPrivacyConfig.blockVisionScope, tier);

        QStringList hints;
        if (hasRasterOrPdf && visBlocked) {
            hints << tr("🛡️ Отправка картинок/сканов в облако отключена политикой DLP — файлы будут прочитаны локально через Windows OCR.");
        } else if (hasRasterOrPdf && !p.supportsVision) {
            hints << tr("📝 Выбранная модель текстовая (без Vision) — PDF и сканы будут прочитаны локально через Windows OCR (визуальный осмотр печатей/схем недоступен).");
        }
        if (totalCount > 8) {
            hints << tr("⚠️ Прикреплено много файлов (%1) — укажите конкретно, что нужно проверить или сравнить, чтобы не расходовать лишние токены.").arg(totalCount);
        }

        if (hints.isEmpty()) {
            mAttachHintLabel->setVisible(false);
        } else {
            const bool dark = isDarkTheme();
            mAttachHintLabel->setStyleSheet(QStringLiteral("color:%1; padding:1px 2px;")
                                                .arg(dark ? QStringLiteral("#fbbf24") : QStringLiteral("#92400e")));
            mAttachHintLabel->setText(hints.join(QStringLiteral("  ·  ")));
            mAttachHintLabel->setVisible(true);
        }
    }
    setAttachBarCollapsed(mAttachBarCollapsed);
    notifySessionFilesChanged();
}

void AiChatSessionPane::onReviewAttachedDocsClicked()
{
    if (mAttachedDocs.isEmpty() && mAttachedLocalFiles.isEmpty() && mAttachedLocalFolders.isEmpty()) return;
    if (!mAttachedLocalFolders.isEmpty() && mAttachedDocs.isEmpty() && mAttachedLocalFiles.isEmpty()) {
        mInputEdit->setPlainText(AiHostRegistry::host()->isHostReady()
            ? tr("Просмотри все документы в прикреплённой папке (list_attached_folder), проведи инженерный обзор и нормоконтроль "
                 "(проверка комплектности, шифров, штампов, формул Excel и актуальности ГОСТ/СП) и выдай сводную таблицу замечаний "
                 "с предложениями по доработке и загрузке %1.").arg(AiHostRegistry::identity().storageLabelAcc)
            : tr("Просмотри все документы в прикреплённой папке (list_attached_folder), проведи инженерный обзор и нормоконтроль "
                 "(проверка комплектности, шифров, штампов, формул Excel и актуальности ГОСТ/СП) и выдай сводную таблицу замечаний "
                 "с предложениями по доработке."));
        onSendClicked();
        return;
    }
    mInputEdit->setPlainText(tr(
        "Проведи подробное инженерное ревью прикреплённых документов/файлов: "
        "прочитай их полное содержимое (при необходимости используй OCR/визуальный просмотр для сканов или inspect_dwg/audit_dwg для чертежей), "
        "проверь соответствие реквизитам проекта, полноту и логическую согласованность текста/таблиц, соблюдение требований ГОСТ/СП, опечатки и нестыковки. "
        "Выдай структурированную таблицу замечаний (раздел/место, суть замечания, критичность, рекомендация по исправлению) "
        "и предложи, какие правки внести."));
    onSendClicked();
}

void AiChatSessionPane::onRegisterScanInCorrespondenceClicked()
{
    if (mAttachedLocalFiles.isEmpty()) return;
    mInputEdit->setPlainText(tr(
        "Распознай прикреплённый файл/скан (read_document_content и при необходимости inspect_document_images): "
        "определи входящее это или исходящее письмо, номер и дату документа от организации, организацию-контрагента, "
        "подписанта/контактное лицо, краткое содержание, приложения и подходящий проект (%1). "
        "Подбери организацию в справочнике (list_customers), проверь доступные типы корреспонденции (list_correspondence_dictionaries) "
        "и создай новую запись в корреспонденции через create_correspondence, заполнив все распознанные поля и прикрепив этот файл. "
        "Если проект однозначно определить невозможно — уточни его у меня через ask_user_options.")
            .arg(AiHostRegistry::identity().storageLabelLoc));
    onSendClicked();
}

void AiChatSessionPane::onClearAttachedDocsClicked()
{
    mAttachedDocs.clear();
    mAttachedLocalFiles.clear();
    mAttachedLocalFolders.clear();
    mAnnouncedAttachedPlots.clear();
    mAnnouncedAttachedFiles.clear();
    mAnnouncedAttachedFolders.clear();
    mInjectedFolderTwinSig.clear();
    mAttachedFolderTwinStatus.clear();
    mAttachedFolderTwinInSync.clear();
    mAttachedFolderTwinPath.clear();
    mAttachBarCollapsed = false;
    updateAttachmentsBar();
}

void AiChatSessionPane::rebuildAttachActionsMenu()
{
    if (!mAttachActionsMenu) return;
    mAttachActionsMenu->clear();

    const int totalCount = mAttachedDocs.size() + mAttachedLocalFiles.size() + mAttachedLocalFolders.size();
    if (totalCount == 0) return;

    mAttachActionsMenu->addAction(
        tr("🔍 Инженерное ревью вложений"),
        this,
        &AiChatSessionPane::onReviewAttachedDocsClicked);
    mAttachActionsMenu->addSeparator();

    if (!mAttachedLocalFolders.isEmpty()) {
        mAttachActionsMenu->addAction(
            tr("🔄 Проверить синхронизацию Project Twin (check_project_sync)"),
            this,
            [this]() { checkAttachedFolderTwinSync(true); });
        auto addFolderAction = [&](const QString &label, const QString &prompt) {
            mAttachActionsMenu->addAction(label, this, [this, prompt]() {
                mInputEdit->setPlainText(prompt);
                onSendClicked();
            });
        };
        if (AiHostRegistry::host()->isHostReady()) {
            const auto id = AiHostRegistry::identity();
            addFolderAction(
                tr("📥 Разобрать папку, проверить и загрузить комплект %1").arg(id.storageLabelAcc),
                tr("Изучи состав прикреплённой папки через list_attached_folder: определи типы, шифры и разделы всех документов "
                   "(DWG, Word, Excel, PDF), при необходимости проверь/доработай их, подбери нужный проект и ветки дерева "
                   "(list_document_tree_types; если проект или ветка неочевидны — уточни у меня через ask_user_options) "
                   "и подготовь загрузку всего комплекта %1 (load_document_file / create_document_version).").arg(id.storageLabelAcc));
        } else {
            addFolderAction(
                tr("📥 Разобрать папку, проверить и упорядочить комплект"),
                tr("Изучи состав прикреплённой папки через list_attached_folder: определи типы, шифры и разделы всех документов "
                   "(DWG, Word, Excel, PDF), при необходимости проверь/доработай их и подготовь итоговый комплект "
                   "с сохранением в рабочую папку."));
        }
        addFolderAction(
            tr("🔎 Проверить комплектность и нормоконтроль всех файлов в папке"),
            tr("Выполни обзор прикреплённой папки (list_attached_folder), проверь комплектность, соответствие шифров и дат "
               "в штампах/документах, формулы Excel и ссылки на ГОСТ/СП. Выдай сводный отчёт и список необходимых исправлений."));
        mAttachActionsMenu->addSeparator();
    }

    int dwgCount = 0;
    int excelCount = 0;
    int wordCount = 0;
    int pdfOrImgCount = 0;
    auto tallyExt = [&](const QString &rawExt) {
        const QString e = rawExt.trimmed().toLower().remove(QChar('.'));
        if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) ++dwgCount;
        else if (e == QLatin1String("xlsx") || e == QLatin1String("xls")) ++excelCount;
        else if (e == QLatin1String("docx") || e == QLatin1String("doc") || e == QLatin1String("rtf")) ++wordCount;
        else if (e == QLatin1String("pdf") || e == QLatin1String("png") || e == QLatin1String("jpg") || e == QLatin1String("jpeg")) ++pdfOrImgCount;
    };
    for (const QString &fp : mAttachedLocalFiles) tallyExt(QFileInfo(fp).suffix());
    {
        auto *host = AiHostRegistry::host();
        for (const auto &d : mAttachedDocs) {
            AiHostDocumentInfo docInfo;
            if (host->getDocumentInfo(d.plotId, docInfo)) tallyExt(docInfo.extension);
        }
    }

    auto addBatch = [&](const QString &label, const QString &prompt) {
        mAttachActionsMenu->addAction(label, this, [this, prompt]() {
            mInputEdit->setPlainText(prompt);
            onSendClicked();
        });
    };

    addBatch(
        tr("🔎 Сквозной нормоконтроль комплекта (ГИП)"),
        tr("Выполни сквозной нормоконтроль всех прикреплённых документов/файлов через audit_project_consistency "
           "(реквизиты, шифры, формулы Excel, устаревшие ГОСТ/СП, ревизия DWG и междисциплинарные коллизии). "
           "Сформируй сводную ведомость замечаний ГИПа в Word и Excel."));
    addBatch(
        tr("📦 Собрать том на экспертизу (PDF 783/пр + ИУЛ MD5/CRC32)"),
        tr("Собери единый том на экспертизу МГЭ/ГГЭ (assemble_expertise_booklet) из всех прикреплённых документов: "
           "конвертация в PDF, проверка лимита 80 МБ, форматов и текстового слоя, автогенерация ИУЛ с MD5/CRC32 и светофор готовности."));
    addBatch(
        tr("⚖ Проверить актуальность ГОСТ / СП / СНиП"),
        tr("Проверь все ссылки на ГОСТ, СП, СНиП и СанПиН в прикреплённых документах (audit_normative_references) "
           "и выдай сводную таблицу устаревших норм с действующими заменами."));

    if (totalCount == 2) {
        addBatch(
            tr("🔀 Сравнить два прикреплённых документа / чертежа (Diff)"),
            tr("Сравни два прикреплённых документа (compare_document_versions, или diff_dwg_drawings для пары DWG с визуальным Diff PNG и облаками изменений) "
               "и выдай наглядный отчёт обо всех отличиях."));
    }

    if (dwgCount >= 2) {
        mAttachActionsMenu->addSeparator();
        addBatch(
            tr("📐 Междисциплинарная координация DWG (коллизии)"),
            tr("Выполни междисциплинарную координацию всех прикреплённых DWG-чертежей через coordinate_project_drawings: "
               "построй сводный план с кружками коллизий, крупные планы пересечений и таблицу коллизий."));
        addBatch(
            tr("📕 Опубликовать прикреплённые DWG в векторный PDF-альбом + ведомость"),
            tr("Опубликуй прикреплённые DWG-чертежи в многолистовой векторный PDF-альбом с закладками и ведомостью чертежей ГОСТ через publish_dwg_album."));
    }
    if (dwgCount >= 1) {
        mAttachActionsMenu->addSeparator();
        QList<QPair<QString, QPair<QString, int>>> attachedDwgs; // (label, (filePath, plotId))
        for (const QString &fp : mAttachedLocalFiles) {
            const QString e = QFileInfo(fp).suffix().toLower();
            if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) {
                attachedDwgs.append(qMakePair(QFileInfo(fp).fileName(), qMakePair(fp, 0)));
            }
        }
        {
            auto *host = AiHostRegistry::host();
            for (const auto &d : mAttachedDocs) {
                AiHostDocumentInfo docInfo;
                if (host->getDocumentInfo(d.plotId, docInfo)) {
                    const QString e = docInfo.extension.trimmed().toLower().remove(QChar('.'));
                    if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) {
                        attachedDwgs.append(qMakePair(QStringLiteral("#%1 %2").arg(d.plotId).arg(d.label),
                                                      qMakePair(QString(), d.plotId)));
                    }
                }
            }
        }
        if (attachedDwgs.size() == 1) {
            const auto &t = attachedDwgs.first();
            mAttachActionsMenu->addAction(tr("🎨 Интерактивно править чертёж (%1)…").arg(t.first), this,
                [this, fp = t.second.first, pid = t.second.second, lbl = t.first]() {
                    openDrawingMarkupEditor(fp, pid, lbl);
                });
        } else if (attachedDwgs.size() > 1) {
            auto *editSub = mAttachActionsMenu->addMenu(tr("🎨 Интерактивно править чертёж…"));
            for (const auto &t : attachedDwgs) {
                editSub->addAction(t.first, this,
                    [this, fp = t.second.first, pid = t.second.second, lbl = t.first]() {
                        openDrawingMarkupEditor(fp, pid, lbl);
                    });
            }
        }
        addBatch(
            tr("📊 Извлечь ВОР / спецификацию ГОСТ 21.110 из прикреплённых DWG"),
            tr("Извлеки ВОР и спецификацию оборудования/материалов из прикреплённых DWG (extract_dwg_boq) и сформируй ГОСТ-книгу Excel (build_excel_pro) с живыми формулами."));
        addBatch(
            tr("⚡ Инженерный MEP-расчёт по DWG (ЭОМ / ОВ / ВК)"),
            tr("Выполни геометрически-связанный MEP-расчёт инженерных сетей по прикреплённому DWG через analyze_mep_network и подготовь ведомость/выноски."));
    }

    if (excelCount >= 2) {
        mAttachActionsMenu->addSeparator();
        addBatch(
            tr("📊 Свести прикреплённые спецификации / ВОР в один Excel"),
            tr("Сведи все прикреплённые таблицы Excel в единую книгу со сводным листом и живыми формулами =SUM через merge_excel_specs."));
    }
    if (excelCount >= 1) {
        addBatch(
            tr("🧮 Аудит формул и итогов в прикреплённых Excel"),
            tr("Проведи аудит формул в прикреплённых файлах Excel (audit_excel_formulas): найди ошибки #REF!/#DIV/0!, вбитые числа в ИТОГО и неверные диапазоны."));
    }
    if (wordCount >= 2) {
        mAttachActionsMenu->addSeparator();
        addBatch(
            tr("📄 Склеить прикреплённые документы Word в один том"),
            tr("Объедини прикреплённые документы Word в единый том с сохранением рамки ГОСТ и сквозной нумерации через merge_word_documents."));
    }
    if (pdfOrImgCount >= 1) {
        mAttachActionsMenu->addSeparator();
        addBatch(
            tr("👁 Распознать сканы / проверить PDF-том"),
            tr("Распознай текст и визуально проверь прикреплённые сканы/PDF (inspect_document_images + inspect_pdf_booklet): штампы, подписи, форматы, пустые листы."));
    }
}

void AiChatSessionPane::openDrawingMarkupForLocalFile(const QString &filePath)
{
    if (filePath.trimmed().isEmpty()) return;
    AiDrawingMarkupSubmission sub;
    QString err;
    if (!AiDrawingMarkupDialog::openForDrawing(filePath, 0, QFileInfo(filePath).fileName(), QString(),
                                               sessionMediaDir(), isDarkTheme(), this, sub, &err)) {
        if (!err.isEmpty()) {
            appendSystemNote(tr("Не удалось открыть интерактивный редактор чертежа: %1").arg(err.toHtmlEscaped()), true);
        }
        return;
    }
    submitDrawingMarkupSubmission(sub);
}

void AiChatSessionPane::openIfc3dViewerForLocalFile(const QString &filePath)
{
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty() || !QFileInfo::exists(trimmed)) {
        if (!interceptArtifactAction(QStringLiteral("missing_file"), trimmed)) {
            appendSystemNote(tr("Файл IFC не найден: %1").arg(trimmed.toHtmlEscaped()), true);
        }
        return;
    }
    const QString absPath = QDir::cleanPath(QFileInfo(trimmed).absoluteFilePath());
    if (receivers(SIGNAL(openIfc3dViewerRequested(QString))) > 0) {
        emit openIfc3dViewerRequested(absPath);
        return;
    }
    openEmbeddedIfc3dViewerDialog(absPath);
}

AiIfc3dViewerWidget *AiChatSessionPane::openEmbeddedIfc3dViewerDialog(const QString &filePath, const QString &caption)
{
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty() || !QFileInfo::exists(trimmed)) {
        appendSystemNote(tr("Файл IFC не найден: %1").arg(trimmed.toHtmlEscaped()), true);
        return nullptr;
    }
    const QString absPath = QDir::cleanPath(QFileInfo(trimmed).absoluteFilePath());

    if (!mEmbeddedIfcViewerDialog) {
        auto *dlg = new QDialog(
            this,
            Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
        dlg->setObjectName(QStringLiteral("aiChatEmbeddedIfc3dDialog"));
        dlg->setModal(false);
        dlg->setAttribute(Qt::WA_QuitOnClose, false);
        auto *lay = new QVBoxLayout(dlg);
        lay->setContentsMargins(4, 4, 4, 4);
        mEmbeddedIfcViewer = new AiIfc3dViewerWidget(dlg);
        lay->addWidget(mEmbeddedIfcViewer, 1);
        dlg->resize(1080, 720);
        mEmbeddedIfcViewerDialog = dlg;
    }
    if (mEmbeddedIfcViewer) {
        mEmbeddedIfcViewer->applyTheme(isDarkTheme());
        QString err;
        if (!mEmbeddedIfcViewer->loadIfcFile(absPath, &err)) {
            appendSystemNote(tr("Не удалось открыть IFC в 3D-просмотрщике: %1").arg(err.toHtmlEscaped()), true);
            return nullptr;
        }
    }
    const QString titleLabel = caption.trimmed().isEmpty() ? QFileInfo(absPath).fileName() : caption.trimmed();
    mEmbeddedIfcViewerDialog->setWindowTitle(tr("🧊 3D-просмотрщик IFC — %1").arg(titleLabel));
    if (mEmbeddedIfcViewerDialog->isMinimized()) mEmbeddedIfcViewerDialog->showNormal();
    mEmbeddedIfcViewerDialog->show();
    mEmbeddedIfcViewerDialog->raise();
    mEmbeddedIfcViewerDialog->activateWindow();
    return mEmbeddedIfcViewer;
}

AiIfc3dViewerWidget *AiChatSessionPane::embeddedIfc3dViewer() const
{
    return mEmbeddedIfcViewer;
}

QDialog *AiChatSessionPane::createToolLogDialog(
    const AiToolLogEntry &entry,
    bool darkTheme,
    QWidget *parent,
    std::function<void(const QString &, const QString &)> onOpenArtifact,
    std::function<void(const QString &)> onRevealArtifact)
{
    auto *dlg = new QDialog(parent);
    dlg->setObjectName(QStringLiteral("aiToolLogDialog"));
    dlg->setWindowTitle(tr("Детали операции: %1").arg(entry.friendlyName));
    AiDialogTheme::apply(dlg, darkTheme);

    auto *layout = new QVBoxLayout(dlg);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    const QString statusTxt = entry.staged ? tr("В плане (черновик)")
                                           : (entry.ok ? tr("Успешно") : tr("Ошибка"));
    QString headerHtml = tr("<b>Операция:</b> %1 (<code>%2</code>) · <b>Статус:</b> %3")
                             .arg(entry.friendlyName.toHtmlEscaped(),
                                  entry.toolName.toHtmlEscaped(),
                                  statusTxt);
    if (!entry.targetSummary.isEmpty()) {
        headerHtml += tr("<br><b>Объект / цель:</b> %1").arg(entry.targetSummary.toHtmlEscaped());
    }
    if (!entry.outcomeSummary.isEmpty()) {
        headerHtml += tr("<br><b>Краткий итог:</b> %1").arg(entry.outcomeSummary.toHtmlEscaped());
    }
    auto *hdrLbl = new QLabel(headerHtml, dlg);
    hdrLbl->setWordWrap(true);
    hdrLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(hdrLbl);

    if (!entry.files.isEmpty()) {
        auto *artFrame = new QFrame(dlg);
        artFrame->setFrameShape(QFrame::StyledPanel);
        auto *artLay = new QVBoxLayout(artFrame);
        artLay->setContentsMargins(6, 5, 6, 5);
        artLay->setSpacing(4);
        artLay->addWidget(new QLabel(tr("<b>Артефакты операции:</b>"), artFrame));

        const int maxDlgFiles = qMin(entry.files.size(), 8);
        for (int fiIdx = 0; fiIdx < maxDlgFiles; ++fiIdx) {
            const AiChatFileCard fc = entry.files.at(fiIdx);
            const QFileInfo ffi(fc.filePath);
            const QString ext = ffi.suffix().toLower();
            const QString fName = ffi.fileName().isEmpty() ? fc.label : ffi.fileName();
            QString icon = QStringLiteral("📎");
            if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) icon = QStringLiteral("📐");
            else if (ext == QLatin1String("pdf")) icon = QStringLiteral("📕");
            else if (ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf")) icon = QStringLiteral("📄");
            else if (ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) icon = QStringLiteral("📊");

            auto *row = new QHBoxLayout();
            row->setContentsMargins(0, 0, 0, 0);
            row->setSpacing(6);
            auto *openArtBtn = new QPushButton(QStringLiteral("%1 %2").arg(icon, fName), artFrame);
            openArtBtn->setCursor(Qt::PointingHandCursor);
            openArtBtn->setToolTip(QDir::toNativeSeparators(fc.filePath));
            connect(openArtBtn, &QPushButton::clicked, dlg, [dlg, onOpenArtifact, fc]() {
                dlg->accept();
                if (onOpenArtifact) onOpenArtifact(fc.filePath, fc.label);
            });
            auto *revealBtn = new QPushButton(tr("📁 Показать в папке"), artFrame);
            revealBtn->setCursor(Qt::PointingHandCursor);
            connect(revealBtn, &QPushButton::clicked, dlg, [onRevealArtifact, fc]() {
                if (onRevealArtifact) onRevealArtifact(fc.filePath);
            });
            row->addWidget(openArtBtn, 1);
            row->addWidget(revealBtn, 0);
            artLay->addLayout(row);
        }
        layout->addWidget(artFrame);
    }

    const QJsonObject resRoot = QJsonDocument::fromJson(entry.resultPretty.toUtf8()).object();
    QJsonObject argsObj = QJsonDocument::fromJson(entry.argsPretty.toUtf8()).object();
    if (argsObj.isEmpty()) {
        if (resRoot.value(QStringLiteral("args")).isObject()) {
            argsObj = resRoot.value(QStringLiteral("args")).toObject();
        } else if (resRoot.value(QStringLiteral("raw_args")).isObject()) {
            argsObj = resRoot.value(QStringLiteral("raw_args")).toObject();
        }
    }
    const QJsonObject resObj = resRoot.value(QStringLiteral("result")).isObject()
        ? resRoot.value(QStringLiteral("result")).toObject()
        : resRoot;
    auto pickResStr = [&](const QString &key) -> QString {
        const QJsonValue v = resObj.value(key);
        if (v.isString() && !v.toString().isEmpty()) {
            return v.toString();
        }
        return resRoot.value(key).toString();
    };

    QString readableScript;
    const QString scriptContent = argsObj.value(QStringLiteral("script_content")).toString();
    const QString lispContent = argsObj.value(QStringLiteral("lisp_content")).toString();
    if (!scriptContent.trimmed().isEmpty() && !lispContent.trimmed().isEmpty()) {
        readableScript = QStringLiteral("=== AutoCAD Script (script_content) ===\n%1\n\n=== AutoLISP (lisp_content) ===\n%2")
                             .arg(scriptContent, lispContent);
    } else if (!scriptContent.trimmed().isEmpty()) {
        readableScript = scriptContent;
    } else if (!lispContent.trimmed().isEmpty()) {
        readableScript = lispContent;
    } else {
        const QString lowerTool = entry.toolName.toLower();
        const bool isExecTool = lowerTool.contains(QStringLiteral("script"))
                                || lowerTool.contains(QStringLiteral("console"))
                                || lowerTool.contains(QStringLiteral("exec"))
                                || lowerTool.contains(QStringLiteral("python"))
                                || lowerTool.contains(QStringLiteral("shell"));
        for (const QString &key : {QStringLiteral("script"),
                                   QStringLiteral("python_code"),
                                   QStringLiteral("code"),
                                   QStringLiteral("command")}) {
            const QString val = argsObj.value(key).toString();
            if (!val.trimmed().isEmpty() && (val.contains(QLatin1Char('\n')) || isExecTool)) {
                readableScript = val;
                break;
            }
        }
    }

    QString stdoutText = pickResStr(QStringLiteral("console_output"));
    if (stdoutText.trimmed().isEmpty()) stdoutText = pickResStr(QStringLiteral("console_tail"));
    if (stdoutText.trimmed().isEmpty()) stdoutText = pickResStr(QStringLiteral("stdout"));

    QString stderrText = pickResStr(QStringLiteral("stderr_output"));
    if (stderrText.trimmed().isEmpty()) stderrText = pickResStr(QStringLiteral("stderr"));

    QString readableConsole;
    if (!stdoutText.trimmed().isEmpty() && !stderrText.trimmed().isEmpty()) {
        readableConsole = stdoutText + QStringLiteral("\n\n--- STDERR ---\n") + stderrText;
    } else if (!stderrText.trimmed().isEmpty()) {
        readableConsole = QStringLiteral("--- STDERR ---\n") + stderrText;
    } else {
        readableConsole = stdoutText;
    }

    QString errText = resRoot.value(QStringLiteral("error")).toString().trimmed();
    if (errText.isEmpty()) errText = resObj.value(QStringLiteral("error")).toString().trimmed();
    if (errText.size() > 320) errText = errText.left(317) + QStringLiteral("...");
    QString promptLine = pickResStr(QStringLiteral("last_prompt_line")).trimmed();
    if (promptLine.isEmpty()) promptLine = pickResStr(QStringLiteral("last_console_line")).trimmed();
    const QString hintText = pickResStr(QStringLiteral("remediation_hint")).trimmed();

    QStringList diagLines;
    if (!errText.isEmpty()) {
        diagLines << tr("<b>Ошибка:</b> %1").arg(errText.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
    }
    if (!promptLine.isEmpty()) {
        diagLines << tr("<b>Последняя строка / запрос консоли:</b> <code>%1</code>").arg(promptLine.toHtmlEscaped());
    }
    if (!hintText.isEmpty()) {
        diagLines << tr("<b>Рекомендация:</b> %1").arg(hintText.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>")));
    }
    const QString diagHtml = diagLines.join(QStringLiteral("<br>"));

    const bool hasReadableConsoleView = (entry.toolName == QLatin1String("run_autocad_script"))
                                          || !readableScript.isEmpty()
                                          || !readableConsole.isEmpty();

    QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (monoFont.pointSize() <= 0 || monoFont.pointSize() > 10) {
        monoFont.setPointSize(9);
    }

    const QString copyJsonText = QStringLiteral("Tool: %1\nArgs:\n%2\n\nResult:\n%3")
                                     .arg(entry.toolName, entry.argsPretty, entry.resultPretty);

    if (hasReadableConsoleView) {
        dlg->setMinimumSize(460, 400);
        dlg->resize(800, 620);

        auto *tabs = new QTabWidget(dlg);
        tabs->setObjectName(QStringLiteral("toolLogTabs"));

        auto *textPage = new QWidget(tabs);
        auto *textLay = new QVBoxLayout(textPage);
        textLay->setContentsMargins(8, 8, 8, 8);
        textLay->setSpacing(6);

        if (!diagHtml.isEmpty()) {
            auto *diagLbl = new QLabel(diagHtml, textPage);
            diagLbl->setObjectName(QStringLiteral("toolLogDiagBanner"));
            diagLbl->setWordWrap(true);
            diagLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            diagLbl->setStyleSheet(AiDialogTheme::calloutStyle(
                entry.ok ? AiCalloutKind::Info : AiCalloutKind::Danger, darkTheme, 7, 10));
            textLay->addWidget(diagLbl);
        }

        auto *splitter = new QSplitter(Qt::Vertical, textPage);
        splitter->setObjectName(QStringLiteral("toolLogConsoleSplitter"));
        splitter->setChildrenCollapsible(false);

        if (!readableScript.isEmpty()) {
            auto *scriptPane = new QWidget(splitter);
            auto *scriptLay = new QVBoxLayout(scriptPane);
            scriptLay->setContentsMargins(0, 0, 0, 0);
            scriptLay->setSpacing(3);
            scriptLay->addWidget(new QLabel(tr("Переданный скрипт / код:"), scriptPane));
            auto *scriptView = new QPlainTextEdit(readableScript, scriptPane);
            scriptView->setObjectName(QStringLiteral("toolLogScriptView"));
            scriptView->setReadOnly(true);
            scriptView->setFont(monoFont);
            scriptView->setLineWrapMode(QPlainTextEdit::WidgetWidth);
            scriptView->setMinimumHeight(68);
            scriptLay->addWidget(scriptView, 1);
            splitter->addWidget(scriptPane);
        }

        auto *consolePane = new QWidget(splitter);
        auto *consoleLay = new QVBoxLayout(consolePane);
        consoleLay->setContentsMargins(0, 0, 0, 0);
        consoleLay->setSpacing(3);
        consoleLay->addWidget(new QLabel(tr("Вывод консоли:"), consolePane));
        auto *consoleView = new QPlainTextEdit(
            readableConsole.isEmpty() ? tr("(вывод консоли пуст)") : readableConsole,
            consolePane);
        consoleView->setObjectName(QStringLiteral("toolLogConsoleView"));
        consoleView->setReadOnly(true);
        consoleView->setFont(monoFont);
        consoleView->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        consoleView->setMinimumHeight(96);
        consoleLay->addWidget(consoleView, 1);
        splitter->addWidget(consolePane);

        if (splitter->count() == 2) {
            splitter->setStretchFactor(0, 1);
            splitter->setStretchFactor(1, 2);
            splitter->setSizes(QList<int>{160, 280});
        }
        textLay->addWidget(splitter, 1);

        tabs->addTab(textPage,
                     readableScript.isEmpty() ? tr("Вывод консоли (текст)")
                                              : tr("Скрипт и вывод консоли"));

        auto *jsonPage = new QWidget(tabs);
        auto *jsonLay = new QVBoxLayout(jsonPage);
        jsonLay->setContentsMargins(8, 8, 8, 8);
        jsonLay->setSpacing(6);
        jsonLay->addWidget(new QLabel(tr("Входные параметры:"), jsonPage));
        auto *argsEdit = new QPlainTextEdit(entry.argsPretty, jsonPage);
        argsEdit->setObjectName(QStringLiteral("toolLogArgsJson"));
        argsEdit->setReadOnly(true);
        argsEdit->setFont(monoFont);
        argsEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        argsEdit->setMaximumHeight(160);
        jsonLay->addWidget(argsEdit);

        jsonLay->addWidget(new QLabel(tr("Результат / ответ:"), jsonPage));
        auto *resEdit = new QPlainTextEdit(entry.resultPretty, jsonPage);
        resEdit->setObjectName(QStringLiteral("toolLogResultJson"));
        resEdit->setReadOnly(true);
        resEdit->setFont(monoFont);
        resEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        jsonLay->addWidget(resEdit, 1);

        tabs->addTab(jsonPage, tr("JSON (параметры и ответ)"));
        tabs->setCurrentIndex(0);
        layout->addWidget(tabs, 1);

        QStringList copyParts;
        copyParts << QStringLiteral("Tool: %1").arg(entry.toolName);
        if (!errText.isEmpty()) copyParts << QStringLiteral("Error: %1").arg(errText);
        if (!promptLine.isEmpty()) copyParts << QStringLiteral("Last prompt: %1").arg(promptLine);
        if (!hintText.isEmpty()) copyParts << QStringLiteral("Hint: %1").arg(hintText);
        if (!readableScript.isEmpty()) {
            copyParts << QStringLiteral("\n=== Script ===\n%1").arg(readableScript);
        }
        copyParts << QStringLiteral("\n=== Console Output ===\n%1")
                         .arg(readableConsole.isEmpty() ? tr("(вывод консоли пуст)") : readableConsole);
        const QString copyReadableText = copyParts.join(QLatin1Char('\n'));

        auto *btns = new QHBoxLayout();
        auto *copyTextBtn = new QPushButton(tr("Копировать текст"), dlg);
        copyTextBtn->setObjectName(QStringLiteral("toolLogCopyTextBtn"));
        auto *copyJsonBtn = new QPushButton(tr("Копировать JSON"), dlg);
        copyJsonBtn->setObjectName(QStringLiteral("toolLogCopyJsonBtn"));
        auto *closeBtn = new QPushButton(tr("Закрыть"), dlg);
        closeBtn->setObjectName(QStringLiteral("toolLogCloseBtn"));
        connect(copyTextBtn, &QPushButton::clicked, dlg, [copyReadableText]() {
            QApplication::clipboard()->setText(copyReadableText);
        });
        connect(copyJsonBtn, &QPushButton::clicked, dlg, [copyJsonText]() {
            QApplication::clipboard()->setText(copyJsonText);
        });
        connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::accept);
        btns->addWidget(copyTextBtn);
        btns->addWidget(copyJsonBtn);
        btns->addStretch(1);
        btns->addWidget(closeBtn);
        layout->addLayout(btns);
    } else {
        dlg->resize(680, 480);

        layout->addWidget(new QLabel(tr("Входные параметры:"), dlg));
        auto *argsEdit = new QPlainTextEdit(entry.argsPretty, dlg);
        argsEdit->setReadOnly(true);
        argsEdit->setFont(monoFont);
        argsEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        argsEdit->setMaximumHeight(150);
        layout->addWidget(argsEdit);

        layout->addWidget(new QLabel(tr("Результат / ответ:"), dlg));
        auto *resEdit = new QPlainTextEdit(entry.resultPretty, dlg);
        resEdit->setReadOnly(true);
        resEdit->setFont(monoFont);
        resEdit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        layout->addWidget(resEdit, 1);

        auto *btns = new QHBoxLayout();
        auto *copyBtn = new QPushButton(tr("Копировать всё"), dlg);
        auto *closeBtn = new QPushButton(tr("Закрыть"), dlg);
        connect(copyBtn, &QPushButton::clicked, dlg, [copyJsonText]() {
            QApplication::clipboard()->setText(copyJsonText);
        });
        connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::accept);
        btns->addWidget(copyBtn);
        btns->addStretch(1);
        btns->addWidget(closeBtn);
        layout->addLayout(btns);
    }

    return dlg;
}

void AiChatSessionPane::showToolLogDialog(int index)
{
    if (index < 0 || index >= mToolLogs.size()) return;
    const auto &entry = mToolLogs[index];
    std::unique_ptr<QDialog> dlg(createToolLogDialog(
        entry,
        isDarkTheme(),
        this,
        [this](const QString &path, const QString &label) { openArtifactContextually(path, label); },
        [this](const QString &path) { revealFileInExplorer(path); }));
    if (dlg) {
        dlg->exec();
    }
}

void AiChatSessionPane::onOpenProjectKnowledgeClicked()
{
    int projId = detectActiveProjectId();
    if (projId <= 0) {
        // Ask user to pick a project (with search by ID / name)
        QDialog pickDlg(this);
        pickDlg.setWindowTitle(tr("Выберите проект для открытия базы знаний"));
        pickDlg.resize(520, 420);
        auto *lay = new QVBoxLayout(&pickDlg);
        auto *searchEdit = new QLineEdit(&pickDlg);
        searchEdit->setPlaceholderText(tr("Поиск по ID или названию проекта..."));
        lay->addWidget(searchEdit);
        auto *listW = new QListWidget(&pickDlg);
        lay->addWidget(listW, 1);

        QList<QPair<int, QString>> allProjects;
        for (const AiHostProjectInfo &p : AiHostRegistry::host()->listProjectsSummary()) {
            if (p.id > 0 && !p.archived) {
                allProjects.append({p.id, QString("#%1 — %2").arg(p.id).arg(p.shortName.isEmpty() ? p.name : p.shortName)});
            }
        }
        if (allProjects.isEmpty()) {
            const QString baseDir = AiHostRegistry::host()->baseDataDir();
            QDir().mkpath(baseDir);
            const QString notesPath = QDir(baseDir).filePath(QStringLiteral("engineering_notes.md"));
            if (!QFileInfo::exists(notesPath)) {
                QFile nf(notesPath);
                if (nf.open(QIODevice::WriteOnly | QIODevice::Text)) {
                    nf.write(QStringLiteral(
                        "# База знаний и инженерные заметки\n\n"
                        "> Локальный Markdown-блокнот. Вы можете фиксировать здесь требования объектов, "
                        "типовые узлы, ссылки на ГОСТ/СП и заметки.\n\n"
                        "## 1. Объекты и реквизиты\n- \n\n"
                        "## 2. Нормативы и принятые решения\n- \n").toUtf8());
                }
            }
            AiMarkdownViewerDialog dlg(tr("Инженерная база знаний (локальная)"), this);
            dlg.viewer()->setEditable(true);
            dlg.viewer()->openLocalFile(notesPath);
            dlg.exec();
            return;
        }
        auto refill = [&]() {
            const QString q = searchEdit->text().trimmed();
            listW->clear();
            int shown = 0;
            for (const auto &pair : allProjects) {
                if (!q.isEmpty() && !pair.second.contains(q, Qt::CaseInsensitive)) continue;
                auto *it = new QListWidgetItem(pair.second, listW);
                it->setData(Qt::UserRole, pair.first);
                if (++shown >= 200) break;
            }
            if (listW->count() > 0) listW->setCurrentRow(0);
        };
        refill();
        connect(searchEdit, &QLineEdit::textChanged, &pickDlg, [&](const QString &) { refill(); });
        connect(listW, &QListWidget::itemDoubleClicked, &pickDlg, [&](QListWidgetItem *) { pickDlg.accept(); });

        auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &pickDlg);
        connect(btns, &QDialogButtonBox::accepted, &pickDlg, &QDialog::accept);
        connect(btns, &QDialogButtonBox::rejected, &pickDlg, &QDialog::reject);
        lay->addWidget(btns);

        if (pickDlg.exec() != QDialog::Accepted || !listW->currentItem()) {
            return;
        }
        projId = listW->currentItem()->data(Qt::UserRole).toInt();
    }
    if (projId > 0) {
        openProjectKnowledgeViewer(projId);
    }
}

void AiChatSessionPane::openProjectKnowledgeViewer(int projectId)
{
    if (projectId <= 0) return;
    const AiProjectKnowledgeRecord rec = AiSessionStore::loadProjectKnowledge(projectId);
    QString projTitle = tr("Проект #%1").arg(projectId);
    {
        AiHostProjectInfo p;
        if (AiHostRegistry::host()->getProjectInfo(projectId, p)) {
            projTitle = QString("#%1 — %2").arg(projectId).arg(p.shortName.isEmpty() ? p.name : p.shortName);
        }
    }

    AiMarkdownViewerDialog dlg(tr("База знаний проекта · %1").arg(projTitle), this);
    const QString subtitle = rec.exists
        ? tr("Версия %1 · обновил: %2 (%3) · Хранилище: %4")
              .arg(rec.versionNum)
              .arg(rec.updatedBy.isEmpty() ? QStringLiteral("—") : rec.updatedBy,
                   rec.updatedAt.isValid() ? rec.updatedAt.toString("dd.MM.yyyy HH:mm") : QStringLiteral("—"),
                   AiSessionStore::knowledgeStorageLabel())
        : tr("База знаний для этого проекта пока пуста · Хранилище: %1").arg(AiSessionStore::knowledgeStorageLabel());

    dlg.viewer()->setHeaderInfo(tr("Общая база знаний: %1").arg(projTitle), subtitle);
    dlg.viewer()->setEditable(true);

    QString initialMd = rec.contentMd;
    if (initialMd.trimmed().isEmpty()) {
        initialMd = tr("# База знаний проекта %1\n\n"
                       "> Общий документ для всех инженеров и ИИ-ассистентов. Подгружается в контекст при работе с проектом.\n\n"
                       "## 1. Общие сведения и особенности объекта\n- \n\n"
                       "## 2. Принятые правила шифров и оформления\n- \n\n"
                       "## 3. Ключевые замечания, риски и статус ТУ / согласований\n- \n\n"
                       "## 4. Контакты и ответственные\n- \n")
                        .arg(projTitle);
    }
    dlg.viewer()->setMarkdown(initialMd, true);
    dlg.viewer()->setViewMode(rec.exists ? AiMarkdownViewerWidget::ViewMode::Preview
                                         : AiMarkdownViewerWidget::ViewMode::Split);

    dlg.viewer()->setSaveHandler([projectId, &dlg, projTitle](const QString &md, QString *errOut) -> bool {
        if (!AiSessionStore::saveProjectKnowledge(projectId, md, errOut)) {
            return false;
        }
        const auto updated = AiSessionStore::loadProjectKnowledge(projectId);
        dlg.viewer()->setHeaderInfo(
            tr("Общая база знаний: %1").arg(projTitle),
            tr("Версия %1 · обновил: %2 (%3) · Сохранено")
                .arg(updated.versionNum)
                .arg(updated.updatedBy.isEmpty() ? QStringLiteral("—") : updated.updatedBy,
                     updated.updatedAt.isValid() ? updated.updatedAt.toString("dd.MM.yyyy HH:mm") : QStringLiteral("—")));
        return true;
    });

    connect(dlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);

    QPushButton *histBtn = dlg.addFooterButton(tr("История версий..."));
    connect(histBtn, &QPushButton::clicked, &dlg, [projectId, &dlg]() {
        const auto hist = AiSessionStore::listProjectKnowledgeHistory(projectId);
        if (hist.isEmpty()) {
            QMessageBox::information(&dlg, tr("История версий"),
                                     tr("Архивных версий пока нет (история ведётся в PostgreSQL при каждом обновлении базы знаний)."));
            return;
        }
        QDialog hd(&dlg);
        hd.setWindowTitle(tr("История версий базы знаний проекта #%1").arg(projectId));
        hd.resize(780, 520);
        auto *hl = new QHBoxLayout(&hd);
        auto *verList = new QListWidget(&hd);
        verList->setMaximumWidth(230);
        for (const auto &h : hist) {
            verList->addItem(QString("v%1 · %2\n%3")
                                 .arg(h.versionNum)
                                 .arg(h.updatedAt.toString("dd.MM.yyyy HH:mm"), h.updatedBy));
        }
        auto *rightBox = new QVBoxLayout();
        auto *previewW = new AiMarkdownViewerWidget(&hd);
        previewW->setEditable(false);
        rightBox->addWidget(previewW, 1);

        auto *hBtns = new QHBoxLayout();
        auto *restoreBtn = new QPushButton(tr("Восстановить эту версию в редактор"), &hd);
        auto *closeH = new QPushButton(tr("Закрыть"), &hd);
        hBtns->addWidget(restoreBtn);
        hBtns->addStretch(1);
        hBtns->addWidget(closeH);
        rightBox->addLayout(hBtns);

        hl->addWidget(verList);
        hl->addLayout(rightBox, 1);

        connect(verList, &QListWidget::currentRowChanged, &hd, [&](int row) {
            if (row >= 0 && row < hist.size()) {
                previewW->setMarkdown(hist[row].contentMd, true);
            }
        });
        if (!hist.isEmpty()) verList->setCurrentRow(0);
        connect(restoreBtn, &QPushButton::clicked, &hd, [&]() {
            const int row = verList->currentRow();
            if (row >= 0 && row < hist.size()) {
                dlg.viewer()->setMarkdown(hist[row].contentMd, false);
                dlg.viewer()->setViewMode(AiMarkdownViewerWidget::ViewMode::Split);
                hd.accept();
            }
        });
        connect(closeH, &QPushButton::clicked, &hd, &QDialog::reject);
        hd.exec();
    });

    dlg.exec();
}

void AiChatSessionPane::onOpenMarkdownFileClicked()
{
    const QString path = QFileDialog::getOpenFileName(
        this,
        tr("Открыть Markdown-документ"),
        QString(),
        tr("Markdown (*.md *.markdown);;Текстовые файлы (*.txt);;Все файлы (*.*)"));
    if (path.isEmpty()) return;

    AiMarkdownViewerDialog dlg(QFileInfo(path).fileName(), this);
    if (!dlg.viewer()->openLocalFile(path)) {
        QMessageBox::warning(this, tr("Ошибка"), tr("Не удалось открыть файл: %1").arg(path));
        return;
    }
    connect(dlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
    dlg.exec();
}

void AiChatSessionPane::onOpenUserHelpClicked()
{
    QStringList candidates;
    const QString appDir = QCoreApplication::applicationDirPath();
    if (!appDir.isEmpty()) {
        candidates << (appDir + "/../../documentation/AI_ASSISTANT_GUIDE.md");
        candidates << (appDir + "/documentation/AI_ASSISTANT_GUIDE.md");
        candidates << (appDir + "/AI_ASSISTANT_GUIDE.md");
        candidates << (appDir + "/../../DOCUMENTATION/AI_ASSISTANT_GUIDE.md");
        candidates << (appDir + "/../../../DOCUMENTATION/AI_ASSISTANT_GUIDE.md");
    }
    candidates << AiHostRegistry::host()->additionalGuideSearchPaths();

    QString contentMd;
    QString sourceLabel;
    for (const QString &path : candidates) {
        const QFileInfo fi(path);
        if (fi.isFile() && fi.size() > 50) {
            QFile f(fi.absoluteFilePath());
            if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                contentMd = QString::fromUtf8(f.readAll());
                sourceLabel = QDir::toNativeSeparators(fi.absoluteFilePath());
                break;
            }
        }
    }

    if (contentMd.isEmpty()) {
        QFile resFile(QStringLiteral(":/ai/AI_ASSISTANT_GUIDE.md"));
        if (resFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            contentMd = QString::fromUtf8(resFile.readAll());
            sourceLabel = tr("встроенная справка");
        }
    }

    if (contentMd.isEmpty()) {
        QMessageBox::warning(this, tr("Справка"), tr("Файл справки AI_ASSISTANT_GUIDE.md не найден."));
        return;
    }

    AiMarkdownViewerDialog dlg(tr("Справка — ИИ-Инженер (%1)").arg(AiHostRegistry::identity().productName), this);
    dlg.viewer()->setHeaderInfo(tr("Руководство пользователя: ИИ-Инженер"), tr("Источник: %1").arg(sourceLabel));
    dlg.viewer()->setEditable(false);
    dlg.viewer()->setMarkdown(contentMd, true);
    connect(dlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
    dlg.exec();
}

void AiChatSessionPane::onOpenDomainGuideClicked()
{
    QString src;
    const QString md = AiDomainGuide::loadFullGuide(&src);
    AiMarkdownViewerDialog dlg(tr("Системное руководство ИИ (%1)").arg(AiHostRegistry::identity().productName), this);
    dlg.viewer()->setHeaderInfo(tr("Системное руководство ИИ-инженера"), tr("Источник: %1").arg(src));
    dlg.viewer()->setEditable(false);
    dlg.viewer()->setMarkdown(md, true);
    connect(dlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
    dlg.exec();
}

void AiChatSessionPane::onAttachFileClicked()
{
    const QStringList filePaths = QFileDialog::getOpenFileNames(
        this,
        tr("Выберите файл(ы) для передачи ИИ-инженеру"),
        QString(),
        tr("Инженерные файлы (*.pdf *.docx *.doc *.rtf *.xlsx *.xls *.dwg *.dxf *.ifc *.png *.jpg *.jpeg *.tif *.tiff *.bmp *.txt *.csv *.json *.md *.lsp *.scr);;Все файлы (*.*)"));
    if (filePaths.isEmpty()) return;

    attachLocalFiles(filePaths);
}

void AiChatSessionPane::onAttachFolderClicked()
{
    const QString folderPath = QFileDialog::getExistingDirectory(
        this,
        tr("Выберите рабочую папку с документами для передачи ИИ-инженеру"),
        QString(),
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (folderPath.isEmpty()) return;

    attachLocalFolders(QStringList{folderPath});
}

void AiChatSessionPane::onExportReportClicked()
{
    bool hasMsgs = false;
    for (const auto &e : mTranscript) {
        if (e.kind == AiTranscriptEntry::Kind::Message && !e.rawText.trimmed().isEmpty()) {
            hasMsgs = true;
            break;
        }
    }
    if (!hasMsgs) {
        QMessageBox::information(this, tr("Экспорт диалога"), tr("В текущем диалоге пока нет сообщений для экспорта."));
        return;
    }

    const QString defName = QStringLiteral("Диалог_ИИ_%1.docx")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm")));
    const QString outPath = QFileDialog::getSaveFileName(
        this,
        tr("Экспортировать весь диалог ИИ-инженера"),
        defName,
        tr("Документ Word (*.docx);;HTML-отчёт (*.html);;Markdown (*.md *.txt)"));
    if (outPath.isEmpty()) return;

    auto buildCleanDialogMarkdown = [&]() -> QString {
        QStringList parts;
        const QString hdrTitle = mCurrentSessionTitle.isEmpty()
            ? tr("Диалог · %1").arg(AiHostRegistry::host()->appIdentity().displayName)
            : mCurrentSessionTitle;
        parts << QStringLiteral("# %1").arg(hdrTitle);
        parts << QStringLiteral("_Экспортировано: %1_").arg(QDateTime::currentDateTime().toString(QStringLiteral("dd.MM.yyyy HH:mm")));
        for (const auto &e : mTranscript) {
            if (e.kind != AiTranscriptEntry::Kind::Message || e.rawText.trimmed().isEmpty()) continue;
            parts << QStringLiteral("## %1\n\n%2").arg(e.roleTitle, e.rawText.trimmed());
        }
        return parts.join(QStringLiteral("\n\n---\n\n"));
    };

    if (outPath.endsWith(QStringLiteral(".docx"), Qt::CaseInsensitive)) {
        const QString md = buildCleanDialogMarkdown();
        const QJsonArray blocks = AiTranscriptRenderer::markdownToDocxBlocks(md);
        const QJsonObject res = AiCadOfficeEngine::buildGostDocx(QJsonObject{
            {"output_path", outPath},
            {"include_gost_frame", false},
            {"title", mCurrentSessionTitle.isEmpty() ? tr("Диалог с ИИ-инженером") : mCurrentSessionTitle},
            {"blocks", blocks}
        });
        if (!res.value("ok").toBool()) {
            QMessageBox::warning(this, tr("Ошибка экспорта Word"), res.value("error").toString());
            return;
        }
    } else {
        QFile f(outPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QMessageBox::warning(this, tr("Ошибка"), tr("Не удалось сохранить файл: %1").arg(outPath));
            return;
        }
        if (outPath.endsWith(QStringLiteral(".html"), Qt::CaseInsensitive)) {
            f.write(mChatView->toHtml().toUtf8());
        } else {
            f.write(buildCleanDialogMarkdown().toUtf8());
        }
        f.close();
    }

    if (mStatusLabel) {
        mStatusLabel->setText(tr("Диалог сохранён: %1").arg(QFileInfo(outPath).fileName()));
        QTimer::singleShot(3500, this, &AiChatSessionPane::updateIdleStatusLabel);
    }
}

QString AiChatSessionPane::sessionMediaDir() const
{
    const QString sid = mCurrentSessionId.isEmpty() ? QStringLiteral("active") : mCurrentSessionId;
    const QString dir = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                            .filePath(AiHostRegistry::identity().appDataSubdir + QStringLiteral("/chat_media/%1").arg(sid));
    QDir().mkpath(dir);
    return dir;
}

void AiChatSessionPane::openGalleryAt(const QList<AiChatImageItem> &images, int index)
{
    QList<AiGalleryImage> gal;
    int targetIdx = 0;
    for (int i = 0; i < images.size(); ++i) {
        if (QFileInfo::exists(images[i].filePath)) {
            if (i == index) targetIdx = gal.size();
            gal.append(AiGalleryImage{
                images[i].filePath,
                images[i].caption,
                images[i].sourceTool,
                images[i].sourceDwgPath,
                images[i].sourceLayout,
                images[i].sourcePlotId,
                images[i].sourceDocumentPath
            });
        }
    }
    if (gal.isEmpty()) {
        appendSystemNote(tr("Файл изображения больше недоступен на диске."), true);
        return;
    }
    QString editDwgPath, editLayout, editCaption;
    int editPlotId = 0;
    AiImageViewerDialog dlg(gal, targetIdx, isDarkTheme(), this);
    connect(&dlg, &AiImageViewerDialog::interactiveEditRequested, this,
            [&](const QString &dwgPath, int plotId, const QString &layout, const QString &cap) {
                editDwgPath = dwgPath;
                editPlotId = plotId;
                editLayout = layout;
                editCaption = cap;
            });
    dlg.exec();
    if (!editDwgPath.isEmpty() || editPlotId > 0) {
        openDrawingMarkupEditor(editDwgPath, editPlotId, editCaption, editLayout);
    }
}

void AiChatSessionPane::setArtifactActionInterceptor(
    std::function<bool(const QString &actionKind, const QString &filePath)> interceptor)
{
    mArtifactActionInterceptor = std::move(interceptor);
}

bool AiChatSessionPane::interceptArtifactAction(const QString &actionKind, const QString &filePath)
{
    emit artifactActionTriggered(actionKind, filePath);
    if (mArtifactActionInterceptor) {
        return mArtifactActionInterceptor(actionKind, filePath);
    }
    return false;
}

namespace {

AiDeliverablePublishInput publishInputFromCard(const AiChatFileCard &fc, int turnIndex)
{
    AiDeliverablePublishInput in;
    in.filePath = fc.filePath;
    in.label = fc.label;
    in.kind = fc.kind;
    in.sizeBytes = fc.sizeBytes;
    in.targetKey = fc.targetKey;
    in.sourceTool = fc.sourceTool;
    in.sourceInputPath = fc.sourceInputPath;
    in.explicitSlotId = fc.slotId;
    in.explicitReplacesFile = fc.replacesFile;
    in.turnIndex = turnIndex;
    return in;
}

bool cardsRepresentSameDeliverable(const AiChatFileCard &older, const AiChatFileCard &newer)
{
    const QString oldKind = older.kind.trimmed().toLower();
    const QString newKind = newer.kind.trimmed().toLower();
    if (!oldKind.isEmpty() && !newKind.isEmpty() && oldKind != newKind) return false;

    if (!older.slotId.trimmed().isEmpty() && !newer.slotId.trimmed().isEmpty()) {
        return older.slotId.compare(newer.slotId, Qt::CaseInsensitive) == 0;
    }

    const QString oldPathNorm = QDir::cleanPath(older.filePath.trimmed()).toLower();
    const QString newPathNorm = QDir::cleanPath(newer.filePath.trimmed()).toLower();
    if (!oldPathNorm.isEmpty() && oldPathNorm == newPathNorm) return true;

    const QString newSrcNorm = newer.sourceInputPath.trimmed().isEmpty()
        ? QString()
        : QDir::cleanPath(newer.sourceInputPath.trimmed()).toLower();
    if (!newSrcNorm.isEmpty()) {
        if (!oldPathNorm.isEmpty() && newSrcNorm == oldPathNorm) return true;
        if (!older.targetKey.trimmed().isEmpty() && newSrcNorm == older.targetKey.trimmed().toLower()) return true;
    }

    const QString oldTk = older.targetKey.trimmed().toLower();
    const QString newTk = newer.targetKey.trimmed().toLower();
    if (!oldTk.isEmpty() && !newTk.isEmpty() && oldTk == newTk) {
        const bool isGenKey = oldTk.startsWith(QLatin1String("gen:"));
        if (!isGenKey ||
            (!AiSessionDeliverables::areIndependentLocalRoots(older.filePath, oldTk, newer.filePath, newTk) &&
             !AiSessionDeliverables::areDistinctNumberedSiblings(older.filePath, newer.filePath))) {
            return true;
        }
    }

    if (oldTk.startsWith(QLatin1String("album:")) && newTk.startsWith(QLatin1String("album:")) &&
        (oldTk == newTk || oldTk == QLatin1String("album:default") || newTk == QLatin1String("album:default"))) {
        return true;
    }
    if (oldTk.startsWith(QLatin1String("boq:")) && newTk.startsWith(QLatin1String("boq:")) &&
        (oldTk == newTk || oldTk == QLatin1String("boq:default") || newTk == QLatin1String("boq:default"))) {
        return true;
    }
    if (AiSessionDeliverables::areDistinctSpecificTargets(oldTk, newTk)) {
        return false;
    }
    if (AiSessionDeliverables::areIndependentLocalRoots(older.filePath, oldTk, newer.filePath, newTk)) {
        return false;
    }

    const QString oldName = QFileInfo(older.filePath).fileName().toLower();
    const QString newName = QFileInfo(newer.filePath).fileName().toLower();
    if (!oldName.isEmpty() && oldName == newName) return true;

    if (!AiSessionDeliverables::areDistinctNumberedSiblings(older.filePath, newer.filePath)) {
        const QString oldStem = AiSessionDeliverables::normalizeDeliverableStem(older.filePath);
        const QString newStem = AiSessionDeliverables::normalizeDeliverableStem(newer.filePath);
        if (!oldStem.isEmpty() && oldStem == newStem) {
            const QString oldBase = QFileInfo(older.filePath).completeBaseName().trimmed().toLower();
            const QString newBase = QFileInfo(newer.filePath).completeBaseName().trimmed().toLower();
            if (oldStem != oldBase || newStem != newBase) {
                return true;
            }
            if (oldTk.startsWith(QLatin1String("gen:")) && newTk.startsWith(QLatin1String("gen:")) &&
                oldTk.section(QLatin1Char('|'), 0, 0) == newTk.section(QLatin1Char('|'), 0, 0)) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

void AiChatSessionPane::notifySessionFilesChanged()
{
    emit sessionFilesChanged(mCurrentSessionId);
}

QList<QPair<QString, QString>> AiChatSessionPane::generatedArtifactFiles() const
{
    // Single Source of Truth: read exclusively from mDeliverables (+ any in-flight current turn files
    // folded through the exact same slot resolver). NEVER read raw mToolLogs!
    if (mTurnFinalFiles.isEmpty()) {
        if (!mDeliverables.isEmpty()) {
            return mDeliverables.activeFilePairs(24, true);
        }
        // Fallback for unit tests that append directly into mTranscript without flushTurnFinalVisualsIfAny()
        AiSessionDeliverables transient;
        int turnIdx = 0;
        for (const auto &entry : mTranscript) {
            if (entry.files.isEmpty()) continue;
            ++turnIdx;
            for (const auto &fc : entry.files) {
                if (!fc.superseded) transient.publish(publishInputFromCard(fc, turnIdx));
            }
        }
        return transient.activeFilePairs(24, true);
    }

    AiSessionDeliverables live = mDeliverables;
    const int liveTurn = mDeliverablesTurnCounter + 1;
    for (const auto &fc : mTurnFinalFiles) {
        live.publish(publishInputFromCard(fc, liveTurn));
    }
    return live.activeFilePairs(24, true);
}

void AiChatSessionPane::openOfficeArtifactPreview(const QString &filePath, const QString &caption)
{
    const QFileInfo fi(filePath);
    const QString absPath = fi.absoluteFilePath();
    const QString ext = fi.suffix().toLower();
    const QString titleName = caption.trimmed().isEmpty() ? fi.fileName() : caption.trimmed();

    QDialog dlg(this);
    dlg.setWindowTitle(ext == QLatin1String("docx")
                           ? tr("📄 Просмотр Word: %1").arg(titleName)
                           : tr("📊 Просмотр Excel: %1").arg(titleName));
    dlg.resize(920, 640);

    auto *lay = new QVBoxLayout(&dlg);
    auto *topRow = new QHBoxLayout();
    auto *pathLbl = new QLabel(QDir::toNativeSeparators(absPath), &dlg);
    pathLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pathLbl->setWordWrap(true);
    auto *sysBtn = new QPushButton(tr("↗ Открыть в системном приложении"), &dlg);
    sysBtn->setCursor(Qt::PointingHandCursor);
    connect(sysBtn, &QPushButton::clicked, &dlg, [absPath]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
    });
    auto *revBtn = new QPushButton(tr("📁 Показать в папке"), &dlg);
    revBtn->setCursor(Qt::PointingHandCursor);
    connect(revBtn, &QPushButton::clicked, &dlg, [this, absPath]() {
        revealFileInExplorer(absPath);
    });
    topRow->addWidget(pathLbl, 1);
    topRow->addWidget(sysBtn, 0);
    topRow->addWidget(revBtn, 0);
    lay->addLayout(topRow);

    auto *studio = new AiOfficeStudioWidget(&dlg);
    bool loaded = false;
    QString err;
    if (ext == QLatin1String("docx")) {
        studio->setActiveTab(0);
        loaded = studio->inspectWordFile(absPath, &err);
    } else if (ext == QLatin1String("xlsx")) {
        studio->setActiveTab(1);
        loaded = studio->evaluateExcelFile(absPath, nullptr, &err);
    }
    if (!loaded) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
        return;
    }

    lay->addWidget(studio, 1);
    auto *closeRow = new QHBoxLayout();
    closeRow->addStretch(1);
    auto *closeBtn = new QPushButton(tr("Закрыть"), &dlg);
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    closeRow->addWidget(closeBtn);
    lay->addLayout(closeRow);

    dlg.exec();
}

void AiChatSessionPane::openArtifactContextually(const QString &filePath,
                                                 const QString &caption,
                                                 bool forceSystemApp)
{
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty() || !QFileInfo::exists(trimmed)) {
        if (!interceptArtifactAction(QStringLiteral("missing_file"), trimmed)) {
            appendSystemNote(tr("Файл не найден: %1").arg(trimmed.toHtmlEscaped()), true);
        }
        return;
    }

    const QFileInfo fi(trimmed);
    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    const QString ext = fi.suffix().toLower();
    if (mQualityObserver) {
        mQualityObserver->onArtifactOpened();
    }

    if (forceSystemApp) {
        if (interceptArtifactAction(QStringLiteral("system_open"), absPath)) return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
        return;
    }

    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
        openDrawingMarkupEditor(absPath, 0, caption);
        return;
    }

    if (ext == QLatin1String("ifc")) {
        if (interceptArtifactAction(QStringLiteral("ifc_3d_viewer"), absPath)) return;
        openIfc3dViewerForLocalFile(absPath);
        return;
    }

    if (ext == QLatin1String("pdf")) {
        if (interceptArtifactAction(QStringLiteral("pdf_preview"), absPath)) return;
        previewDeliverableFile(absPath, caption);
        return;
    }

    if (ext == QLatin1String("docx") || ext == QLatin1String("xlsx")) {
        if (interceptArtifactAction(QStringLiteral("office_preview"), absPath)) return;
        openOfficeArtifactPreview(absPath, caption);
        return;
    }

    if (ext == QLatin1String("doc") || ext == QLatin1String("rtf") || ext == QLatin1String("xls")) {
        if (interceptArtifactAction(QStringLiteral("system_open"), absPath)) return;
        QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
        return;
    }

    if (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
        ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
        ext == QLatin1String("webp")) {
        if (interceptArtifactAction(QStringLiteral("image_viewer"), absPath)) return;
        AiImageViewerDialog::showSingleImage(absPath, caption, isDarkTheme(), this);
        return;
    }

    if (ext == QLatin1String("md")) {
        if (interceptArtifactAction(QStringLiteral("markdown_viewer"), absPath)) return;
        AiMarkdownViewerDialog mdDlg(fi.fileName(), this);
        mdDlg.viewer()->openLocalFile(absPath);
        connect(mdDlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
        mdDlg.exec();
        return;
    }

    if (interceptArtifactAction(QStringLiteral("system_open"), absPath)) return;
    QDesktopServices::openUrl(QUrl::fromLocalFile(absPath));
}

void AiChatSessionPane::openLocalFileOrViewer(const QString &filePath, const QString &caption)
{
    if (!QFileInfo::exists(filePath)) {
        appendSystemNote(tr("Файл не найден: %1").arg(filePath.toHtmlEscaped()), true);
        return;
    }
    const QString ext = QFileInfo(filePath).suffix().toLower();
    if (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
        ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
        ext == QLatin1String("webp")) {
        AiImageViewerDialog::showSingleImage(filePath, caption, isDarkTheme(), this);
        return;
    }
    if (ext == QLatin1String("md")) {
        AiMarkdownViewerDialog mdDlg(QFileInfo(filePath).fileName(), this);
        mdDlg.viewer()->openLocalFile(filePath);
        connect(mdDlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
        mdDlg.exec();
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(filePath));
}

void AiChatSessionPane::previewDeliverableFile(const QString &filePath, const QString &caption)
{
    AiScopedGuiOperation guiOp(QStringLiteral("ui_preview_render"), mCurrentSessionId);
    if (!QFileInfo::exists(filePath)) {
        appendSystemNote(tr("Файл не найден: %1").arg(filePath.toHtmlEscaped()), true);
        return;
    }
    const QFileInfo fi(filePath);
    const QString absClean = QDir::cleanPath(fi.absoluteFilePath());
    if (mSidePreviewAvailable && AiArtifactPreviewPane::canPreview(absClean)) {
        emit previewInSidePaneRequested(absClean);
        return;
    }
    const QString ext = fi.suffix().toLower();
    const QString baseLabel = caption.trimmed().isEmpty() ? fi.fileName() : caption.trimmed();

    if (ext == QLatin1String("ifc")) {
        openArtifactContextually(filePath, baseLabel);
        return;
    }

    if (ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
        ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
        ext == QLatin1String("webp")) {
        AiImageViewerDialog::showSingleImage(filePath, baseLabel, isDarkTheme(), this);
        return;
    }

    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
        const QString absPath = fi.absoluteFilePath();
        const QString previewKey = QDir::cleanPath(absPath).toLower();
        if (mActivePreviewPath == previewKey) {
            return;
        }
        const quint64 prevToken = ++mPreviewRunToken;
        mActivePreviewPath = previewKey;
        const QString fileName = fi.fileName();
        QPointer<AiChatSessionPane> guard(this);
        if (mStatusLabel) {
            mStatusLabel->setText(tr("⏳ Подготовка превью «%1»…").arg(fileName));
        }
        QThread *worker = QThread::create([guard, prevToken, absPath, fileName, baseLabel]() {
            const QJsonObject ren = AiDwgEngine::renderDwgPreview(QJsonObject{
                {QStringLiteral("file_path"), absPath},
                {QStringLiteral("max_layouts"), 8},
                {QStringLiteral("max_px"), 2200},
                {QStringLiteral("time_budget_ms"), 8000},
                {QStringLiteral("skip_vision_base64"), true}
            });
            QList<AiChatImageItem> gal;
            QString errText;
            if (!ren.value(QStringLiteral("ok")).toBool()) {
                errText = ren.value(QStringLiteral("error")).toString();
            } else {
                const QJsonArray imgs = ren.value(QStringLiteral("result")).toObject().value(QStringLiteral("images")).toArray();
                for (const QJsonValue &v : imgs) {
                    const QJsonObject o = v.toObject();
                    const QString imgP = o.value(QStringLiteral("image_path")).toString();
                    const QString lay = o.value(QStringLiteral("layout")).toString();
                    if (!imgP.isEmpty() && QFileInfo::exists(imgP)) {
                        AiChatImageItem item;
                        item.filePath = imgP;
                        item.caption = lay.isEmpty() ? baseLabel : QStringLiteral("%1 · %2").arg(fileName, lay);
                        item.sourceTool = QStringLiteral("render_dwg_preview");
                        item.sourceDwgPath = absPath;
                        item.sourceLayout = lay;
                        item.sourceDocumentPath = absPath;
                        gal.append(item);
                    }
                }
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, prevToken, fileName, gal, errText]() {
                if (!guard || prevToken != guard->mPreviewRunToken) return;
                guard->mActivePreviewPath.clear();
                if (!guard->mBusy) guard->updateIdleStatusLabel();
                if (!errText.isEmpty()) {
                    guard->appendSystemNote(tr("Не удалось сгенерировать превью чертежа «%1»: %2")
                                                .arg(fileName.toHtmlEscaped(), errText.toHtmlEscaped()),
                                            true);
                    return;
                }
                if (gal.isEmpty()) {
                    guard->appendSystemNote(tr("Превью чертежа «%1» не содержит отображаемых листов.").arg(fileName.toHtmlEscaped()), true);
                    return;
                }
                guard->openGalleryAt(gal, 0);
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
        return;
    }

    if (ext == QLatin1String("pdf")) {
        const QString absPath = fi.absoluteFilePath();
        const QString previewKey = QDir::cleanPath(absPath).toLower();
        if (mActivePreviewPath == previewKey) {
            return;
        }
        const quint64 prevToken = ++mPreviewRunToken;
        mActivePreviewPath = previewKey;
        const QString fileName = fi.fileName();
        const QString baseName24 = fi.completeBaseName().left(24);
        const qint64 mtimeSec = fi.lastModified().toSecsSinceEpoch();
        const QString mediaDir = sessionMediaDir();
        QPointer<AiChatSessionPane> guard(this);
        if (mStatusLabel) {
            mStatusLabel->setText(tr("⏳ Подготовка превью «%1»…").arg(fileName));
        }
        QThread *worker = QThread::create([guard, prevToken, absPath, fileName, caption, baseName24, mtimeSec, mediaDir]() {
            QList<AiChatImageItem> gal;
#ifdef _DEBUG
            const QString pdfDll = QStringLiteral("Qt6Pdfd");
#else
            const QString pdfDll = QStringLiteral("Qt6Pdf");
#endif
            QLibrary pdfLib(pdfDll);
            if (pdfLib.load()) {
                QPdfDocument pdf;
                if (pdf.load(absPath) == QPdfDocument::Error::None && pdf.pageCount() > 0) {
                    const int totalPages = pdf.pageCount();
                    const int pagesToRender = qMin(totalPages, 24);
                    const QString outDir = QDir(mediaDir).filePath(
                        QStringLiteral("pdf_prev_hi_%1_%2").arg(baseName24).arg(mtimeSec));
                    QDir().mkpath(outDir);
                    for (int i = 0; i < pagesToRender; ++i) {
                        const QString pngPath = QDir(outDir).filePath(QStringLiteral("page_%1.png").arg(i + 1));
                        if (!QFileInfo::exists(pngPath)) {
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
                                QPainter painter(&white);
                                painter.drawImage(0, 0, raw);
                                painter.end();
                                white.save(pngPath, "PNG");
                            }
                        }
                        if (QFileInfo::exists(pngPath)) {
                            AiChatImageItem item;
                            item.filePath = pngPath;
                            item.caption = QObject::tr("%1 · стр. %2 из %3").arg(fileName).arg(i + 1).arg(totalPages);
                            item.sourceTool = QStringLiteral("pdf_preview");
                            item.sourceDocumentPath = absPath;
                            gal.append(item);
                        }
                    }
                    pdf.close();
                }
            }
            QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, prevToken, absPath, caption, gal]() {
                if (!guard || prevToken != guard->mPreviewRunToken) return;
                guard->mActivePreviewPath.clear();
                if (!guard->mBusy) guard->updateIdleStatusLabel();
                if (!gal.isEmpty()) {
                    guard->openGalleryAt(gal, 0);
                } else {
                    guard->openLocalFileOrViewer(absPath, caption);
                }
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
        return;
    }

    openLocalFileOrViewer(filePath, caption);
}

void AiChatSessionPane::openDrawingMarkupEditor(const QString &dwgPath,
                                                int plotId,
                                                const QString &caption,
                                                const QString &initialLayout)
{
    if (mBusy || mLlmClient->isBusy()) {
        appendSystemNote(tr("Дождитесь завершения текущего запроса ИИ перед отправкой интерактивных правок чертежа."));
        return;
    }

    QString effectivePath = dwgPath.trimmed();
    int effectivePlotId = plotId;
    QString effectiveCaption = caption;

    // 1. If opened from a local draft file card in chat (plotId == 0), restore its tracked plot_id
    //    so VProject XRef underlays render in Studio and follow-up edits preserve the draft chain!
    if (effectivePlotId <= 0 && !effectivePath.isEmpty()) {
        const int trackedPid = findTrackedDraftPlotIdByPath(effectivePath);
        if (trackedPid > 0) {
            effectivePlotId = trackedPid;
        }
    }
    // 2. If opened on an attached DB plot while an active iterative draft exists in this chat,
    //    open the latest draft directly so the engineer visually refines the agent's current result.
    if (effectivePlotId > 0 && effectivePath.isEmpty()) {
        const QString activeDraft = activeDwgDraftPathForPlot(effectivePlotId);
        if (!activeDraft.isEmpty() && QFileInfo::exists(activeDraft)) {
            effectivePath = activeDraft;
            if (!effectiveCaption.contains(tr("черновик"), Qt::CaseInsensitive)) {
                effectiveCaption = effectiveCaption.isEmpty()
                    ? tr("Документ #%1 (черновик)").arg(effectivePlotId)
                    : (effectiveCaption + tr(" (черновик)"));
            }
        }
    }

    if (!effectivePath.isEmpty() &&
        interceptArtifactAction(QStringLiteral("drawing_markup"),
                                QDir::cleanPath(QFileInfo(effectivePath).absoluteFilePath()))) {
        return;
    }

    AiDrawingMarkupSubmission sub;
    QString err;
    if (!AiDrawingMarkupDialog::openForDrawing(effectivePath, effectivePlotId, effectiveCaption, initialLayout,
                                               sessionMediaDir(), isDarkTheme(), this, sub, &err)) {
        if (!err.isEmpty()) {
            appendSystemNote(tr("Не удалось открыть интерактивный редактор чертежа: %1").arg(err.toHtmlEscaped()), true);
        }
        return;
    }
    submitDrawingMarkupSubmission(sub);
}

void AiChatSessionPane::submitDrawingMarkupSubmission(const AiDrawingMarkupSubmission &sub)
{
    if (!sub.ok) return;

    if (!sub.sendImmediately) {
        if (sub.includeVisionImages && !sub.overviewImagePath.isEmpty() && QFileInfo::exists(sub.overviewImagePath)) {
            QStringList imgs{sub.overviewImagePath};
            for (const auto &zc : sub.zoomCropImages) {
                if (QFileInfo::exists(zc.first)) imgs << zc.first;
            }
            attachLocalFiles(imgs);
        }
        if (mInputEdit) {
            mInputEdit->setPlainText(sub.llmPrompt);
            mInputEdit->setFocus();
            QTextCursor c = mInputEdit->textCursor();
            c.movePosition(QTextCursor::End);
            mInputEdit->setTextCursor(c);
        }
        return;
    }

    if (mBusy || mLlmClient->isBusy()) return;

    hideQuickChoices();
    const bool wasStepPause = mPausedAtStepLimit;
    mPausedAtStepLimit = false;
    mPendingToolCalls.clear();
    mPendingToolIndex = 0;
    sanitizeMessageHistory(wasStepPause);

    // Guarantee DWG editing tool group is active in Auto scope
    expandToolGroupsForTurn(QStringLiteral("dwg чертёж modify_dwg_geometry render_dwg_region ") + sub.llmPrompt);

    QString llmContent = sub.llmPrompt;
    if (!mPendingPlanEvents.isEmpty()) {
        llmContent = mPendingPlanEvents.join(QStringLiteral("\n\n")) + QStringLiteral("\n\n") + llmContent;
        mPendingPlanEvents.clear();
    }

    QList<AiChatImageItem> markupImages;
    if (!sub.overviewImagePath.isEmpty() && QFileInfo::exists(sub.overviewImagePath)) {
        AiChatImageItem ov;
        ov.filePath = sub.overviewImagePath;
        ov.caption = tr("Карта правок чертежа");
        ov.sourceTool = QStringLiteral("interactive_dwg_markup");
        markupImages.append(ov);
    }
    for (const auto &zc : sub.zoomCropImages) {
        if (markupImages.size() >= 4) break;
        if (QFileInfo::exists(zc.first)) {
            AiChatImageItem ci;
            ci.filePath = zc.first;
            ci.caption = zc.second;
            ci.sourceTool = QStringLiteral("interactive_dwg_markup");
            markupImages.append(ci);
        }
    }

    appendUserOrAssistantMessage(tr("Инженер"), true, sub.displayMarkdown, markupImages);

    QJsonValue userMsgContent(llmContent);
    if (sub.includeVisionImages && !markupImages.isEmpty() && currentProfile().supportsVision) {
        QJsonArray parts;
        parts.append(QJsonObject{{"type", "text"}, {"text", llmContent}});
        for (const auto &im : markupImages) {
            QImage img(im.filePath);
            if (img.isNull()) continue;
            if (img.width() > 1600 || img.height() > 1600) {
                img = img.scaled(1600, 1600, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            }
            QByteArray ba;
            QBuffer buf(&ba);
            buf.open(QIODevice::WriteOnly);
            if (img.save(&buf, "JPEG", 85) && !ba.isEmpty()) {
                parts.append(QJsonObject{
                    {"type", "image_url"},
                    {"image_url", QJsonObject{{"url", QStringLiteral("data:image/jpeg;base64,") + QString::fromLatin1(ba.toBase64())}}}
                });
            }
        }
        if (parts.size() > 1) {
            userMsgContent = parts;
        }
    }

    mMessages.append(QJsonObject{
        {"role", "user"},
        {"content", userMsgContent}
    });

    mAgentStepCount = 0;
    mConsecutiveAutoNudgeCount = 0;
    mTurnAutoNudgeCount = 0;
    mTransientDegenerateRetryCount = 0;
    mTurnLoopAdvisoryReminders.clear();
    mTurnVerificationLedger.clear();
    mTurnPreToolTargetSha.clear();
    mTurnHadMutationAttempt = false;
    mLastDeliveryStatus = AiRunDeliveryStatus::Answer;
    mLastDeliveryReason.clear();
    mConsecutiveChoiceErrors = 0;
    mLastToolCallSig.clear();
    mConsecutiveIdenticalToolCalls = 0;
    mLastFailedToolName.clear();
    mConsecutiveSameToolFailures = 0;
    mLoopGuard.reset();
    mPendingLoopWarnHint.clear();
    mConsecutiveLoopBlocks = 0;
    mTurnToolLoopTripped = false;
    mTurnToolLoopReason.clear();
    mPendingMidRunContextNotices.clear();
    mAutoLoopRecoveryCount = 0;
    mForceLowReasoningNextStep = false;
    mForceOffReasoningNextStep = false;
    mBatchFileReadsExecuted = 0;
    mTurnFileReadsExecuted = 0;
    mBatchBulkGuardNotified = false;
    mOverflowRetryPending = false;
    mKbUpdatedThisTurn = false;
    mHadSubstantiveProjectReadThisTurn = false;
    mLastTurnProjectId = detectActiveProjectId() > 0 ? detectActiveProjectId() : mCurrentSessionProjectId;
    mLastTurnUserText = sub.displayMarkdown;
    mTurnFinalImages.clear();
    mTurnFinalFiles.clear();
    mCurrentTurnStagedActionIds.clear();
    // Persist session asynchronously on AiDbWorker so clicking "Send" and the spinner never stall!
    scheduleSessionSave(60);
    setBusy(true);
    sendChatCompletionRequest();
}

void AiChatSessionPane::previewAttachedLocalFile(const QString &filePath)
{
    const QFileInfo fi(filePath);
    if (!fi.exists() || !fi.isFile()) {
        appendSystemNote(tr("Прикреплённый файл не найден на диске: %1").arg(filePath.toHtmlEscaped()), true);
        return;
    }
    const QString ext = fi.suffix().toLower();
    auto isImgExt = [](const QString &e) {
        return e == QLatin1String("png") || e == QLatin1String("jpg") ||
               e == QLatin1String("jpeg") || e == QLatin1String("bmp") ||
               e == QLatin1String("webp");
    };

    // If user clicked an attached image, open ALL attached images as a swipeable Lightbox gallery starting at this image!
    if (isImgExt(ext)) {
        QList<AiChatImageItem> gal;
        int startIdx = 0;
        const QString targetNorm = QDir::cleanPath(filePath).toLower();
        for (const QString &fp : mAttachedLocalFiles) {
            const QFileInfo itemFi(fp);
            if (!itemFi.exists() || !isImgExt(itemFi.suffix().toLower())) continue;
            if (QDir::cleanPath(fp).toLower() == targetNorm) startIdx = gal.size();
            gal.append(AiChatImageItem{fp, itemFi.fileName(), QStringLiteral("attached")});
        }
        if (!gal.isEmpty()) {
            openGalleryAt(gal, startIdx);
            return;
        }
    }

    if (ext == QLatin1String("ifc")) {
        openArtifactContextually(filePath, fi.fileName());
        return;
    }

    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") || ext == QLatin1String("pdf")) {
        previewDeliverableFile(filePath, fi.fileName());
        return;
    }
    if (ext == QLatin1String("txt")) {
        QFile f(filePath);
        if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            AiMarkdownViewerDialog mdDlg(fi.fileName(), this);
            mdDlg.viewer()->setMarkdown(QString::fromUtf8(f.read(200000)), false);
            mdDlg.viewer()->setEditable(false);
            mdDlg.exec();
            return;
        }
    }
    openLocalFileOrViewer(filePath, fi.fileName());
}

void AiChatSessionPane::previewAttachedPlot(int plotId, const QString &label)
{
    if (plotId <= 0) return;
    QString ext;
    {
        AiHostDocumentInfo docInfo;
        if (AiHostRegistry::host()->getDocumentInfo(plotId, docInfo)) {
            ext = docInfo.extension.trimmed().toLower();
        }
    }
    const bool canLightbox = (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") ||
                              ext == QLatin1String("pdf") || ext == QLatin1String("png") ||
                              ext == QLatin1String("jpg") || ext == QLatin1String("jpeg") ||
                              ext == QLatin1String("bmp") || ext == QLatin1String("webp"));
    if (canLightbox) {
        if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
            QString cachedPath;
            quint64 dwgId = 0;
            bool needsCleanup = false;
            const bool ready = AiDwgEngine::prepareCachedPlotDwg(plotId, cachedPath, &dwgId, &needsCleanup);
            QJsonObject xMap;
            QJsonArray xMeta;
            QString supportDir;
            QJsonArray compMeta;
            if (ready) {
                AiDwgEngine::resolveVProjectXrefsCached(plotId, xMap, xMeta, nullptr, dwgId);
                AiHostRegistry::host()->resolveDrawingCompanionFiles(plotId, supportDir, compMeta, nullptr, dwgId);
            }
            if (ready) {
                const QString previewKey = QStringLiteral("plot:%1").arg(plotId);
                if (mActivePreviewPath == previewKey) {
                    return;
                }
                const quint64 prevToken = ++mPreviewRunToken;
                mActivePreviewPath = previewKey;
                const QString absDwgPath = QFileInfo(cachedPath).absoluteFilePath();
                const QString baseCap = QStringLiteral("#%1 %2").arg(plotId).arg(label);
                QJsonObject pArgs{
                    {QStringLiteral("file_path"), absDwgPath},
                    {QStringLiteral("max_layouts"), 8},
                    {QStringLiteral("max_px"), 2200},
                    {QStringLiteral("time_budget_ms"), 8000},
                    {QStringLiteral("skip_vision_base64"), true}
                };
                if (!xMap.isEmpty()) pArgs.insert(QStringLiteral("xref_map"), xMap);
                if (!supportDir.isEmpty()) pArgs.insert(QStringLiteral("support_dirs"), QJsonArray{supportDir});
                QPointer<AiChatSessionPane> guard(this);
                if (mStatusLabel) {
                    mStatusLabel->setText(tr("⏳ Подготовка превью чертежа #%1…").arg(plotId));
                }
                QThread *worker = QThread::create([guard, prevToken, pArgs, absDwgPath, plotId, baseCap]() {
                    const QJsonObject ren = AiDwgEngine::renderDwgPreview(pArgs);
                    QList<AiChatImageItem> gal;
                    if (ren.value(QStringLiteral("ok")).toBool()) {
                        const QJsonArray imgs = ren.value(QStringLiteral("result")).toObject().value(QStringLiteral("images")).toArray();
                        for (const QJsonValue &v : imgs) {
                            const QJsonObject o = v.toObject();
                            const QString imgP = o.value(QStringLiteral("image_path")).toString();
                            const QString lay = o.value(QStringLiteral("layout")).toString();
                            if (!imgP.isEmpty() && QFileInfo::exists(imgP)) {
                                AiChatImageItem item;
                                item.filePath = imgP;
                                item.caption = lay.isEmpty() ? baseCap : QStringLiteral("%1 · %2").arg(baseCap, lay);
                                item.sourceTool = QStringLiteral("render_dwg_preview");
                                item.sourceDwgPath = absDwgPath;
                                item.sourcePlotId = plotId;
                                item.sourceLayout = lay;
                                item.sourceDocumentPath = absDwgPath;
                                gal.append(item);
                            }
                        }
                    }
                    QMetaObject::invokeMethod(QCoreApplication::instance(), [guard, prevToken, plotId, gal]() {
                        if (!guard || prevToken != guard->mPreviewRunToken) return;
                        guard->mActivePreviewPath.clear();
                        if (!guard->mBusy) guard->updateIdleStatusLabel();
                        if (!gal.isEmpty()) {
                            guard->openGalleryAt(gal, 0);
                        } else {
                            guard->onAnchorClicked(QUrl(QStringLiteral("vproject://plot/%1").arg(plotId)));
                        }
                    }, Qt::QueuedConnection);
                });
                connect(worker, &QThread::finished, worker, &QObject::deleteLater);
                worker->start();
                return;
            }
        } else {
            const QString tmpPath = QDir(sessionMediaDir()).filePath(QStringLiteral("attached_plot_%1.%2").arg(plotId).arg(ext));
            bool ready = QFileInfo::exists(tmpPath) && QFileInfo(tmpPath).size() > 0;
            if (!ready) {
                QApplication::setOverrideCursor(Qt::WaitCursor);
                ready = AiHostRegistry::host()->downloadDocumentFile(plotId, tmpPath) && QFileInfo::exists(tmpPath) && QFileInfo(tmpPath).size() > 0;
                QApplication::restoreOverrideCursor();
            }
            if (ready) {
                previewDeliverableFile(tmpPath, QStringLiteral("#%1 %2").arg(plotId).arg(label));
                return;
            }
        }
    }
    onAnchorClicked(QUrl(QStringLiteral("vproject://plot/%1").arg(plotId)));
}

void AiChatSessionPane::revealFileInExplorer(const QString &filePath)
{
    const QFileInfo fi(filePath);
    if (!fi.exists()) {
        if (!interceptArtifactAction(QStringLiteral("missing_file"), filePath)) {
            appendSystemNote(tr("Файл не найден: %1").arg(filePath.toHtmlEscaped()), true);
        }
        return;
    }
    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    if (interceptArtifactAction(QStringLiteral("reveal_in_folder"), absPath)) {
        return;
    }
    const QString nativePath = QDir::toNativeSeparators(absPath);
#ifdef Q_OS_WIN
    QProcess::startDetached(QStringLiteral("explorer.exe"), QStringList{QStringLiteral("/select,"), nativePath});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(fi.absolutePath()));
#endif
}

int AiChatSessionPane::lastAssistantEntryIndex() const
{
    for (int i = mTranscript.size() - 1; i >= 0; --i) {
        const auto &e = mTranscript.at(i);
        if (e.kind == AiTranscriptEntry::Kind::Message && !e.isUser && !e.rawText.trimmed().isEmpty()) {
            return i;
        }
    }
    return -1;
}

void AiChatSessionPane::recordTurnFinalVisualsAndFiles(const QString &toolName,
                                                      const QList<AiChatImageItem> &imgs,
                                                      const QList<AiChatFileCard> &files,
                                                      const QString &sourceInputPath,
                                                      const QStringList &extraSupersedeKeys)
{
    // Internal magnifying-glass node zooms (render_dwg_region) stay on their tool log line ("🖼 вид")
    // without overwriting the clean final full-sheet render!
    const bool isZoomOnlyCrop = (toolName == QLatin1String("render_dwg_region") && files.isEmpty());

    auto normKey = [](const QString &p) -> QString {
        const QString t = p.trimmed();
        if (t.isEmpty()) return QString();
        if (t.startsWith(QLatin1String("plot:"), Qt::CaseInsensitive) ||
            t.startsWith(QLatin1String("gen:"), Qt::CaseInsensitive) ||
            t.startsWith(QLatin1String("local:"), Qt::CaseInsensitive)) return t.toLower();
        return QDir::cleanPath(t).toLower();
    };

    QSet<QString> supersedeKeys;
    const QString srcKey = normKey(sourceInputPath);
    if (!srcKey.isEmpty()) supersedeKeys.insert(srcKey);
    for (const QString &ek : extraSupersedeKeys) {
        const QString nk = normKey(ek);
        if (!nk.isEmpty()) supersedeKeys.insert(nk);
    }
    for (const auto &fc : files) {
        const QString fk = normKey(fc.filePath);
        if (!fk.isEmpty()) supersedeKeys.insert(fk);
        const QString tk = normKey(fc.targetKey);
        if (!tk.isEmpty()) supersedeKeys.insert(tk);
    }
    for (const auto &im : imgs) {
        if (!im.targetKey.isEmpty()) supersedeKeys.insert(normKey(im.targetKey));
    }

    QList<AiChatImageItem> effectiveImgs = imgs;
    QList<AiChatFileCard> effectiveFiles;
    for (const AiChatFileCard &fc : files) if (!fc.isInput) effectiveFiles.append(fc);

    if (!effectiveFiles.isEmpty()) {
        // Attach sourceTool & sourceInputPath lineage when not already populated
        for (auto &fc : effectiveFiles) {
            if (fc.sourceTool.isEmpty()) fc.sourceTool = toolName;
        }
        if (!srcKey.isEmpty()) {
            const QString srcClean = QDir::cleanPath(sourceInputPath.trimmed());
            for (auto &fc : effectiveFiles) {
                if (fc.sourceInputPath.isEmpty() &&
                    QDir::cleanPath(fc.filePath.trimmed()).compare(srcClean, Qt::CaseInsensitive) != 0) {
                    fc.sourceInputPath = srcClean;
                }
            }
        }
        // First prune obsolete files from EARLIER steps only (never let sibling outputs from
        // the same tool call — e.g. build_gost_docx returning both .pdf and .docx — delete each other!).
        QSet<QString> batchKinds;
        for (const auto &fc : effectiveFiles) {
            if (!fc.kind.isEmpty()) batchKinds.insert(fc.kind.toLower());
        }
        QStringList inheritedTargetKeys;
        for (int i = mTurnFinalFiles.size() - 1; i >= 0; --i) {
            const auto &ex = mTurnFinalFiles.at(i);
            const QString exKey = normKey(ex.filePath);
            const QString exTk = normKey(ex.targetKey);
            const bool sameKind = ex.kind.isEmpty() || batchKinds.contains(ex.kind.toLower());
            const bool samePathOrChain = sameKind && !exKey.isEmpty() && supersedeKeys.contains(exKey);
            const bool sameLogicalDoc = sameKind && !exTk.isEmpty() &&
                                        supersedeKeys.contains(exTk);
            bool matchesAnyNewCard = false;
            for (const auto &nfc : effectiveFiles) {
                if (cardsRepresentSameDeliverable(ex, nfc)) {
                    matchesAnyNewCard = true;
                    break;
                }
            }
            if (samePathOrChain || sameLogicalDoc || matchesAnyNewCard) {
                if (!exTk.isEmpty()) {
                    supersedeKeys.insert(exTk);
                    inheritedTargetKeys.append(ex.targetKey);
                }
                if (!exKey.isEmpty()) {
                    supersedeKeys.insert(exKey);
                }
                mTurnFinalFiles.removeAt(i);
            }
        }
        if (!inheritedTargetKeys.isEmpty()) {
            const QString canonicalInherited = inheritedTargetKeys.first();
            for (auto &fc : effectiveFiles) {
                if (fc.targetKey.isEmpty()) fc.targetKey = canonicalInherited;
            }
            for (auto &im : effectiveImgs) {
                if (im.targetKey.isEmpty()) im.targetKey = canonicalInherited;
            }
        }
        QSet<QString> presentPaths;
        for (const auto &ex : mTurnFinalFiles) presentPaths.insert(normKey(ex.filePath));
        for (const auto &fc : effectiveFiles) {
            const QString fk = normKey(fc.filePath);
            if (!fk.isEmpty() && presentPaths.contains(fk)) continue;
            mTurnFinalFiles.append(fc);
            if (!fk.isEmpty()) presentPaths.insert(fk);
        }
    }

    if (!effectiveImgs.isEmpty() && !isZoomOnlyCrop) {
        // Prune previews belonging to any earlier superseded targetKey, source DWG, or plot ID.
        if (!supersedeKeys.isEmpty()) {
            for (int i = mTurnFinalImages.size() - 1; i >= 0; --i) {
                const QString existingKey = normKey(mTurnFinalImages.at(i).targetKey);
                const QString existingDwg = normKey(mTurnFinalImages.at(i).sourceDwgPath);
                const QString existingPlot = mTurnFinalImages.at(i).sourcePlotId > 0
                    ? QStringLiteral("plot:%1").arg(mTurnFinalImages.at(i).sourcePlotId)
                    : QString();
                if ((!existingKey.isEmpty() && supersedeKeys.contains(existingKey)) ||
                    (!existingDwg.isEmpty() && supersedeKeys.contains(existingDwg)) ||
                    (!existingPlot.isEmpty() && supersedeKeys.contains(existingPlot))) {
                    mTurnFinalImages.removeAt(i);
                }
            }
        }

        // If this drawing has formatted Paper Space sheet(s), prefer them in the final summary gallery
        // instead of duplicating every drawing with a raw Model-space card right beside its GOST sheet.
        bool hasPrimarySheet = false;
        for (const auto &im : effectiveImgs) {
            if (!im.isAuxiliaryModel) {
                hasPrimarySheet = true;
                break;
            }
        }

        QSet<QString> existingImgPaths;
        for (const auto &im : effectiveImgs) {
            if (hasPrimarySheet && im.isAuxiliaryModel) continue;
            const QString ik = normKey(im.filePath);
            if (ik.isEmpty() || existingImgPaths.contains(ik)) continue;
            if (mTurnFinalImages.size() < 64) {
                mTurnFinalImages.append(im);
                existingImgPaths.insert(ik);
            }
        }
    }
}

void AiChatSessionPane::flushTurnFinalVisualsIfAny()
{
    if (!mCurrentTurnStagedActionIds.isEmpty() && (!mTurnFinalImages.isEmpty() || !mTurnFinalFiles.isEmpty())) {
        QHash<QString, QString> activeDraftByLocalTarget;
        for (const AiStagedAction &act : mStagedActions) {
            if (!mCurrentTurnStagedActionIds.contains(act.id)) {
                continue;
            }
            if (act.toolName == QLatin1String("save_local_file")) {
                const QString tgt = QDir::cleanPath(act.arguments.value(QStringLiteral("target_path")).toString().trimmed()).toLower();
                const QString draft = QDir::cleanPath(act.arguments.value(QStringLiteral("file_path")).toString().trimmed()).toLower();
                if (!tgt.isEmpty() && !draft.isEmpty()) {
                    activeDraftByLocalTarget.insert(QStringLiteral("local:%1").arg(tgt), draft);
                }
            }
        }
        if (!activeDraftByLocalTarget.isEmpty()) {
            for (int i = mTurnFinalFiles.size() - 1; i >= 0; --i) {
                const QString tk = mTurnFinalFiles.at(i).targetKey.trimmed().toLower();
                if (activeDraftByLocalTarget.contains(tk)) {
                    const QString fp = QDir::cleanPath(mTurnFinalFiles.at(i).filePath.trimmed()).toLower();
                    if (fp != activeDraftByLocalTarget.value(tk)) {
                        mTurnFinalFiles.removeAt(i);
                    }
                }
            }
            for (int i = mTurnFinalImages.size() - 1; i >= 0; --i) {
                const QString tk = mTurnFinalImages.at(i).targetKey.trimmed().toLower();
                if (activeDraftByLocalTarget.contains(tk)) {
                    const QString srcDwg = QDir::cleanPath(mTurnFinalImages.at(i).sourceDwgPath.trimmed()).toLower();
                    if (!srcDwg.isEmpty() && srcDwg != activeDraftByLocalTarget.value(tk)) {
                        mTurnFinalImages.removeAt(i);
                    }
                }
            }
        }
        notifySessionFilesChanged();
    }
    if (mTurnFinalImages.isEmpty() && mTurnFinalFiles.isEmpty()) return;
    AiTranscriptEntry e;
    e.kind = AiTranscriptEntry::Kind::Message;
    e.roleTitle = tr("Итоговый результат");
    e.rawText = QString();
    e.isUser = false;
    e.images = mTurnFinalImages;
    e.files = mTurnFinalFiles;
    mTurnFinalImages.clear();
    mTurnFinalFiles.clear();
    const bool needsRerender = applyDeliverableVersioningAcrossTurns(e.files);
    const int entryIdx = mTranscript.size();
    mTranscript.append(e);
    if (mChatView) {
        if (needsRerender) {
            rerenderTranscript();
        } else {
            appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
                e, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
        }
        mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
    }
    updateDeliverablesBar();
    notifySessionFilesChanged();
}

bool AiChatSessionPane::applyDeliverableVersioningAcrossTurns(QList<AiChatFileCard> &newFiles)
{
    AiScopedGuiOperation guiOp(QStringLiteral("ui_publish_deliverables"), mCurrentSessionId);
    if (newFiles.isEmpty()) return false;
    bool supersededAny = false;
    ++mDeliverablesTurnCounter;

    for (auto &fc : newFiles) {
        if (fc.filePath.trimmed().isEmpty()) continue;

        const AiDeliverablePublishResult pub = mDeliverables.publish(publishInputFromCard(fc, mDeliverablesTurnCounter));
        fc.slotId = pub.slotId;
        fc.versionNum = qMax(1, pub.versionNum);
        fc.superseded = false;
        if (const auto *slot = mDeliverables.findSlotById(pub.slotId)) {
            if (fc.targetKey.isEmpty() && !slot->targetKey.isEmpty()) {
                fc.targetKey = slot->targetKey;
            }
        }

        QSet<QString> supersededPaths;
        for (const QString &sp : pub.supersededFilePaths) {
            supersededPaths.insert(QDir::cleanPath(sp).toLower());
        }

        for (auto &entry : mTranscript) {
            bool entryTouched = false;
            for (auto &oldFc : entry.files) {
                if (oldFc.superseded) continue;
                const QString oldPathNorm = QDir::cleanPath(oldFc.filePath.trimmed()).toLower();
                const bool sameSlot = !pub.slotId.isEmpty() && !oldFc.slotId.isEmpty() &&
                                      oldFc.slotId.compare(pub.slotId, Qt::CaseInsensitive) == 0;
                const bool inSupersededPaths = !oldPathNorm.isEmpty() && supersededPaths.contains(oldPathNorm);
                if (!sameSlot && !inSupersededPaths && !cardsRepresentSameDeliverable(oldFc, fc)) continue;

                oldFc.slotId = pub.slotId;
                if (oldFc.versionNum <= 0) oldFc.versionNum = 1;
                oldFc.superseded = true;
                supersededAny = true;
                entryTouched = true;
            }
            // If an earlier "Итоговый результат" block now has ALL of its files superseded,
            // downgrade its header title so scrolling up never shows 10 competing "Итоговый результат" blocks!
            if (entryTouched && !entry.files.isEmpty() &&
                entry.roleTitle == tr("Итоговый результат")) {
                bool anyStillActive = false;
                for (const auto &fcheck : entry.files) {
                    if (!fcheck.superseded) { anyStillActive = true; break; }
                }
                if (!anyStillActive) {
                    entry.roleTitle = tr("Промежуточный результат (заменён)");
                }
            }
        }
    }

    const QStringList anomalies = mDeliverables.detectAnomalies();
    for (const QString &warn : anomalies) {
        qWarning().noquote() << QStringLiteral("[AiDeliverables] anomaly:") << warn;
    }
    const QList<QJsonObject> structuredAnomalies = mDeliverables.detectStructuredAnomalies(/*checkDiskExistence=*/false);
    for (const QJsonObject &sa : structuredAnomalies) {
        AiRuntimeTelemetry::instance().recordDeliverableAnomaly(
            mCurrentSessionId,
            QString::fromUtf8(QJsonDocument(sa).toJson(QJsonDocument::Compact)));
    }
    return supersededAny;
}

void AiChatSessionPane::reconcileDeliverableVersioning()
{
    // If mDeliverables wasn't persisted (legacy session or direct transcript edit), rebuild it chronologically
    // from mTranscript so legacy multi-iteration sessions immediately collapse to ONLY their latest final files.
    const bool rebuildRegistry = mDeliverables.isEmpty();
    if (rebuildRegistry) {
        mDeliverablesTurnCounter = 0;
    }

    for (int i = 0; i < mTranscript.size(); ++i) {
        auto &curFiles = mTranscript[i].files;
        if (curFiles.isEmpty()) continue;
        if (rebuildRegistry) ++mDeliverablesTurnCounter;

        for (auto &fc : curFiles) {
            if (fc.filePath.trimmed().isEmpty()) continue;
            if (rebuildRegistry) {
                const AiDeliverablePublishResult pub = mDeliverables.publish(publishInputFromCard(fc, mDeliverablesTurnCounter));
                fc.slotId = pub.slotId;
                fc.versionNum = qMax(1, pub.versionNum);
                fc.superseded = false;
                QSet<QString> supersededPaths;
                for (const QString &sp : pub.supersededFilePaths) {
                    supersededPaths.insert(QDir::cleanPath(sp).toLower());
                }
                for (int p = 0; p < i; ++p) {
                    auto &prevEntry = mTranscript[p];
                    bool entryTouched = false;
                    for (auto &oldFc : prevEntry.files) {
                        if (oldFc.superseded) continue;
                        const QString oldPathNorm = QDir::cleanPath(oldFc.filePath.trimmed()).toLower();
                        const bool sameSlot = !pub.slotId.isEmpty() && !oldFc.slotId.isEmpty() &&
                                              oldFc.slotId.compare(pub.slotId, Qt::CaseInsensitive) == 0;
                        if (!sameSlot && !supersededPaths.contains(oldPathNorm) && !cardsRepresentSameDeliverable(oldFc, fc)) {
                            continue;
                        }
                        oldFc.slotId = pub.slotId;
                        if (oldFc.versionNum <= 0) oldFc.versionNum = 1;
                        oldFc.superseded = true;
                        entryTouched = true;
                    }
                    if (entryTouched && !prevEntry.files.isEmpty() &&
                        prevEntry.roleTitle == tr("Итоговый результат")) {
                        bool anyStillActive = false;
                        for (const auto &fcheck : prevEntry.files) {
                            if (!fcheck.superseded) { anyStillActive = true; break; }
                        }
                        if (!anyStillActive) {
                            prevEntry.roleTitle = tr("Промежуточный результат (заменён)");
                        }
                    }
                }
            } else {
                // Ensure transcript flags stay synced with loaded mDeliverables
                const QString sid = !fc.slotId.isEmpty()
                    ? fc.slotId
                    : mDeliverables.findSlotIdByFilePath(fc.filePath);
                if (const auto *slot = mDeliverables.findSlotById(sid)) {
                    fc.slotId = slot->slotId;
                    const bool isCurrent = QDir::cleanPath(slot->current.filePath)
                        .compare(QDir::cleanPath(fc.filePath), Qt::CaseInsensitive) == 0;
                    fc.superseded = !isCurrent;
                    if (isCurrent) fc.versionNum = slot->current.versionNum;
                }
            }
        }
    }
}

void AiChatSessionPane::updateDeliverablesBar()
{
    if (!mDeliverablesBar || !mDeliverablesLayout) return;

    // Clear previous widgets cleanly
    while (QLayoutItem *item = mDeliverablesLayout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->deleteLater();
            delete item;
        } else if (QLayout *sub = item->layout()) {
            while (QLayoutItem *si = sub->takeAt(0)) {
                if (QWidget *sw = si->widget()) sw->deleteLater();
                delete si;
            }
            delete sub; // sub == item; deleting both causes double-free crash
        } else {
            delete item;
        }
    }

    // Backfill mDeliverables if caller/test populated mTranscript directly without flushTurnFinalVisualsIfAny()
    if (mDeliverables.isEmpty()) {
        bool anyTranscriptFiles = false;
        for (const auto &e : mTranscript) {
            if (!e.files.isEmpty()) { anyTranscriptFiles = true; break; }
        }
        if (anyTranscriptFiles) {
            reconcileDeliverableVersioning();
        }
    }

    // Single Source of Truth: read EXCLUSIVELY from mDeliverables.activeSlots(true)
    const QList<AiDeliverableSlot> allSlots = mDeliverables.activeSlots(true);
    const int totalActive = allSlots.size();
    const int supersededCount = mDeliverables.totalSupersededCount();

    if (allSlots.isEmpty()) {
        mDeliverablesBar->setVisible(false);
        return;
    }

    auto formatBytes = [](qint64 sz) -> QString {
        return sz >= 1024 * 1024
            ? QStringLiteral("%1 МБ").arg(sz / (1024.0 * 1024.0), 0, 'f', 1)
            : QStringLiteral("%1 КБ").arg(qMax<qint64>(1, sz / 1024));
    };

    const int visibleCount = qMin(allSlots.size(), 3);
    for (int sIdx = 0; sIdx < visibleCount; ++sIdx) {
        const AiDeliverableSlot &slot = allSlots.at(sIdx);
        const AiDeliverableRevision &rev = slot.current;
        const QFileInfo fi(rev.filePath);
        const QString ext = fi.suffix().toLower();
        const QString draft = draftTargetName(rev.filePath);
        const QString dispName = !draft.isEmpty() ? draft : (rev.label.isEmpty() ? fi.fileName() : rev.label);
        const QString verTag = !draft.isEmpty()
            ? tr("Черновик")
            : rev.versionNum >= 2
            ? tr("✓ Финал (v%1)").arg(rev.versionNum)
            : tr("✓ Итог");
        const QString icon = (ext == QLatin1String("pdf")) ? QStringLiteral("📕")
            : ((ext == QLatin1String("docx") || ext == QLatin1String("doc")) ? QStringLiteral("📄")
            : ((ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) ? QStringLiteral("📊")
            : ((ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) ? QStringLiteral("📐")
            : ((ext == QLatin1String("ifc")) ? QStringLiteral("🧊") : QStringLiteral("📎")))));
        const qint64 sz = rev.sizeBytes > 0 ? rev.sizeBytes : fi.size();

        auto *row = new QHBoxLayout();
        row->setSpacing(5);
        row->setContentsMargins(0, 0, 0, 0);

        auto *lbl = new QLabel(QStringLiteral("<b>%1</b> · %2 %3 (%4)")
                                   .arg(verTag.toHtmlEscaped(), icon, dispName.toHtmlEscaped(), formatBytes(sz)),
                               mDeliverablesBar);
        lbl->setTextFormat(Qt::RichText);
        lbl->setToolTip(QStringLiteral("%1\nСлот: %2 (версия %3)")
                            .arg(QDir::toNativeSeparators(fi.absoluteFilePath()), slot.slotId)
                            .arg(qMax(1, rev.versionNum)));
        lbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        row->addWidget(lbl, 1);

        const QString openLbl = (ext == QLatin1String("pdf")) ? tr("↗ Открыть PDF")
            : ((ext == QLatin1String("docx") || ext == QLatin1String("doc")) ? tr("↗ Открыть Word")
            : ((ext == QLatin1String("xlsx") || ext == QLatin1String("xls")) ? tr("↗ Открыть Excel")
            : ((ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) ? tr("↗ Открыть DWG")
            : tr("↗ Открыть"))));
        const QString absPath = fi.absoluteFilePath();
        const QString cap = dispName;

        auto *openBtn = new QPushButton(openLbl, mDeliverablesBar);
        openBtn->setObjectName(QStringLiteral("aiDeliverablePrimaryBtn"));
        openBtn->setCursor(Qt::PointingHandCursor);
        connect(openBtn, &QPushButton::clicked, this, [this, absPath, cap]() {
            openArtifactContextually(absPath, cap, true);
        });
        row->addWidget(openBtn);

        if (ext == QLatin1String("pdf") || ext == QLatin1String("dwg") || ext == QLatin1String("dxf") ||
            ext == QLatin1String("docx") || ext == QLatin1String("xlsx") || ext == QLatin1String("ifc") ||
            ext == QLatin1String("md")) {
            auto *prevBtn = new QPushButton(tr("Превью"), mDeliverablesBar);
            prevBtn->setIcon(AiDialogTheme::buttonIcon(AiIcon::Eye, isDarkTheme(), false, 13));
            prevBtn->setCursor(Qt::PointingHandCursor);
            connect(prevBtn, &QPushButton::clicked, this, [this, absPath, cap, ext]() {
                if (mSidePreviewAvailable && AiArtifactPreviewPane::canPreview(absPath)) {
                    emit previewInSidePaneRequested(absPath);
                    return;
                }
                if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf") || ext == QLatin1String("pdf")) {
                    previewDeliverableFile(absPath, cap);
                } else {
                    openArtifactContextually(absPath, cap, false);
                }
            });
            row->addWidget(prevBtn);
        }

        if (!slot.history.isEmpty()) {
            auto *histBtn = new QToolButton(mDeliverablesBar);
            histBtn->setObjectName(QStringLiteral("aiDeliverableHistoryBtn"));
            histBtn->setText(tr("v1–%1").arg(slot.history.size()));
            histBtn->setStyleSheet(QStringLiteral("QToolButton#aiDeliverableHistoryBtn { padding: 1px 14px 1px 6px; }"));
            histBtn->setToolTip(tr("История промежуточных версий (%1) — нажмите, чтобы открыть предыдущую ревизию")
                                    .arg(slot.history.size()));
            histBtn->setPopupMode(QToolButton::InstantPopup);
            histBtn->setCursor(Qt::PointingHandCursor);
            auto *histMenu = new QMenu(histBtn);
            for (int hi = slot.history.size() - 1; hi >= 0; --hi) {
                const auto &hr = slot.history.at(hi);
                const QFileInfo hfi(hr.filePath);
                const QString hName = hr.label.isEmpty() ? hfi.fileName() : hr.label;
                const QString hPath = hfi.exists() ? hfi.absoluteFilePath() : hr.filePath;
                QAction *act = histMenu->addAction(tr("v%1 · %2").arg(qMax(1, hr.versionNum)).arg(hName));
                act->setEnabled(hfi.exists());
                connect(act, &QAction::triggered, this, [this, hPath, hName]() {
                    openArtifactContextually(hPath, hName, true);
                });
            }
            histBtn->setMenu(histMenu);
            row->addWidget(histBtn);
        }

        auto *dirBtn = new QPushButton(QStringLiteral("📁"), mDeliverablesBar);
        dirBtn->setToolTip(tr("Показать в папке"));
        dirBtn->setCursor(Qt::PointingHandCursor);
        dirBtn->setFixedWidth(28);
        connect(dirBtn, &QPushButton::clicked, this, [this, absPath]() {
            revealFileInExplorer(absPath);
        });
        row->addWidget(dirBtn);

        mDeliverablesLayout->addLayout(row);
    }

    if (totalActive > visibleCount) {
        auto *moreLbl = new QLabel(tr("Ещё актуальных файлов: %1 (все — в панели «Превью»)")
                                       .arg(totalActive - visibleCount),
                                   mDeliverablesBar);
        moreLbl->setWordWrap(true);
        mDeliverablesLayout->addWidget(moreLbl);
    }
    if (supersededCount > 0) {
        mDeliverablesBar->setToolTip(
            tr("Показаны только финальные версии документов (промежуточных итераций скрыто в истории: %1).").arg(supersededCount));
    } else {
        mDeliverablesBar->setToolTip(QString());
    }
    mDeliverablesBar->setVisible(true);
}

void AiChatSessionPane::exportMessageToWord(int entryIndex)
{
    if (entryIndex < 0 || entryIndex >= mTranscript.size()) return;
    const auto &te = mTranscript.at(entryIndex);
    if (te.rawText.trimmed().isEmpty()) return;

    const QString defName = QStringLiteral("Отчёт_ИИ_%1.docx")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm")));
    const QString outPath = QFileDialog::getSaveFileName(
        this,
        tr("Сохранить ответ ИИ в Word (ГОСТ)"),
        QDir::home().filePath(defName),
        tr("Документ Word (*.docx)"));
    if (outPath.isEmpty()) return;

    const QJsonArray blocks = AiTranscriptRenderer::markdownToDocxBlocks(te.rawText);
    const QJsonObject res = AiCadOfficeEngine::buildGostDocx(QJsonObject{
        {"output_path", outPath},
        {"title", mCurrentSessionTitle.isEmpty() ? tr("Инженерный отчёт ИИ-помощника") : mCurrentSessionTitle},
        {"with_frame", true},
        {"blocks", blocks}
    });
    if (res.value("ok").toBool()) {
        const QString finalPath = res.value("result").toObject().value("output_path").toString(outPath);
        appendSystemNote(tr("📄 Ответ сохранён в Word: <a href=\"file:///%1\">%2</a>")
                             .arg(QString(finalPath).replace('\\', '/').toHtmlEscaped(),
                                  QFileInfo(finalPath).fileName().toHtmlEscaped()));
        QDesktopServices::openUrl(QUrl::fromLocalFile(finalPath));
    } else {
        appendSystemNote(tr("Ошибка экспорта в Word: %1").arg(res.value("error").toString().toHtmlEscaped()), true);
    }
}

void AiChatSessionPane::exportMessageToMarkdown(int entryIndex)
{
    if (entryIndex < 0 || entryIndex >= mTranscript.size()) return;
    const auto &te = mTranscript.at(entryIndex);
    if (te.rawText.trimmed().isEmpty()) return;

    const QString defName = QStringLiteral("Отчёт_ИИ_%1.md")
                                .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmm")));
    const QString outPath = QFileDialog::getSaveFileName(
        this,
        tr("Сохранить ответ ИИ в Markdown"),
        QDir::home().filePath(defName),
        tr("Markdown (*.md);;Текстовый файл (*.txt)"));
    if (outPath.isEmpty()) return;

    QFile f(outPath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Text | QIODevice::Truncate)) {
        f.write(te.rawText.toUtf8());
        f.close();
        appendSystemNote(tr("📝 Ответ сохранён в Markdown: <a href=\"file:///%1\">%2</a>")
                             .arg(QString(outPath).replace('\\', '/').toHtmlEscaped(),
                                  QFileInfo(outPath).fileName().toHtmlEscaped()));
    }
}

void AiChatSessionPane::extractToolVisualsAndFiles(const QString &toolName,
                                                  const QJsonObject &resObj,
                                                  const QJsonArray &visionImages,
                                                  const QString &mediaDir,
                                                  QList<AiChatImageItem> &imagesOut,
                                                  QList<AiChatFileCard> &filesOut)
{
    QSet<QString> seenImgPaths;
    QSet<QString> seenFilePaths;

    auto isImageExt = [](const QString &ext) {
        return ext == QLatin1String("png") || ext == QLatin1String("jpg") ||
               ext == QLatin1String("jpeg") || ext == QLatin1String("bmp") ||
               ext == QLatin1String("webp");
    };
    auto isDeliverableExt = [&](const QString &ext) {
        if (toolName == QLatin1String("write_workspace_file")) return true; // no extension whitelist
        return ext == QLatin1String("docx") || ext == QLatin1String("doc") || ext == QLatin1String("rtf") ||
               ext == QLatin1String("xlsx") || ext == QLatin1String("xls") ||
               ext == QLatin1String("pdf") || ext == QLatin1String("dwg") ||
               ext == QLatin1String("dxf") || ext == QLatin1String("svg") ||
               ext == QLatin1String("ifc") || ext == QLatin1String("md") ||
               ext == QLatin1String("las") || ext == QLatin1String("scr") || ext == QLatin1String("lsp") ||
               ext == QLatin1String("dcl") || ext == QLatin1String("lin") || ext == QLatin1String("pat") ||
               ext == QLatin1String("ctb") || ext == QLatin1String("stb") || ext == QLatin1String("dwt") ||
               ext == QLatin1String("csv") || ext == QLatin1String("json") || ext == QLatin1String("txt") ||
               ext == QLatin1String("xml") || ext == QLatin1String("yaml") || ext == QLatin1String("yml") ||
               ext == QLatin1String("py") || ext == QLatin1String("bat") || ext == QLatin1String("cmd") ||
               ext == QLatin1String("zip") ||
               ext == QLatin1String("step") || ext == QLatin1String("stp") ||
               ext == QLatin1String("iges") || ext == QLatin1String("igs") ||
               ext == QLatin1String("stl") || ext == QLatin1String("obj");
    };

    // Resolve primary deliverable path & clean human display name (for multi-file disambiguation & captions)
    QString primaryPath = resObj.value("staged_file_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("output_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("file_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("ifc_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("output_ifc_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("booklet_pdf_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("album_pdf_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("merged_dwg_path").toString().trimmed();
    if (primaryPath.isEmpty()) primaryPath = resObj.value("spec_dwg_path").toString().trimmed();

    const int resPlotId = resObj.value(QStringLiteral("plot_id")).toInt(
        resObj.value(QStringLiteral("_orig_plot_id")).toInt(0));
    QString primaryTargetKey;
    QString primaryDisplayName;
    if (resPlotId > 0) {
        primaryTargetKey = QStringLiteral("plot:%1").arg(resPlotId);
    }
    if (!primaryPath.isEmpty()) {
        const QFileInfo pfi(QDir::cleanPath(primaryPath));
        if (isDeliverableExt(pfi.suffix().toLower())) {
            if (primaryTargetKey.isEmpty()) {
                primaryTargetKey = QDir::cleanPath(primaryPath).toLower();
            }
            primaryDisplayName = pfi.fileName();
        }
    }

    auto addImage = [&](const QString &rawPath, const QString &caption, bool auxModel = false) {
        const QString p = QDir::cleanPath(rawPath.trimmed());
        if (p.isEmpty() || !QFileInfo::exists(p) || seenImgPaths.contains(p.toLower())) return;
        const QString ext = QFileInfo(p).suffix().toLower();
        if (!isImageExt(ext)) return;
        seenImgPaths.insert(p.toLower());
        QString finalCap = caption.trimmed();
        if (finalCap.isEmpty()) finalCap = QFileInfo(p).fileName();
        if (!primaryDisplayName.isEmpty() &&
            !finalCap.contains(primaryDisplayName, Qt::CaseInsensitive) &&
            !finalCap.contains(QFileInfo(primaryDisplayName).completeBaseName(), Qt::CaseInsensitive)) {
            finalCap = QStringLiteral("%1 · %2").arg(primaryDisplayName, finalCap);
        }
        imagesOut.append(AiChatImageItem{p, finalCap, toolName, primaryTargetKey, auxModel});
    };

    auto addFile = [&](const QString &rawPath, const QString &label) {
        const QString p = QDir::cleanPath(rawPath.trimmed());
        if (p.isEmpty() || !QFileInfo::exists(p) || seenFilePaths.contains(p.toLower())) return;
        const QFileInfo fi(p);
        const QString ext = fi.suffix().toLower();
        if (!isDeliverableExt(ext)) return;
        seenFilePaths.insert(p.toLower());
        filesOut.append(AiChatFileCard{p, label.isEmpty() ? fi.fileName() : label, ext, fi.size(), primaryTargetKey});
    };

    // 1. Named generated image fields across CAD/Vision/Deliverable tools
    addImage(resObj.value("composite_image_path").toString(), tr("Сводный план координации"));
    addImage(resObj.value("composite_png").toString(), tr("Сводный план координации"));
    addImage(resObj.value("diff_image_path").toString(), tr("Visual Diff чертежа"));
    addImage(resObj.value("diff_png").toString(), tr("Visual Diff чертежа"));
    addImage(resObj.value("visual_diff_png").toString(), tr("Visual Diff чертежа"));
    addImage(resObj.value("contact_sheet_png").toString(), tr("Контактный лист альбома"));
    addImage(resObj.value("preview_image_path").toString(), tr("Превью чертежа"));
    addImage(resObj.value("preview_png").toString(), tr("Превью чертежа"));
    addImage(resObj.value("output_png").toString(), tr("Рендер чертежа"));
    addImage(resObj.value("clash_image_path").toString(), tr("Крупный план коллизии"));
    addImage(resObj.value("clash_zoom_png").toString(), tr("Крупный план коллизии"));
    addImage(resObj.value("rendered_png").toString(), tr("Рендер узла DWG"));

    // Arrays of rendered images (put Paper Space sheets ahead of auxiliary Model space when both exist)
    auto scanImgArray = [&](const QJsonArray &arr, const QString &prefix) {
        bool hasPaperSpaceSheet = false;
        for (const QJsonValue &v : arr) {
            if (v.isObject() && v.toObject().value("is_paper_space").toBool(false)) {
                hasPaperSpaceSheet = true;
                break;
            }
        }
        int n = 1;
        for (const QJsonValue &v : arr) {
            if (v.isString()) {
                addImage(v.toString(), prefix.isEmpty() ? QFileInfo(v.toString()).fileName() : QStringLiteral("%1 #%2").arg(prefix).arg(n++));
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                const QString p = o.value("image_path").toString(
                    o.value("path").toString(o.value("file_path").toString(o.value("png_path").toString())));
                const QString lay = o.value("layout").toString().trimmed();
                const bool isPaper = o.value("is_paper_space").toBool(false);
                const bool isAuxModel = hasPaperSpaceSheet && !isPaper &&
                                        (lay.compare(QStringLiteral("Model"), Qt::CaseInsensitive) == 0 || !o.contains("is_paper_space"));
                QString lbl = o.value("label").toString(o.value("caption").toString()).trimmed();
                if (lbl.isEmpty() && !lay.isEmpty()) {
                    lbl = lay.startsWith(QStringLiteral("Лист"), Qt::CaseInsensitive) ? lay : tr("Лист %1").arg(lay);
                }
                if (lbl.isEmpty()) lbl = prefix.isEmpty() ? QFileInfo(p).fileName() : QStringLiteral("%1 #%2").arg(prefix).arg(n++);
                addImage(p, lbl, isAuxModel);
            }
        }
    };
    scanImgArray(resObj.value("rendered_images").toArray(), tr("Лист"));
    scanImgArray(resObj.value("images").toArray(), tr("Лист"));
    scanImgArray(resObj.value("downloaded_images").toArray(), tr("Изображение"));
    scanImgArray(resObj.value("clash_zoom_images").toArray(), tr("Коллизия"));
    scanImgArray(resObj.value("image_paths").toArray(), tr("Лист"));
    scanImgArray(resObj.value("preview_images").toArray(), tr("Превью"));
    scanImgArray(resObj.value("views").toArray(), tr("3D-вид"));

    // Check output_path / file_path / local_path if it's itself an image (e.g. render_dwg_region, fetch_web_page)
    addImage(resObj.value("output_path").toString(), tr("Рендер %1").arg(QFileInfo(resObj.value("output_path").toString()).fileName()));
    addImage(resObj.value("file_path").toString(), QFileInfo(resObj.value("file_path").toString()).fileName());
    addImage(resObj.value("local_path").toString(), resObj.value("title").toString().trimmed().isEmpty()
        ? QFileInfo(resObj.value("local_path").toString()).fileName()
        : resObj.value("title").toString().trimmed());

    // 2. Fallback: materialize embedded _vision_images (data:image/...;base64,...) into session media folder
    //    when no disk PNG paths were already captured (e.g. inspect_document_images, Word preview_pages, build_dwg_drawing)
        if (imagesOut.isEmpty() && !visionImages.isEmpty() && !mediaDir.isEmpty()) {
        int viIdx = 1;
        for (const QJsonValue &iv : visionImages) {
            if (imagesOut.size() >= 24) break;
            const QJsonObject io = iv.toObject();
            const QString dataUrl = io.value("data_url").toString();
            const int comma = dataUrl.indexOf(QStringLiteral("base64,"));
            if (comma < 0) continue;
            const QByteArray raw = QByteArray::fromBase64(dataUrl.mid(comma + 7).toLatin1());
            if (raw.isEmpty()) continue;
            const bool isPng = dataUrl.contains(QStringLiteral("image/png"), Qt::CaseInsensitive);
            const QString fname = QStringLiteral("%1_%2_%3.%4")
                                      .arg(toolName, QUuid::createUuid().toString(QUuid::Id128).left(6))
                                      .arg(viIdx++)
                                      .arg(isPng ? QStringLiteral("png") : QStringLiteral("jpg"));
            const QString outPath = QDir(mediaDir).filePath(fname);
            QFile f(outPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(raw);
                f.close();
                const QString lbl = io.value("label").toString().trimmed();
                addImage(outPath, lbl.isEmpty() ? QStringLiteral("Изображение %1").arg(viIdx - 1) : lbl);
            }
        }
    }

    // 3. Clickable deliverable file cards (only for tools that generate/edit/export/publish deliverables)
    static const QSet<QString> kReadOnlyNoCardTools = {
        QStringLiteral("read_document_content"), QStringLiteral("inspect_dwg"),
        QStringLiteral("audit_dwg"), QStringLiteral("inspect_word_structure"),
        QStringLiteral("inspect_excel_structure"), QStringLiteral("audit_excel_formulas"),
        QStringLiteral("inspect_pdf_booklet"), QStringLiteral("audit_normative_references")
    };
    if (!kReadOnlyNoCardTools.contains(toolName)) {
        addFile(resObj.value("booklet_pdf_path").toString(), tr("Том PDF (783/пр): %1").arg(QFileInfo(resObj.value("booklet_pdf_path").toString()).fileName()));
        addFile(resObj.value("iul_docx_path").toString(), tr("ИУЛ (Word): %1").arg(QFileInfo(resObj.value("iul_docx_path").toString()).fileName()));
        addFile(resObj.value("iul_pdf_path").toString(), tr("ИУЛ (PDF): %1").arg(QFileInfo(resObj.value("iul_pdf_path").toString()).fileName()));
        addFile(resObj.value("report_docx_path").toString(), tr("Ведомость ГИПа (Word): %1").arg(QFileInfo(resObj.value("report_docx_path").toString()).fileName()));
        addFile(resObj.value("report_xlsx_path").toString(), tr("Ведомость ГИПа (Excel): %1").arg(QFileInfo(resObj.value("report_xlsx_path").toString()).fileName()));
        addFile(resObj.value("album_pdf_path").toString(), tr("Альбом чертежей (PDF): %1").arg(QFileInfo(resObj.value("album_pdf_path").toString()).fileName()));
        addFile(resObj.value("pdf_album_path").toString(), tr("Альбом чертежей (PDF): %1").arg(QFileInfo(resObj.value("pdf_album_path").toString()).fileName()));
        addFile(resObj.value("sheet_list_docx").toString(), tr("Ведомость чертежей (Word): %1").arg(QFileInfo(resObj.value("sheet_list_docx").toString()).fileName()));
        addFile(resObj.value("boq_xlsx_path").toString(), tr("ВОР / Спецификация (Excel): %1").arg(QFileInfo(resObj.value("boq_xlsx_path").toString()).fileName()));
        addFile(resObj.value("spec_dwg_path").toString(), tr("Лист спецификации ГОСТ 21.110 (DWG): %1").arg(QFileInfo(resObj.value("spec_dwg_path").toString()).fileName()));
        addFile(resObj.value("merged_dwg_path").toString(), tr("Сводный чертёж координации: %1").arg(QFileInfo(resObj.value("merged_dwg_path").toString()).fileName()));
        addFile(resObj.value("pdf_output_path").toString(), tr("PDF: %1").arg(QFileInfo(resObj.value("pdf_output_path").toString()).fileName()));
        addFile(resObj.value("pdf_path").toString(), tr("PDF: %1").arg(QFileInfo(resObj.value("pdf_path").toString()).fileName()));
        addFile(resObj.value("output_pdf").toString(), tr("PDF: %1").arg(QFileInfo(resObj.value("output_pdf").toString()).fileName()));
        addFile(resObj.value("volume_pdf_path").toString(), tr("Том PDF: %1").arg(QFileInfo(resObj.value("volume_pdf_path").toString()).fileName()));
        addFile(resObj.value("redline_docx_path").toString(), tr("Redline (Word): %1").arg(QFileInfo(resObj.value("redline_docx_path").toString()).fileName()));
        addFile(resObj.value("output_docx_path").toString(), QString());
        addFile(resObj.value("xlsx_output_path").toString(), tr("Excel: %1").arg(QFileInfo(resObj.value("xlsx_output_path").toString()).fileName()));
        addFile(resObj.value("output_xlsx_path").toString(), tr("Excel: %1").arg(QFileInfo(resObj.value("output_xlsx_path").toString()).fileName()));
        addFile(resObj.value("ifc_path").toString(), tr("3D-модель IFC: %1").arg(QFileInfo(resObj.value("ifc_path").toString()).fileName()));
        addFile(resObj.value("output_ifc_path").toString(), tr("3D-модель IFC: %1").arg(QFileInfo(resObj.value("output_ifc_path").toString()).fileName()));
        addFile(resObj.value("stl_path").toString(), tr("3D-сетка STL: %1").arg(QFileInfo(resObj.value("stl_path").toString()).fileName()));
        addFile(resObj.value("obj_path").toString(), tr("3D-сетка OBJ: %1").arg(QFileInfo(resObj.value("obj_path").toString()).fileName()));
        addFile(resObj.value("step_path").toString(), tr("3D-модель STEP: %1").arg(QFileInfo(resObj.value("step_path").toString()).fileName()));
        addFile(resObj.value("dwg_path").toString(), tr("Чертёж DWG (из 3D): %1").arg(QFileInfo(resObj.value("dwg_path").toString()).fileName()));
        const QJsonArray genFiles = resObj.value("generated_files").toArray();
        const int maxGenCards = qMin(genFiles.size(), 24);
        for (int gIdx = 0; gIdx < maxGenCards; ++gIdx) {
            if (genFiles.at(gIdx).isString()) {
                addFile(genFiles.at(gIdx).toString(), QString());
            }
        }
        // Primary vs Auxiliary guard: when a composite album/booklet PDF was produced, individual per-page
        // PDFs are auxiliary intermediates and must NOT pollute the user's final deliverables list!
        const bool hasCompositePdf =
            QFileInfo::exists(resObj.value("booklet_pdf_path").toString().trimmed()) ||
            QFileInfo::exists(resObj.value("album_pdf_path").toString().trimmed()) ||
            QFileInfo::exists(resObj.value("pdf_album_path").toString().trimmed()) ||
            QFileInfo::exists(resObj.value("volume_pdf_path").toString().trimmed());
        if (!hasCompositePdf) {
            const QJsonArray pagePdfs = resObj.value("page_pdfs").toArray();
            for (const QJsonValue &pv : pagePdfs) {
                if (pv.isString()) {
                    addFile(pv.toString(), QString());
                } else if (pv.isObject()) {
                    const QJsonObject po = pv.toObject();
                    const QString pp = po.value("path").toString(
                        po.value("pdf_path").toString(
                            po.value("page_pdf_path").toString(po.value("file_path").toString())));
                    const QString lay = po.value("layout").toString(po.value("sheet").toString()).trimmed();
                    const QString fn = QFileInfo(pp).fileName();
                    addFile(pp, lay.isEmpty() ? fn : tr("Лист %1: %2").arg(lay, fn));
                }
            }
        }
        const QString stagedOut = resObj.value("staged_file_path").toString().trimmed();
        if (!stagedOut.isEmpty()) {
            addFile(stagedOut, QFileInfo(stagedOut).fileName());
        } else {
            addFile(resObj.value("output_path").toString(), QString());
            addFile(resObj.value("file_path").toString(), QString());
        }
        for (const QJsonValue &cfv : resObj.value("collected_files").toArray()) {
            if (cfv.isString()) addFile(cfv.toString(), QFileInfo(cfv.toString()).fileName());
        }
    }

    // Tag rendered DWG preview images with their source DWG path / plot_id so the Lightbox
    // can offer 1-click "🎨 Править чертёж" directly from any rendered thumbnail!
    QString detectedDwgPath;
    for (const auto &fc : filesOut) {
        const QString e = QFileInfo(fc.filePath).suffix().toLower();
        if (e == QLatin1String("dwg") || e == QLatin1String("dxf")) {
            detectedDwgPath = fc.filePath;
            break;
        }
    }
    if (detectedDwgPath.isEmpty()) {
        for (const char *k : {"output_path", "file_path", "dwg_path"}) {
            const QString cand = resObj.value(QLatin1String(k)).toString().trimmed();
            const QString e = QFileInfo(cand).suffix().toLower();
            if ((e == QLatin1String("dwg") || e == QLatin1String("dxf")) && QFileInfo::exists(cand)) {
                detectedDwgPath = cand;
                break;
            }
        }
    }
    const int detectedPlotId = resObj.value(QStringLiteral("plot_id")).toInt(0);
    if (!detectedDwgPath.isEmpty() || (detectedPlotId > 0 && toolName.contains(QStringLiteral("dwg")))) {
        for (auto &im : imagesOut) {
            if (im.sourceDwgPath.isEmpty()) im.sourceDwgPath = detectedDwgPath;
            if (im.sourcePlotId <= 0 && detectedPlotId > 0) im.sourcePlotId = detectedPlotId;
        }
    }

    // Bind every preview thumbnail to its real parent deliverable file (PDF / Word / Excel / DWG / IFC)
    // so Lightbox "↗ Открыть PDF / В папке / Сохранить…" always operates on the real document instead of a temp PNG.
    QString primaryDocForPreview;
    if (!primaryPath.isEmpty() && QFileInfo::exists(primaryPath) && isDeliverableExt(QFileInfo(primaryPath).suffix().toLower())) {
        primaryDocForPreview = QDir::cleanPath(primaryPath);
    } else if (!filesOut.isEmpty()) {
        primaryDocForPreview = filesOut.first().filePath;
    }
    if (!primaryDocForPreview.isEmpty()) {
        for (auto &im : imagesOut) {
            if (im.sourceDocumentPath.isEmpty()) {
                im.sourceDocumentPath = primaryDocForPreview;
            }
        }
    }
}

void AiChatSessionPane::onAnchorClicked(const QUrl &url)
{
    // Clear any leftover text selection/anchor focus so subsequent appended HTML is never highlighted
    if (mChatView) {
        QScrollBar *sb = mChatView->verticalScrollBar();
        const int savedScroll = sb ? sb->value() : 0;
        QTextCursor c = mChatView->textCursor();
        if (c.hasSelection()) {
            c.clearSelection();
            mChatView->setTextCursor(c);
        }
        if (sb) sb->setValue(savedScroll);
    }

    if (url.scheme() == "vproject-ai") {
        QString p = url.path();
        if (p.startsWith('/')) p.remove(0, 1);
        const QStringList segs = p.split('/', Qt::SkipEmptyParts);
        const int idx = segs.isEmpty() ? 0 : segs.at(0).toInt();
        const int subIdx = segs.size() >= 2 ? segs.at(1).toInt() : 0;

        auto decodeArtifactPath = [&url]() -> QString {
            const QUrlQuery q(url);
            const QString enc = q.queryItemValue(QStringLiteral("path"), QUrl::FullyEncoded);
            return QUrl::fromPercentEncoding(enc.toUtf8()).trimmed();
        };

        if (url.host() == "open-artifact") {
            openArtifactContextually(decodeArtifactPath());
        } else if (url.host() == "reveal-artifact") {
            revealFileInExplorer(decodeArtifactPath());
        } else if (url.host() == "open-system-file") {
            openArtifactContextually(decodeArtifactPath(), QString(), true);
        } else if (url.host() == "tool") {
            QTimer::singleShot(0, this, [this, idx]() {
                if (idx >= 0 && idx < mToolLogs.size()) {
                    showToolLogDialog(idx);
                }
            });
        } else if (url.host() == "tool-image" && idx >= 0 && idx < mToolLogs.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx >= 0 && idx < mToolLogs.size()) {
                    openGalleryAt(mToolLogs.at(idx).images, subIdx);
                }
            });
        } else if (url.host() == "msg-image" && idx >= 0 && idx < mTranscript.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx >= 0 && idx < mTranscript.size()) {
                    openGalleryAt(mTranscript.at(idx).images, subIdx);
                }
            });
        } else if (url.host() == "tool-preview-file" && idx >= 0 && idx < mToolLogs.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx < 0 || idx >= mToolLogs.size()) return;
                const auto &files = mToolLogs.at(idx).files;
                if (subIdx >= 0 && subIdx < files.size()) {
                    const auto &fc = files.at(subIdx);
                    const QString absClean = QDir::cleanPath(QFileInfo(fc.filePath).absoluteFilePath());
                    if (mSidePreviewAvailable && QFileInfo::exists(absClean) && AiArtifactPreviewPane::canPreview(absClean)) {
                        emit previewInSidePaneRequested(absClean);
                        return;
                    }
                    const QString ext = QFileInfo(fc.filePath).suffix().toLower();
                    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
                        previewDeliverableFile(fc.filePath, fc.label);
                    } else {
                        openArtifactContextually(fc.filePath, fc.label);
                    }
                }
            });
        } else if (url.host() == "tool-open-file" && idx >= 0 && idx < mToolLogs.size()) {
            const auto &files = mToolLogs.at(idx).files;
            if (subIdx >= 0 && subIdx < files.size()) {
                const auto &fc = files.at(subIdx);
                const QString ext = QFileInfo(fc.filePath).suffix().toLower();
                if (AiTranscriptRenderer::isContextualArtifactExtension(ext)) {
                    openArtifactContextually(fc.filePath, fc.label, true);
                } else {
                    openLocalFileOrViewer(fc.filePath, fc.label);
                }
            }
        } else if (url.host() == "tool-reveal-file" && idx >= 0 && idx < mToolLogs.size()) {
            const auto &files = mToolLogs.at(idx).files;
            if (subIdx >= 0 && subIdx < files.size()) {
                revealFileInExplorer(files.at(subIdx).filePath);
            }
        } else if (url.host() == "tool-edit-dwg" && idx >= 0 && idx < mToolLogs.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx < 0 || idx >= mToolLogs.size()) return;
                const auto &files = mToolLogs.at(idx).files;
                if (subIdx >= 0 && subIdx < files.size()) {
                    openDrawingMarkupEditor(files.at(subIdx).filePath, 0, files.at(subIdx).label);
                }
            });
        } else if (url.host() == "msg-preview-file" && idx >= 0 && idx < mTranscript.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx < 0 || idx >= mTranscript.size()) return;
                const auto &files = mTranscript.at(idx).files;
                if (subIdx >= 0 && subIdx < files.size()) {
                    const auto &fc = files.at(subIdx);
                    const QString absClean = QDir::cleanPath(QFileInfo(fc.filePath).absoluteFilePath());
                    if (mSidePreviewAvailable && QFileInfo::exists(absClean) && AiArtifactPreviewPane::canPreview(absClean)) {
                        emit previewInSidePaneRequested(absClean);
                        return;
                    }
                    const QString ext = QFileInfo(fc.filePath).suffix().toLower();
                    if (ext == QLatin1String("dwg") || ext == QLatin1String("dxf")) {
                        previewDeliverableFile(fc.filePath, fc.label);
                    } else {
                        openArtifactContextually(fc.filePath, fc.label);
                    }
                }
            });
        } else if (url.host() == "msg-edit-dwg" && idx >= 0 && idx < mTranscript.size()) {
            QTimer::singleShot(0, this, [this, idx, subIdx]() {
                if (idx < 0 || idx >= mTranscript.size()) return;
                const auto &files = mTranscript.at(idx).files;
                if (subIdx >= 0 && subIdx < files.size()) {
                    openDrawingMarkupEditor(files.at(subIdx).filePath, 0, files.at(subIdx).label);
                }
            });
        } else if (url.host() == "msg-open-file" && idx >= 0 && idx < mTranscript.size()) {
            const auto &files = mTranscript.at(idx).files;
            if (subIdx >= 0 && subIdx < files.size()) {
                const auto &fc = files.at(subIdx);
                const QString ext = QFileInfo(fc.filePath).suffix().toLower();
                if (AiTranscriptRenderer::isContextualArtifactExtension(ext)) {
                    openArtifactContextually(fc.filePath, fc.label, true);
                } else {
                    openLocalFileOrViewer(fc.filePath, fc.label);
                }
            }
        } else if (url.host() == "msg-reveal-file" && idx >= 0 && idx < mTranscript.size()) {
            const auto &files = mTranscript.at(idx).files;
            if (subIdx >= 0 && subIdx < files.size()) {
                revealFileInExplorer(files.at(subIdx).filePath);
            }
        } else if (url.host() == "copy-msg" && idx >= 0 && idx < mTranscript.size()) {
            QApplication::clipboard()->setText(mTranscript.at(idx).rawText);
            if (mStatusLabel) mStatusLabel->setText(tr("Ответ скопирован в буфер!"));
            QTimer::singleShot(2200, this, &AiChatSessionPane::updateIdleStatusLabel);
        } else if (url.host() == "export-msg-docx" && idx >= 0 && idx < mTranscript.size()) {
            exportMessageToWord(idx);
        } else if (url.host() == "export-msg-md" && idx >= 0 && idx < mTranscript.size()) {
            exportMessageToMarkdown(idx);
        } else if (url.host() == "thinking" && idx >= 0 && idx < mTranscript.size()) {
            QTimer::singleShot(0, this, [this, idx]() {
                if (idx < 0 || idx >= mTranscript.size()) return;
                const auto &te = mTranscript.at(idx);
                AiMarkdownViewerDialog mdDlg(tr("💭 Размышления ИИ-Инженера"), this);
                mdDlg.viewer()->setMarkdown(te.rawText, false);
                connect(mdDlg.viewer(), &AiMarkdownViewerWidget::linkActivated, this, &AiChatSessionPane::onAnchorClicked);
                mdDlg.exec();
            });
        } else if (url.host() == "copy-table" && idx >= 0 && idx < mCapturedTables.size()) {
            const auto &tbl = mCapturedTables[idx];
            auto *mime = new QMimeData();
            mime->setText(tbl.toTsv());
            mime->setHtml(tbl.toHtml());
            QApplication::clipboard()->setMimeData(mime);
            if (mStatusLabel) mStatusLabel->setText(tr("Таблица скопирована!"));
            QTimer::singleShot(2200, this, &AiChatSessionPane::updateIdleStatusLabel);
        } else if (url.host() == "copy-code" && idx >= 0 && idx < mCapturedCodeBlocks.size()) {
            QApplication::clipboard()->setText(mCapturedCodeBlocks[idx].code);
            if (mStatusLabel) mStatusLabel->setText(tr("Код скопирован!"));
            QTimer::singleShot(2200, this, &AiChatSessionPane::updateIdleStatusLabel);
        } else if (url.host() == "quick-prompt") {
            if (idx >= 0 && idx < mDisplayedQuickCards.size() && mInputEdit) {
                const auto &card = mDisplayedQuickCards.at(idx);
                AiSessionStore::recordWorkflowUsage(card.id);
                mInputEdit->setPlainText(card.prompt);
                mInputEdit->setFocus();
                QTextCursor cur = mInputEdit->textCursor();
                cur.movePosition(QTextCursor::End);
                mInputEdit->setTextCursor(cur);
            }
        } else if (url.host() == "continue-agent") {
            if (!mBusy && mPausedAtStepLimit && !mPendingToolCalls.isEmpty() && mService) {
                mPausedAtStepLimit = false;
                mPausedOnError = false;
                mAgentStepCount = 0;
                mConsecutiveAutoNudgeCount = 0;
                mTurnAutoNudgeCount = 0;
                mTransientDegenerateRetryCount = 0;
                mTurnLoopAdvisoryReminders.clear();
                mBatchFileReadsExecuted = 0;
                mTurnFileReadsExecuted = 0;
                mBatchBulkGuardNotified = false;
                setBusy(true);
                appendSystemNote(tr("Продолжаю выполнение задачи (дополнительный лимит: +%1 циклов)…").arg(mMaxAgentSteps));
                runNextPendingToolCall();
            }
        } else if (url.host() == "retry-last") {
            if (!mBusy && mService && !mMessages.isEmpty()) {
                const bool forceLowReasoning = url.query().contains(QLatin1String("low-reasoning=1"));
                mPausedOnError = false;
                mPausedAtStepLimit = false;
                mAgentStepCount = 0;
                mConsecutiveAutoNudgeCount = 0;
                mTurnAutoNudgeCount = 0;
                mTransientDegenerateRetryCount = 0;
                mTurnLoopAdvisoryReminders.clear();
                mLoopGuard.reset();
                mConsecutiveLoopBlocks = 0;
                mTurnToolLoopTripped = false;
                mTurnToolLoopReason.clear();
                mConsecutiveSameToolFailures = 0;
                mOverflowRetryPending = false;
                mAutoLoopRecoveryCount = 0;
                mLastLoopCheckChars = 0;
                mForceLowReasoningNextStep = forceLowReasoning;
                mForceOffReasoningNextStep = false;
                mBatchFileReadsExecuted = 0;
                mTurnFileReadsExecuted = 0;
                mBatchBulkGuardNotified = false;
                sanitizeMessageHistory(/*wasStepLimitPause=*/true);
                if (!mMessages.isEmpty() &&
                    mMessages.last().toObject().value(QStringLiteral("role")).toString() == QLatin1String("assistant")) {
                    mMessages.append(QJsonObject{
                        {QStringLiteral("role"), QStringLiteral("user")},
                        {QStringLiteral("content"), forceLowReasoning
                            ? QStringLiteral("Продолжай выполнение задачи с того места, где остановился, опираясь на уже сохранённые выводы. Не начинай анализ заново — сразу вызови нужный инструмент или выдай готовый результат.")
                            : QStringLiteral("Продолжай выполнение задачи с того места, где остановился. Не пересоздавай уже готовые валидные файлы и не начинай анализ заново — заверши оставшиеся шаги и итоговый отчёт.")}
                    });
                }
                setBusy(true);
                appendSystemNote(forceLowReasoning
                    ? tr("▶ Возобновляю выполнение задачи (короткие рассуждения)…")
                    : tr("▶ Возобновляю выполнение задачи…"));
                sendChatCompletionRequest();
            }
        }
        return;
    }
    if (url.scheme() == "file") {
        QString localPath = url.toLocalFile();
        if (localPath.size() >= 4 && localPath.at(0) == QLatin1Char('/') &&
            localPath.at(1).isLetter() && localPath.at(2) == QLatin1Char(':') &&
            (localPath.at(3) == QLatin1Char('/') || localPath.at(3) == QLatin1Char('\\'))) {
            localPath.remove(0, 1);
        }
        openArtifactContextually(localPath);
        return;
    }
    if (!mService || url.scheme() != "vproject") {
        return;
    }
    const QString host = url.host().toLower();
    QString path = url.path();
    if (path.startsWith('/')) path.remove(0, 1);
    const int id = path.toInt();

    if (host == "knowledge" && id > 0) {
        openProjectKnowledgeViewer(id);
    } else if (host == "project" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "plot_list"}, {"project_id", id}});
    } else if (host == "plot" && id > 0) {
        const QJsonObject details = mService->executeTool("get_plot_details", QJsonObject{
            {"plot_id", id}, {"include_layouts", false}, {"include_history", false}
        });
        const int projId = details.value("result").toObject().value("project_id").toInt(0);
        if (projId > 0) {
            mService->executeTool("open_ui_view", QJsonObject{
                {"view", "plot_list"}, {"project_id", projId}, {"plot_id", id}
            });
        }
    } else if (host == "consist" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "consist"}, {"project_id", id}});
    } else if (host == "tasks") {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "tasks"}, {"project_id", id}});
    } else if (host == "approvals" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "approvals"}, {"project_id", id}});
    } else if (host == "techspecs" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "technical_specs"}, {"project_id", id}});
    } else if (host == "mails" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "mails"}, {"project_id", id}});
    } else if (host == "bim" && id > 0) {
        mService->executeTool("open_ui_view", QJsonObject{{"view", "bim"}, {"project_id", id}});
    }
}

void AiChatSessionPane::appendCleanHtmlBlock(const QString &html)
{
    if (!mChatView || html.isEmpty()) return;
    AiTranscriptRenderer::appendCleanHtml(mChatView->document(), html);
}

void AiChatSessionPane::appendUserOrAssistantMessage(const QString &roleTitle,
                                                    bool isUser,
                                                    const QString &markdown,
                                                    const QList<AiChatImageItem> &images,
                                                    const QList<AiChatFileCard> &files)
{
    dismissWelcomeQuickStartCards();
    mSessionDirty = true;
    if (mStreamBlockAnchorPos >= 0) removeStreamingPreviewTail();
    AiTranscriptEntry e;
    e.kind = AiTranscriptEntry::Kind::Message;
    e.roleTitle = roleTitle;
    e.rawText = markdown;
    e.isUser = isUser;
    e.images = images;
    e.files = files;
    bool needsRerender = false;
    if (!isUser && !e.files.isEmpty()) {
        needsRerender = applyDeliverableVersioningAcrossTurns(e.files);
    }
    const int entryIdx = mTranscript.size();
    mTranscript.append(e);

    if (needsRerender) {
        rerenderTranscript();
    } else {
        appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
            e, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
    }
    mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
    if (!isUser && !e.files.isEmpty()) {
        updateDeliverablesBar();
    }

    if (isUser) {
        mHasLastError = false;
        if (mCurrentSessionTitle.trimmed().isEmpty()) {
            QString firstLine = markdown.section(QStringLiteral("\n\n📎"), 0, 0).simplified();
            if (firstLine.size() > 64) firstLine = firstLine.left(63) + QStringLiteral("…");
            if (!firstLine.isEmpty()) mCurrentSessionTitle = firstLine;
        }
    } else if (!mIsActiveInView) {
        mHasUnreadUpdate = true;
    }
    emit statusChanged(mCurrentSessionId);
}

void AiChatSessionPane::appendSystemNote(const QString &html, bool isError)
{
    if (isError) {
        mHasLastError = true;
        if (!mIsActiveInView) mHasUnreadUpdate = true;
    }
    if (mStreamBlockAnchorPos >= 0) removeStreamingPreviewTail();
    AiTranscriptEntry e;
    e.kind = AiTranscriptEntry::Kind::SystemNote;
    e.rawText = html;
    e.isError = isError;
    const int entryIdx = mTranscript.size();
    mTranscript.append(e);

    if (mWelcomeCardsVisible) {
        rerenderTranscript();
        if (isError) emit statusChanged(mCurrentSessionId);
        return;
    }

    appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
        e, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
    mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
    if (isError) emit statusChanged(mCurrentSessionId);
}

void AiChatSessionPane::appendToolLogNote(int toolLogIndex)
{
    dismissWelcomeQuickStartCards();
    if (mStreamBlockAnchorPos >= 0) removeStreamingPreviewTail();
    AiTranscriptEntry e;
    e.kind = AiTranscriptEntry::Kind::ToolLog;
    e.toolLogIndex = toolLogIndex;
    const int entryIdx = mTranscript.size();
    mTranscript.append(e);

    appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
        e, mToolLogs, isDarkTheme(), &mCapturedTables, &mCapturedCodeBlocks, entryIdx));
    mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
}

void AiChatSessionPane::rerenderTranscript()
{
    if (!mChatView) return;
    const bool dark = isDarkTheme();
    resetStreamingCursorState();
    mCapturedTables.clear();
    mCapturedCodeBlocks.clear();
    mChatView->document()->setDefaultStyleSheet(AiTranscriptRenderer::documentStyleSheet(dark, mChatFontPointSize));
    mChatView->document()->setIndentWidth(qMax(20.0, mChatFontPointSize * 2.2));

    mChatView->clear();
    mWelcomeCardsAnchorPos = -1;
    bool hasDialogEntries = false;
    for (int i = 0; i < mTranscript.size(); ++i) {
        if (mTranscript.at(i).kind != AiTranscriptEntry::Kind::SystemNote) {
            hasDialogEntries = true;
        }
        appendCleanHtmlBlock(AiTranscriptRenderer::renderEntryHtml(
            mTranscript.at(i), mToolLogs, dark, &mCapturedTables, &mCapturedCodeBlocks, i));
    }
    if (hasDialogEntries) {
        mWelcomeCardsVisible = false;
    } else if (mWelcomeCardsVisible) {
        appendWelcomeQuickStartCards();
    }
    mChatView->verticalScrollBar()->setValue(mChatView->verticalScrollBar()->maximum());
}
